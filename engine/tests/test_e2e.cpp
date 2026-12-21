// End-to-end: the engine against its own copy of the Paradox RE test target.
//
// The test starts tools/paradox-re/tests/target/target.exe itself (building it with build.bat when
// missing), in a job object that kills it if the test dies, and gives the engine that exact PID.
// It never looks for, opens or stops any other process. The target is driven through its stdin
// command protocol ("get", "tick", ...), which is also the ground truth for every value check.
//
// Capture signatures are tested against the target's "stack session": a wallet that lives on the
// stack of the target's game thread while a session runs, with no pointer to it anywhere but in rcx
// at the entry of WalletTick (see target.cpp).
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

#include "capture.h"   // engine/src: internal, for the orphan hook test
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
    CHECK_EQ(vals.size(), size_t{16});
    for (const ValueState& v : vals) {
        if (v.name.rfind("wallet_", 0) == 0) continue;   // behind the capture signature: see the capture tests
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

// ------------------------------------------------------------------ the stack session (capture tests)
// The first bytes of WalletTick, which the capture signature 'wallet' moves into its cave.
const std::vector<uint8_t> kWalletEntry = {0xF2, 0x0F, 0x10, 0x41, 0x38, 0x48, 0xFF, 0x41, 0x30};
constexpr uint64_t kWalletMoneyOffset = 0x38;
const std::vector<std::string> kWalletCheats = {"wallet_money", "add_wallet", "freeze_wallet", "wallet_gems"};

std::vector<uint8_t> bytesAt(Target& t, uint64_t addr, size_t n)
{
    std::vector<uint8_t> b(n);
    if (!t.readMem(addr, b.data(), n)) b.clear();
    return b;
}

struct WalletTruth {
    double money = 0;
    long long gems = 0;
    unsigned long long ticks = 0, address = 0;
};

// What the target's game thread last saw in its wallet ("wallet" command).
WalletTruth walletTruth(Target& t)
{
    WalletTruth w;
    const std::string r = t.cmd("wallet");
    if (std::sscanf(r.c_str(), "ok %lf %lld %llu %llu", &w.money, &w.gems, &w.ticks, &w.address) != 4) w.address = ~0ull;
    return w;
}

// "session start <depth>" -> the address of the wallet (0 on failure).
uint64_t startSession(Target& t, int depth)
{
    const std::string r = t.cmd("session start " + std::to_string(depth));
    return r.rfind("ok ", 0) == 0 ? std::strtoull(r.c_str() + 3, nullptr, 10) : 0;
}

// The 8 bytes where a session's money was. After "session stop" the target fills its old stack with
// 0xEE bytes, so anything else there was written by someone else.
uint64_t staleMoneyBits(Target& t, uint64_t wallet)
{
    uint64_t bits = 0;
    return t.readMem(wallet + kWalletMoneyOffset, &bits, sizeof bits) ? bits : 0;
}
constexpr uint64_t kScrubbed = 0xEEEEEEEEEEEEEEEEull;

std::string captureOf(Engine& e, const std::string& name = "wallet")
{
    const auto g = signature(e.status(), name);
    return g ? g->capture : "?";
}

bool walletWaiting(Engine& e, const char* reason)
{
    const EngineStatus s = e.status();
    for (const std::string& id : kWalletCheats) {
        const auto c = cheat(s, id);
        if (!c || c->available || !c->waiting || c->reason != reason) return false;
    }
    return true;
}

bool walletAvailable(Engine& e)
{
    const EngineStatus s = e.status();
    for (const std::string& id : kWalletCheats) {
        const auto c = cheat(s, id);
        if (!c || !c->available) return false;
    }
    return true;
}

std::string walletReport(Engine& e)
{
    const EngineStatus s = e.status();
    std::string t;
    if (const auto g = signature(s, "wallet"))
        t += "capture " + g->capture + ", hits " + std::to_string(g->captureHits) + ", status " + g->status + " " + g->error;
    for (const std::string& id : kWalletCheats)
        if (const auto c = cheat(s, id)) t += "\n        " + id + ": " + (c->available ? "available" : c->reason) + (c->waiting ? " (waiting)" : "");
    return t + "\n        " + describe(s);
}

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
    CHECK_EQ(s.signaturesTotal, 14);
    CHECK_MSG(s.signaturesOk == 14, describe(s));
    for (const SignatureState& g : s.signatures) CHECK_MSG(g.ok, g.name + ": " + g.status + " " + g.error);
    CHECK(s.antiCheat.empty());
    CHECK(!s.cheatsBlocked);
    const auto god = cheat(s, "god");
    REQUIRE(god);
    CHECK_MSG(god->hotkeyStatus == "registered" || god->hotkeyStatus == "keyboard hook", god->hotkeyStatus);
    const auto isWallet = [](const std::string& id) { return std::find(kWalletCheats.begin(), kWalletCheats.end(), id) != kWalletCheats.end(); };
    CHECK_MSG(waitFor([&] {
                  const EngineStatus st = eng.status();
                  for (const CheatState& c : st.cheats)
                      if (c.id != "resync" && !isWallet(c.id) && !c.available) return false;
                  return true;
              }),
              describe(eng.status()));
    s = eng.status();
    for (const CheatState& c : s.cheats) {
        if (c.id == "resync") {
            CHECK(!c.available);
            CHECK(!c.waiting);
            CHECK_MSG(c.reason.find("plugin required") == 0, c.reason);
        } else if (isWallet(c.id)) {
            // no stack session is running: the capture has nothing yet
            CHECK(!c.available);
            CHECK(c.waiting);
            CHECK_EQ(c.reason, std::string(kCaptureWaiting));
        } else {
            CHECK_MSG(c.available, c.id + ": " + c.reason);
            CHECK(!c.waiting);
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
    CHECK_EQ(eng.status().cheats.size(), size_t{25});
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
    CHECK_EQ(s.signaturesOk, 14);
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

// ---------------------------------------------------------------------------------------------
// Capture signatures: a value on the stack of the target's game thread.
TEST(e2e_capture_stack_value)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto cheatFile = writeCheatFile(exe, true);
    REQUIRE(!cheatFile.empty());
    Target t;
    REQUIRE(t.start(exe, test::workDir() / "e2e" / "truth-capture.json"));

    EngineOptions opt;
    opt.cheatFile = cheatFile;
    opt.pid = t.pid();
    opt.hotkeys = false;
    Engine eng(opt);
    REQUIRE(eng.start());
    CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached; }), describe(eng.status()));
    EngineStatus s = eng.status();
    REQUIRE(s.state == EngineState::Attached);

    // ---------------------------------------------------------------- hooked at attach, nothing captured yet
    const auto sig = signature(s, "wallet");
    REQUIRE(sig);
    CHECK_MSG(sig->ok && sig->isCapture, sig->status + " " + sig->error);
    const uint64_t site = sig->result;
    CHECK_MSG(sig->capture == "waiting", sig->capture);
    CHECK_EQ(sig->captured, uint64_t{0});
    CHECK_EQ(sig->captureHits, uint64_t{0});
    std::vector<uint8_t> hooked = bytesAt(t, site, kWalletEntry.size());
    REQUIRE(hooked.size() == kWalletEntry.size());
    CHECK_EQ(hooked[0], uint8_t{0xE9});                       // jmp rel32 to the cave
    for (size_t i = 5; i < hooked.size(); ++i) CHECK_EQ(hooked[i], uint8_t{0x90});
    CHECK_MSG(walletWaiting(eng, kCaptureWaiting), walletReport(eng));
    auto v = eng.readValue("wallet_money");
    REQUIRE(v);
    CHECK(!v->ok);
    CHECK(v->waiting);
    CHECK_EQ(v->address, uint64_t{0});
    CHECK_EQ(v->error, std::string(kCaptureWaiting));
    CommandResult r = eng.setNumber("wallet_money", 5.0);
    CHECK_MSG(!r.ok && r.message == kCaptureWaiting, r.message);
    r = eng.press("add_wallet");
    CHECK_MSG(!r.ok && r.message == kCaptureWaiting, r.message);
    r = eng.toggle("freeze_wallet", true);
    CHECK_MSG(!r.ok && r.message == kCaptureWaiting, r.message);
    CHECK(!isOn(eng, "freeze_wallet"));
    CHECK_EQ(t.cmd("ping"), std::string("ok pong"));   // the target runs with the hook in place

    // ---------------------------------------------------------------- a session starts: captured
    const uint64_t wallet1 = startSession(t, 0);
    REQUIRE(wallet1 != 0);
    CHECK_MSG(waitFor([&] { return walletAvailable(eng); }, 5s), walletReport(eng));
    s = eng.status();
    CHECK_EQ(signature(s, "wallet")->capture, std::string("live"));
    CHECK_EQ(signature(s, "wallet")->captured, wallet1);
    CHECK(signature(s, "wallet")->captureHits > 0);
    for (const std::string& id : kWalletCheats) CHECK(!cheat(s, id)->waiting);
    v = eng.readValue("wallet_money");
    REQUIRE(v);
    CHECK_MSG(v->ok && !v->waiting, v->error);
    CHECK_EQ(v->address, wallet1 + kWalletMoneyOffset);
    CHECK(approx(v->value.toDouble(), 1000.0));
    CHECK(approx(walletTruth(t).money, 1000.0));
    CHECK_EQ(engineBits(eng, "wallet_gems"), uint64_t{50});
    const unsigned long long ticksBefore = walletTruth(t).ticks;
    CHECK(waitFor([&] { return walletTruth(t).ticks > ticksBefore + 5; }, 5s));   // the hooked function still does its job

    // set, add, freeze
    r = eng.setNumber("wallet_money", 2500.5);
    CHECK_MSG(r.ok, r.message);
    CHECK_MSG(waitFor([&] { return approx(walletTruth(t).money, 2500.5); }, 3s), t.cmd("wallet"));
    r = eng.press("add_wallet");
    CHECK_MSG(r.ok, r.message);
    CHECK_MSG(waitFor([&] { return approx(walletTruth(t).money, 12500.5); }, 3s), t.cmd("wallet"));
    r = eng.setNumber("wallet_gems", int64_t{777});
    CHECK_MSG(r.ok, r.message);
    CHECK(waitFor([&] { return walletTruth(t).gems == 777; }, 3s));
    r = eng.toggle("freeze_wallet", true);
    CHECK_MSG(r.ok, r.message);
    CHECK(isOn(eng, "freeze_wallet"));
    const unsigned long long earnFrom = walletTruth(t).ticks;
    t.cmd("wallet earn 1");   // the session now adds 1 on every tick
    std::this_thread::sleep_for(1000ms);
    // frozen: pulled back to 12500.5 ten times a second, so it holds a small part of what the
    // session added in that second
    const WalletTruth earned = walletTruth(t);
    const double added = static_cast<double>(earned.ticks - earnFrom);
    CHECK_MSG(added >= 15, t.cmd("wallet"));
    CHECK_MSG(earned.money >= 12500.5 && earned.money - 12500.5 <= added * 0.6, t.cmd("wallet"));
    t.cmd("wallet earn 0");
    CHECK_MSG(waitFor([&] { return approx(walletTruth(t).money, 12500.5); }, 3s), t.cmd("wallet"));

    // ---------------------------------------------------------------- the session ends: stale, and no write
    CHECK_EQ(t.cmd("session stop"), std::string("ok"));   // the freeze is still on
    CHECK_MSG(waitFor([&] { return walletWaiting(eng, kCaptureStale); }, 5s), walletReport(eng));
    CHECK_EQ(captureOf(eng), std::string("stale"));
    CHECK(isOn(eng, "freeze_wallet"));   // paused, not switched off
    CHECK(cheat(eng.status(), "freeze_wallet")->lastError.empty());
    v = eng.readValue("wallet_money");
    CHECK(v && !v->ok && v->waiting);
    CHECK_EQ(v->error, std::string(kCaptureStale));
    CHECK_EQ(t.cmd("session scrub"), std::string("ok"));
    CHECK_EQ(staleMoneyBits(t, wallet1), kScrubbed);
    r = eng.setNumber("wallet_money", 99.0);
    CHECK_MSG(!r.ok && r.message == kCaptureStale, r.message);
    r = eng.press("add_wallet");
    CHECK_MSG(!r.ok && r.message == kCaptureStale, r.message);
    std::this_thread::sleep_for(600ms);   // six freeze ticks
    CHECK_EQ(staleMoneyBits(t, wallet1), kScrubbed);   // nothing wrote where the wallet was
    CHECK_EQ(t.cmd("ping"), std::string("ok pong"));

    // ---------------------------------------------------------------- a new session, deeper in the stack
    const uint64_t wallet2 = startSession(t, 24);
    REQUIRE(wallet2 != 0);
    CHECK(wallet2 != wallet1);
    CHECK(wallet2 + 0x4000 < wallet1);   // 24 frames of about 1 KB further down
    CHECK_MSG(waitFor([&] { return walletAvailable(eng); }, 5s), walletReport(eng));
    CHECK_EQ(signature(eng.status(), "wallet")->captured, wallet2);
    CHECK_EQ(eng.readValue("wallet_money")->address, wallet2 + kWalletMoneyOffset);
    // the freeze that was on continues by itself, with the value it was frozen at
    CHECK_MSG(waitFor([&] { return approx(walletTruth(t).money, 12500.5); }, 3s), t.cmd("wallet"));
    CHECK(eng.toggle("freeze_wallet", false).ok);
    std::this_thread::sleep_for(250ms);
    r = eng.setNumber("wallet_money", 42.0);
    CHECK_MSG(r.ok, r.message);
    CHECK_MSG(waitFor([&] { return approx(walletTruth(t).money, 42.0); }, 3s), t.cmd("wallet"));
    r = eng.press("add_wallet");
    CHECK_MSG(r.ok, r.message);
    CHECK_MSG(waitFor([&] { return approx(walletTruth(t).money, 10042.0); }, 3s), t.cmd("wallet"));
    std::this_thread::sleep_for(300ms);
    CHECK(approx(walletTruth(t).money, 10042.0));   // not frozen any more
    // a freeze started in this session ends with it too
    CHECK(eng.toggle("freeze_wallet", true).ok);
    CHECK_EQ(t.cmd("session stop"), std::string("ok"));
    CHECK_MSG(waitFor([&] { return walletWaiting(eng, kCaptureStale); }, 5s), walletReport(eng));
    CHECK_EQ(t.cmd("session scrub"), std::string("ok"));
    std::this_thread::sleep_for(400ms);
    CHECK_EQ(staleMoneyBits(t, wallet2), kScrubbed);
    CHECK_EQ(staleMoneyBits(t, wallet1), kScrubbed);
    CHECK(eng.toggle("freeze_wallet", false).ok);   // switching a paused freeze off works

    // ---------------------------------------------------------------- online block takes the hook out
    eng.setOnlineSession(true);
    CHECK_MSG(waitFor([&] { return bytesAt(t, site, kWalletEntry.size()) == kWalletEntry; }, 5s), walletReport(eng));
    eng.setOnlineSession(false);
    CHECK_MSG(waitFor([&] { return bytesAt(t, site, 1) == std::vector<uint8_t>{0xE9}; }, 5s), walletReport(eng));

    // ---------------------------------------------------------------- detach restores the code; the target runs on
    const uint64_t wallet3 = startSession(t, 3);
    REQUIRE(wallet3 != 0);
    CHECK_MSG(waitFor([&] { return walletAvailable(eng); }, 5s), walletReport(eng));
    CHECK(eng.toggle("freeze_wallet", true).ok);
    eng.detach();
    CHECK(eng.status().state == EngineState::Detached);
    CHECK(bytesAt(t, site, kWalletEntry.size()) == kWalletEntry);
    CHECK(!isOn(eng, "freeze_wallet"));
    r = eng.setNumber("wallet_money", 1.0);
    CHECK(!r.ok);
    const WalletTruth before = walletTruth(t);
    t.cmd("wallet earn 1");
    CHECK_MSG(waitFor([&] { const WalletTruth w = walletTruth(t); return w.ticks > before.ticks + 20 && w.money > before.money + 20; }, 5s),
              t.cmd("wallet"));   // ticking, and not frozen
    t.cmd("wallet earn 0");

    // attach again: a new hook, in the cave of before, and the same value
    std::vector<uint8_t> firstJump = hooked;
    eng.attach();
    CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached && walletAvailable(eng); }, 10s), walletReport(eng));
    CHECK_EQ(signature(eng.status(), "wallet")->captured, wallet3);
    CHECK(bytesAt(t, site, kWalletEntry.size()) == firstJump);   // the same jump: no second cave was allocated
    const double now = walletTruth(t).money;
    CHECK(approx(eng.readValue("wallet_money")->value.toDouble(), now));

    // ---------------------------------------------------------------- stop() restores too
    eng.stop();
    CHECK(bytesAt(t, site, kWalletEntry.size()) == kWalletEntry);
    const unsigned long long ticksAfter = walletTruth(t).ticks;
    CHECK(waitFor([&] { return walletTruth(t).ticks > ticksAfter + 20; }, 5s));
    CHECK_EQ(t.cmd("session stop"), std::string("ok"));
    CHECK_EQ(t.cmd("ping"), std::string("ok pong"));
    t.stop();
}

// Hooking and unhooking a function that another thread is running all the time.
TEST(e2e_capture_attach_detach_loop)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto cheatFile = writeCheatFile(exe, true);
    REQUIRE(!cheatFile.empty());
    Target t;
    REQUIRE(t.start(exe, test::workDir() / "e2e" / "truth-loop.json"));
    const uint64_t wallet = startSession(t, 5);
    REQUIRE(wallet != 0);
    t.cmd("wallet earn 1");   // every tick changes the wallet, so a lost or doubled tick shows
    t.cmd("auto 2");          // the target's other ticker runs as well

    EngineOptions opt;
    opt.cheatFile = cheatFile;
    opt.pid = t.pid();
    opt.hotkeys = false;
    Engine eng(opt);
    REQUIRE(eng.start());
    uint64_t site = 0;
    int captured = 0, presses = 0;
    const int kLoops = 25;
    for (int i = 0; i < kLoops; ++i) {
        if (i) eng.attach();
        const bool attached = waitFor([&] { return eng.status().state == EngineState::Attached; });
        CHECK_MSG(attached, describe(eng.status()));
        if (!attached) break;
        if (!site) site = signature(eng.status(), "wallet")->result;
        // most rounds wait for the capture, some detach as fast as they can
        if (i % 5 != 4) {
            const bool ok = waitFor([&] { return walletAvailable(eng); }, 5s);
            CHECK_MSG(ok, walletReport(eng));
            if (ok) {
                ++captured;
                CHECK_EQ(signature(eng.status(), "wallet")->captured, wallet);
                if (i % 2 == 0) {
                    const CommandResult r = eng.press("add_wallet");
                    CHECK_MSG(r.ok, r.message);
                    if (r.ok) ++presses;
                }
            }
        }
        eng.detach();
        CHECK(bytesAt(t, site, kWalletEntry.size()) == kWalletEntry);
        CHECK_EQ(t.cmd("ping"), std::string("ok pong"));
    }
    CHECK_EQ(captured, kLoops - kLoops / 5);
    CHECK_EQ(eng.status().attachCount, kLoops);
    // The target is alive and its session is the same one, still ticking. Its money is what it
    // started with, plus 1 for a tick (an add can swallow a tick or two: it is a read and a write
    // from outside), plus 10,000 for every press.
    const WalletTruth w1 = walletTruth(t);
    CHECK(waitFor([&] { return walletTruth(t).ticks > w1.ticks + 20; }, 5s));
    t.cmd("wallet earn 0");
    std::this_thread::sleep_for(100ms);
    const WalletTruth w = walletTruth(t);
    CHECK_EQ(w.address, static_cast<unsigned long long>(wallet));
    CHECK(presses >= 8);
    const double gained = w.money - 1000.0 - 10000.0 * presses;
    CHECK_MSG(gained > 0 && gained <= static_cast<double>(w.ticks), t.cmd("wallet"));
    eng.stop();
    CHECK(bytesAt(t, site, kWalletEntry.size()) == kWalletEntry);
    CHECK_EQ(t.cmd("session stop"), std::string("ok"));
    CHECK_EQ(t.cmd("ping"), std::string("ok pong"));
    t.stop();
}

// A trainer that crashed while attached leaves its jump in the game. The next attach takes the
// hook over (the pattern cannot match at the site while the jump is there) and removes it at the end.
TEST(e2e_capture_takes_over_orphan_hook)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto cheatFile = writeCheatFile(exe, true);
    REQUIRE(!cheatFile.empty());
    Target t;
    REQUIRE(t.start(exe, test::workDir() / "e2e" / "truth-orphan.json"));
    const uint64_t wallet = startSession(t, 2);
    REQUIRE(wallet != 0);

    // Find the site with a first engine, then put a hook in by hand and leave it there.
    uint64_t site = 0;
    {
        EngineOptions opt;
        opt.cheatFile = cheatFile;
        opt.pid = t.pid();
        opt.hotkeys = false;
        Engine first(opt);
        REQUIRE(first.start());
        CHECK_MSG(waitFor([&] { return first.status().state == EngineState::Attached; }), describe(first.status()));
        const auto g = signature(first.status(), "wallet");
        REQUIRE(g && g->ok);
        site = g->result;
    }
    REQUIRE(bytesAt(t, site, kWalletEntry.size()) == kWalletEntry);
    std::vector<uint8_t> orphanJump;
    {
        Process proc;
        std::string err;
        REQUIRE(proc.open(t.pid(), err));
        REQUIRE(proc.enableWrite(err));
        detail::CaptureHook hook;
        hook.name = "wallet";
        hook.spec.reg = 1;   // rcx
        hook.spec.steal = static_cast<int>(kWalletEntry.size());
        hook.spec.original = kWalletEntry;
        hook.site = site;
        detail::HookResult res = detail::HookResult::Busy;
        for (int i = 0; i < 200 && res == detail::HookResult::Busy; ++i) res = detail::installCapture(proc, hook, err);
        REQUIRE(res == detail::HookResult::Ok);
        orphanJump = bytesAt(t, site, kWalletEntry.size());
    }   // the handle closes; the jump stays, like after a crash
    REQUIRE(orphanJump.size() == kWalletEntry.size() && orphanJump[0] == 0xE9);
    const unsigned long long ticks0 = walletTruth(t).ticks;
    CHECK(waitFor([&] { return walletTruth(t).ticks > ticks0 + 10; }, 5s));   // the game runs on with it

    EngineOptions opt;
    opt.cheatFile = cheatFile;
    opt.pid = t.pid();
    opt.hotkeys = false;
    Engine eng(opt);
    REQUIRE(eng.start());
    CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached; }), describe(eng.status()));
    EngineStatus s = eng.status();
    const auto g = signature(s, "wallet");
    REQUIRE(g);
    CHECK_MSG(g->ok, g->status + " " + g->error);
    CHECK_EQ(g->result, site);
    CHECK_EQ(s.signaturesOk, 14);
    CHECK(bytesAt(t, site, kWalletEntry.size()) == orphanJump);   // taken over as it was
    bool logged = false;
    for (const std::string& l : s.log) logged = logged || l.find("took over") != std::string::npos;
    CHECK_MSG(logged, describe(s));
    CHECK_MSG(waitFor([&] { return walletAvailable(eng); }, 5s), walletReport(eng));
    CHECK_EQ(signature(eng.status(), "wallet")->captured, wallet);
    const CommandResult r = eng.setNumber("wallet_money", 321.0);
    CHECK_MSG(r.ok, r.message);
    CHECK_MSG(waitFor([&] { return approx(walletTruth(t).money, 321.0); }, 3s), t.cmd("wallet"));
    eng.stop();
    CHECK(bytesAt(t, site, kWalletEntry.size()) == kWalletEntry);   // and cleaned up
    const unsigned long long ticks1 = walletTruth(t).ticks;
    CHECK(waitFor([&] { return walletTruth(t).ticks > ticks1 + 10; }, 5s));
    CHECK_EQ(t.cmd("session stop"), std::string("ok"));
    t.stop();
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

// A patch with a code cave: the target's 'gold += 1' jumps to a cave that adds 100 instead when the
// inventory is the one whose pointer the engine keeps in the cave's slot.
TEST(e2e_cave_patch)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto base = writeCheatFile(exe, true);
    REQUIRE(!base.empty());
    json::Value doc;
    json::Error jerr;
    REQUIRE(json::parse(test::readText(base), doc, jerr));
    for (auto& [k, v] : doc.members()) {
        if (k == "values") {
            json::Value inv = json::Value::object();
            inv.set("type", json::Value::string("u64"));
            inv.set("address", json::Value::string("[[g_session] + session_off_player] + player_off_inventory"));
            v.set("inventory", inv);
        } else if (k == "cheats") {
            json::Value c = json::Value::object();
            c.set("id", json::Value::string("gold_boost"));
            c.set("name", json::Value::string("Gold grows by 100"));
            c.set("category", json::Value::string("money"));
            c.set("control", json::Value::string("toggle"));
            c.set("action", json::Value::string("patch"));
            c.set("value", json::Value::string("inventory"));
            c.set("site", json::Value::string("gold_inc"));
            c.set("original", json::Value::string("FF 42 ?? 48 63 42 04"));   // ?? and @2: the byte comes from the site
            // cmp rdx, [slot]; jne L1; add dword [rdx+4], 100; jmp L2; L1: inc dword [rdx+4];
            // L2: movsxd rax, dword [rdx+4]; jmp site+7
            c.set("cave", json::Value::string("48 3B 15 slot 75 06 83 42 04 64 EB 03 FF 42 @2 48 63 42 04 E9 site+7"));
            v.push(c);
        }
    }
    const auto file = base.parent_path() / "trainer-cave.json";
    test::writeText(file, doc.dump());

    Target t;
    REQUIRE(t.start(exe, test::workDir() / "e2e" / "truth-cave.json"));
    EngineOptions opt;
    opt.cheatFile = file;
    opt.pid = t.pid();
    opt.hotkeys = false;
    uint64_t siteAddr = 0;
    {
        Engine eng(opt);
        REQUIRE(eng.start());
        CHECK_MSG(waitFor([&] { return eng.status().state == EngineState::Attached; }), describe(eng.status()));
        const auto site = signature(eng.status(), "gold_inc");
        REQUIRE(site && site->ok);
        siteAddr = site->result;
        CHECK(waitFor([&] { return isAvailable(eng, "gold_boost"); }));
        CommandResult r = eng.toggle("gold_boost", true);
        CHECK_MSG(r.ok, r.message);
        CHECK_EQ(codeAt(t, siteAddr)[0], uint8_t{0xE9});
        std::this_thread::sleep_for(300ms);   // the engine fills the slot on its next tick
        t.cmd("set gold 10");
        t.cmd("tick");
        CHECK_EQ(t.getI("gold"), 110LL);
        // off: the original code is back
        r = eng.toggle("gold_boost", false);
        CHECK_MSG(r.ok, r.message);
        CHECK(codeAt(t, siteAddr) == kOriginal);
        t.cmd("tick");
        CHECK_EQ(t.getI("gold"), 111LL);
        // on again: the same cave is used
        CHECK(eng.toggle("gold_boost", true).ok);
        std::this_thread::sleep_for(300ms);
        t.cmd("tick");
        CHECK_EQ(t.getI("gold"), 211LL);
    }   // ~Engine restores the site
    CHECK(codeAt(t, siteAddr) == kOriginal);
    t.cmd("tick");
    CHECK_EQ(t.getI("gold"), 212LL);
    t.stop();
}

// Cheats set up before the game is there come on by themselves, once, when it is.
TEST(e2e_set_up_ahead_of_time)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto cheatFile = writeCheatFile(exe, true);
    REQUIRE(!cheatFile.empty());
    Target t;
    REQUIRE(t.start(exe, test::workDir() / "e2e" / "truth-arm.json"));
    EngineOptions opt;
    opt.cheatFile = cheatFile;
    opt.pid = t.pid();
    opt.hotkeys = false;
    Engine eng(opt);
    REQUIRE(eng.start());
    eng.detach();   // as before the game runs: nothing can be read or written

    const auto god = cheat(eng.status(), "god");
    REQUIRE(god);
    CHECK(!god->available && god->armable && !god->armed);
    CHECK(!eng.toggle("god", true).ok);
    CHECK(eng.arm("god").ok);
    CHECK(eng.armNumber("treasury", 4321).ok);
    CHECK(!eng.arm("treasury").ok);      // a number is not a switch
    CHECK(!eng.arm("resync").ok);        // needs a plugin
    CHECK(!eng.armNumber("god", 1).ok);
    CHECK(cheat(eng.status(), "god")->armed);
    CHECK_EQ(cheat(eng.status(), "treasury")->armedNumber.value_or(0), 4321.0);
    // taken back, and set up again
    CHECK(eng.arm("god", false).ok);
    CHECK(!cheat(eng.status(), "god")->armed);
    CHECK(eng.arm("god").ok);


    eng.attach();
    CHECK_MSG(waitFor([&] { const auto c = cheat(eng.status(), "god"); return c && c->on; }), describe(eng.status()));
    CHECK(waitFor([&] { return !cheat(eng.status(), "treasury")->armed; }));
    CHECK(!cheat(eng.status(), "god")->armed);
    CHECK(approx(t.getD("treasury"), 4321));
    CHECK_EQ(engineBits(eng, "god"), uint64_t{1});
    // once only: a later change in the game stays
    t.cmd("set treasury 77");
    std::this_thread::sleep_for(1200ms);
    CHECK(approx(t.getD("treasury"), 77));
    CHECK(!cheat(eng.status(), "god")->armable);   // it runs now, so it is used directly
    eng.stop();
    t.stop();
}

// One switch, two cheats: the part follows its lead both ways and never needs a click of its own.
TEST(e2e_parts_follow_their_lead)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    const auto whole = writeCheatFile(exe, true);
    REQUIRE(!whole.empty());
    std::string text = test::readText(whole);
    const std::string at = "\"id\":\"no_gold_tick\",";
    const std::string spaced = "\"id\": \"no_gold_tick\",";
    const std::string& found = text.find(at) != std::string::npos ? at : spaced;
    const size_t pos = text.find(found);
    REQUIRE(pos != std::string::npos);
    text.insert(pos + found.size(), "\"part_of\": \"god\",");
    const auto file = whole.parent_path() / "trainer-parts.json";
    test::writeText(file, text);
    Target t;
    REQUIRE(t.start(exe, test::workDir() / "e2e" / "truth-parts.json"));
    EngineOptions opt;
    opt.cheatFile = file;
    opt.pid = t.pid();
    opt.hotkeys = false;
    Engine eng(opt);
    REQUIRE(eng.start());
    CHECK_MSG(waitFor([&] { const auto c = cheat(eng.status(), "no_gold_tick"); return c && c->available; }), describe(eng.status()));
    CHECK(eng.toggle("god", true).ok);
    CHECK(cheat(eng.status(), "no_gold_tick")->on);
    CHECK(eng.toggle("god", false).ok);
    CHECK(!cheat(eng.status(), "no_gold_tick")->on);
    // set up ahead of time, both come on together
    eng.detach();
    CHECK(eng.arm("god").ok);
    eng.attach();
    CHECK(waitFor([&] { const auto c = cheat(eng.status(), "god"); return c && c->on; }));
    CHECK(cheat(eng.status(), "no_gold_tick")->on);
    eng.stop();
    t.stop();
}

// A file with errors that still has values and cheats (the app shows them with the problems).
TEST(e2e_bad_cheat_file_with_cheats)
{
    const auto dir = test::workDir() / "e2e-bad2";
    test::writeText(dir / "sigs.ini", "[g_session]\npattern  = 48 8B 05 ? ? ? ? 49 8B\nresolve  = +3 rip4\n"
                                      "[cap]\npattern = 48 89 5C 24 08 57\nkind = capture\nregister = rcx\nsteal = 5\nlive = 500\n");
    test::writeText(dir / "trainer.json", R"({
      "format": 1,
      "game": { "id": "bad-file", "name": "Broken", "process": "target.exe" },
      "trainer": { "version": "0.1.0", "author": "test", "multiplayer": "blocked", "plugin": null },
      "signatures": "sigs.ini",
      "values": { "gold": { "type": "i32", "address": "[g_session] + no_such_signature" },
                  "cash": { "type": "f64", "address": "cap + 8" } },
      "categories": [ { "id": "money", "name": "Money and resources" } ],
      "cheats": [
        { "id": "gold", "name": "Gold", "category": "money", "control": "number", "action": "set", "value": "gold", "min": 0, "max": 100, "step": 1 },
        { "id": "cash", "name": "Cash", "category": "items", "control": "number", "action": "set", "value": "cash", "min": 0, "max": 100, "step": 1 },
        { "id": "freeze_cash", "name": "Freeze cash", "category": "money", "control": "toggle", "action": "freeze", "value": "cash" }
      ]
    })");
    EngineOptions opt;
    opt.cheatFile = dir / "trainer.json";
    opt.pid = 0;   // never used: the file has errors
    opt.hotkeys = false;
    Engine eng(opt);
    CHECK(!eng.start());
    const EngineStatus s = eng.status();
    CHECK(s.state == EngineState::BadFile);
    CHECK_EQ(s.cheats.size(), size_t{3});
    for (const CheatState& c : s.cheats) {
        CHECK(!c.available);
        CHECK(!c.waiting);
        CHECK(!c.reason.empty());
    }
    const std::vector<ValueState> vals = eng.readValues();
    CHECK_EQ(vals.size(), size_t{2});
    for (const ValueState& v : vals) CHECK(!v.ok);
    CHECK(!eng.setNumber("cash", 5.0).ok);
    CHECK(!eng.toggle("freeze_cash", true).ok);
    eng.stop();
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
