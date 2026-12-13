/*
 * scan.c - value scanning kernels of pre_native.dll.
 *
 * OWNER: scanner module (paradox_re/scan.py). Only that module binds these exports. Every export is
 * prefixed 'pre_scan_'; internal helpers are static. The general ABI rules of pre_native.c apply:
 * caller-owned buffers, return a count >= 0 or a PRE_E_* status < 0, no state between calls, and the
 * DLL never touches another process (Python reads target memory and passes the bytes in).
 *
 * paradox_re/scan.py contains a pure-Python implementation of every kernel below that must produce
 * identical results; any change to the semantics has to be made in both places.
 *
 * ---------------------------------------------------------------------------------------------------
 * Parameters (pre_scan_params_t, passed by pointer)
 *
 *   vt     PRE_VT_* value type
 *   op     PRE_CMP_* comparison (below)
 *   align  values are tested at absolute addresses that are multiples of align (>= 1)
 *   flags  PRE_SCANF_HI_OPEN: float intervals exclude their upper bound
 *   a, b   operands; integers in .i (int64 bit pattern, also for u64), floats in .f
 *
 * Comparisons. v is the current value, w the previous one (snapshot / refine kernels only). Integer
 * types compare as int64 (signed types) or uint64 (unsigned types); f32 values are widened to double.
 *
 *   op                    integer types                       float types
 *   PRE_CMP_EQ 0          v == a                              a <= v <= b (v < b with HI_OPEN)
 *   PRE_CMP_RANGE 1       a <= v <= b                         same as EQ
 *   PRE_CMP_GT 2          v > a                               v > a
 *   PRE_CMP_LT 3          v < a                               v < a
 *   PRE_CMP_CHANGED 4     v != w                              bit patterns differ
 *   PRE_CMP_UNCHANGED 5   v == w                              bit patterns equal
 *   PRE_CMP_INCREASED 6   v > w                               v > w
 *   PRE_CMP_DECREASED 7   v < w                               v < w
 *   PRE_CMP_INC_BY 8      (v - w) mod 2^bits == a mod 2^bits  a <= v - w <= b (HI_OPEN: < b)
 *   PRE_CMP_DEC_BY 9      (w - v) mod 2^bits == a mod 2^bits  a <= w - v <= b (HI_OPEN: < b)
 *
 * The Python side turns a float "exact value with tolerance" into the interval [a, b] or [a, b).
 * Comparisons with NaN are false (NaN never matches EQ/RANGE/GT/LT/INCREASED/...).
 *
 * ---------------------------------------------------------------------------------------------------
 * int64_t pre_scan_first(const uint8_t* buf, size_t len, uint64_t base, const pre_scan_params_t* p,
 *                        size_t start, uint64_t* out_addrs, uint8_t* out_vals, size_t max_out,
 *                        size_t* next_off)
 *     First scan of one buffer holding target memory [base, base+len). Tests every offset o >= start
 *     with (base + o) % align == 0 and o + size <= len, in ascending order. Matching addresses go to
 *     out_addrs and their raw values (size bytes each) to out_vals, at most max_out of them.
 *     *next_off receives the offset where the scan stopped: past the last tested offset when the
 *     buffer is done, or the offset of the first match that did not fit (call again with
 *     start = *next_off to continue). Only EQ, RANGE, GT and LT are valid. Returns the match count.
 *
 * int64_t pre_scan_snap(const uint8_t* cur, const uint8_t* old, size_t len, uint64_t base,
 *                       const pre_scan_params_t* p, size_t start, uint64_t* out_addrs,
 *                       uint8_t* out_vals, size_t max_out, size_t* next_off)
 *     Like pre_scan_first, but every value is also compared with the value at the same offset of
 *     'old' (a snapshot of the same memory taken earlier). All ops are valid. out_vals receives the
 *     current values.
 *
 * int64_t pre_scan_next(const uint8_t* buf, size_t len, uint64_t base, const pre_scan_params_t* p,
 *                       const uint64_t* addrs, const uint8_t* old_vals, size_t n,
 *                       uint64_t* out_addrs, uint8_t* out_vals, size_t max_out)
 *     Refine a candidate list: for each addrs[i] whose value lies wholly inside [base, base+len),
 *     compare the current value from buf with old_vals[i * size]; survivors (address + current value)
 *     are written in input order. Candidates outside the buffer are dropped. max_out must be >= n
 *     (else PRE_E_SPACE). out_addrs/out_vals may alias addrs/old_vals (in-place filtering).
 *     'align' is not used. Returns the number of survivors.
 *
 * int64_t pre_scan_version(void)
 *     Version of the semantics above (scan.py checks it): currently 1.
 */
#include <string.h>

#include "pre_native.h"

#define PRE_CMP_EQ         0
#define PRE_CMP_RANGE      1
#define PRE_CMP_GT         2
#define PRE_CMP_LT         3
#define PRE_CMP_CHANGED    4
#define PRE_CMP_UNCHANGED  5
#define PRE_CMP_INCREASED  6
#define PRE_CMP_DECREASED  7
#define PRE_CMP_INC_BY     8
#define PRE_CMP_DEC_BY     9
#define PRE_CMP_COUNT      10

#define PRE_SCANF_HI_OPEN  1u

#define PRE_SCAN_VERSION   1

typedef union pre_operand {
    int64_t i;
    double  f;
} pre_operand_t;

typedef struct pre_scan_params {
    int32_t       vt;
    int32_t       op;
    uint32_t      align;
    uint32_t      flags;
    pre_operand_t a;
    pre_operand_t b;
} pre_scan_params_t;

/* Everything one kernel invocation needs (keeps the generated functions' signatures short). */
typedef struct scan_ctx {
    const uint8_t*  buf;       /* current memory */
    const uint8_t*  old;       /* snapshot memory (snap) */
    size_t          len;
    uint64_t        base;
    size_t          start;     /* first offset (already aligned) for first/snap */
    size_t          step;      /* alignment */
    const uint64_t* addrs;     /* candidates (next) */
    const uint8_t*  old_vals;  /* previous values (next) */
    size_t          n_in;
    uint64_t*       out_addrs;
    uint8_t*        out_vals;
    size_t          max_out;
    int             op;
    int             hi_open;
    pre_operand_t   a;
    pre_operand_t   b;
    size_t          next;      /* out: where first/snap stopped */
} scan_ctx;

/* ------------------------------------------------------------------------------------------------
 * Loop shapes. Each expands to a block that tests COND for every value and appends the matches.
 * Inside COND: v = current value (type T), w = previous value (type T; equal to v in LOOP_FIRST).
 */
#define EMIT_MATCH(T, ADDR)                                                         \
    do {                                                                            \
        c->out_addrs[n] = (ADDR);                                                   \
        memcpy(c->out_vals + n * sizeof(T), &v, sizeof(T));                         \
        n++;                                                                        \
    } while (0)

#define LOOP_FIRST(T, COND)                                                         \
    {                                                                               \
        const uint8_t* buf_ = c->buf;                                               \
        const size_t len_ = c->len, step_ = c->step;                                \
        size_t o = c->start;                                                        \
        for (; o + sizeof(T) <= len_; o += step_) {                                 \
            T v, w;                                                                 \
            memcpy(&v, buf_ + o, sizeof(T));                                        \
            w = v;                                                                  \
            (void)w;                                                                \
            if (COND) {                                                             \
                if (n == c->max_out) break;                                         \
                EMIT_MATCH(T, c->base + o);                                         \
            }                                                                       \
        }                                                                           \
        c->next = o;                                                                \
    }

#define LOOP_SNAP(T, COND)                                                          \
    {                                                                               \
        const uint8_t* buf_ = c->buf;                                               \
        const uint8_t* old_ = c->old;                                               \
        const size_t len_ = c->len, step_ = c->step;                                \
        size_t o = c->start;                                                        \
        for (; o + sizeof(T) <= len_; o += step_) {                                 \
            T v, w;                                                                 \
            memcpy(&v, buf_ + o, sizeof(T));                                        \
            memcpy(&w, old_ + o, sizeof(T));                                        \
            if (COND) {                                                             \
                if (n == c->max_out) break;                                         \
                EMIT_MATCH(T, c->base + o);                                         \
            }                                                                       \
        }                                                                           \
        c->next = o;                                                                \
    }

#define LOOP_NEXT(T, COND)                                                          \
    {                                                                               \
        size_t i_;                                                                  \
        for (i_ = 0; i_ < c->n_in; i_++) {                                          \
            const uint64_t addr_ = c->addrs[i_];                                    \
            uint64_t off_;                                                          \
            T v, w;                                                                 \
            if (addr_ < c->base) continue;                                          \
            off_ = addr_ - c->base;                                                 \
            if (off_ > (uint64_t)c->len || (uint64_t)c->len - off_ < sizeof(T)) continue; \
            memcpy(&v, c->buf + off_, sizeof(T));                                   \
            memcpy(&w, c->old_vals + i_ * sizeof(T), sizeof(T));                    \
            if (COND) EMIT_MATCH(T, addr_);                                         \
        }                                                                           \
    }

/* ------------------------------------------------------------------------------------------------
 * Operator dispatch: one switch per (loop shape, type); the loops themselves never branch on op.
 * W is the wide comparison type: int64_t for signed, uint64_t for unsigned integers.
 */
#define DISPATCH_INT(LOOP, T, W)                                                    \
    {                                                                               \
        const W a_ = (W)c->a.i, b_ = (W)c->b.i;                                     \
        const uint64_t mask_ = (~(uint64_t)0) >> (64 - 8 * sizeof(T));              \
        const uint64_t am_ = (uint64_t)c->a.i & mask_;                              \
        switch (c->op) {                                                            \
        case PRE_CMP_EQ:        LOOP(T, (W)v == a_) break;                          \
        case PRE_CMP_RANGE:     LOOP(T, (W)v >= a_ && (W)v <= b_) break;            \
        case PRE_CMP_GT:        LOOP(T, (W)v > a_) break;                           \
        case PRE_CMP_LT:        LOOP(T, (W)v < a_) break;                           \
        case PRE_CMP_CHANGED:   LOOP(T, v != w) break;                              \
        case PRE_CMP_UNCHANGED: LOOP(T, v == w) break;                              \
        case PRE_CMP_INCREASED: LOOP(T, v > w) break;                               \
        case PRE_CMP_DECREASED: LOOP(T, v < w) break;                               \
        case PRE_CMP_INC_BY:    LOOP(T, (((uint64_t)(W)v - (uint64_t)(W)w) & mask_) == am_) break; \
        case PRE_CMP_DEC_BY:    LOOP(T, (((uint64_t)(W)w - (uint64_t)(W)v) & mask_) == am_) break; \
        default: return PRE_E_ARG;                                                  \
        }                                                                           \
    }

#define DISPATCH_FLT(LOOP, T)                                                       \
    {                                                                               \
        const double a_ = c->a.f, b_ = c->b.f;                                      \
        switch (c->op) {                                                            \
        case PRE_CMP_EQ:                                                            \
        case PRE_CMP_RANGE:                                                         \
            if (c->hi_open) LOOP(T, (double)v >= a_ && (double)v < b_)              \
            else LOOP(T, (double)v >= a_ && (double)v <= b_)                        \
            break;                                                                  \
        case PRE_CMP_GT:        LOOP(T, (double)v > a_) break;                      \
        case PRE_CMP_LT:        LOOP(T, (double)v < a_) break;                      \
        case PRE_CMP_CHANGED:   LOOP(T, memcmp(&v, &w, sizeof(T)) != 0) break;      \
        case PRE_CMP_UNCHANGED: LOOP(T, memcmp(&v, &w, sizeof(T)) == 0) break;      \
        case PRE_CMP_INCREASED: LOOP(T, v > w) break;                               \
        case PRE_CMP_DECREASED: LOOP(T, v < w) break;                               \
        case PRE_CMP_INC_BY:                                                        \
            if (c->hi_open) LOOP(T, ((double)v - (double)w) >= a_ && ((double)v - (double)w) < b_) \
            else LOOP(T, ((double)v - (double)w) >= a_ && ((double)v - (double)w) <= b_)          \
            break;                                                                  \
        case PRE_CMP_DEC_BY:                                                        \
            if (c->hi_open) LOOP(T, ((double)w - (double)v) >= a_ && ((double)w - (double)v) < b_) \
            else LOOP(T, ((double)w - (double)v) >= a_ && ((double)w - (double)v) <= b_)          \
            break;                                                                  \
        default: return PRE_E_ARG;                                                  \
        }                                                                           \
    }

/* One kernel function per (loop shape, value type), plus a table indexed by PRE_VT_*. */
#define DEF_INT_KERNEL(NAME, LOOP, T, W)                                            \
    static int64_t NAME(scan_ctx* c)                                                \
    {                                                                               \
        size_t n = 0;                                                               \
        DISPATCH_INT(LOOP, T, W)                                                    \
        return (int64_t)n;                                                          \
    }
#define DEF_FLT_KERNEL(NAME, LOOP, T)                                               \
    static int64_t NAME(scan_ctx* c)                                                \
    {                                                                               \
        size_t n = 0;                                                               \
        DISPATCH_FLT(LOOP, T)                                                       \
        return (int64_t)n;                                                          \
    }
#define DEF_KERNEL_SET(LOOP, SUF)                                                   \
    DEF_INT_KERNEL(k_##SUF##_i8,  LOOP, int8_t,   int64_t)                          \
    DEF_INT_KERNEL(k_##SUF##_u8,  LOOP, uint8_t,  uint64_t)                         \
    DEF_INT_KERNEL(k_##SUF##_i16, LOOP, int16_t,  int64_t)                          \
    DEF_INT_KERNEL(k_##SUF##_u16, LOOP, uint16_t, uint64_t)                         \
    DEF_INT_KERNEL(k_##SUF##_i32, LOOP, int32_t,  int64_t)                          \
    DEF_INT_KERNEL(k_##SUF##_u32, LOOP, uint32_t, uint64_t)                         \
    DEF_INT_KERNEL(k_##SUF##_i64, LOOP, int64_t,  int64_t)                          \
    DEF_INT_KERNEL(k_##SUF##_u64, LOOP, uint64_t, uint64_t)                         \
    DEF_FLT_KERNEL(k_##SUF##_f32, LOOP, float)                                      \
    DEF_FLT_KERNEL(k_##SUF##_f64, LOOP, double)                                     \
    static int64_t (*const k_##SUF[PRE_VT_COUNT])(scan_ctx*) = {                    \
        k_##SUF##_i8, k_##SUF##_u8, k_##SUF##_i16, k_##SUF##_u16, k_##SUF##_i32,    \
        k_##SUF##_u32, k_##SUF##_i64, k_##SUF##_u64, k_##SUF##_f32, k_##SUF##_f64   \
    };

#pragma warning(push)
#pragma warning(disable: 4127)   /* conditional expression is constant (sizeof tests in macros) */
DEF_KERNEL_SET(LOOP_FIRST, first)
DEF_KERNEL_SET(LOOP_SNAP, snap)
DEF_KERNEL_SET(LOOP_NEXT, next)
#pragma warning(pop)

/* ------------------------------------------------------------------------------------------------
 * Exports
 */
static int setup(scan_ctx* c, const pre_scan_params_t* p, uint64_t base, size_t start)
{
    size_t mis;
    if (!p || p->vt < 0 || p->vt >= PRE_VT_COUNT || p->op < 0 || p->op >= PRE_CMP_COUNT || p->align == 0)
        return 0;
    memset(c, 0, sizeof(*c));
    c->base = base;
    c->step = p->align;
    c->op = p->op;
    c->hi_open = (p->flags & PRE_SCANF_HI_OPEN) != 0;
    c->a = p->a;
    c->b = p->b;
    /* first offset >= start whose absolute address is a multiple of align */
    mis = (size_t)((base + start) % p->align);
    c->start = start + (mis ? p->align - mis : 0);
    return 1;
}

PRE_API int64_t pre_scan_version(void)
{
    return PRE_SCAN_VERSION;
}

PRE_API int64_t pre_scan_first(const uint8_t* buf, size_t len, uint64_t base, const pre_scan_params_t* p,
                               size_t start, uint64_t* out_addrs, uint8_t* out_vals, size_t max_out,
                               size_t* next_off)
{
    scan_ctx c;
    int64_t n;
    if (!setup(&c, p, base, start) || (!buf && len) || !out_addrs || !out_vals || !next_off)
        return PRE_E_ARG;
    if (p->op > PRE_CMP_LT)
        return PRE_E_ARG;              /* ops comparing with a previous value need pre_scan_snap */
    c.buf = buf;
    c.len = len;
    c.out_addrs = out_addrs;
    c.out_vals = out_vals;
    c.max_out = max_out;
    c.next = c.start;
    n = k_first[p->vt](&c);
    *next_off = c.next;
    return n;
}

PRE_API int64_t pre_scan_snap(const uint8_t* cur, const uint8_t* old, size_t len, uint64_t base,
                              const pre_scan_params_t* p, size_t start, uint64_t* out_addrs,
                              uint8_t* out_vals, size_t max_out, size_t* next_off)
{
    scan_ctx c;
    int64_t n;
    if (!setup(&c, p, base, start) || ((!cur || !old) && len) || !out_addrs || !out_vals || !next_off)
        return PRE_E_ARG;
    c.buf = cur;
    c.old = old;
    c.len = len;
    c.out_addrs = out_addrs;
    c.out_vals = out_vals;
    c.max_out = max_out;
    c.next = c.start;
    n = k_snap[p->vt](&c);
    *next_off = c.next;
    return n;
}

PRE_API int64_t pre_scan_next(const uint8_t* buf, size_t len, uint64_t base, const pre_scan_params_t* p,
                              const uint64_t* addrs, const uint8_t* old_vals, size_t n,
                              uint64_t* out_addrs, uint8_t* out_vals, size_t max_out)
{
    scan_ctx c;
    if (!setup(&c, p, base, 0) || (!buf && len))
        return PRE_E_ARG;
    if (n == 0)
        return 0;
    if (!addrs || !old_vals || !out_addrs || !out_vals)
        return PRE_E_ARG;
    if (max_out < n)
        return PRE_E_SPACE;
    c.buf = buf;
    c.len = len;
    c.addrs = addrs;
    c.old_vals = old_vals;
    c.n_in = n;
    c.out_addrs = out_addrs;
    c.out_vals = out_vals;
    c.max_out = max_out;
    return k_next[p->vt](&c);
}
