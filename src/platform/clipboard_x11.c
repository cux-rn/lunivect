/*
 * Lunivect Platform - native Linux X11 CLIPBOARD implementation (RFC-0040 §7, KI-2061, KI-2062).
 * SPDX-License-Identifier: MIT
 *
 * Bypasses SDL3's X11 clipboard completely on X11: supports INCR sending up to 64 MiB (KI-2062),
 * INCR receiving with 5s idle / 30s total / anti-drip protection without ever stealing CLIPBOARD
 * ownership on timeout (KI-2061), SAVE_TARGETS handoff on flush/destroy, and decoupled hook slots
 * for clipboard_offer_x11.c so programs not using lazy offers or async reads never link them.
 */
#include "x11_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include "transfer_unix.h"

#include <SDL3/SDL.h>

#include <poll.h>
#include <string.h>

typedef struct LnvX11ClipItem_ {
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvX11CAtom_ atom;
    uint8_t *data;
    size_t size;
} LnvX11ClipItem_;

typedef struct LnvX11ClipSync_ {
    bool active;
    bool done;
    bool in_incr;
    LnvX11CAtom_ target;
    LnvX11CAtom_ prop;
    LnvX11CAtom_ actual_type;
    int actual_format;
    LnvResult result;
    LnvUnixRecvBuf_ buf;
} LnvX11ClipSync_;

typedef struct LnvX11Clip_ {
    LnvPlatform *p;
    const LnvX11CApi_ *api;
    void *dpy;
    LnvX11Xid_ win;
    size_t max_chunk;
    unsigned long own_time;

    LnvX11CAtom_ a_clip;
    LnvX11CAtom_ a_targets;
    LnvX11CAtom_ a_timestamp;
    LnvX11CAtom_ a_multiple;
    LnvX11CAtom_ a_atom_pair;
    LnvX11CAtom_ a_incr;
    LnvX11CAtom_ a_utf8;
    LnvX11CAtom_ a_text_plain_utf8;
    LnvX11CAtom_ a_text_plain;
    LnvX11CAtom_ a_text;
    LnvX11CAtom_ a_clip_mgr;
    LnvX11CAtom_ a_save_targets;
    LnvX11CAtom_ a_prop_save;
    LnvX11CAtom_ a_prop_ts;

    LnvX11ClipItem_ *items;
    uint32_t item_count;
    bool owns_eager;

    LnvX11CIncrOut_ *incr_out;
    LnvX11ClipSync_ sync_req;
    uint32_t sync_turn;

    bool save_waiting;
    bool save_done;
    bool save_ok;

    LnvX11ClipHooks_ hooks;
} LnvX11Clip_;

static bool lnv_x11_clip_we_own_(const LnvX11Clip_ *c)
{
    return c->api->get_selection_owner(c->dpy, c->a_clip) == c->win;
}

static void lnv_x11_clip_free_eager_(LnvX11Clip_ *c)
{
    uint32_t i;
    if (c->items != NULL) {
        for (i = 0u; i < c->item_count; ++i) {
            if (c->items[i].data != NULL && c->items[i].size > 0u) {
                lnv_free(c->p->allocator, c->items[i].data, c->items[i].size, 1u);
            }
        }
        lnv_free(c->p->allocator, c->items, (size_t)c->item_count * sizeof(LnvX11ClipItem_), LNV_ALIGNOF(LnvX11ClipItem_));
        c->items = NULL;
    }
    c->item_count = 0u;
    c->owns_eager = false;
}

static bool lnv_x11_clip_is_plain_atom_(const LnvX11Clip_ *c, LnvX11CAtom_ a)
{
    return a == c->a_utf8 || a == c->a_text_plain_utf8 || a == c->a_text_plain ||
           a == LNV_X11C_XA_STRING_ || a == c->a_text;
}

static const LnvX11ClipItem_ *lnv_x11_clip_find_eager_by_canon_(const LnvX11Clip_ *c, const char *canon)
{
    uint32_t i;
    const bool want_plain = lnv_platform_mime_is_plain_utf8_(canon);
    for (i = 0u; i < c->item_count; ++i) {
        if (strcmp(c->items[i].canon, canon) == 0) return &c->items[i];
    }
    if (want_plain) {
        for (i = 0u; i < c->item_count; ++i) {
            if (lnv_platform_mime_is_plain_utf8_(c->items[i].canon)) return &c->items[i];
        }
    }
    return NULL;
}

static const LnvX11ClipItem_ *lnv_x11_clip_find_eager_by_atom_(const LnvX11Clip_ *c, LnvX11CAtom_ target)
{
    uint32_t i;
    for (i = 0u; i < c->item_count; ++i) {
        if (c->items[i].atom == target) return &c->items[i];
    }
    if (lnv_x11_clip_is_plain_atom_(c, target)) {
        for (i = 0u; i < c->item_count; ++i) {
            if (lnv_platform_mime_is_plain_utf8_(c->items[i].canon)) return &c->items[i];
        }
    }
    return NULL;
}

static void lnv_x11_clip_send_notify_(const LnvX11Clip_ *c, const LnvX11CSelReqEvent_ *req, LnvX11CAtom_ prop)
{
    LnvX11CEvent_ rep;
    LnvX11ErrorHandlerFn_ prev;
    memset(&rep, 0, sizeof(rep));
    rep.xselection.type = LNV_X11C_SELECTION_NOTIFY_;
    rep.xselection.display = c->dpy;
    rep.xselection.requestor = req->requestor;
    rep.xselection.selection = req->selection;
    rep.xselection.target = req->target;
    rep.xselection.property = prop;
    rep.xselection.time = req->time;
    prev = lnv_x11c_trap_begin_(c->api);
    (void)c->api->send_event(c->dpy, req->requestor, 0, LNV_X11C_NO_EVENT_MASK_, &rep);
    (void)lnv_x11c_trap_end_(c->api, c->dpy, prev);
}

static uint32_t lnv_x11_clip_collect_data_atoms_(LnvX11Clip_ *c, LnvX11CAtom_ *out, uint32_t cap)
{
    uint32_t n = 0u, i;
    bool has_plain = false;
    if (c->hooks.has_offer != NULL && c->hooks.has_offer(c->p) && c->hooks.list_offer_atoms != NULL) {
        n = c->hooks.list_offer_atoms(c->p, out, cap);
        for (i = 0u; i < n; ++i) {
            if (lnv_x11_clip_is_plain_atom_(c, out[i])) has_plain = true;
        }
    } else if (c->owns_eager) {
        for (i = 0u; i < c->item_count && n < cap; ++i) {
            out[n++] = c->items[i].atom;
            if (lnv_platform_mime_is_plain_utf8_(c->items[i].canon)) has_plain = true;
        }
    }
    if (has_plain) {
        const LnvX11CAtom_ aliases[5] = {
            c->a_utf8, c->a_text_plain_utf8, c->a_text_plain, LNV_X11C_XA_STRING_, c->a_text
        };
        uint32_t ai, k;
        for (ai = 0u; ai < 5u && n < cap; ++ai) {
            bool dup = false;
            for (k = 0u; k < n; ++k) {
                if (out[k] == aliases[ai]) {
                    dup = true;
                    break;
                }
            }
            if (!dup && aliases[ai] != 0ul) out[n++] = aliases[ai];
        }
    }
    return n;
}

static bool lnv_x11_clip_serve_one_(LnvX11Clip_ *c, const LnvX11CSelReqEvent_ *req, LnvX11CAtom_ target, LnvX11CAtom_ prop,
                                    bool send_notify)
{
    LnvX11ErrorHandlerFn_ prev;
    bool err;

    if (req->requestor == 0ul || prop == 0ul) return false;

    if (target == c->a_targets) {
        LnvX11CAtom_ list[LNV_TRANSFER_MAX_TYPES + 16u];
        uint32_t n = 0u;
        list[n++] = c->a_targets;
        list[n++] = c->a_timestamp;
        list[n++] = c->a_multiple;
        list[n++] = c->a_save_targets;
        n += lnv_x11_clip_collect_data_atoms_(c, list + n, (uint32_t)(sizeof(list) / sizeof(list[0])) - n);
        prev = lnv_x11c_trap_begin_(c->api);
        (void)c->api->change_property(c->dpy, req->requestor, prop, LNV_X11C_XA_ATOM_, 32, LNV_X11C_PROP_REPLACE_,
                                      (const unsigned char *)list, (int)n);
        err = lnv_x11c_trap_end_(c->api, c->dpy, prev);
        if (send_notify) lnv_x11_clip_send_notify_(c, req, err ? 0ul : prop);
        return !err;
    }

    if (target == c->a_timestamp) {
        unsigned long ts = c->own_time;
        prev = lnv_x11c_trap_begin_(c->api);
        (void)c->api->change_property(c->dpy, req->requestor, prop, LNV_X11C_XA_INTEGER_, 32, LNV_X11C_PROP_REPLACE_,
                                      (const unsigned char *)&ts, 1);
        err = lnv_x11c_trap_end_(c->api, c->dpy, prev);
        if (send_notify) lnv_x11_clip_send_notify_(c, req, err ? 0ul : prop);
        return !err;
    }

    {
        uint8_t *bytes = NULL;
        size_t len = 0u, cap = 0u;
        LnvX11CAtom_ out_type = target;
        bool need_free = false;
        bool ok = false;

        if (c->hooks.has_offer != NULL && c->hooks.has_offer(c->p) && c->hooks.provide_atom != NULL) {
            if (!c->p->in_provide) {
                ok = c->hooks.provide_atom(c->p, target, &bytes, &len, &cap, &out_type, &need_free);
                /* Wake idle main loop after lazy provide callback (KI-1326). */
                if (c->p->be != NULL && c->p->be->wake != NULL) c->p->be->wake(c->p);
            }
        } else if (c->owns_eager) {
            const LnvX11ClipItem_ *it = lnv_x11_clip_find_eager_by_atom_(c, target);
            if (it != NULL) {
                bytes = it->data;
                len = it->size;
                out_type = target;
                ok = true;
            }
        }

        if (!ok) {
            if (send_notify) lnv_x11_clip_send_notify_(c, req, 0ul);
            return false;
        }

        if (len > c->max_chunk) {
            bool started = lnv_x11c_incr_start_(c->p->allocator, &c->incr_out, c->api, c->dpy, c->a_incr, req, prop,
                                                out_type, bytes, len, c->max_chunk, lnv_time_now_ns(), send_notify);
            if (need_free && bytes != NULL) lnv_free(c->p->allocator, bytes, cap, 1u);
            if (started && c->p->be != NULL && c->p->be->wake != NULL) c->p->be->wake(c->p);
            if (!started && send_notify) lnv_x11_clip_send_notify_(c, req, 0ul);
            return started;
        }

        {
            static const unsigned char empty = 0u;
            prev = lnv_x11c_trap_begin_(c->api);
            (void)c->api->change_property(c->dpy, req->requestor, prop, out_type, 8, LNV_X11C_PROP_REPLACE_,
                                          (const unsigned char *)(len > 0u ? bytes : &empty), (int)len);
            err = lnv_x11c_trap_end_(c->api, c->dpy, prev);
        }
        if (need_free && bytes != NULL) lnv_free(c->p->allocator, bytes, cap, 1u);
        if (send_notify) lnv_x11_clip_send_notify_(c, req, err ? 0ul : prop);
        return !err;
    }
}

static void lnv_x11_clip_handle_sel_req_(LnvX11Clip_ *c, const LnvX11CSelReqEvent_ *req)
{
    LnvX11CAtom_ prop = req->property != 0ul ? req->property : req->target;
    if (req->owner != c->win || req->selection != c->a_clip) return;
    if (req->requestor == 0ul) return;

    if (req->target == c->a_multiple) {
        LnvX11CAtom_ at = 0ul;
        int af = 0;
        unsigned long nitems = 0ul, after = 0ul;
        unsigned char *raw = NULL;
        LnvX11ErrorHandlerFn_ prev;
        bool err;
        if (req->property == 0ul) {
            lnv_x11_clip_send_notify_(c, req, 0ul);
            return;
        }
        prev = lnv_x11c_trap_begin_(c->api);
        (void)c->api->get_window_property(c->dpy, req->requestor, req->property, 0L,
                                          (long)(LNV_TRANSFER_MAX_TYPES * 4u), 0, LNV_X11C_ANY_PROP_TYPE_,
                                          &at, &af, &nitems, &after, &raw);
        err = lnv_x11c_trap_end_(c->api, c->dpy, prev);
        if (!err && raw != NULL && af == 32 && (at == c->a_atom_pair || at == LNV_X11C_XA_ATOM_) && nitems >= 2u) {
            LnvX11CAtom_ *pairs = (LnvX11CAtom_ *)(void *)raw;
            unsigned long count = nitems & ~1UL;
            unsigned long i;
            if (count > (unsigned long)(LNV_TRANSFER_MAX_TYPES * 2u)) count = (unsigned long)(LNV_TRANSFER_MAX_TYPES * 2u);
            for (i = 0ul; i < count; i += 2ul) {
                if (pairs[i] == 0ul || pairs[i + 1ul] == 0ul || pairs[i] == c->a_multiple ||
                    !lnv_x11_clip_serve_one_(c, req, pairs[i], pairs[i + 1ul], false)) {
                    pairs[i + 1ul] = 0ul;
                }
            }
            prev = lnv_x11c_trap_begin_(c->api);
            (void)c->api->change_property(c->dpy, req->requestor, req->property, at, 32, LNV_X11C_PROP_REPLACE_,
                                          (const unsigned char *)pairs, (int)count);
            (void)lnv_x11c_trap_end_(c->api, c->dpy, prev);
            c->api->xfree(raw);
            lnv_x11_clip_send_notify_(c, req, req->property);
            return;
        }
        if (raw != NULL) c->api->xfree(raw);
        lnv_x11_clip_send_notify_(c, req, 0ul);
        return;
    }

    (void)lnv_x11_clip_serve_one_(c, req, req->target, prop, true);
}

static void lnv_x11_clip_sync_read_prop_(LnvX11Clip_ *c, LnvX11ClipSync_ *sr, int64_t now_ns)
{
    LnvX11CAtom_ at = 0ul;
    int af = 0;
    unsigned long nitems = 0ul, after = 0ul;
    unsigned char *data = NULL;
    const long max_words = (long)(LNV_TRANSFER_MAX_BYTES / 4u);
    int rc = c->api->get_window_property(c->dpy, c->win, sr->prop, 0L, max_words, 1, LNV_X11C_ANY_PROP_TYPE_,
                                         &at, &af, &nitems, &after, &data);
    (void)c->api->flush(c->dpy);
    if (rc != 0) {
        if (data != NULL) c->api->xfree(data);
        sr->result = LNV_ERR_IO;
        sr->done = true;
        return;
    }
    if (!sr->in_incr && at == c->a_incr) {
        uint64_t claimed = (af == 32 && nitems >= 1ul && data != NULL) ? (uint64_t)(*(const unsigned long *)(const void *)data) : 0u;
        LnvResult hr;
        if (data != NULL) c->api->xfree(data);
        hr = lnv_unix_recv_incr_hint_(&sr->buf, claimed, now_ns);
        if (hr != LNV_OK) {
            sr->result = hr;
            sr->done = true;
        } else {
            sr->in_incr = true;
        }
        return;
    }
    if (after > 0ul) {
        if (data != NULL) c->api->xfree(data);
        (void)c->api->delete_property(c->dpy, c->win, sr->prop);
        (void)c->api->flush(c->dpy);
        sr->result = LNV_ERR_LIMIT_EXCEEDED;
        sr->done = true;
        return;
    }
    {
        size_t elem_sz = (af == 32) ? sizeof(unsigned long) : ((af == 16) ? 2u : 1u);
        size_t bytes = (size_t)nitems * elem_sz;
        if (sr->in_incr) {
            if (at == 0ul) {                                  /* it is gone already: the end has a type and no length */
                if (data != NULL) c->api->xfree(data);
                return;
            }
            if (nitems == 0ul) {
                if (data != NULL) c->api->xfree(data);
                sr->actual_type = at;
                sr->actual_format = af;
                sr->result = LNV_OK;
                sr->done = true;
                return;
            }
            {
                LnvResult ar = lnv_unix_recv_append_(&sr->buf, (const uint8_t *)data, bytes, now_ns);
                if (data != NULL) c->api->xfree(data);
                if (ar != LNV_OK) {
                    sr->result = ar;
                    sr->done = true;
                }
            }
            return;
        }
        sr->actual_type = at;
        sr->actual_format = af;
        if (bytes > 0u && data != NULL) {
            LnvResult ar = lnv_unix_recv_append_(&sr->buf, (const uint8_t *)data, bytes, now_ns);
            c->api->xfree(data);
            sr->result = ar;
        } else {
            if (data != NULL) c->api->xfree(data);
            sr->result = LNV_OK;
        }
        sr->done = true;
    }
}

static bool lnv_x11_clip_hook_(void *user, const void *xevent)
{
    LnvX11Clip_ *c = (LnvX11Clip_ *)user;
    const LnvX11CEvent_ *ev = (const LnvX11CEvent_ *)xevent;
    if (c == NULL || ev == NULL) return true;

    if (ev->type == LNV_X11C_SELECTION_CLEAR_ &&
        ev->xselectionclear.window == c->win &&
        ev->xselectionclear.selection == c->a_clip) {
        /* It may have waited in the queue since before the last thing we copied, and anybody may send one. */
        if (lnv_x11_clip_we_own_(c)) return false;
        lnv_x11_clip_free_eager_(c);
        if (c->hooks.on_clear != NULL) {
            c->hooks.on_clear(c->p);
            if (c->p->be != NULL && c->p->be->wake != NULL) c->p->be->wake(c->p);
        }
        return false;
    }

    if (ev->type == LNV_X11C_SELECTION_REQUEST_ &&
        ev->xselectionrequest.owner == c->win &&
        ev->xselectionrequest.selection == c->a_clip) {
        lnv_x11_clip_handle_sel_req_(c, &ev->xselectionrequest);
        return false;
    }

    if (ev->type == LNV_X11C_SELECTION_NOTIFY_ && ev->xselection.requestor == c->win) {
        if (c->save_waiting && ev->xselection.selection == c->a_clip_mgr &&
            ev->xselection.target == c->a_save_targets) {
            c->save_ok = (ev->xselection.property != 0ul);
            c->save_done = true;
            return false;
        }
        if (c->sync_req.active && !c->sync_req.done && ev->xselection.selection == c->a_clip &&
            (ev->xselection.property == c->sync_req.prop ||
             (ev->xselection.property == 0ul && ev->xselection.target == c->sync_req.target))) {
            if (ev->xselection.property == 0ul) {
                c->sync_req.result = LNV_ERR_NOT_FOUND;
                c->sync_req.done = true;
            } else {
                lnv_x11_clip_sync_read_prop_(c, &c->sync_req, lnv_time_now_ns());
            }
            return false;
        }
        if (c->hooks.on_async_sel_notify != NULL && c->hooks.on_async_sel_notify(c->p, &ev->xselection)) {
            return false;
        }
        return false;
    }

    if (ev->type == LNV_X11C_PROPERTY_NOTIFY_) {
        if (lnv_x11c_incr_on_prop_(c->p->allocator, &c->incr_out, c->api, c->dpy, &ev->xproperty, lnv_time_now_ns())) {
            return false;
        }
        if (ev->xproperty.window == c->win && ev->xproperty.state == LNV_X11C_PROP_NEW_VALUE_) {
            if (c->sync_req.active && !c->sync_req.done && c->sync_req.in_incr &&
                ev->xproperty.atom == c->sync_req.prop) {
                lnv_x11_clip_sync_read_prop_(c, &c->sync_req, lnv_time_now_ns());
                return false;
            }
            if (c->hooks.on_async_prop_notify != NULL && c->hooks.on_async_prop_notify(c->p, &ev->xproperty)) {
                return false;
            }
            return false;
        }
    }

    return true;
}

static LnvX11Clip_ *lnv_x11_clip_ensure_(LnvPlatform *p)
{
    LnvX11Clip_ *c = (LnvX11Clip_ *)p->x11_clip;
    const LnvX11CApi_ *api;
    void *dpy;
    if (c != NULL) return c;
    api = lnv_x11c_api_();
    dpy = lnv_x11c_sdl_display_();
    if (api == NULL || dpy == NULL) return NULL;
    c = (LnvX11Clip_ *)lnv_alloc(p->allocator, sizeof(*c), LNV_ALIGNOF(LnvX11Clip_));
    if (c == NULL) return NULL;
    memset(c, 0, sizeof(*c));
    c->p = p;
    c->api = api;
    c->dpy = dpy;
    c->max_chunk = lnv_x11c_max_chunk_(api, dpy);
    c->a_clip = api->intern_atom(dpy, "CLIPBOARD", 0);
    c->a_targets = api->intern_atom(dpy, "TARGETS", 0);
    c->a_timestamp = api->intern_atom(dpy, "TIMESTAMP", 0);
    c->a_multiple = api->intern_atom(dpy, "MULTIPLE", 0);
    c->a_atom_pair = api->intern_atom(dpy, "ATOM_PAIR", 0);
    c->a_incr = api->intern_atom(dpy, "INCR", 0);
    c->a_utf8 = api->intern_atom(dpy, "UTF8_STRING", 0);
    c->a_text_plain_utf8 = api->intern_atom(dpy, "text/plain;charset=utf-8", 0);
    c->a_text_plain = api->intern_atom(dpy, "text/plain", 0);
    c->a_text = api->intern_atom(dpy, "TEXT", 0);
    c->a_clip_mgr = api->intern_atom(dpy, "CLIPBOARD_MANAGER", 0);
    c->a_save_targets = api->intern_atom(dpy, "SAVE_TARGETS", 0);
    c->a_prop_save = api->intern_atom(dpy, "LNV_CLIP_SAVE", 0);
    c->a_prop_ts = api->intern_atom(dpy, "LNV_CLIP_TS", 0);
    c->win = lnv_x11c_create_helper_win_(api, dpy, LNV_X11C_PROP_CHANGE_MASK_);
    if (c->win == 0ul || c->a_clip == 0ul || c->a_targets == 0ul || c->a_incr == 0ul) {
        if (c->win != 0ul) (void)api->destroy_window(dpy, c->win);
        lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvX11Clip_));
        return NULL;
    }
    p->x11_clip = c;
    lnv_x11_hook_set_(LNV_X11_HOOK_CLIP_, lnv_x11_clip_hook_, c);
    return c;
}

static int lnv_x11_clip_ts_pred_(void *dpy, LnvX11CEvent_ *ev, char *arg)
{
    const LnvX11Clip_ *c = (const LnvX11Clip_ *)(const void *)arg;
    LNV_UNUSED(dpy);
    return ev->type == LNV_X11C_PROPERTY_NOTIFY_ &&
           ev->xproperty.window == c->win &&
           ev->xproperty.atom == c->a_prop_ts &&
           ev->xproperty.state == LNV_X11C_PROP_NEW_VALUE_ ? 1 : 0;
}

/* ICCCM §2.1: obtain the current X server timestamp via a zero-length PropertyNotify round-trip on our
 * helper window, then pass that server timestamp to XSetSelectionOwner and store it for TIMESTAMP replies (KI-2403 #3).
 * Uses XSync + XCheckIfEvent instead of SDL_PumpEvents() so clipboard_set_data never pumps unrelated
 * X11/SDL events (e.g. XFixesSelectionNotify -> SDL_FORMATS) re-entrantly. */
static unsigned long lnv_x11_clip_server_time_(LnvX11Clip_ *c)
{
    static const unsigned char empty = 0u;
    LnvX11CEvent_ ev;
    LnvX11ErrorHandlerFn_ prev;
    bool err;
    if (c->a_prop_ts == 0ul || c->win == 0ul || c->api->check_if_event == NULL) return LNV_X11C_CURRENT_TIME_;
    while (c->api->check_if_event(c->dpy, &ev, lnv_x11_clip_ts_pred_, (char *)(void *)c) != 0) {
    }
    prev = lnv_x11c_trap_begin_(c->api);
    (void)c->api->change_property(c->dpy, c->win, c->a_prop_ts, LNV_X11C_XA_INTEGER_, 8,
                                  LNV_X11C_PROP_REPLACE_, &empty, 0);
    err = lnv_x11c_trap_end_(c->api, c->dpy, prev);
    if (!err && c->api->check_if_event(c->dpy, &ev, lnv_x11_clip_ts_pred_, (char *)(void *)c) != 0) {
        return ev.xproperty.time;
    }
    return LNV_X11C_CURRENT_TIME_;
}

static bool lnv_x11_clip_acquire_(LnvX11Clip_ *c)
{
    unsigned long ts = lnv_x11_clip_server_time_(c);
    (void)c->api->set_selection_owner(c->dpy, c->a_clip, c->win, ts);
    (void)c->api->sync(c->dpy, 0);
    if (!lnv_x11_clip_we_own_(c)) return false;
    c->own_time = ts;
    return true;
}

/* Synchronous request on our private window, never stealing CLIPBOARD on timeout (KI-2061). */
static LnvResult lnv_x11_clip_request_sync_(LnvX11Clip_ *c, LnvX11CAtom_ target, uint8_t **out_data, size_t *out_len,
                                            size_t *out_cap, LnvX11CAtom_ *out_type, int *out_fmt)
{
    LnvX11ClipSync_ *sr = &c->sync_req;
    int64_t now = lnv_time_now_ns();
    int fd = c->api->connection_number(c->dpy);
    LnvResult r;

    *out_data = NULL;
    *out_len = 0u;
    if (out_cap != NULL) *out_cap = 0u;
    if (out_type != NULL) *out_type = 0ul;
    if (out_fmt != NULL) *out_fmt = 0;

    if (sr->active) return LNV_ERR_BUSY;
    if (c->api->get_selection_owner(c->dpy, c->a_clip) == 0ul) return LNV_ERR_NOT_FOUND;

    memset(sr, 0, sizeof(*sr));
    sr->active = true;
    sr->target = target;
    sr->prop = lnv_x11c_answer_prop_(c->api, c->dpy, 'S', &c->sync_turn);
    lnv_unix_recv_init_(&sr->buf, c->p->allocator, now, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);

    (void)c->api->delete_property(c->dpy, c->win, sr->prop);
    (void)c->api->convert_selection(c->dpy, c->a_clip, target, sr->prop, c->win, LNV_X11C_CURRENT_TIME_);
    (void)c->api->flush(c->dpy);

    while (!sr->done) {
        struct pollfd pfd;
        SDL_PumpEvents();
        if (sr->done) break;
        now = lnv_time_now_ns();
        lnv_x11c_incr_pump_(c->p->allocator, &c->incr_out, now);
        if (lnv_unix_recv_expired_(&sr->buf, now)) {
            sr->result = LNV_ERR_TIMEOUT;
            sr->done = true;
            break;
        }
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        (void)poll(&pfd, 1, 20);
    }

    r = sr->result;
    if (out_type != NULL) *out_type = sr->actual_type;
    if (out_fmt != NULL) *out_fmt = sr->actual_format;
    if (r == LNV_OK) {
        size_t cap = 0u;
        lnv_unix_recv_take_(&sr->buf, out_data, out_len, &cap);
        if (out_cap != NULL) *out_cap = cap;
    } else {
        (void)c->api->delete_property(c->dpy, c->win, sr->prop);
        (void)c->api->flush(c->dpy);
        lnv_unix_recv_free_(&sr->buf);
    }
    sr->active = false;
    return r;
}

static LnvResult lnv_x11_clip_query_targets_(LnvX11Clip_ *c, LnvUnixTypeList_ *list)
{
    uint8_t *raw = NULL;
    size_t len = 0u, cap = 0u;
    LnvX11CAtom_ at = 0ul;
    int af = 0;
    LnvResult r;
    lnv_unix_types_init_(list);

    if (lnv_x11_clip_we_own_(c)) {
        LnvX11CAtom_ atoms[LNV_TRANSFER_MAX_TYPES + 16u];
        uint32_t n = lnv_x11_clip_collect_data_atoms_(c, atoms, (uint32_t)(sizeof(atoms) / sizeof(atoms[0])));
        uint32_t i;
        for (i = 0u; i < n; ++i) {
            LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(c->api);
            char *name = c->api->get_atom_name(c->dpy, atoms[i]);
            bool err = lnv_x11c_trap_end_(c->api, c->dpy, prev);
            if (!err && name != NULL) (void)lnv_unix_types_add_(list, (uint64_t)atoms[i], name, false);
            if (name != NULL) c->api->xfree(name);
        }
        return LNV_OK;
    }

    r = lnv_x11_clip_request_sync_(c, c->a_targets, &raw, &len, &cap, &at, &af);
    if (r != LNV_OK) return r;
    if (raw != NULL && at == LNV_X11C_XA_ATOM_ && af == 32) {
        const LnvX11CAtom_ *atoms = (const LnvX11CAtom_ *)(const void *)raw;
        size_t count = len / sizeof(LnvX11CAtom_);
        size_t i;
        if (count > LNV_UNIX_MAX_RAW_TYPES_) count = LNV_UNIX_MAX_RAW_TYPES_;
        for (i = 0u; i < count; ++i) {
            LnvX11ErrorHandlerFn_ prev;
            char *name;
            bool err;
            if (atoms[i] == 0ul) continue;
            prev = lnv_x11c_trap_begin_(c->api);
            name = c->api->get_atom_name(c->dpy, atoms[i]);
            err = lnv_x11c_trap_end_(c->api, c->dpy, prev);
            if (!err && name != NULL) (void)lnv_unix_types_add_(list, (uint64_t)atoms[i], name, false);
            if (name != NULL) c->api->xfree(name);
        }
    }
    if (raw != NULL) lnv_free(c->p->allocator, raw, cap, 1u);
    return LNV_OK;
}

static LnvResult lnv_x11_clip_read_own_(LnvX11Clip_ *c, const char *canon, uint8_t **out_data, size_t *out_size,
                                        size_t *out_cap, bool *out_found)
{
    *out_found = false;
    *out_data = NULL;
    *out_size = 0u;
    if (out_cap != NULL) *out_cap = 0u;
    if (c->hooks.has_offer != NULL && c->hooks.has_offer(c->p) && c->hooks.provide_atom != NULL) {
        LnvX11CAtom_ atom = lnv_platform_mime_is_plain_utf8_(canon) ? c->a_utf8 : c->api->intern_atom(c->dpy, canon, 0);
        uint8_t *bytes = NULL;
        size_t len = 0u, cap = 0u;
        LnvX11CAtom_ ot = 0ul;
        bool nf = false;
        if (!c->hooks.provide_atom(c->p, atom, &bytes, &len, &cap, &ot, &nf)) return LNV_ERR_NOT_FOUND;
        *out_found = true;
        if (len == 0u) {
            if (nf && bytes != NULL) lnv_free(c->p->allocator, bytes, cap, 1u);
            return LNV_OK;
        }
        if (nf) {
            *out_data = bytes;
            *out_size = len;
            if (out_cap != NULL) *out_cap = cap;
            return LNV_OK;
        }
        {
            uint8_t *cp = (uint8_t *)lnv_alloc(c->p->allocator, len, 1u);
            if (cp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(cp, bytes, len);
            *out_data = cp;
            *out_size = len;
            if (out_cap != NULL) *out_cap = len;
            return LNV_OK;
        }
    }
    if (c->owns_eager) {
        const LnvX11ClipItem_ *it = lnv_x11_clip_find_eager_by_canon_(c, canon);
        if (it == NULL) return LNV_ERR_NOT_FOUND;
        *out_found = true;
        if (it->size == 0u) return LNV_OK;
        {
            uint8_t *cp = (uint8_t *)lnv_alloc(c->p->allocator, it->size, 1u);
            if (cp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(cp, it->data, it->size);
            *out_data = cp;
            *out_size = it->size;
            if (out_cap != NULL) *out_cap = it->size;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

/* ---- Public internal entry points called by backend_sdl3.c --------------------------------- */

LnvResult lnv_x11_clip_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    LnvX11ClipItem_ *next_items;
    uint32_t i;
    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: X11 display unavailable");

    next_items = (LnvX11ClipItem_ *)lnv_alloc(p->allocator, (size_t)count * sizeof(LnvX11ClipItem_), LNV_ALIGNOF(LnvX11ClipItem_));
    if (next_items == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: out of memory");
    memset(next_items, 0, (size_t)count * sizeof(LnvX11ClipItem_));

    for (i = 0u; i < count; ++i) {
        if (!lnv_platform_mime_canonicalize_(items[i].mime_type, next_items[i].canon, NULL)) {
            uint32_t k;
            for (k = 0u; k < i; ++k) {
                if (next_items[k].data != NULL) lnv_free(p->allocator, next_items[k].data, next_items[k].size, 1u);
            }
            lnv_free(p->allocator, next_items, (size_t)count * sizeof(LnvX11ClipItem_), LNV_ALIGNOF(LnvX11ClipItem_));
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_clipboard_set_data: invalid MIME");
        }
        next_items[i].atom = c->api->intern_atom(c->dpy, next_items[i].canon, 0);
        next_items[i].size = items[i].size;
        if (items[i].size > 0u) {
            next_items[i].data = (uint8_t *)lnv_alloc(p->allocator, items[i].size, 1u);
            if (next_items[i].data == NULL) {
                uint32_t k;
                for (k = 0u; k < i; ++k) {
                    if (next_items[k].data != NULL) lnv_free(p->allocator, next_items[k].data, next_items[k].size, 1u);
                }
                lnv_free(p->allocator, next_items, (size_t)count * sizeof(LnvX11ClipItem_), LNV_ALIGNOF(LnvX11ClipItem_));
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: out of memory");
            }
            memcpy(next_items[i].data, items[i].data, items[i].size);
        }
    }

    if (!lnv_x11_clip_acquire_(c)) {
        for (i = 0u; i < count; ++i) {
            if (next_items[i].data != NULL) lnv_free(p->allocator, next_items[i].data, next_items[i].size, 1u);
        }
        lnv_free(p->allocator, next_items, (size_t)count * sizeof(LnvX11ClipItem_), LNV_ALIGNOF(LnvX11ClipItem_));
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: XSetSelectionOwner failed");
    }

    lnv_x11_clip_free_eager_(c);
    if (c->hooks.on_clear != NULL) c->hooks.on_clear(p);
    c->items = next_items;
    c->item_count = count;
    c->owns_eager = true;
    return LNV_OK;
}

LnvResult lnv_x11_clip_set_text_(LnvPlatform *p, const char *utf8)
{
    size_t len = strlen(utf8);
    LnvClipboardItem item;
    item.mime_type = "text/plain";
    item.data = len > 0u ? (const uint8_t *)utf8 : NULL;
    item.size = len;
    return lnv_x11_clip_set_data_(p, &item, 1u);
}

LnvResult lnv_x11_clip_get_text_(LnvPlatform *p, LnvStrBuf *out)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    uint8_t *raw = NULL;
    size_t raw_len = 0u, raw_cap = 0u;
    LnvUnixTypeKind_ kind = LNV_UNIX_TYPE_TEXT_UTF8_;
    LnvResult r;

    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_text: X11 display unavailable");

    if (lnv_x11_clip_we_own_(c)) {
        bool found = false;
        r = lnv_x11_clip_read_own_(c, "text/plain", &raw, &raw_len, &raw_cap, &found);
        if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: failed");
    } else {
        LnvUnixTypeList_ list;
        const LnvUnixTypeEntry_ *best = NULL;
        LnvX11CAtom_ at = 0ul;
        int af = 0;
        r = lnv_x11_clip_query_targets_(c, &list);
        if (r == LNV_ERR_NOT_FOUND) {
            /* Legacy owner without TARGETS: try UTF8_STRING then XA_STRING directly. */
            r = lnv_x11_clip_request_sync_(c, c->a_utf8, &raw, &raw_len, &raw_cap, &at, &af);
            if (r == LNV_ERR_NOT_FOUND) {
                kind = LNV_UNIX_TYPE_TEXT_LATIN1_;
                r = lnv_x11_clip_request_sync_(c, LNV_X11C_XA_STRING_, &raw, &raw_len, &raw_cap, &at, &af);
            }
            if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
            if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: read failed");
        } else if (r != LNV_OK) {
            return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: TARGETS query failed");
        } else {
            best = lnv_unix_types_best_text_(&list);
            if (best == NULL) return LNV_OK;
            kind = best->kind;
            r = lnv_x11_clip_request_sync_(c, (LnvX11CAtom_)best->wire_id, &raw, &raw_len, &raw_cap, &at, &af);
            if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
            if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: read failed");
        }
    }

    if (raw_len > 0u && raw != NULL) {
        uint8_t *clean = NULL;
        size_t clean_len = 0u, clean_cap = 0u;
        r = lnv_unix_decode_text_(p->allocator, kind, raw, raw_len, &clean, &clean_len, &clean_cap);
        lnv_free(p->allocator, raw, raw_cap, 1u);
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: out of memory");
        if (clean_len > 0u && clean != NULL) {
            r = lnv_strbuf_append(out, lnv_str_make((const char *)clean, clean_len));
        }
        if (clean != NULL) lnv_free(p->allocator, clean, clean_cap, 1u);
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: out of memory");
    } else if (raw != NULL) {
        lnv_free(p->allocator, raw, raw_cap, 1u);
    }
    return LNV_OK;
}

LnvResult lnv_x11_clip_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint8_t *raw = NULL;
    size_t raw_len = 0u, raw_cap = 0u;
    LnvUnixTypeKind_ kind = LNV_UNIX_TYPE_BYTES_;
    LnvResult r;

    *out_data = NULL;
    *out_size = 0u;
    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: X11 display unavailable");
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_clipboard_get_data: invalid MIME");
    }

    if (lnv_x11_clip_we_own_(c)) {
        bool found = false;
        r = lnv_x11_clip_read_own_(c, canon, &raw, &raw_len, &raw_cap, &found);
        if (r != LNV_OK) {
            return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: format '%s' is not on the clipboard", mime_type);
        }
    } else {
        LnvUnixTypeList_ list;
        const LnvUnixTypeEntry_ *e = NULL;
        LnvX11CAtom_ at = 0ul;
        int af = 0;
        r = lnv_x11_clip_query_targets_(c, &list);
        if (r != LNV_OK) {
            return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: format '%s' unavailable", mime_type);
        }
        e = lnv_unix_types_find_(&list, canon);
        if (e == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "lnv_platform_clipboard_get_data: format '%s' is not on the clipboard", mime_type);
        }
        kind = e->kind;
        r = lnv_x11_clip_request_sync_(c, (LnvX11CAtom_)e->wire_id, &raw, &raw_len, &raw_cap, &at, &af);
        if (r != LNV_OK) {
            return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: read failed for '%s'", mime_type);
        }
    }

    if (kind == LNV_UNIX_TYPE_TEXT_LATIN1_ && raw_len > 0u && raw != NULL) {
        uint8_t *clean = NULL;
        size_t clean_len = 0u, clean_cap = 0u;
        r = lnv_unix_decode_text_(p->allocator, kind, raw, raw_len, &clean, &clean_len, &clean_cap);
        lnv_free(p->allocator, raw, raw_cap, 1u);
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: out of memory");
        raw = clean;
        raw_len = clean_len;
        raw_cap = clean_cap;
    }

    if (raw_len == 0u) {
        if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);
        return LNV_OK;
    }
    /* Allocate exact-sized buffer tracked by lnv_platform_clip_alloc_ so clipboard_free frees cleanly. */
    {
        uint8_t *copy = (uint8_t *)lnv_platform_clip_alloc_(p, raw_len, 1u);
        if (copy == NULL) {
            lnv_free(p->allocator, raw, raw_cap, 1u);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
        }
        memcpy(copy, raw, raw_len);
        lnv_free(p->allocator, raw, raw_cap, 1u);
        *out_data = copy;
        *out_size = raw_len;
    }
    return LNV_OK;
}

bool lnv_x11_clip_has_format_(LnvPlatform *p, const char *mime_type)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvUnixTypeList_ list;
    if (c == NULL || !lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return false;
    if (lnv_x11_clip_we_own_(c) && c->owns_eager && !(c->hooks.has_offer != NULL && c->hooks.has_offer(p))) {
        return lnv_x11_clip_find_eager_by_canon_(c, canon) != NULL;
    }
    if (lnv_x11_clip_query_targets_(c, &list) != LNV_OK) return false;
    return lnv_unix_types_find_(&list, canon) != NULL;
}

LnvResult lnv_x11_clip_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    LnvUnixTypeList_ list;
    LnvClipListBuilder_ b;
    LnvResult r;
    uint32_t i;

    *out_count = 0u;
    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_list_formats: X11 display unavailable");

    r = lnv_x11_clip_query_targets_(c, &list);
    if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
    if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: TARGETS query failed");

    lnv_platform_clip_list_init_(&b, out_nul_separated);
    for (i = 0u; i < list.count; ++i) {
        r = lnv_platform_clip_list_add_(&b, list.items[i].canon);
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: out of memory");
    }
    *out_count = b.count;
    return LNV_OK;
}

LnvResult lnv_x11_clip_clear_(LnvPlatform *p)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    LnvEvent ev;
    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_clear: X11 display unavailable");
    (void)c->api->set_selection_owner(c->dpy, c->a_clip, 0ul, LNV_X11C_CURRENT_TIME_);
    (void)c->api->sync(c->dpy, 0);
    lnv_x11_clip_free_eager_(c);
    if (c->hooks.on_clear != NULL) c->hooks.on_clear(p);
    /* SDL tells the other changes. This one it does not: nobody is left to answer it what is on the clipboard now. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_CLIPBOARD_CHANGED;
    ev.timestamp_ns = lnv_time_now_ns();
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
    return LNV_OK;
}

LnvResult lnv_x11_clip_save_targets_(LnvPlatform *p, uint32_t timeout_ms, const char *fn)
{
    LnvX11Clip_ *c = (LnvX11Clip_ *)p->x11_clip;
    LnvX11CAtom_ atoms[LNV_TRANSFER_MAX_TYPES + 16u];
    uint32_t n;
    int64_t deadline;
    int fd;

    if (c == NULL || !lnv_x11_clip_we_own_(c)) return LNV_OK;
    if (c->a_clip_mgr == 0ul || c->a_save_targets == 0ul ||
        c->api->get_selection_owner(c->dpy, c->a_clip_mgr) == 0ul) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "%s: no X11 CLIPBOARD_MANAGER; clipboard content will be lost on exit", fn);
    }

    n = lnv_x11_clip_collect_data_atoms_(c, atoms, (uint32_t)(sizeof(atoms) / sizeof(atoms[0])));
    (void)c->api->change_property(c->dpy, c->win, c->a_prop_save, LNV_X11C_XA_ATOM_, 32, LNV_X11C_PROP_REPLACE_,
                                  (const unsigned char *)atoms, (int)n);
    c->save_waiting = true;
    c->save_done = false;
    c->save_ok = false;
    (void)c->api->convert_selection(c->dpy, c->a_clip_mgr, c->a_save_targets, c->a_prop_save,
                                    c->win, LNV_X11C_CURRENT_TIME_);
    (void)c->api->flush(c->dpy);

    deadline = lnv_time_now_ns() + (int64_t)timeout_ms * LNV_NS_PER_MS;
    fd = c->api->connection_number(c->dpy);
    while (!c->save_done && lnv_time_now_ns() < deadline) {
        struct pollfd pfd;
        SDL_PumpEvents();
        if (c->save_done) break;
        lnv_x11c_incr_pump_(p->allocator, &c->incr_out, lnv_time_now_ns());
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        (void)poll(&pfd, 1, 15);
    }
    c->save_waiting = false;
    (void)c->api->delete_property(c->dpy, c->win, c->a_prop_save);
    (void)c->api->flush(c->dpy);
    if (!c->save_done) return lnv_platform_fail_(p, LNV_ERR_TIMEOUT, "%s: X11 CLIPBOARD_MANAGER timed out", fn);
    return c->save_ok ? LNV_OK : lnv_platform_fail_(p, LNV_ERR_IO, "%s: X11 CLIPBOARD_MANAGER refused SAVE_TARGETS", fn);
}

void lnv_x11_clip_pump_(LnvPlatform *p)
{
    LnvX11Clip_ *c = (LnvX11Clip_ *)p->x11_clip;
    if (c == NULL) return;
    lnv_x11c_incr_pump_(p->allocator, &c->incr_out, lnv_time_now_ns());
}

bool lnv_x11_clip_has_pending_(const LnvPlatform *p)
{
    const LnvX11Clip_ *c = (const LnvX11Clip_ *)p->x11_clip;
    if (c == NULL) return false;
    if (c->incr_out != NULL) return true;
    if (c->hooks.has_async_active != NULL && c->hooks.has_async_active(p)) return true;
    return false;
}

void lnv_x11_clip_destroy_(LnvPlatform *p)
{
    LnvX11Clip_ *c = (LnvX11Clip_ *)p->x11_clip;
    LnvX11ErrorHandlerFn_ prev;
    if (c == NULL) return;
    /* Hand off eager clipboard data to CLIPBOARD_MANAGER (<= 1s) if we still own CLIPBOARD on exit. */
    if (c->owns_eager && lnv_x11_clip_we_own_(c) &&
        c->a_clip_mgr != 0ul && c->api->get_selection_owner(c->dpy, c->a_clip_mgr) != 0ul) {
        (void)lnv_x11_clip_save_targets_(p, 1000u, "lnv_platform_destroy");
    }
    lnv_x11_hook_set_(LNV_X11_HOOK_CLIP_, NULL, NULL);
    lnv_x11c_incr_clear_(p->allocator, &c->incr_out);
    lnv_x11_clip_free_eager_(c);
    prev = lnv_x11c_trap_begin_(c->api);
    if (c->win != 0ul) (void)c->api->destroy_window(c->dpy, c->win);
    (void)lnv_x11c_trap_end_(c->api, c->dpy, prev);
    p->x11_clip = NULL;
    lnv_free(p->allocator, c, sizeof(*c), LNV_ALIGNOF(LnvX11Clip_));
}

bool lnv_x11_clip_ensure_bridge_(LnvPlatform *p, const LnvX11ClipHooks_ *hooks, const LnvX11CApi_ **out_api,
                                 void **out_dpy, LnvX11Xid_ *out_win, LnvX11CAtom_ *out_clip_atom,
                                 LnvX11CAtom_ *out_targets_atom, LnvX11CAtom_ *out_incr_atom)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    if (c == NULL) return false;
    if (hooks != NULL) c->hooks = *hooks;
    if (out_api != NULL) *out_api = c->api;
    if (out_dpy != NULL) *out_dpy = c->dpy;
    if (out_win != NULL) *out_win = c->win;
    if (out_clip_atom != NULL) *out_clip_atom = c->a_clip;
    if (out_targets_atom != NULL) *out_targets_atom = c->a_targets;
    if (out_incr_atom != NULL) *out_incr_atom = c->a_incr;
    return true;
}

LnvResult lnv_x11_clip_take_owner_(LnvPlatform *p, const char *fn)
{
    LnvX11Clip_ *c = lnv_x11_clip_ensure_(p);
    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "%s: X11 display unavailable", fn);
    if (!lnv_x11_clip_acquire_(c)) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "%s: XSetSelectionOwner failed", fn);
    }
    lnv_x11_clip_free_eager_(c);
    return LNV_OK;
}

#endif
