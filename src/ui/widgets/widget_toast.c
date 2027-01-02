/*
 * Lunivect UI Pro - Toast host widget (non-intrusive timed notifications, title + internal
 * action/dismiss Button children, placement + RTL mirroring, Tab/Esc keyboard dismissal,
 * FIFO eviction with non-error priority, hover pause, LnvToastEventArgs on CLOSE/TOAST_ACTION,
 * and screen-reader live announcements; T5-UI-05, RFC-0023 §2.3 & §11).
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
#define LNV_WTO_CARD_GAP 8.0f
#define LNV_WTO_MARGIN 12.0f
#define LNV_WTO_CLOSE_BTN_SZ 22.0f
#define LNV_WTO_ACTION_BTN_H 24.0f

#define LNV_WTO_REASON_TIMEOUT 0u
#define LNV_WTO_REASON_USER    1u
#define LNV_WTO_REASON_ACTION  2u
#define LNV_WTO_REASON_API     3u
#define LNV_WTO_REASON_EVICTED 4u

typedef struct LnvWtoBtnCtx_ {
    LnvUi *ui;
    LnvNode host;
    uint64_t toast_id;
    bool is_action;
} LnvWtoBtnCtx_;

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
    bool timer_started;
    bool dismissible;
    bool hovered;

    LnvNode action_btn;
    LnvNode close_btn;
    LnvWtoBtnCtx_ *action_ctx;
    LnvWtoBtnCtx_ *close_ctx;

    LnvTextLayout *title_layout;
    float title_layout_w;
    float title_layout_fs;
    uint32_t title_fonts_ver;
    uint32_t title_text_key;
    uint8_t title_dir;
    float title_measured_h;

    LnvUiTextCache_ msg_tc;
    LnvUiTextCache_ action_tc;
} LnvWtoItem_;

typedef struct LnvUiToastState_ {
    LnvWtoItem_ *items;
    uint32_t count;
    uint32_t cap;
    uint64_t next_id;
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

/* The same for a function that changes something. */
static LnvResult lnv_wto_resolve_mutable_(LnvUi *ui, LnvNode node, const char *fn,
                                          LnvUiToastState_ **out_st, const LnvUiNode_ **out_n)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, fn);
    return r == LNV_OK ? lnv_wto_resolve_(ui, node, out_st, out_n) : r;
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

static uint32_t lnv_wto_placement_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_PLACEMENT);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits <= 3u) return v.u.bits;
    }
    return 0u; /* topRight */
}

static float lnv_wto_item_card_h_(const LnvWtoItem_ *it)
{
    bool has_title = (it->title != NULL && it->title[0] != '\0');
    bool has_action = (it->action_label != NULL && it->action_label[0] != '\0');
    if (has_title && has_action) return 96.0f;
    if (has_action) return 80.0f;
    if (has_title) return 68.0f;
    return 56.0f;
}

static LnvRect lnv_wto_card_rect_(const LnvUiToastState_ *st, LnvRect bounds, uint32_t idx,
                                  uint32_t placement, bool is_rtl)
{
    float w = fminf(LNV_WTO_CARD_W, fmaxf(80.0f, bounds.w - LNV_WTO_MARGIN * 2.0f));
    float h = lnv_wto_item_card_h_(&st->items[idx]);
    float x, y;
    uint32_t j;
    bool bottom = (placement == 2u || placement == 3u);
    bool center = (placement == 1u || placement == 3u);

    if (center) {
        x = bounds.x + fmaxf(0.0f, (bounds.w - w) * 0.5f);
    } else if (is_rtl) {
        x = bounds.x + LNV_WTO_MARGIN;
    } else {
        x = bounds.x + fmaxf(0.0f, bounds.w - w - LNV_WTO_MARGIN);
    }

    if (bottom) {
        float acc = 0.0f;
        for (j = 0u; j <= idx && j < st->count; ++j) {
            acc += lnv_wto_item_card_h_(&st->items[j]);
            if (j > 0u) acc += LNV_WTO_CARD_GAP;
        }
        y = bounds.y + fmaxf(0.0f, bounds.h - LNV_WTO_MARGIN - acc);
    } else {
        float acc = 0.0f;
        for (j = 0u; j < idx && j < st->count; ++j) {
            acc += lnv_wto_item_card_h_(&st->items[j]) + LNV_WTO_CARD_GAP;
        }
        y = bounds.y + LNV_WTO_MARGIN + acc;
    }
    return lnv_rect(x, y, w, h);
}

static void lnv_wto_free_title_layout_(LnvWtoItem_ *it)
{
    if (it->title_layout != NULL) {
        lnv_text_layout_destroy(it->title_layout);
        it->title_layout = NULL;
    }
    it->title_measured_h = 0.0f;
}

static void lnv_wto_ensure_title_layout_(LnvUi *ui, const LnvUiNode_ *n, LnvWtoItem_ *it, float max_w)
{
    float fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
    uint8_t dir = n->layout_cache.direction;
    if (it->title == NULL || it->title[0] == '\0' || ui->text == NULL) {
        lnv_wto_free_title_layout_(it);
        return;
    }
    if (it->title_layout != NULL && fabsf(it->title_layout_w - max_w) < 0.5f &&
        fabsf(it->title_layout_fs - fs) < 0.01f && it->title_fonts_ver == ui->fonts_version &&
        it->title_dir == dir && lnv_uitext_key_hit_(it->title_text_key, lnv_uitext_key_(ui, n))) {
        return;
    }
    lnv_wto_free_title_layout_(it);
    {
        LnvUiTextExtView_ ext;
        LnvTextStyle style;
        LnvTextLayoutDesc ld;
        LnvTextMetrics tm;
        lnv_w_text_style_(ui, n, fs, &ext, &style);
        style.font.weight = 600u; /* semibold notification title */
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = ui->fonts;
        ld.text = it->title;
        ld.text_len = strlen(it->title);
        ld.styles = &style;
        ld.style_count = 1u;
        ld.max_width = fmaxf(1.0f, max_w);
        ld.max_lines = 1u;
        ld.direction = (dir == 2u) ? LNV_TEXT_DIRECTION_RTL
                                   : ((dir == 1u) ? LNV_TEXT_DIRECTION_LTR : LNV_TEXT_DIRECTION_AUTO);
        ld.align = LNV_TEXT_ALIGN_START;
        ld.wrap = LNV_TEXT_WRAP_WORD;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        if (lnv_text_layout_create(ui->text, &ld, &it->title_layout) == LNV_OK &&
            it->title_layout != NULL) {
            memset(&tm, 0, sizeof(tm));
            (void)lnv_text_layout_metrics(it->title_layout, &tm);
            it->title_measured_h = tm.height;
        }
        it->title_layout_w = max_w;
        it->title_layout_fs = fs;
        it->title_fonts_ver = ui->fonts_version;
        it->title_text_key = lnv_uitext_key_(ui, n);
        it->title_dir = dir;
    }
}

static void lnv_wto_detach_destroy_child_(LnvUi *ui, LnvNode host, LnvNode *child_slot)
{
    LnvNode ch = *child_slot;
    child_slot->id = 0u;
    if (ch.id == 0u) return;
    if (lnv_ui_get_node_(ui, ch) != NULL) {
        if (lnv_ui_get_node_(ui, ch)->parent.id == host.id) {
            lnv_uitree_detach_internal_(ui, ch);
        }
        (void)lnv_node_destroy(ui, ch);
    }
}

static void lnv_wto_free_item_(LnvUi *ui, LnvNode host, LnvWtoItem_ *it)
{
    const LnvAllocator *alloc = ui->alloc;
    lnv_wto_detach_destroy_child_(ui, host, &it->action_btn);
    lnv_wto_detach_destroy_child_(ui, host, &it->close_btn);
    if (it->action_ctx != NULL) {
        lnv_free(alloc, it->action_ctx, sizeof(LnvWtoBtnCtx_), LNV_ALIGNOF(LnvWtoBtnCtx_));
        it->action_ctx = NULL;
    }
    if (it->close_ctx != NULL) {
        lnv_free(alloc, it->close_ctx, sizeof(LnvWtoBtnCtx_), LNV_ALIGNOF(LnvWtoBtnCtx_));
        it->close_ctx = NULL;
    }
    lnv_wto_free_title_layout_(it);
    lnv_w_text_cache_fini_(ui, &it->msg_tc);
    lnv_w_text_cache_fini_(ui, &it->action_tc);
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

static void lnv_wto_remove_at_(LnvUi *ui, LnvNode host, LnvUiToastState_ *st, uint32_t idx,
                               bool emit_close, uint32_t close_reason)
{
    LnvWtoItem_ item;
    uint64_t tid;
    if (idx >= st->count) return;
    item = st->items[idx];
    tid = item.id;
    if (idx + 1u < st->count) {
        memmove(&st->items[idx], &st->items[idx + 1u], (size_t)(st->count - idx - 1u) * sizeof(LnvWtoItem_));
    }
    --st->count;
    lnv_wto_free_item_(ui, host, &item); /* last: the focus may leave a button of it, and its handler finds the rest in order */
    if (emit_close) {
        LnvToastEventArgs args;
        memset(&args, 0, sizeof(args));
        args.size = (uint32_t)sizeof(args);
        args.reason = close_reason;
        args.toast_id = tid;
        (void)lnv_uiev_dispatch_ext_(ui, host, LNV_UI_EVENT_CLOSE, LNV_ROUTING_DIRECT, &args);
    }
    lnv_ui_mark_node_dirty_handle_(ui, host, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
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
            int64_t dl = it->timer_started ? lnv_ui_deadline_add_(it->last_tick_ns, it->remaining_ns) : 0;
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

static void lnv_wto_on_btn_click_(LnvUi *cb_ui, LnvUiEvent *ev, void *user)
{
    LnvWtoBtnCtx_ *ctx = (LnvWtoBtnCtx_ *)user;
    LnvUi *ui;
    LnvNode host;
    uint64_t tid;
    bool is_action;
    LnvUiToastState_ *st = NULL;
    uint32_t i;
    LNV_UNUSED(cb_ui);
    if (ctx == NULL || ev == NULL) return;
    /* Snapshot context before dispatching any event or destroying the button/item. */
    ui = ctx->ui;
    host = ctx->host;
    tid = ctx->toast_id;
    is_action = ctx->is_action;
    ev->handled = true;

    if (is_action) {
        LnvToastEventArgs args;
        memset(&args, 0, sizeof(args));
        args.size = (uint32_t)sizeof(args);
        args.reason = 0u;
        args.toast_id = tid;
        (void)lnv_uiev_dispatch_ext_(ui, host, LNV_UI_EVENT_TOAST_ACTION, LNV_ROUTING_BUBBLE, &args);
    }

    if (lnv_wto_resolve_(ui, host, &st, NULL) != LNV_OK) return;
    for (i = 0u; i < st->count; ++i) {
        if (st->items[i].id == tid) {
            lnv_wto_remove_at_(ui, host, st, i, true,
                               is_action ? LNV_WTO_REASON_ACTION : LNV_WTO_REASON_USER);
            if (lnv_wto_resolve_(ui, host, &st, NULL) == LNV_OK) {
                lnv_wto_schedule_next_(ui, host, st);
            }
            break;
        }
    }
}

static void lnv_wto_create_item_buttons_(LnvUi *ui, LnvNode host, LnvWtoItem_ *it)
{
    LnvValue ev, pv;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_BUTTON) == NULL) return;

    if (it->action_label != NULL && it->action_label[0] != '\0') {
        LnvNode btn = {0u};
        LnvWtoBtnCtx_ *ctx = (LnvWtoBtnCtx_ *)lnv_alloc(ui->alloc, sizeof(*ctx), LNV_ALIGNOF(LnvWtoBtnCtx_));
        if (ctx != NULL) {
            ctx->ui = ui;
            ctx->host = host;
            ctx->toast_id = it->id;
            ctx->is_action = true;
            if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK) {
                (void)lnv_node_set_string(ui, btn, LNV_PROP_TEXT, it->action_label);
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_VALUE_ENUM;
                ev.u.bits = 1u; /* secondary */
                (void)lnv_node_set(ui, btn, LNV_PROP_VARIANT, &ev);
                memset(&pv, 0, sizeof(pv));
                pv.type = LNV_VALUE_THICKNESS;
                pv.u.thickness = lnv_thickness(8.0f, 2.0f, 8.0f, 2.0f);
                (void)lnv_node_set(ui, btn, LNV_PROP_PADDING, &pv);
                if (lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, LNV_ROUTING_DIRECT,
                                lnv_wto_on_btn_click_, ctx, NULL) == LNV_OK &&
                    lnv_uitree_attach_internal_(ui, host, btn) == LNV_OK) {
                    it->action_btn = btn;
                    it->action_ctx = ctx;
                } else {
                    (void)lnv_node_destroy(ui, btn);
                    lnv_free(ui->alloc, ctx, sizeof(*ctx), LNV_ALIGNOF(LnvWtoBtnCtx_));
                }
            } else {
                lnv_free(ui->alloc, ctx, sizeof(*ctx), LNV_ALIGNOF(LnvWtoBtnCtx_));
            }
        }
    }

    if (it->dismissible) {
        LnvNode btn = {0u}, ico = {0u};
        LnvWtoBtnCtx_ *ctx = (LnvWtoBtnCtx_ *)lnv_alloc(ui->alloc, sizeof(*ctx), LNV_ALIGNOF(LnvWtoBtnCtx_));
        if (ctx != NULL) {
            ctx->ui = ui;
            ctx->host = host;
            ctx->toast_id = it->id;
            ctx->is_action = false;
            if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK) {
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_VALUE_ENUM;
                ev.u.bits = 2u; /* ghost */
                (void)lnv_node_set(ui, btn, LNV_PROP_VARIANT, &ev);
                memset(&pv, 0, sizeof(pv));
                pv.type = LNV_VALUE_THICKNESS;
                pv.u.thickness = lnv_thickness_all(0.0f);
                (void)lnv_node_set(ui, btn, LNV_PROP_PADDING, &pv);
                (void)lnv_node_set_string(ui, btn, LNV_PROP_ACCESSIBLE_NAME,
                                          lnv_ui_get_builtin_str_(ui, LNV_UI_STR_TOAST_DISMISS));
                if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_ICON) != NULL &&
                    lnv_node_create(ui, LNV_WIDGET_ICON, &ico) == LNV_OK) {
                    (void)lnv_node_set_string(ui, ico, LNV_PROP_ICON_NAME, "close");
                    (void)lnv_node_set_float(ui, ico, LNV_PROP_ICON_SIZE, 12.0f);
                    (void)lnv_node_set_bool(ui, ico, LNV_PROP_HIT_TEST_VISIBLE, false);
                    if (lnv_node_append(ui, btn, ico) != LNV_OK) {
                        (void)lnv_node_destroy(ui, ico);
                    }
                }
                if (lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, LNV_ROUTING_DIRECT,
                                lnv_wto_on_btn_click_, ctx, NULL) == LNV_OK &&
                    lnv_uitree_attach_internal_(ui, host, btn) == LNV_OK) {
                    it->close_btn = btn;
                    it->close_ctx = ctx;
                } else {
                    (void)lnv_node_destroy(ui, btn);
                    lnv_free(ui->alloc, ctx, sizeof(*ctx), LNV_ALIGNOF(LnvWtoBtnCtx_));
                }
            } else {
                lnv_free(ui->alloc, ctx, sizeof(*ctx), LNV_ALIGNOF(LnvWtoBtnCtx_));
            }
        }
    }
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
    for (i = 0u; i < st->count; ++i) lnv_wto_free_item_(self->ui, self->node, &st->items[i]);
    if (st->items != NULL) {
        lnv_free(self->ui->alloc, st->items, (size_t)st->cap * sizeof(LnvWtoItem_), LNV_ALIGNOF(LnvWtoItem_));
        st->items = NULL;
    }
}

static LnvMeasureResult lnv_wto_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiToastState_ *st = (const LnvUiToastState_ *)self->state;
    LnvMeasureResult m;
    float h = 0.0f;
    uint32_t i;
    if (st != NULL && st->count > 0u) {
        h = LNV_WTO_MARGIN * 2.0f;
        for (i = 0u; i < st->count; ++i) {
            const LnvWtoItem_ *it = &st->items[i];
            h += lnv_wto_item_card_h_(it);
            if (i > 0u) h += LNV_WTO_CARD_GAP;
            /* Measure internal Button children so Button's label_cache/icon child are ready for draw. */
            if (it->close_btn.id != 0u && lnv_ui_get_node_(self->ui, it->close_btn) != NULL) {
                LnvConstraints cc = {LNV_WTO_CLOSE_BTN_SZ, LNV_WTO_CLOSE_BTN_SZ,
                                     LNV_WTO_CLOSE_BTN_SZ, LNV_WTO_CLOSE_BTN_SZ};
                (void)lnv_widget_measure_child(self, it->close_btn, cc);
            }
            if (it->action_btn.id != 0u && lnv_ui_get_node_(self->ui, it->action_btn) != NULL) {
                float max_bw = fmaxf(56.0f, LNV_WTO_CARD_W - 64.0f);
                LnvConstraints ac = {56.0f, max_bw, LNV_WTO_ACTION_BTN_H, LNV_WTO_ACTION_BTN_H};
                (void)lnv_widget_measure_child(self, it->action_btn, ac);
            }
        }
    }
    m.size.x = fmaxf(c.min_width, fminf(LNV_WTO_CARD_W + LNV_WTO_MARGIN * 2.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(h, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wto_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiToastState_ *st = (LnvUiToastState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t placement, i;
    bool is_rtl;
    if (st == NULL || n == NULL || st->count == 0u) return;
    placement = lnv_wto_placement_(self->ui, n);
    is_rtl = (n->layout_cache.direction == 2u);

    for (i = 0u; i < st->count; ++i) {
        LnvWtoItem_ *it = &st->items[i];
        LnvRect cr = lnv_wto_card_rect_(st, content_rect, i, placement, is_rtl);
        bool has_title = (it->title != NULL && it->title[0] != '\0');
        bool has_action = (it->action_label != NULL && it->action_label[0] != '\0');
        if (it->close_btn.id != 0u && lnv_ui_get_node_(self->ui, it->close_btn) != NULL) {
            float cx = is_rtl ? (cr.x + 8.0f) : (cr.x + cr.w - LNV_WTO_CLOSE_BTN_SZ - 8.0f);
            float cy = (has_title || has_action) ? (cr.y + 8.0f)
                                                 : (cr.y + (cr.h - LNV_WTO_CLOSE_BTN_SZ) * 0.5f);
            lnv_widget_arrange_child(self, it->close_btn,
                                     lnv_rect(cx, cy, LNV_WTO_CLOSE_BTN_SZ, LNV_WTO_CLOSE_BTN_SZ));
        }
        if (it->action_btn.id != 0u && lnv_ui_get_node_(self->ui, it->action_btn) != NULL &&
            it->action_label != NULL) {
            LnvUiTextParams_ tp;
            float max_bw = fmaxf(56.0f, cr.w - 64.0f);
            float bw;
            float ax;
            float ay = cr.y + cr.h - LNV_WTO_ACTION_BTN_H - 8.0f;
            memset(&tp, 0, sizeof(tp));
            tp.text = it->action_label;
            tp.text_len = strlen(it->action_label);
            tp.max_width = max_bw;
            tp.max_lines = 1u;
            tp.wrap = 0u;
            tp.overflow = 1u;
            (void)lnv_w_text_cache_measure_(self->ui, n, &it->action_tc, &tp);
            bw = fminf(max_bw, fmaxf(64.0f, ceilf(it->action_tc.measured_w) + 24.0f));
            ax = is_rtl ? (cr.x + 12.0f) : (cr.x + cr.w - bw - 12.0f);
            lnv_widget_arrange_child(self, it->action_btn, lnv_rect(ax, ay, bw, LNV_WTO_ACTION_BTN_H));
        }
    }
}

static void lnv_wto_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiToastState_ *st = (LnvUiToastState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t placement, i;
    bool is_rtl;
    if (st == NULL || n == NULL || st->count == 0u) return;
    placement = lnv_wto_placement_(self->ui, n);
    is_rtl = (n->layout_cache.direction == 2u);

    for (i = 0u; i < st->count; ++i) {      /* before all cards: none falls on the card above */
        lnv_uifx_draw_card_ground_(self->ui, canvas, n, "shadow.4", NULL, lnv_wto_card_rect_(st, bounds, i, placement, is_rtl),
                                   lnv_w_theme_radii_(self->ui, n, "radius.md", 8.0f));
    }
    for (i = 0u; i < st->count; ++i) {
        LnvWtoItem_ *it = &st->items[i];
        LnvRect cr;
        if (!it->timer_started && self->ui->has_frame) {
            it->timer_started = true;
            it->last_tick_ns = self->ui->frame.time_ns;
        }
        cr = lnv_wto_card_rect_(st, bounds, i, placement, is_rtl);
        bool has_title = (it->title != NULL && it->title[0] != '\0');
        bool has_action = (it->action_label != NULL && it->action_label[0] != '\0');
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
        LnvPaint bp, ap, border_p;
        LnvStroke bs;
        float left_pad, right_pad, text_w, text_y, avail_h;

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

        bp = lnv_paint_solid(bg);
        ap = lnv_paint_solid(accent);
        border_p = lnv_paint_solid(border_c);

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
            float iy = has_title ? (cr.y + 10.0f) : (cr.y + (cr.h - 18.0f) * 0.5f);
            LnvRect badge = lnv_rect(ix, iy, 18.0f, 18.0f);
            LnvPaint tint = lnv_paint_solid(lnv_color8(accent.r, accent.g, accent.b, 32u));
            lnv_canvas_fill_ellipse(canvas, badge, &tint);
            lnv_ui_icon_draw_(self->ui, canvas, sev_icon, lnv_rect(badge.x + 3.0f, badge.y + 3.0f, 12.0f, 12.0f), accent);
        }

        /* Draw close glyph fallback only when no internal close_btn child exists. */
        if (it->dismissible && it->close_btn.id == 0u) {
            float cx = is_rtl ? (cr.x + 12.0f) : (cr.x + cr.w - 24.0f);
            float cy = (has_title || has_action) ? (cr.y + 12.0f) : (cr.y + (cr.h - 12.0f) * 0.5f);
            lnv_ui_icon_draw_(self->ui, canvas, "close", lnv_rect(cx, cy, 12.0f, 12.0f), muted);
        }

        left_pad = is_rtl ? (it->dismissible ? 34.0f : 12.0f) : 38.0f;
        right_pad = is_rtl ? 38.0f : (it->dismissible ? 34.0f : 12.0f);
        text_w = fmaxf(24.0f, cr.w - left_pad - right_pad);
        text_y = cr.y + (has_title ? 8.0f : 6.0f);
        avail_h = fmaxf(12.0f, cr.h - (has_action ? (LNV_WTO_ACTION_BTN_H + 14.0f) : 12.0f));

        if (has_title) {
            lnv_wto_ensure_title_layout_(self->ui, n, it, text_w);
            if (it->title_layout != NULL) {
                LnvTextEngine *eng = lnv_text_layout_engine(it->title_layout);
                LnvRect tclip = lnv_rect(cr.x + left_pad, text_y, text_w, fmaxf(12.0f, it->title_measured_h + 2.0f));
                if (eng != NULL) {
                    uint32_t rc = lnv_text_layout_run_count(it->title_layout);
                    uint32_t ri;
                    lnv_uidraw_push_clip_rect_(self->ui, canvas, tclip);
                    for (ri = 0u; ri < rc; ++ri) {
                        LnvGlyphRun run;
                        if (lnv_text_layout_run(it->title_layout, ri, &run)) {
                            run.color = fg;
                            lnv_canvas_draw_glyph_run(canvas, eng, &run, lnv_vec2(tclip.x, tclip.y));
                        }
                    }
                    lnv_canvas_pop(canvas);
                }
                text_y += fmaxf(16.0f, it->title_measured_h + 2.0f);
                avail_h = fmaxf(12.0f, avail_h - fmaxf(16.0f, it->title_measured_h + 2.0f));
            }
        }

        if (it->message != NULL) {
            LnvUiTextParams_ tp;
            LnvRect tr = lnv_rect(cr.x + left_pad, text_y, text_w, avail_h);
            float my;
            memset(&tp, 0, sizeof(tp));
            tp.text = it->message;
            tp.text_len = strlen(it->message);
            tp.max_width = tr.w;
            tp.max_lines = 2u;
            tp.align = 0u;
            tp.wrap = 1u;
            tp.overflow = 1u;
            (void)lnv_w_text_cache_measure_(self->ui, n, &it->msg_tc, &tp);
            my = has_title ? tr.y : (cr.y + fmaxf(6.0f, (avail_h + 12.0f - it->msg_tc.measured_h) * 0.5f));
            lnv_w_text_cache_draw_(self->ui, canvas, &it->msg_tc,
                                   lnv_vec2(tr.x, my), tr, true, has_title ? muted : fg);
        }
    }
}

static bool lnv_wto_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiToastState_ *st = (LnvUiToastState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    int64_t now_ns;
    uint32_t placement, i;
    bool is_rtl;
    if (st == NULL || n == NULL || event == NULL) return false;
    now_ns = self->ui->frame.time_ns;
    placement = lnv_wto_placement_(self->ui, n);
    is_rtl = (n->layout_cache.direction == 2u);

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL &&
        event->input->u.key.key == LNV_KEY_ESCAPE) {
        for (i = 0u; i < st->count; ++i) {
            if ((st->items[i].action_btn.id != 0u && st->items[i].action_btn.id == event->target.id) ||
                (st->items[i].close_btn.id != 0u && st->items[i].close_btn.id == event->target.id)) {
                lnv_wto_remove_at_(self->ui, self->node, st, i, true, LNV_WTO_REASON_USER);
                if (lnv_wto_resolve_(self->ui, self->node, &st, &n) == LNV_OK) {
                    lnv_wto_schedule_next_(self->ui, self->node, st);
                }
                return true;
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_TIMER) {
        i = st->count;
        while (i > 0u) {
            LnvWtoItem_ *it;
            --i;
            if (i >= st->count) continue;
            it = &st->items[i];
            if (it->duration_ms > 0u && !it->hovered) {
                if (!it->timer_started) {
                    it->timer_started = true;
                    it->last_tick_ns = now_ns;
                } else {
                    int64_t elapsed = now_ns - it->last_tick_ns;
                    if (elapsed > 0) it->remaining_ns -= elapsed;
                    it->last_tick_ns = now_ns;
                }
                if (it->remaining_ns <= 0) {
                    lnv_wto_remove_at_(self->ui, self->node, st, i, true, LNV_WTO_REASON_TIMEOUT);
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
        LnvRect local_b = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
        for (i = 0u; i < st->count; ++i) {
            LnvWtoItem_ *it = &st->items[i];
            LnvRect cr = lnv_wto_card_rect_(st, local_b, i, placement, is_rtl);
            bool hit = !leave && (event->position.x >= cr.x && event->position.x <= cr.x + cr.w &&
                                  event->position.y >= cr.y && event->position.y <= cr.y + cr.h);
            if (hit && !it->hovered) {
                if (it->timer_started) {
                    int64_t elapsed = now_ns - it->last_tick_ns;
                    if (elapsed > 0) it->remaining_ns -= elapsed;
                } else {
                    it->timer_started = true;
                }
                it->last_tick_ns = now_ns;
                it->hovered = true;
            } else if (!hit && it->hovered) {
                it->timer_started = true;
                it->last_tick_ns = now_ns;
                it->hovered = false;
            }
        }
        lnv_wto_schedule_next_(self->ui, self->node, st);
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->target.id == self->node.id &&
        event->input != NULL && event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        LnvRect local_b = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
        for (i = 0u; i < st->count; ++i) {
            LnvRect cr = lnv_wto_card_rect_(st, local_b, i, placement, is_rtl);
            if (event->position.x >= cr.x && event->position.x <= cr.x + cr.w &&
                event->position.y >= cr.y && event->position.y <= cr.y + cr.h) {
                if (st->items[i].dismissible) {
                    lnv_wto_remove_at_(self->ui, self->node, st, i, true, LNV_WTO_REASON_USER);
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
    if (st != NULL && st->count > 0u) {
        const LnvWtoItem_ *top = &st->items[st->count - 1u];
        out->name = (top->message != NULL) ? top->message : top->title;
    }
}

/* ==== Public C API (ui_pro.h) ================================================================ */

static LnvResult lnv_wto_push_(LnvUi *ui, LnvNode host, const LnvToastDesc *desc, uint64_t *out_toast_id)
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
    if (d.message_utf8 == NULL || d.severity > LNV_TOAST_ERROR) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (d.live_region != LNV_TOAST_LIVE_AUTO && d.live_region != LNV_LIVE_OFF &&
        d.live_region != LNV_LIVE_POLITE && d.live_region != LNV_LIVE_ASSERTIVE) {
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
    if (r == LNV_OK) r = lnv_ui_check_mutable_(ui, "lnv_toast_host_push");
    if (r != LNV_OK) return r;

    memset(&item, 0, sizeof(item));
    item.title = lnv_wto_dup_str_(ui->alloc, d.title_utf8, &item.title_cap);
    item.message = lnv_wto_dup_str_(ui->alloc, d.message_utf8, &item.message_cap);
    item.action_label = lnv_wto_dup_str_(ui->alloc, d.action_label, &item.action_cap);
    if (item.message == NULL || (d.title_utf8 != NULL && item.title == NULL) ||
        (d.action_label != NULL && item.action_label == NULL)) {
        lnv_wto_free_item_(ui, host, &item);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    r = lnv_wto_ensure_cap_(ui, st);
    if (r != LNV_OK) {
        lnv_wto_free_item_(ui, host, &item);
        return r;
    }

    {
        uint32_t evict_guard = 0u;
        for (;;) {
            max_vis = lnv_wto_max_visible_(ui, n);
            if (!((int32_t)st->count >= max_vis && st->count > 0u)) break;
            if (evict_guard++ >= LNV_WTO_MAX_VISIBLE_CAP + 32u) {
                lnv_wto_free_item_(ui, host, &item);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            {
                uint32_t evict = 0u, j;
                for (j = 0u; j < st->count; ++j) {
                    if (st->items[j].severity != LNV_TOAST_ERROR) { evict = j; break; }
                }
                lnv_wto_remove_at_(ui, host, st, evict, true, LNV_WTO_REASON_EVICTED);
            }
            r = lnv_wto_resolve_(ui, host, &st, &n);
            if (r != LNV_OK) {
                lnv_wto_free_item_(ui, host, &item);
                return r;
            }
        }
    }

    /* Re-ensure capacity after eviction in case a CLOSE handler re-entered push(). */
    r = lnv_wto_ensure_cap_(ui, st);
    if (r != LNV_OK) {
        lnv_wto_free_item_(ui, host, &item);
        return r;
    }

    item.id = st->next_id++;
    item.severity = d.severity;
    item.duration_ms = d.duration_ms;
    item.remaining_ns = (int64_t)d.duration_ms * 1000000LL;
    item.last_tick_ns = 0;
    item.timer_started = false;
    item.dismissible = d.dismissible;
    lnv_wto_create_item_buttons_(ui, host, &item);
    st->items[st->count++] = item;

    if (out_toast_id != NULL) *out_toast_id = item.id;
    live = d.live_region;
    if (live == LNV_TOAST_LIVE_AUTO) {
        live = (d.severity == LNV_TOAST_ERROR) ? LNV_LIVE_ASSERTIVE : LNV_LIVE_POLITE;
    }
    if (live != LNV_LIVE_OFF) {
        LnvStrBuf ann;
        lnv_strbuf_init(&ann, ui->alloc);
        if (d.title_utf8 != NULL && d.title_utf8[0] != '\0') {
            (void)lnv_strbuf_append(&ann, lnv_str_from_cstr(d.title_utf8));
            (void)lnv_strbuf_append(&ann, lnv_str_from_cstr(": "));
        }
        (void)lnv_strbuf_append(&ann, lnv_str_from_cstr(d.message_utf8));
        if (ann.data != NULL && ann.len > LNV_UI_MAX_ANNOUNCE_BYTES) {
            size_t cut = LNV_UI_MAX_ANNOUNCE_BYTES;
            while (cut > 0u && (((unsigned char)ann.data[cut]) & 0xC0u) == 0x80u) --cut;
            ann.data[cut] = '\0';
            ann.len = cut;
        }
        (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(host), live,
                                       ann.data != NULL ? ann.data : d.message_utf8);
        lnv_strbuf_destroy(&ann);
    }
    if (lnv_wto_resolve_(ui, host, &st, NULL) == LNV_OK) {
        lnv_wto_schedule_next_(ui, host, st);
    }
    lnv_ui_mark_node_dirty_handle_(ui, host, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_toast_host_push(LnvUi *ui, LnvNode host, const LnvToastDesc *desc, uint64_t *out_toast_id)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wto_push_(ui, host, desc, out_toast_id)) : r;
}

static LnvResult lnv_wto_dismiss_(LnvUi *ui, LnvNode host, uint64_t toast_id)
{
    LnvUiToastState_ *st = NULL;
    uint32_t i;
    LnvResult r = lnv_wto_resolve_mutable_(ui, host, "lnv_toast_host_dismiss", &st, NULL);
    if (r != LNV_OK) return r;
    for (i = 0u; i < st->count; ++i) {
        if (st->items[i].id == toast_id) {
            lnv_wto_remove_at_(ui, host, st, i, true, LNV_WTO_REASON_API);
            if (lnv_wto_resolve_(ui, host, &st, NULL) == LNV_OK) {
                lnv_wto_schedule_next_(ui, host, st);
            }
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

LnvResult lnv_toast_host_dismiss(LnvUi *ui, LnvNode host, uint64_t toast_id)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wto_dismiss_(ui, host, toast_id)) : r;
}

static LnvResult lnv_wto_clear_(LnvUi *ui, LnvNode host)
{
    LnvUiToastState_ *st = NULL;
    uint64_t end;
    LnvResult r = lnv_wto_resolve_mutable_(ui, host, "lnv_toast_host_clear", &st, NULL);
    if (r != LNV_OK) return r;
    end = st->next_id; /* one that a handler pushes meanwhile stays */
    while (st->count > 0u && st->items[0].id < end) lnv_wto_remove_at_(ui, host, st, 0u, false, 0u);
    lnv_ui_mark_node_dirty_handle_(ui, host, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_toast_host_clear(LnvUi *ui, LnvNode host)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wto_clear_(ui, host)) : r;
}

/* ==== Registration =========================================================================== */

/* The host covers the window, and only where a toast is there is something of it (KI-2317). */
static bool lnv_wto_hit_test_(const LnvWidgetSelf *self, LnvVec2 at)
{
    const LnvUiToastState_ *st = (const LnvUiToastState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t i;
    if (st == NULL || n == NULL) return false;
    for (i = 0u; i < st->count; ++i) {
        const LnvRect r = lnv_wto_card_rect_(st, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h), i,
                                             lnv_wto_placement_(self->ui, n), n->layout_cache.direction == 2u);
        if (at.x >= r.x && at.x <= r.x + r.w && at.y >= r.y && at.y <= r.y + r.h) return true;
    }
    return false;
}

static const LnvUiCallbacksShort_ lnv_cb_toast_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_),
    lnv_wto_init_, lnv_wto_fini_, lnv_wto_measure_, lnv_wto_arrange_, lnv_wto_draw_,
    lnv_wto_event_, lnv_wto_semantics_, NULL, lnv_wto_hit_test_
};

LnvResult lnv_ui_register_widget_toast(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_toast_, &lnv_cb_toast_,
                                             sizeof(LnvUiToastState_),
                                             LNV_ALIGNOF(LnvUiToastState_));
}
