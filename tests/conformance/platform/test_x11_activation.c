/*
 * Lunivect Platform Conformance - Linux X11 startup notification & _NET_ACTIVE_WINDOW raise (KI-1096, RFC-0032).
 * SPDX-License-Identifier: MIT
 *
 * Connects a second Xlib Display to Xvfb acting as a minimal EWMH listener on the root window to verify
 * DESKTOP_STARTUP_ID forwarding + unsetenv, _NET_STARTUP_ID property, _NET_ACTIVE_WINDOW ClientMessage
 * with parsed _TIME timestamp, and startup-notification remove broadcast.
 */
#if defined(__linux__) && !defined(__ANDROID__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif

#include "lnv_test.h"
#include "lunivect/core/time.h"
#include "lunivect/platform.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_PLATFORM_SDL3)

#include <dlfcn.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef unsigned long TX11Xid;
typedef unsigned long TX11Atom;

typedef struct TX11ClientMsg {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    TX11Xid window;
    TX11Atom message_type;
    int format;
    union {
        char b[20];
        short s[10];
        long l[5];
    } data;
} TX11ClientMsg;

typedef union TX11Event {
    int type;
    TX11ClientMsg xclient;
    long pad[24];
} TX11Event;

typedef struct TX11Api {
    void *(*open_display)(const char *name);
    int (*close_display)(void *dpy);
    int (*default_screen)(void *dpy);
    TX11Xid (*root_window)(void *dpy, int scr);
    TX11Atom (*intern_atom)(void *dpy, const char *name, int only_if_exists);
    int (*select_input)(void *dpy, TX11Xid w, long mask);
    int (*sync)(void *dpy, int discard);
    int (*pending)(void *dpy);
    int (*next_event)(void *dpy, TX11Event *ev);
    int (*get_window_property)(void *dpy, TX11Xid w, TX11Atom prop, long off, long len, int del,
                               TX11Atom req_type, TX11Atom *actual_type, int *actual_fmt,
                               unsigned long *nitems, unsigned long *bytes_after, unsigned char **data);
    int (*xfree)(void *data);
} TX11Api;

static bool tx11_sym_(void *lib, const char *name, void *out)
{
    void *s = dlsym(lib, name);
    if (s == NULL) return false;
    memcpy(out, &s, sizeof(s));
    return true;
}

static bool tx11_load_(TX11Api *a)
{
    void *lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    memset(a, 0, sizeof(*a));
    if (lib == NULL) return false;
    return tx11_sym_(lib, "XOpenDisplay", &a->open_display) &&
           tx11_sym_(lib, "XCloseDisplay", &a->close_display) &&
           tx11_sym_(lib, "XDefaultScreen", &a->default_screen) &&
           tx11_sym_(lib, "XRootWindow", &a->root_window) &&
           tx11_sym_(lib, "XInternAtom", &a->intern_atom) &&
           tx11_sym_(lib, "XSelectInput", &a->select_input) &&
           tx11_sym_(lib, "XSync", &a->sync) &&
           tx11_sym_(lib, "XPending", &a->pending) &&
           tx11_sym_(lib, "XNextEvent", &a->next_event) &&
           tx11_sym_(lib, "XGetWindowProperty", &a->get_window_property) &&
           tx11_sym_(lib, "XFree", &a->xfree);
}

static void test_x11_window_raise_startup_id(void)
{
    TX11Api api;
    void *wm_dpy;
    TX11Xid root;
    TX11Atom a_active, a_startup_id, a_startup_begin, a_startup_info, a_utf8;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvSingleInstance *primary = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvSingleInstanceDesc sid = lnv_single_instance_desc_default();
    LnvPlatformCaps caps;
    LnvNativeSurface ns;
    bool is_primary = false;
    char app_id[64];
    const char *argv1[] = {"app", "/tmp/x11-doc.txt"};
    const char *old_ds = getenv("DESKTOP_STARTUP_ID");
    const char *old_wl = getenv("XDG_ACTIVATION_TOKEN");
    char *saved_ds = old_ds != NULL ? strdup(old_ds) : NULL;
    char *saved_wl = old_wl != NULL ? strdup(old_wl) : NULL;

    if (getenv("DISPLAY") == NULL || getenv("DISPLAY")[0] == '\0' || !tx11_load_(&api)) {
        printf("  [skip] X11 DISPLAY or libX11.so.6 unavailable\n");
        free(saved_ds); free(saved_wl);
        return;
    }

    unsetenv("XDG_ACTIVATION_TOKEN");
    unsetenv("DESKTOP_STARTUP_ID");

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    lnv_platform_caps(p, &caps);
    if (strcmp(caps.video_driver, "x11") != 0) {
        printf("  [skip] active video driver is '%s' (not x11)\n", caps.video_driver);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        if (saved_ds != NULL) { setenv("DESKTOP_STARTUP_ID", saved_ds, 1); free(saved_ds); }
        if (saved_wl != NULL) { setenv("XDG_ACTIVATION_TOKEN", saved_wl, 1); free(saved_wl); }
        return;
    }

    wm_dpy = api.open_display(NULL);
    LNV_REQUIRE(wm_dpy != NULL);
    root = api.root_window(wm_dpy, api.default_screen(wm_dpy));
    a_active = api.intern_atom(wm_dpy, "_NET_ACTIVE_WINDOW", 0);
    a_startup_id = api.intern_atom(wm_dpy, "_NET_STARTUP_ID", 0);
    a_startup_begin = api.intern_atom(wm_dpy, "_NET_STARTUP_INFO_BEGIN", 0);
    a_startup_info = api.intern_atom(wm_dpy, "_NET_STARTUP_INFO", 0);
    a_utf8 = api.intern_atom(wm_dpy, "UTF8_STRING", 0);
    /* SubstructureNotifyMask (1<<19) | PropertyChangeMask (1<<22) */
    (void)api.select_input(wm_dpy, root, (1L << 19) | (1L << 22));
    api.sync(wm_dpy, 1);

    snprintf(app_id, sizeof(app_id), "lnv.ki1096.x11.%d", (int)getpid());
    sid.app_id = app_id;
    LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sid, &primary, &is_primary) == LNV_OK);
    LNV_REQUIRE(is_primary && primary != NULL);
    LNV_REQUIRE(lnv_single_instance_attach_platform(primary, p) == LNV_OK);

    wd.width = 220; wd.height = 160; wd.title = "X11-Act";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &ns) == LNV_OK);
    LNV_REQUIRE(ns.kind == LNV_NATIVE_SURFACE_XLIB && ns.window_id != 0u);
    {
        TX11Xid xwin = (TX11Xid)ns.window_id;
        LnvSingleInstance *sec = NULL;
        bool sec_primary = true;
        LnvSingleInstanceDesc sd2 = lnv_single_instance_desc_default();
        bool got_open = false;
        char got_tok[280];
        int64_t end;
        bool saw_active = false;
        long active_source = 0;
        long active_ts = 0;
        char startup_msg[512];
        size_t startup_len = 0u;
        got_tok[0] = '\0';
        startup_msg[0] = '\0';

        /* Drain creation events before testing raise. */
        api.sync(wm_dpy, 1);

        /* Second instance consumes DESKTOP_STARTUP_ID, unsets it, forwards it to primary. */
        setenv("DESKTOP_STARTUP_ID", "lnv-x11-launch-77_TIME98765", 1);
        sd2.app_id = app_id;
        sd2.argc = 2;
        sd2.argv = argv1;
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd2, &sec, &sec_primary));
        LNV_CHECK(!sec_primary && sec == NULL);
        LNV_CHECK(getenv("DESKTOP_STARTUP_ID") == NULL);

        end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        while (!got_open && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES) {
                    got_open = true;
                    if (ev.u.open_files.activation_token != NULL) {
                        snprintf(got_tok, sizeof(got_tok), "%s", ev.u.open_files.activation_token);
                    }
                }
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(got_open);
        LNV_CHECK(strcmp(got_tok, "lnv-x11-launch-77_TIME98765") == 0);

        /* Primary raises window with token -> sets _NET_STARTUP_ID, sends _NET_ACTIVE_WINDOW + startup remove. */
        LNV_CHECK_OK(lnv_platform_window_raise(p, w, got_tok));
        api.sync(wm_dpy, 0);

        /* 1. Verify _NET_STARTUP_ID window property. */
        {
            TX11Atom act_type = 0ul;
            int act_fmt = 0;
            unsigned long nitems = 0ul, after = 0ul;
            unsigned char *data = NULL;
            LNV_CHECK(api.get_window_property(wm_dpy, xwin, a_startup_id, 0, 128, 0, a_utf8,
                                              &act_type, &act_fmt, &nitems, &after, &data) == 0);
            LNV_CHECK(act_type == a_utf8 && act_fmt == 8 && data != NULL &&
                      nitems == strlen("lnv-x11-launch-77_TIME98765") &&
                      memcmp(data, "lnv-x11-launch-77_TIME98765", nitems) == 0);
            if (data != NULL) api.xfree(data);
        }

        /* 2. Verify _NET_ACTIVE_WINDOW and _NET_STARTUP_INFO_BEGIN/INFO ClientMessages on root. */
        {
            int64_t wait_end = lnv_time_now_ns() + 500LL * LNV_NS_PER_MS;
            while (lnv_time_now_ns() < wait_end) {
                api.sync(wm_dpy, 0);
                while (api.pending(wm_dpy) > 0) {
                    TX11Event ev;
                    api.next_event(wm_dpy, &ev);
                    if (ev.type == 33 /* ClientMessage */) {
                        if (ev.xclient.message_type == a_active && ev.xclient.window == xwin &&
                            ev.xclient.format == 32 && ev.xclient.data.l[1] == 98765L) {
                            saw_active = true;
                            active_source = ev.xclient.data.l[0];
                            active_ts = ev.xclient.data.l[1];
                        } else if (ev.xclient.message_type == a_startup_begin ||
                                   ev.xclient.message_type == a_startup_info) {
                            size_t k;
                            if (ev.xclient.message_type == a_startup_begin) startup_len = 0u;
                            for (k = 0u; k < 20u && startup_len + 1u < sizeof(startup_msg); ++k) {
                                char ch = ev.xclient.data.b[k];
                                startup_msg[startup_len++] = ch;
                                if (ch == '\0') break;
                            }
                            startup_msg[startup_len] = '\0';
                        }
                    }
                }
                if (saw_active && strstr(startup_msg, "remove: ID=") != NULL) break;
                lnv_sleep_ns(10 * LNV_NS_PER_MS);
            }
        }
        LNV_CHECK(saw_active);
        LNV_CHECK_EQ_INT((int)active_source, 1);
        LNV_CHECK_EQ_INT((int)active_ts, 98765);
        LNV_CHECK(strstr(startup_msg, "remove: ID=") != NULL);
        LNV_CHECK(strstr(startup_msg, "lnv-x11-launch-77_TIME98765") != NULL);

        /* 3. Direct raise matching DESKTOP_STARTUP_ID unsets env var so children do not inherit it. */
        setenv("DESKTOP_STARTUP_ID", "lnv-direct-tok_TIME42", 1);
        LNV_CHECK_OK(lnv_platform_window_raise(p, w, "lnv-direct-tok_TIME42"));
        LNV_CHECK(getenv("DESKTOP_STARTUP_ID") == NULL);
    }

    (void)lnv_single_instance_attach_platform(primary, NULL);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_single_instance_destroy(primary);
    lnv_context_destroy(ctx);
    api.close_display(wm_dpy);

    if (saved_ds != NULL) { setenv("DESKTOP_STARTUP_ID", saved_ds, 1); free(saved_ds); }
    else unsetenv("DESKTOP_STARTUP_ID");
    if (saved_wl != NULL) { setenv("XDG_ACTIVATION_TOKEN", saved_wl, 1); free(saved_wl); }
    else unsetenv("XDG_ACTIVATION_TOKEN");
}

LNV_TEST_SUITE(x11_activation) = {
    {"conformance.platform.x11_activation.window_raise_startup_id", test_x11_window_raise_startup_id},
};
LNV_TEST_SUITE_COUNT(x11_activation);

#else

LNV_TEST_SUITE(x11_activation) = {
    {NULL, NULL},
};
const size_t lnv_test_suite_x11_activation_count = 0u;

#endif
