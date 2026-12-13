// Internal to the game module (game.cpp, fields.cpp, hooks_game.cpp, actions.cpp).
// Resolved addresses/offsets are cached once by game::Init() (from sigs::Get) and are read-only
// afterwards, so every thread may read them without locking.
#pragma once
#include "game/game.h"
#include "core/core.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace sc::game::detail {

inline constexpr const char* kCh = "game";
inline constexpr int kMaxRegions = 1024;          // Region*[1024] (region_table), bitsets are 1024 bits
inline constexpr int kCvpMapSize = 0x3264;        // u16 cvp_to_slot[0x3264]
inline constexpr int kMaxDesignId = 0x55EF;       // UNITS loader rejects ids > 0x55EF
inline constexpr int kPeerCount = 32;
inline constexpr uint32_t kCmdSize = 0x58;        // CCommand size (cmd_create writes +4 = 0x58)

struct Offsets {
    // CRegion
    uint64_t regionState = 0x0, regionIndex = 0x4, regionCvp = 0x8, regionMaster = 0x8C;
    uint64_t relDip = 0x16F10, relCiv = 0x15F10, relBelli = 0x17F10;
    uint64_t productBlock = 0x14DA4, productStride = 0x150;
    uint64_t warBitset = 0xA600, treatyBitsets = 0x1A3B0;
    uint64_t gdp = 0x14C48;                       // double, no field descriptor
    // GameClock (clock)
    uint64_t clockDay = 0x49C, clockSlice = 0x524, clockDelay = 0x528, clockMinutesLeft = 0x530;
    // CNetSession (net_session)
    uint64_t sessIsHost = 0x251, sessActive = 0x29C, sessLocalSlot = 0x2A4, sessHostId = 0x2E8, sessLobbyId = 0x320;
    // PeerEntry (peer_table)
    uint64_t peerStride = 0x38, peerState = 0x0, peerSteamId = 0x4, peerRegion = 0x2, peerAck = 0xC, peerName = 0x18;
    // CUnit
    uint64_t unitNext = 0x10, unitId = 0x18, unitDesign = 0x1C, unitOwner = 0x1E, unitPos = 0x48;
    uint64_t unitFuel = 0x80, unitSupply = 0x84, unitStrength = 0x90, unitMaxStrength = 0x94;
    uint64_t unitEfficiency = 0x9C, unitExperience = 0xA0, unitMorale = 0xA4, unitFlags = 0xF4;
    // CUnit classification (FEATURES_SPEC section 3; optional sigs unit_off_branch / _aicat / _build_flags)
    uint64_t unitBranch = 0x225, unitAiCat = 0x224, unitBuildFlags = 0x1CC, unitCarrier = 0x138;
    // UnitDesign / Tech
    uint64_t designStride = 0x168, designName = 0x0, designFuelCap = 0x78, designSupplyCap = 0x80;
    uint64_t designClass = 0x8, designBranch = 0x12, designFlagsEC = 0xEC, designFlagsF0 = 0xF0;
    uint64_t techStride = 0x88, techBitset = 0x50;
    uint64_t techName = 0; bool techNameValid = false;   // no char* name in Tech (names live in the TTRX file)
    // Research list heads: world + this + regionIndex*24 (struct{node* head; pad[16]})
    uint64_t researchHeads = 0x758D40, researchStride = 24;
    // Map / cell
    uint64_t mapCells = 0x0, mapExtra = 0x8, mapUnits = 0x10, mapWidth = 0x80, mapHeight = 0x84, mapCount = 0x88, mapFlags = 0xD8;
    uint64_t cellStride = 0x10, cellOwner = 0x0;
    // HexRef (hover_hex struct, also the stack locator used by set_hex_owner)
    uint64_t hexRefX = 0x20, hexRefY = 0x22;
};

struct Addr {
    uintptr_t base = 0;
    // globals
    uintptr_t world = 0, clock = 0, uiMode = 0, regionTable = 0, regionMaxIndex = 0, playerRegionIndex = 0;
    uintptr_t humanRegionIndex = 0, actingRegionPtr = 0, selectedRegionIndex = 0, hoverHex = 0;
    uintptr_t cvpToSlot = 0, slotTable = 0, fieldTables = 0, productNames = 0, activeMap = 0;
    uintptr_t unitListHead = 0, unitListTail = 0, unitListCount = 0, unitListLock = 0, unitIdCounter = 0;
    uintptr_t designTable = 0, designMaxId = 0, techTable = 0, techCount = 0, terrainTable = 0;
    uintptr_t simLock = 0, queueLock = 0, queueHead = 0, queueCount = 0;
    uintptr_t netSession = 0, mpFlag = 0, peerTable = 0, mainHwnd = 0;
    uintptr_t versionMajor = 0, versionMinor = 0, versionBuild = 0;
    uintptr_t tickRate = 0, resumeSpeedLevel = 0, syncCheckArray = 0, syncCheckCount = 0;
    // functions
    uintptr_t cmdCreate = 0, cmdSubmit = 0, cmdExecute = 0, gameCalloc = 0, gameNew = 0, gameFree = 0;
    uintptr_t requestGameSpeed = 0, syncCompare = 0, dayProcess = 0, sliceEvents = 0, advanceDays = 0;
    uintptr_t colonize = 0, setHexOwner = 0, liberate = 0, spawnUnits = 0, techNodeSet = 0, worldRecalc = 0;
    uintptr_t milclassNames = 0;     // optional (Features): char*[22] class names, filled at runtime
    Offsets off;
};

extern Addr g;                       // filled by Init() before any hook is enabled; read-only afterwards
extern std::atomic<bool> g_ready;    // Init() completed
extern Capability g_caps;

// ---------------------------------------------------------------- helpers (game.cpp)
inline uintptr_t Ptr(uintptr_t addr) { return addr ? mem::ReadOr<uintptr_t>(addr, 0) : 0; }
template <class T> inline T Rd(uintptr_t addr, T def) { return addr ? mem::ReadOr<T>(addr, def) : def; }
std::string ReadCString(uintptr_t p, size_t maxLen = 128);   // SEH-guarded; "" on failure
std::string TitleCase(std::string s);
bool SimLockHeldByThisThread();
bool CriticalSectionLooksValid(uintptr_t addr);   // SEH-guarded sanity check of a game CRITICAL_SECTION

// ---------------------------------------------------------------- hooks (hooks_game.cpp)
void InstallHooks();                 // called by Init after the addresses are cached; fills hook caps
void RemoveHooks();                  // called by Shutdown
bool HookActive(const char* which);  // "cmd", "slice", "day", "sync"
bool OnSimThread();                  // true on the thread that runs the game's slices (known after the first slice)

// ---------------------------------------------------------------- extension hooks (hooks_ext.cpp)
void InstallExtHooks();              // called by Init after InstallHooks
void RemoveExtHooks();               // called by Shutdown (before RemoveHooks)

// ---------------------------------------------------------------- fields (fields.cpp)
void InitFieldTables();              // attempt the first build (retried lazily if the tables look empty)
bool FieldTablesReady();
}
