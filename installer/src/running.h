// Closing Paradox before its files are replaced or removed: every copy that runs from the install
// folder, whether its window is open, minimized or only an icon next to the clock.
//
// Each copy is asked to quit the way its own Quit does, so cheats that are on are turned off in the
// game first. One that does not react in time is ended. Nothing else is ever touched: not a Paradox
// that runs from another folder, and never a game.
#pragma once

#include <cstddef>
#include <filesystem>

namespace paradox::setup {

// The class of the app's main window (app/src/main.cpp).
inline constexpr wchar_t kAppWindowClass[] = L"ParadoxTrainerWindow";

struct CloseResult {
    size_t found = 0;   // copies that were running
    size_t ended = 0;   // ... that had to be ended because they did not quit
    size_t left = 0;    // ... that are still there (one running as administrator, say)
};

// Copies of Paradox running from 'dir' now.
size_t CountRunning(const std::filesystem::path& dir);

// Closes all of them, including ones that start while it works. 'graceMs' is how long they get to
// quit by themselves.
CloseResult CloseRunning(const std::filesystem::path& dir, unsigned graceMs = 10000);

}  // namespace paradox::setup
