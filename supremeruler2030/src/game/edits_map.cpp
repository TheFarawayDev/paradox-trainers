// Map edits (FEATURES_SPEC 2.6 P1-P6) and the minimum hex supply enforcer (2.5 M7). WP5.
//
// Commands (payloads little endian, wire::Writer raw mode; hexes = u16 n (1..4096), n x (i16 x, i16 y)):
//   kPaintTerrain   0x0205  u8 terrain (0..31), u8 unitPolicy (0 skip occupied hexes, 1 destroy units), hexes   Host
//   kSetHexResource 0x0206  u8 product (0..7), u8 level (0..3), hexes                                     Host
//   kSetHexPopulation 0x0207 u32 population (0..kMaxPopulation), hexes                                   Host
//   kSetHexLoyalty  0x0208  u16 regionCvp (0 = none), hexes                                               Host
//   kTransport      0x0209  u8 op (0 road, 1 rail, 2 remove, 3 destroy, 4 repair), u16 regionCvp, u8 force,
//                           hexes (build: an ordered path of neighbouring hexes)    Own when every hex is owned
//                                                                                   by the region, else Host
//   kBuildFacility  0x020B  u16 ownerCvp, u16 design, i16 x, i16 y, i8 slot (-1 auto), u8 flags (1 instant,
//                           2 with container, 4 ignore owner)                       Own when the hex is owned
//                                                                                   by the owner, else Host
// Every apply runs on the sim thread (or the UI thread under SimLock while paused in single player), on
// every PC at the same lockstep point, re-validates the whole payload, works on the PRIMARY map only
// ([world] first qword, via detail::HexRefFor) and calls the game's own functions with dl = 1 (SEH
// guarded). New unit / facility ids are drawn inside the apply (detail::NewUnitId, rule 1.1.6).
//
// Hex record layout used here (RE: .research/map*, FEATURES_SPEC 2.6):
//   cell (16 bytes)  +0 u16 owner index, +2 u16 loyalty index, +5 u8 supply (sig hexcell_off_supply, [M]),
//                    +6 bits 0-4 terrain, +8 bit 0x40 (population bookkeeping), +9 high nibble refreshed
//                    after transport edits, +0xA/+0xB per-slot segment directions, +0xC copy of +0xD,
//                    +0xD transport: per slot s (0 road, 1 rail) nibble s*4: bits 0-1 segments present,
//                    bit 2 incomplete, bit 3 destroyed
//   extra (8 bytes)  +0 u16 population (12-bit mantissa, 2-bit shift code), +2 u16 raw resource levels
//                    (2 bits per product)
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/game.h"
#include "game/game_detail.h"
#include "game/mods.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace sc::edits {

namespace {
using namespace detail;

constexpr const char* kLog = "edits.map";

constexpr int      kTerrainCount = 32;               // cell[6] & 0x1F, DEFAULT.TERX order
constexpr uint64_t kTerrainStride = 0x308;           // Terrain record size (terrain_table)
constexpr uint64_t kTerrainNavOff = 0x70;            // u8, bit 0 = navigable
constexpr uint32_t kMaxPopulation = 0xFFFCu << 12;   // largest encodable value (268,419,072)
constexpr int      kMaxFacilitySlot = 31;
constexpr int      kMaxPathSteps = 20000;            // waypoint expansion cap (submit side)

// Population bookkeeping in the owner region (floats, list order of the RE notes) [M].
constexpr uint64_t kPopAlways[] = {0x14B48, 0x14B5C, 0x1BB7C};
constexpr uint64_t kPopLand[] = {0x14B54, 0x1BB84};    // only when !(cell[8] & 0x40)

// Terrain names in DEFAULT.TERX row order (v1348 data: 0 Plains .. 31 OORT Cloud). Rows 16..29 are the
// hill variants of rows 0..13; the game file names them "Plains - Hills" etc.
constexpr const char* kTerrainNames[kTerrainCount] = {
    "Plains", "Rough", "Light forest", "Dense forest", "Jungle", "Swamp", "Semi-desert", "Rough desert",
    "Low mountains", "Tundra", "Coast", "Narrow river", "Wide river", "Lake", "Ocean", "Impassable",
    "Hills", "Rough hills", "Light forest hills", "Dense forest hills", "Jungle hills", "Swamp hills",
    "Semi-desert hills", "Rough desert hills", "Mountains", "Tundra hills", "Coast hills", "Narrow river (hills)",
    "Wide river (hills)", "Lake (hills)", "Space", "Oort cloud",
};
// Navigable rows of DEFAULT.TERX (Nav column), used only when the terrain table cannot be read (UI hint).
constexpr uint32_t kStaticNavMask = (1u << 12) | (1u << 13) | (1u << 14) | (1u << 28) | (1u << 29) | (1u << 30);

constexpr const char* kResourceNames[kRawResourceCount] = {
    "Agriculture", "Rubber", "Timber", "Petroleum", "Coal", "Metal ore", "Uranium", "Electric power",
};
constexpr const char* kLevelNames[4] = {"none", "low", "medium", "high"};
constexpr const char* kTransportOpNames[5] = {"Built road", "Built rail", "Removed roads and rails", "Destroyed roads and rails",
                                              "Repaired roads and rails"};

// ---------------------------------------------------------------- raw hex access (primary map)
struct CellBytes { uint8_t b[16]; };

uint64_t SupplyOff() {
    const uint64_t off = SigOr("hexcell_off_supply", 5);
    return off < 16 ? off : 5;
}

bool ReadCell(const HexRef& ref, CellBytes& out) { return SafeRead(ref.cell, out); }
bool CellU8(const HexRef& ref, uint64_t off, uint8_t& v) { return SafeRead(ref.cell + off, v); }
bool SetCellU8(const HexRef& ref, uint64_t off, uint8_t v) { return SafeWrite(ref.cell + off, v); }

// Terrain table (pointer global "terrain_table"): navigable flag of terrain t. false + ok=false if unreadable.
bool TerrainNavigable(int t, bool* ok) {
    if (ok) *ok = false;
    if (t < 0 || t >= kTerrainCount) return false;
    const uintptr_t table = game::detail::Ptr(game::detail::g.terrainTable);
    uint8_t v = 0;
    if (!table || !SafeRead(table + static_cast<uint64_t>(t) * kTerrainStride + kTerrainNavOff, v)) return false;
    if (ok) *ok = true;
    return (v & 1) != 0;
}

bool TerrainTableReady() {
    bool ok = false;
    TerrainNavigable(0, &ok);
    return ok;
}

// ---------------------------------------------------------------- hex directions (static game tables)
// hex_dir_dx / _dy_even / _dy_odd are kind=value sigs holding the RVA of an int16[6] table. Opposite of
// direction d is 5 - d (v1348 tables: dx -1 0 1 -1 0 1, dyEven -1 -1 -1 0 1 0, dyOdd 0 -1 0 1 1 1).
struct DirTables { int16_t dx[6], dyEven[6], dyOdd[6]; };

struct Dir6 { int16_t v[6]; };
bool LoadDirTables(DirTables& t) {
    const uintptr_t base = game::detail::g.base;
    if (!base || !sigs::Ok("hex_dir_dx") || !sigs::Ok("hex_dir_dy_even") || !sigs::Ok("hex_dir_dy_odd")) return false;
    Dir6 dx{}, de{}, dd{};
    if (!SafeRead(base + sigs::Get("hex_dir_dx"), dx) || !SafeRead(base + sigs::Get("hex_dir_dy_even"), de) ||
        !SafeRead(base + sigs::Get("hex_dir_dy_odd"), dd))
        return false;
    for (int i = 0; i < 6; ++i) {
        // Sanity: a neighbour is at most one hex away (guards against a mis-resolved table).
        if (dx.v[i] < -1 || dx.v[i] > 1 || de.v[i] < -1 || de.v[i] > 1 || dd.v[i] < -1 || dd.v[i] > 1) return false;
        t.dx[i] = dx.v[i];
        t.dyEven[i] = de.v[i];
        t.dyOdd[i] = dd.v[i];
    }
    return true;
}

struct MapDims { int w = 0, h = 0; bool wrap = false; };
bool PrimaryDims(MapDims& d) {
    HexRef r{};
    if (!HexRefFor(0, 0, r)) return false;
    using namespace game::detail;
    d.w = Rd<int32_t>(r.map + g.off.mapWidth, 0);
    d.h = Rd<int32_t>(r.map + g.off.mapHeight, 0);
    d.wrap = (Rd<uint32_t>(r.map + g.off.mapFlags, 0) & 2u) != 0;
    return d.w > 0 && d.h > 0;
}

bool Neighbour(const DirTables& t, const MapDims& m, int x, int y, int d, int& nx, int& ny) {
    nx = x + t.dx[d];
    ny = y + ((x & 1) ? t.dyOdd[d] : t.dyEven[d]);
    if (ny < 0 || ny >= m.h) return false;
    if (nx < 0 || nx >= m.w) {
        if (!m.wrap) return false;
        nx = ((nx % m.w) + m.w) % m.w;
    }
    return true;
}

int DirectionTo(const DirTables& t, const MapDims& m, int ax, int ay, int bx, int by) {
    for (int d = 0; d < 6; ++d) {
        int nx = 0, ny = 0;
        if (Neighbour(t, m, ax, ay, d, nx, ny) && nx == bx && ny == by) return d;
    }
    return -1;
}

// Waypoints -> neighbour path (UI thread). Greedy on hex centres (odd columns sit half a hex lower);
// every step strictly reduces the distance to the next waypoint, so it always terminates.
bool ExpandPath(const HexList& waypoints, HexList& out, std::string* why) {
    out.clear();
    DirTables t{};
    MapDims m;
    if (!LoadDirTables(t) || !PrimaryDims(m)) { SetWhy(why, "the hex direction tables are unavailable"); return false; }
    auto centre = [](int x, int y, double& cx, double& cy) {
        cx = x * 1.5;
        cy = (y + ((x & 1) ? 0.5 : 0.0)) * 1.7320508075688772;
    };
    const double worldW = m.w * 1.5;
    auto dist2 = [&](int ax, int ay, int bx, int by) {
        double x0, y0, x1, y1;
        centre(ax, ay, x0, y0);
        centre(bx, by, x1, y1);
        double dx = x1 - x0;
        if (m.wrap) {
            while (dx > worldW * 0.5) dx -= worldW;
            while (dx < -worldW * 0.5) dx += worldW;
        }
        const double dy = y1 - y0;
        return dx * dx + dy * dy;
    };
    for (size_t i = 0; i < waypoints.size(); ++i) {
        const int tx = waypoints[i].first, ty = waypoints[i].second;
        if (out.empty()) {
            out.emplace_back(static_cast<int16_t>(tx), static_cast<int16_t>(ty));
            continue;
        }
        int cx = out.back().first, cy = out.back().second;
        int steps = 0;
        while (cx != tx || cy != ty) {
            const double cur = dist2(cx, cy, tx, ty);
            int bx = -1, by = -1;
            double best = cur;
            for (int d = 0; d < 6; ++d) {
                int nx = 0, ny = 0;
                if (!Neighbour(t, m, cx, cy, d, nx, ny)) continue;
                const double dd = dist2(nx, ny, tx, ty);
                if (dd < best - 1e-9) { best = dd; bx = nx; by = ny; }
            }
            if (bx < 0 || ++steps > kMaxPathSteps) { SetWhy(why, "no route between the chosen hexes"); return false; }
            cx = bx;
            cy = by;
            out.emplace_back(static_cast<int16_t>(cx), static_cast<int16_t>(cy));
        }
    }
    return true;
}

// ---------------------------------------------------------------- game globals
uintptr_t WmData() { return game::detail::Ptr(SigAddr("wmdata_ptr")); }
int WmDesign(const char* offSig) {
    const uintptr_t wm = WmData();
    if (!wm || !sigs::Ok(offSig)) return 0;
    uint16_t v = 0;
    return SafeRead(wm + sigs::Get(offSig), v) ? v : 0;
}

uintptr_t DesignRecord(int id) {
    using namespace game::detail;
    if (id < 1 || id > game::DesignMaxId()) return 0;
    const uintptr_t base = Ptr(g.designTable);
    return base ? base + static_cast<uint64_t>(id) * g.off.designStride : 0;
}

// Live, non-facility units standing on the hex (global unit walk, matched by x,y). Facilities stay.
bool IsDeadUnit(uintptr_t unit) {
    uint32_t f = 0;
    return !SafeRead(unit + game::detail::g.off.unitFlags, f) || (f & 0x8000u) != 0;
}

uint64_t HexKey(int x, int y) { return (static_cast<uint64_t>(static_cast<uint16_t>(y)) << 16) | static_cast<uint16_t>(x); }

// Owner index of a primary-map hex (cell +0), -1 if unreadable.
int PrimaryOwner(int x, int y) {
    HexRef ref{};
    uint16_t o = 0;
    if (!HexRefFor(x, y, ref) || !SafeRead(ref.cell + game::detail::g.off.cellOwner, o)) return -1;
    return o;
}

// Every hex owned by 'region' (index)? Decides Own (true) or Host (false) for transport edits.
bool AllOwnedBy(const HexList& hexes, int region) {
    if (region <= 0) return false;
    for (const auto& [x, y] : hexes)
        if (PrimaryOwner(x, y) != region) return false;
    return true;
}

// ---------------------------------------------------------------- SEH-guarded game calls
// Hex::RemoveTransport(rcx HexRef*, edx slot)
bool CallTransportRemove(HexRef& ref, int slot) {
    return SafeCallVoid(SigAddr("transport_remove"), reinterpret_cast<uintptr_t>(&ref), static_cast<int32_t>(slot));
}
// Hex::BuildTransport(ref, dl apply, r8d seq, r9d region, [20] design, [28] dir, [30] checkOnly, [38] f32 completion, [40] skipOwner)
bool CallBuildTransport(HexRef& ref, int region, int design, int dir, uint8_t& al) {
    uint8_t r = 0;
    const uint32_t seq = NewUnitId();   // reaches BuildFacility only as the bridge facility's unit id
    if (!SafeCall(SigAddr("build_transport"), &r, reinterpret_cast<uintptr_t>(&ref), uint8_t{1}, seq, static_cast<int32_t>(region),
                  static_cast<int32_t>(design), static_cast<int32_t>(dir), uint8_t{0}, 1.0f, uint8_t{1}))
        return false;
    al = r;
    return true;
}
// Low-level fallback: StartTransportSlot(ref, dl, r8d slot, r9d design) + SetTransportSegment(ref, dl, slot, seg, [20] dir, [28] force)
bool CallForceSegment(HexRef& ref, int slot, int seg, int design, int dir) {
    return SafeCallVoid(SigAddr("transport_start_slot"), reinterpret_cast<uintptr_t>(&ref), uint8_t{1}, static_cast<int32_t>(slot),
                        static_cast<int32_t>(design)) &&
           SafeCallVoid(SigAddr("transport_set_segment"), reinterpret_cast<uintptr_t>(&ref), uint8_t{1}, static_cast<int32_t>(slot),
                        static_cast<int32_t>(seg), static_cast<int32_t>(dir), uint8_t{1});
}
// BuildFacility(ref, dl commit, r8d unitId, r9d srcIdx, [20] design, [28] f32 maxStr, [30] u8 queryOnly, [38] f32 progress,
//               [40] i32 slot, [48] u8 ignoreOwner, [50] Unit**)
bool CallBuildFacility(HexRef& ref, int owner, int design, bool instant, int slot, bool ignoreOwner, uintptr_t& out, uint8_t& al) {
    out = 0;
    uint8_t r = 0;
    const uint32_t id = NewUnitId();
    if (!id) return false;
    if (!SafeCall(SigAddr("build_facility"), &r, reinterpret_cast<uintptr_t>(&ref), uint8_t{1}, id, static_cast<int32_t>(owner),
                  static_cast<int32_t>(design), 1.0f, uint8_t{0}, instant ? 1.0f : 0.0f, static_cast<int32_t>(slot),
                  static_cast<uint8_t>(ignoreOwner ? 1 : 0), reinterpret_cast<uintptr_t>(&out)))
        return false;
    al = r;
    return true;
}
bool CallDestroyUnit(uintptr_t unit) { return SafeCallVoid(SigAddr("destroy_unit"), unit, uint8_t{0}); }

// Transport slot bits in cell[0xD] (nibble per slot).
uint8_t SlotSegments(uint8_t d, int s) { return static_cast<uint8_t>((d >> (4 * s)) & 3); }
uint8_t IncompleteBit(int s) { return s ? 0x40 : 0x04; }
uint8_t DestroyedBit(int s) { return s ? 0x80 : 0x08; }

// Inline "complete": clear incomplete, mirror D into C, refresh cell[9] high nibble (spec P5 step 2).
bool CompleteSlotInline(const HexRef& ref, int s) {
    uint8_t d = 0, nine = 0;
    if (!CellU8(ref, 0xD, d) || !CellU8(ref, 9, nine)) return false;
    d = static_cast<uint8_t>(d & ~IncompleteBit(s));
    return SetCellU8(ref, 0xD, d) && SetCellU8(ref, 0xC, d) && SetCellU8(ref, 9, static_cast<uint8_t>(nine | 0xF0));
}

// Segment index the force fallback may use on slot s for direction dir: -2 = already linked, -1 = full.
int FreeSegment(const HexRef& ref, int s, int dir) {
    CellBytes c{};
    if (!ReadCell(ref, c)) return -1;
    const uint8_t segs = SlotSegments(c.b[0xD], s);
    const uint8_t dirs = c.b[0xA + s];
    const int segDir[2] = {dirs & 7, (dirs >> 3) & 7};
    for (int i = 0; i < 2; ++i)
        if ((segs & (1 << i)) && segDir[i] == dir) return -2;
    for (int i = 0; i < 2; ++i)
        if (!(segs & (1 << i)) || segDir[i] == 6) return i;
    return -1;
}

// ---------------------------------------------------------------- payload helpers
std::string HexListSummary(const HexList& hexes) {
    if (hexes.size() == 1) return Printf("hex (%d, %d)", hexes[0].first, hexes[0].second);
    return Printf("%zu hexes", hexes.size());
}

// Reads the trailing hex list; on a malformed payload returns false with error.
bool ReadTrailingHexes(wire::Reader& r, HexList& hexes, std::string& error) {
    if (!ReadHexes(r, hexes, error)) return false;
    return !Malformed(r, error);
}

// Describe helper: parse the trailing hex list without map checks (describe runs anywhere).
bool PeekHexes(wire::Reader& r, HexList& out) {
    out.clear();
    const uint16_t n = r.u16();
    if (!r.ok() || n == 0 || n > kMaxHexesPerEdit) return false;
    for (uint16_t i = 0; i < n; ++i) {
        int16_t x = 0, y = 0;
        r.pod(x);
        r.pod(y);
        out.emplace_back(x, y);
    }
    return r.done();
}

// ================================================================ P1 kPaintTerrain
bool ApplyPaintTerrain(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint8_t t = r.u8();
    const uint8_t policy = r.u8();
    HexList hexes;
    if (!r.ok()) { error = "malformed payload"; return false; }
    if (!ReadTrailingHexes(r, hexes, error)) return false;
    if (!Permit(c, Rule::Host, kCatMap, 0, error)) return false;
    if (t >= kTerrainCount) { error = Printf("terrain %u is out of range", t); return false; }
    if (policy > kTerrainDestroyUnits) { error = Printf("unknown unit policy %u", policy); return false; }
    bool navOk = false;
    const bool navNew = TerrainNavigable(t, &navOk);
    if (!navOk) { error = "the terrain table is unavailable on this PC"; return false; }

    // One unit walk for the whole command: live, non-facility units on the target hexes (list order).
    std::vector<uint64_t> keys;
    keys.reserve(hexes.size());
    for (const auto& [x, y] : hexes) keys.push_back(HexKey(x, y));
    std::sort(keys.begin(), keys.end());
    struct Occupant { uint64_t key; uint32_t id; };
    std::vector<Occupant> occupants;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (u.facility) return true;
        const uint64_t k = HexKey(u.x, u.y);
        if (std::binary_search(keys.begin(), keys.end(), k) && !IsDeadUnit(u.ptr)) occupants.push_back({k, u.id});
        return true;
    });
    auto occupied = [&](uint64_t k) {
        return std::any_of(occupants.begin(), occupants.end(), [&](const Occupant& o) { return o.key == k; });
    };

    uint32_t changed = 0, skipped = 0, failed = 0;
    std::vector<uint32_t> doomed;
    for (const auto& [x, y] : hexes) {
        HexRef ref{};
        if (!HexRefFor(x, y, ref)) { ++failed; continue; }
        uint8_t six = 0;
        if (!CellU8(ref, 6, six)) { ++failed; continue; }
        const int old = six & 0x1F;
        if (old == t) continue;   // identical state on every PC -> identical skips
        bool oldOk = false;
        const bool navOld = TerrainNavigable(old, &oldOk);
        const bool navChanges = !oldOk || navOld != navNew;
        const uint64_t k = HexKey(x, y);
        // Units only matter when the hex changes between land and water (stranded units).
        if (navChanges && occupied(k)) {
            if (policy == kTerrainRefuseOccupied) { ++skipped; continue; }
            for (const Occupant& o : occupants)
                if (o.key == k) doomed.push_back(o.id);
        }
        // Land to water: remove roads and rails first (bridges are facilities and stay).
        if (!navOld && navNew) {
            uint8_t d = 0;
            if (CellU8(ref, 0xD, d)) {
                for (int s = 0; s < 2; ++s)
                    if (SlotSegments(d, s) && !CallTransportRemove(ref, s)) {
                        error = Printf("the game faulted removing transport at (%d, %d)", x, y);
                        return false;
                    }
            }
        }
        if (!CellU8(ref, 6, six) || !SetCellU8(ref, 6, static_cast<uint8_t>((six & 0xE0) | t))) { ++failed; continue; }
        ++changed;
    }
    // Destroy outside the walk, by id (a unit may already be gone after an earlier destroy).
    uint32_t destroyed = 0;
    if (!doomed.empty()) {
        if (!SigAddr("destroy_unit")) { error = "destroy_unit is unavailable on this PC (terrain changed, units kept)"; return false; }
        for (uint32_t id : doomed) {
            const uintptr_t u = FindUnitPtr(id);
            if (u && !IsDeadUnit(u) && CallDestroyUnit(u)) ++destroyed;
        }
    }
    SC_DEBUG(kLog, "PaintTerrain %u: %u changed, %u skipped (occupied), %u failed, %u units destroyed", t, changed, skipped, failed,
             destroyed);
    if (failed) { error = Printf("%u of %zu hexes could not be changed", failed, hexes.size()); return false; }
    if (changed == 0 && skipped > 0) { error = Printf("all %u changed hexes hold units (unit policy: skip occupied hexes)", skipped); return false; }
    return true;
}

std::string DescribePaintTerrain(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint8_t t = r.u8();
    const uint8_t policy = r.u8();
    HexList hexes;
    if (!PeekHexes(r, hexes)) return "Paint terrain (malformed)";
    return Printf("Painted %s as %s%s", HexListSummary(hexes).c_str(), TerrainName(t).c_str(),
                  policy == kTerrainDestroyUnits ? " (units on new land or water destroyed)" : "");
}

// ================================================================ P2 kSetHexResource
bool ApplySetHexResource(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint8_t product = r.u8();
    const uint8_t level = r.u8();
    HexList hexes;
    if (!r.ok()) { error = "malformed payload"; return false; }
    if (!ReadTrailingHexes(r, hexes, error)) return false;
    if (!Permit(c, Rule::Host, kCatMap, 0, error)) return false;
    if (product >= kRawResourceCount) { error = Printf("raw resource %u is out of range", product); return false; }
    if (level > 3) { error = Printf("resource level %u is out of range (0-3)", level); return false; }
    uint32_t failed = 0;
    const uint16_t mask = static_cast<uint16_t>(3u << (2 * product));
    const uint16_t bits = static_cast<uint16_t>(static_cast<uint32_t>(level) << (2 * product));
    for (const auto& [x, y] : hexes) {
        HexRef ref{};
        uint16_t w = 0;
        if (!HexRefFor(x, y, ref) || !SafeRead(ref.extra + 2, w)) { ++failed; continue; }
        const uint16_t nw = static_cast<uint16_t>((w & ~mask) | bits);
        if (nw != w && !SafeWrite(ref.extra + 2, nw)) ++failed;
    }
    if (failed) { error = Printf("%u of %zu hexes could not be changed", failed, hexes.size()); return false; }
    return true;
}

std::string DescribeSetHexResource(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint8_t product = r.u8();
    const uint8_t level = r.u8();
    HexList hexes;
    if (!PeekHexes(r, hexes)) return "Set raw resource (malformed)";
    return Printf("Set %s to %s on %s", RawResourceName(product).c_str(), level < 4 ? kLevelNames[level] : "?",
                  HexListSummary(hexes).c_str());
}

// ================================================================ P3 kSetHexPopulation
bool ApplySetHexPopulation(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint32_t pop = r.u32();
    HexList hexes;
    if (!r.ok()) { error = "malformed payload"; return false; }
    if (!ReadTrailingHexes(r, hexes, error)) return false;
    if (!Permit(c, Rule::Host, kCatMap, 0, error)) return false;
    if (pop > kMaxPopulation) { error = Printf("population %u is above the per-hex maximum", pop); return false; }
    const uint16_t stored = EncodePopulation(pop);
    const uint32_t value = DecodePopulation(stored);
    uint32_t failed = 0;
    for (const auto& [x, y] : hexes) {
        HexRef ref{};
        uint16_t old = 0;
        if (!HexRefFor(x, y, ref) || !SafeRead(ref.extra, old)) { ++failed; continue; }
        if (old == stored) continue;
        if (!SafeWrite(ref.extra, stored)) { ++failed; continue; }
        // Owner bookkeeping (floats) [M].
        uint16_t owner = 0;
        uint8_t eight = 0;
        if (!SafeRead(ref.cell + game::detail::g.off.cellOwner, owner) || owner == 0 || !CellU8(ref, 8, eight)) continue;
        const uintptr_t region = game::RegionPtr(owner);
        if (!region) continue;
        const float d = static_cast<float>(static_cast<double>(value) - static_cast<double>(DecodePopulation(old)));
        auto add = [&](uint64_t off) {
            float v = 0.0f;
            if (SafeRead(region + off, v) && std::isfinite(v)) SafeWrite(region + off, v + d);
        };
        for (uint64_t off : kPopAlways) add(off);
        if (!(eight & 0x40))
            for (uint64_t off : kPopLand) add(off);
    }
    if (failed) { error = Printf("%u of %zu hexes could not be changed", failed, hexes.size()); return false; }
    return true;
}

std::string DescribeSetHexPopulation(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint32_t pop = r.u32();
    HexList hexes;
    if (!PeekHexes(r, hexes)) return "Set hex population (malformed)";
    return Printf("Set population of %s to %s", HexListSummary(hexes).c_str(), FormatNumber(DecodePopulation(EncodePopulation(pop))).c_str());
}

// ================================================================ P4 kSetHexLoyalty
bool ApplySetHexLoyalty(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    HexList hexes;
    if (!r.ok()) { error = "malformed payload"; return false; }
    if (!ReadTrailingHexes(r, hexes, error)) return false;
    int idx = 0;
    if (cvp != 0) {
        idx = RegionFromCvp(cvp, error);
        if (!idx) return false;
    }
    if (!Permit(c, Rule::Host, kCatMap, idx, error)) return false;
    uint32_t failed = 0;
    const uint16_t v = static_cast<uint16_t>(idx);
    for (const auto& [x, y] : hexes) {
        HexRef ref{};
        uint16_t old = 0;
        if (!HexRefFor(x, y, ref) || !SafeRead(ref.cell + 2, old)) { ++failed; continue; }
        if (old != v && !SafeWrite(ref.cell + 2, v)) ++failed;
    }
    if (failed) { error = Printf("%u of %zu hexes could not be changed", failed, hexes.size()); return false; }
    return true;
}

std::string DescribeSetHexLoyalty(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    HexList hexes;
    if (!PeekHexes(r, hexes)) return "Set hex loyalty (malformed)";
    if (cvp == 0) return Printf("Cleared the loyalty of %s", HexListSummary(hexes).c_str());
    return Printf("Made %s loyal to %s", HexListSummary(hexes).c_str(), RegionLabel(cvp).c_str());
}

// ================================================================ P5 kTransport
bool ApplyTransport(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint8_t op = r.u8();
    const uint16_t cvp = r.u16();
    const uint8_t force = r.u8();
    HexList hexes;
    if (!r.ok()) { error = "malformed payload"; return false; }
    if (!ReadTrailingHexes(r, hexes, error)) return false;
    if (op > kTransportRepair) { error = Printf("unknown transport operation %u", op); return false; }
    if (force > 1) { error = "malformed payload"; return false; }
    const int region = RegionFromCvp(cvp, error);
    if (!region) return false;
    const Rule rule = AllOwnedBy(hexes, region) ? Rule::Own : Rule::Host;
    if (!Permit(c, rule, kCatMap, region, error)) return false;

    // ---- remove / destroy / repair: every present slot of every hex
    if (op >= kTransportRemove) {
        if (op == kTransportRemove && !SigAddr("transport_remove")) { error = "transport_remove is unavailable on this PC"; return false; }
        uint32_t failed = 0, touched = 0;
        for (const auto& [x, y] : hexes) {
            HexRef ref{};
            uint8_t d = 0;
            if (!HexRefFor(x, y, ref) || !CellU8(ref, 0xD, d)) { ++failed; continue; }
            for (int s = 0; s < 2; ++s) {
                if (!SlotSegments(d, s)) continue;
                ++touched;
                bool ok = true;
                if (op == kTransportRemove) {
                    ok = CallTransportRemove(ref, s);
                } else {
                    uint8_t cur = 0, nine = 0;
                    ok = CellU8(ref, 0xD, cur);
                    if (ok && op == kTransportDestroy) {
                        cur = static_cast<uint8_t>(cur | DestroyedBit(s));
                        ok = SetCellU8(ref, 0xD, cur) && SetCellU8(ref, 0xC, cur);
                    } else if (ok) {
                        cur = static_cast<uint8_t>(cur & ~(DestroyedBit(s) | IncompleteBit(s)));
                        ok = SetCellU8(ref, 0xD, cur) && SetCellU8(ref, 0xC, cur) && CellU8(ref, 9, nine) &&
                             SetCellU8(ref, 9, static_cast<uint8_t>(nine | 0xF0));
                    }
                }
                if (!ok) ++failed;
            }
        }
        if (failed) { error = Printf("%u transport slots could not be changed", failed); return false; }
        if (touched == 0) { error = "none of the hexes has a road or rail"; return false; }
        return true;
    }

    // ---- build road (slot 0) / rail (slot 1) along the path
    const int slot = op;
    if (hexes.size() < 2) { error = "a route needs at least two hexes"; return false; }
    if (!SigAddr("build_transport")) { error = "build_transport is unavailable on this PC"; return false; }
    const int design = WmDesign(slot ? "wm_off_rail_design" : "wm_off_road_design");
    if (design <= 0) { error = "the road and rail designs are unavailable on this PC"; return false; }
    DirTables t{};
    MapDims m;
    if (!LoadDirTables(t) || !PrimaryDims(m)) { error = "the hex direction tables are unavailable on this PC"; return false; }
    std::vector<int> dirs(hexes.size() - 1);
    for (size_t i = 0; i + 1 < hexes.size(); ++i) {
        dirs[i] = DirectionTo(t, m, hexes[i].first, hexes[i].second, hexes[i + 1].first, hexes[i + 1].second);
        if (dirs[i] < 0) {
            error = Printf("hexes (%d, %d) and (%d, %d) are not neighbours", hexes[i].first, hexes[i].second, hexes[i + 1].first,
                           hexes[i + 1].second);
            return false;
        }
    }
    const bool canForce = force && SigAddr("transport_start_slot") && SigAddr("transport_set_segment");
    uint32_t refused = 0, forced = 0;
    auto buildEnd = [&](int x, int y, int dir) -> bool {   // false = refused (after the optional fallback)
        HexRef ref{};
        if (!HexRefFor(x, y, ref)) return false;
        uint8_t al = 0;
        if (!CallBuildTransport(ref, region, design, dir, al)) return false;
        if (al) return CompleteSlotInline(ref, slot);
        if (!canForce) return false;
        const int seg = FreeSegment(ref, slot, dir);
        if (seg == -2) return true;   // already linked in that direction
        if (seg < 0 || !CallForceSegment(ref, slot, seg, design, dir)) return false;
        ++forced;
        return CompleteSlotInline(ref, slot);
    };
    for (size_t i = 0; i + 1 < hexes.size(); ++i) {
        const bool a = buildEnd(hexes[i].first, hexes[i].second, dirs[i]);
        const bool b = buildEnd(hexes[i + 1].first, hexes[i + 1].second, 5 - dirs[i]);
        if (!a || !b) ++refused;
    }
    if (forced) SC_DEBUG(kLog, "Transport: %u hex ends placed with the low-level fallback", forced);
    if (refused) {
        error = Printf("%u of %zu links were refused by game rules (terrain, ownership or an existing link)", refused, dirs.size());
        return false;
    }
    return true;
}

std::string DescribeTransport(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint8_t op = r.u8();
    const uint16_t cvp = r.u16();
    const uint8_t force = r.u8();
    HexList hexes;
    if (!PeekHexes(r, hexes) || op > kTransportRepair) return "Roads and rails (malformed)";
    if (op <= kBuildRail)
        return Printf("%s for %s: %zu hexes from (%d, %d) to (%d, %d)%s", kTransportOpNames[op], RegionLabel(cvp).c_str(), hexes.size(),
                      hexes.front().first, hexes.front().second, hexes.back().first, hexes.back().second, force ? " (forced)" : "");
    return Printf("%s on %s", kTransportOpNames[op], HexListSummary(hexes).c_str());
}

// ================================================================ P6 kBuildFacility
// Container design for a facility: Design+0x124 bits 8 / 4 / 2 / 1 map to wm_off_container_design8/4/2/1,
// bit 1 and "no bit" fall back to wm_off_container_design_default [M].
int ContainerDesignFor(uintptr_t design) {
    uint32_t bits = 0;
    if (!SafeRead(design + 0x124, bits)) return 0;
    int id = 0;
    if (bits & 8) id = WmDesign("wm_off_container_design8");
    else if (bits & 4) id = WmDesign("wm_off_container_design4");
    else if (bits & 2) id = WmDesign("wm_off_container_design2");
    else if (bits & 1) id = WmDesign("wm_off_container_design1");
    if (id == 0) id = WmDesign("wm_off_container_design_default");
    return id;
}

bool HexHasDesign(int x, int y, int design) {
    bool found = false;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (u.x == x && u.y == y && u.design == design && !IsDeadUnit(u.ptr)) {
            found = true;
            return false;
        }
        return true;
    });
    return found;
}

bool ApplyBuildFacility(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    const int16_t x = static_cast<int16_t>(r.u16());
    const int16_t y = static_cast<int16_t>(r.u16());
    const int8_t slot = static_cast<int8_t>(r.u8());
    const uint8_t flags = r.u8();
    if (Malformed(r, error)) return false;
    if (flags & ~(kFacilityInstant | kFacilityWithContainer | kFacilityIgnoreOwner)) { error = Printf("unknown flags 0x%X", flags); return false; }
    if (slot < -1 || slot > kMaxFacilitySlot) { error = Printf("slot %d is out of range", slot); return false; }
    if (!HexInMap(x, y)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
    const int owner = RegionFromCvp(cvp, error, "owner");
    if (!owner) return false;
    const Rule rule = (!(flags & kFacilityIgnoreOwner) && PrimaryOwner(x, y) == owner) ? Rule::Own : Rule::Host;
    if (!Permit(c, rule, kCatMap, owner, error)) return false;
    if (!SigAddr("build_facility")) { error = "build_facility is unavailable on this PC"; return false; }
    game::DesignInfo di;
    if (!game::ReadDesign(design, di)) { error = Printf("design %u does not exist", design); return false; }
    if (!di.facility) { error = DesignLabel(design) + " is not a facility"; return false; }
    if (di.noBuild) { error = DesignLabel(design) + " cannot be built (NoBuild)"; return false; }
    const uintptr_t rec = DesignRecord(design);
    if (!rec) { error = "the design table is unavailable on this PC"; return false; }

    HexRef ref{};
    if (!HexRefFor(x, y, ref)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
    const bool instant = (flags & kFacilityInstant) != 0;
    const bool ignoreOwner = (flags & kFacilityIgnoreOwner) != 0;
    if (flags & kFacilityWithContainer) {
        const int container = ContainerDesignFor(rec);
        if (container > 0 && container != design && !HexHasDesign(x, y, container)) {
            uintptr_t out = 0;
            uint8_t al = 0;
            if (!CallBuildFacility(ref, owner, container, instant, -1, ignoreOwner, out, al)) { error = "the game faulted building the container"; return false; }
            if (!al) { error = DesignLabel(container) + " (container) was refused by game rules (terrain, hex requirements, one per hex)"; return false; }
        }
    }
    uintptr_t out = 0;
    uint8_t al = 0;
    if (!CallBuildFacility(ref, owner, design, instant, slot, ignoreOwner, out, al)) { error = "the game faulted building the facility"; return false; }
    if (!al) { error = "refused by game rules (terrain, hex requirements, one per hex)"; return false; }
    if (instant && out) {
        // Completes on the next daily tick: strength = max strength while under construction.
        uint32_t bf = 0;
        const uint64_t bfOff = SigOr("unit_off_build_flags", 0x1CC);
        float maxStr = 0.0f;
        if (SafeRead(out + bfOff, bf) && (bf & 2) && SafeRead(out + game::detail::g.off.unitMaxStrength, maxStr) && std::isfinite(maxStr))
            SafeWrite(out + game::detail::g.off.unitStrength, maxStr);
    }
    return true;
}

std::string DescribeBuildFacility(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint16_t design = r.u16();
    const int16_t x = static_cast<int16_t>(r.u16());
    const int16_t y = static_cast<int16_t>(r.u16());
    r.u8();
    const uint8_t flags = r.u8();
    if (!r.done()) return "Place facility (malformed)";
    return Printf("Placed %s for %s at (%d, %d)%s", DesignLabel(design).c_str(), RegionLabel(cvp).c_str(), x, y,
                  (flags & kFacilityInstant) ? ", completes tomorrow" : "");
}

// ================================================================ M7 minimum hex supply (slice enforcer)
// Raw cell loop, SEH guarded (no C++ objects in this frame). Returns the number of cells raised.
uint32_t RaiseSupplyGuarded(uintptr_t cells, uint64_t count, uint64_t stride, uint64_t off, uint8_t level) {
    uint32_t raised = 0;
    __try {
        for (uint64_t i = 0; i < count; ++i) {
            uint8_t* p = reinterpret_cast<uint8_t*>(cells + i * stride + off);
            if (*p < level) {
                *p = level;
                ++raised;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return raised;
    }
    return raised;
}

void MinHexSupplyEnforcer(uint32_t slice) {
    if (slice % 60 != 0) return;
    const uint8_t level = mods::State().global.minHexSupply;
    if (level == 0 || !sigs::Ok("hexcell_off_supply")) return;
    HexRef ref{};
    MapDims m;
    if (!HexRefFor(0, 0, ref) || !PrimaryDims(m)) return;
    const uint64_t stride = game::detail::g.off.cellStride;
    const uint64_t off = SupplyOff();
    if (stride < 8 || off >= stride) return;
    const uint64_t count = static_cast<uint64_t>(m.w) * static_cast<uint64_t>(m.h);
    RaiseSupplyGuarded(ref.cell, count, stride, off, level);   // ref.cell = cell of (0, 0) = cells base
}

// ---------------------------------------------------------------- submit helpers
// Sends one command per chunk of at most kMaxHexesPerEdit hexes (build paths overlap by one hex so the
// link between two chunks is built too). head(w) writes the fields before the hex list.
template <class Head>
bool SendChunked(uint16_t type, const HexList& hexes, bool overlap, Head head, std::string* why) {
    size_t i = 0;
    while (i < hexes.size()) {
        const size_t n = std::min(kMaxHexesPerEdit, hexes.size() - i);
        const HexList part(hexes.begin() + static_cast<std::ptrdiff_t>(i), hexes.begin() + static_cast<std::ptrdiff_t>(i + n));
        if (!CheckHexes(part, why)) return false;
        wire::Writer w;
        head(w);
        WriteHexes(w, part);
        if (!Send(type, w, why)) return false;
        if (i + n >= hexes.size()) break;
        i += overlap ? n - 1 : n;
    }
    return true;
}

bool MapReady(std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().map, "Map editing", why)) return false;
    MapDims m;
    if (!PrimaryDims(m)) { SetWhy(why, "the primary map is not loaded"); return false; }
    return true;
}

bool NonEmpty(const HexList& hexes, std::string* why) {
    if (hexes.empty()) { SetWhy(why, "no hexes selected"); return false; }
    return true;
}

} // namespace

// ================================================================ views (any thread, read only)
int TerrainCount() { return kTerrainCount; }

std::string TerrainName(int terrain) {
    if (terrain >= 0 && terrain < kTerrainCount) return kTerrainNames[terrain];
    return "Terrain " + std::to_string(terrain);
}

std::string RawResourceName(int product) {
    if (product >= 0 && product < kRawResourceCount) return kResourceNames[product];
    return "Resource " + std::to_string(product);
}

uint32_t DecodePopulation(uint16_t stored) {
    uint32_t v = stored & 0xFFFCu;
    if (stored & 2) v <<= 8;
    if (stored & 1) v <<= 4;
    return v;
}

uint16_t EncodePopulation(uint32_t pop) {
    uint32_t v = pop;
    uint32_t e = 0;
    while ((v & 0xFFFF0000u) && e < 3) {
        v >>= 4;
        ++e;
    }
    if (v > 0xFFFFu) v = 0xFFFFu;
    return static_cast<uint16_t>((v & 0xFFFCu) | e);
}

int RoadDesign() { return WmDesign("wm_off_road_design"); }
int RailDesign() { return WmDesign("wm_off_rail_design"); }
int BridgeDesign() { return WmDesign("wm_off_bridge_design"); }

bool ReadHex(int x, int y, HexDetail& out) {
    out = HexDetail{};
    HexRef ref{};
    if (!game::Caps().map || !HexRefFor(x, y, ref)) return false;
    CellBytes c{};
    struct ExtraWords { uint16_t w[4]; } ew{};
    if (!ReadCell(ref, c) || !SafeRead(ref.extra, ew)) return false;
    const uint16_t* extra = ew.w;
    out.valid = true;
    out.x = ref.x;
    out.y = ref.y;
    uint16_t owner = 0, loyalty = 0;
    std::memcpy(&owner, c.b + (game::detail::g.off.cellOwner < 15 ? game::detail::g.off.cellOwner : 0), 2);
    std::memcpy(&loyalty, c.b + 2, 2);
    out.owner = owner;
    out.loyalty = loyalty;
    out.terrain = c.b[6] & 0x1F;
    bool navOk = false;
    out.navigable = TerrainNavigable(out.terrain, &navOk);
    if (!navOk) out.navigable = (kStaticNavMask >> out.terrain) & 1u;
    for (int p = 0; p < kRawResourceCount; ++p) out.resources[p] = static_cast<uint8_t>((extra[1] >> (2 * p)) & 3);
    out.population = DecodePopulation(extra[0]);
    const uint8_t d = c.b[0xD];
    out.road = SlotSegments(d, 0) != 0;
    out.rail = SlotSegments(d, 1) != 0;
    out.roadIncomplete = out.road && (d & IncompleteBit(0));
    out.railIncomplete = out.rail && (d & IncompleteBit(1));
    out.roadDestroyed = out.road && (d & DestroyedBit(0));
    out.railDestroyed = out.rail && (d & DestroyedBit(1));
    out.supply = c.b[SupplyOff()];
    int units = 0;
    const int hx = ref.x, hy = ref.y;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (!u.facility && u.x == hx && u.y == hy) ++units;
        return true;
    });
    out.units = units;
    return true;
}

// ================================================================ submitters (UI thread)
bool PaintTerrain(int terrain, int unitPolicy, const HexList& hexes, std::string* why) {
    if (!MapReady(why) || !NonEmpty(hexes, why)) return false;
    if (terrain < 0 || terrain >= kTerrainCount) { SetWhy(why, Printf("terrain %d is out of range", terrain)); return false; }
    if (unitPolicy != kTerrainRefuseOccupied && unitPolicy != kTerrainDestroyUnits) { SetWhy(why, "unknown unit policy"); return false; }
    if (!TerrainTableReady()) { SetWhy(why, "the terrain table is unavailable (signature terrain_table)"); return false; }
    if (!Need(sigs::Ok("transport_remove"), "Terrain painting", why)) return false;
    if (unitPolicy == kTerrainDestroyUnits && !Need(sigs::Ok("destroy_unit"), "Destroying units", why)) return false;
    if (!CheckAllowed(kCatMap, Rule::Host, 0, why)) return false;
    return SendChunked(kPaintTerrain, hexes, false, [&](wire::Writer& w) { w.u8(static_cast<uint8_t>(terrain)).u8(static_cast<uint8_t>(unitPolicy)); }, why);
}

bool SetHexResource(int product, int level, const HexList& hexes, std::string* why) {
    if (!MapReady(why) || !NonEmpty(hexes, why)) return false;
    if (product < 0 || product >= kRawResourceCount) { SetWhy(why, Printf("raw resource %d is out of range", product)); return false; }
    if (level < 0 || level > 3) { SetWhy(why, "the resource level must be 0 to 3"); return false; }
    if (!CheckAllowed(kCatMap, Rule::Host, 0, why)) return false;
    return SendChunked(kSetHexResource, hexes, false, [&](wire::Writer& w) { w.u8(static_cast<uint8_t>(product)).u8(static_cast<uint8_t>(level)); }, why);
}

bool SetHexPopulation(uint32_t population, const HexList& hexes, std::string* why) {
    if (!MapReady(why) || !NonEmpty(hexes, why)) return false;
    if (population > kMaxPopulation) { SetWhy(why, Printf("at most %s people per hex", FormatNumber(kMaxPopulation).c_str())); return false; }
    if (!CheckAllowed(kCatMap, Rule::Host, 0, why)) return false;
    return SendChunked(kSetHexPopulation, hexes, false, [&](wire::Writer& w) { w.u32(population); }, why);
}

bool SetHexLoyalty(int region, const HexList& hexes, std::string* why) {
    if (!MapReady(why) || !NonEmpty(hexes, why)) return false;
    uint16_t cvp = 0;
    if (region != 0 && !RegionOk(region, cvp, why)) return false;
    if (!CheckAllowed(kCatMap, Rule::Host, region, why)) return false;
    return SendChunked(kSetHexLoyalty, hexes, false, [&](wire::Writer& w) { w.u16(cvp); }, why);
}

// Build ops accept waypoints: consecutive hexes that are not neighbours are joined by the shortest
// straight-ish run of neighbours (so the UI can pass just a start and an end hex).
bool Transport(int op, int region, bool force, const HexList& path, std::string* why) {
    if (!MapReady(why) || !NonEmpty(path, why)) return false;
    if (op < kBuildRoad || op > kTransportRepair) { SetWhy(why, "unknown transport operation"); return false; }
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    HexList hexes;
    if (op <= kBuildRail) {
        if (!Need(sigs::Ok("build_transport"), "Road and rail building", why)) return false;
        if ((op == kBuildRoad ? RoadDesign() : RailDesign()) <= 0) { SetWhy(why, "the road and rail designs are unavailable"); return false; }
        if (!ExpandPath(path, hexes, why)) return false;
        if (hexes.size() < 2) { SetWhy(why, "choose two different hexes for the route"); return false; }
    } else {
        if (op == kTransportRemove && !Need(sigs::Ok("transport_remove"), "Removing roads and rails", why)) return false;
        hexes = path;
    }
    const Rule rule = AllOwnedBy(hexes, region) ? Rule::Own : Rule::Host;
    if (!CheckAllowed(kCatMap, rule, region, why)) return false;
    const uint8_t f = force ? 1 : 0;
    return SendChunked(kTransport, hexes, op <= kBuildRail,
                       [&](wire::Writer& w) { w.u8(static_cast<uint8_t>(op)).u16(cvp).u8(f); }, why);
}

bool BuildFacility(int owner, int design, int x, int y, int slot, uint8_t flags, std::string* why) {
    if (!MapReady(why)) return false;
    if (!Need(sigs::Ok("build_facility"), "Facility placement", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(owner, cvp, why, "owner")) return false;
    if (flags & ~(kFacilityInstant | kFacilityWithContainer | kFacilityIgnoreOwner)) { SetWhy(why, "unknown facility flags"); return false; }
    if (slot < -1 || slot > kMaxFacilitySlot) { SetWhy(why, Printf("slot must be -1 (automatic) to %d", kMaxFacilitySlot)); return false; }
    if (!HexInMap(x, y)) { SetWhy(why, Printf("hex (%d, %d) is outside the map", x, y)); return false; }
    game::DesignInfo di;
    if (design <= 0 || design > 0xFFFF || !game::ReadDesign(design, di)) { SetWhy(why, Printf("design %d does not exist", design)); return false; }
    if (!di.facility) { SetWhy(why, di.name + " is not a facility"); return false; }
    if (di.noBuild) { SetWhy(why, di.name + " cannot be built"); return false; }
    const Rule rule = (!(flags & kFacilityIgnoreOwner) && PrimaryOwner(x, y) == owner) ? Rule::Own : Rule::Host;
    if (!CheckAllowed(kCatMap, rule, owner, why)) return false;
    wire::Writer w;
    w.u16(cvp).u16(static_cast<uint16_t>(design)).pod(static_cast<int16_t>(x)).pod(static_cast<int16_t>(y));
    w.pod(static_cast<int8_t>(slot)).u8(flags);
    return Send(kBuildFacility, w, why);
}

// ================================================================ registration
namespace detail {
void RegisterMapCommands() {
    const sync::CommandType types[] = {
        {kPaintTerrain, "Paint terrain", &ApplyPaintTerrain, &DescribePaintTerrain},
        {kSetHexResource, "Set raw resource", &ApplySetHexResource, &DescribeSetHexResource},
        {kSetHexPopulation, "Set hex population", &ApplySetHexPopulation, &DescribeSetHexPopulation},
        {kSetHexLoyalty, "Set hex loyalty", &ApplySetHexLoyalty, &DescribeSetHexLoyalty},
        {kTransport, "Roads and rails", &ApplyTransport, &DescribeTransport},
        {kBuildFacility, "Place facility", &ApplyBuildFacility, &DescribeBuildFacility},
    };
    for (const auto& t : types) sync::RegisterCommand(t);
    // Slice enforcer order (FEATURES_SPEC section 5): WP5 runs fourth, every 60th slice.
    mods::AddSliceEnforcer(&MinHexSupplyEnforcer);
    SC_INFO(kLog, "Map commands registered (terrain table %s, transport %s, facilities %s, supply floor %s)",
            sigs::Ok("terrain_table") ? "ok" : "missing", sigs::Ok("build_transport") ? "ok" : "missing",
            sigs::Ok("build_facility") ? "ok" : "missing", sigs::Ok("hexcell_off_supply") ? "ok" : "missing");
}
} // namespace detail

} // namespace sc::edits
