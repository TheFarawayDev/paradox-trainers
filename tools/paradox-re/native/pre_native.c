/*
 * pre_native.c - core of the Paradox RE native accelerator (pre_native.dll, Windows x64, MSVC).
 *
 * ABI
 * ---
 *  - Plain C functions exported with __declspec(dllexport), default x64 calling convention, loaded
 *    from Python with ctypes.CDLL (paradox_re/native.py). No C runtime objects cross the boundary.
 *  - The DLL never touches another process. Python reads target memory (ReadProcessMemory) into a
 *    buffer and passes (pointer, length, base address) triples; every function is a pure computation
 *    over caller-owned memory. Python owns all allocations; C never frees anything it did not
 *    allocate and keeps no state between calls (functions are thread-safe and re-entrant).
 *  - Integer types: size_t / uint64_t for lengths and addresses, int64_t for return values.
 *    A return value >= 0 is a count; < 0 is a PRE_E_* status (pre_native.h). PRE_E_NOTIMPL means
 *    "stub, use the Python fallback".
 *  - Value types are the PRE_VT_* codes (= paradox_re.types.ValueType.code), little-endian.
 *  - Output arrays are caller-allocated with an explicit capacity; functions write at most that many
 *    items and report truncation as documented per function.
 *
 * Files and owners (see CONTRACTS.md)
 *  - pre_native.h   shared definitions (frozen)
 *  - pre_native.c   ABI/version functions + pattern search (scaffold, frozen)
 *  - scan.c         value scanning (scanner module, paradox_re/scan.py)
 *  - pointers.c     pointer map (pointer module, paradox_re/pointers.py)
 * build.bat compiles all three into native/pre_native.dll.
 *
 * Exports of this file
 *  int64_t pre_abi_version(void)
 *      PRE_ABI_VERSION; Python refuses a DLL whose version differs.
 *  int64_t pre_build_info(char* buf, size_t cap)
 *      NUL-terminated description (compiler + date) in buf; returns its length.
 *  int64_t pre_find_pattern(const uint8_t* data, size_t len, const uint8_t* pat, const uint8_t* mask,
 *                           size_t plen, uint64_t* out, size_t max_out)
 *      Offsets of every (overlapping) match of the masked pattern in data[0..len): byte i matches when
 *      (data[k+i] & mask[i]) == (pat[i] & mask[i]); mask 0xFF = fixed byte, 0x00 = wildcard. Writes at
 *      most max_out offsets in ascending order and returns how many were written (stops searching
 *      once max_out is reached). PRE_E_ARG if plen == 0 or the pattern has no fixed byte.
 */
#include "pre_native.h"

#include <stdio.h>
#include <string.h>

PRE_API int64_t pre_abi_version(void)
{
    return PRE_ABI_VERSION;
}

PRE_API int64_t pre_build_info(char* buf, size_t cap)
{
    char tmp[160];
    int n = _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "pre_native abi %d, msvc %d, built %s %s",
                        PRE_ABI_VERSION, _MSC_VER, __DATE__, __TIME__);
    if (n < 0) n = (int)strlen(tmp);
    if (buf && cap) {
        size_t c = (size_t)n < cap - 1 ? (size_t)n : cap - 1;
        memcpy(buf, tmp, c);
        buf[c] = 0;
    }
    return n;
}

PRE_API int64_t pre_find_pattern(const uint8_t* data, size_t len, const uint8_t* pat, const uint8_t* mask,
                                 size_t plen, uint64_t* out, size_t max_out)
{
    size_t i, best = 0, bestLen = 0, run = 0, runStart = 0, count = 0;

    if (!data || !pat || !mask || plen == 0 || (max_out && !out)) return PRE_E_ARG;

    /* Anchor on the longest run of fixed bytes: memchr its first byte, memcmp the run, then check
       the full masked pattern. */
    for (i = 0; i <= plen; ++i) {
        if (i < plen && mask[i] == 0xFF) {
            if (run == 0) runStart = i;
            ++run;
        } else {
            if (run > bestLen) { bestLen = run; best = runStart; }
            run = 0;
        }
    }
    if (bestLen == 0) return PRE_E_ARG;   /* no fixed byte to anchor on */
    if (len < plen || max_out == 0) return 0;

    {
        const uint8_t first = pat[best];
        const uint8_t* p = data + best;
        const uint8_t* last = data + (len - plen) + best;   /* last anchor position */
        while (p <= last && count < max_out) {
            const uint8_t* hit = (const uint8_t*)memchr(p, first, (size_t)(last - p) + 1);
            if (!hit) break;
            if (memcmp(hit, pat + best, bestLen) == 0) {
                const uint8_t* start = hit - best;
                for (i = 0; i < plen; ++i)
                    if ((start[i] & mask[i]) != (pat[i] & mask[i])) break;
                if (i == plen) out[count++] = (uint64_t)(start - data);
            }
            p = hit + 1;
        }
    }
    return (int64_t)count;
}
