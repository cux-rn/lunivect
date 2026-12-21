/*
 * Lunivect Platform - outgoing OS drag-and-drop validation, payload snapshot, and lifecycle (RFC-0026 §4).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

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
        pl->file_path_bytes = (size_t *)lnv_alloc_array(a, d->file_count, sizeof(size_t), LNV_ALIGNOF(size_t));
        if (pl->file_paths == NULL || pl->file_path_bytes == NULL) {
            lnv_drag_payload_free_(a, pl);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(pl->file_paths, 0, (size_t)d->file_count * sizeof(char *));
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

void lnv_platform_drag_finish_(LnvPlatform *p, uint64_t drag_id, LnvDragAction action,
                               LnvResult result, bool accepted)
{
    LnvEvent ev;
    if (p == NULL || drag_id == 0ull) return;
    if (p->active_drag_id != drag_id || p->active_drag_complete_emitted) return;
    p->active_drag_complete_emitted = true;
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
    if (p->active_drag_id != 0ull && ev->u.drag_out.drag_id == p->active_drag_id) {
        if (p->active_drag_complete_emitted) return false;
        p->active_drag_complete_emitted = true;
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
    platform->active_drag_payload = payload;

    r = platform->be->start_drag(platform, source_window, drag_id, payload, &is_sync);
    if (r != LNV_OK) {
        if (platform->active_drag_id == drag_id) {
            platform->active_drag_id = 0ull;
            platform->active_drag_source_wid = 0u;
            platform->active_drag_complete_emitted = false;
            platform->active_drag_payload = NULL;
            lnv_drag_payload_free_(platform->allocator, payload);
        }
        return r;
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
