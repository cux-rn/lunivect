/*
 * Lunivect Platform - Linux X11 lazy clipboard offers, SAVE_TARGETS flush, and non-blocking read_async
 * (RFC-0040 §7, PR #6). Linked only into programs that call set_offer, flush, or read_async.
 * SPDX-License-Identifier: MIT
 */
#include "clipboard_offer.h"
#include "x11_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include "transfer_unix.h"

#include <string.h>

typedef enum LnvX11AsyncStage_ {
    LNV_X11A_IDLE_ = 0,
    LNV_X11A_WAIT_TARGETS_ = 1,
    LNV_X11A_WAIT_DATA_ = 2,
    LNV_X11A_WAIT_INCR_ = 3,
    LNV_X11A_DONE_ = 4
} LnvX11AsyncStage_;

typedef struct LnvClipReader_ {
    LnvPlatform *p;
    const LnvX11CApi_ *api;
    void *dpy;
    LnvX11Xid_ win;
    LnvX11CAtom_ a_clip;
    LnvX11CAtom_ a_targets;
    LnvX11CAtom_ a_incr;
    LnvX11CAtom_ a_prop;

    uint64_t active_id;
    LnvX11AsyncStage_ stage;
    LnvResult result;
    char want[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char resolved_type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvUnixTypeKind_ kind;
    bool is_wildcard;
    bool self_read;
    LnvUnixRecvBuf_ buf;
} LnvClipReader_;

static bool lnv_x11co_has_offer_(const LnvPlatform *p)
{
    return p->clip_offer != NULL && !p->clip_offer->lost;
}

static void lnv_x11co_on_clear_(LnvPlatform *p)
{
    if (p->clip_offer != NULL) lnv_clip_offer_end_(p, p->clip_offer);
}

static uint32_t lnv_x11co_list_atoms_(LnvPlatform *p, LnvX11CAtom_ *out, uint32_t cap)
{
    const LnvClipOffer_ *o = p->clip_offer;
    const LnvX11CApi_ *api = NULL;
    void *dpy = NULL;
    uint32_t i, n = 0u;
    if (o == NULL || o->lost) return 0u;
    if (!lnv_x11_clip_ensure_bridge_(p, NULL, &api, &dpy, NULL, NULL, NULL, NULL, NULL)) return 0u;
    for (i = 0u; i < o->offer.type_count && n < cap; ++i) {
        LnvX11CAtom_ a = api->intern_atom(dpy, o->canon[i], 0);
        if (a != 0ul) out[n++] = a;
    }
    return n;
}

static bool lnv_x11co_provide_atom_(LnvPlatform *p, LnvX11CAtom_ target, uint8_t **out_bytes, size_t *out_len,
                                    size_t *out_cap, LnvX11CAtom_ *out_type, bool *out_free)
{
    LnvClipOffer_ *o = p->clip_offer;
    const LnvX11CApi_ *api = NULL;
    void *dpy = NULL;
    char *tname = NULL;
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    bool want_plain = false;
    uint32_t i, match = UINT32_MAX;
    LnvStrBuf sb;
    LnvResult r;

    *out_bytes = NULL;
    *out_len = 0u;
    *out_cap = 0u;
    *out_type = target;
    *out_free = false;
    if (o == NULL || o->lost) return false;
    if (!lnv_x11_clip_ensure_bridge_(p, NULL, &api, &dpy, NULL, NULL, NULL, NULL, NULL)) return false;

    {
        LnvX11ErrorHandlerFn_ prev = lnv_x11c_trap_begin_(api);
        tname = api->get_atom_name(dpy, target);
        if (lnv_x11c_trap_end_(api, dpy, prev) || tname == NULL) {
            if (tname != NULL) api->xfree(tname);
            return false;
        }
    }
    if (strcmp(tname, "UTF8_STRING") == 0 || strcmp(tname, "STRING") == 0 || strcmp(tname, "TEXT") == 0) {
        want_plain = true;
        canon[0] = '\0';
    } else if (lnv_platform_mime_canonicalize_(tname, canon, NULL)) {
        want_plain = lnv_platform_mime_is_plain_utf8_(canon);
    } else {
        api->xfree(tname);
        return false;
    }
    api->xfree(tname);

    for (i = 0u; i < o->offer.type_count; ++i) {
        if ((canon[0] != '\0' && strcmp(o->canon[i], canon) == 0) ||
            (want_plain && lnv_platform_mime_is_plain_utf8_(o->canon[i]))) {
            match = i;
            break;
        }
    }
    if (match == UINT32_MAX) return false;

    lnv_strbuf_init(&sb, p->allocator);
    r = lnv_clip_offer_paste_(p, o, match, &sb);
    if (r == LNV_OK && sb.len > 0u && lnv_platform_mime_is_plain_utf8_(o->canon[match]) &&
        (memchr(sb.data, 0, sb.len) != NULL || !lnv_utf8_validate(sb.data, sb.len, NULL))) {
        LNV_LOG_WARNF(p->ctx, "platform", "clipboard: the content of '%s' is no UTF-8 text", o->canon[match]);
        r = LNV_ERR_INVALID_DATA;
    }
    if (o->lost && o->busy == 0u) lnv_clip_offer_end_(p, o);
    if (r != LNV_OK) {
        lnv_strbuf_destroy(&sb);
        return false;
    }
    if (sb.len > 0u) {
        uint8_t *copy = (uint8_t *)lnv_alloc(p->allocator, sb.len, 1u);
        if (copy == NULL) {
            lnv_strbuf_destroy(&sb);
            return false;
        }
        memcpy(copy, sb.data, sb.len);
        *out_bytes = copy;
        *out_len = sb.len;
        *out_cap = sb.len;
        *out_free = true;
    }
    lnv_strbuf_destroy(&sb);
    return true;
}

static void lnv_x11a_finish_(LnvClipReader_ *rd, LnvResult r)
{
    rd->result = r;
    rd->stage = LNV_X11A_DONE_;
    if (r != LNV_OK) {
        (void)rd->api->delete_property(rd->dpy, rd->win, rd->a_prop);
        (void)rd->api->flush(rd->dpy);
        lnv_unix_recv_free_(&rd->buf);
    }
    rd->p->woken = true;
}

static void lnv_x11a_handle_targets_(LnvClipReader_ *rd, const uint8_t *raw, size_t len, LnvX11CAtom_ at, int af)
{
    LnvUnixTypeList_ list;
    const LnvUnixTypeEntry_ *e;
    lnv_unix_types_init_(&list);
    if (raw != NULL && at == LNV_X11C_XA_ATOM_ && af == 32) {
        const LnvX11CAtom_ *atoms = (const LnvX11CAtom_ *)(const void *)raw;
        size_t cnt = len / sizeof(LnvX11CAtom_);
        size_t i;
        if (cnt > LNV_UNIX_MAX_RAW_TYPES_) cnt = LNV_UNIX_MAX_RAW_TYPES_;
        for (i = 0u; i < cnt; ++i) {
            LnvX11ErrorHandlerFn_ prev;
            char *name;
            bool err;
            if (atoms[i] == 0ul) continue;
            prev = lnv_x11c_trap_begin_(rd->api);
            name = rd->api->get_atom_name(rd->dpy, atoms[i]);
            err = lnv_x11c_trap_end_(rd->api, rd->dpy, prev);
            if (!err && name != NULL) (void)lnv_unix_types_add_(&list, (uint64_t)atoms[i], name, false);
            if (name != NULL) rd->api->xfree(name);
        }
    }
    e = lnv_unix_types_find_(&list, rd->want);
    if (e == NULL) {
        lnv_x11a_finish_(rd, LNV_ERR_NOT_FOUND);
        return;
    }
    rd->kind = e->kind;
    if (rd->is_wildcard && lnv_platform_mime_is_plain_utf8_(e->canon)) {
        memcpy(rd->resolved_type, "text/plain", 11u);
    } else {
        memcpy(rd->resolved_type, e->canon, strlen(e->canon) + 1u);
    }
    lnv_unix_recv_free_(&rd->buf);
    lnv_unix_recv_init_(&rd->buf, rd->p->allocator, lnv_time_now_ns(),
                        LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    rd->stage = LNV_X11A_WAIT_DATA_;
    (void)rd->api->delete_property(rd->dpy, rd->win, rd->a_prop);
    (void)rd->api->convert_selection(rd->dpy, rd->a_clip, (LnvX11CAtom_)e->wire_id, rd->a_prop,
                                     rd->win, LNV_X11C_CURRENT_TIME_);
    (void)rd->api->flush(rd->dpy);
}

static bool lnv_x11a_read_prop_(LnvClipReader_ *rd, int64_t now_ns)
{
    LnvX11CAtom_ at = 0ul;
    int af = 0;
    unsigned long nitems = 0ul, after = 0ul;
    unsigned char *data = NULL;
    const long max_words = (long)(LNV_TRANSFER_MAX_BYTES / 4u);
    int rc = rd->api->get_window_property(rd->dpy, rd->win, rd->a_prop, 0L, max_words, 1, LNV_X11C_ANY_PROP_TYPE_,
                                          &at, &af, &nitems, &after, &data);
    (void)rd->api->flush(rd->dpy);
    if (rc != 0) {
        if (data != NULL) rd->api->xfree(data);
        lnv_x11a_finish_(rd, LNV_ERR_IO);
        return true;
    }
    if (rd->stage == LNV_X11A_WAIT_TARGETS_) {
        size_t bytes = (af == 32) ? (size_t)nitems * sizeof(unsigned long) : (size_t)nitems;
        if (after > 0ul) {
            if (data != NULL) rd->api->xfree(data);
            lnv_x11a_finish_(rd, LNV_ERR_LIMIT_EXCEEDED);
            return true;
        }
        lnv_x11a_handle_targets_(rd, (const uint8_t *)data, bytes, at, af);
        if (data != NULL) rd->api->xfree(data);
        return true;
    }
    if (rd->stage == LNV_X11A_WAIT_DATA_ && at == rd->a_incr) {
        uint64_t claimed = (af == 32 && nitems >= 1ul && data != NULL) ? (uint64_t)(*(const unsigned long *)(const void *)data) : 0u;
        LnvResult hr;
        if (data != NULL) rd->api->xfree(data);
        hr = lnv_unix_recv_incr_hint_(&rd->buf, claimed, now_ns);
        if (hr != LNV_OK) lnv_x11a_finish_(rd, hr);
        else rd->stage = LNV_X11A_WAIT_INCR_;
        return true;
    }
    if (after > 0ul) {
        if (data != NULL) rd->api->xfree(data);
        lnv_x11a_finish_(rd, LNV_ERR_LIMIT_EXCEEDED);
        return true;
    }
    {
        size_t elem_sz = (af == 32) ? sizeof(unsigned long) : ((af == 16) ? 2u : 1u);
        size_t bytes = (size_t)nitems * elem_sz;
        if (rd->stage == LNV_X11A_WAIT_INCR_) {
            if (nitems == 0ul) {
                if (data != NULL) rd->api->xfree(data);
                lnv_x11a_finish_(rd, LNV_OK);
                return true;
            }
            {
                LnvResult ar = lnv_unix_recv_append_(&rd->buf, (const uint8_t *)data, bytes, now_ns);
                if (data != NULL) rd->api->xfree(data);
                if (ar != LNV_OK) lnv_x11a_finish_(rd, ar);
            }
            return true;
        }
        if (bytes > 0u && data != NULL) {
            LnvResult ar = lnv_unix_recv_append_(&rd->buf, (const uint8_t *)data, bytes, now_ns);
            rd->api->xfree(data);
            lnv_x11a_finish_(rd, ar);
        } else {
            if (data != NULL) rd->api->xfree(data);
            lnv_x11a_finish_(rd, LNV_OK);
        }
        return true;
    }
}

static bool lnv_x11co_on_async_sel_(LnvPlatform *p, const LnvX11CSelEvent_ *ev)
{
    LnvClipReader_ *rd = p->clip_reads != NULL ? p->clip_reads->reader : NULL;
    if (rd == NULL || rd->active_id == 0u ||
        (rd->stage != LNV_X11A_WAIT_TARGETS_ && rd->stage != LNV_X11A_WAIT_DATA_)) {
        return false;
    }
    if (ev->selection != rd->a_clip) return false;
    if (ev->property != rd->a_prop && ev->property != 0ul) return false;
    if (ev->property == 0ul) {
        lnv_x11a_finish_(rd, LNV_ERR_NOT_FOUND);
        return true;
    }
    return lnv_x11a_read_prop_(rd, lnv_time_now_ns());
}

static bool lnv_x11co_on_async_prop_(LnvPlatform *p, const LnvX11CPropertyEvent_ *ev)
{
    LnvClipReader_ *rd = p->clip_reads != NULL ? p->clip_reads->reader : NULL;
    if (rd == NULL || rd->active_id == 0u || rd->stage != LNV_X11A_WAIT_INCR_) return false;
    if (ev->atom != rd->a_prop) return false;
    return lnv_x11a_read_prop_(rd, lnv_time_now_ns());
}

static bool lnv_x11co_has_async_active_(const LnvPlatform *p)
{
    const LnvClipReader_ *rd = p->clip_reads != NULL ? p->clip_reads->reader : NULL;
    return rd != NULL && rd->active_id != 0u && rd->stage != LNV_X11A_IDLE_;
}

static const LnvX11ClipHooks_ lnv_x11co_hooks_ = {
    lnv_x11co_on_clear_,
    lnv_x11co_has_offer_,
    lnv_x11co_list_atoms_,
    lnv_x11co_provide_atom_,
    lnv_x11co_on_async_sel_,
    lnv_x11co_on_async_prop_,
    lnv_x11co_has_async_active_
};

static void lnv_x11a_begin_next_(LnvPlatform *p, LnvClipReads_ *reads)
{
    LnvClipReader_ *rd = reads->reader;
    LnvClipRead_ *it;
    LnvX11Xid_ owner;
    size_t wlen;
    if (rd == NULL || rd->active_id != 0u) return;

    for (it = reads->first; it != NULL; it = it->next) {
        if (!it->cancelled) break;
    }
    if (it == NULL) return;

    rd->active_id = it->id;
    rd->result = LNV_OK;
    rd->self_read = false;
    rd->kind = LNV_UNIX_TYPE_BYTES_;
    memcpy(rd->want, it->want, sizeof(rd->want));
    memcpy(rd->resolved_type, it->want, sizeof(rd->resolved_type));
    wlen = strlen(rd->want);
    rd->is_wildcard = (wlen >= 2u && rd->want[wlen - 1u] == '*' && rd->want[wlen - 2u] == '/');

    owner = rd->api->get_selection_owner(rd->dpy, rd->a_clip);
    if (owner == 0ul) {
        rd->stage = LNV_X11A_DONE_;
        rd->result = LNV_ERR_NOT_FOUND;
        p->be->wake(p);
        return;
    }
    if (owner == rd->win) {
        /* Self-owned clipboard: resolve safely on next pump tick without X11 roundtrip. */
        rd->self_read = true;
        rd->stage = LNV_X11A_DONE_;
        p->be->wake(p);
        return;
    }

    lnv_unix_recv_free_(&rd->buf);
    lnv_unix_recv_init_(&rd->buf, p->allocator, lnv_time_now_ns(),
                        LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    rd->stage = LNV_X11A_WAIT_TARGETS_;
    (void)rd->api->delete_property(rd->dpy, rd->win, rd->a_prop);
    (void)rd->api->convert_selection(rd->dpy, rd->a_clip, rd->a_targets, rd->a_prop, rd->win, LNV_X11C_CURRENT_TIME_);
    (void)rd->api->flush(rd->dpy);
}

/* ---- Entry points called by clipboard_offer.c ---------------------------------------------- */

LnvResult lnv_x11_clip_offer_put_(LnvPlatform *p, LnvClipOffer_ *o, const char *fn)
{
    LnvResult r;
    if (!lnv_x11_clip_ensure_bridge_(p, &lnv_x11co_hooks_, NULL, NULL, NULL, NULL, NULL, NULL, NULL)) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "%s: X11 display unavailable", fn);
    }
    r = lnv_x11_clip_take_owner_(p, fn);
    if (r != LNV_OK) return r;
    if (p->clip_offer != NULL) lnv_clip_offer_end_(p, p->clip_offer);
    p->clip_offer = o;
    return LNV_OK;
}

LnvResult lnv_x11_clip_offer_flush_(LnvPlatform *p, uint32_t timeout_ms, const char *fn)
{
    return lnv_x11_clip_save_targets_(p, timeout_ms, fn);
}

LnvResult lnv_clip_aside_start_(LnvPlatform *p, LnvClipReads_ *reads, const LnvClipRead_ *read)
{
    LnvClipReader_ *rd = reads->reader;
    LNV_UNUSED(read);
    if (rd == NULL) {
        rd = (LnvClipReader_ *)lnv_alloc(p->allocator, sizeof(*rd), LNV_ALIGNOF(LnvClipReader_));
        if (rd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(rd, 0, sizeof(*rd));
        rd->p = p;
        if (!lnv_x11_clip_ensure_bridge_(p, &lnv_x11co_hooks_, &rd->api, &rd->dpy, &rd->win,
                                         &rd->a_clip, &rd->a_targets, &rd->a_incr, &rd->a_prop)) {
            lnv_free(p->allocator, rd, sizeof(*rd), LNV_ALIGNOF(LnvClipReader_));
            return LNV_ERR_IO;
        }
        reads->reader = rd;
    }
    /* Note: `read` is linked into `reads->first/last` right after aside_start returns; if idle, kick off on next pump or right here. */
    if (rd->active_id == 0u) {
        LnvX11Xid_ owner;
        size_t wlen = strlen(read->want);
        rd->active_id = read->id;
        rd->result = LNV_OK;
        rd->self_read = false;
        rd->kind = LNV_UNIX_TYPE_BYTES_;
        memcpy(rd->want, read->want, sizeof(rd->want));
        memcpy(rd->resolved_type, read->want, sizeof(rd->resolved_type));
        rd->is_wildcard = (wlen >= 2u && rd->want[wlen - 1u] == '*' && rd->want[wlen - 2u] == '/');
        owner = rd->api->get_selection_owner(rd->dpy, rd->a_clip);
        if (owner == 0ul) {
            rd->stage = LNV_X11A_DONE_;
            rd->result = LNV_ERR_NOT_FOUND;
            p->be->wake(p);
        } else if (owner == rd->win) {
            rd->self_read = true;
            rd->stage = LNV_X11A_DONE_;
            p->be->wake(p);
        } else {
            lnv_unix_recv_init_(&rd->buf, p->allocator, lnv_time_now_ns(),
                                LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
            rd->stage = LNV_X11A_WAIT_TARGETS_;
            (void)rd->api->delete_property(rd->dpy, rd->win, rd->a_prop);
            (void)rd->api->convert_selection(rd->dpy, rd->a_clip, rd->a_targets, rd->a_prop,
                                             rd->win, LNV_X11C_CURRENT_TIME_);
            (void)rd->api->flush(rd->dpy);
        }
    }
    return LNV_OK;
}

void lnv_clip_aside_forget_(LnvClipReads_ *reads, uint64_t id)
{
    LnvClipReader_ *rd = reads->reader;
    if (rd != NULL && rd->active_id == id) {
        (void)rd->api->delete_property(rd->dpy, rd->win, rd->a_prop);
        (void)rd->api->flush(rd->dpy);
        lnv_unix_recv_free_(&rd->buf);
        rd->active_id = 0u;
        rd->stage = LNV_X11A_IDLE_;
        rd->self_read = false;
    }
}

void lnv_clip_aside_take_(LnvPlatform *p, LnvClipReads_ *reads)
{
    LnvClipReader_ *rd = reads->reader;
    if (rd == NULL) return;

    if (rd->active_id != 0u &&
        (rd->stage == LNV_X11A_WAIT_TARGETS_ || rd->stage == LNV_X11A_WAIT_DATA_ || rd->stage == LNV_X11A_WAIT_INCR_)) {
        if (lnv_unix_recv_expired_(&rd->buf, lnv_time_now_ns())) {
            lnv_x11a_finish_(rd, LNV_ERR_TIMEOUT);
        }
    }

    if (rd->active_id != 0u && rd->stage == LNV_X11A_DONE_) {
        LnvClipRead_ *it = reads->first;
        while (it != NULL && it->id != rd->active_id) it = it->next;
        if (it == NULL || it->cancelled) {
            lnv_unix_recv_free_(&rd->buf);
            rd->active_id = 0u;
            rd->stage = LNV_X11A_IDLE_;
            rd->self_read = false;
        } else if (rd->self_read) {
            char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            uint8_t *data = NULL;
            size_t size = 0u;
            LnvResult r = LNV_ERR_NOT_FOUND;
            bool wild = rd->is_wildcard;
            memcpy(type, rd->want, sizeof(type));
            rd->active_id = 0u;
            rd->stage = LNV_X11A_IDLE_;
            rd->self_read = false;
            if (wild ? lnv_clip_first_of_(p, type, type) : p->be->clipboard_has_format(p, type)) {
                r = p->be->clipboard_get_data(p, type, &data, &size);
            }
            p->woken = true;
            lnv_clip_read_done_(p, it, r, wild && lnv_platform_mime_is_plain_utf8_(type) ? "text/plain" : type, data, size);
            if (r == LNV_OK && data != NULL) lnv_platform_clipboard_free(p, data);
        } else {
            uint8_t *data = NULL;
            size_t len = 0u, cap = 0u;
            LnvResult r = rd->result;
            LnvUnixTypeKind_ kind = rd->kind;
            char rtype[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            memcpy(rtype, rd->resolved_type, sizeof(rtype));
            if (r == LNV_OK) lnv_unix_recv_take_(&rd->buf, &data, &len, &cap);
            else lnv_unix_recv_free_(&rd->buf);
            rd->active_id = 0u;
            rd->stage = LNV_X11A_IDLE_;
            if (r == LNV_OK && kind == LNV_UNIX_TYPE_TEXT_LATIN1_ && len > 0u && data != NULL) {
                uint8_t *clean = NULL;
                size_t clen = 0u, ccap = 0u;
                r = lnv_unix_decode_text_(p->allocator, kind, data, len, &clean, &clen, &ccap);
                lnv_free(p->allocator, data, cap, 1u);
                data = clean;
                len = clen;
                cap = ccap;
            }
            p->woken = true;
            lnv_clip_read_done_(p, it, r, rtype, data, len);
            if (data != NULL) lnv_free(p->allocator, data, cap, 1u);
        }
    }

    if (reads->reader != NULL && reads->reader->active_id == 0u) {
        lnv_x11a_begin_next_(p, reads);
    }
}

void lnv_clip_aside_end_(LnvClipReads_ *reads)
{
    LnvClipReader_ *rd = reads->reader;
    if (rd == NULL) return;
    if (rd->active_id != 0u) {
        (void)rd->api->delete_property(rd->dpy, rd->win, rd->a_prop);
        (void)rd->api->flush(rd->dpy);
        lnv_unix_recv_free_(&rd->buf);
    }
    reads->reader = NULL;
    lnv_free(rd->p->allocator, rd, sizeof(*rd), LNV_ALIGNOF(LnvClipReader_));
}

#endif
