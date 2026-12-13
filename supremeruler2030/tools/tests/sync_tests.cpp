// Simulated multi-peer tests for the sync engine (src/net/sync.cpp) - no Steam, no game.
// Several engines run in one process, wired through an in-memory message bus, each driving a fake
// lockstep game (treasuries + a large "map" section, a tick counter and a pause flag).
// Tests [1]-[10] exercise the Paradox barrier protocol (fallback: no injectCommand hook); tests
// [L1]-[L17] exercise the Lockstep transport over a FakeLockstepQueue that plays the game's command
// queue (commands execute on every PC at currentSlice + delay, in (slice, seq) order).
// [P1]-[P4] check the edit permission model (game/permission.h, FEATURES_SPEC 1.3) and [M1]-[M6] the
// replicated Paradox modifier state (game/mods_state.cpp: list helpers, defaults, version 1 snapshot);
// [L18]-[L19] carry both through the lockstep transport (snapshot replication, apply-side permission
// with the command's source region).
//
// Build + run (x64 Native Tools prompt, from the project root):
//   cl /nologo /std:c++20 /EHsc /W4 /permissive- /utf-8 /DWIN32_LEAN_AND_MEAN /DNOMINMAX
//      /DSC_TEST_STANDALONE_CORE /Isrc tools\tests\sync_tests.cpp src\net\sync.cpp src\net\steam.cpp
//      src\game\mods_state.cpp
//      /Fe:build_tests\sync_tests.exe /Fo:build_tests\ && build_tests\sync_tests.exe
// Without SC_TEST_STANDALONE_CORE, link the real core .cpp files instead (log, util, config, sigs, memory).
#include "net/sync.h"
#include "net/sync_detail.h"
#include "net/wire.h"
#include "core/core.h"
#include "game/edits.h"
#include "game/mods.h"
#include "game/permission.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// ---------------------------------------------------------------- minimal core stand-ins
#ifdef SC_TEST_STANDALONE_CORE
static bool g_verbose = false;
namespace sc {
namespace log {
void Write(Level lvl, const char* channel, const char* fmt, ...) {
    if (!g_verbose && lvl < Level::Error) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::printf("    [%s] %s\n", channel, buf);
}
} // namespace log
uint64_t Fnv1a(const void* data, size_t n, uint64_t seed) {
    uint64_t h = seed;
    auto p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
double NowSeconds() {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
namespace cfg {
static std::map<std::string, std::string>& Store() { static std::map<std::string, std::string> s; return s; }
void Load(const std::wstring&) {}
void Save() {}
int GetInt(const char* k, int d) { auto it = Store().find(k); return it == Store().end() ? d : std::atoi(it->second.c_str()); }
float GetFloat(const char* k, float d) { auto it = Store().find(k); return it == Store().end() ? d : (float)std::atof(it->second.c_str()); }
bool GetBool(const char* k, bool d) { return GetInt(k, d ? 1 : 0) != 0; }
std::string GetStr(const char* k, const char* d) { auto it = Store().find(k); return it == Store().end() ? d : it->second; }
void SetInt(const char* k, int v) { Store()[k] = std::to_string(v); }
void SetFloat(const char* k, float v) { Store()[k] = std::to_string(v); }
void SetBool(const char* k, bool v) { Store()[k] = v ? "1" : "0"; }
void SetStr(const char* k, const std::string& v) { Store()[k] = v; }
} // namespace cfg
namespace sigs { uint64_t Fingerprint() { return 0x5151; } }
namespace mem {
const Module& Game() { static Module m{}; return m; }
} // namespace mem
} // namespace sc
#endif

using namespace sc;
namespace det = sc::sync::detail;

// ---------------------------------------------------------------- tiny test framework
static int g_failures = 0, g_checks = 0;
#define CHECK(cond, ...) do { ++g_checks; if (!(cond)) { ++g_failures; std::printf("  FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// ---------------------------------------------------------------- fake world
static double g_now = 1000.0;

struct Bus {
    std::map<uint64_t, std::deque<steam::Message>> inbox;
    std::set<uint64_t> cut;   // nodes whose traffic is lost in both directions
    // Optional per-message filter (sees every packet; return true to drop it).
    std::function<bool(uint64_t from, uint64_t to, const uint8_t* p, size_t n)> drop;
    bool send(uint64_t from, uint64_t to, const void* d, size_t n) {
        if (cut.count(from) || cut.count(to)) return true;
        auto p = static_cast<const uint8_t*>(d);
        if (drop && drop(from, to, p, n)) return true;
        inbox[to].push_back(steam::Message{from, std::vector<uint8_t>(p, p + n)});
        return true;
    }
    int receive(uint64_t me, std::vector<steam::Message>& out) {
        auto& q = inbox[me];
        int n = 0;
        while (!q.empty()) { out.push_back(std::move(q.front())); q.pop_front(); ++n; }
        return n;
    }
    void inject(uint64_t from, uint64_t to, std::vector<uint8_t> data) { inbox[to].push_back(steam::Message{from, std::move(data)}); }
};
static Bus g_bus;

struct FakeGame {
    std::vector<double>   treasury;
    std::vector<double>   income;
    std::vector<uint32_t> hexOwner;
    std::vector<std::vector<uint8_t>> rows;   // lockstep tests: 2 KB "terrain rows" (large repair entries)
    uint64_t blobBytes = 0;                   // kBlob command
    uint64_t tick = 100;
    bool     paused = false;
    bool     inGame = true;
    int      pauseCalls = 0;
    std::vector<uint64_t> applyTicks;
};

struct LsWorld;
struct Node {
    LsWorld*     world = nullptr;  // lockstep tests: the fake game session this node plays in
    bool         mp = true;        // lockstep tests: the game is in a multiplayer session
    uint64_t     id = 0;
    std::string  name;
    uint64_t     fingerprint = 0xABCDEF;
    bool         inWorld = true;   // takes part in the lockstep game
    uint16_t     region = 0;       // lockstep tests: the country this PC plays (CCommand+0x10 of its commands)
    FakeGame     game;
    mods::ModState mods;           // replicated Paradox state of this PC (kModSnapshot / kGuarded tests)
    std::vector<std::string> guarded;   // results of kGuarded applies on this PC, in order
    det::Engine* engine = nullptr;
};

static std::vector<std::unique_ptr<Node>> g_nodes;
static std::vector<uint64_t> g_players;     // the game's MP player list (gamePlayers hook)
static FakeGame* g_game = nullptr;           // game of the active engine (for command apply)
static Node* g_node = nullptr;               // the active node (for command apply)
static uint64_t g_frame = 0;

static void Activate(Node& n) {
    det::SetCurrentEngineForTests(n.engine);
    g_game = &n.game;
    g_node = &n;
}

static std::string NameOf(uint64_t id) {
    for (auto& n : g_nodes)
        if (n->id == id) return n->name;
    return {};
}

// Command 1: set a country's treasury.
constexpr uint16_t kSetTreasury = 1;
constexpr uint16_t kSetHex = 2;
constexpr uint16_t kBlob = 3;      // any payload; counts its bytes (oversize tests)
constexpr uint16_t kModSnapshot = 4;   // u32 version, blob mods::Serialize: replaces the PC's ModState
constexpr uint16_t kGuarded = 5;       // u8 rule, u32 category, u16 target: apply-side permission check

static bool ApplySetTreasury(const sync::Command& c, std::string& err) {
    wire::Reader r(c.payload);
    const int32_t country = r.i32();
    const double v = r.f64();
    if (!r.done() || country < 0 || (size_t)country >= g_game->treasury.size()) { err = "bad payload"; return false; }
    g_game->treasury[(size_t)country] = v;
    g_game->applyTicks.push_back(g_game->tick);
    return true;
}
static std::string DescribeSetTreasury(const sync::Command& c) {
    wire::Reader r(c.payload);
    const int32_t country = r.i32();
    const double v = r.f64();
    char buf[128];
    std::snprintf(buf, sizeof buf, "Set country %d treasury to %.2f", country, v);
    return buf;
}
static bool ApplySetHex(const sync::Command& c, std::string& err) {
    wire::Reader r(c.payload);
    const uint32_t hex = r.u32();
    const uint32_t owner = r.u32();
    if (!r.done() || hex >= g_game->hexOwner.size()) { err = "bad payload"; return false; }
    g_game->hexOwner[hex] = owner;
    g_game->applyTicks.push_back(g_game->tick);
    return true;
}

static bool ApplyBlob(const sync::Command& c, std::string&) {
    g_game->blobBytes += c.payload.size();
    g_game->applyTicks.push_back(g_game->tick);
    return true;
}

static uint64_t WorldHost(const Node& n);   // the game's host of the node's lockstep match (0 if none)

// Mirrors mods.cpp ApplySnapshot: host only (Permit with rule Host), then a validated version 1 blob
// replaces this PC's state.
static bool ApplyModSnapshot(const sync::Command& c, std::string& err) {
    wire::Reader r(c.payload);
    const uint32_t version = r.u32();
    const std::vector<uint8_t> blob = r.blob(60 * 1024);
    if (!r.done() || version != 1) { err = "malformed snapshot"; return false; }
    edits::perm::Actor who;
    who.multiplayer = g_node->mp;
    const uint64_t host = WorldHost(*g_node);
    who.privileged = c.origin != 0 && host != 0 && c.origin == host;
    who.region = c.sourceRegion;
    if (edits::perm::Decide(edits::Rule::Host, edits::kCatModifiers, 0, who, g_node->mods.global.policy) != edits::perm::Verdict::Allow) {
        err = "host only";
        return false;
    }
    mods::ModState s;
    if (!mods::Deserialize(blob, s, err)) return false;
    g_node->mods = std::move(s);
    return true;
}

// Mirrors edits::detail::Permit: privileged = the command comes from the game's host, actor = the
// command's source region, policy = this PC's replicated copy.
static bool ApplyGuarded(const sync::Command& c, std::string& err) {
    wire::Reader r(c.payload);
    const uint8_t rule = r.u8();
    const uint32_t category = r.u32();
    const uint16_t target = r.u16();
    if (!r.done() || rule > 2) { err = "bad payload"; return false; }
    edits::perm::Actor who;
    who.multiplayer = g_node->mp;
    const uint64_t host = WorldHost(*g_node);
    who.privileged = c.origin != 0 && host != 0 && c.origin == host;
    who.region = c.sourceRegion;
    const auto v = edits::perm::Decide(static_cast<edits::Rule>(rule), category, target, who, g_node->mods.global.policy);
    const char* names[] = {"allow", "host only", "category off", "not your country"};
    g_node->guarded.push_back(std::string(names[static_cast<int>(v)]) + " src " + std::to_string(c.sourceRegion));
    if (v != edits::perm::Verdict::Allow) { err = names[static_cast<int>(v)]; return false; }
    return true;
}

static std::vector<uint8_t> SnapshotPayload(const mods::ModState& s) {
    wire::Writer w;
    w.u32(1).blob(mods::Serialize(s));
    return w.raw();
}

static std::vector<uint8_t> GuardedPayload(edits::Rule rule, uint32_t category, uint16_t target) {
    wire::Writer w;
    w.u8(static_cast<uint8_t>(rule)).u32(category).u16(target);
    return w.raw();
}

static std::vector<uint8_t> TreasuryPayload(int32_t country, double v) {
    wire::Writer w;
    w.i32(country).f64(v);
    return w.raw();
}

// Creates a node + engine with the fake game's commands and hash sections registered (no hooks yet).
static Node& NewNode(uint64_t id, const char* name, uint64_t fingerprint, bool inWorld, bool rows) {
    auto node = std::make_unique<Node>();
    Node& n = *node;
    n.id = id;
    n.name = name;
    n.fingerprint = fingerprint;
    n.inWorld = inWorld;
    for (int i = 0; i < 40; ++i) { n.game.treasury.push_back(1000.0 * i); n.game.income.push_back(1.5 * i); }
    n.game.hexOwner.assign(50000, 0);
    for (size_t i = 0; i < n.game.hexOwner.size(); ++i) n.game.hexOwner[i] = (uint32_t)(i % 40);
    if (rows) {
        n.game.rows.assign(64, std::vector<uint8_t>(2048));
        for (size_t r = 0; r < n.game.rows.size(); ++r)
            for (size_t i = 0; i < n.game.rows[r].size(); ++i) n.game.rows[r][i] = (uint8_t)(r * 7 + i);
    }

    det::Transport t;
    t.send = [id](uint64_t to, const void* d, size_t sz) { return g_bus.send(id, to, d, sz); };
    t.receive = [id](std::vector<steam::Message>& out) { return g_bus.receive(id, out); };
    t.localId = [id] { return id; };
    t.name = [](uint64_t who) { return NameOf(who); };
    t.now = [] { return g_now; };
    t.fingerprint = [fp = fingerprint] { return fp; };
    t.gameBuild = [] { return 0x5F3759DFu; };
    n.engine = det::CreateEngineForTests(t);

    Activate(n);
    sync::Init();
    sync::RegisterCommand({kSetTreasury, "Set treasury", &ApplySetTreasury, &DescribeSetTreasury});
    sync::RegisterCommand({kSetHex, "Set hex owner", &ApplySetHex, nullptr});
    sync::RegisterCommand({kBlob, "Blob", &ApplyBlob, nullptr});
    sync::RegisterCommand({kModSnapshot, "Paradox state", &ApplyModSnapshot, nullptr});
    sync::RegisterCommand({kGuarded, "Guarded edit", &ApplyGuarded, nullptr});

    FakeGame* g = &n.game;
    sync::HashSection countries;
    countries.name = "Countries";
    countries.entryCount = [g] { return (int)g->treasury.size(); };
    countries.hashEntry = [g](int e) { double v = g->treasury[(size_t)e]; return Fnv1a(&v, sizeof v); };
    countries.describe = [](int e) { return "Country " + std::to_string(e); };
    countries.snapshot = [g](int e, wire::Writer& w) {
        if (e < 0 || (size_t)e >= g->treasury.size()) return false;
        w.f64(g->treasury[(size_t)e]);
        return true;
    };
    countries.restore = [g](int e, wire::Reader& r) {
        const double v = r.f64();
        if (!r.ok() || e < 0 || (size_t)e >= g->treasury.size()) return false;
        g->treasury[(size_t)e] = v;
        return true;
    };
    sync::RegisterHashSection(countries);

    sync::HashSection map;
    map.name = "Map";
    map.entryCount = [g] { return (int)g->hexOwner.size(); };
    map.hashEntry = [g](int e) { return Fnv1a(&g->hexOwner[(size_t)e], 4); };
    map.describe = [](int e) { return "Hex " + std::to_string(e); };
    map.snapshot = [g](int e, wire::Writer& w) {
        if (e < 0 || (size_t)e >= g->hexOwner.size()) return false;
        w.u32(g->hexOwner[(size_t)e]);
        return true;
    };
    map.restore = [g](int e, wire::Reader& r) {
        const uint32_t v = r.u32();
        if (!r.ok() || e < 0 || (size_t)e >= g->hexOwner.size()) return false;
        g->hexOwner[(size_t)e] = v;
        return true;
    };
    sync::RegisterHashSection(map);

    if (rows) {
        sync::HashSection terrain;
        terrain.name = "Terrain";
        terrain.entryCount = [g] { return (int)g->rows.size(); };
        terrain.hashEntry = [g](int e) { return Fnv1a(g->rows[(size_t)e].data(), g->rows[(size_t)e].size()); };
        terrain.describe = [](int e) { return "Terrain row " + std::to_string(e); };
        terrain.snapshot = [g](int e, wire::Writer& w) {
            if (e < 0 || (size_t)e >= g->rows.size()) return false;
            w.blob(g->rows[(size_t)e]);
            return true;
        };
        terrain.restore = [g](int e, wire::Reader& r) {
            std::vector<uint8_t> v = r.blob(4096);
            if (!r.done() || e < 0 || (size_t)e >= g->rows.size() || v.size() != g->rows[(size_t)e].size()) return false;
            g->rows[(size_t)e] = std::move(v);
            return true;
        };
        sync::RegisterHashSection(terrain);
    }
    g_nodes.push_back(std::move(node));
    return n;
}

static Node& AddNode(uint64_t id, const char* name, uint64_t fingerprint = 0xABCDEF, bool inWorld = true) {
    Node& n = NewNode(id, name, fingerprint, inWorld, false);
    FakeGame* g = &n.game;
    sync::GameHooks h;
    h.inGame = [g] { return g->inGame; };
    h.tick = [g] { return g->tick; };
    h.paused = [g] { return g->paused; };
    h.setPaused = [g](bool p) { if (p && !g->paused) g->pauseCalls++; g->paused = p; };
    h.gameIsMultiplayer = [inWorld] { return inWorld; };   // the solo node plays single player
    h.gameIsHost = [] { return false; };
    h.gamePlayers = [inWorld] { return inWorld ? g_players : std::vector<uint64_t>{}; };
    // no injectCommand: these nodes use the Paradox barrier protocol (fallback)
    sync::SetGameHooks(h);
    return n;
}

// One frame: every engine pumps, then the lockstep simulation advances every 6th frame unless any
// world player is paused (a pause anywhere stalls everyone, like a lockstep MP game).
static void Frame() {
    g_now += 1.0 / 60.0;
    ++g_frame;
    for (auto& n : g_nodes) { Activate(*n); sync::Update(); }
    if (g_frame % 6 != 0) return;
    bool anyPaused = false;
    for (auto& n : g_nodes)
        if (n->inWorld && n->game.paused) anyPaused = true;
    for (auto& n : g_nodes) {
        if (n->inWorld && anyPaused) continue;
        if (!n->inWorld && n->game.paused) continue;
        Activate(*n);
        sync::PreTick();
        n->game.tick++;
        for (size_t i = 0; i < n->game.treasury.size(); ++i) n->game.treasury[i] += n->game.income[i];
    }
}
static void Run(double seconds) {
    const int frames = (int)(seconds * 60.0);
    for (int i = 0; i < frames; ++i) Frame();
}

static bool SameState(const Node& a, const Node& b) {
    return a.game.tick == b.game.tick &&
           std::memcmp(a.game.treasury.data(), b.game.treasury.data(), a.game.treasury.size() * sizeof(double)) == 0 &&
           a.game.hexOwner == b.game.hexOwner;
}

static bool LogContains(Node& n, const std::string& needle, uint8_t kind = 0xFF) {
    Activate(n);
    for (auto& e : sync::Events(1000))
        if (e.text.find(needle) != std::string::npos && (kind == 0xFF || e.kind == kind)) return true;
    return false;
}

static void DumpLog(Node& n) {
    Activate(n);
    std::printf("  --- event log of %s ---\n", n.name.c_str());
    for (auto& e : sync::Events(60)) std::printf("    %.2f [%u] %s: %s\n", e.time, e.kind, e.who.c_str(), e.text.c_str());
}

static const sync::Peer* FindPeer(const std::vector<sync::Peer>& peers, uint64_t id) {
    for (auto& p : peers)
        if (p.id == id) return &p;
    return nullptr;
}

// ---------------------------------------------------------------- fake lockstep game
// Plays the game's command queue: InjectModCommand queues at currentSlice + delay; every PC executes
// due commands in (slice, seq) order, then runs its per-slice callback, then its main-thread frame.
struct FakeLockstepQueue {
    struct Cmd {
        uint32_t             exec = 0;
        uint32_t             seq = 0;
        std::vector<uint8_t> data;
        uint16_t             source = 0;   // CCommand+0x10: region of the PC that queued it
    };
    uint32_t         slice = 1000;
    uint32_t         delay = 3;
    uint32_t         seq = 0;
    uint32_t         injected = 0;
    std::vector<Cmd> cmds;
    void push(const void* d, uint32_t n, uint16_t source = 0) {
        auto p = static_cast<const uint8_t*>(d);
        cmds.push_back(Cmd{slice + delay, ++seq, std::vector<uint8_t>(p, p + n), source});
        ++injected;
    }
    void pushRaw(std::vector<uint8_t> data) { cmds.push_back(Cmd{slice + 1, ++seq, std::move(data)}); }
};

struct LsWorld {
    FakeLockstepQueue     q;
    std::vector<uint64_t> players;   // the game's MP player list (steam ids)
    uint64_t              host = 0;  // the game's host
    std::vector<Node*>    nodes;     // PCs of this match (in execution order)
};

static uint64_t WorldHost(const Node& n) { return n.world ? n.world->host : 0; }

static Node& AddLsNode(LsWorld& w, uint64_t id, const char* name, uint64_t fingerprint = 0xABCDEF) {
    Node& n = NewNode(id, name, fingerprint, true, true);
    n.world = &w;
    n.game.tick = w.q.slice;
    Node* np = &n;
    FakeGame* g = &n.game;
    sync::GameHooks h;
    h.inGame = [g] { return g->inGame; };
    h.tick = [g] { return g->tick; };
    h.paused = [g] { return g->paused; };
    h.setPaused = [g](bool p) { if (p && !g->paused) g->pauseCalls++; g->paused = p; };
    h.gameIsMultiplayer = [np] { return np->mp; };
    h.gameIsHost = [np] { return np->mp && np->world->host == np->id; };
    h.gamePlayers = [np] { return np->mp ? np->world->players : std::vector<uint64_t>{}; };
    h.gameHostSteamId = [np] { return np->mp ? np->world->host : 0; };
    h.injectCommand = [np](const void* d, uint32_t len) {
        if (!np->mp) return false;
        np->world->q.push(d, len, np->region);
        return true;
    };
    sync::SetGameHooks(h);
    w.nodes.push_back(&n);
    return n;
}

// One game minute on every PC of the match.
static void LsStep(LsWorld& w) {
    const uint32_t s = ++w.q.slice;
    g_now += 0.1;
    std::vector<FakeLockstepQueue::Cmd> due;
    for (auto& c : w.q.cmds)
        if (c.exec <= s) due.push_back(c);
    std::erase_if(w.q.cmds, [s](const FakeLockstepQueue::Cmd& c) { return c.exec <= s; });
    std::sort(due.begin(), due.end(), [](const auto& a, const auto& b) { return a.exec != b.exec ? a.exec < b.exec : a.seq < b.seq; });
    for (Node* n : w.nodes) {
        Activate(*n);
        n->game.tick = s;
        for (size_t i = 0; i < n->game.treasury.size(); ++i) n->game.treasury[i] += n->game.income[i];
        if (n->mp)
            for (auto& c : due) sync::OnLockstepCommand(c.data.data(), (uint32_t)c.data.size(), s, c.seq, c.source);
        sync::OnSimSlice(s);
        sync::Update();
    }
}
static void LsRun(LsWorld& w, int slices) {
    for (int i = 0; i < slices; ++i) LsStep(w);
}
// Runs until the next slice that is a multiple of 'every' has been processed.
static void LsRunToCheckpoint(LsWorld& w, uint32_t every) {
    do LsStep(w); while (w.q.slice % every != 0);
}

static bool SameLs(const Node& a, const Node& b) {
    return a.game.tick == b.game.tick && a.game.treasury.size() == b.game.treasury.size() &&
           std::memcmp(a.game.treasury.data(), b.game.treasury.data(), a.game.treasury.size() * sizeof(double)) == 0 &&
           a.game.hexOwner == b.game.hexOwner && a.game.rows == b.game.rows && a.game.blobBytes == b.game.blobBytes;
}

static bool AllSame(const LsWorld& w) {
    for (Node* n : w.nodes)
        if (n->mp && !SameLs(*w.nodes.front(), *n)) return false;
    return true;
}

static sync::detail::LockstepStatus LsStatus(Node& n) {
    Activate(n);
    return sync::detail::GetLockstepStatus();
}

static std::vector<std::string> EventTexts(Node& n, const std::string& needle) {
    Activate(n);
    std::vector<std::string> out;
    for (auto& e : sync::Events(1000))
        if (e.text.find(needle) != std::string::npos) out.push_back(e.text);
    return out;
}

static int CountEvents(Node& n, const std::string& needle, uint8_t kind = 0xFF) {
    Activate(n);
    int c = 0;
    for (auto& e : sync::Events(1000))
        if (e.text.find(needle) != std::string::npos && (kind == 0xFF || e.kind == kind)) ++c;
    return c;
}

static std::vector<uint8_t> Envelope(uint32_t magic, uint8_t version, uint16_t type, uint64_t origin,
                                     const std::vector<uint8_t>& payload) {
    wire::Writer w;
    w.u32(magic).u8(version).u16(type).u64(origin).u32(1).blob(payload);
    return w.raw();
}

// ---------------------------------------------------------------- permission model + ModState (no engine)
static mods::ModState SampleState(bool reverseOrder) {
    mods::ModState s;
    s.global.ownedMask[0] = 0x1FFE;
    s.global.value[0] = 0x0002;
    s.global.ownedMask[2] = 0x400;
    s.global.value[2] = 0x400;
    s.global.minHexSupply = 3;
    s.global.policy.clientCategories = edits::kCatCountries | edits::kCatMilitary;
    s.global.policy.flags = mods::kPolicyClientsAnyCountry;
    s.global.worldPeace = mods::WorldPeaceCursor{true, 112, 7, 9};
    s.global.massWar = mods::MassWarCursor{true, 205, 1, 33};
    const uint16_t cvps[] = {103, 205, 112};
    for (int k = 0; k < 3; ++k) {
        const uint16_t cvp = cvps[reverseOrder ? 2 - k : k];
        mods::RegionMods& m = mods::RegionEntry(s, cvp);
        m.flags = mods::kModInvincible | (cvp == 205 ? mods::kModWarProtected : 0u);
        m.treasuryFloor = cvp * 1.0e7;
        m.civApproval = 0.25f;
        m.milApproval = 0.75f;
        m.stance = static_cast<uint8_t>(cvp % 7);
        m.agenda = 2;
        m.initiative[0] = 10; m.initiative[3] = 90;
        m.conquestChoice = cvp == 112 ? 2 : 0;
    }
    const mods::WarProtectPair pairs[] = {{103, 205}, {112, 300}, {101, 102}};
    const mods::RelationLock locks[] = {{103, 205, 0, 0.5f}, {103, 112, 2, -1.0f}, {101, 400, 1, 0.25f}};
    const mods::ResearchLock res[] = {{103, 1, 42}, {103, 2, 7}, {101, 1, 3}};
    for (int k = 0; k < 3; ++k) {
        const int i = reverseOrder ? 2 - k : k;
        if (reverseOrder) mods::SetWarProtectPair(s, pairs[i].b, pairs[i].a, true);   // other argument order
        else mods::SetWarProtectPair(s, pairs[i].a, pairs[i].b, true);
        mods::SetRelationLock(s, locks[i], true);
        mods::SetResearchLock(s, res[i], true);
    }
    return s;
}

static void RunPermissionAndModStateTests() {
    using edits::Rule;
    using edits::perm::Verdict;
    using edits::perm::Decide;
    const mods::Policy def;   // default policy: categories 0x3F, map reveal allowed, Own not widened

    // ---- P1. single player and local-only actions are never restricted
    std::printf("[P1] permission: single player and local actions\n");
    {
        edits::perm::Actor sp;   // multiplayer = false
        mods::Policy none;
        none.clientCategories = 0;
        none.flags = 0;
        for (Rule r : {Rule::Own, Rule::Host, Rule::Local})
            CHECK(Decide(r, edits::kCatCheats, 7, sp, none) == Verdict::Allow, "single player refused rule %d", (int)r);
        edits::perm::Actor client{true, false, 4};
        CHECK(Decide(Rule::Local, edits::kCatCheats, 9, client, none) == Verdict::Allow, "local action refused for a client");
    }

    // ---- P2. the host may do everything, whatever the policy
    std::printf("[P2] permission: host is privileged\n");
    {
        edits::perm::Actor host{true, true, 1};
        mods::Policy none;
        none.clientCategories = 0;
        none.flags = 0;
        for (uint32_t cat = 1; cat <= 0x80; cat <<= 1)
            for (Rule r : {Rule::Own, Rule::Host})
                CHECK(Decide(r, cat, 33, host, none) == Verdict::Allow, "host refused category 0x%X rule %d", cat, (int)r);
    }

    // ---- P3. clients: host-only rules, categories, own country, the any-country widening
    std::printf("[P3] permission: client rules\n");
    {
        edits::perm::Actor client{true, false, 4};
        CHECK(def.clientCategories == mods::kDefaultClientCategories && def.flags == mods::kDefaultPolicyFlags, "policy defaults changed");
        CHECK(Decide(Rule::Host, edits::kCatCountries, 4, client, def) == Verdict::HostOnly, "client passed a host-only rule");
        CHECK(Decide(Rule::Own, edits::kCatCountries, 4, client, def) == Verdict::Allow, "client refused on its own country");
        CHECK(Decide(Rule::Own, edits::kCatCountries, 5, client, def) == Verdict::NotYourCountry, "client edited another country");
        CHECK(Decide(Rule::Own, edits::kCatCountries, 0, client, def) == Verdict::NotYourCountry, "client edited every country");
        CHECK(Decide(Rule::Own, edits::kCatCheats, 4, client, def) == Verdict::CategoryOff, "cheats are on for clients by default");
        CHECK(Decide(Rule::Own, edits::kCatModifiers, 4, client, def) == Verdict::CategoryOff, "modifiers are on for clients by default");
        CHECK(Decide(Rule::Own, edits::kCatCheats, 5, client, def) == Verdict::CategoryOff, "category is not checked before the country");
        mods::Policy any = def;
        any.flags |= mods::kPolicyClientsAnyCountry;
        CHECK(Decide(Rule::Own, edits::kCatDiplomacy, 5, client, any) == Verdict::Allow, "any-country policy not honoured");
        CHECK(Decide(Rule::Host, edits::kCatDiplomacy, 5, client, any) == Verdict::HostOnly, "any-country policy widened a host-only rule");
        CHECK(Decide(Rule::Own, edits::kCatModifiers, 5, client, any) == Verdict::CategoryOff, "any-country policy widened a category");
        edits::perm::Actor fallback{true, false, 0};   // non-lockstep transport: source region unknown
        CHECK(Decide(Rule::Own, edits::kCatCountries, 4, fallback, def) == Verdict::NotYourCountry, "unknown source region passed Own");
        CHECK(Decide(Rule::Own, edits::kCatCountries, 4, fallback, any) == Verdict::Allow, "unknown source region with any-country refused");
    }

    // ---- P4. every category bit gates only itself
    std::printf("[P4] permission: one category at a time\n");
    {
        edits::perm::Actor client{true, false, 2};
        for (uint32_t allowed = 1; allowed <= 0x80; allowed <<= 1) {
            mods::Policy p;
            p.clientCategories = allowed;
            p.flags = 0;
            for (uint32_t cat = 1; cat <= 0x80; cat <<= 1) {
                const Verdict v = Decide(Rule::Own, cat, 2, client, p);
                CHECK((v == Verdict::Allow) == (cat == allowed), "policy 0x%X, category 0x%X gave %d", allowed, cat, (int)v);
            }
        }
    }

    // ---- M1. defaults
    std::printf("[M1] mod state: defaults\n");
    {
        mods::ModState s = SampleState(false);
        s.revision = 41;
        mods::ResetToDefaults(s, true);
        CHECK(s.revision == 41, "reset lost the revision");
        CHECK(s.regions.empty() && s.warProtectPairs.empty() && s.relationLocks.empty() && s.researchLocks.empty(), "reset kept entries");
        bool ownedOk = true;
        for (int i = 0; i < mods::kCheatWords; ++i) ownedOk = ownedOk && s.global.ownedMask[i] == mods::kMpDefaultOwned[i] && s.global.value[i] == 0;
        CHECK(ownedOk, "multiplayer defaults do not own the hygiene bits");
        CHECK(s.global.policy.clientCategories == mods::kDefaultClientCategories && !s.global.worldPeace.active && !s.global.massWar.active,
              "reset kept global state");
        mods::ResetToDefaults(s, false);
        bool none = true;
        for (int i = 0; i < mods::kCheatWords; ++i) none = none && s.global.ownedMask[i] == 0;
        CHECK(none, "single player defaults own cheat bits");
        mods::ModState back;
        std::string err;
        CHECK(mods::Deserialize(mods::Serialize(mods::ModState{}), back, err), "empty state did not round-trip: %s", err.c_str());
    }

    // ---- M2. sorted list helpers
    std::printf("[M2] mod state: list helpers\n");
    {
        mods::ModState s;
        mods::SetWarProtectPair(s, 9, 4, true);
        mods::SetWarProtectPair(s, 4, 9, true);
        mods::SetWarProtectPair(s, 2, 3, true);
        CHECK(s.warProtectPairs.size() == 2 && s.warProtectPairs[0].a == 2 && s.warProtectPairs[1].a == 4 && s.warProtectPairs[1].b == 9,
              "war pairs not unique, ordered and sorted");
        CHECK(mods::WarProtected(s, 9, 4) && mods::WarProtected(s, 4, 9) && !mods::WarProtected(s, 4, 3), "pair protection lookup");
        mods::SetWarProtectPair(s, 4, 9, false);
        CHECK(s.warProtectPairs.size() == 1 && !mods::WarProtected(s, 4, 9), "pair not removed");
        mods::RegionEntry(s, 20).flags = mods::kModWarProtected;
        CHECK(mods::WarProtected(s, 7, 20) && !mods::WarProtected(s, 20, 7), "region protection must protect the target only");

        mods::SetRelationLock(s, {5, 6, 1, 0.5f}, true);
        mods::SetRelationLock(s, {5, 6, 0, 0.1f}, true);
        mods::SetRelationLock(s, {5, 6, 1, -0.5f}, true);   // same key: value replaced
        CHECK(s.relationLocks.size() == 2 && s.relationLocks[0].kind == 0 && s.relationLocks[1].value == -0.5f, "relation locks");
        mods::SetRelationLock(s, {5, 6, 0, 0.0f}, false);
        CHECK(s.relationLocks.size() == 1 && s.relationLocks[0].kind == 1, "relation lock not removed by key");

        mods::SetResearchLock(s, {8, 1, 40}, true);
        mods::SetResearchLock(s, {8, 1, 40}, true);
        mods::SetResearchLock(s, {8, 2, 40}, true);
        CHECK(s.researchLocks.size() == 2 && mods::ResearchLocked(s, 8, 1, 40) && mods::ResearchLocked(s, 8, 2, 40) &&
              !mods::ResearchLocked(s, 8, 1, 41), "research locks");
        mods::SetResearchLock(s, {8, 1, 40}, false);
        CHECK(!mods::ResearchLocked(s, 8, 1, 40) && s.researchLocks.size() == 1, "research lock not removed");
    }

    // ---- M3. full round trip
    std::printf("[M3] mod state: snapshot round trip\n");
    {
        const mods::ModState a = SampleState(false);
        const std::vector<uint8_t> blob = mods::Serialize(a);
        mods::ModState b;
        b.revision = 99;
        std::string err;
        CHECK(mods::Deserialize(blob, b, err), "round trip failed: %s", err.c_str());
        CHECK(b.revision == 99, "deserialize must keep the local revision");
        CHECK(mods::Serialize(b) == blob, "round trip changed the bytes");
        CHECK(b.global.worldPeace.active && b.global.worldPeace.exceptCvp == 112 && b.global.massWar.targetCvp == 205 &&
              b.global.massWar.mode == 1 && b.global.minHexSupply == 3 && b.global.ownedMask[2] == 0x400, "global state lost");
        const mods::RegionMods* m = mods::FindRegion(b, 205);
        CHECK(m && m->flags == (mods::kModInvincible | mods::kModWarProtected) && m->treasuryFloor == 205 * 1.0e7 &&
              m->initiative[3] == 90 && m->milApproval == 0.75f, "region entry lost");
        CHECK(b.warProtectPairs.size() == 3 && b.relationLocks.size() == 3 && b.researchLocks.size() == 3, "lists lost");
        CHECK(mods::WarProtected(b, 300, 112) && mods::ResearchLocked(b, 103, 2, 7), "list contents lost");
    }

    // ---- M4. the same state always gives the same bytes (watchdog hashes and snapshots agree)
    std::printf("[M4] mod state: deterministic bytes\n");
    {
        CHECK(mods::Serialize(SampleState(false)) == mods::Serialize(SampleState(true)), "insertion order changes the bytes");
        mods::ModState s = SampleState(false);
        mods::RegionEntry(s, 150);   // default entry created by a lookup...
        mods::PruneRegion(s, 150);   // ...and pruned again
        mods::PruneRegion(s, 103);   // not default: kept
        CHECK(!mods::FindRegion(s, 150) && mods::FindRegion(s, 103), "prune");
        CHECK(mods::Serialize(s) == mods::Serialize(SampleState(false)), "pruned default entry left bytes behind");
        CHECK(mods::RegionMods{}.IsDefault() && !mods::FindRegion(s, 103)->IsDefault(), "IsDefault");
    }

    // ---- M5. hostile or damaged blobs are refused and leave the state untouched
    std::printf("[M5] mod state: invalid snapshots are refused\n");
    {
        mods::ModState one;
        mods::RegionMods& r = mods::RegionEntry(one, 77);
        r.flags = mods::kModFastMove;
        r.conquestChoice = 1;
        const std::vector<uint8_t> good = mods::Serialize(one);
        // Layout (mods.cpp header): global 59 bytes (policy cats at 41, flags at 45, mass war mode at 56),
        // u16 region count at 59, the region entry at 61 (flags at 63, floor at 67, conquest at 89).
        CHECK(good.size() == 61 + 29 + 6, "unexpected blob size %zu", good.size());
        auto bad = [&](const char* what, std::vector<uint8_t> blob) {
            mods::ModState out = SampleState(false);
            const std::vector<uint8_t> before = mods::Serialize(out);
            std::string err;
            CHECK(!mods::Deserialize(blob, out, err), "%s was accepted", what);
            CHECK(!err.empty(), "%s refused without a reason", what);
            CHECK(mods::Serialize(out) == before, "%s changed the state", what);
        };
        auto patch = [&](size_t at, std::initializer_list<uint8_t> bytes) {
            std::vector<uint8_t> v = good;
            size_t i = at;
            for (uint8_t b : bytes) v[i++] = b;
            return v;
        };
        bad("a truncated blob", std::vector<uint8_t>(good.begin(), good.end() - 1));
        bad("a blob with trailing bytes", [&] { auto v = good; v.push_back(0); return v; }());
        bad("an empty blob", {});
        bad("unknown policy categories", patch(42, {0x01}));
        bad("unknown policy flags", patch(45, {0x08}));
        bad("an invalid mass war mode", patch(56, {2}));
        bad("region CVP 0", patch(61, {0, 0}));
        bad("an unknown region flag", patch(66, {0x80}));
        bad("a NaN treasury floor", patch(67, {0, 0, 0, 0, 0, 0, 0xF8, 0x7F}));
        bad("an invalid conquest choice", patch(89, {3}));
        mods::ModState ok;
        std::string err;
        CHECK(mods::Deserialize(good, ok, err) && mods::FindRegion(ok, 77), "the unpatched blob was refused: %s", err.c_str());
    }

    // ---- M6. list entries that make no sense are dropped, never stored
    std::printf("[M6] mod state: nonsense list entries are dropped\n");
    {
        wire::Writer w;
        mods::ModState empty;
        std::vector<uint8_t> g = mods::Serialize(empty);
        g.resize(59);                                    // global part only
        w.raw() = g;
        w.u16(0);                                        // no regions
        w.u16(3).u16(5).u16(5).u16(0).u16(4).u16(6).u16(2);   // self pair, zero pair, one valid pair (stored 2, 6)
        w.u16(2).u16(1).u16(2).u8(3).f32(0.5f).u16(1).u16(2).u8(1).f32(0.5f);   // kind 3 dropped
        w.u16(2).u16(1).u8(0).u16(5).u16(1).u8(2).u16(5);   // kind 0 dropped
        mods::ModState out;
        std::string err;
        CHECK(mods::Deserialize(w.raw(), out, err), "list blob refused: %s", err.c_str());
        CHECK(out.warProtectPairs.size() == 1 && out.warProtectPairs[0].a == 2 && out.warProtectPairs[0].b == 6, "war pairs: %zu",
              out.warProtectPairs.size());
        CHECK(out.relationLocks.size() == 1 && out.relationLocks[0].kind == 1, "relation locks: %zu", out.relationLocks.size());
        CHECK(out.researchLocks.size() == 1 && out.researchLocks[0].kind == 2, "research locks: %zu", out.researchLocks.size());
    }
}

// ---------------------------------------------------------------- tests
int main(int argc, char** argv) {
#ifdef SC_TEST_STANDALONE_CORE
    g_verbose = argc > 1 && std::strcmp(argv[1], "-v") == 0;
#else
    (void)argc; (void)argv;
#endif
    Node& A = AddNode(76561190000000001ull, "Alice");
    Node& B = AddNode(76561190000000002ull, "Bob");
    Node& C = AddNode(76561190000000003ull, "Carol");
    g_players = {A.id, B.id, C.id};

    // ---- 1. handshake: host auto-invites the game's players, they auto-join
    std::printf("[1] handshake\n");
    Activate(A);
    CHECK(sync::Host(), "Host() failed");
    Run(3.0);
    Activate(A);
    {
        auto peers = sync::Peers();
        CHECK(peers.size() == 2, "host sees %zu peers", peers.size());
        for (auto& p : peers) CHECK(p.connected && p.compatible, "peer %s not connected/compatible", p.name.c_str());
    }
    const uint32_t session = sync::SessionId();
    for (Node* n : {&B, &C}) {
        Activate(*n);
        CHECK(sync::CurrentRole() == sync::Role::Client, "%s is not a client", n->name.c_str());
        CHECK(sync::SessionId() == session, "%s session mismatch", n->name.c_str());
        CHECK(sync::HostId() == A.id, "%s host id mismatch", n->name.c_str());
        auto peers = sync::Peers();
        CHECK(FindPeer(peers, A.id) && FindPeer(peers, A.id)->connected, "%s does not see the host", n->name.c_str());
        CHECK(peers.size() == 2, "%s roster has %zu entries", n->name.c_str(), peers.size());
    }
    CHECK(SameState(A, B) && SameState(A, C), "states differ after handshake");

    // ---- 2. Safe mode: a client's edit is applied everywhere at the same tick
    std::printf("[2] safe-mode edit from a client\n");
    {
        Activate(B);
        std::string why;
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(3, 12345.0), &why), "submit failed: %s", why.c_str());
        Run(2.0);
        CHECK(SameState(A, B) && SameState(A, C), "states differ after safe edit");
        for (Node* n : {&A, &B, &C}) {
            CHECK(n->game.applyTicks.size() == 1, "%s applied %zu times", n->name.c_str(), n->game.applyTicks.size());
            CHECK(!n->game.paused, "%s still paused", n->name.c_str());
            CHECK(LogContains(*n, "Set country 3 treasury to 12345.00", 1), "%s log misses the edit", n->name.c_str());
        }
        CHECK(A.game.applyTicks == B.game.applyTicks && A.game.applyTicks == C.game.applyTicks, "apply ticks differ");
        CHECK(A.game.pauseCalls >= 1, "safe mode did not pause the host");
        Activate(B);
        auto ev = sync::Events(1000);
        bool who = false;
        for (auto& e : ev) if (e.kind == 1 && e.who == "Bob") who = true;
        CHECK(who, "edit is not attributed to Bob");
    }

    // ---- 3. Scheduled mode: applied from PreTick at execTick, no pause
    std::printf("[3] scheduled-mode edit\n");
    {
        Activate(A);
        sync::Config().mode = sync::ApplyMode::Scheduled;
        Run(1.5);   // heartbeat carries the setting to clients
        Activate(C);
        CHECK(sync::Config().mode == sync::ApplyMode::Scheduled, "client did not adopt host mode");
        const int pausesBefore = A.game.pauseCalls + B.game.pauseCalls + C.game.pauseCalls;
        const uint64_t submitTick = C.game.tick;
        std::string why;
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(5, 777.0), &why), "submit failed: %s", why.c_str());
        Run(3.0);
        CHECK(SameState(A, B) && SameState(A, C), "states differ after scheduled edit");
        CHECK(A.game.applyTicks.size() == 2 && B.game.applyTicks.size() == 2 && C.game.applyTicks.size() == 2,
              "scheduled edit applied %zu/%zu/%zu times", A.game.applyTicks.size(), B.game.applyTicks.size(),
              C.game.applyTicks.size());
        CHECK(A.game.applyTicks == B.game.applyTicks && A.game.applyTicks == C.game.applyTicks, "apply ticks differ");
        CHECK(!A.game.applyTicks.empty() && A.game.applyTicks.back() >= submitTick + 1, "applied before its exec tick");
        CHECK(A.game.pauseCalls + B.game.pauseCalls + C.game.pauseCalls == pausesBefore, "scheduled mode paused the game");
        Activate(A);
        sync::Config().mode = sync::ApplyMode::Safe;
        Run(1.5);
    }

    // ---- 4. watchdog pinpoints a corrupted entry and auto-repairs it
    std::printf("[4] watchdog detects and repairs a corrupted country\n");
    {
        C.game.treasury[7] += 1000.0;
        CHECK(!SameState(A, C), "corruption had no effect");
        Activate(A);
        sync::CheckNow();
        Run(3.0);
        Activate(A);
        auto divs = sync::Divergences();
        bool found = false, repaired = false;
        for (auto& d : divs)
            if (d.section == "Countries" && d.entry == 7 && d.peer == C.id) { found = true; repaired = d.repaired; }
        CHECK(found, "divergence of country 7 on Carol not recorded (%zu divergences)", divs.size());
        CHECK(repaired, "divergence not marked repaired");
        for (auto& d : divs) CHECK(!(d.section == "Countries" && d.entry != 7), "false positive: entry %d", d.entry);
        CHECK(SameState(A, B) && SameState(A, C), "states differ after repair");
        auto st = sync::GetStats();
        CHECK(st.repairs >= 1 && st.mismatches >= 1, "stats: repairs %u mismatches %u", st.repairs, st.mismatches);
        auto peers = sync::Peers();
        CHECK(FindPeer(peers, C.id) && FindPeer(peers, C.id)->inSync, "Carol not in sync after verification");
    }

    // ---- 5. large section (bucketed drill-down) found by the periodic watchdog
    std::printf("[5] periodic watchdog on a 50k-entry section\n");
    {
        Activate(A);
        sync::Config().hashIntervalSec = 2;
        B.game.hexOwner[31337] = 99;
        Run(8.0);
        Activate(A);
        bool found = false;
        for (auto& d : sync::Divergences())
            if (d.section == "Map" && d.entry == 31337 && d.peer == B.id && d.repaired) found = true;
        CHECK(found, "hex 31337 divergence not found/repaired");
        CHECK(B.game.hexOwner[31337] == A.game.hexOwner[31337], "hex not repaired");
        CHECK(SameState(A, B) && SameState(A, C), "states differ after map repair");
        sync::Config().hashIntervalSec = 10;
    }

    // ---- 6. incompatible peer is listed, excluded and blocks edits while requireAllPeers
    std::printf("[6] incompatible peer\n");
    Node& D = AddNode(76561190000000004ull, "Dave", 0xBADBAD);
    {
        // Dave's game state matches (same scenario); only his signatures differ.
        D.game = A.game;
        D.game.applyTicks.clear();
        g_players.push_back(D.id);
        Run(4.0);
        Activate(A);
        auto peers = sync::Peers();
        const sync::Peer* d = FindPeer(peers, D.id);
        CHECK(d && d->connected && !d->compatible, "Dave not flagged incompatible");
        CHECK(d && d->incompatibleReason.find("signatures") != std::string::npos, "reason: %s",
              d ? d->incompatibleReason.c_str() : "(none)");
        std::string why;
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(1, 1.0), &why), "host edit accepted despite incompatible peer");
        CHECK(why.find("Dave") != std::string::npos, "refusal reason: %s", why.c_str());
        Activate(D);
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(1, 1.0), &why), "excluded peer could submit");
        Activate(B);
        const uint32_t rejectedBefore = sync::GetStats().rejected;
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(1, 2.0), &why), "client submit refused locally: %s", why.c_str());
        Run(1.0);
        Activate(B);
        CHECK(sync::GetStats().rejected == rejectedBefore + 1, "client did not see the rejection");
        CHECK(LogContains(B, "refused", 2), "rejection not logged on Bob");
        CHECK(A.game.applyTicks.size() == 2, "rejected edit was applied");

        // Dave leaves the game; edits are allowed again.
        g_players.pop_back();
        Activate(D);
        sync::Leave();
        Run(1.0);
        Activate(A);
        CHECK(!FindPeer(sync::Peers(), D.id), "Dave still listed after leaving");
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(1, 4242.0), &why), "edit still refused: %s", why.c_str());
        Run(2.0);
        CHECK(SameState(A, B) && SameState(A, C), "states differ after edit");
        CHECK(D.game.applyTicks.empty(), "excluded peer applied an edit");
    }

    // ---- 7. garbage, forged and wrong-session packets are ignored
    std::printf("[7] hostile packets\n");
    {
        const size_t applied = C.game.applyTicks.size();
        uint32_t seed = 12345;
        for (int i = 0; i < 300; ++i) {
            std::vector<uint8_t> junk(1 + (i * 37) % 200);
            for (auto& b : junk) { seed = seed * 1103515245u + 12345u; b = (uint8_t)(seed >> 16); }
            if (i % 3 == 0 && junk.size() >= 16) {   // plausible header, random rest
                wire::Header h{wire::kMagic, wire::kProtocol, (uint8_t)(1 + i % 17), 0, session, (uint32_t)(junk.size() - 16)};
                std::memcpy(junk.data(), &h, sizeof h);
            }
            g_bus.inject(B.id, A.id, junk);
            g_bus.inject(A.id, C.id, junk);
            g_bus.inject(999, B.id, junk);
        }
        // A forged commit from a client (correct session) must not be applied by another client.
        wire::Writer forged(wire::Type::CmdCommit, session);
        forged.u32(1000).u16(kSetTreasury).u64(B.id).u64(0).blob(TreasuryPayload(9, -1.0));
        g_bus.inject(B.id, C.id, forged.finish());
        // A commit with a wrong session id from the real host must be ignored too.
        wire::Writer stale(wire::Type::CmdCommit, session ^ 1);
        stale.u32(1000).u16(kSetTreasury).u64(A.id).u64(0).blob(TreasuryPayload(9, -2.0));
        g_bus.inject(A.id, C.id, stale.finish());
        // Oversized length prefix inside a valid header.
        wire::Writer big(wire::Type::CmdRequest, session);
        big.u32(1).u16(kSetTreasury).u32(0x7FFFFFFF);
        g_bus.inject(B.id, A.id, big.finish());
        Run(1.0);
        CHECK(C.game.applyTicks.size() == applied, "forged packet applied");
        CHECK(SameState(A, B) && SameState(A, C), "states differ after hostile packets");
        Activate(C);
        CHECK(sync::CurrentRole() == sync::Role::Client, "Carol dropped out");
    }

    // ---- 8. a silent peer times out, then comes back automatically
    std::printf("[8] peer timeout and rejoin\n");
    {
        g_bus.cut.insert(C.id);
        // 10 s peer timeout measured from Carol's last heartbeat (sent up to 1 s before the cut) plus
        // up to one heartbeat period for the host to notice: 13 s leaves a 2 s margin.
        Run(13.0);
        Activate(A);
        const std::vector<sync::Peer> afterCut = sync::Peers();   // keep alive: FindPeer returns a pointer into it
        const sync::Peer* p = FindPeer(afterCut, C.id);
        CHECK(!p || !p->connected, "Carol still connected after timeout");
        Activate(C);
        CHECK(sync::CurrentRole() == sync::Role::Solo, "Carol did not notice the lost host");
        {
            std::string why;
            CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(11, 1.0), &why), "solo edit accepted in a multiplayer game");
            CHECK(why.find("multiplayer") != std::string::npos, "reason: %s", why.c_str());
        }
        g_bus.cut.clear();
        Run(6.0);
        Activate(C);
        CHECK(sync::CurrentRole() == sync::Role::Client, "Carol did not rejoin");
        Activate(A);
        auto peers = sync::Peers();
        CHECK(FindPeer(peers, C.id) && FindPeer(peers, C.id)->connected, "host does not see Carol again");
        std::string why;
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(11, 11.0), &why), "edit refused: %s", why.c_str());
        Run(2.0);
        CHECK(SameState(A, B) && SameState(A, C), "states differ after rejoin edit");
    }

    // ---- 9. solo: edits apply on the next pump
    std::printf("[9] solo\n");
    {
        Node& S = AddNode(76561190000000009ull, "Solo", 0xABCDEF, false);
        Activate(S);
        std::string why;
        CHECK(sync::CurrentRole() == sync::Role::Solo, "not solo");
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(2, 2.5), &why), "solo submit failed: %s", why.c_str());
        CHECK(S.game.treasury[2] != 2.5, "applied before the pump");
        sync::Update();
        CHECK(S.game.treasury[2] == 2.5, "solo edit not applied");
        CHECK(LogContains(S, "Set country 2 treasury to 2.50", 1), "solo edit not logged");
        S.game.inGame = false;
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(2, 3.0), &why), "submit accepted without a game");
    }

    // ---- 10. game sync error report triggers a check; host leaving returns everyone to solo
    std::printf("[10] game sync error + host leaves\n");
    {
        Activate(B);
        sync::ReportGameSyncError(1, 2, 3, 4, 5);
        Activate(A);
        const uint32_t checks = sync::GetStats().hashChecks;
        Run(2.0);
        Activate(A);
        CHECK(sync::GetStats().hashChecks > checks, "client sync error did not trigger a host check");
        sync::Leave();
        Run(0.5);
        for (Node* n : {&A, &B, &C}) {
            Activate(*n);
            CHECK(sync::CurrentRole() == sync::Role::Solo, "%s not solo after host left", n->name.c_str());
            CHECK(!n->game.paused, "%s left paused", n->name.c_str());
        }
    }

    if (g_failures) { DumpLog(A); DumpLog(B); DumpLog(C); }
    const int fallbackFailures = g_failures;

    // ================================================================ lockstep transport
    LsWorld W;
    Node& LA = AddLsNode(W, 76561190000000101ull, "Ann");
    Node& LB = AddLsNode(W, 76561190000000102ull, "Ben");
    Node& LC = AddLsNode(W, 76561190000000103ull, "Cat");
    W.players = {LA.id, LB.id, LC.id};
    W.host = LA.id;
    LA.region = 1;   // the countries the three players play (CCommand+0x10 of their commands)
    LB.region = 4;
    LC.region = 9;
    constexpr uint32_t kEvery = 10;

    // ---- L1. handshake: roles follow the game, side channel establishes Paradox + compatibility
    std::printf("[L1] lockstep handshake, roles follow the game\n");
    {
        Activate(LA);
        sync::Config().checkpointSlices = kEvery;
        LsRun(W, 40);
        Activate(LA);
        CHECK(sync::CurrentRole() == sync::Role::Host, "game host is not the Paradox host");
        {
            auto peers = sync::Peers();
            CHECK(peers.size() == 2, "host sees %zu peers", peers.size());
            for (auto& p : peers) CHECK(p.connected && p.compatible, "peer %s not connected/compatible", p.name.c_str());
        }
        for (Node* n : {&LB, &LC}) {
            Activate(*n);
            CHECK(sync::CurrentRole() == sync::Role::Client, "%s is not a client", n->name.c_str());
            CHECK(sync::HostId() == LA.id, "%s follows the wrong host", n->name.c_str());
            CHECK(sync::Config().checkpointSlices == kEvery, "%s did not adopt the checkpoint interval", n->name.c_str());
            CHECK(sync::Config().mode == sync::ApplyMode::Lockstep, "%s mode", n->name.c_str());
        }
        for (Node* n : {&LA, &LB, &LC}) {
            auto st = LsStatus(*n);
            CHECK(st.active, "%s: lockstep not active", n->name.c_str());
            CHECK(st.gameHost == LA.id, "%s: game host %llu", n->name.c_str(), (unsigned long long)st.gameHost);
            CHECK(st.players.size() == 3, "%s lists %zu players", n->name.c_str(), st.players.size());
            for (auto& p : st.players) CHECK(p.paradox && p.compatible, "%s: %s not ready (%s)", n->name.c_str(), p.name.c_str(), p.reason.c_str());
            CHECK(st.blockReason.empty(), "%s: edits blocked: %s", n->name.c_str(), st.blockReason.c_str());
            CHECK(st.haveCheckpoint, "%s has no checkpoint", n->name.c_str());
        }
        CHECK(AllSame(W), "states differ after handshake");
        CHECK(LA.game.pauseCalls == 0 && LB.game.pauseCalls == 0, "lockstep paused the game");
    }

    // ---- L2. a client's edit applies on all three PCs at the same slice
    std::printf("[L2] lockstep edit from a client\n");
    {
        Activate(LB);
        const uint32_t submitSlice = W.q.slice;
        std::string why;
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(3, 12345.0), &why), "submit failed: %s", why.c_str());
        CHECK(LB.game.treasury[3] != 12345.0, "applied before the game executed it");
        LsRun(W, (int)W.q.delay + 2);
        for (Node* n : {&LA, &LB, &LC}) {
            CHECK(n->game.applyTicks.size() == 1, "%s applied %zu times", n->name.c_str(), n->game.applyTicks.size());
            CHECK(!n->game.applyTicks.empty() && n->game.applyTicks[0] == submitSlice + W.q.delay, "%s applied at %llu",
                  n->name.c_str(), n->game.applyTicks.empty() ? 0ull : (unsigned long long)n->game.applyTicks[0]);
            Activate(*n);
            bool attributed = false;
            for (auto& e : sync::Events(1000))
                if (e.kind == 1 && e.who == "Ben" && e.text == "Set country 3 treasury to 12345.00") attributed = true;
            CHECK(attributed, "%s: edit not logged/attributed to Ben", n->name.c_str());
        }
        CHECK(AllSame(W), "states differ after lockstep edit");
        CHECK(LA.game.pauseCalls + LB.game.pauseCalls + LC.game.pauseCalls == 0, "lockstep edit paused the game");
        Activate(LB);
        CHECK(sync::GetStats().committed == 1, "client committed count %u", sync::GetStats().committed);
    }

    // ---- L3. a player without Paradox / with an incompatible one blocks edits (requireAllPeers)
    std::printf("[L3] missing and incompatible players block edits\n");
    Node& LM = AddLsNode(W, 76561190000000104ull, "Mallory", 0xBADBAD);
    {
        const uint64_t ghost = 76561190000000177ull;   // in the game, no Paradox
        LM.game = LA.game;
        LM.game.applyTicks.clear();
        W.players = {LA.id, LB.id, LC.id, LM.id, ghost};
        LsRun(W, 40);
        std::string why;
        const uint32_t injectedBefore = W.q.injected;
        Activate(LA);
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(1, 1.0), &why), "host edit accepted");
        CHECK(why.find("Mallory") != std::string::npos && why.find("76561190000000177") != std::string::npos,
              "host reason does not name both: %s", why.c_str());
        Activate(LB);
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(1, 1.0), &why), "client edit accepted");
        CHECK(why.find("Mallory") != std::string::npos && why.find("76561190000000177") != std::string::npos,
              "client reason does not name both: %s", why.c_str());
        Activate(LM);
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(1, 1.0), &why), "incompatible player could submit");
        CHECK(why.find("incompatible") != std::string::npos, "Mallory's reason: %s", why.c_str());
        {
            auto st = LsStatus(LA);
            int ready = 0;
            for (auto& p : st.players) if (p.paradox && p.compatible) ++ready;
            CHECK(st.players.size() == 5 && ready == 3, "status lists %zu players, %d ready", st.players.size(), ready);
            CHECK(!st.blockReason.empty(), "status shows no block reason");
        }
        CHECK(W.q.injected == injectedBefore, "refused edits reached the queue");

        // The host relaxes the rule: edits pass and still apply on every PC (Mallory included).
        Activate(LA);
        sync::Config().requireAllPeers = false;
        LsRun(W, 15);
        Activate(LB);
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(1, 4242.0), &why), "edit refused after relaxing: %s", why.c_str());
        LsRun(W, (int)W.q.delay + 2);
        CHECK(AllSame(W), "states differ after relaxed edit");
        CHECK(LM.game.treasury[1] == LA.game.treasury[1], "Mallory did not apply the lockstep edit");
        Activate(LA);
        sync::Config().requireAllPeers = true;

        // Mallory and the ghost leave the match.
        LM.mp = false;
        W.players = {LA.id, LB.id, LC.id};
        LsRun(W, 45);
        Activate(LM);
        CHECK(sync::CurrentRole() == sync::Role::Solo, "Mallory not solo after leaving the game");
        Activate(LA);
        CHECK(sync::Peers().size() == 2, "host still lists %zu peers", sync::Peers().size());
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(2, 22.0), &why), "edit refused after they left: %s", why.c_str());
        LsRun(W, (int)W.q.delay + 2);
        W.nodes.erase(std::remove(W.nodes.begin(), W.nodes.end(), &LM), W.nodes.end());
        CHECK(AllSame(W), "states differ after Mallory left");
    }

    // ---- L4. corrupt a client's country between checkpoints -> pinpointed -> repaired via lockstep
    std::printf("[L4] checkpoint mismatch, pinpoint and lockstep repair\n");
    {
        LsRunToCheckpoint(W, kEvery);
        LsStep(W);
        LC.game.treasury[7] += 1000.0;
        CHECK(!SameLs(LA, LC), "corruption had no effect");
        LsRunToCheckpoint(W, kEvery);                       // mismatch found at this checkpoint
        const uint32_t detectSlice = W.q.slice;
        LsRunToCheckpoint(W, kEvery);                       // repair executed; verified here
        LsRun(W, 3);
        Activate(LA);
        bool found = false, repaired = false;
        for (auto& d : sync::Divergences()) {
            if (d.section == "Countries" && d.entry == 7 && d.peer == LC.id) { found = true; repaired = d.repaired; CHECK(d.tick == detectSlice, "divergence slice %llu", (unsigned long long)d.tick); }
            CHECK(!(d.peer == LC.id && d.section == "Countries" && d.entry != 7), "false positive: entry %d", d.entry);
        }
        CHECK(found, "country 7 divergence not recorded");
        CHECK(repaired, "country 7 divergence not marked repaired");
        CHECK(AllSame(W), "states differ after the lockstep repair");
        auto peers = sync::Peers();
        CHECK(FindPeer(peers, LC.id) && FindPeer(peers, LC.id)->inSync, "Cat not in sync after repair");
        auto st = sync::GetStats();
        CHECK(st.mismatches >= 1 && st.repairs >= 1, "stats: mismatches %u repairs %u", st.mismatches, st.repairs);
        auto cs = LsStatus(LC);
        CHECK(cs.hostCompared && cs.inSyncWithHost, "Cat does not report 'in sync with the host'");
        CHECK(LogContains(LC, "differs from the host's"), "Cat never noticed it differed from the host");
        for (Node* n : {&LA, &LB, &LC})
            CHECK(CountEvents(*n, "Repaired 1 Countries entry from the host's game", 1) == 1, "%s: repair not logged once", n->name.c_str());
    }

    // ---- L5. map corruption in a 50k-entry section (bucket drill-down)
    std::printf("[L5] map corruption, bucketed drill-down\n");
    {
        LB.game.hexOwner[31337] = 99;
        LsRunToCheckpoint(W, kEvery);
        LsRunToCheckpoint(W, kEvery);
        LsRun(W, 3);
        Activate(LA);
        bool found = false;
        for (auto& d : sync::Divergences())
            if (d.section == "Map" && d.entry == 31337 && d.peer == LB.id && d.repaired) found = true;
        CHECK(found, "hex 31337 divergence not found/repaired");
        CHECK(LB.game.hexOwner[31337] == LA.game.hexOwner[31337], "hex not repaired");
        CHECK(AllSame(W), "states differ after map repair");
    }

    // ---- L5b. many large entries: the repair is split into several lockstep commands
    std::printf("[L5b] large repair split into several commands\n");
    {
        for (int r = 0; r < 60; ++r) LC.game.rows[(size_t)r][5] ^= 0xFF;
        const uint32_t injected = W.q.injected;
        LsRunToCheckpoint(W, kEvery);
        LsRunToCheckpoint(W, kEvery);
        LsRun(W, 3);
        CHECK(AllSame(W), "states differ after the split repair");
        CHECK(W.q.injected - injected >= 2, "repair used %u command(s)", W.q.injected - injected);
        CHECK(CountEvents(LB, "Terrain entries from the host's game", 1) >= 2, "split repair not logged as several commands");
        int open = 0;
        Activate(LA);
        for (auto& d : sync::Divergences()) if (!d.repaired) ++open;
        CHECK(open == 0, "%d divergences still open", open);
    }

    // ---- L7. garbage envelopes in the game queue are ignored identically on every PC
    std::printf("[L7] garbage lockstep commands\n");
    {
        const std::vector<size_t> applied = {LA.game.applyTicks.size(), LB.game.applyTicks.size(), LC.game.applyTicks.size()};
        const int ignoredBefore = CountEvents(LA, "Ignored");
        uint32_t seed = 777;
        for (int i = 0; i < 40; ++i) {
            std::vector<uint8_t> junk(1 + (i * 53) % 300);
            for (auto& b : junk) { seed = seed * 1103515245u + 12345u; b = (uint8_t)(seed >> 16); }
            W.q.pushRaw(std::move(junk));
        }
        auto good = Envelope(0x31454353, 1, kSetTreasury, LB.id, TreasuryPayload(4, 1.0));
        auto truncated = good; truncated.pop_back();
        auto trailing = good; trailing.push_back(0);
        W.q.pushRaw(truncated);
        W.q.pushRaw(trailing);
        W.q.pushRaw(Envelope(0x31454354, 1, kSetTreasury, LB.id, TreasuryPayload(4, 2.0)));   // bad magic
        W.q.pushRaw(Envelope(0x31454353, 2, kSetTreasury, LB.id, TreasuryPayload(4, 3.0)));   // future version
        W.q.pushRaw(Envelope(0x31454353, 1, 0x4242, LB.id, {1, 2, 3}));                       // unknown type
        W.q.pushRaw(Envelope(0x31454353, 1, 0xFFF0, LB.id, {9, 9, 9}));                       // malformed repair
        {
            wire::Writer w;   // length prefix far beyond the buffer
            w.u32(0x31454353).u8(1).u16(kSetTreasury).u64(LB.id).u32(1).u32(0x7FFFFFFF);
            W.q.pushRaw(w.raw());
        }
        W.q.pushRaw(std::vector<uint8_t>(130000, 0x53));   // larger than any game packet
        LsRun(W, 3);
        CHECK(LA.game.applyTicks.size() == applied[0] && LB.game.applyTicks.size() == applied[1] &&
              LC.game.applyTicks.size() == applied[2], "garbage applied an edit");
        CHECK(AllSame(W), "states differ after garbage");
        const auto a = EventTexts(LA, "Ignored"), b = EventTexts(LB, "Ignored"), c = EventTexts(LC, "Ignored");
        CHECK(a == b && a == c, "PCs logged the garbage differently (%zu/%zu/%zu)", a.size(), b.size(), c.size());
        CHECK((int)a.size() - ignoredBefore == 48, "ignored %d commands, expected 48", (int)a.size() - ignoredBefore);
        CHECK(LsStatus(LA).commandsIgnored == LsStatus(LC).commandsIgnored, "ignored counters differ");
        Activate(LB);
        CHECK(sync::CurrentRole() == sync::Role::Client, "garbage disturbed the session");
    }

    // ---- L8. oversize payloads are refused locally; the limit itself passes
    std::printf("[L8] oversize payload\n");
    {
        const uint32_t injected = W.q.injected;
        Activate(LC);
        std::string why;
        CHECK(!sync::Submit(kBlob, std::vector<uint8_t>(100001, 1), &why), "100001-byte edit accepted");
        CHECK(why.find("too large") != std::string::npos, "reason: %s", why.c_str());
        CHECK(W.q.injected == injected, "oversize edit reached the queue");
        CHECK(sync::Submit(kBlob, std::vector<uint8_t>(100000, 2), &why), "100000-byte edit refused: %s", why.c_str());
        CHECK(W.q.cmds.back().data.size() <= 0x1D4C0 - 0x58, "envelope %zu bytes exceeds the game's packet", W.q.cmds.back().data.size());
        LsRun(W, (int)W.q.delay + 2);
        for (Node* n : {&LA, &LB, &LC}) CHECK(n->game.blobBytes == 100000, "%s blob bytes %llu", n->name.c_str(), (unsigned long long)n->game.blobBytes);
        CHECK(AllSame(W), "states differ after the large edit");
    }

    // ---- L9. the game's sync error forces a checkpoint on every PC at the same (off-cycle) slice
    std::printf("[L9] game sync error forces a shared checkpoint\n");
    {
        Activate(LA);
        sync::Config().checkpointSlices = 1000;
        LsRun(W, 15);
        Activate(LA);   // LsRun leaves the last PC active
        const uint32_t checks = sync::GetStats().hashChecks;
        const uint32_t askBefore = CountEvents(LA, "The game reported a sync error");
        sync::ReportGameSyncError(2, 1, -1, 3, 0);
        LsRun(W, 12);
        Activate(LA);
        CHECK(sync::GetStats().hashChecks > checks, "host sync error did not trigger a comparison");
        CHECK(LogContains(LA, "Forcing a checkpoint on every PC"), "host did not log the forced checkpoint");
        const auto sa = LsStatus(LA), sb = LsStatus(LB);
        CHECK(sa.haveCheckpoint && sb.haveCheckpoint && sa.lastCheckpointSlice == sb.lastCheckpointSlice &&
              sa.lastCheckpointSlice % 1000 != 0, "forced checkpoints differ: %u vs %u", sa.lastCheckpointSlice, sb.lastCheckpointSlice);
        const uint32_t checks2 = sync::GetStats().hashChecks;
        Activate(LC);
        sync::ReportGameSyncError(1, 1, -1, 1, 0);   // a client: asks the host
        LsRun(W, 45);                                 // the host rate-limits checkpoint requests to one per 3 s
        Activate(LA);
        CHECK(sync::GetStats().hashChecks > checks2, "client sync error did not trigger a comparison");
        CHECK(CountEvents(LA, "The game reported a sync error") > (int)askBefore, "client's notice did not reach the host");
        CHECK(sync::GetStats().gameSyncErrors == 1, "host counted %u game sync errors", sync::GetStats().gameSyncErrors);
        sync::Config().checkpointSlices = kEvery;
        LsRun(W, 15);
    }

    // ---- L6. two players: a desync of the HOST is detected and repaired (the game's checker cannot)
    std::printf("[L6] host + 1 client, host-side desync\n");
    {
        static LsWorld W2;   // outlives the block: the engines' hooks point at it
        Node& H = AddLsNode(W2, 76561190000000201ull, "Hal");
        Node& K = AddLsNode(W2, 76561190000000202ull, "Kim");
        W2.players = {H.id, K.id};
        W2.host = H.id;
        Activate(H);
        sync::Config().checkpointSlices = kEvery;
        LsRun(W2, 40);
        Activate(K);
        CHECK(sync::CurrentRole() == sync::Role::Client && sync::HostId() == H.id, "Kim does not follow Hal");
        H.game.treasury[5] = -1.0;   // the host itself drifts
        LsRunToCheckpoint(W2, kEvery);
        LsRunToCheckpoint(W2, kEvery);
        LsRun(W2, 3);
        Activate(H);
        bool found = false;
        for (auto& d : sync::Divergences())
            if (d.section == "Countries" && d.entry == 5 && d.peer == K.id && d.repaired) found = true;
        CHECK(found, "host-side divergence not detected/repaired");
        CHECK(SameLs(H, K), "Hal and Kim differ after repair");
        CHECK(LogContains(K, "differs from the host's"), "Kim never saw the difference");
        auto ks = LsStatus(K);
        CHECK(ks.hostCompared && ks.inSyncWithHost, "Kim not in sync with the host at the end");
        for (Node* n : {&H, &K}) { Activate(*n); n->mp = false; }
        LsRun(W2, 2);
    }

    // ---- L18. the host's Paradox state snapshot replaces every PC's copy at the same slice
    std::printf("[L18] lockstep: Paradox state snapshot\n");
    {
        mods::ModState s = SampleState(false);
        s.global.policy.clientCategories = edits::kCatCountries;
        s.global.policy.flags = 0;
        const std::vector<uint8_t> blob = mods::Serialize(s);
        Activate(LA);
        std::string why;
        CHECK(sync::Submit(kModSnapshot, SnapshotPayload(s), &why), "host snapshot refused: %s", why.c_str());
        LsRun(W, (int)W.q.delay + 2);
        for (Node* n : {&LA, &LB, &LC}) CHECK(mods::Serialize(n->mods) == blob, "%s did not adopt the snapshot", n->name.c_str());

        mods::ModState rogue;   // a client may not replace the state
        rogue.global.policy.clientCategories = edits::kCatAll;
        rogue.global.policy.flags = mods::kPolicyClientsAnyCountry;
        Activate(LB);
        CHECK(sync::Submit(kModSnapshot, SnapshotPayload(rogue), &why), "client snapshot not queued: %s", why.c_str());
        LsRun(W, (int)W.q.delay + 2);
        for (Node* n : {&LA, &LB, &LC}) CHECK(mods::Serialize(n->mods) == blob, "%s took a client's snapshot", n->name.c_str());
        CHECK(AllSame(W), "game states differ after the snapshots");
    }

    // ---- L19. apply-side permission uses the command's source region and the replicated policy
    std::printf("[L19] lockstep: apply-side permission\n");
    {
        for (Node* n : {&LA, &LB, &LC}) n->guarded.clear();
        std::string why;
        auto submit = [&](Node& from, edits::Rule rule, uint32_t cat, uint16_t target) {
            Activate(from);
            CHECK(sync::Submit(kGuarded, GuardedPayload(rule, cat, target), &why), "%s: guarded edit not queued: %s", from.name.c_str(),
                  why.c_str());
            LsRun(W, (int)W.q.delay + 2);
        };
        submit(LB, edits::Rule::Own, edits::kCatCountries, 4);    // Ben's own country: allowed
        submit(LB, edits::Rule::Own, edits::kCatCountries, 9);    // Cat's country: refused
        submit(LC, edits::Rule::Own, edits::kCatMilitary, 9);     // category not allowed by the policy (L18)
        submit(LC, edits::Rule::Host, edits::kCatCountries, 9);   // host only
        submit(LA, edits::Rule::Host, edits::kCatModifiers, 4);   // the host: allowed
        const std::vector<std::string> want = {"allow src 4", "not your country src 4", "category off src 9", "host only src 9",
                                               "allow src 1"};
        for (Node* n : {&LA, &LB, &LC}) {
            CHECK(n->guarded == want, "%s reached different verdicts (%zu results)", n->name.c_str(), n->guarded.size());
        }
        Activate(LA);
        CHECK(CountEvents(LA, "not your country") >= 1, "the refusal is not in the host's session log");
        CHECK(AllSame(W), "game states differ after guarded edits");
    }

    // ---- L10. the game's host changes: roles follow
    std::printf("[L10] host migration\n");
    {
        W.host = LB.id;
        LsRun(W, 40);
        Activate(LB);
        CHECK(sync::CurrentRole() == sync::Role::Host, "Ben did not become host");
        for (Node* n : {&LA, &LC}) {
            Activate(*n);
            CHECK(sync::CurrentRole() == sync::Role::Client && sync::HostId() == LB.id, "%s does not follow Ben", n->name.c_str());
        }
        Activate(LA);
        std::string why;
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(9, 999.0), &why), "edit after migration refused: %s", why.c_str());
        LsRun(W, (int)W.q.delay + 2);
        CHECK(AllSame(W) && LC.game.treasury[9] == LA.game.treasury[9], "states differ after migration edit");
        CHECK(!sync::Host() && !sync::Join(LC.id), "manual Host/Join allowed in lockstep");
    }

    // ---- L13. a save is loaded mid-match (the slice goes backwards): the watchdog follows the new timeline
    std::printf("[L13] save loaded: slice goes backwards\n");
    {
        // Ben hosts now (with his own saved rules: set the test's checkpoint interval). First a repaired
        // divergence (leaves repairedAtSlice_ behind), then a stale report.
        Activate(LB);
        sync::Config().checkpointSlices = kEvery;
        LsRun(W, 15);
        LC.game.treasury[11] += 77.0;
        LsRunToCheckpoint(W, kEvery);
        LsRunToCheckpoint(W, kEvery);
        LsRun(W, 3);
        CHECK(AllSame(W), "pre-reload repair failed");
        const uint32_t before = W.q.slice;
        const uint32_t future = (before / kEvery + 3) * kEvery;   // the host has not simulated it yet
        Activate(LB);
        {
            wire::Writer w(wire::Type::HashReport, sync::SessionId());
            w.u32(future).u64(future).u16(1).str("Countries").u32(40).u64(0x1234);
            g_bus.inject(LC.id, LB.id, w.finish());
        }
        LsRun(W, 1);   // pending on the host: its own checkpoint of 'future' does not exist yet
        Activate(LB);
        const size_t divsBefore = sync::Divergences().size();

        W.q.slice = before - 300;   // every PC loads the same earlier save
        W.q.cmds.clear();           // the game drops its pending command queue on load
        const uint32_t reload = W.q.slice;
        LsRun(W, 4 * (int)kEvery);
        {
            auto st = LsStatus(LB);
            bool compared = false;
            for (auto& p : st.players)
                if (p.id == LC.id) compared = p.compared && p.lastComparedSlice > reload && p.lastComparedSlice <= W.q.slice;
            CHECK(compared, "host did not compare Cat's checkpoints of the reloaded game");
            auto cs = LsStatus(LC);
            CHECK(cs.hostCompared && cs.hostComparedSlice > reload && cs.hostComparedSlice <= W.q.slice,
                  "Cat did not compare with the host after the reload (slice %u)", cs.hostComparedSlice);
        }
        // The same entry diverges again in the new timeline: it must be repaired (not hidden by the old repair).
        LC.game.treasury[11] -= 5.0;
        LsRunToCheckpoint(W, kEvery);
        LsRunToCheckpoint(W, kEvery);
        LsRun(W, 3);
        CHECK(AllSame(W), "divergence after the reload was not repaired");
        // Run past the stale report's slice: it must not be compared with the new game's checkpoint.
        while (W.q.slice < future + kEvery) LsStep(W);
        Activate(LB);
        CHECK(CountEvents(LB, "Desync at slice " + std::to_string(future)) == 0, "stale pre-reload report compared");
        int bogus = 0;
        for (auto& d : sync::Divergences()) if (d.tick == future) ++bogus;
        CHECK(bogus == 0, "%d false divergences from the stale report", bogus);
        CHECK(sync::Divergences().size() <= divsBefore + 1, "unexpected divergences after the reload");
        CHECK(AllSame(W), "states differ after the reload");
    }

    // ---- L14. a client without a completed handshake never submits, whatever the host's last rules were
    std::printf("[L14] client without the host's handshake\n");
    {
        Activate(LB);
        sync::Config().requireAllPeers = false;
        sync::Config().allowClientEdits = false;
        LsRun(W, 15);
        std::string why;
        Activate(LA);
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(1, 3.0), &why), "client edit accepted although the host disabled them");
        g_bus.cut.insert(LB.id);   // the host's Paradox goes silent
        LsRun(W, 130);
        const uint32_t injected = W.q.injected;
        Activate(LA);
        CHECK(!sync::Submit(kSetTreasury, TreasuryPayload(1, 3.0), &why), "client edit accepted without the host's handshake");
        CHECK(why.find("the host") != std::string::npos, "reason: %s", why.c_str());
        CHECK(W.q.injected == injected, "edit reached the queue");
        g_bus.cut.erase(LB.id);
        Activate(LB);
        sync::Config().requireAllPeers = true;
        sync::Config().allowClientEdits = true;
        LsRun(W, 80);
        CHECK(LsStatus(LA).blockReason.empty(), "Ann still blocked after reconnecting: %s", LsStatus(LA).blockReason.c_str());
        CHECK(LsStatus(LB).blockReason.empty(), "Ben still blocked after reconnecting: %s", LsStatus(LB).blockReason.c_str());
        Activate(LA);
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(1, 3.0), &why), "edit refused after reconnecting: %s", why.c_str());
        LsRun(W, (int)W.q.delay + 2);
        CHECK(AllSame(W) && LA.game.treasury[1] == LC.game.treasury[1], "states differ after reconnect edit");
    }

    // ---- L15. a repair command with a negative entry index is rejected as malformed on every PC
    std::printf("[L15] repair with a negative entry\n");
    {
        const int bad[3] = {CountEvents(LA, "Ignored a malformed repair"), CountEvents(LB, "Ignored a malformed repair"),
                            CountEvents(LC, "Ignored a malformed repair")};
        wire::Writer p;
        p.str("Countries").u32(1).i32(-1).blob(std::vector<uint8_t>(8, 0));
        W.q.pushRaw(Envelope(0x31454353, 1, 0xFFF0, LB.id, p.raw()));
        LsRun(W, 3);
        int i = 0;
        for (Node* n : {&LA, &LB, &LC})
            CHECK(CountEvents(*n, "Ignored a malformed repair") == bad[i++] + 1, "%s did not reject the negative entry", n->name.c_str());
        CHECK(AllSame(W), "states differ after the bad repair");
    }

    // ---- L16. a persistent difference at a short checkpoint interval: one drill-down at a time
    std::printf("[L16] drill-down requests are not repeated while one is outstanding\n");
    {
        Activate(LB);
        sync::Config().checkpointSlices = 2;
        sync::Config().autoRepair = false;
        sync::Config().pauseOnDesync = false;
        LsRun(W, 15);
        int details = 0;
        const uint64_t host = LB.id, cat = LC.id;
        g_bus.drop = [&](uint64_t from, uint64_t to, const uint8_t* d, size_t n) {
            if (n < sizeof(wire::Header)) return false;
            if (from == host && to == cat && d[6] == (uint8_t)wire::Type::HashDetail) ++details;
            return from == cat && to == host && d[6] == (uint8_t)wire::Type::HashDetailReply;   // never answered
        };
        LC.game.treasury[13] += 5.0;
        LsRun(W, 60);   // 30 mismatching checkpoints within the 10 s detail timeout
        g_bus.drop = nullptr;
        CHECK(details >= 1 && details <= 2, "host sent %d detail requests for one outstanding difference", details);
        Activate(LB);
        sync::Config().checkpointSlices = kEvery;
        sync::Config().autoRepair = true;
        sync::Config().pauseOnDesync = true;
        LsRun(W, 120);   // the outstanding request times out, the next checkpoint drills and repairs
        CHECK(AllSame(W), "difference not repaired after the drill-down resumed");
        CHECK(LA.game.pauseCalls + LB.game.pauseCalls + LC.game.pauseCalls == 0, "the game was paused");
    }

    // ---- L11. the game leaves multiplayer: back to solo, edits apply directly again
    std::printf("[L11] leaving multiplayer\n");
    {
        for (Node* n : W.nodes) n->mp = false;
        LsRun(W, 2);
        for (Node* n : {&LA, &LB, &LC}) {
            Activate(*n);
            CHECK(sync::CurrentRole() == sync::Role::Solo, "%s not solo", n->name.c_str());
            CHECK(!LsStatus(*n).active, "%s still in lockstep", n->name.c_str());
        }
        Activate(LA);
        std::string why;
        CHECK(sync::Submit(kSetTreasury, TreasuryPayload(2, 2.5), &why), "single-player edit refused: %s", why.c_str());
        sync::Update();
        CHECK(LA.game.treasury[2] == 2.5, "single-player edit not applied directly");
    }

    // ---- L12. settings persistence
    std::printf("[L12] settings persistence\n");
    {
        Activate(LA);
        sync::Config().checkpointSlices = 123;
        sync::Config().mode = sync::ApplyMode::Lockstep;
        sync::SaveSettings();
        sync::Config().checkpointSlices = 7;
        sync::LoadSettings();
        CHECK(sync::Config().checkpointSlices == 123, "checkpoint_slices not persisted (%u)", sync::Config().checkpointSlices);
        CHECK(sync::Config().mode == sync::ApplyMode::Lockstep, "mode not persisted");
        CHECK(cfg::GetInt("sync.mode", -1) == 2, "sync.mode stored as %d", cfg::GetInt("sync.mode", -1));
        cfg::SetInt("sync.mode_rev", 1);
        cfg::SetInt("sync.mode", 0);   // the old default (Safe) is upgraded once
        sync::LoadSettings();
        CHECK(sync::Config().mode == sync::ApplyMode::Lockstep, "old default not upgraded");
        sync::Config().mode = sync::ApplyMode::Safe;
        sync::SaveSettings();
        sync::LoadSettings();
        CHECK(sync::Config().mode == sync::ApplyMode::Safe, "explicit Safe not kept");
        sync::Config().mode = sync::ApplyMode::Lockstep;
        sync::SaveSettings();
    }
    // ---- L17. PreTick runs on the SIM thread with the game's sim lock held. While Update() holds the
    // engine lock and waits for the sim lock (game::act::* edits take it), PreTick must not block on the
    // engine lock (AB-BA deadlock that froze the game). Probed in single player and as a barrier host.
    std::printf("[L17] PreTick never blocks the sim thread on the engine lock\n");
    {
        static std::timed_mutex simLock;      // stands in for the game's sim lock
        static std::atomic<bool> armed{false};
        static std::atomic<int> phase{0};
        static std::atomic<bool> gotSimLock{false};
        Activate(LA);
        sync::GameHooks h;
        h.inGame = [] { return true; };
        h.tick = [] { return (uint64_t)0; };
        h.paused = [] { return false; };
        h.setPaused = [](bool) {};
        h.injectCommand = [](const void*, uint32_t) { return false; };   // makes Update() ask gameIsMultiplayer
        h.gameIsMultiplayer = [] {
            // Called by Update() with the engine lock held: behave like an edit that needs the sim lock.
            if (!armed.exchange(false)) return false;
            phase = 1;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (phase.load() < 2 && std::chrono::steady_clock::now() < until) std::this_thread::yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(30));   // the sim thread is inside PreTick now
            if (simLock.try_lock_for(std::chrono::milliseconds(1500))) { gotSimLock = true; simLock.unlock(); }
            return false;
        };
        sync::SetGameHooks(h);
        det::Engine* eng = LA.engine;
        auto probe = [&](const char* what) {
            gotSimLock = false;
            phase = 0;
            armed = true;
            std::thread sim([eng] {
                det::SetCurrentEngineForTests(eng);
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (phase.load() < 1 && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                std::lock_guard<std::timed_mutex> lk(simLock);
                phase = 2;
                sync::PreTick();
                phase = 3;
            });
            sync::Update();
            sim.join();
            Activate(LA);
            CHECK(gotSimLock.load(), "%s: PreTick held the sim thread while Update waited for the sim lock", what);
        };
        CHECK(sync::CurrentRole() == sync::Role::Solo, "Ann is not in single player");
        probe("single player");
        CHECK(sync::Host(), "Ann could not host a barrier session");
        sync::Update();
        probe("barrier host");
        sync::Leave();
    }
    if (g_failures) { DumpLog(LA); DumpLog(LB); DumpLog(LC); }

    (void)fallbackFailures;
    RunPermissionAndModStateTests();
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    for (auto& n : g_nodes) det::DestroyEngineForTests(n->engine);
    return g_failures ? 1 : 0;
}
