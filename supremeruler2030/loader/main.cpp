// ParadoxLauncher: finds (or starts) Supreme Ruler 2030 and loads Paradox.dll into it.
//
//   ParadoxLauncher.exe [--no-launch] [--wait] [--dll <path>]
//
// Exit codes: 0 loaded (or already loaded), 1 failed, 2 bad command line.
#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <conio.h>
#include <objbase.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cwctype>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifndef SC_VERSION
#define SC_VERSION "dev"
#endif

namespace sc::launcher {
namespace {

constexpr wchar_t kGameExe[]   = L"SupremeRuler2030.exe";
constexpr wchar_t kDllName[]   = L"Paradox.dll";
constexpr wchar_t kSigsName[]  = L"sigs.ini";
constexpr wchar_t kIniName[]   = L"Paradox.ini";
constexpr wchar_t kLogName[]   = L"Paradox.log";
constexpr wchar_t kSteamUri[]  = L"steam://rungameid/2093410";
constexpr DWORD kLaunchTimeoutMs  = 120'000;  // process + main window
constexpr DWORD kSettleMs         = 5'000;    // let the game finish initialising D3D after its window appears
constexpr DWORD kLoaderTimeoutMs  = 30'000;   // remote LoadLibraryW (includes our DllMain)

// ------------------------------------------------------------------ console output
class Console {
public:
    void Init() {
        out_ = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        isConsole_ = out_ && out_ != INVALID_HANDLE_VALUE && GetConsoleMode(out_, &mode);
        if (isConsole_)
            vt_ = SetConsoleMode(out_, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT) != FALSE;
        SetConsoleTitleW(L"Paradox Launcher");
    }

    void Write(std::wstring_view s) const {
        if (s.empty()) return;
        DWORD written = 0;
        if (isConsole_) {
            WriteConsoleW(out_, s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
            return;
        }
        // Redirected: write UTF-8 without colour codes.
        std::wstring plain;
        plain.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == L'\x1b') {
                while (i < s.size() && !std::iswalpha(s[i])) ++i;
                continue;
            }
            plain.push_back(s[i]);
        }
        const int n = WideCharToMultiByte(CP_UTF8, 0, plain.data(), static_cast<int>(plain.size()), nullptr, 0, nullptr, nullptr);
        std::string u8(static_cast<size_t>(std::max(n, 0)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, plain.data(), static_cast<int>(plain.size()), u8.data(), n, nullptr, nullptr);
        WriteFile(out_, u8.data(), static_cast<DWORD>(u8.size()), &written, nullptr);
    }

    std::wstring_view Color(std::wstring_view code) const { return vt_ ? code : std::wstring_view{}; }
    std::wstring_view Reset() const { return Color(L"\x1b[0m"); }
    std::wstring_view Dim() const { return Color(L"\x1b[90m"); }
    std::wstring_view Bold() const { return Color(L"\x1b[1m"); }
    std::wstring_view Green() const { return Color(L"\x1b[32m"); }
    std::wstring_view Red() const { return Color(L"\x1b[31m"); }
    std::wstring_view Amber() const { return Color(L"\x1b[33m"); }
    std::wstring_view Cyan() const { return Color(L"\x1b[36m"); }

    std::wstring_view OkGlyph() const { return L"[ OK ]"; }
    std::wstring_view FailGlyph() const { return L"[FAIL]"; }

    bool Interactive() const { return isConsole_; }

    // Single updatable status line (spinner while waiting).
    void Progress(std::wstring_view text) {
        if (!isConsole_) return;
        static constexpr wchar_t kSpin[] = L"|/-\\";
        const wchar_t spin = kSpin[spinIndex_++ % 4];
        if (vt_) Write(std::format(L"\r\x1b[2K  {}{}{} {}", Dim(), spin, Reset(), text));
        else     Write(std::format(L"\r  {} {}          ", spin, text));
        progressShown_ = true;
    }
    void EndProgress() {
        if (!progressShown_) return;
        Write(vt_ ? L"\r\x1b[2K" : L"\r                                                                      \r");
        progressShown_ = false;
    }

private:
    HANDLE out_ = nullptr;
    bool isConsole_ = false, vt_ = false, progressShown_ = false;
    unsigned spinIndex_ = 0;
};

Console g_con;

void Ok(std::wstring_view text, std::wstring_view detail = {}) {
    g_con.EndProgress();
    g_con.Write(std::format(L"  {}{}{} {}", g_con.Green(), g_con.OkGlyph(), g_con.Reset(), text));
    if (!detail.empty()) g_con.Write(std::format(L"  {}{}{}", g_con.Dim(), detail, g_con.Reset()));
    g_con.Write(L"\n");
}
void Warn(std::wstring_view text, std::wstring_view detail = {}) {
    g_con.EndProgress();
    g_con.Write(std::format(L"  {}!{} {}\n", g_con.Amber(), g_con.Reset(), text));
    if (!detail.empty()) g_con.Write(std::format(L"    {}{}{}\n", g_con.Dim(), detail, g_con.Reset()));
}
void Fail(std::wstring_view text, std::wstring_view detail = {}) {
    g_con.EndProgress();
    g_con.Write(std::format(L"  {}{}{} {}{}{}\n", g_con.Red(), g_con.FailGlyph(), g_con.Reset(), g_con.Bold(), text, g_con.Reset()));
    if (!detail.empty()) g_con.Write(std::format(L"    {}\n", detail));
}
void Info(std::wstring_view text) { g_con.Write(std::format(L"    {}{}{}\n", g_con.Dim(), text, g_con.Reset())); }

std::wstring WinError(DWORD code) {
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring msg = n && buf ? std::wstring(buf, n) : L"Unknown error";
    if (buf) LocalFree(buf);
    while (!msg.empty() && (msg.back() == L'\n' || msg.back() == L'\r' || msg.back() == L' ' || msg.back() == L'.')) msg.pop_back();
    return std::format(L"{} (error {})", msg, code);
}
std::wstring LastError() { return WinError(GetLastError()); }

// ------------------------------------------------------------------ small helpers
struct HandleCloser {
    void operator()(HANDLE h) const noexcept {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

bool IEquals(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring FileNameOf(std::wstring_view path) {
    const size_t slash = path.find_last_of(L"\\/");
    return std::wstring(slash == std::wstring_view::npos ? path : path.substr(slash + 1));
}
std::wstring DirOf(std::wstring_view path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring_view::npos ? std::wstring() : std::wstring(path.substr(0, slash + 1));
}

std::wstring ModulePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) { buf.resize(n); return buf; }
        buf.resize(buf.size() * 2);
    }
}

std::wstring FullPath(const std::wstring& p) {
    const DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (n == 0) return p;
    std::wstring out(n, L'\0');
    const DWORD m = GetFullPathNameW(p.c_str(), n, out.data(), nullptr);
    out.resize(m);
    return out;
}

bool IsFile(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::optional<FILETIME> LastWrite(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return std::nullopt;
    return d.ftLastWriteTime;
}

// PE machine of a file on disk (0 if unreadable).
WORD PeMachine(const std::wstring& path) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (f.get() == INVALID_HANDLE_VALUE) { f.release(); return 0; }
    IMAGE_DOS_HEADER dos{};
    DWORD got = 0;
    if (!ReadFile(f.get(), &dos, sizeof dos, &got, nullptr) || got != sizeof dos || dos.e_magic != IMAGE_DOS_SIGNATURE) return 0;
    LARGE_INTEGER off{};
    off.QuadPart = dos.e_lfanew;
    if (!SetFilePointerEx(f.get(), off, nullptr, FILE_BEGIN)) return 0;
    struct { DWORD sig; IMAGE_FILE_HEADER file; } hdr{};
    if (!ReadFile(f.get(), &hdr, sizeof hdr, &got, nullptr) || got != sizeof hdr || hdr.sig != IMAGE_NT_SIGNATURE) return 0;
    return hdr.file.Machine;
}

std::wstring KeyName(int vk) {
    switch (vk) {
    case VK_INSERT: return L"Insert";
    case VK_DELETE: return L"Delete";
    case VK_HOME:   return L"Home";
    case VK_END:    return L"End";
    case VK_PRIOR:  return L"Page Up";
    case VK_NEXT:   return L"Page Down";
    case VK_PAUSE:  return L"Pause";
    case VK_SCROLL: return L"Scroll Lock";
    case VK_OEM_3:  return L"` (backquote)";
    default: break;
    }
    if (vk >= VK_F1 && vk <= VK_F24) return std::format(L"F{}", vk - VK_F1 + 1);
    const UINT scan = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    wchar_t name[64]{};
    if (scan && GetKeyNameTextW(static_cast<LONG>(scan << 16), name, 64) > 0) return name;
    return std::format(L"virtual key 0x{:02X}", vk);
}

// Toggle key from Paradox.ini ("ui.toggle_key = 45", or "toggle_key = 45" under "[ui]").
// Mirrors cfg::Load + overlay::Init: the last occurrence wins, the value is decimal or 0x-hex with
// nothing after it, and anything invalid or outside 1..0xFE means Insert.
int ConfiguredToggleKey(const std::wstring& iniPath) {
    const auto trim = [](std::string_view s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    };
    const auto lower = [](std::string_view s) {
        std::string out(s);
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
    };
    std::ifstream f(iniPath, std::ios::binary);
    std::string line, prefix;
    std::optional<std::string> value;
    for (bool first = true; std::getline(f, line); first = false) {
        if (first && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);  // UTF-8 BOM
        const std::string_view t = trim(line);
        if (t.empty() || t.front() == ';' || t.front() == '#') continue;
        if (t.front() == '[') {
            const size_t close = t.find(']');
            const std::string_view sec = close == std::string_view::npos ? std::string_view{} : trim(t.substr(1, close - 1));
            prefix = sec.empty() ? std::string() : lower(sec) + ".";
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string_view::npos) continue;
        if (prefix + lower(trim(t.substr(0, eq))) == "ui.toggle_key") value = std::string(trim(t.substr(eq + 1)));
    }
    if (!value || value->empty()) return VK_INSERT;
    const bool hex = value->size() > 2 && (*value)[0] == '0' && ((*value)[1] == 'x' || (*value)[1] == 'X');
    char* end = nullptr;
    errno = 0;
    const long long vk = std::strtoll(value->c_str(), &end, hex ? 16 : 10);
    if (errno != 0 || !end || *end != '\0' || vk <= 0 || vk > 0xFE) return VK_INSERT;
    return static_cast<int>(vk);
}

// ------------------------------------------------------------------ processes
std::vector<DWORD> FindProcesses(std::wstring_view exeName) {
    std::vector<DWORD> pids;
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snap.get() == INVALID_HANDLE_VALUE) { snap.release(); return pids; }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    for (BOOL more = Process32FirstW(snap.get(), &pe); more; more = Process32NextW(snap.get(), &pe))
        if (IEquals(pe.szExeFile, exeName)) pids.push_back(pe.th32ProcessID);
    return pids;
}

bool HasMainWindow(DWORD pid) {
    struct Search { DWORD pid; bool found; } s{pid, false};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* s = reinterpret_cast<Search*>(lp);
        DWORD owner = 0;
        GetWindowThreadProcessId(hwnd, &owner);
        if (owner == s->pid && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER)) {
            s->found = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&s));
    return s.found;
}

bool ProcessAlive(DWORD pid) {
    UniqueHandle h(OpenProcess(SYNCHRONIZE, FALSE, pid));
    return h && WaitForSingleObject(h.get(), 0) == WAIT_TIMEOUT;
}

// Looks for a loaded module by file name. Retries the transient snapshot errors a starting process gives.
enum class ModuleCheck { Absent, Present, Error };
ModuleCheck FindModule(DWORD pid, std::wstring_view name, std::wstring* path, DWORD* error) {
    for (int attempt = 0; attempt < 20; ++attempt) {
        UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
        if (snap.get() == INVALID_HANDLE_VALUE) {
            snap.release();
            const DWORD e = GetLastError();
            if (e == ERROR_BAD_LENGTH || e == ERROR_PARTIAL_COPY) { Sleep(100); continue; }
            if (error) *error = e;
            return ModuleCheck::Error;
        }
        MODULEENTRY32W me{};
        me.dwSize = sizeof me;
        for (BOOL more = Module32FirstW(snap.get(), &me); more; more = Module32NextW(snap.get(), &me)) {
            if (IEquals(me.szModule, name)) {
                if (path) *path = me.szExePath;
                return ModuleCheck::Present;
            }
        }
        return ModuleCheck::Absent;
    }
    if (error) *error = ERROR_PARTIAL_COPY;
    return ModuleCheck::Error;
}

// True if the process is native x64 (not a 32-bit WOW64 process).
bool IsX64Process(HANDLE process, std::wstring& detail) {
    using Wow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    const auto isWow64Process2 = k32 ? reinterpret_cast<Wow64Process2Fn>(reinterpret_cast<void*>(GetProcAddress(k32, "IsWow64Process2"))) : nullptr;
    if (isWow64Process2) {
        USHORT processMachine = 0, nativeMachine = 0;
        if (isWow64Process2(process, &processMachine, &nativeMachine)) {
            if (processMachine != IMAGE_FILE_MACHINE_UNKNOWN) {
                detail = L"the game process runs under WOW64 (32-bit)";
                return false;
            }
            if (nativeMachine != IMAGE_FILE_MACHINE_AMD64 && nativeMachine != IMAGE_FILE_MACHINE_ARM64) {
                detail = std::format(L"unsupported machine type 0x{:04X}", nativeMachine);
                return false;
            }
            return true;
        }
    }
    BOOL wow64 = FALSE;
    if (!IsWow64Process(process, &wow64)) {
        detail = LastError();
        return false;
    }
    if (wow64) detail = L"the game process is 32-bit";
    return !wow64;
}

// ------------------------------------------------------------------ prompts
bool AskYesNo(std::wstring_view question, bool defaultYes) {
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (!g_con.Interactive() || !GetConsoleMode(in, &mode)) return defaultYes;
    g_con.Write(std::format(L"  {}?{} {} {}{}{} ", g_con.Cyan(), g_con.Reset(), question, g_con.Dim(),
                            defaultYes ? L"[Y/n]" : L"[y/N]", g_con.Reset()));
    FlushConsoleInputBuffer(in);
    wchar_t buf[64]{};
    DWORD read = 0;
    if (!ReadConsoleW(in, buf, 63, &read, nullptr)) return defaultYes;
    std::wstring_view answer(buf, read);
    while (!answer.empty() && std::iswspace(answer.front())) answer.remove_prefix(1);
    if (answer.empty()) return defaultYes;
    return answer.front() == L'y' || answer.front() == L'Y';
}

void PauseIfNeeded(bool wanted) {
    if (!wanted || !g_con.Interactive()) return;
    DWORD mode = 0;
    if (!GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode)) return;
    g_con.Write(std::format(L"\n  {}Press any key to close.{}", g_con.Dim(), g_con.Reset()));
    FlushConsoleInputBuffer(GetStdHandle(STD_INPUT_HANDLE));
    (void)_getwch();
    g_con.Write(L"\n");
}

// True when the console window belongs to us alone (started by double-click): keep it open at the end.
bool OwnsConsole() {
    DWORD pids[4];
    return GetConsoleProcessList(pids, 4) == 1;
}

// ------------------------------------------------------------------ command line
struct Options {
    bool help = false;
    bool noLaunch = false;
    bool wait = false;
    std::wstring dll;
};

void PrintUsage() {
    g_con.Write(std::format(
        L"\n  {}ParadoxLauncher{} - loads Paradox into Supreme Ruler 2030\n\n"
        L"  Usage: ParadoxLauncher.exe [options]\n\n"
        L"    --no-launch     do not start the game through Steam if it is not running\n"
        L"    --wait          keep this window open when done\n"
        L"    --dll <path>    load a different Paradox.dll (default: next to this exe)\n"
        L"    --help          show this text\n\n",
        g_con.Bold(), g_con.Reset()));
}

std::optional<Options> ParseArgs(int argc, wchar_t** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view a = argv[i];
        if (a == L"--no-launch") o.noLaunch = true;
        else if (a == L"--wait") o.wait = true;
        else if (a == L"--dll") {
            if (i + 1 >= argc) { Fail(L"--dll needs a path"); return std::nullopt; }
            o.dll = argv[++i];
        } else if (a.starts_with(L"--dll=")) o.dll = std::wstring(a.substr(6));
        else if (a == L"--help" || a == L"-h" || a == L"/?") o.help = true;
        else {
            Fail(std::format(L"Unknown option: {}", a));
            return std::nullopt;
        }
    }
    return o;
}

// ------------------------------------------------------------------ the steps
// Waits for the game process and its main window. Returns the pid or 0 on timeout.
DWORD WaitForGame(DWORD timeoutMs) {
    const ULONGLONG start = GetTickCount64();
    DWORD pid = 0;
    for (;;) {
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed > timeoutMs) return 0;
        if (pid && !ProcessAlive(pid)) pid = 0;  // Steam sometimes restarts the game once on first launch
        if (!pid) {
            const auto pids = FindProcesses(kGameExe);
            if (!pids.empty()) pid = pids.front();
        }
        if (pid && HasMainWindow(pid)) return pid;
        const unsigned secs = static_cast<unsigned>(elapsed / 1000);
        g_con.Progress(pid ? std::format(L"Waiting for the game window... {} s", secs)
                           : std::format(L"Waiting for Steam to start the game... {} s", secs));
        Sleep(250);
    }
}

void Settle(DWORD ms) {
    const ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < ms) {
        const auto left = static_cast<unsigned>((ms - (GetTickCount64() - start) + 999) / 1000);
        g_con.Progress(std::format(L"Letting the game finish loading... {} s", left));
        Sleep(200);
    }
    g_con.EndProgress();
}

struct RemoteMemory {
    HANDLE process = nullptr;
    void* address = nullptr;
    bool keep = false;  // leaked on purpose if the loader thread may still use it
    ~RemoteMemory() {
        if (address && !keep) VirtualFreeEx(process, address, 0, MEM_RELEASE);
    }
};

bool Inject(HANDLE process, const std::wstring& dllPath, std::wstring& error, bool& timedOut) {
    timedOut = false;
    const SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    RemoteMemory mem{process, VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)};
    if (!mem.address) { error = L"VirtualAllocEx failed: " + LastError(); return false; }
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, mem.address, dllPath.c_str(), bytes, &written) || written != bytes) {
        error = L"WriteProcessMemory failed: " + LastError();
        return false;
    }
    // kernel32 is mapped at the same address in every process of a session, so our LoadLibraryW is theirs.
    const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    const auto loadLibrary = k32 ? reinterpret_cast<LPTHREAD_START_ROUTINE>(reinterpret_cast<void*>(GetProcAddress(k32, "LoadLibraryW"))) : nullptr;
    if (!loadLibrary) { error = L"LoadLibraryW not found: " + LastError(); return false; }

    UniqueHandle thread(CreateRemoteThread(process, nullptr, 0, loadLibrary, mem.address, 0, nullptr));
    if (!thread) { error = L"CreateRemoteThread failed: " + LastError(); return false; }

    const ULONGLONG start = GetTickCount64();
    DWORD wait = WAIT_TIMEOUT;
    while ((wait = WaitForSingleObject(thread.get(), 200)) == WAIT_TIMEOUT) {
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed > kLoaderTimeoutMs) {
            mem.keep = true;
            timedOut = true;
            error = L"the game did not finish loading the DLL within 30 seconds";
            return false;
        }
        g_con.Progress(std::format(L"Loading Paradox into the game... {} s", elapsed / 1000));
    }
    g_con.EndProgress();
    if (wait != WAIT_OBJECT_0) { error = L"waiting for the loader thread failed: " + LastError(); return false; }

    if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT) { error = L"the game exited while loading the DLL"; return false; }
    DWORD exitCode = 0;
    if (!GetExitCodeThread(thread.get(), &exitCode)) { error = L"GetExitCodeThread failed: " + LastError(); return false; }
    // exitCode is only the low 32 bits of the HMODULE, which can be 0 for a successful load at a
    // 4 GB-aligned base: confirm with the module list before calling it a failure.
    if (exitCode == 0 && FindModule(GetProcessId(process), FileNameOf(dllPath), nullptr, nullptr) != ModuleCheck::Present) {
        error = L"LoadLibraryW returned NULL inside the game";
        return false;
    }
    return true;
}

int Run(const Options& opt) {
    g_con.Write(std::format(L"\n  {}Paradox{} {}{} by thefarawaydev - Supreme Ruler 2030 trainer and multiplayer sync guard{}\n\n",
                            g_con.Bold(), g_con.Reset(), g_con.Dim(), L"" SC_VERSION, g_con.Reset()));

    // 1. Files ------------------------------------------------------------
    const std::wstring exeDir = DirOf(ModulePath());
    const std::wstring dllPath = FullPath(opt.dll.empty() ? exeDir + kDllName : opt.dll);
    const std::wstring dllDir = DirOf(dllPath);
    if (!IsFile(dllPath)) {
        Fail(L"Paradox.dll not found", dllPath + L"\n    Build it with build.ps1, or pass --dll <path>.");
        return 1;
    }
    if (const WORD machine = PeMachine(dllPath); machine != IMAGE_FILE_MACHINE_AMD64) {
        Fail(L"The DLL is not a 64-bit Windows DLL", std::format(L"{} (machine 0x{:04X})", dllPath, machine));
        return 1;
    }
    Ok(std::format(L"Found {}", FileNameOf(dllPath)), dllPath);

    const std::wstring sigsPath = dllDir + kSigsName;
    if (IsFile(sigsPath)) Ok(L"Found sigs.ini", sigsPath);
    else Warn(L"sigs.ini is missing next to the DLL",
              L"Game features stay disabled until signatures are set on the Offsets page (or copy data\\sigs.ini there).");

    // 2. Game process -------------------------------------------------------
    std::vector<DWORD> pids = FindProcesses(kGameExe);
    DWORD pid = 0;
    if (pids.empty()) {
        if (opt.noLaunch) {
            Fail(L"Supreme Ruler 2030 is not running", L"Start the game, then run the launcher again (or drop --no-launch).");
            return 1;
        }
        Warn(L"Supreme Ruler 2030 is not running");
        if (!AskYesNo(L"Start it through Steam now?", true)) {
            Info(L"Start the game, then run the launcher again.");
            return 1;
        }
        // ShellExecute may hand the steam:// URL to a COM-based handler, so COM must be initialised.
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const auto rc = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", kSteamUri, nullptr, nullptr, SW_SHOWNORMAL));
        const DWORD shellError = GetLastError();
        if (SUCCEEDED(com)) CoUninitialize();
        if (rc <= 32) {
            Fail(L"Could not ask Steam to start the game", std::format(L"ShellExecute({}) failed: {}", kSteamUri, WinError(shellError)));
            return 1;
        }
        Ok(L"Asked Steam to start the game", kSteamUri);
        pid = WaitForGame(kLaunchTimeoutMs);
        if (!pid) {
            Fail(L"The game did not start within 120 seconds",
                 L"Check Steam for a pending update or a dialog, then run the launcher again.");
            return 1;
        }
        Ok(L"Game window is up", std::format(L"pid {}", pid));
        Settle(kSettleMs);
    } else {
        pid = pids.front();
        if (pids.size() > 1) Warn(std::format(L"{} copies of the game are running; using pid {}", pids.size(), pid));
        if (!HasMainWindow(pid)) {
            pid = WaitForGame(kLaunchTimeoutMs);
            if (!pid) { Fail(L"The game window did not appear within 120 seconds"); return 1; }
            Settle(kSettleMs);
        }
        Ok(L"Supreme Ruler 2030 is running", std::format(L"pid {}", pid));
    }

    // 3. Open + checks ----------------------------------------------------------
    UniqueHandle process(OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                         PROCESS_VM_WRITE | PROCESS_VM_READ | SYNCHRONIZE,
                                     FALSE, pid));
    if (!process) {
        const DWORD e = GetLastError();
        Fail(L"Cannot open the game process", WinError(e));
        if (e == ERROR_ACCESS_DENIED)
            Info(L"The game runs with more rights than the launcher. Run the launcher as administrator,\n"
                 L"    or start the game normally through Steam (not as administrator).");
        return 1;
    }
    std::wstring archDetail;
    if (!IsX64Process(process.get(), archDetail)) {
        Fail(L"The game process is not 64-bit", archDetail);
        return 1;
    }
    Ok(L"Game is a 64-bit process");

    const std::wstring dllFile = FileNameOf(dllPath);
    std::wstring loadedFrom;
    DWORD modErr = 0;
    const ModuleCheck already = FindModule(pid, dllFile, &loadedFrom, &modErr);
    if (already == ModuleCheck::Present || (!IEquals(dllFile, kDllName) &&
                                            FindModule(pid, kDllName, &loadedFrom, nullptr) == ModuleCheck::Present)) {
        Ok(L"Paradox is already loaded in this game", loadedFrom);
        Info(L"Nothing to do. Restart the game to load a different build.");
        g_con.Write(std::format(L"\n  Press {}{}{} in the game to open the menu.\n",
                                g_con.Bold(), KeyName(ConfiguredToggleKey(dllDir + kIniName)), g_con.Reset()));
        return 0;
    }
    if (already == ModuleCheck::Error) Warn(L"Could not list the game's modules", WinError(modErr));

    // 4. Inject -------------------------------------------------------------
    const std::wstring logPath = dllDir + kLogName;
    FILETIME before{};
    GetSystemTimeAsFileTime(&before);
    std::wstring error;
    bool timedOut = false;
    if (!Inject(process.get(), dllPath, error, timedOut)) {
        Fail(L"Could not load Paradox into the game", error);
        if (timedOut) Info(L"It may still finish; check the log before trying again: " + logPath);
        else Info(L"Antivirus software blocking the DLL is the usual cause. Details may be in " + logPath);
        return 1;
    }
    std::wstring loadedPath;
    if (FindModule(pid, dllFile, &loadedPath, nullptr) == ModuleCheck::Present) Ok(L"Paradox loaded", loadedPath);
    else Ok(L"Paradox loaded");

    // 5. Confirm it is alive (its log file is written on start-up) ------------------------
    bool logFresh = false;
    for (int i = 0; i < 20 && !logFresh; ++i) {
        if (const auto t = LastWrite(logPath); t && CompareFileTime(&*t, &before) >= 0) logFresh = true;
        else Sleep(150);
    }
    if (logFresh) Ok(L"Paradox is writing its log", logPath);
    else Warn(L"No fresh log file yet", logPath);

    const std::wstring key = KeyName(ConfiguredToggleKey(dllDir + kIniName));
    g_con.Write(std::format(L"\n  {}Ready.{} Press {}{}{} in the game to open the Paradox menu.\n",
                            g_con.Green(), g_con.Reset(), g_con.Bold(), key, g_con.Reset()));
    g_con.Write(std::format(L"  {}Multiplayer: every player needs Paradox loaded; edits are shared and logged for everyone.{}\n",
                            g_con.Dim(), g_con.Reset()));
    return 0;
}

} // namespace
} // namespace sc::launcher

int wmain(int argc, wchar_t** argv) {
    using namespace sc::launcher;
    g_con.Init();
    const bool ownConsole = OwnsConsole();
    const auto opt = ParseArgs(argc, argv);
    if (!opt || opt->help) {
        PrintUsage();
        return opt ? 0 : 2;
    }
    const int rc = Run(*opt);
    g_con.EndProgress();
    PauseIfNeeded(opt->wait || ownConsole);
    return rc;
}
