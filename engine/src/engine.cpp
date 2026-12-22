// The engine: see paradox/engine.h for the API, the threading model and the safety rules.
#include "paradox/engine.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "capture.h"
#include "paradox/hotkeys.h"
#include "paradox/inject.h"
#include "paradox/process.h"
#include "util.h"

namespace paradox {

using detail::format;
using Clock = std::chrono::steady_clock;

const char* engineStateName(EngineState s)
{
    switch (s) {
    case EngineState::Stopped: return "stopped";
    case EngineState::BadFile: return "bad file";
    case EngineState::Waiting: return "waiting";
    case EngineState::Attached: return "attached";
    case EngineState::Refused: return "refused";
    case EngineState::Detached: return "detached";
    }
    return "?";
}

namespace {

bool processExists(uint32_t pid)   // Toolhelp snapshot: does not open the process
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == pid) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

std::string bytesText(const std::vector<uint8_t>& b)
{
    std::string out;
    for (size_t i = 0; i < b.size(); ++i) out += format(i ? " %02X" : "%02X", b[i]);
    return out;
}

double clampD(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

using detail::CaptureHook;
using detail::HookResult;

// What a capture hook is doing, as the UI sees it.
enum class CaptureState : int { Off, Hooking, Failed, Waiting, Live, Stale };

constexpr int kHookGiveUpAfter = 20;   // failed install attempts before the value reads "cannot be read"

CaptureState hookState(const CaptureHook& h, Clock::time_point now)
{
    if (!h.wanted) return CaptureState::Off;
    if (!h.installed) return h.broken || h.failures >= kHookGiveUpAfter ? CaptureState::Failed : CaptureState::Hooking;
    if (!h.fired || h.pointer == 0) return CaptureState::Waiting;
    if (h.spec.liveMs > 0 && now - h.lastAdvance > std::chrono::milliseconds(h.spec.liveMs)) return CaptureState::Stale;
    return CaptureState::Live;
}

// Installs a hook, trying again for a moment while a thread is inside the site. Returns true when
// it is in; otherwise hook.error says why and hook.failures counts.
bool tryInstall(Process& proc, CaptureHook& h, int attempts)
{
    std::string err;
    if (!proc.enableWrite(err)) {
        h.error = err;
        ++h.failures;
        return false;
    }
    HookResult r = HookResult::Busy;
    for (int i = 0; i < attempts && r == HookResult::Busy; ++i) {
        if (i) Sleep(5);
        r = detail::installCapture(proc, h, err);
    }
    h.lastTry = Clock::now();
    if (r == HookResult::Ok) {
        h.error.clear();
        h.failures = 0;
        return true;
    }
    h.error = err;
    ++h.failures;
    return false;
}

}  // namespace

// ============================================================================ Impl
struct Engine::Impl {
    struct Session {
        Process proc;
        ModuleInfo module;
        std::vector<ModuleInfo> modules;
        ModuleImage image;
        std::map<std::string, SigResult> sigs;   // by lower-case name
        BuildCheck build = BuildCheck::Unknown;
        std::string buildLabel;
        uint32_t timestamp = 0, sizeOfImage = 0;
        std::string exePath;
        std::vector<CaptureHook> hooks;                       // one per capture signature that resolved
        std::map<std::string, std::string> patchConflicts;    // cheat id -> why its patch cannot be used
        std::map<std::string, uint64_t> patchCaves;           // cheat id -> its code cave (patches with "cave")
        std::vector<std::string> notes;                       // for the log, written while attaching
        uint64_t helper = 0;                                  // the in-game helper's shared block (trainer.plugin)
        std::string helperError;                              // why there is none, for the player

        ~Session() { removeHooks(); }   // a session never goes away with its hooks still in the game

        // Restores the code at every hooked site (when the game is still running). Returns log lines.
        std::vector<std::string> removeHooks()
        {
            std::vector<std::string> out;
            const bool alive = proc.isOpen() && proc.isRunning();
            for (CaptureHook& h : hooks) {
                if (!h.installed) continue;
                if (!alive) {
                    h.installed = false;
                    continue;
                }
                std::string err;
                HookResult r = HookResult::Busy;
                for (int i = 0; i < 200 && r == HookResult::Busy; ++i) {
                    if (i) Sleep(5);
                    r = detail::removeCapture(proc, h, err);
                }
                out.push_back(r == HookResult::Ok ? "capture " + h.name + ": removed, the original code is back"
                                                  : "capture " + h.name + ": could not remove the hook: " + err);
            }
            return out;
        }
    };

    enum class AttachOutcome { Attached, Refused, Retry };

    struct CheatRt {
        bool on = false;
        Scalar frozen;
        int selected = -1;
        std::optional<double> controlValue;
        std::string lastError;
        bool available = false;
        bool waiting = false;
        std::string reason;
        std::string hotkey;
        std::string hotkeyStatus = "off";
        int hotkeyId = 0;
        // Set up before the cheat could run; applyArmed() does it when it can.
        bool armed = false;
        std::optional<double> armedNumber;
        int armedOption = -1;
        int armFailures = 0;

        bool anyArmed() const { return armed || armedNumber || armedOption >= 0; }
        void disarm()
        {
            armed = false;
            armedNumber.reset();
            armedOption = -1;
            armFailures = 0;
        }
    };

    explicit Impl(EngineOptions o) : opt(std::move(o)), file(std::make_unique<CheatFile>()) {}

    EngineOptions opt;
    std::unique_ptr<CheatFile> file;
    std::vector<Problem> fileProblems;
    bool fileOk = false;
    std::map<std::string, ValueResolver::Def> defs;
    std::vector<std::pair<std::string, std::vector<std::string>>> usedSigs;   // name -> users
    std::vector<std::set<std::string>> cheatNeeds;   // per cheat: the signatures its value goes through
    std::set<std::string> cheatSigs;   // lower-case names of the signatures that cheats need, through their values
    int writeBudgetMs = 0;             // > 0 while an address is evaluated in order to write to it: how
                                       // long captureValue may wait for the capture site to run

    mutable std::mutex mu;
    std::condition_variable cv;
    std::thread thread;
    bool started = false;
    bool stopping = false;

    EngineState state = EngineState::Stopped;
    std::string message;
    uint32_t targetPid = 0;
    bool wantAttach = true;
    uint32_t refusedPid = 0;
    std::string refusedWhy;
    std::string antiCheat;
    int attachCount = 0;
    bool onlineSession = false;
    uint64_t revision = 1;
    std::deque<std::string> log;
    Clock::time_point lastSearch{}, lastSafety{}, lastRefresh{};
    uint64_t attachGeneration = 0;   // bumps on setTargetPid/detach so a stale attach is dropped

    std::unique_ptr<Session> session;
    std::vector<SignatureState> sigStates;
    std::vector<CheatRt> rt;

    std::mutex hkMu;   // serialises hotkey registration (never held with 'mu' while calling the manager)
    HotkeyManager hotkeys;

    // ------------------------------------------------------------------ helpers (mu held)
    void bump() { ++revision; }

    void addLog(const std::string& msg)
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        log.push_back(format("%02u:%02u:%02u %s", t.wHour, t.wMinute, t.wSecond, msg.c_str()));
        while (log.size() > 200) log.pop_front();
        bump();
    }

    void setState(EngineState s, const std::string& msg)
    {
        if (state != s || message != msg) {
            state = s;
            message = msg;
            bump();
        }
    }

    bool blocked() const { return onlineSession && file->trainer.multiplayer == Multiplayer::Blocked; }

    int cheatIndex(const std::string& id) const
    {
        for (size_t i = 0; i < file->cheats.size(); ++i)
            if (file->cheats[i].id == id) return static_cast<int>(i);
        return -1;
    }

    const SigResult* findSig(const std::string& name) const
    {
        if (!session) return nullptr;
        auto it = session->sigs.find(detail::lower(name));
        return it == session->sigs.end() ? nullptr : &it->second;
    }

    uint64_t sigValue(const std::string& name)
    {
        const SigResult* r = findSig(name);
        if (!r) throw ExprError("signature " + name + " is not in the sigs.ini file");
        if (!r->ok())
            throw ExprError("signature " + name + ": " + sigStatusName(r->status) + (r->error.empty() ? "" : " (" + r->error + ")"));
        const SigEntry* e = file->sigs.find(name);
        if (e && e->isCapture) {
            for (CaptureHook& h : session->hooks)
                if (detail::iequals(h.name, name)) return captureValue(h);
            throw ValueWaiting(kCaptureFailed);
        }
        return r->result;
    }

    // ------------------------------------------------------------------ capture hooks (mu held)
    void sampleHook(CaptureHook& h, Clock::time_point now)
    {
        uint64_t pointer = 0, hits = 0;
        if (!h.installed || !detail::readCapture(session->proc, h, pointer, hits)) return;
        if (hits != h.hits) {
            h.hits = hits;
            h.fired = true;
            h.lastAdvance = now;
        }
        h.pointer = pointer;
    }

    // The pointer a capture holds, or ValueWaiting with the reason for the player. This is the only
    // way a captured pointer gets into an address, so nothing is ever read or written through a
    // pointer that is zero or not live.
    uint64_t captureValue(CaptureHook& h)
    {
        const auto now = Clock::now();
        sampleHook(h, now);
        switch (hookState(h, now)) {
        case CaptureState::Off:
        case CaptureState::Failed: throw ValueWaiting(kCaptureFailed);
        case CaptureState::Hooking: throw ValueWaiting(kCaptureHooking);
        case CaptureState::Waiting: throw ValueWaiting(kCaptureWaiting);
        case CaptureState::Stale: throw ValueWaiting(kCaptureStale);
        case CaptureState::Live: break;
        }
        // To write, "ran within the last 'live' milliseconds" is not enough: the object may have gone
        // since. A write goes ahead only right after the engine has watched the site run again.
        if (writeBudgetMs > 0 && h.spec.liveMs > 0 && !awaitHit(h, writeBudgetMs)) throw ValueWaiting(kCaptureStale);
        return h.pointer;
    }

    // Watches the hit counter until the site runs (at most budgetMs), so that the write that follows
    // lands a few microseconds after the game used the pointer. False: it did not run.
    bool awaitHit(CaptureHook& h, int budgetMs)
    {
        if (Clock::now() - h.seenRunning <= std::chrono::microseconds(500)) return h.pointer != 0;   // just watched it
        uint64_t pointer = 0, first = 0, hits = 0;
        if (!detail::readCapture(session->proc, h, pointer, first)) return false;
        const auto end = Clock::now() + std::chrono::milliseconds(std::min(budgetMs, h.spec.liveMs));
        for (;;) {
            if (!detail::readCapture(session->proc, h, pointer, hits)) return false;
            const auto now = Clock::now();
            if (hits != first) {
                // the cave stores the pointer before it counts, so 'pointer' is the one of this hit or newer
                h.hits = hits;
                h.pointer = pointer;
                h.fired = true;
                h.lastAdvance = h.seenRunning = now;
                return pointer != 0;
            }
            if (now >= end) return false;
            Sleep(0);
        }
    }

    // Sets writeBudgetMs for a scope.
    struct WriteIntent {
        int& slot;
        WriteIntent(int& s, int ms) : slot(s) { slot = ms; }
        ~WriteIntent() { slot = 0; }
        WriteIntent(const WriteIntent&) = delete;
        WriteIntent& operator=(const WriteIntent&) = delete;
    };
    static constexpr uint64_t kHelperSettleMs = 5'000;   // a game this young has not set itself up yet; its helper waits
    static constexpr int kFreezeWaitMs = 30;     // per engine tick, for a frozen value behind a capture
    static constexpr int kCommandWaitMs = 150;   // for a write the player asked for

    static std::string captureText(const CaptureHook& h, Clock::time_point now)
    {
        switch (hookState(h, now)) {
        case CaptureState::Off: return "off";
        case CaptureState::Hooking: return "hooking";
        case CaptureState::Failed: return "failed: " + (h.error.empty() ? std::string("not installed") : h.error);
        case CaptureState::Waiting: return "waiting";
        case CaptureState::Live: return "live";
        case CaptureState::Stale: return "stale";
        }
        return "";
    }

    // Once per engine tick: retries hooks that are not in yet, samples the others, and tells
    // whether a state changed (so that availability is refreshed at once).
    bool pollCaptures(Clock::time_point now)
    {
        bool changed = false;
        const bool off = blocked();   // an online session: the game's code stays as the game shipped it
        for (CaptureHook& h : session->hooks) {
            if (off && h.installed) {
                std::string err;
                if (detail::removeCapture(session->proc, h, err) == HookResult::Ok)
                    addLog("capture " + h.name + ": removed while cheats are blocked");
                h.lastTry = {};
            }
            if (!off && h.wanted && !h.installed && !h.broken &&
                now - h.lastTry >= std::chrono::milliseconds(h.failures >= kHookGiveUpAfter ? 5000 : 500)) {
                const std::string before = h.error;
                if (tryInstall(session->proc, h, 1)) addLog("capture " + h.name + ": hooked");
                else if (h.error != before) addLog("capture " + h.name + ": not hooked yet: " + h.error);
            }
            sampleHook(h, now);
            const int st = static_cast<int>(hookState(h, now));
            if (st != h.reported) {
                h.reported = st;
                changed = true;
                bump();
            }
        }
        return changed;
    }

    uint64_t moduleBase(const std::string& name)
    {
        for (const ModuleInfo& m : session->modules)
            if (detail::iequals(m.name, name)) return m.base;
        session->modules = session->proc.modules();   // a module may have loaded since the attach
        for (const ModuleInfo& m : session->modules)
            if (detail::iequals(m.name, name)) return m.base;
        throw ExprError("module " + name + " is not loaded");
    }

    ValueResolver resolver()
    {
        return ValueResolver(
            &defs, [this](const std::string& n) { return sigValue(n); },
            [this](const std::string& n) { return moduleBase(n); },
            [this](uint64_t a, void* out, size_t n) { return session && session->proc.read(a, out, n); });
    }

    std::string notAttachedReason() const
    {
        switch (state) {
        case EngineState::Stopped: return "the engine is stopped";
        case EngineState::BadFile: return "the cheat file has errors";
        case EngineState::Waiting: return "the game is not running (waiting for " + file->game.process + ")";
        case EngineState::Refused: return message;
        case EngineState::Detached: return "detached from the game";
        case EngineState::Attached: return "";
        }
        return "";
    }

    // ------------------------------------------------------------------ the in-game helper (trainer.plugin)
    // Its DLL leaves a pointer to a block in the reserved bytes of its own header (CHEAT_FILE.md,
    // "In-game helpers"): what the engine needs of it is the sign of life it writes and the state it reads.
    static constexpr uint64_t kHelperPointer = 0x28, kHelperAlive = 0x08, kHelperState = 0x10, kHelperText = 0x18;

    // Loads the helper unless it is in the game already. Runs while attaching, without the lock.
    AttachOutcome loadHelper(Session& s, std::string& why)
    {
        const std::string dll = file->trainer.plugin + ".dll";
        const uint32_t pid = s.proc.pid();
        auto in = [&] { return std::find_if(s.modules.begin(), s.modules.end(), [&](const ModuleInfo& m) { return detail::iequals(m.name, dll); }); };
        auto it = in();
        if (it == s.modules.end()) {
            const std::filesystem::path path = opt.cheatFile.parent_path() / detail::widen(dll);
            if (const std::string bad = checkPluginFile(path); !bad.empty()) {
                s.helperError = "A part of this trainer is missing or damaged. Get a fresh copy of Paradox.";
                s.notes.push_back("helper " + dll + ": " + bad);
                return AttachOutcome::Attached;
            }
            if (processAgeMs(pid) < kHelperSettleMs) {
                why = "the game is starting";
                return AttachOutcome::Retry;
            }
            std::string hint;
            const std::string err = loadPlugin(pid, path, hint);
            if (!err.empty()) {
                s.helperError = "The trainer could not start in the game." + (hint.empty() ? std::string(" Restart the game and try again.") : " " + hint);
                s.notes.push_back("helper " + dll + ": " + err);
                return AttachOutcome::Attached;
            }
            s.notes.push_back("helper " + dll + ": loaded");
            s.modules = s.proc.modules();
            it = in();
        }
        if (it == s.modules.end() || !s.proc.read(it->base + kHelperPointer, &s.helper, sizeof s.helper) || !s.helper) {
            s.helper = 0;
            s.helperError = "The trainer could not start in the game. Restart the game and try again.";
        }
        return AttachOutcome::Attached;
    }

    // Tells the helper that Paradox is still there; it turns everything off by itself when this stops.
    void helperTick()   // mu held, attached
    {
        std::string err;
        if (!session->helper || blocked() || !ensureWrite(err)) return;
        const uint64_t now = GetTickCount64();
        session->proc.write(session->helper + kHelperAlive, &now, sizeof now);
    }

    // Why nothing that goes through the helper works right now ("" = the helper is ready).
    std::string helperReason(bool* waiting) const
    {
        if (!session->helperError.empty()) return session->helperError;
        struct {
            uint32_t state, reserved;
            char text[168];
        } b{};
        if (!session->proc.read(session->helper + kHelperState, &b, sizeof b)) return "The game does not answer.";
        if (b.state == 1) return "";
        b.text[sizeof b.text - 1] = 0;
        if (b.state == 0) {
            if (waiting) *waiting = true;
            return "The game is still starting; this takes a moment";
        }
        return b.text[0] ? b.text : "The trainer could not start in the game. Restart the game and try again.";
    }

    // Why a cheat cannot be used right now ("" = available). 'waiting' is set when the only thing
    // in the way is a capture signature that has not fired or is not live.
    std::string cheatReason(const Cheat& c, ValueResolver& res, bool* waiting = nullptr)
    {
        if (waiting) *waiting = false;
        if (state != EngineState::Attached || !session) return notAttachedReason();
        if (blocked()) return "an online session is running: cheats are off while the game is online (multiplayer: blocked)";
        if (c.action == Action::Plugin)
            return "plugin required: needs the game plugin \"" + file->trainer.plugin + "\" (plugins come in a later version)";
        if (c.action == Action::Patch) {
            const SigResult* r = findSig(c.site);
            if (!r) return "signature " + c.site + " is not in the sigs.ini file";
            if (!r->ok()) return "signature " + c.site + ": " + sigStatusName(r->status) + (r->error.empty() ? "" : " (" + r->error + ")");
            if (auto it = session->patchConflicts.find(c.id); it != session->patchConflicts.end()) return it->second;
            std::vector<uint8_t> have(c.original.size());
            if (!session->proc.read(r->result, have.data(), have.size()))
                return "cannot read the patch site " + c.site + " at " + hexAddr(r->result);
            if (!c.cave.empty()) {
                if (originalMatches(c, have) || detail::patchCaveAt(session->proc, r->result, c.original.size(), c.cave)) return "";
                return "the code at " + c.site + " is not the original (found " + bytesText(have) + ", expected " +
                       bytesText(c.original) + "); the game version may differ";
            }
            if (have != c.original && have != c.bytes)
                return "the code at " + c.site + " is not the original (found " + bytesText(have) + ", expected " +
                       bytesText(c.original) + "); the game version may differ";
            return "";
        }
        try {
            res.read(c.value);
        } catch (const ValueWaiting& e) {
            if (!file->trainer.plugin.empty() && detail::startsWith(e.what(), "Not in the game right now")) {
                if (const std::string why = helperReason(waiting); !why.empty()) return why;
                if (waiting) *waiting = true;
                return "Not available right now. Load a save; for someone or something selected, select it in the game first.";
            }
            if (waiting) *waiting = true;
            return e.what();
        } catch (const ExprError& e) {
            if (!file->trainer.plugin.empty())
                if (const std::string why = helperReason(waiting); !why.empty()) return why;
            return "value " + c.value + ": " + e.what();
        }
        return "";
    }

    void refreshAvailability()
    {
        ValueResolver res = resolver();
        for (size_t i = 0; i < file->cheats.size(); ++i) {
            bool waiting = false;
            const std::string why = cheatReason(file->cheats[i], res, &waiting);
            CheatRt& r = rt[i];
            if (r.reason != why || r.available != why.empty() || r.waiting != waiting) {
                r.reason = why;
                r.available = why.empty();
                r.waiting = waiting;
                bump();
            }
        }
    }

    // ------------------------------------------------------------------ set up ahead of time
    static constexpr int kArmTries = 10;   // failed attempts before a setup is given up (its error stays)

    bool armable(size_t i) const
    {
        const Cheat& c = file->cheats[i];
        if (!fileOk || rt[i].available || blocked()) return false;
        const bool kind = c.control == Control::Toggle ? c.action != Action::Plugin
                                                       : c.control != Control::Button && c.action == Action::Set;
        if (!kind) return false;
        if (state == EngineState::Waiting || state == EngineState::Detached) return true;
        if (state != EngineState::Attached || !session || !session->helperError.empty() || c.action == Action::Patch) return false;
        for (const std::string& name : cheatNeeds[i]) {
            const SigResult* r = findSig(name);
            if (!r || !r->ok()) return false;   // this game version does not have it
        }
        return true;
    }

    // Before a save is open a value of a trainer without a helper can be readable already, as 0.
    bool worthWaiting(const Cheat& c)
    {
        if (!file->trainer.plugin.empty()) return false;
        if (c.action != Action::Freeze && c.control != Control::Number && c.control != Control::Slider) return false;
        if (c.action == Action::Freeze && !c.to.isNull()) return false;
        Scalar v;
        ValueType t{};
        uint64_t a = 0;
        std::string err;
        return !readScalar(c.value, v, t, a, err) || v.toDouble() == 0;
    }

    void applyArmed()   // mu held, attached, after refreshAvailability()
    {
        if (state != EngineState::Attached || !session || blocked()) return;
        for (bool again = true; again;) {   // again: a cheat may need another one that is set up too
            again = false;
            for (size_t i = 0; i < rt.size(); ++i) {
                CheatRt& r = rt[i];
                if (!r.anyArmed() || !r.available) continue;
                const Cheat& c = file->cheats[i];
                const auto missing = [&](const std::string& req) {
                    const int ri = cheatIndex(req);
                    return ri >= 0 && !rt[static_cast<size_t>(ri)].on;
                };
                if (r.armed && std::any_of(c.requiredCheats.begin(), c.requiredCheats.end(), missing)) continue;
                if (worthWaiting(c)) continue;
                CommandResult res;
                if (r.armed) res = toggleLocked(static_cast<int>(i), true);
                else if (r.armedNumber) res = setNumberLocked(static_cast<int>(i), *r.armedNumber);
                else res = selectLocked(static_cast<int>(i), r.armedOption);
                if (res.ok) {
                    addLog(c.id + ": set up before, now applied");
                    r.disarm();
                    again = true;
                } else if (++r.armFailures >= kArmTries) {
                    r.disarm();
                }
                bump();
            }
        }
    }

    bool ensureWrite(std::string& err)
    {
        if (!session) { err = "not attached"; return false; }
        if (session->proc.canWrite()) return true;
        if (!session->proc.enableWrite(err)) return false;
        addLog("opened the game for writing");
        return true;
    }

    // forWrite: the caller writes to the address at once (see captureValue).
    bool valueAddress(const std::string& name, uint64_t& addr, ValueType& type, std::string& err, bool forWrite = false)
    {
        auto it = defs.find(name);
        if (it == defs.end()) { err = "no value " + name; return false; }
        type = it->second.type;
        try {
            WriteIntent intent(writeBudgetMs, forWrite ? kCommandWaitMs : 0);
            ValueResolver res = resolver();
            addr = res.address(name);
        } catch (const ValueWaiting& e) {
            err = e.what();
            return false;
        } catch (const ExprError& e) {
            err = "value " + name + ": " + e.what();
            return false;
        }
        return true;
    }

    bool readScalar(const std::string& name, Scalar& out, ValueType& type, uint64_t& addr, std::string& err)
    {
        if (!valueAddress(name, addr, type, err)) return false;
        if (!session->proc.readValue(addr, type, out)) {
            err = format("cannot read %s at %s", typeName(type), hexAddr(addr).c_str());
            return false;
        }
        return true;
    }

    bool writeScalar(const std::string& name, const Scalar& v, Scalar* stored, std::string& err)
    {
        uint64_t addr = 0;
        ValueType type{};
        if (!ensureWrite(err)) return false;
        if (!valueAddress(name, addr, type, err, true)) return false;
        if (!session->proc.writeValue(addr, type, v, stored)) {
            err = format("cannot write %s at %s", typeName(type), hexAddr(addr).c_str());
            return false;
        }
        return true;
    }

    bool writeRaw(const std::string& name, uint64_t bits, std::string& err)
    {
        uint64_t addr = 0;
        ValueType type{};
        if (!ensureWrite(err)) return false;
        if (!valueAddress(name, addr, type, err, true)) return false;
        if (!session->proc.write(addr, &bits, typeSize(type))) {
            err = format("cannot write %s at %s", typeName(type), hexAddr(addr).c_str());
            return false;
        }
        return true;
    }

    CommandResult result(int idx, bool ok, const std::string& msg)
    {
        if (idx >= 0) {
            const std::string want = ok ? "" : msg;
            if (rt[static_cast<size_t>(idx)].lastError != want) {
                rt[static_cast<size_t>(idx)].lastError = want;
                bump();
            }
        }
        if (!ok && idx >= 0) addLog(file->cheats[static_cast<size_t>(idx)].id + ": " + msg);
        return {ok, msg};
    }

    // Common checks of every command. Returns the cheat index or -1 with 'res' filled.
    int prepare(const std::string& id, CommandResult& res)
    {
        const int idx = cheatIndex(id);
        if (idx < 0) { res = {false, "no cheat " + id}; return -1; }
        const Cheat& c = file->cheats[static_cast<size_t>(idx)];
        ValueResolver r = resolver();
        const std::string why = cheatReason(c, r);
        if (!why.empty()) { res = result(idx, false, why); return -1; }
        return idx;
    }

    // ------------------------------------------------------------------ patches
    bool readSite(const Cheat& c, uint64_t& at, std::vector<uint8_t>& have, std::string& err)
    {
        const SigResult* r = findSig(c.site);
        if (!r || !r->ok()) { err = "signature " + c.site + " is not resolved"; return false; }
        at = r->result;
        have.assign(c.original.size(), 0);
        if (!session->proc.read(at, have.data(), have.size())) {
            err = "cannot read the patch site at " + hexAddr(at);
            return false;
        }
        return true;
    }

    bool applyPatch(const Cheat& c, bool on, std::string& msg)
    {
        uint64_t at = 0;
        std::vector<uint8_t> have;
        if (!readSite(c, at, have, msg)) return false;
        if (!c.cave.empty()) return applyCavePatch(c, at, on, msg);
        const std::vector<uint8_t>& want = on ? c.bytes : c.original;
        const std::vector<uint8_t>& from = on ? c.original : c.bytes;
        if (have == want) { msg = on ? "already patched" : "already original"; return true; }
        if (have != from) {
            msg = "the code at " + c.site + " is " + bytesText(have) + ", expected " + bytesText(from) + "; not changed";
            return false;
        }
        if (!ensureWrite(msg)) return false;
        if (!session->proc.writeCode(at, want.data(), want.size(), msg)) return false;
        std::vector<uint8_t> check(want.size());
        if (!session->proc.read(at, check.data(), check.size()) || check != want) {
            msg = "the patch did not stick at " + hexAddr(at);
            return false;
        }
        msg = on ? "patched " + c.site : "restored " + c.site;
        return true;
    }

    // A patch with a code cave: the site jumps to cave code that the cheat file wrote (capture.h).
    bool applyCavePatch(const Cheat& c, uint64_t at, bool on, std::string& msg)
    {
        if (!ensureWrite(msg)) return false;
        uint64_t& cave = session->patchCaves[c.id];
        if (!cave) cave = detail::patchCaveAt(session->proc, at, c.original.size(), c.cave);   // left by an earlier attach
        for (int attempt = 0; attempt < 40; ++attempt) {
            const detail::HookResult r = on ? detail::installPatchCave(session->proc, at, c, cave, msg)
                                            : detail::removePatchCave(session->proc, at, c, cave, msg);
            if (r == detail::HookResult::Ok) {
                msg = on ? "patched " + c.site + " (code cave)" : "restored " + c.site;
                if (on) fillCaveSlot(c);
                return true;
            }
            if (r == detail::HookResult::Failed) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // The slot of a cave patch holds the cheat's value (a pointer), or 0 while it is not there, so
    // the cave never acts on an old pointer.
    void fillCaveSlot(const Cheat& c)
    {
        auto it = session->patchCaves.find(c.id);
        if (c.value.empty() || it == session->patchCaves.end() || !it->second) return;
        uint64_t v = 0;
        try {
            ValueResolver res = resolver();
            v = res.read(c.value).toBits64();
        } catch (const ValueWaiting&) {
        } catch (const ExprError&) {
        }
        uint64_t have = 0;
        if (session->proc.read(it->second + detail::kPatchSlotOffset, &have, sizeof have) && have == v) return;
        session->proc.write(it->second + detail::kPatchSlotOffset, &v, sizeof v);
    }

    void caveTick()   // mu held, attached
    {
        for (size_t i = 0; i < file->cheats.size(); ++i) {
            const Cheat& c = file->cheats[i];
            if (rt[i].on && c.action == Action::Patch && !c.cave.empty() && !c.value.empty()) fillCaveSlot(c);
        }
    }

    // ------------------------------------------------------------------ toggles
    // The switch and its parts ("part_of"). A part that cannot run right now leaves the others alone.
    CommandResult toggleLocked(int idx, bool on)
    {
        const CommandResult res = toggleOne(idx, on);
        if (!res.ok) return res;
        const std::string& id = file->cheats[static_cast<size_t>(idx)].id;
        for (size_t i = 0; i < file->cheats.size(); ++i) {
            if (file->cheats[i].partOf != id || rt[i].on == on) continue;
            if (on && !rt[i].available) addLog(file->cheats[i].id + ": left out, " + rt[i].reason);
            else if (const CommandResult part = toggleOne(static_cast<int>(i), on); !part.ok) addLog(file->cheats[i].id + ": " + part.message);
        }
        return res;
    }

    CommandResult toggleOne(int idx, bool on)
    {
        const Cheat& c = file->cheats[static_cast<size_t>(idx)];
        CheatRt& r = rt[static_cast<size_t>(idx)];
        if (c.control != Control::Toggle) return result(idx, false, c.id + " is not a toggle");
        if (r.on == on) return result(idx, true, on ? "already on" : "already off");
        if (on) {
            for (const std::string& req : c.requiredCheats) {
                const int ri = cheatIndex(req);
                if (ri >= 0 && !rt[static_cast<size_t>(ri)].on)
                    return result(idx, false, "turn on \"" + file->cheats[static_cast<size_t>(ri)].name + "\" first");
            }
        } else {
            for (size_t i = 0; i < file->cheats.size(); ++i) {
                const auto& reqs = file->cheats[i].requiredCheats;
                if (rt[i].on && std::find(reqs.begin(), reqs.end(), c.id) != reqs.end()) toggleLocked(static_cast<int>(i), false);
            }
        }
        std::string err;
        switch (c.action) {
        case Action::Freeze: {
            if (on) {
                Scalar v;
                if (!c.to.isNull()) {
                    v = jsonToScalar(c.to);
                    Scalar stored;
                    if (!writeScalar(c.value, v, &stored, err)) return result(idx, false, err);
                    v = stored;
                } else {
                    ValueType t{};
                    uint64_t a = 0;
                    if (!readScalar(c.value, v, t, a, err)) return result(idx, false, err);
                    if (!ensureWrite(err)) return result(idx, false, err);
                }
                r.frozen = v;
            }
            r.on = on;
            bump();
            const ValueType t = defs[c.value].type;
            return result(idx, true, on ? "frozen at " + formatScalar(t, r.frozen) : "unfrozen");
        }
        case Action::Set: {
            const Scalar v = jsonToScalar(on ? c.on : c.off);
            Scalar stored;
            if (!writeScalar(c.value, v, &stored, err)) return result(idx, false, err);
            r.on = on;
            bump();
            return result(idx, true, "wrote " + formatScalar(defs[c.value].type, stored));
        }
        case Action::Bits: {
            Scalar cur;
            ValueType t{};
            uint64_t a = 0;
            if (!readScalar(c.value, cur, t, a, err)) return result(idx, false, err);
            uint64_t bits = cur.toBits64();
            bits = on ? (bits | c.mask) : (bits & ~c.mask);
            if (!writeRaw(c.value, bits, err)) return result(idx, false, err);
            r.on = on;
            bump();
            return result(idx, true, format("%s bits %s", on ? "set" : "cleared", hexAddr(c.mask).c_str()));
        }
        case Action::Patch: {
            if (!applyPatch(c, on, err)) return result(idx, false, err);
            r.on = on;
            bump();
            addLog(c.id + ": " + err);
            return result(idx, true, err);
        }
        case Action::Plugin:
            return result(idx, false, "plugin required (plugins come in a later version)");
        default:
            return result(idx, false, "action " + std::string(actionName(c.action)) + " is not a toggle action");
        }
    }

    // Turns every toggle off. With 'fullOff' (online block) each toggle runs its off action
    // (writes 'off', clears bits, restores patches); otherwise (detach) frozen values stop and
    // patches are restored, and other values stay as they are. Nothing is written to a dead process.
    void releaseAll(bool processAlive, bool fullOff = false)
    {
        for (size_t i = 0; i < file->cheats.size(); ++i) {
            CheatRt& r = rt[i];
            if (!r.on) continue;
            const Cheat& c = file->cheats[i];
            if (processAlive && session && fullOff) {
                const CommandResult res = toggleLocked(static_cast<int>(i), false);
                if (!res.ok) addLog(c.id + ": could not turn off: " + res.message);
            } else if (c.action == Action::Patch && processAlive && session) {
                std::string msg;
                if (applyPatch(c, false, msg)) addLog(c.id + ": " + msg);
                else addLog(c.id + ": could not restore the patch: " + msg);
            }
            r.on = false;
            bump();
        }
    }

    void resetRuntime()
    {
        for (CheatRt& r : rt) {
            r.on = false;
            r.selected = -1;
            r.lastError.clear();
        }
        bump();
    }

    void dropSession(bool processAlive)
    {
        if (session) {
            releaseAll(processAlive);
            for (const std::string& line : session->removeHooks()) addLog(line);
        }
        for (size_t i = 0; i < rt.size(); ++i) rt[i].on = false;
        session.reset();
        sigStates.clear();
        bump();
    }

    // ------------------------------------------------------------------ attach (no lock held)
    AttachOutcome buildSession(uint32_t pid, std::unique_ptr<Session>& out, std::string& why, std::string& anti)
    {
        auto s = std::make_unique<Session>();
        std::string err;
        if (!s->proc.open(pid, err)) {
            why = err;
            return AttachOutcome::Refused;
        }
        const std::wstring path = s->proc.imagePath();
        s->exePath = detail::narrow(path);
        const std::string exe = detail::narrow(s->proc.exeName());
        if (!detail::iequals(exe, file->game.process)) {
            why = format("process %lu is %s, not %s", static_cast<unsigned long>(pid), exe.c_str(), file->game.process.c_str());
            return AttachOutcome::Refused;
        }
        s->modules = s->proc.modules(&err);
        if (s->modules.empty()) {
            why = "cannot list the game's modules: " + err;
            return AttachOutcome::Retry;
        }
        for (const ModuleInfo& m : s->modules) {
            if (const char* product = antiCheatForModule(m.name)) {
                anti = std::string(product) + " (" + m.name + ")";
                why = "anti-cheat " + anti + " is loaded in " + exe + "; Paradox does not touch games with anti-cheat";
                return AttachOutcome::Refused;
            }
        }
        const std::string modName = file->moduleName();
        auto mod = std::find_if(s->modules.begin(), s->modules.end(), [&](const ModuleInfo& m) { return detail::iequals(m.name, modName); });
        if (mod == s->modules.end()) {
            why = "module " + modName + " is not loaded yet";
            return AttachOutcome::Retry;
        }
        s->module = *mod;
        if (!s->proc.readImage(s->module, s->image, err)) {
            why = err;
            return AttachOutcome::Retry;
        }
        s->timestamp = s->image.timestamp;
        s->sizeOfImage = s->image.sizeOfImage;
        // A file that names no builds makes no claim about any.
        s->build = file->game.builds.empty() ? BuildCheck::Unknown : BuildCheck::NotVerified;
        s->buildLabel = file->game.builds.empty() ? "" : "not verified on this game version";
        for (const GameBuild& b : file->game.builds) {
            if (b.peTimestamp == s->timestamp && b.sizeOfImage == s->sizeOfImage) {
                s->build = BuildCheck::Verified;
                s->buildLabel = b.label.empty() ? "verified" : b.label;
                break;
            }
        }
        const Process& proc = s->proc;
        const MemoryReadFn remote = [&proc](uint64_t a, void* o, size_t n) { return proc.read(a, o, n); };
        for (const auto& [name, users] : usedSigs) {
            const SigEntry* e = file->sigs.find(name);
            if (!e) continue;
            s->sigs[detail::lower(name)] = resolveEntry(*e, s->image, remote);
        }
        // capture signatures: one hook per resolved site
        std::vector<detail::FoundCave> caves;   // caves of earlier attaches, looked up once and only when needed
        bool cavesKnown = false;
        const auto knownCaves = [&]() -> const std::vector<detail::FoundCave>& {
            std::string ignore;
            if (!cavesKnown && s->proc.enableWrite(ignore)) caves = detail::findCaves(s->proc, s->module.base);
            cavesKnown = true;
            return caves;
        };
        for (const auto& [name, users] : usedSigs) {
            const SigEntry* e = file->sigs.find(name);
            if (!e || !e->isCapture) continue;
            SigResult& r = s->sigs[detail::lower(name)];
            CaptureHook h;
            h.name = e->name;
            if (!captureProblems(*e, &h.spec).empty()) continue;   // shown as a signature problem
            if (s->proc.is32Bit() != (e->registerName[0] == 'e')) {
                r.status = SigStatus::BadResolve;
                r.error = detail::format("a %d-bit game has no register %s", s->proc.is32Bit() ? 32 : 64, e->registerName.c_str());
                continue;
            }
            h.wanted = cheatSigs.count(detail::lower(name)) != 0;
            if (r.status == SigStatus::NotFound) {
                // A trainer that crashed or was killed while attached left its jump at the site, so the
                // pattern does not match. If a cave of this signature has its jump in the module, look
                // again with the original bytes in our copy of the module, and take the hook over.
                for (const detail::FoundCave& c : knownCaves()) {
                    const uint64_t rva = c.site - s->module.base;
                    if (c.site < s->module.base || !s->image.contains(rva, h.spec.original.size()) || !detail::caveServes(c, c.site, h.spec) ||
                        !detail::siteJumpsTo(s->proc, c.site, c.cave, c.steal))
                        continue;
                    std::copy(h.spec.original.begin(), h.spec.original.end(), s->image.bytes.begin() + static_cast<ptrdiff_t>(rva));
                    const SigResult again = resolveEntry(*e, s->image, remote);
                    if (again.ok() && again.result == c.site) {
                        r = again;
                        h.site = c.site;
                        h.cave = c.cave;
                        h.installed = true;
                        uint64_t pointer = 0;
                        detail::readCapture(s->proc, h, pointer, h.hits);   // only hits from now on count
                        s->notes.push_back("capture " + h.name + ": took over the hook an earlier trainer session left in the game");
                        break;
                    }
                }
            }
            if (!r.ok()) continue;
            if (!h.installed) {
                h.site = r.result;
                if (h.wanted)
                    for (const detail::FoundCave& c : knownCaves())
                        if (detail::caveServes(c, h.site, h.spec)) h.cave = c.cave;   // use the cave of an earlier attach again
            }
            s->hooks.push_back(std::move(h));
        }
        // A patch and a capture must never change the same bytes: use neither.
        for (const Cheat& c : file->cheats) {
            if (c.action != Action::Patch) continue;
            const auto it = s->sigs.find(detail::lower(c.site));
            if (it == s->sigs.end() || !it->second.ok()) continue;
            const uint64_t begin = it->second.result, end = begin + c.original.size();
            for (CaptureHook& h : s->hooks) {
                if (begin >= h.site + static_cast<uint64_t>(h.spec.steal) || h.site >= end) continue;
                h.broken = true;
                h.error = "its stolen bytes overlap the patch of cheat " + c.id + " (cheat file error)";
                s->patchConflicts[c.id] = "cheat file error: the patch overlaps the capture signature " + h.name;
                s->notes.push_back("capture " + h.name + " and the patch of cheat " + c.id + " overlap: neither is used");
            }
        }
        for (CaptureHook& h : s->hooks) {
            if (!h.wanted || h.broken) continue;
            if (tryInstall(s->proc, h, 40)) s->notes.push_back("capture " + h.name + ": hooked");
            else s->notes.push_back("capture " + h.name + ": not hooked yet: " + h.error);
        }
        if (!file->trainer.plugin.empty()) {
            if (const AttachOutcome r = loadHelper(*s, why); r != AttachOutcome::Attached) return r;
        }
        out = std::move(s);
        return AttachOutcome::Attached;
    }

    void installSession(std::unique_ptr<Session> s)   // mu held
    {
        session = std::move(s);
        ++attachCount;
        antiCheat.clear();
        refusedPid = 0;
        resetRuntime();
        sigStates.clear();
        for (const auto& [name, users] : usedSigs) {
            SignatureState ss;
            ss.name = name;
            ss.usedBy = users;
            const SigEntry* e = file->sigs.find(name);
            if (e) {
                ss.required = e->required;
                ss.isValue = e->isValue;
                ss.isCapture = e->isCapture;
            }
            if (const SigResult* r = findSig(name)) {
                ss.status = sigStatusName(r->status);
                ss.ok = r->ok();
                ss.result = r->result;
                ss.error = r->error;
            } else {
                ss.status = "Unresolved";
                ss.error = "not in the sigs.ini file";
            }
            sigStates.push_back(ss);
        }
        const int ok = static_cast<int>(std::count_if(sigStates.begin(), sigStates.end(), [](const SignatureState& x) { return x.ok; }));
        setState(EngineState::Attached, format("Attached to %s (pid %lu)", file->game.process.c_str(),
                                               static_cast<unsigned long>(session->proc.pid())));
        addLog(format("attached to %s (pid %lu), build %s, signatures %d/%zu ok", file->game.process.c_str(),
                      static_cast<unsigned long>(session->proc.pid()), session->buildLabel.c_str(), ok, sigStates.size()));
        for (const SignatureState& x : sigStates)
            if (!x.ok) addLog("signature " + x.name + ": " + x.status + " (" + x.error + ")");
        for (const std::string& line : session->notes) addLog(line);
        session->notes.clear();
        lastSafety = lastRefresh = Clock::now();
        refreshAvailability();
    }

    // ------------------------------------------------------------------ the engine thread
    void tick()
    {
        uint32_t pid = 0;
        uint64_t gen = 0;
        {
            std::unique_lock lk(mu);
            if (stopping) return;
            const auto now = Clock::now();
            if (state == EngineState::Attached && session) {
                if (!session->proc.isRunning()) {
                    addLog(format("%s (pid %lu) exited", file->game.process.c_str(), static_cast<unsigned long>(session->proc.pid())));
                    dropSession(false);
                    setState(EngineState::Waiting, "Waiting for " + file->game.process);
                    lastSearch = {};
                    refreshAvailability();
                    return;
                }
                const bool captureChanged = pollCaptures(now);
                helperTick();
                freezeTick();
                caveTick();
                if (now - lastSafety >= std::chrono::seconds(2)) {
                    lastSafety = now;
                    safetyCheck();
                    if (state != EngineState::Attached) return;
                }
                if (captureChanged || now - lastRefresh >= std::chrono::milliseconds(500)) {
                    lastRefresh = now;
                    refreshAvailability();
                    applyArmed();
                }
                return;
            }
            if (!wantAttach || !fileOk) return;
            if (now - lastSearch < std::chrono::milliseconds(500)) return;
            lastSearch = now;
            gen = attachGeneration;
            if (targetPid) pid = targetPid;
            else {
                const auto pids = findProcessesByName(detail::widen(file->game.process));
                for (uint32_t p : pids)
                    if (p != refusedPid) { pid = p; break; }
                if (!pid && pids.empty() && state == EngineState::Refused) {
                    refusedPid = 0;
                    antiCheat.clear();
                    setState(EngineState::Waiting, "Waiting for " + file->game.process);
                    refreshAvailability();
                }
            }
            if (pid && pid == refusedPid) {
                if (processExists(pid)) return;   // still the refused process
                refusedPid = 0;
                antiCheat.clear();
                setState(EngineState::Waiting, "Waiting for " + file->game.process);
                refreshAvailability();
                return;
            }
            if (!pid) {
                if (state != EngineState::Waiting) {
                    setState(EngineState::Waiting, "Waiting for " + file->game.process);
                    refreshAvailability();
                }
                return;
            }
        }
        // attach outside the lock: reading the image and resolving can take a moment
        std::unique_ptr<Session> s;
        std::string why, anti;
        const AttachOutcome res = buildSession(pid, s, why, anti);
        std::unique_lock lk(mu);
        if (stopping || gen != attachGeneration || !wantAttach) return;
        if (res == AttachOutcome::Attached) {
            installSession(std::move(s));
        } else if (res == AttachOutcome::Refused) {
            refusedPid = pid;
            antiCheat = anti;
            const std::string msg = "Refused: " + why;
            if (message != msg) addLog(msg);
            setState(EngineState::Refused, msg);
            refreshAvailability();
        } else {
            const std::string msg = "Waiting for " + file->game.process + ": " + why;
            setState(EngineState::Waiting, msg);
            refreshAvailability();
        }
    }

    void freezeTick()   // mu held, attached
    {
        bool any = false;
        for (size_t i = 0; i < file->cheats.size(); ++i)
            if (rt[i].on && file->cheats[i].action == Action::Freeze) any = true;
        if (!any || blocked()) return;
        std::string writeErr;
        const bool canWrite = ensureWrite(writeErr);
        for (size_t i = 0; i < file->cheats.size(); ++i) {
            const Cheat& c = file->cheats[i];
            CheatRt& r = rt[i];
            if (!r.on || c.action != Action::Freeze) continue;
            try {
                // a fresh resolver for every value: nothing remembered from before a wait for a capture
                ValueResolver res = resolver();
                WriteIntent intent(writeBudgetMs, canWrite ? kFreezeWaitMs : 0);
                const uint64_t a = res.address(c.value);
                const ValueType t = defs[c.value].type;
                const std::string& err = writeErr;
                if (!canWrite || !session->proc.writeValue(a, t, r.frozen)) {
                    if (r.lastError.empty()) {
                        r.lastError = "freeze: cannot write " + c.value + (err.empty() ? "" : ": " + err);
                        bump();
                    }
                } else if (!r.lastError.empty()) {
                    r.lastError.clear();
                    bump();
                }
            } catch (const ValueWaiting&) {
                // paused, not failed: the freeze continues when the game uses the value again
                if (!r.lastError.empty()) {
                    r.lastError.clear();
                    bump();
                }
            } catch (const ExprError& e) {
                const std::string msg = std::string("freeze: ") + e.what();
                if (r.lastError != msg) {
                    r.lastError = msg;
                    bump();
                }
            }
        }
    }

    void safetyCheck()   // mu held, attached
    {
        const auto mods = session->proc.modules();
        if (!mods.empty()) session->modules = mods;
        for (const ModuleInfo& m : session->modules) {
            if (const char* product = antiCheatForModule(m.name)) {
                antiCheat = std::string(product) + " (" + m.name + ")";
                const uint32_t pid = session->proc.pid();
                addLog("anti-cheat " + antiCheat + " loaded: detaching");
                dropSession(true);
                refusedPid = pid;
                setState(EngineState::Refused, "Refused: anti-cheat " + antiCheat + " is loaded in " + file->game.process +
                                                   "; Paradox does not touch games with anti-cheat");
                refreshAvailability();
                return;
            }
        }
        uint32_t ts = 0, size = 0;
        if (session->proc.readPeIdentity(session->module.base, ts, size) &&
            (ts != session->timestamp || size != session->sizeOfImage)) {
            addLog("the game module changed (new build): attaching again");
            dropSession(true);
            setState(EngineState::Waiting, "Waiting for " + file->game.process);
            lastSearch = {};
        }
    }

    void threadMain()
    {
        for (;;) {
            tick();
            std::unique_lock lk(mu);
            if (cv.wait_for(lk, std::chrono::milliseconds(opt.tickMs > 0 ? opt.tickMs : 100), [this] { return stopping; }))
                return;
        }
    }

    // ------------------------------------------------------------------ hotkeys (mu NOT held)
    void registerHotkey(size_t idx, const std::string& text)
    {
        std::lock_guard hk(hkMu);
        int oldId = 0;
        {
            std::lock_guard lk(mu);
            oldId = rt[idx].hotkeyId;
            rt[idx].hotkeyId = 0;
        }
        if (oldId) hotkeys.remove(oldId);
        std::string status = "off";
        int id = 0;
        if (!text.empty()) {
            std::string err;
            const auto parsed = parseHotkey(text, &err);
            if (!parsed) status = "invalid: " + err;
            else if (!hotkeys.running()) status = "off";
            else {
                const std::string cheatId = file->cheats[idx].id;
                id = hotkeys.add(*parsed, [this, cheatId] { onHotkey(cheatId); });
                const auto mode = hotkeys.mode(id);
                status = mode == HotkeyManager::Mode::Registered ? "registered"
                         : mode == HotkeyManager::Mode::Hook     ? "keyboard hook" : "off";
            }
        }
        std::lock_guard lk(mu);
        rt[idx].hotkey = text;
        rt[idx].hotkeyStatus = status;
        rt[idx].hotkeyId = id;
        bump();
    }

    CommandResult setNumberLocked(int idx, double value);   // mu held; the cheat is available
    CommandResult selectLocked(int idx, int optionIndex);

    void onHotkey(const std::string& cheatId);   // defined after Engine's commands
    Engine* owner = nullptr;
};

void Engine::Impl::onHotkey(const std::string& cheatId)
{
    if (owner) owner->press(cheatId);
}

// ============================================================================ Engine
Engine::Engine(EngineOptions options) : impl_(std::make_unique<Impl>(std::move(options))) { impl_->owner = this; }

Engine::~Engine() { stop(); }

bool Engine::start()
{
    Impl& m = *impl_;
    {
        std::lock_guard lk(m.mu);
        if (m.started) return m.fileOk;
    }
    LoadResult lr = loadCheatFile(m.opt.cheatFile);
    {
        std::lock_guard lk(m.mu);
        *m.file = std::move(lr.file);
        m.fileProblems = std::move(lr.problems);
        m.fileOk = std::none_of(m.fileProblems.begin(), m.fileProblems.end(), [](const Problem& p) { return p.isError(); });
        m.rt.assign(m.file->cheats.size(), Impl::CheatRt{});
        for (size_t i = 0; i < m.file->cheats.size(); ++i) m.rt[i].hotkey = m.file->cheats[i].hotkey;
        m.defs.clear();
        m.usedSigs.clear();
        m.cheatSigs.clear();
        auto use = [&m](const std::string& sig, const std::string& user) {
            for (auto& [n, users] : m.usedSigs)
                if (detail::iequals(n, sig)) {
                    users.push_back(user);
                    return;
                }
            m.usedSigs.push_back({sig, {user}});
        };
        for (const ValueDef& v : m.file->values) {
            m.defs[v.name] = ValueResolver::Def{v.type, v.expr};
            for (const std::string& s : v.expr.signatures()) use(s, "value " + v.name);
        }
        for (const Cheat& c : m.file->cheats)
            if (c.action == Action::Patch && !c.site.empty()) use(c.site, "cheat " + c.id);
        // the signatures cheats reach through their values and ${} references (captures among them
        // are the only ones the engine hooks)
        std::set<std::string> visited;
        std::function<void(const std::string&)> need = [&](const std::string& value) {
            const auto it = m.defs.find(value);
            if (it == m.defs.end() || !visited.insert(value).second) return;
            for (const std::string& s : it->second.expr.signatures()) m.cheatSigs.insert(detail::lower(s));
            for (const std::string& r : it->second.expr.refs()) need(r);
        };
        m.cheatNeeds.assign(m.file->cheats.size(), {});
        for (size_t i = 0; i < m.file->cheats.size(); ++i) {
            const Cheat& c = m.file->cheats[i];
            if (c.value.empty()) continue;
            visited.clear();
            std::set<std::string> all;
            all.swap(m.cheatSigs);
            need(c.value);
            m.cheatNeeds[i] = m.cheatSigs;
            m.cheatSigs.insert(all.begin(), all.end());
        }
        m.targetPid = m.opt.pid;
        m.started = true;
        m.stopping = false;
        if (!m.fileOk) {
            const size_t n = static_cast<size_t>(std::count_if(m.fileProblems.begin(), m.fileProblems.end(),
                                                               [](const Problem& p) { return p.isError(); }));
            m.setState(EngineState::BadFile, format("The cheat file has %zu error%s", n, n == 1 ? "" : "s"));
            m.addLog(m.message);
            for (const Problem& p : m.fileProblems) m.addLog(p.str());
            m.refreshAvailability();
            return false;
        }
        m.setState(EngineState::Waiting, "Waiting for " + m.file->game.process);
        m.addLog(format("loaded %s: %zu values, %zu cheats", m.file->game.name.c_str(), m.file->values.size(),
                        m.file->cheats.size()));
        m.refreshAvailability();
    }
    if (m.opt.hotkeys) {
        m.hotkeys.start();
        for (size_t i = 0; i < m.file->cheats.size(); ++i)
            if (!m.file->cheats[i].hotkey.empty()) m.registerHotkey(i, m.file->cheats[i].hotkey);
    }
    m.thread = std::thread([&m] { m.threadMain(); });
    return true;
}

void Engine::stop()
{
    Impl& m = *impl_;
    {
        std::lock_guard lk(m.mu);
        if (!m.started) return;
    }
    m.hotkeys.stop();   // no hotkey callback can run after this
    {
        std::lock_guard lk(m.mu);
        m.stopping = true;
    }
    m.cv.notify_all();
    if (m.thread.joinable()) m.thread.join();
    std::lock_guard lk(m.mu);
    if (m.session) {
        const bool alive = m.session->proc.isRunning();
        m.dropSession(alive);
        m.addLog("detached");
    }
    for (auto& r : m.rt) {
        r.hotkeyId = 0;
        if (r.hotkeyStatus != "off" && r.hotkeyStatus.rfind("invalid", 0) != 0) r.hotkeyStatus = "off";
    }
    m.setState(EngineState::Stopped, "Stopped");
    m.started = false;
}

const CheatFile& Engine::file() const { return *impl_->file; }

EngineStatus Engine::status() const
{
    const Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    EngineStatus st;
    st.revision = m.revision;
    st.state = m.state;
    st.message = m.message;
    st.processFound = m.session != nullptr || m.state == EngineState::Refused;
    if (m.session) {
        st.pid = m.session->proc.pid();
        st.exePath = m.session->exePath;
        st.build = m.session->build;
        st.buildLabel = m.session->buildLabel;
        st.peTimestamp = m.session->timestamp;
        st.sizeOfImage = m.session->sizeOfImage;
    } else if (m.state == EngineState::Refused) {
        st.pid = m.refusedPid;
    }
    st.attachCount = m.attachCount;
    st.signatures = m.sigStates;
    if (m.session) {
        const auto now = Clock::now();
        for (SignatureState& ss : st.signatures) {
            if (!ss.isCapture) continue;
            for (const CaptureHook& h : m.session->hooks) {
                if (!detail::iequals(h.name, ss.name)) continue;
                ss.capture = Impl::captureText(h, now);
                ss.captured = h.pointer;
                ss.captureHits = h.hits;
            }
        }
    }
    st.signaturesTotal = static_cast<int>(m.usedSigs.size());
    st.signaturesOk = static_cast<int>(std::count_if(m.sigStates.begin(), m.sigStates.end(), [](const SignatureState& s) { return s.ok; }));
    st.antiCheat = m.antiCheat;
    st.multiplayer = m.file->trainer.multiplayer;
    st.onlineSession = m.onlineSession;
    st.cheatsBlocked = m.blocked();
    for (size_t i = 0; i < m.file->cheats.size(); ++i) {
        const Impl::CheatRt& r = m.rt[i];
        CheatState cs;
        cs.id = m.file->cheats[i].id;
        cs.available = r.available;
        cs.reason = r.reason;
        cs.waiting = r.waiting;
        cs.on = r.on;
        cs.armable = m.armable(i);
        cs.armed = r.anyArmed();
        cs.armedNumber = r.armedNumber;
        cs.selected = r.armedOption >= 0 ? r.armedOption : r.selected;
        cs.controlValue = r.controlValue;
        cs.lastError = r.lastError;
        cs.hotkey = r.hotkey;
        cs.hotkeyStatus = r.hotkeyStatus;
        st.cheats.push_back(std::move(cs));
    }
    st.fileProblems = m.fileProblems;
    st.log.assign(m.log.begin(), m.log.end());
    return st;
}

std::vector<ValueState> Engine::readValues()
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    std::vector<ValueState> out;
    const bool attached = m.state == EngineState::Attached && m.session;
    ValueResolver res = m.resolver();
    for (const ValueDef& v : m.file->values) {
        ValueState vs;
        vs.name = v.name;
        vs.type = v.type;
        if (!attached) {
            vs.error = m.notAttachedReason();
        } else {
            try {
                vs.address = res.address(v.name);
                vs.value = res.read(v.name);
                vs.ok = true;
                vs.text = formatScalar(v.type, vs.value);
            } catch (const ValueWaiting& e) {
                vs.address = 0;
                vs.error = e.what();
                vs.waiting = true;
            } catch (const ExprError& e) {
                vs.error = e.what();
            }
        }
        out.push_back(std::move(vs));
    }
    return out;
}

std::optional<ValueState> Engine::readValue(const std::string& valueName)
{
    for (ValueState& v : readValues())
        if (v.name == valueName) return std::move(v);
    return std::nullopt;
}

CommandResult Engine::toggle(const std::string& cheatId, bool on)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    CommandResult res;
    if (!on) {
        // turning off is always allowed while attached (it restores), even when the cheat became unavailable
        const int idx = m.cheatIndex(cheatId);
        if (idx < 0) return {false, "no cheat " + cheatId};
        m.rt[static_cast<size_t>(idx)].disarm();
        if (!m.session || m.state != EngineState::Attached) {
            m.rt[static_cast<size_t>(idx)].on = false;
            m.bump();
            return {true, "off"};
        }
        return m.toggleLocked(idx, false);
    }
    const int idx = m.prepare(cheatId, res);
    if (idx < 0) return res;
    m.rt[static_cast<size_t>(idx)].disarm();
    return m.toggleLocked(idx, true);
}

CommandResult Engine::arm(const std::string& cheatId, bool on)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    const int idx = m.cheatIndex(cheatId);
    if (idx < 0) return {false, "no cheat " + cheatId};
    const size_t i = static_cast<size_t>(idx);
    const Cheat& c = m.file->cheats[i];
    if (!on) {
        m.rt[i].disarm();
        for (size_t k = 0; k < m.file->cheats.size(); ++k) {   // what needs this one cannot come on without it
            const auto& reqs = m.file->cheats[k].requiredCheats;
            if (std::find(reqs.begin(), reqs.end(), cheatId) != reqs.end()) m.rt[k].disarm();
        }
        m.bump();
        return {true, "taken back"};
    }
    if (c.control != Control::Toggle) return {false, cheatId + " is not a toggle"};
    if (!m.armable(i)) return {false, m.rt[i].reason.empty() ? "it can be turned on now" : m.rt[i].reason};
    for (const std::string& req : c.requiredCheats) {
        const int ri = m.cheatIndex(req);
        if (ri >= 0 && !m.rt[static_cast<size_t>(ri)].on && !m.rt[static_cast<size_t>(ri)].armed)
            return {false, "turn on \"" + m.file->cheats[static_cast<size_t>(ri)].name + "\" first"};
    }
    m.rt[i].disarm();
    m.rt[i].armed = true;
    m.rt[i].lastError.clear();
    m.bump();
    return {true, "set up"};
}

CommandResult Engine::armNumber(const std::string& cheatId, double value)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    const int idx = m.cheatIndex(cheatId);
    if (idx < 0) return {false, "no cheat " + cheatId};
    const size_t i = static_cast<size_t>(idx);
    const Cheat& c = m.file->cheats[i];
    if (c.control != Control::Number && c.control != Control::Slider) return {false, cheatId + " is not a number or slider"};
    if (!m.armable(i)) return {false, m.rt[i].reason.empty() ? "it can be set now" : m.rt[i].reason};
    m.rt[i].disarm();
    m.rt[i].armedNumber = clampD(value, c.min.asDouble(), c.max.asDouble());
    m.rt[i].controlValue = m.rt[i].armedNumber;
    m.rt[i].lastError.clear();
    m.bump();
    return {true, "set up"};
}

CommandResult Engine::armSelect(const std::string& cheatId, int optionIndex)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    const int idx = m.cheatIndex(cheatId);
    if (idx < 0) return {false, "no cheat " + cheatId};
    const size_t i = static_cast<size_t>(idx);
    const Cheat& c = m.file->cheats[i];
    if (c.control != Control::Select) return {false, cheatId + " is not a select"};
    if (optionIndex < 0 || static_cast<size_t>(optionIndex) >= c.options.size()) return {false, format("option %d does not exist", optionIndex)};
    if (!m.armable(i)) return {false, m.rt[i].reason.empty() ? "it can be chosen now" : m.rt[i].reason};
    m.rt[i].disarm();
    m.rt[i].armedOption = optionIndex;
    m.rt[i].lastError.clear();
    m.bump();
    return {true, "set up"};
}

CommandResult Engine::setNumber(const std::string& cheatId, double value)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    CommandResult res;
    const int idx = m.prepare(cheatId, res);
    if (idx < 0) return res;
    m.rt[static_cast<size_t>(idx)].disarm();
    return m.setNumberLocked(idx, value);
}

CommandResult Engine::Impl::setNumberLocked(int idx, double value)
{
    Impl& m = *this;
    const Cheat& c = m.file->cheats[static_cast<size_t>(idx)];
    Impl::CheatRt& r = m.rt[static_cast<size_t>(idx)];
    if (c.control != Control::Number && c.control != Control::Slider)
        return m.result(idx, false, c.id + " is not a number or slider");
    const double lo = c.min.asDouble(), hi = c.max.asDouble();
    const double v = clampD(value, lo, hi);
    std::string err;
    if (c.action == Action::Set) {
        Scalar stored;
        if (!m.writeScalar(c.value, Scalar::fromFloat(v), &stored, err)) return m.result(idx, false, err);
        r.controlValue = v;
        m.bump();
        return m.result(idx, true, "wrote " + formatScalar(m.defs[c.value].type, stored));
    }
    if (c.action == Action::Multiply) {
        Scalar cur;
        ValueType t{};
        uint64_t a = 0;
        if (!m.readScalar(c.value, cur, t, a, err)) return m.result(idx, false, err);
        Scalar next;
        if (isFloatType(t)) next = Scalar::fromFloat(cur.toDouble() * v);
        else next = Scalar::fromFloat(std::round(cur.toDouble() * v));
        Scalar stored;
        if (!m.writeScalar(c.value, next, &stored, err)) return m.result(idx, false, err);
        r.controlValue = v;
        m.bump();
        return m.result(idx, true, format("multiplied by %g: ", v) + formatScalar(t, stored));
    }
    return m.result(idx, false, "action " + std::string(actionName(c.action)) + " does not take a number");
}

CommandResult Engine::setNumber(const std::string& cheatId, int64_t value)
{
    Impl& m = *impl_;
    {
        std::lock_guard lk(m.mu);
        const int idx = m.cheatIndex(cheatId);
        if (idx >= 0) {
            const Cheat& c = m.file->cheats[static_cast<size_t>(idx)];
            auto it = m.defs.find(c.value);
            const bool exactInt = c.action == Action::Set && it != m.defs.end() && !isFloatType(it->second.type);
            if (exactInt) {
                CommandResult res;
                if (m.prepare(cheatId, res) < 0) return res;
                m.rt[static_cast<size_t>(idx)].disarm();
                if (c.control != Control::Number && c.control != Control::Slider)
                    return m.result(idx, false, c.id + " is not a number or slider");
                Scalar v = Scalar::fromInt(value);
                // clamp to min/max exactly where they are integers
                const Scalar lo = jsonToScalar(c.min), hi = jsonToScalar(c.max);
                if (static_cast<double>(value) < lo.toDouble() ||
                    (lo.kind == Scalar::Kind::Int && value < lo.i)) v = lo;
                else if (static_cast<double>(value) > hi.toDouble() ||
                         (hi.kind == Scalar::Kind::Int && value > hi.i)) v = hi;
                std::string err;
                Scalar stored;
                if (!m.writeScalar(c.value, v, &stored, err)) return m.result(idx, false, err);
                m.rt[static_cast<size_t>(idx)].controlValue = stored.toDouble();
                m.bump();
                return m.result(idx, true, "wrote " + formatScalar(it->second.type, stored));
            }
        }
    }
    return setNumber(cheatId, static_cast<double>(value));
}

CommandResult Engine::setControlValue(const std::string& cheatId, double value)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    const int idx = m.cheatIndex(cheatId);
    if (idx < 0) return {false, "no cheat " + cheatId};
    const Cheat& c = m.file->cheats[static_cast<size_t>(idx)];
    if (c.control != Control::Number && c.control != Control::Slider)
        return {false, c.id + " is not a number or slider"};
    m.rt[static_cast<size_t>(idx)].controlValue = clampD(value, c.min.asDouble(), c.max.asDouble());
    m.bump();
    return {true, "stored"};
}

CommandResult Engine::press(const std::string& cheatId)
{
    Impl& m = *impl_;
    Control control;
    std::optional<double> controlValue;
    int selected = -1;
    size_t optionCount = 0;
    bool on = false;
    {
        std::lock_guard lk(m.mu);
        const int idx = m.cheatIndex(cheatId);
        if (idx < 0) return {false, "no cheat " + cheatId};
        const Cheat& c = m.file->cheats[static_cast<size_t>(idx)];
        control = c.control;
        controlValue = m.rt[static_cast<size_t>(idx)].controlValue;
        selected = m.rt[static_cast<size_t>(idx)].selected;
        optionCount = c.options.size();
        on = m.rt[static_cast<size_t>(idx)].on;
        if (control == Control::Button) {
            CommandResult res;
            if (m.prepare(cheatId, res) < 0) return res;
            std::string err;
            if (c.action == Action::Set) {
                Scalar stored;
                if (!m.writeScalar(c.value, jsonToScalar(c.to), &stored, err)) return m.result(idx, false, err);
                return m.result(idx, true, "wrote " + formatScalar(m.defs[c.value].type, stored));
            }
            if (c.action == Action::Add) {
                Scalar cur;
                ValueType t{};
                uint64_t a = 0;
                if (!m.readScalar(c.value, cur, t, a, err)) return m.result(idx, false, err);
                Scalar next;
                const Scalar amt = jsonToScalar(c.amount);
                if (isFloatType(t) || amt.kind == Scalar::Kind::Float) {
                    if (isFloatType(t)) next = Scalar::fromFloat(cur.toDouble() + amt.toDouble());
                    else next = Scalar::fromFloat(std::round(cur.toDouble() + amt.toDouble()));
                } else if (cur.kind == Scalar::Kind::Int) {
                    const int64_t x = cur.i;
                    if (amt.kind == Scalar::Kind::UInt) next = Scalar::fromUInt(x < 0 ? amt.u - static_cast<uint64_t>(-(x + 1)) - 1 : amt.u + static_cast<uint64_t>(x));
                    else {
                        const int64_t d = amt.i;
                        if (d > 0 && x > INT64_MAX - d) next = Scalar::fromInt(INT64_MAX);
                        else if (d < 0 && x < INT64_MIN - d) next = Scalar::fromInt(INT64_MIN);
                        else next = Scalar::fromInt(x + d);
                    }
                } else {   // unsigned current value
                    const uint64_t x = cur.u;
                    if (amt.kind == Scalar::Kind::UInt) next = Scalar::fromUInt(x > UINT64_MAX - amt.u ? UINT64_MAX : x + amt.u);
                    else if (amt.i >= 0) {
                        const uint64_t d = static_cast<uint64_t>(amt.i);
                        next = Scalar::fromUInt(x > UINT64_MAX - d ? UINT64_MAX : x + d);
                    } else {
                        const uint64_t d = static_cast<uint64_t>(-(amt.i + 1)) + 1;
                        next = x < d ? Scalar::fromInt(0) : Scalar::fromUInt(x - d);
                    }
                }
                Scalar stored;
                if (!m.writeScalar(c.value, next, &stored, err)) return m.result(idx, false, err);
                return m.result(idx, true, "now " + formatScalar(t, stored));
            }
            if (c.action == Action::Plugin) return m.result(idx, false, "plugin required (plugins come in a later version)");
            return m.result(idx, false, "this button does nothing");
        }
    }
    switch (control) {
    case Control::Toggle: return toggle(cheatId, !on);
    case Control::Number:
    case Control::Slider:
        if (!controlValue) return {false, "no value set for " + cheatId + " yet"};
        return setNumber(cheatId, *controlValue);
    case Control::Select:
        if (optionCount == 0) return {false, "no options"};
        return select(cheatId, static_cast<int>((selected + 1) % static_cast<int>(optionCount)));
    default: return {false, "nothing to do"};
    }
}

CommandResult Engine::select(const std::string& cheatId, int optionIndex)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    CommandResult res;
    const int idx = m.prepare(cheatId, res);
    if (idx < 0) return res;
    m.rt[static_cast<size_t>(idx)].disarm();
    return m.selectLocked(idx, optionIndex);
}

CommandResult Engine::Impl::selectLocked(int idx, int optionIndex)
{
    Impl& m = *this;
    const Cheat& c = m.file->cheats[static_cast<size_t>(idx)];
    if (c.control != Control::Select) return m.result(idx, false, c.id + " is not a select");
    if (c.action != Action::Set) return m.result(idx, false, "plugin required (plugins come in a later version)");
    if (optionIndex < 0 || static_cast<size_t>(optionIndex) >= c.options.size())
        return m.result(idx, false, format("option %d does not exist", optionIndex));
    std::string err;
    Scalar stored;
    if (!m.writeScalar(c.value, jsonToScalar(c.options[static_cast<size_t>(optionIndex)].value), &stored, err))
        return m.result(idx, false, err);
    m.rt[static_cast<size_t>(idx)].selected = optionIndex;
    m.bump();
    return m.result(idx, true, c.options[static_cast<size_t>(optionIndex)].name);
}

CommandResult Engine::setHotkey(const std::string& cheatId, const std::string& hotkeyText)
{
    Impl& m = *impl_;
    int idx;
    {
        std::lock_guard lk(m.mu);
        idx = m.cheatIndex(cheatId);
        if (idx < 0) return {false, "no cheat " + cheatId};
        if (!hotkeyText.empty()) {
            std::string err;
            const auto hk = parseHotkey(hotkeyText, &err);
            if (!hk) return {false, err};
            for (size_t i = 0; i < m.rt.size(); ++i) {
                if (static_cast<int>(i) == idx || m.rt[i].hotkey.empty()) continue;
                const auto other = parseHotkey(m.rt[i].hotkey);
                if (other && *other == *hk) return {false, "hotkey " + hotkeyText + " is also used by cheat " + m.file->cheats[i].id};
            }
        }
    }
    m.registerHotkey(static_cast<size_t>(idx), hotkeyText);
    std::lock_guard lk(m.mu);
    return {true, m.rt[static_cast<size_t>(idx)].hotkeyStatus};
}

void Engine::setOnlineSession(bool detected)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    if (m.onlineSession == detected) return;
    m.onlineSession = detected;
    m.bump();
    if (detected && m.file->trainer.multiplayer == Multiplayer::Blocked) {
        m.addLog("online session detected: every cheat is off (multiplayer: blocked)");
        if (m.session) m.releaseAll(m.session->proc.isRunning(), true);
    } else if (!detected) {
        m.addLog("online session ended");
    }
    m.refreshAvailability();
}

void Engine::detach()
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    m.wantAttach = false;
    ++m.attachGeneration;
    if (m.session) {
        m.dropSession(m.session->proc.isRunning());
        m.addLog("detached");
    }
    if (m.started && m.fileOk) m.setState(EngineState::Detached, "Detached");
    m.refreshAvailability();
}

void Engine::attach()
{
    Impl& m = *impl_;
    {
        std::lock_guard lk(m.mu);
        m.wantAttach = true;
        m.lastSearch = {};
        if (m.started && m.fileOk && m.state == EngineState::Detached) m.setState(EngineState::Waiting, "Waiting for " + m.file->game.process);
    }
    m.cv.notify_all();
}

void Engine::setTargetPid(uint32_t pid)
{
    Impl& m = *impl_;
    std::lock_guard lk(m.mu);
    if (m.targetPid == pid && m.session) return;
    m.targetPid = pid;
    ++m.attachGeneration;
    m.refusedPid = 0;
    m.antiCheat.clear();
    if (m.session) {
        m.dropSession(m.session->proc.isRunning());
        m.addLog(format("switching to process %lu", static_cast<unsigned long>(pid)));
    }
    if (m.started && m.fileOk && m.wantAttach) m.setState(EngineState::Waiting, "Waiting for " + m.file->game.process);
    m.lastSearch = {};
    m.refreshAvailability();
}

}  // namespace paradox
