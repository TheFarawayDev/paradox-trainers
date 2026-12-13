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

struct GameSettings {
    std::string comment;                              // first-line comment when saving
    std::map<std::string, std::string> hotkeys;      // cheat id -> hotkey text ("" = no key)
    std::map<std::string, bool> warningsAccepted;    // cheat id -> accepted
    // "Remember cheats": the switches (and choices) that were on, turned back on at the next attach.
    bool rememberCheats = false;                       // [options] remember_cheats
    std::map<std::string, std::string> restore;       // [restore] cheat id -> "on" or an option index
    // Sections/keys Paradox does not know, kept verbatim on save.
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> other;

    // Records the user's hotkey for a cheat; an entry equal to the file's key is removed.
    void setHotkey(const std::string& cheatId, const std::string& text, const std::string& fileDefault);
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

}  // namespace paradox::app
