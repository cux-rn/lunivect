/*
 * Lunivect UI Pro - TextArea widget (multi-line UTF-8 editor, piece/line buffer, soft wrap,
 * undo/redo, IME composition, virtual line rendering, semantic text queries; T5-UI-05, RFC-0023 §2.1).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_WTA_MAX_UNDO_STEPS 1024u
#define LNV_WTA_MAX_UNDO_BYTES (16u << 20)
#define LNV_WTA_VIS_CACHE_CAP 64u
#define LNV_WTA_INIT_GAP_CAP 64u
#define LNV_WTA_GAP_GROW_PAD 4096u
#define LNV_WTA_INIT_LINE_CAP 16u
#define LNV_WTA_PROP_SYNC_MAX_BYTES 4096u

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
} LnvWtaUndoEntry_;

typedef struct LnvWtaVisLine_ {
    uint32_t line_idx;
    LnvTextLayout *layout;
    float wrap_width;
    float height;
    uint32_t fonts_version;
    bool valid;
} LnvWtaVisLine_;

typedef struct LnvUiTextAreaState_ {
    char *buf;
    size_t len;
    size_t cap;
    size_t gap_start;
    size_t gap_end;

    uint32_t *line_starts; /* logical line_starts[0] == 0, count == line_count */
    uint32_t line_count;
    uint32_t line_cap;
    uint32_t line_gap_start;
    uint32_t line_gap_end;
    int64_t line_tail_bias;

    uint32_t caret;
    uint32_t anchor;
    float scroll_y;
    float scroll_x;

    char *preedit;
    size_t preedit_len;
    size_t preedit_cap;
    int32_t preedit_cursor;

    LnvWtaUndoEntry_ *undo;
    uint32_t undo_cap;
    uint32_t undo_count;
    uint32_t undo_pos;
    size_t undo_bytes;
    size_t undo_byte_limit;

    char *sem_snapshot;
    size_t sem_snapshot_cap;
    bool sem_dirty;

    LnvWtaVisLine_ vis_cache[LNV_WTA_VIS_CACHE_CAP];
    LnvUiTextCache_ placeholder_cache;

    bool dragging;
    uint64_t drag_pointer_id;
    bool internal_text_write;
} LnvUiTextAreaState_;

/* ==== Property & UTF-8 Helpers =============================================================== */

static bool lnv_wta_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return false;
}

static int32_t lnv_wta_int_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, int32_t fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_INT32) return v.u.i;
    }
    return fallback;
}

static float lnv_wta_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT) return v.u.f;
    }
    return fallback;
}

static const char *lnv_wta_str_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, size_t *out_len)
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

static size_t lnv_wta_prev_cp_(const LnvUiTextAreaState_ *st, size_t off)
{
    if (off == 0u) return 0u;
    --off;
    while (off > 0u && (((uint8_t)lnv_wta_byte_at_(st, off)) & 0xC0u) == 0x80u) --off;
    return off;
}

static size_t lnv_wta_next_cp_(const LnvUiTextAreaState_ *st, size_t off)
{
    if (off >= st->len) return st->len;
    ++off;
    while (off < st->len && (((uint8_t)lnv_wta_byte_at_(st, off)) & 0xC0u) == 0x80u) ++off;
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

/* Sanitize arbitrary bytes to valid UTF-8 (invalid sequences -> U+FFFD), optionally truncating
 * at code-point boundary to max_cps (>0) and max_bytes. */
static LnvResult lnv_wta_sanitize_utf8_(const LnvAllocator *alloc, const char *src, size_t src_len,
                                        uint32_t max_cps, size_t max_bytes,
                                        char **out_buf, size_t *out_len)
{
    size_t cap = src_len * 3u + 1u;
    char *dst;
    size_t i = 0u, o = 0u;
    uint32_t cps = 0u;
    if (src_len > SIZE_MAX / 3u - 1u) return LNV_ERR_LIMIT_EXCEEDED;
    if (cap > max_bytes + 4u) cap = max_bytes + 4u;
    if (cap < 16u) cap = 16u;
    dst = (char *)lnv_alloc(alloc, cap, 1u);
    if (dst == NULL) return LNV_ERR_OUT_OF_MEMORY;

    while (i < src_len) {
        uint8_t b0 = (uint8_t)src[i];
        uint32_t cp = 0xFFFDu;
        size_t adv = 1u;
        size_t out_cp_bytes = 3u;
        if (b0 < 0x80u) {
            cp = b0;
            adv = 1u;
            out_cp_bytes = 1u;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1u < src_len) {
            uint8_t b1 = (uint8_t)src[i + 1u];
            if ((b1 & 0xC0u) == 0x80u) {
                uint32_t v = ((uint32_t)(b0 & 0x1Fu) << 6u) | (uint32_t)(b1 & 0x3Fu);
                if (v >= 0x80u) { cp = v; adv = 2u; out_cp_bytes = 2u; }
            }
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2u < src_len) {
            uint8_t b1 = (uint8_t)src[i + 1u];
            uint8_t b2 = (uint8_t)src[i + 2u];
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
                uint32_t v = ((uint32_t)(b0 & 0x0Fu) << 12u) |
                             ((uint32_t)(b1 & 0x3Fu) << 6u) | (uint32_t)(b2 & 0x3Fu);
                if (v >= 0x800u && !(v >= 0xD800u && v <= 0xDFFFu)) {
                    cp = v; adv = 3u; out_cp_bytes = 3u;
                }
            }
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3u < src_len) {
            uint8_t b1 = (uint8_t)src[i + 1u];
            uint8_t b2 = (uint8_t)src[i + 2u];
            uint8_t b3 = (uint8_t)src[i + 3u];
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
                uint32_t v = ((uint32_t)(b0 & 0x07u) << 18u) | ((uint32_t)(b1 & 0x3Fu) << 12u) |
                             ((uint32_t)(b2 & 0x3Fu) << 6u) | (uint32_t)(b3 & 0x3Fu);
                if (v >= 0x10000u && v <= 0x10FFFFu) { cp = v; adv = 4u; out_cp_bytes = 4u; }
            }
        }

        if ((max_cps > 0u && cps >= max_cps) || o + out_cp_bytes > max_bytes) break;
        if (o + out_cp_bytes + 1u > cap) {
            size_t new_cap = cap * 2u;
            char *nb;
            if (new_cap > max_bytes + 4u) new_cap = max_bytes + 4u;
            nb = (char *)lnv_alloc(alloc, new_cap, 1u);
            if (nb == NULL) { lnv_free(alloc, dst, cap, 1u); return LNV_ERR_OUT_OF_MEMORY; }
            memcpy(nb, dst, o);
            lnv_free(alloc, dst, cap, 1u);
            dst = nb;
            cap = new_cap;
        }
        if (cp < 0x80u) {
            dst[o++] = (char)cp;
        } else if (cp < 0x800u) {
            dst[o++] = (char)(0xC0u | (cp >> 6u));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            dst[o++] = (char)(0xE0u | (cp >> 12u));
            dst[o++] = (char)(0x80u | ((cp >> 6u) & 0x3Fu));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            dst[o++] = (char)(0xF0u | (cp >> 18u));
            dst[o++] = (char)(0x80u | ((cp >> 12u) & 0x3Fu));
            dst[o++] = (char)(0x80u | ((cp >> 6u) & 0x3Fu));
            dst[o++] = (char)(0x80u | (cp & 0x3Fu));
        }
        i += adv;
        ++cps;
    }
    dst[o] = '\0';
    *out_buf = dst;
    *out_len = o;
    /* Shrink-to-fit exact size so lnv_free tracks exact allocation size later. */
    if (o + 1u != cap) {
        char *exact = (char *)lnv_alloc(alloc, o + 1u, 1u);
        if (exact == NULL) { lnv_free(alloc, dst, cap, 1u); return LNV_ERR_OUT_OF_MEMORY; }
        memcpy(exact, dst, o + 1u);
        lnv_free(alloc, dst, cap, 1u);
        *out_buf = exact;
    }
    return LNV_OK;
}

/* ==== Line Index & Buffer Management ========================================================= */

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
            --move;
        }
    } else if (idx > st->line_gap_start) {
        uint32_t move = idx - st->line_gap_start;
        while (move > 0u) {
            st->line_starts[st->line_gap_start] =
                (uint32_t)((int64_t)st->line_starts[st->line_gap_end] - st->line_tail_bias);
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
}

static LnvResult lnv_wta_prepare_undo_(const LnvAllocator *alloc, const LnvUiTextAreaState_ *st,
                                           size_t pos, size_t old_len, const char *new_s, size_t new_len,
                                           uint32_t before_c, uint32_t before_a,
                                           uint32_t after_c, uint32_t after_a,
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
        post_bytes -= (st->undo[k].old_len + st->undo[k].new_len + 2u);
        ++k;
        --post_count;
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
        st->undo_bytes -= (st->undo[0].old_len + st->undo[0].new_len + 2u);
        lnv_wta_free_undo_entry_(alloc, &st->undo[0]);
        if (st->undo_count > 1u) {
            memmove(&st->undo[0], &st->undo[1], (size_t)(st->undo_count - 1u) * sizeof(LnvWtaUndoEntry_));
        }
        --st->undo_count;
        --st->undo_pos;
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
}

/* ==== Core Atomic Edit & Property Sync ======================================================= */

static void lnv_wta_sync_prop_and_events_(LnvUi *ui, LnvNode node, LnvUiTextAreaState_ *st,
                                          bool text_changed, bool sel_changed)
{
    if (text_changed && st->len <= LNV_WTA_PROP_SYNC_MAX_BYTES) {
        char tmp[LNV_WTA_PROP_SYNC_MAX_BYTES + 1u];
        lnv_wta_copy_range_(st, 0u, st->len, tmp);
        tmp[st->len] = '\0';
        st->internal_text_write = true;
        (void)lnv_node_set_string(ui, node, LNV_PROP_TEXT, tmp);
        {
            LnvUiNode_ *rn = lnv_ui_get_node_(ui, node);
            if (rn == NULL || rn->widget_state == NULL) return;
            st = (LnvUiTextAreaState_ *)rn->widget_state;
            st->internal_text_write = false;
        }
    }
    if (text_changed) {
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

static LnvResult lnv_wta_apply_splice_(LnvUi *ui, LnvNode node, LnvUiTextAreaState_ *st,
                                       size_t start, size_t end, const char *ins, size_t ins_len,
                                       uint32_t next_caret, uint32_t next_anchor, bool record_undo)
{
    size_t del_len, new_len, text_gap_len;
    uint32_t l_del_begin, l_del_end, del_lines, ins_lines = 0u, new_line_count, line_gap_len;
    int64_t delta;
    size_t i;
    bool clear_undo_budget = false;
    bool has_undo_entry = false;
    LnvWtaUndoEntry_ undo_entry;
    LnvWtaUndoEntry_ *undo_arr = NULL;
    uint32_t undo_cap = 0u;
    LnvResult r;
    (void)node;

    if (start > end || end > st->len) return LNV_ERR_INVALID_ARGUMENT;
    del_len = end - start;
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
        if (entry_bytes > budget) {
            clear_undo_budget = true;
        } else {
            r = lnv_wta_prepare_undo_(ui->alloc, st, start, del_len, ins, ins_len,
                                      st->caret, st->anchor, next_caret, next_anchor,
                                      &undo_entry, &undo_arr, &undo_cap);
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

    if (clear_undo_budget) {
        lnv_wta_clear_undo_(ui->alloc, st);
    } else if (has_undo_entry) {
        lnv_wta_commit_undo_(ui->alloc, st, &undo_entry, undo_arr, undo_cap);
    }

    lnv_wta_move_gap_(st, start);
    st->gap_end += del_len;
    if (ins_len > 0u && ins != NULL) {
        memcpy(st->buf + st->gap_start, ins, ins_len);
        st->gap_start += ins_len;
    }
    st->len = new_len;

    lnv_wta_move_line_gap_(st, l_del_begin);
    st->line_gap_end += del_lines;
    for (i = 0u; i < ins_len; ++i) {
        if (ins[i] == '\n') {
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

    st->caret = next_caret;
    st->anchor = next_anchor;
    st->sem_dirty = true;
    lnv_wta_invalidate_vis_cache_(st);
    return LNV_OK;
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
    st->sem_dirty = true;
    return LNV_OK;
}

static void lnv_wta_fini_(const LnvWidgetSelf *self)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    if (st == NULL) return;
    lnv_wta_invalidate_vis_cache_(st);
    lnv_w_text_cache_fini_(self->ui, &st->placeholder_cache);
    lnv_wta_clear_undo_(self->ui->alloc, st);
    if (st->sem_snapshot != NULL) {
        lnv_free(self->ui->alloc, st->sem_snapshot, st->sem_snapshot_cap, 1u);
        st->sem_snapshot = NULL;
        st->sem_snapshot_cap = 0u;
    }
    if (st->preedit != NULL) { lnv_free(self->ui->alloc, st->preedit, st->preedit_cap, 1u); st->preedit = NULL; }
    if (st->line_starts != NULL) {
        lnv_free(self->ui->alloc, st->line_starts, (size_t)st->line_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
        st->line_starts = NULL;
    }
    if (st->buf != NULL) { lnv_free(self->ui->alloc, st->buf, st->cap, 1u); st->buf = NULL; }
}

static float lnv_wta_line_height_px_(const LnvUi *ui, const LnvUiNode_ *n)
{
    float fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
    float mult = lnv_wta_float_(ui, n, LNV_PROP_LINE_HEIGHT, 0.0f);
    if (mult <= 0.0f) mult = 1.35f;
    return fs * mult;
}

static LnvMeasureResult lnv_wta_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvMeasureResult res = {{0.0f, 0.0f}, 0.0f};
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL) {
        int32_t min_l = lnv_wta_int_(self->ui, n, LNV_PROP_MIN_LINES, 3);
        int32_t max_l = lnv_wta_int_(self->ui, n, LNV_PROP_MAX_VISIBLE_LINES, 0);
        float lh = lnv_wta_line_height_px_(self->ui, n);
        int32_t lines = min_l > 0 ? min_l : 3;
        float pad_x = n->layout_cache.inset.left + n->layout_cache.inset.right;
        float pad_y = n->layout_cache.inset.top + n->layout_cache.inset.bottom;
        float w = isfinite(constraints.max_width) ? fminf(240.0f, constraints.max_width) : 240.0f;
        float h;
        if (max_l > 0 && lines > max_l) lines = max_l;
        h = (float)lines * lh + pad_y + 8.0f;
        if (w < 120.0f + pad_x && !isfinite(constraints.min_width)) w = 120.0f + pad_x;
        res.size.x = fmaxf(constraints.min_width, fminf(constraints.max_width, w));
        res.size.y = fmaxf(constraints.min_height, fminf(constraints.max_height, h));
        res.baseline = n->layout_cache.inset.top + 4.0f + lh * 0.8f;
    }
    return res;
}

static LnvRect lnv_wta_inner_rect_(const LnvUiNode_ *n, LnvRect bounds)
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

static void lnv_wta_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)self->state;
    LnvRect cr;
    LnvColor8 bg, border, fg, accent_c, sel_c, muted_c;
    LnvCornerRadii rad;
    float lh;
    uint32_t first_line, last_line, li;
    bool focused;

    if (n == NULL || st == NULL) return;
    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    bg = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(255u, 255u, 255u, 255u));
    accent_c = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(47u, 111u, 235u, 255u));
    border = lnv_w_theme_color_(self->ui, n, focused ? "color.accent" : "color.borderStrong",
                                focused ? accent_c : lnv_color8(180u, 191u, 206u, 255u));
    sel_c = lnv_w_theme_color_(self->ui, n, "color.list.selected",
                               lnv_color8(accent_c.r, accent_c.g, accent_c.b, 72u));
    fg = lnv_w_effective_fg_(self->ui, n);
    muted_c = lnv_w_theme_color_(self->ui, n, "color.textMuted", lnv_w_color_with_alpha_(fg, 0.55f));
    rad = lnv_w_node_radii_(self->ui, n);
    if (rad.top_left == 0.0f && rad.top_right == 0.0f && rad.bottom_right == 0.0f && rad.bottom_left == 0.0f) {
        rad = lnv_w_theme_radii_(self->ui, n, "radius.sm", 5.0f);
    }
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

    cr = lnv_wta_inner_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;

    lnv_canvas_push_clip_rect(canvas, cr);
    lh = lnv_wta_line_height_px_(self->ui, n);
    first_line = st->scroll_y > 0.0f ? (uint32_t)(st->scroll_y / lh) : 0u;
    if (first_line >= st->line_count) first_line = st->line_count - 1u;
    last_line = first_line + (uint32_t)(cr.h / lh) + 2u;
    if (last_line > st->line_count) last_line = st->line_count;

    if (st->len == 0u) {
        size_t ph_len = 0u;
        const char *ph = lnv_wta_str_(self->ui, n, LNV_PROP_PLACEHOLDER, &ph_len);
        if (ph_len > 0u) {
            LnvUiTextParams_ p;
            memset(&p, 0, sizeof(p));
            p.text = ph;
            p.text_len = ph_len;
            p.max_width = cr.w;
            p.wrap = lnv_wta_bool_(self->ui, n, LNV_PROP_WORD_WRAP) ? 1u : 0u;
            (void)lnv_w_text_cache_measure_(self->ui, n, &((LnvUiTextAreaState_ *)(uintptr_t)st)->placeholder_cache, &p);
            lnv_w_text_cache_draw_(self->ui, canvas, &st->placeholder_cache,
                                   lnv_vec2(cr.x, cr.y), cr, false, muted_c);
        }
    } else if (self->ui->text != NULL) {
        LnvUiTextCache_ row_tc;
        uint32_t sel_s = st->caret < st->anchor ? st->caret : st->anchor;
        uint32_t sel_e = st->caret > st->anchor ? st->caret : st->anchor;
        LnvPaint sel_p = lnv_paint_solid(sel_c);
        LnvPaint caret_p = lnv_paint_solid(accent_c);
        memset(&row_tc, 0, sizeof(row_tc));
        for (li = first_line; li < last_line; ++li) {
            uint32_t ls = 0u, le = 0u;
            float y = cr.y + (float)li * lh - st->scroll_y;
            lnv_wta_line_bounds_(st, li, &ls, &le);
            if (le > ls) {
                LnvUiTextParams_ p;
                char stack_line[512];
                char *heap_line = NULL;
                const char *line_ptr = NULL;
                uint32_t line_len = le - ls;
                if (le <= st->gap_start) {
                    line_ptr = st->buf + ls;
                } else if (ls >= st->gap_start) {
                    line_ptr = st->buf + ls + (st->gap_end - st->gap_start);
                } else if (line_len <= sizeof(stack_line)) {
                    lnv_wta_copy_range_(st, ls, line_len, stack_line);
                    line_ptr = stack_line;
                } else {
                    heap_line = (char *)lnv_alloc(self->ui->alloc, line_len, 1u);
                    if (heap_line != NULL) {
                        lnv_wta_copy_range_(st, ls, line_len, heap_line);
                        line_ptr = heap_line;
                    }
                }
                if (line_ptr != NULL) {
                    memset(&p, 0, sizeof(p));
                    p.text = line_ptr;
                    p.text_len = line_len;
                    p.max_width = lnv_wta_bool_(self->ui, n, LNV_PROP_WORD_WRAP) ? cr.w : 1e6f;
                    p.wrap = lnv_wta_bool_(self->ui, n, LNV_PROP_WORD_WRAP) ? 1u : 0u;
                    (void)lnv_w_text_cache_measure_(self->ui, n, &row_tc, &p);
                    if (sel_e > sel_s && sel_s < le && sel_e > ls && row_tc.layout != NULL) {
                        uint32_t os = sel_s > ls ? (sel_s - ls) : 0u;
                        uint32_t oe = sel_e < le ? (sel_e - ls) : line_len;
                        LnvRect srects[4];
                        LnvRect *draw_rects = srects;
                        LnvRect *heap_srects = NULL;
                        uint32_t sri, scnt = lnv_text_layout_selection_rects(row_tc.layout, os, oe, srects, 4u);
                        uint32_t alloc_cap = 0u;
                        if (scnt > 4u) {
                            size_t bytes = 0u;
                            if (!lnv_mul_overflow_size((size_t)scnt, sizeof(LnvRect), &bytes)) {
                                heap_srects = (LnvRect *)lnv_alloc(self->ui->alloc, bytes, LNV_ALIGNOF(LnvRect));
                            }
                            if (heap_srects != NULL) {
                                alloc_cap = scnt;
                                scnt = lnv_text_layout_selection_rects(row_tc.layout, os, oe, heap_srects, alloc_cap);
                                if (scnt > alloc_cap) scnt = alloc_cap;
                                draw_rects = heap_srects;
                            } else {
                                scnt = 4u;
                            }
                        }
                        for (sri = 0u; sri < scnt; ++sri) {
                            LnvRect sr = draw_rects[sri];
                            sr.x += cr.x - st->scroll_x;
                            sr.y += y;
                            lnv_canvas_fill_rounded_rect(canvas, sr, lnv_corner_radii(2.0f), &sel_p);
                        }
                        if (heap_srects != NULL) {
                            lnv_free(self->ui->alloc, heap_srects, (size_t)alloc_cap * sizeof(LnvRect),
                                     LNV_ALIGNOF(LnvRect));
                        }
                    }
                    lnv_w_text_cache_draw_(self->ui, canvas, &row_tc, lnv_vec2(cr.x - st->scroll_x, y), cr, false, fg);
                    if (focused && st->caret >= ls && st->caret <= le && row_tc.layout != NULL) {
                        LnvTextPosition cpos;
                        LnvTextCaret caret_r;
                        memset(&cpos, 0, sizeof(cpos));
                        memset(&caret_r, 0, sizeof(caret_r));
                        cpos.offset = (size_t)(st->caret - ls);
                        cpos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
                        lnv_text_layout_caret(row_tc.layout, cpos, &caret_r);
                        lnv_canvas_fill_rect(canvas, lnv_rect(cr.x - st->scroll_x + caret_r.primary.x,
                                                              y + caret_r.primary.y, 1.5f,
                                                              fmaxf(lh * 0.85f, caret_r.primary.h)),
                                             &caret_p);
                    }
                }
                if (heap_line != NULL) lnv_free(self->ui->alloc, heap_line, line_len, 1u);
            } else if (focused && st->caret == ls) {
                lnv_canvas_fill_rect(canvas, lnv_rect(cr.x - st->scroll_x, y + 1.0f, 1.5f, lh * 0.85f), &caret_p);
            }
        }
        lnv_w_text_cache_fini_(self->ui, &row_tc);
    }
    lnv_canvas_pop(canvas);
}

static bool lnv_wta_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    bool ro;
    if (n == NULL || st == NULL || event == NULL) return false;
    ro = lnv_wta_bool_(self->ui, n, LNV_PROP_READ_ONLY);

    if (event->type == LNV_UI_EVENT_TEXT_INPUT && !ro && event->input != NULL && event->input->u.text.text != NULL) {
        uint32_t s = st->caret < st->anchor ? st->caret : st->anchor;
        uint32_t e = st->caret > st->anchor ? st->caret : st->anchor;
        char *clean = NULL;
        size_t clean_len = 0u;
        int32_t max_len = lnv_wta_int_(self->ui, n, LNV_PROP_MAX_LENGTH, 0);
        uint32_t max_cps = max_len > 0 ? (uint32_t)max_len : 0u;
        if (lnv_wta_sanitize_utf8_(self->ui->alloc, event->input->u.text.text,
                                   strlen(event->input->u.text.text), max_cps,
                                   LNV_TEXT_AREA_MAX_BYTES, &clean, &clean_len) == LNV_OK) {
            uint32_t next_c = s + (uint32_t)clean_len;
            if (lnv_wta_apply_splice_(self->ui, self->node, st, s, e, clean, clean_len,
                                      next_c, next_c, true) == LNV_OK) {
                lnv_wta_sync_prop_and_events_(self->ui, self->node, st, true, true);
            }
            lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        if (k == LNV_KEY_TAB && !lnv_wta_bool_(self->ui, n, LNV_PROP_ACCEPT_TAB)) {
            return false;
        }
        if ((mods & LNV_MOD_PRIMARY) != 0u) {
            if (k == (LnvKey)'a' || k == (LnvKey)'A') {
                st->anchor = 0u;
                st->caret = (uint32_t)st->len;
                lnv_wta_sync_prop_and_events_(self->ui, self->node, st, false, true);
                return true;
            }
            if ((k == (LnvKey)'z' || k == (LnvKey)'Z') && !ro) {
                (void)lnv_text_area_undo(self->ui, self->node);
                return true;
            }
            if ((k == (LnvKey)'y' || k == (LnvKey)'Y') && !ro) {
                (void)lnv_text_area_redo(self->ui, self->node);
                return true;
            }
        }
        if (k == LNV_KEY_BACKSPACE && !ro) {
            uint32_t s = st->caret < st->anchor ? st->caret : st->anchor;
            uint32_t e = st->caret > st->anchor ? st->caret : st->anchor;
            if (s == e && s > 0u) s = (uint32_t)lnv_wta_prev_cp_(st, s);
            if (e > s && lnv_wta_apply_splice_(self->ui, self->node, st, s, e, "", 0u, s, s, true) == LNV_OK) {
                lnv_wta_sync_prop_and_events_(self->ui, self->node, st, true, true);
            }
            return true;
        }
        if (k == LNV_KEY_DELETE && !ro) {
            uint32_t s = st->caret < st->anchor ? st->caret : st->anchor;
            uint32_t e = st->caret > st->anchor ? st->caret : st->anchor;
            if (s == e && e < st->len) e = (uint32_t)lnv_wta_next_cp_(st, e);
            if (e > s && lnv_wta_apply_splice_(self->ui, self->node, st, s, e, "", 0u, s, s, true) == LNV_OK) {
                lnv_wta_sync_prop_and_events_(self->ui, self->node, st, true, true);
            }
            return true;
        }
        if (k == LNV_KEY_RETURN && !ro) {
            uint32_t s = st->caret < st->anchor ? st->caret : st->anchor;
            uint32_t e = st->caret > st->anchor ? st->caret : st->anchor;
            if (lnv_wta_apply_splice_(self->ui, self->node, st, s, e, "\n", 1u, s + 1u, s + 1u, true) == LNV_OK) {
                lnv_wta_sync_prop_and_events_(self->ui, self->node, st, true, true);
            }
            return true;
        }
        if (k == LNV_KEY_LEFT) {
            size_t next = lnv_wta_prev_cp_(st, st->caret);
            st->caret = (uint32_t)next;
            if ((mods & LNV_MOD_SHIFT) == 0u) st->anchor = st->caret;
            lnv_wta_sync_prop_and_events_(self->ui, self->node, st, false, true);
            return true;
        }
        if (k == LNV_KEY_RIGHT) {
            size_t next = lnv_wta_next_cp_(st, st->caret);
            st->caret = (uint32_t)next;
            if ((mods & LNV_MOD_SHIFT) == 0u) st->anchor = st->caret;
            lnv_wta_sync_prop_and_events_(self->ui, self->node, st, false, true);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL) {
        float lh = lnv_wta_line_height_px_(self->ui, n);
        float max_sy = (float)(st->line_count > 1u ? st->line_count - 1u : 0u) * lh;
        float next_sy = st->scroll_y - event->input->u.pointer.wheel_y * lh * 3.0f;
        if (next_sy < 0.0f) next_sy = 0.0f;
        if (next_sy > max_sy) next_sy = max_sy;
        st->scroll_y = next_sy;
        (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, NULL);
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return true;
    }

    return false;
}

static void lnv_wta_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    out->role = LNV_ROLE_TEXT_AREA;
    if (n != NULL && st != NULL && st->len <= LNV_UI_MAX_STRING_BYTES) {
        if (st->sem_dirty || st->sem_snapshot == NULL) {
            size_t need = st->len + 1u;
            if (need > st->sem_snapshot_cap) {
                char *snap = (char *)lnv_alloc(self->ui->alloc, need, 1u);
                if (snap != NULL) {
                    if (st->sem_snapshot != NULL) {
                        lnv_free(self->ui->alloc, st->sem_snapshot, st->sem_snapshot_cap, 1u);
                    }
                    st->sem_snapshot = snap;
                    st->sem_snapshot_cap = need;
                }
            }
            if (st->sem_snapshot != NULL && st->sem_snapshot_cap >= need) {
                lnv_wta_copy_range_(st, 0u, st->len, st->sem_snapshot);
                st->sem_snapshot[st->len] = '\0';
                st->sem_dirty = false;
            }
        }
        if (!st->sem_dirty && st->sem_snapshot != NULL) {
            out->value_text = st->sem_snapshot;
        }
    }
    if (n != NULL && lnv_wta_bool_(self->ui, n, LNV_PROP_READ_ONLY)) {
        out->states |= LNV_SEM_STATE_READ_ONLY;
    }
}

static void lnv_wta_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiTextAreaState_ *st = (LnvUiTextAreaState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return;
    if (prop == LNV_PROP_TEXT && !st->internal_text_write) {
        size_t slen = 0u;
        const char *s = lnv_wta_str_(self->ui, n, LNV_PROP_TEXT, &slen);
        char *clean = NULL;
        size_t clean_len = 0u;
        if (lnv_wta_sanitize_utf8_(self->ui->alloc, s, slen, 0u, LNV_TEXT_AREA_MAX_BYTES,
                                   &clean, &clean_len) == LNV_OK) {
            (void)lnv_wta_apply_splice_(self->ui, self->node, st, 0u, st->len,
                                        clean, clean_len, 0u, 0u, false);
            lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
        }
    }
}

static LnvResult lnv_wta_sem_unit_range_(const LnvWidgetSelf *self, uint32_t sub_id,
                                         uint32_t unit, uint32_t byte_offset,
                                         uint32_t *out_start_byte, uint32_t *out_end_byte)
{
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)self->state;
    uint32_t li, ls, le;
    (void)sub_id;
    (void)unit;
    if (st == NULL || !lnv_wta_is_cp_boundary_(st, byte_offset)) {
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
        le = (li + 1u < st->line_count) ? lnv_wta_line_start_at_(st, li + 1u) : (uint32_t)st->len;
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
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)self->state;
    LnvRect cr;
    float lh;
    uint32_t l0, l1, li, total = 0u;
    (void)sub_id;
    if (n == NULL || st == NULL || start_byte > end_byte ||
        !lnv_wta_is_cp_boundary_(st, start_byte) ||
        !lnv_wta_is_cp_boundary_(st, end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    cr = lnv_wta_inner_rect_(n, n->layout.bounds);
    if (start_byte == end_byte || cr.w <= 0.0f || cr.h <= 0.0f) {
        *out_total = 0u;
        return LNV_OK;
    }
    lh = lnv_wta_line_height_px_(self->ui, n);
    l0 = lnv_wta_line_for_offset_(st, start_byte);
    l1 = lnv_wta_line_for_offset_(st, end_byte > 0u ? end_byte - 1u : 0u);
    for (li = l0; li <= l1; ++li) {
        float y0 = cr.y + (float)li * lh - st->scroll_y;
        float y1 = y0 + lh;
        if (y1 <= cr.y || y0 >= cr.y + cr.h) continue;
        if (y0 < cr.y) y0 = cr.y;
        if (y1 > cr.y + cr.h) y1 = cr.y + cr.h;
        if (total < max_rects && out_rects != NULL) {
            out_rects[total] = lnv_rect(cr.x, y0, cr.w, y1 - y0);
        }
        ++total;
    }
    *out_total = total;
    return LNV_OK;
}

static LnvResult lnv_wta_sem_hit_test_(const LnvWidgetSelf *self, uint32_t sub_id,
                                       LnvVec2 point_dip, uint32_t *out_byte_offset)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextAreaState_ *st = (const LnvUiTextAreaState_ *)self->state;
    LnvRect cr;
    float lh;
    uint32_t li, ls, le;
    (void)sub_id;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    cr = lnv_wta_inner_rect_(n, n->layout.bounds);
    if (st->len == 0u || cr.w <= 0.0f || cr.h <= 0.0f) {
        *out_byte_offset = 0u;
        return LNV_OK;
    }
    lh = lnv_wta_line_height_px_(self->ui, n);
    {
        float ry = (point_dip.y - cr.y) + st->scroll_y;
        li = ry > 0.0f ? (uint32_t)(ry / lh) : 0u;
        if (li >= st->line_count) li = st->line_count - 1u;
        lnv_wta_line_bounds_(st, li, &ls, &le);
        if (le == ls) {
            *out_byte_offset = ls;
        } else {
            float t = (point_dip.x - cr.x) / cr.w;
            uint32_t off;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            off = ls + (uint32_t)(t * (float)(le - ls) + 0.5f);
            if (off > le) off = le;
            while (off > ls && off < le && (((uint8_t)lnv_wta_byte_at_(st, off)) & 0xC0u) == 0x80u) --off;
            *out_byte_offset = off;
        }
    }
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

LnvResult lnv_text_area_set_text(LnvUi *ui, LnvNode node, const char *utf8, size_t len)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    char *clean = NULL;
    size_t clean_len = 0u;
    int32_t max_len;
    LnvResult r;
    if (utf8 == NULL && len > 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_(ui, node, &st, &n);
    if (r != LNV_OK) return r;
    max_len = lnv_wta_int_(ui, n, LNV_PROP_MAX_LENGTH, 0);
    r = lnv_wta_sanitize_utf8_(ui->alloc, utf8 != NULL ? utf8 : "", len,
                               max_len > 0 ? (uint32_t)max_len : 0u,
                               LNV_TEXT_AREA_MAX_BYTES, &clean, &clean_len);
    if (r != LNV_OK) return r;
    lnv_wta_clear_undo_(ui->alloc, st);
    r = lnv_wta_apply_splice_(ui, node, st, 0u, st->len, clean, clean_len, 0u, 0u, false);
    lnv_free(ui->alloc, clean, clean_len + 1u, 1u);
    if (r == LNV_OK) lnv_wta_sync_prop_and_events_(ui, node, st, true, true);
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
    LnvResult r;
    if (out_written != NULL) *out_written = 0u;
    if (buf_cap > 0u && out_buf == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (byte_offset > st->len) return LNV_ERR_INVALID_ARGUMENT;
    avail = st->len - byte_offset;
    if (buf_cap == 0u) {
        if (out_written != NULL) *out_written = avail;
        return LNV_OK;
    }
    copy_len = avail < (buf_cap - 1u) ? avail : (buf_cap - 1u);
    lnv_wta_copy_range_(st, byte_offset, copy_len, out_buf);
    out_buf[copy_len] = '\0';
    if (out_written != NULL) *out_written = copy_len;
    return LNV_OK;
}

LnvResult lnv_text_area_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r;
    if (out_range == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    out_range->start_byte = st->caret < st->anchor ? st->caret : st->anchor;
    out_range->end_byte = st->caret > st->anchor ? st->caret : st->anchor;
    return LNV_OK;
}

LnvResult lnv_text_area_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (range.start_byte > range.end_byte ||
        !lnv_wta_is_cp_boundary_(st, range.start_byte) ||
        !lnv_wta_is_cp_boundary_(st, range.end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    st->anchor = range.start_byte;
    st->caret = range.end_byte;
    lnv_wta_sync_prop_and_events_(ui, node, st, false, true);
    return LNV_OK;
}

LnvResult lnv_text_area_replace_range(LnvUi *ui, LnvNode node, LnvTextRange range,
                                      const char *utf8, size_t len)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    char *clean = NULL;
    size_t clean_len = 0u;
    int32_t max_len;
    uint32_t next_c;
    LnvResult r;
    if (utf8 == NULL && len > 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wta_resolve_(ui, node, &st, &n);
    if (r != LNV_OK) return r;
    if (range.start_byte > range.end_byte ||
        !lnv_wta_is_cp_boundary_(st, range.start_byte) ||
        !lnv_wta_is_cp_boundary_(st, range.end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    max_len = lnv_wta_int_(ui, n, LNV_PROP_MAX_LENGTH, 0);
    {
        uint32_t max_cps = 0u;
        if (max_len > 0) {
            uint32_t cur_cps = lnv_wta_count_cps_range_(st, 0u, st->len);
            uint32_t rep_cps = lnv_wta_count_cps_range_(st, range.start_byte,
                                                        range.end_byte - range.start_byte);
            uint32_t kept = cur_cps >= rep_cps ? (cur_cps - rep_cps) : 0u;
            if ((uint32_t)max_len <= kept) {
                clean = (char *)lnv_alloc(ui->alloc, 1u, 1u);
                if (clean == NULL) return LNV_ERR_OUT_OF_MEMORY;
                clean[0] = '\0';
                clean_len = 0u;
            } else {
                max_cps = (uint32_t)max_len - kept;
                r = lnv_wta_sanitize_utf8_(ui->alloc, utf8 != NULL ? utf8 : "", len, max_cps,
                                           LNV_TEXT_AREA_MAX_BYTES, &clean, &clean_len);
                if (r != LNV_OK) return r;
            }
        } else {
            r = lnv_wta_sanitize_utf8_(ui->alloc, utf8 != NULL ? utf8 : "", len, 0u,
                                       LNV_TEXT_AREA_MAX_BYTES, &clean, &clean_len);
            if (r != LNV_OK) return r;
        }
    }
    next_c = range.start_byte + (uint32_t)clean_len;
    r = lnv_wta_apply_splice_(ui, node, st, range.start_byte, range.end_byte,
                              clean, clean_len, next_c, next_c, true);
    lnv_free(ui->alloc, clean, clean_len + 1u, 1u);
    if (r == LNV_OK) lnv_wta_sync_prop_and_events_(ui, node, st, true, true);
    return r;
}

LnvResult lnv_text_area_scroll_to_line(LnvUi *ui, LnvNode node, uint32_t line_index)
{
    LnvUiTextAreaState_ *st = NULL;
    const LnvUiNode_ *n = NULL;
    float lh;
    LnvResult r = lnv_wta_resolve_(ui, node, &st, &n);
    if (r != LNV_OK) return r;
    if (line_index >= st->line_count) return LNV_ERR_INVALID_ARGUMENT;
    lh = lnv_wta_line_height_px_(ui, n);
    st->scroll_y = (float)line_index * lh;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, NULL);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

LnvResult lnv_text_area_undo(LnvUi *ui, LnvNode node)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (st->undo_pos == 0u) return LNV_OK;
    {
        const LnvWtaUndoEntry_ *e = &st->undo[st->undo_pos - 1u];
        r = lnv_wta_apply_splice_(ui, node, st, e->pos, e->pos + e->new_len,
                                  e->old_text, e->old_len, e->before_caret, e->before_anchor, false);
        if (r != LNV_OK) return r;
        --st->undo_pos;
        lnv_wta_sync_prop_and_events_(ui, node, st, true, true);
    }
    return LNV_OK;
}

LnvResult lnv_text_area_redo(LnvUi *ui, LnvNode node)
{
    LnvUiTextAreaState_ *st = NULL;
    LnvResult r = lnv_wta_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    if (st->undo_pos >= st->undo_count) return LNV_OK;
    {
        const LnvWtaUndoEntry_ *e = &st->undo[st->undo_pos];
        r = lnv_wta_apply_splice_(ui, node, st, e->pos, e->pos + e->old_len,
                                  e->new_text, e->new_len, e->after_caret, e->after_anchor, false);
        if (r != LNV_OK) return r;
        ++st->undo_pos;
        lnv_wta_sync_prop_and_events_(ui, node, st, true, true);
    }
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
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static const LnvWidgetCallbacks lnv_cb_text_area_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wta_init_, lnv_wta_fini_, lnv_wta_measure_, NULL, lnv_wta_draw_,
    lnv_wta_event_, lnv_wta_semantics_, lnv_wta_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL,
    lnv_wta_sem_unit_range_, lnv_wta_sem_rects_, lnv_wta_sem_hit_test_,
};

LnvResult lnv_ui_register_widget_text_area(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_text_area_, &lnv_cb_text_area_,
                                             sizeof(LnvUiTextAreaState_),
                                             LNV_ALIGNOF(LnvUiTextAreaState_));
}
