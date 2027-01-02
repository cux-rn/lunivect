/*
 * Lunivect UI Pro - TextArea widget (multi-line UTF-8 editor, gap buffer + line index,
 * wrap-aware lazy height table for 1M lines with anchor-stable scrolling, shared editing core,
 * CRLF/grapheme/word navigation, visual-line Up/Down with preferred X, clipboard, undo/redo,
 * inline IME composition, right-click context menu, lazy 16 MiB LNV_PROP_TEXT materialization,
 * and rich-text semantic queries; T5-UI-05, RFC-0023 §2.1 & §11).
 * SPDX-License-Identifier: MIT
 */
#include "widget_text_edit_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_WTA_MAX_UNDO_STEPS 1024u
#define LNV_WTA_MAX_UNDO_BYTES (16u << 20)
#define LNV_WTA_VIS_CACHE_CAP 64u
#define LNV_WTA_HEIGHT_CACHE_MAX 4096u
#define LNV_WTA_INIT_GAP_CAP 64u
#define LNV_WTA_GAP_GROW_PAD 4096u
#define LNV_WTA_INIT_LINE_CAP 16u
#define LNV_WTA_MAX_WRAP_SEGS 65536u

typedef struct LnvWtaUndoEntry_ {
    size_t pos;
    char *old_text;
    size_t old_len;
    char *new_text;
    size_t new_len;
    uint32_t before_caret;
    uint32_t before_anchor;
    uint32_t after_caret;
    uint32_t after_anchor;
    int64_t time_ns;
    LnvTeEditKind_ kind;
    bool group_cont;             /* true: continues previous undo entry as one atomic undo/redo step (KI-2164) */
} LnvWtaUndoEntry_;

typedef struct LnvWtaHeightEntry_ {
    uint32_t line_idx;
    float measured_h;
} LnvWtaHeightEntry_;

typedef struct LnvWtaVisLine_ {
    uint32_t line_idx;
    LnvTextLayout *layout;
    float measured_h;
    float wrap_width;
    float font_size;
    int16_t font_weight;
    uint8_t font_style;
    uint8_t direction;
    uint8_t wrap;
    float line_height_mult;
    uint32_t tab_size;
    uint32_t fonts_version;
    uint32_t family_str_id;
    uint32_t lang_str_id;
    uint32_t text_key;
    uint32_t doc_ver;
    uint32_t pre_off;
    uint32_t pre_len;
    uint32_t last_use;
    bool valid;
} LnvWtaVisLine_;

typedef struct LnvUiTextAreaState_ {
    char *buf;
    size_t len;
    size_t cap;
    size_t gap_start;
    size_t gap_end;

    uint32_t *line_starts; /* logical line_starts[0] == 0, count == line_count */
    float *line_widths;    /* lazy parallel gap array of measured unwrapped line widths (KI-320) */
    uint32_t line_count;
    uint32_t line_cap;
    uint32_t line_gap_start;
    uint32_t line_gap_end;
    int64_t line_tail_bias;

    uint32_t caret;
    uint32_t anchor;
    LnvTextAffinity affinity;
    double scroll_y;
    float scroll_x;
    float widest;                   /* of the lines that have been laid out without wrapping */
    uint32_t widest_line;           /* logical index of a line achieving widest */
    bool widest_dirty;              /* widest_line was edited or deleted; rescan line_widths at most once */
    float bar_space[2];             /* what the scrollbars take from the height and the width: 0 for overlay bars */
    float preferred_x;
    bool has_preferred_x;
    bool caret_visible;

    /* Shared IME preedit and right-click context menu. */
    LnvTePreedit_ preedit;
    LnvTeContextMenu_ ctx_menu;

    LnvWtaUndoEntry_ *undo;
    uint32_t undo_cap;
    uint32_t undo_count;
    uint32_t undo_pos;
    size_t undo_bytes;
    size_t undo_byte_limit;
    bool undo_break;

    /* Single lazy contiguous snapshot up to LNV_UI_MAX_STRING_BYTES (16 MiB) shared by
     * LNV_PROP_TEXT read (33#19) and semantics().value_text (zero copy per keystroke). */
    char *snapshot;
    size_t snapshot_cap;
    bool snapshot_dirty;
    bool prop_text_stale;
    bool prop_sync_over_limit_warned;

    /* Sparse sorted measured line-height overrides (for 1M lines without O(N) layout). */
    LnvWtaHeightEntry_ *heights;
    uint32_t height_count;
    uint32_t height_cap;
    float h_wrap_width;
    float h_est_lh;
    float h_font_size;
    float h_line_height_mult;
    uint32_t h_tab_size;
    uint32_t h_fonts_version;
    uint8_t h_wrap;
    uint8_t h_direction;
    uint32_t h_family_str_id;
    uint32_t h_lang_str_id;
    uint32_t h_text_key;
    bool h_valid;

    LnvWtaVisLine_ vis_cache[LNV_WTA_VIS_CACHE_CAP];
    uint32_t vis_tick;
    uint32_t shape_count_for_test;
    uint32_t sem_rect_iters_for_test;
    uint32_t doc_ver;
    LnvUiTextCache_ placeholder_cache;

    bool dragging;
    uint64_t drag_pointer_id;
    bool drag_finger;            /* dragging: it is one, not the mouse or a pen */
    LnvVec2 drag_last_pt;
    bool drag_scroll_armed;
    LnvTeDragUnit_ drag_unit;
    uint32_t drag_base_lo;
    uint32_t drag_base_hi;
    size_t cp_count;
    bool cp_count_valid;
    bool internal_text_write;
    uint64_t ime_revision;
    uint32_t ime_mirror_origin;
    uint32_t ime_mirror_len;
    LnvTeImePart_ ime_part;
    LnvTeLate_ ime_late;
    bool in_ime_replace;
} LnvUiTextAreaState_;

/* ==== Gap Buffer & Line Index Helpers ======================================================== */

static inline char lnv_wta_byte_at_(const LnvUiTextAreaState_ *st, size_t off)
{
    return (off < st->gap_start) ? st->buf[off] : st->buf[off + (st->gap_end - st->gap_start)];
}

static void lnv_wta_copy_range_(const LnvUiTextAreaState_ *st, size_t start, size_t count, char *dst)
{
    if (count == 0u || st->buf == NULL) return;
    if (start + count <= st->gap_start) {
        memcpy(dst, st->buf + start, count);
    } else if (start >= st->gap_start) {
        memcpy(dst, st->buf + start + (st->gap_end - st->gap_start), count);
    } else {
        size_t part1 = st->gap_start - start;
        memcpy(dst, st->buf + start, part1);
        memcpy(dst + part1, st->buf + st->gap_end, count - part1);
    }
}

static void lnv_wta_move_gap_(LnvUiTextAreaState_ *st, size_t pos)
{
    if (pos < st->gap_start) {
        size_t move = st->gap_start - pos;
        memmove(st->buf + st->gap_end - move, st->buf + pos, move);
        st->gap_start -= move;
        st->gap_end -= move;
    } else if (pos > st->gap_start) {
        size_t move = pos - st->gap_start;
        memmove(st->buf + st->gap_start, st->buf + st->gap_end, move);
        st->gap_start += move;
        st->gap_end += move;
    }
}

static LnvResult lnv_wta_ensure_gap_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st, size_t needed)
{
    size_t gap_len = st->gap_end - st->gap_start;
    size_t new_cap, suffix_len;
    char *new_buf;
    if (gap_len >= needed) return LNV_OK;
    new_cap = st->cap > 0u ? st->cap * 2u : LNV_WTA_INIT_GAP_CAP;
    if (new_cap < st->len + needed + LNV_WTA_GAP_GROW_PAD) {
        new_cap = st->len + needed + LNV_WTA_GAP_GROW_PAD;
    }
    if (new_cap > LNV_TEXT_AREA_MAX_BYTES + LNV_WTA_GAP_GROW_PAD) {
        new_cap = LNV_TEXT_AREA_MAX_BYTES + LNV_WTA_GAP_GROW_PAD;
    }
    if (new_cap < st->len + needed) new_cap = st->len + needed;
    new_buf = (char *)lnv_alloc(alloc, new_cap, 1u);
    if (new_buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (st->gap_start > 0u) memcpy(new_buf, st->buf, st->gap_start);
    suffix_len = st->cap - st->gap_end;
    if (suffix_len > 0u) memcpy(new_buf + (new_cap - suffix_len), st->buf + st->gap_end, suffix_len);
    if (st->buf != NULL) lnv_free(alloc, st->buf, st->cap, 1u);
    st->buf = new_buf;
    st->cap = new_cap;
    st->gap_end = new_cap - suffix_len;
    return LNV_OK;
}

static bool lnv_wta_is_cp_boundary_(const LnvUiTextAreaState_ *st, size_t off)
{
    if (off > st->len) return false;
    if (off == 0u || off == st->len) return true;
    return (((uint8_t)lnv_wta_byte_at_(st, off)) & 0xC0u) != 0x80u;
}

static size_t lnv_wta_clamp_cp_boundary_(const LnvUiTextAreaState_ *st, size_t off)
{
    if (off >= st->len) return st->len;
    while (off > 0u && (((uint8_t)lnv_wta_byte_at_(st, off)) & 0xC0u) == 0x80u) --off;
    return off;
}

static uint32_t lnv_wta_count_cps_range_(const LnvUiTextAreaState_ *st, size_t start, size_t count)
{
    uint32_t cps = 0u;
    size_t i;
    for (i = 0u; i < count; ++i) {
        if ((((uint8_t)lnv_wta_byte_at_(st, start + i)) & 0xC0u) != 0x80u) ++cps;
    }
    return cps;
}

static uint32_t lnv_wta_remaining_cps_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                       uint32_t rep_start, uint32_t rep_end, bool *out_full)
{
    int32_t max_len = lnv_te_prop_int_(ui, n, LNV_PROP_MAX_LENGTH, 0);
    *out_full = false;
    if (max_len <= 0) return 0u;
    if (!st->cp_count_valid) {
        st->cp_count = (size_t)lnv_wta_count_cps_range_(st, 0u, st->len);
        st->cp_count_valid = true;
    }
    {
        size_t cur_cps = st->cp_count;
        size_t rep_cps = (size_t)lnv_wta_count_cps_range_(st, rep_start, rep_end - rep_start);
        size_t kept = cur_cps >= rep_cps ? (cur_cps - rep_cps) : 0u;
        if ((size_t)(uint32_t)max_len <= kept) {
            *out_full = true;
            return 0u;
        }
        return (uint32_t)((size_t)(uint32_t)max_len - kept);
    }
}

/* Move backward/forward by one CRLF-atomic grapheme cluster or word using a bounded window so
 * grapheme/ZWJ/combining marks work identically to TextField even on 64 MiB documents. */
static size_t lnv_wta_step_grapheme_(const LnvUiTextAreaState_ *st, size_t off, bool forward, bool word)
{
    char win[512];
    size_t wstart, wend, wlen, rel, next_rel;
    if (!forward && off == 0u) return 0u;
    if (forward && off >= st->len) return st->len;
    if (word) {
        wstart = off > 256u ? off - 256u : 0u;
        wend = (st->len - off > 256u) ? off + 256u : st->len;
    } else {
        wstart = off > 128u ? off - 128u : 0u;
        wend = (st->len - off > 128u) ? off + 128u : st->len;
    }
    wstart = lnv_wta_clamp_cp_boundary_(st, wstart);
    wend = lnv_wta_clamp_cp_boundary_(st, wend);
    wlen = wend - wstart;
    if (wlen > sizeof(win)) {
        wlen = sizeof(win);
        wend = lnv_wta_clamp_cp_boundary_(st, wstart + wlen);
        wlen = wend - wstart;
    }
    lnv_wta_copy_range_(st, wstart, wlen, win);
    rel = off - wstart;
    if (word) {
        next_rel = forward ? lnv_te_next_word_(win, wlen, rel) : lnv_te_prev_word_(win, wlen, rel);
    } else {
        next_rel = forward ? lnv_te_next_grapheme_crlf_(win, wlen, rel)
                           : lnv_te_prev_grapheme_crlf_(win, wlen, rel);
    }
    return wstart + next_rel;
}

static uint32_t lnv_wta_line_start_at_(const LnvUiTextAreaState_ *st, uint32_t idx)
{
    if (idx < st->line_gap_start) return st->line_starts[idx];
    return (uint32_t)((int64_t)st->line_starts[idx + (st->line_gap_end - st->line_gap_start)] - st->line_tail_bias);
}

static void lnv_wta_normalize_line_tail_(LnvUiTextAreaState_ *st)
{
    uint32_t p;
    if (st->line_tail_bias == 0) return;
    for (p = st->line_gap_end; p < st->line_cap; ++p) {
        st->line_starts[p] = (uint32_t)((int64_t)st->line_starts[p] - st->line_tail_bias);
    }
    st->line_tail_bias = 0;
}

static void lnv_wta_move_line_gap_(LnvUiTextAreaState_ *st, uint32_t idx)
{
    if (idx < st->line_gap_start) {
        uint32_t move = st->line_gap_start - idx;
        if (st->line_tail_bias < -(1LL << 28) || st->line_tail_bias > (1LL << 28)) {
            lnv_wta_normalize_line_tail_(st);
        }
        while (move > 0u) {
            --st->line_gap_start;
            --st->line_gap_end;
            st->line_starts[st->line_gap_end] =
                (uint32_t)((int64_t)st->line_starts[st->line_gap_start] + st->line_tail_bias);
            if (st->line_widths != NULL) st->line_widths[st->line_gap_end] = st->line_widths[st->line_gap_start];
            --move;
        }
    } else if (idx > st->line_gap_start) {
        uint32_t move = idx - st->line_gap_start;
        while (move > 0u) {
            st->line_starts[st->line_gap_start] =
                (uint32_t)((int64_t)st->line_starts[st->line_gap_end] - st->line_tail_bias);
            if (st->line_widths != NULL) st->line_widths[st->line_gap_start] = st->line_widths[st->line_gap_end];
            ++st->line_gap_start;
            ++st->line_gap_end;
            --move;
        }
    }
}

static LnvResult lnv_wta_ensure_line_gap_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st, uint32_t needed)
{
    uint32_t gap_len = st->line_gap_end - st->line_gap_start;
    uint32_t new_cap, tail_count;
    uint32_t *new_starts;
    if (gap_len >= needed) return LNV_OK;
    new_cap = st->line_cap > 0u ? st->line_cap * 2u : LNV_WTA_INIT_LINE_CAP;
    while (new_cap < st->line_count + needed) {
        if (new_cap > (LNV_TEXT_AREA_MAX_LINES + 64u) / 2u) {
            new_cap = LNV_TEXT_AREA_MAX_LINES + 64u;
            break;
        }
        new_cap *= 2u;
    }
    if (new_cap < st->line_count + needed) new_cap = st->line_count + needed;
    new_starts = (uint32_t *)lnv_alloc(alloc, (size_t)new_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (new_starts == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (st->line_gap_start > 0u) {
        memcpy(new_starts, st->line_starts, (size_t)st->line_gap_start * sizeof(uint32_t));
    }
    tail_count = st->line_cap - st->line_gap_end;
    if (tail_count > 0u) {
        memcpy(new_starts + (new_cap - tail_count), st->line_starts + st->line_gap_end,
               (size_t)tail_count * sizeof(uint32_t));
    }
    if (st->line_widths != NULL) {
        float *new_widths = (float *)lnv_alloc(alloc, (size_t)new_cap * sizeof(float), LNV_ALIGNOF(float));
        if (new_widths != NULL) {
            if (st->line_gap_start > 0u) {
                memcpy(new_widths, st->line_widths, (size_t)st->line_gap_start * sizeof(float));
            }
            if (tail_count > 0u) {
                memcpy(new_widths + (new_cap - tail_count), st->line_widths + st->line_gap_end,
                       (size_t)tail_count * sizeof(float));
            }
            lnv_free(alloc, st->line_widths, (size_t)st->line_cap * sizeof(float), LNV_ALIGNOF(float));
            st->line_widths = new_widths;
        } else {
            /* Drop the optional width cache on OOM rather than failing the text edit. */
            lnv_free(alloc, st->line_widths, (size_t)st->line_cap * sizeof(float), LNV_ALIGNOF(float));
            st->line_widths = NULL;
            st->widest_dirty = false;
        }
    }
    if (st->line_starts != NULL) {
        lnv_free(alloc, st->line_starts, (size_t)st->line_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    st->line_starts = new_starts;
    st->line_cap = new_cap;
    st->line_gap_end = new_cap - tail_count;
    return LNV_OK;
}

static uint32_t lnv_wta_line_for_offset_(const LnvUiTextAreaState_ *st, uint32_t off)
{
    uint32_t lo = 0u;
    uint32_t hi = st->line_count;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (lnv_wta_line_start_at_(st, mid) <= off) lo = mid;
        else hi = mid;
    }
    return lo;
}

static void lnv_wta_line_bounds_(const LnvUiTextAreaState_ *st, uint32_t line_idx,
                                 uint32_t *out_start, uint32_t *out_end_excl_nl)
{
    uint32_t s = lnv_wta_line_start_at_(st, line_idx);
    uint32_t e = (line_idx + 1u < st->line_count) ? lnv_wta_line_start_at_(st, line_idx + 1u) : (uint32_t)st->len;
    if (e > s && lnv_wta_byte_at_(st, e - 1u) == '\n') --e;
    if (e > s && lnv_wta_byte_at_(st, e - 1u) == '\r') --e;
    *out_start = s;
    *out_end_excl_nl = e;
}

static uint32_t lnv_wta_line_end_incl_nl_(const LnvUiTextAreaState_ *st, uint32_t line_idx)
{
    return (line_idx + 1u < st->line_count) ? lnv_wta_line_start_at_(st, line_idx + 1u) : (uint32_t)st->len;
}

/* ==== Safe Geometry & Sparse Height Table (1M lines, zero jumping) =========================== */

static float lnv_wta_line_height_mult_(const LnvUi *ui, const LnvUiNode_ *n)
{
    float mult = lnv_te_prop_float_(ui, n, LNV_PROP_LINE_HEIGHT, 0.0f);
    if (!isfinite(mult) || mult <= 0.0f || mult > 10.0f) mult = 1.35f;
    return mult;
}

static float lnv_wta_line_height_px_(const LnvUi *ui, const LnvUiNode_ *n)
{
    float fs = (n != NULL && isfinite(n->inherit_cache.font_size) && n->inherit_cache.font_size > 0.0f)
                   ? n->inherit_cache.font_size
                   : 14.0f;
    float mult = lnv_wta_line_height_mult_(ui, n);
    float lh = fs * mult;
    return (isfinite(lh) && lh >= 1.0f) ? lh : 18.9f;
}

static uint32_t lnv_wta_tab_size_(const LnvUi *ui, const LnvUiNode_ *n)
{
    int32_t ts = lnv_te_prop_int_(ui, n, LNV_PROP_TAB_SIZE, 4);
    if (ts < 1) ts = 4;
    if (ts > 16) ts = 16;
    return (uint32_t)ts;
}

static LnvCornerRadii lnv_wta_radii_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvCornerRadii r = lnv_w_node_radii_(ui, n);
    if (r.top_left == 0.0f && r.top_right == 0.0f && r.bottom_right == 0.0f && r.bottom_left == 0.0f) {
        r = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
    }
    return r;
}

static LnvRect lnv_wta_padded_rect_(const LnvUiNode_ *n, LnvRect bounds)
{
    LnvRect cr = lnv_w_content_rect_(n, bounds);
    if (n->layout_cache.inset.left == 0.0f && n->layout_cache.inset.right == 0.0f && cr.w > 16.0f) {
        cr.x += 8.0f;
        cr.w -= 16.0f;
    }
    if (n->layout_cache.inset.top == 0.0f && n->layout_cache.inset.bottom == 0.0f && cr.h > 12.0f) {
        cr.y += 6.0f;
        cr.h -= 12.0f;
    }
    return cr;
}

/* Where text can be seen: without the bars that have room of their own at the edge. One that contentInsets push further in
 * has text on both of its sides. */
static LnvRect lnv_wta_view_rect_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect bounds)
{
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)n->widget_state;
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    LnvRect cr = lnv_wta_padded_rect_(n, bounds);
    if (ins.bottom <= 0.0f) cr.h = fmaxf(0.0f, cr.h - st->bar_space[0]);
    if (ins.right <= 0.0f) cr.w = fmaxf(0.0f, cr.w - st->bar_space[1]);
    return cr;
}

/* Where the text begins while nothing is scrolled, and what it is as wide as: beside the insets and the bars. */
static LnvRect lnv_wta_text_rect_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect bounds)
{
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)n->widget_state;
    LnvRect cr = lnv_uiscroll_inside_(lnv_wta_padded_rect_(n, bounds), lnv_uiscroll_insets_(ui, n));
    cr.h = fmaxf(0.0f, cr.h - st->bar_space[0]);
    cr.w = fmaxf(0.0f, cr.w - st->bar_space[1]);
    return cr;
}

static void lnv_wta_invalidate_vis_cache_(LnvUiTextAreaState_ *st)
{
    uint32_t i;
    for (i = 0u; i < LNV_WTA_VIS_CACHE_CAP; ++i) {
        if (st->vis_cache[i].layout != NULL) {
            lnv_text_layout_destroy(st->vis_cache[i].layout);
            st->vis_cache[i].layout = NULL;
        }
        st->vis_cache[i].valid = false;
    }
}

static void lnv_wta_widths_clear_(LnvUiTextAreaState_ *st)
{
    if (st->line_widths != NULL) {
        if (st->line_gap_start > 0u) {
            memset(st->line_widths, 0, (size_t)st->line_gap_start * sizeof(float));
        }
        if (st->line_gap_end < st->line_cap) {
            memset(st->line_widths + st->line_gap_end, 0,
                   (size_t)(st->line_cap - st->line_gap_end) * sizeof(float));
        }
    }
    st->widest = 0.0f;
    st->widest_line = 0u;
    st->widest_dirty = false;
}

static void lnv_wta_width_record_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st,
                                  uint32_t line_idx, float width)
{
    uint32_t slot;
    float old_w;
    if (line_idx >= st->line_count || !isfinite(width) || width < 0.0f) return;
    if (st->line_widths == NULL) {
        if (width <= 0.0f) return;
        st->line_widths = (float *)lnv_alloc(alloc, (size_t)st->line_cap * sizeof(float), LNV_ALIGNOF(float));
        if (st->line_widths == NULL) {
            if (width > st->widest) {
                st->widest = width;
                st->widest_line = line_idx;
                st->widest_dirty = false;
            }
            return;
        }
        memset(st->line_widths, 0, (size_t)st->line_cap * sizeof(float));
    }
    slot = (line_idx < st->line_gap_start) ? line_idx : (line_idx + (st->line_gap_end - st->line_gap_start));
    old_w = st->line_widths[slot];
    st->line_widths[slot] = width;
    if (width >= st->widest) {
        if (width > st->widest || line_idx == st->widest_line) {
            st->widest = width;
            st->widest_line = line_idx;
            st->widest_dirty = false;
        }
    } else if (line_idx == st->widest_line || (old_w >= st->widest - 0.01f && st->widest > 0.0f)) {
        st->widest_dirty = true;
    }
}

static void lnv_wta_recompute_widest_(LnvUiTextAreaState_ *st)
{
    float best_w = 0.0f;
    uint32_t best_li = 0u;
    uint32_t i, p;
    if (!st->widest_dirty) return;
    st->widest_dirty = false;
    if (st->line_widths == NULL) return;
    for (i = 0u; i < st->line_gap_start; ++i) {
        if (st->line_widths[i] > best_w) {
            best_w = st->line_widths[i];
            best_li = i;
        }
    }
    for (p = st->line_gap_end; p < st->line_cap; ++p) {
        if (st->line_widths[p] > best_w) {
            best_w = st->line_widths[p];
            best_li = st->line_gap_start + (p - st->line_gap_end);
        }
    }
    st->widest = best_w;
    st->widest_line = best_li;
}

static void lnv_wta_heights_clear_(LnvUiTextAreaState_ *st)
{
    st->height_count = 0u;
    st->h_valid = false;
    lnv_wta_widths_clear_(st);
}

static void lnv_wta_heights_drop_from_(LnvUiTextAreaState_ *st, uint32_t min_line, bool exact_only)
{
    uint32_t i = 0u;
    if (exact_only) {
        for (i = 0u; i < st->height_count; ++i) {
            if (st->heights[i].line_idx == min_line) {
                if (i + 1u < st->height_count) {
                    memmove(&st->heights[i], &st->heights[i + 1u],
                            (size_t)(st->height_count - i - 1u) * sizeof(LnvWtaHeightEntry_));
                }
                st->height_count--;
                break;
            }
            if (st->heights[i].line_idx > min_line) break;
        }
    } else {
        while (st->height_count > 0u && st->heights[st->height_count - 1u].line_idx >= min_line) {
            st->height_count--;
        }
    }
}

static bool lnv_wta_heights_sync_key_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                      float wrap_w, float est_lh, uint8_t wrap, uint32_t tab_size)
{
    float fs = (isfinite(n->inherit_cache.font_size) && n->inherit_cache.font_size > 0.0f)
                   ? n->inherit_cache.font_size
                   : 14.0f;
    float mult = lnv_wta_line_height_mult_(ui, n);
    float nw = wrap != 0u ? wrap_w : 0.0f;
    bool same = st->h_valid &&
                st->h_wrap == wrap &&
                st->h_direction == n->layout_cache.direction &&
                st->h_fonts_version == ui->fonts_version &&
                st->h_family_str_id == n->inherit_cache.font_family_str &&
                st->h_lang_str_id == n->inherit_cache.lang_str &&
                st->h_text_key == lnv_uitext_key_(ui, n) && /* LOST counts as the same: the heights are only a guess then */
                st->h_tab_size == tab_size &&
                fabsf(st->h_font_size - fs) < 0.01f &&
                fabsf(st->h_line_height_mult - mult) < 0.001f &&
                fabsf(st->h_est_lh - est_lh) < 0.01f &&
                (wrap == 0u || fabsf(st->h_wrap_width - nw) < 0.5f);
    if (!same) {
        st->height_count = 0u;
        lnv_wta_widths_clear_(st);
        st->h_wrap_width = nw;
        st->h_est_lh = est_lh;
        st->h_font_size = fs;
        st->h_line_height_mult = mult;
        st->h_tab_size = tab_size;
        st->h_fonts_version = ui->fonts_version;
        st->h_wrap = wrap;
        st->h_direction = n->layout_cache.direction;
        st->h_family_str_id = n->inherit_cache.font_family_str;
        st->h_lang_str_id = n->inherit_cache.lang_str;
        st->h_text_key = lnv_uitext_key_(ui, n);
        st->h_valid = true;
    }
    return !same;
}

static float lnv_wta_height_lookup_(const LnvUiTextAreaState_ *st, uint32_t line_idx, float est_lh)
{
    uint32_t lo = 0u, hi = st->height_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (st->heights[mid].line_idx < line_idx) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < st->height_count && st->heights[lo].line_idx == line_idx) {
        return st->heights[lo].measured_h;
    }
    return est_lh;
}

static double lnv_wta_line_y_(const LnvUiTextAreaState_ *st, float est_lh, uint32_t line_idx)
{
    double y = (double)line_idx * (double)est_lh;
    uint32_t i;
    for (i = 0u; i < st->height_count; ++i) {
        if (st->heights[i].line_idx >= line_idx) break;
        y += (double)st->heights[i].measured_h - (double)est_lh;
    }
    return y >= 0.0 ? y : 0.0;
}

static double lnv_wta_total_height_(const LnvUiTextAreaState_ *st, float est_lh)
{
    double h = (double)st->line_count * (double)est_lh;
    uint32_t i;
    for (i = 0u; i < st->height_count; ++i) {
        if (st->heights[i].line_idx >= st->line_count) break;
        h += (double)st->heights[i].measured_h - (double)est_lh;
    }
    return h >= (double)est_lh ? h : (double)est_lh;
}

static uint32_t lnv_wta_line_at_y_(const LnvUiTextAreaState_ *st, float est_lh, double y, double *out_line_top)
{
    uint32_t prev_line = 0u;
    double prev_y = 0.0;
    double safe_est = (isfinite(est_lh) && est_lh >= 1.0f) ? (double)est_lh : 18.9;
    uint32_t i;

    if (!isfinite(y) || y <= 0.0 || st->line_count <= 1u) {
        if (out_line_top != NULL) *out_line_top = 0.0;
        return 0u;
    }

    for (i = 0u; i < st->height_count; ++i) {
        uint32_t e_line = st->heights[i].line_idx;
        double gap_lines, gap_h, eh;
        if (e_line >= st->line_count) break;
        gap_lines = (double)(e_line - prev_line);
        gap_h = gap_lines * safe_est;
        if (y < prev_y + gap_h) {
            double idx_d = floor((y - prev_y) / safe_est);
            uint32_t off = (idx_d <= 0.0) ? 0u : (uint32_t)idx_d;
            uint32_t li = prev_line + off;
            if (li >= e_line) li = e_line > 0u ? e_line - 1u : 0u;
            if (out_line_top != NULL) *out_line_top = prev_y + (double)(li - prev_line) * safe_est;
            return li;
        }
        prev_y += gap_h;
        eh = (double)st->heights[i].measured_h;
        if (y < prev_y + eh) {
            if (out_line_top != NULL) *out_line_top = prev_y;
            return e_line;
        }
        prev_y += eh;
        prev_line = e_line + 1u;
    }

    {
        uint32_t rem = st->line_count > prev_line ? (st->line_count - prev_line) : 0u;
        double idx_d = floor((y - prev_y) / safe_est);
        uint32_t li = 0u;
        if (rem == 0u) {
            li = st->line_count - 1u;
            if (out_line_top != NULL) *out_line_top = lnv_wta_line_y_(st, (float)safe_est, li);
            return li;
        }
        if (!isfinite(idx_d) || idx_d < 0.0) idx_d = 0.0;
        if (idx_d >= (double)rem) idx_d = (double)(rem - 1u);
        li = prev_line + (uint32_t)idx_d;
        if (out_line_top != NULL) *out_line_top = prev_y + (double)(li - prev_line) * safe_est;
        return li;
    }
}

static void lnv_wta_height_record_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st,
                                   uint32_t line_idx, float est_lh, float actual_h, bool anchor_scroll)
{
    float old_h = lnv_wta_height_lookup_(st, line_idx, est_lh);
    uint32_t lo = 0u, hi = st->height_count;
    bool found = false;

    if (!isfinite(actual_h) || actual_h < est_lh) actual_h = est_lh;
    if (fabsf(actual_h - old_h) < 0.01f) return;

    if (anchor_scroll) {
        double old_top = lnv_wta_line_y_(st, est_lh, line_idx);
        if (old_top + (double)old_h <= st->scroll_y + 0.5) {
            double next_sy = st->scroll_y + ((double)actual_h - (double)old_h);
            st->scroll_y = next_sy >= 0.0 ? next_sy : 0.0;
        }
    }

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (st->heights[mid].line_idx < line_idx) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < st->height_count && st->heights[lo].line_idx == line_idx) {
        found = true;
    }

    if (fabsf(actual_h - est_lh) < 0.01f) {
        if (found) {
            if (lo + 1u < st->height_count) {
                memmove(&st->heights[lo], &st->heights[lo + 1u],
                        (size_t)(st->height_count - lo - 1u) * sizeof(LnvWtaHeightEntry_));
            }
            st->height_count--;
        }
        return;
    }

    if (found) {
        st->heights[lo].measured_h = actual_h;
        return;
    }

    if (st->height_count >= st->height_cap) {
        if (st->height_cap >= LNV_WTA_HEIGHT_CACHE_MAX) {
            /* Evict entry farthest from line_idx to keep memory strictly bounded. */
            uint32_t d0 = st->heights[0].line_idx > line_idx ? st->heights[0].line_idx - line_idx
                                                             : line_idx - st->heights[0].line_idx;
            uint32_t dl = st->heights[st->height_count - 1u].line_idx > line_idx
                              ? st->heights[st->height_count - 1u].line_idx - line_idx
                              : line_idx - st->heights[st->height_count - 1u].line_idx;
            uint32_t evict = (d0 >= dl) ? 0u : (st->height_count - 1u);
            if (evict + 1u < st->height_count) {
                memmove(&st->heights[evict], &st->heights[evict + 1u],
                        (size_t)(st->height_count - evict - 1u) * sizeof(LnvWtaHeightEntry_));
            }
            st->height_count--;
            if (evict < lo) lo--;
        } else {
            uint32_t new_cap = st->height_cap > 0u ? st->height_cap * 2u : 32u;
            LnvWtaHeightEntry_ *arr;
            if (new_cap > LNV_WTA_HEIGHT_CACHE_MAX) new_cap = LNV_WTA_HEIGHT_CACHE_MAX;
            arr = (LnvWtaHeightEntry_ *)lnv_realloc(
                alloc, st->heights,
                (size_t)st->height_cap * sizeof(LnvWtaHeightEntry_),
                (size_t)new_cap * sizeof(LnvWtaHeightEntry_),
                LNV_ALIGNOF(LnvWtaHeightEntry_));
            if (arr == NULL) return;
            st->heights = arr;
            st->height_cap = new_cap;
        }
    }

    if (lo < st->height_count) {
        memmove(&st->heights[lo + 1u], &st->heights[lo],
                (size_t)(st->height_count - lo) * sizeof(LnvWtaHeightEntry_));
    }
    st->heights[lo].line_idx = line_idx;
    st->heights[lo].measured_h = actual_h;
    st->height_count++;
}

/* The last line stops at the bottom of the view. */
static double lnv_wta_max_scroll_y_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextAreaState_ *st)
{
    float est_lh = lnv_wta_line_height_px_(ui, n);
    LnvThickness ins = lnv_uiscroll_insets_(ui, n);
    float view_h = lnv_wta_padded_rect_(n, n->layout.bounds).h - st->bar_space[0];
    return lnv_uiscroll_max_(lnv_wta_total_height_(st, est_lh), (double)ins.top + (double)ins.bottom,
                             (double)fmaxf(view_h, est_lh));
}

/* As far as the caret at the end of the longest line would scroll it. Wrapped lines all fit. */
static float lnv_wta_max_scroll_x_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextAreaState_ *st)
{
    LnvThickness ins;
    float view_w;
    if (lnv_te_prop_bool_(ui, n, LNV_PROP_WORD_WRAP)) return 0.0f;
    ins = lnv_uiscroll_insets_(ui, n);
    view_w = lnv_wta_padded_rect_(n, n->layout.bounds).w - st->bar_space[1] - 4.0f;
    return (float)lnv_uiscroll_max_((double)st->widest, (double)ins.left + (double)ins.right, (double)view_w);
}

static void lnv_wta_clamp_scroll_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st)
{
    double max_sy = lnv_wta_max_scroll_y_(ui, n, st);
    float max_sx = lnv_wta_max_scroll_x_(ui, n, st);
    if (!isfinite(st->scroll_y) || st->scroll_y < 0.0) st->scroll_y = 0.0;
    if (st->scroll_y > max_sy) st->scroll_y = max_sy;
    if (!isfinite(st->scroll_x) || st->scroll_x < 0.0f) st->scroll_x = 0.0f;
    if (!st->widest_dirty && st->scroll_x > max_sx) st->scroll_x = max_sx;
}

static bool lnv_wta_scroll_to_(LnvUi *ui, LnvNode node, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                               float next_x, double next_y, bool emit_event)
{
    float prev_x = st->scroll_x;
    double prev_y = st->scroll_y;
    bool changed;
    lnv_uiscroll_moved_(ui, node);
    st->scroll_x = isfinite(next_x) ? next_x : prev_x;
    st->scroll_y = isfinite(next_y) ? next_y : prev_y;
    lnv_wta_clamp_scroll_(ui, n, st);
    changed = (fabs(st->scroll_y - prev_y) > 1e-4) || (fabsf(st->scroll_x - prev_x) > 1e-4f);
    if (changed) {
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        if (emit_event) {
            LnvScrollEventArgs sa;
            sa.offset = lnv_vec2(st->scroll_x, (float)st->scroll_y);
            sa.delta = lnv_vec2(st->scroll_x - prev_x, (float)(st->scroll_y - prev_y));
            (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, &sa);
        }
    }
    return changed;
}

static void lnv_wta_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)n->widget_state;
    double max_y = lnv_wta_max_scroll_y_(ui, n, st);
    double cur_y = fmin(fmax(0.0, st->scroll_y), max_y);
    float max_x;
    lnv_wta_recompute_widest_(st);
    max_x = lnv_wta_max_scroll_x_(ui, n, st);
    io_range->back[1] = cur_y;
    io_range->forward[1] = max_y - cur_y;
    io_range->back[0] = (double)st->scroll_x;
    io_range->forward[0] = (double)fmaxf(0.0f, max_x - st->scroll_x);
}

static void lnv_wta_scroll_by_(LnvUi *ui, LnvNode node, const double *delta)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextAreaState_ *st = n != NULL ? (LnvUiTextAreaState_ *)n->widget_state : NULL;
    if (st == NULL) return;
    (void)lnv_wta_scroll_to_(ui, node, n, st, st->scroll_x + (float)delta[0], st->scroll_y + (double)(float)delta[1], true);
}

/* ==== Unified Line Layout Acquisition (Draw / Hit-Test / Nav / A11y) ========================= */

static bool lnv_wta_preedit_range_on_line_(const LnvUiTextAreaState_ *st, uint32_t ls, uint32_t le,
                                           bool *out_has_pre, uint32_t *out_pre_off, uint32_t *out_sel_hi)
{
    *out_has_pre = false;
    *out_pre_off = 0u;
    *out_sel_hi = 0u;
    if (st->preedit.len == 0u || st->preedit.text == NULL) return false;
    {
        size_t lo, hi;
        lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
        if (lo >= ls && lo <= le) {
            uint32_t clamped_hi = (uint32_t)(hi <= le ? hi : le);
            *out_has_pre = true;
            *out_pre_off = (uint32_t)(lo - ls);
            *out_sel_hi = clamped_hi - ls;
            return true;
        }
    }
    return false;
}

static size_t lnv_wta_vis_to_raw_line_off_(size_t vis_off, uint32_t line_len,
                                           bool has_pre, uint32_t pre_off, uint32_t sel_hi, uint32_t pre_len)
{
    if (!has_pre) return vis_off <= line_len ? vis_off : line_len;
    if (vis_off <= pre_off) return vis_off;
    if (vis_off < (size_t)pre_off + (size_t)pre_len) return pre_off;
    {
        size_t raw = (size_t)sel_hi + (vis_off - ((size_t)pre_off + (size_t)pre_len));
        return raw <= line_len ? raw : line_len;
    }
}

static size_t lnv_wta_raw_to_vis_line_off_(size_t raw_off, bool has_pre, uint32_t pre_off,
                                           uint32_t sel_hi, uint32_t pre_len)
{
    if (!has_pre) return raw_off;
    if (raw_off <= pre_off) return raw_off;
    if (raw_off <= sel_hi) return pre_off;
    return (size_t)pre_off + (size_t)pre_len + (raw_off - (size_t)sel_hi);
}

static const LnvWtaVisLine_ *lnv_wta_acquire_layout_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                                     uint32_t line_idx, float wrap_width, bool anchor_scroll,
                                                     float *out_height)
{
    uint32_t ls = 0u, le = 0u, line_len;
    bool has_pre = false;
    uint32_t pre_off = 0u, sel_hi = 0u, pre_len = 0u;
    uint8_t wrap = lnv_te_prop_bool_(ui, n, LNV_PROP_WORD_WRAP) ? 1u : 0u;
    float fs = isfinite(n->inherit_cache.font_size) && n->inherit_cache.font_size > 0.0f
                   ? n->inherit_cache.font_size
                   : 14.0f;
    float mult = lnv_wta_line_height_mult_(ui, n);
    float est_lh = lnv_wta_line_height_px_(ui, n);
    uint32_t tab_size = lnv_wta_tab_size_(ui, n);
    uint32_t text_key = lnv_uitext_key_(ui, n);
    float norm_w = (wrap != 0u && isfinite(wrap_width) && wrap_width > 0.0f) ? wrap_width : 0.0f;
    uint32_t i, slot = 0u, oldest_tick = UINT32_MAX;

    if (line_idx >= st->line_count) {
        if (out_height != NULL) *out_height = est_lh;
        return NULL;
    }
    lnv_wta_heights_sync_key_(ui, n, st, norm_w, est_lh, wrap, tab_size);
    lnv_wta_line_bounds_(st, line_idx, &ls, &le);
    line_len = le - ls;
    (void)lnv_wta_preedit_range_on_line_(st, ls, le, &has_pre, &pre_off, &sel_hi);
    if (has_pre) pre_len = (uint32_t)st->preedit.len;

    for (i = 0u; i < LNV_WTA_VIS_CACHE_CAP; ++i) {
        LnvWtaVisLine_ *e = &st->vis_cache[i];
        if (e->valid && e->line_idx == line_idx && e->doc_ver == st->doc_ver &&
            e->wrap == wrap && e->direction == n->layout_cache.direction &&
            e->fonts_version == ui->fonts_version &&
            e->family_str_id == n->inherit_cache.font_family_str &&
            e->lang_str_id == n->inherit_cache.lang_str &&
            lnv_uitext_key_hit_(e->text_key, text_key) &&
            e->font_weight == n->inherit_cache.font_weight &&
            e->font_style == n->inherit_cache.font_style &&
            e->tab_size == tab_size &&
            e->pre_off == pre_off && e->pre_len == pre_len &&
            fabsf(e->font_size - fs) < 0.01f &&
            fabsf(e->line_height_mult - mult) < 0.001f &&
            (wrap == 0u || fabsf(e->wrap_width - norm_w) < 0.5f)) {
            e->last_use = ++st->vis_tick;
            if (out_height != NULL) *out_height = e->measured_h;
            return e;
        }
        if (!e->valid) {
            slot = i;
            oldest_tick = 0u;
        } else if (oldest_tick != 0u && e->last_use < oldest_tick) {
            oldest_tick = e->last_use;
            slot = i;
        }
    }

    {
        LnvWtaVisLine_ *dst = &st->vis_cache[slot];
        char stack_buf[512];
        char *heap_buf = NULL;
        const char *text_ptr = "";
        size_t text_len = 0u;
        float actual_h = est_lh;

        if (dst->layout != NULL) {
            lnv_text_layout_destroy(dst->layout);
            dst->layout = NULL;
        }
        dst->valid = false;

        if (has_pre) {
            size_t tail_len = line_len - sel_hi;
            size_t total = 0u;
            if (!lnv_add_overflow_size((size_t)pre_off, (size_t)pre_len, &total) &&
                !lnv_add_overflow_size(total, tail_len, &total)) {
                char *out_b = stack_buf;
                if (total > sizeof(stack_buf)) {
                    heap_buf = (char *)lnv_alloc(ui->alloc, total, 1u);
                    out_b = heap_buf;
                }
                if (out_b != NULL) {
                    if (pre_off > 0u) lnv_wta_copy_range_(st, ls, pre_off, out_b);
                    if (pre_len > 0u) memcpy(out_b + pre_off, st->preedit.text, pre_len);
                    if (tail_len > 0u) lnv_wta_copy_range_(st, ls + sel_hi, tail_len, out_b + pre_off + pre_len);
                    text_ptr = out_b;
                    text_len = total;
                }
            }
        } else if (line_len > 0u) {
            if (le <= st->gap_start) {
                text_ptr = st->buf + ls;
                text_len = line_len;
            } else if (ls >= st->gap_start) {
                text_ptr = st->buf + ls + (st->gap_end - st->gap_start);
                text_len = line_len;
            } else if (line_len <= sizeof(stack_buf)) {
                lnv_wta_copy_range_(st, ls, line_len, stack_buf);
                text_ptr = stack_buf;
                text_len = line_len;
            } else {
                heap_buf = (char *)lnv_alloc(ui->alloc, line_len, 1u);
                if (heap_buf != NULL) {
                    lnv_wta_copy_range_(st, ls, line_len, heap_buf);
                    text_ptr = heap_buf;
                    text_len = line_len;
                }
            }
        }

        if (ui->text != NULL && text_len > 0u && text_len <= LNV_TEXT_MAX_LAYOUT_BYTES) {
            LnvUiTextExtView_ ext;
            LnvTextStyle style;
            LnvTextLayoutDesc ld;
            LnvTextLayout *layout = NULL;

            lnv_w_text_style_(ui, n, fs, &ext, &style);

            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = ui->fonts;
            ld.text = text_ptr;
            ld.text_len = text_len;
            ld.styles = &style;
            ld.style_count = 1u;
            ld.max_width = wrap != 0u ? norm_w : 0.0f;
            ld.max_lines = wrap != 0u ? LNV_WTA_MAX_WRAP_SEGS : 0u;
            ld.direction = (LnvTextDirection)n->layout_cache.direction;
            ld.align = LNV_TEXT_ALIGN_START;
            ld.wrap = wrap != 0u ? LNV_TEXT_WRAP_WORD : LNV_TEXT_WRAP_NONE;
            {
                float raw_mult = lnv_te_prop_float_(ui, n, LNV_PROP_LINE_HEIGHT, 0.0f);
                ld.line_height = (isfinite(raw_mult) && raw_mult > 0.0f && raw_mult <= 10.0f) ? raw_mult : 0.0f;
            }
            ld.tab_size = tab_size;

            if (lnv_text_layout_create(ui->text, &ld, &layout) == LNV_OK && layout != NULL) {
                LnvTextMetrics tm;
                lnv_text_layout_metrics(layout, &tm);
                dst->layout = layout;
                actual_h = (isfinite(tm.height) && tm.height > est_lh) ? tm.height : est_lh;
                if (wrap == 0u && isfinite(tm.width)) {
                    lnv_wta_width_record_(ui->alloc, st, line_idx, tm.width);
                }
            }
        } else if (ui->text == NULL && text_len > 0u) {
            uint32_t cps = lnv_te_count_cps_(text_ptr, text_len);
            float raw_w = (float)cps * lnv_w_headless_advance_(ui, n, fs);
            if (wrap != 0u && norm_w > 1.0f) {
                double q = (double)raw_w / (double)norm_w;
                uint32_t segs = (!isfinite(q) || q <= 0.0)
                                    ? 1u
                                    : lnv_w_clamp_u32_d_(ceil(q), LNV_WTA_MAX_WRAP_SEGS);
                if (segs < 1u) segs = 1u;
                actual_h = (float)segs * est_lh;
            } else if (wrap == 0u) {
                lnv_wta_width_record_(ui->alloc, st, line_idx, raw_w);
            }
        } else if (wrap == 0u && text_len == 0u) {
            lnv_wta_width_record_(ui->alloc, st, line_idx, 0.0f);
        }

        if (heap_buf != NULL) {
            lnv_free(ui->alloc, heap_buf, text_len, 1u);
        }

        dst->line_idx = line_idx;
        dst->measured_h = actual_h;
        dst->wrap_width = norm_w;
        dst->font_size = fs;
        dst->font_weight = n->inherit_cache.font_weight;
        dst->font_style = n->inherit_cache.font_style;
        dst->direction = n->layout_cache.direction;
        dst->wrap = wrap;
        dst->line_height_mult = mult;
        dst->tab_size = tab_size;
        dst->fonts_version = ui->fonts_version;
        dst->family_str_id = n->inherit_cache.font_family_str;
        dst->lang_str_id = n->inherit_cache.lang_str;
        dst->text_key = text_key;
        dst->doc_ver = st->doc_ver;
        dst->pre_off = pre_off;
        dst->pre_len = pre_len;
        dst->last_use = ++st->vis_tick;
        dst->valid = true;
        st->shape_count_for_test++;

        lnv_wta_height_record_(ui->alloc, st, line_idx, est_lh, actual_h, anchor_scroll);
        if (out_height != NULL) *out_height = actual_h;
        return dst;
    }
}

static uint32_t lnv_wta_vis_row_for_pos_(const LnvTextLayout *layout, uint32_t line_count,
                                         size_t vis_off, LnvTextAffinity affinity)
{
    uint32_t ri;
    for (ri = 0u; ri < line_count; ++ri) {
        LnvTextLine tl;
        if (lnv_text_layout_line(layout, ri, &tl)) {
            bool match = (affinity == LNV_TEXT_AFFINITY_UPSTREAM && vis_off > tl.start)
                             ? (vis_off <= tl.end)
                             : (vis_off < tl.end);
            if (vis_off >= tl.start && (match || ri + 1u == line_count)) {
                return ri;
            }
        }
    }
    return 0u;
}

static bool lnv_wta_caret_geom_in_line_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                        uint32_t line_idx, LnvRect cr, LnvRect *out_rect,
                                        uint32_t *out_vis_row, uint32_t *out_vis_rows,
                                        float *out_line_h)
{
    uint32_t ls = 0u, le = 0u;
    bool has_pre = false;
    uint32_t pre_off = 0u, sel_hi = 0u;
    float est_lh = lnv_wta_line_height_px_(ui, n);
    float lh_actual = est_lh;
    const LnvWtaVisLine_ *vl = lnv_wta_acquire_layout_(ui, n, st, line_idx, cr.w, false, &lh_actual);
    size_t raw_off, vis_off;
    double top_y = lnv_wta_line_y_(st, est_lh, line_idx);

    if (out_line_h != NULL) *out_line_h = lh_actual;
    lnv_wta_line_bounds_(st, line_idx, &ls, &le);
    (void)lnv_wta_preedit_range_on_line_(st, ls, le, &has_pre, &pre_off, &sel_hi);
    raw_off = st->caret >= ls && st->caret <= le ? (size_t)(st->caret - ls) : 0u;
    if (has_pre) {
        size_t p_cur = (st->preedit.cursor >= 0 && (size_t)st->preedit.cursor <= st->preedit.len)
                           ? (size_t)st->preedit.cursor
                           : st->preedit.len;
        vis_off = (size_t)pre_off + p_cur;
    } else {
        vis_off = raw_off;
    }

    if (vl != NULL && vl->layout != NULL) {
        LnvTextPosition pos;
        LnvTextCaret tc;
        LnvTextMetrics tm;
        memset(&pos, 0, sizeof(pos));
        memset(&tc, 0, sizeof(tc));
        pos.offset = vis_off;
        pos.affinity = st->affinity;
        lnv_text_layout_caret(vl->layout, pos, &tc);
        lnv_text_layout_metrics(vl->layout, &tm);
        *out_rect = lnv_rect(tc.primary.x, (float)top_y + tc.primary.y,
                             1.5f, fmaxf(est_lh * 0.85f, tc.primary.h));
        if (out_vis_rows != NULL) *out_vis_rows = tm.line_count > 0u ? tm.line_count : 1u;
        if (out_vis_row != NULL) {
            *out_vis_row = lnv_wta_vis_row_for_pos_(vl->layout, tm.line_count, vis_off, st->affinity);
        }
        return true;
    }

    /* Headless fallback. */
    {
        float fs = isfinite(n->inherit_cache.font_size) && n->inherit_cache.font_size > 0.0f
                       ? n->inherit_cache.font_size
                       : 14.0f;
        uint32_t cps = lnv_wta_count_cps_range_(st, ls, raw_off);
        *out_rect = lnv_rect((float)cps * lnv_w_headless_advance_(ui, n, fs), (float)top_y, 1.5f, est_lh);
        if (out_vis_row != NULL) *out_vis_row = 0u;
        if (out_vis_rows != NULL) *out_vis_rows = 1u;
    }
    return true;
}

static uint32_t lnv_wta_hit_test_local_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                        LnvRect cr, LnvVec2 local_pt, LnvTextAffinity *out_affinity)
{
    float est_lh = lnv_wta_line_height_px_(ui, n);
    double doc_y = (double)(local_pt.y - cr.y) + st->scroll_y;
    double view_top = st->scroll_y - (double)lnv_uiscroll_insets_(ui, n).top; /* there is text above of the scroll position */
    double line_top = 0.0;
    uint32_t li = 0u;
    uint32_t ls = 0u, le = 0u, line_len;
    bool has_pre = false;
    uint32_t pre_off = 0u, sel_hi = 0u, pre_len = 0u;
    float lh_actual = est_lh;
    const LnvWtaVisLine_ *vl;
    float lx;

    if (out_affinity != NULL) *out_affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    if (st->len == 0u) return 0u;
    /* Walk visible lines from top of viewport down to doc_y so wrapped lines above the click
     * point are measured consistently across draw, pointer hit-testing, and semantic hit_test. */
    {
        double walk_top = 0.0;
        uint32_t walk_li = lnv_wta_line_at_y_(st, est_lh, view_top, &walk_top);
        double max_walk_y = view_top + (double)lnv_wta_view_rect_(ui, n, n->layout.bounds).h + (double)est_lh;
        uint32_t steps = 0u;
        bool found = false;
        while (walk_li < st->line_count && walk_top <= max_walk_y && steps < 256u) {
            float wh = est_lh;
            (void)lnv_wta_acquire_layout_(ui, n, st, walk_li, cr.w, false, &wh);
            if (doc_y < walk_top + (double)wh || walk_li + 1u >= st->line_count) {
                li = walk_li;
                line_top = walk_top;
                found = true;
                break;
            }
            walk_top += (double)wh;
            walk_li++;
            steps++;
        }
        if (!found) {
            li = lnv_wta_line_at_y_(st, est_lh, doc_y, &line_top);
        }
    }
    vl = lnv_wta_acquire_layout_(ui, n, st, li, cr.w, false, &lh_actual);
    lnv_wta_line_bounds_(st, li, &ls, &le);
    line_len = le - ls;
    if (line_len == 0u) return ls;
    (void)lnv_wta_preedit_range_on_line_(st, ls, le, &has_pre, &pre_off, &sel_hi);
    if (has_pre) pre_len = (uint32_t)st->preedit.len;
    lx = (local_pt.x - cr.x) + st->scroll_x;
    if (lx < 0.0f) lx = 0.0f;

    if (vl != NULL && vl->layout != NULL) {
        LnvTextPosition pos;
        float ly = (float)(doc_y - line_top);
        size_t raw_off;
        if (ly < 0.0f) ly = 0.0f;
        if (ly > lh_actual) ly = lh_actual;
        (void)lnv_text_layout_hit_test(vl->layout, lnv_vec2(lx, ly), &pos);
        if (out_affinity != NULL) *out_affinity = pos.affinity;
        raw_off = lnv_wta_vis_to_raw_line_off_(pos.offset, line_len, has_pre, pre_off, sel_hi, pre_len);
        return ls + (uint32_t)raw_off;
    }

    {
        float fs = isfinite(n->inherit_cache.font_size) && n->inherit_cache.font_size > 0.0f
                       ? n->inherit_cache.font_size
                       : 14.0f;
        double cw = (double)lnv_w_headless_advance_(ui, n, fs);
        uint32_t target_cp = (cw > 0.0 && isfinite(cw))
                                 ? lnv_w_clamp_u32_d_(floor((double)lx / cw + 0.5), UINT32_MAX)
                                 : 0u;
        uint32_t off = ls, seen = 0u;
        while (off < le && seen < target_cp) {
            off = (uint32_t)lnv_wta_step_grapheme_(st, off, true, false);
            ++seen;
        }
        if (off > le) off = le;
        return off;
    }
}

/* Returns false if an LNV_UI_EVENT_SCROLL listener destroyed the TextArea. */
static bool lnv_wta_ensure_caret_visible_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st)
{
    const LnvNode node = n->self_handle;
    LnvRect cr = lnv_wta_text_rect_(ui, n, n->layout.bounds);
    uint32_t cli = lnv_wta_line_for_offset_(st, st->caret);
    LnvRect caret_doc;
    uint32_t vrow = 0u, vrows = 1u;
    float lh_actual = 0.0f;
    bool wrap = lnv_te_prop_bool_(ui, n, LNV_PROP_WORD_WRAP);

    if (cr.w <= 1.0f || lnv_wta_view_rect_(ui, n, n->layout.bounds).h <= 1.0f) return true;
    (void)lnv_wta_caret_geom_in_line_(ui, n, st, cli, cr, &caret_doc, &vrow, &vrows, &lh_actual);

    {
        float next_x = st->scroll_x;
        double next_y = lnv_uiscroll_nearest_(st->scroll_y, (double)caret_doc.y, (double)(caret_doc.y + caret_doc.h),
                                              (double)cr.h);
        if (!wrap) {
            if (caret_doc.x - next_x < 0.0f) {
                next_x = caret_doc.x;
            } else if (caret_doc.x - next_x > cr.w - 4.0f) {
                next_x = caret_doc.x - (cr.w - 4.0f);
            }
        } else {
            next_x = 0.0f;
        }
        (void)lnv_wta_scroll_to_(ui, node, n, st, next_x, next_y, true);
    }
    return lnv_ui_get_node_(ui, node) != NULL;
}

static LnvRect lnv_wta_compute_caret_rect_(const LnvWidgetSelf *self, const LnvUiNode_ *n,
                                           LnvUiTextAreaState_ *st)
{
    LnvRect cr = lnv_wta_text_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    uint32_t cli = lnv_wta_line_for_offset_(st, st->caret);
    LnvRect caret_doc;
    (void)lnv_wta_caret_geom_in_line_(self->ui, n, st, cli, cr, &caret_doc, NULL, NULL, NULL);
    return lnv_rect(cr.x + caret_doc.x - st->scroll_x,
                    cr.y + (float)((double)caret_doc.y - st->scroll_y),
                    caret_doc.w, caret_doc.h);
}

/* Caret-only update: keeps current revision and sends no mirror payload (RFC-0025 §5.2). */
static void lnv_wta_update_ime_caret_only_(const LnvWidgetSelf *self)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect caret_local;
    if (st == NULL || n == NULL || st->in_ime_replace) return;
    if ((n->states & LNV_STATE_FOCUSED) == 0u || lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY)) return;
    caret_local = lnv_wta_compute_caret_rect_(self, n, st);
    if (self->ui->host.set_text_input_ex != NULL) {
        LnvTextInputConfig cfg = lnv_text_input_config_default();
        cfg.enabled = true;
        cfg.kind = LNV_TEXT_INPUT_MULTILINE;
        cfg.autocorrect = lnv_te_prop_bool_(self->ui, n, LNV_PROP_AUTOCORRECT);
        cfg.caret_dip = caret_local;
        cfg.mirror_utf8 = NULL;
        cfg.mirror_len = 0u;
        cfg.mirror_origin_byte = st->ime_mirror_origin;
        cfg.selection_start = 0u;
        cfg.selection_end = 0u;
        cfg.composing_start = -1;
        cfg.composing_end = -1;
        cfg.revision = st->ime_revision;
        lnv_widget_set_text_input_ex(self, &cfg);
    } else {
        lnv_widget_set_text_input(self, true, caret_local);
    }
}

static void lnv_wta_update_ime_rect_(const LnvWidgetSelf *self)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect caret_local;
    if (st == NULL || n == NULL || st->in_ime_replace) return;
    if ((n->states & LNV_STATE_FOCUSED) == 0u || lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY)) return;
    caret_local = lnv_wta_compute_caret_rect_(self, n, st);
    if (self->ui->host.set_text_input_ex != NULL) {
        enum { LNV_WTA_MIRROR_TARGET_BYTES_ = (LNV_TEXT_INPUT_MAX_MIRROR_BYTES * 3u) / 4u };
        char raw_buf[LNV_WTA_MIRROR_TARGET_BYTES_ + 1u];
        char mirror_buf[LNV_WTA_MIRROR_TARGET_BYTES_ + 1u];
        size_t lo, hi, win_start = 0u, win_end = st->len, win_len;
        uint32_t sub_origin = 0u, ms = 0u, me = 0u, mlen;
        LnvTextInputConfig cfg = lnv_text_input_config_default();
        lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
        if (st->len > LNV_WTA_MIRROR_TARGET_BYTES_) {
            size_t half = LNV_WTA_MIRROR_TARGET_BYTES_ / 2u;
            size_t center = lo + (hi - lo) / 2u;
            win_start = center > half ? center - half : 0u;
            if (win_start + LNV_WTA_MIRROR_TARGET_BYTES_ > st->len) {
                win_start = st->len - LNV_WTA_MIRROR_TARGET_BYTES_;
            }
            while (win_start < st->len && (((uint8_t)lnv_wta_byte_at_(st, win_start) & 0xC0u) == 0x80u)) {
                win_start++;
            }
            win_end = win_start + LNV_WTA_MIRROR_TARGET_BYTES_;
            if (win_end > st->len) win_end = st->len;
            while (win_end > win_start && win_end < st->len &&
                   (((uint8_t)lnv_wta_byte_at_(st, win_end) & 0xC0u) == 0x80u)) {
                win_end--;
            }
        }
        win_len = win_end >= win_start ? (win_end - win_start) : 0u;
        if (win_len > 0u) lnv_wta_copy_range_(st, win_start, win_len, raw_buf);
        raw_buf[win_len] = '\0';
        mlen = lnv_te_build_mirror_utf8_(raw_buf, win_len,
                                         lo > win_start ? (lo < win_end ? lo - win_start : win_len) : 0u,
                                         hi > win_start ? (hi < win_end ? hi - win_start : win_len) : 0u,
                                         false, mirror_buf, sizeof(mirror_buf), &sub_origin, &ms, &me);
        st->ime_revision++;
        st->ime_part.due = false;
        st->ime_part.was_revision = 0u;
        st->ime_mirror_origin = (uint32_t)(win_start + (size_t)sub_origin);
        st->ime_mirror_len = mlen;
        cfg.enabled = true;
        cfg.kind = LNV_TEXT_INPUT_MULTILINE;
        cfg.autocorrect = lnv_te_prop_bool_(self->ui, n, LNV_PROP_AUTOCORRECT);
        cfg.caret_dip = caret_local;
        cfg.mirror_utf8 = mirror_buf;
        cfg.mirror_len = mlen;
        cfg.mirror_origin_byte = st->ime_mirror_origin;
        cfg.selection_start = ms;
        cfg.selection_end = me;
        cfg.revision = st->ime_revision;
        lnv_te_late_told_(&st->ime_late, NULL, &cfg);
        lnv_widget_set_text_input_ex(self, &cfg);
    } else {
        lnv_widget_set_text_input(self, true, caret_local);
    }
}

/* The keyboard gets another part of the text, or this one again. What it still writes about the part of that revision is good. */
static void lnv_wta_move_ime_part_(const LnvWidgetSelf *self, uint64_t revision, uint32_t origin, uint32_t len)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    lnv_wta_update_ime_rect_(self);
    st->ime_part.was_revision = revision;
    st->ime_part.was_origin = origin;
    st->ime_part.was_len = len;
}

/* Visual-line Up/Down/PageUp/PageDown preserving preferred_x across shorter wrapped lines. */
static void lnv_wta_move_vertical_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                   int32_t delta_rows, bool extend_sel)
{
    LnvRect cr = lnv_wta_text_rect_(ui, n, n->layout.bounds);
    uint32_t cli = lnv_wta_line_for_offset_(st, st->caret);
    LnvRect cur_r;
    uint32_t vrow = 0u, vrows = 1u;
    float lh_actual = 0.0f;
    float target_x;
    int32_t rem = delta_rows;
    uint32_t li = cli;
    uint32_t target_vrow;

    (void)lnv_wta_caret_geom_in_line_(ui, n, st, cli, cr, &cur_r, &vrow, &vrows, &lh_actual);
    if (!st->has_preferred_x) {
        st->preferred_x = cur_r.x;
        st->has_preferred_x = true;
    }
    target_x = st->preferred_x;
    target_vrow = vrow;

    while (rem < 0) {
        if (target_vrow > 0u) {
            target_vrow--;
            rem++;
        } else if (li > 0u) {
            const LnvWtaVisLine_ *vl;
            li--;
            vl = lnv_wta_acquire_layout_(ui, n, st, li, cr.w, false, NULL);
            if (vl != NULL && vl->layout != NULL) {
                LnvTextMetrics tm;
                lnv_text_layout_metrics(vl->layout, &tm);
                target_vrow = tm.line_count > 0u ? (tm.line_count - 1u) : 0u;
            } else {
                target_vrow = 0u;
            }
            rem++;
        } else {
            st->caret = 0u;
            st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            if (!extend_sel) st->anchor = st->caret;
            return;
        }
    }

    while (rem > 0) {
        const LnvWtaVisLine_ *vl = lnv_wta_acquire_layout_(ui, n, st, li, cr.w, false, NULL);
        uint32_t rows_here = 1u;
        if (vl != NULL && vl->layout != NULL) {
            LnvTextMetrics tm;
            lnv_text_layout_metrics(vl->layout, &tm);
            if (tm.line_count > 0u) rows_here = tm.line_count;
        }
        if (target_vrow + 1u < rows_here) {
            target_vrow++;
            rem--;
        } else if (li + 1u < st->line_count) {
            li++;
            target_vrow = 0u;
            rem--;
        } else {
            st->caret = (uint32_t)st->len;
            st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            if (!extend_sel) st->anchor = st->caret;
            return;
        }
    }

    {
        uint32_t ls = 0u, le = 0u, line_len;
        bool has_pre = false;
        uint32_t pre_off = 0u, sel_hi = 0u, pre_len = 0u;
        const LnvWtaVisLine_ *vl = lnv_wta_acquire_layout_(ui, n, st, li, cr.w, false, NULL);
        lnv_wta_line_bounds_(st, li, &ls, &le);
        line_len = le - ls;
        (void)lnv_wta_preedit_range_on_line_(st, ls, le, &has_pre, &pre_off, &sel_hi);
        if (has_pre) pre_len = (uint32_t)st->preedit.len;

        if (line_len == 0u) {
            st->caret = ls;
            st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        } else if (vl != NULL && vl->layout != NULL) {
            LnvTextLine tl;
            if (lnv_text_layout_line(vl->layout, target_vrow, &tl)) {
                LnvTextPosition pos;
                size_t raw_off;
                (void)lnv_text_layout_hit_test(vl->layout, lnv_vec2(target_x, tl.baseline), &pos);
                raw_off = lnv_wta_vis_to_raw_line_off_(pos.offset, line_len, has_pre, pre_off, sel_hi, pre_len);
                st->caret = ls + (uint32_t)raw_off;
                st->affinity = pos.affinity;
            } else {
                st->caret = ls;
                st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            }
        } else {
            float fs = isfinite(n->inherit_cache.font_size) && n->inherit_cache.font_size > 0.0f
                           ? n->inherit_cache.font_size
                           : 14.0f;
            double cw = (double)lnv_w_headless_advance_(ui, n, fs);
            uint32_t target_cp = (target_x > 0.0f && cw > 0.0 && isfinite(cw))
                                     ? lnv_w_clamp_u32_d_(floor((double)target_x / cw + 0.5), UINT32_MAX)
                                     : 0u;
            uint32_t off = ls, seen = 0u;
            while (off < le && seen < target_cp) {
                off = (uint32_t)lnv_wta_step_grapheme_(st, off, true, false);
                ++seen;
            }
            st->caret = off;
            st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        }
        if (!extend_sel) st->anchor = st->caret;
    }
}

/* ==== Undo / Redo Stack ====================================================================== */

static void lnv_wta_free_undo_entry_(const LnvAllocator *alloc, LnvWtaUndoEntry_ *e)
{
    if (e->old_text != NULL) { lnv_free(alloc, e->old_text, e->old_len + 1u, 1u); e->old_text = NULL; }
    if (e->new_text != NULL) { lnv_free(alloc, e->new_text, e->new_len + 1u, 1u); e->new_text = NULL; }
    e->old_len = 0u;
    e->new_len = 0u;
}

static void lnv_wta_clear_undo_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st)
{
    uint32_t i;
    for (i = 0u; i < st->undo_count; ++i) {
        lnv_wta_free_undo_entry_(alloc, &st->undo[i]);
    }
    if (st->undo != NULL) {
        lnv_free(alloc, st->undo, (size_t)st->undo_cap * sizeof(LnvWtaUndoEntry_), LNV_ALIGNOF(LnvWtaUndoEntry_));
        st->undo = NULL;
    }
    st->undo_cap = 0u;
    st->undo_count = 0u;
    st->undo_pos = 0u;
    st->undo_bytes = 0u;
    st->undo_break = true;
}

static bool lnv_wta_undo_try_coalesce_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st,
                                       size_t pos, size_t old_len, const char *new_s, size_t new_len,
                                       uint32_t after_c, uint32_t after_a,
                                       LnvTeEditKind_ kind, int64_t now_ns)
{
    LnvWtaUndoEntry_ *prev;
    size_t budget = st->undo_byte_limit > 0u ? st->undo_byte_limit : LNV_WTA_MAX_UNDO_BYTES;
    if (st->undo_pos == 0u || st->undo_pos != st->undo_count) return false;
    prev = &st->undo[st->undo_pos - 1u];
    if (!lnv_te_can_coalesce_(st->undo_break, prev->kind, prev->time_ns,
                              prev->pos, prev->old_len, prev->new_len,
                              kind, now_ns, pos, old_len, new_len)) {
        return false;
    }
    if (kind == LNV_TE_EDIT_INSERT) {
        size_t tot = 0u;
        char *nb;
        if (lnv_add_overflow_size(prev->new_len, new_len, &tot) || tot == SIZE_MAX) return false;
        if (new_len > budget || st->undo_bytes > budget - new_len) return false;
        nb = (char *)lnv_realloc(alloc, prev->new_text, prev->new_len + 1u, tot + 1u, 1u);
        if (nb == NULL) return false;
        if (new_len > 0u && new_s != NULL) memcpy(nb + prev->new_len, new_s, new_len);
        nb[tot] = '\0';
        prev->new_text = nb;
        prev->new_len = tot;
        prev->after_caret = after_c;
        prev->after_anchor = after_a;
        prev->time_ns = now_ns;
        st->undo_bytes += new_len;
        return true;
    }
    if (kind == LNV_TE_EDIT_DELETE_BACK) {
        size_t tot = 0u;
        char *nb;
        if (lnv_add_overflow_size(prev->old_len, old_len, &tot) || tot == SIZE_MAX) return false;
        if (old_len > budget || st->undo_bytes > budget - old_len) return false;
        nb = (char *)lnv_alloc(alloc, tot + 1u, 1u);
        if (nb == NULL) return false;
        if (old_len > 0u) lnv_wta_copy_range_(st, pos, old_len, nb);
        if (prev->old_len > 0u && prev->old_text != NULL) {
            memcpy(nb + old_len, prev->old_text, prev->old_len);
        }
        nb[tot] = '\0';
        if (prev->old_text != NULL) lnv_free(alloc, prev->old_text, prev->old_len + 1u, 1u);
        prev->pos = pos;
        prev->old_text = nb;
        prev->old_len = tot;
        prev->after_caret = after_c;
        prev->after_anchor = after_a;
        prev->time_ns = now_ns;
        st->undo_bytes += old_len;
        return true;
    }
    if (kind == LNV_TE_EDIT_DELETE_FWD) {
        size_t tot = 0u;
        char *nb;
        if (lnv_add_overflow_size(prev->old_len, old_len, &tot) || tot == SIZE_MAX) return false;
        if (old_len > budget || st->undo_bytes > budget - old_len) return false;
        nb = (char *)lnv_realloc(alloc, prev->old_text, prev->old_len + 1u, tot + 1u, 1u);
        if (nb == NULL) return false;
        if (old_len > 0u) lnv_wta_copy_range_(st, pos, old_len, nb + prev->old_len);
        nb[tot] = '\0';
        prev->old_text = nb;
        prev->old_len = tot;
        prev->after_caret = after_c;
        prev->after_anchor = after_a;
        prev->time_ns = now_ns;
        st->undo_bytes += old_len;
        return true;
    }
    return false;
}

static LnvResult lnv_wta_prepare_undo_(const LnvAllocator *alloc, const LnvUiTextAreaState_ *st,
                                       size_t pos, size_t old_len, const char *new_s, size_t new_len,
                                       uint32_t before_c, uint32_t before_a,
                                       uint32_t after_c, uint32_t after_a,
                                       LnvTeEditKind_ kind, int64_t now_ns,
                                       LnvWtaUndoEntry_ *out_entry,
                                       LnvWtaUndoEntry_ **out_arr, uint32_t *out_cap)
{
    size_t budget = st->undo_byte_limit > 0u ? st->undo_byte_limit : LNV_WTA_MAX_UNDO_BYTES;
    size_t entry_bytes = old_len + new_len + 2u;
    uint32_t post_count = st->undo_pos;
    size_t post_bytes = st->undo_bytes;
    uint32_t k;

    memset(out_entry, 0, sizeof(*out_entry));
    *out_arr = NULL;
    *out_cap = 0u;

    for (k = st->undo_pos; k < st->undo_count; ++k) {
        post_bytes -= (st->undo[k].old_len + st->undo[k].new_len + 2u);
    }
    k = 0u;
    while ((post_count >= LNV_WTA_MAX_UNDO_STEPS || post_bytes + entry_bytes > budget) && post_count > 0u) {
        do {
            post_bytes -= (st->undo[k].old_len + st->undo[k].new_len + 2u);
            ++k;
            --post_count;
        } while (post_count > 0u && st->undo[k].group_cont);
    }

    if (post_count >= st->undo_cap) {
        uint32_t new_cap = st->undo_cap > 0u ? st->undo_cap * 2u : 16u;
        LnvWtaUndoEntry_ *arr;
        if (new_cap > LNV_WTA_MAX_UNDO_STEPS) new_cap = LNV_WTA_MAX_UNDO_STEPS;
        arr = (LnvWtaUndoEntry_ *)lnv_alloc(alloc, (size_t)new_cap * sizeof(LnvWtaUndoEntry_),
                                            LNV_ALIGNOF(LnvWtaUndoEntry_));
        if (arr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        *out_arr = arr;
        *out_cap = new_cap;
    }

    out_entry->pos = pos;
    out_entry->old_len = old_len;
    out_entry->new_len = new_len;
    out_entry->before_caret = before_c;
    out_entry->before_anchor = before_a;
    out_entry->after_caret = after_c;
    out_entry->after_anchor = after_a;
    out_entry->time_ns = now_ns;
    out_entry->kind = kind;
    out_entry->old_text = (char *)lnv_alloc(alloc, old_len + 1u, 1u);
    out_entry->new_text = (char *)lnv_alloc(alloc, new_len + 1u, 1u);
    if (out_entry->old_text == NULL || out_entry->new_text == NULL) {
        lnv_wta_free_undo_entry_(alloc, out_entry);
        if (*out_arr != NULL) {
            lnv_free(alloc, *out_arr, (size_t)(*out_cap) * sizeof(LnvWtaUndoEntry_), LNV_ALIGNOF(LnvWtaUndoEntry_));
            *out_arr = NULL;
            *out_cap = 0u;
        }
        return LNV_ERR_OUT_OF_MEMORY;
    }
    lnv_wta_copy_range_(st, pos, old_len, out_entry->old_text);
    out_entry->old_text[old_len] = '\0';
    if (new_len > 0u && new_s != NULL) memcpy(out_entry->new_text, new_s, new_len);
    out_entry->new_text[new_len] = '\0';
    return LNV_OK;
}

static void lnv_wta_undo_drop_oldest_group_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st)
{
    uint32_t drop = 0u;
    if (st->undo_count == 0u) return;
    do {
        st->undo_bytes -= (st->undo[drop].old_len + st->undo[drop].new_len + 2u);
        lnv_wta_free_undo_entry_(alloc, &st->undo[drop]);
        ++drop;
    } while (drop < st->undo_count && st->undo[drop].group_cont);
    if (drop < st->undo_count) {
        memmove(&st->undo[0], &st->undo[drop], (size_t)(st->undo_count - drop) * sizeof(LnvWtaUndoEntry_));
    }
    st->undo_count -= drop;
    st->undo_pos = st->undo_pos > drop ? (st->undo_pos - drop) : 0u;
}

static void lnv_wta_commit_undo_(const LnvAllocator *alloc, LnvUiTextAreaState_ *st,
                                 LnvWtaUndoEntry_ *entry, LnvWtaUndoEntry_ *new_arr, uint32_t new_cap)
{
    size_t budget = st->undo_byte_limit > 0u ? st->undo_byte_limit : LNV_WTA_MAX_UNDO_BYTES;
    size_t entry_bytes = entry->old_len + entry->new_len + 2u;
    uint32_t i;

    for (i = st->undo_pos; i < st->undo_count; ++i) {
        st->undo_bytes -= (st->undo[i].old_len + st->undo[i].new_len + 2u);
        lnv_wta_free_undo_entry_(alloc, &st->undo[i]);
    }
    st->undo_count = st->undo_pos;

    while ((st->undo_count >= LNV_WTA_MAX_UNDO_STEPS || st->undo_bytes + entry_bytes > budget) &&
           st->undo_count > 0u) {
        lnv_wta_undo_drop_oldest_group_(alloc, st);
    }

    if (new_arr != NULL) {
        if (st->undo != NULL) {
            memcpy(new_arr, st->undo, (size_t)st->undo_count * sizeof(LnvWtaUndoEntry_));
            lnv_free(alloc, st->undo, (size_t)st->undo_cap * sizeof(LnvWtaUndoEntry_),
                     LNV_ALIGNOF(LnvWtaUndoEntry_));
        }
        st->undo = new_arr;
        st->undo_cap = new_cap;
    }

    st->undo[st->undo_count++] = *entry;
    st->undo_pos = st->undo_count;
    st->undo_bytes += entry_bytes;
    st->undo_break = false;
}

/* ==== Lazy Contiguous Snapshot (33#19: LNV_PROP_TEXT up to 16 MiB on read) =================== */

static LnvResult lnv_wta_ensure_snapshot_(const LnvUi *ui, LnvUiTextAreaState_ *st)
{
    size_t need;
    if (st->len > LNV_UI_MAX_STRING_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (!st->snapshot_dirty && st->snapshot != NULL) return LNV_OK;
    need = st->len + 1u;
    if (need > st->snapshot_cap) {
        char *snap = (char *)lnv_alloc(ui->alloc, need, 1u);
        if (snap == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (st->snapshot != NULL) lnv_free(ui->alloc, st->snapshot, st->snapshot_cap, 1u);
        st->snapshot = snap;
        st->snapshot_cap = need;
    }
    lnv_wta_copy_range_(st, 0u, st->len, st->snapshot);
    st->snapshot[st->len] = '\0';
    st->snapshot_dirty = false;
    return LNV_OK;
}

static LnvResult lnv_wta_read_prop_text_(const LnvUi *ui, const LnvUiNode_ *n, LnvValue *out_value)
{
    LnvUiTextAreaState_ *st;
    LnvResult r;
    if (n == NULL || n->widget_state == NULL || out_value == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiTextAreaState_ *)n->widget_state;
    r = lnv_wta_ensure_snapshot_(ui, st);
    if (r != LNV_OK) return r;
    out_value->type = LNV_VALUE_STRING;
    out_value->u.str.ptr = st->snapshot;
    out_value->u.str.len = st->len;
    return LNV_OK;
}

static bool lnv_wta_prop_text_stale_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LNV_UNUSED(ui);
    if (n == NULL || n->widget_state == NULL) return false;
    return ((const LnvUiTextAreaState_ *)n->widget_state)->prop_text_stale;
}

/* ==== Core Atomic Edit & Event Sync ========================================================== */

static void lnv_wta_sync_events_(LnvUi *ui, LnvNode node, bool text_changed, bool sel_changed)
{
    if (text_changed) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        LnvUiTextAreaState_ *st = (n != NULL && n->widget_id == LNV_WIDGET_TEXT_AREA)
                                      ? (LnvUiTextAreaState_ *)n->widget_state
                                      : NULL;
        if (n != NULL && st != NULL &&
            (lnv_uibind_has_two_way_(ui, n, LNV_PROP_TEXT) ||
             (n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u)) {
            if (st->len > LNV_UI_MAX_STRING_BYTES) {
                if (!st->prop_sync_over_limit_warned) {
                    st->prop_sync_over_limit_warned = true;
                    LNV_LOG_WARNF(ui->ctx, "ui",
                                  "TextArea: document exceeds %u-byte LNV_PROP_TEXT limit; skipping property write-back",
                                  (unsigned)LNV_UI_MAX_STRING_BYTES);
                }
            } else {
                LnvResult sr = lnv_wta_ensure_snapshot_(ui, st);
                if (sr == LNV_OK && st->snapshot != NULL) {
                    LnvUiNode_ *n2;
                    st->internal_text_write = true;
                    sr = lnv_node_set_string_n(ui, node, LNV_PROP_TEXT, st->snapshot, st->len);
                    n2 = lnv_ui_get_node_(ui, node);
                    if (n2 == NULL || n2->widget_state == NULL) return;
                    st = (LnvUiTextAreaState_ *)n2->widget_state;
                    st->internal_text_write = false;
                    if (sr == LNV_OK) {
                        st->prop_text_stale = false;
                        st->prop_sync_over_limit_warned = false;
                    }
                }
                if (sr == LNV_ERR_OUT_OF_MEMORY) {
                    lnv_uibind_mark_write_retry_(ui, node, LNV_PROP_TEXT);
                }
            }
        }

        {
            LnvValueChangedEventArgs va;
            memset(&va, 0, sizeof(va));
            va.property = LNV_PROP_TEXT;
            /* old_value/new_value stay LNV_VALUE_NONE to avoid whole-document copies per keystroke (RFC-0023 §11). */
            (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE, &va);
            if (lnv_ui_get_node_(ui, node) == NULL) return;
        }
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
        if (lnv_ui_get_node_(ui, node) == NULL) return;
    }
    if (sel_changed) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        lnv_uisem_notify_text_sel_(ui, node);
    }
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
}

static LnvResult lnv_wta_apply_splice_(LnvUi *ui, LnvUiTextAreaState_ *st,
                                       size_t start, size_t end, const char *ins, size_t ins_len,
                                       uint32_t next_caret, uint32_t next_anchor, bool record_undo,
                                       LnvTeEditKind_ edit_kind)
{
    size_t del_len, new_len, text_gap_len;
    uint32_t l_del_begin, l_del_end, del_lines, ins_lines = 0u, new_line_count, line_gap_len;
    int64_t delta;
    int64_t now_ns = ui->has_frame ? ui->frame.time_ns : 0;
    size_t i;
    bool clear_undo_budget = false;
    bool has_undo_entry = false;
    bool coalesce_undo = false;
    LnvWtaUndoEntry_ undo_entry;
    LnvWtaUndoEntry_ *undo_arr = NULL;
    uint32_t undo_cap = 0u;
    LnvResult r;

    if (start > end || end > st->len) return LNV_ERR_INVALID_ARGUMENT;
    del_len = end - start;
    if (del_len == 0u && ins_len == 0u && next_caret == st->caret && next_anchor == st->anchor) {
        return LNV_OK;
    }
    if (ins_len > LNV_TEXT_AREA_MAX_BYTES || st->len - del_len > LNV_TEXT_AREA_MAX_BYTES - ins_len) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    new_len = st->len - del_len + ins_len;

    l_del_begin = lnv_wta_line_for_offset_(st, (uint32_t)start) + 1u;
    l_del_end = lnv_wta_line_for_offset_(st, (uint32_t)end) + 1u;
    del_lines = l_del_end - l_del_begin;
    for (i = 0u; i < ins_len; ++i) {
        if (ins[i] == '\n') ++ins_lines;
    }
    if (ins_lines > LNV_TEXT_AREA_MAX_LINES ||
        st->line_count - del_lines > LNV_TEXT_AREA_MAX_LINES - ins_lines) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    new_line_count = st->line_count - del_lines + ins_lines;

    if (record_undo) {
        size_t budget = st->undo_byte_limit > 0u ? st->undo_byte_limit : LNV_WTA_MAX_UNDO_BYTES;
        size_t entry_bytes = del_len + ins_len + 2u;
        if (st->undo_pos > 0u && st->undo_pos == st->undo_count &&
            lnv_te_can_coalesce_(st->undo_break, st->undo[st->undo_pos - 1u].kind,
                                 st->undo[st->undo_pos - 1u].time_ns,
                                 st->undo[st->undo_pos - 1u].pos,
                                 st->undo[st->undo_pos - 1u].old_len,
                                 st->undo[st->undo_pos - 1u].new_len,
                                 edit_kind, now_ns, start, del_len, ins_len)) {
            coalesce_undo = true;
        } else if (entry_bytes > budget) {
            clear_undo_budget = true;
        } else {
            r = lnv_wta_prepare_undo_(ui->alloc, st, start, del_len, ins, ins_len,
                                      st->caret, st->anchor, next_caret, next_anchor,
                                      edit_kind, now_ns, &undo_entry, &undo_arr, &undo_cap);
            if (r != LNV_OK) return r;
            has_undo_entry = true;
        }
    }

    text_gap_len = st->gap_end - st->gap_start;
    if (ins_len > del_len + text_gap_len) {
        r = lnv_wta_ensure_gap_(ui->alloc, st, ins_len - del_len);
        if (r != LNV_OK) {
            if (has_undo_entry) {
                lnv_wta_free_undo_entry_(ui->alloc, &undo_entry);
                if (undo_arr != NULL) {
                    lnv_free(ui->alloc, undo_arr, (size_t)undo_cap * sizeof(LnvWtaUndoEntry_),
                             LNV_ALIGNOF(LnvWtaUndoEntry_));
                }
            }
            return r;
        }
    }

    line_gap_len = st->line_gap_end - st->line_gap_start;
    if (ins_lines > del_lines + line_gap_len) {
        r = lnv_wta_ensure_line_gap_(ui->alloc, st, ins_lines - del_lines);
        if (r != LNV_OK) {
            if (has_undo_entry) {
                lnv_wta_free_undo_entry_(ui->alloc, &undo_entry);
                if (undo_arr != NULL) {
                    lnv_free(ui->alloc, undo_arr, (size_t)undo_cap * sizeof(LnvWtaUndoEntry_),
                             LNV_ALIGNOF(LnvWtaUndoEntry_));
                }
            }
            return r;
        }
    }

    if (coalesce_undo) {
        if (!lnv_wta_undo_try_coalesce_(ui->alloc, st, start, del_len, ins, ins_len,
                                        next_caret, next_anchor, edit_kind, now_ns)) {
            size_t budget = st->undo_byte_limit > 0u ? st->undo_byte_limit : LNV_WTA_MAX_UNDO_BYTES;
            size_t entry_bytes = del_len + ins_len + 2u;
            if (entry_bytes > budget) {
                lnv_wta_clear_undo_(ui->alloc, st);
            } else {
                LnvResult ur = lnv_wta_prepare_undo_(ui->alloc, st, start, del_len, ins, ins_len,
                                                     st->caret, st->anchor, next_caret, next_anchor,
                                                     edit_kind, now_ns, &undo_entry, &undo_arr, &undo_cap);
                if (ur != LNV_OK) return ur;
                lnv_wta_commit_undo_(ui->alloc, st, &undo_entry, undo_arr, undo_cap);
            }
        }
    } else if (clear_undo_budget) {
        lnv_wta_clear_undo_(ui->alloc, st);
    } else if (has_undo_entry) {
        lnv_wta_commit_undo_(ui->alloc, st, &undo_entry, undo_arr, undo_cap);
    }

    size_t del_cps = 0u, ins_cps = 0u;
    bool update_cp_count = st->cp_count_valid;
    if (update_cp_count) {
        del_cps = (size_t)lnv_wta_count_cps_range_(st, start, del_len);
        ins_cps = (ins_len > 0u && ins != NULL) ? (size_t)lnv_te_count_cps_(ins, ins_len) : 0u;
    }

    lnv_wta_move_gap_(st, start);
    st->gap_end += del_len;
    if (ins_len > 0u && ins != NULL) {
        memcpy(st->buf + st->gap_start, ins, ins_len);
        st->gap_start += ins_len;
    }
    st->len = new_len;
    if (update_cp_count) {
        size_t next_cps = 0u;
        if (st->cp_count >= del_cps &&
            !lnv_add_overflow_size(st->cp_count - del_cps, ins_cps, &next_cps)) {
            st->cp_count = next_cps;
        } else {
            st->cp_count_valid = false;
        }
    }

    {
        uint32_t edited_line = l_del_begin > 0u ? l_del_begin - 1u : 0u;
        if (st->widest > 0.0f) {
            if (st->widest_line >= edited_line && st->widest_line < l_del_end) {
                st->widest_dirty = true;
            } else if (st->widest_line >= l_del_end) {
                st->widest_line = st->widest_line - del_lines + ins_lines;
            }
        }
    }

    lnv_wta_move_line_gap_(st, l_del_begin);
    if (st->line_widths != NULL && st->line_gap_start > 0u) {
        st->line_widths[st->line_gap_start - 1u] = 0.0f;
    }
    st->line_gap_end += del_lines;
    for (i = 0u; i < ins_len; ++i) {
        if (ins[i] == '\n') {
            if (st->line_widths != NULL) st->line_widths[st->line_gap_start] = 0.0f;
            st->line_starts[st->line_gap_start++] = (uint32_t)(start + i + 1u);
        }
    }
    delta = (int64_t)ins_len - (int64_t)del_len;
    if (delta != 0) {
        int64_t next_bias = st->line_tail_bias - delta;
        if (next_bias < -(1LL << 28) || next_bias > (1LL << 28)) {
            lnv_wta_normalize_line_tail_(st);
            next_bias = -delta;
        }
        st->line_tail_bias = next_bias;
    }
    st->line_count = new_line_count;

    if (del_lines == ins_lines) {
        lnv_wta_heights_drop_from_(st, l_del_begin > 0u ? l_del_begin - 1u : 0u, true);
    } else {
        lnv_wta_heights_drop_from_(st, l_del_begin > 0u ? l_del_begin - 1u : 0u, false);
    }

    st->caret = next_caret;
    st->anchor = next_anchor;
    st->drag_base_lo = next_caret;
    st->drag_base_hi = next_caret;
    st->dragging = false;
    st->drag_scroll_armed = false;
    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    st->has_preferred_x = false;
    st->snapshot_dirty = true;
    st->prop_text_stale = true;
    st->doc_ver++;
    if (!st->in_ime_replace) lnv_te_late_other_(&st->ime_late);
    lnv_wta_invalidate_vis_cache_(st);
    return LNV_OK;
}

static void lnv_wta_word_bounds_at_(const LnvUi *ui, const LnvUiTextAreaState_ *st, uint32_t hit_b,
                                    uint32_t *out_lo, uint32_t *out_hi)
{
    uint32_t cli = lnv_wta_line_for_offset_(st, hit_b);
    uint32_t ls = 0u, le = 0u;
    lnv_wta_line_bounds_(st, cli, &ls, &le);
    *out_lo = hit_b;
    *out_hi = hit_b;
    if (le > ls) {
        uint32_t llen = le - ls;
        char sbuf[512];
        char *hbuf = llen > sizeof(sbuf) ? (char *)lnv_alloc(ui->alloc, llen, 1u) : sbuf;
        if (hbuf != NULL) {
            size_t a_rel = 0u, c_rel = 0u;
            lnv_wta_copy_range_(st, ls, llen, hbuf);
            lnv_te_word_at_(hbuf, llen, hit_b - ls, &a_rel, &c_rel);
            *out_lo = ls + (uint32_t)a_rel;
            *out_hi = ls + (uint32_t)c_rel;
            if (hbuf != sbuf) lnv_free(ui->alloc, hbuf, llen, 1u);
        }
    }
}

static void lnv_wta_update_ime_for_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvWidgetSelf self;
    if (n == NULL || n->widget_state == NULL) return;
    self.ui = ui;
    self.node = node;
    self.state = n->widget_state;
    lnv_wta_update_ime_rect_(&self);
}

/* `text`, which is pasted or dropped, in place of what is in [lo, hi). `select`: it is selected then. false: nothing has changed. */
static bool lnv_wta_put_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st, size_t lo, size_t hi, const char *text, size_t len,
                         bool select)
{
    const LnvNode node = n->self_handle;
    bool full = false, changed = false;
    uint32_t max_cps = lnv_wta_remaining_cps_(ui, n, st, (uint32_t)lo, (uint32_t)hi, &full);
    char *clean = NULL;
    size_t clean_len = 0u;
    LnvResult sr = LNV_OK;
    if (!full) sr = lnv_te_sanitize_utf8_alloc_(ui->alloc, text, len, max_cps, LNV_TEXT_AREA_MAX_BYTES, false, &clean, &clean_len);
    if (sr == LNV_OK && !(lo == hi && clean_len == 0u)) {
        uint32_t nc = (uint32_t)lo + (uint32_t)clean_len;
        if (lnv_wta_apply_splice_(ui, st, lo, hi, clean != NULL ? clean : "", clean_len, nc, select ? (uint32_t)lo : nc, true,
                                  LNV_TE_EDIT_OTHER) == LNV_OK) {
            if (lnv_wta_ensure_caret_visible_(ui, n, st)) {
                lnv_wta_update_ime_for_(ui, node);
                lnv_wta_sync_events_(ui, node, true, true);
            }
            changed = true;
        }
    }
    if (clean != NULL) lnv_free(ui->alloc, clean, clean_len + 1u, 1u);
    return changed;
}

static void lnv_wta_menu_action_(LnvUi *ui, LnvNode owner, LnvTeMenuAction_ action)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, owner);
    LnvUiTextAreaState_ *st;
    size_t lo, hi;
    bool ro;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_AREA || n->widget_state == NULL) return;
    st = (LnvUiTextAreaState_ *)n->widget_state;
    if (lnv_te_is_disabled_(n)) return;
    ro = lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY);
    lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);

    if (action == LNV_TE_MENU_SELECT_ALL) {
        st->anchor = 0u;
        st->caret = (uint32_t)st->len;
        st->has_preferred_x = false;
        lnv_wta_update_ime_for_(ui, owner);
        lnv_wta_sync_events_(ui, owner, false, true);
    } else if (action == LNV_TE_MENU_COPY && hi > lo) {
        size_t slen = hi - lo;
        char *tmp = (char *)lnv_alloc(ui->alloc, slen + 1u, 1u);
        if (tmp != NULL) {
            lnv_wta_copy_range_(st, lo, slen, tmp);
            tmp[slen] = '\0';
            lnv_te_clipboard_copy_(ui, tmp, slen);
            lnv_free(ui->alloc, tmp, slen + 1u, 1u);
        }
    } else if (action == LNV_TE_MENU_CUT && hi > lo && !ro) {
        size_t slen = hi - lo;
        char *tmp = (char *)lnv_alloc(ui->alloc, slen + 1u, 1u);
        if (tmp != NULL) {
            lnv_wta_copy_range_(st, lo, slen, tmp);
            tmp[slen] = '\0';
            lnv_te_clipboard_copy_(ui, tmp, slen);
            lnv_free(ui->alloc, tmp, slen + 1u, 1u);
        }
        if (lnv_wta_apply_splice_(ui, st, lo, hi, "", 0u, (uint32_t)lo, (uint32_t)lo, true, LNV_TE_EDIT_OTHER) == LNV_OK) {
            if (lnv_wta_ensure_caret_visible_(ui, n, st)) {
                lnv_wta_update_ime_for_(ui, owner);
                lnv_wta_sync_events_(ui, owner, true, true);
            }
        }
    } else if (action == LNV_TE_MENU_PASTE && !ro) {
        LnvStrBuf sb;
        lnv_strbuf_init(&sb, ui->alloc);
        if (lnv_te_clipboard_paste_(ui, &sb)) (void)lnv_wta_put_(ui, n, st, lo, hi, sb.data, sb.len, false);
        lnv_strbuf_destroy(&sb);
    }
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wta_init_(const LnvWidgetSelf *self)
{
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->buf = (char *)lnv_alloc(self->ui->alloc, LNV_WTA_INIT_GAP_CAP, 1u);
    if (st->buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    st->cap = LNV_WTA_INIT_GAP_CAP;
    st->gap_start = 0u;
    st->gap_end = LNV_WTA_INIT_GAP_CAP;
    st->len = 0u;

    st->line_starts = (uint32_t *)lnv_alloc(self->ui->alloc, (size_t)LNV_WTA_INIT_LINE_CAP * sizeof(uint32_t),
                                            LNV_ALIGNOF(uint32_t));
    if (st->line_starts == NULL) {
        lnv_free(self->ui->alloc, st->buf, st->cap, 1u);
        st->buf = NULL;
        st->cap = 0u;
        return LNV_ERR_OUT_OF_MEMORY;
    }
    st->line_starts[0] = 0u;
    st->line_cap = LNV_WTA_INIT_LINE_CAP;
    st->line_gap_start = 1u;
    st->line_gap_end = LNV_WTA_INIT_LINE_CAP;
    st->line_count = 1u;
    st->undo_byte_limit = LNV_WTA_MAX_UNDO_BYTES;
    st->undo_break = true;
    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    st->cp_count = 0u;
    st->cp_count_valid = true;
    st->snapshot_dirty = true;
    st->caret_visible = true;
    return LNV_OK;
}

static void lnv_wta_fini_(const LnvWidgetSelf *self)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    if (st == NULL) return;
    lnv_te_ctx_menu_fini_(self->ui, &st->ctx_menu);
    lnv_wta_invalidate_vis_cache_(st);
    lnv_w_text_cache_fini_(self->ui, &st->placeholder_cache);
    lnv_wta_clear_undo_(self->ui->alloc, st);
    lnv_te_preedit_fini_(self->ui->alloc, &st->preedit);
    if (st->heights != NULL) {
        lnv_free(self->ui->alloc, st->heights, (size_t)st->height_cap * sizeof(LnvWtaHeightEntry_),
                 LNV_ALIGNOF(LnvWtaHeightEntry_));
        st->heights = NULL;
        st->height_cap = 0u;
        st->height_count = 0u;
    }
    if (st->snapshot != NULL) {
        lnv_free(self->ui->alloc, st->snapshot, st->snapshot_cap, 1u);
        st->snapshot = NULL;
        st->snapshot_cap = 0u;
    }
    if (st->line_widths != NULL) {
        lnv_free(self->ui->alloc, st->line_widths, (size_t)st->line_cap * sizeof(float),
                 LNV_ALIGNOF(float));
        st->line_widths = NULL;
    }
    if (st->line_starts != NULL) {
        lnv_free(self->ui->alloc, st->line_starts, (size_t)st->line_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
        st->line_starts = NULL;
    }
    if (st->buf != NULL) { lnv_free(self->ui->alloc, st->buf, st->cap, 1u); st->buf = NULL; }
}

static LnvMeasureResult lnv_wta_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvMeasureResult res = {{0.0f, 0.0f}, 0.0f};
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL) {
        int32_t min_l = lnv_te_prop_int_(self->ui, n, LNV_PROP_MIN_LINES, 3);
        int32_t max_l = lnv_te_prop_int_(self->ui, n, LNV_PROP_MAX_VISIBLE_LINES, 0);
        float lh = lnv_wta_line_height_px_(self->ui, n);
        int32_t lines = min_l > 0 ? min_l : 3;
        LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
        bool bar = !lnv_uisb_overlay_(self->ui, n, true) && lnv_uisb_wanted_(self->ui, n, true);
        float pad_x = n->layout_cache.inset.left + n->layout_cache.inset.right;
        float pad_y = n->layout_cache.inset.top + n->layout_cache.inset.bottom;
        LnvThickness ins = lnv_uiscroll_insets_(self->ui, n);
        float w = fminf(240.0f + ins.left + ins.right, isfinite(constraints.max_width) ? constraints.max_width : INFINITY);
        float h;
        if (max_l > 0 && lines > max_l) lines = max_l;
        st->bar_space[0] = bar && !lnv_te_prop_bool_(self->ui, n, LNV_PROP_WORD_WRAP) ? LNV_W_SCROLLBAR_THICKNESS : 0.0f;
        st->bar_space[1] = bar ? LNV_W_SCROLLBAR_THICKNESS : 0.0f;
        h = (float)lines * lh + pad_y + 12.0f + st->bar_space[0] + ins.top + ins.bottom;
        if (w < 120.0f + pad_x && !isfinite(constraints.min_width)) w = 120.0f + pad_x;
        res.size.x = fmaxf(constraints.min_width, fminf(constraints.max_width, w));
        res.size.y = fmaxf(constraints.min_height, fminf(constraints.max_height, h));
        res.baseline = n->layout_cache.inset.top + 6.0f + ins.top + lh * 0.8f;
    }
    return res;
}

static void lnv_wta_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    LNV_UNUSED(content_rect);
    if (n == NULL || st == NULL) return;
    {
        bool had_widest = st->widest > 0.0f;
        uint8_t wrap = lnv_te_prop_bool_(self->ui, n, LNV_PROP_WORD_WRAP) ? 1u : 0u;
        LnvRect cr = lnv_wta_text_rect_(self->ui, n, n->layout.bounds);
        float est_lh = lnv_wta_line_height_px_(self->ui, n);
        uint32_t tab_size = lnv_wta_tab_size_(self->ui, n);
        float norm_w = (wrap != 0u && isfinite(cr.w) && cr.w > 0.0f) ? cr.w : 0.0f;
        bool key_changed = lnv_wta_heights_sync_key_(self->ui, n, st, norm_w, est_lh, wrap, tab_size);
        if (had_widest && key_changed && wrap == 0u && st->len > 0u) {
            /* Re-measure visible lines so horizontal scroll range updates when font/style shrinks (KI-320). */
            double view_top = st->scroll_y - (double)lnv_uiscroll_insets_(self->ui, n).top;
            double line_top = 0.0;
            uint32_t li = lnv_wta_line_at_y_(st, est_lh, view_top, &line_top);
            double max_y = view_top + (double)lnv_wta_view_rect_(self->ui, n, n->layout.bounds).h + (double)est_lh;
            uint32_t steps = 0u;
            while (li < st->line_count && line_top <= max_y && steps < 256u) {
                float lh = est_lh;
                (void)lnv_wta_acquire_layout_(self->ui, n, st, li, cr.w, false, &lh);
                line_top += (double)lh;
                li++;
                steps++;
            }
        }
    }
    lnv_wta_recompute_widest_(st);
    /* Clamp scroll position during arrange so semantics and bounds stay current without a draw (KI-342). */
    lnv_wta_clamp_scroll_(self->ui, n, st);
}

static void lnv_wta_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    LnvRect cr, view;
    LnvColor8 bg, border, fg, accent_c, sel_c, muted_c;
    LnvCornerRadii rad;
    float est_lh;
    double line_top = 0.0;
    uint32_t li = 0u;
    bool focused, disabled;

    if (n == NULL || st == NULL) return;
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    disabled = lnv_te_is_disabled_(n);
    bg = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(255u, 255u, 255u, 255u));
    accent_c = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(47u, 111u, 235u, 255u));
    border = lnv_w_theme_color_(self->ui, n, focused ? "color.accent" : "color.borderStrong",
                                focused ? accent_c : lnv_color8(180u, 191u, 206u, 255u));
    sel_c = lnv_w_theme_color_(self->ui, n, "color.list.selected",
                               lnv_color8(accent_c.r, accent_c.g, accent_c.b, 72u));
    fg = disabled ? lnv_w_theme_color_(self->ui, n, "color.textDisabled", lnv_color8(154u, 164u, 178u, 255u))
                  : lnv_w_effective_fg_(self->ui, n);
    muted_c = lnv_w_theme_color_(self->ui, n, "color.textMuted", lnv_w_color_with_alpha_(fg, 0.55f));
    rad = lnv_wta_radii_(self->ui, n);
    {
        LnvPaint bg_p = lnv_paint_solid(bg);
        LnvPaint border_p = lnv_paint_solid(border);
        LnvStroke border_s;
        memset(&border_s, 0, sizeof(border_s));
        border_s.width = focused ? 1.5f : 1.0f;
        border_s.align = LNV_STROKE_INSIDE;
        lnv_canvas_fill_rounded_rect(canvas, bounds, rad, &bg_p);
        lnv_canvas_stroke_rounded_rect(canvas, bounds, rad, &border_s, &border_p);
    }
    lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, rad);

    view = lnv_wta_view_rect_(self->ui, n, bounds);
    cr = lnv_wta_text_rect_(self->ui, n, bounds);
    if (cr.w <= 0.0f || view.h <= 0.0f) return;

    lnv_wta_clamp_scroll_(self->ui, n, st);
    est_lh = lnv_wta_line_height_px_(self->ui, n);
    lnv_uidraw_push_view_(self->ui, canvas, n, view);

    if (st->len == 0u && st->preedit.len == 0u) {
        size_t ph_len = 0u;
        const char *ph = lnv_te_prop_str_(self->ui, n, LNV_PROP_PLACEHOLDER, &ph_len);
        if (ph_len > 0u) {
            LnvUiTextParams_ p;
            memset(&p, 0, sizeof(p));
            p.text = ph;
            p.text_len = ph_len;
            p.max_width = cr.w;
            p.wrap = lnv_te_prop_bool_(self->ui, n, LNV_PROP_WORD_WRAP) ? 1u : 0u;
            (void)lnv_w_text_cache_measure_(self->ui, n, &st->placeholder_cache, &p);
            lnv_w_text_cache_draw_(self->ui, canvas, &st->placeholder_cache,
                                   lnv_vec2(cr.x, cr.y), cr, false, muted_c);
        }
        if (focused && !disabled && st->caret_visible) {
            LnvPaint cp = lnv_paint_solid(accent_c);
            lnv_canvas_fill_rect(canvas, lnv_rect(cr.x, cr.y + 1.0f, 1.5f, est_lh * 0.85f), &cp);
        }
        lnv_canvas_pop(canvas);
        return;
    }

    {
        size_t sel_s, sel_e;
        LnvPaint sel_p = lnv_paint_solid(sel_c);
        LnvPaint caret_p = lnv_paint_solid(accent_c);
        uint32_t pass;
        const LnvVec2 over = lnv_uiscroll_over_(self->ui, self->node);
        lnv_te_selection_bounds_(st->caret, st->anchor, &sel_s, &sel_e);
        /* First measure the lines above the position, which are drawn where the inset is: one that turns out to be higher or
         * lower than expected moves the position, and with it the lines before it, and another line may be the first. */
        for (pass = 0u; pass < 4u; ++pass) {
            double before = st->scroll_y;
            li = lnv_wta_line_at_y_(st, est_lh, st->scroll_y - (double)(cr.y - view.y), &line_top);
            while (li < st->line_count && line_top < st->scroll_y) {
                float lh = est_lh;
                (void)lnv_wta_acquire_layout_(self->ui, n, st, li, cr.w, true, &lh);
                line_top += (double)lh;
                li++;
            }
            if (st->scroll_y == before) break;
        }
        li = lnv_wta_line_at_y_(st, est_lh, st->scroll_y - (double)(cr.y - view.y), &line_top);

        while (li < st->line_count && (double)cr.y + (line_top - st->scroll_y) < (double)(view.y + view.h) + 0.5) {
            uint32_t ls = 0u, le = 0u, line_len;
            bool has_pre = false;
            uint32_t pre_off = 0u, sel_hi = 0u, pre_len = 0u;
            float lh_actual = est_lh;
            const LnvWtaVisLine_ *vl = lnv_wta_acquire_layout_(self->ui, n, st, li, cr.w, true, &lh_actual);
            LnvVec2 origin = lnv_vec2(cr.x - st->scroll_x - over.x, (float)((double)cr.y + (line_top - st->scroll_y) - (double)over.y));
            lnv_wta_line_bounds_(st, li, &ls, &le);
            line_len = le - ls;
            (void)lnv_wta_preedit_range_on_line_(st, ls, le, &has_pre, &pre_off, &sel_hi);
            if (has_pre) pre_len = (uint32_t)st->preedit.len;

            if (vl != NULL && vl->layout != NULL) {
                if (!has_pre && sel_e > sel_s && sel_s < le && sel_e > ls) {
                    size_t os = sel_s > ls ? (sel_s - ls) : 0u;
                    size_t oe = sel_e < le ? (sel_e - ls) : line_len;
                    LnvRect srects[8];
                    LnvRect *draw_rects = srects;
                    LnvRect *heap_srects = NULL;
                    uint32_t sri, alloc_cap = 0u;
                    uint32_t scnt = lnv_text_layout_selection_rects(vl->layout, os, oe, srects, 8u);
                    if (scnt > 8u) {
                        size_t bytes = 0u;
                        if (!lnv_mul_overflow_size((size_t)scnt, sizeof(LnvRect), &bytes)) {
                            heap_srects = (LnvRect *)lnv_alloc(self->ui->alloc, bytes, LNV_ALIGNOF(LnvRect));
                        }
                        if (heap_srects != NULL) {
                            alloc_cap = scnt;
                            scnt = lnv_text_layout_selection_rects(vl->layout, os, oe, heap_srects, alloc_cap);
                            if (scnt > alloc_cap) scnt = alloc_cap;
                            draw_rects = heap_srects;
                        } else {
                            scnt = 8u;
                        }
                    }
                    for (sri = 0u; sri < scnt; ++sri) {
                        LnvRect sr = draw_rects[sri];
                        sr.x += origin.x;
                        sr.y += origin.y;
                        lnv_canvas_fill_rounded_rect(canvas, sr, lnv_corner_radii(2.0f), &sel_p);
                    }
                    if (heap_srects != NULL) {
                        lnv_free(self->ui->alloc, heap_srects, (size_t)alloc_cap * sizeof(LnvRect),
                                 LNV_ALIGNOF(LnvRect));
                    }
                }
                {
                    LnvTextEngine *eng = lnv_text_layout_engine(vl->layout);
                    uint32_t rc = eng != NULL ? lnv_text_layout_run_count(vl->layout) : 0u;
                    uint32_t ri;
                    for (ri = 0u; ri < rc; ++ri) {
                        LnvGlyphRun run;
                        if (lnv_text_layout_run(vl->layout, ri, &run)) {
                            run.color = fg;
                            lnv_canvas_draw_glyph_run(canvas, eng, &run, origin);
                        }
                    }
                }
                if (has_pre) {
                    lnv_te_draw_preedit_underline_(canvas, vl->layout, origin, pre_off, &st->preedit, fg);
                }
                if (focused && !disabled && st->caret_visible && st->caret >= ls && st->caret <= le) {
                    LnvTextPosition cpos;
                    LnvTextCaret caret_r;
                    size_t v_off;
                    if (has_pre) {
                        size_t p_cur = (st->preedit.cursor >= 0 && (size_t)st->preedit.cursor <= st->preedit.len)
                                           ? (size_t)st->preedit.cursor
                                           : st->preedit.len;
                        v_off = (size_t)pre_off + p_cur;
                    } else {
                        v_off = lnv_wta_raw_to_vis_line_off_((size_t)(st->caret - ls), has_pre,
                                                             pre_off, sel_hi, pre_len);
                    }
                    memset(&cpos, 0, sizeof(cpos));
                    memset(&caret_r, 0, sizeof(caret_r));
                    cpos.offset = v_off;
                    cpos.affinity = st->affinity;
                    lnv_text_layout_caret(vl->layout, cpos, &caret_r);
                    lnv_canvas_fill_rect(canvas, lnv_rect(origin.x + caret_r.primary.x,
                                                          origin.y + caret_r.primary.y, 1.5f,
                                                          fmaxf(est_lh * 0.85f, caret_r.primary.h)),
                                         &caret_p);
                }
            } else if (focused && !disabled && st->caret_visible && st->caret >= ls && st->caret <= le) {
                lnv_canvas_fill_rect(canvas, lnv_rect(origin.x, origin.y + 1.0f, 1.5f, est_lh * 0.85f), &caret_p);
            }

            line_top += (double)lh_actual;
            li++;
        }
    }

    lnv_canvas_pop(canvas);
}

static void lnv_wta_move_visual_line_edge_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                           bool to_end)
{
    uint32_t cli = lnv_wta_line_for_offset_(st, st->caret);
    uint32_t ls = 0u, le = 0u;
    LnvRect cr = lnv_wta_text_rect_(ui, n, n->layout.bounds);
    const LnvWtaVisLine_ *vl = lnv_wta_acquire_layout_(ui, n, st, cli, cr.w, false, NULL);
    bool handled = false;
    lnv_wta_line_bounds_(st, cli, &ls, &le);
    if (vl != NULL && vl->layout != NULL) {
        LnvTextMetrics tm;
        lnv_text_layout_metrics(vl->layout, &tm);
        if (tm.line_count > 1u) {
            bool has_pre = false;
            uint32_t pre_off = 0u, sel_hi = 0u, line_len = le - ls;
            uint32_t pre_len;
            uint32_t raw_rel = st->caret >= ls ? (st->caret - ls) : 0u;
            uint32_t vis_rel;
            uint32_t ri;
            LnvTextLine tl;
            (void)lnv_wta_preedit_range_on_line_(st, ls, le, &has_pre, &pre_off, &sel_hi);
            pre_len = has_pre ? (uint32_t)st->preedit.len : 0u;
            vis_rel = (uint32_t)lnv_wta_raw_to_vis_line_off_(raw_rel, has_pre, pre_off, sel_hi, pre_len);
            ri = lnv_wta_vis_row_for_pos_(vl->layout, tm.line_count, vis_rel, st->affinity);
            if (lnv_text_layout_line(vl->layout, ri, &tl)) {
                if (!to_end) {
                    size_t ro = lnv_wta_vis_to_raw_line_off_(tl.start, line_len, has_pre, pre_off, sel_hi, pre_len);
                    st->caret = ls + (uint32_t)ro;
                    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
                } else if (ri + 1u == tm.line_count) {
                    st->caret = le;
                    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
                } else {
                    size_t ro = lnv_wta_vis_to_raw_line_off_(tl.end, line_len, has_pre, pre_off, sel_hi, pre_len);
                    st->caret = ls + (uint32_t)ro;
                    st->affinity = LNV_TEXT_AFFINITY_UPSTREAM;
                }
                if (st->caret > (uint32_t)st->len) st->caret = (uint32_t)st->len;
                handled = true;
            }
        }
    }
    if (!handled) {
        st->caret = to_end ? le : ls;
        st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    }
}

static void lnv_wta_apply_drag_hit_(const LnvWidgetSelf *self, LnvUiNode_ *n, LnvUiTextAreaState_ *st,
                                    LnvRect cr, LnvVec2 pt)
{
    uint32_t prev_c = st->caret, prev_a = st->anchor;
    LnvTextAffinity hit_aff = LNV_TEXT_AFFINITY_DOWNSTREAM;
    uint32_t hit_b = lnv_wta_hit_test_local_(self->ui, n, st, cr, pt, &hit_aff);
    uint32_t max_off = (uint32_t)(st->len <= (size_t)UINT32_MAX ? st->len : (size_t)UINT32_MAX);
    uint32_t blo = st->drag_base_lo <= max_off ? st->drag_base_lo : max_off;
    uint32_t bhi = st->drag_base_hi <= max_off ? st->drag_base_hi : max_off;
    if (blo > bhi) { uint32_t sw = blo; blo = bhi; bhi = sw; }
    st->drag_base_lo = blo;
    st->drag_base_hi = bhi;
    if (st->drag_unit == LNV_TE_DRAG_WORD && st->len > 0u) {
        uint32_t wlo = 0u, whi = 0u;
        size_t oa = st->anchor, oc = st->caret;
        lnv_wta_word_bounds_at_(self->ui, st, hit_b, &wlo, &whi);
        lnv_te_drag_extend_(LNV_TE_DRAG_WORD, blo, bhi,
                            wlo, whi, &oa, &oc);
        st->anchor = (uint32_t)oa;
        st->caret = (uint32_t)oc;
        st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    } else if (st->drag_unit == LNV_TE_DRAG_LINE) {
        uint32_t cli = lnv_wta_line_for_offset_(st, hit_b);
        uint32_t llo = lnv_wta_line_start_at_(st, cli);
        uint32_t lhi = lnv_wta_line_end_incl_nl_(st, cli);
        size_t oa = st->anchor, oc = st->caret;
        lnv_te_drag_extend_(LNV_TE_DRAG_LINE, blo, bhi,
                            llo, lhi, &oa, &oc);
        st->anchor = (uint32_t)oa;
        st->caret = (uint32_t)oc;
        st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    } else {
        st->caret = hit_b;
        st->affinity = hit_aff;
    }
    st->has_preferred_x = false;
    if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return;
    lnv_wta_update_ime_rect_(self);
    if (st->caret != prev_c || st->anchor != prev_a) lnv_wta_sync_events_(self->ui, self->node, false, true);
    else lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
}

static bool lnv_wta_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    bool ro;
    if (n == NULL || st == NULL || event == NULL) return false;

    if (event->type == LNV_UI_EVENT_TIMER) {
        ro = lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY);
        if (lnv_te_ime_part_idle_(self, &st->ime_part)) lnv_wta_move_ime_part_(self, st->ime_revision, st->ime_mirror_origin, st->ime_mirror_len);
        if (st->dragging && st->drag_scroll_armed && !lnv_te_is_disabled_(n)) {
            LnvRect cr = lnv_wta_text_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            bool wrap = lnv_te_prop_bool_(self->ui, n, LNV_PROP_WORD_WRAP);
            bool out_y = st->drag_last_pt.y < cr.y || st->drag_last_pt.y > cr.y + cr.h;
            bool out_x = !wrap && (st->drag_last_pt.x < cr.x || st->drag_last_pt.x > cr.x + cr.w);
            if (out_y || out_x) {
                float lh = lnv_wta_line_height_px_(self->ui, n);
                float next_x = st->scroll_x;
                double next_y = st->scroll_y;
                if (st->drag_last_pt.y < cr.y) next_y -= (double)lh;
                else if (st->drag_last_pt.y > cr.y + cr.h) next_y += (double)lh;
                if (!wrap) {
                    if (st->drag_last_pt.x < cr.x) next_x -= LNV_TE_DRAG_SCROLL_STEP_X;
                    else if (st->drag_last_pt.x > cr.x + cr.w) next_x += LNV_TE_DRAG_SCROLL_STEP_X;
                }
                (void)lnv_wta_scroll_to_(self->ui, self->node, n, st, next_x, next_y, true);
                n = lnv_ui_get_node_(self->ui, self->node);
                if (n == NULL || n->widget_state == NULL) return true;
                st = (LnvUiTextAreaState_ *)n->widget_state;
                lnv_wta_apply_drag_hit_(self, n, st, cr, st->drag_last_pt);
                if (lnv_ui_get_node_(self->ui, self->node) != NULL && self->ui->has_frame) {
                    lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, LNV_TE_DRAG_SCROLL_NS));
                }
                return true;
            }
            st->drag_scroll_armed = false;
        }
        if ((n->states & LNV_STATE_FOCUSED) != 0u && !ro &&
            !lnv_te_is_disabled_(n) && !lnv_te_reduced_motion_(self->ui)) {
            st->caret_visible = !st->caret_visible;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            lnv_te_arm_blink_(self, ro);
        }
        return true;
    }

    if (n == NULL || (lnv_te_is_disabled_(n) && event->type != LNV_UI_EVENT_POINTER_CANCEL)) return false;
    ro = lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY);

    if (event->type == LNV_UI_EVENT_FOCUS_GAINED) {
        st->caret_visible = true;
        st->undo_break = true;
        lnv_te_arm_blink_(self, ro);
        memset(&st->ime_late, 0, sizeof(st->ime_late));
        lnv_wta_update_ime_rect_(self);
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return false;
    }
    if (event->type == LNV_UI_EVENT_FOCUS_LOST) {
        st->caret_visible = false;
        st->dragging = false;
        st->drag_scroll_armed = false;
        st->undo_break = true;
        if (st->preedit.len > 0u) {
            lnv_te_preedit_clear_(&st->preedit);
            st->doc_ver++;
            lnv_wta_invalidate_vis_cache_(st);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        }
        st->ime_revision++;
        lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_RIGHT) {
        LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
        LnvVec2 vp_pt = lnv_vec2(wb.x + event->position.x,
                                 wb.y + event->position.y);
        size_t lo, hi;
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return true;
        st = (LnvUiTextAreaState_ *)n->widget_state;
        lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
        (void)lnv_te_ctx_menu_open_(self->ui, self->node, &st->ctx_menu, vp_pt,
                                    hi > lo, true, lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY),
                                    st->len > 0u, lnv_wta_menu_action_);
        return true;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        LnvRect cr = lnv_wta_text_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
        uint32_t clicks = event->input->u.pointer.clicks;
        LnvKeyMods pmods = event->input->u.pointer.mods;
        uint64_t pid = event->input->u.pointer.pointer_id;
        LnvVec2 pt = event->position;
        uint32_t hit_b;
        LnvTextAffinity hit_aff = LNV_TEXT_AFFINITY_DOWNSTREAM;
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return true;
        st = (LnvUiTextAreaState_ *)n->widget_state;
        (void)lnv_node_capture_pointer(self->ui, self->node, pid);
        if (st->preedit.len > 0u) {
            lnv_te_preedit_clear_(&st->preedit);
            st->doc_ver++;
            lnv_wta_invalidate_vis_cache_(st);
        }
        hit_b = lnv_wta_hit_test_local_(self->ui, n, st, cr, pt, &hit_aff);
        st->dragging = true;
        st->drag_finger = event->input->u.pointer.pointer_type == LNV_POINTER_TOUCH;
        st->drag_pointer_id = pid;
        st->drag_last_pt = pt;
        st->drag_scroll_armed = false;
        st->caret_visible = true;
        st->has_preferred_x = false;
        st->undo_break = true;
        if (clicks >= 3u) {
            uint32_t cli = lnv_wta_line_for_offset_(st, hit_b);
            st->drag_unit = LNV_TE_DRAG_LINE;
            st->drag_base_lo = lnv_wta_line_start_at_(st, cli);
            st->drag_base_hi = lnv_wta_line_end_incl_nl_(st, cli);
            st->anchor = st->drag_base_lo;
            st->caret = st->drag_base_hi;
            st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        } else if (clicks == 2u && st->len > 0u) {
            lnv_wta_word_bounds_at_(self->ui, st, hit_b, &st->drag_base_lo, &st->drag_base_hi);
            st->drag_unit = LNV_TE_DRAG_WORD;
            st->anchor = st->drag_base_lo;
            st->caret = st->drag_base_hi;
            st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        } else {
            st->drag_unit = LNV_TE_DRAG_CHAR;
            st->caret = hit_b;
            st->affinity = hit_aff;
            if ((pmods & LNV_MOD_SHIFT) == 0u) st->anchor = hit_b;
        }
        if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
        lnv_te_arm_blink_(self, lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY));
        lnv_wta_update_ime_rect_(self);
        lnv_wta_sync_events_(self->ui, self->node, false, true);
        return true;
    }

    if (event->type == LNV_UI_EVENT_LONG_PRESS && st->dragging && st->drag_finger) {
        /* The word below the finger, and from there on by words: until now a drag would have scrolled. */
        lnv_uitouch_keep_(self->ui, st->drag_pointer_id);
        if (st->drag_unit == LNV_TE_DRAG_CHAR && st->len > 0u) {
            LnvRect cr = lnv_wta_text_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            LnvTextAffinity aff = LNV_TEXT_AFFINITY_DOWNSTREAM;
            uint32_t at = lnv_wta_hit_test_local_(self->ui, n, st, cr, event->position, &aff);
            lnv_wta_word_bounds_at_(self->ui, st, at, &st->drag_base_lo, &st->drag_base_hi);
            st->drag_unit = LNV_TE_DRAG_WORD;
            st->anchor = st->drag_base_lo;
            st->caret = st->drag_base_hi;
            st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            lnv_wta_update_ime_rect_(self);
            lnv_wta_sync_events_(self->ui, self->node, false, true);
        }
        return false; /* the application may show a menu for it */
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && st->dragging) {
        if (event->input == NULL || event->input->u.pointer.pointer_id == st->drag_pointer_id) {
            LnvRect cr = lnv_wta_text_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            bool wrap = lnv_te_prop_bool_(self->ui, n, LNV_PROP_WORD_WRAP);
            bool out_y = event->position.y < cr.y || event->position.y > cr.y + cr.h;
            bool out_x = !wrap && (event->position.x < cr.x || event->position.x > cr.x + cr.w);
            float lh = lnv_wta_line_height_px_(self->ui, n);
            float next_x = st->scroll_x;
            double next_y = st->scroll_y;
            st->drag_last_pt = event->position;
            if (event->position.y < cr.y) next_y -= (double)lh;
            else if (event->position.y > cr.y + cr.h) next_y += (double)lh;
            if (!wrap) {
                if (event->position.x < cr.x) next_x -= LNV_TE_DRAG_SCROLL_STEP_X;
                else if (event->position.x > cr.x + cr.w) next_x += LNV_TE_DRAG_SCROLL_STEP_X;
            }
            (void)lnv_wta_scroll_to_(self->ui, self->node, n, st, next_x, next_y, true);
            n = lnv_ui_get_node_(self->ui, self->node);
            if (n == NULL || n->widget_state == NULL) return true;
            st = (LnvUiTextAreaState_ *)n->widget_state;
            lnv_wta_apply_drag_hit_(self, n, st, cr, event->position);
            n = lnv_ui_get_node_(self->ui, self->node);
            if (n == NULL || n->widget_state == NULL) return true;
            st = (LnvUiTextAreaState_ *)n->widget_state;
            if (out_y || out_x) {
                st->drag_scroll_armed = true;
                if (self->ui->has_frame) {
                    lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, LNV_TE_DRAG_SCROLL_NS));
                }
            } else {
                st->drag_scroll_armed = false;
            }
            return true;
        }
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) && st->dragging) {
        if (event->input == NULL || event->input->u.pointer.pointer_id == st->drag_pointer_id) {
            st->dragging = false;
            st->drag_scroll_armed = false;
            (void)lnv_ui_release_pointer(self->ui, st->drag_pointer_id);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_TEXT_EDITING && event->input != NULL) {
        if (ro) return true;
        (void)lnv_te_preedit_set_(self->ui->alloc, &st->preedit,
                                  event->input->u.editing.text,
                                  event->input->u.editing.cursor,
                                  event->input->u.editing.selection_length, false);
        st->doc_ver++;
        st->caret_visible = true;
        lnv_wta_invalidate_vis_cache_(st);
        if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
        lnv_wta_update_ime_rect_(self);
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        return true;
    }

    if (event->type == LNV_UI_EVENT_TEXT_INPUT && !ro && event->input != NULL && event->input->u.text.text != NULL) {
        size_t s, e;
        bool full = false;
        uint32_t max_cps;
        char *clean = NULL;
        size_t clean_len = 0u;
        LnvResult sr = LNV_OK;
        lnv_te_preedit_clear_(&st->preedit);
        st->doc_ver++;
        lnv_wta_invalidate_vis_cache_(st);
        lnv_te_selection_bounds_(st->caret, st->anchor, &s, &e);
        max_cps = lnv_wta_remaining_cps_(self->ui, n, st, (uint32_t)s, (uint32_t)e, &full);
        if (!full) {
            sr = lnv_te_sanitize_utf8_alloc_(self->ui->alloc, event->input->u.text.text,
                                             strlen(event->input->u.text.text), max_cps,
                                             LNV_TEXT_AREA_MAX_BYTES, false, &clean, &clean_len);
        }
        if (sr == LNV_OK) {
            uint32_t next_c = (uint32_t)s + (uint32_t)clean_len;
            if (e > s || clean_len > 0u) {
                LnvTeEditKind_ kind = (s == e) ? LNV_TE_EDIT_INSERT : LNV_TE_EDIT_OTHER;
                if (lnv_wta_apply_splice_(self->ui, st, s, e, clean != NULL ? clean : "", clean_len,
                                          next_c, next_c, true, kind) == LNV_OK) {
                    st->caret_visible = true;
                    if (lnv_wta_ensure_caret_visible_(self->ui, n, st)) {
                        lnv_te_arm_blink_(self, ro);
                        lnv_wta_update_ime_rect_(self);
                        lnv_wta_sync_events_(self->ui, self->node, true, true);
                    }
                }
            }
            if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        bool shift = (mods & LNV_MOD_SHIFT) != 0u;
        bool primary = lnv_te_is_primary_mod_(mods);
        bool word_mod = lnv_te_is_word_mod_(mods);
        bool line_mod = lnv_te_is_line_mod_(mods);
        bool doc_mod = lnv_te_is_doc_mod_(mods);
        size_t s, e;
        lnv_te_selection_bounds_(st->caret, st->anchor, &s, &e);

        if (lnv_te_is_context_menu_key_(k, mods)) {
            LnvRect cr = lnv_wta_text_rect_(self->ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            LnvRect caret_doc = lnv_rect(0.0f, 0.0f, 1.5f, lnv_wta_line_height_px_(self->ui, n));
            uint32_t cli = lnv_wta_line_for_offset_(st, st->caret);
            float cx, cy;
            LnvVec2 vp_pt;
            (void)lnv_wta_caret_geom_in_line_(self->ui, n, st, cli, cr, &caret_doc, NULL, NULL, NULL);
            cx = caret_doc.x - st->scroll_x;
            cy = (float)((double)caret_doc.y - st->scroll_y) + caret_doc.h;
            if (cx < 0.0f) cx = 0.0f;
            if (cx > cr.w) cx = cr.w;
            if (cy < 0.0f) cy = 0.0f;
            if (cy > cr.h) cy = cr.h;
            LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
            vp_pt = lnv_vec2(wb.x + cr.x + cx, wb.y + cr.y + cy);
            (void)lnv_te_ctx_menu_open_(self->ui, self->node, &st->ctx_menu, vp_pt,
                                        e > s, true, ro, st->len > 0u, lnv_wta_menu_action_);
            return true;
        }

        if (k == LNV_KEY_ESCAPE && st->preedit.len > 0u) {
            lnv_te_preedit_clear_(&st->preedit);
            st->doc_ver++;
            lnv_wta_invalidate_vis_cache_(st);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
            return true;
        }
        if (k == LNV_KEY_TAB) {
            if (!lnv_te_prop_bool_(self->ui, n, LNV_PROP_ACCEPT_TAB)) return false;
            if (!ro) {
                bool full = false;
                uint32_t max_cps = lnv_wta_remaining_cps_(self->ui, n, st, (uint32_t)s, (uint32_t)e, &full);
                (void)max_cps;
                if (!full || e > s) {
                    const char *ins = full ? "" : "\t";
                    size_t ilen = full ? 0u : 1u;
                    uint32_t nc = (uint32_t)s + (uint32_t)ilen;
                    if (lnv_wta_apply_splice_(self->ui, st, s, e, ins, ilen, nc, nc, true,
                                              LNV_TE_EDIT_OTHER) == LNV_OK) {
                        if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
                        lnv_wta_update_ime_rect_(self);
                        lnv_wta_sync_events_(self->ui, self->node, true, true);
                    }
                }
            }
            return true;
        }
        if (primary) {
            if (k == (LnvKey)'a' || k == (LnvKey)'A') {
                st->anchor = 0u;
                st->caret = (uint32_t)st->len;
                st->has_preferred_x = false;
                lnv_wta_update_ime_rect_(self);
                lnv_wta_sync_events_(self->ui, self->node, false, true);
                return true;
            }
            if ((k == (LnvKey)'c' || k == (LnvKey)'C') && e > s) {
                size_t slen = e - s;
                char *tmp = (char *)lnv_alloc(self->ui->alloc, slen + 1u, 1u);
                if (tmp != NULL) {
                    lnv_wta_copy_range_(st, s, slen, tmp);
                    tmp[slen] = '\0';
                    lnv_te_clipboard_copy_(self->ui, tmp, slen);
                    lnv_free(self->ui->alloc, tmp, slen + 1u, 1u);
                }
                return true;
            }
            if ((k == (LnvKey)'x' || k == (LnvKey)'X') && e > s && !ro) {
                size_t slen = e - s;
                char *tmp = (char *)lnv_alloc(self->ui->alloc, slen + 1u, 1u);
                if (tmp != NULL) {
                    lnv_wta_copy_range_(st, s, slen, tmp);
                    tmp[slen] = '\0';
                    lnv_te_clipboard_copy_(self->ui, tmp, slen);
                    lnv_free(self->ui->alloc, tmp, slen + 1u, 1u);
                }
                if (lnv_wta_apply_splice_(self->ui, st, s, e, "", 0u, (uint32_t)s, (uint32_t)s, true,
                                          LNV_TE_EDIT_OTHER) == LNV_OK) {
                    if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
                    lnv_wta_update_ime_rect_(self);
                    lnv_wta_sync_events_(self->ui, self->node, true, true);
                }
                return true;
            }
            if ((k == (LnvKey)'v' || k == (LnvKey)'V') && !ro) {
                lnv_wta_menu_action_(self->ui, self->node, LNV_TE_MENU_PASTE);
                return true;
            }
            if ((k == (LnvKey)'z' || k == (LnvKey)'Z') && !shift && !ro) {
                (void)lnv_text_area_undo(self->ui, self->node);
                return true;
            }
            if ((((k == (LnvKey)'z' || k == (LnvKey)'Z') && shift) || k == (LnvKey)'y' || k == (LnvKey)'Y') && !ro) {
                (void)lnv_text_area_redo(self->ui, self->node);
                return true;
            }
        }
        if (k == LNV_KEY_BACKSPACE && !ro) {
            LnvTeEditKind_ kind = (s == e && !word_mod) ? LNV_TE_EDIT_DELETE_BACK : LNV_TE_EDIT_OTHER;
            if (s == e && s > 0u) s = lnv_wta_step_grapheme_(st, s, false, word_mod);
            if (e > s && lnv_wta_apply_splice_(self->ui, st, s, e, "", 0u, (uint32_t)s, (uint32_t)s, true,
                                               kind) == LNV_OK) {
                st->caret_visible = true;
                if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
                lnv_te_arm_blink_(self, ro);
                lnv_wta_update_ime_rect_(self);
                lnv_wta_sync_events_(self->ui, self->node, true, true);
            }
            return true;
        }
        if (k == LNV_KEY_DELETE && !ro) {
            LnvTeEditKind_ kind = (s == e && !word_mod) ? LNV_TE_EDIT_DELETE_FWD : LNV_TE_EDIT_OTHER;
            if (s == e && e < st->len) e = lnv_wta_step_grapheme_(st, e, true, word_mod);
            if (e > s && lnv_wta_apply_splice_(self->ui, st, s, e, "", 0u, (uint32_t)s, (uint32_t)s, true,
                                               kind) == LNV_OK) {
                st->caret_visible = true;
                if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
                lnv_te_arm_blink_(self, ro);
                lnv_wta_update_ime_rect_(self);
                lnv_wta_sync_events_(self->ui, self->node, true, true);
            }
            return true;
        }
        if (k == LNV_KEY_RETURN && !ro) {
            bool full = false;
            (void)lnv_wta_remaining_cps_(self->ui, n, st, (uint32_t)s, (uint32_t)e, &full);
            if (!full || e > s) {
                const char *ins = full ? "" : "\n";
                size_t ilen = full ? 0u : 1u;
                uint32_t nc = (uint32_t)s + (uint32_t)ilen;
                if (lnv_wta_apply_splice_(self->ui, st, s, e, ins, ilen, nc, nc, true,
                                          LNV_TE_EDIT_OTHER) == LNV_OK) {
                    st->caret_visible = true;
                    if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
                    lnv_te_arm_blink_(self, ro);
                    lnv_wta_update_ime_rect_(self);
                    lnv_wta_sync_events_(self->ui, self->node, true, true);
                }
            }
            return true;
        }
        if (k == LNV_KEY_LEFT || k == LNV_KEY_RIGHT) {
            if (line_mod) {
                lnv_wta_move_visual_line_edge_(self->ui, n, st, k == LNV_KEY_RIGHT);
            } else {
                uint32_t next;
                if (!shift && e > s) {
                    next = (uint32_t)(k == LNV_KEY_LEFT ? s : e);
                } else {
                    next = (uint32_t)lnv_wta_step_grapheme_(st, st->caret, k == LNV_KEY_RIGHT, word_mod);
                }
                st->caret = next;
                st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            }
            st->undo_break = true;
            if (!shift) st->anchor = st->caret;
            st->has_preferred_x = false;
            st->caret_visible = true;
            if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
            lnv_te_arm_blink_(self, ro);
            lnv_wta_update_ime_rect_(self);
            lnv_wta_sync_events_(self->ui, self->node, false, true);
            return true;
        }
        if (k == LNV_KEY_UP || k == LNV_KEY_DOWN || k == LNV_KEY_PAGEUP || k == LNV_KEY_PAGEDOWN) {
            st->undo_break = true;
            if (doc_mod && (k == LNV_KEY_UP || k == LNV_KEY_DOWN)) {
                st->caret = (k == LNV_KEY_UP) ? 0u : (uint32_t)st->len;
                st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
                if (!shift) st->anchor = st->caret;
                st->has_preferred_x = false;
            } else {
                LnvRect cr = lnv_wta_text_rect_(self->ui, n, n->layout.bounds);
                float est_lh = lnv_wta_line_height_px_(self->ui, n);
                int32_t step = 1;
                if (k == LNV_KEY_PAGEUP || k == LNV_KEY_PAGEDOWN) {
                    float page_f = cr.h > est_lh ? floorf(cr.h / est_lh) : 1.0f;
                    step = (isfinite(page_f) && page_f >= 1.0f && page_f < 10000.0f) ? (int32_t)page_f : 1;
                }
                if (k == LNV_KEY_UP || k == LNV_KEY_PAGEUP) step = -step;
                lnv_wta_move_vertical_(self->ui, n, st, step, shift);
            }
            st->caret_visible = true;
            if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
            lnv_te_arm_blink_(self, ro);
            lnv_wta_update_ime_rect_(self);
            lnv_wta_sync_events_(self->ui, self->node, false, true);
            return true;
        }
        if (k == LNV_KEY_HOME || k == LNV_KEY_END) {
            st->undo_break = true;
            if (doc_mod) {
                st->caret = (k == LNV_KEY_HOME) ? 0u : (uint32_t)st->len;
                st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            } else {
                lnv_wta_move_visual_line_edge_(self->ui, n, st, k == LNV_KEY_END);
            }
            if (!shift) st->anchor = st->caret;
            st->has_preferred_x = false;
            st->caret_visible = true;
            if (!lnv_wta_ensure_caret_visible_(self->ui, n, st)) return true;
            lnv_te_arm_blink_(self, ro);
            lnv_wta_update_ime_rect_(self);
            lnv_wta_sync_events_(self->ui, self->node, false, true);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL) {
        /* Lines mean lines here, whatever their height. */
        float line = (event->input->u.pointer.wheel_flags & LNV_WHEEL_PRECISE) != 0u ? 1.0f :
                     lnv_wta_line_height_px_(self->ui, n) / 16.0f;
        LnvVec2 view = lnv_uiscroll_wheel_view_(self->ui, n);
        LnvVec2 wheel = lnv_uiev_wheel_delta_(event->input, lnv_vec2(view.x, view.y / line));
        return lnv_uiscroll_add_(self->ui, self->node, lnv_vec2(wheel.x, wheel.y * line), event->input);
    }

    return false;
}

static void lnv_wta_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    out->role = LNV_ROLE_TEXT_AREA;
    if (n != NULL && st != NULL && st->len <= LNV_UI_MAX_STRING_BYTES) {
        if (lnv_wta_ensure_snapshot_(self->ui, st) == LNV_OK && st->snapshot != NULL) {
            out->value_text = st->snapshot;
        }
    }
    if (n != NULL && lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY)) {
        out->states |= LNV_SEM_STATE_READ_ONLY;
    }
}

static void lnv_wta_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return;
    if (prop == LNV_PROP_TEXT) {
        size_t slen = 0u;
        const char *s;
        int32_t max_len;
        char *clean = NULL;
        size_t clean_len = 0u;
        LnvResult r = LNV_OK;
        if (st->internal_text_write) {
            st->internal_text_write = false;
            return;
        }
        s = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &slen);
        max_len = lnv_te_prop_int_(self->ui, n, LNV_PROP_MAX_LENGTH, 0);
        if (slen > 0u) { /* an empty text needs no memory */
            r = lnv_te_sanitize_utf8_alloc_(self->ui->alloc, s, slen, max_len > 0 ? (uint32_t)max_len : 0u,
                                            LNV_TEXT_AREA_MAX_BYTES, false, &clean, &clean_len);
        }
        if (r == LNV_OK) {
            /* The caret and the selection stay as far as the new text goes, like in TextField. */
            r = lnv_wta_apply_splice_(self->ui, st, 0u, st->len, clean != NULL ? clean : "", clean_len,
                                      (uint32_t)lnv_te_clamp_utf8_boundary_(clean, clean_len, st->caret),
                                      (uint32_t)lnv_te_clamp_utf8_boundary_(clean, clean_len, st->anchor),
                                      false, LNV_TE_EDIT_OTHER);
            if (r == LNV_OK) {
                lnv_wta_clear_undo_(self->ui->alloc, st);
                lnv_te_preedit_clear_(&st->preedit);
                st->prop_text_stale = false;
                st->prop_sync_over_limit_warned = false;
                st->has_preferred_x = false;
                lnv_wta_clamp_scroll_(self->ui, n, st);
                if (self->ui->focused_node.id == self->node.id) {
                    self->ui->focus_edit_version++;
                    lnv_wta_update_ime_rect_(self);
                }
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
            }
            if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
        }
        self->ui->prop_refused = r;
    } else if (prop == LNV_PROP_AUTOCORRECT) {
        if (self->ui->focused_node.id == self->node.id) lnv_wta_update_ime_rect_(self);
    } else if (prop == LNV_PROP_WORD_WRAP || prop == LNV_PROP_LINE_HEIGHT || prop == LNV_PROP_TAB_SIZE) {
        lnv_wta_heights_clear_(st);
        lnv_wta_invalidate_vis_cache_(st);
        lnv_wta_clamp_scroll_(self->ui, n, st);
    } else if (prop == LNV_PROP_CONTENT_INSETS) {
        lnv_wta_clamp_scroll_(self->ui, n, st);
    }
}

static LnvResult lnv_wta_sem_unit_range_(const LnvWidgetSelf *self, uint32_t sub_id,
                                         uint32_t unit, uint32_t byte_offset,
                                         uint32_t *out_start_byte, uint32_t *out_end_byte)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    uint32_t li, ls, le;
    (void)sub_id;
    if (n == NULL || st == NULL || !lnv_wta_is_cp_boundary_(st, byte_offset)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (st->len == 0u) {
        *out_start_byte = 0u;
        *out_end_byte = 0u;
        return LNV_OK;
    }
    {
        uint32_t probe = (byte_offset == (uint32_t)st->len) ? (byte_offset - 1u) : byte_offset;
        li = lnv_wta_line_for_offset_(st, probe);
        ls = lnv_wta_line_start_at_(st, li);
        le = lnv_wta_line_end_incl_nl_(st, li);
        if (unit == 0u) {
            LnvRect cr = lnv_wta_text_rect_(self->ui, n, n->layout.bounds);
            const LnvWtaVisLine_ *vl = lnv_wta_acquire_layout_(self->ui, n, st, li, cr.w, false, NULL);
            if (vl != NULL && vl->layout != NULL) {
                LnvTextMetrics tm;
                bool has_pre = false;
                uint32_t pre_off = 0u, sel_hi = 0u, lb_s = 0u, lb_e = 0u, line_len, pre_len, ri;
                uint32_t raw_rel = byte_offset >= ls ? (byte_offset - ls) : 0u;
                uint32_t vis_rel;
                lnv_wta_line_bounds_(st, li, &lb_s, &lb_e);
                line_len = lb_e - lb_s;
                (void)lnv_wta_preedit_range_on_line_(st, lb_s, lb_e, &has_pre, &pre_off, &sel_hi);
                pre_len = has_pre ? (uint32_t)st->preedit.len : 0u;
                vis_rel = (uint32_t)lnv_wta_raw_to_vis_line_off_(raw_rel, has_pre, pre_off, sel_hi, pre_len);
                lnv_text_layout_metrics(vl->layout, &tm);
                for (ri = 0u; ri < tm.line_count; ++ri) {
                    LnvTextLine tl;
                    if (lnv_text_layout_line(vl->layout, ri, &tl)) {
                        if (vis_rel >= tl.start && (vis_rel < tl.end || ri + 1u == tm.line_count)) {
                            size_t r0 = lnv_wta_vis_to_raw_line_off_(tl.start, line_len, has_pre, pre_off, sel_hi, pre_len);
                            size_t r1 = lnv_wta_vis_to_raw_line_off_(tl.end, line_len, has_pre, pre_off, sel_hi, pre_len);
                            *out_start_byte = ls + (uint32_t)r0;
                            *out_end_byte = (ri + 1u == tm.line_count) ? le : (ls + (uint32_t)r1);
                            return LNV_OK;
                        }
                    }
                }
            }
        }
        *out_start_byte = ls;
        *out_end_byte = le;
    }
    return LNV_OK;
}

static LnvResult lnv_wta_sem_rects_(const LnvWidgetSelf *self, uint32_t sub_id,
                                    uint32_t start_byte, uint32_t end_byte,
                                    LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    LnvRect cr, view;
    float est_lh;
    uint32_t l0, l1, li, total = 0u;
    (void)sub_id;
    if (n == NULL || st == NULL || start_byte > end_byte ||
        !lnv_wta_is_cp_boundary_(st, start_byte) ||
        !lnv_wta_is_cp_boundary_(st, end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    cr = lnv_wta_text_rect_(self->ui, n, lnv_node_window_bounds(self->ui, self->node));
    view = lnv_wta_view_rect_(self->ui, n, lnv_node_window_bounds(self->ui, self->node));
    if (start_byte == end_byte || cr.w <= 0.0f || view.h <= 0.0f) {
        *out_total = 0u;
        return LNV_OK;
    }
    est_lh = lnv_wta_line_height_px_(self->ui, n);
    l0 = lnv_wta_line_for_offset_(st, start_byte);
    l1 = lnv_wta_line_for_offset_(st, end_byte > 0u ? end_byte - 1u : 0u);
    {
        double doc_y = 0.0;
        uint32_t vis_li = lnv_wta_line_at_y_(st, est_lh, st->scroll_y - (double)(cr.y - view.y), &doc_y);
        if (vis_li > l0) {
            l0 = vis_li;
        } else {
            doc_y = lnv_wta_line_y_(st, est_lh, l0);
        }
        for (li = l0; li <= l1; ++li) {
            double top_y = (double)cr.y + (doc_y - st->scroll_y);
            float lh_est = lnv_wta_height_lookup_(st, li, est_lh);
            double est_next_y = top_y + (double)lh_est;
            float lh_actual = lh_est;
            const LnvWtaVisLine_ *vl;
            uint32_t ls = 0u, le = 0u;
            bool has_pre = false;
            uint32_t pre_off = 0u, sel_hi = 0u, pre_len = 0u;
            st->sem_rect_iters_for_test++;
            /* Skip offscreen lines BEFORE shaping/acquiring layout (43#9). */
            if (est_next_y <= (double)view.y) {
                doc_y += (double)lh_est;
                continue;
            }
            if (top_y >= (double)(view.y + view.h)) break;
            vl = lnv_wta_acquire_layout_(self->ui, n, st, li, cr.w, false, &lh_actual);
            lnv_wta_line_bounds_(st, li, &ls, &le);
            if (top_y + (double)lh_actual <= (double)view.y || top_y >= (double)(view.y + view.h)) {
                doc_y += (double)lh_actual;
                continue;
            }
            doc_y += (double)lh_actual;
        if (vl != NULL && vl->layout != NULL && le > ls) {
            size_t raw_os = start_byte > ls ? (size_t)(start_byte - ls) : 0u;
            size_t raw_oe = end_byte < le ? (size_t)(end_byte - ls) : (size_t)(le - ls);
            size_t os, oe;
            LnvRect srects[8];
            LnvRect *rptr = srects;
            LnvRect *heap_r = NULL;
            uint32_t alloc_cap = 0u, ri, cnt;
            (void)lnv_wta_preedit_range_on_line_(st, ls, le, &has_pre, &pre_off, &sel_hi);
            if (has_pre) pre_len = (uint32_t)st->preedit.len;
            os = lnv_wta_raw_to_vis_line_off_(raw_os, has_pre, pre_off, sel_hi, pre_len);
            oe = lnv_wta_raw_to_vis_line_off_(raw_oe, has_pre, pre_off, sel_hi, pre_len);
            cnt = lnv_text_layout_selection_rects(vl->layout, os, oe, srects, 8u);
            if (cnt > 8u) {
                size_t bytes = 0u;
                if (!lnv_mul_overflow_size((size_t)cnt, sizeof(LnvRect), &bytes)) {
                    heap_r = (LnvRect *)lnv_alloc(self->ui->alloc, bytes, LNV_ALIGNOF(LnvRect));
                }
                if (heap_r != NULL) {
                    alloc_cap = cnt;
                    cnt = lnv_text_layout_selection_rects(vl->layout, os, oe, heap_r, alloc_cap);
                    if (cnt > alloc_cap) cnt = alloc_cap;
                    rptr = heap_r;
                } else {
                    cnt = 8u;
                }
            }
            for (ri = 0u; ri < cnt; ++ri) {
                LnvRect rr = rptr[ri];
                float y0 = (float)top_y + rr.y;
                float y1 = y0 + rr.h;
                if (y1 <= view.y || y0 >= view.y + view.h) continue;
                if (y0 < view.y) y0 = view.y;
                if (y1 > view.y + view.h) y1 = view.y + view.h;
                if (total < max_rects && out_rects != NULL) {
                    out_rects[total] = lnv_rect(cr.x - st->scroll_x + rr.x, y0, fmaxf(1.0f, rr.w), y1 - y0);
                }
                ++total;
            }
            if (heap_r != NULL) {
                lnv_free(self->ui->alloc, heap_r, (size_t)alloc_cap * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
            }
        } else {
            float y0 = (float)top_y;
            float y1 = y0 + lh_actual;
            if (y0 < view.y) y0 = view.y;
            if (y1 > view.y + view.h) y1 = view.y + view.h;
            if (total < max_rects && out_rects != NULL) {
                out_rects[total] = lnv_rect(cr.x, y0, cr.w, y1 - y0);
            }
            ++total;
        }
        }
    }
    *out_total = total;
    return LNV_OK;
}

static LnvResult lnv_wta_sem_hit_test_(const LnvWidgetSelf *self, uint32_t sub_id,
                                       LnvVec2 point_dip, uint32_t *out_byte_offset)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    LnvRect cr;
    (void)sub_id;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    cr = lnv_wta_text_rect_(self->ui, n, lnv_node_window_bounds(self->ui, self->node));
    if (st->len == 0u || cr.w <= 0.0f || n->layout.bounds.h <= 0.0f) {
        *out_byte_offset = 0u;
        return LNV_OK;
    }
    *out_byte_offset = lnv_wta_hit_test_local_(self->ui, n, st, cr, point_dip, NULL);
    return LNV_OK;
}

/* ==== Public C API (ui_pro.h) ================================================================ */

static LnvResult lnv_wta_resolve_(const LnvUi *ui, LnvNode node, LnvUiTextAreaState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    cls = lnv_uireg_class_by_id_(ui, n->widget_id);
    if (cls == NULL || n->widget_id != LNV_WIDGET_TEXT_AREA || n->widget_state == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_st = (LnvUiTextAreaState_ *)n->widget_state;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

/* The same for a function that changes something. */
static LnvResult lnv_wta_resolve_mutable_(LnvUi *ui, LnvNode node, const char *fn,
                                          LnvUiTextAreaState_ **out_st, const LnvUiNode_ **out_n)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, fn);
    return r == LNV_OK ? lnv_wta_resolve_(ui, node, out_st, out_n) : r;
}

LnvResult lnv_text_area_set_text(LnvUi *ui, LnvNode node, const char *utf8, size_t len)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    char *clean = NULL;
    size_t clean_len = 0u;
    int32_t max_len;
    LnvResult r;
    if (utf8 == NULL && len > 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_mutable_(ui, node, "lnv_text_area_set_text", &st, &n);
    if (r != LNV_OK) return r;
    max_len = lnv_te_prop_int_(ui, n, LNV_PROP_MAX_LENGTH, 0);
    r = lnv_te_sanitize_utf8_alloc_(ui->alloc, utf8 != NULL ? utf8 : "", len,
                                    max_len > 0 ? (uint32_t)max_len : 0u,
                                    LNV_TEXT_AREA_MAX_BYTES, false, &clean, &clean_len);
    if (r != LNV_OK) return r;
    r = lnv_wta_apply_splice_(ui, st, 0u, st->len, clean, clean_len, 0u, 0u, false, LNV_TE_EDIT_OTHER);
    lnv_free(ui->alloc, clean, clean_len + 1u, 1u);
    if (r == LNV_OK) {
        lnv_wta_clear_undo_(ui->alloc, st);
        lnv_te_preedit_clear_(&st->preedit);
        st->prop_sync_over_limit_warned = false;
        st->scroll_y = 0.0;
        st->scroll_x = 0.0f;
        lnv_wta_widths_clear_(st);
        if (ui->focused_node.id == node.id) {
            ui->focus_edit_version++;
        }
        lnv_wta_update_ime_for_(ui, node);
        lnv_wta_sync_events_(ui, node, true, true);
    }
    return r;
}

LnvResult lnv_text_area_byte_length(const LnvUi *ui, LnvNode node, size_t *out_len)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r;
    if (out_len == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    *out_len = st->len;
    return LNV_OK;
}

LnvResult lnv_text_area_get_text(const LnvUi *ui, LnvNode node, size_t byte_offset,
                                 char *out_buf, size_t buf_cap, size_t *out_written)
{
    LnvUiTextAreaState_ *st = NULL;
    size_t avail, copy_len;
    bool truncated = false;
    LnvResult r;
    if (out_written != NULL) *out_written = 0u;
    if (buf_cap > 0u && out_buf == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (byte_offset > st->len) return LNV_ERR_INVALID_ARGUMENT;
    if (buf_cap == 0u || out_buf == NULL) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    avail = st->len - byte_offset;
    copy_len = avail;
    if (copy_len > buf_cap - 1u) {
        copy_len = buf_cap - 1u;
        while (copy_len > 0u && !lnv_wta_is_cp_boundary_(st, byte_offset + copy_len)) {
            copy_len--;
        }
        truncated = true;
    }
    if (copy_len > 0u) {
        lnv_wta_copy_range_(st, byte_offset, copy_len, out_buf);
    }
    out_buf[copy_len] = '\0';
    if (out_written != NULL) *out_written = copy_len;
    return truncated ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
}

LnvResult lnv_text_area_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range)
{
    LnvUiTextAreaState_ *st = NULL;
    size_t lo, hi;
    LnvResult r;
    if (out_range == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
    out_range->start_byte = (uint32_t)lo;
    out_range->end_byte = (uint32_t)hi;
    return LNV_OK;
}

LnvResult lnv_text_area_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r = lnv_wta_resolve_mutable_(ui, node, "lnv_text_area_set_selection", &st, NULL);
    if (r != LNV_OK) return r;
    if (range.start_byte == UINT32_MAX) range.start_byte = (uint32_t)st->len;
    if (range.end_byte == UINT32_MAX) range.end_byte = (uint32_t)st->len;
    if (range.start_byte > range.end_byte ||
        !lnv_wta_is_cp_boundary_(st, range.start_byte) ||
        !lnv_wta_is_cp_boundary_(st, range.end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (st->preedit.len > 0u) {
        lnv_te_preedit_clear_(&st->preedit);
        st->doc_ver++;
        lnv_wta_invalidate_vis_cache_(st);
    }
    st->anchor = range.start_byte;
    st->caret = range.end_byte;
    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    st->undo_break = true;
    st->has_preferred_x = false;
    lnv_wta_update_ime_for_(ui, node);
    lnv_wta_sync_events_(ui, node, false, true);
    return LNV_OK;
}

LnvResult lnv_text_area_replace_range(LnvUi *ui, LnvNode node, LnvTextRange range,
                                      const char *utf8, size_t len)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    char *clean = NULL;
    size_t clean_len = 0u;
    bool full = false;
    uint32_t max_cps, next_c;
    LnvResult r;
    if (utf8 == NULL && len > 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_mutable_(ui, node, "lnv_text_area_replace_range", &st, &n);
    if (r != LNV_OK) return r;
    if (range.start_byte > range.end_byte ||
        !lnv_wta_is_cp_boundary_(st, range.start_byte) ||
        !lnv_wta_is_cp_boundary_(st, range.end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    max_cps = lnv_wta_remaining_cps_(ui, n, st, range.start_byte, range.end_byte, &full);
    if (full) {
        clean = (char *)lnv_alloc(ui->alloc, 1u, 1u);
        if (clean == NULL) return LNV_ERR_OUT_OF_MEMORY;
        clean[0] = '\0';
        clean_len = 0u;
    } else {
        r = lnv_te_sanitize_utf8_alloc_(ui->alloc, utf8 != NULL ? utf8 : "", len, max_cps,
                                        LNV_TEXT_AREA_MAX_BYTES, false, &clean, &clean_len);
        if (r != LNV_OK) return r;
    }
    next_c = range.start_byte + (uint32_t)clean_len;
    if (range.start_byte == range.end_byte && clean_len == 0u) {
        bool had_pre = (st->preedit.len > 0u);
        lnv_te_preedit_clear_(&st->preedit);
        lnv_free(ui->alloc, clean, clean_len + 1u, 1u);
        if (had_pre) {
            st->doc_ver++;
            lnv_wta_invalidate_vis_cache_(st);
            lnv_wta_update_ime_for_(ui, node);
            lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        }
        return LNV_OK;
    }
    lnv_te_preedit_clear_(&st->preedit);
    r = lnv_wta_apply_splice_(ui, st, range.start_byte, range.end_byte,
                              clean, clean_len, next_c, next_c, true, LNV_TE_EDIT_OTHER);
    lnv_free(ui->alloc, clean, clean_len + 1u, 1u);
    if (r == LNV_OK) {
        lnv_wta_update_ime_for_(ui, node);
        lnv_wta_sync_events_(ui, node, true, true);
    }
    return r;
}

LnvResult lnv_text_area_scroll_to_line(LnvUi *ui, LnvNode node, uint32_t line_index)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    float est_lh;
    LnvResult r = lnv_wta_resolve_mutable_(ui, node, "lnv_text_area_scroll_to_line", &st, &n);
    if (r != LNV_OK) return r;
    if (line_index >= st->line_count) return LNV_ERR_INVALID_ARGUMENT;
    est_lh = lnv_wta_line_height_px_(ui, n);
    (void)lnv_wta_scroll_to_(ui, node, n, st, st->scroll_x, lnv_wta_line_y_(st, est_lh, line_index), true);
    return LNV_OK;
}

LnvResult lnv_text_area_undo(LnvUi *ui, LnvNode node)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wta_resolve_mutable_(ui, node, "lnv_text_area_undo", &st, &n);
    if (r != LNV_OK) return r;
    if (st->undo_pos == 0u) return LNV_OK;
    lnv_te_preedit_clear_(&st->preedit);
    while (st->undo_pos > 0u) {
        const LnvWtaUndoEntry_ *e = &st->undo[st->undo_pos - 1u];
        const bool cont = e->group_cont;
        r = lnv_wta_apply_splice_(ui, st, e->pos, e->pos + e->new_len,
                                  e->old_text, e->old_len, e->before_caret, e->before_anchor, false,
                                  LNV_TE_EDIT_OTHER);
        if (r != LNV_OK) return r;
        --st->undo_pos;
        if (!cont) break;
    }
    st->undo_break = true;
    if (!lnv_wta_ensure_caret_visible_(ui, n, st)) return LNV_OK;
    lnv_wta_update_ime_for_(ui, node);
    lnv_wta_sync_events_(ui, node, true, true);
    return LNV_OK;
}

LnvResult lnv_text_area_redo(LnvUi *ui, LnvNode node)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    LnvResult r = lnv_wta_resolve_mutable_(ui, node, "lnv_text_area_redo", &st, &n);
    if (r != LNV_OK) return r;
    if (st->undo_pos >= st->undo_count) return LNV_OK;
    lnv_te_preedit_clear_(&st->preedit);
    while (st->undo_pos < st->undo_count) {
        const LnvWtaUndoEntry_ *e = &st->undo[st->undo_pos];
        r = lnv_wta_apply_splice_(ui, st, e->pos, e->pos + e->old_len,
                                  e->new_text, e->new_len, e->after_caret, e->after_anchor, false,
                                  LNV_TE_EDIT_OTHER);
        if (r != LNV_OK) return r;
        ++st->undo_pos;
        if (st->undo_pos >= st->undo_count || !st->undo[st->undo_pos].group_cont) break;
    }
    st->undo_break = true;
    if (!lnv_wta_ensure_caret_visible_(ui, n, st)) return LNV_OK;
    lnv_wta_update_ime_for_(ui, node);
    lnv_wta_sync_events_(ui, node, true, true);
    return LNV_OK;
}

LnvResult lnv_text_area_set_undo_budget_for_test_(LnvUi *ui, LnvNode node, size_t max_bytes)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    st->undo_byte_limit = max_bytes > 0u ? max_bytes : LNV_WTA_MAX_UNDO_BYTES;
    return LNV_OK;
}

LnvResult lnv_text_area_verify_for_test_(const LnvUi *ui, LnvNode node)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r = lnv_wta_resolve_(ui, node, &st, NULL);
    uint32_t expected_lines = 1u;
    size_t i;
    if (r != LNV_OK) return r;

    if (st->buf == NULL || st->cap == 0u) return LNV_ERR_INVALID_DATA;
    if (st->gap_start > st->gap_end || st->gap_end > st->cap) return LNV_ERR_INVALID_DATA;
    if (st->len != st->gap_start + (st->cap - st->gap_end)) return LNV_ERR_INVALID_DATA;

    if (st->line_starts == NULL || st->line_cap == 0u) return LNV_ERR_INVALID_DATA;
    if (st->line_gap_start < 1u || st->line_gap_start > st->line_gap_end || st->line_gap_end > st->line_cap) {
        return LNV_ERR_INVALID_DATA;
    }
    if (st->line_count != st->line_gap_start + (st->line_cap - st->line_gap_end)) return LNV_ERR_INVALID_DATA;
    if (st->line_count < 1u || st->line_count > LNV_TEXT_AREA_MAX_LINES) return LNV_ERR_INVALID_DATA;

    if (st->caret > st->len || st->anchor > st->len) return LNV_ERR_INVALID_DATA;
    if (!lnv_wta_is_cp_boundary_(st, st->caret) || !lnv_wta_is_cp_boundary_(st, st->anchor)) {
        return LNV_ERR_INVALID_DATA;
    }

    if (lnv_wta_line_start_at_(st, 0u) != 0u) return LNV_ERR_INVALID_DATA;
    for (i = 0u; i < st->len; ++i) {
        if (lnv_wta_byte_at_(st, i) == '\n') {
            if (expected_lines >= st->line_count) return LNV_ERR_INVALID_DATA;
            if (lnv_wta_line_start_at_(st, expected_lines) != (uint32_t)(i + 1u)) {
                return LNV_ERR_INVALID_DATA;
            }
            ++expected_lines;
        }
    }
    if (expected_lines != st->line_count) return LNV_ERR_INVALID_DATA;
    if (st->cp_count_valid) {
        size_t scanned_cps = 0u;
        for (i = 0u; i < st->len; ++i) {
            if ((((uint8_t)lnv_wta_byte_at_(st, i)) & 0xC0u) != 0x80u) ++scanned_cps;
        }
        if (scanned_cps != st->cp_count) return LNV_ERR_INVALID_DATA;
    }
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static LnvResult lnv_wta_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)self->state;
    size_t lo, hi;
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL || st == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
    if (lo > st->len) lo = st->len;
    if (hi > st->len) hi = st->len;
    io_info->text_sel_start = (uint32_t)lo;
    io_info->text_sel_end = (uint32_t)hi;
    io_info->has_text_selection = true;
    {
        float est_lh = lnv_wta_line_height_px_(self->ui, n);
        double total_h = lnv_wta_total_height_(st, est_lh);
        double max_sy = lnv_wta_max_scroll_y_(self->ui, n, st);
        double vp_h = (double)lnv_wta_text_rect_(self->ui, n, n->layout.bounds).h;
        if (max_sy > 0.0) {
            double pct = (st->scroll_y / max_sy) * 100.0;
            double vp_p = (vp_h > 0.0 && total_h > 0.0) ? ((vp_h / total_h) * 100.0) : 100.0;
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
        io_info->scroll_h_percent = -1.0f;
        io_info->scroll_h_view_percent = 100.0f;
    }
    return LNV_OK;
}

static LnvResult lnv_wta_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    if (action == LNV_SEM_ACTION_SET_VALUE) {
        if (lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY)) return LNV_ERR_PRECONDITION;
        if (arg == NULL || arg->type != LNV_VALUE_STRING) return LNV_ERR_INVALID_ARGUMENT;
        return lnv_text_area_set_text(self->ui, self->node, arg->u.str.ptr != NULL ? arg->u.str.ptr : "", arg->u.str.len);
    }
    if (action == LNV_SEM_ACTION_SCROLL) {
        double max_sy, pct;
        if (arg == NULL || arg->type != LNV_VALUE_POINT || !isfinite(arg->u.vec2.y)) return LNV_ERR_INVALID_ARGUMENT;
        if (arg->u.vec2.y < 0.0f) return LNV_OK;
        pct = arg->u.vec2.y > 100.0f ? 100.0 : (double)arg->u.vec2.y;
        max_sy = lnv_wta_max_scroll_y_(self->ui, n, st);
        (void)lnv_wta_scroll_to_(self->ui, self->node, n, st, st->scroll_x, (pct * 0.01) * max_sy, true);
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

static const LnvWidgetCallbacks lnv_cb_text_area_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wta_init_, lnv_wta_fini_, lnv_wta_measure_, lnv_wta_arrange_, lnv_wta_draw_,
    lnv_wta_event_, lnv_wta_semantics_, lnv_wta_prop_changed_, NULL,
    NULL, lnv_wta_sem_info_, lnv_wta_sem_action_, NULL, NULL,
    lnv_wta_sem_unit_range_, lnv_wta_sem_rects_, lnv_wta_sem_hit_test_, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL,
};

static void lnv_wta_scroll_bars_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollBars_ *out)
{
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)n->widget_state;
    LnvRect text = lnv_wta_text_rect_(ui, n, n->layout.bounds);
    LnvRect box = lnv_uiscroll_inside_(lnv_rect(1.0f, 1.0f, fmaxf(0.0f, n->layout.bounds.w - 2.0f),
                                                fmaxf(0.0f, n->layout.bounds.h - 2.0f)),
                                       lnv_uiscroll_insets_(ui, n));
    LnvUiScrollRange_ range;
    memset(&range, 0, sizeof(range));
    lnv_wta_scroll_range_(ui, n, &range);
    out->overlay = lnv_uisb_overlay_(ui, n, true);
    out->outline = lnv_wta_radii_(ui, n);
    out->area[0] = box;
    out->area[1] = box;
    out->area[0].w -= st->bar_space[1];
    out->area[1].h -= st->bar_space[0];
    out->view[0] = (double)fmaxf(0.0f, text.w - 4.0f);
    out->view[1] = (double)text.h;
    /* A bar with room of its own stays, or the text would be laid out again each time it comes and goes. */
    out->shown[0] = out->overlay ? !lnv_te_prop_bool_(ui, n, LNV_PROP_WORD_WRAP) &&
                                       lnv_uisb_wanted_(ui, n, range.back[0] + range.forward[0] > 0.5)
                                 : st->bar_space[0] > 0.0f;
    out->shown[1] = out->overlay ? lnv_uisb_wanted_(ui, n, range.back[1] + range.forward[1] > 0.5) : st->bar_space[1] > 0.0f;
}

static bool lnv_wta_leave_(const LnvWidgetSelf *self)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    lnv_te_ctx_menu_fini_(self->ui, &st->ctx_menu);
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_text_area_ = {false, NULL, NULL, NULL,
                                                       lnv_wta_scroll_range_, lnv_wta_scroll_by_,
                                                       NULL, lnv_wta_scroll_bars_, NULL, NULL, NULL, NULL, NULL, NULL,
                                                       NULL, lnv_wta_leave_};

/* ==== Dragging text (RFC-0040 §8.4) ========================================================== */

static size_t lnv_wta_drag_selected_(const LnvUi *ui, const LnvUiNode_ *n, size_t *out_lo)
{
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)n->widget_state;
    size_t hi;
    LNV_UNUSED(ui);
    lnv_te_selection_bounds_(st->caret, st->anchor, out_lo, &hi);
    return st->preedit.len > 0u ? 0u : hi - *out_lo;
}

/* Where the caret would be after a click there. While an input method composes, the caret has a place of its own. */
static size_t lnv_wta_drag_place_(LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvRect *out_caret)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)n->widget_state;
    const LnvRect cr = lnv_wta_text_rect_(ui, n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    const uint32_t caret = st->caret;
    const LnvTextAffinity affinity = st->affinity;
    LnvTextAffinity there = LNV_TEXT_AFFINITY_DOWNSTREAM;
    const uint32_t off = lnv_wta_hit_test_local_(ui, n, st, cr, at, &there);
    LnvWidgetSelf self;
    *out_caret = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    if (st->preedit.len > 0u) return off;
    self.ui = ui;
    self.node = n->self_handle;
    self.state = st;
    st->caret = off;
    st->affinity = there;
    *out_caret = lnv_wta_compute_caret_rect_(&self, n, st);
    st->caret = caret;
    st->affinity = affinity;
    return off;
}

static size_t lnv_wta_drag_read_(const LnvUi *ui, const LnvUiNode_ *n, size_t lo, char *out, size_t len)
{
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)n->widget_state;
    LNV_UNUSED(ui);
    if (lo > st->len) return 0u;
    if (len > st->len - lo) len = st->len - lo;
    if (out != NULL) lnv_wta_copy_range_(st, lo, len, out);
    return len;
}

/* Same-box drag move recorded as two paired small undo entries (delete + insert) so dragging across a long
 * document only consumes 2 * (len + 2) bytes of undo budget rather than twice the skipped gap (KI-2164). */
static LnvResult lnv_wta_apply_move_(LnvUi *ui, LnvUiTextAreaState_ *st, size_t lo, size_t hi,
                                     size_t dst, const char *text, size_t len)
{
    const size_t budget = st->undo_byte_limit > 0u ? st->undo_byte_limit : LNV_WTA_MAX_UNDO_BYTES;
    const size_t pair_bytes = (len + 2u) * 2u;
    const int64_t now_ns = ui->has_frame ? ui->frame.time_ns : 0;
    const uint32_t old_caret = st->caret, old_anchor = st->anchor;
    bool clear_undo = pair_bytes > budget || LNV_WTA_MAX_UNDO_STEPS < 2u;
    LnvWtaUndoEntry_ e[2];
    LnvWtaUndoEntry_ *new_arr = NULL;
    uint32_t new_cap = 0u, i;

    if (lo > hi || hi > st->len || len != hi - lo || dst > st->len - len) return LNV_ERR_INVALID_ARGUMENT;
    memset(e, 0, sizeof(e));

    if (!clear_undo) {
        uint32_t post_count = st->undo_pos, k = 0u;
        size_t post_bytes = st->undo_bytes;
        for (i = st->undo_pos; i < st->undo_count; ++i) {
            post_bytes -= (st->undo[i].old_len + st->undo[i].new_len + 2u);
        }
        while ((post_count + 2u > LNV_WTA_MAX_UNDO_STEPS || post_bytes + pair_bytes > budget) && post_count > 0u) {
            do {
                post_bytes -= (st->undo[k].old_len + st->undo[k].new_len + 2u);
                ++k;
                --post_count;
            } while (post_count > 0u && st->undo[k].group_cont);
        }
        if (post_count + 2u > st->undo_cap) {
            new_cap = st->undo_cap > 0u ? st->undo_cap * 2u : 16u;
            if (new_cap < post_count + 2u) new_cap = post_count + 2u;
            if (new_cap > LNV_WTA_MAX_UNDO_STEPS) new_cap = LNV_WTA_MAX_UNDO_STEPS;
            new_arr = (LnvWtaUndoEntry_ *)lnv_alloc(ui->alloc, (size_t)new_cap * sizeof(LnvWtaUndoEntry_),
                                                    LNV_ALIGNOF(LnvWtaUndoEntry_));
            if (new_arr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        }
        e[0].pos = lo;
        e[0].old_len = len;
        e[0].new_len = 0u;
        e[0].before_caret = old_caret;
        e[0].before_anchor = old_anchor;
        e[0].after_caret = (uint32_t)lo;
        e[0].after_anchor = (uint32_t)lo;
        e[0].time_ns = now_ns;
        e[0].kind = LNV_TE_EDIT_OTHER;
        e[0].group_cont = false;
        e[0].old_text = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
        e[0].new_text = (char *)lnv_alloc(ui->alloc, 1u, 1u);

        e[1].pos = dst;
        e[1].old_len = 0u;
        e[1].new_len = len;
        e[1].before_caret = (uint32_t)lo;
        e[1].before_anchor = (uint32_t)lo;
        e[1].after_caret = (uint32_t)(dst + len);
        e[1].after_anchor = (uint32_t)dst;
        e[1].time_ns = now_ns;
        e[1].kind = LNV_TE_EDIT_OTHER;
        e[1].group_cont = true;
        e[1].old_text = (char *)lnv_alloc(ui->alloc, 1u, 1u);
        e[1].new_text = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);

        if (e[0].old_text == NULL || e[0].new_text == NULL || e[1].old_text == NULL || e[1].new_text == NULL) {
            lnv_wta_free_undo_entry_(ui->alloc, &e[0]);
            lnv_wta_free_undo_entry_(ui->alloc, &e[1]);
            if (new_arr != NULL) {
                lnv_free(ui->alloc, new_arr, (size_t)new_cap * sizeof(LnvWtaUndoEntry_), LNV_ALIGNOF(LnvWtaUndoEntry_));
            }
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (len > 0u) memcpy(e[0].old_text, text, len);
        e[0].old_text[len] = '\0';
        e[0].new_text[0] = '\0';
        e[1].old_text[0] = '\0';
        if (len > 0u) memcpy(e[1].new_text, text, len);
        e[1].new_text[len] = '\0';
    }

    /* Removing [lo, hi) widens both text and line gaps by the exact amount reinserted at `dst`, so both splices cannot fail. */
    (void)lnv_wta_apply_splice_(ui, st, lo, hi, "", 0u, (uint32_t)lo, (uint32_t)lo, false, LNV_TE_EDIT_OTHER);
    (void)lnv_wta_apply_splice_(ui, st, dst, dst, text, len, (uint32_t)(dst + len), (uint32_t)dst, false, LNV_TE_EDIT_OTHER);

    if (clear_undo) {
        lnv_wta_clear_undo_(ui->alloc, st);
    } else {
        for (i = st->undo_pos; i < st->undo_count; ++i) {
            st->undo_bytes -= (st->undo[i].old_len + st->undo[i].new_len + 2u);
            lnv_wta_free_undo_entry_(ui->alloc, &st->undo[i]);
        }
        st->undo_count = st->undo_pos;
        while ((st->undo_count + 2u > LNV_WTA_MAX_UNDO_STEPS || st->undo_bytes + pair_bytes > budget) &&
               st->undo_count > 0u) {
            lnv_wta_undo_drop_oldest_group_(ui->alloc, st);
        }
        if (new_arr != NULL) {
            if (st->undo != NULL) {
                memcpy(new_arr, st->undo, (size_t)st->undo_count * sizeof(LnvWtaUndoEntry_));
                lnv_free(ui->alloc, st->undo, (size_t)st->undo_cap * sizeof(LnvWtaUndoEntry_),
                         LNV_ALIGNOF(LnvWtaUndoEntry_));
            }
            st->undo = new_arr;
            st->undo_cap = new_cap;
        }
        st->undo[st->undo_count++] = e[0];
        st->undo[st->undo_count++] = e[1];
        st->undo_pos = st->undo_count;
        st->undo_bytes += pair_bytes;
        st->undo_break = true;
    }
    return LNV_OK;
}

static LnvResult lnv_wta_drag_put_(LnvUi *ui, LnvNode node, const LnvUiEditPut_ *in)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextAreaState_ *st = n != NULL ? (LnvUiTextAreaState_ *)n->widget_state : NULL;
    LnvWidgetSelf self;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (st->preedit.len > 0u) {
        lnv_te_preedit_clear_(&st->preedit);
        st->doc_ver++;
        lnv_wta_invalidate_vis_cache_(st);
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
    }
    if (!in->moves && !in->back) {
        if (!lnv_wta_put_(ui, n, st, in->lo, in->hi, in->text, in->len, true)) return LNV_ERR_PRECONDITION; /* or no memory: it is all the same */
    } else if (in->moves) {
        const LnvResult r = lnv_wta_apply_move_(ui, st, in->lo, in->hi, in->sel, in->text, in->len);
        if (r != LNV_OK) return r;
        if (lnv_wta_ensure_caret_visible_(ui, n, st)) {
            lnv_wta_sync_events_(ui, node, true, true);
        }
    } else { /* in->back: it had all of it already: neither maxLength nor the encoding has to be looked at */
        const uint32_t sel = (uint32_t)(in->lo + in->sel);
        const LnvResult r = lnv_wta_apply_splice_(ui, st, in->lo, in->hi, in->text, in->len,
                                                  sel + (uint32_t)in->len, sel, false, LNV_TE_EDIT_OTHER);
        if (r != LNV_OK) return r;
        { /* the step that has taken it out goes; if something else has come since, the older ones do not fit any more */
            const LnvWtaUndoEntry_ *e = st->undo_pos > 0u ? &st->undo[st->undo_pos - 1u] : NULL;
            const bool last = e != NULL && !e->group_cont && e->pos == in->lo && e->old_len == in->len && e->new_len == 0u && st->undo_pos == st->undo_count;
            st->undo_pos = last ? st->undo_pos - 1u : 0u;
            while (st->undo_count > st->undo_pos) {
                LnvWtaUndoEntry_ *gone = &st->undo[--st->undo_count];
                st->undo_bytes -= gone->old_len + gone->new_len + 2u;
                lnv_wta_free_undo_entry_(ui->alloc, gone);
            }
            st->undo_break = true;
        }
        if (lnv_wta_ensure_caret_visible_(ui, n, st)) {
            lnv_wta_sync_events_(ui, node, true, true);
        }
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || n->widget_state == NULL) return LNV_OK;
    self.ui = ui;
    self.node = node;
    self.state = n->widget_state;
    lnv_wta_update_ime_rect_(&self);
    return LNV_OK;
}

const LnvUiEditHooks_ lnv_uidrag_edit_area_ = {
    lnv_wta_drag_selected_, lnv_wta_sem_rects_, lnv_wta_drag_place_, lnv_wta_drag_read_, lnv_wta_drag_put_, NULL, false
};

static void lnv_wta_handle_text_replace_(LnvUi *ui, LnvNode node, const LnvEvent *ev);
static void lnv_wta_resync_ime_(LnvUi *ui, LnvNode node);
static const LnvUiTextEditHooks_ lnv_kind_text_area_ = {lnv_wta_handle_text_replace_, lnv_wta_resync_ime_};

LnvResult lnv_ui_register_widget_text_area(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_text_area_, &lnv_cb_text_area_,
                                                    sizeof(LnvUiTextAreaState_),
                                                    LNV_ALIGNOF(LnvUiTextAreaState_));
    if (r == LNV_OK && ui != NULL) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_TEXT_AREA, &lnv_hooks_text_area_);
        ui->kind.text_area = &lnv_kind_text_area_;
        ui->text_area_read_prop_text = lnv_wta_read_prop_text_;
        ui->text_area_prop_text_stale = lnv_wta_prop_text_stale_;
    }
    return r;
}

uint32_t lnv_text_area_shape_count_for_test_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = NULL;
    LnvUiTextAreaState_ *st = NULL;
    if (lnv_wta_resolve_(ui, node, &st, &n) != LNV_OK || st == NULL) return 0u;
    return st->shape_count_for_test;
}

uint32_t lnv_text_area_sem_rect_iters_for_test_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = NULL;
    LnvUiTextAreaState_ *st = NULL;
    if (lnv_wta_resolve_(ui, node, &st, &n) != LNV_OK || st == NULL) return 0u;
    return st->sem_rect_iters_for_test;
}

static void lnv_wta_handle_text_replace_(LnvUi *ui, LnvNode node, const LnvEvent *ev)
{
    const LnvTextReplaceEventData *tr;
    LnvUiNode_ *n;
    LnvUiTextAreaState_ *st;
    LnvWidgetSelf self;
    const char *ins;
    size_t ins_len, doc_s, doc_e;
    uint32_t rep_s, rep_e;
    uint32_t origin, mirror_len;
    bool ro, late, gone = false, diverged = false, changed = false;

    if (ui == NULL || ev == NULL || ev->type != LNV_EVENT_TEXT_REPLACE) return;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_AREA || n->widget_state == NULL) return;
    st = (LnvUiTextAreaState_ *)n->widget_state;
    ro = lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY);
    if (ro) return;
    tr = &ev->u.text_replace;
    late = tr->revision != st->ime_revision;
    lnv_te_selection_bounds_(st->caret, st->anchor, &doc_s, &doc_e);
    if (late && (tr->revision == 0u || tr->revision != st->ime_part.was_revision)) {
        if (!lnv_te_late_place_(&st->ime_late, tr, NULL, st->len, doc_s, doc_e, &doc_s, &doc_e)) return;
        gone = true;
    }
    if (!late) st->ime_part.was_revision = 0u;
    origin = late ? st->ime_part.was_origin : st->ime_mirror_origin;
    mirror_len = late ? st->ime_part.was_len : st->ime_mirror_len;

    rep_s = tr->replace_start;
    rep_e = tr->replace_end;
    if (gone) mirror_len = rep_e;
    if (rep_s > rep_e) {
        uint32_t tmp = rep_s;
        rep_s = rep_e;
        rep_e = tmp;
        diverged = true;
    }
    if (rep_e > mirror_len) {
        rep_e = mirror_len;
        if (rep_s > rep_e) rep_s = rep_e;
        diverged = true;
    }
    if (!gone) {
        doc_s = (size_t)origin + (size_t)rep_s;
        doc_e = (size_t)origin + (size_t)rep_e;
    }
    if (doc_s > st->len) { doc_s = st->len; diverged = true; }
    if (doc_e > st->len) { doc_e = st->len; diverged = true; }
    doc_s = lnv_wta_clamp_cp_boundary_(st, doc_s);
    doc_e = lnv_wta_clamp_cp_boundary_(st, doc_e);

    ins = tr->text != NULL ? tr->text : "";
    ins_len = strlen(ins);

    self.ui = ui;
    self.node = node;
    self.state = st;

    if (doc_e > doc_s || ins_len > 0u) {
        bool full = false;
        uint32_t max_cps = lnv_wta_remaining_cps_(ui, n, st, (uint32_t)doc_s, (uint32_t)doc_e, &full);
        char *clean = NULL;
        size_t clean_len = 0u;
        LnvResult sr = LNV_OK;
        lnv_te_preedit_clear_(&st->preedit);
        if (!full && ins_len > 0u) {
            sr = lnv_te_sanitize_utf8_alloc_(ui->alloc, ins, ins_len, max_cps,
                                             LNV_TEXT_AREA_MAX_BYTES, false, &clean, &clean_len);
        } else if (full && ins_len > 0u) {
            diverged = true;
        }
        if (sr == LNV_OK) {
            if (clean_len != ins_len || (ins_len > 0u && clean != NULL && memcmp(clean, ins, ins_len) != 0)) {
                diverged = true;
            }
            if (doc_e > doc_s || clean_len > 0u) {
                uint32_t next_c = (uint32_t)(doc_s + clean_len);
                LnvTeEditKind_ kind = (doc_s == doc_e) ? LNV_TE_EDIT_INSERT : LNV_TE_EDIT_OTHER;
                st->in_ime_replace = true;
                if (lnv_wta_apply_splice_(ui, st, doc_s, doc_e, clean != NULL ? clean : "", clean_len,
                                          next_c, next_c, true, kind) == LNV_OK) {
                    st->doc_ver++;
                    lnv_wta_invalidate_vis_cache_(st);
                    changed = true;
                } else {
                    diverged = true;
                }
                st->in_ime_replace = false;
            }
        } else {
            diverged = true;
        }
        if (clean != NULL) lnv_free(ui->alloc, clean, clean_len + 1u, 1u);
    }

    if (gone) {
        size_t a_off = st->anchor, c_off = st->caret;
        if (lnv_te_late_placed_(&st->ime_late, tr, !diverged, NULL, st->len, &a_off, &c_off)) {
            st->anchor = (uint32_t)lnv_wta_clamp_cp_boundary_(st, a_off);
            st->caret = (uint32_t)lnv_wta_clamp_cp_boundary_(st, c_off);
            st->caret_visible = true;
        }
        if (!lnv_wta_ensure_caret_visible_(ui, n, st)) return;
        lnv_te_arm_blink_(&self, ro);
        lnv_wta_update_ime_rect_(&self);
        lnv_wta_sync_events_(ui, node, changed, true);
    } else if (!diverged) {
        uint32_t next_mlen = mirror_len - (rep_e - rep_s) + (uint32_t)ins_len;
        size_t a_off = (size_t)origin +
                       (size_t)(tr->selection_start <= next_mlen ? tr->selection_start : next_mlen);
        size_t c_off = (size_t)origin +
                       (size_t)(tr->selection_end <= next_mlen ? tr->selection_end : next_mlen);
        if (!late) st->ime_mirror_len = next_mlen;
        if (a_off > st->len) a_off = st->len;
        if (c_off > st->len) c_off = st->len;
        st->anchor = (uint32_t)lnv_wta_clamp_cp_boundary_(st, a_off);
        st->caret = (uint32_t)lnv_wta_clamp_cp_boundary_(st, c_off);
        st->caret_visible = true;
        if (!lnv_wta_ensure_caret_visible_(ui, n, st)) return;
        lnv_te_arm_blink_(&self, ro);
        if (late || lnv_te_ime_part_edited_(&self, &st->ime_part, tr->composing_start >= 0, next_mlen, (uint32_t)(c_off - origin), origin > 0u,
                                            (size_t)origin + next_mlen < st->len)) {
            lnv_wta_move_ime_part_(&self, tr->revision, origin, next_mlen);
        } else {
            lnv_wta_update_ime_caret_only_(&self);
        }
        if (changed) {
            lnv_wta_sync_events_(ui, node, true, true);
        } else {
            lnv_wta_sync_events_(ui, node, false, true);
        }
    } else {
        st->doc_ver++;
        lnv_wta_invalidate_vis_cache_(st);
        if (!lnv_wta_ensure_caret_visible_(ui, n, st)) return;
        lnv_te_arm_blink_(&self, ro);
        lnv_wta_update_ime_rect_(&self);
        if (changed) {
            lnv_wta_sync_events_(ui, node, true, true);
        }
    }
}

bool lnv_wta_select_(LnvUi *ui, LnvNode node, size_t from, size_t to)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextAreaState_ *st;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_AREA || n->widget_state == NULL || lnv_te_is_disabled_(n)) return false;
    st = (LnvUiTextAreaState_ *)n->widget_state;
    st->anchor = (uint32_t)lnv_wta_clamp_cp_boundary_(st, from);
    st->caret = (uint32_t)lnv_wta_clamp_cp_boundary_(st, to);
    st->has_preferred_x = false;
    if (!lnv_wta_ensure_caret_visible_(ui, n, st)) return true;
    if (ui->focused_node.id == node.id) lnv_wta_update_ime_for_(ui, node);
    lnv_wta_sync_events_(ui, node, false, true);
    return true;
}

static void lnv_wta_resync_ime_(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvWidgetSelf self;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_AREA || n->widget_state == NULL) return;
    self.ui = ui;
    self.node = node;
    self.state = n->widget_state;
    memset(&((LnvUiTextAreaState_ *)self.state)->ime_late, 0, sizeof(LnvTeLate_));       /* the keyboard has been away */
    lnv_wta_update_ime_rect_(&self);
}

size_t lnv_text_area_preedit_for_test_(const LnvUi *ui, LnvNode node, char *buf, size_t cap, int32_t *out_cursor)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiTextAreaState_ *st;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_AREA || n->widget_state == NULL) return 0u;
    st = (const LnvUiTextAreaState_ *)n->widget_state;
    if (out_cursor != NULL) *out_cursor = st->preedit.cursor;
    if (buf != NULL && cap > 0u) {
        size_t ncopy = st->preedit.len < (cap - 1u) ? st->preedit.len : (cap - 1u);
        if (ncopy > 0u && st->preedit.text != NULL) memcpy(buf, st->preedit.text, ncopy);
        buf[ncopy] = '\0';
    }
    return st->preedit.len;
}
