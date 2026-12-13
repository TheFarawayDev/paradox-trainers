// Paradox app: finding installed games. Read-only: nothing here writes a file or the registry
// except the user's own manual game list (library.json in the settings folder).
//
//   Steam   HKCU\Software\Valve\Steam "SteamPath" -> <steam>\steamapps\libraryfolders.vdf (every
//           library) -> <library>\steamapps\appmanifest_<appid>.acf ("installdir") ->
//           <library>\steamapps\common\<installdir>. Covers from <steam>\appcache\librarycache:
//           <appid>_library_600x900.jpg (older clients) or <appid>\[<hash>\]library_600x900.jpg.
//   Epic    %ProgramData%\Epic\UnrealEngineLauncher\LauncherInstalled.dat (JSON InstallationList);
//           a catalog "epic" id matches AppName (or ArtifactId).
//   GOG     HKLM\SOFTWARE\WOW6432Node\GOG.com\Games\<gameID>: "path", "exe", "gameName".
//   Manual  games the user added with "Add game": <settings root>\library.json.
//
// Every source takes its root as a parameter, so tests and the screenshot harness pass fixture
// folders and never look at the real machine. Library and fixture paths that are relative are
// resolved against the source's root (real Steam and Epic files always hold absolute paths).
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace paradox::app {

// ---------------------------------------------------------------- Steam
std::filesystem::path steamRootFromRegistry();   // "" when Steam is not installed
// The library folders listed in <root>\steamapps\libraryfolders.vdf, the root itself first
// (always included). Folders that do not exist are left out.
std::vector<std::filesystem::path> steamLibraries(const std::filesystem::path& steamRoot, std::string* err = nullptr);

struct SteamApp {
    int64_t appId = 0;
    std::string name;                       // from the manifest
    std::filesystem::path library;          // the library folder
    std::filesystem::path installDir;       // <library>\steamapps\common\<installdir>
};
// The app's manifest in any of the libraries, when its install folder exists.
std::optional<SteamApp> findSteamApp(const std::vector<std::filesystem::path>& libraries, int64_t appId);
// The cached library cover (600x900) of an app, or "".
std::filesystem::path steamCover(const std::filesystem::path& steamRoot, int64_t appId);

// ---------------------------------------------------------------- Epic
std::filesystem::path epicInstalledDefault();   // %ProgramData%\Epic\UnrealEngineLauncher\LauncherInstalled.dat
struct EpicApp {
    std::string appName, artifactId, namespaceId, itemId;
    std::filesystem::path installDir;
};
// Missing file: empty list, no error.
std::vector<EpicApp> readEpicInstalled(const std::filesystem::path& datFile, std::string* err = nullptr);
const EpicApp* findEpicApp(const std::vector<EpicApp>& apps, const std::string& id);

// ---------------------------------------------------------------- GOG
struct GogApp {
    std::string id, name;
    std::filesystem::path dir, exe;         // exe is absolute ("" when the key has none)
};
std::vector<GogApp> readGogRegistry();
// Test and harness fixture with the same data as the registry keys, relative paths resolved
// against the file's folder:  { "games": [ { "gameID": "1", "gameName": "...", "path": "...",
// "exe": "..." } ] }
std::vector<GogApp> readGogFixture(const std::filesystem::path& jsonFile, std::string* err = nullptr);
const GogApp* findGogApp(const std::vector<GogApp>& apps, int64_t gogId);

// ---------------------------------------------------------------- manual games
struct ManualGame {
    std::string id;                         // a catalog id, or "manual-<name>" when none matched
    std::string name;
    std::filesystem::path exe;
};
std::filesystem::path manualGamesPath(const std::filesystem::path& settingsRoot);   // <root>\library.json
// A missing file is an empty list.
bool loadManualGames(const std::filesystem::path& file, std::vector<ManualGame>& out, std::string* err = nullptr);
// Atomic write (temp file + rename), creating the folder.
bool saveManualGames(const std::filesystem::path& file, const std::vector<ManualGame>& games, std::string* err = nullptr);

// ---------------------------------------------------------------- exe files
struct PeInfo {
    uint32_t timestamp = 0;
    uint32_t sizeOfImage = 0;
};
std::optional<PeInfo> readPeInfo(const std::filesystem::path& exe);
// The file named exeName (case-insensitive) in dir or its subfolders, up to maxDepth levels and a
// bounded number of folders (games put exes in Binaries\Win64 and similar). "" when not found.
std::filesystem::path findExe(const std::filesystem::path& dir, const std::string& exeName, int maxDepth = 3);

// UTF-8 <-> path helpers.
std::filesystem::path pathFromUtf8(const std::string& s);
std::string pathToUtf8(const std::filesystem::path& p);

}  // namespace paradox::app
