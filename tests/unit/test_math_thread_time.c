/*
 * Tests: math, threads/synchronization, time and clock map.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "../../src/core/math_internal.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- math ---------------------------------------------------------------------- */

static void test_srgb_roundtrip(void)
{
    int i;
    for (i = 0; i < 256; ++i) {
        LnvColor8 c = lnv_color8((uint8_t)i, (uint8_t)(255 - i), (uint8_t)i, (uint8_t)i);
        LnvColor8 back = lnv_color_to_srgb8(lnv_color8_to_linear(c));
        LNV_CHECK(back.r == c.r && back.g == c.g && back.b == c.b && back.a == c.a);
    }
    LNV_CHECK_NEAR(lnv_srgb_to_linear(0.5f), 0.21404114f, 1e-6);
    LNV_CHECK_NEAR(lnv_linear_to_srgb(0.21404114f), 0.5f, 1e-6);
}

static void test_mat4_inverse(void)
{
    LnvMat4 m = lnv_mat4_mul(lnv_mat4_translate(lnv_vec3(1, 2, 3)),
                             lnv_mat4_mul(lnv_mat4_from_quat(lnv_quat_from_axis_angle(lnv_vec3(1, 1, 0), 0.7f)),
                                          lnv_mat4_scale(lnv_vec3(2, 3, 4))));
    LnvMat4 inv, id;
    int i;
    LNV_REQUIRE(lnv_mat4_invert(m, &inv));
    id = lnv_mat4_mul(m, inv);
    for (i = 0; i < 16; ++i) LNV_CHECK_NEAR(id.m[i], (i % 5 == 0) ? 1.0f : 0.0f, 1e-5);
    {
        LnvMat4 zero;
        memset(&zero, 0, sizeof(zero));
        LNV_CHECK(!lnv_mat4_invert(zero, &inv));
    }
}

static void test_mat3_and_rect(void)
{
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(10, 20), lnv_mat3_mul(lnv_mat3_rotate(1.5707963f), lnv_mat3_scale(2, 2)));
    LnvMat3 inv;
    LnvVec2 p = lnv_mat3_transform_point(m, lnv_vec2(1, 0)), q;
    LNV_CHECK_NEAR(p.x, 10.0f, 1e-5);
    LNV_CHECK_NEAR(p.y, 22.0f, 1e-5);
    LNV_REQUIRE(lnv_mat3_invert(m, &inv));
    q = lnv_mat3_transform_point(inv, p);
    LNV_CHECK_NEAR(q.x, 1.0f, 1e-5);
    LNV_CHECK_NEAR(q.y, 0.0f, 1e-5);
    {
        LnvRect r = lnv_rect_intersect(lnv_rect(0, 0, 10, 10), lnv_rect(5, 5, 10, 10));
        LNV_CHECK(r.x == 5 && r.y == 5 && r.w == 5 && r.h == 5);
        r = lnv_rect_intersect(lnv_rect(0, 0, 10, 10), lnv_rect(20, 20, 1, 1));
        LNV_CHECK(lnv_rect_is_empty(r));
        r = lnv_rect_union(lnv_rect(0, 0, 1, 1), lnv_rect(5, 5, 1, 1));
        LNV_CHECK(r.w == 6 && r.h == 6);
        LNV_CHECK(lnv_rect_contains(lnv_rect(0, 0, 2, 2), lnv_vec2(1, 1)));
        LNV_CHECK(!lnv_rect_contains(lnv_rect(0, 0, 2, 2), lnv_vec2(2, 1)));
    }
}

static void test_quat_and_projection(void)
{
    LnvQuat a = lnv_quat_identity();
    LnvQuat b = lnv_quat_from_axis_angle(lnv_vec3(0, 0, 1), 3.14159265f / 2.0f);
    LnvVec3 v = lnv_quat_rotate(b, lnv_vec3(1, 0, 0));
    LnvQuat h = lnv_quat_slerp(a, b, 0.5f);
    LnvVec3 w = lnv_quat_rotate(h, lnv_vec3(1, 0, 0));
    LnvMat4 p = lnv_mat4_perspective_reverse_z(1.0f, 1.5f, 0.1f, 100.0f);
    LnvVec4 near_pt = lnv_mat4_transform(p, lnv_vec4(0, 0, -0.1f, 1));
    LnvVec4 far_pt = lnv_mat4_transform(p, lnv_vec4(0, 0, -100.0f, 1));
    LNV_CHECK_NEAR(v.x, 0.0f, 1e-5);
    LNV_CHECK_NEAR(v.y, 1.0f, 1e-5);
    LNV_CHECK_NEAR(w.x, 0.70710678f, 1e-5);
    LNV_CHECK_NEAR(w.y, 0.70710678f, 1e-5);
    LNV_CHECK_NEAR(near_pt.z / near_pt.w, 1.0f, 1e-5);   /* reverse-Z: near -> 1 */
    LNV_CHECK_NEAR(far_pt.z / far_pt.w, 0.0f, 1e-5);
}

/* Deterministic values in [-10, 10). */
static float math_rnd(uint64_t *s)
{
    *s = *s * 6364136223846793005ull + 1442695040888963407ull;
    return (float)((double)(*s >> 40) / 16777216.0 * 20.0 - 10.0);
}

/* A float sum of four products, rounded in any order (or fused), is within 8 epsilon of the
 * sum of the absolute products of the exact value. */
static bool math_within(float got, double exact, double abs_sum)
{
    return fabs((double)got - exact) <= 8.0 * FLT_EPSILON * abs_sum + 1e-30;
}

/* 06-core.md: the SSE2/NEON versions match the scalar baseline within a tolerance, and both match
 * a double-precision reference. */
static void test_simd_matches_scalar(void)
{
    uint64_t seed = 0x5eed;
    uint32_t iter, i, identical = 0, total = 0;
    printf("  math SIMD path: %s\n", lnv_math_simd_name_());
    for (iter = 0; iter < 2000; ++iter) {
        LnvMat4 a, b, simd, scalar;
        LnvVec4 v, tv, ts;
        float vin[4], vs[4], vr[4];
        int c, row, k;
        for (i = 0; i < 16; ++i) {
            a.m[i] = math_rnd(&seed);
            b.m[i] = math_rnd(&seed);
        }
        v = lnv_vec4(math_rnd(&seed), math_rnd(&seed), math_rnd(&seed), math_rnd(&seed));
        simd = lnv_mat4_mul(a, b);
        scalar = lnv_math_mat4_mul_scalar_(a, b);
        for (c = 0; c < 4; ++c) {
            for (row = 0; row < 4; ++row) {
                double exact = 0.0, abs_sum = 0.0;
                for (k = 0; k < 4; ++k) {
                    double p = (double)a.m[k * 4 + row] * (double)b.m[c * 4 + k];
                    exact += p;
                    abs_sum += fabs(p);
                }
                LNV_CHECK(math_within(simd.m[c * 4 + row], exact, abs_sum));
                LNV_CHECK(math_within(scalar.m[c * 4 + row], exact, abs_sum));
                identical += simd.m[c * 4 + row] == scalar.m[c * 4 + row];
                total++;
            }
        }
        tv = lnv_mat4_transform(a, v);
        ts = lnv_math_mat4_transform_scalar_(a, v);
        vin[0] = v.x; vin[1] = v.y; vin[2] = v.z; vin[3] = v.w;
        vs[0] = tv.x; vs[1] = tv.y; vs[2] = tv.z; vs[3] = tv.w;
        vr[0] = ts.x; vr[1] = ts.y; vr[2] = ts.z; vr[3] = ts.w;
        for (row = 0; row < 4; ++row) {
            double exact = 0.0, abs_sum = 0.0;
            for (k = 0; k < 4; ++k) {
                double p = (double)a.m[k * 4 + row] * (double)vin[k];
                exact += p;
                abs_sum += fabs(p);
            }
            LNV_CHECK(math_within(vs[row], exact, abs_sum));
            LNV_CHECK(math_within(vr[row], exact, abs_sum));
        }
    }
    printf("  mat4_mul: %u of %u elements bit-identical to the scalar baseline\n", (unsigned)identical, (unsigned)total);
    {   /* exact cases: identity, and NaN propagation to the same elements */
        LnvMat4 m, id = lnv_mat4_identity(), r, s;
        for (i = 0; i < 16; ++i) m.m[i] = math_rnd(&seed);
        r = lnv_mat4_mul(id, m);
        LNV_CHECK(memcmp(&r, &m, sizeof(m)) == 0);
        r = lnv_mat4_mul(m, id);
        LNV_CHECK(memcmp(&r, &m, sizeof(m)) == 0);
        m.m[5] = NAN;   /* column 1, row 1: reaches row 1 of every column of m * m */
        r = lnv_mat4_mul(m, m);
        s = lnv_math_mat4_mul_scalar_(m, m);
        for (i = 0; i < 16; ++i) LNV_CHECK(isnan(r.m[i]) == isnan(s.m[i]));
    }
}

LNV_TEST_SUITE(math) = {
    {"math.srgb_roundtrip", test_srgb_roundtrip},
    {"math.mat4_inverse", test_mat4_inverse},
    {"math.mat3_and_rect", test_mat3_and_rect},
    {"math.quat_and_projection", test_quat_and_projection},
    {"math.simd_matches_scalar", test_simd_matches_scalar},
};
LNV_TEST_SUITE_COUNT(math);

/* ---- threads ------------------------------------------------------------------------ */

typedef struct Counter {
    LnvMutex mutex;
    uint64_t value;
} Counter;

static void counter_worker(void *user)
{
    Counter *c = (Counter *)user;
    int i;
    for (i = 0; i < 20000; ++i) {
        lnv_mutex_lock(&c->mutex);
        c->value++;
        lnv_mutex_unlock(&c->mutex);
    }
}

static void test_mutex_threads(void)
{
    Counter c;
    LnvThread *t[8];
    int i;
    LNV_CHECK_OK(lnv_mutex_init(&c.mutex));
    c.value = 0;
    for (i = 0; i < 8; ++i) LNV_CHECK_OK(lnv_thread_create(NULL, counter_worker, &c, "counter", &t[i]));
    for (i = 0; i < 8; ++i) lnv_thread_join(t[i]);
    LNV_CHECK_EQ_U64(c.value, 160000);
    LNV_CHECK(lnv_mutex_try_lock(&c.mutex));
    lnv_mutex_unlock(&c.mutex);
    lnv_mutex_destroy(&c.mutex);
}

typedef struct Mailbox {
    LnvMutex mutex;
    LnvCondVar cond;
    int value;
    int ready;
} Mailbox;

static void mailbox_sender(void *user)
{
    Mailbox *m = (Mailbox *)user;
    lnv_sleep_ns(5 * LNV_NS_PER_MS);
    lnv_mutex_lock(&m->mutex);
    m->value = 1234;
    m->ready = 1;
    lnv_cond_signal(&m->cond);
    lnv_mutex_unlock(&m->mutex);
}

static void test_condvar(void)
{
    Mailbox m;
    LnvThread *t;
    int64_t start;
    LNV_CHECK_OK(lnv_mutex_init(&m.mutex));
    LNV_CHECK_OK(lnv_cond_init(&m.cond));
    m.value = 0;
    m.ready = 0;
    LNV_CHECK_OK(lnv_thread_create(NULL, mailbox_sender, &m, "sender", &t));
    lnv_mutex_lock(&m.mutex);
    while (!m.ready) lnv_cond_wait(&m.cond, &m.mutex);
    LNV_CHECK_EQ_INT(m.value, 1234);
    start = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnv_cond_wait_timeout(&m.cond, &m.mutex, 20 * LNV_NS_PER_MS), LNV_ERR_TIMEOUT);
    LNV_CHECK(lnv_time_now_ns() - start >= 15 * LNV_NS_PER_MS);
    lnv_mutex_unlock(&m.mutex);
    lnv_thread_join(t);
    lnv_cond_destroy(&m.cond);
    lnv_mutex_destroy(&m.mutex);
}

static LnvOnce g_once = LNV_ONCE_INIT;
static LnvAtomicU32 g_once_calls;
static void once_fn(void *user) { (void)user; lnv_sleep_ns(2 * LNV_NS_PER_MS); (void)lnv_atomic_fetch_add_u32(&g_once_calls, 1, LNV_ORDER_RELAXED); }
static void once_worker(void *user) { (void)user; lnv_once(&g_once, once_fn, NULL); }

static void test_once(void)
{
    LnvThread *t[8];
    int i;
    for (i = 0; i < 8; ++i) LNV_CHECK_OK(lnv_thread_create(NULL, once_worker, NULL, NULL, &t[i]));
    for (i = 0; i < 8; ++i) lnv_thread_join(t[i]);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&g_once_calls, LNV_ORDER_RELAXED), 1);
}

static void record_id(void *user) { *(uint64_t *)user = lnv_thread_current_id(); }

static void test_thread_ids(void)
{
    uint64_t other = 0, self = lnv_thread_current_id();
    LnvThread *t;
    LNV_CHECK(self != 0);
    LNV_CHECK_OK(lnv_thread_create(NULL, record_id, &other, "id", &t));
    lnv_thread_join(t);
    LNV_CHECK(other != 0 && other != self);
    LNV_CHECK_EQ_INT(lnv_thread_create(NULL, NULL, NULL, NULL, &t), LNV_ERR_INVALID_ARGUMENT);
}

/* Producers post permits, consumers take them; every permit is taken exactly once. */
typedef struct SemCtx {
    LnvSemaphore sem;
    LnvAtomicU32 taken;
} SemCtx;

static void sem_consumer(void *user)
{
    SemCtx *s = (SemCtx *)user;
    int i;
    for (i = 0; i < 5000; ++i) {
        lnv_semaphore_wait(&s->sem);
        (void)lnv_atomic_fetch_add_u32(&s->taken, 1u, LNV_ORDER_RELAXED);
    }
}

static void sem_producer(void *user)
{
    SemCtx *s = (SemCtx *)user;
    int i;
    for (i = 0; i < 2500; ++i) lnv_semaphore_post(&s->sem, (i & 1) ? 1u : 3u);   /* 5000 permits */
}

static void test_semaphore(void)
{
    SemCtx s;
    LnvThread *t[8];
    int64_t start;
    int i;
    LNV_REQUIRE(lnv_semaphore_init(&s.sem, 0) == LNV_OK);
    lnv_atomic_store_u32(&s.taken, 0, LNV_ORDER_RELAXED);
    for (i = 0; i < 4; ++i) LNV_CHECK_OK(lnv_thread_create(NULL, sem_producer, &s, "sem-post", &t[i]));
    for (i = 4; i < 8; ++i) LNV_CHECK_OK(lnv_thread_create(NULL, sem_consumer, &s, "sem-wait", &t[i]));
    for (i = 0; i < 8; ++i) lnv_thread_join(t[i]);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&s.taken, LNV_ORDER_RELAXED), 20000);
    LNV_CHECK(!lnv_semaphore_try_wait(&s.sem));   /* 4 x 5000 posted, 4 x 5000 taken */
    start = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnv_semaphore_wait_timeout(&s.sem, 10 * LNV_NS_PER_MS), LNV_ERR_TIMEOUT);
    LNV_CHECK(lnv_time_now_ns() - start >= 8 * LNV_NS_PER_MS);
    lnv_semaphore_post(&s.sem, 2);
    LNV_CHECK_OK(lnv_semaphore_wait_timeout(&s.sem, 0));
    LNV_CHECK(lnv_semaphore_try_wait(&s.sem));
    LNV_CHECK(!lnv_semaphore_try_wait(&s.sem));
    lnv_semaphore_post(&s.sem, UINT32_MAX);
    lnv_semaphore_post(&s.sem, 5);   /* saturates instead of wrapping */
    LNV_CHECK(lnv_semaphore_try_wait(&s.sem));
    lnv_semaphore_destroy(&s.sem);
}

static void test_cpu_info(void)
{
    LnvCpuInfo info = lnv_cpu_info();
    LNV_CHECK(info.logical_cores >= 1);
    LNV_CHECK(info.physical_cores <= 4096);
    printf("  cpu: %u logical, %u physical\n", (unsigned)info.logical_cores, (unsigned)info.physical_cores);
#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_LINUX)
    LNV_CHECK(info.physical_cores >= 1);   /* both platforms report topology */
#endif
}

typedef struct PriorityResults {
    LnvResult low, normal, high, audio, back, invalid;
} PriorityResults;

static void priority_probe(void *user)
{
    PriorityResults *r = (PriorityResults *)user;
    r->low = lnv_thread_set_current_priority(LNV_THREAD_PRIORITY_LOW);
    r->normal = lnv_thread_set_current_priority(LNV_THREAD_PRIORITY_NORMAL);
    r->high = lnv_thread_set_current_priority(LNV_THREAD_PRIORITY_HIGH);
    r->audio = lnv_thread_set_current_priority(LNV_THREAD_PRIORITY_AUDIO);
    r->back = lnv_thread_set_current_priority(LNV_THREAD_PRIORITY_LOW);
    r->invalid = lnv_thread_set_current_priority(42);
}

static int priority_result_ok(LnvResult r)
{
    return r == LNV_OK || r == LNV_ERR_ACCESS_DENIED || r == LNV_ERR_UNSUPPORTED;
}

static void test_thread_priority(void)
{
    PriorityResults r;
    LnvThread *t;
    LNV_REQUIRE(lnv_thread_create(NULL, priority_probe, &r, "priority", &t) == LNV_OK);   /* not the test thread */
    lnv_thread_join(t);
    printf("  priority: low=%s normal=%s high=%s audio=%s back=%s\n", lnv_result_name(r.low),
           lnv_result_name(r.normal), lnv_result_name(r.high), lnv_result_name(r.audio), lnv_result_name(r.back));
#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_LINUX)
    LNV_CHECK_OK(r.low);   /* lowering one's own priority never needs privileges */
#endif
    LNV_CHECK(priority_result_ok(r.low) && priority_result_ok(r.normal) && priority_result_ok(r.high));
    LNV_CHECK(priority_result_ok(r.audio) && priority_result_ok(r.back));
    LNV_CHECK_EQ_INT(r.invalid, LNV_ERR_INVALID_ARGUMENT);
}

LNV_TEST_SUITE(thread) = {
    {"thread.mutex", test_mutex_threads},
    {"thread.condvar", test_condvar},
    {"thread.once", test_once},
    {"thread.ids", test_thread_ids},
    {"thread.semaphore", test_semaphore},
    {"thread.cpu_info", test_cpu_info},
    {"thread.priority", test_thread_priority},
};
LNV_TEST_SUITE_COUNT(thread);

/* ---- time --------------------------------------------------------------------------- */

static void test_monotonic(void)
{
    int64_t prev = lnv_time_now_ns(), t0 = prev;
    int i;
    for (i = 0; i < 100000; ++i) {
        int64_t now = lnv_time_now_ns();
        if (now < prev) { LNV_CHECK(now >= prev); break; }
        prev = now;
    }
    lnv_sleep_ns(10 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_time_now_ns() - t0 >= 9 * LNV_NS_PER_MS);
}

/* Deterministic Gaussian-ish noise: sum of uniforms. */
static double noise(uint64_t *s)
{
    double acc = 0.0;
    int i;
    for (i = 0; i < 4; ++i) {
        *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17;
        acc += (double)(*s >> 11) / 9007199254740992.0 - 0.5;
    }
    return acc;   /* sigma ~ 0.577 */
}

/* Simulate an audio device at 48 kHz running +100 ppm fast, observed every 10 ms with
   ~1 ms (1 sigma) timestamp jitter, plus occasional 8 ms outliers. */
static void test_clock_map_drift_and_jitter(void)
{
    const double true_rate = 48000.0 * (1.0 + 100e-6) / 1e9;   /* frames per ns */
    LnvClockMap m;
    uint64_t seed = 99;
    int64_t h;
    static double errs[600];
    double prev_x = -1.0, p99;
    int i, n = 0, a, b;
    lnv_clock_map_init(&m, 48000.0 / 1e9);
    for (i = 0; i < 1000; ++i) {   /* 10 s */
        int64_t true_h = 1000000000ll + (int64_t)i * 10 * LNV_NS_PER_MS;
        double x = (double)(true_h - 1000000000ll) * true_rate;
        double jitter = noise(&seed) * 1.7 * (double)LNV_NS_PER_MS;
        if (i % 97 == 50) jitter += 8.0 * (double)LNV_NS_PER_MS;   /* outlier */
        lnv_clock_map_observe(&m, true_h + (int64_t)jitter, x);
        if (i >= 400) {   /* after convergence, evaluate the prediction error at the true time */
            double est = lnv_clock_map_from_h(&m, true_h);
            errs[n++] = fabs(est - x) / true_rate;
        }
    }
    for (a = 1; a < n; ++a) {   /* insertion sort, n = 600 */
        double v = errs[a];
        for (b = a - 1; b >= 0 && errs[b] > v; --b) errs[b + 1] = errs[b];
        errs[b + 1] = v;
    }
    p99 = errs[(n * 99) / 100];
    /* Target from docs/multimedia/01-time-and-clocks.md §8: P99 < 0.5 ms under ±100 ppm drift + 1 ms jitter. */
    if (!(p99 < 0.5 * (double)LNV_NS_PER_MS)) LNV_CHECK_NEAR(p99, 0.0, 0.5 * (double)LNV_NS_PER_MS);
    /* Slope from a 2 s window with ~1 ms jitter has a standard error of roughly 120 ppm. */
    LNV_CHECK_NEAR(m.fitted_rate / true_rate, 1.0, 400e-6);
    LNV_CHECK_EQ_U64(m.generation, 0);   /* no jumps after warm-up */
    /* continuity / monotonicity over a fine time grid */
    for (h = 9 * LNV_NS_PER_SEC; h < 10 * LNV_NS_PER_SEC; h += LNV_NS_PER_MS) {
        double x = lnv_clock_map_from_h(&m, h);
        LNV_CHECK(x > prev_x);
        prev_x = x;
    }
}

static void test_clock_map_reset_and_jump(void)
{
    LnvClockMap m;
    int64_t t;
    lnv_clock_map_init(&m, 1.0);   /* x in ns */
    for (t = 0; t < 100; ++t) lnv_clock_map_observe(&m, t * LNV_NS_PER_MS, (double)(t * LNV_NS_PER_MS));
    LNV_CHECK_EQ_U64(m.generation, 0);
    LNV_CHECK_NEAR(lnv_clock_map_from_h(&m, 200 * LNV_NS_PER_MS), 200.0 * LNV_NS_PER_MS, 1000.0);
    LNV_CHECK_NEAR((double)lnv_clock_map_to_h(&m, 300.0 * LNV_NS_PER_MS), 300.0 * LNV_NS_PER_MS, 1000.0);
    lnv_clock_map_reset(&m, 100 * LNV_NS_PER_MS, 0.0);   /* seek to 0 */
    LNV_CHECK_EQ_U64(m.generation, 1);
    LNV_CHECK_NEAR(lnv_clock_map_from_h(&m, 150 * LNV_NS_PER_MS), 50.0 * LNV_NS_PER_MS, 1.0);
    /* observations going back in time are rejected */
    lnv_clock_map_observe(&m, 50 * LNV_NS_PER_MS, 0.0);
    LNV_CHECK_EQ_U64(m.rejected_count_, 1);
}

/* KI-058: short sleeps must not snap to the default 15.625 ms Windows timer tick. */
static void test_short_sleep_resolution(void)
{
    int64_t samples[7];
    int i, j;
    lnv_sleep_ns(1 * LNV_NS_PER_MS); /* warm up */
    for (i = 0; i < 7; ++i) {
        int64_t t0 = lnv_time_now_ns();
        lnv_sleep_ns(1 * LNV_NS_PER_MS);
        samples[i] = lnv_time_now_ns() - t0;
    }
    for (i = 1; i < 7; ++i) {
        int64_t v = samples[i];
        for (j = i - 1; j >= 0 && samples[j] > v; --j) samples[j + 1] = samples[j];
        samples[j + 1] = v;
    }
    /* Median of 1 ms sleeps: must actually sleep (>= 0.5 ms) and stay well below 15.6 ms (< 8 ms). */
    LNV_CHECK(samples[3] >= 500000ll);
    LNV_CHECK(samples[3] < 8 * LNV_NS_PER_MS);
}

LNV_TEST_SUITE(time) = {
    {"time.monotonic", test_monotonic},
    {"time.short_sleep_resolution", test_short_sleep_resolution},
    {"time.clock_map_drift_and_jitter", test_clock_map_drift_and_jitter},
    {"time.clock_map_reset_and_jump", test_clock_map_reset_and_jump},
};
LNV_TEST_SUITE_COUNT(time);
