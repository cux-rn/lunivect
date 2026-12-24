/*
 * Lunivect UI Pro - Grouped, searchable PropertyGrid widget and UI-node property reflection
 * adapter (T5-UI-06, RFC-0023 §2.6).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_WPG_MAX_ENTRIES 4096u
#define LNV_WPG_SLIDER_READOUT_W 50.0f
#define LNV_WPG_DESC_H 46.0f

typedef struct LnvWpgEditorCtx_ {
    LnvUi *ui;
    LnvNode pg_node;
} LnvWpgEditorCtx_;

typedef struct LnvWpgRow_ {
    bool is_group_header;
    uint32_t entry_idx;       /* index into st->entries */
    uint32_t group_idx;       /* index into st->groups */
    LnvUiTextCache_ name_tc;
    LnvUiTextCache_ val_tc;
} LnvWpgRow_;

typedef struct LnvWpgGroup_ {
    const char *name_ptr;     /* points into entries[first].group_utf8 or "General" */
    bool collapsed;
} LnvWpgGroup_;

typedef struct LnvUiPropertyGridState_ {
    LnvPropertySource *source;
    LnvPropertyEntry *entries;
    uint32_t entry_count;

    LnvWpgGroup_ *groups;
    uint32_t group_count;
    uint32_t group_cap;
    uint32_t reload_gen;
    uint32_t rows_gen;

    LnvWpgRow_ *rows;
    uint32_t row_count;
    uint32_t row_cap;

    int32_t selected_row;
    int32_t hovered_row;
    uint64_t last_filter_hash;
    LnvUiTextCache_ desc_tc;
    LnvUiTextCache_ tip_tc;

    /* Content-fitted initial name column measurement cache & divider drag state (T5-UI-08 Part 5). */
    float cached_max_name_w;
    float cached_max_val_w;
    float cached_measure_font_size;
    uint32_t cached_measure_fonts_ver;
    uint32_t cached_measure_text_key;
    char cached_measure_mono[64];
    bool cached_measure_valid;
    uint32_t auto_measure_runs;
    uint8_t last_focus_ring_mode; /* 0=none, 1=row, 2=outer (for deterministic focus-ring tests) */

    bool dragging_split;
    bool drag_moved;
    bool hovered_split;
    float drag_start_x;
    uint64_t drag_pointer_id;
    float last_list_h;
    float bar_space;      /* what the scrollbar takes from the rows: 0 without one and for an overlay bar */
    bool bar;

    /* Single on-demand inline editor widget reused across edits (never per-row). */
    LnvNode editor_node;
    LnvWidgetClassId editor_widget_id;
    bool editor_active;
    bool editor_syncing;
    uint32_t editor_prop_id;
    LnvValueType editor_type;
    LnvLengthUnit editor_len_unit;
    uint32_t editor_row;
    uint32_t editor_gen;
    bool editor_has_init_val;
    bool editor_did_write;
    LnvValue editor_init_val;
    LnvValue editor_last_val;
    char *editor_init_str;
    size_t editor_init_str_len;
    size_t editor_init_str_cap;
    LnvWpgEditorCtx_ editor_ctx;
    LnvUiTextCache_ slider_val_tc;

    LnvNode self_node;
    LnvUi *self_ui;
    char sem_val_buf[128];
} LnvUiPropertyGridState_;

/* `from_y`: what is at the top edge of the grid; negative while the rows begin further down. */
static void lnv_wpg_row_range_(float from_y, float view_h, float row_h, uint32_t row_count,
                               uint32_t *out_first, uint32_t *out_last)
{
    double sy = isfinite(from_y) ? (double)from_y : 0.0;
    double vh = (isfinite(view_h) && view_h > 0.0f) ? (double)view_h : 0.0;
    double rh = (isfinite(row_h) && row_h > 0.0f) ? (double)row_h : 1.0;
    double f_d = floor(sy / rh);
    double l_d = ceil((sy + vh) / rh) + 1.0;
    *out_first = (!isfinite(f_d) || f_d <= 0.0) ? 0u
                 : (f_d >= (double)row_count ? row_count : (uint32_t)f_d);
    *out_last = (!isfinite(l_d) || l_d <= 0.0) ? 0u
                : (l_d >= (double)row_count ? row_count : (uint32_t)l_d);
}

static LnvWidgetClassId lnv_wpg_editor_kind_for_(const LnvPropertyEntry *e)
{
    if (e == NULL || e->read_only) return 0u;
    if (e->type == LNV_VALUE_INT32) return LNV_WIDGET_SPIN_BOX;
    if (e->type == LNV_VALUE_FLOAT || e->type == LNV_VALUE_LENGTH) {
        if (isfinite(e->min_value) && isfinite(e->max_value) && e->max_value > e->min_value) {
            return LNV_WIDGET_SLIDER;
        }
        return LNV_WIDGET_SPIN_BOX;
    }
    if (e->type == LNV_VALUE_COLOR || e->type == LNV_VALUE_STRING) return LNV_WIDGET_TEXT_FIELD;
    return 0u;
}

static int lnv_wpg_hex_digit_(char c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
    return -1;
}

static bool lnv_wpg_parse_hex_color_(const char *s, size_t len, LnvColor8 *out)
{
    uint8_t d[8];
    size_t i;
    if (s == NULL || out == NULL) return false;
    if (len > 0u && s[0] == '#') {
        s++;
        len--;
    }
    if (len != 3u && len != 6u && len != 8u) return false;
    for (i = 0u; i < len; ++i) {
        int v = lnv_wpg_hex_digit_(s[i]);
        if (v < 0) return false;
        d[i] = (uint8_t)v;
    }
    if (len == 3u) {
        out->r = (uint8_t)(d[0] * 17u);
        out->g = (uint8_t)(d[1] * 17u);
        out->b = (uint8_t)(d[2] * 17u);
        out->a = 255u;
    } else if (len == 6u) {
        out->r = (uint8_t)((d[0] << 4) | d[1]);
        out->g = (uint8_t)((d[2] << 4) | d[3]);
        out->b = (uint8_t)((d[4] << 4) | d[5]);
        out->a = 255u;
    } else {
        out->r = (uint8_t)((d[0] << 4) | d[1]);
        out->g = (uint8_t)((d[2] << 4) | d[3]);
        out->b = (uint8_t)((d[4] << 4) | d[5]);
        out->a = (uint8_t)((d[6] << 4) | d[7]);
    }
    return true;
}

static LnvResult lnv_wpg_resolve_(const LnvUi *ui, LnvNode node, LnvUiPropertyGridState_ **out_st,
                                  const LnvUiNode_ **out_n);

static void lnv_wpg_free_init_str_(const LnvAllocator *alloc, LnvUiPropertyGridState_ *st)
{
    if (st->editor_init_str != NULL) {
        lnv_free(alloc, st->editor_init_str, st->editor_init_str_cap, 1u);
        st->editor_init_str = NULL;
    }
    st->editor_init_str_len = 0u;
    st->editor_init_str_cap = 0u;
}

static bool lnv_wpg_values_equal_(const LnvValue *a, const LnvValue *b)
{
    if (a == NULL || b == NULL || a->type != b->type) return false;
    switch (a->type) {
    case LNV_VALUE_BOOL:   return a->u.b == b->u.b;
    case LNV_VALUE_INT32:  return a->u.i == b->u.i;
    case LNV_VALUE_FLOAT:  return a->u.f == b->u.f;
    case LNV_VALUE_LENGTH: return a->u.length.unit == b->u.length.unit &&
                                  (a->u.length.unit == LNV_UNIT_AUTO || a->u.length.value == b->u.length.value);
    case LNV_VALUE_COLOR:  return a->u.color.r == b->u.color.r && a->u.color.g == b->u.color.g &&
                                  a->u.color.b == b->u.color.b && a->u.color.a == b->u.color.a;
    case LNV_VALUE_ENUM:   return a->u.bits == b->u.bits;
    default:               return false;
    }
}

static void lnv_wpg_close_editor_(LnvUi *ui, LnvNode pg_node, bool restore_pg_focus)
{
    LnvUiPropertyGridState_ *st = NULL;
    if (lnv_wpg_resolve_(ui, pg_node, &st, NULL) != LNV_OK) return;
    if (!st->editor_active) return;
    st->editor_active = false;
    st->editor_has_init_val = false;
    st->editor_did_write = false;
    lnv_wpg_free_init_str_(ui->alloc, st);
    st->editor_gen++;
    if (st->editor_node.id != 0u && lnv_ui_get_node_(ui, st->editor_node) != NULL) {
        (void)lnv_node_set_enum(ui, st->editor_node, LNV_PROP_VISIBILITY, 2u);
    }
    if (restore_pg_focus) {
        (void)lnv_node_focus(ui, pg_node, LNV_FOCUS_PROGRAM);
    }
    lnv_ui_mark_node_dirty_handle_(ui, pg_node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

static LnvResult lnv_wpg_resolve_(const LnvUi *ui, LnvNode node, LnvUiPropertyGridState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvUiPropertyGridState_ *st;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (n->widget_id != LNV_WIDGET_PROPERTY_GRID) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiPropertyGridState_ *)n->widget_state;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

/* The same for a function that changes something. */
static LnvResult lnv_wpg_resolve_mutable_(LnvUi *ui, LnvNode node, const char *fn,
                                          LnvUiPropertyGridState_ **out_st, const LnvUiNode_ **out_n)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, fn);
    return r == LNV_OK ? lnv_wpg_resolve_(ui, node, out_st, out_n) : r;
}

static float lnv_wpg_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id, float fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) return v.u.f;
    }
    return fallback;
}

static bool lnv_wpg_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id, bool fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return fallback;
}

static uint64_t lnv_wpg_hash_str_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ull;
    size_t i;
    if (s == NULL) return h;
    for (i = 0u; i < len; ++i) {
        h ^= (uint8_t)s[i];
        h *= 1099511628211ull;
    }
    return h;
}

static LnvStr lnv_wpg_filter_text_(const LnvUi *ui, const LnvUiNode_ *n, uint64_t *out_hash)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_FILTER_TEXT);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING) {
            if (out_hash != NULL) *out_hash = lnv_wpg_hash_str_(v.u.str.ptr, v.u.str.len);
            return lnv_str_make(v.u.str.ptr, v.u.str.len);
        }
    }
    if (out_hash != NULL) *out_hash = lnv_wpg_hash_str_("", 0u);
    return lnv_str_make("", 0u);
}

static LnvVec2 lnv_wpg_scroll_offset_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_OFFSET);
    LnvValue v;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_POINT) {
            LnvVec2 p = v.u.vec2;
            if (!isfinite(p.x) || p.x < 0.0f) p.x = 0.0f;
            if (!isfinite(p.y) || p.y < 0.0f) p.y = 0.0f;
            return p;
        }
    }
    return lnv_vec2(0.0f, 0.0f);
}

static char lnv_wpg_ascii_lower_(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool lnv_wpg_icontains_(const char *hay, LnvStr needle)
{
    size_t hlen, i, j;
    if (needle.len == 0u || needle.ptr == NULL) return true;
    if (hay == NULL) return false;
    hlen = strlen(hay);
    if (needle.len > hlen) return false;
    for (i = 0u; i <= hlen - needle.len; ++i) {
        bool match = true;
        for (j = 0u; j < needle.len; ++j) {
            if (lnv_wpg_ascii_lower_(hay[i + j]) != lnv_wpg_ascii_lower_(needle.ptr[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

static void lnv_wpg_free_row_arr_(LnvUi *ui, LnvWpgRow_ *rows, uint32_t count, uint32_t cap)
{
    uint32_t i;
    if (rows == NULL) return;
    for (i = 0u; i < count; ++i) {
        lnv_w_text_cache_fini_(ui, &rows[i].name_tc);
        lnv_w_text_cache_fini_(ui, &rows[i].val_tc);
    }
    lnv_free(ui->alloc, rows, (size_t)cap * sizeof(LnvWpgRow_), LNV_ALIGNOF(LnvWpgRow_));
}

static void lnv_wpg_clear_rows_(LnvUi *ui, LnvUiPropertyGridState_ *st)
{
    lnv_wpg_free_row_arr_(ui, st->rows, st->row_count, st->row_cap);
    st->rows = NULL;
    st->row_count = 0u;
    st->row_cap = 0u;
    st->rows_gen++;
}

static LnvResult lnv_wpg_push_row_arr_(LnvUi *ui, LnvWpgRow_ **rows, uint32_t *count, uint32_t *cap,
                                       bool is_group, uint32_t entry_idx, uint32_t group_idx)
{
    if (*count == *cap) {
        uint32_t ncap = (*cap == 0u) ? 32u : (*cap * 2u);
        size_t ob = 0u, nb = 0u;
        LnvWpgRow_ *nr;
        if (lnv_mul_overflow_size((size_t)*cap, sizeof(LnvWpgRow_), &ob) ||
            lnv_mul_overflow_size((size_t)ncap, sizeof(LnvWpgRow_), &nb)) {
            return LNV_ERR_OVERFLOW;
        }
        nr = (LnvWpgRow_ *)lnv_realloc(ui->alloc, *rows, ob, nb, LNV_ALIGNOF(LnvWpgRow_));
        if (nr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        *rows = nr;
        *cap = ncap;
    }
    memset(&(*rows)[*count], 0, sizeof(LnvWpgRow_));
    (*rows)[*count].is_group_header = is_group;
    (*rows)[*count].entry_idx = entry_idx;
    (*rows)[*count].group_idx = group_idx;
    (*count)++;
    return LNV_OK;
}

static int32_t lnv_wpg_find_group_(const LnvUiPropertyGridState_ *st, const char *gname)
{
    uint32_t i;
    for (i = 0u; i < st->group_count; ++i) {
        if (strcmp(st->groups[i].name_ptr, gname) == 0) return (int32_t)i;
    }
    return -1;
}

static LnvResult lnv_wpg_rebuild_rows_(LnvUi *ui, LnvUiPropertyGridState_ *st, const LnvUiNode_ *n)
{
    uint64_t next_hash = 0ull;
    LnvStr filter = lnv_wpg_filter_text_(ui, n, &next_hash);
    LnvWpgRow_ *next_rows = NULL;
    uint32_t next_count = 0u, next_cap = 0u;
    uint32_t g, i;
    LnvResult r;

    for (g = 0u; g < st->group_count; ++g) {
        const char *gname = st->groups[g].name_ptr;
        bool pushed_header = false;
        for (i = 0u; i < st->entry_count; ++i) {
            const LnvPropertyEntry *e = &st->entries[i];
            const char *eg = (e->group_utf8 != NULL && e->group_utf8[0] != '\0') ? e->group_utf8 : "General";
            const char *dname = (e->display_name_utf8 != NULL) ? e->display_name_utf8 : e->name_utf8;
            if (strcmp(eg, gname) != 0) continue;
            if (!lnv_wpg_icontains_(dname, filter) && !lnv_wpg_icontains_(e->name_utf8, filter) &&
                !lnv_wpg_icontains_(eg, filter)) {
                continue;
            }
            if (!pushed_header) {
                r = lnv_wpg_push_row_arr_(ui, &next_rows, &next_count, &next_cap, true, i, g);
                if (r != LNV_OK) {
                    lnv_wpg_free_row_arr_(ui, next_rows, next_count, next_cap);
                    return r;
                }
                pushed_header = true;
            }
            if (!st->groups[g].collapsed) {
                r = lnv_wpg_push_row_arr_(ui, &next_rows, &next_count, &next_cap, false, i, g);
                if (r != LNV_OK) {
                    lnv_wpg_free_row_arr_(ui, next_rows, next_count, next_cap);
                    return r;
                }
            }
        }
    }
    lnv_wpg_clear_rows_(ui, st);
    st->rows = next_rows;
    st->row_count = next_count;
    st->row_cap = next_cap;
    st->last_filter_hash = next_hash;
    if (st->selected_row >= (int32_t)st->row_count) {
        st->selected_row = (st->row_count > 0u) ? (int32_t)(st->row_count - 1u) : -1;
    }
    if (st->editor_active) {
        uint32_t ri;
        bool found = false;
        for (ri = 0u; ri < st->row_count; ++ri) {
            if (!st->rows[ri].is_group_header && st->rows[ri].entry_idx < st->entry_count &&
                st->entries[st->rows[ri].entry_idx].id == st->editor_prop_id) {
                st->editor_row = ri;
                found = true;
                break;
            }
        }
        if (!found) {
            st->editor_active = false;
            st->editor_gen++;
            if (st->editor_node.id != 0u && lnv_ui_get_node_(ui, st->editor_node) != NULL) {
                (void)lnv_node_set_enum(ui, st->editor_node, LNV_PROP_VISIBILITY, 2u);
            }
        }
    }
    return LNV_OK;
}

static void lnv_wpg_clear_data_(LnvUi *ui, LnvUiPropertyGridState_ *st)
{
    lnv_wpg_clear_rows_(ui, st);
    if (st->entries != NULL) {
        lnv_free(ui->alloc, st->entries, (size_t)st->entry_count * sizeof(LnvPropertyEntry),
                 LNV_ALIGNOF(LnvPropertyEntry));
        st->entries = NULL;
        st->entry_count = 0u;
    }
    if (st->groups != NULL) {
        lnv_free(ui->alloc, st->groups, (size_t)st->group_cap * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
        st->groups = NULL;
        st->group_count = 0u;
        st->group_cap = 0u;
    }
}

static LnvResult lnv_wpg_reload_source_(LnvUi *ui, LnvNode pg_node, LnvPropertySource *src, bool commit_source)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    uint32_t gen;
    uint32_t count = 0u, i;
    LnvPropertyEntry *next_entries = NULL;
    LnvWpgGroup_ *next_groups = NULL;
    LnvWpgGroup_ *shrunk = NULL;
    uint32_t next_gcount = 0u;
    uint32_t next_gcap = 0u;
    LnvResult r = lnv_wpg_resolve_(ui, pg_node, &st, &n);
    if (r != LNV_OK) return r;

    gen = ++st->reload_gen;
    if (src == NULL || src->vtbl == NULL || src->vtbl->count == NULL || src->vtbl->describe == NULL) {
        lnv_wpg_close_editor_(ui, pg_node, false);
        if (lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK) return LNV_ERR_STALE_HANDLE;
        lnv_wpg_clear_data_(ui, st);
        if (commit_source) st->source = src;
        st->cached_measure_valid = false;
        return LNV_OK;
    }

    ui->callback_depth++;
    count = src->vtbl->count(src);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    r = lnv_wpg_resolve_(ui, pg_node, &st, &n);
    if (r != LNV_OK) return r;
    if (st->reload_gen != gen) return LNV_OK;

    if (count > LNV_WPG_MAX_ENTRIES) count = LNV_WPG_MAX_ENTRIES;
    if (count == 0u) {
        lnv_wpg_close_editor_(ui, pg_node, false);
        if (lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK) return LNV_ERR_STALE_HANDLE;
        lnv_wpg_clear_data_(ui, st);
        if (commit_source) st->source = src;
        st->cached_measure_valid = false;
        return LNV_OK;
    }

    next_entries = (LnvPropertyEntry *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvPropertyEntry),
                                                 LNV_ALIGNOF(LnvPropertyEntry));
    next_groups = (LnvWpgGroup_ *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
    if (next_entries == NULL || next_groups == NULL) {
        if (next_entries != NULL) {
            lnv_free(ui->alloc, next_entries, (size_t)count * sizeof(LnvPropertyEntry), LNV_ALIGNOF(LnvPropertyEntry));
        }
        if (next_groups != NULL) {
            lnv_free(ui->alloc, next_groups, (size_t)count * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
        }
        return LNV_ERR_OUT_OF_MEMORY;
    }

    for (i = 0u; i < count; ++i) {
        const char *gname;
        uint32_t g;
        bool exists = false;
        next_entries[i] = lnv_property_entry_default();
        ui->callback_depth++;
        r = src->vtbl->describe(src, i, &next_entries[i]);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        if (lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK) {
            lnv_free(ui->alloc, next_entries, (size_t)count * sizeof(LnvPropertyEntry), LNV_ALIGNOF(LnvPropertyEntry));
            lnv_free(ui->alloc, next_groups, (size_t)count * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
            return LNV_ERR_STALE_HANDLE;
        }
        if (st->reload_gen != gen) {
            lnv_free(ui->alloc, next_entries, (size_t)count * sizeof(LnvPropertyEntry), LNV_ALIGNOF(LnvPropertyEntry));
            lnv_free(ui->alloc, next_groups, (size_t)count * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
            return LNV_OK;
        }
        if (r != LNV_OK) {
            lnv_free(ui->alloc, next_entries, (size_t)count * sizeof(LnvPropertyEntry), LNV_ALIGNOF(LnvPropertyEntry));
            lnv_free(ui->alloc, next_groups, (size_t)count * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
            return r;
        }
        gname = (next_entries[i].group_utf8 != NULL && next_entries[i].group_utf8[0] != '\0')
                    ? next_entries[i].group_utf8
                    : "General";
        for (g = 0u; g < next_gcount; ++g) {
            if (strcmp(next_groups[g].name_ptr, gname) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            next_groups[next_gcount].name_ptr = gname;
            next_groups[next_gcount].collapsed = false;
            next_gcount++;
        }
    }

    shrunk = (LnvWpgGroup_ *)lnv_realloc(ui->alloc, next_groups, (size_t)count * sizeof(LnvWpgGroup_),
                                         (size_t)next_gcount * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
    if (shrunk != NULL) {
        next_groups = shrunk;
        next_gcap = next_gcount;
    } else {
        next_gcap = count;
    }

    /* Commit atomically so failed load/describe never wipes previous source or rows (39#13). */
    lnv_wpg_close_editor_(ui, pg_node, false);
    if (lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK) {
        lnv_free(ui->alloc, next_entries, (size_t)count * sizeof(LnvPropertyEntry), LNV_ALIGNOF(LnvPropertyEntry));
        lnv_free(ui->alloc, next_groups, (size_t)next_gcap * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
        return LNV_ERR_STALE_HANDLE;
    }
    lnv_wpg_clear_data_(ui, st);
    if (commit_source) st->source = src;
    st->entries = next_entries;
    st->entry_count = count;
    st->groups = next_groups;
    st->group_count = next_gcount;
    st->group_cap = next_gcap;
    st->cached_measure_valid = false;

    return lnv_wpg_rebuild_rows_(ui, st, n);
}

static bool lnv_wpg_value_is_mono_(LnvValueType t)
{
    return t == LNV_VALUE_INT32 || t == LNV_VALUE_FLOAT || t == LNV_VALUE_LENGTH ||
           t == LNV_VALUE_COLOR || t == LNV_VALUE_POINT;
}

static void lnv_wpg_format_value_(const LnvPropertyEntry *e, const LnvValue *v, char *buf, size_t cap);

static float lnv_wpg_effective_ratio_(LnvUi *ui, const LnvUiNode_ *n, LnvUiPropertyGridState_ *st, float bounds_w)
{
    float r;
    if (st == NULL || n == NULL) return 0.42f;
    if (lnv_w_has_local_or_binding_(n, LNV_PROP_NAME_COLUMN_RATIO)) {
        r = lnv_wpg_float_prop_(ui, n, LNV_PROP_NAME_COLUMN_RATIO, 0.42f);
        if (r < 0.15f) r = 0.15f;
        if (r > 0.85f) r = 0.85f;
        return r;
    }
    if (bounds_w <= 40.0f || st->entry_count == 0u) return 0.42f;

    {
        float fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
        const char *mono = lnv_w_theme_string_(ui, n, "font.mono", "monospace");
        /* Measure content widths only when source/font/size/mono-token changes, never on resize. */
        if (!st->cached_measure_valid || fabsf(st->cached_measure_font_size - fs) > 0.01f ||
            st->cached_measure_fonts_ver != ui->fonts_version ||
            !lnv_uitext_key_hit_(st->cached_measure_text_key, lnv_uitext_key_(ui, n)) ||
            strncmp(st->cached_measure_mono, mono, sizeof(st->cached_measure_mono) - 1u) != 0) {
            float max_name_w = 0.0f;
            float max_val_w = 0.0f;
            uint32_t i, lim = st->entry_count;
            LnvUiTextCache_ probe_tc;
            memset(&probe_tc, 0, sizeof(probe_tc));
            if (lim > 64u) lim = 64u;
            for (i = 0u; i < lim; ++i) {
                const LnvPropertyEntry *e = &st->entries[i];
                const char *label = (e->display_name_utf8 != NULL) ? e->display_name_utf8 : e->name_utf8;
                LnvValue val;
                char vbuf[96];
                if (label != NULL && label[0] != '\0') {
                    LnvUiTextParams_ tp;
                    LnvMeasureResult mr;
                    memset(&tp, 0, sizeof(tp));
                    tp.text = label;
                    tp.text_len = strlen(label);
                    tp.max_width = 0.0f;
                    tp.max_lines = 1u;
                    mr = lnv_w_text_cache_measure_(ui, n, &probe_tc, &tp);
                    if (mr.size.x > max_name_w) max_name_w = mr.size.x;
                }
                memset(&val, 0, sizeof(val));
                if (st->source != NULL && st->source->vtbl != NULL && st->source->vtbl->get_value != NULL) {
                    uint32_t gen_before = st->reload_gen;
                    uint32_t rows_gen_before = st->rows_gen;
                    LnvNode pg_node = n->self_handle;
                    LnvPropertyEntry e_copy = *e;
                    LnvPropertySource *src = st->source;
                    LnvResult gr;
                    ui->callback_depth++;
                    gr = src->vtbl->get_value(src, e_copy.id, &val);
                    ui->callback_depth--;
                    lnv_ui_flush_deferred_destroys_(ui);
                    if (lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK || st->reload_gen != gen_before ||
                        st->rows_gen != rows_gen_before) {
                        lnv_w_text_cache_fini_(ui, &probe_tc);
                        return 0.42f;
                    }
                    if (gr == LNV_OK) {
                        lnv_wpg_format_value_(&e_copy, &val, vbuf, sizeof(vbuf));
                        if (vbuf[0] != '\0') {
                            LnvUiTextParams_ tp;
                            LnvMeasureResult mr;
                            float extra = (val.type == LNV_VALUE_COLOR) ? 16.0f : 0.0f;
                            memset(&tp, 0, sizeof(tp));
                            tp.text = vbuf;
                            tp.text_len = strlen(vbuf);
                            tp.max_width = 0.0f;
                            tp.max_lines = 1u;
                            if (lnv_wpg_value_is_mono_(val.type)) tp.font_family_override = mono;
                            mr = lnv_w_text_cache_measure_(ui, n, &probe_tc, &tp);
                            if (mr.size.x + extra > max_val_w) max_val_w = mr.size.x + extra;
                        }
                    }
                }
            }
            lnv_w_text_cache_fini_(ui, &probe_tc);
            st->cached_max_name_w = max_name_w;
            st->cached_max_val_w = max_val_w;
            st->cached_measure_font_size = fs;
            st->cached_measure_fonts_ver = ui->fonts_version;
            st->cached_measure_text_key = lnv_uitext_key_(ui, n);
            (void)snprintf(st->cached_measure_mono, sizeof(st->cached_measure_mono), "%s", mono);
            st->cached_measure_valid = true;
            st->auto_measure_runs++;
        }

        {
            float need_name = st->cached_max_name_w + 22.0f;
            float need_val = st->cached_max_val_w + 18.0f;
            float chosen_name_w;
            if (need_val < 56.0f) need_val = 56.0f;
            if (need_name + need_val <= bounds_w) {
                /* Both columns fit completely: give names full needed width (at least 42%) without starving values. */
                chosen_name_w = fmaxf(need_name, bounds_w * 0.42f);
                if (chosen_name_w > bounds_w - need_val) chosen_name_w = bounds_w - need_val;
            } else {
                /* Narrow container: reserve enough room for formatted values (e.g. #2F6FEBFF) up to 50% of width. */
                float val_share = fminf(need_val, bounds_w * 0.50f);
                chosen_name_w = bounds_w - val_share;
            }
            r = chosen_name_w / bounds_w;
            if (r < 0.30f) r = 0.30f;
            if (r > 0.72f) r = 0.72f;
        }
    }
    return r;
}

static void lnv_wpg_format_float_roundtrip_(float f, char *buf, size_t cap)
{
    char cand[64];
    int sig, best_sig = 9;
    size_t out_len = 0u;
    if (buf == NULL || cap == 0u) return;
    if (!isfinite(f)) {
        (void)snprintf(buf, cap, "%s", isnan(f) ? "nan" : (f < 0.0f ? "-inf" : "inf"));
        return;
    }
    if (f == 0.0f) {
        (void)snprintf(buf, cap, "0");
        return;
    }
    for (sig = 1; sig <= 9; ++sig) {
        double parsed = 0.0;
        size_t consumed = 0u, clen = 0u;
        if (lnv_format_f64((double)f, sig, cand, sizeof(cand), &clen) == LNV_OK &&
            lnv_parse_f64(cand, clen, &parsed, &consumed) == LNV_OK &&
            consumed == clen && (float)parsed == f) {
            best_sig = sig;
            break;
        }
    }
    {
        float af = fabsf(f);
        int fmt_sig = best_sig;
        if (af >= 1.0f && af < 1e7f) {
            int exp10 = (int)floor(log10((double)af));
            if (exp10 + 1 > fmt_sig) fmt_sig = exp10 + 1;
            if (fmt_sig > 17) fmt_sig = 17;
        }
        if (lnv_format_f64((double)f, fmt_sig, buf, cap, &out_len) != LNV_OK) {
            buf[0] = '\0';
        }
    }
}

static void lnv_wpg_format_value_(const LnvPropertyEntry *e, const LnvValue *v, char *buf, size_t cap)
{
    if (buf == NULL || cap == 0u) return;
    buf[0] = '\0';
    if (v == NULL) return;
    switch (v->type) {
    case LNV_VALUE_BOOL:
        (void)snprintf(buf, cap, "%s", v->u.b ? "true" : "false");
        break;
    case LNV_VALUE_INT32:
        (void)snprintf(buf, cap, "%d", (int)v->u.i);
        break;
    case LNV_VALUE_FLOAT:
        lnv_wpg_format_float_roundtrip_(v->u.f, buf, cap);
        break;
    case LNV_VALUE_LENGTH:
        if (v->u.length.unit == LNV_UNIT_AUTO) {
            (void)snprintf(buf, cap, "auto");
        } else {
            char nb[64];
            const char *unit = "dp";
            lnv_wpg_format_float_roundtrip_(v->u.length.value, nb, sizeof(nb));
            switch (v->u.length.unit) {
            case LNV_UNIT_PX:      unit = " px"; break;
            case LNV_UNIT_PERCENT: unit = "%"; break;
            case LNV_UNIT_EM:      unit = " em"; break;
            case LNV_UNIT_FILL:    unit = "*"; break;
            default:               unit = " dp"; break;
            }
            (void)snprintf(buf, cap, "%s%s", nb, unit);
        }
        break;
    case LNV_VALUE_COLOR:
        (void)snprintf(buf, cap, "#%02X%02X%02X%02X", v->u.color.r, v->u.color.g, v->u.color.b, v->u.color.a);
        break;
    case LNV_VALUE_ENUM:
        if (e->enum_names != NULL && v->u.bits < e->enum_count && e->enum_names[v->u.bits] != NULL) {
            (void)snprintf(buf, cap, "%s", e->enum_names[v->u.bits]);
        } else {
            (void)snprintf(buf, cap, "%u", (unsigned)v->u.bits);
        }
        break;
    case LNV_VALUE_STRING:
        if (v->u.str.ptr != NULL && v->u.str.len > 0u) {
            size_t n = (v->u.str.len < cap - 1u) ? v->u.str.len : (cap - 1u);
            memcpy(buf, v->u.str.ptr, n);
            buf[n] = '\0';
        }
        break;
    case LNV_VALUE_POINT:
        (void)snprintf(buf, cap, "(%.1f, %.1f)", (double)v->u.vec2.x, (double)v->u.vec2.y);
        break;
    default:
        (void)snprintf(buf, cap, "-");
        break;
    }
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wpg_init_(const LnvWidgetSelf *self)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->self_node = self->node;
    st->self_ui = self->ui;
    st->editor_ctx.ui = self->ui;
    st->editor_ctx.pg_node = self->node;
    st->selected_row = -1;
    st->hovered_row = -1;
    return LNV_OK;
}

static void lnv_wpg_fini_(const LnvWidgetSelf *self)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    if (st == NULL) return;
    if (st->editor_node.id != 0u) {
        if (lnv_ui_get_node_(self->ui, st->editor_node) != NULL) {
            lnv_uitree_detach_internal_(self->ui, st->editor_node);
            (void)lnv_node_destroy(self->ui, st->editor_node);
        }
        st->editor_node.id = 0u;
    }
    lnv_w_text_cache_fini_(self->ui, &st->slider_val_tc);
    lnv_w_text_cache_fini_(self->ui, &st->desc_tc);
    lnv_w_text_cache_fini_(self->ui, &st->tip_tc);
    lnv_wpg_free_init_str_(self->ui->alloc, st);
    lnv_wpg_clear_rows_(self->ui, st);
    if (st->entries != NULL) {
        lnv_free(self->ui->alloc, st->entries, (size_t)st->entry_count * sizeof(LnvPropertyEntry),
                 LNV_ALIGNOF(LnvPropertyEntry));
    }
    if (st->groups != NULL) {
        lnv_free(self->ui->alloc, st->groups, (size_t)st->group_cap * sizeof(LnvWpgGroup_), LNV_ALIGNOF(LnvWpgGroup_));
    }
}

static LnvMeasureResult lnv_wpg_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float row_h = fmaxf(16.0f, lnv_wpg_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    float desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
    float nat_h;
    LnvThickness ins;
    LnvMeasureResult m;

    lnv_ui_icon_mark_needed_(self->ui, "chevron-down");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-left");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-right");

    if (st != NULL && n != NULL) {
        uint64_t fh = 0ull;
        (void)lnv_wpg_filter_text_(self->ui, n, &fh);
        if (fh != st->last_filter_hash) {
            (void)lnv_wpg_rebuild_rows_(self->ui, st, n);
        }
    }

    ins = lnv_uiscroll_insets_(self->ui, n);
    nat_h = (float)(st != NULL ? st->row_count : 0u) * row_h + desc_h + ins.top + ins.bottom;
    if (!isfinite(nat_h) || nat_h > 480.0f) nat_h = 480.0f;
    m.size.x = isfinite(c.max_width) ? c.max_width : 360.0f + ins.left + ins.right;
    m.size.y = isfinite(c.max_height) ? c.max_height : nat_h;
    m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(m.size.y, c.max_height));
    m.baseline = NAN;
    return m;
}

/* Where the rows are while nothing is scrolled: `list`, which is the grid without the descriptions, without contentInsets
 * and the bar. */
static LnvRect lnv_wpg_rows_rect_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect list)
{
    const LnvUiPropertyGridState_ *st = (const LnvUiPropertyGridState_ *)n->widget_state;
    LnvRect out = lnv_uiscroll_inside_(list, lnv_uiscroll_insets_(ui, n));
    out.w = fmaxf(0.0f, out.w - st->bar_space);
    return out;
}

static double lnv_wpg_max_scroll_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropertyGridState_ *st = (const LnvUiPropertyGridState_ *)n->widget_state;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    float row_h = fmaxf(16.0f, lnv_wpg_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    float desc_h = lnv_wpg_bool_prop_(ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
    float list_h;
    double total_h = (double)st->row_count * (double)row_h;
    if (desc_h > n->layout.bounds.h * 0.4f) desc_h = 0.0f;
    list_h = (st->last_list_h > 0.0f) ? st->last_list_h : fmaxf(0.0f, n->layout.bounds.h - desc_h);
    return list_h > 0.0f ? lnv_uiscroll_max_(total_h, (double)ins.top + (double)ins.bottom, (double)list_h) : 0.0;
}

static void lnv_wpg_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float row_h, ratio, desc_h, list_h, val_x, val_w, ry;
    bool is_rtl;
    LnvRect rows;
    LnvVec2 scroll;
    LnvUiNode_ *en;
    if (st == NULL || n == NULL) return;

    row_h = fmaxf(16.0f, lnv_wpg_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
    if (desc_h > content_rect.h * 0.4f) desc_h = 0.0f;
    list_h = fmaxf(0.0f, content_rect.h - desc_h);
    st->last_list_h = list_h;
    scroll = lnv_wpg_scroll_offset_(self->ui, n);
    if ((double)scroll.y > lnv_wpg_max_scroll_(self->ui, n)) { /* there is less to show than before */
        scroll.y = (float)lnv_wpg_max_scroll_(self->ui, n);
        (void)lnv_uiscroll_write_(self->ui, self->node, scroll);
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL) return;
    }

    st->bar = lnv_uisb_wanted_(self->ui, n, lnv_wpg_max_scroll_(self->ui, n) > 0.5);
    st->bar_space = st->bar && !lnv_uisb_overlay_(self->ui, n, true) ? LNV_W_SCROLLBAR_THICKNESS : 0.0f;

    if (st->editor_node.id == 0u) return;
    en = lnv_ui_get_node_(self->ui, st->editor_node);
    if (en == NULL) {
        st->editor_node.id = 0u;
        st->editor_active = false;
        return;
    }
    if (!st->editor_active || st->editor_row >= st->row_count) {
        uint32_t saved_lay = self->ui->in_layout_depth;
        self->ui->in_layout_depth = 0u;
        (void)lnv_node_set_enum(self->ui, st->editor_node, LNV_PROP_VISIBILITY, 2u);
        self->ui->in_layout_depth = saved_lay;
        return;
    }
    rows = lnv_wpg_rows_rect_(self->ui, n, lnv_rect(content_rect.x, content_rect.y, content_rect.w, list_h));
    ry = rows.y + (float)st->editor_row * row_h - scroll.y;
    if (ry + row_h <= content_rect.y || ry >= content_rect.y + list_h) {
        uint32_t saved_lay = self->ui->in_layout_depth;
        self->ui->in_layout_depth = 0u;
        (void)lnv_node_set_enum(self->ui, st->editor_node, LNV_PROP_VISIBILITY, 2u);
        self->ui->in_layout_depth = saved_lay;
        return;
    }

    ratio = lnv_wpg_effective_ratio_(self->ui, n, st, rows.w);
    is_rtl = (n->layout_cache.direction == 2u);
    if (is_rtl) {
        val_x = rows.x;
        val_w = fmaxf(0.0f, rows.w - rows.w * ratio);
    } else {
        float name_w = rows.w * ratio;
        val_x = rows.x + name_w;
        val_w = fmaxf(0.0f, rows.w - name_w);
    }
    {
        float pad = 4.0f;
        float ex = val_x + pad;
        float ew = fmaxf(12.0f, val_w - pad * 2.0f);
        float eh = fmaxf(14.0f, row_h - 4.0f);
        float ey = ry + floorf((row_h - eh) * 0.5f);
        uint32_t saved_lay;
        if (st->editor_type == LNV_VALUE_COLOR) {
            if (!is_rtl) ex += 18.0f;
            ew = fmaxf(12.0f, ew - 18.0f);
        } else if (st->editor_widget_id == LNV_WIDGET_SLIDER) {
            float ro = fminf(LNV_WPG_SLIDER_READOUT_W, ew * 0.35f);
            if (is_rtl) ex += ro;
            ew = fmaxf(12.0f, ew - ro);
        }
        saved_lay = self->ui->in_layout_depth;
        self->ui->in_layout_depth = 0u;
        (void)lnv_node_set_enum(self->ui, st->editor_node, LNV_PROP_VISIBILITY, 0u);
        self->ui->in_layout_depth = saved_lay;
        (void)lnv_uistyle_reconcile_node_ext_(self->ui, st->editor_node);
        en = lnv_ui_get_node_(self->ui, st->editor_node);
        if (en != NULL) {
            LnvConstraints ic = {0.0f, ew, 0.0f, eh};
            (void)lnv_uilay_measure_node_ext_(self->ui, en, ic);
            en = lnv_ui_get_node_(self->ui, st->editor_node);
            if (en != NULL) {
                lnv_uilay_arrange_node_ext_(self->ui, en, lnv_rect(ex, ey, ew, eh), lnv_vec2(0.0f, 0.0f));
            }
        }
    }
}

static void lnv_wpg_measure_hover_tip_(LnvUi *ui, const LnvUiNode_ *n, LnvUiPropertyGridState_ *st,
                                       const char *label, float bounds_w);

static void lnv_wpg_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvColor8 bg, hdr_bg, border_c, border_strong_c, accent_c, focus_c, text_c, muted_c, sel_c, hover_c, stripe_c;
    LnvCornerRadii rad;
    LnvPaint p_bg, p_hdr, p_border, p_border_strong, p_sel, p_hover, p_stripe, p_accent;
    LnvStroke outer_s;
    float row_h, ratio, desc_h, list_h, split_x, name_x, name_w, val_x, val_w, first_y;
    LnvThickness ins;
    LnvRect box;
    LnvVec2 scroll;
    uint32_t first_row, last_row, r;
    bool is_rtl, focused, focus_visible, drew_row_focus = false;
    const char *hover_tip_text = NULL;
    float hover_tip_y = 0.0f;
    if (st == NULL || n == NULL) return;

    bg = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(0xFAu, 0xFBu, 0xFCu, 0xFFu));
    hdr_bg = lnv_w_theme_color_(self->ui, n, "color.surfaceSubtle", lnv_color8(0xECu, 0xEFu, 0xF4u, 0xFFu));
    border_c = lnv_w_theme_color_(self->ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
    border_strong_c = lnv_w_theme_color_(self->ui, n, "color.borderStrong", border_c);
    accent_c = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    focus_c = lnv_w_theme_color_(self->ui, n, "color.focusRing", accent_c);
    (void)focus_c;
    text_c = lnv_w_effective_fg_(self->ui, n);
    muted_c = lnv_w_theme_color_(self->ui, n, "color.textMuted", lnv_w_color_with_alpha_(text_c, 0.72f));
    sel_c = lnv_w_theme_color_(self->ui, n, "color.list.selected",
                               lnv_color8(accent_c.r, accent_c.g, accent_c.b, 42u));
    hover_c = lnv_w_theme_color_(self->ui, n, "color.list.hover",
                                 lnv_color8(accent_c.r, accent_c.g, accent_c.b, 20u));
    stripe_c = lnv_w_color_with_alpha_(hdr_bg, 0.42f);
    rad = lnv_w_theme_radii_(self->ui, n, "radius.sm", 5.0f);
    is_rtl = (n->layout_cache.direction == 2u);
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    focus_visible = (n->states & LNV_STATE_FOCUS_VISIBLE) != 0u;

    p_bg = lnv_paint_solid(bg);
    p_hdr = lnv_paint_solid(hdr_bg);
    p_border = lnv_paint_solid(lnv_w_color_with_alpha_(border_c, 0.72f));
    p_border_strong = lnv_paint_solid(border_strong_c);
    p_sel = lnv_paint_solid(sel_c);
    p_hover = lnv_paint_solid(hover_c);
    p_stripe = lnv_paint_solid(stripe_c);
    p_accent = lnv_paint_solid(accent_c);

    lnv_canvas_fill_rounded_rect(canvas, bounds, rad, &p_bg);

    row_h = fmaxf(16.0f, lnv_wpg_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
    if (desc_h > bounds.h * 0.4f) desc_h = 0.0f;
    list_h = fmaxf(0.0f, bounds.h - desc_h);
    ins = lnv_uiscroll_insets_(self->ui, n);
    box = bounds;
    { /* as wide as the rows */
        LnvRect rows = lnv_wpg_rows_rect_(self->ui, n, lnv_rect(box.x, box.y, box.w, list_h));
        bounds.x = rows.x;
        bounds.w = rows.w;
        first_y = rows.y;
    }
    ratio = lnv_wpg_effective_ratio_(self->ui, n, st, bounds.w);
    if (is_rtl) {
        name_w = bounds.w * ratio;
        val_x = bounds.x;
        val_w = fmaxf(0.0f, bounds.w - name_w);
        split_x = bounds.x + val_w;
        name_x = split_x;
    } else {
        name_x = bounds.x;
        name_w = bounds.w * ratio;
        split_x = bounds.x + name_w;
        val_x = split_x;
        val_w = fmaxf(0.0f, bounds.w - name_w);
    }
    scroll = lnv_wpg_scroll_offset_(self->ui, n);
    st->last_list_h = list_h;

    lnv_wpg_row_range_(scroll.y - ins.top, list_h, row_h, st->row_count, &first_row, &last_row);

    float scale = lnv_ui_effective_content_scale_(self->ui, n->self_handle);
    float list_bottom = lnv_w_snap_px_(bounds.y + list_h, scale);
    lnv_uidraw_push_clip_rect_(self->ui, canvas, lnv_rect(bounds.x + 1.0f, bounds.y + 1.0f,
                                                          fmaxf(0.0f, bounds.w - 2.0f),
                                                          fmaxf(0.0f, list_bottom - (bounds.y + 1.0f))));
    for (r = first_row; r < last_row && r < st->row_count; ++r) {
        LnvWpgRow_ *rw = &st->rows[r];
        float ry = first_y + (float)r * row_h - scroll.y;
        LnvRect rr = lnv_rect(bounds.x + 1.0f, ry, fmaxf(0.0f, bounds.w - 2.0f), row_h);
        LnvUiTextParams_ tp;

        if (rw->is_group_header) {
            const char *gname = st->groups[rw->group_idx].name_ptr;
            const char *icon_name =
                st->groups[rw->group_idx].collapsed ? (is_rtl ? "chevron-left" : "chevron-right") : "chevron-down";
            float ix = is_rtl ? (bounds.x + bounds.w - 18.0f) : (bounds.x + 8.0f);
            float tx = is_rtl ? (bounds.x + 10.0f) : (bounds.x + 24.0f);
            LnvRect ibox = lnv_rect(ix, ry + (row_h - 10.0f) * 0.5f, 10.0f, 10.0f);
            lnv_canvas_fill_rect(canvas, rr, &p_hdr);
            if ((int32_t)r == st->selected_row) {
                float bar_x = is_rtl ? (rr.x + rr.w - 2.5f) : rr.x;
                lnv_canvas_fill_rect(canvas, lnv_rect(bar_x, ry + 2.0f, 2.5f, fmaxf(0.0f, row_h - 4.0f)), &p_accent);
                if (focus_visible) {
                    lnv_w_draw_row_focus_ring_(self->ui, n, canvas,
                                               lnv_rect(rr.x + 0.5f, ry + 0.5f, fmaxf(0.0f, rr.w - 1.0f),
                                                        fmaxf(0.0f, row_h - 1.5f)),
                                               lnv_corner_radii(2.0f));
                    drew_row_focus = true;
                }
            }
            lnv_ui_icon_draw_(self->ui, canvas, icon_name, ibox, muted_c);
            memset(&tp, 0, sizeof(tp));
            tp.text = gname;
            tp.text_len = strlen(gname);
            tp.max_width = fmaxf(8.0f, bounds.w - 34.0f);
            tp.max_lines = 1u;
            tp.align = 0u;
            tp.overflow = 1u;
            (void)lnv_w_text_cache_measure_(self->ui, n, &rw->name_tc, &tp);
            lnv_w_text_cache_draw_(self->ui, canvas, &rw->name_tc,
                                   lnv_vec2(tx, ry + fmaxf(0.0f, (row_h - rw->name_tc.measured_h) * 0.5f)),
                                   rr, true, text_c);
            lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x + 1.0f, ry + row_h - 1.0f,
                                                           fmaxf(0.0f, bounds.w - 2.0f), 1.0f, scale),
                                 &p_border_strong);
        } else {
            const LnvPropertyEntry *e = &st->entries[rw->entry_idx];
            const char *label = (e->display_name_utf8 != NULL) ? e->display_name_utf8 : e->name_utf8;
            LnvValue val;
            char vbuf[96];

            if ((int32_t)r == st->selected_row) {
                lnv_canvas_fill_rect(canvas, rr, &p_sel);
                {
                    float bar_x = is_rtl ? (rr.x + rr.w - 2.5f) : rr.x;
                    lnv_canvas_fill_rect(canvas, lnv_rect(bar_x, ry + 2.0f, 2.5f, fmaxf(0.0f, row_h - 4.0f)),
                                         &p_accent);
                }
                if (focused && focus_visible) {
                    lnv_w_draw_row_focus_ring_(self->ui, n, canvas,
                                               lnv_rect(rr.x + 0.5f, ry + 0.5f, fmaxf(0.0f, rr.w - 1.0f),
                                                        fmaxf(0.0f, row_h - 1.5f)),
                                               lnv_corner_radii(2.0f));
                    drew_row_focus = true;
                }
            } else if ((int32_t)r == st->hovered_row) {
                lnv_canvas_fill_rect(canvas, rr, &p_hover);
            } else if ((r & 1u) != 0u) {
                lnv_canvas_fill_rect(canvas, rr, &p_stripe);
            }

            if (label != NULL) {
                float pad_lead = 10.0f;
                float pad_trail = 8.0f;
                float avail_w = fmaxf(8.0f, name_w - pad_lead - pad_trail);
                float nx = is_rtl ? (name_x + pad_trail) : (name_x + pad_lead);
                memset(&tp, 0, sizeof(tp));
                tp.text = label;
                tp.text_len = strlen(label);
                tp.max_width = avail_w;
                tp.max_lines = 1u;
                tp.align = 0u;
                tp.overflow = 1u;
                (void)lnv_w_text_cache_measure_(self->ui, n, &rw->name_tc, &tp);
                lnv_w_text_cache_draw_(
                    self->ui, canvas, &rw->name_tc,
                    lnv_vec2(nx, ry + fmaxf(0.0f, (row_h - rw->name_tc.measured_h) * 0.5f)),
                    lnv_rect(name_x + 4.0f, ry, fmaxf(0.0f, name_w - 8.0f), row_h), true,
                    e->read_only ? muted_c : text_c);
                if ((int32_t)r == st->hovered_row && rw->name_tc.truncated) {
                    hover_tip_text = label;
                    hover_tip_y = ry;
                }
            }

            {
                LnvResult gr = LNV_ERR_NOT_FOUND;
                memset(&val, 0, sizeof(val));
                if (st->source != NULL && st->source->vtbl != NULL && st->source->vtbl->get_value != NULL) {
                    uint32_t gen_before = st->reload_gen;
                    uint32_t rows_gen_before = st->rows_gen;
                    LnvPropertyEntry e_copy = *e;
                    LnvPropertySource *src = st->source;
                    self->ui->callback_depth++;
                    gr = src->vtbl->get_value(src, e_copy.id, &val);
                    self->ui->callback_depth--;
                    lnv_ui_flush_deferred_destroys_(self->ui);
                    if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) != LNV_OK || st->reload_gen != gen_before ||
                        st->rows_gen != rows_gen_before || r >= st->row_count ||
                        st->rows[r].entry_idx >= st->entry_count) {
                        lnv_canvas_pop(canvas);
                        return;
                    }
                    e = &st->entries[st->rows[r].entry_idx];
                    rw = &st->rows[r];
                }
                if (gr == LNV_OK) {
                float pad_v = 8.0f;
                float vx = val_x + pad_v;
                float vavail = fmaxf(8.0f, val_w - pad_v * 2.0f);
                if (val.type == LNV_VALUE_COLOR) {
                    float sw_x = is_rtl ? (val_x + val_w - pad_v - 12.0f) : vx;
                    LnvRect sw_r = lnv_rect(sw_x, ry + (row_h - 12.0f) * 0.5f, 12.0f, 12.0f);
                    LnvPaint sw = lnv_paint_solid(val.u.color);
                    LnvStroke sw_st;
                    memset(&sw_st, 0, sizeof(sw_st));
                    sw_st.width = 1.0f;
                    sw_st.align = LNV_STROKE_INSIDE;
                    lnv_canvas_fill_rounded_rect(canvas, sw_r, lnv_corner_radii(2.5f), &sw);
                    lnv_canvas_stroke_rounded_rect(canvas, sw_r, lnv_corner_radii(2.5f), &sw_st, &p_border_strong);
                    if (!is_rtl) vx += 16.0f;
                    vavail = fmaxf(8.0f, vavail - 16.0f);
                }
                if (st->editor_active && st->editor_row == r) {
                    if (st->editor_widget_id == LNV_WIDGET_SLIDER) {
                        float ro = fminf(LNV_WPG_SLIDER_READOUT_W, fmaxf(0.0f, val_w - 8.0f) * 0.35f);
                        float rx = is_rtl ? (val_x + 4.0f) : (val_x + val_w - ro - 4.0f);
                        lnv_wpg_format_value_(e, &val, vbuf, sizeof(vbuf));
                        if (vbuf[0] != '\0' && ro > 8.0f) {
                            memset(&tp, 0, sizeof(tp));
                            tp.text = vbuf;
                            tp.text_len = strlen(vbuf);
                            tp.max_width = fmaxf(4.0f, ro - 4.0f);
                            tp.max_lines = 1u;
                            tp.align = 2u;
                            tp.overflow = 1u;
                            tp.font_family_override = lnv_w_theme_string_(self->ui, n, "font.mono", "monospace");
                            (void)lnv_w_text_cache_measure_(self->ui, n, &st->slider_val_tc, &tp);
                            lnv_w_text_cache_draw_(
                                self->ui, canvas, &st->slider_val_tc,
                                lnv_vec2(rx, ry + fmaxf(0.0f, (row_h - st->slider_val_tc.measured_h) * 0.5f)),
                                lnv_rect(rx, ry, ro, row_h), true, text_c);
                        }
                    }
                } else {
                    lnv_wpg_format_value_(e, &val, vbuf, sizeof(vbuf));
                    if (vbuf[0] != '\0') {
                        memset(&tp, 0, sizeof(tp));
                        tp.text = vbuf;
                        tp.text_len = strlen(vbuf);
                        tp.max_width = vavail;
                        tp.max_lines = 1u;
                        tp.align = 0u;
                        tp.overflow = 1u;
                        if (lnv_wpg_value_is_mono_(val.type)) {
                            tp.font_family_override = lnv_w_theme_string_(self->ui, n, "font.mono", "monospace");
                        }
                        (void)lnv_w_text_cache_measure_(self->ui, n, &rw->val_tc, &tp);
                        lnv_w_text_cache_draw_(self->ui, canvas, &rw->val_tc,
                                               lnv_vec2(vx, ry + fmaxf(0.0f, (row_h - rw->val_tc.measured_h) * 0.5f)),
                                               lnv_rect(val_x + 4.0f, ry, fmaxf(0.0f, val_w - 8.0f), row_h), true, text_c);
                    }
                }
            }
            }
            lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(split_x, ry,
                                                           (st->dragging_split || st->hovered_split) ? 2.0f : 1.0f,
                                                           row_h, scale),
                                 (st->dragging_split || st->hovered_split) ? &p_accent : &p_border);
            lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x + 1.0f, ry + row_h - 1.0f,
                                                           fmaxf(0.0f, bounds.w - 2.0f), 1.0f, scale),
                                 &p_border);
        }
    }

    lnv_canvas_pop(canvas);

    bounds = box;
    if (desc_h > 0.0f) {
        LnvRect dr = lnv_rect(bounds.x + 1.0f, list_bottom, fmaxf(0.0f, bounds.w - 2.0f),
                              fmaxf(0.0f, lnv_w_snap_px_(bounds.y + bounds.h - 1.0f, scale) - list_bottom));
        int32_t info_row = st->selected_row;
        if ((info_row < 0 || (uint32_t)info_row >= st->row_count || st->rows[info_row].is_group_header) &&
            st->hovered_row >= 0 && (uint32_t)st->hovered_row < st->row_count &&
            !st->rows[st->hovered_row].is_group_header) {
            info_row = st->hovered_row;
        }
        lnv_canvas_fill_rect(canvas, dr, &p_hdr);
        lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(dr.x, dr.y, dr.w, 1.0f, scale), &p_border_strong);
        if (info_row >= 0 && (uint32_t)info_row < st->row_count && !st->rows[info_row].is_group_header) {
            const LnvPropertyEntry *e = &st->entries[st->rows[info_row].entry_idx];
            const char *full_name = (e->display_name_utf8 != NULL) ? e->display_name_utf8 : e->name_utf8;
            const char *desc = e->description_utf8;
            char fbuf[320];
            fbuf[0] = '\0';
            if (full_name != NULL && desc != NULL && desc[0] != '\0') {
                (void)snprintf(fbuf, sizeof(fbuf), "%s: %s", full_name, desc);
            } else if (full_name != NULL) {
                (void)snprintf(fbuf, sizeof(fbuf), "%s", full_name);
            } else if (desc != NULL) {
                (void)snprintf(fbuf, sizeof(fbuf), "%s", desc);
            }
            if (fbuf[0] != '\0') {
                LnvUiTextParams_ tp;
                memset(&tp, 0, sizeof(tp));
                tp.text = fbuf;
                tp.text_len = strlen(fbuf);
                tp.max_width = fmaxf(8.0f, dr.w - 16.0f);
                tp.max_lines = 2u;
                tp.align = 0u;
                tp.wrap = 1u;
                tp.overflow = 1u;
                (void)lnv_w_text_cache_measure_(self->ui, n, &st->desc_tc, &tp);
                lnv_w_text_cache_draw_(self->ui, canvas, &st->desc_tc,
                                       lnv_vec2(dr.x + 8.0f, dr.y + 6.0f), dr, true, muted_c);
            }
        }
    }

    /* Full-name hover tooltip pill (wrapped, never re-ellipsized; drawn above list/desc so full
     * identifier stays readable even in narrow 150 DIP inspector panels, KI-179). */
    if (hover_tip_text != NULL) {
        LnvColor8 tip_bg = lnv_w_theme_color_(self->ui, n, "color.surface.menu", hdr_bg);
        LnvPaint p_tip = lnv_paint_solid(tip_bg);
        LnvStroke tip_s;
        float tw, th, tx, ty;
        LnvRect in = lnv_uiscroll_inside_(bounds, ins); /* not behind what floats over the rows */
        if (ins.bottom <= 0.0f) in.h = fmaxf(0.0f, bounds.h - ins.top);
        else in.h = fmaxf(0.0f, list_h - ins.top - ins.bottom);
        lnv_wpg_measure_hover_tip_(self->ui, n, st, hover_tip_text, in.w);
        tw = fminf(fmaxf(24.0f, in.w - 12.0f), ceilf(st->tip_tc.measured_w) + 14.0f);
        th = fminf(fmaxf(22.0f, in.h - 4.0f), fmaxf(22.0f, ceilf(st->tip_tc.measured_h) + 8.0f));
        tx = is_rtl ? (in.x + in.w - tw - 6.0f) : (in.x + 6.0f);
        ty = hover_tip_y + row_h + 2.0f;
        if (ty + th > in.y + in.h - 2.0f) ty = hover_tip_y - th - 2.0f;
        if (ty < in.y + 2.0f) ty = in.y + 2.0f;
        lnv_uifx_draw_card_ground_(self->ui, canvas, n, "shadow.3", "material.popup", lnv_rect(tx, ty, tw, th),
                                   lnv_corner_radii(4.0f));
        lnv_canvas_fill_rounded_rect(canvas, lnv_rect(tx, ty, tw, th), lnv_corner_radii(4.0f), &p_tip);
        memset(&tip_s, 0, sizeof(tip_s));
        tip_s.width = 1.0f;
        tip_s.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, lnv_rect(tx, ty, tw, th), lnv_corner_radii(4.0f), &tip_s,
                                       &p_border_strong);
        lnv_w_text_cache_draw_(self->ui, canvas, &st->tip_tc,
                               lnv_vec2(tx + 7.0f, ty + fmaxf(0.0f, (th - st->tip_tc.measured_h) * 0.5f)),
                               lnv_rect(tx + 4.0f, ty, fmaxf(0.0f, tw - 8.0f), th), true, text_c);
    }

    memset(&outer_s, 0, sizeof(outer_s));
    outer_s.width = 1.0f;
    outer_s.align = LNV_STROKE_INSIDE;
    {
        LnvPaint p_outer = lnv_paint_solid(border_c);
        lnv_canvas_stroke_rounded_rect(canvas, bounds, rad, &outer_s, &p_outer);
    }
    /* Circle only the focused row when drawn; if FOCUS_VISIBLE and no row focus was drawn (e.g. scrolled out of view), draw outer ring. */
    if (focus_visible && !drew_row_focus) {
        lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, rad);
        st->last_focus_ring_mode = 2u;
    } else {
        st->last_focus_ring_mode = drew_row_focus ? 1u : 0u;
    }
}

uint8_t lnv_wpg_last_focus_ring_mode_for_test_(const LnvUi *ui, LnvNode node)
{
    LnvUiPropertyGridState_ *st = NULL;
    if (lnv_wpg_resolve_(ui, node, &st, NULL) != LNV_OK || st == NULL) return 0u;
    return st->last_focus_ring_mode;
}

uint32_t lnv_wpg_auto_measure_runs_for_test_(const LnvUi *ui, LnvNode node)
{
    LnvUiPropertyGridState_ *st = NULL;
    if (lnv_wpg_resolve_(ui, node, &st, NULL) != LNV_OK || st == NULL) return 0u;
    return st->auto_measure_runs;
}

void lnv_wpg_format_value_for_test_(const LnvValue *v, char *buf, size_t cap)
{
    LnvPropertyEntry empty;
    memset(&empty, 0, sizeof(empty));
    lnv_wpg_format_value_(&empty, v, buf, cap);
}

static void lnv_wpg_measure_hover_tip_(LnvUi *ui, const LnvUiNode_ *n, LnvUiPropertyGridState_ *st,
                                       const char *label, float bounds_w)
{
    LnvUiTextParams_ tp;
    memset(&tp, 0, sizeof(tp));
    tp.text = label;
    tp.text_len = strlen(label);
    tp.max_width = fmaxf(24.0f, bounds_w - 20.0f);
    tp.max_lines = 0u; /* unlimited lines so long unspaced names wrap fully without re-ellipsizing (KI-179) */
    tp.wrap = 2u;      /* LNV_TEXT_WRAP_CHAR: guaranteed wrap for long camelCase identifiers */
    tp.overflow = 0u;
    (void)lnv_w_text_cache_measure_(ui, n, &st->tip_tc, &tp);
}

static int32_t lnv_wpg_row_at_point_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropertyGridState_ *st,
                                     LnvVec2 pos)
{
    float row_h, desc_h, list_h;
    LnvThickness ins;
    LnvVec2 scroll;
    double raw;
    if (st->row_count == 0u || !isfinite(pos.x) || !isfinite(pos.y)) return -1;
    row_h = fmaxf(16.0f, lnv_wpg_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    desc_h = lnv_wpg_bool_prop_(ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
    if (desc_h > n->layout.bounds.h * 0.4f) desc_h = 0.0f;
    list_h = fmaxf(0.0f, n->layout.bounds.h - desc_h);
    ins = lnv_uiscroll_insets_(ui, n);
    if (pos.x < ins.left || pos.x >= n->layout.bounds.w - ins.right || pos.y < 0.0f || pos.y >= list_h) {
        return -1;
    }
    scroll = lnv_wpg_scroll_offset_(ui, n);
    if (!isfinite(scroll.y)) return -1;
    raw = floor(((double)pos.y - (double)ins.top + (double)scroll.y) / (double)row_h);
    if (!isfinite(raw) || raw < 0.0 || raw >= (double)st->row_count) return -1;
    return (int32_t)raw;
}

bool lnv_wpg_hover_tip_for_test_(LnvUi *ui, LnvNode pg, int32_t *out_hovered_row,
                                 bool *out_name_truncated, bool *out_tip_truncated, uint32_t *out_tip_lines)
{
    const LnvUiNode_ *n;
    LnvUiPropertyGridState_ *st;
    const LnvWpgRow_ *rw;
    const LnvPropertyEntry *e;
    const char *label;
    float name_ratio, name_w, avail_w;
    LnvRect rows;
    LnvUiTextParams_ tp;
    if (out_hovered_row != NULL) *out_hovered_row = -1;
    if (out_name_truncated != NULL) *out_name_truncated = false;
    if (out_tip_truncated != NULL) *out_tip_truncated = false;
    if (out_tip_lines != NULL) *out_tip_lines = 0u;
    if (ui == NULL) return false;
    n = lnv_ui_get_node_(ui, pg);
    if (n == NULL || n->widget_id != LNV_WIDGET_PROPERTY_GRID || n->widget_state == NULL) return false;
    st = (LnvUiPropertyGridState_ *)n->widget_state;
    if (out_hovered_row != NULL) *out_hovered_row = st->hovered_row;
    if (st->hovered_row < 0 || (uint32_t)st->hovered_row >= st->row_count) return true;
    rw = &st->rows[st->hovered_row];
    if (rw->is_group_header) return true;
    e = &st->entries[rw->entry_idx];
    label = (e->display_name_utf8 != NULL) ? e->display_name_utf8 : e->name_utf8;
    if (label == NULL) return true;
    rows = lnv_wpg_rows_rect_(ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, st->last_list_h));
    name_ratio = lnv_wpg_effective_ratio_(ui, n, st, rows.w);
    name_w = floorf(rows.w * name_ratio);
    avail_w = fmaxf(8.0f, name_w - 18.0f);
    memset(&tp, 0, sizeof(tp));
    tp.text = label;
    tp.text_len = strlen(label);
    tp.max_width = avail_w;
    tp.max_lines = 1u;
    tp.overflow = 1u;
    (void)lnv_w_text_cache_measure_(ui, n, &st->rows[st->hovered_row].name_tc, &tp);
    if (out_name_truncated != NULL) *out_name_truncated = st->rows[st->hovered_row].name_tc.truncated;
    if (st->rows[st->hovered_row].name_tc.truncated) {
        lnv_wpg_measure_hover_tip_(ui, n, st, label, rows.w + st->bar_space);
        if (out_tip_truncated != NULL) *out_tip_truncated = st->tip_tc.truncated;
        if (out_tip_lines != NULL && st->tip_tc.layout != NULL) {
            LnvTextMetrics tm;
            memset(&tm, 0, sizeof(tm));
            lnv_text_layout_metrics(st->tip_tc.layout, &tm);
            *out_tip_lines = tm.line_count;
        }
    }
    return true;
}

static void lnv_wpg_set_scroll_y_(LnvUi *ui, LnvNode pg_node, const LnvUiNode_ *n, double next_y)
{
    LnvVec2 scroll = lnv_wpg_scroll_offset_(ui, n);
    double max_y = lnv_wpg_max_scroll_(ui, n);
    lnv_uiscroll_moved_(ui, pg_node);
    if (!isfinite(next_y)) return;
    if (next_y < 0.0) next_y = 0.0;
    if (next_y > max_y) next_y = max_y;
    if (fabs(next_y - (double)scroll.y) <= 0.001) return;
    if (!lnv_uiscroll_write_(ui, pg_node, lnv_vec2(scroll.x, (float)next_y))) return;
    lnv_ui_mark_node_dirty_handle_(ui, pg_node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

static void lnv_wpg_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    double max_y = lnv_wpg_max_scroll_(ui, n);
    double cur_y = fmin(fmax(0.0, (double)lnv_wpg_scroll_offset_(ui, n).y), max_y);
    io_range->back[1] = cur_y;
    io_range->forward[1] = max_y - cur_y;
}

static void lnv_wpg_scroll_by_(LnvUi *ui, LnvNode pg_node, LnvVec2 delta)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, pg_node);
    double cur_y;
    if (n == NULL) return;
    cur_y = fmin(fmax(0.0, (double)lnv_wpg_scroll_offset_(ui, n).y), lnv_wpg_max_scroll_(ui, n));
    lnv_wpg_set_scroll_y_(ui, pg_node, n, cur_y + (double)delta.y);
}

static void lnv_wpg_ensure_row_visible_(LnvUi *ui, LnvNode pg_node, LnvUiPropertyGridState_ *st,
                                        const LnvUiNode_ *n, uint32_t row_idx)
{
    float row_h = fmaxf(16.0f, lnv_wpg_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    float desc_h = lnv_wpg_bool_prop_(ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
    float list_h;
    LnvVec2 scroll = lnv_wpg_scroll_offset_(ui, n);
    double cur_y = (double)scroll.y;
    double top, bot;
    if (desc_h > n->layout.bounds.h * 0.4f) desc_h = 0.0f;
    list_h = (st->last_list_h > 0.0f) ? st->last_list_h : fmaxf(0.0f, n->layout.bounds.h - desc_h);
    if (list_h <= 0.0f) return;
    top = (double)row_idx * (double)row_h;
    bot = top + (double)row_h;
    lnv_wpg_set_scroll_y_(ui, pg_node, n,
                          lnv_uiscroll_nearest_(cur_y, top, bot,
                                                (double)lnv_wpg_rows_rect_(ui, n, lnv_rect(0.0f, 0.0f, 0.0f, list_h)).h));
}

static void lnv_wpg_commit_editor_(LnvUi *ui, LnvNode pg_node, bool close_after, bool restore_focus)
{
    LnvUiPropertyGridState_ *st = NULL;
    LnvNode ed;
    LnvWidgetClassId wid;
    LnvValueType etype;
    LnvLengthUnit lunit;
    uint32_t prop_id, gen;
    LnvValue out_v;
    bool have_val = false;
    bool changed = false;
    char *heap_str = NULL;
    size_t heap_str_cap = 0u;

    if (lnv_wpg_resolve_(ui, pg_node, &st, NULL) != LNV_OK) return;
    if (!st->editor_active || st->editor_syncing || st->editor_node.id == 0u) return;

    ed = st->editor_node;
    wid = st->editor_widget_id;
    etype = st->editor_type;
    lunit = st->editor_len_unit;
    prop_id = st->editor_prop_id;
    gen = st->editor_gen;
    memset(&out_v, 0, sizeof(out_v));

    if (wid == LNV_WIDGET_SPIN_BOX) {
        double dv = 0.0;
        if (lnv_spin_box_get_value(ui, ed, &dv) == LNV_OK && isfinite(dv)) {
            if (etype == LNV_VALUE_INT32) {
                double rounded = round(dv);
                if (rounded < -2147483648.0) rounded = -2147483648.0;
                if (rounded > 2147483647.0) rounded = 2147483647.0;
                out_v.type = LNV_VALUE_INT32;
                out_v.u.i = (int32_t)rounded;
                have_val = true;
            } else if (etype == LNV_VALUE_LENGTH) {
                out_v.type = LNV_VALUE_LENGTH;
                out_v.u.length.value = (float)dv;
                out_v.u.length.unit = lunit;
                have_val = true;
            } else {
                out_v.type = LNV_VALUE_FLOAT;
                out_v.u.f = (float)dv;
                have_val = true;
            }
        }
    } else if (wid == LNV_WIDGET_SLIDER) {
        LnvValue sv;
        if (lnv_node_get(ui, ed, LNV_PROP_VALUE, &sv) == LNV_OK && sv.type == LNV_VALUE_FLOAT && isfinite(sv.u.f)) {
            if (etype == LNV_VALUE_LENGTH) {
                out_v.type = LNV_VALUE_LENGTH;
                out_v.u.length.value = sv.u.f;
                out_v.u.length.unit = lunit;
                have_val = true;
            } else {
                out_v.type = LNV_VALUE_FLOAT;
                out_v.u.f = sv.u.f;
                have_val = true;
            }
        }
    } else if (wid == LNV_WIDGET_TEXT_FIELD) {
        LnvValue tv;
        if (lnv_node_get(ui, ed, LNV_PROP_TEXT, &tv) == LNV_OK && tv.type == LNV_VALUE_STRING) {
            const char *tptr = (tv.u.str.ptr != NULL) ? tv.u.str.ptr : "";
            size_t tlen = (tv.u.str.ptr != NULL) ? tv.u.str.len : 0u;
            if (etype == LNV_VALUE_COLOR) {
                LnvColor8 col;
                if (lnv_wpg_parse_hex_color_(tptr, tlen, &col)) {
                    out_v.type = LNV_VALUE_COLOR;
                    out_v.u.color = col;
                    have_val = true;
                }
            } else if (etype == LNV_VALUE_STRING) {
                if (tlen == st->editor_init_str_len &&
                    (tlen == 0u || memcmp(tptr, st->editor_init_str, tlen) == 0)) {
                    have_val = false;
                } else {
                    if (tlen > 0u) {
                        heap_str_cap = tlen + 1u;
                        heap_str = (char *)lnv_alloc(ui->alloc, heap_str_cap, 1u);
                        if (heap_str != NULL) {
                            memcpy(heap_str, tptr, tlen);
                            heap_str[tlen] = '\0';
                            out_v.type = LNV_VALUE_STRING;
                            out_v.u.str.ptr = heap_str;
                            out_v.u.str.len = tlen;
                            have_val = true;
                            changed = true;
                        }
                    } else {
                        out_v.type = LNV_VALUE_STRING;
                        out_v.u.str.ptr = "";
                        out_v.u.str.len = 0u;
                        have_val = true;
                        changed = true;
                    }
                }
            }
        }
    }

    if (have_val && etype != LNV_VALUE_STRING) {
        LnvValue cmp_ref = st->editor_did_write ? st->editor_last_val : st->editor_init_val;
        changed = !st->editor_has_init_val || !lnv_wpg_values_equal_(&out_v, &cmp_ref);
    }

    if (have_val && changed) {
        LnvResult sr;
        if (etype != LNV_VALUE_STRING) {
            st->editor_did_write = true;
            st->editor_last_val = out_v;
        }
        sr = lnv_property_grid_set_value(ui, pg_node, prop_id, &out_v);
        LNV_UNUSED(sr);
    }
    if (heap_str != NULL) {
        lnv_free(ui->alloc, heap_str, heap_str_cap, 1u);
    }
    if (close_after && lnv_wpg_resolve_(ui, pg_node, &st, NULL) == LNV_OK && st->editor_gen == gen) {
        lnv_wpg_close_editor_(ui, pg_node, restore_focus);
    }
}

static void lnv_wpg_ed_submit_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWpgEditorCtx_ *ctx = (LnvWpgEditorCtx_ *)user;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    if (ctx == NULL) return;
    lnv_wpg_commit_editor_(ctx->ui, ctx->pg_node, true, true);
}

static void lnv_wpg_ed_change_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWpgEditorCtx_ *ctx = (LnvWpgEditorCtx_ *)user;
    LnvUiPropertyGridState_ *st = NULL;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    if (ctx == NULL) return;
    if (lnv_wpg_resolve_(ctx->ui, ctx->pg_node, &st, NULL) != LNV_OK) return;
    if (!st->editor_active || st->editor_syncing) return;
    if (st->editor_widget_id == LNV_WIDGET_SLIDER || st->editor_widget_id == LNV_WIDGET_SPIN_BOX) {
        lnv_wpg_commit_editor_(ctx->ui, ctx->pg_node, false, false);
    }
}

static void lnv_wpg_ed_blur_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWpgEditorCtx_ *ctx = (LnvWpgEditorCtx_ *)user;
    LnvUiPropertyGridState_ *st = NULL;
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    if (ctx == NULL) return;
    if (lnv_wpg_resolve_(ctx->ui, ctx->pg_node, &st, NULL) != LNV_OK) return;
    if (!st->editor_active || st->editor_syncing) return;
    lnv_wpg_commit_editor_(ctx->ui, ctx->pg_node, true, false);
}

static void lnv_wpg_ed_key_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvWpgEditorCtx_ *ctx = (LnvWpgEditorCtx_ *)user;
    LnvUiPropertyGridState_ *st = NULL;
    LnvKey k;
    LNV_UNUSED(ui);
    if (ctx == NULL || ev == NULL || ev->input == NULL) return;
    if (lnv_wpg_resolve_(ctx->ui, ctx->pg_node, &st, NULL) != LNV_OK) return;
    if (!st->editor_active || st->editor_syncing) return;
    k = ev->input->u.key.key;
    if (k == LNV_KEY_ESCAPE) {
        bool is_range_ed = (st->editor_widget_id == LNV_WIDGET_SLIDER || st->editor_widget_id == LNV_WIDGET_SPIN_BOX);
        uint32_t gen = st->editor_gen;
        uint32_t prop_id = st->editor_prop_id;
        bool need_restore = is_range_ed && st->editor_has_init_val && st->editor_did_write &&
                            !lnv_wpg_values_equal_(&st->editor_last_val, &st->editor_init_val);
        LnvValue init_v = st->editor_init_val;
        st->editor_did_write = false;
        if (need_restore) {
            (void)lnv_property_grid_set_value(ctx->ui, ctx->pg_node, prop_id, &init_v);
        }
        if (lnv_wpg_resolve_(ctx->ui, ctx->pg_node, &st, NULL) == LNV_OK && st->editor_gen == gen) {
            lnv_wpg_close_editor_(ctx->ui, ctx->pg_node, true);
        }
        ev->handled = true;
    } else if (k == LNV_KEY_RETURN && st->editor_widget_id != LNV_WIDGET_TEXT_FIELD) {
        lnv_wpg_commit_editor_(ctx->ui, ctx->pg_node, true, true);
        ev->handled = true;
    }
}

static LnvResult lnv_wpg_ensure_editor_widget_(LnvUi *ui, LnvNode pg_node, LnvUiPropertyGridState_ *st,
                                               LnvWidgetClassId want_id)
{
    LnvNode ed = {0u};
    LnvResult r;
    if (st->editor_node.id != 0u && st->editor_widget_id == want_id &&
        lnv_ui_get_node_(ui, st->editor_node) != NULL) {
        return LNV_OK;
    }
    if (lnv_uireg_class_by_id_(ui, want_id) == NULL) {
        if (want_id == LNV_WIDGET_SPIN_BOX) r = lnv_ui_register_widget_spin_box(ui);
        else if (want_id == LNV_WIDGET_SLIDER) r = lnv_ui_register_widget_slider(ui);
        else if (want_id == LNV_WIDGET_TEXT_FIELD) r = lnv_ui_register_widget_text_field(ui);
        else return LNV_ERR_UNSUPPORTED;
        if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    }
    if (st->editor_node.id != 0u) {
        if (lnv_ui_get_node_(ui, st->editor_node) != NULL) {
            lnv_uitree_detach_internal_(ui, st->editor_node);
            (void)lnv_node_destroy(ui, st->editor_node);
        }
        st->editor_node.id = 0u;
        st->editor_widget_id = 0u;
    }
    r = lnv_node_create(ui, want_id, &ed);
    if (r != LNV_OK) return r;
    r = lnv_uitree_attach_internal_(ui, pg_node, ed);
    if (r != LNV_OK) {
        (void)lnv_node_destroy(ui, ed);
        return r;
    }
    st->editor_ctx.ui = ui;
    st->editor_ctx.pg_node = pg_node;
    (void)lnv_node_on(ui, ed, LNV_UI_EVENT_FOCUS_LOST, 0u, lnv_wpg_ed_blur_cb_, &st->editor_ctx, NULL);
    (void)lnv_node_on(ui, ed, LNV_UI_EVENT_KEY_DOWN, LNV_HANDLER_HANDLED_TOO, lnv_wpg_ed_key_cb_, &st->editor_ctx, NULL);
    if (want_id == LNV_WIDGET_TEXT_FIELD) {
        (void)lnv_node_on(ui, ed, LNV_UI_EVENT_SUBMIT, 0u, lnv_wpg_ed_submit_cb_, &st->editor_ctx, NULL);
    } else if (want_id == LNV_WIDGET_SLIDER) {
        (void)lnv_node_on(ui, ed, LNV_UI_EVENT_CHANGE, 0u, lnv_wpg_ed_change_cb_, &st->editor_ctx, NULL);
    } else if (want_id == LNV_WIDGET_SPIN_BOX) {
        (void)lnv_node_on(ui, ed, LNV_UI_EVENT_VALUE_COMMITTED, 0u, lnv_wpg_ed_change_cb_, &st->editor_ctx, NULL);
    }
    (void)lnv_node_set_enum(ui, ed, LNV_PROP_VISIBILITY, 2u);
    st->editor_node = ed;
    st->editor_widget_id = want_id;
    return LNV_OK;
}

static void lnv_wpg_open_editor_(LnvUi *ui, LnvNode pg_node, uint32_t row_idx)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvPropertyEntry e_copy;
    LnvPropertySource *src;
    LnvWidgetClassId want_id;
    LnvValue val;
    LnvResult r;
    uint32_t gen_before;
    uint32_t rows_gen_before;

    if (lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK) return;
    if (row_idx >= st->row_count || st->rows[row_idx].is_group_header) return;
    e_copy = st->entries[st->rows[row_idx].entry_idx];
    want_id = lnv_wpg_editor_kind_for_(&e_copy);
    src = st->source;
    if (want_id == 0u || src == NULL || src->vtbl == NULL || src->vtbl->get_value == NULL) return;

    gen_before = st->reload_gen;
    rows_gen_before = st->rows_gen;
    memset(&val, 0, sizeof(val));
    ui->callback_depth++;
    r = src->vtbl->get_value(src, e_copy.id, &val);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    if (r != LNV_OK || lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK) return;
    if (st->reload_gen != gen_before || st->rows_gen != rows_gen_before || row_idx >= st->row_count) return;

    /* Multiline strings cannot be edited safely in single-line TextField; keep row view-only. */
    if (e_copy.type == LNV_VALUE_STRING && val.type == LNV_VALUE_STRING &&
        val.u.str.ptr != NULL && val.u.str.len > 0u) {
        if (memchr(val.u.str.ptr, '\n', val.u.str.len) != NULL ||
            memchr(val.u.str.ptr, '\r', val.u.str.len) != NULL) {
            return;
        }
    }

    if (lnv_wpg_ensure_editor_widget_(ui, pg_node, st, want_id) != LNV_OK) return;
    if (lnv_wpg_resolve_(ui, pg_node, &st, &n) != LNV_OK) return;

    lnv_wpg_free_init_str_(ui->alloc, st);
    st->editor_gen++;
    st->editor_syncing = true;
    st->editor_active = true;
    st->editor_prop_id = e_copy.id;
    st->editor_type = e_copy.type;
    st->editor_len_unit = (val.type == LNV_VALUE_LENGTH) ? val.u.length.unit : LNV_UNIT_DP;
    st->editor_row = row_idx;
    st->editor_has_init_val = true;
    st->editor_did_write = false;
    st->editor_init_val = val;
    st->editor_last_val = val;

    if (want_id == LNV_WIDGET_SPIN_BOX) {
        double lo = (isfinite(e_copy.min_value) && isfinite(e_copy.max_value) && e_copy.max_value > e_copy.min_value)
                        ? (double)e_copy.min_value
                        : ((e_copy.type == LNV_VALUE_INT32) ? -2147483648.0 : -1e9);
        double hi = (isfinite(e_copy.min_value) && isfinite(e_copy.max_value) && e_copy.max_value > e_copy.min_value)
                        ? (double)e_copy.max_value
                        : ((e_copy.type == LNV_VALUE_INT32) ? 2147483647.0 : 1e9);
        double step = (isfinite(e_copy.step) && e_copy.step > 0.0f) ? (double)e_copy.step
                                                                     : ((e_copy.type == LNV_VALUE_INT32) ? 1.0 : 0.1);
        int32_t dec = (e_copy.type == LNV_VALUE_INT32) ? 0 : 3;
        double cur = (val.type == LNV_VALUE_INT32) ? (double)val.u.i
                     : (val.type == LNV_VALUE_LENGTH ? (double)val.u.length.value : (double)val.u.f);
        (void)lnv_spin_box_set_range(ui, st->editor_node, lo, hi, step, dec);
        (void)lnv_spin_box_set_value(ui, st->editor_node, cur);
    } else if (want_id == LNV_WIDGET_SLIDER) {
        float cur = (val.type == LNV_VALUE_LENGTH) ? val.u.length.value : val.u.f;
        float step = (isfinite(e_copy.step) && e_copy.step > 0.0f) ? e_copy.step : 0.0f;
        (void)lnv_node_set_float(ui, st->editor_node, LNV_PROP_MIN, e_copy.min_value);
        (void)lnv_node_set_float(ui, st->editor_node, LNV_PROP_MAX, e_copy.max_value);
        (void)lnv_node_set_float(ui, st->editor_node, LNV_PROP_STEP, step);
        (void)lnv_node_set_float(ui, st->editor_node, LNV_PROP_VALUE, cur);
    } else if (want_id == LNV_WIDGET_TEXT_FIELD) {
        if (e_copy.type == LNV_VALUE_STRING) {
            const char *sptr = (val.type == LNV_VALUE_STRING && val.u.str.ptr != NULL) ? val.u.str.ptr : "";
            size_t slen = (val.type == LNV_VALUE_STRING && val.u.str.ptr != NULL) ? val.u.str.len : 0u;
            size_t scap = slen + 1u;
            char *scopy = (char *)lnv_alloc(ui->alloc, scap, 1u);
            if (scopy == NULL) {
                st->editor_syncing = false;
                st->editor_active = false;
                st->editor_has_init_val = false;
                return;
            }
            if (slen > 0u) memcpy(scopy, sptr, slen);
            scopy[slen] = '\0';
            st->editor_init_str = scopy;
            st->editor_init_str_len = slen;
            st->editor_init_str_cap = scap;
            (void)lnv_node_set_string(ui, st->editor_node, LNV_PROP_TEXT, scopy);
        } else {
            char buf[64];
            lnv_wpg_format_value_(&e_copy, &val, buf, sizeof(buf));
            (void)lnv_node_set_string(ui, st->editor_node, LNV_PROP_TEXT, buf);
        }
    }

    (void)lnv_node_set_enum(ui, st->editor_node, LNV_PROP_VISIBILITY, 0u);
    lnv_wpg_ensure_row_visible_(ui, pg_node, st, n, row_idx);
    if (lnv_wpg_resolve_(ui, pg_node, &st, &n) == LNV_OK) {
        uint32_t open_gen = st->editor_gen;
        LnvNode ed_node = st->editor_node;
        st->editor_syncing = false;
        (void)lnv_node_focus(ui, ed_node, LNV_FOCUS_PROGRAM);
        if (want_id == LNV_WIDGET_TEXT_FIELD &&
            lnv_wpg_resolve_(ui, pg_node, &st, &n) == LNV_OK && st->editor_gen == open_gen) {
            const LnvUiNode_ *ed_n = lnv_ui_get_node_(ui, ed_node);
            const LnvUiClassEntry_ *ed_cls = (ed_n != NULL) ? lnv_uireg_class_by_id_(ui, ed_n->widget_id) : NULL;
            if (ed_cls != NULL && ed_cls->resolved_cb.event != NULL) {
                LnvEvent sel_in;
                LnvUiEvent sel_uev;
                LnvWidgetSelf wself;
                memset(&sel_in, 0, sizeof(sel_in));
                sel_in.type = LNV_EVENT_KEY_DOWN;
                sel_in.u.key.key = (LnvKey)'a';
                sel_in.u.key.mods = LNV_MOD_PRIMARY;
                memset(&sel_uev, 0, sizeof(sel_uev));
                sel_uev.type = LNV_UI_EVENT_KEY_DOWN;
                sel_uev.phase = 2u; /* LNV_PHASE_TARGET */
                sel_uev.target = ed_node;
                sel_uev.current = ed_node;
                sel_uev.input = &sel_in;
                memset(&wself, 0, sizeof(wself));
                wself.ui = ui;
                wself.node = ed_node;
                wself.state = ed_n->widget_state;
                ui->callback_depth++;
                (void)ed_cls->resolved_cb.event(&wself, &sel_uev);
                ui->callback_depth--;
                lnv_ui_flush_deferred_destroys_(ui);
            }
        }
        lnv_ui_mark_node_dirty_handle_(ui, pg_node, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    }
}

static void lnv_wpg_activate_row_(LnvUi *ui, LnvNode node, LnvUiPropertyGridState_ *st, uint32_t row_idx)
{
    const LnvWpgRow_ *rw;
    if (row_idx >= st->row_count) return;
    rw = &st->rows[row_idx];
    if (rw->is_group_header) {
        (void)lnv_property_grid_toggle_group(ui, node, st->groups[rw->group_idx].name_ptr);
        return;
    }
    {
        const LnvPropertyEntry *e = &st->entries[rw->entry_idx];
        uint32_t prop_id = e->id;
        LnvValueType etype = e->type;
        uint32_t enum_count = e->enum_count;
        bool ro = e->read_only;
        LnvPropertySource *src = st->source;
        LnvValue val;
        LnvResult gr;
        if (ro || src == NULL || src->vtbl == NULL || src->vtbl->get_value == NULL) {
            return;
        }
        if (lnv_wpg_editor_kind_for_(e) != 0u) {
            lnv_wpg_open_editor_(ui, node, row_idx);
            return;
        }
        ui->callback_depth++;
        gr = src->vtbl->get_value(src, prop_id, &val);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        if (gr != LNV_OK || lnv_wpg_resolve_(ui, node, &st, NULL) != LNV_OK) return;
        if (etype == LNV_VALUE_BOOL && val.type == LNV_VALUE_BOOL) {
            val.u.b = !val.u.b;
            (void)lnv_property_grid_set_value(ui, node, prop_id, &val);
        } else if (etype == LNV_VALUE_ENUM && val.type == LNV_VALUE_ENUM && enum_count > 0u) {
            val.u.bits = (val.u.bits + 1u) % enum_count;
            (void)lnv_property_grid_set_value(ui, node, prop_id, &val);
        }
    }
}

static bool lnv_wpg_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || event == NULL) return false;
    if ((n->states & LNV_STATE_DISABLED) != 0u && event->type != LNV_UI_EVENT_POINTER_CANCEL) return false;

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL && st->row_count > 0u) {
        float view_h = lnv_wpg_rows_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, 0.0f, st->last_list_h)).h;
        LnvVec2 wheel = lnv_uiev_wheel_delta_(event->input, lnv_vec2(n->layout.bounds.w,
                                                                    view_h > 0.0f ? view_h : st->last_list_h));
        if (!lnv_uiscroll_add_(self->ui, self->node, lnv_vec2(0.0f, wheel.y), event->input)) return false;
        event->handled = true;
        return true;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_row != -1 || st->hovered_split) {
            st->hovered_row = -1;
            st->hovered_split = false;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && st->row_count > 0u) {
        bool is_rtl = (n->layout_cache.direction == 2u);
        LnvRect rows = lnv_wpg_rows_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, st->last_list_h));
        float bw = rows.w;
        if (st->dragging_split && bw > 20.0f) {
            float px = event->position.x - rows.x;
            float new_r = is_rtl ? ((bw - px) / bw) : (px / bw);
            if (fabsf(event->position.x - st->drag_start_x) >= 2.0f) st->drag_moved = true;
            if (new_r < 0.15f) new_r = 0.15f;
            if (new_r > 0.85f) new_r = 0.85f;
            if (st->drag_moved) {
                (void)lnv_node_set_float(self->ui, self->node, LNV_PROP_NAME_COLUMN_RATIO, new_r);
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            }
            return true;
        }
        {
            float ratio = lnv_wpg_effective_ratio_(self->ui, n, st, bw);
            float split_x = rows.x + (is_rtl ? (bw * (1.0f - ratio)) : (bw * ratio));
            float desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
            float list_h = fmaxf(0.0f, n->layout.bounds.h - (desc_h > n->layout.bounds.h * 0.4f ? 0.0f : desc_h));
            bool on_split = (bw > 20.0f && event->position.y >= 0.0f && event->position.y < list_h &&
                             fabsf(event->position.x - split_x) <= 3.0f);
            int32_t next_hover = on_split ? -1 : lnv_wpg_row_at_point_(self->ui, n, st, event->position);
            if (on_split != st->hovered_split || next_hover != st->hovered_row) {
                st->hovered_split = on_split;
                st->hovered_row = next_hover;
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL && st->row_count > 0u) {
        bool is_rtl = (n->layout_cache.direction == 2u);
        LnvRect rows = lnv_wpg_rows_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, st->last_list_h));
        float bw = rows.w;
        float ratio = lnv_wpg_effective_ratio_(self->ui, n, st, bw);
        float split_x = rows.x + (is_rtl ? (bw * (1.0f - ratio)) : (bw * ratio));
        int32_t row = lnv_wpg_row_at_point_(self->ui, n, st, event->position);
        if (row >= 0 && !st->rows[row].is_group_header && bw > 20.0f &&
            fabsf(event->position.x - split_x) <= 3.0f) {
            st->dragging_split = true;
            st->drag_moved = false;
            st->drag_start_x = event->position.x;
            st->drag_pointer_id = event->input->u.pointer.pointer_id;
            (void)lnv_node_capture_pointer(self->ui, self->node, st->drag_pointer_id);
            return true;
        }
        if (row >= 0) {
            bool in_val_col = is_rtl ? (event->position.x < split_x) : (event->position.x >= split_x);
            bool is_hdr = st->rows[row].is_group_header;
            LnvWidgetClassId ekind = is_hdr ? 0u : lnv_wpg_editor_kind_for_(&st->entries[st->rows[row].entry_idx]);
            st->selected_row = row;
            (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
            if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) == LNV_OK &&
                (uint32_t)row < st->row_count) {
                lnv_wpg_ensure_row_visible_(self->ui, self->node, st, n, (uint32_t)row);
                if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) != LNV_OK || (uint32_t)row >= st->row_count) {
                    return true;
                }
                if (ekind != 0u) {
                    if (in_val_col) {
                        lnv_wpg_open_editor_(self->ui, self->node, (uint32_t)row);
                    } else if (st->editor_active && st->editor_row != (uint32_t)row) {
                        lnv_wpg_close_editor_(self->ui, self->node, false);
                    }
                } else {
                    if (st->editor_active) lnv_wpg_close_editor_(self->ui, self->node, false);
                    if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) == LNV_OK && (uint32_t)row < st->row_count) {
                        lnv_wpg_activate_row_(self->ui, self->node, st, (uint32_t)row);
                    }
                }
            }
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) &&
        st->dragging_split) {
        bool was_drag = st->drag_moved;
        uint64_t pid = st->drag_pointer_id;
        st->dragging_split = false;
        st->drag_moved = false;
        lnv_ui_release_pointer(self->ui, pid);
        if (!was_drag && event->type == LNV_UI_EVENT_POINTER_UP) {
            int32_t row = lnv_wpg_row_at_point_(self->ui, n, st, event->position);
            if (row >= 0) {
                st->selected_row = row;
                (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
                if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) == LNV_OK &&
                    (uint32_t)row < st->row_count) {
                    lnv_wpg_activate_row_(self->ui, self->node, st, (uint32_t)row);
                }
            }
        }
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && st->row_count > 0u) {
        LnvKey k = event->input->u.key.key;
        int32_t cur = (st->selected_row >= 0 && (uint32_t)st->selected_row < st->row_count) ? st->selected_row : 0;
        int32_t next = cur;
        bool moved = false;

        if (k == LNV_KEY_DOWN) {
            next = (cur + 1 < (int32_t)st->row_count) ? (cur + 1) : cur;
            moved = true;
        } else if (k == LNV_KEY_UP) {
            next = (cur > 0) ? (cur - 1) : 0;
            moved = true;
        } else if (k == LNV_KEY_HOME) {
            next = 0;
            moved = true;
        } else if (k == LNV_KEY_END) {
            next = (int32_t)(st->row_count - 1u);
            moved = true;
        } else if (k == LNV_KEY_PAGEDOWN || k == LNV_KEY_PAGEUP) {
            float row_h = fmaxf(16.0f, lnv_wpg_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
            float desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
            float list_h = (st->last_list_h > 0.0f)
                               ? st->last_list_h
                               : fmaxf(0.0f, n->layout.bounds.h - (desc_h > n->layout.bounds.h * 0.4f ? 0.0f : desc_h));
            float view_h = lnv_wpg_rows_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, 0.0f, list_h)).h;
            int32_t page = (int32_t)fmax(1.0, floor((double)view_h / (double)row_h));
            if (k == LNV_KEY_PAGEDOWN) {
                next = (cur + page < (int32_t)st->row_count) ? (cur + page) : (int32_t)(st->row_count - 1u);
            } else {
                next = (cur > page) ? (cur - page) : 0;
            }
            moved = true;
        } else if (k == LNV_KEY_LEFT) {
            if (st->rows[cur].is_group_header) {
                uint32_t gi = st->rows[cur].group_idx;
                if (!st->groups[gi].collapsed) {
                    (void)lnv_property_grid_toggle_group(self->ui, self->node, st->groups[gi].name_ptr);
                }
            } else {
                int32_t p = cur - 1;
                while (p >= 0 && !st->rows[p].is_group_header) --p;
                if (p >= 0) {
                    st->selected_row = p;
                    lnv_wpg_ensure_row_visible_(self->ui, self->node, st, n, (uint32_t)p);
                    lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                }
            }
            return true;
        } else if (k == LNV_KEY_RIGHT) {
            if (st->rows[cur].is_group_header) {
                uint32_t gi = st->rows[cur].group_idx;
                if (st->groups[gi].collapsed) {
                    (void)lnv_property_grid_toggle_group(self->ui, self->node, st->groups[gi].name_ptr);
                } else if (cur + 1 < (int32_t)st->row_count && !st->rows[cur + 1].is_group_header) {
                    st->selected_row = cur + 1;
                    lnv_wpg_ensure_row_visible_(self->ui, self->node, st, n, (uint32_t)(cur + 1));
                    lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                }
            }
            return true;
        } else if ((k == LNV_KEY_SPACE || k == LNV_KEY_RETURN) && (uint32_t)cur < st->row_count) {
            lnv_wpg_activate_row_(self->ui, self->node, st, (uint32_t)cur);
            return true;
        }

        if (moved) {
            st->selected_row = next;
            lnv_wpg_ensure_row_visible_(self->ui, self->node, st, n, (uint32_t)next);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
    }
    return false;
}

static void lnv_wpg_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(self);
    out->role = LNV_ROLE_TABLE;
}

/* ==== Public PropertyGrid API ================================================================ */

static LnvResult lnv_wpg_set_source_(LnvUi *ui, LnvNode property_grid, LnvPropertySource *source)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wpg_resolve_mutable_(ui, property_grid, "lnv_property_grid_set_source", &st, &n);
    if (r != LNV_OK) return r;
    if (source != NULL && (source->vtbl == NULL || source->vtbl->size < (uint32_t)sizeof(LnvPropertySourceVtbl))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_wpg_reload_source_(ui, property_grid, source, true);
    lnv_ui_mark_node_dirty_handle_(ui, property_grid,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return r;
}

LnvResult lnv_property_grid_set_source(LnvUi *ui, LnvNode property_grid, LnvPropertySource *source)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, property_grid, lnv_wpg_set_source_(ui, property_grid, source)) : r;
}

static LnvResult lnv_wpg_refresh_(LnvUi *ui, LnvNode property_grid)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wpg_resolve_mutable_(ui, property_grid, "lnv_property_grid_refresh", &st, &n);
    if (r != LNV_OK) return r;
    r = lnv_wpg_reload_source_(ui, property_grid, st->source, false);
    lnv_ui_mark_node_dirty_handle_(ui, property_grid,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return r;
}

LnvResult lnv_property_grid_refresh(LnvUi *ui, LnvNode property_grid)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, property_grid, lnv_wpg_refresh_(ui, property_grid)) : r;
}

static LnvResult lnv_wpg_visible_count_(const LnvUi *ui, LnvNode property_grid, uint32_t *out_count)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r;
    uint64_t fh = 0ull;
    if (out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wpg_resolve_(ui, property_grid, &st, &n);
    if (r != LNV_OK) return r;
    (void)lnv_wpg_filter_text_(ui, n, &fh);
    if (fh != st->last_filter_hash) {
        r = lnv_wpg_rebuild_rows_(ui->self_mut, st, n);
        if (r != LNV_OK) return r;
    }
    *out_count = st->row_count;
    return LNV_OK;
}

LnvResult lnv_property_grid_visible_count(const LnvUi *ui, LnvNode property_grid, uint32_t *out_count)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, property_grid, lnv_wpg_visible_count_(ui, property_grid, out_count)) : r;
}

static LnvResult lnv_wpg_get_visible_entry_(const LnvUi *ui, LnvNode property_grid,
                                            uint32_t visible_index,
                                            LnvPropertyEntry *out_entry,
                                            bool *out_is_group_header)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r;
    uint64_t fh = 0ull;
    if (out_entry == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wpg_resolve_(ui, property_grid, &st, &n);
    if (r != LNV_OK) return r;
    (void)lnv_wpg_filter_text_(ui, n, &fh);
    if (fh != st->last_filter_hash) {
        r = lnv_wpg_rebuild_rows_(ui->self_mut, st, n);
        if (r != LNV_OK) return r;
    }
    if (visible_index >= st->row_count) return LNV_ERR_NOT_FOUND;
    *out_entry = st->entries[st->rows[visible_index].entry_idx];
    if (out_is_group_header != NULL) *out_is_group_header = st->rows[visible_index].is_group_header;
    return LNV_OK;
}

LnvResult lnv_property_grid_get_visible_entry(const LnvUi *ui, LnvNode property_grid,
                                              uint32_t visible_index,
                                              LnvPropertyEntry *out_entry,
                                              bool *out_is_group_header)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, property_grid,
                                                 lnv_wpg_get_visible_entry_(ui, property_grid, visible_index, out_entry, out_is_group_header)) : r;
}

static LnvResult lnv_wpg_toggle_group_(LnvUi *ui, LnvNode property_grid, const char *group_utf8)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    int32_t gidx;
    bool old_collapsed;
    LnvResult r;
    if (group_utf8 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wpg_resolve_mutable_(ui, property_grid, "lnv_property_grid_toggle_group", &st, &n);
    if (r != LNV_OK) return r;
    gidx = lnv_wpg_find_group_(st, group_utf8);
    if (gidx < 0) return LNV_ERR_NOT_FOUND;
    old_collapsed = st->groups[gidx].collapsed;
    st->groups[gidx].collapsed = !old_collapsed;
    r = lnv_wpg_rebuild_rows_(ui, st, n);
    if (r != LNV_OK) {
        st->groups[gidx].collapsed = old_collapsed;
        return r;
    }
    lnv_wpg_close_editor_(ui, property_grid, false);
    lnv_ui_mark_node_dirty_handle_(ui, property_grid,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_property_grid_toggle_group(LnvUi *ui, LnvNode property_grid, const char *group_utf8)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_widget_call_(ui, property_grid, lnv_wpg_toggle_group_(ui, property_grid, group_utf8)) : r;
}

static LnvResult lnv_wpg_set_value_(LnvUi *ui, LnvNode property_grid,
                                    uint32_t prop_id, const LnvValue *val)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvPropertySource *src = NULL;
    uint32_t i;
    const LnvPropertyEntry *found = NULL;
    LnvResult r;
    if (val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wpg_resolve_mutable_(ui, property_grid, "lnv_property_grid_set_value", &st, &n);
    if (r != LNV_OK) return r;
    for (i = 0u; i < st->entry_count; ++i) {
        if (st->entries[i].id == prop_id) {
            found = &st->entries[i];
            break;
        }
    }
    if (found == NULL) return LNV_ERR_NOT_FOUND;
    if (found->read_only) return LNV_ERR_UNSUPPORTED;
    if (found->type != LNV_VALUE_NONE && val->type != found->type) return LNV_ERR_INVALID_ARGUMENT;
    if (val->type == LNV_VALUE_FLOAT) {
        if (!isfinite(val->u.f)) return LNV_ERR_INVALID_ARGUMENT;
        if (isfinite(found->min_value) && isfinite(found->max_value) && found->max_value > found->min_value &&
            (val->u.f < found->min_value || val->u.f > found->max_value)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    } else if (val->type == LNV_VALUE_INT32) {
        if (isfinite(found->min_value) && isfinite(found->max_value) && found->max_value > found->min_value &&
            ((double)val->u.i < (double)found->min_value || (double)val->u.i > (double)found->max_value)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    } else if (val->type == LNV_VALUE_LENGTH) {
        if (!isfinite(val->u.length.value)) return LNV_ERR_INVALID_ARGUMENT;
        if (isfinite(found->min_value) && isfinite(found->max_value) && found->max_value > found->min_value &&
            (val->u.length.value < found->min_value || val->u.length.value > found->max_value)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    } else if (val->type == LNV_VALUE_ENUM) {
        if (found->enum_count > 0u && val->u.bits >= found->enum_count) return LNV_ERR_INVALID_ARGUMENT;
    } else if (val->type == LNV_VALUE_POINT) {
        if (!isfinite(val->u.vec2.x) || !isfinite(val->u.vec2.y)) return LNV_ERR_INVALID_ARGUMENT;
    } else if (val->type == LNV_VALUE_STRING) {
        if (val->u.str.ptr == NULL && val->u.str.len > 0u) return LNV_ERR_INVALID_ARGUMENT;
    }
    src = st->source;
    if (src == NULL || src->vtbl == NULL || src->vtbl->set_value == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    ui->callback_depth++;
    r = src->vtbl->set_value(src, prop_id, val);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    if (r != LNV_OK) return r;
    if (lnv_wpg_resolve_(ui, property_grid, &st, &n) == LNV_OK) {
        (void)lnv_uiev_dispatch_ext_(ui, property_grid, LNV_UI_EVENT_PROPERTY_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    }
    lnv_ui_mark_node_dirty_handle_(ui, property_grid, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_property_grid_set_value(LnvUi *ui, LnvNode property_grid,
                                      uint32_t prop_id, const LnvValue *val)
{
    LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_wpg_set_value_(ui, property_grid, prop_id, val)) : r;
}

/* ==== Built-in UI Node Reflection Adapter ==================================================== */

typedef struct LnvNodePropertySource_ {
    LnvPropertySource base;
    LnvUi *ui;
    LnvNode target;
    LnvPropertyEntry *entries;
    uint32_t count;
} LnvNodePropertySource_;

static uint32_t lnv_nps_count_(const LnvPropertySource *src)
{
    return ((const LnvNodePropertySource_ *)src)->count;
}

static LnvResult lnv_nps_describe_(const LnvPropertySource *src, uint32_t index, LnvPropertyEntry *out_entry)
{
    const LnvNodePropertySource_ *ns = (const LnvNodePropertySource_ *)src;
    if (out_entry == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (index >= ns->count) return LNV_ERR_NOT_FOUND;
    *out_entry = ns->entries[index];
    return LNV_OK;
}

static LnvResult lnv_nps_get_value_(const LnvPropertySource *src, uint32_t prop_id, LnvValue *out_val)
{
    const LnvNodePropertySource_ *ns = (const LnvNodePropertySource_ *)src;
    return lnv_node_get(ns->ui, ns->target, (LnvPropId)prop_id, out_val);
}

static LnvResult lnv_nps_set_value_(LnvPropertySource *src, uint32_t prop_id, const LnvValue *val)
{
    LnvNodePropertySource_ *ns = (LnvNodePropertySource_ *)src;
    return lnv_node_set(ns->ui, ns->target, (LnvPropId)prop_id, val);
}

static const LnvPropertySourceVtbl lnv_nps_vtbl_ = {
    (uint32_t)sizeof(LnvPropertySourceVtbl),
    lnv_nps_count_,
    lnv_nps_describe_,
    lnv_nps_get_value_,
    lnv_nps_set_value_,
};

LnvResult lnv_property_source_from_ui_node(LnvUi *ui, LnvNode target, LnvPropertySource **out_source)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    LnvNodePropertySource_ *ns;
    uint32_t total = 0u, walk_slot, idx = 0u;
    LnvResult r;

    if (ui == NULL || target.id == 0u || out_source == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_source = NULL;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, target);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    cls = lnv_uireg_class_by_id_(ui, n->widget_id);
    if (cls == NULL) return LNV_ERR_NOT_FOUND;

    walk_slot = cls->slot;
    while (walk_slot < ui->classes.count) {
        const LnvUiClassEntry_ *c = lnv_uireg_class_by_slot_(ui, walk_slot);
        total += c->own_prop_count;
        if (c->base_slot == UINT32_MAX) break;
        walk_slot = c->base_slot;
    }

    ns = (LnvNodePropertySource_ *)lnv_alloc(ui->alloc, sizeof(LnvNodePropertySource_),
                                             LNV_ALIGNOF(LnvNodePropertySource_));
    if (ns == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(ns, 0, sizeof(*ns));
    ns->base.vtbl = &lnv_nps_vtbl_;
    ns->ui = ui;
    ns->target = target;
    ns->count = total;

    if (total > 0u) {
        ns->entries = (LnvPropertyEntry *)lnv_alloc(ui->alloc, (size_t)total * sizeof(LnvPropertyEntry),
                                                    LNV_ALIGNOF(LnvPropertyEntry));
        if (ns->entries == NULL) {
            lnv_free(ui->alloc, ns, sizeof(LnvNodePropertySource_), LNV_ALIGNOF(LnvNodePropertySource_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        walk_slot = cls->slot;
        while (walk_slot < ui->classes.count) {
            const LnvUiClassEntry_ *c = lnv_uireg_class_by_slot_(ui, walk_slot);
            uint32_t i;
            for (i = 0u; i < c->own_prop_count; ++i) {
                const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, c->own_props[i]);
                LnvPropertyEntry e = lnv_property_entry_default();
                if (pe != NULL) {
                    e.id = pe->id;
                    e.group_utf8 = c->name;
                    e.name_utf8 = pe->name;
                    e.type = pe->type;
                    e.read_only = false; /* LnvPropFlags has no read-only bit; LNV_PROP_READ_ONLY is a property ID (43#2). */
                    e.enum_names = pe->value_names_const;
                    e.enum_count = pe->value_name_count;
                }
                ns->entries[idx++] = e;
            }
            if (c->base_slot == UINT32_MAX) break;
            walk_slot = c->base_slot;
        }
        ns->count = idx;
    }

    *out_source = &ns->base;
    return LNV_OK;
}

void lnv_property_source_destroy(LnvPropertySource *source)
{
    LnvNodePropertySource_ *ns;
    const LnvAllocator *alloc;
    if (source == NULL) return;
    ns = (LnvNodePropertySource_ *)source;
    alloc = (ns->ui != NULL) ? ns->ui->alloc : lnv_default_allocator();
    if (ns->entries != NULL) {
        lnv_free(alloc, ns->entries, (size_t)ns->count * sizeof(LnvPropertyEntry), LNV_ALIGNOF(LnvPropertyEntry));
    }
    lnv_free(alloc, ns, sizeof(LnvNodePropertySource_), LNV_ALIGNOF(LnvNodePropertySource_));
}

/* ==== Registration =========================================================================== */

static uint32_t lnv_wpg_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiPropertyGridState_ *st = (const LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t count, i, emit;
    if (st == NULL || n == NULL || st->row_count == 0u) return 0u;
    count = st->row_count;
    emit = (count < max) ? count : max;
    if (out_sub_ids != NULL) {
        for (i = 0u; i < emit; ++i) {
            out_sub_ids[i] = i + 1u;
        }
    }
    return count;
}

static LnvResult lnv_wpg_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float row_h, desc_h, list_h;
    LnvVec2 scroll;
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    row_h = fmaxf(16.0f, lnv_wpg_float_prop_(self->ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? LNV_WPG_DESC_H : 0.0f;
    if (desc_h > n->layout.bounds.h * 0.4f) desc_h = 0.0f;
    list_h = (st->last_list_h > 0.0f) ? st->last_list_h : fmaxf(0.0f, n->layout.bounds.h - desc_h);
    scroll = lnv_wpg_scroll_offset_(self->ui, n);

    if (sub_id == 0u) {
        double total_h = (double)st->row_count * (double)row_h;
        double max_y = lnv_wpg_max_scroll_(self->ui, n);
        double view_h = (double)lnv_wpg_rows_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, 0.0f, list_h)).h;
        io_info->set_size = st->row_count;
        io_info->scroll_h_percent = -1.0f;
        io_info->scroll_h_view_percent = 100.0f;
        if (max_y > 0.0 && list_h > 0.0f) {
            double pct = ((double)scroll.y / max_y) * 100.0;
            double vp_p = (view_h / total_h) * 100.0;
            if (pct < 0.0) pct = 0.0;
            if (pct > 100.0) pct = 100.0;
            if (vp_p < 0.0) vp_p = 0.0;
            if (vp_p > 100.0) vp_p = 100.0;
            io_info->scroll_v_percent = (float)pct;
            io_info->scroll_v_view_percent = (float)vp_p;
            io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
        } else {
            io_info->scroll_v_percent = -1.0f;
            io_info->scroll_v_view_percent = 100.0f;
        }
        return LNV_OK;
    }

    {
        uint32_t row_idx = sub_id - 1u;
        const LnvWpgRow_ *rw;
        if (row_idx >= st->row_count || st->rows == NULL) return LNV_ERR_NOT_FOUND;
        rw = &st->rows[row_idx];
        io_info->set_size = st->row_count;
        io_info->pos_in_set = row_idx + 1u;
        io_info->base.states = LNV_SEM_STATE_FOCUSABLE;
        if ((int32_t)row_idx == st->selected_row) {
            io_info->base.states |= LNV_SEM_STATE_SELECTED;
            if ((n->states & LNV_STATE_FOCUSED) != 0u) {
                io_info->base.states |= LNV_SEM_STATE_FOCUSED;
            }
        }
        io_info->base.actions = LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_FOCUS | LNV_SEM_ACTION_SCROLL_INTO_VIEW;
        if (rw->is_group_header) {
            const LnvWpgGroup_ *g = &st->groups[rw->group_idx];
            io_info->base.role = LNV_ROLE_TREE_ITEM;
            io_info->base.name = g->name_ptr;
            if (!g->collapsed) {
                io_info->base.states |= LNV_SEM_STATE_EXPANDED;
                io_info->base.actions |= LNV_SEM_ACTION_COLLAPSE | LNV_SEM_ACTION_CLICK;
            } else {
                io_info->base.actions |= LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_CLICK;
            }
        } else {
            const LnvPropertyEntry *e = &st->entries[rw->entry_idx];
            LnvValue val;
            io_info->base.role = LNV_ROLE_TABLE_ROW;
            io_info->base.name = (e->display_name_utf8 != NULL) ? e->display_name_utf8 : e->name_utf8;
            if (e->read_only) io_info->base.states |= LNV_SEM_STATE_READ_ONLY;
            if (!e->read_only && (e->type == LNV_VALUE_BOOL || e->type == LNV_VALUE_ENUM)) {
                io_info->base.actions |= LNV_SEM_ACTION_CLICK;
            }
            st->sem_val_buf[0] = '\0';
            if (st->source != NULL && st->source->vtbl != NULL && st->source->vtbl->get_value != NULL) {
                uint32_t gen_before = st->reload_gen;
                LnvResult gr;
                LnvPropertyEntry e_copy = *e;
                memset(&val, 0, sizeof(val));
                self->ui->callback_depth++;
                gr = st->source->vtbl->get_value(st->source, e_copy.id, &val);
                self->ui->callback_depth--;
                lnv_ui_flush_deferred_destroys_(self->ui);
                if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) != LNV_OK) return LNV_ERR_STALE_HANDLE;
                /* The source reloaded in its callback: this row, and the name set above, are gone. */
                if (st->reload_gen != gen_before) return LNV_ERR_NOT_FOUND;
                if (gr == LNV_OK) {
                    lnv_wpg_format_value_(&e_copy, &val, st->sem_val_buf, sizeof(st->sem_val_buf));
                    io_info->base.value_text = st->sem_val_buf;
                }
            }
        }
        if (n->layout.has_arranged) {
            LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
            wb = lnv_uiscroll_inside_(wb, lnv_uiscroll_insets_(self->ui, n));
            io_info->bounds_dip = lnv_rect(wb.x, wb.y + (float)row_idx * row_h - scroll.y, wb.w, row_h);
        }
    }
    return LNV_OK;
}

static LnvResult lnv_wpg_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->states & LNV_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;

    if (sub_id == 0u) {
        if (action == LNV_SEM_ACTION_SCROLL) {
            double req_pct;
            if (arg == NULL || arg->type != LNV_VALUE_POINT || !isfinite(arg->u.vec2.y)) {
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (arg->u.vec2.y < 0.0f) return LNV_OK;
            req_pct = arg->u.vec2.y > 100.0f ? 100.0 : (double)arg->u.vec2.y;
            lnv_wpg_set_scroll_y_(self->ui, self->node, n, (req_pct * 0.01) * lnv_wpg_max_scroll_(self->ui, n));
            return LNV_OK;
        }
        return LNV_ERR_UNSUPPORTED;
    }

    {
        uint32_t row_idx = sub_id - 1u;
        const LnvWpgRow_ *rw;
        if (row_idx >= st->row_count || st->rows == NULL) return LNV_ERR_NOT_FOUND;
        rw = &st->rows[row_idx];
        if (action == LNV_SEM_ACTION_SELECT || action == LNV_SEM_ACTION_FOCUS) {
            st->selected_row = (int32_t)row_idx;
            (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_PROGRAM);
            if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) == LNV_OK && row_idx < st->row_count) {
                lnv_wpg_ensure_row_visible_(self->ui, self->node, st, n, row_idx);
            }
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            return LNV_OK;
        }
        if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
            lnv_wpg_ensure_row_visible_(self->ui, self->node, st, n, row_idx);
            return LNV_OK;
        }
        if (rw->is_group_header) {
            const LnvWpgGroup_ *g = &st->groups[rw->group_idx];
            if (action == LNV_SEM_ACTION_EXPAND) {
                if (g->collapsed) return lnv_property_grid_toggle_group(self->ui, self->node, g->name_ptr);
                return LNV_OK;
            }
            if (action == LNV_SEM_ACTION_COLLAPSE) {
                if (!g->collapsed) return lnv_property_grid_toggle_group(self->ui, self->node, g->name_ptr);
                return LNV_OK;
            }
            if (action == LNV_SEM_ACTION_CLICK) {
                return lnv_property_grid_toggle_group(self->ui, self->node, g->name_ptr);
            }
        } else if (action == LNV_SEM_ACTION_CLICK) {
            const LnvPropertyEntry *e = &st->entries[rw->entry_idx];
            if (e->read_only || (e->type != LNV_VALUE_BOOL && e->type != LNV_VALUE_ENUM)) {
                return LNV_ERR_UNSUPPORTED;
            }
            st->selected_row = (int32_t)row_idx;
            lnv_wpg_activate_row_(self->ui, self->node, st, row_idx);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            return LNV_OK;
        }
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wpg_sem_focused_sub_(const LnvWidgetSelf *self)
{
    const LnvUiPropertyGridState_ *st = (const LnvUiPropertyGridState_ *)self->state;
    if (st == NULL || st->selected_row < 0 || (uint32_t)st->selected_row >= st->row_count) return 0u;
    return (uint32_t)st->selected_row + 1u;
}

static uint32_t lnv_wpg_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUiPropertyGridState_ *st = (const LnvUiPropertyGridState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    int32_t row;
    if (st == NULL || n == NULL) return 0u;
    row = lnv_wpg_row_at_point_(self->ui, n, st, local_point);
    return (row >= 0) ? ((uint32_t)row + 1u) : 0u;
}

static const LnvWidgetCallbacks lnv_cb_property_grid_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wpg_init_, lnv_wpg_fini_, lnv_wpg_measure_, lnv_wpg_arrange_, lnv_wpg_draw_,
    lnv_wpg_event_, lnv_wpg_semantics_, NULL, NULL,
    lnv_wpg_sem_virtual_children_, lnv_wpg_sem_info_, lnv_wpg_sem_action_,
    lnv_wpg_sem_focused_sub_, lnv_wpg_sem_hit_test_sub_,
    NULL, NULL, NULL, NULL, NULL,
};

static void lnv_wpg_scroll_bars_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollBars_ *out)
{
    const LnvUiPropertyGridState_ *st = (const LnvUiPropertyGridState_ *)n->widget_state;
    out->area[1] = lnv_uiscroll_inside_(lnv_rect(1.0f, 1.0f, fmaxf(0.0f, n->layout.bounds.w - 2.0f),
                                                 fmaxf(0.0f, st->last_list_h - 2.0f)),
                                        lnv_uiscroll_insets_(ui, n));
    out->view[1] = (double)lnv_wpg_rows_rect_(ui, n, lnv_rect(0.0f, 0.0f, 0.0f, st->last_list_h)).h;
    out->shown[1] = st->bar;
    out->overlay = st->bar_space == 0.0f;
    out->outline = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
}

/* An open editor scrolls with its row, but not over the description or out of the grid. */
static bool lnv_wpg_child_area_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out_area)
{
    const LnvUiPropertyGridState_ *st = (const LnvUiPropertyGridState_ *)n->widget_state;
    LNV_UNUSED(ui);
    if (st == NULL || st->last_list_h <= 0.0f) return false;
    *out_area = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, fminf(st->last_list_h, n->layout.bounds.h));
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_property_grid_ = {true, lnv_wpg_child_area_, NULL, NULL,
                                                           lnv_wpg_scroll_range_, lnv_wpg_scroll_by_,
                                                           NULL, lnv_wpg_scroll_bars_, NULL, NULL};

LnvResult lnv_ui_register_widget_property_grid(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_property_grid_, &lnv_cb_property_grid_,
                                                    sizeof(LnvUiPropertyGridState_),
                                                    LNV_ALIGNOF(LnvUiPropertyGridState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_PROPERTY_GRID, &lnv_hooks_property_grid_);
    return r;
}

bool lnv_wpg_active_editor_for_test_(const LnvUi *ui, LnvNode pg, uint32_t *out_prop_id, uint32_t *out_editor_row)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, pg);
    const LnvUiPropertyGridState_ *st;
    if (n == NULL || n->widget_id != LNV_WIDGET_PROPERTY_GRID || n->widget_state == NULL) return false;
    st = (const LnvUiPropertyGridState_ *)n->widget_state;
    if (!st->editor_active) return false;
    if (out_prop_id != NULL) *out_prop_id = st->editor_prop_id;
    if (out_editor_row != NULL) *out_editor_row = st->editor_row;
    return true;
}
