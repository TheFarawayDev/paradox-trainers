// Memory services: main-module layout, SEH-guarded access, code patching, pattern scanning,
// writable-region enumeration.
#include "core/core.h"

#include <windows.h>

#include <cstring>
#include <iterator>
#include <mutex>

namespace sc::mem {
namespace {

// ---------------------------------------------------------------- SEH helpers
// These functions must not contain C++ objects that need unwinding (C2712).

int MemFilter(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_GUARD_PAGE:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
        return EXCEPTION_EXECUTE_HANDLER;
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

bool SehCopy(void* dst, const void* src, size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (MemFilter(GetExceptionCode())) {
        return false;
    }
}

// Scans [cur, last] for anchor positions; writes match starts into out[0..cap).
// Returns the number of matches written; *resume = next anchor position to try (nullptr when done).
// *faulted is set if a memory fault ended the scan.
size_t SehScan(const uint8_t* cur, const uint8_t* last, const int16_t* pat, size_t len, size_t anchor,
               uintptr_t* out, size_t cap, const uint8_t** resume, bool* faulted) {
    size_t count = 0;
    *resume = nullptr;
    *faulted = false;
    const int anchorByte = pat[anchor];
    __try {
        while (cur <= last) {
            const auto* hit = static_cast<const uint8_t*>(std::memchr(cur, anchorByte, static_cast<size_t>(last - cur) + 1));
            if (!hit) break;
            const uint8_t* start = hit - anchor;
            size_t i = 0;
            for (; i < len; ++i) {
                const int16_t b = pat[i];
                if (b >= 0 && start[i] != static_cast<uint8_t>(b)) break;
            }
            cur = hit + 1;
            if (i == len) {
                out[count++] = reinterpret_cast<uintptr_t>(start);
                if (count == cap) {
                    *resume = cur <= last ? cur : nullptr;
                    break;
                }
            }
        }
    } __except (MemFilter(GetExceptionCode())) {
        *faulted = true;
        *resume = nullptr;
    }
    return count;
}

// ---------------------------------------------------------------- protection helpers
bool IsReadableProtect(DWORD p) {
    if (p & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD base = p & 0xFF;
    return base == PAGE_READONLY || base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool IsWritableProtect(DWORD p) {
    if (p & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD base = p & 0xFF;
    return base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

// True if every byte of [addr, addr+n) is committed and satisfies pred(protect).
template <class Pred> bool RangeOk(uintptr_t addr, size_t n, Pred pred) {
    if (n == 0) return true;
    if (addr == 0 || addr + n < addr) return false;
    const uintptr_t end = addr + n;
    uintptr_t cur = addr;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof mbi) == 0) return false;
        if (mbi.State != MEM_COMMIT || !pred(mbi.Protect)) return false;
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

// Rough frequency class of a byte in x64 code; the scanner anchors on the rarest literal byte.
int ByteCommonness(uint8_t b) {
    switch (b) {
    case 0x00: case 0xFF: case 0xCC: case 0x48: case 0x8B: case 0x89: case 0x4C: case 0x0F:
    case 0x24: case 0x44: case 0x8D: case 0x90:
        return 2;
    case 0x01: case 0x08: case 0x10: case 0x20: case 0x40: case 0x41: case 0x45: case 0x49: case 0x74:
    case 0x75: case 0x83: case 0x85: case 0xC0: case 0xC3: case 0xE8: case 0xEB: case 0x33: case 0xC7:
        return 1;
    default:
        return 0;
    }
}

std::once_flag g_gameOnce;
Module         g_game;
std::mutex     g_patchMutex;

void ParseGameModule() {
    auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    if (!base) return;
    IMAGE_DOS_HEADER dos;
    if (!ReadBytes(reinterpret_cast<uintptr_t>(base), &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE) return;
    const uintptr_t ntAddr = reinterpret_cast<uintptr_t>(base) + static_cast<uint32_t>(dos.e_lfanew);
    IMAGE_NT_HEADERS64 nt;
    if (!ReadBytes(ntAddr, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE) return;

    Module m;
    m.base = reinterpret_cast<uintptr_t>(base);
    m.size = nt.OptionalHeader.SizeOfImage;
    m.timestamp = nt.FileHeader.TimeDateStamp;

    const uintptr_t secAddr = ntAddr + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    uintptr_t firstCodeBegin = 0, firstCodeEnd = 0;
    for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sh;
        if (!ReadBytes(secAddr + i * sizeof(IMAGE_SECTION_HEADER), &sh, sizeof sh)) break;
        char name[IMAGE_SIZEOF_SHORT_NAME + 1] = {};
        std::memcpy(name, sh.Name, IMAGE_SIZEOF_SHORT_NAME);
        size_t vsize = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
        uintptr_t b = m.base + sh.VirtualAddress;
        uintptr_t e = b + vsize;
        if (e > m.base + m.size) e = m.base + m.size;
        if (std::strcmp(name, ".text") == 0 && !m.textBegin) { m.textBegin = b; m.textEnd = e; }
        else if (std::strcmp(name, ".data") == 0 && !m.dataBegin) { m.dataBegin = b; m.dataEnd = e; }
        else if (std::strcmp(name, ".rdata") == 0 && !m.rdataBegin) { m.rdataBegin = b; m.rdataEnd = e; }
        if (!firstCodeBegin && (sh.Characteristics & IMAGE_SCN_CNT_CODE)) { firstCodeBegin = b; firstCodeEnd = e; }
    }
    if (!m.textBegin && firstCodeBegin) { m.textBegin = firstCodeBegin; m.textEnd = firstCodeEnd; }
    g_game = m;
}

} // namespace

const Module& Game() {
    std::call_once(g_gameOnce, ParseGameModule);
    return g_game;
}

bool ReadBytes(uintptr_t addr, void* out, size_t n) {
    if (n == 0) return true;
    if (!out || addr < 0x10000 || addr + n < addr) return false;
    return SehCopy(out, reinterpret_cast<const void*>(addr), n);
}

bool WriteBytes(uintptr_t addr, const void* in, size_t n) {
    if (n == 0) return true;
    if (!in || addr < 0x10000 || addr + n < addr) return false;
    // Data writes never change page protection: a read-only target means a wrong pointer.
    if (!RangeOk(addr, n, IsWritableProtect)) return false;
    return SehCopy(reinterpret_cast<void*>(addr), in, n);
}

bool IsReadable(uintptr_t addr, size_t n) {
    if (addr < 0x10000) return false;
    return RangeOk(addr, n, IsReadableProtect);
}

bool PatchCode(uintptr_t addr, const void* bytes, size_t n, std::vector<uint8_t>* original) {
    if (n == 0) return true;
    if (!bytes || addr < 0x10000 || addr + n < addr) return false;
    std::lock_guard lk(g_patchMutex);

    if (original) {
        original->resize(n);
        if (!ReadBytes(addr, original->data(), n)) { original->clear(); return false; }
    }

    // Unprotect page by page so pages with different protections are restored exactly.
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t page = si.dwPageSize ? si.dwPageSize : 0x1000;
    const uintptr_t first = addr & ~(page - 1);
    const uintptr_t last = (addr + n - 1) & ~(page - 1);
    struct Saved { uintptr_t page; DWORD prot; };
    std::vector<Saved> saved;
    bool ok = true;
    for (uintptr_t p = first; p <= last; p += page) {
        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<LPVOID>(p), 1, PAGE_EXECUTE_READWRITE, &old)) { ok = false; break; }
        saved.push_back({p, old});
    }
    if (ok) ok = SehCopy(reinterpret_cast<void*>(addr), bytes, n);
    for (const Saved& s : saved) {
        DWORD tmp = 0;
        VirtualProtect(reinterpret_cast<LPVOID>(s.page), 1, s.prot, &tmp);
    }
    if (ok) FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), n);
    else SC_WARN("core", "PatchCode failed at %p (%zu bytes)", reinterpret_cast<void*>(addr), n);
    return ok;
}

bool ParsePattern(std::string_view ida, Pattern& out) {
    out.bytes.clear();
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    size_t i = 0;
    bool anyLiteral = false;
    while (i < ida.size()) {
        const char c = ida[i];
        if (c == ' ' || c == '\t' || c == ',' || c == '\r' || c == '\n') { ++i; continue; }
        size_t j = i;
        while (j < ida.size() && ida[j] != ' ' && ida[j] != '\t' && ida[j] != ',' && ida[j] != '\r' && ida[j] != '\n') ++j;
        std::string_view tok = ida.substr(i, j - i);
        i = j;
        if (tok.find_first_not_of('?') == std::string_view::npos) {
            // "?" or "??" = one wildcard byte; "????" = two.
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
    if (!anyLiteral) { out.bytes.clear(); return false; } // empty or all-wildcard patterns are useless
    return true;
}

std::vector<uintptr_t> FindAll(const Pattern& p, uintptr_t begin, uintptr_t end, size_t maxResults) {
    std::vector<uintptr_t> results;
    const size_t len = p.bytes.size();
    if (len == 0 || begin == 0 || end <= begin || end - begin < len) return results;
    if (maxResults == 0) maxResults = SIZE_MAX;

    size_t anchor = SIZE_MAX;
    int best = 100;
    for (size_t i = 0; i < len; ++i) {
        if (p.bytes[i] < 0) continue;
        const int score = ByteCommonness(static_cast<uint8_t>(p.bytes[i]));
        if (score < best) { best = score; anchor = i; if (score == 0) break; }
    }
    if (anchor == SIZE_MAX) return results;

    // Scan only committed, readable runs (adjacent readable regions merged) so unreadable holes and
    // guard pages are skipped instead of silently ending the scan - a truncated scan could report an
    // ambiguous signature as unique.
    uintptr_t chunk[256];
    uintptr_t pos = begin;
    while (pos < end && results.size() < maxResults) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<LPCVOID>(pos), &mbi, sizeof mbi) == 0) break;
        uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= pos) break;
        if (regionEnd > end) regionEnd = end;
        if (mbi.State != MEM_COMMIT || !IsReadableProtect(mbi.Protect)) { pos = regionEnd; continue; }
        const uintptr_t runBegin = pos;
        uintptr_t runEnd = regionEnd;
        while (runEnd < end) {
            if (VirtualQuery(reinterpret_cast<LPCVOID>(runEnd), &mbi, sizeof mbi) == 0) break;
            if (mbi.State != MEM_COMMIT || !IsReadableProtect(mbi.Protect)) break;
            const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (next <= runEnd) break;
            runEnd = next < end ? next : end;
        }
        pos = runEnd;
        if (runEnd - runBegin < len) continue;

        const auto* cur = reinterpret_cast<const uint8_t*>(runBegin + anchor);
        const auto* last = reinterpret_cast<const uint8_t*>(runEnd - len + anchor);
        while (cur && results.size() < maxResults) {
            const size_t want = maxResults - results.size();
            const size_t cap = want < std::size(chunk) ? want : std::size(chunk);
            const uint8_t* resume = nullptr;
            bool faulted = false;
            const size_t got = SehScan(cur, last, p.bytes.data(), len, anchor, chunk, cap, &resume, &faulted);
            results.insert(results.end(), chunk, chunk + got);
            if (faulted) {
                SC_WARN("core", "FindAll: memory fault while scanning %p-%p, results may be incomplete",
                        reinterpret_cast<void*>(runBegin), reinterpret_cast<void*>(runEnd));
                break;
            }
            cur = resume;
        }
    }
    return results;
}

void ForEachWritableRegion(const std::function<bool(const Region&)>& cb) {
    if (!cb) return;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t addr = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
    const uintptr_t maxAddr = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);
    while (addr < maxAddr) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof mbi) == 0) break;
        const uintptr_t regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t next = regionBase + mbi.RegionSize;
        if (next <= addr) break;
        const DWORD prot = mbi.Protect;
        const DWORD baseProt = prot & 0xFF;
        const bool writable = baseProt == PAGE_READWRITE || baseProt == PAGE_WRITECOPY || baseProt == PAGE_EXECUTE_READWRITE;
        if (mbi.State == MEM_COMMIT && writable && !(prot & (PAGE_GUARD | PAGE_NOACCESS)) &&
            (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_IMAGE)) {
            Region r{regionBase, mbi.RegionSize, prot, mbi.Type};
            if (!cb(r)) return;
        }
        addr = next;
    }
}

} // namespace sc::mem
