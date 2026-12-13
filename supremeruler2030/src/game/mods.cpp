// ModState (see mods.h): storage, the modifier / policy / snapshot commands, enforcer dispatch,
// post-load and join snapshots, and the "Paradox state" + "Globals" watchdog sections.
//
// Payloads (little endian, wire::Writer raw mode):
//   kSetRegionMods     u16 cvp (0 = every active region, host only), u32 set, u32 clear
//   kSetRegionModValue u16 cvp, u8 which, f64 value
//   kSetMinHexSupply   u8 level
//   kModStateSnapshot  u32 version (1), blob state (Serialize)
//   kSetPolicy         u32 clientCategories, u8 flags
// Serialised state, version 1 (also what the watchdog hashes, entry by entry):
//   global : u32 owned[5], u32 value[5], u8 minHexSupply, u32 policyCats, u8 policyFlags,
//            u8 wpActive, u16 wpExcept, u16 wpI, u16 wpJ, u8 mwActive, u16 mwTarget, u8 mwMode, u16 mwI
//   u16 n, n x region : u16 cvp, u32 flags, f64 floor, f32 civ, f32 mil, u8 stance, u8 agenda, u8 init[4], u8 conquest
//   u16 n, n x war pair : u16 a, u16 b
//   u16 n, n x relation lock : u16 a, u16 b, u8 kind, f32 value
//   u16 n, n x research lock : u16 cvp, u8 kind, u16 id
#include "game/mods.h"
#include "game/mods_wire.h"
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/game.h"
#include "game/game_detail.h"
#include "game/hooks_ext.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <mutex>
#include <set>
#include <tuple>

namespace sc::mods {

using namespace wirefmt;   // version 1 wire pieces (mods_state.cpp), also used by the watchdog section

namespace {

constexpr const char* kLog = "mods";
constexpr uint32_t kSnapshotVersion = 1;
constexpr int kMaxIndex = 1024;            // Region*[1024]
constexpr size_t kMaxEnforcers = 32;
constexpr size_t kMaxSnapshotBlob = 60 * 1024;   // fits both sync limits: 100000 (lockstep) and 64 KiB (fallback / solo)

// ---------------------------------------------------------------- storage
std::recursive_mutex g_mu;
ModState g_state;
std::atomic<uint32_t> g_revision{0};
std::atomic<uint32_t> g_policyCats{kDefaultClientCategories};
std::atomic<uint32_t> g_policyFlags{kDefaultPolicyFlags};
std::atomic<uint32_t> g_flagsByIdx[kMaxIndex] = {};

// Enforcers: fixed-capacity, filled at init (registrars), read lock-free by the sim thread.
std::atomic<SliceEnforcer> g_slice[kMaxEnforcers] = {};
std::atomic<DayEnforcer> g_day[kMaxEnforcers] = {};
std::atomic<size_t> g_sliceN{0}, g_dayN{0};
std::atomic<bool> g_recalc{false};

// Load / start bookkeeping
std::atomic<bool> g_initialized{false};      // defaults chosen for this game (SP / MP)
std::atomic<bool> g_loadSeen{false};         // a LoadGame ran since the last StartGame
std::atomic<bool> g_postLoadPending{false};  // the next slice is the first after a start / load
std::atomic<bool> g_postLoad{false};         // set while that slice's enforcers run
std::atomic<bool> g_wantSnapshot{false};     // host: send a snapshot from the main thread
std::atomic<uint32_t> g_snapshotsApplied{0};

// ---------------------------------------------------------------- helpers
void PublishLocked() {
    g_revision.fetch_add(1, std::memory_order_acq_rel);
    g_policyCats.store(g_state.global.policy.clientCategories, std::memory_order_release);
    g_policyFlags.store(g_state.global.policy.flags, std::memory_order_release);
}

void RefreshFlagCacheLocked() {
    uint32_t next[kMaxIndex] = {};
    for (const auto& [cvp, m] : g_state.regions) {
        const int idx = game::RegionIndexFromCvp(cvp);
        if (idx > 0 && idx < kMaxIndex) next[idx] = m.flags;
    }
    for (int i = 0; i < kMaxIndex; ++i)
        if (g_flagsByIdx[i].load(std::memory_order_relaxed) != next[i]) g_flagsByIdx[i].store(next[i], std::memory_order_release);
}

uint64_t HashWriter(wire::Writer& w) {
    const std::vector<uint8_t>& b = w.raw();
    return Fnv1a(b.data(), b.size());
}

// ---------------------------------------------------------------- SEH-guarded enforcer calls
DWORD CallSliceEnforcer(SliceEnforcer fn, uint32_t slice) {
    DWORD code = 0;
    __try {
        fn(slice);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}
DWORD CallDayEnforcer(DayEnforcer fn, int32_t day) {
    DWORD code = 0;
    __try {
        fn(day);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}
std::atomic<int> g_faults{0};
void LogFault(const char* what, size_t index, DWORD code) {
    if (g_faults.fetch_add(1) < 20) SC_ERROR(kLog, "%s enforcer #%zu faulted (exception 0x%08lX)", what, index, code);
}

} // namespace

// ================================================================ public API

const ModState& State() { return g_state; }

ModState Snapshot() {
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    return g_state;
}

uint32_t Revision() { return g_revision.load(std::memory_order_acquire); }

Policy CurrentPolicy() {
    Policy p;
    p.clientCategories = g_policyCats.load(std::memory_order_acquire);
    p.flags = static_cast<uint8_t>(g_policyFlags.load(std::memory_order_acquire));
    return p;
}

void Edit(const std::function<void(ModState&)>& fn) {
    if (!fn) return;
    game::SimLock sim;   // recursive: free on the sim thread, serialises single-player applies with the sim
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    fn(g_state);
    ++g_state.revision;
    PublishLocked();
    RefreshFlagCacheLocked();
}

uint32_t RegionFlagsByIndex(int regionIndex) {
    if (regionIndex <= 0 || regionIndex >= kMaxIndex) return 0;
    return g_flagsByIdx[regionIndex].load(std::memory_order_acquire);
}


void AddSliceEnforcer(SliceEnforcer fn) {
    if (!fn) return;
    const size_t i = g_sliceN.load();
    if (i >= kMaxEnforcers) { SC_ERROR(kLog, "too many slice enforcers"); return; }
    g_slice[i].store(fn, std::memory_order_release);
    g_sliceN.store(i + 1, std::memory_order_release);
}

void AddDayEnforcer(DayEnforcer fn) {
    if (!fn) return;
    const size_t i = g_dayN.load();
    if (i >= kMaxEnforcers) { SC_ERROR(kLog, "too many day enforcers"); return; }
    g_day[i].store(fn, std::memory_order_release);
    g_dayN.store(i + 1, std::memory_order_release);
}

void RequestRecalc() { g_recalc.store(true, std::memory_order_release); }
bool PostLoadSlice() { return g_postLoad.load(std::memory_order_acquire); }
uint32_t SnapshotsApplied() { return g_snapshotsApplied.load(std::memory_order_acquire); }

// ================================================================ commands
namespace {
using namespace sc::edits;
using namespace sc::edits::detail;

std::string FlagList(uint32_t bits) {
    std::string out;
    for (int i = 0; i < kRegionModCount; ++i) {
        if (!(bits & (1u << i))) continue;
        if (!out.empty()) out += ", ";
        out += RegionModName(i);
    }
    return out.empty() ? "no modifiers" : out;
}

std::string CategoryList(uint32_t cats) {
    std::string out;
    for (uint32_t bit = 1; bit <= 0x80; bit <<= 1) {
        if (!(cats & bit)) continue;
        if (!out.empty()) out += ", ";
        out += CategoryName(bit);
    }
    return out.empty() ? "nothing" : out;
}

// -------- kSetRegionMods
bool ApplySetRegionMods(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint32_t set = r.u32();
    const uint32_t clear = r.u32();
    if (Malformed(r, error)) return false;
    if ((set | clear) & ~kRegionModMask) { error = "unknown modifier bits"; return false; }
    if (set & clear) { error = "a modifier cannot be set and cleared at once"; return false; }
    if (cvp == 0) {
        if (!Permit(c, Rule::Host, edits::kCatModifiers, 0, error)) return false;
        std::vector<uint16_t> cvps;
        for (int i = 1; i <= game::RegionMaxIndex() && i < kMaxIndex; ++i)
            if (game::RegionActive(i))
                if (const uint16_t id = game::RegionCvpId(i)) cvps.push_back(id);
        Edit([&](ModState& s) {
            for (uint16_t id : cvps) {
                RegionMods& m = RegionEntry(s, id);
                m.flags = (m.flags & ~clear) | set;
                if (m.flags == 0) s.regions.erase(id);
            }
        });
        return true;
    }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    const Rule rule = ((set | clear) & kRegionModHostOnly) ? Rule::Host : Rule::Own;
    if (!Permit(c, rule, edits::kCatModifiers, idx, error)) return false;
    Edit([&](ModState& s) {
        RegionMods& m = RegionEntry(s, cvp);
        m.flags = (m.flags & ~clear) | set;
        if (m.flags == 0) s.regions.erase(cvp);
    });
    return true;
}

std::string DescribeSetRegionMods(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint32_t set = r.u32();
    const uint32_t clear = r.u32();
    if (!r.done()) return "Change modifiers (malformed)";
    const std::string who = cvp ? RegionLabel(cvp) : std::string("every country");
    if (set && !clear) return "Turned on " + FlagList(set) + " for " + who;
    if (clear && !set) return "Turned off " + FlagList(clear) + " for " + who;
    return "Changed modifiers of " + who + ": on " + FlagList(set) + "; off " + FlagList(clear);
}

// -------- kSetRegionModValue
bool ModValueOk(int which, double v, std::string& error) {
    if (!std::isfinite(v)) { error = "the value is not a number"; return false; }
    double lo = 0, hi = 0;
    switch (which) {
    case kModValTreasuryFloor: lo = 0; hi = 1e15; break;
    case kModValCivApproval:
    case kModValMilApproval: lo = 0; hi = 1; break;
    case kModValStance: lo = 0; hi = 4; break;
    case kModValAgenda: lo = 0; hi = 9; break;
    case kModValInitiativeAll:
    case kModValInitiative0:
    case kModValInitiative0 + 1:
    case kModValInitiative0 + 2:
    case kModValInitiative0 + 3: lo = 0; hi = 100; break;
    case kModValConquestChoice: lo = 0; hi = 2; break;
    default: error = Printf("unknown modifier value %d", which); return false;
    }
    if (v < lo || v > hi) { error = Printf("value out of range (%s..%s)", FormatNumber(lo).c_str(), FormatNumber(hi).c_str()); return false; }
    return true;
}

const char* ModValueName(int which) {
    switch (which) {
    case kModValTreasuryFloor: return "treasury floor";
    case kModValCivApproval: return "frozen civilian approval";
    case kModValMilApproval: return "frozen military approval";
    case kModValStance: return "locked AI stance";
    case kModValAgenda: return "locked AI agenda";
    case kModValInitiativeAll: return "locked AI initiative";
    case kModValInitiative0: return "locked land initiative";
    case kModValInitiative0 + 1: return "locked air initiative";
    case kModValInitiative0 + 2: return "locked sea initiative";
    case kModValInitiative0 + 3: return "locked fourth initiative";
    case kModValConquestChoice: return "conquest preset";
    default: return "modifier value";
    }
}

bool ApplySetRegionModValue(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t which = r.u8();
    const double v = r.f64();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, edits::kCatModifiers, idx, error)) return false;
    if (!ModValueOk(which, v, error)) return false;
    Edit([&](ModState& s) {
        RegionMods& m = RegionEntry(s, cvp);
        const uint8_t b = static_cast<uint8_t>(std::lround(v));
        switch (which) {
        case kModValTreasuryFloor: m.treasuryFloor = v; break;
        case kModValCivApproval: m.civApproval = static_cast<float>(v); break;
        case kModValMilApproval: m.milApproval = static_cast<float>(v); break;
        case kModValStance: m.stance = b; break;
        case kModValAgenda: m.agenda = b; break;
        case kModValInitiativeAll: for (uint8_t& x : m.initiative) x = b; break;
        case kModValConquestChoice: m.conquestChoice = b; break;
        default: m.initiative[which - kModValInitiative0] = b; break;
        }
        PruneRegion(s, cvp);
    });
    return true;
}

std::string DescribeSetRegionModValue(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t which = r.u8();
    const double v = r.f64();
    if (!r.done()) return "Set modifier value (malformed)";
    const std::string val = which == kModValTreasuryFloor ? FormatMoney(v) : FormatNumber(v);
    return Printf("Set %s of %s to %s", ModValueName(which), RegionLabel(cvp).c_str(), val.c_str());
}

// -------- kSetMinHexSupply
bool ApplySetMinHexSupply(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint8_t level = r.u8();
    if (Malformed(r, error)) return false;
    if (!Permit(c, Rule::Host, edits::kCatModifiers, 0, error)) return false;
    Edit([&](ModState& s) { s.global.minHexSupply = level; });
    return true;
}

std::string DescribeSetMinHexSupply(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint8_t level = r.u8();
    if (!r.done()) return "Set minimum hex supply (malformed)";
    return level ? Printf("Set the minimum supply level on every hex to %u", level) : std::string("Turned off the minimum hex supply");
}

// -------- kModStateSnapshot
bool ApplySnapshot(const sync::Command& c, std::string& error) {
    wire::Reader r(c.payload);
    const uint32_t version = r.u32();
    const std::vector<uint8_t> blob = r.blob(kMaxSnapshotBlob);
    if (Malformed(r, error)) return false;
    if (!Permit(c, Rule::Host, edits::kCatModifiers, 0, error)) return false;
    if (version != kSnapshotVersion) { error = Printf("unsupported state version %u", version); return false; }
    ModState next;
    if (!Deserialize(blob, next, error)) return false;
    Edit([&](ModState& s) {
        next.revision = s.revision;
        s = std::move(next);
    });
    g_initialized.store(true, std::memory_order_release);
    g_snapshotsApplied.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

std::string DescribeSnapshot(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint32_t version = r.u32();
    const std::vector<uint8_t> blob = r.blob(kMaxSnapshotBlob);
    if (!r.done() || version != kSnapshotVersion) return "Paradox state (malformed)";
    ModState s;
    std::string err;
    if (!Deserialize(blob, s, err)) return "Paradox state (invalid)";
    size_t n = s.warProtectPairs.size() + s.relationLocks.size() + s.researchLocks.size() + (s.global.minHexSupply ? 1 : 0);
    for (const auto& [cvp, m] : s.regions) {
        (void)cvp;
        for (int i = 0; i < kRegionModCount; ++i) n += (m.flags >> i) & 1u;
    }
    return Printf("Synchronised the Paradox state with every player (%zu active modifier%s)", n, n == 1 ? "" : "s");
}

// -------- kSetPolicy
bool ApplySetPolicy(const sync::Command& c, std::string& error) {
    wire::Reader r(c.payload);
    const uint32_t cats = r.u32();
    const uint8_t flags = r.u8();
    if (Malformed(r, error)) return false;
    if (!Permit(c, Rule::Host, edits::kCatAll, 0, error)) return false;
    if (cats & ~0xFFu) { error = "unknown permission categories"; return false; }
    if (flags & ~0x07u) { error = "unknown policy flags"; return false; }
    Edit([&](ModState& s) {
        s.global.policy.clientCategories = cats;
        s.global.policy.flags = flags;
    });
    return true;
}

std::string DescribeSetPolicy(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint32_t cats = r.u32();
    const uint8_t flags = r.u8();
    if (!r.done()) return "Change the multiplayer policy (malformed)";
    std::string s = "Players may now use: " + CategoryList(cats);
    if (flags & kPolicyClientsAnyCountry) s += "; for any country";
    else s += "; for their own country only";
    s += (flags & kPolicyAllowMapReveal) ? "; map reveal allowed" : "; map reveal off";
    return s;
}

bool SendSnapshot(const ModState& s, std::string* why) {
    if (!GameReady(why)) return false;
    if (!CheckAllowed(edits::kCatModifiers, Rule::Host, 0, why)) return false;
    std::vector<uint8_t> blob = Serialize(s);
    if (blob.size() > kMaxSnapshotBlob) { SetWhy(why, "the Paradox state is too large to send"); return false; }
    wire::Writer w;
    w.u32(kSnapshotVersion).blob(blob);
    return Send(edits::kModStateSnapshot, w, why);
}

// ---------------------------------------------------------------- join / load snapshots (main thread)
struct JoinPause {
    bool     active = false;
    int      resumeLevel = 0;
    uint32_t target = 0;
    double   since = 0, deadline = 0;
};
JoinPause g_join;
std::set<uint64_t> g_knownPeers;

} // namespace

// ================================================================ detail (game layer / dllmain)
namespace detail {

void OnGameStartSlice(uint32_t) {
    // New scenario (no LoadGame since the last start): clear. A load keeps the session's state; in
    // multiplayer the host re-sends it at the first slice anyway.
    if (!g_loadSeen.exchange(false)) {
        const bool mp = game::IsMultiplayer();
        Edit([&](ModState& s) { ResetToDefaults(s, mp); });
        SC_INFO(kLog, "new game: Paradox state reset (%s defaults)", mp ? "multiplayer" : "single player");
    }
    g_initialized.store(true, std::memory_order_release);
    g_postLoadPending.store(true, std::memory_order_release);
}

void OnLoadGameEnter() { g_loadSeen.store(true, std::memory_order_release); }
void OnLoadGameExit() { g_postLoadPending.store(true, std::memory_order_release); }

void RunSlice(uint32_t slice) {
    if (game::ext::InLoadGame()) return;
    if (!g_initialized.exchange(true)) {
        const bool mp = game::IsMultiplayer();
        Edit([&](ModState& s) { ResetToDefaults(s, mp); });
    }
    const bool postLoad = g_postLoadPending.exchange(false);
    if (postLoad) {
        g_postLoad.store(true, std::memory_order_release);
        if (game::IsMultiplayer() && game::IsHost()) g_wantSnapshot.store(true, std::memory_order_release);
    }
    if (postLoad || slice % 60 == 0) {
        // Runtime indices can change with a load or a new country: refresh the hook cache.
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        RefreshFlagCacheLocked();
    }
    const size_t n = g_sliceN.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; ++i)
        if (const SliceEnforcer fn = g_slice[i].load(std::memory_order_acquire))
            if (const DWORD code = CallSliceEnforcer(fn, slice)) LogFault("slice", i, code);
    g_postLoad.store(false, std::memory_order_release);
}

void RunDay(int32_t day) {
    if (game::ext::InLoadGame()) return;
    g_recalc.store(false, std::memory_order_release);
    const size_t n = g_dayN.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; ++i)
        if (const DayEnforcer fn = g_day[i].load(std::memory_order_acquire))
            if (const DWORD code = CallDayEnforcer(fn, day)) LogFault("day", i, code);
    if (g_recalc.exchange(false)) game::act::Recalculate();
}

void MainThreadTick() {
    if (!game::Caps().read || !game::InGame()) {
        g_knownPeers.clear();
        return;
    }
    const bool mpHost = game::IsMultiplayer() && game::IsHost();
    if (g_wantSnapshot.exchange(false) && mpHost) {
        std::string why;
        if (!SendSnapshot(Snapshot(), &why)) SC_WARN(kLog, "could not send the Paradox state after loading: %s", why.c_str());
    }
    if (!mpHost) {
        g_knownPeers.clear();
        g_join = JoinPause{};
        return;
    }
    // A Paradox peer joined: pause (lockstepped), send the state, resume once it applied.
    std::set<uint64_t> now;
    for (const sync::Peer& p : sync::Peers())
        if (p.connected && p.compatible) now.insert(p.id);
    bool joined = false;
    for (uint64_t id : now) joined |= g_knownPeers.count(id) == 0;
    g_knownPeers = std::move(now);
    const double t = NowSeconds();
    if (joined) {
        std::string why;
        const uint32_t before = SnapshotsApplied();
        if (SendSnapshot(Snapshot(), &why)) {
            if (!g_join.active) {
                g_join.resumeLevel = game::Paused() ? 0 : game::SpeedLevel();
                if (g_join.resumeLevel > 0) game::RequestSpeed(0);
            }
            g_join.active = true;
            g_join.target = before + 1;
            g_join.since = t;
            g_join.deadline = t + 30.0;
            SC_INFO(kLog, "a player joined: sent the Paradox state");
        } else {
            SC_WARN(kLog, "a player joined but the Paradox state could not be sent: %s", why.c_str());
        }
    }
    if (g_join.active && ((SnapshotsApplied() >= g_join.target && t - g_join.since >= 1.0) || t > g_join.deadline)) {
        if (g_join.resumeLevel > 0 && game::Paused()) game::RequestSpeed(g_join.resumeLevel);
        g_join = JoinPause{};
    }
}

void RegisterCommands() {
    const sync::CommandType types[] = {
        {edits::kSetRegionMods, "Country modifiers", &ApplySetRegionMods, &DescribeSetRegionMods},
        {edits::kSetRegionModValue, "Modifier value", &ApplySetRegionModValue, &DescribeSetRegionModValue},
        {edits::kSetMinHexSupply, "Minimum hex supply", &ApplySetMinHexSupply, &DescribeSetMinHexSupply},
        {edits::kModStateSnapshot, "Paradox state", &ApplySnapshot, &DescribeSnapshot},
        {edits::kSetPolicy, "Multiplayer policy", &ApplySetPolicy, &DescribeSetPolicy},
    };
    for (const auto& t : types) sync::RegisterCommand(t);
}

void RegisterWatchSections() {
    // "Paradox state": entry 0 global, 1..n one per region entry (CVP order), then the three lists.
    sync::HashSection st;
    st.name = "Paradox state";
    st.entryCount = [] {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        return static_cast<int>(1 + g_state.regions.size() + 3);
    };
    st.hashEntry = [](int e) -> uint64_t {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        const int n = static_cast<int>(g_state.regions.size());
        wire::Writer w;
        if (e == 0) {
            WriteGlobal(w, g_state.global);
        } else if (e >= 1 && e <= n) {
            auto it = g_state.regions.begin();
            std::advance(it, e - 1);
            WriteRegion(w, it->first, it->second);
        } else if (e == n + 1) {
            WriteWar(w, g_state.warProtectPairs);
        } else if (e == n + 2) {
            WriteRel(w, g_state.relationLocks);
        } else if (e == n + 3) {
            WriteRes(w, g_state.researchLocks);
        } else {
            return 0;
        }
        return HashWriter(w);
    };
    st.describe = [](int e) -> std::string {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        const int n = static_cast<int>(g_state.regions.size());
        if (e == 0) return "Global modifiers and policy";
        if (e >= 1 && e <= n) {
            auto it = g_state.regions.begin();
            std::advance(it, e - 1);
            return "Modifiers of " + RegionLabel(it->first);
        }
        if (e == n + 1) return "War protections";
        if (e == n + 2) return "Relation locks";
        if (e == n + 3) return "Research locks";
        return "Paradox state entry " + std::to_string(e);
    };
    sync::RegisterHashSection(std::move(st));

    // "Globals": shared counters and the cheat bits that feed sim maths.
    sync::HashSection gl;
    gl.name = "Globals";
    gl.entryCount = [] { return 3; };
    gl.hashEntry = [](int e) -> uint64_t {
        using namespace game::detail;
        wire::Writer w;
        if (e == 0) {
            w.u32(Rd<uint32_t>(g.unitIdCounter, 0)).u32(Rd<uint32_t>(g.unitListCount, 0));
        } else if (e == 1) {
            static const char* const kWords[kCheatWords] = {"cheat_flags", "cheat_flags2", "cheat_dip_flags", "game_flags2", "game_flags3"};
            std::lock_guard<std::recursive_mutex> lk(g_mu);
            for (int i = 0; i < kCheatWords; ++i) {
                const uintptr_t a = SigAddr(kWords[i]);
                w.u32(Rd<uint32_t>(a, 0) & g_state.global.ownedMask[i]);
            }
        } else if (e == 2) {
            w.u32(Rd<uint32_t>(SigAddr("cheats_allowed_flags"), 0));
        } else {
            return 0;
        }
        return HashWriter(w);
    };
    gl.describe = [](int e) -> std::string {
        switch (e) {
        case 0: return "Unit id counter and unit count";
        case 1: return "Cheat bits enforced by Paradox";
        case 2: return "Cheats allowed flag (game settings)";
        default: return "Globals entry " + std::to_string(e);
        }
    };
    sync::RegisterHashSection(std::move(gl));
}

} // namespace detail
} // namespace sc::mods

// ================================================================ public submitters (edits.h, UI thread)
namespace sc::edits {
using namespace sc::edits::detail;

bool SetRegionMods(int region, uint32_t set, uint32_t clear, std::string* why) {
    if (!GameReady(why)) return false;
    if ((set | clear) & ~mods::kRegionModMask) { SetWhy(why, "unknown modifier"); return false; }
    if (set & clear) { SetWhy(why, "a modifier cannot be set and cleared at once"); return false; }
    uint16_t cvp = 0;
    if (region == 0) {
        if (!CheckAllowed(kCatModifiers, Rule::Host, 0, why)) return false;
    } else {
        if (!RegionOk(region, cvp, why)) return false;
        const Rule rule = ((set | clear) & mods::kRegionModHostOnly) ? Rule::Host : Rule::Own;
        if (!CheckAllowed(kCatModifiers, rule, region, why)) return false;
    }
    wire::Writer w;
    w.u16(cvp).u32(set).u32(clear);
    return Send(kSetRegionMods, w, why);
}

bool SetRegionModValue(int region, int which, double value, std::string* why) {
    if (!GameReady(why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!CheckAllowed(kCatModifiers, Rule::Own, region, why)) return false;
    std::string err;
    if (which < 0 || which > 255 || !mods::ModValueOk(which, value, err)) { SetWhy(why, err.empty() ? "invalid value" : err); return false; }
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(which)).f64(value);
    return Send(kSetRegionModValue, w, why);
}

bool SetMinHexSupply(int level, std::string* why) {
    if (!GameReady(why)) return false;
    if (level < 0 || level > 255) { SetWhy(why, "level must be 0..255"); return false; }
    if (!CheckAllowed(kCatModifiers, Rule::Host, 0, why)) return false;
    wire::Writer w;
    w.u8(static_cast<uint8_t>(level));
    return Send(kSetMinHexSupply, w, why);
}

bool SendModStateSnapshot(std::string* why) { return mods::SendSnapshot(mods::Snapshot(), why); }

bool ClearAllModifiers(std::string* why) {
    mods::ModState s = mods::Snapshot();
    s.regions.clear();
    s.warProtectPairs.clear();
    s.relationLocks.clear();
    s.researchLocks.clear();
    s.global.minHexSupply = 0;
    s.global.worldPeace = mods::WorldPeaceCursor{};
    s.global.massWar = mods::MassWarCursor{};
    return mods::SendSnapshot(s, why);   // policy and cheat words are kept
}

bool SetPolicy(uint32_t clientCategories, uint8_t flags, std::string* why) {
    if (!GameReady(why)) return false;
    if (clientCategories & ~0xFFu) { SetWhy(why, "unknown categories"); return false; }
    if (flags & ~0x07u) { SetWhy(why, "unknown policy flags"); return false; }
    if (!CheckAllowed(kCatAll, Rule::Host, 0, why)) return false;
    wire::Writer w;
    w.u32(clientCategories).u8(flags);
    return Send(kSetPolicy, w, why);
}

} // namespace sc::edits
