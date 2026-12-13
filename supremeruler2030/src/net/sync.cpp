// Sync engine (see sync.h for the protocol overview).
//
// Design notes
// - All state lives in detail::Engine; the public sc::sync API forwards to the current engine (the
//   default one in production, test engines in tools/tests/sync_tests.cpp).
// - The host is also a participant of its own session: anything the host "sends to everyone" is also
//   delivered to itself through a loopback queue, so commits, barriers and hash rounds run through
//   exactly the same code on every PC.
// - Watchdog rounds are barrier-free by default: the host picks T = its current tick and every peer
//   hashes when its own tick == T (from PreTick when the sim hook exists, otherwise from Update -
//   both observe the state between tick T and T+1). Nobody toggles the game's pause, so a round is
//   invisible. Only if some peer missed T (it was already past it) does the host retry once with a
//   pausing barrier (host pauses, T = host tick, peers stop at T in lockstep). Per-entry hashes are
//   cached with the round, so detail requests after the round are answered from that snapshot.
// - Nothing here blocks: every wait is a state machine advanced by Update()/PreTick().
//
// Lockstep transport (ApplyMode::Lockstep, preferred whenever the game layer provides injectCommand
// and the game is in a multiplayer session)
// - Roles follow the game: the game's host is the Paradox host, every other game player a client.
//   The Hello/Welcome side channel (ISteamNetworkingMessages) only establishes who runs Paradox,
//   compatibility and the host's rules; edits never travel over it.
// - Submit() wraps the edit in an envelope ('SCE1', version, type, origin, origin-local seq, payload)
//   and queues it into the game's own lockstep command queue. The game executes it on every PC at the
//   same slice and calls OnLockstepCommand on the sim thread, where it is applied unconditionally
//   (never gated on local settings/peers/UI state - that would be a desync by itself).
// - Watchdog: every checkpointSlices slices OnSimSlice hashes all sections on every PC at exactly the
//   same simulation state (ring of 8 checkpoints). Clients report digests to the host over the side
//   channel; the host drills into differing sections (buckets, then entries) and repairs them by
//   snapshotting its own entries on the sim thread and injecting repair commands through the same
//   lockstep queue, so every PC (host included) restores identical bytes at the same slice. The host
//   also broadcasts its digests so clients can show "in sync with the host at slice N".
// - Threads: OnLockstepCommand / OnSimSlice run on the sim thread with the game's sim lock held. They
//   never take mu_ (the main-thread lock): they use regMu_ (command/section registry), simMu_
//   (checkpoints, repair buffers), evMu_ (event log) and nameMu_ (persona cache). injectCommand is
//   always called without any engine lock held. PreTick (also sim thread, from the slice callback) only
//   ever TRIES mu_ for ~2 ms and skips the slice otherwise, so the main thread may hold mu_ while it
//   waits for the game's sim lock (game hooks, edits through game::act::*) without a lock-order cycle.
#include "net/sync.h"
#include "net/sync_detail.h"
#include "net/steam.h"
#include "net/wire.h"
#include "core/core.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#ifndef SC_VERSION_STRING
#define SC_VERSION_STRING "1.1.0"
#endif

namespace sc::sync {
namespace {

constexpr uint16_t kRepairType = 0xFFF0;           // internal: restore entries from host snapshot
constexpr uint16_t kCheckpointType = 0xFFF1;       // internal (lockstep): every PC checkpoints at the next slice
constexpr uint16_t kFirstReservedType = 0xFFF0;    // 0xFFF0-0xFFFF are reserved for the engine
constexpr const char* kVersion = SC_VERSION_STRING;

constexpr double kHeartbeatSec      = 1.0;
constexpr double kPeerTimeoutSec    = 10.0;
constexpr double kBarrierTimeoutSec = 5.0;
constexpr double kAckTimeoutSec     = 5.0;
constexpr double kPauseWaitSec      = 2.0;
constexpr double kHashRoundSec      = 10.0;
constexpr double kDetailTimeoutSec  = 10.0;
constexpr double kHelloRetrySec     = 2.0;
constexpr double kJoinTimeoutSec    = 20.0;
constexpr double kInviteRetrySec    = 3.0;
constexpr double kInviteTimeoutSec  = 30.0;
constexpr double kAcceptPollSec     = 2.0;
constexpr double kAutoInviteSec     = 2.0;
constexpr double kCheckRequestGap   = 3.0;

constexpr size_t   kMaxEvents         = 1000;
constexpr size_t   kMaxDivergences    = 200;
constexpr size_t   kMaxQueue          = 256;
constexpr size_t   kMaxPendingCommits = 4096;
constexpr size_t   kMaxPayload        = 64 * 1024;
constexpr size_t   kMaxPacket         = 600 * 1024;
constexpr size_t   kMaxRepairPayload  = 384 * 1024;
constexpr size_t   kMaxSections       = 64;
constexpr size_t   kMaxRoster         = 64;
constexpr size_t   kMaxTargets        = 64;
constexpr size_t   kMaxRepairsInFlight = 256;
constexpr double   kGapTimeoutSec     = 8.0;      // client: skip a missing seq after this long
constexpr double   kBacklogWaitSec    = 15.0;     // host: max wait for own scheduled edits before a barrier
constexpr int      kMaxSectionEntries = 1 << 22;
constexpr uint32_t kBatchMax          = 32;
constexpr uint32_t kDetailMax         = 16384;    // hashes per HashDetailReply (128 KB)
constexpr uint32_t kBucketSize        = 1024;     // entries per level-1 bucket
constexpr uint32_t kMaxDetailBuckets  = 8;        // level-0 drill-downs per mismatching section
constexpr uint32_t kUnavailable       = 0xFFFFFFFFu;
constexpr int      kMaxRepairAttempts = 3;

// Lockstep envelope: u32 magic, u8 version, u16 type, u64 origin, u32 originLocalSeq, blob payload.
constexpr uint32_t kEnvMagic          = 0x31454353;   // "SCE1"
constexpr uint8_t  kEnvVersion        = 1;
constexpr size_t   kEnvHeader         = 4 + 1 + 2 + 8 + 4 + 4;
constexpr size_t   kMaxLockstepPayload = 100000;      // game packets max 0x1D4C0 incl. its 0x58 header
constexpr size_t   kRepairChunk       = 90 * 1024;    // repair payload per lockstep command
constexpr size_t   kCheckpointRing    = 8;
constexpr size_t   kMaxPendingReports = 8;            // per peer, waiting for the host to reach the slice
constexpr double   kLsRepairTimeoutSec = 30.0;        // forget a repair that never executed
constexpr double   kNamePrefetchSec   = 2.0;
constexpr double   kAbsentGraceSec    = 3.0;          // game player list blink tolerance
constexpr int64_t  kMaxReportLead     = 1440;         // slices: a report further ahead is from a replaced game

enum class Purpose : uint8_t { Commit = 0, Hash = 1 };
enum : uint8_t { kHelloJoin = 0, kHelloInvite = 1, kHelloLockstep = 2 };
enum : uint8_t { kNoticeText = 0, kNoticeCheck = 1 };
enum : uint8_t { kEvInfo = 0, kEvEdit = 1, kEvWarn = 2, kEvError = 3 };

std::string Clip(std::string s, size_t max) {
    if (s.size() > max) s.resize(max);
    for (char& c : s)
        if ((unsigned char)c < 0x20) c = ' ';
    return s;
}

std::string Fmt(const char* fmt, va_list ap) {
    char buf[1024];
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    return buf;
}

std::string IdText(uint64_t id) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%llu", (unsigned long long)id);
    return buf;
}

ApplyMode ModeFromInt(int v) {
    return v == (int)ApplyMode::Safe ? ApplyMode::Safe : v == (int)ApplyMode::Scheduled ? ApplyMode::Scheduled
                                                                                       : ApplyMode::Lockstep;
}

uint32_t ClampCheckpoint(int64_t v) { return (uint32_t)std::clamp<int64_t>(v, 1, 100000); }

void WriteSettings(wire::Writer& w, const Settings& s) {
    w.u8((uint8_t)s.mode).u32(s.leadTicks).u8(s.allowClientEdits ? 1 : 0).u8(s.requireAllPeers ? 1 : 0)
     .u32(s.hashIntervalSec).u8(s.autoRepair ? 1 : 0).u8(s.pauseOnDesync ? 1 : 0).u32(s.checkpointSlices);
}

// Reads the host-controlled subset into 's' (channel stays local).
bool ReadSettings(wire::Reader& r, Settings& s) {
    const uint8_t  mode = r.u8();
    const uint32_t lead = r.u32();
    const uint8_t  allow = r.u8(), requireAll = r.u8();
    const uint32_t interval = r.u32();
    const uint8_t  autoRepair = r.u8(), pauseOnDesync = r.u8();
    const uint32_t checkpoint = r.u32();
    if (!r.ok()) return false;
    s.mode = ModeFromInt(mode);
    s.checkpointSlices = ClampCheckpoint(checkpoint);
    s.leadTicks = std::clamp<uint32_t>(lead, 1, 1000);
    s.allowClientEdits = allow != 0;
    s.requireAllPeers = requireAll != 0;
    s.hashIntervalSec = std::min<uint32_t>(interval, 3600);
    s.autoRepair = autoRepair != 0;
    s.pauseOnDesync = pauseOnDesync != 0;
    return true;
}

uint64_t DigestOf(const uint64_t* p, size_t n) {
    const uint64_t h = Fnv1a(p, n * sizeof(uint64_t));
    const uint64_t count = n;
    return Fnv1a(&count, sizeof count, h);
}

struct Envelope {
    uint16_t             type = 0;
    uint64_t             origin = 0;
    uint32_t             localSeq = 0;
    std::vector<uint8_t> payload;
};

std::vector<uint8_t> BuildEnvelope(uint16_t type, uint64_t origin, uint32_t localSeq, const std::vector<uint8_t>& payload) {
    wire::Writer w;
    w.u32(kEnvMagic).u8(kEnvVersion).u16(type).u64(origin).u32(localSeq).blob(payload);
    return std::move(w.raw());
}

// Strict: bounds-checked, exact consumption. Identical input -> identical verdict on every PC.
bool ParseEnvelope(const uint8_t* data, uint32_t len, Envelope& e, const char*& why) {
    if (!data || len < kEnvHeader) { why = "too short"; return false; }
    if (len > kEnvHeader + kMaxLockstepPayload) { why = "too large"; return false; }
    wire::Reader r(data, len);
    const uint32_t magic = r.u32();
    const uint8_t version = r.u8();
    e.type = r.u16();
    e.origin = r.u64();
    e.localSeq = r.u32();
    if (!r.ok()) { why = "truncated header"; return false; }
    if (magic != kEnvMagic) { why = "bad magic"; return false; }
    if (version != kEnvVersion) { why = "unsupported envelope version"; return false; }
    e.payload = r.blob(kMaxLockstepPayload);
    if (!r.ok()) { why = "bad payload length"; return false; }
    if (!r.done()) { why = "trailing bytes"; return false; }
    return true;
}
} // namespace

namespace detail {

class Engine {
public:
    Engine() = default;
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // ------------------------------------------------------------ setup
    void setTransport(const Transport* t) {
        Lock lock(mu_);
        if (t) { tr_ = *t; test_ = true; }
        else   { tr_ = Transport{}; test_ = false; }
    }

    void registerCommand(const CommandType& t) {
        Lock lock(mu_);
        std::lock_guard<std::mutex> reg(regMu_);
        if (t.id >= kFirstReservedType || !t.apply) {
            SC_ERROR("sync", "RegisterCommand: invalid command type %u", (unsigned)t.id);
            return;
        }
        types_[t.id] = t;
    }

    void registerSection(HashSection s) {
        Lock lock(mu_);
        std::lock_guard<std::mutex> reg(regMu_);
        if (!s.entryCount || !s.hashEntry || sections_.size() >= kMaxSections) {
            SC_ERROR("sync", "RegisterHashSection: invalid section '%s'", s.name.c_str());
            return;
        }
        for (auto& existing : sections_)
            if (existing.name == s.name) { existing = std::move(s); return; }
        sections_.push_back(std::move(s));
    }

    void setHooks(GameHooks h) { Lock lock(mu_); hooks_ = std::move(h); }

    void init() {
        Lock lock(mu_);
        loadSettings();
        if (!test_) steam::Init();
        initialised_ = true;
        SC_INFO("sync", "Sync engine ready (protocol %u, Paradox %s)", (unsigned)wire::kProtocol, kVersion);
    }

    void shutdown() {
        Lock lock(mu_);
        if (role_ != Role::Solo) leaveLocked("Paradox unloaded");
        initialised_ = false;
    }

    Settings& config() { return cfg_; }

    void loadSettings() {
        Lock lock(mu_);
        Settings s;
        // sync.mode: 0 Safe, 1 Scheduled, 2 Lockstep. Before lockstep existed (sync.mode_rev < 2) the
        // stored 0 was simply the old default, so it is upgraded to the new default.
        int mode = cfg::GetInt("sync.mode", (int)ApplyMode::Lockstep);
        if (cfg::GetInt("sync.mode_rev", 1) < 2 && mode == (int)ApplyMode::Safe) mode = (int)ApplyMode::Lockstep;
        s.mode = ModeFromInt(mode);
        s.checkpointSlices = ClampCheckpoint(cfg::GetInt("sync.checkpoint_slices", 60));
        s.leadTicks = (uint32_t)std::clamp(cfg::GetInt("sync.lead", 4), 1, 1000);
        s.allowClientEdits = cfg::GetBool("sync.allow_client_edits", true);
        s.requireAllPeers = cfg::GetBool("sync.require_all", true);
        s.hashIntervalSec = (uint32_t)std::clamp(cfg::GetInt("sync.hash_interval", 10), 0, 3600);
        s.autoRepair = cfg::GetBool("sync.auto_repair", true);
        s.pauseOnDesync = cfg::GetBool("sync.pause_on_desync", true);
        s.channel = cfg::GetInt("sync.channel", wire::kChannel);
        if (role_ == Role::Client && haveLocalSaved_) {
            localSaved_ = s;            // host values stay active until we leave
            cfg_.channel = s.channel;
        } else {
            cfg_ = s;
        }
    }

    void saveSettings() {
        Lock lock(mu_);
        // A client shows the host's settings; persist the player's own values instead.
        Settings s = (role_ == Role::Client && haveLocalSaved_) ? localSaved_ : cfg_;
        s.channel = cfg_.channel;
        cfg::SetInt("sync.mode", (int)s.mode);
        cfg::SetInt("sync.mode_rev", 2);
        cfg::SetInt("sync.checkpoint_slices", (int)s.checkpointSlices);
        cfg::SetInt("sync.lead", (int)s.leadTicks);
        cfg::SetBool("sync.allow_client_edits", s.allowClientEdits);
        cfg::SetBool("sync.require_all", s.requireAllPeers);
        cfg::SetInt("sync.hash_interval", (int)s.hashIntervalSec);
        cfg::SetBool("sync.auto_repair", s.autoRepair);
        cfg::SetBool("sync.pause_on_desync", s.pauseOnDesync);
        cfg::SetInt("sync.channel", s.channel);
        cfg::Save();
    }

    // ------------------------------------------------------------ edits
    bool submit(uint16_t type, std::vector<uint8_t> payload, std::string* reason) {
        std::vector<uint8_t> envelope;
        std::function<bool(const void*, uint32_t)> inject;
        {
            Lock lock(mu_);
            auto refuse = [&](std::string why) {
                stats_.rejected++;
                if (reason) *reason = std::move(why);
                return false;
            };
            if (type >= kFirstReservedType) return refuse("Reserved command type");
            if (!types_.count(type)) return refuse("Unknown command type");
            if (lsWant_ || ls_) {
                if (payload.size() > kMaxLockstepPayload)
                    return refuse("Edit is too large for the game's command queue (" + std::to_string(payload.size()) +
                                  " bytes, the limit is " + std::to_string(kMaxLockstepPayload) + ")");
                if (!inGame()) return refuse("No game is loaded");
                if (!ls_) return refuse("Waiting for the game to report its multiplayer host");
                std::string why;
                if (!lsAllows(why)) return refuse(why);
                envelope = BuildEnvelope(type, self_, ++lsLocalSeq_, payload);
                inject = hooks_.injectCommand;
            } else {
                return submitFallback(type, std::move(payload), refuse);
            }
        }
        // Outside the engine lock: the game may take its own locks while queueing the command.
        bool ok = false;
        try {
            ok = inject && inject(envelope.data(), (uint32_t)envelope.size());
        } catch (...) {
            ok = false;
        }
        Lock lock(mu_);
        if (!ok) {
            stats_.rejected++;
            if (reason) *reason = "The game did not accept the command (its multiplayer command queue is unavailable)";
            event(kEvError, "Paradox", "The game's command queue refused an edit");
            return false;
        }
        stats_.committed++;
        return true;
    }

    template <class Refuse>
    bool submitFallback(uint16_t type, std::vector<uint8_t> payload, Refuse& refuse) {
        if (payload.size() > kMaxPayload) return refuse("Edit is too large");
        if (!inGame()) return refuse("No game is loaded");

        Command c;
        c.type = type;
        c.payload = std::move(payload);
        switch (role_) {
        case Role::Solo:
            // A multiplayer game without a session: applying here alone would desync this PC.
            if (gameIsMultiplayer())
                return refuse("This is a multiplayer game: host or join a Paradox session first (Multiplayer page)");
            if (queue_.size() >= kMaxQueue) return refuse("Too many pending edits");
            c.origin = 0;
            queue_.push_back(Queued{std::move(c)});
            return true;
        case Role::Host: {
            std::string why;
            if (!hostAccepts(self_, why)) return refuse(why);
            c.origin = self_;
            queue_.push_back(Queued{std::move(c)});
            return true;
        }
        case Role::Client: {
            if (!joined_) return refuse("Still connecting to the host");
            if (excluded_) return refuse("The host excluded you: " + excludedReason_);
            if (!cfg_.allowClientEdits) return refuse("The host has disabled edits from other players");
            wire::Writer w(wire::Type::CmdRequest, session_);
            w.u32(nextReqId_++).u16(c.type).blob(c.payload);
            if (!sendTo(hostId_, w)) return refuse("Could not reach the host");
            return true;
        }
        }
        return refuse("Invalid role");
    }

    // ------------------------------------------------------------ session control
    bool host() {
        Lock lock(mu_);
        if (role_ == Role::Host) return true;
        if (ls_ || lsWant_) {
            event(kEvInfo, "Paradox", "Roles follow the game in lockstep mode: the game's host is the Paradox host");
            return false;
        }
        if (role_ == Role::Client) leaveLocked("Switching to host");
        if (!netReady(true)) {
            event(kEvError, "Paradox", "Cannot host: %s", steam::LastError().c_str());
            return false;
        }
        self_ = localId();
        if (!self_) {
            event(kEvError, "Paradox", "Cannot host: no Steam user");
            return false;
        }
        const double t = now();
        uint64_t mix[3] = {self_, (uint64_t)(t * 1e6), ++sessionCounter_};
        session_ = (uint32_t)(Fnv1a(mix, sizeof mix) & 0xFFFFFFFFu);
        if (!session_) session_ = 1;
        role_ = Role::Host;
        hostId_ = self_;
        joined_ = true;
        excluded_ = false;
        nextSeq_ = 1;
        nextApply_ = 1;
        pending_.clear();
        gapSince_ = backlogSince_ = -1;
        lastAutoInvite_ = -1e9;
        lastCheckAt_ = t;
        fallbackSession_ = true;
        event(kEvInfo, nameOf(self_), "Started hosting Paradox session %08X", session_);
        return true;
    }

    bool join(uint64_t hostId) {
        Lock lock(mu_);
        if (ls_ || lsWant_) {
            event(kEvInfo, "Paradox", "Roles follow the game in lockstep mode: no need to join manually");
            return false;
        }
        if (!netReady(true)) {
            event(kEvError, "Paradox", "Cannot join: %s", steam::LastError().c_str());
            return false;
        }
        self_ = localId();
        if (!hostId || hostId == self_) return false;
        if (role_ == Role::Client && hostId_ == hostId) return true;
        if (role_ != Role::Solo) leaveLocked("Joining another session");
        if (declinedHost_ == hostId) declinedHost_ = 0;
        role_ = Role::Client;
        hostId_ = hostId;
        joined_ = false;
        session_ = 0;
        joinStart_ = now();
        lastHello_ = joinStart_;
        accept(hostId);
        sendHello(hostId, kHelloJoin);
        fallbackSession_ = true;
        event(kEvInfo, nameOf(hostId), "Joining %s's session...", nameOf(hostId).c_str());
        return true;
    }

    void leave() {
        Lock lock(mu_);
        if (ls_) return;   // the lockstep session lasts as long as the game's multiplayer session
        if (role_ == Role::Client) declinedHost_ = hostId_;
        leaveLocked("Left the session");
    }

    void invite(uint64_t id) {
        Lock lock(mu_);
        if (ls_) return;   // lockstep peers are the game's players
        inviteLocked(id, true);
    }

    Role role() { Lock lock(mu_); return role_; }
    uint64_t hostIdPublic() { Lock lock(mu_); return role_ == Role::Solo ? 0 : hostId_; }
    uint32_t sessionId() { Lock lock(mu_); return session_; }

    std::vector<Peer> peers() {
        Lock lock(mu_);
        std::vector<Peer> out;
        for (auto& [id, p] : peers_) {
            if (id == self_) continue;
            Peer o;
            o.id = id;
            o.name = p.name.empty() ? nameOf(id) : p.name;
            o.connected = p.connected;
            o.compatible = p.compatible;
            o.incompatibleReason = p.connected ? p.reason : (p.reason.empty() ? "Waiting for an answer (Paradox must be loaded)" : p.reason);
            o.pingMs = pingOf(p);
            o.lastTick = p.tick;
            o.lastSeen = p.lastSeen;
            o.lastAckSeq = p.lastAckSeq;
            // Never compared yet = no evidence of a desync (avoids false alarms for new peers).
            o.inSync = !p.checked || p.inSync;
            out.push_back(std::move(o));
        }
        for (auto& r : roster_) {
            if (r.id == self_ || peers_.count(r.id)) continue;
            out.push_back(r);
        }
        return out;
    }

    Stats stats() {
        Lock lock(mu_);
        Stats s = stats_;
        s.barrierActive = co_.phase != Phase::Idle || lb_.active;
        s.applied += lsApplied_.load();
        s.failed += lsFailed_.load();
        s.gameSyncErrors += gameSyncErrors_.load();
        return s;
    }

    std::vector<Divergence> divergences() {
        Lock lock(mu_);
        return std::vector<Divergence>(divergences_.begin(), divergences_.end());
    }

    std::vector<EventLine> events(size_t max) {
        std::lock_guard<std::mutex> ev(evMu_);
        const size_t n = std::min(max, events_.size());
        return std::vector<EventLine>(events_.end() - (std::ptrdiff_t)n, events_.end());
    }

    void checkNow() {
        Lock lock(mu_);
        if (role_ == Role::Host) checkRequested_ = true;
        else if (role_ == Role::Client && joined_) askHostForCheck("Check requested by a player");
    }

    void repairNow() {
        Lock lock(mu_);
        if (role_ != Role::Host) return;
        if (ls_) {
            std::map<std::string, std::set<int>> bySection;
            for (auto& d : divergences_) {
                if (d.repaired || d.entry < 0) continue;
                repairAttempts_.erase({d.section, d.entry});
                bySection[d.section].insert(d.entry);
            }
            for (auto& [section, entries] : bySection)
                lsRequestRepair(section, std::vector<int>(entries.begin(), entries.end()), true);
            if (!bySection.empty())
                event(kEvInfo, nameOf(self_), "Repair requested for %zu section(s)", bySection.size());
            return;
        }
        std::map<std::string, std::pair<std::set<int>, std::set<uint64_t>>> bySection;
        for (auto& d : divergences_) {
            if (d.repaired || d.entry < 0) continue;
            repairAttempts_.erase({d.section, d.entry});
            bySection[d.section].first.insert(d.entry);
            bySection[d.section].second.insert(d.peer);
        }
        if (bySection.empty()) return;
        for (auto& [section, sets] : bySection)
            queueRepair(section, std::vector<int>(sets.first.begin(), sets.first.end()),
                        std::vector<uint64_t>(sets.second.begin(), sets.second.end()), true);
        event(kEvInfo, nameOf(self_), "Repair requested for %zu section(s)", bySection.size());
    }

    // May be called from the game's sim/network thread: no mu_ here, Update() reacts to the flag
    // (host: every PC checkpoints at the next slice through a lockstep checkpoint command / a watchdog
    // round in fallback mode; client: a notice asks the host to check).
    void reportGameSyncError(int fromPlayer, int type, int entry, int ours, int theirs) {
        gameSyncErrors_++;
        gameSyncErrorPending_ = true;
        event(kEvError, "Game", "Game reported a sync error (player %d, type %d, entry %d: ours %d, theirs %d)",
              fromPlayer, type, entry, ours, theirs);
    }

    void handleGameSyncError() {
        if (!gameSyncErrorPending_.exchange(false)) return;
        if (role_ == Role::Host) {
            checkRequested_ = true;
            if (ls_) event(kEvWarn, "Paradox", "Forcing a checkpoint on every PC after the game's sync error");
        } else if (role_ == Role::Client && joined_) {
            askHostForCheck("The game reported a sync error");
        }
    }

    // ------------------------------------------------------------ pumps
    // Called from game hooks: never let an exception (bad_alloc, a throwing hook) unwind into the game,
    // and never leave busy_ stuck (which would silently stop the engine).
    void update() {
        std::vector<Outgoing> out;
        std::function<bool(const void*, uint32_t)> inject;
        {
            Lock lock(mu_);
            if (busy_ || !initialised_) return;
            busy_ = true;
            try {
                const double t = now();
                lsSyncRole(t);
                pumpNetwork();
                handleGameSyncError();
                if (ls_) {
                    lsCheckTimeline();
                    if (role_ == Role::Host) lsHostUpdate(t);
                    else if (role_ == Role::Client) lsClientUpdate(t);
                    drainLoopback();
                } else {
                    switch (role_) {
                    case Role::Solo:   if (self_) pollAccept(t); applySoloQueue(); break;
                    case Role::Client: clientUpdate(t); break;
                    case Role::Host:   hostUpdate(t); break;
                    }
                    if (role_ != Role::Solo) {
                        progressLocalBarrier();
                        applyPipeline();
                    }
                    drainLoopback();
                    if (role_ == Role::Host) coordinator(now());   // react to loopback replies in the same frame
                    drainLoopback();
                }
                if (!lsOutgoing_.empty()) {
                    out.swap(lsOutgoing_);
                    inject = hooks_.injectCommand;
                }
            } catch (...) {
                SC_ERROR("sync", "Sync update failed with an exception");
            }
            fallbackSession_ = !ls_ && role_ != Role::Solo;
            busy_ = false;
        }
        if (!out.empty()) injectOutgoing(out, inject);
    }

    // Called from the game's per-slice callback, i.e. on the SIM THREAD with the game's sim lock held.
    // It must never wait for mu_: the main thread holds mu_ while applying edits (Solo queue, fallback
    // pipeline) and those edits take the sim lock themselves (game::act::*), so a blocking lock here is
    // an AB-BA deadlock (sim lock -> mu_ vs mu_ -> sim lock) that freezes the game. Briefly retry, then
    // skip this slice: the main thread advances the pipeline from Update() anyway.
    void preTick() {
        if (lsActive_.load()) return;   // lockstep: commands arrive through OnLockstepCommand
        if (!fallbackSession_.load()) return;   // Solo: nothing to do on the sim thread
        std::unique_lock<std::recursive_mutex> lock(mu_, std::try_to_lock);
        if (!lock.owns_lock()) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
            while (!lock.try_lock()) {
                if (std::chrono::steady_clock::now() >= deadline) return;
                std::this_thread::yield();
            }
        }
        if (busy_ || !initialised_ || role_ == Role::Solo) return;
        busy_ = true;
        try {
            progressLocalBarrier();
            applyPipeline();
            drainLoopback();
        } catch (...) {
            SC_ERROR("sync", "Sync pre-tick failed with an exception");
        }
        busy_ = false;
    }

private:
    using Lock = std::lock_guard<std::recursive_mutex>;

    enum class Phase : uint8_t { Idle, Pausing, WaitReady, WaitAcks, WaitHash };

    struct PeerState {
        uint64_t    id = 0;
        std::string name;
        bool        connected = false;
        bool        compatible = true;
        std::string reason;
        double      invitedAt = 0, lastHelloSent = 0;
        double      lastSeen = 0, lastHeartbeat = 0;
        int         rttMs = -1;
        uint64_t    tick = 0;
        bool        paused = false, inGame = false;
        uint32_t    lastAckSeq = 0;
        bool        inSync = false, checked = false;
        double      absentSince = -1;            // lockstep host: missing from the game's player list since
        uint32_t    lsCompared = 0;              // lockstep: last checkpoint slice compared
        bool        lsHasCompared = false;
    };
    struct Queued {
        Command               cmd;
        bool                  repair = false;
        std::string           section;
        std::vector<int>      entries;
        std::vector<uint64_t> targets;
    };
    struct BarrierReport { uint64_t tick; bool atTick; };
    struct Coord {
        Phase    phase = Phase::Idle;
        Purpose  purpose = Purpose::Commit;
        uint32_t id = 0;
        uint64_t T = 0;
        bool     pause = false, pausedByUs = false, fallback = false;
        double   phaseStart = 0;
        std::vector<uint64_t> participants;
        std::map<uint64_t, BarrierReport> ready;
        std::vector<uint32_t> batch;
        std::map<uint32_t, std::set<uint64_t>> acks;
    };
    struct LocalBarrier {
        bool     active = false;
        uint32_t id = 0;
        uint64_t T = 0;
        Purpose  purpose = Purpose::Commit;
        bool     pause = false, pausedByUs = false, reported = false;
    };
    struct SectionDigest { std::string name; uint32_t count = 0; uint64_t digest = 0; };
    struct HashRep { uint64_t tick = 0; std::vector<SectionDigest> sections; };
    struct DetailReq {
        uint64_t peer; uint32_t round; uint16_t peerSection; int hostSection;
        uint8_t level; uint32_t first; double sent;
    };
    struct RepairInFlight { std::string section; std::vector<int> entries; std::set<uint64_t> pendingTargets; };
    // lockstep
    struct CkSection { std::string name; uint64_t digest = 0; std::vector<uint64_t> hashes; };
    struct Checkpoint { uint32_t slice = 0; std::vector<CkSection> sections; };
    struct RepairChunk { std::string section; std::vector<int> entries; std::vector<uint8_t> payload; };
    struct RepairDone { std::string section; std::vector<int> entries; uint32_t slice = 0; };
    struct Outgoing {
        std::vector<uint8_t> envelope;
        bool                 repair = false;
        std::string          section;
        std::vector<int>     entries;
    };

    // ------------------------------------------------------------ environment
    double now() const { return tr_.now ? tr_.now() : NowSeconds(); }
    // 'force' retries Steam right away (explicit Host/Join); the per-frame pump retries once a second.
    bool netReady(bool force = false) {
        if (test_) return (bool)tr_.send && (bool)tr_.receive;
        if (steam::Ready()) return true;
        const double t = now();
        if (!force && t - lastSteamTry_ < 1.0) return false;
        lastSteamTry_ = t;
        return steam::Init();
    }
    uint64_t localId() { return test_ ? (tr_.localId ? tr_.localId() : 0) : steam::LocalId(); }
    uint64_t fingerprint() { return tr_.fingerprint ? tr_.fingerprint() : sigs::Fingerprint(); }
    uint32_t gameBuild() { return tr_.gameBuild ? tr_.gameBuild() : mem::Game().timestamp; }
    uint64_t tick() { return hooks_.tick ? hooks_.tick() : 0; }
    bool paused() { return hooks_.paused ? hooks_.paused() : false; }
    bool inGame() { return hooks_.inGame ? hooks_.inGame() : true; }
    bool canPause() const { return (bool)hooks_.setPaused && (bool)hooks_.paused; }
    bool gameIsMultiplayer() { return hooks_.gameIsMultiplayer ? hooks_.gameIsMultiplayer() : false; }
    std::vector<uint64_t> gamePlayers() { return hooks_.gamePlayers ? hooks_.gamePlayers() : std::vector<uint64_t>{}; }

    bool isGamePlayer(uint64_t id) {
        if (!hooks_.gamePlayers) return false;
        for (uint64_t p : hooks_.gamePlayers())
            if (p == id) return true;
        return false;
    }

    std::string localPersona() {
        std::string n = tr_.name ? tr_.name(self_) : (test_ ? std::string() : steam::PersonaName());
        n = n.empty() ? std::string("You") : n;
        std::lock_guard<std::mutex> nl(nameMu_);
        selfName_ = n;
        selfIdCache_ = self_;
        return n;
    }

    void cacheName(uint64_t id, const std::string& n) {
        if (!id || n.empty()) return;
        std::lock_guard<std::mutex> nl(nameMu_);
        names_[id] = n;
    }

    // Main thread only (may ask Steam). Results are cached for cachedName().
    std::string nameOf(uint64_t id) {
        if (id == 0 || (id == self_ && self_)) return localPersona();
        {
            std::lock_guard<std::mutex> nl(nameMu_);
            auto it = names_.find(id);
            if (it != names_.end() && !it->second.empty()) return it->second;
        }
        std::string n = tr_.name ? tr_.name(id) : (test_ ? std::string() : steam::FriendName(id));
        if (n.empty()) return "Player " + IdText(id);
        cacheName(id, n);
        return n;
    }

    // Any thread, never blocks on Steam: cached persona or "Player <id>" (the main thread fills the
    // cache for every game player, see lsPrefetchNames).
    std::string cachedName(uint64_t id) {
        std::lock_guard<std::mutex> nl(nameMu_);
        if (id && id == selfIdCache_ && !selfName_.empty()) return selfName_;
        auto it = names_.find(id);
        if (it != names_.end() && !it->second.empty()) return it->second;
        if (id) nameWanted_.insert(id);
        return id ? "Player " + IdText(id) : std::string("Paradox");
    }

    int pingOf(const PeerState& p) {
        int ping = tr_.ping ? tr_.ping(p.id) : (test_ ? -1 : steam::PingMs(p.id));
        return ping >= 0 ? ping : p.rttMs;
    }

    void accept(uint64_t id) {
        if (!id || id == self_) return;
        if (tr_.accept) tr_.accept(id);
        else if (!test_) steam::Accept(id);
    }

    // ------------------------------------------------------------ events
    void event(uint8_t kind, const std::string& who, const char* fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        std::string text = Fmt(fmt, ap);
        va_end(ap);
        const auto lvl = kind == kEvError ? log::Level::Error : kind == kEvWarn ? log::Level::Warn : log::Level::Info;
        log::Write(lvl, "sync", "[%s] %s", who.c_str(), text.c_str());
        const double t = now();
        std::lock_guard<std::mutex> ev(evMu_);
        events_.push_back(EventLine{t, who, std::move(text), kind});
        while (events_.size() > kMaxEvents) events_.pop_front();
    }

    // ------------------------------------------------------------ transport
    bool sendBuf(uint64_t to, const std::vector<uint8_t>& buf) {
        if (!to) return false;
        if (to == self_) { loop_.push_back(steam::Message{self_, buf}); return true; }
        if (test_) return tr_.send && tr_.send(to, buf.data(), buf.size());
        return steam::Send(to, cfg_.channel, buf.data(), buf.size(), steam::ReliableNoNagle);
    }
    bool sendTo(uint64_t to, wire::Writer& w) { return sendBuf(to, w.finish()); }

    void receive(std::vector<steam::Message>& out) {
        if (test_) { if (tr_.receive) tr_.receive(out); }
        else steam::Receive(cfg_.channel, out, 256);
    }

    void pumpNetwork() {
        if (role_ != Role::Solo || netReady()) {
            if (!self_) self_ = localId();
            std::vector<steam::Message> in;
            receive(in);
            for (auto& m : in) handle(m.from, m.data);
        }
        drainLoopback();
    }

    void drainLoopback() {
        for (int guard = 0; !loop_.empty() && guard < 10000; ++guard) {
            steam::Message m = std::move(loop_.front());
            loop_.pop_front();
            handle(m.from, m.data);
        }
    }

    // Host: connected peers that take part in edits (handshake done, compatible).
    std::vector<uint64_t> activeRemotes() const {
        std::vector<uint64_t> out;
        for (auto& [id, p] : peers_)
            if (id != self_ && p.connected && p.compatible) out.push_back(id);
        return out;
    }
    bool alive(uint64_t id) const {
        if (id == self_) return true;
        auto it = peers_.find(id);
        return it != peers_.end() && it->second.connected && it->second.compatible;
    }
    bool sessionOk(const wire::Header& h) const { return session_ != 0 && h.session == session_; }
    bool fromHost(uint64_t from) const {
        if (role_ == Role::Client) return joined_ && from == hostId_;
        return role_ == Role::Host && from == self_;
    }
    bool fromMember(uint64_t from) const {   // host side: self or a handshaken peer
        if (role_ != Role::Host) return false;
        if (from == self_) return true;
        auto it = peers_.find(from);
        return it != peers_.end() && it->second.connected;
    }
    void touch(uint64_t from) {
        auto it = peers_.find(from);
        if (it != peers_.end()) it->second.lastSeen = now();
    }

    // ------------------------------------------------------------ message dispatch
    void handle(uint64_t from, const std::vector<uint8_t>& data) {
        if (!from || data.size() < sizeof(wire::Header) || data.size() > kMaxPacket) return;
        wire::Reader r(data);
        wire::Header h{};
        if (!r.header(h)) return;
        if (h.type < (uint8_t)wire::Type::Hello || h.type > (uint8_t)wire::Type::Notice) return;
        const auto type = (wire::Type)h.type;

        switch (type) {
        case wire::Type::Hello:          onHello(from, h, r); return;
        case wire::Type::Welcome:        onWelcome(from, h, r); return;
        default: break;
        }
        if (!sessionOk(h)) return;
        if (ls_) {   // lockstep: the side channel carries handshakes, heartbeats and watchdog traffic only
            switch (type) {
            case wire::Type::Goodbye:        onGoodbye(from, r); break;
            case wire::Type::Heartbeat:      onHeartbeat(from, h, r); break;
            case wire::Type::HeartbeatAck:   onHeartbeatAck(from, r); break;
            case wire::Type::HashReport:
                if (role_ == Role::Host && fromMember(from) && from != self_) { touch(from); lsOnReport(from, r); }
                else if (role_ == Role::Client && fromHost(from)) { touch(from); lsOnHostDigests(r); }
                break;
            case wire::Type::HashDetail:     if (fromHost(from)) { touch(from); onHashDetail(r); } break;
            case wire::Type::HashDetailReply:if (fromMember(from)) { touch(from); onHashDetailReply(from, r); } break;
            case wire::Type::Notice:         onNotice(from, r); break;
            default: break;   // barrier-protocol traffic is meaningless in lockstep
            }
            return;
        }
        switch (type) {
        case wire::Type::Goodbye:        onGoodbye(from, r); break;
        case wire::Type::Heartbeat:      onHeartbeat(from, h, r); break;
        case wire::Type::HeartbeatAck:   onHeartbeatAck(from, r); break;
        case wire::Type::CmdRequest:     if (fromMember(from)) { touch(from); onCmdRequest(from, r); } break;
        case wire::Type::CmdCommit:
        case wire::Type::RepairData:     if (fromHost(from)) { touch(from); onCommit(r, type == wire::Type::RepairData); } break;
        case wire::Type::CmdAck:         if (fromMember(from)) { touch(from); onAck(from, r); } break;
        case wire::Type::CmdReject:      if (fromHost(from)) { touch(from); onReject(r); } break;
        case wire::Type::Barrier:        if (fromHost(from)) { touch(from); onBarrier(r); } break;
        case wire::Type::BarrierReady:   if (fromMember(from)) { touch(from); onBarrierReady(from, r); } break;
        case wire::Type::BarrierRelease: if (fromHost(from)) { touch(from); onBarrierRelease(r); } break;
        case wire::Type::HashReport:     if (fromMember(from)) { touch(from); onHashReport(from, r); } break;
        case wire::Type::HashDetail:     if (fromHost(from)) { touch(from); onHashDetail(r); } break;
        case wire::Type::HashDetailReply:if (fromMember(from)) { touch(from); onHashDetailReply(from, r); } break;
        case wire::Type::Notice:         onNotice(from, r); break;
        default: break;
        }
    }

    // ------------------------------------------------------------ handshake
    void sendHello(uint64_t to, uint8_t intent) {
        wire::Writer w(wire::Type::Hello, intent == kHelloInvite ? session_ : 0);
        w.u8(intent).u16(wire::kProtocol).str(kVersion).u32(gameBuild()).u64(fingerprint()).str(localPersona());
        sendTo(to, w);
    }

    std::string incompatibility(uint16_t protocol, const std::string& version, uint32_t build, uint64_t fp) {
        std::string why;
        auto add = [&](const std::string& s) { if (!why.empty()) why += "; "; why += s; };
        if (protocol != wire::kProtocol) add("sync protocol differs");
        if (version != kVersion) add("Paradox " + version + " vs " + kVersion);
        if (build != gameBuild()) add("different game build");
        if (fp != fingerprint()) add("game signatures differ (game patch or edited sigs.ini)");
        return why;
    }

    void onHello(uint64_t from, const wire::Header& h, wire::Reader& r) {
        const uint8_t intent = r.u8();
        const uint16_t protocol = r.u16();
        const std::string version = Clip(r.str(64), 64);
        const uint32_t build = r.u32();
        const uint64_t fp = r.u64();
        const std::string persona = Clip(r.str(128), 128);
        if (!r.done() || from == self_) return;
        cacheName(from, persona);

        if (intent == kHelloLockstep) {
            // A game player's Paradox announcing itself to the game host (lockstep side channel).
            if (!ls_ || role_ != Role::Host) return;
            if (hooks_.gamePlayers && !isGamePlayer(from)) return;   // not (yet) in the game: it retries
        }
        if (intent == kHelloJoin || intent == kHelloLockstep) {
            if (role_ != Role::Host) return;
            PeerState& p = peers_[from];
            const bool wasConnected = p.connected;
            p.id = from;
            p.name = persona;
            p.connected = true;
            p.reason = incompatibility(protocol, version, build, fp);
            if (ls_ && intent == kHelloJoin && p.reason.empty())
                p.reason = "uses the Paradox barrier protocol instead of Lockstep (set Apply edits to Lockstep)";
            p.compatible = p.reason.empty();
            p.lastSeen = now();
            accept(from);
            wire::Writer w(wire::Type::Welcome, session_);
            w.u8(p.compatible ? 1 : 0).str(p.reason);
            WriteSettings(w, cfg_);
            w.u32(nextSeq_).u64(tick()).str(localPersona()).str(kVersion);
            sendTo(from, w);
            if (!wasConnected) {
                if (p.compatible) {
                    event(kEvInfo, nameOf(from), "%s joined the session", nameOf(from).c_str());
                    broadcastNotice(kEvInfo, from, nameOf(from) + " joined the session", from);
                    checkRequested_ = true;   // verify the newcomer right away
                } else {
                    event(kEvWarn, nameOf(from), "%s joined but is incompatible (%s). Edits are blocked for them.",
                          nameOf(from).c_str(), p.reason.c_str());
                    broadcastNotice(kEvWarn, from, nameOf(from) + " joined but is incompatible: " + p.reason, from);
                }
            }
            return;
        }
        if (intent != kHelloInvite || h.session == 0) return;
        if (role_ == Role::Host) {
            if (lastInviteEvent_[from] + 60.0 < now()) {
                lastInviteEvent_[from] = now();
                event(kEvWarn, nameOf(from), "%s is also hosting a Paradox session. Only one player should host.",
                      nameOf(from).c_str());
            }
            return;
        }
        if (role_ != Role::Solo) return;   // already in (or joining) a session
        if (lsWant_) return;                 // lockstep: roles follow the game, not barrier invitations
        if (from != declinedHost_ && isGamePlayer(from)) {
            event(kEvInfo, nameOf(from), "%s hosts your multiplayer game; joining their Paradox session",
                  nameOf(from).c_str());
            joinFromInvite(from);
            return;
        }
        if (lastInviteEvent_[from] + 60.0 < now()) {
            lastInviteEvent_[from] = now();
            event(kEvInfo, nameOf(from), "%s invited you to a Paradox session. Join them on the Multiplayer page.",
                  nameOf(from).c_str());
        }
    }

    void joinFromInvite(uint64_t hostId) {
        role_ = Role::Client;
        hostId_ = hostId;
        joined_ = false;
        session_ = 0;
        joinStart_ = now();
        lastHello_ = joinStart_;
        accept(hostId);
        sendHello(hostId, kHelloJoin);
    }

    void onWelcome(uint64_t from, const wire::Header& h, wire::Reader& r) {
        if (role_ != Role::Client || joined_ || from != hostId_ || h.session == 0) return;
        const bool accepted = r.u8() != 0;
        const std::string reason = Clip(r.str(512), 512);
        Settings hs = cfg_;
        if (!ReadSettings(r, hs)) return;
        const uint32_t nextSeq = r.u32();
        const uint64_t hostTick = r.u64();
        const std::string hostName = Clip(r.str(128), 128);
        const std::string hostVersion = Clip(r.str(64), 64);
        if (!r.done()) return;

        session_ = h.session;
        joined_ = true;
        excluded_ = !accepted;
        excludedReason_ = reason;
        cacheName(from, hostName);
        PeerState& p = peers_[from];
        p.id = from;
        p.name = hostName;
        p.connected = true;
        p.compatible = accepted;
        p.reason = reason;
        p.lastSeen = now();
        p.tick = hostTick;
        if (!haveLocalSaved_) { localSaved_ = cfg_; haveLocalSaved_ = true; }
        adoptHostSettings(hs);
        nextApply_ = nextSeq ? nextSeq : 1;
        pending_.clear();
        gapSince_ = backlogSince_ = -1;
        if (accepted)
            event(kEvInfo, nameOf(from), "Connected to %s's session %08X (Paradox %s)", nameOf(from).c_str(),
                  session_, hostVersion.c_str());
        else
            event(kEvError, nameOf(from), "%s's session does not accept your edits: %s", nameOf(from).c_str(),
                  reason.c_str());
    }

    void adoptHostSettings(const Settings& hs) {
        const int channel = cfg_.channel;
        cfg_ = hs;
        cfg_.channel = channel;
    }

    void onGoodbye(uint64_t from, wire::Reader& r) {
        const std::string reason = Clip(r.str(256), 256);
        if (!r.done()) return;
        if (role_ == Role::Client && from == hostId_) {
            if (ls_) {
                event(kEvWarn, nameOf(from), "The host's Paradox stopped (%s); edits wait until it answers again",
                      reason.c_str());
                lsLoseHost("Paradox stopped on the host (" + reason + ")");
                return;
            }
            event(kEvWarn, nameOf(from), "The host ended the session (%s)", reason.c_str());
            resetToSolo();
            return;
        }
        if (ls_ && role_ == Role::Host && from != self_ && peers_.count(from)) {
            event(kEvWarn, nameOf(from), "%s's Paradox stopped (%s)", nameOf(from).c_str(), reason.c_str());
            broadcastNotice(kEvWarn, from, nameOf(from) + "'s Paradox stopped", from);
            lsMarkMissing(from, "Paradox stopped (" + reason + ")");
            return;
        }
        if (role_ == Role::Host && from != self_ && peers_.count(from)) {
            event(kEvInfo, nameOf(from), "%s left the session (%s)", nameOf(from).c_str(), reason.c_str());
            broadcastNotice(kEvInfo, from, nameOf(from) + " left the session", from);
            dropPeer(from);
        }
    }

    void leaveLocked(const char* reason) {
        if (role_ == Role::Host) {
            wire::Writer w(wire::Type::Goodbye, session_);
            w.str(reason);
            auto& buf = w.finish();
            for (auto& [id, p] : peers_)
                if (id != self_ && p.connected) sendBuf(id, buf);
            event(kEvInfo, nameOf(self_), "Stopped hosting (%s)", reason);
        } else if (role_ == Role::Client) {
            if (joined_) {
                wire::Writer w(wire::Type::Goodbye, session_);
                w.str(reason);
                sendTo(hostId_, w);
            }
            event(kEvInfo, nameOf(hostId_), "Left %s's session", nameOf(hostId_).c_str());
        }
        resetToSolo();
    }

    void resetToSolo() {
        if (co_.pausedByUs && canPause() && paused()) hooks_.setPaused(false);
        if (lb_.pausedByUs && canPause() && paused()) hooks_.setPaused(false);
        co_ = Coord{};
        lb_ = LocalBarrier{};
        if (haveLocalSaved_) {
            const int channel = cfg_.channel;
            cfg_ = localSaved_;
            cfg_.channel = channel;
            haveLocalSaved_ = false;
        }
        if (!queue_.empty()) {
            event(kEvWarn, "Paradox", "%zu pending edit(s) were dropped with the session", queue_.size());
            queue_.clear();
        }
        role_ = Role::Solo;
        hostId_ = 0;
        session_ = 0;
        joined_ = false;
        excluded_ = false;
        excludedReason_.clear();
        peers_.clear();
        roster_.clear();
        pending_.clear();
        gapSince_ = backlogSince_ = -1;
        reports_.clear();
        details_.clear();
        repairsInFlight_.clear();
        repairPending_.clear();
        needsCheck_.clear();
        checkRequested_ = false;
        loop_.clear();
        lsReset();
    }

    void inviteLocked(uint64_t id, bool manual) {
        if (role_ != Role::Host || !id || id == self_) return;
        auto it = peers_.find(id);
        if (it != peers_.end() && it->second.connected) return;
        PeerState& p = peers_[id];
        p.id = id;
        p.invitedAt = now();
        p.lastHelloSent = p.invitedAt;
        accept(id);
        sendHello(id, kHelloInvite);
        if (manual) event(kEvInfo, nameOf(id), "Invited %s", nameOf(id).c_str());
        else        event(kEvInfo, nameOf(id), "Inviting game player %s", nameOf(id).c_str());
    }

    void dropPeer(uint64_t id) {
        peers_.erase(id);
        reports_.erase(id);
        lsReports_.erase(id);
        std::erase_if(details_, [&](const DetailReq& d) { return d.peer == id; });
        for (auto& [seq, rf] : repairsInFlight_) rf.pendingTargets.erase(id);
        std::erase_if(repairsInFlight_, [](const auto& kv) { return kv.second.pendingTargets.empty(); });
        if (!test_) steam::Close(id);
    }

    // ------------------------------------------------------------ heartbeats
    void writeHeartbeat(wire::Writer& w) {
        w.u64(tick()).u8(paused() ? 1 : 0).u8(inGame() ? 1 : 0).f64(now()).u32(nextApply_ ? nextApply_ - 1 : 0);
    }

    void onHeartbeat(uint64_t from, const wire::Header&, wire::Reader& r) {
        const uint64_t t = r.u64();
        const bool isPaused = r.u8() != 0;
        const bool isInGame = r.u8() != 0;
        const double sentAt = r.f64();
        const uint32_t lastApplied = r.u32();
        if (!r.ok()) return;
        PeerState* p = nullptr;
        if (role_ == Role::Client && joined_ && from == hostId_) {
            Settings hs = cfg_;
            if (!ReadSettings(r, hs)) return;
            const uint16_t n = r.u16();
            if (n > kMaxRoster) return;
            std::vector<Peer> roster;
            bool selfInSync = false, selfChecked = false;
            for (uint16_t i = 0; i < n; ++i) {
                Peer e{};
                e.id = r.u64();
                e.name = Clip(r.str(128), 128);
                const uint8_t flags = r.u8();
                e.lastTick = r.u64();
                e.pingMs = r.i32();
                if (!r.ok()) return;
                e.connected = (flags & 1) != 0;
                e.compatible = (flags & 2) != 0;
                e.inSync = (flags & 8) == 0 || (flags & 4) != 0;   // unchecked counts as in sync
                e.incompatibleReason = e.compatible ? "" : "Incompatible with the host";
                e.lastSeen = now();
                if (e.id == self_) { selfInSync = e.inSync; selfChecked = (flags & 8) != 0; continue; }
                cacheName(e.id, e.name);
                roster.push_back(std::move(e));
            }
            if (!r.done()) return;
            adoptHostSettings(hs);
            roster_ = std::move(roster);
            p = &peers_[from];
            if (!ls_) {   // lockstep clients compare against the host's broadcast digests themselves
                p->inSync = selfInSync;
                p->checked = selfChecked;
            }
        } else if (role_ == Role::Host) {
            auto it = peers_.find(from);
            if (it == peers_.end() || !it->second.connected || !r.done()) return;
            p = &it->second;
        } else {
            return;
        }
        p->lastSeen = now();
        p->tick = t;
        p->paused = isPaused;
        p->inGame = isInGame;
        p->lastAckSeq = std::max(p->lastAckSeq, lastApplied);
        wire::Writer ack(wire::Type::HeartbeatAck, session_);
        ack.f64(sentAt);
        sendTo(from, ack);
    }

    void onHeartbeatAck(uint64_t from, wire::Reader& r) {
        const double sentAt = r.f64();
        if (!r.done()) return;
        auto it = peers_.find(from);
        if (it == peers_.end()) return;
        const double rtt = (now() - sentAt) * 1000.0;
        if (rtt >= 0 && rtt < 60000) it->second.rttMs = (int)rtt;
        it->second.lastSeen = now();
    }

    void sendHostHeartbeats(double t) {
        wire::Writer w(wire::Type::Heartbeat, session_);
        writeHeartbeat(w);
        WriteSettings(w, cfg_);
        std::vector<const PeerState*> list;
        for (auto& [id, p] : peers_)
            if (id != self_ && list.size() < kMaxRoster) list.push_back(&p);
        w.u16((uint16_t)list.size());
        for (const PeerState* p : list) {
            uint8_t flags = 0;
            if (p->connected) flags |= 1;
            if (p->compatible) flags |= 2;
            if (p->inSync) flags |= 4;
            if (p->checked) flags |= 8;
            w.u64(p->id).str(p->name.empty() ? nameOf(p->id) : p->name).u8(flags).u64(p->tick).i32(pingOf(*p));
        }
        auto& buf = w.finish();
        for (auto& [id, p] : peers_) {
            if (id == self_ || !p.connected) continue;
            sendBuf(id, buf);
            p.lastHeartbeat = t;
        }
    }

    // ------------------------------------------------------------ notices
    void broadcastNotice(uint8_t kind, uint64_t author, const std::string& text, uint64_t except) {
        if (role_ != Role::Host) return;
        wire::Writer w(wire::Type::Notice, session_);
        w.u8(kNoticeText).u64(author).u8(kind).str(Clip(text, 512));
        auto& buf = w.finish();
        for (auto& [id, p] : peers_)
            if (id != self_ && id != except && p.connected) sendBuf(id, buf);
    }

    void askHostForCheck(const char* why) {
        const double t = now();
        if (t - lastCheckAsk_ < kCheckRequestGap) return;
        lastCheckAsk_ = t;
        wire::Writer w(wire::Type::Notice, session_);
        w.u8(kNoticeCheck).u64(self_).u8(kEvWarn).str(why);
        sendTo(hostId_, w);
    }

    void onNotice(uint64_t from, wire::Reader& r) {
        const uint8_t code = r.u8();
        const uint64_t author = r.u64();
        const uint8_t kind = std::min<uint8_t>(r.u8(), kEvError);
        const std::string text = Clip(r.str(512), 512);
        if (!r.done()) return;
        if (role_ == Role::Host && fromMember(from) && from != self_) {
            touch(from);
            event(kind, nameOf(from), "%s", text.c_str());
            broadcastNotice(kind, from, text, from);
            if (code == kNoticeCheck) checkRequested_ = true;
        } else if (fromHost(from) && from != self_) {
            touch(from);
            event(kind, nameOf(author ? author : from), "%s", text.c_str());
        }
    }

    // ------------------------------------------------------------ role updates
    void pollAccept(double t) {
        if (t - lastAcceptPoll_ < kAcceptPollSec) return;
        lastAcceptPoll_ = t;
        // ISteamNetworkingMessages only delivers from users whose session we accepted (or talked to
        // first). Accept every plausible Paradox peer: known peers, game players, friends in game.
        for (auto& [id, p] : peers_) accept(id);
        if (hostId_) accept(hostId_);
        if (hooks_.gamePlayers)
            for (uint64_t id : hooks_.gamePlayers()) accept(id);
        if (!test_)
            for (auto& f : steam::FriendsPlayingThisGame()) accept(f.id);
    }

    void clientUpdate(double t) {
        pollAccept(t);
        if (!joined_) {
            if (t - joinStart_ > kJoinTimeoutSec) {
                event(kEvError, nameOf(hostId_), "No answer from %s. They must host a session with Paradox loaded.",
                      nameOf(hostId_).c_str());
                resetToSolo();
                return;
            }
            if (t - lastHello_ >= kHelloRetrySec) {
                lastHello_ = t;
                sendHello(hostId_, kHelloJoin);
            }
            return;
        }
        auto it = peers_.find(hostId_);
        if (it == peers_.end() || t - it->second.lastSeen > kPeerTimeoutSec) {
            event(kEvError, nameOf(hostId_), "Lost connection to the host");
            resetToSolo();
            return;
        }
        if (t - lastHeartbeat_ >= kHeartbeatSec) {
            lastHeartbeat_ = t;
            wire::Writer w(wire::Type::Heartbeat, session_);
            writeHeartbeat(w);
            sendTo(hostId_, w);
        }
    }

    void hostUpdate(double t) {
        pollAccept(t);
        if (hooks_.gamePlayers && t - lastAutoInvite_ >= kAutoInviteSec) {
            lastAutoInvite_ = t;
            for (uint64_t id : hooks_.gamePlayers())
                if (id && id != self_ && !peers_.count(id)) inviteLocked(id, false);
        }
        std::vector<uint64_t> drop;
        for (auto& [id, p] : peers_) {
            if (!p.connected) {
                if (t - p.invitedAt > kInviteTimeoutSec && !isGamePlayer(id)) {
                    event(kEvWarn, nameOf(id), "%s did not answer the invitation", nameOf(id).c_str());
                    drop.push_back(id);
                } else if (t - p.lastHelloSent >= kInviteRetrySec) {
                    p.lastHelloSent = t;
                    sendHello(id, kHelloInvite);
                }
            } else if (t - p.lastSeen > kPeerTimeoutSec) {
                event(kEvWarn, nameOf(id), "%s timed out", nameOf(id).c_str());
                broadcastNotice(kEvWarn, id, nameOf(id) + " timed out", id);
                drop.push_back(id);
            }
        }
        for (uint64_t id : drop) dropPeer(id);
        if (t - lastHeartbeat_ >= kHeartbeatSec) {
            lastHeartbeat_ = t;
            sendHostHeartbeats(t);
        }
        for (auto it = details_.begin(); it != details_.end();) {
            if (t - it->sent > kDetailTimeoutSec) {
                event(kEvWarn, nameOf(it->peer), "No hash details from %s", nameOf(it->peer).c_str());
                it = details_.erase(it);
            } else {
                ++it;
            }
        }
        coordinator(t);
    }

    bool hostAccepts(uint64_t origin, std::string& why) {
        if (origin != self_) {
            if (!cfg_.allowClientEdits) { why = "The host has disabled edits from other players"; return false; }
            auto it = peers_.find(origin);
            if (it == peers_.end() || !it->second.connected) { why = "Not part of the session"; return false; }
            if (!it->second.compatible) { why = "Incompatible with the host: " + it->second.reason; return false; }
        }
        if (queue_.size() >= kMaxQueue) { why = "Too many pending edits"; return false; }
        if (cfg_.requireAllPeers) {
            for (auto& [id, p] : peers_) {
                if (id == self_) continue;
                if (!p.connected) { why = "Waiting for " + nameOf(id) + " to connect (Paradox must be loaded)"; return false; }
                if (!p.compatible) { why = nameOf(id) + " is incompatible: " + p.reason; return false; }
            }
        }
        return true;
    }

    // ------------------------------------------------------------ commands
    const CommandType* findType(uint16_t id) const {
        auto it = types_.find(id);
        return it == types_.end() ? nullptr : &it->second;
    }

    std::string describe(const Command& c) {
        if (c.type == kRepairType) return describeRepair(c);
        const CommandType* t = findType(c.type);
        if (!t) return "Unknown edit #" + std::to_string(c.type);
        if (t->describe) {
            std::string s = t->describe(c);
            if (!s.empty()) return s;
        }
        return t->name ? std::string(t->name) : "Edit #" + std::to_string(c.type);
    }

    bool runCommand(const Command& c, std::string& error) {
        try {
            if (c.type == kRepairType) return applyRepair(c, error);
            const CommandType* t = findType(c.type);
            if (!t) { error = "unknown command type " + std::to_string(c.type); return false; }
            return t->apply(c, error);
        } catch (...) {
            error = "edit raised an exception";
            return false;
        }
    }

    void applySoloQueue() {
        while (!queue_.empty()) {
            Queued q = std::move(queue_.front());
            queue_.pop_front();
            if (q.repair) continue;
            q.cmd.seq = nextSeq_++;
            applyAndLog(q.cmd, false);
        }
    }

    bool applyAndLog(const Command& c, bool late) {
        std::string err;
        const bool ok = runCommand(c, err);
        const std::string who = nameOf(c.origin);
        const std::string what = describe(c);
        if (ok) {
            stats_.applied++;
            event(kEvEdit, who, "%s%s", what.c_str(), late ? " (applied late - verifying)" : "");
        } else {
            stats_.failed++;
            event(kEvError, who, "Failed: %s (%s)", what.c_str(), err.empty() ? "no details" : err.c_str());
        }
        return ok;
    }

    void onCmdRequest(uint64_t from, wire::Reader& r) {
        const uint32_t reqId = r.u32();
        const uint16_t type = r.u16();
        std::vector<uint8_t> payload = r.blob(kMaxPayload);
        if (!r.done()) return;
        std::string why;
        if (type == kRepairType || !findType(type)) why = "Unknown edit type";
        else if (!inGame()) why = "The host has no game loaded";
        else hostAccepts(from, why);
        if (!why.empty()) {
            stats_.rejected++;
            Command tmp;
            tmp.type = type;
            tmp.payload = payload;
            tmp.origin = from;
            event(kEvWarn, nameOf(from), "Refused edit '%s': %s", describe(tmp).c_str(), why.c_str());
            wire::Writer w(wire::Type::CmdReject, session_);
            w.u32(reqId).u16(type).str(why);
            sendTo(from, w);
            return;
        }
        Queued q;
        q.cmd.type = type;
        q.cmd.payload = std::move(payload);
        q.cmd.origin = from;
        queue_.push_back(std::move(q));
    }

    void onReject(wire::Reader& r) {
        r.u32();
        const uint16_t type = r.u16();
        const std::string why = Clip(r.str(512), 512);
        if (!r.done()) return;
        stats_.rejected++;
        const CommandType* t = findType(type);
        event(kEvWarn, nameOf(hostId_), "The host refused your edit%s%s: %s", t && t->name ? " " : "",
              t && t->name ? t->name : "", why.c_str());
    }

    void onCommit(wire::Reader& r, bool repairMsg) {
        if (excluded_) return;
        Command c;
        c.seq = r.u32();
        c.type = r.u16();
        c.origin = r.u64();
        c.execTick = r.u64();
        c.payload = r.blob(kMaxPacket);
        if (!r.done() || c.seq == 0) return;
        if (repairMsg != (c.type == kRepairType)) return;
        if (c.seq < nextApply_ || pending_.count(c.seq)) return;   // duplicate
        if (pending_.size() >= kMaxPendingCommits) {
            event(kEvError, "Paradox", "Too many queued edits; dropping #%u", c.seq);
            return;
        }
        if (role_ == Role::Client) stats_.committed++;
        pending_.emplace(c.seq, std::move(c));
        applyPipeline();
    }

    // Applies received commits strictly in sequence order; scheduled ones wait for their tick.
    void applyPipeline() {
        while (!pending_.empty()) {
            auto it = pending_.begin();
            if (it->first < nextApply_) { pending_.erase(it); continue; }
            if (it->first != nextApply_) {
                // Gap: wait (the reliable channel delivers in order). A commit that never arrives
                // (send failure, dropped oversized packet) must not stall this PC forever: skip it
                // and let the watchdog find and repair whatever it changed.
                const double now_ = now();
                if (gapSince_ < 0) gapSince_ = now_;
                if (now_ - gapSince_ < kGapTimeoutSec) break;
                event(kEvError, "Paradox", "Edit(s) #%u-#%u never arrived; skipping them and asking for a check",
                      nextApply_, it->first - 1);
                nextApply_ = it->first;
                gapSince_ = -1;
                if (role_ == Role::Client && joined_) askHostForCheck("Missed edits from the host");
                continue;
            }
            gapSince_ = -1;
            const Command& c = it->second;
            const uint64_t t = tick();
            bool late = false;
            if (c.execTick != 0 && hooks_.tick) {
                if (t < c.execTick) break;
                late = t > c.execTick;
            }
            const bool ok = applyAndLog(c, late);
            std::string err;
            if (!ok) err = "apply failed";
            wire::Writer w(wire::Type::CmdAck, session_);
            w.u32(c.seq).u8(ok ? 1 : 0).u8(late ? 1 : 0).u64(t).str(err);
            sendTo(hostId_, w);
            pending_.erase(it);
            ++nextApply_;
        }
    }

    void onAck(uint64_t from, wire::Reader& r) {
        const uint32_t seq = r.u32();
        const bool ok = r.u8() != 0;
        const bool late = r.u8() != 0;
        r.u64();
        const std::string err = Clip(r.str(512), 512);
        if (!r.done()) return;
        if (from != self_) {
            PeerState& p = peers_[from];
            p.lastAckSeq = std::max(p.lastAckSeq, seq);
        }
        if (!ok || late) {
            needsCheck_.insert(from);
            if (!ok && from != self_)
                event(kEvError, nameOf(from), "%s failed to apply edit #%u (%s)", nameOf(from).c_str(), seq, err.c_str());
        }
        auto rf = repairsInFlight_.find(seq);
        if (rf != repairsInFlight_.end() && rf->second.pendingTargets.erase(from)) {
            if (ok) markRepaired(rf->second.section, rf->second.entries, from);
            if (rf->second.pendingTargets.empty()) repairsInFlight_.erase(rf);
        }
        auto a = co_.acks.find(seq);
        if (a != co_.acks.end()) a->second.insert(from);
    }

    // ------------------------------------------------------------ repair command
    std::string describeRepair(const Command& c) {
        wire::Reader r(c.payload);
        const std::string section = Clip(r.str(128), 128);
        const uint32_t nt = r.u32();
        std::string who;
        for (uint32_t i = 0; i < nt && i < kMaxTargets && r.ok(); ++i) {
            const uint64_t id = r.u64();
            if (!r.ok()) break;
            if (!who.empty()) who += ", ";
            who += nameOf(id);
        }
        const uint32_t ne = r.u32();
        if (!r.ok()) return "Repair (malformed)";
        char buf[512];
        std::snprintf(buf, sizeof buf, "Repaired %u %s entr%s from the host for %s", ne, section.c_str(),
                      ne == 1 ? "y" : "ies", who.c_str());
        return buf;
    }

    bool applyRepair(const Command& c, std::string& error) {
        wire::Reader r(c.payload);
        const std::string section = r.str(128);
        const uint32_t nt = r.u32();
        if (!r.ok() || nt > kMaxTargets) { error = "malformed repair"; return false; }
        bool target = false;
        for (uint32_t i = 0; i < nt; ++i)
            if (r.u64() == self_ && self_) target = true;
        const uint32_t ne = r.u32();
        if (!r.ok() || ne > (uint32_t)kMaxSectionEntries) { error = "malformed repair"; return false; }
        if (!target) return true;   // our state already matches the host
        HashSection* s = nullptr;
        for (auto& sec : sections_)
            if (sec.name == section) s = &sec;
        if (!s || !s->restore) { error = "section '" + section + "' cannot be repaired"; return false; }
        uint32_t failed = 0;
        for (uint32_t i = 0; i < ne; ++i) {
            const int entry = r.i32();
            std::vector<uint8_t> blob = r.blob(kMaxRepairPayload);
            if (!r.ok()) { error = "malformed repair"; return false; }
            wire::Reader er(blob);
            if (!s->restore(entry, er)) ++failed;
        }
        if (!r.done()) { error = "malformed repair"; return false; }
        if (failed) { error = std::to_string(failed) + " entries could not be restored"; return false; }
        return true;
    }

    // Builds the payload from the host's current state (taken while the barrier holds every PC at T).
    // Entries beyond the size cap are re-queued.
    bool buildRepair(Queued& q, Command& out) {
        const HashSection* s = nullptr;
        for (auto& sec : sections_)
            if (sec.name == q.section) s = &sec;
        if (!s || !s->snapshot) {
            event(kEvError, "Paradox", "Section '%s' has no repair support; a host save + reload is needed",
                  q.section.c_str());
            return false;
        }
        std::vector<std::pair<int, std::vector<uint8_t>>> snaps;
        std::vector<int> rest;
        size_t bytes = 0;
        // The whole RepairData packet must stay under Steam's 512 KB message limit, otherwise it is
        // never delivered and every peer stalls on the missing sequence number.
        for (size_t i = 0; i < q.entries.size(); ++i) {
            const int e = q.entries[i];
            wire::Writer w;
            if (!s->snapshot(e, w)) continue;
            const size_t sz = w.raw().size() + 8;
            if (sz > kMaxRepairPayload) {
                event(kEvError, "Paradox", "%s entry %d is too large to repair (%zu bytes)", q.section.c_str(), e, sz);
                continue;
            }
            if (bytes + sz > kMaxRepairPayload) {
                rest.assign(q.entries.begin() + (std::ptrdiff_t)i, q.entries.end());
                break;
            }
            bytes += sz;
            snaps.emplace_back(e, std::move(w.raw()));
        }
        if (!rest.empty()) {
            Queued more;
            more.repair = true;
            more.section = q.section;
            more.entries = std::move(rest);
            for (int e : more.entries) repairPending_.insert({q.section, e});
            more.targets = q.targets;
            more.cmd.type = kRepairType;
            more.cmd.origin = self_;
            queue_.push_front(std::move(more));
        }
        if (snaps.empty()) return false;
        wire::Writer w;
        w.str(q.section).u32((uint32_t)q.targets.size());
        for (uint64_t id : q.targets) w.u64(id);
        w.u32((uint32_t)snaps.size());
        for (auto& [e, data] : snaps) w.i32(e).blob(data);
        out = q.cmd;
        out.type = kRepairType;
        out.origin = self_;
        out.payload = std::move(w.raw());
        q.entries.clear();
        for (auto& [e, data] : snaps) q.entries.push_back(e);
        return true;
    }

    void queueRepair(const std::string& section, std::vector<int> entries, std::vector<uint64_t> targets, bool manual) {
        std::vector<int> fresh;
        for (int e : entries)
            if (e >= 0 && (manual || !repairPending_.count({section, e}))) fresh.push_back(e);
        if (fresh.empty() || targets.empty()) return;
        if (targets.size() > kMaxTargets) targets.resize(kMaxTargets);
        for (int e : fresh) repairPending_.insert({section, e});
        Queued q;
        q.repair = true;
        q.section = section;
        q.entries = std::move(fresh);
        q.targets = std::move(targets);
        q.cmd.type = kRepairType;
        q.cmd.origin = self_;
        queue_.push_back(std::move(q));
    }

    void markRepaired(const std::string& section, const std::vector<int>& entries, uint64_t peer) {
        uint32_t n = 0;
        for (auto& d : divergences_) {
            if (d.repaired || d.peer != peer || d.section != section) continue;
            if (std::find(entries.begin(), entries.end(), d.entry) == entries.end()) continue;
            d.repaired = true;
            ++n;
        }
        stats_.repairs += n;
        checkRequested_ = true;   // verify the repair took
    }

    // ------------------------------------------------------------ host coordinator
    void coordinator(double t) {
        switch (co_.phase) {
        case Phase::Idle:      coordIdle(t); break;
        case Phase::Pausing:   coordPausing(t); break;
        case Phase::WaitReady: coordWaitReady(t); break;
        case Phase::WaitAcks:  coordWaitAcks(t); break;
        case Phase::WaitHash:  coordWaitHash(t); break;
        }
    }

    Command commitOne(Queued& q, uint64_t execTick, const std::vector<uint64_t>& recipients) {
        Command c;
        if (q.repair) {
            for (int e : q.entries) repairPending_.erase({q.section, e});
            if (!buildRepair(q, c)) return Command{};
            for (int e : q.entries) repairAttempts_[{q.section, e}]++;
        } else {
            c = std::move(q.cmd);
        }
        c.seq = nextSeq_++;
        c.execTick = execTick;
        wire::Writer w(q.repair ? wire::Type::RepairData : wire::Type::CmdCommit, session_);
        w.u32(c.seq).u16(c.type).u64(c.origin).u64(c.execTick).blob(c.payload);
        auto& buf = w.finish();
        for (uint64_t id : recipients) sendBuf(id, buf);
        stats_.committed++;
        if (q.repair) {
            RepairInFlight rf;
            rf.section = q.section;
            rf.entries = q.entries;
            for (uint64_t id : q.targets)
                if (alive(id)) rf.pendingTargets.insert(id);
            if (!rf.pendingTargets.empty()) {
                repairsInFlight_[c.seq] = std::move(rf);
                while (repairsInFlight_.size() > kMaxRepairsInFlight) repairsInFlight_.erase(repairsInFlight_.begin());
            }
        }
        return c;
    }

    std::vector<uint64_t> recipients() const {
        std::vector<uint64_t> out = activeRemotes();
        out.push_back(self_);
        return out;
    }

    void coordIdle(double t) {
        if (!needsCheck_.empty()) checkRequested_ = true;
        const std::vector<uint64_t> remotes = activeRemotes();
        if (!queue_.empty() && inGame()) {
            if (remotes.empty()) {
                // Alone in the session: nothing to synchronise with.
                const auto to = recipients();
                while (!queue_.empty()) {
                    Queued q = std::move(queue_.front());
                    queue_.pop_front();
                    if (q.repair) { for (int e : q.entries) repairPending_.erase({q.section, e}); continue; }
                    commitOne(q, 0, to);
                }
                return;
            }
            const bool scheduled = cfg_.mode == ApplyMode::Scheduled && hooks_.tick;
            if (scheduled) {
                const auto to = recipients();
                const uint64_t execTick = paused() ? tick() : tick() + cfg_.leadTicks;
                while (!queue_.empty() && !queue_.front().repair) {
                    Queued q = std::move(queue_.front());
                    queue_.pop_front();
                    commitOne(q, execTick, to);
                }
                if (queue_.empty()) return;
            }
            // Scheduled edits already committed must be applied everywhere before a pausing barrier:
            // frozen at T < execTick they could never apply (ack timeouts) and would land after the
            // barrier's edits/repair snapshot, out of order. The host applies its own copy at the same
            // tick as everyone, so waiting for its pipeline to drain is enough.
            if (nextApply_ < nextSeq_) {
                if (backlogSince_ < 0) backlogSince_ = t;
                if (t - backlogSince_ < kBacklogWaitSec) return;
                event(kEvWarn, "Paradox", "Scheduled edits are still waiting for their tick; continuing anyway");
            }
            backlogSince_ = -1;
            startBarrier(Purpose::Commit, false, t);
            return;
        }
        if (sections_.empty() || !inGame()) { checkRequested_ = false; return; }
        const bool due = checkRequested_ || (cfg_.hashIntervalSec > 0 && t - lastCheckAt_ >= cfg_.hashIntervalSec);
        if (!due) return;
        if (remotes.empty()) {
            checkRequested_ = false;
            lastCheckAt_ = t;
            return;
        }
        startBarrier(Purpose::Hash, false, t);
    }

    void startBarrier(Purpose purpose, bool fallback, double t) {
        co_ = Coord{};
        co_.id = ++barrierCounter_;
        co_.purpose = purpose;
        co_.fallback = fallback;
        co_.participants = recipients();
        co_.phaseStart = t;
        co_.pause = purpose == Purpose::Commit || fallback;
        if (purpose == Purpose::Hash) { reports_.clear(); details_.clear(); }
        if (co_.pause) {
            if (canPause() && !paused()) {
                hooks_.setPaused(true);
                co_.pausedByUs = true;
            }
            co_.phase = Phase::Pausing;
            coordPausing(t);
        } else {
            co_.T = tick();
            sendBarrier();
            co_.phase = Phase::WaitHash;
        }
    }

    void sendBarrier() {
        wire::Writer w(wire::Type::Barrier, session_);
        w.u32(co_.id).u64(co_.T).u8((uint8_t)co_.purpose).u8(co_.pause ? 1 : 0);
        auto& buf = w.finish();
        for (uint64_t id : co_.participants) sendBuf(id, buf);
    }

    void coordPausing(double t) {
        // T is chosen only once the host's own simulation is actually frozen.
        if (canPause() && !paused() && t - co_.phaseStart < kPauseWaitSec) return;
        if (canPause() && !paused())
            event(kEvWarn, "Paradox", "The game did not pause; applying at the current tick anyway");
        co_.T = tick();
        sendBarrier();
        co_.phase = co_.purpose == Purpose::Commit ? Phase::WaitReady : Phase::WaitHash;
        co_.phaseStart = t;
    }

    void pruneParticipants() {
        std::erase_if(co_.participants, [&](uint64_t id) { return !alive(id); });
    }

    void coordWaitReady(double t) {
        pruneParticipants();
        bool all = true;
        for (uint64_t id : co_.participants)
            if (!co_.ready.count(id)) all = false;
        if (!all && t - co_.phaseStart < kBarrierTimeoutSec) return;
        for (uint64_t id : co_.participants) {
            auto it = co_.ready.find(id);
            if (it == co_.ready.end()) {
                event(kEvWarn, nameOf(id), "%s did not reach the sync point in time; their game will be verified",
                      nameOf(id).c_str());
                needsCheck_.insert(id);
            } else if (!it->second.atTick) {
                event(kEvWarn, nameOf(id), "%s was at tick %llu instead of %llu; their game will be verified",
                      nameOf(id).c_str(), (unsigned long long)it->second.tick, (unsigned long long)co_.T);
                needsCheck_.insert(id);
            }
        }
        // Peers that joined after the barrier started still get the commits (their seq numbering
        // starts at the Welcome) but never froze at T, so verify them.
        const auto to = recipients();
        for (uint64_t id : to)
            if (std::find(co_.participants.begin(), co_.participants.end(), id) == co_.participants.end())
                needsCheck_.insert(id);
        for (uint32_t n = 0; n < kBatchMax && !queue_.empty(); ++n) {
            Queued q = std::move(queue_.front());
            queue_.pop_front();
            Command c = commitOne(q, 0, to);
            if (c.seq) {
                co_.batch.push_back(c.seq);
                co_.acks[c.seq];
            }
        }
        co_.phase = Phase::WaitAcks;
        co_.phaseStart = t;
        coordWaitAcks(t);
    }

    void coordWaitAcks(double t) {
        pruneParticipants();
        bool all = true;
        for (uint32_t seq : co_.batch)
            for (uint64_t id : co_.participants)
                if (!co_.acks[seq].count(id)) all = false;
        if (!all && t - co_.phaseStart < kAckTimeoutSec) return;
        if (!all) {
            for (uint64_t id : co_.participants) {
                for (uint32_t seq : co_.batch) {
                    if (co_.acks[seq].count(id)) continue;
                    event(kEvWarn, nameOf(id), "%s did not confirm edit #%u; their game will be verified",
                          nameOf(id).c_str(), seq);
                    needsCheck_.insert(id);
                    break;
                }
            }
        }
        releaseBarrier();
    }

    void releaseBarrier() {
        wire::Writer w(wire::Type::BarrierRelease, session_);
        w.u32(co_.id);
        auto& buf = w.finish();
        for (uint64_t id : co_.participants) sendBuf(id, buf);
        if (co_.pausedByUs && canPause() && paused()) hooks_.setPaused(false);
        co_ = Coord{};
        if (!needsCheck_.empty()) checkRequested_ = true;
    }

    void onBarrierReady(uint64_t from, wire::Reader& r) {
        const uint32_t id = r.u32();
        const uint64_t t = r.u64();
        const bool atTick = r.u8() != 0;
        if (!r.done() || co_.phase != Phase::WaitReady || id != co_.id) return;
        co_.ready[from] = BarrierReport{t, atTick && t == co_.T};
    }

    // ------------------------------------------------------------ watchdog (host side)
    void onHashReport(uint64_t from, wire::Reader& r) {
        const uint32_t round = r.u32();
        HashRep rep;
        rep.tick = r.u64();
        const uint16_t n = r.u16();
        if (!r.ok() || n > kMaxSections) return;
        for (uint16_t i = 0; i < n; ++i) {
            SectionDigest d;
            d.name = Clip(r.str(128), 128);
            d.count = r.u32();
            d.digest = r.u64();
            if (!r.ok()) return;
            rep.sections.push_back(std::move(d));
        }
        if (!r.done()) return;
        if (co_.phase != Phase::WaitHash || round != co_.id) return;
        reports_[from] = std::move(rep);
    }

    void coordWaitHash(double t) {
        pruneParticipants();
        // An edit waiting behind a slow, barrier-free round takes priority; retry the check shortly.
        if (!co_.pause && !queue_.empty()) {
            releaseBarrier();
            checkRequested_ = true;
            return;
        }
        bool all = true;
        for (uint64_t id : co_.participants)
            if (!reports_.count(id)) all = false;
        if (!all && t - co_.phaseStart < (co_.pause ? kBarrierTimeoutSec : kHashRoundSec)) return;

        std::vector<uint64_t> missed;
        for (uint64_t id : co_.participants) {
            auto it = reports_.find(id);
            if (it == reports_.end() || it->second.tick != co_.T) missed.push_back(id);
        }
        if (!missed.empty() && !co_.fallback) {
            // Someone was past T (or silent): retry once with the game paused at a common tick.
            releaseBarrier();
            startBarrier(Purpose::Hash, true, t);
            return;
        }
        evaluateRound(t, missed);
        releaseBarrier();
    }

    void evaluateRound(double t, const std::vector<uint64_t>& missed) {
        stats_.hashChecks++;
        stats_.lastHashCheck = t;
        checkRequested_ = false;
        needsCheck_.clear();
        lastCheckAt_ = t;

        auto selfRep = reports_.find(self_);
        if (selfRep == reports_.end() || selfRep->second.tick != co_.T || cacheRound_ != co_.id) {
            event(kEvWarn, "Paradox", "Desync check skipped: the host could not hash at tick %llu",
                  (unsigned long long)co_.T);
            return;
        }
        bool anyMismatch = false, allChecked = true;
        for (uint64_t id : co_.participants) {
            if (id == self_) continue;
            if (std::find(missed.begin(), missed.end(), id) != missed.end()) {
                allChecked = false;
                event(kEvWarn, nameOf(id), "Could not verify %s (not at tick %llu)", nameOf(id).c_str(),
                      (unsigned long long)co_.T);
                continue;
            }
            const HashRep& rep = reports_[id];
            bool match = true;
            for (size_t hs = 0; hs < sections_.size() && hs < cache_.size(); ++hs) {
                const std::string& name = sections_[hs].name;
                const uint64_t hostDigest = DigestOf(cache_[hs].data(), cache_[hs].size());
                int peerIdx = -1;
                for (size_t i = 0; i < rep.sections.size(); ++i)
                    if (rep.sections[i].name == name) peerIdx = (int)i;
                if (peerIdx < 0) {
                    match = false;
                    event(kEvWarn, nameOf(id), "%s did not report section %s", nameOf(id).c_str(), name.c_str());
                    continue;
                }
                const SectionDigest& pd = rep.sections[(size_t)peerIdx];
                if (pd.digest == hostDigest && pd.count == cache_[hs].size()) continue;
                match = false;
                stats_.mismatches++;
                event(kEvWarn, nameOf(id), "Desync: %s's %s differ from the host at tick %llu", nameOf(id).c_str(),
                      name.c_str(), (unsigned long long)co_.T);
                requestDetail(id, cacheRound_, (uint16_t)peerIdx, (int)hs,
                              std::max<uint32_t>(pd.count, (uint32_t)cache_[hs].size()));
            }
            PeerState& p = peers_[id];
            p.inSync = match;
            p.checked = true;
            if (!match) anyMismatch = true;
        }
        if (anyMismatch) {
            if (cfg_.pauseOnDesync && !cfg_.autoRepair) pauseForDesync();
        } else if (allChecked) {
            repairAttempts_.clear();
        }
    }

    void pauseForDesync() {
        if (canPause() && !paused()) hooks_.setPaused(true);
        const std::string text = "Desync detected - game paused by Paradox. See the Multiplayer page.";
        event(kEvError, "Paradox", "%s", text.c_str());
        broadcastNotice(kEvError, self_, text, 0);
    }

    void requestDetail(uint64_t peer, uint32_t round, uint16_t peerSection, int hostSection, uint32_t count) {
        uint8_t level = 0;
        uint32_t n = count;
        if (count > kDetailMax) {
            level = 1;
            n = std::min<uint32_t>((count + kBucketSize - 1) / kBucketSize, kDetailMax);
        }
        sendDetailRequest(peer, round, peerSection, hostSection, level, 0, std::max<uint32_t>(n, 1));
    }

    // 'round' is the host's cached barrier round (fallback; drill-downs are sent after the barrier is
    // released) or the checkpoint slice (lockstep).
    void sendDetailRequest(uint64_t peer, uint32_t round, uint16_t peerSection, int hostSection, uint8_t level,
                           uint32_t first, uint32_t count) {
        details_.push_back(DetailReq{peer, round, peerSection, hostSection, level, first, now()});
        wire::Writer w(wire::Type::HashDetail, session_);
        w.u32(round).u16(peerSection).u8(level).u32(first).u32(count);
        sendTo(peer, w);
    }

    void onHashDetailReply(uint64_t from, wire::Reader& r) {
        const uint32_t round = r.u32();
        const uint16_t section = r.u16();
        const uint8_t level = r.u8();
        const uint32_t first = r.u32();
        const uint32_t total = r.u32();
        const uint32_t n = r.u32();
        if (!r.ok() || n > kDetailMax || level > 1) return;
        std::vector<uint64_t> hashes(n);
        for (uint32_t i = 0; i < n; ++i) hashes[i] = r.u64();
        if (!r.done()) return;
        auto it = std::find_if(details_.begin(), details_.end(), [&](const DetailReq& d) {
            return d.peer == from && d.round == round && d.peerSection == section && d.level == level && d.first == first;
        });
        if (it == details_.end()) return;
        const DetailReq req = *it;
        details_.erase(it);
        std::shared_ptr<const Checkpoint> ck;   // keeps the lockstep hashes alive while we use them
        const std::vector<uint64_t>* hvp = nullptr;
        const HashSection* secp = nullptr;
        std::string secName;
        uint64_t atTick = 0;
        if (ls_) {
            ck = lsFindCheckpoint(round);
            if (!ck || req.hostSection < 0 || (size_t)req.hostSection >= ck->sections.size()) {
                event(kEvWarn, "Paradox", "Checkpoint of slice %u is no longer available on the host", round);
                return;
            }
            hvp = &ck->sections[(size_t)req.hostSection].hashes;
            secName = ck->sections[(size_t)req.hostSection].name;
            for (auto& sec : sections_)
                if (sec.name == secName) secp = &sec;
            atTick = round;
        } else {
            if (round != cacheRound_ || req.hostSection < 0 || (size_t)req.hostSection >= cache_.size()) return;
            hvp = &cache_[(size_t)req.hostSection];
            secp = &sections_[(size_t)req.hostSection];
            secName = secp->name;
            atTick = cacheTick_;
        }
        if (total == kUnavailable) {
            event(kEvWarn, nameOf(from), "%s no longer has hashes for that check", nameOf(from).c_str());
            return;
        }
        const std::vector<uint64_t>& hv = *hvp;
        if (level == 1) {
            uint32_t drilled = 0;
            for (uint32_t i = 0; i < n && drilled < kMaxDetailBuckets; ++i) {
                const uint32_t b = first + i;
                if (bucketDigest(hv, b) == hashes[i]) continue;
                ++drilled;
                sendDetailRequest(from, round, section, req.hostSection, 0, b * kBucketSize, kBucketSize);
            }
            return;
        }
        if (first == 0 && total != hv.size())
            addDivergence(secName, -1, "Entry count differs: host " + std::to_string(hv.size()) + ", peer " +
                          std::to_string(total), 0, 0, from, atTick);
        std::vector<int> diverged;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t e = first + i;
            if (e >= hv.size()) break;
            if (hv[e] == hashes[i]) continue;
            if (ls_ && lsRepairedSince(secName, (int)e, round)) continue;   // stale: repaired after that checkpoint
            std::string desc;
            if (secp && secp->describe) desc = secp->describe((int)e);
            if (desc.empty()) desc = secName + " entry " + std::to_string(e);
            if (addDivergence(secName, (int)e, desc, hv[e], hashes[i], from, atTick)) diverged.push_back((int)e);
        }
        if (!diverged.empty() && cfg_.autoRepair) {
            if (!secp || !secp->snapshot || !secp->restore) {
                event(kEvError, "Paradox", "%s cannot be repaired automatically; a host save + reload is needed",
                      secName.c_str());
                if (cfg_.pauseOnDesync) pauseForDesync();
                return;
            }
            if (ls_) lsRequestRepair(secName, std::move(diverged), false);
            else queueRepair(secName, std::move(diverged), {from}, false);
        }
    }

    uint64_t bucketDigest(const std::vector<uint64_t>& v, uint32_t bucket) const {
        const size_t begin = (size_t)bucket * kBucketSize;
        if (begin >= v.size()) return 0;
        const size_t n = std::min<size_t>(kBucketSize, v.size() - begin);
        return DigestOf(v.data() + begin, n);
    }

    // Returns true if the entry should be auto-repaired.
    bool addDivergence(const std::string& section, int entry, const std::string& desc, uint64_t hostHash,
                       uint64_t peerHash, uint64_t peer, uint64_t atTick) {
        Divergence* existing = nullptr;
        for (auto& d : divergences_)
            if (!d.repaired && d.peer == peer && d.section == section && d.entry == entry) existing = &d;
        if (existing) {
            existing->hostHash = hostHash;
            existing->peerHash = peerHash;
            existing->tick = atTick;
            existing->description = desc;
        } else {
            divergences_.push_front(Divergence{section, entry, desc, hostHash, peerHash, peer, atTick, false});
            while (divergences_.size() > kMaxDivergences) divergences_.pop_back();
            event(kEvWarn, nameOf(peer), "Diverged: %s", desc.c_str());
        }
        if (entry < 0) return false;
        const int attempts = repairAttempts_[{section, entry}];
        if (attempts >= kMaxRepairAttempts) {
            if (attempts == kMaxRepairAttempts) {
                repairAttempts_[{section, entry}]++;
                event(kEvError, "Paradox", "%s keeps diverging after %d repairs; save on the host and reload everywhere",
                      desc.c_str(), kMaxRepairAttempts);
                if (cfg_.pauseOnDesync) pauseForDesync();
            }
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------ barrier / hashing (every participant)
    void onBarrier(wire::Reader& r) {
        const uint32_t id = r.u32();
        const uint64_t T = r.u64();
        const uint8_t purpose = r.u8();
        const bool pause = r.u8() != 0;
        if (!r.done() || purpose > (uint8_t)Purpose::Hash || excluded_) return;
        if (lb_.active && lb_.id == id) return;   // duplicate: keep pausedByUs so the pause is undone
        if (lb_.active) finishLocalBarrier();
        lb_ = LocalBarrier{};
        lb_.active = true;
        lb_.id = id;
        lb_.T = T;
        lb_.purpose = (Purpose)purpose;
        lb_.pause = pause;
        progressLocalBarrier();
    }

    void progressLocalBarrier() {
        if (!lb_.active || lb_.reported) return;
        // "State at T" includes every scheduled edit due by T, on every PC: apply them before sampling,
        // whatever order the barrier, the commit and the tick change were observed in.
        applyPipeline();
        uint64_t t = tick();
        if (lb_.purpose == Purpose::Hash) {
            if (t < lb_.T) return;                // keep running until T (PreTick catches it exactly)
            if (t == lb_.T) computeHashes(lb_.id, t);
            sendHashReport(lb_.id, t, t == lb_.T);
            lb_.reported = true;
            return;
        }
        if (t < lb_.T) return;                    // behind: run on until T, then freeze
        if (canPause() && !paused()) {
            hooks_.setPaused(true);
            lb_.pausedByUs = true;
            if (!paused()) return;                // report once the pause has taken effect
        }
        t = tick();
        wire::Writer w(wire::Type::BarrierReady, session_);
        w.u32(lb_.id).u64(t).u8(t == lb_.T ? 1 : 0);
        sendTo(hostId_, w);
        lb_.reported = true;
    }

    void onBarrierRelease(wire::Reader& r) {
        const uint32_t id = r.u32();
        if (!r.done() || !lb_.active || lb_.id != id) return;
        finishLocalBarrier();
    }

    void finishLocalBarrier() {
        // Only undo a pause we caused; a pause that was already there (user or networked) stays.
        if (lb_.pausedByUs && canPause() && paused()) hooks_.setPaused(false);
        lb_ = LocalBarrier{};
    }

    void computeHashes(uint32_t round, uint64_t t) {
        cacheRound_ = round;
        cacheTick_ = t;
        cache_.assign(sections_.size(), {});
        for (size_t i = 0; i < sections_.size(); ++i) {
            const int n = std::clamp(sections_[i].entryCount(), 0, kMaxSectionEntries);
            auto& v = cache_[i];
            v.resize((size_t)n);
            for (int e = 0; e < n; ++e) v[(size_t)e] = sections_[i].hashEntry(e);
        }
        if (role_ == Role::Client) {
            stats_.hashChecks++;
            stats_.lastHashCheck = now();
        }
    }

    void sendHashReport(uint32_t round, uint64_t t, bool valid) {
        wire::Writer w(wire::Type::HashReport, session_);
        w.u32(round).u64(t);
        if (!valid || cacheRound_ != round) {
            w.u16(0);
        } else {
            w.u16((uint16_t)sections_.size());
            for (size_t i = 0; i < sections_.size(); ++i)
                w.str(sections_[i].name).u32((uint32_t)cache_[i].size()).u64(DigestOf(cache_[i].data(), cache_[i].size()));
        }
        sendTo(hostId_, w);
    }

    void onHashDetail(wire::Reader& r) {
        const uint32_t round = r.u32();
        const uint16_t section = r.u16();
        const uint8_t level = r.u8();
        const uint32_t first = r.u32();
        const uint32_t count = r.u32();
        if (!r.done() || level > 1) return;
        wire::Writer w(wire::Type::HashDetailReply, session_);
        w.u32(round).u16(section).u8(level).u32(first);
        std::shared_ptr<const Checkpoint> ck;
        const std::vector<uint64_t>* vp = nullptr;
        if (ls_) {
            ck = lsFindCheckpoint(round);
            if (ck && section < ck->sections.size()) vp = &ck->sections[section].hashes;
        } else if (round == cacheRound_ && section < cache_.size()) {
            vp = &cache_[section];
        }
        if (!vp) {
            w.u32(kUnavailable).u32(0);
            sendTo(hostId_, w);
            return;
        }
        const std::vector<uint64_t>& v = *vp;
        w.u32((uint32_t)v.size());
        const uint32_t want = std::min(count, kDetailMax);
        std::vector<uint64_t> out;
        out.reserve(want);
        for (uint32_t i = 0; i < want; ++i) {
            const uint64_t idx = (uint64_t)first + i;
            if (level == 0) {
                if (idx >= v.size()) break;
                out.push_back(v[(size_t)idx]);
            } else {
                if (idx * kBucketSize >= v.size()) break;
                out.push_back(bucketDigest(v, (uint32_t)idx));
            }
        }
        w.u32((uint32_t)out.size());
        for (uint64_t h : out) w.u64(h);
        sendTo(hostId_, w);
    }

    // ============================================================ lockstep transport
    // ------------------------------------------------------------ role follows the game (main thread)
    void lsSyncRole(double t) {
        const bool avail = (bool)hooks_.injectCommand && gameIsMultiplayer();
        const ApplyMode pref = haveLocalSaved_ ? localSaved_.mode : cfg_.mode;
        lsWant_ = avail && pref == ApplyMode::Lockstep;
        if (!lsWant_) {
            if (ls_) lsLeave(avail ? "Lockstep was turned off" : "The game left multiplayer");
            return;
        }
        if (!self_) self_ = localId();
        if (!self_) return;
        const bool gHost = hooks_.gameIsHost ? hooks_.gameIsHost() : false;
        const uint64_t gHostId = gHost ? self_ : (hooks_.gameHostSteamId ? hooks_.gameHostSteamId() : 0);
        if (!gHost && (!gHostId || gHostId == self_)) {
            if (ls_) lsLeave("The game's host is unknown");
            return;
        }
        const Role want = gHost ? Role::Host : Role::Client;
        if (ls_ && role_ == want && hostId_ == gHostId) return;
        if (ls_) lsLeave("The game's host changed");
        else if (role_ != Role::Solo) leaveLocked("Switching to the game's lockstep command queue");
        lsEnter(want, gHostId, t);
    }

    void lsEnter(Role role, uint64_t gameHost, double t) {
        ls_ = true;
        lsActive_ = true;
        localPersona();   // caches the local name for the sim thread
        excluded_ = false;
        excludedReason_.clear();
        peers_.clear();
        roster_.clear();
        lastHeartbeat_ = -1e9;
        lsLastPrefetch_ = -1e9;
        if (role == Role::Host) {
            uint64_t mix[3] = {self_, (uint64_t)(t * 1e6), ++sessionCounter_};
            session_ = (uint32_t)(Fnv1a(mix, sizeof mix) & 0xFFFFFFFFu);
            if (!session_) session_ = 1;
            role_ = Role::Host;
            hostId_ = self_;
            joined_ = true;
            event(kEvInfo, nameOf(self_), "You host the game: edits travel through the game's lockstep command queue (session %08X)",
                  session_);
        } else {
            role_ = Role::Client;
            hostId_ = gameHost;
            joined_ = false;
            session_ = 0;
            joinStart_ = t;
            lastHello_ = -1e9;
            accept(gameHost);
            PeerState& p = peers_[gameHost];
            p.id = gameHost;
            p.reason = "No answer yet from the host's Paradox";
            p.lastSeen = t;
            event(kEvInfo, nameOf(gameHost), "%s hosts the game: edits travel through the game's lockstep command queue",
                  nameOf(gameHost).c_str());
        }
        lsUpdateSimFlags();
    }

    void lsLeave(const char* reason) {
        leaveLocked(reason);   // Goodbye to the peers, then resetToSolo() -> lsReset()
    }

    void lsReset() {
        ls_ = false;
        lsActive_ = false;
        lsCkEnabled_ = false;
        lsReports_.clear();
        lsHostDigests_.clear();
        lsLastReported_ = lsLastBroadcast_ = -1;
        lsHostCompared_ = false;
        lsHostCmpSlice_ = 0;
        lsInSyncWithHost_ = true;
        lsOutgoing_.clear();
        lsRepairSince_.clear();
        repairedAtSlice_.clear();
        std::lock_guard<std::mutex> sl(simMu_);
        ring_.clear();
        snapReq_.clear();
        repairOut_.clear();
        repairDone_.clear();
        forceCk_ = false;
    }

    // Client: the host's Paradox went silent or stopped; keep following the game and re-handshake.
    void lsLoseHost(const std::string& reason) {
        joined_ = false;
        session_ = 0;
        excluded_ = false;
        excludedReason_.clear();
        roster_.clear();
        lsHostDigests_.clear();
        lastHello_ = -1e9;
        PeerState& p = peers_[hostId_];
        p.id = hostId_;
        p.connected = false;
        p.checked = false;
        p.reason = reason;
    }

    // Host: a game player whose Paradox stopped answering stays listed (it is still in the game).
    void lsMarkMissing(uint64_t id, const std::string& reason) {
        auto it = peers_.find(id);
        if (it == peers_.end()) return;
        it->second.connected = false;
        it->second.compatible = true;
        it->second.checked = false;
        it->second.reason = reason;
        lsReports_.erase(id);
        std::erase_if(details_, [&](const DetailReq& d) { return d.peer == id; });
    }

    void lsUpdateSimFlags() {
        lsCkEnabled_ = ls_ && inGame();
        lsCheckpointSlices_ = cfg_.checkpointSlices;
    }

    // A new game timeline (save loaded: the slice went backwards, or the game left the scenario):
    // everything keyed by slice belongs to the old game. Stale pending reports would otherwise be
    // compared with the NEW game's checkpoint at that slice (false desync + needless repair), the
    // report/broadcast cursors would stay above every new slice (no more comparisons at all), and
    // repairedAtSlice_ would hide real mismatches of the new game.
    void lsCheckTimeline() {
        const uint32_t epoch = simEpoch_.load();
        const bool game = inGame();
        const bool left = lsWasInGame_ && !game;
        lsWasInGame_ = game;
        if (epoch == lsEpochSeen_ && !left) return;
        lsEpochSeen_ = epoch;
        lsReports_.clear();
        lsHostDigests_.clear();
        lsLastReported_ = lsLastBroadcast_ = -1;
        repairedAtSlice_.clear();
        repairPending_.clear();
        lsRepairSince_.clear();
        details_.clear();
        lsHostCompared_ = false;
        lsInSyncWithHost_ = true;
        for (auto& [id, p] : peers_) { p.checked = false; p.inSync = false; p.lsHasCompared = false; }
        if (left) {
            std::lock_guard<std::mutex> sl(simMu_);
            ring_.clear();
            snapReq_.clear();
            repairOut_.clear();
            repairDone_.clear();
            forceCk_ = false;
        }
        SC_INFO("sync", "Lockstep watchdog: new game timeline (%s)", left ? "left the scenario" : "slice went backwards");
    }

    // Reports of a slice far beyond our own simulation cannot belong to this timeline (lockstep peers
    // run at most the game's command delay apart): they are leftovers of a game that was replaced.
    bool lsPlausibleSlice(uint32_t slice) const {
        const int64_t sim = lastSimSlice_.load();
        return sim < 0 || (int64_t)slice <= sim + kMaxReportLead;
    }

    void lsPrefetchNames(double t) {
        std::set<uint64_t> wanted;
        {
            std::lock_guard<std::mutex> nl(nameMu_);
            wanted.swap(nameWanted_);
        }
        if (t - lsLastPrefetch_ >= kNamePrefetchSec) {
            lsLastPrefetch_ = t;
            localPersona();
            for (uint64_t id : gamePlayers()) wanted.insert(id);
            for (auto& [id, p] : peers_) wanted.insert(id);
        }
        for (uint64_t id : wanted)
            if (id) nameOf(id);
    }

    void lsQueueCommand(uint16_t type, const std::vector<uint8_t>& payload, bool repair = false,
                        std::string section = {}, std::vector<int> entries = {}) {
        Outgoing o;
        o.envelope = BuildEnvelope(type, self_, ++lsLocalSeq_, payload);
        o.repair = repair;
        o.section = std::move(section);
        o.entries = std::move(entries);
        lsOutgoing_.push_back(std::move(o));
    }

    // No engine lock held: the game may take its own locks while queueing.
    void injectOutgoing(std::vector<Outgoing>& out, const std::function<bool(const void*, uint32_t)>& inject) {
        for (auto& o : out) {
            bool ok = false;
            try {
                ok = inject && inject(o.envelope.data(), (uint32_t)o.envelope.size());
            } catch (...) {
                ok = false;
            }
            if (ok) continue;
            Lock lock(mu_);
            event(kEvError, "Paradox", "The game's command queue refused a Paradox %s command",
                  o.repair ? "repair" : "checkpoint");
            for (int e : o.entries) {
                repairPending_.erase({o.section, e});
                lsRepairSince_.erase({o.section, e});
            }
        }
    }

    // ------------------------------------------------------------ edit permission (main thread)
    static std::string JoinList(const std::vector<std::string>& v) {
        std::string s;
        for (auto& x : v) { if (!s.empty()) s += ", "; s += x; }
        return s;
    }

    bool lsAllows(std::string& why) {
        std::vector<std::string> missing, incompatible;
        if (role_ == Role::Host) {
            if (cfg_.requireAllPeers) {
                for (auto& [id, p] : peers_) {
                    if (id == self_) continue;
                    if (!p.connected) missing.push_back(nameOf(id));
                    else if (!p.compatible) incompatible.push_back(nameOf(id) + " (" + p.reason + ")");
                }
            }
        } else if (role_ == Role::Client) {
            if (excluded_) { why = "Your Paradox is incompatible with the host's: " + excludedReason_; return false; }
            if (joined_ && !cfg_.allowClientEdits) { why = "The host has disabled edits from other players"; return false; }
            // Without a handshake the host's rules are unknown (or stale: lsLoseHost keeps the last
            // adopted settings) and the host itself may not run Paradox - an edit it ignores
            // desyncs the reference copy. Always required, whatever requireAllPeers says.
            if (!joined_) missing.push_back(nameOf(hostId_) + " (the host)");
            if (cfg_.requireAllPeers) {
                for (auto& e : roster_) {
                    if (e.id == self_) continue;
                    if (!e.connected) missing.push_back(nameOf(e.id));
                    else if (!e.compatible) incompatible.push_back(nameOf(e.id) + " (incompatible with the host)");
                }
                if (joined_) {
                    for (uint64_t id : gamePlayers()) {
                        if (!id || id == self_ || id == hostId_) continue;
                        bool known = false;
                        for (auto& e : roster_) known |= e.id == id;
                        if (!known) missing.push_back(nameOf(id));
                    }
                }
            }
        } else {
            why = "Not in a lockstep session";
            return false;
        }
        if (missing.empty() && incompatible.empty()) return true;
        why = "Edits are blocked until every player runs a compatible Paradox.";
        if (!missing.empty()) why += " Not running Paradox: " + JoinList(missing) + ".";
        if (!incompatible.empty()) why += " Incompatible: " + JoinList(incompatible) + ".";
        return false;
    }

    // ------------------------------------------------------------ host / client pumps (main thread)
    void lsHostUpdate(double t) {
        pollAccept(t);
        lsPrefetchNames(t);
        lsUpdateSimFlags();
        // The game's players are the session's peers; Paradox on each of them says Hello.
        const std::vector<uint64_t> players = gamePlayers();
        const std::set<uint64_t> inGameSet(players.begin(), players.end());
        for (uint64_t id : players) {
            if (!id || id == self_ || peers_.count(id)) continue;
            PeerState& p = peers_[id];
            p.id = id;
            p.invitedAt = p.lastSeen = t;
            p.reason = "No answer yet (Paradox must be loaded on every PC, in Lockstep mode)";
            accept(id);
        }
        std::vector<uint64_t> gone;
        for (auto& [id, p] : peers_) {
            if (id == self_) continue;
            if (hooks_.gamePlayers && !inGameSet.count(id)) {
                // The game's peer table can blink while it reconnects someone: drop after a grace period.
                if (p.absentSince < 0) p.absentSince = t;
                if (t - p.absentSince >= kAbsentGraceSec) gone.push_back(id);
                continue;
            }
            p.absentSince = -1;
            if (p.connected && t - p.lastSeen > kPeerTimeoutSec) {
                event(kEvWarn, nameOf(id), "%s's Paradox stopped answering", nameOf(id).c_str());
                broadcastNotice(kEvWarn, id, nameOf(id) + "'s Paradox stopped answering", id);
                lsMarkMissing(id, "Paradox stopped answering");
            }
        }
        for (uint64_t id : gone) {
            event(kEvInfo, nameOf(id), "%s left the game", nameOf(id).c_str());
            dropPeer(id);
        }
        if (t - lastHeartbeat_ >= kHeartbeatSec) {
            lastHeartbeat_ = t;
            sendHostHeartbeats(t);
        }
        for (auto it = details_.begin(); it != details_.end();) {
            if (t - it->sent > kDetailTimeoutSec) {
                event(kEvWarn, nameOf(it->peer), "No hash details from %s", nameOf(it->peer).c_str());
                it = details_.erase(it);
            } else {
                ++it;
            }
        }
        lsProcessRepairDone();
        lsExpireRepairs(t);
        lsBroadcastDigests();
        lsCompareReports();
        lsWrapRepairs();
        if (checkRequested_) {
            if (activeRemotes().empty() || !inGame()) {
                checkRequested_ = false;
            } else if (t - lsLastCkInject_ >= kCheckRequestGap) {
                checkRequested_ = false;
                lsLastCkInject_ = t;
                lsQueueCommand(kCheckpointType, {});
            }
        }
    }

    void lsClientUpdate(double t) {
        pollAccept(t);
        lsPrefetchNames(t);
        lsUpdateSimFlags();
        lsProcessRepairDone();
        if (!joined_) {
            if (t - lastHello_ >= kHelloRetrySec) {
                lastHello_ = t;
                accept(hostId_);
                sendHello(hostId_, kHelloLockstep);
            }
        } else {
            auto it = peers_.find(hostId_);
            if (it == peers_.end() || t - it->second.lastSeen > kPeerTimeoutSec) {
                event(kEvWarn, nameOf(hostId_), "Lost contact with the host's Paradox; reconnecting");
                lsLoseHost("The host's Paradox stopped answering");
                return;
            }
            if (t - lastHeartbeat_ >= kHeartbeatSec) {
                lastHeartbeat_ = t;
                wire::Writer w(wire::Type::Heartbeat, session_);
                writeHeartbeat(w);
                sendTo(hostId_, w);
            }
        }
        lsSendReports();
        lsCompareHostDigests();
    }

    // ------------------------------------------------------------ checkpoints (main thread side)
    std::shared_ptr<const Checkpoint> lsFindCheckpoint(uint32_t slice) {
        std::lock_guard<std::mutex> sl(simMu_);
        for (auto& ck : ring_)
            if (ck->slice == slice) return ck;
        return nullptr;
    }

    std::vector<std::shared_ptr<const Checkpoint>> lsCheckpoints() {
        std::lock_guard<std::mutex> sl(simMu_);
        return std::vector<std::shared_ptr<const Checkpoint>>(ring_.begin(), ring_.end());
    }

    void writeDigests(wire::Writer& w, const Checkpoint& ck) {
        const size_t n = std::min(ck.sections.size(), kMaxSections);
        w.u32(ck.slice).u64(ck.slice).u16((uint16_t)n);
        for (size_t i = 0; i < n; ++i)
            w.str(ck.sections[i].name).u32((uint32_t)ck.sections[i].hashes.size()).u64(ck.sections[i].digest);
    }

    bool readDigests(wire::Reader& r, uint32_t& slice, HashRep& rep) {
        const uint32_t round = r.u32();
        rep.tick = r.u64();
        const uint16_t n = r.u16();
        if (!r.ok() || n > kMaxSections || rep.tick != round) return false;
        for (uint16_t i = 0; i < n; ++i) {
            SectionDigest d;
            d.name = Clip(r.str(128), 128);
            d.count = r.u32();
            d.digest = r.u64();
            if (!r.ok()) return false;
            rep.sections.push_back(std::move(d));
        }
        slice = round;
        return r.done();
    }

    // Client: report every new checkpoint's digests to the host.
    void lsSendReports() {
        for (auto& ck : lsCheckpoints()) {
            if ((int64_t)ck->slice <= lsLastReported_) continue;
            lsLastReported_ = ck->slice;
            if (!joined_ || excluded_) continue;
            wire::Writer w(wire::Type::HashReport, session_);
            writeDigests(w, *ck);
            sendTo(hostId_, w);
        }
    }

    // Host: broadcast our own digests so every client can verify itself against the host (the game's
    // own checker never compares against the host).
    void lsBroadcastDigests() {
        for (auto& ck : lsCheckpoints()) {
            if ((int64_t)ck->slice <= lsLastBroadcast_) continue;
            lsLastBroadcast_ = ck->slice;
            wire::Writer w(wire::Type::HashReport, session_);
            writeDigests(w, *ck);
            auto& buf = w.finish();
            for (auto& [id, p] : peers_)
                if (id != self_ && p.connected && p.compatible) sendBuf(id, buf);
        }
    }

    void lsOnReport(uint64_t from, wire::Reader& r) {
        uint32_t slice = 0;
        HashRep rep;
        if (!readDigests(r, slice, rep)) return;
        if (!inGame() || !lsPlausibleSlice(slice)) return;
        auto it = peers_.find(from);
        if (it == peers_.end() || !it->second.compatible) return;
        auto& pending = lsReports_[from];
        pending[slice] = std::move(rep);
        while (pending.size() > kMaxPendingReports) pending.erase(pending.begin());
    }

    void lsCompareReports() {
        const int64_t simSlice = lastSimSlice_.load();
        for (auto& [peer, pending] : lsReports_) {
            auto pit = peers_.find(peer);
            if (pit == peers_.end() || !pit->second.connected || !pit->second.compatible) { pending.clear(); continue; }
            for (auto it = pending.begin(); it != pending.end();) {
                if (auto ck = lsFindCheckpoint(it->first)) {
                    lsCompare(peer, it->second, *ck);
                    it = pending.erase(it);
                } else if (simSlice >= (int64_t)it->first) {
                    SC_DEBUG("sync", "No host checkpoint for slice %u; %s's report is skipped", it->first,
                             nameOf(peer).c_str());
                    it = pending.erase(it);
                } else {
                    ++it;   // the host has not simulated that slice yet
                }
            }
        }
    }

    void lsCompare(uint64_t peer, const HashRep& rep, const Checkpoint& ck) {
        stats_.hashChecks++;
        stats_.lastHashCheck = now();
        bool match = true;
        for (size_t hs = 0; hs < ck.sections.size(); ++hs) {
            const CkSection& cs = ck.sections[hs];
            int peerIdx = -1;
            for (size_t i = 0; i < rep.sections.size(); ++i)
                if (rep.sections[i].name == cs.name) peerIdx = (int)i;
            if (peerIdx < 0) {
                match = false;
                event(kEvWarn, nameOf(peer), "%s did not report section %s", nameOf(peer).c_str(), cs.name.c_str());
                continue;
            }
            const SectionDigest& pd = rep.sections[(size_t)peerIdx];
            if (pd.digest == cs.digest && pd.count == cs.hashes.size()) continue;
            match = false;
            stats_.mismatches++;
            event(kEvWarn, nameOf(peer), "Desync at slice %u: %s's %s differ from the host", ck.slice,
                  nameOf(peer).c_str(), cs.name.c_str());
            // One drill-down per peer and section at a time: a persistent difference (repair failed or
            // gave up) at a short checkpoint interval would otherwise send a full hash dump per checkpoint.
            const bool drilling = std::any_of(details_.begin(), details_.end(), [&](const DetailReq& d) {
                return d.peer == peer && d.hostSection == (int)hs;
            });
            if (!drilling)
                requestDetail(peer, ck.slice, (uint16_t)peerIdx, (int)hs,
                              std::max<uint32_t>(pd.count, (uint32_t)cs.hashes.size()));
        }
        PeerState& p = peers_[peer];
        p.inSync = match;
        p.checked = true;
        p.lsCompared = ck.slice;
        p.lsHasCompared = true;
        if (!match) {
            if (cfg_.pauseOnDesync && !cfg_.autoRepair) pauseForDesync();
            return;
        }
        bool anyOpen = false;
        for (auto& d : divergences_) anyOpen |= !d.repaired;
        if (!anyOpen) repairAttempts_.clear();
    }

    // Client: the host's broadcast digests.
    void lsOnHostDigests(wire::Reader& r) {
        uint32_t slice = 0;
        HashRep rep;
        if (!readDigests(r, slice, rep)) return;
        if (!inGame() || !lsPlausibleSlice(slice)) return;
        lsHostDigests_[slice] = std::move(rep);
        while (lsHostDigests_.size() > kMaxPendingReports) lsHostDigests_.erase(lsHostDigests_.begin());
    }

    void lsCompareHostDigests() {
        const int64_t simSlice = lastSimSlice_.load();
        for (auto it = lsHostDigests_.begin(); it != lsHostDigests_.end();) {
            auto ck = lsFindCheckpoint(it->first);
            if (!ck) {
                if (simSlice >= (int64_t)it->first) it = lsHostDigests_.erase(it);
                else ++it;
                continue;
            }
            std::string differs;
            for (auto& hd : it->second.sections) {
                bool same = false;
                for (auto& cs : ck->sections)
                    if (cs.name == hd.name) same = cs.digest == hd.digest && cs.hashes.size() == hd.count;
                if (!same) differs += (differs.empty() ? "" : ", ") + hd.name;
            }
            const bool match = differs.empty();
            stats_.hashChecks++;
            stats_.lastHashCheck = now();
            if (!match) {
                stats_.mismatches++;
                if (lsInSyncWithHost_ || !lsHostCompared_)
                    event(kEvWarn, nameOf(hostId_), "Your game differs from the host's at slice %u (%s); the host repairs it",
                          ck->slice, differs.c_str());
            } else if (lsHostCompared_ && !lsInSyncWithHost_) {
                event(kEvInfo, nameOf(hostId_), "In sync with the host again at slice %u", ck->slice);
            }
            lsHostCompared_ = true;
            lsHostCmpSlice_ = ck->slice;
            lsInSyncWithHost_ = match;
            auto pit = peers_.find(hostId_);
            if (pit != peers_.end()) {
                pit->second.inSync = match;
                pit->second.checked = true;
                pit->second.lsCompared = ck->slice;
                pit->second.lsHasCompared = true;
            }
            it = lsHostDigests_.erase(it);
        }
    }

    // ------------------------------------------------------------ repairs (host, main thread side)
    void lsRequestRepair(const std::string& section, std::vector<int> entries, bool manual) {
        std::vector<int> fresh;
        for (int e : entries)
            if (e >= 0 && (manual || !repairPending_.count({section, e}))) fresh.push_back(e);
        if (fresh.empty()) return;
        const double t = now();
        for (int e : fresh) {
            repairPending_.insert({section, e});
            lsRepairSince_[{section, e}] = t;
            repairAttempts_[{section, e}]++;
        }
        // The snapshot is taken by OnSimSlice on the sim thread: a consistent state between slices.
        std::lock_guard<std::mutex> sl(simMu_);
        snapReq_[section].insert(fresh.begin(), fresh.end());
    }

    void lsWrapRepairs() {
        std::vector<RepairChunk> chunks;
        {
            std::lock_guard<std::mutex> sl(simMu_);
            chunks.swap(repairOut_);
        }
        for (auto& c : chunks) lsQueueCommand(kRepairType, c.payload, true, c.section, c.entries);
    }

    void lsProcessRepairDone() {
        std::vector<RepairDone> done;
        {
            std::lock_guard<std::mutex> sl(simMu_);
            done.swap(repairDone_);
        }
        for (auto& d : done) {
            uint32_t n = 0;
            for (int e : d.entries) {
                repairPending_.erase({d.section, e});
                lsRepairSince_.erase({d.section, e});
                repairedAtSlice_[{d.section, e}] = d.slice;
            }
            for (auto& dv : divergences_) {
                if (dv.repaired || dv.section != d.section) continue;
                if (std::find(d.entries.begin(), d.entries.end(), dv.entry) == d.entries.end()) continue;
                dv.repaired = true;
                ++n;
            }
            stats_.repairs += n;
        }
        while (repairedAtSlice_.size() > 4096) repairedAtSlice_.erase(repairedAtSlice_.begin());
    }

    void lsExpireRepairs(double t) {
        for (auto it = lsRepairSince_.begin(); it != lsRepairSince_.end();) {
            if (t - it->second > kLsRepairTimeoutSec) {
                repairPending_.erase(it->first);
                it = lsRepairSince_.erase(it);
            } else {
                ++it;
            }
        }
    }

    // A mismatch seen in a checkpoint taken before the entry's repair executed is already handled.
    bool lsRepairedSince(const std::string& section, int entry, uint32_t slice) const {
        auto it = repairedAtSlice_.find({section, entry});
        return it != repairedAtSlice_.end() && it->second > slice;
    }

    void computeCheckpoint(Checkpoint& ck, uint32_t slice) {
        ck.slice = slice;
        std::lock_guard<std::mutex> reg(regMu_);
        ck.sections.resize(sections_.size());
        for (size_t i = 0; i < sections_.size(); ++i) {
            CkSection& cs = ck.sections[i];
            cs.name = sections_[i].name;
            const int n = std::clamp(sections_[i].entryCount(), 0, kMaxSectionEntries);
            cs.hashes.resize((size_t)n);
            for (int e = 0; e < n; ++e) cs.hashes[(size_t)e] = sections_[i].hashEntry(e);
            cs.digest = DigestOf(cs.hashes.data(), cs.hashes.size());
        }
    }

    // Sim thread: serialise the host's authoritative entries, split into commands of <= kRepairChunk.
    std::vector<RepairChunk> buildRepairChunks(const std::map<std::string, std::set<int>>& req) {
        std::vector<RepairChunk> out;
        std::lock_guard<std::mutex> reg(regMu_);
        for (auto& [name, entries] : req) {
            const HashSection* sec = nullptr;
            for (auto& s : sections_)
                if (s.name == name) sec = &s;
            if (!sec || !sec->snapshot) {
                event(kEvError, "Paradox", "Section '%s' has no repair support; a host save + reload is needed",
                      name.c_str());
                continue;
            }
            const size_t header = 4 + std::min<size_t>(name.size(), 128) + 4;
            std::vector<std::pair<int, std::vector<uint8_t>>> items;
            size_t bytes = header;
            auto flush = [&] {
                if (items.empty()) return;
                RepairChunk c;
                c.section = name;
                wire::Writer w;
                w.str(name).u32((uint32_t)items.size());
                for (auto& [e, data] : items) {
                    w.i32(e).blob(data);
                    c.entries.push_back(e);
                }
                c.payload = std::move(w.raw());
                out.push_back(std::move(c));
                items.clear();
                bytes = header;
            };
            for (int e : entries) {
                wire::Writer w;
                bool ok = false;
                try {
                    ok = sec->snapshot(e, w);
                } catch (...) {
                    ok = false;
                }
                if (!ok) continue;
                const size_t sz = w.raw().size() + 8;
                if (header + sz > kRepairChunk) {
                    event(kEvError, "Paradox", "%s entry %d is too large to repair (%zu bytes)", name.c_str(), e, sz);
                    continue;
                }
                if (bytes + sz > kRepairChunk) flush();
                bytes += sz;
                items.emplace_back(e, std::move(w.raw()));
            }
            flush();
        }
        return out;
    }

    // Sim thread: every PC (host included) restores the host's bytes for the listed entries.
    void lsApplyRepair(const Command& c, const std::string& who, uint32_t slice) {
        wire::Reader r(c.payload);
        const std::string section = r.str(128);
        const uint32_t n = r.u32();
        std::vector<std::pair<int, std::vector<uint8_t>>> items;
        bool ok = r.ok() && n <= (uint32_t)kMaxSectionEntries;
        for (uint32_t i = 0; ok && i < n; ++i) {
            const int e = r.i32();
            std::vector<uint8_t> blob = r.blob(kMaxLockstepPayload);
            if (!r.ok() || e < 0) { ok = false; break; }   // never hand a negative index to restore()
            items.emplace_back(e, std::move(blob));
        }
        if (!ok || !r.done()) {
            lsIgnored_++;
            event(kEvWarn, who, "Ignored a malformed repair at slice %u", slice);
            return;
        }
        uint32_t failed = 0;
        bool found = false;
        {
            std::lock_guard<std::mutex> reg(regMu_);
            for (auto& sec : sections_) {
                if (sec.name != section || !sec.restore) continue;
                found = true;
                for (auto& [e, blob] : items) {
                    wire::Reader er(blob);
                    try {
                        if (!sec.restore(e, er)) ++failed;
                    } catch (...) {
                        ++failed;
                    }
                }
                break;
            }
        }
        const std::string clipped = Clip(section, 128);
        if (!found) {
            lsFailed_++;
            event(kEvError, who, "Repair of %s failed: that section cannot be restored here", clipped.c_str());
        } else if (failed) {
            lsFailed_++;
            event(kEvError, who, "Repair of %s at slice %u: %u of %u entries could not be restored", clipped.c_str(), slice,
                  failed, n);
        } else {
            event(kEvEdit, who, "Repaired %u %s entr%s from the host's game at slice %u", n, clipped.c_str(),
                  n == 1 ? "y" : "ies", slice);
        }
        RepairDone d;
        d.section = section;
        d.slice = slice;
        for (auto& [e, blob] : items) d.entries.push_back(e);
        std::lock_guard<std::mutex> sl(simMu_);
        repairDone_.push_back(std::move(d));
        while (repairDone_.size() > 1024) repairDone_.erase(repairDone_.begin());
    }

public:
    // ------------------------------------------------------------ sim thread (sim lock held)
    // Never takes mu_. Applies unconditionally: the decision must be identical on every PC.
    void onLockstepCommand(const uint8_t* data, uint32_t len, uint32_t slice, uint32_t seq, uint16_t sourceRegion) {
        try {
            Envelope env;
            const char* why = "";
            if (!ParseEnvelope(data, len, env, why)) {
                lsIgnored_++;
                event(kEvWarn, "Paradox", "Ignored a malformed Paradox command at slice %u (%s, %u bytes)", slice,
                      why, len);
                return;
            }
            const std::string who = cachedName(env.origin);
            Command c;
            c.type = env.type;
            c.payload = std::move(env.payload);
            c.origin = env.origin;
            c.seq = seq;
            c.execTick = slice;
            c.sourceRegion = sourceRegion;
            if (c.type == kCheckpointType) {
                {
                    std::lock_guard<std::mutex> sl(simMu_);
                    forceCk_ = true;
                }
                event(kEvInfo, who, "Desync check requested at slice %u", slice);
                return;
            }
            if (c.type == kRepairType) {
                lsApplyRepair(c, who, slice);
                return;
            }
            CommandType t{};
            bool found = false;
            {
                std::lock_guard<std::mutex> reg(regMu_);
                auto it = types_.find(c.type);
                if (it != types_.end()) { t = it->second; found = true; }
            }
            if (!found || !t.apply) {
                lsIgnored_++;
                event(kEvWarn, who, "Ignored an unknown Paradox edit (type %u) at slice %u", (unsigned)c.type, slice);
                return;
            }
            std::string err;
            bool ok = false;
            try {
                ok = t.apply(c, err);
            } catch (...) {
                ok = false;
                err = "edit raised an exception";
            }
            std::string what;
            try {
                if (t.describe) what = t.describe(c);
            } catch (...) {
                what.clear();
            }
            if (what.empty()) what = t.name ? std::string(t.name) : "Edit #" + std::to_string(c.type);
            if (ok) {
                lsApplied_++;
                event(kEvEdit, who, "%s", what.c_str());
            } else {
                lsFailed_++;
                event(kEvError, who, "Failed: %s (%s)", what.c_str(), err.empty() ? "no details" : err.c_str());
            }
        } catch (...) {
            SC_ERROR("sync", "Lockstep command handling failed with an exception");
        }
    }

    void onSimSlice(uint32_t slice) {
        try {
            const int64_t prev = lastSimSlice_.load();
            if (prev >= 0 && (int64_t)slice + 1 < prev) {
                // A save was loaded: the old timeline's checkpoints, snapshot requests and repair chunks
                // are void (a repair built from the old game must never be injected into the new one).
                // Update() sees the new epoch and resets its side (pending reports, report cursors...).
                std::lock_guard<std::mutex> sl(simMu_);
                ring_.clear();
                snapReq_.clear();
                repairOut_.clear();
                repairDone_.clear();
                forceCk_ = false;
                simEpoch_++;
            }
            if (lsActive_.load()) {
                bool take = false;
                {
                    std::lock_guard<std::mutex> sl(simMu_);
                    take = forceCk_;
                    forceCk_ = false;
                }
                const uint32_t every = lsCheckpointSlices_.load();
                if (every && slice % every == 0) take = true;
                if (take && lsCkEnabled_.load()) {
                    auto ck = std::make_shared<Checkpoint>();
                    computeCheckpoint(*ck, slice);   // registry lock only; the ring lock is not held while hashing
                    std::lock_guard<std::mutex> sl(simMu_);
                    std::erase_if(ring_, [&](const std::shared_ptr<const Checkpoint>& c) { return c->slice == slice; });
                    ring_.push_back(std::move(ck));
                    while (ring_.size() > kCheckpointRing) ring_.pop_front();
                }
                std::map<std::string, std::set<int>> req;
                {
                    std::lock_guard<std::mutex> sl(simMu_);
                    req.swap(snapReq_);
                }
                if (!req.empty()) {
                    std::vector<RepairChunk> chunks = buildRepairChunks(req);
                    std::lock_guard<std::mutex> sl(simMu_);
                    for (auto& c : chunks) repairOut_.push_back(std::move(c));
                }
            }
        } catch (...) {
            SC_ERROR("sync", "Lockstep slice handling failed with an exception");
        }
        lastSimSlice_ = slice;
    }

    LockstepStatus lockstepStatus() {
        Lock lock(mu_);
        LockstepStatus s;
        s.available = (bool)hooks_.injectCommand;
        s.gameMultiplayer = gameIsMultiplayer();
        s.preferred = (haveLocalSaved_ ? localSaved_.mode : cfg_.mode) == ApplyMode::Lockstep;
        s.active = ls_;
        s.role = role_;
        s.checkpointSlices = cfg_.checkpointSlices;
        if (ls_) s.gameHost = hostId_;
        else if (s.gameMultiplayer && hooks_.gameIsHost && hooks_.gameIsHost()) s.gameHost = self_ ? self_ : localId();
        else if (s.gameMultiplayer && hooks_.gameHostSteamId) s.gameHost = hooks_.gameHostSteamId();
        const int64_t last = lastSimSlice_.load();
        s.haveSlice = last >= 0;
        s.lastSlice = s.haveSlice ? (uint32_t)last : 0;
        {
            std::lock_guard<std::mutex> sl(simMu_);
            s.checkpoints = (uint32_t)ring_.size();
            if (!ring_.empty()) { s.haveCheckpoint = true; s.lastCheckpointSlice = ring_.back()->slice; }
        }
        s.hostCompared = lsHostCompared_;
        s.hostComparedSlice = lsHostCmpSlice_;
        s.inSyncWithHost = lsInSyncWithHost_;
        s.commandsApplied = lsApplied_.load();
        s.commandsFailed = lsFailed_.load();
        s.commandsIgnored = lsIgnored_.load();
        s.pendingRepairs = (uint32_t)repairPending_.size();

        // Players: ourselves, the game's player list and (host) every known peer.
        std::vector<uint64_t> ids;
        auto add = [&](uint64_t id) {
            if (id && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
        };
        const uint64_t me = self_ ? self_ : localId();
        add(me);
        if (s.gameHost) add(s.gameHost);
        if (s.gameMultiplayer)
            for (uint64_t id : gamePlayers()) add(id);
        if (ls_) {
            for (auto& [id, p] : peers_) add(id);
            for (auto& e : roster_) add(e.id);   // client: the host's view of the other players
        }
        if (ids.size() <= 1 && !ls_) ids.clear();   // single player: nothing to list
        for (uint64_t id : ids) {
            LockstepPlayer lp;
            lp.id = id;
            lp.name = nameOf(id);
            lp.self = id == me;
            lp.gameHost = id == s.gameHost;
            if (lp.self) {
                lp.paradox = true;
                lp.compatible = !(ls_ && role_ == Role::Client && excluded_);
                if (!lp.compatible) lp.reason = excludedReason_;
            } else if (ls_ && (role_ == Role::Host || id == hostId_)) {
                auto it = peers_.find(id);
                if (it != peers_.end()) {
                    lp.paradox = it->second.connected;
                    lp.compatible = it->second.connected && it->second.compatible;
                    lp.reason = it->second.reason;
                    lp.compared = it->second.lsHasCompared;
                    lp.lastComparedSlice = it->second.lsCompared;
                    lp.inSync = !it->second.checked || it->second.inSync;
                }
            } else if (ls_) {
                lp.reason = joined_ ? "Not running Paradox (as seen by the host)" : "Unknown until the host's Paradox answers";
                for (auto& e : roster_) {
                    if (e.id != id) continue;
                    lp.paradox = e.connected;
                    lp.compatible = e.connected && e.compatible;
                    lp.reason = e.connected ? e.incompatibleReason : "Not running Paradox (as seen by the host)";
                    lp.inSync = e.inSync;
                }
            }
            s.players.push_back(std::move(lp));
        }
        if (ls_) {
            std::string why;
            if (!lsAllows(why)) s.blockReason = why;
        } else if (lsWant_) {
            s.blockReason = "Waiting for the game to report its multiplayer host";
        }
        return s;
    }

private:
    // ------------------------------------------------------------ state
    mutable std::recursive_mutex mu_;
    bool        busy_ = false;
    bool        initialised_ = false;
    bool        test_ = false;
    Transport   tr_;
    GameHooks   hooks_;
    Settings    cfg_;
    Settings    localSaved_;
    bool        haveLocalSaved_ = false;
    std::map<uint16_t, CommandType> types_;
    std::vector<HashSection>        sections_;

    Role        role_ = Role::Solo;
    uint64_t    self_ = 0;
    uint64_t    hostId_ = 0;
    uint32_t    session_ = 0;
    uint64_t    sessionCounter_ = 0;
    bool        joined_ = false;
    bool        excluded_ = false;
    std::string excludedReason_;
    double      joinStart_ = 0, lastHello_ = 0;
    uint64_t    declinedHost_ = 0;
    std::map<uint64_t, double> lastInviteEvent_;

    std::map<uint64_t, PeerState>   peers_;    // host: clients; client: the host
    std::vector<Peer>               roster_;   // client: other players, as reported by the host
    std::map<uint64_t, std::string> names_;

    double lastHeartbeat_ = 0, lastAcceptPoll_ = -1e9, lastAutoInvite_ = -1e9, lastCheckAsk_ = -1e9;
    double lastSteamTry_ = -1e9;

    uint32_t                  nextReqId_ = 1;
    std::deque<Queued>        queue_;          // host/solo: edits waiting to be committed
    uint32_t                  nextSeq_ = 1;    // host/solo: next sequence number
    std::map<uint32_t, Command> pending_;      // received commits waiting for their turn
    uint32_t                  nextApply_ = 1;
    double                    gapSince_ = -1;  // when the current seq gap was first seen (-1 = none)
    double                    backlogSince_ = -1; // host: own scheduled edits still pending since

    Coord                     co_;
    uint32_t                  barrierCounter_ = 0;
    LocalBarrier              lb_;
    std::set<uint64_t>        needsCheck_;
    bool                      checkRequested_ = false;
    double                    lastCheckAt_ = 0;

    std::map<uint64_t, HashRep>          reports_;
    uint32_t                             cacheRound_ = 0;
    uint64_t                             cacheTick_ = 0;
    std::vector<std::vector<uint64_t>>   cache_;
    std::vector<DetailReq>               details_;
    std::deque<Divergence>               divergences_;
    std::map<std::pair<std::string, int>, int> repairAttempts_;
    std::set<std::pair<std::string, int>>      repairPending_;
    std::map<uint32_t, RepairInFlight>         repairsInFlight_;

    std::deque<steam::Message> loop_;
    Stats                      stats_;
    std::deque<EventLine>      events_;   // evMu_

    // ---- lockstep (main thread, under mu_)
    bool     ls_ = false;                  // in a lockstep session (role follows the game)
    bool     lsWant_ = false;              // lockstep preferred and available right now
    uint32_t lsLocalSeq_ = 0;
    std::map<uint64_t, std::map<uint32_t, HashRep>> lsReports_;   // host: client reports waiting for our checkpoint
    std::map<uint32_t, HashRep> lsHostDigests_;                    // client: host digests waiting for ours
    int64_t  lsLastReported_ = -1, lsLastBroadcast_ = -1;
    bool     lsHostCompared_ = false, lsInSyncWithHost_ = true;
    uint32_t lsHostCmpSlice_ = 0;
    double   lsLastCkInject_ = -1e9, lsLastPrefetch_ = -1e9;
    uint32_t lsEpochSeen_ = 0;                                     // simEpoch_ handled by lsCheckTimeline
    bool     lsWasInGame_ = false;
    std::vector<Outgoing> lsOutgoing_;                             // injected after mu_ is released
    std::map<std::pair<std::string, int>, double>   lsRepairSince_;
    std::map<std::pair<std::string, int>, uint32_t> repairedAtSlice_;

    // ---- shared with the sim thread
    std::mutex regMu_;                     // types_, sections_ (sim-thread readers; writers also hold mu_)
    std::mutex evMu_;                      // events_
    std::mutex nameMu_;                    // names_, selfName_, nameWanted_
    std::string selfName_;
    uint64_t    selfIdCache_ = 0;
    std::set<uint64_t> nameWanted_;
    std::mutex simMu_;                     // ring_, forceCk_, snapReq_, repairOut_, repairDone_
    std::deque<std::shared_ptr<const Checkpoint>> ring_;
    bool forceCk_ = false;
    std::map<std::string, std::set<int>> snapReq_;
    std::vector<RepairChunk> repairOut_;
    std::vector<RepairDone>  repairDone_;
    std::atomic<bool>     lsActive_{false}, lsCkEnabled_{false}, gameSyncErrorPending_{false};
    std::atomic<bool>     fallbackSession_{false};   // Host/Client over the barrier protocol (PreTick has work)
    std::atomic<uint32_t> lsCheckpointSlices_{60};
    std::atomic<int64_t>  lastSimSlice_{-1};
    std::atomic<uint32_t> simEpoch_{0};          // bumped by OnSimSlice when the slice goes backwards
    std::atomic<uint32_t> lsApplied_{0}, lsFailed_{0}, lsIgnored_{0}, gameSyncErrors_{0};
};

namespace {
std::atomic<Engine*> g_current{nullptr};

Engine& DefaultEngine() {
    static Engine* e = new Engine();   // intentionally leaked: safe during DLL unload
    return *e;
}
} // namespace

Engine& Cur() {
    Engine* e = g_current.load(std::memory_order_acquire);
    return e ? *e : DefaultEngine();
}

void SetTransportForTests(const Transport* t) { DefaultEngine().setTransport(t); }

Engine* CreateEngineForTests(const Transport& t) {
    auto* e = new Engine();
    e->setTransport(&t);
    return e;
}

void DestroyEngineForTests(Engine* e) {
    Engine* expected = e;
    g_current.compare_exchange_strong(expected, nullptr);
    delete e;
}

Engine* SetCurrentEngineForTests(Engine* e) { return g_current.exchange(e); }

LockstepStatus GetLockstepStatus() { return Cur().lockstepStatus(); }
} // namespace detail

// ---------------------------------------------------------------- public API
using detail::Cur;

void RegisterCommand(const CommandType& t) { Cur().registerCommand(t); }
bool Submit(uint16_t type, std::vector<uint8_t> payload, std::string* reason) {
    return Cur().submit(type, std::move(payload), reason);
}
void RegisterHashSection(HashSection s) { Cur().registerSection(std::move(s)); }
void SetGameHooks(GameHooks h) { Cur().setHooks(std::move(h)); }
void Init() { Cur().init(); }
void Shutdown() { Cur().shutdown(); }
void Update() { Cur().update(); }
void PreTick() { Cur().preTick(); }
void ReportGameSyncError(int fromPlayer, int type, int entry, int ours, int theirs) {
    Cur().reportGameSyncError(fromPlayer, type, entry, ours, theirs);
}
Settings& Config() { return Cur().config(); }
void LoadSettings() { Cur().loadSettings(); }
void SaveSettings() { Cur().saveSettings(); }
bool Host() { return Cur().host(); }
bool Join(uint64_t hostSteamId) { return Cur().join(hostSteamId); }
void Leave() { Cur().leave(); }
void InvitePeer(uint64_t steamId) { Cur().invite(steamId); }
Role CurrentRole() { return Cur().role(); }
uint64_t HostId() { return Cur().hostIdPublic(); }
uint32_t SessionId() { return Cur().sessionId(); }
std::vector<Peer> Peers() { return Cur().peers(); }
Stats GetStats() { return Cur().stats(); }
std::vector<Divergence> Divergences() { return Cur().divergences(); }
void RepairNow() { Cur().repairNow(); }
void CheckNow() { Cur().checkNow(); }
std::vector<EventLine> Events(size_t max) { return Cur().events(max); }
void OnLockstepCommand(const uint8_t* data, uint32_t len, uint32_t slice, uint32_t seq, uint16_t sourceRegion) {
    Cur().onLockstepCommand(data, len, slice, seq, sourceRegion);
}
void OnSimSlice(uint32_t slice) { Cur().onSimSlice(slice); }
} // namespace sc::sync
