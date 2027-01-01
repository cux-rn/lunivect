/*
 * Lunivect Render2D tests - lnv_canvas_push_blend_layer (T6-FX-06, RFC-0029 §5.1).
 * SPDX-License-Identifier: MIT
 *
 * The formulas are written here again, in double precision, from W3C "Compositing and Blending Level 1", ISO 32000 (PDF) and the
 * text of the RFC. What they are applied to is read back: what is behind the layer and what is in it, each drawn alone.
 */
#include "styles_fixture.h"

#if defined(LNV_RENDER2D_HAS_FILTERS) && !LNV_RENDER2D_HAS_FILTERS

/* ---- Built with LNV_RENDER2D_FILTERS=OFF ------------------------------------------------------------ */

typedef struct BmDisabled {
    LnvContext *ctx;
    uint32_t mode;
} BmDisabled;

static void bm_draw_disabled(LnvCanvas *c, void *user)
{
    const BmDisabled *d = (const BmDisabled *)user;
    LnvPaint ink = lnv_paint_solid(lnv_color8(200u, 40u, 30u, 255u));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.blend = (LnvCanvasBlend)d->mode;
    lnv_canvas_push_blend_layer(c, &l);
    if (lnv_canvas_error(c) == LNV_ERR_UNSUPPORTED) LNV_CHECK(strstr(lnv_context_last_error(d->ctx), "LNV_RENDER2D_FILTERS") != NULL);
    lnv_canvas_fill_rect(c, lnv_rect(20.0f, 20.0f, 40.0f, 40.0f), &ink);
    lnv_canvas_pop(c);
}

/* The modes that need what is behind a layer are refused, and the message says which option to turn on. The others work. */
static void run_blend_disabled(LnvGpuBackend backend)
{
    BmDisabled d;
    SfFx f;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    d.ctx = f.ctx;
    for (d.mode = 0u; d.mode <= (uint32_t)LNV_CANVAS_BLEND_XOR + 1u; ++d.mode) {
        /* What does not change the layer: black for ADD and SCREEN, white for NORMAL and MULTIPLY. */
        uint8_t under = d.mode == LNV_CANVAS_BLEND_ADD || d.mode == LNV_CANVAS_BLEND_SCREEN ? 0u : 255u;
        LnvResult want = d.mode <= LNV_CANVAS_BLEND_MULTIPLY ? LNV_OK : d.mode <= LNV_CANVAS_BLEND_XOR ? LNV_ERR_UNSUPPORTED : LNV_ERR_INVALID_ARGUMENT;
        LNV_CHECK_EQ_INT(sf_render(&f, 1.0f, lnv_color8(under, under, under, 255u), bm_draw_disabled, &d), want);
        if (want != LNV_OK) continue;
        sf_read(&f);
        LNV_CHECK(abs(sf_at(&f, 40, 40)[0] - 200) <= 2 && abs(sf_at(&f, 40, 40)[1] - 40) <= 2 && abs(sf_at(&f, 40, 40)[2] - 30) <= 2);
        LNV_CHECK_EQ_INT(sf_at(&f, 80, 40)[2], under);
    }
    sf_destroy(&f);
}

#define DEFINE_BLEND_SUITE(name, backend_enum)                                                       \
    static void bm_##name##_disabled(void) { run_blend_disabled(backend_enum); }                     \
    LNV_TEST_SUITE(render2d_blend_##name) = {                                                        \
        {"render2d." #name ".style_blend_disabled", bm_##name##_disabled},                           \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_blend_##name);

#else

#define BM_COUNT 36

static const char *const bm_names[BM_COUNT] = {
    "normal", "add", "screen", "multiply", "overlay", "darken", "lighten", "color dodge", "color burn", "hard light", "soft light", "difference",
    "exclusion", "hue", "saturation", "color", "luminosity", "subtract", "divide", "linear burn", "linear light", "vivid light", "pin light",
    "hard mix", "darker color", "lighter color", "src", "dst", "dst over", "src in", "dst in", "src out", "dst out", "src atop", "dst atop", "xor"};

typedef struct BmColor {
    double c[4];               /* premultiplied, 0..1 */
} BmColor;

/* ---- The formulas ----------------------------------------------------------------------------------- */

static double bm_min(double a, double b) { return a < b ? a : b; }
static double bm_max(double a, double b) { return a > b ? a : b; }

static double bm_dodge(double b, double s) { return b <= 0.0 ? 0.0 : s >= 1.0 ? 1.0 : bm_min(1.0, b / (1.0 - s)); }
static double bm_burn(double b, double s) { return b >= 1.0 ? 1.0 : s <= 0.0 ? 0.0 : 1.0 - bm_min(1.0, (1.0 - b) / s); }
static double bm_multiply(double b, double s) { return b * s; }
static double bm_screen(double b, double s) { return b + s - b * s; }
static double bm_hard_light(double b, double s) { return s <= 0.5 ? bm_multiply(b, 2.0 * s) : bm_screen(b, 2.0 * s - 1.0); }

static double bm_soft_light(double b, double s)
{
    double d = b <= 0.25 ? ((16.0 * b - 12.0) * b + 4.0) * b : sqrt(b);
    return s <= 0.5 ? b - (1.0 - 2.0 * s) * b * (1.0 - b) : b + (2.0 * s - 1.0) * (d - b);
}

static double bm_separable(int mode, double b, double s)
{
    switch (mode) {
    case LNV_CANVAS_BLEND_MULTIPLY: return bm_multiply(b, s);
    case LNV_CANVAS_BLEND_OVERLAY: return bm_hard_light(s, b);
    case LNV_CANVAS_BLEND_DARKEN: return bm_min(b, s);
    case LNV_CANVAS_BLEND_LIGHTEN: return bm_max(b, s);
    case LNV_CANVAS_BLEND_COLOR_DODGE: return bm_dodge(b, s);
    case LNV_CANVAS_BLEND_COLOR_BURN: return bm_burn(b, s);
    case LNV_CANVAS_BLEND_HARD_LIGHT: return bm_hard_light(b, s);
    case LNV_CANVAS_BLEND_SOFT_LIGHT: return bm_soft_light(b, s);
    case LNV_CANVAS_BLEND_DIFFERENCE: return fabs(b - s);
    case LNV_CANVAS_BLEND_EXCLUSION: return b + s - 2.0 * b * s;
    case LNV_CANVAS_BLEND_SUBTRACT: return bm_max(b - s, 0.0);
    case LNV_CANVAS_BLEND_DIVIDE: return b <= 0.0 ? 0.0 : s <= 0.0 ? 1.0 : bm_min(b / s, 1.0);
    case LNV_CANVAS_BLEND_LINEAR_BURN: return bm_max(b + s - 1.0, 0.0);
    case LNV_CANVAS_BLEND_LINEAR_LIGHT: return bm_max(0.0, bm_min(1.0, b + 2.0 * s - 1.0));
    case LNV_CANVAS_BLEND_VIVID_LIGHT: return s <= 0.5 ? bm_burn(b, 2.0 * s) : bm_dodge(b, 2.0 * s - 1.0);
    case LNV_CANVAS_BLEND_PIN_LIGHT: return s <= 0.5 ? bm_min(b, 2.0 * s) : bm_max(b, 2.0 * s - 1.0);
    case LNV_CANVAS_BLEND_HARD_MIX: return b + s >= 1.0 - 0.5 / 255.0 ? 1.0 : 0.0;
    default: return s;
    }
}

static double bm_lum(const double c[3]) { return 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2]; }
static double bm_sat(const double c[3]) { return bm_max(c[0], bm_max(c[1], c[2])) - bm_min(c[0], bm_min(c[1], c[2])); }

static void bm_set_lum(const double c[3], double l, double out[3])
{
    double d = l - bm_lum(c), n, x, lum;
    int i;
    for (i = 0; i < 3; ++i) out[i] = c[i] + d;
    lum = bm_lum(out);
    n = bm_min(out[0], bm_min(out[1], out[2]));
    x = bm_max(out[0], bm_max(out[1], out[2]));
    if (n < 0.0) for (i = 0; i < 3; ++i) out[i] = lum + (out[i] - lum) * lum / (lum - n);
    if (x > 1.0) for (i = 0; i < 3; ++i) out[i] = lum + (out[i] - lum) * (1.0 - lum) / (x - lum);
}

/* As in the specification: the largest component becomes s, the smallest 0, the middle one in proportion. */
static void bm_set_sat(const double c[3], double s, double out[3])
{
    int max = 0, min = 0, mid, i;
    for (i = 1; i < 3; ++i) {
        if (c[i] > c[max]) max = i;
        if (c[i] <= c[min]) min = i;
    }
    out[0] = out[1] = out[2] = 0.0;
    if (c[max] <= c[min]) return;
    mid = 3 - max - min;
    out[mid] = (c[mid] - c[min]) * s / (c[max] - c[min]);
    out[max] = s;
}

static void bm_mix(int mode, const double b[3], const double s[3], double out[3])
{
    double t[3];
    int i;
    switch (mode) {
    case LNV_CANVAS_BLEND_HUE: bm_set_sat(s, bm_sat(b), t); bm_set_lum(t, bm_lum(b), out); break;
    case LNV_CANVAS_BLEND_SATURATION: bm_set_sat(b, bm_sat(s), t); bm_set_lum(t, bm_lum(b), out); break;
    case LNV_CANVAS_BLEND_COLOR: bm_set_lum(s, bm_lum(b), out); break;
    case LNV_CANVAS_BLEND_LUMINOSITY: bm_set_lum(b, bm_lum(s), out); break;
    case LNV_CANVAS_BLEND_DARKER_COLOR: memcpy(out, bm_lum(s) < bm_lum(b) - 1e-4 ? s : b, 3u * sizeof(double)); break;
    case LNV_CANVAS_BLEND_LIGHTER_COLOR: memcpy(out, bm_lum(s) > bm_lum(b) + 1e-4 ? s : b, 3u * sizeof(double)); break;
    default: for (i = 0; i < 3; ++i) out[i] = bm_separable(mode, b[i], s[i]); break;
    }
}

/* What is over `under` when `src` lies on `dst` with `mode`; for the modes with colours `behind` is all that is to be seen there. */
static BmColor bm_composite(uint32_t mode, BmColor dst, BmColor behind, BmColor src)
{
    static const int fa[10] = {1, 0, 3, 2, 0, 3, 0, 2, 3, 3}, fb[10] = {0, 1, 1, 0, 2, 0, 3, 3, 2, 3};   /* 0, 1, alpha, 1 - alpha */
    double as = src.c[3], ad = dst.c[3], a, b, cs[3], cb[3], m[3];
    BmColor o;
    int i;
    if (mode == LNV_CANVAS_BLEND_ADD) {
        for (i = 0; i < 4; ++i) o.c[i] = bm_min(1.0, dst.c[i] + src.c[i]);
        return o;
    }
    if (mode >= LNV_CANVAS_BLEND_SRC) {
        a = fa[mode - 26] == 0 ? 0.0 : fa[mode - 26] == 1 ? 1.0 : fa[mode - 26] == 2 ? ad : 1.0 - ad;
        b = fb[mode - 26] == 0 ? 0.0 : fb[mode - 26] == 1 ? 1.0 : fb[mode - 26] == 2 ? as : 1.0 - as;
        for (i = 0; i < 4; ++i) o.c[i] = a * src.c[i] + b * dst.c[i];
        return o;
    }
    if (mode == LNV_CANVAS_BLEND_SCREEN) {
        for (i = 0; i < 4; ++i) o.c[i] = bm_screen(dst.c[i], src.c[i]);
        return o;
    }
    for (i = 0; i < 3; ++i) {
        cs[i] = as > 0.0 ? bm_min(1.0, src.c[i] / as) : 0.0;
        cb[i] = behind.c[3] > 0.0 ? bm_min(1.0, behind.c[i] / behind.c[3]) : 0.0;
    }
    bm_mix(mode, cb, cs, m);
    for (i = 0; i < 3; ++i) o.c[i] = as * ((1.0 - behind.c[3]) * cs[i] + behind.c[3] * m[i]) + (1.0 - as) * dst.c[i];
    o.c[3] = as + (1.0 - as) * ad;
    return o;
}

/* ---- Scenes ------------------------------------------------------------------------------------------ */

#define BM_BACK 1
#define BM_LAYER 2
#define BM_GROUP 4

typedef struct BmCase {
    int mode;
    int parts;                 /* BM_*: what is drawn */
    bool group;                /* BM_GROUP and the layer lie in a plain layer over BM_BACK */
    bool clip, blur;
    float opacity;
    LnvRect bounds;
    float outer_opacity;
} BmCase;

/* Cells of 8 x 8 pixels, 20 columns and 15 rows: all pairs of a few colours, with black, white, grey and every kind of alpha. */
static LnvColor8 bm_cell(int i)
{
    static const LnvColor8 fixed[12] = {{0, 0, 0, 255}, {255, 255, 255, 255}, {128, 128, 128, 255}, {255, 0, 0, 255}, {30, 200, 90, 255}, {30, 60, 250, 255},
                                        {0, 0, 0, 0}, {255, 255, 255, 130}, {240, 160, 20, 200}, {90, 20, 160, 110}, {127, 128, 129, 255}, {250, 251, 90, 60}};
    return fixed[i % 12];
}

static void bm_cells(LnvCanvas *c, bool source, int step)
{
    int x, y;
    for (y = 0; y < 15; ++y) {
        for (x = 0; x < 20; ++x) {
            LnvPaint p = lnv_paint_solid(bm_cell(source ? (x + y * 20) / 12 * step + 1 : x + y * 20));
            if (p.color.a != 0u) lnv_canvas_fill_rect(c, lnv_rect((float)x * 8.0f, (float)y * 8.0f, 8.0f, 8.0f), &p);
        }
    }
}

static const LnvColor8 bm_group_color = {200, 120, 40, 150};

static void bm_draw(LnvCanvas *c, void *user)
{
    const BmCase *k = (const BmCase *)user;
    LnvFilterOp blur = lnv_filter_blur(1.5f);
    LnvCanvasLayer l = lnv_canvas_layer_default(), g = lnv_canvas_layer_default();
    lnv_canvas_push_opacity(c, k->outer_opacity);
    if ((k->parts & BM_BACK) != 0) bm_cells(c, false, 1);
    if (k->group) lnv_canvas_push_layer(c, &g);
    if ((k->parts & BM_GROUP) != 0) {
        LnvPaint p = lnv_paint_solid(bm_group_color);
        lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 80.0f, 120.0f), &p);
    }
    if ((k->parts & BM_LAYER) != 0) {
        if (k->clip) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(20.0f, 14.0f, 120.0f, 90.0f), lnv_corner_radii(30.0f));
        l.blend = (LnvCanvasBlend)k->mode;
        l.opacity = k->opacity;
        l.bounds = k->bounds;
        if (k->blur) {
            l.filters = &blur;
            l.filter_count = 1u;
        }
        if (k->mode < 0) lnv_canvas_push_opacity(c, 1.0f);   /* drawn alone */
        else lnv_canvas_push_blend_layer(c, &l);
        bm_cells(c, true, 1);
        lnv_canvas_pop(c);
        if (k->clip) lnv_canvas_pop(c);
    }
    if (k->group) lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static bool bm_picture(SfFx *f, const BmCase *k, LnvColor8 clear, unsigned char *out)
{
    LnvResult r = sf_render(f, 1.0f, clear, bm_draw, (void *)(uintptr_t)k);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %d %s", k->mode < 0 ? "alone" : bm_names[k->mode], (int)r, lnv_context_last_error(f->ctx));
        return false;
    }
    sf_read(f);
    if (out != NULL) memcpy(out, f->px, (size_t)SF_PITCH * SF_H);
    return true;
}

static double bm_decode(double v, bool srgb) { return !srgb ? v : v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static double bm_encode(double v, bool srgb) { return !srgb ? v : v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055; }

static BmColor bm_load(const unsigned char *px, int x, int y, bool srgb, double scale)
{
    const unsigned char *p = px + (size_t)y * SF_PITCH + (size_t)x * 4u;
    BmColor o;
    int i;
    for (i = 0; i < 4; ++i) o.c[i] = bm_decode(p[i] / 255.0, srgb && i < 3) * scale;
    return o;
}

static BmColor bm_over(BmColor top, BmColor under)
{
    int i;
    for (i = 0; i < 4; ++i) top.c[i] += (1.0 - top.c[3]) * under.c[i];
    return top;
}

typedef struct BmInputs {
    unsigned char *back, *layer, *group, *cover;
    bool srgb;
} BmInputs;

static void bm_inputs(SfFx *f, BmInputs *in, bool srgb, LnvColor8 clear)
{
    static const LnvColor8 none = {0, 0, 0, 0};
    unsigned char **all[4];
    BmCase k;
    int i;
    all[0] = &in->back;
    all[1] = &in->layer;
    all[2] = &in->group;
    all[3] = &in->cover;
    in->srgb = srgb;
    for (i = 0; i < 4; ++i) {
        *all[i] = (unsigned char *)calloc(SF_PITCH, SF_H);
        LNV_REQUIRE(*all[i] != NULL);
        if (i == 3) continue;
        memset(&k, 0, sizeof(k));
        k.mode = -1;
        k.outer_opacity = 1.0f;
        k.parts = i == 0 ? BM_BACK : i == 1 ? BM_LAYER : BM_GROUP;
        (void)bm_picture(f, &k, i == 0 ? clear : none, *all[i]);
    }
}

static void bm_free(BmInputs *in)
{
    free(in->back);
    free(in->layer);
    free(in->group);
    free(in->cover);
}

/* What is behind the layer in a group: it is drawn once more, over what is below the group, into a target with 8 bits. Most GPUs round
 * the colour of the group to 8 bits before they blend it. Those of Apple blend the exact one, which can give a step more or less. */
static BmColor bm_behind_exact(BmColor under, int x)
{
    BmColor o = {{0.0, 0.0, 0.0, 0.0}};
    int i;
    if (x < 80) {   /* as in bm_draw */
        LnvColor8 g = bm_group_color;
        double a = g.a / 255.0;
        o.c[0] = g.r / 255.0 * a;
        o.c[1] = g.g / 255.0 * a;
        o.c[2] = g.b / 255.0 * a;
        o.c[3] = a;
    }
    o = bm_over(o, under);
    for (i = 0; i < 4; ++i) o.c[i] = floor(o.c[i] * 255.0 + 0.5) / 255.0;
    return o;
}

/* What the target holds at a pixel, 0..255 as it is stored. `nudge` moves the components of what is read by a part of a step. */
static BmColor bm_result(const BmInputs *in, const BmCase *k, int x, int y, const double nudge_back[3], const double nudge_layer[3], bool exact_group)
{
    BmColor under = bm_load(in->back, x, y, in->srgb, 1.0), src = bm_load(in->layer, x, y, in->srgb, (double)k->opacity), dst = under, res;
    double cover = 1.0;
    int i;
    if (k->group) dst = bm_load(in->group, x, y, in->srgb, 1.0);
    for (i = 0; i < 3; ++i) {
        dst.c[i] = bm_max(0.0, bm_min(dst.c[3], dst.c[i] * (1.0 + nudge_back[i])));
        src.c[i] = bm_max(0.0, bm_min(src.c[3], src.c[i] * (1.0 + nudge_layer[i])));
    }
    if (k->bounds.w > 0.0f && ((float)x < k->bounds.x || (float)y < k->bounds.y || (float)x >= k->bounds.x + k->bounds.w ||
                               (float)y >= k->bounds.y + k->bounds.h)) cover = 0.0;
    if (k->clip) cover *= in->cover[(size_t)y * SF_PITCH + (size_t)x * 4u + 3u] / 255.0;
    if (k->mode == LNV_CANVAS_BLEND_ADD) {   /* the sum has its limit after the coverage */
        for (i = 0; i < 4; ++i) src.c[i] *= cover;
        cover = 1.0;
    }
    res = bm_composite(k->mode, dst, !k->group ? dst : exact_group ? bm_behind_exact(under, x) : bm_over(dst, under), src);
    for (i = 0; i < 4; ++i) res.c[i] = dst.c[i] + (res.c[i] - dst.c[i]) * cover;
    if (k->group) res = bm_over(res, under);
    for (i = 0; i < 4; ++i) res.c[i] = 255.0 * bm_encode(bm_min(res.c[i], 1.0), in->srgb && i < 3);
    return res;
}

/* The picture that has just been read against the formulas. Some of them jump or divide by next to nothing: on an sRGB target, where
 * reading is not exact, a result counts that belongs to values half a percent away: of the backdrop, the layer, or one component. In
 * a group there are two ways to round what is behind the layer, and one of the two results has to be there. */
static void bm_expect(const SfFx *f, const BmInputs *in, const BmCase *k, const char *what, int tolerance)
{
    int x, y, i, v, n = 0, max = 0, at_x = 0, at_y = 0;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            double a[3] = {0.0, 0.0, 0.0}, b[3] = {0.0, 0.0, 0.0};
            BmColor lo = bm_result(in, k, x, y, a, b, false), hi = lo;
            for (v = 0; v < (in->srgb ? 21 : k->group ? 1 : 0); ++v) {
                BmColor o;
                for (i = 0; in->srgb && i < 3; ++i) {
                    a[i] = v < 9 ? (v / 3 == 0 ? 0.0 : v / 3 == 1 ? 0.005 : -0.005) : v < 15 && (v - 9) / 2 == i ? (v % 2 == 0 ? 0.005 : -0.005) : 0.0;
                    b[i] = v < 9 ? (v % 3 == 0 ? 0.0 : v % 3 == 1 ? 0.005 : -0.005) : v >= 15 && (v - 15) / 2 == i ? (v % 2 == 0 ? 0.005 : -0.005) : 0.0;
                }
                o = bm_result(in, k, x, y, a, b, !in->srgb);
                for (i = 0; i < 4; ++i) {
                    lo.c[i] = bm_min(lo.c[i], o.c[i]);
                    hi.c[i] = bm_max(hi.c[i], o.c[i]);
                }
            }
            for (i = 0; i < 4; ++i) {
                double g = sf_at(f, x, y)[i], d = in->srgb ? bm_max(bm_max(lo.c[i] - g, g - hi.c[i]), 0.0) : bm_min(fabs(g - lo.c[i]), fabs(g - hi.c[i]));
                if (d > tolerance + 0.5) n++;
                if (d <= max) continue;
                max = (int)ceil(d);
                at_x = x;
                at_y = y;
            }
        }
    }
    if (n != 0) {
        const unsigned char *g = sf_at(f, at_x, at_y), *b = in->back + (size_t)at_y * SF_PITCH + (size_t)at_x * 4u, *s = in->layer + (size_t)at_y * SF_PITCH + (size_t)at_x * 4u;
        lnv_test_failf(__FILE__, __LINE__, "%s, %s: %d components off, up to %d at (%d, %d): %d %d %d %d; behind %d %d %d %d, layer %d %d %d %d", bm_names[k->mode], what, n, max,
                       at_x, at_y, g[0], g[1], g[2], g[3], b[0], b[1], b[2], b[3], s[0], s[1], s[2], s[3]);
    }
}

static void run_blend_formulas(LnvGpuBackend backend)
{
    static const LnvColor8 white = {255, 255, 255, 255}, none = {0, 0, 0, 0};
    SfFx f;
    BmInputs in;
    int mode, v;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (v = 0; v < 2; ++v) {
        bm_inputs(&f, &in, false, v == 0 ? none : white);
        for (mode = 0; mode < BM_COUNT; ++mode) {
            BmCase k;
            memset(&k, 0, sizeof(k));
            k.mode = mode;
            k.parts = BM_BACK | BM_LAYER;
            k.opacity = k.outer_opacity = 1.0f;
            if (!bm_picture(&f, &k, v == 0 ? none : white, NULL)) continue;
            bm_expect(&f, &in, &k, v == 0 ? "over transparent" : "over white", 2);
        }
        bm_free(&in);
    }
    sf_destroy(&f);
}

/* Bounds, clip, opacity, a plain group between, filters, a target with sRGB. */
static void run_blend_places(LnvGpuBackend backend)
{
    static const LnvColor8 none = {0, 0, 0, 0};
    SfFx f;
    BmInputs in;
    BmCase k;
    int mode, v, x, y;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    bm_inputs(&f, &in, false, none);
    for (y = 0; y < SF_H; ++y) {   /* the coverage of the clip in bm_draw */
        for (x = 0; x < SF_W; ++x) {
            double dx = fabs(x + 0.5 - 80.0) - 30.0, dy = fabs(y + 0.5 - 59.0) - 15.0;   /* half the size less the radius */
            double d = hypot(dx > 0.0 ? dx : 0.0, dy > 0.0 ? dy : 0.0) + bm_min(bm_max(dx, dy), 0.0) - 30.0;
            in.cover[(size_t)y * SF_PITCH + (size_t)x * 4u + 3u] = (unsigned char)floor(255.0 * bm_max(0.0, bm_min(1.0, 0.5 - d)) + 0.5);
        }
    }
    for (mode = 1; mode < BM_COUNT; ++mode) {
        for (v = 0; v < 4; ++v) {
            static const char *const names[4] = {"bounds", "opacity", "clip", "group"};
            memset(&k, 0, sizeof(k));
            k.mode = mode;
            k.parts = BM_BACK | BM_LAYER;
            k.opacity = k.outer_opacity = 1.0f;
            if (v == 0) k.bounds = lnv_rect(24.0f, 17.0f, 100.0f, 70.0f);
            if (v == 1) k.opacity = 0.4f;
            if (v == 2) k.clip = true;
            if (v == 3) {
                k.group = true;
                k.parts |= BM_GROUP;
            }
            if (!bm_picture(&f, &k, none, NULL)) continue;
            bm_expect(&f, &in, &k, names[v], 3);
        }
    }
    bm_free(&in);
    sf_destroy(&f);

    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB)) return;
    bm_inputs(&f, &in, true, none);
    for (mode = 1; mode < BM_COUNT; ++mode) {
        memset(&k, 0, sizeof(k));
        k.mode = mode;
        k.parts = BM_BACK | BM_LAYER;
        k.opacity = k.outer_opacity = 1.0f;
        if (!bm_picture(&f, &k, none, NULL)) continue;
        bm_expect(&f, &in, &k, "sRGB target", 3);
    }
    bm_free(&in);
    sf_destroy(&f);
}

/* An empty or invisible layer, one with a filter, a target that is loaded. */
typedef struct BmSpecial {
    int which;
} BmSpecial;

static void bm_draw_special(LnvCanvas *c, void *user)
{
    const BmSpecial *k = (const BmSpecial *)user;
    LnvPaint red = lnv_paint_solid(lnv_color8(255, 0, 0, 255)), blue = lnv_paint_solid(lnv_color8(0, 0, 255, 255));
    LnvFilterOp blur = lnv_filter_blur(4.0f);
    LnvCanvasLayer l = lnv_canvas_layer_default();
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 160.0f, 120.0f), &red);
    l.bounds = lnv_rect(40.0f, 30.0f, 80.0f, 60.0f);
    l.blend = k->which == 5 ? LNV_CANVAS_BLEND_DST_OUT : LNV_CANVAS_BLEND_DST_IN;
    if (k->which == 1) l.opacity = 0.0f;
    if (k->which == 2) lnv_canvas_push_opacity(c, 0.0f);
    if (k->which == 3) {
        l.blend = LNV_CANVAS_BLEND_SRC;
        l.filters = &blur;
        l.filter_count = 1u;
    }
    if (k->which == 4) l.bounds = lnv_rect(500.0f, 0.0f, 10.0f, 10.0f);
    lnv_canvas_push_blend_layer(c, &l);
    if (k->which != 0) lnv_canvas_fill_rect(c, lnv_rect(60.0f, 40.0f, 40.0f, 40.0f), &blue);
    lnv_canvas_pop(c);
    if (k->which == 2) lnv_canvas_pop(c);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f), &blue);   /* the canvas is as it was before */
}

/* Two colours that are different and equally light: 0.3 * 118 = 0.59 * 60. What is behind stays. */
static void bm_draw_equal(LnvCanvas *c, void *user)
{
    const LnvPaint back = lnv_paint_solid(lnv_color8(118, 0, 40, 255)), front = lnv_paint_solid(lnv_color8(0, 60, 40, 255));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.blend = *(const LnvCanvasBlend *)user;
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 160.0f, 120.0f), &back);
    lnv_canvas_push_blend_layer(c, &l);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 80.0f, 120.0f), &front);
    lnv_canvas_pop(c);
}

static void run_blend_special(LnvGpuBackend backend)
{
    LnvCanvasBlend equal;
    SfFx f;
    BmSpecial k;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (k.which = 0; k.which < 6; ++k.which) {
        const unsigned char *in, *mid, *out, *corner;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), bm_draw_special, &k));
        sf_read(&f);
        in = sf_at(&f, 45, 35);
        mid = sf_at(&f, 80, 60);
        out = sf_at(&f, 20, 60);
        corner = sf_at(&f, 5, 5);
        LNV_CHECK(corner[0] == 0 && corner[2] == 255 && corner[3] == 255);
        LNV_CHECK(out[0] == 255 && out[2] == 0 && out[3] == 255);
        if (k.which <= 2) LNV_CHECK(in[3] == 0 && mid[3] == 0);          /* nothing in the mask: all is cleared */
        if (k.which == 3) LNV_CHECK(in[0] == 0 && in[3] < 60 && mid[2] > 240 && mid[3] > 240);
        if (k.which == 4) LNV_CHECK(in[0] == 255 && mid[0] == 255);
        if (k.which == 5) LNV_CHECK(in[0] == 255 && in[3] == 255 && mid[3] == 0);
    }
    for (equal = LNV_CANVAS_BLEND_DARKER_COLOR; equal <= LNV_CANVAS_BLEND_LIGHTER_COLOR; ++equal) {
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), bm_draw_equal, &equal));
        sf_read(&f);
        LNV_CHECK(sf_at(&f, 40, 60)[0] == 118 && sf_at(&f, 40, 60)[1] == 0 && sf_at(&f, 120, 60)[0] == 118);
    }
    sf_destroy(&f);
}

static void bm_draw_many(LnvCanvas *c, void *user)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int i;
    (void)user;
    bm_cells(c, false, 1);
    for (i = 3; i < BM_COUNT; ++i) {
        LnvPaint p = lnv_paint_solid(bm_cell(i * 5 + 1));
        l.blend = (LnvCanvasBlend)i;
        l.bounds = lnv_rect((float)(i % 8) * 18.0f, (float)(i / 8) * 22.0f, 30.0f, 30.0f);
        lnv_canvas_push_blend_layer(c, &l);
        lnv_canvas_fill_ellipse(c, l.bounds, &p);
        lnv_canvas_pop(c);
    }
}

static void bm_draw_bad(LnvCanvas *c, void *user)
{
    int which = *(const int *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.blend = LNV_CANVAS_BLEND_OVERLAY;
    if (which == 0) lnv_canvas_push_layer(c, &l);
    if (which == 1) lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_OVERLAY);
    if (which == 2) lnv_canvas_push_blend_layer(c, NULL);
    if (which == 3) l.blend = 36u;
    if (which == 4) l.size = 4u;
    if (which == 5) l.opacity = 2.0f;
    if (which == 6) l.bounds.x = NAN;
    if (which == 7) { l.blend = LNV_CANVAS_BLEND_SRC; l.opacity = NAN; }
    if (which >= 3) lnv_canvas_push_blend_layer(c, &l);
}

static void run_blend_errors(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    SfFx f;
    int i;
    if (want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(want); return; }
    for (i = 0; i < 8; ++i) LNV_CHECK_EQ_INT(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), bm_draw_bad, &i), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), bm_draw_many, NULL));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    for (i = 0; i < 120; i += sf_failure_step(backend, 17)) {
        LnvResult r;
        bool whole;
        lnv_render2d_destroy(f.r2d);
        f.r2d = NULL;
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        lnv_tracking_allocator_fail_after(&f.tracker, i);
        r = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), bm_draw_many, NULL);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        whole = sf_whole(&f, r);
        if (r != LNV_OK && r != LNV_ERR_OUT_OF_MEMORY) lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d", i, (int)r);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), bm_draw_many, NULL));
        sf_read(&f);
        sf_expect_same(&f, want, "after allocation");
        if (whole) break;
    }
    LNV_CHECK(i > 3 && i < 120);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), bm_draw_many, NULL));
    sf_read(&f);
    sf_expect_same(&f, want, "after the loss of the device");
    /* On a target that is loaded: nothing is behind the layer that Render2D knows, but the operators without it work. */
    f.load = LNV_GPU_LOAD_LOAD;
    {
        BmSpecial k;
        k.which = 5;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), bm_draw_special, &k));
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), bm_draw_many, NULL));
    }
    sf_destroy(&f);
    free(want);
}

#define DEFINE_BLEND_SUITE(name, backend_enum)                                                       \
    static void bm_##name##_formulas(void) { run_blend_formulas(backend_enum); }                     \
    static void bm_##name##_places(void) { run_blend_places(backend_enum); }                         \
    static void bm_##name##_special(void) { run_blend_special(backend_enum); }                       \
    static void bm_##name##_errors(void) { run_blend_errors(backend_enum); }                         \
    LNV_TEST_SUITE(render2d_blend_##name) = {                                                        \
        {"render2d." #name ".style_blend_formulas", bm_##name##_formulas},                           \
        {"render2d." #name ".style_blend_places", bm_##name##_places},                               \
        {"render2d." #name ".style_blend_special", bm_##name##_special},                             \
        {"render2d." #name ".style_blend_errors", bm_##name##_errors},                               \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_blend_##name);

#endif /* LNV_RENDER2D_HAS_FILTERS */

#if defined(LNV_TEST_D3D11)
DEFINE_BLEND_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_BLEND_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_BLEND_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_BLEND_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_BLEND_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
