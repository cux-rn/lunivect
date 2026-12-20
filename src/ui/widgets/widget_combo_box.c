/*
 * Lunivect UI Pro - ComboBox widget (single-select dropdown, ListView + filtered LnvListModel
 * adapter, Popup overlay, editable/filterable prefix mode with Backspace, keyboard & UIA
 * active-descendant semantics; T5-UI-05, RFC-0023 §2.2 & §11).
 * SPDX-License-Identifier: MIT
 */
#include "widget_text_edit_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_WCB_MAX_ITEMS 65536u
#define LNV_WCB_MAX_MODEL_FILTER_SCAN 262144u
#define LNV_WCB_MAX_ITEM_BYTES (1u << 20)
#define LNV_WCB_MAX_FILTER_BYTES 1024u
#define LNV_WCB_ROW_HEIGHT 32.0f
#define LNV_WCB_POPUP_PAD 2.0f
#define LNV_WCB_POPUP_BORDER_PAD (LNV_WCB_POPUP_PAD * 2.0f + 2.0f)

typedef struct LnvUiComboBoxState_ LnvUiComboBoxState_;

typedef struct LnvWcbCtx_ {
    LnvUi *ui;
    LnvNode combo_node;
} LnvWcbCtx_;

typedef struct LnvWcbRowCtx_ {
    LnvUi *ui;
    LnvNode combo_node;
    LnvNode panel_node;
    LnvNode text_node;
    uint32_t src_idx;
    uint32_t vis_row;
} LnvWcbRowCtx_;

typedef struct LnvWcbFilterModel_ {
    LnvListModel base;
    LnvUiComboBoxState_ *owner;
} LnvWcbFilterModel_;

struct LnvUiComboBoxState_ {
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

    /* Filtered index adapter for ListView (identity when filter_active == false). */
    bool filter_active;
    uint32_t *filtered_indices;
    uint32_t filtered_count;
    uint32_t filtered_cap;
    LnvWcbFilterModel_ filter_model;
    LnvListModelChangedFn filter_sub_fn;
    void *filter_sub_user;

    /* Popup overlay: Panel -> (ListView | empty-state Text). */
    LnvNode popup_node;
    LnvNode list_node;
    LnvNode empty_node;
    LnvVec row_ctxs; /* LnvWcbRowCtx_ * */
    LnvWcbCtx_ popup_ctx;
    LnvWcbCtx_ model_ctx;
    bool is_open;
    bool internal_prop_write;

    /* Cached semantic strings for model-backed values / active descendant items. */
    char *sem_value_buf;
    size_t sem_value_cap;
    char *sem_item_buf;
    size_t sem_item_cap;

    LnvUiTextCache_ text_cache;
};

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

static bool lnv_wcb_is_filter_mode_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_wcb_bool_(ui, n, LNV_PROP_EDITABLE) || lnv_wcb_bool_(ui, n, LNV_PROP_FILTERABLE);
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
        if (v.type == LNV_VALUE_LENGTH && isfinite(v.u.length.value) && v.u.length.value > 0.0f) {
            return fmaxf(LNV_WCB_ROW_HEIGHT + LNV_WCB_POPUP_BORDER_PAD, fminf(10000.0f, v.u.length.value));
        }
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
    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->count != NULL) {
        return st->model->vtbl->count(st->model);
    }
    return st->item_count;
}

static uint32_t lnv_wcb_vis_count_(const LnvUiComboBoxState_ *st)
{
    return st->filter_active ? st->filtered_count : lnv_wcb_total_count_(st);
}

static uint32_t lnv_wcb_map_row_(const LnvUiComboBoxState_ *st, uint32_t vis_row)
{
    if (!st->filter_active) {
        return (vis_row < lnv_wcb_total_count_(st)) ? vis_row : UINT32_MAX;
    }
    if (vis_row < st->filtered_count && st->filtered_indices != NULL) {
        return st->filtered_indices[vis_row];
    }
    return UINT32_MAX;
}

static uint32_t lnv_wcb_vis_row_for_src_(const LnvUiComboBoxState_ *st, uint32_t src_idx)
{
    uint32_t lo = 0u, hi;
    if (!st->filter_active) {
        return (src_idx < lnv_wcb_total_count_(st)) ? src_idx : UINT32_MAX;
    }
    if (st->filtered_indices == NULL || st->filtered_count == 0u) return UINT32_MAX;
    hi = st->filtered_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint32_t v = st->filtered_indices[mid];
        if (v == src_idx) return mid;
        if (v < src_idx) lo = mid + 1u;
        else hi = mid;
    }
    return UINT32_MAX;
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

static void lnv_wcb_store_sem_buf_(const LnvAllocator *alloc, char **buf, size_t *cap,
                                   const char *src, size_t len)
{
    size_t need = len + 1u;
    if (need > *cap) {
        size_t ncap = (*cap > 0u) ? *cap : 64u;
        char *nb;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2u) { ncap = need; break; }
            ncap *= 2u;
        }
        nb = (char *)lnv_realloc(alloc, *buf, *cap, ncap, 1u);
        if (nb == NULL) return;
        *buf = nb;
        *cap = ncap;
    }
    if (len > 0u && src != NULL) memcpy(*buf, src, len);
    (*buf)[len] = '\0';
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

/* ==== Filtered LnvListModel Adapter ========================================================== */

static uint32_t lnv_wcb_fm_count_(const LnvListModel *m)
{
    const LnvWcbFilterModel_ *fm = (const LnvWcbFilterModel_ *)m;
    if (fm == NULL || fm->owner == NULL) return 0u;
    return lnv_wcb_vis_count_(fm->owner);
}

static uint64_t lnv_wcb_fm_key_(const LnvListModel *m, uint32_t index)
{
    const LnvWcbFilterModel_ *fm = (const LnvWcbFilterModel_ *)m;
    uint32_t src;
    if (fm == NULL || fm->owner == NULL) return 0u;
    src = lnv_wcb_map_row_(fm->owner, index);
    if (src == UINT32_MAX) return 0u;
    if (fm->owner->model != NULL && fm->owner->model->vtbl != NULL &&
        fm->owner->model->vtbl->item_key != NULL) {
        return fm->owner->model->vtbl->item_key(fm->owner->model, src);
    }
    return (uint64_t)src + 1u;
}

static uint32_t lnv_wcb_fm_view_type_(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    return 0u;
}

static LnvResult lnv_wcb_fm_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user,
                                       uint64_t *out_token)
{
    LnvWcbFilterModel_ *fm = (LnvWcbFilterModel_ *)m;
    if (fm == NULL || fm->owner == NULL || fn == NULL || out_token == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    fm->owner->filter_sub_fn = fn;
    fm->owner->filter_sub_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void lnv_wcb_fm_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LnvWcbFilterModel_ *fm = (LnvWcbFilterModel_ *)m;
    if (fm == NULL || fm->owner == NULL || token != 1u) return;
    fm->owner->filter_sub_fn = NULL;
    fm->owner->filter_sub_user = NULL;
}

static const LnvListModelVtbl k_wcb_filter_model_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    lnv_wcb_fm_count_,
    lnv_wcb_fm_key_,
    lnv_wcb_fm_view_type_,
    NULL,
    lnv_wcb_fm_subscribe_,
    lnv_wcb_fm_unsubscribe_,
};

static void lnv_wcb_notify_filter_reset_(LnvUiComboBoxState_ *st)
{
    if (st->filter_sub_fn != NULL) {
        LnvListChange ch;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_RESET;
        st->filter_sub_fn(st->filter_sub_user, &ch);
    }
}

static void lnv_wcb_rebuild_filter_(LnvUi *ui, LnvUiComboBoxState_ *st)
{
    if (st->filter_len == 0u) {
        st->filter_active = false;
        st->filtered_count = 0u;
        lnv_wcb_notify_filter_reset_(st);
        return;
    }

    st->filter_active = true;
    st->filtered_count = 0u;
    {
        uint32_t total = lnv_wcb_total_count_(st);
        uint32_t scan_limit = total;
        uint32_t i;
        LnvStrBuf sb;
        if (st->model != NULL && scan_limit > LNV_WCB_MAX_MODEL_FILTER_SCAN) {
            scan_limit = LNV_WCB_MAX_MODEL_FILTER_SCAN;
        }
        lnv_strbuf_init(&sb, ui->alloc);
        for (i = 0u; i < scan_limit && st->filtered_count < LNV_WCB_MAX_ITEMS; ++i) {
            size_t ilen = 0u;
            const char *it = lnv_wcb_item_text_(st, i, &sb, &ilen);
            if (lnv_wcb_matches_filter_(st, it, ilen)) {
                if (st->filtered_count == st->filtered_cap) {
                    uint32_t nc = (st->filtered_cap > 0u) ? st->filtered_cap * 2u : 32u;
                    size_t ob = (size_t)st->filtered_cap * sizeof(uint32_t);
                    size_t nb = 0u;
                    uint32_t *arr;
                    if (nc > LNV_WCB_MAX_ITEMS) nc = LNV_WCB_MAX_ITEMS;
                    if (nc <= st->filtered_cap || lnv_mul_overflow_size((size_t)nc, sizeof(uint32_t), &nb)) {
                        break;
                    }
                    arr = (uint32_t *)lnv_realloc(ui->alloc, st->filtered_indices, ob, nb, LNV_ALIGNOF(uint32_t));
                    if (arr == NULL) break;
                    st->filtered_indices = arr;
                    st->filtered_cap = nc;
                }
                st->filtered_indices[st->filtered_count++] = i;
            }
        }
        lnv_strbuf_destroy(&sb);
    }
    lnv_wcb_notify_filter_reset_(st);
}

/* ==== Row Style & Popup Content Sync ========================================================= */

static void lnv_wcb_apply_row_style_(LnvUi *ui, LnvNode combo_node, const LnvUiComboBoxState_ *st,
                                     const LnvWcbRowCtx_ *rctx)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, combo_node);
    LnvValue bgv, fgv;
    LnvColor8 accent, fg, bg;
    if (cn == NULL || rctx == NULL || rctx->src_idx == UINT32_MAX ||
        lnv_ui_get_node_(ui, rctx->panel_node) == NULL) {
        return;
    }
    accent = lnv_w_theme_color_(ui, cn, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    fg = lnv_w_effective_fg_(ui, cn);
    if ((int32_t)rctx->src_idx == st->highlighted_index) {
        bg = lnv_w_theme_color_(ui, cn, "color.accentSubtle",
                                lnv_color8(accent.r, accent.g, accent.b, 48u));
    } else if ((int32_t)rctx->src_idx == st->selected_index) {
        bg = lnv_w_theme_color_(ui, cn, "color.surfaceHover",
                                lnv_color8(accent.r, accent.g, accent.b, 24u));
    } else {
        bg = lnv_color8(0u, 0u, 0u, 0u);
    }
    memset(&bgv, 0, sizeof(bgv));
    bgv.type = LNV_VALUE_BRUSH;
    bgv.u.brush = lnv_paint_solid(bg);
    (void)lnv_node_set(ui, rctx->panel_node, LNV_PROP_BACKGROUND, &bgv);
    if (lnv_ui_get_node_(ui, rctx->text_node) != NULL) {
        memset(&fgv, 0, sizeof(fgv));
        fgv.type = LNV_VALUE_BRUSH;
        fgv.u.brush = lnv_paint_solid(fg);
        (void)lnv_node_set(ui, rctx->text_node, LNV_PROP_FOREGROUND, &fgv);
    }
}

static void lnv_wcb_refresh_row_styles_(LnvUi *ui, LnvNode combo_node, const LnvUiComboBoxState_ *st)
{
    size_t i;
    for (i = 0u; i < st->row_ctxs.count; ++i) {
        LnvWcbRowCtx_ *rctx = *LNV_VEC_AT(&st->row_ctxs, LnvWcbRowCtx_ *, i);
        if (rctx != NULL && rctx->src_idx != UINT32_MAX) {
            lnv_wcb_apply_row_style_(ui, combo_node, st, rctx);
        }
    }
}

static void lnv_wcb_sync_popup_theme_(LnvUi *ui, const LnvUiNode_ *cn, const LnvUiComboBoxState_ *st)
{
    LnvValue bgv, brv, tv;
    LnvColor8 bg, border, fg;
    if (cn == NULL || st->popup_node.id == 0u || lnv_ui_get_node_(ui, st->popup_node) == NULL) return;
    bg = lnv_w_theme_color_(ui, cn, "color.surface.dialog",
                            lnv_w_theme_color_(ui, cn, "color.surface",
                                               lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu)));
    border = lnv_w_theme_color_(ui, cn, "color.borderStrong",
                                lnv_w_theme_color_(ui, cn, "color.border",
                                                   lnv_color8(0xCBu, 0xD2u, 0xDCu, 0xFFu)));
    fg = lnv_w_effective_fg_(ui, cn);
    memset(&bgv, 0, sizeof(bgv));
    bgv.type = LNV_VALUE_BRUSH;
    bgv.u.brush = lnv_paint_solid(bg);
    (void)lnv_node_set(ui, st->popup_node, LNV_PROP_BACKGROUND, &bgv);
    memset(&brv, 0, sizeof(brv));
    brv.type = LNV_VALUE_BRUSH;
    brv.u.brush = lnv_paint_solid(border);
    (void)lnv_node_set(ui, st->popup_node, LNV_PROP_BORDER_BRUSH, &brv);
    memset(&tv, 0, sizeof(tv));
    tv.type = LNV_VALUE_THICKNESS;
    tv.u.thickness = lnv_thickness_all(1.0f);
    (void)lnv_node_set(ui, st->popup_node, LNV_PROP_BORDER_THICKNESS, &tv);
    if (st->empty_node.id != 0u && lnv_ui_get_node_(ui, st->empty_node) != NULL) {
        LnvValue fgv;
        memset(&fgv, 0, sizeof(fgv));
        fgv.type = LNV_VALUE_BRUSH;
        fgv.u.brush = lnv_paint_solid(lnv_w_color_with_alpha_(fg, 0.6f));
        (void)lnv_node_set(ui, st->empty_node, LNV_PROP_FOREGROUND, &fgv);
    }
}

static void lnv_wcb_sync_popup_content_(LnvUi *ui, LnvNode combo_node, LnvUiComboBoxState_ *st)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, combo_node);
    uint32_t vis_count;
    float max_h, pop_h, pop_w, inner_w, inner_h;
    if (n == NULL || st->popup_node.id == 0u || lnv_ui_get_node_(ui, st->popup_node) == NULL) return;

    vis_count = lnv_wcb_vis_count_(st);
    max_h = lnv_wcb_max_drop_h_(ui, n);
    pop_h = (float)(vis_count > 0u ? vis_count : 1u) * LNV_WCB_ROW_HEIGHT + LNV_WCB_POPUP_BORDER_PAD;
    if (pop_h > max_h) pop_h = max_h;
    pop_w = n->layout.bounds.w > 120.0f ? n->layout.bounds.w : 180.0f;
    inner_w = fmaxf(40.0f, pop_w - LNV_WCB_POPUP_BORDER_PAD);
    inner_h = fmaxf(LNV_WCB_ROW_HEIGHT, pop_h - LNV_WCB_POPUP_BORDER_PAD);

    (void)lnv_node_set_length(ui, st->popup_node, LNV_PROP_WIDTH, lnv_length_dp(pop_w));
    (void)lnv_node_set_length(ui, st->popup_node, LNV_PROP_HEIGHT, lnv_length_dp(pop_h));
    if (st->list_node.id != 0u && lnv_ui_get_node_(ui, st->list_node) != NULL) {
        (void)lnv_node_set_length(ui, st->list_node, LNV_PROP_WIDTH, lnv_length_dp(inner_w));
        (void)lnv_node_set_length(ui, st->list_node, LNV_PROP_HEIGHT, lnv_length_dp(inner_h));
    }
    if (st->empty_node.id != 0u && lnv_ui_get_node_(ui, st->empty_node) != NULL) {
        (void)lnv_node_set_string(ui, st->empty_node, LNV_PROP_TEXT,
                                  lnv_ui_get_builtin_str_(ui, LNV_UI_STR_COMBO_EMPTY));
    }

    if (vis_count > 0u) {
        if (st->empty_node.id != 0u && lnv_ui_get_node_(ui, st->empty_node) != NULL &&
            lnv_ui_get_node_(ui, st->empty_node)->parent.id == st->popup_node.id) {
            lnv_uitree_detach_internal_(ui, st->empty_node);
        }
        if (st->list_node.id != 0u && lnv_ui_get_node_(ui, st->list_node) != NULL &&
            lnv_ui_get_node_(ui, st->list_node)->parent.id != st->popup_node.id) {
            (void)lnv_uitree_attach_internal_(ui, st->popup_node, st->list_node);
        }
    } else {
        if (st->list_node.id != 0u && lnv_ui_get_node_(ui, st->list_node) != NULL &&
            lnv_ui_get_node_(ui, st->list_node)->parent.id == st->popup_node.id) {
            lnv_uitree_detach_internal_(ui, st->list_node);
        }
        if (st->empty_node.id != 0u && lnv_ui_get_node_(ui, st->empty_node) != NULL &&
            lnv_ui_get_node_(ui, st->empty_node)->parent.id != st->popup_node.id) {
            (void)lnv_uitree_attach_internal_(ui, st->popup_node, st->empty_node);
        }
    }
    lnv_wcb_sync_popup_theme_(ui, n, st);
    lnv_ui_mark_node_dirty_handle_(ui, st->popup_node,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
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
    if (st->model != NULL && next_idx >= 0) {
        LnvStrBuf sb;
        size_t len = 0u;
        const char *txt;
        lnv_strbuf_init(&sb, ui->alloc);
        txt = lnv_wcb_item_text_(st, (uint32_t)next_idx, &sb, &len);
        lnv_wcb_store_sem_buf_(ui->alloc, &st->sem_value_buf, &st->sem_value_cap, txt, len);
        lnv_strbuf_destroy(&sb);
    } else if (next_idx < 0 && st->sem_value_buf != NULL) {
        st->sem_value_buf[0] = '\0';
    }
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
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK) {
        lnv_wcb_refresh_row_styles_(ui, node, st);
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
    LnvWcbCtx_ *ctx = (LnvWcbCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    LnvUi *cui;
    LnvNode cnode;
    const LnvPopupClosedEventArgs *args;
    LNV_UNUSED(ui);
    if (ctx == NULL) return;
    cui = ctx->ui;
    cnode = ctx->combo_node;
    if (lnv_wcb_resolve_(cui, cnode, &st, NULL) == LNV_OK) {
        args = (const LnvPopupClosedEventArgs *)ev->args;
        if (args != NULL && args->reason == LNV_POPUP_CLOSE_ESCAPE) {
            lnv_wcb_commit_selection_(cui, cnode, st, st->pre_open_index);
            if (lnv_wcb_resolve_(cui, cnode, &st, NULL) != LNV_OK) return;
        }
        lnv_wcb_sync_open_prop_(cui, cnode, st, false);
    }
}

static void lnv_wcb_close_popup_internal_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    if (st->popup_node.id != 0u) {
        lnv_ui_close_popup(ui, st->popup_node);
    }
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK && st->is_open) {
        lnv_wcb_sync_open_prop_(ui, node, st, false);
    }
}

/* ==== ListView Delegate & Row Callbacks ====================================================== */

static void lnv_wcb_on_row_pointer_down_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWcbRowCtx_ *rctx = (LnvWcbRowCtx_ *)user;
    LnvUi *cui;
    LnvNode cnode;
    uint32_t src_idx;
    LnvUiComboBoxState_ *st = NULL;
    LNV_UNUSED(ui);
    if (rctx == NULL || ev == NULL || ev->input == NULL || ev->input->u.pointer.button != LNV_BUTTON_LEFT) {
        return;
    }
    cui = rctx->ui;
    cnode = rctx->combo_node;
    src_idx = rctx->src_idx;
    ev->handled = true;
    if (src_idx == UINT32_MAX) return;
    if (lnv_wcb_resolve_(cui, cnode, &st, NULL) != LNV_OK) return;
    st->highlighted_index = (int32_t)src_idx;
    lnv_wcb_commit_selection_(cui, cnode, st, (int32_t)src_idx);
    if (lnv_wcb_resolve_(cui, cnode, &st, NULL) != LNV_OK) return;
    lnv_wcb_close_popup_internal_(cui, cnode, st);
    if (lnv_ui_get_node_(cui, cnode) != NULL) {
        (void)lnv_node_focus(cui, cnode, LNV_FOCUS_POINTER);
    }
}

static void lnv_wcb_on_row_pointer_enter_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWcbRowCtx_ *rctx = (LnvWcbRowCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (rctx == NULL || rctx->src_idx == UINT32_MAX) return;
    if (lnv_wcb_resolve_(rctx->ui, rctx->combo_node, &st, NULL) != LNV_OK) return;
    if (st->highlighted_index != (int32_t)rctx->src_idx) {
        st->highlighted_index = (int32_t)rctx->src_idx;
        lnv_wcb_refresh_row_styles_(rctx->ui, rctx->combo_node, st);
    }
}

static LnvWcbRowCtx_ *lnv_wcb_find_row_ctx_(const LnvUiComboBoxState_ *st, LnvNode panel_node)
{
    size_t i;
    for (i = 0u; i < st->row_ctxs.count; ++i) {
        LnvWcbRowCtx_ *rctx = *LNV_VEC_AT(&st->row_ctxs, LnvWcbRowCtx_ *, i);
        if (rctx != NULL && rctx->panel_node.id == panel_node.id) return rctx;
    }
    return NULL;
}

static LnvResult lnv_wcb_delegate_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvWcbCtx_ *ctx = (LnvWcbCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    LnvNode panel = {0u}, txt = {0u};
    LnvWcbRowCtx_ *rctx;
    LnvValue pv, ev;
    LnvResult r;
    LNV_UNUSED(view_type);
    if (ctx == NULL || out_node == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wcb_resolve_(ui, ctx->combo_node, &st, NULL);
    if (r != LNV_OK) return r;

    r = lnv_node_create(ui, LNV_WIDGET_PANEL, &panel);
    if (r != LNV_OK) return r;
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &txt);
    if (r != LNV_OK) {
        (void)lnv_node_destroy(ui, panel);
        return r;
    }
    (void)lnv_node_set_length(ui, panel, LNV_PROP_HEIGHT, lnv_length_dp(LNV_WCB_ROW_HEIGHT));
    (void)lnv_node_set_float(ui, panel, LNV_PROP_CORNER_RADIUS, 4.0f);
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(0.0f);
    (void)lnv_node_set(ui, panel, LNV_PROP_BORDER_THICKNESS, &pv);
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness(3.0f, 4.0f, 3.0f, 4.0f);
    (void)lnv_node_set(ui, panel, LNV_PROP_PADDING, &pv);

    (void)lnv_node_set_bool(ui, txt, LNV_PROP_HIT_TEST_VISIBLE, false);
    (void)lnv_node_set_int(ui, txt, LNV_PROP_MAX_LINES, 1);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_VALUE_ENUM;
    ev.u.bits = 1u; /* ellipsis */
    (void)lnv_node_set(ui, txt, LNV_PROP_TEXT_OVERFLOW, &ev);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_VALUE_ENUM;
    ev.u.bits = 1u; /* center */
    (void)lnv_node_set(ui, txt, LNV_PROP_V_ALIGN, &ev);

    r = lnv_node_append(ui, panel, txt);
    if (r != LNV_OK) {
        (void)lnv_node_destroy(ui, txt);
        (void)lnv_node_destroy(ui, panel);
        return r;
    }

    rctx = (LnvWcbRowCtx_ *)lnv_alloc(ui->alloc, sizeof(*rctx), LNV_ALIGNOF(LnvWcbRowCtx_));
    if (rctx == NULL) {
        (void)lnv_node_destroy(ui, panel);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    rctx->ui = ui;
    rctx->combo_node = ctx->combo_node;
    rctx->panel_node = panel;
    rctx->text_node = txt;
    rctx->src_idx = UINT32_MAX;
    rctx->vis_row = UINT32_MAX;

    if (lnv_vec_push(&st->row_ctxs, &rctx) != LNV_OK) {
        lnv_free(ui->alloc, rctx, sizeof(*rctx), LNV_ALIGNOF(LnvWcbRowCtx_));
        (void)lnv_node_destroy(ui, panel);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    r = lnv_node_on(ui, panel, LNV_UI_EVENT_POINTER_DOWN, LNV_ROUTING_DIRECT,
                    lnv_wcb_on_row_pointer_down_, rctx, NULL);
    if (r == LNV_OK) {
        r = lnv_node_on(ui, panel, LNV_UI_EVENT_POINTER_ENTER, LNV_ROUTING_DIRECT,
                        lnv_wcb_on_row_pointer_enter_, rctx, NULL);
    }
    if (r != LNV_OK) {
        st->row_ctxs.count--;
        lnv_free(ui->alloc, rctx, sizeof(*rctx), LNV_ALIGNOF(LnvWcbRowCtx_));
        (void)lnv_node_destroy(ui, panel);
        return r;
    }
    *out_node = panel;
    return LNV_OK;
}

static void lnv_wcb_delegate_bind_(LnvUi *ui, LnvNode item_node, const LnvListModel *model,
                                   uint32_t index, void *user)
{
    LnvWcbCtx_ *ctx = (LnvWcbCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    LnvWcbRowCtx_ *rctx;
    uint32_t src_idx;
    LnvStrBuf sb;
    size_t len = 0u;
    const char *txt;
    LNV_UNUSED(model);
    if (ctx == NULL || lnv_wcb_resolve_(ui, ctx->combo_node, &st, NULL) != LNV_OK) return;
    rctx = lnv_wcb_find_row_ctx_(st, item_node);
    if (rctx == NULL) return;
    src_idx = lnv_wcb_map_row_(st, index);
    rctx->src_idx = src_idx;
    rctx->vis_row = index;
    if (src_idx == UINT32_MAX) {
        (void)lnv_node_set_string(ui, rctx->text_node, LNV_PROP_TEXT, "");
        return;
    }
    lnv_strbuf_init(&sb, ui->alloc);
    txt = lnv_wcb_item_text_(st, src_idx, &sb, &len);
    (void)lnv_node_set_string(ui, rctx->text_node, LNV_PROP_TEXT, txt != NULL ? txt : "");
    lnv_strbuf_destroy(&sb);
    lnv_wcb_apply_row_style_(ui, ctx->combo_node, st, rctx);
}

static void lnv_wcb_delegate_unbind_(LnvUi *ui, LnvNode item_node, void *user)
{
    LnvWcbCtx_ *ctx = (LnvWcbCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    LnvWcbRowCtx_ *rctx;
    if (ctx == NULL || lnv_wcb_resolve_(ui, ctx->combo_node, &st, NULL) != LNV_OK) return;
    rctx = lnv_wcb_find_row_ctx_(st, item_node);
    if (rctx != NULL) {
        rctx->src_idx = UINT32_MAX;
        rctx->vis_row = UINT32_MAX;
    }
}

static void lnv_wcb_destroy_popup_nodes_(LnvUi *ui, LnvUiComboBoxState_ *st)
{
    size_t i;
    if (st->popup_node.id != 0u) {
        lnv_ui_close_popup(ui, st->popup_node);
    }
    if (st->list_node.id != 0u && lnv_ui_get_node_(ui, st->list_node) != NULL) {
        (void)lnv_list_view_set_delegate(ui, st->list_node, NULL);
        (void)lnv_list_view_set_model(ui, st->list_node, NULL);
        if (lnv_ui_get_node_(ui, st->list_node)->parent.id == st->popup_node.id) {
            lnv_uitree_detach_internal_(ui, st->list_node);
        }
        (void)lnv_node_destroy(ui, st->list_node);
    }
    st->list_node.id = 0u;
    if (st->empty_node.id != 0u && lnv_ui_get_node_(ui, st->empty_node) != NULL) {
        if (lnv_ui_get_node_(ui, st->empty_node)->parent.id == st->popup_node.id) {
            lnv_uitree_detach_internal_(ui, st->empty_node);
        }
        (void)lnv_node_destroy(ui, st->empty_node);
    }
    st->empty_node.id = 0u;
    if (st->popup_node.id != 0u && lnv_ui_get_node_(ui, st->popup_node) != NULL) {
        (void)lnv_node_destroy(ui, st->popup_node);
    }
    st->popup_node.id = 0u;
    for (i = 0u; i < st->row_ctxs.count; ++i) {
        LnvWcbRowCtx_ *rctx = *LNV_VEC_AT(&st->row_ctxs, LnvWcbRowCtx_ *, i);
        if (rctx != NULL) lnv_free(ui->alloc, rctx, sizeof(*rctx), LNV_ALIGNOF(LnvWcbRowCtx_));
    }
    st->row_ctxs.count = 0u;
}

static LnvResult lnv_wcb_ensure_popup_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    LnvValue pv, ev;
    LnvListViewDelegate del;
    LnvResult r;
    if (st->popup_node.id != 0u) return LNV_OK;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_LIST_VIEW) == NULL) {
        r = lnv_ui_register_widget_list_view(ui);
        if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    }
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_PANEL) == NULL ||
        lnv_uireg_class_by_id_(ui, LNV_WIDGET_LIST_VIEW) == NULL ||
        lnv_uireg_class_by_id_(ui, LNV_WIDGET_TEXT) == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }

    st->popup_ctx.ui = ui;
    st->popup_ctx.combo_node = node;
    st->filter_model.base.vtbl = &k_wcb_filter_model_vtbl_;
    st->filter_model.owner = st;

    r = lnv_node_create(ui, LNV_WIDGET_PANEL, &st->popup_node);
    if (r != LNV_OK) return r;
    r = lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &st->list_node);
    if (r != LNV_OK) {
        lnv_wcb_destroy_popup_nodes_(ui, st);
        return r;
    }
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &st->empty_node);
    if (r != LNV_OK) {
        lnv_wcb_destroy_popup_nodes_(ui, st);
        return r;
    }

    (void)lnv_node_on(ui, st->popup_node, LNV_UI_EVENT_POPUP_CLOSED, LNV_ROUTING_DIRECT,
                      lnv_wcb_on_popup_closed_, &st->popup_ctx, NULL);
    (void)lnv_node_set_float(ui, st->popup_node, LNV_PROP_CORNER_RADIUS, 6.0f);
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(LNV_WCB_POPUP_PAD);
    (void)lnv_node_set(ui, st->popup_node, LNV_PROP_PADDING, &pv);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_VALUE_ENUM;
    ev.u.bits = 1u; /* single selection */
    (void)lnv_node_set(ui, st->list_node, LNV_PROP_SELECTION_MODE, &ev);
    (void)lnv_node_set_float(ui, st->list_node, LNV_PROP_ITEM_EXTENT, LNV_WCB_ROW_HEIGHT);
    {
        LnvValue lv_zero_th, lv_bg;
        memset(&lv_zero_th, 0, sizeof(lv_zero_th));
        lv_zero_th.type = LNV_VALUE_THICKNESS;
        lv_zero_th.u.thickness = lnv_thickness_all(0.0f);
        (void)lnv_node_set(ui, st->list_node, LNV_PROP_BORDER_THICKNESS, &lv_zero_th);
        (void)lnv_node_set(ui, st->list_node, LNV_PROP_PADDING, &lv_zero_th);
        (void)lnv_node_set_float(ui, st->list_node, LNV_PROP_CORNER_RADIUS, 0.0f);
        memset(&lv_bg, 0, sizeof(lv_bg));
        lv_bg.type = LNV_VALUE_BRUSH;
        lv_bg.u.brush = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
        (void)lnv_node_set(ui, st->list_node, LNV_PROP_BACKGROUND, &lv_bg);
    }

    del = lnv_list_view_delegate_default();
    del.create_item = lnv_wcb_delegate_create_;
    del.bind_item = lnv_wcb_delegate_bind_;
    del.unbind_item = lnv_wcb_delegate_unbind_;
    del.user = &st->popup_ctx;
    r = lnv_list_view_set_delegate(ui, st->list_node, &del);
    if (r == LNV_OK) r = lnv_list_view_set_model(ui, st->list_node, &st->filter_model.base);
    if (r != LNV_OK) {
        lnv_wcb_destroy_popup_nodes_(ui, st);
        return r;
    }

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_VALUE_ENUM;
    ev.u.bits = 1u; /* center */
    (void)lnv_node_set(ui, st->empty_node, LNV_PROP_TEXT_ALIGN, &ev);
    (void)lnv_node_set(ui, st->empty_node, LNV_PROP_V_ALIGN, &ev);
    (void)lnv_node_set_string(ui, st->empty_node, LNV_PROP_TEXT,
                              lnv_ui_get_builtin_str_(ui, LNV_UI_STR_COMBO_EMPTY));
    return LNV_OK;
}

static LnvResult lnv_wcb_open_popup_internal_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    uint32_t vis_count;
    LnvPopupDesc pd;
    LnvResult r;
    if (lnv_ui_get_node_(ui, node) == NULL) return LNV_ERR_STALE_HANDLE;
    if (st->is_open) return LNV_OK;

    r = lnv_wcb_ensure_popup_(ui, node, st);
    if (r != LNV_OK) return r;

    vis_count = lnv_wcb_vis_count_(st);
    st->pre_open_index = st->selected_index;
    if (st->selected_index >= 0 &&
        lnv_wcb_vis_row_for_src_(st, (uint32_t)st->selected_index) != UINT32_MAX) {
        st->highlighted_index = st->selected_index;
    } else if (vis_count > 0u) {
        uint32_t first = lnv_wcb_map_row_(st, 0u);
        st->highlighted_index = (first != UINT32_MAX) ? (int32_t)first : -1;
    } else {
        st->highlighted_index = -1;
    }

    lnv_wcb_sync_popup_content_(ui, node, st);
    if (vis_count > 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
        float max_h = cn != NULL ? lnv_wcb_max_drop_h_(ui, cn) : 280.0f;
        float pop_h = (float)vis_count * LNV_WCB_ROW_HEIGHT + LNV_WCB_POPUP_BORDER_PAD;
        float inner_h;
        uint32_t vr = (st->highlighted_index >= 0)
                          ? lnv_wcb_vis_row_for_src_(st, (uint32_t)st->highlighted_index)
                          : 0u;
        if (pop_h > max_h) pop_h = max_h;
        inner_h = fmaxf(LNV_WCB_ROW_HEIGHT, pop_h - LNV_WCB_POPUP_BORDER_PAD);
        if (vr != UINT32_MAX && (float)(vr + 1u) * LNV_WCB_ROW_HEIGHT > inner_h) {
            (void)lnv_list_view_scroll_to_index(ui, st->list_node, vr, LNV_LIST_SCROLL_END, false);
        } else {
            (void)lnv_list_view_scroll_to_index(ui, st->list_node, 0u, LNV_LIST_SCROLL_START, false);
        }
    }

    pd = lnv_popup_desc_default();
    pd.content = st->popup_node;
    pd.anchor = node;
    pd.placement = LNV_POPUP_BELOW;
    pd.offset = lnv_vec2(0.0f, 2.0f);
    pd.flags = LNV_POPUP_LIGHT_DISMISS | LNV_POPUP_NO_FOCUS;
    r = lnv_ui_open_popup(ui, &pd);
    if (r != LNV_OK) return r;
    lnv_wcb_sync_open_prop_(ui, node, st, true);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK) {
        lnv_wcb_refresh_row_styles_(ui, node, st);
    }
    return LNV_OK;
}

static void lnv_wcb_on_model_changed_(void *user, const LnvListChange *change)
{
    LnvWcbCtx_ *ctx = (LnvWcbCtx_ *)user;
    LnvUiComboBoxState_ *st = NULL;
    LNV_UNUSED(change);
    if (ctx == NULL) return;
    if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) == LNV_OK) {
        uint32_t total = lnv_wcb_total_count_(st);
        lnv_wcb_rebuild_filter_(ctx->ui, st);
        if (st->is_open) lnv_wcb_sync_popup_content_(ctx->ui, ctx->combo_node, st);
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
    st->filter_model.base.vtbl = &k_wcb_filter_model_vtbl_;
    st->filter_model.owner = st;
    lnv_vec_init(&st->row_ctxs, self->ui->alloc, sizeof(LnvWcbRowCtx_ *), LNV_ALIGNOF(LnvWcbRowCtx_ *));
    return LNV_OK;
}

static void lnv_wcb_fini_(const LnvWidgetSelf *self)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    if (st == NULL) return;
    lnv_wcb_destroy_popup_nodes_(self->ui, st);
    lnv_vec_destroy(&st->row_ctxs);
    lnv_wcb_clear_model_(st);
    lnv_wcb_clear_items_(self->ui->alloc, st);
    if (st->filtered_indices != NULL) {
        lnv_free(self->ui->alloc, st->filtered_indices, (size_t)st->filtered_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
        st->filtered_indices = NULL;
    }
    if (st->filter_buf != NULL) {
        lnv_free(self->ui->alloc, st->filter_buf, st->filter_cap, 1u);
        st->filter_buf = NULL;
    }
    if (st->sem_value_buf != NULL) {
        lnv_free(self->ui->alloc, st->sem_value_buf, st->sem_value_cap, 1u);
        st->sem_value_buf = NULL;
    }
    if (st->sem_item_buf != NULL) {
        lnv_free(self->ui->alloc, st->sem_item_buf, st->sem_item_cap, 1u);
        st->sem_item_buf = NULL;
    }
    lnv_w_text_cache_fini_(self->ui, &st->text_cache);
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

    bg = lnv_w_theme_color_(self->ui, n,
                            pressed ? "color.surfacePressed" : (hover ? "color.surfaceHover" : "color.surface"),
                            lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
    border = lnv_w_theme_color_(self->ui, n, (focused || st->is_open) ? "color.accent" : "color.border",
                                (focused || st->is_open) ? lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu)
                                                         : lnv_color8(0xCBu, 0xD2u, 0xDCu, 0xFFu));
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
    bs.width = (focused || st->is_open) ? 1.5f : 1.0f;
    bs.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rounded_rect(canvas, bounds, lnv_corner_radii(4.0f), &bs, &fp);

    cr = lnv_w_content_rect_(n, bounds);
    lnv_strbuf_init(&sb, self->ui->alloc);
    if (lnv_wcb_is_filter_mode_(self->ui, n) && st->filter_len > 0u) {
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
        lnv_w_text_cache_draw_(self->ui, canvas, &st->text_cache,
                               lnv_vec2(tr.x, tr.y + fmaxf(0.0f, (tr.h - st->text_cache.measured_h) * 0.5f)),
                               tr, true, fg);
    }
    lnv_strbuf_destroy(&sb);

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
    bool is_filter;
    uint32_t vis_count;
    if (st == NULL || n == NULL || (n->states & LNV_STATE_DISABLED) != 0u || event == NULL) return false;
    is_filter = lnv_wcb_is_filter_mode_(self->ui, n);

    if (event->type == LNV_UI_EVENT_FOCUS_LOST) {
        if (st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        bool dismissed_self = (self->ui->popup_dismiss_anchor.id == self->node.id);
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) != LNV_OK) return true;
        if (st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
        else if (!dismissed_self) (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
        return true;
    }

    if (event->type == LNV_UI_EVENT_TEXT_INPUT && event->input != NULL && event->input->u.text.text != NULL &&
        is_filter) {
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
        lnv_wcb_rebuild_filter_(self->ui, st);
        if (st->is_open) lnv_wcb_sync_popup_content_(self->ui, self->node, st);
        if (st->filtered_count > 0u) {
            uint32_t first = st->filtered_indices[0];
            st->highlighted_index = (int32_t)first;
            lnv_wcb_commit_selection_(self->ui, self->node, st, (int32_t)first);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK && st->is_open) {
                (void)lnv_list_view_scroll_to_index(self->ui, st->list_node, 0u, LNV_LIST_SCROLL_NEAREST, false);
            }
        } else {
            st->highlighted_index = -1;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;

        if (is_filter && k == LNV_KEY_BACKSPACE && st->filter_len > 0u) {
            st->filter_len = lnv_te_prev_grapheme_crlf_(st->filter_buf, st->filter_len, st->filter_len);
            st->filter_buf[st->filter_len] = '\0';
            lnv_wcb_rebuild_filter_(self->ui, st);
            if (st->is_open) lnv_wcb_sync_popup_content_(self->ui, self->node, st);
            vis_count = lnv_wcb_vis_count_(st);
            if (st->filter_len > 0u && vis_count > 0u) {
                uint32_t first = lnv_wcb_map_row_(st, 0u);
                st->highlighted_index = (first != UINT32_MAX) ? (int32_t)first : -1;
                if (first != UINT32_MAX) {
                    lnv_wcb_commit_selection_(self->ui, self->node, st, (int32_t)first);
                }
            } else if (st->filter_len == 0u) {
                st->highlighted_index = st->selected_index;
                lnv_wcb_refresh_row_styles_(self->ui, self->node, st);
            } else {
                st->highlighted_index = -1;
            }
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }

        if (!st->is_open && (k == LNV_KEY_RETURN || (k == LNV_KEY_SPACE && !is_filter) ||
                             (k == LNV_KEY_DOWN && (mods & LNV_MOD_ALT) != 0u))) {
            (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
            return true;
        }
        if (st->is_open && k == LNV_KEY_ESCAPE) {
            lnv_wcb_commit_selection_(self->ui, self->node, st, st->pre_open_index);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            }
            return true;
        }
        if (st->is_open && (k == LNV_KEY_RETURN || (k == LNV_KEY_SPACE && !is_filter))) {
            if (st->highlighted_index >= 0) {
                lnv_wcb_commit_selection_(self->ui, self->node, st, st->highlighted_index);
            }
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            }
            return true;
        }

        vis_count = lnv_wcb_vis_count_(st);
        if (vis_count > 0u) {
            int32_t cur_vis = -1;
            int32_t next_vis;
            uint32_t next_src;
            if (st->selected_index >= 0) {
                uint32_t vr = lnv_wcb_vis_row_for_src_(st, (uint32_t)st->selected_index);
                if (vr != UINT32_MAX) cur_vis = (int32_t)vr;
            } else if (st->filter_len > 0u && st->highlighted_index >= 0) {
                uint32_t vr = lnv_wcb_vis_row_for_src_(st, (uint32_t)st->highlighted_index);
                if (vr != UINT32_MAX) cur_vis = (int32_t)vr;
            }
            next_vis = cur_vis;
            if (k == LNV_KEY_DOWN) next_vis = (cur_vis + 1 < (int32_t)vis_count) ? cur_vis + 1 : (int32_t)(vis_count - 1u);
            else if (k == LNV_KEY_UP) next_vis = (cur_vis > 0) ? cur_vis - 1 : 0;
            else if (k == LNV_KEY_HOME) next_vis = 0;
            else if (k == LNV_KEY_END) next_vis = (int32_t)(vis_count - 1u);
            else if (k == LNV_KEY_PAGEDOWN) next_vis = (cur_vis + 5 < (int32_t)vis_count) ? cur_vis + 5 : (int32_t)(vis_count - 1u);
            else if (k == LNV_KEY_PAGEUP) next_vis = (cur_vis >= 5) ? cur_vis - 5 : 0;
            else return false;

            next_src = lnv_wcb_map_row_(st, (uint32_t)next_vis);
            if (next_src == UINT32_MAX) return true;
            st->highlighted_index = (int32_t)next_src;
            lnv_wcb_commit_selection_(self->ui, self->node, st, (int32_t)next_src);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK && st->is_open &&
                st->list_node.id != 0u) {
                (void)lnv_list_view_scroll_to_index(self->ui, st->list_node, (uint32_t)next_vis,
                                                    LNV_LIST_SCROLL_NEAREST, false);
            }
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
        } else if (st->model != NULL && st->selected_index >= 0 && st->sem_value_buf != NULL) {
            out->value_text = st->sem_value_buf;
        }
    }
}

static uint32_t lnv_wcb_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiComboBoxState_ *st = (const LnvUiComboBoxState_ *)self->state;
    uint32_t vis, i;
    if (st == NULL || !st->is_open) return 0u;
    vis = lnv_wcb_vis_count_(st);
    if (vis > LNV_WCB_MAX_ITEMS) vis = LNV_WCB_MAX_ITEMS;
    if (out_sub_ids != NULL) {
        for (i = 0u; i < vis && i < max; ++i) {
            out_sub_ids[i] = i + 1u;
        }
    }
    return vis;
}

static LnvResult lnv_wcb_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    uint32_t src;
    LnvStrBuf sb;
    size_t len = 0u;
    const char *txt;
    if (st == NULL || io_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (sub_id == 0u) return LNV_OK;
    if (!st->is_open) return LNV_ERR_NOT_FOUND;
    src = lnv_wcb_map_row_(st, sub_id - 1u);
    if (src == UINT32_MAX) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_LIST_ITEM;
    io_info->base.actions = LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_SELECT;
    io_info->base.states = LNV_SEM_STATE_FOCUSABLE;
    if ((int32_t)src == st->selected_index) io_info->base.states |= LNV_SEM_STATE_SELECTED;
    if ((int32_t)src == st->highlighted_index) io_info->base.states |= LNV_SEM_STATE_FOCUSED;
    if (st->model == NULL && src < st->item_count) {
        io_info->base.name = st->items[src];
    } else {
        lnv_strbuf_init(&sb, self->ui->alloc);
        txt = lnv_wcb_item_text_(st, src, &sb, &len);
        lnv_wcb_store_sem_buf_(self->ui->alloc, &st->sem_item_buf, &st->sem_item_cap, txt, len);
        lnv_strbuf_destroy(&sb);
        io_info->base.name = st->sem_item_buf != NULL ? st->sem_item_buf : "";
    }
    return LNV_OK;
}

static uint32_t lnv_wcb_sem_focused_sub_id_(const LnvWidgetSelf *self)
{
    const LnvUiComboBoxState_ *st = (const LnvUiComboBoxState_ *)self->state;
    uint32_t vr;
    if (st == NULL || !st->is_open || st->highlighted_index < 0) return 0u;
    vr = lnv_wcb_vis_row_for_src_(st, (uint32_t)st->highlighted_index);
    if (vr == UINT32_MAX || vr >= LNV_WCB_MAX_ITEMS) return 0u;
    return vr + 1u;
}

static LnvResult lnv_wcb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LNV_UNUSED(arg);
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->states & LNV_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;
    if (sub_id == 0u) {
        if (action == LNV_SEM_ACTION_EXPAND) {
            return lnv_wcb_open_popup_internal_(self->ui, self->node, st);
        }
        if (action == LNV_SEM_ACTION_COLLAPSE) {
            lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            return LNV_OK;
        }
        return LNV_ERR_UNSUPPORTED;
    }
    if (!st->is_open) return LNV_ERR_NOT_FOUND;
    {
        uint32_t src = lnv_wcb_map_row_(st, sub_id - 1u);
        if (src == UINT32_MAX) return LNV_ERR_NOT_FOUND;
        if (action == LNV_SEM_ACTION_CLICK || action == LNV_SEM_ACTION_SELECT) {
            st->highlighted_index = (int32_t)src;
            lnv_wcb_commit_selection_(self->ui, self->node, st, (int32_t)src);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            }
            return LNV_OK;
        }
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
        st->highlighted_index = idx;
        lnv_wcb_refresh_row_styles_(self->ui, self->node, st);
    } else if (prop == LNV_PROP_OPEN) {
        bool want = lnv_wcb_bool_(self->ui, n, LNV_PROP_OPEN);
        if (want && !st->is_open) (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
        else if (!want && st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
    } else if (prop == LNV_PROP_MAX_DROPDOWN_HEIGHT && st->is_open) {
        lnv_wcb_sync_popup_content_(self->ui, self->node, st);
    }
}

/* ==== Public C API (ui_pro.h) ================================================================ */

LnvResult lnv_combo_box_set_model(LnvUi *ui, LnvNode node, LnvListModel *model,
                                  LnvResult (*format_item)(void *user, const LnvListModel *model,
                                                           uint32_t index, LnvStrBuf *out),
                                  void *user)
{
    LnvUiComboBoxState_ *st = NULL;
    LnvResult r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    ui->callback_depth++;
    lnv_wcb_clear_model_(st);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    lnv_wcb_clear_items_(ui->alloc, st);
    st->model = model;
    st->format_item = format_item;
    st->format_user = user;
    if (model != NULL && model->vtbl != NULL && model->vtbl->subscribe != NULL) {
        uint64_t tok = 0ull;
        LnvResult sr;
        st->model_ctx.ui = ui;
        st->model_ctx.combo_node = node;
        ui->callback_depth++;
        sr = model->vtbl->subscribe(model, lnv_wcb_on_model_changed_, &st->model_ctx, &tok);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) {
            if (sr == LNV_OK && model->vtbl->unsubscribe != NULL && tok != 0ull) {
                model->vtbl->unsubscribe(model, tok);
            }
            return LNV_ERR_STALE_HANDLE;
        }
        if (sr == LNV_OK) st->model_sub_token = tok;
    }
    lnv_wcb_rebuild_filter_(ui, st);
    if (st->is_open) lnv_wcb_sync_popup_content_(ui, node, st);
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
    lnv_wcb_rebuild_filter_(ui, st);
    if (st->is_open) lnv_wcb_sync_popup_content_(ui, node, st);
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
    lnv_wcb_sem_virtual_children_, lnv_wcb_sem_info_, lnv_wcb_sem_action_,
    lnv_wcb_sem_focused_sub_id_, NULL,
    NULL, NULL, NULL,
};

LnvResult lnv_ui_register_widget_combo_box(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_combo_box_, &lnv_cb_combo_box_,
                                                    sizeof(LnvUiComboBoxState_),
                                                    LNV_ALIGNOF(LnvUiComboBoxState_));
    if (r == LNV_OK && lnv_uireg_class_by_id_(ui, LNV_WIDGET_LIST_VIEW) == NULL) {
        (void)lnv_ui_register_widget_list_view(ui);
    }
    return r;
}
