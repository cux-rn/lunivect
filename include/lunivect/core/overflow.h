/*
 * Lunivect Core - checked integer arithmetic.
 * SPDX-License-Identifier: MIT
 *
 * Every size computation that involves untrusted or caller-provided values must go through
 * these helpers (CONTRIBUTING.md §3.2). They return true when the operation overflowed;
 * in that case *out is set to 0.
 */
#ifndef LUNIVECT_CORE_OVERFLOW_H
#define LUNIVECT_CORE_OVERFLOW_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

LNV_INLINE bool lnv_add_overflow_size(size_t a, size_t b, size_t *out)
{
#if defined(LNV_COMPILER_GNU_LIKE)
    if (__builtin_add_overflow(a, b, out)) { *out = 0; return true; }
    return false;
#else
    if (a > SIZE_MAX - b) { *out = 0; return true; }
    *out = a + b;
    return false;
#endif
}

LNV_INLINE bool lnv_mul_overflow_size(size_t a, size_t b, size_t *out)
{
#if defined(LNV_COMPILER_GNU_LIKE)
    if (__builtin_mul_overflow(a, b, out)) { *out = 0; return true; }
    return false;
#else
    if (a != 0 && b > SIZE_MAX / a) { *out = 0; return true; }
    *out = a * b;
    return false;
#endif
}

LNV_INLINE bool lnv_add_overflow_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (a > UINT64_MAX - b) { *out = 0; return true; }
    *out = a + b;
    return false;
}

LNV_INLINE bool lnv_mul_overflow_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (a != 0 && b > UINT64_MAX / a) { *out = 0; return true; }
    *out = a * b;
    return false;
}

LNV_INLINE bool lnv_is_pow2_size(size_t v)
{
    return v != 0 && (v & (v - 1u)) == 0;
}

/** Round `value` up to a multiple of `align` (power of two). Returns true on overflow. */
LNV_INLINE bool lnv_align_up_size(size_t value, size_t align, size_t *out)
{
    size_t tmp;
    if (lnv_add_overflow_size(value, align - 1u, &tmp)) { *out = 0; return true; }
    *out = tmp & ~(align - 1u);
    return false;
}

/** Smallest power of two >= v (v <= SIZE_MAX/2+1). Returns 0 if not representable. */
LNV_INLINE size_t lnv_next_pow2_size(size_t v)
{
    size_t p = 1;
    if (v > ((size_t)1 << (sizeof(size_t) * 8u - 1u))) return 0;
    while (p < v) p <<= 1u;
    return p;
}

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_OVERFLOW_H */
