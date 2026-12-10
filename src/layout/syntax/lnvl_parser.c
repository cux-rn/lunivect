/*
 * Lunivect Layout Syntax - LL(2) recursive-descent parser, lossless green CST builder,
 * error recovery, and safe-point incremental reparsing (T3-LAY-01, RFC-0015, ADR-0006).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_syntax_internal.h"

#include <stdlib.h>

#define LNVL_ARENA_DEFAULT_CHUNK (16u * 1024u)

/* ==== Refcounted Immutable Green Store ======================================================= */

LnvlGreenStore_ *lnvl_green_store_create_(const LnvAllocator *alloc, const char *src, size_t len)
{
    LnvlGreenStore_ *s = (LnvlGreenStore_ *)lnv_alloc(alloc, sizeof(LnvlGreenStore_), LNV_ALIGNOF(LnvlGreenStore_));
    if (s == NULL) return NULL;
    memset(s, 0, sizeof(*s));
    s->alloc = alloc;
    lnv_atomic_store_u32(&s->refcount, 1u, LNV_ORDER_RELAXED);

    s->source_copy = (char *)lnv_alloc(alloc, len + 1u, 1u);
    if (s->source_copy == NULL) {
        lnv_free(alloc, s, sizeof(LnvlGreenStore_), LNV_ALIGNOF(LnvlGreenStore_));
        return NULL;
    }
    if (len > 0u && src != NULL) {
        memcpy(s->source_copy, src, len);
    }
    s->source_copy[len] = '\0';
    s->source_len = len;
    return s;
}

void lnvl_green_store_retain_(LnvlGreenStore_ *s)
{
    if (s == NULL) return;
    (void)lnv_atomic_fetch_add_u32(&s->refcount, 1u, LNV_ORDER_RELAXED);
}

void lnvl_green_store_release_(LnvlGreenStore_ *s)
{
    const LnvAllocator *alloc;
    LnvlArenaChunk_ *ch;
    if (s == NULL) return;
    if (lnv_atomic_fetch_sub_u32(&s->refcount, 1u, LNV_ORDER_ACQ_REL) != 1u) {
        return;
    }
    alloc = s->alloc;
    ch = s->chunks;
    while (ch != NULL) {
        LnvlArenaChunk_ *next = ch->next;
        size_t total = sizeof(LnvlArenaChunk_) + ch->cap;
        lnv_free(alloc, ch, total, LNV_ALIGNOF(LnvlArenaChunk_));
        ch = next;
    }
    if (s->source_copy != NULL) {
        lnv_free(alloc, s->source_copy, s->source_len + 1u, 1u);
    }
    lnv_free(alloc, s, sizeof(LnvlGreenStore_), LNV_ALIGNOF(LnvlGreenStore_));
}

void *lnvl_green_store_alloc_(LnvlGreenStore_ *s, size_t size, size_t align)
{
    LnvlArenaChunk_ *ch;
    size_t mask;
    size_t aligned;
    size_t need_cap;

    if (s == NULL || size == 0u) return NULL;
    if (align < 1u) align = 1u;
    mask = align - 1u;

    ch = s->chunks;
    if (ch != NULL) {
        uintptr_t base = (uintptr_t)ch->data;
        uintptr_t cur = base + ch->used;
        uintptr_t next = (cur + mask) & ~mask;
        size_t pad = (size_t)(next - cur);
        if (pad <= ch->cap - ch->used && size <= (ch->cap - ch->used) - pad) {
            ch->used += pad + size;
            return (void *)next;
        }
    }

    need_cap = size + align;
    {
        size_t target = LNVL_ARENA_DEFAULT_CHUNK;
        if (ch != NULL) {
            target = ch->cap * 2u;
            if (target > 256u * 1024u) target = 256u * 1024u;
            if (target < LNVL_ARENA_DEFAULT_CHUNK) target = LNVL_ARENA_DEFAULT_CHUNK;
        }
        if (need_cap < target) need_cap = target;
    }
    if (need_cap > (size_t)UINT32_MAX) return NULL;
    {
        size_t total = sizeof(LnvlArenaChunk_) + need_cap;
        ch = (LnvlArenaChunk_ *)lnv_alloc(s->alloc, total, LNV_ALIGNOF(LnvlArenaChunk_));
        if (ch == NULL) return NULL;
        ch->next = s->chunks;
        ch->cap = need_cap;
        ch->used = 0u;
        s->chunks = ch;
    }
    {
        uintptr_t base = (uintptr_t)ch->data;
        uintptr_t next = (base + mask) & ~mask;
        size_t pad = (size_t)(next - base);
        ch->used = pad + size;
        aligned = pad;
        (void)aligned;
        return (void *)next;
    }
}

/* ==== Reusable Subtree Table for Incremental Parsing ========================================= */

typedef struct LnvlReuseEntry_ {
    uint32_t             new_offset;
    uint32_t             text_len;
    uint32_t             subtree_nodes;
    const LnvlGreenNode *green;
} LnvlReuseEntry_;

typedef struct LnvlReuseTable_ {
    LnvlReuseEntry_ *entries;
    uint32_t         count;
    uint32_t         cap;
} LnvlReuseTable_;

/* ==== Parser State =========================================================================== */

typedef struct LnvlParser_ {
    const LnvAllocator    *alloc;
    LnvlGreenStore_       *store;
    const char            *src;
    uint32_t               src_len;
    LnvlParseFlags         flags;

    const LnvlToken       *tokens;
    uint32_t               token_count;
    uint32_t               pos;

    /* Child builder stack (flat, grows as needed, freed at end of parse). */
    const LnvlGreenNode  **child_stack;
    uint32_t               child_len;
    uint32_t               child_cap;

    /* Diagnostics (seeded with lexer diagnostics). */
    LnvlDiag              *diags;
    uint32_t               diag_count;
    uint32_t               diag_cap;

    /* Limits & stats. */
    uint32_t               depth;
    uint32_t               node_count;
    bool                   depth_reported;
    bool                   node_limit_reported;
    bool                   oom;

    /* Optional incremental reuse table. */
    const LnvlReuseTable_ *reuse;
    uint32_t               reused_green_nodes;
} LnvlParser_;

static void lnvl_p_diag_(LnvlParser_ *P, const char *code, LnvlDiagSeverity sev,
                         uint32_t off, uint32_t len, const char *msg, const char *hint)
{
    LnvlDiag *d;
    if (P->oom || P->diag_count >= LNVL_MAX_DIAGNOSTICS) return;
    if (P->diag_count == P->diag_cap) {
        uint32_t new_cap = P->diag_cap == 0u ? 16u : P->diag_cap * 2u;
        size_t old_bytes, new_bytes;
        LnvlDiag *nd;
        if (new_cap > LNVL_MAX_DIAGNOSTICS) new_cap = LNVL_MAX_DIAGNOSTICS;
        if (lnv_mul_overflow_size((size_t)P->diag_cap, sizeof(LnvlDiag), &old_bytes)
            || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvlDiag), &new_bytes)) {
            P->oom = true;
            return;
        }
        nd = (LnvlDiag *)lnv_realloc(P->alloc, P->diags, old_bytes, new_bytes, LNV_ALIGNOF(LnvlDiag));
        if (nd == NULL) {
            P->oom = true;
            return;
        }
        P->diags = nd;
        P->diag_cap = new_cap;
    }
    d = &P->diags[P->diag_count++];
    memset(d, 0, sizeof(*d));
    snprintf(d->code, sizeof(d->code), "%s", code != NULL ? code : "LNVL2001");
    d->severity = sev;
    d->offset = off;
    d->length = len;
    if (msg != NULL) snprintf(d->message, sizeof(d->message), "%s", msg);
    if (hint != NULL) snprintf(d->hint, sizeof(d->hint), "%s", hint);
}

static void lnvl_p_push_child_(LnvlParser_ *P, const LnvlGreenNode *node)
{
    if (P->oom || node == NULL) return;
    if (P->child_len == P->child_cap) {
        uint32_t new_cap = P->child_cap == 0u ? 128u : P->child_cap * 2u;
        size_t old_bytes, new_bytes;
        const LnvlGreenNode **na;
        if (new_cap < P->child_cap
            || lnv_mul_overflow_size((size_t)P->child_cap, sizeof(const LnvlGreenNode *), &old_bytes)
            || lnv_mul_overflow_size((size_t)new_cap, sizeof(const LnvlGreenNode *), &new_bytes)) {
            P->oom = true;
            return;
        }
        na = (const LnvlGreenNode **)lnv_realloc(P->alloc, (void *)P->child_stack, old_bytes, new_bytes,
                                                 LNV_ALIGNOF(const LnvlGreenNode *));
        if (na == NULL) {
            P->oom = true;
            return;
        }
        P->child_stack = na;
        P->child_cap = new_cap;
    }
    P->child_stack[P->child_len++] = node;
}

static const LnvlGreenNode *lnvl_p_make_token_leaf_(LnvlParser_ *P, const LnvlToken *tok)
{
    LnvlGreenNode *g;
    uint64_t h;
    if (P->oom) return NULL;
    g = (LnvlGreenNode *)lnvl_green_store_alloc_(P->store, sizeof(LnvlGreenNode), LNV_ALIGNOF(LnvlGreenNode));
    if (g == NULL) {
        P->oom = true;
        return NULL;
    }
    h = lnvl_fnv1a_init_();
    h = lnvl_fnv1a_u32_(h, (uint32_t)LNVL_CST_TOKEN);
    h = lnvl_fnv1a_u32_(h, (uint32_t)tok->kind);
    h = lnvl_fnv1a_bytes_(h, P->src + tok->offset, tok->length);

    g->kind = LNVL_CST_TOKEN;
    g->token_kind = tok->kind;
    g->intrinsic_kind = tok->intrinsic_kind;
    g->token_flags = (uint16_t)tok->flags;
    g->text_len = tok->length;
    g->hash = h;
    g->child_count = 0u;
    g->children = NULL;
    g->token_text = P->src + tok->offset;
    return g;
}

static uint32_t lnvl_p_begin_(LnvlParser_ *P)
{
    return P->child_len;
}

static const LnvlGreenNode *lnvl_p_finish_(LnvlParser_ *P, uint32_t mark, LnvlCstKind kind,
                                           LnvlIntrinsicKind ik)
{
    uint32_t count;
    LnvlGreenNode *g;
    const LnvlGreenNode **arr = NULL;
    uint32_t total_len = 0u;
    uint64_t h;
    uint32_t i;

    if (P->oom) {
        P->child_len = mark;
        return NULL;
    }

    count = P->child_len - mark;
    g = (LnvlGreenNode *)lnvl_green_store_alloc_(P->store, sizeof(LnvlGreenNode), LNV_ALIGNOF(LnvlGreenNode));
    if (g == NULL) {
        P->oom = true;
        P->child_len = mark;
        return NULL;
    }
    if (count > 0u) {
        size_t arr_bytes;
        if (lnv_mul_overflow_size((size_t)count, sizeof(const LnvlGreenNode *), &arr_bytes)) {
            P->oom = true;
            P->child_len = mark;
            return NULL;
        }
        arr = (const LnvlGreenNode **)lnvl_green_store_alloc_(P->store, arr_bytes,
                                                              LNV_ALIGNOF(const LnvlGreenNode *));
        if (arr == NULL) {
            P->oom = true;
            P->child_len = mark;
            return NULL;
        }
    }

    h = lnvl_fnv1a_init_();
    h = lnvl_fnv1a_u32_(h, (uint32_t)kind);
    h = lnvl_fnv1a_u32_(h, count);
    for (i = 0u; i < count; i++) {
        const LnvlGreenNode *c = P->child_stack[mark + i];
        arr[i] = c;
        total_len += c->text_len;
        h = lnvl_fnv1a_u64_(h, c->hash);
    }

    g->kind = kind;
    g->token_kind = LNVL_TOK_EOF;
    g->intrinsic_kind = ik;
    g->token_flags = 0u;
    g->text_len = total_len;
    g->hash = h;
    g->child_count = count;
    g->children = arr;
    g->token_text = NULL;

    P->child_len = mark;
    lnvl_p_push_child_(P, g);
    return g;
}

static void lnvl_p_bump_(LnvlParser_ *P)
{
    if (P->pos >= P->token_count) return;
    {
        const LnvlToken *tok = &P->tokens[P->pos++];
        if ((P->flags & LNVL_PARSE_FAST) == 0u || !lnvl_token_is_trivia(tok->kind)) {
            const LnvlGreenNode *leaf = lnvl_p_make_token_leaf_(P, tok);
            lnvl_p_push_child_(P, leaf);
        }
    }
}

static void lnvl_p_eat_trivia_(LnvlParser_ *P)
{
    while (P->pos < P->token_count && lnvl_token_is_trivia(P->tokens[P->pos].kind)) {
        lnvl_p_bump_(P);
    }
}

/* Look ahead to the `nth` non-trivia token (0 = current significant token). Returns index or token_count. */
static uint32_t lnvl_p_sig_idx_(const LnvlParser_ *P, uint32_t nth)
{
    uint32_t idx = P->pos;
    uint32_t seen = 0u;
    while (idx < P->token_count) {
        if (!lnvl_token_is_trivia(P->tokens[idx].kind)) {
            if (seen == nth) return idx;
            seen++;
        }
        idx++;
    }
    return P->token_count;
}

static LnvlTokenKind lnvl_p_peek_(const LnvlParser_ *P, uint32_t nth)
{
    uint32_t idx = lnvl_p_sig_idx_(P, nth);
    return idx < P->token_count ? P->tokens[idx].kind : LNVL_TOK_EOF;
}

static uint32_t lnvl_p_cur_offset_(const LnvlParser_ *P)
{
    uint32_t idx = lnvl_p_sig_idx_(P, 0u);
    return idx < P->token_count ? P->tokens[idx].offset : P->src_len;
}

static uint32_t lnvl_p_cur_len_(const LnvlParser_ *P)
{
    uint32_t idx = lnvl_p_sig_idx_(P, 0u);
    return idx < P->token_count ? P->tokens[idx].length : 0u;
}

/* Attempt O(1) incremental reuse of an unchanged balanced green subtree at current `{` offset. */
static bool lnvl_p_try_reuse_(LnvlParser_ *P, LnvlCstKind expected_kind)
{
    uint32_t lo, hi;
    uint32_t cur_off;
    const LnvlReuseEntry_ *hit = NULL;

    if (P->reuse == NULL || P->reuse->count == 0u || P->pos >= P->token_count) return false;
    if (P->tokens[P->pos].kind != LNVL_TOK_LBRACE) return false;

    cur_off = P->tokens[P->pos].offset;
    lo = 0u;
    hi = P->reuse->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (P->reuse->entries[mid].new_offset < cur_off) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo < P->reuse->count && P->reuse->entries[lo].new_offset == cur_off
        && P->reuse->entries[lo].green->kind == expected_kind) {
        hit = &P->reuse->entries[lo];
    }
    if (hit == NULL) return false;

    /* Verify exact token alignment at target_end and node budget. */
    {
        uint32_t target_end = cur_off + hit->text_len;
        uint32_t q = P->pos;
        if (P->node_count + hit->subtree_nodes > LNVL_MAX_NODE_COUNT) return false;
        while (q < P->token_count && P->tokens[q].offset < target_end) {
            q++;
        }
        if (q == P->pos) return false;
        if (P->tokens[q - 1u].offset + P->tokens[q - 1u].length != target_end) return false;

        P->pos = q;
        P->node_count += hit->subtree_nodes;
        P->reused_green_nodes++;
        lnvl_p_push_child_(P, hit->green);
        return true;
    }
}

/* ==== Grammar Forward Declarations =========================================================== */

static void lnvl_p_node_(LnvlParser_ *P);
static void lnvl_p_value_table_(LnvlParser_ *P);
static void lnvl_p_value_(LnvlParser_ *P);
static void lnvl_p_field_(LnvlParser_ *P);
static void lnvl_p_intrinsic_(LnvlParser_ *P);

/* LL(2) brace disambiguation (RFC-0015 §2.2 / specs/layout.ebnf):
 * Inside `{ ... }`:
 *   ident followed by `;` `,` `}` `.` -> node
 *   ident followed by `=`             -> value_table (field item)
 *   intrinsic followed by str `{` `(` -> value_table (intrinsic item)
 *   anything else                     -> value_table */
static bool lnvl_p_lbrace_is_node_(const LnvlParser_ *P)
{
    LnvlTokenKind k1 = lnvl_p_peek_(P, 1u);
    LnvlTokenKind k2 = lnvl_p_peek_(P, 2u);
    if (k1 == LNVL_TOK_IDENT) {
        return k2 == LNVL_TOK_SEMI || k2 == LNVL_TOK_COMMA
            || k2 == LNVL_TOK_RBRACE || k2 == LNVL_TOK_DOT;
    }
    return false;
}

static bool lnvl_p_check_limits_(LnvlParser_ *P, uint32_t off, uint32_t len)
{
    if (P->depth >= LNVL_MAX_NESTING_DEPTH) {
        if (!P->depth_reported) {
            lnvl_p_diag_(P, "LNVL2003", LNVL_DIAG_ERROR, off, len,
                         "nesting depth exceeds maximum limit of 256",
                         "reduce layout nesting or extract a Component");
            P->depth_reported = true;
        }
        return false;
    }
    if (P->node_count >= LNVL_MAX_NODE_COUNT) {
        if (!P->node_limit_reported) {
            lnvl_p_diag_(P, "LNVL2004", LNVL_DIAG_ERROR, off, len,
                         "CST node count exceeds maximum limit of 65536",
                         "split the layout into multiple documents");
            P->node_limit_reported = true;
        }
        return false;
    }
    return true;
}

/* Consume a balanced `{ ... }` block as an ERROR node when depth/node limit is exceeded. */
static void lnvl_p_skip_balanced_error_(LnvlParser_ *P)
{
    uint32_t mark = lnvl_p_begin_(P);
    uint32_t braces = 0u;
    if (P->pos < P->token_count && P->tokens[P->pos].kind == LNVL_TOK_LBRACE) {
        lnvl_p_bump_(P);
        braces = 1u;
    }
    while (P->pos < P->token_count && braces > 0u && !P->oom) {
        LnvlTokenKind k = P->tokens[P->pos].kind;
        if (k == LNVL_TOK_LBRACE) braces++;
        else if (k == LNVL_TOK_RBRACE) braces--;
        lnvl_p_bump_(P);
    }
    (void)lnvl_p_finish_(P, mark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
}

/* Error recovery inside `{ ... }`: wrap unexpected tokens into ERROR up to sync set `}` `;` `,`. */
static void lnvl_p_recover_in_braces_(LnvlParser_ *P)
{
    uint32_t mark = lnvl_p_begin_(P);
    uint32_t consumed = 0u;
    while (P->pos < P->token_count && !P->oom) {
        LnvlTokenKind k = P->tokens[P->pos].kind;
        if (k == LNVL_TOK_RBRACE || k == LNVL_TOK_SEMI || k == LNVL_TOK_COMMA) {
            break;
        }
        lnvl_p_bump_(P);
        consumed++;
    }
    if (consumed > 0u) {
        (void)lnvl_p_finish_(P, mark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
    }
}

static bool lnvl_p_is_reserved_word_(LnvlTokenKind k)
{
    return k == LNVL_TOK_KW_RESERVED || k == LNVL_TOK_KW_RETURN
        || k == LNVL_TOK_KW_TRUE || k == LNVL_TOK_KW_FALSE || k == LNVL_TOK_KW_NIL
        || k == LNVL_TOK_INTRINSIC;
}

/* Parse `type_name = name , { "." , name }` (caller has already eaten leading trivia). */
static void lnvl_p_type_name_(LnvlParser_ *P)
{
    uint32_t mark = lnvl_p_begin_(P);
    LnvlTokenKind k = lnvl_p_peek_(P, 0u);

    if (k == LNVL_TOK_IDENT) {
        lnvl_p_bump_(P);
        while (lnvl_p_peek_(P, 0u) == LNVL_TOK_DOT) {
            lnvl_p_eat_trivia_(P);
            lnvl_p_bump_(P); /* '.' */
            lnvl_p_eat_trivia_(P);
            k = lnvl_p_peek_(P, 0u);
            if (k == LNVL_TOK_IDENT) {
                lnvl_p_bump_(P);
            } else if (lnvl_p_is_reserved_word_(k)) {
                lnvl_p_diag_(P, "LNVL2005", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                             "reserved keyword cannot be used as a type name segment",
                             "use an ASCII identifier after '.'");
                lnvl_p_bump_(P);
            } else {
                lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                             "expected identifier after '.' in type name",
                             "complete the qualified type name (e.g. App.TrackRow)");
                break;
            }
        }
    } else if (lnvl_p_is_reserved_word_(k)) {
        lnvl_p_diag_(P, "LNVL2005", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "reserved keyword cannot be used as a node type name",
                     "use a widget or component identifier (e.g. Row, Column, Text)");
        lnvl_p_bump_(P);
    } else {
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "expected node type name after '{'",
                     "start a node with a type name such as { Row; ... }");
    }

    (void)lnvl_p_finish_(P, mark, LNVL_CST_TYPE_NAME, LNVL_INTRINSIC_NONE);
}

/* Parse `literal = string | [ "-" ] , number | "true" | "false" | "nil"`. */
static void lnvl_p_literal_(LnvlParser_ *P)
{
    uint32_t mark = lnvl_p_begin_(P);
    LnvlTokenKind k = lnvl_p_peek_(P, 0u);
    if (k == LNVL_TOK_MINUS) {
        lnvl_p_bump_(P); /* '-' */
        lnvl_p_eat_trivia_(P);
        if (lnvl_p_peek_(P, 0u) == LNVL_TOK_NUMBER) {
            lnvl_p_bump_(P);
        } else {
            lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                         "expected numeric literal after unary '-'",
                         "unary '-' is only allowed before a number");
        }
    } else {
        lnvl_p_bump_(P);
    }
    (void)lnvl_p_finish_(P, mark, LNVL_CST_LITERAL, LNVL_INTRINSIC_NONE);
}

/* Parse `intrinsic = intrinsic_name , ( string | value_table | "(" , [ value , { "," , value } ] , ")" )`. */
static void lnvl_p_intrinsic_(LnvlParser_ *P)
{
    uint32_t mark = lnvl_p_begin_(P);
    uint32_t name_idx = P->pos;
    LnvlIntrinsicKind ik = (name_idx < P->token_count) ? P->tokens[name_idx].intrinsic_kind : LNVL_INTRINSIC_NONE;
    LnvlTokenKind next;

    lnvl_p_bump_(P); /* intrinsic name */
    lnvl_p_eat_trivia_(P);
    next = lnvl_p_peek_(P, 0u);

    if (next == LNVL_TOK_STRING) {
        lnvl_p_literal_(P);
    } else if (next == LNVL_TOK_LBRACE) {
        lnvl_p_value_table_(P);
    } else if (next == LNVL_TOK_LPAREN) {
        lnvl_p_bump_(P); /* '(' */
        lnvl_p_eat_trivia_(P);
        if (lnvl_p_peek_(P, 0u) != LNVL_TOK_RPAREN && lnvl_p_peek_(P, 0u) != LNVL_TOK_EOF) {
            lnvl_p_value_(P);
            while (!P->oom) {
                lnvl_p_eat_trivia_(P);
                if (lnvl_p_peek_(P, 0u) == LNVL_TOK_COMMA) {
                    lnvl_p_bump_(P); /* ',' */
                    lnvl_p_eat_trivia_(P);
                    if (lnvl_p_peek_(P, 0u) == LNVL_TOK_RPAREN || lnvl_p_peek_(P, 0u) == LNVL_TOK_EOF) {
                        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                                     "trailing comma is not allowed in intrinsic argument list",
                                     "remove trailing ',' before ')'");
                        break;
                    }
                    lnvl_p_value_(P);
                } else {
                    break;
                }
            }
        }
        lnvl_p_eat_trivia_(P);
        if (lnvl_p_peek_(P, 0u) == LNVL_TOK_RPAREN) {
            lnvl_p_bump_(P); /* ')' */
        } else {
            lnvl_p_diag_(P, "LNVL2002", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                         "expected ')' to close intrinsic argument list",
                         "add matching ')'");
        }
    } else {
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "expected string, table, or '(' after intrinsic name",
                     "e.g. bind \"path\", style { ... }, or tr(\"key\", arg)");
    }

    (void)lnvl_p_finish_(P, mark, LNVL_CST_INTRINSIC, ik);
}

/* Parse `value = literal | node | value_table | intrinsic`. */
static void lnvl_p_value_(LnvlParser_ *P)
{
    LnvlTokenKind k;
    lnvl_p_eat_trivia_(P);
    k = lnvl_p_peek_(P, 0u);

    if (k == LNVL_TOK_STRING || k == LNVL_TOK_NUMBER || k == LNVL_TOK_MINUS
        || k == LNVL_TOK_KW_TRUE || k == LNVL_TOK_KW_FALSE || k == LNVL_TOK_KW_NIL) {
        lnvl_p_literal_(P);
        return;
    }
    if (k == LNVL_TOK_INTRINSIC) {
        lnvl_p_intrinsic_(P);
        return;
    }
    if (k == LNVL_TOK_LBRACE) {
        if (lnvl_p_lbrace_is_node_(P)) {
            lnvl_p_node_(P);
        } else {
            lnvl_p_value_table_(P);
        }
        return;
    }
    if (lnvl_p_is_reserved_word_(k)) {
        uint32_t mark = lnvl_p_begin_(P);
        lnvl_p_diag_(P, "LNVL2005", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "reserved keyword cannot be used as a value",
                     "quote string values (e.g. \"if\") or use true/false/nil");
        lnvl_p_bump_(P);
        (void)lnvl_p_finish_(P, mark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
        return;
    }
    {
        uint32_t mark = lnvl_p_begin_(P);
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "expected a value (literal, table, node, or intrinsic)",
                     "enum values must be quoted strings in .lnvl");
        if (k != LNVL_TOK_RBRACE && k != LNVL_TOK_SEMI && k != LNVL_TOK_COMMA
            && k != LNVL_TOK_RPAREN && k != LNVL_TOK_EOF) {
            lnvl_p_bump_(P);
        }
        (void)lnvl_p_finish_(P, mark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
    }
}

static bool lnvl_p_is_name_tok_(LnvlTokenKind k)
{
    return k == LNVL_TOK_IDENT || k == LNVL_TOK_INTRINSIC;
}

/* Parse `field = name "=" value | "[" string "]" "=" value` (caller has eaten leading trivia). */
static void lnvl_p_field_(LnvlParser_ *P)
{
    uint32_t mark = lnvl_p_begin_(P);
    LnvlTokenKind k = lnvl_p_peek_(P, 0u);

    if (k == LNVL_TOK_LBRACKET) {
        lnvl_p_bump_(P); /* '[' */
        lnvl_p_eat_trivia_(P);
        if (lnvl_p_peek_(P, 0u) == LNVL_TOK_STRING) {
            lnvl_p_literal_(P);
        } else {
            lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                         "expected string literal inside bracketed field key",
                         "write attached properties as [\"Grid.row\"] = 1");
            if (lnvl_p_peek_(P, 0u) != LNVL_TOK_RBRACKET && lnvl_p_peek_(P, 0u) != LNVL_TOK_RBRACE
                && lnvl_p_peek_(P, 0u) != LNVL_TOK_EOF) {
                lnvl_p_bump_(P);
            }
        }
        lnvl_p_eat_trivia_(P);
        if (lnvl_p_peek_(P, 0u) == LNVL_TOK_RBRACKET) {
            lnvl_p_bump_(P); /* ']' */
        } else {
            lnvl_p_diag_(P, "LNVL2002", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                         "expected ']' after bracketed field key",
                         "close the bracketed key with ']'");
        }
    } else if (lnvl_p_is_name_tok_(k)) {
        uint32_t first_off = lnvl_p_cur_offset_(P);
        uint32_t first_len = lnvl_p_cur_len_(P);
        lnvl_p_bump_(P); /* name */
        /* Detect RFC-0015 §2.1 #4 mistake: `Grid.row = 1` -> dedicated LNVL2008 diagnostic! */
        if (lnvl_p_peek_(P, 0u) == LNVL_TOK_DOT) {
            char hint_buf[160];
            char owner_seg[48];
            char prop_seg[48];
            uint32_t olen = first_len < sizeof(owner_seg) - 1u ? first_len : (uint32_t)(sizeof(owner_seg) - 1u);
            uint32_t plen = 0u;
            memcpy(owner_seg, P->src + first_off, olen);
            owner_seg[olen] = '\0';
            prop_seg[0] = '\0';

            lnvl_p_eat_trivia_(P);
            lnvl_p_bump_(P); /* '.' */
            lnvl_p_eat_trivia_(P);
            if (lnvl_p_is_name_tok_(lnvl_p_peek_(P, 0u))) {
                uint32_t poff = lnvl_p_cur_offset_(P);
                uint32_t pl = lnvl_p_cur_len_(P);
                plen = pl < sizeof(prop_seg) - 1u ? pl : (uint32_t)(sizeof(prop_seg) - 1u);
                memcpy(prop_seg, P->src + poff, plen);
                prop_seg[plen] = '\0';
                lnvl_p_bump_(P);
            }
            snprintf(hint_buf, sizeof(hint_buf),
                     "use [\"%s.%s\"] = ... for attached properties",
                     owner_seg, plen > 0u ? prop_seg : "prop");
            lnvl_p_diag_(P, "LNVL2008", LNVL_DIAG_ERROR, first_off,
                         (P->pos > 0u ? (P->tokens[P->pos - 1u].offset + P->tokens[P->pos - 1u].length) : first_off) - first_off,
                         "attached property must use bracketed string key syntax",
                         hint_buf);
        }
    } else if (lnvl_p_is_reserved_word_(k)) {
        lnvl_p_diag_(P, "LNVL2005", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "reserved keyword cannot be used as an unquoted field name",
                     "use bracketed string syntax such as [\"end\"] = ...");
        lnvl_p_bump_(P);
    }

    lnvl_p_eat_trivia_(P);
    if (lnvl_p_peek_(P, 0u) == LNVL_TOK_EQ) {
        lnvl_p_bump_(P); /* '=' */
        lnvl_p_value_(P);
    } else {
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "expected '=' in field assignment",
                     "assign a value with 'name = value'");
    }

    (void)lnvl_p_finish_(P, mark, LNVL_CST_FIELD, LNVL_INTRINSIC_NONE);
}

/* Parse `value_table = "{" , [ items ] , "}"` (caller has eaten leading trivia; starts at `{`). */
static void lnvl_p_value_table_(LnvlParser_ *P)
{
    uint32_t mark;
    uint32_t open_off = lnvl_p_cur_offset_(P);

    if (lnvl_p_try_reuse_(P, LNVL_CST_VALUE_TABLE)) return;
    if (!lnvl_p_check_limits_(P, open_off, 1u)) {
        lnvl_p_skip_balanced_error_(P);
        return;
    }

    P->depth++;
    P->node_count++;
    mark = lnvl_p_begin_(P);
    lnvl_p_bump_(P); /* '{' */

    while (!P->oom) {
        LnvlTokenKind k0;
        LnvlTokenKind k1;
        lnvl_p_eat_trivia_(P);
        k0 = lnvl_p_peek_(P, 0u);
        if (k0 == LNVL_TOK_RBRACE || k0 == LNVL_TOK_EOF) break;

        k1 = lnvl_p_peek_(P, 1u);
        if (k0 == LNVL_TOK_LBRACKET
            || (lnvl_p_is_name_tok_(k0) && (k1 == LNVL_TOK_EQ || k1 == LNVL_TOK_DOT))
            || (lnvl_p_is_reserved_word_(k0) && k1 == LNVL_TOK_EQ)) {
            lnvl_p_field_(P);
        } else {
            lnvl_p_value_(P);
        }

        lnvl_p_eat_trivia_(P);
        k0 = lnvl_p_peek_(P, 0u);
        if (k0 == LNVL_TOK_COMMA || k0 == LNVL_TOK_SEMI) {
            lnvl_p_bump_(P);
        } else if (k0 == LNVL_TOK_RBRACE || k0 == LNVL_TOK_EOF) {
            break;
        } else {
            lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                         "expected ',' or ';' or '}' after table item",
                         "separate table items with ',' or ';'");
            lnvl_p_recover_in_braces_(P);
            if (lnvl_p_peek_(P, 0u) == LNVL_TOK_COMMA || lnvl_p_peek_(P, 0u) == LNVL_TOK_SEMI) {
                lnvl_p_bump_(P);
            }
        }
    }

    lnvl_p_eat_trivia_(P);
    if (lnvl_p_peek_(P, 0u) == LNVL_TOK_RBRACE) {
        lnvl_p_bump_(P); /* '}' */
    } else {
        lnvl_p_diag_(P, "LNVL2002", LNVL_DIAG_ERROR, open_off, 1u,
                     "unclosed value table: missing '}'",
                     "add matching '}' to close the table");
    }

    (void)lnvl_p_finish_(P, mark, LNVL_CST_VALUE_TABLE, LNVL_INTRINSIC_NONE);
    P->depth--;
}

/* Parse `node = "{" , type_name , [ sep , [ elements ] ] , "}"` (caller has eaten leading trivia; starts at `{`). */
static void lnvl_p_node_(LnvlParser_ *P)
{
    uint32_t mark;
    uint32_t open_off = lnvl_p_cur_offset_(P);
    LnvlTokenKind k;

    if (lnvl_p_try_reuse_(P, LNVL_CST_NODE)) return;
    if (!lnvl_p_check_limits_(P, open_off, 1u)) {
        lnvl_p_skip_balanced_error_(P);
        return;
    }

    P->depth++;
    P->node_count++;
    mark = lnvl_p_begin_(P);

    if (lnvl_p_peek_(P, 0u) == LNVL_TOK_LBRACE) {
        lnvl_p_bump_(P); /* '{' */
    } else {
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, open_off, lnvl_p_cur_len_(P),
                     "expected '{' to start a layout node",
                     "wrap the root node in { Type; ... }");
        (void)lnvl_p_finish_(P, mark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
        P->depth--;
        return;
    }

    lnvl_p_eat_trivia_(P);
    lnvl_p_type_name_(P);

    lnvl_p_eat_trivia_(P);
    k = lnvl_p_peek_(P, 0u);
    if (k == LNVL_TOK_SEMI || k == LNVL_TOK_COMMA) {
        lnvl_p_bump_(P); /* sep after type_name */

        while (!P->oom) {
            LnvlTokenKind e0;
            LnvlTokenKind e1;
            lnvl_p_eat_trivia_(P);
            e0 = lnvl_p_peek_(P, 0u);
            if (e0 == LNVL_TOK_RBRACE || e0 == LNVL_TOK_EOF) break;

            e1 = lnvl_p_peek_(P, 1u);
            if (e0 == LNVL_TOK_LBRACE) {
                if (lnvl_p_lbrace_is_node_(P)) {
                    lnvl_p_node_(P);
                } else {
                    /* Bare value table where a child node or field was expected. */
                    lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), 1u,
                                 "expected child node or field assignment, found value table",
                                 "assign tables to a named field (e.g. padding = { 8, 12 }) or start a node with a type name");
                    lnvl_p_value_table_(P);
                }
            } else if (e0 == LNVL_TOK_LBRACKET
                       || (lnvl_p_is_name_tok_(e0) && (e1 == LNVL_TOK_EQ || e1 == LNVL_TOK_DOT))
                       || (lnvl_p_is_reserved_word_(e0) && e1 == LNVL_TOK_EQ)) {
                lnvl_p_field_(P);
            } else if (lnvl_p_is_reserved_word_(e0)) {
                uint32_t emark = lnvl_p_begin_(P);
                lnvl_p_diag_(P, "LNVL2005", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                             "unexpected reserved keyword inside node body",
                             "only field assignments and child nodes are allowed inside a node");
                lnvl_p_bump_(P);
                (void)lnvl_p_finish_(P, emark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
            } else {
                lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                             "expected field assignment ('name = value') or child node ('{ Type; ... }')",
                             "check missing '=' or separator");
                lnvl_p_recover_in_braces_(P);
            }

            lnvl_p_eat_trivia_(P);
            e0 = lnvl_p_peek_(P, 0u);
            if (e0 == LNVL_TOK_SEMI || e0 == LNVL_TOK_COMMA) {
                lnvl_p_bump_(P);
            } else if (e0 == LNVL_TOK_RBRACE || e0 == LNVL_TOK_EOF) {
                break;
            } else {
                lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                             "expected ';' or ',' or '}' after node element",
                             "separate node elements with ';' or ','");
                lnvl_p_recover_in_braces_(P);
                if (lnvl_p_peek_(P, 0u) == LNVL_TOK_SEMI || lnvl_p_peek_(P, 0u) == LNVL_TOK_COMMA) {
                    lnvl_p_bump_(P);
                }
            }
        }
    } else if (k != LNVL_TOK_RBRACE && k != LNVL_TOK_EOF) {
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "expected ';', ',', or '}' after node type name",
                     "separate the type name from properties with ';'");
        lnvl_p_recover_in_braces_(P);
        /* Still allow parsing remaining elements if a separator followed the error. */
        if (lnvl_p_peek_(P, 0u) == LNVL_TOK_SEMI || lnvl_p_peek_(P, 0u) == LNVL_TOK_COMMA) {
            lnvl_p_bump_(P);
            while (!P->oom) {
                LnvlTokenKind e0;
                lnvl_p_eat_trivia_(P);
                e0 = lnvl_p_peek_(P, 0u);
                if (e0 == LNVL_TOK_RBRACE || e0 == LNVL_TOK_EOF) break;
                if (e0 == LNVL_TOK_LBRACE && lnvl_p_lbrace_is_node_(P)) {
                    lnvl_p_node_(P);
                } else if (e0 == LNVL_TOK_LBRACKET || lnvl_p_is_name_tok_(e0)) {
                    lnvl_p_field_(P);
                } else {
                    lnvl_p_recover_in_braces_(P);
                }
                lnvl_p_eat_trivia_(P);
                if (lnvl_p_peek_(P, 0u) == LNVL_TOK_SEMI || lnvl_p_peek_(P, 0u) == LNVL_TOK_COMMA) {
                    lnvl_p_bump_(P);
                } else {
                    break;
                }
            }
        }
    }

    lnvl_p_eat_trivia_(P);
    if (lnvl_p_peek_(P, 0u) == LNVL_TOK_RBRACE) {
        lnvl_p_bump_(P); /* '}' */
    } else {
        lnvl_p_diag_(P, "LNVL2002", LNVL_DIAG_ERROR, open_off, 1u,
                     "unclosed layout node: missing '}'",
                     "add matching '}' to close the node");
    }

    (void)lnvl_p_finish_(P, mark, LNVL_CST_NODE, LNVL_INTRINSIC_NONE);
    P->depth--;
}

/* Parse `document = [ bom ] , [ version_pragma ] , [ "return" ] , node , [ ";" ]`. */
static const LnvlGreenNode *lnvl_p_document_(LnvlParser_ *P, bool has_version_pragma)
{
    uint32_t mark = lnvl_p_begin_(P);
    LnvlTokenKind k;

    if (!has_version_pragma && P->src_len > 0u) {
        lnvl_p_diag_(P, "LNVL6001", LNVL_DIAG_INFO, 0u, 0u,
                     "missing version pragma on line 1 (defaulting to v1)",
                     "add '--! lnvl 1' on line 1");
    }

    lnvl_p_eat_trivia_(P);
    if (lnvl_p_peek_(P, 0u) == LNVL_TOK_KW_RETURN) {
        lnvl_p_bump_(P); /* optional 'return' */
        lnvl_p_eat_trivia_(P);
    }

    k = lnvl_p_peek_(P, 0u);
    if (k == LNVL_TOK_LBRACE) {
        lnvl_p_node_(P);
    } else if (k == LNVL_TOK_EOF) {
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, P->src_len, 0u,
                     "empty layout document: expected a root node",
                     "start the document with { Window; ... } or another root node");
    } else if (lnvl_p_is_reserved_word_(k)) {
        uint32_t emark = lnvl_p_begin_(P);
        lnvl_p_diag_(P, "LNVL2005", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "unexpected reserved keyword at top level",
                     "a .lnvl document must consist of a single root node");
        while (P->pos < P->token_count && !P->oom) lnvl_p_bump_(P);
        (void)lnvl_p_finish_(P, emark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
    } else {
        uint32_t emark = lnvl_p_begin_(P);
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "expected '{' to begin root layout node",
                     "a .lnvl document must start with a single root node");
        while (P->pos < P->token_count && !P->oom) lnvl_p_bump_(P);
        (void)lnvl_p_finish_(P, emark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
    }

    lnvl_p_eat_trivia_(P);
    if (lnvl_p_peek_(P, 0u) == LNVL_TOK_SEMI) {
        lnvl_p_bump_(P); /* optional trailing ';' */
        lnvl_p_eat_trivia_(P);
    }

    /* Any trailing non-trivia tokens after the root node are a syntax error (wrapped losslessly). */
    if (lnvl_p_peek_(P, 0u) != LNVL_TOK_EOF) {
        uint32_t emark = lnvl_p_begin_(P);
        lnvl_p_diag_(P, "LNVL2001", LNVL_DIAG_ERROR, lnvl_p_cur_offset_(P), lnvl_p_cur_len_(P),
                     "unexpected tokens after root layout node",
                     "a .lnvl document may contain only one root node");
        while (P->pos < P->token_count && !P->oom) {
            lnvl_p_bump_(P);
        }
        (void)lnvl_p_finish_(P, emark, LNVL_CST_ERROR, LNVL_INTRINSIC_NONE);
    }

    /* Consume any trailing trivia so 100% of tokens are in the green tree. */
    while (P->pos < P->token_count && !P->oom) {
        lnvl_p_bump_(P);
    }

    return lnvl_p_finish_(P, mark, LNVL_CST_DOCUMENT, LNVL_INTRINSIC_NONE);
}

/* ==== Core Assembly Helper (shared by full & incremental parse) ============================== */

static LnvResult lnvl_finish_cst_(const LnvAllocator *alloc,
                                  LnvlGreenStore_ *store,
                                  const LnvlCst *shared_old_cst,
                                  LnvlParseFlags flags,
                                  LnvlLexResult *lex,
                                  const LnvlReuseTable_ *reuse,
                                  LnvlCst **out_cst,
                                  uint32_t *out_reused_nodes)
{
    LnvlParser_ P;
    LnvlCst *cst;
    uint32_t i;
    LnvResult r;

    memset(&P, 0, sizeof(P));
    P.alloc = alloc;
    P.store = store;
    P.src = store->source_copy;
    P.src_len = (uint32_t)store->source_len;
    P.flags = flags;
    P.tokens = lex->tokens;
    P.token_count = lex->count;
    P.reuse = reuse;

    /* Copy lexer diagnostics into parser's diagnostic list. */
    if (lex->diag_count > 0u) {
        size_t db = (size_t)lex->diag_count * sizeof(LnvlDiag);
        P.diags = (LnvlDiag *)lnv_alloc(alloc, db, LNV_ALIGNOF(LnvlDiag));
        if (P.diags == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(P.diags, lex->diags, db);
        P.diag_count = lex->diag_count;
        P.diag_cap = lex->diag_count;
    }

    {
        const LnvlGreenNode *root = lnvl_p_document_(&P, lex->has_version_pragma);
        if (P.child_stack != NULL) {
            lnv_free(alloc, (void *)P.child_stack,
                     (size_t)P.child_cap * sizeof(const LnvlGreenNode *),
                     LNV_ALIGNOF(const LnvlGreenNode *));
            P.child_stack = NULL;
        }
        if (P.oom || root == NULL) {
            if (P.diags != NULL) lnv_free(alloc, P.diags, (size_t)P.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
            return LNV_ERR_OUT_OF_MEMORY;
        }

        cst = (LnvlCst *)lnv_alloc(alloc, sizeof(LnvlCst), LNV_ALIGNOF(LnvlCst));
        if (cst == NULL) {
            if (P.diags != NULL) lnv_free(alloc, P.diags, (size_t)P.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(cst, 0, sizeof(*cst));
        cst->alloc = alloc;
        cst->flags = flags;
        cst->stores[0] = store;
        cst->store_count = 1u;
        lnvl_green_store_retain_(store);

        /* Retain shared ancestor green stores if any green nodes were reused. */
        if (shared_old_cst != NULL && P.reused_green_nodes > 0u) {
            for (i = 0u; i < shared_old_cst->store_count && cst->store_count < LNVL_MAX_STORES_PER_CST; i++) {
                cst->stores[cst->store_count++] = shared_old_cst->stores[i];
                lnvl_green_store_retain_(shared_old_cst->stores[i]);
            }
        }

        cst->root = root;
        cst->source = store->source_copy;
        cst->source_len = (uint32_t)store->source_len;
        cst->version_major = lex->has_version_pragma ? lex->version_major : 1u;
        cst->has_version_pragma = lex->has_version_pragma;

        /* Transfer token stream ownership from lex to cst. */
        cst->tokens = lex->tokens;
        cst->token_count = lex->count;
        lex->tokens = NULL;
        lex->count = 0u;

        /* Compact diagnostics to exact size. */
        if (P.diag_count > 0u) {
            size_t exact = (size_t)P.diag_count * sizeof(LnvlDiag);
            cst->diags = (LnvlDiag *)lnv_alloc(alloc, exact, LNV_ALIGNOF(LnvlDiag));
            if (cst->diags == NULL) {
                lnv_free(alloc, P.diags, (size_t)P.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
                lnvl_cst_destroy(cst);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(cst->diags, P.diags, exact);
            cst->diag_count = P.diag_count;
            lnv_free(alloc, P.diags, (size_t)P.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
        } else if (P.diags != NULL) {
            lnv_free(alloc, P.diags, (size_t)P.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
        }
    }

    r = lnvl_build_line_table_(alloc, cst->source, cst->source_len, &cst->line_starts, &cst->line_count);
    if (r != LNV_OK) {
        lnvl_cst_destroy(cst);
        return r;
    }

    for (i = 0u; i < cst->diag_count; i++) {
        LnvlDiag *d = &cst->diags[i];
        uint32_t end_off = d->offset + d->length;
        if (end_off > cst->source_len) end_off = cst->source_len;
        lnvl_resolve_line_col_(cst->line_starts, cst->line_count, d->offset, &d->start_line, &d->start_col);
        lnvl_resolve_line_col_(cst->line_starts, cst->line_count, end_off, &d->end_line, &d->end_col);
        if (d->severity == LNVL_DIAG_ERROR) {
            cst->has_errors = true;
        }
    }

    r = lnvl_build_red_table_(cst);
    if (r != LNV_OK) {
        lnvl_cst_destroy(cst);
        return r;
    }

    if (out_reused_nodes != NULL) *out_reused_nodes = P.reused_green_nodes;
    *out_cst = cst;
    return LNV_OK;
}

/* ==== Public Full Parse ====================================================================== */

LnvResult lnvl_parse(const LnvAllocator *alloc, const char *src, size_t len,
                     LnvlParseFlags flags, LnvlCst **out_cst)
{
    LnvlGreenStore_ *store;
    LnvlLexResult lex;
    LnvResult r;

    if (out_cst != NULL) *out_cst = NULL;
    if (alloc == NULL || out_cst == NULL || (len > 0u && src == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (len > (size_t)LNVL_MAX_FILE_BYTES) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    store = lnvl_green_store_create_(alloc, src, len);
    if (store == NULL) return LNV_ERR_OUT_OF_MEMORY;

    r = lnvl_lex(alloc, store->source_copy, store->source_len, &lex);
    if (r != LNV_OK) {
        lnvl_green_store_release_(store);
        return r;
    }

    r = lnvl_finish_cst_(alloc, store, NULL, flags, &lex, NULL, out_cst, NULL);
    lnvl_lex_result_destroy(alloc, &lex);
    lnvl_green_store_release_(store);
    return r;
}

/* ==== Incremental Subtree Collector & Incremental Reparse ==================================== */

static bool lnvl_green_subtree_clean_and_count_(const LnvlGreenNode *g, uint32_t *io_nodes)
{
    uint32_t i;
    if (g == NULL) return false;
    if (g->kind == LNVL_CST_ERROR) return false;
    if (g->kind == LNVL_CST_TOKEN) {
        return (g->token_flags & LNVL_TOK_FLAG_ERROR) == 0u;
    }
    if (g->kind == LNVL_CST_NODE || g->kind == LNVL_CST_VALUE_TABLE) {
        (*io_nodes)++;
    }
    for (i = 0u; i < g->child_count; i++) {
        if (!lnvl_green_subtree_clean_and_count_(g->children[i], io_nodes)) {
            return false;
        }
    }
    return true;
}

static bool lnvl_reuse_push_(const LnvAllocator *alloc, LnvlReuseTable_ *tbl,
                             uint32_t new_off, uint32_t len, uint32_t sub_nodes, const LnvlGreenNode *g)
{
    if (tbl->count == tbl->cap) {
        uint32_t nc = tbl->cap == 0u ? 64u : tbl->cap * 2u;
        size_t ob, nb;
        LnvlReuseEntry_ *na;
        if (nc < tbl->cap
            || lnv_mul_overflow_size((size_t)tbl->cap, sizeof(LnvlReuseEntry_), &ob)
            || lnv_mul_overflow_size((size_t)nc, sizeof(LnvlReuseEntry_), &nb)) {
            return false;
        }
        na = (LnvlReuseEntry_ *)lnv_realloc(alloc, tbl->entries, ob, nb, LNV_ALIGNOF(LnvlReuseEntry_));
        if (na == NULL) return false;
        tbl->entries = na;
        tbl->cap = nc;
    }
    tbl->entries[tbl->count].new_offset = new_off;
    tbl->entries[tbl->count].text_len = len;
    tbl->entries[tbl->count].subtree_nodes = sub_nodes;
    tbl->entries[tbl->count].green = g;
    tbl->count++;
    return true;
}

static int lnvl_cmp_u32_(const void *a, const void *b)
{
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va > vb) - (va < vb);
}

static bool lnvl_has_diag_in_range_(const uint32_t *sorted_offs, uint32_t count,
                                    uint32_t start, uint32_t end)
{
    uint32_t lo = 0u;
    uint32_t hi = count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (sorted_offs[mid] < start) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo < count && sorted_offs[lo] < end;
}

static void lnvl_collect_reusable_(const LnvAllocator *alloc, const LnvlCst *old_cst,
                                   uint32_t edit_start, uint32_t edit_old_end, int64_t delta,
                                   LnvlReuseTable_ *tbl)
{
    uint32_t i;
    uint32_t diag_offs[LNVL_MAX_DIAGNOSTICS];
    uint32_t dcount = old_cst->diag_count;

    /* If the old parse saturated LNVL_MAX_DIAGNOSTICS, some diagnostics in later subtrees
     * may have been truncated, so we cannot safely tell which subtrees were diagnostic-free. */
    if (dcount >= LNVL_MAX_DIAGNOSTICS) {
        return;
    }
    if (dcount > 0u) {
        for (i = 0u; i < dcount; i++) {
            diag_offs[i] = old_cst->diags[i].offset;
        }
        if (dcount > 1u) {
            qsort(diag_offs, (size_t)dcount, sizeof(uint32_t), lnvl_cmp_u32_);
        }
    }

    /* Red entries are already in pre-order (strictly non-decreasing offset!). */
    for (i = 0u; i < old_cst->red_count; i++) {
        const LnvlRedEntry_ *re = &old_cst->red_entries[i];
        const LnvlGreenNode *g = re->green;
        uint32_t s = re->offset;
        uint32_t e = s + g->text_len;
        uint32_t new_off;
        uint32_t sub_nodes = 0u;

        if (g->kind != LNVL_CST_NODE && g->kind != LNVL_CST_VALUE_TABLE) continue;
        if (g->child_count < 2u) continue;
        if (g->children[0]->kind != LNVL_CST_TOKEN || g->children[0]->token_kind != LNVL_TOK_LBRACE) continue;
        if (g->children[g->child_count - 1u]->kind != LNVL_CST_TOKEN
            || g->children[g->child_count - 1u]->token_kind != LNVL_TOK_RBRACE) {
            continue;
        }

        if (e <= edit_start) {
            new_off = s;
        } else if (s >= edit_old_end) {
            new_off = (uint32_t)((int64_t)s + delta);
        } else {
            continue; /* overlaps edit */
        }

        /* Must not reuse any subtree containing an old diagnostic (some diagnostics such as
         * LNVL2001 missing type name do not emit an ERROR CST node). */
        if (dcount > 0u && lnvl_has_diag_in_range_(diag_offs, dcount, s, e)) continue;

        /* Must not duplicate an offset already recorded (outermost clean node wins). */
        if (tbl->count > 0u && tbl->entries[tbl->count - 1u].new_offset == new_off) continue;
        if (!lnvl_green_subtree_clean_and_count_(g, &sub_nodes)) continue;
        if (!lnvl_reuse_push_(alloc, tbl, new_off, g->text_len, sub_nodes, g)) break;
    }
}

/* Safe-point incremental lexing: reuse clean line-boundary prefix & suffix tokens around edit. */
static LnvResult lnvl_lex_incremental_(const LnvAllocator *alloc,
                                       const LnvlCst *old_cst,
                                       const char *new_src,
                                       uint32_t new_len,
                                       uint32_t edit_start,
                                       uint32_t edit_old_end,
                                       int64_t delta,
                                       LnvlLexResult *out,
                                       uint32_t *out_reused_prefix,
                                       uint32_t *out_reused_suffix)
{
    uint32_t prefix_toks = 0u;
    uint32_t lex_start_off = 0u;
    uint32_t suffix_old_idx = old_cst->token_count;
    uint32_t lex_end_off = new_len;
    uint32_t i;
    LnvlLexResult mid;
    LnvResult r;

    *out_reused_prefix = 0u;
    *out_reused_suffix = 0u;

    /* Fall back to full lex if old document had lexer errors or edit touches line 1 (BOM / pragma). */
    if (old_cst->has_errors || old_cst->token_count == 0u || edit_start == 0u) {
        return lnvl_lex(alloc, new_src, (size_t)new_len, out);
    }

    /* Find the latest safe line-start token strictly before edit_start (must be AFTER line 1). */
    {
        bool past_line1 = false;
        for (i = 0u; i < old_cst->token_count; i++) {
            const LnvlToken *t = &old_cst->tokens[i];
            if (t->offset + t->length > edit_start) break;
            if (t->kind == LNVL_TOK_NEWLINE) {
                uint32_t after = t->offset + t->length;
                /* Do not split between a standalone '\r' in the prefix and a newly inserted '\n'
                 * at `after`: full lex merges them into a single CRLF LNVL_TOK_NEWLINE token. */
                if (after > 0u && after < new_len && new_src[after - 1u] == '\r' && new_src[after] == '\n') {
                    continue;
                }
                past_line1 = true;
                /* The token right after a NEWLINE is guaranteed outside any multi-line string/comment. */
                prefix_toks = i + 1u;
                lex_start_off = after;
            }
        }
        if (!past_line1) {
            prefix_toks = 0u;
            lex_start_off = 0u;
        }
    }

    /* Find the earliest safe line-start token strictly after edit_old_end. */
    {
        for (i = prefix_toks; i < old_cst->token_count; i++) {
            const LnvlToken *t = &old_cst->tokens[i];
            if (t->offset >= edit_old_end && t->kind == LNVL_TOK_NEWLINE && i + 1u < old_cst->token_count) {
                /* Only safe to splice suffix if new_src also has a matching newline right before it. */
                uint32_t cand_old_off = t->offset + t->length;
                uint32_t cand_new_off = (uint32_t)((int64_t)cand_old_off + delta);
                if (cand_new_off >= lex_start_off && cand_new_off <= new_len) {
                    suffix_old_idx = i + 1u;
                    lex_end_off = cand_new_off;
                    break;
                }
            }
        }
    }

    /* Lex ONLY [lex_start_off, lex_end_off). If the middle slice ends inside an unclosed long
     * string/comment (LNVL1002), fall back to lexing through EOF so multi-line constructs stay exact. */
    r = lnvl_lex_range_(alloc, new_src, new_len, lex_start_off, lex_end_off, lex_start_off == 0u, &mid);
    if (r != LNV_OK) return r;

    if (mid.diag_count > 0u && lex_end_off < new_len) {
        /* Middle edit may have opened a long string/comment spanning into suffix; re-lex to EOF. */
        lnvl_lex_result_destroy(alloc, &mid);
        suffix_old_idx = old_cst->token_count;
        lex_end_off = new_len;
        r = lnvl_lex_range_(alloc, new_src, new_len, lex_start_off, lex_end_off, lex_start_off == 0u, &mid);
        if (r != LNV_OK) return r;
    }

    /* Combine prefix + mid + shifted suffix. */
    {
        uint32_t suffix_cnt = old_cst->token_count - suffix_old_idx;
        uint32_t total = prefix_toks + mid.count + suffix_cnt;
        size_t tbytes;
        LnvlToken *all;

        memset(out, 0, sizeof(*out));
        if (total > 0u) {
            if (lnv_mul_overflow_size((size_t)total, sizeof(LnvlToken), &tbytes)) {
                lnvl_lex_result_destroy(alloc, &mid);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            all = (LnvlToken *)lnv_alloc(alloc, tbytes, LNV_ALIGNOF(LnvlToken));
            if (all == NULL) {
                lnvl_lex_result_destroy(alloc, &mid);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (prefix_toks > 0u) {
                memcpy(all, old_cst->tokens, (size_t)prefix_toks * sizeof(LnvlToken));
            }
            if (mid.count > 0u) {
                memcpy(all + prefix_toks, mid.tokens, (size_t)mid.count * sizeof(LnvlToken));
            }
            for (i = 0u; i < suffix_cnt; i++) {
                LnvlToken t = old_cst->tokens[suffix_old_idx + i];
                t.offset = (uint32_t)((int64_t)t.offset + delta);
                all[prefix_toks + mid.count + i] = t;
            }
            out->tokens = all;
            out->count = total;
        }

        /* Transfer middle diagnostics (prefix & suffix were error-free since !old_cst->has_errors). */
        out->diags = mid.diags;
        out->diag_count = mid.diag_count;
        mid.diags = NULL;
        mid.diag_count = 0u;

        if (lex_start_off == 0u) {
            out->has_version_pragma = mid.has_version_pragma;
            out->version_major = mid.version_major;
        } else {
            out->has_version_pragma = old_cst->has_version_pragma;
            out->version_major = old_cst->version_major;
        }

        lnvl_lex_result_destroy(alloc, &mid);
        *out_reused_prefix = prefix_toks;
        *out_reused_suffix = suffix_cnt;
        return LNV_OK;
    }
}

LnvResult lnvl_parse_incremental(const LnvlCst *old_cst, const LnvlTextEdit *edit,
                                 LnvlParseFlags flags, LnvlCst **out_new_cst,
                                 LnvlIncrementalStats *out_stats)
{
    const LnvAllocator *alloc;
    uint32_t old_len;
    size_t new_len_sz;
    uint32_t new_len;
    int64_t delta;
    LnvlGreenStore_ *store;
    LnvlLexResult lex;
    LnvlReuseTable_ reuse;
    uint32_t reused_prefix = 0u;
    uint32_t reused_suffix = 0u;
    uint32_t reused_nodes = 0u;
    bool can_share_stores;
    LnvResult r;

    if (out_new_cst != NULL) *out_new_cst = NULL;
    if (out_stats != NULL) memset(out_stats, 0, sizeof(*out_stats));
    if (old_cst == NULL || edit == NULL || out_new_cst == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (edit->new_len > 0u && edit->new_text == NULL) return LNV_ERR_INVALID_ARGUMENT;

    old_len = old_cst->source_len;
    if (edit->offset > old_len || edit->old_len > old_len - edit->offset) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    new_len_sz = (size_t)(old_len - edit->old_len) + (size_t)edit->new_len;
    if (new_len_sz > (size_t)LNVL_MAX_FILE_BYTES) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    new_len = (uint32_t)new_len_sz;
    delta = (int64_t)edit->new_len - (int64_t)edit->old_len;
    alloc = old_cst->alloc;

    /* Create new green store and materialize edited source buffer in-place. */
    store = lnvl_green_store_create_(alloc, NULL, new_len_sz);
    if (store == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (edit->offset > 0u) {
        memcpy(store->source_copy, old_cst->source, (size_t)edit->offset);
    }
    if (edit->new_len > 0u) {
        memcpy(store->source_copy + edit->offset, edit->new_text, (size_t)edit->new_len);
    }
    {
        uint32_t tail_off = edit->offset + edit->old_len;
        uint32_t tail_len = old_len - tail_off;
        if (tail_len > 0u) {
            memcpy(store->source_copy + edit->offset + edit->new_len,
                   old_cst->source + tail_off, (size_t)tail_len);
        }
    }

    r = lnvl_lex_incremental_(alloc, old_cst, store->source_copy, new_len,
                              edit->offset, edit->offset + edit->old_len, delta,
                              &lex, &reused_prefix, &reused_suffix);
    if (r != LNV_OK) {
        lnvl_green_store_release_(store);
        return r;
    }

    memset(&reuse, 0, sizeof(reuse));
    can_share_stores = (old_cst->flags == flags)
                    && (old_cst->store_count < LNVL_MAX_STORES_PER_CST);
    if (can_share_stores) {
        lnvl_collect_reusable_(alloc, old_cst, edit->offset, edit->offset + edit->old_len, delta, &reuse);
    }

    r = lnvl_finish_cst_(alloc, store, can_share_stores ? old_cst : NULL, flags,
                         &lex, reuse.count > 0u ? &reuse : NULL, out_new_cst, &reused_nodes);

    if (reuse.entries != NULL) {
        lnv_free(alloc, reuse.entries, (size_t)reuse.cap * sizeof(LnvlReuseEntry_), LNV_ALIGNOF(LnvlReuseEntry_));
    }
    lnvl_lex_result_destroy(alloc, &lex);
    lnvl_green_store_release_(store);

    if (r == LNV_OK && out_stats != NULL) {
        out_stats->lex_reused_prefix_tokens = reused_prefix;
        out_stats->lex_reused_suffix_tokens = reused_suffix;
        out_stats->cst_reused_green_nodes = reused_nodes;
    }
    return r;
}

void lnvl_cst_destroy(LnvlCst *cst)
{
    const LnvAllocator *alloc;
    uint32_t i;
    if (cst == NULL) return;
    alloc = cst->alloc;

    if (cst->red_entries != NULL) {
        lnv_free(alloc, cst->red_entries, (size_t)cst->red_count * sizeof(LnvlRedEntry_),
                 LNV_ALIGNOF(LnvlRedEntry_));
    }
    if (cst->line_starts != NULL) {
        lnv_free(alloc, cst->line_starts, (size_t)cst->line_count * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
    }
    if (cst->diags != NULL) {
        lnv_free(alloc, cst->diags, (size_t)cst->diag_count * sizeof(LnvlDiag),
                 LNV_ALIGNOF(LnvlDiag));
    }
    if (cst->tokens != NULL) {
        lnv_free(alloc, cst->tokens, (size_t)cst->token_count * sizeof(LnvlToken),
                 LNV_ALIGNOF(LnvlToken));
    }
    for (i = 0u; i < cst->store_count; i++) {
        lnvl_green_store_release_(cst->stores[i]);
    }
    lnv_free(alloc, cst, sizeof(LnvlCst), LNV_ALIGNOF(LnvlCst));
}
