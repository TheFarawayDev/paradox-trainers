// Running games and the helper: process list parsing, matching library games to running processes
// (fixed lists only; the real process list is never read here), start/stop changes, the watcher,
// question matching, the setup check, live lines, suggestions and the quick-start guide. Also the
// new app settings keys and command-line options.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

#include "core/args.h"
#include "core/fit.h"
#include "core/helper.h"
#include "core/library.h"
#include "core/running.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::app;
namespace fs = std::filesystem;

namespace {

LibraryGame Game(const std::string& id, const std::string& name, const std::string& process, bool trainer)
{
    LibraryGame g;
    g.entry.id = id;
    g.entry.name = name;
    g.entry.process = process;
    g.entry.status = trainer ? TrainerStatus::Ready : TrainerStatus::Planned;
    g.inCatalog = true;
    if (trainer) g.cheatFile = fs::path(L"games") / id / L"trainer.json";
    g.installed = true;
    return g;
}

std::vector<LibraryGame> Games()
{
    return {Game("harbor-tycoon", "Harbor Tycoon", "HarborTycoon.exe", true), Game("moonwake", "Moonwake", "Moonwake.exe", true),
            Game("quiet-orbit", "Quiet Orbit", "QuietOrbit.exe", false)};
}

bool HasTopic(const std::vector<Answer>& answers, const std::string& id, size_t within = 3)
{
    for (size_t i = 0; i < answers.size() && i < within; ++i)
        if (answers[i].topic && answers[i].topic->id == id) return true;
    return false;
}

std::string First(const std::vector<Answer>& answers) { return answers.empty() || !answers[0].topic ? std::string() : answers[0].topic->id; }

bool HasFinding(const std::vector<Finding>& f, Severity s, const std::string& titlePart)
{
    for (const Finding& x : f)
        if (x.severity == s && x.title.find(titlePart) != std::string::npos) return true;
    return false;
}

HelpContext AttachedContext()
{
    HelpContext c;
    c.gameId = "moonwake";
    c.gameName = "Moonwake";
    c.process = "Moonwake.exe";
    c.inCatalog = c.installed = c.hasTrainer = true;
    c.trainerStatus = "ready";
    c.multiplayer = "blocked";
    c.running = true;
    c.trainerOpen = true;
    c.engineState = "attached";
    c.build = "verified";
    c.buildLabel = "1.4.2 (Steam)";
    c.signaturesOk = c.signaturesTotal = 6;
    c.libraryGames = 3;
    c.installedGames = 3;
    HelpCheat a{"inf_oxygen", "Infinite oxygen", "toggle", "F5", "registered", true, "", false};
    HelpCheat b{"set_credits", "Credits", "number", "", "", true, "", false};
    HelpCheat d{"add_parts", "Add 100 parts", "button", "Ctrl+F6", "registered", true, "", false};
    c.cheats = {b, a, d};
    return c;
}

}  // namespace

// ------------------------------------------------------------------ running games
TEST(helper_answers_saving_cheats)
{
    HelpContext c;
    for (const char* q : {"how do I save my cheats", "can it remember my cheats", "presets", "save a loadout"}) {
        const std::vector<Answer> a = ask(q, c);
        REQUIRE(!a.empty());
        REQUIRE(a.front().topic);
        CHECK_MSG(a.front().topic->id == "presets", std::string(q) + " -> " + a.front().topic->id);
    }
}

TEST(helper_in_game_trainer_says_how_to_start)
{
    HelpContext c;
    c.gameId = "sr";
    c.gameName = "Supreme Ruler 2030";
    c.inCatalog = c.installed = true;
    c.inGame = true;
    c.menuKey = "Insert";
    c.trainerStatus = "ready";
    std::vector<Finding> f = diagnose(c);
    REQUIRE(!f.empty());
    bool said = false;
    for (const Finding& x : f) said = said || (x.title.find("runs inside the game") != std::string::npos && x.detail.find("Insert") != std::string::npos);
    CHECK(said);
    c.running = true;
    f = diagnose(c);
    said = false;
    for (const Finding& x : f) said = said || x.detail.find("Load trainer") != std::string::npos;
    CHECK(said);
}

TEST(running_parse_process_list)
{
    const auto l = parseProcessList(" Moonwake.exe , HarborTycoon.exe:4242;; \"Quiet Orbit.exe\" ");
    REQUIRE(l.size() == 3);
    CHECK_EQ(l[0].exe, std::string("Moonwake.exe"));
    CHECK_EQ(l[0].pid, uint32_t{1000});
    CHECK_EQ(l[1].exe, std::string("HarborTycoon.exe"));
    CHECK_EQ(l[1].pid, uint32_t{4242});
    CHECK_EQ(l[2].exe, std::string("Quiet Orbit.exe"));
    CHECK(parseProcessList("").empty());
    // A colon that is not followed by a pid stays part of the name; too many digits too.
    CHECK_EQ(parseProcessList("odd:name.exe")[0].exe, std::string("odd:name.exe"));
    CHECK_EQ(parseProcessList("x.exe:12345678901")[0].exe, std::string("x.exe:12345678901"));
}

TEST(running_match_case_insensitive_lowest_pid)
{
    const auto r = matchRunning(Games(), parseProcessList("explorer.exe, moonwake.EXE:300, Moonwake.exe:200, QuietOrbit.exe:7"));
    REQUIRE(r.size() == 2);
    CHECK_EQ(r[0].gameId, std::string("moonwake"));
    CHECK_EQ(r[0].pid, uint32_t{200});
    CHECK(r[0].hasTrainer);
    CHECK_EQ(r[1].gameId, std::string("quiet-orbit"));
    CHECK(!r[1].hasTrainer);
    CHECK(findRunning(r, "moonwake") != nullptr);
    CHECK(findRunning(r, "harbor-tycoon") == nullptr);
    CHECK(matchRunning(Games(), {}).empty());
}

TEST(running_match_manual_game_by_exe_name)
{
    LibraryGame m;
    m.entry.id = "manual-solitaire";
    m.entry.name = "Solitaire";
    m.exe = fs::path(L"C:\\Games\\Solitaire\\Sol.exe");
    m.manual = true;
    const auto r = matchRunning({m}, parseProcessList("SOL.EXE:55"));
    REQUIRE(r.size() == 1);
    CHECK_EQ(r[0].gameId, std::string("manual-solitaire"));
    CHECK_EQ(r[0].exe, std::string("Sol.exe"));
}

TEST(running_diff_started_stopped_restarted)
{
    const auto games = Games();
    const auto a = matchRunning(games, parseProcessList("Moonwake.exe:10, HarborTycoon.exe:20"));
    const auto b = matchRunning(games, parseProcessList("Moonwake.exe:11, QuietOrbit.exe:30"));
    const RunningChange c = diffRunning(a, b);
    // Moonwake restarted (new pid): stopped and started. Harbor stopped, Quiet Orbit started.
    REQUIRE(c.started.size() == 2);
    REQUIRE(c.stopped.size() == 2);
    CHECK_EQ(c.started[0].gameId, std::string("moonwake"));
    CHECK_EQ(c.started[1].gameId, std::string("quiet-orbit"));
    // Both lists keep library order.
    CHECK_EQ(c.stopped[0].gameId, std::string("harbor-tycoon"));
    CHECK_EQ(c.stopped[1].gameId, std::string("moonwake"));
    CHECK(diffRunning(a, a).empty());
}

TEST(running_watcher_polls_provider)
{
    std::atomic<int> calls{0};
    std::atomic<bool> second{false};
    {
        ProcessWatcher once([&] {
            ++calls;
            return parseProcessList("Moonwake.exe");
        }, 0);
        uint64_t rev = 0;
        const auto l = once.snapshot(&rev);
        CHECK_EQ(l.size(), size_t{1});
        CHECK(rev >= 1);
        CHECK_EQ(calls.load(), 1);
        // Same list again: the revision does not change.
        once.pollNow();
        CHECK_EQ(once.revision(), rev);
    }
    calls = 0;
    ProcessWatcher w([&] {
        ++calls;
        return parseProcessList(second ? "Moonwake.exe, HarborTycoon.exe" : "Moonwake.exe");
    }, 20);
    const uint64_t r1 = w.revision();
    second = true;
    for (int i = 0; i < 200 && w.revision() == r1; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(w.revision() != r1);
    CHECK_EQ(w.snapshot().size(), size_t{2});
    CHECK(calls.load() >= 2);
}

// ------------------------------------------------------------------ the helper: words and answers
TEST(helper_normalize_words)
{
    const auto w = normalizeWords("Why doesn't my F5 hot-key work with Anti-Cheat?");
    CHECK(std::find(w.begin(), w.end(), "broken") != w.end());
    CHECK(std::find(w.begin(), w.end(), "hotkey") != w.end());
    CHECK(std::find(w.begin(), w.end(), "anticheat") != w.end());
    CHECK(std::find(w.begin(), w.end(), "why") == w.end());   // stop word
    CHECK(normalizeWords("").empty());
    CHECK(normalizeWords("the a an").empty());
}

TEST(helper_topics_are_complete)
{
    const auto& topics = helpTopics();
    CHECK(topics.size() >= 15);
    for (const HelpTopic& t : topics) {
        CHECK_MSG(!t.id.empty() && !t.title.empty() && !t.summary.empty(), t.id);
        CHECK_MSG(!t.steps.empty(), t.id);
        CHECK_MSG(!t.keywords.empty(), t.id);
        for (const std::string& r : t.related) CHECK_MSG(findTopic(r) != nullptr, t.id + " -> " + r);
        // Interface text: plain ASCII, no exclamation marks.
        for (const std::string& s : t.steps) {
            CHECK_MSG(s.find('!') == std::string::npos, t.id);
            for (unsigned char ch : s) CHECK_MSG(ch < 0x80, t.id);
        }
    }
    CHECK(findTopic("nope") == nullptr);
}

TEST(helper_answers_plain_questions)
{
    const HelpContext none;
    CHECK_EQ(First(ask("How do I change a hotkey?", none)), std::string("hotkeys"));
    CHECK_EQ(First(ask("can I play with my friends online", none)), std::string("multiplayer"));
    CHECK_EQ(First(ask("will I get banned", none)), std::string("safety"));
    CHECK_EQ(First(ask("windows defender says it's a virus", none)), std::string("antivirus"));
    CHECK_EQ(First(ask("why is a cheat greyed out", none)), std::string("greyed"));
    CHECK_EQ(First(ask("how do I get started", none)), std::string("start"));
    CHECK_EQ(First(ask("the game updated, what now", none)), std::string("update"));
    CHECK_EQ(First(ask("run as administrator", none)), std::string("admin"));
    CHECK_EQ(First(ask("where are my settings stored", none)), std::string("settings"));
    CHECK(HasTopic(ask("my game is missing from the library", none), "add_game"));
    CHECK(HasTopic(ask("EasyAntiCheat", none), "anticheat"));
    CHECK_EQ(First(ask("how do I pin a cheat", none)), std::string("favourites"));
    CHECK_EQ(First(ask("mark a game as a favorite", none)), std::string("favourites"));
    CHECK_EQ(First(ask("what does the star do", none)), std::string("favourites"));
    CHECK_EQ(First(ask("how is play time counted", none)), std::string("playtime"));
    CHECK_EQ(First(ask("why are my hours lower than on Steam", none)), std::string("playtime"));
    CHECK_EQ(First(ask("what is the beep when I press a key", none)), std::string("hotkeys"));
    CHECK_EQ(First(ask("hotkey sounds", none)), std::string("hotkeys"));
    CHECK(ask("", none).empty());
    CHECK(ask("purple elephants dancing", none).empty());
    CHECK(ask("hotkey", none, 1).size() == 1);
}

TEST(helper_problem_questions_follow_the_setup_check)
{
    // "It doesn't work" means different things depending on what is wrong right now.
    HelpContext refused = AttachedContext();
    refused.engineState = "refused";
    refused.antiCheat = "EasyAntiCheat (EasyAntiCheat_x64.dll)";
    CHECK_EQ(First(ask("it doesn't work", refused)), std::string("anticheat"));

    HelpContext waiting = AttachedContext();
    waiting.engineState = "waiting";
    waiting.engineMessage = "OpenProcess: access denied";
    waiting.running = true;
    CHECK_EQ(First(ask("nothing happens", waiting)), std::string("admin"));

    HelpContext sigs = AttachedContext();
    sigs.signaturesOk = 4;
    sigs.cheats[1].available = false;
    sigs.cheats[1].reason = "signature not found: oxygen_write";
    CHECK_EQ(First(ask("my cheat is broken", sigs)), std::string("greyed"));

    // Without a problem word the setup check does not push answers around.
    CHECK_EQ(First(ask("how do I change a hotkey", refused)), std::string("hotkeys"));
}

TEST(helper_live_lines)
{
    const HelpContext c = AttachedContext();
    CHECK(topicLive("hotkeys", c).find("F5 Infinite oxygen") != std::string::npos);
    CHECK(topicLive("start", c).find("attached") != std::string::npos);
    CHECK(topicLive("update", c).find("1.4.2 (Steam)") != std::string::npos);
    CHECK(topicLive("multiplayer", c).find("single player only") != std::string::npos);
    CHECK(topicLive("greyed", c).find("every cheat is available") != std::string::npos);
    CHECK(topicLive("safety", c).empty());
    HelpContext g = c;
    g.cheats[1].available = false;
    g.cheats[1].reason = "signature not found";
    CHECK(topicLive("greyed", g).find("Infinite oxygen: signature not found") != std::string::npos);
    const Answer a = answerFor("hotkeys", c);
    REQUIRE(a.topic != nullptr);
    CHECK(!a.live.empty());
    CHECK(answerFor("nope", c).topic == nullptr);
    // No game: lines about the library.
    HelpContext none;
    none.installedGames = 2;
    CHECK(topicLive("add_game", none).find("2 installed games") != std::string::npos);
}

// ------------------------------------------------------------------ the setup check
TEST(helper_diagnose_without_a_game)
{
    HelpContext c;
    c.installedGames = 0;
    auto f = diagnose(c);
    CHECK(HasFinding(f, Severity::Info, "No installed games"));
    c.catalogLoaded = false;
    f = diagnose(c);
    REQUIRE(!f.empty());
    CHECK(f[0].severity == Severity::Problem);   // most severe first
    HelpContext ok;
    ok.installedGames = 3;
    f = diagnose(ok);
    CHECK(HasFinding(f, Severity::Ok, "Everything looks fine"));
}

TEST(helper_diagnose_trainer_states)
{
    HelpContext c = AttachedContext();
    auto f = diagnose(c);
    CHECK(HasFinding(f, Severity::Ok, "Attached to Moonwake"));
    CHECK(!HasFinding(f, Severity::Warn, ""));

    c.build = "not verified";
    c.signaturesOk = 5;
    c.cheats[0].available = false;
    c.cheats[2].hotkeyStatus = "invalid: Ctrl+F6 is used by another program";
    c.cheats[1].hotkeyStatus = "keyboard hook";
    f = diagnose(c);
    CHECK(HasFinding(f, Severity::Warn, "Not verified"));
    CHECK(HasFinding(f, Severity::Warn, "1 of 6 signatures"));
    CHECK(HasFinding(f, Severity::Warn, "Add 100 parts cannot be used"));
    CHECK(HasFinding(f, Severity::Info, "1 key is also used"));

    HelpContext w = AttachedContext();
    w.engineState = "waiting";
    w.running = false;
    f = diagnose(w);
    REQUIRE(HasFinding(f, Severity::Info, "Moonwake is not running"));
    for (const Finding& x : f)
        if (x.title == "Moonwake is not running") CHECK_EQ(x.action, std::string("play"));

    w.running = true;
    CHECK(HasFinding(diagnose(w), Severity::Warn, "has not attached yet"));
    w.engineMessage = "OpenProcess failed: access denied";
    CHECK(HasFinding(diagnose(w), Severity::Problem, "denied access"));
    w.elevated = true;   // already elevated: not the admin advice
    CHECK(!HasFinding(diagnose(w), Severity::Problem, "denied access"));

    HelpContext r = AttachedContext();
    r.engineState = "refused";
    r.antiCheat = "BattlEye (BEClient_x64.dll)";
    f = diagnose(r);
    REQUIRE(!f.empty());
    CHECK(f[0].severity == Severity::Problem);
    CHECK(f[0].title.find("BattlEye") != std::string::npos);

    HelpContext d = AttachedContext();
    d.engineState = "detached";
    f = diagnose(d);
    CHECK(HasFinding(f, Severity::Info, "Detached"));

    HelpContext bad = AttachedContext();
    bad.engineState = "bad file";
    bad.fileErrors = 2;
    CHECK(HasFinding(diagnose(bad), Severity::Problem, "2 errors"));

    HelpContext p = AttachedContext();
    p.multiplayer = "plugin";
    CHECK(HasFinding(diagnose(p), Severity::Info, "every PC"));
}

TEST(helper_diagnose_games_without_trainer)
{
    HelpContext c;
    c.gameName = "Quiet Orbit";
    c.inCatalog = true;
    c.trainerStatus = "planned";
    c.installed = false;
    auto f = diagnose(c);
    CHECK(HasFinding(f, Severity::Info, "planned"));
    CHECK(HasFinding(f, Severity::Warn, "not found on this PC"));
    c.trainerStatus = "legacy";
    CHECK(HasFinding(diagnose(c), Severity::Info, "own launcher"));
    c.running = true;   // running: it is on this PC after all
    CHECK(!HasFinding(diagnose(c), Severity::Warn, "not found on this PC"));
    HelpContext t;
    t.gameName = "Moonwake";
    t.hasTrainer = true;
    t.installed = true;
    t.inCatalog = true;
    f = diagnose(t);
    CHECK(HasFinding(f, Severity::Info, "not open"));
}

TEST(helper_suggestions_and_quick_start)
{
    HelpContext none;
    auto q = suggestedQuestions(none);
    REQUIRE(!q.empty());
    CHECK_EQ(q[0], std::string("How do I get started?"));
    CHECK(q.size() <= 4);
    HelpContext r = AttachedContext();
    r.engineState = "refused";
    r.antiCheat = "EasyAntiCheat";
    CHECK_EQ(suggestedQuestions(r)[0], std::string("Why does anti-cheat stop Paradox?"));
    // Every suggestion has an answer.
    for (const HelpContext& c : {none, r, AttachedContext()})
        for (const std::string& s : suggestedQuestions(c, 10)) CHECK_MSG(!ask(s, c).empty(), s);

    const auto steps = quickStart(AttachedContext());
    REQUIRE(steps.size() == 3);
    CHECK_EQ(steps[0].key, std::string("F5"));   // the first toggle with a key, not the number
    CHECK(steps[0].text.find("Infinite oxygen") != std::string::npos);
    HelpContext w = AttachedContext();
    w.engineState = "waiting";
    CHECK(quickStart(w).empty());
    HelpContext nokeys = AttachedContext();
    for (HelpCheat& ch : nokeys.cheats) ch.hotkey.clear();
    const auto s2 = quickStart(nokeys);
    REQUIRE(!s2.empty());
    CHECK(s2[0].key.empty());
}

// ------------------------------------------------------------------ settings and arguments
TEST(app_settings_new_keys)
{
    const fs::path dir = test::workDir() / "helper" / "settings";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const fs::path file = appSettingsPath(dir);
    AppSettings s;
    REQUIRE(loadAppSettings(file, s));
    CHECK(s.autoOpenTrainer);
    CHECK(s.startupAnimation);
    CHECK(s.backgroundAnimation);
    CHECK(s.fitToWindow);
    CHECK(s.downloadCovers);
    CHECK(s.tipsSeen.empty());
    test::writeText(file, "[app]\r\nauto_open_trainer = 0\r\nstartup_animation = off\r\nbackground_animation = 0\r\nfit_to_window = 0\r\ndownload_covers = 0\r\ntips_seen = moonwake, harbor-tycoon,moonwake\r\n");
    REQUIRE(loadAppSettings(file, s));
    CHECK(!s.autoOpenTrainer);
    CHECK(!s.startupAnimation);
    CHECK(!s.backgroundAnimation);
    CHECK(!s.fitToWindow);
    CHECK(!s.downloadCovers);
    REQUIRE(s.tipsSeen.size() == 2);
    CHECK(s.tipSeen("harbor-tycoon"));
    CHECK(!s.tipSeen("quiet-orbit"));
    CHECK(s.other.empty());
    s.startupAnimation = true;
    s.tipsSeen.push_back("quiet-orbit");
    REQUIRE(saveAppSettings(file, s));
    AppSettings back;
    REQUIRE(loadAppSettings(file, back));
    CHECK(!back.autoOpenTrainer);
    CHECK(back.startupAnimation);
    CHECK(!back.backgroundAnimation);
    CHECK(!back.fitToWindow);
    CHECK_EQ(back.tipsSeen.size(), size_t{3});
}

TEST(args_help_running_splash)
{
    const AppArgs a = parseArgs({L"--page", L"help", L"--processes", L"Moonwake.exe", L"--ask", L"why", L"--splash", L"1.25", L"--no-splash"});
    CHECK_EQ(a.error, std::string());
    CHECK_EQ(a.page, std::string("help"));
    CHECK(a.processesGiven);
    CHECK_EQ(a.processes, std::string("Moonwake.exe"));
    CHECK_EQ(a.ask, std::string("why"));
    CHECK(a.splashAt > 1.24 && a.splashAt < 1.26);
    CHECK(a.noSplash);
    CHECK(!parseArgs({L"--splash", L"soon"}).error.empty());
    CHECK(!parseArgs({L"--splash", L"11"}).error.empty());
    CHECK(parseArgs({}).splashAt < 0);
    CHECK(parseArgs({L"--minimized"}).minimized);
    CHECK(!parseArgs({}).minimized);
}

TEST(fit_scale_follows_the_window)
{
    using paradox::app::fitScale;
    CHECK_EQ(fitScale(1280, 800, 1.0f), 1.0f);                 // the design size
    CHECK_EQ(fitScale(1920, 1200, 1.5f), 1.0f);                // the same window on a 150% screen
    CHECK_EQ(fitScale(1920, 1032, 1.0f), 1.15f);               // maximized on a 1080p screen
    CHECK_EQ(fitScale(2560, 1392, 1.0f), 1.35f);               // maximized on a 1440p screen
    CHECK_EQ(fitScale(3840, 2112, 1.0f), paradox::app::kFitMax);   // never past the top
    CHECK_EQ(fitScale(800, 560, 1.0f), 0.85f);                 // the smallest window
    CHECK_EQ(fitScale(400, 300, 1.0f), paradox::app::kFitMin);     // never below the bottom
    CHECK_EQ(fitScale(2560, 800, 1.0f), 1.0f);                 // wide but no taller: the shorter side decides
    CHECK_EQ(fitScale(0, 0, 1.0f), 1.0f);                      // a minimized window asks for nothing
    CHECK_EQ(fitScale(1280, 800, 0.0f), 1.0f);
}

TEST(app_settings_window_keys)
{
    const fs::path dir = test::workDir() / "helper" / "settings-window";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const fs::path file = appSettingsPath(dir);
    AppSettings s;
    REQUIRE(loadAppSettings(file, s));
    CHECK(!s.minimizeToTray);
    CHECK(!s.closeToTray);
    CHECK(!s.startWithWindows);
    CHECK(!s.startMinimized);
    s.minimizeToTray = true;
    s.closeToTray = true;
    s.startMinimized = true;
    REQUIRE(saveAppSettings(file, s));
    AppSettings back;
    REQUIRE(loadAppSettings(file, back));
    CHECK(back.minimizeToTray);
    CHECK(back.closeToTray);
    CHECK(!back.startWithWindows);
    CHECK(back.startMinimized);
    CHECK(back.other.empty());
}
