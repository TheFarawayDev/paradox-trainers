// Fake game / net / overlay layer for the offscreen UI harness (tools/uiharness).
// Implements every symbol the real src/ui/*.cpp files need from sc::game, sc::edits, sc::sync,
// sc::sync::detail, sc::steam and sc::overlay, with deterministic, realistic data so every page renders
// populated: an in-game 1914 scenario (game 12.1.1376), ~44 countries, ~300 units, a blocky world map,
// a tech tree, field tables, and a multiplayer session that can be switched between Solo and Host.
// The real core (log, config, sigs, memory, util) is linked unchanged.
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "net/sync.h"
#include "net/sync_detail.h"
#include "net/steam.h"
#include "render/overlay.h"
#include "game/mods.h"
#include "stubs_common.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// ------------------------------------------------------------------ harness controls
namespace harness {
enum class Mp { Solo, Host, HostClean };
Mp    g_mp = Mp::Solo;
bool  g_menu = true;
float g_dpi = 1.0f;
int   g_toggleKey = VK_INSERT;
std::vector<std::string> g_editLog;   // every edit the UI requested (for debugging the harness)

void SetMp(Mp m) { g_mp = m; }
void SetDpi(float s) { g_dpi = s; }
} // namespace harness

namespace harness::fake {
using harness::g_mp;
bool Host() { return g_mp != harness::Mp::Solo; }

uint32_t Hash(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u ^ (c + 0x165667B1u) * 0xC2B2AE3Du;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}
double Unit01(uint32_t a, uint32_t b, uint32_t c) { return (Hash(a, b, c) & 0xFFFFFF) / double(0x1000000); }

// ------------------------------------------------------------------ countries
struct Seed { float lon, lat, r; };
struct Country {
    const char* name;
    int         master;   // runtime index of the master (0 = independent)
    double      treasury, gdp;
    float       civ, mil;
    std::vector<Seed> seeds;
};

constexpr int kMaxIndex = 48;   // indices 45..48 are inactive slots (kPlayer 1, kSelected 21 Aden: stubs_common.h)
constexpr uint64_t kLocalId = 76561198004213377ull;

const std::vector<Country>& Countries() {
    static const std::vector<Country> c = {
        {"(unused)", 0, 0, 0, 0, 0, {}},
        {"United States", 0, 10.76e9, 33.68e9, 0.43f, 0.56f, {{-98, 40, 15}, {-85, 36, 11}, {-115, 42, 11}, {-150, 64, 7}}},
        {"Canada", 8, 1.92e9, 4.10e9, 0.61f, 0.52f, {{-105, 57, 14}, {-80, 54, 12}, {-125, 60, 10}, {-70, 50, 7}}},
        {"Mexico", 0, 0.38e9, 1.65e9, 0.29f, 0.47f, {{-102, 24, 9}}},
        {"Brazil", 0, 0.84e9, 2.87e9, 0.52f, 0.49f, {{-52, -10, 14}, {-62, -5, 10}, {-45, -18, 8}}},
        {"Argentina", 0, 1.21e9, 2.95e9, 0.58f, 0.61f, {{-64, -36, 9}, {-68, -46, 7}}},
        {"Colombia", 0, 0.11e9, 0.48e9, 0.44f, 0.39f, {{-73, 4, 6}}},
        {"Peru", 0, -0.07e9, 0.41e9, 0.36f, 0.42f, {{-75, -10, 7}}},
        {"United Kingdom", 0, 14.32e9, 27.90e9, 0.64f, 0.71f, {{-2, 54, 4}}},
        {"France", 0, 9.88e9, 21.40e9, 0.57f, 0.66f, {{2, 46.5f, 5}}},
        {"German Empire", 0, 12.05e9, 29.75e9, 0.62f, 0.83f, {{11, 51, 5.5f}}},
        {"Austria-Hungary", 0, 3.40e9, 11.20e9, 0.38f, 0.58f, {{18, 47.5f, 5}}},
        {"Russian Empire", 0, 6.71e9, 24.60e9, 0.31f, 0.45f, {{40, 56, 12}, {65, 58, 14}, {95, 62, 15}, {125, 62, 14}, {155, 64, 10}, {70, 45, 8}}},
        {"Ottoman Empire", 0, -0.92e9, 3.10e9, 0.27f, 0.51f, {{34, 39, 6}, {44, 33, 5}}},
        {"Italy", 0, 2.85e9, 9.70e9, 0.49f, 0.55f, {{12.5f, 43, 3.5f}}},
        {"Spain", 0, 0.97e9, 4.85e9, 0.41f, 0.44f, {{-4, 40, 4.5f}}},
        {"Sweden", 0, 1.33e9, 2.60e9, 0.72f, 0.63f, {{16, 62, 5}}},
        {"Persia", 0, -0.21e9, 0.92e9, 0.33f, 0.37f, {{53, 32, 7}}},
        {"Republic of China", 0, 0.45e9, 9.10e9, 0.22f, 0.31f, {{105, 32, 11}, {115, 27, 7}, {88, 38, 9}}},
        {"Empire of Japan", 0, 2.10e9, 5.40e9, 0.66f, 0.79f, {{138, 36.5f, 3.5f}, {142, 43, 2}}},
        {"British Raj", 8, 1.75e9, 8.30e9, 0.35f, 0.48f, {{78, 22, 9}, {76, 29, 6}}},
        {"Aden Protectorate", 8, 0.02e9, 0.06e9, 0.47f, 0.40f, {{46, 14.5f, 3}}},
        {"Antigua & Barbuda", 8, 0.004e9, 0.012e9, 0.69f, 0.55f, {{-61.8f, 17.1f, 1.4f}}},
        {"Democratic Republic of the Congo", 0, 0.09e9, 0.33e9, 0.19f, 0.26f, {{23, -3, 9}}},
        {"Sultanate of Egypt", 8, 0.31e9, 1.12e9, 0.39f, 0.45f, {{30, 27, 5}}},
        {"Ethiopia", 0, 0.05e9, 0.21e9, 0.54f, 0.62f, {{40, 9, 6}}},
        {"Union of South Africa", 8, 0.88e9, 1.60e9, 0.51f, 0.57f, {{25, -29, 7}}},
        {"Australia", 8, 1.40e9, 2.40e9, 0.68f, 0.60f, {{134, -25, 12}, {145, -32, 7}, {122, -20, 7}}},
        {"Siam", 0, 0.12e9, 0.40e9, 0.58f, 0.50f, {{101, 15, 4.5f}}},
        {"Dutch East Indies", 0, 0.66e9, 1.85e9, 0.42f, 0.38f, {{102, 0, 4}, {114, -1, 4}, {121, -3, 3}, {138, -4, 4}}},
        {"Morocco", 9, -0.03e9, 0.28e9, 0.24f, 0.33f, {{-6, 32, 4.5f}}},
        {"Algeria", 9, 0.08e9, 0.52e9, 0.30f, 0.41f, {{3, 28, 7}}},
        {"Norway", 0, 0.73e9, 1.05e9, 0.74f, 0.58f, {{9, 61, 4}}},
        {"Portugal", 0, -0.12e9, 0.71e9, 0.37f, 0.35f, {{-8, 39.5f, 2}}},
        {"Greece", 0, 0.06e9, 0.44e9, 0.46f, 0.52f, {{22, 39.5f, 2.5f}}},
        {"Kingdom of Serbia", 0, -0.04e9, 0.29e9, 0.63f, 0.77f, {{21, 44, 2.5f}}},
        {"Romania", 0, 0.19e9, 0.86e9, 0.40f, 0.49f, {{25, 46, 3}}},
        {"Chile", 0, 0.42e9, 0.96e9, 0.55f, 0.59f, {{-71, -30, 4}, {-72, -42, 4}}},
        {"Venezuela", 0, 0.07e9, 0.35e9, 0.33f, 0.41f, {{-66, 7, 5}}},
        {"Cuba", 1, 0.15e9, 0.38e9, 0.48f, 0.44f, {{-79, 21.7f, 2.2f}}},
        {"New Zealand", 8, 0.36e9, 0.61e9, 0.71f, 0.62f, {{173, -41, 3}}},
        {"Mongolia", 0, 0.01e9, 0.05e9, 0.42f, 0.53f, {{103, 47, 7}}},
        {"Emirate of Nejd and Hasa", 0, 0.03e9, 0.09e9, 0.57f, 0.66f, {{45, 24, 6}}},
        {"Afghanistan", 0, 0.02e9, 0.13e9, 0.35f, 0.58f, {{66, 34, 4}}},
        {"Liberia", 1, 0.004e9, 0.02e9, 0.38f, 0.29f, {{-9.4f, 6.4f, 2.5f}}},
    };
    return c;
}
int CountryCount() { return static_cast<int>(Countries().size()); }   // valid active indices 1..count-1
bool Active(int i) { return i >= 1 && i < CountryCount(); }

// Fake record pointers: region i lives at kRegionBase + i * kRegionStride.
constexpr uintptr_t kRegionBase = 0x000001F4A2C00000ull;
constexpr uintptr_t kRegionStride = 0x1A3B8;
int RegionFromPtr(uintptr_t p) {
    if (p < kRegionBase) return 0;
    const uintptr_t d = p - kRegionBase;
    if (d % kRegionStride) return 0;
    return static_cast<int>(d / kRegionStride);
}

// ------------------------------------------------------------------ map
struct WorldMap {
    std::vector<uint16_t> owner;
};
const WorldMap& World() {
    static WorldMap m = [] {
        WorldMap w;
        w.owner.assign(static_cast<size_t>(kMapW * kMapH), 0);
        const auto& cs = Countries();
        for (int y = 0; y < kMapH; ++y) {
            const float lat = 80.0f - (y + 0.5f) * (140.0f / kMapH);
            for (int x = 0; x < kMapW; ++x) {
                const float lon = -180.0f + (x + 0.5f) * (360.0f / kMapW);
                // Blocky coastline: jitter the distance per 6x6 hex block.
                const float jitter = 0.78f + 0.44f * static_cast<float>(Unit01(static_cast<uint32_t>(x / 6), static_cast<uint32_t>(y / 6), 7));
                float best = 1.0f;
                int bestOwner = 0;
                for (int i = 1; i < static_cast<int>(cs.size()); ++i) {
                    for (const Seed& s : cs[static_cast<size_t>(i)].seeds) {
                        float dx = std::fabs(lon - s.lon);
                        if (dx > 180.0f) dx = 360.0f - dx;
                        dx *= std::cos(lat * 3.14159265f / 180.0f) * 0.75f + 0.25f;
                        const float dy = lat - s.lat;
                        const float d = std::sqrt(dx * dx + dy * dy) / s.r * jitter;
                        if (d < best) {
                            best = d;
                            bestOwner = i;
                        }
                    }
                }
                w.owner[static_cast<size_t>(y * kMapW + x)] = static_cast<uint16_t>(bestOwner);
            }
        }
        return w;
    }();
    return m;
}

// ------------------------------------------------------------------ designs, units
using Design = FakeDesign;
const std::vector<Design>& Designs() {
    static const std::vector<Design> d = [] {
        const char* combat[] = {
            "Infantry Division (1914)", "Reserve Infantry Brigade", "Mountain Infantry Regiment", "Light Cavalry Brigade",
            "Cossack Cavalry Division", "Field Artillery Regiment 75mm", "Heavy Howitzer Battery 150mm", "Siege Mortar 305mm",
            "Machine Gun Company", "Armoured Car Squadron", "Engineer Battalion", "Signals Company", "Railway Gun Battery",
            "Bicycle Infantry Company", "Colonial Rifles Battalion", "Marine Infantry Regiment", "Garrison Brigade",
            "Dreadnought Battleship", "Super-Dreadnought (Orion class)", "Battlecruiser", "Pre-Dreadnought Battleship",
            "Armoured Cruiser", "Protected Cruiser", "Light Cruiser (Town class)", "Torpedo Boat Destroyer",
            "Coastal Submarine", "Ocean-Going Submarine", "Minelayer", "Gunboat", "Troop Transport", "Collier",
            "Reconnaissance Biplane", "Fighter Scout (Nieuport 11)", "Bomber Biplane", "Seaplane", "Observation Balloon",
            "Zeppelin Airship", "Supply Column (Horse)", "Motor Transport Company", "Hospital Train",
        };
        const char* fac[] = {"Air Field", "Naval Base", "Coastal Fortress", "Munitions Factory", "Rail Depot", "Supply Depot",
                             "Fortified Line", "Radio Station"};
        std::vector<Design> out;
        int id = 3;
        int k = 0;
        for (const char* n : combat) {
            // list order: 17 land, 14 naval, 6 air, 3 land support
            const uint8_t branch = k < 17 ? 0 : k < 31 ? 2 : k < 37 ? 1 : 0;
            // classes follow class_branch_table: 0..6 land, 9..14 air (8 = missile), 15..20 naval, 21 facility, 27 land
            const uint8_t cls = static_cast<uint8_t>(branch == 0 ? (k < 17 ? k % 7 : 27) : branch == 2 ? 15 + (k - 17) % 6 : 9 + (k - 31) % 6);
            out.push_back({id, n, false, 6.0f + static_cast<float>(Hash(static_cast<uint32_t>(id)) % 9), branch, cls});
            id += 2 + static_cast<int>(Hash(static_cast<uint32_t>(id), 1) % 9);
            ++k;
        }
        for (const char* n : fac) {
            out.push_back({id, n, true, 10.0f, 3, 21});
            id += 3 + static_cast<int>(Hash(static_cast<uint32_t>(id), 2) % 7);
        }
        return out;
    }();
    return d;
}
const std::vector<FakeDesign>& DesignList() { return Designs(); }
const Design* FindDesign(int id) {
    for (const Design& d : Designs())
        if (d.id == id) return &d;
    return nullptr;
}

const std::vector<sc::game::UnitInfo>& Units() {
    static const std::vector<sc::game::UnitInfo> u = [] {
        std::vector<sc::game::UnitInfo> out;
        const auto& cs = Countries();
        const auto& ds = Designs();
        size_t combatN = 0;
        for (const Design& d : ds) combatN += d.facility ? 0 : 1;
        for (uint32_t i = 0; i < 312; ++i) {
            sc::game::UnitInfo x{};
            // ~70 units for the player, the rest spread over everyone else.
            int owner = i < 70 ? kPlayer : 1 + static_cast<int>(Hash(i, 3) % static_cast<uint32_t>(cs.size() - 1));
            const bool facility = (i % 13) == 5;
            const Design& d = facility ? ds[combatN + Hash(i, 4) % (ds.size() - combatN)] : ds[Hash(i, 5) % combatN];
            const Seed& s = cs[static_cast<size_t>(owner)].seeds.front();
            const float lon = s.lon + (static_cast<float>(Unit01(i, 6)) - 0.5f) * s.r;
            const float lat = s.lat + (static_cast<float>(Unit01(i, 7)) - 0.5f) * s.r;
            x.ptr = 0x000001F4C8000000ull + i * 0x3A0;
            x.id = 100200 + i * 7 + Hash(i, 8) % 5;
            x.design = static_cast<uint16_t>(d.id);
            x.owner = static_cast<uint16_t>(owner);
            x.x = static_cast<int16_t>(std::clamp(static_cast<int>((lon + 180.0f) / 360.0f * kMapW), 0, kMapW - 1));
            x.y = static_cast<int16_t>(std::clamp(static_cast<int>((80.0f - lat) / 140.0f * kMapH), 0, kMapH - 1));
            x.maxStrength = d.maxStr;
            const double dmg = Unit01(i, 9);
            x.strength = dmg < 0.30 ? d.maxStr * static_cast<float>(0.15 + Unit01(i, 10) * 0.7) : d.maxStr;
            x.fuel = facility ? 0.0f : static_cast<float>(i % 17 == 0 ? 0.0 : 40.0 + Unit01(i, 11) * 260.0);
            x.supply = static_cast<float>(i % 23 == 0 ? 0.0 : 20.0 + Unit01(i, 12) * 480.0);
            x.efficiency = static_cast<float>(0.55 + Unit01(i, 13) * 0.45);
            x.experience = static_cast<float>(Unit01(i, 14) * 2.5);
            x.morale = static_cast<float>(i % 11 == 0 ? 0.25 + Unit01(i, 15) * 0.1 : 0.6 + Unit01(i, 15) * 0.4);
            x.facility = facility;
            x.branch = d.branch;
            x.cls = d.cls;
            x.aicat = d.branch;
            x.reserve = !facility && i % 19 == 3;
            x.building = !facility && i % 29 == 7;
            x.inTransport = !facility && d.branch == 0 && i % 31 == 11;
            x.category = sc::game::ClassifyUnit(facility, d.cls, d.branch);
            out.push_back(x);
        }
        return out;
    }();
    return u;
}

// ------------------------------------------------------------------ tech
constexpr int kTechCount = 300;
const std::vector<std::string>& TechNames() {
    static const std::vector<std::string> t = [] {
        const char* base[] = {
            "Bolt-Action Rifles", "Smokeless Powder", "Maxim Machine Gun", "Light Machine Gun", "Quick-Firing Field Gun",
            "Recoil Mechanism", "Indirect Fire Doctrine", "Heavy Howitzers", "Trench Mortars", "Hand Grenades",
            "Poison Gas", "Gas Masks", "Flamethrowers", "Barbed Wire", "Concrete Fortifications", "Steel Helmets",
            "Field Telephones", "Wireless Telegraphy", "Cryptanalysis", "Aerial Photography", "Powered Flight",
            "Aero Engines", "Synchronised Machine Gun", "Strategic Bombing", "Airships", "Seaplane Tenders",
            "All-Big-Gun Battleship", "Steam Turbines", "Oil-Fired Boilers", "Director Fire Control", "Torpedo Gyroscope",
            "Diesel-Electric Submarines", "Naval Mines", "Hydrophones", "Depth Charges", "Convoy Doctrine",
            "Internal Combustion Engine", "Motor Lorries", "Caterpillar Tracks", "Armoured Cars", "Landships",
            "Railway Logistics", "Standard Gauge Network", "Electrification", "Hydroelectric Dams", "Coal Gasification",
            "Haber-Bosch Process", "Synthetic Nitrates", "Mechanised Agriculture", "Refrigeration", "Canned Rations",
            "Field Hospitals", "Antiseptic Surgery", "Blood Transfusion", "X-Ray Imaging", "Public Sanitation",
            "Mass Production", "Assembly Line", "Machine Tools", "Interchangeable Parts", "Open-Hearth Steel",
            "Aluminium Smelting", "Rubber Vulcanisation", "Petroleum Refining", "Thermal Cracking", "Oil Pipelines",
            "Central Banking", "Income Tax", "War Bonds", "Conscription Act", "Military Staff College", "Mobilisation Plans",
            "Propaganda Ministry", "Mass Newspapers", "Universal Schooling", "Technical Universities", "Patent Office",
        };
        std::vector<std::string> out(kTechCount);
        size_t n = 0;
        const char* tiers[] = {"", " II", " III"};
        for (int id = 0; id < kTechCount; ++id) {
            if (Hash(static_cast<uint32_t>(id), 21) % 7 == 0) {
                out[static_cast<size_t>(id)] = "Tech " + std::to_string(id);   // unused slot (fallback name)
                continue;
            }
            const size_t b = n % (sizeof(base) / sizeof(base[0]));
            const size_t tier = n / (sizeof(base) / sizeof(base[0]));
            out[static_cast<size_t>(id)] = std::string(base[b]) + (tier < 3 ? tiers[tier] : " IV");
            ++n;
        }
        return out;
    }();
    return t;
}

// ------------------------------------------------------------------ fields
struct FieldTable {
    std::vector<std::string> sections;
    std::vector<std::vector<sc::game::Field>> fields;
};
const FieldTable& Tables() {
    static const FieldTable t = [] {
        FieldTable ft;
        struct Def { const char* name; int type; };
        auto add = [&](const char* section, std::initializer_list<Def> defs, uint64_t start) {
            ft.sections.emplace_back(section);
            std::vector<sc::game::Field> v;
            uint64_t off = start;
            int i = 0;
            for (const Def& d : defs) {
                sc::game::Field f;
                f.section = section;
                f.name = d.name;
                f.rawName = (i % 5 == 1) ? std::string(d.name) + ":" : std::string(d.name);
                f.type = d.type;
                f.offset = off;
                f.mask = d.type == 8 ? (1u << (i % 8)) : 0;
                f.count = (std::strstr(d.name, "stock") || std::strstr(d.name, "relations")) ? 11 : 1;
                const uint64_t size = d.type == 10 || d.type == 4 ? 8 : d.type == 5 || d.type == 9 || d.type == 8 ? 1 : d.type == 6 || d.type == 7 ? 2 : 4;
                if (d.type != 8 || (i % 8) == 7) off += size * f.count;
                off = (off + (size - 1)) & ~(size - 1);
                v.push_back(std::move(f));
                ++i;
            }
            ft.fields.push_back(std::move(v));
        };
        add("CVP",
            {{"regionname", 4}, {"treasury", 10}, {"gdpc", 3}, {"civapproval", 3}, {"milapproval", 3}, {"loyalty", 3},
             {"defcon", 5}, {"techlevel", 3}, {"inflation", 3}, {"unemployment", 3}, {"nationaldebtgdp", 3},
             {"creditrating", 3}, {"literacy", 3}, {"worldintegrity", 3}, {"treatyintegrity", 3}, {"population", 10},
             {"populationgrowth", 3}, {"capitalx", 6}, {"capitaly", 6}, {"govtype", 5}, {"electiondate", 2}, {"leadername", 4},
             {"regiontaxrate", 3}, {"corporatetaxrate", 3}, {"salestaxrate", 3}, {"healthcarespending", 3},
             {"educationspending", 3}, {"infrastructurespending", 3}, {"environmentspending", 3},
             {"familysubsidy", 3}, {"lawenforcement", 3}, {"culturalspending", 3}, {"socialassistance", 3},
             {"researchspending", 3}, {"militaryspending", 3}, {"intelligencespending", 3}, {"bondrate", 3},
             {"interestrate", 3}, {"moneysupply", 10}, {"foreignaid", 10}, {"tradebalance", 10}, {"exportvalue", 10},
             {"importvalue", 10}, {"landarea", 2}, {"hexcount", 1}, {"citycount", 1}, {"railkm", 1}, {"roadkm", 1},
             {"portcount", 1}, {"airfieldcount", 1}, {"isplayer", 8}, {"ismajorpower", 8}, {"atwar", 8},
             {"isproperty", 8}, {"allowdiplo", 8}, {"allowtrade", 8}, {"autosell", 8}, {"autobuy", 8},
             {"reservemanpower", 1}, {"activemanpower", 1}, {"draftage", 9}, {"conscription", 5}, {"warweariness", 3},
             {"terrorthreat", 3}, {"unrest", 3}, {"subversion", 3}, {"espionagelevel", 3}, {"counterintel", 3},
             {"nukecount", 6}, {"spacelevel", 5}, {"techrate", 3}, {"researchefficiency", 3}, {"stock", 10},
             {"relations", 3}, {"bordercount", 7}, {"tradepartners", 7}, {"diplomaticweight", 3}, {"unseatcount", 6},
             {"colonymaster", 6}, {"firstplayable", 2}, {"aitype", 5}, {"aiaggression", 3}, {"aieconomy", 3}},
            0x30);
        add("UNITS",
            {{"name", 4}, {"class", 5}, {"subclass", 5}, {"strength", 3}, {"maxstrength", 3}, {"fuel", 3},
             {"fuelcapacity", 3}, {"supply", 3}, {"supplycapacity", 3}, {"efficiency", 3}, {"experience", 3},
             {"morale", 3}, {"speed", 3}, {"movementtype", 5}, {"range", 3}, {"spotting", 3}, {"softattack", 3},
             {"hardattack", 3}, {"airattack", 3}, {"navalattack", 3}, {"closecombat", 3}, {"defenceground", 3},
             {"defenceair", 3}, {"defencenaval", 3}, {"crewsize", 1}, {"cost", 10}, {"buildtime", 1},
             {"techreq", 6}, {"yearavailable", 6}, {"weight", 3}, {"stealth", 5}, {"isfacility", 8}, {"cancarry", 8},
             {"isamphibious", 8}, {"nuclear", 8}, {"upkeep", 10}},
            0x10);
        add("OOB",
            {{"owner", 6}, {"design", 6}, {"x", 6}, {"y", 6}, {"posture", 5}, {"mission", 5}, {"target", 1},
             {"group", 1}, {"hq", 1}, {"entrenched", 3}, {"fatigue", 3}, {"lastmove", 2}, {"veteran", 8},
             {"reserve", 8}, {"garrison", 8}, {"embarked", 8}, {"deployed", 8}, {"name", 4}, {"orders", 2}, {"flags", 2}},
            0x08);
        add("GMC",
            {{"startyear", 6}, {"startmonth", 5}, {"startday", 5}, {"difficulty", 5}, {"victorycond", 5}, {"fogofwar", 8},
             {"limitdaysspeed", 8}, {"allowcheats", 8}, {"nukesallowed", 8}, {"techshare", 8}, {"aiaggressiveness", 3},
             {"economymodel", 5}, {"worldmarket", 10}, {"goldprice", 3}, {"oilprice", 3}, {"populationscale", 3},
             {"unitcostscale", 3}, {"researchscale", 3}, {"damagescale", 3}, {"supplyscale", 3}, {"fuelscale", 3},
             {"moralescale", 3}, {"diplomacyscale", 3}, {"terrainscale", 3}, {"weatherenabled", 8}, {"seasons", 8},
             {"scenarioname", 4}, {"mapname", 4}, {"defaultregion", 6}, {"maxplayers", 5}},
            0x00);
        add("TECH",
            {{"name", 4}, {"category", 5}, {"cost", 10}, {"time", 1}, {"prereq1", 6}, {"prereq2", 6}, {"prereq3", 6},
             {"effect1", 5}, {"effect1value", 3}, {"effect2", 5}, {"effect2value", 3}, {"year", 6}, {"hidden", 8},
             {"repeatable", 8}, {"sharing", 3}},
            0x00);
        return ft;
    }();
    return t;
}

// Field values of a region: the named CVP fields follow Summary(); everything else is a stable hash.
double FieldValue(int region, const sc::game::Field& f, int element);
} // namespace harness::fake
using namespace harness::fake;

// ================================================================== sc::game
namespace sc::game {

bool Init() { return true; }
void Shutdown() {}
const Capability& Caps() {
    static Capability c = [] {
        Capability k;
        k.read = k.lockstep = k.simHooks = k.syncCheckHook = true;
        k.units = k.map = k.tech = k.actions = true;
        return k;
    }();
    return c;
}

Version GameVersion() { return Version{12, 1, 1376}; }
UiMode Mode() { return UiMode::InGame; }
bool InGame() { return true; }
bool IsMultiplayer() { return Host(); }
bool IsHost() { return true; }
int  LocalSlot() { return Host() ? 0 : 0; }
uint64_t LobbyId() { return Host() ? 109775243019583512ull : 0; }
uint64_t HostSteamId() { return Host() ? kLocalId : 0; }

std::vector<NetPeer> NetPeers() {
    if (!Host()) return {};
    return {
        NetPeer{0, 2, kLocalId, 1, 1543260, "thefarawaydev"},
        NetPeer{1, 2, 76561198011829461ull, 8, 1543258, "Marcus"},
        NetPeer{2, 2, 76561198047712093ull, 10, 1543253, "Elena_K"},
        NetPeer{3, 2, 76561198120044817ull, 12, 1543249, "Rook"},
    };
}
std::vector<uint64_t> NetPeerSteamIds() {
    std::vector<uint64_t> v;
    for (const NetPeer& p : NetPeers()) v.push_back(p.steamId);
    return v;
}

uint32_t Slice() { return 1543260; }
int32_t  DayNumber() { return 2420312; }
Date     CurrentDate() { return Date{1914, 6, 28, 10, 45}; }
uint32_t CommandDelay() { return 4; }
bool     Paused() { return false; }
int      SpeedLevel() { return 3; }
void     RequestSpeed(int) {}

int       RegionMaxIndex() { return kMaxIndex; }
uintptr_t RegionPtr(int index) { return Active(index) ? kRegionBase + static_cast<uintptr_t>(index) * kRegionStride : 0; }
bool      RegionActive(int index) { return Active(index); }
int       PlayerRegion() { return kPlayer; }
int       SelectedRegion() { return kSelected; }
uint16_t  RegionCvpId(int index) { return Active(index) ? static_cast<uint16_t>(100 + index * 3) : 0; }
int       RegionIndexFromCvp(uint16_t cvp) {
    for (int i = 1; i < CountryCount(); ++i)
        if (RegionCvpId(i) == cvp) return i;
    return 0;
}
std::string RegionName(int index) { return Active(index) ? Countries()[static_cast<size_t>(index)].name : std::string(); }
int         RegionMaster(int index) { return Active(index) ? Countries()[static_cast<size_t>(index)].master : 0; }

const std::vector<std::string>& Sections() { return Tables().sections; }
const std::vector<Field>& Fields(std::string_view section) {
    static const std::vector<Field> empty;
    const FieldTable& t = Tables();
    for (size_t i = 0; i < t.sections.size(); ++i)
        if (_stricmp(t.sections[i].c_str(), std::string(section).c_str()) == 0) return t.fields[i];
    return empty;
}
const Field* FindField(std::string_view section, std::string_view name) {
    std::string n(name);
    if (!n.empty() && n.back() == ':') n.pop_back();
    for (const Field& f : Fields(section))
        if (_stricmp(f.name.c_str(), n.c_str()) == 0) return &f;
    return nullptr;
}
bool ReadField(uintptr_t record, const Field& f, int element, double& out) {
    const int r = RegionFromPtr(record);
    if (!Active(r) || f.type == 4) return false;
    out = FieldValue(r, f, element);
    return true;
}
bool WriteFieldRaw(uintptr_t, const Field&, int, double) { return true; }
std::string FieldTypeName(int type) {
    switch (type) {
    case 1: return "int32";
    case 2: return "uint32";
    case 3: return "float";
    case 4: return "string";
    case 5: return "byte";
    case 6: return "int16";
    case 7: return "int16";
    case 8: return "bit";
    case 9: return "byte";
    case 10: return "double";
    default: return "type " + std::to_string(type);
    }
}

RegionSummary Summary(int index) {
    RegionSummary s;
    if (!Active(index)) return s;
    const Country& c = Countries()[static_cast<size_t>(index)];
    s.treasury = c.treasury;
    s.gdp = c.gdp;
    s.population = 1.5e6 + Unit01(static_cast<uint32_t>(index), 30) * 9.0e7;
    if (index == kPlayer) s.population = 99.1e6;
    s.gdpc = static_cast<float>(s.gdp / s.population);
    s.civApproval = c.civ;
    s.milApproval = c.mil;
    s.techLevel = static_cast<float>(index == kPlayer ? 38.4 : 12.0 + Unit01(static_cast<uint32_t>(index), 31) * 30.0);
    s.defcon = index == kPlayer ? 4 : 2 + static_cast<int>(Hash(static_cast<uint32_t>(index), 32) % 4);
    return s;
}
int ProductCount() { return 11; }
std::string ProductName(int p) {
    static const char* k[] = {"Agriculture", "Rubber", "Timber", "Petroleum", "Coal", "Metal Ore", "Uranium",
                              "Electric Power", "Consumer Goods", "Industry Goods", "Military Goods"};
    return p >= 0 && p < 11 ? k[p] : "Product " + std::to_string(p);
}
ProductState Product(int region, int p) {
    const double scale = Active(region) ? Countries()[static_cast<size_t>(region)].gdp / 1e9 : 1.0;
    const double cap = (2000.0 + Unit01(static_cast<uint32_t>(region), static_cast<uint32_t>(p), 40) * 60000.0) * std::max(0.05, scale);
    const double stock = p == 6 ? 0.0 : cap * (0.05 + Unit01(static_cast<uint32_t>(region), static_cast<uint32_t>(p), 41) * 1.4);
    const double demand = cap * (0.3 + Unit01(static_cast<uint32_t>(region), static_cast<uint32_t>(p), 42) * 1.1);
    return ProductState{stock, cap, demand};
}
float Relation(int a, int b, int kind) {
    if (!Active(a) || !Active(b) || a == b) return 0.0f;
    const uint32_t lo = static_cast<uint32_t>(std::min(a, b)), hi = static_cast<uint32_t>(std::max(a, b));
    // Mostly symmetric with a small directional skew; a few pairs sit at tiny negatives (renders as "-0.00").
    double v = Unit01(lo, hi, 50 + static_cast<uint32_t>(kind)) * 2.0 - 1.0;
    v += (a < b ? 1 : -1) * 0.04 * Unit01(lo, hi, 60);
    if (Hash(lo, hi, 70) % 9 == 0) v = -0.0021;
    if (kind == 2) v = std::fabs(v) * 0.7;
    if (a == kPlayer && b == kSelected && kind == 0) v = -0.0031;
    if (a == kSelected && b == kPlayer && kind == 1) v = 0.4172;
    return static_cast<float>(std::clamp(v, kind == 2 ? 0.0 : -1.0, 1.0));
}
bool AtWar(int a, int b) {
    auto pair = [&](int x, int y) { return (a == x && b == y) || (a == y && b == x); };
    return pair(10, 9) || pair(10, 12) || pair(11, 35) || pair(1, 3) || pair(13, 12);
}

void ForEachUnit(const std::function<bool(const UnitInfo&)>& cb) {
    for (const UnitInfo& u : Units())
        if (!cb(u)) break;
}
int  UnitCount() { return static_cast<int>(Units().size()); }
int  DesignMaxId() { return Designs().back().id + 4; }
std::string DesignName(int id) {
    const Design* d = FindDesign(id);
    return d ? d->name : std::string();
}
bool DesignValid(int id) { return FindDesign(id) != nullptr; }
int  TechCount() { return kTechCount; }
std::string TechName(int id) { return id >= 0 && id < kTechCount ? TechNames()[static_cast<size_t>(id)] : "Tech " + std::to_string(id); }
bool TechKnown(int region, int tech) {
    if (!Active(region) || tech < 0 || tech >= kTechCount) return false;
    const double share = region == kPlayer ? 0.42 : 0.15 + Unit01(static_cast<uint32_t>(region), 80) * 0.5;
    return tech < 12 || Unit01(static_cast<uint32_t>(region), static_cast<uint32_t>(tech), 81) < share;
}
MapInfo Map() { return MapInfo{kMapW, kMapH, true, 0x000001F4D0000000ull}; }
int HexOwner(int x, int y) {
    if (x < 0 || y < 0 || x >= kMapW || y >= kMapH) return 0;
    return World().owner[static_cast<size_t>(y * kMapW + x)];
}
bool HoverHex(int& x, int& y) {
    x = 147;   // central United States
    y = 98;
    return true;
}

SimLock::SimLock() {}
SimLock::~SimLock() {}

bool InjectModCommand(const void*, uint32_t) { return true; }
void SetModCommandHandler(ModCommandFn) {}
void SetSliceCallback(SliceFn) {}
void SetDayCallback(DayFn) {}
void SetGameSyncErrorCallback(GameSyncErrorFn) {}

UnitCategory ClassifyUnit(bool facilityFlag, uint8_t cls, uint8_t branch) {
    if (facilityFlag || cls == 21) return UnitCategory::Facility;
    switch (branch) {
    case 0: return UnitCategory::Land;
    case 1: return UnitCategory::Air;
    case 2: return UnitCategory::Naval;
    case 4: return UnitCategory::Missile;
    default: return UnitCategory::Other;
    }
}
const char* UnitCategoryName(UnitCategory c) {
    switch (c) {
    case UnitCategory::Land: return "Land";
    case UnitCategory::Air: return "Air";
    case UnitCategory::Naval: return "Naval";
    case UnitCategory::Missile: return "Missiles";
    case UnitCategory::Facility: return "Facilities";
    default: return "Other";
    }
}
std::string UnitClassName(int cls) {
    static const char* const k[28] = {
        "Infantry", "Mechanised infantry", "Armour", "Recon", "Artillery", "Anti-tank", "Anti-air", "Fighter", "Missile",
        "Bomber", "Strike aircraft", "Patrol aircraft", "Air transport", "Helicopter", "Recon aircraft", "Carrier",
        "Battleship", "Cruiser", "Destroyer", "Submarine", "Transport ship", "Facility", "Supply", "Engineers",
        "Special forces", "Satellite", "Other", "Support",
    };
    return cls >= 0 && cls < 28 ? k[cls] : std::string();
}
bool ReadDesign(int id, DesignInfo& out) {
    const FakeDesign* d = FindDesign(id);
    if (!d) return false;
    out = DesignInfo{};
    out.id = d->id;
    out.name = d->name;
    out.cls = d->cls;
    out.branch = d->branch;
    out.facility = d->facility;
    out.noBuild = Hash(static_cast<uint32_t>(id), 90) % 17 == 0;
    out.category = ClassifyUnit(d->facility, d->cls, d->branch);
    return true;
}

namespace act {
bool SetHexOwner(int, int, int) { return true; }
bool AnnexRegion(int, int) { return true; }
bool Liberate(int) { return true; }
bool Colonize(int, int) { return true; }
bool SpawnUnits(int, int, int, int, int, bool) { return true; }
bool CompleteTech(int, int) { return true; }
bool CompleteAllTech(int) { return true; }
bool SetRelation(int, int, int, float, bool) { return true; }
bool SetUnitField(uint32_t, int, float) { return true; }
bool RefillUnits(int) { return true; }
void Recalculate() {}
} // namespace act
} // namespace sc::game

namespace harness::fake {
double FieldValue(int region, const sc::game::Field& f, int element) {
    const sc::game::RegionSummary s = sc::game::Summary(region);
    const std::string& n = f.name;
    if (f.section == "CVP") {
        if (n == "treasury") return s.treasury;
        if (n == "gdpc") return s.gdpc;
        if (n == "civapproval") return s.civApproval;
        if (n == "milapproval") return s.milApproval;
        if (n == "defcon") return s.defcon;
        if (n == "techlevel") return s.techLevel;
        if (n == "population") return s.population;
        if (n == "loyalty") return 0.35 + Unit01(static_cast<uint32_t>(region), 90) * 0.6;
        if (n == "inflation") return -0.01 + Unit01(static_cast<uint32_t>(region), 91) * 0.09;
        if (n == "unemployment") return 0.02 + Unit01(static_cast<uint32_t>(region), 92) * 0.18;
        if (n == "nationaldebtgdp") return Unit01(static_cast<uint32_t>(region), 93) * 1.4;
        if (n == "creditrating") return 0.2 + Unit01(static_cast<uint32_t>(region), 94) * 0.8;
        if (n == "literacy") return 0.1 + Unit01(static_cast<uint32_t>(region), 95) * 0.85;
        if (n == "worldintegrity") return 0.3 + Unit01(static_cast<uint32_t>(region), 96) * 0.7;
        if (n == "treatyintegrity") return 0.4 + Unit01(static_cast<uint32_t>(region), 97) * 0.6;
        if (n == "govtype") return 1 + static_cast<int>(Hash(static_cast<uint32_t>(region), 98) % 8);
        if (n == "electiondate")
            return (region % 4 == 3) ? 0.0 : sc::game::DayNumber() + 30.0 + static_cast<double>(Hash(static_cast<uint32_t>(region), 316) % 1400);
        if (n == "capitalx" || n == "capitaly") {
            // Capital = first owned hex of the fake map (scan order), so identity decisions have a valid hex.
            static std::vector<std::pair<int, int>> caps;
            if (caps.empty()) {
                caps.assign(static_cast<size_t>(kMaxIndex) + 1, {kMapW / 2, kMapH / 2});
                std::vector<bool> seen(caps.size(), false);
                for (int y = 0; y < kMapH; ++y)
                    for (int x = 0; x < kMapW; ++x) {
                        const int o = sc::game::HexOwner(x, y);
                        if (o > 0 && o <= kMaxIndex && !seen[static_cast<size_t>(o)]) {
                            seen[static_cast<size_t>(o)] = true;
                            caps[static_cast<size_t>(o)] = {x, y};
                        }
                    }
            }
            const auto& c = caps[static_cast<size_t>(std::clamp(region, 0, kMaxIndex))];
            return n == "capitalx" ? c.first : c.second;
        }
    }
    const uint32_t h = Hash(static_cast<uint32_t>(region), static_cast<uint32_t>(f.offset), static_cast<uint32_t>(element) + 100);
    const double u = (h & 0xFFFFFF) / double(0x1000000);
    switch (f.type) {
    case 1: return std::floor(u * 250000.0) - (h % 5 == 0 ? 50000.0 : 0.0);
    case 2: return std::floor(u * 1.0e6);
    case 3: return h % 4 == 0 ? u * 120.0 - 20.0 : u;
    case 5:
    case 9: return std::floor(u * 255.0);
    case 6:
    case 7: return std::floor(u * 4000.0) - 200.0;
    case 8: return (h >> 7) & 1;
    case 10: return u * 4.5e9 - (h % 6 == 0 ? 1.2e9 : 0.0);
    default: return 0.0;
    }
}

std::string RecordEdit(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    harness::g_editLog.emplace_back(buf);
    SC_INFO("sync", "edit queued: %s", buf);
    return buf;
}
} // namespace harness::fake

// ================================================================== sc::edits
namespace sc::edits {
void Register() {}
bool SetRegionField(int region, std::string_view fieldName, int element, double value, std::string*) {
    RecordEdit("SetRegionField %d %.*s[%d] = %g", region, static_cast<int>(fieldName.size()), fieldName.data(), element, value);
    return true;
}
bool SetProduct(int region, int product, int which, double value, std::string*) {
    RecordEdit("SetProduct %d %d %d = %g", region, product, which, value);
    return true;
}
bool SetRelation(int a, int b, int kind, float value, bool symmetric, std::string*) {
    RecordEdit("SetRelation %d %d %d = %g (%d)", a, b, kind, static_cast<double>(value), symmetric ? 1 : 0);
    return true;
}
bool Annex(int conqueror, int target, std::string*) { RecordEdit("Annex %d %d", conqueror, target); return true; }
bool Liberate(int region, std::string*) { RecordEdit("Liberate %d", region); return true; }
bool Colonize(int master, int target, std::string*) { RecordEdit("Colonize %d %d", master, target); return true; }
bool PaintHexes(int region, const std::vector<std::pair<int16_t, int16_t>>& hexes, std::string*) {
    RecordEdit("PaintHexes %d n=%zu", region, hexes.size());
    return true;
}
bool SpawnUnits(int region, int design, int count, int x, int y, bool veteran, std::string*) {
    RecordEdit("SpawnUnits %d %d x%d at %d,%d vet=%d", region, design, count, x, y, veteran ? 1 : 0);
    return true;
}
bool SetUnitField(uint32_t unitId, int kind, float value, std::string*) {
    RecordEdit("SetUnitField %u %d = %g", unitId, kind, static_cast<double>(value));
    return true;
}
bool RefillUnits(int region, std::string*) { RecordEdit("RefillUnits %d", region); return true; }
bool CompleteTech(int region, int tech, std::string*) { RecordEdit("CompleteTech %d %d", region, tech); return true; }
bool CompleteAllTech(int region, std::string*) { RecordEdit("CompleteAllTech %d", region); return true; }

void Shutdown() {}
const char* CategoryName(uint32_t category) {
    switch (category) {
    case kCatCountries: return "Country";
    case kCatGovernment: return "Government";
    case kCatDiplomacy: return "Diplomacy";
    case kCatMilitary: return "Military";
    case kCatMap: return "Map";
    case kCatTechnology: return "Technology";
    case kCatCheats: return "Cheat";
    case kCatModifiers: return "Modifier";
    default: return "These";
    }
}
// The harness is the local player and, in the Host modes, the host: everything is allowed.
bool Allowed(uint32_t category, Rule rule, int targetRegion, std::string* why) {
    (void)category;
    (void)targetRegion;
    (void)why;
    if (rule == Rule::Local || !sc::game::IsMultiplayer() || sc::game::IsHost()) return true;
    return false;
}

// Modifiers + policy (mods.cpp)
bool SetRegionMods(int region, uint32_t set, uint32_t clear, std::string*) {
    RecordEdit("SetRegionMods %d +0x%X -0x%X", region, set, clear);
    return true;
}
bool SetRegionModValue(int region, int which, double value, std::string*) {
    RecordEdit("SetRegionModValue %d %d = %g", region, which, value);
    return true;
}
bool SetMinHexSupply(int level, std::string*) { RecordEdit("SetMinHexSupply %d", level); return true; }
bool SendModStateSnapshot(std::string*) { RecordEdit("SendModStateSnapshot"); return true; }
bool ClearAllModifiers(std::string*) { RecordEdit("ClearAllModifiers"); return true; }
bool SetPolicy(uint32_t clientCategories, uint8_t flags, std::string*) {
    RecordEdit("SetPolicy 0x%X 0x%X", clientCategories, flags);
    return true;
}
} // namespace sc::edits

// ================================================================== sc::mods (read side of mods.cpp)
// A small, plausible replicated state: the player is invincible with a treasury floor, Aden (selected)
// is war-protected, one relation lock and one research lock, minimum hex supply 2, default policy.
namespace sc::mods {
namespace {
ModState MakeState() {
    ModState s;
    const uint16_t player = sc::game::RegionCvpId(kPlayer);
    const uint16_t aden = sc::game::RegionCvpId(kSelected);
    RegionMods& p = s.regions[player];
    p.flags = kModInvincible | kModTreasuryFloor | kModFastMove;
    p.treasuryFloor = 5.0e9;
    RegionMods& a = s.regions[aden];
    a.flags = kModWarProtected | kModFreezeApproval;
    a.civApproval = 0.75f;
    a.milApproval = 0.6f;
    s.global.minHexSupply = 2;
    for (int i = 0; i < kCheatWords; ++i) s.global.ownedMask[i] = harness::fake::Host() ? kMpDefaultOwned[i] : 0;
    s.global.value[0] = 0x2;   // allunit
    s.warProtectPairs.push_back({std::min(player, sc::game::RegionCvpId(3)), std::max(player, sc::game::RegionCvpId(3))});
    s.relationLocks.push_back({player, sc::game::RegionCvpId(8), 0, 0.85f});
    s.researchLocks.push_back({player, 1, 42});
    s.revision = 7;
    return s;
}
// Host mode (--mp host) is decided per render, after the first state was built: keep the parts that
// depend on it in step (MP hygiene ownership, a running world-peace cursor for the progress bar).
ModState& Fake() {
    static ModState s = MakeState();
    static int lastHost = -1;
    const int host = harness::fake::Host() ? 1 : 0;
    if (host != lastHost) {
        lastHost = host;
        for (int i = 0; i < kCheatWords; ++i) s.global.ownedMask[i] = host ? kMpDefaultOwned[i] : 0;
        s.global.worldPeace = host ? WorldPeaceCursor{true, 0, 17, 0} : WorldPeaceCursor{};
        ++s.revision;
    }
    return s;
}
} // namespace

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
const ModState& State() { return Fake(); }
ModState Snapshot() { return Fake(); }
uint32_t Revision() { return Fake().revision; }
Policy CurrentPolicy() { return Fake().global.policy; }
void Edit(const std::function<void(ModState&)>& fn) {
    if (fn) fn(Fake());
    ++Fake().revision;
}
uint32_t RegionFlagsByIndex(int regionIndex) {
    const RegionMods* m = FindRegion(Fake(), sc::game::RegionCvpId(regionIndex));
    return m ? m->flags : 0;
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
    for (const WarProtectPair& p : s.warProtectPairs)
        if (p.a == std::min(a, b) && p.b == std::max(a, b)) return true;
    return false;
}
bool ResearchLocked(const ModState& s, uint16_t cvp, uint8_t kind, uint16_t id) {
    for (const ResearchLock& l : s.researchLocks)
        if (l.cvp == cvp && l.kind == kind && l.id == id) return true;
    return false;
}
uint32_t SnapshotsApplied() { return 1; }
bool PostLoadSlice() { return false; }
} // namespace sc::mods

// ================================================================== sc::sync
namespace sc::sync {
namespace {
constexpr uint64_t kMarcus = 76561198011829461ull, kElena = 76561198047712093ull, kRook = 76561198120044817ull;
Settings g_settings;
} // namespace

void RegisterCommand(const CommandType&) {}
bool Submit(uint16_t, std::vector<uint8_t>, std::string*) { return true; }
void RegisterHashSection(HashSection) {}
void SetGameHooks(GameHooks) {}
void Init() {}
void Shutdown() {}
void Update() {}
void PreTick() {}
void ReportGameSyncError(int, int, int, int, int) {}
void OnLockstepCommand(const uint8_t*, uint32_t, uint32_t, uint32_t, uint16_t) {}
void OnSimSlice(uint32_t) {}

Settings& Config() { return g_settings; }
void LoadSettings() {}
void SaveSettings() {}

bool Host() { return true; }
bool Join(uint64_t) { return true; }
void Leave() {}
void InvitePeer(uint64_t) {}
Role CurrentRole() { return ::Host() ? Role::Host : Role::Solo; }
uint64_t HostId() { return ::Host() ? kLocalId : 0; }
uint32_t SessionId() { return ::Host() ? 0x5A3C91E2u : 0; }

std::vector<Peer> Peers() {
    if (!::Host()) return {};
    const bool clean = g_mp == harness::Mp::HostClean;
    const double now = NowSeconds();
    return {
        Peer{kMarcus, "Marcus", true, true, "", 38, 1543258, now - 0.4, 27, true},
        Peer{kElena, "Elena_K", true, true, "", 112, 1543253, now - 0.9, 27, clean},
        Peer{kRook, "Rook", true, true, "", 274, 1543249, now - 1.6, 26, true},
    };
}

Stats GetStats() {
    Stats s;
    if (!::Host()) {
        s.committed = 6;
        s.applied = 6;
        return s;
    }
    s.committed = 27;
    s.applied = 27;
    s.failed = 0;
    s.rejected = 1;
    s.hashChecks = 46;
    s.mismatches = g_mp == harness::Mp::HostClean ? 0 : 1;
    s.repairs = g_mp == harness::Mp::HostClean ? 1 : 0;
    s.gameSyncErrors = 0;
    s.lastHashCheck = NowSeconds() - 12.0;
    s.barrierActive = false;
    return s;
}

std::vector<Divergence> Divergences() {
    if (!::Host()) return {};
    return {Divergence{"Countries", 21, "Country 21 (Aden Protectorate): treasury", 0x9F3A55C2D1E04B17ull, 0x9F3A55C2D1E04B90ull,
                       kElena, 1543200, g_mp == harness::Mp::HostClean}};
}
void RepairNow() {}
void CheckNow() {}

std::vector<EventLine> Events(size_t max) {
    std::vector<EventLine> e;
    const double t0 = NowSeconds() - 600.0;
    auto add = [&](double dt, const char* who, const char* text, uint8_t kind) { e.push_back(EventLine{t0 + dt, who, text, kind}); };
    if (!::Host()) {
        add(10, "You", "Set United States treasury to $10.76B", 1);
        add(40, "You", "Set United States civilian approval to 43%", 1);
        add(95, "You", "Completed Wireless Telegraphy for United States", 1);
        add(160, "You", "Refilled all units of United States", 1);
        add(300, "You", "Set relations United States \xE2\x86\x92 Aden Protectorate (diplomatic) to -0.00", 1);
        add(420, "You", "Spawned 2 x Infantry Division (1914) at 147, 98", 1);
    } else {
        add(0, "You", "Session started (lockstep via the game's command queue)", 0);
        add(4, "Marcus", "Joined: protocol 7, game 12.1.1376, signatures match", 0);
        add(6, "Elena_K", "Joined: protocol 7, game 12.1.1376, signatures match", 0);
        add(9, "Rook", "Joined: protocol 7, game 12.1.1376, signatures match", 0);
        add(31, "You", "Set United States treasury to $10.76B", 1);
        add(58, "Marcus", "Set United Kingdom civilian approval to 64%", 1);
        add(77, "Elena_K", "Completed Wireless Telegraphy for German Empire", 1);
        add(102, "Rook", "Edit refused: client edits need the host's approval for annexations", 2);
        add(140, "You", "Refilled all units of United States", 1);
        add(212, "Marcus", "Spawned 4 x Dreadnought Battleship at 351, 61", 1);
        add(260, "Rook", "Ping above 250 ms for 30 s", 2);
        add(318, "You", "Set relations United States \xE2\x86\x92 Aden Protectorate (diplomatic) to -0.00", 1);
        add(402, "Elena_K", "Checkpoint 25720 differs: Countries entry 21 (Aden Protectorate)", 3);
        add(403, "You", "Watchdog: 1 open divergence, auto-repair queued", 2);
        add(480, "You", "Checkpoint 25721 compared with 3 players", 0);
    }
    if (e.size() > max) e.erase(e.begin(), e.begin() + static_cast<ptrdiff_t>(e.size() - max));
    return e;
}

namespace detail {
void SetTransportForTests(const Transport*) {}
Engine* CreateEngineForTests(const Transport&) { return nullptr; }
void    DestroyEngineForTests(Engine*) {}
Engine* SetCurrentEngineForTests(Engine*) { return nullptr; }

LockstepStatus GetLockstepStatus() {
    LockstepStatus s;
    s.available = true;
    s.preferred = g_settings.mode == ApplyMode::Lockstep;
    s.checkpointSlices = g_settings.checkpointSlices;
    s.haveSlice = true;
    s.lastSlice = 1543260;
    if (!::Host()) {
        s.gameMultiplayer = false;
        s.active = false;
        s.role = Role::Solo;
        s.commandsApplied = 6;
        return s;
    }
    const bool clean = g_mp == harness::Mp::HostClean;
    s.gameMultiplayer = true;
    s.active = true;
    s.role = Role::Host;
    s.gameHost = kLocalId;
    LockstepPlayer self;
    self.id = kLocalId;
    self.name = "thefarawaydev";
    self.self = true;
    self.gameHost = true;
    self.paradox = true;
    self.compatible = true;
    s.players.push_back(self);
    auto add = [&](uint64_t id, const char* name, bool inSync, uint32_t cmp) {
        LockstepPlayer p;
        p.id = id;
        p.name = name;
        p.paradox = true;
        p.compatible = true;
        p.compared = true;
        p.lastComparedSlice = cmp;
        p.inSync = inSync;
        s.players.push_back(p);
    };
    add(kMarcus, "Marcus", true, 1543200);
    add(kElena, "Elena_K", clean, 1543200);
    add(kRook, "Rook", true, 1543140);
    s.haveCheckpoint = true;
    s.lastCheckpointSlice = 1543200;
    s.checkpoints = 8;
    s.commandsApplied = 27;
    s.commandsFailed = 0;
    s.commandsIgnored = 0;
    s.pendingRepairs = clean ? 0 : 1;
    return s;
}
} // namespace detail
} // namespace sc::sync

// ================================================================== sc::steam
namespace sc::steam {
bool Init() { return true; }
bool Ready() { return true; }
std::string LastError() { return std::string(); }
uint64_t    LocalId() { return kLocalId; }
uint32_t    AppId() { return 314980; }
std::string PersonaName() { return "thefarawaydev"; }
std::string FriendName(uint64_t id) {
    switch (id) {
    case kLocalId: return "thefarawaydev";
    case 76561198011829461ull: return "Marcus";
    case 76561198047712093ull: return "Elena_K";
    case 76561198120044817ull: return "Rook";
    case 76561198093355120ull: return "Ostrogoth";
    default: return std::string();
    }
}
int      LobbyMemberCount(uint64_t) { return Host() ? 4 : 0; }
uint64_t LobbyMember(uint64_t, int) { return 0; }
uint64_t LobbyOwner(uint64_t) { return Host() ? kLocalId : 0; }
std::vector<FriendInGame> FriendsPlayingThisGame() {
    std::vector<FriendInGame> f;
    f.push_back({76561198011829461ull, "Marcus", Host() ? 109775243019583512ull : 109775243019511004ull, 314980});
    f.push_back({76561198093355120ull, "Ostrogoth", 0, 314980});
    if (Host()) {
        f.push_back({76561198047712093ull, "Elena_K", 109775243019583512ull, 314980});
        f.push_back({76561198120044817ull, "Rook", 109775243019583512ull, 314980});
    }
    return f;
}
bool Send(uint64_t, int, const void*, size_t, int) { return true; }
int  Receive(int, std::vector<Message>&, int) { return 0; }
void Accept(uint64_t) {}
void Close(uint64_t) {}
int  PingMs(uint64_t) { return 40; }
} // namespace sc::steam

// ================================================================== sc::overlay
namespace sc::overlay {
bool Init(FrameFn) { return true; }
void Shutdown() {}
bool Ready() { return true; }
bool MenuVisible() { return harness::g_menu; }
void SetMenuVisible(bool v) { harness::g_menu = v; }
int  ToggleKey() { return harness::g_toggleKey; }
void SetToggleKey(int vk) { harness::g_toggleKey = vk; }
HWND__*              Window() { return nullptr; }
ID3D11Device*        Device() { return nullptr; }
ID3D11DeviceContext* Context() { return nullptr; }
float                DpiScale() { return harness::g_dpi; }
uint64_t             FrameCount() { return 0; }
void SetGameThreadPump(PumpFn) {}
} // namespace sc::overlay
