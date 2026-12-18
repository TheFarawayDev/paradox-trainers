// App logic without a window: the menu model built from cheat files, number formatting and
// parsing, the hotkey ini (load, save, overrides plan), hotkey capture and the command line.
// Settings are written only to a scratch folder in the build tree, never to %APPDATA%.
#include <windows.h>

#include <filesystem>
#include <map>
#include <string>

#include "core/args.h"
#include "core/keys.h"
#include "core/model.h"
#include "core/settings.h"
#include "paradox/cheatfile.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::app;

namespace {

std::filesystem::path scratch(const std::string& name)
{
    const auto dir = test::workDir() / "app" / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

LoadResult loadDemo() { return loadCheatFile(test::repoRoot() / "games" / "test-target" / "trainer.json"); }

}  // namespace

// ------------------------------------------------------------------ menu model
TEST(app_demo_cheat_file_is_valid)
{
    const LoadResult r = loadDemo();
    for (const Problem& p : r.problems) CHECK_MSG(!p.isError(), p.str());
    CHECK(r.ok());
    CHECK_EQ(r.warningCount(), size_t{0});
}

// A cheat file with an error opens with no cheats, so every shipped file must load cleanly.
TEST(app_every_shipped_cheat_file_is_valid)
{
    size_t files = 0;
    for (const auto& dir : std::filesystem::directory_iterator(test::repoRoot() / "games")) {
        const auto file = dir.path() / "trainer.json";
        if (!dir.is_directory() || !std::filesystem::exists(file)) continue;
        ++files;
        const LoadResult r = loadCheatFile(file);
        for (const Problem& p : r.problems) CHECK_MSG(!p.isError(), dir.path().filename().string() + ": " + p.str());
        CHECK_MSG(r.ok(), dir.path().filename().string());
    }
    CHECK(files > 10);
}

TEST(app_menu_from_demo_file)
{
    const LoadResult r = loadDemo();
    REQUIRE(r.ok());
    const MenuModel m = MenuModel::build(r.file);
    REQUIRE(m.cards.size() == 3);
    // the standard categories, in the standard order
    CHECK_EQ(m.cards[0].name, std::string("Player"));
    CHECK_EQ(m.cards[1].name, std::string("Money and resources"));
    CHECK_EQ(m.cards[2].name, std::string("World"));
    CHECK_EQ(m.cheatCount, r.file.cheats.size());
    // Rows keep file order inside their category and point at the right cheat.
    CHECK_EQ(m.cards[1].rows[0].id, std::string("treasury"));
    CHECK_EQ(m.cards[1].rows[1].id, std::string("freeze_treasury"));
    for (const CardModel& c : m.cards)
        for (const RowModel& row : c.rows) {
            REQUIRE(row.cheatIndex < r.file.cheats.size());
            CHECK_EQ(r.file.cheats[row.cheatIndex].id, row.id);
            CHECK_EQ(r.file.cheats[row.cheatIndex].category, c.id);
        }

    const RowModel* treasury = m.findRow("treasury");
    REQUIRE(treasury);
    CHECK(treasury->control == Control::Number);
    CHECK(treasury->valueType && *treasury->valueType == ValueType::F64);
    CHECK(!treasury->integer);
    CHECK_EQ(treasury->decimals, 0);
    CHECK_EQ(treasury->max, 1e15);

    const RowModel* health = m.findRow("health");
    REQUIRE(health);
    CHECK_EQ(health->decimals, 1);   // step 0.5
    CHECK_EQ(health->fileHotkey, std::string("F4"));

    const RowModel* gold = m.findRow("gold");
    REQUIRE(gold);
    CHECK(gold->integer);

    const RowModel* factor = m.findRow("approval_factor");
    REQUIRE(factor);
    CHECK(factor->factor);
    CHECK(!factor->integer);
    CHECK_EQ(factor->defaultControl, 1.0);
    CHECK_EQ(formatControlValue(*factor, 1.5), std::string("x1.5"));

    const RowModel* patch = m.findRow("no_gold_tick");
    REQUIRE(patch);
    CHECK(patch->valueName.empty());
    CHECK(!patch->valueType);

    const RowModel* tech = m.findRow("tech_level");
    REQUIRE(tech);
    REQUIRE(tech->optionNames.size() == 3);
    CHECK_EQ(tech->optionNames[2], std::string("High"));
    CHECK_EQ(tech->optionValues[2], 20.0);

    const RowModel* bit = m.findRow("flag_bit");
    REQUIRE(bit);
    REQUIRE(bit->requiredNames.size() == 1);
    CHECK_EQ(bit->requiredNames[0], std::string("God Flag"));

    const RowModel* god = m.findRow("god");
    REQUIRE(god);
    CHECK(!god->warning.empty());
}

TEST(app_menu_skips_empty_categories_and_marks_plugins)
{
    const std::string text = R"({
      "format": 1,
      "game": { "id": "menu-test", "name": "Menu test", "process": "game.exe" },
      "trainer": { "version": "1.0.0", "author": "test", "multiplayer": "plugin", "plugin": "p" },
      "signatures": "sigs.ini",
      "values": { "hp": { "type": "u8", "address": "game.exe+0x10" } },
      "categories": [ { "id": "player", "name": "Player" }, { "id": "game", "name": "Game" } ],
      "cheats": [
        { "id": "lives", "name": "Lives", "category": "player", "control": "number", "action": "set", "value": "hp", "min": 0, "max": 9, "step": 1 },
        { "id": "hp", "name": "HP", "category": "game", "control": "slider", "action": "set", "value": "hp", "min": 0, "max": 200, "step": 5 },
        { "id": "sync", "name": "Sync", "category": "game", "control": "button", "action": "plugin", "plugin_command": "sync" }
      ]
    })";
    const auto dir = scratch("menu");
    test::writeText(dir / "sigs.ini", "; no signatures\n");
    LoadResult r = loadCheatFileText(text, dir);
    for (const Problem& p : r.problems) CHECK_MSG(!p.isError(), p.str());
    // A cheat file may not list a category without cheats (the loader refuses it), but the menu
    // still copes with one: take the only cheat of "player" away after loading.
    REQUIRE(!r.file.cheats.empty() && r.file.cheats[0].id == "lives");
    r.file.cheats.erase(r.file.cheats.begin());
    const MenuModel m = MenuModel::build(r.file);
    REQUIRE(m.cards.size() == 1);
    CHECK_EQ(m.cards[0].id, std::string("game"));
    REQUIRE(m.cards[0].rows.size() == 2);
    CHECK(m.cards[0].rows[0].integer);
    CHECK_EQ(m.cards[0].rows[0].defaultControl, 0.0);
    CHECK(m.cards[0].rows[1].plugin);
    CHECK(m.cards[0].rows[1].valueName.empty());
    CHECK_EQ(std::string(multiplayerLabel(r.file.trainer.multiplayer)), std::string("Synced"));
}

// ------------------------------------------------------------------ pinned cheats
TEST(app_menu_pinned_card)
{
    const LoadResult r = loadDemo();
    REQUIRE(r.ok());
    const MenuModel m = MenuModel::build(r.file);
    // Nothing pinned: no rows, so the window draws no card.
    CHECK(m.pinnedCard({}).rows.empty());

    // The card lists the pinned cheats in the order they were pinned, whatever their category,
    // and leaves out ids the file does not have and doubles.
    const CardModel card = m.pinnedCard({"god", "treasury", "gone_in_an_update", "god", "freeze_gold"});
    CHECK_EQ(card.id, std::string(kPinnedCardId));
    CHECK_EQ(card.name, std::string("Pinned"));
    REQUIRE(card.rows.size() == 3);
    CHECK_EQ(card.rows[0].id, std::string("god"));
    CHECK_EQ(card.rows[1].id, std::string("treasury"));
    CHECK_EQ(card.rows[2].id, std::string("freeze_gold"));
    // Each row is the same row as in its category: same cheat, same control, same hotkey.
    for (const RowModel& row : card.rows) {
        const RowModel* own = m.findRow(row.id);
        REQUIRE(own);
        CHECK_EQ(row.cheatIndex, own->cheatIndex);
        CHECK(row.control == own->control);
        CHECK_EQ(row.name, own->name);
        CHECK_EQ(row.fileHotkey, own->fileHotkey);
    }
    // It is a view: the categories are untouched and it is not one of them.
    CHECK_EQ(m.cards.size(), size_t{3});
    for (const CardModel& c : m.cards) CHECK(c.id != card.id);
    CHECK_EQ(m.cheatCount, r.file.cheats.size());
}

TEST(app_settings_pinned_cheats)
{
    const auto dir = scratch("ini-pinned");
    const auto file = gameSettingsPath(dir, "test-target");
    GameSettings s;
    CHECK(!s.isPinned("god"));
    CHECK(s.setPinned("god", true));
    CHECK(s.setPinned("treasury", true));
    CHECK(!s.setPinned("god", true));          // already pinned
    CHECK(!s.setPinned("", true));
    CHECK(!s.setPinned("bad id", true));       // not a cheat id
    CHECK(!s.setPinned("freeze_gold", false)); // was not pinned
    CHECK(s.pinned == (std::vector<std::string>{"god", "treasury"}));
    s.setHotkey("god", "F9", "F8");
    s.savePreset("Easy", {"god"});
    std::string err;
    REQUIRE(saveGameSettings(file, s, &err));
    CHECK(test::readText(file).find("[pinned]\r\ncheats = god, treasury\r\n") != std::string::npos);

    GameSettings back;
    REQUIRE(loadGameSettings(file, back, &err));
    CHECK(back.pinned == (std::vector<std::string>{"god", "treasury"}));   // the order they were pinned in
    CHECK(back.isPinned("treasury"));
    CHECK_EQ(back.hotkeys["god"], std::string("F9"));   // the other settings are still there
    CHECK_EQ(back.presets.size(), size_t{1});

    // Unpinning the last one removes the section.
    CHECK(back.setPinned("god", false));
    CHECK(back.setPinned("treasury", false));
    REQUIRE(saveGameSettings(file, back, &err));
    CHECK(test::readText(file).find("[pinned]") == std::string::npos);
    GameSettings empty;
    REQUIRE(loadGameSettings(file, empty, &err));
    CHECK(empty.pinned.empty());

    // A file written by hand: spaces, doubles and broken ids are tolerated; the list has a limit.
    test::writeText(file, "[pinned]\r\ncheats =  a_cheat ,b-cheat,, a_cheat , no good ; mine\r\n");
    GameSettings hand;
    REQUIRE(loadGameSettings(file, hand, &err));
    CHECK(hand.pinned == (std::vector<std::string>{"a_cheat", "b-cheat"}));
    GameSettings full;
    for (size_t i = 0; i < kMaxPinned + 5; ++i) full.setPinned("cheat_" + std::to_string(i), true);
    CHECK_EQ(full.pinned.size(), kMaxPinned);
}

// ------------------------------------------------------------------ numbers
TEST(app_number_formatting)
{
    CHECK_EQ(formatNumber(1234567, 0), std::string("1,234,567"));
    CHECK_EQ(formatNumber(-1234.5, 2), std::string("-1,234.50"));
    CHECK_EQ(formatNumber(-0.001, 2), std::string("0.00"));
    CHECK_EQ(formatNumber(999, 0), std::string("999"));
    CHECK_EQ(formatInteger(-9223372036854775807ll - 1), std::string("-9,223,372,036,854,775,808"));
    CHECK_EQ(formatUnsigned(18446744073709551615ull), std::string("18,446,744,073,709,551,615"));
    CHECK_EQ(decimalsForStep(1), 0);
    CHECK_EQ(decimalsForStep(1000), 0);
    CHECK_EQ(decimalsForStep(0.5), 1);
    CHECK_EQ(decimalsForStep(0.25), 2);
    CHECK_EQ(decimalsForStep(0.1), 1);

    CHECK_EQ(formatLiveValue(ValueType::I32, Scalar::fromInt(-1500)), std::string("-1,500"));
    CHECK_EQ(formatLiveValue(ValueType::U64, Scalar::fromUInt(12345678901234ull)), std::string("12,345,678,901,234"));
    CHECK_EQ(formatLiveValue(ValueType::F64, Scalar::fromFloat(1000000.25)), std::string("1,000,000.25"));
    CHECK_EQ(formatLiveValue(ValueType::F64, Scalar::fromFloat(2.0)), std::string("2"));
    CHECK_EQ(formatLiveValue(ValueType::F32, Scalar::fromFloat(static_cast<double>(0.1f))), std::string("0.1"));
    CHECK_EQ(formatLiveValue(ValueType::F32, Scalar::fromFloat(-0.0001)), std::string("0"));
    CHECK_EQ(formatLiveValue(ValueType::Bool, Scalar::fromUInt(1)), std::string("1"));
}

TEST(app_number_parsing)
{
    double v = 0;
    CHECK(parseNumberText("12,000", v) && v == 12000.0);
    CHECK(parseNumberText("1.5K", v) && v == 1500.0);
    CHECK(parseNumberText("2m", v) && v == 2e6);
    CHECK(parseNumberText(" 3B ", v) && v == 3e9);
    CHECK(parseNumberText("-50", v) && v == -50.0);
    CHECK(parseNumberText("0.25", v) && v == 0.25);
    CHECK(!parseNumberText("", v));
    CHECK(!parseNumberText("abc", v));
    CHECK(!parseNumberText("K", v));
    CHECK(!parseNumberText("1.2.3", v));
    int64_t i = 0;
    CHECK(parseIntegerText("123456789012", i) && i == 123456789012ll);
    CHECK(parseIntegerText("-5", i) && i == -5);
    CHECK(parseIntegerText("9,223,372,036,854,775,807", i) && i == 9223372036854775807ll);
    CHECK(!parseIntegerText("9223372036854775808", i));
    CHECK(!parseIntegerText("1.5", i));
    CHECK(!parseIntegerText("1K", i));
}

// ------------------------------------------------------------------ settings (hotkey ini)
TEST(app_settings_root_override)
{
    CHECK_EQ(settingsRoot(L"C:\\some\\dir"), std::filesystem::path(L"C:\\some\\dir"));
    const auto dir = scratch("env");
    SetEnvironmentVariableW(L"PARADOX_SETTINGS_DIR", dir.c_str());
    CHECK_EQ(settingsRoot(), dir);
    SetEnvironmentVariableW(L"PARADOX_SETTINGS_DIR", nullptr);
    CHECK_EQ(gameSettingsPath(dir, "test-target"), dir / "games" / "test-target.ini");
    CHECK_EQ(safeGameId("Bad Name/..\\x"), std::string("bad_name____x"));
    CHECK_EQ(safeGameId(""), std::string("unknown"));
}

TEST(app_settings_save_and_load)
{
    const auto dir = scratch("ini");
    const auto file = gameSettingsPath(dir, "test-target");
    GameSettings s;
    s.comment = "Paradox settings for Paradox Test Target";
    s.setHotkey("freeze_treasury", "Ctrl+F1", "F1");   // changed
    s.setHotkey("add_treasury", "", "F2");             // removed
    s.setHotkey("health", "F4", "F4");                 // same as the file: not stored
    s.warningsAccepted["god"] = true;
    s.other.push_back({"future", {{"key", "value"}}});
    std::string err;
    REQUIRE(saveGameSettings(file, s, &err));
    CHECK(std::filesystem::exists(file));
    CHECK(!std::filesystem::exists(std::filesystem::path(file).concat(".tmp")));

    GameSettings back;
    REQUIRE(loadGameSettings(file, back, &err));
    CHECK_EQ(back.hotkeys.size(), size_t{2});
    CHECK_EQ(back.hotkeys["freeze_treasury"], std::string("Ctrl+F1"));
    CHECK(back.hotkeys.count("add_treasury") == 1);
    CHECK_EQ(back.hotkeys["add_treasury"], std::string(""));
    CHECK(back.hotkeys.count("health") == 0);
    CHECK(back.warningsAccepted["god"]);
    REQUIRE(back.other.size() == 1);
    CHECK_EQ(back.other[0].first, std::string("future"));

    // Setting a key back to the file's default removes the entry.
    back.setHotkey("freeze_treasury", "F1", "F1");
    CHECK(back.hotkeys.count("freeze_treasury") == 0);

    // A missing file is empty settings, not an error.
    GameSettings none;
    CHECK(loadGameSettings(dir / "games" / "missing.ini", none, &err));
    CHECK(none.hotkeys.empty());
}

TEST(app_settings_remember_cheats)
{
    const auto dir = scratch("ini-remember");
    const auto file = gameSettingsPath(dir, "test-target");
    GameSettings s;
    s.rememberCheats = true;
    s.restore["freeze_treasury"] = "on";
    s.restore["difficulty"] = "2";
    std::string err;
    REQUIRE(saveGameSettings(file, s, &err));
    GameSettings back;
    REQUIRE(loadGameSettings(file, back, &err));
    CHECK(back.rememberCheats);
    CHECK_EQ(back.restore.size(), size_t{2});
    CHECK_EQ(back.restore["freeze_treasury"], std::string("on"));
    CHECK_EQ(back.restore["difficulty"], std::string("2"));
    CHECK(back.other.empty());

    // Off: the list is not written, so nothing comes back on.
    back.rememberCheats = false;
    REQUIRE(saveGameSettings(file, back, &err));
    GameSettings off;
    REQUIRE(loadGameSettings(file, off, &err));
    CHECK(!off.rememberCheats);
    CHECK(off.restore.empty());
}

TEST(app_settings_presets)
{
    const auto dir = scratch("ini-presets");
    const auto file = gameSettingsPath(dir, "test-target");
    GameSettings s;
    CHECK(s.savePreset("  Easy start  ", {"god_mode", "freeze_gold", "god_mode"}));
    CHECK(s.savePreset("All off", {}));
    CHECK(!s.savePreset("  ", {"x"}));                       // a preset needs a name
    CHECK(s.savePreset("easy START", {"freeze_gold"}));      // same name, any letter case: replaced
    REQUIRE(s.presets.size() == 2);
    CHECK_EQ(s.presets[0].name, std::string("easy START"));
    CHECK_EQ(s.presets[0].on.size(), size_t{1});
    CHECK(s.savePreset("Big; one | two = #3", {"b_cheat", "a_cheat"}));   // the file format's characters leave the name
    CHECK_EQ(s.presets[2].name, std::string("Big  one   two    3"));
    CHECK_EQ(presetName(std::string(60, 'x')).size(), kMaxPresetName);
    std::string err;
    REQUIRE(saveGameSettings(file, s, &err));
    GameSettings back;
    REQUIRE(loadGameSettings(file, back, &err));
    REQUIRE(back.presets.size() == 3);
    CHECK_EQ(back.presets[0].name, std::string("easy START"));
    CHECK(back.presets[0].on == std::vector<std::string>{"freeze_gold"});
    CHECK_EQ(back.presets[1].name, std::string("All off"));
    CHECK(back.presets[1].on.empty());
    CHECK(back.presets[2].on == (std::vector<std::string>{"a_cheat", "b_cheat"}));   // sorted, no doubles
    CHECK(back.other.empty());
    CHECK(back.findPreset("ALL OFF") != nullptr);
    CHECK(back.removePreset("all off"));
    CHECK(!back.removePreset("all off"));
    CHECK_EQ(back.presets.size(), size_t{2});
    // The list has a limit.
    GameSettings many;
    for (size_t i = 0; i < kMaxPresets; ++i) CHECK(many.savePreset("p" + std::to_string(i), {}));
    CHECK(!many.savePreset("one more", {}));
    CHECK(many.savePreset("P3", {"x"}));   // replacing still works when full
}

TEST(app_settings_preset_plan)
{
    const CheatPreset p{"War", {"god_mode", "fast_build", "nuke", "old_cheat", "greyed"}};
    const std::vector<PresetSwitch> now = {
        {"god_mode", true, true, false},     // already on: untouched
        {"fast_build", false, true, false},  // turned on
        {"nuke", false, true, true},         // has a warning that was not accepted: skipped
        {"greyed", false, false, false},     // not available in this game version: skipped
        {"free_money", true, true, false},   // on but not in the preset: turned off
        {"idle", false, true, false},        // off and not in the preset: untouched
    };
    const PresetPlan plan = planPreset(p, now);
    CHECK(plan.turnOn == std::vector<std::string>{"fast_build"});
    CHECK(plan.turnOff == std::vector<std::string>{"free_money"});
    CHECK(plan.skipped == (std::vector<std::string>{"nuke", "greyed", "old_cheat"}));   // old_cheat left the cheat file
    const PresetPlan none = planPreset({"All off", {}}, now);
    CHECK(none.turnOn.empty());
    CHECK(none.turnOff == (std::vector<std::string>{"god_mode", "free_money"}));
}

TEST(app_settings_tolerant_parser)
{
    const auto dir = scratch("parse");
    const auto file = dir / "x.ini";
    test::writeText(file, "\xEF\xBB\xBF; comment\r\n[HotKeys]\r\n  a = F5 ; trailing comment\r\nbad key = F6\r\nb=\r\nnot a pair\r\n[warnings]\r\nc = yes\r\nd = 0\r\n");
    GameSettings s;
    REQUIRE(loadGameSettings(file, s));
    CHECK_EQ(s.hotkeys.size(), size_t{2});
    CHECK_EQ(s.hotkeys["a"], std::string("F5"));
    CHECK_EQ(s.hotkeys["b"], std::string(""));
    CHECK(s.warningsAccepted["c"]);
    CHECK(!s.warningsAccepted["d"]);
}

TEST(app_hotkey_plan_swaps_without_collisions)
{
    const std::map<std::string, std::string> fileKeys = {{"a", "F1"}, {"b", "F2"}, {"c", ""}, {"d", "F4"}};
    GameSettings s;
    s.hotkeys = {{"a", "F2"}, {"b", "F1"}, {"c", "F9"}, {"d", "F4"}, {"gone", "F7"}};
    const HotkeyPlan p = planHotkeys(fileKeys, s);
    // a and b swap: both are cleared before either is set; c had no key; d is unchanged; gone is unknown.
    CHECK_EQ(p.clear.size(), size_t{2});
    REQUIRE(p.set.size() == 3);
    std::map<std::string, std::string> set(p.set.begin(), p.set.end());
    CHECK_EQ(set["a"], std::string("F2"));
    CHECK_EQ(set["b"], std::string("F1"));
    CHECK_EQ(set["c"], std::string("F9"));
    GameSettings removed;
    removed.hotkeys = {{"a", ""}};
    const HotkeyPlan q = planHotkeys(fileKeys, removed);
    CHECK_EQ(q.clear.size(), size_t{1});
    CHECK(q.set.empty());
}

// ------------------------------------------------------------------ hotkey capture
TEST(app_hotkey_capture)
{
    CHECK_EQ(keyNameForVk(VK_F1), std::string("F1"));
    CHECK_EQ(keyNameForVk('A'), std::string("A"));
    CHECK_EQ(keyNameForVk(VK_NUMPAD5), std::string("Num5"));
    CHECK_EQ(keyNameForVk(VK_PRIOR), std::string("PageUp"));
    CHECK_EQ(keyNameForVk(VK_ESCAPE), std::string(""));
    CHECK_EQ(keyNameForVk(VK_LWIN), std::string(""));

    CaptureResult r = captureKey(VK_F5, true, true, false);
    CHECK(r.kind == CaptureResult::Kind::Set);
    CHECK_EQ(r.text, std::string("Ctrl+Shift+F5"));
    r = captureKey(VK_NUMPAD0, false, false, true);
    CHECK_EQ(r.text, std::string("Alt+Num0"));
    CHECK(captureKey(VK_CONTROL, true, false, false).kind == CaptureResult::Kind::Ignore);
    CHECK(captureKey(VK_LSHIFT, false, true, false).kind == CaptureResult::Kind::Ignore);
    CHECK(captureKey(VK_ESCAPE, false, false, false).kind == CaptureResult::Kind::Cancel);
    CHECK(captureKey(VK_BACK, false, false, false).kind == CaptureResult::Kind::Clear);
    r = captureKey(VK_BACK, true, false, false);
    CHECK(r.kind == CaptureResult::Kind::Set);
    CHECK_EQ(r.text, std::string("Ctrl+Backspace"));
    CHECK(captureKey(VK_VOLUME_UP, false, false, false).kind == CaptureResult::Kind::Unsupported);
}

// ------------------------------------------------------------------ command line
TEST(app_command_line)
{
    AppArgs a = parseArgs({L"games\\x\\trainer.json", L"--pid", L"1234"});
    CHECK(a.error.empty());
    CHECK(a.cheatFile == L"games\\x\\trainer.json");
    CHECK_EQ(a.pid, 1234u);
    CHECK(a.hotkeys);
    CHECK(a.screenshot.empty());

    a = parseArgs({L"--cheat-file", L"t.json", L"--screenshot", L"out.png", L"--size", L"800x560", L"--toggle", L"god",
                   L"--set", L"gold=500", L"--mouse", L"10,20", L"--settings-dir", L"s"});
    CHECK(a.error.empty());
    CHECK(a.cheatFile == L"t.json");
    CHECK(a.screenshot == L"out.png");
    CHECK_EQ(a.width, 800);
    CHECK_EQ(a.height, 560);
    CHECK(!a.hotkeys);   // no global hotkeys while rendering screenshots
    REQUIRE(a.toggles.size() == 1);
    REQUIRE(a.sets.size() == 1);
    CHECK_EQ(a.sets[0].second, std::string("500"));
    CHECK_EQ(a.mouseX, 10.0f);
    CHECK(a.settingsDir == L"s");

    CHECK(!parseArgs({L"--pid", L"abc"}).error.empty());
    CHECK(!parseArgs({L"--pid"}).error.empty());
    CHECK(!parseArgs({L"--bogus"}).error.empty());
    CHECK(!parseArgs({L"a.json", L"b.json"}).error.empty());
    CHECK(!parseArgs({L"--size", L"10x10"}).error.empty());
    CHECK(parseArgs({L"--help"}).help);
    CHECK(!parseArgs({L"x.json", L"--no-hotkeys"}).hotkeys);
    CHECK_EQ(parseArgs({L"--capture", L"god", L"--key", L"Ctrl+F6"}).key, std::string("Ctrl+F6"));
}
