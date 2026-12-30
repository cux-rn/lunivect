/*
 * Lunivect Render2D + Text tests - lnv_canvas_draw_text_layout_ex (RFC-0048 §2 & §5).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/gpu.h"

#if defined(LNV_HAS_TEXT)

#define SF_W 160
#define SF_H 120
#define SF_PITCH 1280u     /* 160 pixels of half floats */
#include "styles_fixture.h"

#include "lunivect/render2d_text.h"
#include "test_synth_font.h"
#include "test_color_fonts.h"

typedef struct TexFx {
    SfFx sf;
    LnvTextEngine *eng;
    LnvFontCollection *col;
    uint8_t *ttf;
    uint8_t *colr_ttf;
} TexFx;

static void tex_destroy(TexFx *t);

static bool tex_init_as(TexFx *t, LnvGpuBackend backend, LnvGpuFormat fmt)
{
    LnvFontSource src[2];
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    size_t sz0 = 0u, sz1 = 0u;

    memset(t, 0, sizeof(*t));
    if (!sf_init(&t->sf, backend, fmt)) return false;
    if (lnv_text_engine_create(t->sf.ctx, NULL, &t->eng) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_text_engine_create failed");
        tex_destroy(t);
        return false;
    }
    t->ttf = lnv_build_synth_multiscript_ttf("TexFont", &sz0);
    t->colr_ttf = lnv_build_synth_colrv1_ttf("TexColr", &sz1);
    if (t->ttf == NULL || t->colr_ttf == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "synth font build failed");
        tex_destroy(t);
        return false;
    }
    memset(src, 0, sizeof(src));
    src[0].data = t->ttf;
    src[0].data_size = sz0;
    src[1].data = t->colr_ttf;
    src[1].data_size = sz1;
    fcd.sources = src;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(t->eng, &fcd, &t->col) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_font_collection_create failed");
        tex_destroy(t);
        return false;
    }
    return true;
}

static bool tex_init(TexFx *t, LnvGpuBackend backend) { return tex_init_as(t, backend, LNV_GPU_FORMAT_RGBA8_UNORM); }

static void tex_destroy(TexFx *t)
{
    if (t->col != NULL) lnv_font_collection_release(t->col);
    if (t->eng != NULL) lnv_text_engine_destroy(t->eng);
    free(t->ttf);
    free(t->colr_ttf);
    sf_destroy(&t->sf);
}

static LnvTextLayout *tex_layout(TexFx *t, const char *text, const char *family, float size, LnvColor8 color,
                                 LnvTextDecorationLine deco, LnvColor8 deco_color)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly = NULL;

    memset(&st, 0, sizeof(st));
    st.font.family = family;
    st.size = size;
    st.color = color;
    st.decoration = deco;
    st.decoration_color = deco_color;
    ld.fonts = t->col;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    if (lnv_text_layout_create(t->eng, &ld, &ly) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_text_layout_create failed");
        return NULL;
    }
    return ly;
}

typedef struct TexDrawCtx {
    const LnvTextLayout *ly;
    LnvVec2 origin;
    const LnvTextDrawDesc *desc;
    bool use_plain;
} TexDrawCtx;

static void tex_draw_cb(LnvCanvas *c, void *user)
{
    const TexDrawCtx *d = (const TexDrawCtx *)user;
    if (d->use_plain) {
        lnv_canvas_draw_text_layout(c, d->ly, d->origin);
    } else {
        lnv_canvas_draw_text_layout_ex(c, d->ly, d->origin, d->desc);
    }
}

static void tex_noop_change(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change)
{
    uint32_t *calls = (uint32_t *)user;
    (void)piece;
    LNV_CHECK(io_change->offset.x == 0.0f && io_change->offset.y == 0.0f);
    LNV_CHECK(io_change->scale.x == 1.0f && io_change->scale.y == 1.0f);
    LNV_CHECK(io_change->rotation == 0.0f);
    LNV_CHECK(io_change->opacity == 1.0f);
    (*calls)++;
}

typedef struct TexChangeState {
    uint32_t calls;
    bool skip_second;
    float shift_first_y;
} TexChangeState;

static void tex_move_change(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change)
{
    TexChangeState *st = (TexChangeState *)user;
    st->calls++;
    if (piece->index == 0u) {
        io_change->offset.y = st->shift_first_y;
    } else if (st->skip_second && piece->index == 1u) {
        io_change->offset.x = (float)NAN;
    }
}

static void run_text_ex_core(LnvGpuBackend backend)
{
    TexFx t;
    LnvTextLayout *ly;
    unsigned char *ref;
    TexDrawCtx d;
    LnvTextDrawDesc desc;
    LnvPaint fill_solid;
    LnvRender2DStats stats = lnv_render2d_stats_init();
    uint32_t calls = 0u;

    if (!tex_init(&t, backend)) return;
    ref = (unsigned char *)calloc(SF_PITCH, SF_H);
    LNV_REQUIRE(ref != NULL);

    /* 1. One colour is what lnv_canvas_draw_text_layout draws with that colour, and needs no layer. */
    ly = tex_layout(&t, "Hi ok", "TexFont", 24.0f, lnv_color8(40u, 180u, 220u, 255u),
                    LNV_TEXT_UNDERLINE, lnv_color8(0u, 0u, 0u, 0u));
    d.ly = ly;
    d.origin = lnv_vec2(12.0f, 16.0f);
    d.desc = NULL;
    d.use_plain = true;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(16u, 20u, 28u, 255u), tex_draw_cb, &d));
    sf_read(&t.sf);
    memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);

    desc = lnv_text_draw_desc_default();
    fill_solid = lnv_paint_solid(lnv_color8(40u, 180u, 220u, 255u));
    desc.fill = &fill_solid;
    d.desc = &desc;
    d.use_plain = false;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(16u, 20u, 28u, 255u), tex_draw_cb, &d));
    sf_read(&t.sf);
    sf_expect_same(&t.sf, ref, "solid fill vs plain");
    lnv_render2d_stats(t.sf.r2d, &stats);
    LNV_CHECK_EQ_U64(stats.layers, 0u);

    /* 2. No-op change callback is bit-exact against plain draw and invoked once per piece. */
    desc = lnv_text_draw_desc_default();
    desc.change = tex_noop_change;
    desc.user = &calls;
    d.desc = &desc;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(16u, 20u, 28u, 255u), tex_draw_cb, &d));
    sf_read(&t.sf);
    LNV_CHECK_EQ_U64(calls, 4u);
    sf_expect_same(&t.sf, ref, "noop change vs plain");

    /* 3. Invalid arguments record LNV_ERR_INVALID_ARGUMENT and draw nothing. */
    {
        unsigned char *blank = (unsigned char *)calloc(SF_PITCH, SF_H);
        LNV_REQUIRE(blank != NULL);
        d.use_plain = false;
        desc = lnv_text_draw_desc_default();
        desc.size = 4u;
        d.desc = &desc;
        LNV_CHECK_EQ_INT(sf_render(&t.sf, 1.0f, lnv_color8(0u, 0u, 0u, 255u), tex_draw_cb, &d),
                         LNV_ERR_INVALID_ARGUMENT);
        sf_read(&t.sf);
        for (int y = 0; y < SF_H; ++y) {
            for (int x = 0; x < SF_W; ++x) {
                const unsigned char *p = sf_at(&t.sf, x, y);
                LNV_CHECK(p[0] == 0u && p[1] == 0u && p[2] == 0u);
            }
        }

        desc = lnv_text_draw_desc_default();
        desc.outline_width = -1.0f;
        d.desc = &desc;
        LNV_CHECK_EQ_INT(sf_render(&t.sf, 1.0f, lnv_color8(0u, 0u, 0u, 255u), tex_draw_cb, &d),
                         LNV_ERR_INVALID_ARGUMENT);

        desc = lnv_text_draw_desc_default();
        desc.outline_width = (float)NAN;
        d.desc = &desc;
        LNV_CHECK_EQ_INT(sf_render(&t.sf, 1.0f, lnv_color8(0u, 0u, 0u, 255u), tex_draw_cb, &d),
                         LNV_ERR_INVALID_ARGUMENT);
        free(blank);
    }

    lnv_text_layout_destroy(ly);
    free(ref);
    tex_destroy(&t);
}

static void run_text_ex_gradient_outline_change(LnvGpuBackend backend)
{
    TexFx t;
    LnvTextLayout *ly;
    LnvTextMetrics tm;
    TexDrawCtx d;
    LnvTextDrawDesc desc;
    LnvGradientStop stops[2];
    LnvPaint grad, outline_p;
    TexChangeState cst;
    int x, y;
    int left_red = 0, right_blue = 0, outline_red = 0, white_core = 0;

    if (!tex_init(&t, backend)) return;

    /* 1. Gradient spans whole layout: left side is red, right side is blue; explicit-color underline stays green. */
    ly = tex_layout(&t, "MMMM", "TexFont", 32.0f, lnv_color8(255u, 255u, 255u, 255u),
                    LNV_TEXT_UNDERLINE, lnv_color8(0u, 220u, 0u, 255u));
    lnv_text_layout_metrics(ly, &tm);
    stops[0].offset = 0.0f; stops[0].color = lnv_color8(255u, 0u, 0u, 255u);
    stops[1].offset = 1.0f; stops[1].color = lnv_color8(0u, 0u, 255u, 255u);
    memset(&grad, 0, sizeof(grad));
    grad.kind = LNV_PAINT_LINEAR_GRADIENT;
    grad.p0 = lnv_vec2(0.0f, 0.0f);
    grad.p1 = lnv_vec2(tm.width, 0.0f);
    grad.stops = stops;
    grad.stop_count = 2u;
    grad.spread = LNV_GRADIENT_PAD;

    desc = lnv_text_draw_desc_default();
    desc.fill = &grad;
    d.ly = ly;
    d.origin = lnv_vec2(10.0f, 20.0f);
    d.desc = &desc;
    d.use_plain = false;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(0u, 0u, 0u, 255u), tex_draw_cb, &d));
    sf_read(&t.sf);
    {
        int mid_x = (int)(10.0f + tm.width * 0.5f);
        int green_dec = 0;
        for (y = 20; y < 65; ++y) {
            for (x = 10; x < 150; ++x) {
                const unsigned char *p = sf_at(&t.sf, x, y);
                if (p[1] > 150u && p[0] < 40u && p[2] < 40u) green_dec++;
                else if (x < mid_x && p[0] > 150u && p[2] < 80u) left_red++;
                else if (x > mid_x && p[2] > 150u && p[0] < 80u) right_blue++;
            }
        }
        LNV_CHECK(left_red > 20);
        LNV_CHECK(right_blue > 20);
        LNV_CHECK(green_dec > 20);
    }
    lnv_text_layout_destroy(ly);

    /* 2. Outline + change + fill together: change called once per piece, non-finite piece skipped,
     * red outline appears outside white glyphs without painting over white interior. */
    ly = tex_layout(&t, "AB", "TexFont", 36.0f, lnv_color8(255u, 255u, 255u, 255u),
                    0u, lnv_color8(0u, 0u, 0u, 0u));
    outline_p = lnv_paint_solid(lnv_color8(240u, 20u, 20u, 255u));
    memset(&cst, 0, sizeof(cst));
    cst.skip_second = true;
    cst.shift_first_y = 20.0f;
    desc = lnv_text_draw_desc_default();
    desc.outline = &outline_p;
    desc.outline_width = 3.0f;
    desc.change = tex_move_change;
    desc.user = &cst;
    d.ly = ly;
    d.origin = lnv_vec2(16.0f, 16.0f);
    d.desc = &desc;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(0u, 0u, 0u, 255u), tex_draw_cb, &d));
    sf_read(&t.sf);
    LNV_CHECK_EQ_U64(cst.calls, 2u); /* called once per piece, not twice for outline + fill */
    {
        LnvGlyphPiece p0, p1;
        LNV_REQUIRE(lnv_text_layout_piece(ly, 0u, &p0));
        LNV_REQUIRE(lnv_text_layout_piece(ly, 1u, &p1));
        for (y = (int)(16.0f + 20.0f - 6.0f); y < SF_H; ++y) {
            for (x = (int)(16.0f + p0.box.x - 6.0f); x < (int)(16.0f + p0.box.x + p0.box.w + 6.0f); ++x) {
                const unsigned char *p;
                if (x < 0 || x >= SF_W || y < 0 || y >= SF_H) continue;
                p = sf_at(&t.sf, x, y);
                if (p[0] > 180u && p[1] < 60u && p[2] < 60u) outline_red++;
                if (p[0] > 230u && p[1] > 230u && p[2] > 230u) white_core++;
            }
        }
        LNV_CHECK(outline_red > 20);
        LNV_CHECK(white_core > 20);
        /* Piece 1 had NaN offset so nothing is drawn in its region (x >= 16 + p1.box.x + 8). */
        for (y = 0; y < SF_H; ++y) {
            for (x = (int)(16.0f + p1.box.x + 8.0f); x < SF_W; ++x) {
                const unsigned char *p = sf_at(&t.sf, x, y);
                LNV_CHECK(p[0] == 0u && p[1] == 0u && p[2] == 0u);
            }
        }
    }
    lnv_text_layout_destroy(ly);

    /* 3. Color glyph (COLRv1 'S') keeps its own color under fill and is not outlined. */
    ly = tex_layout(&t, "S", "TexColr", 32.0f, lnv_color8(255u, 255u, 255u, 255u),
                    0u, lnv_color8(0u, 0u, 0u, 0u));
    {
        unsigned char *plain_colr = (unsigned char *)calloc(SF_PITCH, SF_H);
        LnvPaint solid_green = lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u));
        LNV_REQUIRE(plain_colr != NULL);
        d.ly = ly;
        d.origin = lnv_vec2(20.0f, 20.0f);
        d.use_plain = true;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(0u, 0u, 0u, 255u), tex_draw_cb, &d));
        sf_read(&t.sf);
        memcpy(plain_colr, t.sf.px, (size_t)SF_PITCH * SF_H);

        desc = lnv_text_draw_desc_default();
        desc.fill = &solid_green;
        desc.outline = &outline_p;
        desc.outline_width = 3.0f;
        d.desc = &desc;
        d.use_plain = false;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(0u, 0u, 0u, 255u), tex_draw_cb, &d));
        sf_read(&t.sf);
        sf_expect_same(&t.sf, plain_colr, "color glyph ignores fill and outline");
        free(plain_colr);
    }
    lnv_text_layout_destroy(ly);

    tex_destroy(&t);
}

/* ---- Paints, layers, lines below pieces ------------------------------------------------------ */

typedef struct TexSpread {   /* every piece is moved by itself */
    float dx, dy, opacity;
    uint32_t only;           /* UINT32_MAX: all */
} TexSpread;

static void tex_spread(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io)
{
    const TexSpread *s = (const TexSpread *)user;
    if (s->only != UINT32_MAX && s->only != piece->index) return;
    io->offset = lnv_vec2(s->dx, s->dy);
    io->opacity = s->opacity;
}

static void tex_paint_pattern(void *user, LnvCanvas *canvas, LnvRect area)
{
    const LnvCanvasShape shape = lnv_canvas_shape_rect(area);
    lnv_canvas_fill_shape(canvas, &shape, (const LnvCanvasPaint *)user);
}

static void tex_paint_badly(void *user, LnvCanvas *canvas, LnvRect area)
{
    lnv_canvas_push_opacity(canvas, 0.5f);
    lnv_canvas_fill_rect(canvas, area, (const LnvPaint *)user);
}

typedef struct TexFade {
    TexDrawCtx d;
    float opacity;
} TexFade;

static void tex_draw_faded(LnvCanvas *c, void *user)
{
    TexFade *f = (TexFade *)user;
    lnv_canvas_push_opacity(c, f->opacity);
    tex_draw_cb(c, &f->d);
    lnv_canvas_pop(c);
}

static void tex_draw_added(LnvCanvas *c, void *user)
{
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
    tex_draw_cb(c, user);
    lnv_canvas_pop(c);
}

static void run_text_ex_paints_and_lines(LnvGpuBackend backend)
{
    static const uint8_t two[8] = {255u, 0u, 0u, 255u, 0u, 255u, 0u, 255u};
    const LnvColor8 black = {0u, 0u, 0u, 255u}, white = {255u, 255u, 255u, 255u}, none = {0u, 0u, 0u, 0u};
    TexFx t;
    LnvTextLayout *ly;
    LnvTextMetrics tm;
    LnvTextDrawDesc desc = lnv_text_draw_desc_default();
    LnvRender2DImageDesc id;
    LnvRender2DImage image = {0u};
    LnvCanvasPaint pattern;
    LnvPaint paint, half;
    TexFade f;
    TexSpread sp;
    int x, y, red = 0, green = 0, other = 0, most = 0;

    if (!tex_init(&t, backend)) return;
    memset(&f, 0, sizeof(f));
    f.d.desc = &desc;
    f.d.origin = lnv_vec2(12.0f, 14.0f);

    /* An image: one column red, one green. */
    memset(&id, 0, sizeof(id));
    id.size = (uint32_t)sizeof(id);
    id.width = 2u;
    id.height = 1u;
    id.pixels = two;
    id.row_pitch = 8u;
    LNV_REQUIRE(lnv_render2d_image_create(t.sf.r2d, &id, &image) == LNV_OK);
    pattern = lnv_canvas_paint_pattern(image);
    pattern.tile = lnv_rect(0.0f, 0.0f, 40.0f, 40.0f);
    pattern.sampling = LNV_CANVAS_SAMPLING_NEAREST;
    ly = tex_layout(&t, "MMMM", "TexFont", 32.0f, white, 0u, none);
    LNV_REQUIRE(ly != NULL);
    f.d.ly = ly;
    desc.paint = tex_paint_pattern;
    desc.user = &pattern;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
    sf_read(&t.sf);
    for (y = 0; y < SF_H; ++y) {
        for (x = 12; x < 12 + 80 && x < SF_W; ++x) {
            const unsigned char *p = sf_at(&t.sf, x, y);
            const bool left = (x - 12) % 40 < 20;
            if (p[0] > 200u && p[1] < 40u) { if (left) red++; else other++; }
            if (p[1] > 200u && p[0] < 40u) { if (left) other++; else green++; }
        }
    }
    LNV_CHECK(red > 40 && green > 40);
    LNV_CHECK_EQ_INT(other, 0);

    /* The outlines of letters beside each other are one line: nowhere more than half of it. */
    half = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 128u));
    paint = lnv_paint_solid(none);
    desc.paint = NULL;
    desc.fill = &paint;
    desc.outline = &half;
    desc.outline_width = 6.0f;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
    sf_read(&t.sf);
    for (y = 0, most = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) if ((int)sf_at(&t.sf, x, y)[0] > most) most = (int)sf_at(&t.sf, x, y)[0];
    }
    LNV_CHECK(most >= 126 && most <= 130);

    /* At half opacity the letters are half of white, and the red outline below them is not seen through them. */
    half = lnv_paint_solid(lnv_color8(255u, 0u, 0u, 255u));
    paint = lnv_paint_solid(white);
    f.opacity = 0.5f;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_faded, &f));
    sf_read(&t.sf);
    for (y = 0, red = green = other = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            const unsigned char *p = sf_at(&t.sf, x, y);
            if (abs((int)p[0] - 128) <= 2 && abs((int)p[1] - 128) <= 2) green++;    /* a letter */
            else if (abs((int)p[0] - 128) <= 2 && p[1] <= 1u) red++;                /* its outline */
            if (p[0] > 131u) other++;
        }
    }
    LNV_CHECK(green > 100 && red > 100);
    LNV_CHECK_EQ_INT(other, 0);
    lnv_text_layout_destroy(ly);

    /* The line below the text is whole when all pieces move alike: spaces are below it as well. */
    ly = tex_layout(&t, "MM  MM", "TexFont", 24.0f, white, LNV_TEXT_UNDERLINE, none);
    LNV_REQUIRE(ly != NULL);
    lnv_text_layout_metrics(ly, &tm);
    f.d.ly = ly;
    desc = lnv_text_draw_desc_default();
    desc.change = tex_spread;
    desc.user = &sp;
    sp.dx = 3.0f;
    sp.dy = 2.0f;
    sp.opacity = 1.0f;
    sp.only = UINT32_MAX;
    {
        unsigned char *ref = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
        LNV_REQUIRE(ref != NULL);
        f.d.use_plain = true;
        f.d.origin = lnv_vec2(15.0f, 16.0f);
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
        sf_read(&t.sf);
        memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
        f.d.use_plain = false;
        f.d.origin = lnv_vec2(12.0f, 14.0f);
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
        sf_read(&t.sf);
        sf_expect_same(&t.sf, ref, "all pieces moved alike");
        free(ref);
    }
    /* One is moved: its part goes along, and the rest is there, without the gap of the spaces. */
    {
        LnvTextDecorationRect dec;
        LnvGlyphPiece p1;
        int gap = 0, moved = 0;
        LNV_REQUIRE(lnv_text_layout_decoration(ly, 0u, &dec));
        LNV_REQUIRE(lnv_text_layout_piece(ly, 1u, &p1));
        sp.dx = 0.0f;
        sp.dy = 20.0f;
        sp.only = 1u;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
        sf_read(&t.sf);
        y = (int)(14.0f + dec.rect.y + 0.5f * dec.rect.h);
        for (x = 13; x < (int)(12.0f + dec.rect.w) - 1; ++x) {
            const bool up = sf_at(&t.sf, x, y)[0] > 60u, down = sf_at(&t.sf, x, y + 20)[0] > 60u;
            if (!up && !down) gap++;
            if (down && !up) moved++;
        }
        LNV_CHECK_EQ_INT(gap, 0);
        LNV_CHECK(moved > (int)(p1.box.w * 0.8f));
    }

    /* As far away as a number can say: not drawn, and no error. */
    sp.dy = 3e38f;
    sp.dx = 3e38f;
    sp.only = UINT32_MAX;
    half = lnv_paint_solid(lnv_color8(255u, 0u, 0u, 100u));
    desc.outline = &half;
    desc.outline_width = 2.0f;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
    sf_read(&t.sf);
    for (y = 0, other = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) other += sf_at(&t.sf, x, y)[0] != 0u;
    }
    LNV_CHECK_EQ_INT(other, 0);

    /* One piece that is a long way off does not blur the gradient of those that are here. */
    {
        static const LnvGradientStop stops[2] = {{0.0f, {255u, 0u, 0u, 255u}}, {1.0f, {0u, 255u, 0u, 255u}}};
        LnvPaint grad = lnv_paint_solid(white);
        unsigned char *ref = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
        LnvGlyphPiece p1;
        LNV_REQUIRE(ref != NULL && lnv_text_layout_piece(ly, 3u, &p1));
        grad.kind = LNV_PAINT_LINEAR_GRADIENT;
        grad.p1 = lnv_vec2(p1.box.x, 0.0f);
        grad.stops = stops;
        grad.stop_count = 2u;
        desc.outline = NULL;
        desc.fill = &grad;
        sp.dx = sp.dy = 0.0f;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
        sf_read(&t.sf);
        memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
        sp.dx = -9.9e6f;
        sp.only = 3u;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d));
        sf_read(&t.sf);
        for (y = 0, most = 0; y < SF_H; ++y) {
            for (x = 0; x < (int)(12.0f + p1.box.x) - 2; ++x) {
                const unsigned char *p = sf_at(&t.sf, x, y), *q = ref + (size_t)y * SF_PITCH + (size_t)x * 4u;
                if (abs((int)p[0] - (int)q[0]) > most) most = abs((int)p[0] - (int)q[0]);
                if (abs((int)p[1] - (int)q[1]) > most) most = abs((int)p[1] - (int)q[1]);
            }
        }
        if (most > 1) lnv_test_failf(__FILE__, __LINE__, "a letter that is far away changes the colour of the others by %d", most);
        free(ref);

        /* The blend mode around it is that of the text as a whole. */
        sp.dx = 0.0f;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(60u, 60u, 60u, 255u), tex_draw_added, &f.d));
        sf_read(&t.sf);
        for (y = 0, other = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                const unsigned char *p = sf_at(&t.sf, x, y);
                if (p[0] < 59u || p[1] < 59u || p[2] < 59u) other++;
            }
        }
        LNV_CHECK_EQ_INT(other, 0);
        half = lnv_paint_solid(lnv_color8(0u, 0u, 255u, 255u));
        desc.outline = &half;
        desc.outline_width = 3.0f;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(60u, 60u, 60u, 255u), tex_draw_added, &f.d));
        sf_read(&t.sf);
        for (y = 0, red = green = other = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                const unsigned char *p = sf_at(&t.sf, x, y);
                if (p[0] < 59u || p[1] < 59u || p[2] < 59u) other++;   /* nothing becomes darker */
                if (p[2] == 255u && p[0] <= 61u && p[1] <= 61u) green++;             /* the outline */
                if (p[2] <= 61u && (int)p[0] + (int)p[1] >= 60 + 60 + 250) red++;    /* a letter: nothing of the outline in it */
            }
        }
        LNV_CHECK_EQ_INT(other, 0);
        LNV_CHECK(red > 40 && green > 100);
    }

    /* Who leaves something on the stack is told so. */
    desc = lnv_text_draw_desc_default();
    desc.paint = tex_paint_badly;
    desc.user = &half;
    LNV_CHECK_EQ_INT(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &f.d), LNV_ERR_PRECONDITION);

    lnv_text_layout_destroy(ly);
    lnv_render2d_image_destroy(t.sf.r2d, image);
    tex_destroy(&t);
}

/* ---- Outlines are kept as pictures, where they fit ------------------------------------------- */

typedef struct TexByHand {
    TexFx *t;
    TexDrawCtx d;
} TexByHand;

/* The outline of each letter as a path. */
static void tex_draw_by_hand(LnvCanvas *c, void *user)
{
    TexByHand *h = (TexByHand *)user;
    const LnvPaint white = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    LnvStroke stroke;
    LnvGlyphRun run;
    LnvPathData path;
    uint32_t i, k;
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = 2.0f * h->d.desc->outline_width;
    stroke.cap = LNV_STROKE_CAP_ROUND;
    stroke.join = LNV_STROKE_JOIN_ROUND;
    for (i = 0u; lnv_text_layout_run(h->d.ly, i, &run); ++i) {
        for (k = 0u; k < run.glyph_count; ++k) {
            const LnvMat3 m = lnv_mat3_translate(h->d.origin.x + run.positions[k].x, h->d.origin.y + run.positions[k].y);
            LNV_CHECK_OK(lnv_text_glyph_outline(h->t->eng, run.face, run.glyphs[k], run.size, run.synthesis, &path));
            lnv_canvas_push_transform(c, &m);
            lnv_canvas_stroke_path(c, &path, &stroke, &white);
            lnv_canvas_pop(c);
        }
    }
}

/* Pictures of letters are a little stronger at their edges (RFC-0008 §8), and lie on whole pixels from top to bottom. */
static void tex_compare_outline(TexFx *t, const char *text, float size, float width, float scale, LnvVec2 origin, bool by_path)
{
    const LnvColor8 white = {255u, 255u, 255u, 255u}, black = {0u, 0u, 0u, 255u};
    LnvTextDrawDesc desc = lnv_text_draw_desc_default();
    const LnvPaint line = lnv_paint_solid(white), none = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
    LnvRender2DStats st = lnv_render2d_stats_init();
    unsigned char *ref = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    TexByHand h;
    LnvTextLayout *ly = tex_layout(t, text, "TexFont", size, white, 0u, black);
    int x, y, wrong = 0, full = 0;
    double sum = 0.0;

    LNV_REQUIRE(ref != NULL && ly != NULL);
    memset(&h, 0, sizeof(h));
    h.t = t;
    h.d.ly = ly;
    desc.fill = &none;
    desc.outline = &line;
    desc.outline_width = width;
    h.d.desc = &desc;
    h.d.origin = origin;
    LNV_CHECK_OK(sf_render(&t->sf, scale, black, tex_draw_by_hand, &h));
    sf_read(&t->sf);
    memcpy(ref, t->sf.px, (size_t)SF_PITCH * SF_H);
    LNV_CHECK_OK(sf_render(&t->sf, scale, black, tex_draw_cb, &h.d));
    sf_read(&t->sf);
    lnv_render2d_stats(t->sf.r2d, &st);
    if ((st.glyph_paths != 0u) != by_path) {
        lnv_test_failf(__FILE__, __LINE__, "%s, %.0f DIP: %u of the letters are paths", text, (double)size, (unsigned)st.glyph_paths);
    }
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            const int a = (int)sf_at(&t->sf, x, y)[0], b = (int)ref[(size_t)y * SF_PITCH + (size_t)x * 4u];
            sum += abs(a - b);
            if (b == 255) full++;
            if (abs(a - b) > 160) wrong++;
        }
    }
    if (wrong > 0 || full < 60 || sum / (SF_W * SF_H) > 5.0) {
        lnv_test_failf(__FILE__, __LINE__, "%s, %.0f DIP, outline %.2f, scale %.2f: %d pixels are different, %.2f on average, %d are full", text,
                       (double)size, (double)width, (double)scale, wrong, sum / (SF_W * SF_H), full);
    }
    lnv_text_layout_destroy(ly);
    free(ref);
}

/* A letter that is scaled lies where it lies if the canvas is scaled, whatever picture it is made from. */
typedef struct TexGrown {
    TexDrawCtx d;
    LnvVec2 center;
    float scale;
} TexGrown;

static void tex_grow(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io)
{
    LNV_UNUSED(piece);
    io->scale = lnv_vec2(*(const float *)user, *(const float *)user);
}

static void tex_draw_grown(LnvCanvas *c, void *user)
{
    TexGrown *g = (TexGrown *)user;
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_scale(g->scale, g->scale), lnv_mat3_translate(-g->center.x, -g->center.y));
    m = lnv_mat3_mul(lnv_mat3_translate(g->center.x, g->center.y), m);
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_draw_text_layout(c, g->d.ly, g->d.origin);
    lnv_canvas_pop(c);
}

static void tex_compare_grown(TexFx *t, float content_scale, float scale)
{
    const LnvColor8 white = {255u, 255u, 255u, 255u}, black = {0u, 0u, 0u, 255u};
    LnvTextDrawDesc desc = lnv_text_draw_desc_default();
    unsigned char *ref = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvTextLayout *ly = tex_layout(t, "M", "TexFont", 32.0f, white, 0u, black);
    LnvGlyphPiece piece;
    TexGrown g;
    double ink[2] = {0.0, 0.0}, at_x[2] = {0.0, 0.0}, at_y[2] = {0.0, 0.0};
    int x, y, k;
    LNV_REQUIRE(ref != NULL && ly != NULL && lnv_text_layout_piece(ly, 0u, &piece));
    memset(&g, 0, sizeof(g));
    g.d.ly = ly;
    g.d.origin = lnv_vec2(40.0f, 24.0f);
    g.d.desc = &desc;
    g.center = lnv_vec2(40.0f + piece.box.x + 0.5f * piece.box.w, 24.0f + piece.box.y + 0.5f * piece.box.h);
    g.scale = scale;
    desc.change = tex_grow;
    desc.user = &g.scale;
    LNV_CHECK_OK(sf_render(&t->sf, content_scale, black, tex_draw_grown, &g));
    sf_read(&t->sf);
    memcpy(ref, t->sf.px, (size_t)SF_PITCH * SF_H);
    LNV_CHECK_OK(sf_render(&t->sf, content_scale, black, tex_draw_cb, &g.d));
    sf_read(&t->sf);
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            for (k = 0; k < 2; ++k) {
                const double a = (k == 0 ? ref[(size_t)y * SF_PITCH + (size_t)x * 4u] : sf_at(&t->sf, x, y)[0]) / 255.0;
                ink[k] += a;
                at_x[k] += a * x;
                at_y[k] += a * y;
            }
        }
    }
    LNV_REQUIRE(ink[0] > 40.0 && ink[1] > 40.0);
    /* Text that is not scaled lies on whole pixels from top to bottom, and on quarters from left to right. */
    if (fabs(ink[1] / ink[0] - 1.0) > 0.08 || fabs(at_x[1] / ink[1] - at_x[0] / ink[0]) > 0.3 || fabs(at_y[1] / ink[1] - at_y[0] / ink[0]) > 0.8) {
        lnv_test_failf(__FILE__, __LINE__, "scale %.2f x %.2f: %.1f pixels at (%.2f, %.2f), not %.1f at (%.2f, %.2f)", (double)content_scale, (double)scale,
                       ink[1], at_x[1] / ink[1], at_y[1] / ink[1], ink[0], at_x[0] / ink[0], at_y[0] / ink[0]);
    }
    lnv_text_layout_destroy(ly);
    free(ref);
}

static void run_text_ex_outline_pictures(LnvGpuBackend backend)
{
    LnvRender2DDesc small = lnv_render2d_desc_default();
    TexFx t;
    if (!tex_init(&t, backend)) return;
    tex_compare_outline(&t, "MAMA", 20.0f, 1.0f, 1.0f, lnv_vec2(10.3f, 8.0f), false);
    tex_compare_outline(&t, "MAMA", 24.0f, 2.5f, 1.25f, lnv_vec2(8.1f, 8.0f), false);
    tex_compare_outline(&t, "MA", 48.0f, 6.0f, 1.0f, lnv_vec2(10.6f, 8.0f), false);
    tex_compare_outline(&t, "A", 140.0f, 4.0f, 1.0f, lnv_vec2(10.0f, -20.0f), false);
    tex_compare_outline(&t, "A", 300.0f, 4.0f, 1.0f, lnv_vec2(-20.0f, -60.0f), true);
    tex_compare_outline(&t, "MA", 20.0f, 65.0f, 1.0f, lnv_vec2(40.0f, 40.0f), true);

    tex_compare_grown(&t, 1.0f, 0.6f);
    tex_compare_grown(&t, 1.0f, 1.7f);
    tex_compare_grown(&t, 1.5f, 1.2f);

    /* There is one page, and not room for all of them. */
    lnv_render2d_destroy(t.sf.r2d);
    small.atlas_page_size = 256u;
    small.atlas_layers = 1u;
    small.atlas_max_arrays = 1u;
    t.sf.r2d = NULL;
    LNV_REQUIRE(lnv_render2d_create(t.sf.dev, &small, &t.sf.r2d) == LNV_OK);
    tex_compare_outline(&t, "MABCDEF", 130.0f, 24.0f, 1.0f, lnv_vec2(0.0f, -30.0f), true);
    tex_compare_outline(&t, "M", 240.0f, 63.0f, 1.0f, lnv_vec2(0.0f, -60.0f), true);   /* larger than a page */
    tex_destroy(&t);
}

/* ---- Lines that are not at the left, layers that have no room, marks, thin outlines, "…" ------- */

typedef struct TexLayers {
    TexDrawCtx d;
    uint32_t layers;
} TexLayers;

static void tex_draw_in_layers(LnvCanvas *c, void *user)
{
    TexLayers *l = (TexLayers *)user;
    const LnvCanvasLayer layer = lnv_canvas_layer_default();
    const LnvPaint blue = lnv_paint_solid(lnv_color8(0u, 0u, 255u, 255u));
    uint32_t i;
    for (i = 0u; i < l->layers; ++i) lnv_canvas_push_layer(c, &layer);
    tex_draw_cb(c, &l->d);
    for (i = 0u; i < l->layers; ++i) lnv_canvas_pop(c);
    lnv_canvas_fill_rect(c, lnv_rect((float)SF_W - 4.0f, (float)SF_H - 4.0f, 4.0f, 4.0f), &blue);
}

static void tex_paint_pops(void *user, LnvCanvas *c, LnvRect area)
{
    const LnvPaint red = lnv_paint_solid(lnv_color8(255u, 0u, 0u, 255u));
    LNV_UNUSED(user);
    lnv_canvas_fill_rect(c, area, &red);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* How much of the first colour there is, in pixels; how many have any of it, and the greatest difference to `ref`. */
static double tex_ink(const TexFx *t, const unsigned char *ref, int *out_lit, int *out_most)
{
    double sum = 0.0;
    int x, y;
    if (out_lit != NULL) *out_lit = 0;
    if (out_most != NULL) *out_most = 0;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            const int a = (int)sf_at(&t->sf, x, y)[0], b = ref != NULL ? (int)ref[(size_t)y * SF_PITCH + (size_t)x * 4u] : 0;
            sum += a / 255.0;
            if (out_lit != NULL && a > 0) (*out_lit)++;
            if (out_most != NULL && abs(a - b) > *out_most) *out_most = abs(a - b);
        }
    }
    return sum;
}

/* 'A' of the synthetic font, whose last contour becomes one point at its left, far from the rest of it. */
static bool tex_mark_in_letter(uint8_t *ttf)
{
    const uint32_t gid = 3u + 0x41u - 0x21u;
    uint32_t i, glyf = 0u, loca = 0u, at;
    for (i = 0u; i < (uint32_t)ttf[4] * 256u + ttf[5]; ++i) {
        const uint8_t *e = ttf + 12u + 16u * i;
        const uint32_t off = ((uint32_t)e[8] << 24) | ((uint32_t)e[9] << 16) | ((uint32_t)e[10] << 8) | e[11];
        if (memcmp(e, "glyf", 4u) == 0) glyf = off;
        if (memcmp(e, "loca", 4u) == 0) loca = off + 4u * gid;
    }
    if (glyf == 0u || loca == 0u) return false;
    at = glyf + (((uint32_t)ttf[loca] << 24) | ((uint32_t)ttf[loca + 1u] << 16) | ((uint32_t)ttf[loca + 2u] << 8) | ttf[loca + 3u]);
    /* 10 bytes, the last point of each contour (3 and 7), no program, 8 flags, then 8 steps to the right and 8 up. */
    if (ttf[at + 1u] != 2u || ttf[at + 11u] != 3u || ttf[at + 13u] != 7u || ttf[at + 14u] != 0u || ttf[at + 15u] != 0u) return false;
    memset(ttf + at + 24u + 2u * 5u, 0, 6u);
    memset(ttf + at + 40u + 2u * 5u, 0, 6u);
    return true;
}

static void run_text_ex_aligned_and_marks(LnvGpuBackend backend)
{
    static const LnvTextAlign aligns[3] = {LNV_TEXT_ALIGN_CENTER, LNV_TEXT_ALIGN_RIGHT, LNV_TEXT_ALIGN_LEFT};
    static const float widths[4] = {0.01f, 0.125f, 0.25f, 0.5f};
    const LnvColor8 white = {255u, 255u, 255u, 255u}, black = {0u, 0u, 0u, 255u}, none = {0u, 0u, 0u, 0u};
    const LnvPaint solid = lnv_paint_solid(white), nothing = lnv_paint_solid(none);
    static const LnvGradientStop same[2] = {{0.0f, {255u, 255u, 255u, 255u}}, {1.0f, {255u, 255u, 255u, 255u}}};
    LnvTextDrawDesc desc = lnv_text_draw_desc_default();
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextStyle style;
    LnvPaint grad = lnv_paint_solid(white);
    LnvTextLayout *ly = NULL;
    TexFx t;
    TexLayers l;
    TexByHand h;
    unsigned char *ref = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    uint32_t i, calls = 0u;
    int lit, most, plain;
    double ink;

    if (!tex_init(&t, backend)) {
        free(ref);
        return;
    }
    LNV_REQUIRE(ref != NULL);
    memset(&l, 0, sizeof(l));
    memset(&style, 0, sizeof(style));
    style.font.family = "TexFont";
    style.size = 20.0f;
    style.color = white;
    ld.fonts = t.col;
    ld.styles = &style;
    ld.style_count = 1u;
    grad.kind = LNV_PAINT_LINEAR_GRADIENT;
    grad.p1 = lnv_vec2(100.0f, 0.0f);
    grad.stops = same;
    grad.stop_count = 2u;
    l.d.desc = &desc;
    l.d.origin = lnv_vec2(4.0f, 8.0f);

    /* A gradient of one colour is that colour, wherever the lines lie. */
    ld.text = "MA\nM";
    ld.text_len = 4u;
    ld.max_width = 150.0f;
    for (i = 0u; i < 3u; ++i) {
        ld.align = aligns[i];
        LNV_REQUIRE(lnv_text_layout_create(t.eng, &ld, &ly) == LNV_OK);
        l.d.ly = ly;
        desc.fill = &solid;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &l.d));
        sf_read(&t.sf);
        memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
        LNV_CHECK(tex_ink(&t, NULL, NULL, NULL) > 100.0);
        desc.fill = &grad;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &l.d));
        sf_read(&t.sf);
        (void)tex_ink(&t, ref, NULL, &most);
        if (most > 2) lnv_test_failf(__FILE__, __LINE__, "align %u: a gradient of one colour differs by %d from it", (unsigned)aligns[i], most);
        lnv_text_layout_destroy(ly);
    }

    /* Where there is no room for its layers nothing of the text is drawn, and all the rest is. */
    ld.max_width = 0.0f;
    ld.align = LNV_TEXT_ALIGN_START;
    LNV_REQUIRE(lnv_text_layout_create(t.eng, &ld, &ly) == LNV_OK);
    l.d.ly = ly;
    LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &l.d));
    sf_read(&t.sf);
    (void)tex_ink(&t, NULL, &plain, NULL);
    for (l.layers = 5u; l.layers <= LNV_CANVAS_MAX_LAYER_DEPTH; ++l.layers) {
        const LnvResult res = sf_render(&t.sf, 1.0f, black, tex_draw_in_layers, &l);
        sf_read(&t.sf);
        (void)tex_ink(&t, NULL, &lit, NULL);
        if (lit != (l.layers + 2u <= LNV_CANVAS_MAX_LAYER_DEPTH ? plain : 0) || (res == LNV_OK) != (lit > 0)) {
            lnv_test_failf(__FILE__, __LINE__, "in %u layers: %s, %d pixels, %d without any", (unsigned)l.layers, lnv_result_name(res), lit, plain);
        }
        LNV_CHECK(sf_at(&t.sf, SF_W - 2, SF_H - 2)[2] == 255u);
    }
    /* Who takes away more than it has put there is told so, and the rest is drawn as well. */
    l.layers = 1u;
    desc.fill = NULL;
    desc.paint = tex_paint_pops;
    LNV_CHECK_EQ_INT(sf_render(&t.sf, 1.0f, black, tex_draw_in_layers, &l), LNV_ERR_PRECONDITION);
    sf_read(&t.sf);
    LNV_CHECK(sf_at(&t.sf, SF_W - 2, SF_H - 2)[2] == 255u);
    desc.paint = NULL;
    lnv_text_layout_destroy(ly);

    /* The "…" is a piece as well: at the end, in the middle, at the start. */
    ld.text = "MAMAMAMAMAMAMA";
    ld.text_len = 14u;
    ld.max_width = 100.0f;
    ld.max_lines = 1u;
    ld.wrap = LNV_TEXT_WRAP_NONE;
    desc.user = &calls;
    for (i = LNV_TEXT_OVERFLOW_ELLIPSIS; i <= LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE; ++i) {
        ld.overflow = i;
        LNV_REQUIRE(lnv_text_layout_create(t.eng, &ld, &ly) == LNV_OK);
        l.d.ly = ly;
        desc.change = NULL;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &l.d));
        sf_read(&t.sf);
        memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
        desc.change = tex_noop_change;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &l.d));
        sf_read(&t.sf);
        (void)tex_ink(&t, ref, NULL, &most);
        if (most > 2) lnv_test_failf(__FILE__, __LINE__, "overflow %u: something is missing if the letters may be changed", (unsigned)i);
        lnv_text_layout_destroy(ly);
    }
    desc.change = NULL;

    /* An outline that is thinner than a pixel is paler, and one that is hardly there is not drawn. */
    ly = tex_layout(&t, "MA", "TexFont", 40.0f, white, 0u, none);
    LNV_REQUIRE(ly != NULL);
    memset(&h, 0, sizeof(h));
    h.t = &t;
    h.d = l.d;
    h.d.ly = ly;
    desc.fill = &nothing;
    desc.outline = &solid;
    for (i = 0u; i < 4u; ++i) {
        double path;
        desc.outline_width = widths[i];
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_by_hand, &h));
        sf_read(&t.sf);
        path = tex_ink(&t, NULL, NULL, NULL);
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &h.d));
        sf_read(&t.sf);
        ink = tex_ink(&t, NULL, NULL, NULL);
        /* Pictures of letters are stronger at their edges (RFC-0008 §8), by about half where all of it is an edge. */
        if (ink > 1.65 * path + 2.0 || (widths[i] > 0.1f && ink < 0.8 * path)) {
            lnv_test_failf(__FILE__, __LINE__, "outline %.3f: %.1f pixels, as a path %.1f", (double)widths[i], ink, path);
        }
    }
    lnv_text_layout_destroy(ly);

    /* Fonts have marks for programs that are one point. They are not seen, neither in a picture nor in a path. */
    {
        size_t size = 0u;
        LnvFontSource src;
        LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
        LnvFontCollection *col = NULL, *was = t.col;
        uint8_t *ttf = lnv_build_synth_multiscript_ttf("TexMarks", &size);
        int x, y, k;
        LNV_REQUIRE(ttf != NULL && tex_mark_in_letter(ttf));
        memset(&src, 0, sizeof(src));
        src.data = ttf;
        src.data_size = size;
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(t.eng, &fcd, &col) == LNV_OK);
        desc.outline_width = 2.0f;
        for (k = 0; k < 2; ++k) {
            const float em = k == 0 ? 60.0f : 300.0f;   /* a picture, a path */
            int left = 0, right = 0;
            t.col = col;
            ly = tex_layout(&t, "A", "TexMarks", em, white, 0u, none);
            t.col = was;
            LNV_REQUIRE(ly != NULL);
            l.d.ly = ly;
            l.d.origin = lnv_vec2(8.0f, k == 0 ? 8.0f : -60.0f);
            LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &l.d));
            sf_read(&t.sf);
            for (y = 0; y < SF_H; ++y) {
                for (x = 0; x < SF_W; ++x) {
                    if (sf_at(&t.sf, x, y)[0] == 0u) continue;
                    if ((float)x < 8.0f + 0.12f * em) left++;   /* the mark is at 0.04, the letter begins at 0.216 */
                    else right++;
                }
            }
            LNV_CHECK_EQ_INT(left, 0);
            LNV_CHECK(right > 60);
            lnv_text_layout_destroy(ly);
        }
        lnv_font_collection_release(col);
        free(ttf);
    }
    free(ref);
    tex_destroy(&t);
}

/* ---- Which way a letter turns, and what lines do ------------------------------------------------ */

typedef struct TexTurned {
    TexDrawCtx d;
    LnvRect box;             /* of the only piece */
    float angle;
} TexTurned;

static void tex_turn(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io)
{
    (void)piece;
    io->rotation = *(const float *)user;
}

static void tex_draw_turned(LnvCanvas *c, void *user)
{
    const TexTurned *t = (const TexTurned *)user;
    const float x = t->d.origin.x + t->box.x + 0.5f * t->box.w, y = t->d.origin.y + t->box.y + 0.5f * t->box.h;
    const LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(x, y), lnv_mat3_mul(lnv_mat3_rotate(t->angle), lnv_mat3_translate(-x, -y)));
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_draw_text_layout(c, t->d.ly, t->d.origin);
    lnv_canvas_pop(c);
}

static void run_text_ex_turns_and_dashes(LnvGpuBackend backend)
{
    static const LnvTextDecorationStyle styles[4] = {LNV_TEXT_DECORATION_DOTTED, LNV_TEXT_DECORATION_DASHED, LNV_TEXT_DECORATION_WAVY,
                                                     LNV_TEXT_DECORATION_SOLID};
    const LnvColor8 white = {255u, 255u, 255u, 255u}, black = {0u, 0u, 0u, 255u}, none = {0u, 0u, 0u, 0u};
    LnvTextDrawDesc desc = lnv_text_draw_desc_default();
    LnvTextStyle style;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly;
    LnvGlyphPiece p;
    LnvTextDecorationRect dec;
    TexTurned u;
    TexSpread s;
    TexFx t;
    unsigned char *ref = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    int i, most, x, y;
    if (!tex_init(&t, backend)) {
        free(ref);
        return;
    }
    LNV_REQUIRE(ref != NULL);

    /* A letter turns about the middle of its box, the way a canvas does. */
    ly = tex_layout(&t, "A", "TexFont", 48.0f, white, 0u, none);
    LNV_REQUIRE(ly != NULL && lnv_text_layout_piece(ly, 0u, &p));
    memset(&u, 0, sizeof(u));
    u.d.ly = ly;
    u.d.origin = lnv_vec2(40.0f, 20.0f);
    u.d.desc = &desc;
    u.box = p.box;
    desc.change = tex_turn;
    desc.user = &u.angle;
    for (i = -1; i <= 1; i += 2) {
        double off = 0.0, ink;
        u.angle = 0.4f * (float)i;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_turned, &u));
        sf_read(&t.sf);
        memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
        ink = tex_ink(&t, NULL, NULL, NULL);
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &u.d));
        sf_read(&t.sf);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) off += abs((int)sf_at(&t.sf, x, y)[0] - (int)ref[(size_t)y * SF_PITCH + (size_t)x * 4u]) / 255.0;
        }
        if (ink < 100.0 || off > 0.15 * ink) {
            lnv_test_failf(__FILE__, __LINE__, "turned by %.1f: %.0f of %.0f pixels are elsewhere", (double)u.angle, off, ink);
        }
    }
    lnv_text_layout_destroy(ly);

    /* The dashes go with the letters. If one letter is paler, so is the line below it, and only there. */
    memset(&style, 0, sizeof(style));
    style.font.family = "TexFont";
    style.size = 32.0f;
    style.color = white;
    style.decoration = LNV_TEXT_UNDERLINE;
    ld.fonts = t.col;
    ld.text = "MMMM";
    ld.text_len = 4u;
    ld.styles = &style;
    ld.style_count = 1u;
    desc.change = tex_spread;
    desc.user = &s;
    for (i = 0; i < 4; ++i) {
        style.decoration_style = styles[i];
        LNV_REQUIRE(lnv_text_layout_create(t.eng, &ld, &ly) == LNV_OK);
        u.d.ly = ly;
        u.d.origin = lnv_vec2(11.0f, 20.0f);
        u.d.use_plain = true;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &u.d));
        sf_read(&t.sf);
        memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
        u.d.use_plain = false;
        u.d.origin.x = 4.0f;
        s.dx = 7.0f;
        s.dy = 0.0f;
        s.opacity = 1.0f;
        s.only = UINT32_MAX;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &u.d));
        sf_read(&t.sf);
        (void)tex_ink(&t, ref, NULL, &most);
        if (most > 8) lnv_test_failf(__FILE__, __LINE__, "style %d: moved by 7 DIP it is another line (%d)", i, most);
        if (styles[i] == LNV_TEXT_DECORATION_SOLID) {
            LNV_REQUIRE(lnv_text_layout_piece(ly, 1u, &p) && lnv_text_layout_decoration(ly, 0u, &dec));
            s.dx = 0.0f;
            s.opacity = 0.5f;
            s.only = 1u;
            LNV_CHECK_OK(sf_render(&t.sf, 1.0f, black, tex_draw_cb, &u.d));
            sf_read(&t.sf);
            y = (int)(u.d.origin.y + dec.rect.y + 0.5f * dec.rect.h);
            LNV_CHECK(sf_at(&t.sf, (int)(4.0f + p.box.x - 0.5f * p.box.w), y)[0] > 240u);
            LNV_CHECK(abs((int)sf_at(&t.sf, (int)(4.0f + p.box.x + 0.5f * p.box.w), y)[0] - 128) < 12);
            LNV_CHECK(sf_at(&t.sf, (int)(4.0f + p.box.x + 1.5f * p.box.w), y)[0] > 240u);
        }
        lnv_text_layout_destroy(ly);
    }
    free(ref);
    tex_destroy(&t);
}

/* RFC-0055: letters in a wide colour. On a transparent target in extended sRGB each pixel has as much of that colour as it has alpha; on an
 * ordinary one the text looks like one in lnv_color_fit_srgb8 of the colour. */
static double tex_half(const unsigned char *p)
{
    const uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8, e = (h >> 10) & 31u, m = h & 1023u;
    const double v = e == 0u ? ldexp((double)m, -24) : ldexp((double)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

static void tex_render_wide(TexFx *t, TexDrawCtx *d)
{
    LnvRender2DTarget target;
    LnvCanvas *c = NULL;
    memset(&target, 0, sizeof(target));
    target.size = (uint32_t)sizeof(target);
    target.texture = t->sf.rt;
    target.load = LNV_GPU_LOAD_CLEAR;
    target.content_scale = 1.0f;
    target.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
    target.headroom = 8.0f;
    LNV_CHECK_OK(lnv_gpu_begin_frame(t->sf.dev, NULL));
    LNV_REQUIRE(lnv_render2d_begin(t->sf.r2d, &target, &c) == LNV_OK);
    tex_draw_cb(c, d);
    LNV_CHECK_OK(lnv_canvas_error(c));
    LNV_CHECK_OK(lnv_render2d_end(t->sf.r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(t->sf.dev));
    sf_read(&t->sf);
}

static void run_text_ex_wide(LnvGpuBackend backend)
{
    const LnvColor p3 = lnv_color_light(lnv_color_p3(1.0f, 0.3f, 0.0f, 1.0f), 4.0f);
    const double want[3] = {lnv_linear_to_srgb(p3.r), lnv_linear_to_srgb(p3.g), -(double)lnv_linear_to_srgb(-p3.b)};
    LnvPaint wide = lnv_paint_wide(p3), fit;
    LnvTextDrawDesc desc = lnv_text_draw_desc_default();
    LnvTextLayout *ly;
    TexDrawCtx d;
    unsigned char *ref;
    double worst = 0.0, most = 0.0;
    int x, y, k;
    TexFx t;

    if (!tex_init_as(&t, backend, LNV_GPU_FORMAT_RGBA16_FLOAT)) return;
    ref = (unsigned char *)calloc(SF_PITCH, SF_H);
    LNV_REQUIRE(ref != NULL);
    ly = tex_layout(&t, "Hi ok", "TexFont", 24.0f, lnv_color8(255u, 255u, 255u, 255u), LNV_TEXT_UNDERLINE, lnv_color8(0u, 0u, 0u, 0u));
    d.ly = ly;
    d.origin = lnv_vec2(12.0f, 16.0f);
    d.desc = &desc;
    d.use_plain = false;
    desc.fill = &wide;
    desc.outline = &wide;
    desc.outline_width = 2.0f;
    tex_render_wide(&t, &d);
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            const unsigned char *p = t.sf.px + (size_t)y * SF_PITCH + (size_t)x * 8u;
            const double much = tex_half(p + 6);
            if (much > most) most = much;
            for (k = 0; k < 3; ++k) {
                const double off = fabs(tex_half(p + (size_t)k * 2u) - much * want[k]);
                if (!(off <= worst)) worst = off;
            }
        }
    }
    if (worst > 0.01 || most < 0.9) lnv_test_failf(__FILE__, __LINE__, "wide letters are %.4f away (the largest alpha: %.3f)", worst, most);
    lnv_text_layout_destroy(ly);
    tex_destroy(&t);

    if (tex_init(&t, backend)) {
        ly = tex_layout(&t, "Hi ok", "TexFont", 24.0f, lnv_color8(255u, 255u, 255u, 255u), LNV_TEXT_UNDERLINE, lnv_color8(0u, 0u, 0u, 0u));
        d.ly = ly;
        fit = lnv_paint_solid(lnv_color_fit_srgb8(p3));
        desc.fill = &fit;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(16u, 20u, 28u, 255u), tex_draw_cb, &d));
        sf_read(&t.sf);
        memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
        desc.fill = &wide;
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(16u, 20u, 28u, 255u), tex_draw_cb, &d));
        sf_read(&t.sf);
        sf_expect_same(&t.sf, ref, "wide letters on an ordinary target");
        lnv_text_layout_destroy(ly);
        tex_destroy(&t);
    }
    free(ref);
}

/* A baseline in the middle between two rows of pixels is there on every processor: some multiply and add with one rounding, some with two, and
 * what comes out is on either side of the middle. */
static void run_text_ex_middle(LnvGpuBackend backend)
{
    static const float below[] = {0.0f, 0.0005f, 0.002f};
    LnvTextMetrics m;
    LnvTextLayout *ly;
    TexDrawCtx d;
    unsigned char *ref;
    float size;
    size_t i;
    TexFx t;

    if (!tex_init(&t, backend)) return;
    ref = (unsigned char *)calloc(SF_PITCH, SF_H);
    LNV_REQUIRE(ref != NULL);
    for (size = 24.0f; size < 200.0f; size += 96.0f) {     /* from the atlas, and as a shape */
        float y;
        ly = tex_layout(&t, "H", "TexFont", size, lnv_color8(255u, 255u, 255u, 255u), 0u, lnv_color8(0u, 0u, 0u, 0u));
        lnv_text_layout_metrics(ly, &m);
        y = 70.5f - m.first_baseline;
        memset(&d, 0, sizeof(d));
        d.ly = ly;
        d.use_plain = true;
        for (i = 0u; i < sizeof(below) / sizeof(below[0]); ++i) {
            d.origin = lnv_vec2(12.0f, y - below[i]);
            LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(16u, 20u, 28u, 255u), tex_draw_cb, &d));
            sf_read(&t.sf);
            if (i == 0u) memcpy(ref, t.sf.px, (size_t)SF_PITCH * SF_H);
            else sf_expect_same(&t.sf, ref, "a baseline just above the middle");
        }
        d.origin = lnv_vec2(12.0f, y - 0.02f);
        LNV_CHECK_OK(sf_render(&t.sf, 1.0f, lnv_color8(16u, 20u, 28u, 255u), tex_draw_cb, &d));
        sf_read(&t.sf);
        LNV_CHECK(memcmp(ref, t.sf.px, (size_t)SF_PITCH * SF_H) != 0);
        lnv_text_layout_destroy(ly);
    }
    free(ref);
    tex_destroy(&t);
}

#define DEFINE_TEXT_EX_SUITE(name, backend_enum)                                                       \
    static void tex_##name##_wide(void) { run_text_ex_wide(backend_enum); }                            \
    static void tex_##name##_middle(void) { run_text_ex_middle(backend_enum); }                        \
    static void tex_##name##_aligned(void) { run_text_ex_aligned_and_marks(backend_enum); }            \
    static void tex_##name##_turns(void) { run_text_ex_turns_and_dashes(backend_enum); }               \
    static void tex_##name##_paints(void) { run_text_ex_paints_and_lines(backend_enum); }              \
    static void tex_##name##_pictures(void) { run_text_ex_outline_pictures(backend_enum); }            \
    static void tex_##name##_core(void) { run_text_ex_core(backend_enum); }                            \
    static void tex_##name##_grad_outline(void) { run_text_ex_gradient_outline_change(backend_enum); } \
    LNV_TEST_SUITE(render2d_text_ex_##name) = {                                                        \
        {"render2d." #name ".text_ex_core", tex_##name##_core},                                        \
        {"render2d." #name ".text_ex_wide", tex_##name##_wide},                                        \
        {"render2d." #name ".text_ex_middle", tex_##name##_middle},                                    \
        {"render2d." #name ".text_ex_gradient_outline_change", tex_##name##_grad_outline},             \
        {"render2d." #name ".text_ex_paints_and_lines", tex_##name##_paints},                          \
        {"render2d." #name ".text_ex_outline_pictures", tex_##name##_pictures},                        \
        {"render2d." #name ".text_ex_aligned_and_marks", tex_##name##_aligned},                        \
        {"render2d." #name ".text_ex_turns_and_dashes", tex_##name##_turns},                           \
    };                                                                                                 \
    LNV_TEST_SUITE_COUNT(render2d_text_ex_##name);

#else

#define DEFINE_TEXT_EX_SUITE(name, backend_enum)                                                       \
    static void tex_##name##_skip(void) { (void)(backend_enum); }                                      \
    LNV_TEST_SUITE(render2d_text_ex_##name) = {                                                        \
        {"render2d." #name ".text_ex_skip", tex_##name##_skip},                                        \
    };                                                                                                 \
    LNV_TEST_SUITE_COUNT(render2d_text_ex_##name);

#endif

#if defined(LNV_TEST_D3D11)
DEFINE_TEXT_EX_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_TEXT_EX_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_TEXT_EX_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_TEXT_EX_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_TEXT_EX_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
