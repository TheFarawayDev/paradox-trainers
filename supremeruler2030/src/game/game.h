// Game layer: typed access to Supreme Ruler 2030 (v12.1.1376, build "v1348") internals.
// Everything here is resolved from data/sigs.ini (names listed in SIG NAMES below) plus the game's own
// field-descriptor tables (offsets looked up BY NAME at runtime, so most offsets survive patches).
// Background and evidence: docs/RE_NOTES.md, docs/re_findings.json.
//
// THREADING
//   * UI/Present thread: reads are fine (racy but harmless). Writes ONLY through edits (sync::Submit),
//     never directly from UI code.
//   * Sim thread: the game advances the world on its own thread (SimThreadProc). Our edit commands are
//     executed there, inside the game's CommandExecute(cmd, 1) at a lockstep tick, with the sim lock held.
//   * In single player while paused, edits are applied immediately on the UI thread under SimLock.
//
// MULTIPLAYER MODEL (from RE): the game is deterministic lockstep. Player orders are 0x58-byte
// commands queued by (execTick, seq) and executed on every PC at the same slice. Custom command types
// 0x7000-0x7FFF are carried by the game's own Steam P2P transport and ignored by the game itself.
// Paradox injects its edits as type kModCommandType through CommandCreate/CommandSubmit and
// executes them from a CommandExecute hook -> identical edits at the identical tick on every PC.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace sc::game {

/* SIG NAMES (data/sigs.ini). kind=address unless noted. RVA in brackets = v1348 value for reference.
   Globals:  world [17C9020]  clock [1849028]  ui_mode [E9BE70]  region_table [1F19D40]
             region_max_index [18494D8]  player_region_index [18494E0]  human_region_index [18494EC]
             acting_region_ptr [18495F8]  selected_region_index [178438C]  hover_hex [1784318]
             cvp_to_slot [22DAB0C]  slot_table [1F17D40]  field_tables [D06CE0]  product_names [F3D080]
             active_map [1849020]  unit_list_head [1F17CD8]  unit_list_tail [1F17CD0]  unit_list_count [1F17CE0]
             unit_list_lock [22D77F0]  unit_id_counter [1849584]  design_table [1849610] design_max_id [184909C]
             tech_table [1849620]  tech_count [1849098]  terrain_table [1849618]
             sim_lock [22D7958]  queue_lock [22D77A0]  queue_head [1F27E08]  queue_count [1F27E18]
             net_session [230F110]  mp_flag [F39674]  peer_table [1F47F88]  main_hwnd [230F6E8]
             version_major [E78340]  version_minor [E78344]  version_build [E78348]
             tick_rate [F396E8]  resume_speed_level [F396E4]  sync_check_array [2288B70]
   Functions: cmd_create [4C4D20]  cmd_submit [4C4DB0]  cmd_execute [4C5020]  game_calloc [C35690]
             game_new [C2F760]  game_free [C2F72C]  request_game_speed [532790]  sync_compare [6CB5D0]
             send_sync_checksums [6CBB00]  build_checksums [6CB7F0]  day_process [7873E0]
             slice_events [792450]  advance_days [76DE20]  colonize [7680C0]  set_hex_owner [736FB0]
             liberate [766B40]  revolt [766450]  treaty [701AA0]  spawn_units [793CA0]  create_unit [6ECC20]
             move_unit_to_hex [7F6D60]  remove_unit_from_hex [72E100]  tech_node_set [721440]
             world_recalc [BFB220]  find_unit_by_id [?]
   Values (kind=value, field offsets that are not in the descriptor tables):
             off_region_index(+4 u16) off_region_cvp(+8 u16) off_region_state(+0) off_region_master(+0x8C)
             off_relations_dip [16F10] off_relations_civ [15F10] off_relations_belli [17F10]
             off_product_block [14DA4] product_stride [150] off_war_bitset [A600] off_treaty_bitsets [1A3B0]
             clock_off_day [49C] clock_off_slice [524] clock_off_delay [528] clock_off_minutes_left [530]
             session_off_is_host [251] session_off_active [29C] session_off_local_slot [2A4]
             session_off_host_id [2E8] session_off_lobby_id [320] peer_stride [38] unit_off_* (see units)
*/

constexpr uint16_t kModCommandType = 0x7A53;   // 'zS' - our single envelope type (payload = sync envelope)

bool Init();          // after sigs::ResolveAll(); installs hooks that resolved; returns true if the core set works
void Shutdown();      // removes hooks
struct Capability {   // what resolved - the UI greys out features accordingly
    bool read = false;        // world/regions/fields readable
    bool lockstep = false;    // cmd_create/submit/execute hook working -> MP-safe edits
    bool simHooks = false;    // per-slice / per-day callbacks
    bool syncCheckHook = false;
    bool units = false, map = false, tech = false, actions = false;
};
const Capability& Caps();

// ---------------------------------------------------------------- state
struct Version { int major = 0, minor = 0, build = 0; };
Version GameVersion();                 // 12.1.1376 for the analysed build
enum class UiMode : int { Unknown = -1, Editor = 0, FrontEnd = 1, InGame = 2 };
UiMode Mode();
bool InGame();                         // Mode()==InGame && regions loaded
bool IsMultiplayer();
bool IsHost();                         // net session +0x251 (single player: true)
int  LocalSlot();
uint64_t LobbyId();
uint64_t HostSteamId();
struct NetPeer { int slot; uint8_t state; uint64_t steamId; uint16_t region; uint32_t ackSlice; std::string name; };
std::vector<NetPeer> NetPeers();       // connected (state==2) entries of the game's peer table
std::vector<uint64_t> NetPeerSteamIds();

// ---------------------------------------------------------------- clock
uint32_t Slice();                      // game minute counter (+0x524), identical on all PCs
int32_t  DayNumber();                  // +0x49C (Julian-day-like)
struct Date { int year, month, day, hour, minute; };
Date     CurrentDate();
uint32_t CommandDelay();               // lockstep delay in slices
bool     Paused();                     // tick_rate == 0
int      SpeedLevel();                 // 0..6
void     RequestSpeed(int level);      // through the game's RequestGameSpeed (lockstepped pause in MP)

// ---------------------------------------------------------------- regions (countries)
int       RegionMaxIndex();            // valid runtime indices 1..max
uintptr_t RegionPtr(int index);        // 0 if empty / invalid
bool      RegionActive(int index);     // non-null, state != 0 && != 5
int       PlayerRegion();
int       SelectedRegion();            // UI-selected target (diplomacy screen etc.)
uint16_t  RegionCvpId(int index);      // stable scenario id: use THIS in commands
int       RegionIndexFromCvp(uint16_t cvp);
std::string RegionName(int index);     // from the CVP "regionname" field (or "Region <id>")
int       RegionMaster(int index);     // 0 = independent

// ---------------------------------------------------------------- field tables
// type codes: 1 int32, 2 uint32, 3 float, 4 char*, 5 byte, 6 int16, 7 int16, 8 bit, 9 byte, 10 double
struct Field {
    std::string section;   // "CVP", "UNITS", "OOB", "GMC", ...
    std::string name;      // exact name; ':' suffix stripped for display (rawName keeps it)
    std::string rawName;
    int         type = 0;
    uint64_t    offset = 0;
    uint32_t    mask = 0;
    uint32_t    count = 1;
};
const std::vector<std::string>& Sections();
const std::vector<Field>& Fields(std::string_view section);
const Field* FindField(std::string_view section, std::string_view name);   // name with or without ':'
bool ReadField(uintptr_t record, const Field& f, int element, double& out);
bool WriteFieldRaw(uintptr_t record, const Field& f, int element, double value); // sim thread / under lock only
std::string FieldTypeName(int type);

// ---------------------------------------------------------------- convenience reads
struct RegionSummary {
    double treasury = 0, gdp = 0;
    float  gdpc = 0, civApproval = 0, milApproval = 0, techLevel = 0;
    int    defcon = 0;
    double population = 0;
};
RegionSummary Summary(int index);
int         ProductCount();             // 11 normally (0 Agriculture .. 10 Military Goods)
std::string ProductName(int p);
struct ProductState { double stock, capacity, demand; };
ProductState Product(int region, int p);
float Relation(int a, int b, int kind); // kind 0 DipRel, 1 CivRel, 2 BelliRel
bool  AtWar(int a, int b);

// ---------------------------------------------------------------- units / designs / tech / map
// Unit category for the Military page (FEATURES_SPEC section 3). Sort order = enum order.
enum class UnitCategory : uint8_t { Land = 0, Air, Naval, Missile, Other, Facility, Count };
const char* UnitCategoryName(UnitCategory c);          // "Land", "Air", "Naval", "Missiles", "Other", "Facilities"
struct UnitInfo {
    uintptr_t ptr; uint32_t id; uint16_t design; uint16_t owner; int16_t x, y;
    float strength, maxStrength, fuel, supply, efficiency, experience, morale;
    bool facility;  // +0xF4 bit13: installation (air base, town, factory...) rather than a combat unit
    // Classification (section 3). 0xFF = unknown (signature or design record missing).
    uint8_t branch = 0xFF;      // unit + unit_off_branch (= Design+0x12): 0 land 1 air 2 naval 3 other 4 missile
    uint8_t aicat = 0xFF;       // unit + unit_off_aicat  (= Design+0xD)
    uint8_t cls = 0xFF;         // Design+0x8 military class (0..27; names: UnitClassName)
    bool reserve = false;       // unit + unit_off_build_flags bit0 ("Reserve")
    bool building = false;      // unit + unit_off_build_flags bit1 ("Building": under construction / reinforcing)
    bool inTransport = false;   // carrier pointer +0x138 != 0 ("Embarked")
    UnitCategory category = UnitCategory::Other;   // ClassifyUnit(), filled by ForEachUnit
};
// Section 3 rule: facility (+0xF4 bit13 or class 21) first, then branch (fallback Design+0x12).
UnitCategory ClassifyUnit(bool facilityFlag, uint8_t cls, uint8_t branch);
std::string UnitClassName(int cls);    // milclass_names[cls] (filled at runtime; "" until a scenario loaded)
// Design summary (UI reads; sim code reads the fields itself). Flags from design_off_flags_ec / _f0.
struct DesignInfo {
    int id = 0;
    std::string name;
    uint8_t cls = 0xFF;          // Design+0x8
    uint8_t branch = 0xFF;       // Design+0x12
    bool facility = false;       // EC & 1
    bool missile = false;        // EC & 2
    bool noBuild = false;        // F0 & 0x1000000
    UnitCategory category = UnitCategory::Other;
};
bool ReadDesign(int id, DesignInfo& out);   // false if the id is out of range or the record has no name
void ForEachUnit(const std::function<bool(const UnitInfo&)>& cb);  // takes the unit list lock
int  UnitCount();
int         DesignMaxId();
std::string DesignName(int id);
bool        DesignValid(int id);
int         TechCount();
std::string TechName(int id);
bool        TechKnown(int region, int tech);
struct MapInfo { int width = 0, height = 0; bool wrapX = false; uintptr_t cells = 0; };
MapInfo Map();
int  HexOwner(int x, int y);           // region index
bool HoverHex(int& x, int& y);

// ---------------------------------------------------------------- locks
struct SimLock { SimLock(); ~SimLock(); SimLock(const SimLock&) = delete; SimLock& operator=(const SimLock&) = delete; };

// ---------------------------------------------------------------- lockstep command injection
// Queue a mod command through the game's own command queue (broadcast to all game peers over the
// game's Steam P2P link). Returns false if lockstep injection is unavailable. Must be called on the
// UI/main thread (the game's own UI issues commands from there).
bool InjectModCommand(const void* payload, uint32_t len);
// Called on the sim thread (sim lock held) when one of our commands executes (dl==1), on every PC,
// at the same slice, in (execTick, seq) order.
using ModCommandFn = void (*)(const uint8_t* payload, uint32_t len, uint32_t execSlice, uint32_t seq, uint16_t sourceRegion);
void SetModCommandHandler(ModCommandFn fn);

// ---------------------------------------------------------------- simulation callbacks (sim thread)
using SliceFn = void (*)(uint32_t slice);            // once per game minute, sim lock held, all PCs
void SetSliceCallback(SliceFn fn);
using DayFn = void (*)(int32_t day);                 // after each simulated day
void SetDayCallback(DayFn fn);
// The game's own checksum mismatch (SyncCompare found a differing byte).
using GameSyncErrorFn = void (*)(int senderRegion, int type, int mismatches);
void SetGameSyncErrorCallback(GameSyncErrorFn fn);

// ---------------------------------------------------------------- actions (sim thread / under SimLock ONLY;
// called by edit commands, never directly from UI)
namespace act {
bool SetHexOwner(int x, int y, int region);
bool AnnexRegion(int conqueror, int target);           // every hex of target -> conqueror
bool Liberate(int region);
bool Colonize(int master, int target);
bool SpawnUnits(int region, int design, int count, int x, int y, bool veteran);
bool CompleteTech(int region, int tech);
bool CompleteAllTech(int region);
bool SetRelation(int a, int b, int kind, float value, bool symmetric);
bool SetUnitField(uint32_t unitId, int fieldKind, float value); // fieldKind: 0 strength 1 fuel 2 supply 3 eff 4 exp 5 morale
bool RefillUnits(int region);                          // max strength/fuel/supply/morale/efficiency
void Recalculate();                                    // world_recalc after bulk edits
}
}
