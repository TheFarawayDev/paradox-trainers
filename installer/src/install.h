// What the installer does, without a window: put the payload's files into a folder, make the
// shortcuts and the entry in Windows' list of installed apps, and take all of it away again.
//
// It installs for the current Windows account only (no administrator rights): the default folder
// is %LOCALAPPDATA%\Programs\Paradox and everything else it touches is under HKCU or the user's
// own Start menu and desktop.
//
// It keeps a list of the files it wrote (install.manifest in the install folder). Removing
// Paradox deletes exactly those files and then the folders that are left empty, never a whole
// folder tree, so a folder the user picked by mistake (Documents, say) loses nothing of its own.
//
// A trainer that a game has loaded is a file in use, which cannot be overwritten. It is renamed
// (name.dll.old) and the new one takes its place; the game keeps the old one until it is closed,
// and the next update clears the renamed file away.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "pack.h"

namespace paradox::setup {

inline constexpr char kManifestName[] = "install.manifest";
inline constexpr wchar_t kAppExe[] = L"Paradox.exe";
inline constexpr wchar_t kUninstallExe[] = L"Uninstall.exe";
inline constexpr wchar_t kShortcutName[] = L"Paradox.lnk";
// The identity Windows files Paradox under (the app sets the same one on its process, see
// app/src/main.cpp). A shortcut that carries it can be pinned to Start and to the taskbar, and the
// running window then sits on that pin instead of opening a second button beside it.
inline constexpr wchar_t kAppUserModelId[] = L"TheFarawayDev.Paradox";

// Where the installer writes outside the install folder. Tests point these at scratch places; an
// empty entry is skipped.
struct Places {
    std::filesystem::path startMenu;   // the folder of the Start menu shortcut
    std::filesystem::path desktop;     // the folder of the desktop shortcut
    std::wstring uninstallKey;         // HKCU key: the entry in Windows' installed apps
    std::wstring runKey;               // HKCU key with the app's own "start with Windows" value
};
Places RealPlaces();

struct InstallOptions {
    std::filesystem::path dir;
    std::wstring version;      // "0.1.0"
    bool startMenu = true;
    bool desktop = false;
};

struct Outcome {
    bool ok = false;
    bool inUse = false;        // a file is open in a running program: close it and try again
    std::filesystem::path file; // ... that file
    std::wstring message;      // what went wrong, in plain words (empty when ok)
};

// done and total are bytes of the payload written so far; path is the file being written.
using Progress = std::function<void(uint64_t done, uint64_t total, const std::string& path)>;

std::filesystem::path DefaultDir();
// The folder to install into when the user picks 'picked' in the folder dialog: the folder itself
// when it is empty, new, already holds Paradox or is named Paradox, else a Paradox folder in it.
std::filesystem::path DirForPick(const std::filesystem::path& picked);
bool HasInstall(const std::filesystem::path& dir);

struct Installed {
    std::filesystem::path dir;
    std::wstring version;
};
std::optional<Installed> FindInstalled(const Places& places);

Outcome Install(const std::vector<PackFile>& files, const InstallOptions& options, const Places& places, const Progress& progress = {});
Outcome Uninstall(const std::filesystem::path& dir, const Places& places);

// Shortcuts (.lnk). COM must be initialised on the calling thread.
bool CreateShortcut(const std::filesystem::path& lnk, const std::filesystem::path& target, const std::filesystem::path& workDir, const std::wstring& description);
std::filesystem::path ShortcutTarget(const std::filesystem::path& lnk);
std::wstring ShortcutAppId(const std::filesystem::path& lnk);   // "" when the shortcut has none

std::wstring Widen(const std::string& utf8);
std::string Narrow(const std::wstring& wide);

}  // namespace paradox::setup
