/*
 * Lunivect UI - Workbench CommandPalette widget & ref-counted async cancellation token
 * (RFC-0028 §5, T5-WB-04).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_workbench.h"
#include "lunivect/core/atomic.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LNV_WCP_DEFAULT_W     560.0f
#define LNV_WCP_MIN_W         220.0f
#define LNV_WCP_SEARCH_H       44.0f
#define LNV_WCP_ROW_H          34.0f
#define LNV_WCP_EMPTY_H        56.0f
#define LNV_WCP_PAD_X          10.0f
#define LNV_WCP_PAD_Y           8.0f
#define LNV_WCP_MAX_LIST_H    340.0f
#define LNV_WCP_ICON_SZ        16.0f
#define LNV_WCP_ICON_GAP        8.0f
#define LNV_WCP_SHORTCUT_GAP   12.0f
#define LNV_WCP_DETAIL_GAP      8.0f
#define LNV_WCP_MAX_SHORTCUT_B 64u
#define LNV_WCP_MAX_ICON_B    128u
#define LNV_WCP_LABEL_TIER  10000000
#define LNV_WCP_CONTIG_TIER  1000000
#define LNV_WCP_MIXED_PROVIDER_RESERVE 50u

/* ==== Ref-counted opaque cancellation token (allocated via CRT so workers outliving LnvUi stay safe) ==== */

struct LnvPaletteQuery {
    LnvAtomicU32 refcount;
    LnvAtomicU32 cancelled;
    uint64_t palette_instance_id;
    LnvPaletteProviderId provider_id;
    uint64_t epoch;
    uint32_t max_results;
    size_t text_len;
    char text[LNV_PALETTE_MAX_QUERY_BYTES + 1u];
};

static LnvAtomicU64 g_wcp_next_instance_id_ = { 1u };

static LnvPaletteQuery *lnv_wcp_query_create_(uint64_t palette_inst_id, LnvPaletteProviderId prov_id,
                                              uint64_t epoch, const char *text, size_t len,
                                              uint32_t max_results)
{
    LnvPaletteQuery *q = (LnvPaletteQuery *)malloc(sizeof(LnvPaletteQuery));
    if (q == NULL) return NULL;
    memset(q, 0, sizeof(*q));
    lnv_atomic_store_u32(&q->refcount, 1u, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&q->cancelled, 0u, LNV_ORDER_RELAXED);
    q->palette_instance_id = palette_inst_id;
    q->provider_id = prov_id;
    q->epoch = epoch;
    q->max_results = (max_results == 0u || max_results > LNV_PALETTE_MAX_RESULTS)
                         ? LNV_PALETTE_MAX_RESULTS
                         : max_results;
    if (len > LNV_PALETTE_MAX_QUERY_BYTES) len = LNV_PALETTE_MAX_QUERY_BYTES;
    if (text != NULL && len > 0u) {
        memcpy(q->text, text, len);
    }
    q->text[len] = '\0';
    q->text_len = len;
    return q;
}

void lnv_palette_query_retain(LnvPaletteQuery *query)
{
    if (query == NULL) return;
    (void)lnv_atomic_fetch_add_u32(&query->refcount, 1u, LNV_ORDER_RELAXED);
}

void lnv_palette_query_release(LnvPaletteQuery *query)
{
    if (query == NULL) return;
    if (lnv_atomic_fetch_sub_u32(&query->refcount, 1u, LNV_ORDER_ACQ_REL) == 1u) {
        free(query);
    }
}

bool lnv_palette_query_is_cancelled(const LnvPaletteQuery *query)
{
    if (query == NULL) return true;
    return lnv_atomic_load_u32(&query->cancelled, LNV_ORDER_ACQUIRE) != 0u;
}

const char *lnv_palette_query_text(const LnvPaletteQuery *query, size_t *out_len)
{
    if (query == NULL) {
        if (out_len != NULL) *out_len = 0u;
        return "";
    }
    if (out_len != NULL) *out_len = query->text_len;
    return query->text;
}

uint32_t lnv_palette_query_max_results(const LnvPaletteQuery *query)
{
    if (query == NULL) return 0u;
    return query->max_results;
}

/* ==== Deterministic O(n+m) UTF-8 Fuzzy Matcher (RFC-0028 §5.1) =============================== */

static bool lnv_wcp_is_utf8_boundary_(const char *s, size_t len, size_t off)
{
    if (off == 0u || off == len) return true;
    if (off > len) return false;
    return (((unsigned char)s[off]) & 0xC0u) != 0x80u;
}

static uint32_t lnv_wcp_decode_cp_(const char *s, size_t len, size_t pos, size_t *out_next)
{
    unsigned char b0;
    if (pos >= len) {
        if (out_next != NULL) *out_next = len;
        return 0u;
    }
    b0 = (unsigned char)s[pos];
    if (b0 < 0x80u) {
        if (out_next != NULL) *out_next = pos + 1u;
        return (uint32_t)b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && pos + 1u < len && (((unsigned char)s[pos + 1u]) & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)((unsigned char)s[pos + 1u] & 0x3Fu);
        if (out_next != NULL) *out_next = pos + 2u;
        return (cp >= 0x80u) ? cp : 0xFFFFFFFFu;
    }
    if ((b0 & 0xF0u) == 0xE0u && pos + 2u < len &&
        (((unsigned char)s[pos + 1u]) & 0xC0u) == 0x80u &&
        (((unsigned char)s[pos + 2u]) & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                      ((uint32_t)((unsigned char)s[pos + 1u] & 0x3Fu) << 6) |
                      (uint32_t)((unsigned char)s[pos + 2u] & 0x3Fu);
        if (out_next != NULL) *out_next = pos + 3u;
        return (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) ? cp : 0xFFFFFFFFu;
    }
    if ((b0 & 0xF8u) == 0xF0u && pos + 3u < len &&
        (((unsigned char)s[pos + 1u]) & 0xC0u) == 0x80u &&
        (((unsigned char)s[pos + 2u]) & 0xC0u) == 0x80u &&
        (((unsigned char)s[pos + 3u]) & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                      ((uint32_t)((unsigned char)s[pos + 1u] & 0x3Fu) << 12) |
                      ((uint32_t)((unsigned char)s[pos + 2u] & 0x3Fu) << 6) |
                      (uint32_t)((unsigned char)s[pos + 3u] & 0x3Fu);
        if (out_next != NULL) *out_next = pos + 4u;
        return (cp >= 0x10000u && cp <= 0x10FFFFu) ? cp : 0xFFFFFFFFu;
    }
    if (out_next != NULL) *out_next = pos + 1u;
    return 0xFFFFFFFFu;
}

static bool lnv_wcp_is_lower_ascii_(unsigned char c) { return c >= 'a' && c <= 'z'; }
static bool lnv_wcp_is_upper_ascii_(unsigned char c) { return c >= 'A' && c <= 'Z'; }

static bool lnv_wcp_is_sep_(unsigned char c)
{
    return c == ' ' || c == '.' || c == '_' || c == '/' || c == '-' || c == ':' || c == '\t';
}

static bool lnv_wcp_is_word_boundary_(const char *s, size_t pos)
{
    unsigned char prev, cur;
    if (pos == 0u) return true;
    prev = (unsigned char)s[pos - 1u];
    cur = (unsigned char)s[pos];
    if (lnv_wcp_is_sep_(prev)) return true;
    if (lnv_wcp_is_lower_ascii_(prev) && lnv_wcp_is_upper_ascii_(cur)) return true;
    return false;
}

/* rv430 B9 + NB1: codepoint-based matcher.
 * Pass 1 tries contiguous codepoint-substring match (preferring word boundary over mid-word).
 * Pass 2 falls back to codepoint subsequence match. Exact UTF-8 byte spans only. */
static bool lnv_wcp_token_match_(const char *tok, size_t tok_len,
                                 const char *cand, size_t cand_len,
                                 bool record_spans,
                                 bool *out_is_contig,
                                 uint32_t *out_contig, uint32_t *out_boundary,
                                 uint32_t *out_first_pos,
                                 LnvWcpSpan_ *spans, uint32_t *span_count)
{
    uint32_t tok_cps[LNV_PALETTE_MAX_QUERY_BYTES];
    uint32_t tok_n = 0u;
    size_t tp = 0u, ci = 0u;
    bool found_any = false, found_bd = false;
    size_t best_start = 0u, best_end = 0u;
    uint32_t sc = (span_count != NULL) ? *span_count : 0u;

    if (out_is_contig != NULL) *out_is_contig = false;
    if (tok_len == 0u) {
        if (out_is_contig != NULL) *out_is_contig = true;
        if (out_contig != NULL) *out_contig = 0u;
        if (out_boundary != NULL) *out_boundary = 0u;
        if (out_first_pos != NULL) *out_first_pos = 0u;
        return true;
    }
    if (cand == NULL || cand_len < tok_len) return false;

    while (tp < tok_len && tok_n < LNV_PALETTE_MAX_QUERY_BYTES) {
        size_t nt = tp;
        uint32_t cp = lnv_wcp_decode_cp_(tok, tok_len, tp, &nt);
        if (cp == 0xFFFFFFFFu) return false;
        tok_cps[tok_n++] = lnv_w_fold_cp_(cp);
        tp = nt;
    }
    if (tok_n == 0u) return false;

    /* Pass 1: contiguous codepoint substring match (earliest word-boundary hit wins). */
    while (ci < cand_len) {
        size_t next_ci = ci;
        uint32_t c0 = lnv_w_fold_cp_(lnv_wcp_decode_cp_(cand, cand_len, ci, &next_ci));
        if (c0 == tok_cps[0]) {
            size_t scan = next_ci;
            uint32_t k = 1u;
            while (k < tok_n && scan < cand_len) {
                size_t ns = scan;
                uint32_t ck = lnv_w_fold_cp_(lnv_wcp_decode_cp_(cand, cand_len, scan, &ns));
                if (ck != tok_cps[k]) break;
                scan = ns;
                k++;
            }
            if (k == tok_n) {
                bool at_bd = lnv_wcp_is_word_boundary_(cand, ci);
                if (!found_any || (at_bd && !found_bd)) {
                    found_any = true;
                    found_bd = at_bd;
                    best_start = ci;
                    best_end = scan;
                    if (found_bd) break;
                }
            }
        }
        ci = next_ci;
    }
    if (found_any) {
        if (record_spans && sc < LNV_PALETTE_MAX_HIGHLIGHT_SPANS) {
            spans[sc].start = (uint32_t)best_start;
            spans[sc].len = (uint32_t)(best_end - best_start);
            sc++;
        }
        if (out_is_contig != NULL) *out_is_contig = true;
        if (out_contig != NULL) *out_contig = tok_n;
        if (out_boundary != NULL) *out_boundary = found_bd ? 1u : 0u;
        if (out_first_pos != NULL) *out_first_pos = (uint32_t)best_start;
        if (span_count != NULL) *span_count = sc;
        return true;
    }

    /* Pass 2: fallback codepoint subsequence match (never splits multi-byte UTF-8). */
    {
        uint32_t ti = 0u, contig = 0u, boundary = 0u, first_pos = 0u;
        size_t prev_end = SIZE_MAX;
        bool got_first = false;
        ci = 0u;
        while (ti < tok_n && ci < cand_len) {
            size_t next_ci = ci;
            uint32_t cc = lnv_w_fold_cp_(lnv_wcp_decode_cp_(cand, cand_len, ci, &next_ci));
            if (cc == tok_cps[ti]) {
                uint32_t cp_bytes = (uint32_t)(next_ci - ci);
                if (!got_first) {
                    got_first = true;
                    first_pos = (uint32_t)ci;
                }
                if (prev_end != SIZE_MAX && ci == prev_end) {
                    contig++;
                    if (record_spans && sc > 0u &&
                        spans[sc - 1u].start + spans[sc - 1u].len == (uint32_t)ci) {
                        spans[sc - 1u].len += cp_bytes;
                    } else if (record_spans && sc < LNV_PALETTE_MAX_HIGHLIGHT_SPANS) {
                        spans[sc].start = (uint32_t)ci;
                        spans[sc].len = cp_bytes;
                        sc++;
                    }
                } else {
                    if (lnv_wcp_is_word_boundary_(cand, ci)) boundary++;
                    if (record_spans && sc < LNV_PALETTE_MAX_HIGHLIGHT_SPANS) {
                        spans[sc].start = (uint32_t)ci;
                        spans[sc].len = cp_bytes;
                        sc++;
                    }
                }
                prev_end = next_ci;
                ti++;
            }
            ci = next_ci;
        }
        if (ti != tok_n) return false;
        if (out_is_contig != NULL) *out_is_contig = false;
        if (out_contig != NULL) *out_contig = contig;
        if (out_boundary != NULL) *out_boundary = boundary;
        if (out_first_pos != NULL) *out_first_pos = first_pos;
        if (span_count != NULL) *span_count = sc;
        return true;
    }
}

static void lnv_wcp_sort_merge_spans_(LnvWcpSpan_ *spans, uint32_t *count)
{
    uint32_t i, j, w = 0u, n = *count;
    for (i = 1u; i < n; ++i) {
        LnvWcpSpan_ key = spans[i];
        j = i;
        while (j > 0u && spans[j - 1u].start > key.start) {
            spans[j] = spans[j - 1u];
            j--;
        }
        spans[j] = key;
    }
    for (i = 0u; i < n; ++i) {
        if (w > 0u && spans[i].start <= spans[w - 1u].start + spans[w - 1u].len) {
            uint32_t end_a = spans[w - 1u].start + spans[w - 1u].len;
            uint32_t end_b = spans[i].start + spans[i].len;
            spans[w - 1u].len = ((end_b > end_a) ? end_b : end_a) - spans[w - 1u].start;
        } else {
            spans[w++] = spans[i];
        }
    }
    *count = w;
}

void lnv_wcp_fuzzy_match_cmd_(const char *query, size_t query_len,
                              const char *label, const char *name, const char *category,
                              LnvWcpMatchResult_ *out)
{
    size_t l_len = (label != NULL) ? strlen(label) : 0u;
    size_t n_len = (name != NULL) ? strlen(name) : 0u;
    size_t c_len = (category != NULL) ? strlen(category) : 0u;
    size_t p = 0u;
    uint32_t total_contig = 0u, total_boundary = 0u, first_pos = UINT32_MAX;
    uint32_t tok_count = 0u;
    bool all_in_label = true;
    bool all_contig = true;
    uint32_t sc = 0u;

    memset(out, 0, sizeof(*out));
    if (query == NULL || query_len == 0u) {
        out->matched = true;
        out->label_tier = true;
        out->score = LNV_WCP_LABEL_TIER + LNV_WCP_CONTIG_TIER;
        return;
    }

    while (p < query_len) {
        size_t start, tlen;
        bool is_cg = false;
        uint32_t cg = 0u, bd = 0u, fp = 0u;
        while (p < query_len && (query[p] == ' ' || query[p] == '\t')) p++;
        if (p >= query_len) break;
        start = p;
        while (p < query_len && query[p] != ' ' && query[p] != '\t') p++;
        tlen = p - start;
        tok_count++;

        if (l_len > 0u &&
            lnv_wcp_token_match_(query + start, tlen, label, l_len, true, &is_cg, &cg, &bd, &fp, out->spans, &sc)) {
            if (!is_cg) all_contig = false;
            total_contig += cg;
            total_boundary += bd;
            if (fp < first_pos) first_pos = fp;
        } else {
            all_in_label = false;
            if (n_len > 0u &&
                lnv_wcp_token_match_(query + start, tlen, name, n_len, false, &is_cg, &cg, &bd, &fp, NULL, NULL)) {
                if (!is_cg) all_contig = false;
                total_contig += cg;
                total_boundary += bd;
                if (fp < first_pos) first_pos = fp;
            } else if (c_len > 0u &&
                       lnv_wcp_token_match_(query + start, tlen, category, c_len, false, &is_cg, &cg, &bd, &fp, NULL, NULL)) {
                if (!is_cg) all_contig = false;
                total_contig += cg;
                total_boundary += bd;
                if (fp < first_pos) first_pos = fp;
            } else {
                memset(out, 0, sizeof(*out));
                return;
            }
        }
    }

    if (tok_count == 0u) {
        out->matched = true;
        out->label_tier = true;
        out->score = LNV_WCP_LABEL_TIER + LNV_WCP_CONTIG_TIER;
        return;
    }
    if (sc > 1u) lnv_wcp_sort_merge_spans_(out->spans, &sc);
    if (first_pos == UINT32_MAX) first_pos = 0u;

    out->matched = true;
    out->label_tier = all_in_label;
    out->contig_hits = total_contig;
    out->boundary_hits = total_boundary;
    out->first_pos = first_pos;
    out->span_count = sc;
    {
        int32_t s = (all_in_label ? LNV_WCP_LABEL_TIER : 0) + (all_contig ? LNV_WCP_CONTIG_TIER : 0);
        int32_t fp_pen = (int32_t)(first_pos > 500u ? 500u : first_pos);
        int32_t len_pen = (int32_t)((l_len > 500u ? 500u : l_len) / 4u);
        if (all_contig) {
            int32_t bd_pts = (int32_t)((total_boundary > 40u ? 40u : total_boundary) * 10000u);
            int32_t cg_pts = (int32_t)((total_contig > 1000u ? 1000u : total_contig) * 100u);
            out->score = s + bd_pts + cg_pts - fp_pen - len_pen;
        } else {
            int32_t cg_pts = (int32_t)((total_contig > 1000u ? 1000u : total_contig) * 200u);
            int32_t bd_pts = (int32_t)((total_boundary > 500u ? 500u : total_boundary) * 40u);
            out->score = s + cg_pts + bd_pts - fp_pen - len_pen;
        }
    }
}

/* ==== Palette Widget State =================================================================== */

typedef struct LnvWcpProvider_ {
    LnvPaletteProviderId id;
    char prefix[LNV_PALETTE_MAX_PREFIX_BYTES + 1u];
    size_t prefix_len;
    char placeholder[129];
    LnvPaletteQueryFn query;
    LnvPaletteExecuteFn execute;
    void *user;
} LnvWcpProvider_;

typedef struct LnvWcpItem_ {
    uint64_t item_id;
    LnvCommand builtin_cmd;
    char *label;
    size_t label_len;
    char *detail;
    size_t detail_len;
    char *shortcut;
    size_t shortcut_len;
    char *icon_name;
    int32_t score;
    LnvTextByteSpan highlights[LNV_PALETTE_MAX_HIGHLIGHT_SPANS];
    uint32_t highlight_count;
    bool enabled;
    LnvUiTextCache_ label_tc;
    LnvUiTextCache_ detail_tc;
    LnvUiTextCache_ shortcut_tc;
} LnvWcpItem_;

typedef struct LnvWcpBuiltinCand_ {
    LnvCommand cmd;
    LnvWcpMatchResult_ mr;
    size_t label_len;
    uint32_t reg_order;
} LnvWcpBuiltinCand_;

typedef struct LnvUiCommandPaletteState_ {
    LnvNode self_handle;
    uint64_t instance_id;
    uint64_t next_provider_id;
    uint64_t next_epoch;
    LnvNode input_tf;
    LnvSubscription tf_key_sub;
    LnvSubscription tf_change_sub;
    LnvCommandListenerId cmd_listener;
    LnvNode previous_focus;
    LnvNode scope_focus;     /* rv430 NB5: inherits ToolBar->previous_focus when opened from ToolBar */
    LnvViewportId open_viewport;
    bool is_open;
    bool in_open_setup;
    bool restoring_focus;
    bool closing_for_exec;
    bool mixed_mode;         /* rv430 NB6: true when prefix "" provider merges with built-in commands */
    bool query_final;        /* rv430 B11: tracks is_final for "Searching…" empty state */
    bool cmd_refresh_pending;/* rv430b 2.2: coalesce command changes into one next-frame refresh */
    LnvWcpProvider_ providers[LNV_PALETTE_MAX_PROVIDERS];
    uint32_t provider_count;
    LnvPaletteProviderId active_provider_id; /* 0 = built-in only; >0 with mixed_mode = merged */
    LnvPaletteQuery *active_query;
    LnvWcpItem_ *items;
    uint32_t item_count;
    uint32_t item_cap;
    LnvWcpItem_ *mixed_builtins;
    uint32_t mixed_builtin_count;
    int32_t selected_idx;
    int32_t hovered_idx;
    bool press_active;
    bool touch_active;
    uint64_t pressed_item_id;
    bool pressed_is_builtin;
    uint64_t press_pointer_id;
    LnvPointerType press_pointer_type;
    LnvVec2 press_pos;
    float press_scroll_y;
    bool press_moved;
    float scroll_y;
    float list_rect_y;
    float list_rect_h;
    float row_h;
    LnvUiTextCache_ empty_tc;
    char last_query[LNV_PALETTE_MAX_QUERY_BYTES + 1u];
    size_t last_query_len;
    bool has_submitted_results;
} LnvUiCommandPaletteState_;

static bool lnv_wcp_is_palette_(const LnvUiNode_ *n)
{
    return n != NULL && n->widget_id == LNV_WIDGET_COMMAND_PALETTE && n->widget_state != NULL;
}

static void lnv_wcp_free_item_(LnvUi *ui, LnvWcpItem_ *it)
{
    if (it->label != NULL) {
        lnv_free(ui->alloc, it->label, it->label_len + 1u, 1u);
        it->label = NULL;
    }
    if (it->detail != NULL) {
        lnv_free(ui->alloc, it->detail, it->detail_len + 1u, 1u);
        it->detail = NULL;
    }
    if (it->shortcut != NULL) {
        lnv_free(ui->alloc, it->shortcut, it->shortcut_len + 1u, 1u);
        it->shortcut = NULL;
    }
    if (it->icon_name != NULL) {
        lnv_free(ui->alloc, it->icon_name, strlen(it->icon_name) + 1u, 1u);
        it->icon_name = NULL;
    }
    lnv_w_text_cache_fini_(ui, &it->label_tc);
    lnv_w_text_cache_fini_(ui, &it->detail_tc);
    lnv_w_text_cache_fini_(ui, &it->shortcut_tc);
}

static size_t lnv_wcp_utf8_truncate_len_(const char *s, size_t len, size_t max_bytes)
{
    size_t n;
    if (s == NULL || len == 0u) return 0u;
    if (len <= max_bytes) return len;
    n = max_bytes;
    while (n > 0u && (((unsigned char)s[n]) & 0xC0u) == 0x80u) {
        n--;
    }
    if (n < len && n > 0u) {
        size_t next = n;
        if (lnv_wcp_decode_cp_(s, len, n, &next) != 0xFFFFFFFFu && next > max_bytes) {
            /* Do not emit a partial trailing multi-byte sequence. */
            return n;
        }
    }
    return n;
}

static void lnv_wcp_free_item_array_(LnvUi *ui, LnvWcpItem_ *arr, uint32_t count, uint32_t cap)
{
    uint32_t i;
    if (arr == NULL) return;
    for (i = 0u; i < count; ++i) {
        lnv_wcp_free_item_(ui, &arr[i]);
    }
    lnv_free(ui->alloc, arr, (size_t)cap * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
}

static void lnv_wcp_clear_items_(LnvUi *ui, LnvUiCommandPaletteState_ *st)
{
    lnv_wcp_free_item_array_(ui, st->items, st->item_count, st->item_cap);
    st->items = NULL;
    st->item_count = 0u;
    st->item_cap = 0u;
    st->selected_idx = -1;
    st->hovered_idx = -1;
    st->scroll_y = 0.0f;
}

static void lnv_wcp_clear_mixed_builtins_(LnvUi *ui, LnvUiCommandPaletteState_ *st)
{
    lnv_wcp_free_item_array_(ui, st->mixed_builtins, st->mixed_builtin_count, st->mixed_builtin_count);
    st->mixed_builtins = NULL;
    st->mixed_builtin_count = 0u;
}

static void lnv_wcp_stable_sort_items_(LnvWcpItem_ *arr, uint32_t count)
{
    uint32_t i, j;
    for (i = 1u; i < count; ++i) {
        LnvWcpItem_ key = arr[i];
        j = i;
        while (j > 0u && arr[j - 1u].score < key.score) {
            arr[j] = arr[j - 1u];
            j--;
        }
        arr[j] = key;
    }
}

static LnvResult lnv_wcp_clone_item_(LnvUi *ui, const LnvWcpItem_ *src, LnvWcpItem_ *dst)
{
    uint32_t s;
    memset(dst, 0, sizeof(*dst));
    dst->item_id = src->item_id;
    dst->builtin_cmd = src->builtin_cmd;
    dst->score = src->score;
    dst->enabled = src->enabled;
    dst->highlight_count = src->highlight_count;
    for (s = 0u; s < src->highlight_count; ++s) dst->highlights[s] = src->highlights[s];
    if (src->label != NULL) {
        dst->label_len = src->label_len;
        dst->label = lnv_uival_strdup_(ui->alloc, src->label, src->label_len);
        if (dst->label == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    if (src->detail != NULL) {
        dst->detail_len = src->detail_len;
        dst->detail = lnv_uival_strdup_(ui->alloc, src->detail, src->detail_len);
        if (dst->detail == NULL) {
            lnv_wcp_free_item_(ui, dst);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    if (src->shortcut != NULL) {
        dst->shortcut_len = src->shortcut_len;
        dst->shortcut = lnv_uival_strdup_(ui->alloc, src->shortcut, src->shortcut_len);
        if (dst->shortcut == NULL) {
            lnv_wcp_free_item_(ui, dst);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    if (src->icon_name != NULL) {
        dst->icon_name = lnv_uival_strdup_(ui->alloc, src->icon_name, strlen(src->icon_name));
        if (dst->icon_name == NULL) {
            lnv_wcp_free_item_(ui, dst);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    return LNV_OK;
}

static int32_t lnv_wcp_find_item_by_id_(const LnvWcpItem_ *arr, uint32_t count,
                                        uint64_t item_id, bool is_builtin)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        bool is_b = (arr[i].builtin_cmd.id != 0u);
        if (is_b == is_builtin && arr[i].item_id == item_id) {
            return (int32_t)i;
        }
    }
    return -1;
}

static int32_t lnv_wcp_restore_selected_by_id_(const LnvWcpItem_ *arr, uint32_t count,
                                               bool had_sel, uint64_t sel_id, bool sel_is_builtin)
{
    if (count == 0u) return -1;
    if (had_sel) {
        int32_t idx = lnv_wcp_find_item_by_id_(arr, count, sel_id, sel_is_builtin);
        if (idx >= 0) return idx;
    }
    return 0;
}

static void lnv_wcp_cancel_active_query_(LnvUiCommandPaletteState_ *st)
{
    if (st->active_query != NULL) {
        lnv_atomic_store_u32(&st->active_query->cancelled, 1u, LNV_ORDER_RELEASE);
        lnv_palette_query_release(st->active_query);
        st->active_query = NULL;
    }
    st->next_epoch++;
}

static const LnvWcpProvider_ *lnv_wcp_find_provider_const_(const LnvUiCommandPaletteState_ *st,
                                                           LnvPaletteProviderId id)
{
    uint32_t i;
    if (id == 0u) return NULL;
    for (i = 0u; i < st->provider_count; ++i) {
        if (st->providers[i].id == id) return &st->providers[i];
    }
    return NULL;
}

static const LnvWcpProvider_ *lnv_wcp_match_prefix_(const LnvUiCommandPaletteState_ *st,
                                                    const char *raw, size_t raw_len,
                                                    size_t *out_strip)
{
    const LnvWcpProvider_ *best = NULL;
    size_t best_len = 0u;
    uint32_t i;
    if (out_strip != NULL) *out_strip = 0u;
    for (i = 0u; i < st->provider_count; ++i) {
        const LnvWcpProvider_ *pr = &st->providers[i];
        if (pr->prefix_len == 0u) {
            if (best == NULL) {
                best = pr;
                best_len = 0u;
            }
        } else if (raw_len >= pr->prefix_len &&
                   memcmp(raw, pr->prefix, pr->prefix_len) == 0 &&
                   pr->prefix_len > best_len) {
            best = pr;
            best_len = pr->prefix_len;
        }
    }
    if (best != NULL && out_strip != NULL) *out_strip = best_len;
    return best;
}

static void lnv_wcp_announce_results_(LnvUi *ui, LnvNode palette, uint32_t count)
{
    if (count == 0u) {
        const char *msg = lnv_ui_get_builtin_str_(ui, LNV_UI_STR_PALETTE_EMPTY);
        size_t len = strlen(msg);
        if (len > 0u) {
            lnv_uisem_notify_live_(ui, lnv_semantic_id_node(palette), LNV_LIVE_POLITE, msg, len);
        }
        return;
    }
    {
        LnvStrBuf sb;
        lnv_strbuf_init(&sb, ui->alloc);
        if (lnv_ui_append_builtin_str_(ui, LNV_UI_STR_PALETTE_COUNT, count, 0u, &sb) == LNV_OK && sb.len > 0u) {
            lnv_uisem_notify_live_(ui, lnv_semantic_id_node(palette), LNV_LIVE_POLITE, lnv_strbuf_cstr(&sb), sb.len);
        }
        lnv_strbuf_destroy(&sb);
    }
}

static void lnv_wcp_clamp_scroll_(LnvUiCommandPaletteState_ *st)
{
    float total_h = (float)st->item_count * st->row_h;
    float max_scroll = fmaxf(0.0f, total_h - st->list_rect_h);
    if (st->scroll_y < 0.0f) st->scroll_y = 0.0f;
    if (st->scroll_y > max_scroll) st->scroll_y = max_scroll;
}

static bool lnv_wcp_is_selected_visible_(const LnvUiCommandPaletteState_ *st)
{
    float top, bot;
    if (st->selected_idx < 0 || (uint32_t)st->selected_idx >= st->item_count ||
        st->row_h <= 0.0f || st->list_rect_h <= 0.0f) {
        return false;
    }
    top = (float)st->selected_idx * st->row_h;
    bot = top + st->row_h;
    return bot > st->scroll_y && top < st->scroll_y + st->list_rect_h;
}

static void lnv_wcp_ensure_selected_visible_(LnvUiCommandPaletteState_ *st)
{
    float top, bot;
    if (st->selected_idx < 0 || st->row_h <= 0.0f || st->list_rect_h <= 0.0f) return;
    top = (float)st->selected_idx * st->row_h;
    bot = top + st->row_h;
    if (top < st->scroll_y) st->scroll_y = top;
    else if (bot > st->scroll_y + st->list_rect_h) st->scroll_y = bot - st->list_rect_h;
    lnv_wcp_clamp_scroll_(st);
}

/* ==== Built-in Command Provider (scoped to previous_focus) =================================== */

static int lnv_wcp_cand_better_(const LnvWcpBuiltinCand_ *a, const LnvWcpBuiltinCand_ *b)
{
    if (a->mr.score != b->mr.score) return (a->mr.score > b->mr.score) ? 1 : -1;
    if (a->label_len != b->label_len) return (a->label_len < b->label_len) ? 1 : -1;
    if (a->reg_order != b->reg_order) return (a->reg_order < b->reg_order) ? 1 : -1;
    return 0;
}

static bool lnv_wcp_in_scope_chain_(const LnvNode *chain, uint32_t chain_len, LnvNode scope, uint32_t *out_depth)
{
    uint32_t i;
    for (i = 0u; i < chain_len; ++i) {
        if (chain[i].id == scope.id) {
            if (out_depth != NULL) *out_depth = i;
            return true;
        }
    }
    return false;
}

typedef struct LnvWcpShadowSlot_ {
    uint64_t hash;
    const char *name;
    size_t name_len;
    uint32_t min_depth;
} LnvWcpShadowSlot_;

static uint64_t lnv_wcp_hash_str_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return (h == 0u) ? 1u : h;
}

static LnvResult lnv_wcp_build_builtin_items_(LnvUi *ui, const LnvUiCommandPaletteState_ *st,
                                            const char *query, size_t query_len,
                                            LnvWcpItem_ **out_items, uint32_t *out_count)
{
    LnvNode scope_chain[LNV_UI_MAX_DEPTH + 3u];
    uint32_t slen = 0u, alloc_count = 0u, total = 0u, i;
    LnvCommand *cmds = NULL;
    LnvWcpShadowSlot_ *shadow = NULL;
    uint32_t shadow_mask = 0u;
    size_t shadow_cap = 0u;
    LnvWcpBuiltinCand_ top[LNV_PALETTE_MAX_RESULTS];
    uint32_t top_count = 0u;
    LnvWcpItem_ *new_items = NULL;
    LnvNode cur_h = (st->scope_focus.id != 0u) ? st->scope_focus : st->previous_focus;
    LnvResult r;

    *out_items = NULL;
    *out_count = 0u;

    while (cur_h.id != 0u && slen < LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
        if (cn == NULL) break;
        scope_chain[slen++] = cur_h;
        cur_h = cn->parent;
    }
    scope_chain[slen++].id = 0u;

    r = lnv_ui_command_enumerate(ui, NULL, 0u, &alloc_count);
    if (r != LNV_OK) return r;
    if (alloc_count > 0u) {
        cmds = (LnvCommand *)lnv_alloc(ui->alloc, (size_t)alloc_count * sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
        if (cmds == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r = lnv_ui_command_enumerate(ui, cmds, alloc_count, &total);
        if (r != LNV_OK) {
            lnv_free(ui->alloc, cmds, (size_t)alloc_count * sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
            return r;
        }
        if (total > alloc_count) total = alloc_count;

        /* B1: O(n) open-addressing map recording minimum scope depth per command name. */
        shadow_cap = 16u;
        while (shadow_cap < (size_t)total * 2u) {
            if (shadow_cap > (SIZE_MAX >> 1)) {
                lnv_free(ui->alloc, cmds, (size_t)alloc_count * sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
                return LNV_ERR_OVERFLOW;
            }
            shadow_cap <<= 1;
        }
        shadow = (LnvWcpShadowSlot_ *)lnv_alloc(ui->alloc, shadow_cap * sizeof(LnvWcpShadowSlot_),
                                                LNV_ALIGNOF(LnvWcpShadowSlot_));
        if (shadow == NULL) {
            lnv_free(ui->alloc, cmds, (size_t)alloc_count * sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(shadow, 0, shadow_cap * sizeof(LnvWcpShadowSlot_));
        shadow_mask = (uint32_t)(shadow_cap - 1u);

        for (i = 0u; i < total; ++i) {
            LnvCommandInfo info = lnv_command_info_default();
            uint32_t depth = 0u, slot;
            uint64_t h;
            size_t nlen;
            if (lnv_ui_command_get_info(ui, cmds[i], &info) != LNV_OK || info.name == NULL) continue;
            if (!lnv_wcp_in_scope_chain_(scope_chain, slen, info.scope, &depth)) continue;
            nlen = strlen(info.name);
            h = lnv_wcp_hash_str_(info.name, nlen);
            slot = (uint32_t)(h & shadow_mask);
            for (;;) {
                if (shadow[slot].hash == 0u) {
                    shadow[slot].hash = h;
                    shadow[slot].name = info.name;
                    shadow[slot].name_len = nlen;
                    shadow[slot].min_depth = depth;
                    break;
                }
                if (shadow[slot].hash == h && shadow[slot].name_len == nlen &&
                    memcmp(shadow[slot].name, info.name, nlen) == 0) {
                    if (depth < shadow[slot].min_depth) shadow[slot].min_depth = depth;
                    break;
                }
                slot = (slot + 1u) & shadow_mask;
            }
        }
    }

    for (i = 0u; i < total; ++i) {
        LnvCommandInfo info = lnv_command_info_default();
        uint32_t depth = 0u;
        LnvWcpBuiltinCand_ cand;
        const char *lbl;
        if (lnv_ui_command_get_info(ui, cmds[i], &info) != LNV_OK) continue;
        if (!lnv_wcp_in_scope_chain_(scope_chain, slen, info.scope, &depth)) continue;

        /* Skip shadowed command names from outer scopes in O(1). */
        if (info.name != NULL && shadow != NULL) {
            size_t nlen = strlen(info.name);
            uint64_t h = lnv_wcp_hash_str_(info.name, nlen);
            uint32_t slot = (uint32_t)(h & shadow_mask);
            bool shadowed = false;
            for (;;) {
                if (shadow[slot].hash == 0u) break;
                if (shadow[slot].hash == h && shadow[slot].name_len == nlen &&
                    memcmp(shadow[slot].name, info.name, nlen) == 0) {
                    if (depth > shadow[slot].min_depth) shadowed = true;
                    break;
                }
                slot = (slot + 1u) & shadow_mask;
            }
            if (shadowed) continue;
        }

        {
            char lbl_buf[LNV_PALETTE_MAX_ITEM_TEXT_BYTES + 1u];
            if (info.label != NULL && info.label[0] != '\0') {
                /* rv430 NB2: strip UI mnemonics on built-in command labels before matching & display. */
                (void)lnv_w_strip_mnemonic_(info.label, strlen(info.label), lbl_buf, sizeof(lbl_buf));
                lbl = lbl_buf;
            } else {
                lbl = (info.name != NULL) ? info.name : "";
            }
            memset(&cand, 0, sizeof(cand));
            lnv_wcp_fuzzy_match_cmd_(query, query_len, lbl, info.name, info.category, &cand.mr);
            if (!cand.mr.matched) continue;
            cand.cmd = cmds[i];
            cand.label_len = strlen(lbl);
            cand.reg_order = i;
        }

        if (top_count < LNV_PALETTE_MAX_RESULTS ||
            lnv_wcp_cand_better_(&cand, &top[top_count - 1u]) > 0) {
            uint32_t ins = (top_count < LNV_PALETTE_MAX_RESULTS) ? top_count++ : (top_count - 1u);
            while (ins > 0u && lnv_wcp_cand_better_(&cand, &top[ins - 1u]) > 0) {
                top[ins] = top[ins - 1u];
                ins--;
            }
            top[ins] = cand;
        }
    }

    if (shadow != NULL) {
        lnv_free(ui->alloc, shadow, shadow_cap * sizeof(LnvWcpShadowSlot_), LNV_ALIGNOF(LnvWcpShadowSlot_));
    }
    if (cmds != NULL) {
        lnv_free(ui->alloc, cmds, (size_t)alloc_count * sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
    }

    if (top_count > 0u) {
        new_items = (LnvWcpItem_ *)lnv_alloc(ui->alloc, (size_t)top_count * sizeof(LnvWcpItem_),
                                             LNV_ALIGNOF(LnvWcpItem_));
        if (new_items == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(new_items, 0, (size_t)top_count * sizeof(LnvWcpItem_));
    }

    for (i = 0u; i < top_count; ++i) {
        LnvCommandInfo info = lnv_command_info_default();
        LnvWcpItem_ *it = &new_items[i];
        const char *lbl;
        const char *det;
        uint32_t s;
        char sc_buf[LNV_WCP_MAX_SHORTCUT_B];

        if (lnv_ui_command_get_info(ui, top[i].cmd, &info) != LNV_OK) continue;
        {
            char lbl_buf[LNV_PALETTE_MAX_ITEM_TEXT_BYTES + 1u];
            if (info.label != NULL && info.label[0] != '\0') {
                (void)lnv_w_strip_mnemonic_(info.label, strlen(info.label), lbl_buf, sizeof(lbl_buf));
                lbl = lbl_buf;
            } else {
                lbl = (info.name != NULL) ? info.name : "";
            }
            det = (info.category != NULL && info.category[0] != '\0') ? info.category : info.name;

            it->builtin_cmd = top[i].cmd;
            it->item_id = top[i].cmd.id;
            it->enabled = info.enabled;
            it->score = top[i].mr.score;
            it->label_len = strlen(lbl);
            if (it->label_len > LNV_PALETTE_MAX_ITEM_TEXT_BYTES) it->label_len = LNV_PALETTE_MAX_ITEM_TEXT_BYTES;
            it->label = lnv_uival_strdup_(ui->alloc, lbl, it->label_len);
        }
        if (it->label == NULL) {
            uint32_t k;
            for (k = 0u; k <= i; ++k) lnv_wcp_free_item_(ui, &new_items[k]);
            lnv_free(ui->alloc, new_items, (size_t)top_count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (det != NULL && det[0] != '\0') {
            it->detail_len = strlen(det);
            if (it->detail_len > LNV_PALETTE_MAX_ITEM_TEXT_BYTES) it->detail_len = LNV_PALETTE_MAX_ITEM_TEXT_BYTES;
            it->detail = lnv_uival_strdup_(ui->alloc, det, it->detail_len);
        }
        if (info.icon_name != NULL && info.icon_name[0] != '\0') {
            it->icon_name = lnv_uival_strdup_(ui->alloc, info.icon_name, strlen(info.icon_name));
            lnv_ui_icon_mark_needed_(ui, it->icon_name);
        }
        sc_buf[0] = '\0';
        {
            LnvKeyChord eff[4];
            uint32_t ecnt = 0u;
            LnvKeybindingOrigin orig = LNV_KEYBINDING_DEFAULT;
            if (info.name != NULL &&
                lnv_ui_keymap_get_effective(ui, info.name, info.scope, eff, 4u, &ecnt, &orig) == LNV_OK &&
                ecnt > 0u) {
                (void)lnv_ui_keymap_format_chord(ui, eff[0], sc_buf, sizeof(sc_buf), NULL);
            }
        }
        if (sc_buf[0] != '\0') {
            it->shortcut_len = strlen(sc_buf);
            it->shortcut = lnv_uival_strdup_(ui->alloc, sc_buf, it->shortcut_len);
        }
        it->highlight_count = top[i].mr.span_count;
        for (s = 0u; s < it->highlight_count; ++s) {
            it->highlights[s].start = top[i].mr.spans[s].start;
            it->highlights[s].len = top[i].mr.spans[s].len;
        }
    }

    *out_items = new_items;
    *out_count = top_count;
    return LNV_OK;
}

/* Takes `prov_items`, an allocation of `prov_cap` items, also when it fails. */
static LnvResult lnv_wcp_merge_mixed_(LnvUi *ui,
                                      LnvWcpItem_ *prov_items, uint32_t prov_count, uint32_t prov_cap,
                                      const LnvWcpItem_ *builtin_items, uint32_t builtin_count,
                                      LnvWcpItem_ **out_items, uint32_t *out_count, uint32_t *out_cap)
{
    uint32_t reserve_p, take_b, take_p, tot, w = 0u, i;
    LnvWcpItem_ *merged = NULL;
    *out_items = NULL;
    *out_count = 0u;
    *out_cap = 0u;

    if (prov_count > 1u) lnv_wcp_stable_sort_items_(prov_items, prov_count);
    reserve_p = (prov_count < LNV_WCP_MIXED_PROVIDER_RESERVE) ? prov_count : LNV_WCP_MIXED_PROVIDER_RESERVE;
    take_b = (builtin_count < (LNV_PALETTE_MAX_RESULTS - reserve_p))
                 ? builtin_count
                 : (LNV_PALETTE_MAX_RESULTS - reserve_p);
    take_p = (prov_count < (LNV_PALETTE_MAX_RESULTS - take_b))
                 ? prov_count
                 : (LNV_PALETTE_MAX_RESULTS - take_b);
    tot = take_p + take_b;
    if (tot == 0u) {
        if (prov_items != NULL) lnv_wcp_free_item_array_(ui, prov_items, prov_count, prov_cap);
        return LNV_OK;
    }

    merged = (LnvWcpItem_ *)lnv_alloc(ui->alloc, (size_t)tot * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
    if (merged == NULL) {
        if (prov_items != NULL) lnv_wcp_free_item_array_(ui, prov_items, prov_count, prov_cap);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(merged, 0, (size_t)tot * sizeof(LnvWcpItem_));
    for (i = 0u; i < take_p; ++i) merged[w++] = prov_items[i];
    for (i = take_p; i < prov_count; ++i) lnv_wcp_free_item_(ui, &prov_items[i]);
    if (prov_items != NULL) {
        lnv_free(ui->alloc, prov_items, (size_t)prov_cap * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
    }
    for (i = 0u; i < take_b; ++i) {
        if (lnv_wcp_clone_item_(ui, &builtin_items[i], &merged[w]) != LNV_OK) {
            lnv_wcp_free_item_array_(ui, merged, w + 1u, tot);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        w++;
    }
    lnv_wcp_stable_sort_items_(merged, w);
    *out_items = merged;
    *out_count = w;
    *out_cap = tot;
    return LNV_OK;
}

static LnvResult lnv_wcp_run_builtin_query_ex_(LnvUi *ui, LnvNode palette, LnvUiCommandPaletteState_ *st,
                                               const char *query, size_t query_len, bool from_measure)
{
    LnvWcpItem_ *new_items = NULL;
    uint32_t top_count = 0u;
    float old_scroll = st->scroll_y;
    bool had_sel = (st->selected_idx >= 0 && (uint32_t)st->selected_idx < st->item_count);
    bool sel_was_visible = had_sel && lnv_wcp_is_selected_visible_(st);
    uint64_t sel_id = had_sel ? st->items[st->selected_idx].item_id : 0u;
    bool sel_b = had_sel && (st->items[st->selected_idx].builtin_cmd.id != 0u);
    LnvResult r = lnv_wcp_build_builtin_items_(ui, st, query, query_len, &new_items, &top_count);
    if (r != LNV_OK) return r;

    lnv_wcp_clear_mixed_builtins_(ui, st);
    lnv_wcp_clear_items_(ui, st);
    st->items = new_items;
    st->item_count = top_count;
    st->item_cap = top_count;
    st->selected_idx = lnv_wcp_restore_selected_by_id_(st->items, st->item_count, had_sel, sel_id, sel_b);
    if (had_sel) {
        st->scroll_y = old_scroll;
        lnv_wcp_clamp_scroll_(st);
        if (sel_was_visible && !st->press_active && !st->touch_active) {
            lnv_wcp_ensure_selected_visible_(st);
        }
    }
    st->active_provider_id = 0u;
    st->mixed_mode = false;
    st->query_final = true;
    lnv_wcp_announce_results_(ui, palette, top_count);
    lnv_ui_mark_node_dirty_handle_(ui, palette,
                                   (from_measure ? 0u : LNV_UI_DIRTY_MEASURE) |
                                   LNV_UI_DIRTY_ARRANGE |
                                   LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    return LNV_OK;
}

static LnvResult lnv_wcp_run_builtin_query_(LnvUi *ui, LnvNode palette, LnvUiCommandPaletteState_ *st,
                                            const char *query, size_t query_len)
{
    return lnv_wcp_run_builtin_query_ex_(ui, palette, st, query, query_len, false);
}

static void lnv_wcp_flush_cmd_refresh_(LnvUi *ui, LnvNode pal, LnvUiCommandPaletteState_ *st,
                                       bool from_measure)
{
    if (!st->is_open || st->in_open_setup) return;
    if (st->active_provider_id == 0u) {
        (void)lnv_wcp_run_builtin_query_ex_(ui, pal, st, st->last_query, st->last_query_len, from_measure);
    } else if (st->mixed_mode) {
        LnvWcpItem_ *nb = NULL, *prov_copy = NULL, *merged = NULL;
        uint32_t nb_cnt = 0u, i, pcnt = 0u, pw = 0u, mcnt = 0u, mcap = 0u;
        float old_scroll = st->scroll_y;
        bool had_sel = (st->selected_idx >= 0 && (uint32_t)st->selected_idx < st->item_count);
        bool sel_was_visible = had_sel && lnv_wcp_is_selected_visible_(st);
        uint64_t sel_id = had_sel ? st->items[st->selected_idx].item_id : 0u;
        bool sel_b = had_sel && (st->items[st->selected_idx].builtin_cmd.id != 0u);

        if (lnv_wcp_build_builtin_items_(ui, st, st->last_query, st->last_query_len, &nb, &nb_cnt) != LNV_OK) {
            return;
        }
        lnv_wcp_clear_mixed_builtins_(ui, st);
        st->mixed_builtins = nb;
        st->mixed_builtin_count = nb_cnt;

        for (i = 0u; i < st->item_count; ++i) {
            if (st->items[i].builtin_cmd.id == 0u) pcnt++;
        }
        if (pcnt > 0u) {
            prov_copy = (LnvWcpItem_ *)lnv_alloc(ui->alloc, (size_t)pcnt * sizeof(LnvWcpItem_),
                                                 LNV_ALIGNOF(LnvWcpItem_));
            if (prov_copy == NULL) return;
            memset(prov_copy, 0, (size_t)pcnt * sizeof(LnvWcpItem_));
            for (i = 0u; i < st->item_count && pw < pcnt; ++i) {
                if (st->items[i].builtin_cmd.id == 0u &&
                    lnv_wcp_clone_item_(ui, &st->items[i], &prov_copy[pw]) == LNV_OK) {
                    pw++;
                }
            }
        }
        if (lnv_wcp_merge_mixed_(ui, prov_copy, pw, pcnt, nb, nb_cnt, &merged, &mcnt, &mcap) == LNV_OK) {
            lnv_wcp_clear_items_(ui, st);
            st->items = merged;
            st->item_count = mcnt;
            st->item_cap = mcap;
            st->selected_idx = lnv_wcp_restore_selected_by_id_(st->items, mcnt, had_sel, sel_id, sel_b);
            if (had_sel) {
                st->scroll_y = old_scroll;
                lnv_wcp_clamp_scroll_(st);
                if (sel_was_visible && !st->press_active && !st->touch_active) {
                    lnv_wcp_ensure_selected_visible_(st);
                }
            }
            lnv_wcp_announce_results_(ui, pal, mcnt);
            lnv_ui_mark_node_dirty_handle_(ui, pal,
                                           (from_measure ? 0u : LNV_UI_DIRTY_MEASURE) |
                                           LNV_UI_DIRTY_ARRANGE |
                                           LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
    }
}

static void lnv_wcp_on_cmd_change_(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user)
{
    LnvNode pal;
    LnvUiNode_ *pn;
    LnvUiCommandPaletteState_ *st;
    LNV_UNUSED(cmd);
    LNV_UNUSED(changed);
    pal.id = (uint64_t)(uintptr_t)user;
    pn = lnv_ui_get_node_(ui, pal);
    if (!lnv_wcp_is_palette_(pn)) return;
    st = (LnvUiCommandPaletteState_ *)pn->widget_state;
    if (!st->is_open || st->in_open_setup) return;
    /* KI-330: coalesce command mutations and defer refresh to measure_ (after Step 2 input dispatch)
     * so a same-frame click hits the rows the user actually saw. */
    if (!st->cmd_refresh_pending) {
        st->cmd_refresh_pending = true;
        lnv_ui_mark_node_dirty_handle_(ui, pal,
                                       LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                       LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
}

static LnvResult lnv_wcp_dispatch_query_(LnvUi *ui, LnvNode palette, LnvUiCommandPaletteState_ *st,
                                         const char *raw_query)
{
    const char *raw = (raw_query != NULL) ? raw_query : "";
    size_t raw_len = lnv_wcp_utf8_truncate_len_(raw, strlen(raw), LNV_PALETTE_MAX_QUERY_BYTES);
    size_t strip_len = 0u;
    const LnvWcpProvider_ *prov;

    memcpy(st->last_query, raw, raw_len);
    st->last_query[raw_len] = '\0';
    st->last_query_len = raw_len;

    lnv_wcp_cancel_active_query_(st);
    prov = lnv_wcp_match_prefix_(st, st->last_query, raw_len, &strip_len);

    if (prov == NULL) {
        if (st->input_tf.id != 0u) {
            (void)lnv_node_set_string(ui, st->input_tf, LNV_PROP_PLACEHOLDER,
                                      lnv_ui_get_builtin_str_(ui, LNV_UI_STR_PALETTE_PROMPT));
        }
        /* rv430b B1: user-initiated query change must reset selection to row 0. */
        lnv_wcp_clear_items_(ui, st);
        return lnv_wcp_run_builtin_query_(ui, palette, st, st->last_query, raw_len);
    }

    if (st->input_tf.id != 0u) {
        (void)lnv_node_set_string(ui, st->input_tf, LNV_PROP_PLACEHOLDER,
                                  prov->placeholder[0] != '\0' ? prov->placeholder : "Type to filter...");
    }

    st->active_provider_id = prov->id;
    st->mixed_mode = (prov->prefix_len == 0u);
    st->has_submitted_results = false;
    st->query_final = false;
    lnv_wcp_clear_mixed_builtins_(ui, st);
    lnv_wcp_clear_items_(ui, st);

    /* rv430 NB6: prefix "" merges built-in commands immediately alongside provider results. */
    if (st->mixed_mode) {
        LnvWcpItem_ *nb = NULL;
        uint32_t nb_cnt = 0u, i;
        LnvResult br = lnv_wcp_build_builtin_items_(ui, st, st->last_query, raw_len, &nb, &nb_cnt);
        if (br != LNV_OK) return br;
        st->mixed_builtins = nb;
        st->mixed_builtin_count = nb_cnt;
        if (nb_cnt > 0u) {
            LnvWcpItem_ *disp = (LnvWcpItem_ *)lnv_alloc(ui->alloc, (size_t)nb_cnt * sizeof(LnvWcpItem_),
                                                         LNV_ALIGNOF(LnvWcpItem_));
            if (disp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memset(disp, 0, (size_t)nb_cnt * sizeof(LnvWcpItem_));
            for (i = 0u; i < nb_cnt; ++i) {
                if (lnv_wcp_clone_item_(ui, &nb[i], &disp[i]) != LNV_OK) {
                    lnv_wcp_free_item_array_(ui, disp, i + 1u, nb_cnt);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
            }
            st->items = disp;
            st->item_count = nb_cnt;
            st->item_cap = nb_cnt;
            st->selected_idx = 0;
        }
    }

    {
        LnvPaletteQuery *q = lnv_wcp_query_create_(st->instance_id, prov->id, st->next_epoch,
                                                   st->last_query + strip_len, raw_len - strip_len,
                                                   LNV_PALETTE_MAX_RESULTS);
        LnvPaletteQueryFn qfn = prov->query;
        void *quser = prov->user;
        if (q == NULL) return LNV_ERR_OUT_OF_MEMORY;
        st->active_query = q;
        lnv_ui_mark_node_dirty_handle_(ui, palette,
                                       LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                       LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        /* rv430 B8: retain query across provider callback so self-close/remove/destroy keeps `q` valid. */
        lnv_palette_query_retain(q);
        ui->callback_depth++; /* it may be somebody's call to lnv_command_palette_open that has come here */
        qfn(quser, q);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
        lnv_palette_query_release(q);
    }
    return LNV_OK;
}

static void lnv_wcp_restore_focus_(LnvUi *ui, LnvUiCommandPaletteState_ *st)
{
    LnvNode prev = st->previous_focus;
    LnvNode scope = st->scope_focus;
    if (st->restoring_focus) return;
    st->restoring_focus = true;
    st->previous_focus.id = 0u;
    st->scope_focus.id = 0u;
    if (prev.id != 0u && lnv_ui_get_node_(ui, prev) != NULL) {
        if (lnv_node_focus(ui, prev, LNV_FOCUS_PROGRAM) != LNV_OK &&
            scope.id != 0u && scope.id != prev.id && lnv_ui_get_node_(ui, scope) != NULL) {
            (void)lnv_node_focus(ui, scope, LNV_FOCUS_PROGRAM);
        }
    }
    st->restoring_focus = false;
}

static void lnv_wcp_execute_selected_(LnvUi *ui, LnvNode palette, LnvUiCommandPaletteState_ *st, int32_t idx)
{
    LnvPaletteProviderId pid;
    uint64_t item_id;
    LnvCommand bcmd;
    LnvPaletteExecuteFn exec_fn = NULL;
    void *exec_user = NULL;
    LnvUiNode_ *pn_exec_chk;

    if (idx < 0 || (uint32_t)idx >= st->item_count) return;
    if (!st->items[idx].enabled) return;

    pid = st->active_provider_id;
    item_id = st->items[idx].item_id;
    bcmd = st->items[idx].builtin_cmd;

    pid = (bcmd.id != 0u) ? 0u : st->active_provider_id;
    if (pid != 0u) {
        const LnvWcpProvider_ *pr = lnv_wcp_find_provider_const_(st, pid);
        if (pr == NULL || pr->execute == NULL) return;
        exec_fn = pr->execute;
        exec_user = pr->user;
    }

    /* RFC-0028 §5.1: close overlay & restore previous_focus BEFORE executing selected command. */
    st->closing_for_exec = true;
    lnv_wcp_cancel_active_query_(st);
    st->is_open = false;
    lnv_uipop_close_with_reason_(ui, palette, LNV_POPUP_CLOSE_PROGRAM);
    pn_exec_chk = lnv_ui_get_node_(ui, palette);
    if (lnv_wcp_is_palette_(pn_exec_chk)) {
        st = (LnvUiCommandPaletteState_ *)pn_exec_chk->widget_state;
        lnv_wcp_restore_focus_(ui, st);
        pn_exec_chk = lnv_ui_get_node_(ui, palette);
        if (lnv_wcp_is_palette_(pn_exec_chk)) {
            ((LnvUiCommandPaletteState_ *)pn_exec_chk->widget_state)->closing_for_exec = false;
        }
    }

    if (pid == 0u) {
        if (bcmd.id != 0u) {
            (void)lnv_ui_command_execute(ui, bcmd);
        }
    } else {
        exec_fn(exec_user, item_id);
    }
}

/* ==== Child TextField hooks ================================================================== */

static void lnv_wcp_tf_key_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)user;
    LnvNode palette;
    LnvUiNode_ *pn;
    int32_t page;
    if (st == NULL || ev == NULL || ev->type != LNV_UI_EVENT_KEY_DOWN || ev->input == NULL) {
        return;
    }
    if (ev->phase != LNV_PHASE_TUNNEL) return;
    palette = st->self_handle;
    pn = lnv_ui_get_node_(ui, palette);
    if (!lnv_wcp_is_palette_(pn)) return;
    if (ui->ime_composing) return;

    page = (st->row_h > 0.0f && st->list_rect_h > 0.0f) ? (int32_t)(st->list_rect_h / st->row_h) : 6;
    if (page < 1) page = 1;

    switch (ev->input->u.key.key) {
    case LNV_KEY_DOWN:
        if (st->item_count > 0u) {
            st->selected_idx = (st->selected_idx + 1) % (int32_t)st->item_count;
            lnv_wcp_ensure_selected_visible_(st);
            lnv_uisem_notify_focus_(ui);
            lnv_ui_mark_node_dirty_handle_(ui, palette, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
        ev->handled = true;
        break;
    case LNV_KEY_UP:
        if (st->item_count > 0u) {
            st->selected_idx = (st->selected_idx <= 0) ? ((int32_t)st->item_count - 1) : (st->selected_idx - 1);
            lnv_wcp_ensure_selected_visible_(st);
            lnv_uisem_notify_focus_(ui);
            lnv_ui_mark_node_dirty_handle_(ui, palette, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
        ev->handled = true;
        break;
    case LNV_KEY_HOME:
        if (st->item_count > 0u && (ev->input->u.key.mods & LNV_MOD_CTRL) != 0u) {
            st->selected_idx = 0;
            lnv_wcp_ensure_selected_visible_(st);
            lnv_uisem_notify_focus_(ui);
            lnv_ui_mark_node_dirty_handle_(ui, palette, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            ev->handled = true;
        }
        break;
    case LNV_KEY_END:
        if (st->item_count > 0u && (ev->input->u.key.mods & LNV_MOD_CTRL) != 0u) {
            st->selected_idx = (int32_t)st->item_count - 1;
            lnv_wcp_ensure_selected_visible_(st);
            lnv_uisem_notify_focus_(ui);
            lnv_ui_mark_node_dirty_handle_(ui, palette, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            ev->handled = true;
        }
        break;
    case LNV_KEY_PAGEDOWN:
        if (st->item_count > 0u) {
            int32_t next = st->selected_idx + page;
            if (next >= (int32_t)st->item_count) next = (int32_t)st->item_count - 1;
            st->selected_idx = next;
            lnv_wcp_ensure_selected_visible_(st);
            lnv_uisem_notify_focus_(ui);
            lnv_ui_mark_node_dirty_handle_(ui, palette, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
        ev->handled = true;
        break;
    case LNV_KEY_PAGEUP:
        if (st->item_count > 0u) {
            int32_t next = st->selected_idx - page;
            if (next < 0) next = 0;
            st->selected_idx = next;
            lnv_wcp_ensure_selected_visible_(st);
            lnv_uisem_notify_focus_(ui);
            lnv_ui_mark_node_dirty_handle_(ui, palette, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
        }
        ev->handled = true;
        break;
    case LNV_KEY_RETURN:
        ev->handled = true;
        if (!ev->input->u.key.repeat) {
            lnv_wcp_execute_selected_(ui, palette, st, st->selected_idx);
        }
        break;
    default:
        break;
    }
}

static void lnv_wcp_tf_text_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)user;
    LnvNode palette;
    LnvUiNode_ *pn;
    LnvValue v;
    LNV_UNUSED(ev);
    if (st == NULL) return;
    palette = st->self_handle;
    pn = lnv_ui_get_node_(ui, palette);
    if (!lnv_wcp_is_palette_(pn)) return;
    if (st->in_open_setup || !st->is_open) return;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, st->input_tf, LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING) {
        (void)lnv_wcp_dispatch_query_(ui, palette, st, v.u.str.ptr != NULL ? v.u.str.ptr : "");
    }
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wcp_init_(const LnvWidgetSelf *self)
{
    LnvUi *ui = self->ui;
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    LnvNode self_h = self->node;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self_h);
    LnvResult r;
    memset(st, 0, sizeof(*st));
    st->self_handle = self_h;
    st->instance_id = lnv_atomic_fetch_add_u64(&g_wcp_next_instance_id_, 1u, LNV_ORDER_RELAXED);
    st->next_provider_id = 1u;
    st->next_epoch = 1u;
    st->selected_idx = -1;
    st->hovered_idx = -1;
    st->press_active = false;
    st->touch_active = false;
    st->row_h = LNV_WCP_ROW_H;
    if (n != NULL && !lnv_w_has_local_or_binding_(n, LNV_PROP_ACCESSIBLE_NAME)) {
        (void)lnv_node_set_string(ui, self_h, LNV_PROP_ACCESSIBLE_NAME, "Command Palette");
    }
    r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &st->input_tf);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_string(ui, st->input_tf, LNV_PROP_PLACEHOLDER,
                              lnv_ui_get_builtin_str_(ui, LNV_UI_STR_PALETTE_PROMPT));
    (void)lnv_node_set_string(ui, st->input_tf, LNV_PROP_ACCESSIBLE_NAME, "Command search");
    r = lnv_node_append(ui, self_h, st->input_tf);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, st->input_tf);
        st->input_tf.id = 0u;
        return r;
    }
    (void)lnv_node_on(ui, self_h, LNV_UI_EVENT_KEY_DOWN, LNV_HANDLER_PREVIEW,
                      lnv_wcp_tf_key_cb_, st, &st->tf_key_sub);
    (void)lnv_node_on(ui, st->input_tf, LNV_UI_EVENT_VALUE_CHANGED, 0u,
                      lnv_wcp_tf_text_cb_, st, &st->tf_change_sub);
    r = lnv_uiev_add_internal_cmd_listener_(ui, lnv_wcp_on_cmd_change_,
                                            (void *)(uintptr_t)self_h.id, &st->cmd_listener);
    if (r != LNV_OK) return r;
    return LNV_OK;
}

static void lnv_wcp_fini_(const LnvWidgetSelf *self)
{
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    if (st->cmd_listener != 0u) {
        lnv_uiev_remove_internal_cmd_listener_(self->ui, st->cmd_listener);
        st->cmd_listener = 0u;
    }
    lnv_wcp_cancel_active_query_(st);
    lnv_wcp_clear_mixed_builtins_(self->ui, st);
    lnv_wcp_clear_items_(self->ui, st);
    lnv_w_text_cache_fini_(self->ui, &st->empty_tc);
}

static LnvMeasureResult lnv_wcp_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    float nat_w, list_h, nat_h;
    LnvMeasureResult m;

    /* KI-330: apply coalesced command refresh here (Step 5, after Step 2 input dispatch). */
    if (st->cmd_refresh_pending && st->is_open && !st->in_open_setup) {
        uint32_t saved_lay = self->ui->in_layout_depth;
        st->cmd_refresh_pending = false;
        self->ui->in_layout_depth = 0u;
        lnv_wcp_flush_cmd_refresh_(self->ui, self->node, st, true);
        self->ui->in_layout_depth = saved_lay;
    }

    nat_w = LNV_WCP_DEFAULT_W;
    list_h = (st->item_count == 0u)
                 ? LNV_WCP_EMPTY_H
                 : fminf(LNV_WCP_MAX_LIST_H, (float)st->item_count * LNV_WCP_ROW_H);
    nat_h = LNV_WCP_SEARCH_H + LNV_WCP_PAD_Y + list_h + LNV_WCP_PAD_Y;

    m.size.x = fmaxf(c.min_width, fminf(nat_w, isfinite(c.max_width) ? c.max_width : nat_w));
    if (m.size.x < LNV_WCP_MIN_W && c.max_width >= LNV_WCP_MIN_W) m.size.x = LNV_WCP_MIN_W;
    m.size.y = fmaxf(c.min_height, fminf(nat_h, isfinite(c.max_height) ? c.max_height : nat_h));
    m.baseline = NAN;

    if (st->input_tf.id != 0u && lnv_ui_get_node_(self->ui, st->input_tf) != NULL) {
        LnvConstraints cc;
        cc.min_width = 0.0f;
        cc.min_height = 0.0f;
        cc.max_width = fmaxf(0.0f, m.size.x - LNV_WCP_PAD_X * 2.0f);
        cc.max_height = 30.0f;
        (void)lnv_widget_measure_child(self, st->input_tf, cc);
    }
    return m;
}

static void lnv_wcp_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    if (st->input_tf.id != 0u && lnv_ui_get_node_(self->ui, st->input_tf) != NULL) {
        LnvRect tr = lnv_rect(content_rect.x + LNV_WCP_PAD_X,
                              content_rect.y + 7.0f,
                              fmaxf(0.0f, content_rect.w - LNV_WCP_PAD_X * 2.0f),
                              30.0f);
        lnv_widget_arrange_child(self, st->input_tf, tr);
    }
    st->list_rect_y = LNV_WCP_SEARCH_H + 1.0f;
    st->list_rect_h = fmaxf(0.0f, content_rect.h - st->list_rect_y - LNV_WCP_PAD_Y);
    st->row_h = LNV_WCP_ROW_H;
    lnv_wcp_clamp_scroll_(st);
}

static void lnv_wcp_draw_highlight_bg_(LnvCanvas *canvas, const LnvWcpItem_ *it,
                                       LnvVec2 origin, const LnvPaint *hl_paint)
{
    uint32_t i;
    if (it->label_tc.layout == NULL || it->highlight_count == 0u) return;
    for (i = 0u; i < it->highlight_count; ++i) {
        size_t b0 = (size_t)it->highlights[i].start;
        size_t b1 = b0 + (size_t)it->highlights[i].len;
        LnvRect rects[4];
        uint32_t rc, k;
        if (b0 >= it->label_len || it->highlights[i].len == 0u) continue;
        if (b1 > it->label_len) b1 = it->label_len;
        rc = lnv_text_layout_selection_rects(it->label_tc.layout, b0, b1, rects, 4u);
        for (k = 0u; k < rc; ++k) {
            LnvRect hr = lnv_rect(origin.x + rects[k].x - 1.0f, origin.y + rects[k].y + 1.0f,
                                  fmaxf(2.0f, rects[k].w + 2.0f), fmaxf(10.0f, rects[k].h - 2.0f));
            lnv_canvas_fill_rounded_rect(canvas, hr, lnv_corner_radii(2.0f), hl_paint);
        }
    }
}

static void lnv_wcp_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    float scale = lnv_ui_effective_content_scale_(ui, self->node);
    bool is_rtl = (n != NULL && n->layout_cache.direction == 2u);
    LnvColor8 surface = lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(36u, 38u, 44u, 255u));
    LnvColor8 bg = lnv_w_theme_color_(ui, n, "color.surfaceElevated",
                                      lnv_w_theme_color_(ui, n, "color.surface.menu", surface));
    LnvColor8 border = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(84u, 88u, 98u, 255u));
    LnvColor8 fg = lnv_w_theme_color_(ui, n, "color.text", lnv_color8(236u, 238u, 242u, 255u));
    LnvColor8 muted = lnv_w_theme_color_(ui, n, "color.textMuted", lnv_color8(152u, 158u, 170u, 255u));
    LnvColor8 accent = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(78u, 148u, 255u, 255u));
    LnvPaint p_bg = lnv_paint_solid(bg);
    LnvPaint p_border = lnv_paint_solid(border);
    LnvPaint p_accent = lnv_paint_solid(accent);
    LnvPaint p_sel = lnv_paint_solid(lnv_w_color_with_alpha_(accent, 0.22f));
    LnvPaint p_hov = lnv_paint_solid(lnv_w_color_with_alpha_(fg, 0.08f));
    LnvPaint p_hl = lnv_paint_solid(lnv_w_color_with_alpha_(accent, 0.36f));
    LnvPaint p_thumb = lnv_paint_solid(lnv_w_color_with_alpha_(muted, 0.55f));
    LnvStroke bs;
    LnvCornerRadii radii = n != NULL ? lnv_w_node_radii_(ui, n) : lnv_corner_radii(0.0f);
    LnvRect list_clip;
    uint32_t i;

    memset(&bs, 0, sizeof(bs));
    bs.width = 1.0f;
    bs.align = LNV_STROKE_INSIDE;
    lnv_canvas_fill_rounded_rect(canvas, bounds, radii, &p_bg);
    lnv_canvas_stroke_rounded_rect(canvas, bounds, radii, &bs, &p_border);
    lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(bounds.x + 1.0f, bounds.y + LNV_WCP_SEARCH_H,
                                                   fmaxf(0.0f, bounds.w - 2.0f), 1.0f, scale),
                         &p_border);

    list_clip = lnv_rect(bounds.x + 1.0f, bounds.y + st->list_rect_y,
                         fmaxf(0.0f, bounds.w - 2.0f), fmaxf(0.0f, st->list_rect_h));
    lnv_uidraw_push_clip_rect_(ui, canvas, list_clip);

    if (st->item_count == 0u) {
        LnvUiTextParams_ tp;
        LnvMeasureResult em;
        const char *empty_msg = lnv_ui_get_builtin_str_(
            ui, (st->active_provider_id != 0u && !st->query_final) ? LNV_UI_STR_PALETTE_SEARCH
                                                                   : LNV_UI_STR_PALETTE_EMPTY);
        memset(&tp, 0, sizeof(tp));
        tp.text = empty_msg;
        tp.text_len = strlen(empty_msg);
        tp.max_width = fmaxf(0.0f, list_clip.w - 24.0f);
        tp.max_lines = 1u;
        tp.align = 1u;
        em = lnv_w_text_cache_measure_(ui, n, &st->empty_tc, &tp);
        lnv_w_text_cache_draw_(ui, canvas, &st->empty_tc,
                               lnv_vec2(list_clip.x + (list_clip.w - em.size.x) * 0.5f,
                                        list_clip.y + (list_clip.h - em.size.y) * 0.5f),
                               list_clip, true, muted);
    } else {
        for (i = 0u; i < st->item_count; ++i) {
            LnvWcpItem_ *it = &st->items[i];
            float ry = list_clip.y + (float)i * st->row_h - st->scroll_y;
            LnvRect rrect;
            float x_cur, x_end, sc_w = 0.0f;
            LnvColor8 row_fg = it->enabled ? fg : lnv_w_color_with_alpha_(fg, 0.45f);
            LnvColor8 row_muted = it->enabled ? muted : lnv_w_color_with_alpha_(muted, 0.45f);
            LnvUiTextParams_ tp;
            LnvMeasureResult lm;

            if (ry + st->row_h < list_clip.y || ry > list_clip.y + list_clip.h) continue;
            rrect = lnv_rect(list_clip.x + 4.0f, ry + 1.0f, fmaxf(0.0f, list_clip.w - 8.0f), st->row_h - 2.0f);

            if ((int32_t)i == st->selected_idx) {
                lnv_canvas_fill_rounded_rect(canvas, rrect, lnv_corner_radii(4.0f), &p_sel);
                lnv_canvas_fill_rect(canvas, lnv_rect(is_rtl ? (rrect.x + rrect.w - 3.0f) : rrect.x,
                                                      rrect.y + 4.0f, 3.0f, fmaxf(0.0f, rrect.h - 8.0f)),
                                     &p_accent);
            } else if ((int32_t)i == st->hovered_idx) {
                lnv_canvas_fill_rounded_rect(canvas, rrect, lnv_corner_radii(4.0f), &p_hov);
            }

            x_cur = rrect.x + 10.0f;
            x_end = rrect.x + rrect.w - 10.0f;
            if (it->icon_name != NULL && it->icon_name[0] != '\0') {
                LnvRect ibox = lnv_rect(is_rtl ? (x_end - LNV_WCP_ICON_SZ) : x_cur,
                                        rrect.y + (rrect.h - LNV_WCP_ICON_SZ) * 0.5f,
                                        LNV_WCP_ICON_SZ, LNV_WCP_ICON_SZ);
                lnv_ui_icon_draw_(ui, canvas, it->icon_name, ibox, row_muted);
                if (is_rtl) x_end -= (LNV_WCP_ICON_SZ + LNV_WCP_ICON_GAP);
                else x_cur += (LNV_WCP_ICON_SZ + LNV_WCP_ICON_GAP);
            }

            if (it->shortcut != NULL && it->shortcut_len > 0u) {
                LnvMeasureResult sm;
                memset(&tp, 0, sizeof(tp));
                tp.text = it->shortcut;
                tp.text_len = it->shortcut_len;
                tp.max_width = fmaxf(0.0f, (x_end - x_cur) * 0.4f);
                tp.max_lines = 1u;
                sm = lnv_w_text_cache_measure_(ui, n, &it->shortcut_tc, &tp);
                sc_w = sm.size.x;
                lnv_w_text_cache_draw_(ui, canvas, &it->shortcut_tc,
                                       lnv_vec2(is_rtl ? x_cur : (x_end - sc_w),
                                                rrect.y + (rrect.h - sm.size.y) * 0.5f),
                                       rrect, true, row_muted);
                if (is_rtl) x_cur += sc_w + LNV_WCP_SHORTCUT_GAP;
                else x_end -= sc_w + LNV_WCP_SHORTCUT_GAP;
            }

            if (it->label != NULL && it->label_len > 0u) {
                float avail_w = fmaxf(0.0f, x_end - x_cur);
                LnvVec2 lo;
                memset(&tp, 0, sizeof(tp));
                tp.text = it->label;
                tp.text_len = it->label_len;
                tp.max_width = avail_w;
                tp.max_lines = 1u;
                tp.overflow = 1u;
                tp.align = 3u; /* LNV_TEXT_ALIGN_LEFT: keep glyphs anchored left before RTL placement (rv430 B2). */
                lm = lnv_w_text_cache_measure_(ui, n, &it->label_tc, &tp);
                lo = lnv_vec2(is_rtl ? (x_end - lm.size.x) : x_cur,
                              rrect.y + (rrect.h - lm.size.y) * 0.5f);
                lnv_wcp_draw_highlight_bg_(canvas, it, lo, &p_hl);
                lnv_w_text_cache_draw_(ui, canvas, &it->label_tc, lo, rrect, true, row_fg);

                if (it->detail != NULL && it->detail_len > 0u) {
                    float rem = avail_w - lm.size.x - LNV_WCP_DETAIL_GAP;
                    if (rem > 24.0f) {
                        LnvMeasureResult dm;
                        memset(&tp, 0, sizeof(tp));
                        tp.text = it->detail;
                        tp.text_len = it->detail_len;
                        tp.max_width = rem;
                        tp.max_lines = 1u;
                        tp.overflow = 1u;
                        tp.align = 3u; /* LNV_TEXT_ALIGN_LEFT (rv430 B2). */
                        dm = lnv_w_text_cache_measure_(ui, n, &it->detail_tc, &tp);
                        lnv_w_text_cache_draw_(ui, canvas, &it->detail_tc,
                                               lnv_vec2(is_rtl ? (lo.x - LNV_WCP_DETAIL_GAP - dm.size.x)
                                                               : (lo.x + lm.size.x + LNV_WCP_DETAIL_GAP),
                                                        rrect.y + (rrect.h - dm.size.y) * 0.5f),
                                               rrect, true, row_muted);
                    }
                }
            }
        }
        /* Subtle vertical scrollbar thumb when overflowing. */
        {
            float total_h = (float)st->item_count * st->row_h;
            if (total_h > st->list_rect_h && st->list_rect_h > 12.0f) {
                float thumb_h = fmaxf(18.0f, st->list_rect_h * (st->list_rect_h / total_h));
                float max_s = fmaxf(1.0f, total_h - st->list_rect_h);
                float ty = list_clip.y + (st->scroll_y / max_s) * (st->list_rect_h - thumb_h);
                float tx = is_rtl ? (list_clip.x + 2.0f) : (list_clip.x + list_clip.w - 5.0f);
                lnv_canvas_fill_rounded_rect(canvas, lnv_rect(tx, ty, 3.0f, thumb_h),
                                             lnv_corner_radii(1.5f), &p_thumb);
            }
        }
    }

    lnv_canvas_pop(canvas);
}

static bool lnv_wcp_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LnvUi *ui = self->ui;
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (st == NULL || n == NULL || ev == NULL) return false;

    if (ev->type == LNV_UI_EVENT_TIMER) {
        return false;
    }

    if (ev->type == LNV_UI_EVENT_POPUP_CLOSED) {
        st->cmd_refresh_pending = false;
        st->press_active = false;
        st->touch_active = false;
        st->press_moved = false;
        if (!st->closing_for_exec) {
            lnv_wcp_cancel_active_query_(st);
            st->is_open = false;
            lnv_wcp_restore_focus_(ui, st);
        }
        /* rv430 NB7: do not swallow POPUP_CLOSED so normal app subscribers observe dismissal. */
        return false;
    }

    if (ev->type == LNV_UI_EVENT_POINTER_WHEEL && ev->input != NULL) {
        st->scroll_y += lnv_uiev_wheel_delta_(ev->input, lnv_vec2(0.0f, st->list_rect_h)).y;
        lnv_wcp_clamp_scroll_(st);
        lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        return true;
    }

    if (ev->type == LNV_UI_EVENT_POINTER_CANCEL) {
        if (st->press_active || st->touch_active) {
            st->press_active = false;
            st->touch_active = false;
            st->press_moved = false;
            lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (ev->type == LNV_UI_EVENT_POINTER_MOVE || ev->type == LNV_UI_EVENT_POINTER_DOWN ||
        ev->type == LNV_UI_EVENT_POINTER_UP) {
        float ly = ev->position.y;
        int32_t hit_idx = -1;
        if (ly >= st->list_rect_y && ly < st->list_rect_y + st->list_rect_h && st->row_h > 0.0f) {
            float ry = ly - st->list_rect_y + st->scroll_y;
            if (ry >= 0.0f) {
                int32_t idx = (int32_t)(ry / st->row_h);
                if (idx >= 0 && (uint32_t)idx < st->item_count) hit_idx = idx;
            }
        }
        if (ev->type == LNV_UI_EVENT_POINTER_MOVE) {
            if (st->touch_active && ev->input != NULL &&
                ev->input->u.pointer.pointer_id == st->press_pointer_id) {
                float dx = ev->position.x - st->press_pos.x;
                float dy = ev->position.y - st->press_pos.y;
                if (!st->press_moved && (fabsf(dx) > 8.0f || fabsf(dy) > 8.0f)) {
                    st->press_moved = true;
                }
                if (st->press_moved) {
                    st->scroll_y = st->press_scroll_y - dy;
                    lnv_wcp_clamp_scroll_(st);
                    lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
                    return true;
                }
            }
            if (hit_idx != st->hovered_idx) {
                st->hovered_idx = hit_idx;
                lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER);
            }
            return false;
        }
        if (ev->type == LNV_UI_EVENT_POINTER_DOWN) {
            if (ev->input == NULL || ev->input->u.pointer.button != LNV_BUTTON_LEFT) {
                return false;
            }
            if (hit_idx >= 0) {
                st->selected_idx = hit_idx;
                st->press_active = true;
                st->pressed_item_id = st->items[hit_idx].item_id;
                st->pressed_is_builtin = (st->items[hit_idx].builtin_cmd.id != 0u);
                st->touch_active = (ev->input->u.pointer.pointer_type == LNV_POINTER_TOUCH);
                st->press_pointer_id = ev->input->u.pointer.pointer_id;
                st->press_pointer_type = ev->input->u.pointer.pointer_type;
                st->press_pos = ev->position;
                st->press_scroll_y = st->scroll_y;
                st->press_moved = false;
                (void)lnv_node_capture_pointer(ui, self->node, st->press_pointer_id);
                lnv_ui_mark_node_dirty_handle_(ui, self->node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
                return true;
            }
            return false;
        }
        /* LNV_UI_EVENT_POINTER_UP: execute only on primary button release on the same item_id without drag. */
        if (ev->input != NULL && ev->input->u.pointer.button == LNV_BUTTON_LEFT &&
            (st->press_active || st->touch_active) &&
            ev->input->u.pointer.pointer_id == st->press_pointer_id) {
            bool was_pressed = st->press_active;
            uint64_t pid_item = st->pressed_item_id;
            bool pid_builtin = st->pressed_is_builtin;
            bool moved = st->press_moved;
            uint64_t cap_pid = st->press_pointer_id;
            int32_t match_idx = was_pressed ? lnv_wcp_find_item_by_id_(st->items, st->item_count, pid_item, pid_builtin) : -1;
            st->press_active = false;
            st->touch_active = false;
            st->press_moved = false;
            lnv_ui_release_pointer(ui, cap_pid);
            if (was_pressed && !moved && match_idx >= 0 && hit_idx == match_idx) {
                lnv_wcp_execute_selected_(ui, self->node, st, match_idx);
            }
            return true;
        }
    }
    return false;
}

static void lnv_wcp_semantics_(const LnvWidgetSelf *self, LnvSemantics *out_sem)
{
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    out_sem->role = LNV_ROLE_DIALOG;
    if (st->is_open) out_sem->states |= LNV_SEM_STATE_EXPANDED;
    if (st->item_count == 0u && st->active_provider_id != 0u && !st->query_final) {
        out_sem->value_text = lnv_ui_get_builtin_str_(self->ui, LNV_UI_STR_PALETTE_SEARCH);
    }
}

static uint32_t lnv_wcp_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiCommandPaletteState_ *st = (const LnvUiCommandPaletteState_ *)self->state;
    uint32_t i, n;
    if (st == NULL || !st->is_open) return 0u;
    if (out_sub_ids == NULL || max == 0u) return st->item_count;
    n = (st->item_count < max) ? st->item_count : max;
    for (i = 0u; i < n; ++i) out_sub_ids[i] = i + 1u;
    return st->item_count;
}

static LnvResult lnv_wcp_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiCommandPaletteState_ *st = (const LnvUiCommandPaletteState_ *)self->state;
    const LnvWcpItem_ *it;
    uint32_t idx;
    LnvRect pb;
    if (st == NULL || io_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (sub_id == 0u) return LNV_OK;
    if (sub_id > st->item_count) return LNV_ERR_NOT_FOUND;
    idx = sub_id - 1u;
    it = &st->items[idx];
    pb = lnv_node_window_bounds(self->ui, self->node);
    io_info->base.role = LNV_ROLE_LIST_ITEM;
    io_info->base.name = (it->label != NULL) ? it->label : "";
    io_info->base.description = (it->detail != NULL) ? it->detail : "";
    io_info->base.actions = LNV_SEM_ACTION_CLICK;
    if (!it->enabled) io_info->base.states |= LNV_SEM_STATE_DISABLED;
    if ((int32_t)idx == st->selected_idx) io_info->base.states |= LNV_SEM_STATE_SELECTED;
    io_info->pos_in_set = sub_id;
    io_info->set_size = st->item_count;
    io_info->bounds_dip = lnv_rect(pb.x + 4.0f, pb.y + st->list_rect_y + (float)idx * st->row_h - st->scroll_y,
                                   fmaxf(0.0f, pb.w - 8.0f), st->row_h);
    return LNV_OK;
}

static LnvResult lnv_wcp_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiCommandPaletteState_ *st = (LnvUiCommandPaletteState_ *)self->state;
    LNV_UNUSED(arg);
    if (st == NULL || sub_id == 0u || sub_id > st->item_count) return LNV_ERR_NOT_FOUND;
    if (action == LNV_SEM_ACTION_CLICK) {
        st->selected_idx = (int32_t)(sub_id - 1u);
        lnv_wcp_execute_selected_(self->ui, self->node, st, (int32_t)(sub_id - 1u));
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wcp_sem_focused_sub_(const LnvWidgetSelf *self)
{
    const LnvUiCommandPaletteState_ *st = (const LnvUiCommandPaletteState_ *)self->state;
    if (st == NULL || !st->is_open || st->selected_idx < 0 || (uint32_t)st->selected_idx >= st->item_count) {
        return 0u;
    }
    return (uint32_t)st->selected_idx + 1u;
}

static uint32_t lnv_wcp_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_pt)
{
    const LnvUiCommandPaletteState_ *st = (const LnvUiCommandPaletteState_ *)self->state;
    if (st == NULL || !st->is_open || st->row_h <= 0.0f) return 0u;
    if (local_pt.y >= st->list_rect_y && local_pt.y < st->list_rect_y + st->list_rect_h) {
        float ry = local_pt.y - st->list_rect_y + st->scroll_y;
        if (ry >= 0.0f) {
            int32_t idx = (int32_t)(ry / st->row_h);
            if (idx >= 0 && (uint32_t)idx < st->item_count) return (uint32_t)idx + 1u;
        }
    }
    return 0u;
}

static const LnvUiCallbacksSem_ lnv_cb_command_palette_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wcp_init_,
    lnv_wcp_fini_,
    lnv_wcp_measure_,
    lnv_wcp_arrange_,
    lnv_wcp_draw_,
    lnv_wcp_event_,
    lnv_wcp_semantics_,
    NULL,
    NULL,
    lnv_wcp_sem_virtual_children_,
    lnv_wcp_sem_info_,
    lnv_wcp_sem_action_,
    lnv_wcp_sem_focused_sub_,
    lnv_wcp_sem_hit_test_sub_
};

LnvResult lnv_ui_register_widget_command_palette(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_command_palette_, &lnv_cb_command_palette_,
                                             sizeof(LnvUiCommandPaletteState_), LNV_ALIGNOF(LnvUiCommandPaletteState_));
}

/* ==== Public CommandPalette API (RFC-0028 §5.2) ============================================== */

LnvResult lnv_command_palette_open(LnvUi *ui, LnvNode palette, LnvViewportId viewport,
                                   const char *initial_query_utf8)
{
    LnvUiNode_ *pn;
    LnvUiCommandPaletteState_ *st;
    LnvPopupDesc pd;
    LnvNode prev_focus;
    LnvResult r;
    const char *q = (initial_query_utf8 != NULL) ? initial_query_utf8 : "";
    size_t qlen = strlen(q);

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_command_palette_open");
    if (r != LNV_OK) return r;
    if (qlen > LNV_PALETTE_MAX_QUERY_BYTES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_command_palette_open: initial query exceeds %u bytes",
                            (unsigned)LNV_PALETTE_MAX_QUERY_BYTES);
    }
    if (qlen > 0u && !lnv_uiev_clean_str_ok_(q, 1u, LNV_PALETTE_MAX_QUERY_BYTES)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_open: invalid UTF-8 query");
    }
    if (!lnv_ui_viewport_exists_(ui, viewport)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_open: unknown viewport");
    }
    pn = lnv_ui_get_node_(ui, palette);
    if (pn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wcp_is_palette_(pn)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_open: node is not a CommandPalette");
    }
    st = (LnvUiCommandPaletteState_ *)pn->widget_state;
    if (st->is_open || lnv_uipop_is_open_(ui, palette)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_command_palette_open: palette is already open");
    }

    prev_focus = ui->focused_node;
    pd = lnv_popup_desc_default();
    pd.content = palette;
    if (viewport != LNV_VIEWPORT_MAIN) pd.anchor = lnv_ui_viewport_root_(ui, viewport);
    pd.placement = LNV_POPUP_CENTER;
    pd.offset = lnv_vec2(0.0f, 0.0f);
    pd.flags = LNV_POPUP_MODAL | LNV_POPUP_LIGHT_DISMISS | LNV_POPUP_SCRIM;

    st->previous_focus = prev_focus;
    st->scope_focus = lnv_w_tool_bar_effective_scope_(ui, prev_focus);
    st->open_viewport = viewport;
    st->in_open_setup = true;
    r = lnv_uipop_open_custom_(ui, &pd, false, lnv_vec2(0.0f, 0.0f), true);
    /* rv430 B7: callbacks during open (e.g. FOCUS_LOST) may destroy `palette`; re-fetch before touching `st`. */
    pn = lnv_ui_get_node_(ui, palette);
    if (r != LNV_OK) {
        if (lnv_wcp_is_palette_(pn)) {
            st = (LnvUiCommandPaletteState_ *)pn->widget_state;
            st->in_open_setup = false;
            st->previous_focus.id = 0u;
        }
        return r;
    }
    if (!lnv_wcp_is_palette_(pn)) return LNV_OK;
    /* rv430b 2.5: if FOCUS_LOST during open already closed the popup, do not re-arm is_open. */
    if (!lnv_uipop_is_open_(ui, palette)) {
        st = (LnvUiCommandPaletteState_ *)pn->widget_state;
        st->in_open_setup = false;
        st->previous_focus.id = 0u;
        return LNV_OK;
    }
    st = (LnvUiCommandPaletteState_ *)pn->widget_state;
    st->is_open = true;
    if (st->input_tf.id != 0u) {
        LnvNode tf = st->input_tf;
        (void)lnv_node_set_string(ui, tf, LNV_PROP_TEXT, q);
        lnv_wtf_move_caret_to_end_(ui, tf);
        (void)lnv_node_focus(ui, tf, LNV_FOCUS_PROGRAM);
        pn = lnv_ui_get_node_(ui, palette);
        if (!lnv_wcp_is_palette_(pn)) return LNV_OK;
        st = (LnvUiCommandPaletteState_ *)pn->widget_state;
    }
    st->in_open_setup = false;
    /* Fresh open session always starts selection at the top result (never inherits prior closed session). */
    lnv_wcp_clear_mixed_builtins_(ui, st);
    lnv_wcp_clear_items_(ui, st);
    r = lnv_wcp_dispatch_query_(ui, palette, st, q);
    if (r != LNV_OK) {
        pn = lnv_ui_get_node_(ui, palette);
        if (lnv_wcp_is_palette_(pn)) {
            st = (LnvUiCommandPaletteState_ *)pn->widget_state;
            lnv_wcp_cancel_active_query_(st);
            st->is_open = false;
        }
        lnv_uipop_close_with_reason_(ui, palette, LNV_POPUP_CLOSE_PROGRAM);
        pn = lnv_ui_get_node_(ui, palette);
        if (lnv_wcp_is_palette_(pn)) {
            lnv_wcp_restore_focus_(ui, (LnvUiCommandPaletteState_ *)pn->widget_state);
        }
        return r;
    }
    return LNV_OK;
}

LnvResult lnv_command_palette_close(LnvUi *ui, LnvNode palette)
{
    LnvUiNode_ *pn;
    LnvUiCommandPaletteState_ *st;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_command_palette_close");
    if (r != LNV_OK) return r;
    pn = lnv_ui_get_node_(ui, palette);
    if (pn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wcp_is_palette_(pn)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_close: node is not a CommandPalette");
    }
    st = (LnvUiCommandPaletteState_ *)pn->widget_state;
    lnv_wcp_cancel_active_query_(st);
    if (!st->is_open && !lnv_uipop_is_open_(ui, palette)) {
        return LNV_OK;
    }
    st->is_open = false;
    lnv_uipop_close_with_reason_(ui, palette, LNV_POPUP_CLOSE_PROGRAM);
    /* rv430 B7: POPUP_CLOSED handlers may destroy `palette`; re-fetch before restoring focus. */
    pn = lnv_ui_get_node_(ui, palette);
    if (lnv_wcp_is_palette_(pn)) {
        lnv_wcp_restore_focus_(ui, (LnvUiCommandPaletteState_ *)pn->widget_state);
    }
    return LNV_OK;
}

LnvResult lnv_command_palette_add_provider(LnvUi *ui, LnvNode palette,
                                           const LnvPaletteProviderDesc *desc,
                                           LnvPaletteProviderId *out_id)
{
    LnvUiNode_ *pn;
    LnvUiCommandPaletteState_ *st;
    LnvWcpProvider_ *slot;
    const char *pfx;
    size_t plen;
    uint32_t i;
    LnvResult r;

    if (out_id != NULL) *out_id = 0u;
    LNV_VERIFY_ARG(ui != NULL && desc != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_command_palette_add_provider");
    if (r != LNV_OK) return r;
    if (desc->size < sizeof(LnvPaletteProviderDesc) || desc->query == NULL || desc->execute == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_add_provider: invalid descriptor");
    }
    pfx = (desc->prefix_utf8 != NULL) ? desc->prefix_utf8 : "";
    plen = strlen(pfx);
    if (plen > LNV_PALETTE_MAX_PREFIX_BYTES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_command_palette_add_provider: prefix exceeds %u bytes",
                            (unsigned)LNV_PALETTE_MAX_PREFIX_BYTES);
    }
    if (plen > 0u && !lnv_uiev_clean_str_ok_(pfx, 1u, LNV_PALETTE_MAX_PREFIX_BYTES)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_add_provider: invalid prefix UTF-8");
    }
    if (desc->placeholder_utf8 != NULL && desc->placeholder_utf8[0] != '\0' &&
        !lnv_uiev_clean_str_ok_(desc->placeholder_utf8, 1u, 128u)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_add_provider: invalid placeholder");
    }
    pn = lnv_ui_get_node_(ui, palette);
    if (pn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wcp_is_palette_(pn)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_add_provider: node is not a CommandPalette");
    }
    st = (LnvUiCommandPaletteState_ *)pn->widget_state;
    if (st->provider_count >= LNV_PALETTE_MAX_PROVIDERS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_command_palette_add_provider: max providers (%u) reached",
                            (unsigned)LNV_PALETTE_MAX_PROVIDERS);
    }
    for (i = 0u; i < st->provider_count; ++i) {
        if (st->providers[i].prefix_len == plen &&
            (plen == 0u || memcmp(st->providers[i].prefix, pfx, plen) == 0)) {
            return lnv_ui_fail_(ui, LNV_ERR_ALREADY_EXISTS,
                                "lnv_command_palette_add_provider: duplicate prefix '%s'", pfx);
        }
    }
    slot = &st->providers[st->provider_count++];
    memset(slot, 0, sizeof(*slot));
    slot->id = st->next_provider_id++;
    if (plen > 0u) memcpy(slot->prefix, pfx, plen);
    slot->prefix[plen] = '\0';
    slot->prefix_len = plen;
    if (desc->placeholder_utf8 != NULL && desc->placeholder_utf8[0] != '\0') {
        size_t ph_len = strlen(desc->placeholder_utf8);
        if (ph_len > 128u) ph_len = 128u;
        memcpy(slot->placeholder, desc->placeholder_utf8, ph_len);
        slot->placeholder[ph_len] = '\0';
    }
    slot->query = desc->query;
    slot->execute = desc->execute;
    slot->user = desc->user;
    if (out_id != NULL) *out_id = slot->id;
    return LNV_OK;
}

void lnv_command_palette_remove_provider(LnvUi *ui, LnvNode palette, LnvPaletteProviderId id)
{
    LnvUiNode_ *pn;
    LnvUiCommandPaletteState_ *st;
    uint32_t i;
    if (ui == NULL || id == 0u) return;
    if (lnv_ui_check_mutable_(ui, "lnv_command_palette_remove_provider") != LNV_OK) return;
    pn = lnv_ui_get_node_(ui, palette);
    if (!lnv_wcp_is_palette_(pn)) return;
    st = (LnvUiCommandPaletteState_ *)pn->widget_state;
    for (i = 0u; i < st->provider_count; ++i) {
        if (st->providers[i].id == id) {
            if (st->active_query != NULL && st->active_query->provider_id == id) {
                lnv_wcp_cancel_active_query_(st);
            }
            if (st->active_provider_id == id) {
                st->active_provider_id = 0u;
                st->mixed_mode = false;
                st->query_final = true;
                lnv_wcp_clear_mixed_builtins_(ui, st);
                lnv_wcp_clear_items_(ui, st);
                lnv_ui_mark_node_dirty_handle_(ui, palette,
                                               LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                               LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            }
            if (i + 1u < st->provider_count) {
                memmove(&st->providers[i], &st->providers[i + 1u],
                        (size_t)(st->provider_count - i - 1u) * sizeof(LnvWcpProvider_));
            }
            st->provider_count--;
            return;
        }
    }
}

LnvResult lnv_command_palette_submit_results(LnvUi *ui, LnvNode palette,
                                             const LnvPaletteQuery *query,
                                             const LnvPaletteItem *items, uint32_t count,
                                             bool is_final, bool *out_accepted)
{
    LnvUiNode_ *pn;
    LnvUiCommandPaletteState_ *st;
    LnvWcpItem_ *staging = NULL;
    uint32_t i, s;
    LnvResult r;

    if (out_accepted != NULL) *out_accepted = false;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_command_palette_submit_results");
    if (r != LNV_OK) return r;
    if (count > 0u && items == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (count > LNV_PALETTE_MAX_RESULTS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_command_palette_submit_results: count exceeds %u",
                            (unsigned)LNV_PALETTE_MAX_RESULTS);
    }
    pn = lnv_ui_get_node_(ui, palette);
    if (pn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wcp_is_palette_(pn)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_command_palette_submit_results: node is not a CommandPalette");
    }
    st = (LnvUiCommandPaletteState_ *)pn->widget_state;

    /* Discard cancelled, foreign, superseded, or removed-provider queries cleanly. */
    if (query == NULL || lnv_palette_query_is_cancelled(query) ||
        query->palette_instance_id != st->instance_id ||
        st->active_query != query ||
        lnv_wcp_find_provider_const_(st, query->provider_id) == NULL) {
        return LNV_OK;
    }

    if (count > 0u) {
        staging = (LnvWcpItem_ *)lnv_alloc(ui->alloc, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
        if (staging == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(staging, 0, (size_t)count * sizeof(LnvWcpItem_));
    }

    for (i = 0u; i < count; ++i) {
        const LnvPaletteItem *src = &items[i];
        LnvWcpItem_ *dst = &staging[i];
        size_t ll;
        if (src->flags != 0u || src->reserved0 != 0u || src->reserved1 != 0u ||
            src->label_utf8 == NULL || src->label_utf8[0] == '\0' ||
            src->highlight_count > LNV_PALETTE_MAX_HIGHLIGHT_SPANS ||
            (src->highlight_count > 0u && src->highlights == NULL)) {
            uint32_t k;
            for (k = 0u; k < count; ++k) lnv_wcp_free_item_(ui, &staging[k]);
            lnv_free(ui->alloc, staging, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_submit_results: invalid item");
        }
        ll = strlen(src->label_utf8);
        if (ll > LNV_PALETTE_MAX_ITEM_TEXT_BYTES ||
            !lnv_uiev_clean_str_ok_(src->label_utf8, 1u, LNV_PALETTE_MAX_ITEM_TEXT_BYTES)) {
            uint32_t k;
            for (k = 0u; k < count; ++k) lnv_wcp_free_item_(ui, &staging[k]);
            lnv_free(ui->alloc, staging, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_command_palette_submit_results: invalid label");
        }
        dst->item_id = src->item_id;
        dst->score = src->score;
        dst->enabled = src->enabled;
        dst->label_len = ll;
        dst->label = lnv_uival_strdup_(ui->alloc, src->label_utf8, ll);
        if (dst->label == NULL) {
            uint32_t k;
            for (k = 0u; k < count; ++k) lnv_wcp_free_item_(ui, &staging[k]);
            lnv_free(ui->alloc, staging, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (src->detail_utf8 != NULL && src->detail_utf8[0] != '\0') {
            size_t dl = strlen(src->detail_utf8);
            if (dl > LNV_PALETTE_MAX_ITEM_TEXT_BYTES ||
                !lnv_uiev_clean_str_ok_(src->detail_utf8, 1u, LNV_PALETTE_MAX_ITEM_TEXT_BYTES)) {
                uint32_t k;
                for (k = 0u; k < count; ++k) lnv_wcp_free_item_(ui, &staging[k]);
                lnv_free(ui->alloc, staging, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_command_palette_submit_results: invalid detail");
            }
            dst->detail_len = dl;
            dst->detail = lnv_uival_strdup_(ui->alloc, src->detail_utf8, dl);
        }
        if (src->shortcut_utf8 != NULL && src->shortcut_utf8[0] != '\0') {
            size_t sl = strlen(src->shortcut_utf8);
            if (sl > LNV_WCP_MAX_SHORTCUT_B ||
                !lnv_uiev_clean_str_ok_(src->shortcut_utf8, 1u, LNV_WCP_MAX_SHORTCUT_B)) {
                uint32_t k;
                for (k = 0u; k < count; ++k) lnv_wcp_free_item_(ui, &staging[k]);
                lnv_free(ui->alloc, staging, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_command_palette_submit_results: invalid shortcut");
            }
            dst->shortcut_len = sl;
            dst->shortcut = lnv_uival_strdup_(ui->alloc, src->shortcut_utf8, sl);
        }
        if (src->icon_name != NULL && src->icon_name[0] != '\0') {
            size_t il = strlen(src->icon_name);
            if (il > LNV_WCP_MAX_ICON_B || !lnv_uiev_clean_str_ok_(src->icon_name, 1u, LNV_WCP_MAX_ICON_B)) {
                uint32_t k;
                for (k = 0u; k < count; ++k) lnv_wcp_free_item_(ui, &staging[k]);
                lnv_free(ui->alloc, staging, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_command_palette_submit_results: invalid icon_name");
            }
            dst->icon_name = lnv_uival_strdup_(ui->alloc, src->icon_name, il);
            lnv_ui_icon_mark_needed_(ui, dst->icon_name);
        }
        dst->highlight_count = src->highlight_count;
        for (s = 0u; s < src->highlight_count; ++s) {
            if (src->highlights[s].start > ll || src->highlights[s].len > ll - src->highlights[s].start ||
                !lnv_wcp_is_utf8_boundary_(src->label_utf8, ll, src->highlights[s].start) ||
                !lnv_wcp_is_utf8_boundary_(src->label_utf8, ll, src->highlights[s].start + src->highlights[s].len)) {
                uint32_t k;
                for (k = 0u; k < count; ++k) lnv_wcp_free_item_(ui, &staging[k]);
                lnv_free(ui->alloc, staging, (size_t)count * sizeof(LnvWcpItem_), LNV_ALIGNOF(LnvWcpItem_));
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_command_palette_submit_results: highlight span out of range or mid-codepoint");
            }
            dst->highlights[s] = src->highlights[s];
        }
    }

    /* rv430 B11: stable sort descending by score; preserve selection by item_id; merge built-ins in mixed mode. */
    {
        bool had_sel = (st->selected_idx >= 0 && (uint32_t)st->selected_idx < st->item_count);
        bool sel_was_visible = had_sel && lnv_wcp_is_selected_visible_(st);
        uint64_t sel_id = had_sel ? st->items[st->selected_idx].item_id : 0u;
        bool sel_b = had_sel && (st->items[st->selected_idx].builtin_cmd.id != 0u);
        float old_scroll = st->scroll_y;
        LnvWcpItem_ *final_items = staging;
        uint32_t final_count = count;
        uint32_t final_cap = count;

        if (st->mixed_mode && st->mixed_builtin_count > 0u) {
            LnvWcpItem_ *merged = NULL;
            uint32_t mcnt = 0u, mcap = 0u;
            LnvResult mr = lnv_wcp_merge_mixed_(ui, staging, count, count,
                                                st->mixed_builtins, st->mixed_builtin_count,
                                                &merged, &mcnt, &mcap);
            if (mr != LNV_OK) return mr;
            final_items = merged;
            final_count = mcnt;
            final_cap = mcap;
        } else if (final_count > 1u) {
            lnv_wcp_stable_sort_items_(final_items, final_count);
        }

        lnv_wcp_clear_items_(ui, st);
        st->items = final_items;
        st->item_count = final_count;
        st->item_cap = final_cap;
        st->selected_idx = lnv_wcp_restore_selected_by_id_(st->items, st->item_count, had_sel, sel_id, sel_b);
        if (had_sel) {
            st->scroll_y = old_scroll;
            lnv_wcp_clamp_scroll_(st);
            if (sel_was_visible && !st->press_active && !st->touch_active) lnv_wcp_ensure_selected_visible_(st);
        }
        st->has_submitted_results = true;
        st->query_final = is_final;
        if (out_accepted != NULL) *out_accepted = true;
        lnv_wcp_announce_results_(ui, palette, final_count);
        lnv_ui_mark_node_dirty_handle_(ui, palette,
                                       LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                                       LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
    return LNV_OK;
}
