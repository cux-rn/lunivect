/*
 * Lunivect App - tests: windows with more colours and more light than sRGB (RFC-0055 sections 3.3 and 5).
 * SPDX-License-Identifier: MIT
 *
 * color.* open no window: App runs on the host backend with a display of its own and on the simulated GPU of tests/gpu.
 * color.pass draws with the real GPU into textures. conformance.app.color opens a small window.
 */
#include "lnv_test.h"

#include "lunivect/ui_pro.h"
#include "window_color.h"
#include "app_internal.h"
#include "../platform/platform_internal.h"
#include "../gpu/test_backend.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define WC_P3 (1u << LNV_GPU_COLOR_SPACE_DISPLAY_P3)
#define WC_LINEAR (1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR)

typedef struct WcFx_ {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *w;
    LnvLogSink sink;
    char log[4096];
    size_t log_len;
    TestBackend tb;
    /* the display */
    LnvPlatformBackendIface be;
    const LnvPlatformBackendIface *real;
    LnvPlatform *platform;
    LnvPlatformWindow *pw;              /* the window that was made last */
    LnvWindowDisplayColor display;
    bool silent;                        /* the display does not say what it is */
    uint32_t windows;
    uint32_t headroom_calls;
    bool headroom;
    /* the main loop */
    int64_t longest_wait;
    uint32_t waits, endless_waits;
    /* the frames */
    uint32_t frames;
    LnvAppFrame last;
    LnvGpuTextureDesc target;
    float light;                        /* what is drawn, in times white */
    bool forget;                        /* ... without the encoding */
    uint32_t changes_at_frame;
    void (*in_frame)(struct WcFx_ *f);
} WcFx_;

static WcFx_ wc_;

static void wc_log_(void *user, const LnvLogRecord *rec)
{
    WcFx_ *f = (WcFx_ *)user;
    if (f->log_len + rec->message_len + 2u > sizeof(f->log)) return;
    memcpy(f->log + f->log_len, rec->message, rec->message_len);
    f->log_len += rec->message_len;
    f->log[f->log_len++] = '\n';
    f->log[f->log_len] = '\0';
}

static uint32_t wc_logged_(const WcFx_ *f, const char *what)
{
    const char *p = f->log;
    uint32_t n = 0u;
    while ((p = strstr(p, what)) != NULL) {
        ++n;
        ++p;
    }
    return n;
}

static void wc_caps_ex_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    if (wc_.real->caps_ex != NULL) wc_.real->caps_ex(p, out);
    out->window_display_color = true;
}

/* The host backend wraps windows that exist. These do not, and nobody looks. */
static LnvResult wc_window_create_(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    LnvPlatformWindowDesc d = *desc;
    d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.host_surface.window = (void *)(uintptr_t)(0x6001u + wc_.windows);
    d.host_scale = 1.0f;
    d.min_width = d.min_height = 0;
    d.parent = NULL;
    d.flags &= LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_RESIZABLE;
    wc_.windows++;
    wc_.pw = w;
    return wc_.real->window_create(p, w, &d);
}

static LnvResult wc_window_show_(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(show);
    return LNV_OK;
}

static void wc_display_color_(LnvPlatform *p, LnvPlatformWindow *w, bool all, LnvWindowDisplayColor *out)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(all);
    if (!wc_.silent) *out = wc_.display;
}

static LnvResult wc_headroom_(LnvPlatform *p, LnvPlatformWindow *w, bool wanted)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    wc_.headroom_calls++;
    wc_.headroom = wanted;
    return LNV_OK;
}

/* A wait without an end: nothing would ever happen again, so the loop has done all that it does by itself. */
static void wc_pump_(LnvPlatform *p, int64_t timeout_ns)
{
    if (lnv_platform_queue_empty_(p) && timeout_ns != 0) {
        wc_.waits++;
        if (timeout_ns < 0) {
            wc_.endless_waits++;
            lnv_app_quit(wc_.app);   /* and with it a wake */
        }
        if (timeout_ns > wc_.longest_wait) wc_.longest_wait = timeout_ns;
    }
    wc_.real->pump(p, timeout_ns);
}

static LnvResult wc_create_platform_(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out)
{
    LnvPlatformDesc d = *desc;
    LnvResult r;
    d.backend = LNV_PLATFORM_BACKEND_HOST;
    r = lnv_platform_create(ctx, &d, out);
    if (r != LNV_OK) return r;
    wc_.platform = *out;
    wc_.real = (*out)->be;
    wc_.be = *wc_.real;
    wc_.be.caps_ex = wc_caps_ex_;
    wc_.be.window_create = wc_window_create_;
    wc_.be.window_show = wc_window_show_;
    wc_.be.window_display_color = wc_display_color_;
    wc_.be.window_request_headroom = wc_headroom_;
    wc_.be.pump = wc_pump_;
    (*out)->be = &wc_.be;
    return LNV_OK;
}

static LnvResult wc_create_device_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out)
{
    LNV_UNUSED(desc);
    return lnv_gpu_device_create_custom(ctx, NULL, &wc_.tb.iface, &wc_.tb, out);
}

static bool wc_frame_(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    WcFx_ *f = (WcFx_ *)user;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    f->frames++;
    f->last = *fr;
    f->changes_at_frame = f->tb.color_space_changes;
    memset(&f->target, 0, sizeof(f->target));
    LNV_CHECK_OK(lnv_gpu_texture_desc(fr->device, fr->target, &f->target));
    if (f->in_frame != NULL) f->in_frame(f);
    if (lnv_app_render2d(app) == NULL) {   /* an ordinary window without a UI, as ever */
        LNV_CHECK_EQ_U64(fr->encoding, LNV_GPU_ENCODING_FROM_FORMAT);
        return false;
    }
    rt.texture = fr->target;
    rt.load = LNV_GPU_LOAD_CLEAR;
    if (!f->forget) {
        rt.encoding = fr->encoding;
        rt.white_nits = fr->white_nits;
        rt.headroom = fr->headroom;
    }
    LNV_CHECK_OK(lnv_render2d_begin(lnv_app_render2d(app), &rt, &canvas));
    if (canvas != NULL) {
        LnvPaint paint = lnv_paint_wide(lnv_color_light(lnv_color_p3(1.0f, 1.0f, 1.0f, 1.0f), f->light));
        lnv_canvas_fill_rect(canvas, lnv_rect(4.0f, 4.0f, 20.0f, 20.0f), &paint);
        LNV_CHECK_OK(lnv_render2d_end(lnv_app_render2d(app), canvas, fr->cmd));
    }
    return false;
}

static bool wc_init_(uint32_t spaces, const LnvWindowColor *color)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvAppPresentHooksForTest_ hooks;
    memset(&wc_, 0, sizeof(wc_));
    memset(&hooks, 0, sizeof(hooks));
    wc_.light = 1.0f;
    wc_.display = lnv_window_display_color_init();
    wc_.sink = lnv_log_sink_init();
    wc_.sink.write = wc_log_;
    wc_.sink.user = &wc_;
    wc_.sink.min_level = LNV_LOG_WARN;
    cd.log = &wc_.sink;
    if (lnv_context_create(&cd, &wc_.ctx) != LNV_OK) return false;
    tb_init(&wc_.tb, false);
#if defined(__APPLE__)
    wc_.tb.caps.shader_format = LNV_GPU_SHADER_MSL;     /* the only shaders of Render2D that are built there */
#endif
    if (spaces != 0u) tb_enable_color_spaces(&wc_.tb, spaces);
    hooks.create_platform = wc_create_platform_;
    hooks.create_device = wc_create_device_;
    lnv_app_set_present_hooks_for_test_(&hooks);
    ad.app_name = "color";
    ad.callbacks.user = &wc_;
    ad.callbacks.frame = wc_frame_;
    if (lnv_app_create(wc_.ctx, &ad, &wc_.app) != LNV_OK) return false;
    wd.title = "color";
    wd.width = 64;
    wd.height = 48;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.color = color;
    return lnv_window_create(wc_.app, &wd, &wc_.w) == LNV_OK;
}

static void wc_done_(void)
{
    lnv_window_destroy(wc_.w);
    lnv_app_destroy(wc_.app);
    LNV_CHECK_EQ_U64(wc_.tb.live[LNV_GPU_OBJECT_TEXTURE], 0u);
    LNV_CHECK_EQ_U64(wc_.tb.premature_destroys, 0u);
    LNV_CHECK_EQ_U64(wc_.tb.use_after_free, 0u);
    tb_free(&wc_.tb);
    lnv_context_destroy(wc_.ctx);
    lnv_app_set_present_hooks_for_test_(NULL);
}

static void wc_poll_(uint32_t n)
{
    while (n-- > 0u) LNV_CHECK_OK(lnv_app_poll(wc_.app, NULL));
}

/* The window is on another display now, or somebody has changed the settings of this one. */
static void wc_display_(LnvDisplayColor kind, float white, float headroom)
{
    wc_.display.kind = kind;
    wc_.display.white = white;
    wc_.display.white_nits = white * 80.0f;
    wc_.display.headroom = headroom;
    wc_.display.max_headroom = headroom;
    if (wc_.pw->display_color_changed != NULL) wc_.pw->display_color_changed(wc_.platform, wc_.pw);
}

static LnvWindowColorState wc_state_(void)
{
    LnvWindowColorState s = lnv_window_color_state_init();
    LNV_CHECK_OK(lnv_window_color_state(wc_.w, &s));
    return s;
}

/* What the frame that was drawn last has to look like when the window is `active`. */
static void wc_check_frame_(LnvDisplayColor active, LnvGpuColorSpace space, int line)
{
    const LnvWindowColorState s = wc_state_();
    const bool wide = active != LNV_DISPLAY_COLOR_SRGB;
    const float headroom = active == LNV_DISPLAY_COLOR_HDR ? wc_.display.headroom : 1.0f;
    if (s.active != active || s.color_space != space || s.display != wc_.display.kind || s.headroom != headroom ||
        s.white_nits != wc_.display.white_nits) {
        lnv_test_failf(__FILE__, line, "state: active %u space %u display %u headroom %g white %g", s.active, s.color_space, s.display,
                       (double)s.headroom, (double)s.white_nits);
    }
    if (wc_.last.encoding != (wide ? LNV_GPU_ENCODING_EXTENDED_SRGB : LNV_GPU_ENCODING_FROM_FORMAT) || wc_.last.headroom != headroom ||
        wc_.last.format != wc_.target.format || (wc_.target.format == LNV_GPU_FORMAT_RGBA16_FLOAT) != wide ||
        wc_.target.width != wc_.last.width || wc_.target.height != wc_.last.height) {
        lnv_test_failf(__FILE__, line, "frame: encoding %u headroom %g format %u, the target has %u and is %ux%u", wc_.last.encoding,
                       (double)wc_.last.headroom, (unsigned)wc_.last.format, (unsigned)wc_.target.format, wc_.target.width,
                       wc_.target.height);
    }
}
#define WC_FRAME(active, space) wc_check_frame_((active), (space), __LINE__)

/* ==== The table of section 3.3 ==== */

/* n: ordinary, p: wide in Display P3, l: wide in linear scRGB, h: with light above white */
static void wc_row_(const LnvWindowColor *want, float light, const char *cells, int line)
{
    static const uint32_t spaces[4] = {WC_P3 | WC_LINEAR, WC_LINEAR, WC_P3, 0u};
    static const LnvDisplayColor kinds[4] = {LNV_DISPLAY_COLOR_UNKNOWN, LNV_DISPLAY_COLOR_SRGB, LNV_DISPLAY_COLOR_WIDE, LNV_DISPLAY_COLOR_HDR};
    uint32_t s, k, i;
    for (s = 0; s < 4u; ++s) {
        if (!wc_init_(spaces[s], want)) {
            lnv_test_failf(__FILE__, line, "no window: %s", wc_.log);
            return;
        }
        wc_.light = light;
        wc_poll_(4);
        for (i = 0; i < 8u; ++i) {   /* up and down again */
            char cell;
            k = i < 4u ? i : 7u - i;
            cell = k == 0u ? 'n' : cells[s * 4u + k - 1u];
            wc_display_(kinds[k], k == 3u ? 2.5f : 1.0f, k == 3u ? 4.0f : 1.0f);
            lnv_window_request_frame(wc_.w);
            wc_poll_(4);
            wc_check_frame_(cell == 'n' ? LNV_DISPLAY_COLOR_SRGB : cell == 'h' ? LNV_DISPLAY_COLOR_HDR : LNV_DISPLAY_COLOR_WIDE,
                            cell == 'n' ? LNV_GPU_COLOR_SPACE_SRGB : cell == 'p' ? LNV_GPU_COLOR_SPACE_DISPLAY_P3
                                                                                 : LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, line);
            if (wc_.headroom != (cell == 'h')) lnv_test_failf(__FILE__, line, "headroom asked for: %d, display %u", wc_.headroom, k);
            if ((cell == 'n' ? LNV_GPU_COLOR_SPACE_SRGB : wc_state_().color_space) != wc_.tb.color_space) {
                lnv_test_failf(__FILE__, line, "the swapchain has color space %u", wc_.tb.color_space);
            }
        }
        LNV_CHECK_EQ_U64(wc_.log_len, 0u);
        wc_done_();
    }
}

static void test_color_table(void)
{
    wc_row_(NULL, 4.0f, "nnn nnn nnn nnn", __LINE__);
    wc_row_(lnv_window_color_wide(), 4.0f, "npp nll npp nnn", __LINE__);
    wc_row_(lnv_window_color_auto(), 1.0f, "npp nll npp nnn", __LINE__);
    wc_row_(lnv_window_color_auto(), 4.0f, "nph nlh npp nnn", __LINE__);
    wc_row_(lnv_window_color_hdr(), 1.0f, "nph nlh npp nnn", __LINE__);
}

/* ==== From display to display ==== */

static void wc_other_display_(WcFx_ *f)
{
    f->in_frame = NULL;
    wc_display_(LNV_DISPLAY_COLOR_SRGB, 1.0f, 1.0f);
    LNV_CHECK_EQ_U64(wc_state_().display, LNV_DISPLAY_COLOR_SRGB);
    LNV_CHECK_EQ_U64(wc_state_().active, LNV_DISPLAY_COLOR_HDR);   /* this frame is what it was */
}

static void test_color_moves(void)
{
    uint32_t frames, textures;
    LNV_REQUIRE(wc_init_(WC_P3 | WC_LINEAR, lnv_window_color_hdr()));
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_SRGB, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_calls, 0u);
    textures = wc_.tb.live[LNV_GPU_OBJECT_TEXTURE];
    frames = wc_.frames;
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.frames, frames);   /* a window on demand stands still */

    wc_display_(LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_WIDE, LNV_GPU_COLOR_SPACE_DISPLAY_P3);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 1u);
    LNV_CHECK_EQ_U64(wc_.frames, frames + 1u);
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.0f, 4.0f);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 2u);
    LNV_CHECK_EQ_U64(wc_.frames, frames + 2u);
    LNV_CHECK_EQ_U64(wc_.headroom_calls, 1u);

    /* Only the brightness: a frame, and the swapchain stays. */
    wc_display_(LNV_DISPLAY_COLOR_HDR, 3.0f, 2.5f);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_calls, 2u);
    LNV_CHECK_EQ_U64(wc_.frames, frames + 3u);
    LNV_CHECK_NEAR(wc_.last.white_nits, 240.0f, 0.01f);

    /* In the middle of a frame: that frame stays what it is, the next one is another. */
    wc_.in_frame = wc_other_display_;
    lnv_window_request_frame(wc_.w);
    wc_poll_(1);
    LNV_CHECK_EQ_U64(wc_.last.encoding, LNV_GPU_ENCODING_EXTENDED_SRGB);
    LNV_CHECK_EQ_U64(wc_.changes_at_frame, 2u);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 2u);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_SRGB, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 3u);
    LNV_CHECK(!wc_.headroom);
    tb_complete(&wc_.tb, wc_.tb.ended);
    lnv_window_request_frame(wc_.w);
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.tb.live[LNV_GPU_OBJECT_TEXTURE], textures);   /* the texture between is gone */

    /* The switch itself, while the window is open. */
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.0f, 4.0f);
    wc_poll_(4);
    LNV_CHECK_OK(lnv_window_set_color(wc_.w, lnv_window_color_wide()));
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_WIDE, LNV_GPU_COLOR_SPACE_DISPLAY_P3);
    LNV_CHECK(!wc_.headroom);
    frames = wc_.frames;
    LNV_CHECK_OK(lnv_window_set_color(wc_.w, lnv_window_color_wide()));
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.frames, frames);   /* nothing new */
    LNV_CHECK_OK(lnv_window_set_color(wc_.w, NULL));
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_SRGB, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK_EQ_U64(wc_.frames, frames + 1u);
    LNV_CHECK_EQ_U64(wc_.log_len, 0u);
    wc_done_();
}

/* ==== auto: light only while something needs it ==== */

static void test_color_auto(void)
{
    uint32_t frames;
    int64_t t0;
    LNV_REQUIRE(wc_init_(WC_LINEAR, lnv_window_color_auto()));
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.0f, 4.0f);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_WIDE, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK_EQ_U64(wc_.headroom_calls, 0u);
    LNV_CHECK_EQ_U64(wc_.frames, 1u);

    /* The first bright frame is drawn without the light, and once more with it. */
    wc_.light = 3.0f;
    lnv_window_request_frame(wc_.w);
    wc_poll_(1);
    LNV_CHECK_EQ_U64(wc_.frames, 2u);
    LNV_CHECK_NEAR(wc_.last.headroom, 1.0f, 0.0f);
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.frames, 3u);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK(wc_.headroom && wc_.headroom_calls == 1u);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 1u);   /* the same swapchain for both */

    /* It stays on the screen: so does the light, without frames, for as long as nothing is drawn. */
    LNV_CHECK_OK(lnv_app_run(wc_.app));
    LNV_CHECK_EQ_U64(wc_.endless_waits, 1u);
    LNV_CHECK_EQ_INT(wc_.longest_wait, 0);
    LNV_CHECK(wc_.headroom && wc_.frames == 3u);

    /* A moment without it, as between two shots of a film, changes nothing. */
    wc_.light = 1.0f;
    lnv_window_request_frame(wc_.w);
    wc_poll_(2);
    LNV_CHECK(wc_.headroom && wc_state_().active == LNV_DISPLAY_COLOR_HDR);
    wc_.light = 3.0f;
    lnv_window_request_frame(wc_.w);
    wc_poll_(4);
    LNV_CHECK(wc_.headroom_calls == 1u && wc_.frames == 5u);
    LNV_CHECK_OK(lnv_app_run(wc_.app));
    LNV_CHECK_EQ_INT(wc_.longest_wait, 0);   /* nothing is left of the moment without it */
    LNV_CHECK_EQ_U64(wc_.endless_waits, 2u);
    LNV_CHECK(wc_.headroom);

    /* Gone: 2 seconds later the light is given back. The loop wakes up for that by itself and then sleeps for good. */
    wc_.light = 1.0f;
    lnv_window_request_frame(wc_.w);
    wc_poll_(1);
    frames = wc_.frames;
    t0 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_app_run(wc_.app));
    t0 = lnv_time_now_ns() - t0;
    LNV_CHECK(t0 > 1700 * LNV_NS_PER_MS && t0 < 8 * LNV_NS_PER_SEC);
    LNV_CHECK(wc_.longest_wait > 1700 * LNV_NS_PER_MS && wc_.longest_wait <= 2 * LNV_NS_PER_SEC);
    LNV_CHECK_EQ_U64(wc_.endless_waits, 3u);
    LNV_CHECK(!wc_.headroom && wc_.headroom_calls == 2u);
    LNV_CHECK_EQ_U64(wc_.frames, frames);   /* the same pixels: no frame for it */
    LNV_CHECK_EQ_U64(wc_state_().active, LNV_DISPLAY_COLOR_WIDE);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 1u);

    /* On a display without light above white the same drawing asks for nothing. */
    wc_display_(LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f);
    wc_.light = 3.0f;
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.headroom_calls, 2u);
    LNV_CHECK_EQ_U64(wc_.frames, frames + 1u);
    wc_done_();

    /* Where the two are different colour spaces, giving the light back does need a frame: one. */
    LNV_REQUIRE(wc_init_(WC_P3 | WC_LINEAR, lnv_window_color_auto()));
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.0f, 4.0f);
    wc_.light = 3.0f;
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    wc_.light = 1.0f;
    lnv_window_request_frame(wc_.w);
    wc_poll_(1);
    frames = wc_.frames;
    LNV_CHECK_OK(lnv_app_run(wc_.app));
    LNV_CHECK_EQ_U64(wc_.frames, frames + 1u);
    WC_FRAME(LNV_DISPLAY_COLOR_WIDE, LNV_GPU_COLOR_SPACE_DISPLAY_P3);
    LNV_CHECK(!wc_.headroom && wc_.endless_waits == 1u);
    LNV_CHECK_EQ_U64(wc_.log_len, 0u);
    wc_done_();
}

/* ==== What can go wrong ==== */

static void test_color_trouble(void)
{
    uint32_t calls, frames;
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));

    /* The swapchain refuses: said once, not tried again until something is different. */
    LNV_REQUIRE(wc_init_(WC_LINEAR, lnv_window_color_hdr()));
    wc_.tb.next_color_space_result = LNV_ERR_IO;
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.0f, 4.0f);
    wc_poll_(2);
    WC_FRAME(LNV_DISPLAY_COLOR_SRGB, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK_EQ_U64(wc_logged_(&wc_, "keeps its colors"), 1u);
    calls = wc_.tb.color_space_calls;
    lnv_window_request_frame(wc_.w);
    wc_poll_(2);
    lnv_window_request_frame(wc_.w);
    wc_poll_(2);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_calls, calls);
    LNV_CHECK_EQ_U64(wc_logged_(&wc_, "keeps its colors"), 1u);
    LNV_CHECK_EQ_U64(wc_.headroom_calls, 0u);
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.5f, 4.0f);
    wc_poll_(2);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);

    /* The window loses its surface and gets another: the same again, from an ordinary swapchain. */
    wc_.log_len = 0u;
    ev.type = LNV_EVENT_SURFACE_DESTROYED;
    ev.window_id = lnv_window_id(wc_.w);
    LNV_CHECK_OK(lnv_platform_queue_event_(wc_.platform, &ev, NULL, 0u));
    wc_poll_(2);
    LNV_CHECK_EQ_U64(wc_.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 0u);
    ev.type = LNV_EVENT_SURFACE_CREATED;
    LNV_CHECK_OK(lnv_platform_queue_event_(wc_.platform, &ev, NULL, 0u));
    wc_.tb.color_space = LNV_GPU_COLOR_SPACE_SRGB;
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 1u);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK_EQ_U64(wc_.tb.color_space, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    ev.type = LNV_EVENT_SURFACE_DESTROYED;   /* once more, and it comes back on an ordinary display */
    LNV_CHECK_OK(lnv_platform_queue_event_(wc_.platform, &ev, NULL, 0u));
    wc_poll_(2);
    wc_display_(LNV_DISPLAY_COLOR_SRGB, 1.0f, 1.0f);
    ev.type = LNV_EVENT_SURFACE_CREATED;
    LNV_CHECK_OK(lnv_platform_queue_event_(wc_.platform, &ev, NULL, 0u));
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_SRGB, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK_EQ_U64(wc_.log_len, 0u);
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.5f, 4.0f);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);

    /* The GPU goes away and comes back: the window is what it was. */
    frames = wc_.frames;
    wc_.tb.next_present_result = LNV_ERR_DEVICE_LOST;
    lnv_window_request_frame(wc_.w);
    wc_poll_(6);
    LNV_CHECK_EQ_U64(wc_.tb.device_recreates, 1u);
    LNV_CHECK(wc_.frames > frames + 1u);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK_EQ_U64(wc_.tb.color_space, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);

    /* It comes back with less: an ordinary window. */
    wc_.tb.next_present_result = LNV_ERR_DEVICE_LOST;
    wc_.tb.color_spaces = 0u;
    lnv_window_request_frame(wc_.w);
    wc_poll_(6);
    LNV_CHECK_EQ_U64(wc_.tb.device_recreates, 2u);
    WC_FRAME(LNV_DISPLAY_COLOR_SRGB, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK(!wc_.headroom);
    wc_done_();

    /* No memory for the texture between: an ordinary window until something is different. */
    LNV_REQUIRE(wc_init_(WC_LINEAR, lnv_window_color_hdr()));
    wc_poll_(4);
    frames = wc_.frames;
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.0f, 4.0f);
    wc_.tb.next_create_result = LNV_ERR_OUT_OF_MEMORY;
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.frames, frames + 1u);
    WC_FRAME(LNV_DISPLAY_COLOR_SRGB, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK(!wc_.headroom);
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.5f, 4.0f);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);

    /* The display does not say anything any more. */
    wc_.silent = true;
    wc_.pw->display_color_changed(wc_.platform, wc_.pw);
    lnv_window_request_frame(wc_.w);
    wc_poll_(4);
    LNV_CHECK_EQ_U64(wc_.last.encoding, LNV_GPU_ENCODING_FROM_FORMAT);
    wc_done_();
}

static void test_color_resize(void)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    LNV_REQUIRE(wc_init_(WC_LINEAR, lnv_window_color_wide()));
    wc_display_(LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f);
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_WIDE, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK(wc_.target.width == 64u && wc_.target.height == 48u);
    ev.type = LNV_EVENT_WINDOW_RESIZED;
    ev.window_id = lnv_window_id(wc_.w);
    ev.u.window.width = ev.u.window.pixel_width = 200;
    ev.u.window.height = ev.u.window.pixel_height = 100;
    ev.u.window.scale = 1.0f;
    LNV_CHECK_OK(lnv_platform_push_event(wc_.platform, &ev));
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_WIDE, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK(wc_.target.width == 200u && wc_.target.height == 100u);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 1u);
    wc_done_();
}

/* A panel that is dragged out of a DockSpace gets a window of its own, with the colours of the first one. */
static void test_color_floating(void)
{
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
    LnvWindow *plain;
    LnvNode dock = {0u}, a = {0u}, b = {0u};
    LnvUi *ui;
    uint32_t i;
    LNV_REQUIRE(wc_init_(WC_LINEAR, NULL));
    plain = wc_.w;
    wd.title = "dock";
    wd.width = 480;
    wd.height = 320;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    wd.color = lnv_window_color_wide();
    LNV_REQUIRE(lnv_window_create(wc_.app, &wd, &wc_.w) == LNV_OK);
    lnv_window_destroy(plain);
    ui = lnv_window_ui(wc_.w);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), dock) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &a) == LNV_OK && lnv_node_create(ui, LNV_WIDGET_PANEL, &b) == LNV_OK);
    pd.panel_id = "a";
    pd.title_utf8 = "A";
    pd.content = a;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    pd.panel_id = "b";
    pd.title_utf8 = "B";
    pd.content = b;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, dock, &pd, "a", LNV_DOCK_DROP_RIGHT, 0.35f));
    wc_display_(LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f);
    for (i = 0; i < 4u; ++i) wc_poll_(1);
    LNV_CHECK_EQ_U64(wc_state_().active, LNV_DISPLAY_COLOR_WIDE);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 1u);
    LNV_CHECK_OK(lnv_dock_space_float_panel(ui, dock, "b", lnv_rect(60.0f, 60.0f, 200.0f, 150.0f)));
    wc_poll_(6);
    LNV_CHECK_EQ_U64(wc_.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 2u);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 2u);
    LNV_CHECK_OK(lnv_window_set_color(wc_.w, NULL));   /* both */
    wc_poll_(6);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 4u);
    LNV_CHECK_EQ_U64(wc_.tb.color_space, LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK_OK(lnv_window_set_color(wc_.w, lnv_window_color_auto()));
    wc_poll_(6);
    LNV_CHECK_EQ_U64(wc_.tb.color_space_changes, 6u);
    wc_done_();
}

/* ==== The functions ==== */

static void test_color_api(void)
{
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindowColorState s = lnv_window_color_state_init();
    LnvWindow *own = NULL;
    LNV_CHECK(wd.color == NULL);
    LNV_CHECK(s.display == LNV_DISPLAY_COLOR_UNKNOWN && s.active == LNV_DISPLAY_COLOR_SRGB && s.headroom == 1.0f);
    LNV_REQUIRE(wc_init_(WC_P3 | WC_LINEAR, NULL));
    wc_poll_(2);
    /* An ordinary window can say what its display has, too; nobody has asked before. */
    wc_display_(LNV_DISPLAY_COLOR_HDR, 2.0f, 4.0f);
    s = wc_state_();
    LNV_CHECK(s.display == LNV_DISPLAY_COLOR_HDR && s.active == LNV_DISPLAY_COLOR_SRGB && s.color_space == LNV_GPU_COLOR_SPACE_SRGB);
    LNV_CHECK_NEAR(s.white_nits, 160.0f, 0.01f);
    LNV_CHECK_NEAR(s.headroom, 1.0f, 0.0f);

    LNV_CHECK_EQ_INT(lnv_window_color_state(NULL, &s), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_window_color_state(wc_.w, NULL), LNV_ERR_INVALID_ARGUMENT);
    s.size = 3u;
    LNV_CHECK_EQ_INT(lnv_window_color_state(wc_.w, &s), LNV_ERR_INVALID_ARGUMENT);
    memset(&s, 0x5a, sizeof(s));
    s.size = (uint32_t)offsetof(LnvWindowColorState, white_nits);   /* an older program */
    LNV_CHECK_OK(lnv_window_color_state(wc_.w, &s));
    LNV_CHECK(s.size == (uint32_t)offsetof(LnvWindowColorState, white_nits) && s.display == LNV_DISPLAY_COLOR_HDR);
    LNV_CHECK(((const unsigned char *)&s.white_nits)[0] == 0x5au);
    LNV_CHECK_EQ_INT(lnv_window_set_color(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_window_set_color(wc_.w, NULL));   /* nothing to do */

    /* A format of its own and colours of the screen do not go together. */
    wd.title = "own";
    wd.width = wd.height = 40;
    wd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    wd.color = lnv_window_color_auto();
    LNV_CHECK_EQ_INT(lnv_window_create(wc_.app, &wd, &own), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(own == NULL && strstr(lnv_context_last_error(wc_.ctx), "format") != NULL);
    wd.color = NULL;
    LNV_REQUIRE(lnv_window_create(wc_.app, &wd, &own) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_window_set_color(own, lnv_window_color_auto()), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_window_set_color(own, NULL));
    lnv_window_destroy(own);

    /* Asked for later. */
    LNV_CHECK_OK(lnv_window_set_color(wc_.w, lnv_window_color_hdr()));
    wc_poll_(4);
    WC_FRAME(LNV_DISPLAY_COLOR_HDR, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);

    /* An application that forgets what App says about the target hears of it in debug builds: once. */
    wc_.log_len = 0u;
    wc_.log[0] = '\0';
    wc_.forget = true;
    lnv_window_request_frame(wc_.w);
    wc_poll_(2);
    lnv_window_request_frame(wc_.w);
    wc_poll_(2);
#if defined(LNV_DEBUG)
    LNV_CHECK_EQ_U64(wc_logged_(&wc_, "LnvAppFrame::encoding"), 1u);
#else
    LNV_CHECK_EQ_U64(wc_logged_(&wc_, "LnvAppFrame::encoding"), 0u);
#endif
    wc_done_();
}

/* ==== The last pass with a real GPU ==== */

#define WC_PASS_W 8u
#define WC_PASS_H 4u
#define WC_PASS_PITCH 256u

static float wc_half_(const unsigned char *p)
{
    const uint32_t h = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
    const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
    const float v = e == 0u ? ldexpf((float)m, -24) : ldexpf((float)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

/* One row of `t` out of the middle, four floats per pixel. */
static bool wc_read_(LnvGpuDevice *dev, LnvGpuTexture t, float px[WC_PASS_W * 4u])
{
    static unsigned char raw[WC_PASS_PITCH * WC_PASS_H];
    LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    uint32_t i;
    bool ok;
    bd.byte_size = sizeof(raw);
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_gpu_buffer_create(dev, &bd, NULL, &rb) != LNV_OK) return false;
    ok = lnv_gpu_begin_frame(dev, NULL) == LNV_OK && lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK;
    if (ok) {
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, t, NULL, rb, 0, WC_PASS_PITCH);
        ok = lnv_gpu_submit(dev, cmd) == LNV_OK && lnv_gpu_end_frame(dev) == LNV_OK && lnv_gpu_wait_idle(dev) == LNV_OK &&
             lnv_gpu_buffer_read(dev, rb, 0, raw, sizeof(raw)) == LNV_OK;
    }
    for (i = 0; ok && i < WC_PASS_W * 4u; ++i) px[i] = wc_half_(raw + WC_PASS_PITCH + i * 2u);
    lnv_gpu_buffer_destroy(dev, rb);
    return ok;
}

static void test_color_pass(void)
{
    /* Greys in times white, on a display whose white is 2.5 and which can be 4 times as bright. */
    static const float drawn[4] = {0.5f, 1.0f, 3.0f, 9.0f};
    static const float white = 2.5f, headroom = 4.0f;
    const LnvWindowColor *want = lnv_window_color_hdr();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuFrameInfo fi;
    LnvContext *ctx = NULL;
    LnvAppColorWindow_ cw;
    LnvAppColor_ *c = NULL;
    LnvGpuTexture screen = {0}, target = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    uint32_t pass, i;

    memset(&cw, 0, sizeof(cw));
    memset(&fi, 0, sizeof(fi));
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    if (lnv_gpu_device_create(ctx, &dd, &cw.device) != LNV_OK) {
        printf("  skipping color.pass: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    cw.ctx = ctx;
    LNV_REQUIRE(lnv_render2d_create(cw.device, NULL, &cw.render2d) == LNV_OK);
    td.width = WC_PASS_W;
    td.height = WC_PASS_H;
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(cw.device, &td, NULL, &screen) == LNV_OK);
    LNV_REQUIRE(want->ops->attach(lnv_context_allocator(ctx), want, &c) == LNV_OK);
    for (pass = 0; pass < 2u; ++pass) {   /* with the light of the display, and without */
        float px[WC_PASS_W * 4u];
        memset(px, 0, sizeof(px));
        c->display.kind = LNV_DISPLAY_COLOR_HDR;
        c->display.white = white;
        c->display.headroom = headroom;
        c->active = pass == 0u ? LNV_DISPLAY_COLOR_HDR : LNV_DISPLAY_COLOR_WIDE;
        c->space = LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
        LNV_REQUIRE(lnv_gpu_begin_frame(cw.device, &fi) == LNV_OK);
        LNV_CHECK_OK(c->ops->begin(c, &cw, screen, &target));
        LNV_CHECK(target.id != 0u && target.id != screen.id);
        rt.texture = target;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
        rt.headroom = 16.0f;   /* so that the canvas does not hold anything back */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(cw.device, &cmd) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(cw.render2d, &rt, &canvas) == LNV_OK);
        for (i = 0; i < 4u; ++i) {
            LnvColor grey;
            LnvPaint paint;
            grey.r = grey.g = grey.b = drawn[i];
            grey.a = 1.0f;
            paint = lnv_paint_wide(grey);
            lnv_canvas_fill_rect(canvas, lnv_rect((float)i * 2.0f, 0.0f, 2.0f, 4.0f), &paint);
        }
        LNV_CHECK_OK(lnv_render2d_end(cw.render2d, canvas, cmd));
        LNV_CHECK_OK(c->ops->end(c, &cw, cmd, screen));
        LNV_CHECK_OK(lnv_gpu_submit(cw.device, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(cw.device));
        LNV_REQUIRE(wc_read_(cw.device, screen, px));
        for (i = 0; i < 4u; ++i) {
            const float most = pass == 0u ? headroom : 1.0f;
            const float expect = white * (drawn[i] < most ? drawn[i] : most);
            LNV_CHECK_NEAR(px[i * 8u], expect, expect * 0.01f);
            LNV_CHECK_NEAR(px[i * 8u + 2u], expect, expect * 0.01f);
            LNV_CHECK_NEAR(px[i * 8u + 3u], 1.0f, 0.001f);
        }
    }
    c->ops->detach(c, lnv_context_allocator(ctx), cw.device);
    lnv_gpu_texture_destroy(cw.device, screen);
    lnv_render2d_destroy(cw.render2d);
    lnv_gpu_device_destroy(cw.device);
    lnv_context_destroy(ctx);
}

/* ==== A window of the system ==== */

#if defined(LNV_TEST_APP_SDL3)
/* Whatever the display is: the window works, says what it is, and what it says fits together. */
static void test_color_app(void)
{
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    const LnvWindowColor *const wants[4] = {lnv_window_color_auto(), lnv_window_color_wide(), lnv_window_color_hdr(), NULL};
    uint32_t i;
    memset(&wc_, 0, sizeof(wc_));
    wc_.light = 2.0f;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    ad.app_name = "conformance.app.color";
    ad.callbacks.user = &wc_;
    ad.callbacks.frame = wc_frame_;
    if (lnv_app_create(ctx, &ad, &wc_.app) != LNV_OK) {
        printf("  skipping color: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    wd.title = "conformance.app.color";
    wd.width = 160;
    wd.height = 120;
    wd.color = wants[0];
    LNV_REQUIRE(lnv_window_create(wc_.app, &wd, &wc_.w) == LNV_OK);
    for (i = 0; i < 4u; ++i) {
        const uint32_t before = wc_.frames;
        const int64_t t0 = lnv_time_now_ns();
        LnvWindowColorState s;
        LNV_CHECK_OK(lnv_window_set_color(wc_.w, wants[i]));
        while (wc_.frames < before + 3u && lnv_time_now_ns() - t0 < 5 * LNV_NS_PER_SEC) {
            lnv_window_request_frame(wc_.w);
            LNV_CHECK_OK(lnv_app_poll(wc_.app, NULL));
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
        s = wc_state_();
        printf("  %u: display %u, active %u, color space %u, white %.0f, headroom %.2f\n", i, s.display, s.active, s.color_space,
               (double)s.white_nits, (double)s.headroom);
        LNV_CHECK(wc_.frames >= before + 3u);
        LNV_CHECK(s.active >= LNV_DISPLAY_COLOR_SRGB && s.active <= LNV_DISPLAY_COLOR_HDR);
        LNV_CHECK((s.active == LNV_DISPLAY_COLOR_SRGB) == (s.color_space == LNV_GPU_COLOR_SPACE_SRGB));
        LNV_CHECK(s.active <= s.display || s.active == LNV_DISPLAY_COLOR_SRGB);
        LNV_CHECK(wants[i] != NULL || s.active == LNV_DISPLAY_COLOR_SRGB);
        LNV_CHECK(wants[i] != wants[1] || s.active != LNV_DISPLAY_COLOR_HDR);
        LNV_CHECK((wc_.last.encoding == LNV_GPU_ENCODING_EXTENDED_SRGB) == (s.active != LNV_DISPLAY_COLOR_SRGB));
        LNV_CHECK(wc_.last.format == wc_.target.format);
    }
    lnv_window_destroy(wc_.w);
    lnv_app_destroy(wc_.app);
    lnv_context_destroy(ctx);
}
#endif

LNV_TEST_SUITE(app_color) = {
    {"color.table", test_color_table},
    {"color.moves", test_color_moves},
    {"color.auto", test_color_auto},
    {"color.trouble", test_color_trouble},
    {"color.resize", test_color_resize},
    {"color.floating", test_color_floating},
    {"color.api", test_color_api},
    {"color.pass", test_color_pass},
#if defined(LNV_TEST_APP_SDL3)
    {"conformance.app.color", test_color_app},
#endif
};
LNV_TEST_SUITE_COUNT(app_color);
