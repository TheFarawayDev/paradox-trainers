// Paradox app: command line.
//
//   Paradox.exe [<trainer.json> | --cheat-file <trainer.json>] [--pid <n>] [--settings-dir <dir>]
//               [--no-hotkeys]
//   Without a cheat file Paradox opens the game library:
//               [--catalog <catalog.json>] [--dev] [--no-detect] [--steam-root <dir>]
//               [--epic-file <LauncherInstalled.dat>] [--gog-file <fixture.json>]
//   In --screenshot mode store detection is OFF unless a root is given (fixtures only, never the
//   machine's real libraries); --page library|updates|help|settings|credits|game:<id> and --search <text>
//   pick what is rendered. --processes <a.exe,b.exe> is the list of running programs the harness
//   pretends to see (it never looks at the real ones), --ask <question> asks the Help page, and
//   --splash <seconds> draws the startup animation at that moment over the page, and
//   --update-state <s> draws the Updates page in that state (the harness never goes online).
//   Window: --no-update skips the update check for one run. --check-update opens no window: it
//   asks for the newest version, prints the answer and exits (0 up to date, 3 a newer version is
//   out, 1 the check failed); it downloads nothing.
//   Render harness (offscreen, WARP, no window; writes a PNG and exits):
//               --screenshot <out.png> [--size WxH] [--scale <dpi scale>] [--frames <n>]
//               [--delay <ms>] [--mouse X,Y [--click] [--type <text>]] [--toggle <cheat id>]... [--press <cheat id>]...
//               [--set <cheat id>=<number>]... [--show signatures] [--capture <cheat id>]
//               [--key <hotkey text | Esc>] [--hotkeys]
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace paradox::app {

struct AppArgs {
    std::wstring cheatFile;
    uint32_t pid = 0;
    std::wstring settingsDir;
    bool hotkeys = true;          // register global hotkeys (off by default in screenshot mode)
    // library
    std::wstring catalog;         // catalog.json ("" = <exe dir>\games\catalog.json)
    bool dev = false;             // show hidden catalog entries (also settings dev=1)
    bool noDetect = false;        // no store detection at all
    std::wstring steamRoot, epicFile, gogFile;   // detection roots (fixtures)
    std::string page;             // harness: library, updates, settings, credits, game:<id>
    std::string search;           // harness: text in the search box
    std::string processes;        // harness: running processes ("A.exe,B.exe"); never the real list
    bool processesGiven = false;
    std::string ask;              // harness: a question for the Help page
    std::string pluginState;      // harness: draw in-game trainers as waiting, loaded or failed
    std::string updateState;      // harness: draw the Updates page as checking, current, available, downloading, ready or failed
    bool noUpdate = false;        // window: do not look for updates in this run
    bool updated = false;         // window: the installer has just updated this copy and says so once
    bool checkUpdate = false;     // no window: ask for the newest version, print the answer and exit (downloads nothing)
    double splashAt = -1;         // harness: draw the startup animation at this time (seconds)
    bool noSplash = false;        // window: skip the startup animation
    bool minimized = false;       // window: start minimized (the Windows startup entry passes it)
    // render harness
    std::wstring screenshot;      // output PNG; empty = normal window
    int width = 1280, height = 800;   // logical size (multiplied by scale)
    float scale = 1.0f;
    int frames = 30;              // minimum frames rendered
    int delayMs = 1200;           // time to run after the engine attached (or gave up waiting)
    float mouseX = -1, mouseY = -1;   // logical px; hover position for tooltips
    bool click = false;               // --click: one click there, half a second after the actions
    std::string typeText;             // --type: text typed after that click
    std::vector<std::string> toggles, presses;
    bool fit = false;                 // --fit: the harness scales the interface for --size, as a window does
    std::vector<std::string> folds;   // --fold <category id>: that category's card is shown folded
    std::vector<std::string> pins;    // --pin <cheat id>: as a click on that cheat's pin (pins it, or unpins a pinned one)
    std::vector<std::string> favourites;   // --favourite <game id>: as a click on that game's star
    std::vector<std::pair<std::string, std::string>> sets;   // cheat id -> number text
    std::string show;             // "signatures"
    std::string capture;          // cheat id whose hotkey chip shows the capture state
    std::string key;              // with --capture: a key press fed to the hotkey editor ("Ctrl+F6", "Esc")
    bool help = false;
    std::string error;            // non-empty: bad command line
};

AppArgs parseArgs(const std::vector<std::wstring>& args);   // args without the program name
const char* usageText();

}  // namespace paradox::app
