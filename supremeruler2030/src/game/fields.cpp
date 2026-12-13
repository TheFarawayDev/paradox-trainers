// Field-descriptor tables (g_FieldTables, sig "field_tables"): the game's own name -> offset/type map
// for every text data section (CVP, UNITS, OOB, GMC, OPTIONS, ...), filled at process start by the C++
// dynamic initializer func_4400. Layout (docs/RE_NOTES.md "fieldtable"):
//   92 tables x 512 entries x 0x20 bytes: { char* name; int32 type; int32 pad; int64 offset; uint32 mask; uint32 count }
//   table 0 = section keywords, indexed by section id (9 = "CVP");
//   name NULL = positional column, "" = continuation, type 0 terminates a table.
// The tables are walked once and cached in an immutable snapshot, so the references returned by
// Sections()/Fields() stay valid for the lifetime of the process.
#include "game/game_detail.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace sc::game {
namespace {

using namespace detail;

constexpr int kTableCount = 92;
constexpr int kEntriesPerTable = 512;
constexpr uint64_t kEntrySize = 0x20;
constexpr uint64_t kTableSize = 0x4000;

#pragma pack(push, 1)
struct RawEntry {
    uint64_t name;
    int32_t  type;
    int32_t  pad;
    int64_t  offset;
    uint32_t mask;
    uint32_t count;
};
#pragma pack(pop)
static_assert(sizeof(RawEntry) == kEntrySize);

struct Section {
    std::vector<Field> fields;
    std::unordered_map<std::string, size_t> byKey;    // key = name without ':' and lower-case
};

struct Tables {
    std::vector<std::string> names;                   // section names in id order
    std::map<std::string, Section, std::less<>> sections;
};

std::atomic<const Tables*> g_tables{nullptr};         // published once, never freed (process lifetime)
std::mutex g_buildMutex;
double g_lastAttempt = -1e9;
int g_failedBuilds = 0;                               // guarded by g_buildMutex

std::string Key(std::string_view s) {
    while (!s.empty() && s.back() == ':') s.remove_suffix(1);
    std::string k(s);
    for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return k;
}

const Tables* Build() {
    if (!g.fieldTables) return nullptr;
    auto t = std::make_unique<Tables>();
    int totalFields = 0;
    for (int sec = 1; sec < kTableCount; ++sec) {
        RawEntry head{};
        if (!mem::Read(g.fieldTables + static_cast<uint64_t>(sec) * kEntrySize, head) || !head.name) continue;
        std::string secName = ReadCString(head.name, 40);
        if (secName.empty() || secName == "END") continue;
        if (t->sections.count(secName)) continue;   // first wins

        // Read the whole table in one guarded copy (0x4000 bytes).
        std::vector<RawEntry> raw(kEntriesPerTable);
        if (!mem::ReadBytes(g.fieldTables + static_cast<uint64_t>(sec) * kTableSize, raw.data(), kTableSize)) continue;

        Section s;
        for (int i = 0; i < kEntriesPerTable; ++i) {
            const RawEntry& e = raw[static_cast<size_t>(i)];
            if (e.type == 0) break;
            if (e.type < 1 || e.type > 10) continue;                     // not a known type code
            if (e.offset < 0 || e.offset > 0x10000000) continue;         // implausible
            Field f;
            f.section = secName;
            f.type = e.type;
            f.offset = static_cast<uint64_t>(e.offset);
            f.mask = e.mask;
            f.count = e.count < 1 ? 1u : std::min<uint32_t>(e.count, 4096u);
            if (e.name) {
                f.rawName = ReadCString(e.name, 64);
            }
            if (f.rawName.empty()) {
                // NULL = positional column, "" = continuation: no name of their own.
                f.name = "#" + std::to_string(i);
            } else {
                f.name = f.rawName;
                while (!f.name.empty() && f.name.back() == ':') f.name.pop_back();
            }
            const std::string k = f.rawName.empty() ? f.name : Key(f.rawName);
            s.byKey.emplace(k, s.fields.size());   // first wins on duplicates
            s.fields.push_back(std::move(f));
        }
        if (s.fields.empty()) continue;
        totalFields += static_cast<int>(s.fields.size());
        t->names.push_back(secName);
        t->sections.emplace(secName, std::move(s));
    }

    // Sanity: the CVP table must exist with its region name (otherwise func_4400 has not run yet or
    // field_tables points somewhere else).
    auto it = t->sections.find("CVP");
    if (it == t->sections.end() || it->second.fields.size() < 10 || !it->second.byKey.count("regionname")) {
        // Retried every 2 s by Get(): log the first failures and then only occasionally (no log flood
        // when the signature is simply wrong).
        ++g_failedBuilds;
        if (g_failedBuilds <= 3 || g_failedBuilds % 150 == 0)
            SC_WARN(kCh, "field tables at %p look empty/invalid (%zu sections, %d fields); will retry (attempt %d)",
                    reinterpret_cast<void*>(g.fieldTables), t->names.size(), totalFields, g_failedBuilds);
        return nullptr;
    }
    SC_INFO(kCh, "field tables: %zu sections, %d fields (CVP: %zu)", t->names.size(), totalFields, it->second.fields.size());
    return t.release();
}

const Tables* Get() {
    const Tables* t = g_tables.load(std::memory_order_acquire);
    if (t || !g_ready.load(std::memory_order_acquire)) return t;
    std::lock_guard lk(g_buildMutex);
    t = g_tables.load(std::memory_order_acquire);
    if (t) return t;
    const double now = NowSeconds();
    if (now - g_lastAttempt < 2.0) return nullptr;   // throttle retries
    g_lastAttempt = now;
    t = Build();
    if (t) g_tables.store(t, std::memory_order_release);
    return t;
}

const Section* FindSection(std::string_view name) {
    const Tables* t = Get();
    if (!t) return nullptr;
    auto it = t->sections.find(name);
    if (it != t->sections.end()) return &it->second;
    for (const auto& [n, s] : t->sections)
        if (_strnicmp(n.c_str(), name.data(), name.size()) == 0 && n.size() == name.size()) return &s;
    return nullptr;
}

size_t ElemSize(int type) {
    switch (type) {
    case 1: case 2: case 3: return 4;
    case 4: case 10: return 8;
    case 5: case 9: return 1;
    case 6: case 7: return 2;
    case 8: return 0;   // bit in a dword (mask << element)
    default: return 0;
    }
}

template <class T> bool WriteClamped(uintptr_t addr, double v) {
    const double lo = static_cast<double>(std::numeric_limits<T>::lowest());
    const double hi = static_cast<double>(std::numeric_limits<T>::max());
    const double c = std::clamp(std::round(v), lo, hi);
    return mem::Write<T>(addr, static_cast<T>(c));
}

} // namespace

namespace detail {
void InitFieldTables() {
    if (!g.fieldTables) {
        SC_WARN(kCh, "field_tables signature missing: named field access disabled");
        return;
    }
    (void)Get();
}
bool FieldTablesReady() { return g_tables.load(std::memory_order_acquire) != nullptr; }
}

const std::vector<std::string>& Sections() {
    static const std::vector<std::string> kEmpty;
    const Tables* t = Get();
    return t ? t->names : kEmpty;
}

const std::vector<Field>& Fields(std::string_view section) {
    static const std::vector<Field> kEmpty;
    const Section* s = FindSection(section);
    return s ? s->fields : kEmpty;
}

const Field* FindField(std::string_view section, std::string_view name) {
    const Section* s = FindSection(section);
    if (!s || name.empty()) return nullptr;
    const std::string k = name.front() == '#' ? std::string(name) : Key(name);
    auto it = s->byKey.find(k);
    return it == s->byKey.end() ? nullptr : &s->fields[it->second];
}

bool ReadField(uintptr_t record, const Field& f, int element, double& out) {
    if (!record || element < 0 || static_cast<uint32_t>(element) >= f.count) return false;
    const size_t es = ElemSize(f.type);
    const uintptr_t a = record + f.offset + static_cast<uint64_t>(element) * es;
    switch (f.type) {
    case 1: { int32_t v;  if (!mem::Read(a, v)) return false; out = v; return true; }
    case 2: { uint32_t v; if (!mem::Read(a, v)) return false; out = v; return true; }
    case 3: { float v;    if (!mem::Read(a, v)) return false; out = v; return true; }
    case 5: { uint8_t v;  if (!mem::Read(a, v)) return false; out = v; return true; }
    case 9: { int8_t v;   if (!mem::Read(a, v)) return false; out = v; return true; }
    case 6: { int16_t v;  if (!mem::Read(a, v)) return false; out = v; return true; }
    case 7: { uint16_t v; if (!mem::Read(a, v)) return false; out = v; return true; }
    case 10: { double v;  if (!mem::Read(a, v)) return false; out = v; return true; }
    case 8: {
        uint32_t v;
        if (!mem::Read(record + f.offset, v)) return false;
        const uint32_t m = element < 32 ? f.mask << element : 0;
        out = (m && (v & m) == m) ? 1.0 : 0.0;
        return true;
    }
    default: return false;   // 4 (char*) has no numeric value
    }
}

bool WriteFieldRaw(uintptr_t record, const Field& f, int element, double value) {
    if (!record || element < 0 || static_cast<uint32_t>(element) >= f.count || !std::isfinite(value)) return false;
    const size_t es = ElemSize(f.type);
    const uintptr_t a = record + f.offset + static_cast<uint64_t>(element) * es;
    switch (f.type) {
    case 1: return WriteClamped<int32_t>(a, value);
    case 2: return WriteClamped<uint32_t>(a, value);
    case 3: return mem::Write<float>(a, static_cast<float>(std::clamp(value, -3.4e38, 3.4e38)));
    case 5: return WriteClamped<uint8_t>(a, value);
    case 9: return WriteClamped<int8_t>(a, value);
    case 6: return WriteClamped<int16_t>(a, value);
    case 7: return WriteClamped<uint16_t>(a, value);
    case 10: return mem::Write<double>(a, value);
    case 8: {
        const uint32_t m = element < 32 ? f.mask << element : 0;
        if (!m) return false;
        uint32_t v;
        if (!mem::Read(record + f.offset, v)) return false;
        v = value != 0.0 ? (v | m) : (v & ~m);
        return mem::Write(record + f.offset, v);
    }
    default: return false;   // strings are never written (the game owns/frees them)
    }
}

std::string FieldTypeName(int type) {
    switch (type) {
    case 1: return "int32";
    case 2: return "uint32";
    case 3: return "float";
    case 4: return "string";
    case 5: return "byte";
    case 6: return "int16";
    case 7: return "uint16";
    case 8: return "bit";
    case 9: return "int8";
    case 10: return "double";
    default: return "type " + std::to_string(type);
    }
}

} // namespace sc::game
