/*
 * Lunivect Core - version, result codes, panic.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/base.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/thread.h"

#include <stdio.h>
#include <stdlib.h>
#if defined(__ANDROID__)
#  include <android/log.h>
#endif

#define LNV_BASE_STR2_(x) #x
#define LNV_BASE_STR_(x) LNV_BASE_STR2_(x)

uint32_t lnv_version(void)
{
    return LNV_VERSION;
}

const char *lnv_build_info(void)
{
    return "Lunivect " LNV_BASE_STR_(LNV_VERSION_MAJOR) "." LNV_BASE_STR_(LNV_VERSION_MINOR) "."
           LNV_BASE_STR_(LNV_VERSION_PATCH)
#if defined(LNV_COMPILER_CLANG)
           " clang " LNV_BASE_STR_(__clang_major__) "." LNV_BASE_STR_(__clang_minor__)
#elif defined(LNV_COMPILER_GCC)
           " gcc " LNV_BASE_STR_(__GNUC__) "." LNV_BASE_STR_(__GNUC_MINOR__)
#elif defined(LNV_COMPILER_MSVC)
           " msvc " LNV_BASE_STR_(_MSC_VER)
#endif
#if defined(LNV_ARCH_X64)
           " x64"
#elif defined(LNV_ARCH_ARM64)
           " arm64"
#else
           " other-arch"
#endif
#if defined(LNV_DEBUG)
           " debug"
#else
           " release"
#endif
#if defined(__cplusplus)
           " c++"
#else
           " c"
#endif
        ;
}

const char *lnv_result_name(LnvResult result)
{
    switch (result) {
#define LNV_RESULT_NAME_CASE_(name, value, desc) case value: return #name;
        LNV_RESULT_LIST(LNV_RESULT_NAME_CASE_)
#undef LNV_RESULT_NAME_CASE_
    default: return "LNV_ERR_UNKNOWN";
    }
}

const char *lnv_result_description(LnvResult result)
{
    switch (result) {
#define LNV_RESULT_DESC_CASE_(name, value, desc) case value: return desc;
        LNV_RESULT_LIST(LNV_RESULT_DESC_CASE_)
#undef LNV_RESULT_DESC_CASE_
    default: return "unknown result code";
    }
}

/* Process-wide panic hook: the one documented exception to "no mutable global state".
 * The handler and its user pointer change together under a spin lock, so lnv_panic never pairs one
 * handler with another's user pointer. Both critical sections are a few loads or stores. */
static LnvAtomicU32 lnv_base_panic_lock_;
static LnvAtomicPtr lnv_base_panic_handler_;
static LnvAtomicPtr lnv_base_panic_user_;

static void lnv_base_panic_lock_acquire_(void)
{
    uint32_t expected = 0;
    while (!lnv_atomic_cas_u32(&lnv_base_panic_lock_, &expected, 1u, LNV_ORDER_ACQUIRE)) {
        expected = 0;
        lnv_thread_yield();
    }
}

static void lnv_base_panic_lock_release_(void)
{
    lnv_atomic_store_u32(&lnv_base_panic_lock_, 0, LNV_ORDER_RELEASE);
}

void lnv_set_panic_handler(LnvPanicHandler handler, void *user)
{
    lnv_base_panic_lock_acquire_();
    lnv_atomic_store_ptr(&lnv_base_panic_user_, user, LNV_ORDER_RELAXED);
    lnv_atomic_store_ptr(&lnv_base_panic_handler_, (void *)(uintptr_t)handler, LNV_ORDER_RELAXED);
    lnv_base_panic_lock_release_();
}

void lnv_panic(const char *file, int line, const char *message)
{
    LnvPanicHandler handler;
    void *user;
    lnv_base_panic_lock_acquire_();
    handler = (LnvPanicHandler)(uintptr_t)lnv_atomic_load_ptr(&lnv_base_panic_handler_, LNV_ORDER_RELAXED);
    user = lnv_atomic_load_ptr(&lnv_base_panic_user_, LNV_ORDER_RELAXED);
    lnv_base_panic_lock_release_();
    if (handler != NULL) {
        handler(file, line, message, user);
    }
    fprintf(stderr, "lunivect panic: %s (%s:%d)\n", message ? message : "(null)", file ? file : "?", line);
    fflush(stderr);
#if defined(__ANDROID__)
    /* It is in the report of the crash, too. */
    __android_log_assert(NULL, "Lunivect", "panic: %s (%s:%d)", message ? message : "(null)", file ? file : "?", line);
#else
    abort();
#endif
}

LnvResult lnv_verify_arg_failed_(const char *file, int line, const char *expression)
{
#if defined(LNV_DEBUG)
    fprintf(stderr, "lunivect: invalid argument: %s (%s:%d)\n", expression, file, line);
#  if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_ERROR, "Lunivect", "invalid argument: %s (%s:%d)", expression, file, line);
#  endif
#else
    LNV_UNUSED(file);
    LNV_UNUSED(line);
    LNV_UNUSED(expression);
#endif
    return LNV_ERR_INVALID_ARGUMENT;
}
