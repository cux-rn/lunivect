/*
 * Lunivect Layout Syntax - red tree builder, line/col table, lossless printer & zero-copy AST views
 * (T3-LAY-01, RFC-0015, docs/layout/02-compiler-pipeline.md §4–5).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_syntax_internal.h"

/* ==== Line Table & O(log L) Offset -> (Line, Col) ============================================ */

LnvResult lnvl_build_line_table_(const LnvAllocator *alloc, const char *src, uint32_t len,
                                 uint32_t **out_starts, uint32_t *out_count)
{
    uint32_t lines = 1u;
    uint32_t i;
    uint32_t *starts;
    uint32_t w = 0u;
    size_t bytes;

    for (i = 0u; i < len; i++) {
        if (src[i] == '\r') {
            if (i + 1u < len && src[i + 1u] == '\n') i++;
            lines++;
        } else if (src[i] == '\n') {
            lines++;
        }
    }

    if (lnv_mul_overflow_size((size_t)lines, sizeof(uint32_t), &bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    starts = (uint32_t *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(uint32_t));
    if (starts == NULL) return LNV_ERR_OUT_OF_MEMORY;

    starts[w++] = 0u;
    for (i = 0u; i < len; i++) {
        if (src[i] == '\r') {
            if (i + 1u < len && src[i + 1u] == '\n') i++;
            starts[w++] = i + 1u;
        } else if (src[i] == '\n') {
            starts[w++] = i + 1u;
        }
    }

    *out_starts = starts;
    *out_count = lines;
    return LNV_OK;
}

void lnvl_resolve_line_col_(const uint32_t *line_starts, uint32_t line_count,
                            uint32_t offset, uint32_t *out_line, uint32_t *out_col)
{
    uint32_t lo = 0u;
    uint32_t hi = line_count;
    uint32_t line_idx;

    if (line_starts == NULL || line_count == 0u) {
        if (out_line != NULL) *out_line = 1u;
        if (out_col != NULL) *out_col = offset + 1u;
        return;
    }

    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (line_starts[mid] <= offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    line_idx = lo;
    if (out_line != NULL) *out_line = line_idx + 1u;
    if (out_col != NULL) *out_col = (offset - line_starts[line_idx]) + 1u;
}

/* ==== Pre-Flattened Red Table Builder (Iterative BFS-friendly or Explicit Pre-Order) ========= */

static uint32_t lnvl_count_green_nodes_(const LnvlGreenNode *g)
{
    uint32_t total = 1u;
    uint32_t i;
    if (g == NULL) return 0u;
    for (i = 0u; i < g->child_count; i++) {
        total += lnvl_count_green_nodes_(g->children[i]);
    }
    return total;
}

/* Store siblings contiguously so child `k` of red node `r` is simply `r.first_child_idx + k` (O(1))! */
static void lnvl_fill_red_recursive_(LnvlRedEntry_ *entries, uint32_t *io_cursor,
                                     uint32_t self_idx)
{
    const LnvlGreenNode *g = entries[self_idx].green;
    uint32_t child_cnt = g->child_count;
    uint32_t first_idx;
    uint32_t off;
    uint32_t i;

    if (child_cnt == 0u) {
        entries[self_idx].first_child_idx = UINT32_MAX;
        return;
    }

    first_idx = *io_cursor;
    *io_cursor += child_cnt;
    entries[self_idx].first_child_idx = first_idx;

    off = entries[self_idx].offset;
    for (i = 0u; i < child_cnt; i++) {
        const LnvlGreenNode *cg = g->children[i];
        entries[first_idx + i].green = cg;
        entries[first_idx + i].offset = off;
        entries[first_idx + i].parent_idx = self_idx;
        entries[first_idx + i].first_child_idx = UINT32_MAX;
        off += cg->text_len;
    }

    for (i = 0u; i < child_cnt; i++) {
        if (g->children[i]->child_count > 0u) {
            lnvl_fill_red_recursive_(entries, io_cursor, first_idx + i);
        }
    }
}

/* In LNVL_PARSE_FAST mode trivia tokens are omitted, so derive offsets directly from token pointers. */
static void lnvl_fill_red_fast_(const LnvlCst *cst, LnvlRedEntry_ *entries, uint32_t *io_cursor,
                                uint32_t self_idx)
{
    const LnvlGreenNode *g = entries[self_idx].green;
    uint32_t child_cnt = g->child_count;
    uint32_t first_idx;
    uint32_t i;

    if (child_cnt == 0u) {
        entries[self_idx].first_child_idx = UINT32_MAX;
        if (g->kind == LNVL_CST_TOKEN && g->token_text != NULL
            && g->token_text >= cst->source
            && g->token_text <= cst->source + cst->source_len) {
            entries[self_idx].offset = (uint32_t)(g->token_text - cst->source);
        }
        return;
    }

    first_idx = *io_cursor;
    *io_cursor += child_cnt;
    entries[self_idx].first_child_idx = first_idx;

    for (i = 0u; i < child_cnt; i++) {
        entries[first_idx + i].green = g->children[i];
        entries[first_idx + i].offset = entries[self_idx].offset;
        entries[first_idx + i].parent_idx = self_idx;
        entries[first_idx + i].first_child_idx = UINT32_MAX;
    }

    for (i = 0u; i < child_cnt; i++) {
        lnvl_fill_red_fast_(cst, entries, io_cursor, first_idx + i);
    }

    entries[self_idx].offset = entries[first_idx].offset;
}

LnvResult lnvl_build_red_table_(LnvlCst *cst)
{
    uint32_t total;
    size_t bytes;
    uint32_t cursor = 1u;

    if (cst == NULL || cst->root == NULL) return LNV_ERR_INVALID_ARGUMENT;
    total = lnvl_count_green_nodes_(cst->root);
    if (lnv_mul_overflow_size((size_t)total, sizeof(LnvlRedEntry_), &bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    cst->red_entries = (LnvlRedEntry_ *)lnv_alloc(cst->alloc, bytes, LNV_ALIGNOF(LnvlRedEntry_));
    if (cst->red_entries == NULL) return LNV_ERR_OUT_OF_MEMORY;

    cst->red_entries[0].green = cst->root;
    cst->red_entries[0].offset = 0u;
    cst->red_entries[0].parent_idx = UINT32_MAX;
    cst->red_entries[0].first_child_idx = UINT32_MAX;
    if ((cst->flags & LNVL_PARSE_FAST) != 0u) {
        lnvl_fill_red_fast_(cst, cst->red_entries, &cursor, 0u);
    } else {
        lnvl_fill_red_recursive_(cst->red_entries, &cursor, 0u);
    }
    cst->red_count = total;
    return LNV_OK;
}

/* ==== CST Queries & Lossless Round-Trip Printer ============================================== */

const LnvlGreenNode *lnvl_cst_green_root(const LnvlCst *cst)
{
    return cst != NULL ? cst->root : NULL;
}

LnvlStr lnvl_cst_source(const LnvlCst *cst)
{
    LnvlStr s = { NULL, 0u };
    if (cst != NULL) {
        s.data = cst->source;
        s.len = cst->source_len;
    }
    return s;
}

uint32_t lnvl_cst_diag_count(const LnvlCst *cst)
{
    return cst != NULL ? cst->diag_count : 0u;
}

const LnvlDiag *lnvl_cst_diag(const LnvlCst *cst, uint32_t index)
{
    if (cst == NULL || index >= cst->diag_count) return NULL;
    return &cst->diags[index];
}

bool lnvl_cst_has_errors(const LnvlCst *cst)
{
    return cst != NULL ? cst->has_errors : false;
}

uint32_t lnvl_cst_version_major(const LnvlCst *cst)
{
    return cst != NULL ? cst->version_major : 0u;
}

bool lnvl_cst_has_version_pragma(const LnvlCst *cst)
{
    return cst != NULL ? cst->has_version_pragma : false;
}

void lnvl_cst_offset_to_line_col(const LnvlCst *cst, uint32_t offset,
                                 uint32_t *out_line, uint32_t *out_col)
{
    if (cst == NULL) {
        if (out_line != NULL) *out_line = 1u;
        if (out_col != NULL) *out_col = 1u;
        return;
    }
    if (offset > cst->source_len) offset = cst->source_len;
    lnvl_resolve_line_col_(cst->line_starts, cst->line_count, offset, out_line, out_col);
}

static void lnvl_print_green_rec_(const LnvlGreenNode *g, char *dst, size_t *io_pos)
{
    uint32_t i;
    if (g == NULL) return;
    if (g->kind == LNVL_CST_TOKEN) {
        if (g->text_len > 0u && g->token_text != NULL) {
            memcpy(dst + *io_pos, g->token_text, (size_t)g->text_len);
            *io_pos += (size_t)g->text_len;
        }
        return;
    }
    for (i = 0u; i < g->child_count; i++) {
        lnvl_print_green_rec_(g->children[i], dst, io_pos);
    }
}

LnvResult lnvl_cst_print(const LnvlCst *cst, const LnvAllocator *alloc,
                         char **out_buf, size_t *out_len)
{
    size_t total;
    char *buf;
    size_t pos = 0u;

    if (out_buf != NULL) *out_buf = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (cst == NULL || cst->root == NULL || alloc == NULL || out_buf == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    total = (size_t)cst->root->text_len;
    buf = (char *)lnv_alloc(alloc, total + 1u, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;

    lnvl_print_green_rec_(cst->root, buf, &pos);
    buf[pos] = '\0';
    *out_buf = buf;
    if (out_len != NULL) *out_len = pos;
    return LNV_OK;
}

/* ==== Red Tree Cursor API ==================================================================== */

static LnvlRedNode lnvl_red_at_(const LnvlCst *cst, uint32_t idx)
{
    LnvlRedNode r;
    if (cst == NULL || idx >= cst->red_count) {
        r.cst = NULL;
        r.green = NULL;
        r.offset = 0u;
        r.index = UINT32_MAX;
        r.parent_idx = UINT32_MAX;
        return r;
    }
    r.cst = cst;
    r.green = cst->red_entries[idx].green;
    r.offset = cst->red_entries[idx].offset;
    r.index = idx;
    r.parent_idx = cst->red_entries[idx].parent_idx;
    return r;
}

LnvlRedNode lnvl_cst_red_root(const LnvlCst *cst)
{
    return lnvl_red_at_(cst, 0u);
}

bool lnvl_red_is_null(LnvlRedNode node)
{
    return node.cst == NULL || node.green == NULL || node.index == UINT32_MAX;
}

uint32_t lnvl_red_child_count(LnvlRedNode node)
{
    return lnvl_red_is_null(node) ? 0u : node.green->child_count;
}

LnvlRedNode lnvl_red_child(LnvlRedNode node, uint32_t index)
{
    uint32_t first;
    if (lnvl_red_is_null(node) || index >= node.green->child_count) {
        return lnvl_red_at_(NULL, UINT32_MAX);
    }
    first = node.cst->red_entries[node.index].first_child_idx;
    if (first == UINT32_MAX) return lnvl_red_at_(NULL, UINT32_MAX);
    return lnvl_red_at_(node.cst, first + index);
}

LnvlRedNode lnvl_red_parent(LnvlRedNode node)
{
    if (lnvl_red_is_null(node) || node.parent_idx == UINT32_MAX) {
        return lnvl_red_at_(NULL, UINT32_MAX);
    }
    return lnvl_red_at_(node.cst, node.parent_idx);
}

LnvlRange lnvl_red_range(LnvlRedNode node)
{
    LnvlRange rg = { 0u, 0u };
    if (!lnvl_red_is_null(node)) {
        rg.offset = node.offset;
        rg.length = node.green->text_len;
    }
    return rg;
}

LnvlStr lnvl_red_text(LnvlRedNode node)
{
    LnvlStr s = { NULL, 0u };
    if (!lnvl_red_is_null(node)) {
        if (node.green->kind == LNVL_CST_TOKEN) {
            s.data = node.green->token_text;
            s.len = node.green->text_len;
        } else if ((node.cst->flags & LNVL_PARSE_FAST) != 0u) {
            LnvlRedNode right = node;
            while (lnvl_red_child_count(right) > 0u) {
                right = lnvl_red_child(right, lnvl_red_child_count(right) - 1u);
            }
            if (!lnvl_red_is_null(right)) {
                uint32_t end_off = right.offset + right.green->text_len;
                if (end_off >= node.offset && end_off <= node.cst->source_len) {
                    s.data = node.cst->source + node.offset;
                    s.len = end_off - node.offset;
                }
            }
        } else if (node.offset + node.green->text_len <= node.cst->source_len) {
            s.data = node.cst->source + node.offset;
            s.len = node.green->text_len;
        }
    }
    return s;
}

/* ==== Zero-Copy Typed AST Views (02-compiler-pipeline.md §5) ================================= */

static bool lnvl_is_value_cst_(LnvlCstKind k)
{
    return k == LNVL_CST_LITERAL || k == LNVL_CST_NODE
        || k == LNVL_CST_VALUE_TABLE || k == LNVL_CST_INTRINSIC || k == LNVL_CST_ERROR;
}

LnvlNodeView lnvl_cst_root_node(const LnvlCst *cst)
{
    LnvlNodeView v = { NULL, UINT32_MAX };
    LnvlRedNode doc = lnvl_cst_red_root(cst);
    uint32_t i, n;
    if (lnvl_red_is_null(doc)) return v;
    n = lnvl_red_child_count(doc);
    for (i = 0u; i < n; i++) {
        LnvlRedNode c = lnvl_red_child(doc, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_NODE) {
            v.cst = cst;
            v.index = c.index;
            return v;
        }
    }
    return v;
}

bool lnvl_node_is_null(LnvlNodeView n)
{
    return n.cst == NULL || n.index >= n.cst->red_count
        || n.cst->red_entries[n.index].green->kind != LNVL_CST_NODE;
}

LnvlRedNode lnvl_node_as_red(LnvlNodeView n)
{
    LnvlRedNode empty = { NULL, NULL, 0u, UINT32_MAX, UINT32_MAX };
    if (lnvl_node_is_null(n)) return empty;
    return lnvl_red_at_(n.cst, n.index);
}

LnvlNodeView lnvl_red_as_node(LnvlRedNode r)
{
    LnvlNodeView nv = { NULL, UINT32_MAX };
    if (!lnvl_red_is_null(r) && r.green->kind == LNVL_CST_NODE) {
        nv.cst = r.cst;
        nv.index = r.index;
    }
    return nv;
}

LnvlFieldView lnvl_red_as_field(LnvlRedNode r)
{
    LnvlFieldView fv = { NULL, UINT32_MAX };
    if (!lnvl_red_is_null(r) && r.green->kind == LNVL_CST_FIELD) {
        fv.cst = r.cst;
        fv.index = r.index;
    }
    return fv;
}

LnvlRange lnvl_node_range(LnvlNodeView n)
{
    return lnvl_node_is_null(n) ? (LnvlRange){ 0u, 0u } : lnvl_red_range(lnvl_red_at_(n.cst, n.index));
}

LnvlStr lnvl_node_type_name(LnvlNodeView n)
{
    LnvlStr empty = { NULL, 0u };
    LnvlRedNode rn;
    uint32_t i, cnt;
    if (lnvl_node_is_null(n)) return empty;
    rn = lnvl_red_at_(n.cst, n.index);
    cnt = lnvl_red_child_count(rn);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rn, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_TYPE_NAME) {
            return lnvl_red_text(c);
        }
    }
    return empty;
}

uint32_t lnvl_node_field_count(LnvlNodeView n)
{
    LnvlRedNode rn;
    uint32_t i, cnt, out = 0u;
    if (lnvl_node_is_null(n)) return 0u;
    rn = lnvl_red_at_(n.cst, n.index);
    cnt = lnvl_red_child_count(rn);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rn, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_FIELD) out++;
    }
    return out;
}

LnvlFieldView lnvl_node_field(LnvlNodeView n, uint32_t idx)
{
    LnvlFieldView fv = { NULL, UINT32_MAX };
    LnvlRedNode rn;
    uint32_t i, cnt, seen = 0u;
    if (lnvl_node_is_null(n)) return fv;
    rn = lnvl_red_at_(n.cst, n.index);
    cnt = lnvl_red_child_count(rn);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rn, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_FIELD) {
            if (seen == idx) {
                fv.cst = n.cst;
                fv.index = c.index;
                return fv;
            }
            seen++;
        }
    }
    return fv;
}

uint32_t lnvl_node_child_count(LnvlNodeView n)
{
    LnvlRedNode rn;
    uint32_t i, cnt, out = 0u;
    if (lnvl_node_is_null(n)) return 0u;
    rn = lnvl_red_at_(n.cst, n.index);
    cnt = lnvl_red_child_count(rn);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rn, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_NODE) out++;
    }
    return out;
}

LnvlNodeView lnvl_node_child(LnvlNodeView n, uint32_t idx)
{
    LnvlNodeView nv = { NULL, UINT32_MAX };
    LnvlRedNode rn;
    uint32_t i, cnt, seen = 0u;
    if (lnvl_node_is_null(n)) return nv;
    rn = lnvl_red_at_(n.cst, n.index);
    cnt = lnvl_red_child_count(rn);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rn, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_NODE) {
            if (seen == idx) {
                nv.cst = n.cst;
                nv.index = c.index;
                return nv;
            }
            seen++;
        }
    }
    return nv;
}

bool lnvl_field_is_null(LnvlFieldView f)
{
    return f.cst == NULL || f.index >= f.cst->red_count
        || f.cst->red_entries[f.index].green->kind != LNVL_CST_FIELD;
}

LnvlRange lnvl_field_range(LnvlFieldView f)
{
    return lnvl_field_is_null(f) ? (LnvlRange){ 0u, 0u } : lnvl_red_range(lnvl_red_at_(f.cst, f.index));
}

LnvlStr lnvl_field_key(LnvlFieldView f, bool *out_is_bracketed)
{
    LnvlStr empty = { NULL, 0u };
    LnvlRedNode rf;
    uint32_t i, cnt;
    bool bracketed = false;

    if (out_is_bracketed != NULL) *out_is_bracketed = false;
    if (lnvl_field_is_null(f)) return empty;
    rf = lnvl_red_at_(f.cst, f.index);
    cnt = lnvl_red_child_count(rf);

    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rf, i);
        if (lnvl_red_is_null(c)) continue;
        if (c.green->kind == LNVL_CST_TOKEN && c.green->token_kind == LNVL_TOK_EQ) break;
        if (c.green->kind == LNVL_CST_TOKEN && c.green->token_kind == LNVL_TOK_LBRACKET) {
            bracketed = true;
            continue;
        }
        if (bracketed && c.green->kind == LNVL_CST_LITERAL) {
            if (out_is_bracketed != NULL) *out_is_bracketed = true;
            return lnvl_red_text(c);
        }
        if (!bracketed && c.green->kind == LNVL_CST_TOKEN
            && (c.green->token_kind == LNVL_TOK_IDENT || c.green->token_kind == LNVL_TOK_INTRINSIC)) {
            return lnvl_red_text(c);
        }
    }
    return empty;
}

LnvlValueView lnvl_field_value(LnvlFieldView f)
{
    LnvlValueView vv = { NULL, UINT32_MAX };
    LnvlRedNode rf;
    uint32_t i, cnt;
    bool after_eq = false;
    if (lnvl_field_is_null(f)) return vv;
    rf = lnvl_red_at_(f.cst, f.index);
    cnt = lnvl_red_child_count(rf);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rf, i);
        if (lnvl_red_is_null(c)) continue;
        if (c.green->kind == LNVL_CST_TOKEN && c.green->token_kind == LNVL_TOK_EQ) {
            after_eq = true;
            continue;
        }
        if (after_eq && lnvl_is_value_cst_(c.green->kind)) {
            vv.cst = f.cst;
            vv.index = c.index;
            return vv;
        }
    }
    return vv;
}

LnvlValueKind lnvl_value_kind(LnvlValueView v)
{
    LnvlRedNode rv;
    uint32_t i, cnt;
    if (v.cst == NULL || v.index >= v.cst->red_count) return LNVL_VAL_NONE;
    rv = lnvl_red_at_(v.cst, v.index);
    switch (rv.green->kind) {
    case LNVL_CST_NODE:        return LNVL_VAL_NODE;
    case LNVL_CST_VALUE_TABLE: return LNVL_VAL_TABLE;
    case LNVL_CST_INTRINSIC:   return LNVL_VAL_INTRINSIC;
    case LNVL_CST_ERROR:       return LNVL_VAL_ERROR;
    case LNVL_CST_LITERAL:
        cnt = lnvl_red_child_count(rv);
        for (i = 0u; i < cnt; i++) {
            LnvlRedNode c = lnvl_red_child(rv, i);
            if (lnvl_red_is_null(c) || c.green->kind != LNVL_CST_TOKEN) continue;
            switch (c.green->token_kind) {
            case LNVL_TOK_STRING:   return LNVL_VAL_STRING;
            case LNVL_TOK_NUMBER:   return LNVL_VAL_NUMBER;
            case LNVL_TOK_KW_TRUE:
            case LNVL_TOK_KW_FALSE: return LNVL_VAL_BOOL;
            case LNVL_TOK_KW_NIL:   return LNVL_VAL_NIL;
            default: break;
            }
        }
        return LNVL_VAL_ERROR;
    default:
        return LNVL_VAL_NONE;
    }
}

LnvlRange lnvl_value_range(LnvlValueView v)
{
    if (v.cst == NULL || v.index >= v.cst->red_count) return (LnvlRange){ 0u, 0u };
    return lnvl_red_range(lnvl_red_at_(v.cst, v.index));
}

LnvlStr lnvl_value_text(LnvlValueView v)
{
    LnvlStr empty = { NULL, 0u };
    LnvlRedNode rv;
    if (v.cst == NULL || v.index >= v.cst->red_count) return empty;
    rv = lnvl_red_at_(v.cst, v.index);
    if (rv.green->kind == LNVL_CST_LITERAL) {
        uint32_t i, cnt = lnvl_red_child_count(rv);
        for (i = 0u; i < cnt; i++) {
            LnvlRedNode c = lnvl_red_child(rv, i);
            if (lnvl_red_is_null(c)) continue;
            if (c.green->kind == LNVL_CST_TOKEN && c.green->token_kind == LNVL_TOK_NUMBER) {
                return lnvl_red_text(c);
            }
            if (c.green->kind == LNVL_CST_TOKEN
                && (c.green->token_kind == LNVL_TOK_STRING || c.green->token_kind == LNVL_TOK_KW_TRUE
                    || c.green->token_kind == LNVL_TOK_KW_FALSE || c.green->token_kind == LNVL_TOK_KW_NIL)) {
                return lnvl_red_text(c);
            }
        }
    }
    return lnvl_red_text(rv);
}

bool lnvl_value_is_negative_number(LnvlValueView v)
{
    LnvlRedNode rv;
    uint32_t i, cnt;
    if (v.cst == NULL || v.index >= v.cst->red_count) return false;
    rv = lnvl_red_at_(v.cst, v.index);
    if (rv.green->kind != LNVL_CST_LITERAL) return false;
    cnt = lnvl_red_child_count(rv);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rv, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_TOKEN && c.green->token_kind == LNVL_TOK_MINUS) return true;
    }
    return false;
}

bool lnvl_value_bool(LnvlValueView v)
{
    LnvlRedNode rv;
    uint32_t i, cnt;
    if (v.cst == NULL || v.index >= v.cst->red_count) return false;
    rv = lnvl_red_at_(v.cst, v.index);
    if (rv.green->kind != LNVL_CST_LITERAL) return false;
    cnt = lnvl_red_child_count(rv);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rv, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_TOKEN && c.green->token_kind == LNVL_TOK_KW_TRUE) return true;
    }
    return false;
}

LnvlNodeView lnvl_value_as_node(LnvlValueView v)
{
    LnvlNodeView nv = { NULL, UINT32_MAX };
    if (lnvl_value_kind(v) == LNVL_VAL_NODE) {
        nv.cst = v.cst;
        nv.index = v.index;
    }
    return nv;
}

LnvlTableView lnvl_value_as_table(LnvlValueView v)
{
    LnvlTableView tv = { NULL, UINT32_MAX };
    if (lnvl_value_kind(v) == LNVL_VAL_TABLE) {
        tv.cst = v.cst;
        tv.index = v.index;
    }
    return tv;
}

LnvlIntrinsicView lnvl_value_as_intrinsic(LnvlValueView v)
{
    LnvlIntrinsicView iv = { NULL, UINT32_MAX };
    if (lnvl_value_kind(v) == LNVL_VAL_INTRINSIC) {
        iv.cst = v.cst;
        iv.index = v.index;
    }
    return iv;
}

static bool lnvl_is_table_item_(LnvlCstKind k)
{
    return k == LNVL_CST_FIELD || lnvl_is_value_cst_(k);
}

uint32_t lnvl_table_item_count(LnvlTableView t)
{
    LnvlRedNode rt;
    uint32_t i, cnt, out = 0u;
    if (t.cst == NULL || t.index >= t.cst->red_count) return 0u;
    rt = lnvl_red_at_(t.cst, t.index);
    if (rt.green->kind != LNVL_CST_VALUE_TABLE) return 0u;
    cnt = lnvl_red_child_count(rt);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rt, i);
        if (!lnvl_red_is_null(c) && lnvl_is_table_item_(c.green->kind)) out++;
    }
    return out;
}

static LnvlRedNode lnvl_table_nth_item_(LnvlTableView t, uint32_t idx)
{
    LnvlRedNode rt;
    uint32_t i, cnt, seen = 0u;
    if (t.cst == NULL || t.index >= t.cst->red_count) return lnvl_red_at_(NULL, UINT32_MAX);
    rt = lnvl_red_at_(t.cst, t.index);
    if (rt.green->kind != LNVL_CST_VALUE_TABLE) return lnvl_red_at_(NULL, UINT32_MAX);
    cnt = lnvl_red_child_count(rt);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(rt, i);
        if (!lnvl_red_is_null(c) && lnvl_is_table_item_(c.green->kind)) {
            if (seen == idx) return c;
            seen++;
        }
    }
    return lnvl_red_at_(NULL, UINT32_MAX);
}

bool lnvl_table_item_is_field(LnvlTableView t, uint32_t i)
{
    LnvlRedNode item = lnvl_table_nth_item_(t, i);
    return !lnvl_red_is_null(item) && item.green->kind == LNVL_CST_FIELD;
}

LnvlFieldView lnvl_table_item_as_field(LnvlTableView t, uint32_t i)
{
    LnvlFieldView fv = { NULL, UINT32_MAX };
    LnvlRedNode item = lnvl_table_nth_item_(t, i);
    if (!lnvl_red_is_null(item) && item.green->kind == LNVL_CST_FIELD) {
        fv.cst = t.cst;
        fv.index = item.index;
    }
    return fv;
}

LnvlValueView lnvl_table_item_as_value(LnvlTableView t, uint32_t i)
{
    LnvlValueView vv = { NULL, UINT32_MAX };
    LnvlRedNode item = lnvl_table_nth_item_(t, i);
    if (!lnvl_red_is_null(item) && lnvl_is_value_cst_(item.green->kind)) {
        vv.cst = t.cst;
        vv.index = item.index;
    }
    return vv;
}

LnvlIntrinsicKind lnvl_intrinsic_kind(LnvlIntrinsicView iv)
{
    if (iv.cst == NULL || iv.index >= iv.cst->red_count) return LNVL_INTRINSIC_NONE;
    if (iv.cst->red_entries[iv.index].green->kind != LNVL_CST_INTRINSIC) return LNVL_INTRINSIC_NONE;
    return iv.cst->red_entries[iv.index].green->intrinsic_kind;
}

LnvlStr lnvl_intrinsic_name(LnvlIntrinsicView iv)
{
    LnvlStr empty = { NULL, 0u };
    LnvlRedNode ri;
    uint32_t i, cnt;
    if (iv.cst == NULL || iv.index >= iv.cst->red_count) return empty;
    ri = lnvl_red_at_(iv.cst, iv.index);
    if (ri.green->kind != LNVL_CST_INTRINSIC) return empty;
    cnt = lnvl_red_child_count(ri);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(ri, i);
        if (!lnvl_red_is_null(c) && c.green->kind == LNVL_CST_TOKEN && c.green->token_kind == LNVL_TOK_INTRINSIC) {
            return lnvl_red_text(c);
        }
    }
    return empty;
}

uint32_t lnvl_intrinsic_arg_count(LnvlIntrinsicView iv)
{
    LnvlRedNode ri;
    uint32_t i, cnt, out = 0u;
    if (iv.cst == NULL || iv.index >= iv.cst->red_count) return 0u;
    ri = lnvl_red_at_(iv.cst, iv.index);
    if (ri.green->kind != LNVL_CST_INTRINSIC) return 0u;
    cnt = lnvl_red_child_count(ri);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(ri, i);
        if (!lnvl_red_is_null(c) && lnvl_is_value_cst_(c.green->kind)) out++;
    }
    return out;
}

LnvlValueView lnvl_intrinsic_arg(LnvlIntrinsicView iv, uint32_t idx)
{
    LnvlValueView vv = { NULL, UINT32_MAX };
    LnvlRedNode ri;
    uint32_t i, cnt, seen = 0u;
    if (iv.cst == NULL || iv.index >= iv.cst->red_count) return vv;
    ri = lnvl_red_at_(iv.cst, iv.index);
    if (ri.green->kind != LNVL_CST_INTRINSIC) return vv;
    cnt = lnvl_red_child_count(ri);
    for (i = 0u; i < cnt; i++) {
        LnvlRedNode c = lnvl_red_child(ri, i);
        if (!lnvl_red_is_null(c) && lnvl_is_value_cst_(c.green->kind)) {
            if (seen == idx) {
                vv.cst = iv.cst;
                vv.index = c.index;
                return vv;
            }
            seen++;
        }
    }
    return vv;
}
