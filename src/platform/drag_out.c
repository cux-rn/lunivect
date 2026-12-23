/*
 * Lunivect Platform - outgoing OS drag-and-drop validation, payload snapshot, and lifecycle (RFC-0026 §4).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#include <stdlib.h>
#include <string.h>

static bool lnv_drag_is_abs_path_(const char *path, size_t len)
{
    if (len == 0u) return false;
    /* POSIX absolute path or Windows UNC / drive-letter path. */
    if (path[0] == '/') return true;
    if (len >= 3u &&
        ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && (path[2] == '\\' || path[2] == '/')) {
        return true;
    }
    if (len >= 3u && path[0] == '\\' && path[1] == '\\') return true;
    return false;
}

static bool lnv_drag_valid_text_utf8_(const char *s, size_t max_bytes, size_t *out_len)
{
    size_t len = 0u;
    if (s == NULL) return false;
    while (len <= max_bytes && s[len] != '\0') ++len;
    if (len > max_bytes) return false;
    if (len > 0u && !lnv_utf8_validate(s, len, NULL)) return false;
    *out_len = len;
    return true;
}

static uint16_t lnv_drag_rd_u16_(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8u);
}

static uint32_t lnv_drag_rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) | ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

LnvResult lnv_drag_bmp_inspect_(LnvPlatform *p, const uint8_t *data, size_t size, const char *fn,
                                uint32_t *out_bi_size, size_t *out_dib_prefix, size_t *out_bf_off_bits)
{
    const uint8_t *dib;
    size_t dib_sz, rem, mask_sz = 0u, pal_sz = 0u, color_sz = 0u, prefix_sz = 0u, compact_off = 0u;
    uint32_t bf_off_bits, bi_size, bi_comp, bi_clr_used;
    uint16_t bi_bpp;

    if (data == NULL || size < 54u || data[0] != 'B' || data[1] != 'M') {
        return p != NULL
                   ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                        "%s: image/bmp lacks a valid 14-byte BM header + DIB", fn)
                   : LNV_ERR_INVALID_DATA;
    }
    bf_off_bits = lnv_drag_rd_u32_(data + 10u);
    dib = data + 14u;
    dib_sz = size - 14u;
    bi_size = lnv_drag_rd_u32_(dib);
    bi_bpp = lnv_drag_rd_u16_(dib + 14u);
    bi_comp = lnv_drag_rd_u32_(dib + 16u);
    bi_clr_used = lnv_drag_rd_u32_(dib + 32u);
    if (bi_size < 40u || (size_t)bi_size > dib_sz) {
        return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                              "%s: invalid BMP DIB header size %u", fn, (unsigned)bi_size)
                         : LNV_ERR_INVALID_DATA;
    }
    rem = dib_sz - (size_t)bi_size;
    if (bi_comp == 0u /* BI_RGB */ || bi_comp == 1u /* BI_RLE8 */ || bi_comp == 2u /* BI_RLE4 */) {
        if (bi_bpp == 1u || bi_bpp == 2u || bi_bpp == 4u || bi_bpp == 8u) {
            size_t colors = (bi_clr_used == 0u) ? ((size_t)1u << bi_bpp) : (size_t)bi_clr_used;
            if (lnv_mul_overflow_size(colors, 4u, &pal_sz)) return LNV_ERR_INVALID_DATA;
        } else if (bi_bpp == 16u || bi_bpp == 24u || bi_bpp == 32u) {
            if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
                return LNV_ERR_INVALID_DATA;
            }
        } else {
            return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                                  "%s: invalid BMP bit count %u", fn, (unsigned)bi_bpp)
                             : LNV_ERR_INVALID_DATA;
        }
    } else if (bi_comp == 3u /* BI_BITFIELDS */) {
        if (bi_size == 40u) mask_sz = 12u;
        else if (bi_size < 52u) return LNV_ERR_INVALID_DATA;
        if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
            return LNV_ERR_INVALID_DATA;
        }
    } else if (bi_comp == 6u /* BI_ALPHABITFIELDS */) {
        if (bi_size == 40u) mask_sz = 16u;
        else if (bi_size < 56u) return LNV_ERR_INVALID_DATA;
        if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
            return LNV_ERR_INVALID_DATA;
        }
    } else if (bi_comp == 4u /* BI_JPEG */ || bi_comp == 5u /* BI_PNG */) {
        if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
            return LNV_ERR_INVALID_DATA;
        }
    } else {
        return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                              "%s: unknown BMP compression %u", fn, (unsigned)bi_comp)
                         : LNV_ERR_INVALID_DATA;
    }
    if (lnv_add_overflow_size(mask_sz, pal_sz, &color_sz) || color_sz > rem ||
        lnv_add_overflow_size((size_t)bi_size, color_sz, &prefix_sz) ||
        lnv_add_overflow_size(14u, prefix_sz, &compact_off) ||
        (size_t)bf_off_bits < compact_off || (size_t)bf_off_bits > size) {
        return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                              "%s: image/bmp has invalid DIB bounds or bfOffBits", fn)
                         : LNV_ERR_INVALID_DATA;
    }
    if (out_bi_size != NULL) *out_bi_size = bi_size;
    if (out_dib_prefix != NULL) *out_dib_prefix = prefix_sz;
    if (out_bf_off_bits != NULL) *out_bf_off_bits = (size_t)bf_off_bits;
    return LNV_OK;
}

void lnv_drag_payload_free_(const LnvAllocator *a, LnvDragPayload_ *pl)
{
    uint32_t i;
    if (pl == NULL) return;
    if (pl->text_utf8 != NULL) lnv_free(a, pl->text_utf8, pl->text_bytes, 1u);
    if (pl->file_paths != NULL) {
        for (i = 0u; i < pl->file_count; ++i) {
            if (pl->file_paths[i] != NULL) {
                lnv_free(a, pl->file_paths[i], pl->file_path_bytes[i], 1u);
            }
        }
        lnv_free(a, pl->file_paths, (size_t)pl->file_count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (pl->file_path_bytes != NULL) {
        lnv_free(a, pl->file_path_bytes, (size_t)pl->file_count * sizeof(size_t), LNV_ALIGNOF(size_t));
    }
    if (pl->mimes != NULL) {
        for (i = 0u; i < pl->mime_count; ++i) {
            if (pl->mimes[i].data != NULL && pl->mimes[i].size > 0u) {
                lnv_free(a, pl->mimes[i].data, pl->mimes[i].size, 1u);
            }
        }
        lnv_free(a, pl->mimes, (size_t)pl->mime_count * sizeof(LnvDragMimeItem_), LNV_ALIGNOF(LnvDragMimeItem_));
    }
    if (pl->preview_rgba8 != NULL) {
        lnv_free(a, pl->preview_rgba8, pl->preview_bytes, 1u);
    }
    lnv_free(a, pl, sizeof(LnvDragPayload_), LNV_ALIGNOF(LnvDragPayload_));
}

static LnvResult lnv_drag_build_payload_(LnvPlatform *p, const char *fn, const LnvDragDesc *d,
                                         LnvDragPayload_ **out_payload)
{
    const LnvAllocator *a = p->allocator;
    const LnvDragAction valid_mask = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK;
    size_t total_bytes = 0u;
    size_t text_len = 0u;
    size_t prev_bytes = 0u;
    LnvDragPayload_ *pl;
    uint32_t i, j;

    *out_payload = NULL;
    if (d->allowed_actions == 0u || (d->allowed_actions & ~valid_mask) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: invalid allowed_actions 0x%x",
                                  fn, (unsigned)d->allowed_actions);
    }
    if (d->text_utf8 == NULL && d->file_count == 0u && d->mime_count == 0u) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: drag payload cannot be empty", fn);
    }
    if (d->file_count > 0u && d->file_paths_utf8 == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: file_count > 0 with NULL file_paths_utf8", fn);
    }
    if (d->file_count > LNV_DRAG_MAX_FILES) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: file_count exceeds %u",
                                  fn, (unsigned)LNV_DRAG_MAX_FILES);
    }
    if (d->mime_count > 0u && d->mime_items == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: mime_count > 0 with NULL mime_items", fn);
    }
    if (d->mime_count > LNV_DRAG_MAX_MIME_ITEMS) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: mime_count exceeds %u",
                                  fn, (unsigned)LNV_DRAG_MAX_MIME_ITEMS);
    }

    if (d->text_utf8 != NULL) {
        if (!lnv_drag_valid_text_utf8_(d->text_utf8, (size_t)LNV_DRAG_MAX_TOTAL_BYTES, &text_len)) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: text_utf8 must be valid UTF-8 <= %u bytes",
                                      fn, (unsigned)LNV_DRAG_MAX_TOTAL_BYTES);
        }
        if (lnv_add_overflow_size(total_bytes, text_len, &total_bytes) ||
            total_bytes > (size_t)LNV_DRAG_MAX_TOTAL_BYTES) {
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: payload exceeds %u bytes",
                                      fn, (unsigned)LNV_DRAG_MAX_TOTAL_BYTES);
        }
    }

    for (i = 0u; i < d->file_count; ++i) {
        const char *fp = d->file_paths_utf8[i];
        size_t flen = 0u;
        size_t k;
        if (fp == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: file_paths_utf8[%u] is NULL",
                                      fn, (unsigned)i);
        }
        if (!lnv_drag_valid_text_utf8_(fp, LNV_DRAG_MAX_PATH_BYTES, &flen) || flen == 0u) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: file_paths_utf8[%u] must be non-empty valid UTF-8 <= %u bytes",
                                      fn, (unsigned)i, (unsigned)LNV_DRAG_MAX_PATH_BYTES);
        }
        for (k = 0u; k < flen; ++k) {
            unsigned char c = (unsigned char)fp[k];
            if (c < 0x20u || c == 0x7Fu) {
                return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: file_paths_utf8[%u] contains control character", fn, (unsigned)i);
            }
        }
        if (!lnv_drag_is_abs_path_(fp, flen)) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: file_paths_utf8[%u] must be an absolute path", fn, (unsigned)i);
        }
        if (lnv_add_overflow_size(total_bytes, flen, &total_bytes) ||
            total_bytes > (size_t)LNV_DRAG_MAX_TOTAL_BYTES) {
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: total payload exceeds %u bytes",
                                      fn, (unsigned)LNV_DRAG_MAX_TOTAL_BYTES);
        }
    }

    if (d->preview_icon != NULL) {
        size_t px = 0u;
        if (d->preview_icon->width == 0u || d->preview_icon->height == 0u || d->preview_icon->rgba8 == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: preview_icon requires non-zero dimensions and rgba8", fn);
        }
        if (d->preview_icon->width > LNV_DRAG_MAX_PREVIEW_DIM ||
            d->preview_icon->height > LNV_DRAG_MAX_PREVIEW_DIM) {
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: preview_icon exceeds %ux%u",
                                      fn, (unsigned)LNV_DRAG_MAX_PREVIEW_DIM, (unsigned)LNV_DRAG_MAX_PREVIEW_DIM);
        }
        if (lnv_mul_overflow_size((size_t)d->preview_icon->width, (size_t)d->preview_icon->height, &px) ||
            lnv_mul_overflow_size(px, 4u, &prev_bytes)) {
            return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "%s: preview_icon size overflow", fn);
        }
        if (lnv_add_overflow_size(total_bytes, prev_bytes, &total_bytes) ||
            total_bytes > (size_t)LNV_DRAG_MAX_TOTAL_BYTES) {
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: total payload exceeds %u bytes",
                                      fn, (unsigned)LNV_DRAG_MAX_TOTAL_BYTES);
        }
    }

    pl = (LnvDragPayload_ *)lnv_alloc(a, sizeof(LnvDragPayload_), LNV_ALIGNOF(LnvDragPayload_));
    if (pl == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(pl, 0, sizeof(*pl));
    pl->allowed_actions = d->allowed_actions;
    pl->preview_hotspot_x_dip = d->preview_hotspot_x_dip;
    pl->preview_hotspot_y_dip = d->preview_hotspot_y_dip;

    if (d->text_utf8 != NULL) {
        pl->text_bytes = text_len + 1u;
        pl->text_utf8 = (char *)lnv_alloc(a, pl->text_bytes, 1u);
        if (pl->text_utf8 == NULL) {
            lnv_drag_payload_free_(a, pl);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memcpy(pl->text_utf8, d->text_utf8, pl->text_bytes);
    }

    if (d->file_count > 0u) {
        pl->file_count = d->file_count;
        pl->file_paths = (char **)lnv_alloc_array(a, d->file_count, sizeof(char *), LNV_ALIGNOF(char *));
        /* Before anything else can fail: what frees the payload looks at the paths. */
        if (pl->file_paths != NULL) memset(pl->file_paths, 0, (size_t)d->file_count * sizeof(char *));
        pl->file_path_bytes = (size_t *)lnv_alloc_array(a, d->file_count, sizeof(size_t), LNV_ALIGNOF(size_t));
        if (pl->file_paths == NULL || pl->file_path_bytes == NULL) {
            lnv_drag_payload_free_(a, pl);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(pl->file_path_bytes, 0, (size_t)d->file_count * sizeof(size_t));
        for (i = 0u; i < d->file_count; ++i) {
            size_t flen = strlen(d->file_paths_utf8[i]);
            pl->file_path_bytes[i] = flen + 1u;
            pl->file_paths[i] = (char *)lnv_alloc(a, pl->file_path_bytes[i], 1u);
            if (pl->file_paths[i] == NULL) {
                lnv_drag_payload_free_(a, pl);
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
            }
            memcpy(pl->file_paths[i], d->file_paths_utf8[i], flen + 1u);
        }
    }

    if (d->mime_count > 0u) {
        pl->mime_count = d->mime_count;
        pl->mimes = (LnvDragMimeItem_ *)lnv_alloc_array(a, d->mime_count,
                                                        sizeof(LnvDragMimeItem_), LNV_ALIGNOF(LnvDragMimeItem_));
        if (pl->mimes == NULL) {
            lnv_drag_payload_free_(a, pl);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(pl->mimes, 0, (size_t)d->mime_count * sizeof(LnvDragMimeItem_));
        for (i = 0u; i < d->mime_count; ++i) {
            const LnvClipboardItem *it = &d->mime_items[i];
            size_t mlen = 0u;
            if (!lnv_platform_mime_canonicalize_(it->mime_type, pl->mimes[i].canon_mime, &mlen)) {
                lnv_drag_payload_free_(a, pl);
                return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: mime_items[%u] has invalid MIME type", fn, (unsigned)i);
            }
            for (j = 0u; j < i; ++j) {
                if (strcmp(pl->mimes[j].canon_mime, pl->mimes[i].canon_mime) == 0) {
                    LnvResult er = lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                                      "%s: duplicate MIME type '%s'", fn, pl->mimes[i].canon_mime);
                    lnv_drag_payload_free_(a, pl);
                    return er;
                }
            }
            if (it->size > 0u && it->data == NULL) {
                lnv_drag_payload_free_(a, pl);
                return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: mime_items[%u] has non-zero size with NULL data", fn, (unsigned)i);
            }
            if (lnv_add_overflow_size(total_bytes, it->size, &total_bytes) ||
                total_bytes > (size_t)LNV_DRAG_MAX_TOTAL_BYTES) {
                lnv_drag_payload_free_(a, pl);
                return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: total payload exceeds %u bytes",
                                          fn, (unsigned)LNV_DRAG_MAX_TOTAL_BYTES);
            }
            if (it->size > 0u && lnv_platform_mime_is_plain_utf8_(pl->mimes[i].canon_mime)) {
                if (memchr(it->data, '\0', it->size) != NULL ||
                    !lnv_utf8_validate((const char *)it->data, it->size, NULL)) {
                    lnv_drag_payload_free_(a, pl);
                    return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                              "%s: text/plain MIME payload must be valid NUL-free UTF-8", fn);
                }
            }
            if (strcmp(pl->mimes[i].canon_mime, "image/bmp") == 0) {
                LnvResult br = lnv_drag_bmp_inspect_(p, it->data, it->size, fn, NULL, NULL, NULL);
                if (br != LNV_OK) {
                    lnv_drag_payload_free_(a, pl);
                    return br;
                }
            }
            pl->mimes[i].size = it->size;
            if (it->size > 0u) {
                pl->mimes[i].data = (uint8_t *)lnv_alloc(a, it->size, 1u);
                if (pl->mimes[i].data == NULL) {
                    lnv_drag_payload_free_(a, pl);
                    return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
                }
                memcpy(pl->mimes[i].data, it->data, it->size);
            }
        }
    }

    if (d->preview_icon != NULL) {
        pl->preview_w = d->preview_icon->width;
        pl->preview_h = d->preview_icon->height;
        pl->preview_bytes = prev_bytes;
        pl->preview_rgba8 = (uint8_t *)lnv_alloc(a, prev_bytes, 1u);
        if (pl->preview_rgba8 == NULL) {
            lnv_drag_payload_free_(a, pl);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memcpy(pl->preview_rgba8, d->preview_icon->rgba8, prev_bytes);
    }

    *out_payload = pl;
    return LNV_OK;
}

void lnv_platform_drag_emit_cancel_(LnvPlatform *p, LnvPlatformWindow *src)
{
    uint32_t mask;
    uint32_t btn;
    if (p == NULL || src == NULL || p->active_drag_cancel_emitted) return;
    p->active_drag_cancel_emitted = true;
    mask = src->pointer_buttons_down;
    if (mask == 0u) return;
    /* Mark buttons suppressed before queueing so any synchronous release inside the OS drag loop
     * (or synthesized afterward by SDL/Win32) is dropped until the next POINTER_DOWN. */
    src->drag_suppressed_buttons |= mask;
    src->pointer_buttons_down = 0u;
    for (btn = 1u; btn <= 32u; ++btn) {
        if ((mask & LNV_BUTTON_MASK(btn)) == 0u) continue;
        {
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_CANCEL;
            ev.window_id = src->id;
            ev.timestamp_ns = lnv_time_now_ns();
            ev.u.pointer.pointer_id = src->last_pointer_id;
            ev.u.pointer.pointer_type = src->last_pointer_type;
            ev.u.pointer.button = btn;
            ev.u.pointer.buttons = 0u;
            ev.u.pointer.x = src->last_pointer_x;
            ev.u.pointer.y = src->last_pointer_y;
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
        }
    }
}

void lnv_platform_drag_finish_(LnvPlatform *p, uint64_t drag_id, LnvDragAction action,
                               LnvResult result, bool accepted)
{
    LnvEvent ev;
    if (p == NULL || drag_id == 0ull) return;
    if (p->active_drag_id != drag_id || p->active_drag_complete_emitted) return;
    p->active_drag_complete_emitted = true;
    p->active_drag_cancel_emitted = false;
    p->last_completed_drag_id = drag_id;
    p->active_drag_source_wid = 0u;
    if (p->active_drag_payload != NULL) {
        lnv_drag_payload_free_(p->allocator, p->active_drag_payload);
        p->active_drag_payload = NULL;
    }
    p->active_drag_id = 0ull;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_DRAG_OUT_COMPLETE;
    ev.window_id = 0u; /* RFC-0026 §4.2 #4: never cleared when source window dies. */
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.drag_out.drag_id = drag_id;
    ev.u.drag_out.action = action;
    ev.u.drag_out.result = result;
    ev.u.drag_out.accepted = accepted;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
    lnv_platform_wake(p);
}

bool lnv_platform_drag_note_host_complete_(LnvPlatform *p, const LnvEvent *ev)
{
    if (p == NULL || ev == NULL || ev->type != LNV_EVENT_DRAG_OUT_COMPLETE) return true;
    if (ev->u.drag_out.drag_id == 0ull) return false;
    if (p->last_completed_drag_id != 0ull && ev->u.drag_out.drag_id == p->last_completed_drag_id) {
        return false;
    }
    if (p->active_drag_id != 0ull && ev->u.drag_out.drag_id == p->active_drag_id) {
        if (p->active_drag_complete_emitted) return false;
        p->active_drag_complete_emitted = true;
        p->active_drag_cancel_emitted = false;
        p->last_completed_drag_id = ev->u.drag_out.drag_id;
        p->active_drag_source_wid = 0u;
        if (p->active_drag_payload != NULL) {
            lnv_drag_payload_free_(p->allocator, p->active_drag_payload);
            p->active_drag_payload = NULL;
        }
        p->active_drag_id = 0ull;
    }
    return true;
}

void lnv_platform_drag_on_window_destroy_(LnvPlatform *p, uint32_t window_id)
{
    if (p == NULL || window_id == 0u || p->active_drag_id == 0u) return;
    if (p->active_drag_source_wid == window_id) {
        uint64_t did = p->active_drag_id;
        p->active_drag_source_wid = 0u;
        if (p->be->cancel_drag != NULL) {
            (void)p->be->cancel_drag(p, did);
        }
    }
}

void lnv_platform_drag_on_destroy_(LnvPlatform *p)
{
    if (p == NULL || p->active_drag_id == 0ull) return;
    if (p->be->cleanup_drag != NULL) {
        p->be->cleanup_drag(p, p->active_drag_id);
    }
    if (p->active_drag_payload != NULL) {
        lnv_drag_payload_free_(p->allocator, p->active_drag_payload);
        p->active_drag_payload = NULL;
    }
    p->active_drag_id = 0ull;
    p->active_drag_source_wid = 0u;
    p->active_drag_complete_emitted = true;
}

LnvResult lnv_platform_start_drag(LnvPlatform *platform, LnvPlatformWindow *source_window,
                                  const LnvDragDesc *desc, uint64_t *out_drag_id)
{
    static const char fn[] = "lnv_platform_start_drag";
    LnvDragDesc d;
    LnvDragPayload_ *payload = NULL;
    uint64_t drag_id;
    bool is_sync = false;
    LnvResult r;
    if (out_drag_id != NULL) *out_drag_id = 0ull;
    LNV_VERIFY_ARG(platform != NULL && source_window != NULL && desc != NULL);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (source_window->platform != platform || source_window->deferred_destroy || source_window->native_lost) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: invalid source_window", fn);
    }
    if (platform->host_cb_depth > 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION, "%s: called re-entrantly from host callback", fn);
    }
    if (platform->in_drag_modal || platform->active_drag_id != 0ull) {
        return lnv_platform_fail_(platform, LNV_ERR_BUSY, "%s: another outgoing drag session is active", fn);
    }
    if (platform->be->start_drag == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    if (!LNV_DESC_HAS(desc, LnvDragDesc, allowed_actions)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small",
                                  fn, (unsigned)desc->size);
    }
    d = lnv_drag_desc_default();
    d.allowed_actions = desc->allowed_actions;
    if (LNV_DESC_HAS(desc, LnvDragDesc, text_utf8)) d.text_utf8 = desc->text_utf8;
    if (LNV_DESC_HAS(desc, LnvDragDesc, file_paths_utf8)) d.file_paths_utf8 = desc->file_paths_utf8;
    if (LNV_DESC_HAS(desc, LnvDragDesc, file_count)) d.file_count = desc->file_count;
    if (LNV_DESC_HAS(desc, LnvDragDesc, mime_items)) d.mime_items = desc->mime_items;
    if (LNV_DESC_HAS(desc, LnvDragDesc, mime_count)) d.mime_count = desc->mime_count;
    if (LNV_DESC_HAS(desc, LnvDragDesc, preview_icon)) d.preview_icon = desc->preview_icon;
    if (LNV_DESC_HAS(desc, LnvDragDesc, preview_hotspot_x_dip)) d.preview_hotspot_x_dip = desc->preview_hotspot_x_dip;
    if (LNV_DESC_HAS(desc, LnvDragDesc, preview_hotspot_y_dip)) d.preview_hotspot_y_dip = desc->preview_hotspot_y_dip;

    r = lnv_drag_build_payload_(platform, fn, &d, &payload);
    if (r != LNV_OK) return r;

    drag_id = ++platform->next_drag_id;
    if (drag_id == 0ull) drag_id = ++platform->next_drag_id;
    platform->active_drag_id = drag_id;
    platform->active_drag_source_wid = source_window->id;
    platform->active_drag_complete_emitted = false;
    platform->active_drag_cancel_emitted = false;
    platform->active_drag_payload = payload;

    r = platform->be->start_drag(platform, source_window, drag_id, payload, &is_sync);
    if (r != LNV_OK) {
        if (platform->active_drag_id == drag_id) {
            platform->active_drag_id = 0ull;
            platform->active_drag_source_wid = 0u;
            platform->active_drag_complete_emitted = false;
            platform->active_drag_cancel_emitted = false;
            platform->active_drag_payload = NULL;
            lnv_drag_payload_free_(platform->allocator, payload);
        }
        return r;
    }
    if (!platform->active_drag_cancel_emitted) {
        lnv_platform_drag_emit_cancel_(platform, source_window);
    }
    if (out_drag_id != NULL) *out_drag_id = drag_id;
    LNV_UNUSED(is_sync);
    return LNV_OK;
}

LnvResult lnv_platform_cancel_drag(LnvPlatform *platform, uint64_t drag_id)
{
    static const char fn[] = "lnv_platform_cancel_drag";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && drag_id != 0ull);
    r = lnv_platform_enter_pub_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->be->cancel_drag == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    if (platform->active_drag_id != drag_id) {
        return lnv_platform_fail_(platform, LNV_ERR_NOT_FOUND, "%s: no active drag %llu",
                                  fn, (unsigned long long)drag_id);
    }
    return platform->be->cancel_drag(platform, drag_id);
}

/* ==== Shared pure helpers & OS-heap shell (RFC-0026 §4.2 #2) =================================== */

static bool lnv_drag_uri_unreserved_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

static bool lnv_drag_uri_is_drive_(const char *path, size_t len)
{
    return len >= 3u &&
           ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

static bool lnv_drag_uri_is_unc_(const char *path, size_t len)
{
    return len >= 3u && path[0] == '\\' && path[1] == '\\';
}

LnvResult lnv_drag_encode_uri_list_(const char *const *paths, uint32_t count, size_t max_bytes,
                                    char *out_buf, size_t out_cap, size_t *out_len)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t pos = 0u;
    uint32_t i;

    if (out_len != NULL) *out_len = 0u;
    if (count > 0u && paths == NULL) return LNV_ERR_INVALID_ARGUMENT;

    for (i = 0u; i < count; ++i) {
        const char *fp = paths[i];
        size_t flen = 0u;
        size_t k;
        bool is_drive;
        bool is_unc;
        size_t start_idx = 0u;
        const char *prefix;
        size_t prefix_len;

        if (fp == NULL) return LNV_ERR_INVALID_ARGUMENT;
        while (flen <= LNV_DRAG_MAX_PATH_BYTES && fp[flen] != '\0') ++flen;
        if (flen == 0u || flen > LNV_DRAG_MAX_PATH_BYTES) return LNV_ERR_INVALID_ARGUMENT;
        if (!lnv_utf8_validate(fp, flen, NULL)) return LNV_ERR_INVALID_ARGUMENT;
        for (k = 0u; k < flen; ++k) {
            unsigned char c = (unsigned char)fp[k];
            if (c < 0x20u || c == 0x7Fu) return LNV_ERR_INVALID_ARGUMENT;
        }
        if (!lnv_drag_is_abs_path_(fp, flen)) return LNV_ERR_INVALID_ARGUMENT;

        is_drive = lnv_drag_uri_is_drive_(fp, flen);
        is_unc = lnv_drag_uri_is_unc_(fp, flen);
        if (is_drive) {
            prefix = "file:///";
            prefix_len = 8u;
            start_idx = 0u;
        } else if (is_unc) {
            prefix = "file://";
            prefix_len = 7u;
            start_idx = 2u;
        } else {
            prefix = "file://";
            prefix_len = 7u;
            start_idx = 0u;
        }

        if (lnv_add_overflow_size(pos, prefix_len, &pos)) return LNV_ERR_OVERFLOW;
        if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
        if (out_buf != NULL) {
            if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
            memcpy(out_buf + (pos - prefix_len), prefix, prefix_len);
        }

        for (k = start_idx; k < flen; ++k) {
            unsigned char c = (unsigned char)fp[k];
            if ((is_drive || is_unc) && c == '\\') c = '/';
            if (lnv_drag_uri_unreserved_(c) || c == '/' || (is_drive && k == 1u && c == ':')) {
                if (lnv_add_overflow_size(pos, 1u, &pos)) return LNV_ERR_OVERFLOW;
                if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
                if (out_buf != NULL) {
                    if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
                    out_buf[pos - 1u] = (char)c;
                }
            } else {
                if (lnv_add_overflow_size(pos, 3u, &pos)) return LNV_ERR_OVERFLOW;
                if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
                if (out_buf != NULL) {
                    if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
                    out_buf[pos - 3u] = '%';
                    out_buf[pos - 2u] = hex[(c >> 4u) & 0x0Fu];
                    out_buf[pos - 1u] = hex[c & 0x0Fu];
                }
            }
        }

        if (lnv_add_overflow_size(pos, 2u, &pos)) return LNV_ERR_OVERFLOW;
        if (pos > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
        if (out_buf != NULL) {
            if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
            out_buf[pos - 2u] = '\r';
            out_buf[pos - 1u] = '\n';
        }
    }

    if (out_buf != NULL) {
        if (pos + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
        out_buf[pos] = '\0';
    }
    if (out_len != NULL) *out_len = pos;
    return LNV_OK;
}

LnvDragAction lnv_drag_xdnd_choose_action_(LnvDragAction allowed, LnvDragAction requested)
{
    const LnvDragAction valid = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK;
    allowed &= valid;
    if (allowed == 0u) return LNV_DRAG_ACTION_NONE;
    if (requested != 0u && (requested & valid) == requested && (allowed & requested) != 0u) {
        return requested;
    }
    if ((allowed & LNV_DRAG_ACTION_COPY) != 0u) return LNV_DRAG_ACTION_COPY;
    if ((allowed & LNV_DRAG_ACTION_MOVE) != 0u) return LNV_DRAG_ACTION_MOVE;
    if ((allowed & LNV_DRAG_ACTION_LINK) != 0u) return LNV_DRAG_ACTION_LINK;
    return LNV_DRAG_ACTION_NONE;
}

struct LnvDragShell_ {
    LnvAtomicU32 refs;
    LnvMutex mu;
    uint64_t drag_id;
    LnvDragPayload_ *payload;          /* NULL once unbound on platform thread */
    uint32_t wake_sdl_event_type;      /* cleared to 0 on unbind before SDL_Quit */
    bool cancel_requested;
    bool has_pending_complete;
    LnvDragAction pending_action;
    LnvResult pending_result;
    bool pending_accepted;
};

LnvDragShell_ *lnv_drag_shell_create_(uint64_t drag_id, LnvDragPayload_ *payload,
                                      uint32_t wake_sdl_event_type)
{
    LnvDragShell_ *s = (LnvDragShell_ *)calloc(1u, sizeof(LnvDragShell_));
    if (s == NULL) return NULL;
    if (lnv_mutex_init(&s->mu) != LNV_OK) {
        free(s);
        return NULL;
    }
    lnv_atomic_store_u32(&s->refs, 1u, LNV_ORDER_RELAXED);
    s->drag_id = drag_id;
    s->payload = payload;
    s->wake_sdl_event_type = wake_sdl_event_type;
    return s;
}

void lnv_drag_shell_retain_(LnvDragShell_ *shell)
{
    if (shell == NULL) return;
    (void)lnv_atomic_fetch_add_u32(&shell->refs, 1u, LNV_ORDER_RELAXED);
}

void lnv_drag_shell_release_(LnvDragShell_ *shell)
{
    uint32_t prev;
    if (shell == NULL) return;
    prev = lnv_atomic_fetch_sub_u32(&shell->refs, 1u, LNV_ORDER_ACQ_REL);
    if (prev == 1u) {
        lnv_mutex_destroy(&shell->mu);
        free(shell);
    }
}

void lnv_drag_shell_unbind_(LnvDragShell_ *shell)
{
    if (shell == NULL) return;
    lnv_mutex_lock(&shell->mu);
    shell->payload = NULL;
    shell->wake_sdl_event_type = 0u;
    lnv_mutex_unlock(&shell->mu);
}

void lnv_drag_shell_unbind_payload_only_(LnvDragShell_ *shell)
{
    if (shell == NULL) return;
    lnv_mutex_lock(&shell->mu);
    shell->payload = NULL;
    lnv_mutex_unlock(&shell->mu);
}

void lnv_drag_shell_request_cancel_(LnvDragShell_ *shell)
{
    if (shell == NULL) return;
    lnv_mutex_lock(&shell->mu);
    shell->cancel_requested = true;
    lnv_mutex_unlock(&shell->mu);
}

bool lnv_drag_shell_is_cancel_requested_(LnvDragShell_ *shell)
{
    bool v = false;
    if (shell == NULL) return false;
    lnv_mutex_lock(&shell->mu);
    v = shell->cancel_requested;
    lnv_mutex_unlock(&shell->mu);
    return v;
}

uint64_t lnv_drag_shell_drag_id_(const LnvDragShell_ *shell)
{
    return shell != NULL ? shell->drag_id : 0ull;
}

LnvDragAction lnv_drag_shell_allowed_actions_(LnvDragShell_ *shell)
{
    LnvDragAction act = LNV_DRAG_ACTION_NONE;
    if (shell == NULL) return LNV_DRAG_ACTION_NONE;
    lnv_mutex_lock(&shell->mu);
    if (shell->payload != NULL) act = shell->payload->allowed_actions;
    lnv_mutex_unlock(&shell->mu);
    return act;
}

static bool lnv_drag_copy_bytes_malloc_(const uint8_t *src, size_t size,
                                        uint8_t **out_data, size_t *out_size)
{
    uint8_t *buf;
    if (size == 0u) {
        *out_data = NULL;
        *out_size = 0u;
        return true;
    }
    if (src == NULL) return false;
    buf = (uint8_t *)malloc(size);
    if (buf == NULL) return false;
    memcpy(buf, src, size);
    *out_data = buf;
    *out_size = size;
    return true;
}

static bool lnv_drag_is_text_alias_(const char *mime)
{
    return strcmp(mime, "UTF8_STRING") == 0 ||
           strcmp(mime, "TEXT") == 0 ||
           strcmp(mime, "STRING") == 0 ||
           strcmp(mime, "COMPOUND_TEXT") == 0;
}

bool lnv_drag_shell_copy_format_malloc_(LnvDragShell_ *shell, const char *mime,
                                        uint8_t **out_data, size_t *out_size)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    bool has_canon = false;
    bool is_text_alias = false;
    bool found = false;
    uint32_t i;

    if (out_data != NULL) *out_data = NULL;
    if (out_size != NULL) *out_size = 0u;
    if (shell == NULL || mime == NULL || mime[0] == '\0' || out_data == NULL || out_size == NULL) {
        return false;
    }
    is_text_alias = lnv_drag_is_text_alias_(mime);
    if (!is_text_alias) {
        has_canon = lnv_platform_mime_canonicalize_(mime, canon, NULL);
    }

    /* RFC-0026 §4.2 #2: pure in-memory copy into an independent malloc buffer under lock. */
    lnv_mutex_lock(&shell->mu);
    if (shell->payload != NULL) {
        const LnvDragPayload_ *pl = shell->payload;
        if (has_canon) {
            for (i = 0u; i < pl->mime_count; ++i) {
                if (strcmp(pl->mimes[i].canon_mime, canon) == 0) {
                    found = lnv_drag_copy_bytes_malloc_(pl->mimes[i].data, pl->mimes[i].size,
                                                        out_data, out_size);
                    break;
                }
            }
        }
        if (!found && (is_text_alias || (has_canon && lnv_platform_mime_is_plain_utf8_(canon)))) {
            if (pl->text_utf8 != NULL) {
                size_t tlen = pl->text_bytes > 0u ? pl->text_bytes - 1u : 0u;
                found = lnv_drag_copy_bytes_malloc_((const uint8_t *)pl->text_utf8, tlen,
                                                    out_data, out_size);
            } else {
                for (i = 0u; i < pl->mime_count; ++i) {
                    if (lnv_platform_mime_is_plain_utf8_(pl->mimes[i].canon_mime)) {
                        found = lnv_drag_copy_bytes_malloc_(pl->mimes[i].data, pl->mimes[i].size,
                                                            out_data, out_size);
                        break;
                    }
                }
            }
        }
        if (!found && has_canon && strcmp(canon, "text/uri-list") == 0 && pl->file_count > 0u) {
            size_t needed = 0u;
            const char *const *ro_paths = (const char *const *)pl->file_paths;
            if (lnv_drag_encode_uri_list_(ro_paths, pl->file_count,
                                          (size_t)LNV_DRAG_MAX_TOTAL_BYTES,
                                          NULL, 0u, &needed) == LNV_OK &&
                needed < (size_t)LNV_DRAG_MAX_TOTAL_BYTES) {
                char *buf = (char *)malloc(needed + 1u);
                if (buf != NULL) {
                    size_t written = 0u;
                    if (lnv_drag_encode_uri_list_(ro_paths, pl->file_count,
                                                  (size_t)LNV_DRAG_MAX_TOTAL_BYTES,
                                                  buf, needed + 1u, &written) == LNV_OK) {
                        *out_data = (uint8_t *)buf;
                        *out_size = written;
                        found = true;
                    } else {
                        free(buf);
                    }
                }
            }
        }
    }
    lnv_mutex_unlock(&shell->mu);
    return found;
}

bool lnv_drag_shell_copy_text_malloc_(LnvDragShell_ *shell, char **out_utf8, size_t *out_len)
{
    bool ok = false;
    if (out_utf8 != NULL) *out_utf8 = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (shell == NULL || out_utf8 == NULL || out_len == NULL) return false;
    lnv_mutex_lock(&shell->mu);
    if (shell->payload != NULL && shell->payload->text_utf8 != NULL && shell->payload->text_bytes > 0u) {
        char *buf = (char *)malloc(shell->payload->text_bytes);
        if (buf != NULL) {
            memcpy(buf, shell->payload->text_utf8, shell->payload->text_bytes);
            *out_utf8 = buf;
            *out_len = shell->payload->text_bytes - 1u;
            ok = true;
        }
    }
    lnv_mutex_unlock(&shell->mu);
    return ok;
}

bool lnv_drag_shell_copy_files_malloc_(LnvDragShell_ *shell, char **out_nul_sep, uint32_t *out_count)
{
    bool ok = false;
    if (out_nul_sep != NULL) *out_nul_sep = NULL;
    if (out_count != NULL) *out_count = 0u;
    if (shell == NULL || out_nul_sep == NULL || out_count == NULL) return false;
    lnv_mutex_lock(&shell->mu);
    if (shell->payload != NULL && shell->payload->file_count > 0u) {
        const LnvDragPayload_ *pl = shell->payload;
        size_t total = 0u;
        uint32_t i;
        bool ov = false;
        for (i = 0u; i < pl->file_count; ++i) {
            if (lnv_add_overflow_size(total, pl->file_path_bytes[i], &total)) {
                ov = true;
                break;
            }
        }
        if (!ov && total > 0u) {
            char *buf = (char *)malloc(total);
            if (buf != NULL) {
                size_t off = 0u;
                for (i = 0u; i < pl->file_count; ++i) {
                    memcpy(buf + off, pl->file_paths[i], pl->file_path_bytes[i]);
                    off += pl->file_path_bytes[i];
                }
                *out_nul_sep = buf;
                *out_count = pl->file_count;
                ok = true;
            }
        }
    }
    lnv_mutex_unlock(&shell->mu);
    return ok;
}

bool lnv_drag_shell_copy_preview_malloc_(LnvDragShell_ *shell, uint32_t *out_w, uint32_t *out_h,
                                         int32_t *out_hx, int32_t *out_hy,
                                         uint8_t **out_rgba8, size_t *out_bytes)
{
    bool ok = false;
    if (out_w != NULL) *out_w = 0u;
    if (out_h != NULL) *out_h = 0u;
    if (out_hx != NULL) *out_hx = 0;
    if (out_hy != NULL) *out_hy = 0;
    if (out_rgba8 != NULL) *out_rgba8 = NULL;
    if (out_bytes != NULL) *out_bytes = 0u;
    if (shell == NULL || out_w == NULL || out_h == NULL || out_rgba8 == NULL || out_bytes == NULL) {
        return false;
    }
    lnv_mutex_lock(&shell->mu);
    if (shell->payload != NULL && shell->payload->preview_rgba8 != NULL && shell->payload->preview_bytes > 0u) {
        const LnvDragPayload_ *pl = shell->payload;
        uint8_t *buf = (uint8_t *)malloc(pl->preview_bytes);
        if (buf != NULL) {
            memcpy(buf, pl->preview_rgba8, pl->preview_bytes);
            *out_w = pl->preview_w;
            *out_h = pl->preview_h;
            if (out_hx != NULL) *out_hx = pl->preview_hotspot_x_dip;
            if (out_hy != NULL) *out_hy = pl->preview_hotspot_y_dip;
            *out_rgba8 = buf;
            *out_bytes = pl->preview_bytes;
            ok = true;
        }
    }
    lnv_mutex_unlock(&shell->mu);
    return ok;
}

static bool lnv_drag_nul_list_contains_(const char *buf, size_t used, const char *item)
{
    size_t pos = 0u;
    while (pos < used) {
        size_t len = strlen(buf + pos);
        if (strcmp(buf + pos, item) == 0) return true;
        pos += len + 1u;
    }
    return false;
}

static bool lnv_drag_nul_list_append_(char **io_buf, size_t *io_used, size_t *io_cap,
                                      uint32_t *io_count, const char *item)
{
    size_t len = strlen(item);
    size_t need = 0u;
    if (lnv_drag_nul_list_contains_(*io_buf, *io_used, item)) return true;
    if (lnv_add_overflow_size(*io_used, len + 1u, &need)) return false;
    if (need > *io_cap) {
        size_t ncap = (*io_cap == 0u) ? 256u : *io_cap;
        char *nbuf;
        while (ncap < need) {
            if (lnv_mul_overflow_size(ncap, 2u, &ncap)) return false;
        }
        nbuf = (char *)realloc(*io_buf, ncap);
        if (nbuf == NULL) return false;
        *io_buf = nbuf;
        *io_cap = ncap;
    }
    memcpy(*io_buf + *io_used, item, len + 1u);
    *io_used = need;
    (*io_count)++;
    return true;
}

bool lnv_drag_shell_copy_mime_list_malloc_(LnvDragShell_ *shell, char **out_nul_sep, uint32_t *out_count)
{
    char *buf = NULL;
    size_t used = 0u;
    size_t cap = 0u;
    uint32_t count = 0u;
    bool ok = true;
    uint32_t i;

    if (out_nul_sep != NULL) *out_nul_sep = NULL;
    if (out_count != NULL) *out_count = 0u;
    if (shell == NULL || out_nul_sep == NULL || out_count == NULL) return false;

    lnv_mutex_lock(&shell->mu);
    if (shell->payload == NULL) {
        ok = false;
    } else {
        const LnvDragPayload_ *pl = shell->payload;
        if (pl->text_utf8 != NULL) {
            ok = ok && lnv_drag_nul_list_append_(&buf, &used, &cap, &count, "text/plain;charset=utf-8");
            ok = ok && lnv_drag_nul_list_append_(&buf, &used, &cap, &count, "text/plain");
        }
        if (pl->file_count > 0u) {
            ok = ok && lnv_drag_nul_list_append_(&buf, &used, &cap, &count, "text/uri-list");
        }
        for (i = 0u; ok && i < pl->mime_count; ++i) {
            ok = lnv_drag_nul_list_append_(&buf, &used, &cap, &count, pl->mimes[i].canon_mime);
        }
    }
    lnv_mutex_unlock(&shell->mu);

    if (!ok) {
        free(buf);
        return false;
    }
    *out_nul_sep = buf;
    *out_count = count;
    return true;
}

bool lnv_drag_shell_set_pending_complete_(LnvDragShell_ *shell, LnvDragAction action,
                                          LnvResult result, bool accepted, uint32_t *out_wake_type)
{
    bool first = false;
    if (out_wake_type != NULL) *out_wake_type = 0u;
    if (shell == NULL) return false;
    lnv_mutex_lock(&shell->mu);
    if (!shell->has_pending_complete) {
        shell->has_pending_complete = true;
        shell->pending_action = action;
        shell->pending_result = result;
        shell->pending_accepted = accepted;
        if (out_wake_type != NULL) *out_wake_type = shell->wake_sdl_event_type;
        first = true;
    }
    lnv_mutex_unlock(&shell->mu);
    return first;
}

bool lnv_drag_shell_take_pending_complete_(LnvDragShell_ *shell, uint64_t *out_drag_id,
                                           LnvDragAction *out_action, LnvResult *out_result,
                                           bool *out_accepted)
{
    bool had = false;
    if (shell == NULL) return false;
    lnv_mutex_lock(&shell->mu);
    if (shell->has_pending_complete) {
        shell->has_pending_complete = false;
        if (out_drag_id != NULL) *out_drag_id = shell->drag_id;
        if (out_action != NULL) *out_action = shell->pending_action;
        if (out_result != NULL) *out_result = shell->pending_result;
        if (out_accepted != NULL) *out_accepted = shell->pending_accepted;
        had = true;
    }
    lnv_mutex_unlock(&shell->mu);
    return had;
}
