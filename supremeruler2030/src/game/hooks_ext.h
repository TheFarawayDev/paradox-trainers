// Feature detours (FEATURES_SPEC 1.5). WP0 installs every detour once at game::Init; each forwards to
// a handler slot that an area work package fills from its registrar. With no handler set, or when the
// detour is called off the sim thread, or while a game is loading, the detour calls the original
// unchanged (CanRegionBuildDesign is the documented exception: its handler also runs off the sim thread,
// because the build menu calls it from UI code; that handler must be a pure ModState decision).
//
// Handlers run on the sim thread with the sim lock held, inside an SEH guard (a fault falls back to the
// original call). They must be deterministic: decide only from replicated state (mods::State(),
// RegionFlagsByIndex, game memory), never from UI / local-only state.
//
//   Hook (sig)                          handler setter              owner  purpose
//   LoadGame (load_game)                -                           WP0    InLoadGame() depth, post-load slice
//   CreateUnit (create_unit)            SetCreateUnitPostHandler    WP4    OneDayBuild
//   ApplyLosses (unit_apply_losses)     SetApplyLossesHandler       WP4    Invincible
//   CanRegionBuildDesign (can_build_design) SetCanBuildDesignHandler WP4   BuildAnyDesign
//   DeclareWar (declare_war / _fn)      SetDeclareWarHandler        WP3    war protection
//   CompleteResearch (complete_research) SetCompleteResearchHandler WP6    research locks
//   8 unit-AI functions (unit_ai_*)     SetUnitAiWrapper            WP4    FastMove, NoResupply
//   ComputeMovement (unit_compute_movement) SetComputeMovementWrapper WP4  FastMove
//
// Calling a hooked game function yourself (e.g. complete_research from an apply) goes through the
// detour. Use Original(...) to get the un-hooked entry (trampoline) when a handler must be bypassed.
#pragma once
#include <cstdint>

namespace sc::game::ext {

enum class Hook : uint8_t {
    LoadGame, CreateUnit, ApplyLosses, CanBuildDesign, DeclareWar, CompleteResearch,
    UnitAiLand, UnitAiMissile, UnitAiCat3, UnitAiCarried, UnitAiCat4a, UnitAiCat4b, UnitAi2Cat5, UnitAi2Other,
    ComputeMovement,
    Count
};
inline constexpr int kUnitAiCount = 8;   // UnitAiLand .. UnitAi2Other (slot = Hook - UnitAiLand)

bool        Installed(Hook h);       // detour active
const char* HookName(Hook h);        // "ext.apply_losses", ...
// Entry that bypasses the detour: the trampoline when installed, else the game address (0 if the sig
// did not resolve). Cast to the prototype documented below.
uintptr_t   Original(Hook h);

// ---------------------------------------------------------------- state
bool InLoadGame();                   // a LoadGame call is running (any thread)

// ---------------------------------------------------------------- handlers
// CreateUnit 6ECC20: Unit* (rcx region, dl bNew, r8d id, r9d design, [20] f32 str, [28] u32 hex, [30] u32 flags)
// Post-hook: called after the original with its result (may be 0). Not called while InLoadGame().
using CreateUnitPostHandler = void (*)(uintptr_t unit, uintptr_t region, uint32_t design);
void SetCreateUnitPostHandler(CreateUnitPostHandler fn);

// ApplyLosses 7E3C50: float (target rcx, losses xmm1, flag r8b, f4 xmm3, a5 [20], attacker [28]).
// Return true to skip the original and return *result instead (Invincible: *result = 0.0f).
using ApplyLossesHandler = bool (*)(uintptr_t target, float losses, uintptr_t attacker, float* result);
void SetApplyLossesHandler(ApplyLossesHandler fn);

// CanRegionBuildDesign 7A1560: bool (rcx Design*, edx, r8d, r9d regionIdx, [20] u8, [28] i32 arg6,
// [30] u8, [38] i32, [40] u8, [48] u8). The handler may rewrite args before the original runs
// (BuildAnyDesign: a[2] = 0x100, a[3] = -1, a[5] = -1, as the allunit bit does at 7A157D..7A15B9).
// Called on ANY thread (also the UI's build menu): pure decision, no writes to game memory.
struct CanBuildDesignArgs { uint64_t a[10]; };   // raw 64-bit argument slots in call order
using CanBuildDesignHandler = void (*)(uintptr_t design, int regionIndex, CanBuildDesignArgs* args);
void SetCanBuildDesignHandler(CanBuildDesignHandler fn);

// DeclareWar 6F39A0: (rcx declarer, dl pass, r8d target, r9b directReverse, [20] u8 noPenalty).
// Return true to block: the detour returns 0 without calling the original (both passes).
using DeclareWarHandler = bool (*)(uintptr_t declarer, int pass, int target, int directReverse, int noPenalty);
void SetDeclareWarHandler(DeclareWarHandler fn);

// CompleteResearch 6E3210: (rcx region, rdx node). Return true to skip the original (research lock:
// the handler sets node+0x20 / +0x24 |= 0x80000000 itself).
using CompleteResearchHandler = bool (*)(uintptr_t region, uintptr_t node);
void SetCompleteResearchHandler(CompleteResearchHandler fn);

// Unit AI 8 functions: void (rcx Unit*, edx elapsed). Wrapper: must call original(unit, elapsed)
// exactly once (snapshot before / restore after, toggle cheat bit 10 around the call...).
using UnitAiOriginal = void (*)(uintptr_t unit, uint64_t elapsed);
using UnitAiWrapper = void (*)(int slot, uintptr_t unit, uint64_t elapsed, UnitAiOriginal original);
void SetUnitAiWrapper(UnitAiWrapper fn);

// ComputeMovement 7EA230: void (rcx unit, edx hex, r8b, r9b, [20], [28] ptr) - six slots forwarded.
// Wrapper: must call original(a0..a5) exactly once and return its result.
using ComputeMovementOriginal = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
using ComputeMovementWrapper = uint64_t (*)(uintptr_t unit, const uint64_t args[6], ComputeMovementOriginal original);
void SetComputeMovementWrapper(ComputeMovementWrapper fn);

}
