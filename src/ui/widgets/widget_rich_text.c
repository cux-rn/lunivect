/*
 * Lunivect UI Pro - Read-Only RichText widget (multi-style LnvTextLayout runs, exact link
 * hit-testing, text selection & Ctrl/Cmd+C copy, LNV_ROLE_LINK virtual children, focus ring,
 * reentry-safe link callback; T5-UI-05, RFC-0023 §8.2).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

typedef struct LnvWrtSpan_ {
    char *text;
    uint32_t text_len;
    LnvRichTextStyleFlags style;
    LnvColor8 color;
    float font_scale;
    uint64_t link_id;
    uint32_t link_sub_id; /* 1-based link index when link_id != 0, else 0 */
    uint32_t byte_start;
    uint32_t byte_end;
} LnvWrtSpan_;

typedef struct LnvUiRichTextState_ {
    LnvWrtSpan_ *spans;
    uint32_t span_count;
    uint32_t link_count;
    int32_t focused_link_idx; /* 0..link_count-1, or -1 */

    char *plain_text;
    size_t plain_len;
    size_t plain_cap;

    uint32_t sel_anchor;
    uint32_t sel_caret;
    bool dragging;
    bool over_link;
    uint64_t drag_pointer_id;

    LnvRichTextLinkFn link_fn;
    void *link_user;

    LnvTextLayout *layout;
    float layout_max_w;
    float layout_base_fs;
    uint32_t layout_fonts_version;
    uint32_t layout_text_key;
    uint32_t layout_family_str;
    uint64_t layout_family_hash;
    uint32_t layout_lang_str;
    uint64_t layout_lang_hash;
    int16_t layout_font_weight;
    uint8_t layout_font_style;
    uint8_t layout_direction;
    uint8_t layout_align;
    LnvColor8 layout_fg;
    LnvColor8 layout_link_col;
    bool layout_dirty;
    bool forced_neg_tab_index;
    bool internal_prop_write;
} LnvUiRichTextState_;

static bool lnv_wrt_is_primary_mod_(LnvKeyMods mods)
{
#if defined(__APPLE__)
    return (mods & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
#else
    return (mods & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u;
#endif
}

static bool lnv_wrt_selectable_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SELECTABLE);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return true;
}

static LnvResult lnv_wrt_resolve_(const LnvUi *ui, LnvNode node, LnvUiRichTextState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvUiRichTextState_ *st;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (n->widget_id != LNV_WIDGET_RICH_TEXT) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiRichTextState_ *)n->widget_state;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

/* The same for a function that changes something. */
static LnvResult lnv_wrt_resolve_mutable_(LnvUi *ui, LnvNode node, const char *fn,
                                          LnvUiRichTextState_ **out_st, const LnvUiNode_ **out_n)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, fn);
    return r == LNV_OK ? lnv_wrt_resolve_(ui, node, out_st, out_n) : r;
}

static void lnv_wrt_free_spans_(const LnvAllocator *alloc, LnvWrtSpan_ *spans, uint32_t count)
{
    uint32_t i;
    if (spans == NULL) return;
    for (i = 0u; i < count; ++i) {
        if (spans[i].text != NULL) lnv_free(alloc, spans[i].text, (size_t)spans[i].text_len + 1u, 1u);
    }
    lnv_free(alloc, spans, (size_t)count * sizeof(LnvWrtSpan_), LNV_ALIGNOF(LnvWrtSpan_));
}

static void lnv_wrt_drop_layout_(LnvUiRichTextState_ *st)
{
    if (st->layout != NULL) {
        lnv_text_layout_destroy(st->layout);
        st->layout = NULL;
    }
    st->layout_dirty = true;
}

static const LnvWrtSpan_ *lnv_wrt_span_by_link_sub_(const LnvUiRichTextState_ *st, uint32_t sub_id)
{
    uint32_t i;
    if (sub_id == 0u) return NULL;
    for (i = 0u; i < st->span_count; ++i) {
        if (st->spans[i].link_sub_id == sub_id) return &st->spans[i];
    }
    return NULL;
}

static uint64_t lnv_wrt_style_hash_(const LnvTextStyle *s)
{
    uint32_t fbits = 0u;
    uint64_t h = 14695981039346656037ULL;
    float sz = (s->size == 0.0f) ? 0.0f : s->size;
    memcpy(&fbits, &sz, sizeof(fbits));
    h ^= (uint64_t)s->font.weight;       h *= 1099511628211ULL;
    h ^= (uint64_t)s->font.style;        h *= 1099511628211ULL;
    h ^= (uint64_t)fbits;                h *= 1099511628211ULL;
    h ^= (uint64_t)s->color.r | ((uint64_t)s->color.g << 8) |
         ((uint64_t)s->color.b << 16) | ((uint64_t)s->color.a << 24);
    h *= 1099511628211ULL;
    h ^= (uint64_t)s->decoration | ((uint64_t)s->decoration_style << 8);
    h *= 1099511628211ULL;
    h ^= (uint64_t)s->decoration_color.r | ((uint64_t)s->decoration_color.g << 8) |
         ((uint64_t)s->decoration_color.b << 16) | ((uint64_t)s->decoration_color.a << 24);
    h *= 1099511628211ULL;
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return h;
}

static bool lnv_wrt_style_eq_(const LnvTextStyle *a, const LnvTextStyle *b)
{
    return a->font.weight == b->font.weight &&
           a->font.style == b->font.style &&
           a->size == b->size &&
           a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->color.a == b->color.a &&
           a->decoration == b->decoration &&
           a->decoration_style == b->decoration_style &&
           a->decoration_color.r == b->decoration_color.r &&
           a->decoration_color.g == b->decoration_color.g &&
           a->decoration_color.b == b->decoration_color.b &&
           a->decoration_color.a == b->decoration_color.a;
}

static bool lnv_wrt_is_cp_boundary_(const char *buf, size_t len, uint32_t off)
{
    if (off > len) return false;
    if (off == 0u || off == len) return true;
    return (((uint8_t)buf[off]) & 0xC0u) != 0x80u;
}

static void lnv_wrt_sync_focusability_(LnvUi *ui, LnvNode node)
{
    LnvUiRichTextState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    bool sel_en, has_links, want_focus;
    int32_t cur_tab = 0;
    const LnvUiPropEntry_ *pt;
    if (lnv_wrt_resolve_(ui, node, &st, &n) != LNV_OK) return;
    sel_en = lnv_wrt_selectable_(ui, n);
    has_links = (st->link_count > 0u);
    want_focus = has_links || (sel_en && st->plain_len > 0u);

    pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TAB_INDEX);
    if (pt != NULL && lnv_uiprop_is_applicable_(ui, n, pt)) {
        LnvValue tv;
        (void)lnv_uiprop_eval_(ui, n, pt, &tv);
        if (tv.type == LNV_VALUE_INT32) cur_tab = tv.u.i;
    }

    st->internal_prop_write = true;
    (void)lnv_node_set_bool(ui, node, LNV_PROP_FOCUSABLE, want_focus);
    if (lnv_wrt_resolve_(ui, node, &st, &n) == LNV_OK) {
        if (has_links || !want_focus) {
            if (st->forced_neg_tab_index) {
                st->forced_neg_tab_index = false;
                (void)lnv_node_set_int(ui, node, LNV_PROP_TAB_INDEX, 0);
            }
        } else if (cur_tab >= 0) {
            st->forced_neg_tab_index = true;
            (void)lnv_node_set_int(ui, node, LNV_PROP_TAB_INDEX, -1);
        }
        if (lnv_wrt_resolve_(ui, node, &st, &n) == LNV_OK) {
            st->internal_prop_write = false;
        }
    }
}

static LnvRect *lnv_wrt_query_sel_rects_(const LnvAllocator *alloc, LnvTextLayout *layout,
                                         uint32_t s0, uint32_t s1,
                                         LnvRect *stack_buf, uint32_t stack_cap,
                                         uint32_t *out_count, bool *out_heap)
{
    uint32_t rc = lnv_text_layout_selection_rects(layout, s0, s1, stack_buf, stack_cap);
    *out_heap = false;
    if (rc > stack_cap) {
        size_t bytes = 0u;
        if (!lnv_mul_overflow_size((size_t)rc, sizeof(LnvRect), &bytes)) {
            LnvRect *hb = (LnvRect *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvRect));
            if (hb != NULL) {
                uint32_t rc2 = lnv_text_layout_selection_rects(layout, s0, s1, hb, rc);
                *out_count = (rc2 <= rc) ? rc2 : rc;
                *out_heap = true;
                return hb;
            }
        }
        *out_count = stack_cap;
        return stack_buf;
    }
    *out_count = rc;
    return stack_buf;
}

static LnvTextLayout *lnv_wrt_ensure_layout_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRichTextState_ *st,
                                             float max_width)
{
    LnvColor8 fg, link_col;
    LnvTextStyle *styles = NULL;
    LnvTextStyleRun *runs = NULL;
    LnvHashMapU64 style_map;
    uint32_t style_cap = 0u, unique_styles = 0u, run_count = 0u, i;
    float base_fs;
    uint8_t dir, align = (uint8_t)LNV_TEXT_ALIGN_START;
    const LnvUiPropEntry_ *p_align;
    LnvTextLayoutDesc ld;
    LnvTextStyle base_st;
    LnvUiTextExtView_ ext;
    uint64_t fam_hash, lang_hash;

    if (ui == NULL || ui->text == NULL || n == NULL || st == NULL || st->plain_len == 0u) return NULL;
    fg = lnv_w_effective_fg_(ui, n);
    link_col = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    base_fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
    dir = n->layout_cache.direction;
    p_align = lnv_uireg_prop_by_id_(ui, LNV_PROP_TEXT_ALIGN);
    if (p_align != NULL && lnv_uiprop_is_applicable_(ui, n, p_align)) {
        LnvValue av;
        (void)lnv_uiprop_eval_(ui, n, p_align, &av);
        if (av.type == LNV_VALUE_ENUM && av.u.bits <= LNV_TEXT_ALIGN_JUSTIFY) align = (uint8_t)av.u.bits;
    }
    lnv_w_text_style_(ui, n, base_fs, &ext, &base_st);
    fam_hash = base_st.font.family != NULL ? lnv_hash_bytes(base_st.font.family, strlen(base_st.font.family), 1u) : 0u;
    lang_hash = base_st.lang != NULL ? lnv_hash_bytes(base_st.lang, strlen(base_st.lang), 1u) : 0u;

    if (st->layout != NULL && !st->layout_dirty &&
        fabsf(st->layout_max_w - max_width) <= 0.01f &&
        fabsf(st->layout_base_fs - base_fs) <= 0.01f &&
        st->layout_family_str == n->inherit_cache.font_family_str &&
        st->layout_family_hash == fam_hash &&
        st->layout_lang_str == n->inherit_cache.lang_str &&
        st->layout_lang_hash == lang_hash &&
        st->layout_font_weight == n->inherit_cache.font_weight &&
        st->layout_font_style == n->inherit_cache.font_style &&
        st->layout_direction == dir &&
        st->layout_align == align &&
        st->layout_fonts_version == ui->fonts_version &&
        lnv_uitext_key_hit_(st->layout_text_key, lnv_uitext_key_(ui, n)) &&
        memcmp(&st->layout_fg, &fg, sizeof(fg)) == 0 &&
        memcmp(&st->layout_link_col, &link_col, sizeof(link_col)) == 0) {
        return st->layout;
    }

    lnv_wrt_drop_layout_(st);

    /* Count non-empty spans for style/run table (capped at LNV_TEXT_MAX_STYLES). */
    for (i = 0u; i < st->span_count; ++i) {
        if (st->spans[i].text_len > 0u) ++run_count;
    }
    if (run_count == 0u) return NULL;
    style_cap = (run_count <= LNV_TEXT_MAX_STYLES) ? run_count : LNV_TEXT_MAX_STYLES;

    styles = (LnvTextStyle *)lnv_alloc(ui->alloc, (size_t)style_cap * sizeof(LnvTextStyle),
                                       LNV_ALIGNOF(LnvTextStyle));
    runs = (LnvTextStyleRun *)lnv_alloc(ui->alloc, (size_t)run_count * sizeof(LnvTextStyleRun),
                                        LNV_ALIGNOF(LnvTextStyleRun));
    if (styles == NULL || runs == NULL) {
        if (styles != NULL) lnv_free(ui->alloc, styles, (size_t)style_cap * sizeof(LnvTextStyle), LNV_ALIGNOF(LnvTextStyle));
        if (runs != NULL) lnv_free(ui->alloc, runs, (size_t)run_count * sizeof(LnvTextStyleRun), LNV_ALIGNOF(LnvTextStyleRun));
        return NULL;
    }
    memset(styles, 0, (size_t)style_cap * sizeof(LnvTextStyle));
    memset(runs, 0, (size_t)run_count * sizeof(LnvTextStyleRun));
    lnv_hashmap_u64_init(&style_map, ui->alloc);
    (void)lnv_hashmap_u64_reserve(&style_map, (size_t)style_cap);

    {
        uint32_t ri = 0u;
        for (i = 0u; i < st->span_count; ++i) {
            const LnvWrtSpan_ *sp = &st->spans[i];
            LnvTextStyle cand;
            uint32_t si = 0u;
            uint64_t h, existing_idx = 0u;
            bool bucket_hit = false;
            bool found = false;
            if (sp->text_len == 0u) continue;
            cand = base_st;
            if ((sp->style & LNV_RICH_TEXT_BOLD) != 0u && cand.font.weight < 700u) {
                cand.font.weight = 700u;
            }
            if ((sp->style & LNV_RICH_TEXT_ITALIC) != 0u) {
                cand.font.style = LNV_FONT_STYLE_ITALIC;
            }
            cand.size = base_fs * sp->font_scale;
            cand.color = (sp->style & LNV_RICH_TEXT_CUSTOM_COLOR) != 0u
                             ? sp->color
                             : (sp->link_id != 0u ? link_col : fg);
            cand.decoration = 0u;
            if ((sp->style & LNV_RICH_TEXT_UNDERLINE) != 0u || sp->link_id != 0u) {
                cand.decoration |= LNV_TEXT_UNDERLINE;
            }
            if ((sp->style & LNV_RICH_TEXT_STRIKETHROUGH) != 0u) {
                cand.decoration |= LNV_TEXT_STRIKETHROUGH;
            }
            cand.decoration_style = LNV_TEXT_DECORATION_SOLID;
            cand.decoration_color = cand.color;

            h = lnv_wrt_style_hash_(&cand);
            {
                uint32_t probe;
                uint64_t empty_key = h;
                bool found_empty = false;
                for (probe = 0u; probe < 8u; ++probe) {
                    uint64_t pk = h + (uint64_t)probe * 0x9e3779b97f4a7c15ULL;
                    bucket_hit = lnv_hashmap_u64_get(&style_map, pk, &existing_idx);
                    if (!bucket_hit) {
                        empty_key = pk;
                        found_empty = true;
                        break;
                    }
                    if (existing_idx < (uint64_t)unique_styles &&
                        lnv_wrt_style_eq_(&styles[existing_idx], &cand)) {
                        si = (uint32_t)existing_idx;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    if (unique_styles < style_cap) {
                        si = unique_styles++;
                        styles[si] = cand;
                        if (found_empty) {
                            (void)lnv_hashmap_u64_set(&style_map, empty_key, (uint64_t)si);
                        }
                    } else {
                        si = style_cap - 1u;
                    }
                }
            }
            runs[ri].start = sp->byte_start;
            runs[ri].end = sp->byte_end;
            runs[ri].style = si;
            ++ri;
        }
    }
    lnv_hashmap_u64_destroy(&style_map);

    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = ui->fonts;
    ld.text = st->plain_text;
    ld.text_len = st->plain_len;
    ld.styles = styles;
    ld.style_count = unique_styles;
    ld.runs = runs;
    ld.run_count = run_count;
    ld.max_width = max_width;
    ld.align = (LnvTextAlign)align;
    ld.wrap = LNV_TEXT_WRAP_WORD;
    ld.direction = (n->layout_cache.direction == 2u) ? LNV_TEXT_DIRECTION_RTL : LNV_TEXT_DIRECTION_AUTO;

    (void)lnv_text_layout_create(ui->text, &ld, &st->layout);
    lnv_free(ui->alloc, styles, (size_t)style_cap * sizeof(LnvTextStyle), LNV_ALIGNOF(LnvTextStyle));
    lnv_free(ui->alloc, runs, (size_t)run_count * sizeof(LnvTextStyleRun), LNV_ALIGNOF(LnvTextStyleRun));

    if (st->layout != NULL) {
        st->layout_max_w = max_width;
        st->layout_base_fs = base_fs;
        st->layout_family_str = n->inherit_cache.font_family_str;
        st->layout_family_hash = fam_hash;
        st->layout_lang_str = n->inherit_cache.lang_str;
        st->layout_lang_hash = lang_hash;
        st->layout_font_weight = n->inherit_cache.font_weight;
        st->layout_font_style = n->inherit_cache.font_style;
        st->layout_direction = dir;
        st->layout_align = align;
        st->layout_fonts_version = ui->fonts_version;
        st->layout_text_key = lnv_uitext_key_(ui, n);
        st->layout_fg = fg;
        st->layout_link_col = link_col;
        st->layout_dirty = false;
    }
    return st->layout;
}

static uint32_t lnv_wrt_pos_at_point_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRichTextState_ *st, LnvVec2 local_pt);

static uint32_t lnv_wrt_hit_test_link_sub_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRichTextState_ *st,
                                           LnvVec2 local_pt)
{
    LnvRect cr;
    LnvTextLayout *layout;
    LnvVec2 rel;
    uint32_t i, at;
    if (st->link_count == 0u || st->plain_len == 0u) return 0u;
    cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    layout = lnv_wrt_ensure_layout_(ui, n, st, cr.w);
    if (layout == NULL) return 0u;
    rel = lnv_vec2(local_pt.x - cr.x, local_pt.y - cr.y);
    at = lnv_wrt_pos_at_point_(ui, n, st, local_pt); /* beside the character that is there: only a link that has it can be it */

    for (i = 0u; i < st->span_count; ++i) {
        const LnvWrtSpan_ *sp = &st->spans[i];
        LnvRect srects[16];
        LnvRect *rects;
        bool is_heap = false;
        uint32_t rc = 0u, ri;
        if (sp->link_id == 0u || sp->text_len == 0u || at < sp->byte_start || at > sp->byte_end) continue;
        rects = lnv_wrt_query_sel_rects_(ui->alloc, layout, sp->byte_start, sp->byte_end,
                                         srects, 16u, &rc, &is_heap);
        for (ri = 0u; ri < rc; ++ri) {
            if (rel.x >= rects[ri].x && rel.x <= rects[ri].x + rects[ri].w &&
                rel.y >= rects[ri].y && rel.y <= rects[ri].y + rects[ri].h) {
                if (is_heap) lnv_free(ui->alloc, rects, (size_t)rc * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
                return sp->link_sub_id;
            }
        }
        if (is_heap) lnv_free(ui->alloc, rects, (size_t)rc * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
    }
    return 0u;
}

static uint32_t lnv_wrt_pos_at_point_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiRichTextState_ *st,
                                      LnvVec2 local_pt)
{
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    LnvTextLayout *layout = lnv_wrt_ensure_layout_(ui, n, st, cr.w);
    LnvTextPosition pos;
    if (layout == NULL) return 0u;
    memset(&pos, 0, sizeof(pos));
    if (lnv_text_layout_hit_test(layout, lnv_vec2(local_pt.x - cr.x, local_pt.y - cr.y), &pos)) {
        if (pos.offset <= st->plain_len) return (uint32_t)pos.offset;
    }
    return (uint32_t)st->plain_len;
}

static void lnv_wrt_invoke_link_(LnvUi *ui, LnvNode node, LnvUiRichTextState_ *st, uint64_t link_id)
{
    LnvRichTextLinkFn fn = st->link_fn;
    void *user = st->link_user;
    if (fn == NULL || link_id == 0u) return;
    ui->callback_depth++;
    fn(user, ui, node, link_id);
    ui->callback_depth--;
}

static void lnv_wrt_set_selection_(LnvUi *ui, LnvNode node, LnvUiRichTextState_ *st,
                                   uint32_t anchor, uint32_t caret)
{
    if (anchor == st->sel_anchor && caret == st->sel_caret) return;
    st->sel_anchor = anchor;
    st->sel_caret = caret;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    lnv_uisem_notify_text_sel_(ui, node);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wrt_init_(const LnvWidgetSelf *self)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->focused_link_idx = -1;
    st->layout_dirty = true;
    return LNV_OK;
}

static void lnv_wrt_fini_(const LnvWidgetSelf *self)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    if (st == NULL) return;
    lnv_wrt_drop_layout_(st);
    lnv_wrt_free_spans_(self->ui->alloc, st->spans, st->span_count);
    st->spans = NULL;
    st->span_count = 0u;
    if (st->plain_text != NULL) {
        lnv_free(self->ui->alloc, st->plain_text, st->plain_cap, 1u);
        st->plain_text = NULL;
        st->plain_cap = 0u;
    }
}

static LnvMeasureResult lnv_wrt_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult m = {lnv_vec2(0.0f, 0.0f), NAN};
    LnvTextLayout *layout;
    if (st != NULL && n != NULL && st->plain_len > 0u) {
        layout = lnv_wrt_ensure_layout_(self->ui, n, st, c.max_width);
        if (layout != NULL) {
            LnvTextMetrics tm;
            lnv_text_layout_metrics(layout, &tm);
            m.size.x = tm.width;
            m.size.y = tm.height;
        }
    }
    m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(m.size.y, c.max_height));
    return m;
}

static void lnv_wrt_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    LnvTextLayout *layout;
    LnvTextEngine *engine;
    LnvColor8 fg;
    uint32_t run_count, i;
    if (st == NULL || n == NULL || st->plain_len == 0u) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;

    layout = lnv_wrt_ensure_layout_(self->ui, n, st, cr.w);
    if (layout == NULL) return;
    engine = lnv_text_layout_engine(layout);
    if (engine == NULL) return;
    fg = lnv_w_effective_fg_(self->ui, n);

    lnv_uidraw_push_clip_rect_(self->ui, canvas, cr);

    /* 1. Draw selection highlight behind text. */
    if (st->sel_anchor != st->sel_caret) {
        uint32_t s0 = st->sel_anchor < st->sel_caret ? st->sel_anchor : st->sel_caret;
        uint32_t s1 = st->sel_anchor > st->sel_caret ? st->sel_anchor : st->sel_caret;
        LnvRect sbuf[32];
        uint32_t sc = 0u;
        bool is_heap = false;
        LnvRect *srects = lnv_wrt_query_sel_rects_(self->ui->alloc, layout, s0, s1,
                                                   sbuf, 32u, &sc, &is_heap);
        LnvColor8 sel_col = lnv_w_color_with_alpha_(
            lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu)), 0.25f);
        LnvPaint sp = lnv_paint_solid(sel_col);
        for (i = 0u; i < sc; ++i) {
            LnvRect r = lnv_rect(srects[i].x + cr.x, srects[i].y + cr.y, srects[i].w, srects[i].h);
            lnv_canvas_fill_rect(canvas, r, &sp);
        }
        if (is_heap) lnv_free(self->ui->alloc, srects, (size_t)sc * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
    }

    /* 2. Draw each glyph run preserving its per-span style & color. */
    run_count = lnv_text_layout_run_count(layout);
    for (i = 0u; i < run_count; ++i) {
        LnvGlyphRun run;
        if (lnv_text_layout_run(layout, i, &run)) {
            if (run.color.a == 0u) run.color = fg;
            lnv_canvas_draw_glyph_run(canvas, engine, &run, lnv_vec2(cr.x, cr.y));
        }
    }

    /* 3. Draw per-span underline / strikethrough decorations via the unified Render2D path. */
    lnv_canvas_draw_text_decorations(canvas, layout, lnv_vec2(cr.x, cr.y), lnv_color8(0u, 0u, 0u, 0u));

    /* 4. Draw focus ring around the currently focused link span. */
    if ((n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u && st->focused_link_idx >= 0) {
        const LnvWrtSpan_ *fsp = lnv_wrt_span_by_link_sub_(st, (uint32_t)st->focused_link_idx + 1u);
        if (fsp != NULL && fsp->text_len > 0u) {
            LnvRect fbuf[16];
            uint32_t fc = 0u;
            bool is_heap = false;
            LnvRect *frects = lnv_wrt_query_sel_rects_(self->ui->alloc, layout, fsp->byte_start, fsp->byte_end,
                                                       fbuf, 16u, &fc, &is_heap);
            for (i = 0u; i < fc; ++i) {
                LnvRect fr = lnv_rect(frects[i].x + cr.x, frects[i].y + cr.y, frects[i].w, frects[i].h);
                lnv_w_draw_focus_ring_(self->ui, n, canvas, fr, lnv_corner_radii(2.0f));
            }
            if (is_heap) lnv_free(self->ui->alloc, frects, (size_t)fc * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
        }
    }

    lnv_canvas_pop(canvas);
}

static bool lnv_wrt_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    bool sel_en;
    if (st == NULL || n == NULL || event == NULL) return false;
    if ((n->states & LNV_STATE_DISABLED) != 0u && event->type != LNV_UI_EVENT_POINTER_CANCEL) return false;
    sel_en = lnv_wrt_selectable_(self->ui, n);

    if (event->type == LNV_UI_EVENT_FOCUS_GAINED) {
        if (st->link_count > 0u && st->focused_link_idx < 0) {
            st->focused_link_idx = 0;
            lnv_uisem_notify_focus_(self->ui);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        uint32_t hit_sub = lnv_wrt_hit_test_link_sub_(self->ui, n, st, event->position);
        if (hit_sub > 0u) {
            const LnvWrtSpan_ *sp = lnv_wrt_span_by_link_sub_(st, hit_sub);
            st->focused_link_idx = (int32_t)(hit_sub - 1u);
            if (sp != NULL) {
                lnv_wrt_invoke_link_(self->ui, self->node, st, sp->link_id);
            }
            return true;
        }
        if (sel_en) {
            LnvVec2 pos = event->position;
            uint64_t ptr_id = event->input->u.pointer.pointer_id;
            uint32_t off;
            (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
            if (lnv_wrt_resolve_(self->ui, self->node, &st, &n) != LNV_OK ||
                (n->states & LNV_STATE_DISABLED) != 0u ||
                !lnv_wrt_selectable_(self->ui, n)) {
                return true;
            }
            off = lnv_wrt_pos_at_point_(self->ui, n, st, pos);
            st->dragging = true;
            st->drag_pointer_id = ptr_id;
            (void)lnv_node_capture_pointer(self->ui, self->node, st->drag_pointer_id);
            lnv_wrt_set_selection_(self->ui, self->node, st, off, off);
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_LONG_PRESS && st->dragging) {
        lnv_uitouch_keep_(self->ui, st->drag_pointer_id); /* a finger selects from here on, it does not scroll */
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && !st->dragging) {
        st->over_link = lnv_wrt_hit_test_link_sub_(self->ui, n, st, event->position) != 0u;
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && st->dragging && event->input != NULL &&
        event->input->u.pointer.pointer_id == st->drag_pointer_id) {
        uint32_t off = lnv_wrt_pos_at_point_(self->ui, n, st, event->position);
        lnv_wrt_set_selection_(self->ui, self->node, st, st->sel_anchor, off);
        return true;
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) &&
        st->dragging && (event->input == NULL || event->input->u.pointer.pointer_id == st->drag_pointer_id)) {
        st->dragging = false;
        (void)lnv_ui_release_pointer(self->ui, st->drag_pointer_id);
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        if (lnv_wrt_is_primary_mod_(mods)) {
            if ((k == (LnvKey)'a' || k == (LnvKey)'A') && sel_en) {
                lnv_wrt_set_selection_(self->ui, self->node, st, 0u, (uint32_t)st->plain_len);
                return true;
            }
            if ((k == (LnvKey)'c' || k == (LnvKey)'C') && sel_en && st->sel_anchor != st->sel_caret) {
                uint32_t s0 = st->sel_anchor < st->sel_caret ? st->sel_anchor : st->sel_caret;
                uint32_t s1 = st->sel_anchor > st->sel_caret ? st->sel_anchor : st->sel_caret;
                if (self->ui->has_host && self->ui->host.set_clipboard_text != NULL &&
                    s1 <= st->plain_len && s0 < s1) {
                    size_t clen = s1 - s0;
                    char *cbuf = (char *)lnv_alloc(self->ui->alloc, clen + 1u, 1u);
                    if (cbuf != NULL) {
                        memcpy(cbuf, st->plain_text + s0, clen);
                        cbuf[clen] = '\0';
                        (void)self->ui->host.set_clipboard_text(self->ui->host.user, cbuf);
                        lnv_free(self->ui->alloc, cbuf, clen + 1u, 1u);
                    }
                }
                return true;
            }
        }
        if (sel_en && (mods & LNV_MOD_SHIFT) != 0u) {
            if (k == LNV_KEY_LEFT) {
                uint32_t nxt = (uint32_t)lnv_text_prev_grapheme(st->plain_text, st->plain_len, st->sel_caret);
                lnv_wrt_set_selection_(self->ui, self->node, st, st->sel_anchor, nxt);
                return true;
            }
            if (k == LNV_KEY_RIGHT) {
                uint32_t nxt = (uint32_t)lnv_text_next_grapheme(st->plain_text, st->plain_len, st->sel_caret);
                lnv_wrt_set_selection_(self->ui, self->node, st, st->sel_anchor, nxt);
                return true;
            }
        }
        if (st->link_count > 0u) {
            if (k == LNV_KEY_TAB) {
                if ((mods & LNV_MOD_SHIFT) != 0u) {
                    if (st->focused_link_idx > 0) {
                        --st->focused_link_idx;
                        lnv_uisem_notify_focus_(self->ui);
                        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                        return true;
                    }
                    return false;
                }
                if (st->focused_link_idx + 1 < (int32_t)st->link_count) {
                    ++st->focused_link_idx;
                    lnv_uisem_notify_focus_(self->ui);
                    lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                    return true;
                }
                return false;
            }
            if (k == LNV_KEY_RETURN || k == LNV_KEY_SPACE) {
                uint32_t sub = (st->focused_link_idx >= 0) ? (uint32_t)st->focused_link_idx + 1u : 1u;
                const LnvWrtSpan_ *sp = lnv_wrt_span_by_link_sub_(st, sub);
                if (sp != NULL) lnv_wrt_invoke_link_(self->ui, self->node, st, sp->link_id);
                return true;
            }
        }
    }
    return false;
}

static void lnv_wrt_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiRichTextState_ *st = (const LnvUiRichTextState_ *)self->state;
    out->role = LNV_ROLE_TEXT;
    if (st != NULL && st->plain_text != NULL) {
        out->value_text = st->plain_text;
    }
}

static uint32_t lnv_wrt_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiRichTextState_ *st = (const LnvUiRichTextState_ *)self->state;
    uint32_t i, n_copy;
    if (st == NULL || st->link_count == 0u) return 0u;
    n_copy = st->link_count < max ? st->link_count : max;
    if (out_sub_ids != NULL) {
        for (i = 0u; i < n_copy; ++i) out_sub_ids[i] = i + 1u;
    }
    return st->link_count;
}

static LnvResult lnv_wrt_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvWrtSpan_ *sp;
    LnvRect cr;
    LnvTextLayout *layout;
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == 0u) {
        if (lnv_wrt_selectable_(self->ui, n)) {
            uint32_t s0 = st->sel_anchor < st->sel_caret ? st->sel_anchor : st->sel_caret;
            uint32_t s1 = st->sel_anchor > st->sel_caret ? st->sel_anchor : st->sel_caret;
            if (s0 > st->plain_len) s0 = (uint32_t)st->plain_len;
            if (s1 > st->plain_len) s1 = (uint32_t)st->plain_len;
            io_info->text_sel_start = s0;
            io_info->text_sel_end = s1;
            io_info->has_text_selection = true;
        } else {
            io_info->text_sel_start = 0u;
            io_info->text_sel_end = 0u;
            io_info->has_text_selection = false;
        }
        return LNV_OK;
    }
    sp = lnv_wrt_span_by_link_sub_(st, sub_id);
    if (sp == NULL) return LNV_ERR_NOT_FOUND;

    io_info->base.role = LNV_ROLE_LINK;
    io_info->base.name = sp->text;
    io_info->base.actions = LNV_SEM_ACTION_CLICK;
    io_info->set_size = st->link_count;
    io_info->pos_in_set = sub_id;

    cr = lnv_w_content_rect_(n, lnv_node_window_bounds(self->ui, self->node));
    layout = lnv_wrt_ensure_layout_(self->ui, n, st, cr.w);
    if (layout != NULL && sp->text_len > 0u) {
        LnvRect rects[8];
        uint32_t rc = lnv_text_layout_selection_rects(layout, sp->byte_start, sp->byte_end, rects, 8u);
        if (rc > 0u) {
            io_info->bounds_dip = lnv_rect(rects[0].x + cr.x, rects[0].y + cr.y, rects[0].w, rects[0].h);
        }
    }
    return LNV_OK;
}

static LnvResult lnv_wrt_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    const LnvWrtSpan_ *sp;
    LNV_UNUSED(arg);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == 0u) return LNV_ERR_UNSUPPORTED;
    sp = lnv_wrt_span_by_link_sub_(st, sub_id);
    if (sp == NULL) return LNV_ERR_NOT_FOUND;
    if (action != LNV_SEM_ACTION_CLICK) return LNV_ERR_UNSUPPORTED;
    st->focused_link_idx = (int32_t)(sub_id - 1u);
    lnv_wrt_invoke_link_(self->ui, self->node, st, sp->link_id);
    return LNV_OK;
}

static uint32_t lnv_wrt_sem_focused_sub_(const LnvWidgetSelf *self)
{
    const LnvUiRichTextState_ *st = (const LnvUiRichTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || (n->states & LNV_STATE_FOCUSED) == 0u) return 0u;
    if (st->focused_link_idx >= 0 && (uint32_t)st->focused_link_idx < st->link_count) {
        return (uint32_t)st->focused_link_idx + 1u;
    }
    return 0u;
}

static uint32_t lnv_wrt_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return 0u;
    return lnv_wrt_hit_test_link_sub_(self->ui, n, st, local_point);
}

static LnvResult lnv_wrt_sem_unit_range_(const LnvWidgetSelf *self, uint32_t sub_id,
                                         uint32_t unit, uint32_t byte_offset,
                                         uint32_t *out_start_byte, uint32_t *out_end_byte)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    uint32_t total_len;
    LNV_UNUSED(sub_id);
    if (n == NULL || st == NULL || out_start_byte == NULL || out_end_byte == NULL || unit > 1u ||
        !lnv_wrt_is_cp_boundary_(st->plain_text, st->plain_len, byte_offset)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    total_len = (uint32_t)st->plain_len;
    if (total_len == 0u) {
        *out_start_byte = 0u;
        *out_end_byte = 0u;
        return LNV_OK;
    }
    if (unit == 0u) {
        LnvRect cr = lnv_w_content_rect_(n, n->layout.bounds);
        LnvTextLayout *layout = lnv_wrt_ensure_layout_(self->ui, n, st, cr.w);
        if (layout != NULL) {
            LnvTextMetrics tm;
            uint32_t li;
            lnv_text_layout_metrics(layout, &tm);
            for (li = 0u; li < tm.line_count; ++li) {
                LnvTextLine tl;
                if (lnv_text_layout_line(layout, li, &tl)) {
                    if ((size_t)byte_offset >= tl.start &&
                        ((size_t)byte_offset < tl.end || li + 1u == tm.line_count)) {
                        *out_start_byte = (uint32_t)tl.start;
                        *out_end_byte = (uint32_t)tl.end;
                        return LNV_OK;
                    }
                }
            }
        }
    }
    {
        uint32_t pos = (byte_offset == total_len) ? (total_len - 1u) : byte_offset;
        uint32_t s = pos;
        uint32_t e = pos;
        while (s > 0u && st->plain_text[s - 1u] != '\n') --s;
        while (e < total_len && st->plain_text[e] != '\n') ++e;
        if (e < total_len && st->plain_text[e] == '\n') ++e;
        *out_start_byte = s;
        *out_end_byte = e;
    }
    return LNV_OK;
}

static LnvResult lnv_wrt_sem_rects_(const LnvWidgetSelf *self, uint32_t sub_id,
                                    uint32_t start_byte, uint32_t end_byte,
                                    LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    LnvRect cr;
    LnvTextLayout *layout;
    uint32_t rc, i;
    LNV_UNUSED(sub_id);
    if (n == NULL || st == NULL || start_byte > end_byte ||
        !lnv_wrt_is_cp_boundary_(st->plain_text, st->plain_len, start_byte) ||
        !lnv_wrt_is_cp_boundary_(st->plain_text, st->plain_len, end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    cr = lnv_w_content_rect_(n, lnv_node_window_bounds(self->ui, self->node));
    if (start_byte == end_byte || cr.w <= 0.0f || cr.h <= 0.0f) {
        *out_total = 0u;
        return LNV_OK;
    }
    layout = lnv_wrt_ensure_layout_(self->ui, n, st, cr.w);
    if (layout == NULL) {
        if (max_rects > 0u && out_rects != NULL) out_rects[0] = cr;
        *out_total = 1u;
        return LNV_OK;
    }
    rc = lnv_text_layout_selection_rects(layout, start_byte, end_byte, out_rects, max_rects);
    for (i = 0u; i < rc && i < max_rects && out_rects != NULL; ++i) {
        out_rects[i].x += cr.x;
        out_rects[i].y += cr.y;
    }
    *out_total = rc;
    return LNV_OK;
}

static LnvResult lnv_wrt_sem_hit_test_(const LnvWidgetSelf *self, uint32_t sub_id,
                                       LnvVec2 point_dip, uint32_t *out_byte_offset)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    LnvRect cr;
    LNV_UNUSED(sub_id);
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
    cr = lnv_w_content_rect_(n, wb);
    if (point_dip.x < cr.x || point_dip.x > cr.x + cr.w ||
        point_dip.y < cr.y || point_dip.y > cr.y + cr.h) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_byte_offset = lnv_wrt_pos_at_point_(self->ui, n, st,
                                             lnv_vec2(point_dip.x - wb.x, point_dip.y - wb.y));
    return LNV_OK;
}

/* ==== Public C API (ui_pro.h) ================================================================ */

LnvResult lnv_rich_text_set_spans(LnvUi *ui, LnvNode node, const LnvRichTextSpan *spans, uint32_t count)
{
    LnvUiRichTextState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvWrtSpan_ *new_spans = NULL;
    char *new_plain = NULL;
    size_t new_plain_cap = 0u, total_bytes = 0u;
    uint32_t i, link_seq = 0u;
    LnvResult r;

    if (spans == NULL && count > 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_RICH_TEXT_MAX_SPANS) return LNV_ERR_LIMIT_EXCEEDED;
    r = lnv_wrt_resolve_mutable_(ui, node, "lnv_rich_text_set_spans", &st, &n);
    if (r != LNV_OK) return r;

    for (i = 0u; i < count; ++i) {
        if (spans[i].text_utf8 == NULL && spans[i].text_len > 0u) return LNV_ERR_INVALID_ARGUMENT;
        if (spans[i].text_len > LNV_RICH_TEXT_MAX_BYTES ||
            total_bytes > LNV_RICH_TEXT_MAX_BYTES - spans[i].text_len) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (spans[i].text_len > 0u && !lnv_utf8_validate(spans[i].text_utf8, spans[i].text_len, NULL)) {
            return LNV_ERR_INVALID_DATA;
        }
        total_bytes += spans[i].text_len;
    }

    new_plain_cap = total_bytes + 1u;
    new_plain = (char *)lnv_alloc(ui->alloc, new_plain_cap, 1u);
    if (new_plain == NULL) return LNV_ERR_OUT_OF_MEMORY;

    if (count > 0u) {
        size_t off = 0u;
        new_spans = (LnvWrtSpan_ *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvWrtSpan_), LNV_ALIGNOF(LnvWrtSpan_));
        if (new_spans == NULL) {
            lnv_free(ui->alloc, new_plain, new_plain_cap, 1u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(new_spans, 0, (size_t)count * sizeof(LnvWrtSpan_));
        for (i = 0u; i < count; ++i) {
            float fs = spans[i].font_scale;
            if (isnan(fs) || fs <= 0.0f) fs = 1.0f;
            if (fs < 0.1f) fs = 0.1f;
            if (fs > 16.0f) fs = 16.0f;

            new_spans[i].text = (char *)lnv_alloc(ui->alloc, (size_t)spans[i].text_len + 1u, 1u);
            if (new_spans[i].text == NULL) {
                lnv_wrt_free_spans_(ui->alloc, new_spans, count);
                lnv_free(ui->alloc, new_plain, new_plain_cap, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (spans[i].text_len > 0u) {
                memcpy(new_spans[i].text, spans[i].text_utf8, spans[i].text_len);
                memcpy(new_plain + off, spans[i].text_utf8, spans[i].text_len);
            }
            new_spans[i].text[spans[i].text_len] = '\0';
            new_spans[i].text_len = spans[i].text_len;
            new_spans[i].style = spans[i].style;
            new_spans[i].color = spans[i].color;
            new_spans[i].font_scale = fs;
            new_spans[i].link_id = spans[i].link_id;
            new_spans[i].link_sub_id = (spans[i].link_id != 0u && spans[i].text_len > 0u) ? ++link_seq : 0u;
            new_spans[i].byte_start = (uint32_t)off;
            off += spans[i].text_len;
            new_spans[i].byte_end = (uint32_t)off;
        }
    }
    new_plain[total_bytes] = '\0';

    lnv_wrt_drop_layout_(st);
    lnv_wrt_free_spans_(ui->alloc, st->spans, st->span_count);
    if (st->plain_text != NULL) lnv_free(ui->alloc, st->plain_text, st->plain_cap, 1u);
    st->spans = new_spans;
    st->span_count = count;
    st->link_count = link_seq;
    st->focused_link_idx = (link_seq > 0u) ? 0 : -1;
    st->plain_text = new_plain;
    st->plain_len = total_bytes;
    st->plain_cap = new_plain_cap;
    st->sel_anchor = 0u;
    st->sel_caret = 0u;

    lnv_wrt_sync_focusability_(ui, node);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_rich_text_set_link_callback(LnvUi *ui, LnvNode node, LnvRichTextLinkFn fn, void *user)
{
    LnvUiRichTextState_ *st = NULL;
    LnvResult r = lnv_wrt_resolve_mutable_(ui, node, "lnv_rich_text_set_link_callback", &st, NULL);
    if (r != LNV_OK) return r;
    st->link_fn = fn;
    st->link_user = user;
    return LNV_OK;
}

LnvResult lnv_rich_text_get_plain_text(const LnvUi *ui, LnvNode node,
                                       char *out_buf, size_t buf_cap, size_t *out_len)
{
    LnvUiRichTextState_ *st = NULL;
    size_t copy_len;
    bool truncated = false;
    LnvResult r;
    if (out_len != NULL) *out_len = 0u;
    if (out_buf == NULL && buf_cap > 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (out_len == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wrt_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (out_buf == NULL || buf_cap == 0u) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    copy_len = st->plain_len;
    if (copy_len > buf_cap - 1u) {
        copy_len = buf_cap - 1u;
        if (st->plain_text != NULL) {
            while (copy_len > 0u && (((unsigned char)st->plain_text[copy_len]) & 0xC0u) == 0x80u) {
                copy_len--;
            }
        }
        truncated = true;
    }
    if (copy_len > 0u && st->plain_text != NULL) {
        memcpy(out_buf, st->plain_text, copy_len);
    }
    out_buf[copy_len] = '\0';
    *out_len = copy_len;
    return truncated ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
}

/* ==== Registration =========================================================================== */

static void lnv_wrt_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiRichTextState_ *st = (LnvUiRichTextState_ *)self->state;
    if (st == NULL || st->internal_prop_write) return;
    if (prop == LNV_PROP_SELECTABLE) {
        lnv_wrt_sync_focusability_(self->ui, self->node);
    } else if (prop == LNV_PROP_TAB_INDEX) {
        st->forced_neg_tab_index = false;
    }
}

static const LnvWidgetCallbacks lnv_cb_rich_text_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wrt_init_, lnv_wrt_fini_, lnv_wrt_measure_, NULL, lnv_wrt_draw_,
    lnv_wrt_event_, lnv_wrt_semantics_, lnv_wrt_prop_changed_, NULL,
    lnv_wrt_sem_virtual_children_, lnv_wrt_sem_info_, lnv_wrt_sem_action_,
    lnv_wrt_sem_focused_sub_, lnv_wrt_sem_hit_test_sub_,
    lnv_wrt_sem_unit_range_, lnv_wrt_sem_rects_, lnv_wrt_sem_hit_test_, NULL, NULL, NULL, NULL, NULL, NULL,
};

static LnvSystemCursor lnv_wrt_cursor_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiRichTextState_ *st = (const LnvUiRichTextState_ *)n->widget_state;
    if (st->over_link && st->link_count > 0u && !st->dragging) return LNV_CURSOR_POINTER;
    return lnv_wrt_selectable_(ui, n) ? LNV_CURSOR_TEXT : LNV_CURSOR_DEFAULT;
}

static const LnvUiClassHooks_ lnv_hooks_rich_text_ = {false, NULL, NULL, lnv_wrt_cursor_, NULL, NULL, NULL, NULL, NULL,
                                                      NULL, NULL, NULL, NULL, NULL};

LnvResult lnv_ui_register_widget_rich_text(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_rich_text_, &lnv_cb_rich_text_,
                                                    sizeof(LnvUiRichTextState_),
                                                    LNV_ALIGNOF(LnvUiRichTextState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_RICH_TEXT, &lnv_hooks_rich_text_);
    return r;
}
