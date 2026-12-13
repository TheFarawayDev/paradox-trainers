// game::act - state changes through the game's own functions, mirroring the console-cheat call
// sequences (known-good) found in func_5232A0 (see docs/RE_NOTES.md "country" / "units").
// Contract: called on the sim thread (from a lockstep command) or under SimLock (single player, paused).
// Every function also takes SimLock itself (recursive CRITICAL_SECTION) so a misuse cannot race the sim.
// Game calls are wrapped in SEH: a fault is logged and reported as failure instead of killing the game.
#include "game/game_detail.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sc::game::act {
using namespace sc::game::detail;

namespace {

// ---------------------------------------------------------------- game function types (x64 MS ABI)
// SetHexOwner func_736FB0(rcx=HexRef*, edx=newOwnerIndex, r8d=0, r9d=0, [rsp+20] u8 0, [rsp+28] u8 0)
using SetHexOwnerFn = uint64_t (*)(void* ref, int owner, int a3, int a4, uint8_t a5, uint8_t a6);
// Colonize func_7680C0(rcx=Region* colonizer, edx=target index (Region+4 word), r8b=1)
using ColonizeFn = uint64_t (*)(uintptr_t colonizer, uint32_t targetIndex, uint8_t one);
// Liberate func_766B40(rcx=Region* target, edx=u16 target->master, r8b=1, r9d=-1, [rsp+20]=-1)
using LiberateFn = uint64_t (*)(uintptr_t target, uint32_t master, uint8_t one, int m1, int m2);
// SpawnUnits func_793CA0(rcx=Region*, edx=design, r8d=count, r9d=packed hex (x | y<<16),
//   a5 u8 0, a6 u8 veteran, a7 Unit** out (NULL), a8 u8 0, a9 int 0, a10 u8 0)
using SpawnUnitsFn = uint64_t (*)(uintptr_t region, int design, int count, uint32_t packedXY, uint8_t a5,
                                  uint8_t veteran, void** outFirst, uint8_t a8, int a9, uint8_t a10);
// ResearchNode_SetFlag func_721440(rcx=node, dl=flag word index, r8d=mask, r9b=set)
using NodeSetFn = uint64_t (*)(uintptr_t node, uint8_t idx, uint32_t mask, uint8_t set);
// World::Recalc func_BFB220(rcx=&world, edx=-1)
using RecalcFn = uint64_t (*)(uintptr_t world, int arg);
using NewFn = void* (*)(size_t n);   // operator new = calloc(n, 1)

constexpr uint32_t kNodeDoneMask = 0x08000000;   // node+0x24 (flag word 1) = research completed

// HexRef as built on the stack by 'cheat annex' (rbp-0x21): {map, cell*, &extra[i], &units[i], i16 x, i16 y, int idx}
struct HexRef {
    uintptr_t map;
    uintptr_t cell;
    uintptr_t extra;
    uintptr_t units;
    int16_t   x;
    int16_t   y;
    int32_t   idx;
};
static_assert(sizeof(HexRef) == 0x28);

struct MapView { uintptr_t map, cells, extra, units; int width, height, count; bool wrap; };

bool LoadMap(MapView& v) {
    v = MapView{};
    v.map = Ptr(g.activeMap);   // 'cheat annex' uses the active map g_1849020
    if (!v.map) return false;
    v.cells = Ptr(v.map + g.off.mapCells);
    v.extra = Ptr(v.map + g.off.mapExtra);
    v.units = Ptr(v.map + g.off.mapUnits);
    v.width = Rd<int32_t>(v.map + g.off.mapWidth, 0);
    v.height = Rd<int32_t>(v.map + g.off.mapHeight, 0);
    v.count = Rd<int32_t>(v.map + g.off.mapCount, 0);
    v.wrap = (Rd<uint32_t>(v.map + g.off.mapFlags, 0) & 2u) != 0;
    // SetHexOwner dereferences all three per-hex arrays; a NULL one would fault inside the game function
    // (possibly with one of its locks held), so refuse up front.
    if (!v.cells || !v.extra || !v.units || v.width <= 0 || v.height <= 0 || v.width > 100000 || v.height > 100000 || v.count <= 0) return false;
    return static_cast<int64_t>(v.count) <= static_cast<int64_t>(v.width) * v.height + v.width;
}

HexRef MakeRef(const MapView& v, int idx) {
    HexRef r{};
    r.map = v.map;
    r.cell = v.cells + static_cast<uint64_t>(idx) * g.off.cellStride;
    r.extra = v.extra + static_cast<uint64_t>(idx) * 8;
    r.units = v.units + static_cast<uint64_t>(idx) * 8;
    r.x = static_cast<int16_t>(idx % v.width);
    r.y = static_cast<int16_t>(idx / v.width);
    r.idx = idx;
    return r;
}

// ---------------------------------------------------------------- SEH-guarded game calls
bool CallSetHexOwner(uintptr_t fn, HexRef* ref, int owner) {
    __try {
        reinterpret_cast<SetHexOwnerFn>(fn)(ref, owner, 0, 0, 0, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Annex loop, exactly like 'cheat annex': for every hex i < map.count whose owner region (NULL ->
// table[0]) has the target's CVP id, SetHexOwner(ref, conqueror, 0,0,0,0). Returns hexes changed or -1.
struct AnnexArgs { uintptr_t fn, activeMap, regionTable; uint64_t cellStride, cellOwner, regionCvp; uint64_t offCells, offExtra, offUnits, offWidth, offCount; int conqueror; uint16_t targetCvp; };
int AnnexGuarded(const AnnexArgs* a) {
    int changed = 0;
    __try {
        uintptr_t map = *reinterpret_cast<const uintptr_t*>(a->activeMap);
        for (int i = 0; map && i < *reinterpret_cast<const int32_t*>(map + a->offCount); ++i) {
            const int width = *reinterpret_cast<const int32_t*>(map + a->offWidth);
            if (width <= 0) return -1;
            const uintptr_t cells = *reinterpret_cast<const uintptr_t*>(map + a->offCells);
            const uintptr_t extra = *reinterpret_cast<const uintptr_t*>(map + a->offExtra);
            const uintptr_t units = *reinterpret_cast<const uintptr_t*>(map + a->offUnits);
            if (!cells || !extra || !units) return -1;   // never hand the game a half-NULL HexRef
            const uintptr_t cell = cells + static_cast<uint64_t>(i) * a->cellStride;
            const uint16_t owner = *reinterpret_cast<const uint16_t*>(cell + a->cellOwner);
            uintptr_t reg = *reinterpret_cast<const uintptr_t*>(a->regionTable + static_cast<uint64_t>(owner) * 8);
            if (!reg) reg = *reinterpret_cast<const uintptr_t*>(a->regionTable);
            if (!reg || *reinterpret_cast<const uint16_t*>(reg + a->regionCvp) != a->targetCvp) continue;
            HexRef ref{};
            ref.map = map;
            ref.cell = cell;
            ref.extra = extra + static_cast<uint64_t>(i) * 8;
            ref.units = units + static_cast<uint64_t>(i) * 8;
            ref.x = static_cast<int16_t>(i % width);
            ref.y = static_cast<int16_t>(i / width);
            ref.idx = i;
            reinterpret_cast<SetHexOwnerFn>(a->fn)(&ref, a->conqueror, 0, 0, 0, 0);
            ++changed;
            map = *reinterpret_cast<const uintptr_t*>(a->activeMap);   // the cheat reloads it after each call
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return changed;
}

bool CallColonize(uintptr_t fn, uintptr_t colonizer, uint32_t target) {
    __try {
        reinterpret_cast<ColonizeFn>(fn)(colonizer, target, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallLiberate(uintptr_t fn, uintptr_t target, uint32_t master) {
    __try {
        reinterpret_cast<LiberateFn>(fn)(target, master, 1, -1, -1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallSpawn(uintptr_t fn, uintptr_t region, int design, int count, uint32_t packed, bool veteran) {
    __try {
        reinterpret_cast<SpawnUnitsFn>(fn)(region, design, count, packed, 0, veteran ? 1 : 0, nullptr, 0, 0, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallRecalc(uintptr_t fn, uintptr_t world) {
    __try {
        reinterpret_cast<RecalcFn>(fn)(world, -1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Tech completion for one region, like 'cheat technology' (523E64..523FFD) but for one region index:
// if the tech is in the region's research list (kind 1, id == tech) -> SetNodeFlag(node,1,0x08000000,1);
// then set the region's bit in Tech+0x50 (allocated with new(0x80) when NULL, as the game does).
// The e=mc2 global 'Tech+0x30 = 1.0' write is deliberately NOT done (it affects every country).
struct TechArgs { uintptr_t techRec, bitsetOff, listHead, nodeSet, gameNew; int bitIndex; };
bool CompleteTechGuarded(const TechArgs* a, int techId) {
    __try {
        uintptr_t node = a->listHead;
        for (int guard = 0; node && guard < 65536; ++guard) {
            if (*reinterpret_cast<const uint8_t*>(node + 0x1C) == 1 && *reinterpret_cast<const int32_t*>(node + 0x18) == techId) {
                if (a->nodeSet) reinterpret_cast<NodeSetFn>(a->nodeSet)(node, 1, kNodeDoneMask, 1);
                break;
            }
            node = *reinterpret_cast<const uintptr_t*>(node + 0x10);
        }
        auto* slot = reinterpret_cast<uintptr_t*>(a->techRec + a->bitsetOff);
        uintptr_t bits = *slot;
        if (!bits) {
            bits = reinterpret_cast<uintptr_t>(reinterpret_cast<NewFn>(a->gameNew)(0x80));
            if (!bits) return false;
            *slot = bits;
        }
        auto* word = reinterpret_cast<uint64_t*>(bits + static_cast<uint64_t>(a->bitIndex >> 6) * 8);
        *word |= 1ull << (a->bitIndex & 63);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Unit list walks (caller holds the unit list lock).
struct UnitWalk { uintptr_t first; uint64_t next, id, design, owner, flags, fuel, supply, str, maxStr, eff, exp, mor; uintptr_t designBase; uint64_t designStride, fuelCap, supplyCap; };

uintptr_t FindUnitGuarded(const UnitWalk* w, uint32_t id) {
    __try {
        uintptr_t u = w->first;
        for (int guard = 0; u && guard < 0x100000; ++guard) {
            if (*reinterpret_cast<const uint32_t*>(u + w->id) == id) {
                const uint32_t flags = *reinterpret_cast<const uint32_t*>(u + w->flags);
                return (flags & 0x8000u) ? 0 : u;   // dead, like FindUnitById
            }
            u = *reinterpret_cast<const uintptr_t*>(u + w->next);
            if (u == w->first) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

bool WriteFloatGuarded(uintptr_t addr, float v) {
    __try {
        *reinterpret_cast<float*>(addr) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int RefillGuarded(const UnitWalk* w, uint16_t owner) {
    int n = 0;
    __try {
        uintptr_t u = w->first;
        for (int guard = 0; u && guard < 0x100000; ++guard) {
            const uint32_t flags = *reinterpret_cast<const uint32_t*>(u + w->flags);
            const uint16_t design = *reinterpret_cast<const uint16_t*>(u + w->design);
            if (*reinterpret_cast<const uint16_t*>(u + w->owner) == owner && !(flags & 0x8000u) && !(flags & 0x40000000u) && design) {
                auto f = [u](uint64_t off) -> float& { return *reinterpret_cast<float*>(u + off); };
                const float maxStr = f(w->maxStr);
                if (maxStr > 0.f && f(w->str) < maxStr) f(w->str) = maxStr;
                const float str = f(w->str);
                // Base caps as in 'cheat stranded' (strength * Design.FuelCap / SupplyCap); the game's
                // upgrade multipliers are not reproduced, so only raise values below the base cap.
                if (w->designBase && design <= kMaxDesignId) {
                    const uintptr_t d = w->designBase + static_cast<uint64_t>(design) * w->designStride;
                    const float fuelMax = str * *reinterpret_cast<const float*>(d + w->fuelCap);
                    const float supMax = str * *reinterpret_cast<const float*>(d + w->supplyCap);
                    if (std::isfinite(fuelMax) && fuelMax > f(w->fuel)) f(w->fuel) = fuelMax;
                    if (std::isfinite(supMax) && supMax > f(w->supply)) f(w->supply) = supMax;
                }
                if (f(w->mor) < 1.0f) f(w->mor) = 1.0f;    // UI max 1.0
                if (f(w->eff) < 1.2f) f(w->eff) = 1.2f;    // UI max 1.2 (SpawnUnits veteran value)
                ++n;
            }
            u = *reinterpret_cast<const uintptr_t*>(u + w->next);
            if (u == w->first) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return n;
}

UnitWalk MakeWalk() {
    UnitWalk w{};
    w.first = Ptr(g.unitListHead);
    w.next = g.off.unitNext; w.id = g.off.unitId; w.design = g.off.unitDesign; w.owner = g.off.unitOwner;
    w.flags = g.off.unitFlags; w.fuel = g.off.unitFuel; w.supply = g.off.unitSupply; w.str = g.off.unitStrength;
    w.maxStr = g.off.unitMaxStrength; w.eff = g.off.unitEfficiency; w.exp = g.off.unitExperience; w.mor = g.off.unitMorale;
    w.designBase = Ptr(g.designTable); w.designStride = g.off.designStride;
    w.fuelCap = g.off.designFuelCap; w.supplyCap = g.off.designSupplyCap;
    return w;
}

struct UnitLock {
    CRITICAL_SECTION* cs;
    UnitLock() : cs(reinterpret_cast<CRITICAL_SECTION*>(g.unitListLock)) { if (cs) EnterCriticalSection(cs); }
    ~UnitLock() { if (cs) LeaveCriticalSection(cs); }
    UnitLock(const UnitLock&) = delete;
    UnitLock& operator=(const UnitLock&) = delete;
};

bool Need(uintptr_t v, const char* what, const char* sig) {
    if (v) return true;
    SC_WARN(kCh, "%s unavailable: signature %s unresolved", what, sig);
    return false;
}

bool Ready(const char* what) {
    if (!g_ready.load(std::memory_order_acquire)) { SC_WARN(kCh, "%s: game layer not initialised", what); return false; }
    if (!g.simLock) { SC_WARN(kCh, "%s refused: sim_lock unresolved", what); return false; }
    return true;
}

int RegionIndexWord(uintptr_t r, int fallback) { return Rd<uint16_t>(r + g.off.regionIndex, static_cast<uint16_t>(fallback)); }

bool CompleteTechNoRecalc(int region, int tech) {
    const uintptr_t r = RegionPtr(region);
    if (!r || tech < 0 || tech >= TechCount()) return false;
    const uintptr_t table = Ptr(g.techTable);
    if (!table) return false;
    const int idx = RegionIndexWord(r, region);   // bit index = Country+4 word (== runtime index)
    if (idx < 0 || idx >= kMaxRegions) return false;
    const uintptr_t heads = g.world + g.off.researchHeads + static_cast<uint64_t>(idx) * g.off.researchStride;
    TechArgs a{table + static_cast<uint64_t>(tech) * g.off.techStride, g.off.techBitset, Ptr(heads), g.techNodeSet,
               g.gameNew, idx};
    return CompleteTechGuarded(&a, tech);
}

} // namespace

// ---------------------------------------------------------------- public
bool SetHexOwner(int x, int y, int region) {
    if (!Ready("SetHexOwner") || !Need(g.setHexOwner, "SetHexOwner", "set_hex_owner") || !Need(g.activeMap, "SetHexOwner", "active_map"))
        return false;
    SimLock lock;
    if (!RegionPtr(region)) { SC_WARN(kCh, "SetHexOwner: invalid region %d", region); return false; }
    MapView v;
    if (!LoadMap(v)) { SC_WARN(kCh, "SetHexOwner: no active map"); return false; }
    if (y < 0 || y >= v.height) return false;
    if (v.wrap) x = ((x % v.width) + v.width) % v.width;
    else if (x < 0 || x >= v.width) return false;
    const int idx = y * v.width + x;
    if (idx >= v.count) return false;
    HexRef ref = MakeRef(v, idx);
    if (!CallSetHexOwner(g.setHexOwner, &ref, region)) {
        SC_ERROR(kCh, "SetHexOwner(%d,%d to %d) faulted", x, y, region);
        return false;
    }
    return true;
}

bool AnnexRegion(int conqueror, int target) {
    if (!Ready("AnnexRegion") || !Need(g.setHexOwner, "AnnexRegion", "set_hex_owner") || !Need(g.activeMap, "AnnexRegion", "active_map"))
        return false;
    SimLock lock;
    if (!RegionPtr(conqueror) || !RegionPtr(target) || conqueror == target || target == 0) {
        SC_WARN(kCh, "AnnexRegion: invalid regions %d to %d", target, conqueror);
        return false;
    }
    const AnnexArgs a{g.setHexOwner, g.activeMap, g.regionTable, g.off.cellStride, g.off.cellOwner, g.off.regionCvp,
                      g.off.mapCells, g.off.mapExtra, g.off.mapUnits, g.off.mapWidth, g.off.mapCount,
                      conqueror, RegionCvpId(target)};
    const int n = AnnexGuarded(&a);
    if (n < 0) { SC_ERROR(kCh, "AnnexRegion(%d to %d) faulted", target, conqueror); return false; }
    SC_INFO(kCh, "annex: %d hexes of region %d to %d", n, target, conqueror);
    return true;
}

bool Liberate(int region) {
    if (!Ready("Liberate") || !Need(g.liberate, "Liberate", "liberate")) return false;
    SimLock lock;
    const uintptr_t r = RegionPtr(region);
    if (!r || region == 0) { SC_WARN(kCh, "Liberate: invalid region %d", region); return false; }
    const uint16_t master = Rd<uint16_t>(r + g.off.regionMaster, 0);
    // Medium-confidence finding (the -1 args were not traced): only call it for regions that actually
    // have a master, which is the case the cheat is meant for.
    if (master == 0) { SC_WARN(kCh, "Liberate: region %d has no master", region); return false; }
    if (!CallLiberate(g.liberate, r, master)) { SC_ERROR(kCh, "Liberate(%d) faulted", region); return false; }
    return true;
}

bool Colonize(int master, int target) {
    if (!Ready("Colonize") || !Need(g.colonize, "Colonize", "colonize")) return false;
    SimLock lock;
    const uintptr_t m = RegionPtr(master);
    const uintptr_t t = RegionPtr(target);
    if (!m || !t || master == target || target == 0 || master == 0) {
        SC_WARN(kCh, "Colonize: invalid regions %d / %d", master, target);
        return false;
    }
    // 'cheat colonize': edx = target's Region+4 word, r8b = 1, rcx = colonizer.
    if (!CallColonize(g.colonize, m, static_cast<uint32_t>(RegionIndexWord(t, target)))) {
        SC_ERROR(kCh, "Colonize(%d, %d) faulted", master, target);
        return false;
    }
    return true;
}

bool SpawnUnits(int region, int design, int count, int x, int y, bool veteran) {
    if (!Ready("SpawnUnits") || !Need(g.spawnUnits, "SpawnUnits", "spawn_units")) return false;
    SimLock lock;
    const uintptr_t r = RegionPtr(region);
    if (!r || region == 0) { SC_WARN(kCh, "SpawnUnits: invalid region %d", region); return false; }
    if (!DesignValid(design)) { SC_WARN(kCh, "SpawnUnits: invalid design %d", design); return false; }
    const MapInfo m = Map();
    if (!m.cells || x < 0 || y < 0 || x >= m.width || y >= m.height) { SC_WARN(kCh, "SpawnUnits: hex %d,%d off map", x, y); return false; }
    count = std::clamp(count, 1, 500);
    const uint32_t packed = static_cast<uint16_t>(x) | (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16);
    if (!CallSpawn(g.spawnUnits, r, design, count, packed, veteran)) {
        SC_ERROR(kCh, "SpawnUnits(region %d, design %d x%d) faulted", region, design, count);
        return false;
    }
    return true;
}

bool CompleteTech(int region, int tech) {
    if (!Ready("CompleteTech") || !Need(g.techTable, "CompleteTech", "tech_table") || !Need(g.gameNew, "CompleteTech", "game_new") ||
        !Need(g.world, "CompleteTech", "world"))
        return false;
    SimLock lock;
    if (!CompleteTechNoRecalc(region, tech)) { SC_WARN(kCh, "CompleteTech(%d, %d) failed", region, tech); return false; }
    Recalculate();
    return true;
}

bool CompleteAllTech(int region) {
    if (!Ready("CompleteAllTech") || !Need(g.techTable, "CompleteAllTech", "tech_table") || !Need(g.gameNew, "CompleteAllTech", "game_new") ||
        !Need(g.world, "CompleteAllTech", "world"))
        return false;
    SimLock lock;
    if (!RegionPtr(region)) return false;
    const int n = TechCount();
    int ok = 0;
    for (int t = 0; t < n; ++t)   // 'cheat technology 255' covers every slot < tech_count
        if (CompleteTechNoRecalc(region, t)) ++ok;
    Recalculate();
    SC_INFO(kCh, "CompleteAllTech(%d): %d/%d", region, ok, n);
    return ok > 0;
}

bool SetRelation(int a, int b, int kind, float value, bool symmetric) {
    if (!Ready("SetRelation")) return false;
    if (!std::isfinite(value) || kind < 0 || kind > 2) return false;
    SimLock lock;
    const uintptr_t ra = RegionPtr(a);
    const uintptr_t rb = RegionPtr(b);
    if (!ra || !rb || a == b) return false;
    const uint64_t off = kind == 0 ? g.off.relDip : kind == 1 ? g.off.relCiv : g.off.relBelli;
    // float[1024] indexed by the other region's runtime index (RE medium: Dip/Civ order from CVPREL).
    bool ok = WriteFloatGuarded(ra + off + static_cast<uint64_t>(b) * 4, value);
    if (symmetric) ok = WriteFloatGuarded(rb + off + static_cast<uint64_t>(a) * 4, value) && ok;
    return ok;
}

bool SetUnitField(uint32_t unitId, int fieldKind, float value) {
    if (!Ready("SetUnitField") || !Need(g.unitListHead, "SetUnitField", "unit_list_head")) return false;
    if (!std::isfinite(value) || fieldKind < 0 || fieldKind > 5 || unitId == 0) return false;
    SimLock lock;
    UnitLock ul;
    const UnitWalk w = MakeWalk();
    const uintptr_t u = FindUnitGuarded(&w, unitId);
    if (!u) { SC_WARN(kCh, "SetUnitField: unit %08X not found", unitId); return false; }
    const uint64_t offs[6] = {w.str, w.fuel, w.supply, w.eff, w.exp, w.mor};
    value = std::max(value, 0.0f);
    if (fieldKind == 0) {   // strength: never above max strength (0 lets the game remove the unit)
        const float maxStr = Rd<float>(u + w.maxStr, 0.f);
        if (maxStr > 0.f) value = std::min(value, maxStr);
    }
    return WriteFloatGuarded(u + offs[fieldKind], value);
}

bool RefillUnits(int region) {
    if (!Ready("RefillUnits") || !Need(g.unitListHead, "RefillUnits", "unit_list_head")) return false;
    SimLock lock;
    const uintptr_t r = RegionPtr(region);
    if (!r || region == 0) return false;
    const auto owner = static_cast<uint16_t>(RegionIndexWord(r, region));   // Unit+0x1E = Country+4
    UnitLock ul;
    const UnitWalk w = MakeWalk();
    const int n = RefillGuarded(&w, owner);
    if (n < 0) { SC_ERROR(kCh, "RefillUnits(%d) faulted", region); return false; }
    SC_DEBUG(kCh, "RefillUnits(%d): %d units", region, n);
    return true;
}

void Recalculate() {
    if (!Ready("Recalculate") || !Need(g.worldRecalc, "Recalculate", "world_recalc") || !g.world) return;
    SimLock lock;
    // func_BFB220(&world, -1): medium confidence on scope, but it is exactly what 'cheat technology'
    // and the loader call after bulk changes.
    if (!CallRecalc(g.worldRecalc, g.world)) SC_ERROR(kCh, "world_recalc faulted");
}

} // namespace sc::game::act
