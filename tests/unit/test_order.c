/*
 * Tests: what one thread sees of what another has written, and in which order (lunivect/core/atomic.h). On x64 nearly all of it holds by
 * itself; on ARM64 only what the operations ask for. Each case is two or three threads that go over the same places at the same time, many of
 * them, and what must not be seen of a place.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include <stdlib.h>
#include <string.h>

enum { ORDER_PLACES = 2048, ORDER_ROUNDS = 40 };

/* Apart from its neighbours: on one line of the cache the two variables would arrive together. */
typedef struct OrderCell {
    LnvAtomicU32 v;
    uint32_t plain;
    unsigned char apart[120];
} OrderCell;

typedef struct Order {
    OrderCell *x, *y;
    uint32_t *first, *second;          /* what the threads have read, one for each place */
    LnvAtomicU32 round, done;
    uint32_t threads;
    void (*part)(struct Order *o, uint32_t who, uint32_t place, uint32_t round);
} Order;

typedef struct OrderWho { Order *o; uint32_t who; } OrderWho;

static void order_worker(void *user)
{
    const OrderWho *w = (const OrderWho *)user;
    uint32_t round, i;
    for (round = 1u; round <= ORDER_ROUNDS; ++round) {
        uint32_t spins = 0u;
        while (lnv_atomic_load_u32(&w->o->round, LNV_ORDER_ACQUIRE) < round) {
            if (++spins > 2000u) lnv_thread_yield();
            else lnv_cpu_relax();
        }
        for (i = 0u; i < ORDER_PLACES; ++i) w->o->part(w->o, w->who, i, round);
        (void)lnv_atomic_fetch_add_u32(&w->o->done, 1u, LNV_ORDER_ACQ_REL);
    }
}

/* `bad`: whether what was read of a place cannot be. Returns how often that was. */
static uint32_t order_run(uint32_t threads, void (*part)(Order *, uint32_t, uint32_t, uint32_t),
                          bool (*bad)(const Order *o, uint32_t place, uint32_t round))
{
    Order o;
    OrderWho who[3];
    LnvThread *t[3] = { NULL, NULL, NULL };
    uint32_t round, i, n = 0u;
    memset(&o, 0, sizeof(o));
    o.x = (OrderCell *)calloc(ORDER_PLACES, sizeof(OrderCell));
    o.y = (OrderCell *)calloc(ORDER_PLACES, sizeof(OrderCell));
    o.first = (uint32_t *)calloc(ORDER_PLACES, sizeof(uint32_t));
    o.second = (uint32_t *)calloc(ORDER_PLACES, sizeof(uint32_t));
    LNV_CHECK(o.x != NULL && o.y != NULL && o.first != NULL && o.second != NULL);
    o.threads = threads;
    o.part = part;
    for (i = 0u; i < threads && o.x != NULL && o.y != NULL && o.first != NULL && o.second != NULL; ++i) {
        who[i].o = &o;
        who[i].who = i;
        LNV_CHECK_OK(lnv_thread_create(NULL, order_worker, &who[i], "order", &t[i]));
    }
    for (round = 1u; round <= ORDER_ROUNDS && t[threads - 1u] != NULL; ++round) {
        lnv_atomic_store_u32(&o.done, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&o.round, round, LNV_ORDER_RELEASE);
        while (lnv_atomic_load_u32(&o.done, LNV_ORDER_ACQUIRE) < threads) lnv_thread_yield();
        for (i = 0u; i < ORDER_PLACES; ++i) {
            if (bad(&o, i, round)) ++n;
        }
    }
    lnv_atomic_store_u32(&o.round, ORDER_ROUNDS, LNV_ORDER_RELEASE);
    for (i = 0u; i < threads; ++i) {
        if (t[i] != NULL) lnv_thread_join(t[i]);
    }
    free(o.x);
    free(o.y);
    free(o.first);
    free(o.second);
    return n;
}

/* ---- a message: written, then told of ---------------------------------------------- */

static void message_part(Order *o, uint32_t who, uint32_t i, uint32_t round)
{
    if (who == 0u) {
        lnv_atomic_store_u32(&o->x[i].v, round, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&o->y[i].v, round, LNV_ORDER_RELEASE);
    } else {       /* from the other end: the two meet, and who reads is as close as can be */
        i = ORDER_PLACES - 1u - i;
        o->first[i] = lnv_atomic_load_u32(&o->y[i].v, LNV_ORDER_ACQUIRE);
        o->second[i] = lnv_atomic_load_u32(&o->x[i].v, LNV_ORDER_RELAXED);
    }
}

static void message_fence_part(Order *o, uint32_t who, uint32_t i, uint32_t round)
{
    if (who == 0u) {
        lnv_atomic_store_u32(&o->x[i].v, round, LNV_ORDER_RELAXED);
        lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&o->y[i].v, round, LNV_ORDER_RELAXED);
    } else {
        i = ORDER_PLACES - 1u - i;
        o->first[i] = lnv_atomic_load_u32(&o->y[i].v, LNV_ORDER_RELAXED);
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        o->second[i] = lnv_atomic_load_u32(&o->x[i].v, LNV_ORDER_RELAXED);
    }
}

static bool message_bad(const Order *o, uint32_t i, uint32_t round) { return o->first[i] == round && o->second[i] != round; }

static void test_order_message(void)
{
    LNV_CHECK_EQ_U64(order_run(2u, message_part, message_bad), 0u);
    LNV_CHECK_EQ_U64(order_run(2u, message_fence_part, message_bad), 0u);
}

/* ---- each says something and then looks whether the other has: one of them must see it -- */

static void each_looks_part(Order *o, uint32_t who, uint32_t i, uint32_t round)
{
    if (who == 0u) {
        lnv_atomic_store_u32(&o->x[i].v, round, LNV_ORDER_SEQ_CST);
        o->first[i] = lnv_atomic_load_u32(&o->y[i].v, LNV_ORDER_SEQ_CST);
    } else {
        lnv_atomic_store_u32(&o->y[i].v, round, LNV_ORDER_SEQ_CST);
        o->second[i] = lnv_atomic_load_u32(&o->x[i].v, LNV_ORDER_SEQ_CST);
    }
}

/* As job groups and stopped threads have it: something is counted, and then looked at. */
static void each_counts_part(Order *o, uint32_t who, uint32_t i, uint32_t round)
{
    LNV_UNUSED(round);
    if (who == 0u) {
        (void)lnv_atomic_fetch_add_u32(&o->x[i].v, 1u, LNV_ORDER_SEQ_CST);
        o->first[i] = lnv_atomic_load_u32(&o->y[i].v, LNV_ORDER_SEQ_CST);
    } else {
        (void)lnv_atomic_fetch_add_u32(&o->y[i].v, 1u, LNV_ORDER_SEQ_CST);
        o->second[i] = lnv_atomic_load_u32(&o->x[i].v, LNV_ORDER_SEQ_CST);
    }
}

static void each_fences_part(Order *o, uint32_t who, uint32_t i, uint32_t round)
{
    OrderCell *mine = who == 0u ? &o->x[i] : &o->y[i], *other = who == 0u ? &o->y[i] : &o->x[i];
    lnv_atomic_store_u32(&mine->v, round, LNV_ORDER_RELAXED);
    lnv_atomic_thread_fence(LNV_ORDER_SEQ_CST);
    (who == 0u ? o->first : o->second)[i] = lnv_atomic_load_u32(&other->v, LNV_ORDER_RELAXED);
}

static bool each_bad(const Order *o, uint32_t i, uint32_t round) { return o->first[i] != round && o->second[i] != round; }

static void test_order_each_looks(void)
{
    LNV_CHECK_EQ_U64(order_run(2u, each_looks_part, each_bad), 0u);
    LNV_CHECK_EQ_U64(order_run(2u, each_counts_part, each_bad), 0u);
    LNV_CHECK_EQ_U64(order_run(2u, each_fences_part, each_bad), 0u);
}

/* ---- the last reference: who lets go last sees what the others have written --------- */

static void last_part(Order *o, uint32_t who, uint32_t i, uint32_t round)
{
    LNV_UNUSED(round);
    if (who == 0u) o->x[i].plain += 1u;               /* not atomic: only the references keep them apart */
    else o->y[i].plain += 1u;
    if (lnv_atomic_fetch_add_u32(&o->x[i].v, 1u, LNV_ORDER_ACQ_REL) % 2u == 1u) {
        o->first[i] = o->x[i].plain;
        o->second[i] = o->y[i].plain;
    }
}

static bool last_bad(const Order *o, uint32_t i, uint32_t round) { return o->first[i] != round || o->second[i] != round; }

static void test_order_last_reference(void)
{
    LNV_CHECK_EQ_U64(order_run(2u, last_part, last_bad), 0u);
}

/* ---- a lock made of a compare-and-swap --------------------------------------------- */

static void lock_part(Order *o, uint32_t who, uint32_t i, uint32_t round)
{
    uint32_t free_ = 0u;
    LNV_UNUSED(who);
    LNV_UNUSED(round);
    i %= 8u;
    while (!lnv_atomic_cas_u32(&o->x[i].v, &free_, 1u, LNV_ORDER_ACQUIRE)) {
        free_ = 0u;
        lnv_cpu_relax();
    }
    o->y[i].plain += 1u;
    lnv_atomic_store_u32(&o->x[i].v, 0u, LNV_ORDER_RELEASE);
}

static bool lock_bad(const Order *o, uint32_t i, uint32_t round)
{
    return i < 8u && o->y[i].plain != round * 3u * (ORDER_PLACES / 8u);
}

static void test_order_lock(void)
{
    LNV_CHECK_EQ_U64(order_run(3u, lock_part, lock_bad), 0u);
}

/* ---- a snapshot with a count before and after (audio meters, clocks, the limiter) ---- */

enum { SNAPSHOT_WRITES = 150000, SNAPSHOT_FIELDS = 12 };

typedef struct Snapshot {
    LnvAtomicU64 seq;
    unsigned char apart[120];
    LnvAtomicU64 field[SNAPSHOT_FIELDS];
    LnvAtomicU32 stop;
} Snapshot;

static void snapshot_writer(void *user)
{
    Snapshot *s = (Snapshot *)user;
    uint64_t n;
    uint32_t i;
    for (n = 1u; n <= SNAPSHOT_WRITES; ++n) {
        const uint64_t seq = lnv_atomic_load_u64(&s->seq, LNV_ORDER_RELAXED);
        lnv_atomic_store_u64(&s->seq, seq + 1u, LNV_ORDER_RELAXED);
        lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
        for (i = 0u; i < SNAPSHOT_FIELDS; ++i) lnv_atomic_store_u64(&s->field[i], n, LNV_ORDER_RELAXED);
        lnv_atomic_store_u64(&s->seq, seq + 2u, LNV_ORDER_RELEASE);
    }
    lnv_atomic_store_u32(&s->stop, 1u, LNV_ORDER_RELEASE);
}

static void test_order_snapshot(void)
{
    Snapshot *s = (Snapshot *)calloc(1u, sizeof(*s));
    LnvThread *t = NULL;
    uint64_t torn = 0u, last = 0u, back = 0u;
    LNV_REQUIRE(s != NULL);
    LNV_CHECK_OK(lnv_thread_create(NULL, snapshot_writer, s, "snapshot", &t));
    while (t != NULL && lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
        uint64_t f[SNAPSHOT_FIELDS];
        uint32_t i;
        const uint64_t s1 = lnv_atomic_load_u64(&s->seq, LNV_ORDER_ACQUIRE);
        if ((s1 & 1u) != 0u) { lnv_cpu_relax(); continue; }
        for (i = 0u; i < SNAPSHOT_FIELDS; ++i) f[i] = lnv_atomic_load_u64(&s->field[i], LNV_ORDER_RELAXED);
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        if (lnv_atomic_load_u64(&s->seq, LNV_ORDER_RELAXED) != s1) continue;
        for (i = 1u; i < SNAPSHOT_FIELDS; ++i) torn += f[i] != f[0] ? 1u : 0u;
        back += f[0] < last ? 1u : 0u;
        last = f[0];
    }
    if (t != NULL) lnv_thread_join(t);
    LNV_CHECK_EQ_U64(torn, 0u);
    LNV_CHECK_EQ_U64(back, 0u);
    free(s);
}

/* ---- a queue whose items are more than one word ------------------------------------- */

enum { RING_ITEMS = 200000 };
typedef struct RingItem { uint64_t a, b, c, d; } RingItem;

static void ring_producer(void *user)
{
    LnvSpscRing *r = (LnvSpscRing *)user;
    uint64_t i;
    for (i = 1u; i <= RING_ITEMS; ++i) {
        RingItem it;
        it.a = i;
        it.b = i * 3u;
        it.c = ~i;
        it.d = i;
        while (!lnv_spsc_ring_push(r, &it)) lnv_cpu_relax();
    }
}

static void test_order_ring(void)
{
    LnvSpscRing r;
    LnvThread *t = NULL;
    uint64_t want = 1u, bad = 0u;
    LNV_CHECK_OK(lnv_spsc_ring_init(&r, NULL, sizeof(RingItem), 4u));      /* small: the two are always close to each other */
    LNV_CHECK_OK(lnv_thread_create(NULL, ring_producer, &r, "ring", &t));
    while (t != NULL && want <= RING_ITEMS) {
        RingItem it;
        if (!lnv_spsc_ring_pop(&r, &it)) { lnv_cpu_relax(); continue; }
        bad += it.a != want || it.b != want * 3u || it.c != ~want || it.d != want ? 1u : 0u;
        ++want;
    }
    if (t != NULL) lnv_thread_join(t);
    LNV_CHECK_EQ_U64(bad, 0u);
    lnv_spsc_ring_destroy(&r);
}

LNV_TEST_SUITE(order) = {
    { "order.message", test_order_message },
    { "order.each_looks", test_order_each_looks },
    { "order.last_reference", test_order_last_reference },
    { "order.lock", test_order_lock },
    { "order.snapshot", test_order_snapshot },
    { "order.ring", test_order_ring },
};
LNV_TEST_SUITE_COUNT(order);
