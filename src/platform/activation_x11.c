/*
 * Lunivect Platform - Linux X11 window raise with DESKTOP_STARTUP_ID, _NET_STARTUP_ID,
 * _NET_ACTIVE_WINDOW, and startup-notification remove broadcast (KI-1096, RFC-0032 §2.2).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "x11_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <SDL3/SDL.h>

#include <stdlib.h>
#include <string.h>

#define LNV_X11_SUBSTRUCT_NOTIFY_MASK_   (1L << 19)
#define LNV_X11_SUBSTRUCT_REDIRECT_MASK_ (1L << 20)

/* Extracts the optional freedesktop startup-notification _TIME<uint32> timestamp from a startup ID. */
static unsigned long lnv_x11_parse_startup_time_(const char *token)
{
    const char *p = token;
    const char *last = NULL;
    unsigned long val = 0ul;
    bool any = false;
    if (token == NULL) return LNV_X11C_CURRENT_TIME_;
    while ((p = strstr(p, "_TIME")) != NULL) {
        last = p + 5;
        p += 5;
    }
    if (last == NULL) return LNV_X11C_CURRENT_TIME_;
    while (*last >= '0' && *last <= '9') {
        unsigned long d = (unsigned long)(*last - '0');
        if (val > (0xFFFFFFFFul - d) / 10ul) return LNV_X11C_CURRENT_TIME_;
        val = val * 10ul + d;
        any = true;
        last++;
    }
    if (!any) return LNV_X11C_CURRENT_TIME_;
    return val;
}

static void lnv_x11_send_startup_remove_(const LnvX11CApi_ *api, void *dpy, LnvX11Xid_ root,
                                         LnvX11Xid_ xwin, const char *token)
{
    char msg[600];
    size_t len = 0u, pos = 0u;
    const char *p;
    LnvX11CAtom_ a_begin, a_info;

    a_begin = api->intern_atom(dpy, "_NET_STARTUP_INFO_BEGIN", 0);
    a_info = api->intern_atom(dpy, "_NET_STARTUP_INFO", 0);
    if (a_begin == 0ul || a_info == 0ul) return;

    memcpy(msg, "remove: ID=\"", 12u);
    len = 12u;
    for (p = token; *p != '\0' && len + 4u < sizeof(msg); ++p) {
        if (*p == '"' || *p == '\\') msg[len++] = '\\';
        msg[len++] = *p;
    }
    msg[len++] = '"';
    msg[len++] = '\0';

    while (pos < len) {
        LnvX11CEvent_ ev;
        size_t chunk = len - pos;
        if (chunk > 20u) chunk = 20u;
        memset(&ev, 0, sizeof(ev));
        ev.xclient.type = LNV_X11C_CLIENT_MESSAGE_;
        ev.xclient.window = xwin;
        ev.xclient.message_type = (pos == 0u) ? a_begin : a_info;
        ev.xclient.format = 8;
        memcpy(ev.xclient.data.b, msg + pos, chunk);
        (void)api->send_event(dpy, root, 0, LNV_X11C_PROP_CHANGE_MASK_, &ev);
        pos += chunk;
    }
}

LnvResult lnv_x11_window_raise_(LnvPlatform *p, LnvPlatformWindow *w, const char *activation_token)
{
    SDL_Window *sdlWin = (w != NULL) ? (SDL_Window *)lnv_sdl_window_handle_for_test_(w) : NULL;
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_window_raise: dead window");
    }

    if (!SDL_RaiseWindow(sdlWin)) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_raise: SDL_RaiseWindow failed");
    }

    if (activation_token != NULL && activation_token[0] != '\0') {
        const LnvX11CApi_ *api = lnv_x11c_api_();
        void *dpy = lnv_x11c_sdl_display_();
        LnvX11Xid_ xwin = (LnvX11Xid_)SDL_GetNumberProperty(SDL_GetWindowProperties(sdlWin),
                                                           SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
        const char *env = getenv("DESKTOP_STARTUP_ID");
        if (env != NULL && strcmp(env, activation_token) == 0) {
            (void)unsetenv("DESKTOP_STARTUP_ID");
        }
        if (api != NULL && dpy != NULL && xwin != 0ul) {
            LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(api);
            LnvX11Xid_ root = api->root_window(dpy, api->default_screen(dpy));
            LnvX11CAtom_ a_startup_id = api->intern_atom(dpy, "_NET_STARTUP_ID", 0);
            LnvX11CAtom_ a_utf8 = api->intern_atom(dpy, "UTF8_STRING", 0);
            LnvX11CAtom_ a_active = api->intern_atom(dpy, "_NET_ACTIVE_WINDOW", 0);
            unsigned long ts = lnv_x11_parse_startup_time_(activation_token);

            if (a_startup_id != 0ul && a_utf8 != 0ul) {
                (void)api->change_property(dpy, xwin, a_startup_id, a_utf8, 8, LNV_X11C_PROP_REPLACE_,
                                           (const unsigned char *)activation_token,
                                           (int)strlen(activation_token));
            }
            if (a_active != 0ul && root != 0ul) {
                LnvX11CEvent_ ev;
                memset(&ev, 0, sizeof(ev));
                ev.xclient.type = LNV_X11C_CLIENT_MESSAGE_;
                ev.xclient.window = xwin;
                ev.xclient.message_type = a_active;
                ev.xclient.format = 32;
                ev.xclient.data.l[0] = 1L; /* source indication: normal application */
                ev.xclient.data.l[1] = (long)ts;
                ev.xclient.data.l[2] = 0L;
                (void)api->send_event(dpy, root, 0,
                                      LNV_X11_SUBSTRUCT_REDIRECT_MASK_ | LNV_X11_SUBSTRUCT_NOTIFY_MASK_,
                                      &ev);
            }
            if (root != 0ul) {
                lnv_x11_send_startup_remove_(api, dpy, root, xwin, activation_token);
            }
            (void)api->flush(dpy);
            (void)lnv_x11c_trap_end_(api, dpy, prev);
        }
    }
    return LNV_OK;
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
