/*
 * Lunivect UI Pro - ComboBox widget (single-select dropdown, LnvListModel/items,
 * Popup overlay, editable/filterable prefix mode, keyboard & UIA semantics; T5-UI-05, RFC-0023 §2.2).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_WCB_MAX_ITEMS 65536u
#define LNV_WCB_MAX_ITEM_BYTES (1u << 20)
#define LNV_WCB_MAX_FILTER_BYTES 1024u
#define LNV_WCB_ROW_HEIGHT 32.0f

typedef struct LnvWcbPopupCtx_ {
    LnvUi *ui;
    LnvNode combo_node;
} LnvWcbPopupCtx_;

typedef struct LnvUiComboBoxState_ {
    char **items;
    size_t *item_lens;
    uint32_t item_count;
    uint32_t item_cap;

    LnvListModel *model;
    LnvResult (*format_item)(void *user, const LnvListModel *model, uint32_t index, LnvStrBuf *out);
    void *format_user;
    uint64_t model_sub_token;

    int32_t selected_index;
    int32_t pre_open_index;
    int32_t highlighted_index;

    char *filter_buf;
    size_t filter_len;
    size_t filter_cap;

    LnvNode popup_node;
    LnvWcbPopupCtx_ popup_ctx;
    LnvWcbPopupCtx_ model_ctx;
    bool is_open;
    bool internal_prop_write;
    LnvUiTextCache_ text_cache;
    LnvUiTextCache_ row_cache;
    float popup_scroll_y;
} LnvUiComboBoxState_;

/* ==== Property & String Helpers ============================================================== */

static bool lnv_wcb_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return false;
}

static int32_t lnv_wcb_int_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, int32_t fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_INT32) return v.u.i;
    }
    return fallback;
}

static float lnv_wcb_max_drop_h_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_MAX_DROPDOWN_HEIGHT);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_LENGTH && v.u.length.value > 0.0f) return v.u.length.value;
    }
    return 280.0f;
}

static const char *lnv_wcb_str_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, size_t *out_len)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING) {
            if (out_len != NULL) *out_len = v.u.str.len;
            return v.u.str.ptr != NULL ? v.u.str.ptr : "";
        }
    }
    if (out_len != NULL) *out_len = 0u;
    return "";
}

static uint32_t lnv_wcb_total_count_(const LnvUiComboBoxState_ *st)
{
    uint32_t c = st->item_count;
    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->count != NULL) {
        c = st->model->vtbl->count(st->model);
    }
    return (c > (uint32_t)INT32_MAX) ? (uint32_t)INT32_MAX : c;
}

static const char *lnv_wcb_item_text_(const LnvUiComboBoxState_ *st, uint32_t index,
                                      LnvStrBuf *scratch, size_t *out_len)
{
    if (st->model != NULL) {
        if (st->format_item != NULL && scratch != NULL) {
            lnv_strbuf_clear(scratch);
            if (st->format_item(st->format_user, st->model, index, scratch) == LNV_OK) {
                if (out_len != NULL) *out_len = scratch->len;
                return scratch->data != NULL ? scratch->data : "";
            }
        }
        if (out_len != NULL) *out_len = 0u;
        return "";
    }
    if (index < st->item_count) {
        if (out_len != NULL) *out_len = st->item_lens[index];
        return st->items[index];
    }
    if (out_len != NULL) *out_len = 0u;
    return "";
}

static bool lnv_wcb_matches_filter_(const LnvUiComboBoxState_ *st, const char *txt, size_t len)
{
    size_t i;
    if (st->filter_len == 0u) return true;
    if (len < st->filter_len) return false;
    for (i = 0u; i < st->filter_len; ++i) {
        char a = txt[i];
        char b = st->filter_buf[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) return false;
    }
    return true;
}

static void lnv_wcb_clear_items_(const LnvAllocator *alloc, LnvUiComboBoxState_ *st)
{
    uint32_t i;
    if (st->items != NULL) {
        for (i = 0u; i < st->item_count; ++i) {
            if (st->items[i] != NULL) lnv_free(alloc, st->items[i], st->item_lens[i] + 1u, 1u);
        }
        lnv_free(alloc, st->items, (size_t)st->item_cap * sizeof(char *), LNV_ALIGNOF(char *));
        st->items = NULL;
    }
    if (st->item_lens != NULL) {
        lnv_free(alloc, st->item_lens, (size_t)st->item_cap * sizeof(size_t), LNV_ALIGNOF(size_t));
        st->item_lens = NULL;
    }
    st->item_count = 0u;
    st->item_cap = 0u;
}

static void lnv_wcb_clear_model_(LnvUiComboBoxState_ *st)
{
    if (st->model != NULL) {
        if (st->model_sub_token != 0u && st->model->vtbl != NULL && st->model->vtbl->unsubscribe != NULL) {
            st->model->vtbl->unsubscribe(st->model, st->model_sub_token);
        }
        st->model = NULL;
        st->format_item = NULL;
        st->format_user = NULL;
        st->model_sub_token = 0u;
    }
}

static LnvResult lnv_wcb_resolve_(const LnvUi *ui, LnvNode node, LnvUiComboBoxState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvUiComboBoxState_ *st;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (n->widget_id != LNV_WIDGET_COMBO_BOX) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiComboBoxState_ *)n->widget_state;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

/* ==== Selection & Popup Sync ================================================================= */

static void lnv_wcb_commit_selection_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, int32_t next_idx)
{
    uint32_t total = lnv_wcb_total_count_(st);
    bool changed;
    if (next_idx < -1) next_idx = -1;
    if (next_idx >= (int32_t)total) next_idx = (total > 0u) ? (int32_t)(total - 1u) : -1;
    changed = (next_idx != st->selected_index);
    st->selected_index = next_idx;
    st->internal_prop_write = true;
    (void)lnv_node_set_int(ui, node, LNV_PROP_SELECTED_INDEX, next_idx);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    st->internal_prop_write = false;
    if (changed) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        if (lnv_ui_get_node_(ui, node) == NULL) return;
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
    }
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
}

static void lnv_wcb_sync_open_prop_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, bool open)
{
    st->is_open = open;
    st->internal_prop_write = true;
    (void)lnv_node_set_bool(ui, node, LNV_PROP_OPEN, open);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    st->internal_prop_write = false;
    lnv_uisem_notify_state_(ui, lnv_semantic_id_node(node),
                            open ? 0u : LNV_SEM_STATE_EXPANDED,
                            open ? LNV_SEM_STATE_EXPANDED : 0u);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
}

static void lnv_wcb_on_popup_closed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWcbPopupCtx_ *ctx = (LnvWcbPopupCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    const LnvPopupClosedEventArgs *args;
    LNV_UNUSED(ui);
    if (ctx == NULL) return;
    if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) == LNV_OK) {
        args = (const LnvPopupClosedEventArgs *)ev->args;
        if (args != NULL && args->reason == LNV_POPUP_CLOSE_ESCAPE) {
            lnv_wcb_commit_selection_(ctx->ui, ctx->combo_node, st, st->pre_open_index);
        }
        lnv_wcb_sync_open_prop_(ctx->ui, ctx->combo_node, st, false);
    }
}

static void lnv_wcb_close_popup_internal_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    if (st->popup_node.id != 0u) {
        lnv_ui_close_popup(ui, st->popup_node);
    }
    if (st->is_open) lnv_wcb_sync_open_prop_(ui, node, st, false);
}

static LnvResult lnv_wcb_open_popup_internal_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t total = lnv_wcb_total_count_(st);
    float max_h, pop_h, pop_w;
    LnvPopupDesc pd;
    LnvResult r;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (st->is_open) return LNV_OK;

    if (st->popup_node.id == 0u) {
        st->popup_ctx.ui = ui;
        st->popup_ctx.combo_node = node;
        r = lnv_node_create(ui, LNV_WIDGET_PANEL, &st->popup_node);
        if (r != LNV_OK) return r;
        r = lnv_node_on(ui, st->popup_node, LNV_UI_EVENT_POPUP_CLOSED, LNV_ROUTING_DIRECT,
                        lnv_wcb_on_popup_closed_, &st->popup_ctx, NULL);
        if (r != LNV_OK) {
            lnv_node_destroy(ui, st->popup_node);
            st->popup_node.id = 0u;
            return r;
        }
        (void)lnv_node_set_float(ui, st->popup_node, LNV_PROP_CORNER_RADIUS, 4.0f);
    }

    max_h = lnv_wcb_max_drop_h_(ui, n);
    pop_h = (float)(total > 0u ? total : 1u) * LNV_WCB_ROW_HEIGHT + 8.0f;
    if (pop_h > max_h) pop_h = max_h;
    pop_w = n->layout.bounds.w > 120.0f ? n->layout.bounds.w : 180.0f;
    (void)lnv_node_set_length(ui, st->popup_node, LNV_PROP_WIDTH, lnv_length_dp(pop_w));
    (void)lnv_node_set_length(ui, st->popup_node, LNV_PROP_HEIGHT, lnv_length_dp(pop_h));

    st->pre_open_index = st->selected_index;
    st->highlighted_index = st->selected_index >= 0 ? st->selected_index : (total > 0u ? 0 : -1);
    st->popup_scroll_y = 0.0f;

    pd = lnv_popup_desc_default();
    pd.content = st->popup_node;
    pd.anchor = node;
    pd.placement = LNV_POPUP_BELOW;
    pd.offset = lnv_vec2(0.0f, 2.0f);
    pd.flags = LNV_POPUP_LIGHT_DISMISS | LNV_POPUP_NO_FOCUS;
    r = lnv_ui_open_popup(ui, &pd);
    if (r != LNV_OK) return r;
    lnv_wcb_sync_open_prop_(ui, node, st, true);
    return LNV_OK;
}

static void lnv_wcb_on_model_changed_(void *user, const LnvListChange *change)
{
    LnvWcbPopupCtx_ *ctx = (LnvWcbPopupCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    LNV_UNUSED(change);
    if (ctx == NULL) return;
    if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) == LNV_OK) {
        uint32_t total = lnv_wcb_total_count_(st);
        if (st->selected_index >= (int32_t)total) {
            lnv_wcb_commit_selection_(ctx->ui, ctx->combo_node, st, (total > 0u) ? (int32_t)(total - 1u) : -1);
        }
    }
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wcb_init_(const LnvWidgetSelf *self)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->selected_index = -1;
    st->pre_open_index = -1;
    st->highlighted_index = -1;
    return LNV_OK;
}

static void lnv_wcb_fini_(const LnvWidgetSelf *self)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    if (st == NULL) return;
    if (st->popup_node.id != 0u) {
        lnv_ui_close_popup(self->ui, st->popup_node);
        (void)lnv_node_destroy(self->ui, st->popup_node);
        st->popup_node.id = 0u;
    }
    lnv_wcb_clear_model_(st);
    lnv_wcb_clear_items_(self->ui->alloc, st);
    if (st->filter_buf != NULL) {
        lnv_free(self->ui->alloc, st->filter_buf, st->filter_cap, 1u);
        st->filter_buf = NULL;
    }
    lnv_w_text_cache_fini_(self->ui, &st->text_cache);
    lnv_w_text_cache_fini_(self->ui, &st->row_cache);
}

static LnvMeasureResult lnv_wcb_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    LNV_UNUSED(self);
    m.size.x = fmaxf(c.min_width, fminf(180.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(34.0f, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wcb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    bool hover, pressed, focused, disabled, rtl;
    LnvColor8 bg, border, fg, muted;
    LnvPaint bp, fp;
    LnvStroke bs;
    const char *disp = NULL;
    size_t disp_len = 0u;
    LnvStrBuf sb;
    if (st == NULL || n == NULL) return;

    hover = (n->states & LNV_STATE_HOVER) != 0u;
    pressed = (n->states & LNV_STATE_PRESSED) != 0u;
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    disabled = (n->states & LNV_STATE_DISABLED) != 0u;
    rtl = (n->layout_cache.direction == 2u);

    bg = lnv_w_theme_color_(self->ui, n, pressed ? "color.surfacePressed" : (hover ? "color.surfaceHover" : "color.surface"),
                            lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
    border = lnv_w_theme_color_(self->ui, n, focused ? "color.accent" : "color.border",
                                focused ? lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu) : lnv_color8(0xCBu, 0xD2u, 0xDCu, 0xFFu));
    fg = lnv_w_effective_fg_(self->ui, n);
    muted = lnv_w_color_with_alpha_(fg, 0.55f);
    if (disabled) {
        bg = lnv_w_color_with_alpha_(bg, 0.6f);
        fg = lnv_w_color_with_alpha_(fg, 0.45f);
    }

    bp = lnv_paint_solid(bg);
    fp = lnv_paint_solid(border);
    lnv_canvas_fill_rounded_rect(canvas, bounds, lnv_corner_radii(4.0f), &bp);
    memset(&bs, 0, sizeof(bs));
    bs.width = focused ? 2.0f : 1.0f;
    bs.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rounded_rect(canvas, bounds, lnv_corner_radii(4.0f), &bs, &fp);

    cr = lnv_w_content_rect_(n, bounds);
    lnv_strbuf_init(&sb, self->ui->alloc);
    if (lnv_wcb_bool_(self->ui, n, LNV_PROP_EDITABLE) && st->filter_len > 0u) {
        disp = st->filter_buf;
        disp_len = st->filter_len;
    } else if (st->selected_index >= 0 && (uint32_t)st->selected_index < lnv_wcb_total_count_(st)) {
        disp = lnv_wcb_item_text_(st, (uint32_t)st->selected_index, &sb, &disp_len);
    } else {
        disp = lnv_wcb_str_(self->ui, n, LNV_PROP_PLACEHOLDER, &disp_len);
        fg = muted;
    }

    if (disp != NULL && disp_len > 0u && cr.w > 24.0f) {
        LnvUiTextParams_ tp;
        LnvRect tr = lnv_rect(rtl ? cr.x + 20.0f : cr.x + 6.0f, cr.y + 4.0f, cr.w - 26.0f, cr.h - 8.0f);
        memset(&tp, 0, sizeof(tp));
        tp.text = disp;
        tp.text_len = disp_len;
        tp.max_width = tr.w;
        tp.max_lines = 1u;
        tp.wrap = 0u;
        tp.overflow = 1u;
        (void)lnv_w_text_cache_measure_(self->ui, n, &st->text_cache, &tp);
        lnv_w_text_cache_draw_(self->ui, canvas, &st->text_cache, lnv_vec2(tr.x, tr.y), tr, true, fg);
    }
    lnv_strbuf_destroy(&sb);

    /* Dropdown chevron on trailing side via shared vector icon renderer */
    {
        float cx = rtl ? (bounds.x + 12.0f) : (bounds.x + bounds.w - 12.0f);
        float cy = bounds.y + bounds.h * 0.5f;
        lnv_w_draw_icon_(canvas, st->is_open ? "chevron-up" : "chevron-down",
                         lnv_rect(cx - 6.0f, cy - 6.0f, 12.0f, 12.0f), fg);
    }
    lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, lnv_corner_radii(4.0f));
}

static bool lnv_wcb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t total;
    if (st == NULL || n == NULL || (n->states & LNV_STATE_DISABLED) != 0u || event == NULL) return false;
    total = lnv_wcb_total_count_(st);

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        if (st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
        else (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
        return true;
    }

    if (event->type == LNV_UI_EVENT_TEXT_INPUT && event->input != NULL && event->input->u.text.text != NULL &&
        (lnv_wcb_bool_(self->ui, n, LNV_PROP_EDITABLE) || lnv_wcb_bool_(self->ui, n, LNV_PROP_FILTERABLE))) {
        const char *ins = event->input->u.text.text;
        size_t ins_len = strlen(ins);
        size_t room = (st->filter_len < LNV_WCB_MAX_FILTER_BYTES) ? (LNV_WCB_MAX_FILTER_BYTES - st->filter_len) : 0u;
        if (ins_len > room) {
            ins_len = room;
            while (ins_len > 0u && (((uint8_t)ins[ins_len]) & 0xC0u) == 0x80u) --ins_len;
        }
        if (ins_len == 0u) return true;
        if (st->filter_len + ins_len + 1u > st->filter_cap) {
            size_t nc = st->filter_cap > 0u ? st->filter_cap * 2u : 64u;
            char *nb;
            while (nc < st->filter_len + ins_len + 1u) nc *= 2u;
            nb = (char *)lnv_alloc(self->ui->alloc, nc, 1u);
            if (nb == NULL) return true;
            if (st->filter_len > 0u) memcpy(nb, st->filter_buf, st->filter_len);
            if (st->filter_buf != NULL) lnv_free(self->ui->alloc, st->filter_buf, st->filter_cap, 1u);
            st->filter_buf = nb;
            st->filter_cap = nc;
        }
        memcpy(st->filter_buf + st->filter_len, ins, ins_len);
        st->filter_len += ins_len;
        st->filter_buf[st->filter_len] = '\0';
        /* Jump selection to first matching prefix item if any */
        {
            uint32_t i;
            LnvStrBuf sb;
            lnv_strbuf_init(&sb, self->ui->alloc);
            for (i = 0u; i < total; ++i) {
                size_t ilen = 0u;
                const char *it = lnv_wcb_item_text_(st, i, &sb, &ilen);
                if (lnv_wcb_matches_filter_(st, it, ilen)) {
                    lnv_wcb_commit_selection_(self->ui, self->node, st, (int32_t)i);
                    break;
                }
            }
            lnv_strbuf_destroy(&sb);
        }
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        if (!st->is_open && (k == LNV_KEY_SPACE || k == LNV_KEY_RETURN ||
                             (k == LNV_KEY_DOWN && (mods & LNV_MOD_ALT) != 0u))) {
            (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
            return true;
        }
        if (st->is_open && k == LNV_KEY_ESCAPE) {
            lnv_wcb_commit_selection_(self->ui, self->node, st, st->pre_open_index);
            lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            return true;
        }
        if (st->is_open && (k == LNV_KEY_RETURN || k == LNV_KEY_SPACE)) {
            lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            return true;
        }
        if (total > 0u) {
            int32_t cur = st->selected_index;
            int32_t next = cur;
            if (k == LNV_KEY_DOWN) next = (cur < (int32_t)total - 1) ? cur + 1 : (int32_t)(total - 1u);
            else if (k == LNV_KEY_UP) next = (cur > 0) ? cur - 1 : 0;
            else if (k == LNV_KEY_HOME) next = 0;
            else if (k == LNV_KEY_END) next = (int32_t)(total - 1u);
            else if (k == LNV_KEY_PAGEDOWN) next = (cur < (int32_t)total - 5) ? cur + 5 : (int32_t)(total - 1u);
            else if (k == LNV_KEY_PAGEUP) next = (cur >= 5) ? cur - 5 : 0;
            else return false;
            lnv_wcb_commit_selection_(self->ui, self->node, st, next);
            return true;
        }
    }
    return false;
}

static void lnv_wcb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiComboBoxState_ *st = (const LnvUiComboBoxState_ *)self->state;
    out->role = LNV_ROLE_COMBO_BOX;
    out->actions = LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
    if (st != NULL) {
        if (st->is_open) out->states |= LNV_SEM_STATE_EXPANDED;
        if (st->model == NULL && st->selected_index >= 0 && (uint32_t)st->selected_index < st->item_count) {
            out->value_text = st->items[st->selected_index];
        }
    }
}

static LnvResult lnv_wcb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LNV_UNUSED(arg);
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if ((n->states & LNV_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;
    if (action == LNV_SEM_ACTION_EXPAND) {
        return lnv_wcb_open_popup_internal_(self->ui, self->node, st);
    }
    if (action == LNV_SEM_ACTION_COLLAPSE) {
        lnv_wcb_close_popup_internal_(self->ui, self->node, st);
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

static void lnv_wcb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || st->internal_prop_write) return;
    if (prop == LNV_PROP_SELECTED_INDEX) {
        int32_t idx = lnv_wcb_int_(self->ui, n, LNV_PROP_SELECTED_INDEX, -1);
        uint32_t total = lnv_wcb_total_count_(st);
        if (idx < -1) idx = -1;
        if (idx >= (int32_t)total) idx = (total > 0u) ? (int32_t)(total - 1u) : -1;
        st->selected_index = idx;
    } else if (prop == LNV_PROP_OPEN) {
        bool want = lnv_wcb_bool_(self->ui, n, LNV_PROP_OPEN);
        if (want && !st->is_open) (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
        else if (!want && st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
    }
}

/* ==== Public C API (ui_pro.h) ================================================================ */

LnvResult lnv_combo_box_set_model(LnvUi *ui, LnvNode node, LnvListModel *model,
                                  LnvResult (*format_item)(void *user, const LnvListModel *model,
                                                           uint32_t index, LnvStrBuf *out),
                                  void *user)
{
    LnvUiComboBoxState_ *st = NULL;
    LnvListModel *old_model = NULL;
    uint64_t old_tok = 0ull;
    uint64_t new_tok = 0ull;
    LnvResult r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;

    /* Subscribe to the new model first so failure keeps the old model and selection intact (39#12). */
    if (model != NULL && model->vtbl != NULL && model->vtbl->subscribe != NULL) {
        LnvResult sr;
        st->model_ctx.ui = ui;
        st->model_ctx.combo_node = node;
        ui->callback_depth++;
        sr = model->vtbl->subscribe(model, lnv_wcb_on_model_changed_, &st->model_ctx, &new_tok);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) {
            if (sr == LNV_OK && model->vtbl->unsubscribe != NULL && new_tok != 0ull) {
                model->vtbl->unsubscribe(model, new_tok);
            }
            return LNV_ERR_STALE_HANDLE;
        }
        if (sr != LNV_OK) return sr;
    }

    old_model = st->model;
    old_tok = st->model_sub_token;
    st->model = model;
    st->model_sub_token = new_tok;
    st->format_item = format_item;
    st->format_user = user;

    if (old_model != NULL && old_tok != 0ull && old_model->vtbl != NULL && old_model->vtbl->unsubscribe != NULL) {
        ui->callback_depth++;
        old_model->vtbl->unsubscribe(old_model, old_tok);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        r = lnv_wcb_resolve_(ui, node, &st, NULL);
        if (r != LNV_OK) return r;
    }
    lnv_wcb_clear_items_(ui->alloc, st);
    lnv_wcb_commit_selection_(ui, node, st, -1);
    return LNV_OK;
}

LnvResult lnv_combo_box_set_items(LnvUi *ui, LnvNode node, const char *const *utf8_items, uint32_t count)
{
    LnvUiComboBoxState_ *st = NULL;
    char **new_items = NULL;
    size_t *new_lens = NULL;
    uint32_t i;
    LnvResult r;
    if (utf8_items == NULL && count > 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_WCB_MAX_ITEMS) return LNV_ERR_LIMIT_EXCEEDED;
    r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;

    if (count > 0u) {
        new_items = (char **)lnv_alloc(ui->alloc, (size_t)count * sizeof(char *), LNV_ALIGNOF(char *));
        new_lens = (size_t *)lnv_alloc(ui->alloc, (size_t)count * sizeof(size_t), LNV_ALIGNOF(size_t));
        if (new_items == NULL || new_lens == NULL) {
            if (new_items != NULL) lnv_free(ui->alloc, new_items, (size_t)count * sizeof(char *), LNV_ALIGNOF(char *));
            if (new_lens != NULL) lnv_free(ui->alloc, new_lens, (size_t)count * sizeof(size_t), LNV_ALIGNOF(size_t));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(new_items, 0, (size_t)count * sizeof(char *));
        for (i = 0u; i < count; ++i) {
            const char *s = utf8_items[i];
            size_t len;
            if (s == NULL) s = "";
            len = strlen(s);
            if (len > LNV_WCB_MAX_ITEM_BYTES || !lnv_utf8_validate(s, len, NULL)) {
                uint32_t j;
                for (j = 0u; j < i; ++j) lnv_free(ui->alloc, new_items[j], new_lens[j] + 1u, 1u);
                lnv_free(ui->alloc, new_items, (size_t)count * sizeof(char *), LNV_ALIGNOF(char *));
                lnv_free(ui->alloc, new_lens, (size_t)count * sizeof(size_t), LNV_ALIGNOF(size_t));
                return len > LNV_WCB_MAX_ITEM_BYTES ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_DATA;
            }
            new_items[i] = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
            if (new_items[i] == NULL) {
                uint32_t j;
                for (j = 0u; j < i; ++j) lnv_free(ui->alloc, new_items[j], new_lens[j] + 1u, 1u);
                lnv_free(ui->alloc, new_items, (size_t)count * sizeof(char *), LNV_ALIGNOF(char *));
                lnv_free(ui->alloc, new_lens, (size_t)count * sizeof(size_t), LNV_ALIGNOF(size_t));
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(new_items[i], s, len + 1u);
            new_lens[i] = len;
        }
    }

    lnv_wcb_clear_model_(st);
    lnv_wcb_clear_items_(ui->alloc, st);
    st->items = new_items;
    st->item_lens = new_lens;
    st->item_count = count;
    st->item_cap = count;
    if (st->selected_index >= (int32_t)count) lnv_wcb_commit_selection_(ui, node, st, -1);
    else lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_combo_box_set_open(LnvUi *ui, LnvNode node, bool open)
{
    LnvUiComboBoxState_ *st = NULL;
    LnvResult r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (open) return lnv_wcb_open_popup_internal_(ui, node, st);
    lnv_wcb_close_popup_internal_(ui, node, st);
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static const LnvWidgetCallbacks lnv_cb_combo_box_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wcb_init_, lnv_wcb_fini_, lnv_wcb_measure_, NULL, lnv_wcb_draw_,
    lnv_wcb_event_, lnv_wcb_semantics_, lnv_wcb_prop_changed_, NULL,
    NULL, NULL, lnv_wcb_sem_action_, NULL, NULL,
    NULL, NULL, NULL,
};

LnvResult lnv_ui_register_widget_combo_box(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_combo_box_, &lnv_cb_combo_box_,
                                             sizeof(LnvUiComboBoxState_),
                                             LNV_ALIGNOF(LnvUiComboBoxState_));
}
