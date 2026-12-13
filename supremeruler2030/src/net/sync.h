// Sync engine: makes trainer edits safe in multiplayer and detects/repairs desyncs.
//
// Supreme Ruler 2030 multiplayer runs the same simulation on every PC and exchanges orders, so any
// memory edit made on one PC alone desyncs the game. Paradox therefore never edits game state
// directly from the UI. Every edit is a Command that goes through this engine:
//
//   Solo (single player): Submit() queues the command; it executes on the game thread at the next pump.
//   Host / Client (all players run Paradox, connected over Steam ISteamNetworkingMessages):
//     1. The requester sends CmdRequest to the host (the host sends to itself).
//     2. The host checks permissions (allow client edits?), assigns a global sequence number and
//        broadcasts CmdCommit to every peer (including itself).
//     3. Apply modes:
//        - Safe (default): host broadcasts Barrier(T) -> every peer pauses the game and replies
//          BarrierReady when its simulation tick == T -> host broadcasts the commit -> every peer
//          applies it in sequence order, acks -> host broadcasts BarrierRelease -> everyone resumes.
//          Edits are therefore applied while every simulation is frozen at the same tick.
//        - Scheduled: commit carries execTick = hostTick + leadTicks; each peer applies it from its
//          pre-tick hook when its tick reaches execTick. Faster, needs a working sim-tick hook.
//     4. Every peer acks; peers that fail/miss are flagged and the watchdog repairs them.
//
// Desync watchdog: registered HashSections (countries, map, units, ...) produce one 64-bit hash per
// entry. Every hashIntervalTicks each peer sends per-section digests to the host; on mismatch the
// host asks for per-entry hashes of that section, pinpoints the differing entries (shown in the UI
// with a human description) and - if autoRepair is on, or the user clicks Repair - sends RepairData
// holding the host's authoritative bytes for exactly those entries, applied through the same
// barrier/commit path. The game's own "Sync Error in Entry" detector is also hooked (game module)
// and reported here via ReportGameSyncError().
//
// Every committed edit is written to the shared event log with who requested it, so all players see
// every change - this is a co-op/house-rules tool, not a way to hide edits.
// Implementation: sync.cpp. Threading: Update() and Pump() are called on the game thread; all public
// functions are safe to call from the UI (same thread in SR2030; internally guarded by a mutex).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "wire.h"

namespace sc::sync {

// ---------------------------------------------------------------- commands
struct Command {
    uint16_t             type = 0;
    std::vector<uint8_t> payload;
    uint64_t             origin = 0;    // steam id of requester (0 in solo)
    uint32_t             seq = 0;       // host-assigned (solo: local counter)
    uint64_t             execTick = 0;  // scheduled mode only
    // Lockstep only: runtime region index of the PC that queued the game command (CCommand+0x10, the
    // submitter's played country). Identical on every PC. 0 in single player and in the fallback
    // (non-lockstep) protocols, where it is unknown. Used by the apply-side permission check.
    uint16_t             sourceRegion = 0;
};
// Runs on the game thread. Must be deterministic: same payload -> same memory writes on every PC.
// 'describe' renders a one-line human description for the event log ("Set Germany treasury to $5.00B").
struct CommandType {
    uint16_t    id;
    const char* name;
    bool (*apply)(const Command& c, std::string& error);
    std::string (*describe)(const Command& c);
};
void RegisterCommand(const CommandType& t);

// Queue an edit. Returns false (with reason) if refused locally (e.g. client edits disabled, not
// connected, game not ready). In multiplayer the edit happens later on every PC simultaneously.
bool Submit(uint16_t type, std::vector<uint8_t> payload, std::string* reason = nullptr);

// ---------------------------------------------------------------- watchdog sections
struct HashSection {
    std::string name;                                            // "Countries", "Map", "Units"...
    std::function<int()> entryCount;
    std::function<uint64_t(int entry)> hashEntry;                // deterministic hash of one entry
    std::function<std::string(int entry)> describe;              // "Country 12 (Germany)"
    // Repair support (optional): serialise an entry's authoritative state / apply it.
    std::function<bool(int entry, wire::Writer& w)> snapshot;
    std::function<bool(int entry, wire::Reader& r)> restore;
};
void RegisterHashSection(HashSection s);

// ---------------------------------------------------------------- game integration
struct GameHooks {
    std::function<bool()>     inGame;        // a scenario is loaded and running/paused
    std::function<uint64_t()> tick;          // monotonic simulation tick (identical on every PC)
    std::function<bool()>     paused;
    std::function<void(bool)> setPaused;     // must be deterministic/networked by the game itself or local-only
    std::function<bool()>     gameIsMultiplayer;
    std::function<bool()>     gameIsHost;    // the game's own host flag, if known
    std::function<std::vector<uint64_t>()> gamePlayers; // steam ids of the players in the game's MP session, if known
    // LOCKSTEP TRANSPORT (preferred). Queue an opaque envelope into the game's own lockstep command
    // queue (game::InjectModCommand). The game carries it to every PC over its Steam P2P link and the
    // game layer calls OnLockstepCommand on every PC at the same slice. Called on the main thread.
    std::function<bool(const void* data, uint32_t len)> injectCommand;
    std::function<uint64_t()> gameHostSteamId;  // the game's host CSteamID (MP), 0 if unknown
};
void SetGameHooks(GameHooks h);

void Init();
void Shutdown();
void Update();       // every frame, game thread: networking, timeouts, barriers, watchdog scheduling
void PreTick();      // from the simulation pre-tick hook (if available): scheduled commands
void ReportGameSyncError(int fromPlayer, int type, int entry, int ours, int theirs); // from the game hook

// Lockstep entry points, called by the game layer ON THE SIM THREAD with the game's sim lock held:
//  - OnLockstepCommand: one of our envelopes executed by the game's CommandExecute at 'slice' (same on
//    every PC, in (slice, seq) order). Must apply deterministically: never consult local-only state
//    (settings, UI, peers) to decide whether/how to apply.
//  - OnSimSlice: every simulated game minute. Used for deterministic watchdog checkpoints: when
//    slice % Config().checkpointSlices == 0 every PC hashes all sections at exactly the same state,
//    stores per-entry hashes (last 8 checkpoints) and Update() later exchanges digests over Steam.
//    'sourceRegion' = the game command's source region (CCommand+0x10), copied into Command::sourceRegion.
void OnLockstepCommand(const uint8_t* data, uint32_t len, uint32_t slice, uint32_t seq, uint16_t sourceRegion = 0);
void OnSimSlice(uint32_t slice);

// ---------------------------------------------------------------- session control (UI)
enum class Role : uint8_t { Solo, Host, Client };
// Lockstep: edits ride the game's own command queue (requires injectCommand + game MP session).
//           Roles follow the game automatically (game host = Paradox host), peers = game players.
// Safe / Scheduled: Paradox's own Steam-message protocol (fallback when lockstep is unavailable).
enum class ApplyMode : uint8_t { Safe, Scheduled, Lockstep };
struct Settings {
    ApplyMode mode = ApplyMode::Lockstep;
    uint32_t  checkpointSlices = 60;     // lockstep watchdog: checkpoint every N game minutes
    uint32_t  leadTicks = 4;
    bool      allowClientEdits = true;   // host setting, broadcast in Welcome
    bool      requireAllPeers  = true;   // refuse edits while a peer is missing/mismatched
    uint32_t  hashIntervalSec  = 10;     // watchdog cadence (wall clock, checked against ticks)
    bool      autoRepair = true;
    bool      pauseOnDesync = true;
    int       channel = wire::kChannel;
};
Settings& Config();      // persisted via cfg ("sync.*") by Save/LoadSettings
void LoadSettings();
void SaveSettings();

bool Host();                                   // become host; peers come from the game or are invited
bool Join(uint64_t hostSteamId);               // connect to a host
void Leave();
void InvitePeer(uint64_t steamId);             // host: add a peer (sends Hello)
Role CurrentRole();
uint64_t HostId();
uint32_t SessionId();

struct Peer {
    uint64_t    id;
    std::string name;
    bool        connected;       // handshake complete
    bool        compatible;      // same protocol, game build and signature fingerprint
    std::string incompatibleReason;
    int         pingMs;
    uint64_t    lastTick;        // from heartbeat
    double      lastSeen;        // seconds (NowSeconds)
    uint32_t    lastAckSeq;
    bool        inSync;          // last watchdog comparison matched
};
std::vector<Peer> Peers();

struct Stats {
    uint32_t committed = 0, applied = 0, failed = 0, rejected = 0;
    uint32_t hashChecks = 0, mismatches = 0, repairs = 0, gameSyncErrors = 0;
    double   lastHashCheck = 0;
    bool     barrierActive = false;
};
Stats GetStats();

struct Divergence {
    std::string section;
    int         entry;
    std::string description;
    uint64_t    hostHash, peerHash;
    uint64_t    peer;
    uint64_t    tick;
    bool        repaired;
};
std::vector<Divergence> Divergences();   // most recent first, capped
void RepairNow();                        // host: repair all open divergences
void CheckNow();                         // host: run a watchdog round immediately

struct EventLine {
    double      time;
    std::string who;      // persona name
    std::string text;
    uint8_t     kind;     // 0 info, 1 edit, 2 warning, 3 error
};
std::vector<EventLine> Events(size_t max = 500);
}
