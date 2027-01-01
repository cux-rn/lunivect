/*
 * Conformance tests: Linux X11 native CLIPBOARD (RFC-0040 PR #6, KI-2061, KI-2062) and incoming XDND,
 * using a second independent X11 Display connection on a helper thread to act as another program.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#include "platform_internal.h"
#include "drop_in.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_PLATFORM_SDL3)

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal frozen Xlib ABI for the second test connection (no Xlib header macro pollution). */
#define T_X11_PROPERTY_NOTIFY_   28
#define T_X11_SELECTION_CLEAR_   29
#define T_X11_SELECTION_REQUEST_ 30
#define T_X11_SELECTION_NOTIFY_  31
#define T_X11_CLIENT_MESSAGE_    33

#define T_X11_PROP_NEW_VALUE_    0
#define T_X11_PROP_DELETE_       1
#define T_X11_PROP_REPLACE_      0
#define T_X11_INPUT_ONLY_        2u
#define T_X11_XA_ATOM_           4UL
#define T_X11_XA_INTEGER_        19UL
#define T_X11_XA_STRING_         31UL
#define T_X11_CURRENT_TIME_      0UL
#define T_X11_PROP_CHANGE_MASK_  4194304L
#define T_X11_NO_EVENT_MASK_     0L

typedef unsigned long TX11Xid;
typedef unsigned long TX11Atom;

typedef struct TX11AnyEvent {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    TX11Xid window;
} TX11AnyEvent;

typedef struct TX11PropertyEvent {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    TX11Xid window;
    TX11Atom atom;
    unsigned long time;
    int state;
} TX11PropertyEvent;

typedef struct TX11SelectionClearEvent {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    TX11Xid window;
    TX11Atom selection;
    unsigned long time;
} TX11SelectionClearEvent;

typedef struct TX11SelectionRequestEvent {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    TX11Xid owner;
    TX11Xid requestor;
    TX11Atom selection;
    TX11Atom target;
    TX11Atom property;
    unsigned long time;
} TX11SelectionRequestEvent;

typedef struct TX11SelectionEvent {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    TX11Xid requestor;
    TX11Atom selection;
    TX11Atom target;
    TX11Atom property;
    unsigned long time;
} TX11SelectionEvent;

typedef struct TX11ClientMessageEvent {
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
} TX11ClientMessageEvent;

typedef union TX11Event {
    int type;
    TX11AnyEvent xany;
    TX11PropertyEvent xproperty;
    TX11SelectionClearEvent xselectionclear;
    TX11SelectionRequestEvent xselectionrequest;
    TX11SelectionEvent xselection;
    TX11ClientMessageEvent xclient;
    long pad[24];
} TX11Event;

typedef struct TX11Api {
    void *(*open_display)(const char *name);
    int (*close_display)(void *dpy);
    int (*connection_number)(void *dpy);
    int (*pending)(void *dpy);
    int (*next_event)(void *dpy, TX11Event *ev);
    int (*flush)(void *dpy);
    int (*sync)(void *dpy, int discard);
    int (*default_screen)(void *dpy);
    TX11Xid (*root_window)(void *dpy, int screen);
    TX11Xid (*create_window)(void *dpy, TX11Xid parent, int x, int y, unsigned int w, unsigned int h,
                             unsigned int bw, int depth, unsigned int cls, void *visual,
                             unsigned long valuemask, void *attrs);
    int (*destroy_window)(void *dpy, TX11Xid w);
    int (*map_window)(void *dpy, TX11Xid w);
    int (*unmap_window)(void *dpy, TX11Xid w);
    int (*raise_window)(void *dpy, TX11Xid w);
    int (*select_input)(void *dpy, TX11Xid w, long mask);
    TX11Atom (*intern_atom)(void *dpy, const char *name, int only_if_exists);
    char *(*get_atom_name)(void *dpy, TX11Atom atom);
    int (*xfree)(void *p);
    int (*set_selection_owner)(void *dpy, TX11Atom sel, TX11Xid owner, unsigned long time);
    TX11Xid (*get_selection_owner)(void *dpy, TX11Atom sel);
    int (*convert_selection)(void *dpy, TX11Atom sel, TX11Atom target, TX11Atom prop,
                             TX11Xid requestor, unsigned long time);
    int (*change_property)(void *dpy, TX11Xid w, TX11Atom prop, TX11Atom type, int format, int mode,
                           const unsigned char *data, int nelements);
    int (*delete_property)(void *dpy, TX11Xid w, TX11Atom prop);
    int (*get_window_property)(void *dpy, TX11Xid w, TX11Atom prop, long offset, long length, int del,
                               TX11Atom req_type, TX11Atom *actual_type, int *actual_format,
                               unsigned long *nitems, unsigned long *bytes_after, unsigned char **prop_ret);
    int (*send_event)(void *dpy, TX11Xid w, int propagate, long mask, TX11Event *ev);
    int (*translate_coords)(void *dpy, TX11Xid src_w, TX11Xid dst_w, int sx, int sy,
                            int *dx, int *dy, TX11Xid *child);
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
           tx11_sym_(lib, "XConnectionNumber", &a->connection_number) &&
           tx11_sym_(lib, "XPending", &a->pending) &&
           tx11_sym_(lib, "XNextEvent", &a->next_event) &&
           tx11_sym_(lib, "XFlush", &a->flush) &&
           tx11_sym_(lib, "XSync", &a->sync) &&
           tx11_sym_(lib, "XDefaultScreen", &a->default_screen) &&
           tx11_sym_(lib, "XRootWindow", &a->root_window) &&
           tx11_sym_(lib, "XCreateWindow", &a->create_window) &&
           tx11_sym_(lib, "XDestroyWindow", &a->destroy_window) &&
           tx11_sym_(lib, "XMapWindow", &a->map_window) &&
           tx11_sym_(lib, "XUnmapWindow", &a->unmap_window) &&
           tx11_sym_(lib, "XRaiseWindow", &a->raise_window) &&
           tx11_sym_(lib, "XSelectInput", &a->select_input) &&
           tx11_sym_(lib, "XInternAtom", &a->intern_atom) &&
           tx11_sym_(lib, "XGetAtomName", &a->get_atom_name) &&
           tx11_sym_(lib, "XFree", &a->xfree) &&
           tx11_sym_(lib, "XSetSelectionOwner", &a->set_selection_owner) &&
           tx11_sym_(lib, "XGetSelectionOwner", &a->get_selection_owner) &&
           tx11_sym_(lib, "XConvertSelection", &a->convert_selection) &&
           tx11_sym_(lib, "XChangeProperty", &a->change_property) &&
           tx11_sym_(lib, "XDeleteProperty", &a->delete_property) &&
           tx11_sym_(lib, "XGetWindowProperty", &a->get_window_property) &&
           tx11_sym_(lib, "XSendEvent", &a->send_event) &&
           tx11_sym_(lib, "XTranslateCoordinates", &a->translate_coords);
}

static bool tx11_init_platform_(LnvTrackingAllocator *tr, LnvContext **out_ctx, LnvPlatform **out_p)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    const char *drv;
    lnv_tracking_allocator_init(tr, lnv_default_allocator());
    cd.allocator = &tr->iface;
    if (lnv_context_create(&cd, out_ctx) != LNV_OK) return false;
    pd.backend = LNV_PLATFORM_BACKEND_AUTO;
    if (lnv_platform_create(*out_ctx, &pd, out_p) != LNV_OK) {
        lnv_context_destroy(*out_ctx);
        *out_ctx = NULL;
        return false;
    }
    drv = SDL_GetCurrentVideoDriver();
    if (drv == NULL || strcmp(drv, "x11") != 0) {
        lnv_platform_destroy(*out_p);
        lnv_context_destroy(*out_ctx);
        *out_p = NULL;
        *out_ctx = NULL;
        lnv_tracking_allocator_destroy(tr);
        return false;
    }
    return true;
}

static void tx11_destroy_platform_(LnvTrackingAllocator *tr, LnvContext *ctx, LnvPlatform *p)
{
    LnvAllocStats st;
    if (p != NULL) lnv_platform_destroy(p);
    if (ctx != NULL) lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(tr);
}

static void tx11_pump_platform_(LnvPlatform *p, int ms)
{
    LnvEvent ev;
    int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        while (lnv_platform_poll_event(p, &ev)) {}
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
}

/* ---- Peer helper: reads CLIPBOARD from Lunivect via second X11 connection (supports INCR) ---- */
static bool tx11_peer_request_clip_(const TX11Api *api, void *dpy, TX11Xid win, LnvPlatform *p,
                                    TX11Atom target, uint8_t **out_bytes, size_t *out_len,
                                    TX11Atom *out_type, bool *out_saw_incr)
{
    TX11Atom clip = api->intern_atom(dpy, "CLIPBOARD", 0);
    TX11Atom incr = api->intern_atom(dpy, "INCR", 0);
    TX11Atom prop = api->intern_atom(dpy, "LNV_TEST_PEER_PROP", 0);
    int64_t deadline = lnv_time_now_ns() + 6000LL * LNV_NS_PER_MS;
    bool in_incr = false;
    uint8_t *buf = NULL;
    size_t len = 0u, cap = 0u;
    LnvEvent ev;

    *out_bytes = NULL;
    *out_len = 0u;
    if (out_type != NULL) *out_type = 0ul;
    if (out_saw_incr != NULL) *out_saw_incr = false;

    api->delete_property(dpy, win, prop);
    api->convert_selection(dpy, clip, target, prop, win, T_X11_CURRENT_TIME_);
    api->flush(dpy);

    while (lnv_time_now_ns() < deadline) {
        while (lnv_platform_poll_event(p, &ev)) {}
        while (api->pending(dpy) > 0) {
            TX11Event xev;
            api->next_event(dpy, &xev);
            if (!in_incr && xev.type == T_X11_SELECTION_NOTIFY_ && xev.xselection.requestor == win) {
                TX11Atom atype = 0ul;
                int afmt = 0;
                unsigned long nitems = 0ul, after = 0ul;
                unsigned char *data = NULL;
                if (xev.xselection.property == 0ul) {
                    free(buf);
                    return false;
                }
                if (api->get_window_property(dpy, win, prop, 0L, 16777216L, 1, 0ul,
                                             &atype, &afmt, &nitems, &after, &data) != 0) {
                    free(buf);
                    return false;
                }
                if (atype == incr) {
                    in_incr = true;
                    if (out_saw_incr != NULL) *out_saw_incr = true;
                    if (data != NULL) api->xfree(data);
                    api->flush(dpy);
                } else {
                    size_t bytes = (size_t)nitems * (afmt == 32 ? sizeof(long) : (afmt == 16 ? 2u : 1u));
                    if (bytes > 0u && data != NULL) {
                        buf = (uint8_t *)malloc(bytes);
                        if (buf != NULL) memcpy(buf, data, bytes);
                        len = bytes;
                    }
                    if (data != NULL) api->xfree(data);
                    if (out_type != NULL) *out_type = atype;
                    *out_bytes = buf;
                    *out_len = len;
                    return true;
                }
            } else if (in_incr && xev.type == T_X11_PROPERTY_NOTIFY_ &&
                       xev.xproperty.window == win && xev.xproperty.atom == prop &&
                       xev.xproperty.state == T_X11_PROP_NEW_VALUE_) {
                TX11Atom atype = 0ul;
                int afmt = 0;
                unsigned long nitems = 0ul, after = 0ul;
                unsigned char *data = NULL;
                if (api->get_window_property(dpy, win, prop, 0L, 16777216L, 1, 0ul,
                                             &atype, &afmt, &nitems, &after, &data) == 0) {
                    size_t bytes = (size_t)nitems * (afmt == 32 ? sizeof(long) : (afmt == 16 ? 2u : 1u));
                    if (bytes == 0u) {
                        if (data != NULL) api->xfree(data);
                        if (out_type != NULL) *out_type = atype;
                        *out_bytes = buf;
                        *out_len = len;
                        return true;
                    }
                    if (len + bytes > cap) {
                        size_t ncap = cap == 0u ? 65536u : cap * 2u;
                        uint8_t *nb;
                        while (ncap < len + bytes) ncap *= 2u;
                        nb = (uint8_t *)realloc(buf, ncap);
                        if (nb == NULL) {
                            if (data != NULL) api->xfree(data);
                            free(buf);
                            return false;
                        }
                        buf = nb;
                        cap = ncap;
                    }
                    if (data != NULL) {
                        memcpy(buf + len, data, bytes);
                        api->xfree(data);
                    }
                    len += bytes;
                    api->flush(dpy);
                }
            }
        }
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    free(buf);
    return false;
}

/* ---- Background peer thread serving CLIPBOARD / CLIPBOARD_MANAGER on a 2nd X11 connection ---- */
typedef enum TX11PeerMode {
    T_PEER_NORMAL = 0,
    T_PEER_INCR_SERVE,
    T_PEER_SILENT_TIMEOUT,
    T_PEER_BOGUS_INCR_HINT,
    T_PEER_OVER_64MIB_INCR,
    T_PEER_DRIP_1BYTE,
    T_PEER_BAD_TARGETS,
    T_PEER_MANAGER_SAVE,
    T_PEER_MANAGER_STALL
} TX11PeerMode;

typedef struct TX11PeerServer {
    TX11Api api;
    void *dpy;
    TX11Xid win;
    TX11Atom a_clip, a_targets, a_incr, a_utf8, a_string, a_custom, a_html_caps, a_mgr, a_save, a_multi;
    TX11PeerMode mode;
    const uint8_t *payload;
    size_t payload_len;
    size_t incr_chunk;
    LnvAtomicU32 stop;
    LnvAtomicU32 ready;
    LnvAtomicU32 lost_owner;
    LnvAtomicU32 save_count;
    LnvAtomicU32 saved_ok;
    uint8_t saved_text[64];
    size_t saved_text_len;
    uint8_t saved_bin[64];
    size_t saved_bin_len;
    /* Active INCR send inside peer thread */
    bool incr_active;
    TX11Xid incr_req_win;
    TX11Atom incr_prop;
    TX11Atom incr_type;
    size_t incr_off;
    size_t incr_sent_total;
    int64_t next_drip_ns;
    LnvThread *thread;
} TX11PeerServer;

static void tx11_peer_send_notify_(TX11PeerServer *s, const TX11SelectionRequestEvent *r, TX11Atom prop)
{
    TX11Event rep;
    memset(&rep, 0, sizeof(rep));
    rep.xselection.type = T_X11_SELECTION_NOTIFY_;
    rep.xselection.display = s->dpy;
    rep.xselection.requestor = r->requestor;
    rep.xselection.selection = r->selection;
    rep.xselection.target = r->target;
    rep.xselection.property = prop;
    rep.xselection.time = r->time;
    s->api.send_event(s->dpy, r->requestor, 0, T_X11_NO_EVENT_MASK_, &rep);
    s->api.flush(s->dpy);
}

static bool tx11_peer_fetch_from_owner_(TX11PeerServer *s, TX11Atom target, uint8_t *dst, size_t cap, size_t *out_len)
{
    TX11Atom prop = s->api.intern_atom(s->dpy, "LNV_MGR_FETCH", 0);
    int64_t deadline = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
    *out_len = 0u;
    s->api.delete_property(s->dpy, s->win, prop);
    s->api.convert_selection(s->dpy, s->a_clip, target, prop, s->win, T_X11_CURRENT_TIME_);
    s->api.flush(s->dpy);
    while (lnv_time_now_ns() < deadline) {
        while (s->api.pending(s->dpy) > 0) {
            TX11Event ev;
            s->api.next_event(s->dpy, &ev);
            if (ev.type == T_X11_SELECTION_NOTIFY_ && ev.xselection.requestor == s->win &&
                ev.xselection.selection == s->a_clip && ev.xselection.target == target) {
                TX11Atom at = 0ul;
                int af = 0;
                unsigned long n = 0ul, after = 0ul;
                unsigned char *data = NULL;
                if (ev.xselection.property == 0ul) return false;
                if (s->api.get_window_property(s->dpy, s->win, prop, 0L, 16384L, 1, 0ul,
                                               &at, &af, &n, &after, &data) == 0) {
                    size_t copy = n < cap ? (size_t)n : cap;
                    if (copy > 0u && data != NULL) memcpy(dst, data, copy);
                    *out_len = (size_t)n;
                    if (data != NULL) s->api.xfree(data);
                    return true;
                }
                return false;
            }
        }
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    return false;
}

static void tx11_peer_thread_(void *arg)
{
    TX11PeerServer *s = (TX11PeerServer *)arg;
    int fd;
    TX11Xid root;

    s->dpy = s->api.open_display(NULL);
    if (s->dpy == NULL) {
        lnv_atomic_store_u32(&s->ready, 2u, LNV_ORDER_RELEASE);
        return;
    }
    root = s->api.root_window(s->dpy, s->api.default_screen(s->dpy));
    s->win = s->api.create_window(s->dpy, root, -50, -50, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    s->api.select_input(s->dpy, s->win, T_X11_PROP_CHANGE_MASK_);

    s->a_clip = s->api.intern_atom(s->dpy, "CLIPBOARD", 0);
    s->a_targets = s->api.intern_atom(s->dpy, "TARGETS", 0);
    s->a_incr = s->api.intern_atom(s->dpy, "INCR", 0);
    s->a_utf8 = s->api.intern_atom(s->dpy, "UTF8_STRING", 0);
    s->a_string = T_X11_XA_STRING_;
    s->a_custom = s->api.intern_atom(s->dpy, "application/x-peer", 0);
    s->a_html_caps = s->api.intern_atom(s->dpy, "Text/HTML", 0);
    s->a_mgr = s->api.intern_atom(s->dpy, "CLIPBOARD_MANAGER", 0);
    s->a_save = s->api.intern_atom(s->dpy, "SAVE_TARGETS", 0);
    s->a_multi = s->api.intern_atom(s->dpy, "MULTIPLE", 0);

    if (s->mode == T_PEER_MANAGER_SAVE || s->mode == T_PEER_MANAGER_STALL) {
        s->api.set_selection_owner(s->dpy, s->a_mgr, s->win, T_X11_CURRENT_TIME_);
    } else {
        s->api.set_selection_owner(s->dpy, s->a_clip, s->win, T_X11_CURRENT_TIME_);
    }
    s->api.sync(s->dpy, 0);
    lnv_atomic_store_u32(&s->ready, 1u, LNV_ORDER_RELEASE);

    fd = s->api.connection_number(s->dpy);
    while (lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (s->api.pending(s->dpy) == 0) (void)poll(&pfd, 1, 10);

        while (s->api.pending(s->dpy) > 0) {
            TX11Event ev;
            s->api.next_event(s->dpy, &ev);
            if (ev.type == T_X11_SELECTION_CLEAR_) {
                lnv_atomic_store_u32(&s->lost_owner, 1u, LNV_ORDER_RELEASE);
            } else if (ev.type == T_X11_SELECTION_REQUEST_) {
                const TX11SelectionRequestEvent *r = &ev.xselectionrequest;
                TX11Atom prop = r->property != 0ul ? r->property : r->target;

                if (s->mode == T_PEER_SILENT_TIMEOUT) continue;
                if (s->mode == T_PEER_MANAGER_STALL) {
                    if (r->selection == s->a_mgr && r->target == s->a_save) {
                        lnv_atomic_fetch_add_u32(&s->save_count, 1u, LNV_ORDER_RELAXED);
                    }
                    continue;
                }
                if (s->mode == T_PEER_MANAGER_SAVE && r->selection == s->a_mgr && r->target == s->a_save) {
                    TX11Atom at = 0ul;
                    int af = 0;
                    unsigned long n = 0ul, after = 0ul;
                    unsigned char *data = NULL;
                    TX11Atom a_bin = s->api.intern_atom(s->dpy, "application/x-bin", 0);
                    lnv_atomic_fetch_add_u32(&s->save_count, 1u, LNV_ORDER_RELAXED);
                    if (r->property != 0ul &&
                        s->api.get_window_property(s->dpy, r->requestor, r->property, 0L, 1024L, 0, T_X11_XA_ATOM_,
                                                   &at, &af, &n, &after, &data) == 0) {
                        if (data != NULL) s->api.xfree(data);
                    }
                    {
                        bool ok1 = tx11_peer_fetch_from_owner_(s, s->a_utf8, s->saved_text, sizeof(s->saved_text), &s->saved_text_len);
                        bool ok2 = tx11_peer_fetch_from_owner_(s, a_bin, s->saved_bin, sizeof(s->saved_bin), &s->saved_bin_len);
                        if (ok1 && ok2) lnv_atomic_store_u32(&s->saved_ok, 1u, LNV_ORDER_RELEASE);
                    }
                    tx11_peer_send_notify_(s, r, prop);
                    continue;
                }
                if (r->target == s->a_targets) {
                    if (s->mode == T_PEER_BAD_TARGETS) {
                        static const char garbage[] = "not-atoms";
                        s->api.change_property(s->dpy, r->requestor, prop, T_X11_XA_STRING_, 8,
                                               T_X11_PROP_REPLACE_, (const unsigned char *)garbage, (int)sizeof(garbage) - 1);
                        tx11_peer_send_notify_(s, r, prop);
                    } else {
                        TX11Atom list[5];
                        list[0] = s->a_targets;
                        list[1] = s->a_utf8;
                        list[2] = s->a_string;
                        list[3] = s->a_custom;
                        list[4] = s->a_html_caps;
                        s->api.change_property(s->dpy, r->requestor, prop, T_X11_XA_ATOM_, 32,
                                               T_X11_PROP_REPLACE_, (const unsigned char *)list, 5);
                        tx11_peer_send_notify_(s, r, prop);
                    }
                } else if (s->mode == T_PEER_NORMAL) {
                    if (r->target == s->a_utf8) {
                        static const char txt[] = "peer-utf8-\xE4\xB8\xAD";
                        s->api.change_property(s->dpy, r->requestor, prop, s->a_utf8, 8,
                                               T_X11_PROP_REPLACE_, (const unsigned char *)txt, (int)sizeof(txt) - 1);
                        tx11_peer_send_notify_(s, r, prop);
                    } else if (r->target == s->a_string) {
                        static const unsigned char lat1[4] = {'c', 'a', 'f', 0xE9u};
                        s->api.change_property(s->dpy, r->requestor, prop, s->a_string, 8,
                                               T_X11_PROP_REPLACE_, lat1, 4);
                        tx11_peer_send_notify_(s, r, prop);
                    } else if (r->target == s->a_custom) {
                        static const unsigned char raw[5] = {10u, 20u, 30u, 40u, 50u};
                        s->api.change_property(s->dpy, r->requestor, prop, s->a_custom, 8,
                                               T_X11_PROP_REPLACE_, raw, 5);
                        tx11_peer_send_notify_(s, r, prop);
                    } else if (r->target == s->a_html_caps) {
                        static const char h[] = "<p>ok</p>";
                        s->api.change_property(s->dpy, r->requestor, prop, s->a_html_caps, 8,
                                               T_X11_PROP_REPLACE_, (const unsigned char *)h, (int)sizeof(h) - 1);
                        tx11_peer_send_notify_(s, r, prop);
                    } else {
                        tx11_peer_send_notify_(s, r, 0ul);
                    }
                } else if (s->mode == T_PEER_INCR_SERVE) {
                    long hint = (long)s->payload_len;
                    s->api.select_input(s->dpy, r->requestor, T_X11_PROP_CHANGE_MASK_);
                    s->api.change_property(s->dpy, r->requestor, prop, s->a_incr, 32,
                                           T_X11_PROP_REPLACE_, (const unsigned char *)&hint, 1);
                    s->incr_active = true;
                    s->incr_req_win = r->requestor;
                    s->incr_prop = prop;
                    s->incr_type = r->target;
                    s->incr_off = 0u;
                    tx11_peer_send_notify_(s, r, prop);
                } else if (s->mode == T_PEER_BOGUS_INCR_HINT) {
                    long hint = (long)(100u * 1024u * 1024u);
                    s->api.change_property(s->dpy, r->requestor, prop, s->a_incr, 32,
                                           T_X11_PROP_REPLACE_, (const unsigned char *)&hint, 1);
                    tx11_peer_send_notify_(s, r, prop);
                } else if (s->mode == T_PEER_OVER_64MIB_INCR) {
                    long hint = 0L;
                    s->api.select_input(s->dpy, r->requestor, T_X11_PROP_CHANGE_MASK_);
                    s->api.change_property(s->dpy, r->requestor, prop, s->a_incr, 32,
                                           T_X11_PROP_REPLACE_, (const unsigned char *)&hint, 1);
                    s->incr_active = true;
                    s->incr_req_win = r->requestor;
                    s->incr_prop = prop;
                    s->incr_type = r->target;
                    s->incr_sent_total = 0u;
                    tx11_peer_send_notify_(s, r, prop);
                } else if (s->mode == T_PEER_DRIP_1BYTE) {
                    long hint = 100000L;
                    s->api.select_input(s->dpy, r->requestor, T_X11_PROP_CHANGE_MASK_);
                    s->api.change_property(s->dpy, r->requestor, prop, s->a_incr, 32,
                                           T_X11_PROP_REPLACE_, (const unsigned char *)&hint, 1);
                    s->incr_active = true;
                    s->incr_req_win = r->requestor;
                    s->incr_prop = prop;
                    s->incr_type = r->target;
                    s->incr_sent_total = 0u;
                    s->next_drip_ns = 0;
                    tx11_peer_send_notify_(s, r, prop);
                } else {
                    tx11_peer_send_notify_(s, r, 0ul);
                }
            } else if (ev.type == T_X11_PROPERTY_NOTIFY_ && s->incr_active &&
                       ev.xproperty.window == s->incr_req_win &&
                       ev.xproperty.atom == s->incr_prop &&
                       ev.xproperty.state == T_X11_PROP_DELETE_) {
                if (s->mode == T_PEER_INCR_SERVE) {
                    if (s->incr_off < s->payload_len) {
                        size_t take = s->payload_len - s->incr_off;
                        if (take > s->incr_chunk) take = s->incr_chunk;
                        s->api.change_property(s->dpy, s->incr_req_win, s->incr_prop, s->incr_type, 8,
                                               T_X11_PROP_REPLACE_, s->payload + s->incr_off, (int)take);
                        s->incr_off += take;
                    } else {
                        s->api.change_property(s->dpy, s->incr_req_win, s->incr_prop, s->incr_type, 8,
                                               T_X11_PROP_REPLACE_, NULL, 0);
                        s->incr_active = false;
                    }
                    s->api.flush(s->dpy);
                } else if (s->mode == T_PEER_OVER_64MIB_INCR) {
                    if (s->incr_sent_total <= (size_t)LNV_TRANSFER_MAX_BYTES + 262144u) {
                        static unsigned char big_chunk[262144];
                        s->api.change_property(s->dpy, s->incr_req_win, s->incr_prop, s->incr_type, 8,
                                               T_X11_PROP_REPLACE_, big_chunk, (int)sizeof(big_chunk));
                        s->incr_sent_total += sizeof(big_chunk);
                        s->api.flush(s->dpy);
                    } else {
                        s->incr_active = false;
                    }
                } else if (s->mode == T_PEER_DRIP_1BYTE) {
                    if (s->incr_sent_total < 400u) {
                        unsigned char b = (unsigned char)('a' + (s->incr_sent_total % 26u));
                        lnv_sleep_ns(4LL * LNV_NS_PER_MS);
                        s->api.change_property(s->dpy, s->incr_req_win, s->incr_prop, s->incr_type, 8,
                                               T_X11_PROP_REPLACE_, &b, 1);
                        s->incr_sent_total++;
                        s->api.flush(s->dpy);
                    } else {
                        s->incr_active = false;
                    }
                }
            }
        }
    }

    s->api.destroy_window(s->dpy, s->win);
    s->api.close_display(s->dpy);
    s->dpy = NULL;
}

static bool tx11_peer_start_(TX11PeerServer *s, TX11PeerMode mode, const uint8_t *payload, size_t len, size_t chunk)
{
    int64_t deadline = lnv_time_now_ns() + 3000LL * LNV_NS_PER_MS;
    memset(s, 0, sizeof(*s));
    if (!tx11_load_(&s->api)) return false;
    s->mode = mode;
    s->payload = payload;
    s->payload_len = len;
    s->incr_chunk = chunk > 0u ? chunk : 65536u;
    if (lnv_thread_create(lnv_default_allocator(), tx11_peer_thread_, s, "x11_peer", &s->thread) != LNV_OK) {
        return false;
    }
    while (lnv_atomic_load_u32(&s->ready, LNV_ORDER_ACQUIRE) == 0u && lnv_time_now_ns() < deadline) {
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    return lnv_atomic_load_u32(&s->ready, LNV_ORDER_ACQUIRE) == 1u;
}

static void tx11_peer_stop_(TX11PeerServer *s)
{
    if (s->thread != NULL) {
        lnv_atomic_store_u32(&s->stop, 1u, LNV_ORDER_RELEASE);
        lnv_thread_join(s->thread);
        s->thread = NULL;
    }
}

/* ---- Lazy offer & async read test callbacks ------------------------------------------------- */
typedef struct TX11OfferState {
    uint32_t provide_calls;
    uint32_t make_files_calls;
    uint32_t release_calls;
    bool fail_once;
    const uint8_t *big_payload;
    size_t big_len;
} TX11OfferState;

static LnvResult tx11_offer_provide_(void *user, const char *type, LnvStrBuf *out)
{
    TX11OfferState *st = (TX11OfferState *)user;
    st->provide_calls++;
    if (strcmp(type, "application/x-fail") == 0) return LNV_ERR_IO;
    if (strcmp(type, "text/plain") == 0) return lnv_strbuf_append_cstr(out, "lazy-x11-text");
    if (strcmp(type, "text/uri-list") == 0) return lnv_strbuf_append_cstr(out, "file:///tmp/x11_lazy.txt\r\n");
    if (strcmp(type, "application/x-bin") == 0) {
        if (st->big_payload != NULL) return lnv_strbuf_append(out, lnv_str_make((const char *)st->big_payload, st->big_len));
        return lnv_strbuf_append_cstr(out, "BIN123");
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult tx11_offer_make_files_(void *user)
{
    ((TX11OfferState *)user)->make_files_calls++;
    return LNV_OK;
}

static void tx11_offer_release_(void *user)
{
    ((TX11OfferState *)user)->release_calls++;
}

typedef struct TX11AsyncCap {
    bool called;
    LnvResult result;
    char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint8_t *data;
    size_t size;
} TX11AsyncCap;

static void tx11_async_cb_(void *user, LnvResult r, const char *type, const uint8_t *data, size_t size)
{
    TX11AsyncCap *c = (TX11AsyncCap *)user;
    c->called = true;
    c->result = r;
    (void)snprintf(c->type, sizeof(c->type), "%s", type != NULL ? type : "");
    c->size = size;
    if (size > 0u && data != NULL) {
        c->data = (uint8_t *)malloc(size);
        if (c->data != NULL) memcpy(c->data, data, size);
    }
}

/* ---- Test 1: Basic X11 clipboard + lazy offer + peer interop -------------------------------- */
static void test_x11_clip_basic_and_lazy(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11Api api;
    void *peer_dpy;
    TX11Xid peer_win, root;
    TX11Atom a_utf8, a_targets, a_custom, a_uri, a_fail;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    api.select_input(peer_dpy, peer_win, T_X11_PROP_CHANGE_MASK_);
    a_utf8 = api.intern_atom(peer_dpy, "UTF8_STRING", 0);
    a_targets = api.intern_atom(peer_dpy, "TARGETS", 0);
    a_custom = api.intern_atom(peer_dpy, "application/x-lv", 0);
    a_uri = api.intern_atom(peer_dpy, "text/uri-list", 0);
    a_fail = api.intern_atom(peer_dpy, "application/x-fail", 0);

    /* A. Eager set_text & set_data read by second X11 connection. */
    {
        uint8_t *got = NULL;
        size_t gl = 0u;
        static const char utf8[] = "hello x11 \xE4\xB8\xAD\xE6\x96\x87";
        static const uint8_t bin[4] = {1u, 2u, 3u, 4u};
        LnvClipboardItem items[2] = {
            {"application/x-lv", bin, sizeof(bin)},
            {"application/x-zero", NULL, 0u}
        };
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, utf8));
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_utf8, &got, &gl, NULL, NULL));
        LNV_CHECK(gl == sizeof(utf8) - 1u && got != NULL && memcmp(got, utf8, gl) == 0);
        free(got);

        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, items, 2u));
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_custom, &got, &gl, NULL, NULL));
        LNV_CHECK(gl == sizeof(bin) && got != NULL && memcmp(got, bin, sizeof(bin)) == 0);
        free(got);
    }

    /* B. Peer owns CLIPBOARD -> Lunivect reads text, Latin-1 STRING, custom MIME, canonical HTML. */
    {
        TX11PeerServer srv;
        LnvStrBuf sb;
        uint8_t *d = NULL;
        size_t sz = 0u;
        uint32_t cnt = 0u;
        LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_NORMAL, NULL, 0u, 0u));

        lnv_strbuf_init(&sb, &tr.iface);
        LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &sb));
        LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "peer-utf8-\xE4\xB8\xAD") == 0);
        lnv_strbuf_clear(&sb);
        LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &sb, &cnt));
        LNV_CHECK(cnt >= 3u);
        lnv_strbuf_destroy(&sb);

        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-peer"));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/html"));
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-peer", &d, &sz));
        LNV_CHECK(sz == 5u && d != NULL && d[0] == 10u && d[4] == 50u);
        if (d != NULL) lnv_platform_clipboard_free(p, d);
        d = NULL;

        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/html", &d, &sz));
        LNV_CHECK(sz == 9u && d != NULL && memcmp(d, "<p>ok</p>", 9u) == 0);
        if (d != NULL) lnv_platform_clipboard_free(p, d);
        d = NULL;

        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        tx11_peer_stop_(&srv);
    }

    /* C. Lazy set_offer: provide NOT called at copy time, only when peer requests target. */
    {
        static const char *const types[3] = {"text/plain", "text/uri-list", "application/x-fail"};
        TX11OfferState ost;
        LnvDataOffer off = lnv_data_offer_default();
        uint8_t *got = NULL;
        size_t gl = 0u;
        memset(&ost, 0, sizeof(ost));
        off.types = types;
        off.type_count = 3u;
        off.provide = tx11_offer_provide_;
        off.make_files = tx11_offer_make_files_;
        off.release = tx11_offer_release_;
        off.user = &ost;

        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
        LNV_CHECK_EQ_U64(ost.provide_calls, 0u);
        LNV_CHECK_EQ_U64(ost.make_files_calls, 0u);
        LNV_CHECK_EQ_U64(ost.release_calls, 0u);

        /* TARGETS query must not trigger provide. */
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_targets, &got, &gl, NULL, NULL));
        free(got);
        LNV_CHECK_EQ_U64(ost.provide_calls, 0u);

        /* Failing provide refuses that request without losing ownership. */
        LNV_CHECK(!tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_fail, &got, &gl, NULL, NULL));
        LNV_CHECK_EQ_U64(ost.provide_calls, 1u);
        LNV_CHECK_EQ_U64(ost.release_calls, 0u);

        /* Plain text request triggers provide lazily. */
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_utf8, &got, &gl, NULL, NULL));
        LNV_CHECK(gl == 13u && got != NULL && memcmp(got, "lazy-x11-text", 13u) == 0);
        free(got);
        LNV_CHECK_EQ_U64(ost.provide_calls, 2u);
        LNV_CHECK_EQ_U64(ost.make_files_calls, 0u);

        /* URI list request triggers provide + make_files. */
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_uri, &got, &gl, NULL, NULL));
        LNV_CHECK(gl == 26u && got != NULL && memcmp(got, "file:///tmp/x11_lazy.txt\r\n", 26u) == 0);
        free(got);
        LNV_CHECK_EQ_U64(ost.make_files_calls, 1u);

        /* Peer steals ownership -> SelectionClear invokes release exactly once. */
        api.set_selection_owner(peer_dpy, api.intern_atom(peer_dpy, "CLIPBOARD", 0), peer_win, T_X11_CURRENT_TIME_);
        api.sync(peer_dpy, 0);
        tx11_pump_platform_(p, 80);
        LNV_CHECK_EQ_U64(ost.release_calls, 1u);
    }

    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 2: INCR send & receive > 256 KiB (KI-2062 regression) ----------------------------- */
static void test_x11_clip_incr_and_ki2062(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11Api api;
    void *peer_dpy;
    TX11Xid peer_win, root;
    TX11Atom a_bin;
    const size_t big_len = 400u * 1024u;
    uint8_t *big;
    size_t i;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    big = (uint8_t *)malloc(big_len);
    LNV_REQUIRE(big != NULL);
    for (i = 0u; i < big_len; ++i) big[i] = (uint8_t)((i * 131u + 17u) & 0xFFu);

    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    api.select_input(peer_dpy, peer_win, T_X11_PROP_CHANGE_MASK_);
    a_bin = api.intern_atom(peer_dpy, "application/x-bin", 0);

    /* A. Eager set_data 400 KiB -> sent via INCR (KI-2062). */
    {
        LnvClipboardItem item = {"application/x-bin", big, big_len};
        uint8_t *got = NULL;
        size_t gl = 0u;
        bool saw_incr = false;
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &item, 1u));
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_bin, &got, &gl, NULL, &saw_incr));
        LNV_CHECK(saw_incr);
        LNV_CHECK(gl == big_len && got != NULL && memcmp(got, big, big_len) == 0);
        free(got);
    }

    /* B. Lazy set_offer 400 KiB -> sent via INCR (KI-2062). */
    {
        static const char *const types[1] = {"application/x-bin"};
        TX11OfferState ost;
        LnvDataOffer off = lnv_data_offer_default();
        uint8_t *got = NULL;
        size_t gl = 0u;
        bool saw_incr = false;
        memset(&ost, 0, sizeof(ost));
        ost.big_payload = big;
        ost.big_len = big_len;
        off.types = types;
        off.type_count = 1u;
        off.provide = tx11_offer_provide_;
        off.release = tx11_offer_release_;
        off.user = &ost;
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_bin, &got, &gl, NULL, &saw_incr));
        LNV_CHECK(saw_incr);
        LNV_CHECK(gl == big_len && got != NULL && memcmp(got, big, big_len) == 0);
        free(got);
        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        LNV_CHECK_EQ_U64(ost.release_calls, 1u);
    }

    /* C. Peer sends 400 KiB via INCR -> sync get_data and async read_async both receive exact bytes. */
    {
        TX11PeerServer srv;
        uint8_t *d = NULL;
        size_t sz = 0u;
        TX11AsyncCap cap;
        LnvEvent ev;
        int64_t deadline;
        LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_INCR_SERVE, big, big_len, 65536u));

        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-peer", &d, &sz));
        LNV_CHECK(sz == big_len && d != NULL && memcmp(d, big, big_len) == 0);
        if (d != NULL) lnv_platform_clipboard_free(p, d);

        memset(&cap, 0, sizeof(cap));
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "application/x-peer", tx11_async_cb_, &cap, NULL));
        deadline = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
        while (!cap.called && lnv_time_now_ns() < deadline) {
            (void)lnv_platform_wait_event(p, 50LL * LNV_NS_PER_MS, &ev);
        }
        LNV_CHECK(cap.called && cap.result == LNV_OK && cap.size == big_len &&
                  cap.data != NULL && memcmp(cap.data, big, big_len) == 0);
        free(cap.data);
        tx11_peer_stop_(&srv);
    }

    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    free(big);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 3: 5s idle timeout, non-blocking read_async, never steal owner (KI-2061) ---------- */
static void test_x11_clip_timeout_and_ki2061(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11PeerServer srv;
    TX11AsyncCap cap;
    LnvEvent ev;
    uint64_t rid = 0u;
    int64_t t0, t1, deadline;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_SILENT_TIMEOUT, NULL, 0u, 0u));

    /* A. read_async does not block poll_event and cancel_read cancels cleanly. */
    memset(&cap, 0, sizeof(cap));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/plain", tx11_async_cb_, &cap, &rid));
    t0 = lnv_time_now_ns();
    (void)lnv_platform_poll_event(p, &ev);
    t1 = lnv_time_now_ns();
    LNV_CHECK((t1 - t0) < 100LL * LNV_NS_PER_MS);
    LNV_CHECK(!cap.called);
    LNV_CHECK_OK(lnv_platform_clipboard_cancel_read(p, rid));
    tx11_pump_platform_(p, 40);
    LNV_CHECK(cap.called && cap.result == LNV_ERR_CANCELLED);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&srv.lost_owner, LNV_ORDER_ACQUIRE), 0u);

    /* B. Unresponsive owner times out after ~5s and keeps CLIPBOARD ownership (KI-2061). */
    memset(&cap, 0, sizeof(cap));
    t0 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/plain", tx11_async_cb_, &cap, NULL));
    deadline = t0 + 8000LL * LNV_NS_PER_MS;
    while (!cap.called && lnv_time_now_ns() < deadline) {
        int64_t p0 = lnv_time_now_ns();
        (void)lnv_platform_poll_event(p, &ev);
        LNV_CHECK((lnv_time_now_ns() - p0) < 100LL * LNV_NS_PER_MS);
        lnv_sleep_ns(10LL * LNV_NS_PER_MS);
    }
    t1 = lnv_time_now_ns();
    LNV_CHECK(cap.called && cap.result == LNV_ERR_TIMEOUT);
    LNV_CHECK((t1 - t0) >= 4500LL * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&srv.lost_owner, LNV_ORDER_ACQUIRE), 0u);
    {
        TX11Api api;
        void *chk;
        LNV_REQUIRE(tx11_load_(&api));
        chk = api.open_display(NULL);
        LNV_REQUIRE(chk != NULL);
        LNV_CHECK_EQ_U64(api.get_selection_owner(chk, api.intern_atom(chk, "CLIPBOARD", 0)), srv.win);
        api.close_display(chk);
    }

    tx11_peer_stop_(&srv);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 4: SAVE_TARGETS clipboard flush + bounded destroy handoff ------------------------- */
static void test_x11_clip_flush_save_targets(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    static const char *const types[2] = {"text/plain", "application/x-bin"};
    TX11OfferState ost;
    LnvDataOffer off = lnv_data_offer_default();

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;

    /* A. No CLIPBOARD_MANAGER -> flush returns LNV_ERR_UNSUPPORTED. */
    memset(&ost, 0, sizeof(ost));
    off.types = types;
    off.type_count = 2u;
    off.provide = tx11_offer_provide_;
    off.release = tx11_offer_release_;
    off.user = &ost;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_flush(p), LNV_ERR_UNSUPPORTED);

    /* B. Simulated CLIPBOARD_MANAGER -> SAVE_TARGETS transfers lazy data and returns LNV_OK. */
    {
        TX11PeerServer mgr;
        LNV_REQUIRE(tx11_peer_start_(&mgr, T_PEER_MANAGER_SAVE, NULL, 0u, 0u));
        LNV_CHECK_OK(lnv_platform_clipboard_flush(p));
        LNV_CHECK(lnv_atomic_load_u32(&mgr.save_count, LNV_ORDER_ACQUIRE) >= 1u);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&mgr.saved_ok, LNV_ORDER_ACQUIRE), 1u);
        LNV_CHECK(mgr.saved_text_len == 13u && memcmp(mgr.saved_text, "lazy-x11-text", 13u) == 0);
        LNV_CHECK(mgr.saved_bin_len == 6u && memcmp(mgr.saved_bin, "BIN123", 6u) == 0);
        tx11_peer_stop_(&mgr);
    }

    /* C. Stalled CLIPBOARD_MANAGER on destroy -> bounded <= ~1s handoff, release called once. */
    {
        TX11PeerServer stall;
        int64_t t0, t1;
        LNV_REQUIRE(tx11_peer_start_(&stall, T_PEER_MANAGER_STALL, NULL, 0u, 0u));
        t0 = lnv_time_now_ns();
        lnv_platform_destroy(p);
        t1 = lnv_time_now_ns();
        p = NULL;
        LNV_CHECK((t1 - t0) < 2500LL * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(ost.release_calls, 1u);
        tx11_peer_stop_(&stall);
    }

    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 5: Untrusted peer defenses on X11 clipboard --------------------------------------- */
static void test_x11_clip_untrusted_peers(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11Api api;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));

    /* 1. Vanished requestor window: send SelectionRequest then immediately destroy requestor. */
    {
        void *dpy = api.open_display(NULL);
        TX11Xid root, tmp;
        TX11Atom clip, utf8, prop;
        LNV_REQUIRE(dpy != NULL);
        root = api.root_window(dpy, api.default_screen(dpy));
        clip = api.intern_atom(dpy, "CLIPBOARD", 0);
        utf8 = api.intern_atom(dpy, "UTF8_STRING", 0);
        prop = api.intern_atom(dpy, "LNV_VANISH", 0);
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "still-alive"));
        tmp = api.create_window(dpy, root, -30, -30, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
        api.convert_selection(dpy, clip, utf8, prop, tmp, T_X11_CURRENT_TIME_);
        api.destroy_window(dpy, tmp);
        api.sync(dpy, 0);
        tx11_pump_platform_(p, 40);
        /* Still alive and able to read back our text. */
        {
            LnvStrBuf sb;
            lnv_strbuf_init(&sb, &tr.iface);
            LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &sb));
            LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "still-alive") == 0);
            lnv_strbuf_destroy(&sb);
        }
        api.close_display(dpy);
    }

    /* 2. Bogus INCR claimed size (100 MiB > 64 MiB) -> LNV_ERR_LIMIT_EXCEEDED immediately. */
    {
        TX11PeerServer srv;
        uint8_t *d = NULL;
        size_t sz = 0u;
        LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_BOGUS_INCR_HINT, NULL, 0u, 0u));
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "application/x-peer", &d, &sz), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(d == NULL && sz == 0u);
        tx11_peer_stop_(&srv);
    }

    /* 3. INCR payload exceeding 64 MiB -> rejected with LNV_ERR_LIMIT_EXCEEDED. */
    {
        TX11PeerServer srv;
        uint8_t *d = NULL;
        size_t sz = 0u;
        LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_OVER_64MIB_INCR, NULL, 0u, 0u));
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "application/x-peer", &d, &sz), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(d == NULL && sz == 0u);
        tx11_peer_stop_(&srv);
    }

    /* 4. 1-byte drip peer -> aborted cleanly with LNV_ERR_TIMEOUT well under 5s. */
    {
        TX11PeerServer srv;
        TX11AsyncCap cap;
        LnvEvent ev;
        int64_t t0, deadline;
        LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_DRIP_1BYTE, NULL, 0u, 0u));
        memset(&cap, 0, sizeof(cap));
        t0 = lnv_time_now_ns();
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "application/x-peer", tx11_async_cb_, &cap, NULL));
        deadline = t0 + 4000LL * LNV_NS_PER_MS;
        while (!cap.called && lnv_time_now_ns() < deadline) {
            (void)lnv_platform_wait_event(p, 50LL * LNV_NS_PER_MS, &ev);
        }
        LNV_CHECK(cap.called && cap.result == LNV_ERR_TIMEOUT);
        free(cap.data);
        tx11_peer_stop_(&srv);
    }

    /* 5. Non-ATOM TARGETS property -> handled safely without crash. */
    {
        TX11PeerServer srv;
        LnvStrBuf sb;
        uint32_t cnt = 99u;
        LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_BAD_TARGETS, NULL, 0u, 0u));
        lnv_strbuf_init(&sb, &tr.iface);
        (void)lnv_platform_clipboard_list_formats(p, &sb, &cnt);
        LNV_CHECK_EQ_U64(cnt, 0u);
        lnv_strbuf_destroy(&sb);
        tx11_peer_stop_(&srv);
    }

    tx11_destroy_platform_(&tr, ctx, p);
}

/* ==== XDND v5 incoming drop-in helpers & tests (RFC-0040 §6.3, §9, §10) ====================== */

typedef struct TX11XdndAtoms {
    TX11Atom aware;
    TX11Atom enter;
    TX11Atom position;
    TX11Atom status;
    TX11Atom leave;
    TX11Atom drop;
    TX11Atom finished;
    TX11Atom type_list;
    TX11Atom action_list;
    TX11Atom selection;
    TX11Atom act_copy;
    TX11Atom act_move;
    TX11Atom act_link;
    TX11Atom incr;
    TX11Atom utf8;
    TX11Atom uri_list;
    TX11Atom bin;
} TX11XdndAtoms;

static void tx11_xdnd_atoms_init_(const TX11Api *api, void *dpy, TX11XdndAtoms *a)
{
    a->aware = api->intern_atom(dpy, "XdndAware", 0);
    a->enter = api->intern_atom(dpy, "XdndEnter", 0);
    a->position = api->intern_atom(dpy, "XdndPosition", 0);
    a->status = api->intern_atom(dpy, "XdndStatus", 0);
    a->leave = api->intern_atom(dpy, "XdndLeave", 0);
    a->drop = api->intern_atom(dpy, "XdndDrop", 0);
    a->finished = api->intern_atom(dpy, "XdndFinished", 0);
    a->type_list = api->intern_atom(dpy, "XdndTypeList", 0);
    a->action_list = api->intern_atom(dpy, "XdndActionList", 0);
    a->selection = api->intern_atom(dpy, "XdndSelection", 0);
    a->act_copy = api->intern_atom(dpy, "XdndActionCopy", 0);
    a->act_move = api->intern_atom(dpy, "XdndActionMove", 0);
    a->act_link = api->intern_atom(dpy, "XdndActionLink", 0);
    a->incr = api->intern_atom(dpy, "INCR", 0);
    a->utf8 = api->intern_atom(dpy, "UTF8_STRING", 0);
    a->uri_list = api->intern_atom(dpy, "text/uri-list", 0);
    a->bin = api->intern_atom(dpy, "application/x-peer", 0);
}

static void tx11_send_cm_(const TX11Api *api, void *dpy, TX11Xid dst, TX11Atom msg_type, int fmt,
                          long l0, long l1, long l2, long l3, long l4)
{
    TX11Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type = T_X11_CLIENT_MESSAGE_;
    ev.xclient.display = dpy;
    ev.xclient.window = dst;
    ev.xclient.message_type = msg_type;
    ev.xclient.format = fmt;
    ev.xclient.data.l[0] = l0;
    ev.xclient.data.l[1] = l1;
    ev.xclient.data.l[2] = l2;
    ev.xclient.data.l[3] = l3;
    ev.xclient.data.l[4] = l4;
    api->send_event(dpy, dst, 0, T_X11_NO_EVENT_MASK_, &ev);
    api->flush(dpy);
}

typedef struct TX11DropCap {
    uint32_t over_count;
    uint32_t leave_count;
    uint32_t drop_count;
    uint64_t last_window_id;
    LnvDragAction last_allowed;
    LnvDragAction last_proposed;
    uint32_t last_type_count;
    char last_types[8][64];
    float last_pos_x;
    float last_pos_y;
    void *last_session;
    void *leave_session;
    LnvResult drop_result;
    char drop_type[64];
    uint8_t *drop_data;
    size_t drop_len;
    uint32_t file_count;
    uint32_t file_skipped;
    char file_paths[4][256];
    LnvDragAction reply_action;
    uint32_t reply_type;
} TX11DropCap;

static void tx11_drop_cap_reset_(TX11DropCap *c)
{
    free(c->drop_data);
    memset(c, 0, sizeof(*c));
    c->reply_action = LNV_DRAG_ACTION_COPY;
}

static void tx11_drop_cb_(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    TX11DropCap *c = (TX11DropCap *)user;
    uint32_t i;
    if (in->phase == LNV_DROP_PHASE_OVER) {
        c->over_count++;
        c->last_window_id = in->window_id;
        c->last_allowed = in->allowed;
        c->last_proposed = in->proposed;
        c->last_type_count = in->type_count;
        c->last_pos_x = in->position.x;
        c->last_pos_y = in->position.y;
        c->last_session = in->session;
        for (i = 0u; i < in->type_count && i < 8u; ++i) {
            (void)snprintf(c->last_types[i], sizeof(c->last_types[i]), "%s", in->types[i]);
        }
        out->action = c->reply_action;
        out->type = c->reply_type;
    } else if (in->phase == LNV_DROP_PHASE_LEAVE) {
        c->leave_count++;
        c->leave_session = in->session;
    } else if (in->phase == LNV_DROP_PHASE_DROP) {
        c->drop_count++;
        c->drop_result = in->result;
        c->last_session = in->session;
        (void)snprintf(c->drop_type, sizeof(c->drop_type), "%s", in->type != NULL ? in->type : "");
        free(c->drop_data);
        c->drop_data = NULL;
        c->drop_len = 0u;
        if (in->data != NULL && in->data_size > 0u) {
            c->drop_data = (uint8_t *)malloc(in->data_size);
            if (c->drop_data != NULL) {
                memcpy(c->drop_data, in->data, in->data_size);
                c->drop_len = in->data_size;
            }
        }
        c->file_count = in->file_count;
        c->file_skipped = in->skipped;
        for (i = 0u; i < in->file_count && i < 4u; ++i) {
            (void)snprintf(c->file_paths[i], sizeof(c->file_paths[i]), "%s", in->files[i]);
        }
        out->action = (in->result == LNV_OK) ? c->reply_action : LNV_DRAG_ACTION_NONE;
        out->type = c->reply_type;
    }
}

static bool tx11_wait_xdnd_cm_(const TX11Api *api, void *peer_dpy, LnvPlatform *p,
                               TX11Atom want_msg, int timeout_ms, long out_l[5])
{
    int64_t deadline = lnv_time_now_ns() + (int64_t)timeout_ms * LNV_NS_PER_MS;
    LnvEvent ev;
    while (lnv_time_now_ns() < deadline) {
        while (lnv_platform_poll_event(p, &ev)) {}
        while (api->pending(peer_dpy) > 0) {
            TX11Event xev;
            api->next_event(peer_dpy, &xev);
            if (xev.type == T_X11_CLIENT_MESSAGE_ && xev.xclient.message_type == want_msg) {
                int i;
                for (i = 0; i < 5; ++i) out_l[i] = xev.xclient.data.l[i];
                return true;
            }
        }
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    return false;
}

typedef enum TX11DropServeMode {
    T_DROP_SERVE_SINGLE = 0,
    T_DROP_SERVE_INCR = 1,
    T_DROP_SERVE_BOGUS_HINT = 2,
    T_DROP_SERVE_OVER_64MIB = 3,
    T_DROP_SERVE_DRIP_1BYTE = 4
} TX11DropServeMode;

typedef struct TX11DropServeCfg {
    TX11DropServeMode mode;
    const uint8_t *payload;
    size_t payload_len;
    size_t incr_chunk;
    bool send_spurious_leave;
    LnvPlatformWindow *destroy_win_mid_incr;
    bool got_finished;
    bool finished_accepted;
    TX11Atom finished_action;
    int64_t max_poll_ns;
} TX11DropServeCfg;

static void tx11_xdnd_run_drop_(const TX11Api *api, void *peer_dpy, TX11Xid peer_win,
                                LnvPlatform *p, TX11Xid target_win, const TX11XdndAtoms *a,
                                TX11DropServeCfg *cfg)
{
    int64_t deadline = lnv_time_now_ns() + 6000LL * LNV_NS_PER_MS;
    bool incr_active = false;
    TX11Xid incr_req = 0ul;
    TX11Atom incr_prop = 0ul, incr_target = 0ul;
    size_t incr_off = 0u;
    size_t chunks_sent = 0u;
    uint8_t *big_chunk = NULL;
    LnvEvent ev;

    cfg->got_finished = false;
    cfg->finished_accepted = false;
    cfg->finished_action = 0ul;
    cfg->max_poll_ns = 0;

    if (cfg->mode == T_DROP_SERVE_OVER_64MIB) {
        big_chunk = (uint8_t *)malloc(1024u * 1024u);
        if (big_chunk != NULL) memset(big_chunk, 0x5Au, 1024u * 1024u);
    }

    api->set_selection_owner(peer_dpy, a->selection, peer_win, T_X11_CURRENT_TIME_);
    api->sync(peer_dpy, 0);
    tx11_send_cm_(api, peer_dpy, target_win, a->drop, 32, (long)peer_win, 0L, 0L, 0L, 0L);

    while (!cfg->got_finished && lnv_time_now_ns() < deadline) {
        int64_t p0 = lnv_time_now_ns();
        while (lnv_platform_poll_event(p, &ev)) {}
        {
            int64_t dt = lnv_time_now_ns() - p0;
            if (dt > cfg->max_poll_ns) cfg->max_poll_ns = dt;
        }
        while (api->pending(peer_dpy) > 0) {
            TX11Event xev;
            api->next_event(peer_dpy, &xev);
            if (xev.type == T_X11_SELECTION_REQUEST_ && xev.xselectionrequest.selection == a->selection) {
                TX11SelectionRequestEvent *req = &xev.xselectionrequest;
                TX11Atom prop = req->property != 0ul ? req->property : req->target;
                TX11Event rep;
                memset(&rep, 0, sizeof(rep));
                rep.xselection.type = T_X11_SELECTION_NOTIFY_;
                rep.xselection.requestor = req->requestor;
                rep.xselection.selection = req->selection;
                rep.xselection.target = req->target;
                rep.xselection.property = prop;
                rep.xselection.time = req->time;

                if (cfg->mode == T_DROP_SERVE_SINGLE) {
                    api->change_property(peer_dpy, req->requestor, prop, req->target, 8, T_X11_PROP_REPLACE_,
                                         cfg->payload, (int)cfg->payload_len);
                } else {
                    unsigned long hint = (unsigned long)cfg->payload_len;
                    if (cfg->mode == T_DROP_SERVE_BOGUS_HINT) hint = 100ul * 1024ul * 1024ul;
                    else if (cfg->mode == T_DROP_SERVE_OVER_64MIB) hint = 1024ul;
                    else if (cfg->mode == T_DROP_SERVE_DRIP_1BYTE) hint = 2048ul;
                    api->select_input(peer_dpy, req->requestor, T_X11_PROP_CHANGE_MASK_);
                    api->change_property(peer_dpy, req->requestor, prop, a->incr, 32, T_X11_PROP_REPLACE_,
                                         (const unsigned char *)&hint, 1);
                    incr_active = true;
                    incr_req = req->requestor;
                    incr_prop = prop;
                    incr_target = req->target;
                    incr_off = 0u;
                    chunks_sent = 0u;
                }
                api->send_event(peer_dpy, req->requestor, 0, T_X11_NO_EVENT_MASK_, &rep);
                api->flush(peer_dpy);
                if (cfg->send_spurious_leave) {
                    /* GNOME/XWayland may send XdndLeave right after XdndDrop while INCR runs. */
                    tx11_send_cm_(api, peer_dpy, target_win, a->leave, 32, (long)peer_win, 0L, 0L, 0L, 0L);
                }
            } else if (incr_active && xev.type == T_X11_PROPERTY_NOTIFY_ &&
                       xev.xproperty.window == incr_req && xev.xproperty.atom == incr_prop &&
                       xev.xproperty.state == T_X11_PROP_DELETE_) {
                if (cfg->mode == T_DROP_SERVE_INCR) {
                    size_t rem = cfg->payload_len - incr_off;
                    if (cfg->destroy_win_mid_incr != NULL && chunks_sent == 1u) {
                        lnv_platform_window_destroy(cfg->destroy_win_mid_incr);
                        cfg->destroy_win_mid_incr = NULL;
                        incr_active = false;
                    } else if (rem == 0u) {
                        static const unsigned char empty = 0u;
                        api->change_property(peer_dpy, incr_req, incr_prop, incr_target, 8, T_X11_PROP_REPLACE_, &empty, 0);
                        incr_active = false;
                    } else {
                        size_t step = cfg->incr_chunk > 0u ? cfg->incr_chunk : 65536u;
                        if (step > rem) step = rem;
                        api->change_property(peer_dpy, incr_req, incr_prop, incr_target, 8, T_X11_PROP_REPLACE_,
                                             cfg->payload + incr_off, (int)step);
                        incr_off += step;
                        chunks_sent++;
                    }
                } else if (cfg->mode == T_DROP_SERVE_OVER_64MIB && big_chunk != NULL) {
                    api->change_property(peer_dpy, incr_req, incr_prop, incr_target, 8, T_X11_PROP_REPLACE_,
                                         big_chunk, 1024 * 1024);
                    chunks_sent++;
                    if (chunks_sent > 70u) incr_active = false;
                } else if (cfg->mode == T_DROP_SERVE_DRIP_1BYTE) {
                    static const uint8_t one = 'x';
                    api->change_property(peer_dpy, incr_req, incr_prop, incr_target, 8, T_X11_PROP_REPLACE_, &one, 1);
                    chunks_sent++;
                    if (chunks_sent > 300u) incr_active = false;
                }
                api->flush(peer_dpy);
            } else if (xev.type == T_X11_CLIENT_MESSAGE_ && xev.xclient.message_type == a->finished) {
                cfg->got_finished = true;
                cfg->finished_accepted = (xev.xclient.data.l[1] & 1L) != 0L;
                cfg->finished_action = (TX11Atom)xev.xclient.data.l[2];
            }
        }
        lnv_sleep_ns(1LL * LNV_NS_PER_MS);
    }
    free(big_chunk);
}

/* ---- Test 6: XDND basic OVER/LEAVE/DROP, single-shot + INCR, DIP coords, spurious Leave ----- */
static void test_x11_drop_basic_and_incr(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TX11Api api;
    TX11XdndAtoms a;
    void *peer_dpy;
    TX11Xid root, peer_win, target_win;
    TX11DropCap cap;
    int rx = 0, ry = 0;
    TX11Xid child = 0ul;
    long status_l[5];

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    wd.title = "x11-drop-basic";
    wd.width = 240;
    wd.height = 180;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_REQUIRE(w->surface.kind == LNV_NATIVE_SURFACE_XLIB);
    target_win = (TX11Xid)w->surface.window_id;
    tx11_pump_platform_(p, 30);

    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    tx11_xdnd_atoms_init_(&api, peer_dpy, &a);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);

    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
    tx11_pump_platform_(p, 20);
    LNV_REQUIRE(api.translate_coords(peer_dpy, target_win, root, 50, 40, &rx, &ry, &child) != 0);

    /* A. Enter + Position + Leave (verifies OVER, XdndStatus, DIP coords, LEAVE). */
    tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32,
                  (long)peer_win, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
    tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                  (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                  0L, (long)a.act_copy);
    LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
    LNV_CHECK((status_l[1] & 1L) != 0L);
    LNV_CHECK_EQ_U64((TX11Atom)status_l[4], a.act_copy);
    LNV_CHECK_EQ_U64(cap.over_count, 1u);
    LNV_CHECK(cap.last_type_count == 1u && strcmp(cap.last_types[0], "text/plain") == 0);
    LNV_CHECK(fabsf(cap.last_pos_x - (50.0f / (w->scale > 0.0f ? w->scale : 1.0f))) <= 2.0f);
    LNV_CHECK(fabsf(cap.last_pos_y - (40.0f / (w->scale > 0.0f ? w->scale : 1.0f))) <= 2.0f);

    tx11_send_cm_(&api, peer_dpy, target_win, a.leave, 32, (long)peer_win, 0L, 0L, 0L, 0L);
    tx11_pump_platform_(p, 40);
    LNV_CHECK_EQ_U64(cap.leave_count, 1u);

    /* B. Single-shot UTF-8 text drop. */
    {
        static const char txt[] = "xdnd-hello-\xE4\xB8\xAD\xE6\x96\x87";
        TX11DropServeCfg sc;
        tx11_drop_cap_reset_(&cap);
        memset(&sc, 0, sizeof(sc));
        sc.mode = T_DROP_SERVE_SINGLE;
        sc.payload = (const uint8_t *)txt;
        sc.payload_len = sizeof(txt) - 1u;

        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32,
                      (long)peer_win, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, target_win, &a, &sc);

        LNV_CHECK(sc.got_finished && sc.finished_accepted && sc.finished_action == a.act_copy);
        LNV_CHECK_EQ_U64(cap.over_count, 2u); /* OVER + pre-DROP re-ask OVER */
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_len == sizeof(txt) - 1u && cap.drop_data != NULL &&
                  memcmp(cap.drop_data, txt, cap.drop_len) == 0);
    }

    /* C. Multi-chunk 400 KiB INCR drop + spurious GNOME XdndLeave during INCR + non-blocking poll. */
    {
        const size_t big_len = 400u * 1024u;
        uint8_t *big = (uint8_t *)malloc(big_len);
        TX11DropServeCfg sc;
        size_t i;
        LNV_REQUIRE(big != NULL);
        for (i = 0u; i < big_len; ++i) big[i] = (uint8_t)((i * 73u + 11u) & 0xFFu);

        tx11_drop_cap_reset_(&cap);
        memset(&sc, 0, sizeof(sc));
        sc.mode = T_DROP_SERVE_INCR;
        sc.payload = big;
        sc.payload_len = big_len;
        sc.incr_chunk = 65536u;
        sc.send_spurious_leave = true;

        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32,
                      (long)peer_win, (long)(5ul << 24), (long)a.bin, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, target_win, &a, &sc);

        LNV_CHECK(sc.got_finished && sc.finished_accepted && sc.finished_action == a.act_copy);
        LNV_CHECK_EQ_U64(cap.leave_count, 0u); /* spurious XdndLeave during INCR ignored */
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_len == big_len && cap.drop_data != NULL && memcmp(cap.drop_data, big, big_len) == 0);
        LNV_CHECK(sc.max_poll_ns < 200LL * LNV_NS_PER_MS);
        free(big);
    }

    tx11_drop_cap_reset_(&cap);
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 7: External file MOVE strip, own-drag session, window close, legacy DROP ---------- */
static void test_x11_drop_files_and_legacy(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL, *w2 = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TX11Api api;
    TX11XdndAtoms a;
    void *peer_dpy;
    TX11Xid root, peer_win, target_win;
    TX11DropCap cap;
    int rx = 0, ry = 0;
    TX11Xid child = 0ul;
    long status_l[5];

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    wd.title = "x11-drop-files";
    wd.width = 240;
    wd.height = 180;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    target_win = (TX11Xid)w->surface.window_id;
    tx11_pump_platform_(p, 30);

    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    tx11_xdnd_atoms_init_(&api, peer_dpy, &a);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    LNV_REQUIRE(api.translate_coords(peer_dpy, target_win, root, 40, 40, &rx, &ry, &child) != 0);

    /* A. External file drop: source advertises COPY|MOVE|LINK -> MOVE stripped (RFC-0040 §6.3),
     * local paths decoded, remote-host URI skipped. */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
    {
        unsigned long acts[3];
        static const char uris[] =
            "file:///tmp/a%20file.txt\r\n"
            "file://remote-host.example/share/x.txt\r\n"
            "file:///tmp/b.txt\r\n";
        TX11DropServeCfg sc;
        acts[0] = (unsigned long)a.act_copy;
        acts[1] = (unsigned long)a.act_move;
        acts[2] = (unsigned long)a.act_link;
        api.change_property(peer_dpy, peer_win, a.action_list, T_X11_XA_ATOM_, 32, T_X11_PROP_REPLACE_,
                            (const unsigned char *)acts, 3);
        api.flush(peer_dpy);

        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32,
                      (long)peer_win, (long)(5ul << 24), (long)a.uri_list, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_move);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        LNV_CHECK((cap.last_allowed & LNV_DRAG_ACTION_MOVE) == 0u);
        LNV_CHECK((cap.last_allowed & LNV_DRAG_ACTION_COPY) != 0u);
        LNV_CHECK((cap.last_allowed & LNV_DRAG_ACTION_LINK) != 0u);

        memset(&sc, 0, sizeof(sc));
        sc.mode = T_DROP_SERVE_SINGLE;
        sc.payload = (const uint8_t *)uris;
        sc.payload_len = sizeof(uris) - 1u;
        tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, target_win, &a, &sc);
        LNV_CHECK(sc.got_finished && sc.finished_accepted && sc.finished_action == a.act_copy);
        LNV_CHECK_EQ_U64(cap.file_count, 2u);
        LNV_CHECK_EQ_U64(cap.file_skipped, 1u);
        LNV_CHECK(strcmp(cap.file_paths[0], "/tmp/a file.txt") == 0);
        LNV_CHECK(strcmp(cap.file_paths[1], "/tmp/b.txt") == 0);
        api.delete_property(peer_dpy, peer_win, a.action_list);
    }

    /* B. Own-drag session recognition & own MOVE allowed even when wire only carries COPY. */
    {
        int session_tok = 42;
        LnvDragDesc dd = lnv_drag_desc_default();
        uint64_t did = 0ull;
        TX11Xid own_win;
        dd.allowed_actions = LNV_DRAG_ACTION_COPY;
        dd.text_utf8 = "own-drag-text";
        /* Outgoing X11 start_drag does not yet accept desc->session directly (RFC-0040); attach the
         * session pointer to the live payload to exercise drop_in_x11's own-drag fast path. */
        LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK && did != 0ull);
        LNV_REQUIRE(p->active_drag_payload != NULL);
        p->active_drag_payload->session = &session_tok;
        own_win = (TX11Xid)lnv_sdl_x11_drag_owner_win_(p);
        LNV_REQUIRE(own_win != 0ul);
        tx11_drop_cap_reset_(&cap);
        cap.reply_action = LNV_DRAG_ACTION_MOVE;
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32,
                      (long)own_win, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)own_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        tx11_pump_platform_(p, 40);
        LNV_CHECK(cap.last_session == (void *)&session_tok);
        tx11_send_cm_(&api, peer_dpy, target_win, a.drop, 32, (long)own_win, 0L, 0L, 0L, 0L);
        tx11_pump_platform_(p, 40);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK(cap.last_session == (void *)&session_tok);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(p->own_drag_moves);
        p->active_drag_payload->session = NULL;
        (void)lnv_platform_cancel_drag(p, did);
        tx11_pump_platform_(p, 40);
    }

    /* C. Window closed mid-drag & mid-INCR -> NO LEAVE, XdndFinished(accepted=0) on mid-fetch close. */
    {
        LnvPlatformWindowDesc wd2 = lnv_platform_window_desc_default();
        TX11Xid tw2;
        uint8_t buf[131072];
        TX11DropServeCfg sc;
        wd2.title = "x11-drop-close";
        wd2.width = 200;
        wd2.height = 150;
        LNV_REQUIRE(lnv_platform_window_create(p, &wd2, &w2) == LNV_OK);
        tw2 = (TX11Xid)w2->surface.window_id;
        tx11_pump_platform_(p, 20);
        LNV_REQUIRE(api.translate_coords(peer_dpy, tw2, root, 30, 30, &rx, &ry, &child) != 0);

        memset(buf, 'M', sizeof(buf));
        tx11_drop_cap_reset_(&cap);
        memset(&sc, 0, sizeof(sc));
        sc.mode = T_DROP_SERVE_INCR;
        sc.payload = buf;
        sc.payload_len = sizeof(buf);
        sc.incr_chunk = 32768u;
        sc.destroy_win_mid_incr = w2;

        tx11_send_cm_(&api, peer_dpy, tw2, a.enter, 32, (long)peer_win, (long)(5ul << 24), (long)a.bin, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, tw2, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, tw2, &a, &sc);
        LNV_CHECK(sc.got_finished && !sc.finished_accepted);
        LNV_CHECK_EQ_U64(cap.leave_count, 0u);
        LNV_CHECK_EQ_U64(cap.drop_count, 0u);
        w2 = NULL;
    }

    /* D. Unsetting drop handler restores legacy SDL LNV_EVENT_DROP_TEXT delivery. */
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    {
        static const char legacy_txt[] = "legacy-drop-text";
        int wcnt = 0;
        SDL_Window **wins = SDL_GetWindows(&wcnt);
        SDL_WindowID sid = (wins != NULL && wcnt > 0) ? SDL_GetWindowID(wins[0]) : 0;
        SDL_Event se;
        LnvEvent ev;
        bool saw_legacy = false;
        int64_t deadline = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
        SDL_free(wins);
        LNV_REQUIRE(sid != 0);
        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_DROP_TEXT;
        se.drop.windowID = sid;
        se.drop.data = legacy_txt;
        /* SDL_EVENT_DROP_TEXT is re-enabled once the drop handler is cleared. */
        LNV_CHECK(SDL_EventEnabled(SDL_EVENT_DROP_TEXT));
        LNV_CHECK(SDL_EventEnabled(SDL_EVENT_DROP_FILE));
        (void)SDL_PushEvent(&se);
        while (!saw_legacy && lnv_time_now_ns() < deadline) {
            if (lnv_platform_poll_event(p, &ev) && ev.type == LNV_EVENT_DROP_TEXT) {
                LNV_CHECK(strcmp(ev.u.drop.text, legacy_txt) == 0);
                saw_legacy = true;
            }
            lnv_sleep_ns(2LL * LNV_NS_PER_MS);
        }
        LNV_CHECK(saw_legacy);
    }

    tx11_drop_cap_reset_(&cap);
    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 8: All 7 untrusted-peer XDND defenses via second X11 connection ------------------- */
static void test_x11_drop_untrusted_peers(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TX11Api api;
    TX11XdndAtoms a;
    void *peer_dpy;
    TX11Xid root, peer_win, target_win;
    TX11DropCap cap;
    int rx = 0, ry = 0;
    TX11Xid child = 0ul;
    long status_l[5];

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    wd.title = "x11-drop-untrusted";
    wd.width = 240;
    wd.height = 180;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    target_win = (TX11Xid)w->surface.window_id;
    tx11_pump_platform_(p, 30);

    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    tx11_xdnd_atoms_init_(&api, peer_dpy, &a);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    LNV_REQUIRE(api.translate_coords(peer_dpy, target_win, root, 45, 45, &rx, &ry, &child) != 0);

    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));

    /* 1. Vanished peer window: send XdndEnter (with TypeList flag) + XdndPosition then destroy source. */
    {
        TX11Xid doom = api.create_window(peer_dpy, root, -50, -50, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)doom, (long)((5ul << 24) | 1ul), 0L, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)doom, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        api.destroy_window(peer_dpy, doom);
        api.sync(peer_dpy, 0);
        tx11_pump_platform_(p, 40);
        /* Process survived BadWindow without aborting. */
        tx11_send_cm_(&api, peer_dpy, target_win, a.leave, 32, (long)doom, 0L, 0L, 0L, 0L);
        tx11_pump_platform_(p, 20);
    }

    /* 2. Overlong XdndTypeList (300 distinct MIME atoms) -> capped at LNV_TRANSFER_MAX_TYPES (64). */
    {
        unsigned long many[300];
        int i;
        for (i = 0; i < 300; ++i) {
            char name[48];
            (void)snprintf(name, sizeof(name), "application/x-lnv-t%03d", i);
            many[i] = (unsigned long)api.intern_atom(peer_dpy, name, 0);
        }
        api.change_property(peer_dpy, peer_win, a.type_list, T_X11_XA_ATOM_, 32, T_X11_PROP_REPLACE_,
                            (const unsigned char *)many, 300);
        api.flush(peer_dpy);
        tx11_drop_cap_reset_(&cap);
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)((5ul << 24) | 1ul), 0L, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        LNV_CHECK_EQ_U64(cap.last_type_count, (uint32_t)LNV_TRANSFER_MAX_TYPES);
        tx11_send_cm_(&api, peer_dpy, target_win, a.leave, 32, (long)peer_win, 0L, 0L, 0L, 0L);
        tx11_pump_platform_(p, 30);
    }

    /* 3. Non-ATOM XdndTypeList (XA_STRING instead of XA_ATOM) -> ignored cleanly, rejected status. */
    {
        static const char bad[] = "text/plain";
        api.change_property(peer_dpy, peer_win, a.type_list, T_X11_XA_STRING_, 8, T_X11_PROP_REPLACE_,
                            (const unsigned char *)bad, (int)(sizeof(bad) - 1u));
        api.flush(peer_dpy);
        tx11_drop_cap_reset_(&cap);
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)((5ul << 24) | 1ul), 0L, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        LNV_CHECK((status_l[1] & 1L) == 0L); /* rejected because no valid ATOM types */
        LNV_CHECK_EQ_U64(cap.over_count, 0u);
        tx11_send_cm_(&api, peer_dpy, target_win, a.leave, 32, (long)peer_win, 0L, 0L, 0L, 0L);
        tx11_pump_platform_(p, 30);
        api.delete_property(peer_dpy, peer_win, a.type_list);
    }

    /* 4. Forged ClientMessages: wrong format=8, bad version=1, source=0, spoofed source on Position/Drop. */
    {
        tx11_drop_cap_reset_(&cap);
        /* Wrong format=8 */
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 8, (long)peer_win, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
        /* Bad XDND version=1 (< 3) */
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)(1ul << 24), (long)a.utf8, 0L, 0L);
        /* Zero source window */
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, 0L, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        tx11_pump_platform_(p, 40);
        LNV_CHECK_EQ_U64(cap.over_count, 0u);

        /* Valid Enter followed by spoofed-source Position & Drop -> spoofed messages ignored. */
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)(peer_win ^ 0x1234ul), 0L,
                      (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry), 0L, (long)a.act_copy);
        tx11_send_cm_(&api, peer_dpy, target_win, a.drop, 32, (long)(peer_win ^ 0x1234ul), 0L, 0L, 0L, 0L);
        tx11_pump_platform_(p, 40);
        LNV_CHECK_EQ_U64(cap.over_count, 0u);
        LNV_CHECK_EQ_U64(cap.drop_count, 0u);
        tx11_send_cm_(&api, peer_dpy, target_win, a.leave, 32, (long)peer_win, 0L, 0L, 0L, 0L);
        tx11_pump_platform_(p, 20);
    }

    /* 5. Bogus INCR claimed size (100 MiB > 64 MiB) -> DROP gets LNV_ERR_LIMIT_EXCEEDED. */
    {
        TX11DropServeCfg sc;
        tx11_drop_cap_reset_(&cap);
        memset(&sc, 0, sizeof(sc));
        sc.mode = T_DROP_SERVE_BOGUS_HINT;
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)(5ul << 24), (long)a.bin, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, target_win, &a, &sc);
        LNV_CHECK(sc.got_finished && !sc.finished_accepted);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_ERR_LIMIT_EXCEEDED);
    }

    /* 6. INCR payload exceeding 64 MiB -> DROP gets LNV_ERR_LIMIT_EXCEEDED, no truncation. */
    {
        TX11DropServeCfg sc;
        tx11_drop_cap_reset_(&cap);
        memset(&sc, 0, sizeof(sc));
        sc.mode = T_DROP_SERVE_OVER_64MIB;
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)(5ul << 24), (long)a.bin, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, target_win, &a, &sc);
        LNV_CHECK(sc.got_finished && !sc.finished_accepted);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(cap.drop_len, 0u);
    }

    /* 7. 1-byte-at-a-time INCR drip -> aborted cleanly with LNV_ERR_TIMEOUT, no hang. */
    {
        TX11DropServeCfg sc;
        tx11_drop_cap_reset_(&cap);
        memset(&sc, 0, sizeof(sc));
        sc.mode = T_DROP_SERVE_DRIP_1BYTE;
        tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)(5ul << 24), (long)a.bin, 0L, 0L);
        tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32,
                      (long)peer_win, 0L, (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry),
                      0L, (long)a.act_copy);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
        tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, target_win, &a, &sc);
        LNV_CHECK(sc.got_finished && !sc.finished_accepted);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_ERR_TIMEOUT);
    }

    tx11_drop_cap_reset_(&cap);
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 9: a SelectionClear that is older than what we have just copied ------------------- */

/* Puts a SelectionClear for our own CLIPBOARD window into the queue, as it waits there when somebody else has owned the
 * clipboard for a moment since we last asked for events. */
static void tx11_send_old_clear_(const TX11Api *api, void *dpy, TX11Atom clip, TX11Xid our_win)
{
    TX11Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.xselectionclear.type = T_X11_SELECTION_CLEAR_;
    ev.xselectionclear.display = dpy;
    ev.xselectionclear.window = our_win;
    ev.xselectionclear.selection = clip;
    api->send_event(dpy, our_win, 0, T_X11_NO_EVENT_MASK_, &ev);
    api->sync(dpy, 0);
}

static void tx11_check_peer_reads_(const TX11Api *api, void *peer_dpy, TX11Xid peer_win, LnvPlatform *p, const char *want)
{
    uint8_t *got = NULL;
    size_t gl = 0u;
    TX11Atom a_utf8 = api->intern_atom(peer_dpy, "UTF8_STRING", 0);
    LNV_CHECK(tx11_peer_request_clip_(api, peer_dpy, peer_win, p, a_utf8, &got, &gl, NULL, NULL));
    LNV_CHECK_EQ_U64(gl, strlen(want));
    LNV_CHECK(got != NULL && gl == strlen(want) && memcmp(got, want, gl) == 0);
    free(got);
}

static void test_x11_clip_old_clear(void)
{
    static const char *const types[1] = {"text/plain"};
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11Api api;
    void *peer_dpy;
    TX11Xid peer_win, root, our_win;
    TX11Atom a_clip;
    TX11OfferState first, second;
    LnvDataOffer off = lnv_data_offer_default();

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    api.select_input(peer_dpy, peer_win, T_X11_PROP_CHANGE_MASK_);
    a_clip = api.intern_atom(peer_dpy, "CLIPBOARD", 0);

    /* A. Our own clear() tells us later that we have lost the clipboard: what was copied since then stays. */
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "one"));
    LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "two"));
    tx11_pump_platform_(p, 60);
    tx11_check_peer_reads_(&api, peer_dpy, peer_win, p, "two");

    /* B. Another program copies, and we copy again before we have asked for events. */
    api.set_selection_owner(peer_dpy, a_clip, peer_win, T_X11_CURRENT_TIME_);
    api.sync(peer_dpy, 0);
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "three"));
    tx11_pump_platform_(p, 60);
    tx11_check_peer_reads_(&api, peer_dpy, peer_win, p, "three");

    /* C. The same with content that is made when it is pasted: only the one that was replaced is released. */
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    off.types = types;
    off.type_count = 1u;
    off.provide = tx11_offer_provide_;
    off.release = tx11_offer_release_;
    off.user = &first;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
    api.set_selection_owner(peer_dpy, a_clip, peer_win, T_X11_CURRENT_TIME_);
    api.sync(peer_dpy, 0);
    off.user = &second;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
    tx11_pump_platform_(p, 60);
    LNV_CHECK_EQ_U64(first.release_calls, 1u);
    LNV_CHECK_EQ_U64(second.release_calls, 0u);
    tx11_check_peer_reads_(&api, peer_dpy, peer_win, p, "lazy-x11-text");

    /* D. Anybody may send such an event: it takes nothing away while we own the clipboard. */
    our_win = api.get_selection_owner(peer_dpy, a_clip);
    LNV_REQUIRE(our_win != 0ul && our_win != peer_win);
    tx11_send_old_clear_(&api, peer_dpy, a_clip, our_win);
    tx11_pump_platform_(p, 60);
    LNV_CHECK_EQ_U64(second.release_calls, 0u);
    tx11_check_peer_reads_(&api, peer_dpy, peer_win, p, "lazy-x11-text");

    /* E. A real one still does. */
    api.set_selection_owner(peer_dpy, a_clip, peer_win, T_X11_CURRENT_TIME_);
    api.sync(peer_dpy, 0);
    tx11_pump_platform_(p, 60);
    LNV_CHECK_EQ_U64(second.release_calls, 1u);

    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 10: each change of the clipboard is told once, also when we make it ourselves ------ */
static uint32_t tx11_count_clip_changed_(LnvPlatform *p, int ms)
{
    LnvEvent ev;
    uint32_t n = 0u;
    int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_CLIPBOARD_CHANGED) ++n;
        }
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    return n;
}

static void test_x11_clip_changed_event(void)
{
    static const char *const types[1] = {"text/plain"};
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11PeerServer srv;
    TX11OfferState ost;
    LnvDataOffer off = lnv_data_offer_default();

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    (void)tx11_count_clip_changed_(p, 60);

    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "told once"));
    LNV_CHECK_EQ_U64(tx11_count_clip_changed_(p, 120), 1u);

    memset(&ost, 0, sizeof(ost));
    off.types = types;
    off.type_count = 1u;
    off.provide = tx11_offer_provide_;
    off.release = tx11_offer_release_;
    off.user = &ost;
    LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
    LNV_CHECK_EQ_U64(tx11_count_clip_changed_(p, 120), 1u);
    LNV_CHECK_EQ_U64(ost.provide_calls, 0u);    /* to tell it nobody asks for the content */

    LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    LNV_CHECK_EQ_U64(tx11_count_clip_changed_(p, 120), 1u);
    LNV_CHECK_EQ_U64(ost.release_calls, 1u);

    LNV_REQUIRE(tx11_peer_start_(&srv, T_PEER_NORMAL, NULL, 0u, 0u));
    LNV_CHECK_EQ_U64(tx11_count_clip_changed_(p, 200), 1u);
    LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-peer"));
    tx11_peer_stop_(&srv);

    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 11: answers that come too late, or that belong to another question ----------------- */
typedef struct TX11Manual {          /* the owner of a selection that answers only when the test says so */
    TX11Api api;
    void *dpy;
    TX11Xid win;
    TX11Atom selection, a_targets, a_utf8, a_custom, a_incr, a_sdl;
    TX11SelectionRequestEvent req[16];
    uint32_t count;
} TX11Manual;

static bool tx11_manual_start_(TX11Manual *m, const char *selection)
{
    TX11Xid root;
    memset(m, 0, sizeof(*m));
    if (!tx11_load_(&m->api)) return false;
    m->dpy = m->api.open_display(NULL);
    if (m->dpy == NULL) return false;
    root = m->api.root_window(m->dpy, m->api.default_screen(m->dpy));
    m->win = m->api.create_window(m->dpy, root, -50, -50, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    m->selection = m->api.intern_atom(m->dpy, selection, 0);
    m->a_targets = m->api.intern_atom(m->dpy, "TARGETS", 0);
    m->a_utf8 = m->api.intern_atom(m->dpy, "UTF8_STRING", 0);
    m->a_custom = m->api.intern_atom(m->dpy, "application/x-peer", 0);
    m->a_incr = m->api.intern_atom(m->dpy, "INCR", 0);
    m->a_sdl = m->api.intern_atom(m->dpy, "SDL_FORMATS", 0);
    m->api.set_selection_owner(m->dpy, m->selection, m->win, T_X11_CURRENT_TIME_);
    m->api.sync(m->dpy, 0);
    return true;
}

static void tx11_manual_stop_(TX11Manual *m)
{
    m->api.destroy_window(m->dpy, m->win);
    m->api.close_display(m->dpy);
}

/* Waits for the next question for `target`. SDL asks for TARGETS, too, after each change: that is left without an answer. */
static const TX11SelectionRequestEvent *tx11_manual_wait_(TX11Manual *m, LnvPlatform *p, TX11Atom target)
{
    int64_t deadline = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
    LnvEvent ev;
    while (lnv_time_now_ns() < deadline) {
        while (lnv_platform_poll_event(p, &ev)) {}
        while (m->api.pending(m->dpy) > 0) {
            TX11Event xev;
            m->api.next_event(m->dpy, &xev);
            if (xev.type == T_X11_SELECTION_REQUEST_ && xev.xselectionrequest.target == target &&
                xev.xselectionrequest.property != m->a_sdl && m->count < 16u) {
                m->req[m->count] = xev.xselectionrequest;
                return &m->req[m->count++];
            }
        }
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    return NULL;
}

/* `bytes` NULL: refused. */
static void tx11_manual_answer_(TX11Manual *m, const TX11SelectionRequestEvent *r, TX11Atom type, int fmt,
                                const void *bytes, int items)
{
    TX11Event rep;
    if (bytes != NULL) {
        m->api.change_property(m->dpy, r->requestor, r->property, type, fmt, T_X11_PROP_REPLACE_,
                               (const unsigned char *)bytes, items);
    }
    memset(&rep, 0, sizeof(rep));
    rep.xselection.type = T_X11_SELECTION_NOTIFY_;
    rep.xselection.display = m->dpy;
    rep.xselection.requestor = r->requestor;
    rep.xselection.selection = r->selection;
    rep.xselection.target = r->target;
    rep.xselection.property = bytes != NULL ? r->property : 0ul;
    rep.xselection.time = r->time;
    m->api.send_event(m->dpy, r->requestor, 0, T_X11_NO_EVENT_MASK_, &rep);
    m->api.sync(m->dpy, 0);
}

static void tx11_manual_answer_targets_(TX11Manual *m, const TX11SelectionRequestEvent *r)
{
    TX11Atom list[3];
    list[0] = m->a_targets;
    list[1] = m->a_utf8;
    list[2] = m->a_custom;
    tx11_manual_answer_(m, r, T_X11_XA_ATOM_, 32, list, 3);
}

static void tx11_wait_called_(LnvPlatform *p, const TX11AsyncCap *cap, int ms)
{
    int64_t deadline = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    LnvEvent ev;
    while (!cap->called && lnv_time_now_ns() < deadline) (void)lnv_platform_wait_event(p, 10LL * LNV_NS_PER_MS, &ev);
}

/* One read that is given up before the list of types comes (`*late`), and after it another one that waits for its content
 * (`*now`). */
static bool tx11_late_(TX11Manual *m, LnvPlatform *p, TX11AsyncCap *cap, const TX11SelectionRequestEvent **late,
                       const TX11SelectionRequestEvent **now)
{
    uint64_t rid = 0u;
    *now = NULL;
    memset(cap, 0, sizeof(*cap));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/plain", tx11_async_cb_, cap, &rid));
    *late = tx11_manual_wait_(m, p, m->a_targets);
    if (*late == NULL) return false;
    LNV_CHECK_OK(lnv_platform_clipboard_cancel_read(p, rid));
    tx11_wait_called_(p, cap, 500);
    LNV_CHECK(cap->called && cap->result == LNV_ERR_CANCELLED);
    free(cap->data);
    memset(cap, 0, sizeof(*cap));
    LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "application/x-peer", tx11_async_cb_, cap, NULL));
    *now = tx11_manual_wait_(m, p, m->a_targets);
    if (*now == NULL) return false;
    tx11_manual_answer_targets_(m, *now);
    *now = tx11_manual_wait_(m, p, m->a_custom);
    return *now != NULL;
}

static void tx11_check_got_(LnvPlatform *p, TX11AsyncCap *cap, const char *want)
{
    tx11_wait_called_(p, cap, 1000);
    LNV_CHECK(cap->called && cap->result == LNV_OK);
    LNV_CHECK_EQ_U64(cap->size, strlen(want));
    LNV_CHECK(cap->data != NULL && cap->size == strlen(want) && memcmp(cap->data, want, cap->size) == 0);
    free(cap->data);
    cap->data = NULL;
}

static void test_x11_clip_late_answers(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11Manual m;
    TX11AsyncCap cap;
    const TX11SelectionRequestEvent *late, *now;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_manual_start_(&m, "CLIPBOARD"));

    /* A. The list of types for the question that was given up is not the content of the next one. */
    LNV_REQUIRE(tx11_late_(&m, p, &cap, &late, &now));
    tx11_manual_answer_targets_(&m, late);
    tx11_pump_platform_(p, 60);
    LNV_CHECK(!cap.called);
    tx11_manual_answer_(&m, now, m.a_custom, 8, "right", 5);
    tx11_check_got_(p, &cap, "right");

    /* B. Nor when it comes right after that content, before we have looked at it. */
    LNV_REQUIRE(tx11_late_(&m, p, &cap, &late, &now));
    tx11_manual_answer_(&m, now, m.a_custom, 8, "first", 5);
    tx11_manual_answer_targets_(&m, late);
    tx11_check_got_(p, &cap, "first");

    /* C. A late refusal is not that of the next question either. */
    LNV_REQUIRE(tx11_late_(&m, p, &cap, &late, &now));
    tx11_manual_answer_(&m, late, 0ul, 0, NULL, 0);
    tx11_pump_platform_(p, 60);
    LNV_CHECK(!cap.called);
    tx11_manual_answer_(&m, now, m.a_custom, 8, "again", 5);
    tx11_check_got_(p, &cap, "again");

    /* D. In pieces: to be told of a property that is not there any more does not end it. */
    LNV_REQUIRE(tx11_late_(&m, p, &cap, &late, &now));
    {
        static const char *const pieces[3] = {"abc", "def", ""};
        long hint = 6L;
        int i;
        tx11_manual_answer_(&m, now, m.a_incr, 32, &hint, 1);
        tx11_pump_platform_(p, 40);
        /* Written and taken away at once: the event for the new value comes, the value is not there. */
        m.api.change_property(m.dpy, now->requestor, now->property, m.a_custom, 8, T_X11_PROP_REPLACE_,
                              (const unsigned char *)"xxx", 3);
        m.api.delete_property(m.dpy, now->requestor, now->property);
        m.api.sync(m.dpy, 0);
        tx11_pump_platform_(p, 60);
        LNV_CHECK(!cap.called);
        for (i = 0; i < 3; ++i) {
            m.api.change_property(m.dpy, now->requestor, now->property, m.a_custom, 8, T_X11_PROP_REPLACE_,
                                  (const unsigned char *)pieces[i], (int)strlen(pieces[i]));
            m.api.sync(m.dpy, 0);
            tx11_pump_platform_(p, 40);
        }
    }
    tx11_check_got_(p, &cap, "abcdef");

    tx11_manual_stop_(&m);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 12: a program that asks for large content again and again and takes none of it ------ */
static void test_x11_clip_incr_limit(void)
{
    enum { ASKED = 40 };
    LnvTrackingAllocator tr;
    LnvAllocStats before, after;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    TX11Api api;
    void *peer_dpy;
    TX11Xid hoarder, peer_win, root;
    TX11Atom a_bin, a_clip, a_prop, left_type = 0ul;
    const size_t big_len = 1024u * 1024u;
    uint8_t *big, *got = NULL;
    unsigned char *left = NULL;
    unsigned long left_items = 0ul, left_after = 0ul;
    int left_fmt = 0;
    size_t gl = 0u;
    bool saw_incr = false;
    LnvClipboardItem item;
    int i;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    big = (uint8_t *)malloc(big_len);
    LNV_REQUIRE(big != NULL);
    for (i = 0; i < (int)big_len; ++i) big[i] = (uint8_t)(i * 7 + (i >> 9));
    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    hoarder = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    api.select_input(peer_dpy, peer_win, T_X11_PROP_CHANGE_MASK_);
    a_bin = api.intern_atom(peer_dpy, "application/x-bin", 0);
    a_clip = api.intern_atom(peer_dpy, "CLIPBOARD", 0);
    a_prop = api.intern_atom(peer_dpy, "LNV_TEST_PEER_PROP", 0);

    item.mime_type = "application/x-bin";
    item.data = big;
    item.size = big_len;
    LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &item, 1u));
    tx11_pump_platform_(p, 40);
    lnv_tracking_allocator_stats(&tr, &before);
    for (i = 0; i < ASKED; ++i) {
        char name[32];
        (void)snprintf(name, sizeof(name), "LNV_TEST_HOARD_%d", i);
        api.convert_selection(peer_dpy, a_clip, a_bin, api.intern_atom(peer_dpy, name, 0), hoarder, T_X11_CURRENT_TIME_);
    }
    api.sync(peer_dpy, 0);
    tx11_pump_platform_(p, 200);
    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK(after.live_bytes - before.live_bytes >= 4u * big_len);
    LNV_CHECK(after.live_bytes - before.live_bytes <= 17u * big_len);

    /* Another program still gets the whole of it, also when it asks again for the same property before it has taken the first:
     * that one is over then, and writes nothing there afterwards. */
    api.convert_selection(peer_dpy, a_clip, a_bin, a_prop, peer_win, T_X11_CURRENT_TIME_);
    api.sync(peer_dpy, 0);
    tx11_pump_platform_(p, 40);
    while (api.pending(peer_dpy) > 0) {
        TX11Event xev;
        api.next_event(peer_dpy, &xev);
    }
    LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_bin, &got, &gl, NULL, &saw_incr));
    LNV_CHECK(saw_incr && gl == big_len && got != NULL && memcmp(got, big, big_len) == 0);
    free(got);
    tx11_pump_platform_(p, 60);
    LNV_CHECK_EQ_INT(api.get_window_property(peer_dpy, peer_win, a_prop, 0L, 1L, 0, 0ul, &left_type, &left_fmt, &left_items,
                                             &left_after, &left), 0);
    LNV_CHECK_EQ_U64(left_type, 0u);
    if (left != NULL) api.xfree(left);

    api.destroy_window(peer_dpy, hoarder);
    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    free(big);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 13: files that the other program only wants to move -------------------------------- */
static void test_x11_drop_move_only_files(void)
{
    static const char uris[] = "file:///tmp/only%20moved.txt\r\n";
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TX11Api api;
    TX11XdndAtoms a;
    TX11DropServeCfg sc;
    void *peer_dpy;
    TX11Xid root, peer_win, target_win;
    TX11DropCap cap;
    int rx = 0, ry = 0;
    TX11Xid child = 0ul;
    long status_l[5];

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    wd.title = "x11-drop-move-only";
    wd.width = 240;
    wd.height = 180;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    target_win = (TX11Xid)w->surface.window_id;
    tx11_pump_platform_(p, 30);
    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    tx11_xdnd_atoms_init_(&api, peer_dpy, &a);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    peer_win = api.create_window(peer_dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    LNV_REQUIRE(api.translate_coords(peer_dpy, target_win, root, 40, 40, &rx, &ry, &child) != 0);

    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
    /* Shift held in a file manager: no XdndActionList, and the only action in XdndPosition is to move. */
    tx11_send_cm_(&api, peer_dpy, target_win, a.enter, 32, (long)peer_win, (long)(5ul << 24), (long)a.uri_list, 0L, 0L);
    tx11_send_cm_(&api, peer_dpy, target_win, a.position, 32, (long)peer_win, 0L,
                  (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry), 0L, (long)a.act_move);
    LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.status, 1500, status_l));
    LNV_CHECK_EQ_U64(cap.over_count, 1u);
    LNV_CHECK_EQ_U64(cap.last_allowed, LNV_DRAG_ACTION_COPY);
    LNV_CHECK_EQ_U64(cap.last_proposed, LNV_DRAG_ACTION_COPY);
    LNV_CHECK((status_l[1] & 1L) != 0L);
    LNV_CHECK_EQ_U64((TX11Atom)status_l[4], a.act_copy);

    memset(&sc, 0, sizeof(sc));
    sc.mode = T_DROP_SERVE_SINGLE;
    sc.payload = (const uint8_t *)uris;
    sc.payload_len = sizeof(uris) - 1u;
    tx11_xdnd_run_drop_(&api, peer_dpy, peer_win, p, target_win, &a, &sc);
    LNV_CHECK(sc.got_finished && sc.finished_accepted && sc.finished_action == a.act_copy);
    LNV_CHECK_EQ_U64(cap.file_count, 1u);
    LNV_CHECK(strcmp(cap.file_paths[0], "/tmp/only moved.txt") == 0);

    tx11_drop_cap_reset_(&cap);
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 14: a drop takes only the answer to its own question ------------------------------ */
static void test_x11_drop_foreign_answers(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TX11Manual m;
    TX11XdndAtoms a;
    TX11Xid root, target_win;
    TX11DropCap cap;
    const TX11SelectionRequestEvent *ask;
    TX11SelectionRequestEvent other;
    int rx = 0, ry = 0;
    TX11Xid child = 0ul;
    long l[5];
    long hint = 6L;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    wd.title = "x11-drop-foreign";
    wd.width = 240;
    wd.height = 180;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    target_win = (TX11Xid)w->surface.window_id;
    tx11_pump_platform_(p, 30);
    LNV_REQUIRE(tx11_manual_start_(&m, "XdndSelection"));
    tx11_xdnd_atoms_init_(&m.api, m.dpy, &a);
    root = m.api.root_window(m.dpy, m.api.default_screen(m.dpy));
    LNV_REQUIRE(m.api.translate_coords(m.dpy, target_win, root, 40, 40, &rx, &ry, &child) != 0);

    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
    tx11_send_cm_(&m.api, m.dpy, target_win, a.enter, 32, (long)m.win, (long)(5ul << 24), (long)a.bin, 0L, 0L);
    tx11_send_cm_(&m.api, m.dpy, target_win, a.position, 32, (long)m.win, 0L,
                  (long)(((uint32_t)(uint16_t)rx << 16) | (uint32_t)(uint16_t)ry), 0L, (long)a.act_copy);
    LNV_REQUIRE(tx11_wait_xdnd_cm_(&m.api, m.dpy, p, a.status, 1500, l));
    tx11_send_cm_(&m.api, m.dpy, target_win, a.drop, 32, (long)m.win, 0L, 0L, 0L, 0L);
    ask = tx11_manual_wait_(&m, p, a.bin);
    LNV_REQUIRE(ask != NULL);

    /* It names another property of our window, which is not what was dropped. */
    other = *ask;
    other.property = m.api.intern_atom(m.dpy, "LNV_TEST_NOT_DROPPED", 0);
    tx11_manual_answer_(&m, &other, a.bin, 8, "wrong", 5);
    tx11_pump_platform_(p, 50);
    LNV_CHECK_EQ_U64(cap.drop_count, 0u);
    /* It answers for another type. */
    other = *ask;
    other.target = a.utf8;
    tx11_manual_answer_(&m, &other, 0ul, 0, NULL, 0);
    tx11_pump_platform_(p, 50);
    LNV_CHECK_EQ_U64(cap.drop_count, 0u);
    /* In pieces, and one of them is gone before we look. */
    tx11_manual_answer_(&m, ask, a.incr, 32, &hint, 1);
    tx11_pump_platform_(p, 40);
    m.api.change_property(m.dpy, ask->requestor, ask->property, a.bin, 8, T_X11_PROP_REPLACE_, (const unsigned char *)"xxx", 3);
    m.api.delete_property(m.dpy, ask->requestor, ask->property);
    m.api.sync(m.dpy, 0);
    tx11_pump_platform_(p, 50);
    LNV_CHECK_EQ_U64(cap.drop_count, 0u);
    m.api.change_property(m.dpy, ask->requestor, ask->property, a.bin, 8, T_X11_PROP_REPLACE_, (const unsigned char *)"abcdef", 6);
    m.api.sync(m.dpy, 0);
    tx11_pump_platform_(p, 40);
    m.api.change_property(m.dpy, ask->requestor, ask->property, a.bin, 8, T_X11_PROP_REPLACE_, (const unsigned char *)"", 0);
    m.api.sync(m.dpy, 0);
    LNV_CHECK(tx11_wait_xdnd_cm_(&m.api, m.dpy, p, a.finished, 1500, l));
    LNV_CHECK_EQ_U64(cap.drop_count, 1u);
    LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
    LNV_CHECK(cap.drop_len == 6u && cap.drop_data != NULL && memcmp(cap.drop_data, "abcdef", 6u) == 0);

    tx11_drop_cap_reset_(&cap);
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    tx11_manual_stop_(&m);
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 15: our own drag that our own window takes as a move ------------------------------ */
static void test_x11_own_drag_moved(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvDragDesc dd = lnv_drag_desc_default();
    TX11Api api;
    TX11DropCap cap;
    void *peer_dpy, *xstate;
    TX11Xid root, child = 0ul;
    uint64_t did = 0u;
    int session = 7, rx = 0, ry = 0;
    bool over = false;
    LnvEvent ev;
    int64_t deadline;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    wd.title = "x11-own-drag";
    wd.width = 240;
    wd.height = 180;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    tx11_pump_platform_(p, 50);
    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));
    LNV_REQUIRE(api.translate_coords(peer_dpy, (TX11Xid)w->surface.window_id, root, 50, 50, &rx, &ry, &child) != 0);
    xstate = lnv_sdl_drag_state_for_test_(p);
    LNV_REQUIRE(xstate != NULL);
    lnv_x11_drag_set_no_grab_for_test_(xstate, true);

    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_MOVE;             /* although other programs may only copy */
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
    dd.allowed_actions = LNV_DRAG_ACTION_COPY;
    dd.text_utf8 = "own";
    LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK && p->active_drag_payload != NULL);
    p->active_drag_payload->session = &session;
    lnv_x11_drag_dispatch_motion_for_test_(xstate, rx, ry, 1000ul);
    tx11_pump_platform_(p, 60);
    LNV_CHECK(cap.over_count > 0u && cap.last_session == (void *)&session);
    lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 1050ul);
    deadline = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
    memset(&ev, 0, sizeof(ev));
    while (!over && lnv_time_now_ns() < deadline) {
        over = lnv_platform_wait_event(p, 20LL * LNV_NS_PER_MS, &ev) && ev.type == LNV_EVENT_DRAG_OUT_COMPLETE;
    }
    LNV_REQUIRE(over);
    LNV_CHECK_EQ_U64(cap.drop_count, 1u);
    LNV_CHECK(ev.u.drag_out.accepted);
    LNV_CHECK_EQ_U64(ev.u.drag_out.action, LNV_DRAG_ACTION_COPY);   /* platform.h: one of `allowed`, ... */
    LNV_CHECK(!ev.u.drag_out.remove_source);                        /* ... and the handler says itself that it has moved it */

    lnv_x11_drag_set_no_grab_for_test_(xstate, false);
    tx11_drop_cap_reset_(&cap);
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    api.close_display(peer_dpy);
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 16: KI-1326 idle wait_event(-1) wakes promptly on XDND OVER/LEAVE/DROP & lazy INCR ---- */
typedef struct TX11Watchdog {
    LnvPlatform *p;
    LnvAtomicU32 stop;
    LnvAtomicU32 fired;
    int64_t deadline_ns;
} TX11Watchdog;

static void tx11_watchdog_fn_(void *arg)
{
    TX11Watchdog *wd = (TX11Watchdog *)arg;
    while (lnv_atomic_load_u32(&wd->stop, LNV_ORDER_ACQUIRE) == 0u) {
        if (lnv_time_now_ns() >= wd->deadline_ns) {
            lnv_atomic_store_u32(&wd->fired, 1u, LNV_ORDER_RELEASE);
            lnv_platform_wake(wd->p);
            return;
        }
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
}

typedef struct TX11IdlePeer {
    TX11Api api;
    LnvPlatform *p;
    TX11Xid target_win;
    int rx, ry;
    int mode; /* 0 = enter+pos then leave; 1 = enter+pos+drop+serve; 2 = read lazy INCR clipboard */
    LnvAtomicU32 step;
    LnvAtomicU32 done;
    bool ok;
    uint8_t *got_data;
    size_t got_len;
} TX11IdlePeer;

static void tx11_idle_peer_fn_(void *arg)
{
    TX11IdlePeer *ip = (TX11IdlePeer *)arg;
    void *dpy = ip->api.open_display(NULL);
    TX11XdndAtoms a;
    TX11Xid root, pwin;
    if (dpy == NULL) {
        lnv_atomic_store_u32(&ip->done, 1u, LNV_ORDER_RELEASE);
        return;
    }
    tx11_xdnd_atoms_init_(&ip->api, dpy, &a);
    root = ip->api.root_window(dpy, ip->api.default_screen(dpy));
    pwin = ip->api.create_window(dpy, root, -40, -40, 1u, 1u, 0u, 0, T_X11_INPUT_ONLY_, NULL, 0ul, NULL);
    ip->api.select_input(dpy, pwin, T_X11_PROP_CHANGE_MASK_);
    ip->api.sync(dpy, 0);

    /* Wait briefly so the platform thread is parked inside lnv_platform_wait_event(-1). */
    lnv_sleep_ns(60 * LNV_NS_PER_MS);

    if (ip->mode == 0) {
        tx11_send_cm_(&ip->api, dpy, ip->target_win, a.enter, 32,
                      (long)pwin, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
        tx11_send_cm_(&ip->api, dpy, ip->target_win, a.position, 32,
                      (long)pwin, 0L,
                      (long)(((uint32_t)(uint16_t)ip->rx << 16) | (uint32_t)(uint16_t)ip->ry),
                      0L, (long)a.act_copy);
        {
            int64_t end = lnv_time_now_ns() + 3000LL * LNV_NS_PER_MS;
            while (lnv_atomic_load_u32(&ip->step, LNV_ORDER_ACQUIRE) < 1u && lnv_time_now_ns() < end) {
                lnv_sleep_ns(5 * LNV_NS_PER_MS);
            }
        }
        lnv_sleep_ns(40 * LNV_NS_PER_MS);
        tx11_send_cm_(&ip->api, dpy, ip->target_win, a.leave, 32, (long)pwin, 0L, 0L, 0L, 0L);
        ip->ok = true;
    } else if (ip->mode == 1) {
        static const char payload[] = "idle-x11-drop";
        int64_t end = lnv_time_now_ns() + 3000LL * LNV_NS_PER_MS;
        bool got_status = false, got_finished = false;
        ip->api.set_selection_owner(dpy, a.selection, pwin, T_X11_CURRENT_TIME_);
        ip->api.sync(dpy, 0);
        tx11_send_cm_(&ip->api, dpy, ip->target_win, a.enter, 32,
                      (long)pwin, (long)(5ul << 24), (long)a.utf8, 0L, 0L);
        tx11_send_cm_(&ip->api, dpy, ip->target_win, a.position, 32,
                      (long)pwin, 0L,
                      (long)(((uint32_t)(uint16_t)ip->rx << 16) | (uint32_t)(uint16_t)ip->ry),
                      0L, (long)a.act_copy);
        while (!got_finished && lnv_time_now_ns() < end) {
            struct pollfd pfd;
            while (ip->api.pending(dpy) > 0) {
                TX11Event ev;
                ip->api.next_event(dpy, &ev);
                if (ev.type == T_X11_CLIENT_MESSAGE_ && ev.xclient.message_type == a.status && !got_status) {
                    got_status = true;
                    tx11_send_cm_(&ip->api, dpy, ip->target_win, a.drop, 32, (long)pwin, 0L, 0L, 0L, 0L);
                } else if (ev.type == T_X11_SELECTION_REQUEST_) {
                    TX11Event rep;
                    TX11Atom prop = ev.xselectionrequest.property != 0ul ? ev.xselectionrequest.property : ev.xselectionrequest.target;
                    ip->api.change_property(dpy, ev.xselectionrequest.requestor, prop,
                                            ev.xselectionrequest.target, 8, T_X11_PROP_REPLACE_,
                                            (const unsigned char *)payload, (int)(sizeof(payload) - 1u));
                    memset(&rep, 0, sizeof(rep));
                    rep.xselection.type = T_X11_SELECTION_NOTIFY_;
                    rep.xselection.display = dpy;
                    rep.xselection.requestor = ev.xselectionrequest.requestor;
                    rep.xselection.selection = ev.xselectionrequest.selection;
                    rep.xselection.target = ev.xselectionrequest.target;
                    rep.xselection.property = prop;
                    rep.xselection.time = ev.xselectionrequest.time;
                    ip->api.send_event(dpy, ev.xselectionrequest.requestor, 0, T_X11_NO_EVENT_MASK_, &rep);
                    ip->api.flush(dpy);
                } else if (ev.type == T_X11_CLIENT_MESSAGE_ && ev.xclient.message_type == a.finished) {
                    got_finished = (ev.xclient.data.l[1] & 1L) != 0L;
                }
            }
            if (got_finished) break;
            pfd.fd = ip->api.connection_number(dpy);
            pfd.events = POLLIN;
            pfd.revents = 0;
            (void)poll(&pfd, 1, 10);
        }
        ip->ok = got_finished;
    } else if (ip->mode == 2) {
        TX11Atom a_clip = ip->api.intern_atom(dpy, "CLIPBOARD", 0);
        TX11Atom a_incr = ip->api.intern_atom(dpy, "INCR", 0);
        TX11Atom a_prop = ip->api.intern_atom(dpy, "LNV_IDLE_PROP", 0);
        TX11Atom a_bin = ip->api.intern_atom(dpy, "application/x-bin", 0);
        int64_t end = lnv_time_now_ns() + 3000LL * LNV_NS_PER_MS;
        bool in_incr = false, done_read = false;
        size_t cap_sz = 0u;
        ip->api.delete_property(dpy, pwin, a_prop);
        ip->api.convert_selection(dpy, a_clip, a_bin, a_prop, pwin, T_X11_CURRENT_TIME_);
        ip->api.flush(dpy);
        while (!done_read && lnv_time_now_ns() < end) {
            struct pollfd pfd;
            while (ip->api.pending(dpy) > 0) {
                TX11Event ev;
                ip->api.next_event(dpy, &ev);
                if (ev.type == T_X11_SELECTION_NOTIFY_ && ev.xselection.property == a_prop) {
                    TX11Atom at = 0ul; int af = 0; unsigned long ni = 0ul, ba = 0ul;
                    unsigned char *raw = NULL;
                    if (ip->api.get_window_property(dpy, pwin, a_prop, 0L, 1048576L, 1, 0ul,
                                                    &at, &af, &ni, &ba, &raw) == 0) {
                        if (at == a_incr) {
                            in_incr = true;
                        } else {
                            if (ni > 0ul && raw != NULL) {
                                ip->got_data = (uint8_t *)malloc(ni);
                                if (ip->got_data != NULL) { memcpy(ip->got_data, raw, ni); ip->got_len = ni; }
                            }
                            done_read = true;
                        }
                        if (raw != NULL) ip->api.xfree(raw);
                    }
                    ip->api.flush(dpy);
                } else if (ev.type == T_X11_PROPERTY_NOTIFY_ && in_incr &&
                           ev.xproperty.window == pwin && ev.xproperty.atom == a_prop &&
                           ev.xproperty.state == T_X11_PROP_NEW_VALUE_) {
                    TX11Atom at = 0ul; int af = 0; unsigned long ni = 0ul, ba = 0ul;
                    unsigned char *raw = NULL;
                    if (ip->api.get_window_property(dpy, pwin, a_prop, 0L, 1048576L, 1, 0ul,
                                                    &at, &af, &ni, &ba, &raw) == 0) {
                        if (at != 0ul && ni == 0ul) {
                            done_read = true;
                        } else if (ni > 0ul && raw != NULL) {
                            if (ip->got_len + ni > cap_sz) {
                                size_t nc = (cap_sz == 0u ? 65536u : cap_sz * 2u);
                                while (nc < ip->got_len + ni) nc *= 2u;
                                {
                                    uint8_t *nb = (uint8_t *)realloc(ip->got_data, nc);
                                    if (nb != NULL) { ip->got_data = nb; cap_sz = nc; }
                                }
                            }
                            if (ip->got_data != NULL && ip->got_len + ni <= cap_sz) {
                                memcpy(ip->got_data + ip->got_len, raw, ni);
                                ip->got_len += ni;
                            }
                        }
                        if (raw != NULL) ip->api.xfree(raw);
                    }
                    ip->api.flush(dpy);
                }
            }
            if (done_read) break;
            pfd.fd = ip->api.connection_number(dpy);
            pfd.events = POLLIN;
            pfd.revents = 0;
            (void)poll(&pfd, 1, 10);
        }
        ip->ok = done_read;
    }

    ip->api.destroy_window(dpy, pwin);
    ip->api.close_display(dpy);
    lnv_atomic_store_u32(&ip->done, 1u, LNV_ORDER_RELEASE);
    if (ip->mode == 2 && ip->p != NULL) lnv_platform_wake(ip->p);
}

static void test_x11_idle_window_wakeup(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TX11Api api;
    TX11DropCap cap;
    void *dpy;
    TX11Xid root, target_win, child = 0ul;
    int rx = 0, ry = 0;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    wd.title = "x11-idle-wake";
    wd.width = 240;
    wd.height = 180;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    target_win = (TX11Xid)w->surface.window_id;
    tx11_pump_platform_(p, 60);

    dpy = api.open_display(NULL);
    LNV_REQUIRE(dpy != NULL);
    root = api.root_window(dpy, api.default_screen(dpy));
    LNV_REQUIRE(api.translate_coords(dpy, target_win, root, 40, 40, &rx, &ry, &child) != 0);
    api.close_display(dpy);

    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
    tx11_pump_platform_(p, 40);

    /* A. Parked in wait_event(-1): wakes in <1.5s on OVER and again on LEAVE. */
    {
        TX11Watchdog dog;
        TX11IdlePeer peer;
        LnvThread *td = NULL, *tp = NULL;
        LnvEvent ev;
        int64_t t0;
        memset(&dog, 0, sizeof(dog));
        memset(&peer, 0, sizeof(peer));
        dog.p = p;
        dog.deadline_ns = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
        peer.api = api; peer.p = p; peer.target_win = target_win; peer.rx = rx; peer.ry = ry; peer.mode = 0;
        LNV_REQUIRE(lnv_thread_create(NULL, tx11_watchdog_fn_, &dog, "x11-dog", &td) == LNV_OK);
        LNV_REQUIRE(lnv_thread_create(NULL, tx11_idle_peer_fn_, &peer, "x11-idle0", &tp) == LNV_OK);

        t0 = lnv_time_now_ns();
        while (cap.over_count == 0u && lnv_atomic_load_u32(&dog.fired, LNV_ORDER_ACQUIRE) == 0u) {
            (void)lnv_platform_wait_event(p, -1, &ev);
        }
        LNV_CHECK_EQ_U64(cap.over_count, 1u);
        LNV_CHECK(lnv_time_now_ns() - t0 < 1500LL * LNV_NS_PER_MS);
        lnv_atomic_store_u32(&peer.step, 1u, LNV_ORDER_RELEASE);

        t0 = lnv_time_now_ns();
        while (cap.leave_count == 0u && lnv_atomic_load_u32(&dog.fired, LNV_ORDER_ACQUIRE) == 0u) {
            (void)lnv_platform_wait_event(p, -1, &ev);
        }
        LNV_CHECK_EQ_U64(cap.leave_count, 1u);
        LNV_CHECK(lnv_time_now_ns() - t0 < 1500LL * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&dog.fired, LNV_ORDER_ACQUIRE), 0u);

        lnv_atomic_store_u32(&dog.stop, 1u, LNV_ORDER_RELEASE);
        lnv_thread_join(tp);
        lnv_thread_join(td);
        LNV_CHECK(peer.ok);
    }

    /* B. Parked in wait_event(-1): full DROP + fetch completes in <1.5s. */
    {
        TX11Watchdog dog;
        TX11IdlePeer peer;
        LnvThread *td = NULL, *tp = NULL;
        LnvEvent ev;
        int64_t t0;
        tx11_drop_cap_reset_(&cap);
        memset(&dog, 0, sizeof(dog));
        memset(&peer, 0, sizeof(peer));
        dog.p = p;
        dog.deadline_ns = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
        peer.api = api; peer.p = p; peer.target_win = target_win; peer.rx = rx; peer.ry = ry; peer.mode = 1;
        LNV_REQUIRE(lnv_thread_create(NULL, tx11_watchdog_fn_, &dog, "x11-dog", &td) == LNV_OK);
        LNV_REQUIRE(lnv_thread_create(NULL, tx11_idle_peer_fn_, &peer, "x11-idle1", &tp) == LNV_OK);

        t0 = lnv_time_now_ns();
        while (cap.drop_count == 0u && lnv_atomic_load_u32(&dog.fired, LNV_ORDER_ACQUIRE) == 0u) {
            (void)lnv_platform_wait_event(p, -1, &ev);
        }
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_len == 13u && cap.drop_data != NULL && memcmp(cap.drop_data, "idle-x11-drop", 13u) == 0);
        LNV_CHECK(lnv_time_now_ns() - t0 < 1500LL * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&dog.fired, LNV_ORDER_ACQUIRE), 0u);

        lnv_atomic_store_u32(&dog.stop, 1u, LNV_ORDER_RELEASE);
        lnv_thread_join(tp);
        lnv_thread_join(td);
        LNV_CHECK(peer.ok);
    }

    /* C. Parked in wait_event(-1): lazy clipboard offer + 320 KiB INCR send completes in <2s. */
    {
        static const char *const k_types[1] = {"application/x-bin"};
        const size_t big_len = 320u * 1024u;
        uint8_t *big = (uint8_t *)malloc(big_len);
        TX11OfferState ost;
        LnvDataOffer off = lnv_data_offer_default();
        TX11Watchdog dog;
        TX11IdlePeer peer;
        LnvThread *td = NULL, *tp = NULL;
        LnvEvent ev;
        size_t i;
        int64_t t0;
        LNV_REQUIRE(big != NULL);
        for (i = 0u; i < big_len; ++i) big[i] = (uint8_t)((i * 29u + 7u) & 0xFFu);
        memset(&ost, 0, sizeof(ost));
        ost.big_payload = big;
        ost.big_len = big_len;
        off.types = k_types;
        off.type_count = 1u;
        off.provide = tx11_offer_provide_;
        off.release = tx11_offer_release_;
        off.user = &ost;
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
        tx11_pump_platform_(p, 20);

        memset(&dog, 0, sizeof(dog));
        memset(&peer, 0, sizeof(peer));
        dog.p = p;
        dog.deadline_ns = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
        peer.api = api; peer.p = p; peer.mode = 2;
        LNV_REQUIRE(lnv_thread_create(NULL, tx11_watchdog_fn_, &dog, "x11-dog", &td) == LNV_OK);
        LNV_REQUIRE(lnv_thread_create(NULL, tx11_idle_peer_fn_, &peer, "x11-idle2", &tp) == LNV_OK);

        t0 = lnv_time_now_ns();
        while (lnv_atomic_load_u32(&peer.done, LNV_ORDER_ACQUIRE) == 0u &&
               lnv_atomic_load_u32(&dog.fired, LNV_ORDER_ACQUIRE) == 0u) {
            (void)lnv_platform_wait_event(p, -1, &ev);
        }
        lnv_atomic_store_u32(&dog.stop, 1u, LNV_ORDER_RELEASE);
        lnv_thread_join(tp);
        lnv_thread_join(td);
        LNV_CHECK(peer.ok);
        LNV_CHECK_EQ_U64(ost.provide_calls, 1u);
        LNV_CHECK_EQ_U64(peer.got_len, big_len);
        LNV_CHECK(peer.got_data != NULL && peer.got_len == big_len && memcmp(peer.got_data, big, big_len) == 0);
        LNV_CHECK(lnv_time_now_ns() - t0 < 2000LL * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&dog.fired, LNV_ORDER_ACQUIRE), 0u);
        free(peer.got_data);
        free(big);
        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    }

    tx11_drop_cap_reset_(&cap);
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* KI-2403 #3: TIMESTAMP replies with the X server timestamp used to acquire CLIPBOARD ownership, not local clock. */
static unsigned long tx11_peer_server_time_(const TX11Api *api, void *dpy, TX11Xid win, TX11Atom prop)
{
    static const unsigned char empty = 0u;
    int64_t deadline = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
    api->change_property(dpy, win, prop, T_X11_XA_INTEGER_, 8, T_X11_PROP_REPLACE_, &empty, 0);
    api->flush(dpy);
    while (lnv_time_now_ns() < deadline) {
        while (api->pending(dpy) > 0) {
            TX11Event xev;
            api->next_event(dpy, &xev);
            if (xev.type == T_X11_PROPERTY_NOTIFY_ && xev.xproperty.window == win &&
                xev.xproperty.atom == prop && xev.xproperty.state == T_X11_PROP_NEW_VALUE_) {
                return xev.xproperty.time;
            }
        }
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    return 0ul;
}

static void test_x11_clip_timestamp_server_time(void)
{
    TX11Api api;
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    void *peer_dpy = NULL;
    TX11Xid peer_win = 0ul;
    TX11Atom a_ts, a_probe;
    unsigned long t_before, t_after, ts1 = 0ul, ts2 = 0ul;
    uint8_t *raw = NULL;
    size_t raw_len = 0u;
    TX11Atom out_type = 0ul;

    if (!tx11_load_(&api)) return;
    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    peer_win = api.create_window(peer_dpy, api.root_window(peer_dpy, api.default_screen(peer_dpy)),
                                 0, 0, 1, 1, 0, 0, 2u, NULL, 0ul, NULL);
    LNV_REQUIRE(peer_win != 0ul);
    api.select_input(peer_dpy, peer_win, T_X11_PROP_CHANGE_MASK_);
    a_ts = api.intern_atom(peer_dpy, "TIMESTAMP", 0);
    a_probe = api.intern_atom(peer_dpy, "LNV_TEST_TS_PROBE", 0);

    /* 1. Eager clipboard set_text: TIMESTAMP falls within server time [t_before, t_after]. */
    t_before = tx11_peer_server_time_(&api, peer_dpy, peer_win, a_probe);
    LNV_REQUIRE(t_before != 0ul);
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "server-ts-1"));
    t_after = tx11_peer_server_time_(&api, peer_dpy, peer_win, a_probe);
    LNV_REQUIRE(t_after != 0ul);
    LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_ts, &raw, &raw_len, &out_type, NULL));
    LNV_CHECK(out_type == T_X11_XA_INTEGER_);
    LNV_CHECK_EQ_U64(raw_len, sizeof(unsigned long));
    if (raw != NULL && raw_len == sizeof(unsigned long)) memcpy(&ts1, raw, sizeof(ts1));
    free(raw);
    raw = NULL;
    LNV_CHECK(ts1 != 0ul);
    LNV_CHECK((uint32_t)(ts1 - t_before) <= (uint32_t)(t_after - t_before));

    /* 2. Lazy clipboard offer: TIMESTAMP also uses real server time and advances monotonically. */
    lnv_sleep_ns(15LL * LNV_NS_PER_MS);
    {
        static const char *const k_types[1] = {"text/plain"};
        TX11OfferState ost;
        LnvDataOffer off = lnv_data_offer_default();
        memset(&ost, 0, sizeof(ost));
        off.types = k_types;
        off.type_count = 1u;
        off.provide = tx11_offer_provide_;
        off.release = tx11_offer_release_;
        off.user = &ost;
        t_before = tx11_peer_server_time_(&api, peer_dpy, peer_win, a_probe);
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &off));
        t_after = tx11_peer_server_time_(&api, peer_dpy, peer_win, a_probe);
        LNV_CHECK(tx11_peer_request_clip_(&api, peer_dpy, peer_win, p, a_ts, &raw, &raw_len, &out_type, NULL));
        LNV_CHECK(out_type == T_X11_XA_INTEGER_);
        LNV_CHECK_EQ_U64(raw_len, sizeof(unsigned long));
        if (raw != NULL && raw_len == sizeof(unsigned long)) memcpy(&ts2, raw, sizeof(ts2));
        free(raw);
        LNV_CHECK(ts2 != 0ul);
        LNV_CHECK((uint32_t)(ts2 - t_before) <= (uint32_t)(t_after - t_before));
        LNV_CHECK((uint32_t)(ts2 - ts1) < 0x80000000u && ts2 != ts1);
        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    }

    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    tx11_destroy_platform_(&tr, ctx, p);
}

/* ---- Test 18: Outgoing X11 drag with LnvDragDesc.offer & .session (RFC-0040 §6.2) ----------- */
typedef struct TX11DragOfferState {
    uint32_t provide_count;
    uint32_t make_files_count;
    uint32_t release_count;
    bool oom_once;
    LnvResult make_files_rc;
    LnvPlatform *p;
    bool checked_reentry;
    bool reentry_blocked;
} TX11DragOfferState;

static LnvResult tx11_drag_offer_provide_(void *user, const char *type, LnvStrBuf *out)
{
    TX11DragOfferState *st = (TX11DragOfferState *)user;
    st->provide_count++;
    if (st->p != NULL && !st->checked_reentry) {
        LnvDragDesc dd = lnv_drag_desc_default();
        uint64_t id = 0ull;
        dd.text_utf8 = "reenter";
        st->checked_reentry = true;
        st->reentry_blocked = (lnv_platform_start_drag(st->p, st->p->windows, &dd, &id) == LNV_ERR_PRECONDITION) &&
                              (lnv_platform_clipboard_set_text(st->p, "reenter") == LNV_ERR_PRECONDITION);
    }
    if (strcmp(type, "text/plain") == 0) {
        return lnv_strbuf_append(out, lnv_str_from_cstr("lazy-plain"));
    }
    if (strcmp(type, "text/html") == 0) {
        return lnv_strbuf_append(out, lnv_str_from_cstr("<b>lazy</b>"));
    }
    if (strcmp(type, "text/uri-list") == 0) {
        return lnv_strbuf_append(out, lnv_str_from_cstr("file:///tmp/lnv-drag-lazy.txt\r\n"));
    }
    if (strcmp(type, "application/x-oom") == 0) {
        if (st->oom_once) {
            st->oom_once = false;
            return LNV_ERR_OUT_OF_MEMORY;
        }
        return lnv_strbuf_append(out, lnv_str_from_cstr("ok-after-oom"));
    }
    return LNV_ERR_IO;
}

static LnvResult tx11_drag_offer_make_files_(void *user)
{
    TX11DragOfferState *st = (TX11DragOfferState *)user;
    st->make_files_count++;
    return st->make_files_rc;
}

static void tx11_drag_offer_release_(void *user)
{
    TX11DragOfferState *st = (TX11DragOfferState *)user;
    st->release_count++;
}

static bool tx11_peer_request_xdnd_(const TX11Api *api, void *peer_dpy, TX11Xid peer_win,
                                    LnvPlatform *p, TX11Atom a_sel, TX11Atom target,
                                    uint8_t **out_bytes, size_t *out_len)
{
    TX11Atom a_prop = api->intern_atom(peer_dpy, "LNV_TEST_XDND_OUT", 0);
    int64_t deadline = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
    *out_bytes = NULL;
    *out_len = 0u;
    api->delete_property(peer_dpy, peer_win, a_prop);
    api->convert_selection(peer_dpy, a_sel, target, a_prop, peer_win, T_X11_CURRENT_TIME_);
    api->flush(peer_dpy);
    while (lnv_time_now_ns() < deadline) {
        tx11_pump_platform_(p, 10);
        while (api->pending(peer_dpy) > 0) {
            TX11Event ev;
            api->next_event(peer_dpy, &ev);
            if (ev.type == T_X11_SELECTION_NOTIFY_ && ev.xselection.requestor == peer_win &&
                ev.xselection.selection == a_sel && ev.xselection.target == target) {
                if (ev.xselection.property == 0ul) return false;
                {
                    TX11Atom at = 0ul;
                    int af = 0;
                    unsigned long nitems = 0ul, after = 0ul;
                    unsigned char *raw = NULL;
                    if (api->get_window_property(peer_dpy, peer_win, ev.xselection.property, 0L,
                                                 1048576L, 1, 0ul, &at, &af, &nitems, &after, &raw) == 0) {
                        size_t sz = (af == 8) ? (size_t)nitems : 0u;
                        if (sz > 0u && raw != NULL) {
                            uint8_t *copy = (uint8_t *)malloc(sz + 1u);
                            if (copy != NULL) {
                                memcpy(copy, raw, sz);
                                copy[sz] = 0u;
                                *out_bytes = copy;
                                *out_len = sz;
                            }
                        }
                        if (raw != NULL) api->xfree(raw);
                        return true;
                    }
                }
                return false;
            }
        }
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    return false;
}

static bool tx11_wait_drag_complete_(LnvPlatform *p, uint64_t drag_id, LnvDragOutEventData *out)
{
    int64_t deadline = lnv_time_now_ns() + 2500LL * LNV_NS_PER_MS;
    LnvEvent ev;
    memset(out, 0, sizeof(*out));
    while (lnv_time_now_ns() < deadline) {
        if (lnv_platform_wait_event(p, 20LL * LNV_NS_PER_MS, &ev) &&
            ev.type == LNV_EVENT_DRAG_OUT_COMPLETE && ev.u.drag_out.drag_id == drag_id) {
            *out = ev.u.drag_out;
            return true;
        }
    }
    return false;
}

static void test_x11_drag_out_offer_and_session(void)
{
    static const char *const k_all_types[5] = {
        "text/plain", "text/html", "text/uri-list", "application/x-oom", "application/x-err"
    };
    static const char *const k_text_types[1] = {"text/plain"};
    static const char *const k_file_types[1] = {"text/uri-list"};
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TX11Api api;
    TX11XdndAtoms a;
    void *peer_dpy = NULL, *xstate = NULL;
    TX11Xid root = 0ul, peer_win = 0ul, child = 0ul;
    int rx = 0, ry = 0, prx = 0, pry = 0;
    TX11DragOfferState ost;
    LnvDataOffer off;
    LnvDragDesc dd;
    LnvDragOutEventData end;
    uint64_t did = 0ull;
    uint8_t *got = NULL;
    size_t got_len = 0u;
    TX11Atom a_html, a_oom, a_err;

    if (!tx11_init_platform_(&tr, &ctx, &p)) return;
    LNV_REQUIRE(tx11_load_(&api));
    wd.title = "x11-drag-offer";
    wd.width = 220;
    wd.height = 160;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_window_set_position(w, 20, 40));
    tx11_pump_platform_(p, 60);

    peer_dpy = api.open_display(NULL);
    LNV_REQUIRE(peer_dpy != NULL);
    tx11_xdnd_atoms_init_(&api, peer_dpy, &a);
    a_html = api.intern_atom(peer_dpy, "text/html", 0);
    a_oom = api.intern_atom(peer_dpy, "application/x-oom", 0);
    a_err = api.intern_atom(peer_dpy, "application/x-err", 0);
    root = api.root_window(peer_dpy, api.default_screen(peer_dpy));

    /* Create a visible XdndAware peer window to the right of our window. */
    peer_win = api.create_window(peer_dpy, root, 340, 40, 180u, 140u, 0u, 0, 1u /* InputOutput */,
                                 NULL, 0ul, NULL);
    LNV_REQUIRE(peer_win != 0ul);
    {
        long ver = 5L;
        api.change_property(peer_dpy, peer_win, a.aware, T_X11_XA_ATOM_, 32, T_X11_PROP_REPLACE_,
                            (const unsigned char *)&ver, 1);
    }
    api.select_input(peer_dpy, peer_win, T_X11_PROP_CHANGE_MASK_);
    api.map_window(peer_dpy, peer_win);
    api.sync(peer_dpy, 0);
    LNV_REQUIRE(api.translate_coords(peer_dpy, (TX11Xid)w->surface.window_id, root, 60, 60, &rx, &ry, &child) != 0);
    LNV_REQUIRE(api.translate_coords(peer_dpy, peer_win, root, 40, 40, &prx, &pry, &child) != 0);

    xstate = lnv_sdl_drag_state_for_test_(p);
    LNV_REQUIRE(xstate != NULL);
    lnv_x11_drag_set_no_grab_for_test_(xstate, true);

    /* 1. Lazy offer + immediate precedence + caching + OOM retry + error stickiness + hover peek (no make_files). */
    memset(&ost, 0, sizeof(ost));
    ost.oom_once = true;
    ost.make_files_rc = LNV_OK;
    ost.p = p;
    off = lnv_data_offer_default();
    off.types = k_all_types;
    off.type_count = 5u;
    off.provide = tx11_drag_offer_provide_;
    off.make_files = tx11_drag_offer_make_files_;
    off.release = tx11_drag_offer_release_;
    off.user = &ost;

    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.text_utf8 = "eager-wins";
    dd.offer = &off;
    LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK && did != 0ull);
    LNV_CHECK_EQ_U64(ost.provide_count, 0u);
    LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
    LNV_CHECK_EQ_U64(ost.release_count, 0u);

    /* Immediate text_utf8 takes precedence over offer's text/plain. */
    LNV_CHECK(tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a.utf8, &got, &got_len));
    LNV_CHECK(got != NULL && got_len == 10u && memcmp(got, "eager-wins", 10u) == 0);
    free(got); got = NULL;
    LNV_CHECK_EQ_U64(ost.provide_count, 0u);

    /* text/html requested twice -> provide called ONCE (cached), re-entrancy blocked inside provide. */
    LNV_CHECK(tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a_html, &got, &got_len));
    LNV_CHECK(got != NULL && got_len == 11u && memcmp(got, "<b>lazy</b>", 11u) == 0);
    free(got); got = NULL;
    LNV_CHECK(ost.checked_reentry && ost.reentry_blocked);
    LNV_CHECK(tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a_html, &got, &got_len));
    LNV_CHECK(got != NULL && got_len == 11u && memcmp(got, "<b>lazy</b>", 11u) == 0);
    free(got); got = NULL;
    LNV_CHECK_EQ_U64(ost.provide_count, 1u);

    /* Non-OOM failure sticks for the rest of the drag. */
    LNV_CHECK(!tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a_err, &got, &got_len));
    LNV_CHECK(!tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a_err, &got, &got_len));
    LNV_CHECK_EQ_U64(ost.provide_count, 2u);

    /* OOM retries on the next request. */
    LNV_CHECK(!tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a_oom, &got, &got_len));
    LNV_CHECK(tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a_oom, &got, &got_len));
    LNV_CHECK(got != NULL && got_len == 12u && memcmp(got, "ok-after-oom", 12u) == 0);
    free(got); got = NULL;
    LNV_CHECK_EQ_U64(ost.provide_count, 4u);

    /* Hover peek of text/uri-list does NOT call make_files; cancel does NOT call make_files. */
    LNV_CHECK(tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a.uri_list, &got, &got_len));
    LNV_CHECK(got != NULL && strstr((const char *)got, "lnv-drag-lazy.txt") != NULL);
    free(got); got = NULL;
    LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
    LNV_CHECK_OK(lnv_platform_cancel_drag(p, did));
    LNV_REQUIRE(tx11_wait_drag_complete_(p, did, &end));
    LNV_CHECK(!end.accepted && !end.dropped && !end.outside && !end.remove_source && end.result == LNV_OK);
    LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
    LNV_CHECK_EQ_U64(ost.release_count, 1u);

    /* 2. External MOVE on text offer -> remove_source == true, dropped == true, outside == true. */
    memset(&ost, 0, sizeof(ost));
    off = lnv_data_offer_default();
    off.types = k_text_types;
    off.type_count = 1u;
    off.provide = tx11_drag_offer_provide_;
    off.release = tx11_drag_offer_release_;
    off.user = &ost;
    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.offer = &off;
    LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
    lnv_x11_drag_dispatch_motion_for_test_(xstate, prx, pry, 2000ul);
    {
        long ml[5];
        TX11Xid owner_win = (TX11Xid)lnv_sdl_x11_drag_owner_win_(p);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.position, 1500, ml));
        tx11_send_cm_(&api, peer_dpy, owner_win, a.status, 32,
                      (long)peer_win, 1L, 0L, 0L, (long)a.act_move);
        tx11_pump_platform_(p, 30);
        lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 2050ul);
        LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.drop, 1500, ml));
        LNV_CHECK(tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a.utf8, &got, &got_len));
        LNV_CHECK(got != NULL && got_len == 10u && memcmp(got, "lazy-plain", 10u) == 0);
        free(got); got = NULL;
        tx11_send_cm_(&api, peer_dpy, owner_win, a.finished, 32,
                      (long)peer_win, 1L, (long)a.act_move, 0L, 0L);
    }
    LNV_REQUIRE(tx11_wait_drag_complete_(p, did, &end));
    LNV_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_MOVE && end.remove_source);
    LNV_CHECK(end.dropped && end.outside && end.result == LNV_OK);
    LNV_CHECK_EQ_U64(ost.provide_count, 1u);
    LNV_CHECK_EQ_U64(ost.release_count, 1u);

    /* 3. External MOVE on file offer: hover-peek then drop runs make_files ONCE before XdndDrop,
     * and remove_source == false for files; make_files error turns drop into LNV_ERR_IO. */
    {
        int sub;
        for (sub = 0; sub < 2; ++sub) {
            long ml[5];
            TX11Xid owner_win;
            memset(&ost, 0, sizeof(ost));
            ost.make_files_rc = (sub == 0) ? LNV_OK : LNV_ERR_IO;
            off = lnv_data_offer_default();
            off.types = k_file_types;
            off.type_count = 1u;
            off.provide = tx11_drag_offer_provide_;
            off.make_files = tx11_drag_offer_make_files_;
            off.release = tx11_drag_offer_release_;
            off.user = &ost;
            dd = lnv_drag_desc_default();
            dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
            dd.offer = &off;
            LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
            owner_win = (TX11Xid)lnv_sdl_x11_drag_owner_win_(p);
            lnv_x11_drag_dispatch_motion_for_test_(xstate, prx, pry, 3000ul);
            LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.position, 1500, ml));
            tx11_send_cm_(&api, peer_dpy, owner_win, a.status, 32,
                          (long)peer_win, 1L, 0L, 0L, (long)a.act_move);
            /* Peek text/uri-list while hovering: make_files must NOT run yet. */
            LNV_CHECK(tx11_peer_request_xdnd_(&api, peer_dpy, peer_win, p, a.selection, a.uri_list, &got, &got_len));
            free(got); got = NULL;
            LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
            /* Release: triggers make_files before XdndDrop. */
            lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 3050ul);
            if (sub == 0) {
                LNV_REQUIRE(tx11_wait_xdnd_cm_(&api, peer_dpy, p, a.drop, 1500, ml));
                LNV_CHECK_EQ_U64(ost.make_files_count, 1u);
                tx11_send_cm_(&api, peer_dpy, owner_win, a.finished, 32,
                              (long)peer_win, 1L, (long)a.act_move, 0L, 0L);
                LNV_REQUIRE(tx11_wait_drag_complete_(p, did, &end));
                LNV_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_MOVE && !end.remove_source);
                LNV_CHECK(end.dropped && end.outside && end.result == LNV_OK);
            } else {
                LNV_REQUIRE(tx11_wait_drag_complete_(p, did, &end));
                LNV_CHECK(!end.accepted && !end.remove_source && end.result == LNV_ERR_IO);
                LNV_CHECK_EQ_U64(ost.make_files_count, 1u);
            }
            LNV_CHECK_EQ_U64(ost.release_count, 1u);
        }
    }

    /* 4. Own-window session via desc.session directly: skips provide & make_files, outside == false,
     * allows own MOVE even when wire allowed_actions is COPY only. */
    {
        TX11DropCap cap;
        int session_tok = 99;
        memset(&cap, 0, sizeof(cap));
        cap.reply_action = LNV_DRAG_ACTION_MOVE;
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
        memset(&ost, 0, sizeof(ost));
        ost.make_files_rc = LNV_OK;
        off = lnv_data_offer_default();
        off.types = k_file_types;
        off.type_count = 1u;
        off.provide = tx11_drag_offer_provide_;
        off.make_files = tx11_drag_offer_make_files_;
        off.release = tx11_drag_offer_release_;
        off.user = &ost;
        dd = lnv_drag_desc_default();
        dd.allowed_actions = LNV_DRAG_ACTION_COPY;
        dd.offer = &off;
        dd.session = &session_tok;
        LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
        lnv_x11_drag_dispatch_motion_for_test_(xstate, rx, ry, 4000ul);
        tx11_pump_platform_(p, 60);
        LNV_CHECK(cap.over_count > 0u && cap.last_session == (void *)&session_tok);
        lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 4050ul);
        LNV_REQUIRE(tx11_wait_drag_complete_(p, did, &end));
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK(cap.last_session == (void *)&session_tok);
        LNV_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_COPY && !end.remove_source);
        LNV_CHECK(end.dropped && !end.outside && end.result == LNV_OK);
        LNV_CHECK_EQ_U64(ost.provide_count, 0u);
        LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
        LNV_CHECK_EQ_U64(ost.release_count, 1u);
        tx11_drop_cap_reset_(&cap);
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    }

    /* 5. Click-through window covering `w` must NOT be reported as covering it and must NOT
     * steal XDND hit-testing (XTranslateCoordinates respects XShape ShapeInput). */
    {
        LnvPlatformWindowDesc cwd = lnv_platform_window_desc_default();
        LnvPlatformWindow *cover = NULL;
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        bool ours = false;
        LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
        if (cx.window_click_through) {
            cwd.title = "x11-click-through-cover";
            cwd.width = 300;
            cwd.height = 240;
            cwd.flags = LNV_PLATFORM_WINDOW_BORDERLESS;
            LNV_REQUIRE(lnv_platform_window_create(p, &cwd, &cover) == LNV_OK);
            LNV_CHECK_OK(lnv_platform_window_set_position(cover, 0, 0));
            LNV_CHECK_OK(lnv_platform_window_raise(p, cover, NULL));
            tx11_pump_platform_(p, 60);
            LNV_CHECK(lnv_x11_window_covered_(w, lnv_vec2(60.0f, 60.0f), &ours));
            LNV_CHECK(ours);

            LNV_CHECK_OK(lnv_platform_window_set_click_through(p, cover, true));
            tx11_pump_platform_(p, 40);
            ours = false;
            LNV_CHECK(!lnv_x11_window_covered_(w, lnv_vec2(60.0f, 60.0f), &ours));
            LNV_CHECK(ours);

            /* Dragging over `w` through the click-through cover must still reach `w`. */
            {
                TX11DropCap cap;
                int session_tok = 101;
                memset(&cap, 0, sizeof(cap));
                cap.reply_action = LNV_DRAG_ACTION_COPY;
                LNV_CHECK_OK(lnv_platform_set_drop_handler(p, tx11_drop_cb_, &cap));
                memset(&ost, 0, sizeof(ost));
                off = lnv_data_offer_default();
                off.types = k_text_types;
                off.type_count = 1u;
                off.provide = tx11_drag_offer_provide_;
                off.release = tx11_drag_offer_release_;
                off.user = &ost;
                dd = lnv_drag_desc_default();
                dd.allowed_actions = LNV_DRAG_ACTION_COPY;
                dd.offer = &off;
                dd.session = &session_tok;
                LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
                lnv_x11_drag_dispatch_motion_for_test_(xstate, rx, ry, 5000ul);
                tx11_pump_platform_(p, 60);
                LNV_CHECK(cap.over_count > 0u && cap.last_window_id == w->id);
                LNV_CHECK_OK(lnv_platform_cancel_drag(p, did));
                LNV_REQUIRE(tx11_wait_drag_complete_(p, did, &end));
                tx11_drop_cap_reset_(&cap);
                LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
            }
            lnv_platform_window_destroy(cover);
        }
    }

    lnv_x11_drag_set_no_grab_for_test_(xstate, false);
    api.unmap_window(peer_dpy, peer_win);
    api.destroy_window(peer_dpy, peer_win);
    api.close_display(peer_dpy);
    lnv_platform_window_destroy(w);
    tx11_destroy_platform_(&tr, ctx, p);
}

LNV_TEST_SUITE(x11_transfer) = {
    {"conformance.platform.x11_transfer.clip_basic_and_lazy", test_x11_clip_basic_and_lazy},
    {"conformance.platform.x11_transfer.clip_incr_and_ki2062", test_x11_clip_incr_and_ki2062},
    {"conformance.platform.x11_transfer.clip_timeout_and_ki2061", test_x11_clip_timeout_and_ki2061},
    {"conformance.platform.x11_transfer.clip_flush_save_targets", test_x11_clip_flush_save_targets},
    {"conformance.platform.x11_transfer.clip_untrusted_peers", test_x11_clip_untrusted_peers},
    {"conformance.platform.x11_transfer.drop_basic_and_incr", test_x11_drop_basic_and_incr},
    {"conformance.platform.x11_transfer.drop_files_and_legacy", test_x11_drop_files_and_legacy},
    {"conformance.platform.x11_transfer.drop_untrusted_peers", test_x11_drop_untrusted_peers},
    {"conformance.platform.x11_transfer.clip_old_clear", test_x11_clip_old_clear},
    {"conformance.platform.x11_transfer.clip_changed_event", test_x11_clip_changed_event},
    {"conformance.platform.x11_transfer.clip_late_answers", test_x11_clip_late_answers},
    {"conformance.platform.x11_transfer.clip_incr_limit", test_x11_clip_incr_limit},
    {"conformance.platform.x11_transfer.drop_move_only_files", test_x11_drop_move_only_files},
    {"conformance.platform.x11_transfer.drop_foreign_answers", test_x11_drop_foreign_answers},
    {"conformance.platform.x11_transfer.own_drag_moved", test_x11_own_drag_moved},
    {"conformance.platform.x11_transfer.idle_window_wakeup", test_x11_idle_window_wakeup},
    {"conformance.platform.x11_transfer.clip_timestamp_server_time", test_x11_clip_timestamp_server_time},
    {"conformance.platform.x11_transfer.drag_out_offer_and_session", test_x11_drag_out_offer_and_session},
};
LNV_TEST_SUITE_COUNT(x11_transfer);

#else
LNV_TEST_SUITE(x11_transfer) = {
    {NULL, NULL},
};
const size_t lnv_suite_x11_transfer_count = 0u;
#endif
