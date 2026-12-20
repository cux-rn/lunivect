/*
 * Lunivect UI Pro - Toast host widget (non-intrusive timed notifications, FIFO eviction with
 * non-error priority, hover pause, screen-reader live announcements; T5-UI-05, RFC-0023 §2.3).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_WTO_MAX_VISIBLE_CAP 32u
#define LNV_WTO_MAX_TITLE_BYTES 4096u
#define LNV_WTO_MAX_MSG_BYTES 16384u
#define LNV_WTO_MAX_ACTION_BYTES 1024u
#define LNV_WTO_CARD_W 320.0f
#define LNV_WTO_CARD_H 56.0f
#define LNV_WTO_CARD_GAP 8.0f

typedef struct LnvWtoItem_ {
    uint64_t id;
    LnvToastSeverity severity;
    char *title;
    size_t title_cap;
    char *message;
    size_t message_cap;
    char *action_label;
    size_t action_cap;
    uint32_t duration_ms;
    int64_t remaining_ns;
    int64_t last_tick_ns;
    bool dismissible;
    bool hovered;
} LnvWtoItem_;

typedef struct LnvUiToastState_ {
    LnvWtoItem_ *items;
    uint32_t count;
    uint32_t cap;
    uint64_t next_id;
    LnvUiTextCache_ tc;
} LnvUiToastState_;

static LnvResult lnv_wto_resolve_(const LnvUi *ui, LnvNode node, LnvUiToastState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvUiToastState_ *st;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (n->widget_id != LNV_WIDGET_TOAST) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiToastState_ *)n->widget_state;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

static int32_t lnv_wto_max_visible_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_MAX_VISIBLE);
    int32_t mv = 5;
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_INT32) mv = v.u.i;
    }
    if (mv < 1) mv = 1;
    if (mv > (int32_t)LNV_WTO_MAX_VISIBLE_CAP) mv = (int32_t)LNV_WTO_MAX_VISIBLE_CAP;
    return mv;
}

static void lnv_wto_free_item_(const LnvAllocator *alloc, LnvWtoItem_ *it)
{
    if (it->title != NULL) { lnv_free(alloc, it->title, it->title_cap, 1u); it->title = NULL; }
    if (it->message != NULL) { lnv_free(alloc, it->message, it->message_cap, 1u); it->message = NULL; }
    if (it->action_label != NULL) {
        lnv_free(alloc, it->action_label, it->action_cap, 1u);
        it->action_label = NULL;
    }
}

static char *lnv_wto_dup_str_(const LnvAllocator *alloc, const char *s, size_t *out_cap)
{
    size_t len;
    char *dst;
    if (s == NULL) { *out_cap = 0u; return NULL; }
    len = strlen(s);
    dst = (char *)lnv_alloc(alloc, len + 1u, 1u);
    if (dst == NULL) return NULL;
    memcpy(dst, s, len + 1u);
    *out_cap = len + 1u;
    return dst;
}

static LnvResult lnv_wto_ensure_cap_(LnvUi *ui, LnvUiToastState_ *st)
{
    uint32_t nc;
    size_t bytes = 0u;
    LnvWtoItem_ *arr;
    if (st->count < st->cap) return LNV_OK;
    if (st->cap > UINT32_MAX / 2u) return LNV_ERR_OVERFLOW;
    nc = st->cap > 0u ? st->cap * 2u : 8u;
    if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvWtoItem_), &bytes)) return LNV_ERR_OVERFLOW;
    arr = (LnvWtoItem_ *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvWtoItem_));
    if (arr == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (st->items != NULL) {
        memcpy(arr, st->items, (size_t)st->count * sizeof(LnvWtoItem_));
        lnv_free(ui->alloc, st->items, (size_t)st->cap * sizeof(LnvWtoItem_), LNV_ALIGNOF(LnvWtoItem_));
    }
    st->items = arr;
    st->cap = nc;
    return LNV_OK;
}

static void lnv_wto_remove_at_(LnvUi *ui, LnvNode host, LnvUiToastState_ *st, uint32_t idx, bool emit_close)
{
    if (idx >= st->count) return;
    lnv_wto_free_item_(ui->alloc, &st->items[idx]);
    if (idx + 1u < st->count) {
        memmove(&st->items[idx], &st->items[idx + 1u], (size_t)(st->count - idx - 1u) * sizeof(LnvWtoItem_));
    }
    --st->count;
    if (emit_close) {
        (void)lnv_uiev_dispatch_ext_(ui, host, LNV_UI_EVENT_CLOSE, LNV_ROUTING_DIRECT, NULL);
    }
    lnv_ui_mark_node_dirty_handle_(ui, host, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
}

static void lnv_wto_schedule_next_(LnvUi *ui, LnvNode host, LnvUiToastState_ *st)
{
    int64_t earliest = 0;
    bool has_deadline = false;
    uint32_t i;
    LnvWidgetSelf self;
    for (i = 0u; i < st->count; ++i) {
        const LnvWtoItem_ *it = &st->items[i];
        if (it->duration_ms > 0u && !it->hovered && it->remaining_ns > 0) {
            int64_t dl = lnv_ui_deadline_add_(it->last_tick_ns, it->remaining_ns);
            if (!has_deadline || dl < earliest) {
                earliest = dl;
                has_deadline = true;
            }
        }
    }
    if (has_deadline) {
        self.ui = ui;
        self.node = host;
        self.state = st;
        lnv_widget_request_timer(&self, earliest);
    }
}

static LnvRect lnv_wto_card_rect_(LnvRect bounds, uint32_t idx)
{
    float x = bounds.x + fmaxf(0.0f, bounds.w - LNV_WTO_CARD_W - 12.0f);
    float y = bounds.y + 12.0f + (float)idx * (LNV_WTO_CARD_H + LNV_WTO_CARD_GAP);
    float w = fminf(LNV_WTO_CARD_W, fmaxf(80.0f, bounds.w - 24.0f));
    return lnv_rect(x, y, w, LNV_WTO_CARD_H);
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wto_init_(const LnvWidgetSelf *self)
{
    LnvUiToastState_ *st = (LnvUiToastState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->next_id = 1u;
    return LNV_OK;
}

static void lnv_wto_fini_(const LnvWidgetSelf *self)
{
    LnvUiToastState_ *st = (LnvUiToastState_ *)self->state;
    uint32_t i;
    if (st == NULL) return;
    for (i = 0u; i < st->count; ++i) lnv_wto_free_item_(self->ui->alloc, &st->items[i]);
    if (st->items != NULL) {
        lnv_free(self->ui->alloc, st->items, (size_t)st->cap * sizeof(LnvWtoItem_), LNV_ALIGNOF(LnvWtoItem_));
        st->items = NULL;
    }
    lnv_w_text_cache_fini_(self->ui, &st->tc);
}

static LnvMeasureResult lnv_wto_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiToastState_ *st = (const LnvUiToastState_ *)self->state;
    LnvMeasureResult m;
    float h = 0.0f;
    if (st != NULL && st->count > 0u) {
        h = 24.0f + (float)st->count * LNV_WTO_CARD_H + (float)(st->count - 1u) * LNV_WTO_CARD_GAP;
    }
    m.size.x = fmaxf(c.min_width, fminf(LNV_WTO_CARD_W + 24.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(h, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wto_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiToastState_ *st = (LnvUiToastState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t i;
    bool is_rtl;
    if (st == NULL || n == NULL || st->count == 0u) return;
    is_rtl = (n->layout_cache.direction == 2u);

    for (i = 0u; i < st->count; ++i) {
        const LnvWtoItem_ *it = &st->items[i];
        LnvRect cr = lnv_wto_card_rect_(bounds, i);
        LnvColor8 bg = lnv_w_theme_color_(self->ui, n, "color.surface.dialog",
                                          lnv_w_theme_color_(self->ui, n, "color.surface",
                                                             lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu)));
        LnvColor8 border_c = lnv_w_theme_color_(self->ui, n, "color.borderStrong",
                                                lnv_color8(0xCBu, 0xD2u, 0xDCu, 0xFFu));
        LnvColor8 accent = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
        LnvColor8 fg = lnv_w_effective_fg_(self->ui, n);
        LnvColor8 muted = lnv_w_theme_color_(self->ui, n, "color.textMuted", lnv_w_color_with_alpha_(fg, 0.72f));
        LnvCornerRadii rad = lnv_w_theme_radii_(self->ui, n, "radius.md", 8.0f);
        const char *sev_icon = "info";
        LnvPaint sh_p, bp, ap, border_p;
        LnvStroke bs;
        if (it->severity == LNV_TOAST_SUCCESS) {
            accent = lnv_color8(0x16u, 0xA3u, 0x4Au, 0xFFu);
            sev_icon = "check";
        } else if (it->severity == LNV_TOAST_WARNING) {
            accent = lnv_color8(0xD9u, 0x77u, 0x06u, 0xFFu);
            sev_icon = "warning";
        } else if (it->severity == LNV_TOAST_ERROR) {
            accent = lnv_w_theme_color_(self->ui, n, "color.danger", lnv_color8(0xDCu, 0x26u, 0x26u, 0xFFu));
            sev_icon = "error";
        }

        sh_p = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 32u));
        bp = lnv_paint_solid(bg);
        ap = lnv_paint_solid(accent);
        border_p = lnv_paint_solid(border_c);

        /* Soft drop shadow + elevated rounded card + crisp border. */
        lnv_canvas_fill_rounded_rect(canvas, lnv_rect(cr.x, cr.y + 2.0f, cr.w, cr.h), rad, &sh_p);
        lnv_canvas_fill_rounded_rect(canvas, cr, rad, &bp);
        memset(&bs, 0, sizeof(bs));
        bs.width = 1.0f;
        bs.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, cr, rad, &bs, &border_p);

        /* 3.5dp semantic leading accent strip inset cleanly inside the rounded border. */
        {
            float strip_x = is_rtl ? (cr.x + cr.w - 4.5f) : (cr.x + 1.0f);
            lnv_canvas_fill_rounded_rect(canvas, lnv_rect(strip_x, cr.y + 4.0f, 3.5f, fmaxf(0.0f, cr.h - 8.0f)),
                                         lnv_corner_radii(1.75f), &ap);
        }

        /* Severity badge icon on leading side. */
        {
            float ix = is_rtl ? (cr.x + cr.w - 28.0f) : (cr.x + 12.0f);
            LnvRect badge = lnv_rect(ix, cr.y + (cr.h - 18.0f) * 0.5f, 18.0f, 18.0f);
            LnvPaint tint = lnv_paint_solid(lnv_color8(accent.r, accent.g, accent.b, 32u));
            lnv_canvas_fill_ellipse(canvas, badge, &tint);
            lnv_w_draw_icon_(canvas, sev_icon, lnv_rect(badge.x + 3.0f, badge.y + 3.0f, 12.0f, 12.0f), accent);
        }

        /* Trailing dismiss close glyph when dismissible. */
        if (it->dismissible) {
            float cx = is_rtl ? (cr.x + 10.0f) : (cr.x + cr.w - 22.0f);
            lnv_w_draw_icon_(canvas, "close", lnv_rect(cx, cr.y + (cr.h - 12.0f) * 0.5f, 12.0f, 12.0f), muted);
        }

        if (it->message != NULL) {
            LnvUiTextParams_ tp;
            float left_pad = is_rtl ? (it->dismissible ? 28.0f : 12.0f) : 38.0f;
            float right_pad = is_rtl ? 38.0f : (it->dismissible ? 28.0f : 12.0f);
            LnvRect tr = lnv_rect(cr.x + left_pad, cr.y + 8.0f, fmaxf(24.0f, cr.w - left_pad - right_pad),
                                  fmaxf(12.0f, cr.h - 16.0f));
            memset(&tp, 0, sizeof(tp));
            tp.text = it->message;
            tp.text_len = strlen(it->message);
            tp.max_width = tr.w;
            tp.max_lines = 2u;
            tp.align = 0u;
            tp.wrap = 1u;
            tp.overflow = 1u;
            (void)lnv_w_text_cache_measure_(self->ui, n, &st->tc, &tp);
            lnv_w_text_cache_draw_(self->ui, canvas, &st->tc,
                                   lnv_vec2(tr.x, cr.y + fmaxf(6.0f, (cr.h - st->tc.measured_h) * 0.5f)),
                                   tr, true, fg);
        }
    }
}

static bool lnv_wto_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiToastState_ *st = (LnvUiToastState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    int64_t now_ns;
    uint32_t i;
    if (st == NULL || n == NULL || event == NULL) return false;
    now_ns = lnv_time_now_ns();

    if (event->type == LNV_UI_EVENT_TIMER) {
        i = st->count;
        while (i > 0u) {
            LnvWtoItem_ *it;
            --i;
            if (i >= st->count) continue;
            it = &st->items[i];
            if (it->duration_ms > 0u && !it->hovered) {
                int64_t elapsed = now_ns - it->last_tick_ns;
                if (elapsed > 0) it->remaining_ns -= elapsed;
                it->last_tick_ns = now_ns;
                if (it->remaining_ns <= 0) {
                    lnv_wto_remove_at_(self->ui, self->node, st, i, true);
                    if (lnv_wto_resolve_(self->ui, self->node, &st, &n) != LNV_OK) return true;
                    if (i > st->count) i = st->count;
                }
            }
        }
        lnv_wto_schedule_next_(self->ui, self->node, st);
        return true;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE || event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        bool leave = (event->type == LNV_UI_EVENT_POINTER_LEAVE);
        for (i = 0u; i < st->count; ++i) {
            LnvWtoItem_ *it = &st->items[i];
            LnvRect cr = lnv_wto_card_rect_(n->layout.bounds, i);
            bool hit = !leave && (event->position.x >= cr.x && event->position.x <= cr.x + cr.w &&
                                  event->position.y >= cr.y && event->position.y <= cr.y + cr.h);
            if (hit && !it->hovered) {
                int64_t elapsed = now_ns - it->last_tick_ns;
                if (elapsed > 0) it->remaining_ns -= elapsed;
                it->hovered = true;
            } else if (!hit && it->hovered) {
                it->last_tick_ns = now_ns;
                it->hovered = false;
            }
        }
        lnv_wto_schedule_next_(self->ui, self->node, st);
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        for (i = 0u; i < st->count; ++i) {
            LnvRect cr = lnv_wto_card_rect_(n->layout.bounds, i);
            if (event->position.x >= cr.x && event->position.x <= cr.x + cr.w &&
                event->position.y >= cr.y && event->position.y <= cr.y + cr.h) {
                if (st->items[i].dismissible) {
                    lnv_wto_remove_at_(self->ui, self->node, st, i, true);
                    if (lnv_wto_resolve_(self->ui, self->node, &st, &n) == LNV_OK) {
                        lnv_wto_schedule_next_(self->ui, self->node, st);
                    }
                }
                return true;
            }
        }
    }
    return false;
}

static void lnv_wto_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiToastState_ *st = (const LnvUiToastState_ *)self->state;
    out->role = LNV_ROLE_TOAST;
    if (st != NULL && st->count > 0u && st->items[st->count - 1u].message != NULL) {
        out->name = st->items[st->count - 1u].message;
    }
}

/* ==== Public C API (ui_pro.h) ================================================================ */

LnvResult lnv_toast_host_push(LnvUi *ui, LnvNode host, const LnvToastDesc *desc, uint64_t *out_toast_id)
{
    LnvUiToastState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvToastDesc d = lnv_toast_desc_default();
    size_t copy_sz;
    LnvWtoItem_ item;
    int32_t max_vis;
    LnvLiveRegion live;
    LnvResult r;
    if (desc == NULL || desc->size < sizeof(LnvToastDesc)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    copy_sz = desc->size < sizeof(d) ? (size_t)desc->size : sizeof(d);
    memcpy(&d, desc, copy_sz);
    d.size = (uint32_t)sizeof(d);
    if (d.message_utf8 == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    {
        size_t mlen = strlen(d.message_utf8);
        size_t tlen = d.title_utf8 != NULL ? strlen(d.title_utf8) : 0u;
        size_t alen = d.action_label != NULL ? strlen(d.action_label) : 0u;
        if (mlen > LNV_WTO_MAX_MSG_BYTES || tlen > LNV_WTO_MAX_TITLE_BYTES || alen > LNV_WTO_MAX_ACTION_BYTES) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (!lnv_utf8_validate(d.message_utf8, mlen, NULL) ||
            (d.title_utf8 != NULL && !lnv_utf8_validate(d.title_utf8, tlen, NULL)) ||
            (d.action_label != NULL && !lnv_utf8_validate(d.action_label, alen, NULL))) {
            return LNV_ERR_INVALID_DATA;
        }
    }
    r = lnv_wto_resolve_(ui, host, &st, &n);
    if (r != LNV_OK) return r;

    memset(&item, 0, sizeof(item));
    item.title = lnv_wto_dup_str_(ui->alloc, d.title_utf8, &item.title_cap);
    item.message = lnv_wto_dup_str_(ui->alloc, d.message_utf8, &item.message_cap);
    item.action_label = lnv_wto_dup_str_(ui->alloc, d.action_label, &item.action_cap);
    if (item.message == NULL || (d.title_utf8 != NULL && item.title == NULL) ||
        (d.action_label != NULL && item.action_label == NULL)) {
        lnv_wto_free_item_(ui->alloc, &item);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    r = lnv_wto_ensure_cap_(ui, st);
    if (r != LNV_OK) {
        lnv_wto_free_item_(ui->alloc, &item);
        return r;
    }

    {
        uint32_t evict_guard = 0u;
        for (;;) {
            max_vis = lnv_wto_max_visible_(ui, n);
            if (!((int32_t)st->count >= max_vis && st->count > 0u)) break;
            if (evict_guard++ >= LNV_WTO_MAX_VISIBLE_CAP + 32u) {
                lnv_wto_free_item_(ui->alloc, &item);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            {
                uint32_t evict = 0u, j;
                for (j = 0u; j < st->count; ++j) {
                    if (st->items[j].severity != LNV_TOAST_ERROR) { evict = j; break; }
                }
                lnv_wto_remove_at_(ui, host, st, evict, true);
            }
            r = lnv_wto_resolve_(ui, host, &st, &n);
            if (r != LNV_OK) {
                lnv_wto_free_item_(ui->alloc, &item);
                return r;
            }
        }
    }

    /* Re-ensure capacity after eviction in case a CLOSE handler re-entered push(). */
    r = lnv_wto_ensure_cap_(ui, st);
    if (r != LNV_OK) {
        lnv_wto_free_item_(ui->alloc, &item);
        return r;
    }

    item.id = st->next_id++;
    item.severity = d.severity;
    item.duration_ms = d.duration_ms;
    item.remaining_ns = (int64_t)d.duration_ms * 1000000LL;
    item.last_tick_ns = lnv_time_now_ns();
    item.dismissible = d.dismissible;
    st->items[st->count++] = item;

    if (out_toast_id != NULL) *out_toast_id = item.id;
    live = d.live_region;
    if (live == LNV_TOAST_LIVE_AUTO) {
        live = (d.severity == LNV_TOAST_ERROR) ? LNV_LIVE_ASSERTIVE : LNV_LIVE_POLITE;
    }
    if (live != LNV_LIVE_OFF) {
        (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(host), live, d.message_utf8);
    }
    if (lnv_wto_resolve_(ui, host, &st, NULL) == LNV_OK) {
        lnv_wto_schedule_next_(ui, host, st);
    }
    lnv_ui_mark_node_dirty_handle_(ui, host, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_toast_host_dismiss(LnvUi *ui, LnvNode host, uint64_t toast_id)
{
    LnvUiToastState_ *st = NULL;
    uint32_t i;
    LnvResult r = lnv_wto_resolve_(ui, host, &st, NULL);
    if (r != LNV_OK) return r;
    for (i = 0u; i < st->count; ++i) {
        if (st->items[i].id == toast_id) {
            lnv_wto_remove_at_(ui, host, st, i, true);
            if (lnv_wto_resolve_(ui, host, &st, NULL) == LNV_OK) {
                lnv_wto_schedule_next_(ui, host, st);
            }
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

LnvResult lnv_toast_host_clear(LnvUi *ui, LnvNode host)
{
    LnvUiToastState_ *st = NULL;
    uint32_t i;
    LnvResult r = lnv_wto_resolve_(ui, host, &st, NULL);
    if (r != LNV_OK) return r;
    for (i = 0u; i < st->count; ++i) lnv_wto_free_item_(ui->alloc, &st->items[i]);
    st->count = 0u;
    lnv_ui_mark_node_dirty_handle_(ui, host, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static const LnvWidgetCallbacks lnv_cb_toast_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wto_init_, lnv_wto_fini_, lnv_wto_measure_, NULL, lnv_wto_draw_,
    lnv_wto_event_, lnv_wto_semantics_, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL,
};

LnvResult lnv_ui_register_widget_toast(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_toast_, &lnv_cb_toast_,
                                             sizeof(LnvUiToastState_),
                                             LNV_ALIGNOF(LnvUiToastState_));
}
