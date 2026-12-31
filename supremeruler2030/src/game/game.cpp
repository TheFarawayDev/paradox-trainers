// Game layer: address cache, state/clock/region/network/unit/map reads, SimLock.
// Hooks + lockstep injection: hooks_game.cpp. Field tables: fields.cpp. Actions: actions.cpp.
// Evidence for every address/offset: docs/RE_NOTES.md and docs/re_findings.json (build v1348).
#include "game/game_detail.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace sc::game {

namespace detail {
Addr g;
std::atomic<bool> g_ready{false};
Capability g_caps;
}

using namespace detail;

namespace {

// ---------------------------------------------------------------- sig tables
struct AddrSpec { const char* name; uintptr_t Addr::*field; };
struct ValueSpec { const char* name; uint64_t Offsets::*field; };

const AddrSpec kAddrSpecs[] = {
    {"world", &Addr::world}, {"clock", &Addr::clock}, {"ui_mode", &Addr::uiMode},
    {"region_table", &Addr::regionTable}, {"region_max_index", &Addr::regionMaxIndex},
    {"player_region_index", &Addr::playerRegionIndex}, {"human_region_index", &Addr::humanRegionIndex},
    {"acting_region_ptr", &Addr::actingRegionPtr}, {"selected_region_index", &Addr::selectedRegionIndex},
    {"hover_hex", &Addr::hoverHex}, {"cvp_to_slot", &Addr::cvpToSlot}, {"slot_table", &Addr::slotTable},
    {"field_tables", &Addr::fieldTables}, {"product_names", &Addr::productNames}, {"active_map", &Addr::activeMap},
    {"unit_list_head", &Addr::unitListHead}, {"unit_list_tail", &Addr::unitListTail},
    {"unit_list_count", &Addr::unitListCount}, {"unit_list_lock", &Addr::unitListLock},
    {"unit_id_counter", &Addr::unitIdCounter}, {"design_table", &Addr::designTable},
    {"design_max_id", &Addr::designMaxId}, {"tech_table", &Addr::techTable}, {"tech_count", &Addr::techCount},
    {"terrain_table", &Addr::terrainTable}, {"sim_lock", &Addr::simLock}, {"queue_lock", &Addr::queueLock},
    {"queue_head", &Addr::queueHead}, {"queue_count", &Addr::queueCount}, {"net_session", &Addr::netSession},
    {"mp_flag", &Addr::mpFlag}, {"peer_table", &Addr::peerTable}, {"main_hwnd", &Addr::mainHwnd},
    {"version_major", &Addr::versionMajor}, {"version_minor", &Addr::versionMinor},
    {"version_build", &Addr::versionBuild}, {"tick_rate", &Addr::tickRate},
    {"resume_speed_level", &Addr::resumeSpeedLevel}, {"sync_check_array", &Addr::syncCheckArray},
    // functions
    {"cmd_create", &Addr::cmdCreate}, {"cmd_submit", &Addr::cmdSubmit}, {"cmd_execute", &Addr::cmdExecute},
    {"game_calloc", &Addr::gameCalloc}, {"game_new", &Addr::gameNew}, {"game_free", &Addr::gameFree},
    {"request_game_speed", &Addr::requestGameSpeed}, {"sync_compare", &Addr::syncCompare},
    {"day_process", &Addr::dayProcess}, {"slice_events", &Addr::sliceEvents}, {"advance_days", &Addr::advanceDays},
    {"colonize", &Addr::colonize}, {"set_hex_owner", &Addr::setHexOwner}, {"liberate", &Addr::liberate},
    {"spawn_units", &Addr::spawnUnits}, {"tech_node_set", &Addr::techNodeSet}, {"world_recalc", &Addr::worldRecalc},
};

// Value sigs (kind=value). Missing ones keep the v1348 default from Offsets{} (RE_NOTES) with a warning.
const ValueSpec kValueSpecs[] = {
    {"off_region_state", &Offsets::regionState}, {"off_region_index", &Offsets::regionIndex},
    {"off_region_cvp", &Offsets::regionCvp}, {"off_region_master", &Offsets::regionMaster},
    {"off_relations_dip", &Offsets::relDip}, {"off_relations_civ", &Offsets::relCiv},
    {"off_relations_belli", &Offsets::relBelli}, {"off_product_block", &Offsets::productBlock},
    {"product_stride", &Offsets::productStride}, {"off_war_bitset", &Offsets::warBitset},
    {"off_treaty_bitsets", &Offsets::treatyBitsets},
    {"clock_off_day", &Offsets::clockDay}, {"clock_off_slice", &Offsets::clockSlice},
    {"clock_off_delay", &Offsets::clockDelay}, {"clock_off_minutes_left", &Offsets::clockMinutesLeft},
    {"session_off_is_host", &Offsets::sessIsHost}, {"session_off_active", &Offsets::sessActive},
    {"session_off_local_slot", &Offsets::sessLocalSlot}, {"session_off_host_id", &Offsets::sessHostId},
    {"session_off_lobby_id", &Offsets::sessLobbyId},
    {"peer_stride", &Offsets::peerStride}, {"peer_off_state", &Offsets::peerState},
    {"peer_off_steamid", &Offsets::peerSteamId}, {"peer_off_region", &Offsets::peerRegion},
    {"peer_off_ack", &Offsets::peerAck}, {"peer_off_name", &Offsets::peerName},
    {"unit_off_next", &Offsets::unitNext}, {"unit_off_id", &Offsets::unitId}, {"unit_off_design", &Offsets::unitDesign},
    {"unit_off_owner", &Offsets::unitOwner}, {"unit_off_pos", &Offsets::unitPos}, {"unit_off_fuel", &Offsets::unitFuel},
    {"unit_off_supply", &Offsets::unitSupply}, {"unit_off_strength", &Offsets::unitStrength},
    {"unit_off_max_strength", &Offsets::unitMaxStrength}, {"unit_off_efficiency", &Offsets::unitEfficiency},
    {"unit_off_experience", &Offsets::unitExperience}, {"unit_off_morale", &Offsets::unitMorale},
    {"unit_off_flags", &Offsets::unitFlags},
    {"design_stride", &Offsets::designStride}, {"design_off_name", &Offsets::designName},
    {"tech_stride", &Offsets::techStride}, {"tech_off_bitset", &Offsets::techBitset},
    {"map_off_cells", &Offsets::mapCells}, {"map_off_width", &Offsets::mapWidth},
    {"map_off_height", &Offsets::mapHeight}, {"map_off_flags", &Offsets::mapFlags},
    {"cell_stride", &Offsets::cellStride}, {"cell_off_owner", &Offsets::cellOwner},
};

// Optional value sigs that are not in game.h's SIG NAMES block: silently defaulted (logged at debug).
const ValueSpec kOptionalValueSpecs[] = {
    {"off_gdp", &Offsets::gdp}, {"design_off_fuelcap", &Offsets::designFuelCap},
    {"design_off_supplycap", &Offsets::designSupplyCap}, {"world_off_research_heads", &Offsets::researchHeads},
    {"map_off_extra", &Offsets::mapExtra}, {"map_off_units", &Offsets::mapUnits}, {"map_off_count", &Offsets::mapCount},
    // Features (sigs_features.ini): unit classification and design flags
    {"unit_off_branch", &Offsets::unitBranch}, {"unit_off_aicat", &Offsets::unitAiCat},
    {"unit_off_build_flags", &Offsets::unitBuildFlags}, {"design_off_flags_ec", &Offsets::designFlagsEC},
    {"design_off_flags_f0", &Offsets::designFlagsF0},
};

// SEH-guarded call helpers (no C++ objects with destructors in these functions).
using RequestSpeedFn = void (*)(uintptr_t ui, int level, uint8_t force);
bool CallRequestSpeed(uintptr_t fn, uintptr_t ui, int level) {
    __try {
        reinterpret_cast<RequestSpeedFn>(fn)(ui, level, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Unit list walk (direct reads inside one __try; caller holds the unit list lock).
struct UnitOffs {
    uint64_t next, id, design, owner, pos, fuel, supply, str, maxStr, eff, exp, mor, flags;
    uint64_t branch, aicat, buildFlags, carrier;      // classification (section 3)
    uintptr_t designBase; uint64_t designStride, designClass, designBranch;   // designBase 0 = no design table
};
size_t WalkUnitsGuarded(uintptr_t first, const UnitOffs* o, UnitInfo* out, size_t cap, bool* faulted) {
    size_t n = 0;
    *faulted = false;
    __try {
        uintptr_t u = first;
        for (size_t guard = 0; u && n < cap && guard < cap * 2 + 16; ++guard) {
            const uint32_t flags = *reinterpret_cast<const uint32_t*>(u + o->flags);
            const uint16_t design = *reinterpret_cast<const uint16_t*>(u + o->design);
            // Same skips as the game's own iterators: +0xF4 bit15 (dead), bit30, design 0.
            if (!(flags & 0x8000u) && !(flags & 0x40000000u) && design != 0) {
                UnitInfo& ui = out[n++];
                ui.ptr = u;
                ui.id = *reinterpret_cast<const uint32_t*>(u + o->id);
                ui.design = design;
                ui.owner = *reinterpret_cast<const uint16_t*>(u + o->owner);
                ui.x = *reinterpret_cast<const int16_t*>(u + o->pos);
                ui.y = *reinterpret_cast<const int16_t*>(u + o->pos + 2);
                ui.fuel = *reinterpret_cast<const float*>(u + o->fuel);
                ui.supply = *reinterpret_cast<const float*>(u + o->supply);
                ui.strength = *reinterpret_cast<const float*>(u + o->str);
                ui.maxStrength = *reinterpret_cast<const float*>(u + o->maxStr);
                ui.efficiency = *reinterpret_cast<const float*>(u + o->eff);
                ui.experience = *reinterpret_cast<const float*>(u + o->exp);
                ui.morale = *reinterpret_cast<const float*>(u + o->mor);
                ui.facility = (flags & 0x2000u) != 0;
                ui.branch = *reinterpret_cast<const uint8_t*>(u + o->branch);
                ui.aicat = *reinterpret_cast<const uint8_t*>(u + o->aicat);
                const uint32_t bf = *reinterpret_cast<const uint32_t*>(u + o->buildFlags);
                ui.reserve = (bf & 1u) != 0;
                ui.building = (bf & 2u) != 0;
                ui.inTransport = *reinterpret_cast<const uintptr_t*>(u + o->carrier) != 0;
                ui.cls = 0xFF;
                if (o->designBase && design <= kMaxDesignId) {
                    const uintptr_t d = o->designBase + static_cast<uint64_t>(design) * o->designStride;
                    ui.cls = *reinterpret_cast<const uint8_t*>(d + o->designClass);
                    if (ui.branch > 4) ui.branch = *reinterpret_cast<const uint8_t*>(d + o->designBranch);
                }
                ui.category = ClassifyUnit(ui.facility, ui.cls, ui.branch);
            }
            u = *reinterpret_cast<const uintptr_t*>(u + o->next);
            if (u == first) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *faulted = true;
    }
    return n;
}

// ---------------------------------------------------------------- tech names (TTRX "// Short Title")
std::mutex g_techNameMutex;
bool g_techNamesLoaded = false;
std::unordered_map<int, std::string> g_techNames;

std::string Cp1252ToUtf8(const std::string& s) {
    bool ascii = true;
    for (unsigned char c : s) if (c >= 0x80) { ascii = false; break; }
    if (ascii) return s;
    const int n = MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return s;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(1252, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return Utf8(w);
}

void LoadTechNamesLocked() {
    g_techNamesLoaded = true;
    wchar_t exe[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!len || len >= MAX_PATH) return;
    std::wstring dir(exe, len);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    dir.resize(slash + 1);
    std::ifstream f(dir + L"Maps\\DATA\\DEFAULT.TTRX", std::ios::binary);
    if (!f) {
        SC_DEBUG(kCh, "DEFAULT.TTRX not found; tech names fall back to ids");
        return;
    }
    std::string line;
    bool inTtr = false;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("&&", 0) == 0) { inTtr = line.rfind("&&TTR", 0) == 0; continue; }
        if (!inTtr || line.empty() || !std::isdigit(static_cast<unsigned char>(line[0]))) continue;
        const int id = std::atoi(line.c_str());
        const size_t c = line.find("//");
        if (c == std::string::npos) continue;
        size_t b = c + 2;
        while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
        std::string name = line.substr(b);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
        if (!name.empty() && id > 0) g_techNames.emplace(id, Cp1252ToUtf8(name));
    }
    SC_INFO(kCh, "tech names: %zu loaded from DEFAULT.TTRX", g_techNames.size());
}

const char* const kDefaultProducts[] = {"Agriculture", "Rubber", "Timber", "Petroleum", "Coal", "Metal Ore",
                                        "Uranium", "Electric Power", "Consumer Goods", "Industry Goods", "Military Goods"};

// Cached CVP field descriptors (immutable once the field tables are built).
struct CvpFields {
    const Field* regionName = nullptr;
    const Field* treasury = nullptr;
    const Field* gdpc = nullptr;
    const Field* civApproval = nullptr;
    const Field* milApproval = nullptr;
    const Field* techLevel = nullptr;
    const Field* defcon = nullptr;
    const Field* population = nullptr;
};
std::atomic<const CvpFields*> g_cvp{nullptr};
std::mutex g_cvpMutex;

const CvpFields* Cvp() {
    const CvpFields* c = g_cvp.load(std::memory_order_acquire);
    if (c) return c;
    if (Sections().empty()) return nullptr;   // also triggers the lazy build
    std::lock_guard lk(g_cvpMutex);
    c = g_cvp.load(std::memory_order_acquire);
    if (c) return c;
    auto* n = new CvpFields;   // process lifetime
    n->regionName = FindField("CVP", "regionname");
    if (n->regionName && n->regionName->type != 4) n->regionName = nullptr;
    n->treasury = FindField("CVP", "treasury");
    n->gdpc = FindField("CVP", "gdpc");
    n->civApproval = FindField("CVP", "civapproval");
    n->milApproval = FindField("CVP", "milapproval");
    n->techLevel = FindField("CVP", "techlevel");
    n->defcon = FindField("CVP", "defcon");
    n->population = FindField("CVP", "refpopulation");
    g_cvp.store(n, std::memory_order_release);
    return n;
}

double NumField(uintptr_t region, const Field* f, int fallbackType, uint64_t fallbackOff) {
    double v = 0;
    if (f && ReadField(region, *f, 0, v)) return v;
    if (!fallbackOff) return 0;
    Field tmp;
    tmp.type = fallbackType;
    tmp.offset = fallbackOff;
    return ReadField(region, tmp, 0, v) ? v : 0;
}

} // namespace

// ---------------------------------------------------------------- detail helpers
namespace detail {

std::string ReadCString(uintptr_t p, size_t maxLen) {
    std::string out;
    if (!p) return out;
    // Read in 16-byte chunks aligned to 16 bytes so a chunk never crosses a page boundary.
    while (out.size() < maxLen) {
        const uintptr_t chunkEnd = (p + 16) & ~static_cast<uintptr_t>(15);
        char buf[16];
        const size_t n = static_cast<size_t>(chunkEnd - p);
        if (!mem::ReadBytes(p, buf, n)) break;
        for (size_t i = 0; i < n; ++i) {
            if (buf[i] == '\0' || out.size() >= maxLen) return out;
            out.push_back(buf[i]);
        }
        p = chunkEnd;
    }
    return out;
}

std::string TitleCase(std::string s) {
    bool start = true;
    for (char& c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalpha(u)) {
            c = static_cast<char>(start ? std::toupper(u) : std::tolower(u));
            start = false;
        } else {
            start = true;
        }
    }
    return s;
}

bool CriticalSectionLooksValid(uintptr_t addr) {
    // An initialised CRITICAL_SECTION always has DebugInfo != NULL (a real pointer, or (PVOID)-1 on recent
    // Windows) and a negative LockCount in the Vista+ encoding. Zeroed / foreign memory fails this, and
    // EnterCriticalSection on it could block the calling thread forever.
    RTL_CRITICAL_SECTION cs{};
    if (!addr || !mem::Read(addr, cs)) return false;
    return cs.DebugInfo != nullptr && cs.LockCount < 0 && cs.RecursionCount >= 0;
}

bool SimLockHeldByThisThread() {
    if (!g.simLock) return false;
    const auto* cs = reinterpret_cast<const CRITICAL_SECTION*>(g.simLock);
    HANDLE owner = nullptr;
    if (!mem::Read(reinterpret_cast<uintptr_t>(&cs->OwningThread), owner)) return false;
    return reinterpret_cast<uintptr_t>(owner) == static_cast<uintptr_t>(GetCurrentThreadId());
}

} // namespace detail

// ---------------------------------------------------------------- init
bool Init() {
    if (g_ready.load(std::memory_order_acquire)) return g_caps.read;

    Addr a;
    a.base = mem::Game().base;
    std::string missingAddr, missingVal;
    for (const AddrSpec& s : kAddrSpecs) {
        a.*(s.field) = static_cast<uintptr_t>(sigs::Get(s.name));
        if (!(a.*(s.field))) { missingAddr += ' '; missingAddr += s.name; }
    }
    for (const ValueSpec& s : kValueSpecs) {
        if (sigs::Ok(s.name)) a.off.*(s.field) = sigs::Get(s.name);
        else { missingVal += ' '; missingVal += s.name; }
    }
    for (const ValueSpec& s : kOptionalValueSpecs) {
        if (sigs::Ok(s.name)) a.off.*(s.field) = sigs::Get(s.name);
    }
    if (sigs::Ok("tech_off_name")) { a.off.techName = sigs::Get("tech_off_name"); a.off.techNameValid = true; }
    if (sigs::Ok("milclass_names")) a.milclassNames = static_cast<uintptr_t>(sigs::Get("milclass_names"));
    // Checksum counts int32[6]: SyncCompare reads them at world+0xABFB34, i.e. 0x1C below the arrays
    // (world+0xABFB50 = sync_check_array) - see func_6CB5ED. Optional explicit sig "sync_check_count".
    if (sigs::Ok("sync_check_count")) a.syncCheckCount = static_cast<uintptr_t>(sigs::Get("sync_check_count"));
    else if (a.syncCheckArray) a.syncCheckCount = a.syncCheckArray - 0x1C;

    // Sanity on strides that are used as multipliers (a broken value sig must not send us off into the weeds).
    Offsets def;
    auto sane = [&](uint64_t& v, uint64_t d, uint64_t lo, uint64_t hi, const char* n) {
        if (v < lo || v > hi) { SC_WARN(kCh, "value %s = 0x%llX out of range; using 0x%llX", n, static_cast<unsigned long long>(v), static_cast<unsigned long long>(d)); v = d; }
    };
    sane(a.off.peerStride, def.peerStride, 0x20, 0x100, "peer_stride");
    sane(a.off.designStride, def.designStride, 0x40, 0x1000, "design_stride");
    sane(a.off.techStride, def.techStride, 0x40, 0x1000, "tech_stride");
    sane(a.off.productStride, def.productStride, 0x10, 0x1000, "product_stride");
    sane(a.off.cellStride, def.cellStride, 0x2, 0x100, "cell_stride");
    // Classification offsets are read inside the unit walk: keep them inside the 0x260-byte unit object
    // and the 0x168-byte design record (a broken value sig must not read past either).
    sane(a.off.unitBranch, def.unitBranch, 0x20, 0x25F, "unit_off_branch");
    sane(a.off.unitAiCat, def.unitAiCat, 0x20, 0x25F, "unit_off_aicat");
    sane(a.off.unitBuildFlags, def.unitBuildFlags, 0x20, 0x25C, "unit_off_build_flags");
    sane(a.off.designFlagsEC, def.designFlagsEC, 0x10, 0x164, "design_off_flags_ec");
    sane(a.off.designFlagsF0, def.designFlagsF0, 0x10, 0x164, "design_off_flags_f0");
    // The two game locks we enter: a wrong sig must disable the dependent features, not hang a thread.
    if (a.simLock && !CriticalSectionLooksValid(a.simLock)) {
        SC_ERROR(kCh, "sim_lock = %p is not an initialised CRITICAL_SECTION: SimLock and actions disabled", reinterpret_cast<void*>(a.simLock));
        a.simLock = 0;
    }
    if (a.unitListLock && !CriticalSectionLooksValid(a.unitListLock)) {
        SC_ERROR(kCh, "unit_list_lock = %p is not an initialised CRITICAL_SECTION: unit features disabled", reinterpret_cast<void*>(a.unitListLock));
        a.unitListLock = 0;
    }

    g = a;
    if (!missingAddr.empty()) SC_WARN(kCh, "unresolved address sigs (features degrade):%s", missingAddr.c_str());
    if (!missingVal.empty()) SC_WARN(kCh, "missing value sigs, using v1348 defaults from RE_NOTES:%s", missingVal.c_str());
    g_ready.store(true, std::memory_order_release);

    Capability c;
    c.read = g.world && g.regionTable && g.regionMaxIndex && g.uiMode;
    c.units = g.unitListHead && g.unitListLock && g.designTable;
    c.map = g.activeMap != 0;
    c.tech = g.techTable && g.techCount;
    c.actions = g.simLock && g.world && g.regionTable &&
                (g.setHexOwner || g.colonize || g.liberate || g.spawnUnits || g.techNodeSet);
    g_caps = c;

    InitFieldTables();
    InstallHooks();      // fills lockstep / simHooks / syncCheckHook
    InstallExtHooks();   // hooks_ext.cpp: feature detours (each passes through until a handler is set)

    const Version v = GameVersion();
    SC_INFO(kCh, "game %d.%d.%d: read=%d lockstep=%d simHooks=%d syncHook=%d units=%d map=%d tech=%d actions=%d",
            v.major, v.minor, v.build, g_caps.read, g_caps.lockstep, g_caps.simHooks, g_caps.syncCheckHook,
            g_caps.units, g_caps.map, g_caps.tech, g_caps.actions);
    if (v.major && (v.major != 12 || v.minor != 1 || (v.build != 1376 && v.build != 1378)))
        SC_WARN(kCh, "game version %d.%d.%d differs from the analysed 12.1.1376 and 12.1.1378; offsets defaulted from RE may be wrong", v.major, v.minor, v.build);
    return g_caps.read;
}

void Shutdown() {
    if (!g_ready.load(std::memory_order_acquire)) return;
    RemoveExtHooks();
    RemoveHooks();
    g_caps.lockstep = g_caps.simHooks = g_caps.syncCheckHook = false;
    g_ready.store(false, std::memory_order_release);
}

const Capability& Caps() { return g_caps; }

// ---------------------------------------------------------------- state
Version GameVersion() {
    Version v;
    v.major = Rd<int32_t>(g.versionMajor, 0);
    v.minor = Rd<int32_t>(g.versionMinor, 0);
    v.build = Rd<int32_t>(g.versionBuild, 0);
    return v;
}

UiMode Mode() {
    if (!g.uiMode) return UiMode::Unknown;
    const int32_t m = Rd<int32_t>(g.uiMode, -1);
    return (m >= 0 && m <= 2) ? static_cast<UiMode>(m) : UiMode::Unknown;
}

bool InGame() {
    if (Mode() != UiMode::InGame) return false;
    return RegionMaxIndex() >= 1 && RegionPtr(1) != 0;
}

bool IsMultiplayer() { return Rd<uint8_t>(g.mpFlag, 0) != 0; }

bool IsHost() {
    if (!IsMultiplayer()) return true;
    return g.netSession && Rd<uint8_t>(g.netSession + g.off.sessIsHost, 0) != 0;
}

int LocalSlot() { return g.netSession ? Rd<int32_t>(g.netSession + g.off.sessLocalSlot, 0) : 0; }
uint64_t LobbyId() { return g.netSession ? Rd<uint64_t>(g.netSession + g.off.sessLobbyId, 0) : 0; }
uint64_t HostSteamId() { return g.netSession ? Rd<uint64_t>(g.netSession + g.off.sessHostId, 0) : 0; }

std::vector<NetPeer> NetPeers() {
    std::vector<NetPeer> out;
    if (!g.peerTable) return out;
    const size_t stride = static_cast<size_t>(g.off.peerStride);
    std::vector<uint8_t> buf(stride * kPeerCount);
    if (!mem::ReadBytes(g.peerTable, buf.data(), buf.size())) return out;
    auto field = [&](size_t slot, uint64_t off, size_t n) -> const uint8_t* {
        return off + n <= stride ? buf.data() + slot * stride + off : nullptr;
    };
    for (int s = 0; s < kPeerCount; ++s) {
        const auto slot = static_cast<size_t>(s);
        const uint8_t* st = field(slot, g.off.peerState, 1);
        if (!st || *st != 2) continue;
        NetPeer p{};
        p.slot = s;
        p.state = *st;
        if (const uint8_t* q = field(slot, g.off.peerSteamId, 8)) std::memcpy(&p.steamId, q, 8);
        if (const uint8_t* q = field(slot, g.off.peerRegion, 2)) std::memcpy(&p.region, q, 2);
        if (const uint8_t* q = field(slot, g.off.peerAck, 4)) std::memcpy(&p.ackSlice, q, 4);
        if (g.off.peerName < stride) {
            const size_t maxN = std::min<size_t>(32, stride - static_cast<size_t>(g.off.peerName));
            const char* nm = reinterpret_cast<const char*>(buf.data() + slot * stride + g.off.peerName);
            p.name.assign(nm, strnlen(nm, maxN));
        }
        out.push_back(std::move(p));
    }
    return out;
}

std::vector<uint64_t> NetPeerSteamIds() {
    std::vector<uint64_t> ids;
    for (const NetPeer& p : NetPeers())
        if (p.steamId) ids.push_back(p.steamId);
    return ids;
}

// ---------------------------------------------------------------- clock
uint32_t Slice() { return g.clock ? Rd<uint32_t>(g.clock + g.off.clockSlice, 0) : 0; }
int32_t DayNumber() { return g.clock ? Rd<int32_t>(g.clock + g.off.clockDay, 0) : 0; }

Date CurrentDate() {
    Date d{0, 0, 0, 0, 0};
    if (!g.clock) return d;
    // RE: the default day 0x2584E1 (2458849) is one less than the JDN of 2020-01-01 -> JDN = day + 1.
    const int64_t jdn = static_cast<int64_t>(DayNumber()) + 1;
    if (jdn > 0) {   // Fliegel / Van Flandern (Richards) JDN -> Gregorian
        const int64_t a = jdn + 32044;
        const int64_t b = (4 * a + 3) / 146097;
        const int64_t c = a - 146097 * b / 4;
        const int64_t dd = (4 * c + 3) / 1461;
        const int64_t e = c - 1461 * dd / 4;
        const int64_t m = (5 * e + 2) / 153;
        d.day = static_cast<int>(e - (153 * m + 2) / 5 + 1);
        d.month = static_cast<int>(m + 3 - 12 * (m / 10));
        d.year = static_cast<int>(100 * b + dd - 4800 + m / 10);
    }
    const int32_t left = Rd<int32_t>(g.clock + g.off.clockMinutesLeft, 1440);
    const int minutes = std::clamp(1440 - left, 0, 1439);
    d.hour = minutes / 60;
    d.minute = minutes % 60;
    return d;
}

uint32_t CommandDelay() { return g.clock ? Rd<uint32_t>(g.clock + g.off.clockDelay, 0) : 0; }
bool Paused() { return g.tickRate && Rd<int32_t>(g.tickRate, 1) == 0; }

int SpeedLevel() {
    if (Paused()) return 0;
    // resume_speed_level (byte, 1..6) is kept equal to the running level by SetGameSpeed (func_532740).
    const int lvl = Rd<uint8_t>(g.resumeSpeedLevel, 0);
    return std::clamp(lvl, 0, 6);
}

void RequestSpeed(int level) {
    if (!g.requestGameSpeed || !g.uiMode) {
        SC_WARN(kCh, "RequestSpeed: request_game_speed/ui_mode unresolved");
        return;
    }
    level = std::clamp(level, 0, 6);
    // func_532790(rcx=&UI (ui_mode object), edx=level, r8b=forceLocal=0): issues lockstep cmd 0x8003 in game.
    if (!CallRequestSpeed(g.requestGameSpeed, g.uiMode, level)) SC_ERROR(kCh, "RequestSpeed(%d) faulted", level);
}

// ---------------------------------------------------------------- regions
int RegionMaxIndex() {
    if (!g.regionMaxIndex) return 0;
    return std::clamp(Rd<int32_t>(g.regionMaxIndex, 0), 0, kMaxRegions - 1);
}

uintptr_t RegionPtr(int index) {
    if (!g.regionTable || index < 0 || index > RegionMaxIndex()) return 0;
    return Ptr(g.regionTable + static_cast<uint64_t>(index) * 8);
}

bool RegionActive(int index) {
    if (index < 1) return false;
    const uintptr_t r = RegionPtr(index);
    if (!r) return false;
    int32_t st = 0;
    if (!mem::Read(r + g.off.regionState, st)) return false;
    return st != 0 && st != 5;
}

int PlayerRegion() { return Rd<int32_t>(g.playerRegionIndex, 0); }
int SelectedRegion() { return Rd<int32_t>(g.selectedRegionIndex, 0); }

uint16_t RegionCvpId(int index) {
    const uintptr_t r = RegionPtr(index);
    return r ? Rd<uint16_t>(r + g.off.regionCvp, 0) : 0;
}

int RegionIndexFromCvp(uint16_t cvp) {   // -1 if not found
    if (cvp == 0) return 0;               // the game maps id 0 to table[0]
    if (g.cvpToSlot && g.slotTable && cvp < kCvpMapSize) {
        const uint16_t slot = Rd<uint16_t>(g.cvpToSlot + static_cast<uint64_t>(cvp) * 2, 0);
        if (slot && slot < kMaxRegions) {
            const uintptr_t r = Ptr(g.slotTable + static_cast<uint64_t>(slot) * 8);
            if (r && Rd<uint16_t>(r + g.off.regionCvp, 0) == cvp) {
                const int idx = Rd<uint16_t>(r + g.off.regionIndex, 0);
                if (RegionPtr(idx) == r) return idx;
            }
        }
    }
    const int maxIdx = RegionMaxIndex();
    for (int i = 1; i <= maxIdx; ++i)
        if (RegionPtr(i) && RegionCvpId(i) == cvp) return i;
    return -1;
}

std::string RegionName(int index) {
    const uintptr_t r = RegionPtr(index);
    if (r) {
        if (const CvpFields* c = Cvp(); c && c->regionName) {
            std::string s = ReadCString(Ptr(r + c->regionName->offset), 96);
            if (!s.empty()) return Cp1252ToUtf8(s);
        }
    }
    return "Region " + std::to_string(r ? RegionCvpId(index) : index);
}

int RegionMaster(int index) {
    const uintptr_t r = RegionPtr(index);
    return r ? Rd<uint16_t>(r + g.off.regionMaster, 0) : 0;
}

// ---------------------------------------------------------------- convenience reads
RegionSummary Summary(int index) {
    RegionSummary s;
    const uintptr_t r = RegionPtr(index);
    if (!r) return s;
    const CvpFields* c = Cvp();
    static const CvpFields kNone{};
    if (!c) c = &kNone;
    // Fallback offsets: RE_NOTES "KEY OFFSETS" (v1348) when the descriptor is missing.
    s.treasury = NumField(r, c->treasury, 10, 0x14B88);
    s.gdp = Rd<double>(r + g.off.gdp, 0.0);
    s.gdpc = static_cast<float>(NumField(r, c->gdpc, 3, 0x14C50));
    s.civApproval = static_cast<float>(NumField(r, c->civApproval, 3, 0x14B04));
    s.milApproval = static_cast<float>(NumField(r, c->milApproval, 3, 0x14B08));
    s.techLevel = static_cast<float>(NumField(r, c->techLevel, 3, 0x14CD0));
    s.defcon = static_cast<int>(NumField(r, c->defcon, 1, 0xA6D4));
    // refpopulation (0x14B48) - RE open question whether this is the live population.
    s.population = NumField(r, c->population, 3, 0x14B48);
    return s;
}

int ProductCount() { return 11; }   // 0 Agriculture .. 10 Military Goods (slot 11 is disabled by WMData)

std::string ProductName(int p) {
    if (p < 0 || p >= ProductCount()) return {};
    if (g.productNames) {
        std::string s = ReadCString(Ptr(g.productNames + static_cast<uint64_t>(p) * 8), 48);
        if (!s.empty()) return TitleCase(std::move(s));
    }
    return kDefaultProducts[p];
}

ProductState Product(int region, int p) {
    ProductState ps{0, 0, 0};
    const uintptr_t r = RegionPtr(region);
    if (!r || p < 0 || p >= 12) return ps;
    const uintptr_t b = r + g.off.productBlock + static_cast<uint64_t>(p) * g.off.productStride;
    // 'stock: %f, capacity: %f, demand: %f' debug print reads +0 / +0xC / +0x10 of the product block.
    ps.stock = Rd<float>(b, 0.f);
    ps.capacity = Rd<float>(b + 0xC, 0.f);
    ps.demand = Rd<float>(b + 0x10, 0.f);
    return ps;
}

float Relation(int a, int b, int kind) {
    const uintptr_t r = RegionPtr(a);
    if (!r || b < 0 || b >= kMaxRegions) return 0.f;
    const uint64_t off = kind == 0 ? g.off.relDip : kind == 1 ? g.off.relCiv : kind == 2 ? g.off.relBelli : 0;
    if (!off) return 0.f;
    return Rd<float>(r + off + static_cast<uint64_t>(b) * 4, 0.f);
}

bool AtWar(int a, int b) {
    const uintptr_t r = RegionPtr(a);
    if (!r || b < 0 || b >= kMaxRegions) return false;
    const uintptr_t bits = Ptr(r + g.off.warBitset);   // lazily allocated, may be NULL
    if (!bits) return false;
    const uint64_t word = Rd<uint64_t>(bits + static_cast<uint64_t>(b >> 6) * 8, 0);
    return (word >> (b & 63)) & 1;
}

// ---------------------------------------------------------------- units
void ForEachUnit(const std::function<bool(const UnitInfo&)>& cb) {
    if (!cb || !g.unitListHead) return;
    // Snapshot under the game's unit list lock, then run the callbacks without holding it (a callback
    // that takes SimLock would otherwise invert the game's SimLock -> unit-lock order and deadlock).
    // The buffer is reused per thread, but taken out of the thread_local for the duration of the call so a
    // callback that calls ForEachUnit again (nested) gets its own buffer instead of one resized under it.
    thread_local std::vector<UnitInfo> tlsBuf;
    std::vector<UnitInfo> buf;
    buf.swap(tlsBuf);
    const int32_t count = Rd<int32_t>(g.unitListCount, 0);
    const size_t cap = static_cast<size_t>(std::clamp<int32_t>(count, 0, 0x40000)) + 1024;
    if (buf.size() < cap) buf.resize(cap);
    const UnitOffs o{g.off.unitNext, g.off.unitId, g.off.unitDesign, g.off.unitOwner, g.off.unitPos,
                     g.off.unitFuel, g.off.unitSupply, g.off.unitStrength, g.off.unitMaxStrength,
                     g.off.unitEfficiency, g.off.unitExperience, g.off.unitMorale, g.off.unitFlags,
                     g.off.unitBranch, g.off.unitAiCat, g.off.unitBuildFlags, g.off.unitCarrier,
                     Ptr(g.designTable), g.off.designStride, g.off.designClass, g.off.designBranch};
    bool faulted = false;
    size_t n = 0;
    auto* cs = reinterpret_cast<CRITICAL_SECTION*>(g.unitListLock);
    if (cs) EnterCriticalSection(cs);
    n = WalkUnitsGuarded(Ptr(g.unitListHead), &o, buf.data(), buf.size(), &faulted);
    if (cs) LeaveCriticalSection(cs);
    if (faulted) SC_DEBUG(kCh, "ForEachUnit: fault while walking the unit list (%zu read)", n);
    for (size_t i = 0; i < n; ++i)
        if (!cb(buf[i])) break;
    if (tlsBuf.capacity() < buf.capacity()) tlsBuf.swap(buf);
}

int UnitCount() { return Rd<int32_t>(g.unitListCount, 0); }

int DesignMaxId() {
    int v = Rd<int32_t>(g.designMaxId, 0);   // RE: 'highest loaded design id' is unconfirmed
    if (v <= 0 || v > kMaxDesignId) v = kMaxDesignId;
    return v;
}

namespace {
uintptr_t DesignRecord(int id) {
    if (id < 1 || id > kMaxDesignId) return 0;
    const uintptr_t base = Ptr(g.designTable);
    return base ? base + static_cast<uint64_t>(id) * g.off.designStride : 0;
}
uintptr_t TechRecord(int id) {
    if (id < 0 || id >= TechCount()) return 0;
    const uintptr_t base = Ptr(g.techTable);
    return base ? base + static_cast<uint64_t>(id) * g.off.techStride : 0;
}
}

std::string DesignName(int id) {
    const uintptr_t d = DesignRecord(id);
    if (!d) return {};
    return Cp1252ToUtf8(ReadCString(Ptr(d + g.off.designName), 96));
}

bool DesignValid(int id) {
    const uintptr_t d = DesignRecord(id);
    return d && Ptr(d + g.off.designName) != 0;   // 'cheat spawnunit' checks qword [design] != 0
}

// ---------------------------------------------------------------- unit classification (spec section 3)
// class_branch_table (CD6B50) = {0 x7, 1 x8, 2 x6, 0, 3 x5, 0}; Design+0x12 = 4 for class 8 (missiles).
UnitCategory ClassifyUnit(bool facilityFlag, uint8_t cls, uint8_t branch) {
    if (facilityFlag || cls == 21) return UnitCategory::Facility;   // test first: class 21 maps to branch 0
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
    if (!g.milclassNames || cls < 0 || cls >= 22) return {};   // milclass_names is char*[22]
    return Cp1252ToUtf8(ReadCString(Ptr(g.milclassNames + static_cast<uint64_t>(cls) * 8), 64));
}

bool ReadDesign(int id, DesignInfo& out) {
    out = DesignInfo{};
    const uintptr_t d = DesignRecord(id);
    if (!d || Ptr(d + g.off.designName) == 0) return false;
    out.id = id;
    out.name = DesignName(id);
    out.cls = Rd<uint8_t>(d + g.off.designClass, 0xFF);
    out.branch = Rd<uint8_t>(d + g.off.designBranch, 0xFF);
    const uint32_t ec = Rd<uint32_t>(d + g.off.designFlagsEC, 0);
    const uint32_t f0 = Rd<uint32_t>(d + g.off.designFlagsF0, 0);
    out.facility = (ec & 1u) != 0;
    out.missile = (ec & 2u) != 0;
    out.noBuild = (f0 & 0x1000000u) != 0;
    out.category = ClassifyUnit(out.facility, out.cls, out.branch);
    return true;
}

int TechCount() {
    const int n = Rd<int32_t>(g.techCount, 0);
    return std::clamp(n, 0, 0x10000);
}

std::string TechName(int id) {
    if (g.off.techNameValid) {
        if (const uintptr_t t = TechRecord(id)) {
            std::string s = ReadCString(Ptr(t + g.off.techName), 96);
            if (!s.empty()) return Cp1252ToUtf8(s);
        }
    }
    {
        std::lock_guard lk(g_techNameMutex);
        if (!g_techNamesLoaded) LoadTechNamesLocked();
        auto it = g_techNames.find(id);
        if (it != g_techNames.end()) return it->second;
    }
    return "Tech " + std::to_string(id);
}

bool TechKnown(int region, int tech) {
    const uintptr_t t = TechRecord(tech);
    const uintptr_t r = RegionPtr(region);
    if (!t || !r) return false;
    const uintptr_t bits = Ptr(t + g.off.techBitset);   // lazily allocated, may be NULL
    if (!bits) return false;
    const int idx = Rd<uint16_t>(r + g.off.regionIndex, static_cast<uint16_t>(region));   // bit = Country+4 word
    if (idx < 0 || idx >= kMaxRegions) return false;
    const uint64_t word = Rd<uint64_t>(bits + static_cast<uint64_t>(idx >> 6) * 8, 0);
    return (word >> (idx & 63)) & 1;
}

MapInfo Map() {
    MapInfo m;
    const uintptr_t map = Ptr(g.activeMap);
    if (!map) return m;
    m.width = Rd<int32_t>(map + g.off.mapWidth, 0);
    m.height = Rd<int32_t>(map + g.off.mapHeight, 0);
    m.wrapX = (Rd<uint32_t>(map + g.off.mapFlags, 0) & 2u) != 0;   // +0xD8 bit1 = horizontal wrap
    m.cells = Ptr(map + g.off.mapCells);
    if (m.width <= 0 || m.height <= 0 || m.width > 100000 || m.height > 100000) m = MapInfo{};
    return m;
}

int HexOwner(int x, int y) {   // -1 for invalid coordinates
    const MapInfo m = Map();
    if (!m.cells || y < 0 || y >= m.height) return -1;
    if (m.wrapX) x = ((x % m.width) + m.width) % m.width;
    else if (x < 0 || x >= m.width) return -1;
    const uint64_t idx = static_cast<uint64_t>(y) * static_cast<uint64_t>(m.width) + static_cast<uint64_t>(x);
    return Rd<uint16_t>(m.cells + idx * g.off.cellStride + g.off.cellOwner, 0);
}

bool HoverHex(int& x, int& y) {
    if (!g.hoverHex || !Ptr(g.hoverHex)) return false;   // HexRef {grid*, hex16*, a*, b*, int16 x, int16 y, int idx}
    x = Rd<int16_t>(g.hoverHex + g.off.hexRefX, 0);
    y = Rd<int16_t>(g.hoverHex + g.off.hexRefY, 0);
    const MapInfo m = Map();
    return m.cells && y >= 0 && y < m.height && x >= 0 && x < m.width;
}

// ---------------------------------------------------------------- locks
// sim_lock is the game's CRITICAL_SECTION (22D7958) held while a slice mutates world state and around
// every queued CommandExecute(cmd,1). CRITICAL_SECTIONs are recursive, so taking it on the sim thread
// from inside a hook is fine.
SimLock::SimLock() {
    if (g.simLock) EnterCriticalSection(reinterpret_cast<CRITICAL_SECTION*>(g.simLock));
}
SimLock::~SimLock() {
    if (g.simLock) LeaveCriticalSection(reinterpret_cast<CRITICAL_SECTION*>(g.simLock));
}

} // namespace sc::game
