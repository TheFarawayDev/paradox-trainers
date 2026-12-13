// Internal seam of the sync engine, used by tools/tests/sync_tests.cpp to run several engines in one
// process over an in-memory message bus (no Steam), plus read-only lockstep diagnostics for the
// Multiplayer page (GetLockstepStatus). No other production code includes this header.
// Implementation: sync.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "net/steam.h"
#include "net/sync.h"

namespace sc::sync::detail {

// Everything the engine needs from the outside world. Unset optional members fall back to the real
// services (steam::FriendName / PingMs / Accept, NowSeconds, sigs::Fingerprint, mem::Game().timestamp).
struct Transport {
    std::function<bool(uint64_t to, const void* data, size_t n)> send;      // required
    std::function<int(std::vector<steam::Message>& out)>          receive;   // required: append, return count
    std::function<uint64_t()>                                     localId;   // required
    std::function<std::string(uint64_t id)> name;          // optional persona lookup
    std::function<int(uint64_t id)>         ping;          // optional, ms or -1
    std::function<void(uint64_t id)>        accept;        // optional session accept
    std::function<double()>                 now;           // optional clock in seconds
    std::function<uint64_t()>               fingerprint;   // optional signature fingerprint
    std::function<uint32_t()>               gameBuild;     // optional game build timestamp
};

// Route the default engine through 't' (copied). nullptr restores the Steam transport.
void SetTransportForTests(const Transport* t);

class Engine;
Engine* CreateEngineForTests(const Transport& t);
void    DestroyEngineForTests(Engine* e);
// Make the public sc::sync API operate on 'e' (nullptr = default engine). Returns the previous one.
Engine* SetCurrentEngineForTests(Engine* e);

// ---------------------------------------------------------------- lockstep diagnostics (UI, main thread)
struct LockstepPlayer {
    uint64_t    id = 0;
    std::string name;
    bool        self = false;
    bool        gameHost = false;
    bool        paradox = false;      // answered the side-channel handshake
    bool        compatible = false;      // same protocol, Paradox version, game build, signatures
    std::string reason;                  // why not (missing / incompatible)
    bool        compared = false;        // host view: a checkpoint of this player was compared
    uint32_t    lastComparedSlice = 0;
    bool        inSync = true;           // last comparison matched (true when never compared)
};
struct LockstepStatus {
    bool     available = false;          // the game layer can inject commands (GameHooks::injectCommand)
    bool     gameMultiplayer = false;    // the game is in a multiplayer session
    bool     preferred = false;          // the player's Apply-edits setting is Lockstep
    bool     active = false;             // edits travel through the game's command queue right now
    Role     role = Role::Solo;
    uint64_t gameHost = 0;               // the game's host (0 = unknown / single player)
    std::vector<LockstepPlayer> players; // us + the game's players (empty in single player)
    bool     haveSlice = false;
    uint32_t lastSlice = 0;              // last simulated slice seen by OnSimSlice
    uint32_t checkpointSlices = 0;
    bool     haveCheckpoint = false;
    uint32_t lastCheckpointSlice = 0;
    uint32_t checkpoints = 0;            // in the ring (max 8)
    bool     hostCompared = false;       // client: compared with the host's broadcast digests
    uint32_t hostComparedSlice = 0;
    bool     inSyncWithHost = true;
    uint32_t commandsApplied = 0, commandsFailed = 0, commandsIgnored = 0;
    uint32_t pendingRepairs = 0;         // host: entries waiting for their repair to execute
    std::string blockReason;             // why Submit() would refuse right now ("" = edits allowed)
};
LockstepStatus GetLockstepStatus();
} // namespace sc::sync::detail
