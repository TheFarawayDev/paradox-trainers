// ModState: Paradox's replicated, deterministic "persistent modifier" state (FEATURES_SPEC 1.4).
//
// It changes ONLY inside lockstep command applies (edits: kSetRegionMods, kSetRegionModValue,
// kSetMinHexSupply, kModStateSnapshot, kSetPolicy here; kSetCheatBits, kWorldPeace, kMassWar,
// kSetWarProtection, kSetRelationLock, kSetResearchLock in the area files) and is enforced from
// sim-thread hooks / enforcers on every PC. It is not part of the savegame: cleared on a new scenario,
// kept across loads within the session; in multiplayer the host re-sends the whole state
// (kModStateSnapshot) at the first slice after every load and whenever a Paradox peer joins.
//
// Threads: the sim thread runs enforcers and hooks (sim lock held). Applies run on the sim thread in
// lockstep and on the main thread (under SimLock) in single player. Every mutation goes through Edit(),
// which takes the game's SimLock and the internal mutex; State() is for the sim thread / applies only,
// UI code uses Snapshot(). Hot hook paths use the lock-free RegionFlagsByIndex() cache.
// Implementation: mods.cpp (also the "Paradox state" and "Globals" watchdog sections).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace sc::mods {

// ---------------------------------------------------------------- per-region modifier bits
enum RegionModBit : uint32_t {
    kModInvincible          = 1u << 0,    // WP4: ApplyLosses handler
    kModNoResupply          = 1u << 1,    // WP4: unit-AI wrappers + slice refill
    kModFastMove            = 1u << 2,    // WP4: ComputeMovement / unit-AI wrappers (x3)
    kModOneDayBuild         = 1u << 3,    // WP4: CreateUnit post-hook
    kModBuildAnyDesign      = 1u << 4,    // WP4: CanRegionBuildDesign handler
    kModMaxStats            = 1u << 5,    // WP4: day enforcer
    kModAutoReinforce       = 1u << 6,    // WP4: day enforcer
    kModInstantConstruction = 1u << 7,    // WP4: day enforcer [M, experimental, host only]
    kModTreasuryFloor       = 1u << 8,    // WP2: day enforcer (value treasuryFloor)
    kModFreezeApproval      = 1u << 9,    // WP2: day enforcer (civApproval / milApproval)
    kModLockStance          = 1u << 10,   // WP2: day enforcer (stance / agenda)
    kModLockInitiative      = 1u << 11,   // WP2: day enforcer (initiative[4])
    kModAiColonize          = 1u << 12,   // WP2: day enforcer (conquestChoice)
    kModWarProtected        = 1u << 13,   // WP3: DeclareWar handler + day enforcer
};
inline constexpr uint32_t kRegionModMask = (1u << 14) - 1;     // every known bit
inline constexpr uint32_t kRegionModHostOnly = kModInstantConstruction | kModWarProtected;
inline constexpr int kRegionModCount = 14;
const char* RegionModName(int bitIndex);   // "Invincible", "No resupply needed", ... (0..13)

struct RegionMods {
    uint32_t flags = 0;
    double   treasuryFloor = 0.0;                     // kModTreasuryFloor
    float    civApproval = 0.0f, milApproval = 0.0f;  // kModFreezeApproval (0..1)
    uint8_t  stance = 0xFF, agenda = 0xFF;            // kModLockStance (0xFF = don't touch)
    uint8_t  initiative[4] = {0xFF, 0xFF, 0xFF, 0xFF};   // kModLockInitiative (0xFF = don't touch)
    uint8_t  conquestChoice = 0;                      // kModAiColonize (0 annex, 1 colonize, 2 liberate)
    bool IsDefault() const;                           // equal to RegionMods{} (entry can be removed)
};

// ---------------------------------------------------------------- policy (1.3)
enum PolicyFlag : uint8_t {
    kPolicyClientsAnyCountry = 1,   // clients may edit any country (rule Own widened)
    kPolicyAllowMapReveal    = 2,   // clients may use the local map reveal (X6)
    kPolicyAllowLocalCheats  = 4,
};
// Defaults: every category except Cheats (0x40) and Modifiers (0x80); map reveal allowed.
inline constexpr uint32_t kDefaultClientCategories = 0x3F;
inline constexpr uint8_t  kDefaultPolicyFlags = kPolicyAllowMapReveal;
struct Policy {
    uint32_t clientCategories = kDefaultClientCategories;   // edits::Category bits clients may use
    uint8_t  flags = kDefaultPolicyFlags;
};

// ---------------------------------------------------------------- globals
inline constexpr int kCheatWords = 5;   // edits::CheatWord: F3AF80, F3AF84, F3AF88, 22D79F0, 22D79F4
// MP cheat hygiene (2.1): bits owned by default in multiplayer (forced to 0 unless Paradox sets them).
// Single player: nothing owned by default, so the game's own console keeps working.
inline constexpr uint32_t kMpDefaultOwned[kCheatWords] = {0x1FFEu, 0x40C00000u, 0x481u, 0x2000000u, 0x2u};

struct WorldPeaceCursor { bool active = false; uint16_t exceptCvp = 0, i = 0, j = 0; };                 // WP3
struct MassWarCursor { bool active = false; uint16_t targetCvp = 0; uint8_t mode = 0; uint16_t i = 0; };  // WP3

struct GlobalMods {
    uint32_t ownedMask[kCheatWords] = {};   // cheat bits Paradox enforces (WP1 enforcer)
    uint32_t value[kCheatWords] = {};       // their enforced values (only bits in ownedMask matter)
    uint8_t  minHexSupply = 0;              // 0 = off (WP5 enforcer, every 60 slices)
    Policy   policy;
    WorldPeaceCursor worldPeace;
    MassWarCursor    massWar;
};

// Sorted lists (keep them sorted with the helpers below: deterministic iteration and hashing).
struct WarProtectPair { uint16_t a = 0, b = 0; };                          // unordered pair, stored a < b
struct RelationLock { uint16_t a = 0, b = 0; uint8_t kind = 0; float value = 0.0f; };   // directed a -> b
struct ResearchLock { uint16_t cvp = 0; uint8_t kind = 0; uint16_t id = 0; };           // kind 1 tech, 2 design

struct ModState {
    GlobalMods global;
    std::map<uint16_t, RegionMods> regions;         // keyed by CVP id (sorted)
    std::vector<WarProtectPair> warProtectPairs;    // sorted by (a, b)
    std::vector<RelationLock>   relationLocks;      // sorted by (a, b, kind)
    std::vector<ResearchLock>   researchLocks;      // sorted by (cvp, kind, id)
    uint32_t revision = 0;                          // bumped by every Edit (local, not hashed / serialised)
};

// ---------------------------------------------------------------- access
const ModState& State();     // sim thread (enforcers, hooks) and applies only
ModState Snapshot();         // any thread: a consistent copy (UI)
uint32_t Revision();         // any thread: changes whenever the state changed (cheap UI cache key)
Policy   CurrentPolicy();    // any thread: the replicated policy (cheap, no copy of the whole state)
// The only way to change the state: applies (sync commands) and enforcers. Takes SimLock + the mutex,
// bumps the revision and refreshes the per-index flag cache afterwards.
void Edit(const std::function<void(ModState&)>& fn);

// Lock-free per runtime-index view of RegionMods::flags (refreshed after every Edit and every slice).
// Safe from any thread, intended for hot hook paths (ApplyLosses, CanRegionBuildDesign...).
uint32_t RegionFlagsByIndex(int regionIndex);
inline bool RegionHasByIndex(int regionIndex, uint32_t bit) { return (RegionFlagsByIndex(regionIndex) & bit) != 0; }

// Helpers on a state (use inside Edit / on State()).
const RegionMods* FindRegion(const ModState& s, uint16_t cvp);
RegionMods&       RegionEntry(ModState& s, uint16_t cvp);   // creates the entry
void              PruneRegion(ModState& s, uint16_t cvp);   // erase the entry if it is back to default
bool WarProtected(const ModState& s, uint16_t a, uint16_t b);   // pair listed, or b (the target) is kModWarProtected
void SetWarProtectPair(ModState& s, uint16_t a, uint16_t b, bool on);
void SetRelationLock(ModState& s, const RelationLock& lock, bool on);           // keyed by (a, b, kind)
void SetResearchLock(ModState& s, const ResearchLock& lock, bool on);           // keyed by (cvp, kind, id)
bool ResearchLocked(const ModState& s, uint16_t cvp, uint8_t kind, uint16_t id);
void ResetToDefaults(ModState& s, bool multiplayer);   // empty state + MP hygiene ownedMask when multiplayer

// Serialisation used by kModStateSnapshot (version 1, sorted, little endian).
std::vector<uint8_t> Serialize(const ModState& s);
bool Deserialize(const std::vector<uint8_t>& blob, ModState& out, std::string& error);

// ---------------------------------------------------------------- enforcers (sim thread, every PC)
// Registration order = call order; register from the area registrars only (edits::Register, at init).
// Slice enforcers run after the game's slice events, before the watchdog checkpoint, skipped while a
// game is loading. Day enforcers run once per finished game day. Order (spec section 5):
//   slice: WP1 cheat words, WP3 peace/war cursors, WP4 NoResupply refill (%15), WP5 min hex supply (%60)
//   day:   WP2 country + government locks, WP3 protections, WP4 unit modifiers, WP6 research locks
using SliceEnforcer = void (*)(uint32_t slice);
using DayEnforcer = void (*)(int32_t day);
void AddSliceEnforcer(SliceEnforcer fn);
void AddDayEnforcer(DayEnforcer fn);
void RequestRecalc();          // from a day enforcer: one world_recalc after all day enforcers ran
bool PostLoadSlice();          // true while the slice enforcers of the first slice after a start / load run
uint32_t SnapshotsApplied();   // number of kModStateSnapshot applied on this PC (any thread)

namespace detail {
// Called by the game layer / dllmain (not by area code).
void OnGameStartSlice(uint32_t);   // hooks_game: StartGame (dl=1) - new scenario or load finished
void RunSlice(uint32_t slice);     // hooks_game: every slice (sim thread, sim lock held)
void RunDay(int32_t day);          // hooks_game: every finished day
void MainThreadTick();             // dllmain GameThreadPump: host snapshot after load / join
void OnLoadGameEnter();            // hooks_ext LoadGame detour
void OnLoadGameExit();
void RegisterCommands();           // edits::Register: 0x0801..0x0804, 0x0901
void RegisterWatchSections();      // edits::Register: "Paradox state", "Globals"
}
}
