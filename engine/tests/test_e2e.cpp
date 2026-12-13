// End-to-end: the engine against its own copy of the Paradox RE test target.
//
// The test starts tools/paradox-re/tests/target/target.exe itself (building it with build.bat when
// missing), in a job object that kills it if the test dies, and gives the engine that exact PID.
// It never looks for, opens or stops any other process. The target is driven through its stdin
// command protocol ("get", "tick", ...), which is also the ground truth for every value check.
//
// Cheat file: engine/tests/data/e2e/trainer.json + sigs.ini, copied to the build tree with
// game.builds set to the build of the target.exe in use.
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <thread>

#include "paradox/engine.h"
#include "paradox/json.h"
#include "test_framework.h"

using namespace paradox;
using namespace std::chrono_literals;

namespace {

// ------------------------------------------------------------------ the target process
class Target {
public:
    ~Target() { stop(); }

    bool start(const std::filesystem::path& exe, const std::filesystem::path& truth)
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
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                                       nullptr, exe.parent_path().wstring().c_str(), &si, &pi);
        CloseHandle(inRead);
        CloseHandle(outWrite);
        if (!ok) return false;
        AssignProcessToJobObject(job_, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        pid_ = pi.dwProcessId;
        const std::string ready = readLine();
        return ready == "ready " + std::to_string(pid_);
    }

    uint32_t pid() const { return pid_; }

    // One command, one answer line ("ok ..." / "err ...").
    std::string cmd(const std::string& line)
    {
        const std::string text = line + "\n";
        DWORD n = 0;
        if (!in_ || !WriteFile(in_, text.data(), static_cast<DWORD>(text.size()), &n, nullptr)) return "err pipe";
        return readLine();
    }
    // "ok <value>" -> "<value>"
    std::string get(const std::string& name)
    {
        const std::string r = cmd("get " + name);
        return r.rfind("ok ", 0) == 0 ? r.substr(3) : "?" + r;
    }
    double getD(const std::string& name) { return std::strtod(get(name).c_str(), nullptr); }
    long long getI(const std::string& name) { return std::strtoll(get(name).c_str(), nullptr, 10); }
    unsigned long long getU(const std::string& name) { return std::strtoull(get(name).c_str(), nullptr, 10); }

    bool readMem(uint64_t addr, void* out, size_t n) const
    {
        SIZE_T got = 0;
        return proc_ && ReadProcessMemory(proc_, reinterpret_cast<LPCVOID>(addr), out, n, &got) && got == n;
    }

    // Stops this process (only this one: by its own handle).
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
    std::string readLine()
    {
        std::string line;
        for (;;) {
            char c = 0;
            DWORD n = 0;
            if (!out_ || !ReadFile(out_, &c, 1, &n, nullptr) || n == 0) return line.empty() ? "err eof" : line;
            if (c == '\n') break;
            if (c != '\r') line += c;
        }
        return line;
    }

    HANDLE job_ = nullptr, proc_ = nullptr, in_ = nullptr, out_ = nullptr;
    uint32_t pid_ = 0;
};

// ------------------------------------------------------------------ helpers
bool waitFor(const std::function<bool()>& cond, std::chrono::milliseconds limit = 10s)
{
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (cond()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return cond();
}

std::optional<CheatState> cheat(const EngineStatus& s, const std::string& id)
{
    for (const CheatState& c : s.cheats)
        if (c.id == id) return c;
    return std::nullopt;
}

std::optional<SignatureState> signature(const EngineStatus& s, const std::string& name)
{
    for (const SignatureState& g : s.signatures)
        if (g.name == name) return g;
    return std::nullopt;
}

bool isOn(Engine& e, const std::string& id)
{
    const auto c = cheat(e.status(), id);
    return c && c->on;
}

bool isAvailable(Engine& e, const std::string& id)
{
    const auto c = cheat(e.status(), id);
    return c && c->available;
}

uint64_t engineBits(Engine& e, const std::string& value)
{
    const auto v = e.readValue(value);
    return v && v->ok ? v->value.toBits64() : ~0ull;
}

std::string describe(const EngineStatus& s)
{
    std::string t = std::string("state ") + engineStateName(s.state) + ": " + s.message;
    for (const std::string& l : s.log) t += "\n        log: " + l;
    for (const Problem& p : s.fileProblems) t += "\n        file: " + p.str();
    return t;
}

// Writes the e2e cheat file next to its sigs.ini in the build tree; builds[] names the PE identity
// of 'exe' (or a wrong one).
std::filesystem::path writeCheatFile(const std::filesystem::path& exe, bool rightBuild)
{
    const auto src = test::testData() / "e2e";
    const auto dir = test::workDir() / "e2e";
    json::Value doc;
    json::Error err;
    if (!json::parse(test::readText(src / "trainer.json"), doc, err)) return {};
    ModuleImage img;
    std::string why;
    if (!ModuleImage::fromFile(exe, img, why)) return {};
    json::Value build = json::Value::object();
    build.set("label", json::Value::string(rightBuild ? "e2e build" : "some other build"));
    char ts[32], size[32];
    std::snprintf(ts, sizeof ts, "0x%X", rightBuild ? img.timestamp : img.timestamp ^ 0x1234u);
    std::snprintf(size, sizeof size, "0x%X", img.sizeOfImage);
    build.set("pe_timestamp", json::Value::string(ts));
    build.set("size_of_image", json::Value::string(size));
    json::Value builds = json::Value::array();
    builds.push(build);
    for (auto& [k, v] : doc.members())
        if (k == "game") v.set("builds", builds);
    const auto file = dir / (rightBuild ? "trainer.json" : "trainer-other-build.json");
    test::writeText(file, doc.dump());
    test::writeText(dir / "sigs.ini", test::readText(src / "sigs.ini"));
    return file;
}

bool approx(double a, double b) { return std::fabs(a - b) <= 1e-6 * std::max(1.0, std::fabs(b)); }

// Every value the engine reads equals what the target reports.
void checkAllValues(Engine& eng, Target& t)
{
    const std::vector<ValueState> vals = eng.readValues();
    CHECK_EQ(vals.size(), size_t{14});
    for (const ValueState& v : vals) {
        CHECK_MSG(v.ok, v.name + ": " + v.error);
        if (!v.ok || v.name == "player_index" || v.name == "god") continue;
        const std::string truth = t.get(v.name);
        bool same = false;
        if (isFloatType(v.type)) same = approx(v.value.toDouble(), std::strtod(truth.c_str(), nullptr));
        else if (v.type == ValueType::U64) same = v.value.toBits64() == std::strtoull(truth.c_str(), nullptr, 10);
        else same = static_cast<long long>(v.value.toBits64()) == std::strtoll(truth.c_str(), nullptr, 10);
        CHECK_MSG(same, v.name + ": engine " + v.text + ", target " + truth);
    }
}

std::vector<uint8_t> codeAt(Target& t, uint64_t addr)
{
    std::vector<uint8_t> b(3);
    if (!t.readMem(addr, b.data(), b.size())) b.clear();
    return b;
}

const std::vector<uint8_t> kOriginal = {0xFF, 0x42, 0x04};
const std::vector<uint8_t> kNops = {0x90, 0x90, 0x90};

}  // namespace

TEST(e2e_engine_against_target)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto cheatFile = writeCheatFile(exe, true);
    REQUIRE(!cheatFile.empty());

    Target a;
    REQUIRE(a.start(exe, test::workDir() / "e2e" / "truth-a.json"));
    CHECK_EQ(a.cmd("ping"), std::string("ok pong"));

    EngineOptions opt;
    opt.cheatFile = cheatFile;
    opt.pid = a.pid();
    opt.hotkeys = true;   // one unusual combination (Ctrl+Shift+Alt+F20), removed at stop()
    Engine eng(opt);
    REQUIRE(eng.start());
    CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached; }), describe(eng.status()));
    EngineStatus s = eng.status();
    REQUIRE(s.state == EngineState::Attached);

    // ---------------------------------------------------------------- attach facts
    CHECK_EQ(s.pid, a.pid());
    CHECK(s.processFound);
    CHECK_EQ(s.attachCount, 1);
    CHECK(s.build == BuildCheck::Verified);
    CHECK_EQ(s.buildLabel, std::string("e2e build"));
    CHECK_EQ(s.signaturesTotal, 13);
    CHECK_MSG(s.signaturesOk == 13, describe(s));
    for (const SignatureState& g : s.signatures) CHECK_MSG(g.ok, g.name + ": " + g.status + " " + g.error);
    CHECK(s.antiCheat.empty());
    CHECK(!s.cheatsBlocked);
    const auto god = cheat(s, "god");
    REQUIRE(god);
    CHECK_MSG(god->hotkeyStatus == "registered" || god->hotkeyStatus == "keyboard hook", god->hotkeyStatus);
    CHECK_MSG(waitFor([&] {
                  const EngineStatus st = eng.status();
                  for (const CheatState& c : st.cheats)
                      if (c.id != "resync" && !c.available) return false;
                  return true;
              }),
              describe(eng.status()));
    s = eng.status();
    for (const CheatState& c : s.cheats) {
        if (c.id == "resync") {
            CHECK(!c.available);
            CHECK_MSG(c.reason.find("plugin required") == 0, c.reason);
        } else {
            CHECK_MSG(c.available, c.id + ": " + c.reason);
        }
    }
    CommandResult r = eng.press("resync");
    CHECK_MSG(!r.ok && r.message.find("plugin required") == 0, r.message);

    // ---------------------------------------------------------------- reads (every type)
    checkAllValues(eng, a);
    CHECK_EQ(engineBits(eng, "player_index"), uint64_t{2});
    CHECK_EQ(engineBits(eng, "god"), uint64_t{0});
    CHECK(!eng.readValue("nothing").has_value());

    // ---------------------------------------------------------------- number / slider set
    r = eng.setNumber("treasury", 5000000.25);
    CHECK_MSG(r.ok, r.message);
    CHECK(approx(a.getD("treasury"), 5000000.25));
    r = eng.setNumber("treasury", int64_t{1000000000000000});
    CHECK(r.ok);
    CHECK_EQ(a.get("treasury"), std::string("1000000000000000"));
    r = eng.setNumber("gold", int64_t{4242});
    CHECK(r.ok);
    CHECK_EQ(a.getI("gold"), 4242LL);
    r = eng.setNumber("gold", -50.0);   // below min: clamped to 0
    CHECK(r.ok);
    CHECK_EQ(a.getI("gold"), 0LL);
    r = eng.setNumber("ammo", 70000.0);   // above max (u16): clamped
    CHECK(r.ok);
    CHECK_EQ(a.getI("ammo"), 65535LL);
    r = eng.setNumber("health", 55.5);
    CHECK(r.ok);
    CHECK(approx(a.getD("health"), 55.5));
    r = eng.setNumber("population", 1234567.0);
    CHECK(r.ok);
    CHECK_EQ(a.getI("population"), 1234567LL);
    r = eng.setNumber("ticks", int64_t{1} << 40);
    CHECK(r.ok);
    CHECK_EQ(a.getU("ticks"), 1ULL << 40);
    r = eng.setNumber("turn", 4000000000.0);
    CHECK(r.ok);
    CHECK_EQ(a.getU("turn"), 4000000000ULL);
    CHECK_EQ(eng.status().cheats.size(), size_t{21});
    // stored control value applied by press (what a hotkey does)
    CHECK(eng.setControlValue("gold", 777).ok);
    CHECK_EQ(a.getI("gold"), 0LL);   // not applied yet
    CHECK(eng.press("gold").ok);
    CHECK_EQ(a.getI("gold"), 777LL);
    r = eng.setNumber("god", 1.0);
    CHECK(!r.ok);   // not a number/slider cheat

    // ---------------------------------------------------------------- multiply sliders
    a.cmd("set approval 50.5");
    r = eng.setNumber("approval_factor", 2.0);
    CHECK_MSG(r.ok, r.message);
    CHECK(approx(a.getD("approval"), 101.0));
    r = eng.setNumber("approval_factor", 10.0);   // above max 4: clamped to 4
    CHECK(r.ok);
    CHECK(approx(a.getD("approval"), 404.0));
    a.cmd("set score 9000000001");
    r = eng.setNumber("score_factor", 1.5);
    CHECK(r.ok);
    CHECK_EQ(a.getI("score"), 13500000002LL);   // 13500000001.5 rounded

    // ---------------------------------------------------------------- buttons
    const double t0 = a.getD("treasury");
    r = eng.press("add_treasury");
    CHECK_MSG(r.ok, r.message);
    CHECK(approx(a.getD("treasury"), t0 + 10000));
    a.cmd("set gold 500");
    CHECK(eng.press("add_gold").ok);
    CHECK_EQ(a.getI("gold"), 600LL);
    CHECK(eng.press("take_gold").ok);
    CHECK_EQ(a.getI("gold"), -400LL);   // no min/max on buttons
    CHECK(eng.press("set_score").ok);
    CHECK_EQ(a.getI("score"), 123456789012LL);
    CHECK(eng.press("morale_low").ok);
    CHECK_EQ(a.getI("morale"), -100LL);

    // ---------------------------------------------------------------- select
    a.cmd("set tech 7");
    r = eng.select("tech_level", 1);
    CHECK_MSG(r.ok, r.message);
    CHECK_EQ(a.getI("tech"), 20LL);
    CHECK_EQ(cheat(eng.status(), "tech_level")->selected, 1);
    CHECK(!eng.select("tech_level", 2).ok);
    CHECK(eng.press("tech_level").ok);   // next option (wraps)
    CHECK_EQ(a.getI("tech"), 1LL);

    // ---------------------------------------------------------------- toggle set + bits + requires
    a.cmd("set flags 66");   // 0x42
    r = eng.toggle("flag_bit", true);
    CHECK(!r.ok);   // requires god
    CHECK_MSG(r.message.find("first") != std::string::npos, r.message);
    CHECK(eng.toggle("god", true).ok);
    CHECK_EQ(engineBits(eng, "god"), uint64_t{1});
    CHECK(eng.toggle("flag_bit", true).ok);
    CHECK_EQ(a.getI("flags"), 66LL | 0x80);
    a.cmd("set tech 15");
    a.cmd("tick");   // the target sets bit 0 (tech >= 10); bit 7 stays
    CHECK_EQ(a.getI("flags"), 66LL | 0x80 | 1);
    CHECK(eng.toggle("god", false).ok);   // turns flag_bit off too (it requires god)
    CHECK(!isOn(eng, "flag_bit"));
    CHECK_EQ(a.getI("flags"), 66LL | 1);
    CHECK_EQ(engineBits(eng, "god"), uint64_t{0});
    CHECK(eng.press("god").ok);   // press flips a toggle
    CHECK(isOn(eng, "god"));
    CHECK(eng.press("god").ok);
    CHECK(!isOn(eng, "god"));

    // ---------------------------------------------------------------- freeze
    const double frozen = a.getD("treasury");
    CHECK(eng.toggle("freeze_treasury", true).ok);
    a.cmd("tick 4");   // the target adds 4 x 25
    CHECK_MSG(waitFor([&] { return approx(a.getD("treasury"), frozen); }, 3s), a.get("treasury"));
    CHECK(eng.toggle("freeze_gold_100", true).ok);
    CHECK_EQ(a.getI("gold"), 100LL);   // 'to' is written at once
    a.cmd("tick");
    CHECK(waitFor([&] { return a.getI("gold") == 100; }, 3s));
    // freeze holds against a running game too
    a.cmd("auto 5");
    std::this_thread::sleep_for(600ms);
    a.cmd("auto 0");
    CHECK(waitFor([&] { return approx(a.getD("treasury"), frozen) && a.getI("gold") == 100; }, 3s));
    CHECK(eng.toggle("freeze_treasury", false).ok);
    CHECK(eng.toggle("freeze_gold_100", false).ok);
    std::this_thread::sleep_for(300ms);
    a.cmd("tick 2");
    CHECK(approx(a.getD("treasury"), frozen + 50));
    CHECK_EQ(a.getI("gold"), 102LL);

    // ---------------------------------------------------------------- patch
    const auto site = signature(eng.status(), "gold_inc");
    REQUIRE(site && site->ok);
    const uint64_t siteAddr = site->result;
    CHECK(codeAt(a, siteAddr) == kOriginal);
    r = eng.toggle("no_gold_tick", true);
    CHECK_MSG(r.ok, r.message);
    CHECK(codeAt(a, siteAddr) == kNops);
    a.cmd("set gold 10");
    a.cmd("tick 3");
    CHECK_EQ(a.getI("gold"), 10LL);   // the increment is gone
    CHECK(eng.toggle("no_gold_tick", false).ok);
    CHECK(codeAt(a, siteAddr) == kOriginal);
    a.cmd("tick 3");
    CHECK_EQ(a.getI("gold"), 13LL);

    // ---------------------------------------------------------------- online block (multiplayer: blocked)
    CHECK(eng.toggle("god", true).ok);
    CHECK(eng.toggle("no_gold_tick", true).ok);
    eng.setOnlineSession(true);
    s = eng.status();
    CHECK(s.cheatsBlocked);
    CHECK(!isOn(eng, "god"));
    CHECK(!isOn(eng, "no_gold_tick"));
    CHECK_EQ(engineBits(eng, "god"), uint64_t{0});   // its off action ran
    CHECK(codeAt(a, siteAddr) == kOriginal);
    r = eng.toggle("god", true);
    CHECK_MSG(!r.ok && r.message.find("online") != std::string::npos, r.message);
    CHECK(waitFor([&] { return !isAvailable(eng, "gold"); }));
    eng.setOnlineSession(false);
    CHECK(!eng.status().cheatsBlocked);
    CHECK(eng.toggle("god", true).ok);

    // ---------------------------------------------------------------- detach restores, attach resumes
    CHECK(eng.toggle("no_gold_tick", true).ok);
    CHECK(eng.toggle("freeze_gold_100", true).ok);
    CHECK(codeAt(a, siteAddr) == kNops);
    eng.detach();
    s = eng.status();
    CHECK(s.state == EngineState::Detached);
    CHECK(codeAt(a, siteAddr) == kOriginal);
    for (const CheatState& c : s.cheats) {
        CHECK_MSG(!c.on, c.id + " still on after detach");
        CHECK(!c.available);
    }
    a.cmd("tick 2");
    std::this_thread::sleep_for(300ms);
    CHECK_EQ(a.getI("gold"), 102LL);   // not frozen any more, and the increment is back
    CHECK(!eng.toggle("god", true).ok);
    CHECK(!eng.press("add_gold").ok);
    eng.attach();
    CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached; }), describe(eng.status()));
    CHECK_EQ(eng.status().attachCount, 2);
    checkAllValues(eng, a);

    // ---------------------------------------------------------------- the game exits and restarts
    CHECK(waitFor([&] { return isAvailable(eng, "no_gold_tick"); }));
    CHECK(eng.toggle("no_gold_tick", true).ok);
    CHECK(eng.toggle("freeze_treasury", true).ok);
    a.stop();   // our own target, by its handle
    CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Waiting; }), describe(eng.status()));
    s = eng.status();
    CHECK(!s.processFound);
    for (const CheatState& c : s.cheats) CHECK_MSG(!c.on, c.id + " still on after the game exited");

    Target b;
    REQUIRE(b.start(exe, test::workDir() / "e2e" / "truth-b.json"));
    eng.setTargetPid(b.pid());
    CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached && eng.status().pid == b.pid(); }),
              describe(eng.status()));
    s = eng.status();
    CHECK_EQ(s.attachCount, 3);
    CHECK_EQ(s.signaturesOk, 13);
    checkAllValues(eng, b);
    const auto siteB = signature(s, "gold_inc");
    REQUIRE(siteB && siteB->ok);
    CHECK(codeAt(b, siteB->result) == kOriginal);
    CHECK(waitFor([&] { return isAvailable(eng, "no_gold_tick"); }));
    CHECK(eng.toggle("no_gold_tick", true).ok);
    CHECK(eng.toggle("freeze_treasury", true).ok);
    CHECK(codeAt(b, siteB->result) == kNops);

    // ---------------------------------------------------------------- stop() restores everything
    eng.stop();
    CHECK(eng.status().state == EngineState::Stopped);
    CHECK(codeAt(b, siteB->result) == kOriginal);
    const double tb = b.getD("treasury");
    b.cmd("tick");
    std::this_thread::sleep_for(300ms);
    CHECK(approx(b.getD("treasury"), tb + 25));   // no longer frozen
    CHECK_EQ(b.cmd("ping"), std::string("ok pong"));
    b.stop();
}

TEST(e2e_unknown_build_and_destructor_restores)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto cheatFile = writeCheatFile(exe, false);
    REQUIRE(!cheatFile.empty());
    Target t;
    REQUIRE(t.start(exe, test::workDir() / "e2e" / "truth-c.json"));
    uint64_t siteAddr = 0;
    {
        EngineOptions opt;
        opt.cheatFile = cheatFile;
        opt.pid = t.pid();
        opt.hotkeys = false;
        Engine eng(opt);
        REQUIRE(eng.start());
        CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached; }), describe(eng.status()));
        const EngineStatus s = eng.status();
        CHECK(s.build == BuildCheck::NotVerified);
        CHECK_EQ(cheat(s, "god")->hotkeyStatus, std::string("off"));
        CHECK_EQ(cheat(s, "god")->hotkey, std::string("Ctrl+Shift+Alt+F20"));
        const auto site = signature(s, "gold_inc");
        REQUIRE(site && site->ok);
        siteAddr = site->result;
        CHECK(waitFor([&] { return isAvailable(eng, "no_gold_tick"); }));
        CHECK(eng.toggle("no_gold_tick", true).ok);
        CHECK(eng.toggle("freeze_gold_100", true).ok);
        CHECK(codeAt(t, siteAddr) == kNops);
    }   // ~Engine restores the patch and stops the freeze
    CHECK(codeAt(t, siteAddr) == kOriginal);
    t.cmd("tick");
    std::this_thread::sleep_for(300ms);
    CHECK_EQ(t.getI("gold"), 101LL);
    t.stop();
}

TEST(e2e_bad_cheat_file)
{
    const auto dir = test::workDir() / "e2e-bad";
    test::writeText(dir / "trainer.json", "{\"format\": 1}");
    EngineOptions opt;
    opt.cheatFile = dir / "trainer.json";
    opt.pid = 0;   // never used: the file has errors, so nothing is searched or opened
    opt.hotkeys = false;
    Engine eng(opt);
    CHECK(!eng.start());
    const EngineStatus s = eng.status();
    CHECK(s.state == EngineState::BadFile);
    CHECK(!s.fileProblems.empty());
    CHECK(!eng.toggle("x", true).ok);
}
