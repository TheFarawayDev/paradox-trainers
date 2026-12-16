#include "running.h"

#include <windows.h>

#include <tlhelp32.h>

#include <cwctype>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "install.h"

namespace paradox::setup {

namespace fs = std::filesystem;

namespace {

std::wstring Lower(std::wstring s)
{
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// The file a process runs from, or an empty path when Windows does not say.
fs::path ImageOf(HANDLE process)
{
    std::wstring buf(32768, L'\0');
    DWORD n = static_cast<DWORD>(buf.size());
    if (!QueryFullProcessImageNameW(process, 0, buf.data(), &n)) return {};
    buf.resize(n);
    return fs::path(buf);
}

bool SameFolder(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    if (fs::equivalent(a, b, ec) && !ec) return true;
    return Lower(a.lexically_normal().wstring()) == Lower(b.lexically_normal().wstring());
}

// Every Paradox whose program file sits directly in 'dir'.
std::set<DWORD> FindRunning(const fs::path& dir)
{
    std::set<DWORD> out;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    const std::wstring name = Lower(kAppExe);
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e)) {
        if (e.th32ProcessID == GetCurrentProcessId() || Lower(e.szExeFile).rfind(name, 0) != 0) continue;
        const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, e.th32ProcessID);
        if (!p) continue;
        // A process that has ended stays on the list while somebody holds a handle to it.
        if (WaitForSingleObject(p, 0) == WAIT_TIMEOUT) {
            const fs::path image = ImageOf(p);
            if (!image.empty() && SameFolder(image.parent_path(), dir)) out.insert(e.th32ProcessID);
        }
        CloseHandle(p);
    }
    CloseHandle(snap);
    return out;
}

BOOL CALLBACK AskWindow(HWND hwnd, LPARAM lp)
{
    const auto* pids = reinterpret_cast<const std::set<DWORD>*>(lp);
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
    if (!pids->count(pid)) return TRUE;
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    // Closing the window may only hide it next to the clock. Ending its message loop is what Quit
    // comes down to in every version of the app: cheats are turned off on the way out.
    if (std::wstring(cls) == kAppWindowClass) PostThreadMessageW(thread, WM_QUIT, 0, 0);
    return TRUE;
}

}  // namespace

size_t CountRunning(const fs::path& dir)
{
    return FindRunning(dir).size();
}

CloseResult CloseRunning(const fs::path& dir, unsigned graceMs)
{
    constexpr ULONGLONG kAskAgainMs = 2000;
    CloseResult out;
    std::map<DWORD, ULONGLONG> asked;   // when each copy was last asked
    const ULONGLONG start = GetTickCount64();
    std::set<DWORD> running = FindRunning(dir);
    while (!running.empty() && GetTickCount64() - start < graceMs) {
        const ULONGLONG now = GetTickCount64();
        std::set<DWORD> ask;
        for (const DWORD pid : running) {
            const auto it = asked.find(pid);
            if (it != asked.end() && now - it->second < kAskAgainMs) continue;
            asked[pid] = now;
            ask.insert(pid);
        }
        if (!ask.empty()) EnumWindows(AskWindow, reinterpret_cast<LPARAM>(&ask));
        Sleep(100);
        running = FindRunning(dir);
    }
    for (const DWORD pid : running) {
        asked.emplace(pid, 0);
        const HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
        if (!p) continue;   // runs with more rights than this program has
        // Looked at again through this very handle, so a number Windows has reused since is safe.
        if (SameFolder(ImageOf(p).parent_path(), dir) && TerminateProcess(p, 0)) {
            WaitForSingleObject(p, 5000);
            ++out.ended;
        }
        CloseHandle(p);
    }
    out.found = asked.size();
    out.left = FindRunning(dir).size();
    return out;
}

}  // namespace paradox::setup
