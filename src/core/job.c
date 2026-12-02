/*
 * Lunivect Core - job groups, inline executor, worker pool and parallel loop.
 * SPDX-License-Identifier: MIT
 *
 * Worker pool: one FIFO per priority, linked through LnvJob::next_ (no allocation, no capacity
 * limit), protected by one mutex. Work stealing (06-core.md §8) is deferred until a benchmark
 * shows lock contention matters; see TECH_DEBT.md.
 */
#include "lunivect/core/job.h"
#include "lunivect/core/time.h"

#include <stdio.h>
#include <string.h>

/* ==== Groups ============================================================================= */

LnvResult lnv_job_group_init(LnvJobGroup *group)
{
    LnvResult r;
    LNV_VERIFY_ARG(group != NULL);
    lnv_atomic_store_u32(&group->pending_, 0, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&group->finishing_, 0, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&group->waiters_, 0, LNV_ORDER_RELAXED);
    r = lnv_mutex_init(&group->mutex_);
    if (r != LNV_OK) return r;
    r = lnv_cond_init(&group->cond_);
    if (r != LNV_OK) {
        lnv_mutex_destroy(&group->mutex_);
        return r;
    }
    return LNV_OK;
}

void lnv_job_group_destroy(LnvJobGroup *group)
{
    if (group == NULL) return;
    LNV_ASSERT(lnv_job_group_done(group));
    lnv_cond_destroy(&group->cond_);
    lnv_mutex_destroy(&group->mutex_);
}

bool lnv_job_group_done(LnvJobGroup *group)
{
    return lnv_atomic_load_u32(&group->pending_, LNV_ORDER_SEQ_CST) == 0 &&
           lnv_atomic_load_u32(&group->finishing_, LNV_ORDER_ACQUIRE) == 0;
}

/*
 * Completion protocol. The group may be destroyed by a waiter as soon as pending_ reaches 0, so
 * a completer brackets everything it does after its decrement with finishing_: it increments
 * finishing_ before decrementing pending_ and decrements it (release) as its very last access.
 * A waiter that saw pending_ == 0 then waits for finishing_ == 0 (acquire). The waiter
 * increments waiters_ before re-checking pending_ under the mutex, so with sequentially
 * consistent operations a completer either sees the waiter and broadcasts, or the waiter sees 0.
 */
static void lnv_job_group_complete_(LnvJobGroup *group, uint32_t n)
{
    (void)lnv_atomic_fetch_add_u32(&group->finishing_, 1u, LNV_ORDER_SEQ_CST);
    if (lnv_atomic_fetch_sub_u32(&group->pending_, n, LNV_ORDER_SEQ_CST) == n &&
        lnv_atomic_load_u32(&group->waiters_, LNV_ORDER_SEQ_CST) != 0) {
        lnv_mutex_lock(&group->mutex_);
        lnv_cond_broadcast(&group->cond_);
        lnv_mutex_unlock(&group->mutex_);
    }
    (void)lnv_atomic_fetch_sub_u32(&group->finishing_, 1u, LNV_ORDER_RELEASE);
}

void lnv_job_group_wait(LnvJobGroup *group, const LnvJobExecutor *executor)
{
    bool can_help = executor != NULL && executor->help != NULL;
    LNV_VERIFY_ARG_VOID(group != NULL);
    while (lnv_atomic_load_u32(&group->pending_, LNV_ORDER_SEQ_CST) != 0) {
        if (can_help && executor->help(executor->self)) continue;
        (void)lnv_atomic_fetch_add_u32(&group->waiters_, 1u, LNV_ORDER_SEQ_CST);
        lnv_mutex_lock(&group->mutex_);
        if (lnv_atomic_load_u32(&group->pending_, LNV_ORDER_SEQ_CST) != 0) {
            /* With a helping executor, wake up periodically: new jobs may have been queued that
             * this thread could run (e.g. every worker is itself blocked in a nested wait). */
            if (can_help) (void)lnv_cond_wait_timeout(&group->cond_, &group->mutex_, LNV_NS_PER_MS);
            else lnv_cond_wait(&group->cond_, &group->mutex_);
        }
        lnv_mutex_unlock(&group->mutex_);
        (void)lnv_atomic_fetch_sub_u32(&group->waiters_, 1u, LNV_ORDER_SEQ_CST);
    }
    while (lnv_atomic_load_u32(&group->finishing_, LNV_ORDER_ACQUIRE) != 0) lnv_thread_yield();
}

/* ==== Submit / run ========================================================================= */

void lnv_job_run(LnvJob *job)
{
    /* Copy first: the job function may release or reuse the record. */
    LnvJobFn fn = job->fn;
    void *user = job->user;
    LnvJobGroup *group = job->group;
    fn(user);
    if (group != NULL) lnv_job_group_complete_(group, 1u);
}

LnvResult lnv_job_submit(const LnvJobExecutor *executor, LnvJobGroup *group, LnvJob *jobs, size_t count)
{
    size_t i;
    LnvResult r;
    LNV_VERIFY_ARG(executor != NULL && executor->submit != NULL);
    LNV_VERIFY_ARG(jobs != NULL || count == 0);
    LNV_VERIFY_ARG(count <= (size_t)(UINT32_MAX / 2u));
    if (count == 0) return LNV_OK;
    for (i = 0; i < count; ++i) {
        LNV_VERIFY_ARG(jobs[i].fn != NULL && jobs[i].priority < LNV_JOB_PRIORITY_COUNT);
    }
    for (i = 0; i < count; ++i) {
        jobs[i].group = group;
        jobs[i].next_ = NULL;
    }
    if (group != NULL) (void)lnv_atomic_fetch_add_u32(&group->pending_, (uint32_t)count, LNV_ORDER_SEQ_CST);
    r = executor->submit(executor->self, jobs, count);
    if (r != LNV_OK && group != NULL) lnv_job_group_complete_(group, (uint32_t)count);   /* none will run */
    return r;
}

/* ==== Inline executor ======================================================================== */

static LnvResult lnv_job_inline_submit_(void *self, LnvJob *jobs, size_t count)
{
    size_t i;
    LNV_UNUSED(self);
    for (i = 0; i < count; ++i) lnv_job_run(&jobs[i]);
    return LNV_OK;
}

static const LnvJobExecutor lnv_job_inline_ = {lnv_job_inline_submit_, NULL, 1u, NULL};

const LnvJobExecutor *lnv_job_inline_executor(void)
{
    return &lnv_job_inline_;
}

/* ==== Worker pool ============================================================================ */

#define LNV_JOB_POOL_NAME_MAX 24u

struct LnvJobPool {
    LnvJobExecutor executor;
    const LnvAllocator *allocator;
    LnvMutex mutex;
    LnvCondVar cond;
    LnvJob *head[LNV_JOB_PRIORITY_COUNT];
    LnvJob *tail[LNV_JOB_PRIORITY_COUNT];
    uint32_t sleeping;
    bool stopping;
    uint32_t thread_count;
    LnvThreadPriority priority;
    LnvThread **threads;
    char name[LNV_JOB_POOL_NAME_MAX];
};

/* Caller holds the mutex. Highest priority first, FIFO within a priority. */
static LnvJob *lnv_job_pool_pop_(LnvJobPool *pool)
{
    uint32_t p;
    for (p = 0; p < LNV_JOB_PRIORITY_COUNT; ++p) {
        LnvJob *job = pool->head[p];
        if (job != NULL) {
            pool->head[p] = job->next_;
            if (pool->head[p] == NULL) pool->tail[p] = NULL;
            return job;
        }
    }
    return NULL;
}

static LnvResult lnv_job_pool_submit_(void *self, LnvJob *jobs, size_t count)
{
    LnvJobPool *pool = (LnvJobPool *)self;
    size_t i;
    lnv_mutex_lock(&pool->mutex);
    for (i = 0; i < count; ++i) {
        LnvJob *job = &jobs[i];
        uint32_t p = job->priority;
        job->next_ = NULL;
        if (pool->tail[p] != NULL) pool->tail[p]->next_ = job;
        else pool->head[p] = job;
        pool->tail[p] = job;
    }
    if (pool->sleeping != 0) {
        if (count == 1u) lnv_cond_signal(&pool->cond);
        else lnv_cond_broadcast(&pool->cond);
    }
    lnv_mutex_unlock(&pool->mutex);
    return LNV_OK;
}

static bool lnv_job_pool_help_(void *self)
{
    LnvJobPool *pool = (LnvJobPool *)self;
    LnvJob *job;
    lnv_mutex_lock(&pool->mutex);
    job = lnv_job_pool_pop_(pool);
    lnv_mutex_unlock(&pool->mutex);
    if (job == NULL) return false;
    lnv_job_run(job);
    return true;
}

static void lnv_job_pool_worker_(void *user)
{
    LnvJobPool *pool = (LnvJobPool *)user;
    (void)lnv_thread_set_current_priority(pool->priority);   /* a hint; failure is not an error */
    lnv_mutex_lock(&pool->mutex);
    for (;;) {
        LnvJob *job = lnv_job_pool_pop_(pool);
        if (job != NULL) {
            lnv_mutex_unlock(&pool->mutex);
            lnv_job_run(job);
            lnv_mutex_lock(&pool->mutex);
            continue;
        }
        if (pool->stopping) break;
        pool->sleeping++;
        lnv_cond_wait(&pool->cond, &pool->mutex);
        pool->sleeping--;
    }
    lnv_mutex_unlock(&pool->mutex);
}

uint32_t lnv_job_pool_default_thread_count(void)
{
    LnvCpuInfo cpu = lnv_cpu_info();
    uint32_t cores = cpu.physical_cores != 0 ? cpu.physical_cores : cpu.logical_cores;
    uint32_t n;
    if (cores > cpu.logical_cores) cores = cpu.logical_cores;   /* affinity may restrict us */
    n = cores > 1u ? cores - 1u : 1u;
    return n > 4u ? 4u : n;
}

static void lnv_job_pool_free_(LnvJobPool *pool, uint32_t started)
{
    uint32_t i;
    lnv_mutex_lock(&pool->mutex);
    pool->stopping = true;
    lnv_cond_broadcast(&pool->cond);
    lnv_mutex_unlock(&pool->mutex);
    for (i = 0; i < started; ++i) lnv_thread_join(pool->threads[i]);
    lnv_cond_destroy(&pool->cond);
    lnv_mutex_destroy(&pool->mutex);
    lnv_free(pool->allocator, pool->threads, (size_t)pool->thread_count * sizeof(LnvThread *), LNV_ALIGNOF(LnvThread *));
    lnv_free(pool->allocator, pool, sizeof(LnvJobPool), LNV_ALIGNOF(LnvJobPool));
}

LnvResult lnv_job_pool_create(const LnvJobPoolDesc *desc, LnvJobPool **out_pool)
{
    LnvJobPoolDesc d = lnv_job_pool_desc_default();
    const LnvAllocator *a;
    LnvJobPool *pool;
    uint32_t i, count;
    LnvResult r;
    LNV_VERIFY_ARG(out_pool != NULL);
    *out_pool = NULL;
    if (desc != NULL) {
        LNV_VERIFY_ARG(desc->size >= sizeof(uint32_t));
        if (LNV_DESC_HAS(desc, LnvJobPoolDesc, allocator)) d.allocator = desc->allocator;
        if (LNV_DESC_HAS(desc, LnvJobPoolDesc, thread_count)) d.thread_count = desc->thread_count;
        if (LNV_DESC_HAS(desc, LnvJobPoolDesc, priority)) d.priority = desc->priority;
        if (LNV_DESC_HAS(desc, LnvJobPoolDesc, name)) d.name = desc->name;
    }
    LNV_VERIFY_ARG(d.thread_count <= LNV_JOB_POOL_MAX_THREADS);
    LNV_VERIFY_ARG(d.priority <= LNV_THREAD_PRIORITY_AUDIO);
    count = d.thread_count != 0 ? d.thread_count : lnv_job_pool_default_thread_count();
    a = d.allocator != NULL ? d.allocator : lnv_default_allocator();

    pool = (LnvJobPool *)lnv_alloc(a, sizeof(LnvJobPool), LNV_ALIGNOF(LnvJobPool));
    if (pool == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(pool, 0, sizeof(*pool));
    pool->threads = (LnvThread **)lnv_alloc_array(a, count, sizeof(LnvThread *), LNV_ALIGNOF(LnvThread *));
    if (pool->threads == NULL) {
        lnv_free(a, pool, sizeof(LnvJobPool), LNV_ALIGNOF(LnvJobPool));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(pool->threads, 0, (size_t)count * sizeof(LnvThread *));
    pool->allocator = a;
    pool->thread_count = count;
    pool->priority = d.priority;
    {
        const char *prefix = d.name != NULL ? d.name : "lnv-worker";
        size_t n = strlen(prefix);
        if (n > LNV_JOB_POOL_NAME_MAX - 1u) n = LNV_JOB_POOL_NAME_MAX - 1u;
        memcpy(pool->name, prefix, n);
        pool->name[n] = '\0';
    }
    r = lnv_mutex_init(&pool->mutex);
    if (r == LNV_OK) {
        r = lnv_cond_init(&pool->cond);
        if (r != LNV_OK) lnv_mutex_destroy(&pool->mutex);
    }
    if (r != LNV_OK) {
        lnv_free(a, pool->threads, (size_t)count * sizeof(LnvThread *), LNV_ALIGNOF(LnvThread *));
        lnv_free(a, pool, sizeof(LnvJobPool), LNV_ALIGNOF(LnvJobPool));
        return r;
    }
    pool->executor.submit = lnv_job_pool_submit_;
    pool->executor.help = lnv_job_pool_help_;
    pool->executor.concurrency = count;
    pool->executor.self = pool;

    for (i = 0; i < count; ++i) {
        char name[LNV_JOB_POOL_NAME_MAX + 12u];
        (void)snprintf(name, sizeof(name), "%s-%u", pool->name, (unsigned)i);
        r = lnv_thread_create(a, lnv_job_pool_worker_, pool, name, &pool->threads[i]);
        if (r != LNV_OK) {
            lnv_job_pool_free_(pool, i);
            return r;
        }
    }
    *out_pool = pool;
    return LNV_OK;
}

void lnv_job_pool_destroy(LnvJobPool *pool)
{
    if (pool == NULL) return;
    lnv_job_pool_free_(pool, pool->thread_count);   /* workers drain the queues before exiting */
}

const LnvJobExecutor *lnv_job_pool_executor(LnvJobPool *pool)
{
    return &pool->executor;
}

/* ==== Parallel loop ============================================================================ */

typedef struct LnvJobParallel_ {
    LnvJobRangeFn fn;
    void *user;
    uint64_t count;
    uint64_t grain;
    LnvAtomicU64 next;
} LnvJobParallel_;

static void lnv_job_parallel_body_(void *user)
{
    LnvJobParallel_ *p = (LnvJobParallel_ *)user;
    uint64_t begin = lnv_atomic_load_u64(&p->next, LNV_ORDER_RELAXED);
    for (;;) {
        uint64_t end;
        if (begin >= p->count) return;
        end = p->count - begin > p->grain ? begin + p->grain : p->count;
        /* CAS instead of fetch_add so the cursor never runs past count (no overflow near SIZE_MAX). */
        if (lnv_atomic_cas_u64(&p->next, &begin, end, LNV_ORDER_RELAXED)) {
            p->fn(p->user, (size_t)begin, (size_t)end);
            begin = lnv_atomic_load_u64(&p->next, LNV_ORDER_RELAXED);
        }   /* on failure the CAS reloaded `begin` */
    }
}

LnvResult lnv_job_parallel_for(const LnvJobExecutor *executor, size_t count, size_t grain, LnvJobRangeFn fn,
                               void *user)
{
    LnvJobParallel_ p;
    LnvJob jobs[LNV_JOB_PARALLEL_MAX_JOBS];
    LnvJobGroup group;
    uint64_t chunks;
    size_t n, i;
    uint32_t concurrency;
    LNV_VERIFY_ARG(executor != NULL && executor->submit != NULL && fn != NULL);
    if (count == 0) return LNV_OK;
    concurrency = executor->concurrency != 0 ? executor->concurrency : 1u;
    if (grain == 0) {
        /* About 8 ranges per participant: balances load without much cursor traffic. */
        uint64_t target = (uint64_t)concurrency * 8u + 8u;
        grain = (size_t)(((uint64_t)count + target - 1u) / target);
        if (grain == 0) grain = 1;
    }
    p.fn = fn;
    p.user = user;
    p.count = (uint64_t)count;
    p.grain = (uint64_t)grain;
    lnv_atomic_store_u64(&p.next, 0, LNV_ORDER_RELAXED);
    chunks = ((uint64_t)count - 1u) / (uint64_t)grain + 1u;

    /* The calling thread takes part, so one fewer job than ranges is enough. */
    n = concurrency < LNV_JOB_PARALLEL_MAX_JOBS ? concurrency : LNV_JOB_PARALLEL_MAX_JOBS;
    if ((uint64_t)n > chunks - 1u) n = (size_t)(chunks - 1u);
    if (n == 0 || lnv_job_group_init(&group) != LNV_OK) {
        lnv_job_parallel_body_(&p);
        return LNV_OK;
    }
    for (i = 0; i < n; ++i) jobs[i] = lnv_job_make(lnv_job_parallel_body_, &p, LNV_JOB_PRIORITY_HIGH);
    if (lnv_job_submit(executor, &group, jobs, n) == LNV_OK) {
        lnv_job_parallel_body_(&p);
        lnv_job_group_wait(&group, executor);
    } else {
        lnv_job_parallel_body_(&p);
    }
    lnv_job_group_destroy(&group);
    return LNV_OK;
}
