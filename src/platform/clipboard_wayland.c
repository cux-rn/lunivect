/*
 * Lunivect Platform - Linux Wayland native CLIPBOARD bypassing SDL3 (RFC-0040 §7, PR #7).
 * SPDX-License-Identifier: MIT
 *
 * Uses drag_out_wayland.c's shared private wl_event_queue, wl_data_device, and SIGPIPE-safe
 * O_NONBLOCK pipe writer (LnvWlSendJob_), plus transfer_unix.c's type list and receive buffer.
 * Tracks real input serials + focus and never pretends success when unfocused or cancelled.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "wayland_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct LnvWlClipItem_ {
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint8_t *data;
    size_t size;
} LnvWlClipItem_;

typedef struct LnvWlClip_ LnvWlClip_;

typedef struct LnvWlClipSrcTag_ {
    LnvWlClip_ *clip;
    uint64_t gen;
    bool is_offer;
    bool cancelled;
} LnvWlClipSrcTag_;

typedef struct LnvWlClipLazySend_ {
    char mime[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    int fd;
    uint64_t gen;
    struct LnvWlClipLazySend_ *next;
} LnvWlClipLazySend_;

struct LnvWlClip_ {
    LnvPlatform *p;
    LnvWlDragState_ *st;
    LnvMutex mu;
    bool has_mu;

    struct wl_data_source *source;
    LnvWlClipSrcTag_ *source_tag;
    LnvWlClipSrcTag_ *pending_tag;
    uint64_t source_gen;
    bool owns_eager;
    bool owns_offer;

    LnvWlClipItem_ *items;
    uint32_t item_count;

    LnvWlClipOfferHooks_ offer_hooks;
    LnvWlClipLazySend_ *lazy_head;
    LnvWlClipLazySend_ *lazy_tail;
};

typedef struct LnvWlClipDsListener_ {
    void (*target)(void *data, struct wl_data_source *src, const char *mime_type);
    void (*send)(void *data, struct wl_data_source *src, const char *mime_type, int32_t fd);
    void (*cancelled)(void *data, struct wl_data_source *src);
    void (*dnd_drop_performed)(void *data, struct wl_data_source *src);
    void (*dnd_finished)(void *data, struct wl_data_source *src);
    void (*action)(void *data, struct wl_data_source *src, uint32_t dnd_action);
} LnvWlClipDsListener_;

static void lnv_wl_clip_free_eager_locked_(LnvWlClip_ *c)
{
    uint32_t i;
    if (c->items != NULL) {
        for (i = 0u; i < c->item_count; ++i) {
            if (c->items[i].data != NULL) {
                lnv_free(c->p->allocator, c->items[i].data, c->items[i].size, 1u);
            }
        }
        lnv_free(c->p->allocator, c->items, (size_t)c->item_count * sizeof(LnvWlClipItem_),
                 LNV_ALIGNOF(LnvWlClipItem_));
        c->items = NULL;
        c->item_count = 0u;
    }
    c->owns_eager = false;
}

static void lnv_wl_clip_free_lazy_sends_(LnvWlClip_ *c)
{
    LnvWlClipLazySend_ *list;
    lnv_mutex_lock(&c->mu);
    list = c->lazy_head;
    c->lazy_head = NULL;
    c->lazy_tail = NULL;
    lnv_mutex_unlock(&c->mu);
    while (list != NULL) {
        LnvWlClipLazySend_ *cur = list;
        list = cur->next;
        if (cur->fd >= 0) (void)close(cur->fd);
        free(cur);
    }
}

static void lnv_wl_clip_destroy_source_(LnvWlClip_ *c)
{
    const LnvWlApi_ *api = (c->st != NULL) ? lnv_wl_core_api_(c->st) : NULL;
    c->source_gen++;
    if (c->source != NULL && api != NULL) {
        lnv_wl_core_destroy_proxy_(api, c->source, LNV_WL_DATA_SOURCE_DESTROY_, 1u);
        c->source = NULL;
    }
    if (c->source_tag != NULL) {
        free(c->source_tag);
        c->source_tag = NULL;
    }
}

static const LnvWlClipItem_ *lnv_wl_clip_find_eager_(const LnvWlClip_ *c, const char *mime)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    bool want_plain = false;
    uint32_t i;
    if (c == NULL || !c->owns_eager || mime == NULL) return NULL;
    if (strcmp(mime, "UTF8_STRING") == 0 || strcmp(mime, "STRING") == 0 || strcmp(mime, "TEXT") == 0) {
        want_plain = true;
        canon[0] = '\0';
    } else if (lnv_platform_mime_canonicalize_(mime, canon, NULL)) {
        want_plain = lnv_platform_mime_is_plain_utf8_(canon);
    } else {
        return NULL;
    }
    for (i = 0u; i < c->item_count; ++i) {
        if ((canon[0] != '\0' && strcmp(c->items[i].canon, canon) == 0) ||
            (want_plain && lnv_platform_mime_is_plain_utf8_(c->items[i].canon))) {
            return &c->items[i];
        }
    }
    return NULL;
}

/* ---- wl_data_source listener for clipboard -------------------------------------------------- */

static void lnv_wl_clip_ds_target_(void *d, struct wl_data_source *s, const char *m)
{ LNV_UNUSED(d); LNV_UNUSED(s); LNV_UNUSED(m); }
static void lnv_wl_clip_ds_drop_(void *d, struct wl_data_source *s) { LNV_UNUSED(d); LNV_UNUSED(s); }
static void lnv_wl_clip_ds_fin_(void *d, struct wl_data_source *s) { LNV_UNUSED(d); LNV_UNUSED(s); }
static void lnv_wl_clip_ds_act_(void *d, struct wl_data_source *s, uint32_t a) { LNV_UNUSED(d); LNV_UNUSED(s); LNV_UNUSED(a); }

static void lnv_wl_clip_ds_send_(void *data, struct wl_data_source *src, const char *mime, int32_t fd)
{
    LnvWlClipSrcTag_ *tag = (LnvWlClipSrcTag_ *)data;
    LnvWlClip_ *c;
    LNV_UNUSED(src);
    if (fd < 0) return;
    if (tag == NULL || tag->clip == NULL || mime == NULL) {
        (void)close((int)fd);
        return;
    }
    c = tag->clip;
    if (tag->gen != c->source_gen) {
        /* If a peer requests data during set_selection's roundtrip before source_gen commits,
         * queue it so it is fulfilled immediately once set_selection succeeds (or closed on failure). */
        if (c->pending_tag == tag) {
            LnvWlClipLazySend_ *node = (LnvWlClipLazySend_ *)calloc(1u, sizeof(LnvWlClipLazySend_));
            size_t mlen = strlen(mime);
            if (node != NULL && mlen <= LNV_CLIPBOARD_MAX_MIME_LEN) {
                memcpy(node->mime, mime, mlen + 1u);
                node->fd = (int)fd;
                node->gen = tag->gen;
                lnv_mutex_lock(&c->mu);
                if (c->lazy_tail != NULL) c->lazy_tail->next = node;
                else c->lazy_head = node;
                c->lazy_tail = node;
                lnv_mutex_unlock(&c->mu);
                return;
            }
            free(node);
        }
        (void)close((int)fd);
        return;
    }
    if (tag->is_offer) {
        /* RFC-0040 §9: provide() MUST run on the platform thread; defer if worker thread is active. */
        if (lnv_wl_core_worker_running_(c->st)) {
            LnvWlClipLazySend_ *node = (LnvWlClipLazySend_ *)calloc(1u, sizeof(LnvWlClipLazySend_));
            size_t mlen = strlen(mime);
            if (node != NULL && mlen <= LNV_CLIPBOARD_MAX_MIME_LEN) {
                memcpy(node->mime, mime, mlen + 1u);
                node->fd = (int)fd;
                node->gen = tag->gen;
                lnv_mutex_lock(&c->mu);
                if (c->lazy_tail != NULL) c->lazy_tail->next = node;
                else c->lazy_head = node;
                c->lazy_tail = node;
                lnv_mutex_unlock(&c->mu);
                return;
            }
            free(node);
            (void)close((int)fd);
            return;
        }
        {
            uint8_t *bytes = NULL;
            size_t len = 0u;
            if (c->offer_hooks.provide_mime != NULL &&
                c->offer_hooks.provide_mime(c->p, mime, &bytes, &len)) {
                lnv_wl_core_enqueue_send_(c->st, (int)fd, bytes, len);
                return;
            }
        }
        (void)close((int)fd);
        return;
    }
    {
        uint8_t *copy = NULL;
        size_t len = 0u;
        bool found = false;
        lnv_mutex_lock(&c->mu);
        if (tag->gen == c->source_gen && c->owns_eager) {
            const LnvWlClipItem_ *it = lnv_wl_clip_find_eager_(c, mime);
            if (it != NULL) {
                found = true;
                len = it->size;
                if (len > 0u) {
                    copy = (uint8_t *)malloc(len);
                    if (copy != NULL) memcpy(copy, it->data, len);
                    else found = false;
                }
            }
        }
        lnv_mutex_unlock(&c->mu);
        if (found) {
            lnv_wl_core_enqueue_send_(c->st, (int)fd, copy, len);
        } else {
            free(copy);
            (void)close((int)fd);
        }
    }
}

static void lnv_wl_clip_ds_cancelled_(void *data, struct wl_data_source *src)
{
    LnvWlClipSrcTag_ *tag = (LnvWlClipSrcTag_ *)data;
    LnvWlClip_ *c;
    LNV_UNUSED(src);
    if (tag == NULL || tag->clip == NULL) return;
    tag->cancelled = true;
    c = tag->clip;
    /* Ignore stale cancelled notifications from an older selection replaced by clear()/set(). */
    if (tag->gen != c->source_gen) return;
    lnv_mutex_lock(&c->mu);
    lnv_wl_clip_free_eager_locked_(c);
    lnv_mutex_unlock(&c->mu);
    if (c->owns_offer) {
        c->owns_offer = false;
        if (!lnv_wl_core_worker_running_(c->st) && c->offer_hooks.on_clear != NULL) {
            c->offer_hooks.on_clear(c->p);
        }
    }
}

static const LnvWlClipDsListener_ lnv_wl_clip_ds_listener_ = {
    lnv_wl_clip_ds_target_, lnv_wl_clip_ds_send_, lnv_wl_clip_ds_cancelled_,
    lnv_wl_clip_ds_drop_, lnv_wl_clip_ds_fin_, lnv_wl_clip_ds_act_
};

static LnvWlClip_ *lnv_wl_clip_ensure_(LnvPlatform *p)
{
    LnvWlClip_ *c;
    LnvWlDragState_ *st;
    if (p == NULL) return NULL;
    c = (LnvWlClip_ *)p->wl_clip;
    if (c != NULL) return c;
    st = (LnvWlDragState_ *)lnv_sdl_wayland_drag_state_(p);
    if (st == NULL) return NULL;
    c = (LnvWlClip_ *)lnv_alloc(p->allocator, sizeof(LnvWlClip_), LNV_ALIGNOF(LnvWlClip_));
    if (c == NULL) return NULL;
    memset(c, 0, sizeof(*c));
    c->p = p;
    c->st = st;
    if (lnv_mutex_init(&c->mu) != LNV_OK) {
        lnv_free(p->allocator, c, sizeof(LnvWlClip_), LNV_ALIGNOF(LnvWlClip_));
        return NULL;
    }
    c->has_mu = true;
    p->wl_clip = c;
    if (lnv_wl_core_has_seat_and_ddm_(st)) {
        lnv_wl_core_set_keep_dd_(st, LNV_WL_KEEP_DD_CLIP_, true);
        (void)lnv_wl_core_ensure_dd_(st);
        (void)lnv_wl_core_roundtrip_(st);
    }
    return c;
}

static void lnv_wl_clip_advertise_mime_(const LnvWlApi_ *api, struct wl_data_source *ds, const char *canon)
{
    if (lnv_platform_mime_is_plain_utf8_(canon)) {
        api->proxy_marshal((struct wl_proxy *)ds, LNV_WL_DATA_SOURCE_OFFER_, "text/plain;charset=utf-8");
        api->proxy_marshal((struct wl_proxy *)ds, LNV_WL_DATA_SOURCE_OFFER_, "text/plain");
        api->proxy_marshal((struct wl_proxy *)ds, LNV_WL_DATA_SOURCE_OFFER_, "UTF8_STRING");
    } else {
        api->proxy_marshal((struct wl_proxy *)ds, LNV_WL_DATA_SOURCE_OFFER_, canon);
    }
}

/* Creates a wl_data_source, calls set_selection with a real focus serial, and roundtrips to verify
 * the compositor did not immediately reject the serial with wl_data_source.cancelled. */
static LnvResult lnv_wl_clip_set_selection_core_(LnvWlClip_ *c, const char *const *mimes, uint32_t mime_count,
                                                 bool is_offer, const char *fn,
                                                 struct wl_data_source **out_ds, LnvWlClipSrcTag_ **out_tag)
{
    const LnvWlApi_ *api = lnv_wl_core_api_(c->st);
    struct wl_data_device *dd;
    struct wl_data_source *ds;
    LnvWlClipSrcTag_ *tag;
    uint32_t serial = 0u, i;

    *out_ds = NULL;
    *out_tag = NULL;
    if (!lnv_wl_core_has_seat_and_ddm_(c->st)) {
        return lnv_platform_fail_(c->p, LNV_ERR_UNSUPPORTED, "%s: Wayland compositor lacks wl_seat or wl_data_device_manager", fn);
    }
    lnv_wl_core_set_keep_dd_(c->st, LNV_WL_KEEP_DD_CLIP_, true);
    dd = lnv_wl_core_ensure_dd_(c->st);
    if (dd == NULL) {
        return lnv_platform_fail_(c->p, LNV_ERR_IO, "%s: wl_data_device unavailable", fn);
    }
    lnv_wl_core_dispatch_nb_(c->st);
    if (!lnv_wl_core_has_focus_serial_(c->st, &serial)) {
        return lnv_platform_fail_(c->p, LNV_ERR_PRECONDITION,
                                  "%s: Wayland requires focus and a recent input serial to set the clipboard", fn);
    }

    ds = lnv_wl_core_create_source_(c->st);
    if (ds == NULL) {
        return lnv_platform_fail_(c->p, LNV_ERR_IO, "%s: wl_data_source creation failed", fn);
    }
    tag = (LnvWlClipSrcTag_ *)calloc(1u, sizeof(LnvWlClipSrcTag_));
    if (tag == NULL) {
        lnv_wl_core_destroy_proxy_(api, ds, LNV_WL_DATA_SOURCE_DESTROY_, 1u);
        return lnv_platform_fail_(c->p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    }
    tag->clip = c;
    tag->gen = c->source_gen + 1u; /* distinct from current source_gen until committed */
    tag->is_offer = is_offer;
    (void)lnv_wl_core_add_listener_(api, (struct wl_proxy *)ds, &lnv_wl_clip_ds_listener_, tag);

    for (i = 0u; i < mime_count; ++i) {
        lnv_wl_clip_advertise_mime_(api, ds, mimes[i]);
    }
    api->proxy_marshal((struct wl_proxy *)dd, LNV_WL_DATA_DEVICE_SET_SELECTION_, ds, serial);
    c->pending_tag = tag;
    if (!lnv_wl_core_roundtrip_(c->st)) {
        c->pending_tag = NULL;
        lnv_wl_core_destroy_proxy_(api, ds, LNV_WL_DATA_SOURCE_DESTROY_, 1u);
        free(tag);
        return lnv_platform_fail_(c->p, LNV_ERR_IO, "%s: Wayland display disconnected", fn);
    }
    c->pending_tag = NULL;
    if (tag->cancelled) {
        lnv_wl_core_destroy_proxy_(api, ds, LNV_WL_DATA_SOURCE_DESTROY_, 1u);
        free(tag);
        return lnv_platform_fail_(c->p, LNV_ERR_PRECONDITION,
                                  "%s: compositor rejected clipboard selection serial", fn);
    }
    *out_ds = ds;
    *out_tag = tag;
    return LNV_OK;
}

/* ---- Synchronous read from an external wl_data_offer ---------------------------------------- */

static LnvResult lnv_wl_clip_read_pipe_sync_(LnvWlClip_ *c, LnvWlOffer_ *offer, const char *wire_mime,
                                             uint8_t **out_data, size_t *out_len, size_t *out_cap)
{
    const LnvWlApi_ *api = lnv_wl_core_api_(c->st);
    struct wl_display *dpy = lnv_wl_core_display_(c->st);
    int fds[2];
    LnvUnixRecvBuf_ rbuf;
    LnvResult res = LNV_OK;
    int64_t now;

    *out_data = NULL;
    *out_len = 0u;
    *out_cap = 0u;
    if (offer == NULL || offer->proxy == NULL || wire_mime == NULL) return LNV_ERR_NOT_FOUND;
    if (!lnv_wl_core_make_recv_pipe_(fds)) return LNV_ERR_IO;

    api->proxy_marshal((struct wl_proxy *)offer->proxy, LNV_WL_DATA_OFFER_RECEIVE_, wire_mime, fds[1]);
    (void)api->display_flush(dpy);
    (void)close(fds[1]);

    now = lnv_time_now_ns();
    lnv_unix_recv_init_(&rbuf, c->p->allocator, now, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    for (;;) {
        struct pollfd pfd;
        int64_t rem_idle, rem_total, rem;
        int prc;
        now = lnv_time_now_ns();
        if (lnv_unix_recv_expired_(&rbuf, now)) {
            res = LNV_ERR_TIMEOUT;
            break;
        }
        rem_idle = (rbuf.last_activity_ns + rbuf.idle_timeout_ns) - now;
        rem_total = (rbuf.start_ns + rbuf.total_timeout_ns) - now;
        rem = rem_idle < rem_total ? rem_idle : rem_total;
        pfd.fd = fds[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        prc = poll(&pfd, 1u, (int)(rem / LNV_NS_PER_MS + 1));
        if (prc < 0) {
            if (errno == EINTR) continue;
            res = LNV_ERR_IO;
            break;
        }
        if (prc == 0) continue;
        {
            uint8_t tmp[16384];
            ssize_t n = read(fds[0], tmp, sizeof(tmp));
            if (n > 0) {
                res = lnv_unix_recv_append_(&rbuf, tmp, (size_t)n, lnv_time_now_ns());
                if (res != LNV_OK) break;
            } else if (n == 0) {
                res = LNV_OK;
                break;
            } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                res = LNV_ERR_IO;
                break;
            }
        }
    }
    (void)close(fds[0]);
    if (res != LNV_OK) {
        lnv_unix_recv_free_(&rbuf);
        return res;
    }
    lnv_unix_recv_take_(&rbuf, out_data, out_len, out_cap);
    return LNV_OK;
}

/* ---- Own-selection helpers (shared with clipboard_offer_wayland.c) -------------------------- */

bool lnv_wl_clip_we_own_(const LnvPlatform *p)
{
    const LnvWlClip_ *c = (p != NULL) ? (const LnvWlClip_ *)p->wl_clip : NULL;
    if (c == NULL || c->source == NULL) return false;
    return c->owns_eager || (c->owns_offer && c->offer_hooks.has_offer != NULL && c->offer_hooks.has_offer(p));
}

LnvResult lnv_wl_clip_list_own_(LnvPlatform *p, LnvUnixTypeList_ *out_list)
{
    LnvWlClip_ *c = (p != NULL) ? (LnvWlClip_ *)p->wl_clip : NULL;
    uint32_t i;
    lnv_unix_types_init_(out_list);
    if (c == NULL || !lnv_wl_clip_we_own_(p)) return LNV_ERR_NOT_FOUND;
    if (c->owns_offer && c->offer_hooks.list_types != NULL) {
        const char *names[LNV_TRANSFER_MAX_TYPES];
        uint32_t n = c->offer_hooks.list_types(p, names, LNV_TRANSFER_MAX_TYPES);
        for (i = 0u; i < n; ++i) (void)lnv_unix_types_add_(out_list, 0ull, names[i], false);
        return LNV_OK;
    }
    if (c->owns_eager) {
        for (i = 0u; i < c->item_count; ++i) (void)lnv_unix_types_add_(out_list, 0ull, c->items[i].canon, false);
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

LnvResult lnv_wl_clip_read_own_(LnvPlatform *p, const char *canon,
                                uint8_t **out_data, size_t *out_size, size_t *out_cap)
{
    LnvWlClip_ *c = (p != NULL) ? (LnvWlClip_ *)p->wl_clip : NULL;
    *out_data = NULL;
    *out_size = 0u;
    *out_cap = 0u;
    if (c == NULL || !lnv_wl_clip_we_own_(p)) return LNV_ERR_NOT_FOUND;
    if (c->owns_offer && c->offer_hooks.provide_mime != NULL) {
        uint8_t *mbytes = NULL;
        size_t mlen = 0u;
        if (!c->offer_hooks.provide_mime(p, canon, &mbytes, &mlen)) return LNV_ERR_NOT_FOUND;
        if (mlen > 0u && mbytes != NULL) {
            uint8_t *cp = (uint8_t *)lnv_alloc(p->allocator, mlen, 1u);
            if (cp == NULL) { free(mbytes); return LNV_ERR_OUT_OF_MEMORY; }
            memcpy(cp, mbytes, mlen);
            free(mbytes);
            *out_data = cp;
            *out_size = mlen;
            *out_cap = mlen;
        } else {
            free(mbytes);
        }
        return LNV_OK;
    }
    if (c->owns_eager) {
        const LnvWlClipItem_ *it = lnv_wl_clip_find_eager_(c, canon);
        if (it == NULL) return LNV_ERR_NOT_FOUND;
        if (it->size > 0u) {
            uint8_t *cp = (uint8_t *)lnv_alloc(p->allocator, it->size, 1u);
            if (cp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(cp, it->data, it->size);
            *out_data = cp;
            *out_size = it->size;
            *out_cap = it->size;
        }
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

LnvResult lnv_wl_clip_install_offer_(LnvPlatform *p, const LnvWlClipOfferHooks_ *hooks,
                                     const char *const *mimes, uint32_t mime_count, const char *fn)
{
    LnvWlClip_ *c = lnv_wl_clip_ensure_(p);
    struct wl_data_source *ds = NULL;
    LnvWlClipSrcTag_ *tag = NULL;
    LnvResult r;
    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: Wayland display unavailable", fn);
    r = lnv_wl_clip_set_selection_core_(c, mimes, mime_count, true, fn, &ds, &tag);
    if (r != LNV_OK) return r;

    lnv_mutex_lock(&c->mu);
    lnv_wl_clip_free_eager_locked_(c);
    lnv_mutex_unlock(&c->mu);
    if (c->owns_offer && c->offer_hooks.on_clear != NULL) c->offer_hooks.on_clear(p);
    lnv_wl_clip_destroy_source_(c);
    c->source = ds;
    c->source_tag = tag;
    c->source_gen = tag->gen;
    if (hooks != NULL) c->offer_hooks = *hooks;
    c->owns_offer = true;
    lnv_wl_clip_pump_(p);
    return LNV_OK;
}

/* ---- Public internal entry points called by backend_sdl3.c ---------------------------------- */

LnvResult lnv_wl_clip_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    static const char fn[] = "lnv_platform_clipboard_set_data";
    LnvWlClip_ *c = lnv_wl_clip_ensure_(p);
    LnvWlClipItem_ *next_items;
    const char *mimes[LNV_TRANSFER_MAX_TYPES];
    struct wl_data_source *ds = NULL;
    LnvWlClipSrcTag_ *tag = NULL;
    uint32_t i;
    LnvResult r;

    if (c == NULL) return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: Wayland display unavailable", fn);
    if (count > LNV_TRANSFER_MAX_TYPES) return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: too many items", fn);

    next_items = (LnvWlClipItem_ *)lnv_alloc(p->allocator, (size_t)count * sizeof(LnvWlClipItem_),
                                             LNV_ALIGNOF(LnvWlClipItem_));
    if (next_items == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(next_items, 0, (size_t)count * sizeof(LnvWlClipItem_));
    memset(mimes, 0, sizeof(mimes));

    for (i = 0u; i < count; ++i) {
        if (!lnv_platform_mime_canonicalize_(items[i].mime_type, next_items[i].canon, NULL)) {
            r = LNV_ERR_INVALID_ARGUMENT;
            goto fail_items;
        }
        mimes[i] = next_items[i].canon;
        next_items[i].size = items[i].size;
        if (items[i].size > 0u) {
            next_items[i].data = (uint8_t *)lnv_alloc(p->allocator, items[i].size, 1u);
            if (next_items[i].data == NULL) {
                r = LNV_ERR_OUT_OF_MEMORY;
                goto fail_items;
            }
            memcpy(next_items[i].data, items[i].data, items[i].size);
        }
    }

    r = lnv_wl_clip_set_selection_core_(c, mimes, count, false, fn, &ds, &tag);
    if (r != LNV_OK) goto fail_items;

    lnv_mutex_lock(&c->mu);
    lnv_wl_clip_free_eager_locked_(c);
    c->items = next_items;
    c->item_count = count;
    c->owns_eager = true;
    lnv_mutex_unlock(&c->mu);
    if (c->owns_offer) {
        c->owns_offer = false;
        if (c->offer_hooks.on_clear != NULL) c->offer_hooks.on_clear(p);
    }
    lnv_wl_clip_destroy_source_(c);
    c->source = ds;
    c->source_tag = tag;
    c->source_gen = tag->gen;
    lnv_wl_clip_pump_(p);
    return LNV_OK;

fail_items:
    for (i = 0u; i < count; ++i) {
        if (next_items[i].data != NULL) lnv_free(p->allocator, next_items[i].data, next_items[i].size, 1u);
    }
    lnv_free(p->allocator, next_items, (size_t)count * sizeof(LnvWlClipItem_), LNV_ALIGNOF(LnvWlClipItem_));
    return r;
}

LnvResult lnv_wl_clip_set_text_(LnvPlatform *p, const char *utf8)
{
    size_t len = strlen(utf8);
    LnvClipboardItem it;
    it.mime_type = "text/plain";
    it.data = len > 0u ? (const uint8_t *)utf8 : NULL;
    it.size = len;
    return lnv_wl_clip_set_data_(p, &it, 1u);
}

LnvResult lnv_wl_clip_get_text_(LnvPlatform *p, LnvStrBuf *out)
{
    LnvWlClip_ *c = lnv_wl_clip_ensure_(p);
    uint8_t *raw = NULL;
    size_t raw_len = 0u, raw_cap = 0u;
    LnvUnixTypeKind_ kind = LNV_UNIX_TYPE_TEXT_UTF8_;
    LnvResult r;

    if (c == NULL || !lnv_wl_core_has_seat_and_ddm_(c->st)) return LNV_OK;
    lnv_wl_core_dispatch_nb_(c->st);

    if (lnv_wl_clip_we_own_(p)) {
        r = lnv_wl_clip_read_own_(p, "text/plain", &raw, &raw_len, &raw_cap);
        if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: failed");
    } else {
        LnvWlOffer_ *offer = lnv_wl_core_sel_offer_(c->st);
        const LnvUnixTypeEntry_ *best;
        if (offer == NULL) return LNV_OK;
        best = lnv_unix_types_best_text_(&offer->types);
        if (best == NULL) return LNV_OK;
        kind = best->kind;
        lnv_wl_core_offer_ref_(offer);
        r = lnv_wl_clip_read_pipe_sync_(c, offer, best->wire_name, &raw, &raw_len, &raw_cap);
        lnv_wl_core_offer_unref_(offer);
        if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: read failed");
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

LnvResult lnv_wl_clip_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    LnvWlClip_ *c = lnv_wl_clip_ensure_(p);
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint8_t *raw = NULL;
    size_t raw_len = 0u, raw_cap = 0u;
    LnvUnixTypeKind_ kind = LNV_UNIX_TYPE_BYTES_;
    LnvResult r;

    *out_data = NULL;
    *out_size = 0u;
    if (c == NULL || !lnv_wl_core_has_seat_and_ddm_(c->st)) {
        return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "lnv_platform_clipboard_get_data: clipboard unavailable");
    }
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_clipboard_get_data: invalid MIME");
    }
    lnv_wl_core_dispatch_nb_(c->st);

    if (lnv_wl_clip_we_own_(p)) {
        r = lnv_wl_clip_read_own_(p, canon, &raw, &raw_len, &raw_cap);
        if (r != LNV_OK) {
            return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: format '%s' is not on the clipboard", mime_type);
        }
    } else {
        LnvWlOffer_ *offer = lnv_wl_core_sel_offer_(c->st);
        const LnvUnixTypeEntry_ *e;
        if (offer == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "lnv_platform_clipboard_get_data: format '%s' is not on the clipboard", mime_type);
        }
        e = lnv_unix_types_find_(&offer->types, canon);
        if (e == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "lnv_platform_clipboard_get_data: format '%s' is not on the clipboard", mime_type);
        }
        kind = e->kind;
        lnv_wl_core_offer_ref_(offer);
        r = lnv_wl_clip_read_pipe_sync_(c, offer, e->wire_name, &raw, &raw_len, &raw_cap);
        lnv_wl_core_offer_unref_(offer);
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

bool lnv_wl_clip_has_format_(LnvPlatform *p, const char *mime_type)
{
    LnvWlClip_ *c = lnv_wl_clip_ensure_(p);
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvUnixTypeList_ own_list;
    if (c == NULL || !lnv_wl_core_has_seat_and_ddm_(c->st) ||
        !lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) {
        return false;
    }
    lnv_wl_core_dispatch_nb_(c->st);
    if (lnv_wl_clip_we_own_(p)) {
        return lnv_wl_clip_list_own_(p, &own_list) == LNV_OK && lnv_unix_types_find_(&own_list, canon) != NULL;
    }
    {
        LnvWlOffer_ *offer = lnv_wl_core_sel_offer_(c->st);
        return offer != NULL && lnv_unix_types_find_(&offer->types, canon) != NULL;
    }
}

LnvResult lnv_wl_clip_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvWlClip_ *c = lnv_wl_clip_ensure_(p);
    LnvUnixTypeList_ own_list;
    const LnvUnixTypeList_ *src = NULL;
    LnvClipListBuilder_ b;
    uint32_t i;

    *out_count = 0u;
    if (c == NULL || !lnv_wl_core_has_seat_and_ddm_(c->st)) return LNV_OK;
    lnv_wl_core_dispatch_nb_(c->st);
    if (lnv_wl_clip_we_own_(p)) {
        if (lnv_wl_clip_list_own_(p, &own_list) == LNV_OK) src = &own_list;
    } else {
        LnvWlOffer_ *offer = lnv_wl_core_sel_offer_(c->st);
        if (offer != NULL) src = &offer->types;
    }
    if (src == NULL) return LNV_OK;
    lnv_platform_clip_list_init_(&b, out_nul_separated);
    for (i = 0u; i < src->count; ++i) {
        LnvResult r = lnv_platform_clip_list_add_(&b, src->items[i].canon);
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: out of memory");
    }
    *out_count = b.count;
    return LNV_OK;
}

LnvResult lnv_wl_clip_clear_(LnvPlatform *p)
{
    LnvWlClip_ *c = lnv_wl_clip_ensure_(p);
    const LnvWlApi_ *api;
    struct wl_data_device *dd;
    uint32_t serial = 0u;
    if (c == NULL || !lnv_wl_core_has_seat_and_ddm_(c->st)) return LNV_OK;

    lnv_mutex_lock(&c->mu);
    lnv_wl_clip_free_eager_locked_(c);
    lnv_mutex_unlock(&c->mu);
    if (c->owns_offer) {
        c->owns_offer = false;
        if (c->offer_hooks.on_clear != NULL) c->offer_hooks.on_clear(p);
    }
    lnv_wl_clip_destroy_source_(c);
    api = lnv_wl_core_api_(c->st);
    dd = lnv_wl_core_ensure_dd_(c->st);
    if (dd != NULL && api != NULL && lnv_wl_core_has_focus_serial_(c->st, &serial)) {
        api->proxy_marshal((struct wl_proxy *)dd, LNV_WL_DATA_DEVICE_SET_SELECTION_, NULL, serial);
        (void)api->display_flush(lnv_wl_core_display_(c->st));
    }
    return LNV_OK;
}

void lnv_wl_clip_pump_(LnvPlatform *p)
{
    LnvWlClip_ *c = (p != NULL) ? (LnvWlClip_ *)p->wl_clip : NULL;
    LnvWlClipLazySend_ *list = NULL;
    if (c == NULL) return;
    /* If offer was cancelled while worker ran, release it cleanly on the platform thread. */
    if (!c->owns_offer && c->offer_hooks.has_offer != NULL && c->offer_hooks.has_offer(p) &&
        c->offer_hooks.on_clear != NULL) {
        c->offer_hooks.on_clear(p);
    }
    lnv_mutex_lock(&c->mu);
    list = c->lazy_head;
    c->lazy_head = NULL;
    c->lazy_tail = NULL;
    lnv_mutex_unlock(&c->mu);
    while (list != NULL) {
        LnvWlClipLazySend_ *cur = list;
        list = cur->next;
        if (cur->gen == c->source_gen) {
            if (c->owns_offer && c->offer_hooks.provide_mime != NULL) {
                uint8_t *bytes = NULL;
                size_t len = 0u;
                if (c->offer_hooks.provide_mime(p, cur->mime, &bytes, &len)) {
                    lnv_wl_core_enqueue_send_(c->st, cur->fd, bytes, len);
                    cur->fd = -1;
                }
            } else if (c->owns_eager) {
                uint8_t *copy = NULL;
                size_t len = 0u;
                bool found = false;
                lnv_mutex_lock(&c->mu);
                {
                    const LnvWlClipItem_ *it = lnv_wl_clip_find_eager_(c, cur->mime);
                    if (it != NULL) {
                        found = true;
                        len = it->size;
                        if (len > 0u) {
                            copy = (uint8_t *)malloc(len);
                            if (copy != NULL) memcpy(copy, it->data, len);
                            else found = false;
                        }
                    }
                }
                lnv_mutex_unlock(&c->mu);
                if (found) {
                    lnv_wl_core_enqueue_send_(c->st, cur->fd, copy, len);
                    cur->fd = -1;
                } else {
                    free(copy);
                }
            }
        }
        if (cur->fd >= 0) (void)close(cur->fd);
        free(cur);
    }
}

bool lnv_wl_clip_has_pending_(const LnvPlatform *p)
{
    const LnvWlClip_ *c = (p != NULL) ? (const LnvWlClip_ *)p->wl_clip : NULL;
    if (c == NULL) return false;
    return c->lazy_head != NULL;
}

void lnv_wl_clip_destroy_(LnvPlatform *p)
{
    LnvWlClip_ *c = (p != NULL) ? (LnvWlClip_ *)p->wl_clip : NULL;
    if (c == NULL) return;
    lnv_wl_clip_free_lazy_sends_(c);
    lnv_mutex_lock(&c->mu);
    lnv_wl_clip_free_eager_locked_(c);
    lnv_mutex_unlock(&c->mu);
    c->owns_offer = false;
    lnv_wl_clip_destroy_source_(c);
    if (c->st != NULL) lnv_wl_core_set_keep_dd_(c->st, LNV_WL_KEEP_DD_CLIP_, false);
    if (c->has_mu) {
        lnv_mutex_destroy(&c->mu);
        c->has_mu = false;
    }
    p->wl_clip = NULL;
    lnv_free(p->allocator, c, sizeof(LnvWlClip_), LNV_ALIGNOF(LnvWlClip_));
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
