// Paradox app: command line.
//
//   Paradox.exe [<trainer.json> | --cheat-file <trainer.json>] [--pid <n>] [--settings-dir <dir>]
//               [--no-hotkeys]
//   Render harness (offscreen, WARP, no window; writes a PNG and exits):
//               --screenshot <out.png> [--size WxH] [--scale <dpi scale>] [--frames <n>]
//               [--delay <ms>] [--mouse X,Y] [--toggle <cheat id>]... [--press <cheat id>]...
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
    // render harness
    std::wstring screenshot;      // output PNG; empty = normal window
    int width = 1280, height = 800;   // logical size (multiplied by scale)
    float scale = 1.0f;
    int frames = 30;              // minimum frames rendered
    int delayMs = 1200;           // time to run after the engine attached (or gave up waiting)
    float mouseX = -1, mouseY = -1;   // logical px; hover position for tooltips
    std::vector<std::string> toggles, presses;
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
