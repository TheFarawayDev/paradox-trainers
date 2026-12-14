// The window's own frame: Windows' title bar is taken away and the app draws a title strip with
// its own minimize, maximize and close buttons. The window stays a normal Windows window, so it
// keeps its shadow, its rounded corners (Windows 11), snapping, the snap layouts of the maximize
// button and the system menu (right-click the strip, Alt+Space).
//
// Use: frame::Enable() once before the first frame; frame::Apply(hwnd) after the window is
// created; frame::HandleMessage first in the window procedure; frame::Draw once a frame after
// everything else is drawn, and frame::Perform with what it returns.
#pragma once

#include <windows.h>

namespace paradox::ui::frame {

enum class Action { None, Minimize, Maximize, Close };

struct Buttons {
    bool minimize = true;
    bool maximize = true;
};

// Makes room for the title strip at the top of the kit's shell (w::ShellFor).
void Enable();
// Dark frame, rounded corners and the navy edge (Windows 11; older versions ignore them), and
// the frame recalculated without its title bar.
void Apply(HWND hwnd);
// The window size that gives a client area of clientW x clientH with this frame.
SIZE WindowSizeFor(HWND hwnd, int clientW, int clientH);
// The frame's part of the window procedure. Returns true when the message is handled; *result
// is then what the window procedure returns.
bool HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT* result);
// Draws the buttons in the top right of the main viewport and returns the one that was clicked.
// `maximized` picks the maximize button's mark; `active` false dims the marks.
Action Draw(const Buttons& buttons, bool maximized, bool active);
// Does what a button asks, the way Windows' own buttons do (so minimize and close still go
// through WM_SYSCOMMAND and WM_CLOSE).
void Perform(HWND hwnd, Action action);

}  // namespace paradox::ui::frame
