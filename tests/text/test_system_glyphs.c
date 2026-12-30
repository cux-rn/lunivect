/*
 * Lunivect - tests: glyphs whose outline the system gives (KI-2260). Only Apple needs that way, so raster.c is here once more with it, and
 * with a "system" that reads an ordinary font: what comes out has to be what FreeType makes of the same font.
 * SPDX-License-Identifier: MIT
 */
#define lnv_text_raster_flush_borrowed_ sys_raster_flush_borrowed_
#define lnv_text_raster_uses_ sys_raster_uses_
#define lnv_text_raster_drop_unused_ sys_raster_drop_unused_
#define lnv_text_acquire_ft_face_ sys_acquire_ft_face_
#define lnv_text_ensure_raster_buf_ sys_ensure_raster_buf_
#define lnv_text_raster_destroy_ sys_raster_destroy_
#define lnv_text_rasterize_glyph sys_rasterize_glyph
#define lnv_text_glyph_outline sys_glyph_outline
#define lnv_text_plat_glyph_path_ sys_glyph_path_
#if !defined(__APPLE__)
#  define LNV_TEXT_NATIVE_GLYPHS_ 1
#endif
#include "../../src/text/raster.c"
#undef lnv_text_rasterize_glyph
#undef lnv_text_glyph_outline

#include "lnv_test.h"

LNV_API LnvResult lnv_text_rasterize_glyph(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph, const LnvGlyphRasterDesc *desc,
                                           LnvGlyphBitmap *out_bitmap);
LNV_API LnvResult lnv_text_glyph_outline(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph, float size, uint32_t synthesis,
                                         LnvPathData *out_path);

/* ==== The "system" =========================================================================== */

#define SYS_ODD 60000u          /* glyphs of our own from here on */
#define SYS_SPACE 60000u
#define SYS_NOT_OURS 60001u
#define SYS_HUGE 60002u
#define SYS_LOOSE 60003u

typedef struct SysOut {
    LnvTextSegmentFn_ add;
    void *user;
    float em, x, y, x0, y0;
    bool open;
} SysOut;

static void sys_point(SysOut *o, const FT_Vector *v, float *xy)
{
    xy[0] = (float)v->x / o->em;
    xy[1] = (float)v->y / o->em;
}

/* Core Text ends a contour where it has begun, and closes it then. */
static void sys_end(SysOut *o)
{
    const float xy[2] = {o->x0, o->y0};
    if (o->open && (o->x < o->x0 || o->x > o->x0 || o->y < o->y0 || o->y > o->y0)) o->add(o->user, LNV_PATH_LINE_TO, xy);
    if (o->open) o->add(o->user, LNV_PATH_CLOSE, xy);
    o->open = false;
}

static int sys_move(const FT_Vector *to, void *user)
{
    SysOut *o = (SysOut *)user;
    float xy[2];
    sys_end(o);
    sys_point(o, to, xy);
    o->x = o->x0 = xy[0];
    o->y = o->y0 = xy[1];
    o->open = true;
    o->add(o->user, LNV_PATH_MOVE_TO, xy);
    return 0;
}

static int sys_line(const FT_Vector *to, void *user)
{
    SysOut *o = (SysOut *)user;
    float xy[2];
    sys_point(o, to, xy);
    o->x = xy[0];
    o->y = xy[1];
    o->add(o->user, LNV_PATH_LINE_TO, xy);
    return 0;
}

static int sys_conic(const FT_Vector *c, const FT_Vector *to, void *user)
{
    SysOut *o = (SysOut *)user;
    float xy[4];
    sys_point(o, c, xy);
    sys_point(o, to, xy + 2);
    o->x = xy[2];
    o->y = xy[3];
    o->add(o->user, LNV_PATH_QUAD_TO, xy);
    return 0;
}

static int sys_cubic(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *user)
{
    SysOut *o = (SysOut *)user;
    float xy[6];
    sys_point(o, c1, xy);
    sys_point(o, c2, xy + 2);
    sys_point(o, to, xy + 4);
    o->x = xy[4];
    o->y = xy[5];
    o->add(o->user, LNV_PATH_CUBIC_TO, xy);
    return 0;
}

LnvResult sys_glyph_path_(LnvTextPlat_ *plat, const LnvFontFace *face, uint32_t glyph, LnvTextSegmentFn_ add, void *user)
{
    FT_Outline_Funcs funcs;
    FT_Face ft = NULL;
    SysOut out;
    uint32_t i;
    LnvResult r;
    FT_Error err;
    LNV_UNUSED(plat);
    if (glyph == SYS_SPACE) return LNV_OK;
    if (glyph == SYS_NOT_OURS) return LNV_ERR_NOT_FOUND;
    if (glyph == SYS_HUGE) {
        const float xy[2] = {0.5f, 0.5f};
        add(user, LNV_PATH_MOVE_TO, xy);
        for (i = 0u; i < 0x8000u; ++i) add(user, LNV_PATH_LINE_TO, xy);
        return LNV_OK;
    }
    if (glyph == SYS_LOOSE) {
        /* A square that is not closed, and contours of one point, which are nothing. */
        static const float at[4][2] = {{0.0f, 0.0f}, {0.0f, 0.5f}, {0.5f, 0.5f}, {0.5f, 0.0f}};
        add(user, LNV_PATH_MOVE_TO, at[2]);
        add(user, LNV_PATH_CLOSE, at[2]);
        add(user, LNV_PATH_MOVE_TO, at[1]);
        add(user, LNV_PATH_MOVE_TO, at[0]);
        for (i = 1u; i < 4u; ++i) add(user, LNV_PATH_LINE_TO, at[i]);
        add(user, LNV_PATH_MOVE_TO, at[3]);
        return LNV_OK;
    }
    r = rs_acquire_ft_face(face->owner_engine, face, &ft);
    if (r != LNV_OK) return r;
    err = FT_Load_Glyph(ft, glyph, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP);
    if (err != 0) return err == FT_Err_Out_Of_Memory ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_INVALID_DATA;
    memset(&funcs, 0, sizeof(funcs));
    funcs.move_to = sys_move;
    funcs.line_to = sys_line;
    funcs.conic_to = sys_conic;
    funcs.cubic_to = sys_cubic;
    funcs.shift = 6;                     /* the points between two curves are not in the font, and would be rounded to its units */
    memset(&out, 0, sizeof(out));
    out.add = add;
    out.user = user;
    out.em = (float)ft->units_per_EM * 64.0f;
    if (FT_Outline_Decompose(&ft->glyph->outline, &funcs, &out) != 0) return LNV_ERR_INVALID_DATA;
    sys_end(&out);
    return LNV_OK;
}

/* ==== The tests ============================================================================== */

typedef struct Sys {
    LnvTrackingAllocator t;
    LnvContext *ctx;
    LnvTextEngine *eng;
    LnvFontFace *face;           /* one that the "system" draws */
    LnvFontFace *own;            /* the same font, and FreeType draws */
} Sys;

static bool sys_open(Sys *s)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvTextBlob_ *blob = NULL;
    memset(s, 0, sizeof(*s));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&s->t, lnv_default_allocator()));
    cd.allocator = &s->t.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &s->ctx));
    LNV_CHECK_OK(lnv_text_engine_create(s->ctx, NULL, &s->eng));
    LNV_CHECK_OK(lnv_text_blob_from_file_(s->eng->alloc, LNV_TEXT_TEST_FONT_PATH, &blob));
    if (blob == NULL) return false;
    LNV_CHECK_OK(lnv_text_face_create_(s->eng, blob, 0u, NULL, NULL, 0u, false, &s->own));
    LNV_CHECK_OK(lnv_text_face_create_(s->eng, blob, 0u, NULL, NULL, 0u, false, &s->face));
    lnv_text_blob_release_(blob);
    if (s->own == NULL || s->face == NULL) return false;
    s->face->system_draws = true;
    return true;
}

static void sys_close(Sys *s)
{
    LnvAllocStats st;
    lnv_text_face_destroy_(s->eng, s->own);
    lnv_text_face_destroy_(s->eng, s->face);
    lnv_text_engine_destroy(s->eng);
    lnv_context_destroy(s->ctx);
    lnv_tracking_allocator_stats(&s->t, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&s->t);
}

static uint32_t sys_glyph(const Sys *s, uint32_t cp)
{
    hb_codepoint_t gid = 0u;
    LNV_CHECK(hb_font_get_nominal_glyph(s->own->hb_font, cp, &gid) != 0);
    return (uint32_t)gid;
}

static void test_same_pixels(void)
{
    static const char text[] = "ABOQRSaegimx&@%8";
    static const float sizes[] = {0.5f, 11.0f, 16.25f, 47.0f, 200.0f};
    Sys s;
    size_t i, k;
    LNV_REQUIRE(sys_open(&s));
    for (i = 0u; i + 1u < sizeof(text); ++i) {
        const uint32_t glyph = sys_glyph(&s, (uint32_t)(unsigned char)text[i]);
        for (k = 0u; k < LNV_ARRAY_COUNT(sizes) * 4u; ++k) {
            LnvGlyphRasterDesc d = lnv_glyph_raster_desc_default();
            LnvGlyphBitmap want, got;
            uint8_t *copy;
            uint32_t j, worst = 0u;
            double total = 0.0, shift = 0.0;
            size_t bytes;
            d.size_px = sizes[k / 4u];
            d.subpixel_x = (uint32_t)k % 4u;
            d.hinting = LNV_GLYPH_HINTING_NONE;
            d.synthesis = (i % 4u == 1u ? LNV_FONT_SYNTHETIC_BOLD : 0u) | (i % 4u == 2u ? LNV_FONT_SYNTHETIC_ITALIC : 0u);
            LNV_CHECK_OK(lnv_text_rasterize_glyph(s.eng, s.own, glyph, &d, &want));
            bytes = (size_t)want.pitch * want.height;
            copy = (uint8_t *)lnv_alloc(lnv_default_allocator(), bytes + 1u, 1u);
            LNV_REQUIRE(copy != NULL);
            if (bytes > 0u) memcpy(copy, want.pixels, bytes);
            LNV_CHECK_OK(sys_rasterize_glyph(s.eng, s.face, glyph, &d, &got));
            if (got.width != want.width || got.height != want.height || got.left != want.left || got.top != want.top || got.format != want.format ||
                got.pitch != want.pitch) {
                /* 1/64 of a pixel is what rounding may do: at an edge of the grid that is a column of the faintest gray. */
                const bool near_enough = abs((int)got.width - (int)want.width) <= 1 && abs((int)got.height - (int)want.height) <= 1 &&
                                         abs(got.left - want.left) <= 1 && abs(got.top - want.top) <= 1;
                if (!near_enough) lnv_test_failf(__FILE__, __LINE__, "'%c' at %.2f: %ux%u, not %ux%u", text[i], (double)d.size_px, got.width, got.height, want.width, want.height);
            } else {
                for (j = 0u; j < bytes; ++j) {
                    const uint32_t off = (uint32_t)abs((int)copy[j] - (int)got.pixels[j]);
                    worst = off > worst ? off : worst;
                    total += off;
                    shift += (int)got.pixels[j] - (int)copy[j];
                }
                /* FreeType rounds the points of the font to 1/64 of a pixel, and ours the ones between two curves as well: a level or two
                 * along a curve, more where the outline was made bolder after that; no letter is moved, and straight ones are the same. */
                if (worst > ((d.synthesis & LNV_FONT_SYNTHETIC_BOLD) != 0u ? 40u : 20u) || (k >= 4u && (total > (double)bytes || fabs(shift) > 0.5 * (double)bytes)) ||
                    ((text[i] == 'A' || text[i] == 'x') && worst > 0u)) {
                    lnv_test_failf(__FILE__, __LINE__, "'%c' at %.2f, %u: up to %u levels off, %.2f on average", text[i], (double)d.size_px, d.subpixel_x, worst,
                                   total / (double)bytes);
                }
            }
            lnv_free(lnv_default_allocator(), copy, bytes + 1u, 1u);
        }
    }
    sys_close(&s);
}

static void test_same_outline(void)
{
    static const char text[] = "AOg&";
    Sys s;
    size_t i;
    LNV_REQUIRE(sys_open(&s));
    for (i = 0u; i + 1u < sizeof(text); ++i) {
        const uint32_t glyph = sys_glyph(&s, (uint32_t)(unsigned char)text[i]);
        LnvPathData want, got;
        LnvVec2 *points;
        uint32_t k, n;
        LNV_CHECK_OK(lnv_text_glyph_outline(s.eng, s.own, glyph, 60.0f, LNV_FONT_SYNTHETIC_ITALIC, &want));
        n = want.point_count;
        points = (LnvVec2 *)lnv_alloc(lnv_default_allocator(), n * sizeof(LnvVec2), 8u);
        LNV_REQUIRE(points != NULL);
        memcpy(points, want.points, n * sizeof(LnvVec2));
        LNV_CHECK_OK(sys_glyph_outline(s.eng, s.face, glyph, 60.0f, LNV_FONT_SYNTHETIC_ITALIC, &got));
        LNV_CHECK_EQ_INT(got.point_count, n);
        for (k = 0u; k < n && k < got.point_count; ++k) {
            LNV_CHECK_NEAR(got.points[k].x, points[k].x, 0.05);
            LNV_CHECK_NEAR(got.points[k].y, points[k].y, 0.05);
        }
        lnv_free(lnv_default_allocator(), points, n * sizeof(LnvVec2), 8u);
    }
    sys_close(&s);
}

static void test_odd_ones(void)
{
    Sys s;
    LnvGlyphRasterDesc d = lnv_glyph_raster_desc_default();
    LnvGlyphBitmap bm;
    LnvPathData path;
    uint32_t i;
    LNV_REQUIRE(sys_open(&s));
    d.size_px = 20.0f;
    LNV_CHECK_OK(sys_rasterize_glyph(s.eng, s.face, SYS_SPACE, &d, &bm));
    LNV_CHECK(bm.width == 0u && bm.height == 0u && bm.pixels == NULL && bm.format == LNV_GLYPH_BITMAP_A8);
    LNV_CHECK_OK(sys_glyph_outline(s.eng, s.face, SYS_SPACE, 20.0f, 0u, &path));
    LNV_CHECK(path.verb_count == 0u && path.point_count == 0u);
    LNV_CHECK_EQ_INT(sys_rasterize_glyph(s.eng, s.face, SYS_NOT_OURS, &d, &bm), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(sys_glyph_outline(s.eng, s.face, SYS_NOT_OURS, 20.0f, 0u, &path), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(sys_rasterize_glyph(s.eng, s.face, SYS_HUGE, &d, &bm), LNV_ERR_LIMIT_EXCEEDED);

    LNV_CHECK_OK(sys_rasterize_glyph(s.eng, s.face, SYS_LOOSE, &d, &bm));
    LNV_CHECK(bm.width == 10u && bm.height == 10u && bm.left == 0 && bm.top == 10);
    LNV_CHECK(bm.pixels != NULL && bm.pixels[0] == 255u && bm.pixels[99] == 255u);

    /* What is nothing is not in the outline either: the square alone, and closed. */
    LNV_CHECK_OK(sys_glyph_outline(s.eng, s.face, SYS_LOOSE, 20.0f, 0u, &path));
    LNV_CHECK(path.verb_count >= 5u && path.verbs[0] == LNV_PATH_MOVE_TO && path.verbs[path.verb_count - 1u] == LNV_PATH_CLOSE);
    for (i = 1u; i < path.verb_count; ++i) LNV_CHECK(path.verbs[i] != LNV_PATH_MOVE_TO);
    sys_close(&s);
}

/* Without memory: the error, never half of a glyph, and the next time all of it. */
static void test_no_memory(void)
{
    Sys s;
    LnvGlyphRasterDesc d = lnv_glyph_raster_desc_default();
    LnvGlyphBitmap want, bm;
    LnvPathData path;
    int fail, outline;
    uint32_t glyph, points = 0u;
    LNV_REQUIRE(sys_open(&s));
    glyph = sys_glyph(&s, '@');
    d.size_px = 300.0f;
    LNV_CHECK_OK(lnv_text_rasterize_glyph(s.eng, s.own, glyph, &d, &want));
    LNV_CHECK_OK(lnv_text_glyph_outline(s.eng, s.own, glyph, 300.0f, 0u, &path));
    points = path.point_count;
    for (outline = 0; outline < 2; ++outline) {
        lnv_text_raster_destroy_(s.eng);                   /* its buffers have to grow again */
        for (fail = 0; fail < 60; ++fail) {
            LnvResult r;
            memset(&bm, 0, sizeof(bm));
            memset(&path, 0, sizeof(path));
            lnv_tracking_allocator_fail_after(&s.t, fail);
            r = outline == 0 ? sys_rasterize_glyph(s.eng, s.face, glyph, &d, &bm) : sys_glyph_outline(s.eng, s.face, glyph, 300.0f, 0u, &path);
            lnv_tracking_allocator_fail_after(&s.t, -1);
            if (r == LNV_OK) break;
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        }
        LNV_CHECK(fail > 0 && fail < 60);
        if (outline == 0) LNV_CHECK(bm.width == want.width && bm.height == want.height);
        else LNV_CHECK_EQ_INT(path.point_count, points);
    }
    sys_close(&s);
}

const LnvTestCase lnv_suite_text_system_glyphs[] = {
    {"text.system_glyphs.same_pixels", test_same_pixels},
    {"text.system_glyphs.same_outline", test_same_outline},
    {"text.system_glyphs.odd_ones", test_odd_ones},
    {"text.system_glyphs.no_memory", test_no_memory},
};
LNV_TEST_SUITE_COUNT(text_system_glyphs);
