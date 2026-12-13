// Feature detours (see hooks_ext.h and FEATURES_SPEC 1.5).
//
// Same rules as hooks_game.cpp: MinHook through core hooks::, every detour counts itself in flight so
// RemoveExtHooks can wait for running detours before the module unloads, full 64-bit register / stack
// slots are forwarded unchanged (byte / word arguments keep their upper bits), and the original's rax
// is passed back. Floating-point arguments are declared as float where the RE prototype has them in
// xmm registers (ApplyLosses arg 2 and 4), so the compiler forwards xmm1 / xmm3.
//
// Handlers are called inside SEH guards. A fault is logged (rate limited) and the detour falls back to
// the original behaviour; wrappers that must call the original themselves get a per-slot thunk that
// records whether it ran, so a wrapper that faults never causes a second call of the game function.
#include "game/hooks_ext.h"
#include "game/game_detail.h"
#include "game/mods.h"

#include <windows.h>

#include <atomic>
#include <cstring>

namespace sc::game::ext {
using namespace sc::game::detail;

namespace {

// ---------------------------------------------------------------- prototypes (x64 MS ABI)
using LoadGameFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);
using CreateUnitFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
using ApplyLossesFn = float (*)(uintptr_t target, float losses, uint64_t flag, float f4, uint64_t a5, uint64_t attacker);
using CanBuildFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t);
using DeclareWarFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
using CompleteResearchFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);

constexpr int kHooks = static_cast<int>(Hook::Count);

struct SlotInfo { const char* name; const char* sig; const char* sigFallback; };
const SlotInfo kSlots[kHooks] = {
    {"ext.load_game", "load_game", nullptr},
    {"ext.create_unit", "create_unit", nullptr},
    {"ext.apply_losses", "unit_apply_losses", nullptr},
    {"ext.can_build_design", "can_build_design", nullptr},
    {"ext.declare_war", "declare_war", "declare_war_fn"},
    {"ext.complete_research", "complete_research", nullptr},
    {"ext.unit_ai_land", "unit_ai_land", nullptr},
    {"ext.unit_ai_missile", "unit_ai_missile", nullptr},
    {"ext.unit_ai_cat3", "unit_ai_cat3", nullptr},
    {"ext.unit_ai_carried", "unit_ai_carried", nullptr},
    {"ext.unit_ai_cat4a", "unit_ai_cat4a", nullptr},
    {"ext.unit_ai_cat4b", "unit_ai_cat4b", nullptr},
    {"ext.unit_ai2_cat5", "unit_ai2_cat5", nullptr},
    {"ext.unit_ai2_other", "unit_ai2_other", nullptr},
    {"ext.compute_movement", "unit_compute_movement", nullptr},
};

void* g_orig[kHooks] = {};                 // trampolines (written once at install, before Enable)
uintptr_t g_target[kHooks] = {};           // resolved game addresses
std::atomic<bool> g_on[kHooks] = {};

std::atomic<int> g_inFlight{0};
std::atomic<int> g_inLoad{0};
std::atomic<int> g_faults{0};

std::atomic<CreateUnitPostHandler> g_createPost{nullptr};
std::atomic<ApplyLossesHandler> g_applyLosses{nullptr};
std::atomic<CanBuildDesignHandler> g_canBuild{nullptr};
std::atomic<DeclareWarHandler> g_declareWar{nullptr};
std::atomic<CompleteResearchHandler> g_completeResearch{nullptr};
std::atomic<UnitAiWrapper> g_unitAi{nullptr};
std::atomic<ComputeMovementWrapper> g_computeMove{nullptr};

struct InFlight {
    InFlight() { g_inFlight.fetch_add(1, std::memory_order_acq_rel); }
    ~InFlight() { g_inFlight.fetch_sub(1, std::memory_order_acq_rel); }
    InFlight(const InFlight&) = delete;
    InFlight& operator=(const InFlight&) = delete;
};

template <class F> F Orig(Hook h) { return reinterpret_cast<F>(g_orig[static_cast<int>(h)]); }

void LogFault(const char* what, DWORD code) {
    const int n = g_faults.fetch_add(1) + 1;
    if (n <= 20) SC_ERROR(kCh, "%s handler faulted (exception 0x%08lX); the game function ran unchanged", what, code);
}

// Handlers run only on the sim thread and never during a load (spec 1.1 rule 8).
bool SimContext() { return OnSimThread() && g_inLoad.load(std::memory_order_acquire) == 0; }

// ---------------------------------------------------------------- SEH-guarded handler calls (POD only)
DWORD CallCreatePost(CreateUnitPostHandler fn, uintptr_t unit, uintptr_t region, uint32_t design) {
    DWORD code = 0;
    __try {
        fn(unit, region, design);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

DWORD CallApplyLosses(ApplyLossesHandler fn, uintptr_t target, float losses, uintptr_t attacker, float* result, bool* skip) {
    DWORD code = 0;
    __try {
        *skip = fn(target, losses, attacker, result);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        *skip = false;
        return code ? code : 1;
    }
    return 0;
}

DWORD CallCanBuild(CanBuildDesignHandler fn, uintptr_t design, int region, CanBuildDesignArgs* args) {
    DWORD code = 0;
    __try {
        fn(design, region, args);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

DWORD CallDeclareWar(DeclareWarHandler fn, uintptr_t declarer, int pass, int target, int reverse, int noPenalty, bool* block) {
    DWORD code = 0;
    __try {
        *block = fn(declarer, pass, target, reverse, noPenalty);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        *block = false;
        return code ? code : 1;
    }
    return 0;
}

DWORD CallCompleteResearch(CompleteResearchHandler fn, uintptr_t region, uintptr_t node, bool* skip) {
    DWORD code = 0;
    __try {
        *skip = fn(region, node);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        *skip = false;
        return code ? code : 1;
    }
    return 0;
}

DWORD CallUnitAi(UnitAiWrapper fn, int slot, uintptr_t unit, uint64_t elapsed, UnitAiOriginal original) {
    DWORD code = 0;
    __try {
        fn(slot, unit, elapsed, original);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

DWORD CallComputeMove(ComputeMovementWrapper fn, uintptr_t unit, const uint64_t* args, ComputeMovementOriginal original,
                      uint64_t* result) {
    DWORD code = 0;
    __try {
        *result = fn(unit, args, original);
    } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return code ? code : 1;
    }
    return 0;
}

// ---------------------------------------------------------------- detours
uint64_t LoadGameDetour(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    InFlight guard;
    g_inLoad.fetch_add(1, std::memory_order_acq_rel);
    mods::detail::OnLoadGameEnter();
    const uint64_t r = Orig<LoadGameFn>(Hook::LoadGame)(a0, a1, a2, a3);
    g_inLoad.fetch_sub(1, std::memory_order_acq_rel);
    mods::detail::OnLoadGameExit();
    return r;
}

uint64_t CreateUnitDetour(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6) {
    InFlight guard;
    const uint64_t r = Orig<CreateUnitFn>(Hook::CreateUnit)(a0, a1, a2, a3, a4, a5, a6);
    if (const CreateUnitPostHandler fn = g_createPost.load(std::memory_order_acquire)) {
        if (SimContext())
            if (const DWORD code = CallCreatePost(fn, static_cast<uintptr_t>(r), static_cast<uintptr_t>(a0),
                                                  static_cast<uint32_t>(a3)))
                LogFault("CreateUnit", code);
    }
    return r;
}

float ApplyLossesDetour(uintptr_t target, float losses, uint64_t flag, float f4, uint64_t a5, uint64_t attacker) {
    InFlight guard;
    if (const ApplyLossesHandler fn = g_applyLosses.load(std::memory_order_acquire)) {
        if (SimContext()) {
            float result = 0.0f;
            bool skip = false;
            if (const DWORD code = CallApplyLosses(fn, target, losses, static_cast<uintptr_t>(attacker), &result, &skip))
                LogFault("ApplyLosses", code);
            else if (skip)
                return result;
        }
    }
    return Orig<ApplyLossesFn>(Hook::ApplyLosses)(target, losses, flag, f4, a5, attacker);
}

uint64_t CanBuildDetour(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                        uint64_t a7, uint64_t a8, uint64_t a9) {
    InFlight guard;
    CanBuildDesignArgs args{{a0, a1, a2, a3, a4, a5, a6, a7, a8, a9}};
    if (const CanBuildDesignHandler fn = g_canBuild.load(std::memory_order_acquire)) {
        // Any thread (UI build menu included): the handler is a pure ModState decision.
        if (g_inLoad.load(std::memory_order_acquire) == 0) {
            if (const DWORD code = CallCanBuild(fn, static_cast<uintptr_t>(a0), static_cast<int>(static_cast<uint32_t>(a3)), &args)) {
                LogFault("CanRegionBuildDesign", code);
                args = CanBuildDesignArgs{{a0, a1, a2, a3, a4, a5, a6, a7, a8, a9}};
            }
        }
    }
    const uint64_t* a = args.a;
    return Orig<CanBuildFn>(Hook::CanBuildDesign)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
}

uint64_t DeclareWarDetour(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    InFlight guard;
    if (const DeclareWarHandler fn = g_declareWar.load(std::memory_order_acquire)) {
        if (SimContext()) {
            bool block = false;
            if (const DWORD code = CallDeclareWar(fn, static_cast<uintptr_t>(a0), static_cast<int>(a1 & 0xFF),
                                                  static_cast<int>(static_cast<uint32_t>(a2)), static_cast<int>(a3 & 0xFF),
                                                  static_cast<int>(a4 & 0xFF), &block))
                LogFault("DeclareWar", code);
            else if (block)
                return 0;
        }
    }
    return Orig<DeclareWarFn>(Hook::DeclareWar)(a0, a1, a2, a3, a4);
}

uint64_t CompleteResearchDetour(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    InFlight guard;
    if (const CompleteResearchHandler fn = g_completeResearch.load(std::memory_order_acquire)) {
        if (SimContext()) {
            bool skip = false;
            if (const DWORD code = CallCompleteResearch(fn, static_cast<uintptr_t>(a0), static_cast<uintptr_t>(a1), &skip))
                LogFault("CompleteResearch", code);
            else if (skip)
                return 0;
        }
    }
    return Orig<CompleteResearchFn>(Hook::CompleteResearch)(a0, a1, a2, a3);
}

// Unit AI: one detour + one "original" thunk per slot. The thunk records that the wrapper called the
// game function, so a faulting wrapper is followed by the original call only if it had not run yet.
thread_local bool tl_aiCalled[kUnitAiCount] = {};

template <int S> void UnitAiThunk(uintptr_t unit, uint64_t elapsed) {
    tl_aiCalled[S] = true;
    Orig<UnitAiOriginal>(static_cast<Hook>(static_cast<int>(Hook::UnitAiLand) + S))(unit, elapsed);
}

template <int S> void UnitAiDetour(uintptr_t unit, uint64_t elapsed) {
    InFlight guard;
    const UnitAiOriginal orig = Orig<UnitAiOriginal>(static_cast<Hook>(static_cast<int>(Hook::UnitAiLand) + S));
    const UnitAiWrapper fn = g_unitAi.load(std::memory_order_acquire);
    if (!fn || !SimContext()) {
        orig(unit, elapsed);
        return;
    }
    const bool saved = tl_aiCalled[S];
    tl_aiCalled[S] = false;
    const DWORD code = CallUnitAi(fn, S, unit, elapsed, &UnitAiThunk<S>);
    const bool called = tl_aiCalled[S];
    tl_aiCalled[S] = saved;
    if (code) {
        LogFault("unit AI", code);
        if (!called) orig(unit, elapsed);
    }
}

thread_local bool tl_moveCalled = false;
thread_local uint64_t tl_moveResult = 0;

uint64_t ComputeMoveThunk(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    tl_moveCalled = true;
    tl_moveResult = Orig<ComputeMovementOriginal>(Hook::ComputeMovement)(a0, a1, a2, a3, a4, a5);
    return tl_moveResult;
}

uint64_t ComputeMoveDetour(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    InFlight guard;
    const ComputeMovementOriginal orig = Orig<ComputeMovementOriginal>(Hook::ComputeMovement);
    const ComputeMovementWrapper fn = g_computeMove.load(std::memory_order_acquire);
    if (!fn || !SimContext()) return orig(a0, a1, a2, a3, a4, a5);
    const uint64_t args[6] = {a0, a1, a2, a3, a4, a5};
    const bool saved = tl_moveCalled;
    tl_moveCalled = false;
    uint64_t r = 0;
    const DWORD code = CallComputeMove(fn, static_cast<uintptr_t>(a0), args, &ComputeMoveThunk, &r);
    const bool called = tl_moveCalled;
    tl_moveCalled = saved;
    if (code) {
        LogFault("ComputeMovement", code);
        return called ? tl_moveResult : orig(a0, a1, a2, a3, a4, a5);
    }
    return r;
}

void* const kDetours[kHooks] = {
    reinterpret_cast<void*>(&LoadGameDetour),
    reinterpret_cast<void*>(&CreateUnitDetour),
    reinterpret_cast<void*>(&ApplyLossesDetour),
    reinterpret_cast<void*>(&CanBuildDetour),
    reinterpret_cast<void*>(&DeclareWarDetour),
    reinterpret_cast<void*>(&CompleteResearchDetour),
    reinterpret_cast<void*>(&UnitAiDetour<0>),
    reinterpret_cast<void*>(&UnitAiDetour<1>),
    reinterpret_cast<void*>(&UnitAiDetour<2>),
    reinterpret_cast<void*>(&UnitAiDetour<3>),
    reinterpret_cast<void*>(&UnitAiDetour<4>),
    reinterpret_cast<void*>(&UnitAiDetour<5>),
    reinterpret_cast<void*>(&UnitAiDetour<6>),
    reinterpret_cast<void*>(&UnitAiDetour<7>),
    reinterpret_cast<void*>(&ComputeMoveDetour),
};

// ---------------------------------------------------------------- install helpers
bool HookExists(const char* name) {
    for (const hooks::Info& i : hooks::List())
        if (i.name == name) return true;
    return false;
}

uintptr_t Resolve(const SlotInfo& s) {
    if (sigs::Ok(s.sig)) return static_cast<uintptr_t>(sigs::Get(s.sig));
    if (s.sigFallback && sigs::Ok(s.sigFallback)) return static_cast<uintptr_t>(sigs::Get(s.sigFallback));
    return 0;
}

bool InstallOne(int i) {
    const SlotInfo& s = kSlots[i];
    const uintptr_t target = Resolve(s);
    g_target[i] = target;
    if (!target) {
        SC_INFO(kCh, "hook %s skipped: signature %s unresolved (feature off)", s.name, s.sig);
        return false;
    }
    const auto& m = mem::Game();
    if (m.textBegin && (target < m.textBegin || target >= m.textEnd)) {
        SC_ERROR(kCh, "hook %s skipped: %s = %p is outside .text", s.name, s.sig, reinterpret_cast<void*>(target));
        return false;
    }
    // A target shared with another hook (e.g. create_unit hooked elsewhere) cannot be detoured twice.
    for (int j = 0; j < i; ++j) {
        if (g_on[j].load() && g_target[j] == target) {
            SC_ERROR(kCh, "hook %s skipped: same address as %s", s.name, kSlots[j].name);
            return false;
        }
    }
    if (!HookExists(s.name) && !hooks::Create(s.name, target, kDetours[i], &g_orig[i])) return false;
    if (!g_orig[i]) {
        SC_ERROR(kCh, "hook %s: no trampoline", s.name);
        return false;
    }
    return hooks::Enable(s.name, true);
}

} // namespace

// ---------------------------------------------------------------- public API
bool Installed(Hook h) {
    const int i = static_cast<int>(h);
    return i >= 0 && i < kHooks && g_on[i].load(std::memory_order_acquire);
}

const char* HookName(Hook h) {
    const int i = static_cast<int>(h);
    return i >= 0 && i < kHooks ? kSlots[i].name : "ext.?";
}

uintptr_t Original(Hook h) {
    const int i = static_cast<int>(h);
    if (i < 0 || i >= kHooks) return 0;
    if (g_on[i].load(std::memory_order_acquire) && g_orig[i]) return reinterpret_cast<uintptr_t>(g_orig[i]);
    return g_target[i] ? g_target[i] : Resolve(kSlots[i]);
}

bool InLoadGame() { return g_inLoad.load(std::memory_order_acquire) > 0; }

void SetCreateUnitPostHandler(CreateUnitPostHandler fn) { g_createPost.store(fn, std::memory_order_release); }
void SetApplyLossesHandler(ApplyLossesHandler fn) { g_applyLosses.store(fn, std::memory_order_release); }
void SetCanBuildDesignHandler(CanBuildDesignHandler fn) { g_canBuild.store(fn, std::memory_order_release); }
void SetDeclareWarHandler(DeclareWarHandler fn) { g_declareWar.store(fn, std::memory_order_release); }
void SetCompleteResearchHandler(CompleteResearchHandler fn) { g_completeResearch.store(fn, std::memory_order_release); }
void SetUnitAiWrapper(UnitAiWrapper fn) { g_unitAi.store(fn, std::memory_order_release); }
void SetComputeMovementWrapper(ComputeMovementWrapper fn) { g_computeMove.store(fn, std::memory_order_release); }

} // namespace sc::game::ext

// ---------------------------------------------------------------- game::detail install / remove
namespace sc::game::detail {

void InstallExtHooks() {
    using namespace sc::game::ext;
    int on = 0;
    for (int i = 0; i < static_cast<int>(Hook::Count); ++i) {
        const bool ok = InstallOne(i);
        g_on[i].store(ok, std::memory_order_release);
        on += ok ? 1 : 0;
    }
    SC_INFO(kCh, "feature hooks: %d of %d installed", on, static_cast<int>(Hook::Count));
}

void RemoveExtHooks() {
    using namespace sc::game::ext;
    g_createPost = nullptr;
    g_applyLosses = nullptr;
    g_canBuild = nullptr;
    g_declareWar = nullptr;
    g_completeResearch = nullptr;
    g_unitAi = nullptr;
    g_computeMove = nullptr;
    for (int i = 0; i < static_cast<int>(Hook::Count); ++i)
        if (g_on[i].exchange(false)) hooks::Enable(kSlots[i].name, false);
    // Detours that are still running (sim thread; LoadGame may take seconds) must leave before unload.
    for (int i = 0; i < 3000 && g_inFlight.load(std::memory_order_acquire) > 0; ++i) Sleep(1);
    if (g_inFlight.load() > 0) SC_WARN(kCh, "Shutdown: %d feature detour(s) still running", g_inFlight.load());
}

} // namespace sc::game::detail
