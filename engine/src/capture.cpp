// Capture hooks: see capture.h.
#include "capture.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <set>

#include "util.h"

namespace paradox::detail {

namespace {

// Every thread of a process, suspended for as long as this object lives.
class SuspendedThreads {
public:
    explicit SuspendedThreads(const Process& proc)
    {
        const uint32_t pid = proc.pid();
        if (pid == 0 || pid == GetCurrentProcessId()) {
            error_ = "refusing to suspend this process";
            return;
        }
        // Threads can start while we work: take snapshots until one shows no thread we have not
        // suspended yet. (A thread created by an already suspended thread cannot appear, so this ends.)
        std::set<DWORD> seen;
        for (int round = 0; round < 16; ++round) {
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snap == INVALID_HANDLE_VALUE) {
                error_ = format("cannot list the game's threads (Windows error %lu)", GetLastError());
                return;
            }
            bool added = false;
            THREADENTRY32 te{};
            te.dwSize = sizeof te;
            if (Thread32First(snap, &te)) {
                do {
                    if (te.th32OwnerProcessID != pid || seen.count(te.th32ThreadID)) continue;
                    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE,
                                          te.th32ThreadID);
                    if (!h) {
                        if (GetLastError() == ERROR_ACCESS_DENIED) {
                            error_ = "cannot open a thread of the game (access denied)";
                            CloseHandle(snap);
                            return;
                        }
                        seen.insert(te.th32ThreadID);   // gone already
                        continue;
                    }
                    if (SuspendThread(h) == static_cast<DWORD>(-1)) {
                        CloseHandle(h);   // exiting
                        seen.insert(te.th32ThreadID);
                        continue;
                    }
                    seen.insert(te.th32ThreadID);
                    threads_.push_back(h);
                    added = true;
                } while (Thread32Next(snap, &te));
            }
            CloseHandle(snap);
            if (!added) break;
        }
        if (threads_.empty()) {
            error_ = "the game has no threads to suspend";
            return;
        }
        // GetThreadContext waits until the thread is really stopped, and gives its instruction pointer.
        for (HANDLE h : threads_) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            rips_.push_back(GetThreadContext(h, &ctx) ? ctx.Rip : 0);
            if (!proc.is32Bit()) continue;
            // A 32-bit game: a thread inside a system call shows 64-bit code above, and this is where
            // its own code goes on.
            WOW64_CONTEXT ctx32{};
            ctx32.ContextFlags = WOW64_CONTEXT_CONTROL;
            if (Wow64GetThreadContext(h, &ctx32)) rips_.push_back(ctx32.Eip);
        }
        ok_ = true;
    }
    ~SuspendedThreads()
    {
        for (HANDLE h : threads_) {
            ResumeThread(h);
            CloseHandle(h);
        }
    }
    SuspendedThreads(const SuspendedThreads&) = delete;
    SuspendedThreads& operator=(const SuspendedThreads&) = delete;

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }
    bool anyRipIn(uint64_t begin, uint64_t end) const
    {
        return std::any_of(rips_.begin(), rips_.end(), [&](uint64_t r) { return r >= begin && r < end; });
    }

private:
    std::vector<HANDLE> threads_;
    std::vector<uint64_t> rips_;
    bool ok_ = false;
    std::string error_;
};

void put32(std::vector<uint8_t>& out, int64_t v)
{
    const int32_t x = static_cast<int32_t>(v);
    const size_t at = out.size();
    out.resize(at + 4);
    std::memcpy(out.data() + at, &x, 4);
}

std::string hexBytes(const std::vector<uint8_t>& b)
{
    std::string out;
    for (size_t i = 0; i < b.size(); ++i) out += format(i ? " %02X" : "%02X", b[i]);
    return out;
}

}  // namespace

std::vector<uint8_t> buildCaveCode(uint64_t cave, uint64_t site, const CaptureSpec& spec, bool is32)
{
    std::vector<uint8_t> c;
    const uint64_t slot = cave + kCaveSlotOffset, hits = cave + kCaveHitsOffset;
    // rip-relative displacement of 'target' for an instruction whose disp32 ends at the current end + 4
    auto rel = [&](uint64_t target) { put32(c, static_cast<int64_t>(target - (cave + c.size() + 4))); };
    const int reg = spec.reg;
    if (is32) {
        const auto abs = [&](uint64_t target) { put32(c, static_cast<int64_t>(target)); };
        c.push_back(0x89);                              // mov [slot], REG
        c.push_back(static_cast<uint8_t>(0x05 | ((reg & 7) << 3)));
        abs(slot);
        c.push_back(0x50);                              // push eax
        c.push_back(0xA1);                              // mov eax, [hits]
        abs(hits);
        c.insert(c.end(), {0x8D, 0x40, 0x01});          // lea eax, [eax + 1]
        c.push_back(0xA3);                              // mov [hits], eax
        abs(hits);
        c.push_back(0x58);                              // pop eax
        c.insert(c.end(), spec.original.begin(), spec.original.end());
        c.push_back(0xE9);                              // jmp site + steal
        rel(site + static_cast<uint64_t>(spec.steal));
        return c;
    }
    // mov [rip + slot], REG
    c.push_back(static_cast<uint8_t>(0x48 | (reg >= 8 ? 0x04 : 0x00)));
    c.push_back(0x89);
    c.push_back(static_cast<uint8_t>(0x05 | ((reg & 7) << 3)));
    rel(slot);
    c.push_back(0x50);                                  // push rax
    c.insert(c.end(), {0x48, 0x8B, 0x05});              // mov rax, [rip + hits]
    rel(hits);
    c.insert(c.end(), {0x48, 0x8D, 0x40, 0x01});        // lea rax, [rax + 1]
    c.insert(c.end(), {0x48, 0x89, 0x05});              // mov [rip + hits], rax
    rel(hits);
    c.push_back(0x58);                                  // pop rax
    c.insert(c.end(), spec.original.begin(), spec.original.end());   // the stolen instructions
    c.push_back(0xE9);                                  // jmp site + steal
    rel(site + static_cast<uint64_t>(spec.steal));
    return c;
}

std::vector<uint8_t> buildSiteJump(uint64_t cave, uint64_t site, int steal)
{
    std::vector<uint8_t> j;
    j.push_back(0xE9);
    put32(j, static_cast<int64_t>(cave - (site + 5)));
    j.resize(static_cast<size_t>(steal), 0x90);
    return j;
}

bool readCapture(const Process& proc, const CaptureHook& hook, uint64_t& pointer, uint64_t& hits)
{
    uint64_t buf[2] = {};
    if (!hook.cave || !proc.read(hook.cave + kCaveSlotOffset, buf, sizeof buf)) return false;
    pointer = buf[0];
    hits = buf[1];
    return true;
}

std::vector<FoundCave> findCaves(const Process& proc, uint64_t anchor)
{
    std::vector<FoundCave> out;
    constexpr uint64_t kReach = 0x80000000ull;
    constexpr uint32_t kPrivate = MEM_PRIVATE;
    uint64_t at = anchor > kReach + 0x10000 ? anchor - kReach : 0x10000;
    const uint64_t end = anchor + kReach;
    while (at < end) {
        Process::Region r;
        if (!proc.queryRegion(at, r) || r.base + r.size <= at) break;
        at = r.base + r.size;
        // the data page of a cave: one read/write page, the second page of a private allocation
        if (r.state != MEM_COMMIT || r.type != kPrivate || r.protect != PAGE_READWRITE || r.size != kCavePage ||
            r.base != r.allocationBase + kCavePage)
            continue;
        uint8_t header[32 + kCaptureMaxSteal] = {};
        if (!proc.read(r.base + (kCaveMagicOffset - kCavePage), header, sizeof header)) continue;
        uint64_t magic = 0;
        uint32_t steal = 0, reg = 0;
        FoundCave c;
        std::memcpy(&magic, header, 8);
        std::memcpy(&c.site, header + 8, 8);
        std::memcpy(&steal, header + 16, 4);
        std::memcpy(&reg, header + 20, 4);
        if (magic != kCaveMagic || steal < static_cast<uint32_t>(kCaptureMinSteal) || steal > static_cast<uint32_t>(kCaptureMaxSteal) || reg > 15)
            continue;
        c.cave = r.allocationBase;
        c.steal = static_cast<int>(steal);
        c.reg = static_cast<int>(reg);
        c.original.assign(header + 32, header + 32 + steal);
        // the code page must be exactly the code this engine would write
        CaptureSpec spec;
        spec.reg = c.reg;
        spec.steal = c.steal;
        spec.original = c.original;
        const std::vector<uint8_t> want = buildCaveCode(c.cave, c.site, spec, proc.is32Bit());
        std::vector<uint8_t> have(want.size());
        Process::Region code;
        if (!proc.queryRegion(c.cave, code) || code.protect != PAGE_EXECUTE_READ || !proc.read(c.cave, have.data(), have.size()) || have != want)
            continue;
        out.push_back(std::move(c));
    }
    return out;
}

bool caveServes(const FoundCave& c, uint64_t site, const CaptureSpec& spec)
{
    return c.site == site && c.steal == spec.steal && c.reg == spec.reg && c.original == spec.original;
}

bool siteJumpsTo(const Process& proc, uint64_t site, uint64_t cave, int steal)
{
    const std::vector<uint8_t> jump = buildSiteJump(cave, site, steal);
    std::vector<uint8_t> have(jump.size());
    return proc.read(site, have.data(), have.size()) && have == jump;
}

HookResult installCapture(Process& proc, CaptureHook& hook, std::string& err)
{
    err.clear();
    if (hook.installed) return HookResult::Ok;
    const CaptureSpec& spec = hook.spec;
    const size_t n = static_cast<size_t>(spec.steal);
    if (spec.reg < 0 || spec.reg > (proc.is32Bit() ? 7 : 15) || n < static_cast<size_t>(kCaptureMinSteal) || spec.original.size() != n || !hook.site) {
        hook.broken = true;
        err = "the capture signature is not valid";
        return HookResult::Failed;
    }
    std::vector<uint8_t> have(n);
    auto siteIsOriginal = [&]() {
        if (!proc.read(hook.site, have.data(), n)) {
            err = "cannot read the capture site";
            return false;
        }
        if (have != spec.original) {
            hook.broken = true;
            err = "the code at the capture site is " + hexBytes(have) + ", not " + hexBytes(spec.original) +
                  " (another tool has changed it, or the game version differs)";
            return false;
        }
        return true;
    };
    if (!siteIsOriginal()) return HookResult::Failed;

    if (!hook.cave) {
        uint64_t cave = 0;
        if (!proc.allocNear(hook.site, kCaveSize, cave, err)) return HookResult::Failed;
        // data page: slot and counter start at 0; the header says what the cave is for
        std::vector<uint8_t> header(32 + n);
        const uint32_t steal32 = static_cast<uint32_t>(n), reg32 = static_cast<uint32_t>(spec.reg);
        std::memcpy(header.data(), &kCaveMagic, 8);
        std::memcpy(header.data() + 8, &hook.site, 8);
        std::memcpy(header.data() + 16, &steal32, 4);
        std::memcpy(header.data() + 20, &reg32, 4);
        std::memcpy(header.data() + 32, spec.original.data(), n);
        const std::vector<uint8_t> code = buildCaveCode(cave, hook.site, spec, proc.is32Bit());
        if (!proc.write(cave, code.data(), code.size()) || !proc.write(cave + kCaveMagicOffset, header.data(), header.size())) {
            err = "cannot write the code cave";
            return HookResult::Failed;
        }
        if (!proc.protect(cave, kCavePage, PAGE_EXECUTE_READ, err)) return HookResult::Failed;
        hook.cave = cave;
    } else {
        // a cave of an earlier attach: what it captured then does not count now
        const uint64_t zero[2] = {0, 0};
        if (!proc.write(hook.cave + kCaveSlotOffset, zero, sizeof zero)) {
            err = "cannot write the code cave";
            return HookResult::Failed;
        }
    }
    // The cave must be in rel32 reach of the site (allocNear guarantees it; check the arithmetic anyway).
    const int64_t reach = static_cast<int64_t>(hook.cave - (hook.site + 5));
    if (reach > INT32_MAX || reach < INT32_MIN) {
        hook.broken = true;
        err = "the code cave is out of reach of the site";
        return HookResult::Failed;
    }
    const std::vector<uint8_t> jump = buildSiteJump(hook.cave, hook.site, spec.steal);
    {
        SuspendedThreads frozen(proc);
        if (!frozen.ok()) {
            err = frozen.error();
            return HookResult::Busy;
        }
        // A thread at the first byte has not run any of the stolen bytes yet and will take the jump.
        if (frozen.anyRipIn(hook.site + 1, hook.site + n)) {
            err = "a thread is inside the capture site";
            return HookResult::Busy;
        }
        if (!siteIsOriginal()) return HookResult::Failed;
        if (!proc.writeCode(hook.site, jump.data(), jump.size(), err)) return HookResult::Failed;
        if (!proc.read(hook.site, have.data(), n) || have != jump) {
            // put it back as well as we can before the threads run again
            std::string ignore;
            proc.writeCode(hook.site, spec.original.data(), n, ignore);
            err = "the jump at the capture site did not stick";
            return HookResult::Failed;
        }
    }
    hook.installed = true;
    hook.pointer = hook.hits = 0;
    hook.fired = false;
    hook.seenRunning = {};
    return HookResult::Ok;
}

HookResult removeCapture(Process& proc, CaptureHook& hook, std::string& err)
{
    err.clear();
    if (!hook.installed) return HookResult::Ok;
    const size_t n = static_cast<size_t>(hook.spec.steal);
    const std::vector<uint8_t> jump = buildSiteJump(hook.cave, hook.site, hook.spec.steal);
    SuspendedThreads frozen(proc);
    if (!frozen.ok()) {
        err = frozen.error();
        return HookResult::Busy;
    }
    // Nothing runs the nops after the jump (the cave returns behind them), but be sure.
    if (frozen.anyRipIn(hook.site + 1, hook.site + n)) {
        err = "a thread is inside the capture site";
        return HookResult::Busy;
    }
    std::vector<uint8_t> have(n);
    if (!proc.read(hook.site, have.data(), n)) {
        err = "cannot read the capture site";
        return HookResult::Failed;
    }
    if (have == hook.spec.original) {
        hook.installed = false;
        return HookResult::Ok;
    }
    if (have != jump) {
        hook.installed = false;   // not ours any more: leave it alone
        err = "the code at the capture site is " + hexBytes(have) + ", not the engine's jump; left as it is";
        return HookResult::Failed;
    }
    if (!proc.writeCode(hook.site, hook.spec.original.data(), n, err)) return HookResult::Failed;
    hook.installed = false;
    return HookResult::Ok;
}

std::vector<uint8_t> buildPatchCave(uint64_t cave, uint64_t site, const std::vector<CaveToken>& code, const std::vector<uint8_t>& actual,
                                    bool is32)
{
    std::vector<uint8_t> c;
    for (size_t i = 0; i < code.size();) {
        const CaveToken& t = code[i];
        if (t.kind == CaveToken::Kind::Byte || t.kind == CaveToken::Kind::SiteByte) {
            const size_t at = static_cast<size_t>(t.n);
            c.push_back(t.kind == CaveToken::Kind::Byte ? static_cast<uint8_t>(t.n) : at < actual.size() ? actual[at] : 0xCC);
            ++i;
            continue;
        }
        const uint64_t target = t.kind == CaveToken::Kind::Slot ? cave + kPatchSlotOffset : site + static_cast<uint64_t>(t.n);
        if (is32 && t.kind == CaveToken::Kind::Slot) put32(c, static_cast<int64_t>(target));   // the address itself
        else put32(c, static_cast<int64_t>(target - (cave + c.size() + 4)));
        i += 4;   // both take four tokens
    }
    return c;
}

namespace {
// The bytes a cave patch replaced, as its data page keeps them (u32 count at +8, the bytes at +12).
bool patchCaveOriginal(const Process& proc, uint64_t cave, size_t n, std::vector<uint8_t>& actual)
{
    uint32_t count = 0;
    actual.assign(n, 0);
    return proc.read(cave + kPatchSlotOffset + 8, &count, sizeof count) && count == n &&
           proc.read(cave + kPatchSlotOffset + 12, actual.data(), n);
}
}  // namespace

uint64_t patchCaveAt(const Process& proc, uint64_t site, size_t steal, const std::vector<CaveToken>& code)
{
    std::vector<uint8_t> have(steal);
    if (steal < 5 || !proc.read(site, have.data(), steal) || have[0] != 0xE9) return 0;
    int32_t rel = 0;
    std::memcpy(&rel, have.data() + 1, 4);
    const uint64_t cave = site + 5 + static_cast<int64_t>(rel);
    if (buildSiteJump(cave, site, static_cast<int>(steal)) != have) return 0;
    std::vector<uint8_t> actual;
    if (!patchCaveOriginal(proc, cave, steal, actual)) return 0;
    const std::vector<uint8_t> want = buildPatchCave(cave, site, code, actual, proc.is32Bit());
    std::vector<uint8_t> got(want.size());
    Process::Region r;
    if (!proc.queryRegion(cave, r) || r.protect != PAGE_EXECUTE_READ || !proc.read(cave, got.data(), got.size()) || got != want) return 0;
    return cave;
}

HookResult installPatchCave(Process& proc, uint64_t site, const Cheat& c, uint64_t& cave, std::string& err)
{
    err.clear();
    const size_t n = c.original.size();
    if (n < 5 || n > 32 || c.cave.empty() || c.cave.size() > kCavePage - 64 || !site) {
        err = "the cave patch is not valid";
        return HookResult::Failed;
    }
    std::vector<uint8_t> have(n);
    auto siteIsOriginal = [&]() {
        if (!proc.read(site, have.data(), n)) {
            err = "cannot read the patch site";
            return false;
        }
        if (!originalMatches(c, have)) {
            err = "the code at the patch site is " + hexBytes(have) + ", not " + hexBytes(c.original);
            return false;
        }
        return true;
    };
    if (!siteIsOriginal()) return HookResult::Failed;
    const std::vector<uint8_t> actual = have;   // the bytes to put back, and the ones @N copies
    if (cave) {
        // a cave of an earlier attach serves only when it was made for the same bytes
        std::vector<uint8_t> kept;
        if (!patchCaveOriginal(proc, cave, n, kept) || kept != actual) cave = 0;
    }
    if (!cave) {
        uint64_t at = 0;
        if (!proc.allocNear(site, kCaveSize, at, err)) return HookResult::Failed;
        const std::vector<uint8_t> bytes = buildPatchCave(at, site, c.cave, actual, proc.is32Bit());
        const uint32_t count = static_cast<uint32_t>(n);
        if (!proc.write(at, bytes.data(), bytes.size()) || !proc.write(at + kPatchSlotOffset + 8, &count, sizeof count) ||
            !proc.write(at + kPatchSlotOffset + 12, actual.data(), n)) {
            err = "cannot write the code cave";
            return HookResult::Failed;
        }
        if (!proc.protect(at, kCavePage, PAGE_EXECUTE_READ, err)) return HookResult::Failed;
        cave = at;
    }
    const uint64_t zero = 0;   // the slot starts empty: the engine fills it while the cheat is on
    if (!proc.write(cave + kPatchSlotOffset, &zero, sizeof zero)) {
        err = "cannot write the code cave";
        return HookResult::Failed;
    }
    const int64_t reach = static_cast<int64_t>(cave - (site + 5));
    if (reach > INT32_MAX || reach < INT32_MIN) {
        err = "the code cave is out of reach of the site";
        return HookResult::Failed;
    }
    const std::vector<uint8_t> jump = buildSiteJump(cave, site, static_cast<int>(n));
    SuspendedThreads frozen(proc);
    if (!frozen.ok()) {
        err = frozen.error();
        return HookResult::Busy;
    }
    if (frozen.anyRipIn(site + 1, site + n)) {
        err = "a thread is inside the patch site";
        return HookResult::Busy;
    }
    if (!siteIsOriginal() || have != actual) return HookResult::Failed;
    if (!proc.writeCode(site, jump.data(), jump.size(), err)) return HookResult::Failed;
    if (!proc.read(site, have.data(), n) || have != jump) {
        std::string ignore;
        proc.writeCode(site, actual.data(), n, ignore);
        err = "the jump at the patch site did not stick";
        return HookResult::Failed;
    }
    return HookResult::Ok;
}

HookResult removePatchCave(Process& proc, uint64_t site, const Cheat& c, uint64_t cave, std::string& err)
{
    err.clear();
    const size_t n = c.original.size();
    std::vector<uint8_t> have(n);
    if (!proc.read(site, have.data(), n)) {
        err = "cannot read the patch site";
        return HookResult::Failed;
    }
    if (originalMatches(c, have)) return HookResult::Ok;
    std::vector<uint8_t> actual;
    if (!cave || have != buildSiteJump(cave, site, static_cast<int>(n)) || !patchCaveOriginal(proc, cave, n, actual) ||
        !originalMatches(c, actual)) {
        err = "the code at the patch site is " + hexBytes(have) + ", not the engine's jump; left as it is";
        return HookResult::Failed;
    }
    SuspendedThreads frozen(proc);
    if (!frozen.ok()) {
        err = frozen.error();
        return HookResult::Busy;
    }
    if (frozen.anyRipIn(site + 1, site + n)) {
        err = "a thread is inside the patch site";
        return HookResult::Busy;
    }
    // The slot goes back to 0 first, so a thread still inside the cave finds nothing to act on.
    const uint64_t zero = 0;
    proc.write(cave + kPatchSlotOffset, &zero, sizeof zero);
    if (!proc.writeCode(site, actual.data(), n, err)) return HookResult::Failed;
    return HookResult::Ok;
}

}  // namespace paradox::detail
