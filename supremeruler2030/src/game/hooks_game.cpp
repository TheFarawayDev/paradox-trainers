// Sim-thread hooks and lockstep command injection.
//
//   cmd_execute   (func_4C5020(rcx=CCommand*, dl=0 prepass / 1 apply))  -> ModCommandFn for kModCommandType
//   slice_events  (func_792450(rcx=&GameClock, dl=bool))                 -> SliceFn (dl==0 only, sim lock held)
//                                                                        -> DayFn (day change seen at a slice)
//   sync_compare  (func_6CB5D0(rcx=world, edx=fromCountry, r8d=theirStamp, r9d=type,
//                              [rsp+28h]=theirCount, [rsp+30h]=uint8* theirBytes (freed by it)))
//                                                                        -> GameSyncErrorFn
// Every detour takes and forwards full 64-bit registers so the original receives exactly what the
// caller passed (byte/word arguments keep their upper register bits untouched), and passes the
// original's rax back (harmless for the void functions).
//
// DECISION (cmd_execute): the original is ALWAYS called, for our type too. Per RE (mpsync, "COMMANDS"),
// unknown types incl. 0x7000-0x7FFF fall to the common tail: dl=0 increments the u16 CPlayer+0x1BAFC
// pending counter, dl=1 decrements it if > 0. Skipping the original only for one pass would unbalance
// that counter; skipping both would change nothing observable but would diverge from the game's own
// handling. The counter is outside every checksummed CPlayer range, so calling the original is inert,
// and the queue frees +0x50 / the command / the node after execute returns, independent of this.
// Our handler runs additionally, after the original, only at dl==1 (the scheduled, lockstepped pass).
//
// DECISION (day callback): AdvanceDays (76DE20) and DayProcess (7873E0) are deliberately NOT hooked.
// DayProcess runs a whole game day (1440 slices, including the lockstep barrier and the pause wait), so a
// detour around either of them stays on the sim thread's stack for minutes, or indefinitely while the game
// is paused. Unloading the DLL then frees code the sim thread later returns into -> crash. Instead the
// day change is detected in the short slice_events detour: DayNumber() is constant inside DayProcess and
// AdvanceDays increments it between two DayProcess calls, so the first slice of day D+1 reports "day D
// finished". This runs under the sim lock at the same lockstep slice on every PC (after that slice's
// queued commands, before its SliceFn).
//
// PARADOX STATE (mods.h): per slice the order is: day callbacks + ModState day enforcers (one per
// finished day), then the ModState slice enforcers (mods::detail::RunSlice), then SliceFn (sync PreTick
// + OnSimSlice checkpoint hashing), so watchdog hashes always see the enforced state. The dl=1
// StartGame call notifies mods::detail::OnGameStart (new scenario / load bookkeeping). The slice detour
// also records the sim thread id (detail::OnSimThread, used by every hooks_ext detour).
#include "game/game_detail.h"
#include "game/mods.h"

#include <windows.h>

#include <cstring>
#include <mutex>

namespace sc::game {
using namespace detail;

namespace {

// ---------------------------------------------------------------- function types (x64 MS ABI)
using CmdExecuteFn = uint64_t (*)(uintptr_t cmd, uint64_t rdx);
using SliceEventsFn = uint64_t (*)(uintptr_t clock, uint64_t rdx);
using SyncCompareFn = uint64_t (*)(uintptr_t world, uint64_t country, uint64_t stamp, uint64_t type,
                                   uint64_t theirCount, uintptr_t theirBytes);
using CallocFn = void* (*)(size_t count, size_t size);       // C35690 = CRT calloc(count, size)
using NewFn = void* (*)(size_t n);                           // C2F760 = operator new = calloc(n, 1)
using FreeFn = void (*)(void* p, size_t n);                  // C2F72C = free / sized delete
using CmdCreateFn = uintptr_t (*)(uintptr_t cmd, uint32_t type);   // 4C4D20(rcx=cmd, edx=type) -> cmd
using CmdSubmitFn = void (*)(uintptr_t cmd, uint64_t broadcast);   // 4C4DB0(rcx=cmd, dl=broadcast)

// CCommand layout (mpsync "CCommand layout", high confidence)
constexpr uint64_t kCmdType = 0x08, kCmdExecTick = 0x0C, kCmdSrc = 0x10, kCmdSeq = 0x14;
constexpr uint64_t kCmdPayloadLen = 0x3C, kCmdPayload = 0x50;
constexpr uint32_t kMaxPacket = 0x1D4C0;                     // receive buffer / max P2P packet
constexpr uint32_t kMaxPayload = kMaxPacket - kCmdSize;

CmdExecuteFn g_origCmdExecute = nullptr;
SliceEventsFn g_origSlice = nullptr;
SyncCompareFn g_origSyncCompare = nullptr;

std::atomic<ModCommandFn> g_modFn{nullptr};
std::atomic<SliceFn> g_sliceFn{nullptr};
std::atomic<DayFn> g_dayFn{nullptr};
std::atomic<GameSyncErrorFn> g_syncErrFn{nullptr};

std::atomic<bool> g_cmdHooked{false}, g_sliceHooked{false}, g_syncHooked{false};
std::atomic<int> g_inFlight{0};
constexpr uint32_t kNoSlice = 0xFFFFFFFFu;
std::atomic<uint32_t> g_lastSlice{kNoSlice};   // sim thread only (plus the StartGame reset)
std::atomic<int32_t> g_lastDay{0};
std::atomic<int> g_handlerFaults{0};
std::atomic<uint32_t> g_simThreadId{0};        // thread that runs slice_events (dl=0): the sim thread
std::mutex g_injectMutex;

const char* const kHookCmd = "game.cmd_execute";
const char* const kHookSlice = "game.slice_events";
const char* const kHookSync = "game.sync_compare";

struct InFlight {
    InFlight() { g_inFlight.fetch_add(1, std::memory_order_acq_rel); }
    ~InFlight() { g_inFlight.fetch_sub(1, std::memory_order_acq_rel); }
    InFlight(const InFlight&) = delete;
    InFlight& operator=(const InFlight&) = delete;
};

// ---------------------------------------------------------------- SEH helpers (POD only)
struct CmdHeader { uint32_t type, execTick, seq, len; uint16_t src; const uint8_t* payload; };

bool ReadCmdHeader(uintptr_t cmd, CmdHeader* h) {
    __try {
        h->type = *reinterpret_cast<const uint32_t*>(cmd + kCmdType);
        if (h->type != kModCommandType) return true;
        h->execTick = *reinterpret_cast<const uint32_t*>(cmd + kCmdExecTick);
        h->src = *reinterpret_cast<const uint16_t*>(cmd + kCmdSrc);
        h->seq = *reinterpret_cast<const uint32_t*>(cmd + kCmdSeq);
        h->len = *reinterpret_cast<const uint32_t*>(cmd + kCmdPayloadLen);
        h->payload = *reinterpret_cast<const uint8_t* const*>(cmd + kCmdPayload);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

DWORD CallModFn(ModCommandFn fn, const CmdHeader* h) {
    DWORD code = 0;
    __try {
        fn(h->payload, h->len, h->execTick, h->seq, h->src);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

DWORD CallSliceFn(SliceFn fn, uint32_t slice) {
    DWORD code = 0;
    __try {
        fn(slice);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

DWORD CallDayFn(DayFn fn, int32_t day) {
    DWORD code = 0;
    __try {
        fn(day);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

DWORD CallSyncErrFn(GameSyncErrorFn fn, int sender, int type, int n) {
    DWORD code = 0;
    __try {
        fn(sender, type, n);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

// Byte comparison exactly like SyncCompare: a count mismatch counts as 1 error, otherwise the number
// of differing bytes. Returns -1 if SyncCompare would not compare (own country / no local array).
int CountMismatchesGuarded(const uint8_t* ours, int ourCount, const uint8_t* theirs, int theirCount) {
    if (ourCount != theirCount) return 1;
    if (ourCount <= 0) return 0;
    if (!theirs) return -1;
    int n = 0;
    __try {
        for (int i = 0; i < ourCount; ++i)
            if (ours[i] != theirs[i]) ++n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return n;
}

struct InjectArgs {
    uintptr_t calloc_, new_, free_, create, submit;
    const void* payload;
    uint32_t len;
};
// 0 ok, 1 alloc failed, 2 fault before submit (freed), 3 fault during submit (state unknown)
int InjectGuarded(const InjectArgs* a) {
    // volatile: read in the __except block after a fault
    volatile uintptr_t cmd = 0;
    void* volatile buf = nullptr;
    volatile int stage = 0;
    __try {
        cmd = reinterpret_cast<uintptr_t>(reinterpret_cast<CallocFn>(a->calloc_)(kCmdSize, 1));
        if (!cmd) return 1;
        buf = reinterpret_cast<NewFn>(a->new_)(a->len);
        if (!buf) {
            reinterpret_cast<FreeFn>(a->free_)(reinterpret_cast<void*>(cmd), kCmdSize);
            cmd = 0;
            return 1;
        }
        std::memcpy(static_cast<void*>(buf), a->payload, a->len);
        // 4C4D20 stamps magic/size/type, local country [18494E0] (always accepted by submit), local net
        // slot and execTick = slice + delay. Then the payload fields, then 4C4DB0(cmd, broadcast=1), which
        // takes ownership (seq, P2P broadcast incl. payload, prepass, sorted insert into the queue).
        reinterpret_cast<CmdCreateFn>(a->create)(cmd, kModCommandType);
        *reinterpret_cast<uint32_t*>(cmd + kCmdPayloadLen) = a->len;
        *reinterpret_cast<void**>(cmd + kCmdPayload) = buf;
        stage = 1;
        reinterpret_cast<CmdSubmitFn>(a->submit)(cmd, 1);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (stage == 0) {
            __try {
                if (buf) reinterpret_cast<FreeFn>(a->free_)(buf, a->len);
                if (cmd) reinterpret_cast<FreeFn>(a->free_)(reinterpret_cast<void*>(cmd), kCmdSize);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return 2;
        }
        return 3;
    }
}

void LogFault(const char* what, DWORD code) {
    const int n = g_handlerFaults.fetch_add(1) + 1;
    if (n <= 20) SC_ERROR(kCh, "%s faulted (exception 0x%08lX)", what, code);
}

// ---------------------------------------------------------------- detours
uint64_t CmdExecuteDetour(uintptr_t cmd, uint64_t rdx) {
    InFlight guard;
    CmdHeader h{};
    const bool mine = cmd && ReadCmdHeader(cmd, &h) && h.type == kModCommandType;
    const uint64_t r = g_origCmdExecute(cmd, rdx);
    if (mine && (rdx & 0xFF) == 1) {
        if (ModCommandFn fn = g_modFn.load(std::memory_order_acquire)) {
            if (h.payload && h.len && h.len <= kMaxPayload) {
                if (const DWORD code = CallModFn(fn, &h)) LogFault("mod command handler", code);
            } else {
                SC_WARN(kCh, "mod command seq %08X from region %u has no/invalid payload (len %u)", h.seq, h.src, h.len);
            }
        }
    }
    return r;
}

uint64_t SliceEventsDetour(uintptr_t clock, uint64_t rdx) {
    InFlight guard;
    const uint64_t r = g_origSlice(clock, rdx);
    if ((rdx & 0xFF) != 0) {
        // dl=1: the one-off call from StartGame (727F15, new game or load). Forget the previous session so a
        // reloaded save that resumes at an already-seen slice still gets its callbacks and no day fires
        // across the load.
        g_lastSlice.store(kNoSlice, std::memory_order_release);
        if (const DWORD code = CallSliceFn(&mods::detail::OnGameStartSlice, 0)) LogFault("game start (mods)", code);
        return r;
    }
    g_simThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    // dl=0: the per-slice call from DayProcess (78B8A7), sim lock held.
    const uint32_t slice = Slice();
    const int32_t day = DayNumber();
    const uint32_t prevSlice = g_lastSlice.exchange(slice, std::memory_order_acq_rel);
    if (prevSlice == slice) return r;   // at most once per slice
    const int32_t prevDay = g_lastDay.exchange(day, std::memory_order_acq_rel);
    // Only a continuous run (slice + 1) counts as "days finished"; a jump (load, first slice) just resyncs.
    if (prevSlice != kNoSlice && slice == prevSlice + 1 && day > prevDay) {
        int32_t from = prevDay;
        if (day - from > 366) from = day - 366;   // 'cheat endday' skips / corrupt day guard
        const DayFn fn = g_dayFn.load(std::memory_order_acquire);
        for (int32_t d = from; d < day; ++d) {
            if (fn)
                if (const DWORD code = CallDayFn(fn, d)) LogFault("day callback", code);
            if (const DWORD code = CallDayFn(&mods::detail::RunDay, d)) LogFault("day enforcers", code);
        }
    }
    if (const DWORD code = CallSliceFn(&mods::detail::RunSlice, slice)) LogFault("slice enforcers", code);
    if (SliceFn fn = g_sliceFn.load(std::memory_order_acquire)) {
        if (const DWORD code = CallSliceFn(fn, slice)) LogFault("slice callback", code);
    }
    return r;
}

uint64_t SyncCompareDetour(uintptr_t world, uint64_t country, uint64_t stamp, uint64_t type,
                           uint64_t theirCount, uintptr_t theirBytes) {
    InFlight guard;
    int mismatches = -1;
    const int from = static_cast<int>(static_cast<uint32_t>(country));
    const int t = static_cast<int>(static_cast<uint32_t>(type));
    GameSyncErrorFn fn = g_syncErrFn.load(std::memory_order_acquire);
    // Count BEFORE the original: it frees theirBytes.
    if (fn && from != PlayerRegion() && t >= 0 && t < 6 && g.syncCheckArray && g.syncCheckCount) {
        const auto* ours = reinterpret_cast<const uint8_t*>(Ptr(g.syncCheckArray + static_cast<uint64_t>(t) * 8));
        if (ours) {
            const int ourCount = Rd<int32_t>(g.syncCheckCount + static_cast<uint64_t>(t) * 4, 0);
            const int theirN = static_cast<int>(static_cast<uint32_t>(theirCount));
            if (ourCount >= 0 && ourCount <= 0x249F0)
                mismatches = CountMismatchesGuarded(ours, ourCount, reinterpret_cast<const uint8_t*>(theirBytes), theirN);
        }
    }
    const uint64_t r = g_origSyncCompare(world, country, stamp, type, theirCount, theirBytes);
    if (fn && mismatches > 0) {
        if (const DWORD code = CallSyncErrFn(fn, from, t, mismatches)) LogFault("sync error callback", code);
    }
    return r;
}

// ---------------------------------------------------------------- install helpers
bool HookExists(const char* name) {
    for (const hooks::Info& i : hooks::List())
        if (i.name == name) return true;
    return false;
}

bool Install(const char* name, const char* sigName, uintptr_t target, void* detour, void** original) {
    if (!target) {
        SC_WARN(kCh, "hook %s skipped: signature %s unresolved", name, sigName);
        return false;
    }
    const auto& m = mem::Game();
    if (m.textBegin && (target < m.textBegin || target >= m.textEnd)) {
        SC_ERROR(kCh, "hook %s skipped: %s = %p is outside .text", name, sigName, reinterpret_cast<void*>(target));
        return false;
    }
    if (!HookExists(name) && !hooks::Create(name, target, detour, original)) return false;
    if (!*original) {
        SC_ERROR(kCh, "hook %s: no trampoline", name);
        return false;
    }
    return hooks::Enable(name, true);
}

} // namespace

// ---------------------------------------------------------------- detail
namespace detail {

void InstallHooks() {
    g_cmdHooked = Install(kHookCmd, "cmd_execute", g.cmdExecute, reinterpret_cast<void*>(&CmdExecuteDetour),
                          reinterpret_cast<void**>(&g_origCmdExecute));
    g_sliceHooked = Install(kHookSlice, "slice_events", g.sliceEvents, reinterpret_cast<void*>(&SliceEventsDetour),
                            reinterpret_cast<void**>(&g_origSlice));
    // Day callbacks come from the slice hook (see DECISION above); advance_days/day_process are not hooked.
    if (!g_sliceHooked) SC_WARN(kCh, "slice_events not hooked: slice and day callbacks disabled");
    if (g.syncCheckArray)
        g_syncHooked = Install(kHookSync, "sync_compare", g.syncCompare, reinterpret_cast<void*>(&SyncCompareDetour),
                               reinterpret_cast<void**>(&g_origSyncCompare));
    else
        SC_WARN(kCh, "sync_check_array unresolved: game sync-check hook disabled");

    g_caps.lockstep = g_cmdHooked && g.cmdCreate && g.cmdSubmit && g.gameCalloc && g.gameNew && g.gameFree &&
                      g.playerRegionIndex && g.regionTable && g.clock;
    g_caps.simHooks = g_sliceHooked.load();
    g_caps.syncCheckHook = g_syncHooked;
    if (g_cmdHooked && !g_caps.lockstep)
        SC_WARN(kCh, "cmd_execute hooked but cmd_create/cmd_submit/allocators missing: lockstep injection disabled");
}

void RemoveHooks() {
    g_modFn = nullptr;
    g_sliceFn = nullptr;
    g_dayFn = nullptr;
    g_syncErrFn = nullptr;
    if (g_cmdHooked.exchange(false)) hooks::Enable(kHookCmd, false);
    if (g_sliceHooked.exchange(false)) hooks::Enable(kHookSlice, false);
    if (g_syncHooked.exchange(false)) hooks::Enable(kHookSync, false);
    // Let detours that were already running (sim thread) leave before the module can be unloaded.
    for (int i = 0; i < 1000 && g_inFlight.load(std::memory_order_acquire) > 0; ++i) Sleep(1);
    if (g_inFlight.load() > 0) SC_WARN(kCh, "Shutdown: %d game detour(s) still running", g_inFlight.load());
}

bool OnSimThread() {
    const uint32_t id = g_simThreadId.load(std::memory_order_acquire);
    return id != 0 && id == GetCurrentThreadId();
}

bool HookActive(const char* which) {
    if (!which) return false;
    if (!std::strcmp(which, "cmd")) return g_cmdHooked;
    if (!std::strcmp(which, "slice")) return g_sliceHooked;
    if (!std::strcmp(which, "day")) return g_sliceHooked;   // day changes are detected in the slice hook
    if (!std::strcmp(which, "sync")) return g_syncHooked;
    return false;
}

} // namespace detail

// ---------------------------------------------------------------- public API
bool InjectModCommand(const void* payload, uint32_t len) {
    if (!g_caps.lockstep || !g_cmdHooked) {
        SC_WARN(kCh, "InjectModCommand: lockstep injection unavailable");
        return false;
    }
    if (!payload || len == 0 || len > kMaxPayload) {
        SC_WARN(kCh, "InjectModCommand: invalid payload (len %u, max %u)", len, kMaxPayload);
        return false;
    }
    if (Mode() != UiMode::InGame) {
        SC_WARN(kCh, "InjectModCommand: not in game");
        return false;
    }
    // cmd_create stamps the local region; submit always accepts it, but if that region is missing or
    // state 0 the command would be dropped without being freed - refuse instead.
    const int local = PlayerRegion();
    const uintptr_t r = RegionPtr(local);
    if (!r || Rd<int32_t>(r + g.off.regionState, 0) == 0) {
        SC_WARN(kCh, "InjectModCommand: local region %d invalid", local);
        return false;
    }
    std::lock_guard lk(g_injectMutex);
    const InjectArgs a{g.gameCalloc, g.gameNew, g.gameFree, g.cmdCreate, g.cmdSubmit, payload, len};
    switch (InjectGuarded(&a)) {
    case 0: return true;
    case 1: SC_ERROR(kCh, "InjectModCommand: game allocation failed (%u bytes)", len); return false;
    case 2: SC_ERROR(kCh, "InjectModCommand: fault while building the command (freed)"); return false;
    default: SC_ERROR(kCh, "InjectModCommand: fault inside cmd_submit - command state unknown"); return false;
    }
}

void SetModCommandHandler(ModCommandFn fn) { g_modFn.store(fn, std::memory_order_release); }
void SetSliceCallback(SliceFn fn) { g_sliceFn.store(fn, std::memory_order_release); }
void SetDayCallback(DayFn fn) { g_dayFn.store(fn, std::memory_order_release); }
void SetGameSyncErrorCallback(GameSyncErrorFn fn) { g_syncErrFn.store(fn, std::memory_order_release); }

} // namespace sc::game
