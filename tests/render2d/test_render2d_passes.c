/*
 * Lunivect Render2D tests - passes that are drawn side by side in one texture (T6-REF-02, src/render2d/passes.c): the same picture as
 * when each has a texture for itself, for random canvases with layers, filters, clips, glass and everything else that has a pass; and
 * how many there are, and how much memory they take. Which can go together is tested without a GPU in test_pass_plan.c.
 * SPDX-License-Identifier: MIT
 */
#include "styles_fixture.h"
#include "lunivect/render2d_effects.h"

#if defined(LNV_TEST_RENDER2D_INTERNAL)
#include "render2d_internal.h"

static const bool ps_filters = LNV_RENDER2D_HAS_FILTERS != 0;

enum { PS_KINDS = 12, PS_OPS = 19 };

typedef struct PsCase {
    uint32_t seed;
    uint32_t count;
    int only;              /* that kind of thing, -1 = all of them */
    int op;                /* that filter, -1 = any */
    uint64_t kinds, ops;   /* what was drawn */
    LnvGpuTexture wide;    /* not null: drawn into this one with colours beyond sRGB, and then converted */
} PsCase;

static uint32_t ps_seed;

static uint32_t ps_next(uint32_t below)
{
    ps_seed = ps_seed * 1664525u + 1013904223u;
    return (ps_seed >> 12) % below;
}

static float ps_float(float lo, float hi) { return lo + (hi - lo) * (float)ps_next(10001u) / 10000.0f; }

static LnvVec2 ps_point(float x0, float x1, float y0, float y1)
{
    const float x = ps_float(x0, x1), y = ps_float(y0, y1);
    return lnv_vec2(x, y);
}

static LnvColor8 ps_color(uint8_t least)
{
    const uint32_t r = ps_next(256u), g = ps_next(256u), b = ps_next(256u);
    return lnv_color8((uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)(least + ps_next(256u - least)));
}

static LnvFilterOp ps_filter(PsCase *k, LnvRect box)
{
    const uint32_t what = k->op >= 0 ? (uint32_t)k->op : ps_next(PS_OPS);
    LnvFilterOp f = lnv_filter_blur(ps_float(0.3f, 4.0f));
    LnvVec2 a = ps_point(box.x, box.x + box.w, box.y, box.y + box.h), b = ps_point(box.x, box.x + box.w, box.y, box.y + box.h);
    const LnvVec2 by = ps_point(-5.0f, 5.0f, -5.0f, 5.0f);
    const float sigma = ps_next(4u) == 0u ? 0.0f : ps_float(0.4f, 12.0f), amount = ps_float(0.2f, 1.0f);
    const LnvColor8 color = ps_color(60u);
    k->ops |= 1ull << what;
    switch (what) {
    case 0: break;
    case 1: f = lnv_filter_blur(ps_float(4.0f, 30.0f)); break;
    case 2:
        f.u.blur.sigma_y = ps_float(0.0f, 9.0f);
        f.u.blur.tile_mode = 1u + ps_next(3u);
        break;
    case 3: f = lnv_filter_drop_shadow(by, sigma, color); break;
    case 4:
        f = lnv_filter_drop_shadow(by, sigma, color);
        f.u.shadow.spread = ps_float(-4.0f, 6.0f);
        f.u.shadow.flags = ps_next(2u) == 0u ? LNV_FILTER_SHADOW_ONLY : 0u;
        break;
    case 5: f = lnv_filter_inner_shadow(by, sigma, color); break;
    case 6: f = lnv_filter_saturate(ps_float(0.0f, 1.2f)); break;
    case 7:
        memset(&f, 0, sizeof(f));
        f.kind = LNV_FILTER_MORPHOLOGY;
        f.u.morphology.radius_x = ps_float(0.0f, 6.0f);
        f.u.morphology.radius_y = ps_float(0.0f, 3.0f);
        if (ps_next(2u) == 0u) {
            f.u.morphology.radius_x = -0.4f * f.u.morphology.radius_x;
            f.u.morphology.radius_y = -0.4f * f.u.morphology.radius_y;
        }
        break;
    case 8: f = lnv_filter_outline(ps_float(0.5f, 7.0f), color); break;
    case 9:
        f = lnv_filter_outline(ps_float(0.5f, 5.0f), color);
        f.u.outline.inner = ps_float(0.5f, 5.0f);
        f.u.outline.flags = ps_next(2u) == 0u ? LNV_FILTER_OUTLINE_ONLY : 0u;
        break;
    case 10: f = lnv_filter_fade(a, lnv_vec2(b.x + 3.0f, b.y)); break;
    case 11: f = lnv_filter_noise(ps_float(0.02f, 0.2f)); break;
    case 12: f = lnv_filter_bloom(ps_float(2.0f, 30.0f), ps_float(0.2f, 0.8f)); break;
    case 13: f = lnv_filter_duotone(ps_color(255u), ps_color(255u)); break;
    case 14: f = lnv_effect_vignette(amount, 0.4f, 0.6f, color); break;
    case 15: f = lnv_effect_progressive_blur(a, lnv_vec2(b.x + 5.0f, b.y), 0.0f, 6.0f); break;
    case 16: f = lnv_effect_sharpen(amount, 1.0f + sigma * 0.2f); break;
    case 17: f = lnv_effect_wave(0.3f, 2.0f, 9.0f, amount); break;
    default: f = lnv_effect_pixelate(ps_float(2.0f, 8.0f)); break;
    }
    return f;
}

static LnvCornerRadii ps_radii(float r)
{
    LnvCornerRadii all;
    all.top_left = all.top_right = all.bottom_right = all.bottom_left = r;
    return all;
}

static void ps_content(LnvCanvas *c, LnvRect box)
{
    LnvGradientStop stops[2];
    LnvPaint paint;
    LnvRect in = lnv_rect(box.x + 0.2f * box.w, box.y + 0.25f * box.h, 0.4f * box.w, 0.5f * box.h);
    LnvVec2 at;
    float r;
    uint32_t i;
    stops[0].offset = 0.0f;
    stops[0].color = ps_color(200u);
    stops[1].offset = 1.0f;
    stops[1].color = ps_color(120u);
    memset(&paint, 0, sizeof(paint));
    paint.kind = LNV_PAINT_LINEAR_GRADIENT;
    paint.p0 = lnv_vec2(box.x, box.y);
    paint.p1 = lnv_vec2(box.x + box.w, box.y + box.h);
    paint.stops = stops;
    paint.stop_count = 2u;
    lnv_canvas_fill_rounded_rect(c, box, ps_radii(ps_float(0.0f, 9.0f)), &paint);
    for (i = 0u; i < 2u; ++i) {
        paint = lnv_paint_solid(ps_color(150u));
        at = ps_point(in.x, in.x + in.w, in.y, in.y + in.h);
        r = ps_float(1.0f, 6.0f);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(at.x - r, at.y - r, 2.0f * r, 2.0f * r), ps_radii(r), &paint);
    }
}

/* One of the things on the page: a layer with something, clipped, tilted, or glass over what is there already. */
static void ps_thing(LnvCanvas *c, PsCase *k, int depth)
{
    const uint32_t what = k->only >= 0 && depth == 0 ? (uint32_t)k->only : ps_next(PS_KINDS);
    const LnvVec2 at = ps_point(-8.0f, 130.0f, -8.0f, 95.0f), size = ps_point(6.0f, 44.0f, 6.0f, 36.0f);
    const LnvRect box = lnv_rect(at.x, at.y, size.x, size.y);
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvFilterOp ops[3];
    uint32_t i;
    const uint32_t n = 1u + ps_next(3u) * ps_next(2u);
    for (i = 0u; i < 3u; ++i) ops[i] = ps_filter(k, box);
    k->kinds |= 1ull << what;
    l.bounds = box;
    if (ps_filters) {
        l.filters = ops;
        l.filter_count = n;
    }
    switch (what) {
    default:   /* 0 .. 3 */
        l.opacity = what == 3u ? ps_float(0.3f, 1.0f) : 1.0f;
        if (what == 2u) l.blend = 1u + ps_next(3u);
        lnv_canvas_push_layer(c, &l);
        ps_content(c, box);
        if (depth < 2 && ps_next(3u) == 0u) ps_thing(c, k, depth + 1);
        lnv_canvas_pop(c);
        break;
    case 4:
        l.filter_count = 0u;
        l.opacity = 0.6f;
        lnv_canvas_push_layer(c, &l);
        ps_content(c, box);
        if (depth < 2) ps_thing(c, k, depth + 1);
        lnv_canvas_pop(c);
        break;
    case 5: {
        LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_QUAD_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 points[4];
        LnvPathData path;
        points[0] = lnv_vec2(box.x, box.y + box.h);
        points[1] = lnv_vec2(box.x + 0.3f * box.w, box.y - 0.5f * box.h);
        points[2] = lnv_vec2(box.x + box.w, box.y + 0.6f * box.h);
        points[3] = lnv_vec2(box.x + 0.7f * box.w, box.y + box.h);
        memset(&path, 0, sizeof(path));
        path.verbs = verbs;
        path.verb_count = 4u;
        path.points = points;
        path.point_count = 4u;
        lnv_canvas_push_clip_path(c, &path, LNV_FILL_NONZERO);
        ps_content(c, box);
        if (depth < 2 && ps_next(2u) == 0u) ps_thing(c, k, depth + 1);
        ps_content(c, lnv_rect(box.x, box.y, 0.5f * box.w, box.h));
        lnv_canvas_pop(c);
        break;
    }
    case 6: {   /* a clip in a clip: the outer one is a mask as well */
        lnv_canvas_push_clip_rounded_rect(c, box, ps_radii(7.0f));
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(box.x + 3.0f, box.y - 2.0f, box.w, box.h), ps_radii(9.0f));
        ps_content(c, box);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        break;
    }
    case 7: {
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        b.rect = box;
        b.radii = ps_radii(5.0f);
        b.filters = ops;
        b.filter_count = n;
        b.opacity = ps_float(0.5f, 1.0f);
        if (ps_filters) lnv_canvas_draw_backdrop(c, &b);
        break;
    }
    case 8: {
        LnvCanvasGlass g = lnv_canvas_glass_default();
        LnvGlassShape shape;
        shape.rect = box;
        shape.radii = ps_radii(6.0f);
        g.shapes = &shape;
        g.shape_count = 1u;
        g.bevel = 5.0f;
        g.filters = ops;
        g.filter_count = ps_next(2u) == 0u ? 0u : 1u;
        ops[0] = lnv_filter_blur(ps_float(1.0f, 9.0f));
        if (ps_filters) lnv_canvas_draw_glass(c, &g);
        break;
    }
    case 9: {
        LnvCanvasWarp w = lnv_canvas_warp_default();
        const LnvVec2 by = ps_point(-0.6f, 0.6f, -0.6f, 0.6f);
        const LnvMat4 m = lnv_mat4_tilt(lnv_vec2(box.x + 0.5f * box.w, box.y + 0.5f * box.h), by.x, by.y, 300.0f);
        w.matrix = &m;
        lnv_canvas_push_warp_layer(c, &l, &w);
        ps_content(c, box);
        lnv_canvas_pop(c);
        break;
    }
    case 10:
        l.blend = ps_filters ? 4u + ps_next(28u) : 0u;
        l.opacity = 0.8f;
        lnv_canvas_push_blend_layer(c, &l);
        ps_content(c, box);
        lnv_canvas_pop(c);
        break;
    case 11: {
        LnvInsets w = {4.0f, 0.0f, 9.0f, 6.0f};
        lnv_canvas_push_edge_fade(c, box, w);
        ps_content(c, box);
        lnv_canvas_pop(c);
        break;
    }
    }
}

static void ps_draw(LnvCanvas *c, void *user)
{
    PsCase *k = (PsCase *)user;
    uint32_t i;
    ps_seed = k->seed;
    ps_content(c, lnv_rect(-5.0f, -5.0f, 170.0f, 130.0f));
    for (i = 0u; i < k->count; ++i) ps_thing(c, k, 0);
}

static LnvResult ps_render(SfFx *f, float scale, LnvColor8 clear, PsCase *k)
{
    LnvRender2DOutputDesc d = lnv_render2d_output_desc_default();
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvResult r;
    if (k->wide.id == 0u) return sf_render(f, scale, clear, ps_draw, k);
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = k->wide;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = clear;
    t.content_scale = scale;
    t.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
    t.white_nits = 203.0f;
    t.headroom = 4.0f;
    d.source = k->wide;
    d.target = f->rt;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    r = lnv_render2d_begin(f->r2d, &t, &c);
    if (r == LNV_OK) {
        LnvResult err;
        ps_draw(c, k);
        err = lnv_canvas_error(c);
        r = lnv_render2d_end(f->r2d, c, NULL);
        if (err != LNV_OK) r = err;
    }
    if (r == LNV_OK) r = lnv_render2d_output(f->r2d, NULL, &d);
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    return r;
}

/* The canvas twice, and whether something was saved. A step in the middle may differ by one of 255, where a sample lies between texels;
 * most often that is all that is seen. What comes after can make more of it: an outline begins where there is anything at all, so that
 * the far end of a blur, 0 or 1 of 255, moves it. *io_more: components that differ by more than one. */
static bool ps_compare(SfFx *f, unsigned char *apart, float scale, LnvColor8 clear, PsCase *k, const char *what, uint32_t *io_more)
{
    LnvRender2DStats one = lnv_render2d_stats_init(), all = lnv_render2d_stats_init();
    uint32_t x, y, more = 0u;
    int most = 0;
    f->r2d->passes_apart = true;
    LNV_CHECK_OK(ps_render(f, scale, clear, k));
    lnv_render2d_stats(f->r2d, &one);
    sf_read(f);
    memcpy(apart, f->px, (size_t)SF_PITCH * SF_H);
    f->r2d->passes_apart = false;
    LNV_CHECK_OK(ps_render(f, scale, clear, k));
    lnv_render2d_stats(f->r2d, &all);
    sf_read(f);
    for (y = 0u; y < SF_H; ++y) {
        for (x = 0u; x < SF_W * 4u; ++x) {
            const int d = abs((int)apart[y * SF_PITCH + x] - (int)f->px[y * SF_PITCH + x]);
            more += d > 1 ? 1u : 0u;
            if (d > most) most = d;
        }
    }
    *io_more += more;
    if (more > 200u) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %u components differ, by up to %d (seed %u, %u things, scale %.2f)", what, (unsigned)more, most,
                       (unsigned)k->seed, (unsigned)k->count, (double)scale);
    }
    LNV_CHECK(one.layers == all.layers && one.filter_passes == all.filter_passes && one.dropped_commands == 0u && all.dropped_commands == 0u);
    LNV_CHECK_EQ_INT(one.render_passes, 1u + one.layers + one.filter_passes);
    LNV_CHECK(all.render_passes <= one.render_passes);
    LNV_CHECK(all.layer_bytes <= one.layer_bytes + (one.layer_bytes / 4u > (4u << 20) ? one.layer_bytes / 4u : (4u << 20)));
    return all.render_passes < one.render_passes;
}

static void run_passes_together(LnvGpuBackend backend)
{
    static const LnvGpuFormat formats[2] = {LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB};
    unsigned char *apart = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    const uint32_t rounds = SF_ROUNDS(400u, 60u);
    PsCase k;
    SfFx f;
    uint32_t i, fmt, fewer = 0u, more = 0u, same = 0u;
    if (apart == NULL) return;
    memset(&k, 0, sizeof(k));
    for (fmt = 0u; fmt < 2u; ++fmt) {
        if (!sf_init(&f, backend, formats[fmt])) break;
        k.only = k.op = -1;
        for (i = 0u; i < rounds; ++i) {
            const float scale = i % 3u == 1u ? 1.5f : 1.0f;
            k.seed = 6151u * (i + 1u) + 104729u * fmt;
            k.count = 2u + i % 23u;
            fewer += ps_compare(&f, apart, scale, i % 2u == 0u ? lnv_color8(255, 255, 255, 255) : lnv_color8(0, 0, 0, 0), &k, "random", &more) ? 1u : 0u;
        }
        for (i = 0u; i < (uint32_t)PS_OPS && ps_filters; ++i) {   /* many with the same filter: what a page has */
            k.only = 0;
            k.op = (int)i;
            k.seed = 31u * i + 7u;
            k.count = 12u;
            LNV_CHECK(ps_compare(&f, apart, 1.0f, lnv_color8(255, 255, 255, 255), &k, "the same filter", &same));
        }
        sf_destroy(&f);
    }
    if (fmt == 2u) {
        /* One in 20000. A texture read a texel beside its place is thousands in every canvas. */
        if (more > rounds * 8u || same > (uint32_t)PS_OPS * 8u) {
            lnv_test_failf(__FILE__, __LINE__, "%u and %u components differ", (unsigned)more, (unsigned)same);
        }
        LNV_CHECK_EQ_U64(k.kinds, (1ull << PS_KINDS) - 1ull);
        LNV_CHECK_EQ_U64(k.ops, (1ull << PS_OPS) - 1ull);
        if (fewer * 10u < rounds * 2u * 8u) lnv_test_failf(__FILE__, __LINE__, "only %u of %u had fewer passes", (unsigned)fewer, (unsigned)rounds * 2u);
    }
    if (lnv_test_current_failed() || getenv("LNV_TEST_VERBOSE") != NULL) printf("  %u, %u components differ by more than 1\n", (unsigned)more, (unsigned)same);
    free(apart);
}

/* Colours in half floats: what lies between the passes is not nothing there unless it is made so. */
static void run_passes_wide(LnvGpuBackend backend)
{
    unsigned char *apart = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    const uint32_t rounds = SF_ROUNDS(100u, 24u);
    LnvGpuTextureDesc td;
    PsCase k;
    SfFx f;
    uint32_t i, fewer = 0u, more = 0u;
    if (apart == NULL) return;
    memset(&k, 0, sizeof(k));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = SF_W;
    td.height = SF_H;
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        k.only = k.op = -1;
        if (lnv_gpu_texture_create(f.dev, &td, NULL, &k.wide) == LNV_OK) {
            for (i = 0u; i < rounds; ++i) {
                k.seed = 4001u * (i + 1u);
                k.count = 6u + i % 14u;
                fewer += ps_compare(&f, apart, 1.0f, lnv_color8(255, 255, 255, 255), &k, "wide", &more) ? 1u : 0u;
            }
            LNV_CHECK(fewer * 10u >= rounds * 8u);
            if (more > rounds * 16u) lnv_test_failf(__FILE__, __LINE__, "%u components differ", (unsigned)more);
            if (getenv("LNV_TEST_VERBOSE") != NULL) printf("  %u components differ by more than 1\n", (unsigned)more);
            lnv_gpu_texture_destroy(f.dev, k.wide);
        } else {
            lnv_test_failf(__FILE__, __LINE__, "%s", lnv_context_last_error(f.ctx));
        }
        sf_destroy(&f);
    }
    free(apart);
}

static void ps_cards(LnvCanvas *c, const LnvFilterOp *op)
{
    const LnvPaint paper = lnv_paint_solid(lnv_color8(250, 250, 252, 255)), ink = lnv_paint_solid(lnv_color8(40, 90, 200, 255));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int i;
    l.filters = op;
    l.filter_count = 1u;
    for (i = 0; i < 24; ++i) {
        l.bounds = lnv_rect(60.0f + 300.0f * (float)(i % 6), 60.0f + 250.0f * (float)(i / 6), 240.0f, 160.0f);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rounded_rect(c, l.bounds, ps_radii(12.0f), &paper);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(l.bounds.x + 16.0f, l.bounds.y + 16.0f, 5.0f * (float)(i + 1), 24.0f), ps_radii(6.0f), &ink);
        lnv_canvas_pop(c);
    }
}

static LnvFilterOp ps_card_shadow(float sigma) { return lnv_filter_drop_shadow(lnv_vec2(0.0f, 4.0f), sigma, lnv_color8(0, 0, 0, 110)); }

static void ps_glass_panes(LnvCanvas *c)
{
    const LnvPaint paper = lnv_paint_solid(lnv_color8(250, 210, 120, 255));
    LnvCanvasGlass g = lnv_canvas_glass_default();
    LnvFilterOp op = lnv_filter_blur(6.0f);
    LnvGlassShape shape;
    int i;
    lnv_canvas_fill_rect(c, lnv_rect(200.0f, 100.0f, 1500.0f, 800.0f), &paper);
    shape.radii = ps_radii(16.0f);
    g.shapes = &shape;
    g.shape_count = 1u;
    g.filters = &op;
    g.filter_count = 1u;
    for (i = 0; i < 8; ++i) {
        shape.rect = lnv_rect(100.0f + 440.0f * (float)(i % 4), 160.0f + 420.0f * (float)(i / 4), 360.0f, 240.0f);
        lnv_canvas_draw_glass(c, &g);
    }
}

/* What the thing is for: a page of cards with shadows. The numbers are those of docs/decisions/2026-12-31-passes-together.md. */
static void run_passes_cards(LnvGpuBackend backend)
{
    static const float sigmas[2] = {8.0f, 24.0f};
    LnvGpuTexture page = {0u};
    LnvGpuTextureDesc td;
    SfFx f;
    uint32_t i, way;
    if (!ps_filters) return;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 1920u;
    td.height = 1080u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, NULL, &page));
        for (i = 0u; i < 2u && !lnv_test_current_failed(); ++i) {
            const LnvFilterOp shadow = ps_card_shadow(sigmas[i]);
            LnvRender2DStats st[2];
            for (way = 0u; way < 2u; ++way) {   /* each for itself, and together */
                LnvRender2DTarget t;
                LnvCanvas *c = NULL;
                memset(&t, 0, sizeof(t));
                t.size = (uint32_t)sizeof(t);
                t.texture = page;
                t.load = LNV_GPU_LOAD_CLEAR;
                t.content_scale = 1.0f;
                f.r2d->passes_apart = way == 0u;
                LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
                LNV_CHECK_OK(lnv_render2d_begin(f.r2d, &t, &c));
                if (c != NULL) ps_cards(c, &shadow);
                LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                st[way] = lnv_render2d_stats_init();
                lnv_render2d_stats(f.r2d, &st[way]);
            }
            if (getenv("LNV_TEST_VERBOSE") != NULL) {
                printf("  sigma %.0f: %u and %u render passes, %.2f and %.2f MiB in %u and %u textures\n", (double)sigmas[i], (unsigned)st[0].render_passes,
                       (unsigned)st[1].render_passes, (double)st[0].layer_bytes / 1048576.0, (double)st[1].layer_bytes / 1048576.0,
                       (unsigned)st[0].layer_textures, (unsigned)st[1].layer_textures);
            }
            LNV_CHECK(st[0].render_passes > 96u && st[1].render_passes <= 8u);
            LNV_CHECK(st[1].layer_bytes * 10u <= st[0].layer_bytes * 13u);
        }
        lnv_gpu_texture_destroy(f.dev, page);
        sf_destroy(&f);
    }
}

/* Frame after frame without waiting for the GPU, as in a window: the textures of the frame before are drawn into again, and the pictures
 * are those of a frame for itself. */
static void run_passes_queued(LnvGpuBackend backend)
{
    unsigned char *want[2];
    const LnvColor8 white = lnv_color8(255, 255, 255, 255);
    LnvGpuTexture page = {0u};
    LnvGpuTextureDesc td;
    PsCase k[2];
    SfFx f;
    uint32_t i, j, count = 0u;
    want[0] = (unsigned char *)malloc(2u * (size_t)SF_PITCH * SF_H);
    if (want[0] == NULL) return;
    want[1] = want[0] + (size_t)SF_PITCH * SF_H;
    memset(k, 0, sizeof(k));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 1920u;
    td.height = 1080u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        for (i = 0u; i < 2u; ++i) {
            k[i].only = k[i].op = -1;
            k[i].seed = 501u + i;
            k[i].count = 12u;
            LNV_CHECK_OK(sf_render(&f, 1.0f, white, ps_draw, &k[i]));
            sf_read(&f);
            memcpy(want[i], f.px, (size_t)SF_PITCH * SF_H);
        }
        for (i = 0u; i < 2u; ++i) {   /* the other picture before it, several times: what one leaves behind is not in the next */
            for (j = 0u; j < 9u; ++j) LNV_CHECK_OK(sf_render(&f, 1.0f, white, ps_draw, &k[(i + j) % 2u]));
            sf_read(&f);
            sf_expect_same(&f, want[i], "after others without waiting");
        }
        LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, NULL, &page));
        for (j = 0u; j < 3u && ps_filters; ++j) {
            static const char *const names[3] = {"24 cards with shadows", "24 cards with outlines", "8 panes of glass"};
            const LnvFilterOp op = j == 0u ? ps_card_shadow(8.0f) : lnv_filter_outline(2.0f, lnv_color8(20, 20, 40, 255));
            LnvRender2DStats st = lnv_render2d_stats_init();
            uint64_t bytes = 0u;
            lnv_render2d_destroy(f.r2d);
            f.r2d = NULL;
            LNV_CHECK_OK(lnv_render2d_create(f.dev, NULL, &f.r2d));
            if (f.r2d == NULL) break;
            for (i = 0u; i < 9u; ++i) {
                LnvRender2DTarget t;
                LnvCanvas *c = NULL;
                memset(&t, 0, sizeof(t));
                t.size = (uint32_t)sizeof(t);
                t.texture = page;
                t.load = LNV_GPU_LOAD_CLEAR;
                t.content_scale = 1.0f;
                LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
                LNV_CHECK_OK(lnv_render2d_begin(f.r2d, &t, &c));
                if (c != NULL && j < 2u) ps_cards(c, &op);
                if (c != NULL && j == 2u) ps_glass_panes(c);
                LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                if (i == 0u) count = f.r2d->layer_pool_count;
            }
            lnv_render2d_stats(f.r2d, &st);
            for (i = 0u; i < f.r2d->layer_pool_count; ++i) {
                const LnvR2dLayerTex_ *lt = &f.r2d->layer_pool[i];
                const LnvGpuFormatInfo *fi = lnv_gpu_format_info(lt->format);
                bytes += fi != NULL ? (uint64_t)lt->width * lt->height * fi->bytes_per_pixel : 0u;
            }
            if (getenv("LNV_TEST_VERBOSE") != NULL) {
                printf("  %s: %u render passes, %u textures with %.2f MiB in the pool after 9 frames, %u after one\n", names[j],
                       (unsigned)st.render_passes, (unsigned)f.r2d->layer_pool_count, (double)bytes / 1048576.0, (unsigned)count);
            }
            LNV_CHECK(count > 0u);
            LNV_CHECK_EQ_INT(f.r2d->layer_pool_count, count);
        }
        lnv_gpu_texture_destroy(f.dev, page);
        sf_destroy(&f);
    }
    free(want[0]);
}

/* Each allocation fails once: an error, and the next frame is whole. And the textures come back after the loss of the device. */
static void run_passes_memory(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    const LnvColor8 white = lnv_color8(255, 255, 255, 255);
    PsCase k;
    SfFx f;
    int i, failed = 0;
    /* A hundred allocations, and in software each round is five seconds: with Vulkan every fifth, with the other backends each of them. */
    const int step = backend == LNV_GPU_BACKEND_VULKAN ? SF_ROUNDS(5, 23) : 1;
    if (want == NULL) return;
    memset(&k, 0, sizeof(k));
    k.only = k.op = -1;
    k.seed = 77u;
    k.count = 14u;
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        LNV_CHECK_OK(sf_render(&f, 1.0f, white, ps_draw, &k));
        sf_read(&f);
        memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
        for (i = 0; i < 400; i += step) {
            LnvResult r;
            bool whole;
            lnv_render2d_destroy(f.r2d);
            f.r2d = NULL;
            if (lnv_render2d_create(f.dev, NULL, &f.r2d) != LNV_OK) break;
            lnv_tracking_allocator_fail_after(&f.tracker, i);
            r = sf_render(&f, 1.0f, white, ps_draw, &k);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            whole = sf_whole(&f, r);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
            if (whole) break;
            failed++;
            LNV_CHECK_OK(sf_render(&f, 1.0f, white, ps_draw, &k));
            sf_read(&f);
            sf_expect_same(&f, want, "after an error");
        }
        LNV_CHECK(i < 400 && failed > 0);
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_OK(sf_render(&f, 1.0f, white, ps_draw, &k));
        sf_read(&f);
        sf_expect_same(&f, want, "after the loss of the device");
        sf_destroy(&f);
    }
    free(want);
}

/* Things that do not touch each other, but for the glass, which is over the first two. Each needs textures in its own way. */
enum { PL_THINGS = 6, PL_INNER = 1 << PL_THINGS, PL_SETS = 2 << PL_THINGS };   /* PL_INNER: only the layer in the first thing is missing */

static LnvGpuTexture pl_table;   /* red to blue */

static void pl_thing(LnvCanvas *c, int which, bool inner)
{
    static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    const LnvPaint red = lnv_paint_solid(lnv_color8(210, 40, 30, 255)), blue = lnv_paint_solid(lnv_color8(20, 60, 200, 255));
    const LnvRect box = lnv_rect(6.0f + 50.0f * (float)(which % 3), 6.0f + 56.0f * (float)(which / 3), 40.0f, 40.0f);
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvFilterOp op, ops[2];
    l.bounds = box;
    switch (which) {
    case 0:   /* a layer in a layer */
        l.opacity = 0.7f;
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rounded_rect(c, box, ps_radii(6.0f), &red);
        l.bounds = lnv_rect(box.x + 8.0f, box.y + 8.0f, 20.0f, 20.0f);
        l.opacity = 0.5f;
        if (inner) {
            lnv_canvas_push_layer(c, &l);
            lnv_canvas_fill_rect(c, l.bounds, &blue);
            lnv_canvas_pop(c);
        }
        lnv_canvas_pop(c);
        break;
    case 1:   /* several steps, one after the other, and some that read two textures */
        ops[0] = lnv_filter_inner_shadow(lnv_vec2(2.0f, 3.0f), 3.0f, lnv_color8(255, 240, 0, 200));
        ops[1] = lnv_filter_drop_shadow(lnv_vec2(2.0f, 3.0f), 3.0f, lnv_color8(0, 0, 0, 160));
        if (ps_filters) {
            l.filters = ops;
            l.filter_count = 2u;
        }
        l.opacity = 0.9f;
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rounded_rect(c, box, ps_radii(6.0f), &blue);
        lnv_canvas_pop(c);
        break;
    case 2: {   /* a mask, and a layer behind it */
        LnvVec2 points[3];
        LnvPathData path;
        points[0] = lnv_vec2(box.x, box.y + box.h);
        points[1] = lnv_vec2(box.x + 0.4f * box.w, box.y);
        points[2] = lnv_vec2(box.x + box.w, box.y + 0.8f * box.h);
        memset(&path, 0, sizeof(path));
        path.verbs = verbs;
        path.verb_count = 4u;
        path.points = points;
        path.point_count = 3u;
        lnv_canvas_push_clip_path(c, &path, LNV_FILL_NONZERO);
        lnv_canvas_fill_rect(c, box, &red);
        lnv_canvas_pop(c);
        break;
    }
    case 3: {   /* reads what was drawn before, through a shader of its own */
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        op = lnv_filter_blur(4.0f);
        b.rect = lnv_rect(30.0f, 34.0f, 60.0f, 20.0f);
        b.radii = ps_radii(5.0f);
        b.filters = &op;
        b.filter_count = 1u;
        if (ps_filters) lnv_canvas_draw_backdrop(c, &b);
        break;
    }
    case 4: {
        LnvCanvasWarp w = lnv_canvas_warp_default();
        const LnvMat4 m = lnv_mat4_tilt(lnv_vec2(box.x + 0.5f * box.w, box.y + 0.5f * box.h), 0.4f, 0.3f, 300.0f);
        w.matrix = &m;
        if (ps_filters) {   /* its second texture is not that of a pass */
            op = lnv_filter_color_lut(pl_table, LNV_FILTER_LUT_GRADIENT);
            l.filters = &op;
            l.filter_count = 1u;
        }
        lnv_canvas_push_warp_layer(c, &l, &w);
        lnv_canvas_fill_rounded_rect(c, box, ps_radii(6.0f), &red);
        lnv_canvas_pop(c);
        break;
    }
    default:   /* two textures in one item */
        l.blend = ps_filters ? (uint32_t)LNV_CANVAS_BLEND_OVERLAY : 0u;
        l.opacity = 0.8f;
        lnv_canvas_push_blend_layer(c, &l);
        lnv_canvas_fill_rounded_rect(c, box, ps_radii(6.0f), &blue);
        lnv_canvas_pop(c);
        break;
    }
}

static void pl_draw(LnvCanvas *c, void *user)
{
    const uint32_t without = *(const uint32_t *)user;
    const LnvPaint page = lnv_paint_solid(lnv_color8(240, 230, 190, 255)), bar = lnv_paint_solid(lnv_color8(30, 120, 60, 255));
    int i;
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 160.0f, 104.0f), &page);
    lnv_canvas_fill_rect(c, lnv_rect(48.0f, 20.0f, 6.0f, 50.0f), &bar);   /* seen through the glass in any case */
    for (i = 0; i < PL_THINGS; ++i) {
        if ((without >> i & 1u) == 0u) pl_thing(c, i, (without & (uint32_t)PL_INNER) == 0u);
    }
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 112.0f, 160.0f, 8.0f), &bar);
}

static void pl_blob(SfFx *f, unsigned char *out)
{
    sf_read(f);
    memcpy(out, f->px, (size_t)SF_PITCH * SF_H);
}

/* Which things are missing in the picture that was drawn last; PL_SETS: it is none of `sets`. */
static uint32_t pl_missing(SfFx *f, const unsigned char *sets)
{
    uint32_t s, x, y;
    sf_read(f);
    for (s = 0u; s < (uint32_t)PL_SETS; ++s) {
        const unsigned char *want = sets + (size_t)s * SF_PITCH * SF_H;
        uint32_t off = 0u;
        bool same = true;
        for (y = 0u; y < SF_H && same; ++y) {
            for (x = 0u; x < SF_W * 4u && same; ++x) {
                const int d = abs((int)want[y * SF_PITCH + x] - (int)f->px[y * SF_PITCH + x]);
                off += d == 1 ? 1u : 0u;
                same = d <= 1 && off <= 16u;
            }
        }
        if (same) return s;
    }
    return (uint32_t)PL_SETS;
}

static int pl_said;

static void pl_log(void *user, const LnvLogRecord *rec)
{
    if (rec->message != NULL && strstr(rec->message, "no memory for the textures of some") != NULL) pl_said++;
    sf_log(user, rec);
}

/* A texture that cannot be made takes away what needs it, and nothing else. */
static void run_passes_lost(LnvGpuBackend backend)
{
    unsigned char *sets = (unsigned char *)malloc((size_t)PL_SETS * SF_PITCH * SF_H);
    const LnvColor8 white = lnv_color8(255, 255, 255, 255);
    const uint32_t all = ps_filters ? (1u << PL_THINGS) - 1u : 0x37u;   /* without filters there is no glass, and the blend mode is the ordinary one */
    uint32_t passes[PL_SETS], s, n, way, count = 0u, most = 0u, seen = 0u;
    static const uint8_t table[8] = {220u, 0u, 0u, 255u, 0u, 0u, 220u, 255u};
    LnvGpuTextureDesc td;
    LnvGpuTextureData texels;
    LnvRender2DStats st;
    PsCase k;
    SfFx f;
    if (sets == NULL) return;
    memset(&k, 0, sizeof(k));
    memset(&td, 0, sizeof(td));
    memset(&texels, 0, sizeof(texels));
    k.only = k.op = -1;
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        td.size = (uint32_t)sizeof(td);
        td.width = 2u;
        td.height = 1u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_SAMPLED;
        texels.data = table;
        texels.row_pitch = 8u;
        LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, &texels, &pl_table));
        f.sink.write = pl_log;
        pl_said = 0;
        f.r2d->passes_apart = true;
        for (s = 0u; s < (uint32_t)PL_SETS; ++s) {
            LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw, &s));
            st = lnv_render2d_stats_init();
            lnv_render2d_stats(f.r2d, &st);
            passes[s] = st.layers + st.filter_passes;
            pl_blob(&f, sets + (size_t)s * SF_PITCH * SF_H);
        }
        for (way = 0u; way < 2u && !lnv_test_current_failed(); ++way) {   /* 0: each pass has its own; 1: side by side */
            s = 0u;
            f.r2d->passes_apart = way == 0u;
            LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw, &s));
            LNV_CHECK_EQ_INT(pl_missing(&f, sets), 0u);
            count = f.r2d->textures_asked;
            most = f.r2d->layer_pool_count;
            LNV_CHECK(count >= 2u);
            for (n = 0u; n < 2u * count; ++n) {   /* only the nth, and from the nth on all of them */
                uint32_t missing, i, left = 0u;
                s = 0u;
                f.r2d->textures_fail_from = n / 2u;
                f.r2d->textures_fail = n % 2u == 0u ? 1u : UINT32_MAX;
                LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw, &s));
                st = lnv_render2d_stats_init();
                lnv_render2d_stats(f.r2d, &st);
                missing = pl_missing(&f, sets);
                if (missing == (uint32_t)PL_SETS) {
                    lnv_test_failf(__FILE__, __LINE__, "way %u, texture %u, %s: another picture", (unsigned)way, (unsigned)n / 2u,
                                   n % 2u == 0u ? "only that" : "and all after it");
                    break;
                }
                seen |= missing;
                for (i = 0u; i <= PL_THINGS; ++i) left += missing >> i & 1u;
                if (way == 1u && n % 2u == 0u) left = 0u;   /* one large texture: each pass gets its own instead */
                LNV_CHECK_EQ_INT(st.dropped_commands, left);
                LNV_CHECK_EQ_INT(missing != 0u, left != 0u);
                LNV_CHECK_EQ_INT(st.layers + st.filter_passes, passes[missing]);   /* nothing for what is not there */
                if (way == 0u) LNV_CHECK(f.r2d->layer_pool_count <= most);
                if (n == 1u) LNV_CHECK_EQ_INT(missing, all);
                for (i = 0u; i < f.r2d->layer_pool_count; ++i) LNV_CHECK(!f.r2d->layer_pool[i].in_use_in_canvas);
            }
            f.r2d->textures_fail = 0u;
            s = 0u;
            LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw, &s));
            LNV_CHECK_EQ_INT(pl_missing(&f, sets), 0u);
        }
        LNV_CHECK_EQ_INT(seen & all, all);
        /* Anything at all: no error, and nothing that a later frame remembers. */
        for (n = 0u; n < SF_ROUNDS(200u, 40u) && !lnv_test_current_failed(); ++n) {
            k.seed = 977u * (n + 1u);
            k.count = 3u + n % 15u;
            f.r2d->passes_apart = n % 3u == 0u;
            f.r2d->textures_fail_from = n * 7u % 11u;
            f.r2d->textures_fail = 1u + n % 4u;
            LNV_CHECK_OK(ps_render(&f, 1.0f, white, &k));
        }
        f.r2d->textures_fail = 0u;
        f.r2d->passes_apart = false;
        s = 0u;
        LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw, &s));
        LNV_CHECK_EQ_INT(pl_missing(&f, sets), 0u);
        /* The large textures that were made before one could not be are not kept. */
        for (way = 0u; way < 3u && !lnv_test_current_failed(); ++way) {   /* 0: each has its own; 1, 2: together, and then the last one fails */
            lnv_render2d_destroy(f.r2d);
            f.r2d = NULL;
            if (lnv_render2d_create(f.dev, NULL, &f.r2d) != LNV_OK) break;
            s = 0u;
            f.r2d->passes_apart = way == 0u;
            if (way == 2u) {
                f.r2d->textures_fail_from = count - 1u;
                f.r2d->textures_fail = 1u;
            }
            LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw, &s));
            count = f.r2d->textures_asked;
            if (way == 0u) most = f.r2d->layer_pool_count;
            if (way == 1u) LNV_CHECK(count >= 2u);
            if (way == 2u) LNV_CHECK_EQ_INT(f.r2d->layer_pool_count, most);
        }
        /* Said once, not in every frame. */
        LNV_CHECK_EQ_INT(pl_said, 1);
        lnv_gpu_texture_destroy(f.dev, pl_table);
        sf_destroy(&f);
    }
    free(sets);
}

static void pl_draw_replay_child(LnvCanvas *c, void *user)
{
    LnvFilterOp op = lnv_filter_blur(8.0f);
    LnvCanvasLayer outer = lnv_canvas_layer_default();
    LnvCanvasLayer inner = lnv_canvas_layer_default();
    LnvCanvasLayer survivor = lnv_canvas_layer_default();
    LnvPaint red = lnv_paint_solid(lnv_color8(220, 40, 40, 255));
    LnvPaint blue = lnv_paint_solid(lnv_color8(40, 80, 220, 255));
    (void)user;
    /* Keep one unrelated active pass so r2d_try_to_place retries with x.count > 0 after outer loses its texture. */
    survivor.bounds = lnv_rect(90.0f, 10.0f, 50.0f, 50.0f);
    survivor.opacity = 0.7f;
    lnv_canvas_push_layer(c, &survivor);
    lnv_canvas_fill_rect(c, lnv_rect(94.0f, 14.0f, 40.0f, 40.0f), &blue);
    lnv_canvas_pop(c);

    op.u.blur.tile_mode = LNV_FILTER_TILE_REPEAT;
    outer.bounds = lnv_rect(0.0f, 0.0f, 2000.0f, 2000.0f);
    outer.filters = &op;
    outer.filter_count = 1u;
    lnv_canvas_push_layer(c, &outer);
    inner.bounds = lnv_rect(10.0f, 10.0f, 60.0f, 60.0f);
    inner.opacity = 0.5f;
    lnv_canvas_push_layer(c, &inner);
    lnv_canvas_fill_rect(c, lnv_rect(14.0f, 14.0f, 50.0f, 50.0f), &red);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* Texture OOM on a replay_only REPEAT-blur layer containing a child pass must deactivate the replay_only
 * pass and clear refs to deactivated child passes before retrying placement (no UINT32_MAX index OOB). */
static void run_passes_lost_replay(LnvGpuBackend backend)
{
    const LnvColor8 white = lnv_color8(255, 255, 255, 255);
    SfFx f;
    uint32_t count, n;
    if (!ps_filters) return;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    f.sink.write = pl_log;
    f.r2d->passes_apart = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw_replay_child, NULL));
    count = f.r2d->textures_asked;
    LNV_CHECK(count >= 2u);
    for (n = 0u; n < 2u * count && !lnv_test_current_failed(); ++n) {
        uint32_t i;
        f.r2d->textures_fail_from = n / 2u;
        f.r2d->textures_fail = n % 2u == 0u ? 1u : UINT32_MAX;
        LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw_replay_child, NULL));
        for (i = 0u; i < f.r2d->layer_pool_count; ++i) LNV_CHECK(!f.r2d->layer_pool[i].in_use_in_canvas);
    }
    f.r2d->textures_fail = 0u;
    LNV_CHECK_OK(sf_render(&f, 1.0f, white, pl_draw_replay_child, NULL));
    sf_destroy(&f);
}

#define DEFINE_PASSES_SUITE(name, backend_enum)                                                      \
    static void ps_##name##_together(void) { run_passes_together(backend_enum); }                    \
    static void ps_##name##_wide(void) { run_passes_wide(backend_enum); }                            \
    static void ps_##name##_cards(void) { run_passes_cards(backend_enum); }                          \
    static void ps_##name##_memory(void) { run_passes_memory(backend_enum); }                        \
    static void ps_##name##_queued(void) { run_passes_queued(backend_enum); }                        \
    static void ps_##name##_lost(void) { run_passes_lost(backend_enum); }                            \
    static void ps_##name##_lost_replay(void) { run_passes_lost_replay(backend_enum); }              \
    LNV_TEST_SUITE(render2d_passes_##name) = {                                                       \
        {"render2d." #name ".passes_together", ps_##name##_together},                                \
        {"render2d." #name ".passes_wide", ps_##name##_wide},                                        \
        {"render2d." #name ".passes_cards", ps_##name##_cards},                                      \
        {"render2d." #name ".passes_memory", ps_##name##_memory},                                    \
        {"render2d." #name ".passes_queued", ps_##name##_queued},                                    \
        {"render2d." #name ".passes_lost", ps_##name##_lost},                                        \
        {"render2d." #name ".passes_lost_replay", ps_##name##_lost_replay},                          \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_passes_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_PASSES_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_PASSES_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_PASSES_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_PASSES_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_PASSES_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
#endif /* LNV_TEST_RENDER2D_INTERNAL */
