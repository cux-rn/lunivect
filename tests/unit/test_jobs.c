/*
 * Tests: job executors, real-time log rings, diagnostic counters.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <stdio.h>
#include <string.h>
#if defined(__ANDROID__)
#include <unistd.h>
#endif

/* ---- jobs ---------------------------------------------------------------------------- */

static void count_job(void *user)
{
    (void)lnv_atomic_fetch_add_u64((LnvAtomicU64 *)user, 1u, LNV_ORDER_RELAXED);
}

static void test_job_inline(void)
{
    const LnvJobExecutor *ex = lnv_job_inline_executor();
    LnvAtomicU64 counter = {0};
    LnvJobGroup group;
    LnvJob jobs[10];
    size_t i;
    LNV_REQUIRE(ex != NULL && ex->concurrency == 1u && ex->help == NULL);
    LNV_CHECK_OK(lnv_job_group_init(&group));
    for (i = 0; i < 10; ++i) jobs[i] = lnv_job_make(count_job, &counter, LNV_JOB_PRIORITY_NORMAL);
    LNV_CHECK_OK(lnv_job_submit(ex, &group, jobs, 10));
    LNV_CHECK(lnv_job_group_done(&group));   /* inline: finished before submit returned */
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&counter, LNV_ORDER_RELAXED), 10);
    lnv_job_group_wait(&group, ex);
    LNV_CHECK_OK(lnv_job_submit(ex, &group, jobs, 0));
    jobs[0].priority = 99;
    LNV_CHECK_EQ_INT(lnv_job_submit(ex, &group, jobs, 1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_job_group_done(&group));
    lnv_job_group_destroy(&group);
}

/* 2^20 jobs in rounds of 2^16 (job records are caller storage; 40 MB at once is not reasonable). */
#define MILLION_ROUND 65536u
#define MILLION_ROUNDS 16u

typedef struct MillionSlot { unsigned char hits; } MillionSlot;

static void million_job(void *user)
{
    MillionSlot *slot = (MillionSlot *)user;
    slot->hits++;   /* each slot belongs to exactly one job: no data race unless a job runs twice */
}

static void test_job_pool_million(void)
{
    LnvJobPool *pool = NULL;
    const LnvJobExecutor *ex;
    LnvJobGroup group;
    LnvJob *jobs;
    MillionSlot *slots;
    const LnvAllocator *a = lnv_default_allocator();
    uint32_t round;
    size_t i, bad = 0;
    LNV_CHECK_OK(lnv_job_pool_create(NULL, &pool));
    LNV_REQUIRE(pool != NULL);
    ex = lnv_job_pool_executor(pool);
    LNV_CHECK(ex->concurrency == lnv_job_pool_default_thread_count());
    jobs = (LnvJob *)lnv_alloc_array(a, MILLION_ROUND, sizeof(LnvJob), LNV_ALIGNOF(LnvJob));
    slots = (MillionSlot *)lnv_alloc_array(a, MILLION_ROUND, sizeof(MillionSlot), 1);
    LNV_REQUIRE(jobs != NULL && slots != NULL);
    memset(slots, 0, MILLION_ROUND * sizeof(MillionSlot));
    LNV_CHECK_OK(lnv_job_group_init(&group));
    for (round = 0; round < MILLION_ROUNDS; ++round) {
        for (i = 0; i < MILLION_ROUND; ++i) {
            jobs[i] = lnv_job_make(million_job, &slots[i], (LnvJobPriority)(i % LNV_JOB_PRIORITY_COUNT));
        }
        /* Mix single and batched submission. */
        LNV_CHECK_OK(lnv_job_submit(ex, &group, jobs, 1000));
        for (i = 1000; i < 2000; ++i) LNV_CHECK_OK(lnv_job_submit(ex, &group, &jobs[i], 1));
        LNV_CHECK_OK(lnv_job_submit(ex, &group, jobs + 2000, MILLION_ROUND - 2000));
        lnv_job_group_wait(&group, ex);
        LNV_CHECK(lnv_job_group_done(&group));
    }
    for (i = 0; i < MILLION_ROUND; ++i) {
        if (slots[i].hits != MILLION_ROUNDS) bad++;
    }
    LNV_CHECK_EQ_U64(bad, 0);
    lnv_job_group_destroy(&group);
    lnv_free(a, jobs, MILLION_ROUND * sizeof(LnvJob), LNV_ALIGNOF(LnvJob));
    lnv_free(a, slots, MILLION_ROUND * sizeof(MillionSlot), 1);
    lnv_job_pool_destroy(pool);
}

/* Outer jobs submit inner jobs and wait for them from inside a worker (nested wait). */
typedef struct NestedCtx {
    const LnvJobExecutor *ex;
    LnvAtomicU64 inner_done;
} NestedCtx;

static void nested_outer(void *user)
{
    NestedCtx *n = (NestedCtx *)user;
    LnvJobGroup g;
    LnvJob inner[16];
    size_t i;
    if (lnv_job_group_init(&g) != LNV_OK) return;
    for (i = 0; i < 16; ++i) inner[i] = lnv_job_make(count_job, &n->inner_done, LNV_JOB_PRIORITY_HIGH);
    if (lnv_job_submit(n->ex, &g, inner, 16) == LNV_OK) lnv_job_group_wait(&g, n->ex);
    lnv_job_group_destroy(&g);   /* group on this job's stack: only safe because wait returned */
}

static void test_job_nested_wait(void)
{
    LnvJobPool *pool = NULL;
    LnvJobPoolDesc d = lnv_job_pool_desc_default();
    NestedCtx n;
    LnvJobGroup g;
    LnvJob outer[64];
    size_t i;
    d.thread_count = 2;
    LNV_CHECK_OK(lnv_job_pool_create(&d, &pool));
    LNV_REQUIRE(pool != NULL);
    n.ex = lnv_job_pool_executor(pool);
    lnv_atomic_store_u64(&n.inner_done, 0, LNV_ORDER_RELAXED);
    LNV_CHECK_OK(lnv_job_group_init(&g));
    for (i = 0; i < 64; ++i) outer[i] = lnv_job_make(nested_outer, &n, LNV_JOB_PRIORITY_NORMAL);
    LNV_CHECK_OK(lnv_job_submit(n.ex, &g, outer, 64));
    lnv_job_group_wait(&g, n.ex);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&n.inner_done, LNV_ORDER_RELAXED), 64u * 16u);
    lnv_job_group_destroy(&g);
    lnv_job_pool_destroy(pool);
}

static size_t check_ranges(const LnvJobExecutor *ex, size_t count, size_t grain);

/* A host executor: its own thread and queue, no `help`, so waiters must block and be woken. */
typedef struct HostExec {
    LnvJobExecutor iface;
    LnvMutex mutex;
    LnvCondVar cond;
    LnvJob *queue[256];
    size_t head, tail;
    bool stop;
    bool reject;
    LnvThread *thread;
    LnvAtomicU64 ran;
} HostExec;

static LnvResult host_submit(void *self, LnvJob *jobs, size_t count)
{
    HostExec *h = (HostExec *)self;
    size_t i;
    if (h->reject) return LNV_ERR_BUSY;
    lnv_mutex_lock(&h->mutex);
    if (h->tail - h->head + count > 256) {
        lnv_mutex_unlock(&h->mutex);
        return LNV_ERR_BUSY;   /* all or nothing */
    }
    for (i = 0; i < count; ++i) h->queue[(h->tail++) % 256] = &jobs[i];
    lnv_cond_signal(&h->cond);
    lnv_mutex_unlock(&h->mutex);
    return LNV_OK;
}

static void host_thread(void *user)
{
    HostExec *h = (HostExec *)user;
    lnv_mutex_lock(&h->mutex);
    for (;;) {
        if (h->head != h->tail) {
            LnvJob *job = h->queue[(h->head++) % 256];
            lnv_mutex_unlock(&h->mutex);
            lnv_sleep_ns(20000);   /* make the waiter actually block */
            lnv_job_run(job);
            (void)lnv_atomic_fetch_add_u64(&h->ran, 1u, LNV_ORDER_RELAXED);
            lnv_mutex_lock(&h->mutex);
            continue;
        }
        if (h->stop) break;
        lnv_cond_wait(&h->cond, &h->mutex);
    }
    lnv_mutex_unlock(&h->mutex);
}

static void test_job_host_executor(void)
{
    static HostExec h;
    LnvAtomicU64 counter = {0};
    LnvJobGroup group;
    LnvJob jobs[100];
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    size_t i;
    memset(&h, 0, sizeof(h));
    LNV_REQUIRE(lnv_mutex_init(&h.mutex) == LNV_OK && lnv_cond_init(&h.cond) == LNV_OK);
    h.iface = lnv_job_executor_init();
    h.iface.submit = host_submit;
    h.iface.help = NULL;
    h.iface.concurrency = 1;
    h.iface.self = &h;
    LNV_REQUIRE(lnv_thread_create(NULL, host_thread, &h, "host-exec", &h.thread) == LNV_OK);

    /* The context hands the host executor to modules instead of creating threads. */
    cd.jobs = &h.iface;
    cd.flags |= LNV_CONTEXT_JOB_THREADS;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK(lnv_context_jobs(ctx) == &h.iface);

    LNV_CHECK_OK(lnv_job_group_init(&group));
    for (i = 0; i < 100; ++i) jobs[i] = lnv_job_make(count_job, &counter, LNV_JOB_PRIORITY_NORMAL);
    LNV_CHECK_OK(lnv_job_submit(lnv_context_jobs(ctx), &group, jobs, 100));
    lnv_job_group_wait(&group, lnv_context_jobs(ctx));
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&counter, LNV_ORDER_RELAXED), 100);

    /* A rejected submission runs nothing and leaves the group done. */
    h.reject = true;
    LNV_CHECK_EQ_INT(lnv_job_submit(&h.iface, &group, jobs, 5), LNV_ERR_BUSY);
    LNV_CHECK(lnv_job_group_done(&group));
    lnv_job_group_wait(&group, &h.iface);   /* must not block */
    /* parallel_for falls back to the calling thread when jobs are rejected, and still covers the range */
    LNV_CHECK_EQ_U64(check_ranges(&h.iface, 1000, 10), 0);
    h.reject = false;
    LNV_CHECK_EQ_U64(check_ranges(&h.iface, 1000, 10), 0);
    lnv_job_group_destroy(&group);

    lnv_context_destroy(ctx);
    lnv_mutex_lock(&h.mutex);
    h.stop = true;
    lnv_cond_signal(&h.cond);
    lnv_mutex_unlock(&h.mutex);
    lnv_thread_join(h.thread);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&h.ran, LNV_ORDER_RELAXED), 101);   /* 100 + 1 parallel_for helper job */
    lnv_cond_destroy(&h.cond);
    lnv_mutex_destroy(&h.mutex);
}

typedef struct RangeCheck {
    unsigned char *hits;
    LnvAtomicU64 calls;
    size_t max_len;
    LnvAtomicU32 too_long;
} RangeCheck;

static void range_fn(void *user, size_t begin, size_t end)
{
    RangeCheck *rc = (RangeCheck *)user;
    size_t i;
    (void)lnv_atomic_fetch_add_u64(&rc->calls, 1u, LNV_ORDER_RELAXED);
    if (end - begin > rc->max_len) (void)lnv_atomic_fetch_add_u32(&rc->too_long, 1u, LNV_ORDER_RELAXED);
    for (i = begin; i < end; ++i) rc->hits[i]++;
}

static size_t check_ranges(const LnvJobExecutor *ex, size_t count, size_t grain)
{
    RangeCheck rc;
    size_t i, bad = 0;
    static unsigned char hits[100003];
    memset(hits, 0, sizeof(hits));
    rc.hits = hits;
    rc.max_len = grain != 0 ? grain : count;
    lnv_atomic_store_u64(&rc.calls, 0, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&rc.too_long, 0, LNV_ORDER_RELAXED);
    if (lnv_job_parallel_for(ex, count, grain, range_fn, &rc) != LNV_OK) return 1;
    for (i = 0; i < count; ++i) {
        if (hits[i] != 1) bad++;
    }
    for (i = count; i < sizeof(hits); ++i) {
        if (hits[i] != 0) bad++;
    }
    return bad + lnv_atomic_load_u32(&rc.too_long, LNV_ORDER_RELAXED);
}

static void test_job_parallel_for(void)
{
    LnvJobPool *pool = NULL;
    LnvJobPoolDesc d = lnv_job_pool_desc_default();
    const LnvJobExecutor *ex;
    d.thread_count = 3;
    LNV_CHECK_OK(lnv_job_pool_create(&d, &pool));
    LNV_REQUIRE(pool != NULL);
    ex = lnv_job_pool_executor(pool);
    LNV_CHECK_EQ_U64(check_ranges(ex, 100003, 0), 0);
    LNV_CHECK_EQ_U64(check_ranges(ex, 100003, 7), 0);
    LNV_CHECK_EQ_U64(check_ranges(ex, 1, 0), 0);
    LNV_CHECK_EQ_U64(check_ranges(ex, 0, 0), 0);
    LNV_CHECK_EQ_U64(check_ranges(ex, 5, 1000), 0);
    LNV_CHECK_EQ_U64(check_ranges(lnv_job_inline_executor(), 100003, 13), 0);
    LNV_CHECK_EQ_INT(lnv_job_parallel_for(ex, 10, 1, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_job_pool_destroy(pool);
}

static void test_job_pool_destroy_drains(void)
{
    LnvJobPool *pool = NULL;
    LnvJobPoolDesc d = lnv_job_pool_desc_default();
    LnvAtomicU64 counter = {0};
    static LnvJob jobs[5000];
    size_t i;
    d.thread_count = 2;
    d.name = "drain";
    LNV_CHECK_OK(lnv_job_pool_create(&d, &pool));
    LNV_REQUIRE(pool != NULL);
    for (i = 0; i < 5000; ++i) jobs[i] = lnv_job_make(count_job, &counter, LNV_JOB_PRIORITY_LOW);
    LNV_CHECK_OK(lnv_job_submit(lnv_job_pool_executor(pool), NULL, jobs, 5000));   /* nobody waits */
    lnv_job_pool_destroy(pool);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&counter, LNV_ORDER_RELAXED), 5000);
}

/* With one worker held busy, queued jobs must start in priority order (FIFO within a priority). */
typedef struct OrderCtx {
    LnvSemaphore started, release;
    char order[16];
    LnvAtomicU32 n;
} OrderCtx;

typedef struct OrderJob { OrderCtx *ctx; char tag; } OrderJob;

static void order_blocker(void *user)
{
    OrderCtx *o = ((OrderJob *)user)->ctx;
    lnv_semaphore_post(&o->started, 1);
    lnv_semaphore_wait(&o->release);
}

static void order_record(void *user)
{
    OrderJob *j = (OrderJob *)user;
    uint32_t i = lnv_atomic_fetch_add_u32(&j->ctx->n, 1u, LNV_ORDER_RELAXED);
    if (i < sizeof(j->ctx->order)) j->ctx->order[i] = j->tag;
}

static void test_job_priority_order(void)
{
    LnvJobPool *pool = NULL;
    LnvJobPoolDesc d = lnv_job_pool_desc_default();
    const LnvJobExecutor *ex;
    OrderCtx o;
    OrderJob blocker, tags[6];
    LnvJob jb, jobs[6];
    LnvJobGroup g;
    static const char tag_chars[6] = {'l', 'n', 'h', 'L', 'N', 'H'};
    static const LnvJobPriority prios[6] = {LNV_JOB_PRIORITY_LOW, LNV_JOB_PRIORITY_NORMAL, LNV_JOB_PRIORITY_HIGH,
                                            LNV_JOB_PRIORITY_LOW, LNV_JOB_PRIORITY_NORMAL, LNV_JOB_PRIORITY_HIGH};
    size_t i;
    memset(&o, 0, sizeof(o));
    LNV_REQUIRE(lnv_semaphore_init(&o.started, 0) == LNV_OK && lnv_semaphore_init(&o.release, 0) == LNV_OK);
    d.thread_count = 1;
    LNV_CHECK_OK(lnv_job_pool_create(&d, &pool));
    LNV_REQUIRE(pool != NULL);
    ex = lnv_job_pool_executor(pool);
    LNV_CHECK_OK(lnv_job_group_init(&g));
    blocker.ctx = &o;
    blocker.tag = '-';
    jb = lnv_job_make(order_blocker, &blocker, LNV_JOB_PRIORITY_NORMAL);
    LNV_CHECK_OK(lnv_job_submit(ex, &g, &jb, 1));
    lnv_semaphore_wait(&o.started);   /* the only worker is now busy */
    for (i = 0; i < 6; ++i) {
        tags[i].ctx = &o;
        tags[i].tag = tag_chars[i];
        jobs[i] = lnv_job_make(order_record, &tags[i], prios[i]);
    }
    LNV_CHECK_OK(lnv_job_submit(ex, &g, jobs, 6));
    lnv_semaphore_post(&o.release, 1);
    lnv_job_group_wait(&g, NULL);   /* no helping: the worker must run them */
    LNV_CHECK(memcmp(o.order, "hHnNlL", 6) == 0);
    lnv_job_group_destroy(&g);
    lnv_job_pool_destroy(pool);
    lnv_semaphore_destroy(&o.started);
    lnv_semaphore_destroy(&o.release);
}

static void test_job_pool_bad_desc(void)
{
    LnvJobPool *pool = (LnvJobPool *)(uintptr_t)1;
    LnvJobPoolDesc d = lnv_job_pool_desc_default();
    d.thread_count = LNV_JOB_POOL_MAX_THREADS + 1u;
    LNV_CHECK_EQ_INT(lnv_job_pool_create(&d, &pool), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(pool == NULL);
    d = lnv_job_pool_desc_default();
    d.priority = 7;
    LNV_CHECK_EQ_INT(lnv_job_pool_create(&d, &pool), LNV_ERR_INVALID_ARGUMENT);
    /* An older, shorter descriptor (only size + allocator) is accepted with defaults. */
    d = lnv_job_pool_desc_default();
    d.size = (uint32_t)(offsetof(LnvJobPoolDesc, allocator) + sizeof(d.allocator));
    d.thread_count = 999;   /* outside the declared size: must be ignored */
    LNV_CHECK_OK(lnv_job_pool_create(&d, &pool));
    LNV_CHECK(pool != NULL && lnv_job_pool_executor(pool)->concurrency == lnv_job_pool_default_thread_count());
    lnv_job_pool_destroy(pool);
    lnv_job_pool_destroy(NULL);
}

/* [T5-QA-01 #11] count near SIZE_MAX with auto grain (grain == 0) must not wrap to grain = 1. */
typedef struct MaxRangeStats_ {
    size_t chunks;
    size_t min_begin;
    size_t max_end;
    bool   contiguous;
} MaxRangeStats_;

static void max_range_fn_(void *user, size_t begin, size_t end)
{
    MaxRangeStats_ *st = (MaxRangeStats_ *)user;
    if (st->chunks == 0u) {
        st->min_begin = begin;
    } else if (begin != st->max_end) {
        st->contiguous = false;
    }
    st->max_end = end;
    st->chunks++;
}

static void test_job_qa_parallel_for_size_max_no_wrap(void)
{
    MaxRangeStats_ st;
    st.chunks = 0u;
    st.min_begin = SIZE_MAX;
    st.max_end = 0u;
    st.contiguous = true;
    LNV_CHECK_OK(lnv_job_parallel_for(lnv_job_inline_executor(), SIZE_MAX, 0u, max_range_fn_, &st));
    LNV_CHECK(st.chunks >= 1u && st.chunks <= 32u);
    LNV_CHECK(st.contiguous);
    LNV_CHECK_EQ_U64(st.min_begin, 0u);
    LNV_CHECK_EQ_U64(st.max_end, (uint64_t)SIZE_MAX);
}

LNV_TEST_SUITE(job) = {
    {"job.inline", test_job_inline},
    {"job.pool_million", test_job_pool_million},
    {"job.nested_wait", test_job_nested_wait},
    {"job.host_executor", test_job_host_executor},
    {"job.parallel_for", test_job_parallel_for},
    {"job.pool_destroy_drains", test_job_pool_destroy_drains},
    {"job.priority_order", test_job_priority_order},
    {"job.pool_bad_desc", test_job_pool_bad_desc},
    {"job.qa_parallel_for_size_max_no_wrap", test_job_qa_parallel_for_size_max_no_wrap},
};
LNV_TEST_SUITE_COUNT(job);

/* ---- real-time log rings ------------------------------------------------------------- */

typedef struct Collected {
    LnvLogEvent events[64];
    size_t n;
} Collected;

static void collect_event(void *user, const LnvLogEvent *ev)
{
    Collected *c = (Collected *)user;
    if (c->n < 64) c->events[c->n] = *ev;
    c->n++;
}

typedef struct SinkCapture {
    int count;
    char messages[8][128];
    LnvLogLevel levels[8];
    int64_t first_ts;
} SinkCapture;

static void sink_capture(void *user, const LnvLogRecord *rec)
{
    SinkCapture *s = (SinkCapture *)user;
    if (s->count < 8) {
        (void)snprintf(s->messages[s->count], sizeof(s->messages[0]), "%s", rec->message);
        s->levels[s->count] = rec->level;
        if (s->count == 0) s->first_ts = rec->timestamp_ns;
    }
    s->count++;
}

static const char *event_name(void *user, uint32_t code)
{
    (void)user;
    return code == 7u ? "underrun" : NULL;
}

#if defined(__ANDROID__)
/* KI-2297: an application has no stderr that anybody could read. This is run as the user of adb, who may read the log of the system. */
static void test_log_reaches_logcat(void)
{
    char command[96], line[512];
    bool warned = false;
    FILE *log;
    lnv_log_write(lnv_log_default_sink(), LNV_LOG_WARN, "ki2297", __FILE__, __LINE__, "a warning %d", 42);
    (void)snprintf(command, sizeof(command), "logcat -d -v brief -s Lunivect --pid=%d", (int)getpid());
    log = popen(command, "r");
    LNV_REQUIRE(log != NULL);
    while (fgets(line, (int)sizeof(line), log) != NULL) {
        if (strstr(line, "ki2297: a warning 42") == NULL) continue;
        warned = line[0] == 'W';
    }
    (void)pclose(log);
    LNV_CHECK(warned);
}
#endif

static void test_logring_basic(void)
{
    LnvLogRing ring;
    Collected c;
    uint64_t dropped = 99;
    int i;
    int64_t t0 = lnv_time_now_ns();
    LNV_REQUIRE(lnv_log_ring_init(&ring, NULL, 8, "audio") == LNV_OK);
    for (i = 0; i < 8; ++i) LNV_CHECK(lnv_log_ring_push(&ring, LNV_LOG_INFO, 1u, i, 2 * i, 3 * i));
    LNV_CHECK(!lnv_log_ring_push(&ring, LNV_LOG_INFO, 1u, 100, 0, 0));
    LNV_CHECK(!lnv_log_ring_push(&ring, LNV_LOG_INFO, 1u, 101, 0, 0));
    memset(&c, 0, sizeof(c));
    LNV_CHECK_EQ_U64(lnv_log_ring_drain(&ring, collect_event, &c, &dropped), 8);
    LNV_CHECK_EQ_U64(dropped, 2);
    for (i = 0; i < 8; ++i) {
        LNV_CHECK(c.events[i].args[0] == i && c.events[i].args[1] == 2 * i && c.events[i].args[2] == 3 * i);
        LNV_CHECK(c.events[i].timestamp_ns >= t0);
    }
    LNV_CHECK_EQ_U64(lnv_log_ring_drain(&ring, collect_event, &c, &dropped), 0);
    LNV_CHECK_EQ_U64(dropped, 0);

    /* Flush to a sink: named and unnamed codes, level filter, drop report. */
    {
        SinkCapture s;
        LnvLogSink sink;
        memset(&s, 0, sizeof(s));
        sink = lnv_log_sink_init();
        sink.write = sink_capture;
        sink.user = &s;
        sink.min_level = LNV_LOG_INFO;
        LNV_CHECK(lnv_log_ring_push(&ring, LNV_LOG_WARN, 7u, 512, 48000, -1));
        LNV_CHECK(lnv_log_ring_push(&ring, LNV_LOG_INFO, 9u, 1, 2, 3));
        LNV_CHECK(lnv_log_ring_push(&ring, LNV_LOG_DEBUG, 9u, 0, 0, 0));   /* below min_level */
        for (i = 0; i < 6; ++i) (void)lnv_log_ring_push(&ring, LNV_LOG_INFO, 9u, 0, 0, 0);
        LNV_CHECK_EQ_U64(lnv_log_ring_flush(&ring, &sink, event_name, NULL), 8);
        LNV_CHECK(strcmp(s.messages[0], "underrun(512, 48000, -1)") == 0 && s.levels[0] == LNV_LOG_WARN);
        LNV_CHECK(strcmp(s.messages[1], "event 9(1, 2, 3)") == 0);
        LNV_CHECK(s.first_ts >= t0);
        LNV_CHECK_EQ_INT(s.count, 8);   /* 7 events at INFO or above + 1 drop report */
        LNV_CHECK(strstr(s.messages[7], "1 real-time log events dropped") != NULL);
    }
    lnv_log_ring_destroy(&ring);
}

#define RING_PRODUCERS 4
#define RING_EVENTS 100000

typedef struct ProducerCtx {
    LnvLogRing ring;
    uint64_t pushed_ok;
} ProducerCtx;

static void ring_producer(void *user)
{
    ProducerCtx *p = (ProducerCtx *)user;
    int64_t i;
    for (i = 0; i < RING_EVENTS; ++i) {
        if (lnv_log_ring_push(&p->ring, LNV_LOG_INFO, 1u, i, 0, 0)) p->pushed_ok++;
        if ((i & 1023) == 0) lnv_thread_yield();
    }
}

typedef struct OrderCheck {
    int64_t last;
    uint64_t received;
    uint64_t out_of_order;
} OrderCheck;

static void check_order(void *user, const LnvLogEvent *ev)
{
    OrderCheck *o = (OrderCheck *)user;
    if (ev->args[0] <= o->last) o->out_of_order++;
    o->last = ev->args[0];
    o->received++;
}

static void test_logring_threads(void)
{
    static ProducerCtx prod[RING_PRODUCERS];
    OrderCheck check[RING_PRODUCERS];
    uint64_t dropped[RING_PRODUCERS];
    LnvThread *threads[RING_PRODUCERS];
    int i, round;
    for (i = 0; i < RING_PRODUCERS; ++i) {
        memset(&prod[i], 0, sizeof(prod[i]));
        LNV_REQUIRE(lnv_log_ring_init(&prod[i].ring, NULL, 256, "rt") == LNV_OK);
        check[i].last = -1;
        check[i].received = 0;
        check[i].out_of_order = 0;
        dropped[i] = 0;
    }
    for (i = 0; i < RING_PRODUCERS; ++i) {
        LNV_REQUIRE(lnv_thread_create(NULL, ring_producer, &prod[i], "rt-producer", &threads[i]) == LNV_OK);
    }
    for (round = 0; round < 2000; ++round) {   /* drain concurrently with the producers */
        for (i = 0; i < RING_PRODUCERS; ++i) {
            uint64_t d = 0;
            (void)lnv_log_ring_drain(&prod[i].ring, check_order, &check[i], &d);
            dropped[i] += d;
        }
        lnv_thread_yield();
    }
    for (i = 0; i < RING_PRODUCERS; ++i) lnv_thread_join(threads[i]);
    for (i = 0; i < RING_PRODUCERS; ++i) {
        uint64_t d = 0;
        (void)lnv_log_ring_drain(&prod[i].ring, check_order, &check[i], &d);
        dropped[i] += d;
        LNV_CHECK_EQ_U64(check[i].received, prod[i].pushed_ok);
        LNV_CHECK_EQ_U64(check[i].received + dropped[i], RING_EVENTS);   /* nothing lost silently */
        LNV_CHECK_EQ_U64(check[i].out_of_order, 0);
        lnv_log_ring_destroy(&prod[i].ring);
    }
}

LNV_TEST_SUITE(logring) = {
#if defined(__ANDROID__)
    {"logring.reaches_logcat", test_log_reaches_logcat},
#endif
    {"logring.basic", test_logring_basic},
    {"logring.threads", test_logring_threads},
};
LNV_TEST_SUITE_COUNT(logring);

/* ---- diagnostic counters ------------------------------------------------------------- */

typedef struct DiagThread {
    LnvContext *ctx;
    LnvDiagCounter counter;
} DiagThread;

static void diag_adder(void *user)
{
    DiagThread *t = (DiagThread *)user;
    int i;
    for (i = 0; i < 100000; ++i) lnv_diag_counter_add(t->ctx, t->counter, 1);
}

static void test_diag_counters(void)
{
    LnvContext *ctx = NULL;
    LnvDiagCounter draws = 0, again = 0, bytes = 0, c = 0;
    LnvDiagSample samples[4];
    DiagThread dt;
    LnvThread *threads[4];
    int i;
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_EQ_U64(lnv_diag_snapshot(ctx, NULL, 0), 0);
    LNV_CHECK_OK(lnv_diag_counter_register(ctx, "gpu.draw_calls", LNV_DIAG_CUMULATIVE, &draws));
    LNV_CHECK(draws != 0);
    LNV_CHECK_OK(lnv_diag_counter_register(ctx, "gpu.draw_calls", LNV_DIAG_CUMULATIVE, &again));
    LNV_CHECK(again == draws);
    LNV_CHECK_EQ_INT(lnv_diag_counter_register(ctx, "gpu.draw_calls", LNV_DIAG_GAUGE, &c), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(c == 0);
    LNV_CHECK_EQ_INT(lnv_diag_counter_register(ctx, "", LNV_DIAG_GAUGE, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_diag_counter_register(ctx, "has space", LNV_DIAG_GAUGE, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_diag_counter_register(ctx, "x", 5, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_diag_counter_register(ctx, "a.very.long.counter.name.that.does.not.fit.in.48.bytes",
                                               LNV_DIAG_GAUGE, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_diag_counter_register(ctx, "text.cache_bytes", LNV_DIAG_GAUGE, &bytes));

    /* concurrent adds from several threads are exact */
    dt.ctx = ctx;
    dt.counter = draws;
    for (i = 0; i < 4; ++i) LNV_REQUIRE(lnv_thread_create(NULL, diag_adder, &dt, NULL, &threads[i]) == LNV_OK);
    for (i = 0; i < 4; ++i) lnv_thread_join(threads[i]);
    LNV_CHECK_EQ_U64(lnv_diag_counter_get(ctx, draws), 400000);
    lnv_diag_counter_set(ctx, bytes, 12345);
    lnv_diag_counter_set(ctx, bytes, 777);
    LNV_CHECK_EQ_U64(lnv_diag_counter_get(ctx, bytes), 777);
    LNV_CHECK_EQ_U64(lnv_diag_counter_get(ctx, 0), 0);
    LNV_CHECK_EQ_U64(lnv_diag_counter_get(ctx, 99), 0);

    LNV_CHECK_EQ_U64(lnv_diag_snapshot(ctx, samples, 1), 2);   /* reports the total */
    LNV_CHECK_EQ_U64(lnv_diag_snapshot(ctx, samples, 4), 2);
    LNV_CHECK(strcmp(samples[0].name, "gpu.draw_calls") == 0 && samples[0].value == 400000 &&
              samples[0].kind == LNV_DIAG_CUMULATIVE && samples[0].counter == draws);
    LNV_CHECK(strcmp(samples[1].name, "text.cache_bytes") == 0 && samples[1].value == 777 &&
              samples[1].kind == LNV_DIAG_GAUGE);

    /* capacity limit */
    {
        char name[32];
        LnvResult r = LNV_OK;
        for (i = 2; i < (int)LNV_DIAG_MAX_COUNTERS && r == LNV_OK; ++i) {
            (void)snprintf(name, sizeof(name), "test.c%d", i);
            r = lnv_diag_counter_register(ctx, name, LNV_DIAG_CUMULATIVE, &c);
        }
        LNV_CHECK_OK(r);
        LNV_CHECK_EQ_INT(lnv_diag_counter_register(ctx, "test.one_too_many", LNV_DIAG_CUMULATIVE, &c),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(lnv_diag_snapshot(ctx, NULL, 0), LNV_DIAG_MAX_COUNTERS);
    }
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(diag) = {
    {"diag.counters", test_diag_counters},
};
LNV_TEST_SUITE_COUNT(diag);
