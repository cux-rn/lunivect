/*
 * Lunivect Core - atomic operations.
 * SPDX-License-Identifier: MIT
 *
 * Why not <stdatomic.h>: it is not usable from C++17, and MSVC's C11 atomics support is
 * recent. These wrappers use __atomic builtins (GCC/Clang, including clang-cl) and the
 * Interlocked intrinsics on MSVC (same approach as the MSVC STL). Objects must be
 * naturally aligned, which the struct definitions guarantee.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_ATOMIC_H
#define LUNIVECT_CORE_ATOMIC_H

#include "lunivect/core/base.h"

#if defined(LNV_COMPILER_MSVC)
#  include <intrin.h>
#endif

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvMemoryOrder;
/* Values match the GCC __ATOMIC_* constants. */
#define LNV_ORDER_RELAXED 0u
#define LNV_ORDER_ACQUIRE 2u
#define LNV_ORDER_RELEASE 3u
#define LNV_ORDER_ACQ_REL 4u
#define LNV_ORDER_SEQ_CST 5u

typedef struct LnvAtomicU32 { volatile uint32_t v; } LnvAtomicU32;
typedef struct LnvAtomicU64 { volatile uint64_t v; } LnvAtomicU64;
typedef struct LnvAtomicPtr { void *volatile v; } LnvAtomicPtr;

LNV_STATIC_ASSERT(sizeof(void *) == 8 || sizeof(void *) == 4, "unexpected pointer size");

#if defined(LNV_COMPILER_GNU_LIKE)

LNV_INLINE int lnv_atomic_failure_order_(LnvMemoryOrder o)
{
    return o == LNV_ORDER_ACQ_REL ? (int)LNV_ORDER_ACQUIRE : o == LNV_ORDER_RELEASE ? (int)LNV_ORDER_RELAXED : (int)o;
}

#define LNV_ATOMIC_GNU_IMPL_(suffix, T, Atomic)                                                          \
    LNV_INLINE T lnv_atomic_load_##suffix(const Atomic *a, LnvMemoryOrder o)                             \
    { return __atomic_load_n(&a->v, (int)o); }                                                           \
    LNV_INLINE void lnv_atomic_store_##suffix(Atomic *a, T value, LnvMemoryOrder o)                      \
    { __atomic_store_n(&a->v, value, (int)o); }                                                          \
    LNV_INLINE T lnv_atomic_exchange_##suffix(Atomic *a, T value, LnvMemoryOrder o)                      \
    { return __atomic_exchange_n(&a->v, value, (int)o); }                                                \
    LNV_INLINE bool lnv_atomic_cas_##suffix(Atomic *a, T *expected, T desired, LnvMemoryOrder o)         \
    { return __atomic_compare_exchange_n(&a->v, expected, desired, false, (int)o, lnv_atomic_failure_order_(o)); }

LNV_ATOMIC_GNU_IMPL_(u32, uint32_t, LnvAtomicU32)
LNV_ATOMIC_GNU_IMPL_(u64, uint64_t, LnvAtomicU64)
LNV_ATOMIC_GNU_IMPL_(ptr, void *, LnvAtomicPtr)
#undef LNV_ATOMIC_GNU_IMPL_

LNV_INLINE uint32_t lnv_atomic_fetch_add_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o) { return __atomic_fetch_add(&a->v, v, (int)o); }
LNV_INLINE uint32_t lnv_atomic_fetch_sub_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o) { return __atomic_fetch_sub(&a->v, v, (int)o); }
LNV_INLINE uint32_t lnv_atomic_fetch_or_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o) { return __atomic_fetch_or(&a->v, v, (int)o); }
LNV_INLINE uint32_t lnv_atomic_fetch_and_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o) { return __atomic_fetch_and(&a->v, v, (int)o); }
LNV_INLINE uint64_t lnv_atomic_fetch_add_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o) { return __atomic_fetch_add(&a->v, v, (int)o); }
LNV_INLINE uint64_t lnv_atomic_fetch_sub_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o) { return __atomic_fetch_sub(&a->v, v, (int)o); }

LNV_INLINE void lnv_atomic_thread_fence(LnvMemoryOrder o)
{
    if (o != LNV_ORDER_RELAXED) __atomic_thread_fence((int)o);
}

LNV_INLINE void lnv_cpu_relax(void)
{
#if defined(LNV_ARCH_X64) || defined(LNV_ARCH_X86)
    __builtin_ia32_pause();
#elif defined(LNV_ARCH_ARM64) || defined(LNV_ARCH_ARM32)
    __asm__ __volatile__("yield");
#endif
}

#else /* MSVC */

#if defined(LNV_ARCH_ARM64)
#  define LNV_MSVC_BARRIER_() __dmb(_ARM64_BARRIER_ISH)
#else
#  define LNV_MSVC_BARRIER_() _ReadWriteBarrier()
#endif

LNV_INLINE uint32_t lnv_atomic_load_u32(const LnvAtomicU32 *a, LnvMemoryOrder o)
{
    uint32_t r;
    if (o == LNV_ORDER_SEQ_CST) LNV_MSVC_BARRIER_();    /* not before an Interlocked function that this thread has called */
    r = (uint32_t)__iso_volatile_load32((const volatile int *)&a->v);
    if (o != LNV_ORDER_RELAXED) LNV_MSVC_BARRIER_();
    return r;
}
LNV_INLINE void lnv_atomic_store_u32(LnvAtomicU32 *a, uint32_t value, LnvMemoryOrder o)
{
    if (o == LNV_ORDER_SEQ_CST) { (void)_InterlockedExchange((volatile long *)&a->v, (long)value); return; }
    if (o != LNV_ORDER_RELAXED) LNV_MSVC_BARRIER_();
    __iso_volatile_store32((volatile int *)&a->v, (int)value);
}
LNV_INLINE uint32_t lnv_atomic_exchange_u32(LnvAtomicU32 *a, uint32_t value, LnvMemoryOrder o)
{
    (void)o;
    return (uint32_t)_InterlockedExchange((volatile long *)&a->v, (long)value);
}
LNV_INLINE bool lnv_atomic_cas_u32(LnvAtomicU32 *a, uint32_t *expected, uint32_t desired, LnvMemoryOrder o)
{
    uint32_t prev = (uint32_t)_InterlockedCompareExchange((volatile long *)&a->v, (long)desired, (long)*expected);
    (void)o;
    if (prev == *expected) return true;
    *expected = prev;
    return false;
}
LNV_INLINE uint32_t lnv_atomic_fetch_add_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
{ (void)o; return (uint32_t)_InterlockedExchangeAdd((volatile long *)&a->v, (long)v); }
LNV_INLINE uint32_t lnv_atomic_fetch_sub_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
{ (void)o; return (uint32_t)_InterlockedExchangeAdd((volatile long *)&a->v, -(long)v); }
LNV_INLINE uint32_t lnv_atomic_fetch_or_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
{ (void)o; return (uint32_t)_InterlockedOr((volatile long *)&a->v, (long)v); }
LNV_INLINE uint32_t lnv_atomic_fetch_and_u32(LnvAtomicU32 *a, uint32_t v, LnvMemoryOrder o)
{ (void)o; return (uint32_t)_InterlockedAnd((volatile long *)&a->v, (long)v); }

LNV_INLINE uint64_t lnv_atomic_load_u64(const LnvAtomicU64 *a, LnvMemoryOrder o)
{
    uint64_t r;
    if (o == LNV_ORDER_SEQ_CST) LNV_MSVC_BARRIER_();    /* not before an Interlocked function that this thread has called */
    r = (uint64_t)__iso_volatile_load64((const volatile __int64 *)&a->v);
    if (o != LNV_ORDER_RELAXED) LNV_MSVC_BARRIER_();
    return r;
}
LNV_INLINE void lnv_atomic_store_u64(LnvAtomicU64 *a, uint64_t value, LnvMemoryOrder o)
{
    if (o == LNV_ORDER_SEQ_CST) { (void)_InterlockedExchange64((volatile __int64 *)&a->v, (__int64)value); return; }
    if (o != LNV_ORDER_RELAXED) LNV_MSVC_BARRIER_();
    __iso_volatile_store64((volatile __int64 *)&a->v, (__int64)value);
}
LNV_INLINE uint64_t lnv_atomic_exchange_u64(LnvAtomicU64 *a, uint64_t value, LnvMemoryOrder o)
{ (void)o; return (uint64_t)_InterlockedExchange64((volatile __int64 *)&a->v, (__int64)value); }
LNV_INLINE bool lnv_atomic_cas_u64(LnvAtomicU64 *a, uint64_t *expected, uint64_t desired, LnvMemoryOrder o)
{
    uint64_t prev = (uint64_t)_InterlockedCompareExchange64((volatile __int64 *)&a->v, (__int64)desired, (__int64)*expected);
    (void)o;
    if (prev == *expected) return true;
    *expected = prev;
    return false;
}
LNV_INLINE uint64_t lnv_atomic_fetch_add_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o)
{ (void)o; return (uint64_t)_InterlockedExchangeAdd64((volatile __int64 *)&a->v, (__int64)v); }
LNV_INLINE uint64_t lnv_atomic_fetch_sub_u64(LnvAtomicU64 *a, uint64_t v, LnvMemoryOrder o)
{ (void)o; return (uint64_t)_InterlockedExchangeAdd64((volatile __int64 *)&a->v, -(__int64)v); }

LNV_INLINE void *lnv_atomic_load_ptr(const LnvAtomicPtr *a, LnvMemoryOrder o)
{ return (void *)(uintptr_t)lnv_atomic_load_u64((const LnvAtomicU64 *)(const void *)a, o); }
LNV_INLINE void lnv_atomic_store_ptr(LnvAtomicPtr *a, void *value, LnvMemoryOrder o)
{ lnv_atomic_store_u64((LnvAtomicU64 *)(void *)a, (uint64_t)(uintptr_t)value, o); }
LNV_INLINE void *lnv_atomic_exchange_ptr(LnvAtomicPtr *a, void *value, LnvMemoryOrder o)
{ return (void *)(uintptr_t)lnv_atomic_exchange_u64((LnvAtomicU64 *)(void *)a, (uint64_t)(uintptr_t)value, o); }
LNV_INLINE bool lnv_atomic_cas_ptr(LnvAtomicPtr *a, void **expected, void *desired, LnvMemoryOrder o)
{ return lnv_atomic_cas_u64((LnvAtomicU64 *)(void *)a, (uint64_t *)(void *)expected, (uint64_t)(uintptr_t)desired, o); }

LNV_INLINE void lnv_atomic_thread_fence(LnvMemoryOrder o)
{
    if (o == LNV_ORDER_RELAXED) return;
#if defined(LNV_ARCH_X64)
    if (o == LNV_ORDER_SEQ_CST) { __faststorefence(); return; }
    _ReadWriteBarrier();
#else
    __dmb(_ARM64_BARRIER_ISH);
#endif
}

LNV_INLINE void lnv_cpu_relax(void)
{
#if defined(LNV_ARCH_X64)
    _mm_pause();
#else
    __yield();
#endif
}

#undef LNV_MSVC_BARRIER_
#endif /* compiler */

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_ATOMIC_H */
