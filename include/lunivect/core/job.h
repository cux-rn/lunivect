/*
 * Lunivect Core - jobs: a small executor interface the host can replace, a default
 * worker-thread pool and an inline (single-thread) executor.
 * SPDX-License-Identifier: MIT
 *
 * Design (docs/architecture/06-core.md §8, 08-threading.md):
 *  - A job lives in caller-owned storage (LnvJob), so submitting never allocates and never
 *    fails for lack of queue space.
 *  - Completion is tracked with an LnvJobGroup counter, not per-job handles.
 *  - An executor is a plain function table. Hosts with their own task system implement
 *    `submit` by scheduling a task that calls lnv_job_run(job).
 *  - Nothing in Lunivect requires worker threads: with the inline executor every job runs
 *    on the submitting thread (Embedded mode default).
 * @stability stable
 */
#ifndef LUNIVECT_CORE_JOB_H
#define LUNIVECT_CORE_JOB_H

#include "lunivect/core/thread.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvJobPriority;
#define LNV_JOB_PRIORITY_HIGH 0u     /* e.g. work the next frame waits for */
#define LNV_JOB_PRIORITY_NORMAL 1u
#define LNV_JOB_PRIORITY_LOW 2u      /* e.g. prefetching; may starve while higher work is queued */
#define LNV_JOB_PRIORITY_COUNT 3u

typedef void (*LnvJobFn)(void *user);

/**
 * Completion counter for a set of jobs, in caller storage. Initialize with lnv_job_group_init;
 * a group can be reused for any number of submit/wait rounds.
 */
typedef struct LnvJobGroup {
    LnvAtomicU32 pending_;     /* jobs submitted and not yet finished */
    LnvAtomicU32 finishing_;   /* jobs between "fn returned" and "done touching the group" */
    LnvAtomicU32 waiters_;
    LnvMutex mutex_;
    LnvCondVar cond_;
} LnvJobGroup;

/**
 * One unit of work in caller-owned storage. Set `fn`, `user` and `priority` (lnv_job_make);
 * lnv_job_submit sets `group`. The record must stay valid until its function starts; Lunivect
 * does not touch it afterwards, so `fn` may release or reuse it.
 */
typedef struct LnvJob {
    LnvJobFn fn;
    void *user;
    LnvJobPriority priority;
    LnvJobGroup *group;        /* set by lnv_job_submit; NULL = nobody waits for this job */
    struct LnvJob *next_;      /* reserved for the executor (intrusive queue link) */
} LnvJob;

LNV_INLINE LnvJob lnv_job_make(LnvJobFn fn, void *user, LnvJobPriority priority)
{
    LnvJob j;
    j.fn = fn;
    j.user = user;
    j.priority = priority;
    j.group = NULL;
    j.next_ = NULL;
    return j;
}

/**
 * Executor interface. Implementations:
 *  - `submit` takes `count` jobs stored contiguously at `jobs`, all or nothing: on LNV_OK it must
 *    eventually call lnv_job_run on each job exactly once (on any thread, in any order, possibly
 *    before submit returns); on failure it must not run any of them.
 *  - `help` (optional, may be NULL) runs at most one queued job on the calling thread and
 *    returns true if it ran one. Waiting threads use it instead of sleeping.
 *  - `concurrency` is the number of threads that may run jobs at the same time (>= 1).
 * @thread any-thread for all members
 */
typedef struct LnvJobExecutor {
    uint32_t size; /* = sizeof(LnvJobExecutor) (RFC-0021 §3.2) */
    LnvResult (*submit)(void *self, LnvJob *jobs, size_t count);
    bool (*help)(void *self);
    uint32_t concurrency;
    void *self;
} LnvJobExecutor;

/** Frozen 1.0 minimum byte size of LnvJobExecutor (RFC-0021 §3.3). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_JOB_EXECUTOR_SIZE_1_0)
#  define LNV_JOB_EXECUTOR_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvJobExecutor, self))
#endif

LNV_INLINE LnvJobExecutor lnv_job_executor_init(void)
{
    LnvJobExecutor ex;
    ex.size = (uint32_t)sizeof(LnvJobExecutor);
    ex.submit = NULL;
    ex.help = NULL;
    ex.concurrency = 0u;
    ex.self = NULL;
    return ex;
}

/** @thread any-thread @ownership Initializes caller-owned `group`. @return LNV_OK or LNV_ERR_OUT_OF_MEMORY. */
LNV_MUST_CHECK LNV_API LnvResult lnv_job_group_init(LnvJobGroup *group);
/** Precondition: no job of this group is pending (wait first). Accepts NULL. @thread any-thread (exclusive) @ownership Releases resources held by `group`. @return None. */
LNV_API void lnv_job_group_destroy(LnvJobGroup *group);
/** True if every job submitted with this group has finished. @thread any-thread @ownership Borrows `group`. @return true if done, false otherwise. */
LNV_API bool lnv_job_group_done(LnvJobGroup *group);

/**
 * Block until every job submitted with `group` has finished. While waiting, the calling thread
 * runs queued jobs through `executor->help` when available.
 * Must not be called from a job of the same group on an executor without `help` and with
 * concurrency 1 (it would wait for itself). The UI thread should not block here (08-threading §1).
 * @thread any-thread
 * @ownership Borrows `group` and `executor`.
 * @return None.
 */
LNV_API void lnv_job_group_wait(LnvJobGroup *group, const LnvJobExecutor *executor);

/**
 * Submit `count` jobs stored contiguously at `jobs` and attach them to `group` (may be NULL).
 * @ownership Borrows `executor`, `group`, and `jobs` (caller keeps each `LnvJob` valid until its `fn` starts).
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT; otherwise the executor's error, in which case no job runs
 *         and the group is unchanged.
 * @thread any-thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_job_submit(const LnvJobExecutor *executor, LnvJobGroup *group, LnvJob *jobs, size_t count);

/** For executor implementations: run `job` and signal its group. Call exactly once per job. @thread any-thread @ownership Consumes `job`. @return None. */
LNV_API void lnv_job_run(LnvJob *job);

/** Executor that runs each job inside submit, in order, on the calling thread. Concurrency 1. @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed executor pointer. */
LNV_API const LnvJobExecutor *lnv_job_inline_executor(void);

/* ---- Default executor: a fixed pool of worker threads ---------------------------------- */
typedef struct LnvJobPool LnvJobPool;

typedef struct LnvJobPoolDesc {
    uint32_t size;                    /* = sizeof(LnvJobPoolDesc) */
    const LnvAllocator *allocator;    /* NULL = default allocator; borrowed, must outlive the pool */
    uint32_t thread_count;            /* 0 = lnv_job_pool_default_thread_count() */
    LnvThreadPriority priority;       /* hint applied to each worker (best effort); default LOW */
    const char *name;                 /* worker debug-name prefix; NULL = "lnv-worker" */
} LnvJobPoolDesc;

LNV_INLINE LnvJobPoolDesc lnv_job_pool_desc_default(void)
{
    LnvJobPoolDesc d;
    d.size = (uint32_t)sizeof(LnvJobPoolDesc);
    d.allocator = NULL;
    d.thread_count = 0;
    d.priority = LNV_THREAD_PRIORITY_LOW;
    d.name = NULL;
    return d;
}

/** Upper bound on worker threads per pool. */
#define LNV_JOB_POOL_MAX_THREADS 256u

/** min(physical cores - 1, 4), at least 1 (08-threading.md §6). Uses logical cores if physical is unknown. @thread any-thread @ownership None. @return Default worker thread count (>= 1). */
LNV_API uint32_t lnv_job_pool_default_thread_count(void);

/**
 * Start a worker pool.
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (thread_count > LNV_JOB_POOL_MAX_THREADS),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (threads could not be started).
 * @ownership Caller owns the pool; destroy with lnv_job_pool_destroy.
 * @thread any-thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_job_pool_create(const LnvJobPoolDesc *desc, LnvJobPool **out_pool);

/**
 * Run every job still queued (including jobs those jobs submit), then stop and join the workers.
 * Precondition: no thread outside the pool submits concurrently. Accepts NULL.
 * @thread owner-thread (exclusive)
 * @ownership Consumes `pool`.
 * @return None.
 */
LNV_API void lnv_job_pool_destroy(LnvJobPool *pool);

/** The pool's executor; valid until the pool is destroyed. @thread any-thread @ownership Borrowed from `pool`. @return Borrowed executor pointer. */
LNV_API const LnvJobExecutor *lnv_job_pool_executor(LnvJobPool *pool);

/* ---- Parallel loop ----------------------------------------------------------------------- */
typedef void (*LnvJobRangeFn)(void *user, size_t begin, size_t end);

/**
 * Call fn(user, begin, end) over disjoint ranges covering [0, count), each at most `grain` long
 * (0 = choose automatically), using the executor's threads and the calling thread, and return when
 * all ranges are done. Uses at most LNV_JOB_PARALLEL_MAX_JOBS job records on the stack.
 * If the executor rejects the jobs (or the group cannot be created), the calling thread processes
 * every range itself.
 * @ownership Borrows `executor` and `user`.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @thread any-thread (blocks)
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_job_parallel_for(const LnvJobExecutor *executor, size_t count, size_t grain,
                                                      LnvJobRangeFn fn, void *user);
#define LNV_JOB_PARALLEL_MAX_JOBS 64u

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_JOB_H */
