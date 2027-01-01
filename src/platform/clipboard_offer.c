/*
 * Lunivect Platform - content for the clipboard and for a drag that is made when it is asked for, and reading without waiting
 * (RFC-0040 §6.2, §7): the part that does not depend on the system, and what is done where the system cannot ask later.
 * SPDX-License-Identifier: MIT
 */
#include "clip_formats.h"
#include "clipboard_offer.h"
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
#  include "x11_internal.h"
#  include "wayland_internal.h"
#endif

#include <string.h>

/* Whether the clipboard is that of Windows itself and not one of a host. */
static bool lnv_clip_is_native_win32_(const LnvPlatform *p)
{
#if defined(_WIN32)
    return p->kind != LNV_PLATFORM_BACKEND_HOST;
#else
    LNV_UNUSED(p);
    return false;
#endif
}

/* Whether the clipboard is native X11 (RFC-0040 PR #6) and not a host or Wayland. */
static bool lnv_clip_is_native_x11_(const LnvPlatform *p)
{
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    return p->kind != LNV_PLATFORM_BACKEND_HOST && lnv_x11c_is_x11_driver_();
#else
    LNV_UNUSED(p);
    return false;
#endif
}

/* Whether the clipboard is native Wayland (RFC-0040 PR #7) and not a host or X11. */
static bool lnv_clip_is_native_wayland_(const LnvPlatform *p)
{
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    return p->kind != LNV_PLATFORM_BACKEND_HOST && lnv_wl_is_wayland_driver_();
#else
    LNV_UNUSED(p);
    return false;
#endif
}

/* Whether reading runs asynchronously (worker thread on Windows/iOS, non-blocking on X11/Wayland). */
static bool lnv_clip_reads_aside_(const LnvPlatform *p)
{
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    return lnv_clip_is_native_x11_(p) || lnv_clip_is_native_wayland_(p);
#elif defined(LNV_CLIP_ASIDE_)
    return p->kind != LNV_PLATFORM_BACKEND_HOST;
#else
    LNV_UNUSED(p);
    return false;
#endif
}

typedef enum LnvClipCap_ {
    LNV_CLIP_CAP_SET_DATA_,
    LNV_CLIP_CAP_SET_TEXT_,
    LNV_CLIP_CAP_GET_DATA_,
    LNV_CLIP_CAP_GET_TEXT_,
    LNV_CLIP_CAP_HAS_FORMAT_,
    LNV_CLIP_CAP_LIST_FORMATS_
} LnvClipCap_;

/* The host backend fills every vtable slot with a wrapper; real support depends on p->host.*. */
static bool lnv_clip_has_cap_(const LnvPlatform *p, LnvClipCap_ cap)
{
    const bool host = p->kind == LNV_PLATFORM_BACKEND_HOST;
    switch (cap) {
    case LNV_CLIP_CAP_SET_DATA_: return p->be->clipboard_set_data != NULL && (!host || p->host.set_clipboard_data != NULL);
    case LNV_CLIP_CAP_SET_TEXT_: return p->be->clipboard_set_text != NULL && (!host || p->host.set_clipboard_text != NULL);
    case LNV_CLIP_CAP_GET_DATA_: return p->be->clipboard_get_data != NULL && (!host || p->host.get_clipboard_data != NULL);
    case LNV_CLIP_CAP_GET_TEXT_: return p->be->clipboard_get_text != NULL && (!host || p->host.get_clipboard_text != NULL);
    case LNV_CLIP_CAP_HAS_FORMAT_: return p->be->clipboard_has_format != NULL && (!host || p->host.has_clipboard_format != NULL);
    case LNV_CLIP_CAP_LIST_FORMATS_: return p->be->clipboard_list_formats != NULL && (!host || p->host.list_clipboard_formats != NULL);
    }
    return false;
}

/* ==== Offers ====================================================================================================== */

LnvResult lnv_clip_offer_provide_(LnvPlatform *p, LnvClipOffer_ *o, uint32_t type, LnvStrBuf *out)
{
    const bool before = p->in_provide;
    LnvResult r;
    lnv_strbuf_clear(out);
    o->busy++;
    p->in_provide = true;
    lnv_platform_call_out_(p, true);
    r = o->offer.provide(o->offer.user, o->offer.types[type], out);
    lnv_platform_call_back_(p, true);
    p->in_provide = before;
    o->busy--;
    if (r == LNV_OK && out->len > LNV_TRANSFER_MAX_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    if (r != LNV_OK) {
        lnv_strbuf_clear(out);
        LNV_LOG_WARNF(p->ctx, "platform", "%s: the content of '%s' could not be made (%s)", o->what, o->canon[type], lnv_result_name(r));
    } else if (out->len == 0u) {
        o->empty |= (uint64_t)1u << type;
    }
    return r;
}

bool lnv_clip_offer_is_files_(const LnvClipOffer_ *o, uint32_t type)
{
    return strcmp(o->canon[type], "text/uri-list") == 0;
}

LnvResult lnv_clip_offer_files_(LnvPlatform *p, LnvClipOffer_ *o)
{
    const bool before = p->in_provide;
    if (o->offer.make_files == NULL || o->files_made) return o->files_result;
    o->files_made = true;
    o->busy++;
    p->in_provide = true;
    lnv_platform_call_out_(p, true);
    o->files_result = o->offer.make_files(o->offer.user);
    lnv_platform_call_back_(p, true);
    p->in_provide = before;
    o->busy--;
    if (o->files_result != LNV_OK) {
        LNV_LOG_WARNF(p->ctx, "platform", "%s: the files could not be made (%s)", o->what, lnv_result_name(o->files_result));
    }
    return o->files_result;
}

LnvResult lnv_clip_offer_paste_(LnvPlatform *p, LnvClipOffer_ *o, uint32_t type, LnvStrBuf *out)
{
    LnvResult r = lnv_clip_offer_provide_(p, o, type, out);
    if (r == LNV_OK && out->len > 0u && !o->lost && lnv_clip_offer_is_files_(o, type)) {
        r = lnv_clip_offer_files_(p, o);
        if (r != LNV_OK) lnv_strbuf_clear(out);
    }
    return r;
}

void lnv_clip_offer_free_(LnvPlatform *p, LnvClipOffer_ *o)
{
    lnv_free(p->allocator, o, o->bytes, LNV_ALIGNOF(LnvClipOffer_));
}

void lnv_clip_offer_end_(LnvPlatform *p, LnvClipOffer_ *o)
{
    const bool before = p->in_provide;
    o->lost = true;
    if (p->clip_offer == o) p->clip_offer = NULL;
    if (o->busy > 0u) return;
    if (o->offer.release != NULL) {
        p->in_provide = true;
        lnv_platform_call_out_(p, true);
        o->offer.release(o->offer.user);
        lnv_platform_call_back_(p, true);
        p->in_provide = before;
    }
    lnv_clip_offer_free_(p, o);
}

LnvClipOffer_ *lnv_clip_offer_copy_(LnvPlatform *p, const LnvDataOffer *offer, const char *what, LnvResult *out_r, const char *fn)
{
    char seen[LNV_TRANSFER_MAX_TYPES][LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint32_t n;
    char (*canon)[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    const char **types, **names;
    LnvClipOffer_ *o;
    size_t bytes, text = 0u;
    char *at;
    uint32_t i, k, count = 0u;
    bool plain = false;
    if (!LNV_DESC_HAS(offer, LnvDataOffer, user) || offer->provide == NULL || offer->types == NULL || offer->type_count == 0u) {
        *out_r = lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: no types, no `provide`, or a wrong `size`", fn);
        return NULL;
    }
    n = offer->type_count;
    if (n > LNV_TRANSFER_MAX_TYPES) {
        *out_r = lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: more than %u types", fn, (unsigned)LNV_TRANSFER_MAX_TYPES);
        return NULL;
    }
    for (i = 0u; i < n; ++i) {
        if (!lnv_platform_mime_canonicalize_(offer->types[i], seen[i], NULL)) {   /* NULL is none either */
            *out_r = lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: types[%u] is no MIME type", fn, (unsigned)i);
            return NULL;
        }
        /* Compare against every prior input entry, not only kept ones, so skipped plain-text aliases still catch duplicates. */
        for (k = 0u; k < i; ++k) {
            if (strcmp(seen[k], seen[i]) == 0) {
                *out_r = lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: '%s' is there twice", fn, seen[i]);
                return NULL;
            }
        }
        text += strlen(offer->types[i]) + 1u;             /* at most 129 each: it is a MIME type */
    }
    bytes = sizeof(LnvClipOffer_) + 2u * n * sizeof(char *) + 2u * n * sizeof(LnvClipSlot_) + n * sizeof(*canon) + text;
    o = (LnvClipOffer_ *)lnv_alloc(p->allocator, bytes, LNV_ALIGNOF(LnvClipOffer_));
    if (o == NULL) {
        *out_r = lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        return NULL;
    }
    memset(o, 0, sizeof(*o));
    o->bytes = bytes;
    at = (char *)o + sizeof(LnvClipOffer_);                /* one after the other, those that want to be aligned first */
    types = (const char **)(void *)at;
    names = types + n;
    at += 2u * n * sizeof(char *);
    o->slots = (LnvClipSlot_ *)(void *)at;
    at += 2u * n * sizeof(LnvClipSlot_);
    canon = (char (*)[LNV_CLIPBOARD_MAX_MIME_LEN + 1u])(void *)at;
    at += n * sizeof(*canon);
    for (i = 0u; i < n; ++i) {
        const size_t len = strlen(offer->types[i]) + 1u;
        if (lnv_platform_mime_is_plain_utf8_(seen[i])) {
            if (plain) continue;
            plain = true;
        }
        memcpy(canon[count], seen[i], strlen(seen[i]) + 1u);
        memcpy(at, offer->types[i], len);
        types[count] = at;
        names[count] = canon[count];
        at += len;
        ++count;
    }
    o->what = what;
    o->offer.size = (uint32_t)sizeof(LnvDataOffer);
    o->offer.provide = offer->provide;
    o->offer.release = offer->release;
    o->offer.user = offer->user;
    if (LNV_DESC_HAS(offer, LnvDataOffer, make_files)) o->offer.make_files = offer->make_files;
    o->offer.types = types;
    o->offer.type_count = count;
    o->canon = names;
    return o;
}

/* Hands over what has been made. A host can have a clipboard only for text. */
static LnvResult lnv_clip_put_now_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count, const char *fn)
{
    uint32_t i;
    if (lnv_clip_has_cap_(p, LNV_CLIP_CAP_SET_DATA_)) {
        return lnv_platform_clipboard_set_data(p, items, count);
    }
    for (i = 0u; i < count; ++i) {
        if (lnv_platform_mime_is_plain_utf8_(items[i].mime_type)) {
            return p->be->clipboard_set_text(p, items[i].size > 0u ? (const char *)items[i].data : "");   /* it ends with a NUL */
        }
    }
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: the clipboard only takes text", fn);
}

/* Where nobody asks later. */
static LnvResult lnv_clip_offer_now_(LnvPlatform *p, LnvClipOffer_ *o, const char *fn)
{
    const uint32_t n = o->offer.type_count;
    const size_t bytes = n * (sizeof(LnvStrBuf) + sizeof(LnvClipboardItem));
    LnvStrBuf *made = (LnvStrBuf *)lnv_alloc(p->allocator, bytes, LNV_ALIGNOF(LnvStrBuf));
    LnvClipboardItem *items;
    LnvResult r, first = LNV_OK;
    size_t total = 0u;
    uint32_t i, count = 0u;
    if (made == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    items = (LnvClipboardItem *)(void *)(made + n);
    for (i = 0u; i < n; ++i) {
        lnv_strbuf_init(&made[i], p->allocator);
        r = lnv_clip_offer_paste_(p, o, i, &made[i]);
        if (r == LNV_OK && made[i].len > 0u && lnv_platform_mime_is_plain_utf8_(o->canon[i]) &&
            (memchr(made[i].data, 0, made[i].len) != NULL || !lnv_utf8_validate(made[i].data, made[i].len, NULL))) {
            LNV_LOG_WARNF(p->ctx, "platform", "clipboard: the content of '%s' is no UTF-8 text", o->canon[i]);
            r = LNV_ERR_INVALID_DATA;                      /* the others need not suffer from that */
        }
        if (r == LNV_OK && made[i].len > LNV_TRANSFER_MAX_BYTES - total) {
            LNV_LOG_WARNF(p->ctx, "platform", "clipboard: '%s' is left out, there is more than 64 MiB", o->canon[i]);
            r = LNV_ERR_LIMIT_EXCEEDED;
        }
        if (r != LNV_OK) {
            lnv_strbuf_destroy(&made[i]);
            if (first == LNV_OK) first = r;
            continue;
        }
        total += made[i].len;
        items[count].mime_type = o->canon[i];
        items[count].data = made[i].len > 0u ? (const uint8_t *)made[i].data : NULL;
        items[count].size = made[i].len;
        ++count;
    }
    r = count > 0u ? lnv_clip_put_now_(p, items, count, fn) : lnv_platform_fail_(p, first, "%s: no content could be made", fn);
    for (i = 0u; i < n; ++i) lnv_strbuf_destroy(&made[i]);
    lnv_free(p->allocator, made, bytes, LNV_ALIGNOF(LnvStrBuf));
    return r;
}

/* The platform goes: what nobody has asked for has to be there when it is gone. Worth a second of waiting for others. */
static void lnv_clip_offer_last_(LnvPlatform *p)
{
#if defined(_WIN32)
    if (p->clip_offer != NULL) (void)lnv_win32_clip_offer_flush_(p, 60u, "lnv_platform_destroy");
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    if (p->clip_offer != NULL && lnv_clip_is_native_x11_(p)) {
        (void)lnv_x11_clip_offer_flush_(p, 1000u, "lnv_platform_destroy");
    }
#endif
#if defined(LNV_CLIP_COCOA_)
    lnv_cocoa_clip_offer_flush_(p);
#endif
    if (p->clip_offer != NULL) lnv_clip_offer_end_(p, p->clip_offer);
}

LnvResult lnv_platform_clipboard_set_offer(LnvPlatform *platform, const LnvDataOffer *offer)
{
    static const char fn[] = "lnv_platform_clipboard_set_offer";
    LnvClipOffer_ *o;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && offer != NULL);
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
    o = lnv_clip_offer_copy_(platform, offer, "clipboard", &r, fn);
    if (o == NULL) return r;
    if (!lnv_clip_has_cap_(platform, LNV_CLIP_CAP_SET_DATA_) && !lnv_clip_has_cap_(platform, LNV_CLIP_CAP_SET_TEXT_)) {
        lnv_clip_offer_free_(platform, o);
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, platform->be->name);
    }
    platform->clip_offer_last = lnv_clip_offer_last_;
#if defined(LNV_CLIP_HAS_CONV_)
    platform->clip_conv = lnv_clip_conv_();
#endif
#if defined(LNV_CLIP_COCOA_)
    if (platform->kind != LNV_PLATFORM_BACKEND_HOST) {
        r = lnv_cocoa_clip_offer_put_(platform, o, fn);
        if (r != LNV_OK) lnv_clip_offer_free_(platform, o);
        return r;
    }
#endif
    if (lnv_clip_is_native_win32_(platform)) {
#if defined(_WIN32)
        r = lnv_win32_clip_offer_put_(platform, o, fn);
#endif
    } else if (lnv_clip_is_native_x11_(platform)) {
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_x11_clip_offer_put_(platform, o, fn);
#endif
    } else if (lnv_clip_is_native_wayland_(platform)) {
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        r = lnv_wl_clip_offer_put_(platform, o, fn);
#endif
    } else {
        r = lnv_clip_offer_now_(platform, o, fn);
        if (r == LNV_OK) {
            lnv_clip_offer_end_(platform, o);
            return LNV_OK;
        }
    }
    if (r != LNV_OK) lnv_clip_offer_free_(platform, o);
    return r;
}

LnvResult lnv_platform_clipboard_flush(LnvPlatform *platform)
{
    static const char fn[] = "lnv_platform_clipboard_flush";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
#if defined(__linux__) && !defined(__ANDROID__)
    if (platform->kind != LNV_PLATFORM_BACKEND_HOST) {
#  if defined(LNV_PLATFORM_HAS_SDL3)
        if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_offer_flush_(platform, 2000u, fn);
#  endif
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: nothing keeps the clipboard here", fn);
    }
#endif
#if defined(_WIN32)
    if (platform->clip_offer != NULL) return lnv_win32_clip_offer_flush_(platform, 12u, fn);
#endif
#if defined(LNV_CLIP_COCOA_)
    lnv_cocoa_clip_offer_flush_(platform);
#endif
    return LNV_OK;                                         /* everything has been made already */
}

/* ==== Reading ===================================================================================================== */

void lnv_clip_read_done_(LnvPlatform *p, LnvClipRead_ *read, LnvResult result, const char *type, const uint8_t *data, size_t size)
{
    LnvClipReads_ *reads = p->clip_reads;
    LnvClipRead_ *before = NULL, *it = reads->first;
    LnvClipRead_ done = *read;
    for (; it != read; it = it->next) before = it;
    if (before != NULL) before->next = read->next;
    else reads->first = read->next;
    if (reads->last == read) reads->last = before;
    reads->count--;
    lnv_free(p->allocator, read, sizeof(*read), LNV_ALIGNOF(LnvClipRead_));
    if (done.cancelled) result = LNV_ERR_CANCELLED;
    lnv_platform_call_out_(p, false);
    done.fn(done.user, result, result == LNV_OK ? type : done.want, result == LNV_OK && size > 0u ? data : NULL,
            result == LNV_OK ? size : 0u);
    lnv_platform_call_back_(p, false);
}

/* The first type on the clipboard that fits to "image/" + "*". */
#if !defined(LNV_CLIP_ASIDE_)
static
#endif
bool lnv_clip_first_of_(LnvPlatform *p, const char *want, char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u])
{
    LnvStrBuf list;
    uint32_t n = 0u;
    size_t at = 0u;
    const size_t len = want[0] == '*' ? 0u : strlen(want) - 1u;
    bool found = false;
    lnv_strbuf_init(&list, p->allocator);
    if (lnv_clip_has_cap_(p, LNV_CLIP_CAP_LIST_FORMATS_) && p->be->clipboard_list_formats(p, &list, &n) == LNV_OK) {
        while (at < list.len && !found) {
            const size_t left = list.len - at;
            const char *name = list.data + at;
            const char *nul = (const char *)memchr(name, 0, left);
            const size_t name_len = nul != NULL ? (size_t)(nul - name) : left;
            found = name_len >= len && memcmp(name, want, len) == 0 && name_len <= LNV_CLIPBOARD_MAX_MIME_LEN && name_len > 0u;
            if (found) {
                memcpy(type, name, name_len);
                type[name_len] = '\0';
            }
            at += name_len + 1u;
        }
    }
    lnv_strbuf_destroy(&list);
    return found;
}

/* Where there is no other thread for it: here and now. */
static void lnv_clip_read_now_(LnvPlatform *p, LnvClipRead_ *read)
{
    char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    const size_t len = strlen(read->want);
    const bool any = read->want[len - 1u] == '*' && read->want[len - 2u] == '/';
    const bool only_text = !lnv_clip_has_cap_(p, LNV_CLIP_CAP_GET_DATA_);
    uint8_t *data = NULL;
    size_t size = 0u;
    LnvStrBuf text;
    LnvResult r = LNV_ERR_NOT_FOUND;
    if (read->cancelled) {
        lnv_clip_read_done_(p, read, LNV_ERR_CANCELLED, NULL, NULL, 0u);
        return;
    }
    memcpy(type, read->want, len + 1u);
    if (only_text) {
        lnv_strbuf_init(&text, p->allocator);
        if (lnv_platform_mime_is_plain_utf8_(type) || strcmp(type, "text/*") == 0 || strcmp(type, "*/*") == 0) {
            r = p->be->clipboard_get_text(p, &text);
            if (r == LNV_OK && text.len == 0u) r = LNV_ERR_NOT_FOUND;
            if (r == LNV_OK && text.len > LNV_TRANSFER_MAX_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
        }
        lnv_clip_read_done_(p, read, r, any ? "text/plain" : type, (const uint8_t *)text.data, text.len);
        lnv_strbuf_destroy(&text);
        return;
    }
    if (any ? lnv_clip_first_of_(p, read->want, type)
            : !lnv_clip_has_cap_(p, LNV_CLIP_CAP_HAS_FORMAT_) || p->be->clipboard_has_format(p, type)) {
        r = p->be->clipboard_get_data(p, type, &data, &size);
    }
    /* The same name for plain text everywhere. */
    lnv_clip_read_done_(p, read, r, any && lnv_platform_mime_is_plain_utf8_(type) ? "text/plain" : type, data, size);
    if (r == LNV_OK) lnv_platform_clipboard_free(p, data);
}

static void lnv_clip_reads_pump_(LnvPlatform *p)
{
    LnvClipReads_ *reads = p->clip_reads;
    const uint64_t end = reads->next_id;                   /* what `fn` starts is for the next time */
    LnvClipRead_ *read;
#if defined(LNV_CLIP_ASIDE_)
    if (reads->reader != NULL) {
#  if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        if (lnv_clip_is_native_wayland_(p)) lnv_wl_clip_aside_take_(p, reads);
        else
#  endif
        lnv_clip_aside_take_(p, reads);
    }
#endif
    for (read = reads->first; read != NULL; read = reads->first) {
        while (read != NULL && !(read->id < end && (read->cancelled || !lnv_clip_reads_aside_(p)))) read = read->next;
        if (read == NULL) break;
        lnv_clip_read_now_(p, read);
    }
}

static void lnv_clip_reads_end_(LnvPlatform *p)
{
    LnvClipReads_ *reads = p->clip_reads;
    reads->closing = true;
#if defined(LNV_CLIP_ASIDE_)
    if (reads->reader != NULL) {
#  if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        if (lnv_clip_is_native_wayland_(p)) lnv_wl_clip_aside_end_(reads);
        else
#  endif
        lnv_clip_aside_end_(reads);
    }
#endif
    while (reads->first != NULL) lnv_clip_read_done_(p, reads->first, LNV_ERR_CANCELLED, NULL, NULL, 0u);
    lnv_free(p->allocator, reads, sizeof(*reads), LNV_ALIGNOF(LnvClipReads_));
    p->clip_reads = NULL;
    p->clip_reads_pump = NULL;
    p->clip_reads_end = NULL;
}

LnvResult lnv_platform_clipboard_read_async(LnvPlatform *platform, const char *type, LnvClipboardReadFn fn, void *user,
                                            uint64_t *out_read_id)
{
    static const char name[] = "lnv_platform_clipboard_read_async";
    char want[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvClipReads_ *reads;
    LnvClipRead_ *read;
    LnvResult r;
    if (out_read_id != NULL) *out_read_id = 0u;
    LNV_VERIFY_ARG(platform != NULL && type != NULL && fn != NULL);
    r = lnv_platform_clip_enter_(platform, name);
    if (r != LNV_OK) return r;
    if (!lnv_platform_mime_canonicalize_(type, want, NULL)) {   /* '*' is a letter for it */
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: no MIME type", name);
    }
    if (!lnv_clip_has_cap_(platform, LNV_CLIP_CAP_GET_DATA_) && !lnv_clip_has_cap_(platform, LNV_CLIP_CAP_GET_TEXT_)) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", name, platform->be->name);
    }
    reads = platform->clip_reads;
    if (reads == NULL) {
        reads = (LnvClipReads_ *)lnv_alloc(platform->allocator, sizeof(*reads), LNV_ALIGNOF(LnvClipReads_));
        if (reads == NULL) return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", name);
        memset(reads, 0, sizeof(*reads));
        reads->next_id = 1u;
        platform->clip_reads = reads;
        platform->clip_reads_pump = lnv_clip_reads_pump_;
        platform->clip_reads_end = lnv_clip_reads_end_;
    }
    if (reads->closing) return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION, "%s: the platform is being destroyed", name);
    if (reads->count >= LNV_CLIP_MAX_READS_) {
        return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED, "%s: %u reads are running already", name, (unsigned)reads->count);
    }
    read = (LnvClipRead_ *)lnv_alloc(platform->allocator, sizeof(*read), LNV_ALIGNOF(LnvClipRead_));
    if (read == NULL) return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", name);
    memset(read, 0, sizeof(*read));
    read->id = reads->next_id;
    read->fn = fn;
    read->user = user;
    memcpy(read->want, want, sizeof(want));
#if defined(_WIN32)
    platform->clip_conv = lnv_clip_conv_();
#endif
#if defined(LNV_CLIP_ASIDE_)
    if (lnv_clip_reads_aside_(platform)) {
#  if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        if (lnv_clip_is_native_wayland_(platform)) r = lnv_wl_clip_aside_start_(platform, reads, read);
        else
#  endif
        r = lnv_clip_aside_start_(platform, reads, read);
        if (r != LNV_OK) {
            lnv_free(platform->allocator, read, sizeof(*read), LNV_ALIGNOF(LnvClipRead_));
            return lnv_platform_fail_(platform, r, "%s: no thread to read with", name);
        }
    }
#endif
    reads->next_id++;
    reads->count++;
    if (reads->last != NULL) reads->last->next = read;
    else reads->first = read;
    reads->last = read;
    if (out_read_id != NULL) *out_read_id = read->id;
    if (!lnv_clip_reads_aside_(platform)) platform->be->wake(platform);   /* nobody else ends the next wait */
    return LNV_OK;
}

LnvResult lnv_platform_clipboard_cancel_read(LnvPlatform *platform, uint64_t read_id)
{
    static const char fn[] = "lnv_platform_clipboard_cancel_read";
    LnvClipRead_ *read;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && read_id != 0u);
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
    read = platform->clip_reads != NULL ? platform->clip_reads->first : NULL;
    while (read != NULL && read->id != read_id) read = read->next;
    if (read == NULL || read->cancelled) return LNV_ERR_NOT_FOUND;   /* not worth a line in the log: it can end at any time */
    read->cancelled = true;
#if defined(LNV_CLIP_ASIDE_)
    if (platform->clip_reads->reader != NULL) {
#  if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
        if (lnv_clip_is_native_wayland_(platform)) lnv_wl_clip_aside_forget_(platform->clip_reads, read_id);
        else
#  endif
        lnv_clip_aside_forget_(platform->clip_reads, read_id);
    }
#endif
    platform->be->wake(platform);
    return LNV_OK;
}
