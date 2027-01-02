/*
 * Lunivect Core - threads and synchronization primitives.
 * SPDX-License-Identifier: MIT
 *
 * Why not <threads.h>: unavailable or incomplete on MSVC and Apple platforms.
 * Mutex and condition variable live in caller-provided storage (no allocation), so they
 * can be embedded in other structures. They are not recursive.
 * @stability stable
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

/** Must be destroyed with lnv_mutex_destroy. @thread any-thread @ownership Initializes caller-owned `mutex`. @return LNV_OK or LNV_ERR_UNSUPPORTED. */
LNV_MUST_CHECK LNV_API LnvResult lnv_mutex_init(LnvMutex *mutex);
/** @thread any-thread (exclusive; no thread holding or waiting on `mutex`) @ownership Releases resources held by `mutex`. @return None. */
LNV_API void lnv_mutex_destroy(LnvMutex *mutex);
/** @thread any-thread @ownership Borrows `mutex`. @return None. */
LNV_API void lnv_mutex_lock(LnvMutex *mutex);
/** @thread any-thread @ownership Borrows `mutex`. @return true if lock was acquired, false otherwise. */
LNV_API bool lnv_mutex_try_lock(LnvMutex *mutex);
/** @thread any-thread (owning lock holder) @ownership Borrows `mutex`. @return None. */
LNV_API void lnv_mutex_unlock(LnvMutex *mutex);

/** @thread any-thread @ownership Initializes caller-owned `cond`. @return LNV_OK or LNV_ERR_UNSUPPORTED. */
LNV_MUST_CHECK LNV_API LnvResult lnv_cond_init(LnvCondVar *cond);
/** @thread any-thread (exclusive; no waiters) @ownership Releases resources held by `cond`. @return None. */
LNV_API void lnv_cond_destroy(LnvCondVar *cond);
/** Atomically unlocks `mutex` and waits. Spurious wake-ups are possible; always wait in a loop. @thread any-thread (holding `mutex`) @ownership Borrows `cond` and `mutex`. @return None. */
LNV_API void lnv_cond_wait(LnvCondVar *cond, LnvMutex *mutex);
/** Waits at most `timeout_ns` (monotonic). @thread any-thread (holding `mutex`) @ownership Borrows `cond` and `mutex`. @return LNV_OK if signalled (or spurious), LNV_ERR_TIMEOUT otherwise. */
LNV_API LnvResult lnv_cond_wait_timeout(LnvCondVar *cond, LnvMutex *mutex, int64_t timeout_ns);
/** @thread any-thread @ownership Borrows `cond`. @return None. */
LNV_API void lnv_cond_signal(LnvCondVar *cond);
/** @thread any-thread @ownership Borrows `cond`. @return None. */
LNV_API void lnv_cond_broadcast(LnvCondVar *cond);

/* Counting semaphore built on a mutex and a condition variable. Not for real-time threads. */
typedef struct LnvSemaphore {
    LnvMutex mutex_;
    LnvCondVar cond_;
    uint32_t count_;
} LnvSemaphore;

/** @thread any-thread @ownership Initializes caller-owned `sem`. @return LNV_OK or LNV_ERR_OUT_OF_MEMORY. */
LNV_MUST_CHECK LNV_API LnvResult lnv_semaphore_init(LnvSemaphore *sem, uint32_t initial_count);
/** Precondition: no thread is waiting. @thread any-thread (exclusive) @ownership Releases resources held by `sem`. @return None. */
LNV_API void lnv_semaphore_destroy(LnvSemaphore *sem);
/** Add `count` permits and wake up to `count` waiters. The count saturates at UINT32_MAX. @thread any-thread @ownership Borrows `sem`. @return None. */
LNV_API void lnv_semaphore_post(LnvSemaphore *sem, uint32_t count);
/** Take one permit, blocking until one is available. @thread any-thread @ownership Borrows `sem`. @return None. */
LNV_API void lnv_semaphore_wait(LnvSemaphore *sem);
/** Take one permit if available without blocking. @thread any-thread @ownership Borrows `sem`. @return true if a permit was taken, false otherwise. */
LNV_API bool lnv_semaphore_try_wait(LnvSemaphore *sem);
/** Take one permit, waiting at most `timeout_ns`. @thread any-thread @ownership Borrows `sem`. @return LNV_OK or LNV_ERR_TIMEOUT. */
LNV_API LnvResult lnv_semaphore_wait_timeout(LnvSemaphore *sem, int64_t timeout_ns);

/* One-time initialization. Zero-initialize: LnvOnce once = LNV_ONCE_INIT; */
typedef struct LnvOnce { LnvAtomicU32 state_; } LnvOnce;
#define LNV_ONCE_INIT {{0u}}
/** Runs `fn(user)` exactly once across all threads; other callers wait until it finished. @thread any-thread @ownership Borrows `once` and `user`. @return None. */
LNV_API void lnv_once(LnvOnce *once, void (*fn)(void *user), void *user);

/* Threads */
typedef struct LnvThread LnvThread;
typedef void (*LnvThreadFn)(void *user);

/**
 * Start a thread running fn(user).
 * @param allocator  Used for the thread record; NULL = default allocator.
 * @param name       Optional debug name (UTF-8), applied to the new thread.
 * @param out_thread Receives the thread; must be joined with lnv_thread_join exactly once.
 * @ownership Caller owns `*out_thread`; join with `lnv_thread_join`. `allocator` (if non-NULL) must outlive it.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (thread creation failed).
 * @thread any-thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_thread_create(const LnvAllocator *allocator, LnvThreadFn fn, void *user,
                                                   const char *name, LnvThread **out_thread);
/** Wait for the thread to finish and release it. Accepts NULL. @thread any-thread (not the thread itself; join exactly once) @ownership Consumes `thread`. @return None. */
LNV_API void lnv_thread_join(LnvThread *thread);

/** Operating-system thread id of the calling thread (stable for its lifetime, never 0). @thread any-thread @ownership None. @return Non-zero OS thread id. */
LNV_API uint64_t lnv_thread_current_id(void);
/** Set the debug name of the calling thread (best effort, may be truncated by the OS). @thread any-thread @ownership Borrows `name`. @return None. */
LNV_API void lnv_thread_set_current_name(const char *name);
/** Yield execution to another runnable thread. @thread any-thread @ownership None. @return None. */
LNV_API void lnv_thread_yield(void);

/* Scheduling hints (docs/architecture/08-threading.md §6). */
typedef uint32_t LnvThreadPriority;
#define LNV_THREAD_PRIORITY_LOW 0u      /* background work, e.g. job workers */
#define LNV_THREAD_PRIORITY_NORMAL 1u
#define LNV_THREAD_PRIORITY_HIGH 2u     /* latency-sensitive UI/render threads */
#define LNV_THREAD_PRIORITY_AUDIO 3u    /* real-time audio: MMCSS "Pro Audio" / SCHED_FIFO */

/**
 * Apply a priority hint to the calling thread. Best effort: on failure the thread keeps its
 * previous priority and the caller decides whether to log the downgrade.
 * Mechanisms: Windows SetThreadPriority, MMCSS for AUDIO; Linux per-thread nice value, SCHED_FIFO
 * for AUDIO; Android per-thread nice value (AUDIO = -16); Apple platforms pthread_set_qos_class_self_np
 * (AUDIO uses QOS_CLASS_USER_INTERACTIVE).
 * @ownership Value arguments; affects only the calling thread.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ACCESS_DENIED (needs a privilege the process
 *         lacks, e.g. RLIMIT_RTPRIO for SCHED_FIFO), LNV_ERR_UNSUPPORTED (no mechanism on this platform).
 * @thread any-thread (affects only the calling thread)
 */
LNV_API LnvResult lnv_thread_set_current_priority(LnvThreadPriority priority);

typedef struct LnvCpuInfo {
    uint32_t logical_cores;    /* CPUs this process may run on; always >= 1 */
    uint32_t physical_cores;   /* 0 if the platform does not report it */
} LnvCpuInfo;

/** Processor counts, queried from the OS on each call. @thread any-thread @ownership None. @return Value `LnvCpuInfo`. */
LNV_API LnvCpuInfo lnv_cpu_info(void);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_THREAD_H */
