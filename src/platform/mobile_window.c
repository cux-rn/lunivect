/*
 * The one window of a phone or tablet: see mobile_window.h (T7-IOS-01, RFC-0025 §3.2, §4).
 * SPDX-License-Identifier: MIT
 */
#include "mobile_window.h"
#include "mobile_input.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static float lnv_mobile_scale_(const LnvMobileShell_ *s)
{
    return s->scale > 0.0f ? s->scale : 1.0f;
}

static LnvResult lnv_mobile_send_(LnvPlatform *p, uint32_t window_id, LnvEventType type, int64_t ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.window_id = window_id;
    ev.timestamp_ns = ns;
    ev.type = type;
    return lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

/* ---- Size and surface ------------------------------------------------------------------------- */

void lnv_mobile_set_metrics_(LnvMobileShell_ *s, int32_t pixel_w, int32_t pixel_h, float scale)
{
    if (scale > 0.0f && isfinite(scale)) s->scale = scale;
    if (pixel_w > 0 && pixel_h > 0) {
        s->pixel_w = pixel_w;
        s->pixel_h = pixel_h;
    }
    if (s->window != NULL) {
        const float by = lnv_mobile_scale_(s);
        s->window->scale = by;
        s->window->pixel_width = s->pixel_w;
        s->window->pixel_height = s->pixel_h;
        s->window->width = (int32_t)((float)s->pixel_w / by + 0.5f);
        s->window->height = (int32_t)((float)s->pixel_h / by + 0.5f);
    }
}

LnvResult lnv_mobile_can_open_(const LnvPlatform *p, const LnvMobileShell_ *s, const LnvPlatformWindowDesc *desc)
{
    if (desc != NULL && (desc->flags & (LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_NO_ACTIVATE)) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: TRANSPARENT and NO_ACTIVATE are unsupported on %s", s->os);
    }
    /* RFC-0025 §4.1: one native window; the fields that are for a desktop do not matter to it. */
    if (s->window != NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_create: %s supports only one native window", s->os);
    }
    return LNV_OK;
}

void lnv_mobile_attach_(LnvPlatform *p, LnvMobileShell_ *s, LnvPlatformWindow *window, int64_t ns)
{
    s->window = window;
    s->insets_sent = false;
    s->told_focused = false;
    lnv_mobile_set_metrics_(s, s->pixel_w, s->pixel_h, s->scale);
    if (s->focused) lnv_mobile_focus_(p, s, true, ns);
}

void lnv_mobile_detach_(LnvMobileShell_ *s)
{
    s->window = NULL;
    s->owes_surface_destroyed = false;
    s->told_surface = false;
}

static void lnv_mobile_send_size_(LnvPlatform *p, const LnvMobileShell_ *s, LnvEventType type, int64_t ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.window_id = s->window->id;
    ev.timestamp_ns = ns;
    ev.type = type;
    ev.u.window.width = s->window->width;
    ev.u.window.height = s->window->height;
    ev.u.window.pixel_width = s->window->pixel_width;
    ev.u.window.pixel_height = s->window->pixel_height;
    ev.u.window.scale = s->window->scale;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

void lnv_mobile_surface_created_(LnvPlatform *p, LnvMobileShell_ *s, const LnvNativeSurface *surface, int64_t ns)
{
    if (s->window == NULL) return;
    if (surface != NULL) s->window->surface = *surface;
    (void)lnv_mobile_send_(p, s->window->id, LNV_EVENT_SURFACE_CREATED, ns);
    lnv_mobile_send_size_(p, s, LNV_EVENT_WINDOW_RESIZED, ns);
}

void lnv_mobile_resized_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns)
{
    if (s->window != NULL) lnv_mobile_send_size_(p, s, LNV_EVENT_WINDOW_RESIZED, ns);
}

void lnv_mobile_configured_(LnvPlatform *p, LnvMobileShell_ *s, int32_t pixel_w, int32_t pixel_h, float scale, int64_t ns)
{
    const bool scale_changed = scale > 0.0f && isfinite(scale) && fabsf(scale - s->scale) > 0.001f;
    const bool size_changed = pixel_w > 0 && pixel_h > 0 && (pixel_w != s->pixel_w || pixel_h != s->pixel_h);
    if (!scale_changed && !size_changed) return;
    lnv_mobile_set_metrics_(s, size_changed ? pixel_w : 0, size_changed ? pixel_h : 0, scale_changed ? scale : 0.0f);
    if (s->window == NULL) return;
    if (scale_changed) lnv_mobile_send_size_(p, s, LNV_EVENT_WINDOW_SCALE_CHANGED, ns);
    if (size_changed) lnv_mobile_send_size_(p, s, LNV_EVENT_WINDOW_RESIZED, ns);
}

void lnv_mobile_exposed_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns)
{
    if (s->window != NULL) (void)lnv_mobile_send_(p, s->window->id, LNV_EVENT_WINDOW_EXPOSED, ns);
}

bool lnv_mobile_surface_destroyed_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns)
{
    if (s->window == NULL) return false;
    memset(&s->window->surface, 0, sizeof(s->window->surface));
    s->owes_surface_destroyed = false;
    if (lnv_mobile_send_(p, s->window->id, LNV_EVENT_SURFACE_DESTROYED, ns) == LNV_OK) {
        s->told_surface = false;
        return true;
    }
    s->owes_surface_destroyed = true;
    s->owed_surface_window = s->window->id;
    s->owed_surface_ns = ns;
    if (!s->told_surface) {
        s->told_surface = true;
        LNV_LOG_ERRORF(p->ctx, "platform", "%s: no memory to say that the surface is gone; trying again", s->os);
    }
    return true;
}

/* ---- Focus, background, memory ---------------------------------------------------------------- */

void lnv_mobile_focus_(LnvPlatform *p, LnvMobileShell_ *s, bool focused, int64_t ns)
{
    s->focused = focused;
    if (s->window == NULL || s->told_focused == focused) return;
    s->told_focused = focused;
    (void)lnv_mobile_send_(p, s->window->id, focused ? LNV_EVENT_WINDOW_FOCUS_GAINED : LNV_EVENT_WINDOW_FOCUS_LOST, ns);
}

/* Both, in this order. False: at least one is still owed. */
static bool lnv_mobile_pay_background_(LnvPlatform *p, LnvMobileShell_ *s)
{
    if (s->owes_will_background) {
        if (lnv_mobile_send_(p, 0u, LNV_EVENT_WILL_ENTER_BACKGROUND, s->owed_background_ns) != LNV_OK) return false;
        s->owes_will_background = false;
    }
    if (s->owes_did_background) {
        if (lnv_mobile_send_(p, 0u, LNV_EVENT_DID_ENTER_BACKGROUND, s->owed_background_ns) != LNV_OK) return false;
        s->owes_did_background = false;
    }
    s->told_background = false;
    return true;
}

void lnv_mobile_background_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns)
{
    s->backgrounded = true;
    s->owes_will_background = s->owes_did_background = true;
    s->owed_background_ns = ns;
    if (!lnv_mobile_pay_background_(p, s) && !s->told_background) {
        s->told_background = true;
        LNV_LOG_ERRORF(p->ctx, "platform", "%s: no memory to say that the application goes to the background; trying again", s->os);
    }
}

static void lnv_mobile_tell_theme_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns)
{
    if (s->theme != s->told_theme && lnv_mobile_send_(p, 0u, LNV_EVENT_THEME_CHANGED, ns) == LNV_OK) s->told_theme = s->theme;
}

void lnv_mobile_theme_(LnvPlatform *p, LnvMobileShell_ *s, LnvSystemTheme theme, int64_t ns)
{
    s->theme = theme;
    if (!s->theme_known) s->told_theme = theme;
    s->theme_known = true;
    if (!s->backgrounded) lnv_mobile_tell_theme_(p, s, ns);
}

void lnv_mobile_foreground_soon_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns)
{
    if (!s->backgrounded) return;
    (void)lnv_mobile_send_(p, 0u, LNV_EVENT_WILL_ENTER_FOREGROUND, ns);
    lnv_mobile_tell_theme_(p, s, ns);
}

void lnv_mobile_foreground_(LnvPlatform *p, LnvMobileShell_ *s, int64_t ns)
{
    if (!s->backgrounded) return;
    s->backgrounded = false;
    (void)lnv_mobile_send_(p, 0u, LNV_EVENT_DID_ENTER_FOREGROUND, ns);
    lnv_mobile_tell_theme_(p, s, ns);
}

void lnv_mobile_low_memory_(LnvPlatform *p, LnvMemoryPressureLevel level, int64_t ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = ns;
    ev.type = LNV_EVENT_LOW_MEMORY;
    ev.u.low_memory.level = level;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

void lnv_mobile_terminating_(LnvPlatform *p, int64_t ns)
{
    (void)lnv_mobile_send_(p, 0u, LNV_EVENT_TERMINATING, ns);
}

void lnv_mobile_retry_(LnvPlatform *p, LnvMobileShell_ *s)
{
    if (s->owes_surface_destroyed &&
        lnv_mobile_send_(p, s->owed_surface_window, LNV_EVENT_SURFACE_DESTROYED, s->owed_surface_ns) == LNV_OK) {
        s->owes_surface_destroyed = false;
        s->told_surface = false;
    }
    if (s->owes_will_background || s->owes_did_background) (void)lnv_mobile_pay_background_(p, s);
}

bool lnv_mobile_owes_(const LnvMobileShell_ *s)
{
    return s->owes_surface_destroyed || s->owes_will_background || s->owes_did_background;
}

/* ---- Insets ----------------------------------------------------------------------------------- */

static float lnv_mobile_to_dip_(float v, float units_per_dip)
{
    if (!(v > 0.0f)) return 0.0f;
    v /= (units_per_dip > 0.0f ? units_per_dip : 1.0f);
    return isfinite(v) ? v : 0.0f;
}

static float lnv_mobile_wider_(const LnvMobileEdges_ *e, uint32_t side, float units_per_dip)
{
    const float a = lnv_mobile_to_dip_(e->bars[side], units_per_dip), b = lnv_mobile_to_dip_(e->cutout[side], units_per_dip);
    return a > b ? a : b;
}

LnvWindowInsets lnv_mobile_insets_of_(const LnvMobileEdges_ *e, float units_per_dip)
{
    LnvWindowInsets in = lnv_window_insets_default();
    in.safe_left = lnv_mobile_wider_(e, 0u, units_per_dip);
    in.safe_top = lnv_mobile_wider_(e, 1u, units_per_dip);
    in.safe_right = lnv_mobile_wider_(e, 2u, units_per_dip);
    in.safe_bottom = lnv_mobile_wider_(e, 3u, units_per_dip);
    in.ime_left = lnv_mobile_to_dip_(e->keyboard[0], units_per_dip);
    in.ime_top = lnv_mobile_to_dip_(e->keyboard[1], units_per_dip);
    in.ime_right = lnv_mobile_to_dip_(e->keyboard[2], units_per_dip);
    in.ime_bottom = lnv_mobile_to_dip_(e->keyboard[3], units_per_dip);
    in.gesture_left = lnv_mobile_to_dip_(e->gestures[0], units_per_dip);
    in.gesture_right = lnv_mobile_to_dip_(e->gestures[2], units_per_dip);
    in.gesture_bottom = lnv_mobile_to_dip_(e->gestures[3], units_per_dip);
    in.ime_visible = e->keyboard_visible || in.ime_left > 0.0f || in.ime_top > 0.0f || in.ime_right > 0.0f || in.ime_bottom > 0.0f;
    return in;
}

void lnv_mobile_insets_(LnvPlatform *p, LnvMobileShell_ *s, const LnvWindowInsets *insets, bool first, int64_t ns)
{
    bool changed;
    if (s->window == NULL) return;
    changed = memcmp(&s->window->insets, insets, sizeof(*insets)) != 0;
    s->window->insets = *insets;
    if (!changed && (!first || s->insets_sent)) return;
    s->insets_sent = true;
    (void)lnv_mobile_send_(p, s->window->id, LNV_EVENT_INSETS_CHANGED, ns);
}

/* ---- The display ------------------------------------------------------------------------------ */

void lnv_mobile_display_(const LnvMobileShell_ *s, const char *name, float refresh_rate, LnvDisplayInfo *out)
{
    const float by = lnv_mobile_scale_(s), w = (float)s->pixel_w / by, h = (float)s->pixel_h / by;
    out->id = 1u;
    (void)snprintf(out->name, sizeof(out->name), "%s", name);
    out->bounds = lnv_rect(0.0f, 0.0f, w, h);
    out->usable_bounds = out->bounds;
    if (s->window != NULL) {
        const LnvWindowInsets *in = &s->window->insets;
        const float uw = w - in->safe_left - in->safe_right, uh = h - in->safe_top - in->safe_bottom;
        out->usable_bounds = lnv_rect(in->safe_left, in->safe_top, uw > 0.0f ? uw : 0.0f, uh > 0.0f ? uh : 0.0f);
    }
    out->content_scale = by;
    out->refresh_rate = refresh_rate;
}

void lnv_mobile_display_ex_(const LnvMobileShell_ *s, float refresh_rate, LnvDisplayInfoEx *out)
{
    const float by = lnv_mobile_scale_(s);
    LnvDisplayInfo in;
    memset(&in, 0, sizeof(in));
    lnv_mobile_display_(s, "", refresh_rate, &in);
    out->id = 1u;
    out->desktop_x = 0;
    out->desktop_y = 0;
    out->desktop_w = out->pixel_w = s->pixel_w;
    out->desktop_h = out->pixel_h = s->pixel_h;
    out->usable_x = (int32_t)(in.usable_bounds.x * by + 0.5f);
    out->usable_y = (int32_t)(in.usable_bounds.y * by + 0.5f);
    out->usable_w = (int32_t)(in.usable_bounds.w * by + 0.5f);
    out->usable_h = (int32_t)(in.usable_bounds.h * by + 0.5f);
    out->content_scale = by;
    out->coord_scale = by;
    out->refresh_rate = refresh_rate;
    out->primary = true;
}

/* ---- Fingers ---------------------------------------------------------------------------------- */

void lnv_mobile_pointer_(LnvPlatform *p, LnvMobileShell_ *s, const LnvMobilePointer_ *at)
{
    const LnvPointerButton button = at->button != 0u ? at->button : LNV_BUTTON_LEFT;
    LnvEvent ev;
    if (s->window == NULL || !isfinite(at->x) || !isfinite(at->y)) return;
    memset(&ev, 0, sizeof(ev));
    ev.window_id = s->window->id;
    ev.timestamp_ns = at->ns;
    ev.type = at->type;
    ev.u.pointer.pointer_type = at->pointer_type;
    ev.u.pointer.pointer_id = at->id;
    ev.u.pointer.x = at->x;
    ev.u.pointer.y = at->y;
    ev.u.pointer.pressure = !isfinite(at->pressure) || at->pressure > 1.0f ? 1.0f : at->pressure < 0.0f ? 0.0f : at->pressure;
    ev.u.pointer.mods = at->mods;
    if (at->type == LNV_EVENT_POINTER_DOWN || at->type == LNV_EVENT_POINTER_UP) {
        ev.u.pointer.button = button;
        ev.u.pointer.clicks = at->clicks != 0u ? at->clicks : 1u;
    }
    if (at->type == LNV_EVENT_POINTER_DOWN || (at->type == LNV_EVENT_POINTER_MOVE && !at->in_air)) ev.u.pointer.buttons = LNV_BUTTON_MASK(button);
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

uint64_t lnv_mobile_touch_id_(const LnvMobileTouches_ *t, const void *key)
{
    uint32_t i;
    for (i = 0u; key != NULL && i < LNV_MOBILE_TOUCHES_; ++i) {
        if (t->key[i] == key) return (uint64_t)i + 1u;
    }
    return 0u;
}

uint64_t lnv_mobile_touch_down_(LnvMobileTouches_ *t, const void *key)
{
    uint64_t id = lnv_mobile_touch_id_(t, key);
    uint32_t i;
    if (id != 0u || key == NULL) return id;
    for (i = 0u; i < LNV_MOBILE_TOUCHES_; ++i) {
        if (t->key[i] == NULL) {
            t->key[i] = key;
            return (uint64_t)i + 1u;
        }
    }
    return 0u;
}

void lnv_mobile_touch_up_(LnvMobileTouches_ *t, const void *key)
{
    const uint64_t id = lnv_mobile_touch_id_(t, key);
    if (id != 0u) t->key[id - 1u] = NULL;
}

void lnv_mobile_moves_send_(LnvPlatform *p, LnvMobileShell_ *s, LnvMobileMoves_ *m)
{
    uint32_t i;
    for (i = 0u; i < m->count; ++i) lnv_mobile_pointer_(p, s, &m->at[i]);
    m->count = 0u;
}

void lnv_mobile_move_(LnvPlatform *p, LnvMobileShell_ *s, LnvMobileMoves_ *m, const LnvMobilePointer_ *at)
{
    uint32_t i;
    if (m->count == LNV_MOBILE_MOVES_) lnv_mobile_moves_send_(p, s, m);
    /* After every one that is not later: two at the same time stay as they came. */
    for (i = m->count; i > 0u && m->at[i - 1u].ns > at->ns; --i) m->at[i] = m->at[i - 1u];
    m->at[i] = *at;
    m->count++;
}

/* ---- When to look ------------------------------------------------------------------------------ */

LnvMobilePlan_ lnv_mobile_plan_(LnvMobileLink_ *l, int64_t now_ns, int64_t next_ns)
{
    const int64_t soon = l->period_ns * 3 / 2 > LNV_MOBILE_SOON_NS_ ? l->period_ns * 3 / 2 : LNV_MOBILE_SOON_NS_;
    LnvMobilePlan_ plan;
    plan.run = true;
    plan.wake_ns = INT64_MAX;
    if (next_ns <= now_ns || next_ns - now_ns <= soon) {
        l->idle_since_ns = 0;
        return plan;
    }
    if (l->idle_since_ns == 0) l->idle_since_ns = now_ns;
    if (now_ns - l->idle_since_ns < LNV_MOBILE_LINGER_NS_) return plan;
    plan.run = false;
    plan.wake_ns = next_ns;
    return plan;
}

/* ---- How fast the display is -------------------------------------------------------------------- */

void lnv_mobile_refresh_(LnvPlatform *p, LnvMobilePace_ *pace, float hz, int64_t ns)
{
    const float before = pace->now_hz;
    LnvEvent ev;
    if (!isfinite(hz) || hz < 1.0f || hz > 1000.0f) return;
    if (before > 0.0f && fabsf(hz - before) < before * 0.005f) return;
    pace->now_hz = hz;
    if (before <= 0.0f) return;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_DISPLAYS_CHANGED;
    ev.timestamp_ns = ns;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

bool lnv_mobile_pace_frame_(LnvMobilePace_ *pace, float limit, int64_t now_ns)
{
    const bool moves = pace->frame_ns != 0 && now_ns - pace->frame_ns < (pace->asked_hz > 0.0f ? LNV_MOBILE_PACE_REST_NS_ : LNV_MOBILE_LINGER_NS_);
    float want;
    pace->frame_ns = now_ns;
    if (!moves || pace->best_hz <= 0.0f) return false;
    want = lnv_mobile_rate_(limit, pace->best_hz).best;
    if (want == pace->asked_hz) return false;
    pace->asked_hz = want;
    return true;
}

bool lnv_mobile_pace_rest_(LnvMobilePace_ *pace, int64_t now_ns, int64_t *look_ns)
{
    *look_ns = INT64_MAX;
    if (pace->asked_hz <= 0.0f) return false;
    if (now_ns - pace->frame_ns < LNV_MOBILE_PACE_REST_NS_) {
        *look_ns = pace->frame_ns + LNV_MOBILE_PACE_REST_NS_;
        return false;
    }
    pace->asked_hz = 0.0f;
    pace->frame_ns = 0;
    return true;
}
