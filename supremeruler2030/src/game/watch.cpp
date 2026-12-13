// Desync watchdog sections (registered from edits::Register).
//
// Every hash here must come out bit-identical on every PC that runs the same lockstep simulation, so
// we only hash simulation state: never pointers, heap addresses, UI-only or per-machine values.
//
//   "Countries"     entry i = runtime region index i (1..RegionMaxIndex; entry 0 and inactive regions
//                   hash to a constant). Hash = FNV-1a over the region's CVP id plus the six CPlayer
//                   byte ranges the game's own BuildChecksums (type 3) sums. Snapshot/restore copies
//                   those ranges (addressed by CVP id, so a differing runtime index cannot misdirect).
//                   Heap pointers inside the ranges (char* CVP fields such as worldavail +0x40 and
//                   armsavail +0x48, found by walking the field table for type 4) are masked out of
//                   the hash and never written by restore.
//   "Map ownership" entry y = map row; hash over the owner field of every cell in the row.
//   "Units"         entry i = region index; hash over (id, design, x, y, strength, fuel, supply,
//                   efficiency, experience, morale) of every live unit owned by i, ascending id
//                   (liveness: game::ForEachUnit's dead/bit30/design-0 skip + strength != 0).
//                   Detect + report only.
#include "game/edits.h"
#include "game/game.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace sc::edits::detail {
void RegisterWatchSections();
}

namespace sc::edits::detail {
namespace {

constexpr const char* kLog = "watch";
constexpr uint64_t kRegionSize   = 0x1BDD8;           // CRegion allocation size
constexpr uint64_t kConstEmpty   = 0x9E3779B97F4A7C15ull;  // inactive / out-of-range entries
constexpr uint32_t kMaxRangeLen  = 0x10000;
constexpr int      kMaxMapDim    = 1 << 15;

// One mutex for all sections: the callbacks share the layout caches and scratch buffers, and may be
// reached from the UI thread (Update) as well as the sim thread (PreTick / repair commands).
std::mutex g_mu;

uint64_t SigOr(const char* name, uint64_t def) {
    return sigs::Ok(name) ? sigs::Get(name) : def;
}

template <class T>
uint64_t Mix(uint64_t h, const T& v) { return Fnv1a(&v, sizeof v, h); }

// ================================================================ Countries
struct Span { uint32_t off, len; };          // relative to the start of a range
struct Range {
    uint32_t off = 0, len = 0;
    std::vector<Span> masked;                // pointer bytes inside this range (never hashed / written)
};
constexpr size_t kRanges = 6;
struct CountryLayout {
    std::array<Range, kRanges> ranges;
    bool fromFieldTable = false;             // pointer mask came from the live field table
    bool built = false;
};
CountryLayout g_country;
std::vector<uint8_t> g_buf;                  // reusable read buffer (guarded by g_mu)

void BuildCountryLayout() {
    static const Span kDefaults[kRanges] = {
        {0x1C, 0xD4}, {0xA618, 0x11C}, {0x14AF0, 0x2B4}, {0x14DA4, 0xFDC}, {0x15D80, 0x4630}, {0x14AF0, 0x58}};
    CountryLayout L;
    for (size_t i = 0; i < kRanges; ++i) {
        char on[32], ln[32];
        std::snprintf(on, sizeof on, "chk_range%zu_off", i);
        std::snprintf(ln, sizeof ln, "chk_range%zu_len", i);
        uint64_t off = SigOr(on, kDefaults[i].off);
        uint64_t len = SigOr(ln, kDefaults[i].len);
        if (len == 0 || len > kMaxRangeLen || off + len > kRegionSize) {
            if (!g_country.built)
                SC_WARN(kLog, "Checksum range %zu from sigs (+0x%llX/0x%llX) is implausible; using the v1348 default",
                        i, (unsigned long long)off, (unsigned long long)len);
            off = kDefaults[i].off;
            len = kDefaults[i].len;
        }
        L.ranges[i].off = (uint32_t)off;
        L.ranges[i].len = (uint32_t)len;
    }

    // Pointer fields: every char* (type 4) CVP descriptor, 8 bytes per element.
    std::vector<Span> ptrs;
    for (const game::Field& f : game::Fields("CVP")) {
        if (f.type != 4) continue;
        const uint64_t n = f.count < 1 ? 1 : f.count;
        if (f.offset < kRegionSize) ptrs.push_back({(uint32_t)f.offset, (uint32_t)std::min<uint64_t>(n * 8, kRegionSize)});
    }
    L.fromFieldTable = !ptrs.empty();
    if (ptrs.empty()) ptrs = {{0x40, 8}, {0x48, 8}};   // static analysis of func_4400 (v1348): worldavail, armsavail

    for (Range& r : L.ranges) {
        for (const Span& p : ptrs) {
            const uint64_t a = std::max<uint64_t>(p.off, r.off);
            const uint64_t b = std::min<uint64_t>((uint64_t)p.off + p.len, (uint64_t)r.off + r.len);
            if (a < b) r.masked.push_back({(uint32_t)(a - r.off), (uint32_t)(b - a)});
        }
    }
    L.built = true;
    if (!g_country.built || g_country.fromFieldTable != L.fromFieldTable) {
        size_t m = 0;
        for (const Range& r : L.ranges) m += r.masked.size();
        SC_INFO(kLog, "Countries hash layout: %zu ranges, %zu pointer spans masked (%s)", kRanges, m,
                L.fromFieldTable ? "from field table" : "built-in list");
    }
    g_country = std::move(L);
}

// refresh=true only from CountryCount (once per watchdog round), so every entry of one round is hashed
// with the same layout and the layout (field-table walk + 12 sig lookups) is not rebuilt per entry.
const CountryLayout& Country(bool refresh) {
    if (refresh || !g_country.built) BuildCountryLayout();
    return g_country;
}

void ZeroMasked(const Range& r, uint8_t* p) {
    for (const Span& s : r.masked) std::memset(p + s.off, 0, s.len);
}

bool ActiveIndex(int i) {
    return i > 0 && i <= game::RegionMaxIndex() && game::RegionActive(i) && game::RegionPtr(i) != 0;
}

int CountryCount() {
    if (!game::Caps().read || !game::InGame()) return 0;
    {
        std::lock_guard lk(g_mu);
        Country(true);   // entryCount runs once per watchdog round: refresh the layout here
    }
    return std::clamp(game::RegionMaxIndex(), 0, 1023) + 1;
}

uint64_t CountryHash(int entry) {
    std::lock_guard lk(g_mu);
    if (!ActiveIndex(entry)) return kConstEmpty;
    const CountryLayout& L = Country(false);
    const uintptr_t base = game::RegionPtr(entry);
    const uint16_t cvp = game::RegionCvpId(entry);
    uint64_t h = Mix(Fnv1a(nullptr, 0), cvp);
    for (const Range& r : L.ranges) {
        g_buf.resize(r.len);
        if (!mem::ReadBytes(base + r.off, g_buf.data(), r.len)) {
            h = Mix(h, (uint32_t)0xDEADu);
            continue;
        }
        ZeroMasked(r, g_buf.data());
        h = Fnv1a(g_buf.data(), r.len, h);
    }
    return h;
}

std::string CountryDescribe(int entry) {
    if (entry <= 0 || entry > game::RegionMaxIndex()) return "Country entry " + std::to_string(entry);
    return "Country " + game::RegionName(entry) + " (cvp " + std::to_string(game::RegionCvpId(entry)) + ")";
}

bool CountrySnapshot(int entry, wire::Writer& w) {
    std::lock_guard lk(g_mu);
    if (!ActiveIndex(entry)) return false;
    const CountryLayout& L = Country(false);
    const uintptr_t base = game::RegionPtr(entry);
    const uint16_t cvp = game::RegionCvpId(entry);
    if (cvp == 0) return false;
    w.u16(cvp).u8((uint8_t)kRanges);
    for (const Range& r : L.ranges) {
        g_buf.resize(r.len);
        if (!mem::ReadBytes(base + r.off, g_buf.data(), r.len)) return false;
        ZeroMasked(r, g_buf.data());   // never ship heap pointers
        w.u32(r.off).bytes(g_buf.data(), r.len);
    }
    return true;
}

// Runs inside the repair command, i.e. on the sim thread with the sim lock held (sync applies
// repairs through the same commit path as edits), so writing CPlayer memory directly is safe here.
bool CountryRestore(int entry, wire::Reader& r) {
    std::lock_guard lk(g_mu);
    const CountryLayout& L = Country(false);
    const uint16_t cvp = r.u16();
    const uint8_t n = r.u8();
    if (!r.ok() || n != kRanges) return false;
    std::array<std::vector<uint8_t>, kRanges> data;
    for (size_t i = 0; i < kRanges; ++i) {
        const uint32_t off = r.u32();
        data[i] = r.blob(L.ranges[i].len);
        if (!r.ok() || off != L.ranges[i].off || data[i].size() != L.ranges[i].len) {
            SC_WARN(kLog, "Countries repair: range %zu layout differs from the host's", i);
            return false;
        }
    }
    if (!r.done()) return false;
    const int idx = game::RegionIndexFromCvp(cvp);
    if (!ActiveIndex(idx)) {
        SC_WARN(kLog, "Countries repair: region cvp %u is not active here", (unsigned)cvp);
        return false;
    }
    if (idx != entry) SC_DEBUG(kLog, "Countries repair: cvp %u is index %d here (entry %d)", (unsigned)cvp, idx, entry);
    const uintptr_t base = game::RegionPtr(idx);
    bool ok = true;
    for (size_t i = 0; i < kRanges; ++i) {
        const Range& rg = L.ranges[i];
        // Write the unmasked stretches only: local pointer fields stay untouched.
        std::vector<Span> masks = rg.masked;
        std::sort(masks.begin(), masks.end(), [](const Span& a, const Span& b) { return a.off < b.off; });
        uint32_t pos = 0;
        auto writeTo = [&](uint32_t end) {
            if (end > pos) ok &= mem::WriteBytes(base + rg.off + pos, data[i].data() + pos, end - pos);
        };
        for (const Span& m : masks) {
            writeTo(m.off);
            pos = std::max(pos, m.off + m.len);
        }
        writeTo(rg.len);
    }
    return ok;
}

// ================================================================ Map ownership
struct MapLayout { uint32_t stride = 16, ownerOff = 0; };

MapLayout MapCells() {
    MapLayout m;
    const uint64_t stride = SigOr("cell_stride", 16);
    const uint64_t owner  = SigOr("cell_off_owner", 0);
    if (stride >= 2 && stride <= 256 && owner + 2 <= stride) {
        m.stride = (uint32_t)stride;
        m.ownerOff = (uint32_t)owner;
    }
    return m;
}

bool MapOk(const game::MapInfo& m) {
    return m.cells != 0 && m.width > 0 && m.height > 0 && m.width <= kMaxMapDim && m.height <= kMaxMapDim;
}

int MapCount() {
    if (!game::Caps().map || !game::InGame()) return 0;
    const game::MapInfo m = game::Map();
    return MapOk(m) ? m.height : 0;
}

// Owner (u16 region index) of every cell of row y; cells are row-major (index = y * width + x).
// Region indices are assigned deterministically from CVP ids (func_BFB070), so they are comparable
// across PCs; the Countries section covers the index <-> CVP mapping itself.
bool ReadRowOwners(const game::MapInfo& m, int y, std::vector<uint16_t>& owners) {
    if (!MapOk(m) || y < 0 || y >= m.height) return false;
    const MapLayout L = MapCells();
    const size_t rowBytes = (size_t)m.width * L.stride;
    g_buf.resize(rowBytes);
    if (!mem::ReadBytes(m.cells + (uintptr_t)y * rowBytes, g_buf.data(), rowBytes)) return false;
    owners.resize((size_t)m.width);
    for (int x = 0; x < m.width; ++x)
        std::memcpy(&owners[(size_t)x], g_buf.data() + (size_t)x * L.stride + L.ownerOff, sizeof(uint16_t));
    return true;
}

std::vector<uint16_t> g_owners;

uint64_t MapHash(int y) {
    std::lock_guard lk(g_mu);
    const game::MapInfo m = game::Map();
    if (!ReadRowOwners(m, y, g_owners)) return kConstEmpty;
    const uint64_t h = Mix(Fnv1a(nullptr, 0), (uint32_t)m.width);
    return Fnv1a(g_owners.data(), g_owners.size() * sizeof(uint16_t), h);
}

std::string MapDescribe(int y) { return "Map row " + std::to_string(y); }

bool MapSnapshot(int y, wire::Writer& w) {
    std::lock_guard lk(g_mu);
    const game::MapInfo m = game::Map();
    if (!ReadRowOwners(m, y, g_owners)) return false;
    w.u32((uint32_t)m.width).u32((uint32_t)y).bytes(g_owners.data(), g_owners.size() * sizeof(uint16_t));
    return true;
}

// Repair command context: sim thread, sim lock held. Owners are written directly into the cells.
// This is applied identically on every PC that needs it. Derived per-region data (hex counts, supply
// zones) is NOT recalculated here - World::Recalc is expensive and a repair batch may touch many
// rows; the game refreshes that data during its own daily processing.
bool MapRestore(int y, wire::Reader& r) {
    std::lock_guard lk(g_mu);
    const uint32_t width = r.u32();
    const uint32_t row = r.u32();
    const game::MapInfo m = game::Map();
    if (!r.ok() || !MapOk(m) || width != (uint32_t)m.width || row != (uint32_t)y || y < 0 || y >= m.height) return false;
    const std::vector<uint8_t> blob = r.blob((size_t)width * sizeof(uint16_t));
    if (!r.done() || blob.size() != (size_t)width * sizeof(uint16_t)) return false;
    const int maxIdx = game::RegionMaxIndex();
    std::vector<uint16_t> want((size_t)width);
    std::memcpy(want.data(), blob.data(), blob.size());
    for (uint16_t o : want)
        if ((int)o > maxIdx) return false;   // validate the whole row before writing anything
    if (!ReadRowOwners(m, y, g_owners)) return false;
    const MapLayout L = MapCells();
    const uintptr_t rowBase = m.cells + (uintptr_t)y * width * L.stride;
    bool ok = true;
    for (uint32_t x = 0; x < width; ++x)
        if (g_owners[x] != want[x]) ok &= mem::Write(rowBase + (uintptr_t)x * L.stride + L.ownerOff, want[x]);
    return ok;
}

// ================================================================ Units
// No snapshot/restore: unit identity comes from a shared id counter and creation order, and units
// live on linked lists (global + per hex) with heap-allocated state; copying bytes cannot recreate a
// missing unit or remove an extra one. Divergences are reported so the host can save + reload.
#pragma pack(push, 1)
struct PackedUnit {   // explicit, padding-free layout so the hashed bytes are fully defined
    uint32_t id;
    uint16_t design;
    int16_t  x, y;
    uint16_t pad;
    float    strength, fuel, supply, efficiency, experience, morale;
};
#pragma pack(pop)
static_assert(sizeof(PackedUnit) == 36, "PackedUnit must be padding-free");

struct UnitRec { uint16_t owner; PackedUnit u; };

struct UnitCache {
    bool valid = false;
    uint32_t slice = 0;
    double builtAt = 0;
    std::vector<uint64_t> hash;   // per region index
} g_units;

void BuildUnitCache(int maxIdx) {
    std::vector<UnitRec> recs;
    recs.reserve((size_t)std::max(game::UnitCount(), 0) + 16);
    game::ForEachUnit([&](const game::UnitInfo& u) {
        // Same liveness filter as the game's own unit checksum (BuildChecksums type 2). ForEachUnit
        // already skips +0xF4 bit 15 (dead), bit 30 and design 0 while it holds the unit-list lock;
        // the callback runs on a snapshot AFTER the lock is released, so u.ptr must not be read here
        // (the unit may be freed/reused by then -> racy, PC-dependent hash). Only strength 0 remains.
        if (u.design == 0 || u.strength == 0.0f) return true;
        if ((int)u.owner > maxIdx) return true;
        UnitRec r{};
        r.owner = u.owner;
        r.u.id = u.id;
        r.u.design = u.design;
        r.u.x = u.x;
        r.u.y = u.y;
        r.u.strength = u.strength;
        r.u.fuel = u.fuel;
        r.u.supply = u.supply;
        r.u.efficiency = u.efficiency;
        r.u.experience = u.experience;
        r.u.morale = u.morale;
        recs.push_back(r);
        return true;
    });
    std::sort(recs.begin(), recs.end(), [](const UnitRec& a, const UnitRec& b) {
        return a.owner != b.owner ? a.owner < b.owner : a.u.id < b.u.id;
    });
    g_units.hash.assign((size_t)maxIdx + 1, Fnv1a(nullptr, 0));
    std::vector<uint32_t> counts((size_t)maxIdx + 1, 0);
    for (const UnitRec& r : recs) {
        uint64_t& h = g_units.hash[r.owner];
        h = Fnv1a(&r.u, sizeof r.u, h);
        ++counts[r.owner];
    }
    for (size_t i = 0; i <= (size_t)maxIdx; ++i) g_units.hash[i] = Mix(g_units.hash[i], counts[i]);
    g_units.valid = true;
    g_units.slice = game::Slice();
    g_units.builtAt = NowSeconds();
}

int UnitsCount() {
    if (!game::Caps().units || !game::InGame()) return 0;
    return std::clamp(game::RegionMaxIndex(), 0, 1023) + 1;
}

uint64_t UnitsHash(int entry) {
    std::lock_guard lk(g_mu);
    const int maxIdx = std::clamp(game::RegionMaxIndex(), 0, 1023);
    if (entry < 0 || entry > maxIdx) return kConstEmpty;
    // One unit-list walk per watchdog round: the sync engine hashes entries 0..n-1 in order at one
    // simulation point, so entry 0 starts a round. Slice/age checks guard against stale reuse
    // (e.g. two rounds at the same paused slice with an edit in between still rebuild at entry 0).
    if (entry == 0 || !g_units.valid || g_units.slice != game::Slice() || g_units.hash.size() != (size_t)maxIdx + 1 ||
        NowSeconds() - g_units.builtAt > 0.5)
        BuildUnitCache(maxIdx);
    return g_units.hash[(size_t)entry];
}

std::string UnitsDescribe(int entry) {
    if (entry <= 0 || entry > game::RegionMaxIndex()) return "Units of region entry " + std::to_string(entry);
    return "Units of " + game::RegionName(entry);
}

} // namespace

void RegisterWatchSections() {
    static bool done = false;
    if (done) return;
    done = true;

    sync::HashSection countries;
    countries.name = "Countries";
    countries.entryCount = &CountryCount;
    countries.hashEntry = &CountryHash;
    countries.describe = &CountryDescribe;
    countries.snapshot = &CountrySnapshot;
    countries.restore = &CountryRestore;
    sync::RegisterHashSection(std::move(countries));

    sync::HashSection map;
    map.name = "Map ownership";
    map.entryCount = &MapCount;
    map.hashEntry = &MapHash;
    map.describe = &MapDescribe;
    map.snapshot = &MapSnapshot;
    map.restore = &MapRestore;
    sync::RegisterHashSection(std::move(map));

    sync::HashSection units;
    units.name = "Units";
    units.entryCount = &UnitsCount;
    units.hashEntry = &UnitsHash;
    units.describe = &UnitsDescribe;
    // no snapshot/restore: detect + report only (see above)
    sync::RegisterHashSection(std::move(units));

    const game::Capability& caps = game::Caps();
    SC_INFO(kLog, "Watchdog sections registered: Countries%s, Map ownership%s, Units%s",
            caps.read ? "" : " (inactive: no read)", caps.map ? "" : " (inactive: no map)",
            caps.units ? "" : " (inactive: no units)");
}

} // namespace sc::edits::detail
