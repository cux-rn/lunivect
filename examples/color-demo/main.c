/*
 * Windows with more colours and more light than sRGB (RFC-0055). For looking at, not a test.
 * SPDX-License-Identifier: MIT
 *
 * What an application does for it is one line, LnvWindowDesc::color. The rest here is something to look at: colours that sRGB does
 * not have, light above white, and an HDR10 film. The lines at the top say what the window really has.
 */
#include "lunivect/app.h"
#include "lunivect/core/color_ops.h"
#include "lunivect/image.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEMO_TAU 6.28318531f

enum { DEMO_MODES = 4, DEMO_STEPS = 8, FILM_W = 320, FILM_H = 180, FILM_FRAMES = 36, FILM_FPS = 18 };

static const struct {
    const char *name;
    const char *button;
} demo_modes[DEMO_MODES] = {
    {"NULL（普通窗口）", "普通（NULL）"},
    {"lnv_window_color_wide()", "广色域（wide）"},
    {"lnv_window_color_auto()", "自动（auto）"},
    {"lnv_window_color_hdr()", "HDR（hdr）"},
};

typedef struct Demo {
    LnvApp *app;
    LnvWindow *win;
    LnvUi *ui;
    LnvNode state, screen, light, film, bright_button;
    LnvGpuTexture y[FILM_FRAMES], uv[FILM_FRAMES];
    uint32_t mode;
    uint32_t film_frame;
    bool bright;                            /* the band of light and the film are there */
    LnvRender2DImage photo[2];              /* a file that was dropped on the window: in sRGB, with all its colours; 0 = none */
    float photo_aspect;
    LnvNode photo_line;
    char said[768];
} Demo;

static Demo demo;

static const LnvWindowColor *demo_color(uint32_t mode)
{
    return mode == 1u ? lnv_window_color_wide() : mode == 2u ? lnv_window_color_auto() : mode == 3u ? lnv_window_color_hdr() : NULL;
}

/* ==== The picture: once as an ordinary program shows it, and once with all its colours ========= */

typedef struct Fill {
    LnvGradientStop plain[2];
    LnvWideStop wide[2];
} Fill;

static LnvPaint picture_solid(LnvColor c, bool wide) { return wide ? lnv_paint_wide(c) : lnv_paint_solid(lnv_color_fit_srgb8(c)); }

static LnvPaint picture_gradient(Fill *f, LnvPaintKind kind, LnvVec2 p0, LnvVec2 p1, float radius, LnvColor a, LnvColor b, bool wide)
{
    LnvPaint p = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
    p.kind = kind;
    p.p0 = p0;
    p.p1 = p1;
    p.radius = radius;
    if (wide) {
        f->wide[0] = lnv_wide_stop(0.0f, a);
        f->wide[1] = lnv_wide_stop(1.0f, b);
        return lnv_paint_wide_stops(p, f->wide, 2u);
    }
    f->plain[0].offset = 0.0f;
    f->plain[0].color = lnv_color_fit_srgb8(a);
    f->plain[1].offset = 1.0f;
    f->plain[1].color = lnv_color_fit_srgb8(b);
    p.stops = f->plain;
    p.stop_count = 2u;
    return p;
}

/* Flowers on a meadow in the evening, in the colours of Display P3. */
static void picture_draw(LnvCanvas *canvas, LnvRect r, bool wide)
{
    static const float flowers[7][4] = {{0.10f, 0.80f, 0.075f, 0.0f}, {0.27f, 0.70f, 0.055f, 1.0f}, {0.42f, 0.84f, 0.085f, 2.0f}, {0.58f, 0.72f, 0.060f, 0.0f},
                                        {0.72f, 0.86f, 0.080f, 1.0f}, {0.86f, 0.71f, 0.060f, 2.0f}, {0.95f, 0.88f, 0.050f, 0.0f}};
    const LnvColor petals[3] = {lnv_color_p3(1.0f, 0.0f, 0.10f, 1.0f), lnv_color_p3(1.0f, 0.45f, 0.0f, 1.0f), lnv_color_p3(0.95f, 0.0f, 0.75f, 1.0f)};
    Fill sky, meadow;
    LnvPaint p;
    uint32_t i, k;
    lnv_canvas_push_clip_rounded_rect(canvas, r, lnv_corner_radii(8.0f));
    p = picture_gradient(&sky, LNV_PAINT_LINEAR_GRADIENT, lnv_vec2(r.x, r.y), lnv_vec2(r.x, r.y + r.h * 0.6f), 0.0f,
                         lnv_color_p3(0.0f, 0.45f, 0.85f, 1.0f), lnv_color_p3(1.0f, 0.62f, 0.10f, 1.0f), wide);
    lnv_canvas_fill_rect(canvas, r, &p);
    p = picture_solid(lnv_color_p3(1.0f, 0.85f, 0.0f, 1.0f), wide);
    lnv_canvas_fill_ellipse(canvas, lnv_rect(r.x + r.w * 0.66f, r.y + r.h * 0.22f, r.h * 0.26f, r.h * 0.26f), &p);
    p = picture_gradient(&meadow, LNV_PAINT_LINEAR_GRADIENT, lnv_vec2(r.x, r.y + r.h * 0.55f), lnv_vec2(r.x, r.y + r.h), 0.0f,
                         lnv_color_p3(0.0f, 0.80f, 0.15f, 1.0f), lnv_color_p3(0.0f, 0.42f, 0.12f, 1.0f), wide);
    lnv_canvas_fill_rect(canvas, lnv_rect(r.x, r.y + r.h * 0.55f, r.w, r.h * 0.45f), &p);
    for (i = 0; i < 7u; ++i) {
        const float s = flowers[i][2] * r.h * 2.0f, cx = r.x + flowers[i][0] * r.w, cy = r.y + flowers[i][1] * r.h;
        p = picture_solid(petals[(uint32_t)flowers[i][3]], wide);
        for (k = 0; k < 6u; ++k) {
            const float a = (float)k * (DEMO_TAU / 6.0f);
            lnv_canvas_fill_ellipse(canvas, lnv_rect(cx + cosf(a) * s * 0.55f - s * 0.45f, cy + sinf(a) * s * 0.55f - s * 0.45f, s * 0.9f, s * 0.9f), &p);
        }
        p = picture_solid(lnv_color_p3(1.0f, 0.9f, 0.1f, 1.0f), wide);
        lnv_canvas_fill_ellipse(canvas, lnv_rect(cx - s * 0.35f, cy - s * 0.35f, s * 0.7f, s * 0.7f), &p);
    }
    lnv_canvas_pop(canvas);
}

static void photo_free(void)
{
    uint32_t i;
    for (i = 0; i < 2u; ++i) {
        if (demo.photo[i].id != 0u) lnv_render2d_image_destroy(lnv_app_render2d(demo.app), demo.photo[i]);
        demo.photo[i].id = 0u;
    }
}

/* The same file twice: converted to sRGB as an ordinary program needs it, and with all the colours and the light it has. */
static LnvResult photo_load(LnvContext *ctx, const char *path)
{
    static const char *const sources[] = {"没有说明，当作 sRGB", "说明是 sRGB", "PNG 的 gAMA、cHRM", "ICC 配置文件", "cICP"};
    const LnvImageCodec *const codecs[] = {lnv_image_codec_webp()};
    LnvImageDecodeDesc d = lnv_image_decode_desc_default();
    LnvImageColorInfo info = lnv_image_color_info_init();
    LnvWideImage wide = lnv_wide_image_init();
    LnvRender2DImage made[2];
    LnvRender2DImageDesc id;
    LnvImage plain;
    char line[192];
    void *file = NULL;
    size_t size = 0u;
    float light;
    LnvResult r = lnv_fs_read_all(lnv_native_file_system(), path, lnv_context_allocator(ctx), (size_t)64u << 20, &file, &size);
    if (r != LNV_OK) return r;
    made[0].id = made[1].id = 0u;
    memset(&plain, 0, sizeof(plain));
    memset(&id, 0, sizeof(id));
    id.size = (uint32_t)sizeof(id);
    d.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    d.codecs = codecs;
    d.codec_count = 1u;
    d.color = lnv_image_color_srgb();
    r = lnv_image_decode(ctx, file, size, &d, &plain);
    if (r == LNV_OK) r = lnv_image_decode_wide(ctx, file, size, &d, &wide);
    if (r == LNV_OK) (void)lnv_image_color_info(ctx, file, size, &info);
    if (r == LNV_OK) {
        id.width = plain.width;
        id.height = plain.height;
        id.format = LNV_RENDER2D_IMAGE_RGBA8;
        id.pixels = plain.pixels;
        r = lnv_render2d_image_create(lnv_app_render2d(demo.app), &id, &made[0]);
    }
    light = wide.max_light;
    if (r == LNV_OK) {
        id.format = wide.format == LNV_IMAGE_PIXELS_RGBA16F ? LNV_RENDER2D_IMAGE_RGBA16F : LNV_RENDER2D_IMAGE_RGBA8;
        id.pixels = wide.pixels;
        id.row_pitch = wide.stride;
        r = light > 1.0f ? lnv_render2d_image_create_hdr(lnv_app_render2d(demo.app), &id, light, &made[1])
                         : lnv_render2d_image_create(lnv_app_render2d(demo.app), &id, &made[1]);
    }
    if (r == LNV_OK) {
        photo_free();
        demo.photo[0] = made[0];
        demo.photo[1] = made[1];
        demo.photo_aspect = (float)plain.width / (float)plain.height;
        (void)snprintf(line, sizeof(line), "现在的照片：%u × %u，%s%s，%s，最亮是白的 %.2f 倍", (unsigned)plain.width, (unsigned)plain.height,
                       sources[info.source <= 4u ? info.source : 0u], info.ignored ? "（读不懂，没有用）" : "",
                       wide.format == LNV_IMAGE_PIXELS_RGBA16F ? "有 sRGB 之外的颜色" : "颜色都在 sRGB 里", (double)light);
        (void)lnv_node_set_string(demo.ui, demo.photo_line, LNV_PROP_TEXT, line);
        lnv_node_invalidate_render(demo.ui, demo.screen);
    } else if (made[0].id != 0u) {
        lnv_render2d_image_destroy(lnv_app_render2d(demo.app), made[0]);
    }
    lnv_image_free(&plain);
    lnv_wide_image_free(&wide);
    lnv_free(lnv_context_allocator(ctx), file, size + 1u, 1u);
    return r;
}

static void draw_picture(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const float half = (bounds.w - 16.0f) * 0.5f;
    LNV_UNUSED(self);
    if (demo.photo[0].id != 0u && demo.photo[1].id != 0u) {
        const float w = lnv_minf(half, bounds.h * demo.photo_aspect), h = w / demo.photo_aspect;
        uint32_t i;
        for (i = 0; i < 2u; ++i) {
            lnv_canvas_draw_image(canvas, demo.photo[i], NULL, lnv_rect((float)i * (half + 16.0f), (bounds.h - h) * 0.5f, w, h),
                                  lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
        }
        return;
    }
    picture_draw(canvas, lnv_rect(0.0f, 0.0f, half, bounds.h), false);
    picture_draw(canvas, lnv_rect(half + 16.0f, 0.0f, half, bounds.h), true);
}

/* ==== Greys from white to 8 times as bright ===================================================== */

static void draw_light(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const float w = bounds.w / (float)DEMO_STEPS;
    LnvColor white;
    uint32_t i;
    LNV_UNUSED(self);
    if (!demo.bright) return;
    white.r = white.g = white.b = white.a = 1.0f;
    for (i = 0; i < (uint32_t)DEMO_STEPS; ++i) {
        const LnvPaint p = lnv_paint_wide(lnv_color_light(white, (float)(i + 1u)));
        lnv_canvas_fill_rect(canvas, lnv_rect((float)i * w, 0.0f, w, bounds.h), &p);
    }
}

/* ==== A film in HDR10, made here: BT.2020, PQ, 10 bits ========================================= */

/* SMPTE ST 2084: light in cd/m2 to the value that is stored. */
static float film_pq(float nits)
{
    const float y = powf(nits > 0.0f ? nits / 10000.0f : 0.0f, 0.1593017578125f);
    return powf((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f);
}

static uint16_t film_code(float v, float zero, float scale)
{
    const float code = zero + scale * v + 0.5f;
    return (uint16_t)((uint32_t)(code < 4.0f ? 4.0f : code > 1019.0f ? 1019.0f : code) << 6);   /* P010: the upper 10 of 16 bits */
}

/* The light of one point in cd/m2, in the primaries of BT.2020: an evening on which the sun wanders over the sky. */
static void film_light(float x, float y, float t, float out[3])
{
    const float sx = 0.18f + 0.64f * t, sy = 0.42f - 0.26f * sinf(0.5f * DEMO_TAU * t);
    const float dx = (x - sx) * ((float)FILM_W / (float)FILM_H), dy = y - sy;
    const float d = sqrtf(dx * dx + dy * dy);
    if (y > 0.68f) {
        const float k = 1.0f - (y - 0.68f) * 1.6f;
        out[0] = 12.0f * k;
        out[1] = 95.0f * k;
        out[2] = 9.0f * k;
        return;
    }
    {
        const float glow = d > 0.07f ? 700.0f * expf(-(d - 0.07f) * 16.0f) : 700.0f, down = y / 0.68f;
        float disc = (0.078f - d) / 0.016f;   /* a soft edge: the film is small and is drawn larger */
        disc = disc < 0.0f ? 0.0f : disc > 1.0f ? 1.0f : disc;
        out[0] = (15.0f + 130.0f * down + glow) * (1.0f - disc) + 1000.0f * disc;
        out[1] = (45.0f + 35.0f * down + glow * 0.75f) * (1.0f - disc) + 1000.0f * disc;
        out[2] = (120.0f - 95.0f * down + glow * 0.35f) * (1.0f - disc) + 850.0f * disc;
    }
}

static void film_free(LnvGpuDevice *dev)
{
    uint32_t i;
    for (i = 0; i < (uint32_t)FILM_FRAMES; ++i) {
        if (demo.y[i].id != 0u) lnv_gpu_texture_destroy(dev, demo.y[i]);
        if (demo.uv[i].id != 0u) lnv_gpu_texture_destroy(dev, demo.uv[i]);
        demo.y[i].id = demo.uv[i].id = 0u;
    }
}

static LnvResult film_texture(LnvGpuDevice *dev, LnvGpuFormat format, uint32_t w, uint32_t h, const uint16_t *px, uint32_t pitch, LnvGpuTexture *out)
{
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTextureData data;
    td.width = w;
    td.height = h;
    td.format = format;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    data.data = px;
    data.row_pitch = pitch;
    return lnv_gpu_texture_create(dev, &td, &data, out);
}

static LnvResult film_make(LnvGpuDevice *dev)
{
    uint16_t *luma = (uint16_t *)malloc(sizeof(uint16_t) * (size_t)(FILM_W * FILM_H));
    uint16_t *chroma = (uint16_t *)malloc(sizeof(uint16_t) * (size_t)(FILM_W * FILM_H / 2));
    LnvResult r = luma != NULL && chroma != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
    uint32_t i, x, y, k;
    film_free(dev);
    for (i = 0; r == LNV_OK && i < (uint32_t)FILM_FRAMES; ++i) {
        const float t = (float)i / (float)(FILM_FRAMES - 1);
        for (y = 0; y < (uint32_t)FILM_H; ++y) {
            for (x = 0; x < (uint32_t)FILM_W; ++x) {
                float light[3], e[3], luminance;
                film_light(((float)x + 0.5f) / (float)FILM_W, ((float)y + 0.5f) / (float)FILM_H, t, light);
                for (k = 0; k < 3u; ++k) e[k] = film_pq(light[k]);
                luminance = 0.2627f * e[0] + 0.6780f * e[1] + 0.0593f * e[2];
                luma[y * (uint32_t)FILM_W + x] = film_code(luminance, 64.0f, 876.0f);
                if ((x & 1u) != 0u || (y & 1u) != 0u) continue;
                chroma[(y / 2u) * (uint32_t)FILM_W + x] = film_code((e[2] - luminance) / 1.8814f, 512.0f, 896.0f);
                chroma[(y / 2u) * (uint32_t)FILM_W + x + 1u] = film_code((e[0] - luminance) / 1.4746f, 512.0f, 896.0f);
            }
        }
        r = film_texture(dev, LNV_GPU_FORMAT_R16_UNORM, FILM_W, FILM_H, luma, FILM_W * 2u, &demo.y[i]);
        if (r == LNV_OK) r = film_texture(dev, LNV_GPU_FORMAT_RG16_UNORM, FILM_W / 2, FILM_H / 2, chroma, FILM_W * 2u, &demo.uv[i]);
    }
    free(luma);
    free(chroma);
    return r;
}

static void draw_film(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvGpuYuvFrame f;
    LnvRect dst = bounds;
    LNV_UNUSED(self);
    if (!demo.bright) return;
    memset(&f, 0, sizeof(f));
    f.size = (uint32_t)sizeof(f);
    f.planes[0] = demo.y[demo.film_frame];
    f.planes[1] = demo.uv[demo.film_frame];
    f.plane_count = 2u;
    f.layout = LNV_YUV_LAYOUT_P010;
    f.color_space.matrix = LNV_COLOR_MATRIX_BT2020_NCL;
    f.color_space.range = LNV_COLOR_RANGE_LIMITED;
    f.color_space.transfer = LNV_COLOR_TRANSFER_PQ;
    f.primaries = LNV_COLOR_PRIMARIES_BT2020;
    f.hdr.mastering_max_nits = 1000.0f;
    f.hdr.max_content_nits = 1000.0f;
    f.width = FILM_W;
    f.height = FILM_H;
    dst.w = bounds.h * (float)FILM_W / (float)FILM_H;
    lnv_canvas_draw_yuv(canvas, &f, dst, lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
}

/* ==== The page ================================================================================ */

static LnvResult demo_text(LnvNode parent, const char *utf8, float size, LnvNode *out)
{
    LnvUi *ui = demo.ui;
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_set_float(ui, n, LNV_PROP_FONT_SIZE, size);
    if (r == LNV_OK) r = lnv_node_set_enum(ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD);
    if (r == LNV_OK) r = lnv_node_append(ui, parent, n);
    if (out != NULL) *out = n;
    return r;
}

static LnvResult demo_drawing(LnvNode parent, const char *name, void (*draw)(const LnvWidgetSelf *, LnvCanvas *, LnvRect),
                              LnvWidgetCallbacks *cb, float height, LnvNode *out)
{
    LnvUi *ui = demo.ui;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    LnvResult r;
    *cb = lnv_widget_callbacks_init();
    cb->draw = draw;
    d.name = name;
    d.callbacks = cb;
    r = lnv_ui_register_widget(ui, &d, &id);
    if (r == LNV_OK) r = lnv_node_create(ui, id, &n);
    if (r == LNV_OK) r = lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(height));
    if (r == LNV_OK) r = lnv_node_append(ui, parent, n);
    if (out != NULL) *out = n;
    return r;
}

static LnvResult demo_button(LnvNode parent, const char *utf8, LnvUiHandlerFn on_click, void *user, LnvNode *out)
{
    LnvUi *ui = demo.ui;
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_on(ui, n, LNV_UI_EVENT_CLICK, 0u, on_click, user, NULL);
    if (r == LNV_OK) r = lnv_node_append(ui, parent, n);
    if (out != NULL) *out = n;
    return r;
}

static LnvResult demo_line(LnvNode parent, float gap, LnvNode *out)
{
    LnvResult r = lnv_node_create(demo.ui, LNV_WIDGET_ROW, out);
    if (r == LNV_OK) r = lnv_node_set_float(demo.ui, *out, LNV_PROP_GAP, gap);
    if (r == LNV_OK) r = lnv_node_append(demo.ui, parent, *out);
    return r;
}

static void demo_on_mode(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const uint32_t mode = (uint32_t)(uintptr_t)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (lnv_window_set_color(demo.win, demo_color(mode)) == LNV_OK) demo.mode = mode;
}

static void demo_on_bright(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    demo.bright = !demo.bright;
    (void)lnv_node_set_string(ui, demo.bright_button, LNV_PROP_TEXT, demo.bright ? "藏起比白更亮的东西" : "再显示比白更亮的东西");
    lnv_node_invalidate_render(ui, demo.light);
    lnv_node_invalidate_render(ui, demo.film);
}

static LnvResult demo_build(void)
{
    static LnvWidgetCallbacks picture, light, film;
    LnvUi *ui = demo.ui;
    LnvNode scroll = {0u}, page = {0u}, row = {0u}, n = {0u};
    LnvValue v;
    char digit[8];
    uint32_t i;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &scroll);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), scroll);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_set_float(ui, page, LNV_PROP_GAP, 10.0f);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(20.0f);
    if (r == LNV_OK) r = lnv_node_set(ui, page, LNV_PROP_PADDING, &v);
    if (r == LNV_OK) r = lnv_node_append(ui, scroll, page);

    if (r == LNV_OK) r = demo_text(page, "窗口的设置（LnvWindowDesc.color）。换的时候窗口不闪黑，字和按钮的颜色、粗细都不变。", 14.0f, NULL);
    if (r == LNV_OK) r = demo_line(page, 8.0f, &row);
    for (i = 0; r == LNV_OK && i < (uint32_t)DEMO_MODES; ++i) r = demo_button(row, demo_modes[i].button, demo_on_mode, (void *)(uintptr_t)i, NULL);
    if (r == LNV_OK) r = demo_text(page, "", 14.0f, &demo.state);
    if (r == LNV_OK) {
        r = demo_text(page, "把窗口拖到另一块屏幕，或者在系统设置里开关 HDR、调“SDR 内容亮度”：上面几行马上跟着变。换屏幕时窗口不闪黑。", 13.0f, NULL);
    }

    if (r == LNV_OK) r = demo_text(page, "1　同一张图：左边是普通程序显示的样子，右边是 P3 照片原来的颜色", 16.0f, NULL);
    if (r == LNV_OK) r = demo_drawing(page, "DemoPicture", draw_picture, &picture, 170.0f, &demo.screen);
    if (r == LNV_OK) {
        r = demo_text(page, "· 广色域或 HDR 的屏幕，按“自动”：右边的红、橙、绿比左边鲜艳，左边和按“普通”时一样。\n"
                            "· 普通屏幕，或者按了“普通”：左右两张一样。\n"
                            "· 任何时候两张都不发灰、不发暗，天空没有一条一条的色带。", 13.0f, NULL);
    }
    if (r == LNV_OK) {
        r = demo_text(page, "把一张照片（JPEG、PNG、WebP）从资源管理器拖进窗口，就换成它。手机拍的最好：多半是 P3 的，右边应该和系统的“照片”里一样。",
                      13.0f, &demo.photo_line);
    }

    if (r == LNV_OK) r = demo_text(page, "2　比白更亮：下面的数字是白的几倍", 16.0f, NULL);
    if (r == LNV_OK) r = demo_drawing(page, "DemoLight", draw_light, &light, 64.0f, &demo.light);
    if (r == LNV_OK) r = demo_line(page, 0.0f, &row);
    for (i = 0; r == LNV_OK && i < (uint32_t)DEMO_STEPS; ++i) {
        (void)snprintf(digit, sizeof(digit), "%u", (unsigned)(i + 1u));
        r = demo_text(row, digit, 13.0f, &n);
        if (r == LNV_OK) r = lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_fill(1.0f));
    }
    if (r == LNV_OK) {
        r = demo_text(page, "· 开着 HDR 的屏幕，按“自动”或“HDR”：从左到右越来越亮，到上面写的“余量”那个倍数为止，再往右一样亮。第 1 格和普通的白一样亮。\n"
                            "· 普通屏幕、广色域屏幕，或者按了“普通”“广色域”：八格都是一样的白。", 13.0f, NULL);
    }

    if (r == LNV_OK) r = demo_text(page, "3　HDR10 短片（太阳 1000 尼特，草地是 BT.2020 的绿）", 16.0f, NULL);
    if (r == LNV_OK) r = demo_drawing(page, "DemoFilm", draw_film, &film, 270.0f, &demo.film);
    if (r == LNV_OK) {
        r = demo_text(page, "· 开着 HDR 的屏幕，按“自动”或“HDR”：太阳明显比窗口的白更亮，光晕一圈圈慢慢变暗。\n"
                            "· 普通屏幕：太阳是白的，光晕仍然看得出层次，不是一片死白；天空和草地不发灰。\n"
                            "· 刚打开时没有突然的闪亮。", 13.0f, NULL);
    }
    if (r == LNV_OK) r = demo_line(page, 8.0f, &row);
    if (r == LNV_OK) r = demo_button(row, "藏起比白更亮的东西", demo_on_bright, NULL, &demo.bright_button);
    if (r == LNV_OK) {
        r = demo_text(page, "· HDR 屏幕，按“自动”，再按这个按钮：2 秒后上面的“窗口现在用”从 HDR 变成广色域，画面别的地方没有任何变化。再显示时变回 HDR。\n"
                            "· 按的是“HDR”就一直是 HDR。", 13.0f, NULL);
    }
    return r;
}

static void demo_say(void)
{
    static const char *const kinds[] = {"系统没有说", "普通（sRGB）", "广色域", "HDR 开着"};
    static const char *const uses[] = {"？", "普通（sRGB）", "广色域", "HDR"};
    static const char *const spaces[] = {"sRGB", "Display P3", "线性 scRGB（浮点）"};
    LnvWindowColorState s = lnv_window_color_state_init();
    char line[sizeof(demo.said)], white[48];
    if (lnv_window_color_state(demo.win, &s) != LNV_OK) return;
    if (s.white_nits > 0.0f) (void)snprintf(white, sizeof(white), "%.0f 尼特", (double)s.white_nits);
    else (void)snprintf(white, sizeof(white), "系统没有说");
    (void)snprintf(line, sizeof(line),
                   "现在的设置：%s\n"
                   "屏幕（display）：%s\n"
                   "窗口现在用（active）：%s\n"
                   "交换链的颜色空间（color_space）：%s\n"
                   "白有多亮（white_nits）：%s\n"
                   "余量，最亮是白的几倍（headroom）：%.2f",
                   demo_modes[demo.mode].name, kinds[s.display <= 3u ? s.display : 0u], uses[s.active <= 3u ? s.active : 0u],
                   spaces[s.color_space <= 2u ? s.color_space : 0u], white, (double)s.headroom);
    if (strcmp(line, demo.said) == 0) return;
    memcpy(demo.said, line, sizeof(line));
    (void)lnv_node_set_string(demo.ui, demo.state, LNV_PROP_TEXT, line);
}

/* ==== The application ========================================================================= */

static bool demo_on_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    const uint32_t at = (uint32_t)(fr->present_time_ns / (LNV_NS_PER_SEC / FILM_FPS)) % (uint32_t)FILM_FRAMES;
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    demo_say();
    if (demo.bright && at != demo.film_frame) {
        demo.film_frame = at;
        lnv_node_invalidate_render(demo.ui, demo.film);
    }
    return false;
}

static bool demo_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(user);
    if (ev->type == LNV_EVENT_GPU_DEVICE_RESTORED) (void)film_make(lnv_app_device(app));
    if (ev->type == LNV_EVENT_DROP_FILE && ev->u.drop.text != NULL && photo_load(lnv_app_context(app), ev->u.drop.text) != LNV_OK) {
        (void)lnv_node_set_string(demo.ui, demo.photo_line, LNV_PROP_TEXT, "这个文件打不开，或者不是 JPEG、PNG、WebP。");
    }
    return false;
}

int main(void)
{
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvResult r;
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    demo.mode = 2u;
    demo.bright = true;
    ad.app_name = "Lunivect color-demo";
    ad.callbacks.event = demo_on_event;
    ad.callbacks.frame = demo_on_frame;
    r = lnv_app_create(ctx, &ad, &demo.app);
    if (r == LNV_OK) r = film_make(lnv_app_device(demo.app));
    if (r == LNV_OK) {
        wd.title = "颜色：广色域和 HDR";
        wd.width = 860;
        wd.height = 900;
        wd.min_width = 560;
        wd.min_height = 400;
        wd.ui = true;
        wd.frame_mode = LNV_FRAME_CONTINUOUS;   /* the film */
        wd.color = demo_color(demo.mode);
        r = lnv_window_create(demo.app, &wd, &demo.win);
    }
    if (r == LNV_OK) {
        demo.ui = lnv_window_ui(demo.win);
        r = lnv_ui_register_builtin_widgets(demo.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    }
    if (r == LNV_OK) r = demo_build();
    if (r == LNV_OK) r = lnv_app_run(demo.app);
    if (r != LNV_OK) fprintf(stderr, "color-demo: %s: %s\n", lnv_result_name(r), lnv_context_last_error(ctx));
    if (demo.app != NULL) {
        photo_free();
        film_free(lnv_app_device(demo.app));
    }
    lnv_window_destroy(demo.win);
    lnv_app_destroy(demo.app);
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
}
