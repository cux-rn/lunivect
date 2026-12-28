/*
 * Lunivect Text - the pieces of a layout that can move by themselves (RFC-0048 §2.1).
 * SPDX-License-Identifier: MIT
 *
 * A file of its own: only programs that ask for pieces link it, and the table of letters that join.
 */
#include "text_internal.h"
#include "text_pieces.h"
#include "joining_data_gen.h"

#include <SheenBidi/SheenBidi.h>

#include <math.h>
#include <string.h>

static bool lnv_piece_is_ws_(uint32_t cp)
{
    SBGeneralCategory cat;
    if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\v' || cp == '\f' || cp == 0x0085u) {
        return true;
    }
    if (cp < 0x0080u) return false;
    cat = SBCodepointGetGeneralCategory(cp);
    return cat == SBGeneralCategoryZS || cat == SBGeneralCategoryZL || cat == SBGeneralCategoryZP;
}

static bool lnv_piece_is_indic_script_(SBScript sc)
{
    switch (sc) {
    case SBScriptDEVA:
    case SBScriptBENG:
    case SBScriptGURU:
    case SBScriptGUJR:
    case SBScriptORYA:
    case SBScriptTAML:
    case SBScriptTELU:
    case SBScriptKNDA:
    case SBScriptMLYM:
    case SBScriptSINH:
    case SBScriptTIBT:
    case SBScriptMYMR:
    case SBScriptKHMR:
    case SBScriptBALI:
    case SBScriptJAVA:
    case SBScriptSUND:
    case SBScriptBATK:
    case SBScriptBUGI:
    case SBScriptCHAM:
    case SBScriptLIMB:
    case SBScriptLEPC:
    case SBScriptMTEI:
    case SBScriptTALU:
    case SBScriptLANA:
    case SBScriptSYLO:
    case SBScriptSAUR:
    case SBScriptRJNG:
    case SBScriptBRAH:
    case SBScriptKTHI:
    case SBScriptCAKM:
    case SBScriptSHRD:
    case SBScriptTAKR:
    case SBScriptGRAN:
    case SBScriptKHOJ:
    case SBScriptSIND:
    case SBScriptMAHJ:
    case SBScriptMODI:
    case SBScriptSIDD:
    case SBScriptTIRH:
    case SBScriptAHOM:
    case SBScriptBHKS:
    case SBScriptMARC:
    case SBScriptNEWA:
    case SBScriptGONM:
    case SBScriptSOYO:
    case SBScriptZANB:
    case SBScriptDOGR:
    case SBScriptGONG:
    case SBScriptMAKA:
    case SBScriptNAND:
    case SBScriptDIAK:
    case SBScriptKAWI:
    case SBScriptTUTG:
    case SBScriptGUKH:
    case SBScriptKRAI:
    case SBScriptTGLG:
    case SBScriptHANO:
    case SBScriptBUHD:
    case SBScriptTAGB:
    case SBScriptKHAR:
    case SBScriptMULT:
        return true;
    default:
        return false;
    }
}

static bool lnv_piece_is_cursive_script_(SBScript sc)
{
    switch (sc) {
    case SBScriptARAB:
    case SBScriptSYRC:
    case SBScriptMAND:
    case SBScriptMANI:
    case SBScriptPHLP:
    case SBScriptCHRS:
    case SBScriptMONG:
    case SBScriptPHAG:
    case SBScriptSOGD:
    case SBScriptOUGR:
    case SBScriptROHG:
    case SBScriptNKOO:
    case SBScriptADLM:
        return true;
    default:
        return false;
    }
}

/* Classify a UTF-8 span [b_start, b_end) for piece chunking. */
typedef struct LnvPieceSpanInfo_ {
    bool all_ws;
    bool has_word_join;  /* contains Joining_Type D/L/R or Indic script */
    bool all_group_ok;   /* safe to absorb into an active cursive/Indic word group */
    SBScript join_script;
} LnvPieceSpanInfo_;

static LnvPieceSpanInfo_ lnv_piece_classify_span_(const char *text, size_t b_start, size_t b_end)
{
    LnvPieceSpanInfo_ info;
    size_t at = b_start;

    info.all_ws = true;
    info.has_word_join = false;
    info.all_group_ok = true;
    info.join_script = SBScriptNil;

    if (text == NULL || b_start >= b_end) return info;

    while (at < b_end) {
        uint32_t cp = lnv_utf8_decode(text, b_end, &at);
        SBScript sc;
        SBGeneralCategory cat;
        bool is_join, is_transp;

        if (lnv_piece_is_ws_(cp)) {
            info.all_group_ok = false;
            continue;
        }
        info.all_ws = false;
        sc = SBCodepointGetScript(cp);
        cat = SBCodepointGetGeneralCategory(cp);
        is_join = lnv_cp_is_joining_dlr_(cp) || lnv_piece_is_indic_script_(sc);
        if (is_join) {
            info.has_word_join = true;
            if (info.join_script == SBScriptNil && sc != SBScriptZINH && sc != SBScriptZYYY) {
                info.join_script = sc;
            }
            continue;
        }
        /* Non-joining letters in cursive scripts (e.g. Arabic Hamza U+0621), combining marks,
         * and format controls (ZWJ/ZWNJ/tatweel) belong to the surrounding cursive/Indic word. */
        is_transp = lnv_piece_is_cursive_script_(sc) || sc == SBScriptZINH ||
                    cat == SBGeneralCategoryMN || cat == SBGeneralCategoryME || cat == SBGeneralCategoryMC ||
                    cat == SBGeneralCategoryCF || cp == 0x0640u;
        if (!is_transp) {
            info.all_group_ok = false;
        } else if (lnv_piece_is_cursive_script_(sc) && info.join_script == SBScriptNil) {
            info.join_script = sc;
        }
    }
    return info;
}

/* End of the UAX #29 grapheme cluster beginning at `at`, scanning only a small window (zero alloc). */
static size_t lnv_piece_grapheme_end_(const char *text, size_t len, size_t at)
{
    size_t most = 16u;
    if (text == NULL || at >= len) return len;
    if (len - at == 1u || (((uint8_t)text[at] | (uint8_t)text[at + 1u]) < 0x80u && text[at] != '\r')) {
        return at + 1u;
    }
    for (;;) {
        size_t n = len - at, end;
        if (n > most) {
            n = most;
            while (n > 1u && ((uint8_t)text[at + n] & 0xC0u) == 0x80u) --n;
        }
        end = lnv_text_next_grapheme(text + at, n, 0u);
        if (end < n || n == len - at || most >= 256u) {
            return at + (end > 0u ? end : 1u);
        }
        most *= 16u;
    }
}

typedef struct LnvPieceBuilder_ {
    const char *text;
    size_t text_len;
    uint32_t line;
    float line_top;
    float line_h;
    LnvTextPieceVisitor_ fn;
    void *user;
    uint32_t count;
    bool stop;

    bool has_cur;
    size_t cur_start;
    size_t cur_end;
    size_t cur_grapheme_end;
    float cur_x0;
    float cur_x1;
    uint8_t cur_bidi;
    bool cur_ellipsis;
    bool cur_word_group;
    SBScript cur_script;
    LnvTextPieceAt_ cur_at;
} LnvPieceBuilder_;

static void lnv_piece_flush_(LnvPieceBuilder_ *pb)
{
    LnvGlyphPiece p;
    float w;
    if (!pb->has_cur || pb->stop) {
        pb->has_cur = false;
        return;
    }
    pb->has_cur = false;
    if (pb->cur_end <= pb->cur_start && !pb->cur_ellipsis) return;
    w = pb->cur_x1 - pb->cur_x0;
    if (w < 0.0f || !isfinite(w)) w = 0.0f;
    p.index = pb->count;
    p.count = 0u; /* filled by callers that know the total */
    p.line = pb->line;
    p.text_start = pb->cur_start;
    p.text_end = pb->cur_end;
    p.box = lnv_rect(pb->cur_x0, pb->line_top, w, pb->line_h);
    pb->count++;
    if (pb->fn != NULL && !pb->fn(pb->user, &p, &pb->cur_at)) {
        pb->stop = true;
    }
}

/* Glyphs `from` to `to` of `run`, for bytes `b_start` to `b_end`. */
static void lnv_piece_push_chunk_(LnvPieceBuilder_ *pb, uint32_t run, uint32_t from, uint32_t to, size_t b_start, size_t b_end,
                                  float x0, float x1, uint8_t bidi_level, bool is_ellipsis)
{
    LnvPieceSpanInfo_ span;
    bool merge = false;

    if (pb->stop || (b_end <= b_start && !is_ellipsis) || b_end > pb->text_len) return;   /* "…" stands for no text at the end */

    if (!is_ellipsis) {
        span = lnv_piece_classify_span_(pb->text, b_start, b_end);
        if (span.all_ws) {
            lnv_piece_flush_(pb);
            return;
        }
    } else {
        span.all_ws = false;
        span.has_word_join = false;
        span.all_group_ok = false;
        span.join_script = SBScriptNil;
    }

    if (pb->has_cur && !is_ellipsis) {
        if (b_start < pb->cur_end) {
            /* Overlapping or reordered cluster bytes always stay in one piece. */
            merge = true;
        } else if (b_start == pb->cur_end) {
            if (!pb->cur_ellipsis && !is_ellipsis && b_start < pb->cur_grapheme_end) {
                /* Still inside the same UAX #29 grapheme cluster (combining mark, skin-tone, ZWJ). */
                merge = true;
            } else if (!pb->cur_ellipsis && !is_ellipsis && pb->cur_bidi == bidi_level) {
                if (pb->cur_word_group && span.all_group_ok) {
                    /* Continue an active cursive/Indic word until whitespace or another script. */
                    if (span.join_script == SBScriptNil || pb->cur_script == SBScriptNil ||
                        span.join_script == pb->cur_script) {
                        merge = true;
                    }
                } else if (span.has_word_join && !pb->cur_word_group) {
                    /* Leading non-joining cursive letter (e.g. Arabic Hamza) followed by joining letter. */
                    LnvPieceSpanInfo_ prev = lnv_piece_classify_span_(pb->text, pb->cur_start, pb->cur_end);
                    if (prev.all_group_ok && prev.join_script != SBScriptNil &&
                        (span.join_script == SBScriptNil || prev.join_script == span.join_script)) {
                        merge = true;
                        pb->cur_word_group = true;
                        pb->cur_script = prev.join_script;
                    }
                }
            }
        }
    }

    if (merge) {
        if (b_end > pb->cur_end) pb->cur_end = b_end;
        if (x0 < pb->cur_x0) pb->cur_x0 = x0;
        if (x1 > pb->cur_x1) pb->cur_x1 = x1;
        if (run == pb->cur_at.run && from == pb->cur_at.to) pb->cur_at.to = to;
        else if (run == pb->cur_at.run && to == pb->cur_at.from) pb->cur_at.from = from;
        else pb->cur_at.more = true;
        if (span.has_word_join) {
            pb->cur_word_group = true;
            if (pb->cur_script == SBScriptNil) pb->cur_script = span.join_script;
        }
        while (pb->cur_grapheme_end < pb->cur_end) {
            size_t nxt = lnv_piece_grapheme_end_(pb->text, pb->text_len, pb->cur_grapheme_end);
            if (nxt <= pb->cur_grapheme_end) break;
            pb->cur_grapheme_end = nxt;
        }
        return;
    }

    lnv_piece_flush_(pb);
    if (pb->stop) return;

    pb->has_cur = true;
    pb->cur_start = b_start;
    pb->cur_end = b_end;
    pb->cur_x0 = x0;
    pb->cur_x1 = x1;
    pb->cur_bidi = bidi_level;
    pb->cur_ellipsis = is_ellipsis;
    pb->cur_word_group = span.has_word_join;
    pb->cur_script = span.join_script;
    pb->cur_at.run = run;
    pb->cur_at.from = from;
    pb->cur_at.to = to;
    pb->cur_at.more = false;
    pb->cur_grapheme_end = is_ellipsis ? b_end : lnv_piece_grapheme_end_(pb->text, pb->text_len, b_start);
    while (!is_ellipsis && pb->cur_grapheme_end < b_end) {
        size_t nxt = lnv_piece_grapheme_end_(pb->text, pb->text_len, pb->cur_grapheme_end);
        if (nxt <= pb->cur_grapheme_end) break;
        pb->cur_grapheme_end = nxt;
    }
}

static void lnv_piece_visit_run_(LnvPieceBuilder_ *pb, const LnvTextLayout *layout, uint32_t index)
{
    const LnvTextRunInternal_ *run = &layout->runs[index];
    uint32_t g0, ng;
    bool rtl;

    if (run->is_ellipsis) {
        lnv_piece_push_chunk_(pb, index, 0u, run->pub.glyph_count, run->pub.text_start, run->pub.text_end,
                              run->x_min, run->x_max, run->pub.bidi_level, true);
        return;
    }

    ng = run->pub.glyph_count;
    if (ng == 0u) return;
    g0 = run->glyph_offset;
    rtl = (run->pub.bidi_level & 1u) != 0u;

    if (!rtl) {
        float pen_x = run->x_min;
        uint32_t gi = 0u;
        while (gi < ng && !pb->stop) {
            size_t cl = layout->glyph_clusters[g0 + gi];
            uint32_t gj = gi + 1u;
            float adv = layout->glyph_advances[g0 + gi];
            float gx0 = pen_x, gx1;
            size_t b_start, b_end;

            while (gj < ng && layout->glyph_clusters[g0 + gj] == cl) {
                adv += layout->glyph_advances[g0 + gj];
                gj++;
            }
            gx1 = gx0 + adv;
            pen_x = gx1;

            b_start = cl;
            b_end = (gj < ng && layout->glyph_clusters[g0 + gj] > cl) ? layout->glyph_clusters[g0 + gj] : run->pub.text_end;
            if (b_start < run->pub.text_start) b_start = run->pub.text_start;
            if (b_start > run->pub.text_end) b_start = run->pub.text_end;
            if (b_end < b_start) b_end = b_start;
            if (b_end > run->pub.text_end) b_end = run->pub.text_end;
            lnv_piece_push_chunk_(pb, index, gi, gj, b_start, b_end, gx0, gx1, run->pub.bidi_level, false);
            gi = gj;
        }
    } else {
        /* RTL glyphs are stored visually left-to-right (descending byte cluster); walk backwards for reading order. */
        float pen_x = run->x_max;
        uint32_t gi_end = ng;
        while (gi_end > 0u && !pb->stop) {
            uint32_t gi = gi_end - 1u;
            size_t cl = layout->glyph_clusters[g0 + gi];
            float adv = layout->glyph_advances[g0 + gi];
            float gx1 = pen_x, gx0;
            size_t b_start, b_end;

            while (gi > 0u && layout->glyph_clusters[g0 + gi - 1u] == cl) {
                gi--;
                adv += layout->glyph_advances[g0 + gi];
            }
            gx0 = gx1 - adv;
            pen_x = gx0;

            b_start = cl;
            b_end = (gi > 0u && layout->glyph_clusters[g0 + gi - 1u] > cl) ? layout->glyph_clusters[g0 + gi - 1u] : run->pub.text_end;
            if (b_start < run->pub.text_start) b_start = run->pub.text_start;
            if (b_start > run->pub.text_end) b_start = run->pub.text_end;
            if (b_end < b_start) b_end = b_start;
            if (b_end > run->pub.text_end) b_end = run->pub.text_end;
            lnv_piece_push_chunk_(pb, index, gi, gi_end, b_start, b_end, gx0, gx1, run->pub.bidi_level, false);
            gi_end = gi;
        }
    }
}

/* Where a run is in reading order: a "…" that stands for nothing is before the text that begins there. */
static size_t lnv_piece_run_at_(const LnvTextRunInternal_ *run)
{
    return run->pub.text_start * 2u + (run->is_ellipsis ? 0u : 1u);
}

uint32_t lnv_text_layout_visit_pieces_(const LnvTextLayout *layout, LnvTextPieceVisitor_ fn, void *user)
{
    LnvPieceBuilder_ pb;
    uint32_t li, run_cursor = 0u;

    if (layout == NULL || layout->line_count == 0u || layout->run_count == 0u) return 0u;

    memset(&pb, 0, sizeof(pb));
    pb.text = layout->text;
    pb.text_len = layout->text_len;
    pb.fn = fn;
    pb.user = user;

    for (li = 0u; li < layout->line_count && !pb.stop; ++li) {
        const LnvTextLine *ln = &layout->lines[li];
        uint32_t r_begin, r_end, r_count, step;
        float line_h = ln->ascent + ln->descent + ln->gap;
        float line_top = ln->baseline - ln->ascent - ln->gap * 0.5f;
        bool has_prev = false, up, down;
        size_t prev_start = 0u;
        uint32_t prev_ri = 0u, next[64], next_n = 0u, next_at = 0u;

        if (line_h <= 0.0f) {
            line_h = ln->ascent + ln->descent;
            line_top = ln->baseline - ln->ascent;
        }
        if (line_h < 0.0f || !isfinite(line_h)) line_h = 0.0f;
        if (!isfinite(line_top)) line_top = 0.0f;

        while (run_cursor < layout->run_count && layout->runs[run_cursor].pub.line < li) {
            run_cursor++;
        }
        r_begin = run_cursor;
        while (run_cursor < layout->run_count && layout->runs[run_cursor].pub.line == li) {
            run_cursor++;
        }
        r_end = run_cursor;
        r_count = r_end - r_begin;
        if (r_count == 0u) continue;

        pb.line = li;
        pb.line_top = line_top;
        pb.line_h = line_h;
        pb.has_cur = false;

        /* The runs of this line in reading order. Nearly always they lie that way, or just the other way round. */
        up = down = true;
        for (step = r_begin + 1u; step < r_end; ++step) {
            const size_t before = lnv_piece_run_at_(&layout->runs[step - 1u]), here = lnv_piece_run_at_(&layout->runs[step]);
            up = up && here >= before;
            down = down && here < before;
        }
        for (step = 0u; step < r_count && !pb.stop; ++step) {
            uint32_t ri;
            if (up || down) {
                lnv_piece_visit_run_(&pb, layout, up ? r_begin + step : r_end - 1u - step);
                continue;
            }
            if (next_at == next_n) {   /* the next of them, as many as there is room for */
                next_n = next_at = 0u;
                for (ri = r_begin; ri < r_end; ++ri) {
                    const size_t ts = lnv_piece_run_at_(&layout->runs[ri]);
                    uint32_t k = next_n;
                    if (has_prev && (ts < prev_start || (ts == prev_start && ri <= prev_ri))) continue;
                    while (k > 0u && lnv_piece_run_at_(&layout->runs[next[k - 1u]]) > ts) --k;
                    if (k == sizeof(next) / sizeof(next[0])) continue;
                    if (next_n == sizeof(next) / sizeof(next[0])) next_n--;
                    memmove(&next[k + 1u], &next[k], (size_t)(next_n - k) * sizeof(next[0]));
                    next[k] = ri;
                    next_n++;
                }
                if (next_n == 0u) break;
                has_prev = true;
                prev_ri = next[next_n - 1u];
                prev_start = lnv_piece_run_at_(&layout->runs[prev_ri]);
            }
            lnv_piece_visit_run_(&pb, layout, next[next_at++]);
        }
        lnv_piece_flush_(&pb);
    }
    return pb.count;
}

uint32_t lnv_text_layout_piece_count(const LnvTextLayout *layout)
{
    return lnv_text_layout_visit_pieces_(layout, NULL, NULL);
}

typedef struct LnvPiecePickCtx_ {
    uint32_t target;
    bool found;
    LnvGlyphPiece piece;
} LnvPiecePickCtx_;

static bool lnv_piece_pick_cb_(void *user, const LnvGlyphPiece *p, const LnvTextPieceAt_ *at)
{
    LnvPiecePickCtx_ *ctx = (LnvPiecePickCtx_ *)user;
    LNV_UNUSED(at);
    if (p->index == ctx->target) {
        ctx->piece = *p;
        ctx->found = true;
    }
    return true; /* keep counting to populate piece.count in one pass */
}

bool lnv_text_layout_piece(const LnvTextLayout *layout, uint32_t index, LnvGlyphPiece *out_piece)
{
    LnvPiecePickCtx_ ctx;
    uint32_t total;
    if (layout == NULL || out_piece == NULL) return false;
    memset(&ctx, 0, sizeof(ctx));
    ctx.target = index;
    total = lnv_text_layout_visit_pieces_(layout, lnv_piece_pick_cb_, &ctx);
    if (!ctx.found) return false;
    ctx.piece.count = total;
    *out_piece = ctx.piece;
    return true;
}

bool lnv_text_layout_decoration_has_color_(const LnvTextLayout *layout, uint32_t index)
{
    if (layout == NULL || layout->dec_lines == NULL || index >= layout->decoration_count) return false;
    return (layout->dec_lines[index] & LNV_TEXT_DEC_EXPLICIT_COLOR_) != 0u;
}

void lnv_text_layout_piece_glyphs_(const LnvTextLayout *layout, const LnvGlyphPiece *piece,
                                   LnvTextGlyphSliceVisitor_ fn, void *user)
{
    uint32_t lo = 0u, hi, ri;
    if (layout == NULL || piece == NULL || fn == NULL || layout->run_count == 0u) return;

    hi = layout->run_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (layout->runs[mid].pub.line < piece->line) lo = mid + 1u;
        else hi = mid;
    }

    for (ri = lo; ri < layout->run_count; ++ri) {
        const LnvTextRunInternal_ *run = &layout->runs[ri];
        uint32_t g0, ng, gi;
        if (run->pub.line > piece->line) break;
        ng = run->pub.glyph_count;
        if (ng == 0u) continue;
        if (run->is_ellipsis) {   /* always a piece of its own */
            if (run->pub.text_start == piece->text_start && run->pub.text_end == piece->text_end) fn(user, ri, 0u, ng);
            continue;
        }
        if (run->pub.text_end <= piece->text_start || run->pub.text_start >= piece->text_end) continue;
        g0 = run->glyph_offset;
        gi = 0u;
        while (gi < ng) {
            size_t cl = layout->glyph_clusters[g0 + gi];
            if (cl >= piece->text_start && cl < piece->text_end) {
                uint32_t s_start = gi;
                gi++;
                while (gi < ng) {
                    size_t c2 = layout->glyph_clusters[g0 + gi];
                    if (c2 < piece->text_start || c2 >= piece->text_end) break;
                    gi++;
                }
                fn(user, ri, s_start, gi - s_start);
            } else {
                gi++;
            }
        }
    }
}
