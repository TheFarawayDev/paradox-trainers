// Paradox RE test target.
//
// A small stand-in for a game: it keeps "game values" on the heap, reachable only through pointer
// chains that start at static globals, so every Paradox RE feature (value scan, pointer paths,
// access tracing, signatures, update re-finding) can be tested against known ground truth without
// touching a real game.
//
//   target.exe <truth.json>
//
// On start it allocates its data (heap layout randomised per run), writes the ground truth to
// <truth.json>, prints "ready <pid>" and then reads one command per line from stdin. Every command
// answers with exactly one line starting with "ok" or "err":
//
//   ping                  ok pong
//   get <name>            ok <value>
//   set <name> <value>    ok <value>              (written by ApplySet)
//   add <name> <delta>    ok <new value>          (written by ApplyAdd)
//   tick [n]              ok <world ticks>        runs SimTick n times (default 1)
//   auto <ms>             ok                      background thread runs SimTick every ms (0 stops)
//   realloc               ok <truth.json>         moves the country array and the inventory to new
//                                                  heap blocks (chains stay valid, addresses change)
//                                                  and rewrites the truth file
//   dump                  ok <truth.json>         rewrites the truth file
//   session start [depth] ok <wallet address>     the game thread enters the play function 'depth'
//                                                  calls deep (default 0); see "stack session" below
//   session stop          ok                      the play function returns; its stack is overwritten
//   session scrub         ok                      overwrites the unused stack of the game thread again
//   wallet                ok <money> <gems> <ticks> <address>   the wallet of the running session, as
//                                                  the game thread last saw it (address 0: no session)
//   wallet earn <x>       ok                      the session adds x to the money on every tick (default 0)
//   quit                  ok bye                  exits with code 0 (EOF on stdin also exits)
//
// Value names: treasury approval population tech flags (player country), ticks turn (world),
// gold health score ammo morale (player inventory). See the truth file for types, addresses and
// pointer chains (Cheat Engine semantics: p = [module + base_rva]; p = [p + off] for every offset but
// the last; address = p + last offset).
//
// SimTick, per call:  world.ticks += 1; world.turn += 1;
//   every country: treasury += 25.0; population += 3; approval += 0.5f while < 100;
//                  flags bit0 = (tech >= 10)          (tech is read only)
//   player inventory: gold += 1; score += gold; ammo -= 1 while > 0   (health, morale read only:
//                  morale = clamp(health / 10))
//
// Stack session (for capture signatures): while a session runs, the game thread sits in
// PlaySession(), whose local variable 'wallet' (struct Wallet) holds the money. No global and no
// heap block points to the wallet; the only way to find it is the pointer that WalletTick(Wallet*)
// receives in rcx on every tick (every 2 ms). 'session stop' ends the play function, after which
// the game thread fills the stack the session used with 0xEE bytes, so a write through a stale
// wallet pointer shows. A new session at another depth puts the wallet at another address.
//
// Build variants (TARGET_VARIANT, see build.bat): variant 2 changes struct layouts and code
// placement like a game update would, for testing signature re-finding.
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef TARGET_VARIANT
#define TARGET_VARIANT 1
#endif

// ------------------------------------------------------------------ game structures
struct Country {
    char     name[24];
#if TARGET_VARIANT >= 2
    uint64_t updateField;   // variant 2: new field shifts every offset below
#endif
    double   treasury;
    float    approval;
    int32_t  population;
    int16_t  tech;
    uint8_t  flags;
    uint8_t  reserved[5];
    Country* ally;
};

struct World {
    uint32_t magic;
    int32_t  countryCount;
    uint64_t ticks;
#if TARGET_VARIANT >= 2
    uint64_t updateField[2];
#endif
    Country* countries;
    uint32_t turn;
    uint32_t reserved;
};

struct Game {
    uint64_t magic;
    World*   world;
    int32_t  playerIndex;
    int32_t  reserved;
};

struct Inventory {
    uint32_t magic;
#if TARGET_VARIANT >= 2
    uint32_t updateField;
#endif
    int32_t  gold;
    float    health;
    int64_t  score;
    uint16_t ammo;
    int8_t   morale;
    uint8_t  reserved[5];
};

struct Player {
    uint64_t   magic;
    char       name[32];
    Inventory* inventory;
};

struct Session {
    uint64_t magic;
    uint64_t sessionId;
    uint64_t reserved;
    Player*  player;
};

// Static roots (the only stable pointers, like a game's globals).
Game*    g_game    = nullptr;
Session* g_session = nullptr;

static std::mutex  g_lock;
static std::string g_truthPath;
static std::vector<void*> g_noise;   // random heap blocks that make addresses differ per run
static std::atomic<int>   g_autoMs{0};

static const int kCountryCount = 8;
static const int kPlayerIndex  = 2;

// ------------------------------------------------------------------ value table
enum class VT { I8, U8, I16, U16, I32, U32, I64, U64, F32, F64 };

static const char* VtName(VT t)
{
    static const char* names[] = {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64"};
    return names[static_cast<int>(t)];
}

struct ValueRef {
    const char* name;
    VT          type;
    void*       ptr;
    int         root;            // 0 = g_game, 1 = g_session
    uintptr_t   offsets[4];      // CE-style chain offsets from the root global
    int         nOffsets;
};

static Country& PlayerCountry() { return g_game->world->countries[g_game->playerIndex]; }
static Inventory& PlayerInventory() { return *g_session->player->inventory; }

// Builds the table fresh each time (addresses change after 'realloc'). Caller holds g_lock.
static std::vector<ValueRef> Values()
{
    Country& c = PlayerCountry();
    Inventory& inv = PlayerInventory();
    const uintptr_t cBase = static_cast<uintptr_t>(g_game->playerIndex) * sizeof(Country);
    const uintptr_t offWorld = offsetof(Game, world), offCountries = offsetof(World, countries);
    const uintptr_t offPlayer = offsetof(Session, player), offInv = offsetof(Player, inventory);
    std::vector<ValueRef> v = {
        {"treasury",   VT::F64, &c.treasury,          0, {offWorld, offCountries, cBase + offsetof(Country, treasury)}, 3},
        {"approval",   VT::F32, &c.approval,          0, {offWorld, offCountries, cBase + offsetof(Country, approval)}, 3},
        {"population", VT::I32, &c.population,        0, {offWorld, offCountries, cBase + offsetof(Country, population)}, 3},
        {"tech",       VT::I16, &c.tech,              0, {offWorld, offCountries, cBase + offsetof(Country, tech)}, 3},
        {"flags",      VT::U8,  &c.flags,             0, {offWorld, offCountries, cBase + offsetof(Country, flags)}, 3},
        {"ticks",      VT::U64, &g_game->world->ticks, 0, {offWorld, offsetof(World, ticks)}, 2},
        {"turn",       VT::U32, &g_game->world->turn,  0, {offWorld, offsetof(World, turn)}, 2},
        {"gold",       VT::I32, &inv.gold,            1, {offPlayer, offInv, offsetof(Inventory, gold)}, 3},
        {"health",     VT::F32, &inv.health,          1, {offPlayer, offInv, offsetof(Inventory, health)}, 3},
        {"score",      VT::I64, &inv.score,           1, {offPlayer, offInv, offsetof(Inventory, score)}, 3},
        {"ammo",       VT::U16, &inv.ammo,            1, {offPlayer, offInv, offsetof(Inventory, ammo)}, 3},
        {"morale",     VT::I8,  &inv.morale,          1, {offPlayer, offInv, offsetof(Inventory, morale)}, 3},
    };
    return v;
}

static bool FindValue(const char* name, ValueRef& out)
{
    for (const ValueRef& r : Values())
        if (std::strcmp(r.name, name) == 0) { out = r; return true; }
    return false;
}

static std::string FormatValue(const ValueRef& r)
{
    char buf[64];
    switch (r.type) {
    case VT::I8:  std::snprintf(buf, sizeof buf, "%d", *static_cast<int8_t*>(r.ptr)); break;
    case VT::U8:  std::snprintf(buf, sizeof buf, "%u", *static_cast<uint8_t*>(r.ptr)); break;
    case VT::I16: std::snprintf(buf, sizeof buf, "%d", *static_cast<int16_t*>(r.ptr)); break;
    case VT::U16: std::snprintf(buf, sizeof buf, "%u", *static_cast<uint16_t*>(r.ptr)); break;
    case VT::I32: std::snprintf(buf, sizeof buf, "%d", *static_cast<int32_t*>(r.ptr)); break;
    case VT::U32: std::snprintf(buf, sizeof buf, "%u", *static_cast<uint32_t*>(r.ptr)); break;
    case VT::I64: std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(*static_cast<int64_t*>(r.ptr))); break;
    case VT::U64: std::snprintf(buf, sizeof buf, "%llu", static_cast<unsigned long long>(*static_cast<uint64_t*>(r.ptr))); break;
    case VT::F32: std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(*static_cast<float*>(r.ptr))); break;
    case VT::F64: std::snprintf(buf, sizeof buf, "%.17g", *static_cast<double*>(r.ptr)); break;
    }
    return buf;
}

// ------------------------------------------------------------------ code that touches the values
// noinline + distinct functions so access tracing and signature tests have stable code to find.
#if TARGET_VARIANT >= 2
__declspec(noinline) int UpdatePadding(int x)   // variant 2: extra code shifts later functions
{
    volatile int acc = x;
    for (int i = 0; i < 7; ++i) acc = acc * 31 + i;
    return acc;
}
#endif

__declspec(noinline) void SimTick()
{
    Game* g = g_game;
    World* w = g->world;
    w->ticks += 1;
    w->turn += 1;
    for (int i = 0; i < w->countryCount; ++i) {
        Country& c = w->countries[i];
        c.treasury += 25.0;
        c.population += 3;
        if (c.approval < 100.0f) c.approval += 0.5f;
        c.flags = static_cast<uint8_t>((c.flags & ~1u) | (c.tech >= 10 ? 1u : 0u));
    }
    Inventory* inv = g_session->player->inventory;
    inv->gold += 1;
    inv->score += inv->gold;
    if (inv->ammo > 0) inv->ammo -= 1;
    int m = static_cast<int>(inv->health / 10.0f);
    inv->morale = static_cast<int8_t>(m < -128 ? -128 : (m > 127 ? 127 : m));
#if TARGET_VARIANT >= 2
    w->updateField[0] = static_cast<uint64_t>(UpdatePadding(static_cast<int>(w->ticks)));
#endif
}

__declspec(noinline) bool ApplySet(const ValueRef& r, const char* text)
{
    char* end = nullptr;
    switch (r.type) {
    case VT::F32: { float v = std::strtof(text, &end); if (end == text) return false; *static_cast<float*>(r.ptr) = v; break; }
    case VT::F64: { double v = std::strtod(text, &end); if (end == text) return false; *static_cast<double*>(r.ptr) = v; break; }
    case VT::U64: { unsigned long long v = std::strtoull(text, &end, 0); if (end == text) return false; *static_cast<uint64_t*>(r.ptr) = v; break; }
    default: {
        long long v = std::strtoll(text, &end, 0);
        if (end == text) return false;
        switch (r.type) {
        case VT::I8:  *static_cast<int8_t*>(r.ptr) = static_cast<int8_t>(v); break;
        case VT::U8:  *static_cast<uint8_t*>(r.ptr) = static_cast<uint8_t>(v); break;
        case VT::I16: *static_cast<int16_t*>(r.ptr) = static_cast<int16_t>(v); break;
        case VT::U16: *static_cast<uint16_t*>(r.ptr) = static_cast<uint16_t>(v); break;
        case VT::I32: *static_cast<int32_t*>(r.ptr) = static_cast<int32_t>(v); break;
        case VT::U32: *static_cast<uint32_t*>(r.ptr) = static_cast<uint32_t>(v); break;
        case VT::I64: *static_cast<int64_t*>(r.ptr) = static_cast<int64_t>(v); break;
        default: return false;
        }
    }
    }
    return true;
}

__declspec(noinline) bool ApplyAdd(const ValueRef& r, const char* text)
{
    char* end = nullptr;
    if (r.type == VT::F32 || r.type == VT::F64) {
        double d = std::strtod(text, &end);
        if (end == text) return false;
        if (r.type == VT::F32) *static_cast<float*>(r.ptr) += static_cast<float>(d);
        else *static_cast<double*>(r.ptr) += d;
        return true;
    }
    long long d = std::strtoll(text, &end, 0);
    if (end == text) return false;
    switch (r.type) {
    case VT::I8:  *static_cast<int8_t*>(r.ptr) = static_cast<int8_t>(*static_cast<int8_t*>(r.ptr) + d); break;
    case VT::U8:  *static_cast<uint8_t*>(r.ptr) = static_cast<uint8_t>(*static_cast<uint8_t*>(r.ptr) + d); break;
    case VT::I16: *static_cast<int16_t*>(r.ptr) = static_cast<int16_t>(*static_cast<int16_t*>(r.ptr) + d); break;
    case VT::U16: *static_cast<uint16_t*>(r.ptr) = static_cast<uint16_t>(*static_cast<uint16_t*>(r.ptr) + d); break;
    case VT::I32: *static_cast<int32_t*>(r.ptr) = static_cast<int32_t>(*static_cast<int32_t*>(r.ptr) + d); break;
    case VT::U32: *static_cast<uint32_t*>(r.ptr) = static_cast<uint32_t>(*static_cast<uint32_t*>(r.ptr) + d); break;
    case VT::I64: *static_cast<int64_t*>(r.ptr) += d; break;
    case VT::U64: *static_cast<uint64_t*>(r.ptr) += static_cast<uint64_t>(d); break;
    default: return false;
    }
    return true;
}

// ------------------------------------------------------------------ stack session
struct Wallet {
    uint64_t magic;       // +0x00
    char     owner[40];   // +0x08
    uint64_t ticks;       // +0x30
    double   money;       // +0x38
    int64_t  gems;        // +0x40
    double   lastSeen;    // +0x48
};

static std::atomic<int>      g_playWanted{0};      // 0 = stay in the menu, n = play at depth n - 1
static std::atomic<int>      g_playing{0};         // 1 while PlaySession runs
static std::atomic<int>      g_scrubWanted{0};
static std::atomic<uint64_t> g_scrubs{0};          // scrubs done
static std::atomic<uint64_t> g_walletWhere{0};     // wallet address XOR kWhereKey: not a pointer to it
static std::atomic<uint64_t> g_walletTicks{0};
static std::atomic<double>   g_walletMoney{0.0};
static std::atomic<int64_t>  g_walletGems{0};
static std::atomic<double>   g_walletEarn{0.0};
static const uint64_t kWhereKey = 0xA5C3F00D5EEDBEEFull;

// The capture site: called on every tick with the wallet in rcx.
__declspec(noinline) double WalletTick(Wallet* w)
{
    w->ticks += 1;
    w->lastSeen = w->money;
    return w->money;
}

__declspec(noinline) static void PlaySession()
{
    Wallet wallet{};
    wallet.magic = 0x2154454C4C4157ull;   // "WALLET!"
    std::snprintf(wallet.owner, sizeof wallet.owner, "%s", "Commander");
    wallet.money = 1000.0;
    wallet.gems = 50;
    g_walletWhere.store(reinterpret_cast<uint64_t>(&wallet) ^ kWhereKey);
    g_playing.store(1);
    while (g_playWanted.load() > 0) {
        const double seen = WalletTick(&wallet);
        const double earn = g_walletEarn.load();
        if (earn != 0.0) wallet.money += earn;
        g_walletMoney.store(earn != 0.0 ? wallet.money : seen);
        g_walletGems.store(wallet.gems);
        g_walletTicks.store(wallet.ticks);
        Sleep(2);
    }
    g_walletWhere.store(0);
    std::memset(&wallet, 0, sizeof wallet);
}

// Calls PlaySession 'depth' frames further down the stack (each frame is about 1 KB).
__declspec(noinline) static int PlayAtDepth(int depth)
{
    volatile char frame[1024];
    frame[0] = static_cast<char>(depth);
    if (depth > 0) PlayAtDepth(depth - 1);
    else PlaySession();
    return frame[0];   // keeps the frame, and the call above from becoming a jump
}

// Overwrites the stack below the menu loop, where a session's frames were.
__declspec(noinline) static int ScrubStack()
{
    volatile unsigned char block[256 * 1024];
    for (size_t i = 0; i < sizeof block; ++i) block[i] = 0xEE;
    return block[sizeof block / 2];
}

static void GameThread()
{
    for (;;) {
        const int want = g_playWanted.load();
        if (want > 0) {
            PlayAtDepth(want - 1);
            g_scrubWanted.store(1);
        }
        if (g_scrubWanted.exchange(0)) {
            ScrubStack();
            g_playing.store(0);
            g_scrubs.fetch_add(1);
        }
        Sleep(2);
    }
}

static bool WaitUntil(bool (*done)(uint64_t), uint64_t arg)
{
    for (int i = 0; i < 2500; ++i) {
        if (done(arg)) return true;
        Sleep(2);
    }
    return false;
}

// ------------------------------------------------------------------ setup
static uint64_t g_rng = 0;
static uint32_t Rand()
{
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
    return static_cast<uint32_t>(g_rng);
}

static void Noise()
{
    const int n = 1 + static_cast<int>(Rand() % 24);
    for (int i = 0; i < n; ++i) {
        void* p = std::malloc(16 + Rand() % 4096);
        if (p) std::memset(p, 0, 16);
        g_noise.push_back(p);
    }
}

static Country* NewCountries(const Country* copyFrom)
{
    Noise();
    Country* cs = static_cast<Country*>(std::calloc(kCountryCount, sizeof(Country)));
    if (!cs) std::abort();
    if (copyFrom) {
        std::memcpy(cs, copyFrom, kCountryCount * sizeof(Country));
    } else {
        static const char* names[kCountryCount] = {"Arcadia", "Borduria", "Carpania", "Dorvalia",
                                                   "Elbonia", "Freedonia", "Genovia", "Hyrkania"};
        for (int i = 0; i < kCountryCount; ++i) {
            Country& c = cs[i];
            std::snprintf(c.name, sizeof c.name, "%s", names[i]);
            c.treasury = 5000.0 + 1000.0 * i;
            c.approval = 40.0f + 2.5f * i;
            c.population = 1000000 + 250000 * i;
            c.tech = static_cast<int16_t>(3 + i);
            c.flags = static_cast<uint8_t>(0x10 + i);
        }
        // the player country gets distinctive values
        Country& p = cs[kPlayerIndex];
        p.treasury = 12345.5;
        p.approval = 61.25f;
        p.population = 4812345;
        p.tech = 7;
        p.flags = 0x42;
    }
    for (int i = 0; i < kCountryCount; ++i) cs[i].ally = &cs[(i + 1) % kCountryCount];
    return cs;
}

static Inventory* NewInventory(const Inventory* copyFrom)
{
    Noise();
    Inventory* inv = static_cast<Inventory*>(std::calloc(1, sizeof(Inventory)));
    if (!inv) std::abort();
    if (copyFrom) {
        *inv = *copyFrom;
    } else {
        inv->magic = 0x564E4921;   // "!INV"
        inv->gold = 777;
        inv->health = 87.5f;
        inv->score = 9000000001LL;
        inv->ammo = 321;
        inv->morale = -5;
    }
    return inv;
}

static void Setup()
{
    g_rng = (GetTickCount64() * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(GetCurrentProcessId()) << 20) ^ 0xA5A5;
    if (!g_rng) g_rng = 1;
    Noise();
    World* w = static_cast<World*>(std::calloc(1, sizeof(World)));
    Noise();
    Game* g = static_cast<Game*>(std::calloc(1, sizeof(Game)));
    if (!w || !g) std::abort();
    w->magic = 0x444C5257;   // "WRLD"
    w->countryCount = kCountryCount;
    w->ticks = 0;
    w->turn = 1;
    w->countries = NewCountries(nullptr);
    g->magic = 0x454D4147;   // "GAME"
    g->world = w;
    g->playerIndex = kPlayerIndex;

    Noise();
    Session* s = static_cast<Session*>(std::calloc(1, sizeof(Session)));
    Noise();
    Player* p = static_cast<Player*>(std::calloc(1, sizeof(Player)));
    if (!s || !p) std::abort();
    s->magic = 0x4E4F4953;   // "SION"
    s->sessionId = g_rng;
    p->magic = 0x52594C50;   // "PLYR"
    std::snprintf(p->name, sizeof p->name, "%s", "Commander");
    p->inventory = NewInventory(nullptr);
    s->player = p;

    g_game = g;
    g_session = s;
}

static void Realloc()
{
    World* w = g_game->world;
    Country* oldC = w->countries;
    w->countries = NewCountries(oldC);
    std::memset(oldC, 0xDD, kCountryCount * sizeof(Country));   // stale copies must not match scans
    std::free(oldC);
    Player* p = g_session->player;
    Inventory* oldI = p->inventory;
    p->inventory = NewInventory(oldI);
    std::memset(oldI, 0xDD, sizeof(Inventory));
    std::free(oldI);
}

// ------------------------------------------------------------------ ground truth
static bool WriteTruth()
{
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    const wchar_t* slash = wcsrchr(exePath, L'\\');
    char modName[MAX_PATH] = {};
    WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : exePath, -1, modName, sizeof modName, nullptr, nullptr);

    const std::string tmp = g_truthPath + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const auto rva = [base](const void* p) { return static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p) - base); };
    const auto addr = [](const void* p) { return static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)); };

    std::fprintf(f, "{\n");
    std::fprintf(f, "  \"pid\": %lu,\n", GetCurrentProcessId());
    std::fprintf(f, "  \"variant\": %d,\n", TARGET_VARIANT);
    std::fprintf(f, "  \"module\": \"%s\",\n", modName);
    std::fprintf(f, "  \"module_base\": %llu,\n", static_cast<unsigned long long>(base));
    std::fprintf(f, "  \"module_size\": %lu,\n", nt->OptionalHeader.SizeOfImage);
    std::fprintf(f, "  \"globals\": {\n");
    std::fprintf(f, "    \"g_game\": {\"rva\": %llu, \"address\": %llu},\n", rva(&g_game), addr(&g_game));
    std::fprintf(f, "    \"g_session\": {\"rva\": %llu, \"address\": %llu}\n", rva(&g_session), addr(&g_session));
    std::fprintf(f, "  },\n");
    std::fprintf(f, "  \"functions\": {\n");
    std::fprintf(f, "    \"sim_tick\": {\"rva\": %llu, \"address\": %llu},\n", rva(reinterpret_cast<const void*>(&SimTick)), addr(reinterpret_cast<const void*>(&SimTick)));
    std::fprintf(f, "    \"apply_set\": {\"rva\": %llu, \"address\": %llu},\n", rva(reinterpret_cast<const void*>(&ApplySet)), addr(reinterpret_cast<const void*>(&ApplySet)));
    std::fprintf(f, "    \"apply_add\": {\"rva\": %llu, \"address\": %llu}\n", rva(reinterpret_cast<const void*>(&ApplyAdd)), addr(reinterpret_cast<const void*>(&ApplyAdd)));
    std::fprintf(f, "  },\n");
    std::fprintf(f, "  \"objects\": {\n");
    std::fprintf(f, "    \"game\": %llu, \"world\": %llu, \"countries\": %llu, \"session\": %llu, \"player\": %llu, \"inventory\": %llu\n",
                 addr(g_game), addr(g_game->world), addr(g_game->world->countries), addr(g_session),
                 addr(g_session->player), addr(g_session->player->inventory));
    std::fprintf(f, "  },\n");
    std::fprintf(f, "  \"player_index\": %d,\n", g_game->playerIndex);
    std::fprintf(f, "  \"country_count\": %d,\n", g_game->world->countryCount);
    std::fprintf(f, "  \"struct_sizes\": {\"Country\": %zu, \"World\": %zu, \"Game\": %zu, \"Inventory\": %zu, \"Player\": %zu, \"Session\": %zu},\n",
                 sizeof(Country), sizeof(World), sizeof(Game), sizeof(Inventory), sizeof(Player), sizeof(Session));
    std::fprintf(f, "  \"offsets\": {\n");
    std::fprintf(f, "    \"Game.world\": %zu, \"World.countries\": %zu, \"World.ticks\": %zu, \"World.turn\": %zu,\n",
                 offsetof(Game, world), offsetof(World, countries), offsetof(World, ticks), offsetof(World, turn));
    std::fprintf(f, "    \"Country.treasury\": %zu, \"Country.approval\": %zu, \"Country.population\": %zu, \"Country.tech\": %zu, \"Country.flags\": %zu,\n",
                 offsetof(Country, treasury), offsetof(Country, approval), offsetof(Country, population),
                 offsetof(Country, tech), offsetof(Country, flags));
    std::fprintf(f, "    \"Session.player\": %zu, \"Player.inventory\": %zu, \"Inventory.gold\": %zu, \"Inventory.health\": %zu,\n",
                 offsetof(Session, player), offsetof(Player, inventory), offsetof(Inventory, gold), offsetof(Inventory, health));
    std::fprintf(f, "    \"Inventory.score\": %zu, \"Inventory.ammo\": %zu, \"Inventory.morale\": %zu\n",
                 offsetof(Inventory, score), offsetof(Inventory, ammo), offsetof(Inventory, morale));
    std::fprintf(f, "  },\n");
    std::fprintf(f, "  \"values\": {\n");
    const std::vector<ValueRef> vals = Values();
    for (size_t i = 0; i < vals.size(); ++i) {
        const ValueRef& r = vals[i];
        const void* root = r.root == 0 ? static_cast<const void*>(&g_game) : static_cast<const void*>(&g_session);
        std::fprintf(f, "    \"%s\": {\"type\": \"%s\", \"address\": %llu, \"value\": %s, \"chain\": {\"module\": \"%s\", \"base_rva\": %llu, \"root\": \"%s\", \"offsets\": [",
                     r.name, VtName(r.type), addr(r.ptr), FormatValue(r).c_str(), modName, rva(root),
                     r.root == 0 ? "g_game" : "g_session");
        for (int k = 0; k < r.nOffsets; ++k)
            std::fprintf(f, "%s%llu", k ? ", " : "", static_cast<unsigned long long>(r.offsets[k]));
        std::fprintf(f, "]}}%s\n", i + 1 < vals.size() ? "," : "");
    }
    std::fprintf(f, "  }\n");
    std::fprintf(f, "}\n");
    const bool ok = std::fclose(f) == 0;
    if (!ok) return false;
    return MoveFileExA(tmp.c_str(), g_truthPath.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// ------------------------------------------------------------------ command loop
static void AutoTicker()
{
    for (;;) {
        const int ms = g_autoMs.load();
        if (ms <= 0) { Sleep(20); continue; }
        {
            std::lock_guard<std::mutex> lk(g_lock);
            SimTick();
        }
        Sleep(static_cast<DWORD>(ms));
    }
}

static void Reply(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: target.exe <truth.json>\n");
        return 2;
    }
    g_truthPath = argv[1];
    Setup();
    if (!WriteTruth()) {
        std::fprintf(stderr, "cannot write %s\n", g_truthPath.c_str());
        return 1;
    }
    std::thread(AutoTicker).detach();
    std::thread(GameThread).detach();
    Reply("ready %lu", GetCurrentProcessId());

    char line[512];
    while (std::fgets(line, sizeof line, stdin)) {
        char cmd[64] = {}, a1[128] = {}, a2[128] = {};
        const int n = std::sscanf(line, "%63s %127s %127s", cmd, a1, a2);
        if (n <= 0) continue;
        std::lock_guard<std::mutex> lk(g_lock);
        ValueRef r{};
        if (!std::strcmp(cmd, "ping")) {
            Reply("ok pong");
        } else if (!std::strcmp(cmd, "quit")) {
            Reply("ok bye");
            return 0;
        } else if (!std::strcmp(cmd, "get")) {
            if (n < 2 || !FindValue(a1, r)) Reply("err unknown value '%s'", a1);
            else Reply("ok %s", FormatValue(r).c_str());
        } else if (!std::strcmp(cmd, "set") || !std::strcmp(cmd, "add")) {
            if (n < 3 || !FindValue(a1, r)) Reply("err usage: %s <value name> <number>", cmd);
            else if (!(cmd[0] == 's' ? ApplySet(r, a2) : ApplyAdd(r, a2))) Reply("err bad number '%s'", a2);
            else Reply("ok %s", FormatValue(r).c_str());
        } else if (!std::strcmp(cmd, "tick")) {
            const int count = n >= 2 ? std::atoi(a1) : 1;
            for (int i = 0; i < count; ++i) SimTick();
            Reply("ok %llu", static_cast<unsigned long long>(g_game->world->ticks));
        } else if (!std::strcmp(cmd, "auto")) {
            g_autoMs.store(n >= 2 ? std::atoi(a1) : 0);
            Reply("ok");
        } else if (!std::strcmp(cmd, "realloc")) {
            Realloc();
            if (WriteTruth()) Reply("ok %s", g_truthPath.c_str());
            else Reply("err cannot write truth file");
        } else if (!std::strcmp(cmd, "dump")) {
            if (WriteTruth()) Reply("ok %s", g_truthPath.c_str());
            else Reply("err cannot write truth file");
        } else if (!std::strcmp(cmd, "session")) {
            if (n >= 2 && !std::strcmp(a1, "start")) {
                if (g_playing.load() || g_playWanted.load()) { Reply("err a session is running"); continue; }
                const int depth = n >= 3 ? std::atoi(a2) : 0;
                if (depth < 0 || depth > 128) { Reply("err depth must be 0..128"); continue; }
                g_playWanted.store(depth + 1);
                if (WaitUntil([](uint64_t) { return g_playing.load() == 1 && g_walletWhere.load() != 0; }, 0))
                    Reply("ok %llu", static_cast<unsigned long long>(g_walletWhere.load() ^ kWhereKey));
                else Reply("err the session did not start");
            } else if (n >= 2 && !std::strcmp(a1, "stop")) {
                g_playWanted.store(0);
                if (WaitUntil([](uint64_t) { return g_playing.load() == 0; }, 0)) Reply("ok");
                else Reply("err the session did not stop");
            } else if (n >= 2 && !std::strcmp(a1, "scrub")) {
                if (g_playing.load() || g_playWanted.load()) { Reply("err a session is running"); continue; }
                const uint64_t before = g_scrubs.load();
                g_scrubWanted.store(1);
                if (WaitUntil([](uint64_t b) { return g_scrubs.load() != b; }, before)) Reply("ok");
                else Reply("err no scrub");
            } else {
                Reply("err usage: session start [depth] | stop | scrub");
            }
        } else if (!std::strcmp(cmd, "wallet")) {
            if (n >= 3 && !std::strcmp(a1, "earn")) {
                g_walletEarn.store(std::strtod(a2, nullptr));
                Reply("ok");
            } else {
                const uint64_t where = g_walletWhere.load();
                Reply("ok %.17g %lld %llu %llu", g_walletMoney.load(), static_cast<long long>(g_walletGems.load()),
                      static_cast<unsigned long long>(g_walletTicks.load()),
                      static_cast<unsigned long long>(where ? where ^ kWhereKey : 0));
            }
        } else {
            Reply("err unknown command '%s'", cmd);
        }
    }
    return 0;   // stdin closed: the controller went away
}
