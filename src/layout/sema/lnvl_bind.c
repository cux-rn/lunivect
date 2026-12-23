/*
 * Lunivect Layout Sema - binding expression sub-parser, bytecode compiler,
 * static verifier, and locale-independent numeric formatting (T3-LAY-02, RFC-0015 §3).
 * SPDX-License-Identifier: MIT
 */
#include "lnvl_bind.h"
#include "../syntax/lnvl_syntax.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Locale-independent `fmt` double formatting (RFC-0015 §3.2, PR #112 note) =============== */

bool lnvl_bind_format_double(double value, char *out_buf, size_t cap, size_t *out_len)
{
    char tmp[64];
    size_t n = 0u;
    size_t i, w = 0u;
    if (out_buf == NULL || cap < 2u) return false;
    if (!isfinite(value)) return false;
    if (value == 0.0) value = 0.0; /* canonicalize -0.0 -> 0.0 */

    if (lnv_format_f64(value, 14, tmp, sizeof(tmp), &n) != LNV_OK || n == 0u || n >= sizeof(tmp)) {
        return false;
    }

    /* Copy while forcing '.' decimal separator, lowercase 'e', and stripping leading '0' from
     * 3-digit CRT exponents (e.g., MSVC "1e+021" -> "1e+21", "1e-007" -> "1e-07"). */
    i = 0u;
    while (i < n) {
        char c = tmp[i];
        if (c == ',') c = '.';
        if (c == 'E') c = 'e';
        if (w + 1u >= cap) return false;
        out_buf[w++] = c;
        i++;
        if (c == 'e' && i < n) {
            if (tmp[i] == '+' || tmp[i] == '-') {
                if (w + 1u >= cap) return false;
                out_buf[w++] = tmp[i++];
            }
            /* Count exponent digits. */
            {
                size_t dstart = i;
                while (i < n && tmp[i] >= '0' && tmp[i] <= '9') i++;
                {
                    size_t dlen = i - dstart;
                    /* Strip leading zeros while keeping at least 2 exponent digits (RFC-0015 §3.2). */
                    while (dlen > 2u && tmp[dstart] == '0') {
                        dstart++;
                        dlen--;
                    }
                    if (w + dlen >= cap) return false;
                    memcpy(out_buf + w, tmp + dstart, dlen);
                    w += dlen;
                }
            }
        }
    }
    out_buf[w] = '\0';
    if (out_len != NULL) *out_len = w;
    return true;
}

/* ==== Model Path Validator (RFC-0015 §2.6) =================================================== */

static bool b_is_ident_start_(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool b_is_ident_cont_(unsigned char c)
{
    return b_is_ident_start_(c) || (c >= '0' && c <= '9');
}

bool lnvl_bind_validate_path(const char *path, size_t len)
{
    size_t i = 0u;
    uint32_t segs = 0u;
    if (path == NULL || len == 0u || len > LNVL_BIND_MAX_PATH_BYTES) return false;
    if (!b_is_ident_start_((unsigned char)path[0])) return false;
    while (i < len && b_is_ident_cont_((unsigned char)path[i])) i++;
    segs = 1u;

    while (i < len) {
        if (segs >= LNVL_BIND_MAX_PATH_SEGS) return false;
        if (path[i] == '.') {
            i++;
            if (i >= len || !b_is_ident_start_((unsigned char)path[i])) return false;
            while (i < len && b_is_ident_cont_((unsigned char)path[i])) i++;
            segs++;
        } else if (path[i] == '[') {
            uint64_t val = 0u;
            size_t dstart;
            i++;
            if (i >= len || path[i] < '0' || path[i] > '9') return false;
            dstart = i;
            if (path[i] == '0') {
                i++;
                if (i < len && path[i] >= '0' && path[i] <= '9') return false; /* reject [01] */
            } else {
                while (i < len && path[i] >= '0' && path[i] <= '9') {
                    val = val * 10u + (uint64_t)(path[i] - '0');
                    if (val > (uint64_t)INT32_MAX) return false;
                    i++;
                }
            }
            if (i == dstart || i >= len || path[i] != ']') return false;
            i++;
            segs++;
        } else {
            return false;
        }
    }
    return true;
}

/* ==== Expression Lexer ======================================================================= */

typedef enum BTokKind_ {
    BT_EOF = 0,
    BT_IDENT,
    BT_INT,
    BT_FLOAT,
    BT_STRING,
    BT_TRUE,
    BT_FALSE,
    BT_NIL,
    BT_AND,
    BT_OR,
    BT_NOT,
    BT_PARAM,
    BT_LPAREN,
    BT_RPAREN,
    BT_LBRACKET,
    BT_RBRACKET,
    BT_DOT,
    BT_DOTDOT,
    BT_COMMA,
    BT_PLUS,
    BT_MINUS,
    BT_STAR,
    BT_SLASH,
    BT_PERCENT,
    BT_EQEQ,
    BT_TILDE_EQ,
    BT_LT,
    BT_LE,
    BT_GT,
    BT_GE,
    BT_ERR
} BTokKind_;

typedef struct BTok_ {
    BTokKind_ kind;
    uint32_t  off;
    uint32_t  len;
} BTok_;

/* ==== Expression AST ========================================================================= */

typedef enum BAstKind_ {
    BA_NULL = 0,
    BA_BOOL,
    BA_I64,
    BA_F64,
    BA_STR,
    BA_IDENT,
    BA_INDEX_KW,   /* `index` inside Repeat */
    BA_PARAM,      /* `param.<ident>` inside Component */
    BA_MEMBER,     /* base.field */
    BA_SUBSCRIPT,  /* base[expr] */
    BA_UNARY_NOT,
    BA_UNARY_NEG,
    BA_BINARY,
    BA_CALL
} BAstKind_;

typedef struct BAstNode_ {
    BAstKind_ kind;
    BTokKind_ op;         /* for BA_BINARY */
    uint32_t  off;
    uint32_t  len;
    bool      bval;
    int64_t   i64val;
    double    f64val;
    uint32_t  str_idx;    /* index into compiler string pool */
    uint16_t  param_slot; /* for BA_PARAM */
    uint8_t   fn_id;      /* for BA_CALL */
    uint32_t  lhs;        /* child index or first arg */
    uint32_t  rhs;        /* second child */
    uint32_t  args[17];   /* for BA_CALL (max 17 args for fmt) */
    uint8_t   argc;
} BAstNode_;

/* ==== Compiler State ========================================================================= */

typedef struct BCompiler_ {
    const LnvAllocator        *alloc;
    const char                *src;
    uint32_t                   src_len;
    const LnvlBindCompileOpts *opts;

    BTok_     *toks;
    uint32_t   tok_cnt;
    uint32_t   tok_cap;
    uint32_t   pos;
    BTok_      tok_inline[32];

    BAstNode_ *ast;
    uint32_t   ast_cnt;
    uint32_t   ast_cap;
    BAstNode_  ast_inline[32];

    /* Output pools */
    uint8_t    code[LNVL_BIND_MAX_BYTECODE];
    uint32_t   code_len;

    int64_t   *i64s;
    uint32_t   i64_cnt;
    uint32_t   i64_cap;

    double    *f64s;
    uint32_t   f64_cnt;
    uint32_t   f64_cap;

    char     **strs;
    uint32_t  *str_lens;
    uint32_t   str_cnt;
    uint32_t   str_cap;
    uint32_t  *str_hash;     /* open-addressing hash table: 0 = empty, else str_idx + 1 */
    uint32_t   str_hash_cap; /* power of 2 */
    uint32_t   str_hash_inline[32];

    char     **deps;
    uint32_t   dep_cnt;
    uint32_t   dep_cap;

    bool       uses_repeat_item;
    bool       uses_repeat_index;

    LnvResult  err_res;
    LnvlBindError err;
    bool       has_err;
} BCompiler_;

static void bc_set_err_(BCompiler_ *C, LnvResult res, const char *code,
                        uint32_t off, uint32_t len, const char *msg, const char *hint)
{
    if (C->has_err) return;
    C->has_err = true;
    C->err_res = res;
    snprintf(C->err.code, sizeof(C->err.code), "%s", code);
    C->err.rel_offset = off;
    C->err.rel_length = len;
    snprintf(C->err.message, sizeof(C->err.message), "%s", msg);
    snprintf(C->err.hint, sizeof(C->err.hint), "%s", hint != NULL ? hint : "");
}

static bool bc_push_tok_(BCompiler_ *C, BTokKind_ kind, uint32_t off, uint32_t len)
{
    if (C->tok_cnt == C->tok_cap) {
        uint32_t nc = C->tok_cap == 0u ? 64u : C->tok_cap * 2u;
        BTok_ *nb;
        if (C->toks == C->tok_inline) {
            nb = (BTok_ *)lnv_alloc(C->alloc, (size_t)nc * sizeof(BTok_), LNV_ALIGNOF(BTok_));
            if (nb != NULL && C->tok_cnt > 0u) memcpy(nb, C->tok_inline, (size_t)C->tok_cnt * sizeof(BTok_));
        } else {
            nb = (BTok_ *)lnv_realloc(C->alloc, C->toks,
                                      (size_t)C->tok_cap * sizeof(BTok_),
                                      (size_t)nc * sizeof(BTok_), LNV_ALIGNOF(BTok_));
        }
        if (nb == NULL) {
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", off, len, "out of memory lexing binding", NULL);
            return false;
        }
        C->toks = nb;
        C->tok_cap = nc;
    }
    C->toks[C->tok_cnt].kind = kind;
    C->toks[C->tok_cnt].off = off;
    C->toks[C->tok_cnt].len = len;
    C->tok_cnt++;
    return true;
}

static uint64_t bc_fnv1a_(const char *s, uint32_t len)
{
    uint64_t h = 0xCBF29CE484222325ULL;
    uint32_t i;
    for (i = 0u; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 0x100000001B3ULL;
    }
    return h;
}

static bool bc_str_hash_grow_(BCompiler_ *C)
{
    uint32_t nc = C->str_hash_cap == 0u ? 32u : C->str_hash_cap * 2u;
    uint32_t *nb = (uint32_t *)lnv_alloc(C->alloc, (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    uint32_t i, mask = nc - 1u;
    if (nb == NULL) {
        bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
        return false;
    }
    memset(nb, 0, (size_t)nc * sizeof(uint32_t));
    for (i = 0u; i < C->str_cnt; i++) {
        uint64_t h = bc_fnv1a_(C->strs[i], C->str_lens[i]);
        uint32_t slot = (uint32_t)(h & mask);
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = i + 1u;
    }
    if (C->str_hash != NULL && C->str_hash != C->str_hash_inline) {
        lnv_free(C->alloc, C->str_hash, (size_t)C->str_hash_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    C->str_hash = nb;
    C->str_hash_cap = nc;
    return true;
}

static bool bc_add_str_(BCompiler_ *C, const char *s, uint32_t len, uint32_t *out_idx)
{
    uint64_t h;
    uint32_t mask, slot;
    if (len > LNVL_BIND_MAX_STRING_BYTES) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", 0u, 0u,
                    "binding string literal exceeds 64 KiB limit", NULL);
        return false;
    }
    if (C->str_hash_cap == 0u || (C->str_cnt + 1u) * 2u >= C->str_hash_cap) {
        if (!bc_str_hash_grow_(C)) return false;
    }
    h = bc_fnv1a_(s, len);
    mask = C->str_hash_cap - 1u;
    slot = (uint32_t)(h & mask);
    while (C->str_hash[slot] != 0u) {
        uint32_t idx = C->str_hash[slot] - 1u;
        if (C->str_lens[idx] == len && (len == 0u || memcmp(C->strs[idx], s, len) == 0)) {
            *out_idx = idx;
            return true;
        }
        slot = (slot + 1u) & mask;
    }
    if (C->str_cnt >= 65535u) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", 0u, 0u, "too many string constants in binding", NULL);
        return false;
    }
    if (C->str_cnt == C->str_cap) {
        uint32_t nc = C->str_cap == 0u ? 16u : C->str_cap * 2u;
        size_t old_s_bytes = (size_t)C->str_cap * sizeof(char *);
        size_t new_s_bytes = (size_t)nc * sizeof(char *);
        size_t old_l_bytes = (size_t)C->str_cap * sizeof(uint32_t);
        size_t new_l_bytes = (size_t)nc * sizeof(uint32_t);
        char **ns = (char **)lnv_alloc(C->alloc, new_s_bytes, LNV_ALIGNOF(char *));
        uint32_t *nl = (uint32_t *)lnv_alloc(C->alloc, new_l_bytes, LNV_ALIGNOF(uint32_t));
        if (ns == NULL || nl == NULL) {
            if (ns != NULL) lnv_free(C->alloc, ns, new_s_bytes, LNV_ALIGNOF(char *));
            if (nl != NULL) lnv_free(C->alloc, nl, new_l_bytes, LNV_ALIGNOF(uint32_t));
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            return false;
        }
        if (C->str_cnt > 0u) {
            memcpy(ns, C->strs, (size_t)C->str_cnt * sizeof(char *));
            memcpy(nl, C->str_lens, (size_t)C->str_cnt * sizeof(uint32_t));
        }
        if (C->strs != NULL) lnv_free(C->alloc, C->strs, old_s_bytes, LNV_ALIGNOF(char *));
        if (C->str_lens != NULL) lnv_free(C->alloc, C->str_lens, old_l_bytes, LNV_ALIGNOF(uint32_t));
        C->strs = ns;
        C->str_lens = nl;
        C->str_cap = nc;
    }
    {
        char *cp = (char *)lnv_alloc(C->alloc, (size_t)len + 1u, 1u);
        if (cp == NULL) {
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            return false;
        }
        if (len > 0u) memcpy(cp, s, len);
        cp[len] = '\0';
        C->strs[C->str_cnt] = cp;
        C->str_lens[C->str_cnt] = len;
        C->str_hash[slot] = C->str_cnt + 1u;
        *out_idx = C->str_cnt++;
    }
    return true;
}

static bool bc_add_i64_(BCompiler_ *C, int64_t v, uint16_t *out_idx)
{
    uint32_t i;
    for (i = 0u; i < C->i64_cnt; i++) {
        if (C->i64s[i] == v) {
            *out_idx = (uint16_t)i;
            return true;
        }
    }
    if (C->i64_cnt >= 65535u) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", 0u, 0u, "too many integer constants in binding", NULL);
        return false;
    }
    if (C->i64_cnt == C->i64_cap) {
        uint32_t nc = C->i64_cap == 0u ? 16u : C->i64_cap * 2u;
        int64_t *nb = (int64_t *)lnv_realloc(C->alloc, C->i64s,
                                             (size_t)C->i64_cap * sizeof(int64_t),
                                             (size_t)nc * sizeof(int64_t), LNV_ALIGNOF(int64_t));
        if (nb == NULL) {
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            return false;
        }
        C->i64s = nb;
        C->i64_cap = nc;
    }
    C->i64s[C->i64_cnt] = v;
    *out_idx = (uint16_t)(C->i64_cnt++);
    return true;
}

static bool bc_add_f64_(BCompiler_ *C, double v, uint16_t *out_idx)
{
    uint32_t i;
    uint64_t vbits;
    memcpy(&vbits, &v, sizeof(vbits));
    for (i = 0u; i < C->f64_cnt; i++) {
        uint64_t ebits;
        memcpy(&ebits, &C->f64s[i], sizeof(ebits));
        if (ebits == vbits) {
            *out_idx = (uint16_t)i;
            return true;
        }
    }
    if (C->f64_cnt >= 65535u) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", 0u, 0u, "too many float constants in binding", NULL);
        return false;
    }
    if (C->f64_cnt == C->f64_cap) {
        uint32_t nc = C->f64_cap == 0u ? 16u : C->f64_cap * 2u;
        double *nb = (double *)lnv_realloc(C->alloc, C->f64s,
                                           (size_t)C->f64_cap * sizeof(double),
                                           (size_t)nc * sizeof(double), LNV_ALIGNOF(double));
        if (nb == NULL) {
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            return false;
        }
        C->f64s = nb;
        C->f64_cap = nc;
    }
    C->f64s[C->f64_cnt] = v;
    *out_idx = (uint16_t)(C->f64_cnt++);
    return true;
}

static bool bc_add_dep_(BCompiler_ *C, const char *path, size_t len, uint32_t off, uint16_t *out_idx)
{
    uint32_t i;
    if (!lnvl_bind_validate_path(path, len)) {
        bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", off, 1u,
                    "invalid model path (exceeds 256 bytes or 16 segments, or malformed segment)",
                    "use dot/index paths like tracks[0].name");
        return false;
    }
    for (i = 0u; i < C->dep_cnt; i++) {
        if (strlen(C->deps[i]) == len && memcmp(C->deps[i], path, len) == 0) {
            *out_idx = (uint16_t)i;
            return true;
        }
    }
    if (C->dep_cnt >= LNVL_BIND_MAX_DEPS) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", off, 1u,
                    "binding expression exceeds maximum of 64 static dependency paths", NULL);
        return false;
    }
    if (C->dep_cnt == C->dep_cap) {
        uint32_t nc = C->dep_cap == 0u ? 8u : C->dep_cap * 2u;
        char **nb = (char **)lnv_realloc(C->alloc, C->deps,
                                         (size_t)C->dep_cap * sizeof(char *),
                                         (size_t)nc * sizeof(char *), LNV_ALIGNOF(char *));
        if (nb == NULL) {
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", off, 1u, "out of memory", NULL);
            return false;
        }
        C->deps = nb;
        C->dep_cap = nc;
    }
    {
        char *cp = (char *)lnv_alloc(C->alloc, len + 1u, 1u);
        if (cp == NULL) {
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", off, 1u, "out of memory", NULL);
            return false;
        }
        memcpy(cp, path, len);
        cp[len] = '\0';
        C->deps[C->dep_cnt] = cp;
        *out_idx = (uint16_t)(C->dep_cnt++);
    }
    return true;
}

static bool bc_lex_(BCompiler_ *C)
{
    uint32_t i = 0u;
    const char *s = C->src;
    uint32_t n = C->src_len;

    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            i++;
            continue;
        }
        /* Identifiers & keywords */
        if (b_is_ident_start_(c)) {
            uint32_t st = i;
            uint32_t len;
            BTokKind_ k = BT_IDENT;
            while (i < n && b_is_ident_cont_((unsigned char)s[i])) i++;
            len = i - st;
            if (len == 4u && memcmp(s + st, "true", 4) == 0) k = BT_TRUE;
            else if (len == 5u && memcmp(s + st, "false", 5) == 0) k = BT_FALSE;
            else if (len == 3u && memcmp(s + st, "nil", 3) == 0) k = BT_NIL;
            else if (len == 3u && memcmp(s + st, "and", 3) == 0) k = BT_AND;
            else if (len == 2u && memcmp(s + st, "or", 2) == 0) k = BT_OR;
            else if (len == 3u && memcmp(s + st, "not", 3) == 0) k = BT_NOT;
            else if (len == 5u && memcmp(s + st, "param", 5) == 0) k = BT_PARAM;
            if (!bc_push_tok_(C, k, st, len)) return false;
            continue;
        }
        /* Numbers (decimal or 0x hex; float if '.', 'e'/'E', 'p'/'P') */
        if ((c >= '0' && c <= '9') || (c == '.' && i + 1u < n && s[i + 1u] >= '0' && s[i + 1u] <= '9')) {
            uint32_t st = i;
            bool is_hex = false;
            bool is_float = false;
            if (c == '0' && i + 1u < n && (s[i + 1u] == 'x' || s[i + 1u] == 'X')) {
                is_hex = true;
                i += 2u;
                while (i < n && ((s[i] >= '0' && s[i] <= '9')
                                 || (s[i] >= 'a' && s[i] <= 'f')
                                 || (s[i] >= 'A' && s[i] <= 'F'))) i++;
                if (i < n && s[i] == '.') {
                    is_float = true;
                    i++;
                    while (i < n && ((s[i] >= '0' && s[i] <= '9')
                                     || (s[i] >= 'a' && s[i] <= 'f')
                                     || (s[i] >= 'A' && s[i] <= 'F'))) i++;
                }
                if (i < n && (s[i] == 'p' || s[i] == 'P')) {
                    is_float = true;
                    i++;
                    if (i < n && (s[i] == '+' || s[i] == '-')) i++;
                    while (i < n && s[i] >= '0' && s[i] <= '9') i++;
                }
            } else {
                while (i < n && s[i] >= '0' && s[i] <= '9') i++;
                if (i < n && s[i] == '.' && !(i + 1u < n && s[i + 1u] == '.')) {
                    is_float = true;
                    i++;
                    while (i < n && s[i] >= '0' && s[i] <= '9') i++;
                }
                if (i < n && (s[i] == 'e' || s[i] == 'E')) {
                    is_float = true;
                    i++;
                    if (i < n && (s[i] == '+' || s[i] == '-')) i++;
                    while (i < n && s[i] >= '0' && s[i] <= '9') i++;
                }
            }
            (void)is_hex;
            if (!bc_push_tok_(C, is_float ? BT_FLOAT : BT_INT, st, i - st)) return false;
            continue;
        }
        /* Single- or double-quoted strings with Lua escapes (RFC-0015 §3.1) */
        if (c == '\'' || c == '"') {
            uint32_t st = i;
            char q = (char)c;
            i++;
            while (i < n && s[i] != q) {
                if (s[i] == '\n' || s[i] == '\r') {
                    bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", st, i - st,
                                "unterminated string literal in binding expression", NULL);
                    return false;
                }
                if (s[i] == '\\') {
                    i++;
                    if (i >= n) break;
                }
                i++;
            }
            if (i >= n || s[i] != q) {
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", st, n - st,
                            "unterminated string literal in binding expression", NULL);
                return false;
            }
            i++;
            if (!bc_push_tok_(C, BT_STRING, st, i - st)) return false;
            continue;
        }
        /* Operators & punctuation */
        if (c == '.' && i + 1u < n && s[i + 1u] == '.') {
            if (!bc_push_tok_(C, BT_DOTDOT, i, 2u)) return false;
            i += 2u;
            continue;
        }
        if (c == '=' && i + 1u < n && s[i + 1u] == '=') {
            if (!bc_push_tok_(C, BT_EQEQ, i, 2u)) return false;
            i += 2u;
            continue;
        }
        if (c == '~' && i + 1u < n && s[i + 1u] == '=') {
            if (!bc_push_tok_(C, BT_TILDE_EQ, i, 2u)) return false;
            i += 2u;
            continue;
        }
        if (c == '<' && i + 1u < n && s[i + 1u] == '=') {
            if (!bc_push_tok_(C, BT_LE, i, 2u)) return false;
            i += 2u;
            continue;
        }
        if (c == '>' && i + 1u < n && s[i + 1u] == '=') {
            if (!bc_push_tok_(C, BT_GE, i, 2u)) return false;
            i += 2u;
            continue;
        }
        {
            BTokKind_ k = BT_ERR;
            switch (c) {
            case '(': k = BT_LPAREN; break;
            case ')': k = BT_RPAREN; break;
            case '[': k = BT_LBRACKET; break;
            case ']': k = BT_RBRACKET; break;
            case '.': k = BT_DOT; break;
            case ',': k = BT_COMMA; break;
            case '+': k = BT_PLUS; break;
            case '-': k = BT_MINUS; break;
            case '*': k = BT_STAR; break;
            case '/': k = BT_SLASH; break;
            case '%': k = BT_PERCENT; break;
            case '<': k = BT_LT; break;
            case '>': k = BT_GT; break;
            default: break;
            }
            if (k == BT_ERR) {
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", i, 1u,
                            "unexpected character in binding expression",
                            c == '!' ? "use '~=' for inequality and 'not' for logical negation" : NULL);
                return false;
            }
            if (!bc_push_tok_(C, k, i, 1u)) return false;
            i++;
        }
    }
    return bc_push_tok_(C, BT_EOF, n, 0u);
}

/* ==== Expression Parser (RFC-0015 §3.1) ====================================================== */

static BTok_ bc_peek_(const BCompiler_ *C)
{
    return C->pos < C->tok_cnt ? C->toks[C->pos] : C->toks[C->tok_cnt - 1u];
}

static BTok_ bc_next_(BCompiler_ *C)
{
    BTok_ t = bc_peek_(C);
    if (C->pos + 1u < C->tok_cnt) C->pos++;
    return t;
}

static uint32_t bc_new_node_(BCompiler_ *C, BAstKind_ kind, uint32_t off, uint32_t len)
{
    if (C->ast_cnt >= LNVL_BIND_MAX_EXPR_AST) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", off, len,
                    "binding expression exceeds 512 AST node limit", NULL);
        return UINT32_MAX;
    }
    if (C->ast_cnt == C->ast_cap) {
        uint32_t nc = C->ast_cap == 0u ? 32u : C->ast_cap * 2u;
        BAstNode_ *nb;
        if (C->ast == C->ast_inline) {
            nb = (BAstNode_ *)lnv_alloc(C->alloc, (size_t)nc * sizeof(BAstNode_), LNV_ALIGNOF(BAstNode_));
            if (nb != NULL && C->ast_cnt > 0u) memcpy(nb, C->ast_inline, (size_t)C->ast_cnt * sizeof(BAstNode_));
        } else {
            nb = (BAstNode_ *)lnv_realloc(C->alloc, C->ast,
                                          (size_t)C->ast_cap * sizeof(BAstNode_),
                                          (size_t)nc * sizeof(BAstNode_), LNV_ALIGNOF(BAstNode_));
        }
        if (nb == NULL) {
            bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", off, len, "out of memory", NULL);
            return UINT32_MAX;
        }
        C->ast = nb;
        C->ast_cap = nc;
    }
    memset(&C->ast[C->ast_cnt], 0, sizeof(BAstNode_));
    C->ast[C->ast_cnt].kind = kind;
    C->ast[C->ast_cnt].off = off;
    C->ast[C->ast_cnt].len = len;
    C->ast[C->ast_cnt].lhs = UINT32_MAX;
    C->ast[C->ast_cnt].rhs = UINT32_MAX;
    return C->ast_cnt++;
}

typedef struct BBuiltinInfo_ {
    const char *name;
    uint8_t     id;
    uint8_t     min_args;
    uint8_t     max_args;
} BBuiltinInfo_;

static const BBuiltinInfo_ K_BUILTINS[LNVL_BFN_COUNT] = {
    { "if",    LNVL_BFN_IF,    3u, 3u  },
    { "fmt",   LNVL_BFN_FMT,   1u, 17u },
    { "len",   LNVL_BFN_LEN,   1u, 1u  },
    { "upper", LNVL_BFN_UPPER, 1u, 1u  },
    { "lower", LNVL_BFN_LOWER, 1u, 1u  },
    { "trim",  LNVL_BFN_TRIM,  1u, 1u  },
    { "clamp", LNVL_BFN_CLAMP, 3u, 3u  },
    { "min",   LNVL_BFN_MIN,   2u, 2u  },
    { "max",   LNVL_BFN_MAX,   2u, 2u  },
    { "round", LNVL_BFN_ROUND, 1u, 1u  },
    { "floor", LNVL_BFN_FLOOR, 1u, 1u  },
    { "ceil",  LNVL_BFN_CEIL,  1u, 1u  },
    { "time",  LNVL_BFN_TIME,  1u, 1u  },
    { "bytes", LNVL_BFN_BYTES, 1u, 1u  },
};

static const BBuiltinInfo_ *bc_find_builtin_(const char *name, uint32_t len)
{
    uint32_t i;
    for (i = 0u; i < LNVL_BFN_COUNT; i++) {
        if (strlen(K_BUILTINS[i].name) == len && memcmp(K_BUILTINS[i].name, name, len) == 0) {
            return &K_BUILTINS[i];
        }
    }
    return NULL;
}

static uint32_t bc_parse_expr_(BCompiler_ *C, uint32_t depth);

static uint32_t bc_parse_primary_(BCompiler_ *C, uint32_t depth)
{
    BTok_ t = bc_peek_(C);
    if (depth > 64u) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", t.off, t.len,
                    "binding expression nesting depth exceeds limit", NULL);
        return UINT32_MAX;
    }

    if (t.kind == BT_NIL) {
        bc_next_(C);
        return bc_new_node_(C, BA_NULL, t.off, t.len);
    }
    if (t.kind == BT_TRUE || t.kind == BT_FALSE) {
        uint32_t id;
        bc_next_(C);
        id = bc_new_node_(C, BA_BOOL, t.off, t.len);
        if (id != UINT32_MAX) C->ast[id].bval = (t.kind == BT_TRUE);
        return id;
    }
    if (t.kind == BT_INT) {
        LnvlStr s = { C->src + t.off, t.len };
        int64_t iv = 0;
        double dv = 0.0;
        uint32_t id;
        bc_next_(C);
        if (lnvl_parse_number_i64(s, false, &iv)) {
            id = bc_new_node_(C, BA_I64, t.off, t.len);
            if (id != UINT32_MAX) C->ast[id].i64val = iv;
            return id;
        }
        if (lnvl_parse_number_f64(s, false, &dv) && isfinite(dv)) {
            id = bc_new_node_(C, BA_F64, t.off, t.len);
            if (id != UINT32_MAX) C->ast[id].f64val = dv;
            return id;
        }
        bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len, "invalid numeric literal in binding", NULL);
        return UINT32_MAX;
    }
    if (t.kind == BT_FLOAT) {
        LnvlStr s = { C->src + t.off, t.len };
        double dv = 0.0;
        uint32_t id;
        bc_next_(C);
        if (!lnvl_parse_number_f64(s, false, &dv) || !isfinite(dv)) {
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len, "invalid float literal in binding", NULL);
            return UINT32_MAX;
        }
        id = bc_new_node_(C, BA_F64, t.off, t.len);
        if (id != UINT32_MAX) C->ast[id].f64val = dv;
        return id;
    }
    if (t.kind == BT_STRING) {
        LnvlStr raw = { C->src + t.off, t.len };
        char *dec = NULL;
        size_t dlen = 0u;
        uint32_t sidx = 0u, id;
        bc_next_(C);
        {
            LnvResult ur = lnvl_unescape_string(C->alloc, raw, &dec, &dlen);
            if (ur != LNV_OK) {
                if (ur == LNV_ERR_OUT_OF_MEMORY) {
                    bc_set_err_(C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", t.off, t.len, "out of memory", NULL);
                } else {
                    bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len,
                                "invalid escape sequence in binding string literal", NULL);
                }
                return UINT32_MAX;
            }
        }
        if (!bc_add_str_(C, dec, (uint32_t)dlen, &sidx)) {
            lnv_free(C->alloc, dec, dlen + 1u, 1u);
            return UINT32_MAX;
        }
        lnv_free(C->alloc, dec, dlen + 1u, 1u);
        id = bc_new_node_(C, BA_STR, t.off, t.len);
        if (id != UINT32_MAX) C->ast[id].str_idx = sidx;
        return id;
    }
    if (t.kind == BT_PARAM) {
        BTok_ dot, pname;
        uint32_t i, id;
        bool found = false;
        uint16_t slot = 0u;
        bc_next_(C);
        dot = bc_peek_(C);
        if (dot.kind != BT_DOT) {
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len,
                        "'param' must be followed by '.<name>' (RFC-0015 §3.1)",
                        "write param.<paramName>");
            return UINT32_MAX;
        }
        bc_next_(C);
        pname = bc_peek_(C);
        if (pname.kind != BT_IDENT) {
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", pname.off, pname.len,
                        "expected parameter identifier after 'param.'", NULL);
            return UINT32_MAX;
        }
        bc_next_(C);
        if (C->opts == NULL || !C->opts->in_component) {
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, (pname.off + pname.len) - t.off,
                        "'param.<name>' is only valid inside a Component template", NULL);
            return UINT32_MAX;
        }
        for (i = 0u; i < C->opts->param_count; i++) {
            if (strlen(C->opts->param_names[i]) == pname.len
                && memcmp(C->opts->param_names[i], C->src + pname.off, pname.len) == 0) {
                found = true;
                slot = (uint16_t)i;
                break;
            }
        }
        if (!found) {
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", pname.off, pname.len,
                        "unknown component parameter referenced in binding", NULL);
            return UINT32_MAX;
        }
        id = bc_new_node_(C, BA_PARAM, t.off, (pname.off + pname.len) - t.off);
        if (id != UINT32_MAX) C->ast[id].param_slot = slot;
        return id;
    }
    if (t.kind == BT_IDENT) {
        bc_next_(C);
        /* Function call: ident(...) */
        if (bc_peek_(C).kind == BT_LPAREN) {
            const BBuiltinInfo_ *fn = bc_find_builtin_(C->src + t.off, t.len);
            uint32_t args[17];
            uint8_t argc = 0u;
            uint32_t id;
            bc_next_(C); /* '(' */
            if (bc_peek_(C).kind != BT_RPAREN) {
                for (;;) {
                    uint32_t a = bc_parse_expr_(C, depth + 1u);
                    if (a == UINT32_MAX) return UINT32_MAX;
                    if (argc >= 17u) {
                        bc_set_err_(C, LNV_ERR_PARSE, "LNVL4002", t.off, t.len,
                                    "too many arguments to binding function (max 17)", NULL);
                        return UINT32_MAX;
                    }
                    args[argc++] = a;
                    if (bc_peek_(C).kind == BT_COMMA) {
                        bc_next_(C);
                        continue;
                    }
                    break;
                }
            }
            if (bc_peek_(C).kind != BT_RPAREN) {
                BTok_ e = bc_peek_(C);
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", e.off, e.len,
                            "expected ')' after function arguments", NULL);
                return UINT32_MAX;
            }
            bc_next_(C); /* ')' */
            if (fn == NULL) {
                char msg[192];
                snprintf(msg, sizeof(msg), "unknown binding function '%.*s'", (int)t.len, C->src + t.off);
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4002", t.off, t.len, msg,
                            "allowed functions: if, fmt, len, upper, lower, trim, clamp, min, max, round, floor, ceil, time, bytes");
                return UINT32_MAX;
            }
            if (argc < fn->min_args || argc > fn->max_args) {
                char msg[192];
                snprintf(msg, sizeof(msg), "function '%s' expects %u..%u arguments, got %u",
                         fn->name, fn->min_args, fn->max_args, argc);
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4002", t.off, t.len, msg, NULL);
                return UINT32_MAX;
            }
            id = bc_new_node_(C, BA_CALL, t.off, t.len);
            if (id != UINT32_MAX) {
                uint8_t k;
                C->ast[id].fn_id = fn->id;
                C->ast[id].argc = argc;
                for (k = 0u; k < argc; k++) C->ast[id].args[k] = args[k];
            }
            return id;
        }

        /* Reserved Repeat identifiers `index` and `item` (RFC-0015 §3.1) */
        if (t.len == 5u && memcmp(C->src + t.off, "index", 5) == 0) {
            if (C->opts == NULL || !C->opts->in_repeat) {
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len,
                            "'index' is only valid inside a Repeat item template", NULL);
                return UINT32_MAX;
            }
            C->uses_repeat_index = true;
            return bc_new_node_(C, BA_INDEX_KW, t.off, t.len);
        }
        if (t.len == 4u && memcmp(C->src + t.off, "item", 4) == 0) {
            if (C->opts == NULL || !C->opts->in_repeat) {
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len,
                            "'item' is only valid inside a Repeat item template", NULL);
                return UINT32_MAX;
            }
            C->uses_repeat_item = true;
        }
        {
            uint32_t sidx = 0u, id;
            if (!bc_add_str_(C, C->src + t.off, t.len, &sidx)) return UINT32_MAX;
            id = bc_new_node_(C, BA_IDENT, t.off, t.len);
            if (id != UINT32_MAX) C->ast[id].str_idx = sidx;
            return id;
        }
    }
    if (t.kind == BT_LPAREN) {
        uint32_t inner;
        bc_next_(C);
        inner = bc_parse_expr_(C, depth + 1u);
        if (inner == UINT32_MAX) return UINT32_MAX;
        if (bc_peek_(C).kind != BT_RPAREN) {
            BTok_ e = bc_peek_(C);
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", e.off, e.len,
                        "expected ')' to close parenthesized expression", NULL);
            return UINT32_MAX;
        }
        bc_next_(C);
        return inner;
    }

    bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len,
                "unexpected token in binding expression", NULL);
    return UINT32_MAX;
}

static uint32_t bc_parse_postfix_(BCompiler_ *C, uint32_t depth)
{
    uint32_t base = bc_parse_primary_(C, depth);
    if (base == UINT32_MAX) return UINT32_MAX;

    for (;;) {
        BTok_ t = bc_peek_(C);
        if (t.kind == BT_DOT) {
            BTok_ fld;
            uint32_t sidx = 0u, id;
            bc_next_(C);
            fld = bc_peek_(C);
            if (fld.kind != BT_IDENT) {
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", fld.off, fld.len,
                            "expected identifier after '.' in binding path", NULL);
                return UINT32_MAX;
            }
            bc_next_(C);
            if (!bc_add_str_(C, C->src + fld.off, fld.len, &sidx)) return UINT32_MAX;
            id = bc_new_node_(C, BA_MEMBER, C->ast[base].off, (fld.off + fld.len) - C->ast[base].off);
            if (id == UINT32_MAX) return UINT32_MAX;
            C->ast[id].lhs = base;
            C->ast[id].str_idx = sidx;
            base = id;
        } else if (t.kind == BT_LBRACKET) {
            uint32_t idx_expr, id;
            BTok_ rb;
            bc_next_(C);
            idx_expr = bc_parse_expr_(C, depth + 1u);
            if (idx_expr == UINT32_MAX) return UINT32_MAX;
            rb = bc_peek_(C);
            if (rb.kind != BT_RBRACKET) {
                bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", rb.off, rb.len,
                            "expected ']' after subscript expression", NULL);
                return UINT32_MAX;
            }
            bc_next_(C);
            id = bc_new_node_(C, BA_SUBSCRIPT, C->ast[base].off, (rb.off + rb.len) - C->ast[base].off);
            if (id == UINT32_MAX) return UINT32_MAX;
            C->ast[id].lhs = base;
            C->ast[id].rhs = idx_expr;
            base = id;
        } else {
            break;
        }
    }
    return base;
}

static uint32_t bc_parse_unary_(BCompiler_ *C, uint32_t depth)
{
    BTok_ t = bc_peek_(C);
    if (t.kind == BT_NOT || t.kind == BT_MINUS) {
        uint32_t sub, id;
        if (depth > 64u) {
            bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", t.off, t.len,
                        "binding expression nesting depth exceeds limit", NULL);
            return UINT32_MAX;
        }
        bc_next_(C);
        /* Constant fold negative integer literal so -9223372036854775808 works cleanly too.
         * Peek first and consume only on success so overflow/malformed tokens are not swallowed (KI-123). */
        if (t.kind == BT_MINUS && bc_peek_(C).kind == BT_INT) {
            BTok_ nt = bc_peek_(C);
            LnvlStr s = { C->src + nt.off, nt.len };
            int64_t iv = 0;
            if (lnvl_parse_number_i64(s, true, &iv)) {
                (void)bc_next_(C);
                id = bc_new_node_(C, BA_I64, t.off, (nt.off + nt.len) - t.off);
                if (id != UINT32_MAX) C->ast[id].i64val = iv;
                return id;
            }
        }
        sub = bc_parse_unary_(C, depth + 1u);
        if (sub == UINT32_MAX) return UINT32_MAX;
        id = bc_new_node_(C, t.kind == BT_NOT ? BA_UNARY_NOT : BA_UNARY_NEG, t.off, t.len);
        if (id != UINT32_MAX) C->ast[id].lhs = sub;
        return id;
    }
    return bc_parse_postfix_(C, depth);
}

static uint32_t bc_parse_mul_(BCompiler_ *C, uint32_t depth)
{
    uint32_t lhs = bc_parse_unary_(C, depth);
    while (lhs != UINT32_MAX) {
        BTok_ t = bc_peek_(C);
        if (t.kind == BT_STAR || t.kind == BT_SLASH || t.kind == BT_PERCENT) {
            uint32_t rhs, id;
            bc_next_(C);
            rhs = bc_parse_unary_(C, depth);
            if (rhs == UINT32_MAX) return UINT32_MAX;
            id = bc_new_node_(C, BA_BINARY, t.off, t.len);
            if (id == UINT32_MAX) return UINT32_MAX;
            C->ast[id].op = t.kind;
            C->ast[id].lhs = lhs;
            C->ast[id].rhs = rhs;
            lhs = id;
        } else {
            break;
        }
    }
    return lhs;
}

static uint32_t bc_parse_add_(BCompiler_ *C, uint32_t depth)
{
    uint32_t lhs = bc_parse_mul_(C, depth);
    while (lhs != UINT32_MAX) {
        BTok_ t = bc_peek_(C);
        if (t.kind == BT_PLUS || t.kind == BT_MINUS) {
            uint32_t rhs, id;
            bc_next_(C);
            rhs = bc_parse_mul_(C, depth);
            if (rhs == UINT32_MAX) return UINT32_MAX;
            id = bc_new_node_(C, BA_BINARY, t.off, t.len);
            if (id == UINT32_MAX) return UINT32_MAX;
            C->ast[id].op = t.kind;
            C->ast[id].lhs = lhs;
            C->ast[id].rhs = rhs;
            lhs = id;
        } else {
            break;
        }
    }
    return lhs;
}

static uint32_t bc_parse_cat_(BCompiler_ *C, uint32_t depth)
{
    uint32_t lhs = bc_parse_add_(C, depth);
    while (lhs != UINT32_MAX && bc_peek_(C).kind == BT_DOTDOT) {
        BTok_ t = bc_next_(C);
        uint32_t rhs = bc_parse_add_(C, depth);
        uint32_t id;
        if (rhs == UINT32_MAX) return UINT32_MAX;
        id = bc_new_node_(C, BA_BINARY, t.off, t.len);
        if (id == UINT32_MAX) return UINT32_MAX;
        C->ast[id].op = BT_DOTDOT;
        C->ast[id].lhs = lhs;
        C->ast[id].rhs = rhs;
        lhs = id;
    }
    return lhs;
}

static uint32_t bc_parse_cmp_(BCompiler_ *C, uint32_t depth)
{
    uint32_t lhs = bc_parse_cat_(C, depth);
    if (lhs == UINT32_MAX) return UINT32_MAX;
    {
        BTok_ t = bc_peek_(C);
        if (t.kind == BT_EQEQ || t.kind == BT_TILDE_EQ || t.kind == BT_LT
            || t.kind == BT_LE || t.kind == BT_GT || t.kind == BT_GE) {
            uint32_t rhs, id;
            bc_next_(C);
            rhs = bc_parse_cat_(C, depth);
            if (rhs == UINT32_MAX) return UINT32_MAX;
            id = bc_new_node_(C, BA_BINARY, t.off, t.len);
            if (id == UINT32_MAX) return UINT32_MAX;
            C->ast[id].op = t.kind;
            C->ast[id].lhs = lhs;
            C->ast[id].rhs = rhs;
            return id;
        }
    }
    return lhs;
}

static uint32_t bc_parse_and_(BCompiler_ *C, uint32_t depth)
{
    uint32_t lhs = bc_parse_cmp_(C, depth);
    while (lhs != UINT32_MAX && bc_peek_(C).kind == BT_AND) {
        BTok_ t = bc_next_(C);
        uint32_t rhs = bc_parse_cmp_(C, depth);
        uint32_t id;
        if (rhs == UINT32_MAX) return UINT32_MAX;
        id = bc_new_node_(C, BA_BINARY, t.off, t.len);
        if (id == UINT32_MAX) return UINT32_MAX;
        C->ast[id].op = BT_AND;
        C->ast[id].lhs = lhs;
        C->ast[id].rhs = rhs;
        lhs = id;
    }
    return lhs;
}

static uint32_t bc_parse_expr_(BCompiler_ *C, uint32_t depth)
{
    uint32_t lhs = bc_parse_and_(C, depth);
    while (lhs != UINT32_MAX && bc_peek_(C).kind == BT_OR) {
        BTok_ t = bc_next_(C);
        uint32_t rhs = bc_parse_and_(C, depth);
        uint32_t id;
        if (rhs == UINT32_MAX) return UINT32_MAX;
        id = bc_new_node_(C, BA_BINARY, t.off, t.len);
        if (id == UINT32_MAX) return UINT32_MAX;
        C->ast[id].op = BT_OR;
        C->ast[id].lhs = lhs;
        C->ast[id].rhs = rhs;
        lhs = id;
    }
    return lhs;
}

/* ==== Static Path Extraction & Bytecode Emission ============================================= */

/* Try to flatten a pure path AST (ident { .ident | [nonneg_i64_const] }) into `out_buf`. */
static bool bc_try_flatten_path_(const BCompiler_ *C, uint32_t node_id, char *out_buf, size_t cap, size_t *io_len)
{
    const BAstNode_ *n = &C->ast[node_id];
    if (n->kind == BA_IDENT) {
        const char *s = C->strs[n->str_idx];
        uint32_t sl = C->str_lens[n->str_idx];
        /* Apply dataContext prefix unless identifier is `item` inside Repeat. */
        bool is_item = (sl == 4u && memcmp(s, "item", 4) == 0 && C->opts != NULL && C->opts->in_repeat);
        if (!is_item && C->opts != NULL && C->opts->data_context != NULL && C->opts->data_context[0] != '\0') {
            size_t dl = strlen(C->opts->data_context);
            if (*io_len + dl + 1u + sl >= cap) return false;
            memcpy(out_buf + *io_len, C->opts->data_context, dl);
            *io_len += dl;
            out_buf[(*io_len)++] = '.';
        }
        if (*io_len + sl >= cap) return false;
        memcpy(out_buf + *io_len, s, sl);
        *io_len += sl;
        out_buf[*io_len] = '\0';
        return true;
    }
    if (n->kind == BA_MEMBER) {
        const char *f = C->strs[n->str_idx];
        uint32_t fl = C->str_lens[n->str_idx];
        if (!bc_try_flatten_path_(C, n->lhs, out_buf, cap, io_len)) return false;
        if (*io_len + 1u + fl >= cap) return false;
        out_buf[(*io_len)++] = '.';
        memcpy(out_buf + *io_len, f, fl);
        *io_len += fl;
        out_buf[*io_len] = '\0';
        return true;
    }
    if (n->kind == BA_SUBSCRIPT) {
        const BAstNode_ *idx = &C->ast[n->rhs];
        if (idx->kind != BA_I64 || idx->i64val < 0 || idx->i64val > INT32_MAX) return false;
        if (!bc_try_flatten_path_(C, n->lhs, out_buf, cap, io_len)) return false;
        {
            char seg[24];
            int sn = snprintf(seg, sizeof(seg), "[%lld]", (long long)idx->i64val);
            if (sn <= 0 || *io_len + (size_t)sn >= cap) return false;
            memcpy(out_buf + *io_len, seg, (size_t)sn);
            *io_len += (size_t)sn;
            out_buf[*io_len] = '\0';
        }
        return true;
    }
    return false;
}

static bool bc_emit_u8_(BCompiler_ *C, uint8_t b, uint32_t off)
{
    if (C->code_len + 1u > LNVL_BIND_MAX_BYTECODE) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", off, 1u,
                    "binding bytecode exceeds 2048 byte limit", NULL);
        return false;
    }
    C->code[C->code_len++] = b;
    return true;
}

static bool bc_emit_u16_(BCompiler_ *C, uint16_t v, uint32_t off)
{
    if (C->code_len + 2u > LNVL_BIND_MAX_BYTECODE) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", off, 1u,
                    "binding bytecode exceeds 2048 byte limit", NULL);
        return false;
    }
    C->code[C->code_len++] = (uint8_t)(v & 0xFFu);
    C->code[C->code_len++] = (uint8_t)((v >> 8) & 0xFFu);
    return true;
}

static void bc_patch_u16_(BCompiler_ *C, uint32_t pos, uint16_t v)
{
    C->code[pos] = (uint8_t)(v & 0xFFu);
    C->code[pos + 1u] = (uint8_t)((v >> 8) & 0xFFu);
}

static bool bc_emit_(BCompiler_ *C, uint32_t node_id);

static bool bc_contains_dynamic_subscript_(const BCompiler_ *C, uint32_t id)
{
    uint32_t cur = id;
    uint32_t guard = 0u;
    while (guard++ < LNVL_BIND_MAX_EXPR_AST) {
        const BAstNode_ *n = &C->ast[cur];
        if (n->kind == BA_MEMBER) {
            cur = n->lhs;
            continue;
        }
        if (n->kind == BA_SUBSCRIPT) {
            const BAstNode_ *idx = &C->ast[n->rhs];
            if (idx->kind != BA_I64 || idx->i64val < 0 || idx->i64val > INT32_MAX) return true;
            cur = n->lhs;
            continue;
        }
        break;
    }
    return false;
}

static bool bc_emit_dynamic_path_(BCompiler_ *C, uint32_t node_id)
{
    /* Peel trailing static suffix segments (.ident and constant [n]) until the dynamic BA_SUBSCRIPT. */
    uint32_t suf_nodes[LNVL_BIND_MAX_PATH_SEGS];
    uint32_t suf_cnt = 0u;
    uint32_t cur = node_id;
    const BAstNode_ *dyn = NULL;
    char base_buf[LNVL_BIND_MAX_PATH_BYTES + 4u];
    size_t base_len = 0u;
    char suf_buf[LNVL_BIND_MAX_PATH_BYTES + 4u];
    size_t suf_len = 0u;
    uint16_t didx = 0u;
    uint32_t base_sidx = 0u, suf_sidx = 0u;
    uint32_t i;

    while (true) {
        const BAstNode_ *cn = &C->ast[cur];
        if (cn->kind == BA_MEMBER) {
            if (suf_cnt >= LNVL_BIND_MAX_PATH_SEGS) {
                bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", cn->off, cn->len,
                            "binding path exceeds 16 segments", NULL);
                return false;
            }
            suf_nodes[suf_cnt++] = cur;
            cur = cn->lhs;
            continue;
        }
        if (cn->kind == BA_SUBSCRIPT) {
            const BAstNode_ *idx = &C->ast[cn->rhs];
            if (idx->kind == BA_I64 && idx->i64val >= 0 && idx->i64val <= INT32_MAX) {
                if (suf_cnt >= LNVL_BIND_MAX_PATH_SEGS) {
                    bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", cn->off, cn->len,
                                "binding path exceeds 16 segments", NULL);
                    return false;
                }
                suf_nodes[suf_cnt++] = cur;
                cur = cn->lhs;
                continue;
            }
            dyn = cn;
            break;
        }
        /* Hit a non-path base (e.g. literal/call/paren) without any dynamic subscript. */
        bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", cn->off, cn->len,
                    "member/subscript base must be a static model path", NULL);
        return false;
    }

    if (!bc_try_flatten_path_(C, dyn->lhs, base_buf, sizeof(base_buf), &base_len)) {
        if (bc_contains_dynamic_subscript_(C, dyn->lhs)) {
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4003", dyn->off, dyn->len,
                        "v1 binding expressions allow at most one dynamic subscript per model path", NULL);
        } else {
            bc_set_err_(C, LNV_ERR_PARSE, "LNVL4001", dyn->off, dyn->len,
                        "subscript base must be a static model path", NULL);
        }
        return false;
    }

    /* Count total path segments at compile time: base_segs + 1 (dynamic [idx]) + suf_cnt <= 16. */
    {
        uint32_t base_segs = (base_len > 0u) ? 1u : 0u;
        size_t k;
        for (k = 0u; k < base_len; k++) {
            if (base_buf[k] == '.' || base_buf[k] == '[') base_segs++;
        }
        if (base_segs + 1u + suf_cnt > LNVL_BIND_MAX_PATH_SEGS) {
            bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", dyn->off, dyn->len,
                        "binding dynamic path exceeds 16 segments", NULL);
            return false;
        }
    }

    /* Assemble static suffix S in forward order (e.g. ".name" or ".items[0].title", or "" if none). */
    suf_buf[0] = '\0';
    for (i = suf_cnt; i > 0u; i--) {
        const BAstNode_ *sn = &C->ast[suf_nodes[i - 1u]];
        if (sn->kind == BA_MEMBER) {
            const char *f = C->strs[sn->str_idx];
            uint32_t fl = C->str_lens[sn->str_idx];
            if (suf_len + 1u + fl > LNVL_BIND_MAX_PATH_BYTES) {
                bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", sn->off, sn->len,
                            "binding path suffix exceeds 256 bytes", NULL);
                return false;
            }
            suf_buf[suf_len++] = '.';
            memcpy(suf_buf + suf_len, f, fl);
            suf_len += fl;
            suf_buf[suf_len] = '\0';
        } else {
            const BAstNode_ *idx = &C->ast[sn->rhs];
            char seg[24];
            int nch = snprintf(seg, sizeof(seg), "[%lld]", (long long)idx->i64val);
            if (nch <= 0 || suf_len + (size_t)nch > LNVL_BIND_MAX_PATH_BYTES) {
                bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", sn->off, sn->len,
                            "binding path suffix exceeds 256 bytes", NULL);
                return false;
            }
            memcpy(suf_buf + suf_len, seg, (size_t)nch);
            suf_len += (size_t)nch;
            suf_buf[suf_len] = '\0';
        }
    }

    if (base_len + 3u + suf_len > LNVL_BIND_MAX_PATH_BYTES) {
        bc_set_err_(C, LNV_ERR_LIMIT_EXCEEDED, "LNVL4004", dyn->off, dyn->len,
                    "binding dynamic path exceeds 256 bytes", NULL);
        return false;
    }

    /* Register base collection path P as a dependency so prefix updates (e.g. tracks[k].name) refresh! */
    if (!bc_add_dep_(C, base_buf, base_len, dyn->off, &didx)) return false;
    if (!bc_add_str_(C, base_buf, (uint32_t)base_len, &base_sidx)) return false;
    if (!bc_add_str_(C, suf_buf, (uint32_t)suf_len, &suf_sidx)) return false;

    if (!bc_emit_u8_(C, LNVL_OP_PUSH_STR, dyn->off) || !bc_emit_u16_(C, (uint16_t)base_sidx, dyn->off)) return false;
    if (!bc_emit_(C, dyn->rhs)) return false;
    return bc_emit_u8_(C, LNVL_OP_INDEX_GET, dyn->off) && bc_emit_u16_(C, (uint16_t)suf_sidx, dyn->off);
}

static bool bc_emit_(BCompiler_ *C, uint32_t node_id)
{
    const BAstNode_ *n = &C->ast[node_id];

    /* Fast path: flatten any pure static path (ident / member / constant-index subscript) to OP_LOAD_PATH. */
    if (n->kind == BA_IDENT || n->kind == BA_MEMBER || n->kind == BA_SUBSCRIPT) {
        char pbuf[LNVL_BIND_MAX_PATH_BYTES + 4u];
        size_t plen = 0u;
        if (bc_try_flatten_path_(C, node_id, pbuf, sizeof(pbuf), &plen)) {
            uint16_t didx = 0u;
            if (!bc_add_dep_(C, pbuf, plen, n->off, &didx)) return false;
            return bc_emit_u8_(C, LNVL_OP_LOAD_PATH, n->off) && bc_emit_u16_(C, didx, n->off);
        }
    }

    switch (n->kind) {
    case BA_NULL:
        return bc_emit_u8_(C, LNVL_OP_PUSH_NULL, n->off);
    case BA_BOOL:
        return bc_emit_u8_(C, LNVL_OP_PUSH_BOOL, n->off)
            && bc_emit_u8_(C, n->bval ? 1u : 0u, n->off);
    case BA_I64: {
        uint16_t idx = 0u;
        if (!bc_add_i64_(C, n->i64val, &idx)) return false;
        return bc_emit_u8_(C, LNVL_OP_PUSH_I64, n->off) && bc_emit_u16_(C, idx, n->off);
    }
    case BA_F64: {
        uint16_t idx = 0u;
        if (!bc_add_f64_(C, n->f64val, &idx)) return false;
        return bc_emit_u8_(C, LNVL_OP_PUSH_F64, n->off) && bc_emit_u16_(C, idx, n->off);
    }
    case BA_STR:
        return bc_emit_u8_(C, LNVL_OP_PUSH_STR, n->off)
            && bc_emit_u16_(C, (uint16_t)n->str_idx, n->off);
    case BA_INDEX_KW:
        return bc_emit_u8_(C, LNVL_OP_LOAD_INDEX, n->off);
    case BA_PARAM:
        return bc_emit_u8_(C, LNVL_OP_LOAD_PARAM, n->off)
            && bc_emit_u16_(C, n->param_slot, n->off);
    case BA_SUBSCRIPT:
    case BA_MEMBER:
        return bc_emit_dynamic_path_(C, node_id);
    case BA_UNARY_NOT:
        return bc_emit_(C, n->lhs) && bc_emit_u8_(C, LNVL_OP_NOT, n->off);
    case BA_UNARY_NEG:
        return bc_emit_(C, n->lhs) && bc_emit_u8_(C, LNVL_OP_NEG, n->off);
    case BA_BINARY:
        if (n->op == BT_AND || n->op == BT_OR) {
            /* Lua short-circuit semantics:
             *   eval lhs; DUP; JMP_IF_FALSE/TRUE end; POP; eval rhs; end: */
            uint32_t jpos;
            if (!bc_emit_(C, n->lhs)) return false;
            if (!bc_emit_u8_(C, LNVL_OP_DUP, n->off)) return false;
            if (!bc_emit_u8_(C, n->op == BT_AND ? LNVL_OP_JMP_IF_FALSE : LNVL_OP_JMP_IF_TRUE, n->off)) return false;
            jpos = C->code_len;
            if (!bc_emit_u16_(C, 0u, n->off)) return false;
            if (!bc_emit_u8_(C, LNVL_OP_POP, n->off)) return false;
            if (!bc_emit_(C, n->rhs)) return false;
            bc_patch_u16_(C, jpos, (uint16_t)C->code_len);
            return true;
        }
        if (!bc_emit_(C, n->lhs) || !bc_emit_(C, n->rhs)) return false;
        switch (n->op) {
        case BT_PLUS:     return bc_emit_u8_(C, LNVL_OP_ADD, n->off);
        case BT_MINUS:    return bc_emit_u8_(C, LNVL_OP_SUB, n->off);
        case BT_STAR:     return bc_emit_u8_(C, LNVL_OP_MUL, n->off);
        case BT_SLASH:    return bc_emit_u8_(C, LNVL_OP_DIV, n->off);
        case BT_PERCENT:  return bc_emit_u8_(C, LNVL_OP_MOD, n->off);
        case BT_DOTDOT:   return bc_emit_u8_(C, LNVL_OP_CONCAT, n->off);
        case BT_EQEQ:     return bc_emit_u8_(C, LNVL_OP_EQ, n->off);
        case BT_TILDE_EQ: return bc_emit_u8_(C, LNVL_OP_NE, n->off);
        case BT_LT:       return bc_emit_u8_(C, LNVL_OP_LT, n->off);
        case BT_LE:       return bc_emit_u8_(C, LNVL_OP_LE, n->off);
        case BT_GT:       return bc_emit_u8_(C, LNVL_OP_GT, n->off);
        case BT_GE:       return bc_emit_u8_(C, LNVL_OP_GE, n->off);
        default:          return false;
        }
    case BA_CALL:
        if (n->fn_id == LNVL_BFN_IF) {
            /* Short-circuit conditional: eval cond; JMP_IF_FALSE else; eval then; JMP end; else: eval else; end: */
            uint32_t j_else, j_end;
            if (!bc_emit_(C, n->args[0])) return false;
            if (!bc_emit_u8_(C, LNVL_OP_JMP_IF_FALSE, n->off)) return false;
            j_else = C->code_len;
            if (!bc_emit_u16_(C, 0u, n->off)) return false;
            if (!bc_emit_(C, n->args[1])) return false;
            if (!bc_emit_u8_(C, LNVL_OP_JMP, n->off)) return false;
            j_end = C->code_len;
            if (!bc_emit_u16_(C, 0u, n->off)) return false;
            bc_patch_u16_(C, j_else, (uint16_t)C->code_len);
            if (!bc_emit_(C, n->args[2])) return false;
            bc_patch_u16_(C, j_end, (uint16_t)C->code_len);
            return true;
        }
        {
            uint8_t k;
            for (k = 0u; k < n->argc; k++) {
                if (!bc_emit_(C, n->args[k])) return false;
            }
            return bc_emit_u8_(C, LNVL_OP_CALL, n->off)
                && bc_emit_u8_(C, n->fn_id, n->off)
                && bc_emit_u8_(C, n->argc, n->off);
        }
    default:
        return false;
    }
}

/* ==== Static Bytecode Verifier (RFC-0015 §4.3) =============================================== */

static uint16_t rd_u16le_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static bool bc_instr_size_(uint8_t op, uint32_t *out_sz)
{
    switch (op) {
    case LNVL_OP_PUSH_NULL:
    case LNVL_OP_DUP:
    case LNVL_OP_POP:
    case LNVL_OP_LOAD_INDEX:
    case LNVL_OP_ADD: case LNVL_OP_SUB: case LNVL_OP_MUL: case LNVL_OP_DIV:
    case LNVL_OP_MOD: case LNVL_OP_NEG: case LNVL_OP_CONCAT:
    case LNVL_OP_EQ: case LNVL_OP_NE: case LNVL_OP_LT: case LNVL_OP_LE:
    case LNVL_OP_GT: case LNVL_OP_GE: case LNVL_OP_NOT:
    case LNVL_OP_RET:
        *out_sz = 1u; return true;
    case LNVL_OP_PUSH_BOOL:
        *out_sz = 2u; return true;
    case LNVL_OP_PUSH_I64:
    case LNVL_OP_PUSH_F64:
    case LNVL_OP_PUSH_STR:
    case LNVL_OP_LOAD_PATH:
    case LNVL_OP_LOAD_PARAM:
    case LNVL_OP_INDEX_GET:
    case LNVL_OP_JMP:
    case LNVL_OP_JMP_IF_FALSE:
    case LNVL_OP_JMP_IF_TRUE:
    case LNVL_OP_CALL:
        *out_sz = 3u; return true;
    default:
        return false;
    }
}

uint64_t lnvl_bind_param_mask(const uint8_t *code, uint32_t code_len)
{
    uint64_t mask = 0u;
    uint32_t at = 0u, size = 0u;
    while (at < code_len && bc_instr_size_(code[at], &size)) {
        if (code[at] == LNVL_OP_LOAD_PARAM) {
            uint32_t slot = rd_u16le_(code + at + 1u);
            if (slot < 64u) mask |= (uint64_t)1u << slot;
        }
        at += size;
    }
    return mask;
}

LnvResult lnvl_bind_verify_bytecode(const uint8_t *code, uint32_t code_len,
                                    uint32_t i64_count, uint32_t f64_count,
                                    uint32_t str_count, uint32_t dep_count,
                                    uint32_t param_count, uint16_t *out_max_stack)
{
    uint8_t  valid_pc[LNVL_BIND_MAX_BYTECODE];
    int16_t  height[LNVL_BIND_MAX_BYTECODE];
    uint16_t work[LNVL_BIND_MAX_BYTECODE];
    uint32_t whead = 0u, wtail = 0u;
    uint32_t pc = 0u;
    int16_t  max_h = 0;

    if (out_max_stack != NULL) *out_max_stack = 0u;
    if (code == NULL || code_len == 0u) return LNV_ERR_INVALID_DATA;
    if (code_len > LNVL_BIND_MAX_BYTECODE) return LNV_ERR_LIMIT_EXCEEDED;

    memset(valid_pc, 0, code_len);
    for (pc = 0u; pc < code_len; ) {
        uint32_t isz = 0u;
        if (!bc_instr_size_(code[pc], &isz) || pc + isz > code_len) {
            return LNV_ERR_INVALID_DATA;
        }
        valid_pc[pc] = 1u;
        height[pc] = -1;
        pc += isz;
    }

    height[0] = 0;
    work[wtail++] = 0u;

    while (whead < wtail) {
        uint32_t cur = work[whead++];
        uint8_t op = code[cur];
        uint32_t isz = 0u;
        int16_t h = height[cur];
        int16_t pop_n = 0, push_n = 0;
        bool falls_through = true;
        bool has_jump = false;
        uint32_t target = 0u;

        (void)bc_instr_size_(op, &isz);
        switch (op) {
        case LNVL_OP_PUSH_NULL:
        case LNVL_OP_LOAD_INDEX:
            push_n = 1; break;
        case LNVL_OP_PUSH_BOOL:
            if (code[cur + 1u] > 1u) return LNV_ERR_INVALID_DATA;
            push_n = 1; break;
        case LNVL_OP_PUSH_I64:
            if (rd_u16le_(code + cur + 1u) >= i64_count) return LNV_ERR_INVALID_DATA;
            push_n = 1; break;
        case LNVL_OP_PUSH_F64:
            if (rd_u16le_(code + cur + 1u) >= f64_count) return LNV_ERR_INVALID_DATA;
            push_n = 1; break;
        case LNVL_OP_PUSH_STR:
            if (rd_u16le_(code + cur + 1u) >= str_count) return LNV_ERR_INVALID_DATA;
            push_n = 1; break;
        case LNVL_OP_LOAD_PATH:
            if (rd_u16le_(code + cur + 1u) >= dep_count) return LNV_ERR_INVALID_DATA;
            push_n = 1; break;
        case LNVL_OP_LOAD_PARAM:
            if (rd_u16le_(code + cur + 1u) >= param_count) return LNV_ERR_INVALID_DATA;
            push_n = 1; break;
        case LNVL_OP_DUP:
            pop_n = 1; push_n = 2; break;
        case LNVL_OP_POP:
            pop_n = 1; push_n = 0; break;
        case LNVL_OP_NEG:
        case LNVL_OP_NOT:
            pop_n = 1; push_n = 1; break;
        case LNVL_OP_INDEX_GET:
            if (rd_u16le_(code + cur + 1u) >= str_count) return LNV_ERR_INVALID_DATA;
            pop_n = 2; push_n = 1; break;
        case LNVL_OP_ADD: case LNVL_OP_SUB: case LNVL_OP_MUL: case LNVL_OP_DIV:
        case LNVL_OP_MOD: case LNVL_OP_CONCAT:
        case LNVL_OP_EQ: case LNVL_OP_NE: case LNVL_OP_LT: case LNVL_OP_LE:
        case LNVL_OP_GT: case LNVL_OP_GE:
            pop_n = 2; push_n = 1; break;
        case LNVL_OP_JMP:
            target = rd_u16le_(code + cur + 1u);
            has_jump = true;
            falls_through = false;
            break;
        case LNVL_OP_JMP_IF_FALSE:
        case LNVL_OP_JMP_IF_TRUE:
            target = rd_u16le_(code + cur + 1u);
            pop_n = 1; push_n = 0;
            has_jump = true;
            break;
        case LNVL_OP_CALL: {
            uint8_t fid = code[cur + 1u];
            uint8_t argc = code[cur + 2u];
            if (fid == LNVL_BFN_IF || fid >= LNVL_BFN_COUNT) return LNV_ERR_INVALID_DATA;
            if (argc < K_BUILTINS[fid].min_args || argc > K_BUILTINS[fid].max_args) {
                return LNV_ERR_INVALID_DATA;
            }
            pop_n = (int16_t)argc;
            push_n = 1;
            break;
        }
        case LNVL_OP_RET:
            if (h != 1) return LNV_ERR_INVALID_DATA;
            falls_through = false;
            break;
        default:
            return LNV_ERR_INVALID_DATA;
        }

        if (h < pop_n) return LNV_ERR_INVALID_DATA;
        h = (int16_t)(h - pop_n + push_n);
        if (h > (int16_t)LNVL_BIND_MAX_VM_STACK) return LNV_ERR_LIMIT_EXCEEDED;
        if (h > max_h) max_h = h;

        if (has_jump) {
            if (target >= code_len || valid_pc[target] == 0u) return LNV_ERR_INVALID_DATA;
            /* Disallow backward jumps in v1 (expression DAG has no loops -> guaranteed termination!). */
            if (target <= cur) return LNV_ERR_INVALID_DATA;
            if (height[target] < 0) {
                height[target] = h;
                work[wtail++] = (uint16_t)target;
            } else if (height[target] != h) {
                return LNV_ERR_INVALID_DATA;
            }
        }
        if (falls_through) {
            uint32_t nxt = cur + isz;
            if (nxt >= code_len || valid_pc[nxt] == 0u) return LNV_ERR_INVALID_DATA;
            if (height[nxt] < 0) {
                height[nxt] = h;
                work[wtail++] = (uint16_t)nxt;
            } else if (height[nxt] != h) {
                return LNV_ERR_INVALID_DATA;
            }
        }
    }

    if (out_max_stack != NULL) *out_max_stack = (uint16_t)max_h;
    return LNV_OK;
}

/* ==== Public Compile Entry & Cleanup ========================================================= */

static void bc_free_temp_(BCompiler_ *C)
{
    if (C->toks != NULL && C->toks != C->tok_inline) {
        lnv_free(C->alloc, C->toks, (size_t)C->tok_cap * sizeof(BTok_), LNV_ALIGNOF(BTok_));
    }
    if (C->ast != NULL && C->ast != C->ast_inline) {
        lnv_free(C->alloc, C->ast, (size_t)C->ast_cap * sizeof(BAstNode_), LNV_ALIGNOF(BAstNode_));
    }
    if (C->str_hash != NULL && C->str_hash != C->str_hash_inline) {
        lnv_free(C->alloc, C->str_hash, (size_t)C->str_hash_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    C->str_hash = NULL;
    C->str_hash_cap = 0u;
}

static void bc_free_pools_(BCompiler_ *C)
{
    uint32_t i;
    if (C->i64s != NULL) lnv_free(C->alloc, C->i64s, (size_t)C->i64_cap * sizeof(int64_t), LNV_ALIGNOF(int64_t));
    if (C->f64s != NULL) lnv_free(C->alloc, C->f64s, (size_t)C->f64_cap * sizeof(double), LNV_ALIGNOF(double));
    if (C->strs != NULL) {
        for (i = 0u; i < C->str_cnt; i++) {
            lnv_free(C->alloc, C->strs[i], (size_t)C->str_lens[i] + 1u, 1u);
        }
        lnv_free(C->alloc, C->strs, (size_t)C->str_cap * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (C->str_lens != NULL) {
        lnv_free(C->alloc, C->str_lens, (size_t)C->str_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (C->deps != NULL) {
        for (i = 0u; i < C->dep_cnt; i++) {
            lnv_free(C->alloc, C->deps[i], strlen(C->deps[i]) + 1u, 1u);
        }
        lnv_free(C->alloc, C->deps, (size_t)C->dep_cap * sizeof(char *), LNV_ALIGNOF(char *));
    }
}

LnvResult lnvl_bind_compile(const LnvAllocator *alloc, const char *expr, size_t expr_len,
                            const LnvlBindCompileOpts *opts,
                            LnvlBindProg *out_prog, LnvlBindError *out_err)
{
    BCompiler_ C;
    uint32_t root;
    bool is_pure_path = false;
    uint16_t max_stack = 0u;
    LnvResult vr;

    if (out_prog != NULL) memset(out_prog, 0, sizeof(*out_prog));
    if (out_err != NULL) memset(out_err, 0, sizeof(*out_err));
    if (alloc == NULL || expr == NULL || out_prog == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (expr_len == 0u) {
        if (out_err != NULL) {
            snprintf(out_err->code, sizeof(out_err->code), "LNVL4001");
            snprintf(out_err->message, sizeof(out_err->message), "empty binding expression");
        }
        return LNV_ERR_PARSE;
    }
    if (expr_len > LNVL_BIND_MAX_EXPR_BYTES) {
        if (out_err != NULL) {
            snprintf(out_err->code, sizeof(out_err->code), "LNVL4004");
            snprintf(out_err->message, sizeof(out_err->message),
                     "binding expression exceeds 4096 byte limit");
        }
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    memset(&C, 0, sizeof(C));
    C.alloc = alloc;
    C.src = expr;
    C.src_len = (uint32_t)expr_len;
    C.opts = opts;
    C.toks = C.tok_inline;
    C.tok_cap = 32u;
    C.ast = C.ast_inline;
    C.ast_cap = 32u;
    C.str_hash = C.str_hash_inline;
    C.str_hash_cap = 32u;

    if (!bc_lex_(&C)) goto fail;
    root = bc_parse_expr_(&C, 0u);
    if (root == UINT32_MAX) goto fail;
    if (bc_peek_(&C).kind != BT_EOF) {
        BTok_ t = bc_peek_(&C);
        bc_set_err_(&C, LNV_ERR_PARSE, "LNVL4001", t.off, t.len,
                    "unexpected trailing tokens in binding expression", NULL);
        goto fail;
    }

    /* Check whether root is a pure static path (required for twoway bindings, RFC-0015 §3.1). */
    {
        char pbuf[LNVL_BIND_MAX_PATH_BYTES + 4u];
        size_t plen = 0u;
        if (bc_try_flatten_path_(&C, root, pbuf, sizeof(pbuf), &plen)
            && lnvl_bind_validate_path(pbuf, plen)) {
            is_pure_path = true;
        }
    }
    if (opts != NULL && opts->mode == LNVL_BIND_MODE_TWOWAY && !is_pure_path) {
        bc_set_err_(&C, LNV_ERR_PARSE, "LNVL4003", 0u, C.src_len,
                    "twoway binding requires a pure static path without operators, calls, param, or dynamic indices",
                    "use mode = \"oneway\" for computed expressions");
        goto fail;
    }

    if (!bc_emit_(&C, root) || !bc_emit_u8_(&C, LNVL_OP_RET, C.src_len)) goto fail;

    vr = lnvl_bind_verify_bytecode(C.code, C.code_len, C.i64_cnt, C.f64_cnt,
                                   C.str_cnt, C.dep_cnt,
                                   opts != NULL ? opts->param_count : 0u, &max_stack);
    if (vr != LNV_OK) {
        bc_set_err_(&C, vr, vr == LNV_ERR_LIMIT_EXCEEDED ? "LNVL4004" : "LNVL4001",
                    0u, C.src_len, "compiled binding bytecode failed stack/safety verification", NULL);
        goto fail;
    }

    /* Compact output buffers to exact counts so destroy() knows exact sizes. */
    out_prog->code = (uint8_t *)lnv_alloc(alloc, C.code_len, 1u);
    if (out_prog->code == NULL) {
        bc_set_err_(&C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
        goto fail;
    }
    memcpy(out_prog->code, C.code, C.code_len);
    out_prog->code_len = C.code_len;

    if (C.i64_cnt > 0u) {
        out_prog->i64_consts = (int64_t *)lnv_alloc(alloc, (size_t)C.i64_cnt * sizeof(int64_t), LNV_ALIGNOF(int64_t));
        if (out_prog->i64_consts == NULL) {
            lnvl_bind_prog_destroy(alloc, out_prog);
            bc_set_err_(&C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            goto fail;
        }
        memcpy(out_prog->i64_consts, C.i64s, (size_t)C.i64_cnt * sizeof(int64_t));
        out_prog->i64_count = C.i64_cnt;
    }
    if (C.f64_cnt > 0u) {
        out_prog->f64_consts = (double *)lnv_alloc(alloc, (size_t)C.f64_cnt * sizeof(double), LNV_ALIGNOF(double));
        if (out_prog->f64_consts == NULL) {
            lnvl_bind_prog_destroy(alloc, out_prog);
            bc_set_err_(&C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            goto fail;
        }
        memcpy(out_prog->f64_consts, C.f64s, (size_t)C.f64_cnt * sizeof(double));
        out_prog->f64_count = C.f64_cnt;
    }
    if (C.str_cnt > 0u) {
        out_prog->str_consts = (char **)lnv_alloc(alloc, (size_t)C.str_cnt * sizeof(char *), LNV_ALIGNOF(char *));
        out_prog->str_lens = (uint32_t *)lnv_alloc(alloc, (size_t)C.str_cnt * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (out_prog->str_consts == NULL || out_prog->str_lens == NULL) {
            if (out_prog->str_consts != NULL) lnv_free(alloc, out_prog->str_consts, (size_t)C.str_cnt * sizeof(char *), LNV_ALIGNOF(char *));
            if (out_prog->str_lens != NULL) lnv_free(alloc, out_prog->str_lens, (size_t)C.str_cnt * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            out_prog->str_consts = NULL;
            out_prog->str_lens = NULL;
            lnvl_bind_prog_destroy(alloc, out_prog);
            bc_set_err_(&C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            goto fail;
        }
        memcpy(out_prog->str_consts, C.strs, (size_t)C.str_cnt * sizeof(char *));
        memcpy(out_prog->str_lens, C.str_lens, (size_t)C.str_cnt * sizeof(uint32_t));
        out_prog->str_count = C.str_cnt;
        /* Ownership of individual string buffers transferred to out_prog. */
        lnv_free(alloc, C.strs, (size_t)C.str_cap * sizeof(char *), LNV_ALIGNOF(char *));
        lnv_free(alloc, C.str_lens, (size_t)C.str_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        C.strs = NULL; C.str_lens = NULL; C.str_cnt = 0u; C.str_cap = 0u;
    }
    if (C.dep_cnt > 0u) {
        out_prog->dep_paths = (char **)lnv_alloc(alloc, (size_t)C.dep_cnt * sizeof(char *), LNV_ALIGNOF(char *));
        if (out_prog->dep_paths == NULL) {
            lnvl_bind_prog_destroy(alloc, out_prog);
            bc_set_err_(&C, LNV_ERR_OUT_OF_MEMORY, "LNVL4004", 0u, 0u, "out of memory", NULL);
            goto fail;
        }
        memcpy(out_prog->dep_paths, C.deps, (size_t)C.dep_cnt * sizeof(char *));
        out_prog->dep_count = C.dep_cnt;
        lnv_free(alloc, C.deps, (size_t)C.dep_cap * sizeof(char *), LNV_ALIGNOF(char *));
        C.deps = NULL; C.dep_cnt = 0u; C.dep_cap = 0u;
    }

    out_prog->max_stack = max_stack;
    out_prog->is_pure_path = is_pure_path;
    out_prog->uses_repeat_item = C.uses_repeat_item;
    out_prog->uses_repeat_index = C.uses_repeat_index;

    bc_free_temp_(&C);
    bc_free_pools_(&C);
    return LNV_OK;

fail:
    if (out_err != NULL && C.has_err) *out_err = C.err;
    bc_free_temp_(&C);
    bc_free_pools_(&C);
    return C.has_err ? C.err_res : LNV_ERR_PARSE;
}

void lnvl_bind_prog_destroy(const LnvAllocator *alloc, LnvlBindProg *prog)
{
    uint32_t i;
    if (alloc == NULL || prog == NULL) return;
    if (prog->code != NULL) lnv_free(alloc, prog->code, prog->code_len, 1u);
    if (prog->i64_consts != NULL) lnv_free(alloc, prog->i64_consts, (size_t)prog->i64_count * sizeof(int64_t), LNV_ALIGNOF(int64_t));
    if (prog->f64_consts != NULL) lnv_free(alloc, prog->f64_consts, (size_t)prog->f64_count * sizeof(double), LNV_ALIGNOF(double));
    if (prog->str_consts != NULL) {
        for (i = 0u; i < prog->str_count; i++) {
            if (prog->str_consts[i] != NULL) lnv_free(alloc, prog->str_consts[i], (size_t)prog->str_lens[i] + 1u, 1u);
        }
        lnv_free(alloc, prog->str_consts, (size_t)prog->str_count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (prog->str_lens != NULL) lnv_free(alloc, prog->str_lens, (size_t)prog->str_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (prog->dep_paths != NULL) {
        for (i = 0u; i < prog->dep_count; i++) {
            if (prog->dep_paths[i] != NULL) lnv_free(alloc, prog->dep_paths[i], strlen(prog->dep_paths[i]) + 1u, 1u);
        }
        lnv_free(alloc, prog->dep_paths, (size_t)prog->dep_count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    memset(prog, 0, sizeof(*prog));
}
