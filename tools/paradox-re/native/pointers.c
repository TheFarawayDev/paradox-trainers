/*
 * pointers.c - pointer-map kernels of pre_native.dll.
 *
 * OWNER: pointer module (paradox_re/pointers.py). Only that module binds these exports, so its owner
 * may change these signatures as long as pointers.py changes in the same step. The general ABI rules
 * of pre_native.c apply: caller-owned buffers, counts >= 0, PRE_E_* < 0, no state between calls, no
 * process access (Python reads the target memory and passes it in). Every export is 'pre_ptr_'.
 *
 * A pointer map is an array of pairs (uint64 address, uint64 value) meaning "the qword at 'address'
 * holds 'value', and 'value' points into readable memory". pointers.py keeps an identical
 * pure-Python implementation of both kernels (used when the DLL is missing); tests compare them.
 *
 * int64_t pre_ptr_collect(const uint8_t* buf, size_t len, uint64_t base, size_t align,
 *                         const uint64_t* ranges, size_t nranges, uint64_t* out_pairs, size_t max_pairs)
 *     Scan one buffer holding target memory [base, base+len) for the qwords whose ADDRESS is a
 *     multiple of 'align' (4 or 8) and lies wholly inside the buffer, and whose VALUE lies in one of
 *     the valid ranges. ranges = nranges pairs [lo, hi) sorted ascending and non-overlapping (the
 *     readable regions of the process). Writes (address, value) pairs in ascending address order to
 *     out_pairs (room for 2 * max_pairs uint64s) and returns the number of pairs written. A return
 *     equal to max_pairs means the output may be truncated: the caller resumes after the last
 *     address written. (len / align pairs can never be exceeded.) PRE_E_ARG for a bad alignment or
 *     a null buffer with a non-zero size.
 *
 * int64_t pre_ptr_sort(uint64_t* pairs, size_t npairs, uint64_t* scratch)
 *     Stable sort of the pairs by value (LSD radix sort, 8-bit digits; digits that are equal for all
 *     values are skipped). The input is in ascending address order (as pre_ptr_collect produces it),
 *     so the result is ordered by (value, address). 'scratch' must have room for npairs pairs
 *     (2 * npairs uint64s); its contents afterwards are unspecified. Returns npairs, PRE_E_ARG for a
 *     null buffer.
 */
#include "pre_native.h"

#include <string.h>

/* Index of the range containing v, or -1. ranges: n pairs [lo, hi) sorted ascending. */
static int64_t range_index(uint64_t v, const uint64_t* ranges, size_t n)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (v < ranges[2 * mid])
            hi = mid;
        else if (v >= ranges[2 * mid + 1])
            lo = mid + 1;
        else
            return (int64_t)mid;
    }
    return -1;
}

PRE_API int64_t pre_ptr_collect(const uint8_t* buf, size_t len, uint64_t base, size_t align,
                                const uint64_t* ranges, size_t nranges, uint64_t* out_pairs, size_t max_pairs)
{
    size_t off, count = 0;
    uint64_t lo_all, hi_all;
    int64_t last = -1;   /* index of the range that matched last: neighbouring pointers often share it */

    if (align != 4 && align != 8) return PRE_E_ARG;
    if (len && !buf) return PRE_E_ARG;
    if (nranges && !ranges) return PRE_E_ARG;
    if (max_pairs && !out_pairs) return PRE_E_ARG;
    if (len < 8 || nranges == 0 || max_pairs == 0) return 0;

    lo_all = ranges[0];
    hi_all = ranges[2 * nranges - 1];
    off = (size_t)((align - (size_t)(base % align)) % align);   /* first aligned address */
    for (; off + 8 <= len; off += align) {
        uint64_t v;
        memcpy(&v, buf + off, sizeof v);
        if (v < lo_all || v >= hi_all) continue;
        if (last < 0 || v < ranges[2 * last] || v >= ranges[2 * last + 1]) {
            last = range_index(v, ranges, nranges);
            if (last < 0) continue;
        }
        out_pairs[2 * count] = base + off;
        out_pairs[2 * count + 1] = v;
        if (++count == max_pairs) break;
    }
    return (int64_t)count;
}

PRE_API int64_t pre_ptr_sort(uint64_t* pairs, size_t npairs, uint64_t* scratch)
{
    size_t i, shift;
    uint64_t diff = 0, first;
    uint64_t *src = pairs, *dst = scratch;
    size_t pos[256];

    if (npairs < 2) return (int64_t)npairs;
    if (!pairs || !scratch) return PRE_E_ARG;

    first = pairs[1];
    for (i = 0; i < npairs; ++i) diff |= pairs[2 * i + 1] ^ first;

    for (shift = 0; shift < 64; shift += 8) {
        size_t total = 0;
        if (((diff >> shift) & 0xFF) == 0) continue;   /* every value has the same digit here */
        memset(pos, 0, sizeof pos);
        for (i = 0; i < npairs; ++i) ++pos[(src[2 * i + 1] >> shift) & 0xFF];
        for (i = 0; i < 256; ++i) {
            const size_t c = pos[i];
            pos[i] = total;
            total += c;
        }
        for (i = 0; i < npairs; ++i) {
            const size_t d = pos[(src[2 * i + 1] >> shift) & 0xFF]++;
            dst[2 * d] = src[2 * i];
            dst[2 * d + 1] = src[2 * i + 1];
        }
        {
            uint64_t* t = src;
            src = dst;
            dst = t;
        }
    }
    if (src != pairs) memcpy(pairs, src, npairs * 2 * sizeof(uint64_t));
    return (int64_t)npairs;
}
