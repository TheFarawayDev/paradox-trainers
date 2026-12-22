// The engine and in-game helpers (trainer.plugin), end to end: it loads a stand-in helper into a
// process this test starts, waits for it, keeps it informed and says in plain words when something
// cannot be used. The test only ever touches the process it started.
#include <windows.h>

#include <functional>
#include <thread>

#include "paradox/engine.h"
#include "paradox/process.h"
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

// Captures, code caves and 4-byte pointers in a 32-bit game (helper/game32.cpp).
TEST(captures_and_caves_in_a_32bit_game)
{
    const auto dir = test::workDir() / "game32";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    test::writeText(dir / "sigs.ini",
                    "[player]\npattern = 55 8B EC 83 EC 44 8B 01 85 C0\nkind = capture\nregister = ecx\nsteal = 6\nlive = 2000\n"
                    "[earn]\npattern = 55 8B EC FF 41 08 FF 41 04 8B 41 04 5D C3\nresolve = +6\nkind = address\n"
                    "[home]\npattern = A1 ? ? ? ? 8B 40 04 33 D2 C3\nresolve = +1\nkind = address\n");
    // cmp ecx, [slot]; jne L1; add dword [ecx+4], 100; jmp L2; L1: inc dword [ecx+4]; L2: mov eax, [ecx+4]; jmp site+6
    test::writeText(dir / "trainer.json", R"({"format": 1,
        "game": {"id": "game32", "name": "Game", "process": "paradox_game32.exe"},
        "trainer": {"version": "0.1.0", "author": "thefarawaydev", "updated": "2026-12-21", "multiplayer": "blocked", "plugin": null},
        "signatures": "sigs.ini",
        "categories": [{"id": "money", "name": "Money and resources"}],
        "values": {
            "money": {"type": "i32", "address": "player + 4"},
            "ticks": {"type": "i32", "address": "player + 8"},
            "mate": {"type": "u32", "address": "player + 0xC"},
            "mate_money": {"type": "i32", "address": "ptr32(player + 0xC) + 4"},
            "own_money": {"type": "i32", "address": "ptr32(ptr32(player + 0xC) + 0xC) + 4"},
            "home_money": {"type": "i32", "address": "ptr32(ptr32(home)) + 4"},
            "odd": {"type": "i32", "address": "ptr32(player + 0xD) + 4"}
        },
        "cheats": [
            {"id": "money", "name": "Money", "category": "money", "control": "number", "action": "set", "value": "money", "min": 0, "max": 100000000, "step": 100},
            {"id": "boost", "name": "Boost", "category": "money", "control": "toggle", "action": "patch", "site": "earn", "value": "mate",
             "original": "FF 41 ?? 8B 41 04", "cave": "3B 0D slot 75 06 83 41 04 64 EB 03 FF 41 @2 8B 41 04 E9 site+6"}
        ]})");
    Host host(PARADOX_GAME32);
    REQUIRE(host.pid() != 0);
    Process proc;
    std::string err;
    REQUIRE(proc.open(host.pid(), err));
    CHECK(proc.is32Bit());
    const auto signature = [](Engine& e, const std::string& name) {
        for (const SignatureState& s : e.status().signatures)
            if (s.name == name) return s;
        return SignatureState{};
    };
    const auto code = [&](uint64_t at) {
        std::vector<uint8_t> b(6);
        CHECK(proc.read(at, b.data(), b.size()));
        return b;
    };
    const auto number = [](Engine& e, const std::string& name) { return static_cast<int64_t>(static_cast<int32_t>(value(e, name))); };
    const std::vector<uint8_t> lookCode{0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x44}, earnCode{0xFF, 0x41, 0x04, 0x8B, 0x41, 0x04};
    std::vector<uint8_t> jump;
    uint64_t look = 0, earn = 0;
    for (int round = 0; round < 2; ++round) {
        Engine e(options(dir / "trainer.json", host.pid()));
        REQUIRE(e.start());
        REQUIRE(waitFor([&] { return cheat(e, "money").available && cheat(e, "boost").available; }));
        const SignatureState hook = signature(e, "player");
        CHECK_EQ(hook.capture, std::string("live"));
        CHECK(hook.captured != 0 && hook.captured <= 0xFFFFFFFFull);
        look = hook.result;
        earn = signature(e, "earn").result;
        CHECK_EQ(code(look)[0], uint8_t{0xE9});
        if (round == 0) jump = code(look);
        else CHECK(code(look) == jump);   // the cave of the first time is found and used again

        // the pointers: from the ship to its mate and back
        CHECK(e.setNumber("money", int64_t{5000}).ok);
        CHECK(number(e, "money") >= 5000 && number(e, "money") < 6000);
        CHECK(number(e, "own_money") >= 5000);
        CHECK(number(e, "home_money") >= 5000);   // through a global whose address is in the code
        CHECK(number(e, "mate_money") < 5000 + round * 10'000'000);
        const auto odd = e.readValue("odd");
        CHECK(!odd || !odd->ok);
        const int64_t before = number(e, "ticks");
        CHECK(waitFor([&] { return number(e, "ticks") > before + 5; }));   // the game runs on through the cave

        // the patch acts on the ship in the slot only
        CHECK(code(earn) == earnCode);
        CHECK(e.toggle("boost", true).ok);
        CHECK_EQ(code(earn)[0], uint8_t{0xE9});
        std::this_thread::sleep_for(200ms);
        const int64_t mate0 = number(e, "mate_money"), own0 = number(e, "money"), ticks0 = number(e, "ticks");
        CHECK(waitFor([&] { return number(e, "ticks") >= ticks0 + 20; }));
        const int64_t mate1 = number(e, "mate_money"), own1 = number(e, "money"), ticks1 = number(e, "ticks");
        CHECK(mate1 - mate0 >= 19 * 100);
        CHECK(own1 - own0 >= 19 && own1 - own0 <= ticks1 - ticks0 + 2);
        if (round == 0) {
            CHECK(e.toggle("boost", false).ok);
            CHECK(code(earn) == earnCode);
        }
        e.stop();
        CHECK(code(look) == lookCode);
        CHECK(code(earn) == earnCode);
    }
    CHECK(proc.isRunning());
}

// A register of the other kind of game is said, and nothing is changed.
TEST(capture_register_of_the_wrong_kind)
{
    const auto dir = test::workDir() / "game32-reg";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    auto text = test::readText(test::workDir() / "game32" / "sigs.ini");
    const size_t at = text.find("ecx");
    REQUIRE(at != std::string::npos);
    test::writeText(dir / "sigs.ini", text.replace(at, 3, "rcx"));
    test::writeText(dir / "trainer.json", test::readText(test::workDir() / "game32" / "trainer.json"));
    Host host(PARADOX_GAME32);
    REQUIRE(host.pid() != 0);
    Engine e(options(dir / "trainer.json", host.pid()));
    REQUIRE(e.start());
    REQUIRE(waitFor([&] { return e.status().state == EngineState::Attached; }));
    CHECK(!cheat(e, "money").available);
    bool said = false;
    for (const SignatureState& s : e.status().signatures) said = said || s.error == "a 32-bit game has no register rcx";
    CHECK(said);
    e.stop();
}
