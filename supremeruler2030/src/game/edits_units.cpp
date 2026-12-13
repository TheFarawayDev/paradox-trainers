// Military edits (FEATURES_SPEC 2.5, section 3; work package WP4).
//
// Commands (apply on the sim thread, every PC, same slice; payloads little endian, wire::Writer raw):
//   kSpawnUnitsEx     0x0304  u16 cvp, u16 design, u16 count (1..200), i16 x, i16 y, u8 flags, f32 exp, f32 strFrac
//   kUnitsChangeOwner 0x0305  u16 newOwnerCvp, ids                                  host only
//   kUnitsSetField    0x0306  u8 kind, f32 value, ids                                own units (host: any)
//   kUnitsDestroy     0x0307  ids                                                    own units (host: any)
//   kUnitsTeleport    0x0308  i16 x, i16 y, ids                                      own units [M]
//   kDecimate         0x030A  u16 cvp, u8 mode, u8 killPercent (1..100)              host only
//   kSpawnBestUnits   0x030B  u16 cvp, u8 perClass (1..20)                           own country
//   ids = u16 n (1..512), n x u32 unit id. Submitters chunk larger selections into several commands.
//
// Per-country unit modifiers (ModState flags, changed through kSetRegionMods in mods.cpp) are enforced
// here, from sim-thread hooks and enforcers on every PC (FEATURES_SPEC 2.5 M6):
//   Invincible          ApplyLosses handler: losses of units owned by a flagged country are skipped.
//   NoResupply          unit-AI wrappers keep fuel / supply from dropping; every 15th slice the base caps
//                       (strength x Design fuel / supply capacity) are refilled.
//   FastMove            unit-AI and ComputeMovement wrappers set cheat bit 10 (warp9) around the call,
//                       nest-safe, restored even if the game function faults.
//   OneDayBuild         CreateUnit post-hook: units under construction finish within 1.5 days.
//   BuildAnyDesign      CanRegionBuildDesign handler: same arguments as the native allunit cheat.
//   MaxStats            day enforcer: efficiency 1.2, experience 5, morale 1, +0xB4 1, then refresh.
//   AutoReinforce       day enforcer: deployed units that are not carried return to full strength.
//   InstantConstruction day enforcer [M, experimental]: units in reserve / under construction to full strength.
// Every decision reads only replicated state (ModState, game memory), never local UI state.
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
#include <intrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace sc::edits {
namespace {
using namespace detail;
namespace gd = game::detail;

constexpr const char* kLog = "edits";
constexpr int      kMaxSpawn = 200;
constexpr int      kMaxPerClass = 20;
constexpr int      kBestClasses = 20;            // darran_stat_table int32[20]
constexpr uint32_t kUnitDead = 0x8000u;          // +0xF4 bit15
constexpr uint32_t kUnitFacility = 0x2000u;      // +0xF4 bit13
constexpr uint32_t kDesignFacility = 1u;         // Design+EC bit0
constexpr uint32_t kDesignMissile = 2u;          // Design+EC bit1
constexpr uint32_t kDesignNoBuild = 0x1000000u;  // Design+F0
constexpr uint32_t kCombatCacheValid = 0x10000u; // unit + unit_off_combat_cache
constexpr uint8_t  kSpawnFlagMask = kSpawnReserve | kSpawnVeteran | kSpawnFullSupply | kSpawnDefaultHex;
constexpr float    kFillValue = 1e9f;            // "fill to the cap" for fuel / supply

// Unit fields without a signature (RE_NOTES "UNIT FIELDS", FEATURES_SPEC 2.5 M3 / M6).
constexpr uint64_t kOffPanic = 0xB0;      // f32 0 or 1.0
constexpr uint64_t kOffVeteranB4 = 0xB4;  // f32, written 1.0 by veteran spawns and MaxStats
constexpr uint64_t kOffArmour = 0xDC;     // u8 armour upgrade 0..3
constexpr uint64_t kOffCargo = 0x130;     // carried unit list
constexpr uint64_t kOffLocator = 0x148;   // HexRef* of the unit's hex
constexpr uint64_t kOffSaved214 = 0x214;  // second build-flag word saved around ChangeOwner (call site 703F26)
constexpr uint64_t kDesignStatBase = 0x84;   // Design f32 stats used by darran (D+0x84+stat*4)

// ---------------------------------------------------------------- resolved addresses (once, after sigs)
struct Addrs {
    uintptr_t spawnUnits = 0, setStrength = 0, changeOwner = 0, destroyUnit = 0, removeFromHex = 0, moveToHex = 0;
    uintptr_t capitalHex = 0, darranTable = 0, selectedUnits = 0, cheatFlags = 0, terrainTable = 0;
    uint64_t offFlagsEC = 0xEC, offFlagsF0 = 0xF0, offDaysLeft = 0x98, offBuildFlags = 0x1CC, offCombatCache = 0x100;
    uint64_t offBranch = 0x225, offCarrier = 0x138;
};

const Addrs& A() {
    static const Addrs a = [] {
        Addrs r;
        r.spawnUnits = gd::g.spawnUnits ? gd::g.spawnUnits : SigAddr("spawn_units");
        r.setStrength = SigAddr("unit_set_strength");
        r.changeOwner = SigAddr("unit_change_owner");
        r.destroyUnit = SigAddr("destroy_unit");
        r.removeFromHex = SigAddr("remove_unit_from_hex");
        r.moveToHex = SigAddr("move_unit_to_hex");
        r.capitalHex = SigAddr("region_capital_hex");
        r.darranTable = SigAddr("darran_stat_table");
        r.selectedUnits = SigAddr("selected_units");
        r.cheatFlags = SigAddr("cheat_flags");
        r.terrainTable = gd::g.terrainTable ? gd::g.terrainTable : SigAddr("terrain_table");
        r.offFlagsEC = SigOr("design_off_flags_ec", gd::g.off.designFlagsEC);
        r.offFlagsF0 = SigOr("design_off_flags_f0", gd::g.off.designFlagsF0);
        r.offDaysLeft = SigOr("unit_off_days_left", 0x98);
        r.offBuildFlags = SigOr("unit_off_build_flags", gd::g.off.unitBuildFlags);
        r.offCombatCache = SigOr("unit_off_combat_cache", 0x100);
        r.offBranch = SigOr("unit_off_branch", gd::g.off.unitBranch);
        r.offCarrier = gd::g.off.unitCarrier;
        return r;
    }();
    return a;
}

// ---------------------------------------------------------------- small helpers
template <class T> T Rd(uintptr_t addr, T def = T{}) {
    T v = def;
    return SafeRead(addr, v) ? v : def;
}

uintptr_t DesignPtr(int design) {
    if (design < 1 || design > game::DesignMaxId()) return 0;
    const uintptr_t base = gd::Ptr(gd::g.designTable);
    return base ? base + static_cast<uint64_t>(design) * gd::g.off.designStride : 0;
}

// Design checks shared by the spawn commands. Returns the record, or 0 with a reason.
uintptr_t BuildableDesign(int design, std::string& error, bool* missile = nullptr) {
    const uintptr_t d = DesignPtr(design);
    if (!d || Rd<uintptr_t>(d + gd::g.off.designName) == 0) { error = Printf("unit design %d does not exist", design); return 0; }
    const uint32_t ec = Rd<uint32_t>(d + A().offFlagsEC);
    const uint32_t f0 = Rd<uint32_t>(d + A().offFlagsF0);
    if (ec & kDesignFacility) { error = DesignLabel(design) + " is a facility: place it from Map, Place facility"; return 0; }
    if (f0 & kDesignNoBuild) { error = DesignLabel(design) + " cannot be built (the design is marked not buildable)"; return 0; }
    if (missile) *missile = (ec & kDesignMissile) != 0;
    return d;
}

// Strength refresh after efficiency / experience / morale writes (FEATURES_SPEC 2.5 M3): deployed units
// recompute +0x3C / +0x40 through SetStrength(current); units in reserve drop the combat cache instead.
bool RefreshUnit(uintptr_t u) {
    const uint32_t bf = Rd<uint32_t>(u + A().offBuildFlags);
    if (!(bf & 1u)) {
        const float str = Rd<float>(u + gd::g.off.unitStrength);
        return SafeCallVoid(A().setStrength, u, uint8_t{1}, str);
    }
    const uintptr_t cache = u + A().offCombatCache;
    const uint32_t v = Rd<uint32_t>(cache);
    return SafeWrite<uint32_t>(cache, v & ~kCombatCacheValid);
}

bool SetStrength(uintptr_t u, float value) { return SafeCallVoid(A().setStrength, u, uint8_t{1}, value); }

// Unique ids in a deterministic order (sorted).
UnitIds Unique(UnitIds ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

struct LiveUnit { uint32_t id; uintptr_t ptr; int owner; };

// Unit pointer by id, 0 when the unit is gone or already marked dead (+0xF4 bit15).
uintptr_t LivePtr(uint32_t id) {
    const uintptr_t u = FindUnitPtr(id);
    return u && !(Rd<uint32_t>(u + gd::g.off.unitFlags) & kUnitDead) ? u : 0;
}

// Looks every id up (find_unit_by_id); missing / dead units are dropped and counted.
std::vector<LiveUnit> Resolve(const UnitIds& ids, int& missing) {
    std::vector<LiveUnit> out;
    out.reserve(ids.size());
    missing = 0;
    for (uint32_t id : ids) {
        const uintptr_t u = FindUnitPtr(id);
        if (!u || (Rd<uint32_t>(u + gd::g.off.unitFlags) & kUnitDead)) { ++missing; continue; }
        out.push_back({id, u, static_cast<int>(Rd<uint16_t>(u + gd::g.off.unitOwner))});
    }
    return out;
}

// Rule::Own per unit owner: the whole command is refused when any unit is not the sender's (same on every PC).
bool PermitUnits(const sync::Command& c, const std::vector<LiveUnit>& units, std::string& error) {
    for (const LiveUnit& u : units)
        if (!Permit(c, Rule::Own, kCatMilitary, u.owner, error)) {
            error = Printf("unit #%u: %s", u.id & 0x7FFFFFFFu, error.c_str());
            return false;
        }
    return true;
}

std::string Units(size_t n) { return n == 1 ? "1 unit" : Printf("%zu units", n); }

bool TerrainNavigable(uintptr_t cell) {
    const uintptr_t table = gd::Ptr(A().terrainTable);
    if (!table) return false;
    const uint8_t t = static_cast<uint8_t>(Rd<uint8_t>(cell + 6) & 0x1F);
    return (Rd<uint8_t>(table + static_cast<uint64_t>(t) * 0x308 + 0x70) & 1u) != 0;
}

const char* FieldName(int kind) {
    switch (kind) {
    case kUnitHealth: return "health";
    case kUnitFuel: return "fuel";
    case kUnitSupply: return "supply";
    case kUnitEfficiency: return "efficiency";
    case kUnitExperience: return "experience";
    case kUnitMorale: return "morale";
    case kUnitPanic: return "panic";
    case kUnitArmour: return "armour upgrade";
    default: return "unknown field";
    }
}

// Range check of UnitsSetField values (submit and apply side).
bool FieldValueOk(int kind, float v, std::string& error) {
    if (!std::isfinite(v)) { error = "the value must be a finite number"; return false; }
    float lo = 0.0f, hi = 0.0f;
    switch (kind) {
    case kUnitHealth: case kUnitFuel: case kUnitSupply: hi = kFillValue; break;   // clamped per unit
    case kUnitEfficiency: hi = 1.2f; break;
    case kUnitExperience: hi = 5.0f; break;
    case kUnitMorale: hi = 1.2f; break;
    case kUnitPanic:
        if (v != 0.0f && v != 1.0f) { error = "panic must be 0 or 1"; return false; }
        return true;
    case kUnitArmour:
        if (v != std::floor(v) || v < 0.0f || v > 3.0f) { error = "armour upgrade must be 0, 1, 2 or 3"; return false; }
        return true;
    default: error = Printf("invalid unit field kind %d", kind); return false;
    }
    if (v < lo || v > hi) { error = Printf("%s must be between %s and %s", FieldName(kind), FormatNumber(lo).c_str(), FormatNumber(hi).c_str()); return false; }
    return true;
}

std::string FieldValueText(int kind, float v) {
    switch (kind) {
    case kUnitHealth: case kUnitFuel: case kUnitSupply: return v >= kFillValue ? std::string("full") : FormatNumber(v);
    case kUnitEfficiency: case kUnitMorale: return Printf("%.0f%%", static_cast<double>(v) * 100.0);
    case kUnitPanic: return v != 0.0f ? "panicked" : "calm";
    default: return FormatNumber(v);
    }
}

// ================================================================ apply / describe
// -------- kSpawnUnitsEx
bool ApplySpawnUnitsEx(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    const uint16_t count = r.u16();
    int16_t x = 0, y = 0;
    r.pod(x);
    r.pod(y);
    const uint8_t flags = r.u8();
    const float exp = r.f32();
    const float frac = r.f32();
    if (Malformed(r, error)) return false;
    if (!game::Caps().units || !A().spawnUnits) { error = "unit spawning is unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatMilitary, idx, error)) return false;
    if (flags & ~kSpawnFlagMask) { error = Printf("unknown spawn flags 0x%02X", flags); return false; }
    if (count < 1 || count > kMaxSpawn) { error = Printf("count must be 1..%d", kMaxSpawn); return false; }
    if (!std::isfinite(exp) || !std::isfinite(frac)) { error = "experience and strength must be finite"; return false; }
    if (frac >= 0.0f && (frac <= 0.0f || frac > 1.0f)) { error = "strength must be above 0% and at most 100%"; return false; }
    bool missile = false;
    if (!BuildableDesign(design, error, &missile)) return false;
    uint32_t packed = 0;
    uint8_t reserve = 0;
    if (!(flags & kSpawnDefaultHex)) {
        HexRef ref{};
        if (!HexRefFor(x, y, ref)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
        packed = PackHex(ref.x, ref.y);
        reserve = (flags & kSpawnReserve) ? 1 : 0;
    }
    const uintptr_t region = RegionPtrFromIdx(idx);
    if (!region) { error = "the country record is missing"; return false; }
    // Out array must be zeroed; missile designs fill out[0] only (one stockpile unit). a10 stays 0: a
    // non-zero value makes the game submit native commands from inside the apply.
    std::vector<uintptr_t> out(count, 0);
    game::SimLock lock;
    uint64_t ret = 0;
    if (!SafeCall(A().spawnUnits, &ret, region, static_cast<int32_t>(design), static_cast<int32_t>(count), packed, reserve,
                  static_cast<uint8_t>((flags & kSpawnVeteran) ? 1 : 0), out.data(),
                  static_cast<uint8_t>((flags & kSpawnFullSupply) ? 1 : 0), int32_t{0}, uint8_t{0})) {
        error = "the game faulted while spawning";
        return false;
    }
    int made = 0;
    for (uintptr_t u : out) {
        if (!u) continue;
        ++made;
        bool refresh = false;
        if (exp >= 0.0f) {
            SafeWrite<float>(u + gd::g.off.unitExperience, std::clamp(exp, 0.0f, 5.0f));
            refresh = true;
        }
        if (frac > 0.0f) {
            const float maxStr = Rd<float>(u + gd::g.off.unitMaxStrength);
            if (maxStr > 0.0f && SetStrength(u, frac * maxStr)) refresh = false;
        }
        if (refresh) RefreshUnit(u);
    }
    if (made == 0) { error = "the game did not create any unit (check the design and the hex)"; return false; }
    if (missile && made < count) SC_DEBUG(kLog, "SpawnUnitsEx: missile design %u gave %d stockpile unit(s)", design, made);
    return true;
}

std::string DescribeSpawnUnitsEx(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    const uint16_t count = r.u16();
    int16_t x = 0, y = 0;
    r.pod(x);
    r.pod(y);
    const uint8_t flags = r.u8();
    r.f32();
    r.f32();
    if (!r.done()) return "Spawn units (malformed)";
    std::string where = (flags & kSpawnDefaultHex) ? std::string("at the default hex") : Printf("at (%d, %d)", x, y);
    if (!(flags & kSpawnDefaultHex) && (flags & kSpawnReserve)) where += " in reserve";
    return Printf("Spawned %u x %s%s for %s %s", count, (flags & kSpawnVeteran) ? "veteran " : "", DesignLabel(design).c_str(),
                  RegionLabel(cvp).c_str(), where.c_str());
}

// -------- kUnitsChangeOwner (host)
bool ApplyUnitsChangeOwner(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    UnitIds ids;
    if (!ReadIds(r, ids, error)) return false;
    if (Malformed(r, error)) return false;
    if (!game::Caps().units || !A().changeOwner) { error = "changing unit owners is unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error, "new owner");
    if (!idx) return false;
    if (!Permit(c, Rule::Host, kCatMilitary, idx, error)) return false;
    int missing = 0;
    game::SimLock lock;
    const std::vector<LiveUnit> units = Resolve(Unique(ids), missing);
    int changed = 0, skipped = 0;
    std::string firstSkip;
    for (const LiveUnit& lu : units) {
        const uintptr_t u = lu.ptr;
        if (lu.owner == idx) continue;
        if (Rd<uint32_t>(u + gd::g.off.unitFlags) & kUnitFacility) {
            ++skipped;
            if (firstSkip.empty()) firstSkip = "facilities follow the owner of their hex";
            continue;
        }
        if (Rd<uintptr_t>(u + A().offCarrier) != 0) {   // inside a transport: the carrier keeps it [M]
            ++skipped;
            if (firstSkip.empty()) firstSkip = "embarked units change owner with their transport";
            continue;
        }
        if (Rd<uintptr_t>(u + kOffCargo) != 0)
            SC_WARN(kLog, "UnitsChangeOwner: unit #%u carries cargo (untested case)", lu.id & 0x7FFFFFFFu);
        // ChangeOwner is a no-op for units under construction ((+0x1CC & 3) == 2): clear bit1 in both
        // words for the call and restore it afterwards (as the game's own call site 703F26 does).
        const uintptr_t bfAddr = u + A().offBuildFlags;
        const uint32_t bf = Rd<uint32_t>(bfAddr);
        const bool building = (bf & 3u) == 2u;
        const uint32_t saved214 = Rd<uint32_t>(u + kOffSaved214);
        if (building) {
            SafeWrite<uint32_t>(bfAddr, bf & ~2u);
            SafeWrite<uint32_t>(u + kOffSaved214, saved214 & ~2u);
        }
        const bool called = SafeCallVoid(A().changeOwner, u, static_cast<int32_t>(idx), uint8_t{0}, uint8_t{0}, uint64_t{0});
        if (building) {
            SafeWrite<uint32_t>(bfAddr, Rd<uint32_t>(bfAddr) | 2u);
            SafeWrite<uint32_t>(u + kOffSaved214, Rd<uint32_t>(u + kOffSaved214) | (saved214 & 2u));
        }
        if (called && Rd<uint16_t>(u + gd::g.off.unitOwner) == idx) ++changed;
        else ++skipped;
    }
    if (changed == 0) {
        error = !firstSkip.empty() ? firstSkip : missing == static_cast<int>(ids.size()) ? std::string("none of the units exist any more")
                                                                                         : std::string("the game did not transfer any unit");
        return false;
    }
    if (skipped || missing) SC_INFO(kLog, "UnitsChangeOwner: %d changed, %d skipped, %d missing", changed, skipped, missing);
    return true;
}

std::string DescribeUnitsChangeOwner(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t n = r.u16();
    if (!r.ok()) return "Change unit owner (malformed)";
    return Printf("Gave %s to %s", Units(n).c_str(), RegionLabel(cvp).c_str());
}

// -------- kUnitsSetField
bool ApplyUnitsSetField(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint8_t kind = r.u8();
    const float value = r.f32();
    UnitIds ids;
    if (!ReadIds(r, ids, error)) return false;
    if (Malformed(r, error)) return false;
    if (!game::Caps().units) { error = "unit edits are unavailable on this PC"; return false; }
    if (!FieldValueOk(kind, value, error)) return false;
    if ((kind == kUnitHealth || kind == kUnitEfficiency || kind == kUnitExperience || kind == kUnitMorale) && !A().setStrength) {
        error = "unit_set_strength did not resolve on this PC";
        return false;
    }
    int missing = 0;
    game::SimLock lock;
    const std::vector<LiveUnit> units = Resolve(Unique(ids), missing);
    if (units.empty()) { error = "none of the units exist any more"; return false; }
    if (!PermitUnits(c, units, error)) return false;
    const gd::Offsets& o = gd::g.off;
    const uintptr_t designBase = gd::Ptr(gd::g.designTable);
    int done = 0;
    for (const LiveUnit& lu : units) {
        const uintptr_t u = lu.ptr;
        bool ok = true;
        switch (kind) {
        case kUnitHealth: {
            const float maxStr = Rd<float>(u + o.unitMaxStrength);
            ok = SetStrength(u, std::clamp(value, 0.0f, std::max(0.0f, maxStr)));
            break;
        }
        case kUnitFuel:
        case kUnitSupply: {
            const uint16_t design = Rd<uint16_t>(u + o.unitDesign);
            const float str = Rd<float>(u + o.unitStrength);
            float cap = kFillValue;
            if (designBase && design >= 1 && design <= gd::kMaxDesignId)
                cap = str * Rd<float>(designBase + design * o.designStride + (kind == kUnitFuel ? o.designFuelCap : o.designSupplyCap));
            if (!std::isfinite(cap) || cap < 0.0f) cap = 0.0f;
            const uint64_t off = kind == kUnitFuel ? o.unitFuel : o.unitSupply;
            const float cur = Rd<float>(u + off);
            float v = std::min(value, cap);
            if (value >= cap && cur > cap) v = cur;   // upgrade multipliers raise the real cap: never lower a full tank
            ok = SafeWrite<float>(u + off, v);
            break;
        }
        case kUnitEfficiency: ok = SafeWrite<float>(u + o.unitEfficiency, value) && RefreshUnit(u); break;
        case kUnitExperience: ok = SafeWrite<float>(u + o.unitExperience, value) && RefreshUnit(u); break;
        case kUnitMorale: ok = SafeWrite<float>(u + o.unitMorale, value) && RefreshUnit(u); break;
        case kUnitPanic: ok = SafeWrite<float>(u + kOffPanic, value != 0.0f ? 1.0f : 0.0f); break;
        case kUnitArmour: ok = SafeWrite<uint8_t>(u + kOffArmour, static_cast<uint8_t>(value)); break;
        default: ok = false; break;
        }
        if (ok) ++done;
    }
    if (done == 0) { error = "the unit writes failed"; return false; }
    return true;
}

std::string DescribeUnitsSetField(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint8_t kind = r.u8();
    const float value = r.f32();
    const uint16_t n = r.u16();
    if (!r.ok()) return "Edit units (malformed)";
    return Printf("Set %s of %s to %s", FieldName(kind), Units(n).c_str(), FieldValueText(kind, value).c_str());
}

// -------- kUnitsDestroy
bool ApplyUnitsDestroy(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    UnitIds ids;
    if (!ReadIds(r, ids, error)) return false;
    if (Malformed(r, error)) return false;
    if (!game::Caps().units || !A().destroyUnit) { error = "destroying units is unavailable on this PC"; return false; }
    int missing = 0;
    game::SimLock lock;
    const UnitIds unique = Unique(ids);
    const std::vector<LiveUnit> units = Resolve(unique, missing);
    if (units.empty()) { error = "none of the units exist any more"; return false; }
    if (!PermitUnits(c, units, error)) return false;
    // Look every unit up again right before the kill: destroying a transport also destroys its cargo.
    int killed = 0;
    for (const LiveUnit& lu : units) {
        const uintptr_t u = LivePtr(lu.id);
        if (!u) continue;
        if (SafeCallVoid(A().destroyUnit, u, uint8_t{0})) ++killed;
    }
    if (killed == 0) { error = "the game did not destroy any unit"; return false; }
    return true;
}

std::string DescribeUnitsDestroy(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t n = r.u16();
    if (!r.ok()) return "Destroy units (malformed)";
    return "Destroyed " + Units(n);
}

// -------- kUnitsTeleport [M] (mirrors 'cheat beammeup': RemoveUnitFromHex(*(u+0x148), u), then
// MoveUnitToHex(u, packed, 0, 0); the cheat loads edx from the u32 target-hex global, so arg 2 is the
// packed x | y << 16 value, not a pointer)
bool ApplyUnitsTeleport(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    int16_t x = 0, y = 0;
    r.pod(x);
    r.pod(y);
    UnitIds ids;
    if (!ReadIds(r, ids, error)) return false;
    if (Malformed(r, error)) return false;
    if (!game::Caps().units || !A().removeFromHex || !A().moveToHex) { error = "moving units is unavailable on this PC"; return false; }
    HexRef ref{};
    if (!HexRefFor(x, y, ref)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
    const bool water = TerrainNavigable(ref.cell);
    const uint32_t packed = PackHex(ref.x, ref.y);
    int missing = 0;
    game::SimLock lock;
    const std::vector<LiveUnit> units = Resolve(Unique(ids), missing);
    if (units.empty()) { error = "none of the units exist any more"; return false; }
    if (!PermitUnits(c, units, error)) return false;
    int moved = 0;
    std::string firstSkip;
    auto skip = [&](const char* why) { if (firstSkip.empty()) firstSkip = why; };
    for (const LiveUnit& lu : units) {
        const uintptr_t u = lu.ptr;
        const uint32_t flags = Rd<uint32_t>(u + gd::g.off.unitFlags);
        if (flags & kUnitFacility) { skip("facilities cannot move"); continue; }
        if (Rd<uintptr_t>(u + A().offCarrier) != 0) { skip("embarked units move with their transport"); continue; }
        if (Rd<uint32_t>(u + A().offBuildFlags) & 1u) { skip("units in reserve are not on the map"); continue; }
        const uint8_t branch = Rd<uint8_t>(u + A().offBranch, 0xFF);
        if (branch == 2 && !water) { skip("naval units need a water hex"); continue; }
        if ((branch == 0 || branch == 3) && water) { skip("land units need a land hex"); continue; }
        const uintptr_t loc = Rd<uintptr_t>(u + kOffLocator);
        if (!loc) { skip("the unit is not placed on the map"); continue; }
        if (!SafeCallVoid(A().removeFromHex, loc, u)) { skip("the game faulted while lifting the unit"); continue; }
        if (SafeCallVoid(A().moveToHex, u, packed, uint32_t{0}, uint32_t{0})) ++moved;
        else SC_ERROR(kLog, "UnitsTeleport: MoveUnitToHex faulted for unit #%u", lu.id & 0x7FFFFFFFu);
    }
    if (moved == 0) { error = firstSkip.empty() ? std::string("no unit could be moved") : firstSkip; return false; }
    return true;
}

std::string DescribeUnitsTeleport(const sync::Command& c) {
    wire::Reader r(c.payload);
    int16_t x = 0, y = 0;
    r.pod(x);
    r.pod(y);
    const uint16_t n = r.u16();
    if (!r.ok()) return "Move units (malformed)";
    return Printf("Moved %s to (%d, %d)", Units(n).c_str(), x, y);
}

// -------- kDecimate (host)
bool ApplyDecimate(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t mode = r.u8();
    const uint8_t pct = r.u8();
    if (Malformed(r, error)) return false;
    if (!game::Caps().units || !A().destroyUnit) { error = "destroying units is unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Host, kCatMilitary, idx, error)) return false;
    if (mode != kDecimateEnemies && mode != kDecimateOwn) { error = Printf("invalid mode %u", mode); return false; }
    if (pct < 1 || pct > 100) { error = "kill percentage must be 1..100"; return false; }
    const uintptr_t region = RegionPtrFromIdx(idx);
    if (!region) { error = "the country record is missing"; return false; }
    std::array<uint64_t, 16> war{};
    if (mode == kDecimateEnemies) {
        const uintptr_t bits = Rd<uintptr_t>(region + gd::g.off.warBitset);   // lazily allocated u64[16], NULL = no wars
        if (bits)
            for (size_t i = 0; i < war.size(); ++i) war[i] = Rd<uint64_t>(bits + i * 8);
    }
    game::SimLock lock;
    // Collect first (the walk snapshots under unit_list_lock), destroy afterwards.
    std::vector<uint32_t> victims;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (u.facility) return true;
        const int owner = u.owner;
        bool hit = false;
        if (mode == kDecimateOwn) hit = owner == idx;
        else hit = owner > 0 && owner < 1024 && ((war[static_cast<size_t>(owner) >> 6] >> (owner & 63)) & 1u);
        if (hit && Mix64(c.seq, u.id) % 100u < pct) victims.push_back(u.id);
        return true;
    });
    int killed = 0;
    for (uint32_t id : victims) {
        const uintptr_t u = LivePtr(id);   // a destroyed transport takes its cargo with it
        if (u && SafeCallVoid(A().destroyUnit, u, uint8_t{0})) ++killed;
    }
    SC_INFO(kLog, "Decimate %s mode %u %u%%: %d of %zu picked units destroyed", RegionLabel(cvp).c_str(), mode, pct, killed, victims.size());
    return true;   // zero victims is a valid, deterministic result
}

std::string DescribeDecimate(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t mode = r.u8();
    const uint8_t pct = r.u8();
    if (!r.done()) return "Decimate (malformed)";
    if (mode == kDecimateOwn) return Printf("Destroyed about %u%% of the units of %s", pct, RegionLabel(cvp).c_str());
    return Printf("Destroyed about %u%% of the units at war with %s", pct, RegionLabel(cvp).c_str());
}

// -------- kSpawnBestUnits ('darran' with the best design reset per class)
bool ApplySpawnBestUnits(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t perClass = r.u8();
    if (Malformed(r, error)) return false;
    if (!game::Caps().units || !A().spawnUnits || !A().darranTable || !A().capitalHex) {
        error = "best-in-class reinforcements are unavailable on this PC";
        return false;
    }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatMilitary, idx, error)) return false;
    if (perClass < 1 || perClass > kMaxPerClass) { error = Printf("units per class must be 1..%d", kMaxPerClass); return false; }
    const uintptr_t region = RegionPtrFromIdx(idx);
    const uintptr_t base = gd::Ptr(gd::g.designTable);
    if (!region || !base) { error = "the country or the design table is missing"; return false; }
    const uint64_t stride = gd::g.off.designStride;
    const int maxStat = static_cast<int>((stride - kDesignStatBase) / 4) - 1;
    int stat[kBestClasses];
    for (int k = 0; k < kBestClasses; ++k) stat[k] = Rd<int32_t>(A().darranTable + static_cast<uint64_t>(k) * 4, -1);
    int best[kBestClasses] = {};
    float bestVal[kBestClasses] = {};
    const int maxId = game::DesignMaxId();
    for (int d = 1; d <= maxId; ++d) {
        const uintptr_t D = base + static_cast<uint64_t>(d) * stride;
        if (Rd<uintptr_t>(D + gd::g.off.designName) == 0) continue;
        const uint8_t cls = Rd<uint8_t>(D + gd::g.off.designClass, 0xFF);
        if (cls >= kBestClasses || stat[cls] < 0 || stat[cls] > maxStat) continue;
        if (Rd<uint32_t>(D + A().offFlagsF0) & kDesignNoBuild) continue;
        if (Rd<uint32_t>(D + A().offFlagsEC) & kDesignFacility) continue;
        const float v = Rd<float>(D + kDesignStatBase + static_cast<uint64_t>(stat[cls]) * 4, NAN);
        if (!std::isfinite(v)) continue;
        if (best[cls] == 0 || v > bestVal[cls]) {
            best[cls] = d;
            bestVal[cls] = v;
        }
    }
    game::SimLock lock;
    int classes = 0;
    for (int k = 0; k < kBestClasses; ++k) {
        if (!best[k]) continue;
        const uintptr_t D = base + static_cast<uint64_t>(best[k]) * stride;
        // The out slot is a qword so a 4- or 8-byte write both stay inside it; the packed hex is the low dword.
        uint64_t out = ~0ull;
        const uint8_t branch = Rd<uint8_t>(D + gd::g.off.designBranch);
        if (!SafeCallVoid(A().capitalHex, region, &out, branch)) continue;
        const uint32_t packed = static_cast<uint32_t>(out);
        if (packed == 0xFFFFFFFFu) continue;
        uint64_t ret = 0;
        if (SafeCall(A().spawnUnits, &ret, region, static_cast<int32_t>(best[k]), static_cast<int32_t>(perClass), packed, uint8_t{0},
                     uint8_t{1}, static_cast<uintptr_t*>(nullptr), uint8_t{1}, int32_t{0}, uint8_t{0}))
            ++classes;
    }
    if (classes == 0) { error = "no class had a buildable design with a spawn hex"; return false; }
    return true;
}

std::string DescribeSpawnBestUnits(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint8_t perClass = r.u8();
    if (!r.done()) return "Best-in-class reinforcements (malformed)";
    return Printf("Spawned %u of the best design per class for %s", perClass, RegionLabel(cvp).c_str());
}

// ================================================================ modifier hooks (sim thread)
// ApplyLosses: Invincible owners take no combat losses (Kill / scuttle / cargo loss paths are not covered).
bool OnApplyLosses(uintptr_t target, float, uintptr_t, float* result) {
    if (!target) return false;
    const uint16_t owner = *reinterpret_cast<const uint16_t*>(target + gd::g.off.unitOwner);
    if (!mods::RegionHasByIndex(owner, mods::kModInvincible)) return false;
    *result = 0.0f;
    return true;
}

// Cheat bit 10 (warp9) around a game call; restored on unwind too, so a fault inside the game function
// never leaves the global bit set. Nest-safe: only the outermost setter clears it.
void CallWithWarp(game::ext::UnitAiOriginal fn, uintptr_t unit, uint64_t elapsed) {
    long* flags = reinterpret_cast<long*>(A().cheatFlags);
    const bool prev = _interlockedbittestandset(flags, 10) != 0;
    __try {
        fn(unit, elapsed);
    } __finally {
        if (!prev) _interlockedbittestandreset(flags, 10);
    }
}

uint64_t CallMoveWithWarp(game::ext::ComputeMovementOriginal fn, const uint64_t* a) {
    long* flags = reinterpret_cast<long*>(A().cheatFlags);
    const bool prev = _interlockedbittestandset(flags, 10) != 0;
    uint64_t r = 0;
    __try {
        r = fn(a[0], a[1], a[2], a[3], a[4], a[5]);
    } __finally {
        if (!prev) _interlockedbittestandreset(flags, 10);
    }
    return r;
}

void UnitAiWrapper(int, uintptr_t unit, uint64_t elapsed, game::ext::UnitAiOriginal original) {
    const gd::Offsets& o = gd::g.off;
    const uint32_t mf = unit ? mods::RegionFlagsByIndex(*reinterpret_cast<const uint16_t*>(unit + o.unitOwner)) : 0u;
    const bool noResupply = (mf & mods::kModNoResupply) != 0;
    const bool fast = (mf & mods::kModFastMove) != 0 && A().cheatFlags != 0;
    if (!noResupply && !fast) {
        original(unit, elapsed);
        return;
    }
    const uint32_t id = *reinterpret_cast<const uint32_t*>(unit + o.unitId);
    const float fuel = *reinterpret_cast<const float*>(unit + o.unitFuel);
    const float supply = *reinterpret_cast<const float*>(unit + o.unitSupply);
    if (fast) CallWithWarp(original, unit, elapsed);
    else original(unit, elapsed);
    if (!noResupply) return;
    // The object may have died (or been reused for another unit) inside the AI call.
    if (*reinterpret_cast<const uint32_t*>(unit + o.unitId) != id) return;
    if (*reinterpret_cast<const uint32_t*>(unit + o.unitFlags) & kUnitDead) return;
    float* f = reinterpret_cast<float*>(unit + o.unitFuel);
    float* s = reinterpret_cast<float*>(unit + o.unitSupply);
    if (*f < fuel) *f = fuel;
    if (*s < supply) *s = supply;
}

uint64_t ComputeMovementWrapper(uintptr_t unit, const uint64_t args[6], game::ext::ComputeMovementOriginal original) {
    const bool fast = unit && A().cheatFlags &&
                      mods::RegionHasByIndex(*reinterpret_cast<const uint16_t*>(unit + gd::g.off.unitOwner), mods::kModFastMove);
    if (!fast) return original(args[0], args[1], args[2], args[3], args[4], args[5]);
    return CallMoveWithWarp(original, args);
}

// OneDayBuild: new units under construction finish within 1.5 days (copy of the native onedaybuild cheat).
void OnCreateUnit(uintptr_t unit, uintptr_t, uint32_t) {
    if (!unit || InLoadGame()) return;
    if (!mods::RegionHasByIndex(*reinterpret_cast<const uint16_t*>(unit + gd::g.off.unitOwner), mods::kModOneDayBuild)) return;
    if (!(*reinterpret_cast<const uint32_t*>(unit + A().offBuildFlags) & 2u)) return;
    float* days = reinterpret_cast<float*>(unit + A().offDaysLeft);
    if (*days > 1.5f) *days = 1.5f;
}

// ================================================================ enforcers (sim thread, every PC)
bool AnyRegionHas(uint32_t bits) {
    for (const auto& [cvp, m] : mods::State().regions)
        if (m.flags & bits) return true;
    return false;
}

// Slice: every 15th slice, refill the base fuel / supply caps of NoResupply owners' units.
void NoResupplySlice(uint32_t slice) {
    if (slice % 15u != 0) return;
    if (!game::Caps().units || !AnyRegionHas(mods::kModNoResupply)) return;
    const gd::Offsets& o = gd::g.off;
    const uintptr_t base = gd::Ptr(gd::g.designTable);
    if (!base) return;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (u.facility || !mods::RegionHasByIndex(u.owner, mods::kModNoResupply)) return true;
        if (u.design < 1 || u.design > gd::kMaxDesignId) return true;
        const uintptr_t d = base + static_cast<uint64_t>(u.design) * o.designStride;
        const float fuelCap = u.strength * Rd<float>(d + o.designFuelCap);
        const float supCap = u.strength * Rd<float>(d + o.designSupplyCap);
        if (std::isfinite(fuelCap) && fuelCap > u.fuel) SafeWrite<float>(u.ptr + o.unitFuel, fuelCap);
        if (std::isfinite(supCap) && supCap > u.supply) SafeWrite<float>(u.ptr + o.unitSupply, supCap);
        return true;
    });
}

// Day: MaxStats, AutoReinforce, InstantConstruction.
void UnitDay(int32_t) {
    constexpr uint32_t kBits = mods::kModMaxStats | mods::kModAutoReinforce | mods::kModInstantConstruction;
    if (!game::Caps().units || !A().setStrength || !AnyRegionHas(kBits)) return;
    const gd::Offsets& o = gd::g.off;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        const uint32_t mf = mods::RegionFlagsByIndex(u.owner);
        if (!(mf & kBits)) return true;
        const uintptr_t p = u.ptr;
        if ((mf & mods::kModMaxStats) && !u.facility) {
            const bool change = u.efficiency != 1.2f || u.experience != 5.0f || u.morale != 1.0f || Rd<float>(p + kOffVeteranB4) != 1.0f;
            if (change) {
                SafeWrite<float>(p + o.unitEfficiency, 1.2f);
                SafeWrite<float>(p + o.unitExperience, 5.0f);
                SafeWrite<float>(p + o.unitMorale, 1.0f);
                SafeWrite<float>(p + kOffVeteranB4, 1.0f);
                RefreshUnit(p);
            }
        }
        if (u.maxStrength > 0.0f && u.strength < u.maxStrength) {
            // Not units under construction: their build progress is their strength, so a refill would
            // complete them (that is InstantConstruction's job, not AutoReinforce's).
            if ((mf & mods::kModAutoReinforce) && !u.reserve && !u.building && !u.inTransport) SetStrength(p, u.maxStrength);
            else if ((mf & mods::kModInstantConstruction) && u.reserve) SetStrength(p, u.maxStrength);
        }
        return true;
    });
}

// ================================================================ submit helpers (UI thread)
// One unit-list walk: id -> owner of every live unit in ids.
std::unordered_map<uint32_t, int> OwnersOf(const UnitIds& ids) {
    std::unordered_map<uint32_t, int> want;
    want.reserve(ids.size() * 2);
    for (uint32_t id : ids) want.emplace(id, 0);
    game::ForEachUnit([&](const game::UnitInfo& u) {
        auto it = want.find(u.id);
        if (it != want.end()) it->second = u.owner;
        return true;
    });
    return want;
}

// Submit-side checks for unit lists: ids present, Allowed for every distinct owner (Rule::Own).
bool CheckUnitOwners(const UnitIds& ids, std::string* why) {
    if (ids.empty()) { SetWhy(why, "no units selected"); return false; }
    std::vector<int> owners;
    for (const auto& [id, owner] : OwnersOf(ids)) {
        if (owner > 0 && std::find(owners.begin(), owners.end(), owner) == owners.end()) owners.push_back(owner);
    }
    if (owners.empty()) { SetWhy(why, "none of the units exist any more"); return false; }
    for (int owner : owners)
        if (!CheckAllowed(kCatMilitary, Rule::Own, owner, why)) return false;
    return true;
}

// Sends ids in chunks of kMaxUnitsPerEdit: build(w, chunk) writes the payload of one command.
template <class Build>
bool SendChunked(uint16_t type, const UnitIds& ids, std::string* why, Build build) {
    const UnitIds unique = Unique(ids);
    if (unique.empty() || unique.front() == 0) { SetWhy(why, unique.empty() ? "no units selected" : "invalid unit id 0"); return false; }
    for (size_t i = 0; i < unique.size(); i += kMaxUnitsPerEdit) {
        const UnitIds chunk(unique.begin() + static_cast<std::ptrdiff_t>(i),
                            unique.begin() + static_cast<std::ptrdiff_t>(std::min(unique.size(), i + kMaxUnitsPerEdit)));
        wire::Writer w;
        build(w);
        WriteIds(w, chunk);
        if (!Send(type, w, why)) return false;
    }
    return true;
}

} // namespace

// ================================================================ registration (edits::Register)
namespace detail {

// Exposed for a combined CanRegionBuildDesign handler (WP6 design locks share the single hook slot):
// BuildAnyDesign rewrites the arguments exactly like the native allunit bit (7A157D..7A15B9).
void UnitsCanBuildDesign(uintptr_t, int regionIndex, game::ext::CanBuildDesignArgs* args) {
    if (!args || regionIndex <= 0 || regionIndex >= gd::kMaxRegions) return;
    if (!mods::RegionHasByIndex(regionIndex, mods::kModBuildAnyDesign)) return;
    args->a[2] = 0x100;
    args->a[3] = 0xFFFFFFFFull;   // r9d = -1
    args->a[5] = 0xFFFFFFFFull;   // arg6 (i32) = -1
}

void RegisterUnitCommands() {
    const sync::CommandType types[] = {
        {kSpawnUnitsEx,     "Spawn units",            &ApplySpawnUnitsEx,     &DescribeSpawnUnitsEx},
        {kUnitsChangeOwner, "Change unit owner",      &ApplyUnitsChangeOwner, &DescribeUnitsChangeOwner},
        {kUnitsSetField,    "Edit units",             &ApplyUnitsSetField,    &DescribeUnitsSetField},
        {kUnitsDestroy,     "Destroy units",          &ApplyUnitsDestroy,     &DescribeUnitsDestroy},
        {kUnitsTeleport,    "Move units",             &ApplyUnitsTeleport,    &DescribeUnitsTeleport},
        {kDecimate,         "Decimate",               &ApplyDecimate,         &DescribeDecimate},
        {kSpawnBestUnits,   "Best-in-class units",    &ApplySpawnBestUnits,   &DescribeSpawnBestUnits},
    };
    for (const auto& t : types) sync::RegisterCommand(t);

    (void)A();   // resolve once, at init
    game::ext::SetApplyLossesHandler(&OnApplyLosses);
    game::ext::SetUnitAiWrapper(&UnitAiWrapper);
    game::ext::SetComputeMovementWrapper(&ComputeMovementWrapper);
    game::ext::SetCreateUnitPostHandler(&OnCreateUnit);
    game::ext::SetCanBuildDesignHandler(&UnitsCanBuildDesign);
    mods::AddSliceEnforcer(&NoResupplySlice);
    mods::AddDayEnforcer(&UnitDay);
    SC_INFO(kLog, "Military commands registered (spawn=%d owner=%d strength=%d destroy=%d move=%d best=%d warp=%d)",
            A().spawnUnits != 0, A().changeOwner != 0, A().setStrength != 0, A().destroyUnit != 0,
            A().removeFromHex && A().moveToHex, A().darranTable && A().capitalHex, A().cheatFlags != 0);
}

} // namespace detail

// ================================================================ public submitters (UI thread)
bool SpawnUnitsEx(int region, int design, int count, int x, int y, uint8_t flags, float experience, float strengthFrac,
                  std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units && A().spawnUnits != 0, "Unit spawning", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why, "owner")) return false;
    if (flags & ~kSpawnFlagMask) { SetWhy(why, "unknown spawn options"); return false; }
    if (design < 1 || design > 0xFFFF) { SetWhy(why, "choose a design"); return false; }
    game::DesignInfo d;
    if (!game::ReadDesign(design, d)) { SetWhy(why, Printf("unit design %d does not exist", design)); return false; }
    if (d.facility) { SetWhy(why, d.name + " is a facility: place it from Map, Place facility"); return false; }
    if (d.noBuild) { SetWhy(why, d.name + " cannot be built"); return false; }
    if (count < 1 || count > kMaxSpawn) { SetWhy(why, Printf("count must be 1..%d", kMaxSpawn)); return false; }
    if (!(flags & kSpawnDefaultHex) && !HexInMap(x, y)) { SetWhy(why, Printf("hex (%d, %d) is outside the map", x, y)); return false; }
    if (!std::isfinite(experience) || !std::isfinite(strengthFrac)) { SetWhy(why, "invalid experience or strength"); return false; }
    if (strengthFrac >= 0.0f && (strengthFrac <= 0.0f || strengthFrac > 1.0f)) { SetWhy(why, "strength must be above 0% and at most 100%"); return false; }
    if (!CheckAllowed(kCatMilitary, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u16(static_cast<uint16_t>(design)).u16(static_cast<uint16_t>(count));
    w.pod(static_cast<int16_t>((flags & kSpawnDefaultHex) ? 0 : x)).pod(static_cast<int16_t>((flags & kSpawnDefaultHex) ? 0 : y));
    w.u8(flags).f32(experience >= 0.0f ? std::min(experience, 5.0f) : -1.0f).f32(strengthFrac);
    return Send(kSpawnUnitsEx, w, why);
}

bool UnitsChangeOwner(int newOwner, const UnitIds& ids, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units && A().changeOwner != 0, "Changing unit owners", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(newOwner, cvp, why, "new owner")) return false;
    if (!CheckAllowed(kCatMilitary, Rule::Host, newOwner, why)) return false;
    return SendChunked(kUnitsChangeOwner, ids, why, [&](wire::Writer& w) { w.u16(cvp); });
}

bool UnitsSetField(int kind, float value, const UnitIds& ids, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units, "Unit editing", why)) return false;
    std::string err;
    if (!FieldValueOk(kind, value, err)) { SetWhy(why, err); return false; }
    if ((kind == kUnitHealth || kind == kUnitEfficiency || kind == kUnitExperience || kind == kUnitMorale) &&
        !Need(A().setStrength != 0, "Unit strength editing", why))
        return false;
    if (!CheckUnitOwners(ids, why)) return false;
    return SendChunked(kUnitsSetField, ids, why, [&](wire::Writer& w) { w.u8(static_cast<uint8_t>(kind)).f32(value); });
}

bool UnitsDestroy(const UnitIds& ids, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units && A().destroyUnit != 0, "Destroying units", why)) return false;
    if (!CheckUnitOwners(ids, why)) return false;
    return SendChunked(kUnitsDestroy, ids, why, [](wire::Writer&) {});
}

bool UnitsTeleport(int x, int y, const UnitIds& ids, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units && A().removeFromHex && A().moveToHex, "Moving units", why)) return false;
    if (!HexInMap(x, y)) { SetWhy(why, Printf("hex (%d, %d) is outside the map", x, y)); return false; }
    if (!CheckUnitOwners(ids, why)) return false;
    return SendChunked(kUnitsTeleport, ids, why, [&](wire::Writer& w) { w.pod(static_cast<int16_t>(x)).pod(static_cast<int16_t>(y)); });
}

bool Decimate(int region, int mode, int killPercent, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units && A().destroyUnit != 0, "Decimate", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (mode != kDecimateEnemies && mode != kDecimateOwn) { SetWhy(why, "invalid mode"); return false; }
    if (killPercent < 1 || killPercent > 100) { SetWhy(why, "kill percentage must be 1..100"); return false; }
    if (!CheckAllowed(kCatMilitary, Rule::Host, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(mode)).u8(static_cast<uint8_t>(killPercent));
    return Send(kDecimate, w, why);
}

bool SpawnBestUnits(int region, int perClass, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units && A().spawnUnits && A().darranTable && A().capitalHex, "Best-in-class reinforcements", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (perClass < 1 || perClass > kMaxPerClass) { SetWhy(why, Printf("units per class must be 1..%d", kMaxPerClass)); return false; }
    if (!CheckAllowed(kCatMilitary, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u8(static_cast<uint8_t>(perClass));
    return Send(kSpawnBestUnits, w, why);
}

// The game's own unit selection (UI thread, read only): list head at selected_units, next at node+8,
// node vtbl[1] returns the Unit*. Only vtable entries inside the game's .text are called.
UnitIds GameSelectedUnits() {
    UnitIds out;
    const uintptr_t head = A().selectedUnits;
    if (!head || !game::InGame()) return out;
    const auto& m = mem::Game();
    uintptr_t node = 0;
    if (!SafeRead(head, node)) return out;
    for (int guard = 0; node && guard < 4096; ++guard) {
        uintptr_t vtbl = 0, fn = 0;
        if (!SafeRead(node, vtbl) || !SafeRead(vtbl + 8, fn)) break;
        if (m.textBegin && (fn < m.textBegin || fn >= m.textEnd)) break;
        uint64_t unit = 0;
        if (!SafeCall(fn, &unit, node)) break;
        uint32_t id = 0;
        if (unit && SafeRead(static_cast<uintptr_t>(unit) + gd::g.off.unitId, id) && id != 0) out.push_back(id);
        uintptr_t next = 0;
        if (!SafeRead(node + 8, next)) break;
        node = next;
    }
    return Unique(out);
}

} // namespace sc::edits
