// Play time and hotkey tones: the counting, the file, the words, which tone a change deserves and
// what the tones are made of. Everything runs on made-up clocks, dates and engine statuses: no
// game is started or looked at, nothing is played, and files go to the build tree's scratch folder.
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "core/playtime.h"
#include "core/sounds.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::app;
namespace fs = std::filesystem;

namespace {

fs::path scratch(const std::string& name)
{
    const auto dir = test::workDir() / "playtime" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

constexpr int64_t kSecond = 1000, kMinute = 60 * kSecond;

}  // namespace

// ------------------------------------------------------------------ counting
TEST(playtime_counts_while_a_game_runs)
{
    PlayTimes t;
    const std::string day = "2026-12-14";
    int64_t now = 5 * kMinute;   // the clock's start does not matter
    // Nothing running: nothing to count or write.
    CHECK(!t.advance({}, now, day));
    CHECK(!t.dirty());
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{0});
    CHECK_EQ(t.get("dirttown").lastPlayed, std::string());

    // The game appears: the count starts here, and "last played" is today at once.
    now += kSecond;
    t.advance({"dirttown"}, now, day);
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{0});
    CHECK_EQ(t.get("dirttown").lastPlayed, day);
    CHECK(t.dirty());

    // Steps of a second: after 59 more seconds a minute has passed since the first step, and the
    // file is due (once a minute while the game runs).
    bool save = false;
    for (int i = 0; i < 30; ++i) {
        now += kSecond;
        save = t.advance({"dirttown"}, now, day);
    }
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{30});
    CHECK(!save);
    for (int i = 0; i < 30; ++i) {
        now += kSecond;
        save = t.advance({"dirttown"}, now, day);
    }
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{60});
    CHECK(save);
    t.markSaved(now);
    CHECK(!t.dirty());

    // Uneven steps add up without losing the parts of a second.
    for (int i = 0; i < 10; ++i) {
        now += 250;
        CHECK(!t.advance({"dirttown"}, now, day));
    }
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{62});

    // The game stops: the file is written right away, and time no longer counts.
    now += kSecond;
    CHECK(t.advance({}, now, day));
    t.markSaved(now);
    now += 10 * kMinute;
    CHECK(!t.advance({}, now, day));
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{62});

    // A second session adds to the total; the first step of it counts nothing.
    now += kSecond;
    t.advance({"dirttown"}, now, "2026-12-15");
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{62});
    now += 8 * kSecond;
    t.advance({"dirttown"}, now, "2026-12-15");
    CHECK_EQ(t.get("dirttown").seconds, uint64_t{70});
    CHECK_EQ(t.get("dirttown").lastPlayed, std::string("2026-12-15"));
}

TEST(playtime_gaps_and_several_games)
{
    PlayTimes t;
    int64_t now = 0;
    t.advance({"a", "b"}, now, "2026-12-14");
    now += 20 * kSecond;
    t.advance({"a", "b"}, now, "2026-12-14");
    // "b" closes; "a" goes on. Each game has its own total.
    now += 20 * kSecond;
    CHECK(t.advance({"a"}, now, "2026-12-14"));
    CHECK_EQ(t.get("a").seconds, uint64_t{40});
    CHECK_EQ(t.get("b").seconds, uint64_t{20});
    CHECK_EQ(t.get("c").seconds, uint64_t{0});

    // The PC slept for two hours: that is not play time. Counting goes on afterwards.
    now += 2 * 60 * kMinute;
    t.advance({"a"}, now, "2026-12-14");
    CHECK_EQ(t.get("a").seconds, uint64_t{40});
    now += 5 * kSecond;
    t.advance({"a"}, now, "2026-12-14");
    CHECK_EQ(t.get("a").seconds, uint64_t{45});
    // A short stall (a dialog was open) is still counted.
    now += 3 * kMinute;
    t.advance({"a"}, now, "2026-12-14");
    CHECK_EQ(t.get("a").seconds, uint64_t{45 + 180});
    // A clock that goes backwards counts nothing.
    now -= kMinute;
    t.advance({"a"}, now, "2026-12-14");
    CHECK_EQ(t.get("a").seconds, uint64_t{45 + 180});

    // Playing past midnight moves "last played" on.
    now += kSecond;
    t.advance({"a"}, now, "2026-12-15");
    CHECK_EQ(t.get("a").lastPlayed, std::string("2026-12-15"));
    CHECK_EQ(t.get("b").lastPlayed, std::string("2026-12-14"));

    // The same game twice in the list (two matches) counts once; ids are the ini file's form.
    PlayTimes u;
    u.advance({"My Game", "my game"}, 0, "2026-12-14");
    u.advance({"My Game", "my game"}, 10 * kSecond, "2026-12-14");
    CHECK_EQ(u.get("My Game").seconds, uint64_t{10});
    CHECK_EQ(u.all().size(), size_t{1});
    CHECK(u.all().count("my_game") == 1);
}

TEST(playtime_file_round_trip)
{
    const fs::path file = playTimePath(scratch("file"));
    CHECK_EQ(file.filename().string(), std::string("playtime.ini"));
    PlayTimes none;
    std::string err;
    REQUIRE(loadPlayTimes(file, none, &err));   // no file yet: nothing played, not an error
    CHECK(none.all().empty());

    PlayTimes t;
    t.set("dirttown", {12000, "2026-12-14"});
    t.set("moonwake", {45, ""});
    t.set("never", {0, ""});                    // nothing to say about it: not written
    REQUIRE(savePlayTimes(file, t, &err));
    CHECK(!fs::exists(fs::path(file).concat(".tmp")));
    const std::string text = test::readText(file);
    CHECK(text.find("[games]\r\n") != std::string::npos);
    CHECK(text.find("dirttown = 12000, 2026-12-14\r\n") != std::string::npos);
    CHECK(text.find("moonwake = 45\r\n") != std::string::npos);
    CHECK(text.find("never") == std::string::npos);

    PlayTimes back;
    REQUIRE(loadPlayTimes(file, back, &err));
    CHECK_EQ(back.get("dirttown").seconds, uint64_t{12000});
    CHECK_EQ(back.get("dirttown").lastPlayed, std::string("2026-12-14"));
    CHECK_EQ(back.get("moonwake").seconds, uint64_t{45});
    CHECK_EQ(back.get("moonwake").lastPlayed, std::string());
    CHECK(!back.dirty());

    // What was loaded is the start of the next session's total.
    back.advance({"dirttown"}, 0, "2026-12-20");
    back.advance({"dirttown"}, 30 * kSecond, "2026-12-20");
    CHECK_EQ(back.get("dirttown").seconds, uint64_t{12030});
    REQUIRE(savePlayTimes(file, back, &err));
    PlayTimes again;
    REQUIRE(loadPlayTimes(file, again, &err));
    CHECK_EQ(again.get("dirttown").seconds, uint64_t{12030});
    CHECK_EQ(again.get("dirttown").lastPlayed, std::string("2026-12-20"));
    CHECK_EQ(again.get("moonwake").seconds, uint64_t{45});

    // A file edited by hand: broken lines are skipped, a broken date is dropped.
    test::writeText(file, "; mine\r\n[other]\r\nx = 5\r\n[Games]\r\n ok = 90 , 2026-02-30 ; no such day\r\nfine=3600,2024-02-29\r\n"
                          "bad = lots\r\nneg = -5\r\nBad Id = 7\r\nnovalue\r\n");
    PlayTimes hand;
    REQUIRE(loadPlayTimes(file, hand, &err));
    CHECK_EQ(hand.all().size(), size_t{2});
    CHECK_EQ(hand.get("ok").seconds, uint64_t{90});
    CHECK_EQ(hand.get("ok").lastPlayed, std::string());
    CHECK_EQ(hand.get("fine").seconds, uint64_t{3600});
    CHECK_EQ(hand.get("fine").lastPlayed, std::string("2024-02-29"));
}

// ------------------------------------------------------------------ words
TEST(playtime_text)
{
    CHECK_EQ(playTimeText(0), std::string());
    CHECK_EQ(playTimeText(1), std::string("Less than a minute"));
    CHECK_EQ(playTimeText(59), std::string("Less than a minute"));
    CHECK_EQ(playTimeText(60), std::string("1 min"));
    CHECK_EQ(playTimeText(12 * 60 + 40), std::string("12 min"));
    CHECK_EQ(playTimeText(59 * 60 + 59), std::string("59 min"));
    CHECK_EQ(playTimeText(3600), std::string("1 h"));
    CHECK_EQ(playTimeText(3 * 3600 + 20 * 60 + 5), std::string("3 h 20 min"));
    CHECK_EQ(playTimeText(100 * 3600), std::string("100 h"));
    CHECK_EQ(playTimeText(uint64_t{1204} * 3600 + 5 * 60), std::string("1,204 h 5 min"));
}

TEST(playtime_last_played_text)
{
    const std::string today = "2026-12-15";
    CHECK_EQ(lastPlayedText("", today), std::string());             // never
    CHECK_EQ(lastPlayedText("soon", today), std::string());         // not a date
    CHECK_EQ(lastPlayedText("2026-12-15", today), std::string("Today"));
    CHECK_EQ(lastPlayedText("2026-12-14", today), std::string("Yesterday"));
    CHECK_EQ(lastPlayedText("2026-12-13", today), std::string("2 days ago"));
    CHECK_EQ(lastPlayedText("2026-12-12", today), std::string("3 days ago"));
    CHECK_EQ(lastPlayedText("2026-12-09", today), std::string("6 days ago"));
    CHECK_EQ(lastPlayedText("2026-12-08", today), std::string("2026-12-08"));   // a week on: the date
    CHECK_EQ(lastPlayedText("2025-03-01", today), std::string("2025-03-01"));
    CHECK_EQ(lastPlayedText("2026-12-16", today), std::string("2026-12-16"));   // the clock was set back
    // Across a month, a year and a leap day.
    CHECK_EQ(lastPlayedText("2026-11-30", "2026-12-01"), std::string("Yesterday"));
    CHECK_EQ(lastPlayedText("2026-12-31", "2027-01-02"), std::string("2 days ago"));
    CHECK_EQ(lastPlayedText("2028-02-28", "2028-03-01"), std::string("2 days ago"));
    CHECK_EQ(lastPlayedText("2027-02-28", "2027-03-01"), std::string("Yesterday"));

    int64_t d = -1;
    CHECK(dayNumber("1970-01-01", d));
    CHECK_EQ(d, int64_t{0});
    CHECK(dayNumber("2000-03-01", d));
    CHECK_EQ(d, int64_t{11017});
    CHECK(!dayNumber("2026-13-01", d));
    CHECK(!dayNumber("2026-02-29", d));
    CHECK(!dayNumber("2026-1-01", d));
    CHECK(!dayNumber("20261201", d));
    // Today's date on this PC is a date.
    CHECK(dayNumber(localDate(), d));
}

// ------------------------------------------------------------------ which tone
namespace {

EngineStatus attachedStatus()
{
    EngineStatus s;
    s.revision = 10;
    s.state = EngineState::Attached;
    s.pid = 4242;
    s.attachCount = 1;
    for (const char* id : {"god", "freeze_gold", "tech_level", "add_gold"}) {
        CheatState c;
        c.id = id;
        c.available = true;
        s.cheats.push_back(c);
    }
    s.log = {"12:00:00 loaded Test: 3 values, 4 cheats", "12:00:01 attached to game.exe"};
    return s;
}

// What the engine does when a command is refused: the reason becomes the cheat's last error and
// goes into the log.
void refuse(EngineStatus& s, size_t cheat, const std::string& why, const std::string& stamp = "12:00:05")
{
    s.cheats[cheat].lastError = why;
    s.log.push_back(stamp + " " + s.cheats[cheat].id + ": " + why);
    ++s.revision;
}

}  // namespace

TEST(sounds_tone_for_a_hotkey)
{
    const EngineStatus base = attachedStatus();
    CHECK(hotkeyTone(base, base) == Tone::None);   // nothing happened

    EngineStatus on = base;
    on.cheats[0].on = true;
    ++on.revision;
    CHECK(hotkeyTone(base, on) == Tone::On);
    EngineStatus off = on;
    off.cheats[0].on = false;
    ++off.revision;
    CHECK(hotkeyTone(on, off) == Tone::Off);

    // A list stepped to its next option.
    EngineStatus sel = base;
    sel.cheats[2].selected = 1;
    ++sel.revision;
    CHECK(hotkeyTone(base, sel) == Tone::On);

    // The key could not do anything: the cheat is unavailable or still waiting.
    EngineStatus refused = base;
    refused.cheats[1].available = false;
    refuse(refused, 1, "signature gold_ptr is not resolved");
    CHECK(hotkeyTone(base, refused) == Tone::Fail);
    // Pressed again: the same reason, a new line in the log, the tone again.
    EngineStatus refusedAgain = refused;
    refuse(refusedAgain, 1, "signature gold_ptr is not resolved");
    CHECK(hotkeyTone(refused, refusedAgain) == Tone::Fail);
    // Something else moved (a value, a note in the log) while that error is still shown: silence.
    EngineStatus later = refusedAgain;
    later.log.push_back("12:00:09 capture gold: hooked");
    ++later.revision;
    CHECK(hotkeyTone(refusedAgain, later) == Tone::None);
    // A switch that did go on wins over an old error.
    EngineStatus both = refusedAgain;
    both.cheats[0].on = true;
    ++both.revision;
    CHECK(hotkeyTone(refusedAgain, both) == Tone::On);

    // A patch going on writes its own line to the log; that is not a refusal.
    EngineStatus patched = base;
    patched.cheats[0].on = true;
    patched.log.push_back("12:00:05 god: patched 2 bytes");
    ++patched.revision;
    CHECK(hotkeyTone(base, patched) == Tone::On);
    // A frozen value the engine cannot write reports by itself, without a key: no tone.
    EngineStatus frozen = on;
    frozen.cheats[0].lastError = "freeze: cannot write gold";
    ++frozen.revision;
    CHECK(hotkeyTone(on, frozen) == Tone::None);
}

TEST(sounds_only_while_attached_to_the_same_game)
{
    const EngineStatus base = attachedStatus();
    EngineStatus on = base;
    on.cheats[0].on = true;
    ++on.revision;

    // The game closed (or Detach): every switch goes off by itself. No tone.
    EngineStatus gone = on;
    for (CheatState& c : gone.cheats) c.on = false;
    gone.state = EngineState::Waiting;
    ++gone.revision;
    CHECK(hotkeyTone(on, gone) == Tone::None);
    // Not attached yet: a key pressed then is refused, quietly.
    EngineStatus waiting = base;
    waiting.state = EngineState::Waiting;
    EngineStatus waitingRefused = waiting;
    refuse(waitingRefused, 0, "not attached");
    CHECK(hotkeyTone(waiting, waitingRefused) == Tone::None);
    // Attaching, and what the trainer restores at that moment.
    CHECK(hotkeyTone(waiting, on) == Tone::None);
    // The game was restarted between two looks.
    EngineStatus restarted = on;
    restarted.pid = 5151;
    restarted.attachCount = 2;
    restarted.cheats[0].on = false;
    ++restarted.revision;
    CHECK(hotkeyTone(on, restarted) == Tone::None);
    // An online session turned every cheat off.
    EngineStatus blocked = on;
    blocked.cheatsBlocked = true;
    blocked.cheats[0].on = false;
    ++blocked.revision;
    CHECK(hotkeyTone(on, blocked) == Tone::None);
    // Another cheat file (a different list of cheats).
    EngineStatus other = on;
    other.cheats.pop_back();
    ++other.revision;
    CHECK(hotkeyTone(on, other) == Tone::None);
}

TEST(sounds_new_log_lines)
{
    using Log = std::vector<std::string>;
    CHECK_EQ(newLogLines({}, {}), size_t{0});
    CHECK_EQ(newLogLines({}, {"a"}), size_t{1});
    CHECK_EQ(newLogLines({"a", "b"}, {"a", "b"}), size_t{0});
    CHECK_EQ(newLogLines({"a", "b"}, {"a", "b", "c", "d"}), size_t{2});
    // The log is full: old lines drop out at the front as new ones arrive.
    CHECK_EQ(newLogLines({"a", "b", "c"}, {"b", "c", "d"}), size_t{1});
    CHECK_EQ(newLogLines({"a", "b", "c"}, {"c", "d", "e"}), size_t{2});
    // The same line twice (a key pressed twice within a second).
    CHECK_EQ(newLogLines({"a", "x"}, {"a", "x", "x"}), size_t{1});
    CHECK_EQ(newLogLines({"a", "x", "x"}, {"x", "x", "x"}), size_t{1});
    // Nothing in common: all of it is new.
    CHECK_EQ(newLogLines({"a", "b"}, {"c", "d"}), size_t{2});
    Log full(200, "line");
    Log next = full;
    next.erase(next.begin());
    next.push_back("12:00:05 god: no");
    CHECK_EQ(newLogLines(full, next), size_t{1});
}

// ------------------------------------------------------------------ the tones themselves
TEST(sounds_tones_are_short_soft_and_quiet)
{
    CHECK(toneSamples(Tone::None).empty());
    CHECK(toneWav(Tone::None).empty());
    for (const Tone tone : {Tone::On, Tone::Off, Tone::Fail}) {
        const std::vector<int16_t> s = toneSamples(tone);
        REQUIRE(!s.empty());
        // Well under half a second, and long enough to hear.
        const double seconds = static_cast<double>(s.size()) / kToneRate;
        CHECK(seconds > 0.08);
        CHECK(seconds < 0.3);
        // A modest volume: about a quarter of full scale, and really a tone.
        int peak = 0;
        for (const int16_t v : s) peak = std::max(peak, std::abs(static_cast<int>(v)));
        CHECK(peak > 4000);
        CHECK(peak < 9000);
        // It starts and ends at silence and never jumps: no click at either end or between notes.
        CHECK(std::abs(static_cast<int>(s.front())) < 40);
        CHECK(std::abs(static_cast<int>(s.back())) < 40);
        int jump = 0;
        for (size_t i = 1; i < s.size(); ++i) jump = std::max(jump, std::abs(static_cast<int>(s[i]) - static_cast<int>(s[i - 1])));
        CHECK(jump < 1200);

        // The WAV around it: a 44-byte header for 16-bit mono PCM, then exactly the samples.
        const std::vector<uint8_t> wav = toneWav(tone);
        REQUIRE(wav.size() == 44 + s.size() * 2);
        CHECK(std::string(wav.begin(), wav.begin() + 4) == "RIFF");
        CHECK(std::string(wav.begin() + 8, wav.begin() + 16) == "WAVEfmt ");
        CHECK(std::string(wav.begin() + 36, wav.begin() + 40) == "data");
        auto u32 = [&](size_t o) { return static_cast<uint32_t>(wav[o] | (wav[o + 1] << 8) | (wav[o + 2] << 16) | (static_cast<uint32_t>(wav[o + 3]) << 24)); };
        auto u16 = [&](size_t o) { return static_cast<uint32_t>(wav[o] | (wav[o + 1] << 8)); };
        CHECK_EQ(u32(4), static_cast<uint32_t>(wav.size() - 8));
        CHECK_EQ(u16(20), uint32_t{1});          // PCM
        CHECK_EQ(u16(22), uint32_t{1});          // mono
        CHECK_EQ(u32(24), kToneRate);
        CHECK_EQ(u32(28), kToneRate * 2);
        CHECK_EQ(u16(34), uint32_t{16});
        CHECK_EQ(u32(40), static_cast<uint32_t>(s.size() * 2));
        CHECK_EQ(static_cast<int>(static_cast<int16_t>(u16(44 + 2 * 100))), static_cast<int>(s[100]));
    }
    // Three different tones: on rises, off falls, and the third is lower than both.
    CHECK(toneSamples(Tone::On) != toneSamples(Tone::Off));
    auto crossings = [](const std::vector<int16_t>& s, size_t from, size_t to) {
        int n = 0;
        for (size_t i = from + 1; i < to; ++i) n += (s[i - 1] < 0) != (s[i] < 0) ? 1 : 0;
        return n;
    };
    const std::vector<int16_t> on = toneSamples(Tone::On), off = toneSamples(Tone::Off), fail = toneSamples(Tone::Fail);
    const size_t head = kToneRate * 60 / 1000, tail = kToneRate * 60 / 1000;
    CHECK(crossings(on, on.size() - tail, on.size()) > crossings(on, 0, head));       // ends higher than it starts
    CHECK(crossings(off, off.size() - tail, off.size()) < crossings(off, 0, head));   // ends lower
    CHECK(crossings(fail, 0, head) < crossings(on, 0, head));
    CHECK(crossings(fail, 0, head) < crossings(off, off.size() - tail, off.size()));
}
