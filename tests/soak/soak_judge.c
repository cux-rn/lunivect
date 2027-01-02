/*
 * Lunivect soak test - whether a number goes up for ever.
 * SPDX-License-Identifier: MIT
 *
 * What a leak looks like: each round leaves a little more than the one before, until the end. What is no leak: a cache that fills (the rounds
 * until it is full do not count), a driver that takes a few megabytes at once and keeps them, and noise. So two things have to hold together:
 *   - the later of two rounds is the higher one in at least 80 % of all pairs. Noise has 50 %, one step in the middle has about 75 %;
 *   - over the rounds that count it has grown by more than the limit. The slope is the median of the slopes of all pairs (Theil and Sen), which one
 *     round that is far off does not move.
 *
 * The limits are at least twice the largest growth seen in runs without a leak (docs/performance/04-soak.md has the numbers), and no less
 * than a few objects of that kind. With more rounds the same limit finds a smaller leak.
 */
#include "soak.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct SoakKind {
    const char *name;
    double at_least;        /* growth below this is never a leak */
    double share;           /* nor below this share of the level */
    bool judged;
} SoakKind;

static const SoakKind g_kinds[SOAK_WHAT_COUNT] = {
    { "heap bytes", 64.0 * 1024.0, 0.01, true },
    { "heap blocks", 64.0, 0.01, true },
    { "process bytes", 8.0 * 1024.0 * 1024.0, 0.05, true },
    { "gpu bytes", 8.0 * 1024.0 * 1024.0, 0.05, true },
    { "handles", 12.0, 0.02, true },
    { "threads", 2.5, 0.0, true },
    { "frame us", 300.0, 0.30, true },
    { "frame p99 us", 0.0, 0.0, false },
};

const char *soak_name(SoakWhat what) { return (uint32_t)what < SOAK_WHAT_COUNT ? g_kinds[what].name : "?"; }

static int by_size(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

static double median(double *v, uint32_t n)
{
    if (n == 0u) return 0.0;
    qsort(v, n, sizeof(v[0]), by_size);
    return n % 2u != 0u ? v[n / 2u] : 0.5 * (v[n / 2u - 1u] + v[n / 2u]);
}

static double limit_of(SoakWhat what, double level)
{
    return g_kinds[what].at_least > g_kinds[what].share * level ? g_kinds[what].at_least : g_kinds[what].share * level;
}

/* Over the next four rounds, does it grow by so little that the rounds of a part do not come to the limit at this rate? */
static bool is_full(SoakWhat what, const double *v)
{
    return v[4] - v[0] <= limit_of(what, v[0]) / 16.0;
}

uint32_t soak_rounds_left_out(const double *bytes, const double *blocks, uint32_t rounds)
{
    const uint32_t quarter = rounds / 4u, half = rounds / 2u;
    uint32_t r = quarter < 2u ? 2u : quarter > 10u ? 10u : quarter;
    while (r < half && r + 4u < rounds && !(is_full(SOAK_HEAP_BYTES, bytes + r) && is_full(SOAK_HEAP_BLOCKS, blocks + r))) ++r;
    return r;
}

uint32_t soak_rounds_before_loss(uint32_t rounds, bool lost, bool others)
{
    return !lost ? rounds : !others ? 0u : rounds - rounds / 3u;
}

SoakTrend soak_judge(SoakWhat what, const double *values, uint32_t rounds, uint32_t skip)
{
    SoakTrend t;
    const uint32_t n = rounds > skip ? rounds - skip : 0u;
    const double *v = values + skip;
    double *work;
    uint32_t i, j, pairs = 0u;
    double higher = 0.0;
    memset(&t, 0, sizeof(t));
    if (n < SOAK_MIN_ROUNDS) return t;
    work = (double *)malloc(sizeof(double) * n * n);
    if (work == NULL) return t;
    memcpy(work, v, sizeof(double) * n);
    t.level = median(work, n);
    for (i = 0u; i < n; ++i) {
        for (j = i + 1u; j < n; ++j) {
            work[pairs++] = (v[j] - v[i]) / (double)(j - i);
            higher += v[j] > v[i] ? 1.0 : v[j] < v[i] ? 0.0 : 0.5;
        }
    }
    t.rising = higher / (double)pairs;
    t.slope = median(work, pairs);
    t.growth = t.slope * (double)(n - 1u);
    t.limit = limit_of(what, t.level);
    t.bad = g_kinds[what].judged && t.rising >= 0.8 && t.growth > t.limit;
    free(work);
    return t;
}

/* A Mac gives the memory of pictures back when it likes: from one round to the next 100 MB go and come. Of a few numbers that only jump, enough are
 * in order by chance; of 1 000 such runs of the shortest kind, how many would be called growing? */
static uint32_t false_alarms(void)
{
    enum { RUNS = 1000 };
    const uint32_t rounds = SOAK_ROUNDS_LEAST - soak_rounds_before_loss(SOAK_ROUNDS_LEAST, true, true);
    double same[SOAK_ROUNDS_LEAST];
    uint32_t run, i, seed = 11u, alarms = 0u;
    for (run = 0u; run < RUNS; ++run) {
        double v[SOAK_ROUNDS_LEAST];
        for (i = 0u; i < rounds; ++i) same[i] = 1000.0;
        for (i = 0u; i < rounds; ++i) {
            seed = seed * 1103515245u + 12345u;
            v[i] = 150e6 + 150e6 * (double)((seed >> 16) & 0x7FFFu) / 32767.0;
        }
        alarms += soak_judge(SOAK_PROCESS_BYTES, v, rounds, soak_rounds_left_out(same, same, rounds)).bad ? 1u : 0u;
    }
    return alarms;
}

/* The blocks of a run on Linux: text that stops at a different place in each round fills a cache more and more slowly, and it is full after 24
 * rounds. `each`: and a leak with it. */
static int test_cache(const char *name, double each, double bytes_of_one, bool want)
{
    static const double blocks[] = { 3155, 3178, 3194, 3195, 3208, 3214, 3223, 3229, 3227, 3232, 3236, 3236, 3241, 3245, 3250, 3259,
                                     3266, 3269, 3275, 3275, 3276, 3281, 3281, 3284, 3286, 3285, 3283, 3285, 3284, 3287, 3287, 3315 };
    enum { ROUNDS = (int)(sizeof(blocks) / sizeof(blocks[0])) };
    double v[ROUNDS], bytes[ROUNDS];
    uint32_t i, skip;
    SoakTrend t, b;
    for (i = 0u; i < (uint32_t)ROUNDS; ++i) {
        v[i] = blocks[i] + each * (double)i;
        bytes[i] = 4.8e6 + blocks[i] * 170.0 + each * bytes_of_one * (double)i;
    }
    skip = soak_rounds_left_out(bytes, v, (uint32_t)ROUNDS);
    t = soak_judge(SOAK_HEAP_BLOCKS, v, (uint32_t)ROUNDS, skip);
    b = soak_judge(SOAK_HEAP_BYTES, bytes, (uint32_t)ROUNDS, skip);
    printf("%-42s growth %8.0f blocks from round %u, rising %.2f: %s\n", name, t.growth, (unsigned)skip + 1u, t.rising, t.bad || b.bad ? "bad" : "good");
    if ((t.bad || b.bad) == want) return 0;
    printf("    wrong\n");
    return 1;
}

int soak_test_judge(void)
{
    enum { ROUNDS = 20 };
    static const struct { const char *name; double start, each, step_at, step, noise; bool bad; } cases[] = {
        { "the same all the time", 50e6, 0.0, 0.0, 0.0, 0.0, false },
        { "noise of 2 MB", 200e6, 0.0, 0.0, 0.0, 2e6, false },
        { "a cache that is full after four rounds", 150e6, 0.0, 4.0, 60e6, 0.5e6, false },
        { "3 MB at once in the middle", 200e6, 0.0, 12.0, 3e6, 0.0, false },
        { "1 MB in each round", 100e6, 1e6, 0.0, 0.0, 0.0, true },
        { "1 MB in each round, and noise", 100e6, 1e6, 0.0, 0.0, 2e6, true },
        { "less in each round", 100e6, -1e6, 0.0, 0.0, 0.0, false },
    };
    uint32_t c, i, seed = 7u;
    int wrong = 0;
    for (c = 0u; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        double v[ROUNDS], same[ROUNDS];
        SoakTrend t;
        for (i = 0u; i < ROUNDS; ++i) same[i] = 1000.0;
        for (i = 0u; i < ROUNDS; ++i) {
            seed = seed * 1103515245u + 12345u;
            v[i] = cases[c].start + cases[c].each * (double)i + ((double)i >= cases[c].step_at ? cases[c].step : 0.0) +
                   cases[c].noise * ((double)((seed >> 16) & 0x7FFFu) / 32767.0 - 0.5);
        }
        t = soak_judge(SOAK_PROCESS_BYTES, v, ROUNDS, soak_rounds_left_out(same, same, ROUNDS));
        printf("%-42s growth %8.2f MB, rising %.2f: %s\n", cases[c].name, t.growth / 1e6, t.rising, t.bad ? "bad" : "good");
        if (t.bad != cases[c].bad) {
            printf("    wrong\n");
            ++wrong;
        }
    }
    for (i = SOAK_ROUNDS_LEAST; i <= 240u; ++i) {
        const uint32_t before = soak_rounds_before_loss(i, true, true), after = i - before;
        double more[240];
        uint32_t k;
        for (k = 0u; k < i; ++k) more[k] = 1e6 * (double)k;
        if (before < after || before - soak_rounds_left_out(more, more, before) < SOAK_MIN_ROUNDS ||
            after - soak_rounds_left_out(more, more, after) < SOAK_MIN_ROUNDS) {
            printf("%u rounds: %u and %u are too few\n", (unsigned)i, (unsigned)before, (unsigned)after);
            ++wrong;
        }
    }
    wrong += test_cache("a cache that fills more and more slowly", 0.0, 0.0, false);
    wrong += test_cache("the same, and 16 blocks in each round", 16.0, 64.0, true);
    wrong += test_cache("the same, and 1 block of 16 KB in each", 1.0, 16384.0, true);
    i = false_alarms();
    printf("%-42s %u of 1000\n", "called growing by chance, on a Mac", (unsigned)i);
    if (i > 20u) {
        printf("    wrong\n");
        ++wrong;
    }
    if (soak_rounds_before_loss(30u, false, true) != 30u || soak_rounds_before_loss(30u, true, false) != 0u) {
        printf("only one kind of load: all rounds are one part\n");
        ++wrong;
    }
    return wrong;
}
