/*
 * Lunivect Platform - what the display of a window can show (RFC-0055 section 5).
 * SPDX-License-Identifier: MIT
 *
 * A file of its own: a program that never asks does not link the code that asks the system. The first question makes the window
 * watch its display; the backends then only call window->display_color_changed where something may be different.
 */
#include "platform_internal.h"

#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
#  include "window_color_win32.h"
#endif

#include <string.h>

/* The brightness slider of Windows has no message, so a window on an HDR display that keeps asking looks again this often. */
#define LNV_COLOR_AGAIN_NS_ 1000000000ll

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

static void lnv_color_changed_(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvWindowDisplayColor now = lnv_color_ask_(p, w, true);
    LnvEvent ev;
    if (memcmp(&now, &w->display_color, sizeof(now)) == 0) return;
    w->display_color = now;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED;
    ev.window_id = w->id;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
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
    } else if (window->display_color.kind == LNV_DISPLAY_COLOR_HDR &&
               lnv_time_now_ns() - window->display_color_ns >= LNV_COLOR_AGAIN_NS_) {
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
    if (platform->be->window_request_headroom == NULL) return LNV_OK;   /* there when the display has it */
    return platform->be->window_request_headroom(platform, window, wanted);
}
