/*
 * Lunivect Platform - common layer: creation, the event queue with its string storage, the window
 * list, argument checks, and dispatch to the backend (RFC-0002).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ==== Helpers ================================================================================== */

LnvResult lnv_platform_fail_(const LnvPlatform *p, LnvResult r, const char *fmt, ...)
{
    char msg[384];
    va_list args;
    int n;
    va_start(args, fmt);
    n = vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    if (n < 0) msg[0] = '\0';
    return lnv_context_fail(p->ctx, r, "%s", msg);
}

static LnvResult lnv_platform_enter_(const LnvPlatform *p, const char *fn)
{
    if (lnv_context_check_thread(p->ctx) != LNV_OK) {
        return lnv_platform_fail_(p, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the platform", fn);
    }
    return LNV_OK;
}

static void lnv_platform_copy_cstr_(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    if (src != NULL) {
        while (n + 1u < cap && src[n] != '\0') ++n;
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

LnvPlatformWindow *lnv_platform_find_window_(const LnvPlatform *p, uint32_t id)
{
    LnvPlatformWindow *w;
    for (w = p->windows; w != NULL; w = w->next) {
        if (w->id == id) return w;
    }
    return NULL;
}

/* ==== Event queue ============================================================================== */

bool lnv_platform_queue_empty_(const LnvPlatform *p)
{
    return p->head >= p->queue.count;
}

LnvResult lnv_platform_queue_event_(LnvPlatform *p, const LnvEvent *ev, const char *const *strings, uint32_t count)
{
    LnvQueuedEvent_ q;
    uint32_t i;
    memset(&q, 0, sizeof(q));
    q.event = *ev;
    if (q.event.timestamp_ns == 0) q.event.timestamp_ns = lnv_time_now_ns();
    q.str_offset = p->pool.count;
    q.str_count = count;
    for (i = 0; i < count; ++i) {
        const char *s = (strings != NULL && strings[i] != NULL) ? strings[i] : "";
        if (lnv_vec_push_n(&p->pool, s, strlen(s) + 1u) != LNV_OK) {
            p->pool.count = q.str_offset;
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "platform event queue: out of memory");
        }
    }
    if (lnv_vec_push(&p->queue, &q) != LNV_OK) {
        p->pool.count = q.str_offset;
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "platform event queue: out of memory");
    }
    lnv_platform_raw_input_on_event_(p, &q.event);
    return LNV_OK;
}

/* Move the strings of a queued event into the "delivered" storage and point the event at them. */
static bool lnv_platform_deliver_strings_(LnvPlatform *p, const LnvQueuedEvent_ *q, LnvEvent *ev)
{
    const char *src;
    size_t total = 0, off = 0;
    uint32_t i;
    lnv_vec_clear(&p->delivered);
    lnv_vec_clear(&p->delivered_ptrs);
    if (q->str_count == 0) return true;   /* the pool may still be unallocated (NULL) */
    src = (const char *)p->pool.data + q->str_offset;
    for (i = 0; i < q->str_count; ++i) total += strlen(src + total) + 1u;
    if (lnv_vec_push_n(&p->delivered, src, total) != LNV_OK) return false;
    for (i = 0; i < q->str_count; ++i) {
        const char *s = (const char *)p->delivered.data + off;
        if (lnv_vec_push(&p->delivered_ptrs, (const void *)&s) != LNV_OK) return false;
        off += strlen(s) + 1u;
    }
    {
        const char *first = *LNV_VEC_AT(&p->delivered_ptrs, const char *, 0);
        switch (ev->type) {
        case LNV_EVENT_TEXT_INPUT: ev->u.text.text = first; break;
        case LNV_EVENT_TEXT_EDITING: ev->u.editing.text = first; break;
        case LNV_EVENT_DROP_FILE:
        case LNV_EVENT_DROP_TEXT: ev->u.drop.text = first; break;
        case LNV_EVENT_FILE_DIALOG:
            ev->u.dialog.paths = (const char *const *)p->delivered_ptrs.data;
            ev->u.dialog.path_count = q->str_count;
            break;
        default: break;
        }
    }
    return true;
}

/* Window state follows the events as they are delivered. */
static void lnv_platform_apply_window_event_(LnvPlatform *p, const LnvEvent *ev)
{
    LnvPlatformWindow *w;
    if (ev->window_id == 0) return;
    w = lnv_platform_find_window_(p, ev->window_id);
    if (w == NULL) return;
    if (ev->type == LNV_EVENT_WINDOW_RESIZED) {
        if (ev->u.window.width > 0) w->width = ev->u.window.width;
        if (ev->u.window.height > 0) w->height = ev->u.window.height;
        if (ev->u.window.pixel_width > 0) w->pixel_width = ev->u.window.pixel_width;
        if (ev->u.window.pixel_height > 0) w->pixel_height = ev->u.window.pixel_height;
        if (ev->u.window.scale > 0.0f) w->scale = ev->u.window.scale;
    } else if (ev->type == LNV_EVENT_WINDOW_SCALE_CHANGED && ev->u.window.scale > 0.0f) {
        w->scale = ev->u.window.scale;
        if (p->kind == LNV_PLATFORM_BACKEND_HOST) {   /* the host's pixels follow its scale */
            w->pixel_width = (int32_t)((float)w->width * w->scale + 0.5f);
            w->pixel_height = (int32_t)((float)w->height * w->scale + 0.5f);
        }
    }
}

static bool lnv_platform_pop_(LnvPlatform *p, LnvEvent *out)
{
    while (p->head < p->queue.count) {
        const LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, p->head);
        p->head++;
        if (q->event.type == LNV_EVENT_NONE) continue;   /* dropped (its window was destroyed) */
        *out = q->event;
        if (!lnv_platform_deliver_strings_(p, q, out)) {
            (void)lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "platform: out of memory delivering an event; it was dropped");
            continue;
        }
        lnv_platform_apply_window_event_(p, out);
        if (p->head >= p->queue.count) {   /* drained: storage can be reused */
            lnv_vec_clear(&p->queue);
            lnv_vec_clear(&p->pool);
            p->head = 0;
        }
        return true;
    }
    return false;
}

/* ==== Wake (backends without their own wait) ===================================================== */

void lnv_platform_signal_wake_(LnvPlatform *p)
{
    lnv_mutex_lock(&p->wake_mutex);
    p->wake_flag = true;
    lnv_cond_signal(&p->wake_cond);
    lnv_mutex_unlock(&p->wake_mutex);
}

void lnv_platform_wait_wake_(LnvPlatform *p, int64_t timeout_ns)
{
    int64_t deadline = timeout_ns > 0 ? lnv_time_now_ns() + timeout_ns : 0;
    lnv_mutex_lock(&p->wake_mutex);
    while (!p->wake_flag && timeout_ns != 0) {
        if (timeout_ns < 0) {
            lnv_cond_wait(&p->wake_cond, &p->wake_mutex);
        } else {
            int64_t left = deadline - lnv_time_now_ns();
            if (left <= 0) break;
            (void)lnv_cond_wait_timeout(&p->wake_cond, &p->wake_mutex, left);
        }
    }
    if (p->wake_flag) {
        p->wake_flag = false;
        p->woken = true;
    }
    lnv_mutex_unlock(&p->wake_mutex);
}

/* ==== Creation ================================================================================= */

LnvResult lnv_platform_create(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out_platform)
{
    static const char fn[] = "lnv_platform_create";
    LnvPlatformDesc d = lnv_platform_desc_default();
    const LnvAllocator *a;
    LnvPlatform *p;
    LnvResult r;
    LNV_VERIFY_ARG(out_platform != NULL);
    *out_platform = NULL;
    LNV_VERIFY_ARG(ctx != NULL);
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "%s: not the context's owner thread", fn);
    }
    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvPlatformDesc, app_name)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
        }
        d = *desc;
    }
    if (d.backend == LNV_PLATFORM_BACKEND_AUTO) {
#if defined(LNV_PLATFORM_HAS_SDL3)
        d.backend = LNV_PLATFORM_BACKEND_SDL3;
#else
        d.backend = LNV_PLATFORM_BACKEND_HOST;
#endif
    }
    if (d.backend != LNV_PLATFORM_BACKEND_SDL3 && d.backend != LNV_PLATFORM_BACKEND_HOST) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown backend %u", fn, (unsigned)d.backend);
    }
#if !defined(LNV_PLATFORM_HAS_SDL3)
    if (d.backend == LNV_PLATFORM_BACKEND_SDL3) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: the SDL3 backend is not built here (LNV_PLATFORM_SDL3)", fn);
    }
#endif
    if (d.host != NULL && d.backend != LNV_PLATFORM_BACKEND_HOST) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: host services are for the host backend", fn);
    }
    a = lnv_context_allocator(ctx);
    p = (LnvPlatform *)lnv_alloc(a, sizeof(LnvPlatform), LNV_ALIGNOF(LnvPlatform));
    if (p == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(p, 0, sizeof(*p));
    p->ctx = ctx;
    p->allocator = a;
    p->kind = d.backend;
    p->next_window_id = 1;
    if (d.host != NULL) {
        p->host = *d.host;
        p->has_host = true;
    }
    lnv_vec_init(&p->queue, a, sizeof(LnvQueuedEvent_), LNV_ALIGNOF(LnvQueuedEvent_));
    lnv_vec_init(&p->pool, a, 1, 1);
    lnv_vec_init(&p->delivered, a, 1, 1);
    lnv_vec_init(&p->delivered_ptrs, a, sizeof(const char *), LNV_ALIGNOF(const char *));
    r = lnv_mutex_init(&p->wake_mutex);
    if (r == LNV_OK) {
        r = lnv_cond_init(&p->wake_cond);
        if (r != LNV_OK) lnv_mutex_destroy(&p->wake_mutex);
    }
    if (r != LNV_OK) {
        lnv_free(a, p, sizeof(LnvPlatform), LNV_ALIGNOF(LnvPlatform));
        return lnv_context_fail(ctx, r, "%s: %s", fn, lnv_result_description(r));
    }
#if defined(LNV_PLATFORM_HAS_SDL3)
    if (d.backend == LNV_PLATFORM_BACKEND_SDL3) r = lnv_platform_sdl3_init_(p, &d);
    else
#endif
        r = lnv_platform_host_init_(p);
    if (r != LNV_OK) {
        lnv_cond_destroy(&p->wake_cond);
        lnv_mutex_destroy(&p->wake_mutex);
        lnv_vec_destroy(&p->queue);
        lnv_vec_destroy(&p->pool);
        lnv_vec_destroy(&p->delivered);
        lnv_vec_destroy(&p->delivered_ptrs);
        lnv_free(a, p, sizeof(LnvPlatform), LNV_ALIGNOF(LnvPlatform));
        return r;
    }
    lnv_context_object_created(ctx);
    *out_platform = p;
    return LNV_OK;
}

void lnv_platform_destroy(LnvPlatform *platform)
{
    LnvContext *ctx;
    const LnvAllocator *a;
    if (platform == NULL) return;
    if (lnv_platform_enter_(platform, "lnv_platform_destroy") != LNV_OK) return;
    ctx = platform->ctx;
    a = platform->allocator;
    lnv_platform_raw_input_disable(platform);
    while (platform->windows != NULL) {
        LNV_LOG_ERRORF(ctx, "platform", "leak: window %u '%s' was not destroyed before its platform", (unsigned)platform->windows->id,
                       platform->windows->title);
        lnv_platform_window_destroy(platform->windows);
    }
    platform->be->destroy(platform);
    lnv_cond_destroy(&platform->wake_cond);
    lnv_mutex_destroy(&platform->wake_mutex);
    lnv_vec_destroy(&platform->queue);
    lnv_vec_destroy(&platform->pool);
    lnv_vec_destroy(&platform->delivered);
    lnv_vec_destroy(&platform->delivered_ptrs);
    lnv_free(a, platform, sizeof(LnvPlatform), LNV_ALIGNOF(LnvPlatform));
    lnv_context_object_destroyed(ctx);
}

void lnv_platform_caps(const LnvPlatform *platform, LnvPlatformCaps *out_caps)
{
    LNV_VERIFY_ARG_VOID(platform != NULL && out_caps != NULL);
    memset(out_caps, 0, sizeof(*out_caps));
    platform->be->caps(platform, out_caps);
    out_caps->backend = platform->kind;
    lnv_platform_copy_cstr_(out_caps->backend_name, sizeof(out_caps->backend_name), platform->be->name);
}

/* ==== Events =================================================================================== */

bool lnv_platform_poll_event(LnvPlatform *platform, LnvEvent *out)
{
    LNV_VERIFY_ARG_RET(platform != NULL && out != NULL, false);
    memset(out, 0, sizeof(*out));
    if (lnv_platform_enter_(platform, "lnv_platform_poll_event") != LNV_OK) return false;
    if (lnv_platform_pop_(platform, out)) return true;
    if (platform->in_live) return false;   /* inside a modal loop: no nested pump */
    platform->be->pump(platform, 0);
    platform->woken = false;
    return lnv_platform_pop_(platform, out);
}

bool lnv_platform_wait_event(LnvPlatform *platform, int64_t timeout_ns, LnvEvent *out)
{
    int64_t deadline;
    LNV_VERIFY_ARG_RET(platform != NULL && out != NULL, false);
    memset(out, 0, sizeof(*out));
    if (lnv_platform_enter_(platform, "lnv_platform_wait_event") != LNV_OK) return false;
    if (lnv_platform_pop_(platform, out)) return true;
    if (platform->in_live) return false;   /* inside a modal loop: no nested pump, no waiting */
    deadline =timeout_ns > 0 ? lnv_time_now_ns() + timeout_ns : 0;
    platform->woken = false;
    for (;;) {
        int64_t left = timeout_ns < 0 ? -1 : 0;
        if (timeout_ns > 0) {
            left = deadline - lnv_time_now_ns();
            if (left < 0) left = 0;
        }
        platform->be->pump(platform, left);
        if (lnv_platform_pop_(platform, out)) {
            platform->woken = false;
            return true;
        }
        if (platform->woken) {
            platform->woken = false;
            return false;
        }
        if (left == 0) return false;
    }
}

void lnv_platform_wake(LnvPlatform *platform)
{
    LNV_VERIFY_ARG_VOID(platform != NULL);
    platform->be->wake(platform);
}

LnvResult lnv_platform_set_live_resize_callback(LnvPlatform *platform, LnvPlatformLiveResizeFn fn, void *user)
{
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_(platform, "lnv_platform_set_live_resize_callback");
    if (r != LNV_OK) return r;
    platform->live_fn = fn;
    platform->live_user = fn != NULL ? user : NULL;
    return LNV_OK;
}

void lnv_platform_live_resize_(LnvPlatform *p, LnvPlatformWindow *w)
{
    if (p->live_fn == NULL || p->in_live || w == NULL) return;
    p->in_live = true;
    p->live_fn(p->live_user, p, w->id);
    p->in_live = false;
}

LnvResult lnv_platform_push_event(LnvPlatform *platform, const LnvEvent *event)
{
    static const char fn[] = "lnv_platform_push_event";
    const char *strings[1];
    uint32_t count = 0;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && event != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (event->type == LNV_EVENT_NONE) return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: type NONE", fn);
    if (event->type == LNV_EVENT_FILE_DIALOG) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: FILE_DIALOG events come from lnv_platform_show_file_dialog", fn);
    }
    if (event->window_id != 0 && lnv_platform_find_window_(platform, event->window_id) == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: no window %u", fn, (unsigned)event->window_id);
    }
    switch (event->type) {
    case LNV_EVENT_TEXT_INPUT: strings[0] = event->u.text.text; count = 1; break;
    case LNV_EVENT_TEXT_EDITING: strings[0] = event->u.editing.text; count = 1; break;
    case LNV_EVENT_DROP_FILE:
    case LNV_EVENT_DROP_TEXT: strings[0] = event->u.drop.text; count = 1; break;
    default: break;
    }
    if (count == 1 && strings[0] == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: %s needs its text", fn, lnv_event_type_name(event->type));
    }
    return lnv_platform_queue_event_(platform, event, count != 0 ? strings : NULL, count);
}

/* ==== Windows ================================================================================== */

LnvResult lnv_platform_window_create(LnvPlatform *platform, const LnvPlatformWindowDesc *desc, LnvPlatformWindow **out_window)
{
    static const char fn[] = "lnv_platform_window_create";
    LnvPlatformWindow *w;
    LnvResult r;
    LNV_VERIFY_ARG(out_window != NULL);
    *out_window = NULL;
    LNV_VERIFY_ARG(platform != NULL && desc != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvPlatformWindowDesc, host_scale)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    if (desc->width <= 0 || desc->height <= 0 || desc->width > 65536 || desc->height > 65536) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: size %dx%d must be 1..65536 in each dimension", fn,
                                  (int)desc->width, (int)desc->height);
    }
    if (desc->flags & ~(uint32_t)0x3Fu) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x", fn, (unsigned)desc->flags);
    }
    if (!(desc->host_scale >= 0.0f) || desc->host_scale > 16.0f) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: host_scale must be 0..16", fn);
    }
    w = (LnvPlatformWindow *)lnv_alloc(platform->allocator, sizeof(LnvPlatformWindow), LNV_ALIGNOF(LnvPlatformWindow));
    if (w == NULL) return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(w, 0, sizeof(*w));
    w->platform = platform;
    w->flags = desc->flags;
    w->width = desc->width;
    w->height = desc->height;
    w->scale = 1.0f;
    lnv_platform_copy_cstr_(w->title, sizeof(w->title), desc->title);
    do {   /* ids are non-zero and unique among live windows */
        w->id = platform->next_window_id++;
        if (platform->next_window_id == 0) platform->next_window_id = 1;
    } while (w->id == 0 || lnv_platform_find_window_(platform, w->id) != NULL);
    r = platform->be->window_create(platform, w, desc);
    if (r != LNV_OK) {
        lnv_free(platform->allocator, w, sizeof(LnvPlatformWindow), LNV_ALIGNOF(LnvPlatformWindow));
        return r;
    }
    w->next = platform->windows;
    platform->windows = w;
    *out_window = w;
    return LNV_OK;
}

void lnv_platform_window_destroy(LnvPlatformWindow *window)
{
    LnvPlatform *p;
    LnvPlatformWindow **link;
    size_t i;
    if (window == NULL) return;
    p = window->platform;
    if (lnv_platform_enter_(p, "lnv_platform_window_destroy") != LNV_OK) return;
    for (link = &p->windows; *link != NULL; link = &(*link)->next) {
        if (*link == window) {
            *link = window->next;
            break;
        }
    }
    for (i = p->head; i < p->queue.count; ++i) {   /* drop its queued events */
        LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, i);
        if (q->event.window_id == window->id) q->event.type = LNV_EVENT_NONE;
    }
    p->be->window_destroy(p, window);
    lnv_free(p->allocator, window, sizeof(LnvPlatformWindow), LNV_ALIGNOF(LnvPlatformWindow));
}

uint32_t lnv_platform_window_id(const LnvPlatformWindow *window)
{
    return window != NULL ? window->id : 0;
}

LnvPlatformWindow *lnv_platform_window_from_id(LnvPlatform *platform, uint32_t id)
{
    LNV_VERIFY_ARG_RET(platform != NULL, NULL);
    return id != 0 ? lnv_platform_find_window_(platform, id) : NULL;
}

void lnv_platform_window_size(const LnvPlatformWindow *window, int32_t *out_width, int32_t *out_height)
{
    LNV_VERIFY_ARG_VOID(window != NULL);
    if (out_width != NULL) *out_width = window->width;
    if (out_height != NULL) *out_height = window->height;
}

void lnv_platform_window_pixel_size(const LnvPlatformWindow *window, int32_t *out_width, int32_t *out_height)
{
    LNV_VERIFY_ARG_VOID(window != NULL);
    if (out_width != NULL) *out_width = window->pixel_width;
    if (out_height != NULL) *out_height = window->pixel_height;
}

float lnv_platform_window_content_scale(const LnvPlatformWindow *window)
{
    return window != NULL ? window->scale : 1.0f;
}

LnvResult lnv_platform_window_native_surface(const LnvPlatformWindow *window, LnvNativeSurface *out_surface)
{
    LNV_VERIFY_ARG(window != NULL && out_surface != NULL);
    *out_surface = window->surface;
    if (!lnv_native_surface_is_valid(out_surface)) {
        memset(out_surface, 0, sizeof(*out_surface));
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_native_surface: window %u has no native surface Lunivect can render to",
                                  (unsigned)window->id);
    }
    return LNV_OK;
}

/* Shared entry for window operations: thread check, then the backend function or UNSUPPORTED. */
#define LNV_PLATFORM_WINDOW_OP_(window, fn_name, member, ...)                                                        \
    do {                                                                                                          \
        LnvResult r_;                                                                                             \
        LNV_VERIFY_ARG((window) != NULL);                                                                         \
        r_ = lnv_platform_enter_((window)->platform, fn_name);                                                    \
        if (r_ != LNV_OK) return r_;                                                                              \
        if ((window)->platform->be->member == NULL) {                                                             \
            return lnv_platform_fail_((window)->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", \
                                      fn_name, (window)->platform->be->name);                                     \
        }                                                                                                         \
        return (window)->platform->be->member((window)->platform, (window), __VA_ARGS__);                         \
    } while (0)

LnvResult lnv_platform_window_set_title(LnvPlatformWindow *window, const char *title)
{
    LNV_VERIFY_ARG(window != NULL && title != NULL);
    lnv_platform_copy_cstr_(window->title, sizeof(window->title), title);
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_title", window_set_title, title);
}

LnvResult lnv_platform_window_set_size(LnvPlatformWindow *window, int32_t width, int32_t height)
{
    LNV_VERIFY_ARG(window != NULL);
    if (width <= 0 || height <= 0 || width > 65536 || height > 65536) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_window_set_size: %dx%d is not 1..65536",
                                  (int)width, (int)height);
    }
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_size", window_set_size, width, height);
}

LnvResult lnv_platform_window_show(LnvPlatformWindow *window)
{
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_show", window_show, true);
}

LnvResult lnv_platform_window_hide(LnvPlatformWindow *window)
{
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_hide", window_show, false);
}

static LnvResult lnv_platform_window_op0_(LnvPlatformWindow *window, const char *fn_name,
                                          LnvResult (*fn)(LnvPlatform *, LnvPlatformWindow *))
{
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, fn_name);
    if (r != LNV_OK) return r;
    if (fn == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn_name, window->platform->be->name);
    }
    return fn(window->platform, window);
}

LnvResult lnv_platform_window_minimize(LnvPlatformWindow *window)
{
    LNV_VERIFY_ARG(window != NULL);
    return lnv_platform_window_op0_(window, "lnv_platform_window_minimize", window->platform->be->window_minimize);
}

LnvResult lnv_platform_window_maximize(LnvPlatformWindow *window)
{
    LNV_VERIFY_ARG(window != NULL);
    return lnv_platform_window_op0_(window, "lnv_platform_window_maximize", window->platform->be->window_maximize);
}

LnvResult lnv_platform_window_restore(LnvPlatformWindow *window)
{
    LNV_VERIFY_ARG(window != NULL);
    return lnv_platform_window_op0_(window, "lnv_platform_window_restore", window->platform->be->window_restore);
}

bool lnv_platform_window_is_maximized(const LnvPlatformWindow *window)
{
    LNV_VERIFY_ARG_RET(window != NULL, false);
    if (lnv_platform_enter_(window->platform, "lnv_platform_window_is_maximized") != LNV_OK) return false;
    if (window->platform->be->window_is_maximized == NULL) return false;
    return window->platform->be->window_is_maximized(window->platform, window);
}

LnvResult lnv_platform_window_set_fullscreen(LnvPlatformWindow *window, bool fullscreen)
{
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_fullscreen", window_set_fullscreen, fullscreen);
}

LnvResult lnv_platform_window_set_text_input(LnvPlatformWindow *window, bool enabled, LnvRect caret)
{
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_text_input", window_set_text_input, enabled, caret);
}

LnvResult lnv_platform_window_set_cursor(LnvPlatformWindow *window, LnvSystemCursor cursor)
{
    LNV_VERIFY_ARG(window != NULL);
    if (cursor >= LNV_CURSOR_COUNT) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_window_set_cursor: unknown cursor %u",
                                  (unsigned)cursor);
    }
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_cursor", window_set_cursor, cursor);
}

LnvResult lnv_platform_window_set_hit_test(LnvPlatformWindow *window, LnvPlatformHitTestFn fn, void *user)
{
    LNV_VERIFY_ARG(window != NULL);
    if ((window->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) == 0u) {
        LnvResult r = lnv_platform_enter_(window->platform, "lnv_platform_window_set_hit_test");
        if (r != LNV_OK) return r;
        return lnv_platform_fail_(window->platform, LNV_ERR_PRECONDITION,
                                  "lnv_platform_window_set_hit_test: window %u was not created with LNV_PLATFORM_WINDOW_CUSTOM_CHROME",
                                  (unsigned)window->id);
    }
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_hit_test", window_set_hit_test, fn, user);
}

LnvResult lnv_platform_window_set_a11y_get_object(LnvPlatformWindow *window,
                                                  LnvPlatformA11yGetObjectFn fn, void *user)
{
    LNV_VERIFY_ARG(window != NULL);
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_a11y_get_object",
                            window_set_a11y_get_object, fn, user);
}

/* ==== Clipboard, dialogs, displays, theme ======================================================= */

LnvResult lnv_platform_clipboard_set_text(LnvPlatform *platform, const char *utf8)
{
    static const char fn[] = "lnv_platform_clipboard_set_text";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && utf8 != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (!lnv_utf8_validate(utf8, strlen(utf8), NULL)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: the text is not valid UTF-8", fn);
    }
    if (platform->be->clipboard_set_text == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, platform->be->name);
    }
    return platform->be->clipboard_set_text(platform, utf8);
}

LnvResult lnv_platform_clipboard_get_text(LnvPlatform *platform, LnvStrBuf *out)
{
    static const char fn[] = "lnv_platform_clipboard_get_text";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->be->clipboard_get_text == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, platform->be->name);
    }
    return platform->be->clipboard_get_text(platform, out);
}

LnvResult lnv_platform_show_file_dialog(LnvPlatform *platform, const LnvFileDialogDesc *desc)
{
    static const char fn[] = "lnv_platform_show_file_dialog";
    uint32_t i;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && desc != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvFileDialogDesc, request_id) || desc->kind > LNV_FILE_DIALOG_FOLDER) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: need size and a known kind", fn);
    }
    if (desc->filter_count > 64u || (desc->filter_count != 0 && desc->filters == NULL)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: up to 64 filters with an array", fn);
    }
    for (i = 0; i < desc->filter_count; ++i) {
        if (desc->filters[i].name == NULL || desc->filters[i].pattern == NULL) {
            return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: filter %u needs a name and a pattern", fn, (unsigned)i);
        }
    }
    if (desc->parent != NULL && desc->parent->platform != platform) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: the parent window belongs to another platform", fn);
    }
    if (platform->be->show_file_dialog == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, platform->be->name);
    }
    return platform->be->show_file_dialog(platform, desc);
}

uint32_t lnv_platform_display_count(LnvPlatform *platform)
{
    LNV_VERIFY_ARG_RET(platform != NULL, 0);
    if (lnv_platform_enter_(platform, "lnv_platform_display_count") != LNV_OK || platform->be->display_count == NULL) return 0;
    return platform->be->display_count(platform);
}

LnvResult lnv_platform_display_info(LnvPlatform *platform, uint32_t index, LnvDisplayInfo *out_info)
{
    static const char fn[] = "lnv_platform_display_info";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out_info != NULL);
    memset(out_info, 0, sizeof(*out_info));
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->be->display_info == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, platform->be->name);
    }
    if (index >= lnv_platform_display_count(platform)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: display %u does not exist", fn, (unsigned)index);
    }
    return platform->be->display_info(platform, index, out_info);
}

LnvSystemTheme lnv_platform_system_theme(LnvPlatform *platform)
{
    LNV_VERIFY_ARG_RET(platform != NULL, LNV_THEME_UNKNOWN);
    if (lnv_platform_enter_(platform, "lnv_platform_system_theme") != LNV_OK || platform->be->system_theme == NULL) {
        return LNV_THEME_UNKNOWN;
    }
    return platform->be->system_theme(platform);
}

#define LNV_PLATFORM_URL_MAX 8192u

static bool lnv_platform_ascii_prefix_eq_(const char *s, size_t len, const char *lit)
{
    size_t i;
    for (i = 0; lit[i] != '\0'; ++i) {
        unsigned char c;
        if (i >= len) return false;
        c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (c != (unsigned char)lit[i]) return false;
    }
    return true;
}

static bool lnv_platform_url_allowed_(const char *url, size_t len)
{
    size_t i;
    if (len == 0 || len > LNV_PLATFORM_URL_MAX) return false;
    if (!lnv_utf8_validate(url, len, NULL)) return false;
    for (i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)url[i];
        if (c < 0x20u || c == 0x7Fu) return false;
    }
    if (lnv_platform_ascii_prefix_eq_(url, len, "http://")) return len > 7u;
    if (lnv_platform_ascii_prefix_eq_(url, len, "https://")) return len > 8u;
    if (lnv_platform_ascii_prefix_eq_(url, len, "mailto:")) return len > 7u;
    return false;
}

LnvResult lnv_platform_open_url(LnvPlatform *platform, const char *url)
{
    static const char fn[] = "lnv_platform_open_url";
    LnvResult r;
    size_t len;
    LNV_VERIFY_ARG(platform != NULL && url != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    len = strlen(url);
    if (len > LNV_PLATFORM_URL_MAX) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: url exceeds %u bytes", fn, (unsigned)LNV_PLATFORM_URL_MAX);
    }
    if (!lnv_platform_url_allowed_(url, len)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: url must be valid UTF-8 with an allowed scheme (http, https, mailto)", fn);
    }
    if (platform->be->open_url == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, platform->be->name);
    }
    return platform->be->open_url(platform, url);
}
