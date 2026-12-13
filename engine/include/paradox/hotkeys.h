// Paradox engine: global hotkeys.
//
// Key names follow CHEAT_FILE.md: up to three of the modifiers Ctrl, Shift, Alt (each at most
// once), joined with '+', then one key: F1..F24, A..Z, 0..9, Num0..Num9, NumAdd, NumSub, NumMul,
// NumDiv, NumDot, Insert, Delete, Home, End, PageUp, PageDown, Up, Down, Left, Right, Space, Tab,
// Backspace, Enter, Pause. Names are case-sensitive, as in the spec's pattern.
//
// HotkeyManager runs its own thread with a hidden message-only window. Each hotkey is registered
// with RegisterHotKey; when that fails (another program owns the combination) the manager installs
// one WH_KEYBOARD_LL hook on its thread and matches key presses itself. Callbacks run on the
// manager's thread. stop() (and the destructor) unregisters everything and removes the hook.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace paradox {

struct Hotkey {
    bool ctrl = false, shift = false, alt = false;
    uint32_t vk = 0;        // Windows virtual-key code
    std::string key;        // key name ("F1", "Num5")
    std::string text() const;   // canonical text: "Ctrl+Shift+F1" (modifiers in Ctrl, Shift, Alt order)
    bool operator==(const Hotkey& o) const { return ctrl == o.ctrl && shift == o.shift && alt == o.alt && vk == o.vk; }
};

// Text matches the spec's pattern ((Ctrl|Shift|Alt)\+){0,3}KEY (a repeated modifier still matches;
// the validator reports it separately).
bool isHotkeyText(std::string_view text);
// Parses a hotkey; nullopt with 'err' when the text is not valid (also for a repeated modifier).
std::optional<Hotkey> parseHotkey(std::string_view text, std::string* err = nullptr);
// Every key name of the spec, in the spec's order.
const std::vector<std::string>& hotkeyKeyNames();
// True when a key event (vk with the given modifier state) triggers the hotkey. Extra modifiers
// that the hotkey does not name prevent a match.
bool hotkeyMatches(const Hotkey& hk, uint32_t vk, bool ctrl, bool shift, bool alt);

class HotkeyManager {
public:
    enum class Mode : uint8_t { None, Registered, Hook };
    using Callback = std::function<void()>;

    HotkeyManager();
    ~HotkeyManager();
    HotkeyManager(const HotkeyManager&) = delete;
    HotkeyManager& operator=(const HotkeyManager&) = delete;

    bool start();          // starts the thread (idempotent)
    void stop();           // unregisters everything, removes the hook, joins the thread
    bool running() const;

    // Adds a hotkey; returns an id (> 0) or 0 when the manager is not running. 'forceHook' skips
    // RegisterHotKey (for tests and for keys Windows reserves).
    int add(const Hotkey& hk, Callback cb, bool forceHook = false);
    void remove(int id);
    void clear();
    Mode mode(int id) const;
    bool hookInstalled() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace paradox
