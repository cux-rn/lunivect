/*
 * Lunivect Core - threads and synchronization primitives.
 * SPDX-License-Identifier: MIT
 *
 * Why not <threads.h>: unavailable or incomplete on MSVC and Apple platforms.
 * Mutex and condition variable live in caller-provided storage (no allocation), so they
 * can be embedded in other structures. They are not recursive.
 */
#ifndef LUNIVECT_CORE_THREAD_H
#define LUNIVECT_CORE_THREAD_H

#include "lunivect/core/atomic.h"
#include "lunivect/core/alloc.h"

LNV_EXTERN_C_BEGIN

/* Opaque storage large enough for SRWLOCK / pthread_mutex_t (checked in thread.c). */
typedef union LnvMutex {
    unsigned char storage_[64];
    uint64_t align_u64_;
    void *align_ptr_;
    double align_double_;
} LnvMutex;

typedef union LnvCondVar {
    unsigned char storage_[64];
    uint64_t align_u64_;
    void *align_ptr_;
    double align_double_;
} LnvCondVar;

/** @thread any-thread. Must be destroyed with lnv_mutex_destroy. */
LNV_API LnvResult lnv_mutex_init(LnvMutex *mutex);
LNV_API void lnv_mutex_destroy(LnvMutex *mutex);
LNV_API void lnv_mutex_lock(LnvMutex *mutex);
LNV_API bool lnv_mutex_try_lock(LnvMutex *mutex);
LNV_API void lnv_mutex_unlock(LnvMutex *mutex);

LNV_API LnvResult lnv_cond_init(LnvCondVar *cond);
LNV_API void lnv_cond_destroy(LnvCondVar *cond);
/** Atomically unlocks `mutex` and waits. Spurious wake-ups are possible; always wait in a loop. */
LNV_API void lnv_cond_wait(LnvCondVar *cond, LnvMutex *mutex);
/** Waits at most `timeout_ns` (monotonic). @return LNV_OK if signalled (or spurious), LNV_ERR_TIMEOUT otherwise. */
LNV_API LnvResult lnv_cond_wait_timeout(LnvCondVar *cond, LnvMutex *mutex, int64_t timeout_ns);
LNV_API void lnv_cond_signal(LnvCondVar *cond);
LNV_API void lnv_cond_broadcast(LnvCondVar *cond);

/* One-time initialization. Zero-initialize: LnvOnce once = LNV_ONCE_INIT; */
typedef struct LnvOnce { LnvAtomicU32 state_; } LnvOnce;
#define LNV_ONCE_INIT {{0u}}
/** Runs `fn(user)` exactly once across all threads; other callers wait until it finished. */
LNV_API void lnv_once(LnvOnce *once, void (*fn)(void *user), void *user);

/* Threads */
typedef struct LnvThread LnvThread;
typedef void (*LnvThreadFn)(void *user);

/**
 * Start a thread running fn(user).
 * @param allocator  Used for the thread record; NULL = default allocator.
 * @param name       Optional debug name (UTF-8), applied to the new thread.
 * @param out_thread Receives the thread; must be joined with lnv_thread_join exactly once.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (thread creation failed).
 * @thread any-thread
 */
LNV_API LnvResult lnv_thread_create(const LnvAllocator *allocator, LnvThreadFn fn, void *user,
                                    const char *name, LnvThread **out_thread);
/** Wait for the thread to finish and release it. Accepts NULL. */
LNV_API void lnv_thread_join(LnvThread *thread);

/** Operating-system thread id of the calling thread (stable for its lifetime, never 0). */
LNV_API uint64_t lnv_thread_current_id(void);
/** Set the debug name of the calling thread (best effort, may be truncated by the OS). */
LNV_API void lnv_thread_set_current_name(const char *name);
LNV_API void lnv_thread_yield(void);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_THREAD_H */
