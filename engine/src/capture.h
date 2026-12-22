// Capture hooks (internal): how the engine reads a pointer that no module global points to.
//
// A kind = capture signature (paradox/sigs.h) names a code site where a register holds the pointer,
// for example the entry of a member function that the game calls every frame with the object in
// rcx. The engine puts a 5-byte jump at the site that leads to a small code cave:
//
//   site:  E9 <rel32>            jmp cave          (the first 'steal' bytes; the rest become nops)
//   cave:  mov [slot], REG       the captured value          (mov does not change flags)
//          push rax
//          mov rax, [hits]
//          lea rax, [rax + 1]    the hit counter, without touching flags
//          mov [hits], rax
//          pop rax
//          <the stolen bytes>    whole, position independent instructions (checked by Paradox RE)
//          jmp site + steal
//
// Flags and registers: every instruction of the cave before the stolen bytes leaves the flags
// alone (mov, lea, push, pop), so it does not matter whether the stolen instructions or the code
// after them read flags set before the site. rax is saved and restored on the stack; Windows x64
// code keeps nothing below rsp (there is no red zone), so the push is safe at any site. The counter
// is not atomic: two threads in the cave at once can lose a count, and the engine only ever asks
// "did it change", so that is fine.
//
// In a 32-bit game the same cave uses 32-bit registers and absolute addresses (mov [slot], REG;
// push eax; mov eax, [hits]; lea eax, [eax + 1]; mov [hits], eax; pop eax). The slot and the counter
// stay 8 bytes wide with an upper half of 0, so everything that reads them is the same.
//
// The cave is two pages within 2 GB of the site: the code (execute/read once written) and the data
// (read/write): the slot, the hit counter and a small header that says which site the cave serves.
//
// Installing and removing happen with every thread of the game suspended, and only when no thread's
// instruction pointer is inside the bytes that change (otherwise the caller tries again a moment
// later). Before installing, the bytes at the site must still be exactly the ones the signature's
// pattern spells. Removing writes those bytes back, if the site still holds the engine's jump. The
// cave stays allocated for the life of the game process: a thread may still be inside it.
//
// Caves are found again. The header of the data page says which site a cave serves, so the next
// attach uses the same cave instead of allocating another one, and a hook that a trainer left in
// the game (it crashed or was killed while attached) is taken over: findCaves() lists the caves,
// and a site that holds the jump to one of them is treated as installed (see Engine::Impl).
#pragma once
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "paradox/cheatfile.h"
#include "paradox/process.h"
#include "paradox/sigs.h"

namespace paradox::detail {

constexpr size_t kCavePage = 0x1000;
constexpr size_t kCaveSize = 2 * kCavePage;             // code page, then data page
constexpr uint64_t kCaveSlotOffset = kCavePage;         // u64: the captured register
constexpr uint64_t kCaveHitsOffset = kCavePage + 8;     // u64: times the site has run
constexpr uint64_t kCaveMagicOffset = kCavePage + 16;   // u64 kCaveMagic, then the site address (u64),
                                                        // steal (u32), register (u32), original bytes
constexpr uint64_t kCaveMagic = 0x3154504143584450ull;  // "PDXCAPT1"

struct CaptureHook {
    std::string name;            // signature name
    CaptureSpec spec;
    uint64_t site = 0;           // absolute address of the site
    uint64_t cave = 0;           // 0 until allocated
    bool wanted = false;         // a cheat uses it (only those are ever installed)
    bool installed = false;
    bool broken = false;         // do not try again (the site is not what the signature says)
    std::string error;           // why it is not installed (technical, for the log)
    int failures = 0;            // install attempts that failed in a row
    std::chrono::steady_clock::time_point lastTry{};
    int reported = -1;           // the state the engine last told the UI about
    // What the engine has seen of it (see Engine::Impl::sampleHook).
    uint64_t pointer = 0;        // last captured value
    uint64_t hits = 0;           // last counter value read
    bool fired = false;          // the counter has been seen to move since the hook went in
    std::chrono::steady_clock::time_point lastAdvance{};   // when it was last seen to move
    std::chrono::steady_clock::time_point seenRunning{};   // when the engine last watched the site run
                                                            // (Engine::Impl::awaitHit), for writes
};

enum class HookResult : uint8_t {
    Ok,
    Busy,     // a thread is inside the bytes to change, or the threads could not be suspended: try again
    Failed,   // see 'err'; CaptureHook::broken says whether trying again makes sense
};

// The code of a cave at 'cave' for a hook at 'site', in a 32-bit or 64-bit game (exposed for tests).
std::vector<uint8_t> buildCaveCode(uint64_t cave, uint64_t site, const CaptureSpec& spec, bool is32 = false);
// The bytes that replace the stolen bytes at the site: jmp cave, then nops.
std::vector<uint8_t> buildSiteJump(uint64_t cave, uint64_t site, int steal);

// ---------------------------------------------------------------- patches with a code cave
// A patch cheat with "cave" (CHEAT_FILE.md): the 'original' bytes at the site become a jump to a
// cave whose code the cheat file writes (paradox::CaveToken). The cave's data page holds one u64,
// the slot, that the engine keeps filled with the cheat's value (0 while the value is not there),
// then the bytes the jump replaced (u32 count at slot + 8, the bytes at slot + 12): "original" may
// leave bytes open (??), so these are the ones put back, and the ones @N copies into the cave.
// Install and remove work like a capture: every thread suspended, no thread inside the bytes that
// change, and the site must hold exactly the original bytes (or the jump, to remove).
// 'slot' in the cave's code is what a memory operand without registers needs to reach the slot: a
// rel32 in a 64-bit game, the address itself in a 32-bit one.
constexpr uint64_t kPatchSlotOffset = kCavePage;
std::vector<uint8_t> buildPatchCave(uint64_t cave, uint64_t site, const std::vector<CaveToken>& code,
                                    const std::vector<uint8_t>& actual, bool is32 = false);
// The cave the site jumps to when it holds this cave patch already (an earlier attach), else 0.
uint64_t patchCaveAt(const Process& proc, uint64_t site, size_t steal, const std::vector<CaveToken>& code);
HookResult installPatchCave(Process& proc, uint64_t site, const Cheat& c, uint64_t& cave, std::string& err);
HookResult removePatchCave(Process& proc, uint64_t site, const Cheat& c, uint64_t cave, std::string& err);

// A cave found in the game, as its header describes it.
struct FoundCave {
    uint64_t cave = 0, site = 0;
    int steal = 0, reg = 0;
    std::vector<uint8_t> original;
};
// Every intact cave within reach of 'anchor' (the module base). Needs proc.enableWrite().
std::vector<FoundCave> findCaves(const Process& proc, uint64_t anchor);
// True when 'c' is the cave of this site and signature.
bool caveServes(const FoundCave& c, uint64_t site, const CaptureSpec& spec);
// True when the site holds the jump to the cave (the hook is in).
bool siteJumpsTo(const Process& proc, uint64_t site, uint64_t cave, int steal);

// One attempt to install (allocates the cave unless hook.cave is set). Needs proc.enableWrite().
HookResult installCapture(Process& proc, CaptureHook& hook, std::string& err);
// One attempt to restore the site. Ok also when there is nothing to do.
HookResult removeCapture(Process& proc, CaptureHook& hook, std::string& err);
// The captured value and the hit counter.
bool readCapture(const Process& proc, const CaptureHook& hook, uint64_t& pointer, uint64_t& hits);

}  // namespace paradox::detail
