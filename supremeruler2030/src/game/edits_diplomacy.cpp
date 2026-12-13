// Diplomacy edits (FEATURES_SPEC 2.3, WP3): commands 0x0501..0x050C, the DeclareWar handler (war
// protection), the world-peace / mass-war cursors (slice enforcer), the protection + relation-lock day
// enforcer, the "Diplomacy" watchdog section and the read helpers of edits.h used by the Diplomacy page.
//
// Payloads (wire::Writer raw mode, little endian):
//   kSetTreaty               u16 a, u16 b, u8 id (1..127), u8 enable, u8 flags (TreatyFlag)
//   kDeclareWar              u16 a, u16 b, u8 noPenalty
//   kMakePeace               u16 a, u16 b, u8 kind (PeaceKind)
//   kWorldPeace              u16 exceptCvp (0 none, 0xFFFF stops a running world peace)
//   kCancelTreaty            u16 a, u16 b, u8 id (0xFF all), u8 noPenalty, u8 mutual, u8 clearMessages
//   kSetSanction             u16 a, u16 b, u8 enable
//   kWorldMarketMember       u16 cvp, u8 join
//   kSetIntegrity            u16 cvp, u8 which (IntegrityKind), f32 value
//   kAdjustWarJustification  u16 owner, u16 other, f32 delta (-10..10)
//   kSetWarProtection        u16 a, u16 b (0 = nobody may attack a), u8 enable
//   kSetRelationLock         u16 a, u16 b, u8 kind (0..2), f32 value, u8 enable, u8 symmetric
//   kMassWar                 u16 target (0 stops a running mass war), u8 mode (MassWarMode)
// Rules: O(A) for the pair edits (the acting side A must be the submitter's country unless the host
// widened the policy), O for single-country edits, H for world peace, mass war, protections and locks.
//
// Every game function is called with dl = 1 (commit pass) only, SEH-guarded, on the sim thread (or under
// SimLock while paused in single player). Signatures: docs/sigs_features.ini, Diplomacy group, plus
// set_sanction (Cheats group) and the existing treaty / off_war_bitset / off_treaty_bitsets.
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/game.h"
#include "game/game_detail.h"
#include "game/hooks_ext.h"
#include "game/mods.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace sc::edits {

namespace {
using namespace detail;
using game::detail::Ptr;
using game::detail::Rd;

constexpr const char* kLog = "diplomacy";
constexpr int kMaxIdx = 1024;                // Region*[1024]; bitsets are 1024 bits (u64[16])
constexpr int kMaxTreatyId = 127;            // ids >= 0x80 are not treaties (0x85 is the ceasefire bitset)
constexpr int kTreatyPeace = 6;
constexpr int kTreatyCeasefire = 3;
constexpr int kTreatyNoCancel = 0x5E;        // never cancelled individually (spec D5)
constexpr uint16_t kStopCursor = 0xFFFF;     // kWorldPeace exceptCvp that stops the cursor
// Sanctions bitset pointer. No signature: set_sanction's own console caller ('cheat sanction', 528EF7)
// reads Region+0xA610 as u64* and tests the target's bit; set_sanction (79B7B0) is resolved by sig.
constexpr uint64_t kOffSanctions = 0xA610;
// Cursor budgets per slice (rule 1.1.7): bounded and identical on every PC.
constexpr int kPeacePairsPerSlice = 256;     // active pairs examined
constexpr int kPeaceOpsPerSlice = 32;        // pairs brought to peace (up to ~6 game calls each)
constexpr int kMassWarCallsPerSlice = 64;    // declare_war calls

// ---------------------------------------------------------------- signatures
uintptr_t FnEither(const char* a, const char* b) {
    const uintptr_t p = SigAddr(a);
    return p ? p : SigAddr(b);
}
uintptr_t TreatyFn() { return FnEither("treaty", "treaty_fn"); }
uintptr_t DeclareWarFn() { return FnEither("declare_war", "declare_war_fn"); }
uintptr_t EndHostilitiesFn() { return FnEither("end_hostilities", "end_hostilities_fn"); }
uintptr_t CancelTreatyFn() { return FnEither("cancel_treaty", "cancel_treaty_fn"); }
uintptr_t CancelAllFn() { return FnEither("cancel_all_treaties", "cancel_all_treaties_fn"); }
uintptr_t ClearMessagesFn() { return FnEither("clear_dip_messages", "clear_dip_messages_fn"); }
uintptr_t SanctionFn() { return SigAddr("set_sanction"); }
uintptr_t WmMembershipFn() { return FnEither("set_wm_membership", "set_wm_membership_fn"); }
uintptr_t AdjustWjFn() { return FnEither("adjust_war_justification", "adjust_war_justification_fn"); }
uint64_t OffWar() { return SigOr("off_war_bitset", 0xA600); }
uint64_t OffTreaties() { return SigOr("off_treaty_bitsets", 0x1A3B0); }
uint64_t OffWmMember() { return SigOr("off_wm_member", 0); }
uint64_t OffIntegrity(int which) {
    switch (which) {
    case kIntegrityTreaty: return SigOr("off_treaty_integrity", 0);
    case kIntegrityTreatyMod: return SigOr("off_treaty_integrity_mod", 0);
    case kIntegrityWorld: return SigOr("off_world_integrity", 0);
    default: return 0;
    }
}

// ---------------------------------------------------------------- game reads (any thread, guarded)
bool BitIn(uintptr_t region, uint64_t off, int bit) {
    if (!region || !off || bit < 0 || bit >= kMaxIdx) return false;
    const uintptr_t bits = Ptr(region + off);   // lazily allocated u64[16], NULL = all zero
    if (!bits) return false;
    const uint64_t word = Rd<uint64_t>(bits + static_cast<uint64_t>(bit >> 6) * 8, 0);
    return ((word >> (bit & 63)) & 1) != 0;
}
bool WarBit(int a, int b) { return BitIn(game::RegionPtr(a), OffWar(), b); }
bool AtWarEither(int a, int b) { return WarBit(a, b) || WarBit(b, a); }
bool TreatyBit(int a, int b, int id) {
    if (id < 1 || id > kMaxTreatyId) return false;
    return BitIn(game::RegionPtr(a), OffTreaties() + static_cast<uint64_t>(id) * 8, b);
}

// RTreaty record (0x20 bytes) of a treaty id; 0 when the table is missing or the id has no heading.
uintptr_t TreatyRecord(int id) {
    if (id < 1 || id > kMaxTreatyId) return 0;
    const uintptr_t table = Ptr(SigAddr("rtreaties_table"));
    if (!table) return 0;
    const uintptr_t rec = table + static_cast<uintptr_t>(id) * 0x20;
    return Ptr(rec + 0x10) ? rec : 0;
}

bool PrintableName(const std::string& s) {
    if (s.size() < 2 || s.size() > 63) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return c >= 0x20 && c < 0x7F; });
}

std::string TreatyName(int id) {
    if (id == kAllTreaties) return "every treaty";
    const uintptr_t rec = TreatyRecord(id);
    if (rec) {
        std::string s = game::detail::ReadCString(Ptr(rec + 0x10), 64);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
        if (PrintableName(s)) return s;
    }
    return "treaty " + std::to_string(id);
}

const char* IntegrityName(int which) {
    switch (which) {
    case kIntegrityTreaty: return "treaty integrity";
    case kIntegrityTreatyMod: return "treaty integrity modifier";
    case kIntegrityWorld: return "world integrity";
    default: return "integrity";
    }
}

const char* RelationKind(int kind) {
    switch (kind) {
    case 0: return "diplomatic relation";
    case 1: return "civilian relation";
    case 2: return "war justification";
    default: return "relation";
    }
}

bool IntegrityInRange(int which, float v) {
    if (!std::isfinite(v)) return false;
    if (which == kIntegrityTreatyMod) return v >= -1.0f && v <= 1.0f;
    return v >= 0.0f && v <= 1.0f;
}
bool RelationValueOk(float v) { return std::isfinite(v) && std::fabs(v) <= 1e6f; }
// Event-log numbers: never "-0.000" (FormatNumber prints 3 decimals).
double NormZeroD(double v) { return std::fabs(v) < 0.0005 ? 0.0 : v; }

// ---------------------------------------------------------------- game calls (sim thread / SimLock)
bool CallTreaty(int a, int b, int id, bool enable, uint8_t pk, uint8_t fx, uint8_t silent) {
    const uintptr_t ra = game::RegionPtr(a);
    if (!ra) return false;
    // SetTreaty(rcx A, dl pass, r8d id, r9b enable, [20] i32 other, [28] u8 packaged, [30] u8 effects, [38] u8 silent)
    return SafeCallVoid(TreatyFn(), ra, uint8_t{1}, static_cast<int32_t>(id), static_cast<uint8_t>(enable ? 1 : 0),
                        static_cast<int32_t>(b), pk, fx, silent);
}

// D1 steps 3-4: force a treaty between a and b (both directions unless oneWay).
bool ForceTreaty(int a, int b, int id, bool enable, uint8_t flags, std::string& error) {
    const uint8_t pk = (flags & kTreatyIncludePackaged) ? 1 : 0;
    const uint8_t fx = (flags & kTreatyApplyEffects) ? 1 : 0;
    const uint8_t silent = (flags & kTreatySilent) ? 1 : 0;
    const bool oneWay = (flags & kTreatyOneWay) != 0;
    // A stale peace bit while at war would make the game treat the new peace as a no-op: clear it first.
    if (id == kTreatyPeace && enable && AtWarEither(a, b)) {
        if (TreatyBit(a, b, kTreatyPeace)) CallTreaty(a, b, kTreatyPeace, false, 0, 0, 1);
        if (TreatyBit(b, a, kTreatyPeace)) CallTreaty(b, a, kTreatyPeace, false, 0, 0, 1);
    }
    if (!CallTreaty(a, b, id, enable, pk, fx, silent)) { error = "the game faulted while changing the treaty"; return false; }
    if (!oneWay && !CallTreaty(b, a, id, enable, pk, fx, silent)) {
        error = "the game faulted while changing the treaty (second side)";
        return false;
    }
    return true;
}

bool CallEndHostilities(int x, int other) {
    const uintptr_t rx = game::RegionPtr(x);
    if (!rx) return false;
    // EndHostilities(rcx x, dl pass, r8d other, r9b silent): x's side only.
    return SafeCallVoid(EndHostilitiesFn(), rx, uint8_t{1}, static_cast<int32_t>(other), uint8_t{1});
}

// Spec D3 kind 2: end the war in both directions, silently.
bool EndWar(int a, int b) {
    const bool ok1 = CallEndHostilities(a, b);
    const bool ok2 = CallEndHostilities(b, a);
    return ok1 && ok2;
}

// Spec D3: kind 0 peace treaty (falls back to ending the war), 1 ceasefire, 2 end the war only.
bool MakePeacePair(int a, int b, int kind, std::string& error) {
    switch (kind) {
    case kPeaceTreaty:
        if (!ForceTreaty(a, b, kTreatyPeace, true, kTreatySilent, error)) return false;
        if (AtWarEither(a, b) && !EndWar(a, b)) { error = "the game faulted while ending the war"; return false; }
        return true;
    case kPeaceCeasefire:
        return ForceTreaty(a, b, kTreatyCeasefire, true, kTreatySilent, error);
    case kPeaceEndWar:
        if (!EndWar(a, b)) { error = "the game faulted while ending the war"; return false; }
        return true;
    default:
        error = "invalid peace kind";
        return false;
    }
}

bool CallDeclareWar(int declarer, int target, bool noPenalty) {
    const uintptr_t rd = game::RegionPtr(declarer);
    if (!rd) return false;
    // DeclareWar(rcx declarer, dl pass, r8d target, r9b directReverse, [20] u8 noPenalty). directReverse = 1:
    // both war bits flip in this slice. Goes through the hooks_ext detour (war protection handler).
    return SafeCallVoid(DeclareWarFn(), rd, uint8_t{1}, static_cast<int32_t>(target), uint8_t{1},
                        static_cast<uint8_t>(noPenalty ? 1 : 0));
}

bool Protected(const mods::ModState& s, int a, int b) {
    const uint16_t ca = game::RegionCvpId(a), cb = game::RegionCvpId(b);
    if (!ca || !cb) return false;
    return mods::WarProtected(s, ca, cb) || mods::WarProtected(s, cb, ca);
}

int MaxIndex() { return std::min(game::RegionMaxIndex(), kMaxIdx - 1); }

// Ends every war of a protected region (flag) or pair. Returns the number of wars ended.
int EnforceRegionPeace(int idx) {
    int ended = 0;
    const int maxIdx = MaxIndex();
    for (int j = 1; j <= maxIdx; ++j) {
        if (j == idx || !game::RegionActive(j)) continue;
        if (AtWarEither(idx, j) && EndWar(idx, j)) ++ended;
    }
    return ended;
}

// ---------------------------------------------------------------- shared payload reads
struct Pair { uint16_t ca = 0, cb = 0; int a = 0, b = 0; };
bool ReadPair(wire::Reader& r, Pair& p) {
    p.ca = r.u16();
    p.cb = r.u16();
    return r.ok();
}
bool ResolvePair(Pair& p, std::string& error) {
    p.a = RegionFromCvp(p.ca, error, "first country");
    if (!p.a) return false;
    p.b = RegionFromCvp(p.cb, error, "second country");
    if (!p.b) return false;
    if (p.a == p.b) { error = "pick two different countries"; return false; }
    return true;
}

// ================================================================ commands
// -------- kSetTreaty (D1)
bool ApplySetTreaty(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t id = r.u8();
    const uint8_t enable = r.u8();
    const uint8_t flags = r.u8();
    if (Malformed(r, error)) return false;
    if (!ResolvePair(p, error)) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, p.a, error)) return false;
    if (!TreatyFn()) { error = "forcing treaties is unavailable on this PC"; return false; }
    if (enable > 1 || (flags & ~0x0Fu)) { error = "invalid treaty options"; return false; }
    if (id < 1 || id > kMaxTreatyId || !TreatyRecord(id)) { error = Printf("treaty id %u does not exist", id); return false; }
    return ForceTreaty(p.a, p.b, id, enable != 0, flags, error);
}

std::string DescribeSetTreaty(const sync::Command& c) {
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t id = r.u8();
    const uint8_t enable = r.u8();
    const uint8_t flags = r.u8();
    if (!r.done()) return "Force treaty (malformed)";
    const char* how = (flags & kTreatyOneWay) ? " (one way)" : "";
    return Printf("%s %s between %s and %s%s", enable ? "Signed" : "Ended", TreatyName(id).c_str(), RegionLabel(p.ca).c_str(),
                  RegionLabel(p.cb).c_str(), how);
}

// -------- kDeclareWar (D2)
bool ApplyDeclareWar(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t np = r.u8();
    if (Malformed(r, error)) return false;
    if (!ResolvePair(p, error)) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, p.a, error)) return false;
    if (!DeclareWarFn()) { error = "declaring war is unavailable on this PC"; return false; }
    if (np > 1) { error = "invalid option"; return false; }
    if (Protected(mods::State(), p.a, p.b)) { error = "war protection is on for these countries"; return false; }
    if (WarBit(p.a, p.b) && WarBit(p.b, p.a)) return true;   // already at war: idempotent
    if (!CallDeclareWar(p.a, p.b, np != 0)) { error = "the game faulted while declaring war"; return false; }
    if (!WarBit(p.a, p.b)) {
        error = "the game refused the declaration (a country cannot attack itself, its master, its puppet or a fellow puppet)";
        return false;
    }
    return true;
}

std::string DescribeDeclareWar(const sync::Command& c) {
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t np = r.u8();
    if (!r.done()) return "Declare war (malformed)";
    return Printf("%s declared war on %s%s", RegionLabel(p.ca).c_str(), RegionLabel(p.cb).c_str(), np ? " (no penalty)" : "");
}

// -------- kMakePeace (D3)
bool ApplyMakePeace(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t kind = r.u8();
    if (Malformed(r, error)) return false;
    if (!ResolvePair(p, error)) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, p.a, error)) return false;
    if (kind > kPeaceEndWar) { error = "invalid peace kind"; return false; }
    if (kind == kPeaceEndWar ? !EndHostilitiesFn() : (!TreatyFn() || !EndHostilitiesFn())) {
        error = "making peace is unavailable on this PC";
        return false;
    }
    if (!AtWarEither(p.a, p.b)) { error = Printf("%s and %s are not at war", RegionLabel(p.ca).c_str(), RegionLabel(p.cb).c_str()); return false; }
    return MakePeacePair(p.a, p.b, kind, error);
}

std::string DescribeMakePeace(const sync::Command& c) {
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t kind = r.u8();
    if (!r.done()) return "Make peace (malformed)";
    const char* what = kind == kPeaceCeasefire ? "Ceasefire" : kind == kPeaceEndWar ? "Ended the war" : "Peace treaty";
    return Printf("%s between %s and %s", what, RegionLabel(p.ca).c_str(), RegionLabel(p.cb).c_str());
}

// -------- kWorldPeace (D4)
bool ApplyWorldPeace(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t except = r.u16();
    if (Malformed(r, error)) return false;
    if (!Permit(c, Rule::Host, kCatDiplomacy, 0, error)) return false;
    if (except == kStopCursor) {
        mods::Edit([](mods::ModState& s) { s.global.worldPeace = mods::WorldPeaceCursor{}; });
        return true;
    }
    if (!TreatyFn() || !EndHostilitiesFn()) { error = "world peace is unavailable on this PC"; return false; }
    if (except != 0 && !RegionFromCvp(except, error, "excepted country")) return false;
    mods::Edit([&](mods::ModState& s) {
        mods::WorldPeaceCursor& w = s.global.worldPeace;
        w.active = true;
        w.exceptCvp = except;
        w.i = 1;
        w.j = 2;
    });
    return true;
}

std::string DescribeWorldPeace(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t except = r.u16();
    if (!r.done()) return "World peace (malformed)";
    if (except == kStopCursor) return "Stopped world peace";
    if (except == 0) return "Started world peace: every war ends";
    return Printf("Started world peace: every war ends except those of %s", RegionLabel(except).c_str());
}

// -------- kCancelTreaty (D5)
bool CancelOne(int x, int other, int id, uint8_t np, uint8_t clear, std::string& error) {
    const uintptr_t rx = game::RegionPtr(x);
    bool ok = false;
    if (id == kAllTreaties) {
        // CancelAllTreaties(rcx, dl pass, r8d other, r9b noPenalty, [20] i32 reason)
        ok = SafeCallVoid(CancelAllFn(), rx, uint8_t{1}, static_cast<int32_t>(other), np, int32_t{0});
    } else {
        // CancelTreaty(rcx, dl pass, r8d other, r9d id, [20] u8 noPenalty)
        ok = SafeCallVoid(CancelTreatyFn(), rx, uint8_t{1}, static_cast<int32_t>(other), static_cast<int32_t>(id), np);
    }
    if (!ok) { error = "the game faulted while cancelling the treaty"; return false; }
    // ClearDipMessages(rcx, dl pass, r8d other)
    if (clear && !SafeCallVoid(ClearMessagesFn(), rx, uint8_t{1}, static_cast<int32_t>(other))) {
        error = "the game faulted while clearing pending offers";
        return false;
    }
    return true;
}

bool ApplyCancelTreaty(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t id = r.u8();
    const uint8_t np = r.u8();
    const uint8_t mutual = r.u8();
    const uint8_t clear = r.u8();
    if (Malformed(r, error)) return false;
    if (!ResolvePair(p, error)) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, p.a, error)) return false;
    if (np > 1 || mutual > 1 || clear > 1) { error = "invalid options"; return false; }
    if (id == kAllTreaties ? !CancelAllFn() : !CancelTreatyFn()) { error = "cancelling treaties is unavailable on this PC"; return false; }
    if (clear && !ClearMessagesFn()) { error = "clearing offers is unavailable on this PC"; return false; }
    if (id != kAllTreaties) {
        if (id == kTreatyNoCancel) { error = "this treaty cannot be cancelled on its own"; return false; }
        if (id < 1 || id > kMaxTreatyId || !TreatyRecord(id)) { error = Printf("treaty id %u does not exist", id); return false; }
    }
    if (!CancelOne(p.a, p.b, id, np, clear, error)) return false;
    if (mutual && !CancelOne(p.b, p.a, id, np, clear, error)) return false;
    return true;
}

std::string DescribeCancelTreaty(const sync::Command& c) {
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t id = r.u8();
    const uint8_t np = r.u8();
    const uint8_t mutual = r.u8();
    const uint8_t clear = r.u8();
    if (!r.done()) return "Cancel treaty (malformed)";
    std::string s = Printf("%s cancelled %s with %s", RegionLabel(p.ca).c_str(), TreatyName(id).c_str(), RegionLabel(p.cb).c_str());
    if (mutual) s += ", both sides";
    if (np) s += ", no penalty";
    if (clear) s += ", offers cleared";
    return s;
}

// -------- kSetSanction (D6)
bool ApplySetSanction(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t enable = r.u8();
    if (Malformed(r, error)) return false;
    if (!ResolvePair(p, error)) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, p.a, error)) return false;
    if (enable > 1) { error = "invalid option"; return false; }
    if (!SanctionFn()) { error = "sanctions are unavailable on this PC"; return false; }
    const uintptr_t ra = game::RegionPtr(p.a);
    if (BitIn(ra, kOffSanctions, p.b) == (enable != 0)) return true;   // already in that state
    // SetSanction(rcx S, dl pass, r8d target index, r9b enable)
    if (!SafeCallVoid(SanctionFn(), ra, uint8_t{1}, static_cast<int32_t>(p.b), enable)) {
        error = "the game faulted while changing the sanction";
        return false;
    }
    return true;
}

std::string DescribeSetSanction(const sync::Command& c) {
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t enable = r.u8();
    if (!r.done()) return "Sanction (malformed)";
    return Printf("%s %s sanctions on %s", RegionLabel(p.ca).c_str(), enable ? "imposed" : "lifted", RegionLabel(p.cb).c_str());
}

// -------- kWorldMarketMember (D7)
bool ApplyWorldMarketMember(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t join = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error, "country");
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, idx, error)) return false;
    if (join > 1) { error = "invalid option"; return false; }
    const uint64_t off = OffWmMember();
    if (!off || !WmMembershipFn()) { error = "World Market membership is unavailable on this PC"; return false; }
    const uintptr_t reg = game::RegionPtr(idx);
    if ((Rd<uint32_t>(reg + off, 0) & 1u) == join) return true;   // the leave path is not guarded by the game
    // SetWorldMarketMembership(rcx, dl pass, r8b join)
    if (!SafeCallVoid(WmMembershipFn(), reg, uint8_t{1}, join)) { error = "the game faulted while changing membership"; return false; }
    if ((Rd<uint32_t>(reg + off, 0) & 1u) != join) { error = "the game refused the membership change"; return false; }
    return true;
}

std::string DescribeWorldMarketMember(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t join = r.u8();
    if (!r.done()) return "World Market membership (malformed)";
    return Printf("%s %s the World Market", RegionLabel(cvp).c_str(), join ? "joined" : "left");
}

// -------- kSetIntegrity (D8)
bool ApplySetIntegrity(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t which = r.u8();
    const float v = r.f32();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error, "country");
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, idx, error)) return false;
    if (which > kIntegrityWorld) { error = "invalid standing value"; return false; }
    if (!IntegrityInRange(which, v)) { error = Printf("%s out of range", IntegrityName(which)); return false; }
    const uint64_t off = OffIntegrity(which);
    if (!off) { error = "world standing edits are unavailable on this PC"; return false; }
    if (!SafeWrite<float>(game::RegionPtr(idx) + off, v)) { error = "the write faulted"; return false; }
    return true;
}

std::string DescribeSetIntegrity(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t which = r.u8();
    const float v = r.f32();
    if (!r.done()) return "Set standing (malformed)";
    return Printf("Set %s of %s to %s", IntegrityName(which), RegionLabel(cvp).c_str(), FormatNumber(static_cast<double>(v)).c_str());
}

// -------- kAdjustWarJustification (D9)
bool ApplyAdjustWarJustification(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const float delta = r.f32();
    if (Malformed(r, error)) return false;
    if (!ResolvePair(p, error)) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, p.a, error)) return false;
    if (!std::isfinite(delta) || delta < -10.0f || delta > 10.0f) { error = "change must be between -10 and 10"; return false; }
    if (!AdjustWjFn()) { error = "war justification changes are unavailable on this PC"; return false; }
    // AdjustWarJustification(rcx owner, edx other index, xmm2 delta)
    if (!SafeCallVoid(AdjustWjFn(), game::RegionPtr(p.a), static_cast<int32_t>(p.b), delta)) {
        error = "the game faulted while changing war justification";
        return false;
    }
    return true;
}

std::string DescribeAdjustWarJustification(const sync::Command& c) {
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const float delta = r.f32();
    if (!r.done()) return "Adjust war justification (malformed)";
    const double d = NormZeroD(delta);
    return Printf("Changed war justification of %s against %s by %s%s", RegionLabel(p.ca).c_str(), RegionLabel(p.cb).c_str(),
                  d > 0 ? "+" : "", FormatNumber(d).c_str());
}

// -------- kSetWarProtection (D10)
bool ApplySetWarProtection(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t ca = r.u16();
    const uint16_t cb = r.u16();
    const uint8_t enable = r.u8();
    if (Malformed(r, error)) return false;
    const int a = RegionFromCvp(ca, error, "country");
    if (!a) return false;
    if (!Permit(c, Rule::Host, kCatDiplomacy, a, error)) return false;
    if (enable > 1) { error = "invalid option"; return false; }
    int b = 0;
    if (cb != 0) {
        b = RegionFromCvp(cb, error, "second country");
        if (!b) return false;
        if (a == b) { error = "pick two different countries"; return false; }
    }
    mods::Edit([&](mods::ModState& s) {
        if (cb == 0) {
            mods::RegionMods& m = mods::RegionEntry(s, ca);
            m.flags = enable ? (m.flags | mods::kModWarProtected) : (m.flags & ~mods::kModWarProtected);
            mods::PruneRegion(s, ca);
        } else {
            mods::SetWarProtectPair(s, ca, cb, enable != 0);
        }
    });
    // Enforce at once (same slice on every PC); the day enforcer keeps it that way.
    if (enable && EndHostilitiesFn()) {
        if (b) {
            if (AtWarEither(a, b)) EndWar(a, b);
        } else {
            EnforceRegionPeace(a);
        }
    }
    return true;
}

std::string DescribeSetWarProtection(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t ca = r.u16();
    const uint16_t cb = r.u16();
    const uint8_t enable = r.u8();
    if (!r.done()) return "War protection (malformed)";
    if (cb == 0) return Printf("%s war protection for %s", enable ? "Turned on" : "Turned off", RegionLabel(ca).c_str());
    return Printf("%s war protection between %s and %s", enable ? "Turned on" : "Turned off", RegionLabel(ca).c_str(),
                  RegionLabel(cb).c_str());
}

// -------- kSetRelationLock (D11)
bool ApplySetRelationLock(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t kind = r.u8();
    const float value = r.f32();
    const uint8_t enable = r.u8();
    const uint8_t sym = r.u8();
    if (Malformed(r, error)) return false;
    if (!ResolvePair(p, error)) return false;
    if (!Permit(c, Rule::Host, kCatDiplomacy, p.a, error)) return false;
    if (kind > 2) { error = "invalid relation kind"; return false; }
    if (enable > 1 || sym > 1) { error = "invalid options"; return false; }
    if (!RelationValueOk(value)) { error = "relation value out of range"; return false; }
    mods::Edit([&](mods::ModState& s) {
        mods::SetRelationLock(s, mods::RelationLock{p.ca, p.cb, kind, value}, enable != 0);
        if (sym) mods::SetRelationLock(s, mods::RelationLock{p.cb, p.ca, kind, value}, enable != 0);
    });
    if (enable && !game::act::SetRelation(p.a, p.b, kind, value, sym != 0)) {
        error = "the lock is stored, but the game refused the relation write";
        return false;
    }
    return true;
}

std::string DescribeSetRelationLock(const sync::Command& c) {
    wire::Reader r(c.payload);
    Pair p;
    ReadPair(r, p);
    const uint8_t kind = r.u8();
    const float value = r.f32();
    const uint8_t enable = r.u8();
    const uint8_t sym = r.u8();
    if (!r.done()) return "Relation lock (malformed)";
    const char* dir = sym ? "between" : "of";
    const char* join = sym ? "and" : "towards";
    if (!enable) return Printf("Unlocked the %s %s %s %s %s", RelationKind(kind), dir, RegionLabel(p.ca).c_str(), join, RegionLabel(p.cb).c_str());
    return Printf("Locked the %s %s %s %s %s at %s", RelationKind(kind), dir, RegionLabel(p.ca).c_str(), join, RegionLabel(p.cb).c_str(),
                  FormatNumber(NormZeroD(value)).c_str());
}

// -------- kMassWar (D12)
bool ApplyMassWar(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t target = r.u16();
    const uint8_t mode = r.u8();
    if (Malformed(r, error)) return false;
    if (!Permit(c, Rule::Host, kCatDiplomacy, 0, error)) return false;
    if (target == 0) {
        mods::Edit([](mods::ModState& s) { s.global.massWar = mods::MassWarCursor{}; });
        return true;
    }
    if (!RegionFromCvp(target, error, "target")) return false;
    if (mode > kMassWarByTarget) { error = "invalid mass war mode"; return false; }
    if (!DeclareWarFn()) { error = "declaring war is unavailable on this PC"; return false; }
    mods::Edit([&](mods::ModState& s) {
        mods::MassWarCursor& m = s.global.massWar;
        m.active = true;
        m.targetCvp = target;
        m.mode = mode;
        m.i = 1;
    });
    return true;
}

std::string DescribeMassWar(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t target = r.u16();
    const uint8_t mode = r.u8();
    if (!r.done()) return "Mass war (malformed)";
    if (target == 0) return "Stopped the mass war";
    if (mode == kMassWarByTarget) return Printf("Started mass war: %s declares war on every country", RegionLabel(target).c_str());
    return Printf("Started mass war: every country declares war on %s", RegionLabel(target).c_str());
}

// ================================================================ enforcers (sim thread, every PC)
// Spec D4: up to kPeacePairsPerSlice active pairs (i < j) per slice; pairs at war become peaceful.
void StepWorldPeace(const mods::WorldPeaceCursor& cur) {
    const int maxIdx = MaxIndex();
    const int except = cur.exceptCvp ? game::RegionIndexFromCvp(cur.exceptCvp) : 0;
    int i = std::max<int>(1, cur.i), j = std::max<int>(i + 1, cur.j);
    int checked = 0, ops = 0;
    std::string err;
    while (i <= maxIdx) {
        if (j > maxIdx || !game::RegionActive(i)) {
            ++i;
            j = i + 1;
            continue;
        }
        if (checked >= kPeacePairsPerSlice || ops >= kPeaceOpsPerSlice) break;
        if (game::RegionActive(j)) {
            ++checked;
            if (i != except && j != except && AtWarEither(i, j)) {
                MakePeacePair(i, j, kPeaceTreaty, err);
                ++ops;
            }
        }
        ++j;
    }
    const bool done = i > maxIdx;
    mods::Edit([&](mods::ModState& s) {
        mods::WorldPeaceCursor& w = s.global.worldPeace;
        if (!w.active) return;
        if (done) {
            w = mods::WorldPeaceCursor{};
        } else {
            w.i = static_cast<uint16_t>(i);
            w.j = static_cast<uint16_t>(j);
        }
    });
    if (done) SC_INFO(kLog, "World peace finished");
}

// Spec D12: up to kMassWarCallsPerSlice declarations per slice.
void StepMassWar(const mods::ModState& s, const mods::MassWarCursor& cur) {
    const int maxIdx = MaxIndex();
    const int target = game::RegionIndexFromCvp(cur.targetCvp);
    const bool targetOk = target > 0 && target <= maxIdx && game::RegionActive(target);
    int i = std::max<int>(1, cur.i);
    int calls = 0;
    if (targetOk) {
        for (; i <= maxIdx && calls < kMassWarCallsPerSlice; ++i) {
            if (i == target || !game::RegionActive(i)) continue;
            const int from = cur.mode == kMassWarByTarget ? target : i;
            const int to = cur.mode == kMassWarByTarget ? i : target;
            if (WarBit(from, to) || Protected(s, from, to)) continue;
            CallDeclareWar(from, to, true);
            ++calls;
        }
    }
    const bool done = !targetOk || i > maxIdx;
    mods::Edit([&](mods::ModState& st) {
        mods::MassWarCursor& m = st.global.massWar;
        if (!m.active) return;
        if (done) m = mods::MassWarCursor{};
        else m.i = static_cast<uint16_t>(i);
    });
    if (done) SC_INFO(kLog, "Mass war finished");
}

void SliceEnforcer(uint32_t) {
    if (InLoadGame()) return;
    const mods::ModState& s = mods::State();
    if (s.global.worldPeace.active) {
        const mods::WorldPeaceCursor cur = s.global.worldPeace;
        if (TreatyFn() && EndHostilitiesFn()) StepWorldPeace(cur);
    }
    if (s.global.massWar.active) {
        const mods::MassWarCursor cur = s.global.massWar;
        if (DeclareWarFn()) StepMassWar(mods::State(), cur);
    }
}

// War protections (the game sets war bits directly in Colonize 7692F7 and when a ceasefire lapses, so the
// DeclareWar handler alone is not enough) and relation locks, once per game day.
void DayEnforcer(int32_t) {
    if (InLoadGame()) return;
    const mods::ModState& s = mods::State();
    if (EndHostilitiesFn()) {
        int ended = 0;
        for (const auto& [cvp, m] : s.regions) {
            if (!(m.flags & mods::kModWarProtected)) continue;
            const int idx = game::RegionIndexFromCvp(cvp);
            if (idx > 0 && game::RegionActive(idx)) ended += EnforceRegionPeace(idx);
        }
        for (const mods::WarProtectPair& p : s.warProtectPairs) {
            const int a = game::RegionIndexFromCvp(p.a), b = game::RegionIndexFromCvp(p.b);
            if (a <= 0 || b <= 0 || !game::RegionActive(a) || !game::RegionActive(b)) continue;
            if (AtWarEither(a, b) && EndWar(a, b)) ++ended;
        }
        if (ended) SC_DEBUG(kLog, "war protection ended %d war(s)", ended);
    }
    for (const mods::RelationLock& l : s.relationLocks) {
        const int a = game::RegionIndexFromCvp(l.a), b = game::RegionIndexFromCvp(l.b);
        if (a <= 0 || b <= 0 || a == b || !game::RegionActive(a) || !game::RegionActive(b)) continue;
        if (game::Relation(a, b, l.kind) != l.value) game::act::SetRelation(a, b, l.kind, l.value, false);
    }
}

// DeclareWar detour handler: block any declaration between protected countries (both passes).
bool OnDeclareWar(uintptr_t declarer, int, int target, int, int) {
    if (!declarer || target <= 0 || target >= kMaxIdx) return false;
    const int d = static_cast<int>(Rd<uint16_t>(declarer + game::detail::g.off.regionIndex, 0));
    if (d <= 0 || d >= kMaxIdx || d == target) return false;
    const mods::ModState& s = mods::State();
    const bool anyFlag = mods::RegionHasByIndex(d, mods::kModWarProtected) || mods::RegionHasByIndex(target, mods::kModWarProtected);
    if (!anyFlag && s.warProtectPairs.empty()) return false;
    if (!Protected(s, d, target)) return false;
    SC_DEBUG(kLog, "blocked a war declaration of %s on %s (war protection)", RegionLabelIdx(d).c_str(), RegionLabelIdx(target).c_str());
    return true;
}

// ================================================================ watchdog section "Diplomacy"
// One entry per region index (1..RegionMaxIndex, identical on every PC): the dereferenced u64[16] bitsets
// of the applied alliance (+0xA5F8), war (+0xA600), +0xA608, sanctions (+0xA610), every treaty id 1..127
// and the ceasefire / auxiliary bitsets after them. Never the pending block, +0x1D0/+0x1D4 or +0x1BAFC.
void HashBitset(std::vector<uint64_t>& out, uintptr_t region, uint64_t off) {
    const uintptr_t bits = off ? Ptr(region + off) : 0;
    for (int k = 0; k < 16; ++k) out.push_back(bits ? Rd<uint64_t>(bits + static_cast<uint64_t>(k) * 8, 0) : 0);
}

uint64_t HashRegion(int idx) {
    const uintptr_t r = game::RegionPtr(idx);
    if (!r || !game::RegionActive(idx)) return 0;
    std::vector<uint64_t> v;
    v.reserve(16 * (4 + kMaxTreatyId + 6) + 1);
    v.push_back(game::RegionCvpId(idx));
    const uint64_t alliance = SigOr("off_alliance_bitset", 0xA5F8);
    HashBitset(v, r, alliance);
    HashBitset(v, r, OffWar());
    HashBitset(v, r, 0xA608);
    HashBitset(v, r, kOffSanctions);
    const uint64_t t0 = OffTreaties();
    for (int t = 1; t <= kMaxTreatyId; ++t) HashBitset(v, r, t0 + static_cast<uint64_t>(t) * 8);
    const uint64_t cease = SigOr("off_ceasefire_bitset", 0x1A7D8);
    static constexpr uint64_t kAux[] = {0x1A800, 0x1A808, 0x1A820, 0x1A828, 0x1A830};
    HashBitset(v, r, cease);
    for (uint64_t off : kAux) HashBitset(v, r, off);
    return Fnv1a(v.data(), v.size() * sizeof(uint64_t));
}

void RegisterWatch() {
    sync::HashSection s;
    s.name = "Diplomacy";
    s.entryCount = [] { return game::InGame() ? MaxIndex() : 0; };
    s.hashEntry = [](int e) -> uint64_t { return HashRegion(e + 1); };
    s.describe = [](int e) -> std::string { return "Treaties and wars of " + RegionLabelIdx(e + 1); };
    sync::RegisterHashSection(std::move(s));
}

} // namespace

// ================================================================ registrar (edits::Register)
namespace detail {
void RegisterDiplomacyCommands() {
    const sync::CommandType types[] = {
        {kSetTreaty, "Force treaty", &ApplySetTreaty, &DescribeSetTreaty},
        {kDeclareWar, "Declare war", &ApplyDeclareWar, &DescribeDeclareWar},
        {kMakePeace, "Make peace", &ApplyMakePeace, &DescribeMakePeace},
        {kWorldPeace, "World peace", &ApplyWorldPeace, &DescribeWorldPeace},
        {kCancelTreaty, "Cancel treaty", &ApplyCancelTreaty, &DescribeCancelTreaty},
        {kSetSanction, "Sanction", &ApplySetSanction, &DescribeSetSanction},
        {kWorldMarketMember, "World Market membership", &ApplyWorldMarketMember, &DescribeWorldMarketMember},
        {kSetIntegrity, "World standing", &ApplySetIntegrity, &DescribeSetIntegrity},
        {kAdjustWarJustification, "War justification", &ApplyAdjustWarJustification, &DescribeAdjustWarJustification},
        {kSetWarProtection, "War protection", &ApplySetWarProtection, &DescribeSetWarProtection},
        {kSetRelationLock, "Relation lock", &ApplySetRelationLock, &DescribeSetRelationLock},
        {kMassWar, "Mass war", &ApplyMassWar, &DescribeMassWar},
    };
    for (const auto& t : types) sync::RegisterCommand(t);
    mods::AddSliceEnforcer(&SliceEnforcer);
    mods::AddDayEnforcer(&DayEnforcer);
    game::ext::SetDeclareWarHandler(&OnDeclareWar);
    RegisterWatch();
    SC_INFO(kLog, "Diplomacy commands registered (treaty=%d war=%d peace=%d cancel=%d sanction=%d market=%d standing=%d)",
            TreatyFn() != 0, DeclareWarFn() != 0, EndHostilitiesFn() != 0, CancelTreatyFn() != 0, SanctionFn() != 0,
            WmMembershipFn() != 0 && OffWmMember() != 0, OffIntegrity(kIntegrityTreaty) != 0);
}
} // namespace detail

// ================================================================ reads (UI thread)
const std::vector<TreatyInfo>& Treaties() {
    static std::vector<TreatyInfo> cache;
    static uintptr_t cachedTable = 0;
    static double builtAt = -1.0;
    const uintptr_t table = game::InGame() ? Ptr(SigAddr("rtreaties_table")) : 0;
    const double now = NowSeconds();
    // Headings are fixed per scenario: rebuild when the table moves (new scenario) or every 30 s.
    if (table != cachedTable || builtAt < 0.0 || now - builtAt > 30.0) {
        cachedTable = table;
        builtAt = now;
        cache.clear();
        if (table)
            for (int id = 1; id <= kMaxTreatyId; ++id)
                if (TreatyRecord(id)) cache.push_back(TreatyInfo{id, TreatyName(id)});
    }
    return cache;
}

bool TreatyActive(int a, int b, int id) {
    if (!game::RegionActive(a) || b <= 0 || b >= kMaxIdx) return false;
    return TreatyBit(a, b, id);
}

bool Sanctioned(int a, int b) {
    if (!game::RegionActive(a) || b <= 0 || b >= kMaxIdx) return false;
    return BitIn(game::RegionPtr(a), kOffSanctions, b);
}

bool IsWorldMarketMember(int region) {
    const uint64_t off = OffWmMember();
    if (!off || !game::RegionActive(region)) return false;
    return (Rd<uint32_t>(game::RegionPtr(region) + off, 0) & 1u) != 0;
}

bool ReadStanding(int region, StandingInfo& out) {
    out = StandingInfo{};
    const uintptr_t r = game::RegionActive(region) ? game::RegionPtr(region) : 0;
    const uint64_t o0 = OffIntegrity(kIntegrityTreaty), o1 = OffIntegrity(kIntegrityTreatyMod), o2 = OffIntegrity(kIntegrityWorld);
    if (!r || !o0 || !o1 || !o2) return false;
    out.treatyIntegrity = Rd<float>(r + o0, 0.0f);
    out.treatyIntegrityMod = Rd<float>(r + o1, 0.0f);
    out.worldIntegrity = Rd<float>(r + o2, 0.0f);
    out.valid = std::isfinite(out.treatyIntegrity) && std::isfinite(out.treatyIntegrityMod) && std::isfinite(out.worldIntegrity);
    return out.valid;
}

float WarJustification(int a, int b) { return game::Relation(a, b, 2); }

// ================================================================ submitters (UI thread)
namespace {
bool PairOk(int a, int b, uint16_t& ca, uint16_t& cb, std::string* why) {
    if (!GameReady(why)) return false;
    if (!RegionOk(a, ca, why, "first country") || !RegionOk(b, cb, why, "second country")) return false;
    if (a == b) { SetWhy(why, "pick two different countries"); return false; }
    return true;
}
} // namespace

bool SetTreaty(int a, int b, int id, bool enable, uint8_t flags, std::string* why) {
    uint16_t ca = 0, cb = 0;
    if (!PairOk(a, b, ca, cb, why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, a, why)) return false;
    if (!Need(TreatyFn() != 0, "Forcing treaties", why)) return false;
    if (flags & ~0x0Fu) { SetWhy(why, "invalid treaty options"); return false; }
    if (id < 1 || id > kMaxTreatyId || !TreatyRecord(id)) { SetWhy(why, Printf("treaty id %d does not exist", id)); return false; }
    wire::Writer w;
    w.u16(ca).u16(cb).u8(static_cast<uint8_t>(id)).u8(enable ? 1 : 0).u8(flags);
    return Send(kSetTreaty, w, why);
}

bool DeclareWar(int a, int b, bool noPenalty, std::string* why) {
    uint16_t ca = 0, cb = 0;
    if (!PairOk(a, b, ca, cb, why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, a, why)) return false;
    if (!Need(DeclareWarFn() != 0, "Declaring war", why)) return false;
    wire::Writer w;
    w.u16(ca).u16(cb).u8(noPenalty ? 1 : 0);
    return Send(kDeclareWar, w, why);
}

bool MakePeace(int a, int b, int kind, std::string* why) {
    uint16_t ca = 0, cb = 0;
    if (!PairOk(a, b, ca, cb, why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, a, why)) return false;
    if (kind < kPeaceTreaty || kind > kPeaceEndWar) { SetWhy(why, "invalid peace kind"); return false; }
    if (!Need(EndHostilitiesFn() != 0 && (kind == kPeaceEndWar || TreatyFn() != 0), "Making peace", why)) return false;
    if (!AtWarEither(a, b)) { SetWhy(why, "these countries are not at war"); return false; }
    wire::Writer w;
    w.u16(ca).u16(cb).u8(static_cast<uint8_t>(kind));
    return Send(kMakePeace, w, why);
}

bool WorldPeace(int exceptRegion, std::string* why) {
    if (!GameReady(why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Host, 0, why)) return false;
    uint16_t except = 0;
    if (exceptRegion < 0) {
        except = kStopCursor;
    } else {
        if (!Need(TreatyFn() != 0 && EndHostilitiesFn() != 0, "World peace", why)) return false;
        if (exceptRegion > 0 && !RegionOk(exceptRegion, except, why, "excepted country")) return false;
    }
    wire::Writer w;
    w.u16(except);
    return Send(kWorldPeace, w, why);
}

bool CancelTreaty(int a, int b, int id, bool noPenalty, bool mutual, bool clearMessages, std::string* why) {
    uint16_t ca = 0, cb = 0;
    if (!PairOk(a, b, ca, cb, why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, a, why)) return false;
    if (!Need(id == kAllTreaties ? CancelAllFn() != 0 : CancelTreatyFn() != 0, "Cancelling treaties", why)) return false;
    if (clearMessages && !Need(ClearMessagesFn() != 0, "Clearing offers", why)) return false;
    if (id != kAllTreaties) {
        if (id == kTreatyNoCancel) { SetWhy(why, "this treaty cannot be cancelled on its own"); return false; }
        if (id < 1 || id > kMaxTreatyId || !TreatyRecord(id)) { SetWhy(why, Printf("treaty id %d does not exist", id)); return false; }
    }
    wire::Writer w;
    w.u16(ca).u16(cb).u8(static_cast<uint8_t>(id)).u8(noPenalty ? 1 : 0).u8(mutual ? 1 : 0).u8(clearMessages ? 1 : 0);
    return Send(kCancelTreaty, w, why);
}

bool SetSanction(int a, int b, bool enable, std::string* why) {
    uint16_t ca = 0, cb = 0;
    if (!PairOk(a, b, ca, cb, why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, a, why)) return false;
    if (!Need(SanctionFn() != 0, "Sanctions", why)) return false;
    wire::Writer w;
    w.u16(ca).u16(cb).u8(enable ? 1 : 0);
    return Send(kSetSanction, w, why);
}

bool SetWorldMarketMember(int region, bool join, std::string* why) {
    if (!GameReady(why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why, "country")) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, region, why)) return false;
    if (!Need(WmMembershipFn() != 0 && OffWmMember() != 0, "World Market membership", why)) return false;
    wire::Writer w;
    w.u16(cvp).u8(join ? 1 : 0);
    return Send(kWorldMarketMember, w, why);
}

bool SetIntegrity(int region, int which, float value, std::string* why) {
    if (!GameReady(why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why, "country")) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, region, why)) return false;
    if (which < kIntegrityTreaty || which > kIntegrityWorld) { SetWhy(why, "invalid standing value"); return false; }
    if (!Need(OffIntegrity(which) != 0, "World standing edits", why)) return false;
    if (!IntegrityInRange(which, value)) {
        SetWhy(why, which == kIntegrityTreatyMod ? "value must be between -1 and 1" : "value must be between 0 and 1");
        return false;
    }
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(which)).f32(value);
    return Send(kSetIntegrity, w, why);
}

bool AdjustWarJustification(int owner, int other, float delta, std::string* why) {
    uint16_t ca = 0, cb = 0;
    if (!PairOk(owner, other, ca, cb, why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, owner, why)) return false;
    if (!Need(AdjustWjFn() != 0, "War justification changes", why)) return false;
    if (!std::isfinite(delta) || delta < -10.0f || delta > 10.0f) { SetWhy(why, "change must be between -10 and 10"); return false; }
    if (delta == 0.0f) { SetWhy(why, "enter a change other than 0"); return false; }
    wire::Writer w;
    w.u16(ca).u16(cb).f32(delta);
    return Send(kAdjustWarJustification, w, why);
}

bool SetWarProtection(int a, int b, bool enable, std::string* why) {
    if (!GameReady(why)) return false;
    uint16_t ca = 0, cb = 0;
    if (!RegionOk(a, ca, why, "country")) return false;
    if (b != 0) {
        if (!RegionOk(b, cb, why, "second country")) return false;
        if (a == b) { SetWhy(why, "pick two different countries"); return false; }
    }
    if (!CheckAllowed(kCatDiplomacy, Rule::Host, a, why)) return false;
    wire::Writer w;
    w.u16(ca).u16(cb).u8(enable ? 1 : 0);
    return Send(kSetWarProtection, w, why);
}

bool SetRelationLock(int a, int b, int kind, float value, bool enable, bool symmetric, std::string* why) {
    uint16_t ca = 0, cb = 0;
    if (!PairOk(a, b, ca, cb, why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Host, a, why)) return false;
    if (kind < 0 || kind > 2) { SetWhy(why, "invalid relation kind"); return false; }
    if (!RelationValueOk(value)) { SetWhy(why, "relation value out of range"); return false; }
    wire::Writer w;
    w.u16(ca).u16(cb).u8(static_cast<uint8_t>(kind)).f32(value).u8(enable ? 1 : 0).u8(symmetric ? 1 : 0);
    return Send(kSetRelationLock, w, why);
}

bool MassWar(int target, int mode, std::string* why) {
    if (!GameReady(why)) return false;
    if (!CheckAllowed(kCatDiplomacy, Rule::Host, 0, why)) return false;
    uint16_t cvp = 0;
    if (target != 0) {
        if (!RegionOk(target, cvp, why, "target")) return false;
        if (mode != kMassWarOnTarget && mode != kMassWarByTarget) { SetWhy(why, "invalid mass war mode"); return false; }
        if (!Need(DeclareWarFn() != 0, "Mass war", why)) return false;
    }
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(target != 0 ? mode : 0));
    return Send(kMassWar, w, why);
}

} // namespace sc::edits
