/*
 * Lunivect UI Pro - ComboBox widget (single-select dropdown, ListView + filtered LnvListModel
 * adapter, Popup overlay, internal TextField for editable/filterable modes with LNV_HANDLER_PREVIEW
 * tunnel navigation, read-only KEY_DOWN prefix-jump, keyboard & UIA active-descendant semantics;
 * T5-UI-05, RFC-0023 §2.2 & §11).
 * SPDX-License-Identifier: MIT
 */
#include "widget_text_edit_common.h"
#include "../ui_late.h"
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
#define LNV_WCB_CHEVRON_W 20.0f
#define LNV_WCB_RETRY_NS_ (500ll * LNV_NS_PER_MS) /* when there was no memory for the rows */
#define LNV_WCB_RO_PREFIX_TIMEOUT_NS (800ll * LNV_NS_PER_MS)

typedef struct LnvUiComboBoxState_ LnvUiComboBoxState_;

/* What takes a text or an item for good is called from many places, and is not worth a copy in each of them. */
#if defined(_MSC_VER)
#  define LNV_WCB_ONCE_ __declspec(noinline)
#elif defined(__GNUC__)
#  define LNV_WCB_ONCE_ __attribute__((noinline))
#else
#  define LNV_WCB_ONCE_
#endif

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
    LnvUi *ui;            /* for lnv_wcb_total_count_ and the texts */
    LnvNode self_node;
    const LnvWcbExtra_ *extra; /* the box is a part of another control */
    LnvUiLate_ rows_late; /* the model has changed inside format_item, or while the box was drawn */
    LnvUiLate_ popup_width_late; /* the box got another width while its popup is open (KI-2123) */
    LnvUiLate_ fill_late;        /* there was no memory for all rows, or for the text of one */
    float popup_width;    /* width last written to popup_node */

    int32_t selected_index;
    int32_t highlighted_index;

    char *filter_buf;
    size_t filter_len;
    size_t filter_cap;

    /* Internal TextField child node (editable/filterable modes only; RFC-0023 §2.2 & §11). */
    LnvNode tf_node;
    LnvWcbCtx_ tf_ctx;
    bool internal_tf_write;
    bool tunnel_installed;

    /* What the user has begun and not confirmed is only in the input field, the highlight and the filter. So Escape has
     * nothing to restore: selected_index and editable_text are what has been confirmed or what the application has set. */
    bool user_edited_text;
    bool user_navigated_highlight;

    /* Committed editable text value (effective only when editable == true). */
    char *editable_text;
    size_t editable_text_len;
    size_t editable_text_cap;
    bool readonly_text_set; /* true if LNV_PROP_TEXT changed after selectedIndex while !editable (KI-2003) */

    /* Read-only KEY_DOWN prefix-jump buffer (never requests system text input). */
    char ro_prefix[64];
    size_t ro_prefix_len;
    int64_t ro_prefix_last_ns;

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
    LnvPropId own_write_prop; /* property this widget is writing right now; consumed before callbacks (KI-2001) */
    uint32_t value_epoch;     /* bumped when external prop_changed alters mode/text/selection */
    uint32_t source_epoch;    /* counts the lists and models that were put in: a callback may put in another one meanwhile */

    /* Cached semantic strings for model-backed values / active descendant items. */
    char *sem_value_buf;
    size_t sem_value_cap;
    char *sem_item_buf;
    size_t sem_item_cap;

    LnvUiTextCache_ text_cache;
};

/* ==== Forward Declarations =================================================================== */

static LnvResult lnv_wcb_resolve_(const LnvUi *ui, LnvNode node, LnvUiComboBoxState_ **out_st,
                                  const LnvUiNode_ **out_n);
static void lnv_wcb_sync_popup_content_(LnvUi *ui, LnvNode combo_node, LnvUiComboBoxState_ *st);
static void lnv_wcb_refresh_row_styles_(LnvUi *ui, LnvNode combo_node, const LnvUiComboBoxState_ *st);
static LnvResult lnv_wcb_open_popup_internal_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st);
static void lnv_wcb_close_popup_internal_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st);
static LnvResult lnv_wcb_sync_tf_text_(LnvUi *ui, LnvNode combo_node, LnvUiComboBoxState_ *st, const char *txt,
                                       size_t len);
/* false: no memory, nothing has changed. */
static bool lnv_wcb_commit_editable_text_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st,
                                          const char *txt, size_t len);
static void lnv_wcb_commit_selection_and_text_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st,
                                               int32_t next_idx, bool clear_filter, bool sync_tf);
static void lnv_wcb_revert_escape_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st);
static void lnv_wcb_sync_tf_current_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st);
static LnvResult lnv_wcb_items_changed_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, uint32_t first, uint32_t count);
static bool lnv_wcb_is_typing_(const LnvUi *ui, const LnvUiComboBoxState_ *st);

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

static bool lnv_wcb_is_editable_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_wcb_bool_(ui, n, LNV_PROP_EDITABLE);
}

static bool lnv_wcb_is_filterable_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_wcb_bool_(ui, n, LNV_PROP_FILTERABLE);
}

static bool lnv_wcb_is_input_mode_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_wcb_is_editable_(ui, n) || lnv_wcb_is_filterable_(ui, n);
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

static bool lnv_wcb_reserve_buf_(const LnvAllocator *alloc, char **buf, size_t *cap, size_t len)
{
    size_t need;
    if (len > LNV_WCB_MAX_ITEM_BYTES) return false;
    need = len + 1u;
    if (need > *cap) {
        size_t ncap = (*cap > 0u) ? *cap : 64u;
        char *nb;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2u) { ncap = need; break; }
            ncap *= 2u;
        }
        nb = (char *)lnv_realloc(alloc, *buf, *cap, ncap, 1u);
        if (nb == NULL) return false;
        *buf = nb;
        *cap = ncap;
    }
    return true;
}

static bool lnv_wcb_store_buf_(const LnvAllocator *alloc, char **buf, size_t *out_len, size_t *cap,
                               const char *src, size_t len)
{
    if (!lnv_wcb_reserve_buf_(alloc, buf, cap, len)) return false;
    if (len > 0u && src != NULL) memcpy(*buf, src, len);
    (*buf)[len] = '\0';
    if (out_len != NULL) *out_len = len;
    return true;
}

static bool lnv_wcb_str_eq_(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen) return false;
    if (alen == 0u) return true;
    return memcmp(a, b, alen) == 0;
}

/* Called from everywhere: inlined, the choice between items, model and `extra` is there 20 times. */
#if defined(_MSC_VER)
#  define LNV_WCB_ONCE_ __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#  define LNV_WCB_ONCE_ __attribute__((noinline))
#else
#  define LNV_WCB_ONCE_
#endif

static LNV_WCB_ONCE_ uint32_t lnv_wcb_total_count_(const LnvUiComboBoxState_ *st)
{
    uint32_t c = st->item_count;
    if (st->extra != NULL) return st->extra->count(st->extra->user);
    if (st->model != NULL && st->model->vtbl != NULL && st->model->vtbl->count != NULL) {
        lnv_ui_begin_read_only_(st->ui);
        c = st->model->vtbl->count(st->model);
        lnv_ui_end_read_only_(st->ui);
    }
    return (c > (uint32_t)INT32_MAX) ? (uint32_t)INT32_MAX : c;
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

/* The text of an item, and "" with the error of the formatter in `*out_r` if there is none */
static LNV_WCB_ONCE_ const char *lnv_wcb_item_text_or_(const LnvUiComboBoxState_ *st, uint32_t index,
                                                       LnvStrBuf *scratch, size_t *out_len, LnvResult *out_r)
{
    *out_r = LNV_OK;
    if (st->extra != NULL) return st->extra->text(st->extra->user, index, out_len);
    if (st->model != NULL) {
        /* The rows can have become fewer since the caller counted them. */
        if (st->format_item != NULL && scratch != NULL && index < lnv_wcb_total_count_(st)) {
            lnv_strbuf_clear(scratch);
            lnv_ui_begin_read_only_(st->ui);
            *out_r = st->format_item(st->format_user, st->model, index, scratch);
            lnv_ui_end_read_only_(st->ui);
            if (*out_r == LNV_OK) {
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

static const char *lnv_wcb_item_text_(const LnvUiComboBoxState_ *st, uint32_t index,
                                      LnvStrBuf *scratch, size_t *out_len)
{
    LnvResult r;
    return lnv_wcb_item_text_or_(st, index, scratch, out_len, &r);
}

static bool lnv_wcb_matches_prefix_ci_(const char *prefix, size_t plen, const char *txt, size_t tlen)
{
    size_t i;
    if (plen == 0u) return true;
    if (tlen < plen) return false;
    for (i = 0u; i < plen; ++i) {
        char a = txt[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) return false;
    }
    return true;
}

static bool lnv_wcb_matches_filter_(const LnvUiComboBoxState_ *st, uint32_t index, const char *txt, size_t len)
{
    if (st->extra != NULL) return st->extra->matches(st->extra->user, index, st->filter_buf, st->filter_len);
    return lnv_wcb_matches_prefix_ci_(st->filter_buf, st->filter_len, txt, len);
}

/* The first one of the `count` items from `first` on that has this text, or -1 */
static int32_t lnv_wcb_find_exact_match_in_(const LnvUi *ui, const LnvUiComboBoxState_ *st,
                                            const char *txt, size_t len, uint32_t first, uint32_t count)
{
    uint32_t total = lnv_wcb_total_count_(st);
    uint32_t limit = (st->model != NULL && total > LNV_WCB_MAX_MODEL_FILTER_SCAN)
                         ? LNV_WCB_MAX_MODEL_FILTER_SCAN : total;
    uint32_t i;
    LnvStrBuf sb;
    if (first >= limit) return -1;
    if (count < limit - first) limit = first + count;
    lnv_strbuf_init(&sb, ui->alloc);
    for (i = first; i < limit; ++i) {
        size_t ilen = 0u;
        const char *it = lnv_wcb_item_text_(st, i, &sb, &ilen);
        if (lnv_wcb_str_eq_(it, ilen, txt, len)) {
            lnv_strbuf_destroy(&sb);
            return (int32_t)i;
        }
    }
    lnv_strbuf_destroy(&sb);
    return -1;
}

static int32_t lnv_wcb_find_exact_match_(const LnvUi *ui, const LnvUiComboBoxState_ *st,
                                         const char *txt, size_t len)
{
    return lnv_wcb_find_exact_match_in_(ui, st, txt, len, 0u, UINT32_MAX);
}

static int32_t lnv_wcb_find_prefix_match_(const LnvUi *ui, const LnvUiComboBoxState_ *st,
                                          const char *prefix, size_t plen)
{
    uint32_t total = lnv_wcb_total_count_(st);
    uint32_t limit = (st->model != NULL && total > LNV_WCB_MAX_MODEL_FILTER_SCAN)
                         ? LNV_WCB_MAX_MODEL_FILTER_SCAN : total;
    uint32_t i;
    LnvStrBuf sb;
    if (plen == 0u) return -1;
    lnv_strbuf_init(&sb, ui->alloc);
    for (i = 0u; i < limit; ++i) {
        size_t ilen = 0u;
        const char *it = lnv_wcb_item_text_(st, i, &sb, &ilen);
        if (lnv_wcb_matches_prefix_ci_(prefix, plen, it, ilen)) {
            lnv_strbuf_destroy(&sb);
            return (int32_t)i;
        }
    }
    lnv_strbuf_destroy(&sb);
    return -1;
}

static const char *lnv_wcb_current_display_text_(const LnvUi *ui, const LnvUiNode_ *n,
                                                 const LnvUiComboBoxState_ *st, LnvStrBuf *sb,
                                                 size_t *out_len)
{
    if (lnv_wcb_is_editable_(ui, n)) {
        if (out_len != NULL) *out_len = st->editable_text_len;
        return st->editable_text != NULL ? st->editable_text : "";
    }
    if (st->selected_index >= 0 && (uint32_t)st->selected_index < lnv_wcb_total_count_(st)) {
        return lnv_wcb_item_text_(st, (uint32_t)st->selected_index, sb, out_len);
    }
    if (out_len != NULL) *out_len = 0u;
    return "";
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
    LnvListModel *model = st->model;
    const uint64_t token = st->model_sub_token;
    st->model = NULL;
    st->format_item = NULL;
    st->format_user = NULL;
    st->model_sub_token = 0u;
    /* The application can set another model in this call. */
    if (model != NULL && token != 0u && model->vtbl != NULL && model->vtbl->unsubscribe != NULL) {
        model->vtbl->unsubscribe(model, token);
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

/* The rows are made again when there may be memory for them; not in every update, so that an application with nothing to do sleeps. */
static void lnv_wcb_fill_later_(LnvUi *ui, LnvUiComboBoxState_ *st)
{
    lnv_ui_late_at_(ui, &st->fill_late, lnv_ui_deadline_add_(ui->has_frame ? ui->frame.time_ns : 0, LNV_WCB_RETRY_NS_));
}

static void lnv_wcb_rebuild_filter_(LnvUi *ui, LnvUiComboBoxState_ *st)
{
    bool is_short = false;
    lnv_ui_late_forget_(ui, &st->fill_late);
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
            LnvResult r;
            const char *it = lnv_wcb_item_text_or_(st, i, &sb, &ilen, &r);
            if (r == LNV_ERR_OUT_OF_MEMORY) {
                is_short = true;
            } else if (lnv_wcb_matches_filter_(st, i, it, ilen)) {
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
                    if (arr == NULL) {
                        is_short = true;
                        break;
                    }
                    st->filtered_indices = arr;
                    st->filtered_cap = nc;
                }
                st->filtered_indices[st->filtered_count++] = i;
            }
        }
        lnv_strbuf_destroy(&sb);
    }
    if (is_short) lnv_wcb_fill_later_(ui, st);
    lnv_wcb_notify_filter_reset_(st);
}

static void lnv_wcb_clear_filter_(LnvUi *ui, LnvUiComboBoxState_ *st)
{
    if (st->filter_len == 0u && !st->filter_active) return;
    st->filter_len = 0u;
    if (st->filter_buf != NULL) st->filter_buf[0] = '\0';
    lnv_wcb_rebuild_filter_(ui, st);
}

/* ==== Internal TextField Child Node (Editable / Filterable Modes) ============================ */

static LnvResult lnv_wcb_sync_tf_text_(LnvUi *ui, LnvNode combo_node, LnvUiComboBoxState_ *st, const char *txt,
                                       size_t len)
{
    char *tmp = NULL;
    const char *val = "";
    LnvResult r;
    if (st->tf_node.id == 0u || lnv_ui_get_node_(ui, st->tf_node) == NULL) return LNV_OK;
    if (len > 0u && txt != NULL) {
        if (txt[len] == '\0') {
            val = txt;
        } else {
            tmp = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
            if (tmp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(tmp, txt, len);
            tmp[len] = '\0';
            val = tmp;
        }
    }
    st->internal_tf_write = true;
    r = lnv_node_set_string(ui, st->tf_node, LNV_PROP_TEXT, val);
    if (tmp != NULL) lnv_free(ui->alloc, tmp, len + 1u, 1u);
    if (lnv_wcb_resolve_(ui, combo_node, &st, NULL) == LNV_OK) {
        st->internal_tf_write = false;
    }
    return r;
}

static LnvResult lnv_wcb_sync_tf_placeholder_(LnvUi *ui, const LnvUiNode_ *cn, LnvUiComboBoxState_ *st)
{
    size_t plen = 0u;
    const char *ph;
    LnvResult r;
    if (cn == NULL || st->tf_node.id == 0u || lnv_ui_get_node_(ui, st->tf_node) == NULL) return LNV_OK;
    ph = lnv_wcb_str_(ui, cn, LNV_PROP_PLACEHOLDER, &plen);
    st->internal_tf_write = true;
    r = lnv_node_set_string(ui, st->tf_node, LNV_PROP_PLACEHOLDER, ph != NULL ? ph : "");
    st->internal_tf_write = false;
    return r;
}

static LnvResult lnv_wcb_sync_tf_padding_(LnvUi *ui, const LnvUiNode_ *cn, const LnvUiComboBoxState_ *st)
{
    LnvValue pv;
    bool rtl;
    if (cn == NULL || st->tf_node.id == 0u || lnv_ui_get_node_(ui, st->tf_node) == NULL) return LNV_OK;
    rtl = (cn->layout_cache.direction == 2u);
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = rtl ? lnv_thickness(2.0f, 2.0f, 6.0f, 2.0f) : lnv_thickness(6.0f, 2.0f, 2.0f, 2.0f);
    return lnv_node_set(ui, st->tf_node, LNV_PROP_PADDING, &pv);
}

static LnvResult lnv_wcb_sync_tf_tab_index_(LnvUi *ui, const LnvUiNode_ *cn, const LnvUiComboBoxState_ *st)
{
    if (st->tf_node.id == 0u || cn == NULL || lnv_ui_get_node_(ui, st->tf_node) == NULL) return LNV_OK;
    return lnv_node_set_int(ui, st->tf_node, LNV_PROP_TAB_INDEX, lnv_wcb_int_(ui, cn, LNV_PROP_TAB_INDEX, 0));
}

static LnvResult lnv_wcb_own_set_int_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, LnvPropId prop, int32_t v)
{
    LnvPropId prev = st->own_write_prop;
    LnvResult r;
    st->own_write_prop = prop;
    r = lnv_node_set_int(ui, node, prop, v);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK && st->own_write_prop == prop) {
        st->own_write_prop = prev;
    }
    return r;
}

static LnvResult lnv_wcb_own_set_bool_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, LnvPropId prop, bool v)
{
    LnvPropId prev = st->own_write_prop;
    LnvResult r;
    st->own_write_prop = prop;
    r = lnv_node_set_bool(ui, node, prop, v);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK && st->own_write_prop == prop) {
        st->own_write_prop = prev;
    }
    return r;
}

static LnvResult lnv_wcb_own_set_string_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, LnvPropId prop, const char *s)
{
    LnvPropId prev = st->own_write_prop;
    LnvResult r;
    st->own_write_prop = prop;
    r = lnv_node_set_string(ui, node, prop, s);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK && st->own_write_prop == prop) {
        st->own_write_prop = prev;
    }
    return r;
}

static LNV_WCB_ONCE_ void lnv_wcb_commit_from_open_(LnvUi *ui, LnvNode cnode, LnvUiComboBoxState_ *st, bool close_popup)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cnode);
    bool editable, filterable;
    if (cn == NULL || st == NULL) return;
    editable = lnv_wcb_is_editable_(ui, cn);
    filterable = lnv_wcb_is_filterable_(ui, cn);

    if (editable) {
        if (st->user_navigated_highlight && st->highlighted_index >= 0) {
            int32_t pick = st->highlighted_index;
            st->user_edited_text = false;
            st->user_navigated_highlight = false;
            lnv_wcb_commit_selection_and_text_(ui, cnode, st, pick, true, true);
        } else if (st->user_edited_text && st->tf_node.id != 0u &&
                   lnv_ui_get_node_(ui, st->tf_node) != NULL) {
            size_t tlen = 0u;
            const char *txt = lnv_wcb_str_(ui, lnv_ui_get_node_(ui, st->tf_node), LNV_PROP_TEXT, &tlen);
            char *copy = NULL;
            if (tlen > 0u) {
                copy = (char *)lnv_alloc(ui->alloc, tlen + 1u, 1u);
                if (copy != NULL) {
                    memcpy(copy, txt, tlen);
                    copy[tlen] = '\0';
                }
            }
            if (tlen == 0u || copy != NULL) { /* else not an empty text: what the user has typed stays, to be confirmed again */
                st->user_edited_text = false;
                st->user_navigated_highlight = false;
                lnv_wcb_clear_filter_(ui, st);
                if (!lnv_wcb_commit_editable_text_(ui, cnode, st, copy != NULL ? copy : "", tlen)) st->user_edited_text = true;
            }
            if (copy != NULL) lnv_free(ui->alloc, copy, tlen + 1u, 1u);
        } else {
            st->user_edited_text = false;
            st->user_navigated_highlight = false;
            lnv_wcb_clear_filter_(ui, st);
        }
    } else if (filterable) {
        int32_t pick = st->selected_index;
        bool should_commit = false;
        if ((st->user_edited_text || st->user_navigated_highlight) &&
            st->highlighted_index >= 0 && lnv_wcb_vis_count_(st) > 0u) {
            pick = st->highlighted_index;
            should_commit = true;
        }
        st->user_edited_text = false;
        st->user_navigated_highlight = false;
        if (should_commit) {
            lnv_wcb_commit_selection_and_text_(ui, cnode, st, pick, true, true);
        } else {
            LnvStrBuf sb;
            size_t slen = 0u;
            const char *stxt;
            lnv_wcb_clear_filter_(ui, st);
            lnv_strbuf_init(&sb, ui->alloc);
            stxt = lnv_wcb_current_display_text_(ui, cn, st, &sb, &slen);
            (void)lnv_wcb_sync_tf_text_(ui, cnode, st, stxt, slen);
            lnv_strbuf_destroy(&sb);
        }
    }

    if (close_popup && lnv_wcb_resolve_(ui, cnode, &st, NULL) == LNV_OK && st->is_open) {
        lnv_wcb_close_popup_internal_(ui, cnode, st);
    }
    if (lnv_wcb_resolve_(ui, cnode, &st, NULL) == LNV_OK) {
        (void)lnv_wcb_items_changed_(ui, cnode, st, 0u, UINT32_MAX); /* some can have come while the user was typing */
    }
}

/* Drops what the user has typed and moved to without confirming it. */
static void lnv_wcb_revert_escape_(LnvUi *ui, LnvNode cnode, LnvUiComboBoxState_ *st)
{
    st->user_edited_text = false;
    st->user_navigated_highlight = false;
    st->highlighted_index = st->selected_index;
    lnv_wcb_clear_filter_(ui, st);
    lnv_wcb_sync_tf_current_(ui, cnode, st);
    if (lnv_wcb_resolve_(ui, cnode, &st, NULL) == LNV_OK) {
        lnv_wcb_refresh_row_styles_(ui, cnode, st);
        (void)lnv_wcb_items_changed_(ui, cnode, st, 0u, UINT32_MAX); /* some can have come while the user was typing */
    }
    lnv_ui_mark_node_dirty_handle_(ui, cnode, LNV_UI_DIRTY_RENDER);
}

/* A copy for the handler that got `user`: that one is in the widget, and goes with it if the handler has the node destroyed. */
static const LnvWcbCtx_ *lnv_wcb_own_ctx_(const void *user, LnvWcbCtx_ *own)
{
    if (user == NULL) return NULL;
    *own = *(const LnvWcbCtx_ *)user;
    return own;
}

static void lnv_wcb_on_tf_focus_gained_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWcbCtx_ own;
    const LnvWcbCtx_ *ctx = lnv_wcb_own_ctx_(user, &own);
    LnvUiComboBoxState_ *st = NULL;
    const LnvUiNode_ *cn = NULL;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (ctx == NULL || lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, &cn) != LNV_OK) return;
    lnv_ui_mark_node_dirty_handle_(ctx->ui, ctx->combo_node, LNV_UI_DIRTY_RENDER);
}

static void lnv_wcb_on_tf_focus_lost_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWcbCtx_ own;
    const LnvWcbCtx_ *ctx = lnv_wcb_own_ctx_(user, &own);
    LnvUiComboBoxState_ *st = NULL;
    const LnvUiNode_ *cn = NULL;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (ctx == NULL || lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, &cn) != LNV_OK) return;
    /* Destruction clears focus first; discard pending text instead of committing or emitting events. */
    if ((cn->flags & LNV_UI_NODE_FLAG_TEARDOWN) != 0u) return;
    if (st->user_edited_text || st->filter_len > 0u) {
        lnv_wcb_commit_from_open_(ctx->ui, ctx->combo_node, st, true);
    } else if (st->is_open) {
        lnv_wcb_close_popup_internal_(ctx->ui, ctx->combo_node, st);
    }
    if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) == LNV_OK) { /* some can have come while it was composing */
        if (!lnv_wcb_is_typing_(ctx->ui, st)) lnv_wcb_sync_tf_current_(ctx->ui, ctx->combo_node, st);
    }
    if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) == LNV_OK) {
        (void)lnv_wcb_items_changed_(ctx->ui, ctx->combo_node, st, 0u, UINT32_MAX);
    }
    lnv_ui_mark_node_dirty_handle_(ctx->ui, ctx->combo_node, LNV_UI_DIRTY_RENDER);
}

static void lnv_wcb_on_tf_suppress_bubble_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    if (ev != NULL) ev->handled = true;
}

static void lnv_wcb_on_tf_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWcbCtx_ own;
    const LnvWcbCtx_ *ctx = lnv_wcb_own_ctx_(user, &own);
    LnvUiComboBoxState_ *st = NULL;
    const LnvUiNode_ *cn = NULL;
    const LnvUiNode_ *tfn = NULL;
    bool filterable;
    size_t tlen = 0u;
    const char *txt;
    LNV_UNUSED(ui);
    if (ev != NULL) ev->handled = true; /* Prevent internal TextField CHANGE from leaking as ComboBox onChange. */
    if (ctx == NULL || lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, &cn) != LNV_OK) return;
    if (st->internal_tf_write) return;
    tfn = lnv_ui_get_node_(ctx->ui, st->tf_node);
    if (tfn == NULL) return;

    filterable = lnv_wcb_is_filterable_(ctx->ui, cn);
    txt = lnv_wcb_str_(ctx->ui, tfn, LNV_PROP_TEXT, &tlen);
    st->user_edited_text = true;
    st->user_navigated_highlight = false;

    if (filterable) {
        size_t flen = tlen;
        if (flen > LNV_WCB_MAX_FILTER_BYTES) {
            flen = LNV_WCB_MAX_FILTER_BYTES;
            while (flen > 0u && (((uint8_t)txt[flen]) & 0xC0u) == 0x80u) --flen;
        }
        if (flen > 0u) {
            (void)lnv_wcb_store_buf_(ctx->ui->alloc, &st->filter_buf, &st->filter_len,
                                     &st->filter_cap, txt, flen);
        } else {
            st->filter_len = 0u;
            if (st->filter_buf != NULL) st->filter_buf[0] = '\0';
        }
        lnv_wcb_rebuild_filter_(ctx->ui, st);
        if (!st->is_open) {
            (void)lnv_wcb_open_popup_internal_(ctx->ui, ctx->combo_node, st);
        } else {
            lnv_wcb_sync_popup_content_(ctx->ui, ctx->combo_node, st);
        }
        if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) != LNV_OK) return;
        if (lnv_wcb_vis_count_(st) > 0u) {
            uint32_t first = lnv_wcb_map_row_(st, 0u);
            st->highlighted_index = (first != UINT32_MAX) ? (int32_t)first : -1;
            if (st->is_open && st->list_node.id != 0u) {
                (void)lnv_list_view_scroll_to_index(ctx->ui, st->list_node, 0u, LNV_LIST_SCROLL_START, false);
            }
        } else {
            st->highlighted_index = -1;
        }
        lnv_wcb_refresh_row_styles_(ctx->ui, ctx->combo_node, st);
    } else {
        /* editable && !filterable: auto-open on typing, highlight match without committing. */
        int32_t match = lnv_wcb_find_exact_match_(ctx->ui, st, txt, tlen);
        if (match < 0) match = lnv_wcb_find_prefix_match_(ctx->ui, st, txt, tlen);
        if (!st->is_open) {
            (void)lnv_wcb_open_popup_internal_(ctx->ui, ctx->combo_node, st);
        }
        if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) != LNV_OK) return;
        st->highlighted_index = match;
        if (match >= 0 && st->is_open && st->list_node.id != 0u) {
            uint32_t vr = lnv_wcb_vis_row_for_src_(st, (uint32_t)match);
            if (vr != UINT32_MAX) {
                (void)lnv_list_view_scroll_to_index(ctx->ui, st->list_node, vr, LNV_LIST_SCROLL_NEAREST, false);
            }
        }
        lnv_wcb_refresh_row_styles_(ctx->ui, ctx->combo_node, st);
    }
}

static void lnv_wcb_move_highlight_or_select_(LnvUi *ui, LnvNode cnode, LnvUiComboBoxState_ *st,
                                              LnvKey k, bool commit_now)
{
    uint32_t vis_count = lnv_wcb_vis_count_(st);
    int32_t cur_vis = -1;
    int32_t next_vis;
    uint32_t next_src;
    if (vis_count == 0u) return;

    if (st->is_open && st->highlighted_index >= 0) {
        uint32_t vr = lnv_wcb_vis_row_for_src_(st, (uint32_t)st->highlighted_index);
        if (vr != UINT32_MAX) cur_vis = (int32_t)vr;
    } else if (st->selected_index >= 0) {
        uint32_t vr = lnv_wcb_vis_row_for_src_(st, (uint32_t)st->selected_index);
        if (vr != UINT32_MAX) cur_vis = (int32_t)vr;
    }

    next_vis = cur_vis;
    if (k == LNV_KEY_DOWN) next_vis = (cur_vis < (int32_t)(vis_count - 1u)) ? cur_vis + 1 : (int32_t)(vis_count - 1u);
    else if (k == LNV_KEY_UP) next_vis = (cur_vis > 0) ? cur_vis - 1 : 0;
    else if (k == LNV_KEY_HOME) next_vis = 0;
    else if (k == LNV_KEY_END) next_vis = (int32_t)(vis_count - 1u);
    else if (k == LNV_KEY_PAGEDOWN) next_vis = (vis_count > 5u && cur_vis < (int32_t)(vis_count - 5u)) ? cur_vis + 5 : (int32_t)(vis_count - 1u);
    else if (k == LNV_KEY_PAGEUP) next_vis = (cur_vis >= 5) ? cur_vis - 5 : 0;
    else return;

    next_src = lnv_wcb_map_row_(st, (uint32_t)next_vis);
    if (next_src == UINT32_MAX) return;
    st->highlighted_index = (int32_t)next_src;
    if (commit_now) {
        st->user_edited_text = false;
        st->user_navigated_highlight = false;
        lnv_wcb_commit_selection_and_text_(ui, cnode, st, (int32_t)next_src, false, true);
    } else {
        st->user_navigated_highlight = true;
        lnv_wcb_refresh_row_styles_(ui, cnode, st);
    }
    if (lnv_wcb_resolve_(ui, cnode, &st, NULL) == LNV_OK && st->is_open && st->list_node.id != 0u) {
        (void)lnv_list_view_scroll_to_index(ui, st->list_node, (uint32_t)next_vis,
                                            LNV_LIST_SCROLL_NEAREST, false);
    }
}

static void lnv_wcb_on_key_preview_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWcbCtx_ own;
    const LnvWcbCtx_ *ctx = lnv_wcb_own_ctx_(user, &own);
    LnvUiComboBoxState_ *st = NULL;
    const LnvUiNode_ *cn = NULL;
    LnvKey k;
    LnvKeyMods mods;
    LNV_UNUSED(ui);
    if (ctx == NULL || ev == NULL || ev->input == NULL) return;
    if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, &cn) != LNV_OK) return;
    if ((cn->states & LNV_STATE_DISABLED) != 0u) return;
    if (!lnv_wcb_is_input_mode_(ctx->ui, cn) || st->tf_node.id == 0u) return;
    if (ev->target.id != st->tf_node.id) return;

    k = ev->input->u.key.key;
    mods = ev->input->u.key.mods;

    if (!st->is_open && k == LNV_KEY_DOWN && (mods & LNV_MOD_ALT) != 0u) {
        (void)lnv_wcb_open_popup_internal_(ctx->ui, ctx->combo_node, st);
        ev->handled = true;
        return;
    }
    if (k == LNV_KEY_UP || k == LNV_KEY_DOWN || k == LNV_KEY_PAGEUP || k == LNV_KEY_PAGEDOWN) {
        if ((mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
            /* Open: move highlight only. Closed: change selection directly (RFC-0023 §11). */
            lnv_wcb_move_highlight_or_select_(ctx->ui, ctx->combo_node, st, k, !st->is_open);
            ev->handled = true;
            return;
        }
    }
    if (k == LNV_KEY_ESCAPE && (st->is_open || st->user_edited_text || st->filter_len > 0u)) {
        lnv_wcb_revert_escape_(ctx->ui, ctx->combo_node, st);
        if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) == LNV_OK && st->is_open) {
            lnv_wcb_close_popup_internal_(ctx->ui, ctx->combo_node, st);
        }
        ev->handled = true;
        return;
    }
    if (k == LNV_KEY_RETURN) {
        if (st->is_open) {
            lnv_wcb_commit_from_open_(ctx->ui, ctx->combo_node, st, true);
            ev->handled = true;
            return;
        }
        if (lnv_wcb_is_editable_(ctx->ui, cn) && st->user_edited_text) {
            lnv_wcb_commit_from_open_(ctx->ui, ctx->combo_node, st, false);
            ev->handled = true;
            return;
        }
        if (lnv_wcb_is_filterable_(ctx->ui, cn) && !lnv_wcb_is_editable_(ctx->ui, cn)) {
            (void)lnv_wcb_open_popup_internal_(ctx->ui, ctx->combo_node, st);
            ev->handled = true;
            return;
        }
    }
    if (k == LNV_KEY_TAB && (mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
        if (st->is_open || st->user_edited_text || st->filter_len > 0u) {
            lnv_wcb_commit_from_open_(ctx->ui, ctx->combo_node, st, true);
            /* Leave ev->handled = false so Tab still moves focus to the next widget. */
        }
    }
}

static void lnv_wcb_destroy_tf_(LnvUi *ui, LnvNode combo_node, LnvUiComboBoxState_ *st)
{
    if (st->tf_node.id != 0u && lnv_ui_get_node_(ui, st->tf_node) != NULL) {
        if (lnv_ui_focused(ui).id == st->tf_node.id && lnv_ui_get_node_(ui, combo_node) != NULL) {
            (void)lnv_node_focus(ui, combo_node, LNV_FOCUS_PROGRAM);
        }
        if (lnv_ui_get_node_(ui, st->tf_node) != NULL) {
            lnv_uitree_detach_internal_(ui, st->tf_node);
            (void)lnv_node_destroy(ui, st->tf_node);
        }
    }
    st->tf_node.id = 0u;
    st->user_edited_text = false;
    st->user_navigated_highlight = false;
}

/* What an editable box contains, and which item that is. */
typedef struct LnvWcbValue_ {
    char *text;
    size_t len, cap;
    int32_t index, highlight;
    bool edited;
} LnvWcbValue_;

/* Exchanges the two; once more, and all is as before. */
static void lnv_wcb_swap_value_(LnvUiComboBoxState_ *st, LnvWcbValue_ *v)
{
    const LnvWcbValue_ old = {st->editable_text, st->editable_text_len, st->editable_text_cap,
                              st->selected_index, st->highlighted_index, st->user_edited_text};
    st->editable_text = v->text;
    st->editable_text_len = v->len;
    st->editable_text_cap = v->cap;
    st->selected_index = v->index;
    st->highlighted_index = v->highlight;
    st->user_edited_text = v->edited;
    *v = old;
}

/* A new value of the application is in the box, `old` is what there was, and `r` is what writing the other property has given.
 * LNV_ERR_OUT_OF_MEMORY: nobody has been told, and the old value is back. LNV_ERR_STALE_HANDLE: a handler has destroyed the
 * node. */
static LnvResult lnv_wcb_settle_value_(LnvUi *ui, LnvNode node, LnvResult r, LnvWcbValue_ *old, LnvUiComboBoxState_ **io_st)
{
    const LnvResult alive = lnv_wcb_resolve_(ui, node, io_st, NULL);
    if (r != LNV_ERR_OUT_OF_MEMORY) r = LNV_OK;
    if (alive == LNV_OK) {
        if (r != LNV_OK) lnv_wcb_swap_value_(*io_st, old);
    }
    if (old->text != NULL) lnv_free(ui->alloc, old->text, old->cap, 1u);
    return alive != LNV_OK ? LNV_ERR_STALE_HANDLE : r;
}

/* Takes the text of the property over, and selects the item that has it. While there are no items, selectedIndex stays as it
 * is: it can have a binding to a model, and the items can still be to come (lnv_wcb_items_changed_). The input field is not
 * touched. LNV_ERR_STALE_HANDLE: a handler has destroyed the node. */
static LnvResult lnv_wcb_take_text_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ **io_st)
{
    LnvUiComboBoxState_ *st = *io_st;
    size_t len = 0u;
    const char *txt = lnv_wcb_str_(ui, lnv_ui_get_node_(ui, node), LNV_PROP_TEXT, &len);
    LnvWcbValue_ v = {NULL, 0u, 0u, -1, -1, false};
    LnvResult r = LNV_OK;
    if (!lnv_wcb_store_buf_(ui->alloc, &v.text, &v.len, &v.cap, txt, len)) {
        return len > LNV_WCB_MAX_ITEM_BYTES ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
    }
    v.index = lnv_wcb_find_exact_match_(ui, st, txt, len);
    v.highlight = v.index;
    lnv_wcb_swap_value_(st, &v);
    if (lnv_wcb_total_count_(st) > 0u) {
        r = lnv_wcb_own_set_int_(ui, node, st, LNV_PROP_SELECTED_INDEX, st->selected_index);
    }
    return lnv_wcb_settle_value_(ui, node, r, &v, io_st);
}

/* Shows in the input field, if there is one, what is selected or what the text is. */
static void lnv_wcb_sync_tf_current_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    LnvStrBuf sb;
    size_t len = 0u;
    const char *txt;
    if (cn == NULL || st->tf_node.id == 0u) return;
    lnv_strbuf_init(&sb, ui->alloc);
    txt = lnv_wcb_current_display_text_(ui, cn, st, &sb, &len);
    (void)lnv_wcb_sync_tf_text_(ui, node, st, txt, len);
    lnv_strbuf_destroy(&sb);
}

/* The user is in the middle of entering a text, perhaps with an input method that has not given any of it yet. */
static bool lnv_wcb_is_typing_(const LnvUi *ui, const LnvUiComboBoxState_ *st)
{
    return st->user_edited_text || (st->tf_node.id != 0u && lnv_uitf_is_composing_(ui, st->tf_node));
}

/* Selects the item `idx` (-1: none), as selectedIndex says; an editable box takes its text over. No event is raised.
 * LNV_ERR_STALE_HANDLE: a handler has destroyed the node. With another error nothing has changed. */
static LnvResult lnv_wcb_take_index_(LnvUi *ui, LnvNode node, int32_t idx, LnvUiComboBoxState_ **io_st)
{
    LnvUiComboBoxState_ *st = *io_st;
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    const bool editable = cn != NULL && lnv_wcb_is_editable_(ui, cn);
    LnvResult r = LNV_OK;
    LnvStrBuf sb;
    size_t len = 0u;
    const char *txt = "";
    lnv_strbuf_init(&sb, ui->alloc);
    if (idx >= 0) txt = lnv_wcb_item_text_or_(st, (uint32_t)idx, &sb, &len, &r);
    if (r != LNV_ERR_OUT_OF_MEMORY) r = LNV_OK; /* another error of the formatter: an item without a text */
    if (r == LNV_OK && editable && st->model == NULL && len > 0u) {
        r = lnv_strbuf_append(&sb, lnv_str_make(txt, len)); /* a handler can replace the items while it still reads the text */
        txt = lnv_strbuf_cstr(&sb);
    }
    if (r != LNV_OK) {
        lnv_strbuf_destroy(&sb);
        return r;
    }
    if (editable) {
        LnvWcbValue_ v = {NULL, 0u, 0u, idx, idx, false};
        if (!lnv_wcb_store_buf_(ui->alloc, &v.text, &v.len, &v.cap, txt, len)) {
            r = len > LNV_WCB_MAX_ITEM_BYTES ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
        } else {
            lnv_wcb_swap_value_(st, &v);
            r = lnv_wcb_own_set_string_(ui, node, st, LNV_PROP_TEXT, len > 0u ? txt : ""); /* not what the box keeps, for the same reason */
            r = lnv_wcb_settle_value_(ui, node, r, &v, &st);
        }
    } else {
        if (st->model != NULL && !lnv_wcb_store_buf_(ui->alloc, &st->sem_value_buf, NULL, &st->sem_value_cap, txt, len) &&
            st->sem_value_buf != NULL) {
            st->sem_value_buf[0] = '\0'; /* rather nothing than the text of another item */
        }
        st->selected_index = idx;
        st->highlighted_index = idx;
        st->user_edited_text = false;
    }
    lnv_strbuf_destroy(&sb);
    if (r != LNV_OK) return r;
    lnv_wcb_sync_tf_current_(ui, node, st);
    if (lnv_wcb_resolve_(ui, node, io_st, NULL) != LNV_OK) return LNV_ERR_STALE_HANDLE;
    lnv_wcb_refresh_row_styles_(ui, node, *io_st);
    return LNV_OK;
}

/* The items [first, first + count) are new. If nothing is selected, see whether one of them is what the box has been waiting
 * for: the item with the text of an editable box, or if that is empty the one selectedIndex names (KI-2000). If not, both
 * stay as they are; more items can come. Nothing happens while the user is typing; whoever ends that calls this again. */
static LnvResult lnv_wcb_items_changed_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, uint32_t first, uint32_t count)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    const uint32_t total = lnv_wcb_total_count_(st);
    int32_t idx, said;
    LnvResult r;
    if (cn == NULL || lnv_wcb_is_typing_(ui, st) || total == 0u) return LNV_OK;
    said = lnv_wcb_int_(ui, cn, LNV_PROP_SELECTED_INDEX, -1);
    idx = said;
    if (st->selected_index >= 0) {
        if (said <= st->selected_index) return LNV_OK;
        /* else it was past the end, and the last item has stood in for it */
    } else if (lnv_wcb_is_editable_(ui, cn) && st->editable_text_len > 0u) {
        idx = lnv_wcb_find_exact_match_in_(ui, st, st->editable_text, st->editable_text_len, first, count);
    }
    if (idx < 0 || (uint32_t)idx >= total) return LNV_OK;
    r = lnv_wcb_take_index_(ui, node, idx, &st);
    if (r != LNV_OK) return r;
    if (idx != said) {
        (void)lnv_wcb_own_set_int_(ui, node, st, LNV_PROP_SELECTED_INDEX, idx);
        if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return LNV_ERR_STALE_HANDLE;
    }
    lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

/* The selected item can have another text now, which all but an editable box show. `same`: the caller knows that it has not;
 * with a model this finds out by itself. */
static void lnv_wcb_refresh_selected_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, bool same)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    if (cn == NULL || st->selected_index < 0 || lnv_wcb_is_editable_(ui, cn)) return;
    if (st->model != NULL) {
        LnvStrBuf sb;
        size_t len = 0u;
        const char *txt, *old = st->sem_value_buf != NULL ? st->sem_value_buf : "";
        lnv_strbuf_init(&sb, ui->alloc);
        txt = lnv_wcb_item_text_(st, (uint32_t)st->selected_index, &sb, &len);
        same = lnv_wcb_str_eq_(old, strlen(old), txt, len);
        if (!same && !lnv_wcb_store_buf_(ui->alloc, &st->sem_value_buf, NULL, &st->sem_value_cap, txt, len) &&
            st->sem_value_buf != NULL) {
            st->sem_value_buf[0] = '\0';
        }
        lnv_strbuf_destroy(&sb);
    }
    /* Also with the same text: the last time the user can have been typing, or there was no memory. */
    if (!lnv_wcb_is_typing_(ui, st)) lnv_wcb_sync_tf_current_(ui, node, st);
    if (same || lnv_ui_get_node_(ui, node) == NULL) return;
    lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
}

static void lnv_wcb_forget_text_(LnvUiComboBoxState_ *st)
{
    if (st->editable_text != NULL) st->editable_text[0] = '\0';
    st->editable_text_len = 0u;
}

/* No input field: the box has the focus itself again, and its place in the order of the Tab key. */
static LnvResult lnv_wcb_drop_input_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    LnvUiNode_ *cn;
    lnv_wcb_clear_filter_(ui, st);
    lnv_wcb_destroy_tf_(ui, node, st);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return LNV_ERR_STALE_HANDLE;
    cn = lnv_ui_get_node_(ui, node);
    if (cn != NULL) cn->flags = (uint16_t)(cn->flags & ~LNV_UI_NODE_FLAG_NO_TAB);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

static LnvResult lnv_wcb_create_tf_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    const struct {
        LnvUiEventType type;
        LnvUiHandlerFn fn;
    } on[] = {{LNV_UI_EVENT_FOCUS_GAINED, lnv_wcb_on_tf_focus_gained_}, {LNV_UI_EVENT_FOCUS_LOST, lnv_wcb_on_tf_focus_lost_},
              {LNV_UI_EVENT_CHANGE, lnv_wcb_on_tf_change_}, {LNV_UI_EVENT_VALUE_CHANGED, lnv_wcb_on_tf_suppress_bubble_},
              {LNV_UI_EVENT_SUBMIT, lnv_wcb_on_tf_suppress_bubble_}};
    LnvValue v;
    LnvResult r;
    size_t i;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_TEXT_FIELD) == NULL) {
        r = lnv_ui_register_widget_text_field(ui);
        if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    }
    r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &st->tf_node);
    if (r != LNV_OK) return r;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
    r = lnv_node_set(ui, st->tf_node, LNV_PROP_BACKGROUND, &v);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    if (r == LNV_OK) r = lnv_node_set(ui, st->tf_node, LNV_PROP_BORDER_THICKNESS, &v);
    if (r == LNV_OK) r = lnv_wcb_sync_tf_padding_(ui, cn, st);
    if (r == LNV_OK) r = lnv_wcb_sync_tf_placeholder_(ui, cn, st);
    if (r == LNV_OK) r = lnv_wcb_sync_tf_tab_index_(ui, cn, st);
    st->tf_ctx.ui = ui;
    st->tf_ctx.combo_node = node;
    for (i = 0u; r == LNV_OK && i < sizeof(on) / sizeof(on[0]); ++i) {
        r = lnv_node_on(ui, st->tf_node, on[i].type, 0u, on[i].fn, &st->tf_ctx, NULL);
    }
    return r == LNV_OK ? lnv_uitree_attach_internal_(ui, node, st->tf_node) : r;
}

/* Shows in the input field what the box has: the text that it has taken over, the selected item, or else the property `text`,
 * which was set before `editable`; a layout always does so if it is bound. An editable box takes it over. `typing`: the field
 * has what the user is typing, and only this is done, to have it when the user goes back. */
static LnvResult lnv_wcb_fill_tf_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st, bool typing)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    const bool editable = lnv_wcb_is_editable_(ui, cn);
    const bool app_set_text = editable && st->readonly_text_set;
    const bool text_bind_pending = editable && lnv_uibind_is_dirty_(ui, node, LNV_PROP_TEXT);
    size_t len = 0u;
    const char *txt = "";
    LnvResult r = LNV_OK;
    if (typing && (!editable || st->editable_text_len > 0u)) return LNV_OK;
    if (editable && app_set_text) {
        /* Read-only text was written after selectedIndex: honour it over the selection (KI-2003). */
        txt = lnv_wcb_str_(ui, cn, LNV_PROP_TEXT, &len);
        if (!typing) r = lnv_wcb_sync_tf_text_(ui, node, st, txt, len);
        if (r != LNV_OK) return r;
        r = lnv_wcb_take_text_(ui, node, &st);
        if (r == LNV_ERR_STALE_HANDLE) return r;
        if (r == LNV_OK) {
            st->readonly_text_set = false;
            if (typing) st->user_edited_text = true;
        } else if (!typing) {
            lnv_wcb_sync_tf_current_(ui, node, st);
        }
        return r;
    }
    if ((!editable || st->editable_text_len == 0u) && st->selected_index >= 0 &&
        (uint32_t)st->selected_index < lnv_wcb_total_count_(st)) {
        LnvStrBuf sb;
        lnv_strbuf_init(&sb, ui->alloc);
        txt = lnv_wcb_item_text_or_(st, (uint32_t)st->selected_index, &sb, &len, &r);
        if (r != LNV_ERR_OUT_OF_MEMORY) r = LNV_OK; /* another error of the formatter: an item without a text */
        if (r == LNV_OK && editable && st->model == NULL && len > 0u) {
            r = lnv_strbuf_append(&sb, lnv_str_make(txt, len)); /* keep a copy across property/model callbacks */
            txt = lnv_strbuf_cstr(&sb);
        }
        if (r == LNV_OK && editable) {
            if (!lnv_wcb_store_buf_(ui->alloc, &st->editable_text, &st->editable_text_len, &st->editable_text_cap, txt, len) &&
                len <= LNV_WCB_MAX_ITEM_BYTES) {
                r = LNV_ERR_OUT_OF_MEMORY;
            }
        }
        if (r == LNV_OK && !typing) r = lnv_wcb_sync_tf_text_(ui, node, st, txt, len);
        if (r == LNV_OK && editable && !text_bind_pending) {
            /* Mirror the selected item's text into LNV_PROP_TEXT and any two-way binding (KI-2003). */
            r = lnv_wcb_own_set_string_(ui, node, st, LNV_PROP_TEXT, len > 0u ? txt : "");
            if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) r = LNV_ERR_STALE_HANDLE;
            else if (r != LNV_OK && r != LNV_ERR_OUT_OF_MEMORY) r = LNV_OK;
        }
        if (r == LNV_OK && !editable && st->model != NULL) { /* it can have changed when there was no memory for it */
            const char *old = st->sem_value_buf != NULL ? st->sem_value_buf : "";
            if (!lnv_wcb_str_eq_(old, strlen(old), txt, len)) {
                if (lnv_wcb_store_buf_(ui->alloc, &st->sem_value_buf, NULL, &st->sem_value_cap, txt, len)) {
                    lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
                } else if (len <= LNV_WCB_MAX_ITEM_BYTES) {
                    r = LNV_ERR_OUT_OF_MEMORY;
                }
            }
        }
        lnv_strbuf_destroy(&sb);
        return r;
    }
    if (!editable) return lnv_wcb_sync_tf_text_(ui, node, st, "", 0u);
    if (st->editable_text_len > 0u) return lnv_wcb_sync_tf_text_(ui, node, st, st->editable_text, st->editable_text_len);
    txt = lnv_wcb_str_(ui, cn, LNV_PROP_TEXT, &len); /* none: selectedIndex can be waiting for its item */
    if (!typing) r = lnv_wcb_sync_tf_text_(ui, node, st, txt, len);
    if (r != LNV_OK || len == 0u) return r;
    r = lnv_wcb_take_text_(ui, node, &st);
    if (r == LNV_ERR_STALE_HANDLE) return r;
    if (typing) st->user_edited_text = true;
    else if (r != LNV_OK) (void)lnv_wcb_sync_tf_text_(ui, node, st, "", 0u);
    return r;
}

static LnvResult lnv_wcb_make_input_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    const bool created = st->tf_node.id == 0u;
    LnvResult r = LNV_OK;
    if (!st->tunnel_installed) {
        st->tf_ctx.ui = ui;
        st->tf_ctx.combo_node = node;
        r = lnv_node_on(ui, node, LNV_UI_EVENT_KEY_DOWN, LNV_HANDLER_PREVIEW, lnv_wcb_on_key_preview_, &st->tf_ctx, NULL);
        if (r != LNV_OK) return r;
        st->tunnel_installed = true;
    }
    if (created) r = lnv_wcb_create_tf_(ui, node, st);
    if (r == LNV_OK) {
        r = lnv_wcb_fill_tf_(ui, node, st, !created && st->user_edited_text);
        if (r == LNV_OK) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
            if (cn != NULL) cn->flags |= LNV_UI_NODE_FLAG_NO_TAB;
            lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        }
    }
    return r;
}

/* An input field if the box is editable or filterable, else none. With another error than LNV_ERR_STALE_HANDLE, the node is
 * gone, it is as it was. */
static LnvResult lnv_wcb_sync_mode_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    const bool had = st != NULL && st->tf_node.id != 0u;
    LnvResult r;
    if (cn == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    if (had && !lnv_wcb_is_input_mode_(ui, cn) && lnv_ui_focused(ui).id == st->tf_node.id) {
        (void)lnv_node_focus(ui, node, LNV_FOCUS_PROGRAM); /* here, and not while the field is taken down */
        if (lnv_wcb_resolve_(ui, node, &st, &cn) != LNV_OK) return LNV_ERR_STALE_HANDLE;
        if (lnv_wcb_is_input_mode_(ui, cn)) return LNV_OK; /* a handler has made it a field again, and that is done */
    }
    r = lnv_wcb_is_input_mode_(ui, cn) ? lnv_wcb_make_input_(ui, node, st) : lnv_wcb_drop_input_(ui, node, st);
    if (lnv_wcb_resolve_(ui, node, &st, &cn) != LNV_OK) return LNV_ERR_STALE_HANDLE;
    if (r != LNV_OK) {
        if (!had) (void)lnv_wcb_drop_input_(ui, node, st);
        return r;
    }
    if (!lnv_wcb_is_editable_(ui, cn)) {
        lnv_wcb_forget_text_(st); /* it would be an old one the next time */
    }
    return LNV_OK;
}

/* ==== Row Style & Popup Content Sync ========================================================= */

static void lnv_wcb_apply_row_style_(LnvUi *ui, LnvNode combo_node, const LnvUiComboBoxState_ *st,
                                     const LnvWcbRowCtx_ *rctx)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, combo_node);
    LnvValue bgv, crv;
    LnvColor8 accent, bg;
    if (cn == NULL || rctx == NULL || rctx->src_idx == UINT32_MAX ||
        lnv_ui_get_node_(ui, rctx->panel_node) == NULL) {
        return;
    }
    accent = lnv_w_theme_color_(ui, cn, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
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
    memset(&crv, 0, sizeof(crv)); /* as an item of a menu; the popup has the corners of a Panel, which are those of a menu */
    crv.type = LNV_VALUE_CORNER_RADII;
    crv.u.radii = lnv_w_theme_radii_(ui, cn, "radius.sm", 5.0f);
    (void)lnv_node_set(ui, rctx->panel_node, LNV_PROP_CORNER_RADIUS, &crv);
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
    if (cn == NULL || st->popup_node.id == 0u || lnv_ui_get_node_(ui, st->popup_node) == NULL) return;
    lnv_w_style_popup_(ui, cn, st->popup_node);
    if (st->empty_node.id != 0u && lnv_ui_get_node_(ui, st->empty_node) != NULL) {
        (void)lnv_node_set_color(ui, st->empty_node, LNV_PROP_FOREGROUND, lnv_w_color_with_alpha_(lnv_w_effective_fg_(ui, cn), 0.6f));
    }
}

static float lnv_wcb_popup_width_(const LnvUiNode_ *n)
{
    return n->layout.bounds.w > 120.0f ? n->layout.bounds.w : 180.0f;
}

static void lnv_wcb_sync_popup_content_(LnvUi *ui, LnvNode combo_node, LnvUiComboBoxState_ *st)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, combo_node);
    uint32_t vis_count;
    float max_h, pop_h, pop_w, inner_w, inner_h;
    LnvResult wr;
    if (n == NULL || st->popup_node.id == 0u || lnv_ui_get_node_(ui, st->popup_node) == NULL) return;

    vis_count = lnv_wcb_vis_count_(st);
    max_h = lnv_wcb_max_drop_h_(ui, n);
    pop_h = (float)(vis_count > 0u ? vis_count : 1u) * LNV_WCB_ROW_HEIGHT + LNV_WCB_POPUP_BORDER_PAD;
    if (pop_h > max_h) pop_h = max_h;
    pop_w = lnv_wcb_popup_width_(n);
    inner_w = fmaxf(40.0f, pop_w - LNV_WCB_POPUP_BORDER_PAD);
    inner_h = fmaxf(LNV_WCB_ROW_HEIGHT, pop_h - LNV_WCB_POPUP_BORDER_PAD);

    wr = lnv_node_set_length(ui, st->popup_node, LNV_PROP_WIDTH, lnv_length_dp(pop_w));
    (void)lnv_node_set_length(ui, st->popup_node, LNV_PROP_HEIGHT, lnv_length_dp(pop_h));
    if (st->list_node.id != 0u && lnv_ui_get_node_(ui, st->list_node) != NULL) {
        if (lnv_node_set_length(ui, st->list_node, LNV_PROP_WIDTH, lnv_length_dp(inner_w)) != LNV_OK) {
            wr = LNV_ERR_OUT_OF_MEMORY;
        }
        (void)lnv_node_set_length(ui, st->list_node, LNV_PROP_HEIGHT, lnv_length_dp(inner_h));
    }
    if (wr == LNV_OK) st->popup_width = pop_w;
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
    lnv_uisem_notify_parts_structure_(ui, combo_node);     /* a filter has left others */
}

/* ==== Selection, Text Commit & Popup Sync ==================================================== */

static bool lnv_wcb_commit_editable_text_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st,
                                          const char *txt, size_t len)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    bool text_changed, sel_changed;
    int32_t match_idx;
    if (cn == NULL || st == NULL || !lnv_wcb_is_editable_(ui, cn)) return true;

    text_changed = !lnv_wcb_str_eq_(st->editable_text != NULL ? st->editable_text : "",
                                    st->editable_text_len, txt != NULL ? txt : "", len);
    match_idx = lnv_wcb_find_exact_match_(ui, st, txt != NULL ? txt : "", len);
    sel_changed = (match_idx != st->selected_index);

    if (!text_changed && !sel_changed) return true;

    if (!lnv_wcb_store_buf_(ui->alloc, &st->editable_text, &st->editable_text_len,
                            &st->editable_text_cap, txt != NULL ? txt : "", len)) {
        return false;
    }
    st->selected_index = match_idx;
    st->highlighted_index = match_idx;

    if (st->model != NULL && match_idx >= 0) {
        (void)lnv_wcb_store_buf_(ui->alloc, &st->sem_value_buf, NULL, &st->sem_value_cap,
                                 st->editable_text, st->editable_text_len);
    } else if (match_idx < 0 && st->sem_value_buf != NULL) {
        st->sem_value_buf[0] = '\0';
    }

    {
        uint32_t epoch = st->value_epoch;
        (void)lnv_wcb_own_set_string_(ui, node, st, LNV_PROP_TEXT, txt != NULL ? txt : ""); /* the copy of the caller: see lnv_wcb_take_index_ */
        if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return true;
        if (st->value_epoch == epoch) {
            (void)lnv_wcb_own_set_int_(ui, node, st, LNV_PROP_SELECTED_INDEX, match_idx);
            if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return true;
        }
    }

    lnv_wcb_sync_tf_current_(ui, node, st);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return true;

    if (sel_changed) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        if (lnv_ui_get_node_(ui, node) == NULL) return true;
    }
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK) {
        lnv_wcb_refresh_row_styles_(ui, node, st);
    }
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    return true;
}

static void lnv_wcb_commit_selection_and_text_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st,
                                               int32_t next_idx, bool clear_filter, bool sync_tf)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    uint32_t total = lnv_wcb_total_count_(st);
    bool editable = (cn != NULL) && lnv_wcb_is_editable_(ui, cn);
    bool sel_changed, text_changed = false;
    LnvStrBuf sb;
    size_t item_len = 0u;
    const char *item_txt = "";
    LnvWcbValue_ next_val = {NULL, 0u, 0u, 0, 0, false};
    LnvResult ir = LNV_OK;

    if (next_idx < -1) next_idx = -1;
    if (next_idx >= (int32_t)total) next_idx = (total > 0u) ? (int32_t)(total - 1u) : -1;
    sel_changed = (next_idx != st->selected_index);

    lnv_strbuf_init(&sb, ui->alloc);
    if (next_idx >= 0) {
        item_txt = lnv_wcb_item_text_or_(st, (uint32_t)next_idx, &sb, &item_len, &ir);
        if (ir == LNV_ERR_OUT_OF_MEMORY) {
            lnv_strbuf_destroy(&sb);
            return;
        }
    }

    if (editable) {
        text_changed = !lnv_wcb_str_eq_(st->editable_text != NULL ? st->editable_text : "",
                                        st->editable_text_len, item_txt, item_len);
        /* Prepare both the stable copy and the editable_text buffer before mutating selected_index (KI-1307). */
        if (item_len > 0u) {
            if (st->model == NULL) {
                if (lnv_strbuf_append(&sb, lnv_str_make(item_txt, item_len)) != LNV_OK) {
                    lnv_strbuf_destroy(&sb);
                    return;
                }
                item_txt = lnv_strbuf_cstr(&sb);
            }
            if (!lnv_wcb_store_buf_(ui->alloc, &next_val.text, &next_val.len, &next_val.cap,
                                    item_txt, item_len)) {
                lnv_strbuf_destroy(&sb);
                return;
            }
        }
        next_val.index = next_idx;
        next_val.highlight = next_idx;
        next_val.edited = false;
        lnv_wcb_swap_value_(st, &next_val);
    } else {
        st->selected_index = next_idx;
        st->highlighted_index = next_idx;
    }

    if (next_idx >= 0 && st->model != NULL) {
        (void)lnv_wcb_store_buf_(ui->alloc, &st->sem_value_buf, NULL, &st->sem_value_cap,
                                 item_txt, item_len);
    } else if (next_idx < 0 && st->sem_value_buf != NULL) {
        st->sem_value_buf[0] = '\0';
    }

    {
        uint32_t epoch = st->value_epoch;
        LnvResult pr = lnv_wcb_own_set_int_(ui, node, st, LNV_PROP_SELECTED_INDEX, next_idx);
        if (lnv_wcb_resolve_(ui, node, &st, &cn) != LNV_OK) {
            if (next_val.text != NULL) lnv_free(ui->alloc, next_val.text, next_val.cap, 1u);
            lnv_strbuf_destroy(&sb);
            return;
        }
        if (editable && pr == LNV_ERR_OUT_OF_MEMORY && st->value_epoch == epoch && next_idx >= 0) {
            lnv_wcb_swap_value_(st, &next_val);
            if (next_val.text != NULL) lnv_free(ui->alloc, next_val.text, next_val.cap, 1u);
            lnv_strbuf_destroy(&sb);
            return;
        }
        if (editable && st->value_epoch == epoch && lnv_wcb_is_editable_(ui, cn)) {
            LnvResult tr = lnv_wcb_own_set_string_(ui, node, st, LNV_PROP_TEXT,
                                                   item_len > 0u ? item_txt : "");
            if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) {
                if (next_val.text != NULL) lnv_free(ui->alloc, next_val.text, next_val.cap, 1u);
                lnv_strbuf_destroy(&sb);
                return;
            }
            if (tr == LNV_ERR_OUT_OF_MEMORY && st->value_epoch == epoch && next_idx >= 0) {
                lnv_wcb_swap_value_(st, &next_val);
                (void)lnv_wcb_own_set_int_(ui, node, st, LNV_PROP_SELECTED_INDEX, st->selected_index);
                if (next_val.text != NULL) lnv_free(ui->alloc, next_val.text, next_val.cap, 1u);
                lnv_strbuf_destroy(&sb);
                return;
            }
        }
        if (next_val.text != NULL) lnv_free(ui->alloc, next_val.text, next_val.cap, 1u);
    }

    if (clear_filter) {
        lnv_wcb_clear_filter_(ui, st);
    }

    lnv_strbuf_destroy(&sb);
    if (sync_tf) lnv_wcb_sync_tf_current_(ui, node, st); /* not item_txt: a handler can have replaced the items */

    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    if (sel_changed) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        if (lnv_ui_get_node_(ui, node) == NULL) return;
    }
    if (sel_changed || text_changed) {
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
    if (!open) lnv_ui_late_forget_(ui, &st->popup_width_late);
    (void)lnv_wcb_own_set_bool_(ui, node, st, LNV_PROP_OPEN, open);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK || st->is_open != open) return;
    if (st->extra != NULL) {
        st->extra->open_changed(st->extra->user, ui, open);
        if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK || st->is_open != open) return;
    }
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
            lnv_wcb_revert_escape_(cui, cnode, st);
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
    const LnvUiNode_ *cn = NULL;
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
    st->user_edited_text = false;
    st->user_navigated_highlight = false;
    lnv_wcb_commit_selection_and_text_(cui, cnode, st, (int32_t)src_idx, true, true);
    if (lnv_wcb_resolve_(cui, cnode, &st, NULL) != LNV_OK) return;
    lnv_wcb_close_popup_internal_(cui, cnode, st);
    if (lnv_wcb_resolve_(cui, cnode, &st, &cn) == LNV_OK) {
        LnvNode target = (lnv_wcb_is_input_mode_(cui, cn) && st->tf_node.id != 0u) ? st->tf_node : cnode;
        (void)lnv_node_focus(cui, target, LNV_FOCUS_POINTER);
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
        st->user_navigated_highlight = true;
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
    LnvSubscription pressed;
    LnvValue pv, ev;
    LnvResult r;
    LNV_UNUSED(view_type);
    if (ctx == NULL || out_node == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wcb_resolve_(ui, ctx->combo_node, &st, NULL);
    if (r != LNV_OK) return r;

    r = lnv_node_create(ui, LNV_WIDGET_PANEL, &panel);
    if (r != LNV_OK) return r;
    r = st->extra != NULL ? st->extra->row_create(st->extra->user, ui, &txt) : lnv_node_create(ui, LNV_WIDGET_TEXT, &txt);
    if (r != LNV_OK) {
        (void)lnv_node_destroy(ui, panel);
        return r;
    }
    (void)lnv_node_set_length(ui, panel, LNV_PROP_HEIGHT, lnv_length_dp(LNV_WCB_ROW_HEIGHT));
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(0.0f);
    (void)lnv_node_set(ui, panel, LNV_PROP_BORDER_THICKNESS, &pv);
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness(3.0f, 4.0f, 3.0f, 4.0f);
    (void)lnv_node_set(ui, panel, LNV_PROP_PADDING, &pv);

    (void)lnv_node_set_bool(ui, txt, LNV_PROP_HIT_TEST_VISIBLE, false);
    if (st->extra == NULL) {
        (void)lnv_node_set_int(ui, txt, LNV_PROP_MAX_LINES, 1);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_VALUE_ENUM;
        ev.u.bits = LNV_TEXT_OVERFLOW_ELLIPSIS;
        (void)lnv_node_set(ui, txt, LNV_PROP_TEXT_OVERFLOW, &ev);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_VALUE_ENUM;
        ev.u.bits = LNV_PROP_V_ALIGN_CENTER;
        (void)lnv_node_set(ui, txt, LNV_PROP_V_ALIGN, &ev);
    }

    r = lnv_node_append(ui, panel, txt);
    if (r != LNV_OK) {
        (void)lnv_node_destroy(ui, txt);
        (void)lnv_node_destroy(ui, panel);
        return r;
    }

    {
        size_t i;
        bool reused = false;
        rctx = NULL;
        for (i = 0u; i < st->row_ctxs.count; ++i) { /* reuse slots of rows ListView has destroyed */
            LnvWcbRowCtx_ *it = *LNV_VEC_AT(&st->row_ctxs, LnvWcbRowCtx_ *, i);
            if (it != NULL && lnv_ui_get_node_(ui, it->panel_node) == NULL) {
                rctx = it;
                reused = true;
                break;
            }
        }
        if (rctx == NULL) {
            rctx = (LnvWcbRowCtx_ *)lnv_alloc(ui->alloc, sizeof(*rctx), LNV_ALIGNOF(LnvWcbRowCtx_));
            if (rctx == NULL) {
                (void)lnv_node_destroy(ui, panel);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (lnv_vec_push(&st->row_ctxs, &rctx) != LNV_OK) {
                lnv_free(ui->alloc, rctx, sizeof(*rctx), LNV_ALIGNOF(LnvWcbRowCtx_));
                (void)lnv_node_destroy(ui, panel);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
        rctx->ui = ui;
        rctx->combo_node = ctx->combo_node;
        rctx->panel_node = panel;
        rctx->text_node = txt;
        rctx->src_idx = UINT32_MAX;
        rctx->vis_row = UINT32_MAX;

        r = lnv_node_on(ui, panel, LNV_UI_EVENT_POINTER_DOWN, LNV_ROUTING_DIRECT,
                        lnv_wcb_on_row_pointer_down_, rctx, &pressed);
        if (r == LNV_OK) {
            lnv_uiev_may_wait_(ui, pressed);
            r = lnv_node_on(ui, panel, LNV_UI_EVENT_POINTER_ENTER, LNV_ROUTING_DIRECT,
                            lnv_wcb_on_row_pointer_enter_, rctx, NULL);
        }
        if (r != LNV_OK) {
            if (reused) {
                rctx->panel_node.id = 0u;
                rctx->text_node.id = 0u;
                rctx->src_idx = UINT32_MAX;
                rctx->vis_row = UINT32_MAX;
            } else {
                st->row_ctxs.count--;
                lnv_free(ui->alloc, rctx, sizeof(*rctx), LNV_ALIGNOF(LnvWcbRowCtx_));
            }
            (void)lnv_node_destroy(ui, panel);
            return r;
        }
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
    LnvResult r;
    LNV_UNUSED(model);
    if (ctx == NULL || lnv_wcb_resolve_(ui, ctx->combo_node, &st, NULL) != LNV_OK) return;
    rctx = lnv_wcb_find_row_ctx_(st, item_node);
    if (rctx == NULL) return;
    src_idx = lnv_wcb_map_row_(st, index);
    rctx->src_idx = src_idx;
    rctx->vis_row = index;
    if (st->extra != NULL) {
        st->extra->row_bind(st->extra->user, ui, rctx->text_node, src_idx);
        lnv_wcb_apply_row_style_(ui, ctx->combo_node, st, rctx);
        return;
    }
    if (src_idx == UINT32_MAX) {
        (void)lnv_node_set_string(ui, rctx->text_node, LNV_PROP_TEXT, "");
        return;
    }
    lnv_strbuf_init(&sb, ui->alloc);
    txt = lnv_wcb_item_text_or_(st, src_idx, &sb, &len, &r);
    if (r != LNV_ERR_OUT_OF_MEMORY) r = lnv_node_set_string(ui, rctx->text_node, LNV_PROP_TEXT, txt != NULL ? txt : "");
    lnv_strbuf_destroy(&sb);
    if (r == LNV_ERR_OUT_OF_MEMORY) lnv_wcb_fill_later_(ui, st);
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
        if (st->extra != NULL) st->extra->row_bind(st->extra->user, ui, rctx->text_node, UINT32_MAX);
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

    r = lnv_node_on(ui, st->popup_node, LNV_UI_EVENT_POPUP_CLOSED, LNV_ROUTING_DIRECT,
                    lnv_wcb_on_popup_closed_, &st->popup_ctx, NULL);
    if (r != LNV_OK) {
        lnv_wcb_destroy_popup_nodes_(ui, st);
        return r;
    }
    memset(&pv, 0, sizeof(pv));
    pv.type = LNV_VALUE_THICKNESS;
    pv.u.thickness = lnv_thickness_all(LNV_WCB_POPUP_PAD);
    (void)lnv_node_set(ui, st->popup_node, LNV_PROP_PADDING, &pv);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_VALUE_ENUM;
    ev.u.bits = 1u; /* single selection */
    (void)lnv_node_set(ui, st->list_node, LNV_PROP_SELECTION_MODE, &ev);
    (void)lnv_node_set_float(ui, st->list_node, LNV_PROP_ITEM_EXTENT, LNV_WCB_ROW_HEIGHT);
    ev.u.bits = LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE; /* a screen reader has the items as parts of the box, right after it */
    (void)lnv_node_set(ui, st->list_node, LNV_PROP_ACCESSIBLE_HIDDEN, &ev);
    {
        LnvValue lv_zero_th, lv_square, lv_bg;
        memset(&lv_zero_th, 0, sizeof(lv_zero_th));
        lv_zero_th.type = LNV_VALUE_THICKNESS;
        lv_zero_th.u.thickness = lnv_thickness_all(0.0f);
        (void)lnv_node_set(ui, st->list_node, LNV_PROP_BORDER_THICKNESS, &lv_zero_th);
        (void)lnv_node_set(ui, st->list_node, LNV_PROP_PADDING, &lv_zero_th);
        memset(&lv_square, 0, sizeof(lv_square));
        lv_square.type = LNV_VALUE_CORNER_RADII;
        (void)lnv_node_set(ui, st->list_node, LNV_PROP_CORNER_RADIUS, &lv_square);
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
    ev.u.bits = LNV_TEXT_ALIGN_CENTER;
    (void)lnv_node_set(ui, st->empty_node, LNV_PROP_TEXT_ALIGN, &ev);
    ev.u.bits = LNV_PROP_V_ALIGN_START;
    (void)lnv_node_set(ui, st->empty_node, LNV_PROP_V_ALIGN, &ev);
    (void)lnv_node_set_string(ui, st->empty_node, LNV_PROP_TEXT,
                              lnv_ui_get_builtin_str_(ui, LNV_UI_STR_COMBO_EMPTY));
    return LNV_OK;
}

static LnvResult lnv_wcb_open_popup_internal_(LnvUi *ui, LnvNode node, LnvUiComboBoxState_ *st)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, node);
    uint32_t vis_count;
    LnvPopupDesc pd;
    LnvResult r;
    if (cn == NULL) return LNV_ERR_STALE_HANDLE;
    if (st->is_open) return LNV_OK;

    r = lnv_wcb_ensure_popup_(ui, node, st);
    if (r != LNV_OK) return r;
    if (st->extra != NULL && !st->user_edited_text) st->extra->before_open(st->extra->user, ui);

    vis_count = lnv_wcb_vis_count_(st);
    st->user_navigated_highlight = false;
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
        float max_h;
        float pop_h = (float)vis_count * LNV_WCB_ROW_HEIGHT + LNV_WCB_POPUP_BORDER_PAD;
        float inner_h;
        uint32_t vr = (st->highlighted_index >= 0)
                          ? lnv_wcb_vis_row_for_src_(st, (uint32_t)st->highlighted_index)
                          : 0u;
        cn = lnv_ui_get_node_(ui, node);
        max_h = cn != NULL ? lnv_wcb_max_drop_h_(ui, cn) : 280.0f;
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
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK && st->is_open) {
        lnv_wcb_refresh_row_styles_(ui, node, st);
    }
    return LNV_OK;
}

static void lnv_wcb_model_changed_(void *user, const LnvListChange *change)
{
    LnvWcbCtx_ own;
    const LnvWcbCtx_ *ctx = lnv_wcb_own_ctx_(user, &own);
    LnvUiComboBoxState_ *st = NULL;
    uint32_t first = 0u, count = UINT32_MAX;
    if (ctx == NULL) return;
    if (change != NULL && change->kind != LNV_LIST_CHANGE_RESET) {
        const bool has_new = change->kind == LNV_LIST_CHANGE_INSERT || change->kind == LNV_LIST_CHANGE_UPDATE;
        first = change->index;
        count = has_new ? change->count : 0u;
    }
    if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) == LNV_OK) {
        uint32_t total = lnv_wcb_total_count_(st);
        lnv_wcb_rebuild_filter_(ctx->ui, st);
        if (st->is_open) lnv_wcb_sync_popup_content_(ctx->ui, ctx->combo_node, st);
        if (st->selected_index >= (int32_t)total) {
            lnv_wcb_commit_selection_and_text_(ctx->ui, ctx->combo_node, st,
                                               (total > 0u) ? (int32_t)(total - 1u) : -1, false,
                                               !st->user_edited_text);
        } else {
            (void)lnv_wcb_items_changed_(ctx->ui, ctx->combo_node, st, first, count);
            if (lnv_wcb_resolve_(ctx->ui, ctx->combo_node, &st, NULL) != LNV_OK) return;
            lnv_wcb_refresh_selected_(ctx->ui, ctx->combo_node, st, false);
        }
    }
}

static void lnv_wcb_on_model_changed_(void *user, const LnvListChange *change)
{
    const LnvWcbCtx_ *ctx = (const LnvWcbCtx_ *)user;
    LnvUi *ui = ctx != NULL ? ctx->ui : NULL;
    LnvUiComboBoxState_ *st = NULL;
    if (ui == NULL || lnv_wcb_resolve_(ui, ctx->combo_node, &st, NULL) != LNV_OK) return;
    if (lnv_ui_late_if_read_only_(ui, &st->rows_late) || lnv_ui_begin_call_(ui) != LNV_OK) return;
    lnv_wcb_model_changed_(user, change);
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

static void lnv_wcb_rows_late_(void *user)
{
    lnv_wcb_model_changed_(&((LnvUiComboBoxState_ *)user)->model_ctx, NULL);
}

static void lnv_wcb_popup_width_late_(void *user)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)user;
    LnvUi *ui = st->ui;
    LnvNode node = st->self_node;
    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK || !st->is_open) return;
    lnv_wcb_sync_popup_content_(ui, node, st);
}

static void lnv_wcb_fill_late_(void *user)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)user;
    LnvUi *ui = st->ui;
    LnvNode node = st->self_node;
    lnv_wcb_rebuild_filter_(ui, st);
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK && st->is_open) lnv_wcb_sync_popup_content_(ui, node, st);
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wcb_init_(const LnvWidgetSelf *self)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->ui = self->ui;
    st->self_node = self->node;
    st->rows_late.run = lnv_wcb_rows_late_;
    st->rows_late.user = st;
    st->rows_late.after_bindings = true;
    st->popup_width_late.run = lnv_wcb_popup_width_late_;
    st->popup_width_late.user = st;
    st->fill_late.run = lnv_wcb_fill_late_;
    st->fill_late.user = st;
    st->selected_index = -1;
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
    lnv_ui_late_forget_(self->ui, &st->rows_late);
    lnv_ui_late_forget_(self->ui, &st->popup_width_late);
    lnv_ui_late_forget_(self->ui, &st->fill_late);
    lnv_wcb_destroy_popup_nodes_(self->ui, st);
    lnv_wcb_destroy_tf_(self->ui, self->node, st);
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
    if (st->editable_text != NULL) {
        lnv_free(self->ui->alloc, st->editable_text, st->editable_text_cap, 1u);
        st->editable_text = NULL;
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
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    LnvMeasureResult m;
    lnv_ui_icon_mark_needed_(self->ui, "chevron-up");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-down");
    m.size.x = fmaxf(c.min_width, fminf(180.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(34.0f, c.max_height));
    m.baseline = NAN;
    if (st != NULL && st->tf_node.id != 0u && lnv_ui_get_node_(self->ui, st->tf_node) != NULL) {
        LnvConstraints cc;
        cc.min_width = 0.0f;
        cc.min_height = 0.0f;
        cc.max_width = fmaxf(0.0f, m.size.x - LNV_WCB_CHEVRON_W);
        cc.max_height = m.size.y;
        (void)lnv_widget_measure_child(self, st->tf_node, cc);
    }
    return m;
}

static void lnv_wcb_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    bool rtl;
    float tf_w;
    LnvRect tr;
    if (st == NULL || n == NULL) return;
    if (st->is_open && fabsf(lnv_wcb_popup_width_(n) - st->popup_width) > 0.01f) {
        lnv_ui_late_(self->ui, &st->popup_width_late);
    }
    if (st->tf_node.id == 0u || lnv_ui_get_node_(self->ui, st->tf_node) == NULL) {
        return;
    }
    rtl = (n->layout_cache.direction == 2u);
    tf_w = fmaxf(0.0f, content_rect.w - LNV_WCB_CHEVRON_W);
    tr = lnv_rect(rtl ? (content_rect.x + LNV_WCB_CHEVRON_W) : content_rect.x,
                  content_rect.y, tf_w, content_rect.h);
    lnv_widget_arrange_child(self, st->tf_node, tr);
}

static void lnv_wcb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiNode_ *tfn = NULL;
    LnvRect cr;
    bool hover, pressed, focused, focus_visible, disabled, rtl, input_mode;
    LnvColor8 bg, border, fg, muted;
    LnvPaint bp, fp;
    LnvStroke bs;

    if (st == NULL || n == NULL) return;
    input_mode = lnv_wcb_is_input_mode_(self->ui, n) && st->tf_node.id != 0u;
    if (input_mode) tfn = lnv_ui_get_node_(self->ui, st->tf_node);

    hover = (n->states & LNV_STATE_HOVER) != 0u;
    pressed = (n->states & LNV_STATE_PRESSED) != 0u;
    focused = ((n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u) ||
              (tfn != NULL && (tfn->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u);
    focus_visible = ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u) ||
                    (tfn != NULL && (tfn->states & LNV_STATE_FOCUS_VISIBLE) != 0u);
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

    if (!input_mode) {
        const char *disp = NULL;
        size_t disp_len = 0u;
        LnvStrBuf sb;
        cr = lnv_w_content_rect_(n, bounds);
        lnv_strbuf_init(&sb, self->ui->alloc);
        if (st->selected_index >= 0 && (uint32_t)st->selected_index < lnv_wcb_total_count_(st)) {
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
    }

    {
        float cx = rtl ? (bounds.x + 12.0f) : (bounds.x + bounds.w - 12.0f);
        float cy = bounds.y + bounds.h * 0.5f;
        lnv_ui_icon_draw_(self->ui, canvas, st->is_open ? "chevron-up" : "chevron-down",
                         lnv_rect(cx - 6.0f, cy - 6.0f, 12.0f, 12.0f), fg);
    }
    if (focus_visible && tfn != NULL && (n->states & LNV_STATE_FOCUS_VISIBLE) == 0u) {
        lnv_w_draw_focus_ring_(self->ui, tfn, canvas, bounds, lnv_corner_radii(4.0f));
    } else {
        lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, lnv_corner_radii(4.0f));
    }
}

static bool lnv_wcb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    bool input_mode;
    uint32_t vis_count;
    if (st == NULL || n == NULL || event == NULL) return false;
    input_mode = lnv_wcb_is_input_mode_(self->ui, n);

    if (event->type == LNV_UI_EVENT_FOCUS_LOST) {
        if (!input_mode && st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
        st->ro_prefix_len = 0u;
        return false;
    }

    if ((n->states & LNV_STATE_DISABLED) != 0u) return false;

    if (event->type == LNV_UI_EVENT_FOCUS_GAINED) {
        if (input_mode) {
            if (st->tf_node.id == 0u) (void)lnv_wcb_sync_mode_(self->ui, self->node, st);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK && st->tf_node.id != 0u) {
                (void)lnv_node_focus(self->ui, st->tf_node, LNV_FOCUS_PROGRAM);
            }
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        bool dismissed_self = (self->ui->popup_dismiss_anchor.id == self->node.id);
        if (input_mode) {
            if (st->tf_node.id == 0u) (void)lnv_wcb_sync_mode_(self->ui, self->node, st);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) != LNV_OK) return true;
            if (st->tf_node.id != 0u) {
                (void)lnv_node_focus(self->ui, st->tf_node, LNV_FOCUS_POINTER);
                if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) != LNV_OK) return true;
            }
            if (st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            else if (!dismissed_self) (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
            return true;
        }
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) != LNV_OK) return true;
        if (st->is_open) lnv_wcb_close_popup_internal_(self->ui, self->node, st);
        else if (!dismissed_self) (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
        return true;
    }

    /* Read-only mode key handling (never requests system text input). */
    if (!input_mode && event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;

        if (!st->is_open && (k == LNV_KEY_RETURN || k == LNV_KEY_SPACE ||
                             (k == LNV_KEY_DOWN && (mods & LNV_MOD_ALT) != 0u))) {
            (void)lnv_wcb_open_popup_internal_(self->ui, self->node, st);
            return true;
        }
        if (st->is_open && k == LNV_KEY_ESCAPE) {
            lnv_wcb_revert_escape_(self->ui, self->node, st);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            }
            return true;
        }
        if (st->is_open && (k == LNV_KEY_RETURN || k == LNV_KEY_SPACE)) {
            if (st->highlighted_index >= 0) {
                lnv_wcb_commit_selection_and_text_(self->ui, self->node, st, st->highlighted_index, false, false);
            }
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            }
            return true;
        }
        if (st->is_open && k == LNV_KEY_TAB && (mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
            if (st->highlighted_index >= 0) {
                lnv_wcb_commit_selection_and_text_(self->ui, self->node, st, st->highlighted_index, false, false);
            }
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            }
            return false;
        }

        vis_count = lnv_wcb_vis_count_(st);
        if (k == LNV_KEY_DOWN || k == LNV_KEY_UP || k == LNV_KEY_HOME ||
            k == LNV_KEY_END || k == LNV_KEY_PAGEDOWN || k == LNV_KEY_PAGEUP) {
            if (vis_count > 0u) {
                /* Open: highlight only. Closed: direct selection change. */
                lnv_wcb_move_highlight_or_select_(self->ui, self->node, st, k, !st->is_open);
                return true;
            }
            return false;
        }

        /* Read-only KEY_DOWN prefix-jump (no TEXT_INPUT / IME). */
        if ((mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u &&
            k >= 0x21u && k <= 0x7Eu && vis_count > 0u) {
            int64_t now = event->timestamp_ns;
            int32_t match;
            if (st->ro_prefix_len == 0u || now < st->ro_prefix_last_ns ||
                (now - st->ro_prefix_last_ns) > LNV_WCB_RO_PREFIX_TIMEOUT_NS) {
                st->ro_prefix_len = 0u;
            }
            st->ro_prefix_last_ns = now;
            if (st->ro_prefix_len + 1u < sizeof(st->ro_prefix)) {
                st->ro_prefix[st->ro_prefix_len++] = (char)k;
                st->ro_prefix[st->ro_prefix_len] = '\0';
            }
            match = lnv_wcb_find_prefix_match_(self->ui, st, st->ro_prefix, st->ro_prefix_len);
            if (match >= 0) {
                st->highlighted_index = match;
                if (st->is_open) {
                    lnv_wcb_refresh_row_styles_(self->ui, self->node, st);
                    if (st->list_node.id != 0u) {
                        uint32_t vr = lnv_wcb_vis_row_for_src_(st, (uint32_t)match);
                        if (vr != UINT32_MAX) {
                            (void)lnv_list_view_scroll_to_index(self->ui, st->list_node, vr,
                                                                LNV_LIST_SCROLL_NEAREST, false);
                        }
                    }
                } else {
                    lnv_wcb_commit_selection_and_text_(self->ui, self->node, st, match, false, false);
                }
            }
            return true;
        }
    }
    return false;
}

static void lnv_wcb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiComboBoxState_ *st = (const LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    out->role = LNV_ROLE_COMBO_BOX;
    out->actions |= LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
    if (st != NULL && n != NULL) {
        if (st->is_open) out->states |= LNV_SEM_STATE_EXPANDED;
        if (lnv_wcb_is_editable_(self->ui, n)) {
            out->value_text = st->editable_text != NULL ? st->editable_text : "";
        } else if (st->model == NULL && st->selected_index >= 0) {
            out->value_text = lnv_wcb_item_text_(st, (uint32_t)st->selected_index, NULL, NULL);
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

/* Where the first item would be in the window, seen or not. False: there is no list. */
static bool lnv_wcb_first_item_box_(const LnvUi *ui, const LnvUiComboBoxState_ *st, LnvRect *out)
{
    LnvValue at;
    const LnvUiNode_ *list = st->is_open && st->list_node.id != 0u ? lnv_ui_get_node_(ui, st->list_node) : NULL;
    if (list == NULL || !list->layout.has_arranged || list->parent.id != st->popup_node.id) return false;
    *out = lnv_node_window_bounds(ui, st->list_node);
    out->h = LNV_WCB_ROW_HEIGHT;
    if (lnv_node_get(ui, st->list_node, LNV_PROP_SCROLL_OFFSET, &at) == LNV_OK && at.type == LNV_VALUE_POINT) out->y -= at.u.vec2.y;
    return true;
}

/* `at` is from the corner of the box. The items are in its popup: ui_semantics.c asks when that has been hit. */
static uint32_t lnv_wcb_sem_hit_(const LnvWidgetSelf *self, LnvVec2 at)
{
    const LnvUiComboBoxState_ *st = (const LnvUiComboBoxState_ *)self->state;
    const LnvRect box = lnv_node_window_bounds(self->ui, self->node);
    LnvRect first;
    float row;
    if (st == NULL || !lnv_wcb_first_item_box_(self->ui, st, &first)) return 0u;
    at = lnv_vec2(at.x + box.x, at.y + box.y);
    if (!lnv_rect_contains(lnv_node_window_bounds(self->ui, st->list_node), at)) return 0u;
    row = floorf((at.y - first.y) / LNV_WCB_ROW_HEIGHT);
    return row >= 0.0f && row < (float)lnv_wcb_vis_count_(st) ? (uint32_t)row + 1u : 0u;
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
    io_info->base.actions = LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_SCROLL_INTO_VIEW;
    io_info->base.states = LNV_SEM_STATE_FOCUSABLE;
    io_info->pos_in_set = sub_id;
    io_info->set_size = lnv_wcb_vis_count_(st);
    if (lnv_wcb_first_item_box_(self->ui, st, &io_info->bounds_dip)) io_info->bounds_dip.y += (float)(sub_id - 1u) * LNV_WCB_ROW_HEIGHT;
    if ((int32_t)src == st->selected_index) io_info->base.states |= LNV_SEM_STATE_SELECTED;
    if ((int32_t)src == st->highlighted_index) io_info->base.states |= LNV_SEM_STATE_FOCUSED;
    if (st->model == NULL && src < st->item_count) {
        io_info->base.name = st->items[src];
    } else {
        lnv_strbuf_init(&sb, self->ui->alloc);
        txt = lnv_wcb_item_text_(st, src, &sb, &len);
        (void)lnv_wcb_store_buf_(self->ui->alloc, &st->sem_item_buf, NULL, &st->sem_item_cap, txt, len);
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
        if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
            return lnv_list_view_scroll_to_index(self->ui, st->list_node, sub_id - 1u, LNV_LIST_SCROLL_NEAREST, false);
        }
        if (action == LNV_SEM_ACTION_CLICK || action == LNV_SEM_ACTION_SELECT) {
            st->user_edited_text = false;
            st->user_navigated_highlight = false;
            lnv_wcb_commit_selection_and_text_(self->ui, self->node, st, (int32_t)src, true, true);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_close_popup_internal_(self->ui, self->node, st);
            }
            return LNV_OK;
        }
    }
    return LNV_ERR_UNSUPPORTED;
}

/* The application has set what the box shows now. That has replaced what the user was typing, so the filter goes too. */
static void lnv_wcb_value_set_(LnvUi *ui, LnvNode node)
{
    LnvUiComboBoxState_ *st = NULL;
    if (lnv_wcb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    if (st->filter_len > 0u) {
        lnv_wcb_clear_filter_(ui, st);
        if (st->is_open) lnv_wcb_sync_popup_content_(ui, node, st);
    }
    if (lnv_wcb_resolve_(ui, node, &st, NULL) == LNV_OK) lnv_wcb_refresh_row_styles_(ui, node, st);
}

static void lnv_wcb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return;
    if (st->own_write_prop == prop) {
        st->own_write_prop = 0u;
        return;
    }
    if (prop == LNV_PROP_EDITABLE || prop == LNV_PROP_FILTERABLE) {
        const bool had = st->tf_node.id != 0u, on = lnv_wcb_bool_(self->ui, n, prop);
        LnvResult r;
        st->value_epoch++;
        r = lnv_wcb_sync_mode_(self->ui, self->node, st);
        if (r == LNV_OK) {
            r = lnv_wcb_items_changed_(self->ui, self->node, st, 0u, UINT32_MAX);
            if (!on) r = LNV_OK; /* there is no way back, and the next change of the items makes up for it */
        }
        if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) != LNV_OK) return;
        if (r != LNV_OK) {
            if (!had) (void)lnv_wcb_drop_input_(self->ui, self->node, st);
            if (on && prop == LNV_PROP_EDITABLE && lnv_wcb_resolve_(self->ui, self->node, &st, NULL) == LNV_OK) {
                lnv_wcb_forget_text_(st);
            }
            self->ui->prop_refused = r;
            return;
        }
        if (st->tf_node.id != 0u && lnv_ui_focused(self->ui).id == self->node.id) {
            (void)lnv_node_focus(self->ui, st->tf_node, LNV_FOCUS_PROGRAM);
            if (lnv_wcb_resolve_(self->ui, self->node, &st, NULL) != LNV_OK) return;
        }
        if (!on) {
            if (prop == LNV_PROP_EDITABLE) st->readonly_text_set = false;
            lnv_wcb_refresh_selected_(self->ui, self->node, st, false); /* an editable box did not follow its item */
        }
    } else if (prop == LNV_PROP_TAB_INDEX && st->tf_node.id != 0u) {
        LnvResult r = lnv_wcb_sync_tf_tab_index_(self->ui, n, st);
        if (r != LNV_OK && r != LNV_ERR_STALE_HANDLE) self->ui->prop_refused = r;
    } else if (prop == LNV_PROP_PLACEHOLDER) {
        (void)lnv_wcb_sync_tf_placeholder_(self->ui, n, st);
    } else if (prop == LNV_PROP_DIRECTION) {
        (void)lnv_wcb_sync_tf_padding_(self->ui, n, st);
    } else if (prop == LNV_PROP_TEXT) {
        if (lnv_wcb_is_editable_(self->ui, n)) {
            LnvResult r;
            st->value_epoch++;
            st->readonly_text_set = false;
            r = lnv_wcb_take_text_(self->ui, self->node, &st);
            if (r == LNV_ERR_STALE_HANDLE) return;
            if (r != LNV_OK) {
                self->ui->prop_refused = r;
                return;
            }
            if (st->tf_node.id != 0u) {
                lnv_wcb_sync_tf_current_(self->ui, self->node, st);
            }
            lnv_wcb_value_set_(self->ui, self->node);
        } else {
            st->readonly_text_set = true;
        }
    } else if (prop == LNV_PROP_SELECTED_INDEX) {
        const uint32_t total = lnv_wcb_total_count_(st);
        int32_t idx = lnv_wcb_int_(self->ui, n, LNV_PROP_SELECTED_INDEX, -1);
        LnvResult r;
        st->value_epoch++;
        st->readonly_text_set = false; /* a later selection supersedes an earlier read-only text write */
        if (idx >= 0 && total == 0u) { /* lnv_wcb_items_changed_ looks at it again */
            st->selected_index = -1;
            st->highlighted_index = -1;
            return;
        }
        if (idx < -1) idx = -1;
        if (idx >= (int32_t)total) idx = (total > 0u) ? (int32_t)(total - 1u) : -1;
        if (idx < 0 && st->selected_index < 0) return; /* nothing was selected: an editable box keeps its text */
        r = lnv_wcb_take_index_(self->ui, self->node, idx, &st);
        if (r == LNV_OK) lnv_wcb_value_set_(self->ui, self->node);
        else if (r != LNV_ERR_STALE_HANDLE) self->ui->prop_refused = r;
    } else if (prop == LNV_PROP_OPEN) {
        bool want = lnv_wcb_bool_(self->ui, n, LNV_PROP_OPEN);
        if (want && !st->is_open) {
            LnvResult r = lnv_wcb_open_popup_internal_(self->ui, self->node, st);
            if (r != LNV_OK && r != LNV_ERR_STALE_HANDLE) self->ui->prop_refused = r;
        } else if (!want && st->is_open) {
            lnv_wcb_close_popup_internal_(self->ui, self->node, st);
        }
    } else if (prop == LNV_PROP_MAX_DROPDOWN_HEIGHT && st->is_open) {
        lnv_wcb_sync_popup_content_(self->ui, self->node, st);
    }
}

/* ==== Public C API (ui_pro.h) ================================================================ */

static void lnv_wcb_free_items_buf_(const LnvAllocator *alloc, char **items, size_t *lens,
                                    uint32_t filled, uint32_t cap)
{
    uint32_t i;
    if (items != NULL) {
        for (i = 0u; i < filled; ++i) {
            if (items[i] != NULL) lnv_free(alloc, items[i], lens[i] + 1u, 1u);
        }
        lnv_free(alloc, items, (size_t)cap * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (lens != NULL) {
        lnv_free(alloc, lens, (size_t)cap * sizeof(size_t), LNV_ALIGNOF(size_t));
    }
}

static LnvResult lnv_wcb_set_model_(LnvUi *ui, LnvNode node, LnvListModel *model,
                                    LnvResult (*format_item)(void *user, const LnvListModel *model,
                                                             uint32_t index, LnvStrBuf *out),
                                    void *user)
{
    LnvUiComboBoxState_ *st = NULL;
    LnvListModel *old_model = NULL;
    uint64_t old_tok = 0ull;
    uint64_t new_tok = 0ull;
    uint32_t epoch;
    LnvResult r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (model != NULL && (model->vtbl == NULL || model->vtbl->size < sizeof(LnvListModelVtbl))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    epoch = st->source_epoch;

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
        if (st->source_epoch != epoch) {
            /* A reentrant call inside subscribe already installed a newer data source. */
            if (model->vtbl->unsubscribe != NULL && new_tok != 0ull) {
                ui->callback_depth++;
                model->vtbl->unsubscribe(model, new_tok);
                ui->callback_depth--;
                lnv_ui_flush_deferred_destroys_(ui);
                r = lnv_wcb_resolve_(ui, node, NULL, NULL);
                if (r != LNV_OK) return r;
            }
            return LNV_OK;
        }
    }
    epoch = ++st->source_epoch;   /* not before: a call that fails is no reason for another one to give way */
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
        if (st->source_epoch != epoch) return LNV_OK;
    }
    lnv_wcb_clear_items_(ui->alloc, st);
    lnv_wcb_rebuild_filter_(ui, st);
    if (st->is_open) lnv_wcb_sync_popup_content_(ui, node, st);
    if (st->selected_index >= 0) {
        lnv_wcb_commit_selection_and_text_(ui, node, st, -1, false, !st->user_edited_text);
        return LNV_OK;
    }
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    return lnv_wcb_items_changed_(ui, node, st, 0u, UINT32_MAX);
}

LnvResult lnv_combo_box_set_model(LnvUi *ui, LnvNode node, LnvListModel *model,
                                  LnvResult (*format_item)(void *user, const LnvListModel *model,
                                                           uint32_t index, LnvStrBuf *out),
                                  void *user)
{
    LnvResult r = lnv_wcb_resolve_(ui, node, NULL, NULL);
    if (r == LNV_OK) r = lnv_ui_check_mutable_(ui, "lnv_combo_box_set_model");
    if (r == LNV_OK) r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, node, lnv_wcb_set_model_(ui, node, model, format_item, user)) : r;
}

static LnvResult lnv_wcb_set_items_(LnvUi *ui, LnvNode node, const char *const *utf8_items, uint32_t count)
{
    LnvUiComboBoxState_ *st = NULL;
    LnvListModel *old_model = NULL;
    uint64_t old_tok = 0ull;
    uint32_t epoch;
    char **new_items = NULL;
    size_t *new_lens = NULL;
    uint32_t i;
    int32_t sel;
    bool same;
    LnvResult r;
    if (utf8_items == NULL && count > 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_WCB_MAX_ITEMS) return LNV_ERR_LIMIT_EXCEEDED;
    r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r == LNV_OK) r = lnv_ui_check_mutable_(ui, "lnv_combo_box_set_items");
    if (r != LNV_OK) return r;

    if (count > 0u) {
        new_items = (char **)lnv_alloc(ui->alloc, (size_t)count * sizeof(char *), LNV_ALIGNOF(char *));
        new_lens = (size_t *)lnv_alloc(ui->alloc, (size_t)count * sizeof(size_t), LNV_ALIGNOF(size_t));
        if (new_items == NULL || new_lens == NULL) {
            lnv_wcb_free_items_buf_(ui->alloc, new_items, new_lens, 0u, count);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(new_items, 0, (size_t)count * sizeof(char *));
        for (i = 0u; i < count; ++i) {
            const char *s = utf8_items[i];
            size_t len;
            if (s == NULL) s = "";
            len = strlen(s);
            if (len > LNV_WCB_MAX_ITEM_BYTES || !lnv_utf8_validate(s, len, NULL)) {
                lnv_wcb_free_items_buf_(ui->alloc, new_items, new_lens, i, count);
                return len > LNV_WCB_MAX_ITEM_BYTES ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_DATA;
            }
            new_items[i] = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
            if (new_items[i] == NULL) {
                lnv_wcb_free_items_buf_(ui->alloc, new_items, new_lens, i, count);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(new_items[i], s, len + 1u);
            new_lens[i] = len;
        }
    }

    /* An application may give the same items again and again: a screen reader is not to say the selected one each time. */
    sel = st->selected_index;
    same = st->model == NULL && sel >= 0 && (uint32_t)sel < st->item_count && (uint32_t)sel < count &&
           lnv_wcb_str_eq_(st->items[sel], st->item_lens[sel], new_items[sel], new_lens[sel]);
    epoch = ++st->source_epoch;
    old_model = st->model;
    old_tok = st->model_sub_token;
    st->model = NULL;
    st->format_item = NULL;
    st->format_user = NULL;
    st->model_sub_token = 0u;
    if (old_model != NULL && old_tok != 0ull && old_model->vtbl != NULL && old_model->vtbl->unsubscribe != NULL) {
        ui->callback_depth++;
        old_model->vtbl->unsubscribe(old_model, old_tok);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        r = lnv_wcb_resolve_(ui, node, &st, NULL);
        if (r != LNV_OK || st->source_epoch != epoch) {
            lnv_wcb_free_items_buf_(ui->alloc, new_items, new_lens, count, count);
            return r;
        }
    }
    lnv_wcb_clear_items_(ui->alloc, st);
    st->items = new_items;
    st->item_lens = new_lens;
    st->item_count = count;
    st->item_cap = count;
    lnv_wcb_rebuild_filter_(ui, st);
    if (st->is_open) lnv_wcb_sync_popup_content_(ui, node, st);
    if (st->selected_index >= (int32_t)count) {
        lnv_wcb_commit_selection_and_text_(ui, node, st, -1, false, !st->user_edited_text);
        return LNV_OK;
    }
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    lnv_wcb_refresh_selected_(ui, node, st, same);
    r = lnv_wcb_resolve_(ui, node, &st, NULL);
    return r != LNV_OK ? r : lnv_wcb_items_changed_(ui, node, st, 0u, UINT32_MAX);
}

LnvResult lnv_combo_box_set_items(LnvUi *ui, LnvNode node, const char *const *utf8_items, uint32_t count)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, node, lnv_wcb_set_items_(ui, node, utf8_items, count)) : r;
}

static LnvResult lnv_wcb_set_open_(LnvUi *ui, LnvNode node, bool open)
{
    LnvUiComboBoxState_ *st = NULL;
    LnvResult r = lnv_wcb_resolve_(ui, node, &st, NULL);
    if (r == LNV_OK) r = lnv_ui_check_mutable_(ui, "lnv_combo_box_set_open");
    if (r != LNV_OK) return r;
    if (open) return lnv_wcb_open_popup_internal_(ui, node, st);
    lnv_wcb_close_popup_internal_(ui, node, st);
    return LNV_OK;
}

LnvResult lnv_combo_box_set_open(LnvUi *ui, LnvNode node, bool open)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, node, lnv_wcb_set_open_(ui, node, open)) : r;
}

/* ==== For a control that has a ComboBox inside =============================================== */

LnvResult lnv_wcb_set_extra_(LnvUi *ui, LnvNode combo, const LnvWcbExtra_ *extra, int32_t index)
{
    LnvUiComboBoxState_ *st = NULL;
    size_t len = 0u;
    const char *txt = "";
    LnvResult r = lnv_wcb_resolve_(ui, combo, &st, NULL);
    if (r != LNV_OK) return r;
    st->extra = extra;
    if (index >= 0) txt = extra->text(extra->user, (uint32_t)index, &len);
    r = lnv_wcb_sync_tf_text_(ui, combo, st, txt, len); /* the only thing that needs memory */
    if (r != LNV_OK) return r;
    st->selected_index = index;
    (void)lnv_wcb_own_set_int_(ui, combo, st, LNV_PROP_SELECTED_INDEX, index);
    if (lnv_wcb_resolve_(ui, combo, &st, NULL) != LNV_OK) return LNV_ERR_STALE_HANDLE;
    st->highlighted_index = index;
    st->user_edited_text = false;
    st->user_navigated_highlight = false;
    st->filter_len = 0u;
    lnv_wcb_rebuild_filter_(ui, st);
    if (st->is_open) lnv_wcb_sync_popup_content_(ui, combo, st);
    lnv_wcb_refresh_row_styles_(ui, combo, st);
    lnv_uisem_notify_value_(ui, lnv_semantic_id_node(combo));
    lnv_ui_mark_node_dirty_handle_(ui, combo, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_combo_box_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wcb_init_, lnv_wcb_fini_, lnv_wcb_measure_, lnv_wcb_arrange_, lnv_wcb_draw_,
    lnv_wcb_event_, lnv_wcb_semantics_, lnv_wcb_prop_changed_, NULL,
    lnv_wcb_sem_virtual_children_, lnv_wcb_sem_info_, lnv_wcb_sem_action_,
    lnv_wcb_sem_focused_sub_id_, lnv_wcb_sem_hit_
};

bool lnv_wcb_row_v_align_for_test_(const LnvUi *ui, LnvNode cb, uint32_t *out_v_align)
{
    LnvUiComboBoxState_ *st = NULL;
    LnvNode row, txt;
    LnvValue v;
    if (out_v_align == NULL || lnv_wcb_resolve_(ui, cb, &st, NULL) != LNV_OK) return false;
    if (st->list_node.id == 0u) return false;
    row = lnv_node_first_child(ui, st->list_node);
    if (row.id == 0u) return false;
    txt = lnv_node_first_child(ui, row);
    if (txt.id == 0u) return false;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, txt, LNV_PROP_V_ALIGN, &v) != LNV_OK || v.type != LNV_VALUE_ENUM) return false;
    *out_v_align = v.u.bits;
    return true;
}

static bool lnv_wcb_text_pending_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LNV_UNUSED(ui);
    return n->widget_state != NULL && ((const LnvUiComboBoxState_ *)n->widget_state)->user_edited_text;
}

static void lnv_wcb_text_commit_(LnvUi *ui, LnvNode node, bool over)
{
    LnvUiComboBoxState_ *st = NULL;
    const LnvUiNode_ *cn = NULL;
    if (lnv_wcb_resolve_(ui, node, &st, &cn) != LNV_OK || !st->user_edited_text) return;
    if (!lnv_wcb_is_editable_(ui, cn)) {
        if (!over) return;
        st->user_edited_text = false; /* the field shows the selected item, and that is still the same */
        st->highlighted_index = st->selected_index;
    }
    st->user_navigated_highlight = false; /* the text counts, and not the item that is like it */
    lnv_wcb_commit_from_open_(ui, node, st, true);
}

static bool lnv_wcb_leave_(const LnvWidgetSelf *self)
{
    LnvUiComboBoxState_ *st = (LnvUiComboBoxState_ *)self->state;
    if (st->model != NULL) return false; /* its text comes from there */
    lnv_ui_late_forget_(self->ui, &st->rows_late);
    lnv_ui_late_forget_(self->ui, &st->popup_width_late);
    lnv_ui_late_forget_(self->ui, &st->fill_late);
    lnv_wcb_destroy_popup_nodes_(self->ui, st);
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_combo_box_ = {false, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                                       lnv_wcb_text_pending_, NULL, NULL, NULL, lnv_wcb_text_commit_, NULL, lnv_wcb_leave_};

LnvResult lnv_ui_register_widget_combo_box(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_combo_box_, &lnv_cb_combo_box_,
                                                    sizeof(LnvUiComboBoxState_),
                                                    LNV_ALIGNOF(LnvUiComboBoxState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_COMBO_BOX, &lnv_hooks_combo_box_);
    if (r == LNV_OK && lnv_uireg_class_by_id_(ui, LNV_WIDGET_LIST_VIEW) == NULL) {
        (void)lnv_ui_register_widget_list_view(ui);
    }
    return r;
}
