// Technology edits (FEATURES_SPEC 2.7, work package WP6): grant / revoke technologies, grant every
// technology up to a level, unlock / lock unit designs, copy known technology between countries and
// replicated research locks. Also the read helpers of the Technology page (levels, known designs and
// the revoke cascade preview).
//
// Payloads (wire::Writer raw mode, little endian; every field is re-validated in apply):
//   kGrantTech       0x0403  u16 cvp, u16 tech (1..count-1), u8 closeNode (0/1)
//   kRevokeTech      0x0404  u16 cvp, u16 tech (1..count-1; tech 0 would wipe design bits)
//   kGrantTechLevel  0x0405  u16 cvp, u8 maxLevel (0 = every level)
//   kUnlockDesign    0x0406  u16 cvp, u16 design
//   kLockDesign      0x0407  u16 cvp, u16 design
//   kCopyKnown       0x0408  u16 srcCvp, u16 dstCvp, u8 designs, u8 techs, u8 copyRegionFlags (each 0/1)
//   kSetResearchLock 0x0409  u16 cvp, u8 kind (1 tech, 2 design), u16 id, u8 enable (0/1)
// Permission rules (apply side, multiplayer; the host may do everything):
//   Own:  kGrantTech, kGrantTechLevel, kUnlockDesign, kCopyKnown (destination country)
//   Own for the sender's own country, host for any other country: kRevokeTech, kLockDesign
//   Host: kSetResearchLock
//
// Game functions (all looked up by signature name, never by RVA; SEH-guarded, dl / pass = 1 only):
//   grant_tech(CRegion*, tech)                  sets the known bit, recurses into Prereq1/2
//   revoke_tech(CRegion*, tech, u8 designs)     clears the bit and (recursively) every known dependent
//                                               tech. Called with designs = 0: with 1 it also clears the
//                                               known bit of EVERY facility, NoBuild and unused design of
//                                               the country (6EA30D..6EA326 jump straight to the btr), so
//                                               RevokeKnown clears only the buildable designs that need a
//                                               lost tech itself (the same test as revoke_tech's own loop)
//   complete_research(CRegion*, node)           called through hooks_ext Original() so research locks
//                                               (our own CompleteResearch handler) never intercept it
//   copy_known_tech(src*, dst*, u8 designs, u8 techs)   also ORs src+0x40 into dst+0x40
//   grant_design_techreqs(CRegion*), research_cancel_node(CRegion*, u8 word, u32 key, u8 recurse)
// Research lists: world + world_off_research_heads + index*24 (node +0x10 next, +0x18 id, +0x1C kind,
// +0x20/+0x24 flag words, +0x2C key), walked under research_list_lock.
//
// Research locks (T7) live in the replicated ModState (mods.h researchLocks). They are enforced by the
// CompleteResearch hook (a locked node is marked cancelled instead of completing), by a day enforcer
// (a locked tech / design that is known again is revoked, one world_recalc for all) and right away when
// a lock is switched on or an apply here grants something.
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/game.h"
#include "game/game_detail.h"
#include "game/hooks_ext.h"
#include "game/mods.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace sc::edits {
namespace {
using namespace detail;

constexpr const char* kLog = "tech";

// ---------------------------------------------------------------- static layout (RE_NOTES "TECHS" /
// "UNIT DESIGNS"; offsets with a signature use it, the rest are struct offsets of high confidence)
constexpr uint64_t kTechCategoryOff = 0x0;     // u8 Category (> 0 = a real technology)
constexpr uint64_t kTechLevelOff = 0x1;        // u8 TechLevel
constexpr uint64_t kDesignUsedOff = 0x20;      // u16, 0 = not a buildable design (revoke_tech skips the req test)
constexpr uint64_t kDesignReqOff = 0x34;       // u16 tech requirement x4 (complete_research / revoke_tech)
constexpr int      kDesignReqCount = 4;
constexpr uint32_t kDesignFacilityBit = 0x1;   // design_off_flags_ec
constexpr uint32_t kDesignNoBuildBit = 0x1000000;   // design_off_flags_f0
constexpr uint64_t kRegionCopyFlagsOff = 0x40; // u64 OR-ed by copy_known_tech
constexpr uint64_t kNodeNext = 0x10, kNodeId = 0x18, kNodeKind = 0x1C, kNodeFlags0 = 0x20, kNodeFlags1 = 0x24, kNodeKey = 0x2C;
constexpr uint32_t kNodeCancelled = 0x80000000u;   // set on both flag words for a locked node (spec 1.5)
constexpr size_t   kStackNodeSize = 0x30;
constexpr int      kMaxListWalk = 65536;

uint64_t TechPrereqOff() { return SigOr("tech_off_prereq1", 4); }
uint64_t DesignKnownOff() { return SigOr("design_off_known_bitset", 0xF8); }
uint64_t DesignFlagsEcOff() { return SigOr("design_off_flags_ec", 0xEC); }
uint64_t DesignFlagsF0Off() { return SigOr("design_off_flags_f0", 0xF0); }

// ---------------------------------------------------------------- table access (any thread, guarded reads)
uintptr_t TechRec(int tech) {
    using namespace game::detail;
    if (tech < 0 || tech >= game::TechCount()) return 0;
    const uintptr_t base = Ptr(g.techTable);
    return base ? base + static_cast<uint64_t>(tech) * g.off.techStride : 0;
}

uintptr_t DesignRec(int design) {
    using namespace game::detail;
    if (design < 1 || design > game::DesignMaxId()) return 0;
    const uintptr_t base = Ptr(g.designTable);
    return base ? base + static_cast<uint64_t>(design) * g.off.designStride : 0;
}

// A real technology: inside the table and Category > 0 (the game's own test, T3 / RefitTo).
bool TechReal(int tech) {
    const uintptr_t t = TechRec(tech);
    return t && game::detail::Rd<uint8_t>(t + kTechCategoryOff, 0) > 0;
}

int TechPrereq(uintptr_t techRec, int k) {
    return game::detail::Rd<int16_t>(techRec + TechPrereqOff() + static_cast<uint64_t>(k) * 2, 0);
}

bool BitSet(uintptr_t bits, int index) {
    if (!bits || index < 0 || index >= game::detail::kMaxRegions) return false;
    const uint64_t word = game::detail::Rd<uint64_t>(bits + static_cast<uint64_t>(index >> 6) * 8, 0);
    return ((word >> (index & 63)) & 1u) != 0;
}

// Country+4 word: the bit index in every known bitset and the research list index.
int RegionWord(uintptr_t region, int fallback) {
    return game::detail::Rd<uint16_t>(region + game::detail::g.off.regionIndex, static_cast<uint16_t>(fallback));
}

bool DesignKnownRaw(uintptr_t region, int regionIdx, int design) {
    const uintptr_t d = DesignRec(design);
    if (!d || !region) return false;
    return BitSet(game::detail::Ptr(d + DesignKnownOff()), RegionWord(region, regionIdx));
}

// The design's own tech requirements, as complete_research / revoke_tech read them.
struct DesignReqs { bool buildable = false; uint16_t req[kDesignReqCount] = {}; };
bool ReadDesignReqs(int design, DesignReqs& out) {
    using namespace game::detail;
    out = DesignReqs{};
    const uintptr_t d = DesignRec(design);
    if (!d || Ptr(d + g.off.designName) == 0) return false;
    const uint32_t ec = Rd<uint32_t>(d + DesignFlagsEcOff(), 0);
    const uint32_t f0 = Rd<uint32_t>(d + DesignFlagsF0Off(), 0);
    out.buildable = !(ec & kDesignFacilityBit) && !(f0 & kDesignNoBuildBit) && Rd<uint16_t>(d + kDesignUsedOff, 0) != 0;
    for (int k = 0; k < kDesignReqCount; ++k) out.req[k] = Rd<uint16_t>(d + kDesignReqOff + static_cast<uint64_t>(k) * 2, 0);
    return true;
}

// ---------------------------------------------------------------- research lists (sim thread)
CRITICAL_SECTION* ResearchListLock() {
    const uintptr_t a = SigAddr("research_list_lock");
    return a && game::detail::CriticalSectionLooksValid(a) ? reinterpret_cast<CRITICAL_SECTION*>(a) : nullptr;
}

struct ListGuard {
    CRITICAL_SECTION* cs;
    explicit ListGuard(CRITICAL_SECTION* c) : cs(c) { if (cs) EnterCriticalSection(cs); }
    ~ListGuard() { if (cs) LeaveCriticalSection(cs); }
    ListGuard(const ListGuard&) = delete;
    ListGuard& operator=(const ListGuard&) = delete;
};

uintptr_t ResearchHead(int regionWord) {
    using namespace game::detail;
    if (!g.world || regionWord < 0 || regionWord >= kMaxRegions) return 0;
    return Ptr(g.world + g.off.researchHeads + static_cast<uint64_t>(regionWord) * g.off.researchStride);
}

// Plain walk (no objects with destructors: SEH). Caller holds the research list lock.
uintptr_t FindNodeGuarded(uintptr_t head, uint8_t kind, int32_t id) {
    __try {
        uintptr_t node = head;
        for (int guard = 0; node && guard < kMaxListWalk; ++guard) {
            if (*reinterpret_cast<const uint8_t*>(node + kNodeKind) == kind && *reinterpret_cast<const int32_t*>(node + kNodeId) == id)
                return node;
            node = *reinterpret_cast<const uintptr_t*>(node + kNodeNext);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// Cancels the queued research node of (kind, id) for this region, both flag words, like event 757D3E.
// Returns true when a node was found (and the cancel calls did not fault).
bool CancelQueuedNode(uintptr_t region, int regionIdx, uint8_t kind, int32_t id) {
    const uintptr_t cancel = SigAddr("research_cancel_node");
    CRITICAL_SECTION* cs = ResearchListLock();
    if (!cancel || !cs) return false;
    uint32_t key = 0;
    bool found = false;
    {
        ListGuard lock(cs);
        const uintptr_t node = FindNodeGuarded(ResearchHead(RegionWord(region, regionIdx)), kind, id);
        if (node) found = SafeRead(node + kNodeKey, key);
    }
    if (!found) return false;
    const bool a = SafeCallVoid(cancel, region, uint8_t{0}, key, uint8_t{0});
    const bool b = SafeCallVoid(cancel, region, uint8_t{1}, key, uint8_t{0});
    return a && b;
}

// complete_research without our own CompleteResearch handler in between.
uintptr_t CompleteResearchFn() {
    const uintptr_t o = game::ext::Original(game::ext::Hook::CompleteResearch);
    return o ? o : SigAddr("complete_research");
}

std::vector<int> DependentsOf(int tech);   // below (shared with the TechDependents view)

// Revokes a technology like event 757D3E but without revoke_tech's design side effect (see the header):
// revoke_tech(R, tech, 0), then btr every buildable design whose requirements include the tech or a
// dependent the country lost. Sim thread, SimLock held. False if the game call faulted.
bool RevokeKnown(uintptr_t region, int regionIdx, int tech) {
    const uintptr_t revoke = SigAddr("revoke_tech");
    const int count = game::TechCount();
    if (!revoke || tech < 1 || tech >= count) return false;
    std::vector<int> knownDeps;
    for (int d : DependentsOf(tech))
        if (game::TechKnown(regionIdx, d)) knownDeps.push_back(d);
    if (!SafeCallVoid(revoke, region, static_cast<int32_t>(tech), uint8_t{0})) return false;
    std::vector<uint8_t> lost(static_cast<size_t>(count), 0);
    lost[static_cast<size_t>(tech)] = 1;
    for (int d : knownDeps)
        if (!game::TechKnown(regionIdx, d)) lost[static_cast<size_t>(d)] = 1;
    const int bit = RegionWord(region, regionIdx);
    if (bit < 0 || bit >= game::detail::kMaxRegions) return true;
    const int maxId = game::DesignMaxId();
    const uint64_t knownOff = DesignKnownOff();
    DesignReqs dr;
    for (int design = 1; design <= maxId; ++design) {
        if (!ReadDesignReqs(design, dr) || !dr.buildable) continue;
        bool needs = false;
        for (int k = 0; k < kDesignReqCount && !needs; ++k) needs = dr.req[k] > 0 && dr.req[k] < count && lost[dr.req[k]];
        if (!needs) continue;
        const uintptr_t bits = game::detail::Ptr(DesignRec(design) + knownOff);
        if (!BitSet(bits, bit)) continue;
        const uintptr_t word = bits + static_cast<uint64_t>(bit >> 6) * 8;
        uint64_t v = 0;
        if (SafeRead(word, v)) SafeWrite(word, v & ~(1ull << (bit & 63)));
    }
    return true;
}

// ---------------------------------------------------------------- research locks
// Enforce one lock now (sim thread / apply). Returns true when game state changed (recalc needed).
bool EnforceLock(const mods::ResearchLock& lock) {
    const int idx = game::RegionIndexFromCvp(lock.cvp);
    if (idx <= 0 || idx > game::RegionMaxIndex() || !game::RegionActive(idx)) return false;
    const uintptr_t r = game::RegionPtr(idx);
    if (!r) return false;
    if (lock.kind == kResearchLockTech) {
        if (lock.id < 1 || lock.id >= game::TechCount() || !game::TechKnown(idx, lock.id)) return false;
        return RevokeKnown(r, idx, lock.id);
    }
    if (lock.kind == kResearchLockDesign) {
        const uintptr_t d = DesignRec(lock.id);
        if (!d) return false;
        const uintptr_t bits = game::detail::Ptr(d + DesignKnownOff());
        const int bit = RegionWord(r, idx);
        if (!BitSet(bits, bit)) return false;
        const uintptr_t word = bits + static_cast<uint64_t>(bit >> 6) * 8;
        uint64_t v = 0;
        if (!SafeRead(word, v)) return false;
        return SafeWrite(word, v & ~(1ull << (bit & 63)));
    }
    return false;
}

// Every lock of one country (after an apply that granted knowledge).
bool EnforceRegionLocks(uint16_t cvp) {
    bool changed = false;
    for (const mods::ResearchLock& l : mods::State().researchLocks)
        if (l.cvp == cvp) changed |= EnforceLock(l);
    return changed;
}

bool Locked(uint16_t cvp, uint8_t kind, int id) {
    return id >= 0 && id <= 0xFFFF && mods::ResearchLocked(mods::State(), cvp, kind, static_cast<uint16_t>(id));
}

// Day enforcer (spec section 5: after WP2 / WP3 / WP4, then one world_recalc).
void ResearchLockDay(int32_t) {
    const mods::ModState& s = mods::State();
    if (s.researchLocks.empty()) return;
    bool changed = false;
    for (const mods::ResearchLock& l : s.researchLocks) changed |= EnforceLock(l);
    if (changed) mods::RequestRecalc();
}

// CompleteResearch hook (sim thread): a locked node is marked cancelled instead of completing.
bool OnCompleteResearch(uintptr_t region, uintptr_t node) {
    const mods::ModState& s = mods::State();
    if (s.researchLocks.empty() || !region || !node) return false;
    uint16_t word = 0;
    uint8_t kind = 0;
    int32_t id = 0;
    if (!SafeRead(region + game::detail::g.off.regionIndex, word) || !SafeRead(node + kNodeKind, kind) || !SafeRead(node + kNodeId, id))
        return false;
    if (id < 0 || id > 0xFFFF) return false;
    const uint16_t cvp = game::RegionCvpId(word);
    if (!cvp || !mods::ResearchLocked(s, cvp, kind, static_cast<uint16_t>(id))) return false;
    uint32_t f0 = 0, f1 = 0;
    if (!SafeRead(node + kNodeFlags0, f0) || !SafeRead(node + kNodeFlags1, f1)) return false;
    if (!SafeWrite(node + kNodeFlags0, f0 | kNodeCancelled) || !SafeWrite(node + kNodeFlags1, f1 | kNodeCancelled)) return false;
    SC_DEBUG(kLog, "research lock: %s of %s cancelled", kind == kResearchLockTech ? TechLabel(id).c_str() : DesignLabel(id).c_str(),
             RegionLabel(cvp).c_str());
    return true;
}

// ---------------------------------------------------------------- shared apply checks
bool TechCaps(std::string& error) {
    if (!game::Caps().tech) { error = "technology edits are unavailable on this PC"; return false; }
    return true;
}

bool NeedFn(uintptr_t fn, const char* sig, std::string& error) {
    if (fn) return true;
    error = Printf("the game function %s did not resolve on this PC", sig);
    return false;
}

bool TechInRange(int tech, std::string& error) {
    const int count = game::TechCount();
    if (tech < 1 || tech >= count) { error = Printf("tech %d out of range (1..%d)", tech, count - 1); return false; }
    return true;
}

bool DesignInRange(int design, std::string& error) {
    if (design < 1 || design > game::DesignMaxId() || !game::DesignValid(design)) {
        error = Printf("design %d does not exist", design);
        return false;
    }
    return true;
}

bool Flag01(uint8_t v, std::string& error) {
    if (v <= 1) return true;
    error = "malformed payload";
    return false;
}

// Own for the sender's own country, host-only for every other country ("O / H").
Rule OwnOrHost(const sync::Command& c, int targetIdx) {
    return targetIdx == static_cast<int>(c.sourceRegion) ? Rule::Own : Rule::Host;
}

void Recalc() { game::act::Recalculate(); }

// ---------------------------------------------------------------- kGrantTech
bool ApplyGrantTech(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t tech = r.u16();
    const uint8_t close = r.u8();
    if (Malformed(r, error) || !Flag01(close, error)) return false;
    if (!TechCaps(error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatTechnology, idx, error)) return false;
    if (!TechInRange(tech, error)) return false;
    if (!TechReal(tech)) { error = Printf("tech %u is an unused slot", static_cast<unsigned>(tech)); return false; }
    if (Locked(cvp, kResearchLockTech, tech)) { error = TechLabel(tech) + " has a research lock for " + RegionLabel(cvp); return false; }
    const uintptr_t grant = SigAddr("grant_tech");
    if (!NeedFn(grant, "grant_tech", error)) return false;
    const uintptr_t region = game::RegionPtr(idx);
    if (!region) { error = "the country has no game record"; return false; }

    game::SimLock lock;
    if (!SafeCallVoid(grant, region, static_cast<int32_t>(tech))) { error = "the game faulted while granting the technology"; return false; }
    if (close) {
        // Finish the open research project of this tech (kind 1), as the daily research update would.
        const uintptr_t complete = CompleteResearchFn();
        CRITICAL_SECTION* cs = ResearchListLock();
        if (complete && cs) {
            ListGuard guard(cs);
            const uintptr_t node = FindNodeGuarded(ResearchHead(RegionWord(region, idx)), kResearchLockTech, tech);
            if (node && !SafeCallVoid(complete, region, node)) SC_WARN(kLog, "complete_research faulted for %s", TechLabel(tech).c_str());
        }
    }
    EnforceRegionLocks(cvp);   // prerequisites granted on the way may be locked
    Recalc();
    return true;
}

std::string DescribeGrantTech(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t tech = r.u16();
    const uint8_t close = r.u8();
    if (!r.done()) return "Grant technology (malformed)";
    return Printf("Granted %s to %s%s", TechLabel(tech).c_str(), RegionLabel(cvp).c_str(), close ? " and finished its research" : "");
}

// ---------------------------------------------------------------- kRevokeTech
bool ApplyRevokeTech(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t tech = r.u16();
    if (Malformed(r, error)) return false;
    if (!TechCaps(error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, OwnOrHost(c, idx), kCatTechnology, idx, error)) return false;
    if (!TechInRange(tech, error)) return false;   // strict: tech 0 would wipe every design bit
    const uintptr_t revoke = SigAddr("revoke_tech");
    if (!NeedFn(revoke, "revoke_tech", error)) return false;
    const uintptr_t region = game::RegionPtr(idx);
    if (!region) { error = "the country has no game record"; return false; }

    game::SimLock lock;
    CancelQueuedNode(region, idx, kResearchLockTech, tech);   // a queued project would re-grant it
    if (!RevokeKnown(region, idx, tech)) {
        error = "the game faulted while revoking the technology";
        return false;
    }
    Recalc();
    return true;
}

std::string DescribeRevokeTech(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t tech = r.u16();
    if (!r.done()) return "Revoke technology (malformed)";
    return "Revoked " + TechLabel(tech) + " from " + RegionLabel(cvp);
}

// ---------------------------------------------------------------- kGrantTechLevel
bool ApplyGrantTechLevel(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t maxLevel = r.u8();
    if (Malformed(r, error)) return false;
    if (!TechCaps(error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatTechnology, idx, error)) return false;
    const uintptr_t grant = SigAddr("grant_tech");
    if (!NeedFn(grant, "grant_tech", error)) return false;
    const uintptr_t region = game::RegionPtr(idx);
    if (!region) { error = "the country has no game record"; return false; }

    game::SimLock lock;
    const int count = game::TechCount();
    int granted = 0;
    for (int t = 1; t < count; ++t) {
        const uintptr_t rec = TechRec(t);
        if (!rec || game::detail::Rd<uint8_t>(rec + kTechCategoryOff, 0) == 0) continue;
        if (maxLevel != 0 && game::detail::Rd<uint8_t>(rec + kTechLevelOff, 0xFF) > maxLevel) continue;
        if (Locked(cvp, kResearchLockTech, t) || game::TechKnown(idx, t)) continue;
        // Never Tech+0x30 (the global e=mc2 side effect): grant_tech only sets this country's bit.
        if (!SafeCallVoid(grant, region, static_cast<int32_t>(t))) { error = "the game faulted while granting technologies"; break; }
        ++granted;
    }
    EnforceRegionLocks(cvp);
    Recalc();
    SC_DEBUG(kLog, "GrantTechLevel(%s, %u): %d granted", RegionLabel(cvp).c_str(), static_cast<unsigned>(maxLevel), granted);
    return error.empty();
}

std::string DescribeGrantTechLevel(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t maxLevel = r.u8();
    if (!r.done()) return "Grant technologies (malformed)";
    if (maxLevel == 0) return "Granted every technology to " + RegionLabel(cvp);
    return Printf("Granted every technology up to level %u to %s", static_cast<unsigned>(maxLevel), RegionLabel(cvp).c_str());
}

// ---------------------------------------------------------------- kUnlockDesign
bool ApplyUnlockDesign(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    if (Malformed(r, error)) return false;
    if (!TechCaps(error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatTechnology, idx, error)) return false;
    if (!DesignInRange(design, error)) return false;
    if (Locked(cvp, kResearchLockDesign, design)) { error = DesignLabel(design) + " has a research lock for " + RegionLabel(cvp); return false; }
    const uintptr_t complete = CompleteResearchFn();
    if (!NeedFn(complete, "complete_research", error)) return false;
    const uintptr_t reqs = SigAddr("grant_design_techreqs");
    if (!NeedFn(reqs, "grant_design_techreqs", error)) return false;
    const uintptr_t region = game::RegionPtr(idx);
    if (!region) { error = "the country has no game record"; return false; }

    game::SimLock lock;
    // A zeroed stand-alone design node: complete_research sets the design bit, the last-design field
    // and the RefitTo design; it is never linked into the research list.
    alignas(16) uint8_t node[kStackNodeSize] = {};
    const int32_t id = design;
    std::memcpy(node + kNodeId, &id, sizeof id);
    node[kNodeKind] = kResearchLockDesign;
    if (!SafeCallVoid(complete, region, reinterpret_cast<uintptr_t>(node))) { error = "the game faulted while unlocking the design"; return false; }
    if (!SafeCallVoid(reqs, region)) SC_WARN(kLog, "grant_design_techreqs faulted for %s", RegionLabel(cvp).c_str());
    EnforceRegionLocks(cvp);
    Recalc();
    return true;
}

std::string DescribeUnlockDesign(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    if (!r.done()) return "Unlock design (malformed)";
    return "Unlocked " + DesignLabel(design) + " for " + RegionLabel(cvp);
}

// ---------------------------------------------------------------- kLockDesign
bool ApplyLockDesign(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    if (Malformed(r, error)) return false;
    if (!TechCaps(error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, OwnOrHost(c, idx), kCatTechnology, idx, error)) return false;
    if (!DesignInRange(design, error)) return false;
    const uintptr_t region = game::RegionPtr(idx);
    if (!region) { error = "the country has no game record"; return false; }

    game::SimLock lock;
    CancelQueuedNode(region, idx, kResearchLockDesign, design);
    // btr the country's bit; existing units of the design stay.
    mods::ResearchLock asLock;
    asLock.cvp = cvp;
    asLock.kind = kResearchLockDesign;
    asLock.id = design;
    EnforceLock(asLock);
    Recalc();
    return true;
}

std::string DescribeLockDesign(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    if (!r.done()) return "Lock design (malformed)";
    return "Locked " + DesignLabel(design) + " for " + RegionLabel(cvp);
}

// ---------------------------------------------------------------- kCopyKnown
bool ApplyCopyKnown(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t srcCvp = r.u16();
    const uint16_t dstCvp = r.u16();
    const uint8_t designs = r.u8();
    const uint8_t techs = r.u8();
    const uint8_t flags = r.u8();
    if (Malformed(r, error) || !Flag01(designs, error) || !Flag01(techs, error) || !Flag01(flags, error)) return false;
    if (!designs && !techs && !flags) { error = "nothing to copy"; return false; }
    if (!TechCaps(error)) return false;
    const int src = RegionFromCvp(srcCvp, error, "source");
    if (!src) return false;
    const int dst = RegionFromCvp(dstCvp, error, "destination");
    if (!dst) return false;
    if (src == dst) { error = "source and destination are the same country"; return false; }
    if (!Permit(c, Rule::Own, kCatTechnology, dst, error)) return false;
    const uintptr_t copy = SigAddr("copy_known_tech");
    if (!NeedFn(copy, "copy_known_tech", error)) return false;
    const uintptr_t s = game::RegionPtr(src), d = game::RegionPtr(dst);
    if (!s || !d) { error = "a country has no game record"; return false; }

    game::SimLock lock;
    uint64_t saved = 0;
    if (!SafeRead(d + kRegionCopyFlagsOff, saved)) { error = "the destination country could not be read"; return false; }
    if (!SafeCallVoid(copy, s, d, designs, techs)) { error = "the game faulted while copying"; return false; }
    if (!flags && !SafeWrite(d + kRegionCopyFlagsOff, saved)) SC_WARN(kLog, "CopyKnown: restoring the region flags failed");
    EnforceRegionLocks(dstCvp);
    Recalc();
    return true;
}

std::string DescribeCopyKnown(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t srcCvp = r.u16();
    const uint16_t dstCvp = r.u16();
    const uint8_t designs = r.u8();
    const uint8_t techs = r.u8();
    const uint8_t flags = r.u8();
    if (!r.done()) return "Copy known technology (malformed)";
    std::string what = techs && designs ? "technologies and designs" : techs ? "technologies" : designs ? "designs" : "capability flags";
    if (flags && (techs || designs)) what += " with capability flags";
    return "Copied " + what + " from " + RegionLabel(srcCvp) + " to " + RegionLabel(dstCvp);
}

// ---------------------------------------------------------------- kSetResearchLock
bool ApplySetResearchLock(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t kind = r.u8();
    const uint16_t id = r.u16();
    const uint8_t enable = r.u8();
    if (Malformed(r, error) || !Flag01(enable, error)) return false;
    if (kind != kResearchLockTech && kind != kResearchLockDesign) { error = Printf("unknown lock kind %u", static_cast<unsigned>(kind)); return false; }
    if (!TechCaps(error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Host, kCatTechnology, idx, error)) return false;
    if (kind == kResearchLockTech) {
        if (!TechInRange(id, error)) return false;
        if (enable && !SigAddr("revoke_tech")) { error = "the game function revoke_tech did not resolve on this PC"; return false; }
    } else if (!DesignInRange(id, error)) {
        return false;
    }
    mods::ResearchLock lock;
    lock.cvp = cvp;
    lock.kind = kind;
    lock.id = id;
    mods::Edit([&](mods::ModState& s) { mods::SetResearchLock(s, lock, enable != 0); });
    if (enable) {
        // Same effect as the next day enforcer, applied right away (identical on every PC).
        game::SimLock sim;
        if (EnforceLock(lock)) Recalc();
    }
    return true;
}

std::string DescribeSetResearchLock(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t kind = r.u8();
    const uint16_t id = r.u16();
    const uint8_t enable = r.u8();
    if (!r.done()) return "Research lock (malformed)";
    const std::string what = kind == kResearchLockDesign ? DesignLabel(id) : TechLabel(id);
    return Printf("Research lock %s: %s for %s", enable ? "on" : "off", what.c_str(), RegionLabel(cvp).c_str());
}

// ---------------------------------------------------------------- submit-side helpers
bool TechSubmitReady(const char* feature, const char* sig, std::string* why) {
    if (!GameReady(why)) return false;
    return Need(game::Caps().tech && (!sig || SigAddr(sig) != 0), feature, why);
}

bool TechIdOk(int tech, std::string* why) {
    const int count = game::TechCount();
    if (tech < 1 || tech >= count || tech > 0xFFFF) { SetWhy(why, Printf("tech %d out of range", tech)); return false; }
    if (!TechReal(tech)) { SetWhy(why, Printf("tech %d is an unused slot", tech)); return false; }
    return true;
}

bool DesignIdOk(int design, std::string* why) {
    if (design < 1 || design > game::DesignMaxId() || design > 0xFFFF || !game::DesignValid(design)) {
        SetWhy(why, Printf("design %d does not exist", design));
        return false;
    }
    return true;
}

bool LockedNow(int region, uint8_t kind, int id) {
    if (id < 0 || id > 0xFFFF) return false;
    const mods::ModState s = mods::Snapshot();
    return mods::ResearchLocked(s, game::RegionCvpId(region), kind, static_cast<uint16_t>(id));
}

Rule OwnOrHostUi(int region) { return region == game::PlayerRegion() ? Rule::Own : Rule::Host; }

// ---------------------------------------------------------------- dependents cache (static tech data)
struct DepCache {
    std::mutex mu;
    uintptr_t table = 0;
    int count = -1;
    std::vector<std::vector<int>> children;   // tech -> techs that list it as Prereq1 / Prereq2
};
DepCache& Deps() {
    static DepCache c;
    return c;
}

// Techs revoke_tech would also take (every tech that lists it as Prereq1 / Prereq2, transitively).
// Static tech data, cached; any thread. Sorted ids.
std::vector<int> DependentsOf(int tech) {
    std::vector<int> out;
    const int count = game::TechCount();
    if (tech < 1 || tech >= count) return out;
    DepCache& c = Deps();
    std::lock_guard<std::mutex> lk(c.mu);
    const uintptr_t table = game::detail::Ptr(game::detail::g.techTable);
    if (c.table != table || c.count != count) {
        c.table = table;
        c.count = count;
        c.children.assign(static_cast<size_t>(count), {});
        for (int t = 1; t < count; ++t) {
            const uintptr_t rec = TechRec(t);
            if (!rec || game::detail::Rd<uint8_t>(rec + kTechCategoryOff, 0) == 0) continue;   // revoke_tech skips these too
            for (int k = 0; k < 2; ++k) {
                const int p = TechPrereq(rec, k);
                if (p > 0 && p < count && p != t) c.children[static_cast<size_t>(p)].push_back(t);
            }
        }
    }
    std::vector<uint8_t> seen(static_cast<size_t>(count), 0);
    std::vector<int> queue{tech};
    seen[static_cast<size_t>(tech)] = 1;
    for (size_t i = 0; i < queue.size(); ++i) {
        for (int ch : c.children[static_cast<size_t>(queue[i])]) {
            if (seen[static_cast<size_t>(ch)]) continue;
            seen[static_cast<size_t>(ch)] = 1;
            queue.push_back(ch);
            out.push_back(ch);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

// ================================================================ views (UI thread)
int TechLevel(int tech) {
    const uintptr_t t = TechRec(tech);
    uint8_t v = 0;
    if (!t || !SafeRead(t + kTechLevelOff, v)) return -1;
    return v;
}

bool DesignKnown(int region, int design) {
    if (region <= 0 || region > game::RegionMaxIndex()) return false;
    return DesignKnownRaw(game::RegionPtr(region), region, design);
}

std::vector<int> TechDependents(int tech) { return DependentsOf(tech); }

std::vector<int> DesignsNeedingTech(int tech) {
    std::vector<int> out;
    const int count = game::TechCount();
    if (tech < 1 || tech >= count) return out;
    // Designs RevokeKnown clears: buildable designs that list the tech or one of its
    // dependents among their four requirements.
    std::vector<uint8_t> lost(static_cast<size_t>(count), 0);
    lost[static_cast<size_t>(tech)] = 1;
    for (int t : TechDependents(tech)) lost[static_cast<size_t>(t)] = 1;
    const int maxId = game::DesignMaxId();
    DesignReqs dr;
    for (int d = 1; d <= maxId; ++d) {
        if (!ReadDesignReqs(d, dr) || !dr.buildable) continue;
        for (int k = 0; k < kDesignReqCount; ++k) {
            const int q = dr.req[k];
            if (q > 0 && q < count && lost[static_cast<size_t>(q)]) {
                out.push_back(d);
                break;
            }
        }
    }
    return out;
}

// ================================================================ submitters (UI thread)
bool GrantTech(int region, int tech, bool closeNode, std::string* why) {
    if (!TechSubmitReady("Granting technologies", "grant_tech", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!TechIdOk(tech, why)) return false;
    if (LockedNow(region, kResearchLockTech, tech)) { SetWhy(why, TechLabel(tech) + " has a research lock"); return false; }
    if (!closeNode && game::TechKnown(region, tech)) { SetWhy(why, TechLabel(tech) + " is already known"); return false; }
    if (!CheckAllowed(kCatTechnology, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u16(static_cast<uint16_t>(tech)).u8(closeNode ? 1 : 0);
    return Send(kGrantTech, w, why);
}

bool RevokeTech(int region, int tech, std::string* why) {
    if (!TechSubmitReady("Revoking technologies", "revoke_tech", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    const int count = game::TechCount();
    if (tech < 1 || tech >= count || tech > 0xFFFF) { SetWhy(why, Printf("tech %d out of range", tech)); return false; }
    if (!game::TechKnown(region, tech)) { SetWhy(why, TechLabel(tech) + " is not known"); return false; }
    if (!CheckAllowed(kCatTechnology, OwnOrHostUi(region), region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u16(static_cast<uint16_t>(tech));
    return Send(kRevokeTech, w, why);
}

bool GrantTechLevel(int region, int maxLevel, std::string* why) {
    if (!TechSubmitReady("Granting technologies", "grant_tech", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (maxLevel < 0 || maxLevel > 255) { SetWhy(why, Printf("level %d out of range (0..255)", maxLevel)); return false; }
    if (!CheckAllowed(kCatTechnology, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(maxLevel));
    return Send(kGrantTechLevel, w, why);
}

bool UnlockDesign(int region, int design, std::string* why) {
    if (!TechSubmitReady("Unlocking designs", "grant_design_techreqs", why)) return false;
    if (!CompleteResearchFn()) { SetWhy(why, "Unlocking designs is unavailable (signatures did not resolve for this game build)"); return false; }
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!DesignIdOk(design, why)) return false;
    if (LockedNow(region, kResearchLockDesign, design)) { SetWhy(why, DesignLabel(design) + " has a research lock"); return false; }
    if (DesignKnown(region, design)) { SetWhy(why, DesignLabel(design) + " is already available"); return false; }
    if (!CheckAllowed(kCatTechnology, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u16(static_cast<uint16_t>(design));
    return Send(kUnlockDesign, w, why);
}

bool LockDesign(int region, int design, std::string* why) {
    if (!TechSubmitReady("Locking designs", "design_off_known_bitset", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!DesignIdOk(design, why)) return false;
    if (!DesignKnown(region, design)) { SetWhy(why, DesignLabel(design) + " is not available to this country"); return false; }
    if (!CheckAllowed(kCatTechnology, OwnOrHostUi(region), region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u16(static_cast<uint16_t>(design));
    return Send(kLockDesign, w, why);
}

bool CopyKnown(int src, int dst, bool designs, bool techs, bool copyRegionFlags, std::string* why) {
    if (!TechSubmitReady("Copying technology", "copy_known_tech", why)) return false;
    uint16_t srcCvp = 0, dstCvp = 0;
    if (!RegionOk(src, srcCvp, why, "source")) return false;
    if (!RegionOk(dst, dstCvp, why, "destination")) return false;
    if (src == dst) { SetWhy(why, "choose two different countries"); return false; }
    if (!designs && !techs && !copyRegionFlags) { SetWhy(why, "nothing selected to copy"); return false; }
    if (!CheckAllowed(kCatTechnology, Rule::Own, dst, why)) return false;
    wire::Writer w;
    w.u16(srcCvp).u16(dstCvp).u8(designs ? 1 : 0).u8(techs ? 1 : 0).u8(copyRegionFlags ? 1 : 0);
    return Send(kCopyKnown, w, why);
}

bool SetResearchLock(int region, int kind, int id, bool enable, std::string* why) {
    if (!TechSubmitReady("Research locks", kind == kResearchLockTech ? "revoke_tech" : nullptr, why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (kind == kResearchLockTech) {
        if (!TechIdOk(id, why)) return false;
    } else if (kind == kResearchLockDesign) {
        if (!DesignIdOk(id, why)) return false;
    } else {
        SetWhy(why, Printf("unknown lock kind %d", kind));
        return false;
    }
    if (LockedNow(region, static_cast<uint8_t>(kind), id) == enable) {
        SetWhy(why, enable ? "the research lock is already on" : "there is no research lock to remove");
        return false;
    }
    if (!CheckAllowed(kCatTechnology, Rule::Host, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(kind)).u16(static_cast<uint16_t>(id)).u8(enable ? 1 : 0);
    return Send(kSetResearchLock, w, why);
}

// ================================================================ registration (edits::Register, WP6)
namespace detail {
void RegisterTechCommands() {
    const sync::CommandType types[] = {
        {kGrantTech,       "Grant technology",        &ApplyGrantTech,       &DescribeGrantTech},
        {kRevokeTech,      "Revoke technology",       &ApplyRevokeTech,      &DescribeRevokeTech},
        {kGrantTechLevel,  "Grant technologies",      &ApplyGrantTechLevel,  &DescribeGrantTechLevel},
        {kUnlockDesign,    "Unlock design",           &ApplyUnlockDesign,    &DescribeUnlockDesign},
        {kLockDesign,      "Lock design",             &ApplyLockDesign,      &DescribeLockDesign},
        {kCopyKnown,       "Copy known technology",   &ApplyCopyKnown,       &DescribeCopyKnown},
        {kSetResearchLock, "Research lock",           &ApplySetResearchLock, &DescribeSetResearchLock},
    };
    for (const auto& t : types) sync::RegisterCommand(t);
    mods::AddDayEnforcer(&ResearchLockDay);
    game::ext::SetCompleteResearchHandler(&OnCompleteResearch);
    SC_INFO(kLog, "Technology commands registered (grant=%d revoke=%d complete=%d copy=%d cancel=%d list_lock=%d hook=%d)",
            SigAddr("grant_tech") != 0, SigAddr("revoke_tech") != 0, CompleteResearchFn() != 0, SigAddr("copy_known_tech") != 0,
            SigAddr("research_cancel_node") != 0, ResearchListLock() != nullptr,
            game::ext::Installed(game::ext::Hook::CompleteResearch));
}
} // namespace detail

} // namespace sc::edits
