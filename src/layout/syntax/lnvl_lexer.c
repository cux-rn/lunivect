/*
 * Lunivect Layout Syntax - single-pass UTF-8 lossless lexer & literal decoder (T3-LAY-01, RFC-0015).
 * SPDX-License-Identifier: MIT
 *
 * Strictly validates UTF-8, BOM position (offset 0 only), Lua 5.4/5.5 short & long strings,
 * all escape sequences (\n\t\r\a\b\f\v\\\"\' \<nl> \xHH \ddd \u{...} \z), decimal & hex numbers,
 * line/block comments, and line-1 version pragma (--! lnvl <N>).
 * Every byte of the input is covered by exactly one token (zero gaps, zero overlaps).
 */
#include "lnvl_syntax_internal.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>

/* ==== Character Class Helpers (pure ASCII, locale-independent) =============================== */

static bool lnvl_is_alpha_(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool lnvl_is_digit_(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static bool lnvl_is_alnum_(unsigned char c)
{
    return lnvl_is_alpha_(c) || lnvl_is_digit_(c);
}

static bool lnvl_is_hex_(unsigned char c)
{
    return lnvl_is_digit_(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static uint32_t lnvl_hex_val_(unsigned char c)
{
    if (c >= '0' && c <= '9') return (uint32_t)(c - '0');
    if (c >= 'a' && c <= 'f') return (uint32_t)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (uint32_t)(c - 'A' + 10);
    return 0u;
}

static bool lnvl_is_ws_(unsigned char c)
{
    return c == ' ' || c == '\t';
}

static bool lnvl_is_newline_(unsigned char c)
{
    return c == '\n' || c == '\r';
}

/* Decode one UTF-8 codepoint strictly (rejects overlong, surrogates, > U+10FFFF). Returns byte len (1..4) or 0. */
static uint32_t lnvl_utf8_step_(const unsigned char *s, uint32_t rem, uint32_t *out_cp)
{
    unsigned char b0;
    if (rem == 0u) return 0u;
    b0 = s[0];
    if (b0 < 0x80u) {
        if (out_cp != NULL) *out_cp = (uint32_t)b0;
        return 1u;
    }
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        if (rem < 2u || (s[1] & 0xC0u) != 0x80u) return 0u;
        if (out_cp != NULL) *out_cp = (((uint32_t)b0 & 0x1Fu) << 6) | ((uint32_t)s[1] & 0x3Fu);
        return 2u;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        uint32_t cp;
        if (rem < 3u || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u) return 0u;
        cp = (((uint32_t)b0 & 0x0Fu) << 12) | (((uint32_t)s[1] & 0x3Fu) << 6) | ((uint32_t)s[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0u;
        if (out_cp != NULL) *out_cp = cp;
        return 3u;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        uint32_t cp;
        if (rem < 4u || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) {
            return 0u;
        }
        cp = (((uint32_t)b0 & 0x07u) << 18) | (((uint32_t)s[1] & 0x3Fu) << 12)
           | (((uint32_t)s[2] & 0x3Fu) << 6) | ((uint32_t)s[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0u;
        if (out_cp != NULL) *out_cp = cp;
        return 4u;
    }
    return 0u;
}

/* ==== Lexer State & Buffer Growth ============================================================ */

typedef struct LnvlLexer_ {
    const LnvAllocator *alloc;
    const char         *src;
    uint32_t            end_off;
    uint32_t            pos;

    LnvlToken          *tokens;
    uint32_t            tok_count;
    uint32_t            tok_cap;

    LnvlDiag           *diags;
    uint32_t            diag_count;
    uint32_t            diag_cap;

    uint32_t            version_major;
    bool                has_version_pragma;
    bool                oom;
} LnvlLexer_;

static void lnvl_lex_push_tok_(LnvlLexer_ *L, LnvlTokenKind kind, LnvlIntrinsicKind ik,
                               uint32_t off, uint32_t len, uint32_t flags)
{
    if (L->oom) return;
    if (L->tok_count == L->tok_cap) {
        uint32_t new_cap = L->tok_cap == 0u ? 128u : L->tok_cap * 2u;
        size_t old_bytes, new_bytes;
        LnvlToken *nt;
        if (new_cap < L->tok_cap
            || lnv_mul_overflow_size((size_t)L->tok_cap, sizeof(LnvlToken), &old_bytes)
            || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvlToken), &new_bytes)) {
            L->oom = true;
            return;
        }
        nt = (LnvlToken *)lnv_realloc(L->alloc, L->tokens, old_bytes, new_bytes, LNV_ALIGNOF(LnvlToken));
        if (nt == NULL) {
            L->oom = true;
            return;
        }
        L->tokens = nt;
        L->tok_cap = new_cap;
    }
    L->tokens[L->tok_count].kind = kind;
    L->tokens[L->tok_count].intrinsic_kind = ik;
    L->tokens[L->tok_count].offset = off;
    L->tokens[L->tok_count].length = len;
    L->tokens[L->tok_count].flags = flags;
    L->tok_count++;
}

static void lnvl_lex_diag_(LnvlLexer_ *L, const char *code, LnvlDiagSeverity sev,
                           uint32_t off, uint32_t len, const char *msg, const char *hint)
{
    LnvlDiag *d;
    if (L->oom || L->diag_count >= LNVL_MAX_DIAGNOSTICS) return;
    if (L->diag_count == L->diag_cap) {
        uint32_t new_cap = L->diag_cap == 0u ? 16u : L->diag_cap * 2u;
        size_t old_bytes, new_bytes;
        LnvlDiag *nd;
        if (new_cap > LNVL_MAX_DIAGNOSTICS) new_cap = LNVL_MAX_DIAGNOSTICS;
        if (lnv_mul_overflow_size((size_t)L->diag_cap, sizeof(LnvlDiag), &old_bytes)
            || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvlDiag), &new_bytes)) {
            L->oom = true;
            return;
        }
        nd = (LnvlDiag *)lnv_realloc(L->alloc, L->diags, old_bytes, new_bytes, LNV_ALIGNOF(LnvlDiag));
        if (nd == NULL) {
            L->oom = true;
            return;
        }
        L->diags = nd;
        L->diag_cap = new_cap;
    }
    d = &L->diags[L->diag_count++];
    memset(d, 0, sizeof(*d));
    snprintf(d->code, sizeof(d->code), "%s", code != NULL ? code : "LNVL1005");
    d->severity = sev;
    d->offset = off;
    d->length = len;
    if (msg != NULL) snprintf(d->message, sizeof(d->message), "%s", msg);
    if (hint != NULL) snprintf(d->hint, sizeof(d->hint), "%s", hint);
}

/* ==== Keyword & Intrinsic Classification ===================================================== */

static bool lnvl_str_eq_(const char *s, uint32_t len, const char *lit)
{
    size_t l = strlen(lit);
    return (size_t)len == l && memcmp(s, lit, l) == 0;
}

static void lnvl_classify_word_(const char *s, uint32_t len,
                                LnvlTokenKind *out_kind, LnvlIntrinsicKind *out_ik)
{
    *out_ik = LNVL_INTRINSIC_NONE;

    if (lnvl_str_eq_(s, len, "return")) { *out_kind = LNVL_TOK_KW_RETURN; return; }
    if (lnvl_str_eq_(s, len, "true"))   { *out_kind = LNVL_TOK_KW_TRUE;   return; }
    if (lnvl_str_eq_(s, len, "false"))  { *out_kind = LNVL_TOK_KW_FALSE;  return; }
    if (lnvl_str_eq_(s, len, "nil"))    { *out_kind = LNVL_TOK_KW_NIL;    return; }

    /* Seven frozen intrinsics (specs/layout.ebnf v1.0). */
    if (lnvl_str_eq_(s, len, "bind"))  { *out_kind = LNVL_TOK_INTRINSIC; *out_ik = LNVL_INTRINSIC_BIND;  return; }
    if (lnvl_str_eq_(s, len, "res"))   { *out_kind = LNVL_TOK_INTRINSIC; *out_ik = LNVL_INTRINSIC_RES;   return; }
    if (lnvl_str_eq_(s, len, "theme")) { *out_kind = LNVL_TOK_INTRINSIC; *out_ik = LNVL_INTRINSIC_THEME; return; }
    if (lnvl_str_eq_(s, len, "tr"))    { *out_kind = LNVL_TOK_INTRINSIC; *out_ik = LNVL_INTRINSIC_TR;    return; }
    if (lnvl_str_eq_(s, len, "cmd"))   { *out_kind = LNVL_TOK_INTRINSIC; *out_ik = LNVL_INTRINSIC_CMD;   return; }
    if (lnvl_str_eq_(s, len, "param")) { *out_kind = LNVL_TOK_INTRINSIC; *out_ik = LNVL_INTRINSIC_PARAM; return; }
    if (lnvl_str_eq_(s, len, "style")) { *out_kind = LNVL_TOK_INTRINSIC; *out_ik = LNVL_INTRINSIC_STYLE; return; }

    /* Remaining Lua 5.4/5.5 reserved words. */
    if (lnvl_str_eq_(s, len, "and") || lnvl_str_eq_(s, len, "break") || lnvl_str_eq_(s, len, "do")
        || lnvl_str_eq_(s, len, "else") || lnvl_str_eq_(s, len, "elseif") || lnvl_str_eq_(s, len, "end")
        || lnvl_str_eq_(s, len, "for") || lnvl_str_eq_(s, len, "function") || lnvl_str_eq_(s, len, "goto")
        || lnvl_str_eq_(s, len, "if") || lnvl_str_eq_(s, len, "in") || lnvl_str_eq_(s, len, "local")
        || lnvl_str_eq_(s, len, "not") || lnvl_str_eq_(s, len, "or") || lnvl_str_eq_(s, len, "repeat")
        || lnvl_str_eq_(s, len, "then") || lnvl_str_eq_(s, len, "until") || lnvl_str_eq_(s, len, "while")) {
        *out_kind = LNVL_TOK_KW_RESERVED;
        return;
    }

    *out_kind = LNVL_TOK_IDENT;
}

LnvlTokenKind lnvl_word_kind(const char *word, uint32_t len)
{
    LnvlTokenKind kind;
    LnvlIntrinsicKind ik;
    lnvl_classify_word_(word, len, &kind, &ik);
    return kind;
}

/* ==== Long Bracket Helper: checks `[=*[` at `pos`, returns eq_count or -1 ==================== */

static int lnvl_match_open_long_bracket_(const char *src, uint32_t pos, uint32_t end_off)
{
    uint32_t p = pos;
    int eqs = 0;
    if (p >= end_off || src[p] != '[') return -1;
    p++;
    while (p < end_off && src[p] == '=') {
        eqs++;
        p++;
        if (eqs > 1024) return -1;
    }
    if (p < end_off && src[p] == '[') return eqs;
    return -1;
}

static bool lnvl_scan_long_body_(LnvlLexer_ *L, uint32_t start_off, int eqs, bool is_comment)
{
    uint32_t p = L->pos;
    bool closed = false;
    bool had_utf8_err = false;

    while (p < L->end_off) {
        unsigned char c = (unsigned char)L->src[p];
        if (c == ']') {
            uint32_t q = p + 1u;
            int cnt = 0;
            while (q < L->end_off && L->src[q] == '=' && cnt < eqs) {
                cnt++;
                q++;
            }
            if (cnt == eqs && q < L->end_off && L->src[q] == ']') {
                p = q + 1u;
                closed = true;
                break;
            }
            p++;
            continue;
        }
        if (c >= 0x80u) {
            uint32_t cp = 0u;
            uint32_t step = lnvl_utf8_step_((const unsigned char *)L->src + p, L->end_off - p, &cp);
            if (step == 0u) {
                if (!had_utf8_err) {
                    lnvl_lex_diag_(L, "LNVL1001", LNVL_DIAG_ERROR, p, 1u,
                                   "invalid UTF-8 byte sequence", "save the file as valid UTF-8");
                    had_utf8_err = true;
                }
                p++;
            } else {
                if (cp == 0xFEFFu && p != 0u && !had_utf8_err) {
                    lnvl_lex_diag_(L, "LNVL1001", LNVL_DIAG_ERROR, p, step,
                                   "UTF-8 BOM is only permitted at byte offset 0",
                                   "remove embedded BOM character");
                    had_utf8_err = true;
                }
                p += step;
            }
        } else {
            p++;
        }
    }

    L->pos = p;
    if (!closed) {
        lnvl_lex_diag_(L, "LNVL1002", LNVL_DIAG_ERROR, start_off, p - start_off,
                       is_comment ? "unterminated long block comment" : "unterminated long string literal",
                       "close the matching ]=...] bracket");
    }
    return closed && !had_utf8_err;
}

/* ==== Short String Scanner =================================================================== */

static void lnvl_scan_short_string_(LnvlLexer_ *L)
{
    uint32_t start = L->pos;
    unsigned char quote = (unsigned char)L->src[start];
    uint32_t p = start + 1u;
    bool closed = false;
    bool has_err = false;

    while (p < L->end_off) {
        unsigned char c = (unsigned char)L->src[p];
        if (c == quote) {
            p++;
            closed = true;
            break;
        }
        if (c == '\n' || c == '\r') {
            /* Unescaped newline terminates a malformed short string without consuming newline. */
            break;
        }
        if (c == '\\') {
            uint32_t esc_off = p;
            p++;
            if (p >= L->end_off) {
                lnvl_lex_diag_(L, "LNVL1002", LNVL_DIAG_ERROR, start, p - start,
                               "unterminated string escape at end of file", "close the string literal");
                has_err = true;
                break;
            }
            {
                unsigned char e = (unsigned char)L->src[p];
                if (e == 'n' || e == 't' || e == 'r' || e == 'a' || e == 'b' || e == 'f'
                    || e == 'v' || e == '\\' || e == '"' || e == '\'') {
                    p++;
                } else if (e == '\n' || e == '\r') {
                    if (e == '\r' && p + 1u < L->end_off && L->src[p + 1u] == '\n') p += 2u;
                    else p++;
                } else if (e == 'z') {
                    p++;
                    while (p < L->end_off) {
                        unsigned char ws = (unsigned char)L->src[p];
                        if (ws == ' ' || ws == '\t' || ws == '\r' || ws == '\n' || ws == '\v' || ws == '\f') {
                            p++;
                        } else {
                            break;
                        }
                    }
                } else if (e == 'x') {
                    if (p + 2u < L->end_off
                        && lnvl_is_hex_((unsigned char)L->src[p + 1u])
                        && lnvl_is_hex_((unsigned char)L->src[p + 2u])) {
                        p += 3u;
                    } else {
                        lnvl_lex_diag_(L, "LNVL1003", LNVL_DIAG_ERROR, esc_off,
                                       (p + 1u <= L->end_off) ? (p - esc_off + 1u) : 1u,
                                       "hexadecimal escape requires exactly two hex digits (\\xHH)",
                                       "use two hex digits such as \\x20");
                        has_err = true;
                        p++;
                    }
                } else if (lnvl_is_digit_(e)) {
                    uint32_t val = (uint32_t)(e - '0');
                    uint32_t digs = 1u;
                    p++;
                    while (digs < 3u && p < L->end_off && lnvl_is_digit_((unsigned char)L->src[p])) {
                        val = val * 10u + (uint32_t)(L->src[p] - '0');
                        p++;
                        digs++;
                    }
                    if (val > 255u) {
                        lnvl_lex_diag_(L, "LNVL1003", LNVL_DIAG_ERROR, esc_off, p - esc_off,
                                       "decimal escape sequence exceeds 255",
                                       "use a decimal value in 0..255 or \\u{...}");
                        has_err = true;
                    }
                } else if (e == 'u') {
                    p++;
                    if (p < L->end_off && L->src[p] == '{') {
                        uint32_t cp = 0u;
                        uint32_t hex_cnt = 0u;
                        bool overflow = false;
                        p++;
                        while (p < L->end_off && lnvl_is_hex_((unsigned char)L->src[p])) {
                            if (hex_cnt < 8u) {
                                cp = (cp << 4) | lnvl_hex_val_((unsigned char)L->src[p]);
                            } else {
                                overflow = true;
                            }
                            hex_cnt++;
                            p++;
                        }
                        if (p < L->end_off && L->src[p] == '}' && hex_cnt > 0u) {
                            p++;
                            if (overflow || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                                lnvl_lex_diag_(L, "LNVL1003", LNVL_DIAG_ERROR, esc_off, p - esc_off,
                                               "unicode escape codepoint out of valid UTF-8 scalar range",
                                               "use a scalar value in 0..10FFFF excluding D800..DFFF");
                                has_err = true;
                            }
                        } else {
                            if (p < L->end_off && L->src[p] == '}') p++;
                            lnvl_lex_diag_(L, "LNVL1003", LNVL_DIAG_ERROR, esc_off, p - esc_off,
                                           "malformed unicode escape (expected \\u{HEX})",
                                           "write \\u{1F600} with one or more hex digits");
                            has_err = true;
                        }
                    } else {
                        lnvl_lex_diag_(L, "LNVL1003", LNVL_DIAG_ERROR, esc_off, p - esc_off,
                                       "unicode escape requires braces: \\u{HEX}",
                                       "wrap hex digits in braces");
                        has_err = true;
                    }
                } else {
                    lnvl_lex_diag_(L, "LNVL1003", LNVL_DIAG_ERROR, esc_off, 2u,
                                   "invalid escape sequence in string literal",
                                   "use a valid Lua escape (\\n, \\t, \\\\, \\\", \\', \\xHH, \\u{...})");
                    has_err = true;
                    p++;
                }
            }
            continue;
        }
        if (c >= 0x80u) {
            uint32_t cp = 0u;
            uint32_t step = lnvl_utf8_step_((const unsigned char *)L->src + p, L->end_off - p, &cp);
            if (step == 0u) {
                lnvl_lex_diag_(L, "LNVL1001", LNVL_DIAG_ERROR, p, 1u,
                               "invalid UTF-8 byte in string literal", "save the file as valid UTF-8");
                has_err = true;
                p++;
            } else {
                if (cp == 0xFEFFu && p != 0u) {
                    lnvl_lex_diag_(L, "LNVL1001", LNVL_DIAG_ERROR, p, step,
                                   "UTF-8 BOM is only permitted at byte offset 0",
                                   "remove embedded BOM character");
                    has_err = true;
                }
                p += step;
            }
        } else {
            p++;
        }
    }

    if (!closed) {
        lnvl_lex_diag_(L, "LNVL1002", LNVL_DIAG_ERROR, start, p - start,
                       "unterminated string literal", "add matching closing quote");
        has_err = true;
    }

    L->pos = p;
    lnvl_lex_push_tok_(L, LNVL_TOK_STRING, LNVL_INTRINSIC_NONE, start, p - start,
                       has_err ? LNVL_TOK_FLAG_ERROR : 0u);
}

/* ==== Number Scanner (decimal & Lua hexadecimal floating/integer literals) =================== */

static void lnvl_scan_number_(LnvlLexer_ *L)
{
    uint32_t start = L->pos;
    uint32_t p = start;
    bool is_hex = false;
    bool has_err = false;
    bool has_digits = false;

    if (p + 1u < L->end_off && L->src[p] == '0' && (L->src[p + 1u] == 'x' || L->src[p + 1u] == 'X')) {
        is_hex = true;
        p += 2u;
        while (p < L->end_off && lnvl_is_hex_((unsigned char)L->src[p])) {
            has_digits = true;
            p++;
        }
        if (p < L->end_off && L->src[p] == '.') {
            p++;
            while (p < L->end_off && lnvl_is_hex_((unsigned char)L->src[p])) {
                has_digits = true;
                p++;
            }
        }
        if (!has_digits) {
            has_err = true;
        }
        if (p < L->end_off && (L->src[p] == 'p' || L->src[p] == 'P')) {
            bool exp_digits = false;
            p++;
            if (p < L->end_off && (L->src[p] == '+' || L->src[p] == '-')) p++;
            while (p < L->end_off && lnvl_is_digit_((unsigned char)L->src[p])) {
                exp_digits = true;
                p++;
            }
            if (!exp_digits) has_err = true;
        }
    } else {
        while (p < L->end_off && lnvl_is_digit_((unsigned char)L->src[p])) {
            has_digits = true;
            p++;
        }
        if (p < L->end_off && L->src[p] == '.') {
            p++;
            while (p < L->end_off && lnvl_is_digit_((unsigned char)L->src[p])) {
                has_digits = true;
                p++;
            }
        }
        if (!has_digits) {
            has_err = true;
        }
        if (p < L->end_off && (L->src[p] == 'e' || L->src[p] == 'E')) {
            bool exp_digits = false;
            p++;
            if (p < L->end_off && (L->src[p] == '+' || L->src[p] == '-')) p++;
            while (p < L->end_off && lnvl_is_digit_((unsigned char)L->src[p])) {
                exp_digits = true;
                p++;
            }
            if (!exp_digits) has_err = true;
        }
    }

    /* Trailing identifier chars immediately glued to a number (e.g. `123abc` or `0x1g`) are malformed! */
    if (p < L->end_off && (lnvl_is_alnum_((unsigned char)L->src[p]) || L->src[p] == '.')) {
        has_err = true;
        while (p < L->end_off && (lnvl_is_alnum_((unsigned char)L->src[p]) || L->src[p] == '.')) {
            p++;
        }
    }

    /* Check numeric overflow / finite range. */
    if (!has_err) {
        LnvlStr num_str;
        double dv = 0.0;
        num_str.data = L->src + start;
        num_str.len = p - start;
        if (!lnvl_parse_number_f64(num_str, false, &dv) || !isfinite(dv)) {
            has_err = true;
        }
    }

    if (has_err) {
        lnvl_lex_diag_(L, "LNVL1004", LNVL_DIAG_ERROR, start, p - start,
                       "malformed or overflowing numeric literal",
                       "check decimal/hexadecimal syntax and range");
    }

    L->pos = p;
    lnvl_lex_push_tok_(L, LNVL_TOK_NUMBER, LNVL_INTRINSIC_NONE, start, p - start,
                       (has_err ? LNVL_TOK_FLAG_ERROR : 0u) | (is_hex ? LNVL_TOK_FLAG_HEX_NUMBER : 0u));
}

/* ==== Main Range Lexer ======================================================================= */

LnvResult lnvl_lex_range_(const LnvAllocator *alloc, const char *src, uint32_t total_len,
                          uint32_t start_off, uint32_t end_off, bool at_file_start,
                          LnvlLexResult *out)
{
    LnvlLexer_ L;
    bool on_first_line = at_file_start;
    bool saw_non_bom_on_line1 = false;

    if (alloc == NULL || out == NULL || (total_len > 0u && src == NULL)
        || start_off > end_off || end_off > total_len) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    memset(out, 0, sizeof(*out));
    memset(&L, 0, sizeof(L));
    L.alloc = alloc;
    L.src = src;
    L.end_off = end_off;
    L.pos = start_off;

    /* Pre-size token buffer from range length to avoid repeated reallocs on large files. */
    if (end_off > start_off) {
        uint32_t est = (end_off - start_off) / 6u + 32u;
        size_t bytes = 0u;
        if (!lnv_mul_overflow_size((size_t)est, sizeof(LnvlToken), &bytes)) {
            LnvlToken *init_t = (LnvlToken *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvlToken));
            if (init_t != NULL) {
                L.tokens = init_t;
                L.tok_cap = est;
            }
        }
    }

    /* Leading UTF-8 BOM permitted ONLY at byte offset 0 (RFC-0015 §2.1). */
    if (at_file_start && L.pos == 0u && end_off >= 3u
        && (unsigned char)src[0] == 0xEFu
        && (unsigned char)src[1] == 0xBBu
        && (unsigned char)src[2] == 0xBFu) {
        lnvl_lex_push_tok_(&L, LNVL_TOK_BOM, LNVL_INTRINSIC_NONE, 0u, 3u, 0u);
        L.pos = 3u;
    }

    while (L.pos < L.end_off && !L.oom) {
        uint32_t start = L.pos;
        unsigned char c = (unsigned char)L.src[start];

        /* Horizontal whitespace. */
        if (lnvl_is_ws_(c)) {
            uint32_t p = start + 1u;
            while (p < L.end_off && lnvl_is_ws_((unsigned char)L.src[p])) p++;
            L.pos = p;
            lnvl_lex_push_tok_(&L, LNVL_TOK_WS, LNVL_INTRINSIC_NONE, start, p - start, 0u);
            saw_non_bom_on_line1 = true;
            continue;
        }

        /* Newline (\r\n, \n, or \r). */
        if (lnvl_is_newline_(c)) {
            uint32_t len = (c == '\r' && start + 1u < L.end_off && L.src[start + 1u] == '\n') ? 2u : 1u;
            L.pos = start + len;
            lnvl_lex_push_tok_(&L, LNVL_TOK_NEWLINE, LNVL_INTRINSIC_NONE, start, len, 0u);
            on_first_line = false;
            continue;
        }

        /* Comments & line-1 version pragma (`--! lnvl <N>`). */
        if (c == '-' && start + 1u < L.end_off && L.src[start + 1u] == '-') {
            /* Check line-1 version pragma BEFORE general comment. */
            if (on_first_line && !saw_non_bom_on_line1
                && start + 2u < L.end_off && L.src[start + 2u] == '!') {
                uint32_t p = start + 3u;
                uint32_t line_end = start + 3u;
                while (line_end < L.end_off && !lnvl_is_newline_((unsigned char)L.src[line_end])) {
                    line_end++;
                }
                /* Parse `--! <ws> lnvl <ws> <digits> [ws]`. */
                if (p < line_end && lnvl_is_ws_((unsigned char)L.src[p])) {
                    while (p < line_end && lnvl_is_ws_((unsigned char)L.src[p])) p++;
                    if (p + 4u <= line_end && memcmp(L.src + p, "lnvl", 4u) == 0) {
                        p += 4u;
                        if (p < line_end && lnvl_is_ws_((unsigned char)L.src[p])) {
                            uint64_t ver = 0u;
                            uint32_t vdigits = 0u;
                            while (p < line_end && lnvl_is_ws_((unsigned char)L.src[p])) p++;
                            while (p < line_end && lnvl_is_digit_((unsigned char)L.src[p])) {
                                if (ver < 1000000ULL) ver = ver * 10u + (uint64_t)(L.src[p] - '0');
                                vdigits++;
                                p++;
                            }
                            while (p < line_end && lnvl_is_ws_((unsigned char)L.src[p])) p++;
                            if (vdigits > 0u && p == line_end) {
                                L.has_version_pragma = true;
                                L.version_major = (uint32_t)ver;
                                if (ver != 1u) {
                                    lnvl_lex_diag_(&L, "LNVL1009", LNVL_DIAG_ERROR, start, line_end - start,
                                                   "unsupported .lnvl major version (only v1 is supported)",
                                                   "use '--! lnvl 1'");
                                }
                                L.pos = line_end;
                                lnvl_lex_push_tok_(&L, LNVL_TOK_VERSION_PRAGMA, LNVL_INTRINSIC_NONE,
                                                   start, line_end - start,
                                                   ver != 1u ? LNVL_TOK_FLAG_ERROR : 0u);
                                saw_non_bom_on_line1 = true;
                                continue;
                            }
                        }
                    }
                }
            }

            /* Check long block comment `--[=*[`. */
            {
                int eqs = lnvl_match_open_long_bracket_(L.src, start + 2u, L.end_off);
                if (eqs >= 0) {
                    bool ok;
                    L.pos = start + 2u + (uint32_t)eqs + 2u;
                    ok = lnvl_scan_long_body_(&L, start, eqs, true);
                    lnvl_lex_push_tok_(&L, LNVL_TOK_COMMENT, LNVL_INTRINSIC_NONE,
                                       start, L.pos - start, ok ? 0u : LNVL_TOK_FLAG_ERROR);
                    on_first_line = false;
                    continue;
                }
            }

            /* Single-line comment `--...` until newline (validate UTF-8 inside comment). */
            {
                uint32_t p = start + 2u;
                bool had_err = false;
                while (p < L.end_off && !lnvl_is_newline_((unsigned char)L.src[p])) {
                    unsigned char ch = (unsigned char)L.src[p];
                    if (ch >= 0x80u) {
                        uint32_t cp = 0u;
                        uint32_t step = lnvl_utf8_step_((const unsigned char *)L.src + p, L.end_off - p, &cp);
                        if (step == 0u) {
                            if (!had_err) {
                                lnvl_lex_diag_(&L, "LNVL1001", LNVL_DIAG_ERROR, p, 1u,
                                               "invalid UTF-8 byte in comment", "save the file as valid UTF-8");
                                had_err = true;
                            }
                            p++;
                        } else {
                            if (cp == 0xFEFFu && p != 0u && !had_err) {
                                lnvl_lex_diag_(&L, "LNVL1001", LNVL_DIAG_ERROR, p, step,
                                               "UTF-8 BOM is only permitted at byte offset 0",
                                               "remove embedded BOM character");
                                had_err = true;
                            }
                            p += step;
                        }
                    } else {
                        p++;
                    }
                }
                L.pos = p;
                lnvl_lex_push_tok_(&L, LNVL_TOK_COMMENT, LNVL_INTRINSIC_NONE,
                                   start, p - start, had_err ? LNVL_TOK_FLAG_ERROR : 0u);
                saw_non_bom_on_line1 = true;
                continue;
            }
        }

        saw_non_bom_on_line1 = true;

        /* Short string. */
        if (c == '"' || c == '\'') {
            lnvl_scan_short_string_(&L);
            continue;
        }

        /* Long string `[=*[` vs `[` punctuation. */
        if (c == '[') {
            int eqs = lnvl_match_open_long_bracket_(L.src, start, L.end_off);
            if (eqs >= 0) {
                bool ok;
                L.pos = start + (uint32_t)eqs + 2u;
                ok = lnvl_scan_long_body_(&L, start, eqs, false);
                lnvl_lex_push_tok_(&L, LNVL_TOK_STRING, LNVL_INTRINSIC_NONE, start, L.pos - start,
                                   LNVL_TOK_FLAG_LONG_STRING | (ok ? 0u : LNVL_TOK_FLAG_ERROR));
                continue;
            }
            L.pos = start + 1u;
            lnvl_lex_push_tok_(&L, LNVL_TOK_LBRACKET, LNVL_INTRINSIC_NONE, start, 1u, 0u);
            continue;
        }

        /* Numbers: digit... or `.digit...`. */
        if (lnvl_is_digit_(c)
            || (c == '.' && start + 1u < L.end_off && lnvl_is_digit_((unsigned char)L.src[start + 1u]))) {
            lnvl_scan_number_(&L);
            continue;
        }

        /* Identifiers / keywords / intrinsics. */
        if (lnvl_is_alpha_(c)) {
            uint32_t p = start + 1u;
            LnvlTokenKind kind = LNVL_TOK_IDENT;
            LnvlIntrinsicKind ik = LNVL_INTRINSIC_NONE;
            while (p < L.end_off && lnvl_is_alnum_((unsigned char)L.src[p])) p++;
            lnvl_classify_word_(L.src + start, p - start, &kind, &ik);
            L.pos = p;
            lnvl_lex_push_tok_(&L, kind, ik, start, p - start, 0u);
            continue;
        }

        /* Single-character punctuation. */
        switch (c) {
        case '{': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_LBRACE,   0u, start, 1u, 0u); continue;
        case '}': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_RBRACE,   0u, start, 1u, 0u); continue;
        case ']': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_RBRACKET, 0u, start, 1u, 0u); continue;
        case '(': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_LPAREN,   0u, start, 1u, 0u); continue;
        case ')': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_RPAREN,   0u, start, 1u, 0u); continue;
        case '=': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_EQ,       0u, start, 1u, 0u); continue;
        case ',': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_COMMA,    0u, start, 1u, 0u); continue;
        case ';': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_SEMI,     0u, start, 1u, 0u); continue;
        case '.': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_DOT,      0u, start, 1u, 0u); continue;
        case '-': L.pos = start + 1u; lnvl_lex_push_tok_(&L, LNVL_TOK_MINUS,    0u, start, 1u, 0u); continue;
        default: break;
        }

        /* Invalid UTF-8 or unknown character. */
        if (c >= 0x80u) {
            uint32_t cp = 0u;
            uint32_t step = lnvl_utf8_step_((const unsigned char *)L.src + start, L.end_off - start, &cp);
            if (step == 0u) {
                lnvl_lex_diag_(&L, "LNVL1001", LNVL_DIAG_ERROR, start, 1u,
                               "invalid UTF-8 byte sequence", "save the file as valid UTF-8");
                L.pos = start + 1u;
                lnvl_lex_push_tok_(&L, LNVL_TOK_ERROR, 0u, start, 1u, LNVL_TOK_FLAG_ERROR);
            } else if (cp == 0xFEFFu) {
                lnvl_lex_diag_(&L, "LNVL1001", LNVL_DIAG_ERROR, start, step,
                               "UTF-8 BOM is only permitted at byte offset 0",
                               "remove embedded BOM character");
                L.pos = start + step;
                lnvl_lex_push_tok_(&L, LNVL_TOK_ERROR, 0u, start, step, LNVL_TOK_FLAG_ERROR);
            } else {
                lnvl_lex_diag_(&L, "LNVL1005", LNVL_DIAG_ERROR, start, step,
                               "unexpected non-ASCII character outside string or comment",
                               "identifiers must use ASCII letters, digits, and '_'");
                L.pos = start + step;
                lnvl_lex_push_tok_(&L, LNVL_TOK_ERROR, 0u, start, step, LNVL_TOK_FLAG_ERROR);
            }
        } else {
            char msg[64];
            snprintf(msg, sizeof(msg), "unexpected character (0x%02X)", (unsigned)c);
            lnvl_lex_diag_(&L, "LNVL1005", LNVL_DIAG_ERROR, start, 1u, msg,
                           "remove unexpected character or quote it as a string");
            L.pos = start + 1u;
            lnvl_lex_push_tok_(&L, LNVL_TOK_ERROR, 0u, start, 1u, LNVL_TOK_FLAG_ERROR);
        }
    }

    if (L.oom) {
        if (L.tokens != NULL) lnv_free(alloc, L.tokens, (size_t)L.tok_cap * sizeof(LnvlToken), LNV_ALIGNOF(LnvlToken));
        if (L.diags != NULL) lnv_free(alloc, L.diags, (size_t)L.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    /* Shrink-to-exact / compact allocations so caller frees with exact count. */
    if (L.tok_count > 0u) {
        size_t exact = (size_t)L.tok_count * sizeof(LnvlToken);
        LnvlToken *arr = (LnvlToken *)lnv_alloc(alloc, exact, LNV_ALIGNOF(LnvlToken));
        if (arr == NULL) {
            lnv_free(alloc, L.tokens, (size_t)L.tok_cap * sizeof(LnvlToken), LNV_ALIGNOF(LnvlToken));
            if (L.diags != NULL) lnv_free(alloc, L.diags, (size_t)L.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(arr, L.tokens, exact);
        lnv_free(alloc, L.tokens, (size_t)L.tok_cap * sizeof(LnvlToken), LNV_ALIGNOF(LnvlToken));
        out->tokens = arr;
        out->count = L.tok_count;
    } else if (L.tokens != NULL) {
        lnv_free(alloc, L.tokens, (size_t)L.tok_cap * sizeof(LnvlToken), LNV_ALIGNOF(LnvlToken));
    }

    if (L.diag_count > 0u) {
        size_t exact = (size_t)L.diag_count * sizeof(LnvlDiag);
        LnvlDiag *arr = (LnvlDiag *)lnv_alloc(alloc, exact, LNV_ALIGNOF(LnvlDiag));
        if (arr == NULL) {
            if (out->tokens != NULL) lnv_free(alloc, out->tokens, (size_t)out->count * sizeof(LnvlToken), LNV_ALIGNOF(LnvlToken));
            lnv_free(alloc, L.diags, (size_t)L.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
            out->tokens = NULL;
            out->count = 0u;
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(arr, L.diags, exact);
        lnv_free(alloc, L.diags, (size_t)L.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
        out->diags = arr;
        out->diag_count = L.diag_count;
    } else if (L.diags != NULL) {
        lnv_free(alloc, L.diags, (size_t)L.diag_cap * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
    }

    out->version_major = L.version_major;
    out->has_version_pragma = L.has_version_pragma;
    return LNV_OK;
}

LnvResult lnvl_lex(const LnvAllocator *alloc, const char *src, size_t len, LnvlLexResult *out)
{
    if (len > (size_t)LNVL_MAX_FILE_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    return lnvl_lex_range_(alloc, src, (uint32_t)len, 0u, (uint32_t)len, true, out);
}

void lnvl_lex_result_destroy(const LnvAllocator *alloc, LnvlLexResult *res)
{
    if (alloc == NULL || res == NULL) return;
    if (res->tokens != NULL) {
        lnv_free(alloc, res->tokens, (size_t)res->count * sizeof(LnvlToken), LNV_ALIGNOF(LnvlToken));
    }
    if (res->diags != NULL) {
        lnv_free(alloc, res->diags, (size_t)res->diag_count * sizeof(LnvlDiag), LNV_ALIGNOF(LnvlDiag));
    }
    memset(res, 0, sizeof(*res));
}

/* ==== String Unescaping & Number Parsing Utilities =========================================== */

LnvResult lnvl_unescape_string(const LnvAllocator *alloc, LnvlStr raw_token,
                               char **out_utf8, size_t *out_len)
{
    char *buf;
    size_t cap;
    size_t out_n = 0u;

    if (out_utf8 != NULL) *out_utf8 = NULL;
    if (out_len != NULL) *out_len = 0u;
    if (alloc == NULL || out_utf8 == NULL || raw_token.data == NULL || raw_token.len < 2u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Long string `[=*[ ... ]=*]` (Lua drops a single immediate newline after opening `[=*[`). */
    if (raw_token.data[0] == '[') {
        int eqs = lnvl_match_open_long_bracket_(raw_token.data, 0u, raw_token.len);
        uint32_t open_len;
        uint32_t close_len;
        uint32_t body_start;
        uint32_t body_len;
        if (eqs < 0) return LNV_ERR_INVALID_ARGUMENT;
        open_len = (uint32_t)eqs + 2u;
        close_len = open_len;
        if (raw_token.len < open_len + close_len) return LNV_ERR_INVALID_ARGUMENT;
        body_start = open_len;
        /* Verify closing bracket. */
        if (raw_token.data[raw_token.len - 1u] != ']'
            || raw_token.data[raw_token.len - close_len] != ']') {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (body_start < raw_token.len - close_len) {
            if (raw_token.data[body_start] == '\r'
                && body_start + 1u < raw_token.len - close_len
                && raw_token.data[body_start + 1u] == '\n') {
                body_start += 2u;
            } else if (raw_token.data[body_start] == '\n' || raw_token.data[body_start] == '\r') {
                body_start += 1u;
            }
        }
        body_len = (raw_token.len - close_len) - body_start;
        buf = (char *)lnv_alloc(alloc, (size_t)body_len + 1u, 1u);
        if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (body_len > 0u) memcpy(buf, raw_token.data + body_start, (size_t)body_len);
        buf[body_len] = '\0';
        *out_utf8 = buf;
        if (out_len != NULL) *out_len = (size_t)body_len;
        return LNV_OK;
    }

    /* Short string `"..."` or `'...'`. */
    if ((raw_token.data[0] != '"' && raw_token.data[0] != '\'')
        || raw_token.data[raw_token.len - 1u] != raw_token.data[0]) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Fast path: no escape sequences -> single exact allocation + memcpy. */
    {
        uint32_t body_len = raw_token.len - 2u;
        if (body_len == 0u || memchr(raw_token.data + 1u, '\\', (size_t)body_len) == NULL) {
            buf = (char *)lnv_alloc(alloc, (size_t)body_len + 1u, 1u);
            if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
            if (body_len > 0u) memcpy(buf, raw_token.data + 1u, (size_t)body_len);
            buf[body_len] = '\0';
            *out_utf8 = buf;
            if (out_len != NULL) *out_len = (size_t)body_len;
            return LNV_OK;
        }
    }

    cap = (size_t)raw_token.len + 4u;
    buf = (char *)lnv_alloc(alloc, cap, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;

    {
        uint32_t p = 1u;
        uint32_t end = raw_token.len - 1u;
        while (p < end) {
            unsigned char c = (unsigned char)raw_token.data[p];
            if (c != '\\') {
                buf[out_n++] = (char)c;
                p++;
                continue;
            }
            p++;
            if (p >= end) {
                lnv_free(alloc, buf, cap, 1u);
                return LNV_ERR_INVALID_ARGUMENT;
            }
            {
                unsigned char e = (unsigned char)raw_token.data[p++];
                switch (e) {
                case 'n':  buf[out_n++] = '\n'; break;
                case 't':  buf[out_n++] = '\t'; break;
                case 'r':  buf[out_n++] = '\r'; break;
                case 'a':  buf[out_n++] = '\a'; break;
                case 'b':  buf[out_n++] = '\b'; break;
                case 'f':  buf[out_n++] = '\f'; break;
                case 'v':  buf[out_n++] = '\v'; break;
                case '\\': buf[out_n++] = '\\'; break;
                case '"':  buf[out_n++] = '"';  break;
                case '\'': buf[out_n++] = '\''; break;
                case '\n': buf[out_n++] = '\n'; break;
                case '\r':
                    if (p < end && raw_token.data[p] == '\n') p++;
                    buf[out_n++] = '\n';
                    break;
                case 'z':
                    while (p < end) {
                        unsigned char ws = (unsigned char)raw_token.data[p];
                        if (ws == ' ' || ws == '\t' || ws == '\r' || ws == '\n' || ws == '\v' || ws == '\f') {
                            p++;
                        } else {
                            break;
                        }
                    }
                    break;
                case 'x':
                    if (p + 1u < end
                        && lnvl_is_hex_((unsigned char)raw_token.data[p])
                        && lnvl_is_hex_((unsigned char)raw_token.data[p + 1u])) {
                        uint32_t v = (lnvl_hex_val_((unsigned char)raw_token.data[p]) << 4)
                                   | lnvl_hex_val_((unsigned char)raw_token.data[p + 1u]);
                        buf[out_n++] = (char)(unsigned char)v;
                        p += 2u;
                    } else {
                        lnv_free(alloc, buf, cap, 1u);
                        return LNV_ERR_INVALID_ARGUMENT;
                    }
                    break;
                case 'u': {
                    uint32_t cp = 0u;
                    uint32_t digs = 0u;
                    if (p >= end || raw_token.data[p] != '{') {
                        lnv_free(alloc, buf, cap, 1u);
                        return LNV_ERR_INVALID_ARGUMENT;
                    }
                    p++;
                    while (p < end && lnvl_is_hex_((unsigned char)raw_token.data[p])) {
                        if (digs >= 8u) {
                            lnv_free(alloc, buf, cap, 1u);
                            return LNV_ERR_INVALID_ARGUMENT;
                        }
                        cp = (cp << 4) | lnvl_hex_val_((unsigned char)raw_token.data[p]);
                        digs++;
                        p++;
                    }
                    if (digs == 0u || p >= end || raw_token.data[p] != '}'
                        || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                        lnv_free(alloc, buf, cap, 1u);
                        return LNV_ERR_INVALID_ARGUMENT;
                    }
                    p++;
                    {
                        char enc[4];
                        size_t elen = lnv_utf8_encode(cp, enc);
                        if (elen == 0u) {
                            lnv_free(alloc, buf, cap, 1u);
                            return LNV_ERR_INVALID_ARGUMENT;
                        }
                        memcpy(buf + out_n, enc, elen);
                        out_n += elen;
                    }
                    break;
                }
                default:
                    if (lnvl_is_digit_(e)) {
                        uint32_t val = (uint32_t)(e - '0');
                        uint32_t d = 1u;
                        while (d < 3u && p < end && lnvl_is_digit_((unsigned char)raw_token.data[p])) {
                            val = val * 10u + (uint32_t)(raw_token.data[p] - '0');
                            p++;
                            d++;
                        }
                        if (val > 255u) {
                            lnv_free(alloc, buf, cap, 1u);
                            return LNV_ERR_INVALID_ARGUMENT;
                        }
                        buf[out_n++] = (char)(unsigned char)val;
                    } else {
                        lnv_free(alloc, buf, cap, 1u);
                        return LNV_ERR_INVALID_ARGUMENT;
                    }
                    break;
                }
            }
        }
    }

    /* Reallocate to exact out_n + 1 so caller can free with out_len + 1. */
    {
        char *exact = (char *)lnv_alloc(alloc, out_n + 1u, 1u);
        if (exact == NULL) {
            lnv_free(alloc, buf, cap, 1u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (out_n > 0u) memcpy(exact, buf, out_n);
        exact[out_n] = '\0';
        lnv_free(alloc, buf, cap, 1u);
        *out_utf8 = exact;
        if (out_len != NULL) *out_len = out_n;
    }
    return LNV_OK;
}

bool lnvl_parse_number_i64(LnvlStr text, bool negate, int64_t *out_val)
{
    uint32_t i = 0u;
    uint64_t acc = 0u;
    uint64_t limit = negate ? ((uint64_t)INT64_MAX + 1ULL) : (uint64_t)INT64_MAX;
    uint32_t base = 10u;

    if (text.data == NULL || text.len == 0u || out_val == NULL) return false;
    if (text.len > 2u && text.data[0] == '0' && (text.data[1] == 'x' || text.data[1] == 'X')) {
        base = 16u;
        i = 2u;
    }
    if (i >= text.len) return false;
    for (; i < text.len; i++) {
        unsigned char c = (unsigned char)text.data[i];
        uint32_t d;
        if (base == 10u) {
            if (!lnvl_is_digit_(c)) return false;
            d = (uint32_t)(c - '0');
        } else {
            if (!lnvl_is_hex_(c)) return false;
            d = lnvl_hex_val_(c);
        }
        if (acc > (limit - (uint64_t)d) / (uint64_t)base) return false;
        acc = acc * (uint64_t)base + (uint64_t)d;
    }
    if (negate) {
        if (acc == (uint64_t)INT64_MAX + 1ULL) *out_val = INT64_MIN;
        else *out_val = -(int64_t)acc;
    } else {
        *out_val = (int64_t)acc;
    }
    return true;
}

static bool lnvl_parse_hex_f64_(LnvlStr text, bool negate, double *out_val)
{
    uint32_t i = 2u;
    double mant = 0.0;
    int32_t frac_bits = 0;
    bool has_digits = false;
    int32_t bin_exp = 0;
    double v;

    while (i < text.len && lnvl_is_hex_((unsigned char)text.data[i])) {
        has_digits = true;
        mant = mant * 16.0 + (double)lnvl_hex_val_((unsigned char)text.data[i]);
        i++;
    }
    if (i < text.len && text.data[i] == '.') {
        i++;
        while (i < text.len && lnvl_is_hex_((unsigned char)text.data[i])) {
            has_digits = true;
            if (frac_bits > -1074) {
                mant = mant * 16.0 + (double)lnvl_hex_val_((unsigned char)text.data[i]);
                frac_bits -= 4;
            }
            i++;
        }
    }
    if (!has_digits) return false;
    if (i < text.len && (text.data[i] == 'p' || text.data[i] == 'P')) {
        bool exp_neg = false;
        bool has_exp = false;
        i++;
        if (i < text.len && (text.data[i] == '+' || text.data[i] == '-')) {
            exp_neg = (text.data[i] == '-');
            i++;
        }
        while (i < text.len && lnvl_is_digit_((unsigned char)text.data[i])) {
            has_exp = true;
            if (bin_exp < 100000) {
                bin_exp = bin_exp * 10 + (int32_t)(text.data[i] - '0');
            }
            i++;
        }
        if (!has_exp) return false;
        if (exp_neg) bin_exp = -bin_exp;
    }
    if (i != text.len) return false;
    v = ldexp(mant, (int)(bin_exp + frac_bits));
    if (!isfinite(v)) return false;
    *out_val = negate ? -v : v;
    return true;
}

bool lnvl_parse_number_f64(LnvlStr text, bool negate, double *out_val)
{
    double v = 0.0;
    size_t consumed = 0u;

    if (text.data == NULL || text.len == 0u || out_val == NULL || text.len >= 126u) {
        return false;
    }
    /* Exact fast-path for <= 15-digit plain decimal integers (all <= 10^15 - 1 < 2^53 are exact in IEEE-754 double). */
    if (text.len <= 15u && text.data[0] >= '0' && text.data[0] <= '9') {
        uint64_t acc = 0u;
        uint32_t i;
        bool all_digits = true;
        for (i = 0u; i < text.len; i++) {
            unsigned char c = (unsigned char)text.data[i];
            if (c < '0' || c > '9') { all_digits = false; break; }
            acc = acc * 10u + (uint64_t)(c - '0');
        }
        if (all_digits) {
            double dv = (double)acc;
            *out_val = negate ? -dv : dv;
            return true;
        }
    }
    /* Lua 5.4/5.5 hex integer & hex float literals (e.g. 0x10, 0x1.8p+2): pure ASCII, locale-independent. */
    if (text.len > 2u && text.data[0] == '0' && (text.data[1] == 'x' || text.data[1] == 'X')) {
        return lnvl_parse_hex_f64_(text, negate, out_val);
    }
    if (lnv_parse_f64(text.data, (size_t)text.len, &v, &consumed) != LNV_OK
        || consumed != (size_t)text.len || !isfinite(v)) {
        return false;
    }
    *out_val = negate ? -v : v;
    return true;
}
