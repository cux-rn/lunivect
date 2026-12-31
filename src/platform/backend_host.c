/*
 * Lunivect Platform - the host backend (Embedded mode, RFC-0002). No operating-system calls: the
 * host owns its windows and pushes events with lnv_platform_push_event; clipboard, cursor and input
 * method requests go to the host through LnvPlatformHostServices.
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#include <string.h>

static void lnv_host_destroy(LnvPlatform *p) { LNV_UNUSED(p); }

static void lnv_host_caps(const LnvPlatform *p, LnvPlatformCaps *out)
{
    out->event_time = LNV_EVENT_TIME_HOST;
    out->windows = true;
    out->clipboard = p->host.set_clipboard_text != NULL && p->host.get_clipboard_text != NULL;
    out->cursors = p->host.set_cursor != NULL;
    out->text_input = p->host.set_text_input != NULL;
}

static void lnv_host_caps_ex(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    /* Host backend owns native windows externally: OS window position/icon/topmost/modal are false. */
    out->clipboard_mime = p->host.set_clipboard_data != NULL && p->host.get_clipboard_data != NULL;
    out->outgoing_dnd = p->host.start_drag != NULL;
    out->app_menu = p->host.set_app_menu != NULL;
    out->system_prefs = p->host.get_system_prefs != NULL;
    out->system_locale = p->host.get_preferred_locales != NULL;
    out->multi_window = true;
}

static void lnv_host_pump(LnvPlatform *p, int64_t timeout_ns)
{
    if (lnv_platform_queue_empty_(p)) lnv_platform_wait_wake_(p, timeout_ns);
}

static void lnv_host_wake(LnvPlatform *p) { lnv_platform_signal_wake_(p); }

static LnvResult lnv_host_window_create(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    if (!lnv_native_surface_is_valid(&desc->host_surface)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_window_create: the host backend wraps the host's window: set host_surface");
    }
    if ((desc->flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP is unsupported on the host backend");
    }
    if ((desc->flags & (LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_NO_ACTIVATE)) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: TRANSPARENT/NO_ACTIVATE are unsupported on the host backend");
    }
    if (desc->parent != NULL || (desc->flags & LNV_PLATFORM_WINDOW_MODAL) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: parent/modal window ownership is unsupported on the host backend");
    }
    if (desc->min_width > 0 || desc->min_height > 0 || desc->max_width > 0 || desc->max_height > 0) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: min/max window size constraints are unsupported on the host backend");
    }
    w->surface = desc->host_surface;
    if (desc->host_scale != 0.0f && !lnv_platform_scale_ok_(desc->host_scale)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_window_create: invalid host_scale");
    }
    w->scale = desc->host_scale > 0.0f ? desc->host_scale : 1.0f;
    w->pixel_width = lnv_platform_scaled_px_(w->width, w->scale);
    w->pixel_height = lnv_platform_scaled_px_(w->height, w->scale);
    return LNV_OK;
}

static void lnv_host_window_destroy(LnvPlatform *p, LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
}

static LnvResult lnv_host_set_title(LnvPlatform *p, LnvPlatformWindow *w, const char *title)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(title);
    return LNV_OK;   /* remembered by the common layer; the host shows its own title */
}

static LnvResult lnv_host_set_text_input(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret)
{
    LnvResult r;
    if (p->host.set_text_input == NULL) {
        if (p->host.set_text_input_ex != NULL) {
            LnvTextInputConfig cfg = lnv_text_input_config_default();
            cfg.enabled = enabled;
            cfg.caret_dip = caret;
            lnv_platform_host_cb_enter_(p);
            r = p->host.set_text_input_ex(p->host.user, w->id, &cfg);
            lnv_platform_host_cb_leave_(p);
            return r;
        }
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_text_input: the host provides no set_text_input");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.set_text_input(p->host.user, w->id, enabled, caret);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_set_text_input_ex(LnvPlatform *p, LnvPlatformWindow *w, const LnvTextInputConfig *cfg)
{
    LnvResult r;
    if (p->host.set_text_input_ex != NULL) {
        lnv_platform_host_cb_enter_(p);
        r = p->host.set_text_input_ex(p->host.user, w->id, cfg);
        lnv_platform_host_cb_leave_(p);
        return r;
    }
    return lnv_host_set_text_input(p, w, cfg->enabled, cfg->caret_dip);
}

static LnvResult lnv_host_update_text_input_area(LnvPlatform *p, LnvPlatformWindow *w, LnvRect caret)
{
    LnvResult r;
    if (p->host.set_text_input == NULL) return LNV_ERR_UNSUPPORTED;
    lnv_platform_host_cb_enter_(p);
    r = p->host.set_text_input(p->host.user, w->id, true, caret);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_set_cursor(LnvPlatform *p, LnvPlatformWindow *w, LnvSystemCursor cursor)
{
    uint32_t wid = w->id;
    LnvResult r;
    if (p->host.set_cursor == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_cursor: the host provides no set_cursor");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.set_cursor(p->host.user, wid, cursor);
    lnv_platform_host_cb_leave_(p);
    if (r == LNV_OK) {
        LnvPlatformWindow *live = lnv_platform_window_from_id(p, wid);
        if (live != NULL) live->cursor = cursor;
    }
    return r;
}

static LnvResult lnv_host_clipboard_set(LnvPlatform *p, const char *utf8)
{
    LnvResult r;
    if (p->host.set_clipboard_text == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_clipboard_set_text: the host provides no clipboard");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.set_clipboard_text(p->host.user, utf8);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_clipboard_get(LnvPlatform *p, LnvStrBuf *out)
{
    LnvResult r;
    if (p->host.get_clipboard_text == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_clipboard_get_text: the host provides no clipboard");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.get_clipboard_text(p->host.user, out);
    lnv_platform_host_cb_leave_(p);
    return r;
}

typedef struct LnvHostClipAllocCtx_ {
    const LnvAllocator *inner;
    LnvVec recs; /* LnvClipAllocRec_ */
} LnvHostClipAllocCtx_;

static void *lnv_host_clip_wrap_alloc_(void *user, size_t size, size_t align)
{
    LnvHostClipAllocCtx_ *c = (LnvHostClipAllocCtx_ *)user;
    void *ptr;
    LnvClipAllocRec_ rec;
    if (size == 0u || size > (size_t)LNV_CLIPBOARD_MAX_BYTES) return NULL;
    ptr = lnv_alloc(c->inner, size, align);
    if (ptr == NULL) return NULL;
    rec.ptr = ptr;
    rec.size = size;
    rec.align = align;
    if (lnv_vec_push(&c->recs, &rec) != LNV_OK) {
        lnv_free(c->inner, ptr, size, align);
        return NULL;
    }
    return ptr;
}

static void lnv_host_clip_wrap_free_(void *user, void *ptr, size_t size, size_t align)
{
    LnvHostClipAllocCtx_ *c = (LnvHostClipAllocCtx_ *)user;
    LnvClipAllocRec_ *recs;
    size_t i;
    LNV_UNUSED(size);
    LNV_UNUSED(align);
    if (ptr == NULL) return;
    recs = (LnvClipAllocRec_ *)c->recs.data;
    for (i = c->recs.count; i > 0u; --i) {
        size_t idx = i - 1u;
        if (recs[idx].ptr == ptr) {
            LnvClipAllocRec_ rec = recs[idx];
            size_t last = c->recs.count - 1u;
            if (idx != last) recs[idx] = recs[last];
            c->recs.count = last;
            lnv_free(c->inner, rec.ptr, rec.size, rec.align);
            return;
        }
    }
}

static void *lnv_host_clip_wrap_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LnvHostClipAllocCtx_ *c = (LnvHostClipAllocCtx_ *)user;
    LnvClipAllocRec_ *recs;
    size_t i;
    if (ptr == NULL) return lnv_host_clip_wrap_alloc_(user, new_size, align);
    if (new_size == 0u) {
        lnv_host_clip_wrap_free_(user, ptr, old_size, align);
        return NULL;
    }
    if (new_size > (size_t)LNV_CLIPBOARD_MAX_BYTES) return NULL;
    recs = (LnvClipAllocRec_ *)c->recs.data;
    for (i = c->recs.count; i > 0u; --i) {
        size_t idx = i - 1u;
        if (recs[idx].ptr == ptr) {
            void *nptr;
            if (align != recs[idx].align) return NULL;
            nptr = lnv_realloc(c->inner, ptr, recs[idx].size, new_size, recs[idx].align);
            if (nptr == NULL) return NULL;
            recs[idx].ptr = nptr;
            recs[idx].size = new_size;
            return nptr;
        }
    }
    return NULL;
}

static void lnv_host_clip_free_all_(LnvHostClipAllocCtx_ *c)
{
    LnvClipAllocRec_ *recs = (LnvClipAllocRec_ *)c->recs.data;
    size_t i;
    for (i = 0u; i < c->recs.count; ++i) {
        lnv_free(c->inner, recs[i].ptr, recs[i].size, recs[i].align);
    }
    lnv_vec_destroy(&c->recs);
}

static LnvResult lnv_host_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    LnvResult r;
    if (p->host.set_clipboard_data == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_clipboard_set_data: the host provides no set_clipboard_data");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.set_clipboard_data(p->host.user, items, count);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_clipboard_get_data(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    LnvHostClipAllocCtx_ ctx;
    LnvAllocator wrap;
    uint8_t *host_ptr = NULL;
    size_t host_size = 0u;
    LnvResult r;
    if (p->host.get_clipboard_data == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_clipboard_get_data: the host provides no get_clipboard_data");
    }
    ctx.inner = p->allocator;
    lnv_vec_init(&ctx.recs, p->allocator, sizeof(LnvClipAllocRec_), LNV_ALIGNOF(LnvClipAllocRec_));
    wrap = lnv_allocator_init();
    wrap.alloc = lnv_host_clip_wrap_alloc_;
    wrap.realloc = lnv_host_clip_wrap_realloc_;
    wrap.free = lnv_host_clip_wrap_free_;
    wrap.user = &ctx;

    lnv_platform_host_cb_enter_(p);
    r = p->host.get_clipboard_data(p->host.user, mime_type, &wrap, (size_t)LNV_CLIPBOARD_MAX_BYTES, &host_ptr, &host_size);
    lnv_platform_host_cb_leave_(p);
    if (r != LNV_OK) {
        lnv_host_clip_free_all_(&ctx);
        return r;
    }
    if (host_size > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
        lnv_host_clip_free_all_(&ctx);
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                  "lnv_platform_clipboard_get_data: host returned %zu bytes exceeding %u byte limit",
                                  host_size, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
    }
    if (host_size == 0u) {
        /* RFC-0026 §3.3: 0-byte payload returns *out_data = NULL, *out_size = 0. */
        lnv_host_clip_free_all_(&ctx);
        *out_data = NULL;
        *out_size = 0u;
        return LNV_OK;
    }
    if (host_ptr == NULL) {
        lnv_host_clip_free_all_(&ctx);
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_clipboard_get_data: host returned NULL data with non-zero size %zu",
                                  host_size);
    }
    {
        LnvClipAllocRec_ *recs = (LnvClipAllocRec_ *)ctx.recs.data;
        size_t i;
        bool found = false;
        LnvClipAllocRec_ chosen = {NULL, 0u, 0u};
        for (i = 0u; i < ctx.recs.count; ++i) {
            if (recs[i].ptr == (void *)host_ptr) {
                chosen = recs[i];
                /* Remove chosen from ctx.recs so cleanup frees only unreturned temporaries. */
                recs[i] = recs[ctx.recs.count - 1u];
                ctx.recs.count -= 1u;
                found = true;
                break;
            }
        }
        lnv_host_clip_free_all_(&ctx);
        if (!found) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_clipboard_get_data: host did not allocate output via provided allocator");
        }
        if (chosen.size < host_size) {
            lnv_free(p->allocator, chosen.ptr, chosen.size, chosen.align);
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_clipboard_get_data: host claimed %zu bytes > allocated %zu bytes",
                                      host_size, chosen.size);
        }
        r = lnv_platform_clip_track_(p, chosen.ptr, chosen.size, chosen.align);
        if (r != LNV_OK) {
            lnv_free(p->allocator, chosen.ptr, chosen.size, chosen.align);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
        }
    }
    *out_data = host_ptr;
    *out_size = host_size;
    return LNV_OK;
}

static bool lnv_host_clipboard_has_format(LnvPlatform *p, const char *mime_type)
{
    bool ok;
    if (p->host.has_clipboard_format == NULL) return false;
    lnv_platform_host_cb_enter_(p);
    ok = p->host.has_clipboard_format(p->host.user, mime_type);
    lnv_platform_host_cb_leave_(p);
    return ok;
}

static LnvResult lnv_host_clipboard_list_formats(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvStrBuf tmp;
    uint32_t host_count = 0u;
    LnvClipListBuilder_ b;
    LnvResult r;
    size_t pos = 0u;
    if (p->host.list_clipboard_formats == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_clipboard_list_formats: the host provides no list_clipboard_formats");
    }
    lnv_strbuf_init(&tmp, p->allocator);
    lnv_platform_host_cb_enter_(p);
    r = p->host.list_clipboard_formats(p->host.user, &tmp, &host_count);
    lnv_platform_host_cb_leave_(p);
    if (r != LNV_OK) {
        lnv_strbuf_destroy(&tmp);
        return r;
    }
    lnv_platform_clip_list_init_(&b, out_nul_separated);
    while (pos < tmp.len) {
        const char *entry = tmp.data + pos;
        size_t avail = tmp.len - pos;
        size_t elen = 0u;
        while (elen < avail && entry[elen] != '\0') ++elen;
        if (elen > 0u) {
            /* If the entry is the trailing slice without a NUL, tmp.data[tmp.len] is guaranteed NUL by LnvStrBuf. */
            r = lnv_platform_clip_list_add_(&b, entry);
            if (r != LNV_OK) {
                lnv_strbuf_destroy(&tmp);
                return lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: out of memory");
            }
        }
        pos += elen + (elen < avail ? 1u : 0u);
    }
    lnv_strbuf_destroy(&tmp);
    *out_count = b.count;
    return LNV_OK;
}

static LnvResult lnv_host_clipboard_clear(LnvPlatform *p)
{
    LnvResult r;
    if (p->host.clear_clipboard == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_clipboard_clear: the host provides no clear_clipboard");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.clear_clipboard(p->host.user);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_preferred_locales(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvResult r;
    if (p->host.get_preferred_locales == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_preferred_locales: the host provides no get_preferred_locales");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.get_preferred_locales(p->host.user, out_nul_separated, out_count);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_system_prefs(LnvPlatform *p, LnvSystemPrefs *out_prefs)
{
    LnvResult r;
    if (p->host.get_system_prefs == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_system_prefs: the host provides no get_system_prefs");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.get_system_prefs(p->host.user, out_prefs);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_start_drag(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id,
                                     LnvDragPayload_ *payload, bool *out_is_sync)
{
    LnvDragDesc desc = lnv_drag_desc_default();
    LnvClipboardItem mime_items[LNV_DRAG_MAX_MIME_ITEMS];
    LnvPlatformIcon icon;
    uint32_t i;
    LnvResult r;
    if (out_is_sync != NULL) *out_is_sync = false;
    if (p->host.start_drag == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_start_drag: the host provides no start_drag");
    }
    desc.allowed_actions = payload->allowed_actions;
    desc.text_utf8 = payload->text_utf8;
    desc.file_paths_utf8 = (const char *const *)payload->file_paths;
    desc.file_count = payload->file_count;
    for (i = 0u; i < payload->mime_count && i < LNV_DRAG_MAX_MIME_ITEMS; ++i) {
        mime_items[i].mime_type = payload->mimes[i].canon_mime;
        mime_items[i].data = payload->mimes[i].data;
        mime_items[i].size = payload->mimes[i].size;
    }
    desc.mime_items = payload->mime_count > 0u ? mime_items : NULL;
    desc.mime_count = payload->mime_count;
    if (payload->preview_rgba8 != NULL) {
        icon.width = payload->preview_w;
        icon.height = payload->preview_h;
        icon.rgba8 = payload->preview_rgba8;
        desc.preview_icon = &icon;
    }
    desc.preview_hotspot_x_dip = payload->preview_hotspot_x_dip;
    desc.preview_hotspot_y_dip = payload->preview_hotspot_y_dip;
    lnv_platform_host_cb_enter_(p);
    r = p->host.start_drag(p->host.user, src->id, &desc, drag_id);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_cancel_drag(LnvPlatform *p, uint64_t drag_id)
{
    LnvResult r;
    if (p->host.cancel_drag == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_cancel_drag: the host provides no cancel_drag");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.cancel_drag(p->host.user, drag_id);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_set_app_menu(LnvPlatform *p, const LnvAppMenuItem *top_menus, uint32_t count,
                                       const LnvAppMenuMirror_ *new_mirror, uint64_t next_epoch)
{
    LnvResult r;
    LNV_UNUSED(new_mirror);
    if (p->host.set_app_menu == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_set_app_menu: the host provides no set_app_menu");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.set_app_menu(p->host.user, top_menus, count, next_epoch);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static LnvResult lnv_host_set_app_menu_item_state(LnvPlatform *p, uint32_t item_id, bool enabled, bool checked)
{
    LnvResult r;
    if (p->host.set_app_menu_item_state == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_app_menu_set_item_state: the host provides no set_app_menu_item_state");
    }
    lnv_platform_host_cb_enter_(p);
    r = p->host.set_app_menu_item_state(p->host.user, item_id, enabled, checked);
    lnv_platform_host_cb_leave_(p);
    return r;
}

static const LnvPlatformBackendIface lnv_host_iface_ = {
    "host",
    lnv_host_destroy,
    lnv_host_caps,
    lnv_host_pump,
    lnv_host_wake,
    lnv_host_window_create,
    lnv_host_window_destroy,
    lnv_host_set_title,
    NULL,   /* window_set_size: the host sizes its windows and reports RESIZED */
    NULL,   /* window_show */
    NULL,   /* window_set_fullscreen */
    lnv_host_set_text_input,
    lnv_host_set_cursor,
    lnv_host_clipboard_set,
    lnv_host_clipboard_get,
    NULL,   /* show_file_dialog */
    NULL,   /* display_count */
    NULL,   /* display_info */
    NULL,   /* system_theme */
    NULL,   /* window_set_hit_test */
    NULL,   /* open_url */
    NULL,   /* window_minimize */
    NULL,   /* window_maximize */
    NULL,   /* window_restore */
    NULL,   /* window_is_maximized */
    NULL,   /* window_set_a11y_get_object */
    lnv_host_caps_ex,
    NULL,   /* window_get_position */
    NULL,   /* window_set_position */
    NULL,   /* window_set_min_size */
    NULL,   /* window_set_max_size */
    NULL,   /* window_set_icon */
    NULL,   /* window_set_always_on_top */
    NULL,   /* window_is_always_on_top */
    NULL,   /* window_set_parent */
    NULL,   /* window_set_modal */
    NULL,   /* window_display_id */
    NULL,   /* window_coord_frame */
    NULL,   /* display_info_ex */
    lnv_host_update_text_input_area,
    NULL,   /* now_ns: host uses lnv_time_now_ns() */
    lnv_host_clipboard_set_data,
    lnv_host_clipboard_get_data,
    lnv_host_clipboard_has_format,
    lnv_host_clipboard_list_formats,
    lnv_host_clipboard_clear,
    NULL,   /* window_get_borders_dip */
    NULL,   /* native_display */
    lnv_host_preferred_locales,
    lnv_host_system_prefs,
    NULL,   /* tray_create */
    NULL,   /* tray_destroy */
    NULL,   /* tray_set_icon */
    NULL,   /* tray_set_tooltip */
    NULL,   /* tray_set_menu */
    lnv_host_start_drag,
    lnv_host_cancel_drag,
    NULL,   /* cleanup_drag */
    NULL,   /* window_get_insets: returns cached/zero insets */
    lnv_host_set_text_input_ex,
    NULL,   /* window_set_preferred_orientation */
    NULL,   /* window_trigger_haptic */
    NULL,   /* window_set_back_intercept */
    lnv_host_set_app_menu,
    lnv_host_set_app_menu_item_state,
    NULL,   /* app_menu_destroy */
    NULL,   /* window_raise */
    NULL,   /* set_keep_awake */
    NULL,   /* window_set_click_through */
    NULL,   /* window_set_opacity */
    NULL,   /* window_set_background */
    NULL,   /* window_set_material */
    NULL,   /* window_display_color */
    NULL,   /* window_request_headroom */
    NULL,   /* file_open */
    NULL,   /* file_name */
    NULL,   /* file_token */
    NULL,   /* set_audio_session */
    false,  /* display_color_live */
    NULL,   /* frame_drawn */
    false,  /* file_paths */
};

LnvResult lnv_platform_host_init_(LnvPlatform *p)
{
    p->be = &lnv_host_iface_;
    return LNV_OK;
}
