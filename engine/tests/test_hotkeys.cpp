// Hotkey names (CHEAT_FILE.md) and the HotkeyManager lifecycle. No key presses are simulated, and
// the manager removes its keyboard hook before each test ends.
#include <windows.h>

#include "paradox/hotkeys.h"
#include "test_framework.h"

using namespace paradox;

TEST(hotkeys_parse_valid)
{
    struct Case {
        const char* text;
        bool ctrl, shift, alt;
        uint32_t vk;
    };
    const Case cases[] = {
        {"F1", false, false, false, VK_F1},
        {"F24", false, false, false, VK_F24},
        {"Ctrl+F2", true, false, false, VK_F2},
        {"Shift+Num5", false, true, false, VK_NUMPAD5},
        {"Alt+A", false, false, true, 'A'},
        {"Ctrl+Shift+Alt+Z", true, true, true, 'Z'},
        {"Alt+Ctrl+0", true, false, true, '0'},
        {"9", false, false, false, '9'},
        {"NumAdd", false, false, false, VK_ADD},
        {"NumSub", false, false, false, VK_SUBTRACT},
        {"NumMul", false, false, false, VK_MULTIPLY},
        {"NumDiv", false, false, false, VK_DIVIDE},
        {"NumDot", false, false, false, VK_DECIMAL},
        {"Insert", false, false, false, VK_INSERT},
        {"Delete", false, false, false, VK_DELETE},
        {"Home", false, false, false, VK_HOME},
        {"End", false, false, false, VK_END},
        {"PageUp", false, false, false, VK_PRIOR},
        {"PageDown", false, false, false, VK_NEXT},
        {"Up", false, false, false, VK_UP},
        {"Down", false, false, false, VK_DOWN},
        {"Left", false, false, false, VK_LEFT},
        {"Right", false, false, false, VK_RIGHT},
        {"Space", false, false, false, VK_SPACE},
        {"Tab", false, false, false, VK_TAB},
        {"Backspace", false, false, false, VK_BACK},
        {"Enter", false, false, false, VK_RETURN},
        {"Pause", false, false, false, VK_PAUSE},
    };
    for (const Case& c : cases) {
        std::string err;
        const auto hk = parseHotkey(c.text, &err);
        CHECK_MSG(hk.has_value(), std::string(c.text) + ": " + err);
        if (!hk) continue;
        CHECK_MSG(hk->ctrl == c.ctrl && hk->shift == c.shift && hk->alt == c.alt && hk->vk == c.vk, c.text);
        CHECK(isHotkeyText(c.text));
    }
    CHECK_EQ(parseHotkey("Alt+Shift+Ctrl+F1")->text(), std::string("Ctrl+Shift+Alt+F1"));
    CHECK_EQ(hotkeyKeyNames().size(), size_t{24 + 26 + 10 + 10 + 20});
}

TEST(hotkeys_parse_invalid)
{
    const char* bad[] = {"", "F0", "F25", "ctrl+F1", "CTRL+F1", "f1", "Ctrl+", "+F1", "Ctrl++F1", "F1+Ctrl", "Win+F1",
                         "Ctrl+Shift+Alt+Ctrl+F1", "Num10", "Esc", "Ctrl F1", " F1", "F1 ", "a"};
    for (const char* t : bad) {
        CHECK_MSG(!isHotkeyText(t), t);
        CHECK_MSG(!parseHotkey(t).has_value(), t);
    }
    // the spec pattern accepts a repeated modifier; the validator and the parser reject it
    CHECK(isHotkeyText("Ctrl+Ctrl+F6"));
    std::string err;
    CHECK(!parseHotkey("Ctrl+Ctrl+F6", &err).has_value());
    CHECK_EQ(err, std::string("hotkey Ctrl+Ctrl+F6 repeats a modifier"));
}

TEST(hotkeys_matching)
{
    const Hotkey hk = *parseHotkey("Ctrl+F3");
    CHECK(hotkeyMatches(hk, VK_F3, true, false, false));
    CHECK(!hotkeyMatches(hk, VK_F3, false, false, false));
    CHECK(!hotkeyMatches(hk, VK_F3, true, true, false));   // extra modifier
    CHECK(!hotkeyMatches(hk, VK_F4, true, false, false));
    CHECK(*parseHotkey("Shift+Ctrl+F3") == *parseHotkey("Ctrl+Shift+F3"));
}

TEST(hotkeys_manager_lifecycle)
{
    HotkeyManager m;
    CHECK(m.add(*parseHotkey("F1"), [] {}) == 0);   // not running yet
    REQUIRE(m.start());
    CHECK(m.running());
    // an unusual combination that is free on almost every machine
    const int a = m.add(*parseHotkey("Ctrl+Shift+Alt+F24"), [] {});
    CHECK(a > 0);
    CHECK(m.mode(a) == HotkeyManager::Mode::Registered || m.mode(a) == HotkeyManager::Mode::Hook);
    // forced fallback: installs the low-level hook, removed again with the last hook entry
    const int b = m.add(*parseHotkey("Ctrl+Shift+Alt+F23"), [] {}, true);
    CHECK(m.mode(b) == HotkeyManager::Mode::Hook);
    CHECK(m.hookInstalled());
    m.remove(b);
    CHECK(m.mode(b) == HotkeyManager::Mode::None);
    if (m.mode(a) != HotkeyManager::Mode::Hook) CHECK(!m.hookInstalled());
    const int c = m.add(*parseHotkey("Ctrl+Shift+Alt+F22"), [] {}, true);
    CHECK(m.hookInstalled());
    m.clear();
    CHECK(m.mode(a) == HotkeyManager::Mode::None);
    CHECK(m.mode(c) == HotkeyManager::Mode::None);
    CHECK(!m.hookInstalled());
    // stop() with a hook still installed removes it
    m.add(*parseHotkey("Ctrl+Shift+Alt+F21"), [] {}, true);
    CHECK(m.hookInstalled());
    m.stop();
    CHECK(!m.running());
    CHECK(!m.hookInstalled());
    // a second start works
    REQUIRE(m.start());
    m.stop();
}
