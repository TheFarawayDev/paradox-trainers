// Harness stubs for the Map area of edits.h (FEATURES_SPEC 2.6): hex details, terrain and resource
// names, population coding, transport designs and the map submitters. WP5 owns this file.
#include "game/edits.h"
#include "game/game.h"
#include "stubs_common.h"

#include <algorithm>
#include <cmath>

using namespace harness::fake;

namespace sc::edits {

int TerrainCount() { return 32; }
// Same names and order as edits_map.cpp (DEFAULT.TERX rows; 12, 13, 14, 28, 29, 30 are water).
std::string TerrainName(int terrain) {
    static const char* const k[32] = {
        "Plains", "Rough", "Light forest", "Dense forest", "Jungle", "Swamp", "Semi-desert", "Rough desert",
        "Low mountains", "Tundra", "Coast", "Narrow river", "Wide river", "Lake", "Ocean", "Impassable",
        "Hills", "Rough hills", "Light forest hills", "Dense forest hills", "Jungle hills", "Swamp hills",
        "Semi-desert hills", "Rough desert hills", "Mountains", "Tundra hills", "Coast hills", "Narrow river (hills)",
        "Wide river (hills)", "Lake (hills)", "Space", "Oort cloud",
    };
    return terrain >= 0 && terrain < 32 ? k[terrain] : "Terrain " + std::to_string(terrain);
}
std::string RawResourceName(int product) {
    static const char* const k[kRawResourceCount] = {"Agriculture", "Rubber", "Timber", "Petroleum", "Coal", "Metal ore",
                                                     "Uranium", "Electric power"};
    return product >= 0 && product < kRawResourceCount ? k[product] : "Resource " + std::to_string(product);
}
// The game's coding (same as edits_map.cpp): 14-bit mantissa (low 2 bits cleared) and a 2-bit shift code.
uint32_t DecodePopulation(uint16_t stored) {
    uint32_t v = stored & 0xFFFCu;
    if (stored & 2) v <<= 8;
    if (stored & 1) v <<= 4;
    return v;
}
uint16_t EncodePopulation(uint32_t pop) {
    uint32_t v = pop, e = 0;
    while ((v & 0xFFFF0000u) && e < 3) {
        v >>= 4;
        ++e;
    }
    if (v > 0xFFFFu) v = 0xFFFFu;
    return static_cast<uint16_t>((v & 0xFFFCu) | e);
}
int RoadDesign() { return 501; }
int RailDesign() { return 502; }
int BridgeDesign() { return 503; }

bool ReadHex(int x, int y, HexDetail& out) {
    if (x < 0 || y < 0 || x >= kMapW || y >= kMapH) return false;
    const uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
    out = HexDetail{};
    out.valid = true;
    out.x = x;
    out.y = y;
    out.owner = game::HexOwner(x, y);
    out.loyalty = out.owner && Hash(ux, uy, 500) % 7 == 0 ? (out.owner % (CountryCount() - 1)) + 1 : out.owner;
    static const int kLand[] = {0, 1, 2, 3, 6, 9, 10, 16, 17, 18, 24};
    out.terrain = out.owner ? kLand[Hash(ux, uy, 501) % (sizeof(kLand) / sizeof(kLand[0]))] : 14;
    out.navigable = !out.owner;
    for (int i = 0; i < kRawResourceCount; ++i)
        out.resources[i] = out.owner ? static_cast<uint8_t>(Hash(ux * 7919u + uy, 510 + static_cast<uint32_t>(i)) % 4) : 0;
    out.population = out.owner ? DecodePopulation(EncodePopulation(200 + Hash(ux, uy, 502) % 250000)) : 0;
    out.road = out.owner && Hash(ux, uy, 503) % 3 == 0;
    out.rail = out.owner && Hash(ux, uy, 504) % 5 == 0;
    out.roadIncomplete = out.road && Hash(ux, uy, 505) % 9 == 0;
    out.railDestroyed = out.rail && Hash(ux, uy, 506) % 11 == 0;
    out.supply = static_cast<uint8_t>(out.owner ? Hash(ux, uy, 507) % 6 : 0);
    int units = 0;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        units += (u.x == x && u.y == y) ? 1 : 0;
        return true;
    });
    out.units = units;
    return true;
}

bool PaintTerrain(int terrain, int unitPolicy, const HexList& hexes, std::string*) {
    RecordEdit("PaintTerrain %d policy %d n=%zu", terrain, unitPolicy, hexes.size());
    return true;
}
bool SetHexResource(int product, int level, const HexList& hexes, std::string*) {
    RecordEdit("SetHexResource %d = %d n=%zu", product, level, hexes.size());
    return true;
}
bool SetHexPopulation(uint32_t population, const HexList& hexes, std::string*) {
    RecordEdit("SetHexPopulation %u n=%zu", population, hexes.size());
    return true;
}
bool SetHexLoyalty(int region, const HexList& hexes, std::string*) { RecordEdit("SetHexLoyalty %d n=%zu", region, hexes.size()); return true; }
bool Transport(int op, int region, bool force, const HexList& path, std::string*) {
    RecordEdit("Transport op %d region %d force %d n=%zu", op, region, force ? 1 : 0, path.size());
    return true;
}
bool BuildFacility(int owner, int design, int x, int y, int slot, uint8_t flags, std::string*) {
    RecordEdit("BuildFacility %d design %d at %d,%d slot %d flags 0x%X", owner, design, x, y, slot, flags);
    return true;
}
} // namespace sc::edits
