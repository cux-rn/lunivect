/*
 * Lunivect UI tests - colors beyond sRGB in properties and themes (T6-REF-01, RFC-0055 §4.6).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "widgets/widget_common.h"
#include "ui_gpu.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/core/color_ops.h"
#include "lunivect/ui_pickers.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { WC_W = 160, WC_H = 160, WC_PITCH = 1280 };

typedef struct WcFx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvTextEngine *text;
    LnvFontCollection *fonts;
    uint8_t *ttf;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;                 /* RGBA16_FLOAT */
    int64_t now_ns;
} WcFx_;

static LnvColor wc_rgb(float r, float g, float b, float a)
{
    LnvColor c;
    c.r = r;
    c.g = g;
    c.b = b;
    c.a = a;
    return c;
}

static LnvPaint wc_linear(float x, float y)   /* from the top left corner; without its stops */
{
    LnvPaint p = lnv_paint_solid(lnv_color8(0, 0, 0, 0));
    p.kind = LNV_PAINT_LINEAR_GRADIENT;
    p.p1 = lnv_vec2(x, y);
    return p;
}

static LnvValue wc_dp(float dip) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_LENGTH; v.u.length = lnv_length_dp(dip); return v; }
static LnvValue wc_float(float f) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_FLOAT; v.u.f = f; return v; }

static bool wc_open(WcFx_ *f, LnvTheme *theme, bool gpu)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->now_ns = 1000LL * LNV_NS_PER_MS;
    cd.flags = LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_PANIC_ON_LEAK | LNV_CONTEXT_CHECK_THREAD;
    if (theme == NULL && lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL)
    if (gpu) {
        LnvGpuDeviceDesc dd = ui_test_gpu_desc();
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        size_t size = 0u;
        if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) return false;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
        td.width = WC_W;
        td.height = WC_H;
        td.mip_levels = td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)WC_PITCH * WC_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) != LNV_OK || lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) return false;
        f->px = (uint8_t *)calloc(WC_PITCH, WC_H);
        LNV_CHECK_OK(lnv_text_engine_create(f->ctx, NULL, &f->text));
        f->ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &size);
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = f->ttf;
        src.data_size = size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_CHECK_OK(lnv_font_collection_create(f->text, &fcd, &f->fonts));
        ud.render2d = f->r2d;
        ud.text = f->text;
        ud.fonts = f->fonts;
    }
#else
    if (gpu) return false;
#endif
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_ui_register_widget_color_picker(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_color_well(f->ui));
    return true;
}

static void wc_close(WcFx_ *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    if (f->fonts != NULL) lnv_font_collection_release(f->fonts);
    if (f->text != NULL) lnv_text_engine_destroy(f->text);
    free(f->ttf);
    lnv_context_destroy(f->ctx);
}

static void wc_step(WcFx_ *f, int ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += ms * LNV_NS_PER_MS;
    fi.width = (float)WC_W;
    fi.height = (float)WC_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static LnvNode wc_add(WcFx_ *f, LnvNode parent, LnvWidgetClassId cls, float x, float y, float w, float h)
{
    LnvNode n = {0u};
    LnvValue v;
    LNV_CHECK_OK(lnv_node_create(f->ui, cls, &n));
    if (w > 0.0f) {
        v = wc_dp(w);
        LNV_CHECK_OK(lnv_node_set(f->ui, n, LNV_PROP_WIDTH, &v));
        v = wc_dp(h);
        LNV_CHECK_OK(lnv_node_set(f->ui, n, LNV_PROP_HEIGHT, &v));
    }
    v = wc_dp(x);
    LNV_CHECK_OK(lnv_node_set(f->ui, n, LNV_PROP_ABSOLUTE_LEFT, &v));
    v = wc_dp(y);
    LNV_CHECK_OK(lnv_node_set(f->ui, n, LNV_PROP_ABSOLUTE_TOP, &v));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    return n;
}

static LnvValue wc_get(WcFx_ *f, LnvNode n, LnvPropId prop)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f->ui, n, prop, &v));
    return v;
}

static bool wc_near(float a, float b) { return fabsf(a - b) <= 2e-6f * (1.0f + fabsf(b)); }
static bool wc_same8(LnvColor8 a, LnvColor8 b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

static bool wc_is_color(const LnvColor *a, LnvColor b)
{
    return wc_near(a->r, b.r) && wc_near(a->g, b.g) && wc_near(a->b, b.b) && wc_near(a->a, b.a);
}

/* `v` is `c` with the nearest color beside it: a COLOR_WIDE, or a brush of one color. */
static bool wc_is(LnvValue v, LnvValueType type, LnvColor c)
{
    const LnvColor8 n = lnv_color_fit_srgb8(c);
    if (v.type != type) return false;
    if (type == LNV_VALUE_COLOR_WIDE) return wc_is_color(&v.u.wide.color, c) && wc_same8(v.u.wide.nearest, n);
    {
        const LnvColor got = wc_rgb(v.u.brush.p0.x, v.u.brush.p0.y, v.u.brush.p1.x, v.u.brush.p1.y);
        return v.u.brush.kind == (LNV_PAINT_SOLID | LNV_PAINT_WIDE) && wc_is_color(&got, c) && wc_same8(v.u.brush.color, n);
    }
}

/* ---- properties --------------------------------------------------------------------------------- */

static void test_wide_values(void)
{
    const LnvColor orange = lnv_color_p3(1.0f, 0.45f, 0.1f, 1.0f), hot = lnv_color_light(orange, 4.0f), clear = lnv_color_p3(0.0f, 1.0f, 0.0f, 0.0f);
    WcFx_ f;
    LnvNode page, child;
    LnvValue v, wide = lnv_value_color_wide(orange), bad;
    LnvWideStop stops[3];
    LnvGradientStop plain[3];
    uint32_t i;
    LNV_REQUIRE(wc_open(&f, NULL, false));
    page = wc_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 0.0f, 0.0f);
    child = wc_add(&f, page, LNV_WIDGET_PANEL, 0.0f, 0.0f, 10.0f, 10.0f);

    /* A Color and a Brush, there and back; what inherits it has it too. */
    LNV_CHECK_OK(lnv_node_set(f.ui, page, LNV_PROP_FOREGROUND, &wide));
    LNV_CHECK(wc_is(wc_get(&f, page, LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, orange));
    LNV_CHECK(wc_is(wc_get(&f, child, LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, orange));
    wc_step(&f, 16);
    LNV_CHECK(wc_same8(lnv_ui_get_node_(f.ui, child)->inherit_cache.foreground, lnv_color_fit_srgb8(orange)));
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &wide));
    LNV_CHECK(wc_is(wc_get(&f, child, LNV_PROP_BACKGROUND), LNV_VALUE_BRUSH, orange));
    v = lnv_value_brush(lnv_paint_wide(hot));
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(wc_is(wc_get(&f, child, LNV_PROP_BACKGROUND), LNV_VALUE_BRUSH, hot));
    v = lnv_value_color_wide(clear);
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK(wc_is(wc_get(&f, child, LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, clear));
    wc_step(&f, 16);

    /* The same once more changes nothing; as little more as a float has is a change. */
    lnv_ui_get_node_(f.ui, child)->dirty = 0u;
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK_EQ_INT(lnv_ui_get_node_(f.ui, child)->dirty, 0);
    v.u.wide.color.g = nextafterf(v.u.wide.color.g, 2.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_FOREGROUND, &v));
    LNV_CHECK(lnv_ui_get_node_(f.ui, child)->dirty != 0u);

    /* Gradients: the stops are the UI's own. */
    stops[0] = lnv_wide_stop(0.0f, orange);
    stops[1] = lnv_wide_stop(0.5f, hot);
    stops[2] = lnv_wide_stop(1.0f, lnv_color8_to_linear(lnv_color8(1, 2, 3, 4)));
    v = lnv_value_brush(lnv_paint_wide_stops(wc_linear(1.0f, 1.0f), stops, 3u));
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v));
    memset(stops, 0x7F, sizeof(stops));
    v = wc_get(&f, child, LNV_PROP_BACKGROUND);
    LNV_REQUIRE(v.type == LNV_VALUE_BRUSH && v.u.brush.kind == (LNV_PAINT_LINEAR_GRADIENT | LNV_PAINT_WIDE) && v.u.brush.stop_count == 3u);
    {
        const LnvWideStop *got = (const LnvWideStop *)(const void *)v.u.brush.stops;
        LNV_CHECK(got[0].stop.offset == 0.0f && got[1].stop.offset == 0.5f && got[2].stop.offset == 1.0f);
        LNV_CHECK(wc_is_color(&got[0].color, orange) && wc_is_color(&got[1].color, hot) && got[2].stop.color.a == 4u);
        LNV_CHECK(wc_same8(got[0].stop.color, lnv_color_fit_srgb8(orange)));
        stops[0] = got[0];
        stops[1] = got[1];
        stops[2] = got[2];
    }
    wc_step(&f, 16);
    lnv_ui_get_node_(f.ui, child)->dirty = 0u;
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v));     /* its own stops, handed back */
    LNV_CHECK_EQ_INT(lnv_ui_get_node_(f.ui, child)->dirty, 0);
    stops[2].color.b += 1.0f;                                              /* where the nearest color is not looked at */
    v.u.brush.stops = &stops[0].stop;
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(lnv_ui_get_node_(f.ui, child)->dirty != 0u);
    for (i = 0u; i < 3u; ++i) plain[i] = stops[i].stop;                    /* the same without: the blocks have other sizes */
    v.u.brush.kind = LNV_PAINT_LINEAR_GRADIENT;
    v.u.brush.stops = plain;
    LNV_CHECK_OK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK(wc_get(&f, child, LNV_PROP_BACKGROUND).u.brush.kind == LNV_PAINT_LINEAR_GRADIENT);
    LNV_CHECK_OK(lnv_node_clear(f.ui, child, LNV_PROP_BACKGROUND));

    /* What is none, and where it does not belong */
    bad = wide;
    bad.u.wide.color.g = (float)NAN;
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_FOREGROUND, &bad) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &bad) == LNV_ERR_INVALID_ARGUMENT);
    bad.u.wide.color.g = (float)INFINITY;
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_FOREGROUND, &bad) == LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < 3u; ++i) {
        const float a[3] = {-0.1f, 1.1f, (float)NAN};
        bad = wide;
        bad.u.wide.color.a = a[i];
        LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_FOREGROUND, &bad) == LNV_ERR_INVALID_ARGUMENT);
    }
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_OPACITY, &wide) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_WIDTH, &wide) == LNV_ERR_INVALID_ARGUMENT);
    v = lnv_value_brush(lnv_paint_wide(orange));
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_FOREGROUND, &v) == LNV_ERR_INVALID_ARGUMENT);   /* a Color is no Brush, as ever */
    v.u.brush.kind = LNV_PAINT_WIDE | 9u;
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v) == LNV_ERR_INVALID_ARGUMENT);
    v.u.brush.kind = LNV_PAINT_WIDE | LNV_PAINT_LINEAR_GRADIENT;
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v) == LNV_ERR_INVALID_ARGUMENT);   /* without stops */
    stops[1].stop.offset = 2.0f;
    v.u.brush.stops = &stops[0].stop;
    v.u.brush.stop_count = 3u;
    LNV_CHECK(lnv_node_set(f.ui, child, LNV_PROP_BACKGROUND, &v) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(wc_is(wc_get(&f, page, LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, orange));       /* none of that changed anything */
    wc_close(&f);
}

/* ---- themes -------------------------------------------------------------------------------------- */

static void test_wide_theme(void)
{
    const LnvColor accent = lnv_color_p3(1.0f, 0.2f, 0.1f, 1.0f), ink = lnv_color_p3(0.1f, 1.0f, 0.2f, 0.5f), edge = lnv_color_p3(0.0f, 0.0f, 1.0f, 1.0f);
    LnvThemeToken tokens[3];
    LnvStyleSetter set[4];
    LnvStyleRule rule;
    LnvThemeDesc td;
    LnvTheme *theme = NULL, *base = NULL;
    LnvWideStop stops[2];
    WcFx_ f;
    LnvNode page, n;
    LnvValue v;
    LNV_REQUIRE(wc_open(&f, NULL, false));
    memset(tokens, 0, sizeof(tokens));
    memset(set, 0, sizeof(set));
    memset(&rule, 0, sizeof(rule));
    memset(&td, 0, sizeof(td));
    stops[0] = lnv_wide_stop(0.0f, accent);
    stops[1] = lnv_wide_stop(1.0f, ink);
    tokens[0].name = "color.accent";
    tokens[0].value = lnv_value_color_wide(accent);
    tokens[1].name = "app.ink";
    tokens[1].value = lnv_value_color_wide(ink);
    tokens[2].name = "app.fade";
    tokens[2].value = lnv_value_brush(lnv_paint_wide_stops(wc_linear(0.0f, 1.0f), stops, 2u));
    set[0].property = "background";
    set[0].token = "color.accent";                    /* a color where a brush is wanted */
    set[1].property = "foreground";
    set[1].token = "app.ink";
    set[2].property = "borderBrush";
    set[2].value = lnv_value_color_wide(edge);        /* and one without a token */
    rule.style_class = "hot";
    rule.setters = set;
    rule.setter_count = 3u;
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &base) == LNV_OK);
    td.size = (uint32_t)sizeof(td);
    td.base = base;
    td.tokens = tokens;
    td.token_count = 3u;
    td.rules = &rule;
    td.rule_count = 1u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &theme));
    lnv_theme_release(base);
    LNV_REQUIRE(theme != NULL);
    memset(stops, 0x7F, sizeof(stops));
    LNV_CHECK_OK(lnv_theme_token(theme, "color.accent", &v));
    LNV_CHECK(wc_is(v, LNV_VALUE_COLOR_WIDE, accent));
    LNV_CHECK_OK(lnv_theme_token(theme, "app.fade", &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH && v.u.brush.kind == (LNV_PAINT_LINEAR_GRADIENT | LNV_PAINT_WIDE) &&
              wc_is_color(&((const LnvWideStop *)(const void *)v.u.brush.stops)[1].color, ink));

    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    page = wc_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 0.0f, 0.0f);
    n = wc_add(&f, page, LNV_WIDGET_PANEL, 0.0f, 0.0f, 10.0f, 10.0f);
    LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "hot"));
    wc_step(&f, 16);
    LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_BACKGROUND), LNV_VALUE_BRUSH, accent));
    LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, ink));
    LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_BORDER_BRUSH), LNV_VALUE_BRUSH, edge));
    /* Inside of the controls: the nearest color, from the same token. */
    LNV_CHECK(wc_same8(lnv_w_theme_color_(f.ui, lnv_ui_get_node_(f.ui, n), "color.accent", lnv_color8(1, 2, 3, 4)), lnv_color_fit_srgb8(accent)));
    LNV_CHECK(wc_same8(lnv_w_theme_color_(f.ui, lnv_ui_get_node_(f.ui, n), "app.fade", lnv_color8(1, 2, 3, 4)), lnv_color8(1, 2, 3, 4)));

    /* Not a color: no theme with it. */
    tokens[0].value.u.wide.color.r = (float)NAN;
    td.base = NULL;
    lnv_theme_release(theme);
    theme = NULL;
    LNV_CHECK(lnv_theme_create(f.ctx, &td, &theme) == LNV_ERR_INVALID_ARGUMENT && theme == NULL);
    tokens[0].value.u.wide.color.r = 0.0f;
    set[2].value.u.wide.color.a = 2.0f;
    LNV_CHECK(lnv_theme_create(f.ctx, &td, &theme) == LNV_ERR_INVALID_ARGUMENT && theme == NULL);
    wc_close(&f);
}

/* ---- transitions ------------------------------------------------------------------------------- */

/* One of the two colors `v` shows. */
static LnvColor wc_wide_of(LnvValue v)
{
    if (v.type == LNV_VALUE_COLOR_WIDE) return v.u.wide.color;
    if (v.type == LNV_VALUE_COLOR) return lnv_color8_to_linear(v.u.color);
    return (v.u.brush.kind & LNV_PAINT_WIDE) != 0u ? wc_rgb(v.u.brush.p0.x, v.u.brush.p0.y, v.u.brush.p1.x, v.u.brush.p1.y)
                                                   : lnv_color8_to_linear(v.u.brush.color);
}

static int wc_apart(LnvColor8 a, LnvColor8 b)
{
    const int r = abs(a.r - b.r), g = abs(a.g - b.g), bl = abs(a.b - b.b);
    return r > g ? (r > bl ? r : bl) : (g > bl ? g : bl);
}

/* Between a color of sRGB and one beyond it, and between two of those: beyond sRGB on the way too, the mean in Oklab in the middle, and
 * no jump of either color at any frame, nor at the end. */
static void test_wide_transition(void)
{
    const LnvColor red = lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f), green = lnv_color_p3(0.0f, 1.0f, 0.0f, 1.0f);
    const LnvPropId props[2] = {LNV_PROP_FOREGROUND, LNV_PROP_BACKGROUND};
    const LnvColor8 gray = lnv_color8(100, 110, 120, 255), none = lnv_color8(0, 0, 0, 0);
    WcFx_ f;
    LnvNode page, n;
    uint32_t p, way;
    LNV_REQUIRE(wc_open(&f, NULL, false));
    page = wc_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 0.0f, 0.0f);
    n = wc_add(&f, page, LNV_WIDGET_PANEL, 0.0f, 0.0f, 10.0f, 10.0f);
    LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "from"));
    for (p = 0u; p < 2u; ++p) {
        for (way = 0u; way < 4u; ++way) {   /* to wide; from wide; wide to wide; from nothing, which has no color */
            const LnvValue from = way == 0u ? lnv_value_color(gray) : way == 3u ? lnv_value_color(none) : lnv_value_color_wide(way == 1u ? red : green);
            const LnvValue to = way == 1u ? lnv_value_color(gray) : lnv_value_color_wide(red);
            const LnvOklab a = lnv_linear_to_oklab(wc_wide_of(from)), b = lnv_linear_to_oklab(wc_wide_of(to));
            LnvColor c, last_c = wc_wide_of(from);
            LnvColor8 last8 = way == 3u ? lnv_color_fit_srgb8(red) : lnv_uival_color8_(&from, none), now8;
            LnvStyleSetter set[2];
            LnvStyleRule rules[2];
            LnvThemeDesc td;
            LnvTheme *theme = NULL;
            LnvValue v;
            int step, most = 0;
            float far = 0.0f;
            memset(set, 0, sizeof(set));
            memset(rules, 0, sizeof(rules));
            memset(&td, 0, sizeof(td));
            set[0].property = set[1].property = p == 0u ? "foreground" : "background";
            set[0].value = from;
            set[1].value = to;
            set[1].transition_ns = 1000 * LNV_NS_PER_MS;
            set[1].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);
            rules[0].style_class = "from";
            rules[1].style_class = "from";
            rules[1].states = LNV_STATE_CHECKED;
            rules[0].setters = &set[0];
            rules[1].setters = &set[1];
            rules[0].setter_count = rules[1].setter_count = 1u;
            td.size = (uint32_t)sizeof(td);
            td.rules = rules;
            td.rule_count = 2u;
            LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &theme) == LNV_OK);
            LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
            lnv_theme_release(theme);
            wc_step(&f, 2000);
            wc_step(&f, 2000);
            v = wc_get(&f, n, props[p]);
            LNV_CHECK(wc_same8(lnv_uival_color8_(&v, gray), lnv_uival_color8_(&from, gray)));
            LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_CHECKED, true));
            for (step = 0; step <= 101; ++step) {
                wc_step(&f, step == 0 ? 0 : 10);
                v = wc_get(&f, n, props[p]);
                c = wc_wide_of(v);
                now8 = lnv_uival_color8_(&v, none);
                if (step > 1 || way != 3u) {
                    const int d = wc_apart(now8, last8);
                    if (d > most) most = d;
                    far = lnv_maxf(far, lnv_maxf(fabsf(c.r - last_c.r), lnv_maxf(fabsf(c.g - last_c.g), fabsf(c.b - last_c.b))));
                }
                last8 = now8;
                last_c = c;
                if (step == 50 && way != 3u) {
                    LnvOklab mid = lnv_linear_to_oklab(c);
                    LNV_CHECK_NEAR(mid.L, (a.L + b.L) / 2.0f, 1e-3f);
                    LNV_CHECK_NEAR(mid.a, (a.a + b.a) / 2.0f, 1e-3f);
                    LNV_CHECK_NEAR(mid.b, (a.b + b.b) / 2.0f, 1e-3f);
                    LNV_CHECK(v.type == (p == 1u ? LNV_VALUE_BRUSH : LNV_VALUE_COLOR_WIDE));
                } else if (step == 50) {
                    LNV_CHECK(fabsf(c.a - 0.5f) < 0.02f && wc_apart(now8, lnv_color_fit_srgb8(red)) <= 1);   /* it only comes in */
                }
            }
            if (most > 8 || far > 0.05f) {
                lnv_test_failf(__FILE__, __LINE__, "property %u, way %u: a jump of %d, %.3f", (unsigned)p, (unsigned)way, most, (double)far);
            }
            v = wc_get(&f, n, props[p]);
            if (way == 1u) LNV_CHECK(wc_same8(lnv_uival_color8_(&v, none), gray));
            else LNV_CHECK(wc_is(v, p == 1u ? LNV_VALUE_BRUSH : LNV_VALUE_COLOR_WIDE, red));
            LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_CHECKED, false));
        }
    }

    /* An easing that goes past the end: the nearest color stays at the end, it does not wrap round. */
    {
        const LnvValue from = lnv_value_color(gray), to = lnv_value_color_wide(red);
        const LnvColor8 last = lnv_color_fit_srgb8(red);
        LnvStyleSetter set[2];
        LnvStyleRule rules[2];
        LnvThemeDesc td;
        LnvTheme *theme = NULL;
        bool past = false;
        int step;
        memset(set, 0, sizeof(set));
        memset(rules, 0, sizeof(rules));
        memset(&td, 0, sizeof(td));
        set[0].property = set[1].property = "foreground";
        set[0].value = from;
        set[1].value = to;
        set[1].transition_ns = 1000 * LNV_NS_PER_MS;
        set[1].transition_easing = lnv_easing_cubic_bezier(0.3f, 1.8f, 0.6f, 1.4f);
        rules[0].style_class = rules[1].style_class = "from";
        rules[1].states = LNV_STATE_CHECKED;
        rules[0].setters = &set[0];
        rules[1].setters = &set[1];
        rules[0].setter_count = rules[1].setter_count = 1u;
        td.size = (uint32_t)sizeof(td);
        td.rules = rules;
        td.rule_count = 2u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &theme) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
        lnv_theme_release(theme);
        wc_step(&f, 2000);
        wc_step(&f, 2000);
        LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_CHECKED, true));
        for (step = 0; step <= 100; ++step) {
            LnvValue v;
            LnvColor8 c;
            wc_step(&f, step == 0 ? 0 : 10);
            v = wc_get(&f, n, LNV_PROP_FOREGROUND);
            c = lnv_uival_color8_(&v, none);
            past = past || wc_wide_of(v).g < red.g - 0.01f;
            if (c.r < gray.r || c.r > last.r || c.g > gray.g || c.g < last.g || c.b > gray.b || c.b < last.b) {
                lnv_test_failf(__FILE__, __LINE__, "step %d: %u %u %u", step, (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
                break;
            }
        }
        LNV_CHECK(past);
        LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_CHECKED, false));
        wc_step(&f, 16);
    }

    /* An animation of the application's own that leaves sRGB and comes back */
    {
        LnvAnimDesc d = lnv_anim_desc_default();
        LnvAnim anim = {0u};
        LnvValue v;
        d.from = lnv_anim_value_color(lnv_color8_to_linear(lnv_color8(128, 128, 128, 255)));
        d.to = lnv_anim_value_color(red);
        d.duration_ns = 100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, n, LNV_PROP_FOREGROUND, &d, &anim));
        wc_step(&f, 0);
        v = wc_get(&f, n, LNV_PROP_FOREGROUND);
        LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.r == 128u);
        wc_step(&f, 95);
        v = wc_get(&f, n, LNV_PROP_FOREGROUND);
        LNV_CHECK(v.type == LNV_VALUE_COLOR_WIDE && v.u.wide.color.r > 1.0f && v.u.wide.nearest.r == 255u);
    }
    wc_close(&f);
}

/* ---- stores and bindings ------------------------------------------------------------------------ */

static void test_wide_store(void)
{
    const LnvColor hot = lnv_color_light(lnv_color_p3(1.0f, 0.5f, 0.0f, 1.0f), 3.0f);
    const LnvPropId props[3] = {LNV_PROP_FOREGROUND, LNV_PROP_BACKGROUND, LNV_PROP_OPACITY};
    WcFx_ f;
    LnvStore *store = NULL;
    LnvNode page, n;
    LnvValue v = lnv_value_color_wide(hot), one = wc_float(0.25f);
    uint32_t i;
    LNV_REQUIRE(wc_open(&f, NULL, false));
    page = wc_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 0.0f, 0.0f);
    n = wc_add(&f, page, LNV_WIDGET_PANEL, 0.0f, 0.0f, 10.0f, 10.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_OPACITY, &one));
    LNV_CHECK_OK(lnv_store_create(f.ctx, NULL, &store));
    LNV_CHECK_OK(lnv_store_set(store, "hot", &v));
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_store_get(store, "hot", &v));
    LNV_CHECK(wc_is(v, LNV_VALUE_COLOR_WIDE, hot));
    v.u.wide.color.r = (float)NAN;
    LNV_CHECK(lnv_store_set(store, "hot", &v) == LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < 3u; ++i) {
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvSubscription sub = {0u};
        bd.model = lnv_store_model(store);
        bd.path = "hot";
        LNV_CHECK_EQ_INT(lnv_node_bind(f.ui, n, props[i], &bd, &sub), i < 2u ? LNV_OK : LNV_ERR_INVALID_ARGUMENT);
    }
    wc_step(&f, 16);
    LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, hot));
    LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_BACKGROUND), LNV_VALUE_BRUSH, hot));
    LNV_CHECK(wc_get(&f, n, LNV_PROP_OPACITY).u.f == 0.25f);
    v = lnv_value_color(lnv_color8(9, 8, 7, 255));
    LNV_CHECK_OK(lnv_store_set(store, "hot", &v));
    wc_step(&f, 16);
    v = wc_get(&f, n, LNV_PROP_FOREGROUND);
    LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.r == 9u);
    v = lnv_value_color_wide(hot);   /* and back, now that the binding has been there for a while */
    LNV_CHECK_OK(lnv_store_set(store, "hot", &v));
    wc_step(&f, 16);
    LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_FOREGROUND), LNV_VALUE_COLOR_WIDE, hot));

    /* A property that is no color keeps what it has when its model comes up with one. */
    LNV_CHECK_OK(lnv_store_set(store, "faint", &one));
    {
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvSubscription sub = {0u};
        bd.model = lnv_store_model(store);
        bd.path = "faint";
        LNV_CHECK_OK(lnv_node_bind(f.ui, page, LNV_PROP_OPACITY, &bd, &sub));
    }
    wc_step(&f, 16);
    LNV_CHECK(wc_get(&f, page, LNV_PROP_OPACITY).u.f == 0.25f);
    LNV_CHECK_OK(lnv_store_set(store, "faint", &v));
    wc_step(&f, 16);
    v = wc_get(&f, page, LNV_PROP_OPACITY);
    LNV_CHECK(v.type == LNV_VALUE_FLOAT && v.u.f == 0.25f);
    lnv_ui_destroy(f.ui);
    f.ui = NULL;
    lnv_store_destroy(store);
    wc_close(&f);
}

/* ---- controls ------------------------------------------------------------------------------------ */

/* Controls with a color of their own take the nearest one, and do not write to the property on their own account. */
static void test_wide_controls(void)
{
    const LnvColor c = lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f);
    const LnvWidgetClassId cls[2] = {LNV_WIDGET_COLOR_PICKER, LNV_WIDGET_COLOR_WELL};
    WcFx_ f;
    LnvNode page, n;
    uint32_t i;
    LNV_REQUIRE(wc_open(&f, NULL, false));
    page = wc_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 0.0f, 0.0f);
    for (i = 0u; i < 2u; ++i) {
        LnvValue v = lnv_value_color_wide(c);
        n = wc_add(&f, page, cls[i], 0.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_COLOR, &v));
        wc_step(&f, 16);
        wc_step(&f, 16);
        LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_COLOR), LNV_VALUE_COLOR_WIDE, c));
        v = lnv_value_color(lnv_color8(1, 2, 3, 255));
        LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_COLOR, &v));
        wc_step(&f, 16);
        v = wc_get(&f, n, LNV_PROP_COLOR);
        LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.r == 1u);
    }
    n = wc_add(&f, page, LNV_WIDGET_IMAGE, 0.0f, 0.0f, 20.0f, 20.0f);
    {
        LnvValue v = lnv_value_color_wide(c);
        LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_TINT, &v));
        wc_step(&f, 16);
        LNV_CHECK(wc_is(wc_get(&f, n, LNV_PROP_TINT), LNV_VALUE_COLOR_WIDE, c));
    }
    wc_close(&f);
}

/* ---- pixels ------------------------------------------------------------------------------------- */

static float wc_half(const uint8_t *p)
{
    const uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8, e = (h >> 10) & 31u, m = h & 1023u;
    const float v = e == 0u ? ldexpf((float)m, -24) : ldexpf((float)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

static LnvColor wc_at(const WcFx_ *f, int x, int y)
{
    const uint8_t *p = f->px + (size_t)y * WC_PITCH + (size_t)x * 8u;
    return wc_rgb(wc_half(p), wc_half(p + 2), wc_half(p + 4), wc_half(p + 6));
}

static float wc_encode(float v)
{
    const float a = fabsf(v), e = a <= 0.0031308f ? a * 12.92f : 1.055f * powf(a, 1.0f / 2.4f) - 0.055f;
    return v < 0.0f ? -e : e;
}

static void wc_draw(WcFx_ *f)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = f->now_ns;
    rt.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
    rt.headroom = 8.0f;
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    memset(&reg, 0, sizeof(reg));
    reg.width = WC_W;
    reg.height = WC_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, WC_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)WC_PITCH * WC_H) == LNV_OK);
}

static void wc_expect(const WcFx_ *f, int x, int y, LnvColor linear, const char *what)
{
    const LnvColor got = wc_at(f, x, y), want = wc_rgb(wc_encode(linear.r), wc_encode(linear.g), wc_encode(linear.b), 1.0f);
    if (fabsf(got.r - want.r) > 0.004f || fabsf(got.g - want.g) > 0.004f || fabsf(got.b - want.b) > 0.004f) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %.4f %.4f %.4f, not %.4f %.4f %.4f", what, (double)got.r, (double)got.g, (double)got.b,
                       (double)want.r, (double)want.g, (double)want.b);
    }
}

/* The color of most of the glyph pixels in the square: the one with the most red, which is what tells the colors here apart. */
static LnvColor wc_reddest(const WcFx_ *f, int x0, int y0, int size)
{
    LnvColor best = wc_rgb(-9.0f, 0.0f, 0.0f, 0.0f);
    int x, y;
    for (y = y0; y < y0 + size; ++y) {
        for (x = x0; x < x0 + size; ++x) {
            const LnvColor c = wc_at(f, x, y);
            if (c.r > best.r) best = c;
        }
    }
    return best;
}

static void test_wide_draw(void)
{
    const LnvColor hot = lnv_color_light(lnv_color_p3(1.0f, 0.25f, 0.1f, 1.0f), 3.0f), red = lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f);
    const LnvColor green = lnv_color_p3(0.0f, 1.0f, 0.0f, 1.0f), near_red = lnv_color8_to_linear(lnv_color_fit_srgb8(red));
    WcFx_ f;
    LnvNode page, n, text, bar;
    LnvValue v;
    LnvThemeToken token;
    LnvThemeDesc td;
    LnvTheme *base = NULL, *theme = NULL;
    LnvColor got;
    if (!wc_open(&f, NULL, true)) {
        wc_close(&f);
        return;
    }
    memset(&token, 0, sizeof(token));
    memset(&td, 0, sizeof(td));
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &base) == LNV_OK);
    token.name = "color.accent";
    token.value = lnv_value_color_wide(red);
    td.size = (uint32_t)sizeof(td);
    td.base = base;
    td.tokens = &token;
    td.token_count = 1u;
    LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
    lnv_theme_release(theme);
    lnv_theme_release(base);

    page = wc_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 0.0f, 0.0f);
    n = wc_add(&f, page, LNV_WIDGET_PANEL, 10.0f, 10.0f, 40.0f, 40.0f);
    v = lnv_value_color_wide(hot);
    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_BACKGROUND, &v));
    v = lnv_value_brush(lnv_paint_wide(green));
    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_BORDER_BRUSH, &v));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness.left = v.u.thickness.top = v.u.thickness.right = v.u.thickness.bottom = 4.0f;
    LNV_CHECK_OK(lnv_node_set(f.ui, n, LNV_PROP_BORDER_THICKNESS, &v));

    /* Its own color, and one that it has from its parent */
    v = lnv_value_color_wide(red);
    LNV_CHECK_OK(lnv_node_set(f.ui, page, LNV_PROP_FOREGROUND, &v));
    text = wc_add(&f, page, LNV_WIDGET_TEXT, 60.0f, 10.0f, 90.0f, 40.0f);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, text, LNV_PROP_TEXT, "AAAA"));
    v = wc_float(30.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, text, LNV_PROP_FONT_SIZE, &v));
    bar = wc_add(&f, page, LNV_WIDGET_PROGRESS_BAR, 10.0f, 100.0f, 100.0f, 10.0f);
    v = wc_float(1.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, bar, LNV_PROP_MAX, &v));
    LNV_CHECK_OK(lnv_node_set(f.ui, bar, LNV_PROP_VALUE, &v));
    wc_step(&f, 16);
    wc_step(&f, 500);
    wc_draw(&f);
    wc_expect(&f, 30, 30, hot, "background");
    wc_expect(&f, 12, 30, green, "border");
    got = wc_reddest(&f, 60, 10, 40);
    LNV_CHECK_NEAR(got.r, wc_encode(red.r), 0.01f);
    LNV_CHECK_NEAR(got.g, wc_encode(red.g), 0.01f);
    LNV_CHECK_NEAR(got.b, wc_encode(red.b), 0.01f);
    wc_expect(&f, 50, 105, near_red, "the accent inside of a control");

    v = lnv_value_color_wide(hot);
    LNV_CHECK_OK(lnv_node_set(f.ui, text, LNV_PROP_FOREGROUND, &v));
    wc_step(&f, 16);
    wc_draw(&f);
    got = wc_reddest(&f, 60, 10, 40);
    LNV_CHECK_NEAR(got.r, wc_encode(hot.r), 0.01f);
    v = lnv_value_color(lnv_color8(255, 0, 0, 255));
    LNV_CHECK_OK(lnv_node_set(f.ui, text, LNV_PROP_FOREGROUND, &v));
    wc_step(&f, 16);
    wc_draw(&f);
    got = wc_reddest(&f, 60, 10, 40);
    LNV_CHECK(fabsf(got.r - 1.0f) < 0.004f && fabsf(got.g) < 0.004f);
    wc_close(&f);
}

LNV_TEST_SUITE(ui_wide_color) = {
    {"ui.wide_color.values", test_wide_values},
    {"ui.wide_color.theme", test_wide_theme},
    {"ui.wide_color.transition", test_wide_transition},
    {"ui.wide_color.store", test_wide_store},
    {"ui.wide_color.controls", test_wide_controls},
    {"ui.wide_color.draw", test_wide_draw},
};
LNV_TEST_SUITE_COUNT(ui_wide_color);
