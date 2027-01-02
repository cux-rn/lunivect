/*
 * Lunivect Platform - common layer: creation, the event queue with its string storage, the window
 * list, argument checks, and dispatch to the backend (RFC-0002).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"
#include "clip_formats.h"
#include "../core/transfer_internal.h"

#include <math.h>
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

LnvResult lnv_platform_enter_pub_(const LnvPlatform *p, const char *fn)
{
    return lnv_platform_enter_(p, fn);
}

LnvResult lnv_platform_check_window_live_(const LnvPlatformWindow *w, const char *fn)
{
    if (w->deferred_destroy) {
        return lnv_platform_fail_(w->platform, LNV_ERR_PRECONDITION,
                                  "%s: window %u is being destroyed",
                                  fn, (unsigned)w->id);
    }
    if (w->native_lost) {
        return lnv_platform_fail_(w->platform, LNV_ERR_IO,
                                  "%s: window %u lost its native window after parent destruction",
                                  fn, (unsigned)w->id);
    }
    return LNV_OK;
}

void lnv_platform_drop_window_events_(LnvPlatform *p, uint32_t window_id)
{
    size_t i;
    for (i = p->head; i < p->queue.count; ++i) {
        LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, i);
        if (q->event.window_id == window_id) q->event.type = LNV_EVENT_NONE;
    }
}

void lnv_platform_drop_tray_events_(LnvPlatform *p, uint32_t tray_id)
{
    size_t i;
    for (i = p->head; i < p->queue.count; ++i) {
        LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, i);
        if (q->event.type == LNV_EVENT_TRAY_ACTIVATED && q->event.u.tray.tray_id == tray_id) {
            q->event.type = LNV_EVENT_NONE;
        }
    }
}

/* Iteratively detach surviving children of `root` across arbitrary parent-chain depths (no fixed
 * depth cap; KI-180). Whenever detaching a child fails, mark it `native_lost`, clear its local
 * parent/modal/surface, drop its pending events, and propagate iteratively to its descendants
 * before the parent's native window is recursively destroyed. */
static void lnv_platform_detach_or_lose_children_(LnvPlatform *p, LnvPlatformWindow *root)
{
    LnvPlatformWindow *c;
    bool progress = true;
    for (c = p->windows; c != NULL; c = c->next) c->detach_losing = false;
    root->detach_losing = true;
    while (progress) {
        progress = false;
        for (c = p->windows; c != NULL; c = c->next) {
            LnvPlatformWindow *cur_parent;
            bool detached;
            if (c == root || c->detach_losing || c->parent == NULL || !c->parent->detach_losing) {
                continue;
            }
            cur_parent = c->parent;
            if (c->native_lost) {
                c->parent = NULL;
                c->modal = false;
                c->detach_losing = true;
                progress = true;
                continue;
            }
            LNV_LOG_WARNF(p->ctx, "platform",
                          "lnv_platform_window_destroy: detaching surviving child window %u from destroyed parent %u",
                          (unsigned)c->id, (unsigned)cur_parent->id);
            detached = true;
            if (c->modal) {
                if (p->be->window_set_modal == NULL || p->be->window_set_modal(p, c, false) != LNV_OK) {
                    detached = false;
                } else {
                    c->modal = false;
                }
            }
            if (detached) {
                if (p->be->window_set_parent == NULL || p->be->window_set_parent(p, c, NULL) != LNV_OK) {
                    detached = false;
                }
            }
            if (detached) {
                c->parent = NULL;
            } else {
                LNV_LOG_ERRORF(p->ctx, "platform",
                               "lnv_platform_window_destroy: failed to detach child window %u from destroyed parent %u; marking child native_lost",
                               (unsigned)c->id, (unsigned)cur_parent->id);
                c->native_lost = true;
                c->parent = NULL;
                c->modal = false;
                if (c->text_input_active) {
                    c->text_input_active = false;
                    c->text_input_epoch = p->next_text_input_epoch++;
                }
                if (p->active_text_input_window_id == c->id) p->active_text_input_window_id = 0u;
                memset(&c->surface, 0, sizeof(c->surface));
                lnv_platform_drop_window_events_(p, c->id);
                c->detach_losing = true;
                progress = true;
            }
        }
    }
    for (c = p->windows; c != NULL; c = c->next) c->detach_losing = false;
    root->detach_losing = false;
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
        if (w->id == id) return w->deferred_destroy ? NULL : w;
    }
    return NULL;
}

static bool lnv_platform_has_window_id_(const LnvPlatform *p, uint32_t id)
{
    const LnvPlatformWindow *w;
    for (w = p->windows; w != NULL; w = w->next) {
        if (w->id == id) return true;
    }
    return false;
}

static void lnv_platform_window_free_now_(LnvPlatform *p, LnvPlatformWindow *window)
{
    LnvPlatformWindow **link;
    /* Detach any surviving children before destroying the parent (RFC-0026 §2.1, KI-180). */
    lnv_platform_detach_or_lose_children_(p, window);
    if (!window->native_lost && window->modal) {
        if (p->be->window_set_modal != NULL) (void)p->be->window_set_modal(p, window, false);
        window->modal = false;
    }
    window->parent = NULL;
    for (link = &p->windows; *link != NULL; link = &(*link)->next) {
        if (*link == window) {
            *link = window->next;
            break;
        }
    }
    lnv_platform_drop_window_events_(p, window->id);
    if (p->mc_on_window_destroy != NULL) p->mc_on_window_destroy(p, window);
    p->be->window_destroy(p, window);
    lnv_free(p->allocator, window, sizeof(LnvPlatformWindow), LNV_ALIGNOF(LnvPlatformWindow));
}

static LnvResult lnv_platform_be_set_text_input_(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret);

static void lnv_platform_reap_deferred_windows_(LnvPlatform *p)
{
    if (p == NULL || p->host_cb_depth > 0u || p->in_system_call > 0u || p->in_provide) return;
    p->reap_windows = false;
    for (;;) {
        LnvPlatformWindow *w = p->windows;
        while (w != NULL && !w->deferred_destroy) w = w->next;
        if (w == NULL) break;
        lnv_platform_drag_on_window_destroy_(p, w->id);
        if (w->deferred_ime_stop) {
            w->deferred_ime_stop = false;
            if (!w->native_lost && p->be != NULL && p->be->window_set_text_input != NULL) {
                LnvResult r;
                w->ime_stopping = true;
                r = lnv_platform_be_set_text_input_(p, w, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
                w->ime_stopping = false;
                if (r != LNV_OK) {
                    (void)lnv_platform_fail_(p, r,
                                             "lnv_platform_window_destroy: deferred backend IME stop failed on window %u (%s)",
                                             (unsigned)w->id, lnv_result_name(r));
                }
            }
        }
        lnv_platform_window_free_now_(p, w);
    }
}

void lnv_platform_call_out_(LnvPlatform *p, bool in_system)
{
    p->in_callback++;
    if (in_system) p->in_system_call++;
}

void lnv_platform_call_back_(LnvPlatform *p, bool in_system)
{
    p->in_callback--;
    if (in_system) p->in_system_call--;
}

bool lnv_platform_in_callback_(const LnvPlatform *p)
{
    return p != NULL && (p->host_cb_depth > 0u || p->in_callback > 0u);
}

bool lnv_platform_in_drag_(const LnvPlatform *p) { return p->in_drag_modal; }

uint64_t lnv_platform_active_drag_id_(const LnvPlatform *p) { return p != NULL ? p->active_drag_id : 0ull; }

LnvResult lnv_platform_clip_enter_(const LnvPlatform *p, const char *fn)
{
    LnvResult r = lnv_platform_enter_(p, fn);
    if (r == LNV_OK && p->in_provide) {
        r = lnv_platform_fail_(p, LNV_ERR_PRECONDITION, "%s: called while content is being made", fn);
    }
    return r;
}

void lnv_platform_host_cb_enter_(LnvPlatform *p)
{
    if (p != NULL) p->host_cb_depth++;
}

void lnv_platform_host_cb_leave_(LnvPlatform *p)
{
    if (p != NULL && p->host_cb_depth > 0u) {
        p->host_cb_depth--;
        if (p->host_cb_depth == 0u) lnv_platform_reap_deferred_windows_(p);
    }
}

int64_t lnv_platform_event_time_(int64_t now, int64_t stamped_now, int64_t stamped, int64_t *last)
{
    int64_t t = now;
    if (stamped > 0 && stamped < stamped_now) t -= stamped_now - stamped;
    if (t < *last) t = *last < now ? *last : now;
    *last = t;
    return t;
}

/* ==== Cross-window IME coordination (RFC-0026 §2.3) =========================================== */

static int64_t lnv_platform_now_ns_(const LnvPlatform *p)
{
    if (p != NULL && p->be != NULL && p->be->now_ns != NULL) return p->be->now_ns(p);
    return lnv_time_now_ns();
}

static LnvResult lnv_platform_be_set_text_input_(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret)
{
    LnvResult r;
    p->host_cb_depth++;
    r = p->be->window_set_text_input(p, w, enabled, caret);
    p->host_cb_depth--;
    return r;
}

static LnvResult lnv_platform_be_update_text_input_area_(LnvPlatform *p, LnvPlatformWindow *w, LnvRect caret)
{
    LnvResult r;
    p->host_cb_depth++;
    r = p->be->window_update_text_input_area(p, w, caret);
    p->host_cb_depth--;
    return r;
}

/* Strict close for explicit API transitions: propagates backend failure and keeps logical state
 * intact & retryable on error (unless the host callback destroyed the window, which marks it
 * deferred_destroy and tears down its logical IME state). */
static LnvResult lnv_platform_close_window_ime_strict_(LnvPlatform *p, LnvPlatformWindow *w)
{
    uint32_t wid;
    LnvResult r = LNV_OK;
    if (p == NULL || w == NULL) return LNV_OK;
    wid = w->id;
    if (!w->native_lost && p->be != NULL &&
        (p->be->window_set_text_input_ex != NULL || p->be->window_set_text_input != NULL)) {
        w->ime_stopping = true;
        if (p->be->window_set_text_input != NULL) {
            r = lnv_platform_be_set_text_input_(p, w, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        } else {
            LnvTextInputConfig off_cfg = lnv_text_input_config_default();
            r = p->be->window_set_text_input_ex(p, w, &off_cfg);
        }
    }
    {
        LnvPlatformWindow *cur = p->windows;
        while (cur != NULL && cur->id != wid) cur = cur->next;
        if (cur != NULL) cur->ime_stopping = false;
    }
    w = lnv_platform_find_window_(p, wid);
    if (w == NULL) {
        /* Destroyed inside host callback: logical IME state was already cleared on deferred_destroy. */
        return r;
    }
    if (r != LNV_OK) return r;
    if (w->text_input_active) {
        w->text_input_active = false;
        w->text_input_epoch = p->next_text_input_epoch++;
    }
    if (p->active_text_input_window_id == wid) {
        p->active_text_input_window_id = 0u;
    }
    return LNV_OK;
}

/* Force logical teardown for automatic FOCUS_LOST / out-of-order FOCUS_GAINED / window_destroy:
 * logs an explicit error if the backend stop fails, then still invalidates the logical session
 * so stale IME events are never delivered. */
static void lnv_platform_close_window_ime_force_(LnvPlatform *p, LnvPlatformWindow *w, const char *reason)
{
    uint32_t wid;
    if (p == NULL || w == NULL) return;
    wid = w->id;
    if (!w->native_lost && p->be != NULL &&
        (p->be->window_set_text_input_ex != NULL || p->be->window_set_text_input != NULL)) {
        LnvResult r;
        w->ime_stopping = true;
        if (p->be->window_set_text_input != NULL) {
            r = lnv_platform_be_set_text_input_(p, w, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        } else {
            LnvTextInputConfig off_cfg = lnv_text_input_config_default();
            r = p->be->window_set_text_input_ex(p, w, &off_cfg);
        }
        if (r != LNV_OK) {
            (void)lnv_platform_fail_(p, r, "%s: backend failed to stop IME on window %u (%s); forcing logical teardown",
                                     reason, (unsigned)wid, lnv_result_name(r));
        }
    }
    {
        LnvPlatformWindow *cur = p->windows;
        while (cur != NULL && cur->id != wid) cur = cur->next;
        if (cur != NULL) cur->ime_stopping = false;
    }
    w = lnv_platform_find_window_(p, wid);
    if (w != NULL && w->text_input_active) {
        w->text_input_active = false;
        w->text_input_epoch = p->next_text_input_epoch++;
    }
    if (p->active_text_input_window_id == wid) {
        p->active_text_input_window_id = 0u;
    }
}

bool lnv_platform_ime_accept_backend_event_(LnvPlatform *p, LnvPlatformWindow *w, int64_t event_ts_ns,
                                            bool *out_should_stop_stale)
{
    if (out_should_stop_stale != NULL) *out_should_stop_stale = false;
    if (p == NULL || w == NULL || w->native_lost) return false;
    /* Boundary B.1: inactive window or not the single active IME window -> drop.
     * Only allow a defensive backend stop when this window is genuinely inactive (never stop an
     * active window's fresh IME session during fast A -> B -> A switching). */
    if (!w->text_input_active || w->id != p->active_text_input_window_id) {
        if (!w->text_input_active && out_should_stop_stale != NULL) *out_should_stop_stale = true;
        return false;
    }
    /* Boundary B.2: active session, but backend event timestamp predates text_input_started_ns ->
     * late event from an older session; drop silently and NEVER stop the fresh session. */
    if (event_ts_ns != 0 && event_ts_ns < w->text_input_started_ns) {
        return false;
    }
    return true;
}

/* ==== Event queue ============================================================================== */

bool lnv_platform_queue_empty_(const LnvPlatform *p)
{
    return p->head >= p->queue.count;
}

void lnv_platform_measure_wheel_(LnvEvent *ev, const LnvWheelUnits_ *units, int64_t *last_precise_ns)
{
    LnvPointerEventData *pe = &ev->u.pointer;
    bool precise;
    if (!isfinite(pe->wheel_x) || !isfinite(pe->wheel_y)) pe->wheel_x = pe->wheel_y = 0.0f;
    /* Only a device without notches sends parts of one. It also hits a whole number now and then. */
    precise = pe->wheel_x != floorf(pe->wheel_x) || pe->wheel_y != floorf(pe->wheel_y);
    if (precise) {
        *last_precise_ns = ev->timestamp_ns;
    } else {
        precise = *last_precise_ns != 0 && ev->timestamp_ns >= *last_precise_ns &&
                  ev->timestamp_ns - *last_precise_ns < 500 * LNV_NS_PER_MS;
    }
    /* A notched wheel turns in one direction at a time. */
    pe->wheel_unit_dip = precise && units->precise > 0.0f ? units->precise :
                         pe->wheel_y != 0.0f ? units->notch_y : units->notch_x;
    pe->wheel_flags = precise ? LNV_WHEEL_PRECISE : 0u;
}

void lnv_platform_measure_pinch_(LnvEvent *ev, float scale, bool since_begin, float *total)
{
    float by = 1.0f;
    if (ev->u.gesture.phase == LNV_GESTURE_BEGIN) *total = 1.0f;
    if (ev->u.gesture.phase == LNV_GESTURE_UPDATE && isfinite(scale) && scale > 0.0f) {
        by = since_begin ? scale / *total : scale;
        if (isfinite(by) && by > 0.0f) *total = scale;
        else by = 1.0f;
    }
    ev->u.gesture.scale = by;
}

LnvResult lnv_platform_queue_event_(LnvPlatform *p, const LnvEvent *ev, const char *const *strings, uint32_t count)
{
    LnvQueuedEvent_ q;
    uint32_t i;
    if (ev->window_id != 0u &&
        (ev->type == LNV_EVENT_POINTER_DOWN || ev->type == LNV_EVENT_POINTER_MOVE ||
         ev->type == LNV_EVENT_POINTER_UP || ev->type == LNV_EVENT_POINTER_CANCEL)) {
        LnvPlatformWindow *pw = lnv_platform_find_window_(p, ev->window_id);
        if (pw != NULL) {
            uint32_t btn = ev->u.pointer.button;
            uint32_t bit = (btn >= 1u && btn <= 32u) ? LNV_BUTTON_MASK(btn) : 0u;
            if (ev->type == LNV_EVENT_POINTER_DOWN) {
                pw->drag_suppressed_buttons &= ~bit;
                pw->pointer_buttons_down |= bit;
                pw->last_pointer_id = ev->u.pointer.pointer_id;
                pw->last_pointer_type = ev->u.pointer.pointer_type;
                pw->last_pointer_x = ev->u.pointer.x;
                pw->last_pointer_y = ev->u.pointer.y;
            } else if (ev->type == LNV_EVENT_POINTER_MOVE) {
                pw->last_pointer_id = ev->u.pointer.pointer_id;
                pw->last_pointer_type = ev->u.pointer.pointer_type;
                pw->last_pointer_x = ev->u.pointer.x;
                pw->last_pointer_y = ev->u.pointer.y;
            } else if (ev->type == LNV_EVENT_POINTER_UP) {
                pw->pointer_buttons_down &= ~bit;
                if (bit != 0u && (pw->drag_suppressed_buttons & bit) != 0u) {
                    /* Drop every stale release (SDL- or OS-synthesized) until the next POINTER_DOWN. */
                    return LNV_OK;
                }
            } else { /* LNV_EVENT_POINTER_CANCEL */
                if (bit != 0u) pw->pointer_buttons_down &= ~bit;
                else pw->pointer_buttons_down = 0u;
            }
        }
    }
    memset(&q, 0, sizeof(q));
    q.event = *ev;
    if (q.event.timestamp_ns == 0) q.event.timestamp_ns = lnv_platform_now_ns_(p);
    if (q.event.type == LNV_EVENT_TEXT_INPUT || q.event.type == LNV_EVENT_TEXT_EDITING ||
        q.event.type == LNV_EVENT_TEXT_REPLACE) {
        LnvPlatformWindow *tw = q.event.window_id != 0u ? lnv_platform_find_window_(p, q.event.window_id) : NULL;
        q.has_ime_epoch = true;
        q.ime_epoch = (tw != NULL && tw->text_input_active && tw->id == p->active_text_input_window_id)
                          ? tw->text_input_epoch
                          : 0ull;
    }
    if (q.event.type == LNV_EVENT_APP_MENU_ACTIVATED) {
        uint32_t twid = q.event.u.app_menu.target_window_id;
        LnvPlatformWindow *tw = twid != 0u ? lnv_platform_find_window_(p, twid) : NULL;
        q.has_app_menu_focus_gen = true;
        q.app_menu_focus_gen = tw != NULL ? tw->focus_edit_gen : 0ull;
    }
    q.str_offset = p->pool.count;
    q.str_count = count;
    for (i = 0; i < count; ++i) {
        const char *s = (strings != NULL && strings[i] != NULL) ? strings[i] : "";
        if (lnv_vec_push_n(&p->pool, s, strlen(s) + 1u) != LNV_OK) {
            p->pool.count = q.str_offset;
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "platform event queue: out of memory");
        }
    }
    /* While a drag runs there is always room for the event that ends it: whoever has begun it waits for that one. */
    if (lnv_vec_reserve(&p->queue, p->queue.count + (p->active_drag_id != 0ull ? 2u : 1u)) != LNV_OK ||
        lnv_vec_push(&p->queue, &q) != LNV_OK) {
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
        case LNV_EVENT_TEXT_REPLACE: ev->u.text_replace.text = first; break;
        case LNV_EVENT_DROP_FILE:
        case LNV_EVENT_DROP_TEXT: ev->u.drop.text = first; break;
        case LNV_EVENT_FILE_DIALOG:
            ev->u.dialog.paths = (const char *const *)p->delivered_ptrs.data;
            ev->u.dialog.path_count = q->str_count;
            break;
        case LNV_EVENT_OPEN_FILES: {
            const char *const *ptrs = (const char *const *)p->delivered_ptrs.data;
            if (q->str_count >= 2u) {
                ev->u.open_files.working_dir = (ptrs[0][0] != '\0') ? ptrs[0] : NULL;
                ev->u.open_files.activation_token = (ptrs[1][0] != '\0') ? ptrs[1] : NULL;
                ev->u.open_files.count = q->str_count - 2u;
                ev->u.open_files.paths = (ev->u.open_files.count > 0u) ? (ptrs + 2) : NULL;
            }
            break;
        }
        case LNV_EVENT_HOTKEY: ev->u.hotkey.activation_token = first; break;
        default: break;
        }
    }
    return true;
}

/* Pixels per DIP that a window may take from an event. NaN, infinity or absurd values are ignored:
 * the host backend converts width * scale to int32_t, undefined when the product is out of range. */
bool lnv_platform_scale_ok_(float scale)
{
    return scale > 0.0f && scale <= 64.0f;
}

/* Round dip * scale to pixels, saturating: a host may report any positive size. */
int32_t lnv_platform_scaled_px_(int32_t dip, float scale)
{
    float px = (float)dip * scale + 0.5f;
    return px < 2147483520.0f ? (int32_t)px : INT32_MAX;   /* largest float below 2^31 */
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
        if (lnv_platform_scale_ok_(ev->u.window.scale)) w->scale = ev->u.window.scale;
    } else if (ev->type == LNV_EVENT_WINDOW_SCALE_CHANGED && lnv_platform_scale_ok_(ev->u.window.scale)) {
        w->scale = ev->u.window.scale;
        if (p->kind == LNV_PLATFORM_BACKEND_HOST) {   /* the host's pixels follow its scale */
            w->pixel_width = lnv_platform_scaled_px_(w->width, w->scale);
            w->pixel_height = lnv_platform_scaled_px_(w->height, w->scale);
        }
        if (w->text_input_active && !w->native_lost && p->be->window_update_text_input_area != NULL) {
            (void)lnv_platform_be_update_text_input_area_(p, w, w->last_caret_dip);
            lnv_platform_reap_deferred_windows_(p);
        }
    } else if (ev->type == LNV_EVENT_WINDOW_MOVED) {
        if (w->text_input_active && !w->native_lost && p->be->window_update_text_input_area != NULL) {
            (void)lnv_platform_be_update_text_input_area_(p, w, w->last_caret_dip);
            lnv_platform_reap_deferred_windows_(p);
        }
    } else if (ev->type == LNV_EVENT_WINDOW_FOCUS_LOST) {
        w->focus_edit_gen++;
        if (p->focused_window_id == w->id) p->focused_window_id = 0u;
        /* Commit cutoff (RFC-0026 §2.3 #2): close A's IME session upon FOCUS_LOST delivery
         * without re-entrantly pumping OS events. */
        if (w->text_input_active || p->active_text_input_window_id == w->id) {
            lnv_platform_close_window_ime_force_(p, w, "LNV_EVENT_WINDOW_FOCUS_LOST");
            lnv_platform_reap_deferred_windows_(p);
        }
    } else if (ev->type == LNV_EVENT_WINDOW_FOCUS_GAINED) {
        w->focus_edit_gen++;
        p->focused_window_id = w->id;
        /* If another window still owns the active IME session (e.g. out-of-order WM focus events),
         * close the old window's session immediately at cutoff. */
        if (p->active_text_input_window_id != 0u && p->active_text_input_window_id != w->id) {
            LnvPlatformWindow *old_w = lnv_platform_find_window_(p, p->active_text_input_window_id);
            if (old_w != NULL) {
                lnv_platform_close_window_ime_force_(p, old_w, "LNV_EVENT_WINDOW_FOCUS_GAINED");
                lnv_platform_reap_deferred_windows_(p);
            } else {
                p->active_text_input_window_id = 0u;
            }
        }
    }
}

static bool lnv_platform_pop_(LnvPlatform *p, LnvEvent *out)
{
    while (p->head < p->queue.count) {
        const LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, p->head);
        p->head++;
        if (q->event.type == LNV_EVENT_NONE) continue;   /* dropped (its window was destroyed) */
        /* Boundary A (RFC-0026 §2.3 #3-#4): verify queued IME session epoch before delivering
         * TEXT_INPUT / TEXT_EDITING. Stale events are dropped silently without stopping any fresh
         * active session (preserving fast A -> B -> A transitions). */
        if (q->event.type == LNV_EVENT_TEXT_INPUT || q->event.type == LNV_EVENT_TEXT_EDITING ||
            q->event.type == LNV_EVENT_TEXT_REPLACE) {
            LnvPlatformWindow *tw = q->event.window_id != 0u ? lnv_platform_find_window_(p, q->event.window_id) : NULL;
            if (tw == NULL || tw->native_lost || tw->id != p->active_text_input_window_id ||
                !tw->text_input_active || !q->has_ime_epoch || q->ime_epoch == 0ull ||
                q->ime_epoch != tw->text_input_epoch) {
                continue;
            }
        }
        if (q->event.type == LNV_EVENT_APP_MENU_ACTIVATED) {
            if (!lnv_platform_app_menu_accept_event_(p, &q->event)) continue;
            p->has_last_app_menu_focus_gen = q->has_app_menu_focus_gen;
            p->last_app_menu_focus_gen = q->app_menu_focus_gen;
        } else {
            p->has_last_app_menu_focus_gen = false;
            p->last_app_menu_focus_gen = 0ull;
        }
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
        } else if (p->head >= 64u && p->head * 2u >= p->queue.count) {
            /* Compact partially consumed queues so alternating push/pop never grows unbounded (41#4). */
            size_t rem = p->queue.count - p->head;
            size_t min_off = p->pool.count;
            size_t idx;
            LnvQueuedEvent_ *base = (LnvQueuedEvent_ *)p->queue.data;
            for (idx = p->head; idx < p->queue.count; ++idx) {
                if (base[idx].str_count > 0u && base[idx].str_offset < min_off) {
                    min_off = base[idx].str_offset;
                }
            }
            if (min_off >= p->pool.count) {
                lnv_vec_clear(&p->pool);
            } else if (min_off > 0u) {
                size_t keep_bytes = p->pool.count - min_off;
                memmove(p->pool.data, (const char *)p->pool.data + min_off, keep_bytes);
                p->pool.count = keep_bytes;
                for (idx = p->head; idx < p->queue.count; ++idx) {
                    if (base[idx].str_count > 0u) base[idx].str_offset -= min_off;
                }
            }
            memmove(base, base + p->head, rem * sizeof(LnvQueuedEvent_));
            p->queue.count = rem;
            p->head = 0u;
        }
        return true;
    }
    if (p->queue.count > 0u && p->head >= p->queue.count) {
        lnv_vec_clear(&p->queue);
        lnv_vec_clear(&p->pool);
        p->head = 0;
    }
    return false;
}

/* now + timeout_ns for timeout_ns > 0, saturated at INT64_MAX (a plain sum overflows, undefined,
 * for timeouts near INT64_MAX; such a deadline is never reached, like an infinite wait). */
static int64_t lnv_platform_deadline_(int64_t now, int64_t timeout_ns)
{
    return timeout_ns > INT64_MAX - now ? INT64_MAX : now + timeout_ns;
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
    int64_t deadline = timeout_ns > 0 ? lnv_platform_deadline_(lnv_time_now_ns(), timeout_ns) : 0;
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

LNV_STATIC_ASSERT(LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 <= sizeof(LnvPlatformHostServices),
                  "RFC-0021: frozen 1.0 baseline must never exceed current sizeof");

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
        d.backend = desc->backend;
        d.host = desc->host;
        d.app_name = desc->app_name;
        if (LNV_DESC_HAS(desc, LnvPlatformDesc, app_id)) d.app_id = desc->app_id;
    }
    if (d.app_id != NULL && !lnv_platform_is_app_id_(d.app_id, NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: app_id must be 1 to 128 ASCII letters, digits, '.', '_' or '-'", fn);
    }
    if (d.backend == LNV_PLATFORM_BACKEND_AUTO) {
#if defined(LNV_PLATFORM_HAS_ANDROID)
        d.backend = LNV_PLATFORM_BACKEND_ANDROID;
#elif defined(LNV_PLATFORM_HAS_IOS)
        d.backend = LNV_PLATFORM_BACKEND_IOS;
#elif defined(LNV_PLATFORM_HAS_SDL3)
        d.backend = LNV_PLATFORM_BACKEND_SDL3;
#else
        d.backend = LNV_PLATFORM_BACKEND_HOST;
#endif
    }
    if (d.backend != LNV_PLATFORM_BACKEND_SDL3 &&
        d.backend != LNV_PLATFORM_BACKEND_HOST &&
        d.backend != LNV_PLATFORM_BACKEND_ANDROID &&
        d.backend != LNV_PLATFORM_BACKEND_IOS) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown backend %u", fn, (unsigned)d.backend);
    }
#if !defined(LNV_PLATFORM_HAS_SDL3)
    if (d.backend == LNV_PLATFORM_BACKEND_SDL3) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: the SDL3 backend is not built here (LNV_PLATFORM_SDL3)", fn);
    }
#endif
#if !defined(LNV_PLATFORM_HAS_ANDROID)
    if (d.backend == LNV_PLATFORM_BACKEND_ANDROID) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                "%s: the Android backend is not built here (LNV_PLATFORM_ANDROID)", fn);
    }
#endif
#if !defined(LNV_PLATFORM_HAS_IOS)
    if (d.backend == LNV_PLATFORM_BACKEND_IOS) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: the iOS backend is not built here", fn);
    }
#endif
    if (d.host != NULL && d.backend != LNV_PLATFORM_BACKEND_HOST) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: host services are for the host backend", fn);
    }
    if (d.host != NULL && d.host->size < LNV_PLATFORM_HOST_SERVICES_SIZE_1_0) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: host->size %u is too small", fn,
                                (unsigned)d.host->size);
    }
    a = lnv_context_allocator(ctx);
    p = (LnvPlatform *)lnv_alloc(a, sizeof(LnvPlatform), LNV_ALIGNOF(LnvPlatform));
    if (p == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(p, 0, sizeof(*p));
    p->ctx = ctx;
    p->allocator = a;
    p->kind = d.backend;
    p->next_window_id = 1;
    p->next_text_input_epoch = 1ull;
    if (d.host != NULL) {
        p->host = lnv_platform_host_services_init();
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, user)) p->host.user = d.host->user;
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, set_clipboard_text)) {
            p->host.set_clipboard_text = d.host->set_clipboard_text;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, get_clipboard_text)) {
            p->host.get_clipboard_text = d.host->get_clipboard_text;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, set_cursor)) p->host.set_cursor = d.host->set_cursor;
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, set_text_input)) {
            p->host.set_text_input = d.host->set_text_input;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, set_clipboard_data)) {
            p->host.set_clipboard_data = d.host->set_clipboard_data;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, get_clipboard_data)) {
            p->host.get_clipboard_data = d.host->get_clipboard_data;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, has_clipboard_format)) {
            p->host.has_clipboard_format = d.host->has_clipboard_format;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, list_clipboard_formats)) {
            p->host.list_clipboard_formats = d.host->list_clipboard_formats;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, clear_clipboard)) {
            p->host.clear_clipboard = d.host->clear_clipboard;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, get_system_prefs)) {
            p->host.get_system_prefs = d.host->get_system_prefs;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, get_preferred_locales)) {
            p->host.get_preferred_locales = d.host->get_preferred_locales;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, start_drag)) {
            p->host.start_drag = d.host->start_drag;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, cancel_drag)) {
            p->host.cancel_drag = d.host->cancel_drag;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, set_text_input_ex)) {
            p->host.set_text_input_ex = d.host->set_text_input_ex;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, set_app_menu)) {
            p->host.set_app_menu = d.host->set_app_menu;
        }
        if (LNV_DESC_HAS(d.host, LnvPlatformHostServices, set_app_menu_item_state)) {
            p->host.set_app_menu_item_state = d.host->set_app_menu_item_state;
        }
        p->has_host = true;
    }
    lnv_vec_init(&p->queue, a, sizeof(LnvQueuedEvent_), LNV_ALIGNOF(LnvQueuedEvent_));
    lnv_vec_init(&p->pool, a, 1, 1);
    lnv_vec_init(&p->delivered, a, 1, 1);
    lnv_vec_init(&p->delivered_ptrs, a, sizeof(const char *), LNV_ALIGNOF(const char *));
    lnv_vec_init(&p->clip_allocs, a, sizeof(LnvClipAllocRec_), LNV_ALIGNOF(LnvClipAllocRec_));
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
#if defined(LNV_PLATFORM_HAS_ANDROID)
    if (d.backend == LNV_PLATFORM_BACKEND_ANDROID) r = lnv_platform_android_init_(p, &d);
    else
#endif
#if defined(LNV_PLATFORM_HAS_IOS)
    if (d.backend == LNV_PLATFORM_BACKEND_IOS) r = lnv_platform_ios_init_(p);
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
        lnv_vec_destroy(&p->clip_allocs);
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
    if (platform->in_drag_modal) {
        (void)lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                 "lnv_platform_destroy: called re-entrantly during modal drag loop");
        if (platform->active_drag_id != 0ull && platform->be->cancel_drag != NULL) {
            (void)platform->be->cancel_drag(platform, platform->active_drag_id);
        }
        LNV_ASSERT(!platform->in_drag_modal);
        return;
    }
    if (platform->in_live) {
        (void)lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                 "lnv_platform_destroy: called re-entrantly during live resize callback");
        return;
    }
    if (platform->host_cb_depth > 0u || platform->in_callback > 0u) {
        (void)lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                 "lnv_platform_destroy: called inside a handler or a callback of the host");
        return;
    }
    if (platform->clip_reads_end != NULL) platform->clip_reads_end(platform);
    if (platform->clip_offer_last != NULL) platform->clip_offer_last(platform);
    lnv_platform_reap_deferred_windows_(platform);
    ctx = platform->ctx;
    a = platform->allocator;
    if (platform->attached_si != NULL) {
        lnv_si_clear_attached_platform_(platform->attached_si, platform);
        platform->attached_si = NULL;
    }
    if (platform->keep_awake != LNV_KEEP_AWAKE_OFF && platform->be != NULL && platform->be->set_keep_awake != NULL) {
        (void)platform->be->set_keep_awake(platform, LNV_KEEP_AWAKE_OFF);
        platform->keep_awake = LNV_KEEP_AWAKE_OFF;
    }
    lnv_platform_drag_on_destroy_(platform);
    lnv_platform_raw_input_disable(platform);
    lnv_platform_destroy_all_trays_(platform);
    if (platform->mc_destroy_all != NULL) platform->mc_destroy_all(platform);
    if (platform->hotkeys != NULL) platform->hotkeys_close(platform);
    if (platform->files != NULL) platform->files_end(platform);
    lnv_platform_app_menu_free_(platform);
    while (platform->windows != NULL) {
        LNV_LOG_ERRORF(ctx, "platform", "leak: window %u '%s' was not destroyed before its platform", (unsigned)platform->windows->id,
                       platform->windows->title);
        lnv_platform_window_destroy(platform->windows);
    }
    if (platform->drop_window != NULL) (void)platform->drop_window(platform, NULL, false);
    platform->be->destroy(platform);
    if (platform->clip_allocs.count > 0u) {
        LNV_LOG_ERRORF(ctx, "platform",
                       "leak: %zu clipboard buffer(s) were not freed via lnv_platform_clipboard_free before platform destroy",
                       platform->clip_allocs.count);
    }
    lnv_cond_destroy(&platform->wake_cond);
    lnv_mutex_destroy(&platform->wake_mutex);
    lnv_vec_destroy(&platform->queue);
    lnv_vec_destroy(&platform->pool);
    lnv_vec_destroy(&platform->delivered);
    lnv_vec_destroy(&platform->delivered_ptrs);
    lnv_vec_destroy(&platform->clip_allocs);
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

LnvResult lnv_platform_caps_ex(const LnvPlatform *platform, LnvPlatformCapsEx *out_caps)
{
    static const char fn[] = "lnv_platform_caps_ex";
    LnvPlatformCapsEx full;
    size_t copy_n;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out_caps != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (out_caps->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: out_caps->size %u is too small", fn,
                                  (unsigned)out_caps->size);
    }
    full = lnv_platform_caps_ex_default();
    if (platform->be->caps_ex != NULL) {
        platform->be->caps_ex(platform, &full);
    }
    copy_n = (size_t)out_caps->size < sizeof(full) ? (size_t)out_caps->size : sizeof(full);
    full.size = (uint32_t)copy_n;
    memcpy(out_caps, &full, copy_n);
    return LNV_OK;
}

/* ==== Events =================================================================================== */

bool lnv_platform_poll_event(LnvPlatform *platform, LnvEvent *out)
{
    LNV_VERIFY_ARG_RET(platform != NULL && out != NULL, false);
    memset(out, 0, sizeof(*out));
    if (lnv_platform_enter_(platform, "lnv_platform_poll_event") != LNV_OK) return false;
    if (platform->host_cb_depth > 0u || platform->in_callback > 0u) {
        (void)lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                 "lnv_platform_poll_event: called inside a handler or a callback of the host");
        return false;
    }
    if (platform->reap_windows) lnv_platform_reap_deferred_windows_(platform);
    if (platform->attached_si != NULL) {
        lnv_si_drain_to_platform_(platform->attached_si, platform);
    }
    if (platform->mc_pump != NULL) {
        platform->mc_pump(platform);
    }
    if (lnv_platform_pop_(platform, out)) return true;
    if (platform->in_live || platform->in_drag_modal) return false;   /* inside a modal loop: no nested pump */
    platform->be->pump(platform, 0);
    if (platform->mc_pump != NULL) {
        platform->mc_pump(platform);
    }
    if (platform->clip_reads_pump != NULL) platform->clip_reads_pump(platform);
    platform->woken = false;
    return lnv_platform_pop_(platform, out);
}

bool lnv_platform_wait_event(LnvPlatform *platform, int64_t timeout_ns, LnvEvent *out)
{
    int64_t deadline;
    LNV_VERIFY_ARG_RET(platform != NULL && out != NULL, false);
    memset(out, 0, sizeof(*out));
    if (lnv_platform_enter_(platform, "lnv_platform_wait_event") != LNV_OK) return false;
    if (platform->host_cb_depth > 0u || platform->in_callback > 0u) {
        (void)lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                 "lnv_platform_wait_event: called inside a handler or a callback of the host");
        return false;
    }
    if (platform->reap_windows) lnv_platform_reap_deferred_windows_(platform);
    if (platform->attached_si != NULL) {
        lnv_si_drain_to_platform_(platform->attached_si, platform);
    }
    if (lnv_platform_pop_(platform, out)) return true;
    if (platform->in_live || platform->in_drag_modal) return false;   /* inside a modal loop: no nested pump, no waiting */
    deadline = timeout_ns > 0 ? lnv_platform_deadline_(lnv_time_now_ns(), timeout_ns) : 0;
    platform->woken = false;
    for (;;) {
        int64_t left = timeout_ns < 0 ? -1 : 0;
        if (timeout_ns > 0) {
            left = deadline - lnv_time_now_ns();
            if (left < 0) left = 0;
        }
        platform->be->pump(platform, left);
        if (platform->mc_pump != NULL) {
            platform->mc_pump(platform);
        }
        if (platform->clip_reads_pump != NULL) platform->clip_reads_pump(platform);
        if (platform->attached_si != NULL) {
            lnv_si_drain_to_platform_(platform->attached_si, platform);
        }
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

LnvResult lnv_platform_set_resize_ahead(LnvPlatform *platform, bool enabled)
{
    static const char fn[] = "lnv_platform_set_resize_ahead";
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (enabled) {
        r = lnv_platform_caps_ex(platform, &cx);
        if (r != LNV_OK) return r;
        if (!cx.resize_ahead) {
            return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn,
                                      platform->be->name);
        }
    }
    platform->resize_ahead = enabled;
    return LNV_OK;
}

void lnv_platform_live_resize_(LnvPlatform *p, LnvPlatformWindow *w)
{
    if (p->live_fn == NULL || p->in_live || w == NULL) return;
    p->in_live = true;
    p->live_fn(p->live_user, p, w->id);
    p->in_live = false;
}

void lnv_platform_drag_frame_(LnvPlatform *p)
{
    const LnvDragPayload_ *payload = p->active_drag_payload;
    const int64_t now = lnv_time_now_ns();
    if (!p->in_drag_modal || payload == NULL || (payload->offer == NULL && payload->session == NULL)) return;
    if (lnv_platform_in_callback_(p) || p->in_provide || now < p->drag_frame_ns) return;
    p->drag_frame_ns = now + LNV_PLATFORM_DRAG_FRAME_NS_;
    lnv_platform_live_resize_(p, lnv_platform_find_window_(p, p->active_drag_source_wid));
}

uint32_t lnv_platform_focused_window_id_(const LnvPlatform *p)
{
    return p != NULL ? p->focused_window_id : 0u;
}

void lnv_platform_window_bump_focus_edit_gen_(LnvPlatformWindow *window)
{
    if (window != NULL) window->focus_edit_gen++;
}

uint64_t lnv_platform_window_focus_edit_gen_(const LnvPlatformWindow *window)
{
    return window != NULL ? window->focus_edit_gen : 0ull;
}

bool lnv_platform_last_app_menu_focus_gen_(const LnvPlatform *platform, uint64_t *out_gen)
{
    if (platform == NULL || !platform->has_last_app_menu_focus_gen) return false;
    if (out_gen != NULL) *out_gen = platform->last_app_menu_focus_gen;
    return true;
}

LnvPlatformBackend lnv_platform_kind_(const LnvPlatform *p)
{
    return p->kind;
}

void lnv_platform_frame_drawn_(LnvPlatform *p, float limit)
{
    if (p->be != NULL && p->be->frame_drawn != NULL) p->be->frame_drawn(p, limit);
}

bool lnv_platform_supports_text_input_ex_(const LnvPlatform *platform)
{
    if (platform == NULL || platform->be == NULL || platform->be->window_set_text_input_ex == NULL) {
        return false;
    }
    if (strcmp(platform->be->name, "host") == 0) {
        return platform->host.set_text_input_ex != NULL;
    }
    return true;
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
    if (event->type == LNV_EVENT_DRAG_OUT_COMPLETE) {
        if (event->window_id != 0u) {
            return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: DRAG_OUT_COMPLETE must have window_id == 0", fn);
        }
        if (!lnv_platform_drag_note_host_complete_(platform, event)) return LNV_OK;
    }
    if (event->type == LNV_EVENT_APP_MENU_ACTIVATED && event->window_id != 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: APP_MENU_ACTIVATED must have window_id == 0", fn);
    }
    if ((event->type == LNV_EVENT_MEDIA_CONTROL || event->type == LNV_EVENT_HOTKEY || event->type == LNV_EVENT_HOTKEYS_CHANGED ||
         event->type == LNV_EVENT_AUDIO_INTERRUPTION || event->type == LNV_EVENT_AUDIO_ROUTE_CHANGED) && event->window_id != 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: %s must have window_id == 0", fn, lnv_event_type_name(event->type));
    }
    if (event->type == LNV_EVENT_OPEN_FILES) {
        const char *of_strings[LNV_SINGLE_INSTANCE_MAX_ARGC + 2u];
        uint32_t of_count = 0u, oi;
        if (event->window_id != 0u) {
            return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: OPEN_FILES must have window_id == 0", fn);
        }
        if (event->u.open_files.count > LNV_SINGLE_INSTANCE_MAX_ARGC) {
            return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                      "%s: OPEN_FILES count %u exceeds %u", fn,
                                      (unsigned)event->u.open_files.count,
                                      (unsigned)LNV_SINGLE_INSTANCE_MAX_ARGC);
        }
        if (event->u.open_files.count > 0u && event->u.open_files.paths == NULL) {
            return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: OPEN_FILES paths is NULL with count > 0", fn);
        }
        of_strings[of_count++] = event->u.open_files.working_dir != NULL ? event->u.open_files.working_dir : "";
        of_strings[of_count++] = event->u.open_files.activation_token != NULL ? event->u.open_files.activation_token : "";
        for (oi = 0u; oi < event->u.open_files.count; ++oi) {
            of_strings[of_count++] = event->u.open_files.paths[oi] != NULL ? event->u.open_files.paths[oi] : "";
        }
        return lnv_platform_queue_event_(platform, event, of_strings, of_count);
    }
    if (event->window_id != 0 && lnv_platform_find_window_(platform, event->window_id) == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: no window %u", fn, (unsigned)event->window_id);
    }
    switch (event->type) {
    case LNV_EVENT_TEXT_INPUT: strings[0] = event->u.text.text; count = 1; break;
    case LNV_EVENT_TEXT_EDITING: strings[0] = event->u.editing.text; count = 1; break;
    case LNV_EVENT_TEXT_REPLACE: strings[0] = event->u.text_replace.text; count = 1; break;
    case LNV_EVENT_DROP_FILE:
    case LNV_EVENT_DROP_TEXT: strings[0] = event->u.drop.text; count = 1; break;
    case LNV_EVENT_HOTKEY:
        strings[0] = event->u.hotkey.activation_token;
        count = strings[0] != NULL ? 1u : 0u;
        break;
    default: break;
    }
    if (count == 1 && strings[0] == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: %s needs its text", fn, lnv_event_type_name(event->type));
    }
    /* Boundary B on host/injected IME events (RFC-0026 §2.3 #3, #4, #6): drop events whose
     * explicit timestamp predates the window's active text_input_started_ns without stopping it. */
    if ((event->type == LNV_EVENT_TEXT_INPUT || event->type == LNV_EVENT_TEXT_EDITING ||
         event->type == LNV_EVENT_TEXT_REPLACE) &&
        event->window_id != 0u && event->timestamp_ns != 0) {
        LnvPlatformWindow *tw = lnv_platform_find_window_(platform, event->window_id);
        if (tw != NULL && tw->text_input_active && tw->id == platform->active_text_input_window_id &&
            event->timestamp_ns < tw->text_input_started_ns) {
            return LNV_OK;
        }
    }
    return lnv_platform_queue_event_(platform, event, count != 0 ? strings : NULL, count);
}

/* ==== Windows ================================================================================== */

LnvResult lnv_platform_window_create(LnvPlatform *platform, const LnvPlatformWindowDesc *desc, LnvPlatformWindow **out_window)
{
    static const char fn[] = "lnv_platform_window_create";
    LnvPlatformWindowDesc d;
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
    d = lnv_platform_window_desc_default();
    d.title = desc->title;
    d.width = desc->width;
    d.height = desc->height;
    d.flags = desc->flags;
    d.host_surface = desc->host_surface;
    d.host_scale = desc->host_scale;
    if (LNV_DESC_HAS(desc, LnvPlatformWindowDesc, parent)) d.parent = desc->parent;
    if (LNV_DESC_HAS(desc, LnvPlatformWindowDesc, min_width)) d.min_width = desc->min_width;
    if (LNV_DESC_HAS(desc, LnvPlatformWindowDesc, min_height)) d.min_height = desc->min_height;
    if (LNV_DESC_HAS(desc, LnvPlatformWindowDesc, max_width)) d.max_width = desc->max_width;
    if (LNV_DESC_HAS(desc, LnvPlatformWindowDesc, max_height)) d.max_height = desc->max_height;
    if (LNV_DESC_HAS(desc, LnvPlatformWindowDesc, background)) d.background = desc->background;

    if (d.width <= 0 || d.height <= 0 || d.width > 65536 || d.height > 65536) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: size %dx%d must be 1..65536 in each dimension", fn,
                                  (int)d.width, (int)d.height);
    }
    if (d.flags & ~(uint32_t)0x7FFu) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x", fn, (unsigned)d.flags);
    }
    if (!(d.host_scale >= 0.0f) || d.host_scale > 16.0f) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: host_scale must be 0..16", fn);
    }
    if (d.parent != NULL && d.parent->platform != platform) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: parent window belongs to another platform", fn);
    }
    if (d.parent != NULL && d.parent->deferred_destroy) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION, "%s: parent window %u is being destroyed", fn,
                                  (unsigned)d.parent->id);
    }
    if (d.parent != NULL && d.parent->native_lost) {
        return lnv_platform_fail_(platform, LNV_ERR_IO, "%s: parent window %u lost its native window", fn,
                                  (unsigned)d.parent->id);
    }
    if ((d.flags & LNV_PLATFORM_WINDOW_MODAL) != 0u && d.parent == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: LNV_PLATFORM_WINDOW_MODAL requires non-NULL parent", fn);
    }
    if (d.min_width < 0 || d.min_height < 0 || d.max_width < 0 || d.max_height < 0 ||
        d.min_width > 65536 || d.min_height > 65536 || d.max_width > 65536 || d.max_height > 65536) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: min/max size constraints must be in 0..65536", fn);
    }
    if ((d.min_width > 0 && d.max_width > 0 && d.min_width > d.max_width) ||
        (d.min_height > 0 && d.max_height > 0 && d.min_height > d.max_height)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: min size cannot exceed max size", fn);
    }
    w = (LnvPlatformWindow *)lnv_alloc(platform->allocator, sizeof(LnvPlatformWindow), LNV_ALIGNOF(LnvPlatformWindow));
    if (w == NULL) return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(w, 0, sizeof(*w));
    w->platform = platform;
    w->flags = d.flags;
    w->width = d.width;
    w->height = d.height;
    w->min_width = d.min_width;
    w->min_height = d.min_height;
    w->max_width = d.max_width;
    w->max_height = d.max_height;
    w->parent = d.parent;
    w->always_on_top = (d.flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) != 0u;
    w->modal = (d.flags & LNV_PLATFORM_WINDOW_MODAL) != 0u;
    w->click_through = false;
    w->opacity = 1.0f;
    w->background = d.background;
    w->scale = 1.0f;
    w->insets = lnv_window_insets_default();
    w->focus_edit_gen = 1ull;
    lnv_platform_copy_cstr_(w->title, sizeof(w->title), d.title);
    do {   /* ids are non-zero and unique among live/deferred windows */
        w->id = platform->next_window_id++;
        if (platform->next_window_id == 0) platform->next_window_id = 1;
    } while (w->id == 0 || lnv_platform_has_window_id_(platform, w->id));
    r = platform->be->window_create(platform, w, &d);
    if (r != LNV_OK) {
        lnv_free(platform->allocator, w, sizeof(LnvPlatformWindow), LNV_ALIGNOF(LnvPlatformWindow));
        return r;
    }
    w->next = platform->windows;
    platform->windows = w;
    if (platform->drop_window != NULL) (void)platform->drop_window(platform, w, true);   /* it has written into the log why not */
    *out_window = w;
    return LNV_OK;
}

void lnv_platform_window_destroy(LnvPlatformWindow *window)
{
    LnvPlatform *p;
    uint32_t wid;
    if (window == NULL) return;
    p = window->platform;
    if (lnv_platform_enter_(p, "lnv_platform_window_destroy") != LNV_OK) return;
    if (window->deferred_destroy) return;
    wid = window->id;
    if (p->focused_window_id == wid) p->focused_window_id = 0u;
    /* Never cancel an active drag synchronously during LnvDataOffer.provide/make_files: doing so
     * frees active_drag_payload while the offer callback caller still holds it on the stack. */
    if (!p->in_provide) lnv_platform_drag_on_window_destroy_(p, wid);
    if (p->host_cb_depth > 0u || p->in_system_call > 0u || p->in_provide) {
        p->reap_windows = true;
        /* Defer actual unlink/free until the active host callback unwinds (KI-182 / KI-404). */
        window->deferred_destroy = true;
        if ((window->text_input_active || p->active_text_input_window_id == wid) && !window->ime_stopping) {
            /* Stop backend IME once callbacks unwind (35#4). */
            window->deferred_ime_stop = true;
        }
        if (window->text_input_active) {
            window->text_input_active = false;
            window->text_input_epoch = p->next_text_input_epoch++;
        }
        if (p->active_text_input_window_id == wid) {
            p->active_text_input_window_id = 0u;
        }
        lnv_platform_drop_window_events_(p, wid);
        if (p->mc_on_window_destroy != NULL) p->mc_on_window_destroy(p, window);
        return;
    }
    /* Close active IME on this window before destroying it (RFC-0026 §2.3 #5). */
    if (window->text_input_active || p->active_text_input_window_id == wid) {
        lnv_platform_close_window_ime_force_(p, window, "lnv_platform_window_destroy");
        window = lnv_platform_find_window_(p, wid);
        if (window == NULL) {
            /* Marked deferred_destroy inside its own host IME stop callback; reap now. */
            lnv_platform_reap_deferred_windows_(p);
            return;
        }
    }
    lnv_platform_window_free_now_(p, window);
    lnv_platform_reap_deferred_windows_(p);
}

uint32_t lnv_platform_window_id(const LnvPlatformWindow *window)
{
    return window != NULL ? window->id : 0;
}

LnvPlatformWindow *lnv_platform_window_from_id(LnvPlatform *platform, uint32_t id)
{
    LNV_VERIFY_ARG_RET(platform != NULL, NULL);
    if (lnv_platform_enter_(platform, "lnv_platform_window_from_id") != LNV_OK) return NULL;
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
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL && out_surface != NULL);
    r = lnv_platform_enter_(window->platform, "lnv_platform_window_native_surface");
    if (r != LNV_OK) {
        memset(out_surface, 0, sizeof(*out_surface));
        return r;
    }
    if (window->native_lost || window->deferred_destroy) {
        memset(out_surface, 0, sizeof(*out_surface));
        return lnv_platform_check_window_live_(window, "lnv_platform_window_native_surface");
    }
    *out_surface = window->surface;
    if (!lnv_native_surface_is_valid(out_surface)) {
        memset(out_surface, 0, sizeof(*out_surface));
        /* Every start begins like that, and every time that the application comes back: nothing for the log. */
        if (window->platform->kind == LNV_PLATFORM_BACKEND_ANDROID || window->platform->kind == LNV_PLATFORM_BACKEND_IOS) return LNV_ERR_BUSY;
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_native_surface: window %u has no native surface Lunivect can render to",
                                  (unsigned)window->id);
    }
    return LNV_OK;
}

LnvResult lnv_platform_native_display(const LnvPlatform *platform, LnvNativeSurface *out_surface)
{
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out_surface != NULL);
    memset(out_surface, 0, sizeof(*out_surface));
    r = lnv_platform_enter_(platform, "lnv_platform_native_display");
    if (r != LNV_OK) return r;
    if (platform->be->native_display == NULL || !platform->be->native_display(platform, out_surface)) {
        memset(out_surface, 0, sizeof(*out_surface));
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_native_display: not supported by the %s backend",
                                  platform->be->name);
    }
    out_surface->window = NULL;
    out_surface->window_id = 0u;
    out_surface->layer = NULL;
    return LNV_OK;
}

bool lnv_platform_try_native_display_(const LnvPlatform *platform, LnvNativeSurface *out_surface)
{
    if (platform == NULL || out_surface == NULL) return false;
    memset(out_surface, 0, sizeof(*out_surface));
    if (platform->be->native_display == NULL || !platform->be->native_display(platform, out_surface)) {
        memset(out_surface, 0, sizeof(*out_surface));
        return false;
    }
    out_surface->window = NULL;
    out_surface->window_id = 0u;
    out_surface->layer = NULL;
    return true;
}

/* Shared entry for window operations: thread check, native-live check, then the backend function or UNSUPPORTED. */
#define LNV_PLATFORM_WINDOW_OP_(window, fn_name, member, ...)                                                        \
    do {                                                                                                          \
        LnvResult r_;                                                                                             \
        LNV_VERIFY_ARG((window) != NULL);                                                                         \
        r_ = lnv_platform_enter_((window)->platform, fn_name);                                                    \
        if (r_ != LNV_OK) return r_;                                                                              \
        r_ = lnv_platform_check_window_live_((window), fn_name);                                                  \
        if (r_ != LNV_OK) return r_;                                                                              \
        if ((window)->platform->be->member == NULL) {                                                             \
            return lnv_platform_fail_((window)->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", \
                                      fn_name, (window)->platform->be->name);                                     \
        }                                                                                                         \
        return (window)->platform->be->member((window)->platform, (window), __VA_ARGS__);                         \
    } while (0)

LnvResult lnv_platform_window_set_title(LnvPlatformWindow *window, const char *title)
{
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL && title != NULL);
    /* Check thread and native liveness before touching the window. */
    r = lnv_platform_enter_(window->platform, "lnv_platform_window_set_title");
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, "lnv_platform_window_set_title");
    if (r != LNV_OK) return r;
    if (window->platform->be->window_set_title == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_title: not supported by the %s backend",
                                  window->platform->be->name);
    }
    r = window->platform->be->window_set_title(window->platform, window, title);
    if (r == LNV_OK) {
        lnv_platform_copy_cstr_(window->title, sizeof(window->title), title);
    }
    return r;
}

LnvResult lnv_platform_window_set_size(LnvPlatformWindow *window, int32_t width, int32_t height)
{
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, "lnv_platform_window_set_size");
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, "lnv_platform_window_set_size");
    if (r != LNV_OK) return r;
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
    r = lnv_platform_check_window_live_(window, fn_name);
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
    if (window->native_lost || window->deferred_destroy) return false;
    if (window->platform->be->window_is_maximized == NULL) return false;
    return window->platform->be->window_is_maximized(window->platform, window);
}

LnvResult lnv_platform_window_set_fullscreen(LnvPlatformWindow *window, bool fullscreen)
{
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_fullscreen", window_set_fullscreen, fullscreen);
}

LnvResult lnv_platform_window_set_text_input(LnvPlatformWindow *window, bool enabled, LnvRect caret)
{
    static const char fn[] = "lnv_platform_window_set_text_input";
    LnvPlatform *p;
    LnvResult r;
    uint32_t wid;
    LNV_VERIFY_ARG(window != NULL);
    p = window->platform;
    r = lnv_platform_enter_(p, fn);
    if (r != LNV_OK) return r;
    if (p->host_cb_depth > 0u) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "%s: called re-entrantly from host callback", fn);
    }
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (p->be->window_set_text_input == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, p->be->name);
    }
    wid = window->id;
    if (enabled) {
        if (!isfinite(caret.x) || !isfinite(caret.y) || !isfinite(caret.w) || !isfinite(caret.h) ||
            caret.w < 0.0f || caret.h < 0.0f) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: invalid caret rect", fn);
        }
        /* RFC-0026 §2.3 #1: single active IME window per process; close any other active window first.
         * Propagate backend failure so the single-active invariant holds and the caller can retry. */
        if (p->active_text_input_window_id != 0u && p->active_text_input_window_id != wid) {
            LnvPlatformWindow *old_w = lnv_platform_find_window_(p, p->active_text_input_window_id);
            if (old_w != NULL) {
                r = lnv_platform_close_window_ime_strict_(p, old_w);
                if (r != LNV_OK) {
                    lnv_platform_reap_deferred_windows_(p);
                    return r;
                }
            } else {
                p->active_text_input_window_id = 0u;
            }
            window = lnv_platform_find_window_(p, wid);
            if (window == NULL) {
                lnv_platform_reap_deferred_windows_(p);
                return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                          "%s: target window %u was destroyed during previous IME teardown",
                                          fn, (unsigned)wid);
            }
        }
        {
            /* Activate the session epoch BEFORE calling the backend so synchronous IME events pushed
             * from a host set_text_input(true) callback are stamped with the new epoch instead of 0 (35#3). */
            bool prev_active = window->text_input_active;
            uint64_t prev_epoch = window->text_input_epoch;
            int64_t prev_started_ns = window->text_input_started_ns;
            LnvRect prev_caret = window->last_caret_dip;
            uint32_t prev_active_wid = p->active_text_input_window_id;
            window->last_caret_dip = caret;
            if (!window->text_input_active) {
                window->text_input_active = true;
                window->text_input_epoch = p->next_text_input_epoch++;
                window->text_input_started_ns = lnv_platform_now_ns_(p);
            }
            p->active_text_input_window_id = wid;
            r = lnv_platform_be_set_text_input_(p, window, true, caret);
            window = lnv_platform_find_window_(p, wid);
            if (window == NULL) {
                lnv_platform_reap_deferred_windows_(p);
                if (r != LNV_OK) return r;
                return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                          "%s: window %u was destroyed during host set_text_input callback",
                                          fn, (unsigned)wid);
            }
            if (r != LNV_OK) {
                window->text_input_active = prev_active;
                window->text_input_epoch = prev_active ? prev_epoch : p->next_text_input_epoch++;
                window->text_input_started_ns = prev_started_ns;
                window->last_caret_dip = prev_caret;
                p->active_text_input_window_id = prev_active_wid;
                lnv_platform_reap_deferred_windows_(p);
                return r;
            }
        }
        lnv_platform_reap_deferred_windows_(p);
        return LNV_OK;
    }
    r = lnv_platform_close_window_ime_strict_(p, window);
    lnv_platform_reap_deferred_windows_(p);
    return r;
}

LnvResult lnv_platform_window_set_text_input_ex(LnvPlatformWindow *window,
                                                const LnvTextInputConfig *cfg)
{
    static const char fn[] = "lnv_platform_window_set_text_input_ex";
    LnvPlatform *p;
    LnvTextInputConfig c;
    LnvResult r;
    uint32_t wid;
    LNV_VERIFY_ARG(window != NULL && cfg != NULL);
    p = window->platform;
    r = lnv_platform_enter_(p, fn);
    if (r != LNV_OK) return r;
    if (p->host_cb_depth > 0u) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION, "%s: called re-entrantly from host callback", fn);
    }
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (cfg->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: cfg->size %u is too small", fn,
                                  (unsigned)cfg->size);
    }
    c = lnv_text_input_config_default();
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, enabled)) c.enabled = cfg->enabled;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, autocorrect)) c.autocorrect = cfg->autocorrect;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, kind)) c.kind = cfg->kind;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, action)) c.action = cfg->action;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, caret_dip)) c.caret_dip = cfg->caret_dip;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, mirror_utf8)) c.mirror_utf8 = cfg->mirror_utf8;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, mirror_len)) c.mirror_len = cfg->mirror_len;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, mirror_origin_byte)) c.mirror_origin_byte = cfg->mirror_origin_byte;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, selection_start)) c.selection_start = cfg->selection_start;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, selection_end)) c.selection_end = cfg->selection_end;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, composing_start)) c.composing_start = cfg->composing_start;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, composing_end)) c.composing_end = cfg->composing_end;
    if (LNV_DESC_HAS(cfg, LnvTextInputConfig, revision)) c.revision = cfg->revision;

    if (c.kind > LNV_TEXT_INPUT_MULTILINE || c.action > LNV_TEXT_ACTION_GO) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: invalid kind/action", fn);
    }
    if (c.mirror_len > LNV_TEXT_INPUT_MAX_MIRROR_BYTES) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: mirror_len %u exceeds max %u", fn,
                                  (unsigned)c.mirror_len, (unsigned)LNV_TEXT_INPUT_MAX_MIRROR_BYTES);
    }
    if (c.mirror_len > 0u && c.mirror_utf8 == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: mirror_utf8 is NULL with non-zero mirror_len", fn);
    }
    if (c.selection_start > c.selection_end || c.selection_end > c.mirror_len) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: selection offsets out of mirror bounds", fn);
    }
    if ((c.composing_start < 0) != (c.composing_end < 0) ||
        (c.composing_start >= 0 && (c.composing_start > c.composing_end ||
                                    (uint32_t)c.composing_end > c.mirror_len))) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: composing offsets out of mirror bounds", fn);
    }
    if (c.enabled && (!isfinite(c.caret_dip.x) || !isfinite(c.caret_dip.y) ||
                      !isfinite(c.caret_dip.w) || !isfinite(c.caret_dip.h) ||
                      c.caret_dip.w < 0.0f || c.caret_dip.h < 0.0f)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: invalid caret_dip rect", fn);
    }
    if (p->be->window_set_text_input_ex == NULL && p->be->window_set_text_input == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, p->be->name);
    }
    if (p->be->window_set_text_input_ex == NULL) {
        return lnv_platform_window_set_text_input(window, c.enabled, c.caret_dip);
    }
    wid = window->id;
    if (c.enabled) {
        if (p->active_text_input_window_id != 0u && p->active_text_input_window_id != wid) {
            LnvPlatformWindow *old_w = lnv_platform_find_window_(p, p->active_text_input_window_id);
            if (old_w != NULL) {
                r = lnv_platform_close_window_ime_strict_(p, old_w);
                if (r != LNV_OK) {
                    lnv_platform_reap_deferred_windows_(p);
                    return r;
                }
            } else {
                p->active_text_input_window_id = 0u;
            }
            window = lnv_platform_find_window_(p, wid);
            if (window == NULL) {
                lnv_platform_reap_deferred_windows_(p);
                return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                          "%s: target window %u was destroyed during previous IME teardown",
                                          fn, (unsigned)wid);
            }
        }
        {
            bool prev_active = window->text_input_active;
            uint64_t prev_epoch = window->text_input_epoch;
            int64_t prev_started_ns = window->text_input_started_ns;
            LnvRect prev_caret = window->last_caret_dip;
            uint32_t prev_active_wid = p->active_text_input_window_id;
            window->last_caret_dip = c.caret_dip;
            if (!window->text_input_active) {
                window->text_input_active = true;
                window->text_input_epoch = p->next_text_input_epoch++;
                window->text_input_started_ns = lnv_platform_now_ns_(p);
            }
            p->active_text_input_window_id = wid;
            r = p->be->window_set_text_input_ex(p, window, &c);
            window = lnv_platform_find_window_(p, wid);
            if (window == NULL) {
                lnv_platform_reap_deferred_windows_(p);
                if (r != LNV_OK) return r;
                return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                          "%s: window %u was destroyed during set_text_input_ex callback",
                                          fn, (unsigned)wid);
            }
            if (r != LNV_OK) {
                window->text_input_active = prev_active;
                window->text_input_epoch = prev_active ? prev_epoch : p->next_text_input_epoch++;
                window->text_input_started_ns = prev_started_ns;
                window->last_caret_dip = prev_caret;
                p->active_text_input_window_id = prev_active_wid;
                lnv_platform_reap_deferred_windows_(p);
                return r;
            }
        }
        lnv_platform_reap_deferred_windows_(p);
        return LNV_OK;
    }
    r = lnv_platform_close_window_ime_strict_(p, window);
    lnv_platform_reap_deferred_windows_(p);
    return r;
}

LnvResult lnv_platform_window_get_insets(const LnvPlatformWindow *window, LnvWindowInsets *out_insets)
{
    static const char fn[] = "lnv_platform_window_get_insets";
    LnvWindowInsets full;
    size_t copy_n;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL && out_insets != NULL);
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (out_insets->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: out_insets->size %u is too small", fn, (unsigned)out_insets->size);
    }
    full = lnv_window_insets_default();
    if (window->platform->be->window_get_insets != NULL) {
        r = window->platform->be->window_get_insets(window->platform, window, &full);
        if (r != LNV_OK) return r;
    } else {
        full = window->insets;
    }
    copy_n = out_insets->size < (uint32_t)sizeof(full) ? out_insets->size : sizeof(full);
    full.size = (uint32_t)copy_n;
    memcpy(out_insets, &full, copy_n);
    return LNV_OK;
}

LnvResult lnv_platform_window_set_preferred_orientation(LnvPlatformWindow *window,
                                                        LnvScreenOrientation orientation)
{
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, "lnv_platform_window_set_preferred_orientation");
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, "lnv_platform_window_set_preferred_orientation");
    if (r != LNV_OK) return r;
    if (orientation > LNV_ORIENTATION_SENSOR_LANDSCAPE) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_window_set_preferred_orientation: unknown orientation %u",
                                  (unsigned)orientation);
    }
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_preferred_orientation",
                            window_set_preferred_orientation, orientation);
}

LnvResult lnv_platform_window_trigger_haptic(LnvPlatformWindow *window, LnvHapticKind kind)
{
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, "lnv_platform_window_trigger_haptic");
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, "lnv_platform_window_trigger_haptic");
    if (r != LNV_OK) return r;
    if (kind > LNV_HAPTIC_ERROR) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_window_trigger_haptic: unknown haptic kind %u",
                                  (unsigned)kind);
    }
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_trigger_haptic",
                            window_trigger_haptic, kind);
}

LnvResult lnv_platform_window_set_back_intercept(LnvPlatformWindow *window, bool intercept)
{
    LNV_VERIFY_ARG(window != NULL);
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_back_intercept",
                            window_set_back_intercept, intercept);
}

LnvResult lnv_platform_window_raise(LnvPlatform *platform,
                                    LnvPlatformWindow *window,
                                    const char *activation_token)
{
    static const char fn[] = "lnv_platform_window_raise";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && window != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (window->platform != platform || window->native_lost || window->deferred_destroy) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: invalid window", fn);
    }
    if (activation_token != NULL) {
        size_t i = 0u;
        while (i <= LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES && activation_token[i] != '\0') {
            unsigned char c = (unsigned char)activation_token[i];
            if (c < 0x20u || c == 0x7Fu) {
                return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: activation_token contains control character", fn);
            }
            i++;
        }
        if (i > LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES) {
            return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                      "%s: activation_token exceeds %u bytes", fn,
                                      (unsigned)LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES);
        }
    }
    if (platform->be == NULL || platform->be->window_raise == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    return platform->be->window_raise(platform, window, activation_token);
}

LnvResult lnv_platform_set_keep_awake(LnvPlatform *platform, LnvKeepAwake kind)
{
    static const char fn[] = "lnv_platform_set_keep_awake";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (kind > LNV_KEEP_AWAKE_SYSTEM) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: unknown keep-awake kind %u", fn, (unsigned)kind);
    }
    if (platform->be == NULL || platform->be->set_keep_awake == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    r = platform->be->set_keep_awake(platform, kind);
    if (r == LNV_OK) {
        platform->keep_awake = kind;
    }
    return r;
}

LnvResult lnv_platform_set_audio_session(LnvPlatform *platform, LnvAudioSessionCategory category)
{
    static const char fn[] = "lnv_platform_set_audio_session";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (category > LNV_AUDIO_SESSION_RECORD) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: unknown category %u", fn, (unsigned)category);
    }
    return platform->be->set_audio_session != NULL ? platform->be->set_audio_session(platform, category) : LNV_OK;
}

LnvResult lnv_platform_window_set_cursor(LnvPlatformWindow *window, LnvSystemCursor cursor)
{
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, "lnv_platform_window_set_cursor");
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, "lnv_platform_window_set_cursor");
    if (r != LNV_OK) return r;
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

/* ==== Extended Window Metadata & Mixed-DPI Coordinates (RFC-0026 §2.1-2.2) ==================== */

LnvResult lnv_platform_window_get_position(const LnvPlatformWindow *window, int32_t *out_x, int32_t *out_y)
{
    static const char fn[] = "lnv_platform_window_get_position";
    int32_t x = 0, y = 0;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL && (out_x != NULL || out_y != NULL));
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (window->platform->be->window_get_position == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    r = window->platform->be->window_get_position(window->platform, window, &x, &y);
    if (r != LNV_OK) return r;
    if (out_x != NULL) *out_x = x;
    if (out_y != NULL) *out_y = y;
    return LNV_OK;
}

LnvResult lnv_platform_window_set_position(LnvPlatformWindow *window, int32_t x, int32_t y)
{
    LNV_PLATFORM_WINDOW_OP_(window, "lnv_platform_window_set_position", window_set_position, x, y);
}

LnvResult lnv_platform_window_set_min_size(LnvPlatformWindow *window, int32_t min_w_dip, int32_t min_h_dip)
{
    static const char fn[] = "lnv_platform_window_set_min_size";
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (min_w_dip < 0 || min_h_dip < 0 || min_w_dip > 65536 || min_h_dip > 65536) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "%s: min size %dx%d must be in 0..65536",
                                  fn, (int)min_w_dip, (int)min_h_dip);
    }
    if ((min_w_dip > 0 && window->max_width > 0 && min_w_dip > window->max_width) ||
        (min_h_dip > 0 && window->max_height > 0 && min_h_dip > window->max_height)) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "%s: min size cannot exceed max size", fn);
    }
    if (window->platform->be->window_set_min_size == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    r = window->platform->be->window_set_min_size(window->platform, window, min_w_dip, min_h_dip);
    if (r == LNV_OK) {
        window->min_width = min_w_dip;
        window->min_height = min_h_dip;
    }
    return r;
}

LnvResult lnv_platform_window_set_max_size(LnvPlatformWindow *window, int32_t max_w_dip, int32_t max_h_dip)
{
    static const char fn[] = "lnv_platform_window_set_max_size";
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (max_w_dip < 0 || max_h_dip < 0 || max_w_dip > 65536 || max_h_dip > 65536) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "%s: max size %dx%d must be in 0..65536",
                                  fn, (int)max_w_dip, (int)max_h_dip);
    }
    if ((max_w_dip > 0 && window->min_width > 0 && max_w_dip < window->min_width) ||
        (max_h_dip > 0 && window->min_height > 0 && max_h_dip < window->min_height)) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "%s: max size cannot be below min size", fn);
    }
    if (window->platform->be->window_set_max_size == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    r = window->platform->be->window_set_max_size(window->platform, window, max_w_dip, max_h_dip);
    if (r == LNV_OK) {
        window->max_width = max_w_dip;
        window->max_height = max_h_dip;
    }
    return r;
}

LnvResult lnv_platform_window_set_icon(LnvPlatformWindow *window, const LnvPlatformIcon *icons, uint32_t count)
{
    static const char fn[] = "lnv_platform_window_set_icon";
    LnvResult r;
    size_t total_bytes = 0u;
    uint32_t i;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (count == 0u) {
        if (icons != NULL) {
            return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: pass icons == NULL when count == 0 to clear icon", fn);
        }
    } else {
        if (count > LNV_PLATFORM_MAX_ICON_IMAGES) {
            return lnv_platform_fail_(window->platform, LNV_ERR_LIMIT_EXCEEDED,
                                      "%s: icon count %u exceeds limit %u", fn, (unsigned)count,
                                      (unsigned)LNV_PLATFORM_MAX_ICON_IMAGES);
        }
        if (icons == NULL) {
            return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "%s: icons array is NULL", fn);
        }
        for (i = 0u; i < count; ++i) {
            size_t pixels = 0u, bytes = 0u, next_total = 0u;
            if (icons[i].rgba8 == NULL || icons[i].width == 0u || icons[i].height == 0u) {
                return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: icon[%u] has invalid dimensions or NULL rgba8", fn, (unsigned)i);
            }
            if (icons[i].width > LNV_PLATFORM_MAX_ICON_DIM || icons[i].height > LNV_PLATFORM_MAX_ICON_DIM) {
                return lnv_platform_fail_(window->platform, LNV_ERR_LIMIT_EXCEEDED,
                                          "%s: icon[%u] dimension %ux%u exceeds %u", fn, (unsigned)i,
                                          (unsigned)icons[i].width, (unsigned)icons[i].height,
                                          (unsigned)LNV_PLATFORM_MAX_ICON_DIM);
            }
            if (lnv_mul_overflow_size((size_t)icons[i].width, (size_t)icons[i].height, &pixels) ||
                lnv_mul_overflow_size(pixels, 4u, &bytes) ||
                lnv_add_overflow_size(total_bytes, bytes, &next_total)) {
                return lnv_platform_fail_(window->platform, LNV_ERR_OVERFLOW, "%s: icon[%u] byte size overflow", fn,
                                          (unsigned)i);
            }
            total_bytes = next_total;
            if (total_bytes > LNV_PLATFORM_MAX_ICON_BYTES) {
                return lnv_platform_fail_(window->platform, LNV_ERR_LIMIT_EXCEEDED,
                                          "%s: total icon bytes exceed %u", fn, (unsigned)LNV_PLATFORM_MAX_ICON_BYTES);
            }
        }
    }
    if (window->platform->be->window_set_icon == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    return window->platform->be->window_set_icon(window->platform, window, icons, count);
}

LnvResult lnv_platform_window_set_always_on_top(LnvPlatformWindow *window, bool on_top)
{
    static const char fn[] = "lnv_platform_window_set_always_on_top";
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (window->platform->be->window_set_always_on_top == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    r = window->platform->be->window_set_always_on_top(window->platform, window, on_top);
    if (r == LNV_OK) window->always_on_top = on_top;
    return r;
}

LnvResult lnv_platform_window_set_click_through(LnvPlatform *platform,
                                                LnvPlatformWindow *window,
                                                bool enabled)
{
    static const char fn[] = "lnv_platform_window_set_click_through";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && window != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (window->platform != platform) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: window belongs to another platform", fn);
    }
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (platform->be == NULL || platform->be->window_set_click_through == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    r = platform->be->window_set_click_through(platform, window, enabled);
    if (r == LNV_OK) window->click_through = enabled;
    return r;
}

LnvResult lnv_platform_window_set_background(LnvPlatformWindow *window, LnvColor8 color)
{
    static const char fn[] = "lnv_platform_window_set_background";
    LnvPlatform *p;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    p = window->platform;
    r = lnv_platform_enter_(p, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (p->be->window_set_background == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, p->be->name);
    }
    r = p->be->window_set_background(p, window, color);
    if (r == LNV_OK) window->background = color;
    return r;
}

LnvResult lnv_platform_window_set_opacity(LnvPlatform *platform,
                                          LnvPlatformWindow *window,
                                          float opacity)
{
    static const char fn[] = "lnv_platform_window_set_opacity";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && window != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (window->platform != platform) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: window belongs to another platform", fn);
    }
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (!isfinite(opacity) || opacity < 0.0f || opacity > 1.0f) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: opacity %.6g must be finite and in [0, 1]", fn, (double)opacity);
    }
    if (platform->be == NULL || platform->be->window_set_opacity == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    r = platform->be->window_set_opacity(platform, window, opacity);
    if (r == LNV_OK) window->opacity = opacity;
    return r;
}

LnvResult lnv_platform_window_set_material(LnvPlatform *platform,
                                           LnvPlatformWindow *window,
                                           LnvWindowMaterial material,
                                           bool dark)
{
    static const char fn[] = "lnv_platform_window_set_material";
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && window != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (window->platform != platform) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: window belongs to another platform", fn);
    }
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (material > LNV_WINDOW_MATERIAL_TRANSIENT) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: unknown material %u", fn, (unsigned)material);
    }
    if (material == window->material && (material == LNV_WINDOW_MATERIAL_NONE || dark == window->material_dark)) return LNV_OK;
    if (material != LNV_WINDOW_MATERIAL_NONE) {
        if (platform->be->caps_ex != NULL) platform->be->caps_ex(platform, &cx);
        if (platform->be->window_set_material == NULL || (cx.window_materials & (1u << material)) == 0u) {
            return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: this system has no material %u (%s backend)", fn,
                                      (unsigned)material, platform->be->name);
        }
        if ((window->flags & LNV_PLATFORM_WINDOW_TRANSPARENT) == 0u) {
            return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                      "%s: the window was not created with LNV_PLATFORM_WINDOW_TRANSPARENT", fn);
        }
    }
    r = platform->be->window_set_material(platform, window, material, dark);
    if (r == LNV_OK) {
        window->material = material;
        window->material_dark = dark;
    }
    return r;
}

bool lnv_platform_window_is_always_on_top(const LnvPlatformWindow *window)
{
    LNV_VERIFY_ARG_RET(window != NULL, false);
    if (lnv_platform_enter_(window->platform, "lnv_platform_window_is_always_on_top") != LNV_OK) return false;
    if (window->native_lost || window->deferred_destroy) return false;
    if (window->platform->be->window_is_always_on_top == NULL) return false;
    return window->platform->be->window_is_always_on_top(window->platform, window);
}

LnvResult lnv_platform_window_set_parent(LnvPlatformWindow *window, LnvPlatformWindow *parent)
{
    static const char fn[] = "lnv_platform_window_set_parent";
    const LnvPlatformWindow *cur;
    bool cleared_modal = false;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (parent == window) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT, "%s: window cannot be its own parent", fn);
    }
    if (parent != NULL) {
        if (parent->platform != window->platform) {
            return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: parent window belongs to another platform", fn);
        }
        r = lnv_platform_check_window_live_(parent, fn);
        if (r != LNV_OK) return r;
        for (cur = parent; cur != NULL; cur = cur->parent) {
            if (cur == window) {
                return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: ancestor cycle detected in parent chain", fn);
            }
        }
    }
    if (window->platform->be->window_set_parent == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    if (parent == NULL && window->modal) {
        if (window->platform->be->window_set_modal == NULL) {
            return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED,
                                      "%s: cannot clear modal state before detaching parent", fn);
        }
        r = window->platform->be->window_set_modal(window->platform, window, false);
        if (r != LNV_OK) return r;
        window->modal = false;
        cleared_modal = true;
    }
    r = window->platform->be->window_set_parent(window->platform, window, parent);
    if (r == LNV_OK) {
        window->parent = parent;
        return LNV_OK;
    }
    if (cleared_modal) {
        /* Roll back modal state on parent-detach failure so local and native states stay aligned. */
        if (window->platform->be->window_set_modal(window->platform, window, true) == LNV_OK) {
            window->modal = true;
        }
    }
    return r;
}

LnvResult lnv_platform_window_set_modal(LnvPlatformWindow *window, bool modal)
{
    static const char fn[] = "lnv_platform_window_set_modal";
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (modal && window->parent == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_PRECONDITION,
                                  "%s: enabling modal requires a non-NULL parent window", fn);
    }
    if (window->platform->be->window_set_modal == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    r = window->platform->be->window_set_modal(window->platform, window, modal);
    if (r == LNV_OK) window->modal = modal;
    return r;
}

uint32_t lnv_platform_window_display_id(const LnvPlatformWindow *window)
{
    LNV_VERIFY_ARG_RET(window != NULL, 0u);
    if (lnv_platform_enter_(window->platform, "lnv_platform_window_display_id") != LNV_OK) return 0u;
    if (window->native_lost || window->deferred_destroy) return 0u;
    if (window->platform->be->window_display_id == NULL) return 0u;
    return window->platform->be->window_display_id(window->platform, window);
}

LnvResult lnv_platform_window_client_to_desktop(const LnvPlatformWindow *window,
                                                float local_x_dip, float local_y_dip,
                                                int32_t *out_desktop_x, int32_t *out_desktop_y)
{
    static const char fn[] = "lnv_platform_window_client_to_desktop";
    int32_t ox = 0, oy = 0;
    float coord_scale = 1.0f;
    double vx, vy, rx, ry;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL && (out_desktop_x != NULL || out_desktop_y != NULL));
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (!isfinite(local_x_dip) || !isfinite(local_y_dip)) {
        return lnv_platform_fail_(window->platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: local DIP coordinates must be finite", fn);
    }
    if (window->platform->be->window_coord_frame == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    r = window->platform->be->window_coord_frame(window->platform, window, &ox, &oy, &coord_scale);
    if (r != LNV_OK) return r;
    if (!isfinite(coord_scale) || !(coord_scale > 0.0f)) {
        return lnv_platform_fail_(window->platform, LNV_ERR_IO, "%s: backend reported invalid coord_scale", fn);
    }
    vx = (double)ox + (double)local_x_dip * (double)coord_scale;
    vy = (double)oy + (double)local_y_dip * (double)coord_scale;
    /* Symmetric round half away from zero (RFC-0026 §2.2). */
    rx = (vx >= 0.0) ? floor(vx + 0.5) : ceil(vx - 0.5);
    ry = (vy >= 0.0) ? floor(vy + 0.5) : ceil(vy - 0.5);
    if (!isfinite(rx) || !isfinite(ry) ||
        rx < (double)INT32_MIN || rx > (double)INT32_MAX ||
        ry < (double)INT32_MIN || ry > (double)INT32_MAX) {
        return lnv_platform_fail_(window->platform, LNV_ERR_OVERFLOW,
                                  "%s: desktop coordinate exceeds int32 range", fn);
    }
    if (out_desktop_x != NULL) *out_desktop_x = (int32_t)rx;
    if (out_desktop_y != NULL) *out_desktop_y = (int32_t)ry;
    return LNV_OK;
}

LnvResult lnv_platform_window_desktop_to_client(const LnvPlatformWindow *window,
                                                int32_t desktop_x, int32_t desktop_y,
                                                float *out_local_x_dip, float *out_local_y_dip)
{
    static const char fn[] = "lnv_platform_window_desktop_to_client";
    int32_t ox = 0, oy = 0;
    float coord_scale = 1.0f;
    float lx, ly;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL && (out_local_x_dip != NULL || out_local_y_dip != NULL));
    r = lnv_platform_enter_(window->platform, fn);
    if (r != LNV_OK) return r;
    r = lnv_platform_check_window_live_(window, fn);
    if (r != LNV_OK) return r;
    if (window->platform->be->window_coord_frame == NULL) {
        return lnv_platform_fail_(window->platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, window->platform->be->name);
    }
    r = window->platform->be->window_coord_frame(window->platform, window, &ox, &oy, &coord_scale);
    if (r != LNV_OK) return r;
    if (!isfinite(coord_scale) || !(coord_scale > 0.0f)) {
        return lnv_platform_fail_(window->platform, LNV_ERR_IO, "%s: backend reported invalid coord_scale", fn);
    }
    lx = (float)(((double)desktop_x - (double)ox) / (double)coord_scale);
    ly = (float)(((double)desktop_y - (double)oy) / (double)coord_scale);
    if (out_local_x_dip != NULL) *out_local_x_dip = lx;
    if (out_local_y_dip != NULL) *out_local_y_dip = ly;
    return LNV_OK;
}

bool lnv_platform_window_get_borders_dip_(const LnvPlatformWindow *window,
                                          float *out_top_dip, float *out_left_dip,
                                          float *out_bottom_dip, float *out_right_dip)
{
    float t = 0.0f, l = 0.0f, b = 0.0f, r = 0.0f;
    if (window == NULL || window->platform == NULL || window->native_lost || window->deferred_destroy) {
        return false;
    }
    if ((window->flags & LNV_PLATFORM_WINDOW_BORDERLESS) != 0u) {
        if (out_top_dip != NULL) *out_top_dip = 0.0f;
        if (out_left_dip != NULL) *out_left_dip = 0.0f;
        if (out_bottom_dip != NULL) *out_bottom_dip = 0.0f;
        if (out_right_dip != NULL) *out_right_dip = 0.0f;
        return true;
    }
    if (window->platform->be == NULL || window->platform->be->window_get_borders_dip == NULL) {
        return false;
    }
    if (!window->platform->be->window_get_borders_dip(window->platform, window, &t, &l, &b, &r)) {
        return false;
    }
    if (out_top_dip != NULL) *out_top_dip = t;
    if (out_left_dip != NULL) *out_left_dip = l;
    if (out_bottom_dip != NULL) *out_bottom_dip = b;
    if (out_right_dip != NULL) *out_right_dip = r;
    return true;
}

/* ==== Clipboard, dialogs, displays, theme ======================================================= */

LnvResult lnv_platform_clipboard_set_text(LnvPlatform *platform, const char *utf8)
{
    static const char fn[] = "lnv_platform_clipboard_set_text";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && utf8 != NULL);
    r = lnv_platform_clip_enter_(platform, fn);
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
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->be->clipboard_get_text == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn, platform->be->name);
    }
    return platform->be->clipboard_get_text(platform, out);
}

static char lnv_mime_ascii_lower_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : (char)c;
}

LNV_STATIC_ASSERT(LNV_CLIPBOARD_MAX_MIME_LEN == LNV_TRANSFER_MAX_TYPE_LEN,
                  "clipboard and transfer MIME length limits must match");

bool lnv_platform_mime_canonicalize_(const char *mime, char out[LNV_CLIPBOARD_MAX_MIME_LEN + 1u], size_t *out_len)
{
    return lnv_transfer_mime_canonicalize_(mime, out, out_len);
}

static bool lnv_mime_ascii_ieq_(const char *s, size_t len, const char *lower_lit)
{
    size_t i;
    for (i = 0u; lower_lit[i] != '\0'; ++i) {
        if (i >= len) return false;
        if (lnv_mime_ascii_lower_((unsigned char)s[i]) != lower_lit[i]) return false;
    }
    return i == len;
}

/* True for canonical `text/plain` or `text/plain;...` without a non-UTF-8 charset parameter
 * (RFC-0026 §3.1 / §3.3 erratum, KI-404). */
bool lnv_platform_mime_is_plain_utf8_(const char *canon)
{
    const char *p;
    bool has_charset = false;
    bool charset_utf8 = false;
    if (canon == NULL) return false;
    if (strcmp(canon, "text/plain") == 0) return true;
    if (strncmp(canon, "text/plain;", 11u) != 0) return false;
    p = canon + 11u;
    while (*p != '\0') {
        const char *k_start = p;
        const char *eq = strchr(k_start, '=');
        const char *v_start;
        const char *semi;
        size_t k_len, v_len;
        if (eq == NULL) return false;
        k_len = (size_t)(eq - k_start);
        v_start = eq + 1;
        semi = strchr(v_start, ';');
        v_len = (semi != NULL) ? (size_t)(semi - v_start) : strlen(v_start);
        if (k_len == 7u && memcmp(k_start, "charset", 7u) == 0) {
            has_charset = true;
            charset_utf8 = lnv_mime_ascii_ieq_(v_start, v_len, "utf-8");
            if (!charset_utf8) return false;
        }
        p = (semi != NULL) ? (semi + 1) : (v_start + v_len);
    }
    return !has_charset || charset_utf8;
}

void *lnv_platform_clip_alloc_(LnvPlatform *p, size_t size, size_t align)
{
    void *mem;
    LnvClipAllocRec_ rec;
    if (p == NULL || size == 0u) return NULL;
    mem = lnv_alloc(p->allocator, size, align);
    if (mem == NULL) return NULL;
    rec.ptr = mem;
    rec.size = size;
    rec.align = align;
    if (lnv_vec_push(&p->clip_allocs, &rec) != LNV_OK) {
        lnv_free(p->allocator, mem, size, align);
        return NULL;
    }
    return mem;
}

LnvResult lnv_platform_clip_track_(LnvPlatform *p, void *ptr, size_t size, size_t align)
{
    LnvClipAllocRec_ rec;
    if (p == NULL || ptr == NULL || size == 0u) return LNV_ERR_INVALID_ARGUMENT;
    rec.ptr = ptr;
    rec.size = size;
    rec.align = align;
    return lnv_vec_push(&p->clip_allocs, &rec);
}

void lnv_platform_clip_list_init_(LnvClipListBuilder_ *b, LnvStrBuf *out)
{
    b->out = out;
    b->orig_len = out->len;
    b->appended_bytes = 0u;
    b->count = 0u;
}

LnvResult lnv_platform_clip_list_add_(LnvClipListBuilder_ *b, const char *mime)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    size_t canon_len = 0u, need = 0u, next_bytes = 0u, pos;
    LnvResult r;
    if (b->count >= LNV_CLIPBOARD_MAX_LIST_FORMATS) return LNV_OK;
    if (!lnv_platform_mime_canonicalize_(mime, canon, &canon_len)) return LNV_OK;
    if (lnv_add_overflow_size(canon_len, 1u, &need) ||
        lnv_add_overflow_size(b->appended_bytes, need, &next_bytes) ||
        next_bytes > (size_t)LNV_CLIPBOARD_MAX_LIST_BYTES) {
        return LNV_OK;
    }
    /* Canonical deduplication against entries already appended during this call. */
    pos = b->orig_len;
    while (pos < b->out->len) {
        const char *existing = b->out->data + pos;
        size_t avail = b->out->len - pos;
        size_t elen = 0u;
        while (elen < avail && existing[elen] != '\0') ++elen;
        if (elen == canon_len && memcmp(existing, canon, canon_len) == 0) return LNV_OK;
        pos += elen + (elen < avail ? 1u : 0u);
    }
    r = lnv_strbuf_append(b->out, lnv_str_make(canon, need));
    if (r != LNV_OK) {
        b->out->len = b->orig_len;
        if (b->out->data != NULL) b->out->data[b->orig_len] = '\0';
        return r;
    }
    b->appended_bytes = next_bytes;
    b->count += 1u;
    return LNV_OK;
}

LnvResult lnv_platform_clipboard_set_data(LnvPlatform *platform, const LnvClipboardItem *items, uint32_t count)
{
    static const char fn[] = "lnv_platform_clipboard_set_data";
    uint32_t i, j;
    size_t total_bytes = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && items != NULL && count != 0u);
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (count > LNV_CLIPBOARD_MAX_MIME_TYPES) {
        return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED, "%s: %u formats exceeds limit %u", fn,
                                  (unsigned)count, (unsigned)LNV_CLIPBOARD_MAX_MIME_TYPES);
    }
    /* Pass 1: validate pointers, MIME syntax, and canonical uniqueness.
     * Treat text/plain and text/plain;charset=utf-8 as one equivalence class (35#6):
     * byte-identical payloads merge into one entry; differing payloads return INVALID_ARGUMENT. */
    {
        LnvClipboardItem merged[LNV_CLIPBOARD_MAX_MIME_TYPES];
        uint32_t merged_count = 0u;
        int32_t plain_idx = -1;
        for (i = 0u; i < count; ++i) {
            char ci[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            size_t li = 0u;
            bool is_plain;
            if (items[i].mime_type == NULL) {
                return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: items[%u].mime_type is NULL", fn,
                                          (unsigned)i);
            }
            if (items[i].size > 0u && items[i].data == NULL) {
                return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                          "%s: items[%u].data is NULL with size %zu", fn, (unsigned)i, items[i].size);
            }
            if (!lnv_platform_mime_canonicalize_(items[i].mime_type, ci, &li)) {
                return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: items[%u] has invalid MIME type", fn,
                                          (unsigned)i);
            }
            is_plain = lnv_platform_mime_is_plain_utf8_(ci);
            for (j = 0u; j < i; ++j) {
                char cj[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
                size_t lj = 0u;
                (void)lnv_platform_mime_canonicalize_(items[j].mime_type, cj, &lj);
                if (li == lj && memcmp(ci, cj, li) == 0) {
                    return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: duplicate MIME type '%s' at indices %u and %u", fn, ci, (unsigned)j,
                                              (unsigned)i);
                }
            }
            if (is_plain && plain_idx >= 0) {
                const LnvClipboardItem *prev = &merged[plain_idx];
                if (prev->size != items[i].size ||
                    (items[i].size > 0u && memcmp(prev->data, items[i].data, items[i].size) != 0)) {
                    return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: conflicting payloads for plain-text MIME alias '%s'", fn, ci);
                }
                if (strcmp(ci, "text/plain;charset=utf-8") == 0) {
                    merged[plain_idx].mime_type = items[i].mime_type;
                }
                continue;
            }
            if (is_plain) plain_idx = (int32_t)merged_count;
            merged[merged_count++] = items[i];
        }
        /* Pass 2: validate aggregate overflow first, then per-item and aggregate byte limits. */
        for (i = 0u; i < merged_count; ++i) {
            size_t next_total = 0u;
            if (lnv_add_overflow_size(total_bytes, merged[i].size, &next_total)) {
                return lnv_platform_fail_(platform, LNV_ERR_OVERFLOW, "%s: aggregate clipboard size overflow", fn);
            }
            total_bytes = next_total;
        }
        if (total_bytes > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
            return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                      "%s: clipboard payload exceeds %u bytes", fn, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
        }
        /* Pass 3: text/plain (with or without charset=utf-8) must be valid NUL-free UTF-8 before
         * touching any backend (RFC-0026 §3.1 / §3.3 erratum, KI-404). Other MIME types allow raw bytes. */
        for (i = 0u; i < merged_count; ++i) {
            char ci[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            if (merged[i].size == 0u) continue;
            (void)lnv_platform_mime_canonicalize_(merged[i].mime_type, ci, NULL);
            if (lnv_platform_mime_is_plain_utf8_(ci)) {
                if (memchr(merged[i].data, '\0', merged[i].size) != NULL ||
                    !lnv_utf8_validate((const char *)merged[i].data, merged[i].size, NULL)) {
                    return lnv_platform_fail_(platform, LNV_ERR_INVALID_DATA,
                                              "%s: items[%u] ('%s') contains NUL or invalid UTF-8",
                                              fn, (unsigned)i, ci);
                }
            }
        }
        if (platform->be->clipboard_set_data == NULL) {
            return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn,
                                      platform->be->name);
        }
#if defined(LNV_CLIP_HAS_CONV_)
        platform->clip_conv = lnv_clip_conv_();
#endif
        return platform->be->clipboard_set_data(platform, merged, merged_count);
    }
}

LnvResult lnv_platform_clipboard_get_data(LnvPlatform *platform, const char *mime_type,
                                          uint8_t **out_data, size_t *out_size)
{
    static const char fn[] = "lnv_platform_clipboard_get_data";
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvResult r;
    if (out_data != NULL) *out_data = NULL;
    if (out_size != NULL) *out_size = 0u;
    LNV_VERIFY_ARG(platform != NULL && mime_type != NULL && out_data != NULL && out_size != NULL);
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: invalid MIME type", fn);
    }
    if (platform->be->clipboard_get_data == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn,
                                  platform->be->name);
    }
#if defined(_WIN32)
    platform->clip_conv = lnv_clip_conv_();
#endif
    r = platform->be->clipboard_get_data(platform, mime_type, out_data, out_size);
    if (r != LNV_OK) {
        *out_data = NULL;
        *out_size = 0u;
    }
    return r;
}

void lnv_platform_clipboard_free(LnvPlatform *platform, void *ptr)
{
    size_t i;
    LnvClipAllocRec_ *recs;
    if (platform == NULL || ptr == NULL) return;
    if (lnv_platform_enter_(platform, "lnv_platform_clipboard_free") != LNV_OK) return;
    recs = (LnvClipAllocRec_ *)platform->clip_allocs.data;
    for (i = platform->clip_allocs.count; i > 0u; --i) {
        size_t idx = i - 1u;
        if (recs[idx].ptr == ptr) {
            LnvClipAllocRec_ rec = recs[idx];
            size_t last = platform->clip_allocs.count - 1u;
            if (idx != last) recs[idx] = recs[last];
            platform->clip_allocs.count = last;
            lnv_free(platform->allocator, rec.ptr, rec.size, rec.align);
            return;
        }
    }
    LNV_LOG_ERRORF(platform->ctx, "platform",
                   "lnv_platform_clipboard_free: pointer %p is not an active clipboard allocation of this platform",
                   ptr);
}

bool lnv_platform_clipboard_has_format(LnvPlatform *platform, const char *mime_type)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    if (platform == NULL || mime_type == NULL) return false;
    if (lnv_platform_clip_enter_(platform, "lnv_platform_clipboard_has_format") != LNV_OK) return false;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return false;
    if (platform->be->clipboard_has_format == NULL) return false;
    return platform->be->clipboard_has_format(platform, mime_type);
}

LnvResult lnv_platform_clipboard_list_formats(LnvPlatform *platform, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    static const char fn[] = "lnv_platform_clipboard_list_formats";
    size_t orig_len;
    uint32_t count = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out_nul_separated != NULL);
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->be->clipboard_list_formats == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn,
                                  platform->be->name);
    }
    orig_len = out_nul_separated->len;
    r = platform->be->clipboard_list_formats(platform, out_nul_separated, &count);
    if (r != LNV_OK) {
        out_nul_separated->len = orig_len;
        if (out_nul_separated->data != NULL) out_nul_separated->data[orig_len] = '\0';
        return r;
    }
    if (out_count != NULL) *out_count = count;
    return LNV_OK;
}

LnvResult lnv_platform_clipboard_clear(LnvPlatform *platform)
{
    static const char fn[] = "lnv_platform_clipboard_clear";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_clip_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->be->clipboard_clear == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn,
                                  platform->be->name);
    }
    return platform->be->clipboard_clear(platform);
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
    if (desc->parent != NULL && desc->parent->deferred_destroy) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION, "%s: parent window %u is being destroyed", fn,
                                  (unsigned)desc->parent->id);
    }
    if (desc->parent != NULL && desc->parent->native_lost) {
        return lnv_platform_fail_(platform, LNV_ERR_IO, "%s: parent window %u lost its native window", fn,
                                  (unsigned)desc->parent->id);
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

LnvResult lnv_platform_display_info_ex(LnvPlatform *platform, uint32_t index, LnvDisplayInfoEx *out_info)
{
    static const char fn[] = "lnv_platform_display_info_ex";
    LnvDisplayInfoEx full;
    size_t copy_n;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out_info != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (out_info->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: out_info->size %u is too small", fn,
                                  (unsigned)out_info->size);
    }
    if (platform->be->display_info_ex == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend", fn,
                                  platform->be->name);
    }
    if (index >= lnv_platform_display_count(platform)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT, "%s: display %u does not exist", fn,
                                  (unsigned)index);
    }
    full = lnv_display_info_ex_default();
    r = platform->be->display_info_ex(platform, index, &full);
    if (r != LNV_OK) return r;
    copy_n = (size_t)out_info->size < sizeof(full) ? (size_t)out_info->size : sizeof(full);
    full.size = (uint32_t)copy_n;
    memcpy(out_info, &full, copy_n);
    return LNV_OK;
}

LnvSystemTheme lnv_platform_system_theme(LnvPlatform *platform)
{
    LNV_VERIFY_ARG_RET(platform != NULL, LNV_THEME_UNKNOWN);
    if (lnv_platform_enter_(platform, "lnv_platform_system_theme") != LNV_OK || platform->be->system_theme == NULL) {
        return LNV_THEME_UNKNOWN;
    }
    return platform->be->system_theme(platform);
}

LnvResult lnv_platform_system_prefs(LnvPlatform *platform, LnvSystemPrefs *out_prefs)
{
    static const char fn[] = "lnv_platform_system_prefs";
    LnvSystemPrefs full;
    uint32_t req_size;
    uint32_t copy_n;
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL && out_prefs != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    req_size = out_prefs->size;
    if (req_size < (uint32_t)sizeof(uint32_t)) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: out_prefs->size %u is too small", fn, (unsigned)req_size);
    }
    if (platform->host_cb_depth > 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                  "%s: called re-entrantly from host callback", fn);
    }
    if (platform->be->system_prefs == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    full = lnv_system_prefs_default();
    r = platform->be->system_prefs(platform, &full);
    if (r != LNV_OK) return r;
    copy_n = req_size < (uint32_t)sizeof(full) ? req_size : (uint32_t)sizeof(full);
    full.size = copy_n;
    memcpy(out_prefs, &full, copy_n);
    return LNV_OK;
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

/* ==== Preferred Locales & Default Text Direction (RFC-0026 §6.1) ============================== */

LnvResult lnv_platform_preferred_locales(LnvPlatform *platform,
                                         LnvStrBuf *out_nul_separated,
                                         uint32_t *out_count)
{
    static const char fn[] = "lnv_platform_preferred_locales";
    LnvStrBuf tmp;
    size_t appended;
    uint32_t count = 0u;
    LnvResult r;
    if (out_count != NULL) *out_count = 0u;
    LNV_VERIFY_ARG(platform != NULL && out_nul_separated != NULL);
    r = lnv_platform_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (platform->host_cb_depth > 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION,
                                  "%s: called re-entrantly from host callback", fn);
    }
    if (platform->be->preferred_locales == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED,
                                  "%s: not supported by the %s backend", fn, platform->be->name);
    }
    /* Pass a scratch buffer seeded with existing length so a buggy host callback cannot corrupt
     * the caller's LnvStrBuf (41#20) while preserving shrink detection (`tmp.len < orig_len`). */
    lnv_strbuf_init(&tmp, platform->allocator);
    if (out_nul_separated->len > 0u) {
        if (out_nul_separated->data == NULL ||
            lnv_strbuf_append(&tmp, lnv_str_make(out_nul_separated->data, out_nul_separated->len)) != LNV_OK) {
            lnv_strbuf_destroy(&tmp);
            return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
    }
    r = platform->be->preferred_locales(platform, &tmp, &count);
    if (r != LNV_OK) {
        lnv_strbuf_destroy(&tmp);
        return r;
    }
    if (tmp.len > tmp.capacity || (tmp.len > 0u && tmp.data == NULL)) {
        lnv_strbuf_destroy(&tmp);
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_DATA, "%s: backend corrupted output buffer", fn);
    }
    if (tmp.len < out_nul_separated->len) {
        lnv_strbuf_destroy(&tmp);
        return lnv_platform_fail_(platform, LNV_ERR_IO, "%s: backend shrank output buffer", fn);
    }
    appended = tmp.len - out_nul_separated->len;
    if (appended > (size_t)LNV_LOCALE_MAX_BYTES) {
        lnv_strbuf_destroy(&tmp);
        return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                  "%s: locale list (%zu bytes) exceeds %u byte limit", fn, appended,
                                  (unsigned)LNV_LOCALE_MAX_BYTES);
    }
    if (appended > 0u) {
        const char *base = tmp.data + out_nul_separated->len;
        size_t pos = 0u;
        uint32_t actual = 0u;
        if (base[appended - 1u] != '\0') {
            lnv_strbuf_destroy(&tmp);
            return lnv_platform_fail_(platform, LNV_ERR_INVALID_DATA,
                                      "%s: locale list is not NUL-terminated", fn);
        }
        while (pos < appended) {
            size_t tag_start = pos;
            while (pos < appended && base[pos] != '\0') pos++;
            if (pos == tag_start || (pos - tag_start) >= (size_t)LNV_LOCALE_TAG_MAX_LEN) {
                lnv_strbuf_destroy(&tmp);
                return lnv_platform_fail_(platform, LNV_ERR_INVALID_DATA,
                                          "%s: locale list contains empty or oversized tag", fn);
            }
            actual++;
            if (actual > LNV_LOCALE_MAX_TAGS) {
                lnv_strbuf_destroy(&tmp);
                return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                          "%s: locale list exceeds %u tag limit", fn,
                                          (unsigned)LNV_LOCALE_MAX_TAGS);
            }
            pos++;
        }
        count = actual;
        if (lnv_strbuf_append(out_nul_separated, lnv_str_make(base, appended)) != LNV_OK) {
            lnv_strbuf_destroy(&tmp);
            return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
    } else {
        count = 0u;
    }
    lnv_strbuf_destroy(&tmp);
    if (out_count != NULL) *out_count = count;
    return LNV_OK;
}

LnvLocaleTextDirection lnv_platform_default_text_direction(LnvPlatform *platform)
{
    LnvStrBuf sb;
    uint32_t count = 0u;
    LnvLocaleTextDirection dir = LNV_LOCALE_DIRECTION_LTR;
    if (platform == NULL) return LNV_LOCALE_DIRECTION_LTR;
    if (lnv_platform_enter_(platform, "lnv_platform_default_text_direction") != LNV_OK) {
        return LNV_LOCALE_DIRECTION_LTR;
    }
    lnv_strbuf_init(&sb, platform->allocator);
    if (lnv_platform_preferred_locales(platform, &sb, &count) == LNV_OK &&
        count > 0u && sb.len > 0u && sb.data != NULL) {
        dir = lnv_locale_text_direction(sb.data);
    }
    lnv_strbuf_destroy(&sb);
    return dir;
}
