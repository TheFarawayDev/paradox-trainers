// Government area (FEATURES_SPEC 2.4, WP2): leader and cabinet, government type, AI stance and agenda,
// DEFCON, AI initiative (rules of engagement), conquest presets, identity decisions, name, flag and map
// colour, plus the read helpers of the Government page and the G7/G9/G10 day enforcer.
//
// Payloads (wire::Writer raw mode, little endian). Rule Own (Government) unless noted:
//   kReshuffleCabinet  0x0601  u16 cvp, u8 ministersOnly
//   kAppointMinister   0x0602  u16 cvp, u8 dept 0..5, i32 person
//   kSetLeader         0x0603  u16 cvp, i32 person, u8 mode (0 native, 1 direct)
//   kChangeGovernment  0x0604  u16 cvp, u8 govtype, u8 mode (0 full, 1 light), u8 applyEffects
//   kKillLeader        0x0605  u16 cvp                                                  (Host)
//   kSetAiStance       0x0606  u16 cvp, u8 stance (0..4, 0xFF keep), u8 agenda (0..9, 0xFF keep)
//   kSetDefcon         0x0607  u16 cvp, u8 v 0..4 (DEFCON 5 - v)
//   kSetAiInitiative   0x0608  u16 cvp, u8 domainMask (bits 0..3), u8 value 0..100
//   kSetConquestChoice 0x0609  u16 cvp, u16 targetCvp (0 = every target), u8 choice 0..2
//   kRegionDecision    0x060A  u16 cvp, i16 x, i16 y, u8 flag, u8 action (6, 7), u16 targetCvp
//   kRenameRegion      0x060B  u16 cvp, str name (1..63 printable ASCII bytes)
//   kSetFlag           0x060C  u16 cvp, u16 flag (< 0x4000, used by some region)
//   kSetColor          0x060D  u16 cvp, u32 argb (alpha forced to 0xFF)
//
// Writes into the applied policy block (region + off_policy_applied) are mirrored into the local pending
// block (region + off_policy_pending), like the game's own commands do. The pending block is local UI
// state: it is written (identically everywhere) but never read or hashed.
//
// Day enforcer (spec section 5, runs right after the Countries enforcer): re-writes locked AI stance /
// agenda (kModLockStance), locked initiative (kModLockInitiative) and the conquest preset of countries
// flagged kModAiColonize. With kModAiColonize the preset is RegionMods::conquestChoice when it is 1
// (colonize) or 2 (liberate); 0 (the default) also means colonize, which is what the flag is named for.
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/game.h"
#include "game/game_detail.h"
#include "game/mods.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace sc::edits {
namespace {
using namespace detail;
using game::detail::g;

constexpr const char* kLog = "edits";
constexpr uint64_t kRegionSize = 0x1BDD8;     // CRegion allocation size
constexpr uint64_t kPersonStride = 0xC8;
constexpr uint64_t kLeaderOff = 0xAC, kOppositionOff = 0xAE;   // u16 person indices (spec G1)
constexpr uint64_t kGovTypeOff = 0x1C;        // u8, CVP field "govtype"
constexpr uint64_t kConquestStride = 0x28;
constexpr uint64_t kCabinetStride = 0x10;
constexpr int      kMaxGovType = 31;          // LOCALIZE "govtype" has 32 entries (0 unused)
constexpr int      kStanceCount = 5, kAgendaCount = 10;
constexpr uint16_t kMaxFlag = 0x4000;
constexpr size_t   kMaxNameLen = 63;
// Person record fields (PEOPLE section, spec G1; the name layout is the game's own "%s%s %s %s" at 6DC55C).
constexpr uint64_t kPersonType = 0x4, kPersonFirst = 0x8, kPersonLast = 0x10, kPersonFlags = 0x28, kPersonAge = 0x2D;
constexpr uint64_t kPersonPic = 0x3C, kPersonPolitics = 0x40, kPersonSpecialty = 0x68, kPersonStance = 0x84;
constexpr uint8_t  kPersonDead = 2, kPersonHeadOfState = 4, kPersonExcluded = 8;

// ---------------------------------------------------------------- signature helpers
bool Has(const char* name) { return sigs::Ok(name); }
uint64_t Val(const char* name) { return sigs::Ok(name) ? sigs::Get(name) : 0; }

// applied block address - pending block address (0xA500); 0 = unknown, the mirror write is skipped.
uint64_t MirrorDelta() {
    if (Has("off_policy_applied") && Has("off_policy_pending")) {
        const uint64_t a = sigs::Get("off_policy_applied"), p = sigs::Get("off_policy_pending");
        if (a > p) return a - p;
    }
    return 0;
}

bool InRegion(uint64_t off, size_t n) { return off != 0 && off + n <= kRegionSize; }

template <class T> bool WriteMirrored(uintptr_t rec, uint64_t off, const T& v) {
    if (!InRegion(off, sizeof(T))) return false;
    if (!SafeWrite(rec + static_cast<uintptr_t>(off), v)) return false;
    const uint64_t d = MirrorDelta();
    if (d && off >= d) SafeWrite(rec + static_cast<uintptr_t>(off - d), v);   // local pending copy
    return true;
}

template <class T> T ReadOr(uintptr_t addr, T def) {
    T v{};
    return SafeRead(addr, v) ? v : def;
}

// ---------------------------------------------------------------- people
bool PeopleAvailable() { return Has("people_table") && Has("people_count"); }
int PeopleCount() {
    if (!PeopleAvailable()) return 0;
    const int32_t n = ReadOr<int32_t>(SigAddr("people_count"), 0);
    return std::clamp(n, 0, 1 << 20);
}
uintptr_t PersonAddr(int person) {
    if (person <= 0 || person >= PeopleCount()) return 0;
    const uintptr_t base = ReadOr<uintptr_t>(SigAddr("people_table"), 0);
    return base ? base + static_cast<uintptr_t>(person) * kPersonStride : 0;
}

std::string Latin1ToUtf8(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x80) {
            if (c >= 0x20) out.push_back(ch);
        } else if (c >= 0xA0) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

std::string ReadName(uintptr_t ptrSlot, size_t maxLen = 64) {
    const uintptr_t p = ReadOr<uintptr_t>(ptrSlot, 0);
    return p ? Latin1ToUtf8(game::detail::ReadCString(p, maxLen)) : std::string();
}

// ---------------------------------------------------------------- localized string tables
// LOCALIZE field-table offsets are relative to one static base (the game computes them as
// &array - &base in func_4400). The base follows from a known array: product_names = base + off(products).
// Cross-checked with ai_stance_names = base + off(setaistance) when that signature resolved.
uintptr_t LocalizeBase() {
    static uintptr_t cached = 0;
    if (cached) return cached;
    const game::Field* products = game::FindField("LOCALIZE", "products");
    if (!products || !g.productNames || products->offset > g.productNames) return 0;
    const uintptr_t base = g.productNames - static_cast<uintptr_t>(products->offset);
    if (const uintptr_t stances = SigAddr("ai_stance_names")) {
        const game::Field* st = game::FindField("LOCALIZE", "setaistance");
        if (st && base + static_cast<uintptr_t>(st->offset) != stances) return 0;   // layout does not agree
    }
    cached = base;
    return cached;
}

std::string LocalizedString(const char* table, int index) {
    const uintptr_t base = LocalizeBase();
    const game::Field* f = base ? game::FindField("LOCALIZE", table) : nullptr;
    if (!f || f->type != 4 || index < 0 || static_cast<uint32_t>(index) >= std::max<uint32_t>(1, f->count)) return std::string();
    return ReadName(base + static_cast<uintptr_t>(f->offset) + static_cast<uintptr_t>(index) * 8, 80);
}

// ---------------------------------------------------------------- region helpers
uint64_t GovTypeOffset() {
    const game::Field* f = game::FindField("CVP", "govtype");
    return (f && (f->type == 5 || f->type == 9)) ? f->offset : kGovTypeOff;
}

int GovTypeOfRegion(uintptr_t rec) { return rec ? ReadOr<uint8_t>(rec + GovTypeOffset(), 0) : 0; }

// Government types in use by some active region (deterministic: identical world state on every PC).
std::set<int> GovTypesInUse() {
    std::set<int> out;
    const int maxIdx = std::min(game::RegionMaxIndex(), game::detail::kMaxRegions - 1);
    for (int i = 1; i <= maxIdx; ++i) {
        if (!game::RegionActive(i)) continue;
        const int t = GovTypeOfRegion(game::RegionPtr(i));
        if (t >= 1 && t <= kMaxGovType) out.insert(t);
    }
    return out;
}

int CabinetPerson(uintptr_t rec, int dept) {
    const uint64_t off = Val("off_cabinet_person");
    if (!rec || !InRegion(off + static_cast<uint64_t>(dept) * kCabinetStride, 4)) return 0;
    return ReadOr<int32_t>(rec + static_cast<uintptr_t>(off + static_cast<uint64_t>(dept) * kCabinetStride), 0);
}

std::vector<uint16_t> FlagsInUseImpl() {
    std::set<uint16_t> s;
    const uint64_t off = Val("off_flagnum");
    if (!InRegion(off, 0x10)) return {};
    const int maxIdx = std::min(game::RegionMaxIndex(), game::detail::kMaxRegions - 1);
    for (int i = 1; i <= maxIdx; ++i) {
        const uintptr_t rec = game::RegionPtr(i);
        if (!rec) continue;
        for (uint64_t d : {uint64_t{0}, uint64_t{2}, uint64_t{0xC}}) {
            const uint16_t f = ReadOr<uint16_t>(rec + static_cast<uintptr_t>(off + d), 0);
            if (f != 0 && f < kMaxFlag) s.insert(f);
        }
    }
    return std::vector<uint16_t>(s.begin(), s.end());
}

// The region's war bitset intersects the DEFCON war mask (cmd 0x80 clamp at 4C54F8).
bool DefconWarClamp(uintptr_t rec) {
    const uintptr_t maskSlot = SigAddr("defcon_war_mask");
    const uintptr_t mask = ReadOr<uintptr_t>(maskSlot, 0);
    const uintptr_t war = ReadOr<uintptr_t>(rec + static_cast<uintptr_t>(g.off.warBitset), 0);
    if (!mask || !war) return false;
    for (int q = 0; q < 16; ++q)
        if (ReadOr<uint64_t>(war + static_cast<uintptr_t>(q) * 8, 0) & ReadOr<uint64_t>(mask + static_cast<uintptr_t>(q) * 8, 0)) return true;
    return false;
}

// ---------------------------------------------------------------- availability (UI + apply)
bool CabinetAvailable() { return PeopleAvailable() && Has("off_cabinet_person"); }
bool StanceAvailable() { return Has("off_ai_stance"); }
bool DefconAvailable() { return Has("off_defcon") && Has("defcon_war_mask"); }
bool InitiativeAvailable() { return Has("off_ai_initiative"); }
bool ConquestAvailable() { return Has("off_conquest_choice"); }

// Re-write a locked stance after RebuildGovernment / ChangeGovernment overwrote it (spec G2, G7).
void ReapplyStanceLock(uint16_t cvp, uintptr_t rec) {
    const mods::RegionMods* m = mods::FindRegion(mods::State(), cvp);
    if (!m || !(m->flags & mods::kModLockStance) || !StanceAvailable()) return;
    const uint64_t off = Val("off_ai_stance");
    if (!InRegion(off, 1) || off < 1) return;
    if (m->stance < kStanceCount) SafeWrite(rec + static_cast<uintptr_t>(off), m->stance);
    if (m->agenda < kAgendaCount) SafeWrite(rec + static_cast<uintptr_t>(off - 1), m->agenda);
}

const char* DeptName(int dept) {
    static const char* const k[kCabinetSize] = {"department 1", "department 2", "department 3",
                                                "department 4", "department 5", "department 6"};
    return dept >= 0 && dept < kCabinetSize ? k[dept] : "department";
}

std::string PersonLabel(int person) {
    PersonInfo p;
    if (ReadPerson(person, p) && !p.name.empty()) return p.name;
    return "person #" + std::to_string(person);
}

const char* ConquestName(int c) {
    switch (c) {
    case kConquestAnnex: return "annex";
    case kConquestColonize: return "colonize";
    case kConquestLiberate: return "liberate";
    default: return "unknown";
    }
}

// ================================================================ G2 kReshuffleCabinet
bool ApplyReshuffle(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t ministersOnly = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (ministersOnly > 1) { error = "invalid reshuffle mode"; return false; }
    if (!Has("rebuild_government")) { error = "cabinet changes are unavailable on this PC"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    if (!SafeCallVoid(SigAddr("rebuild_government"), rec, static_cast<uint64_t>(ministersOnly), uint64_t{0})) {
        error = "the game faulted while rebuilding the government";
        return false;
    }
    ReapplyStanceLock(cvp, rec);
    return true;
}

std::string DescribeReshuffle(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t ministersOnly = r.u8();
    if (!r.done()) return "Reshuffle cabinet (malformed)";
    return (ministersOnly ? "Reshuffled the ministers of " : "Rebuilt the government of ") + RegionLabel(cvp);
}

// ================================================================ G3 kAppointMinister
// Person seated anywhere (any region, any department) other than (exceptRec, exceptDept).
bool PersonSeated(int person, uintptr_t exceptRec, int exceptDept) {
    const int maxIdx = std::min(game::RegionMaxIndex(), game::detail::kMaxRegions - 1);
    for (int i = 1; i <= maxIdx; ++i) {
        const uintptr_t rec = game::RegionPtr(i);
        if (!rec) continue;
        for (int d = 0; d < kCabinetSize; ++d) {
            if (rec == exceptRec && d == exceptDept) continue;
            if (CabinetPerson(rec, d) == person) return true;
        }
    }
    return false;
}

bool MinisterEligible(int person, uintptr_t rec, int dept, std::string& error) {
    const uintptr_t p = PersonAddr(person);
    if (!p) { error = Printf("person %d does not exist", person); return false; }
    if (ReadOr<int32_t>(p + kPersonType, -1) != 0) { error = PersonLabel(person) + " is not a minister candidate"; return false; }
    if (ReadOr<uint8_t>(p + kPersonFlags, 0xFF) & (kPersonDead | kPersonHeadOfState | kPersonExcluded)) {
        error = PersonLabel(person) + " cannot serve (dead, head of state or excluded)";
        return false;
    }
    if (PersonSeated(person, rec, dept)) { error = PersonLabel(person) + " already holds a cabinet post"; return false; }
    return true;
}

bool ApplyAppointMinister(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t dept = r.u8();
    const int32_t person = r.i32();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (!CabinetAvailable()) { error = "cabinet changes are unavailable on this PC"; return false; }
    if (dept >= kCabinetSize) { error = Printf("invalid department %d", static_cast<int>(dept)); return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    if (CabinetPerson(rec, dept) == person) return true;   // already seated: deterministic no-op
    if (!MinisterEligible(person, rec, dept, error)) return false;
    const uint64_t off = Val("off_cabinet_person") + static_cast<uint64_t>(dept) * kCabinetStride;
    if (!WriteMirrored(rec, off, person)) { error = "the cabinet write failed"; return false; }
    return true;   // flag 0x4 (head of state) is never set for ministers
}

std::string DescribeAppointMinister(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t dept = r.u8();
    const int32_t person = r.i32();
    if (!r.done()) return "Appoint minister (malformed)";
    return "Appointed " + PersonLabel(person) + " to " + DeptName(dept) + " of " + RegionLabel(cvp);
}

// ================================================================ G4 kSetLeader
bool ApplySetLeader(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t person = r.i32();
    const uint8_t mode = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (mode != kLeaderNative && mode != kLeaderDirect) { error = "invalid leader mode"; return false; }
    if (!PeopleAvailable()) { error = "leader changes are unavailable on this PC"; return false; }
    if (mode == kLeaderNative && !Has("change_government")) { error = "the game's leader change is unavailable on this PC"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    const uintptr_t p = PersonAddr(person);
    if (!rec) { error = "region record missing"; return false; }
    if (!p) { error = Printf("person %d does not exist", person); return false; }
    game::SimLock lock;
    if (ReadOr<int32_t>(p + kPersonType, -1) != 2) { error = PersonLabel(person) + " is not a leader candidate"; return false; }
    const uint8_t flags = ReadOr<uint8_t>(p + kPersonFlags, 0xFF);
    if (flags & kPersonDead) { error = PersonLabel(person) + " is dead"; return false; }
    const uint16_t current = ReadOr<uint16_t>(rec + kLeaderOff, 0);
    if (current == person) return true;   // already the leader
    if (mode == kLeaderNative) {
        // ChangeGovernment(R, current govtype, person, 0, [20] 0, [28] 1, [30] 1, [38] 1) - template 767DCD.
        const uint64_t gov = static_cast<uint64_t>(GovTypeOfRegion(rec));
        if (!SafeCallVoid(SigAddr("change_government"), rec, gov, static_cast<uint64_t>(static_cast<uint32_t>(person)), uint64_t{0},
                          uint64_t{0}, uint64_t{1}, uint64_t{1}, uint64_t{1})) {
            error = "the game faulted while changing the leader";
            return false;
        }
    } else {
        if (flags & kPersonHeadOfState) { error = PersonLabel(person) + " already leads another country"; return false; }
        if (!SafeWrite(p + kPersonFlags, static_cast<uint8_t>(flags | kPersonHeadOfState)) ||
            !SafeWrite(rec + kLeaderOff, static_cast<uint16_t>(person))) {
            error = "the leader write failed";
            return false;
        }
        const uint64_t so = Val("off_ai_stance");
        const int32_t st = ReadOr<int32_t>(p + kPersonStance, -1);
        if (InRegion(so, 1) && st >= 0 && st < kStanceCount) SafeWrite(rec + static_cast<uintptr_t>(so), static_cast<uint8_t>(st));
    }
    ReapplyStanceLock(cvp, rec);
    return true;
}

std::string DescribeSetLeader(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t person = r.i32();
    const uint8_t mode = r.u8();
    if (!r.done()) return "Set leader (malformed)";
    return "Made " + PersonLabel(person) + " leader of " + RegionLabel(cvp) + (mode == kLeaderDirect ? " (direct)" : "");
}

// ================================================================ G5 kChangeGovernment
bool ApplyChangeGovernment(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t gov = r.u8();
    const uint8_t mode = r.u8();
    const uint8_t fx = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (mode != kGovFull && mode != kGovLight) { error = "invalid change mode"; return false; }
    if (fx > 1) { error = "invalid effects flag"; return false; }
    if (mode == kGovFull && !Has("change_government")) { error = "government changes are unavailable on this PC"; return false; }
    if (mode == kGovLight && !Has("rebuild_government")) { error = "government changes are unavailable on this PC"; return false; }
    if (!GovTypesInUse().count(gov)) { error = Printf("government type %d is not in use in this scenario", static_cast<int>(gov)); return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    if (mode == kGovFull) {
        if (!SafeCallVoid(SigAddr("change_government"), rec, static_cast<uint64_t>(gov), uint64_t{0}, static_cast<uint64_t>(fx),
                          uint64_t{0}, uint64_t{1}, uint64_t{1}, uint64_t{1})) {
            error = "the game faulted while changing the government";
            return false;
        }
    } else {
        if (!SafeWrite(rec + static_cast<uintptr_t>(GovTypeOffset()), gov)) { error = "the government type write failed"; return false; }
        if (!SafeCallVoid(SigAddr("rebuild_government"), rec, uint64_t{0}, uint64_t{1})) {
            error = "the game faulted while rebuilding the government";
            return false;
        }
    }
    ReapplyStanceLock(cvp, rec);
    return true;
}

std::string DescribeChangeGovernment(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t gov = r.u8();
    const uint8_t mode = r.u8();
    r.u8();
    if (!r.done()) return "Change government (malformed)";
    return "Changed the government of " + RegionLabel(cvp) + " to " + GovTypeName(gov) + (mode == kGovLight ? " (light)" : "");
}

// ================================================================ G6 kKillLeader (host)
bool ApplyKillLeader(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Host, kCatGovernment, idx, error)) return false;
    if (!PeopleAvailable() || !Has("rebuild_government")) { error = "removing the leader is unavailable on this PC"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    const int leader = ReadOr<uint16_t>(rec + kLeaderOff, 0);
    if (leader == 0) { error = RegionLabel(cvp) + " has no leader"; return false; }
    const uintptr_t p = PersonAddr(leader);
    if (!p) { error = "the leader record is missing"; return false; }
    const uint8_t flags = ReadOr<uint8_t>(p + kPersonFlags, 0);
    if (!SafeWrite(p + kPersonFlags, static_cast<uint8_t>(flags | kPersonDead))) { error = "the leader write failed"; return false; }
    if (!SafeCallVoid(SigAddr("rebuild_government"), rec, uint64_t{0}, uint64_t{0})) {
        error = "the game faulted while rebuilding the government";
        return false;
    }
    ReapplyStanceLock(cvp, rec);
    return true;
}

std::string DescribeKillLeader(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Remove leader (malformed)";
    return "Removed the leader of " + RegionLabel(cvp);
}

// ================================================================ G7 kSetAiStance
bool ApplySetAiStance(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t stance = r.u8();
    const uint8_t agenda = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (!StanceAvailable()) { error = "AI stance is unavailable on this PC"; return false; }
    if (stance != 0xFF && stance >= kStanceCount) { error = "invalid stance"; return false; }
    if (agenda != 0xFF && agenda >= kAgendaCount) { error = "invalid agenda"; return false; }
    if (stance == 0xFF && agenda == 0xFF) { error = "nothing to change"; return false; }
    const uint64_t off = Val("off_ai_stance");
    if (!InRegion(off, 1) || off < 1) { error = "invalid stance offset"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    if (stance != 0xFF && !SafeWrite(rec + static_cast<uintptr_t>(off), stance)) { error = "the stance write failed"; return false; }
    if (agenda != 0xFF && !SafeWrite(rec + static_cast<uintptr_t>(off - 1), agenda)) { error = "the agenda write failed"; return false; }
    return true;
}

std::string DescribeSetAiStance(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t stance = r.u8();
    const uint8_t agenda = r.u8();
    if (!r.done()) return "Set AI stance (malformed)";
    std::string what;
    if (stance != 0xFF) what = "stance " + AiStanceName(stance);
    if (agenda != 0xFF) what += (what.empty() ? "agenda " : " and agenda ") + AiAgendaName(agenda);
    return "Set the AI " + what + " of " + RegionLabel(cvp);
}

// ================================================================ G8 kSetDefcon
bool ApplySetDefcon(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t v = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (!DefconAvailable()) { error = "DEFCON is unavailable on this PC"; return false; }
    if (v > 4) { error = "DEFCON level out of range"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    // Same clamp as the game's cmd 0x80: at war with a masked region -> v >= 2, otherwise v <= 3.
    const int32_t value = DefconWarClamp(rec) ? std::max<int32_t>(v, 2) : std::min<int32_t>(v, 3);
    if (!WriteMirrored(rec, Val("off_defcon"), value)) { error = "the DEFCON write failed"; return false; }
    return true;
}

std::string DescribeSetDefcon(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t v = r.u8();
    if (!r.done()) return "Set DEFCON (malformed)";
    return Printf("Set %s to DEFCON %d", RegionLabel(cvp).c_str(), 5 - std::min<int>(v, 4));
}

// ================================================================ G9 kSetAiInitiative
bool ApplySetAiInitiative(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t mask = r.u8();
    const uint8_t value = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (!InitiativeAvailable()) { error = "AI initiative is unavailable on this PC"; return false; }
    if (mask == 0 || mask > 0x0F) { error = "invalid domain mask"; return false; }
    if (value > 100) { error = "initiative must be 0..100"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    const uint64_t off = Val("off_ai_initiative");
    for (int i = 0; i < 4; ++i)
        if ((mask & (1u << i)) && !WriteMirrored(rec, off + static_cast<uint64_t>(i), value)) { error = "the initiative write failed"; return false; }
    return true;
}

const char* DomainName(int i) {
    static const char* const k[4] = {"land", "air", "sea", "other"};
    return i >= 0 && i < 4 ? k[i] : "domain";
}

std::string DescribeSetAiInitiative(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t mask = r.u8();
    const uint8_t value = r.u8();
    if (!r.done()) return "Set AI initiative (malformed)";
    std::string which;
    if (mask == 0x0F) which = "every domain";
    else
        for (int i = 0; i < 4; ++i)
            if (mask & (1u << i)) which += (which.empty() ? "" : ", ") + std::string(DomainName(i));
    return Printf("Set the AI initiative of %s (%s) to %d", RegionLabel(cvp).c_str(), which.c_str(), static_cast<int>(value));
}

// ================================================================ G10 kSetConquestChoice
bool WriteConquest(uintptr_t rec, int self, int target, uint8_t choice) {
    const uint64_t base = Val("off_conquest_choice");
    const int maxIdx = std::min(game::RegionMaxIndex(), game::detail::kMaxRegions - 1);
    bool ok = true;
    for (int t = 1; t <= maxIdx; ++t) {
        if (t == self || (target && t != target)) continue;
        const uint64_t off = base + static_cast<uint64_t>(t) * kConquestStride;
        if (ReadOr<uint8_t>(rec + static_cast<uintptr_t>(off), 0xFF) == choice) continue;
        ok &= WriteMirrored(rec, off, choice);
    }
    return ok;
}

bool ApplySetConquestChoice(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t tcvp = r.u16();
    const uint8_t choice = r.u8();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (!ConquestAvailable()) { error = "conquest presets are unavailable on this PC"; return false; }
    if (choice > kConquestLiberate) { error = "invalid conquest choice"; return false; }
    int target = 0;
    if (tcvp != 0) {
        target = RegionFromCvp(tcvp, error, "target");
        if (!target) return false;
        if (target == idx) { error = "a country has no conquest preset for itself"; return false; }
    }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    if (!WriteConquest(rec, idx, target, choice)) { error = "a conquest preset write failed"; return false; }
    return true;
}

std::string DescribeSetConquestChoice(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t tcvp = r.u16();
    const uint8_t choice = r.u8();
    if (!r.done()) return "Set conquest preset (malformed)";
    const std::string target = tcvp ? RegionLabel(tcvp) : std::string("every country");
    return RegionLabel(cvp) + " will " + ConquestName(choice) + " " + target + " when conquered";
}

// ================================================================ G11 kRegionDecision [M]
bool ApplyRegionDecision(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    int16_t x = 0, y = 0;
    r.pod(x);
    r.pod(y);
    const uint8_t flag = r.u8();
    const uint8_t action = r.u8();
    const uint16_t tcvp = r.u16();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (!Has("region_decision_exec")) { error = "identity decisions are unavailable on this PC"; return false; }
    if (action != kDecisionAdoptIdentity && action != kDecisionRevertIdentity) { error = Printf("decision %d is not supported", static_cast<int>(action)); return false; }
    if (flag > 1) { error = "invalid decision flag"; return false; }
    if (!HexInMap(x, y)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
    int target = 0;
    if (tcvp != 0) {
        target = RegionFromCvp(tcvp, error, "target");
        if (!target) return false;
    } else if (action == kDecisionAdoptIdentity) {
        error = "choose the identity to adopt";
        return false;
    }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    // RegionDecision(rcx R, dl 1, r8d packed hex, r9d flag, [20] action, [28] target index).
    uint64_t ignored = 0;
    if (!SafeCall(SigAddr("region_decision_exec"), &ignored, rec, uint64_t{1}, static_cast<uint64_t>(PackHex(x, y)),
                  static_cast<uint64_t>(flag), static_cast<uint64_t>(action), static_cast<uint64_t>(target))) {
        error = "the game faulted while applying the decision";
        return false;
    }
    return true;
}

std::string DescribeRegionDecision(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    int16_t x = 0, y = 0;
    r.pod(x);
    r.pod(y);
    r.u8();
    const uint8_t action = r.u8();
    const uint16_t tcvp = r.u16();
    if (!r.done()) return "Identity decision (malformed)";
    if (action == kDecisionRevertIdentity) return RegionLabel(cvp) + " reverted its identity";
    return RegionLabel(cvp) + " adopted the identity of " + RegionLabel(tcvp);
}

// ================================================================ G12 kRenameRegion
bool NameOk(std::string_view name, std::string& error) {
    if (name.empty() || name.size() > kMaxNameLen) { error = "the name must be 1 to 63 characters"; return false; }
    bool visible = false;
    for (char ch : name) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u < 0x20 || u > 0x7E) { error = "the name may only use printable ASCII characters"; return false; }
        visible |= u != ' ';
    }
    if (!visible) { error = "the name is blank"; return false; }
    return true;
}

bool ApplyRename(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const std::string name = r.str(kMaxNameLen);
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    if (!Has("region_set_name")) { error = "renaming is unavailable on this PC"; return false; }
    if (!NameOk(name, error)) return false;
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    // Never pass the region's own name pointer (freed before it is copied): always a local copy.
    char buf[kMaxNameLen + 1] = {};
    std::memcpy(buf, name.data(), name.size());
    game::SimLock lock;
    if (!SafeCallVoid(SigAddr("region_set_name"), rec, static_cast<const char*>(buf), static_cast<const char*>(nullptr))) {
        error = "the game faulted while renaming";
        return false;
    }
    return true;
}

std::string DescribeRename(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const std::string name = r.str(kMaxNameLen);
    if (!r.done()) return "Rename (malformed)";
    std::string clean;
    for (char ch : name) clean.push_back((ch >= 0x20 && ch <= 0x7E) ? ch : '?');
    // Describe may run after the apply, so the current label could already be the new name.
    return Printf("Renamed the country with CVP id %u to %s", static_cast<unsigned>(cvp), clean.c_str());
}

// ================================================================ G13 kSetFlag
bool ApplySetFlag(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t flag = r.u16();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    const uint64_t off = Val("off_flagnum");
    if (!InRegion(off, 2)) { error = "flags are unavailable on this PC"; return false; }
    if (flag == 0 || flag >= kMaxFlag) { error = "flag index out of range"; return false; }
    const std::vector<uint16_t> used = FlagsInUseImpl();
    if (!std::binary_search(used.begin(), used.end(), flag)) { error = Printf("flag %u is not loaded in this scenario", static_cast<unsigned>(flag)); return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    if (!SafeWrite(rec + static_cast<uintptr_t>(off), flag)) { error = "the flag write failed"; return false; }
    return true;
}

std::string DescribeSetFlag(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t flag = r.u16();
    if (!r.done()) return "Set flag (malformed)";
    return Printf("Changed the flag of %s to flag %u", RegionLabel(cvp).c_str(), static_cast<unsigned>(flag));
}

// ================================================================ G14 kSetColor
bool ApplySetColor(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint32_t argb = r.u32();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatGovernment, idx, error)) return false;
    const uint64_t off = Val("off_region_color");
    if (!InRegion(off, 4)) { error = "map colours are unavailable on this PC"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    game::SimLock lock;
    if (!SafeWrite(rec + static_cast<uintptr_t>(off), argb | 0xFF000000u)) { error = "the colour write failed"; return false; }
    return true;
}

std::string DescribeSetColor(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint32_t argb = r.u32();
    if (!r.done()) return "Set map colour (malformed)";
    return Printf("Changed the map colour of %s to #%06X", RegionLabel(cvp).c_str(), argb & 0xFFFFFFu);
}

// ================================================================ day enforcer (G7 / G9 / G10 locks)
void GovernmentDayEnforcer(int32_t) {
    const mods::ModState& s = mods::State();
    if (s.regions.empty()) return;
    const uint32_t mask = mods::kModLockStance | mods::kModLockInitiative | mods::kModAiColonize;
    const uint64_t stanceOff = Val("off_ai_stance");
    const uint64_t initOff = Val("off_ai_initiative");
    for (const auto& [cvp, m] : s.regions) {
        if (!(m.flags & mask)) continue;
        const int idx = game::RegionIndexFromCvp(cvp);
        if (idx <= 0 || idx > game::RegionMaxIndex() || !game::RegionActive(idx)) continue;
        const uintptr_t rec = game::RegionPtr(idx);
        if (!rec) continue;
        if ((m.flags & mods::kModLockStance) && InRegion(stanceOff, 1) && stanceOff >= 1) {
            if (m.stance < kStanceCount && ReadOr<uint8_t>(rec + static_cast<uintptr_t>(stanceOff), 0xFF) != m.stance)
                SafeWrite(rec + static_cast<uintptr_t>(stanceOff), m.stance);
            if (m.agenda < kAgendaCount && ReadOr<uint8_t>(rec + static_cast<uintptr_t>(stanceOff - 1), 0xFF) != m.agenda)
                SafeWrite(rec + static_cast<uintptr_t>(stanceOff - 1), m.agenda);
        }
        if ((m.flags & mods::kModLockInitiative) && InRegion(initOff, 4)) {
            for (int i = 0; i < 4; ++i) {
                const uint8_t v = m.initiative[i];
                if (v > 100) continue;   // 0xFF = not locked
                if (ReadOr<uint8_t>(rec + static_cast<uintptr_t>(initOff + i), 0xFF) != v) WriteMirrored(rec, initOff + static_cast<uint64_t>(i), v);
            }
        }
        if ((m.flags & mods::kModAiColonize) && ConquestAvailable()) {
            const uint8_t choice = (m.conquestChoice == kConquestColonize || m.conquestChoice == kConquestLiberate) ? m.conquestChoice
                                                                                                                   : static_cast<uint8_t>(kConquestColonize);
            WriteConquest(rec, idx, 0, choice);
        }
    }
}

} // namespace

// ================================================================ registration
namespace detail {
void RegisterGovernmentCommands() {
    const sync::CommandType types[] = {
        {kReshuffleCabinet,  "Reshuffle cabinet",    &ApplyReshuffle,           &DescribeReshuffle},
        {kAppointMinister,   "Appoint minister",     &ApplyAppointMinister,     &DescribeAppointMinister},
        {kSetLeader,         "Set leader",           &ApplySetLeader,           &DescribeSetLeader},
        {kChangeGovernment,  "Change government",    &ApplyChangeGovernment,    &DescribeChangeGovernment},
        {kKillLeader,        "Remove leader",        &ApplyKillLeader,          &DescribeKillLeader},
        {kSetAiStance,       "Set AI stance",        &ApplySetAiStance,         &DescribeSetAiStance},
        {kSetDefcon,         "Set DEFCON",           &ApplySetDefcon,           &DescribeSetDefcon},
        {kSetAiInitiative,   "Set AI initiative",    &ApplySetAiInitiative,     &DescribeSetAiInitiative},
        {kSetConquestChoice, "Set conquest preset",  &ApplySetConquestChoice,   &DescribeSetConquestChoice},
        {kRegionDecision,    "Identity decision",    &ApplyRegionDecision,      &DescribeRegionDecision},
        {kRenameRegion,      "Rename country",       &ApplyRename,              &DescribeRename},
        {kSetFlag,           "Set flag",             &ApplySetFlag,             &DescribeSetFlag},
        {kSetColor,          "Set map colour",       &ApplySetColor,            &DescribeSetColor},
    };
    for (const auto& t : types) sync::RegisterCommand(t);
    mods::AddDayEnforcer(&GovernmentDayEnforcer);
    SC_DEBUG(kLog, "government commands registered (people=%d cabinet=%d stance=%d defcon=%d initiative=%d conquest=%d)",
             PeopleAvailable(), CabinetAvailable(), StanceAvailable(), DefconAvailable(), InitiativeAvailable(), ConquestAvailable());
}
} // namespace detail

// ================================================================ reads (UI thread)
bool ReadPerson(int person, PersonInfo& out) {
    const uintptr_t p = PersonAddr(person);
    if (!p) return false;
    out = PersonInfo{};
    out.index = person;
    out.type = ReadOr<int32_t>(p + kPersonType, -1);
    out.flags = ReadOr<uint8_t>(p + kPersonFlags, 0);
    out.age = ReadOr<uint8_t>(p + kPersonAge, 0);
    out.picnum = ReadOr<int32_t>(p + kPersonPic, 0);
    const float pol = ReadOr<float>(p + kPersonPolitics, 0.0f);
    out.politics = std::isfinite(pol) ? static_cast<int>(std::lround(pol)) : 0;
    out.specialty = ReadOr<uint32_t>(p + kPersonSpecialty, 0);
    out.aiStance = ReadOr<int32_t>(p + kPersonStance, -1);
    std::string first = ReadName(p + kPersonFirst), last = ReadName(p + kPersonLast);
    out.name = first.empty() ? last : (last.empty() ? first : first + " " + last);
    return true;
}

std::vector<PersonInfo> People(int type) {
    std::vector<PersonInfo> out;
    const int n = PeopleCount();
    for (int i = 1; i < n; ++i) {
        PersonInfo p;
        if (!ReadPerson(i, p)) continue;
        if (type >= 0 && p.type != type) continue;
        out.push_back(std::move(p));
    }
    std::stable_sort(out.begin(), out.end(), [](const PersonInfo& a, const PersonInfo& b) {
        const bool da = (a.flags & kPersonDead) != 0, db = (b.flags & kPersonDead) != 0;
        if (da != db) return !da;   // living people first
        return a.name < b.name;
    });
    return out;
}

bool ReadGovernment(int region, GovernmentInfo& out) {
    out = GovernmentInfo{};
    if (!game::RegionActive(region)) return false;
    const uintptr_t rec = game::RegionPtr(region);
    if (!rec) return false;
    out.valid = true;
    out.leader = ReadOr<uint16_t>(rec + kLeaderOff, 0);
    out.opposition = ReadOr<uint16_t>(rec + kOppositionOff, 0);
    if (CabinetAvailable())
        for (int d = 0; d < kCabinetSize; ++d) out.cabinet[d] = CabinetPerson(rec, d);
    out.govType = GovTypeOfRegion(rec);
    if (StanceAvailable()) {
        const uint64_t off = Val("off_ai_stance");
        if (InRegion(off, 1) && off >= 1) {
            out.aiStance = ReadOr<uint8_t>(rec + static_cast<uintptr_t>(off), 0xFF);
            out.aiAgenda = ReadOr<uint8_t>(rec + static_cast<uintptr_t>(off - 1), 0xFF);
            if (out.aiStance >= kStanceCount) out.aiStance = -1;
            if (out.aiAgenda >= kAgendaCount) out.aiAgenda = -1;
        }
    }
    if (const uint64_t off = Val("off_defcon"); InRegion(off, 4)) {
        const int32_t v = ReadOr<int32_t>(rec + static_cast<uintptr_t>(off), -1);
        out.defcon = (v >= 0 && v <= 4) ? v : -1;
    }
    if (const uint64_t off = Val("off_ai_initiative"); InRegion(off, 4))
        for (int i = 0; i < 4; ++i) {
            const uint8_t v = ReadOr<uint8_t>(rec + static_cast<uintptr_t>(off + i), 0xFF);
            out.initiative[i] = v <= 100 ? v : -1;
        }
    if (const uint64_t off = Val("off_electiondate"); InRegion(off, 4)) out.electionDate = ReadOr<int32_t>(rec + static_cast<uintptr_t>(off), 0);
    if (const uint64_t off = Val("off_flagnum"); InRegion(off, 2)) out.flag = ReadOr<uint16_t>(rec + static_cast<uintptr_t>(off), 0);
    if (const uint64_t off = Val("off_region_color"); InRegion(off, 4)) out.color = ReadOr<uint32_t>(rec + static_cast<uintptr_t>(off), 0);
    if (const uint64_t off = Val("off_region_name"); InRegion(off, 8)) out.displayName = ReadName(rec + static_cast<uintptr_t>(off), 96);
    if (out.displayName.empty()) out.displayName = game::RegionName(region);
    return true;
}

int GovTypeCount() {
    const std::set<int> used = GovTypesInUse();
    return used.empty() ? 0 : *used.rbegin();
}

bool GovTypeValid(int govType) { return govType >= 1 && govType <= kMaxGovType && GovTypesInUse().count(govType) != 0; }

std::string GovTypeName(int govType) {
    std::string n = LocalizedString("govtype", govType);
    return n.empty() ? "Government type " + std::to_string(govType) : n;
}

std::string AiStanceName(int stance) {
    if (stance >= 0 && stance < kStanceCount)
        if (const uintptr_t names = SigAddr("ai_stance_names")) {
            std::string n = ReadName(names + static_cast<uintptr_t>(stance) * 8, 48);
            if (!n.empty()) return n;
        }
    return "Stance " + std::to_string(stance);
}

std::string AiAgendaName(int agenda) {
    std::string n = (agenda >= 0 && agenda < kAgendaCount) ? LocalizedString("playeragendas", agenda) : std::string();
    return n.empty() ? "Agenda " + std::to_string(agenda) : n;
}

int ConquestChoiceOf(int region, int target) {
    if (!ConquestAvailable() || target <= 0 || target >= game::detail::kMaxRegions) return -1;
    const uintptr_t rec = game::RegionPtr(region);
    if (!rec) return -1;
    const uint64_t off = Val("off_conquest_choice") + static_cast<uint64_t>(target) * kConquestStride;
    if (!InRegion(off, 1)) return -1;
    const uint8_t v = ReadOr<uint8_t>(rec + static_cast<uintptr_t>(off), 0xFF);
    return v <= kConquestLiberate ? v : -1;
}

std::vector<uint16_t> FlagsInUse() { return FlagsInUseImpl(); }

// ================================================================ submitters (UI thread)
namespace {
bool Prepare(int region, uint16_t& cvp, Rule rule, std::string* why) {
    if (!GameReady(why)) return false;
    if (!RegionOk(region, cvp, why)) return false;
    return CheckAllowed(kCatGovernment, rule, region, why);
}
} // namespace

bool ReshuffleCabinet(int region, bool ministersOnly, std::string* why) {
    if (!Need(Has("rebuild_government"), "Cabinet reshuffle", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    wire::Writer w;
    w.u16(cvp).u8(ministersOnly ? 1 : 0);
    return Send(kReshuffleCabinet, w, why);
}

bool AppointMinister(int region, int dept, int person, std::string* why) {
    if (!Need(CabinetAvailable(), "Cabinet editing", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (dept < 0 || dept >= kCabinetSize) { SetWhy(why, "invalid department"); return false; }
    std::string err;
    const uintptr_t rec = game::RegionPtr(region);
    if (CabinetPerson(rec, dept) == person) { SetWhy(why, PersonLabel(person) + " already holds this post"); return false; }
    if (!MinisterEligible(person, rec, dept, err)) { SetWhy(why, err); return false; }
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(dept)).i32(person);
    return Send(kAppointMinister, w, why);
}

bool SetLeader(int region, int person, int mode, std::string* why) {
    if (!Need(PeopleAvailable() && (mode == kLeaderDirect || Has("change_government")), "Leader change", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (mode != kLeaderNative && mode != kLeaderDirect) { SetWhy(why, "invalid mode"); return false; }
    PersonInfo p;
    if (!ReadPerson(person, p)) { SetWhy(why, Printf("person %d does not exist", person)); return false; }
    if (p.type != 2) { SetWhy(why, PersonLabel(person) + " is not a leader candidate"); return false; }
    if (p.flags & kPersonDead) { SetWhy(why, PersonLabel(person) + " is dead"); return false; }
    wire::Writer w;
    w.u16(cvp).i32(person).u8(static_cast<uint8_t>(mode));
    return Send(kSetLeader, w, why);
}

bool ChangeGovernment(int region, int govType, int mode, bool applyEffects, std::string* why) {
    if (!Need(mode == kGovLight ? Has("rebuild_government") : Has("change_government"), "Government change", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (mode != kGovFull && mode != kGovLight) { SetWhy(why, "invalid mode"); return false; }
    if (!GovTypeValid(govType)) { SetWhy(why, Printf("government type %d is not in use in this scenario", govType)); return false; }
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(govType)).u8(static_cast<uint8_t>(mode)).u8(applyEffects ? 1 : 0);
    return Send(kChangeGovernment, w, why);
}

bool KillLeader(int region, std::string* why) {
    if (!Need(PeopleAvailable() && Has("rebuild_government"), "Removing the leader", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Host, why)) return false;
    GovernmentInfo gi;
    if (!ReadGovernment(region, gi) || gi.leader == 0) { SetWhy(why, game::RegionName(region) + " has no leader"); return false; }
    wire::Writer w;
    w.u16(cvp);
    return Send(kKillLeader, w, why);
}

bool SetAiStance(int region, int stance, int agenda, std::string* why) {
    if (!Need(StanceAvailable(), "AI stance", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (stance >= kStanceCount || agenda >= kAgendaCount) { SetWhy(why, "invalid stance or agenda"); return false; }
    if (stance < 0 && agenda < 0) { SetWhy(why, "nothing to change"); return false; }
    wire::Writer w;
    w.u16(cvp).u8(stance < 0 ? 0xFF : static_cast<uint8_t>(stance)).u8(agenda < 0 ? 0xFF : static_cast<uint8_t>(agenda));
    return Send(kSetAiStance, w, why);
}

bool SetDefcon(int region, int value, std::string* why) {
    if (!Need(DefconAvailable(), "DEFCON", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (value < 0 || value > 4) { SetWhy(why, "DEFCON level out of range"); return false; }
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(value));
    return Send(kSetDefcon, w, why);
}

bool SetAiInitiative(int region, uint8_t domainMask, int value, std::string* why) {
    if (!Need(InitiativeAvailable(), "AI initiative", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (domainMask == 0 || domainMask > 0x0F) { SetWhy(why, "choose at least one domain"); return false; }
    if (value < 0 || value > 100) { SetWhy(why, "initiative must be 0..100"); return false; }
    wire::Writer w;
    w.u16(cvp).u8(domainMask).u8(static_cast<uint8_t>(value));
    return Send(kSetAiInitiative, w, why);
}

bool SetConquestChoice(int region, int target, int choice, std::string* why) {
    if (!Need(ConquestAvailable(), "Conquest presets", why)) return false;
    uint16_t cvp = 0, tcvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (target != 0) {
        if (!RegionOk(target, tcvp, why, "target")) return false;
        if (target == region) { SetWhy(why, "a country has no conquest preset for itself"); return false; }
    }
    if (choice < 0 || choice > kConquestLiberate) { SetWhy(why, "invalid conquest choice"); return false; }
    wire::Writer w;
    w.u16(cvp).u16(tcvp).u8(static_cast<uint8_t>(choice));
    return Send(kSetConquestChoice, w, why);
}

bool RegionDecision(int region, int x, int y, int flag, int action, int targetRegion, std::string* why) {
    if (!Need(Has("region_decision_exec"), "Identity decisions", why)) return false;
    uint16_t cvp = 0, tcvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (action != kDecisionAdoptIdentity && action != kDecisionRevertIdentity) { SetWhy(why, "only identity decisions are supported"); return false; }
    if (flag < 0 || flag > 1) { SetWhy(why, "invalid decision flag"); return false; }
    if (!HexInMap(x, y)) { SetWhy(why, Printf("hex (%d, %d) is outside the map", x, y)); return false; }
    if (targetRegion != 0) {
        if (!RegionOk(targetRegion, tcvp, why, "target")) return false;
    } else if (action == kDecisionAdoptIdentity) {
        SetWhy(why, "choose the identity to adopt");
        return false;
    }
    wire::Writer w;
    w.u16(cvp).pod(static_cast<int16_t>(x)).pod(static_cast<int16_t>(y)).u8(static_cast<uint8_t>(flag)).u8(static_cast<uint8_t>(action)).u16(tcvp);
    return Send(kRegionDecision, w, why);
}

bool RenameRegion(int region, std::string_view name, std::string* why) {
    if (!Need(Has("region_set_name"), "Renaming", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    std::string err;
    if (!NameOk(name, err)) { SetWhy(why, err); return false; }
    wire::Writer w;
    w.u16(cvp).str(name);
    return Send(kRenameRegion, w, why);
}

bool SetFlag(int region, int flag, std::string* why) {
    if (!Need(InRegion(Val("off_flagnum"), 2), "Flags", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    if (flag <= 0 || flag >= kMaxFlag) { SetWhy(why, "flag index out of range"); return false; }
    const std::vector<uint16_t> used = FlagsInUseImpl();
    if (!std::binary_search(used.begin(), used.end(), static_cast<uint16_t>(flag))) { SetWhy(why, "pick a flag that is loaded in this scenario"); return false; }
    wire::Writer w;
    w.u16(cvp).u16(static_cast<uint16_t>(flag));
    return Send(kSetFlag, w, why);
}

bool SetColor(int region, uint32_t argb, std::string* why) {
    if (!Need(InRegion(Val("off_region_color"), 4), "Map colours", why)) return false;
    uint16_t cvp = 0;
    if (!Prepare(region, cvp, Rule::Own, why)) return false;
    wire::Writer w;
    w.u16(cvp).u32(argb | 0xFF000000u);
    return Send(kSetColor, w, why);
}

} // namespace sc::edits
