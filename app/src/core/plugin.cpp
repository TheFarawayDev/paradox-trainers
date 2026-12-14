// In-game trainer launcher: the sequence (runPluginLoad), the real Windows operations and the
// worker thread. The Windows part follows supremeruler2030/loader/main.cpp, the console launcher
// this replaces.
#include "core/plugin.h"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>

#include "core/detect.h"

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

// 1 present, 0 absent, -1 the module list could not be read. A starting process gives transient
// snapshot errors, which are retried.
int findModule(uint32_t pid, const std::wstring& fileName, DWORD* error = nullptr)
{
    for (int attempt = 0; attempt < 20; ++attempt) {
        Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
        if (!snap) {
            const DWORD e = GetLastError();
            if (e == ERROR_BAD_LENGTH || e == ERROR_PARTIAL_COPY) {
                Sleep(100);
                continue;
            }
            if (error) *error = e;
            return -1;
        }
        MODULEENTRY32W me{};
        me.dwSize = sizeof me;
        for (BOOL more = Module32FirstW(snap.h, &me); more; more = Module32NextW(snap.h, &me))
            if (iequals(me.szModule, fileName)) return 1;
        return 0;
    }
    if (error) *error = ERROR_PARTIAL_COPY;
    return -1;
}

// PE machine of a file on disk (0 if it is not a PE file or cannot be read).
WORD peMachine(const std::filesystem::path& file)
{
    Handle f(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f) return 0;
    IMAGE_DOS_HEADER dos{};
    DWORD got = 0;
    if (!ReadFile(f.h, &dos, sizeof dos, &got, nullptr) || got != sizeof dos || dos.e_magic != IMAGE_DOS_SIGNATURE) return 0;
    LARGE_INTEGER off{};
    off.QuadPart = dos.e_lfanew;
    if (!SetFilePointerEx(f.h, off, nullptr, FILE_BEGIN)) return 0;
    struct {
        DWORD sig;
        IMAGE_FILE_HEADER file;
    } hdr{};
    if (!ReadFile(f.h, &hdr, sizeof hdr, &got, nullptr) || got != sizeof hdr || hdr.sig != IMAGE_NT_SIGNATURE) return 0;
    return hdr.file.Machine;
}

std::string checkFile(const std::filesystem::path& dll)
{
    std::error_code ec;
    if (dll.empty() || !std::filesystem::is_regular_file(dll, ec)) return "it is not there";
    if (peMachine(dll) != IMAGE_FILE_MACHINE_AMD64) return "it is not a 64-bit Windows DLL";
    return {};
}

// True if the process is native x64 (not a 32-bit process under WOW64).
bool isX64Process(HANDLE process, std::string& detail)
{
    using Wow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    const auto isWow64Process2 = k32 ? reinterpret_cast<Wow64Process2Fn>(reinterpret_cast<void*>(GetProcAddress(k32, "IsWow64Process2"))) : nullptr;
    if (isWow64Process2) {
        USHORT processMachine = 0, nativeMachine = 0;
        if (isWow64Process2(process, &processMachine, &nativeMachine)) {
            if (processMachine != IMAGE_FILE_MACHINE_UNKNOWN) {
                detail = "the game is a 32-bit process";
                return false;
            }
            if (nativeMachine != IMAGE_FILE_MACHINE_AMD64 && nativeMachine != IMAGE_FILE_MACHINE_ARM64) {
                detail = "this PC's processor type is not supported";
                return false;
            }
            return true;
        }
    }
    BOOL wow64 = FALSE;
    if (!IsWow64Process(process, &wow64)) {
        detail = winError(GetLastError());
        return false;
    }
    if (wow64) detail = "the game is a 32-bit process";
    return !wow64;
}

constexpr DWORD kLoaderTimeoutMs = 30'000;   // the remote LoadLibraryW, which includes the trainer's own start-up

std::string loadInto(uint32_t pid, const std::filesystem::path& dll, std::string& hint)
{
    Handle process(OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ | SYNCHRONIZE,
                               FALSE, pid));
    if (!process) {
        const DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED)
            hint = "The game runs with more rights than Paradox. Start the game normally (not as administrator), or run Paradox as administrator.";
        return "cannot open the game process: " + winError(e);
    }
    std::string detail;
    if (!isX64Process(process.h, detail)) return detail;

    std::error_code ec;
    const std::wstring path = std::filesystem::absolute(dll, ec).wstring();
    const SIZE_T bytes = (path.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process.h, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) return "cannot reserve memory in the game: " + winError(GetLastError());
    bool keep = false;   // left in place if the loader thread may still read it
    struct Free {
        HANDLE process;
        void* address;
        bool& keep;
        ~Free()
        {
            if (!keep) VirtualFreeEx(process, address, 0, MEM_RELEASE);
        }
    } freeIt{process.h, remote, keep};
    SIZE_T written = 0;
    if (!WriteProcessMemory(process.h, remote, path.c_str(), bytes, &written) || written != bytes)
        return "cannot write to the game's memory: " + winError(GetLastError());
    // kernel32 sits at the same address in every process of a session, so our LoadLibraryW is theirs.
    const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    const auto loadLibrary = k32 ? reinterpret_cast<LPTHREAD_START_ROUTINE>(reinterpret_cast<void*>(GetProcAddress(k32, "LoadLibraryW"))) : nullptr;
    if (!loadLibrary) return "LoadLibraryW was not found";
    Handle thread(CreateRemoteThread(process.h, nullptr, 0, loadLibrary, remote, 0, nullptr));
    if (!thread) {
        hint = "Antivirus software blocking the trainer is the usual cause.";
        return "cannot start the loader in the game: " + winError(GetLastError());
    }
    const DWORD wait = WaitForSingleObject(thread.h, kLoaderTimeoutMs);
    if (wait == WAIT_TIMEOUT) {
        keep = true;
        hint = "It may still finish. Look in the game for the trainer's menu before trying again.";
        return "the game did not finish loading the trainer within 30 seconds";
    }
    if (wait != WAIT_OBJECT_0) return "waiting for the loader failed: " + winError(GetLastError());
    if (WaitForSingleObject(process.h, 0) != WAIT_TIMEOUT) return "the game closed while the trainer was loading";
    DWORD exitCode = 0;
    if (!GetExitCodeThread(thread.h, &exitCode)) return "cannot read the loader's result: " + winError(GetLastError());
    // The exit code is only the low half of the module handle, which can be 0 for a good load:
    // confirm with the module list before calling it a failure.
    if (exitCode == 0 && findModule(pid, dll.filename().wstring()) != 1) {
        hint = "Antivirus software blocking the trainer is the usual cause. Details may be in the trainer's log file next to its DLL.";
        return "the game refused the trainer file";
    }
    return {};
}

}  // namespace

PluginOps windowsPluginOps(std::function<std::string()> startGame)
{
    PluginOps o;
    o.checkFile = checkFile;
    o.findProcesses = findProcesses;
    o.alive = processAlive;
    o.hasMainWindow = hasMainWindow;
    o.startGame = std::move(startGame);
    o.loaded = [](uint32_t pid, const std::filesystem::path& dll) { return findModule(pid, dll.filename().wstring()); };
    o.load = loadInto;
    o.sleep = [](unsigned ms) { Sleep(ms); };
    o.nowMs = [] { return static_cast<uint64_t>(GetTickCount64()); };
    return o;
}

uint32_t pluginLoadedIn(const std::string& exeName, const std::filesystem::path& dll)
{
    if (exeName.empty() || dll.empty()) return 0;
    for (const uint32_t pid : findProcesses(exeName))
        if (findModule(pid, dll.filename().wstring()) == 1) return pid;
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
