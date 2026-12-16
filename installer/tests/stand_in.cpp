// Stands in for a running Paradox in the installer's tests (copied to a scratch folder as
// Paradox.exe). Like the app it has a window that closing only hides, and it ends when its message
// loop does, after tidying up: it writes quit.txt next to itself.
//   Paradox.exe         as above, with no window to be seen
//   Paradox.exe stuck   has no window and reacts to nothing
// Both end by themselves after two minutes.
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "running.h"

namespace {

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CLOSE) {   // "next to the clock"
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    if (msg == WM_TIMER) PostQuitMessage(1);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int)
{
    constexpr UINT kLifeMs = 120000;
    if (std::wstring(cmd) == L"stuck") {
        Sleep(kLifeMs);
        return 1;
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = paradox::setup::kAppWindowClass;
    RegisterClassW(&wc);
    const HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"stand-in", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 2;
    SetTimer(hwnd, 1, kLifeMs, nullptr);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    if (msg.wParam != 0) return 1;

    wchar_t exe[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    std::ofstream(std::filesystem::path(exe).parent_path() / "quit.txt", std::ios::app) << "quit\n";
    return 0;
}
