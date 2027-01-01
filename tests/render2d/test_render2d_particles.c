/*
 * Lunivect Render2D tests - LnvParticles (T6-FX-08, RFC-0051 §2 & §5).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "styles_fixture.h"
#include "lunivect/render2d_particles.h"
#if defined(LNV_HAS_TEXT)
#  include "lunivect/render2d_text.h"
#  include "test_synth_font.h"
#  include "test_color_fonts.h"
#endif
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

/* ---- 6. Homes: spring convergence (< 2%), morphing (more/fewer/equal), at_rest bit-exact ---- */
static void test_particles_homes_spring_and_morph(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvParticleStyle s = lnv_particle_style_default();
    LnvParticles *p = NULL;
    LnvParticleHome h5[5], h12[12], h4[4];
    uint32_t i;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;

    for (i = 0u; i < 5u; ++i) {
        h5[i].at = lnv_vec2(10.0f + (float)i * 20.0f, 30.0f);
        h5[i].color = lnv_color8(255u, (uint8_t)(i * 40u), 0u, 255u);
    }
    for (i = 0u; i < 12u; ++i) {
        h12[i].at = lnv_vec2(5.0f + (float)i * 10.0f, 90.0f);
        h12[i].color = lnv_color8(0u, 120u, (uint8_t)(20u * i), 255u);
    }
    for (i = 0u; i < 4u; ++i) {
        h4[i].at = lnv_vec2(40.0f + (float)i * 15.0f, 10.0f);
        h4[i].color = lnv_color8(100u, 255u, 100u, 255u);
    }

    s.home_time = 0.5f;
    s.rate = 50.0f; /* ignored when has_homes */
    LNV_REQUIRE(lnv_particles_create(ctx, 16u, 1u, &s, &p) == LNV_OK);

    /* Exceeding capacity -> LNV_ERR_LIMIT_EXCEEDED. */
    {
        LnvParticleHome big[17];
        memset(big, 0, sizeof(big));
        LNV_CHECK_EQ_INT(lnv_particles_set_homes(p, big, 17u), LNV_ERR_LIMIT_EXCEEDED);
    }
    /* Non-finite home rejected. */
    {
        LnvParticleHome bad = {{strtof("NAN", NULL), 0.0f}, {255u, 255u, 255u, 255u}};
        LNV_CHECK_EQ_INT(lnv_particles_set_homes(p, &bad, 1u), LNV_ERR_INVALID_ARGUMENT);
    }

    /* Empty pool -> particles appear directly at homes, at_rest == true, burst returns 0. */
    LNV_REQUIRE(lnv_particles_set_homes(p, h5, 5u) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 5u);
    LNV_CHECK(lnv_particles_at_rest(p));
    LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 3u), 0u);
    for (i = 0u; i < 5u; ++i) {
        LNV_CHECK(p->items[i].x == h5[i].at.x && p->items[i].y == h5[i].at.y);
        LNV_CHECK(p->items[i].color.r == h5[i].color.r && p->items[i].color.g == h5[i].color.g);
    }

    /* Displace by 100 DIP -> after home_time (0.5s), remaining distance is < 2% (< 2 DIP). */
    for (i = 0u; i < 5u; ++i) {
        p->items[i].x += 100.0f;
        p->items[i].vx = 0.0f;
    }
    LNV_CHECK(!lnv_particles_at_rest(p));
    lnv_particles_advance(p, NS_PER_SEC / 2);
    for (i = 0u; i < 5u; ++i) {
        float rem = hypotf(p->items[i].x - h5[i].at.x, p->items[i].y - h5[i].at.y);
        LNV_CHECK(rem < 2.0f);
    }

    /* Advance further -> settles to at_rest == true, and +1s leaves state bit-identical! */
    lnv_particles_advance(p, 3LL * NS_PER_SEC);
    LNV_CHECK(lnv_particles_at_rest(p));
    {
        LnvParticleItem_ snap[5];
        memcpy(snap, p->items, sizeof(snap));
        lnv_particles_advance(p, NS_PER_SEC);
        LNV_CHECK(lnv_particles_at_rest(p));
        LNV_CHECK(memcmp(snap, p->items, sizeof(snap)) == 0);
    }

    /* Active force pushing a home particle -> at_rest == false. */
    {
        LnvParticleForce f = {{10.0f, 30.0f}, 30.0f, 200.0f, 0.0f};
        LNV_CHECK_OK(lnv_particles_set_forces(p, &f, 1u));
        LNV_CHECK(!lnv_particles_at_rest(p));
        LNV_CHECK_OK(lnv_particles_set_forces(p, NULL, 0u));
        LNV_CHECK(lnv_particles_at_rest(p));
    }

    /* home_time == 0 lets particles fly freely after kick; restoring home_time pulls them back! */
    s.home_time = 0.0f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &s));
    lnv_particles_kick(p, lnv_vec2(0.0f, 0.0f), 100.0f);
    lnv_particles_advance(p, NS_PER_SEC / 2);
    LNV_CHECK(hypotf(p->items[0].x - h5[0].at.x, p->items[0].y - h5[0].at.y) > 20.0f);
    s.home_time = 0.4f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &s));
    lnv_particles_advance(p, 3LL * NS_PER_SEC);
    LNV_CHECK(lnv_particles_at_rest(p));

    /* Morph 5 -> 12 (more homes): count == 12, extra k starts at k % 5 position. */
    LNV_REQUIRE(lnv_particles_set_homes(p, h12, 12u) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 12u);
    for (i = 5u; i < 12u; ++i) {
        LNV_CHECK(p->items[i].x == h5[i % 5u].at.x && p->items[i].y == h5[i % 5u].at.y);
    }
    lnv_particles_advance(p, 3LL * NS_PER_SEC);
    LNV_CHECK(lnv_particles_at_rest(p));
    for (i = 0u; i < 12u; ++i) {
        LNV_CHECK(p->items[i].x == h12[i].at.x && p->items[i].y == h12[i].at.y);
    }

    /* Morph 12 -> 4 (fewer homes): count stays 12, k goes to k % 4. */
    LNV_REQUIRE(lnv_particles_set_homes(p, h4, 4u) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 12u);
    lnv_particles_advance(p, 3LL * NS_PER_SEC);
    LNV_CHECK(lnv_particles_at_rest(p));
    for (i = 0u; i < 12u; ++i) {
        LNV_CHECK(p->items[i].x == h4[i % 4u].at.x && p->items[i].y == h4[i % 4u].at.y);
    }

    /* count == 0 clears homes and restores normal pool. */
    LNV_REQUIRE(lnv_particles_set_homes(p, NULL, 0u) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 0u);
    LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 2u), 2u);

    lnv_particles_destroy(p);
    p_free_ctx(ctx, &tr);
}

/* Slow point-in-polygon oracle on a flattened path (ray casting in +X). */
static bool p_oracle_inside_flat(const LnvR2dFlatPath_ *flat, LnvFillRule rule, double px, double py)
{
    int32_t wn = 0;
    uint32_t ci, k;
    for (ci = 0u; ci < flat->contour_count; ++ci) {
        uint32_t first = flat->contours[ci].first;
        uint32_t cnt = flat->contours[ci].count;
        if (cnt < 2u) continue;
        for (k = 0u; k < cnt; ++k) {
            uint32_t i0 = first + k;
            uint32_t i1 = first + ((k + 1u == cnt) ? 0u : (k + 1u));
            double x0 = flat->points[i0][0], y0 = flat->points[i0][1];
            double x1 = flat->points[i1][0], y1 = flat->points[i1][1];
            if ((y0 <= py && y1 > py) || (y1 <= py && y0 > py)) {
                double ix = x0 + (py - y0) * (x1 - x0) / (y1 - y0);
                if (ix > px) {
                    wn += (y1 > y0) ? 1 : -1;
                }
            }
        }
    }
    return rule == LNV_FILL_EVEN_ODD ? ((wn & 1) != 0) : (wn != 0);
}

static void p_check_path_vs_oracle(const LnvPathData *path, LnvFillRule rule, float spacing)
{
    LnvParticleHome got[2048];
    uint32_t got_n = 0u, exp_n = 0u, i;
    LnvArena arena;
    LnvR2dFlatPath_ flat;
    LnvMat3 id = lnv_mat3_identity();
    double min_x = 1e30, min_y = 1e30, max_x = -1e30, max_y = -1e30;
    double s = spacing < 0.25f ? 0.25 : (double)spacing;
    int64_t r, c;

    LNV_REQUIRE(lnv_particle_homes_from_path(path, rule, spacing, lnv_color8(10u, 20u, 30u, 255u), got, 2048u, &got_n) == LNV_OK);
    lnv_arena_init(&arena, lnv_default_allocator(), 16384u, 0u);
    LNV_REQUIRE(lnv_r2d_path_flatten_(&arena, path, &id, 0.1, &flat) == LNV_OK);
    for (i = 0u; i < flat.point_count; ++i) {
        if (flat.points[i][0] < min_x) min_x = flat.points[i][0];
        if (flat.points[i][0] > max_x) max_x = flat.points[i][0];
        if (flat.points[i][1] < min_y) min_y = flat.points[i][1];
        if (flat.points[i][1] > max_y) max_y = flat.points[i][1];
    }
    if (flat.point_count > 0u) {
        for (r = 0; min_y + ((double)r + 0.5) * s < max_y; ++r) {
            double y = min_y + ((double)r + 0.5) * s;
            for (c = 0; min_x + ((double)c + 0.5) * s < max_x; ++c) {
                double x = min_x + ((double)c + 0.5) * s;
                if (p_oracle_inside_flat(&flat, rule, x, y)) {
                    LNV_REQUIRE(exp_n < got_n);
                    LNV_CHECK(fabsf(got[exp_n].at.x - (float)x) < 1e-3f);
                    LNV_CHECK(fabsf(got[exp_n].at.y - (float)y) < 1e-3f);
                    exp_n++;
                }
            }
        }
    }
    LNV_CHECK_EQ_U64(got_n, exp_n);
    lnv_arena_destroy(&arena);
}

/* ---- 7. homes_from_path: rect, hollow ring (NONZERO & EVEN_ODD), auto-widen, random paths --- */
static void test_particles_homes_from_path(void)
{
    /* Rectangle [10..50] x [20..40], spacing 5 -> 8 x 4 = 32 points. */
    {
        const LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        const LnvVec2 pts[4] = {{10.0f, 20.0f}, {50.0f, 20.0f}, {50.0f, 40.0f}, {10.0f, 40.0f}};
        LnvPathData pd = {verbs, 5u, pts, 4u};
        LnvParticleHome out[64];
        uint32_t n = 0u;
        p_check_path_vs_oracle(&pd, LNV_FILL_NONZERO, 5.0f);
        LNV_REQUIRE(lnv_particle_homes_from_path(&pd, LNV_FILL_NONZERO, 5.0f, lnv_color8(1u, 2u, 3u, 255u), out, 64u, &n) == LNV_OK);
        LNV_CHECK_EQ_U64(n, 32u);
        /* Auto-widening when max is small (max = 10 -> widens spacing, never fails, count <= 10 and > 0). */
        LNV_REQUIRE(lnv_particle_homes_from_path(&pd, LNV_FILL_NONZERO, 1.0f, lnv_color8(1u, 2u, 3u, 255u), out, 10u, &n) == LNV_OK);
        LNV_CHECK(n > 0u && n <= 10u);
        /* Non-finite point rejected. */
        {
            LnvVec2 bad_pts[4] = {{10.0f, 20.0f}, {strtof("NAN", NULL), 20.0f}, {50.0f, 40.0f}, {10.0f, 40.0f}};
            LnvPathData bad = {verbs, 5u, bad_pts, 4u};
            LNV_CHECK_EQ_INT(lnv_particle_homes_from_path(&bad, LNV_FILL_NONZERO, 5.0f, lnv_color8(1u, 2u, 3u, 255u), out, 64u, &n),
                             LNV_ERR_INVALID_ARGUMENT);
        }
    }

    /* Hollow ring: outer CW [0..40]^2 + inner CW [10..30]^2 (same winding -> EVEN_ODD has hole, NONZERO is solid!). */
    {
        const LnvPathVerb verbs[10] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
        };
        const LnvVec2 same_pts[8] = {
            {0.0f, 0.0f}, {40.0f, 0.0f}, {40.0f, 40.0f}, {0.0f, 40.0f},
            {10.0f, 10.0f}, {30.0f, 10.0f}, {30.0f, 30.0f}, {10.0f, 30.0f},
        };
        const LnvVec2 opp_pts[8] = {
            {0.0f, 0.0f}, {40.0f, 0.0f}, {40.0f, 40.0f}, {0.0f, 40.0f},
            {10.0f, 10.0f}, {10.0f, 30.0f}, {30.0f, 30.0f}, {30.0f, 10.0f},
        };
        LnvPathData same_pd = {verbs, 10u, same_pts, 8u};
        LnvPathData opp_pd = {verbs, 10u, opp_pts, 8u};
        LnvParticleHome out[256];
        uint32_t n_nz = 0u, n_eo = 0u, n_opp_nz = 0u;
        p_check_path_vs_oracle(&same_pd, LNV_FILL_NONZERO, 5.0f);
        p_check_path_vs_oracle(&same_pd, LNV_FILL_EVEN_ODD, 5.0f);
        p_check_path_vs_oracle(&opp_pd, LNV_FILL_NONZERO, 5.0f);
        p_check_path_vs_oracle(&opp_pd, LNV_FILL_EVEN_ODD, 5.0f);
        LNV_REQUIRE(lnv_particle_homes_from_path(&same_pd, LNV_FILL_NONZERO, 5.0f, lnv_color8(255u, 255u, 255u, 255u), out, 256u, &n_nz) == LNV_OK);
        LNV_REQUIRE(lnv_particle_homes_from_path(&same_pd, LNV_FILL_EVEN_ODD, 5.0f, lnv_color8(255u, 255u, 255u, 255u), out, 256u, &n_eo) == LNV_OK);
        LNV_REQUIRE(lnv_particle_homes_from_path(&opp_pd, LNV_FILL_NONZERO, 5.0f, lnv_color8(255u, 255u, 255u, 255u), out, 256u, &n_opp_nz) == LNV_OK);
        LNV_CHECK_EQ_U64(n_nz, 64u);      /* 8x8 solid */
        LNV_CHECK_EQ_U64(n_eo, 48u);      /* 8x8 - 4x4 hole */
        LNV_CHECK_EQ_U64(n_opp_nz, 48u);  /* opposite winding cuts hole in NONZERO too */
    }

    /* Random multi-contour paths with curves vs slow oracle. */
    {
        uint32_t rng = 0x55AA1234u;
        int trial;
        for (trial = 0; trial < 20; ++trial) {
            LnvPathVerb verbs[32];
            LnvVec2 pts[64];
            uint32_t vc = 0u, pc = 0u, k;
            LnvPathData pd;
            verbs[vc++] = LNV_PATH_MOVE_TO;
            pts[pc++] = lnv_vec2((float)(test_lcg(&rng) % 40u), (float)(test_lcg(&rng) % 40u));
            for (k = 0u; k < 5u; ++k) {
                if ((test_lcg(&rng) & 1u) != 0u) {
                    verbs[vc++] = LNV_PATH_LINE_TO;
                    pts[pc++] = lnv_vec2((float)(test_lcg(&rng) % 40u), (float)(test_lcg(&rng) % 40u));
                } else {
                    verbs[vc++] = LNV_PATH_QUAD_TO;
                    pts[pc++] = lnv_vec2((float)(test_lcg(&rng) % 40u), (float)(test_lcg(&rng) % 40u));
                    pts[pc++] = lnv_vec2((float)(test_lcg(&rng) % 40u), (float)(test_lcg(&rng) % 40u));
                }
            }
            verbs[vc++] = LNV_PATH_CLOSE;
            pd.verbs = verbs;
            pd.verb_count = vc;
            pd.points = pts;
            pd.point_count = pc;
            p_check_path_vs_oracle(&pd, (trial & 1) != 0 ? LNV_FILL_EVEN_ODD : LNV_FILL_NONZERO, 3.0f);
        }
    }
}

/* ---- 8. homes_from_pixels: alpha >= 128, colors, dst transform, auto-widen ------------------ */
static void test_particles_homes_from_pixels(void)
{
    uint8_t img[4 * 4 * 4];
    LnvParticleHome out[64];
    uint32_t n = 0u, y, x;
    memset(img, 0, sizeof(img));
    /* Left half (x=0,1): alpha 200 red; x=2: alpha 127 (excluded!); x=3: alpha 128 blue (included!). */
    for (y = 0u; y < 4u; ++y) {
        for (x = 0u; x < 4u; ++x) {
            uint8_t *px = img + ((size_t)y * 4u + x) * 4u;
            if (x < 2u) {
                px[0] = 220u; px[1] = 30u; px[2] = 40u; px[3] = 200u;
            } else if (x == 2u) {
                px[0] = 0u; px[1] = 255u; px[2] = 0u; px[3] = 127u;
            } else {
                px[0] = 10u; px[1] = 20u; px[2] = 240u; px[3] = 128u;
            }
        }
    }
    /* dst = [10..50] x [20..60] (40x40), spacing 10 -> 4x4 grid matching the 4x4 pixels: 3 of 4 cols -> 12 homes! */
    LNV_REQUIRE(lnv_particle_homes_from_pixels(img, 4u, 4u, 16u, lnv_rect(10.0f, 20.0f, 40.0f, 40.0f), 10.0f, out, 64u, &n) == LNV_OK);
    LNV_CHECK_EQ_U64(n, 12u);
    LNV_CHECK(fabsf(out[0].at.x - 15.0f) < 1e-3f && fabsf(out[0].at.y - 25.0f) < 1e-3f);
    LNV_CHECK(out[0].color.r == 220u && out[0].color.a == 200u);
    LNV_CHECK(fabsf(out[2].at.x - 45.0f) < 1e-3f && out[2].color.b == 240u && out[2].color.a == 128u);

    /* Auto-widen when max is small. */
    LNV_REQUIRE(lnv_particle_homes_from_pixels(img, 4u, 4u, 16u, lnv_rect(0.0f, 0.0f, 40.0f, 40.0f), 2.0f, out, 8u, &n) == LNV_OK);
    LNV_CHECK(n > 0u && n <= 8u);

    /* Bad args. */
    LNV_CHECK_EQ_INT(lnv_particle_homes_from_pixels(NULL, 4u, 4u, 16u, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f), 2.0f, out, 8u, &n),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_particle_homes_from_pixels(img, 4u, 4u, 8u, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f), 2.0f, out, 8u, &n),
                     LNV_ERR_INVALID_ARGUMENT);
}

/* ---- 9. homes_from_text: multi-color text vs slow glyph-outline oracle, emoji skipped ------- */
static void test_particles_homes_from_text(void)
{
#if defined(LNV_HAS_TEXT)
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    uint8_t *ttf = NULL, *colr_ttf = NULL;
    size_t sz0 = 0u, sz1 = 0u;
    LnvFontSource src[2];
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    LnvTextStyle styles[2];
    LnvTextStyleRun runs[2];
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly = NULL, *colr_ly = NULL;
    LnvParticleHome got[2048];
    uint32_t got_n = 0u, red_n = 0u, blue_n = 0u, i;

    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("PtFont", &sz0);
    colr_ttf = lnv_build_synth_colrv1_ttf("PtColr", &sz1);
    LNV_REQUIRE(ttf != NULL && colr_ttf != NULL);
    memset(src, 0, sizeof(src));
    src[0].data = ttf; src[0].data_size = sz0;
    src[1].data = colr_ttf; src[1].data_size = sz1;
    fcd.sources = src;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    /* Two styled runs ("A" red, "B" blue) at 48 DIP. */
    memset(styles, 0, sizeof(styles));
    styles[0].font.family = "PtFont";
    styles[0].size = 48.0f;
    styles[0].color = lnv_color8(240u, 30u, 30u, 255u);
    styles[1].font.family = "PtFont";
    styles[1].size = 48.0f;
    styles[1].color = lnv_color8(30u, 60u, 240u, 255u);
    runs[0].start = 0u; runs[0].end = 1u; runs[0].style = 0u;
    runs[1].start = 1u; runs[1].end = 2u; runs[1].style = 1u;
    ld.fonts = col;
    ld.text = "AB";
    ld.text_len = 2u;
    ld.styles = styles;
    ld.style_count = 2u;
    ld.runs = runs;
    ld.run_count = 2u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);

    LNV_REQUIRE(lnv_particle_homes_from_text(eng, ly, lnv_vec2(20.0f, 30.0f), 4.0f, got, 2048u, &got_n) == LNV_OK);
    LNV_CHECK(got_n > 10u);
    for (i = 0u; i < got_n; ++i) {
        LNV_CHECK(got[i].at.x >= 19.0f && got[i].at.y >= 29.0f);
        if (got[i].color.r == 240u) red_n++;
        else if (got[i].color.b == 240u) blue_n++;
        else LNV_CHECK(false);
    }
    LNV_CHECK(red_n > 0u && blue_n > 0u);

    /* Compare against slow point-in-glyph-outline oracle for run 0 ("A"). */
    {
        LnvGlyphRun run0;
        LnvPathData gpath;
        LnvArena arena;
        LnvR2dFlatPath_ flat;
        LnvMat3 id = lnv_mat3_identity();
        LnvTextLayoutDesc ld1 = lnv_text_layout_desc_default();
        LnvTextLayout *ly1 = NULL;
        LnvParticleHome g1[2048];
        uint32_t n1 = 0u, exp_n = 0u;
        double min_x = 1e30, min_y = 1e30, max_x = -1e30, max_y = -1e30;
        int64_t r, c;
        ld1.fonts = col; ld1.text = "A"; ld1.text_len = 1u;
        ld1.styles = &styles[0]; ld1.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld1, &ly1) == LNV_OK);
        LNV_REQUIRE(lnv_particle_homes_from_text(eng, ly1, lnv_vec2(0.0f, 0.0f), 4.0f, g1, 2048u, &n1) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_run(ly1, 0u, &run0) && run0.glyph_count == 1u);
        LNV_REQUIRE(lnv_text_glyph_outline(eng, run0.face, run0.glyphs[0], run0.size, run0.synthesis, &gpath) == LNV_OK);
        lnv_arena_init(&arena, lnv_default_allocator(), 16384u, 0u);
        LNV_REQUIRE(lnv_r2d_path_flatten_(&arena, &gpath, &id, 0.1, &flat) == LNV_OK);
        for (i = 0u; i < flat.point_count; ++i) {
            flat.points[i][0] += run0.positions[0].x;
            flat.points[i][1] += run0.positions[0].y;
            if (flat.points[i][0] < min_x) min_x = flat.points[i][0];
            if (flat.points[i][0] > max_x) max_x = flat.points[i][0];
            if (flat.points[i][1] < min_y) min_y = flat.points[i][1];
            if (flat.points[i][1] > max_y) max_y = flat.points[i][1];
        }
        for (r = 0; min_y + ((double)r + 0.5) * 4.0 < max_y; ++r) {
            double y = min_y + ((double)r + 0.5) * 4.0;
            for (c = 0; min_x + ((double)c + 0.5) * 4.0 < max_x; ++c) {
                double x = min_x + ((double)c + 0.5) * 4.0;
                if (p_oracle_inside_flat(&flat, LNV_FILL_NONZERO, x, y)) {
                    LNV_REQUIRE(exp_n < n1);
                    LNV_CHECK(fabsf(g1[exp_n].at.x - (float)x) < 1e-3f);
                    LNV_CHECK(fabsf(g1[exp_n].at.y - (float)y) < 1e-3f);
                    exp_n++;
                }
            }
        }
        LNV_CHECK_EQ_U64(n1, exp_n);
        lnv_arena_destroy(&arena);
        lnv_text_layout_destroy(ly1);
    }

    /* Every run is a shape of its own, on the grid of them all, also if the letters overlap. */
    {
        LnvR2dFlatPath_ flat;
        LnvMat3 id = lnv_mat3_identity();
        LnvArena arena[2];
        LnvR2dFlatPath_ of[2];
        LnvColor8 colors[2];
        LnvTextLayout *tight = NULL;
        double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30, x, y;
        uint32_t k, seen = 0u;
        styles[0].letter_spacing = -20.0f;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &tight) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_run_count(tight) == 2u);
        for (k = 0u; k < 2u; ++k) {
            LnvGlyphRun run;
            LnvPathData path;
            LNV_REQUIRE(lnv_text_layout_run(tight, k, &run) && run.glyph_count == 1u);
            LNV_REQUIRE(lnv_text_glyph_outline(eng, run.face, run.glyphs[0], run.size, run.synthesis, &path) == LNV_OK);
            lnv_arena_init(&arena[k], lnv_default_allocator(), 16384u, 0u);
            LNV_REQUIRE(lnv_r2d_path_flatten_(&arena[k], &path, &id, 0.1, &flat) == LNV_OK);
            for (i = 0u; i < flat.point_count; ++i) {
                flat.points[i][0] += run.positions[0].x;
                flat.points[i][1] += run.positions[0].y;
                x0 = fmin(x0, flat.points[i][0]); x1 = fmax(x1, flat.points[i][0]);
                y0 = fmin(y0, flat.points[i][1]); y1 = fmax(y1, flat.points[i][1]);
            }
            of[k] = flat;
            colors[k] = run.color;
        }
        LNV_REQUIRE(lnv_particle_homes_from_text(eng, tight, lnv_vec2(0.0f, 0.0f), 3.0f, got, 2048u, &got_n) == LNV_OK);
        for (k = 0u; k < 2u; ++k) {
            for (y = y0 + 1.5; y < y1; y += 3.0) {
                for (x = x0 + 1.5; x < x1; x += 3.0) {
                    if (!p_oracle_inside_flat(&of[k], LNV_FILL_NONZERO, x, y)) continue;
                    LNV_REQUIRE(seen < got_n);
                    LNV_CHECK(fabsf(got[seen].at.x - (float)x) < 1e-3f && fabsf(got[seen].at.y - (float)y) < 1e-3f);
                    LNV_CHECK(memcmp(&got[seen].color, &colors[k], sizeof(LnvColor8)) == 0);
                    seen++;
                }
            }
            lnv_arena_destroy(&arena[k]);
        }
        LNV_CHECK_EQ_U64(got_n, seen);
        lnv_text_layout_destroy(tight);
        styles[0].letter_spacing = 0.0f;
    }

    /* Auto-widen when max is tiny. */
    LNV_REQUIRE(lnv_particle_homes_from_text(eng, ly, lnv_vec2(0.0f, 0.0f), 1.0f, got, 12u, &got_n) == LNV_OK);
    LNV_CHECK(got_n > 0u && got_n <= 12u);

    /* Colour/emoji font run is omitted (returns 0 homes). */
    {
        LnvTextStyle cs;
        LnvTextLayoutDesc cld = lnv_text_layout_desc_default();
        memset(&cs, 0, sizeof(cs));
        cs.font.family = "PtColr";
        cs.size = 48.0f;
        cs.color = lnv_color8(255u, 255u, 255u, 255u);
        cld.fonts = col;
        cld.text = "\xF0\x9F\x98\x80";
        cld.text_len = 4u;
        cld.styles = &cs;
        cld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &cld, &colr_ly) == LNV_OK);
        LNV_REQUIRE(lnv_particle_homes_from_text(eng, colr_ly, lnv_vec2(0.0f, 0.0f), 4.0f, got, 2048u, &got_n) == LNV_OK);
        LNV_CHECK_EQ_U64(got_n, 0u);
        lnv_text_layout_destroy(colr_ly);
    }

    /* Bad args. */
    LNV_CHECK_EQ_INT(lnv_particle_homes_from_text(NULL, ly, lnv_vec2(0.0f, 0.0f), 4.0f, got, 16u, &got_n), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_particle_homes_from_text(eng, NULL, lnv_vec2(0.0f, 0.0f), 4.0f, got, 16u, &got_n), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_particle_homes_from_text(eng, ly, lnv_vec2(strtof("NAN", NULL), 0.0f), 4.0f, got, 16u, &got_n),
                     LNV_ERR_INVALID_ARGUMENT);

    lnv_text_layout_destroy(ly);
    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    free(ttf);
    free(colr_ttf);
    p_free_ctx(ctx, &tr);
#endif
}

/* ---- 10. Numbers at the end of what is allowed ----------------------------------------------- */
static float p_any_number(uint32_t *rng, bool positive)
{
    static const float k[8] = {0.0f, 1e-30f, 0.01f, 1.0f, 37.5f, 1000.0f, 999999.0f, 1e6f};
    const float v = k[(test_lcg(rng) >> 8) % 8u];
    return positive || (test_lcg(rng) >> 12) % 2u == 0u ? v : -v;
}

static LnvParticleStyle p_any_style(uint32_t *rng)
{
    LnvParticleStyle s = lnv_particle_style_default();
    s.rate = p_any_number(rng, true);
    s.area = lnv_rect(p_any_number(rng, false), p_any_number(rng, false), p_any_number(rng, true), p_any_number(rng, true));
    s.ellipse = (test_lcg(rng) >> 9) % 2u != 0u;
    s.edge = (test_lcg(rng) >> 9) % 2u != 0u;
    s.life_min = fmaxf(p_any_number(rng, true), 1e-30f);
    s.life_max = fmaxf(p_any_number(rng, true), s.life_min);
    s.speed_min = p_any_number(rng, true);
    s.speed_max = fmaxf(p_any_number(rng, true), s.speed_min);
    s.angle = p_any_number(rng, false);
    s.gravity = lnv_vec2(p_any_number(rng, false), p_any_number(rng, false));
    s.drag = fminf(p_any_number(rng, true), 1.0f);
    s.turbulence = p_any_number(rng, true);
    s.turbulence_size = fmaxf(p_any_number(rng, true), 1e-30f);
    s.home_time = p_any_number(rng, true);
    s.spin_min = p_any_number(rng, false);
    s.spin_max = fmaxf(p_any_number(rng, false), s.spin_min);
    s.tumble_min = p_any_number(rng, false);
    s.tumble_max = fmaxf(p_any_number(rng, false), s.tumble_min);
    s.along = (test_lcg(rng) >> 9) % 2u != 0u;
    s.look = (test_lcg(rng) >> 9) % LNV_PARTICLE_IMAGE;
    s.size_min = p_any_number(rng, true);
    s.size_max = fmaxf(p_any_number(rng, true), s.size_min);
    s.size_end = p_any_number(rng, true);
    s.aspect = fmaxf(p_any_number(rng, true), 1e-30f);
    s.streak = p_any_number(rng, true);
    s.fade_in = fminf(p_any_number(rng, true), 1.0f);
    s.fade_out = fminf(p_any_number(rng, true), 1.0f);
    s.color_count = 1u + (test_lcg(rng) >> 9) % LNV_PARTICLE_MAX_COLORS;
    s.colors_over_life = (test_lcg(rng) >> 9) % 2u != 0u;
    return s;
}

/* A pool with such a style that something has happened to. */
static void p_any_pool(LnvContext *ctx, uint32_t *rng, LnvParticles **out)
{
    const LnvParticleStyle s = p_any_style(rng);
    LnvParticles *p = NULL;
    LnvParticleForce f;
    LnvParticleHome homes[5];
    uint32_t i;
    f.at = lnv_vec2(p_any_number(rng, false), p_any_number(rng, false));
    f.radius = fmaxf(p_any_number(rng, true), 1e-30f);
    f.push = p_any_number(rng, false);
    f.swirl = p_any_number(rng, false);
    for (i = 0u; i < 5u; ++i) {
        homes[i].at = lnv_vec2(p_any_number(rng, false), p_any_number(rng, false));
        homes[i].color = lnv_color8(200u, 100u, (uint8_t)(i * 50u), 255u);
    }
    LNV_REQUIRE(lnv_particles_create(ctx, 64u, 1u, &s, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_particles_set_forces(p, &f, 1u));
    (void)lnv_particles_burst(p, lnv_vec2(p_any_number(rng, false), p_any_number(rng, false)), 20u);
    if ((test_lcg(rng) >> 9) % 2u != 0u) lnv_particles_advance(p, (int64_t)(test_lcg(rng) >> 4));
    lnv_particles_kick(p, lnv_vec2(p_any_number(rng, false), 0.0f), p_any_number(rng, false));
    if ((test_lcg(rng) >> 9) % 2u != 0u) LNV_CHECK_OK(lnv_particles_set_homes(p, homes, 1u + (test_lcg(rng) >> 9) % 5u));
    if ((test_lcg(rng) >> 9) % 2u != 0u) lnv_particles_advance(p, (int64_t)(test_lcg(rng) >> 4));
    *out = p;
}

static void test_particles_extremes(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvParticles *p = NULL;
    LnvParticleStyle s = lnv_particle_style_default();
    uint32_t rng = 20261228u, i, k;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;
    LNV_REQUIRE(lnv_particles_create(ctx, 8u, 1u, &s, &p) == LNV_OK);
    s.rate = 1.1e6f;
    LNV_CHECK_EQ_INT(lnv_particles_set_style(p, &s), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(1e30f, 0.0f), 4u), 0u);
    lnv_particles_destroy(p);
    for (i = 0u; i < 2000u; ++i) {
        p_any_pool(ctx, &rng, &p);
        for (k = 0u; k < p->count; ++k) {
            const LnvParticleItem_ *it = &p->items[k];
            LNV_REQUIRE(isfinite(it->x) && isfinite(it->y) && isfinite(it->vx) && isfinite(it->vy) && isfinite(it->rot) &&
                        isfinite(it->tumble_phase) && isfinite(it->size0) && isfinite(it->age));
        }
        lnv_particles_destroy(p);
    }

    /* A line of a hair's breadth, 20,000 kilometres high; a picture as large with nothing in it, and one with a single pixel. */
    {
        const LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        const LnvVec2 pts[4] = {{0.0f, -9e6f}, {0.01f, -9e6f}, {0.01f, 9e6f}, {0.0f, 9e6f}};
        const LnvVec2 far_away[4] = {{0.0f, 0.0f}, {1e30f, 0.0f}, {1e30f, 1e30f}, {0.0f, 1e30f}};
        LnvPathData line = {verbs, 5u, pts, 4u};
        LnvParticleHome out[100];
        uint8_t px[8 * 8 * 4];
        uint32_t n = 7u;
        LNV_CHECK_OK(lnv_particle_homes_from_path(&line, LNV_FILL_NONZERO, 0.0f, lnv_color8(1u, 2u, 3u, 255u), out, 100u, &n));
        LNV_CHECK(n <= 100u);
        line.points = far_away;
        LNV_CHECK_EQ_INT(lnv_particle_homes_from_path(&line, LNV_FILL_NONZERO, 0.0f, lnv_color8(1u, 2u, 3u, 255u), out, 100u, &n), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(n, 0u);
        memset(px, 0, sizeof(px));
        LNV_CHECK_OK(lnv_particle_homes_from_pixels(px, 8u, 8u, 0u, lnv_rect(-1e7f, 0.0f, 1e7f, 1e7f), 1.0f, out, 100u, &n));
        LNV_CHECK_EQ_U64(n, 0u);
        LNV_CHECK_OK(lnv_particle_homes_from_pixels(px, 8u, 8u, 0u, lnv_rect(0.0f, 0.0f, 0.001f, 1e7f), 1.0f, out, 100u, &n));
        LNV_CHECK_EQ_INT(lnv_particle_homes_from_pixels(px, 8u, 8u, 0u, lnv_rect(0.0f, 0.0f, 2e7f, 8.0f), 1.0f, out, 100u, &n), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_particle_homes_from_pixels(px, 8u, 8u, 0u, lnv_rect(3e38f, 0.0f, 8.0f, 8.0f), 1.0f, out, 100u, &n), LNV_ERR_LIMIT_EXCEEDED);
        px[(3u * 8u + 5u) * 4u + 3u] = 255u;
        LNV_CHECK_OK(lnv_particle_homes_from_pixels(px, 8u, 8u, 0u, lnv_rect(0.0f, 0.0f, 80.0f, 80.0f), 0.25f, out, 100u, &n));
        LNV_CHECK(n > 40u && n <= 100u);
        for (i = 0u; i < n; ++i) LNV_CHECK(out[i].at.x >= 50.0f && out[i].at.x < 60.0f && out[i].at.y >= 30.0f && out[i].at.y < 40.0f);
    }
    p_free_ctx(ctx, &tr);
}

/* ---- 11. Steps, widths on the way home, and what goes on turning there ------------------------ */
static void test_particles_steps_widths_and_turning(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvParticles *p = NULL;
    LnvParticleStyle s = lnv_particle_style_default();
    LnvParticleHome home = {{50.0f, 0.0f}, {255u, 0u, 0u, 255u}};
    float before;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;

    /* A frame at 60 Hz is one step, however its length was rounded: two would end at three quarters of that height. */
    s.speed_min = s.speed_max = 0.0f;
    s.gravity = lnv_vec2(0.0f, 3600.0f);
    s.life_min = s.life_max = 4.0f;
    s.size_min = s.size_max = 10.0f;
    s.size_end = 0.0f;
    LNV_REQUIRE(lnv_particles_create(ctx, 8u, 1u, &s, &p) == LNV_OK);
    (void)lnv_particles_burst(p, lnv_vec2(0.0f, 0.0f), 1u);
    lnv_particles_advance(p, 16666667);
    LNV_CHECK(fabsf(p->items[0].y - 1.0f) < 1e-3f);

    /* It has shrunk to a quarter when it gets a home, and grows on the way. */
    s.gravity = lnv_vec2(0.0f, 0.0f);
    s.home_time = 0.5f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &s));
    lnv_particles_advance(p, 3LL * NS_PER_SEC);
    before = 10.0f * (1.0f - p->items[0].age / 4.0f);
    LNV_CHECK_OK(lnv_particles_set_homes(p, &home, 1u));
    LNV_CHECK(before < 2.6f && fabsf(p->items[0].age - before) < 1e-3f);
    LNV_CHECK(p->items[0].size0 == 10.0f && p->items[0].color_t == 0.0f);
    lnv_particles_advance(p, 3LL * NS_PER_SEC);
    LNV_CHECK(p->items[0].color_t == 1.0f && lnv_particles_at_rest(p));

    /* Paper that turns over at home goes on doing so; a disc looks the same. */
    lnv_particles_clear(p);
    s.tumble_min = s.tumble_max = 2.0f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &s));
    LNV_CHECK_OK(lnv_particles_set_homes(p, &home, 1u));
    LNV_CHECK(lnv_particles_at_rest(p));
    s.look = LNV_PARTICLE_RECT;
    LNV_CHECK_OK(lnv_particles_set_style(p, &s));
    LNV_CHECK(!lnv_particles_at_rest(p));
    lnv_particles_destroy(p);
    p_free_ctx(ctx, &tr);
}

/* ---- 12. A wider grid can miss a thin shape, and thousands of lines can cross each row -------- */
static void test_particles_homes_of_thin_shapes(void)
{
    static const LnvPathVerb rect[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static LnvParticleHome out[2048];
    static uint8_t px[1000u * 9u * 4u];
    const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u);
    uint32_t max, n = 0u, i, turned;
    for (turned = 0u; turned < 2u; ++turned) {
        const float w = turned != 0u ? 1.0f : 1000.0f, h = turned != 0u ? 1000.0f : 1.0f;
        LnvVec2 pts[4];
        LnvPathData path;
        pts[0] = lnv_vec2(0.0f, 0.0f); pts[1] = lnv_vec2(w, 0.0f); pts[2] = lnv_vec2(w, h); pts[3] = lnv_vec2(0.0f, h);
        memset(&path, 0, sizeof(path));
        path.verbs = rect; path.verb_count = 5u;
        path.points = pts; path.point_count = 4u;
        for (max = 1u; max <= 1024u; max *= 2u) {   /* 1,000 points fit on it at this distance */
            float far0 = 1e9f, far1 = -1e9f;
            LNV_REQUIRE(lnv_particle_homes_from_path(&path, LNV_FILL_NONZERO, 1.0f, white, out, max, &n) == LNV_OK);
            LNV_CHECK(n <= max && n * 4u >= max);
            for (i = 0u; i < n; ++i) {
                far0 = fminf(far0, turned != 0u ? out[i].at.y : out[i].at.x);
                far1 = fmaxf(far1, turned != 0u ? out[i].at.y : out[i].at.x);
            }
            if (max >= 16u) LNV_CHECK(far0 < 200.0f && far1 > 800.0f);   /* along all of it */
        }
    }
    for (i = 0u; i < 1000u; ++i) px[(4u * 1000u + i) * 4u + 3u] = 255u;   /* one row of nine */
    for (max = 1u; max <= 1024u; max *= 2u) {
        LNV_REQUIRE(lnv_particle_homes_from_pixels(px, 1000u, 9u, 0u, lnv_rect(0.0f, 0.0f, 1000.0f, 9.0f), 1.0f, out, max, &n) == LNV_OK);
        LNV_CHECK(n <= max && n * 4u >= max);
    }
    {   /* without a limit this would take a minute */
        enum { LINES = 20000 };
        LnvPathVerb *verbs = (LnvPathVerb *)malloc(LINES * sizeof(*verbs));
        LnvVec2 *pts = (LnvVec2 *)malloc(LINES * sizeof(*pts));
        LnvPathData path;
        LNV_REQUIRE(verbs != NULL && pts != NULL);
        for (i = 0u; i < LINES; ++i) {
            verbs[i] = LNV_PATH_LINE_TO;
            pts[i] = lnv_vec2((float)i * 0.05f, (i & 1u) != 0u ? 20000.0f : 0.0f);
        }
        verbs[0] = LNV_PATH_MOVE_TO;
        memset(&path, 0, sizeof(path));
        path.verbs = verbs; path.verb_count = LINES;
        path.points = pts; path.point_count = LINES;
        LNV_CHECK_OK(lnv_particle_homes_from_path(&path, LNV_FILL_NONZERO, 0.0f, white, out, 2048u, &n));
        LNV_CHECK(n > 0u);
        free(verbs);
        free(pts);
    }
    {   /* A band along the diagonal, between the points of the wide grid: four of 660 million are taken. Going past each of the others
         * took most of a second, and this a minute (KI-2406). */
        static const LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        const float side = 16384.0f, thick = 0.19f * side;
        const LnvVec2 pts[4] = {{0.0f, 0.0f}, {side - thick, side - thick}, {side - thick, side}, {0.0f, thick}};
        const LnvPathData band = {verbs, 5u, pts, 4u};
        uint32_t k;
        for (k = 0u; k < 20u; ++k) {
            LNV_REQUIRE(lnv_particle_homes_from_path(&band, LNV_FILL_NONZERO, 0.0f, white, out, 4u, &n) == LNV_OK);
            LNV_REQUIRE(n == 4u);
            for (i = 0u; i < 4u; ++i) {
                LNV_CHECK(out[i].at.y > out[i].at.x && out[i].at.y < out[i].at.x + thick);
                LNV_CHECK(i == 0u || out[i].at.y > out[i - 1u].at.y + 0.15f * side);   /* and not all at one end */
            }
        }
    }
}

/* ---- 12a. Corners in the middle of a row, rows of a picture with something between them --------- */
static void test_particles_homes_corners_and_stride(void)
{
    static const LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 pts[4] = {{0.0f, 5.0f}, {5.0f, 0.0f}, {10.0f, 5.0f}, {5.0f, 10.0f}};   /* rows at 1, 3, 5, 7, 9 */
    uint8_t px[4u * 3u * 4u + 4u * 5u];
    LnvParticleHome out[16];
    LnvPathData path;
    uint32_t n = 0u, i;
    memset(&path, 0, sizeof(path));
    path.verbs = verbs; path.verb_count = 5u;
    path.points = pts; path.point_count = 4u;
    p_check_path_vs_oracle(&path, LNV_FILL_NONZERO, 2.0f);
    p_check_path_vs_oracle(&path, LNV_FILL_EVEN_ODD, 2.0f);

    memset(px, 255, sizeof(px));
    for (i = 0u; i < 12u; ++i) px[(i / 3u) * 17u + (i % 3u) * 4u + 3u] = i % 5u == 0u ? 200u : 0u;   /* 3 x 4, each row takes 17 bytes */
    LNV_REQUIRE(lnv_particle_homes_from_pixels(px, 3u, 4u, 17u, lnv_rect(0.0f, 0.0f, 3.0f, 4.0f), 1.0f, out, 16u, &n) == LNV_OK);
    LNV_REQUIRE(n == 3u);
    for (i = 0u; i < 3u; ++i) LNV_CHECK(out[i].at.x == (float)(i * 5u % 3u) + 0.5f && out[i].at.y == (float)(i * 5u / 3u) + 0.5f);
}

/* ---- 13. Drag: a pool that was pushed apart stops, and it does not hold back those that go home -- */
static void test_particles_drag_and_homes(void)
{
    static const float drags[4] = {0.3f, 0.9f, 0.99f, 1.0f};
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    uint32_t i, k;
    p_make_ctx(&tr, &ctx);
    if (ctx == NULL) return;
    for (i = 0u; i < 4u; ++i) {
        LnvParticleStyle s = lnv_particle_style_default();
        LnvParticleHome h[2];
        LnvParticles *p = NULL;
        h[0].at = lnv_vec2(10.0f, 10.0f);
        h[1].at = lnv_vec2(50.0f, 50.0f);
        h[0].color = h[1].color = lnv_color8(255u, 255u, 255u, 255u);
        s.drag = drags[i];
        LNV_REQUIRE(lnv_particles_create(ctx, 4u, 1u, &s, &p) == LNV_OK);
        LNV_CHECK_OK(lnv_particles_set_homes(p, h, 2u));
        lnv_particles_kick(p, lnv_vec2(20.0f, 20.0f), 200.0f);
        for (k = 0u; k < 60u * 40u && !lnv_particles_at_rest(p); ++k) lnv_particles_advance(p, NS_PER_SEC / 60);
        LNV_CHECK(lnv_particles_at_rest(p));
        s.home_time = 1.0f;
        LNV_CHECK_OK(lnv_particles_set_style(p, &s));
        LNV_CHECK_OK(lnv_particles_set_homes(p, h, 2u));
        p->items[0].x = 110.0f;
        p->items[0].y = 10.0f;
        for (k = 0u; k < 60u; ++k) lnv_particles_advance(p, NS_PER_SEC / 60);
        LNV_CHECK(fabsf(p->items[0].x - 10.0f) < 2.0f);
        lnv_particles_destroy(p);
    }
    p_free_ctx(ctx, &tr);
}

LNV_TEST_SUITE(render2d_particles) = {
    {"render2d.particles.homes_of_thin_shapes", test_particles_homes_of_thin_shapes},
    {"render2d.particles.homes_corners_and_stride", test_particles_homes_corners_and_stride},
    {"render2d.particles.drag_and_homes", test_particles_drag_and_homes},
    {"render2d.particles.extremes", test_particles_extremes},
    {"render2d.particles.steps_widths_and_turning", test_particles_steps_widths_and_turning},
    {"render2d.particles.physics_analytic", test_particles_physics_analytic},
    {"render2d.particles.birth_distributions", test_particles_birth_distributions},
    {"render2d.particles.birth_order", test_particles_birth_order},
    {"render2d.particles.forces_and_turbulence", test_particles_forces_and_turbulence},
    {"render2d.particles.validation_and_oom", test_particles_validation_and_oom},
    {"render2d.particles.homes_spring_and_morph", test_particles_homes_spring_and_morph},
    {"render2d.particles.homes_from_path", test_particles_homes_from_path},
    {"render2d.particles.homes_from_pixels", test_particles_homes_from_pixels},
    {"render2d.particles.homes_from_text", test_particles_homes_from_text},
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

    /* Nothing that is allowed stops the canvas. */
    {
        uint32_t rng = 7u, i;
        for (i = 0u; i < 60u; ++i) {
            p_any_pool(fx.ctx, &rng, &p);
            d.p = p;
            d.origin = lnv_vec2(p_any_number(&rng, false), p_any_number(&rng, false));
            LNV_CHECK_OK(sf_render(&fx, 1.5f, lnv_color8(0u, 0u, 0u, 255u), draw_p_cb, &d));
            lnv_particles_destroy(p);
        }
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
