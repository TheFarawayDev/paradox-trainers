// ModState: the pure, game-independent part of mods.h (list helpers, defaults, the version 1
// serialisation). Split from mods.cpp so the unit tests (tools/tests/sync_tests.cpp) can check
// replication without the game. The format is documented at the top of mods.cpp.
#include "game/mods.h"
#include "game/mods_wire.h"
#include "net/wire.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

namespace sc::mods {

namespace {
constexpr size_t kMaxListEntries = 8192;   // per list in a snapshot
bool LessWar(const WarProtectPair& x, const WarProtectPair& y) { return std::tie(x.a, x.b) < std::tie(y.a, y.b); }
bool LessRel(const RelationLock& x, const RelationLock& y) { return std::tie(x.a, x.b, x.kind) < std::tie(y.a, y.b, y.kind); }
bool LessRes(const ResearchLock& x, const ResearchLock& y) { return std::tie(x.cvp, x.kind, x.id) < std::tie(y.cvp, y.kind, y.id); }
} // namespace

// ---------------------------------------------------------------- serialisation pieces (mods_wire.h)
namespace wirefmt {
void WriteGlobal(wire::Writer& w, const GlobalMods& g) {
    for (int i = 0; i < kCheatWords; ++i) w.u32(g.ownedMask[i]);
    for (int i = 0; i < kCheatWords; ++i) w.u32(g.value[i]);
    w.u8(g.minHexSupply).u32(g.policy.clientCategories).u8(g.policy.flags);
    w.u8(g.worldPeace.active ? 1 : 0).u16(g.worldPeace.exceptCvp).u16(g.worldPeace.i).u16(g.worldPeace.j);
    w.u8(g.massWar.active ? 1 : 0).u16(g.massWar.targetCvp).u8(g.massWar.mode).u16(g.massWar.i);
}

void WriteRegion(wire::Writer& w, uint16_t cvp, const RegionMods& m) {
    w.u16(cvp).u32(m.flags).f64(m.treasuryFloor).f32(m.civApproval).f32(m.milApproval).u8(m.stance).u8(m.agenda);
    for (uint8_t v : m.initiative) w.u8(v);
    w.u8(m.conquestChoice);
}

void WriteWar(wire::Writer& w, const std::vector<WarProtectPair>& v) {
    w.u16(static_cast<uint16_t>(v.size()));
    for (const auto& p : v) w.u16(p.a).u16(p.b);
}
void WriteRel(wire::Writer& w, const std::vector<RelationLock>& v) {
    w.u16(static_cast<uint16_t>(v.size()));
    for (const auto& l : v) w.u16(l.a).u16(l.b).u8(l.kind).f32(l.value);
}
void WriteRes(wire::Writer& w, const std::vector<ResearchLock>& v) {
    w.u16(static_cast<uint16_t>(v.size()));
    for (const auto& l : v) w.u16(l.cvp).u8(l.kind).u16(l.id);
}
} // namespace wirefmt

using namespace wirefmt;

bool RegionMods::IsDefault() const {
    const RegionMods d{};
    return flags == d.flags && treasuryFloor == d.treasuryFloor && civApproval == d.civApproval &&
           milApproval == d.milApproval && stance == d.stance && agenda == d.agenda &&
           std::memcmp(initiative, d.initiative, sizeof initiative) == 0 && conquestChoice == d.conquestChoice;
}

const char* RegionModName(int bitIndex) {
    static const char* const kNames[kRegionModCount] = {
        "Invincible", "No resupply needed", "Fast movement", "One-day construction", "Build any design",
        "Maximum unit stats", "Auto reinforce", "Instant construction", "Treasury floor", "Freeze approval",
        "Lock AI stance", "Lock AI initiative", "AI colonizes instead of annexing", "War protection",
    };
    return bitIndex >= 0 && bitIndex < kRegionModCount ? kNames[bitIndex] : "Unknown modifier";
}

const RegionMods* FindRegion(const ModState& s, uint16_t cvp) {
    auto it = s.regions.find(cvp);
    return it == s.regions.end() ? nullptr : &it->second;
}

RegionMods& RegionEntry(ModState& s, uint16_t cvp) { return s.regions[cvp]; }

void PruneRegion(ModState& s, uint16_t cvp) {
    auto it = s.regions.find(cvp);
    if (it != s.regions.end() && it->second.IsDefault()) s.regions.erase(it);
}

bool WarProtected(const ModState& s, uint16_t a, uint16_t b) {
    if (const RegionMods* m = FindRegion(s, b); m && (m->flags & kModWarProtected)) return true;
    const WarProtectPair key{std::min(a, b), std::max(a, b)};
    return std::binary_search(s.warProtectPairs.begin(), s.warProtectPairs.end(), key, LessWar);
}

void SetWarProtectPair(ModState& s, uint16_t a, uint16_t b, bool on) {
    const WarProtectPair key{std::min(a, b), std::max(a, b)};
    auto& v = s.warProtectPairs;
    auto it = std::lower_bound(v.begin(), v.end(), key, LessWar);
    const bool present = it != v.end() && it->a == key.a && it->b == key.b;
    if (on && !present) v.insert(it, key);
    if (!on && present) v.erase(it);
}

void SetRelationLock(ModState& s, const RelationLock& lock, bool on) {
    auto& v = s.relationLocks;
    auto it = std::lower_bound(v.begin(), v.end(), lock, LessRel);
    const bool present = it != v.end() && it->a == lock.a && it->b == lock.b && it->kind == lock.kind;
    if (on) {
        if (present) it->value = lock.value;
        else v.insert(it, lock);
    } else if (present) {
        v.erase(it);
    }
}

void SetResearchLock(ModState& s, const ResearchLock& lock, bool on) {
    auto& v = s.researchLocks;
    auto it = std::lower_bound(v.begin(), v.end(), lock, LessRes);
    const bool present = it != v.end() && it->cvp == lock.cvp && it->kind == lock.kind && it->id == lock.id;
    if (on && !present) v.insert(it, lock);
    if (!on && present) v.erase(it);
}

bool ResearchLocked(const ModState& s, uint16_t cvp, uint8_t kind, uint16_t id) {
    const ResearchLock key{cvp, kind, id};
    return std::binary_search(s.researchLocks.begin(), s.researchLocks.end(), key, LessRes);
}

void ResetToDefaults(ModState& s, bool multiplayer) {
    const uint32_t rev = s.revision;
    s = ModState{};
    s.revision = rev;
    if (multiplayer)
        for (int i = 0; i < kCheatWords; ++i) s.global.ownedMask[i] = kMpDefaultOwned[i];
}

std::vector<uint8_t> Serialize(const ModState& s) {
    wire::Writer w;
    WriteGlobal(w, s.global);
    w.u16(static_cast<uint16_t>(std::min<size_t>(s.regions.size(), 0xFFFF)));
    size_t n = 0;
    for (const auto& [cvp, m] : s.regions) {
        if (n++ >= 0xFFFF) break;
        WriteRegion(w, cvp, m);
    }
    WriteWar(w, s.warProtectPairs);
    WriteRel(w, s.relationLocks);
    WriteRes(w, s.researchLocks);
    return std::move(w.raw());
}

bool Deserialize(const std::vector<uint8_t>& blob, ModState& out, std::string& error) {
    wire::Reader r(blob);
    ModState s;
    GlobalMods& g = s.global;
    for (int i = 0; i < kCheatWords; ++i) g.ownedMask[i] = r.u32();
    for (int i = 0; i < kCheatWords; ++i) g.value[i] = r.u32();
    g.minHexSupply = r.u8();
    g.policy.clientCategories = r.u32();
    g.policy.flags = r.u8();
    g.worldPeace.active = r.u8() != 0;
    g.worldPeace.exceptCvp = r.u16();
    g.worldPeace.i = r.u16();
    g.worldPeace.j = r.u16();
    g.massWar.active = r.u8() != 0;
    g.massWar.targetCvp = r.u16();
    g.massWar.mode = r.u8();
    g.massWar.i = r.u16();
    if (!r.ok()) { error = "truncated global state"; return false; }
    if (g.policy.clientCategories & ~0xFFu) { error = "invalid policy categories"; return false; }
    if (g.policy.flags & ~0x07u) { error = "invalid policy flags"; return false; }
    if (g.massWar.mode > 1) { error = "invalid mass war mode"; return false; }

    const uint16_t nr = r.u16();
    for (uint16_t i = 0; i < nr && r.ok(); ++i) {
        const uint16_t cvp = r.u16();
        RegionMods m;
        m.flags = r.u32();
        m.treasuryFloor = r.f64();
        m.civApproval = r.f32();
        m.milApproval = r.f32();
        m.stance = r.u8();
        m.agenda = r.u8();
        for (uint8_t& v : m.initiative) v = r.u8();
        m.conquestChoice = r.u8();
        if (!r.ok()) break;
        if (cvp == 0 || (m.flags & ~kRegionModMask)) { error = "invalid region modifier entry"; return false; }
        if (!std::isfinite(m.treasuryFloor) || !std::isfinite(m.civApproval) || !std::isfinite(m.milApproval)) {
            error = "invalid modifier value";
            return false;
        }
        if (m.conquestChoice > 2) { error = "invalid conquest choice"; return false; }
        s.regions[cvp] = m;
    }
    const uint16_t nw = r.u16();
    if (nw > kMaxListEntries) { error = "too many war protections"; return false; }
    for (uint16_t i = 0; i < nw && r.ok(); ++i) {
        const uint16_t a = r.u16(), b = r.u16();
        if (r.ok() && a && b && a != b) SetWarProtectPair(s, a, b, true);
    }
    const uint16_t nl = r.u16();
    if (nl > kMaxListEntries) { error = "too many relation locks"; return false; }
    for (uint16_t i = 0; i < nl && r.ok(); ++i) {
        RelationLock l;
        l.a = r.u16();
        l.b = r.u16();
        l.kind = r.u8();
        l.value = r.f32();
        if (r.ok() && l.a && l.b && l.a != l.b && l.kind <= 2 && std::isfinite(l.value)) SetRelationLock(s, l, true);
    }
    const uint16_t nq = r.u16();
    if (nq > kMaxListEntries) { error = "too many research locks"; return false; }
    for (uint16_t i = 0; i < nq && r.ok(); ++i) {
        ResearchLock l;
        l.cvp = r.u16();
        l.kind = r.u8();
        l.id = r.u16();
        if (r.ok() && l.cvp && (l.kind == 1 || l.kind == 2)) SetResearchLock(s, l, true);
    }
    if (!r.done()) { error = "malformed state blob"; return false; }
    s.revision = out.revision;
    out = std::move(s);
    return true;
}

} // namespace sc::mods
