/*
 * Lunivect Layout Syntax - comment-preserving CST formatter (T3-LAY-01, RFC-0015, 02-compiler-pipeline §8).
 * SPDX-License-Identifier: MIT
 *
 * Operates strictly on the lossless green CST:
 * - Preserves BOM, line-1 version pragma, every line/block comment, and every non-trivia token verbatim;
 * - Canonical style: 4-space indent, ';' element separators, type name on line 1, idempotent;
 * - Local-style mode: infers dominant indent width (2 or 4) and separator (';' or ',') from the document;
 * - Documents with syntax errors are returned verbatim without damaging user code.
 */
#include "lnvl_syntax_internal.h"

typedef struct LnvlFmt_ {
    const LnvAllocator *alloc;
    char               *buf;
    size_t              len;
    size_t              cap;
    uint32_t            indent_width;
    char                sep_char;
    uint32_t            depth;
    bool                at_line_start;
    bool                after_long_comment;
    bool                oom;
} LnvlFmt_;

static void lnvl_fmt_reserve_(LnvlFmt_ *F, size_t extra)
{
    if (F->oom) return;
    if (F->len + extra + 1u <= F->cap) return;
    {
        size_t nc = F->cap == 0u ? 256u : F->cap * 2u;
        char *nb;
        while (nc < F->len + extra + 1u) {
            if (nc > (size_t)LNVL_MAX_FILE_BYTES * 2u) {
                F->oom = true;
                return;
            }
            nc *= 2u;
        }
        nb = (char *)lnv_realloc(F->alloc, F->buf, F->cap, nc, 1u);
        if (nb == NULL) {
            F->oom = true;
            return;
        }
        F->buf = nb;
        F->cap = nc;
    }
}

static void lnvl_fmt_bytes_(LnvlFmt_ *F, const char *p, size_t n)
{
    if (F->oom || n == 0u) return;
    lnvl_fmt_reserve_(F, n);
    if (F->oom) return;
    memcpy(F->buf + F->len, p, n);
    F->len += n;
    F->at_line_start = (p[n - 1u] == '\n');
    F->after_long_comment = false;
}

static void lnvl_fmt_char_(LnvlFmt_ *F, char c)
{
    lnvl_fmt_bytes_(F, &c, 1u);
}

static void lnvl_fmt_space_if_needed_(LnvlFmt_ *F)
{
    if (!F->at_line_start && F->len > 0u) {
        char prev = F->buf[F->len - 1u];
        if (prev != ' ' && prev != '(' && prev != '[') {
            lnvl_fmt_char_(F, ' ');
        }
    }
}

static void lnvl_fmt_indent_(LnvlFmt_ *F)
{
    uint32_t spaces = F->depth * F->indent_width;
    uint32_t i;
    if (spaces > 512u) spaces = 512u;
    lnvl_fmt_reserve_(F, (size_t)spaces);
    if (F->oom) return;
    for (i = 0u; i < spaces; i++) {
        F->buf[F->len++] = ' ';
    }
    if (spaces > 0u) F->at_line_start = false;
    F->after_long_comment = false;
}

static void lnvl_fmt_prepare_inline_tok_(LnvlFmt_ *F, bool space_after_long_comment)
{
    if (F->at_line_start) {
        lnvl_fmt_indent_(F);
    } else if (F->after_long_comment && space_after_long_comment) {
        lnvl_fmt_space_if_needed_(F);
    }
    F->after_long_comment = false;
}

static void lnvl_fmt_nl_(LnvlFmt_ *F)
{
    lnvl_fmt_char_(F, '\n');
}

/* Emit any comments inside a subtree verbatim when we skip whitespace/newlines. */
static bool lnvl_green_has_comments_(const LnvlGreenNode *g)
{
    uint32_t i;
    if (g == NULL) return false;
    if (g->kind == LNVL_CST_TOKEN) {
        return g->token_kind == LNVL_TOK_COMMENT;
    }
    for (i = 0u; i < g->child_count; i++) {
        if (lnvl_green_has_comments_(g->children[i])) return true;
    }
    return false;
}

/* AST-invariant complexity check for items inside a value table: any nested node, nested value
 * table (including inside an intrinsic call such as `res { ... }`), or comment forces multiline
 * formatting on BOTH pass 1 and pass 2 regardless of input whitespace. */
static bool lnvl_green_is_complex_table_item_(const LnvlGreenNode *g)
{
    uint32_t i;
    if (g == NULL) return false;
    if (g->kind == LNVL_CST_NODE || g->kind == LNVL_CST_VALUE_TABLE) return true;
    if (g->kind == LNVL_CST_TOKEN) return g->token_kind == LNVL_TOK_COMMENT;
    for (i = 0u; i < g->child_count; i++) {
        if (lnvl_green_is_complex_table_item_(g->children[i])) return true;
    }
    return false;
}

/* AST-invariant canonical length (non-trivia tokens only) so inline-vs-multiline table decisions
 * never flip between pass 1 and pass 2 when whitespace/indentation changes. */
static uint32_t lnvl_green_canonical_len_(const LnvlGreenNode *g)
{
    uint32_t i;
    uint32_t sum = 0u;
    if (g == NULL) return 0u;
    if (g->kind == LNVL_CST_TOKEN) {
        if (lnvl_token_is_trivia(g->token_kind)) return 0u;
        if (g->token_kind == LNVL_TOK_EQ) return 3u; /* " = " */
        if (g->token_kind == LNVL_TOK_COMMA) return 2u; /* ", " */
        return g->text_len;
    }
    for (i = 0u; i < g->child_count; i++) {
        uint32_t part = lnvl_green_canonical_len_(g->children[i]);
        if (sum > 100000u - part) return 100000u;
        sum += part;
    }
    return sum;
}

static bool lnvl_is_long_comment_(const char *p, uint32_t len)
{
    uint32_t i = 3u;
    if (len < 6u || p[0] != '-' || p[1] != '-' || p[2] != '[') return false;
    while (i < len && p[i] == '=') i++;
    return i < len && p[i] == '[';
}

static void lnvl_fmt_emit_comment_(LnvlFmt_ *F, const LnvlGreenNode *tok)
{
    if (!F->at_line_start) {
        lnvl_fmt_space_if_needed_(F);
    } else {
        lnvl_fmt_indent_(F);
    }
    lnvl_fmt_bytes_(F, tok->token_text, (size_t)tok->text_len);
    /* Single-line comments MUST be followed by a newline so they don't comment out the next token. */
    if (!lnvl_is_long_comment_(tok->token_text, tok->text_len)) {
        lnvl_fmt_nl_(F);
    } else {
        F->after_long_comment = true;
    }
}

static void lnvl_fmt_emit_node_(LnvlFmt_ *F, const LnvlGreenNode *g);
static void lnvl_fmt_emit_table_(LnvlFmt_ *F, const LnvlGreenNode *g);
static void lnvl_fmt_emit_value_(LnvlFmt_ *F, const LnvlGreenNode *g);

static void lnvl_fmt_emit_type_name_(LnvlFmt_ *F, const LnvlGreenNode *g)
{
    uint32_t i;
    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_TOKEN) {
            if (c->token_kind == LNVL_TOK_COMMENT) {
                lnvl_fmt_emit_comment_(F, c);
            } else if (!lnvl_token_is_trivia(c->token_kind)) {
                lnvl_fmt_prepare_inline_tok_(F, true);
                lnvl_fmt_bytes_(F, c->token_text, (size_t)c->text_len);
            }
        }
    }
}

static void lnvl_fmt_emit_literal_(LnvlFmt_ *F, const LnvlGreenNode *g)
{
    uint32_t i;
    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_TOKEN) {
            if (c->token_kind == LNVL_TOK_COMMENT) {
                lnvl_fmt_emit_comment_(F, c);
            } else if (!lnvl_token_is_trivia(c->token_kind)) {
                lnvl_fmt_prepare_inline_tok_(F, true);
                lnvl_fmt_bytes_(F, c->token_text, (size_t)c->text_len);
            }
        }
    }
}

static void lnvl_fmt_emit_intrinsic_(LnvlFmt_ *F, const LnvlGreenNode *g)
{
    uint32_t i;
    bool in_parens = false;
    bool first_arg = true;

    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_TOKEN) {
            if (c->token_kind == LNVL_TOK_COMMENT) {
                lnvl_fmt_emit_comment_(F, c);
            } else if (c->token_kind == LNVL_TOK_INTRINSIC) {
                lnvl_fmt_prepare_inline_tok_(F, true);
                lnvl_fmt_bytes_(F, c->token_text, (size_t)c->text_len);
            } else if (c->token_kind == LNVL_TOK_LPAREN) {
                in_parens = true;
                lnvl_fmt_prepare_inline_tok_(F, false);
                lnvl_fmt_char_(F, '(');
            } else if (c->token_kind == LNVL_TOK_RPAREN) {
                in_parens = false;
                lnvl_fmt_prepare_inline_tok_(F, false);
                lnvl_fmt_char_(F, ')');
            } else if (c->token_kind == LNVL_TOK_COMMA) {
                lnvl_fmt_prepare_inline_tok_(F, false);
                lnvl_fmt_bytes_(F, ", ", 2u);
            }
        } else {
            if (F->at_line_start) {
                lnvl_fmt_indent_(F);
            } else if (!in_parens && first_arg) {
                lnvl_fmt_space_if_needed_(F);
            } else if (F->after_long_comment) {
                lnvl_fmt_space_if_needed_(F);
            }
            F->after_long_comment = false;
            first_arg = false;
            lnvl_fmt_emit_value_(F, c);
        }
    }
}

static void lnvl_fmt_emit_field_(LnvlFmt_ *F, const LnvlGreenNode *g)
{
    uint32_t i;
    bool after_eq = false;

    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_TOKEN) {
            if (c->token_kind == LNVL_TOK_COMMENT) {
                lnvl_fmt_emit_comment_(F, c);
            } else if (c->token_kind == LNVL_TOK_EQ) {
                if (F->at_line_start) {
                    lnvl_fmt_indent_(F);
                } else {
                    lnvl_fmt_space_if_needed_(F);
                }
                lnvl_fmt_bytes_(F, "= ", 2u);
                after_eq = true;
            } else if (!lnvl_token_is_trivia(c->token_kind)) {
                lnvl_fmt_prepare_inline_tok_(F, c->token_kind != LNVL_TOK_RBRACKET);
                lnvl_fmt_bytes_(F, c->token_text, (size_t)c->text_len);
            }
        } else if (!after_eq && c->kind == LNVL_CST_LITERAL) {
            lnvl_fmt_prepare_inline_tok_(F, true);
            lnvl_fmt_emit_literal_(F, c);
        } else {
            lnvl_fmt_prepare_inline_tok_(F, true);
            lnvl_fmt_emit_value_(F, c);
        }
    }
}

static void lnvl_fmt_emit_value_(LnvlFmt_ *F, const LnvlGreenNode *g)
{
    switch (g->kind) {
    case LNVL_CST_LITERAL:     lnvl_fmt_emit_literal_(F, g); break;
    case LNVL_CST_NODE:        lnvl_fmt_emit_node_(F, g); break;
    case LNVL_CST_VALUE_TABLE: lnvl_fmt_emit_table_(F, g); break;
    case LNVL_CST_INTRINSIC:   lnvl_fmt_emit_intrinsic_(F, g); break;
    default: break;
    }
}

/* Format a value table: inline `{ a, b }` when short and flat, multiline when complex/commented. */
static void lnvl_fmt_emit_table_(LnvlFmt_ *F, const LnvlGreenNode *g)
{
    uint32_t i;
    uint32_t item_count = 0u;
    bool complex = lnvl_green_has_comments_(g);
    uint32_t approx_len = 0u;

    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_FIELD || c->kind == LNVL_CST_NODE
            || c->kind == LNVL_CST_VALUE_TABLE || c->kind == LNVL_CST_INTRINSIC
            || c->kind == LNVL_CST_LITERAL) {
            item_count++;
            approx_len += lnvl_green_canonical_len_(c);
            if (lnvl_green_is_complex_table_item_(c)) complex = true;
        }
    }

    if (item_count == 0u && !complex) {
        lnvl_fmt_bytes_(F, "{}", 2u);
        return;
    }

    if (!complex && item_count <= 4u && approx_len <= 60u) {
        uint32_t emitted = 0u;
        lnvl_fmt_bytes_(F, "{ ", 2u);
        for (i = 0u; i < g->child_count; i++) {
            const LnvlGreenNode *c = g->children[i];
            if (c->kind == LNVL_CST_FIELD) {
                if (emitted > 0u) lnvl_fmt_bytes_(F, ", ", 2u);
                lnvl_fmt_emit_field_(F, c);
                emitted++;
            } else if (c->kind == LNVL_CST_LITERAL || c->kind == LNVL_CST_INTRINSIC
                       || c->kind == LNVL_CST_NODE || c->kind == LNVL_CST_VALUE_TABLE) {
                if (emitted > 0u) lnvl_fmt_bytes_(F, ", ", 2u);
                lnvl_fmt_emit_value_(F, c);
                emitted++;
            }
        }
        lnvl_fmt_bytes_(F, " }", 2u);
        return;
    }

    /* Multiline value table. */
    lnvl_fmt_char_(F, '{');
    lnvl_fmt_nl_(F);
    F->depth++;
    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_TOKEN && c->token_kind == LNVL_TOK_COMMENT) {
            lnvl_fmt_emit_comment_(F, c);
        } else if (c->kind == LNVL_CST_FIELD) {
            if (!F->at_line_start) lnvl_fmt_nl_(F);
            lnvl_fmt_indent_(F);
            lnvl_fmt_emit_field_(F, c);
            lnvl_fmt_char_(F, ',');
            lnvl_fmt_nl_(F);
        } else if (c->kind == LNVL_CST_LITERAL || c->kind == LNVL_CST_INTRINSIC
                   || c->kind == LNVL_CST_NODE || c->kind == LNVL_CST_VALUE_TABLE) {
            if (!F->at_line_start) lnvl_fmt_nl_(F);
            lnvl_fmt_indent_(F);
            lnvl_fmt_emit_value_(F, c);
            lnvl_fmt_char_(F, ',');
            lnvl_fmt_nl_(F);
        }
    }
    F->depth--;
    if (!F->at_line_start) lnvl_fmt_nl_(F);
    lnvl_fmt_indent_(F);
    lnvl_fmt_char_(F, '}');
}

/* Format a layout node `{ Type; field = value; { Child; }; }`. */
static void lnvl_fmt_emit_node_(LnvlFmt_ *F, const LnvlGreenNode *g)
{
    uint32_t i;
    uint32_t elem_count = 0u;
    bool has_comments = lnvl_green_has_comments_(g);
    const LnvlGreenNode *type_node = NULL;

    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_TYPE_NAME) type_node = c;
        else if (c->kind == LNVL_CST_FIELD || c->kind == LNVL_CST_NODE) elem_count++;
    }

    if (elem_count == 0u && !has_comments && type_node != NULL) {
        lnvl_fmt_bytes_(F, "{ ", 2u);
        lnvl_fmt_emit_type_name_(F, type_node);
        lnvl_fmt_bytes_(F, " }", 2u);
        return;
    }

    lnvl_fmt_bytes_(F, "{ ", 2u);
    if (type_node != NULL) {
        lnvl_fmt_emit_type_name_(F, type_node);
        if (elem_count > 0u) lnvl_fmt_char_(F, F->sep_char);
    }
    lnvl_fmt_nl_(F);

    F->depth++;
    for (i = 0u; i < g->child_count; i++) {
        const LnvlGreenNode *c = g->children[i];
        if (c->kind == LNVL_CST_TOKEN) {
            if (c->token_kind == LNVL_TOK_COMMENT) {
                lnvl_fmt_emit_comment_(F, c);
            }
        } else if (c->kind == LNVL_CST_FIELD) {
            if (!F->at_line_start) lnvl_fmt_nl_(F);
            lnvl_fmt_indent_(F);
            lnvl_fmt_emit_field_(F, c);
            lnvl_fmt_char_(F, F->sep_char);
            lnvl_fmt_nl_(F);
        } else if (c->kind == LNVL_CST_NODE) {
            if (!F->at_line_start) lnvl_fmt_nl_(F);
            lnvl_fmt_indent_(F);
            lnvl_fmt_emit_node_(F, c);
            lnvl_fmt_char_(F, F->sep_char);
            lnvl_fmt_nl_(F);
        }
    }
    F->depth--;
    if (!F->at_line_start) lnvl_fmt_nl_(F);
    lnvl_fmt_indent_(F);
    lnvl_fmt_char_(F, '}');
}

/* Infer local indent width (2 vs 4) and separator preference (';' vs ',') from existing CST tokens. */
static void lnvl_fmt_infer_local_style_(const LnvlCst *cst, uint32_t *io_indent, char *io_sep)
{
    uint32_t semi_cnt = 0u;
    uint32_t comma_cnt = 0u;
    uint32_t min_indent = UINT32_MAX;
    uint32_t i;

    for (i = 0u; i < cst->token_count; i++) {
        const LnvlToken *t = &cst->tokens[i];
        if (t->kind == LNVL_TOK_SEMI) semi_cnt++;
        else if (t->kind == LNVL_TOK_COMMA) comma_cnt++;
        else if (t->kind == LNVL_TOK_NEWLINE && i + 1u < cst->token_count
                 && cst->tokens[i + 1u].kind == LNVL_TOK_WS) {
            uint32_t wlen = cst->tokens[i + 1u].length;
            if (wlen >= 2u && wlen <= 8u && wlen < min_indent) {
                min_indent = wlen;
            }
        }
    }

    if (min_indent == 2u || min_indent == 4u) {
        *io_indent = min_indent;
    }
    if (comma_cnt > semi_cnt && semi_cnt == 0u) {
        *io_sep = ',';
    } else if (semi_cnt > 0u) {
        *io_sep = ';';
    }
}

LnvResult lnvl_format_cst(const LnvlCst *cst, const LnvlFormatOptions *opts,
                          const LnvAllocator *alloc, char **out_buf, size_t *out_len)
{
    LnvlFormatOptions o;
    LnvlFmt_ F;
    const LnvlGreenNode *doc;
    uint32_t i;
    bool had_return = false;
    bool had_trailing_semi = false;

    if (out_buf != NULL) *out_buf = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (cst == NULL || cst->root == NULL || alloc == NULL || out_buf == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Never mangle documents that contain syntax errors or were parsed with LNVL_PARSE_FAST. */
    if (cst->has_errors || (cst->flags & LNVL_PARSE_FAST) != 0u) {
        return lnvl_cst_print(cst, alloc, out_buf, out_len);
    }

    o = opts != NULL ? *opts : lnvl_format_options_default();
    if (o.indent_width == 0u || o.indent_width > 16u) o.indent_width = 4u;

    memset(&F, 0, sizeof(F));
    F.alloc = alloc;
    F.indent_width = o.indent_width;
    F.sep_char = o.prefer_semicolon ? ';' : ',';
    F.at_line_start = true;

    if (o.preserve_local_style) {
        lnvl_fmt_infer_local_style_(cst, &F.indent_width, &F.sep_char);
    }

    doc = cst->root;
    {
        bool seen_line1_content = false;
        for (i = 0u; i < doc->child_count && !F.oom; i++) {
            const LnvlGreenNode *c = doc->children[i];
            if (c->kind == LNVL_CST_TOKEN) {
                if (c->token_kind == LNVL_TOK_BOM) {
                    lnvl_fmt_bytes_(&F, c->token_text, (size_t)c->text_len);
                    F.at_line_start = true;
                } else if (c->token_kind == LNVL_TOK_VERSION_PRAGMA) {
                    lnvl_fmt_bytes_(&F, c->token_text, (size_t)c->text_len);
                    lnvl_fmt_nl_(&F);
                    seen_line1_content = true;
                } else if (c->token_kind == LNVL_TOK_COMMENT) {
                    /* Keep a normal `--!` comment off line 1 so re-parsing never mistakes it for a version pragma. */
                    if (!seen_line1_content && c->text_len >= 3u
                        && c->token_text[0] == '-' && c->token_text[1] == '-' && c->token_text[2] == '!') {
                        lnvl_fmt_nl_(&F);
                    }
                    lnvl_fmt_emit_comment_(&F, c);
                    seen_line1_content = true;
                } else if (c->token_kind == LNVL_TOK_KW_RETURN) {
                    had_return = true;
                    seen_line1_content = true;
                } else if (c->token_kind == LNVL_TOK_SEMI) {
                    lnvl_fmt_char_(&F, ';');
                    had_trailing_semi = false;
                    seen_line1_content = true;
                }
            } else if (c->kind == LNVL_CST_NODE) {
                if (had_return) {
                    if (!F.at_line_start) lnvl_fmt_nl_(&F);
                    lnvl_fmt_bytes_(&F, "return ", 7u);
                    had_return = false;
                }
                lnvl_fmt_emit_node_(&F, c);
                seen_line1_content = true;
            }
        }
    }

    if (had_trailing_semi) {
        lnvl_fmt_char_(&F, ';');
    }
    if (!F.at_line_start) {
        lnvl_fmt_nl_(&F);
    }

    if (F.oom) {
        if (F.buf != NULL) lnv_free(alloc, F.buf, F.cap, 1u);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    /* Compact to exact F.len + 1 so caller can free cleanly with out_len + 1. */
    {
        char *exact = (char *)lnv_alloc(alloc, F.len + 1u, 1u);
        if (exact == NULL) {
            if (F.buf != NULL) lnv_free(alloc, F.buf, F.cap, 1u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (F.len > 0u) memcpy(exact, F.buf, F.len);
        exact[F.len] = '\0';
        if (F.buf != NULL) lnv_free(alloc, F.buf, F.cap, 1u);
        *out_buf = exact;
        if (out_len != NULL) *out_len = F.len;
    }
    return LNV_OK;
}
