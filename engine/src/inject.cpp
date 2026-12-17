// Loading a trainer's DLL into a game: see paradox/inject.h.
#include "paradox/inject.h"

#include <windows.h>

#include <tlhelp32.h>

#include "util.h"

namespace paradox {

namespace {

struct Handle {
    HANDLE h = nullptr;
    explicit Handle(HANDLE handle) : h(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    ~Handle()
    {
        if (h) CloseHandle(h);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return h != nullptr; }
};

std::string winError(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                                   reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::string text = n && buf ? detail::narrow(std::wstring_view(buf, n)) : std::string("error");
    if (buf) LocalFree(buf);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '.')) text.pop_back();
    return text + " (" + std::to_string(code) + ")";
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

}  // namespace

// 1 present, 0 absent, -1 the module list could not be read. A starting process gives transient
// snapshot errors, which are retried.
int pluginLoaded(uint32_t pid, const std::wstring& fileName)
{
    for (int attempt = 0; attempt < 20; ++attempt) {
        Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
        if (!snap) {
            const DWORD e = GetLastError();
            if (e == ERROR_BAD_LENGTH || e == ERROR_PARTIAL_COPY) {
                Sleep(100);
                continue;
            }
            return -1;
        }
        MODULEENTRY32W me{};
        me.dwSize = sizeof me;
        for (BOOL more = Module32FirstW(snap.h, &me); more; more = Module32NextW(snap.h, &me))
            if (_wcsicmp(me.szModule, fileName.c_str()) == 0) return 1;
        return 0;
    }
    return -1;
}

std::string checkPluginFile(const std::filesystem::path& dll)
{
    std::error_code ec;
    if (dll.empty() || !std::filesystem::is_regular_file(dll, ec)) return "it is not there";
    if (peMachine(dll) != IMAGE_FILE_MACHINE_AMD64) return "it is not a 64-bit Windows DLL";
    return {};
}

std::string loadPlugin(uint32_t pid, const std::filesystem::path& dll, std::string& hint)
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
    if (exitCode == 0 && pluginLoaded(pid, dll.filename().wstring()) != 1) {
        hint = "Antivirus software blocking the trainer is the usual cause. Details may be in the trainer's log file next to its DLL.";
        return "the game refused the trainer file";
    }
    return {};
}

uint64_t processAgeMs(uint32_t pid)
{
    Handle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME start{}, ignore{}, now{};
    if (!h || !GetProcessTimes(h.h, &start, &ignore, &ignore, &ignore)) return 0;
    GetSystemTimeAsFileTime(&now);
    const auto ticks = [](const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    return ticks(now) > ticks(start) ? (ticks(now) - ticks(start)) / 10'000 : 0;
}

}  // namespace paradox
