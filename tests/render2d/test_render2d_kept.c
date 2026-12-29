/*
 * Lunivect Render2D tests - what is kept of shapes from one frame to the next (TD-035, src/render2d/kept.c).
 * SPDX-License-Identifier: MIT
 *
 * The reference is the same scene on a canvas that has not seen it before.
 */
#if defined(LNV_TEST_RENDER2D_INTERNAL)
#include "styles_fixture.h"
#  include "render2d_internal.h"

typedef struct KpPath {
    LnvPathVerb verbs[96];
    LnvVec2 points[288];
    LnvPathData data;
} KpPath;

static void kp_begin(KpPath *p)
{
    memset(p, 0, sizeof(*p));
    p->data.verbs = p->verbs;
    p->data.points = p->points;
}

static void kp_add(KpPath *p, LnvPathVerb verb, uint32_t count, const float *xy)
{
    uint32_t i;
    LNV_REQUIRE(p->data.verb_count < 96u && p->data.point_count + count <= 288u);
    p->verbs[p->data.verb_count++] = verb;
    for (i = 0u; i < count; ++i) p->points[p->data.point_count++] = lnv_vec2(xy[2u * i], xy[2u * i + 1u]);
}

static void kp_circle(KpPath *p, float x, float y, float r)
{
    const float k = 0.5522847f * r;
    const float c[4][6] = {{x + r, y + k, x + k, y + r, x, y + r}, {x - k, y + r, x - r, y + k, x - r, y},
                           {x - r, y - k, x - k, y - r, x, y - r}, {x + k, y - r, x + r, y - k, x + r, y}};
    const float from[2] = {x + r, y};
    int i;
    kp_add(p, LNV_PATH_MOVE_TO, 1u, from);
    for (i = 0; i < 4; ++i) kp_add(p, LNV_PATH_CUBIC_TO, 3u, c[i]);
    kp_add(p, LNV_PATH_CLOSE, 0u, NULL);
}

/* Each corner is joined to the one that is `step` further. */
static void kp_star(KpPath *p, float x, float y, float r, int corners, int step)
{
    int i;
    for (i = 0; i < corners; ++i) {
        const double a = 6.283185307179586 * (double)(i * step) / (double)corners;
        const float at[2] = {x + r * (float)sin(a), y - r * (float)cos(a)};
        kp_add(p, (LnvPathVerb)(i == 0 ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO), 1u, at);
    }
    kp_add(p, LNV_PATH_CLOSE, 0u, NULL);
}

typedef struct KpScene {
    LnvVec2 move;         /* DIP */
    float size;           /* 1 = as it is */
    int first, count;     /* of the icons */
    bool rest;            /* what keeps its triangles, too, and what is around icons */
} KpScene;

static void kp_push(LnvCanvas *c, LnvMat3 m)
{
    lnv_canvas_push_transform(c, &m);
}

static LnvStroke kp_line(float width, LnvStrokeJoin join)
{
    LnvStroke s;
    memset(&s, 0, sizeof(s));
    s.width = width;
    s.join = join;
    return s;
}

/* Eight kinds; the number changes the shape, too, so that all of them are different. */
static void kp_icon(LnvCanvas *c, int n)
{
    static const float bent[] = {2.0f, 9.0f, 2.0f, 5.0f, 2.0f, 3.5f, 3.5f, 2.0f, 5.0f, 2.0f, 14.0f, 2.0f};
    const float grow = 0.0625f * (float)(n / 8 % 32);
    LnvPaint paint = lnv_paint_solid(lnv_color8((uint8_t)(30 + 40 * (n % 5)), (uint8_t)(200 - 30 * (n % 6)), (uint8_t)(60 + 90 * (n % 3)), 255u));
    LnvStroke s = kp_line(1.7f + 0.1f * grow, LNV_STROKE_JOIN_ROUND);
    KpPath p;
    kp_begin(&p);
    switch (n % 8) {
    case 0:
        kp_circle(&p, 8.0f, 8.0f, 7.0f);
        kp_circle(&p, 8.0f, 8.0f, 3.0f + 0.5f * grow);
        lnv_canvas_fill_path(c, &p.data, LNV_FILL_EVEN_ODD, &paint);
        break;
    case 1:
    case 2:
        kp_star(&p, 8.0f, 8.0f, 7.0f + 0.4f * grow, 5, 2);
        lnv_canvas_fill_path(c, &p.data, n % 8 == 1 ? LNV_FILL_NONZERO : LNV_FILL_EVEN_ODD, &paint);
        break;
    case 3: {      /* thinner than a pixel */
        const float bar[8] = {1.0f, 3.0f, 15.0f, 9.0f + grow, 15.0f, 9.3f + grow, 1.0f, 3.3f};
        kp_add(&p, LNV_PATH_MOVE_TO, 1u, bar);
        kp_add(&p, LNV_PATH_LINE_TO, 1u, bar + 2);
        kp_add(&p, LNV_PATH_LINE_TO, 1u, bar + 4);
        kp_add(&p, LNV_PATH_LINE_TO, 1u, bar + 6);
        lnv_canvas_fill_path(c, &p.data, LNV_FILL_NONZERO, &paint);
        break;
    }
    case 4:        /* round where it bends, and too tight for the pieces that long curves are made of */
        kp_add(&p, LNV_PATH_MOVE_TO, 1u, bent);
        kp_add(&p, LNV_PATH_LINE_TO, 1u, bent + 2);
        kp_add(&p, LNV_PATH_CUBIC_TO, 3u, bent + 4);
        kp_add(&p, LNV_PATH_LINE_TO, 1u, bent + 10);
        s.width = 3.4f + 0.1f * grow;
        s.cap = LNV_STROKE_CAP_ROUND;
        lnv_canvas_stroke_path(c, &p.data, &s, &paint);
        break;
    case 5:
        kp_circle(&p, 8.0f, 8.0f, 1.5f + 0.1f * grow);
        s.width = 4.0f;
        lnv_canvas_stroke_path(c, &p.data, &s, &paint);
        break;
    case 6:        /* one with corners that crosses itself, turned and squeezed */
        kp_star(&p, 0.0f, 0.0f, 6.0f + 0.3f * grow, 7, 3);
        s.join = LNV_STROKE_JOIN_MITER;
        kp_push(c, lnv_mat3_mul(lnv_mat3_translate(8.0f, 8.0f), lnv_mat3_mul(lnv_mat3_rotate(0.4f), lnv_mat3_scale(1.0f, 0.7f))));
        lnv_canvas_stroke_path(c, &p.data, &s, &paint);
        lnv_canvas_pop(c);
        break;
    default:
        kp_star(&p, 8.0f, 8.0f, 7.5f - 0.2f * grow, 9, 1);
        lnv_canvas_push_opacity(c, 0.6f);
        lnv_canvas_fill_path(c, &p.data, LNV_FILL_NONZERO, &paint);
        lnv_canvas_pop(c);
        break;
    }
}

static void kp_draw(LnvCanvas *c, void *user)
{
    const KpScene *s = (const KpScene *)user;
    const LnvPaint back = lnv_paint_solid(lnv_color8(250u, 240u, 225u, 255u));
    int i;
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 80.0f, 60.0f), &back);
    kp_push(c, lnv_mat3_mul(lnv_mat3_translate(s->move.x, s->move.y), lnv_mat3_scale(s->size, s->size)));
    for (i = 0; i < s->count; ++i) {
        const int at = i % 32;
        kp_push(c, lnv_mat3_translate(1.0f + 17.3f * (float)(at % 8), 0.5f + 17.6f * (float)(at / 8)));
        kp_icon(c, s->first + i);
        lnv_canvas_pop(c);
    }
    if (s->rest) {
        static const LnvGradientStop stops[2] = {{0.0f, {200, 40, 90, 255}}, {1.0f, {20, 90, 220, 255}}};
        LnvPaint fade = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u));
        const LnvPaint plain = lnv_paint_solid(lnv_color8(40u, 120u, 60u, 200u));
        LnvStroke line = kp_line(5.0f, LNV_STROKE_JOIN_MITER);
        KpPath p;
        fade.kind = LNV_PAINT_LINEAR_GRADIENT;
        fade.p0 = lnv_vec2(20.0f, 60.0f);
        fade.p1 = lnv_vec2(150.0f, 110.0f);
        fade.stops = stops;
        fade.stop_count = 2u;
        kp_begin(&p);
        kp_star(&p, 40.0f, 60.0f, 11.0f, 5, 2);
        lnv_canvas_fill_path(c, &p.data, LNV_FILL_NONZERO, &fade);       /* small, but not of one colour */
        kp_begin(&p);
        kp_star(&p, 105.0f, 72.0f, 46.0f, 11, 4);
        lnv_canvas_fill_path(c, &p.data, LNV_FILL_EVEN_ODD, &fade);
        lnv_canvas_stroke_path(c, &p.data, &line, &plain);
        lnv_canvas_push_opacity(c, 0.5f);                                /* darker where it crosses itself */
        kp_push(c, lnv_mat3_translate(40.0f, 74.0f));
        kp_icon(c, 6);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
        kp_push(c, lnv_mat3_translate(41.2f, 90.4f));
        kp_icon(c, 14);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(3.0f, 74.0f, 13.0f, 13.0f), lnv_corner_radii(5.0f));
        kp_push(c, lnv_mat3_translate(1.0f, 72.0f));
        kp_icon(c, 1);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(127.3f, 94.0f, 11.0f, 11.0f), lnv_corner_radii(5.5f));
        kp_push(c, lnv_mat3_translate(119.6f, 91.7f));                    /* the edge goes through where it crosses itself */
        kp_icon(c, 6);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        kp_begin(&p);                                                    /* one path, two rules: with a hole and without */
        kp_circle(&p, 88.0f, 104.0f, 7.0f);
        kp_circle(&p, 88.0f, 104.0f, 3.0f);
        lnv_canvas_fill_path(c, &p.data, LNV_FILL_EVEN_ODD, &plain);
        kp_push(c, lnv_mat3_translate(16.0f, 0.0f));
        lnv_canvas_fill_path(c, &p.data, LNV_FILL_NONZERO, &plain);
        lnv_canvas_pop(c);
        kp_begin(&p);
        kp_star(&p, 30.0f, 82.0f, 8.0f, 5, 1);
        lnv_canvas_push_clip_path(c, &p.data, LNV_FILL_NONZERO);
        lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
        kp_push(c, lnv_mat3_translate(22.0f, 74.0f));
        kp_icon(c, 0);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
    lnv_canvas_pop(c);
}

static void kp_draw_twice(LnvCanvas *c, void *user)
{
    kp_draw(c, user);
    kp_draw(c, user);
}

typedef struct KpFx {
    SfFx f;
    LnvRender2D *other;      /* forgets everything after each frame */
    unsigned char *want;
} KpFx;

static const LnvColor8 kp_paper = {255u, 255u, 255u, 255u};

static bool kp_init(KpFx *k, LnvGpuBackend backend, LnvGpuFormat format, const LnvRender2DDesc *desc)
{
    bool ok;
    memset(k, 0, sizeof(*k));
    if (!sf_init(&k->f, backend, format)) return false;
    k->want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    ok = k->want != NULL && lnv_render2d_create(k->f.dev, NULL, &k->other) == LNV_OK;
    if (ok && desc != NULL) {
        lnv_render2d_destroy(k->f.r2d);
        k->f.r2d = NULL;
        ok = lnv_render2d_create(k->f.dev, desc, &k->f.r2d) == LNV_OK;
    }
    if (ok) return true;
    lnv_test_failf(__FILE__, __LINE__, "setup: %s", lnv_context_last_error(k->f.ctx));
    lnv_render2d_destroy(k->other);
    sf_destroy(&k->f);
    free(k->want);
    return false;
}

static void kp_destroy(KpFx *k)
{
    lnv_render2d_destroy(k->other);
    sf_destroy(&k->f);
    free(k->want);
}

static uint32_t kp_triangles(const LnvRender2D *r)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    lnv_render2d_stats(r, &st);
    return st.path_triangles;
}

/* The scene on a canvas that has not seen any of it goes to k->want; the number of its triangles. */
static uint32_t kp_expect(KpFx *k, float scale, KpScene *s)
{
    LnvRender2D *mine = k->f.r2d;
    if (k->other->kept != NULL) k->other->kept->destroy(k->other);
    k->f.r2d = k->other;
    LNV_CHECK_OK(sf_render(&k->f, scale, kp_paper, kp_draw, s));
    k->f.r2d = mine;
    sf_read(&k->f);
    memcpy(k->want, k->f.px, (size_t)SF_PITCH * SF_H);
    LNV_CHECK(k->other->kept == NULL || (k->other->kept->bytes == 0u && !k->other->kept->has_page));
    return kp_triangles(k->other);
}

/* The last picture is k->want. With `over` icons on top of each other the differences add up. */
static void kp_same(const KpFx *k, const char *what, int over)
{
    if (over > 1) (void)sf_expect_near(&k->f, k->want, what, over);
    else sf_expect_kept(&k->f, k->want, what);
}

/* One frame, which has to look like k->want; the number of its triangles. */
static uint32_t kp_frame(KpFx *k, float scale, KpScene *s, const char *what)
{
    LNV_CHECK_OK(sf_render(&k->f, scale, kp_paper, kp_draw, s));
    sf_read(&k->f);
    kp_same(k, what, 1 + s->count / 33);
    return kp_triangles(k->f.r2d);
}

static void run_kept_shapes(LnvGpuBackend backend, LnvGpuFormat format)
{
    static const float scales[3] = {1.0f, 1.25f, 2.0f};
    KpFx k;
    int i, n;
    if (!kp_init(&k, backend, format, NULL)) return;
    for (i = 0; i < 3; ++i) {
        KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 32, false};
        uint32_t all = kp_expect(&k, scales[i], &s), first = 0u;
        LNV_CHECK(all > 500u);
        for (n = 0; n < 3; ++n) {
            const uint32_t now = kp_frame(&k, scales[i], &s, "icons");
            if (n == 0) LNV_CHECK_EQ_U64(now, all);
            else LNV_CHECK_EQ_U64(now, 0u);
        }
        /* Moved by whole pixels nothing is new, whatever is behind the comma in the last place. */
        s.move = lnv_vec2(20.0f, 12.0f);
        (void)kp_expect(&k, scales[i], &s);
        LNV_CHECK(kp_frame(&k, scales[i], &s, "moved by whole pixels") < all / 8u);
        s.move = lnv_vec2(20.3f, 12.15f);
        all = kp_expect(&k, scales[i], &s);
        LNV_CHECK_EQ_U64(kp_frame(&k, scales[i], &s, "moved by parts of a pixel"), all);
        s.move = lnv_vec2(0.0f, 0.0f);
        s.rest = true;
        all = kp_expect(&k, scales[i], &s);
        for (n = 0; n < 4; ++n) {
            const uint32_t now = kp_frame(&k, scales[i], &s, "everything");
            if (n == 1) first = now;
            if (n > 1) LNV_CHECK_EQ_U64(now, first);
        }
        LNV_CHECK(first > 0u && first < all);
        LNV_CHECK(k.f.r2d->kept->has_page && k.f.r2d->kept->bytes > 0u);
    }
    /* Triangles are let go when they do not come for some frames, the pixels stay. */
    {
        KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 0, false};
        const uint64_t before = k.f.r2d->kept->bytes;
        (void)kp_expect(&k, 1.0f, &s);
        for (n = 0; n < 12; ++n) (void)kp_frame(&k, 1.0f, &s, "nothing");
        LNV_CHECK(k.f.r2d->kept->bytes < before / 2u);
        s.count = 32;
        (void)kp_expect(&k, 1.0f, &s);
        LNV_CHECK_EQ_U64(kp_frame(&k, 1.0f, &s, "icons again"), 0u);
    }
    kp_destroy(&k);
}

/* An icon that grows is new in each frame, and one next to it is not. */
static void run_kept_changes(LnvGpuBackend backend)
{
    KpFx k;
    int n;
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL)) return;
    for (n = 0; n < 24; ++n) {
        KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 16, false};
        s.size = 1.0f + 0.01f * (float)n;
        (void)kp_expect(&k, 1.0f, &s);
        LNV_CHECK(kp_frame(&k, 1.0f, &s, "growing") > 500u);
        LNV_CHECK(!k.f.r2d->kept->has_page);
        LNV_CHECK_EQ_U64(k.f.r2d->kept->bytes, 0u);
        LNV_CHECK(k.f.r2d->kept->live <= 16u * 10u);
    }
    {      /* it comes twice, but in one frame: that says nothing about the next */
        KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 16, false};
        LNV_CHECK_OK(sf_render(&k.f, 1.0f, kp_paper, kp_draw_twice, &s));
        LNV_CHECK(!k.f.r2d->kept->has_page && k.f.r2d->kept->bytes == 0u);
        LNV_CHECK_OK(sf_render(&k.f, 1.0f, kp_paper, kp_draw_twice, &s));
        LNV_CHECK(k.f.r2d->kept->has_page && kp_triangles(k.f.r2d) == 0u);
    }
    kp_destroy(&k);
}

/* Two windows share a canvas maker, on screens with different scales. Both draw in one frame of the GPU. */
static void run_kept_windows(LnvGpuBackend backend)
{
    static const float scales[2] = {1.0f, 1.5f};
    KpFx k;
    KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 32, false};
    int n, i, last;
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL)) return;
    for (last = 0; last < 2; ++last) {
        (void)kp_expect(&k, scales[last], &s);
        for (n = 0; n < 4; ++n) {
            LNV_CHECK_OK(lnv_gpu_begin_frame(k.f.dev, NULL));
            for (i = 0; i < 2; ++i) {
                LnvRender2DTarget t;
                LnvCanvas *c = NULL;
                memset(&t, 0, sizeof(t));
                t.size = (uint32_t)sizeof(t);
                t.texture = k.f.rt;
                t.load = LNV_GPU_LOAD_CLEAR;
                t.clear_color = kp_paper;
                t.content_scale = scales[i == 1 ? last : 1 - last];
                LNV_REQUIRE(lnv_render2d_begin(k.f.r2d, &t, &c) == LNV_OK);
                kp_draw(c, &s);
                LNV_CHECK_OK(lnv_render2d_end(k.f.r2d, c, NULL));
                if (n > 0) LNV_CHECK_EQ_U64(kp_triangles(k.f.r2d), 0u);
            }
            LNV_CHECK_OK(lnv_gpu_end_frame(k.f.dev));
            sf_read(&k.f);
            kp_same(&k, "the second window", 1);
        }
    }
    kp_destroy(&k);
}

/* More than the layer has space for: the oldest go, and what is drawn is right in each frame. */
static void run_kept_many(LnvGpuBackend backend)
{
    LnvRender2DDesc d = lnv_render2d_desc_default();
    KpFx k;
    int round, n;
    d.atlas_page_size = 256u;    /* four sheets of 128 x 128: each has space for about 40 of these */
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &d)) return;
    for (round = 0; round < 8; ++round) {
        KpScene s = {{0.0f, 0.0f}, 1.0f, 32 * round, 32, false};
        uint32_t now = 1u;
        (void)kp_expect(&k, 1.0f, &s);
        for (n = 0; n < 7; ++n) now = kp_frame(&k, 1.0f, &s, "one after the other");
        LNV_CHECK_EQ_U64(now, 0u);
    }
    {
        KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 255, false};     /* all at once */
        (void)kp_expect(&k, 1.0f, &s);
        for (n = 0; n < 9; ++n) (void)kp_frame(&k, 1.0f, &s, "too many");
        s.count = 32;                                        /* and afterwards few again */
        (void)kp_expect(&k, 1.0f, &s);
        for (n = 0; n < 8; ++n) (void)kp_frame(&k, 1.0f, &s, "few again");
        LNV_CHECK_EQ_U64(kp_triangles(k.f.r2d), 0u);
    }
    kp_destroy(&k);
}

/* The next sheet is full of what the GPU still draws: what comes then waits as it is, and is on the sheet as soon as that is free. */
static void run_kept_waits(LnvGpuBackend backend)
{
    LnvRender2DDesc d = lnv_render2d_desc_default();
    KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 8, false};
    KpFx k;
    uint32_t i, meshes = 0u, some;
    int n;
    d.atlas_page_size = 256u;    /* about 40 icons on a sheet */
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &d)) return;
    (void)kp_expect(&k, 1.0f, &s);
    for (n = 0; n < 3; ++n) (void)kp_frame(&k, 1.0f, &s, "few");
    LNV_CHECK(k.f.r2d->kept->has_page && k.f.r2d->kept->sheet == 0u);
    k.f.r2d->kept->sheets[1].frame = UINT64_MAX;
    s.count = 96;
    (void)kp_expect(&k, 1.0f, &s);
    for (n = 0; n < 4; ++n) some = kp_frame(&k, 1.0f, &s, "no sheet is free");
    LNV_CHECK(some > 0u);
    for (i = 0u; i < k.f.r2d->kept->used; ++i) meshes += k.f.r2d->kept->shapes[i].state == LNV_R2D_SHAPE_MESH ? 1u : 0u;
    LNV_CHECK_EQ_U64(meshes, 0u);
    k.f.r2d->kept->sheets[1].frame = 0u;
    for (n = 0; n < 2; ++n) (void)kp_frame(&k, 1.0f, &s, "it is free");
    LNV_CHECK_EQ_U64(kp_triangles(k.f.r2d), 0u);
    kp_destroy(&k);
}

static void kp_canvas(KpFx *k)
{
    LnvRender2DTarget rt;
    LnvCanvas *c = NULL;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = k->f.rt;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_render2d_begin(k->f.r2d, &rt, &c));
    LNV_CHECK_OK(lnv_render2d_end(k->f.r2d, c, NULL));
}

/* What has not come for a while is looked for once in a frame, however many canvases that has. */
static void run_kept_once(LnvGpuBackend backend)
{
    KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 16, false};
    KpFx k;
    uint32_t i, live;
    int n;
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL)) return;
    (void)kp_expect(&k, 1.0f, &s);
    for (n = 0; n < 12; ++n) (void)kp_frame(&k, 1.0f, &s, "icons");
    s.first = 100;
    s.count = 1;
    (void)kp_expect(&k, 1.0f, &s);
    (void)kp_frame(&k, 1.0f, &s, "another one");
    live = k.f.r2d->kept->live;
    LNV_CHECK_OK(lnv_gpu_begin_frame(k.f.dev, NULL));
    kp_canvas(&k);
    for (i = 0u; i < k.f.r2d->kept->used; ++i) k.f.r2d->kept->shapes[i].frame = 1u;
    kp_canvas(&k);
    LNV_CHECK_EQ_U64(k.f.r2d->kept->live, live);
    LNV_CHECK_OK(lnv_gpu_end_frame(k.f.dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(k.f.dev, NULL));
    kp_canvas(&k);
    LNV_CHECK_EQ_U64(k.f.r2d->kept->live, live - 1u);
    LNV_CHECK_OK(lnv_gpu_end_frame(k.f.dev));
    kp_destroy(&k);
}

typedef struct KpText {
    KpScene s;
    int slots;            /* that text asks for */
    LnvResult got;        /* for the last of them */
} KpText;

static void kp_draw_text(LnvCanvas *c, void *user)
{
    KpText *t = (KpText *)user;
    int i;
    t->got = LNV_OK;
    for (i = 0; i < t->slots; ++i) {      /* what lnv_canvas_draw_glyph_run does with a letter, but each takes a whole layer */
        uint8_t arr, ev_arr;
        uint16_t layer, x, y, ev_layer;
        uint32_t gen;
        bool evicted;
        t->got = lnv_r2d_atlas_alloc_glyph_slot_(c->r2d, LNV_R2D_ATLAS_FMT_A8, 250u, 250u, &arr, &layer, &x, &y, &gen, &evicted, &ev_arr, &ev_layer);
    }
    kp_draw(c, &t->s);
}

/* Text comes first: shapes get no layer where there are few, and give theirs back when text runs out. */
static void run_kept_text_first(LnvGpuBackend backend)
{
    LnvRender2DDesc d = lnv_render2d_desc_default();
    KpText t = {{{0.0f, 0.0f}, 1.0f, 0, 16, false}, 0, LNV_OK};
    KpFx k;
    uint32_t i;
    int n;
    d.atlas_page_size = 256u;
    d.atlas_max_arrays = 1u;
    d.atlas_layers = 2u;
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &d)) return;
    (void)kp_expect(&k, 1.0f, &t.s);
    for (n = 0; n < 4; ++n) LNV_CHECK(kp_frame(&k, 1.0f, &t.s, "a small atlas") > 0u);
    LNV_CHECK(!k.f.r2d->kept->has_page && k.f.r2d->kept->bytes > 0u);      /* the triangles are kept */

    lnv_render2d_destroy(k.f.r2d);
    k.f.r2d = NULL;
    d.atlas_layers = 4u;
    LNV_REQUIRE(lnv_render2d_create(k.f.dev, &d, &k.f.r2d) == LNV_OK);
    for (n = 0; n < 4; ++n) (void)kp_frame(&k, 1.0f, &t.s, "enough for all");
    LNV_CHECK(k.f.r2d->kept->has_page && kp_triangles(k.f.r2d) == 0u);
    t.slots = 3;
    LNV_CHECK_OK(sf_render(&k.f, 1.0f, kp_paper, kp_draw_text, &t));
    LNV_CHECK_OK(t.got);
    LNV_CHECK(!k.f.r2d->kept->give_up);
    t.slots = 4;
    for (n = 0; n < 6; ++n) {
        LNV_CHECK_OK(sf_render(&k.f, 1.0f, kp_paper, kp_draw_text, &t));
        if (n == 0) LNV_CHECK(t.got == LNV_ERR_LIMIT_EXCEEDED && k.f.r2d->kept->give_up);
        sf_read(&k.f);
        kp_same(&k, "text needs the atlas", 1);
    }
    LNV_CHECK_OK(t.got);
    LNV_CHECK(!k.f.r2d->kept->has_page && !k.f.r2d->kept->give_up);
    for (i = 0u; i < k.f.r2d->kept->used; ++i) LNV_CHECK(k.f.r2d->kept->shapes[i].state != LNV_R2D_SHAPE_SPRITE);   /* letters are there now */
    LNV_CHECK(k.f.r2d->kept->page_after > lnv_gpu_current_frame(k.f.dev) + 1000u);
    for (n = 0; n < 6; ++n) (void)kp_frame(&k, 1.0f, &t.s, "without a layer");
    LNV_CHECK(!k.f.r2d->kept->has_page && k.f.r2d->kept->bytes > 0u);
    kp_destroy(&k);
}

/* Two paths with one key: nobody finds such by chance, but somebody could make them. */
static void run_kept_same_key(LnvGpuBackend backend)
{
    KpFx k;
    KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 16, true};
    uint32_t i, kept = 0u;
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL)) return;
    (void)kp_expect(&k, 1.0f, &s);
    for (i = 0u; i < 3u; ++i) (void)kp_frame(&k, 1.0f, &s, "before");
    for (i = 0u; i < k.f.r2d->kept->used; ++i) {
        LnvR2dKeptShape_ *e = &k.f.r2d->kept->shapes[i];
        if (e->mem == NULL) continue;
        ((unsigned char *)e->mem)[sizeof(LnvR2dShapeHead_) + 5u] ^= 1u;       /* it was made of another path; and draws something else */
        if (e->state == LNV_R2D_SHAPE_MESH) e->count = 1u;
        else e->x = e->y = 0u;
        kept++;
    }
    LNV_CHECK(kept >= 12u);
    for (i = 0u; i < 3u; ++i) LNV_CHECK(kp_frame(&k, 1.0f, &s, "another path with the same key") > 500u);
    kp_destroy(&k);
}

/* Every allocation fails once, in the frame that sees the shapes first, and in the one that keeps them. */
static void run_kept_memory(LnvGpuBackend backend)
{
    KpFx k;
    KpScene s = {{0.0f, 0.0f}, 1.0f, 0, 24, true};
    int stage, i, n;
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL)) return;
    (void)kp_expect(&k, 1.0f, &s);
    for (stage = 0; stage < 2; ++stage) {
        int without = 0, failed = 0;
        uint32_t best = 0u;
        for (i = 0; i < 160; i += sf_failure_step(backend, 9)) {
            LnvResult r;
            uint32_t now = 0u;
            lnv_render2d_destroy(k.f.r2d);
            k.f.r2d = NULL;
            LNV_REQUIRE(lnv_render2d_create(k.f.dev, NULL, &k.f.r2d) == LNV_OK);
            for (n = 0; n < stage; ++n) (void)kp_frame(&k, 1.0f, &s, "before");
            lnv_tracking_allocator_fail_after(&k.f.tracker, i);
            r = sf_render(&k.f, 1.0f, kp_paper, kp_draw, &s);
            lnv_tracking_allocator_fail_after(&k.f.tracker, -1);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
            if (r == LNV_OK) {
                now = kp_triangles(k.f.r2d);
                sf_read(&k.f);
                kp_same(&k, "without some memory", 1);
            }
            failed += r != LNV_OK;
            for (n = 0; n < 3; ++n) best = kp_frame(&k, 1.0f, &s, "afterwards");    /* what is not kept now is kept later */
            if (r == LNV_OK && (stage == 0 || now == best)) break;
            without += r == LNV_OK;
        }
        LNV_CHECK(i < 160 && (failed > 0 || sf_failure_step(backend, 9) > 1));      /* not each of them is tried with every device */
        if (stage == 1) LNV_CHECK(without > 3);
    }
    /* What was on the device is lost with it. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(k.f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(k.f.dev));
    {
        const uint32_t all = kp_frame(&k, 1.0f, &s, "after the loss of the device");
        const uint32_t next = kp_frame(&k, 1.0f, &s, "and in the next frame");
        LNV_CHECK(next < all);
        LNV_CHECK_EQ_U64(kp_frame(&k, 1.0f, &s, "and then"), next);
    }
    kp_destroy(&k);
}

static void kp_draw_large(LnvCanvas *c, void *user)
{
    const int first = *(const int *)user;
    static LnvVec2 points[4096];
    static LnvPathVerb verbs[4097];
    LnvPathData p;
    const LnvPaint paint = lnv_paint_solid(lnv_color8(20u, 60u, 200u, 40u));
    int n, i;
    p.verbs = verbs;
    p.points = points;
    p.verb_count = 4097u;
    p.point_count = 4096u;
    for (n = first; n < first + 24; ++n) {
        for (i = 0; i < 4096; ++i) {
            const double a = 6.283185307179586 * (double)i / 4096.0, r = 40.0 + 12.0 * sin(a * (double)(150 + n));
            verbs[i] = (LnvPathVerb)(i == 0 ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            points[i] = lnv_vec2((float)(80.0 + r * cos(a)), (float)(60.0 + r * sin(a)));
        }
        verbs[4096] = LNV_PATH_CLOSE;
        lnv_canvas_fill_path(c, &p, LNV_FILL_NONZERO, &paint);
    }
}

/* Large shapes stay below the limit for all of them together, and the ones of before make room. */
static void run_kept_limit(LnvGpuBackend backend)
{
    KpFx k;
    int n, first = 0;
    size_t most = 0u;
    uint32_t live;
    if (!kp_init(&k, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL)) return;
    LNV_CHECK_OK(sf_render(&k.f, 1.0f, kp_paper, kp_draw_large, &first));
    sf_read(&k.f);
    memcpy(k.want, k.f.px, (size_t)SF_PITCH * SF_H);
    for (n = 0; n < 4; ++n) {
        LNV_CHECK_OK(sf_render(&k.f, 1.0f, kp_paper, kp_draw_large, &first));
        if (k.f.r2d->kept->bytes > most) most = k.f.r2d->kept->bytes;
    }
    sf_read(&k.f);
    kp_same(&k, "large shapes", 24);
    LNV_CHECK(most > LNV_R2D_KEPT_BYTES / 2u && most <= LNV_R2D_KEPT_BYTES);
    live = k.f.r2d->kept->live;
    first = 100;
    for (n = 0; n < 6; ++n) LNV_CHECK_OK(sf_render(&k.f, 1.0f, kp_paper, kp_draw_large, &first));
    LNV_CHECK(k.f.r2d->kept->bytes > LNV_R2D_KEPT_BYTES / 2u && k.f.r2d->kept->bytes <= LNV_R2D_KEPT_BYTES && k.f.r2d->kept->live <= live);
    kp_destroy(&k);
}

#define DEFINE_KEPT_SUITE(name, backend_enum)                                                        \
    static void kp_##name##_shapes(void) { run_kept_shapes(backend_enum, LNV_GPU_FORMAT_RGBA8_UNORM); }           \
    static void kp_##name##_linear(void) { run_kept_shapes(backend_enum, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB); }      \
    static void kp_##name##_changes(void) { run_kept_changes(backend_enum); }                        \
    static void kp_##name##_windows(void) { run_kept_windows(backend_enum); }                        \
    static void kp_##name##_many(void) { run_kept_many(backend_enum); }                              \
    static void kp_##name##_waits(void) { run_kept_waits(backend_enum); }                            \
    static void kp_##name##_once(void) { run_kept_once(backend_enum); }                              \
    static void kp_##name##_text_first(void) { run_kept_text_first(backend_enum); }                  \
    static void kp_##name##_same_key(void) { run_kept_same_key(backend_enum); }                      \
    static void kp_##name##_memory(void) { run_kept_memory(backend_enum); }                          \
    static void kp_##name##_limit(void) { run_kept_limit(backend_enum); }                            \
    LNV_TEST_SUITE(render2d_kept_##name) = {                                                         \
        {"render2d." #name ".kept_shapes", kp_##name##_shapes},                                      \
        {"render2d." #name ".kept_shapes_linear", kp_##name##_linear},                               \
        {"render2d." #name ".kept_changes", kp_##name##_changes},                                    \
        {"render2d." #name ".kept_windows", kp_##name##_windows},                                    \
        {"render2d." #name ".kept_many", kp_##name##_many},                                          \
        {"render2d." #name ".kept_waits", kp_##name##_waits},                                        \
        {"render2d." #name ".kept_once", kp_##name##_once},                                          \
        {"render2d." #name ".kept_text_first", kp_##name##_text_first},                              \
        {"render2d." #name ".kept_same_key", kp_##name##_same_key},                                  \
        {"render2d." #name ".kept_memory", kp_##name##_memory},                                      \
        {"render2d." #name ".kept_limit", kp_##name##_limit},                                        \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_kept_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_KEPT_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_KEPT_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_KEPT_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_KEPT_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_KEPT_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
#else
typedef int kp_nothing_to_test;   /* a file must not be empty */
#endif
