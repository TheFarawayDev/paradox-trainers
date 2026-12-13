// Paradox - Supreme Ruler 2030 trainer + multiplayer sync guard.
// Core services shared by every module: paths, logging, memory, signatures, hooks, config.
// Contract header: implementations live in log.cpp, memory.cpp, sigs.cpp, hooks.cpp, config.cpp.
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include <functional>

namespace sc {

// ---------------------------------------------------------------- paths
namespace paths {
// Folder that contains Paradox.dll (set once from DllMain's HMODULE).
void SetModule(void* hModule);
const std::wstring& Dir();                 // e.g. L"C:\\...\\Paradox\\" (trailing backslash)
std::wstring File(std::wstring_view name); // Dir() + name
}

// ---------------------------------------------------------------- logging
namespace log {
enum class Level : uint8_t { Debug, Info, Warn, Error };
struct Entry {
    double      time;     // seconds since Init
    Level       level;
    std::string channel;  // "core", "sigs", "sync", "steam", "game", "ui" ...
    std::string text;
};
void Init(const std::wstring& filePath);   // truncates file; thread-safe afterwards
void Shutdown();
void Write(Level lvl, const char* channel, const char* fmt, ...);
// Copy of the most recent entries (ring buffer of 4000), oldest first.
std::vector<Entry> Snapshot(size_t max = 4000);
uint64_t Version();                          // increments on every Write (cheap change detection for UI)
}
#define SC_DEBUG(ch, ...) ::sc::log::Write(::sc::log::Level::Debug, ch, __VA_ARGS__)
#define SC_INFO(ch, ...)  ::sc::log::Write(::sc::log::Level::Info,  ch, __VA_ARGS__)
#define SC_WARN(ch, ...)  ::sc::log::Write(::sc::log::Level::Warn,  ch, __VA_ARGS__)
#define SC_ERROR(ch, ...) ::sc::log::Write(::sc::log::Level::Error, ch, __VA_ARGS__)

// ---------------------------------------------------------------- memory
namespace mem {
struct Module {
    uintptr_t base = 0;
    size_t    size = 0;
    uintptr_t textBegin = 0, textEnd = 0;   // .text section (absolute)
    uintptr_t dataBegin = 0, dataEnd = 0;   // .data section (absolute)
    uintptr_t rdataBegin = 0, rdataEnd = 0; // .rdata section (absolute)
    uint32_t  timestamp = 0;                // PE header TimeDateStamp (identifies the build)
};
const Module& Game();                        // SupremeRuler2030.exe (main module); filled lazily

// SEH-guarded raw access. Return false instead of crashing on bad pointers.
bool ReadBytes(uintptr_t addr, void* out, size_t n);
bool WriteBytes(uintptr_t addr, const void* in, size_t n);
template <class T> inline bool Read(uintptr_t addr, T& out) { return ReadBytes(addr, &out, sizeof(T)); }
template <class T> inline bool Write(uintptr_t addr, const T& v) { return WriteBytes(addr, &v, sizeof(T)); }
template <class T> inline T ReadOr(uintptr_t addr, T fallback) { T v; return Read(addr, v) ? v : fallback; }
bool IsReadable(uintptr_t addr, size_t n);

// Write into code pages (VirtualProtect + FlushInstructionCache). Saves original bytes if asked.
bool PatchCode(uintptr_t addr, const void* bytes, size_t n, std::vector<uint8_t>* original = nullptr);

// IDA-style patterns: "48 8B 05 ? ? ? ? 48 85 C0" ('?' or '??' = wildcard).
struct Pattern { std::vector<int16_t> bytes; }; // -1 = wildcard
bool ParsePattern(std::string_view ida, Pattern& out);
std::vector<uintptr_t> FindAll(const Pattern& p, uintptr_t begin, uintptr_t end, size_t maxResults = 64);

// Value scanner support (used by the Memory Scanner page): enumerate committed, readable, writable
// private/image regions of the process. Callback returns false to stop.
struct Region { uintptr_t base; size_t size; uint32_t protect; uint32_t type; };
void ForEachWritableRegion(const std::function<bool(const Region&)>& cb);
}

// ---------------------------------------------------------------- signatures
// Every game address the trainer uses comes from data/sigs.ini, so a game patch only needs new
// signatures (editable in-game on the Offsets page), not a recompile.
//
// sigs.ini format (one section per signature):
//   [country_table]
//   group    = Countries
//   desc     = Pointer to the country record array
//   pattern  = 48 8B 05 ? ? ? ? 48 63 C9
//   resolve  = +3 rip4
//   kind     = address        ; address | value  (value = the resolve yields a number, e.g. a field offset)
//   required = 1
//   rva      = 0x123456       ; optional manual override (RVA); used when pattern is empty or fails
//
// resolve DSL - space separated steps applied to a cursor that starts at the match address:
//   +N / -N   move cursor (N decimal or 0x hex)
//   rip4      cursor points at a disp32: cursor = cursor + 4 + (int32)*cursor
//   rip4+K    like rip4 but the instruction has K more bytes after the disp32 (e.g. imm8 -> rip4+1)
//   call      cursor points at E8/E9: cursor = cursor + 5 + disp32
//   deref     cursor = *(uint64_t*)cursor
//   i8 / u8 / i16 / u16 / i32 / u32   read immediate of that width at cursor -> becomes the VALUE (kind=value)
//   rva       ignore match; result = module base + manual 'rva' key
// Result of kind=address is an absolute address; of kind=value a plain integer.
namespace sigs {
enum class Status : uint8_t { Unresolved, Ok, NotFound, Ambiguous, BadResolve, Manual };
const char* StatusName(Status s);
struct Sig {
    std::string name, group, desc, pattern, resolve;
    bool        isValue  = false;   // kind=value
    bool        required = false;
    uint64_t    manualRva = 0;      // 0 = none
    // results
    Status      status  = Status::Unresolved;
    uint64_t    result  = 0;        // absolute address, or value
    uint64_t    matchAt = 0;        // first match address (absolute)
    size_t      matches = 0;
    std::string error;
    double      resolveMs = 0;
};
bool LoadFile(const std::wstring& path);   // replaces the registry
bool SaveFile(const std::wstring& path);   // writes the registry back (keeps manual overrides)
const std::wstring& CurrentFile();
void ResolveAll();
bool Resolve(Sig& s);
std::vector<Sig>& All();
Sig*     Find(std::string_view name);
uint64_t Get(std::string_view name);       // result or 0
bool     Ok(std::string_view name);
bool     AllRequiredOk();
uint64_t Fingerprint();                    // FNV-1a over (name, result-as-RVA) of all resolved sigs; MP handshake
// Helpers for the Offsets page: build a unique signature for code at absolute address 'at'
// (rip-relative displacements and branch targets wildcarded), growing until unique or maxLen.
std::string MakeSignature(uintptr_t at, size_t maxLen = 64, size_t* matchesOut = nullptr);
}

// ---------------------------------------------------------------- hooks (MinHook)
namespace hooks {
bool Init();
void Shutdown();                                   // disables + removes all
bool Create(const char* name, uintptr_t target, void* detour, void** original);
bool Enable(const char* name, bool on);
void EnableAll(bool on);
struct Info { std::string name; uintptr_t target; bool enabled; };
std::vector<Info> List();
}

// ---------------------------------------------------------------- config (Paradox.ini, flat key=value)
namespace cfg {
void Load(const std::wstring& path);
void Save();
int         GetInt(const char* key, int def);
float       GetFloat(const char* key, float def);
bool        GetBool(const char* key, bool def);
std::string GetStr(const char* key, const char* def);
void SetInt(const char* key, int v);
void SetFloat(const char* key, float v);
void SetBool(const char* key, bool v);
void SetStr(const char* key, const std::string& v);
}

// Small utilities
std::string Utf8(std::wstring_view w);
std::wstring Wide(std::string_view s);
uint64_t Fnv1a(const void* data, size_t n, uint64_t seed = 14695981039346656037ull);
double   NowSeconds();                               // QueryPerformanceCounter based
} // namespace sc
