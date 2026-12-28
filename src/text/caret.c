/*
 * Lunivect Text - hit testing, carets (incl. GDEF LigCaretList & bidi split carets),
 * selection rectangles and visual/logical movement (RFC-0008 §6, ADR-0005 decision 9).
 * SPDX-License-Identifier: MIT
 */
#include "text_internal.h"

#include <graphemebreak.h>
#include <hb-ot.h>
#include <wordbreak.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Internal visual grapheme box geometry --------------------------------------------------- */

typedef struct CtClusterBox_ {
    size_t b_start;      /* UTF-8 byte start (inclusive) */
    size_t b_end;        /* UTF-8 byte end (exclusive) */
    float x0;            /* visual left edge, DIP */
    float x1;            /* visual right edge, DIP */
    uint8_t bidi_level;
    bool rtl;
} CtClusterBox_;

typedef struct CtBoxList_ {
    const LnvAllocator *alloc;
    CtClusterBox_ *items;
    uint32_t count;
    uint32_t cap;
    CtClusterBox_ inline_buf[64];
} CtBoxList_;

static void ct_boxlist_init(CtBoxList_ *bl, const LnvAllocator *alloc)
{
    bl->alloc = alloc;
    bl->items = bl->inline_buf;
    bl->count = 0u;
    bl->cap = 64u;
}

static void ct_boxlist_destroy(CtBoxList_ *bl)
{
    if (bl->items != NULL && bl->items != bl->inline_buf) {
        lnv_free(bl->alloc, bl->items, (size_t)bl->cap * sizeof(CtClusterBox_), LNV_TEXT_ALIGNOF(CtClusterBox_));
    }
    bl->items = NULL;
    bl->count = 0u;
    bl->cap = 0u;
}

static bool ct_boxlist_push(CtBoxList_ *bl, const CtClusterBox_ *box)
{
    if (bl->count == bl->cap) {
        uint32_t nc = bl->cap * 2u;
        size_t nb = 0u;
        CtClusterBox_ *na;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(CtClusterBox_), &nb)) return false;
        na = (CtClusterBox_ *)lnv_alloc(bl->alloc, nb, LNV_TEXT_ALIGNOF(CtClusterBox_));
        if (na == NULL) return false;
        memcpy(na, bl->items, (size_t)bl->count * sizeof(CtClusterBox_));
        if (bl->items != bl->inline_buf) {
            lnv_free(bl->alloc, bl->items, (size_t)bl->cap * sizeof(CtClusterBox_), LNV_TEXT_ALIGNOF(CtClusterBox_));
        }
        bl->items = na;
        bl->cap = nc;
    }
    bl->items[bl->count++] = *box;
    return true;
}

static void ct_line_vertical_box(const LnvTextLine *ln, float *out_top, float *out_height)
{
    float line_h = ln->ascent + ln->descent + ln->gap;
    float top = ln->baseline - ln->ascent - ln->gap * 0.5f;
    if (line_h <= 0.0f) {
        line_h = ln->ascent + ln->descent;
        top = ln->baseline - ln->ascent;
    }
    *out_top = top;
    *out_height = line_h;
}

/* Check if the line ends with a hard break (\n, \r\n, \r, \v, \f, U+0085, U+2028, U+2029),
 * and return the byte offset immediately BEFORE the hard break (or ln->end if none). */
static size_t ct_line_content_end(const LnvTextLayout *layout, const LnvTextLine *ln)
{
    const char *s = layout->text;
    size_t e = ln->end;
    if (s == NULL || e <= ln->start) return e;
    if (e - ln->start >= 2u && s[e - 2u] == '\r' && s[e - 1u] == '\n') return e - 2u;
    if (s[e - 1u] == '\n' || s[e - 1u] == '\r' || s[e - 1u] == '\v' || s[e - 1u] == '\f') return e - 1u;
    if (e - ln->start >= 2u && (unsigned char)s[e - 2u] == 0xC2u && (unsigned char)s[e - 1u] == 0x85u) return e - 2u;
    if (e - ln->start >= 3u && (unsigned char)s[e - 3u] == 0xE2u && (unsigned char)s[e - 2u] == 0x80u &&
        ((unsigned char)s[e - 1u] == 0xA8u || (unsigned char)s[e - 1u] == 0xA9u)) {
        return e - 3u;
    }
    return e;
}

/* Snap `offset` to the nearest UAX #29 grapheme cluster boundary; warn once in Debug builds (RFC-0008 §6). */
static size_t ct_snap_offset(const LnvTextLayout *layout, size_t offset)
{
    size_t len = layout->text_len;
    size_t b0 = 0u, b1 = len;
    size_t seg_start = 0u, seg_end = len;
    size_t seg_len;
    char stack_gb[512];
    char *gb = NULL;

    if (offset >= len) return len;
    if (offset == 0u || layout->text == NULL) return 0u;

    /* Restrict boundary scan to the owning line when possible (line starts/ends are grapheme boundaries). */
    if (layout->line_count > 0u) {
        uint32_t lo = 0u, hi = layout->line_count;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2u;
            if (layout->lines[mid].end <= offset) lo = mid + 1u;
            else hi = mid;
        }
        if (lo < layout->line_count && offset >= layout->lines[lo].start && offset <= layout->lines[lo].end) {
            seg_start = layout->lines[lo].start;
            seg_end = layout->lines[lo].end;
            if (offset == seg_start || offset == seg_end) return offset;
        }
    }

    seg_len = seg_end - seg_start;
    lnv_text_init_unibreak_once_();
    if (seg_len <= sizeof(stack_gb)) {
        gb = stack_gb;
    } else if (layout->alloc != NULL) {
        gb = (char *)lnv_alloc(layout->alloc, seg_len, 1u);
    }

    if (gb != NULL) {
        size_t rel = offset - seg_start;
        size_t p;
        lnv_text_perf_add_boundary_pass_();
        set_graphemebreaks_utf8((const utf8_t *)(layout->text + seg_start), seg_len, "", gb);
        if (rel > 0u && gb[rel - 1u] == (char)GRAPHEMEBREAK_BREAK) {
            if (gb != stack_gb) lnv_free(layout->alloc, gb, seg_len, 1u);
            return offset; /* already on an exact grapheme boundary */
        }
        b0 = seg_start;
        for (p = rel; p > 0u; --p) {
            if (gb[p - 1u] == (char)GRAPHEMEBREAK_BREAK) {
                b0 = seg_start + p;
                break;
            }
        }
        b1 = seg_end;
        for (p = rel; p < seg_len; ++p) {
            if (gb[p] == (char)GRAPHEMEBREAK_BREAK) {
                b1 = seg_start + p + 1u;
                break;
            }
        }
        if (gb != stack_gb) lnv_free(layout->alloc, gb, seg_len, 1u);
    } else {
        b0 = lnv_text_boundary_step_alloc_(layout->alloc, layout->text, len, offset, NULL, false, false);
        b1 = lnv_text_boundary_step_alloc_(layout->alloc, layout->text, len, b0, NULL, false, true);
        if (b1 == offset) return offset;
    }

#if !defined(NDEBUG)
    {
        static LnvAtomicU32 g_ct_warned_non_boundary = {0u};
        if (lnv_atomic_fetch_add_u32(&g_ct_warned_non_boundary, 1u, LNV_ORDER_RELAXED) == 0u &&
            layout->fonts != NULL && layout->fonts->engine != NULL && layout->fonts->engine->ctx != NULL) {
            LNV_LOG_WARNF(layout->fonts->engine->ctx, "text",
                          "byte offset %zu is not on a grapheme cluster boundary; snapping to nearest boundary",
                          offset);
        }
    }
#endif
    return (offset - b0 <= b1 - offset) ? b0 : b1;
}

/* Build visual left-to-right grapheme cluster boxes for a single line. */
static void ct_build_line_boxes(const LnvTextLayout *layout, uint32_t line_idx, CtBoxList_ *bl)
{
    uint32_t lo = 0u, hi = layout->run_count, ri;
    const LnvTextLine *ln = line_idx < layout->line_count ? &layout->lines[line_idx] : NULL;
    size_t line_start = ln != NULL ? ln->start : 0u;
    size_t line_end = ln != NULL ? ln->end : 0u;
    size_t line_len = (line_end > line_start && line_end <= layout->text_len) ? (line_end - line_start) : 0u;
    char stack_gb[512];
    char *line_gb = NULL;

    if (line_len > 0u && layout->text != NULL) {
        lnv_text_init_unibreak_once_();
        if (line_len <= sizeof(stack_gb)) {
            line_gb = stack_gb;
        } else if (layout->alloc != NULL) {
            line_gb = (char *)lnv_alloc(layout->alloc, line_len, 1u);
        }
        if (line_gb != NULL) {
            lnv_text_perf_add_boundary_pass_();
            set_graphemebreaks_utf8((const utf8_t *)(layout->text + line_start), line_len, "", line_gb);
        }
    }

    /* Runs are emitted in non-decreasing line order; binary-search first run of `line_idx`. */
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (layout->runs[mid].pub.line < line_idx) lo = mid + 1u;
        else hi = mid;
    }

    for (ri = lo; ri < layout->run_count; ++ri) {
        const LnvTextRunInternal_ *run = &layout->runs[ri];
        bool rtl;
        uint32_t g0, ng, gi;
        float pen_x;

        if (run->pub.line > line_idx) break;
        if (run->is_ellipsis) {
            if (run->pub.text_end > run->pub.text_start) {
                CtClusterBox_ bx;
                bx.b_start = run->pub.text_start;
                bx.b_end = run->pub.text_end;
                bx.x0 = run->x_min;
                bx.x1 = run->x_max;
                bx.bidi_level = run->pub.bidi_level;
                bx.rtl = (run->pub.bidi_level & 1u) != 0u;
                (void)ct_boxlist_push(bl, &bx);
            }
            continue;
        }
        if (run->pub.glyph_count == 0u) continue;
        rtl = (run->pub.bidi_level & 1u) != 0u;
        g0 = run->glyph_offset;
        ng = run->pub.glyph_count;
        pen_x = run->x_min;

        gi = 0u;
        while (gi < ng) {
            size_t cl_byte = layout->glyph_clusters[g0 + gi];
            uint32_t gj = gi + 1u;
            float grp_adv = layout->glyph_advances[g0 + gi];
            float gx0 = pen_x, gx1;
            size_t b_start, b_end;

            while (gj < ng && layout->glyph_clusters[g0 + gj] == cl_byte) {
                grp_adv += layout->glyph_advances[g0 + gj];
                gj++;
            }
            gx1 = gx0 + grp_adv;
            pen_x = gx1;

            /* Determine byte interval [b_start, b_end) covered by this HarfBuzz cluster group. */
            b_start = cl_byte;
            if (!rtl) {
                if (gj < ng && layout->glyph_clusters[g0 + gj] > b_start) {
                    b_end = layout->glyph_clusters[g0 + gj];
                } else {
                    b_end = run->pub.text_end;
                }
            } else {
                if (gi > 0u && layout->glyph_clusters[g0 + gi - 1u] > b_start) {
                    b_end = layout->glyph_clusters[g0 + gi - 1u];
                } else {
                    b_end = run->pub.text_end;
                }
            }
            if (b_start > run->pub.text_end) b_start = run->pub.text_end;
            if (b_end < b_start) b_end = b_start;
            if (b_end > run->pub.text_end) b_end = run->pub.text_end;

            /* Count UAX #29 grapheme clusters inside [b_start, b_end). */
            {
                size_t sub_starts[33];
                uint32_t k = 0u;
                size_t cur = b_start;

                while (cur < b_end && k < 32u) {
                    size_t nxt;
                    if (line_gb != NULL && cur >= line_start && b_end <= line_end) {
                        size_t p;
                        nxt = b_end;
                        for (p = cur; p < b_end; ++p) {
                            if (line_gb[p - line_start] == (char)GRAPHEMEBREAK_BREAK) {
                                nxt = p + 1u;
                                break;
                            }
                        }
                    } else {
                        nxt = lnv_text_boundary_step_alloc_(layout->alloc, layout->text, layout->text_len,
                                                            cur, NULL, false, true);
                    }
                    if (nxt <= cur) nxt = cur + 1u;
                    if (nxt > b_end) nxt = b_end;
                    sub_starts[k++] = cur;
                    cur = nxt;
                }
                sub_starts[k] = b_end;

                if (k == 0u) {
                    /* Degenerate empty cluster: skip */
                } else if (k == 1u) {
                    CtClusterBox_ bx;
                    bx.b_start = sub_starts[0];
                    bx.b_end = sub_starts[1];
                    bx.x0 = gx0;
                    bx.x1 = gx1;
                    bx.bidi_level = run->pub.bidi_level;
                    bx.rtl = rtl;
                    (void)ct_boxlist_push(bl, &bx);
                } else {
                    /* Multi-grapheme ligature (ADR-0005 decision 9 & RFC-0008 §6):
                     * Prefer GDEF LigCaretList when present; fall back to equal division (RTL right-to-left). */
                    float cuts[33];
                    bool used_gdef = false;
                    uint32_t m;

                    if (run->pub.face != NULL && (gj - gi) == 1u) {
                        hb_position_t hb_carets[32];
                        unsigned int cc = k - 1u;
                        unsigned int got = hb_ot_layout_get_ligature_carets(
                            run->pub.face->hb_font, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR,
                            (hb_codepoint_t)layout->glyphs[g0 + gi], 0u, &cc, hb_carets);
                        if (got >= k - 1u && cc == k - 1u) {
                            float scale = run->pub.size / (float)run->pub.face->upem;
                            bool mono = true;
                            if (!rtl) {
                                cuts[0] = gx0;
                                cuts[k] = gx1;
                                for (m = 0u; m < k - 1u; ++m) {
                                    cuts[m + 1u] = gx0 + (float)hb_carets[m] * scale;
                                    if (cuts[m + 1u] < cuts[m] || cuts[m + 1u] > gx1) mono = false;
                                }
                            } else {
                                /* Logical m=0 is rightmost; convert GDEF descending carets to visual ascending. */
                                cuts[0] = gx0;
                                cuts[k] = gx1;
                                for (m = 0u; m < k - 1u; ++m) {
                                    float cx = gx0 + (float)hb_carets[(k - 2u) - m] * scale;
                                    cuts[m + 1u] = cx;
                                    if (cuts[m + 1u] < cuts[m] || cuts[m + 1u] > gx1) mono = false;
                                }
                            }
                            if (mono) used_gdef = true;
                        }
                    }

                    if (!used_gdef) {
                        float step = (gx1 - gx0) / (float)k;
                        for (m = 0u; m <= k; ++m) {
                            cuts[m] = (m == k) ? gx1 : (gx0 + step * (float)m);
                        }
                    }

                    /* Emit in visual left-to-right order:
                     * LTR: visual v = logical v; RTL: visual v = logical (k - 1 - v). */
                    for (m = 0u; m < k; ++m) {
                        uint32_t log_idx = rtl ? (k - 1u - m) : m;
                        CtClusterBox_ bx;
                        bx.b_start = sub_starts[log_idx];
                        bx.b_end = sub_starts[log_idx + 1u];
                        bx.x0 = cuts[m];
                        bx.x1 = cuts[m + 1u];
                        bx.bidi_level = run->pub.bidi_level;
                        bx.rtl = rtl;
                        (void)ct_boxlist_push(bl, &bx);
                    }
                }
            }

            gi = gj;
        }
    }

    if (line_gb != NULL && line_gb != stack_gb) {
        lnv_free(layout->alloc, line_gb, line_len, 1u);
    }
}

/* Determine which line owns `(offset, affinity)`. */
static uint32_t ct_find_line_for_pos(const LnvTextLayout *layout, size_t offset, LnvTextAffinity affinity)
{
    uint32_t li;
    if (layout->line_count == 0u) return 0u;

    for (li = 0u; li < layout->line_count; ++li) {
        const LnvTextLine *ln = &layout->lines[li];
        size_t content_end = ct_line_content_end(layout, ln);
        bool has_hard_break = (content_end < ln->end);

        if (offset < ln->start) return li > 0u ? (li - 1u) : 0u;
        if (offset < content_end) return li;

        if (offset == content_end) {
            if (has_hard_break || li + 1u == layout->line_count) return li;
            /* Soft-wrap boundary: UPSTREAM stays at end of line `li`, DOWNSTREAM moves to `li + 1`. */
            if (affinity == LNV_TEXT_AFFINITY_UPSTREAM) return li;
            return li + 1u;
        }
        /* If offset is inside the hard-break sequence (e.g. between \r and \n), clamp to this line. */
        if (offset < ln->end) return li;
    }
    return layout->line_count - 1u;
}

static LnvTextPosition ct_visual_line_start_pos(const LnvTextLine *ln, const CtBoxList_ *bl)
{
    LnvTextPosition pos;
    if (bl->count == 0u) {
        pos.offset = ln->start;
        pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    } else if (bl->items[0].rtl) {
        pos.offset = bl->items[0].b_end;
        pos.affinity = LNV_TEXT_AFFINITY_UPSTREAM;
    } else {
        pos.offset = bl->items[0].b_start;
        pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    }
    return pos;
}

static LnvTextPosition ct_visual_line_end_pos(const LnvTextLine *ln, const CtBoxList_ *bl)
{
    LnvTextPosition pos;
    if (bl->count == 0u) {
        pos.offset = ln->start;
        pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    } else {
        const CtClusterBox_ *last = &bl->items[bl->count - 1u];
        if (last->rtl) {
            pos.offset = last->b_start;
            pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        } else {
            pos.offset = last->b_end;
            pos.affinity = LNV_TEXT_AFFINITY_UPSTREAM;
        }
    }
    return pos;
}

/* Map `(offset, affinity)` to its visual slot `0..bl->count` on line `li` (slot `s` sits at left of box `s`). */
static uint32_t ct_find_visual_slot(const LnvTextLine *ln, const CtBoxList_ *bl, size_t offset,
                                    LnvTextAffinity affinity)
{
    uint32_t i;
    int32_t up_slot = -1;
    int32_t down_slot = -1;
    int32_t inside_slot = -1;

    for (i = 0u; i < bl->count; ++i) {
        const CtClusterBox_ *bx = &bl->items[i];
        if (bx->b_end == offset) {
            up_slot = bx->rtl ? (int32_t)i : (int32_t)(i + 1u);
        }
        if (bx->b_start == offset) {
            down_slot = bx->rtl ? (int32_t)(i + 1u) : (int32_t)i;
        }
        if (bx->b_start < offset && offset < bx->b_end) {
            inside_slot = bx->rtl ? (int32_t)(i + 1u) : (int32_t)i;
        }
    }

    if (affinity == LNV_TEXT_AFFINITY_UPSTREAM) {
        if (up_slot >= 0) return (uint32_t)up_slot;
        if (down_slot >= 0) return (uint32_t)down_slot;
    } else {
        if (down_slot >= 0) return (uint32_t)down_slot;
        if (up_slot >= 0) return (uint32_t)up_slot;
    }
    if (inside_slot >= 0) return (uint32_t)inside_slot;
    /* Fallback: trailing space or empty line -> visual logical end of line */
    return ln->rtl ? 0u : bl->count;
}

static LnvTextPosition ct_pos_at_visual_slot(const LnvTextLine *ln, const CtBoxList_ *bl, uint32_t slot,
                                             bool moved_right)
{
    LnvTextPosition pos;
    if (bl->count == 0u) {
        pos.offset = ln->start;
        pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        return pos;
    }
    if (slot == 0u) return ct_visual_line_start_pos(ln, bl);
    if (slot >= bl->count) return ct_visual_line_end_pos(ln, bl);

    if (moved_right) {
        /* Trailing edge of box `slot - 1` */
        const CtClusterBox_ *prev = &bl->items[slot - 1u];
        pos.offset = prev->rtl ? prev->b_start : prev->b_end;
        pos.affinity = prev->rtl ? LNV_TEXT_AFFINITY_DOWNSTREAM : LNV_TEXT_AFFINITY_UPSTREAM;
    } else {
        /* Leading edge of box `slot` */
        const CtClusterBox_ *cur = &bl->items[slot];
        pos.offset = cur->rtl ? cur->b_end : cur->b_start;
        pos.affinity = cur->rtl ? LNV_TEXT_AFFINITY_UPSTREAM : LNV_TEXT_AFFINITY_DOWNSTREAM;
    }
    return pos;
}

/* ---- Public API (RFC-0008 §6) ---------------------------------------------------------------- */

bool lnv_text_layout_hit_test(const LnvTextLayout *layout, LnvVec2 point, LnvTextPosition *out_position)
{
    uint32_t li, best_li = 0u;
    float best_dy = 1e30f;
    bool inside_y = false;
    bool inside_x = false;
    const LnvTextLine *ln;
    CtBoxList_ bl;

    if (out_position != NULL) {
        out_position->offset = 0u;
        out_position->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    }
    if (layout == NULL || out_position == NULL || layout->line_count == 0u) return false;

    for (li = 0u; li < layout->line_count; ++li) {
        float top, h, bot, dy;
        ct_line_vertical_box(&layout->lines[li], &top, &h);
        bot = top + h;
        if (point.y >= top && point.y <= bot) {
            best_li = li;
            inside_y = true;
            break;
        }
        dy = (point.y < top) ? (top - point.y) : (point.y - bot);
        if (dy < best_dy) {
            best_dy = dy;
            best_li = li;
        }
    }

    ln = &layout->lines[best_li];
    ct_boxlist_init(&bl, layout->alloc);
    ct_build_line_boxes(layout, best_li, &bl);

    if (bl.count == 0u) {
        out_position->offset = ln->start;
        out_position->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        inside_x = (point.x >= ln->x && point.x <= ln->x + ln->width);
    } else {
        float x_first = bl.items[0].x0;
        float x_last = bl.items[bl.count - 1u].x1;
        inside_x = (point.x >= x_first && point.x <= x_last);

        if (point.x <= x_first) {
            *out_position = ct_visual_line_start_pos(ln, &bl);
        } else if (point.x >= x_last) {
            *out_position = ct_visual_line_end_pos(ln, &bl);
        } else {
            uint32_t bi = 0u;
            uint32_t best_bi = 0u;
            float best_dx = 1e30f;
            for (bi = 0u; bi < bl.count; ++bi) {
                const CtClusterBox_ *bx = &bl.items[bi];
                if (point.x >= bx->x0 && point.x <= bx->x1) {
                    best_bi = bi;
                    break;
                }
                {
                    float dx = (point.x < bx->x0) ? (bx->x0 - point.x) : (point.x - bx->x1);
                    if (dx < best_dx) {
                        best_dx = dx;
                        best_bi = bi;
                    }
                }
            }
            {
                const CtClusterBox_ *bx = &bl.items[best_bi];
                float mid = (bx->x0 + bx->x1) * 0.5f;
                bool left_half = (point.x < mid);
                if (left_half) {
                    out_position->offset = bx->rtl ? bx->b_end : bx->b_start;
                    out_position->affinity = bx->rtl ? LNV_TEXT_AFFINITY_UPSTREAM : LNV_TEXT_AFFINITY_DOWNSTREAM;
                } else {
                    out_position->offset = bx->rtl ? bx->b_start : bx->b_end;
                    out_position->affinity = bx->rtl ? LNV_TEXT_AFFINITY_DOWNSTREAM : LNV_TEXT_AFFINITY_UPSTREAM;
                }
            }
        }
    }

    ct_boxlist_destroy(&bl);
    return inside_y && inside_x;
}

void lnv_text_layout_caret(const LnvTextLayout *layout, LnvTextPosition position, LnvTextCaret *out_caret)
{
    size_t off;
    uint32_t li, i;
    const LnvTextLine *ln;
    float top, h;
    CtBoxList_ bl;
    bool has_up = false, has_down = false, has_inside = false;
    float x_up = 0.0f, x_down = 0.0f, x_inside = 0.0f;
    float primary_x = 0.0f, secondary_x = 0.0f;
    bool has_secondary = false;

    if (out_caret == NULL) return;
    memset(out_caret, 0, sizeof(*out_caret));
    if (layout == NULL || layout->line_count == 0u) return;

    off = ct_snap_offset(layout, position.offset);
    li = ct_find_line_for_pos(layout, off, position.affinity);
    ln = &layout->lines[li];
    ct_line_vertical_box(ln, &top, &h);

    ct_boxlist_init(&bl, layout->alloc);
    ct_build_line_boxes(layout, li, &bl);

    for (i = 0u; i < bl.count; ++i) {
        const CtClusterBox_ *bx = &bl.items[i];
        if (bx->b_end == off) {
            x_up = bx->rtl ? bx->x0 : bx->x1;
            has_up = true;
        }
        if (bx->b_start == off) {
            x_down = bx->rtl ? bx->x1 : bx->x0;
            has_down = true;
        }
        if (bx->b_start < off && off < bx->b_end) {
            x_inside = bx->rtl ? bx->x1 : bx->x0;
            has_inside = true;
        }
    }

    if (has_up && has_down) {
        if (fabsf(x_up - x_down) > 0.01f) {
            /* Bidi direction boundary: return both primary and secondary carets (RFC-0008 §6). */
            has_secondary = true;
            if (position.affinity == LNV_TEXT_AFFINITY_UPSTREAM) {
                primary_x = x_up;
                secondary_x = x_down;
            } else {
                primary_x = x_down;
                secondary_x = x_up;
            }
        } else {
            primary_x = (position.affinity == LNV_TEXT_AFFINITY_UPSTREAM) ? x_up : x_down;
        }
    } else if (has_up) {
        primary_x = x_up;
    } else if (has_down) {
        primary_x = x_down;
    } else if (has_inside) {
        primary_x = x_inside;
    } else if (bl.count > 0u) {
        /* End of line (e.g. after trailing spaces on soft wrap) */
        primary_x = ln->rtl ? bl.items[0].x0 : bl.items[bl.count - 1u].x1;
    } else {
        primary_x = ln->x;
    }

    out_caret->primary = lnv_rect(primary_x, top, 0.0f, h);
    if (has_secondary) {
        out_caret->secondary = lnv_rect(secondary_x, top, 0.0f, h);
        out_caret->has_secondary = true;
    }
    out_caret->line = li;

    ct_boxlist_destroy(&bl);
}

uint32_t lnv_text_layout_selection_rects(const LnvTextLayout *layout, size_t start, size_t end,
                                         LnvRect *rects, uint32_t capacity)
{
    uint32_t total = 0u;
    uint32_t li;

    if (layout == NULL || layout->line_count == 0u || start == end) return 0u;
    if (start > end) {
        size_t tmp = start;
        start = end;
        end = tmp;
    }
    start = ct_snap_offset(layout, start);
    end = ct_snap_offset(layout, end);
    if (start >= end) return 0u;

    for (li = 0u; li < layout->line_count; ++li) {
        const LnvTextLine *ln = &layout->lines[li];
        float top, h;
        CtBoxList_ bl;
        uint32_t i;
        bool in_span = false;
        float sx0 = 0.0f, sx1 = 0.0f;

        if (ln->end <= start || ln->start >= end) continue;
        ct_line_vertical_box(ln, &top, &h);
        ct_boxlist_init(&bl, layout->alloc);
        ct_build_line_boxes(layout, li, &bl);

        for (i = 0u; i < bl.count; ++i) {
            const CtClusterBox_ *bx = &bl.items[i];
            bool sel = (bx->b_start < end && bx->b_end > start);
            if (sel) {
                if (!in_span) {
                    sx0 = bx->x0;
                    sx1 = bx->x1;
                    in_span = true;
                } else if (fabsf(bx->x0 - sx1) < 0.5f) {
                    sx1 = bx->x1;
                } else {
                    if (rects != NULL && total < capacity) {
                        rects[total] = lnv_rect(sx0, top, sx1 - sx0, h);
                    }
                    total++;
                    sx0 = bx->x0;
                    sx1 = bx->x1;
                }
            } else if (in_span) {
                if (rects != NULL && total < capacity) {
                    rects[total] = lnv_rect(sx0, top, sx1 - sx0, h);
                }
                total++;
                in_span = false;
            }
        }
        if (in_span) {
            if (rects != NULL && total < capacity) {
                rects[total] = lnv_rect(sx0, top, sx1 - sx0, h);
            }
            total++;
        }

        ct_boxlist_destroy(&bl);
    }

    return total;
}

static bool ct_is_word_start_byte(const LnvTextLayout *layout, const char *word_brks, size_t byte_off)
{
    size_t prev, next;
    if (byte_off == 0u || byte_off >= layout->text_len) return true;
    if (word_brks != NULL) {
        return word_brks[byte_off - 1u] == (char)WORDBREAK_BREAK;
    }
    prev = lnv_text_boundary_step_alloc_(layout->alloc, layout->text, layout->text_len, byte_off, NULL, true, false);
    next = lnv_text_boundary_step_alloc_(layout->alloc, layout->text, layout->text_len, prev, NULL, true, true);
    return next == byte_off;
}

LnvTextPosition lnv_text_layout_move(const LnvTextLayout *layout, LnvTextPosition from, LnvTextMovement movement)
{
    LnvTextPosition res;
    size_t off;
    uint32_t li;
    const LnvTextLine *ln;
    CtBoxList_ bl;

    res.offset = 0u;
    res.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    if (layout == NULL || layout->line_count == 0u) return res;

    off = ct_snap_offset(layout, from.offset);
    res.offset = off;
    res.affinity = from.affinity;

    if (movement == LNV_TEXT_MOVE_NEXT) {
        res.offset = lnv_text_boundary_step_alloc_(layout->alloc, layout->text, layout->text_len,
                                                   off, NULL, false, true);
        res.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        return res;
    }
    if (movement == LNV_TEXT_MOVE_PREV) {
        res.offset = lnv_text_boundary_step_alloc_(layout->alloc, layout->text, layout->text_len,
                                                   off, NULL, false, false);
        res.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        return res;
    }

    li = ct_find_line_for_pos(layout, off, from.affinity);
    ln = &layout->lines[li];
    ct_boxlist_init(&bl, layout->alloc);
    ct_build_line_boxes(layout, li, &bl);

    if (movement == LNV_TEXT_MOVE_LINE_START) {
        res = ct_visual_line_start_pos(ln, &bl);
    } else if (movement == LNV_TEXT_MOVE_LINE_END) {
        res = ct_visual_line_end_pos(ln, &bl);
    } else if (movement == LNV_TEXT_MOVE_RIGHT) {
        uint32_t slot = ct_find_visual_slot(ln, &bl, off, from.affinity);
        if (slot < bl.count) {
            res = ct_pos_at_visual_slot(ln, &bl, slot + 1u, true);
        } else if (li + 1u < layout->line_count) {
            CtBoxList_ next_bl;
            ct_boxlist_init(&next_bl, layout->alloc);
            ct_build_line_boxes(layout, li + 1u, &next_bl);
            res = ct_visual_line_start_pos(&layout->lines[li + 1u], &next_bl);
            ct_boxlist_destroy(&next_bl);
        }
    } else if (movement == LNV_TEXT_MOVE_LEFT) {
        uint32_t slot = ct_find_visual_slot(ln, &bl, off, from.affinity);
        if (slot > 0u) {
            res = ct_pos_at_visual_slot(ln, &bl, slot - 1u, false);
        } else if (li > 0u) {
            CtBoxList_ prev_bl;
            ct_boxlist_init(&prev_bl, layout->alloc);
            ct_build_line_boxes(layout, li - 1u, &prev_bl);
            res = ct_visual_line_end_pos(&layout->lines[li - 1u], &prev_bl);
            ct_boxlist_destroy(&prev_bl);
        }
    } else if (movement == LNV_TEXT_MOVE_WORD_RIGHT || movement == LNV_TEXT_MOVE_WORD_LEFT) {
        uint32_t slot = ct_find_visual_slot(ln, &bl, off, from.affinity);
        bool found = false;
        char stack_wb[512];
        char *word_brks = NULL;

        if (layout->text != NULL && layout->text_len > 0u) {
            lnv_text_init_unibreak_once_();
            if (layout->text_len <= sizeof(stack_wb)) {
                word_brks = stack_wb;
            } else if (layout->alloc != NULL) {
                word_brks = (char *)lnv_alloc(layout->alloc, layout->text_len, 1u);
            }
            if (word_brks != NULL) {
                lnv_text_perf_add_boundary_pass_();
                set_wordbreaks_utf8((const utf8_t *)layout->text, layout->text_len, "", word_brks);
            }
        }

        if (movement == LNV_TEXT_MOVE_WORD_RIGHT) {
            uint32_t s = slot + 1u;
            while (s <= bl.count) {
                LnvTextPosition cand = ct_pos_at_visual_slot(ln, &bl, s, true);
                if (s == bl.count || ct_is_word_start_byte(layout, word_brks, cand.offset)) {
                    res = cand;
                    found = true;
                    break;
                }
                s++;
            }
            if (!found && li + 1u < layout->line_count) {
                CtBoxList_ next_bl;
                ct_boxlist_init(&next_bl, layout->alloc);
                ct_build_line_boxes(layout, li + 1u, &next_bl);
                res = ct_visual_line_start_pos(&layout->lines[li + 1u], &next_bl);
                ct_boxlist_destroy(&next_bl);
            }
        } else {
            if (slot > 0u) {
                uint32_t s = slot - 1u;
                for (;;) {
                    LnvTextPosition cand = ct_pos_at_visual_slot(ln, &bl, s, false);
                    if (s == 0u || ct_is_word_start_byte(layout, word_brks, cand.offset)) {
                        res = cand;
                        found = true;
                        break;
                    }
                    s--;
                }
            }
            if (!found && li > 0u) {
                CtBoxList_ prev_bl;
                ct_boxlist_init(&prev_bl, layout->alloc);
                ct_build_line_boxes(layout, li - 1u, &prev_bl);
                res = ct_visual_line_end_pos(&layout->lines[li - 1u], &prev_bl);
                ct_boxlist_destroy(&prev_bl);
            }
        }

        if (word_brks != NULL && word_brks != stack_wb) {
            lnv_free(layout->alloc, word_brks, layout->text_len, 1u);
        }
    }

    ct_boxlist_destroy(&bl);
    return res;
}
