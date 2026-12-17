// In-game trainer launcher: the sequence (runPluginLoad), the real Windows operations and the
// worker thread. The Windows part follows supremeruler2030/loader/main.cpp, the console launcher
// this replaces.
#include "core/plugin.h"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>

#include "core/detect.h"
#include "paradox/inject.h"

namespace paradox::app {

// ============================================================================ the sequence
namespace {

bool cancelled(const std::atomic<bool>* c) { return c && c->load(); }

}  // namespace

PluginStatus runPluginLoad(const PluginRequest& req, const PluginOps& ops, const std::function<void(const PluginStatus&)>& progress,
                           const std::atomic<bool>* cancel)
{
    PluginStatus st;
    const std::string game = req.gameName.empty() ? std::string("The game") : req.gameName;
    auto report = [&](PluginStep step, const std::string& message, const std::string& hint = {}) {
        st.step = step;
        st.message = message;
        st.hint = hint;
        if (progress) progress(st);
        return st;
    };
    auto stop = [&] { return report(PluginStep::Cancelled, "Cancelled. Nothing was loaded into the game."); };

    if (const std::string why = ops.checkFile(req.dll); !why.empty())
        return report(PluginStep::Failed, "The trainer file cannot be used: " + why, "Get a fresh copy of Paradox; a file of this trainer is missing or damaged.");

    // Waits for the process and its main window; 0 on timeout or cancel.
    auto waitForGame = [&]() -> uint32_t {
        const uint64_t start = ops.nowMs();
        uint32_t pid = 0;
        for (;;) {
            if (cancelled(cancel)) return 0;
            const uint64_t elapsed = ops.nowMs() - start;
            if (elapsed > req.launchTimeoutMs) return 0;
            if (pid && !ops.alive(pid)) pid = 0;   // a store sometimes restarts the game once on its first start
            if (!pid) {
                const std::vector<uint32_t> pids = ops.findProcesses(req.exeName);
                if (!pids.empty()) pid = pids.front();
            }
            if (pid && ops.hasMainWindow(pid)) return pid;
            st.pid = pid;
            report(PluginStep::WaitingForGame, pid ? "Waiting for the game window... " + std::to_string(elapsed / 1000) + " s"
                                                   : "Waiting for the game to start... " + std::to_string(elapsed / 1000) + " s");
            ops.sleep(req.pollMs);
        }
    };
    auto settle = [&]() -> bool {
        const uint64_t start = ops.nowMs();
        for (;;) {
            if (cancelled(cancel)) return false;
            const uint64_t elapsed = ops.nowMs() - start;
            if (elapsed >= req.settleMs) return true;
            report(PluginStep::Settling, "Letting the game finish loading... " + std::to_string((req.settleMs - elapsed + 999) / 1000) + " s");
            ops.sleep(std::min<unsigned>(req.pollMs, static_cast<unsigned>(req.settleMs - elapsed)));
        }
    };

    std::vector<uint32_t> pids = ops.findProcesses(req.exeName);
    uint32_t pid = 0;
    if (pids.empty()) {
        if (!req.mayStartGame) return report(PluginStep::Failed, game + " is not running.", "Start the game, then load the trainer again.");
        report(PluginStep::StartingGame, "Starting " + game + "...");
        if (const std::string why = ops.startGame(); !why.empty())
            return report(PluginStep::Failed, "Could not start the game: " + why, "Start the game yourself, then press Load trainer.");
        st.startedGame = true;
        pid = waitForGame();
        if (cancelled(cancel)) return stop();
        if (!pid)
            return report(PluginStep::Failed, "The game did not start within " + std::to_string(req.launchTimeoutMs / 1000) + " seconds.",
                          "Check the store for a pending update or a dialog, then try again.");
        st.pid = pid;
        if (!settle()) return stop();
    } else {
        pid = pids.front();
        st.pid = pid;
        if (!ops.hasMainWindow(pid)) {
            pid = waitForGame();
            if (cancelled(cancel)) return stop();
            if (!pid)
                return report(PluginStep::Failed, "The game window did not appear within " + std::to_string(req.launchTimeoutMs / 1000) + " seconds.",
                              "Bring the game to its main menu, then try again.");
            st.pid = pid;
            if (!settle()) return stop();
        }
    }

    if (ops.loaded(pid, req.dll) == 1) {
        st.alreadyLoaded = true;
        return report(PluginStep::Loaded, "The trainer is already loaded in this game.");
    }
    if (cancelled(cancel)) return stop();
    report(PluginStep::Loading, "Loading the trainer into the game...");
    std::string hint;
    if (const std::string why = ops.load(pid, req.dll, hint); !why.empty())
        return report(PluginStep::Failed, "Could not load the trainer into the game: " + why, hint);
    return report(PluginStep::Loaded, "The trainer is loaded.");
}

// ============================================================================ Windows
namespace {

struct Handle {
    HANDLE h = nullptr;
    explicit Handle(HANDLE v = nullptr) : h(v) {}
    ~Handle()
    {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return h && h != INVALID_HANDLE_VALUE; }
};

std::wstring widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(std::max(0, n)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool iequals(std::wstring_view a, std::wstring_view b)
{
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) { return std::towlower(x) == std::towlower(y); });
}

std::string winError(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                                   reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring text = n && buf ? std::wstring(buf, n) : L"error";
    if (buf) LocalFree(buf);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ' || text.back() == L'.')) text.pop_back();
    return narrow(text) + " (" + std::to_string(code) + ")";
}

std::vector<uint32_t> findProcesses(const std::string& exeName)
{
    std::vector<uint32_t> pids;
    const std::wstring name = widen(exeName);
    Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    for (BOOL more = Process32FirstW(snap.h, &pe); more; more = Process32NextW(snap.h, &pe))
        if (iequals(pe.szExeFile, name)) pids.push_back(pe.th32ProcessID);
    return pids;
}

bool hasMainWindow(uint32_t pid)
{
    struct Search {
        DWORD pid;
        bool found;
    } s{pid, false};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* q = reinterpret_cast<Search*>(lp);
            DWORD owner = 0;
            GetWindowThreadProcessId(hwnd, &owner);
            if (owner == q->pid && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER)) {
                q->found = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&s));
    return s.found;
}

bool processAlive(uint32_t pid)
{
    Handle h(OpenProcess(SYNCHRONIZE, FALSE, pid));
    return h && WaitForSingleObject(h.h, 0) == WAIT_TIMEOUT;
}

}  // namespace

PluginOps windowsPluginOps(std::function<std::string()> startGame)
{
    PluginOps o;
    o.checkFile = checkPluginFile;
    o.findProcesses = findProcesses;
    o.alive = processAlive;
    o.hasMainWindow = hasMainWindow;
    o.startGame = std::move(startGame);
    o.loaded = [](uint32_t pid, const std::filesystem::path& dll) { return pluginLoaded(pid, dll.filename().wstring()); };
    o.load = loadPlugin;
    o.sleep = [](unsigned ms) { Sleep(ms); };
    o.nowMs = [] { return static_cast<uint64_t>(GetTickCount64()); };
    return o;
}

uint32_t pluginLoadedIn(const std::string& exeName, const std::filesystem::path& dll)
{
    if (exeName.empty() || dll.empty()) return 0;
    for (const uint32_t pid : findProcesses(exeName))
        if (pluginLoaded(pid, dll.filename().wstring()) == 1) return pid;
    return 0;
}

// ============================================================================ worker
PluginLoader::~PluginLoader()
{
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
}

void PluginLoader::start(const std::string& gameId, PluginRequest req, PluginOps ops)
{
    if (busy_.load()) return;
    if (worker_.joinable()) worker_.join();
    cancel_ = false;
    busy_ = true;
    gameId_ = gameId;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = PluginStatus{};
        status_.step = PluginStep::StartingGame;
        status_.message = "Getting ready...";
    }
    worker_ = std::thread([this, req = std::move(req), ops = std::move(ops)] {
        const PluginStatus last = runPluginLoad(
            req, ops,
            [this](const PluginStatus& s) {
                std::lock_guard<std::mutex> lock(mutex_);
                status_ = s;
            },
            &cancel_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_ = last;
        }
        busy_ = false;
    });
}

void PluginLoader::cancel() { cancel_ = true; }

void PluginLoader::reset()
{
    if (busy_.load()) return;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = PluginStatus{};
    gameId_.clear();
}

PluginStatus PluginLoader::status() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

}  // namespace paradox::app
