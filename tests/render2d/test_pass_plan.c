/*
 * Which passes of a canvas are drawn side by side, and in which textures (src/render2d/pass_plan.h, T6-REF-02). No GPU.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core/context.h"
#include "pass_plan.h"

#include <string.h>

enum { PP_RGBA = 1, PP_R8 = 2, PP_HALF = 3 };
#define PP_MAX 1200u

typedef struct PpCase_ {
    LnvR2dPlanPass_ pass[PP_MAX];
    LnvR2dPlanRead_ read[PP_MAX * 3u];
    uint32_t count, reads;
    uint32_t max_dim;
} PpCase_;

static PpCase_ pp;
static uint32_t pp_seed;

#define PP_CHECK(cond, ...) \
    do { if (!(cond)) lnv_test_failf(__FILE__, __LINE__, __VA_ARGS__); } while (0)

static uint32_t pp_rand(uint32_t below)
{
    pp_seed = pp_seed * 1664525u + 1013904223u;
    return (pp_seed >> 8) % below;
}

/* As r2d_bucket_dim does it for a pass that has a texture for itself. */
static uint32_t pp_bucket(uint32_t v)
{
    uint32_t b = 256u;
    if (v <= 64u) return 64u;
    if (v <= 256u) return (v + 63u) & ~63u;
    while (b < v) b *= 2u;
    return b;
}

static uint32_t pp_add(uint32_t w, uint32_t h, uint32_t format)
{
    LnvR2dPlanPass_ *p = &pp.pass[pp.count];
    memset(p, 0, sizeof(*p));
    p->width = w;
    p->height = h;
    p->tex_w = pp_bucket(w);
    p->tex_h = pp_bucket(h);
    p->format = format;
    p->texel_bytes = format == PP_R8 ? 1u : (format == PP_HALF ? 8u : 4u);
    return pp.count++;
}

static void pp_read(uint32_t from, uint32_t to)
{
    pp.read[pp.reads].from = from;
    pp.read[pp.reads].to = to;
    pp.reads++;
}

/* A layer with a shadow: itself, its coverage blurred both ways, the two together. */
static uint32_t pp_card(uint32_t w, uint32_t h, uint32_t reach)
{
    uint32_t a = pp_add(w, h, PP_RGBA), x = pp_add(w + 2u * reach, h, PP_R8), y = pp_add(w + 2u * reach, h + 2u * reach, PP_R8);
    uint32_t all = pp_add(w + 2u * reach, h + 2u * reach, PP_RGBA);
    pp_read(a, x);
    pp_read(x, y);
    pp_read(y, all);
    pp_read(a, all);
    return all;
}

static void pp_reset(void)
{
    memset(&pp, 0, sizeof(pp));
    pp.max_dim = 16384u;
}

static bool pp_overlap(const LnvR2dPlanPass_ *a, const LnvR2dPlanPass_ *b)
{
    return a->x < b->x + b->width + 1u && b->x < a->x + a->width + 1u && a->y < b->y + b->height + 1u && b->y < a->y + a->height + 1u;
}

/* Everything that must hold for any plan. */
static void pp_verify(const LnvR2dPlan_ *plan)
{
    static bool seen[PP_MAX];
    static uint32_t busy[PP_MAX];      /* per texture: the last group that reads what is in it, + 1 */
    uint32_t g, i, k, n = 0u;
    uint64_t bytes = 0u;
    memset(seen, 0, sizeof(seen));
    memset(busy, 0, sizeof(busy));
    for (g = 0u; g < plan->group_count; ++g) {
        const LnvR2dPlanGroup_ *gr = &plan->groups[g];
        const LnvR2dPlanTexture_ *t;
        const LnvR2dPlanPass_ *head;
        uint32_t last = g + 1u;
        LNV_REQUIRE(gr->count > 0u && gr->first == n && gr->texture < plan->texture_count);
        LNV_REQUIRE(gr->first + gr->count <= pp.count);
        t = &plan->textures[gr->texture];
        head = &pp.pass[plan->order[gr->first]];
        LNV_CHECK(t->format == head->format && t->texel_bytes == head->texel_bytes);
        LNV_CHECK(t->width <= pp.max_dim && t->height <= pp.max_dim);
        if (gr->count == 1u) {   /* as if there were no others: the coordinates that were recorded stay right */
            LNV_CHECK(head->x == 0u && head->y == 0u && t->width == head->tex_w && t->height == head->tex_h);
        }
        for (i = 0u; i < gr->count; ++i) {
            const uint32_t pi = plan->order[gr->first + i];
            const LnvR2dPlanPass_ *p = &pp.pass[pi];
            LNV_REQUIRE(pi < pp.count && !seen[pi]);
            seen[pi] = true;
            LNV_CHECK_EQ_INT(p->group, g);
            LNV_CHECK(p->format == head->format && p->clear == head->clear);
            LNV_CHECK(!p->alone || gr->count == 1u);
            LNV_CHECK(p->x + p->width <= t->width && p->y + p->height <= t->height);
            for (k = 0u; k < i && gr->count < 200u; ++k) LNV_CHECK(!pp_overlap(p, &pp.pass[plan->order[gr->first + k]]));
            if (p->at_end) last = UINT32_MAX;
        }
        for (i = 0u; i < pp.reads; ++i) {
            const uint32_t to = pp.pass[pp.read[i].to].group;
            if (pp.pass[pp.read[i].from].group == g && last != UINT32_MAX && to + 1u > last) last = to + 1u;
        }
        PP_CHECK(busy[gr->texture] < g + 1u, "group %u draws into what group %u still reads", (unsigned)g, (unsigned)busy[gr->texture] - 1u);
        busy[gr->texture] = last;
        n += gr->count;
    }
    LNV_CHECK_EQ_INT(n, pp.count);
    for (i = 0u; i < pp.reads; ++i) {
        PP_CHECK(pp.pass[pp.read[i].from].group < pp.pass[pp.read[i].to].group, "%u is not there when %u reads it",
                      (unsigned)pp.read[i].from, (unsigned)pp.read[i].to);
    }
    for (i = 0u; i < plan->texture_count; ++i) {
        bytes += (uint64_t)plan->textures[i].width * plan->textures[i].height * plan->textures[i].texel_bytes;
    }
    LNV_CHECK_EQ_U64(bytes, plan->bytes);
    LNV_CHECK(plan->bytes <= plan->bytes_apart + (plan->bytes_apart / 4u > (1u << 20) ? plan->bytes_apart / 4u : (1u << 20)));
}

static LnvR2dPlan_ pp_plan(LnvArena *arena)
{
    LnvR2dPlan_ plan;
    LNV_CHECK_OK(lnv_r2d_plan_(arena, pp.pass, pp.count, pp.read, pp.reads, pp.max_dim, &plan));
    pp_verify(&plan);
    return plan;
}

/* The scene of the decision: 24 cards of 240 x 160, each with the shadow that a blur of 8 gives. */
static void test_plan_cards(void)
{
    LnvArena arena;
    LnvR2dPlan_ plan;
    uint32_t i, reach, round;
    lnv_arena_init(&arena, NULL, 0u, 0u);
    for (round = 0u; round < 2u; ++round) {
        reach = round == 0u ? 25u : 73u;
        pp_reset();
        for (i = 0u; i < 24u; ++i) pp.pass[pp_card(240u, 160u, reach)].at_end = true;
        plan = pp_plan(&arena);
        PP_CHECK(plan.group_count <= 8u, "%u passes", (unsigned)plan.group_count);
        PP_CHECK(plan.bytes * 10u <= plan.bytes_apart * 13u, "%u KiB instead of %u", (unsigned)(plan.bytes >> 10),
                      (unsigned)(plan.bytes_apart >> 10));
        lnv_arena_reset(&arena);
    }
    /* Small ones, for which a bit more memory does not matter: no pass that could be saved is left. */
    pp_reset();
    for (i = 0u; i < 24u; ++i) pp.pass[pp_card(48u, 48u, 4u)].at_end = true;
    plan = pp_plan(&arena);
    LNV_CHECK_EQ_INT(plan.group_count, 4u);
    lnv_arena_destroy(&arena);
}

/* One panel is not changed at all: the same order, a texture as before, and one that is free is used again. */
static void test_plan_nothing_to_share(void)
{
    LnvArena arena;
    LnvR2dPlan_ plan;
    uint32_t i;
    lnv_arena_init(&arena, NULL, 0u, 0u);
    pp_reset();
    plan = pp_plan(&arena);
    LNV_CHECK(plan.group_count == 0u && plan.texture_count == 0u && plan.bytes == 0u);

    for (i = 0u; i < 6u; ++i) {
        (void)pp_add(400u, 300u, PP_RGBA);
        if (i > 0u) pp_read(i - 1u, i);
    }
    pp.pass[5].at_end = true;
    plan = pp_plan(&arena);
    LNV_CHECK_EQ_INT(plan.group_count, 6u);
    LNV_CHECK_EQ_INT(plan.texture_count, 2u);
    LNV_CHECK_EQ_U64(plan.bytes, 2u * 512u * 512u * 4u);
    LNV_CHECK_EQ_U64(plan.bytes, plan.bytes_apart);
    for (i = 0u; i < 6u; ++i) LNV_CHECK_EQ_INT(plan.order[i], i);

    /* Other formats, other colours to begin with, one that must be alone, and one larger than any texture that is shared. */
    pp_reset();
    (void)pp_add(100u, 100u, PP_RGBA);
    (void)pp_add(100u, 100u, PP_R8);
    pp.pass[pp_add(100u, 100u, PP_RGBA)].clear = 1u;
    pp.pass[pp_add(100u, 100u, PP_RGBA)].alone = true;
    (void)pp_add(LNV_R2D_PLAN_MAX_DIM + 1u, 100u, PP_RGBA);
    for (i = 0u; i < pp.count; ++i) pp.pass[i].at_end = true;
    plan = pp_plan(&arena);
    LNV_CHECK_EQ_INT(plan.group_count, 5u);
    lnv_arena_destroy(&arena);
}

/* Layers in a layer, and glass that shows what other glass did. */
static void test_plan_levels(void)
{
    LnvArena arena;
    LnvR2dPlan_ plan;
    uint32_t card[4], outer, i;
    lnv_arena_init(&arena, NULL, 0u, 0u);
    pp_reset();
    for (i = 0u; i < 4u; ++i) card[i] = pp_card(60u, 40u, 6u);
    outer = pp_add(400u, 300u, PP_RGBA);     /* finished after the cards, which it shows */
    for (i = 0u; i < 4u; ++i) pp_read(card[i], outer);
    pp.pass[outer].at_end = true;
    pp.pass[pp_card(60u, 40u, 6u)].at_end = true;   /* one more beside it: joins the others */
    plan = pp_plan(&arena);
    LNV_CHECK_EQ_INT(plan.group_count, 5u);
    LNV_CHECK_EQ_INT(pp.pass[outer].group, 4u);

    /* Each reads the one before: nothing can be put together. */
    pp_reset();
    for (i = 0u; i < 5u; ++i) {
        uint32_t back = pp_add(120u, 40u, PP_RGBA), blurred = pp_add(130u, 50u, PP_RGBA);
        if (i > 0u) pp_read(back - 1u, back);
        pp_read(back, blurred);
        pp.pass[blurred].at_end = true;
    }
    plan = pp_plan(&arena);
    LNV_CHECK_EQ_INT(plan.group_count, 10u);
    lnv_arena_destroy(&arena);
}

static void test_plan_random(void)
{
    LnvArena arena;
    uint32_t round, i, k, saved = 0u, cut = 0u;
    lnv_arena_init(&arena, NULL, 0u, 0u);
    for (round = 0u; round < 3000u; ++round) {
        LnvR2dPlan_ plan;
        const uint32_t n = 1u + pp_rand(round % 50u == 0u ? 400u : 40u), large = pp_rand(4u) == 0u ? 3000u : 300u;
        pp_seed = round * 7919u + 17u;
        pp_reset();
        if (pp_rand(4u) == 0u) pp.max_dim = 512u + pp_rand(3000u);
        for (i = 0u; i < n; ++i) {
            const uint32_t w = 1u + pp_rand(large < pp.max_dim ? large : pp.max_dim), h = 1u + pp_rand(large < pp.max_dim ? large : pp.max_dim);
            const uint32_t p = pp_add(w, h, 1u + pp_rand(3u));
            if (pp.pass[p].tex_w > pp.max_dim) pp.pass[p].tex_w = pp.max_dim;
            if (pp.pass[p].tex_h > pp.max_dim) pp.pass[p].tex_h = pp.max_dim;
            pp.pass[p].clear = pp_rand(5u) == 0u ? 1u : 0u;
            pp.pass[p].alone = pp_rand(6u) == 0u;
            pp.pass[p].at_end = pp_rand(3u) == 0u;
            for (k = 0u; k < 3u && p > 0u; ++k) {
                if (pp_rand(3u) != 0u) pp_read(p - 1u - pp_rand(p < 8u ? p : 8u), p);
            }
        }
        plan = pp_plan(&arena);
        saved += n - plan.group_count;
        cut += plan.group_count < n && plan.bytes_apart > (4u << 20) ? 1u : 0u;
        lnv_arena_reset(&arena);
    }
    LNV_CHECK(saved > 3000u && cut > 100u);   /* it was not all alone */
    lnv_arena_destroy(&arena);
}

static void test_plan_oom(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    int32_t fail_at;
    LnvResult res = LNV_ERR_OUT_OF_MEMORY;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pp_reset();
    for (fail_at = 0; fail_at < 20 && res != LNV_OK; ++fail_at) {
        LnvArena arena;
        LnvR2dPlan_ plan;
        uint32_t i;
        LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_context_allocator(ctx)) == LNV_OK);
        lnv_tracking_allocator_fail_after(&tr, fail_at);
        pp.count = pp.reads = 0u;
        for (i = 0u; i < 12u; ++i) pp.pass[pp_card(50u, 50u, 5u)].at_end = true;
        lnv_arena_init(&arena, &tr.iface, 256u, 0u);
        res = lnv_r2d_plan_(&arena, pp.pass, pp.count, pp.read, pp.reads, pp.max_dim, &plan);
        LNV_CHECK(res == LNV_OK || res == LNV_ERR_OUT_OF_MEMORY);
        lnv_arena_destroy(&arena);
        lnv_tracking_allocator_destroy(&tr);
    }
    LNV_CHECK(res == LNV_OK && fail_at > 1);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(pass_plan) = {
    {"render2d.plan.cards", test_plan_cards},
    {"render2d.plan.nothing_to_share", test_plan_nothing_to_share},
    {"render2d.plan.levels", test_plan_levels},
    {"render2d.plan.random", test_plan_random},
    {"render2d.plan.oom", test_plan_oom},
};
LNV_TEST_SUITE_COUNT(pass_plan);
