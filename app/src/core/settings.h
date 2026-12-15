// Paradox app: per-game settings (hotkey overrides and acknowledged warnings), stored in
// <settings root>\games\<game id>.ini.
//
// The settings root is, in order: the --settings-dir argument, the PARADOX_SETTINGS_DIR
// environment variable, %APPDATA%\Paradox. Tests and the screenshot harness always pass their own
// folder, so they never touch the real one.
//
// File format (UTF-8, written by Paradox; unknown sections and keys are kept):
//   ; Paradox settings for <game name>
//   [hotkeys]
//   freeze_gold = F5        ; the user's key for a cheat
//   add_gold =              ; the user removed the file's key
//   [warnings]
//   reset_world = 1         ; the cheat's warning was accepted once
//   [presets]
//   1 = Easy start | freeze_gold, god_mode   ; a named set of switches
//   [pinned]
//   cheats = god_mode, add_gold              ; the cheats pinned to the top of the game page
#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace paradox::app {

std::filesystem::path settingsRoot(const std::filesystem::path& override = {});
// <root>\games\<id>.ini; the id is reduced to [a-z0-9_-] (anything else becomes '_').
std::filesystem::path gameSettingsPath(const std::filesystem::path& root, const std::string& gameId);
std::string safeGameId(const std::string& gameId);

// A preset: a named set of switches. Applying it turns those on and every other switch off.
struct CheatPreset {
    std::string name;
    std::vector<std::string> on;   // cheat ids
};
inline constexpr size_t kMaxPresets = 24;
inline constexpr size_t kMaxPresetName = 40;
inline constexpr size_t kMaxPinned = 32;
// A name as it is stored: one line, trimmed, without the characters the file format uses, at
// most kMaxPresetName bytes. "" when nothing is left.
std::string presetName(const std::string& typed);

struct GameSettings {
    std::string comment;                              // first-line comment when saving
    std::map<std::string, std::string> hotkeys;      // cheat id -> hotkey text ("" = no key)
    std::map<std::string, bool> warningsAccepted;    // cheat id -> accepted
    // "Remember cheats": the switches (and choices) that were on, turned back on at the next attach.
    bool rememberCheats = false;                       // [options] remember_cheats
    std::map<std::string, std::string> restore;       // [restore] cheat id -> "on" or an option index
    std::vector<CheatPreset> presets;                 // [presets], in the order they were saved
    // Pinned cheats: shown again in a card at the top of the game page, in the order they were pinned.
    std::vector<std::string> pinned;                  // [pinned] cheats = <id>, <id>
    // Sections/keys Paradox does not know, kept verbatim on save.
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> other;

    bool isPinned(const std::string& cheatId) const;
    // Pins or unpins a cheat; false when nothing changed (also when the list is full).
    bool setPinned(const std::string& cheatId, bool on);

    // Records the user's hotkey for a cheat; an entry equal to the file's key is removed.
    void setHotkey(const std::string& cheatId, const std::string& text, const std::string& fileDefault);
    // Adds a preset, or replaces the one with the same name (letter case ignored). False when the
    // name is empty or the list is full.
    bool savePreset(const std::string& name, std::vector<std::string> on);
    bool removePreset(const std::string& name);
    const CheatPreset* findPreset(const std::string& name) const;
};

// A missing file is not an error (empty settings). False with 'err' when it cannot be read.
bool loadGameSettings(const std::filesystem::path& file, GameSettings& out, std::string* err = nullptr);
// Writes atomically (temp file + rename), creating the folders.
bool saveGameSettings(const std::filesystem::path& file, const GameSettings& s, std::string* err = nullptr);

// The hotkey each cheat should have after applying the overrides: the order to apply them in so
// that swapping keys between cheats never collides (first clear every overridden cheat, then set).
struct HotkeyPlan {
    std::vector<std::string> clear;                               // cheat ids to set to ""
    std::vector<std::pair<std::string, std::string>> set;         // cheat id -> key text (non-empty)
};
// 'fileKeys': cheat id -> hotkey in the file (every cheat of the file). Overrides of unknown
// cheats are ignored.
HotkeyPlan planHotkeys(const std::map<std::string, std::string>& fileKeys, const GameSettings& s);

// What applying a preset does. A switch of the preset that cannot be turned on now (not available
// in this game version, or it has a warning that was not accepted yet) is skipped, as is one the
// cheat file no longer has.
struct PresetSwitch {
    std::string id;
    bool on = false, available = true, needsWarning = false;
};
struct PresetPlan {
    std::vector<std::string> turnOn, turnOff, skipped;
};
PresetPlan planPreset(const CheatPreset& preset, const std::vector<PresetSwitch>& switches);

}  // namespace paradox::app
