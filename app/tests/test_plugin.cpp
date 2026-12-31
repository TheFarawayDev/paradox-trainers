// In-game trainers: the launcher sequence against scripted operations (no process is touched),
// the worker thread, and the real Windows operations against the test's own copy of the Paradox
// RE target with a do-nothing DLL; and, with the engine attached to that same target, which tone
// a hotkey gets. It never looks for, opens or stops any other process.
#include <windows.h>

#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

#include "core/plugin.h"
#include "core/sounds.h"
#include "paradox/engine.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::app;
namespace fs = std::filesystem;

namespace {

// A scripted machine. Time moves only when the sequence sleeps.
struct Fake {
    uint64_t now = 0;
    std::string fileError;
    std::vector<uint32_t> running;            // the game's processes right now
    bool window = false;
    int loadedAnswer = 0;
    std::string startError, loadError, loadHint;
    // After startGame: the process appears at this time, its window at that one.
    uint64_t processAt = UINT64_MAX, windowAt = UINT64_MAX;
    uint32_t newPid = 42;
    // What happened.
    int starts = 0, loads = 0;
    uint32_t loadedPid = 0;
    std::vector<PluginStep> steps;
    std::atomic<bool> cancel{false};
    uint64_t cancelAt = UINT64_MAX;

    void advance()
    {
        if (now >= processAt && running.empty()) running.push_back(newPid);
        if (now >= windowAt && !running.empty()) window = true;
        if (now >= cancelAt) cancel = true;
    }
    PluginOps ops()
    {
        PluginOps o;
        o.checkFile = [this](const fs::path&) { return fileError; };
        o.findProcesses = [this](const std::string&) { return running; };
        o.alive = [this](uint32_t pid) { return std::find(running.begin(), running.end(), pid) != running.end(); };
        o.hasMainWindow = [this](uint32_t) { return window; };
        o.startGame = [this] {
            ++starts;
            return startError;
        };
        o.loaded = [this](uint32_t, const fs::path&) { return loadedAnswer; };
        o.load = [this](uint32_t pid, const fs::path&, std::string& hint) {
            ++loads;
            loadedPid = pid;
            hint = loadHint;
            return loadError;
        };
        o.sleep = [this](unsigned ms) {
            now += ms;
            advance();
        };
        o.nowMs = [this] { return now; };
        return o;
    }
    PluginStatus run(const PluginRequest& req)
    {
        return runPluginLoad(
            req, ops(),
            [this](const PluginStatus& s) {
                if (steps.empty() || steps.back() != s.step) steps.push_back(s.step);
            },
            &cancel);
    }
};

PluginRequest Request()
{
    PluginRequest r;
    r.exeName = "Game.exe";
    r.dll = "C:/x/Trainer.dll";
    r.gameName = "Demo Game";
    r.launchTimeoutMs = 10'000;
    r.settleMs = 1'000;
    r.pollMs = 250;
    return r;
}

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

}  // namespace

TEST(plugin_starts_the_game_waits_and_loads)
{
    Fake f;
    f.processAt = 1'000;
    f.windowAt = 3'000;
    const PluginStatus st = f.run(Request());
    CHECK(st.step == PluginStep::Loaded);
    CHECK(st.startedGame);
    CHECK(!st.alreadyLoaded);
    CHECK_EQ(st.pid, uint32_t{42});
    CHECK_EQ(f.starts, 1);
    CHECK_EQ(f.loads, 1);
    CHECK_EQ(f.loadedPid, uint32_t{42});
    CHECK(f.now >= 4'000);   // the window at 3 s, then the settle time
    const std::vector<PluginStep> want = {PluginStep::StartingGame, PluginStep::WaitingForGame, PluginStep::Settling, PluginStep::Loading,
                                          PluginStep::Loaded};
    CHECK(f.steps == want);
}

TEST(plugin_loads_into_a_running_game_at_once)
{
    Fake f;
    f.running = {7, 9};
    f.window = true;
    const PluginStatus st = f.run(Request());
    CHECK(st.step == PluginStep::Loaded);
    CHECK(!st.startedGame);
    CHECK_EQ(f.starts, 0);
    CHECK_EQ(f.loadedPid, uint32_t{7});
    CHECK_EQ(f.now, uint64_t{0});   // no waiting, no settling
}

TEST(plugin_already_loaded_is_not_loaded_twice)
{
    Fake f;
    f.running = {7};
    f.window = true;
    f.loadedAnswer = 1;
    const PluginStatus st = f.run(Request());
    CHECK(st.step == PluginStep::Loaded);
    CHECK(st.alreadyLoaded);
    CHECK_EQ(f.loads, 0);
}

TEST(plugin_waits_for_the_window_of_a_starting_game)
{
    Fake f;
    f.running = {7};
    f.windowAt = 500;
    const PluginStatus st = f.run(Request());
    CHECK(st.step == PluginStep::Loaded);
    CHECK_EQ(f.starts, 0);
    CHECK(f.now >= 1'500);
}

TEST(plugin_failures_say_what_to_do)
{
    {   // a bad file: nothing else is touched
        Fake f;
        f.fileError = "it is not there";
        const PluginStatus st = f.run(Request());
        CHECK(st.step == PluginStep::Failed);
        CHECK(Has(st.message, "it is not there"));
        CHECK(!st.hint.empty());
        CHECK_EQ(f.starts, 0);
        CHECK_EQ(f.loads, 0);
    }
    {   // not running and not allowed to start it
        Fake f;
        PluginRequest r = Request();
        r.mayStartGame = false;
        const PluginStatus st = f.run(r);
        CHECK(st.step == PluginStep::Failed);
        CHECK(Has(st.message, "Demo Game is not running"));
        CHECK_EQ(f.starts, 0);
    }
    {   // the store cannot be asked
        Fake f;
        f.startError = "no program is registered for it";
        const PluginStatus st = f.run(Request());
        CHECK(st.step == PluginStep::Failed);
        CHECK(Has(st.message, "no program is registered"));
        CHECK_EQ(f.loads, 0);
    }
    {   // the game never shows up
        Fake f;
        const PluginStatus st = f.run(Request());
        CHECK(st.step == PluginStep::Failed);
        CHECK(Has(st.message, "did not start within 10 seconds"));
        CHECK(st.startedGame);
        CHECK_EQ(f.loads, 0);
    }
    {   // the load itself fails
        Fake f;
        f.running = {7};
        f.window = true;
        f.loadError = "cannot open the game process: Access is denied (5)";
        f.loadHint = "Run Paradox as administrator.";
        const PluginStatus st = f.run(Request());
        CHECK(st.step == PluginStep::Failed);
        CHECK(Has(st.message, "Access is denied"));
        CHECK_EQ(st.hint, std::string("Run Paradox as administrator."));
    }
}

TEST(plugin_cancel_stops_the_wait_and_loads_nothing)
{
    Fake f;
    f.processAt = 1'000;
    f.cancelAt = 2'000;
    const PluginStatus st = f.run(Request());
    CHECK(st.step == PluginStep::Cancelled);
    CHECK_EQ(f.loads, 0);
    CHECK(f.now < 3'000);
}

TEST(plugin_follows_a_game_that_restarts_while_starting)
{
    // Some stores start the game, stop it and start it again: the first process goes away.
    Fake f;
    f.processAt = 500;
    PluginOps o = f.ops();
    bool swapped = false;
    const auto baseSleep = o.sleep;
    o.sleep = [&](unsigned ms) {
        baseSleep(ms);
        if (!swapped && f.now >= 1'500) {
            f.running = {77};
            swapped = true;
        }
        if (f.now >= 2'500) f.window = true;
    };
    const PluginStatus st = runPluginLoad(Request(), o);
    CHECK(st.step == PluginStep::Loaded);
    CHECK_EQ(st.pid, uint32_t{77});
    CHECK_EQ(f.loadedPid, uint32_t{77});
}

TEST(plugin_loader_runs_on_its_own_thread)
{
    Fake f;
    f.running = {7};
    f.window = true;
    PluginLoader loader;
    CHECK(loader.status().step == PluginStep::Idle);
    loader.start("demo", Request(), f.ops());
    for (int i = 0; i < 500 && loader.busy(); ++i) Sleep(10);
    REQUIRE(!loader.busy());
    CHECK(loader.status().step == PluginStep::Loaded);
    CHECK_EQ(loader.gameId(), std::string("demo"));
    loader.reset();
    CHECK(loader.status().step == PluginStep::Idle);
    CHECK(loader.gameId().empty());
}

// ------------------------------------------------------------------ the real thing, on our own target
namespace {

// The test's own copy of the Paradox RE target, waiting on its stdin. Stopped by its own handle.
class OwnTarget {
public:
    ~OwnTarget() { stop(); }
    bool start(const fs::path& exe, const fs::path& truth)
    {
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &lim, sizeof lim)) return false;
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE inRead = nullptr, outWrite = nullptr;
        if (!CreatePipe(&inRead, &in_, &sa, 0) || !CreatePipe(&out_, &outWrite, &sa, 0)) return false;
        SetHandleInformation(in_, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out_, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = inRead;
        si.hStdOutput = outWrite;
        si.hStdError = outWrite;
        std::wstring cmd = L"\"" + exe.wstring() + L"\" \"" + truth.wstring() + L"\"";
        PROCESS_INFORMATION pi{};
        // The target inherits this: without it Windows shows a "Bad Image" window for a broken DLL and
        // the load waits for a click.
        SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
                                       exe.parent_path().wstring().c_str(), &si, &pi);
        CloseHandle(inRead);
        CloseHandle(outWrite);
        if (!ok) return false;
        AssignProcessToJobObject(job_, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        pid_ = pi.dwProcessId;
        // "ready <pid>": the process is fully up.
        std::string line;
        char c = 0;
        DWORD n = 0;
        while (ReadFile(out_, &c, 1, &n, nullptr) && n == 1 && c != '\n')
            if (c != '\r') line.push_back(c);
        return line == "ready " + std::to_string(pid_);
    }
    uint32_t pid() const { return pid_; }
    void stop()
    {
        if (proc_) {
            if (WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT) {
                TerminateProcess(proc_, 0);
                WaitForSingleObject(proc_, 10000);
            }
            CloseHandle(proc_);
            proc_ = nullptr;
        }
        if (in_) { CloseHandle(in_); in_ = nullptr; }
        if (out_) { CloseHandle(out_); out_ = nullptr; }
        if (job_) { CloseHandle(job_); job_ = nullptr; }
    }

private:
    HANDLE job_ = nullptr, proc_ = nullptr, in_ = nullptr, out_ = nullptr;
    uint32_t pid_ = 0;
};

}  // namespace

TEST(plugin_windows_ops_load_a_dll_into_our_own_target)
{
    const fs::path dll = PARADOX_TEST_PLUGIN;
    REQUIRE(fs::is_regular_file(dll));
    const fs::path exe = test::targetExe();
    REQUIRE(!exe.empty());
    const fs::path work = fs::path(PARADOX_TEST_WORK) / "plugin";
    fs::create_directories(work);

    PluginOps ops = windowsPluginOps([] { return std::string("the test never starts a game"); });
    // The file check: a real x64 DLL passes, anything else is refused.
    CHECK_EQ(ops.checkFile(dll), std::string());
    test::writeText(work / "not-a-dll.dll", "plain text");
    CHECK(!ops.checkFile(work / "not-a-dll.dll").empty());
    CHECK(!ops.checkFile(work / "missing.dll").empty());

    OwnTarget target;
    REQUIRE(target.start(exe, work / "truth.json"));
    const uint32_t pid = target.pid();
    CHECK(ops.alive(pid));
    CHECK_EQ(ops.loaded(pid, dll), 0);

    // Only our own process is ever named: the process list and the window check are replaced.
    ops.findProcesses = [pid](const std::string&) { return std::vector<uint32_t>{pid}; };
    ops.hasMainWindow = [](uint32_t) { return true; };
    PluginRequest req;
    req.exeName = "target.exe";
    req.dll = dll;
    req.gameName = "the test target";
    req.mayStartGame = false;
    PluginStatus st = runPluginLoad(req, ops);
    CHECK_MSG(st.step == PluginStep::Loaded, st.message + " " + st.hint);
    CHECK(!st.alreadyLoaded);
    CHECK_EQ(st.pid, pid);
    CHECK_EQ(ops.loaded(pid, dll), 1);

    st = runPluginLoad(req, ops);
    CHECK(st.step == PluginStep::Loaded);
    CHECK(st.alreadyLoaded);

    // A file the process cannot load is reported, with the process left running.
    req.dll = work / "not-a-dll.dll";
    ops.checkFile = [](const fs::path&) { return std::string(); };   // get past the file check on purpose
    st = runPluginLoad(req, ops);
    CHECK(st.step == PluginStep::Failed);
    CHECK(Has(st.message, "refused"));
    CHECK(ops.alive(pid));

    target.stop();   // our own target, by its handle
    CHECK(!ops.alive(pid));
}

// ------------------------------------------------------------------ hotkey tones, real statuses
// The tone for a hotkey is chosen from two engine statuses (core/sounds.h). Here the statuses come
// from the real engine, attached by process id to the test's own target: a hotkey runs the same
// commands as these calls. The engine's hotkeys stay off, and nothing is played.
TEST(sounds_tone_from_real_engine_statuses)
{
    const fs::path exe = test::targetExe();
    REQUIRE(!exe.empty());
    const fs::path work = fs::path(PARADOX_TEST_WORK) / "sounds";
    fs::create_directories(work);
    OwnTarget target;
    REQUIRE(target.start(exe, work / "truth.json"));

    EngineOptions opt;
    opt.cheatFile = test::repoRoot() / "games" / "test-target" / "trainer.json";
    opt.pid = target.pid();
    opt.hotkeys = false;
    Engine eng(opt);
    REQUIRE(eng.start());
    for (int i = 0; i < 500 && eng.status().state != EngineState::Attached; ++i) Sleep(20);
    REQUIRE(eng.status().state == EngineState::Attached);

    // A switch goes on, then off.
    EngineStatus before = eng.status();
    REQUIRE(eng.toggle("god", true).ok);
    EngineStatus after = eng.status();
    CHECK(hotkeyTone(before, after) == Tone::On);
    before = after;
    REQUIRE(eng.toggle("god", false).ok);
    after = eng.status();
    CHECK(hotkeyTone(before, after) == Tone::Off);

    // A key that cannot do anything: this cheat needs the one that was just turned off. Twice,
    // as a key pressed twice.
    for (int i = 0; i < 2; ++i) {
        before = eng.status();
        const CommandResult r = eng.toggle("flag_bit", true);
        CHECK(!r.ok);
        after = eng.status();
        CHECK_MSG(hotkeyTone(before, after) == Tone::Fail, r.message);
    }

    // Nothing pressed: the game's values move and the engine keeps working, in silence.
    before = eng.status();
    Sleep(400);
    after = eng.status();
    CHECK(hotkeyTone(before, after) == Tone::None);

    // A frozen value is a switch like any other.
    before = eng.status();
    REQUIRE(eng.toggle("freeze_gold", true).ok);
    after = eng.status();
    CHECK(hotkeyTone(before, after) == Tone::On);
    Sleep(300);
    CHECK(hotkeyTone(after, eng.status()) == Tone::None);
    before = eng.status();
    REQUIRE(eng.toggle("freeze_gold", false).ok);
    CHECK(hotkeyTone(before, eng.status()) == Tone::Off);

    // A button that worked leaves nothing in the status to tell it from a click, so it is silent.
    before = eng.status();
    REQUIRE(eng.press("add_treasury").ok);
    CHECK(hotkeyTone(before, eng.status()) == Tone::None);

    // Detach turns every switch off by itself: no tone.
    REQUIRE(eng.toggle("god", true).ok);
    before = eng.status();
    eng.detach();
    CHECK(hotkeyTone(before, eng.status()) == Tone::None);

    eng.stop();
    target.stop();   // our own target, by its handle
}
