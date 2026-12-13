// Paradox.dll entry point: wires core -> signatures -> game layer -> sync engine -> overlay/UI,
// and tears everything down in reverse order when the user clicks "Unload" in Settings.
#include <windows.h>
#include <atomic>
#include <vector>

#include "core/core.h"
#include "game/edits.h"
#include "game/game.h"
#include "game/mods.h"
#include "net/steam.h"
#include "net/sync.h"
#include "render/overlay.h"
#include "ui/ui.h"
#include "ui/unload.h"

#ifndef SC_VERSION_STRING
#define SC_VERSION_STRING "1.1.0"
#endif

namespace {

HMODULE g_self = nullptr;
int     g_resumeLevel = 2;

// Runs on the game's main thread right before every UI frame (inside the Present hook).
// The game issues its own commands from this thread, so lockstep injection happens here too.
void GameThreadPump() {
    if (!sc::steam::Ready()) {
        static double nextTry = 0;
        double now = sc::NowSeconds();
        if (now >= nextTry) { nextTry = now + 5.0; sc::steam::Init(); }
    }
    sc::sync::Update();
    sc::mods::detail::MainThreadTick();   // host: ModState snapshots after load / join (lockstep injection)
}

void WireSync() {
    using namespace sc;
    sync::GameHooks h;
    h.inGame            = [] { return game::InGame(); };
    h.tick              = [] { return (uint64_t)game::Slice(); };
    h.paused            = [] { return game::Paused(); };
    h.setPaused         = [](bool pause) {
        if (pause) {
            int lvl = game::SpeedLevel();
            if (lvl > 0) g_resumeLevel = lvl;
            game::RequestSpeed(0);
        } else {
            game::RequestSpeed(g_resumeLevel > 0 ? g_resumeLevel : 2);
        }
    };
    h.gameIsMultiplayer = [] { return game::IsMultiplayer(); };
    h.gameIsHost        = [] { return game::IsHost(); };
    h.gamePlayers       = [] { return game::NetPeerSteamIds(); };
    h.gameHostSteamId   = [] { return game::HostSteamId(); };
    if (game::Caps().lockstep) {
        h.injectCommand = [](const void* data, uint32_t len) { return game::InjectModCommand(data, len); };
    } else {
        SC_WARN("main", "Lockstep command injection unavailable - multiplayer edits fall back to the Paradox barrier protocol");
    }
    sync::SetGameHooks(std::move(h));

    game::SetModCommandHandler([](const uint8_t* p, uint32_t len, uint32_t slice, uint32_t seq, uint16_t srcRegion) {
        sync::OnLockstepCommand(p, len, slice, seq, srcRegion);
    });
    game::SetSliceCallback([](uint32_t slice) {
        sync::PreTick();
        sync::OnSimSlice(slice);
    });
    game::SetGameSyncErrorCallback([](int senderRegion, int type, int mismatches) {
        sync::ReportGameSyncError(senderRegion, type, -1, mismatches, 0);
    });
}

DWORD WINAPI MainThread(LPVOID) {
    using namespace sc;
    log::Init(paths::File(L"Paradox.log"));
    cfg::Load(paths::File(L"Paradox.ini"));
    const auto& mod = mem::Game();
    SC_INFO("main", "Paradox %s loading (game image 0x%llX, build timestamp 0x%08X)", SC_VERSION_STRING,
            (unsigned long long)mod.base, mod.timestamp);

    if (!hooks::Init()) {
        SC_ERROR("main", "MinHook failed to initialise - aborting");
        log::Shutdown();
        FreeLibraryAndExitThread(g_self, 1);
    }

    if (!sigs::LoadFile(paths::File(L"sigs.ini")))
        SC_WARN("main", "sigs.ini missing or unreadable - open the Offsets page to fix signatures");
    sigs::ResolveAll();
    {
        size_t ok = 0, total = 0;
        for (const auto& s : sigs::All()) {
            ++total;
            if (s.status == sigs::Status::Ok || s.status == sigs::Status::Manual) ++ok;
        }
        SC_INFO("main", "Signatures: %zu / %zu resolved%s", ok, total, sigs::AllRequiredOk() ? "" : " (required ones missing!)");
    }

    steam::Init();
    if (!game::Init()) SC_WARN("main", "Game layer only partially available - see the Offsets page");
    const auto& caps = game::Caps();
    SC_INFO("main", "Capabilities: read=%d lockstep=%d simHooks=%d syncCheck=%d units=%d map=%d tech=%d actions=%d",
            caps.read, caps.lockstep, caps.simHooks, caps.syncCheckHook, caps.units, caps.map, caps.tech, caps.actions);

    sync::LoadSettings();
    WireSync();
    sync::Init();
    edits::Register();

    overlay::SetGameThreadPump(&GameThreadPump);
    if (!overlay::Init(&ui::Frame)) SC_ERROR("main", "Overlay failed to initialise - no menu will be shown");
    SC_INFO("main", "Ready. Press %s in game to open Paradox.", overlay::ToggleKey() == VK_INSERT ? "Insert" : "the toggle key");

    while (!g_unloadRequested.load()) Sleep(100);

    SC_INFO("main", "Unloading");
    overlay::SetGameThreadPump(nullptr);
    ui::Shutdown();            // stop scanner worker etc.
    edits::Shutdown();         // undo local-only changes (map reveal); before the game hooks go away
    game::Shutdown();          // remove game hooks first: no more sim-thread callbacks into sync
    Sleep(200);                // let any in-flight hook detour return
    sync::Shutdown();
    overlay::Shutdown();
    hooks::Shutdown();
    cfg::Save();
    SC_INFO("main", "Bye");
    log::Shutdown();
    FreeLibraryAndExitThread(g_self, 0);
}
} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);
        sc::paths::SetModule(hModule);
        HANDLE t = CreateThread(nullptr, 0, &MainThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
