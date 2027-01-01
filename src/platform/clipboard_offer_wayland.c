/*
 * Lunivect Platform - Linux Wayland lazy clipboard offers & non-blocking read_async (RFC-0040 §7, PR #7).
 * SPDX-License-Identifier: MIT
 *
 * Linked ONLY into programs that call lnv_platform_clipboard_set_offer / read_async / cancel_read.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "clipboard_offer.h"
#include "wayland_internal.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct LnvWlAsyncSlot_ {
    bool active;
    uint64_t read_id;
    int fd;
    bool self_read;
    bool is_wildcard;
    bool done;
    LnvResult result;
    char want[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char resolved_type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvUnixTypeKind_ kind;
    LnvUnixRecvBuf_ buf;
} LnvWlAsyncSlot_;

typedef struct LnvWlClipReader_ {
    LnvPlatform *p;
    LnvWlAsyncSlot_ slots[LNV_CLIP_MAX_READS_];
} LnvWlClipReader_;

/* ==== Lazy offer hooks (called via clipboard_wayland.c) ====================================== */

static bool lnv_wlco_has_offer_(const LnvPlatform *p)
{
    return p->clip_offer != NULL && !p->clip_offer->lost;
}

static void lnv_wlco_on_clear_(LnvPlatform *p)
{
    if (p->clip_offer != NULL) lnv_clip_offer_end_(p, p->clip_offer);
}

static uint32_t lnv_wlco_list_types_(const LnvPlatform *p, const char **out_names, uint32_t cap)
{
    const LnvClipOffer_ *o = p->clip_offer;
    uint32_t i, n = 0u;
    if (o == NULL || o->lost) return 0u;
    for (i = 0u; i < o->offer.type_count && n < cap; ++i) out_names[n++] = o->canon[i];
    return n;
}

static bool lnv_wlco_provide_mime_(LnvPlatform *p, const char *mime, uint8_t **out_bytes, size_t *out_len)
{
    LnvClipOffer_ *o = p->clip_offer;
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    bool want_plain = false;
    uint32_t i, match = UINT32_MAX;
    LnvStrBuf sb;
    LnvResult r;

    *out_bytes = NULL;
    *out_len = 0u;
    if (o == NULL || o->lost || mime == NULL) return false;
    if (strcmp(mime, "UTF8_STRING") == 0 || strcmp(mime, "STRING") == 0 || strcmp(mime, "TEXT") == 0) {
        want_plain = true;
        canon[0] = '\0';
    } else if (lnv_platform_mime_canonicalize_(mime, canon, NULL)) {
        want_plain = lnv_platform_mime_is_plain_utf8_(canon);
    } else {
        return false;
    }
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
        r = LNV_ERR_INVALID_DATA;
    }
    if (r != LNV_OK) {
        lnv_strbuf_destroy(&sb);
        return false;
    }
    if (sb.len > 0u) {
        uint8_t *copy = (uint8_t *)malloc(sb.len);
        if (copy == NULL) {
            lnv_strbuf_destroy(&sb);
            return false;
        }
        memcpy(copy, sb.data, sb.len);
        *out_bytes = copy;
        *out_len = sb.len;
    }
    lnv_strbuf_destroy(&sb);
    return true;
}

static const LnvWlClipOfferHooks_ lnv_wlco_hooks_ = {
    lnv_wlco_has_offer_, lnv_wlco_on_clear_, lnv_wlco_list_types_, lnv_wlco_provide_mime_
};

LnvResult lnv_wl_clip_offer_put_(LnvPlatform *p, struct LnvClipOffer_ *o, const char *fn)
{
    LnvResult r = lnv_wl_clip_install_offer_(p, &lnv_wlco_hooks_, o->canon, o->offer.type_count, fn);
    if (r != LNV_OK) return r;
    /* Install p->clip_offer BEFORE pumping sends that arrived during set_selection's roundtrip. */
    p->clip_offer = o;
    lnv_wl_clip_pump_(p);
    return LNV_OK;
}

/* ==== Non-blocking async clipboard reader ==================================================== */

static void lnv_wlco_slot_close_(LnvWlClipReader_ *rd, LnvWlAsyncSlot_ *sl)
{
    if (sl->fd >= 0) {
        LnvWlDragState_ *st = (rd != NULL && rd->p != NULL) ? (LnvWlDragState_ *)lnv_sdl_wayland_drag_state_(rd->p) : NULL;
        (void)close(sl->fd);
        sl->fd = -1;
        if (st != NULL) lnv_wl_core_adjust_pending_(st, -1);
    }
    lnv_unix_recv_free_(&sl->buf);
    memset(sl, 0, sizeof(*sl));
    sl->fd = -1;
}

static LnvClipRead_ *lnv_wlco_find_read_(LnvClipReads_ *reads, uint64_t id)
{
    LnvClipRead_ *it = (reads != NULL) ? reads->first : NULL;
    while (it != NULL && it->id != id) it = it->next;
    return it;
}

LnvResult lnv_wl_clip_aside_start_(LnvPlatform *p, struct LnvClipReads_ *reads, const struct LnvClipRead_ *read)
{
    LnvWlClipReader_ *rd = (LnvWlClipReader_ *)(void *)reads->reader;
    LnvWlDragState_ *st = (LnvWlDragState_ *)lnv_sdl_wayland_drag_state_(p);
    LnvWlAsyncSlot_ *sl = NULL;
    uint32_t i;
    size_t wlen = strlen(read->want);

    if (rd == NULL) {
        rd = (LnvWlClipReader_ *)lnv_alloc(p->allocator, sizeof(LnvWlClipReader_), LNV_ALIGNOF(LnvWlClipReader_));
        if (rd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(rd, 0, sizeof(*rd));
        rd->p = p;
        for (i = 0u; i < LNV_CLIP_MAX_READS_; ++i) rd->slots[i].fd = -1;
        reads->reader = (struct LnvClipReader_ *)(void *)rd;
    }
    for (i = 0u; i < LNV_CLIP_MAX_READS_; ++i) {
        if (!rd->slots[i].active) { sl = &rd->slots[i]; break; }
    }
    if (sl == NULL) return LNV_ERR_LIMIT_EXCEEDED;

    memset(sl, 0, sizeof(*sl));
    sl->active = true;
    sl->fd = -1;
    sl->read_id = read->id;
    memcpy(sl->want, read->want, sizeof(sl->want));
    sl->is_wildcard = (wlen >= 2u && read->want[wlen - 1u] == '*' && read->want[wlen - 2u] == '/');

    if (st == NULL || !lnv_wl_core_has_seat_and_ddm_(st)) {
        sl->done = true;
        sl->result = LNV_ERR_NOT_FOUND;
        p->be->wake(p);
        return LNV_OK;
    }
    lnv_wl_core_set_keep_dd_(st, LNV_WL_KEEP_DD_CLIP_, true);
    (void)lnv_wl_core_ensure_dd_(st);
    lnv_wl_core_dispatch_default_nb_(st);

    if (lnv_wl_clip_we_own_(p)) {
        LnvUnixTypeList_ list;
        const LnvUnixTypeEntry_ *e;
        sl->self_read = true;
        if (lnv_wl_clip_list_own_(p, &list) == LNV_OK && (e = lnv_unix_types_find_(&list, read->want)) != NULL) {
            snprintf(sl->resolved_type, sizeof(sl->resolved_type), "%s",
                     (sl->is_wildcard && lnv_platform_mime_is_plain_utf8_(e->canon)) ? "text/plain" : e->canon);
            sl->kind = e->kind;
        } else {
            sl->done = true;
            sl->result = LNV_ERR_NOT_FOUND;
        }
        p->be->wake(p);
        return LNV_OK;
    }

    {
        LnvWlOffer_ *offer = lnv_wl_core_sel_offer_(st);
        const LnvUnixTypeEntry_ *e;
        const LnvWlApi_ *api = lnv_wl_core_api_(st);
        int fds[2];
        if (offer == NULL || offer->proxy == NULL ||
            (e = lnv_unix_types_find_(&offer->types, read->want)) == NULL) {
            sl->done = true;
            sl->result = LNV_ERR_NOT_FOUND;
            p->be->wake(p);
            return LNV_OK;
        }
        if (!lnv_wl_core_make_recv_pipe_(fds)) {
            sl->done = true;
            sl->result = LNV_ERR_IO;
            p->be->wake(p);
            return LNV_OK;
        }
        snprintf(sl->resolved_type, sizeof(sl->resolved_type), "%s",
                 (sl->is_wildcard && lnv_platform_mime_is_plain_utf8_(e->canon)) ? "text/plain" : e->canon);
        sl->kind = e->kind;
        sl->fd = fds[0];
        lnv_wl_core_adjust_pending_(st, 1);
        lnv_unix_recv_init_(&sl->buf, p->allocator, lnv_time_now_ns(),
                            LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
        api->proxy_marshal((struct wl_proxy *)offer->proxy, LNV_WL_DATA_OFFER_RECEIVE_, e->wire_name, fds[1]);
        (void)api->display_flush(lnv_wl_core_display_(st));
        (void)close(fds[1]);
    }
    return LNV_OK;
}

void lnv_wl_clip_aside_forget_(struct LnvClipReads_ *reads, uint64_t id)
{
    LnvWlClipReader_ *rd = (reads != NULL) ? (LnvWlClipReader_ *)(void *)reads->reader : NULL;
    uint32_t i;
    if (rd == NULL) return;
    for (i = 0u; i < LNV_CLIP_MAX_READS_; ++i) {
        if (rd->slots[i].active && rd->slots[i].read_id == id) {
            lnv_wlco_slot_close_(rd, &rd->slots[i]);
            break;
        }
    }
}

void lnv_wl_clip_aside_take_(LnvPlatform *p, struct LnvClipReads_ *reads)
{
    LnvWlClipReader_ *rd = (reads != NULL) ? (LnvWlClipReader_ *)(void *)reads->reader : NULL;
    uint32_t i;
    int64_t now;
    if (rd == NULL) return;
    now = lnv_time_now_ns();

    for (i = 0u; i < LNV_CLIP_MAX_READS_; ++i) {
        LnvWlAsyncSlot_ *sl = &rd->slots[i];
        LnvClipRead_ *req;
        if (!sl->active) continue;
        req = lnv_wlco_find_read_(reads, sl->read_id);
        if (req == NULL || req->cancelled) {
            lnv_wlco_slot_close_(rd, sl);
            continue;
        }
        if (sl->self_read && !sl->done) {
            uint8_t *raw = NULL;
            size_t raw_len = 0u, raw_cap = 0u;
            LnvResult r = lnv_wl_clip_read_own_(p, sl->resolved_type, &raw, &raw_len, &raw_cap);
            char rtype[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            memcpy(rtype, sl->resolved_type, sizeof(rtype));
            lnv_wlco_slot_close_(rd, sl);
            lnv_clip_read_done_(p, req, r, rtype, raw, raw_len);
            if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);
            if (p->clip_reads == NULL) return;
            continue;
        }
        if (!sl->done && sl->fd >= 0) {
            uint32_t iters = 0u;
            while (iters < 32u) {
                uint8_t tmp[16384];
                ssize_t n = read(sl->fd, tmp, sizeof(tmp));
                if (n > 0) {
                    LnvResult ar = lnv_unix_recv_append_(&sl->buf, tmp, (size_t)n, now);
                    if (ar != LNV_OK) {
                        sl->done = true;
                        sl->result = ar;
                        break;
                    }
                    iters++;
                    continue;
                }
                if (n == 0) {
                    sl->done = true;
                    sl->result = LNV_OK;
                    break;
                }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    if (lnv_unix_recv_expired_(&sl->buf, now)) {
                        sl->done = true;
                        sl->result = LNV_ERR_TIMEOUT;
                    }
                    break;
                }
                sl->done = true;
                sl->result = LNV_ERR_IO;
                break;
            }
        }
        if (sl->done) {
            LnvResult res = sl->result;
            char rtype[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            LnvUnixTypeKind_ kind = sl->kind;
            uint8_t *raw = NULL;
            size_t raw_len = 0u, raw_cap = 0u;
            memcpy(rtype, sl->resolved_type[0] != '\0' ? sl->resolved_type : sl->want, sizeof(rtype));
            if (res == LNV_OK) lnv_unix_recv_take_(&sl->buf, &raw, &raw_len, &raw_cap);
            lnv_wlco_slot_close_(rd, sl);
            if (res == LNV_OK && kind == LNV_UNIX_TYPE_TEXT_LATIN1_ && raw_len > 0u && raw != NULL) {
                uint8_t *clean = NULL;
                size_t clean_len = 0u, clean_cap = 0u;
                res = lnv_unix_decode_text_(p->allocator, kind, raw, raw_len, &clean, &clean_len, &clean_cap);
                lnv_free(p->allocator, raw, raw_cap, 1u);
                raw = clean;
                raw_len = clean_len;
                raw_cap = clean_cap;
            }
            lnv_clip_read_done_(p, req, res, rtype, raw, raw_len);
            if (raw != NULL) lnv_free(p->allocator, raw, raw_cap, 1u);
            if (p->clip_reads == NULL) return;
        }
    }
}

void lnv_wl_clip_aside_end_(struct LnvClipReads_ *reads)
{
    LnvWlClipReader_ *rd = (reads != NULL) ? (LnvWlClipReader_ *)(void *)reads->reader : NULL;
    uint32_t i;
    if (rd == NULL) return;
    for (i = 0u; i < LNV_CLIP_MAX_READS_; ++i) {
        if (rd->slots[i].active) lnv_wlco_slot_close_(rd, &rd->slots[i]);
    }
    lnv_free(rd->p->allocator, rd, sizeof(LnvWlClipReader_), LNV_ALIGNOF(LnvWlClipReader_));
    reads->reader = NULL;
}

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */
