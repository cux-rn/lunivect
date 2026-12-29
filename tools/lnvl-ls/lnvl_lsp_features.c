/*
 * lnvl-ls - LSP 3.17 IDE feature handlers (T4-LSP-01 PR 2/2):
 *   - textDocument/completion (widgets, props, attached props, events, enums, theme tokens, shadows, filters,
 *     local Component names & params, binding functions)
 *   - textDocument/hover (widget/prop/event/intrinsic/token/binding-fn markdown docs)
 *   - textDocument/definition (Component, uses file URI, Theme token, id)
 *   - textDocument/prepareRename & textDocument/rename (Component & id with identifier validation)
 *   - textDocument/semanticTokens/full (CST-driven, multiline-safe, encoding-aware)
 *   - textDocument/documentColor & textDocument/colorPresentation
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_lsp_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Common Schema & Token Utilities ======================================================== */

typedef struct BindFnDoc_ {
    const char *name;
    const char *sig;
    const char *doc;
} BindFnDoc_;

static const BindFnDoc_ k_bind_fns_[] = {
    { "if",    "if(cond, then_val, else_val)", "Conditional expression (short-circuiting)." },
    { "fmt",   "fmt(template, args...)",       "Locale-independent string formatting with `{0}` placeholders." },
    { "len",   "len(value)",                   "UTF-8 byte/item length of a string or collection." },
    { "upper", "upper(str)",                   "ASCII uppercase conversion." },
    { "lower", "lower(str)",                   "ASCII lowercase conversion." },
    { "trim",  "trim(str)",                    "Trim leading and trailing ASCII whitespace." },
    { "clamp", "clamp(x, min, max)",           "Clamp numeric value `x` into `[min, max]`." },
    { "min",   "min(a, b)",                    "Return the smaller of two numeric values." },
    { "max",   "max(a, b)",                    "Return the larger of two numeric values." },
    { "round", "round(x)",                     "Round to nearest integer." },
    { "floor", "floor(x)",                     "Floor to largest integer <= `x`." },
    { "ceil",  "ceil(x)",                      "Ceiling to smallest integer >= `x`." },
    { "time",  "time(seconds)",                "Format duration in seconds as `MM:SS` / `H:MM:SS`." },
    { "bytes", "bytes(count)",                 "Format byte size using human-readable units (B/KiB/MiB/GiB)." }
};

typedef struct IntrinsicDoc_ {
    const char *name;
    const char *sig;
    const char *doc;
} IntrinsicDoc_;

static const IntrinsicDoc_ k_intrinsics_[] = {
    { "bind",  "bind(expr [, mode [, fallback]])", "Data binding expression compiled to bounded VM bytecode." },
    { "res",   "res(\"res://path\")",             "Typed resource URI reference (`res://...`)." },
    { "theme", "theme(\"token.name\")",           "Reference a theme token resolved at theme application time." },
    { "tr",    "tr(\"key\" [, args...])",         "Localized string lookup with optional arguments." },
    { "cmd",   "cmd(\"command.name\")",           "Bind an event or button to a named `LnvCommand`." },
    { "param", "param(\"name\")",                 "Reference a parameter declared on an enclosing `Component`." },
    { "style", "style({ ... })",                  "Inline style / state override block for a node." }
};

static const char *const k_structural_types_[] = {
    "Library", "Component", "StyleSheet", "Theme", "Repeat", "Slot"
};

static const char *const k_common_fields_[] = {
    "id", "class", "when", "dataContext", "style", "machine", "uses", "model"
};

static bool is_ident_char_(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
        || (c >= '0' && c <= '9') || c == '_';
}

static bool is_valid_ident_(const char *s, size_t len)
{
    size_t i;
    static const char *const k_lua_kw[] = {
        "and", "break", "do", "else", "elseif", "end", "false", "for",
        "function", "goto", "if", "in", "local", "nil", "not", "or",
        "repeat", "return", "then", "true", "until", "while"
    };
    if (len == 0u || len > 128u) return false;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z') || s[0] == '_')) {
        return false;
    }
    for (i = 1u; i < len; i++) {
        if (!is_ident_char_((unsigned char)s[i])) return false;
    }
    for (i = 0u; i < sizeof(k_lua_kw) / sizeof(k_lua_kw[0]); i++) {
        if (strlen(k_lua_kw[i]) == len && memcmp(s, k_lua_kw[i], len) == 0) {
            return false;
        }
    }
    return true;
}

static bool ascii_starts_with_ci_(const char *s, const char *prefix, size_t plen)
{
    size_t i;
    if (plen == 0u) return true;
    for (i = 0u; i < plen; i++) {
        unsigned char a = (unsigned char)s[i];
        unsigned char b = (unsigned char)prefix[i];
        if (a == '\0') return false;
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static const LnvlSchemaWidget *find_schema_widget_(const LnvlSchemaTable *sc, const char *name, size_t len)
{
    uint32_t i;
    if (sc == NULL || name == NULL || len == 0u) return NULL;
    for (i = 0u; i < sc->widget_count; i++) {
        if (strlen(sc->widgets[i].name) == len && memcmp(sc->widgets[i].name, name, len) == 0) {
            return &sc->widgets[i];
        }
    }
    return NULL;
}

/* What the widget has itself or from its base classes. */
static const LnvlSchemaProp *find_schema_prop_in_chain_(const LnvlSchemaTable *sc, const LnvlSchemaWidget *w, const char *name, size_t len)
{
    int32_t cur = (int32_t)(w - sc->widgets);
    uint32_t guard = 0u, i;
    while (cur >= 0 && (uint32_t)cur < sc->widget_count && guard++ < 32u) {
        const LnvlSchemaWidget *cw = &sc->widgets[cur];
        for (i = 0u; i < cw->own_prop_count; i++) {
            const LnvlSchemaProp *p = &sc->props[cw->own_prop_start + i];
            if (strlen(p->name) == len && memcmp(p->name, name, len) == 0) {
                return p;
            }
        }
        cur = cw->base_idx;
    }
    return NULL;
}

/* One of the application that every widget can have, for those below it (RFC-0043 §9.5). */
static const LnvlSchemaProp *find_schema_prop_for_all_(const LnvlSchemaTable *sc, const char *name, size_t len)
{
    const LnvlSchemaProp *p = lnvl_schema_find_prop_any(sc, name, len);
    return p != NULL && lnvl_schema_prop_is_for_all(sc, p) ? p : NULL;
}

static const LnvlSchemaProp *find_schema_prop_for_widget_(const LnvlSchemaTable *sc,
                                                          const LnvlSchemaWidget *w,
                                                          const char *name, size_t len)
{
    uint32_t i;
    if (sc == NULL || name == NULL || len == 0u) return NULL;
    if (w != NULL) {
        const LnvlSchemaProp *p = find_schema_prop_in_chain_(sc, w, name, len);
        if (p == NULL) p = find_schema_prop_for_all_(sc, name, len);
        if (p != NULL) return p;
    }
    /* Attached properties (e.g. Grid.row) or fallback global prop lookup. */
    for (i = 0u; i < sc->prop_count; i++) {
        const LnvlSchemaProp *p = &sc->props[i];
        if ((p->flags & LNVL_PROP_FLAG_ATTACHED) != 0u
            && strlen(p->name) == len && memcmp(p->name, name, len) == 0) {
            return p;
        }
    }
    if (w == NULL) {
        for (i = 0u; i < sc->prop_count; i++) {
            const LnvlSchemaProp *p = &sc->props[i];
            if (strlen(p->name) == len && memcmp(p->name, name, len) == 0) {
                return p;
            }
        }
    }
    return NULL;
}

static const LnvlSchemaEvent *find_schema_event_for_widget_(const LnvlSchemaTable *sc,
                                                            const LnvlSchemaWidget *w,
                                                            const char *name, size_t len)
{
    uint32_t i;
    if (sc == NULL || name == NULL || len == 0u) return NULL;
    if (w != NULL) {
        int32_t cur = (int32_t)(w - sc->widgets);
        uint32_t guard = 0u;
        while (cur >= 0 && (uint32_t)cur < sc->widget_count && guard++ < 32u) {
            const LnvlSchemaWidget *cw = &sc->widgets[cur];
            for (i = 0u; i < cw->own_event_count; i++) {
                const LnvlSchemaEvent *e = &sc->events[cw->own_event_start + i];
                if (strlen(e->name) == len && memcmp(e->name, name, len) == 0) {
                    return e;
                }
            }
            cur = cw->base_idx;
        }
    }
    for (i = 0u; i < sc->event_count; i++) {
        const LnvlSchemaEvent *e = &sc->events[i];
        if (strlen(e->name) == len && memcmp(e->name, name, len) == 0) {
            return e;
        }
    }
    return NULL;
}

static const LnvlSchemaToken *find_schema_token_(const LnvlSchemaTable *sc, const char *name, size_t len)
{
    uint32_t i;
    if (sc == NULL || name == NULL || len == 0u) return NULL;
    for (i = 0u; i < sc->token_count; i++) {
        if (strlen(sc->tokens[i].name) == len && memcmp(sc->tokens[i].name, name, len) == 0) {
            return &sc->tokens[i];
        }
    }
    return NULL;
}

/* Strip simple short quotes "..." or '...' from a string token slice, returning inner slice & offset. */
static bool strip_simple_quotes_(LnvlStr raw, uint32_t raw_off,
                                 const char **out_inner, uint32_t *out_len, uint32_t *out_off)
{
    if (raw.len >= 2u && ((raw.data[0] == '"' && raw.data[raw.len - 1u] == '"')
                          || (raw.data[0] == '\'' && raw.data[raw.len - 1u] == '\''))) {
        *out_inner = raw.data + 1;
        *out_len = raw.len - 2u;
        *out_off = raw_off + 1u;
        return true;
    }
    return false;
}

/* ==== Local Symbol Collector (Components, Params, Theme Tokens, IDs) ========================= */

typedef struct LocalSym_ {
    const char *name;
    uint32_t    name_len;
    uint32_t    name_off; /* byte offset of inner name text */
    uint32_t    node_idx; /* red index of owning node */
} LocalSym_;

typedef struct LocalSymList_ {
    const LnvAllocator *alloc;
    LocalSym_          *items;
    uint32_t            count;
    uint32_t            cap;
} LocalSymList_;

static void local_sym_list_destroy_(LocalSymList_ *l)
{
    if (l->items != NULL) {
        lnv_free(l->alloc, l->items, (size_t)l->cap * sizeof(LocalSym_), LNV_ALIGNOF(LocalSym_));
    }
    memset(l, 0, sizeof(*l));
}

static void local_sym_push_(LocalSymList_ *l, const char *name, uint32_t len, uint32_t off, uint32_t node_idx)
{
    if (l->count >= 4096u) return;
    if (l->count >= l->cap) {
        uint32_t ncap = l->cap == 0u ? 16u : l->cap * 2u;
        LocalSym_ *ni = (LocalSym_ *)lnv_realloc(l->alloc, l->items,
                                                 (size_t)l->cap * sizeof(LocalSym_),
                                                 (size_t)ncap * sizeof(LocalSym_),
                                                 LNV_ALIGNOF(LocalSym_));
        if (ni == NULL) return;
        l->items = ni;
        l->cap = ncap;
    }
    l->items[l->count].name = name;
    l->items[l->count].name_len = len;
    l->items[l->count].name_off = off;
    l->items[l->count].node_idx = node_idx;
    l->count++;
}

static void collect_local_syms_rec_(LnvlNodeView n, uint32_t depth,
                                    LocalSymList_ *comps, LocalSymList_ *ids, LocalSymList_ *tokens)
{
    LnvlStr tname;
    uint32_t i, fc, cc;
    if (lnvl_node_is_null(n) || depth > LNVL_MAX_NESTING_DEPTH) return;

    tname = lnvl_node_type_name(n);
    fc = lnvl_node_field_count(n);
    for (i = 0u; i < fc; i++) {
        LnvlFieldView fv = lnvl_node_field(n, i);
        bool brk = false;
        LnvlStr k = lnvl_field_key(fv, &brk);
        LnvlValueView vv = lnvl_field_value(fv);
        if (!brk && tname.len == 9u && memcmp(tname.data, "Component", 9u) == 0
            && k.len == 4u && memcmp(k.data, "name", 4u) == 0
            && lnvl_value_kind(vv) == LNVL_VAL_STRING && comps != NULL) {
            const char *in = NULL;
            uint32_t ilen = 0u, ioff = 0u;
            LnvlRange vr = lnvl_value_range(vv);
            if (strip_simple_quotes_(lnvl_value_text(vv), vr.offset, &in, &ilen, &ioff) && ilen > 0u) {
                local_sym_push_(comps, in, ilen, ioff, n.index);
            }
        } else if (!brk && k.len == 2u && memcmp(k.data, "id", 2u) == 0
                   && lnvl_value_kind(vv) == LNVL_VAL_STRING && ids != NULL) {
            const char *in = NULL;
            uint32_t ilen = 0u, ioff = 0u;
            LnvlRange vr = lnvl_value_range(vv);
            if (strip_simple_quotes_(lnvl_value_text(vv), vr.offset, &in, &ilen, &ioff) && ilen > 0u) {
                local_sym_push_(ids, in, ilen, ioff, n.index);
            }
        } else if (!brk && tname.len == 5u && memcmp(tname.data, "Theme", 5u) == 0
                   && k.len == 6u && memcmp(k.data, "tokens", 6u) == 0
                   && lnvl_value_kind(vv) == LNVL_VAL_TABLE && tokens != NULL) {
            LnvlTableView tv = lnvl_value_as_table(vv);
            uint32_t ti, tc = lnvl_table_item_count(tv);
            for (ti = 0u; ti < tc; ti++) {
                if (lnvl_table_item_is_field(tv, ti)) {
                    LnvlFieldView tf = lnvl_table_item_as_field(tv, ti);
                    bool tbrk = false;
                    LnvlStr tk = lnvl_field_key(tf, &tbrk);
                    LnvlRange tr = lnvl_field_range(tf);
                    if (tbrk) {
                        const char *in = NULL;
                        uint32_t ilen = 0u, ioff = 0u;
                        /* Approximate inner key offset inside ["..."] */
                        uint32_t qoff = tr.offset + 1u;
                        if (strip_simple_quotes_(tk, qoff, &in, &ilen, &ioff) && ilen > 0u) {
                            local_sym_push_(tokens, in, ilen, ioff, tf.index);
                        }
                    } else if (tk.len > 0u) {
                        local_sym_push_(tokens, tk.data, tk.len, tr.offset, tf.index);
                    }
                }
            }
        }
    }

    cc = lnvl_node_child_count(n);
    for (i = 0u; i < cc; i++) {
        collect_local_syms_rec_(lnvl_node_child(n, i), depth + 1u, comps, ids, tokens);
    }
}

/* ==== Red-Tree Cursor Lookup ================================================================= */

static LnvlRedNode find_deepest_red_at_(LnvlRedNode cur, uint32_t off, uint32_t depth)
{
    uint32_t i, cc;
    if (lnvl_red_is_null(cur) || depth > LNVL_MAX_NESTING_DEPTH + 16u) return cur;
    cc = lnvl_red_child_count(cur);
    for (i = 0u; i < cc; i++) {
        LnvlRedNode ch = lnvl_red_child(cur, i);
        LnvlRange r = lnvl_red_range(ch);
        if (off >= r.offset && off < r.offset + r.length) {
            return find_deepest_red_at_(ch, off, depth + 1u);
        }
    }
    return cur;
}

static LnvlRedNode find_ancestor_kind_(LnvlRedNode r, LnvlCstKind kind)
{
    uint32_t guard = 0u;
    while (!lnvl_red_is_null(r) && guard++ < LNVL_MAX_NESTING_DEPTH + 16u) {
        if (r.green != NULL && r.green->kind == kind) return r;
        r = lnvl_red_parent(r);
    }
    {
        LnvlRedNode nil = { NULL, NULL, 0u, UINT32_MAX, UINT32_MAX };
        return nil;
    }
}

/* ==== 1. Semantic Tokens (`textDocument/semanticTokens/full`) ================================ */

/* Must stay in sync with initialize.capabilities.semanticTokensProvider.legend.tokenTypes */
#define LNVL_STOK_CLASS      0u
#define LNVL_STOK_PROPERTY   1u
#define LNVL_STOK_FUNCTION   2u
#define LNVL_STOK_STRING     3u
#define LNVL_STOK_NUMBER     4u
#define LNVL_STOK_KEYWORD    5u
#define LNVL_STOK_COMMENT    6u
#define LNVL_STOK_OPERATOR   7u
#define LNVL_STOK_ENUM_MEM   8u

typedef struct SemTokCtx_ {
    const LnvlLspServer *srv;
    const LnvlLspDoc_   *doc;
    LnvStrBuf           *buf;
    uint32_t             prev_line;
    uint32_t             prev_col;
    uint32_t             emitted;
    uint32_t             cursor_off;
    LnvlLspPos           cursor_pos;
    bool                 cursor_valid;
    uint64_t             utf16_bytes_scanned;
    LnvResult            err;
} SemTokCtx_;

static void semtok_emit_span_(SemTokCtx_ *ctx, uint32_t off, uint32_t len, uint32_t tok_type, uint32_t mods)
{
    uint32_t cur = off;
    uint32_t end = (len <= ctx->doc->text_len && off <= ctx->doc->text_len - len)
                 ? (off + len) : (uint32_t)ctx->doc->text_len;

    while (cur < end && ctx->err == LNV_OK) {
        uint32_t seg_end = cur;
        LnvlLspPos sp, ep;
        uint32_t delta_line, delta_col, enc_len;

        /* Split multi-line tokens (comments / long strings) per LSP spec. */
        while (seg_end < end && ctx->doc->text[seg_end] != '\n' && ctx->doc->text[seg_end] != '\r') {
            seg_end++;
        }
        if (seg_end > cur) {
            sp = lnvl_line_index_advance_pos(&ctx->doc->line_index, ctx->doc->text, ctx->doc->text_len,
                                             ctx->srv->pos_encoding, &ctx->cursor_off, &ctx->cursor_pos,
                                             &ctx->cursor_valid, cur, &ctx->utf16_bytes_scanned);
            ep = lnvl_line_index_advance_pos(&ctx->doc->line_index, ctx->doc->text, ctx->doc->text_len,
                                             ctx->srv->pos_encoding, &ctx->cursor_off, &ctx->cursor_pos,
                                             &ctx->cursor_valid, seg_end, &ctx->utf16_bytes_scanned);
            enc_len = ep.character > sp.character ? (ep.character - sp.character) : 0u;
            if (enc_len > 0u && (ctx->emitted == 0u || sp.line > ctx->prev_line
                                 || (sp.line == ctx->prev_line && sp.character >= ctx->prev_col))) {
                delta_line = (ctx->emitted == 0u) ? sp.line : (sp.line - ctx->prev_line);
                delta_col = (ctx->emitted == 0u || delta_line > 0u) ? sp.character : (sp.character - ctx->prev_col);
                if (ctx->emitted > 0u) {
                    ctx->err = lnv_strbuf_append_char(ctx->buf, ',');
                }
                if (ctx->err == LNV_OK) {
                    ctx->err = lnv_strbuf_appendf(ctx->buf, "%u,%u,%u,%u,%u",
                                                  (unsigned)delta_line, (unsigned)delta_col,
                                                  (unsigned)enc_len, (unsigned)tok_type, (unsigned)mods);
                }
                ctx->prev_line = sp.line;
                ctx->prev_col = sp.character;
                ctx->emitted++;
            }
        }
        cur = seg_end;
        while (cur < end && (ctx->doc->text[cur] == '\r' || ctx->doc->text[cur] == '\n')) {
            cur++;
        }
    }
}

static void semtok_walk_(SemTokCtx_ *ctx, const LnvlGreenNode *g, uint32_t off,
                         LnvlCstKind parent_kind, bool is_field_key_zone, uint32_t depth)
{
    uint32_t i, cur_off;
    bool seen_eq = false;
    if (g == NULL || ctx->err != LNV_OK || depth > LNVL_MAX_NESTING_DEPTH + 16u) return;

    if (g->kind == LNVL_CST_TOKEN) {
        switch (g->token_kind) {
            case LNVL_TOK_COMMENT:
                semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_COMMENT, 0u);
                break;
            case LNVL_TOK_VERSION_PRAGMA:
            case LNVL_TOK_KW_RETURN:
            case LNVL_TOK_KW_TRUE:
            case LNVL_TOK_KW_FALSE:
            case LNVL_TOK_KW_NIL:
            case LNVL_TOK_KW_RESERVED:
                semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_KEYWORD, 0u);
                break;
            case LNVL_TOK_INTRINSIC:
                semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_FUNCTION, 0u);
                break;
            case LNVL_TOK_STRING:
                semtok_emit_span_(ctx, off, g->text_len,
                                  is_field_key_zone ? LNVL_STOK_PROPERTY : LNVL_STOK_STRING, 0u);
                break;
            case LNVL_TOK_NUMBER:
                semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_NUMBER, 0u);
                break;
            case LNVL_TOK_EQ:
            case LNVL_TOK_MINUS:
                semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_OPERATOR, 0u);
                break;
            case LNVL_TOK_IDENT:
                if (parent_kind == LNVL_CST_TYPE_NAME) {
                    semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_CLASS, 0u);
                } else if (is_field_key_zone) {
                    semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_PROPERTY, 0u);
                } else {
                    semtok_emit_span_(ctx, off, g->text_len, LNVL_STOK_ENUM_MEM, 0u);
                }
                break;
            default:
                break;
        }
        return;
    }

    cur_off = off;
    for (i = 0u; i < g->child_count && ctx->err == LNV_OK; i++) {
        const LnvlGreenNode *ch = g->children[i];
        bool child_key_zone = false;
        if (g->kind == LNVL_CST_FIELD) {
            if (ch->kind == LNVL_CST_TOKEN && ch->token_kind == LNVL_TOK_EQ) {
                seen_eq = true;
            } else if (!seen_eq) {
                child_key_zone = true;
            }
        }
        semtok_walk_(ctx, ch, cur_off, g->kind, child_key_zone, depth + 1u);
        cur_off += ch->text_len;
    }
}

LnvResult lnvl_lsp_handle_semantic_tokens_(LnvlLspServer *srv, const LnvJsonValue *id,
                                           const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspDoc_ *doc;
    LnvStrBuf b;
    SemTokCtx_ ctx;
    LnvResult r;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "missing textDocument.uri");
    }
    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "{\"data\":[]}", 11u);
    }

    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_cstr(&b, "{\"data\":[");
    if (r == LNV_OK) {
        memset(&ctx, 0, sizeof(ctx));
        ctx.srv = srv;
        ctx.doc = doc;
        ctx.buf = &b;
        ctx.err = LNV_OK;
        semtok_walk_(&ctx, lnvl_cst_green_root(doc->cst), 0u, LNVL_CST_DOCUMENT, false, 0u);
        lnvl_lsp_pos_add_scan_bytes_(ctx.utf16_bytes_scanned);
        r = ctx.err;
    }
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "]}");
    if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

/* ==== 2. Document Color & Color Presentation ================================================= */

static int hex_val_(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

typedef struct ColorWalkCtx_ {
    const LnvlLspServer *srv;
    const LnvlLspDoc_   *doc;
    LnvStrBuf           *buf;
    uint32_t             emitted;
    LnvResult            err;
} ColorWalkCtx_;

static void color_walk_(ColorWalkCtx_ *ctx, const LnvlGreenNode *g, uint32_t off, uint32_t depth)
{
    uint32_t i, cur_off;
    if (g == NULL || ctx->err != LNV_OK || depth > LNVL_MAX_NESTING_DEPTH + 16u || ctx->emitted >= 512u) {
        return;
    }
    if (g->kind == LNVL_CST_TOKEN && g->token_kind == LNVL_TOK_STRING && g->token_text != NULL) {
        const char *in = NULL;
        uint32_t ilen = 0u, ioff = 0u;
        uint8_t rgba[4];
        LnvlStr raw = { g->token_text, g->text_len };
        if (strip_simple_quotes_(raw, off, &in, &ilen, &ioff) && lnvl_sema_color(in, ilen, rgba)) {
            LnvlLspPos sp = lnvl_line_index_offset_to_pos(&ctx->doc->line_index, ctx->doc->text,
                                                          ctx->doc->text_len, ctx->srv->pos_encoding, ioff);
            LnvlLspPos ep = lnvl_line_index_offset_to_pos(&ctx->doc->line_index, ctx->doc->text,
                                                          ctx->doc->text_len, ctx->srv->pos_encoding, ioff + ilen);
            if (ctx->emitted > 0u) ctx->err = lnv_strbuf_append_char(ctx->buf, ',');
            if (ctx->err == LNV_OK) ctx->err = lnv_strbuf_append_cstr(ctx->buf, "{\"range\":");
            if (ctx->err == LNV_OK) ctx->err = lnvl_lsp_append_range_json_(ctx->buf, sp, ep);
            if (ctx->err == LNV_OK) {
                ctx->err = lnv_strbuf_appendf(ctx->buf,
                    ",\"color\":{\"red\":%.6g,\"green\":%.6g,\"blue\":%.6g,\"alpha\":%.6g}}",
                    (double)rgba[0] / 255.0, (double)rgba[1] / 255.0, (double)rgba[2] / 255.0, (double)rgba[3] / 255.0);
            }
            ctx->emitted++;
        }
        return;
    }
    cur_off = off;
    for (i = 0u; i < g->child_count && ctx->err == LNV_OK; i++) {
        color_walk_(ctx, g->children[i], cur_off, depth + 1u);
        cur_off += g->children[i]->text_len;
    }
}

LnvResult lnvl_lsp_handle_document_color_(LnvlLspServer *srv, const LnvJsonValue *id,
                                          const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspDoc_ *doc;
    LnvStrBuf b;
    ColorWalkCtx_ ctx;
    LnvResult r;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "missing textDocument.uri");
    }
    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "[]", 2u);
    }

    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_char(&b, '[');
    if (r == LNV_OK) {
        memset(&ctx, 0, sizeof(ctx));
        ctx.srv = srv;
        ctx.doc = doc;
        ctx.buf = &b;
        ctx.err = LNV_OK;
        color_walk_(&ctx, lnvl_cst_green_root(doc->cst), 0u, 0u);
        r = ctx.err;
    }
    if (r == LNV_OK) r = lnv_strbuf_append_char(&b, ']');
    if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

static unsigned clamp_u8_(double x)
{
    double v = floor(x * 255.0 + 0.5);
    if (v < 0.0) v = 0.0;
    if (v > 255.0) v = 255.0;
    return (unsigned)v;
}

/* One entry of the answer to textDocument/colorPresentation. What the file has there may hold tabs. */
static LnvResult append_color_text_(LnvStrBuf *b, bool first, const char *text, uint32_t len, const LnvlLspRange *rng)
{
    LnvResult r = lnv_strbuf_append_cstr(b, first ? "{\"label\":" : ",{\"label\":");
    if (r == LNV_OK) r = lnvl_lsp_append_text_json_(b, text, len);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(b, ",\"textEdit\":{\"range\":");
    if (r == LNV_OK) r = lnvl_lsp_append_range_json_(b, rng->start, rng->end);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(b, ",\"newText\":");
    if (r == LNV_OK) r = lnvl_lsp_append_text_json_(b, text, len);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(b, "}}");
    return r;
}

/* The color that is written at `rng` now if it is not a "#...", else NULL. */
static const char *css_color_at_(LnvlLspServer *srv, const LnvJsonValue *params, const LnvlLspRange *rng, uint32_t *out_len,
                                 uint8_t out_rgba[4])
{
    const char *uri = NULL;
    uint32_t uri_len = 0u, a, b;
    const LnvlLspDoc_ *doc;
    if (!lnvl_lsp_get_text_(lnv_json_find(lnv_json_find(params, "textDocument"), "uri"), &uri, &uri_len)) return NULL;
    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->text == NULL) return NULL;
    a = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, rng->start);
    b = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, rng->end);
    if (a >= b || b > doc->text_len || b - a > 128u || doc->text[a] == '#' || !lnvl_sema_color(doc->text + a, b - a, out_rgba)) {
        return NULL;
    }
    *out_len = b - a;
    return doc->text + a;
}

LnvResult lnvl_lsp_handle_color_presentation_(LnvlLspServer *srv, const LnvJsonValue *id,
                                              const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *col = lnv_json_find(params, "color");
    const LnvJsonValue *rng_val = lnv_json_find(params, "range");
    double cr = 0.0, cg = 0.0, cb = 0.0, ca = 1.0;
    LnvlLspRange rng;
    unsigned ur, ug, ub, ua;
    char hex6[16], hex8[16];
    const char *css;
    uint32_t css_len = 0u;
    uint8_t now[4] = {0u, 0u, 0u, 0u};
    LnvStrBuf b;
    LnvResult r;

    if (lnv_json_get_f64(lnv_json_find(col, "red"), &cr) != LNV_OK
        || lnv_json_get_f64(lnv_json_find(col, "green"), &cg) != LNV_OK
        || lnv_json_get_f64(lnv_json_find(col, "blue"), &cb) != LNV_OK
        || lnv_json_get_f64(lnv_json_find(col, "alpha"), &ca) != LNV_OK
        || !lnvl_lsp_parse_range_(rng_val, &rng)) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "invalid colorPresentation params");
    }

    ur = clamp_u8_(cr);
    ug = clamp_u8_(cg);
    ub = clamp_u8_(cb);
    ua = clamp_u8_(ca);
    (void)snprintf(hex6, sizeof(hex6), "#%02X%02X%02X", ur, ug, ub);
    (void)snprintf(hex8, sizeof(hex8), "#%02X%02X%02X%02X", ur, ug, ub, ua);

    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_char(&b, '[');
    css = css_color_at_(srv, params, &rng, &css_len, now);
    if (css != NULL && now[0] == ur && now[1] == ug && now[2] == ub && now[3] == ua) {
        /* Still the color that is there: what is written says it better than "#..." could. */
        if (r == LNV_OK) r = append_color_text_(&b, true, css, css_len, &rng);
    } else {
        css = NULL;
    }
    if (r == LNV_OK && ua == 255u) r = append_color_text_(&b, css == NULL, hex6, 7u, &rng);
    if (r == LNV_OK) r = append_color_text_(&b, css == NULL && ua != 255u, hex8, 9u, &rng);
    if (css == NULL && r == LNV_OK) {   /* the same color to go on from, with more or less chroma */
        char lch[96];
        LnvOklch o = lnv_color_to_oklch(lnv_color8((uint8_t)ur, (uint8_t)ug, (uint8_t)ub, (uint8_t)ua));
        int n = ua == 255u ? snprintf(lch, sizeof(lch), "oklch(%.4f %.4f %.2f)", (double)o.L, (double)o.C, (double)o.h_deg)
                           : snprintf(lch, sizeof(lch), "oklch(%.4f %.4f %.2f / %.3f)", (double)o.L, (double)o.C,
                                      (double)o.h_deg, (double)o.alpha);
        if (n > 0 && n < (int)sizeof(lch)) r = append_color_text_(&b, false, lch, (uint32_t)n, &rng);
    }
    if (r == LNV_OK) r = lnv_strbuf_append_char(&b, ']');
    if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

/* ==== 3. Completion (`textDocument/completion`) ============================================== */

static LnvResult append_comp_item_(LnvStrBuf *b, uint32_t *count, const char *label,
                                   int kind, const char *detail, const char *insert_text)
{
    LnvResult r = LNV_OK;
    if (*count > 0u) r = lnv_strbuf_append_char(b, ',');
    (*count)++;
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(b, "{\"label\":");
    if (r == LNV_OK) r = lnvl_lsp_append_cstr_json_(b, label);
    if (r == LNV_OK) r = lnv_strbuf_appendf(b, ",\"kind\":%d", kind);
    if (r == LNV_OK && detail != NULL && detail[0] != '\0') {
        r = lnv_strbuf_append_cstr(b, ",\"detail\":");
        if (r == LNV_OK) r = lnvl_lsp_append_cstr_json_(b, detail);
    }
    if (r == LNV_OK && insert_text != NULL && insert_text[0] != '\0') {
        r = lnv_strbuf_append_cstr(b, ",\"insertText\":");
        if (r == LNV_OK) r = lnvl_lsp_append_cstr_json_(b, insert_text);
    }
    if (r == LNV_OK) r = lnv_strbuf_append_char(b, '}');
    return r;
}

/* Collect `params = { ... }` names from an enclosing Component node (if any). */
static void collect_component_params_(LnvlRedNode node_red, LocalSymList_ *out_params)
{
    uint32_t guard = 0u;
    while (!lnvl_red_is_null(node_red) && guard++ < LNVL_MAX_NESTING_DEPTH) {
        if (node_red.green != NULL && node_red.green->kind == LNVL_CST_NODE) {
            LnvlNodeView nv = lnvl_red_as_node(node_red);
            LnvlStr tn = lnvl_node_type_name(nv);
            if (tn.len == 9u && memcmp(tn.data, "Component", 9u) == 0) {
                uint32_t i, fc = lnvl_node_field_count(nv);
                for (i = 0u; i < fc; i++) {
                    LnvlFieldView fv = lnvl_node_field(nv, i);
                    bool brk = false;
                    LnvlStr fk = lnvl_field_key(fv, &brk);
                    LnvlValueView vv = lnvl_field_value(fv);
                    if (!brk && fk.len == 6u && memcmp(fk.data, "params", 6u) == 0
                        && lnvl_value_kind(vv) == LNVL_VAL_TABLE) {
                        LnvlTableView tv = lnvl_value_as_table(vv);
                        uint32_t ti, tc = lnvl_table_item_count(tv);
                        for (ti = 0u; ti < tc; ti++) {
                            if (lnvl_table_item_is_field(tv, ti)) {
                                LnvlFieldView pf = lnvl_table_item_as_field(tv, ti);
                                bool pbrk = false;
                                LnvlStr pk = lnvl_field_key(pf, &pbrk);
                                if (!pbrk && pk.len > 0u) {
                                    local_sym_push_(out_params, pk.data, pk.len, lnvl_field_range(pf).offset, pf.index);
                                }
                            }
                        }
                    }
                }
                return;
            }
        }
        node_red = lnvl_red_parent(node_red);
    }
}

/* Inside of the list of a Shadows or Filters value? The tokens before the cursor tell, whatever the parser makes of a
 * line that is not finished: which braces are open, and which key each of them is the value of. */
typedef struct BraceFrame_ {
    uint32_t off;         /* where the brace is */
    LnvlStr key;          /* the brace is the value of this key; empty: an item of a list, or a node */
    LnvlStr last;         /* the key that is being given a value in here, or the last word */
    uint32_t last_off;
    LnvlStr type;         /* what `type` has been set to, with its quotes */
    bool    in_value;     /* after `=` */
} BraceFrame_;

typedef struct BraceScan_ {
    uint32_t    end;      /* look at the tokens that start before this */
    uint32_t    depth;    /* open braces; those beyond the array are only counted */
    LocalSymList_ *states; /* gets the names in the `states` of the machine whose brace is at machine_off; NULL: not asked for */
    uint32_t    machine_off;
    BraceFrame_ frames[LNVL_MAX_NESTING_DEPTH];
} BraceScan_;

static bool str_is_(LnvlStr s, const char *text)
{
    return s.len == strlen(text) && memcmp(s.data, text, s.len) == 0;
}

/* Returns false once the cursor has been reached. */
static bool brace_scan_(BraceScan_ *bs, const LnvlGreenNode *g, uint32_t off, uint32_t depth)
{
    BraceFrame_ *f;
    LnvlStr text;
    uint32_t i;
    if (g == NULL || off >= bs->end || depth > LNVL_MAX_NESTING_DEPTH + 16u) return false;
    if (g->kind != LNVL_CST_TOKEN) {
        for (i = 0u; i < g->child_count; i++) {
            if (!brace_scan_(bs, g->children[i], off, depth + 1u)) return false;
            off += g->children[i]->text_len;
        }
        return true;
    }
    f = bs->depth > 0u && bs->depth <= LNVL_MAX_NESTING_DEPTH ? &bs->frames[bs->depth - 1u] : NULL;
    text.data = g->token_text;
    text.len = g->text_len;
    switch (g->token_kind) {
    case LNVL_TOK_LBRACE:
        if (bs->depth < LNVL_MAX_NESTING_DEPTH) {
            BraceFrame_ *in = &bs->frames[bs->depth];
            memset(in, 0, sizeof(*in));
            in->off = off;
            if (f != NULL && f->in_value) in->key = f->last;
        }
        bs->depth++;
        break;
    case LNVL_TOK_RBRACE:
        if (bs->depth > 0u) bs->depth--;
        break;
    case LNVL_TOK_EQ:
        if (f == NULL) break;
        f->in_value = true;
        if (bs->states != NULL && bs->depth >= 2u && str_is_(f->key, "states") && str_is_(f[-1].key, "machine") && f[-1].off == bs->machine_off) {
            const char *name = f->last.data;
            uint32_t len = f->last.len, at = f->last_off;
            (void)strip_simple_quotes_(f->last, f->last_off, &name, &len, &at);
            if (len > 0u) local_sym_push_(bs->states, name, len, at, 0u);
        }
        break;
    case LNVL_TOK_COMMA:
    case LNVL_TOK_SEMI:
        if (f != NULL) {
            f->in_value = false;
            f->last.len = 0u;
        }
        break;
    case LNVL_TOK_IDENT:
    case LNVL_TOK_STRING:   /* a value, or a key in brackets */
        if (f != NULL && !f->in_value) {
            f->last = text;
            f->last_off = off;
        } else if (f != NULL && str_is_(f->last, "type")) f->type = text;
        break;
    default:
        break;
    }
    return true;
}

static void braces_before_(const LnvlLspDoc_ *doc, uint32_t end, BraceScan_ *bs)
{
    bs->end = end;
    bs->depth = 0u;
    bs->states = NULL;
    (void)brace_scan_(bs, lnvl_cst_red_root(doc->cst).green, 0u, 0u);
}

/* `*out_done`: the cursor is in such a list, and what fits there has been appended, if anything does. */
static LnvResult complete_effect_(const LnvlSchemaTable *sc, const LnvlLspDoc_ *doc, uint32_t end, const char *pref,
                                  uint32_t pref_len, LnvStrBuf *b, uint32_t *emitted, bool *out_done)
{
    static const char *const kinds[] = {"Float", "Float, >= 0", "Float, 0..1", "Color", "Bool", "Int32, >= 0", "20 numbers"};
    BraceScan_ bs;
    const LnvlEffectKey *keys;
    uint32_t at, i, n = 0u;
    uint8_t vtype = LNVL_VTYPE_NONE;
    LnvlEffectType type = LNVL_EFFECT_SHADOW;
    const BraceFrame_ *item;
    LnvResult r = LNV_OK;

    *out_done = false;
    braces_before_(doc, end, &bs);
    if (bs.depth == 0u || bs.depth > LNVL_MAX_NESTING_DEPTH) return LNV_OK;
    for (at = 0u; at < bs.depth && vtype == LNVL_VTYPE_NONE; at++) {
        const char *key = bs.frames[at].key.data;
        uint32_t klen = bs.frames[at].key.len, dummy = 0u;
        const LnvlSchemaToken *tok;
        if (klen == 0u) continue;
        if (strip_simple_quotes_(bs.frames[at].key, 0u, &key, &klen, &dummy)) {
            const char *dot = (const char *)memchr(key, '.', klen);
            tok = find_schema_token_(sc, key, klen);
            if (tok != NULL) {
                vtype = tok->value_type;
            } else if (dot != NULL) { /* "panel.boxShadow" in a state machine */
                const LnvlSchemaProp *p = find_schema_prop_for_widget_(sc, NULL, dot + 1, klen - (uint32_t)(dot + 1 - key));
                if (p != NULL) vtype = p->value_type;
            }
        } else {
            const LnvlSchemaProp *p = find_schema_prop_for_widget_(sc, NULL, bs.frames[at].key.data, bs.frames[at].key.len);
            if (p != NULL) vtype = p->value_type;
        }
        if (vtype != LNVL_VTYPE_SHADOWS && vtype != LNVL_VTYPE_FILTERS) vtype = LNVL_VTYPE_NONE;
    }
    if (vtype == LNVL_VTYPE_NONE) return LNV_OK;
    *out_done = true;
    if (at + 1u != bs.depth) return LNV_OK;       /* between two items, or in the list of a matrix */
    item = &bs.frames[at];
    if (vtype == LNVL_VTYPE_FILTERS) {
        const char *name = NULL;
        uint32_t len = 0u, dummy = 0u;
        type = LNVL_EFFECT_TYPE_COUNT;            /* no keys but `type` before there is one */
        if (item->type.len > 0u && strip_simple_quotes_(item->type, 0u, &name, &len, &dummy)) {
            for (i = 1u; i < LNVL_EFFECT_TYPE_COUNT; i++) {
                const char *tn = lnvl_effect_type_name((LnvlEffectType)i);
                if (strlen(tn) == len && memcmp(tn, name, len) == 0) type = (LnvlEffectType)i;
            }
        }
        if (item->in_value && str_is_(item->last, "type")) {
            for (i = 1u; i < LNVL_EFFECT_TYPE_COUNT && r == LNV_OK; i++) {
                const char *tn = lnvl_effect_type_name((LnvlEffectType)i);
                if (ascii_starts_with_ci_(tn, pref, pref_len)) r = append_comp_item_(b, emitted, tn, 20, "Filter", NULL);
            }
            return r;
        }
        if (!item->in_value && item->type.len == 0u && ascii_starts_with_ci_("type", pref, pref_len)) {
            r = append_comp_item_(b, emitted, "type", 10, "Filter", NULL);
        }
    }
    keys = lnvl_effect_keys(type, &n);
    for (i = 0u; i < n && r == LNV_OK; i++) {
        if (!item->in_value) {
            if (ascii_starts_with_ci_(keys[i].name, pref, pref_len)) {
                r = append_comp_item_(b, emitted, keys[i].name, 10, kinds[keys[i].kind], NULL);
            }
        } else if (keys[i].kind == LNVL_EKEY_BOOL && str_is_(item->last, keys[i].name)) {
            if (ascii_starts_with_ci_("true", pref, pref_len)) r = append_comp_item_(b, emitted, "true", 14, "Bool", NULL);
            if (r == LNV_OK && ascii_starts_with_ci_("false", pref, pref_len)) {
                r = append_comp_item_(b, emitted, "false", 14, "Bool", NULL);
            }
        }
    }
    return r;
}

/* ==== State machines (RFC-0058 §7) =========================================================== */

/* The frame of the `machine = {` that is open there; false: there is none. */
static bool in_machine_(const LnvlLspDoc_ *doc, uint32_t end, BraceScan_ *bs, uint32_t *out_at)
{
    uint32_t i;
    braces_before_(doc, end, bs);
    if (bs->depth == 0u || bs->depth > LNVL_MAX_NESTING_DEPTH) return false;
    for (i = bs->depth; i > 0u; --i) {
        if (!str_is_(bs->frames[i - 1u].key, "machine")) continue;
        *out_at = i - 1u;
        return true;
    }
    return false;
}

static void states_of_machine_(const LnvlLspDoc_ *doc, uint32_t machine_off, LocalSymList_ *out)
{
    BraceScan_ bs;
    bs.end = UINT32_MAX;
    bs.depth = 0u;
    bs.states = out;
    bs.machine_off = machine_off;
    (void)brace_scan_(&bs, lnvl_cst_red_root(doc->cst).green, 0u, 0u);
}

/* What is written there is the name of a state. */
static bool names_a_state_(const BraceScan_ *bs, uint32_t at)
{
    const BraceFrame_ *top = &bs->frames[bs->depth - 1u];
    const uint32_t deep = bs->depth - 1u - at;
    if (deep == 0u) return top->in_value && str_is_(top->last, "initial");
    if (!str_is_(bs->frames[at + 1u].key, "transitions")) return false;
    if (deep == 2u) return top->in_value && (str_is_(top->last, "from") || str_is_(top->last, "to"));
    return deep == 3u && str_is_(top->key, "from");
}

static LnvlStr type_of_node_(LnvlNodeView n, uint32_t index, uint32_t depth)
{
    LnvlStr type = { NULL, 0u };
    uint32_t i, count;
    if (lnvl_node_is_null(n) || depth > LNVL_MAX_NESTING_DEPTH) return type;
    if (n.index == index) return lnvl_node_type_name(n);
    count = lnvl_node_child_count(n);
    for (i = 0u; i < count && type.data == NULL; ++i) type = type_of_node_(lnvl_node_child(n, i), index, depth + 1u);
    return type;
}

static LnvResult offer_(LnvStrBuf *b, uint32_t *emitted, const char *const *names, int kind, const char *detail, const char *pref, uint32_t pref_len)
{
    LnvResult r = LNV_OK;
    for (; *names != NULL && r == LNV_OK; ++names) {
        if (ascii_starts_with_ci_(*names, pref, pref_len)) r = append_comp_item_(b, emitted, *names, kind, detail, NULL);
    }
    return r;
}

/* "id.", and after the dot what the node has that a state can write. */
static LnvResult offer_targets_(const LnvlSchemaTable *sc, LnvlNodeView node, const LocalSymList_ *ids, bool only_moving, bool quoted, const char *pref,
                                uint32_t pref_len, LnvStrBuf *b, uint32_t *emitted)
{
    const char *dot = (const char *)memchr(pref, '.', pref_len);
    char name[160], insert[176];
    LnvResult r = LNV_OK;
    uint32_t i;
    for (i = 0u; i <= ids->count && r == LNV_OK; ++i) {
        const bool self = i == ids->count;
        const char *id = self ? "self" : ids->items[i].name;
        const uint32_t len = self ? 4u : ids->items[i].name_len;
        const LnvlStr type = self ? lnvl_node_type_name(node) : type_of_node_(node, ids->items[i].node_idx, 0u);
        const LnvlSchemaWidget *w = find_schema_widget_(sc, type.data, type.len);
        uint32_t k;
        if (len > 80u || (!self && ids->items[i].node_idx == node.index)) continue;
        if (dot == NULL) {
            (void)snprintf(name, sizeof(name), "%.*s.", (int)len, id);
            (void)snprintf(insert, sizeof(insert), quoted ? "%s" : "[\"%s\"]", name);
            if (ascii_starts_with_ci_(name, pref, pref_len)) r = append_comp_item_(b, emitted, name, 6, self ? "the node itself" : "node", insert);
            continue;
        }
        if ((uint32_t)(dot - pref) != len || memcmp(pref, id, len) != 0) continue;
        for (k = 0u; k < sc->prop_count && r == LNV_OK; ++k) {
            const LnvlSchemaProp *p = &sc->props[k];
            const size_t n = strlen(p->name);
            if ((p->flags & (LNVL_PROP_FLAG_ATTACHED | LNVL_PROP_FLAG_C_ONLY)) != 0u || (only_moving && (p->flags & LNVL_PROP_FLAG_ANIMATABLE) == 0u)) continue;
            if (w == NULL ? find_schema_prop_in_chain_(sc, &sc->widgets[0], p->name, n) != p && find_schema_prop_for_all_(sc, p->name, n) != p
                          : find_schema_prop_for_widget_(sc, w, p->name, n) != p) continue; /* a component can have any widget at its root */
            if (lnvl_sema_is_the_users_(sc, w != NULL ? (int32_t)(w - sc->widgets) : -1, p->name)) continue;
            (void)snprintf(name, sizeof(name), "%.*s.%s", (int)len, id, p->name);
            (void)snprintf(insert, sizeof(insert), "[\"%s\"]", name);
            if (ascii_starts_with_ci_(name, pref, pref_len)) r = append_comp_item_(b, emitted, name, 10, lnvl_vtype_name(p->value_type), quoted ? NULL : insert);
        }
    }
    return r;
}

/* `*out_done`: the cursor is in a state machine, and what fits there has been appended. `node`: has the machine. */
static LnvResult complete_machine_(const LnvAllocator *alloc, const LnvlSchemaTable *sc, const LnvlLspDoc_ *doc, LnvlRedNode node, uint32_t end,
                                   uint32_t pref_start, uint32_t pref_len, LnvStrBuf *b, uint32_t *emitted, bool *out_done)
{
    static const char *const MACHINE[] = { "initial", "states", "transitions", "timing", NULL };
    static const char *const STATE[] = { "onEnter", "onLeave", "play", NULL };
    static const char *const PLAY[] = { "duration", "easing", "delay", "times", "loop", "essential", NULL };
    static const char *const GO[] = { "from", "to", "when", "on", "is", "after", "duration", "easing", "delay", "spring", NULL };
    static const char *const TIMING[] = { "duration", "easing", "delay", "spring", NULL };
    static const char *const SPRING[] = { "ratio", "stiffness", NULL };
    static const char *const EASINGS[] = { "standard", "linear", "ease", "easeIn", "easeOut", "easeInOut", "emphasized", "decelerate", "accelerate", NULL };
    static const char *const IS[] = { "hover", "pressed", "focused", "focusVisible", "disabled", "checked", "selected", "invalid", "dropTarget", "dragged", NULL };
    static const char *const PLAYED[] = { "played", NULL };
    static const char *const BOOLS[] = { "true", "false", NULL };
    static const char *const GIVEN[] = { "bind", "param", NULL };
    static const char *const VALUES[] = { "bind", "param", "theme", "tr", NULL };
    static const char *const COMMAND[] = { "cmd", NULL };
    const char *pref = doc->text + pref_start, *const *keys = NULL;
    const bool quoted = pref_start > 0u && (doc->text[pref_start - 1u] == '"' || doc->text[pref_start - 1u] == '\'');
    const BraceFrame_ *top;
    BraceScan_ bs;
    LocalSymList_ syms;
    uint32_t at = 0u, deep, i;
    bool targets = false, moving = false;
    LnvResult r = LNV_OK;
    *out_done = in_machine_(doc, end, &bs, &at);
    if (!*out_done) return LNV_OK;
    top = &bs.frames[bs.depth - 1u];
    deep = bs.depth - 1u - at;
    memset(&syms, 0, sizeof(syms));
    syms.alloc = alloc;
    if (names_a_state_(&bs, at)) {
        states_of_machine_(doc, bs.frames[at].off, &syms);
        for (i = 0u; i < syms.count && r == LNV_OK; ++i) {
            char name[132];
            (void)snprintf(name, sizeof(name), "%.*s", (int)(syms.items[i].name_len < 128u ? syms.items[i].name_len : 128u), syms.items[i].name);
            if (ascii_starts_with_ci_(name, pref, pref_len)) r = append_comp_item_(b, emitted, name, 20, "State", NULL);
        }
        local_sym_list_destroy_(&syms);
        return r;
    }
    if (deep == 0u) keys = MACHINE;
    else if (str_is_(top->key, "spring")) keys = SPRING;
    else if (str_is_(bs.frames[at + 1u].key, "states")) {
        if (deep == 2u) keys = STATE;
        else if (deep == 4u && str_is_(bs.frames[at + 3u].key, "play")) { keys = PLAY; moving = true; }
        targets = keys != NULL;
    } else if (str_is_(bs.frames[at + 1u].key, "transitions")) {
        if (deep == 2u) { keys = GO; targets = true; }
        else if (deep == 3u && top->key.len > 0u && !is_ident_char_((unsigned char)top->key.data[0])) keys = TIMING;
    } else if (str_is_(bs.frames[at + 1u].key, "timing")) {
        if (deep == 1u) { keys = TIMING; targets = true; }
        else if (deep == 2u && top->key.len > 0u && !is_ident_char_((unsigned char)top->key.data[0])) keys = TIMING;
    }
    if (keys == NULL) return LNV_OK;
    if (top->in_value) {
        const LnvlStr key = top->last;
        const char *name = NULL;
        uint32_t len = 0u, off = 0u;
        if (str_is_(key, "easing")) return offer_(b, emitted, EASINGS, 20, "Easing", pref, pref_len);
        if (str_is_(key, "after")) return offer_(b, emitted, PLAYED, 20, "when the keyframes are over", pref, pref_len);
        if (str_is_(key, "loop") || str_is_(key, "essential")) return offer_(b, emitted, BOOLS, 14, "Bool", pref, pref_len);
        if (str_is_(key, "when")) return offer_(b, emitted, GIVEN, 3, "Bool", pref, pref_len);
        if (str_is_(key, "is")) return offer_(b, emitted, IS, 20, "State of the node", pref, pref_len);
        if (str_is_(key, "onEnter") || str_is_(key, "onLeave")) return quoted ? LNV_OK : offer_(b, emitted, COMMAND, 3, "Command", pref, pref_len);
        if (keys == STATE && strip_simple_quotes_(key, 0u, &name, &len, &off)) {
            const char *dot = (const char *)memchr(name, '.', len);
            const LnvlSchemaProp *p = dot != NULL ? find_schema_prop_for_widget_(sc, NULL, dot + 1, len - (uint32_t)(dot + 1 - name)) : NULL;
            for (i = 0u; p != NULL && p->enum_names != NULL && i < p->enum_count && r == LNV_OK; ++i) {
                if (ascii_starts_with_ci_(p->enum_names[i], pref, pref_len)) r = append_comp_item_(b, emitted, p->enum_names[i], 20, p->name, NULL);
            }
            if (r == LNV_OK && p != NULL && p->value_type == LNVL_VTYPE_BOOL) r = offer_(b, emitted, BOOLS, 14, "Bool", pref, pref_len);
            if (r == LNV_OK && !quoted) r = offer_(b, emitted, VALUES, 3, NULL, pref, pref_len);
        }
        return r;
    }
    if (!quoted) r = offer_(b, emitted, keys, 10, "State machine", pref, pref_len);
    if (targets && r == LNV_OK && !lnvl_red_is_null(node)) {
        const LnvlNodeView mine = lnvl_red_as_node(node);
        collect_local_syms_rec_(mine, 0u, NULL, &syms, NULL);
        r = offer_targets_(sc, mine, &syms, moving, quoted, pref, pref_len, b, emitted);
        local_sym_list_destroy_(&syms);
    }
    return r;
}

/* The state or the node that a string in a state machine names. False: none, or it is no such string. */
static bool machine_name_at_(const LnvAllocator *alloc, const LnvlLspDoc_ *doc, LnvlRedNode leaf, bool *out_is_id, LnvlStr *out_name, uint32_t *out_name_off,
                             uint32_t *out_def)
{
    const uint32_t off = lnvl_red_range(leaf).offset;
    const char *in = NULL, *dot;
    LocalSymList_ syms;
    BraceScan_ bs;
    uint32_t at = 0u, len = 0u, i;
    bool found = false;
    if (leaf.green->token_kind != LNVL_TOK_STRING || !in_machine_(doc, off, &bs, &at)) return false;
    if (!strip_simple_quotes_(lnvl_red_text(leaf), off, &in, &len, out_name_off)) return false;
    memset(&syms, 0, sizeof(syms));
    syms.alloc = alloc;
    *out_is_id = !names_a_state_(&bs, at);
    if (*out_is_id) {
        const LnvlRedNode node = find_ancestor_kind_(leaf, LNVL_CST_NODE);
        dot = (const char *)memchr(in, '.', len);
        if (bs.frames[bs.depth - 1u].in_value || dot == NULL || lnvl_red_is_null(node)) return false;
        len = (uint32_t)(dot - in);
        collect_local_syms_rec_(lnvl_red_as_node(node), 0u, NULL, &syms, NULL);
    } else {
        states_of_machine_(doc, bs.frames[at].off, &syms);
    }
    for (i = 0u; i < syms.count && !found; ++i) {
        found = syms.items[i].name_len == len && memcmp(syms.items[i].name, in, len) == 0;
        if (found) *out_def = syms.items[i].name_off;
    }
    out_name->data = in;
    out_name->len = len;
    local_sym_list_destroy_(&syms);
    return found;
}

LnvResult lnvl_lsp_handle_completion_(LnvlLspServer *srv, const LnvJsonValue *id,
                                      const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *pos_val = lnv_json_find(params, "position");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspPos pos;
    LnvlLspDoc_ *doc;
    uint32_t off, pref_start, pref_len, scan;
    const char *pref;
    const LnvlSchemaTable *sc = lnvl_lsp_schema_(srv);
    LnvlRedNode leaf, node_anc, field_anc, intr_anc;
    LocalSymList_ local_comps, local_tokens, comp_params;
    LnvStrBuf b;
    uint32_t emitted = 0u;
    bool in_effect = false, in_machine = false;
    LnvResult r = LNV_OK;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u
        || !lnvl_lsp_parse_pos_(pos_val, &pos)) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "invalid completion params");
    }

    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "[]", 2u);
    }

    off = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, pos);
    /* Extract word/token prefix right before cursor (allow '.' for theme tokens / attached props). */
    pref_start = off;
    while (pref_start > 0u) {
        unsigned char c = (unsigned char)doc->text[pref_start - 1u];
        if (is_ident_char_(c) || c == '.') {
            pref_start--;
        } else {
            break;
        }
    }
    pref = doc->text + pref_start;
    pref_len = off - pref_start;

    memset(&local_comps, 0, sizeof(local_comps));
    memset(&local_tokens, 0, sizeof(local_tokens));
    memset(&comp_params, 0, sizeof(comp_params));
    local_comps.alloc = srv->alloc;
    local_tokens.alloc = srv->alloc;
    comp_params.alloc = srv->alloc;
    collect_local_syms_rec_(lnvl_cst_root_node(doc->cst), 0u, &local_comps, NULL, &local_tokens);

    leaf = find_deepest_red_at_(lnvl_cst_red_root(doc->cst), off > 0u ? (off - 1u) : 0u, 0u);
    node_anc = find_ancestor_kind_(leaf, LNVL_CST_NODE);
    field_anc = find_ancestor_kind_(leaf, LNVL_CST_FIELD);
    intr_anc = find_ancestor_kind_(leaf, LNVL_CST_INTRINSIC);

    /* Inspect immediate non-whitespace punctuation before the prefix to handle incomplete syntax too. */
    scan = pref_start;
    if (scan > 0u && (doc->text[scan - 1u] == '"' || doc->text[scan - 1u] == '\'')) {
        scan--;
    }
    while (scan > 0u && (doc->text[scan - 1u] == ' ' || doc->text[scan - 1u] == '\t'
                         || doc->text[scan - 1u] == '\r' || doc->text[scan - 1u] == '\n')) {
        scan--;
    }

    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_char(&b, '[');

    /* Before the others: right after a brace they would offer widgets. */
    if (r == LNV_OK) r = complete_effect_(sc, doc, scan, pref, pref_len, &b, &emitted, &in_effect);
    if (r == LNV_OK && !in_effect && (lnvl_red_is_null(intr_anc) || intr_anc.green == NULL)) {
        r = complete_machine_(srv->alloc, sc, doc, node_anc, scan, pref_start, pref_len, &b, &emitted, &in_machine);
    }
    if (in_effect || in_machine) {
        /* done */
    }
    /* Context A: inside theme("...") */
    else if (r == LNV_OK && !lnvl_red_is_null(intr_anc) && intr_anc.green != NULL
        && intr_anc.green->intrinsic_kind == LNVL_INTRINSIC_THEME) {
        uint32_t i;
        for (i = 0u; i < sc->token_count && r == LNV_OK; i++) {
            if (ascii_starts_with_ci_(sc->tokens[i].name, pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, sc->tokens[i].name, 21,
                                      lnvl_vtype_name(sc->tokens[i].value_type), NULL);
            }
        }
        for (i = 0u; i < local_tokens.count && r == LNV_OK; i++) {
            char tmp[128];
            size_t n = local_tokens.items[i].name_len < sizeof(tmp) - 1u
                     ? local_tokens.items[i].name_len : sizeof(tmp) - 1u;
            memcpy(tmp, local_tokens.items[i].name, n);
            tmp[n] = '\0';
            if (ascii_starts_with_ci_(tmp, pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, tmp, 21, "Theme token (local)", NULL);
            }
        }
    }
    /* Context B: inside param("...") */
    else if (r == LNV_OK && !lnvl_red_is_null(intr_anc) && intr_anc.green != NULL
             && intr_anc.green->intrinsic_kind == LNVL_INTRINSIC_PARAM) {
        uint32_t i;
        collect_component_params_(node_anc, &comp_params);
        for (i = 0u; i < comp_params.count && r == LNV_OK; i++) {
            char tmp[128];
            size_t n = comp_params.items[i].name_len < sizeof(tmp) - 1u
                     ? comp_params.items[i].name_len : sizeof(tmp) - 1u;
            memcpy(tmp, comp_params.items[i].name, n);
            tmp[n] = '\0';
            if (ascii_starts_with_ci_(tmp, pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, tmp, 6, "Component param", NULL);
            }
        }
    }
    /* Context C: inside bind("...") */
    else if (r == LNV_OK && !lnvl_red_is_null(intr_anc) && intr_anc.green != NULL
             && intr_anc.green->intrinsic_kind == LNVL_INTRINSIC_BIND) {
        size_t i;
        for (i = 0u; i < sizeof(k_bind_fns_) / sizeof(k_bind_fns_[0]) && r == LNV_OK; i++) {
            if (ascii_starts_with_ci_(k_bind_fns_[i].name, pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, k_bind_fns_[i].name, 3, k_bind_fns_[i].sig, NULL);
            }
        }
        if (r == LNV_OK && ascii_starts_with_ci_("item", pref, pref_len)) {
            r = append_comp_item_(&b, &emitted, "item", 6, "Repeat current item", NULL);
        }
        if (r == LNV_OK && ascii_starts_with_ci_("index", pref, pref_len)) {
            r = append_comp_item_(&b, &emitted, "index", 6, "Repeat row index (0-based)", NULL);
        }
    }
    /* Context D: Node type name position (inside TYPE_NAME or right after '{') */
    else if (r == LNV_OK && ((leaf.green != NULL && !lnvl_red_is_null(find_ancestor_kind_(leaf, LNVL_CST_TYPE_NAME)))
                             || (scan > 0u && doc->text[scan - 1u] == '{'))) {
        uint32_t i;
        for (i = 0u; i < sc->widget_count && r == LNV_OK; i++) {
            if (!sc->widgets[i].is_abstract && ascii_starts_with_ci_(sc->widgets[i].name, pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, sc->widgets[i].name, 7,
                                      i < lnvl_schema_first_app_widget(sc) ? "Built-in widget" : "Widget of the application", NULL);
            }
        }
        for (i = 0u; i < (uint32_t)(sizeof(k_structural_types_) / sizeof(k_structural_types_[0])) && r == LNV_OK; i++) {
            if (ascii_starts_with_ci_(k_structural_types_[i], pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, k_structural_types_[i], 14, "Layout v1 directive", NULL);
            }
        }
        for (i = 0u; i < local_comps.count && r == LNV_OK; i++) {
            char tmp[128];
            size_t n = local_comps.items[i].name_len < sizeof(tmp) - 1u
                     ? local_comps.items[i].name_len : sizeof(tmp) - 1u;
            memcpy(tmp, local_comps.items[i].name, n);
            tmp[n] = '\0';
            if (ascii_starts_with_ci_(tmp, pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, tmp, 7, "Component (local)", NULL);
            }
        }
    }
    /* Context E: Field value position (right after '=' or inside field value) */
    else if (r == LNV_OK && ((scan > 0u && doc->text[scan - 1u] == '=')
                             || (!lnvl_red_is_null(field_anc)
                                 && off >= lnvl_value_range(lnvl_field_value(lnvl_red_as_field(field_anc))).offset))) {
        const LnvlSchemaWidget *w = NULL;
        const LnvlSchemaProp *sp = NULL;
        if (!lnvl_red_is_null(node_anc)) {
            LnvlStr tn = lnvl_node_type_name(lnvl_red_as_node(node_anc));
            w = find_schema_widget_(sc, tn.data, tn.len);
        }
        if (!lnvl_red_is_null(field_anc)) {
            bool brk = false;
            LnvlStr fk = lnvl_field_key(lnvl_red_as_field(field_anc), &brk);
            const char *kname = fk.data;
            uint32_t klen = fk.len;
            uint32_t dummy = 0u;
            if (brk) (void)strip_simple_quotes_(fk, 0u, &kname, &klen, &dummy);
            sp = find_schema_prop_for_widget_(sc, w, kname, klen);
        }
        if (sp != NULL && sp->enum_count > 0u && sp->enum_names != NULL) {
            uint16_t ei;
            for (ei = 0u; ei < sp->enum_count && r == LNV_OK; ei++) {
                if (ascii_starts_with_ci_(sp->enum_names[ei], pref, pref_len)) {
                    r = append_comp_item_(&b, &emitted, sp->enum_names[ei], 20, sp->name, NULL);
                }
            }
        }
        if (sp != NULL && sp->value_type == LNVL_VTYPE_BOOL) {
            if (r == LNV_OK && ascii_starts_with_ci_("true", pref, pref_len))
                r = append_comp_item_(&b, &emitted, "true", 14, "Bool", NULL);
            if (r == LNV_OK && ascii_starts_with_ci_("false", pref, pref_len))
                r = append_comp_item_(&b, &emitted, "false", 14, "Bool", NULL);
        }
        {
            size_t ii;
            for (ii = 0u; ii < sizeof(k_intrinsics_) / sizeof(k_intrinsics_[0]) && r == LNV_OK; ii++) {
                if (ascii_starts_with_ci_(k_intrinsics_[ii].name, pref, pref_len)) {
                    r = append_comp_item_(&b, &emitted, k_intrinsics_[ii].name, 3, k_intrinsics_[ii].sig, NULL);
                }
            }
        }
    }
    /* Context F: Field key position inside a node */
    else if (r == LNV_OK) {
        const LnvlSchemaWidget *w = NULL;
        uint32_t i;
        if (!lnvl_red_is_null(node_anc)) {
            LnvlStr tn = lnvl_node_type_name(lnvl_red_as_node(node_anc));
            w = find_schema_widget_(sc, tn.data, tn.len);
        }
        /* Widget inheritance-chain properties & events */
        if (w != NULL) {
            int32_t cur = (int32_t)(w - sc->widgets);
            uint32_t guard = 0u;
            while (cur >= 0 && (uint32_t)cur < sc->widget_count && guard++ < 32u && r == LNV_OK) {
                const LnvlSchemaWidget *cw = &sc->widgets[cur];
                for (i = 0u; i < cw->own_prop_count && r == LNV_OK; i++) {
                    const LnvlSchemaProp *p = &sc->props[cw->own_prop_start + i];
                    if ((p->flags & (LNVL_PROP_FLAG_ATTACHED | LNVL_PROP_FLAG_C_ONLY)) != 0u) continue;
                    if (ascii_starts_with_ci_(p->name, pref, pref_len)) {
                        r = append_comp_item_(&b, &emitted, p->name, 10, lnvl_vtype_name(p->value_type), NULL);
                    }
                }
                for (i = 0u; i < cw->own_event_count && r == LNV_OK; i++) {
                    const LnvlSchemaEvent *ev = &sc->events[cw->own_event_start + i];
                    if (ascii_starts_with_ci_(ev->name, pref, pref_len)) {
                        r = append_comp_item_(&b, &emitted, ev->name, 23, "Event", NULL);
                    }
                }
                cur = cw->base_idx;
            }
            /* Two widgets can have declared the same one: it is there once. */
            for (i = 0u; i < sc->prop_count && r == LNV_OK; i++) {
                const LnvlSchemaProp *p = &sc->props[i];
                const size_t n = strlen(p->name);
                if (lnvl_schema_prop_is_for_all(sc, p) && (p->flags & LNVL_PROP_FLAG_C_ONLY) == 0u && ascii_starts_with_ci_(p->name, pref, pref_len) &&
                    find_schema_prop_for_all_(sc, p->name, n) == p && find_schema_prop_in_chain_(sc, w, p->name, n) == NULL) {
                    r = append_comp_item_(&b, &emitted, p->name, 10, lnvl_vtype_name(p->value_type), NULL);
                }
            }
        }
        /* Attached properties */
        for (i = 0u; i < sc->prop_count && r == LNV_OK; i++) {
            const LnvlSchemaProp *p = &sc->props[i];
            if ((p->flags & (LNVL_PROP_FLAG_ATTACHED | LNVL_PROP_FLAG_C_ONLY)) == LNVL_PROP_FLAG_ATTACHED
                && ascii_starts_with_ci_(p->name, pref, pref_len)) {
                char ins[128];
                (void)snprintf(ins, sizeof(ins), "[\"%s\"]", p->name);
                r = append_comp_item_(&b, &emitted, p->name, 10, "Attached property", ins);
            }
        }
        /* Common node fields */
        for (i = 0u; i < (uint32_t)(sizeof(k_common_fields_) / sizeof(k_common_fields_[0])) && r == LNV_OK; i++) {
            if (ascii_starts_with_ci_(k_common_fields_[i], pref, pref_len)) {
                r = append_comp_item_(&b, &emitted, k_common_fields_[i], 10, "Node field", NULL);
            }
        }
    }

    if (r == LNV_OK) r = lnv_strbuf_append_char(&b, ']');
    if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);

    lnv_strbuf_destroy(&b);
    local_sym_list_destroy_(&local_comps);
    local_sym_list_destroy_(&local_tokens);
    local_sym_list_destroy_(&comp_params);
    return r;
}

/* ==== 4. Hover (`textDocument/hover`) ======================================================== */

LnvResult lnvl_lsp_handle_hover_(LnvlLspServer *srv, const LnvJsonValue *id,
                                 const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *pos_val = lnv_json_find(params, "position");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspPos pos;
    LnvlLspDoc_ *doc;
    uint32_t off;
    LnvlRedNode leaf, type_anc, node_anc, field_anc, intr_anc;
    const LnvlSchemaTable *sc = lnvl_lsp_schema_(srv);
    LnvStrBuf md;
    LnvlRange hl_rng = { 0u, 0u };
    bool found = false;
    LnvResult r = LNV_OK;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u
        || !lnvl_lsp_parse_pos_(pos_val, &pos)) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "invalid hover params");
    }

    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    off = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, pos);
    leaf = find_deepest_red_at_(lnvl_cst_red_root(doc->cst), off, 0u);
    if (lnvl_red_is_null(leaf) || leaf.green == NULL || leaf.green->kind != LNVL_CST_TOKEN) {
        if (off > 0u) {
            leaf = find_deepest_red_at_(lnvl_cst_red_root(doc->cst), off - 1u, 0u);
        }
    }
    if (lnvl_red_is_null(leaf) || leaf.green == NULL || leaf.green->kind != LNVL_CST_TOKEN) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    type_anc = find_ancestor_kind_(leaf, LNVL_CST_TYPE_NAME);
    node_anc = find_ancestor_kind_(leaf, LNVL_CST_NODE);
    field_anc = find_ancestor_kind_(leaf, LNVL_CST_FIELD);
    intr_anc = find_ancestor_kind_(leaf, LNVL_CST_INTRINSIC);

    lnv_strbuf_init(&md, srv->alloc);
    hl_rng = lnvl_red_range(leaf);

    /* Case 1: Intrinsic keyword (bind/theme/res/tr/cmd/param/style) */
    if (leaf.green->token_kind == LNVL_TOK_INTRINSIC) {
        LnvlStr t = lnvl_red_text(leaf);
        size_t i;
        for (i = 0u; i < sizeof(k_intrinsics_) / sizeof(k_intrinsics_[0]); i++) {
            if (strlen(k_intrinsics_[i].name) == t.len && memcmp(k_intrinsics_[i].name, t.data, t.len) == 0) {
                r = lnv_strbuf_appendf(&md, "```lnvl\n%s\n```\n%s", k_intrinsics_[i].sig, k_intrinsics_[i].doc);
                found = true;
                break;
            }
        }
    }
    /* Case 2: Widget or local Component type name */
    else if (!lnvl_red_is_null(type_anc) && leaf.green->token_kind == LNVL_TOK_IDENT) {
        LnvlStr tn = lnvl_red_text(leaf);
        const LnvlSchemaWidget *w = find_schema_widget_(sc, tn.data, tn.len);
        if (w != NULL) {
            const char *cm = (w->content_model == LNVL_CONTENT_MULTIPLE) ? "multiple"
                           : (w->content_model == LNVL_CONTENT_SINGLE) ? "single" : "none";
            const char *base_name = (w->base_idx >= 0 && (uint32_t)w->base_idx < sc->widget_count)
                                  ? sc->widgets[w->base_idx].name : NULL;
            r = lnv_strbuf_appendf(&md, "```lnvl\nwidget %s%s%s\n```\nContent: `%s` · Focusable: `%s`",
                                   w->name, base_name != NULL ? " : " : "",
                                   base_name != NULL ? base_name : "",
                                   cm, w->focusable ? "true" : "false");
            found = true;
        } else {
            LocalSymList_ comps = { srv->alloc, NULL, 0u, 0u };
            uint32_t i;
            collect_local_syms_rec_(lnvl_cst_root_node(doc->cst), 0u, &comps, NULL, NULL);
            for (i = 0u; i < comps.count; i++) {
                if (comps.items[i].name_len == tn.len && memcmp(comps.items[i].name, tn.data, tn.len) == 0) {
                    r = lnv_strbuf_appendf(&md, "```lnvl\nComponent %.*s\n```\nUser-defined component in this document.",
                                           (int)tn.len, tn.data);
                    found = true;
                    break;
                }
            }
            local_sym_list_destroy_(&comps);
        }
    }
    /* Case 3: Inside theme("...") -> theme token doc */
    else if (!lnvl_red_is_null(intr_anc) && intr_anc.green != NULL
             && intr_anc.green->intrinsic_kind == LNVL_INTRINSIC_THEME
             && leaf.green->token_kind == LNVL_TOK_STRING) {
        const char *in = NULL;
        uint32_t ilen = 0u, ioff = 0u;
        if (strip_simple_quotes_(lnvl_red_text(leaf), hl_rng.offset, &in, &ilen, &ioff)) {
            const LnvlSchemaToken *tk = find_schema_token_(sc, in, ilen);
            if (tk != NULL) {
                r = lnv_strbuf_appendf(&md, "```lnvl\ntheme(\"%s\"): %s\n```\nBuilt-in theme token.",
                                       tk->name, lnvl_vtype_name(tk->value_type));
                found = true;
            }
        }
    }
    /* Case 4: Inside bind("...") -> hover over binding function identifier */
    else if (!lnvl_red_is_null(intr_anc) && intr_anc.green != NULL
             && intr_anc.green->intrinsic_kind == LNVL_INTRINSIC_BIND
             && leaf.green->token_kind == LNVL_TOK_STRING) {
        uint32_t ws = off, we = off;
        while (ws > hl_rng.offset && is_ident_char_((unsigned char)doc->text[ws - 1u])) ws--;
        while (we < hl_rng.offset + hl_rng.length && is_ident_char_((unsigned char)doc->text[we])) we++;
        if (we > ws) {
            size_t i;
            for (i = 0u; i < sizeof(k_bind_fns_) / sizeof(k_bind_fns_[0]); i++) {
                if (strlen(k_bind_fns_[i].name) == (we - ws)
                    && memcmp(k_bind_fns_[i].name, doc->text + ws, we - ws) == 0) {
                    r = lnv_strbuf_appendf(&md, "```lnvl\n%s\n```\n%s", k_bind_fns_[i].sig, k_bind_fns_[i].doc);
                    hl_rng.offset = ws;
                    hl_rng.length = we - ws;
                    found = true;
                    break;
                }
            }
        }
    }
    /* Case 5: Property or Event key inside a field */
    else if (!lnvl_red_is_null(field_anc)) {
        LnvlFieldView fv = lnvl_red_as_field(field_anc);
        bool brk = false;
        LnvlStr fk = lnvl_field_key(fv, &brk);
        const char *kname = fk.data;
        uint32_t klen = fk.len;
        uint32_t dummy = 0u;
        const LnvlSchemaWidget *w = NULL;
        const LnvlSchemaProp *sp;
        const LnvlSchemaEvent *se;
        if (brk) (void)strip_simple_quotes_(fk, 0u, &kname, &klen, &dummy);
        if (!lnvl_red_is_null(node_anc)) {
            LnvlStr tn = lnvl_node_type_name(lnvl_red_as_node(node_anc));
            w = find_schema_widget_(sc, tn.data, tn.len);
        }
        sp = find_schema_prop_for_widget_(sc, w, kname, klen);
        if (sp != NULL) {
            const char *owner = sp->owner_widget_idx < sc->widget_count ? sc->widgets[sp->owner_widget_idx].name : "Node";
            r = lnv_strbuf_appendf(&md, "```lnvl\n%s.%s: %s\n```", owner, sp->name, lnvl_vtype_name(sp->value_type));
            if (r == LNV_OK && (sp->flags & LNVL_PROP_FLAG_C_ONLY) != 0u) r = lnv_strbuf_append_cstr(&md, "\nCan only be set in C.");
            if (r == LNV_OK && sp->has_min && sp->has_max) {
                r = lnv_strbuf_appendf(&md, "\nRange: `[%.6g, %.6g]`", sp->min_val, sp->max_val);
            } else if (r == LNV_OK && sp->has_min) {
                r = lnv_strbuf_appendf(&md, "\nMin: `%.6g`", sp->min_val);
            }
            if (r == LNV_OK && sp->enum_count > 0u && sp->enum_names != NULL) {
                uint16_t ei;
                r = lnv_strbuf_append_cstr(&md, "\nValues: ");
                for (ei = 0u; ei < sp->enum_count && r == LNV_OK; ei++) {
                    r = lnv_strbuf_appendf(&md, "%s`%s`", ei > 0u ? ", " : "", sp->enum_names[ei]);
                }
            }
            found = true;
        } else {
            se = find_schema_event_for_widget_(sc, w, kname, klen);
            if (se != NULL) {
                const char *rt = (se->routing == 2u) ? "tunnelBubble" : (se->routing == 1u) ? "bubble" : "direct";
                const char *owner = se->owner_widget_idx < sc->widget_count ? sc->widgets[se->owner_widget_idx].name : "Node";
                r = lnv_strbuf_appendf(&md, "```lnvl\nevent %s.%s\n```\nRouting: `%s`", owner, se->name, rt);
                found = true;
            }
        }
    }

    if (r == LNV_OK && found) {
        LnvStrBuf b;
        LnvlLspPos sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                      srv->pos_encoding, hl_rng.offset);
        LnvlLspPos ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                      srv->pos_encoding, hl_rng.offset + hl_rng.length);
        lnv_strbuf_init(&b, srv->alloc);
        r = lnv_strbuf_append_cstr(&b, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
        if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, lnv_strbuf_cstr(&md), md.len);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "},\"range\":");
        if (r == LNV_OK) r = lnvl_lsp_append_range_json_(&b, sp, ep);
        if (r == LNV_OK) r = lnv_strbuf_append_char(&b, '}');
        if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
        lnv_strbuf_destroy(&b);
    } else if (r == LNV_OK) {
        r = lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    lnv_strbuf_destroy(&md);
    return r;
}

/* ==== 5. Go to Definition (`textDocument/definition`) ======================================== */

static bool build_relative_uri_(const char *base_uri, size_t base_len,
                                const char *rel, size_t rel_len, LnvStrBuf *out_uri)
{
    size_t i, seg_start = 0u, base_trim = 0u, slash;
    if (base_uri == NULL || rel == NULL || rel_len == 0u || rel[0] == '/') return false;

    /* Bounded scan on [0, rel_len) (KI-124): reject NUL, control chars, backslash, query/fragment,
     * percent-encoded traversal (%2e/%2f/%5c), and any ".." path segment. */
    for (i = 0u; i <= rel_len; ++i) {
        if (i == rel_len || rel[i] == '/') {
            size_t seg_len = i - seg_start;
            if (seg_len == 2u && rel[seg_start] == '.' && rel[seg_start + 1u] == '.') return false;
            seg_start = i + 1u;
            continue;
        }
        {
            unsigned char ch = (unsigned char)rel[i];
            if (ch < 0x20u || ch == 0x7Fu || ch == '\\' || ch == '?' || ch == '#') return false;
            if (ch == '%' && i + 2u < rel_len) {
                int h1 = hex_val_(rel[i + 1u]);
                int h2 = hex_val_(rel[i + 2u]);
                if (h1 >= 0 && h2 >= 0) {
                    unsigned char dec = (unsigned char)((h1 << 4) | h2);
                    if (dec == '.' || dec == '/' || dec == '\\' || dec < 0x20u) return false;
                }
            }
        }
    }

    /* Strip query/fragment from base_uri before locating directory slash. */
    while (base_trim < base_len && base_uri[base_trim] != '?' && base_uri[base_trim] != '#') {
        base_trim++;
    }
    slash = base_trim;
    while (slash > 0u && base_uri[slash - 1u] != '/') slash--;
    if (slash == 0u) return false;
    if (lnv_strbuf_append(out_uri, lnv_str_make(base_uri, slash)) != LNV_OK) return false;
    if (lnv_strbuf_append(out_uri, lnv_str_make(rel, rel_len)) != LNV_OK) return false;
    return true;
}

static LnvResult send_location_(const LnvlLspServer *srv, LnvlRpcWriter *out, const LnvJsonValue *id,
                                const char *target_uri, size_t target_uri_len,
                                LnvlLspPos sp, LnvlLspPos ep)
{
    LnvStrBuf b;
    LnvResult r;
    lnv_strbuf_init(&b, srv->alloc);
    r = lnv_strbuf_append_cstr(&b, "{\"uri\":");
    if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, target_uri, target_uri_len);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"range\":");
    if (r == LNV_OK) r = lnvl_lsp_append_range_json_(&b, sp, ep);
    if (r == LNV_OK) r = lnv_strbuf_append_char(&b, '}');
    if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
    lnv_strbuf_destroy(&b);
    return r;
}

LnvResult lnvl_lsp_handle_definition_(LnvlLspServer *srv, const LnvJsonValue *id,
                                      const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *pos_val = lnv_json_find(params, "position");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspPos pos;
    LnvlLspDoc_ *doc;
    uint32_t off;
    LnvlRedNode leaf, type_anc, field_anc, intr_anc;
    LocalSymList_ comps, ids, tokens;
    LnvResult r = LNV_OK;
    bool sent = false;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u
        || !lnvl_lsp_parse_pos_(pos_val, &pos)) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "invalid definition params");
    }

    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    off = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, pos);
    leaf = find_deepest_red_at_(lnvl_cst_red_root(doc->cst), off, 0u);
    if ((lnvl_red_is_null(leaf) || leaf.green == NULL || leaf.green->kind != LNVL_CST_TOKEN) && off > 0u) {
        leaf = find_deepest_red_at_(lnvl_cst_red_root(doc->cst), off - 1u, 0u);
    }
    if (lnvl_red_is_null(leaf) || leaf.green == NULL || leaf.green->kind != LNVL_CST_TOKEN) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    memset(&comps, 0, sizeof(comps));
    memset(&ids, 0, sizeof(ids));
    memset(&tokens, 0, sizeof(tokens));
    comps.alloc = srv->alloc;
    ids.alloc = srv->alloc;
    tokens.alloc = srv->alloc;
    collect_local_syms_rec_(lnvl_cst_root_node(doc->cst), 0u, &comps, &ids, &tokens);

    type_anc = find_ancestor_kind_(leaf, LNVL_CST_TYPE_NAME);
    field_anc = find_ancestor_kind_(leaf, LNVL_CST_FIELD);
    intr_anc = find_ancestor_kind_(leaf, LNVL_CST_INTRINSIC);

    /* 0. In a state machine: `to = "open"` -> the state; ["panel.opacity"] -> the node */
    {
        LnvlStr name;
        uint32_t name_off = 0u, def = 0u;
        bool is_id = false;
        if (machine_name_at_(srv->alloc, doc, leaf, &is_id, &name, &name_off, &def)) {
            r = send_location_(srv, out, id, doc->uri, doc->uri_len,
                               lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, def),
                               lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, def + name.len));
            sent = true;
        }
    }
    /* 1. Component type reference -> Component { name = "X" } definition */
    if (sent) {
        /* done */
    } else if (!lnvl_red_is_null(type_anc) && leaf.green->token_kind == LNVL_TOK_IDENT) {
        LnvlStr tn = lnvl_red_text(leaf);
        uint32_t i;
        for (i = 0u; i < comps.count; i++) {
            if (comps.items[i].name_len == tn.len && memcmp(comps.items[i].name, tn.data, tn.len) == 0) {
                LnvlLspPos sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                              srv->pos_encoding, comps.items[i].name_off);
                LnvlLspPos ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                              srv->pos_encoding,
                                                              comps.items[i].name_off + comps.items[i].name_len);
                r = send_location_(srv, out, id, doc->uri, doc->uri_len, sp, ep);
                sent = true;
                break;
            }
        }
    }
    /* 2. theme("token") -> local Theme token definition */
    else if (!lnvl_red_is_null(intr_anc) && intr_anc.green != NULL
             && intr_anc.green->intrinsic_kind == LNVL_INTRINSIC_THEME
             && leaf.green->token_kind == LNVL_TOK_STRING) {
        const char *in = NULL;
        uint32_t ilen = 0u, ioff = 0u, i;
        if (strip_simple_quotes_(lnvl_red_text(leaf), lnvl_red_range(leaf).offset, &in, &ilen, &ioff)) {
            for (i = 0u; i < tokens.count; i++) {
                if (tokens.items[i].name_len == ilen && memcmp(tokens.items[i].name, in, ilen) == 0) {
                    LnvlLspPos sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                                  srv->pos_encoding, tokens.items[i].name_off);
                    LnvlLspPos ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                                  srv->pos_encoding,
                                                                  tokens.items[i].name_off + tokens.items[i].name_len);
                    r = send_location_(srv, out, id, doc->uri, doc->uri_len, sp, ep);
                    sent = true;
                    break;
                }
            }
        }
    }
    /* 3. uses = { "rel/file.lnvl" } -> target file URI (0, 0) */
    else if (!lnvl_red_is_null(field_anc) && leaf.green->token_kind == LNVL_TOK_STRING) {
        bool brk = false;
        LnvlStr fk = lnvl_field_key(lnvl_red_as_field(field_anc), &brk);
        const char *in = NULL;
        uint32_t ilen = 0u, ioff = 0u;
        if (strip_simple_quotes_(lnvl_red_text(leaf), lnvl_red_range(leaf).offset, &in, &ilen, &ioff)) {
            if (!brk && fk.len == 4u && memcmp(fk.data, "uses", 4u) == 0) {
                const char *rel = in;
                uint32_t rlen = ilen;
                if (rlen > 6u && memcmp(rel, "res://", 6u) == 0) {
                    rel += 6;
                    rlen -= 6u;
                }
                {
                    LnvStrBuf target;
                    lnv_strbuf_init(&target, srv->alloc);
                    if (build_relative_uri_(doc->uri, doc->uri_len, rel, rlen, &target)) {
                        LnvlLspPos z = { 0u, 0u };
                        r = send_location_(srv, out, id, lnv_strbuf_cstr(&target), target.len, z, z);
                        sent = true;
                    }
                    lnv_strbuf_destroy(&target);
                }
            } else {
                /* 4. String matching a defined node `id` -> jump to `id` definition */
                uint32_t i;
                for (i = 0u; i < ids.count; i++) {
                    if (ids.items[i].name_len == ilen && memcmp(ids.items[i].name, in, ilen) == 0) {
                        LnvlLspPos sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                                      srv->pos_encoding, ids.items[i].name_off);
                        LnvlLspPos ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                                      srv->pos_encoding,
                                                                      ids.items[i].name_off + ids.items[i].name_len);
                        r = send_location_(srv, out, id, doc->uri, doc->uri_len, sp, ep);
                        sent = true;
                        break;
                    }
                }
            }
        }
    }

    if (!sent && r == LNV_OK) {
        r = lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    local_sym_list_destroy_(&comps);
    local_sym_list_destroy_(&ids);
    local_sym_list_destroy_(&tokens);
    return r;
}

/* ==== 6. Prepare Rename & Rename (`textDocument/prepareRename`, `textDocument/rename`) ======= */

typedef enum RenameTargetKind_ {
    LNVL_RENAME_NONE = 0,
    LNVL_RENAME_COMPONENT,
    LNVL_RENAME_ID
} RenameTargetKind_;

typedef struct RenameTarget_ {
    RenameTargetKind_ kind;
    const char       *name;
    uint32_t          name_len;
    uint32_t          hit_off;
    uint32_t          hit_len;
} RenameTarget_;

static RenameTarget_ resolve_rename_target_(const LnvlLspDoc_ *doc, uint32_t off,
                                            const LocalSymList_ *comps, const LocalSymList_ *ids)
{
    RenameTarget_ out;
    LnvlRedNode leaf, type_anc, field_anc, node_anc;
    memset(&out, 0, sizeof(out));

    leaf = find_deepest_red_at_(lnvl_cst_red_root(doc->cst), off, 0u);
    if ((lnvl_red_is_null(leaf) || leaf.green == NULL || leaf.green->kind != LNVL_CST_TOKEN) && off > 0u) {
        leaf = find_deepest_red_at_(lnvl_cst_red_root(doc->cst), off - 1u, 0u);
    }
    if (lnvl_red_is_null(leaf) || leaf.green == NULL || leaf.green->kind != LNVL_CST_TOKEN) return out;

    type_anc = find_ancestor_kind_(leaf, LNVL_CST_TYPE_NAME);
    field_anc = find_ancestor_kind_(leaf, LNVL_CST_FIELD);
    node_anc = find_ancestor_kind_(leaf, LNVL_CST_NODE);

    /* Component reference type name */
    if (!lnvl_red_is_null(type_anc) && leaf.green->token_kind == LNVL_TOK_IDENT) {
        LnvlStr tn = lnvl_red_text(leaf);
        uint32_t i;
        for (i = 0u; i < comps->count; i++) {
            if (comps->items[i].name_len == tn.len && memcmp(comps->items[i].name, tn.data, tn.len) == 0) {
                LnvlRange r = lnvl_red_range(leaf);
                out.kind = LNVL_RENAME_COMPONENT;
                out.name = tn.data;
                out.name_len = tn.len;
                out.hit_off = r.offset;
                out.hit_len = r.length;
                return out;
            }
        }
    }

    /* In a state machine only the id of ["id.property"]: a state may have the same name. */
    {
        BraceScan_ bs;
        uint32_t at = 0u, def = 0u;
        bool is_id = false;
        LnvlStr name;
        if (in_machine_(doc, lnvl_red_range(leaf).offset, &bs, &at)) {
            if (machine_name_at_(ids->alloc, doc, leaf, &is_id, &name, &out.hit_off, &def) && is_id) {
                out.kind = LNVL_RENAME_ID;
                out.name = name.data;
                out.name_len = out.hit_len = name.len;
            }
            return out;
        }
    }

    /* Component `name = "X"` or node `id = "Y"` string value */
    if (!lnvl_red_is_null(field_anc) && leaf.green->token_kind == LNVL_TOK_STRING) {
        bool brk = false;
        LnvlStr fk = lnvl_field_key(lnvl_red_as_field(field_anc), &brk);
        const char *in = NULL;
        uint32_t ilen = 0u, ioff = 0u;
        if (!brk && strip_simple_quotes_(lnvl_red_text(leaf), lnvl_red_range(leaf).offset, &in, &ilen, &ioff)
            && ilen > 0u) {
            if (fk.len == 4u && memcmp(fk.data, "name", 4u) == 0 && !lnvl_red_is_null(node_anc)) {
                LnvlStr nt = lnvl_node_type_name(lnvl_red_as_node(node_anc));
                if (nt.len == 9u && memcmp(nt.data, "Component", 9u) == 0) {
                    out.kind = LNVL_RENAME_COMPONENT;
                    out.name = in;
                    out.name_len = ilen;
                    out.hit_off = ioff;
                    out.hit_len = ilen;
                    return out;
                }
            }
            if (fk.len == 2u && memcmp(fk.data, "id", 2u) == 0) {
                out.kind = LNVL_RENAME_ID;
                out.name = in;
                out.name_len = ilen;
                out.hit_off = ioff;
                out.hit_len = ilen;
                return out;
            }
            /* Also allow renaming when cursor is on a string reference matching a known `id`. */
            {
                uint32_t i;
                for (i = 0u; i < ids->count; i++) {
                    if (ids->items[i].name_len == ilen && memcmp(ids->items[i].name, in, ilen) == 0) {
                        out.kind = LNVL_RENAME_ID;
                        out.name = in;
                        out.name_len = ilen;
                        out.hit_off = ioff;
                        out.hit_len = ilen;
                        return out;
                    }
                }
            }
        }
    }
    return out;
}

typedef struct RenameEditList_ {
    const LnvAllocator *alloc;
    LnvlRange          *ranges;
    uint32_t            count;
    uint32_t            cap;
} RenameEditList_;

static void rename_push_(RenameEditList_ *l, uint32_t off, uint32_t len)
{
    uint32_t i;
    if (l->count >= 4096u) return;
    for (i = 0u; i < l->count; i++) {
        if (l->ranges[i].offset == off && l->ranges[i].length == len) return;
    }
    if (l->count >= l->cap) {
        uint32_t ncap = l->cap == 0u ? 16u : l->cap * 2u;
        LnvlRange *nr = (LnvlRange *)lnv_realloc(l->alloc, l->ranges,
                                                 (size_t)l->cap * sizeof(LnvlRange),
                                                 (size_t)ncap * sizeof(LnvlRange),
                                                 LNV_ALIGNOF(LnvlRange));
        if (nr == NULL) return;
        l->ranges = nr;
        l->cap = ncap;
    }
    l->ranges[l->count].offset = off;
    l->ranges[l->count].length = len;
    l->count++;
}

/* The id in every ["id.property"] of a machine. */
static void rename_in_machine_(LnvlTableView t, RenameTarget_ tgt, uint32_t depth, RenameEditList_ *out)
{
    const uint32_t count = lnvl_table_item_count(t);
    uint32_t i;
    for (i = 0u; i < count && depth < LNVL_MAX_NESTING_DEPTH; ++i) {
        LnvlValueView v;
        if (lnvl_table_item_is_field(t, i)) {
            const LnvlFieldView f = lnvl_table_item_as_field(t, i);
            const char *in = NULL;
            uint32_t len = 0u, off = 0u;
            bool bracketed = false;
            const LnvlStr key = lnvl_field_key(f, &bracketed);
            if (bracketed && strip_simple_quotes_(key, lnvl_field_range(f).offset + 1u, &in, &len, &off) && len > tgt.name_len &&
                in[tgt.name_len] == '.' && memcmp(in, tgt.name, tgt.name_len) == 0) {
                rename_push_(out, off, tgt.name_len);
            }
            v = lnvl_field_value(f);
        } else {
            v = lnvl_table_item_as_value(t, i);
        }
        if (lnvl_value_kind(v) == LNVL_VAL_TABLE) rename_in_machine_(lnvl_value_as_table(v), tgt, depth + 1u, out);
    }
}

static void collect_rename_edits_rec_(LnvlNodeView n, RenameTarget_ tgt, uint32_t depth, RenameEditList_ *out)
{
    uint32_t i, fc, cc;
    LnvlStr tn;
    if (lnvl_node_is_null(n) || depth > LNVL_MAX_NESTING_DEPTH) return;

    tn = lnvl_node_type_name(n);
    if (tgt.kind == LNVL_RENAME_COMPONENT && tn.len == tgt.name_len
        && memcmp(tn.data, tgt.name, tgt.name_len) == 0) {
        /* Find the exact TYPE_NAME token offset inside node_red */
        LnvlRedNode nr = lnvl_node_as_red(n);
        uint32_t ci, rc = lnvl_red_child_count(nr);
        for (ci = 0u; ci < rc; ci++) {
            LnvlRedNode ch = lnvl_red_child(nr, ci);
            if (ch.green != NULL && ch.green->kind == LNVL_CST_TYPE_NAME) {
                uint32_t ti, tc = lnvl_red_child_count(ch);
                for (ti = 0u; ti < tc; ti++) {
                    LnvlRedNode tok = lnvl_red_child(ch, ti);
                    if (tok.green != NULL && tok.green->kind == LNVL_CST_TOKEN
                        && tok.green->token_kind == LNVL_TOK_IDENT) {
                        LnvlRange r = lnvl_red_range(tok);
                        rename_push_(out, r.offset, r.length);
                        break;
                    }
                }
                break;
            }
        }
    }

    fc = lnvl_node_field_count(n);
    for (i = 0u; i < fc; i++) {
        LnvlFieldView fv = lnvl_node_field(n, i);
        bool brk = false;
        LnvlStr fk = lnvl_field_key(fv, &brk);
        LnvlValueView vv = lnvl_field_value(fv);
        if (!brk && tgt.kind == LNVL_RENAME_ID && str_is_(fk, "machine") && lnvl_value_kind(vv) == LNVL_VAL_TABLE) {
            rename_in_machine_(lnvl_value_as_table(vv), tgt, depth, out);
        }
        if (!brk && lnvl_value_kind(vv) == LNVL_VAL_STRING) {
            const char *in = NULL;
            uint32_t ilen = 0u, ioff = 0u;
            LnvlRange vr = lnvl_value_range(vv);
            if (strip_simple_quotes_(lnvl_value_text(vv), vr.offset, &in, &ilen, &ioff)
                && ilen == tgt.name_len && memcmp(in, tgt.name, tgt.name_len) == 0) {
                if (tgt.kind == LNVL_RENAME_COMPONENT
                    && tn.len == 9u && memcmp(tn.data, "Component", 9u) == 0
                    && fk.len == 4u && memcmp(fk.data, "name", 4u) == 0) {
                    rename_push_(out, ioff, ilen);
                } else if (tgt.kind == LNVL_RENAME_ID
                           && (fk.len == 2u && memcmp(fk.data, "id", 2u) == 0)) {
                    rename_push_(out, ioff, ilen);
                } else if (tgt.kind == LNVL_RENAME_ID
                           && !(fk.len == 4u && memcmp(fk.data, "text", 4u) == 0)) {
                    /* Match id references in fields like `target = "myId"` / `anchor = "myId"`. */
                    rename_push_(out, ioff, ilen);
                }
            }
        }
    }

    cc = lnvl_node_child_count(n);
    for (i = 0u; i < cc; i++) {
        collect_rename_edits_rec_(lnvl_node_child(n, i), tgt, depth + 1u, out);
    }
}

LnvResult lnvl_lsp_handle_prepare_rename_(LnvlLspServer *srv, const LnvJsonValue *id,
                                          const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *pos_val = lnv_json_find(params, "position");
    const char *uri = NULL;
    uint32_t uri_len = 0u;
    LnvlLspPos pos;
    LnvlLspDoc_ *doc;
    uint32_t off;
    LocalSymList_ comps, ids;
    RenameTarget_ tgt;
    LnvResult r = LNV_OK;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u
        || !lnvl_lsp_parse_pos_(pos_val, &pos)) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "invalid prepareRename params");
    }
    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    off = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, pos);
    memset(&comps, 0, sizeof(comps));
    memset(&ids, 0, sizeof(ids));
    comps.alloc = srv->alloc;
    ids.alloc = srv->alloc;
    collect_local_syms_rec_(lnvl_cst_root_node(doc->cst), 0u, &comps, &ids, NULL);
    tgt = resolve_rename_target_(doc, off, &comps, &ids);

    if (tgt.kind != LNVL_RENAME_NONE) {
        LnvlLspPos sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                      srv->pos_encoding, tgt.hit_off);
        LnvlLspPos ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                      srv->pos_encoding, tgt.hit_off + tgt.hit_len);
        LnvStrBuf b;
        lnv_strbuf_init(&b, srv->alloc);
        r = lnv_strbuf_append_cstr(&b, "{\"range\":");
        if (r == LNV_OK) r = lnvl_lsp_append_range_json_(&b, sp, ep);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"placeholder\":");
        if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, tgt.name, tgt.name_len);
        if (r == LNV_OK) r = lnv_strbuf_append_char(&b, '}');
        if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
        lnv_strbuf_destroy(&b);
    } else {
        r = lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    local_sym_list_destroy_(&comps);
    local_sym_list_destroy_(&ids);
    return r;
}

LnvResult lnvl_lsp_handle_rename_(LnvlLspServer *srv, const LnvJsonValue *id,
                                  const LnvJsonValue *params, LnvlRpcWriter *out)
{
    const LnvJsonValue *td = lnv_json_find(params, "textDocument");
    const LnvJsonValue *pos_val = lnv_json_find(params, "position");
    const char *uri = NULL, *new_name = NULL;
    uint32_t uri_len = 0u, new_len = 0u;
    LnvlLspPos pos;
    LnvlLspDoc_ *doc;
    uint32_t off, i;
    LocalSymList_ comps, ids;
    RenameTarget_ tgt;
    RenameEditList_ edits;
    LnvResult r = LNV_OK;

    if (!lnvl_lsp_get_text_(lnv_json_find(td, "uri"), &uri, &uri_len) || uri_len == 0u
        || !lnvl_lsp_parse_pos_(pos_val, &pos)
        || !lnvl_lsp_get_text_(lnv_json_find(params, "newName"), &new_name, &new_len)) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS, "invalid rename params");
    }
    if (!is_valid_ident_(new_name, new_len)) {
        return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS,
                                    "newName must be a valid Layout v1 identifier");
    }

    doc = lnvl_lsp_find_doc_(srv, uri, uri_len, NULL);
    if (doc == NULL || doc->cst == NULL) {
        return lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    off = lnvl_line_index_pos_to_offset(&doc->line_index, doc->text, doc->text_len, srv->pos_encoding, pos);
    memset(&comps, 0, sizeof(comps));
    memset(&ids, 0, sizeof(ids));
    memset(&edits, 0, sizeof(edits));
    comps.alloc = srv->alloc;
    ids.alloc = srv->alloc;
    edits.alloc = srv->alloc;

    collect_local_syms_rec_(lnvl_cst_root_node(doc->cst), 0u, &comps, &ids, NULL);
    tgt = resolve_rename_target_(doc, off, &comps, &ids);
    if (tgt.kind == LNVL_RENAME_NONE) {
        local_sym_list_destroy_(&comps);
        local_sym_list_destroy_(&ids);
        return lnvl_lsp_send_result_raw_(srv, out, id, "null", 4u);
    }

    /* Reject collision with an existing symbol of the same kind (unless identical no-op). */
    if (!(tgt.name_len == new_len && memcmp(tgt.name, new_name, new_len) == 0)) {
        const LocalSymList_ *check = (tgt.kind == LNVL_RENAME_COMPONENT) ? &comps : &ids;
        for (i = 0u; i < check->count; i++) {
            if (check->items[i].name_len == new_len && memcmp(check->items[i].name, new_name, new_len) == 0) {
                local_sym_list_destroy_(&comps);
                local_sym_list_destroy_(&ids);
                return lnvl_lsp_send_error_(srv, out, id, LNVL_RPC_ERR_INVALID_PARAMS,
                                            "newName collides with an existing symbol");
            }
        }
    }

    collect_rename_edits_rec_(lnvl_cst_root_node(doc->cst), tgt, 0u, &edits);

    {
        LnvStrBuf b;
        lnv_strbuf_init(&b, srv->alloc);
        r = lnv_strbuf_append_cstr(&b, "{\"changes\":{");
        if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, doc->uri, doc->uri_len);
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ":[");
        for (i = 0u; i < edits.count && r == LNV_OK; i++) {
            LnvlLspPos sp = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                          srv->pos_encoding, edits.ranges[i].offset);
            LnvlLspPos ep = lnvl_line_index_offset_to_pos(&doc->line_index, doc->text, doc->text_len,
                                                          srv->pos_encoding,
                                                          edits.ranges[i].offset + edits.ranges[i].length);
            if (i > 0u) r = lnv_strbuf_append_char(&b, ',');
            if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "{\"range\":");
            if (r == LNV_OK) r = lnvl_lsp_append_range_json_(&b, sp, ep);
            if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, ",\"newText\":");
            if (r == LNV_OK) r = lnvl_lsp_append_text_json_(&b, new_name, new_len);
            if (r == LNV_OK) r = lnv_strbuf_append_char(&b, '}');
        }
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(&b, "]}}");
        if (r == LNV_OK) r = lnvl_lsp_send_result_raw_(srv, out, id, lnv_strbuf_cstr(&b), b.len);
        lnv_strbuf_destroy(&b);
    }

    if (edits.ranges != NULL) {
        lnv_free(srv->alloc, edits.ranges, (size_t)edits.cap * sizeof(LnvlRange), LNV_ALIGNOF(LnvlRange));
    }
    local_sym_list_destroy_(&comps);
    local_sym_list_destroy_(&ids);
    return r;
}
