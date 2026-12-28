/*
 * Lunivect Render2D tests - LnvParticles (T6-FX-08, RFC-0051 §2 & §5).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "styles_fixture.h"
#include "lunivect/render2d_particles.h"
#include "particles_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const int64_t NS_PER_SEC = 1000000000LL;

typedef struct PFailAlloc {
    LnvAllocator iface;
    const LnvAllocator *base;
    int fail_at;
    int calls;
    size_t live;
} PFailAlloc;

static void *pf_alloc(void *user, size_t size, size_t align)
{
    PFailAlloc *a = (PFailAlloc *)user;
    if (a->calls++ == a->fail_at) return NULL;
    void *p = a->base->alloc(a->base->user, size, align);
    if (p != NULL) a->live += size;
    return p;
}

static void *pf_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    PFailAlloc *a = (PFailAlloc *)user;
    if (a->calls++ == a->fail_at) return NULL;
    void *p = a->base->realloc(a->base->user, ptr, old_size, new_size, align);
    if (p != NULL) a->live = a->live - old_size + new_size;
    return p;
}

static void pf_free(void *user, void *ptr, size_t size, size_t align)
{
    PFailAlloc *a = (PFailAlloc *)user;
    if (ptr != NULL) a->live -= size;
    a->base->free(a->base->user, ptr, size, align);
}

static void p_make_ctx(LnvTrackingAllocator *tr, LnvContext **out)
{
    LnvContextDesc cd = lnv_context_desc_default();
    *out = NULL;
    lnv_tracking_allocator_init(tr, lnv_default_allocator());
    cd.allocator = &tr->iface;
    LNV_REQUIRE(lnv_context_create(&cd, out) == LNV_OK);
}

static void p_free_ctx(LnvContext *ctx, LnvTrackingAllocator *tr)
{
    LnvAllocStats st;
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(tr);
}

/* ---- 1. Deterministic single particle vs analytic parabola & drag at 30 / 60 / 120 Hz --------- */
static void test_particles_physics_analytic(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    const int rates[3] = {30, 60, 120};
    int ri;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;

    /* Parabola with gravity (drag = 0): x(1) = vx0, y(1) = vy0 + 0.5*g (semi-implicit Euler adds 0.5*g*step). */
    for (ri = 0; ri < 3; ++ri) {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticles *p = NULL;
        int hz = rates[ri];
        int64_t step_ns = NS_PER_SEC / hz;
        int k;
        float expected_x = 120.0f;
        float expected_y = -60.0f + 0.5f * 200.0f;
        s.life_min = s.life_max = 5.0f;
        s.speed_min = s.speed_max = hypotf(120.0f, -60.0f);
        s.angle = atan2f(-60.0f, 120.0f);
        s.spread = 0.0f;
        s.gravity = lnv_vec2(0.0f, 200.0f);
        s.drag = 0.0f;
        LNV_REQUIRE(lnv_particles_create(ctx, 4u, 7u, &s, &p) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 1u), 1u);
        for (k = 0; k < hz; ++k) lnv_particles_advance(p, step_ns);
        LNV_REQUIRE(lnv_particles_count(p) == 1u);
        LNV_CHECK(fabsf(p->items[0].x - expected_x) < 0.25f);
        /* 30 Hz sub-steps at 1/60s, so max semi-implicit Euler drift is 0.5*200/60 = 1.67 DIP. */
        LNV_CHECK(fabsf(p->items[0].y - expected_y) < 2.5f);
        LNV_CHECK(fabsf(p->items[0].vx - 120.0f) < 0.1f);
        LNV_CHECK(fabsf(p->items[0].vy - (-60.0f + 200.0f)) < 0.2f);
        lnv_particles_destroy(p);
    }

    /* Exponential drag (gravity = 0): after 1s, v(1) = v0 * (1 - drag) across 30 / 60 / 120 Hz. */
    for (ri = 0; ri < 3; ++ri) {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticles *p = NULL;
        int hz = rates[ri];
        int64_t step_ns = NS_PER_SEC / hz;
        int k;
        float drag = 0.6f;
        float v0 = 200.0f;
        /* Analytic distance under v(t) = v0 * (1 - drag)^t is v0 * (-drag) / ln(1 - drag). */
        float analytic_x = v0 * (-drag) / logf(1.0f - drag);
        s.life_min = s.life_max = 5.0f;
        s.speed_min = s.speed_max = v0;
        s.angle = 0.0f;
        s.spread = 0.0f;
        s.drag = drag;
        LNV_REQUIRE(lnv_particles_create(ctx, 4u, 9u, &s, &p) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 1u), 1u);
        for (k = 0; k < hz; ++k) lnv_particles_advance(p, step_ns);
        LNV_REQUIRE(lnv_particles_count(p) == 1u);
        LNV_CHECK(fabsf(p->items[0].vx - v0 * (1.0f - drag)) < 0.15f);
        LNV_CHECK(fabsf(p->items[0].x - analytic_x) < 2.5f);
        lnv_particles_destroy(p);
    }

    /* dt <= 0 is a no-op; dt > 60s clamps to 60s; distance > 1e6 DIP kills immediately. */
    {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticles *p = NULL;
        s.life_min = s.life_max = 100.0f;
        s.speed_min = s.speed_max = 10.0f;
        s.angle = 0.0f;
        s.spread = 0.0f;
        LNV_REQUIRE(lnv_particles_create(ctx, 4u, 11u, &s, &p) == LNV_OK);
        lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 1u);
        lnv_particles_advance(p, 0);
        lnv_particles_advance(p, -NS_PER_SEC);
        LNV_CHECK(p->items[0].x == 0.0f);
        /* Advance 120s -> clamps to 60s, so x == 600 (not 1200) and particle still lives (age 60 < 100). */
        lnv_particles_advance(p, 120LL * NS_PER_SEC);
        LNV_REQUIRE(lnv_particles_count(p) == 1u);
        LNV_CHECK(fabsf(p->items[0].x - 600.0f) < 1.0f);
        LNV_CHECK(fabsf(p->items[0].age - 60.0f) < 0.05f);
        /* Exceeding 1e6 DIP kills immediately. */
        lnv_particles_clear(p);
        s.speed_min = s.speed_max = 1e6f;
        LNV_REQUIRE(lnv_particles_set_style(p, &s) == LNV_OK);
        lnv_particles_burst(p, lnv_vec2(999900.0f, 0.0f), 1u);
        lnv_particles_advance(p, NS_PER_SEC / 60);
        LNV_CHECK_EQ_U64(lnv_particles_count(p), 0u);
        lnv_particles_destroy(p);
    }

    p_free_ctx(ctx, &tr);
}

/* ---- 2. Birth distributions over 10,000 samples (rect, ellipse, edge, speed, angle/spread) ---- */
static void test_particles_birth_distributions(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    const uint32_t N = 10000u;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;

    /* Rect interior + speed + angle/spread. */
    {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticles *p = NULL;
        double sx = 0.0, sy = 0.0, ssp = 0.0, sang = 0.0;
        uint32_t i;
        s.area = lnv_rect(10.0f, 20.0f, 100.0f, 50.0f);
        s.speed_min = 50.0f;
        s.speed_max = 150.0f;
        s.angle = 0.5f;
        s.spread = 1.0f;
        LNV_REQUIRE(lnv_particles_create(ctx, N, 12345u, &s, &p) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), N), N);
        for (i = 0u; i < N; ++i) {
            const LnvParticleItem_ *it = &p->items[i];
            float sp = hypotf(it->vx, it->vy);
            float ang = atan2f(it->vy, it->vx);
            LNV_CHECK(it->x >= 10.0f && it->x <= 110.0f);
            LNV_CHECK(it->y >= 20.0f && it->y <= 70.0f);
            LNV_CHECK(sp >= 49.9f && sp <= 150.1f);
            LNV_CHECK(ang >= 0.0f - 1e-4f && ang <= 1.0f + 1e-4f);
            sx += it->x;
            sy += it->y;
            ssp += sp;
            sang += ang;
        }
        LNV_CHECK(fabs(sx / N - 60.0) < 1.5);
        LNV_CHECK(fabs(sy / N - 45.0) < 1.0);
        LNV_CHECK(fabs(ssp / N - 100.0) < 1.5);
        LNV_CHECK(fabs(sang / N - 0.5) < 0.02);
        lnv_particles_destroy(p);
    }

    /* Rect edge: every point lies on perimeter. */
    {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticles *p = NULL;
        uint32_t i, top = 0u, bot = 0u, left = 0u, right = 0u;
        s.area = lnv_rect(0.0f, 0.0f, 80.0f, 40.0f);
        s.edge = true;
        LNV_REQUIRE(lnv_particles_create(ctx, N, 222u, &s, &p) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), N), N);
        for (i = 0u; i < N; ++i) {
            float x = p->items[i].x, y = p->items[i].y;
            bool on_h = (fabsf(y) < 1e-3f || fabsf(y - 40.0f) < 1e-3f) && x >= -1e-3f && x <= 80.001f;
            bool on_v = (fabsf(x) < 1e-3f || fabsf(x - 80.0f) < 1e-3f) && y >= -1e-3f && y <= 40.001f;
            LNV_CHECK(on_h || on_v);
            if (fabsf(y) < 1e-3f) top++;
            else if (fabsf(y - 40.0f) < 1e-3f) bot++;
            else if (fabsf(x) < 1e-3f) left++;
            else right++;
        }
        /* Top/bottom are 80 DIP (each 1/3 of 240), left/right are 40 DIP (each 1/6 of 240). */
        LNV_CHECK(fabs((double)top / N - 1.0 / 3.0) < 0.025);
        LNV_CHECK(fabs((double)bot / N - 1.0 / 3.0) < 0.025);
        LNV_CHECK(fabs((double)left / N - 1.0 / 6.0) < 0.025);
        LNV_CHECK(fabs((double)right / N - 1.0 / 6.0) < 0.025);
        lnv_particles_destroy(p);
    }

    /* Ellipse interior: uniform area density (inner normalized r^2 < 0.5 gets ~50%, NOT ~70.7%!). */
    {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticles *p = NULL;
        uint32_t i, inner = 0u;
        s.area = lnv_rect(-100.0f, -50.0f, 200.0f, 100.0f);
        s.ellipse = true;
        LNV_REQUIRE(lnv_particles_create(ctx, N, 333u, &s, &p) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), N), N);
        for (i = 0u; i < N; ++i) {
            float nx = p->items[i].x / 100.0f;
            float ny = p->items[i].y / 50.0f;
            float r2 = nx * nx + ny * ny;
            LNV_CHECK(r2 <= 1.0001f);
            if (r2 < 0.5f) inner++;
        }
        LNV_CHECK(fabs((double)inner / N - 0.5) < 0.025);
        lnv_particles_destroy(p);
    }

    /* Ellipse edge: every point has nx^2 + ny^2 == 1. */
    {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticles *p = NULL;
        uint32_t i;
        s.area = lnv_rect(-60.0f, -30.0f, 120.0f, 60.0f);
        s.ellipse = true;
        s.edge = true;
        LNV_REQUIRE(lnv_particles_create(ctx, 2000u, 444u, &s, &p) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 2000u), 2000u);
        for (i = 0u; i < 2000u; ++i) {
            float nx = p->items[i].x / 60.0f;
            float ny = p->items[i].y / 30.0f;
            LNV_CHECK(fabsf(nx * nx + ny * ny - 1.0f) < 1e-3f);
        }
        lnv_particles_destroy(p);
    }

    /* Determinism & seed == 0 produces valid non-degenerate random numbers. */
    {
        LnvParticleStyle s = lnv_particle_style_confetti();
        LnvParticles *a = NULL, *b = NULL;
        LNV_REQUIRE(lnv_particles_create(ctx, 64u, 0u, &s, &a) == LNV_OK);
        LNV_REQUIRE(lnv_particles_create(ctx, 64u, 0u, &s, &b) == LNV_OK);
        lnv_particles_burst(a, lnv_vec2(10.0f, 20.0f), 32u);
        lnv_particles_burst(b, lnv_vec2(10.0f, 20.0f), 32u);
        lnv_particles_advance(a, NS_PER_SEC / 3);
        lnv_particles_advance(b, NS_PER_SEC / 3);
        LNV_CHECK_EQ_U64(a->count, b->count);
        LNV_CHECK(a->count > 0u);
        LNV_CHECK(memcmp(a->items, b->items, (size_t)a->count * sizeof(LnvParticleItem_)) == 0);
        LNV_CHECK(a->items[0].x != a->items[1].x || a->items[0].y != a->items[1].y);
        lnv_particles_destroy(a);
        lnv_particles_destroy(b);
    }

    p_free_ctx(ctx, &tr);
}

/* ---- 3. Birth-order preservation over 1,000 random steps vs slow oracle ----------------------- */
typedef struct OracleItem {
    uint32_t id;
    float age;
    float life;
} OracleItem;

static uint32_t test_lcg(uint32_t *st)
{
    *st = *st * 1664525u + 1013904223u;
    return *st;
}

static void test_particles_birth_order(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvParticleStyle s = lnv_particle_style_default();
    LnvParticles *p = NULL;
    OracleItem oracle[128];
    uint32_t ocount = 0u, next_id = 1u, rng = 0x13579BDFu;
    int step;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;

    s.speed_min = s.speed_max = 0.0f;
    s.color_count = 1u;
    LNV_REQUIRE(lnv_particles_create(ctx, 128u, 77u, &s, &p) == LNV_OK);

    for (step = 0; step < 1000; ++step) {
        uint32_t add = test_lcg(&rng) % 5u;
        uint32_t i, w;
        for (i = 0u; i < add; ++i) {
            float life = 0.05f + (float)(test_lcg(&rng) % 40u) * 0.025f;
            uint32_t id = next_id++;
            s.life_min = s.life_max = life;
            s.colors[0] = lnv_color8((uint8_t)(id & 255u), (uint8_t)((id >> 8) & 255u),
                                     (uint8_t)((id >> 16) & 255u), 255u);
            LNV_REQUIRE(lnv_particles_set_style(p, &s) == LNV_OK);
            if (lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 1u) == 1u) {
                LNV_REQUIRE(ocount < 128u);
                oracle[ocount].id = id;
                oracle[ocount].age = 0.0f;
                oracle[ocount].life = life;
                ocount++;
            } else {
                LNV_CHECK_EQ_U64(ocount, 128u);
            }
        }
        /* Step by 1/60s (1 exact sub-step). */
        lnv_particles_advance(p, NS_PER_SEC / 60);
        w = 0u;
        for (i = 0u; i < ocount; ++i) {
            oracle[i].age += (float)((double)(NS_PER_SEC / 60) * 1e-9);
            if (oracle[i].age < oracle[i].life) {
                oracle[w++] = oracle[i];
            }
        }
        ocount = w;
        LNV_REQUIRE(lnv_particles_count(p) == ocount);
        for (i = 0u; i < ocount; ++i) {
            LnvColor8 c = p->items[i].color;
            uint32_t got = (uint32_t)c.r | ((uint32_t)c.g << 8) | ((uint32_t)c.b << 16);
            LNV_CHECK_EQ_U64(got, oracle[i].id);
        }
    }

    lnv_particles_destroy(p);
    p_free_ctx(ctx, &tr);
}

/* ---- 4. Forces (push, attract, swirl, radius cutoff), kick, turbulence ------------------------ */
static void test_particles_forces_and_turbulence(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvParticleStyle s = lnv_particle_style_default();
    LnvParticles *p = NULL;
    LnvParticleForce f;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;

    s.life_min = s.life_max = 10.0f;
    s.speed_min = s.speed_max = 0.0f;
    LNV_REQUIRE(lnv_particles_create(ctx, 8u, 1u, &s, &p) == LNV_OK);

    /* Repel inside radius, zero beyond radius. */
    f.at = lnv_vec2(0.0f, 0.0f);
    f.radius = 100.0f;
    f.push = 400.0f;
    f.swirl = 200.0f;
    LNV_REQUIRE(lnv_particles_set_forces(p, &f, 1u) == LNV_OK);
    lnv_particles_burst(p, lnv_vec2(50.0f, 0.0f), 1u);   /* half radius -> falloff 0.5 */
    lnv_particles_burst(p, lnv_vec2(150.0f, 0.0f), 1u);  /* beyond radius -> 0 */
    lnv_particles_advance(p, NS_PER_SEC / 60);
    LNV_REQUIRE(p->count == 2u);
    LNV_CHECK(p->items[0].vx > 2.5f);   /* push +X */
    LNV_CHECK(p->items[0].vy > 1.2f);   /* swirl +Y */
    LNV_CHECK(p->items[1].vx == 0.0f && p->items[1].vy == 0.0f);

    /* Attract (push < 0). */
    f.push = -400.0f;
    f.swirl = 0.0f;
    LNV_REQUIRE(lnv_particles_set_forces(p, &f, 1u) == LNV_OK);
    lnv_particles_clear(p);
    lnv_particles_burst(p, lnv_vec2(50.0f, 0.0f), 1u);
    lnv_particles_advance(p, NS_PER_SEC / 60);
    LNV_CHECK(p->items[0].vx < -2.5f);

    /* Kick pushes away from `from`. */
    LNV_REQUIRE(lnv_particles_set_forces(p, NULL, 0u) == LNV_OK);
    lnv_particles_clear(p);
    lnv_particles_burst(p, lnv_vec2(30.0f, 40.0f), 1u);
    lnv_particles_kick(p, lnv_vec2(0.0f, 0.0f), 100.0f);
    LNV_CHECK(fabsf(p->items[0].vx - 60.0f) < 1e-3f);
    LNV_CHECK(fabsf(p->items[0].vy - 80.0f) < 1e-3f);
    lnv_particles_destroy(p);

    /* Turbulence: deterministic for same seed, differs across seeds, non-zero acceleration. */
    {
        LnvParticles *p1 = NULL, *p2 = NULL, *p3 = NULL;
        s = lnv_particle_style_default();
        s.speed_min = s.speed_max = 0.0f;
        s.turbulence = 120.0f;
        s.turbulence_size = 64.0f;
        s.life_min = s.life_max = 5.0f;
        LNV_REQUIRE(lnv_particles_create(ctx, 4u, 42u, &s, &p1) == LNV_OK);
        LNV_REQUIRE(lnv_particles_create(ctx, 4u, 42u, &s, &p2) == LNV_OK);
        LNV_REQUIRE(lnv_particles_create(ctx, 4u, 99u, &s, &p3) == LNV_OK);
        lnv_particles_burst(p1, lnv_vec2(25.0f, 35.0f), 1u);
        lnv_particles_burst(p2, lnv_vec2(25.0f, 35.0f), 1u);
        lnv_particles_burst(p3, lnv_vec2(25.0f, 35.0f), 1u);
        lnv_particles_advance(p1, NS_PER_SEC / 2);
        lnv_particles_advance(p2, NS_PER_SEC / 2);
        lnv_particles_advance(p3, NS_PER_SEC / 2);
        LNV_CHECK(p1->items[0].x == p2->items[0].x && p1->items[0].y == p2->items[0].y);
        LNV_CHECK(hypotf(p1->items[0].x - 25.0f, p1->items[0].y - 35.0f) > 0.5f);
        LNV_CHECK(p1->items[0].x != p3->items[0].x || p1->items[0].y != p3->items[0].y);
        lnv_particles_destroy(p1);
        lnv_particles_destroy(p2);
        lnv_particles_destroy(p3);
    }

    p_free_ctx(ctx, &tr);
}

/* ---- 5. Validation, capacity = 1, OOM, presets, at_rest, rate emission ------------------------ */
static void test_particles_validation_and_oom(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvParticleStyle s = lnv_particle_style_default();
    LnvParticles *p = NULL;
    float nan_v = strtof("NAN", NULL);
    float inf_v = strtof("INF", NULL);
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;

    /* Bad create args. */
    LNV_CHECK(lnv_particles_create(NULL, 10u, 1u, &s, &p) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_particles_create(ctx, 0u, 1u, &s, &p) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_particles_create(ctx, LNV_PARTICLES_MAX + 1u, 1u, &s, &p) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_particles_create(ctx, 10u, 1u, NULL, &p) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_particles_create(ctx, 10u, 1u, &s, NULL) == LNV_ERR_INVALID_ARGUMENT);

    /* Capacity = 1, bad set_style leaves state unchanged. */
    LNV_REQUIRE(lnv_particles_create(ctx, 1u, 1u, &s, &p) == LNV_OK);
    LNV_CHECK(lnv_particles_at_rest(p));
    LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 5u), 1u);
    LNV_CHECK(!lnv_particles_at_rest(p));
    LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 5u), 0u);

    {
        LnvParticleStyle bad = s;
        bad.size = 0u;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.rate = -1.0f;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.rate = nan_v;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.life_min = 0.0f;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.life_min = 2.0f; bad.life_max = 1.0f;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.drag = 1.5f;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.turbulence_size = 0.0f;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.fade_in = -0.1f;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.color_count = 0u;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.color_count = LNV_PARTICLE_MAX_COLORS + 1u;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.look = 99u;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.look = LNV_PARTICLE_IMAGE; bad.image.id = 0u;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.blend = LNV_CANVAS_BLEND_OVERLAY;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        bad = s; bad.gravity.x = inf_v;
        LNV_CHECK(lnv_particles_set_style(p, &bad) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(lnv_particles_style(p)->size_min == 4.0f);
    }

    /* Bad forces leave forces unchanged. */
    {
        LnvParticleForce ok = {{10.0f, 10.0f}, 50.0f, 100.0f, 0.0f};
        LnvParticleForce bad = {{10.0f, 10.0f}, 0.0f, 100.0f, 0.0f};
        LNV_CHECK(lnv_particles_set_forces(p, &ok, 1u) == LNV_OK);
        LNV_CHECK(lnv_particles_set_forces(p, &bad, 1u) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(lnv_particles_set_forces(p, &ok, LNV_PARTICLE_MAX_FORCES + 1u) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(p->force_count, 1u);
    }

    /* Rate emission & set_emitting(false) -> at_rest after particles expire. */
    {
        LnvParticleStyle snow = lnv_particle_style_snow();
        LnvParticles *ps = NULL;
        LNV_REQUIRE(lnv_particles_create(ctx, 256u, 5u, &snow, &ps) == LNV_OK);
        LNV_CHECK(!lnv_particles_at_rest(ps));
        lnv_particles_advance(ps, 2LL * NS_PER_SEC);
        LNV_CHECK(lnv_particles_count(ps) > 50u);
        lnv_particles_set_emitting(ps, false);
        LNV_CHECK(!lnv_particles_at_rest(ps));
        lnv_particles_advance(ps, 12LL * NS_PER_SEC);
        LNV_CHECK_EQ_U64(lnv_particles_count(ps), 0u);
        LNV_CHECK(lnv_particles_at_rest(ps));
        lnv_particles_destroy(ps);
    }

    /* All 4 presets validate and spawn particles. */
    {
        LnvParticleStyle presets[4];
        int k;
        presets[0] = lnv_particle_style_confetti();
        presets[1] = lnv_particle_style_snow();
        presets[2] = lnv_particle_style_sparks();
        presets[3] = lnv_particle_style_dust();
        for (k = 0; k < 4; ++k) {
            LnvParticles *pp = NULL;
            LNV_REQUIRE(lnv_particles_create(ctx, 64u, (uint64_t)(k + 1), &presets[k], &pp) == LNV_OK);
            lnv_particles_burst(pp, lnv_vec2(0.0f, 0.0f), 16u);
            lnv_particles_advance(pp, NS_PER_SEC / 10);
            LNV_CHECK(lnv_particles_count(pp) > 0u);
            lnv_particles_destroy(pp);
        }
    }

    lnv_particles_destroy(p);
    p_free_ctx(ctx, &tr);

    /* OOM on every allocation in create: clean failure, zero leaks. */
    {
        int fail_idx;
        for (fail_idx = 0; fail_idx < 4; ++fail_idx) {
            PFailAlloc fa;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *fctx = NULL;
            LnvParticles *fp = NULL;
            memset(&fa, 0, sizeof(fa));
            fa.base = lnv_default_allocator();
            fa.iface.size = (uint32_t)sizeof(LnvAllocator);
            fa.iface.alloc = pf_alloc;
            fa.iface.realloc = pf_realloc;
            fa.iface.free = pf_free;
            fa.iface.user = &fa;
            fa.fail_at = 1000;
            cd.allocator = &fa.iface;
            LNV_REQUIRE(lnv_context_create(&cd, &fctx) == LNV_OK);
            fa.calls = 0;
            fa.fail_at = fail_idx;
            {
                LnvResult r = lnv_particles_create(fctx, 64u, 1u, &s, &fp);
                if (r == LNV_OK) {
                    lnv_particles_destroy(fp);
                    lnv_context_destroy(fctx);
                    LNV_CHECK_EQ_U64(fa.live, 0u);
                    break;
                }
                LNV_CHECK(r == LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(fp == NULL);
            }
            lnv_context_destroy(fctx);
            LNV_CHECK_EQ_U64(fa.live, 0u);
        }
    }
}

LNV_TEST_SUITE(render2d_particles) = {
    {"render2d.particles.physics_analytic", test_particles_physics_analytic},
    {"render2d.particles.birth_distributions", test_particles_birth_distributions},
    {"render2d.particles.birth_order", test_particles_birth_order},
    {"render2d.particles.forces_and_turbulence", test_particles_forces_and_turbulence},
    {"render2d.particles.validation_and_oom", test_particles_validation_and_oom},
};
LNV_TEST_SUITE_COUNT(render2d_particles);

/* ---- 6. GPU rendering: DISC, SOFT, RECT+tumble, STREAK, IMAGE, cull, 4096 batch --------------- */
typedef struct PDrawCtx {
    const LnvParticles *p;
    LnvVec2 origin;
    bool clip;
    LnvRect clip_rect;
} PDrawCtx;

static void draw_p_cb(LnvCanvas *c, void *user)
{
    const PDrawCtx *d = (const PDrawCtx *)user;
    if (d->clip) lnv_canvas_push_clip_rect(c, d->clip_rect);
    lnv_particles_draw(d->p, c, d->origin);
    if (d->clip) lnv_canvas_pop(c);
}

static void run_particles_looks_and_batch(LnvGpuBackend backend)
{
    SfFx fx;
    LnvParticleStyle s;
    LnvParticles *p = NULL;
    PDrawCtx d;

    if (!sf_init(&fx, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&d, 0, sizeof(d));
    d.origin = lnv_vec2(0.0f, 0.0f);

    /* DISC + origin + fade_in/fade_out overlap min + colors_over_life. */
    s = lnv_particle_style_default();
    s.speed_min = s.speed_max = 0.0f;
    s.size_min = s.size_max = 20.0f;
    s.life_min = s.life_max = 1.0f;
    s.colors[0] = lnv_color8(255u, 0u, 0u, 255u);
    s.colors[1] = lnv_color8(0u, 0u, 255u, 255u);
    s.color_count = 2u;
    s.colors_over_life = true;
    LNV_REQUIRE(lnv_particles_create(fx.ctx, 4u, 1u, &s, &p) == LNV_OK);
    lnv_particles_burst(p, lnv_vec2(30.0f, 30.0f), 1u);
    lnv_particles_advance(p, NS_PER_SEC / 2); /* u = 0.5 -> ~purple (128, 0, 128) */
    d.p = p;
    d.origin = lnv_vec2(50.0f, 30.0f); /* drawn at (80, 60) */
    LNV_CHECK_OK(sf_render(&fx, 1.0f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
    sf_read(&fx);
    LNV_CHECK(abs((int)sf_at(&fx, 80, 60)[0] - 128) < 10);
    LNV_CHECK(sf_at(&fx, 80, 60)[1] < 5u);
    LNV_CHECK(abs((int)sf_at(&fx, 80, 60)[2] - 128) < 10);
    LNV_CHECK(sf_at(&fx, 30, 30)[0] < 5u); /* origin really shifted it */
    lnv_particles_destroy(p);

    /* SOFT: bright smooth center (no hollow cutout!), fades radially toward edge. */
    s = lnv_particle_style_default();
    s.look = LNV_PARTICLE_SOFT;
    s.speed_min = s.speed_max = 0.0f;
    s.size_min = s.size_max = 28.0f;
    s.colors[0] = lnv_color8(255u, 255u, 255u, 255u);
    LNV_REQUIRE(lnv_particles_create(fx.ctx, 4u, 1u, &s, &p) == LNV_OK);
    lnv_particles_burst(p, lnv_vec2(80.0f, 60.0f), 1u);
    d.p = p;
    d.origin = lnv_vec2(0.0f, 0.0f);
    LNV_CHECK_OK(sf_render(&fx, 1.0f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
    sf_read(&fx);
    LNV_CHECK(sf_at(&fx, 80, 60)[0] > 180u); /* solid bright center */
    LNV_CHECK(sf_at(&fx, 90, 60)[0] > 20u && sf_at(&fx, 90, 60)[0] < sf_at(&fx, 80, 60)[0]); /* soft falloff */
    LNV_CHECK(sf_at(&fx, 115, 60)[0] < 5u); /* gone outside blur extent */
    lnv_particles_destroy(p);

    /* RECT + tumble: full width at t=0, vanishes at t=0.5 (phase=PI/2), back at t=1.0 (phase=PI). */
    s = lnv_particle_style_default();
    s.look = LNV_PARTICLE_RECT;
    s.speed_min = s.speed_max = 0.0f;
    s.size_min = s.size_max = 24.0f;
    s.aspect = 0.5f;
    s.life_min = s.life_max = 5.0f;
    s.tumble_min = s.tumble_max = 3.14159265358979323846f;
    s.colors[0] = lnv_color8(0u, 255u, 0u, 255u);
    LNV_REQUIRE(lnv_particles_create(fx.ctx, 4u, 1u, &s, &p) == LNV_OK);
    lnv_particles_burst(p, lnv_vec2(80.0f, 60.0f), 1u);
    d.p = p;
    LNV_CHECK_OK(sf_render(&fx, 1.0f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
    sf_read(&fx);
    LNV_CHECK(sf_at(&fx, 88, 60)[1] > 240u); /* wide at phase 0 */
    lnv_particles_advance(p, NS_PER_SEC / 2); /* phase = PI/2 -> width ~ 0 */
    LNV_CHECK_OK(sf_render(&fx, 1.0f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
    sf_read(&fx);
    LNV_CHECK(sf_at(&fx, 88, 60)[1] < 10u);
    LNV_CHECK(sf_at(&fx, 80, 60)[1] < 20u);
    lnv_particles_advance(p, NS_PER_SEC / 2); /* phase = PI -> full width again */
    LNV_CHECK_OK(sf_render(&fx, 1.0f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
    sf_read(&fx);
    LNV_CHECK(sf_at(&fx, 88, 60)[1] > 240u);
    lnv_particles_destroy(p);

    /* STREAK: line behind moving particle. */
    s = lnv_particle_style_default();
    s.look = LNV_PARTICLE_STREAK;
    s.speed_min = s.speed_max = 200.0f;
    s.angle = 0.0f;
    s.spread = 0.0f;
    s.size_min = s.size_max = 6.0f;
    s.streak = 0.1f; /* 20 DIP tail behind tip */
    s.life_min = s.life_max = 5.0f;
    s.colors[0] = lnv_color8(255u, 200u, 0u, 255u);
    LNV_REQUIRE(lnv_particles_create(fx.ctx, 4u, 1u, &s, &p) == LNV_OK);
    lnv_particles_burst(p, lnv_vec2(40.0f, 60.0f), 1u);
    lnv_particles_advance(p, NS_PER_SEC / 5); /* now at x = 80, tail at x = 60 */
    d.p = p;
    LNV_CHECK_OK(sf_render(&fx, 1.0f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
    sf_read(&fx);
    LNV_CHECK(sf_at(&fx, 70, 60)[0] > 230u); /* middle of streak lit */
    LNV_CHECK(sf_at(&fx, 45, 60)[0] < 10u);  /* well behind tail is dark */
    LNV_CHECK(sf_at(&fx, 95, 60)[0] < 10u);  /* ahead of tip is dark */
    lnv_particles_destroy(p);

    /* IMAGE: tinted texture. */
    {
        uint8_t white4x4[4 * 4 * 4];
        LnvRender2DImageDesc idesc = lnv_render2d_image_desc_default();
        LnvRender2DImage img = {0u};
        memset(white4x4, 255, sizeof(white4x4));
        idesc.width = 4u;
        idesc.height = 4u;
        idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
        idesc.pixels = white4x4;
        idesc.row_pitch = 16u;
        LNV_REQUIRE(lnv_render2d_image_create(fx.r2d, &idesc, &img) == LNV_OK);
        s = lnv_particle_style_default();
        s.look = LNV_PARTICLE_IMAGE;
        s.image = img;
        s.speed_min = s.speed_max = 0.0f;
        s.size_min = s.size_max = 20.0f;
        s.colors[0] = lnv_color8(40u, 180u, 240u, 255u);
        LNV_REQUIRE(lnv_particles_create(fx.ctx, 4u, 1u, &s, &p) == LNV_OK);
        lnv_particles_burst(p, lnv_vec2(80.0f, 60.0f), 1u);
        d.p = p;
        LNV_CHECK_OK(sf_render(&fx, 1.0f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
        sf_read(&fx);
        LNV_CHECK(abs((int)sf_at(&fx, 80, 60)[0] - 40) < 6);
        LNV_CHECK(abs((int)sf_at(&fx, 80, 60)[1] - 180) < 6);
        LNV_CHECK(abs((int)sf_at(&fx, 80, 60)[2] - 240) < 6);
        lnv_particles_destroy(p);
        lnv_render2d_image_destroy(fx.r2d, img);
    }

    /* Scissor culling: particles outside clip record 0 instances. */
    {
        LnvRender2DTarget t;
        LnvCanvas *c = NULL;
        LnvRender2DStats st = lnv_render2d_stats_init();
        s = lnv_particle_style_default();
        s.speed_min = s.speed_max = 0.0f;
        s.size_min = s.size_max = 6.0f;
        LNV_REQUIRE(lnv_particles_create(fx.ctx, 64u, 1u, &s, &p) == LNV_OK);
        lnv_particles_burst(p, lnv_vec2(120.0f, 60.0f), 64u);
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = fx.rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = lnv_color8(0u, 0u, 0u, 255u);
        t.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_gpu_begin_frame(fx.dev, NULL));
        LNV_REQUIRE(lnv_render2d_begin(fx.r2d, &t, &c) == LNV_OK);
        lnv_canvas_push_clip_rect(c, lnv_rect(0.0f, 0.0f, 40.0f, 40.0f));
        lnv_particles_draw(p, c, lnv_vec2(0.0f, 0.0f));
        lnv_canvas_pop(c);
        LNV_CHECK_OK(lnv_render2d_end(fx.r2d, c, NULL));
        lnv_render2d_stats(fx.r2d, &st);
        LNV_CHECK_OK(lnv_gpu_end_frame(fx.dev));
        LNV_CHECK_EQ_U64(st.instances, 0u);
        lnv_particles_destroy(p);
    }

    /* 4,096 DISC particles batch into <= 4 draw calls (batches). */
    {
        LnvRender2DTarget t;
        LnvCanvas *c = NULL;
        LnvRender2DStats st = lnv_render2d_stats_init();
        s = lnv_particle_style_default();
        s.area = lnv_rect(10.0f, 10.0f, 140.0f, 100.0f);
        s.size_min = s.size_max = 4.0f;
        LNV_REQUIRE(lnv_particles_create(fx.ctx, 4096u, 1u, &s, &p) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 4096u), 4096u);
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = fx.rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = lnv_color8(0u, 0u, 0u, 255u);
        t.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_gpu_begin_frame(fx.dev, NULL));
        LNV_REQUIRE(lnv_render2d_begin(fx.r2d, &t, &c) == LNV_OK);
        lnv_particles_draw(p, c, lnv_vec2(0.0f, 0.0f));
        LNV_CHECK_OK(lnv_render2d_end(fx.r2d, c, NULL));
        lnv_render2d_stats(fx.r2d, &st);
        LNV_CHECK_OK(lnv_gpu_end_frame(fx.dev));
        LNV_CHECK_EQ_U64(st.instances, 4096u);
        LNV_CHECK(st.batches >= 1u && st.batches <= 4u);
        lnv_particles_destroy(p);
    }

    sf_destroy(&fx);
}

#define DEFINE_PARTICLES_GPU_SUITE(name, backend_enum)                                  \
    static void r2d_p_##name##_looks(void) { run_particles_looks_and_batch(backend_enum); } \
    LNV_TEST_SUITE(render2d_particles_##name) = {                                       \
        {"render2d." #name ".particles_looks_and_batch", r2d_p_##name##_looks},         \
    };                                                                                  \
    LNV_TEST_SUITE_COUNT(render2d_particles_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_PARTICLES_GPU_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_PARTICLES_GPU_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_PARTICLES_GPU_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_PARTICLES_GPU_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_PARTICLES_GPU_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
