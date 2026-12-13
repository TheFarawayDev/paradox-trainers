// Tools > Memory scanner: a small Cheat-Engine-style value scanner, a watch list with live editing /
// freezing, and a static pointer finder. The UI is built on the widget kit (docs/UI_KIT.md).
//
// Scans run on one worker thread over mem::ForEachWritableRegion. Results are stored compactly
// (address + value at the last scan) in VirtualAlloc'd chunks that the scanner itself never scans.
// Ownership: the UI thread owns PageState; while a scan runs the worker only reads the previous
// ScanData (the UI never mutates it then) and hands its result back through Worker::output.
#include "ui/ui.h"
#include "core/core.h"
#include "net/sync.h"
#include "imgui_internal.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace sc::ui {

// Internal API used by ui.cpp (Frame / unload).
namespace scanner {
void Tick();
void Cancel();
void Shutdown();
}

namespace {

constexpr size_t    kMaxResults = 5'000'000;
constexpr size_t    kMaxShown = 10'000;               // rows reachable in the results table
constexpr size_t    kChunkEntries = size_t(1) << 20;  // results per storage chunk
constexpr size_t    kWindow = size_t(1) << 20;        // read window for region scans
constexpr size_t    kSmallWindow = 64 * 1024;         // read window for result re-checks
constexpr uintptr_t kPage = 0x1000;
constexpr size_t    kArena = size_t(64) << 20;         // snapshot arena size
constexpr size_t    kMaxSnapshotBytes = size_t(1) << 30;
constexpr uintptr_t kPtrSpan = 0x4000;                // static pointer may point this far before the target
constexpr size_t    kMaxPtrShown = 256;
constexpr size_t    kMaxWatch = 256;

ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }

// ------------------------------------------------------------------ own allocations
// Every buffer the scanner allocates is registered here so scans skip it (otherwise a scan would
// find its own copies of the values it is looking for). Leaked on purpose: no destruction order issues.
struct OwnRanges {
    std::mutex mu;
    std::vector<std::pair<uintptr_t, uintptr_t>> list;
};
OwnRanges& Own() {
    static OwnRanges* o = new OwnRanges;
    return *o;
}

class VBuf {
public:
    VBuf() = default;
    explicit VBuf(size_t n) {
        if (n == 0) return;
        void* p = VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) return;
        const auto a = reinterpret_cast<uintptr_t>(p);
        try {
            OwnRanges& o = Own();
            std::lock_guard lk(o.mu);
            o.list.emplace_back(a, a + n);
        } catch (...) {
            VirtualFree(p, 0, MEM_RELEASE);
            return;
        }
        p_ = static_cast<uint8_t*>(p);
        n_ = n;
    }
    ~VBuf() { Release(); }
    VBuf(VBuf&& o) noexcept : p_(std::exchange(o.p_, nullptr)), n_(std::exchange(o.n_, 0)) {}
    VBuf& operator=(VBuf&& o) noexcept {
        if (this != &o) {
            Release();
            p_ = std::exchange(o.p_, nullptr);
            n_ = std::exchange(o.n_, 0);
        }
        return *this;
    }
    VBuf(const VBuf&) = delete;
    VBuf& operator=(const VBuf&) = delete;

    uint8_t* data() const { return p_; }
    size_t size() const { return n_; }
    explicit operator bool() const { return p_ != nullptr; }

private:
    void Release() {
        if (!p_) return;
        {
            OwnRanges& o = Own();
            std::lock_guard lk(o.mu);
            const auto a = reinterpret_cast<uintptr_t>(p_);
            auto it = std::find_if(o.list.begin(), o.list.end(), [a](const auto& r) { return r.first == a; });
            if (it != o.list.end()) o.list.erase(it);
        }
        VirtualFree(p_, 0, MEM_RELEASE);
        p_ = nullptr;
        n_ = 0;
    }
    uint8_t* p_ = nullptr;
    size_t   n_ = 0;
};

// Paradox.dll's own image (its globals hold copies of typed values).
std::pair<uintptr_t, uintptr_t> SelfImage() {
    static const int kAnchor = 0;
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&kAnchor), &h) ||
        !h)
        return {0, 0};
    const auto base = reinterpret_cast<uintptr_t>(h);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + static_cast<uintptr_t>(dos->e_lfanew));
    return {base, base + nt->OptionalHeader.SizeOfImage};
}

// ------------------------------------------------------------------ value types
enum class VType : int { I8, I16, I32, I64, F32, F64 };
constexpr const char* kTypeNames[] = {"Int8", "Int16", "Int32", "Int64", "Float", "Double"};
constexpr int kTypeCount = 6;

size_t TypeSize(VType t) {
    switch (t) {
    case VType::I8: return 1;
    case VType::I16: return 2;
    case VType::I32: return 4;
    case VType::I64: return 8;
    case VType::F32: return 4;
    case VType::F64: return 8;
    }
    return 4;
}
bool IsFloat(VType t) { return t == VType::F32 || t == VType::F64; }
const char* TypeName(VType t) { return kTypeNames[static_cast<int>(t)]; }

template <class T> T FromRaw(uint64_t raw) {
    T v;
    std::memcpy(&v, &raw, sizeof(T));
    return v;
}
template <class T> uint64_t ToRaw(T v) {
    uint64_t r = 0;
    std::memcpy(&r, &v, sizeof(T));
    return r;
}
template <class T> T Load(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

template <class Fn> void WithType(VType t, Fn&& fn) {
    switch (t) {
    case VType::I8: fn(int8_t{}); return;
    case VType::I16: fn(int16_t{}); return;
    case VType::I32: fn(int32_t{}); return;
    case VType::I64: fn(int64_t{}); return;
    case VType::F32: fn(float{}); return;
    case VType::F64: fn(double{}); return;
    }
}

double AsDouble(VType t, uint64_t raw) {
    double d = 0.0;
    WithType(t, [&]<class T>(T) { d = static_cast<double>(FromRaw<T>(raw)); });
    return d;
}

std::string FormatFloat(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v < 0 ? "-inf" : "inf";
    char buf[64];
    const double a = std::fabs(v);
    if (a >= 1e15 || (a != 0.0 && a < 1e-4)) {
        std::snprintf(buf, sizeof(buf), "%.6g", v);
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    size_t n = std::strlen(buf);
    while (n > 0 && buf[n - 1] == '0') --n;
    if (n > 0 && buf[n - 1] == '.') --n;
    buf[n] = '\0';
    if (std::strcmp(buf, "-0") == 0) return "0";
    return buf;
}

std::string FormatValue(VType t, uint64_t raw) {
    char buf[48];
    switch (t) {
    case VType::I8: std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(FromRaw<int8_t>(raw))); return buf;
    case VType::I16: std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(FromRaw<int16_t>(raw))); return buf;
    case VType::I32: std::snprintf(buf, sizeof(buf), "%d", FromRaw<int32_t>(raw)); return buf;
    case VType::I64: std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(FromRaw<int64_t>(raw))); return buf;
    case VType::F32: return FormatFloat(static_cast<double>(FromRaw<float>(raw)));
    case VType::F64: return FormatFloat(FromRaw<double>(raw));
    }
    return "?";
}

// Inserts thousands separators into the integer digits of a plain decimal number ("-1076000.5" ->
// "-1,076,000.5"). Anything else (hex, exponent, NaN) is returned unchanged.
std::string GroupDigits(const std::string& s) {
    size_t i = (!s.empty() && (s[0] == '-' || s[0] == '+')) ? 1 : 0;
    size_t end = i;
    while (end < s.size() && std::isdigit(static_cast<unsigned char>(s[end]))) ++end;
    if (end == i || (end < s.size() && s[end] != '.')) return s;
    for (size_t k = end; k < s.size(); ++k)
        if (k > end && !std::isdigit(static_cast<unsigned char>(s[k]))) return s;
    std::string out = s.substr(0, i);
    const size_t n = end - i;
    for (size_t k = 0; k < n; ++k) {
        if (k > 0 && (n - k) % 3 == 0) out.push_back(',');
        out.push_back(s[i + k]);
    }
    out += s.substr(end);
    return out;
}

// What the tables and the watch list show: grouped digits (ParseValue accepts them back).
std::string DisplayValue(VType t, uint64_t raw) { return GroupDigits(FormatValue(t, raw)); }

// Short form for narrow fields: "10.76B", "-2.5M", "1.08K". Display only, never written back.
std::string CompactValue(VType t, uint64_t raw) {
    const double v = AsDouble(t, raw);
    const double a = std::fabs(v);
    if (!std::isfinite(v) || a < 1e3) return FormatValue(t, raw);
    static const struct { double div; char suffix; } kUnits[] = {{1e12, 'T'}, {1e9, 'B'}, {1e6, 'M'}, {1e3, 'K'}};
    for (const auto& u : kUnits) {
        if (a < u.div) continue;
        return w::Fixed(v / u.div, 2) + u.suffix;
    }
    return FormatValue(t, raw);
}

// Scan durations for toasts and hints: "0.4 s", never "0.0 s".
std::string Seconds(double s) {
    if (s < 0.1) return "under 0.1 s";
    return w::Fixed(s, 1) + " s";
}

bool StartsWithNoCase(const std::string& s, const char* prefix) {
    const size_t n = std::strlen(prefix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(s[i])) != prefix[i]) return false;
    return true;
}

// Accepts "1500", "-20", "2.5M", "1,250,000", "0x1F", "1.5B". Integers may be given in signed or
// unsigned range; the result is the value's bit pattern in the low TypeSize(t) bytes.
bool ParseValue(VType t, const char* text, uint64_t& raw) {
    std::string s;
    for (const char* p = text; *p; ++p) {
        const char c = *p;
        if (c == ',' || c == '_' || c == ' ' || c == '\t' || c == '$') continue;
        s.push_back(c);
    }
    if (s.empty()) return false;
    const bool neg = s[0] == '-';
    const std::string body = (neg || s[0] == '+') ? s.substr(1) : s;
    const bool hex = StartsWithNoCase(body, "0x");
    double mul = 1.0;
    std::string num = body;
    if (!hex && !num.empty()) {
        switch (std::toupper(static_cast<unsigned char>(num.back()))) {
        case 'K': mul = 1e3; break;
        case 'M': mul = 1e6; break;
        case 'B': mul = 1e9; break;
        case 'T': mul = 1e12; break;
        default: break;
        }
        if (mul != 1.0) num.pop_back();
    }
    if (num.empty() || (hex && num.size() <= 2)) return false;

    if (IsFloat(t)) {
        double d = 0.0;
        char* end = nullptr;
        if (hex) {
            d = static_cast<double>(std::strtoull(num.c_str() + 2, &end, 16));
        } else {
            d = std::strtod(num.c_str(), &end);
        }
        if (!end || *end != '\0') return false;
        d *= mul;
        if (neg) d = -d;
        if (!std::isfinite(d)) return false;
        if (t == VType::F32) {
            if (std::fabs(d) > 3.4e38) return false;
            raw = ToRaw(static_cast<float>(d));
        } else {
            raw = ToRaw(d);
        }
        return true;
    }

    // Integers: track magnitude as unsigned so the full unsigned range of each width is accepted.
    uint64_t mag = 0;
    char* end = nullptr;
    errno = 0;
    if (hex) {
        mag = std::strtoull(num.c_str() + 2, &end, 16);
    } else if (mul != 1.0 || num.find_first_of(".eE") != std::string::npos) {
        const double d = std::strtod(num.c_str(), &end) * mul;
        if (!end || *end != '\0' || !std::isfinite(d) || d < 0 || d != std::floor(d) || d >= 1.8446744073709552e19) return false;
        mag = static_cast<uint64_t>(d);
    } else {
        mag = std::strtoull(num.c_str(), &end, 10);
    }
    if (!end || *end != '\0' || errno == ERANGE) return false;

    const unsigned bits = static_cast<unsigned>(TypeSize(t) * 8);
    const uint64_t mask = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
    if (neg) {
        const uint64_t limit = 1ull << (bits - 1);   // |min| of the signed type
        if (mag > limit) return false;
        raw = (0ull - mag) & mask;
    } else {
        if (mag > mask) return false;
        raw = mag;
    }
    return true;
}

bool ReadValue(uintptr_t a, VType t, uint64_t& raw) {
    raw = 0;
    return a != 0 && mem::ReadBytes(a, &raw, TypeSize(t));
}
bool WriteValue(uintptr_t a, VType t, uint64_t raw) { return a != 0 && mem::WriteBytes(a, &raw, TypeSize(t)); }

// ------------------------------------------------------------------ addresses
bool InExe(uintptr_t a) {
    const mem::Module& g = mem::Game();
    return g.base != 0 && a >= g.base && a < g.base + g.size;
}

std::string AddrText(uintptr_t a, bool rva) {
    char buf[40];
    if (rva && InExe(a)) std::snprintf(buf, sizeof(buf), "exe+0x%llX", static_cast<unsigned long long>(a - mem::Game().base));
    else std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(a));
    return buf;
}

// "exe+1A2B30", "SupremeRuler2030.exe+0x1A2B30", "0x7FF6...", "7FF6..." (bare numbers are hex).
bool ParseAddress(const char* text, uintptr_t& out) {
    std::string s;
    for (const char* p = text; *p; ++p)
        if (!std::isspace(static_cast<unsigned char>(*p))) s.push_back(*p);
    if (s.empty()) return false;
    uintptr_t base = 0;
    const size_t plus = s.find('+');
    if (plus != std::string::npos) {
        std::string mod = s.substr(0, plus);
        for (char& c : mod) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (mod != "exe" && mod != "supremeruler2030.exe" && mod != "game") return false;
        base = mem::Game().base;
        if (!base) return false;
        s = s.substr(plus + 1);
    }
    if (StartsWithNoCase(s, "0x")) s = s.substr(2);
    if (s.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const uint64_t v = std::strtoull(s.c_str(), &end, 16);
    if (!end || *end != '\0' || errno == ERANGE) return false;
    out = base + static_cast<uintptr_t>(v);
    return out >= 0x10000;
}

std::string FormatBytes(uint64_t b) {
    char buf[32];
    if (b >= (1ull << 30)) std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(b) / static_cast<double>(1ull << 30));
    else if (b >= (1ull << 20)) std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / static_cast<double>(1ull << 20));
    else if (b >= 1024) std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(b) / 1024.0);
    else std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(b));
    return buf;
}

std::string Count(uint64_t n) { return w::Number(static_cast<double>(n)); }

// ------------------------------------------------------------------ scan model
enum class FirstMode : int { Exact, Range, Unknown };
enum class NextMode : int { Changed, Unchanged, Increased, Decreased, Exact, Range };
constexpr const char* kFirstNames[] = {"Exact value", "Value between", "Unknown initial value"};
constexpr const char* kNextNames[] = {"Changed", "Unchanged", "Increased", "Decreased", "Exact value", "Value between"};

struct Job {
    VType     type = VType::I32;
    size_t    stride = 4;
    bool      first = true;
    FirstMode fmode = FirstMode::Exact;
    NextMode  nmode = NextMode::Changed;
    uint64_t  a = 0, b = 0;   // operand bit patterns
    double    tol = 0.0;      // floats only
    uint32_t  scanNo = 1;
    uintptr_t uiStackLo = 0, uiStackHi = 0;   // the starting thread's stack holds copies of the operands
};

template <class T> struct Cmp {
    T      a{}, b{};
    double tol = 0.0;
    bool   range = false;

    explicit Cmp(const Job& j)
        : a(FromRaw<T>(j.a)), b(FromRaw<T>(j.b)), tol(j.tol),
          range(j.first ? j.fmode == FirstMode::Range : j.nmode == NextMode::Range) {}

    bool Value(T v) const {
        if constexpr (std::is_floating_point_v<T>) {
            const double d = static_cast<double>(v);
            if (!std::isfinite(d)) return false;
            if (range) return d >= static_cast<double>(a) - tol && d <= static_cast<double>(b) + tol;
            return std::fabs(d - static_cast<double>(a)) <= tol;
        } else {
            return range ? (v >= a && v <= b) : v == a;
        }
    }

    bool Next(NextMode m, T cur, T prev) const {
        if (m == NextMode::Exact || m == NextMode::Range) return Value(cur);
        if constexpr (std::is_floating_point_v<T>) {
            const double d = static_cast<double>(cur) - static_cast<double>(prev);   // NaN if either is NaN
            switch (m) {
            case NextMode::Changed: return !(std::fabs(d) <= tol);
            case NextMode::Unchanged: return std::fabs(d) <= tol;
            case NextMode::Increased: return d > tol;
            case NextMode::Decreased: return d < -tol;
            default: return false;
            }
        } else {
            switch (m) {
            case NextMode::Changed: return cur != prev;
            case NextMode::Unchanged: return cur == prev;
            case NextMode::Increased: return cur > prev;
            case NextMode::Decreased: return cur < prev;
            default: return false;
            }
        }
    }
};

// Address + value-at-last-scan, struct-of-arrays in 1M-entry chunks.
struct ResultSet {
    size_t valSize = 4;
    size_t count = 0;
    bool   capped = false;
    bool   outOfMemory = false;
    std::vector<VBuf> addrs, vals;

    bool Push(uintptr_t a, uint64_t raw) {
        if (count >= kMaxResults) {
            capped = true;
            return false;
        }
        const size_t c = count / kChunkEntries, o = count % kChunkEntries;
        if (c == addrs.size()) {
            VBuf ab(kChunkEntries * sizeof(uint64_t)), vb(kChunkEntries * valSize);
            if (!ab || !vb) {
                capped = outOfMemory = true;
                return false;
            }
            addrs.push_back(std::move(ab));
            vals.push_back(std::move(vb));
        }
        const uint64_t a64 = a;
        std::memcpy(addrs[c].data() + o * sizeof(uint64_t), &a64, sizeof(uint64_t));
        std::memcpy(vals[c].data() + o * valSize, &raw, valSize);
        ++count;
        return true;
    }
    uintptr_t Addr(size_t i) const {
        uint64_t a = 0;
        std::memcpy(&a, addrs[i / kChunkEntries].data() + (i % kChunkEntries) * sizeof(uint64_t), sizeof(uint64_t));
        return static_cast<uintptr_t>(a);
    }
    uint64_t Value(size_t i) const {
        uint64_t r = 0;
        std::memcpy(&r, vals[i / kChunkEntries].data() + (i % kChunkEntries) * valSize, valSize);
        return r;
    }
};

// Raw copy of writable memory for "unknown initial value" scans.
struct SnapRegion {
    uintptr_t base;
    size_t    size;
    uint8_t*  data;
};
struct Snapshot {
    std::vector<VBuf>       arenas, large;
    size_t                  arenaUsed = 0;
    std::vector<SnapRegion> regions;
    uint64_t                bytes = 0;
    bool                    capped = false;
    bool                    outOfMemory = false;

    uint8_t* Alloc(size_t n) {
        if (n >= kArena / 4) {
            VBuf b(n);
            if (!b) return nullptr;
            uint8_t* p = b.data();
            large.push_back(std::move(b));
            return p;
        }
        if (arenas.empty() || arenaUsed + n > arenas.back().size()) {
            VBuf b(kArena);
            if (!b) return nullptr;
            arenas.push_back(std::move(b));
            arenaUsed = 0;
        }
        uint8_t* p = arenas.back().data() + arenaUsed;
        arenaUsed += n;
        return p;
    }
};

struct ScanData {
    VType     type = VType::I32;
    size_t    stride = 4;
    uint32_t  scanNo = 1;
    bool      snapshot = false;
    ResultSet results;
    Snapshot  snap;
    double    seconds = 0.0;
    uint64_t  bytesScanned = 0;
    size_t    regions = 0;
};

// ------------------------------------------------------------------ worker
struct Worker {
    std::thread           thread;
    std::atomic<bool>     running{false};    // set/cleared by the UI thread
    std::atomic<bool>     cancel{false};
    std::atomic<bool>     finished{false};   // set by the worker when output is ready
    std::atomic<uint64_t> done{0}, total{0};
    std::atomic<int>      phase{0};          // 0 preparing, 1 scanning
    std::mutex            mu;
    std::unique_ptr<ScanData> output;
    std::string           error;
    VBuf                  jobMem;            // the Job lives here (never scanned), not in std::thread's heap block

    ~Worker() {
        if (thread.joinable()) thread.detach();   // only reached if Shutdown() was skipped
    }
};
Worker& Wk() {
    static Worker* w = new Worker;
    return *w;
}

// Writable regions worth scanning: excludes the scanner's own buffers, Paradox's image and the
// stacks of the worker and the thread that started the scan (they hold copies of the operands).
std::vector<mem::Region> CollectRegions(const Job& job, uint64_t& totalBytes) {
    Worker& wk = Wk();
    std::vector<std::pair<uintptr_t, uintptr_t>> skip;
    {
        OwnRanges& o = Own();
        std::lock_guard lk(o.mu);
        skip = o.list;
    }
    const auto self = SelfImage();
    if (self.first) skip.push_back(self);
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    if (hi > lo) skip.emplace_back(static_cast<uintptr_t>(lo), static_cast<uintptr_t>(hi));
    if (job.uiStackHi > job.uiStackLo) skip.emplace_back(job.uiStackLo, job.uiStackHi);

    std::vector<mem::Region> out;
    totalBytes = 0;
    mem::ForEachWritableRegion([&](const mem::Region& r) {
        if (wk.cancel.load(std::memory_order_relaxed)) return false;
        // Uncached / write-combined memory is usually mapped GPU memory: slow and unsafe to read.
        if (r.protect & (PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE)) return true;
        const uintptr_t b = r.base, e = r.base + r.size;
        for (const auto& s : skip)
            if (b < s.second && s.first < e) return true;
        out.push_back(r);
        totalBytes += r.size;
        return true;
    });
    return out;
}

// Reads [at, at + len + overlap) and calls fn(spanAt, data, scanLen, dataLen). If the block read
// faults (memory freed meanwhile) it falls back to page-sized reads and skips unreadable pages.
template <class Fn> void ForEachReadable(uintptr_t at, size_t len, size_t overlap, uint8_t* buf, Fn&& fn) {
    if (mem::ReadBytes(at, buf, len + overlap)) {
        fn(at, static_cast<const uint8_t*>(buf), len, len + overlap);
        return;
    }
    for (size_t off = 0; off < len; off += kPage) {
        const size_t n = std::min<size_t>(kPage, len - off);
        if (mem::ReadBytes(at + off, buf + off, n)) fn(at + off, static_cast<const uint8_t*>(buf + off), n, n);
    }
}

template <class T> void ScanFirst(const Job& job, ScanData& out) {
    Worker& wk = Wk();
    VBuf buf(kWindow + 16);
    if (!buf) {
        out.results.outOfMemory = true;
        return;
    }
    uint64_t total = 0;
    const std::vector<mem::Region> regions = CollectRegions(job, total);
    wk.total = total;
    wk.phase = 1;
    const Cmp<T> cmp(job);
    const size_t stride = job.stride;
    bool full = false;
    for (const mem::Region& r : regions) {
        if (full) break;
        const uintptr_t end = r.base + r.size;
        for (uintptr_t pos = r.base; pos < end && !full; pos += kWindow) {
            if (wk.cancel.load(std::memory_order_relaxed)) return;
            const size_t len = std::min<size_t>(kWindow, end - pos);
            const size_t overlap = std::min<size_t>(sizeof(T) - 1, end - pos - len);
            ForEachReadable(pos, len, overlap, buf.data(), [&](uintptr_t at, const uint8_t* d, size_t scanLen, size_t dataLen) {
                for (size_t off = 0; off < scanLen && off + sizeof(T) <= dataLen; off += stride) {
                    const T v = Load<T>(d + off);
                    if (cmp.Value(v) && !out.results.Push(at + off, ToRaw(v))) {
                        full = true;
                        return;
                    }
                }
            });
            wk.done.fetch_add(len, std::memory_order_relaxed);
        }
        ++out.regions;
        out.bytesScanned += r.size;
    }
}

void CaptureSnapshot(const Job& job, ScanData& out) {
    Worker& wk = Wk();
    uint64_t total = 0;
    const std::vector<mem::Region> regions = CollectRegions(job, total);
    wk.total = std::min<uint64_t>(total, kMaxSnapshotBytes);
    wk.phase = 1;
    Snapshot& snap = out.snap;
    for (const mem::Region& r : regions) {
        if (snap.bytes + r.size > kMaxSnapshotBytes) {
            snap.capped = true;
            continue;   // smaller regions may still fit
        }
        uint8_t* dst = snap.Alloc(r.size);
        if (!dst) {
            snap.capped = snap.outOfMemory = true;
            break;
        }
        for (size_t off = 0; off < r.size; off += kWindow) {
            if (wk.cancel.load(std::memory_order_relaxed)) return;
            const size_t len = std::min<size_t>(kWindow, r.size - off);
            if (!mem::ReadBytes(r.base + off, dst + off, len)) {
                for (size_t p = 0; p < len; p += kPage)   // unreadable pages stay zero
                    mem::ReadBytes(r.base + off + p, dst + off + p, std::min<size_t>(kPage, len - p));
            }
            wk.done.fetch_add(len, std::memory_order_relaxed);
        }
        snap.regions.push_back(SnapRegion{r.base, r.size, dst});
        snap.bytes += r.size;
        ++out.regions;
        out.bytesScanned += r.size;
    }
}

template <class T> void NextFromResults(const Job& job, const ResultSet& prev, ScanData& out) {
    Worker& wk = Wk();
    VBuf buf(kSmallWindow);
    if (!buf) {
        out.results.outOfMemory = true;
        return;
    }
    wk.total = prev.count;
    wk.phase = 1;
    const Cmp<T> cmp(job);
    uintptr_t wb = 0, badPage = ~uintptr_t(0);
    size_t wl = 0;
    for (size_t i = 0; i < prev.count; ++i) {
        if ((i & 0x3FFF) == 0) {
            if (wk.cancel.load(std::memory_order_relaxed)) return;
            wk.done.store(i, std::memory_order_relaxed);
        }
        const uintptr_t a = prev.Addr(i);
        if (!(wl != 0 && a >= wb && a + sizeof(T) <= wb + wl)) {
            if ((a & ~(kPage - 1)) == badPage) continue;
            wb = a;
            wl = 0;
            if (mem::ReadBytes(a, buf.data(), kSmallWindow)) {
                wl = kSmallWindow;
            } else {
                const size_t n = std::max<size_t>(kPage - (a & (kPage - 1)), sizeof(T));
                if (mem::ReadBytes(a, buf.data(), n)) {
                    wl = n;
                } else {
                    badPage = a & ~(kPage - 1);
                    continue;   // freed since the last scan
                }
            }
        }
        const T cur = Load<T>(buf.data() + (a - wb));
        if (cmp.Next(job.nmode, cur, FromRaw<T>(prev.Value(i))) && !out.results.Push(a, ToRaw(cur))) break;
    }
    wk.done.store(prev.count, std::memory_order_relaxed);
    out.bytesScanned = prev.count * sizeof(T);
}

template <class T> void NextFromSnapshot(const Job& job, const Snapshot& prev, ScanData& out) {
    Worker& wk = Wk();
    VBuf buf(kWindow + 16);
    if (!buf) {
        out.results.outOfMemory = true;
        return;
    }
    wk.total = prev.bytes;
    wk.phase = 1;
    const Cmp<T> cmp(job);
    const size_t stride = job.stride;
    bool full = false;
    for (const SnapRegion& r : prev.regions) {
        if (full) break;
        const uintptr_t end = r.base + r.size;
        for (uintptr_t pos = r.base; pos < end && !full; pos += kWindow) {
            if (wk.cancel.load(std::memory_order_relaxed)) return;
            const size_t len = std::min<size_t>(kWindow, end - pos);
            const size_t overlap = std::min<size_t>(sizeof(T) - 1, end - pos - len);
            ForEachReadable(pos, len, overlap, buf.data(), [&](uintptr_t at, const uint8_t* d, size_t scanLen, size_t dataLen) {
                const uint8_t* old = r.data + (at - r.base);
                for (size_t off = 0; off < scanLen && off + sizeof(T) <= dataLen; off += stride) {
                    const T cur = Load<T>(d + off);
                    if (cmp.Next(job.nmode, cur, Load<T>(old + off)) && !out.results.Push(at + off, ToRaw(cur))) {
                        full = true;
                        return;
                    }
                }
            });
            wk.done.fetch_add(len, std::memory_order_relaxed);
        }
        ++out.regions;
        out.bytesScanned += r.size;
    }
}

void RunJob(const Job* jobMem, const ScanData* prev) {
    Worker& wk = Wk();
    Job job;
    std::memcpy(&job, jobMem, sizeof(Job));
    std::unique_ptr<ScanData> out;
    std::string err;
    const double t0 = NowSeconds();
    try {
        out = std::make_unique<ScanData>();
        out->type = job.type;
        out->stride = job.stride;
        out->scanNo = job.scanNo;
        out->results.valSize = TypeSize(job.type);
        if (job.first && job.fmode == FirstMode::Unknown) {
            out->snapshot = true;
            CaptureSnapshot(job, *out);
        } else {
            WithType(job.type, [&]<class T>(T) {
                if (job.first) ScanFirst<T>(job, *out);
                else if (prev && prev->snapshot) NextFromSnapshot<T>(job, prev->snap, *out);
                else if (prev) NextFromResults<T>(job, prev->results, *out);
            });
        }
        out->seconds = NowSeconds() - t0;
    } catch (const std::exception& e) {
        err = e.what();
        out.reset();
    } catch (...) {
        err = "unexpected error";
        out.reset();
    }
    if (wk.cancel.load()) out.reset();
    {
        std::lock_guard lk(wk.mu);
        wk.output = std::move(out);
        wk.error = std::move(err);
    }
    wk.finished.store(true);
}

// ------------------------------------------------------------------ page state (UI thread)
struct WatchEntry {
    uint64_t  id = 0;
    char      desc[96] = {};
    VType     type = VType::I32;
    uintptr_t addr = 0;       // direct address (viaPtr == false)
    bool      viaPtr = false; // address = *(uint64_t*)ptrSlot + ptrOff
    uintptr_t ptrSlot = 0;
    uint64_t  ptrOff = 0;
    bool      frozen = false;
    uint64_t  frozenRaw = 0;
    bool      editing = false;
    char      edit[64] = {};
};

struct PtrCand {
    uintptr_t slot;
    uint64_t  off;
};

struct PageState {
    int    type = static_cast<int>(VType::I32);
    int    firstMode = static_cast<int>(FirstMode::Exact);
    int    nextMode = static_cast<int>(NextMode::Decreased);
    bool   aligned = true;
    double tol = 0.01;
    char   valA[64] = {}, valB[64] = {};

    std::unique_ptr<ScanData> cur;
    uint32_t scans = 0;
    size_t   selected = SIZE_MAX;
    bool     showRva = true;

    std::vector<WatchEntry> watch;
    uint64_t nextWatchId = 1;

    // static pointer finder
    bool                 ptrRequest = false;
    uintptr_t            ptrTarget = 0;
    VType                ptrType = VType::I32;
    std::string          ptrDesc;
    std::vector<PtrCand> ptrs;
    size_t               ptrTotal = 0;

    // add-address dialog
    bool addRequest = false;
    char addAddr[64] = {};
    int  addType = static_cast<int>(VType::I32);
};
PageState& St() {
    static PageState* s = new PageState;   // leaked: freed explicitly by scanner::Shutdown
    return *s;
}

bool Multiplayer() { return sync::CurrentRole() != sync::Role::Solo; }

uintptr_t ResolveWatch(const WatchEntry& e) {
    if (!e.viaPtr) return e.addr;
    const uint64_t base = mem::ReadOr<uint64_t>(e.ptrSlot, 0);
    return base ? static_cast<uintptr_t>(base + e.ptrOff) : 0;
}

void AddWatch(PageState& ps, uintptr_t addr, VType type, const char* desc) {
    if (ps.watch.size() >= kMaxWatch) {
        Toast(ToastKind::Warning, "The watch list is full (%zu entries)", kMaxWatch);
        return;
    }
    for (const WatchEntry& e : ps.watch)
        if (!e.viaPtr && e.addr == addr && e.type == type) {
            Toast(ToastKind::Info, "%s is already on the watch list", AddrText(addr, true).c_str());
            return;
        }
    WatchEntry e;
    e.id = ps.nextWatchId++;
    e.type = type;
    e.addr = addr;
    if (desc) std::snprintf(e.desc, sizeof(e.desc), "%s", desc);
    ps.watch.push_back(e);
    Toast(ToastKind::Success, "Added %s to the watch list", AddrText(addr, true).c_str());
}

void AddPointerWatch(PageState& ps, const PtrCand& c, VType type, const std::string& desc) {
    if (ps.watch.size() >= kMaxWatch) {
        Toast(ToastKind::Warning, "The watch list is full (%zu entries)", kMaxWatch);
        return;
    }
    WatchEntry e;
    e.id = ps.nextWatchId++;
    e.type = type;
    e.viaPtr = true;
    e.ptrSlot = c.slot;
    e.ptrOff = c.off;
    std::snprintf(e.desc, sizeof(e.desc), "%s", desc.c_str());
    ps.watch.push_back(e);
    Toast(ToastKind::Success, "Added pointer [%s] + 0x%llX", AddrText(c.slot, true).c_str(), static_cast<unsigned long long>(c.off));
}

// Scans the exe's .data for 8-byte values pointing into [target - kPtrSpan, target].
void FindStaticPointers(PageState& ps, uintptr_t target, VType type, const std::string& desc) {
    ps.ptrTarget = target;
    ps.ptrType = type;
    ps.ptrDesc = desc;
    ps.ptrs.clear();
    ps.ptrTotal = 0;
    ps.ptrRequest = true;
    const mem::Module& g = mem::Game();
    if (!g.dataBegin || g.dataEnd <= g.dataBegin || target == 0) return;
    const uintptr_t lo = target > kPtrSpan ? target - kPtrSpan : 0;
    std::vector<uint8_t> buf(kWindow);
    const uintptr_t begin = (g.dataBegin + 7) & ~uintptr_t(7);
    for (uintptr_t pos = begin; pos < g.dataEnd; pos += kWindow) {
        const size_t len = std::min<size_t>(kWindow, g.dataEnd - pos) & ~size_t(7);
        if (len == 0) break;
        ForEachReadable(pos, len, 0, buf.data(), [&](uintptr_t at, const uint8_t* d, size_t scanLen, size_t) {
            for (size_t off = 0; off + 8 <= scanLen; off += 8) {
                const uint64_t v = Load<uint64_t>(d + off);
                if (v < lo || v > target) continue;
                ++ps.ptrTotal;
                ps.ptrs.push_back(PtrCand{at + off, target - static_cast<uintptr_t>(v)});
            }
        });
    }
    std::sort(ps.ptrs.begin(), ps.ptrs.end(), [](const PtrCand& x, const PtrCand& y) {
        return x.off != y.off ? x.off < y.off : x.slot < y.slot;
    });
    if (ps.ptrs.size() > kMaxPtrShown) ps.ptrs.resize(kMaxPtrShown);
}

void StartScan(PageState& ps, bool first) {
    Worker& wk = Wk();
    if (wk.running.load()) return;
    if (!first && !ps.cur) return;
    if (wk.thread.joinable()) wk.thread.join();

    Job job;
    job.first = first;
    job.type = first ? static_cast<VType>(ps.type) : ps.cur->type;
    job.stride = first ? (ps.aligned ? TypeSize(job.type) : 1) : ps.cur->stride;
    job.fmode = static_cast<FirstMode>(ps.firstMode);
    job.nmode = static_cast<NextMode>(ps.nextMode);
    job.tol = IsFloat(job.type) ? std::max(0.0, ps.tol) : 0.0;
    job.scanNo = first ? 1 : ps.cur->scanNo + 1;
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    job.uiStackLo = static_cast<uintptr_t>(lo);
    job.uiStackHi = static_cast<uintptr_t>(hi);

    const bool range = first ? job.fmode == FirstMode::Range : job.nmode == NextMode::Range;
    const bool needsValue = first ? job.fmode != FirstMode::Unknown : (job.nmode == NextMode::Exact || range);
    if (needsValue) {
        if (!ParseValue(job.type, ps.valA, job.a)) {
            Toast(ToastKind::Warning, "Enter a valid %s value%s", TypeName(job.type), range ? " for From" : "");
            return;
        }
        if (range) {
            if (!ParseValue(job.type, ps.valB, job.b)) {
                Toast(ToastKind::Warning, "Enter a valid %s value for To", TypeName(job.type));
                return;
            }
            if (AsDouble(job.type, job.a) > AsDouble(job.type, job.b)) std::swap(job.a, job.b);
        }
    }

    static_assert(std::is_trivially_copyable_v<Job>);
    if (!wk.jobMem) wk.jobMem = VBuf(sizeof(Job));
    if (!wk.jobMem) {
        Toast(ToastKind::Error, "Out of memory");
        return;
    }
    std::memcpy(wk.jobMem.data(), &job, sizeof(Job));
    const Job* jobPtr = reinterpret_cast<const Job*>(wk.jobMem.data());

    wk.cancel = false;
    wk.finished = false;
    wk.done = 0;
    wk.total = 0;
    wk.phase = 0;
    wk.running = true;
    const ScanData* prev = first ? nullptr : ps.cur.get();
    try {
        wk.thread = std::thread(RunJob, jobPtr, prev);
    } catch (...) {
        wk.running = false;
        Toast(ToastKind::Error, "Could not start the scan thread");
    }
}

void ResetScan(PageState& ps) {
    if (Wk().running.load()) return;
    ps.cur.reset();
    ps.selected = SIZE_MAX;
}

// ------------------------------------------------------------------ small widgets (kit based)
// Body-size muted paragraph that wraps at the card edge.
void Paragraph(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// Single-line text input in the mono font, ControlH tall like every other control. Width comes
// from SetNextItemWidth / the form value column. alignRight: numbers sit on the right edge like the
// kit's InputNumber (while typing the text is left-aligned so the caret behaves normally).
bool InputMono(const char* id, const char* hint, char* buf, size_t size, ImGuiInputTextFlags flags = 0, bool alignRight = false,
               ImVec4 color = ImVec4(0, 0, 0, 0), const char* display = nullptr) {
    ImGui::PushFont(theme::F().mono);
    const float fy = std::max(0.0f, std::floor((w::ControlH() - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, fy));
    const float width = ImGui::CalcItemWidth();
    const ImGuiID gid = ImGui::GetID(id);
    const bool drawRight = alignRight && buf[0] != '\0' && ImGui::GetActiveID() != gid;
    const ImVec4 textColor = color.w > 0.0f ? color : theme::Text();
    ImGui::PushStyleColor(ImGuiCol_Text, drawRight ? ImVec4(0, 0, 0, 0) : textColor);
    ImGui::SetNextItemWidth(width);
    const bool r = ImGui::InputTextWithHint(id, hint, buf, size, flags);
    ImGui::PopStyleColor();
    if (drawRight) {
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float padX = ImGui::GetStyle().FramePadding.x;
        ImFont* f = ImGui::GetFont();
        const float px = ImGui::GetFontSize();
        const char* shown = display ? display : buf;   // display: shorter text shown while not typing
        const float tw = f->CalcTextSizeA(px, FLT_MAX, 0.0f, shown).x;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(ImVec2(mn.x + 1.0f, mn.y), ImVec2(mx.x - 1.0f, mx.y), true);
        dl->AddText(f, px, ImVec2(std::max(mn.x + padX, mx.x - padX - tw), mn.y + fy), Col(textColor), shown);
        dl->PopClipRect();
    }
    ImGui::PopStyleVar();
    ImGui::PopFont();
    return r;
}

// ControlH square button with a kit icon.
bool IconButton(const char* id, w::Icon icon, const char* tip) {
    const float sz = w::ControlH();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(sz, sz));
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddRectFilled(p, ImVec2(p.x + sz, p.y + sz), Col(theme::Surface2()), w::Radius());
    w::DrawIcon(dl, icon, ImVec2(std::round(p.x + sz * 0.5f), std::round(p.y + sz * 0.5f)), Col(hov ? theme::Text() : theme::TextMuted()));
    if (hov && tip) ImGui::SetTooltip("%s", tip);
    return pressed;
}

// Segmented control filling the form value column, or a combo when the options do not fit.
void ModeChoice(const char* id, const char* const* labels, int n, int* value) {
    const float valueW = ImGui::CalcItemWidth();
    float natural = 0.0f;
    for (int i = 0; i < n; ++i) natural += w::ButtonW(labels[i]);
    ImGui::SetNextItemWidth(valueW);
    if (natural <= valueW) w::Segmented(id, value, labels, n, true);
    else w::Combo(id, value, labels, n);
}

// Numbered list: accent number, then the step text wrapped at the card edge with a hanging indent.
void NumberedSteps(const char* const* steps, int n) {
    const float x0 = ImGui::GetCursorPosX();
    const float indent = w::Px(w::tok::kSpace6);
    for (int i = 0; i < n; ++i) {
        ImGui::SetCursorPosX(x0);
        ImGui::PushStyleColor(ImGuiCol_Text, theme::Accent());
        ImGui::Text("%d", i + 1);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorPosX(x0 + indent);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(steps[i]);
        ImGui::PopTextWrapPos();
    }
}

std::string ScanHint(const ScanData& d) {
    char hint[160];
    if (d.snapshot)
        std::snprintf(hint, sizeof(hint), "Scan %u, %s, snapshot of %s", d.scanNo, TypeName(d.type), FormatBytes(d.snap.bytes).c_str());
    else
        std::snprintf(hint, sizeof(hint), "Scan %u, %s, %s result%s", d.scanNo, TypeName(d.type), Count(d.results.count).c_str(),
                      d.results.count == 1 ? "" : "s");
    return hint;
}

// ------------------------------------------------------------------ sections
void DrawProgress() {
    Worker& wk = Wk();
    const uint64_t done = wk.done.load(), total = wk.total.load();
    const float frac = total ? static_cast<float>(static_cast<double>(std::min(done, total)) / static_cast<double>(total)) : 0.0f;
    char line[160];
    const PageState& ps = St();
    const std::string pct = w::Percent(frac);
    if (wk.phase.load() == 0 || total == 0) {
        std::snprintf(line, sizeof(line), "Preparing");
    } else if (ps.cur && !ps.cur->snapshot) {
        std::snprintf(line, sizeof(line), "Checked %s of %s results (%s)", Count(done).c_str(), Count(total).c_str(), pct.c_str());
    } else {
        std::snprintf(line, sizeof(line), "Scanned %s of %s (%s)", FormatBytes(done).c_str(), FormatBytes(total).c_str(), pct.c_str());
    }
    ImGui::SetNextItemWidth(std::max(w::Px(96), ImGui::GetContentRegionAvail().x - w::ButtonW("Cancel") - w::Gap()));
    w::ProgressBar(wk.phase.load() == 0 ? 0.0f : frac, line);
    ImGui::SameLine(0.0f, w::Gap());
    if (w::SecondaryButton("Cancel")) wk.cancel = true;
}

void DrawScanCard(PageState& ps) {
    Worker& wk = Wk();
    const bool running = wk.running.load();
    const bool have = ps.cur != nullptr;

    w::BeginCard("##scan");
    if (have) w::CardHeader("Next scan", ScanHint(*ps.cur).c_str());
    else w::CardHeader("First scan", "Searches all writable memory of the game");

    const VType type = have ? ps.cur->type : static_cast<VType>(ps.type);
    const bool range = have ? ps.nextMode == static_cast<int>(NextMode::Range) : ps.firstMode == static_cast<int>(FirstMode::Range);
    const bool needsValue = have ? (ps.nextMode == static_cast<int>(NextMode::Exact) || range)
                                 : ps.firstMode != static_cast<int>(FirstMode::Unknown);
    bool enter = false;

    ImGui::BeginDisabled(running);
    w::BeginForm("##scanform", 0.0f, std::min(w::LabelW(), std::floor(ImGui::GetContentRegionAvail().x * 0.35f)));
    w::FormRow("Value type", have ? "Start a new scan to change the value type." : nullptr);
    ImGui::BeginDisabled(have);
    int typeIdx = have ? static_cast<int>(ps.cur->type) : ps.type;
    if (w::Combo("##type", &typeIdx, kTypeNames, kTypeCount) && !have) ps.type = typeIdx;
    ImGui::EndDisabled();
    if (have) {
        w::FormRow("Compare with", "How each remaining address is checked against its value at the previous scan.");
        ModeChoice("##next", kNextNames, IM_ARRAYSIZE(kNextNames), &ps.nextMode);
    } else {
        w::FormRow("Scan type", "Use Unknown initial value when the game only shows a rounded figure.");
        ModeChoice("##first", kFirstNames, IM_ARRAYSIZE(kFirstNames), &ps.firstMode);
    }
    if (needsValue) {
        const char* hint = IsFloat(type) ? "1500.5 or 2.5M" : "1500, 2.5M or 0x5DC";
        w::FormRow(range ? "From" : "Value");
        enter |= InputMono("##a", hint, ps.valA, sizeof(ps.valA), ImGuiInputTextFlags_EnterReturnsTrue, true);
        if (range) {
            w::FormRow("To");
            enter |= InputMono("##b", hint, ps.valB, sizeof(ps.valB), ImGuiInputTextFlags_EnterReturnsTrue, true);
        }
    }
    if (IsFloat(type)) {
        w::FormRow("Tolerance", "Floating point values are rarely exact. Values within this distance count as equal, and "
                                "Increased, Decreased and Changed ignore smaller movements. Use 0 for an exact match.");
        w::InputNumber("##tol", &ps.tol, 4, 0.0, 1e12);
    }
    if (!have) {
        w::FormRow("Alignment", "Only checks addresses that are a multiple of the value size. Much faster, and the game stores "
                                "almost every value aligned. Turn off to also find values inside packed structures.");
        w::Toggle("Only aligned addresses", &ps.aligned);
    }
    w::EndForm();

    if (!needsValue) {
        const char* text = nullptr;
        if (!have) {
            text = "Captures a snapshot of up to 1 GB of writable memory. Change the value in game, then compare with "
                   "Increased, Decreased or Changed.";
        } else {
            switch (static_cast<NextMode>(ps.nextMode)) {
            case NextMode::Changed: text = "Keeps addresses whose value changed since the last scan."; break;
            case NextMode::Unchanged: text = "Keeps addresses whose value stayed the same since the last scan."; break;
            case NextMode::Increased: text = "Keeps addresses whose value went up since the last scan."; break;
            case NextMode::Decreased: text = "Keeps addresses whose value went down since the last scan."; break;
            default: break;
            }
        }
        if (text) {
            w::VSpace(w::GapSm());
            Paragraph(text);
        }
    }
    ImGui::EndDisabled();

    // Actions or progress
    w::VSpace(w::Gap());
    if (running) {
        DrawProgress();
    } else {
        const bool noResults = have && !ps.cur->snapshot && ps.cur->results.count == 0;
        if (!have) {
            if (w::PrimaryButton("First scan") || enter) StartScan(ps, true);
        } else {
            w::BeginButtonRow(2);
            ImGui::BeginDisabled(noResults);
            if (w::RowButton("Next scan", w::ButtonKind::Primary) || (enter && !noResults)) StartScan(ps, false);
            ImGui::EndDisabled();
            if (w::RowButton("New scan")) ResetScan(ps);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Discard the results and start over");
            w::EndButtonRow();
        }
        if (have && ps.cur->seconds > 0.0) {
            char t[64];
            std::snprintf(t, sizeof(t), "Last scan took %s s", w::Fixed(ps.cur->seconds, 2).c_str());
            const float tw = ImGui::CalcTextSize(t).x;
            if (ImGui::GetItemRectMax().x + w::Gap() + tw <= ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) {
                ImGui::SameLine(0.0f, w::Gap());
                ImGui::AlignTextToFramePadding();
                w::Muted(t);
            }
        }
    }
    w::EndCard();
}

void ResultContextMenu(PageState& ps, const ScanData& d, size_t idx, uintptr_t a) {
    if (!ImGui::BeginPopupContextItem("##ctx")) return;
    ps.selected = idx;
    if (ImGui::MenuItem("Add to watch list")) AddWatch(ps, a, d.type, nullptr);
    if (ImGui::MenuItem("Copy address")) {
        ImGui::SetClipboardText(AddrText(a, ps.showRva).c_str());
        Toast(ToastKind::Info, "Address copied");
    }
    if (ImGui::MenuItem("Find static pointers")) FindStaticPointers(ps, a, d.type, std::string());
    ImGui::EndPopup();
}

void DrawResults(PageState& ps) {
    const ScanData& d = *ps.cur;
    w::BeginCard("##results");
    if (d.snapshot) {
        w::CardHeader("Snapshot ready", TypeName(d.type));
        if (w::BeginColumns("##snapstats", 3)) {
            w::NextColumn();
            w::Stat("Memory captured", FormatBytes(d.snap.bytes).c_str(), d.snap.capped ? "1 GB limit reached" : "all writable memory",
                    d.snap.capped ? theme::Warn() : ImVec4(0, 0, 0, 0));
            w::NextColumn();
            w::Stat("Regions", Count(d.regions).c_str(), "memory blocks read");
            w::NextColumn();
            w::Stat("Candidates", Count(d.snap.bytes / std::max<size_t>(1, d.stride)).c_str(), "addresses to compare");
            w::EndColumns();
        }
        w::VSpace(w::Gap());
        Paragraph("Now change the value in game (spend money, lose a unit, wait a turn), then run Next scan with Increased, "
                  "Decreased or Changed. Repeat until only a few addresses are left.");
        if (d.snap.outOfMemory) {
            w::VSpace(w::GapSm());
            w::Badge("Out of memory", theme::Bad());
            w::SameRow();
            w::Muted("Part of the game's memory could not be captured.");
        }
        w::EndCard();
        return;
    }

    char hint[96];
    std::snprintf(hint, sizeof(hint), "%s, live values", TypeName(d.type));
    w::BeginCardHeader("Results", hint);
    if (d.results.capped) w::Badge(d.results.outOfMemory ? "Out of memory" : "Capped", theme::Warn());
    w::EndCardHeader();
    if (d.results.count == 0) {
        w::EmptyState("No matches", "Nothing matched this scan. Click New scan and try another value type, the Unknown "
                                    "initial value scan, or a larger float tolerance.");
        w::EndCard();
        return;
    }
    if (d.results.capped) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Only the first %s matches were kept. A more specific first scan covers all memory.",
                      Count(d.results.count).c_str());
        Paragraph(msg);
        w::VSpace(w::GapSm());
    }

    const size_t shown = std::min(d.results.count, kMaxShown);
    const float rowH = w::Px(28);   // kit dense row height (header row is the same)
    const float tableH = std::min(rowH * static_cast<float>(shown + 1) + 2.0f, w::Px(320));
    if (w::BeginTable("##res", 3, ImGuiTableFlags_Resizable, tableH, true)) {
        w::TableColumn("Address", -1.3f);
        w::TableColumn("Value", -1.0f, w::Align::Right);
        w::TableColumn("At last scan", -1.0f, w::Align::Right);
        w::TableHeaders();
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(shown));
        while (clip.Step()) {
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                const size_t idx = static_cast<size_t>(i);
                const uintptr_t a = d.results.Addr(idx);
                const uint64_t prev = d.results.Value(idx);
                uint64_t curv = 0;
                const bool ok = ReadValue(a, d.type, curv);
                const bool isStatic = InExe(a);
                w::TableRow();
                ImGui::TableNextColumn();
                ImGui::PushID(i);
                const ImVec2 cp = ImGui::GetCursorPos();
                if (ImGui::Selectable("##r", ps.selected == idx,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap |
                                          ImGuiSelectableFlags_AllowDoubleClick,
                                      ImVec2(0.0f, ImGui::GetTextLineHeight())))
                    ps.selected = idx;
                if (ImGui::IsItemHovered()) {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        AddWatch(ps, a, d.type, nullptr);
                    } else if (ImGui::BeginItemTooltip()) {
                        ImGui::PushFont(theme::F().mono);
                        ImGui::TextUnformatted(w::Hex(a).c_str());
                        ImGui::PopFont();
                        if (isStatic) w::Muted("Static: inside SupremeRuler2030.exe, same address every launch of this build");
                        w::Muted("Double-click to add to the watch list, right-click for more");
                        ImGui::EndTooltip();
                    }
                }
                ResultContextMenu(ps, d, idx, a);
                ImGui::SetCursorPos(cp);
                w::CellMono(AddrText(a, ps.showRva).c_str(), isStatic ? theme::Good() : theme::Text());
                ImGui::PopID();

                ImGui::TableNextColumn();
                const bool changed = ok && curv != prev;
                w::CellMono(ok ? DisplayValue(d.type, curv).c_str() : "n/a",
                            !ok ? theme::TextMuted() : changed ? theme::Warn() : theme::Text());
                ImGui::TableNextColumn();
                w::CellMono(DisplayValue(d.type, prev).c_str(), theme::TextMuted());
            }
        }
        w::EndTable();
    }

    // Footer: selection actions + truncation note.
    w::VSpace(w::Gap());
    const bool hasSel = ps.selected < d.results.count;
    ImGui::BeginDisabled(!hasSel);
    w::BeginButtonRow(2);
    if (w::RowButton("Add to watch list") && hasSel) AddWatch(ps, d.results.Addr(ps.selected), d.type, nullptr);
    if (w::RowButton("Find static pointers") && hasSel) FindStaticPointers(ps, d.results.Addr(ps.selected), d.type, std::string());
    w::EndButtonRow();
    ImGui::EndDisabled();
    if (d.results.count > shown) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Showing the first %s of %s. Next scan narrows them down.", Count(shown).c_str(),
                      Count(d.results.count).c_str());
        w::VSpace(w::GapSm());
        Paragraph(msg);
    }
    w::EndCard();
}

// Changes a watch entry's type; a frozen entry re-captures its value in the new type.
void SetWatchType(WatchEntry& e, VType type, uintptr_t a) {
    e.type = type;
    if (e.frozen) {
        uint64_t now = 0;
        if (ReadValue(a, e.type, now)) e.frozenRaw = now;
        else e.frozen = false;
    }
}

// narrow: the type column and the remove button move into the row's menu so the other columns keep room.
void DrawWatchRow(PageState& ps, WatchEntry& e, bool mp, bool narrow, int& removeIdx, int row) {
    const uintptr_t a = ResolveWatch(e);
    uint64_t raw = 0;
    const bool readable = ReadValue(a, e.type, raw);

    w::TableRow();
    ImGui::PushID(static_cast<int>(e.id));

    // Freeze (centred in its column)
    ImGui::TableNextColumn();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, std::floor((ImGui::GetContentRegionAvail().x - w::ToggleW("##freeze")) * 0.5f)));
    ImGui::BeginDisabled(mp || (!readable && !e.frozen));   // a frozen entry can always be unfrozen
    if (w::Toggle("##freeze", &e.frozen) && e.frozen) e.frozenRaw = raw;
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (mp) ImGui::SetTooltip("Freezing is off in multiplayer: a frozen value differs between PCs and desyncs the game.");
        else if (!readable) ImGui::SetTooltip("The address is not readable right now");
        else ImGui::SetTooltip("Write this value back every frame, even while the menu is hidden (single player only)");
    }

    // Description
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##desc", "Add a description", e.desc, sizeof(e.desc));

    // Address
    ImGui::TableNextColumn();
    char addr[96];
    if (e.viaPtr)
        std::snprintf(addr, sizeof(addr), "[%s] + 0x%llX", AddrText(e.ptrSlot, ps.showRva).c_str(), static_cast<unsigned long long>(e.ptrOff));
    else
        std::snprintf(addr, sizeof(addr), "%s", AddrText(e.addr, ps.showRva).c_str());
    w::CellMono(addr, !e.viaPtr && InExe(e.addr) ? theme::Good() : theme::Text());
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushFont(theme::F().mono);
        ImGui::TextUnformatted(a ? w::Hex(a).c_str() : "null pointer");
        ImGui::PopFont();
        if (e.viaPtr) w::Muted("Pointer path: reads the static pointer, then adds the offset. Survives game restarts.");
        else if (InExe(e.addr)) w::Muted("Static address inside SupremeRuler2030.exe");
        else w::Muted("Heap address: changes when the game restarts. Find static pointers for a stable path.");
        ImGui::EndTooltip();
    }

    // Type
    if (!narrow) {
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-FLT_MIN);
        int t = static_cast<int>(e.type);
        if (w::Combo("##type", &t, kTypeNames, kTypeCount)) SetWatchType(e, static_cast<VType>(t), a);
    }

    // Value
    ImGui::TableNextColumn();
    if (!e.editing) std::snprintf(e.edit, sizeof(e.edit), "%s", readable ? DisplayValue(e.type, raw).c_str() : "n/a");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGuiInputTextFlags vf = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll;
    if (mp || !readable) vf |= ImGuiInputTextFlags_ReadOnly;
    // Too long for the column (narrow window, big doubles): show 10.76B until the field is clicked.
    std::string compact;
    if (readable && !e.editing) {
        ImGui::PushFont(theme::F().mono);
        const float need = ImGui::CalcTextSize(e.edit).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::PopFont();
        if (need > ImGui::GetContentRegionAvail().x) compact = CompactValue(e.type, raw);
    }
    const bool enter = InputMono("##val", "", e.edit, sizeof(e.edit), vf, true,
                                 e.frozen ? theme::Info() : readable ? theme::Text() : theme::TextMuted(),
                                 compact.empty() ? nullptr : compact.c_str());
    if (ImGui::IsItemActivated()) e.editing = true;
    if (ImGui::IsItemDeactivated()) e.editing = false;
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) {
        if (mp) ImGui::SetTooltip("Read-only in multiplayer: direct memory writes bypass the sync engine and desync the game.");
        else if (readable && !compact.empty())
            ImGui::SetTooltip("%s\nType a new value and press Enter to write it%s", e.edit, e.frozen ? " (frozen)" : "");
        else if (readable) ImGui::SetTooltip("Type a new value and press Enter to write it%s", e.frozen ? " (frozen)" : "");
    }
    if (enter && !mp && readable) {
        uint64_t nv = 0;
        if (!ParseValue(e.type, e.edit, nv)) {
            Toast(ToastKind::Warning, "Not a valid %s value", TypeName(e.type));
        } else if (!WriteValue(a, e.type, nv)) {
            Toast(ToastKind::Error, "Could not write to %s", AddrText(a, true).c_str());
        } else {
            if (e.frozen) e.frozenRaw = nv;
            SC_INFO("ui", "scanner: wrote %s = %s", AddrText(a, true).c_str(), FormatValue(e.type, nv).c_str());
        }
        e.editing = false;
    }

    // Actions
    ImGui::TableNextColumn();
    if (IconButton("##morebtn", w::Icon::ChevronDown, "More actions")) ImGui::OpenPopup("##more");
    if (ImGui::BeginPopup("##more")) {
        if (ImGui::MenuItem("Find static pointers", nullptr, false, a != 0)) FindStaticPointers(ps, a, e.type, e.desc);
        if (ImGui::MenuItem("Copy address", nullptr, false, a != 0)) {
            ImGui::SetClipboardText(AddrText(a, ps.showRva).c_str());
            Toast(ToastKind::Info, "Address copied");
        }
        if (ImGui::MenuItem("Copy value", nullptr, false, readable)) ImGui::SetClipboardText(FormatValue(e.type, raw).c_str());
        if (narrow && ImGui::BeginMenu("Value type")) {
            for (int t = 0; t < kTypeCount; ++t)
                if (ImGui::MenuItem(kTypeNames[t], nullptr, static_cast<int>(e.type) == t)) SetWatchType(e, static_cast<VType>(t), a);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Remove")) removeIdx = row;
        ImGui::EndPopup();
    }
    if (!narrow) {
        ImGui::SameLine(0.0f, 0.0f);
        if (IconButton("##remove", w::Icon::Close, "Remove from the watch list")) removeIdx = row;
    }
    ImGui::PopID();
}

void DrawWatch(PageState& ps) {
    const bool mp = Multiplayer();
    w::BeginCard("##watch");
    // The hint is dropped when the title row would be too crowded for the right-hand controls.
    const bool roomy = ImGui::GetContentRegionAvail().x >= w::Px(640);
    w::BeginCardHeader("Watch list", roomy ? "Live values, refreshed every frame" : nullptr);
    w::CardHeaderRight();
    w::Toggle("Show as exe+RVA", &ps.showRva);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Show addresses inside SupremeRuler2030.exe relative to the module base. These are static: they "
                          "stay the same every time this game build starts.");
    ImGui::SameLine(0.0f, w::Gap());
    if (w::SecondaryButton("Add address")) {
        ps.addRequest = true;
        ps.addAddr[0] = '\0';
    }
    w::EndCardHeader();

    if (mp) {
        w::IconInline(w::Icon::Info, theme::Info());
        w::SameRow();
        Paragraph("Writing and freezing are off while a sync session is active. Use the game pages for synced edits.");
        w::VSpace(w::Gap());
    }

    if (ps.watch.empty()) {
        w::EmptyState("No watched addresses", "Double-click a scan result, or add an address by hand.");
        w::EndCard();
        return;
    }

    int removeIdx = -1;
    const bool narrow = ImGui::GetContentRegionAvail().x < w::Px(680);
    if (w::BeginTable(narrow ? "##watchtbl_narrow" : "##watchtbl", narrow ? 5 : 6)) {
        w::TableColumn("Freeze", w::Px(64), w::Align::Center);
        // Narrow: the address and value keep their full width, the description gives way.
        w::TableColumn("Description", narrow ? -0.8f : -1.0f);
        w::TableColumn("Address", -1.2f);
        if (!narrow) w::TableColumn("Type", w::Px(112));
        w::TableColumn("Value", -1.2f);
        w::TableColumn("##actions", w::ControlH() * (narrow ? 1.0f : 2.0f) + w::Px(w::tok::kSpace2) * 2.0f);
        w::TableHeaders();
        for (size_t i = 0; i < ps.watch.size(); ++i) DrawWatchRow(ps, ps.watch[i], mp, narrow, removeIdx, static_cast<int>(i));
        w::EndTable();
    }
    if (removeIdx >= 0 && static_cast<size_t>(removeIdx) < ps.watch.size()) ps.watch.erase(ps.watch.begin() + removeIdx);

    w::VSpace(w::Gap());
    w::BeginButtonRow(2);
    if (w::RowButton("Unfreeze all"))
        for (WatchEntry& e : ps.watch) e.frozen = false;
    if (w::RowButton("Copy list")) {
        std::string out;
        for (const WatchEntry& e : ps.watch) {
            char line[256];
            if (e.viaPtr)
                std::snprintf(line, sizeof(line), "%s\t[%s] + 0x%llX\t%s\n", e.desc, AddrText(e.ptrSlot, true).c_str(),
                              static_cast<unsigned long long>(e.ptrOff), TypeName(e.type));
            else
                std::snprintf(line, sizeof(line), "%s\t%s\t%s\n", e.desc, AddrText(e.addr, true).c_str(), TypeName(e.type));
            out += line;
        }
        ImGui::SetClipboardText(out.c_str());
        Toast(ToastKind::Info, "Watch list copied");
    }
    w::EndButtonRow();
    w::EndCard();
}

void DrawHowTo() {
    w::BeginCard("##howto");
    w::CardHeader("How to find a value", "Example: your treasury");
    static const char* kSteps[] = {
        "Pick a value type (try Double first for money, Int32 for counts) and scan for the exact amount the game shows. "
        "If it only shows a rounded figure like $1.25B, use Unknown initial value instead.",
        "Spend or earn some money in game, then run Next scan with Decreased or Increased, or Exact value with the new amount.",
        "Repeat until only a few results are left. Double-click one to add it to the watch list, then change its value "
        "there to confirm it is the right one.",
        "Heap addresses move every time the game starts. Use Find static pointers to get a stable exe+RVA path, then turn "
        "the code that uses it into a signature on the Offsets page.",
    };
    NumberedSteps(kSteps, IM_ARRAYSIZE(kSteps));
    w::VSpace(w::Gap());
    w::Caption("Writes and freezes here go straight to memory on this PC only, so they are limited to single player. In "
               "multiplayer use the game pages: their edits are applied on every PC at the same moment.");
    w::EndCard();
}

// Right-aligned [Cancel] [primary] pair; returns 1 for primary, -1 for cancel, 0 otherwise.
int DialogButtons(const char* primary, bool primaryEnabled) {
    w::VSpace(w::Px(w::tok::kSpace6));
    int r = 0;
    w::BeginButtonRow(2, false, true);
    if (w::RowButton("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) r = -1;
    ImGui::BeginDisabled(!primaryEnabled);
    if (w::RowButton(primary, w::ButtonKind::Primary)) r = 1;
    ImGui::EndDisabled();
    w::EndButtonRow();
    return r;
}

void DrawAddDialog(PageState& ps) {
    if (ps.addRequest) {
        ImGui::OpenPopup("##addaddr");
        ps.addRequest = false;
    }
    if (!w::BeginDialog("##addaddr", "Add address", w::Px(480))) return;
    w::DialogText("Absolute (0x7FF6A1B2C3D4) or relative to the game (exe+0x1A2B30). Numbers are hexadecimal.");
    w::VSpace(w::Gap());
    const float labelW = w::Px(112);
    const float x0 = ImGui::GetCursorPosX();
    w::BeginForm("##addform", 0.0f, labelW);
    w::FormRow("Address");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = InputMono("##a", "exe+0x1A2B30", ps.addAddr, sizeof(ps.addAddr), ImGuiInputTextFlags_EnterReturnsTrue);
    uintptr_t a = 0;
    const bool valid = ParseAddress(ps.addAddr, a);
    if (ps.addAddr[0] != '\0') {
        ImGui::SetCursorPosX(x0 + labelW);
        ImGui::PushFont(theme::F().small);
        if (!valid) {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::Bad());
            ImGui::TextUnformatted("Not an address");
            ImGui::PopStyleColor();
        } else if (!mem::IsReadable(a, 1)) {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::Warn());
            ImGui::Text("%s is not readable right now", w::Hex(a).c_str());
            ImGui::PopStyleColor();
        } else {
            w::Muted(("Resolves to " + w::Hex(a)).c_str());
        }
        ImGui::PopFont();
    }
    w::FormRow("Value type");
    w::Combo("##t", &ps.addType, kTypeNames, kTypeCount);
    w::EndForm();
    const int r = DialogButtons("Add", valid);
    if ((r == 1 || enter) && valid) {
        AddWatch(ps, a, static_cast<VType>(ps.addType), nullptr);
        ImGui::CloseCurrentPopup();
    } else if (enter && !valid) {
        Toast(ToastKind::Warning, "Enter an address like exe+0x1A2B30 or 0x7FF6A1B2C3D4");
    } else if (r == -1) {
        ImGui::CloseCurrentPopup();
    }
    w::EndDialog();
}

void DrawPointerDialog(PageState& ps) {
    if (ps.ptrRequest) {
        ImGui::OpenPopup("##ptrs");
        ps.ptrRequest = false;
    }
    if (!w::BeginDialog("##ptrs", "Static pointers", w::Px(640))) return;
    char sub[256];
    std::snprintf(sub, sizeof(sub),
                  "Pointers in the game's .data section that point at most 0x%llX bytes before %s. Each one survives a game "
                  "restart, but not a game patch.",
                  static_cast<unsigned long long>(kPtrSpan), AddrText(ps.ptrTarget, true).c_str());
    w::DialogText(sub);
    w::VSpace(w::Gap());

    const mem::Module& g = mem::Game();
    if (!g.dataBegin || g.dataEnd <= g.dataBegin) {
        w::EmptyState("No .data section", "The game module's .data section could not be located.");
    } else if (ps.ptrs.empty()) {
        w::EmptyState("No static pointer found",
                      "The value probably lives deeper in a structure that is only reachable through several pointers. "
                      "Look for the code that reads it with a debugger and build a signature instead.");
    } else {
        const float rowH = w::ControlH() + w::Px(w::tok::kSpace2);   // kit row height for tables with controls
        const float h = std::min(w::Px(320), rowH * static_cast<float>(ps.ptrs.size() + 1) + 2.0f);
        if (w::BeginTable("##ptrtbl", 4, 0, h)) {
            w::TableColumn("Pointer", -1.4f);
            w::TableColumn("Offset", -0.8f, w::Align::Right);
            w::TableColumn("Value now", -1.0f, w::Align::Right);
            w::TableColumn("##actions", w::ButtonW("Add") + w::GapSm() + w::ButtonW("Copy") + w::Px(w::tok::kSpace2) * 2.0f);
            w::TableHeaders();
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(ps.ptrs.size()));
            while (clip.Step()) {
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                    const PtrCand& c = ps.ptrs[static_cast<size_t>(i)];
                    w::TableRow();
                    ImGui::PushID(i);
                    ImGui::TableNextColumn();
                    w::CellMono(AddrText(c.slot, true).c_str());
                    ImGui::TableNextColumn();
                    char off[32];
                    std::snprintf(off, sizeof(off), "+0x%llX", static_cast<unsigned long long>(c.off));
                    w::CellMono(off, theme::TextMuted());
                    ImGui::TableNextColumn();
                    const uint64_t base = mem::ReadOr<uint64_t>(c.slot, 0);
                    uint64_t raw = 0;
                    const bool ok = base && ReadValue(static_cast<uintptr_t>(base + c.off), ps.ptrType, raw);
                    w::CellMono(ok ? DisplayValue(ps.ptrType, raw).c_str() : "n/a", ok ? theme::Text() : theme::TextMuted());
                    ImGui::TableNextColumn();
                    if (w::SecondaryButton("Add")) {
                        std::string desc = ps.ptrDesc;
                        if (desc.empty()) {
                            char d[96];
                            std::snprintf(d, sizeof(d), "Pointer to %s", AddrText(ps.ptrTarget, true).c_str());
                            desc = d;
                        }
                        AddPointerWatch(ps, c, ps.ptrType, desc);
                    }
                    w::SameRow();
                    if (w::Button("Copy", w::ButtonKind::Ghost)) {
                        char t[96];
                        std::snprintf(t, sizeof(t), "[%s] + 0x%llX", AddrText(c.slot, true).c_str(), static_cast<unsigned long long>(c.off));
                        ImGui::SetClipboardText(t);
                        Toast(ToastKind::Info, "Pointer copied");
                    }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy as [exe+RVA] + offset");
                    ImGui::PopID();
                }
            }
            w::EndTable();
        }
        w::VSpace(w::GapSm());
        if (ps.ptrTotal > ps.ptrs.size()) {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "Showing the %s closest of %s candidates.", Count(ps.ptrs.size()).c_str(),
                          Count(ps.ptrTotal).c_str());
            w::Caption(msg);
        }
        w::Caption("Smaller offsets are usually better. Values that track the original address after a game restart confirm the pointer.");
    }
    w::VSpace(w::Px(w::tok::kSpace6));
    w::BeginButtonRow(1, false, true);
    if (w::RowButton("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ps.ptrs.clear();
        ImGui::CloseCurrentPopup();
    }
    w::EndButtonRow();
    w::EndDialog();
}

void DrawScanner() {
    PageState& ps = St();
    DrawScanCard(ps);
    w::CardGap();
    if (ps.cur) {
        DrawResults(ps);
        w::CardGap();
        DrawWatch(ps);
        w::CardGap();
        DrawHowTo();
    } else {
        DrawHowTo();   // first thing a new user needs
        w::CardGap();
        DrawWatch(ps);
    }
    DrawAddDialog(ps);
    DrawPointerDialog(ps);
}


} // namespace

// ------------------------------------------------------------------ internal API (ui.cpp)
namespace scanner {

// Every frame on the render thread (menu visible or not): collects finished scans, applies freezes.
void Tick() {
    PageState& ps = St();
    Worker& wk = Wk();
    if (wk.running.load() && wk.finished.load()) {
        if (wk.thread.joinable()) wk.thread.join();
        std::unique_ptr<ScanData> out;
        std::string err;
        {
            std::lock_guard lk(wk.mu);
            out = std::move(wk.output);
            err = std::move(wk.error);
        }
        const bool cancelled = wk.cancel.load();
        wk.running = false;
        if (out) {
            const ScanData& d = *out;
            if (d.snapshot)
                Toast(ToastKind::Info, "Captured %s of memory from %s regions in %s", FormatBytes(d.snap.bytes).c_str(),
                      Count(d.regions).c_str(), Seconds(d.seconds).c_str());
            else if (d.results.count == 0)
                Toast(ToastKind::Warning, "Scan %u: no matches", d.scanNo);
            else
                Toast(ToastKind::Success, "Scan %u: %s result%s in %s", d.scanNo, Count(d.results.count).c_str(),
                      d.results.count == 1 ? "" : "s", Seconds(d.seconds).c_str());
            ps.cur = std::move(out);   // frees the previous scan (possibly a large snapshot) here
            ps.selected = SIZE_MAX;
        } else if (cancelled) {
            Toast(ToastKind::Info, "Scan cancelled, previous results kept");
        } else {
            Toast(ToastKind::Error, "Scan failed: %s", err.empty() ? "unknown error" : err.c_str());
        }
    }

    bool anyFrozen = false;
    for (const WatchEntry& e : ps.watch) anyFrozen = anyFrozen || e.frozen;
    if (!anyFrozen) return;
    if (Multiplayer()) {
        for (WatchEntry& e : ps.watch) e.frozen = false;
        Toast(ToastKind::Warning, "Frozen values released: a multiplayer sync session is active");
        return;
    }
    for (const WatchEntry& e : ps.watch) {
        if (!e.frozen) continue;
        const uintptr_t a = ResolveWatch(e);
        if (a) WriteValue(a, e.type, e.frozenRaw);
    }
}

void Cancel() {
    Wk().cancel = true;
}

void Shutdown() {
    Worker& wk = Wk();
    wk.cancel = true;
    if (wk.thread.joinable()) wk.thread.join();
    {
        std::lock_guard lk(wk.mu);
        wk.output.reset();
    }
    wk.running = false;
    wk.finished = false;
    PageState& ps = St();
    ps.cur.reset();
    ps.watch.clear();
    ps.watch.shrink_to_fit();
    ps.ptrs.clear();
    ps.ptrs.shrink_to_fit();
}

} // namespace scanner

void RegisterScannerPage() {
    RegisterPage(Page{"scanner", "Memory scanner", "Tools", "Find, watch and freeze values in game memory", &DrawScanner, nullptr});
}

} // namespace sc::ui
