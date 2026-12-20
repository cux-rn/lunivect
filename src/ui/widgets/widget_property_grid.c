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
#define LNV_WPG_MAX_STR_BYTES 256u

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
    char cached_measure_mono[64];
    bool cached_measure_valid;
    uint32_t auto_measure_runs;
    uint8_t last_focus_ring_mode; /* 0=none, 1=row, 2=outer (for deterministic focus-ring tests) */

    bool dragging_split;
    bool drag_moved;
    bool hovered_split;
    float drag_start_x;
    uint64_t drag_pointer_id;

    LnvNode self_node;
    LnvUi *self_ui;
} LnvUiPropertyGridState_;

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

static void lnv_wpg_clear_rows_(LnvUi *ui, LnvUiPropertyGridState_ *st)
{
    uint32_t i;
    if (st->rows != NULL) {
        for (i = 0u; i < st->row_count; ++i) {
            lnv_w_text_cache_fini_(ui, &st->rows[i].name_tc);
            lnv_w_text_cache_fini_(ui, &st->rows[i].val_tc);
        }
        lnv_free(ui->alloc, st->rows, (size_t)st->row_cap * sizeof(LnvWpgRow_), LNV_ALIGNOF(LnvWpgRow_));
        st->rows = NULL;
    }
    st->row_count = 0u;
    st->row_cap = 0u;
}

static LnvResult lnv_wpg_push_row_(LnvUi *ui, LnvUiPropertyGridState_ *st, bool is_group,
                                   uint32_t entry_idx, uint32_t group_idx)
{
    if (st->row_count == st->row_cap) {
        uint32_t ncap = (st->row_cap == 0u) ? 32u : st->row_cap * 2u;
        LnvWpgRow_ *nr = (LnvWpgRow_ *)lnv_realloc(
            ui->alloc, st->rows, (size_t)st->row_cap * sizeof(LnvWpgRow_),
            (size_t)ncap * sizeof(LnvWpgRow_), LNV_ALIGNOF(LnvWpgRow_));
        if (nr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        st->rows = nr;
        st->row_cap = ncap;
    }
    memset(&st->rows[st->row_count], 0, sizeof(LnvWpgRow_));
    st->rows[st->row_count].is_group_header = is_group;
    st->rows[st->row_count].entry_idx = entry_idx;
    st->rows[st->row_count].group_idx = group_idx;
    st->row_count++;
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
    LnvStr filter = lnv_wpg_filter_text_(ui, n, &st->last_filter_hash);
    uint32_t g, i;
    LnvResult r;

    lnv_wpg_clear_rows_(ui, st);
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
                r = lnv_wpg_push_row_(ui, st, true, i, g);
                if (r != LNV_OK) return r;
                pushed_header = true;
            }
            if (!st->groups[g].collapsed) {
                r = lnv_wpg_push_row_(ui, st, false, i, g);
                if (r != LNV_OK) return r;
            }
        }
    }
    if (st->selected_row >= (int32_t)st->row_count) {
        st->selected_row = (st->row_count > 0u) ? (int32_t)(st->row_count - 1u) : -1;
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

static LnvResult lnv_wpg_reload_source_(LnvUi *ui, LnvNode pg_node)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvPropertySource *src;
    uint32_t gen;
    uint32_t count = 0u, i;
    LnvPropertyEntry *next_entries = NULL;
    LnvWpgGroup_ *next_groups = NULL;
    LnvWpgGroup_ *shrunk = NULL;
    uint32_t next_gcount = 0u;
    uint32_t next_gcap = 0u;
    LnvResult r = lnv_wpg_resolve_(ui, pg_node, &st, &n);
    if (r != LNV_OK) return r;

    src = st->source;
    gen = ++st->reload_gen;
    if (src == NULL || src->vtbl == NULL || src->vtbl->count == NULL || src->vtbl->describe == NULL) {
        lnv_wpg_clear_data_(ui, st);
        st->cached_measure_valid = false;
        return LNV_OK;
    }

    ui->callback_depth++;
    count = src->vtbl->count(src);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    r = lnv_wpg_resolve_(ui, pg_node, &st, &n);
    if (r != LNV_OK) return r;
    if (st->reload_gen != gen || st->source != src) return LNV_OK;

    if (count > LNV_WPG_MAX_ENTRIES) count = LNV_WPG_MAX_ENTRIES;
    if (count == 0u) {
        lnv_wpg_clear_data_(ui, st);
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
        if (st->reload_gen != gen || st->source != src) {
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

    lnv_wpg_clear_data_(ui, st);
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
                if (st->source != NULL && st->source->vtbl != NULL && st->source->vtbl->get_value != NULL &&
                    st->source->vtbl->get_value(st->source, e->id, &val) == LNV_OK) {
                    lnv_wpg_format_value_(e, &val, vbuf, sizeof(vbuf));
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
            lnv_w_text_cache_fini_(ui, &probe_tc);
            st->cached_max_name_w = max_name_w;
            st->cached_max_val_w = max_val_w;
            st->cached_measure_font_size = fs;
            st->cached_measure_fonts_ver = ui->fonts_version;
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
        (void)snprintf(buf, cap, "%.3g", (double)v->u.f);
        break;
    case LNV_VALUE_LENGTH:
        (void)snprintf(buf, cap, "%.1f", (double)v->u.length.value);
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
    st->selected_row = -1;
    st->hovered_row = -1;
    return LNV_OK;
}

static void lnv_wpg_fini_(const LnvWidgetSelf *self)
{
    LnvUiPropertyGridState_ *st = (LnvUiPropertyGridState_ *)self->state;
    if (st == NULL) return;
    lnv_w_text_cache_fini_(self->ui, &st->desc_tc);
    lnv_w_text_cache_fini_(self->ui, &st->tip_tc);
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
    float desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? 44.0f : 0.0f;
    float nat_h;
    LnvMeasureResult m;

    if (st != NULL && n != NULL) {
        uint64_t fh = 0ull;
        (void)lnv_wpg_filter_text_(self->ui, n, &fh);
        if (fh != st->last_filter_hash) {
            (void)lnv_wpg_rebuild_rows_(self->ui, st, n);
        }
    }

    nat_h = (float)(st != NULL ? st->row_count : 0u) * row_h + desc_h;
    if (!isfinite(nat_h) || nat_h > 480.0f) nat_h = 480.0f;
    m.size.x = isfinite(c.max_width) ? c.max_width : 360.0f;
    m.size.y = isfinite(c.max_height) ? c.max_height : nat_h;
    m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(m.size.y, c.max_height));
    m.baseline = NAN;
    return m;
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
    float row_h, ratio, desc_h, list_h, split_x, name_x, name_w, val_x, val_w;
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
    ratio = lnv_wpg_effective_ratio_(self->ui, n, st, bounds.w);
    desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? 46.0f : 0.0f;
    if (desc_h > bounds.h * 0.4f) desc_h = 0.0f;
    list_h = fmaxf(0.0f, bounds.h - desc_h);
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

    first_row = (uint32_t)floorf(scroll.y / row_h);
    last_row = (uint32_t)ceilf((scroll.y + list_h) / row_h) + 1u;
    if (first_row > st->row_count) first_row = st->row_count;
    if (last_row > st->row_count) last_row = st->row_count;

    float scale = lnv_ui_effective_content_scale_(self->ui, n->self_handle);
    float list_bottom = lnv_w_snap_px_(bounds.y + list_h, scale);
    lnv_canvas_push_clip_rect(canvas, lnv_rect(bounds.x + 1.0f, bounds.y + 1.0f,
                                               fmaxf(0.0f, bounds.w - 2.0f),
                                               fmaxf(0.0f, list_bottom - (bounds.y + 1.0f))));
    for (r = first_row; r < last_row; ++r) {
        LnvWpgRow_ *rw = &st->rows[r];
        float ry = bounds.y + (float)r * row_h - scroll.y;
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
            lnv_w_draw_icon_(canvas, icon_name, ibox, muted_c);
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

            memset(&val, 0, sizeof(val));
            if (st->source != NULL && st->source->vtbl != NULL && st->source->vtbl->get_value != NULL &&
                st->source->vtbl->get_value(st->source, e->id, &val) == LNV_OK) {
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
        lnv_wpg_measure_hover_tip_(self->ui, n, st, hover_tip_text, bounds.w);
        tw = fminf(fmaxf(24.0f, bounds.w - 12.0f), ceilf(st->tip_tc.measured_w) + 14.0f);
        th = fminf(fmaxf(22.0f, bounds.h - 4.0f), fmaxf(22.0f, ceilf(st->tip_tc.measured_h) + 8.0f));
        tx = is_rtl ? (bounds.x + bounds.w - tw - 6.0f) : (bounds.x + 6.0f);
        ty = hover_tip_y + row_h + 2.0f;
        if (ty + th > bounds.y + bounds.h - 2.0f) ty = hover_tip_y - th - 2.0f;
        if (ty < bounds.y + 2.0f) ty = bounds.y + 2.0f;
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
    LnvVec2 scroll;
    double raw;
    if (st->row_count == 0u || !isfinite(pos.x) || !isfinite(pos.y)) return -1;
    row_h = fmaxf(16.0f, lnv_wpg_float_prop_(ui, n, LNV_PROP_ROW_HEIGHT, 28.0f));
    desc_h = lnv_wpg_bool_prop_(ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? 46.0f : 0.0f;
    if (desc_h > n->layout.bounds.h * 0.4f) desc_h = 0.0f;
    list_h = fmaxf(0.0f, n->layout.bounds.h - desc_h);
    if (pos.x < 0.0f || pos.x >= n->layout.bounds.w || pos.y < 0.0f || pos.y >= list_h) {
        return -1;
    }
    scroll = lnv_wpg_scroll_offset_(ui, n);
    if (!isfinite(scroll.y)) return -1;
    raw = floor(((double)pos.y + (double)scroll.y) / (double)row_h);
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
    name_ratio = lnv_wpg_effective_ratio_(ui, n, st, n->layout.bounds.w);
    name_w = floorf(n->layout.bounds.w * name_ratio);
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
        lnv_wpg_measure_hover_tip_(ui, n, st, label, n->layout.bounds.w);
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
        LnvValue val;
        if (e->read_only || st->source == NULL || st->source->vtbl == NULL || st->source->vtbl->get_value == NULL) {
            return;
        }
        if (st->source->vtbl->get_value(st->source, prop_id, &val) != LNV_OK) return;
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
    if (st == NULL || n == NULL || (n->states & LNV_STATE_DISABLED) != 0u || event == NULL) return false;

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
        float bw = n->layout.bounds.w;
        if (st->dragging_split && bw > 20.0f) {
            float new_r = is_rtl ? ((bw - event->position.x) / bw) : (event->position.x / bw);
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
            float split_x = is_rtl ? (bw * (1.0f - ratio)) : (bw * ratio);
            float desc_h = lnv_wpg_bool_prop_(self->ui, n, LNV_PROP_SHOW_DESCRIPTIONS, true) ? 46.0f : 0.0f;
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
        float bw = n->layout.bounds.w;
        float ratio = lnv_wpg_effective_ratio_(self->ui, n, st, bw);
        float split_x = is_rtl ? (bw * (1.0f - ratio)) : (bw * ratio);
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
            st->selected_row = row;
            (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
            if (lnv_wpg_resolve_(self->ui, self->node, &st, &n) == LNV_OK &&
                (uint32_t)row < st->row_count) {
                lnv_wpg_activate_row_(self->ui, self->node, st, (uint32_t)row);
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
        int32_t cur = (st->selected_row >= 0) ? st->selected_row : 0;
        if (k == LNV_KEY_DOWN && cur + 1 < (int32_t)st->row_count) {
            st->selected_row = cur + 1;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
        if (k == LNV_KEY_UP && cur > 0) {
            st->selected_row = cur - 1;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
        if ((k == LNV_KEY_SPACE || k == LNV_KEY_RETURN) && (uint32_t)cur < st->row_count) {
            lnv_wpg_activate_row_(self->ui, self->node, st, (uint32_t)cur);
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

LnvResult lnv_property_grid_set_source(LnvUi *ui, LnvNode property_grid, LnvPropertySource *source)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wpg_resolve_(ui, property_grid, &st, &n);
    if (r != LNV_OK) return r;
    if (source != NULL && (source->vtbl == NULL || source->vtbl->size < (uint32_t)sizeof(LnvPropertySourceVtbl))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    st->source = source;
    r = lnv_wpg_reload_source_(ui, property_grid);
    lnv_ui_mark_node_dirty_handle_(ui, property_grid,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return r;
}

LnvResult lnv_property_grid_refresh(LnvUi *ui, LnvNode property_grid)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wpg_resolve_(ui, property_grid, &st, &n);
    if (r != LNV_OK) return r;
    r = lnv_wpg_reload_source_(ui, property_grid);
    lnv_ui_mark_node_dirty_handle_(ui, property_grid,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return r;
}

LnvResult lnv_property_grid_visible_count(const LnvUi *ui, LnvNode property_grid, uint32_t *out_count)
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
        (void)lnv_wpg_rebuild_rows_(ui->self_mut, st, n);
    }
    *out_count = st->row_count;
    return LNV_OK;
}

LnvResult lnv_property_grid_get_visible_entry(const LnvUi *ui, LnvNode property_grid,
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
        (void)lnv_wpg_rebuild_rows_(ui->self_mut, st, n);
    }
    if (visible_index >= st->row_count) return LNV_ERR_NOT_FOUND;
    *out_entry = st->entries[st->rows[visible_index].entry_idx];
    if (out_is_group_header != NULL) *out_is_group_header = st->rows[visible_index].is_group_header;
    return LNV_OK;
}

LnvResult lnv_property_grid_toggle_group(LnvUi *ui, LnvNode property_grid, const char *group_utf8)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    int32_t gidx;
    LnvResult r;
    if (group_utf8 == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wpg_resolve_(ui, property_grid, &st, &n);
    if (r != LNV_OK) return r;
    gidx = lnv_wpg_find_group_(st, group_utf8);
    if (gidx < 0) return LNV_ERR_NOT_FOUND;
    st->groups[gidx].collapsed = !st->groups[gidx].collapsed;
    r = lnv_wpg_rebuild_rows_(ui, st, n);
    lnv_ui_mark_node_dirty_handle_(ui, property_grid,
                                   LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return r;
}

LnvResult lnv_property_grid_set_value(LnvUi *ui, LnvNode property_grid,
                                      uint32_t prop_id, const LnvValue *val)
{
    LnvUiPropertyGridState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvPropertySource *src = NULL;
    uint32_t i;
    const LnvPropertyEntry *found = NULL;
    LnvResult r;
    if (val == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wpg_resolve_(ui, property_grid, &st, &n);
    if (r != LNV_OK) return r;
    for (i = 0u; i < st->entry_count; ++i) {
        if (st->entries[i].id == prop_id) {
            found = &st->entries[i];
            break;
        }
    }
    if (found == NULL) return LNV_ERR_NOT_FOUND;
    if (found->read_only) return LNV_ERR_UNSUPPORTED;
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
        const LnvUiClassEntry_ *c = &((const LnvUiClassEntry_ *)ui->classes.data)[walk_slot];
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
            const LnvUiClassEntry_ *c = &((const LnvUiClassEntry_ *)ui->classes.data)[walk_slot];
            uint32_t i;
            for (i = 0u; i < c->own_prop_count; ++i) {
                const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, c->own_props[i]);
                LnvPropertyEntry e = lnv_property_entry_default();
                if (pe != NULL) {
                    e.id = pe->id;
                    e.group_utf8 = c->name;
                    e.name_utf8 = pe->name;
                    e.type = pe->type;
                    e.read_only = (pe->flags & LNV_PROP_READ_ONLY) != 0u;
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

static const LnvWidgetCallbacks lnv_cb_property_grid_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wpg_init_, lnv_wpg_fini_, lnv_wpg_measure_, NULL, lnv_wpg_draw_,
    lnv_wpg_event_, lnv_wpg_semantics_, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL,
};

LnvResult lnv_ui_register_widget_property_grid(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_property_grid_, &lnv_cb_property_grid_,
                                             sizeof(LnvUiPropertyGridState_),
                                             LNV_ALIGNOF(LnvUiPropertyGridState_));
}
