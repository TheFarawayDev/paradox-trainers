// Paradox app: the game library model. Merges the catalog with what detection found (Steam, Epic,
// GOG, games added by hand), decides badges and order, and says how Play starts each game. No UI
// and no side effects: launching is done by the window code with the LaunchTarget built here.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "core/catalog.h"
#include "core/detect.h"

namespace paradox::app {

// Where detection looks. An empty root with 'enabled' uses the real machine (registry,
// %ProgramData%); tests and the screenshot harness pass fixture roots, or disable a source.
struct DetectSources {
    bool steam = true;
    std::filesystem::path steamRoot;       // "" = HKCU\Software\Valve\Steam SteamPath
    bool epic = true;
    std::filesystem::path epicFile;        // "" = %ProgramData%\Epic\UnrealEngineLauncher\LauncherInstalled.dat
    bool gog = true;
    std::filesystem::path gogFixture;      // "" = HKLM GOG.com registry keys; else a fixture JSON
};

// Everything detection found, gathered once (the per-game lookups happen in buildLibrary).
struct Detected {
    std::filesystem::path steamRoot;
    std::vector<std::filesystem::path> steamLibraries;
    std::vector<EpicApp> epic;
    std::vector<GogApp> gog;
    std::vector<ManualGame> manual;
    std::vector<std::string> problems;     // unreadable files, shown in Settings
};
Detected detectInstalled(const DetectSources& sources, const std::filesystem::path& manualFile);

enum class InstallSource : uint8_t { None, Steam, Epic, Gog, Manual };
const char* installSourceName(InstallSource s);   // "", "Steam", "Epic Games", "GOG", "Added by you"
enum class BuildMatch : uint8_t { Unknown, Verified, NotVerified };
enum class BadgeTone : uint8_t { Good, Warn, Info, Muted };

struct Badge {
    std::string text;
    BadgeTone tone = BadgeTone::Muted;
    std::string tip;
};

struct TrainerBuild {
    std::string label;
    uint32_t peTimestamp = 0;
};

struct LibraryGame {
    CatalogEntry entry;                    // for games not in the catalog: id, name, process only
    bool inCatalog = false;
    std::filesystem::path cheatFile;       // the trainer.json to open ("" = none)
    std::filesystem::path pluginDll;       // an in-game trainer's DLL ("" = none, or the file is missing)
    bool installed = false;
    InstallSource source = InstallSource::None;
    std::filesystem::path installDir, exe; // exe "" when it was not found
    std::filesystem::path cover;           // store cover art ("" = generated placeholder)
    std::vector<TrainerBuild> builds;      // game.builds of the cheat file
    BuildMatch build = BuildMatch::Unknown;
    std::string buildLabel;                // matching build label
    uint32_t exeTimestamp = 0;             // of the file the builds were compared with (the exe, or game.module)
    bool manual = false;                   // added with "Add game" (can be removed)

    bool hasTrainer() const;               // a trainer the engine can run (ready or beta with a file)
    bool isPlugin() const;                 // the catalog lists an in-game trainer for it (ready or beta)
    bool hasPlugin() const;                // ... and its DLL is in this copy of Paradox
    bool usable() const { return hasTrainer() || hasPlugin(); }
};

// One entry per visible catalog game (hidden ones only when dev), plus manual games that match no
// catalog entry. Sorted with sortLibrary.
std::vector<LibraryGame> buildLibrary(const Catalog& catalog, const Detected& found, bool dev);

// The Library grid shows only games the user has: installed ones (found in a store or added by
// hand) and, in developer mode, the hidden developer entries (the test target). Games Paradox has a
// trainer for but that are not installed stay out of the grid; the website lists them.
bool ownedInLibrary(const LibraryGame& g, bool dev);
// How many visible catalog games have a trainer Paradox can run or link to (for the empty state).
size_t trainerCount(const Catalog& catalog);

// Installed first, then games with a trainer, then by name (case-insensitive).
void sortLibrary(std::vector<LibraryGame>& games);
// The user's favourites (game ids) move to the front; inside each group the order stays as it was.
void favouritesFirst(std::vector<LibraryGame>& games, const std::vector<std::string>& favourites);
// Case-insensitive match on the name, id or process; an empty query matches everything.
bool matchesSearch(const LibraryGame& g, const std::string& query);

// The trainer status badge (shown on the cover) first, then "Not installed" when it applies.
std::vector<Badge> libraryBadges(const LibraryGame& g);

struct LaunchTarget {
    enum class Kind : uint8_t { None, Url, Exe } kind = Kind::None;
    std::wstring target;                   // URL or exe path
    std::filesystem::path workDir;         // for Exe
    std::string description;               // "Steam", "Epic Games", ... for messages
};
// steam://rungameid/<id>, com.epicgames.launcher://apps/<id>?action=launch&silent=true, or the
// GOG / manual exe. Kind::None when the game is not installed.
LaunchTarget launchTarget(const LibraryGame& g);

// A manual game for an exe the user picked: matched to the catalog by exe file name.
ManualGame manualGameFor(const Catalog& catalog, const std::filesystem::path& exe);
// Adds or replaces (same id) a manual game; returns false when nothing changed.
bool addManualGame(std::vector<ManualGame>& list, const ManualGame& g);

// game.builds of a cheat file (read without full validation; empty when unreadable).
std::vector<TrainerBuild> readTrainerBuilds(const std::filesystem::path& cheatFile);
// game.module of a cheat file: the module its signatures are matched in and its builds describe
// ("" when the file names none, which means the game's exe).
std::string readTrainerModule(const std::filesystem::path& cheatFile);

// App-wide settings: <settings root>\paradox.ini, section [app]. Unknown keys are kept.
//   dev = 1                  show hidden catalog entries
//   auto_open_trainer = 1    open a game's page when it starts and has a trainer (default on)
//   startup_animation = 1    play the short animation when Paradox opens (default on)
//   background_animation = 1 the slow lights behind the window move (default on)
//   fit_to_window = 1        text and controls grow and shrink with the window (default on)
//   download_covers = 1      fetch a missing game cover from Steam's image server (default on)
//   auto_update = 1          look for a newer Paradox at startup, download it and install it at
//                            the next start (default on)
//   hotkey_sounds = 1        a short tone when a hotkey switches a cheat (default on)
//   tips_seen = a, b         games whose quick-start guide was dismissed
//   favourites = a, b        the user's favourite games, shown first in the library
struct AppSettings {
    bool dev = false;
    bool autoOpenTrainer = true;
    bool startupAnimation = true;
    bool backgroundAnimation = true;
    bool fitToWindow = true;
    bool downloadCovers = true;
    bool autoUpdate = true;
    // Window: hide to the notification area on minimize / on close (Paradox keeps running, cheats
    // and hotkeys keep working), start with Windows (the Run key), start minimized.
    bool minimizeToTray = false;
    bool closeToTray = false;
    bool startWithWindows = false;
    bool startMinimized = false;
    bool hotkeySounds = true;
    std::vector<std::string> tipsSeen;
    bool tipSeen(const std::string& gameId) const;
    std::vector<std::string> favourites;   // game ids, in the order they were chosen
    bool favourite(const std::string& gameId) const;
    // Adds or removes a favourite; false when nothing changed.
    bool setFavourite(const std::string& gameId, bool on);
    std::vector<std::pair<std::string, std::string>> other;   // other [app] keys, verbatim
};
std::filesystem::path appSettingsPath(const std::filesystem::path& settingsRoot);
bool loadAppSettings(const std::filesystem::path& file, AppSettings& out, std::string* err = nullptr);
bool saveAppSettings(const std::filesystem::path& file, const AppSettings& s, std::string* err = nullptr);

}  // namespace paradox::app
