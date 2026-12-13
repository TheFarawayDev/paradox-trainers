/*
 * pre_native.h - shared definitions of the Paradox RE native accelerator (pre_native.dll).
 *
 * This header holds only what every translation unit needs: the export macro, status codes and the
 * value type codes. Function declarations live next to their implementation (pre_native.c, scan.c,
 * pointers.c) so each owner can change its own functions without touching shared files.
 * See pre_native.c for the full ABI description.
 *
 * FROZEN: changing anything here changes the ABI for every module (bump PRE_ABI_VERSION).
 */
#ifndef PRE_NATIVE_H
#define PRE_NATIVE_H

#include <stddef.h>
#include <stdint.h>

#define PRE_ABI_VERSION 1

#ifdef __cplusplus
#define PRE_EXTERN extern "C"
#else
#define PRE_EXTERN
#endif
#define PRE_API PRE_EXTERN __declspec(dllexport)

/* Status codes: functions return a count (>= 0) on success or one of these (< 0). */
#define PRE_OK            0
#define PRE_E_NOTIMPL   (-1)   /* stub: the Python side must use its pure-Python fallback */
#define PRE_E_ARG       (-2)   /* invalid argument (null pointer, bad type code, bad alignment) */
#define PRE_E_SPACE     (-3)   /* output buffer too small (when the function cannot truncate) */

/* Value type codes, identical to paradox_re.types.ValueType.code. Little-endian everywhere. */
#define PRE_VT_I8   0
#define PRE_VT_U8   1
#define PRE_VT_I16  2
#define PRE_VT_U16  3
#define PRE_VT_I32  4
#define PRE_VT_U32  5
#define PRE_VT_I64  6
#define PRE_VT_U64  7
#define PRE_VT_F32  8
#define PRE_VT_F64  9
#define PRE_VT_COUNT 10

/* Size in bytes of a PRE_VT_* type, 0 for an invalid code. */
static __inline size_t pre_vt_size(int vt)
{
    static const unsigned char sizes[PRE_VT_COUNT] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 8};
    return (vt >= 0 && vt < PRE_VT_COUNT) ? sizes[vt] : 0;
}

#endif /* PRE_NATIVE_H */
