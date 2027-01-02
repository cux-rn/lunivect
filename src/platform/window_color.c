/*
 * Lunivect Platform - what the display of a window can show (RFC-0055 section 5).
 * SPDX-License-Identifier: MIT
 *
 * A file of its own: a program that never asks does not link the code that asks the system. The first question makes the window
 * watch its display; the backends then only call window->display_color_changed where something may be different.
 */
#include "platform_internal.h"

#include "window_color_android.h"
#include "window_color_apple.h"
#include "window_color_wayland.h"
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
#  include "window_color_win32.h"
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
#  include "wayland_internal.h"
#endif

#include <string.h>

/* The brightness slider of Windows has no message, so a window on an HDR display that keeps asking looks again this often. */
#define LNV_COLOR_AGAIN_NS_ 1000000000ll
/* Where the system moves the headroom by itself: less than this is not told, or an image that stands still would be drawn all the time. */
#define LNV_COLOR_STEP_ 1.05f
/* iOS has no message. After headroom was asked for, and after each step, the next one is likely. */
#define LNV_COLOR_LOOK_SOON_NS_ 250000000ll
#define LNV_COLOR_LOOK_LATER_NS_ 1000000000ll
#define LNV_COLOR_MOVING_NS_ 2000000000ll

static bool lnv_color_positive_(float v) { return v > 0.0f && v <= 1.0e6f; }   /* false for NaN */

/* `all`: the display may be another one, or work in another way. Else only its brightness can be different. */
static LnvWindowDisplayColor lnv_color_ask_(LnvPlatform *p, LnvPlatformWindow *w, bool all)
{
    LnvWindowDisplayColor c = lnv_window_display_color_init();
    c.kind = LNV_DISPLAY_COLOR_UNKNOWN;
    if (p->be->window_display_color != NULL) {
        p->be->window_display_color(p, w, all, &c);
    }
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
    else {
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        if (p->be->caps_ex != NULL) p->be->caps_ex(p, &cx);
        if (cx.window_display_color && w->surface.kind == LNV_NATIVE_SURFACE_WIN32) {
            if (all) w->display_max_nits = 0.0f;
            lnv_win32_display_color_(w->surface.window, &w->display_max_nits, &c);
        }
    }
#elif defined(LNV_WINDOW_COLOR_APPLE_)
    else {
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        LnvAppleScreen_ screen;
        LNV_UNUSED(all);
        if (p->be->caps_ex != NULL) p->be->caps_ex(p, &cx);
        if (cx.window_display_color && lnv_apple_screen_(&w->surface, &screen)) lnv_apple_display_color_(&screen, &c);
    }
#elif defined(__ANDROID__)
    else if (!all) {
        c = w->display_color;       /* the system tells when it changes: there is no need for Java in every frame */
    } else {
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        LnvAndroidScreen_ screen;
        if (p->be->caps_ex != NULL) p->be->caps_ex(p, &cx);
        if (cx.window_display_color && w->surface.kind == LNV_NATIVE_SURFACE_ANDROID && lnv_android_screen_(p, &screen)) {
            lnv_android_display_color_(&screen, &c);
        }
    }
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    else {
        LNV_UNUSED(all);
        if (w->surface.kind == LNV_NATIVE_SURFACE_WAYLAND) {
            lnv_wayland_display_color_(lnv_sdl_wayland_drag_state_(p), lnv_sdl_window_handle_(w), &c);
        }
    }
#else
    LNV_UNUSED(all);
#endif
    /* Whatever a system says: nothing that is divided by or multiplied with later may be 0, negative or not a number. */
    c.size = (uint32_t)sizeof(c);
    if (c.kind > LNV_DISPLAY_COLOR_HDR) c.kind = LNV_DISPLAY_COLOR_UNKNOWN;
    if (!lnv_color_positive_(c.white)) c.white = 1.0f;
    if (!lnv_color_positive_(c.white_nits)) c.white_nits = 0.0f;
    if (c.kind != LNV_DISPLAY_COLOR_HDR || !(c.headroom >= 1.0f)) c.headroom = 1.0f;
    if (c.headroom > 1.0e4f) c.headroom = 1.0e4f;
    if (c.kind != LNV_DISPLAY_COLOR_HDR || !(c.max_headroom >= c.headroom)) c.max_headroom = c.headroom;
    if (c.max_headroom > 1.0e4f) c.max_headroom = 1.0e4f;
    w->display_color_ns = lnv_time_now_ns();
    return c;
}

void lnv_android_display_color_(const LnvAndroidScreen_ *screen, LnvWindowDisplayColor *out)
{
    /* Its white is 1 in an extended linear buffer, too, and how bright that is it does not say either. */
    *out = lnv_window_display_color_init();
    if (screen->bright && !(screen->max_headroom > 0.0f && screen->max_headroom <= 1.0f)) out->kind = LNV_DISPLAY_COLOR_HDR;
    else if (screen->wide) out->kind = LNV_DISPLAY_COLOR_WIDE;
    if (out->kind != LNV_DISPLAY_COLOR_HDR) return;
    out->headroom = screen->headroom;
    out->max_headroom = screen->max_headroom > screen->headroom ? screen->max_headroom : screen->headroom;
}

void lnv_apple_display_color_(const LnvAppleScreen_ *screen, LnvWindowDisplayColor *out)
{
    /* Its white is 1 in an extended linear layer, and it does not say how bright that is. */
    *out = lnv_window_display_color_init();
    if (screen->max_headroom > 1.0f) out->kind = LNV_DISPLAY_COLOR_HDR;
    else if (screen->wide) out->kind = LNV_DISPLAY_COLOR_WIDE;
    out->headroom = screen->headroom;
    out->max_headroom = screen->max_headroom > screen->headroom ? screen->max_headroom : screen->headroom;
}

static bool lnv_wl_col_has_cm_real_(const void *wl_state)
{
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    return lnv_wl_has_color_manager_(wl_state);
#else
    LNV_UNUSED(wl_state);
    return false;
#endif
}

static bool lnv_wl_col_hdr_props_real_(void *sdl_window, float *out_sdr_white_level,
                                       float *out_hdr_headroom, bool *out_hdr_enabled)
{
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    return lnv_sdl_window_hdr_props_(sdl_window, out_sdr_white_level, out_hdr_headroom, out_hdr_enabled);
#else
    LNV_UNUSED(sdl_window);
    LNV_UNUSED(out_sdr_white_level);
    LNV_UNUSED(out_hdr_headroom);
    LNV_UNUSED(out_hdr_enabled);
    return false;
#endif
}

static const LnvWaylandColorSystem_ lnv_wl_color_real_ = {
    lnv_wl_col_has_cm_real_,
    lnv_wl_col_hdr_props_real_,
};
static const LnvWaylandColorSystem_ *lnv_wl_color_system_ = &lnv_wl_color_real_;

void lnv_wayland_color_use_for_test_(const LnvWaylandColorSystem_ *system)
{
    lnv_wl_color_system_ = system != NULL ? system : &lnv_wl_color_real_;
}

void lnv_wayland_display_color_(const void *wl_state, void *sdl_window, LnvWindowDisplayColor *out)
{
    const LnvWaylandColorSystem_ *sys = lnv_wl_color_system_;
    float sdr_white = 1.0f;
    float headroom = 1.0f;
    bool hdr_enabled = false;
    *out = lnv_window_display_color_init();
    out->kind = LNV_DISPLAY_COLOR_UNKNOWN;
    if (sys == NULL || sys->has_color_manager == NULL || !sys->has_color_manager(wl_state)) return;
    if (sys->hdr_props == NULL || !sys->hdr_props(sdl_window, &sdr_white, &headroom, &hdr_enabled)) return;
    if (!hdr_enabled && !(headroom > 1.0f)) {
        out->kind = LNV_DISPLAY_COLOR_SRGB;
        return;
    }
    out->kind = LNV_DISPLAY_COLOR_HDR;
    /* SDL3 exposes SDR_white_level = reference_lum / 80.0f and HDR_headroom = max_lum / reference_lum. */
    out->white = lnv_color_positive_(sdr_white) ? sdr_white : 1.0f;
    out->white_nits = out->white * 80.0f;
    out->headroom = (headroom >= 1.0f) ? (headroom <= 1.0e4f ? headroom : 1.0e4f) : 1.0f;
    out->max_headroom = out->headroom;
}

static bool lnv_color_step_(float a, float b) { return a > b * LNV_COLOR_STEP_ || b > a * LNV_COLOR_STEP_; }

static void lnv_color_changed_(LnvPlatform *p, LnvPlatformWindow *w)
{
    const LnvWindowDisplayColor now = lnv_color_ask_(p, w, true), *const was = &w->display_color;
    LnvEvent ev;
    if (memcmp(&now, was, sizeof(now)) == 0) return;
    /* What is remembered stays then, so that many small steps are a large one in the end. */
    if (p->be->display_color_live && now.kind == was->kind && now.white == was->white && now.white_nits == was->white_nits &&
        !lnv_color_step_(now.headroom, was->headroom) && !lnv_color_step_(now.max_headroom, was->max_headroom)) {
        return;
    }
    w->display_color_moved_ns = w->display_color_ns;
    w->display_color = now;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED;
    ev.window_id = w->id;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
}

static int64_t lnv_color_look_(LnvPlatform *p, LnvPlatformWindow *w, int64_t now_ns)
{
    int64_t at;
    if (!w->headroom_wanted) return INT64_MAX;
    /* A window that draws has asked by itself. */
    at = w->display_color_ns + (w->display_color_ns - w->display_color_moved_ns < LNV_COLOR_MOVING_NS_ ? LNV_COLOR_LOOK_SOON_NS_ : LNV_COLOR_LOOK_LATER_NS_);
    if (now_ns < at) return at;
    lnv_color_changed_(p, w);
    return lnv_color_look_(p, w, w->display_color_ns);
}

static LnvResult lnv_color_enter_(LnvPlatform *platform, LnvPlatformWindow *window, const char *fn)
{
    LnvResult r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (window->platform != platform) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: window belongs to another platform", fn);
    }
    return lnv_platform_check_window_live_(window, fn);
}

LnvResult lnv_platform_window_display_color(LnvPlatform *platform, LnvPlatformWindow *window, LnvWindowDisplayColor *out_color)
{
    static const char fn[] = "lnv_platform_window_display_color";
    LnvWindowDisplayColor full;
    size_t n;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && window != NULL && out_color != NULL);
    r = lnv_color_enter_(platform, window, fn);
    if (r != LNV_OK) return r;
    if (out_color->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: out_color->size %u is too small", fn, (unsigned)out_color->size);
    }
    if (window->display_color_changed == NULL) {
        window->display_color = lnv_color_ask_(platform, window, true);
        window->display_color_changed = lnv_color_changed_;
        window->display_color_look = lnv_color_look_;
    } else if (platform->be->display_color_live || (window->display_color.kind == LNV_DISPLAY_COLOR_HDR &&
                                                    lnv_time_now_ns() - window->display_color_ns >= LNV_COLOR_AGAIN_NS_)) {
        window->display_color = lnv_color_ask_(platform, window, false);   /* the caller has it: no event */
    }
    full = window->display_color;
    n = (size_t)out_color->size < sizeof(full) ? (size_t)out_color->size : sizeof(full);
    full.size = (uint32_t)n;
    memcpy(out_color, &full, n);
    return LNV_OK;
}

LnvResult lnv_platform_window_request_headroom(LnvPlatform *platform, LnvPlatformWindow *window, bool wanted)
{
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && window != NULL);
    r = lnv_color_enter_(platform, window, "lnv_platform_window_request_headroom");
    if (r != LNV_OK) return r;
    window->headroom_wanted = wanted;
    window->display_color_moved_ns = lnv_time_now_ns();
    if (platform->be->window_request_headroom == NULL) return LNV_OK;   /* there when the display has it, or when the layer is a wide one */
    return platform->be->window_request_headroom(platform, window, wanted);
}
