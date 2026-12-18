// The engine and in-game helpers (trainer.plugin), end to end: it loads a stand-in helper into a
// process this test starts, waits for it, keeps it informed and says in plain words when something
// cannot be used. The test only ever touches the process it started.
#include <windows.h>

#include <functional>
#include <thread>

#include "paradox/engine.h"
#include "test_framework.h"

using namespace paradox;
using namespace std::chrono_literals;

namespace {

class Host {
public:
    explicit Host(const std::filesystem::path& exe)
    {
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &lim, sizeof lim);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        std::wstring cmd = L"\"" + exe.wstring() + L"\"";
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi_)) return;
        AssignProcessToJobObject(job_, pi_.hProcess);
        ResumeThread(pi_.hThread);
    }
    ~Host()
    {
        if (pi_.hProcess) {
            TerminateProcess(pi_.hProcess, 0);
            WaitForSingleObject(pi_.hProcess, 5000);
            CloseHandle(pi_.hThread);
            CloseHandle(pi_.hProcess);
        }
        CloseHandle(job_);
    }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    uint32_t pid() const { return pi_.dwProcessId; }

private:
    HANDLE job_ = nullptr;
    PROCESS_INFORMATION pi_{};
};

bool waitFor(const std::function<bool()>& cond, std::chrono::milliseconds limit = 15s)
{
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return cond();
}

CheatState cheat(Engine& e, const std::string& id)
{
    for (const CheatState& c : e.status().cheats)
        if (c.id == id) return c;
    return {};
}

uint64_t value(Engine& e, const std::string& name)
{
    const auto v = e.readValue(name);
    return v && v->ok ? v->value.toBits64() : ~0ull;
}

std::filesystem::path folder(const char* name, bool withDll, const char* helperDll = PARADOX_HELPER_DLL)
{
    const auto dir = test::workDir() / name;
    const auto src = test::testData() / "helper";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    for (const char* f : {"trainer.json", "sigs.ini"}) test::writeText(dir / f, test::readText(src / f));
    const auto dll = dir / "paradox_helper_fixture.dll";
    std::filesystem::remove(dll, ec);
    if (withDll) std::filesystem::copy_file(helperDll, dll, ec);
    return dir / "trainer.json";
}

EngineOptions options(const std::filesystem::path& file, uint32_t pid)
{
    EngineOptions o;
    o.cheatFile = file;
    o.pid = pid;
    o.hotkeys = false;
    return o;
}

// The whole round, in a game of either kind: 64-bit, or 32-bit (the helper built for 32-bit too).
void useHelper(const char* gameExe, const char* helperDll, const char* name)
{
    Host host(gameExe);
    REQUIRE(host.pid() != 0);
    Engine e(options(folder(name, true, helperDll), host.pid()));
    REQUIRE(e.start());
    REQUIRE(waitFor([&] { return e.status().state == EngineState::Attached; }));
    REQUIRE(waitFor([&] { return cheat(e, "flag").available; }));

    // Something the helper does not offer yet, then does.
    if (!cheat(e, "late").available) CHECK_EQ(cheat(e, "late").reason, std::string("Not available right now. Load a save; for someone or something selected, select it in the game first."));
    CHECK(waitFor([&] { return cheat(e, "late").available; }));

    CHECK(waitFor([&] { return value(e, "seen") == 1; }));
    CHECK(e.toggle("flag", true).ok);
    CHECK(waitFor([&] { return value(e, "seen") == 3; }));

    CHECK(e.press("press").ok);
    CHECK(waitFor([&] { return value(e, "presses") == 1; }));
    CHECK_EQ(value(e, "press"), uint64_t{0});

    CHECK(e.setNumber("number", int64_t{42}).ok);
    CHECK_EQ(value(e, "number"), uint64_t{42});

    // A second Paradox finds the helper that is already there.
    e.stop();
    Engine again(options(test::workDir() / name / "trainer.json", host.pid()));
    REQUIRE(again.start());
    CHECK(waitFor([&] { return cheat(again, "number").available; }));
    CHECK_EQ(value(again, "number"), uint64_t{42});
    CHECK_EQ(value(again, "presses"), uint64_t{1});

    // The helper turns itself off (the fixture does so for 99) and says why.
    CHECK(again.setNumber("number", int64_t{99}).ok);
    CHECK(waitFor([&] { return cheat(again, "flag").reason == "Cheats are off in a multiplayer game."; }));
    again.stop();
}

}  // namespace

TEST(helper_is_loaded_and_used) { useHelper(PARADOX_HELPER_HOST, PARADOX_HELPER_DLL, "helper"); }

TEST(helper_in_a_32bit_game) { useHelper(PARADOX_HELPER_HOST32, PARADOX_HELPER_DLL32, "helper32"); }

TEST(helper_of_the_wrong_kind_is_refused)
{
    Host host(PARADOX_HELPER_HOST32);
    REQUIRE(host.pid() != 0);
    Engine e(options(folder("helper-wrong", true, PARADOX_HELPER_DLL), host.pid()));
    REQUIRE(e.start());
    CHECK(waitFor([&] { return cheat(e, "flag").reason.find("The trainer could not start in the game.") == 0; }));
    e.stop();
}

TEST(helper_missing_is_said)
{
    Host host(PARADOX_HELPER_HOST);
    REQUIRE(host.pid() != 0);
    Engine e(options(folder("helper-missing", false), host.pid()));
    REQUIRE(e.start());
    CHECK(waitFor([&] { return cheat(e, "flag").reason == "A part of this trainer is missing or damaged. Get a fresh copy of Paradox."; }));
    CHECK(!e.toggle("flag", true).ok);
    e.stop();
}
