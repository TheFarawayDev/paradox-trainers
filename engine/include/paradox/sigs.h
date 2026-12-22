// Paradox engine: signature files (sigs.ini) and the resolve DSL, ported from
// supremeruler2030/src/core/sigs.cpp (sc::sigs) to run against a REMOTE module: the engine reads
// the module image once (ModuleImage), scans its code locally and runs the resolve steps on it;
// 'deref' reads the target process.
//
// sigs.ini (one section per signature, names are case-insensitive, a later duplicate wins):
//   [country_table]
//   group    = Countries
//   desc     = Pointer to the country record array
//   pattern  = 48 8B 05 ? ? ? ? 48 63 C9     IDA style, '?' or '??' = one wildcard byte
//   resolve  = +3 rip4                        steps, see below
//   kind     = address                        address | value | capture
//   required = 1                              1/0, true/false, yes/no, on/off
//   rva      = 0x123456                       manual fallback when the pattern fails
//   register = rcx                            kind = capture: the register to capture at the site
//   steal    = 11                             kind = capture: bytes of whole instructions moved to the cave
//   live     = 1000                           kind = capture, optional: milliseconds a capture stays valid
//
// Resolve steps, applied left to right to a cursor that starts at the (single) pattern match:
//   +N / -N   move the cursor (decimal or 0x hex)
//   rip4      cursor = cursor + 4 + int32 [cursor]
//   rip4+K    cursor = cursor + 4 + K + int32 [cursor]       (K <= 16)
//   call      E8/E9 at cursor: cursor = cursor + 5 + int32 [cursor + 1]
//   deref     cursor = uint64 [cursor]                        (reads the target process)
//   rva       cursor = module base + the 'rva' key (the match is ignored)
//   i8 u8 i16 u16 i32 u32   kind = value only, last step: read that width (signed widths sign-extend)
// kind = address gives an absolute address (must not be 0); kind = value gives a number.
// kind = capture resolves like kind = address to a code site; the engine hooks the site and the
// name then evaluates to the value the register held the last time the site ran (see capture.h and
// docs/platform/CHEAT_FILE.md, "Capture signatures").
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace paradox {

struct SigEntry {
    std::string name, group, desc, pattern, resolve;
    bool isValue = false;          // kind = value
    bool isCapture = false;        // kind = capture
    bool required = false;
    uint64_t manualRva = 0;        // 0 = none
    int line = 0;                  // header line in the file (1-based)
    // kind = capture (the texts are kept as written; captureProblems() checks them)
    std::string registerName;      // "register" key, lower case ("rcx", "ecx" in a 32-bit game)
    std::string stealText;         // "steal" key
    std::string liveText;          // "live" key ("" = no live guard)
    std::vector<std::pair<std::string, std::string>> extra;   // keys the engine does not interpret

    const char* kindName() const { return isCapture ? "capture" : isValue ? "value" : "address"; }
};

// ------------------------------------------------------------------ capture signatures
constexpr int kCaptureMinSteal = 5;         // the site gets a 5-byte jmp rel32
constexpr int kCaptureMaxSteal = 32;
constexpr int kCaptureMinLiveMs = 100;
constexpr int kCaptureMaxLiveMs = 600000;

// Index of a general register name ("rax" = 0, "rcx" = 1, "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
// "r8".."r15" = 8..15; the x86-64 encoding order), or -1. Lower case only.
int captureRegisterIndex(std::string_view name);

// The checked form of a kind = capture entry.
struct CaptureSpec {
    int reg = -1;              // register index (0..15)
    int steal = 0;             // bytes moved from the site into the cave
    int liveMs = 0;            // 0 = the captured pointer stays valid once captured
    size_t siteOffset = 0;     // offset of the site in the pattern match (the resolve '+N')
    std::vector<uint8_t> original;   // the stolen bytes, as the pattern spells them
};
// Problems of a kind = capture entry that can be seen without the game (empty = fine), in the
// order and wording of Paradox RE (sigsfile.capture_problems). 'spec' is filled when there are none.
// Rules: register is one of the 16 general registers; steal is 5..32; live (optional) is
// 100..600000; no rva key; resolve is empty or a single +N; the pattern is valid and spells the
// stolen bytes (pattern bytes N .. N+steal) without wildcards, so the engine only ever moves the
// exact bytes the author checked.
std::vector<std::string> captureProblems(const SigEntry& entry, CaptureSpec* spec = nullptr);

struct SigsFile {
    std::vector<SigEntry> entries;          // effective entries in file order (duplicates removed)
    std::vector<std::string> warnings;      // "line 7: expected 'key = value'", "[x] line 9: bad rva '...'"
    std::filesystem::path path;

    const SigEntry* find(std::string_view name) const;   // case-insensitive
    // Parses sigs.ini text (never fails; problems become warnings).
    static SigsFile parse(std::string_view text);
    // Loads a file; returns false with 'err' ("signature file not found: ...") when it cannot be read.
    static bool load(const std::filesystem::path& path, SigsFile& out, std::string& err);
};

// ------------------------------------------------------------------ patterns
struct Pattern {
    std::vector<int16_t> bytes;   // -1 = wildcard
};
// IDA-style text; tokens separated by spaces, tabs, commas or newlines; a token may hold several
// bytes ("488B05") and an optional 0x prefix. Empty and all-wildcard patterns are invalid.
bool parsePattern(std::string_view text, Pattern& out);
// Offsets of matches lying wholly inside [begin, end) of data (overlapping matches included).
std::vector<size_t> findAll(const Pattern& p, const uint8_t* data, size_t begin, size_t end, size_t maxResults = 64);

// ------------------------------------------------------------------ module images
// A local copy of a loaded module, laid out like in memory (offset = RVA).
struct ModuleImage {
    struct Section {
        std::string name;
        uint32_t rva = 0, size = 0;       // virtual address and size
        uint32_t characteristics = 0;     // IMAGE_SCN_*
    };
    uint64_t base = 0;                    // where the module is loaded in the target (0 for files)
    uint64_t preferredBase = 0;           // OptionalHeader.ImageBase
    uint32_t sizeOfImage = 0;
    uint32_t sizeOfHeaders = 0;
    uint32_t timestamp = 0;               // FileHeader.TimeDateStamp (build identity)
    bool is32 = false;                    // a 32-bit (x86) module, of a 32-bit game
    std::vector<uint8_t> bytes;           // sizeOfImage bytes; unreadable parts are zero
    std::vector<Section> sections;
    // Scan range (RVAs): ".text", else the first code section, together with the code sections that
    // follow it without a gap (the "il2cpp" section of a Unity IL2CPP game's GameAssembly.dll).
    uint32_t textBegin = 0, textEnd = 0;

    bool contains(uint64_t rva, size_t n) const { return rva <= bytes.size() && n <= bytes.size() - rva; }
    const Section* sectionAt(uint64_t rva) const;
    // True when [rva, rva+n) lies in the headers or in sections that are not writable (code and
    // read-only data, identical to the target's memory).
    bool isStatic(uint64_t rva, size_t n) const;

    // Parses the PE headers in 'hdr' (at least the first 0x400 bytes of the module) and fills
    // everything but 'bytes'. Returns false with 'err' for a non-PE or non-x64 image.
    bool parseHeaders(const uint8_t* hdr, size_t n, std::string& err);
    // Loads an exe/dll from disk and lays it out like the loader would (no relocations).
    static bool fromFile(const std::filesystem::path& path, ModuleImage& out, std::string& err);
};

// ------------------------------------------------------------------ resolve
enum class SigStatus : uint8_t { Unresolved, Ok, NotFound, Ambiguous, BadResolve, Manual };
const char* sigStatusName(SigStatus s);   // "Ok", "Not found", "Ambiguous", "Bad resolve", "Manual"

struct SigResult {
    std::string name;
    SigStatus status = SigStatus::Unresolved;
    uint64_t result = 0;       // absolute address (kind = address) or the value (kind = value)
    uint64_t matchAt = 0;      // first match (absolute)
    size_t matches = 0;
    std::string error;
    bool ok() const { return status == SigStatus::Ok || status == SigStatus::Manual; }
};

// Reads target memory; returns false when [address, address+n) cannot be read.
using MemoryReadFn = std::function<bool(uint64_t address, void* out, size_t n)>;

// Runs the resolve DSL from 'match' (sigs::detail::ResolveAt). 'read' serves every memory read.
// 'derefRead', when given, serves the 'deref' steps (the target process); 'read' serves the rest.
bool resolveAt(const std::string& resolve, uint64_t match, uint64_t base, uint64_t manualRva, bool isValue,
               const MemoryReadFn& read, uint64_t& out, std::string& err, const MemoryReadFn* derefRead = nullptr);

// Resolves an entry like sigs::Resolve: the pattern must match exactly once in the image's scan
// range; a failing pattern falls back to the 'rva' key (status Manual); a resolve that uses the
// 'rva' step ignores the match. Addresses are absolute (image.base + RVA). Reads inside static
// parts of the image use the local copy; 'deref' and everything else use 'remote' (when given).
SigResult resolveEntry(const SigEntry& entry, const ModuleImage& image, const MemoryReadFn& remote);

}  // namespace paradox
