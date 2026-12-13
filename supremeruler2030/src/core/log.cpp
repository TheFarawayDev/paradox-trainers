// Logging: UTF-8 file (timestamped, flushed per line) + in-memory ring buffer + debugger output.
#include "core/core.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace sc::log {
namespace {

constexpr size_t kRingSize = 4000;

std::mutex            g_mutex;
FILE*                 g_file = nullptr;
std::vector<Entry>    g_ring;        // fixed capacity kRingSize once allocated
size_t                g_head = 0;    // next slot to write
size_t                g_count = 0;
std::atomic<uint64_t> g_version{0};
std::atomic<double>   g_t0{0.0};     // NowSeconds() at Init (or first Write)

const char* LevelTag(Level l) {
    switch (l) {
    case Level::Debug: return "DEBUG";
    case Level::Info:  return "INFO ";
    case Level::Warn:  return "WARN ";
    case Level::Error: return "ERROR";
    }
    return "?    ";
}

double StartTime() {
    double t0 = g_t0.load(std::memory_order_relaxed);
    if (t0 == 0.0) {
        double now = NowSeconds();
        double expected = 0.0;
        if (g_t0.compare_exchange_strong(expected, now)) return now;
        return expected;
    }
    return t0;
}

// Formats into 'out'; handles messages longer than the stack buffer.
void FormatV(std::string& out, const char* fmt, va_list ap) {
    char stackBuf[1024];
    va_list ap2;
    va_copy(ap2, ap);
    int n = std::vsnprintf(stackBuf, sizeof stackBuf, fmt, ap2);
    va_end(ap2);
    if (n < 0) { out = fmt; return; }
    if (static_cast<size_t>(n) < sizeof stackBuf) { out.assign(stackBuf, static_cast<size_t>(n)); return; }
    out.resize(static_cast<size_t>(n) + 1);
    std::vsnprintf(out.data(), out.size(), fmt, ap);
    out.resize(static_cast<size_t>(n));
}

} // namespace

void Init(const std::wstring& filePath) {
    std::lock_guard lk(g_mutex);
    if (g_file) { std::fclose(g_file); g_file = nullptr; }
    g_file = _wfopen(filePath.c_str(), L"wb");
    double expected = 0.0;
    g_t0.compare_exchange_strong(expected, NowSeconds());
    if (g_file) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        std::fprintf(g_file, "Paradox log started %04u-%02u-%02u %02u:%02u:%02u\n",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::fflush(g_file);
    } else {
        OutputDebugStringA("[Paradox] log: could not open log file\n");
    }
}

void Shutdown() {
    std::lock_guard lk(g_mutex);
    if (g_file) {
        std::fputs("Log closed\n", g_file);
        std::fclose(g_file);
        g_file = nullptr;
    }
}

void Write(Level lvl, const char* channel, const char* fmt, ...) {
    if (!fmt) return;
    try {
        Entry e;
        e.level = lvl;
        e.channel = channel ? channel : "";
        e.time = NowSeconds() - StartTime();
        va_list ap;
        va_start(ap, fmt);
        FormatV(e.text, fmt, ap);
        va_end(ap);
        while (!e.text.empty() && (e.text.back() == '\n' || e.text.back() == '\r')) e.text.pop_back();

        SYSTEMTIME st;
        GetLocalTime(&st);
        char prefix[96];
        std::snprintf(prefix, sizeof prefix, "%02u:%02u:%02u.%03u [%9.3f] %s %-6s ", st.wHour, st.wMinute,
                      st.wSecond, st.wMilliseconds, e.time, LevelTag(lvl), e.channel.c_str());
        std::string line;
        line.reserve(std::strlen(prefix) + e.text.size() + 1);
        line.append(prefix).append(e.text).push_back('\n');

        std::lock_guard lk(g_mutex);
        OutputDebugStringA(("[Paradox] " + line).c_str());
        if (g_file) {
            std::fwrite(line.data(), 1, line.size(), g_file);
            std::fflush(g_file);
        }
        if (g_ring.size() < kRingSize) g_ring.resize(kRingSize);
        g_ring[g_head] = std::move(e);
        g_head = (g_head + 1) % kRingSize;
        if (g_count < kRingSize) ++g_count;
        g_version.fetch_add(1, std::memory_order_release);
    } catch (...) {
        // Logging must never throw (out of memory etc.).
    }
}

std::vector<Entry> Snapshot(size_t max) {
    std::vector<Entry> out;
    try {
        std::lock_guard lk(g_mutex);
        size_t n = g_count < max ? g_count : max;
        out.reserve(n);
        // Oldest of the last n entries first.
        size_t start = (g_head + kRingSize - n) % kRingSize;
        for (size_t i = 0; i < n; ++i) out.push_back(g_ring[(start + i) % kRingSize]);
    } catch (...) {
        out.clear();
    }
    return out;
}

uint64_t Version() { return g_version.load(std::memory_order_acquire); }

} // namespace sc::log
