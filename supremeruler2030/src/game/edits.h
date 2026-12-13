// Edits: every game-state change the UI can request. Each call serialises a sync command
// (regions addressed by their stable CVP id, never by runtime index or pointer) and hands it to
// sync::Submit, which applies it immediately (single player) or on every PC at the same lockstep slice
// (multiplayer). The apply functions run on the sim thread / under SimLock and call game::act,
// game::WriteFieldRaw or the game's own functions (SEH-guarded). Also registers the desync-watchdog
// hash sections.
//
// This header is the COMPLETE public surface of every feature in docs/FEATURES_SPEC.md (WP0 owns it;
// area work packages implement the declarations, they never edit this file):
//   edits.cpp            existing commands 0x0101..0x0402, permission model, registration (WP0)
//   mods.cpp             0x0801..0x0804 modifiers, 0x0901 policy, ModState (WP0, see mods.h)
//   edits_cheats.cpp     Cheats            0x0701..0x0703 + local console / map reveal     (WP1)
//   edits_country.cpp    Countries         0x0104..0x0106, 0x020A                          (WP2)
//   edits_government.cpp Government        0x0601..0x060D + government reads               (WP2)
//   edits_diplomacy.cpp  Diplomacy         0x0501..0x050C + treaty / standing reads        (WP3)
//   edits_units.cpp      Military          0x0304..0x030B + game selection                 (WP4)
//   edits_map.cpp        Map               0x0205..0x0209, 0x020B + hex reads               (WP5)
//   edits_tech.cpp       Technology        0x0403..0x0409 + tech reads                     (WP6)
// Internal helpers shared by those files: game/edits_detail.h.
//
// Conventions for every submitter below: regions are RUNTIME indices on the UI side (1..RegionMaxIndex,
// 0 where documented as "every region" / "none"); the submitter validates against the live game,
// checks Allowed() (so the UI and the apply side agree), serialises the documented payload and returns
// false with a human reason in *why if it refused before sending. Success means "queued"; the result
// appears in the sync event log. Read helpers ("views") run on the UI thread and only read memory.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sc::edits {

// ================================================================ command ids (sync envelope type)
// 0xAAnn, AA = area. 0xFFF0-0xFFFF are reserved by the sync engine. Payloads: FEATURES_SPEC section 2
// (wire::Writer raw mode, little endian). Rules / categories: kCommandRules (edits.cpp) and Allowed().
enum : uint16_t {
    // Countries (01) / territory (02)
    kSetField          = 0x0101,  // CVP field by name: region cvp, field name, element, double value
    kSetProduct        = 0x0102,  // region cvp, product, which (0 stock 1 capacity), double value
    kSetRelation       = 0x0103,  // a cvp, b cvp, kind, float, symmetric
    kAddTreasury       = 0x0104,  // u16 cvp, f64 delta                                         (2.2 C1)
    kAddProducts       = 0x0105,  // u16 cvp, i8 product (-1 all), f32 amount                    (2.2 C2)
    kRevealRegions     = 0x0106,  // u16 cvp                                                     (2.2 C3)
    kAnnex             = 0x0201,  // conqueror cvp, target cvp
    kLiberate          = 0x0202,  // region cvp
    kColonize          = 0x0203,  // master cvp, target cvp
    kPaintHexes        = 0x0204,  // region cvp, n, n * (int16 x, int16 y)
    kPaintTerrain      = 0x0205,  // u8 t, u8 unitPolicy, hexes                                  (2.6 P1)
    kSetHexResource    = 0x0206,  // u8 product, u8 level, hexes                                 (2.6 P2)
    kSetHexPopulation  = 0x0207,  // u32 pop, hexes                                              (2.6 P3)
    kSetHexLoyalty     = 0x0208,  // u16 regionCvp (0 none), hexes                               (2.6 P4)
    kTransport         = 0x0209,  // u8 op, u16 regionCvp, u8 force, hexes (ordered path)        (2.6 P5)
    kRevolt            = 0x020A,  // u16 targetCvp                                               (2.2 C5)
    kBuildFacility     = 0x020B,  // u16 ownerCvp, u16 design, i16 x, i16 y, i8 slot, u8 flags   (2.6 P6)
    // Military (03)
    kSpawnUnits        = 0x0301,  // region cvp, design, count, x, y, veteran
    kUnitField         = 0x0302,  // unit id, kind, float
    kRefillUnits       = 0x0303,  // region cvp
    kSpawnUnitsEx      = 0x0304,  // u16 cvp, u16 design, u16 count, i16 x, i16 y, u8 flags, f32 exp, f32 strFrac (2.5 M2)
    kUnitsChangeOwner  = 0x0305,  // u16 newOwnerCvp, ids                                        (2.5 M3)
    kUnitsSetField     = 0x0306,  // u8 kind, f32 value, ids                                     (2.5 M3)
    kUnitsDestroy      = 0x0307,  // ids                                                         (2.5 M3)
    kUnitsTeleport     = 0x0308,  // i16 x, i16 y, ids                                           (2.5 M3)
    kReserved0309      = 0x0309,  // reserved, never registered
    kDecimate          = 0x030A,  // u16 cvp, u8 mode, u8 killPercent                            (2.5 M4)
    kSpawnBestUnits    = 0x030B,  // u16 cvp, u8 perClass                                        (2.5 M5)
    // Technology (04)
    kCompleteTech      = 0x0401,  // region cvp, tech id
    kAllTech           = 0x0402,  // region cvp
    kGrantTech         = 0x0403,  // u16 cvp, u16 tech, u8 closeNode                             (2.7 T1)
    kRevokeTech        = 0x0404,  // u16 cvp, u16 tech                                           (2.7 T2)
    kGrantTechLevel    = 0x0405,  // u16 cvp, u8 maxLevel (0 all)                                (2.7 T3)
    kUnlockDesign      = 0x0406,  // u16 cvp, u16 design                                         (2.7 T4)
    kLockDesign        = 0x0407,  // u16 cvp, u16 design                                         (2.7 T5)
    kCopyKnown         = 0x0408,  // u16 src, u16 dst, u8 designs, u8 techs, u8 copyRegionFlags  (2.7 T6)
    kSetResearchLock   = 0x0409,  // u16 cvp, u8 kind, u16 id, u8 enable                         (2.7 T7)
    // Diplomacy (05)
    kSetTreaty         = 0x0501,  // u16 a, u16 b, u8 id, u8 enable, u8 flags                    (2.3 D1)
    kDeclareWar        = 0x0502,  // u16 a, u16 b, u8 noPenalty                                  (2.3 D2)
    kMakePeace         = 0x0503,  // u16 a, u16 b, u8 kind                                       (2.3 D3)
    kWorldPeace        = 0x0504,  // u16 exceptCvp (0 none)                                      (2.3 D4)
    kCancelTreaty      = 0x0505,  // u16 a, u16 b, u8 id (0xFF all), u8 noPenalty, u8 mutual, u8 clearMessages (2.3 D5)
    kSetSanction       = 0x0506,  // u16 a, u16 b, u8 enable                                     (2.3 D6)
    kWorldMarketMember = 0x0507,  // u16 cvp, u8 join                                            (2.3 D7)
    kSetIntegrity      = 0x0508,  // u16 cvp, u8 which, f32 v                                    (2.3 D8)
    kAdjustWarJustification = 0x0509,  // u16 owner, u16 other, f32 delta                        (2.3 D9)
    kSetWarProtection  = 0x050A,  // u16 a, u16 b (0 everyone), u8 enable                        (2.3 D10)
    kSetRelationLock   = 0x050B,  // u16 a, u16 b, u8 kind, f32 value, u8 enable, u8 symmetric   (2.3 D11)
    kMassWar           = 0x050C,  // u16 target, u8 mode                                         (2.3 D12)
    // Government (06)
    kReshuffleCabinet  = 0x0601,  // u16 cvp, u8 ministersOnly                                   (2.4 G2)
    kAppointMinister   = 0x0602,  // u16 cvp, u8 dept, i32 person                                (2.4 G3)
    kSetLeader         = 0x0603,  // u16 cvp, i32 person, u8 mode                                (2.4 G4)
    kChangeGovernment  = 0x0604,  // u16 cvp, u8 govtype, u8 mode, u8 applyEffects               (2.4 G5)
    kKillLeader        = 0x0605,  // u16 cvp                                                     (2.4 G6)
    kSetAiStance       = 0x0606,  // u16 cvp, u8 stance (0xFF keep), u8 agenda (0xFF keep)       (2.4 G7)
    kSetDefcon         = 0x0607,  // u16 cvp, u8 v                                               (2.4 G8)
    kSetAiInitiative   = 0x0608,  // u16 cvp, u8 domainMask, u8 value                            (2.4 G9)
    kSetConquestChoice = 0x0609,  // u16 cvp, u16 targetCvp (0 every target), u8 choice          (2.4 G10)
    kRegionDecision    = 0x060A,  // u16 cvp, i16 x, i16 y, u8 flag, u8 action, u16 targetCvp    (2.4 G11)
    kRenameRegion      = 0x060B,  // u16 cvp, str name (1..63 printable bytes)                   (2.4 G12)
    kSetFlag           = 0x060C,  // u16 cvp, u16 flag                                           (2.4 G13)
    kSetColor          = 0x060D,  // u16 cvp, u32 argb                                           (2.4 G14)
    // Cheats (07)
    kSetCheatBits      = 0x0701,  // u8 word, u32 mask, u32 value                                (2.1 X1)
    kPutin             = 0x0702,  // u16 playerCvp                                               (2.1 X3)
    kDemocracy         = 0x0703,  // u16 cvp (0 every region)                                    (2.1 X4)
    // Modifiers (08) - mods.cpp
    kSetRegionMods     = 0x0801,  // u16 cvp (0 every active region), u32 set, u32 clear         (1.4)
    kSetRegionModValue = 0x0802,  // u16 cvp, u8 which, f64 value                                (1.4)
    kSetMinHexSupply   = 0x0803,  // u8 level                                                    (1.4 / 2.5 M7)
    kModStateSnapshot  = 0x0804,  // u32 version (1), blob (whole ModState, sorted)              (1.4)
    // Multiplayer (09) - mods.cpp
    kSetPolicy         = 0x0901,  // u32 clientCategories, u8 flags                              (1.3)
};

void Register();   // sync::RegisterCommand for every command + watchdog sections (call once after game::Init)
void Shutdown();   // on unload, before game::Shutdown: undo local-only changes (map reveal etc.)

// ================================================================ permission model (FEATURES_SPEC 1.3)
// Rule: Own = any player for their own country, the host for any country (policy flag
// kPolicyClientsAnyCountry lets clients edit every country); Host = only the host in multiplayer;
// Local = never synced (UI-thread only). In single player everything is allowed.
enum class Rule : uint8_t { Own, Host, Local };
// Category bits (Policy::clientCategories). Clients may use a category only when the host enabled it.
enum Category : uint32_t {
    kCatCountries  = 0x01,
    kCatGovernment = 0x02,
    kCatDiplomacy  = 0x04,
    kCatMilitary   = 0x08,
    kCatMap        = 0x10,
    kCatTechnology = 0x20,
    kCatCheats     = 0x40,   // global cheats
    kCatModifiers  = 0x80,   // persistent country modifiers
    kCatAll        = 0xFF,
};
const char* CategoryName(uint32_t category);   // "Countries", ... (one bit)
// UI check, same decision the apply side makes (local player = PlayerRegion(), local host flag, the
// replicated policy). targetRegion = runtime index of the country the edit is FOR (0 = none / global).
// *why gets the tooltip text: "Host only in multiplayer", "Only for your own country", "The host has
// not allowed Map edits for other players".
bool Allowed(uint32_t category, Rule rule, int targetRegion, std::string* why = nullptr);

// Shared payload element types.
using HexList = std::vector<std::pair<int16_t, int16_t>>;   // (x, y) on the primary map
using UnitIds = std::vector<uint32_t>;                      // unit ids (unit +0x18)
inline constexpr size_t kMaxHexesPerEdit = 4096;            // hexes per command (chunk larger selections)
inline constexpr size_t kMaxUnitsPerEdit = 512;             // ids per command (chunk larger selections)

// ================================================================ existing commands (edits.cpp)
bool SetRegionField(int region, std::string_view fieldName, int element, double value, std::string* why = nullptr);
bool SetProduct(int region, int product, int which, double value, std::string* why = nullptr);
bool SetRelation(int a, int b, int kind, float value, bool symmetric, std::string* why = nullptr);
bool Annex(int conqueror, int target, std::string* why = nullptr);
bool Liberate(int region, std::string* why = nullptr);
bool Colonize(int master, int target, std::string* why = nullptr);
bool PaintHexes(int region, const std::vector<std::pair<int16_t, int16_t>>& hexes, std::string* why = nullptr);
bool SpawnUnits(int region, int design, int count, int x, int y, bool veteran, std::string* why = nullptr);
bool SetUnitField(uint32_t unitId, int kind, float value, std::string* why = nullptr);
bool RefillUnits(int region, std::string* why = nullptr);
bool CompleteTech(int region, int tech, std::string* why = nullptr);
bool CompleteAllTech(int region, std::string* why = nullptr);

// ================================================================ modifiers + policy (mods.cpp, WP0)
// Region modifier bits: mods.h (mods::kModInvincible ...). region 0 = every active region (host only).
bool SetRegionMods(int region, uint32_t set, uint32_t clear, std::string* why = nullptr);
enum ModValue : uint8_t {
    kModValTreasuryFloor = 0,   // 0..1e15
    kModValCivApproval   = 1,   // 0..1
    kModValMilApproval   = 2,   // 0..1
    kModValStance        = 3,   // 0..4
    kModValAgenda        = 4,   // 0..9
    kModValInitiativeAll = 5,   // 0..100, all four domains
    kModValInitiative0   = 6,   // 6..9: one domain (land, air, sea, 4th), 0..100
    kModValConquestChoice = 10, // 0 annex, 1 colonize, 2 liberate
};
bool SetRegionModValue(int region, int which, double value, std::string* why = nullptr);
bool SetMinHexSupply(int level, std::string* why = nullptr);           // 0 = off, 1..255 (host)
bool SendModStateSnapshot(std::string* why = nullptr);                 // host: re-send the whole state
bool ClearAllModifiers(std::string* why = nullptr);                    // host: snapshot with every modifier cleared (policy kept)
bool SetPolicy(uint32_t clientCategories, uint8_t flags, std::string* why = nullptr);   // host only; flags: mods::kPolicy*

// ================================================================ Cheats (edits_cheats.cpp, WP1)  - 2.1
enum CheatWord : int {
    kWordCheatFlags = 0,      // cheat_flags     F3AF80
    kWordCheatFlags2 = 1,     // cheat_flags2    F3AF84
    kWordCheatDipFlags = 2,   // cheat_dip_flags F3AF88
    kWordGameFlags2 = 3,      // game_flags2     22D79F0
    kWordGameFlags3 = 4,      // game_flags3     22D79F4
    kCheatWordCount = 5,
};
struct CheatBit {
    int         word;           // CheatWord
    uint32_t    bit;            // single bit mask
    const char* label;          // UI label (sentence case, ASCII)
    const char* help;           // tooltip
    bool        experimental;   // label shows an "Experimental" badge
    bool        singlePlayerOnly;   // refused in multiplayer (launchattack)
    bool        defaultOwnedInMp;   // part of the MP hygiene default ownedMask
};
const std::vector<CheatBit>& CheatBits();     // the whitelist (2.1 X1 table), in display order
const char* CheatWordName(int word);          // "cheat_flags", ...
bool        CheatWordAvailable(int word);     // its signature resolved
uint32_t    CheatWordLive(int word);          // current value in game memory (UI read; 0 if unavailable)
bool SetCheatBits(int word, uint32_t mask, uint32_t value, std::string* why = nullptr);   // host
bool Putin(int playerRegion, std::string* why = nullptr);                                  // host [M]
bool Democracy(int region, std::string* why = nullptr);                                    // 0 = every region (host)
// Local only (UI thread, never synced)
bool ConsoleAvailable(std::string* why = nullptr);       // single player and cheat_console resolved
bool RunConsoleCommand(const char* command, std::string* why = nullptr);   // X5 SP console
bool MapRevealAvailable(std::string* why = nullptr);     // display_flags resolved; MP: policy allowMapReveal
bool MapRevealed();
bool SetMapReveal(bool on, std::string* why = nullptr);  // X6 (render only)

// ================================================================ Countries (edits_country.cpp, WP2)  - 2.2
bool AddTreasury(int region, double delta, std::string* why = nullptr);              // |delta| <= 1e15
bool AddProducts(int region, int product, float amount, std::string* why = nullptr);  // product -1 = all
bool RevealRegions(int region, std::string* why = nullptr);                           // know all countries
bool Revolt(int region, std::string* why = nullptr);                                  // host [M]

// ================================================================ Government (edits_government.cpp, WP2) - 2.4
inline constexpr int kCabinetSize = 6;
struct PersonInfo {
    int         index = 0;       // 1..people_count-1
    int         type = -1;       // +4: 2 leader candidate, 0 minister candidate
    uint32_t    flags = 0;       // +0x28: 2 dead, 4 head of state, 8 excluded
    int         age = 0;         // +0x2D
    int         picnum = 0;      // +0x3C
    int         politics = 0;    // +0x40
    uint32_t    specialty = 0;   // +0x68 mask
    int         aiStance = 0;    // +0x84
    std::string name;            // "" when the name is not resolvable
};
struct GovernmentInfo {
    bool        valid = false;
    int         leader = 0, opposition = 0;      // person indices (R+0xAC / +0xAE)
    int         cabinet[kCabinetSize] = {};      // person index per department (0 = vacant)
    int         govType = 0;                     // CVP govtype (R+0x1C)
    int         aiStance = -1, aiAgenda = -1;    // off_ai_stance / -1
    int         defcon = -1;                     // raw off_defcon value (UI shows "DEFCON 5-v")
    int         initiative[4] = {-1, -1, -1, -1};
    int32_t     electionDate = 0;                // off_electiondate (day number)
    uint16_t    flag = 0;                        // off_flagnum
    uint32_t    color = 0;                       // off_region_color (ARGB)
    std::string displayName;                     // region_display_name
};
enum LeaderMode : uint8_t { kLeaderNative = 0, kLeaderDirect = 1 };
enum GovChangeMode : uint8_t { kGovFull = 0, kGovLight = 1 };
enum ConquestChoiceKind : uint8_t { kConquestAnnex = 0, kConquestColonize = 1, kConquestLiberate = 2 };
enum DecisionAction : uint8_t { kDecisionAdoptIdentity = 6, kDecisionRevertIdentity = 7 };
bool ReadGovernment(int region, GovernmentInfo& out);
bool ReadPerson(int person, PersonInfo& out);
std::vector<PersonInfo> People(int type = -1);    // -1 everyone, else only that type; living people first
int         GovTypeCount();                       // N: valid govtypes are 1..N
bool        GovTypeValid(int govType);
std::string GovTypeName(int govType);
std::string AiStanceName(int stance);             // ai_stance_names[0..4]
std::string AiAgendaName(int agenda);             // 0..9
int         ConquestChoiceOf(int region, int target);   // 0..2, -1 unknown
std::vector<uint16_t> FlagsInUse();               // flag indices some region uses (safe picks)
bool ReshuffleCabinet(int region, bool ministersOnly, std::string* why = nullptr);
bool AppointMinister(int region, int dept, int person, std::string* why = nullptr);
bool SetLeader(int region, int person, int mode, std::string* why = nullptr);
bool ChangeGovernment(int region, int govType, int mode, bool applyEffects, std::string* why = nullptr);
bool KillLeader(int region, std::string* why = nullptr);                                     // host
bool SetAiStance(int region, int stance, int agenda, std::string* why = nullptr);            // -1 = keep
bool SetDefcon(int region, int value, std::string* why = nullptr);                           // 0..4
bool SetAiInitiative(int region, uint8_t domainMask, int value, std::string* why = nullptr);  // 0..100
bool SetConquestChoice(int region, int target, int choice, std::string* why = nullptr);      // target 0 = every target
bool RegionDecision(int region, int x, int y, int flag, int action, int targetRegion, std::string* why = nullptr);
bool RenameRegion(int region, std::string_view name, std::string* why = nullptr);
bool SetFlag(int region, int flag, std::string* why = nullptr);
bool SetColor(int region, uint32_t argb, std::string* why = nullptr);

// ================================================================ Diplomacy (edits_diplomacy.cpp, WP3) - 2.3
enum TreatyFlag : uint8_t {
    kTreatyIncludePackaged = 1,
    kTreatyApplyEffects    = 2,
    kTreatySilent          = 4,
    kTreatyOneWay          = 8,
};
inline constexpr int kAllTreaties = 0xFF;            // CancelTreaty id: every treaty
enum PeaceKind : uint8_t { kPeaceTreaty = 0, kPeaceCeasefire = 1, kPeaceEndWar = 2 };
enum IntegrityKind : uint8_t { kIntegrityTreaty = 0, kIntegrityTreatyMod = 1, kIntegrityWorld = 2 };
enum MassWarMode : uint8_t { kMassWarOnTarget = 0, kMassWarByTarget = 1 };
struct TreatyInfo { int id = 0; std::string name; };
struct StandingInfo { bool valid = false; float treatyIntegrity = 0, treatyIntegrityMod = 0, worldIntegrity = 0; };
const std::vector<TreatyInfo>& Treaties();           // RTREATIES headings, ids 1..127 with a heading
bool TreatyActive(int a, int b, int id);             // a's treaty bitset id has bit b
bool Sanctioned(int a, int b);
bool IsWorldMarketMember(int region);
bool ReadStanding(int region, StandingInfo& out);
float WarJustification(int a, int b);                // Relation kind 2
bool SetTreaty(int a, int b, int id, bool enable, uint8_t flags, std::string* why = nullptr);
bool DeclareWar(int a, int b, bool noPenalty, std::string* why = nullptr);
bool MakePeace(int a, int b, int kind, std::string* why = nullptr);
bool WorldPeace(int exceptRegion, std::string* why = nullptr);                 // host; 0 = no exception
bool CancelTreaty(int a, int b, int id, bool noPenalty, bool mutual, bool clearMessages, std::string* why = nullptr);
bool SetSanction(int a, int b, bool enable, std::string* why = nullptr);
bool SetWorldMarketMember(int region, bool join, std::string* why = nullptr);
bool SetIntegrity(int region, int which, float value, std::string* why = nullptr);
bool AdjustWarJustification(int owner, int other, float delta, std::string* why = nullptr);
bool SetWarProtection(int a, int b, bool enable, std::string* why = nullptr);  // host; b 0 = nobody may attack a
bool SetRelationLock(int a, int b, int kind, float value, bool enable, bool symmetric, std::string* why = nullptr);   // host
bool MassWar(int target, int mode, std::string* why = nullptr);                // host

// ================================================================ Military (edits_units.cpp, WP4) - 2.5
enum SpawnFlag : uint8_t { kSpawnReserve = 1, kSpawnVeteran = 2, kSpawnFullSupply = 4, kSpawnDefaultHex = 8 };
enum UnitFieldKind : uint8_t {
    kUnitHealth = 0, kUnitFuel = 1, kUnitSupply = 2, kUnitEfficiency = 3,
    kUnitExperience = 4, kUnitMorale = 5, kUnitPanic = 6, kUnitArmour = 7,
};
enum DecimateMode : uint8_t { kDecimateEnemies = 0, kDecimateOwn = 1 };
bool SpawnUnitsEx(int region, int design, int count, int x, int y, uint8_t flags, float experience, float strengthFrac,
                  std::string* why = nullptr);       // experience / strengthFrac < 0 = keep the game's value
bool UnitsChangeOwner(int newOwner, const UnitIds& ids, std::string* why = nullptr);   // host
bool UnitsSetField(int kind, float value, const UnitIds& ids, std::string* why = nullptr);
bool UnitsDestroy(const UnitIds& ids, std::string* why = nullptr);
bool UnitsTeleport(int x, int y, const UnitIds& ids, std::string* why = nullptr);       // [M]
bool Decimate(int region, int mode, int killPercent, std::string* why = nullptr);       // host
bool SpawnBestUnits(int region, int perClass, std::string* why = nullptr);
UnitIds GameSelectedUnits();                          // UI thread: the game's own unit selection

// ================================================================ Map (edits_map.cpp, WP5) - 2.6
enum TerrainUnitPolicy : uint8_t { kTerrainRefuseOccupied = 0, kTerrainDestroyUnits = 1 };
enum TransportOp : uint8_t { kBuildRoad = 0, kBuildRail = 1, kTransportRemove = 2, kTransportDestroy = 3, kTransportRepair = 4 };
enum FacilityFlag : uint8_t { kFacilityInstant = 1, kFacilityWithContainer = 2, kFacilityIgnoreOwner = 4 };
inline constexpr int kRawResourceCount = 8;          // Agri, Rubber, Timber, Petroleum, Coal, Ore, Uranium, Electric [M]
struct HexDetail {
    bool     valid = false;
    int      x = 0, y = 0;
    int      owner = 0;                   // region index (cell +0)
    int      loyalty = 0;                 // region index (cell +2), 0 none
    int      terrain = 0;                 // cell[6] & 0x1F
    bool     navigable = false;           // terrain table +0x70 bit0
    uint8_t  resources[kRawResourceCount] = {};   // level 0..3 per raw product (extra +2)
    uint32_t population = 0;              // decoded
    bool     road = false, rail = false;  // slot present (cell[0xD])
    bool     roadIncomplete = false, railIncomplete = false, roadDestroyed = false, railDestroyed = false;
    uint8_t  supply = 0;                  // cell + hexcell_off_supply [M]
    int      units = 0;                   // live units on the hex
};
bool        ReadHex(int x, int y, HexDetail& out);
int         TerrainCount();               // 32
std::string TerrainName(int terrain);     // DEFAULT.TERX order
std::string RawResourceName(int product);
uint32_t    DecodePopulation(uint16_t stored);
uint16_t    EncodePopulation(uint32_t pop);
int         RoadDesign();
int         RailDesign();
int         BridgeDesign();
bool PaintTerrain(int terrain, int unitPolicy, const HexList& hexes, std::string* why = nullptr);   // host
bool SetHexResource(int product, int level, const HexList& hexes, std::string* why = nullptr);     // host
bool SetHexPopulation(uint32_t population, const HexList& hexes, std::string* why = nullptr);      // host
bool SetHexLoyalty(int region, const HexList& hexes, std::string* why = nullptr);                  // host; 0 = none
bool Transport(int op, int region, bool force, const HexList& path, std::string* why = nullptr);   // own hexes, else host
bool BuildFacility(int owner, int design, int x, int y, int slot, uint8_t flags, std::string* why = nullptr);

// ================================================================ Technology (edits_tech.cpp, WP6) - 2.7
enum ResearchLockKind : uint8_t { kResearchLockTech = 1, kResearchLockDesign = 2 };
int  TechLevel(int tech);                         // u8 Tech+1, -1 unknown
bool DesignKnown(int region, int design);         // design known bitset
std::vector<int> TechDependents(int tech);        // techs that would be lost with it (cascade preview)
std::vector<int> DesignsNeedingTech(int tech);    // designs that need it
bool GrantTech(int region, int tech, bool closeNode, std::string* why = nullptr);
bool RevokeTech(int region, int tech, std::string* why = nullptr);
bool GrantTechLevel(int region, int maxLevel, std::string* why = nullptr);        // 0 = all
bool UnlockDesign(int region, int design, std::string* why = nullptr);
bool LockDesign(int region, int design, std::string* why = nullptr);
bool CopyKnown(int src, int dst, bool designs, bool techs, bool copyRegionFlags, std::string* why = nullptr);
bool SetResearchLock(int region, int kind, int id, bool enable, std::string* why = nullptr);   // host
}
