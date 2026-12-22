// Signature files and the resolve DSL: see paradox/sigs.h. Ported from
// supremeruler2030/src/core/sigs.cpp and memory.cpp (ParsePattern, FindAll), with the sigs.ini
// reader of tools/paradox-re/paradox_re/sigsfile.py (same warnings).
#include "paradox/sigs.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

#include "util.h"

namespace paradox {

using detail::format;
using detail::lower;
using detail::pyRepr;
using detail::trimC;

namespace {

// ParseU64 of sigs.cpp (as Paradox RE reads it): ASCII decimal or 0x-hex, the whole string,
// no sign, at most 64 bits.
bool parseU64(std::string_view s, uint64_t& out)
{
    s = trimC(s);
    if (s.empty()) return false;
    unsigned base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s.remove_prefix(2);
    }
    uint64_t v = 0;
    for (char c : s) {
        unsigned d;
        if (c >= '0' && c <= '9') d = static_cast<unsigned>(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a' + 10);
        else if (base == 16 && c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A' + 10);
        else return false;
        if (v > (UINT64_MAX - d) / base) return false;
        v = v * base + d;
    }
    out = v;
    return true;
}

int parseBool(std::string_view s)   // 1, 0, or -1 for bad text
{
    const std::string l = lower(trimC(s));
    if (l == "1" || l == "true" || l == "yes" || l == "on") return 1;
    if (l == "0" || l == "false" || l == "no" || l == "off" || l.empty()) return 0;
    return -1;
}

std::vector<std::string_view> tokens(std::string_view s)
{
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && detail::isCSpace(s[i])) ++i;
        size_t j = i;
        while (j < s.size() && !detail::isCSpace(s[j])) ++j;
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

// ParseValue of sigs.cpp: "quoted" (\" and \\ escapes) or bare text where ';' at the start or after
// whitespace begins a comment.
std::string parseValue(std::string_view raw)
{
    std::string_view v = trimC(raw);
    if (!v.empty() && v.front() == '"') {
        std::string out;
        for (size_t i = 1; i < v.size(); ++i) {
            const char c = v[i];
            if (c == '\\' && i + 1 < v.size() && (v[i + 1] == '"' || v[i + 1] == '\\')) {
                out.push_back(v[++i]);
                continue;
            }
            if (c == '"') return out;
            out.push_back(c);
        }
        return out;
    }
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == ';' && (i == 0 || detail::isCSpace(v[i - 1]))) {
            v = v.substr(0, i);
            break;
        }
    }
    return std::string(trimC(v));
}

}  // namespace

// ------------------------------------------------------------------ sigs.ini
const SigEntry* SigsFile::find(std::string_view name) const
{
    for (const SigEntry& e : entries)
        if (detail::iequals(e.name, name)) return &e;
    return nullptr;
}

SigsFile SigsFile::parse(std::string_view text)
{
    SigsFile sf;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);

    std::vector<SigEntry> all;          // every section, in file order
    std::vector<std::string> problems;  // per-entry problems, reported after duplicates
    std::vector<size_t> problemOwner;
    SigEntry* cur = nullptr;
    size_t pos = 0;
    int lineNo = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = text.substr(pos, nl - pos);
        pos = nl + 1;
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::string_view t = trimC(line);
        if (t.empty() || t.front() == ';' || t.front() == '#') continue;
        if (t.front() == '[') {
            const size_t close = t.find(']');
            const std::string name = (close != std::string_view::npos && close > 0)
                                         ? std::string(trimC(t.substr(1, close - 1))) : std::string();
            if (name.empty()) {
                sf.warnings.push_back(format("line %d: bad section header", lineNo));
                cur = nullptr;
                continue;
            }
            all.emplace_back();
            cur = &all.back();
            cur->name = name;
            cur->line = lineNo;
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string_view::npos || !cur) {
            sf.warnings.push_back(format("line %d: %s", lineNo,
                                         eq == std::string_view::npos ? "expected 'key = value'"
                                                                      : "key outside of a [section] ignored"));
            continue;
        }
        const std::string key = lower(trimC(t.substr(0, eq)));
        const std::string value = parseValue(t.substr(eq + 1));
        const size_t owner = static_cast<size_t>(cur - all.data());
        auto problem = [&](const std::string& msg) {
            problems.push_back(msg);
            problemOwner.push_back(owner);
        };
        if (key == "group") cur->group = value;
        else if (key == "desc") cur->desc = value;
        else if (key == "pattern") cur->pattern = value;
        else if (key == "resolve") cur->resolve = value;
        else if (key == "kind") {
            const std::string l = lower(value);
            if (l == "value") { cur->isValue = true; cur->isCapture = false; }
            else if (l == "capture") { cur->isValue = false; cur->isCapture = true; }
            else if (l == "address" || l.empty()) cur->isValue = cur->isCapture = false;
            else problem(format("line %d: unknown kind %s (expected address|value|capture)", lineNo, pyRepr(value).c_str()));
        } else if (key == "required") {
            const int b = parseBool(value);
            if (b < 0) problem(format("line %d: bad boolean %s for required", lineNo, pyRepr(value).c_str()));
            else cur->required = b == 1;
        } else if (key == "rva") {
            uint64_t v = 0;
            if (value.empty()) cur->manualRva = 0;
            else if (parseU64(value, v)) cur->manualRva = v;
            else problem(format("line %d: bad rva %s", lineNo, pyRepr(value).c_str()));
        } else if (key == "register") {
            cur->registerName = lower(value);
        } else if (key == "steal") {
            cur->stealText = value;
        } else if (key == "live") {
            cur->liveText = value;
        } else {
            auto& ex = cur->extra;
            ex.erase(std::remove_if(ex.begin(), ex.end(), [&](const auto& kv) { return kv.first == key; }), ex.end());
            ex.emplace_back(key, value);
        }
        // 'cur' points into 'all'; it stays valid because sections are only appended above
    }

    // Duplicates: the later definition wins (in its own position).
    std::vector<bool> keep(all.size(), true);
    for (size_t i = 0; i < all.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (detail::iequals(all[i].name, all[j].name)) {
                // report against the latest earlier definition, like Paradox RE's 'seen' map
                int prevLine = 0;
                for (size_t k = 0; k < i; ++k)
                    if (detail::iequals(all[k].name, all[i].name)) prevLine = all[k].line;
                sf.warnings.push_back(format("line %d: duplicate signature [%s] (line %d); the later one wins",
                                             all[i].line, all[i].name.c_str(), prevLine));
                for (size_t k = 0; k < i; ++k)
                    if (detail::iequals(all[k].name, all[i].name)) keep[k] = false;
                break;
            }
        }
    }
    for (size_t i = 0; i < all.size(); ++i)
        for (size_t p = 0; p < problems.size(); ++p)
            if (problemOwner[p] == i) sf.warnings.push_back("[" + all[i].name + "] " + problems[p]);
    for (size_t i = 0; i < all.size(); ++i)
        if (keep[i]) sf.entries.push_back(std::move(all[i]));
    return sf;
}

bool SigsFile::load(const std::filesystem::path& path, SigsFile& out, std::string& err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "signature file not found: " + detail::narrow(path.wstring());
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    out = parse(text);
    out.path = path;
    return true;
}

// ------------------------------------------------------------------ capture signatures
int captureRegisterIndex(std::string_view name)
{
    static const char* const names[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                          "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
    static const char* const names32[8] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    for (int i = 0; i < 16; ++i)
        if (name == names[i]) return i;
    for (int i = 0; i < 8; ++i)
        if (name == names32[i]) return i;
    return -1;
}

std::vector<std::string> captureProblems(const SigEntry& e, CaptureSpec* spec)
{
    std::vector<std::string> out;
    CaptureSpec cs;
    cs.reg = captureRegisterIndex(e.registerName);
    if (e.registerName.empty())
        out.push_back("kind = capture needs register = one of rax rcx rdx rbx rsp rbp rsi rdi r8..r15 (eax..edi in a 32-bit game)");
    else if (cs.reg < 0)
        out.push_back("register " + pyRepr(e.registerName) + " is not a general register (rax rcx rdx rbx rsp rbp rsi rdi r8..r15, or eax..edi in a 32-bit game)");
    uint64_t n = 0;
    bool stealOk = false;
    if (trimC(e.stealText).empty())
        out.push_back(format("kind = capture needs steal = N (the bytes moved into the cave, %d to %d)", kCaptureMinSteal,
                             kCaptureMaxSteal));
    else if (!parseU64(e.stealText, n) || n < static_cast<uint64_t>(kCaptureMinSteal) || n > static_cast<uint64_t>(kCaptureMaxSteal))
        out.push_back(format("steal %s is not a number from %d to %d", pyRepr(e.stealText).c_str(), kCaptureMinSteal,
                             kCaptureMaxSteal));
    else {
        cs.steal = static_cast<int>(n);
        stealOk = true;
    }
    if (!trimC(e.liveText).empty()) {
        uint64_t ms = 0;
        if (!parseU64(e.liveText, ms) || ms < static_cast<uint64_t>(kCaptureMinLiveMs) || ms > static_cast<uint64_t>(kCaptureMaxLiveMs))
            out.push_back(format("live %s is not a number of milliseconds from %d to %d", pyRepr(e.liveText).c_str(),
                                 kCaptureMinLiveMs, kCaptureMaxLiveMs));
        else cs.liveMs = static_cast<int>(ms);
    }
    if (e.manualRva) out.push_back("a capture cannot have an rva fallback (the site must match its pattern)");
    bool resolveOk = true;
    const auto toks = tokens(e.resolve);
    if (toks.size() > 1) resolveOk = false;
    else if (toks.size() == 1) {
        uint64_t off = 0;
        if (toks[0][0] != '+' || !parseU64(toks[0].substr(1), off) || off > 4096) resolveOk = false;
        else cs.siteOffset = static_cast<size_t>(off);
    }
    if (!resolveOk) out.push_back("a capture's resolve must be empty or a single +N (the site lies inside the pattern)");
    Pattern p;
    if (!parsePattern(e.pattern, p)) out.push_back("invalid pattern");
    else if (stealOk && resolveOk) {
        bool literal = cs.siteOffset + static_cast<size_t>(cs.steal) <= p.bytes.size();
        for (size_t i = 0; literal && i < static_cast<size_t>(cs.steal); ++i) {
            if (p.bytes[cs.siteOffset + i] < 0) literal = false;
            else cs.original.push_back(static_cast<uint8_t>(p.bytes[cs.siteOffset + i]));
        }
        if (!literal)
            out.push_back(format("the pattern must spell the %d stolen bytes without wildcards (pattern bytes %zu..%zu)", cs.steal,
                                 cs.siteOffset, cs.siteOffset + static_cast<size_t>(cs.steal) - 1));
    }
    if (spec && out.empty()) *spec = std::move(cs);
    return out;
}

// ------------------------------------------------------------------ patterns
bool parsePattern(std::string_view ida, Pattern& out)
{
    out.bytes.clear();
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    auto isSep = [](char c) { return c == ' ' || c == '\t' || c == ',' || c == '\r' || c == '\n'; };
    size_t i = 0;
    bool anyLiteral = false;
    while (i < ida.size()) {
        if (isSep(ida[i])) { ++i; continue; }
        size_t j = i;
        while (j < ida.size() && !isSep(ida[j])) ++j;
        std::string_view tok = ida.substr(i, j - i);
        i = j;
        if (tok.find_first_not_of('?') == std::string_view::npos) {
            const size_t count = tok.size() <= 2 ? 1 : (tok.size() + 1) / 2;
            out.bytes.insert(out.bytes.end(), count, int16_t{-1});
            continue;
        }
        if (tok.size() >= 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) tok.remove_prefix(2);
        if (tok.empty() || tok.size() % 2 != 0) { out.bytes.clear(); return false; }
        for (size_t k = 0; k < tok.size(); k += 2) {
            const int hi = hexVal(tok[k]), lo = hexVal(tok[k + 1]);
            if (hi < 0 || lo < 0) { out.bytes.clear(); return false; }
            out.bytes.push_back(static_cast<int16_t>(hi * 16 + lo));
            anyLiteral = true;
        }
    }
    if (!anyLiteral) { out.bytes.clear(); return false; }
    return true;
}

std::vector<size_t> findAll(const Pattern& p, const uint8_t* data, size_t begin, size_t end, size_t maxResults)
{
    std::vector<size_t> hits;
    const size_t len = p.bytes.size();
    if (!data || len == 0 || end <= begin || end - begin < len) return hits;
    if (maxResults == 0) maxResults = SIZE_MAX;
    size_t anchor = 0;
    while (anchor < len && p.bytes[anchor] < 0) ++anchor;
    if (anchor == len) return hits;
    const uint8_t a = static_cast<uint8_t>(p.bytes[anchor]);
    const size_t last = end - len;   // last valid match start
    size_t s = begin;
    while (s <= last) {
        const void* f = std::memchr(data + s + anchor, a, last - s + 1);
        if (!f) break;
        const size_t cand = static_cast<size_t>(static_cast<const uint8_t*>(f) - data) - anchor;
        bool ok = true;
        for (size_t k = 0; k < len; ++k) {
            if (p.bytes[k] >= 0 && data[cand + k] != static_cast<uint8_t>(p.bytes[k])) { ok = false; break; }
        }
        if (ok) {
            hits.push_back(cand);
            if (hits.size() >= maxResults) break;
        }
        s = cand + 1;
    }
    return hits;
}

// ------------------------------------------------------------------ module images
const ModuleImage::Section* ModuleImage::sectionAt(uint64_t rva) const
{
    for (const Section& s : sections)
        if (rva >= s.rva && rva < static_cast<uint64_t>(s.rva) + s.size) return &s;
    return nullptr;
}

bool ModuleImage::isStatic(uint64_t rva, size_t n) const
{
    if (!contains(rva, n) || n == 0) return false;
    if (rva + n <= sizeOfHeaders) return true;
    const Section* s = sectionAt(rva);
    if (!s || rva + n > static_cast<uint64_t>(s->rva) + s->size) return false;
    return (s->characteristics & IMAGE_SCN_MEM_WRITE) == 0 && (s->characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA) == 0;
}

bool ModuleImage::parseHeaders(const uint8_t* hdr, size_t n, std::string& err)
{
    if (n < sizeof(IMAGE_DOS_HEADER)) { err = "PE header too short"; return false; }
    IMAGE_DOS_HEADER dos;
    std::memcpy(&dos, hdr, sizeof dos);
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) { err = "not a PE image (no MZ header)"; return false; }
    const size_t ntOff = static_cast<size_t>(dos.e_lfanew);
    if (ntOff + sizeof(IMAGE_NT_HEADERS32) > n) { err = "PE header too short"; return false; }
    // 64-bit modules, and the 32-bit ones of a 32-bit game; the headers differ only after the file header.
    IMAGE_NT_HEADERS32 nt;
    std::memcpy(&nt, hdr + ntOff, sizeof nt);
    if (nt.Signature != IMAGE_NT_SIGNATURE) { err = "not a PE image (no PE signature)"; return false; }
    uint64_t sectionAlignment = 0;
    if (nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        if (ntOff + sizeof(IMAGE_NT_HEADERS64) > n) { err = "PE header too short"; return false; }
        IMAGE_NT_HEADERS64 nt64;
        std::memcpy(&nt64, hdr + ntOff, sizeof nt64);
        sizeOfImage = nt64.OptionalHeader.SizeOfImage;
        sizeOfHeaders = nt64.OptionalHeader.SizeOfHeaders;
        preferredBase = nt64.OptionalHeader.ImageBase;
        sectionAlignment = nt64.OptionalHeader.SectionAlignment;
        is32 = false;
    } else if (nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386 && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        sizeOfImage = nt.OptionalHeader.SizeOfImage;
        sizeOfHeaders = nt.OptionalHeader.SizeOfHeaders;
        preferredBase = nt.OptionalHeader.ImageBase;
        sectionAlignment = nt.OptionalHeader.SectionAlignment;
        is32 = true;
    } else {
        err = "not an x64 or x86 image";
        return false;
    }
    timestamp = nt.FileHeader.TimeDateStamp;
    const size_t secOff = ntOff + offsetof(IMAGE_NT_HEADERS32, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    const size_t count = nt.FileHeader.NumberOfSections;
    if (secOff + count * sizeof(IMAGE_SECTION_HEADER) > n) { err = "PE section table too long"; return false; }
    sections.clear();
    textBegin = textEnd = 0;
    uint32_t codeBegin = 0, codeEnd = 0;
    for (size_t i = 0; i < count; ++i) {
        IMAGE_SECTION_HEADER sh;
        std::memcpy(&sh, hdr + secOff + i * sizeof sh, sizeof sh);
        Section s;
        char name[9] = {};
        std::memcpy(name, sh.Name, 8);
        s.name = name;
        s.rva = sh.VirtualAddress;
        s.size = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
        s.characteristics = sh.Characteristics;
        if (s.rva >= sizeOfImage) continue;
        if (static_cast<uint64_t>(s.rva) + s.size > sizeOfImage) s.size = sizeOfImage - s.rva;
        if (s.name == ".text" && !textBegin) { textBegin = s.rva; textEnd = s.rva + s.size; }
        if (!codeBegin && (s.characteristics & IMAGE_SCN_CNT_CODE)) { codeBegin = s.rva; codeEnd = s.rva + s.size; }
        sections.push_back(s);
    }
    if (!textBegin && codeBegin) { textBegin = codeBegin; textEnd = codeEnd; }
    // Code sections that follow the scan range without a gap belong to it. A Unity IL2CPP game's
    // GameAssembly.dll keeps the game's own code in such a section ("il2cpp", right behind ".text").
    // PEImage.text() of Paradox RE does the same.
    const uint64_t align = sectionAlignment ? sectionAlignment : 1;
    for (bool grew = textEnd != 0; grew;) {
        grew = false;
        const uint64_t next = (static_cast<uint64_t>(textEnd) + align - 1) / align * align;
        for (const Section& s : sections)
            if ((s.characteristics & IMAGE_SCN_CNT_CODE) && s.rva == next && s.size) {
                textEnd = s.rva + s.size;
                grew = true;
                break;
            }
    }
    return true;
}

bool ModuleImage::fromFile(const std::filesystem::path& path, ModuleImage& out, std::string& err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open " + detail::narrow(path.wstring()); return false; }
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    out = ModuleImage();
    if (!out.parseHeaders(file.data(), file.size(), err)) return false;
    out.base = out.preferredBase;
    out.bytes.assign(out.sizeOfImage, 0);
    std::memcpy(out.bytes.data(), file.data(), std::min<size_t>({file.size(), out.sizeOfHeaders, out.bytes.size()}));
    // section raw data
    IMAGE_DOS_HEADER dos;
    std::memcpy(&dos, file.data(), sizeof dos);
    IMAGE_NT_HEADERS32 nt;   // only its file header, which is the same in both kinds
    std::memcpy(&nt, file.data() + dos.e_lfanew, sizeof nt);
    const size_t secOff = static_cast<size_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS32, OptionalHeader) +
                          nt.FileHeader.SizeOfOptionalHeader;
    for (size_t i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh;
        std::memcpy(&sh, file.data() + secOff + i * sizeof sh, sizeof sh);
        const size_t raw = std::min<size_t>(sh.SizeOfRawData, sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData);
        if (sh.PointerToRawData >= file.size() || sh.VirtualAddress >= out.bytes.size()) continue;
        const size_t n = std::min({raw, file.size() - sh.PointerToRawData, out.bytes.size() - sh.VirtualAddress});
        std::memcpy(out.bytes.data() + sh.VirtualAddress, file.data() + sh.PointerToRawData, n);
    }
    return true;
}

// ------------------------------------------------------------------ resolve DSL
const char* sigStatusName(SigStatus s)
{
    switch (s) {
    case SigStatus::Unresolved: return "Unresolved";
    case SigStatus::Ok: return "Ok";
    case SigStatus::NotFound: return "Not found";
    case SigStatus::Ambiguous: return "Ambiguous";
    case SigStatus::BadResolve: return "Bad resolve";
    case SigStatus::Manual: return "Manual";
    }
    return "?";
}

bool resolveAt(const std::string& resolve, uint64_t match, uint64_t base, uint64_t manualRva, bool isValue,
               const MemoryReadFn& read, uint64_t& out, std::string& err, const MemoryReadFn* derefRead)
{
    out = 0;
    err.clear();
    uint64_t cursor = match;
    bool haveValue = false;
    uint64_t value = 0;
    auto rd = [&](uint64_t at, void* dst, size_t n) { return read && read(at, dst, n); };

    for (std::string_view tokRaw : tokens(resolve)) {
        const std::string tok = lower(tokRaw);
        if (haveValue) { err = "step '" + tok + "' after a value read"; return false; }

        if (tok[0] == '+' || tok[0] == '-') {
            uint64_t n = 0;
            if (!parseU64(std::string_view(tok).substr(1), n)) { err = "bad offset '" + tok + "'"; return false; }
            cursor = tok[0] == '+' ? cursor + n : cursor - n;
        } else if (tok.rfind("rip4", 0) == 0) {
            uint64_t extra = 0;
            if (tok.size() > 4) {
                if (tok[4] != '+' || !parseU64(std::string_view(tok).substr(5), extra) || extra > 16) {
                    err = "bad step '" + tok + "' (expected rip4 or rip4+K)";
                    return false;
                }
            }
            int32_t disp = 0;
            if (!rd(cursor, &disp, 4)) { err = "rip4: cannot read disp32 at " + detail::hex(cursor); return false; }
            cursor = cursor + 4 + extra + static_cast<uint64_t>(static_cast<int64_t>(disp));
        } else if (tok == "call") {
            uint8_t buf[5];
            if (!rd(cursor, buf, 5)) { err = "call: cannot read at " + detail::hex(cursor); return false; }
            if (buf[0] != 0xE8 && buf[0] != 0xE9) {
                err = format("call: expected E8/E9 at %s, found %02X", detail::hex(cursor).c_str(), buf[0]);
                return false;
            }
            int32_t disp;
            std::memcpy(&disp, buf + 1, 4);
            cursor = cursor + 5 + static_cast<uint64_t>(static_cast<int64_t>(disp));
        } else if (tok == "deref") {
            uint64_t p = 0;
            const bool ok = derefRead && *derefRead ? (*derefRead)(cursor, &p, 8) : rd(cursor, &p, 8);
            if (!ok) { err = "deref: cannot read at " + detail::hex(cursor); return false; }
            cursor = p;
        } else if (tok == "rva") {
            if (manualRva == 0) { err = "rva step but no 'rva' key set"; return false; }
            cursor = base + manualRva;
        } else if (tok == "i8" || tok == "u8" || tok == "i16" || tok == "u16" || tok == "i32" || tok == "u32") {
            if (!isValue) { err = "'" + tok + "' requires kind = value"; return false; }
            bool ok = false;
            if (tok == "i8") { int8_t v; ok = rd(cursor, &v, 1); value = static_cast<uint64_t>(static_cast<int64_t>(v)); }
            else if (tok == "u8") { uint8_t v; ok = rd(cursor, &v, 1); value = v; }
            else if (tok == "i16") { int16_t v; ok = rd(cursor, &v, 2); value = static_cast<uint64_t>(static_cast<int64_t>(v)); }
            else if (tok == "u16") { uint16_t v; ok = rd(cursor, &v, 2); value = v; }
            else if (tok == "i32") { int32_t v; ok = rd(cursor, &v, 4); value = static_cast<uint64_t>(static_cast<int64_t>(v)); }
            else { uint32_t v; ok = rd(cursor, &v, 4); value = v; }
            if (!ok) { err = tok + ": cannot read at " + detail::hex(cursor); return false; }
            haveValue = true;
        } else {
            err = "unknown step '" + std::string(tokRaw) + "'";
            return false;
        }
    }

    if (isValue) {
        if (!haveValue) { err = "kind = value needs an i8/u8/i16/u16/i32/u32 step"; return false; }
        out = value;
        return true;
    }
    if (cursor == 0) { err = "resolved to null"; return false; }
    out = cursor;
    return true;
}

SigResult resolveEntry(const SigEntry& s, const ModuleImage& image, const MemoryReadFn& remote)
{
    SigResult r;
    r.name = s.name;
    bool usesRva = false;
    for (std::string_view tok : tokens(s.resolve))
        if (detail::iequals(tok, "rva")) usesRva = true;

    // Reads: static parts of the image from the local copy, everything else from the target.
    const MemoryReadFn read = [&image, &remote](uint64_t a, void* out, size_t n) -> bool {
        const uint64_t rva = a - image.base;
        if (a >= image.base && image.isStatic(rva, n)) {
            std::memcpy(out, image.bytes.data() + rva, n);
            return true;
        }
        if (remote) return remote(a, out, n);
        if (a >= image.base && image.contains(rva, n)) {
            std::memcpy(out, image.bytes.data() + rva, n);
            return true;
        }
        return false;
    };
    const MemoryReadFn* deref = remote ? &remote : nullptr;

    SigStatus st = SigStatus::Unresolved;
    std::string err;
    uint64_t match = 0;
    uint64_t result = 0;

    std::vector<std::string> captureBad;
    if (s.isCapture) captureBad = captureProblems(s);
    if (image.bytes.empty() || !image.textEnd) {
        st = SigStatus::BadResolve;
        err = "game module not parsed";
    } else if (!captureBad.empty()) {
        st = SigStatus::BadResolve;
        err = captureBad.front();
    } else {
        if (!trimC(s.pattern).empty()) {
            Pattern p;
            if (!parsePattern(s.pattern, p)) {
                st = SigStatus::BadResolve;
                err = "invalid pattern";
            } else {
                const auto hits = findAll(p, image.bytes.data(), image.textBegin,
                                          std::min<size_t>(image.textEnd, image.bytes.size()), 64);
                r.matches = hits.size();
                if (!hits.empty()) r.matchAt = image.base + hits.front();
                if (hits.empty()) { st = SigStatus::NotFound; err = "pattern not found"; }
                else if (hits.size() > 1) {
                    st = SigStatus::Ambiguous;
                    err = std::to_string(hits.size()) + (hits.size() >= 64 ? "+" : "") + " matches";
                } else match = image.base + hits.front();
            }
        } else if (!usesRva) {
            st = SigStatus::NotFound;
            err = "no pattern";
        }

        if (usesRva) {
            std::string dslErr;
            if (resolveAt(s.resolve, match, image.base, s.manualRva, s.isValue, read, result, dslErr, deref)) {
                st = SigStatus::Manual;
                err.clear();
            } else {
                st = SigStatus::BadResolve;
                err = std::move(dslErr);
            }
        } else if (match) {
            if (resolveAt(s.resolve, match, image.base, s.manualRva, s.isValue, read, result, err, deref)) st = SigStatus::Ok;
            else st = SigStatus::BadResolve;
        }

        if (!usesRva && st != SigStatus::Ok && st != SigStatus::Manual && s.manualRva) {
            result = s.isValue ? s.manualRva : image.base + s.manualRva;
            err = "pattern: " + err + "; using manual rva";
            st = SigStatus::Manual;
        }
    }
    r.status = st;
    r.result = (st == SigStatus::Ok || st == SigStatus::Manual) ? result : 0;
    r.error = std::move(err);
    return r;
}

}  // namespace paradox
