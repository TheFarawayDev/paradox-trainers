// Paths and small utilities (UTF-8/UTF-16 conversion, FNV-1a, monotonic clock).
#include "core/core.h"

#include <windows.h>

#include <atomic>
#include <mutex>

namespace sc {

// ---------------------------------------------------------------- paths
namespace paths {
namespace {
std::mutex   g_mutex;
std::wstring g_dir;   // trailing backslash; empty until set or first queried

std::wstring DirOfModule(HMODULE mod) {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return L".\\";
        if (n < buf.size()) { buf.resize(n); break; }
        if (buf.size() >= 32768) return L".\\";
        buf.resize(buf.size() * 2);
    }
    size_t slash = buf.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L".\\";
    buf.resize(slash + 1);
    return buf;
}

// Module that contains this code (the DLL, or the test exe).
HMODULE SelfModule() {
    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&SelfModule), &mod);
    return mod;
}
} // namespace

void SetModule(void* hModule) {
    std::wstring dir = DirOfModule(static_cast<HMODULE>(hModule));
    std::lock_guard lk(g_mutex);
    g_dir = std::move(dir);
}

const std::wstring& Dir() {
    std::lock_guard lk(g_mutex);
    if (g_dir.empty()) g_dir = DirOfModule(SelfModule());
    return g_dir;
}

std::wstring File(std::wstring_view name) {
    std::wstring out = Dir();
    out.append(name);
    return out;
}
} // namespace paths

// ---------------------------------------------------------------- strings
std::string Utf8(std::wstring_view w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Wide(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

// ---------------------------------------------------------------- hashing / time
uint64_t Fnv1a(const void* data, size_t n, uint64_t seed) {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

double NowSeconds() {
    static std::atomic<int64_t> s_freq{0};
    int64_t freq = s_freq.load(std::memory_order_relaxed);
    if (freq == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart > 0 ? f.QuadPart : 1;
        s_freq.store(freq, std::memory_order_relaxed);
    }
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    // Split to keep precision for large counter values.
    int64_t whole = c.QuadPart / freq;
    int64_t rem = c.QuadPart % freq;
    return static_cast<double>(whole) + static_cast<double>(rem) / static_cast<double>(freq);
}

} // namespace sc
