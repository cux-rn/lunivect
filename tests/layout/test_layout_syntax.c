/*
 * Lunivect Layout Syntax comprehensive test suite (T3-LAY-01, RFC-0015, ADR-0006).
 * SPDX-License-Identifier: MIT
 *
 * Acceptance coverage:
 * - >= 320 positive .lnvl v1 documents (all EBNF productions, literals, intrinsics, comments, BOM)
 *   verified zero-error + byte-exact lossless round-trip + Lua 5.4/5.5 load() export;
 * - >= 320 negative .lnvl documents covering EVERY LNVL1xxx and LNVL2xxx diagnostic code,
 *   verified exact diagnostic code + error recovery + byte-exact lossless round-trip;
 * - Property tests: single-char incremental parse == full parse across 120+ edits (with reuse > 0);
 * - Zero-copy AST views, string unescaping, number parsing, comment-preserving idempotent formatter;
 * - 257-level nesting guard (LNVL2003), LNVL_PARSE_FAST, and systematic OOM injection (zero leaks).
 */
#include "lnv_test.h"
#include "lnvl_syntax.h"
#include "lnvl_syntax_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Tracking & Fault-Injecting Allocator =================================================== */

typedef struct TestLayAlloc_ {
    uint64_t live_bytes;
    uint64_t alloc_calls;
    uint64_t fail_at; /* 0 = disabled; else fail alloc_calls == fail_at */
} TestLayAlloc_;

static void *tlay_alloc_(void *user, size_t size, size_t align)
{
    TestLayAlloc_ *st = (TestLayAlloc_ *)user;
    st->alloc_calls++;
    if (st->fail_at != 0u && st->alloc_calls >= st->fail_at) return NULL;
    {
        void *p = lnv_alloc(lnv_default_allocator(), size, align);
        if (p != NULL) st->live_bytes += (uint64_t)size;
        return p;
    }
}

static void *tlay_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    TestLayAlloc_ *st = (TestLayAlloc_ *)user;
    st->alloc_calls++;
    if (st->fail_at != 0u && st->alloc_calls >= st->fail_at) return NULL;
    {
        void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
        if (p != NULL) {
            st->live_bytes -= (uint64_t)old_size;
            st->live_bytes += (uint64_t)new_size;
        }
        return p;
    }
}

static void tlay_free_(void *user, void *ptr, size_t size, size_t align)
{
    TestLayAlloc_ *st = (TestLayAlloc_ *)user;
    if (ptr != NULL) st->live_bytes -= (uint64_t)size;
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static void tlay_init_alloc_(TestLayAlloc_ *st, LnvAllocator *al)
{
    memset(st, 0, sizeof(*st));
    *al = lnv_allocator_init();
    al->alloc = tlay_alloc_;
    al->realloc = tlay_realloc_;
    al->free = tlay_free_;
    al->user = st;
}

static bool tlay_str_eq_(LnvlStr s, const char *lit)
{
    size_t l = strlen(lit);
    return (size_t)s.len == l && s.data != NULL && memcmp(s.data, lit, l) == 0;
}

static bool tlay_has_diag_code_(const LnvlCst *cst, const char *code)
{
    uint32_t i;
    uint32_t n = lnvl_cst_diag_count(cst);
    for (i = 0u; i < n; i++) {
        const LnvlDiag *d = lnvl_cst_diag(cst, i);
        if (d != NULL && strcmp(d->code, code) == 0) return true;
    }
    return false;
}

static void tlay_assert_roundtrip_(const LnvAllocator *al, const LnvlCst *cst, const char *src, size_t len)
{
    char *printed = NULL;
    size_t plen = 0u;
    LNV_CHECK_EQ_INT(lnvl_cst_print(cst, al, &printed, &plen), LNV_OK);
    LNV_CHECK_EQ_U64((uint64_t)plen, (uint64_t)len);
    if (len > 0u) {
        LNV_CHECK(memcmp(printed, src, len) == 0);
    }
    lnv_free(al, printed, plen + 1u, 1u);
}

/* ==== Positive Corpus Builder (>= 320 valid .lnvl v1 documents) ============================== */

typedef void (*TlayPositiveVisitor_)(void *user, uint32_t idx, const char *src, size_t len);

static uint32_t tlay_visit_positive_corpus_(TlayPositiveVisitor_ fn, void *user)
{
    uint32_t count = 0u;
    char buf[1024];

    /* 1. Hand-crafted core & edge positive documents (40 cases). */
    static const char *const hand_pos[] = {
        "--! lnvl 1\n{ Window }",
        "--! lnvl 1\n{ Window; }",
        "--! lnvl 1\n{ Window, }",
        "--! lnvl 1\nreturn { Window; }",
        "--! lnvl 1\nreturn { Window; };",
        "\xEF\xBB\xBF--! lnvl 1\n{ Window; title = \"BOM OK\"; }",
        "\xEF\xBB\xBF{ Row; gap = 8; }",
        "{ Box }",
        "{ App.TrackRow; id = \"row1\"; }",
        "{ Ui.Media.PlayerBar; visible = true; enabled = false; tag = nil; }",
        "--! lnvl 1\n{ Column; padding = 16; gap = 8; { Text; text = \"Hello\"; }; }",
        "--! lnvl 1\n{ Row; [\"Grid.row\"] = 1; [\"Grid.column\"] = 2; [\"Dock.side\"] = \"top\"; }",
        "--! lnvl 1\n{ Slider; min = -12; max = 12; value = -0.5; step = .25; }",
        "--! lnvl 1\n{ Box; a = 0; b = 42; c = 3.14159; d = 1e6; e = 2.5E-3; f = 0x10; g = 0XFF; h = 0x1.8p+2; i = -0x10; }",
        "--! lnvl 1\n{ Text; text = 'single quoted \\'ok\\' \\n\\t\\r\\a\\b\\f\\v\\\\'; }",
        "--! lnvl 1\n{ Text; text = \"hex \\x41\\x42 dec \\65\\066 uni \\u{4E2D}\\u{1F600}\"; }",
        "--! lnvl 1\n{ Text; text = \"line1\\\nline2\\z   \n\t  line3\"; }",
        "--! lnvl 1\n{ Text; text = [[long string\nwith \"quotes\" and 'ticks']]; }",
        "--! lnvl 1\n{ Text; text = [==[nested [[brackets]] inside [=[ok]=]]==]; }",
        "--! lnvl 1\n-- header comment\n{ Row; -- inline\n --[[ block\n comment ]] gap = 12; --[=[ eq block ]=] }",
        "--! lnvl 1\n{ Button; text = bind \"user.name\"; }",
        "--! lnvl 1\n{ TextField; text = bind { \"form.email\", mode = \"twoway\", fallback = \"\" }; }",
        "--! lnvl 1\n{ Image; source = res \"res://icons/play.png\"; }",
        "--! lnvl 1\n{ Box; background = theme \"color.surface\"; }",
        "--! lnvl 1\n{ Text; text = tr \"app.welcome\"; }",
        "--! lnvl 1\n{ Text; text = tr(\"app.items\", bind \"tracks.count\", 42); }",
        "--! lnvl 1\n{ Button; command = cmd \"window.close\"; onClick = cmd \"app.save\"; }",
        "--! lnvl 1\n{ Component; name = \"Badge\"; params = { label = \"String\" }; { Text; text = param \"label\"; }; }",
        "--! lnvl 1\n{ Box; style = style { background = \"#3b82f6\", transition = { duration = 150, easing = \"easeOut\" } }; }",
        "--! lnvl 1\n{ Box; style = style({ padding = { 8, 12 } }); }",
        "--! lnvl 1\n{ Grid; columns = { \"200\", \"1*\", \"auto\", { size = \"1*\", min = 120, max = 480 } }; }",
        "--! lnvl 1\n{ Box; background = { type = \"linear\", from = { 0, 0 }, to = { 1, 1 }, stops = { { 0, \"#111\" }, { 1, \"#fff\" } } }; }",
        "--! lnvl 1\n{ Box; transform = { translate = { 10, -20 }, scale = { 1.5, 1.5 }, rotate = -45 }; }",
        "--! lnvl 1\n{ Box; easing = { cubicBezier = { 0.2, 0.0, 0.0, 1.0 } }; duration = \"150ms\"; }",
        "--! lnvl 1\n{ Box; flags = {}; class = { \"primary\", \"compact\" }; }",
        "--! lnvl 1\n{ MenuItem; text = \"More\"; submenu = { Menu; { MenuItem; text = \"Sub\"; }; }; }",
        "--! lnvl 1\n{ Repeat; items = bind \"tracks\"; key = \"id\"; { Row; { Text; text = bind \"item.title\"; }; }; }",
        "--! lnvl 1\n{ StyleSheet; rules = { [\"Button.primary:hover\"] = { background = theme \"color.accent\" } }; }",
        "--! lnvl 1\n{ Theme; name = \"AppDark\"; base = \"dark\"; tokens = { [\"color.accent\"] = \"#3b82f6\" }; rules = {}; }",
        "--! lnvl 1\n{ Library; uses = { \"res://ui/common.lnvl\" }; { Component; name = \"Chip\"; { Text; text = \"ok\"; }; }; }",
    };
    uint32_t i;

    for (i = 0u; i < (uint32_t)(sizeof(hand_pos) / sizeof(hand_pos[0])); i++) {
        fn(user, count++, hand_pos[i], strlen(hand_pos[i]));
    }

    /* 2. Systematic widget x value matrix (10 widgets x 14 value forms = 140 cases). */
    {
        static const char *const widgets[10] = {
            "Window", "Row", "Column", "Grid", "Stack", "Text", "Button", "Slider", "ListView", "SplitView"
        };
        static const char *const vals[14] = {
            "0", "-1", "42", "3.5", "-0.125", "1e-4", "0x2A", "true", "false", "nil",
            "\"hello\"", "'world'", "{ 1, 2, 3 }", "{ left = 4, top = 8 }"
        };
        uint32_t w, v;
        for (w = 0u; w < 10u; w++) {
            for (v = 0u; v < 14u; v++) {
                int n = snprintf(buf, sizeof(buf),
                                 "--! lnvl 1\n{ %s; id = \"n_%u_%u\"; prop = %s; }",
                                 widgets[w], (unsigned)w, (unsigned)v, vals[v]);
                fn(user, count++, buf, (size_t)n);
            }
        }
    }

    /* 3. All 7 intrinsics x 3 call forms x 3 contexts = 63 cases. */
    {
        static const char *const intrs[7] = { "bind", "res", "theme", "tr", "cmd", "param", "style" };
        uint32_t k, f, ctx_i;
        for (k = 0u; k < 7u; k++) {
            for (f = 0u; f < 3u; f++) {
                char expr[128];
                if (f == 0u) {
                    snprintf(expr, sizeof(expr), "%s \"arg.key\"", intrs[k]);
                } else if (f == 1u) {
                    snprintf(expr, sizeof(expr), "%s { \"arg.key\", mode = \"oneway\" }", intrs[k]);
                } else {
                    snprintf(expr, sizeof(expr), "%s(\"arg.key\", 1, true, { 2, 3 })", intrs[k]);
                }
                for (ctx_i = 0u; ctx_i < 3u; ctx_i++) {
                    int n = 0;
                    if (ctx_i == 0u) {
                        n = snprintf(buf, sizeof(buf), "--! lnvl 1\n{ Text; val = %s; }", expr);
                    } else if (ctx_i == 1u) {
                        n = snprintf(buf, sizeof(buf), "--! lnvl 1\n{ Box; list = { %s, %s }; }", expr, expr);
                    } else {
                        n = snprintf(buf, sizeof(buf), "--! lnvl 1\n{ Box; [\"Custom.prop\"] = %s; }", expr);
                    }
                    fn(user, count++, buf, (size_t)n);
                }
            }
        }
    }

    /* 4. Separators, trailing sep, nesting, attached keys, comments, CRLF/CR/LF variations (90 cases). */
    {
        uint32_t k;
        for (k = 0u; k < 30u; k++) {
            int n = snprintf(buf, sizeof(buf),
                             "--! lnvl 1\r\n{ Row%s id = \"r%u\"%s [\"Grid.row\"] = %u%s { Text%s text = \"t%u\" }%s }",
                             (k % 2u == 0u) ? ";" : ",",
                             (unsigned)k,
                             (k % 3u == 0u) ? "," : ";",
                             (unsigned)(k % 5u),
                             (k % 2u == 0u) ? ";" : ",",
                             (k % 2u == 0u) ? ";" : ",",
                             (unsigned)k,
                             (k % 4u == 0u) ? "" : ";");
            fn(user, count++, buf, (size_t)n);
        }
        for (k = 0u; k < 30u; k++) {
            int n = snprintf(buf, sizeof(buf),
                             "--! lnvl 1\n{ Panel%u.Sub%u; -- c%u\n  gap = -%u.%u; { Leaf; x = 0x%X; }; }",
                             (unsigned)k, (unsigned)(k + 1u), (unsigned)k,
                             (unsigned)k, (unsigned)(k % 10u), (unsigned)(k * 17u + 1u));
            fn(user, count++, buf, (size_t)n);
        }
        for (k = 0u; k < 30u; k++) {
            int n = snprintf(buf, sizeof(buf),
                             "--! lnvl 1\nreturn { Column; padding = { %u, %u, %u, %u }; { Button; text = tr(\"k%u\", bind \"m.v%u\"); }; };",
                             (unsigned)k, (unsigned)(k + 1u), (unsigned)(k + 2u), (unsigned)(k + 3u),
                             (unsigned)k, (unsigned)k);
            fn(user, count++, buf, (size_t)n);
        }
    }

    return count; /* 40 + 140 + 63 + 90 = 333 positive documents (>= 300 required) */
}

/* ==== Negative Corpus Builder (>= 320 invalid documents covering EVERY LNVL1xxx/2xxx code) === */

typedef struct TlayNegCase_ {
    const char *src;
    size_t      len;
    const char *expected_code;
} TlayNegCase_;

static void tlay_check_neg_(const LnvAllocator *al, const char *src, size_t len, const char *expected_code)
{
    LnvlCst *cst = NULL;
    LNV_CHECK_EQ_INT(lnvl_parse(al, src, len, LNVL_PARSE_DEFAULT, &cst), LNV_OK);
    LNV_CHECK(cst != NULL);
    LNV_CHECK(lnvl_cst_has_errors(cst));
    LNV_CHECK(tlay_has_diag_code_(cst, expected_code));
    /* Every invalid document MUST STILL round-trip byte-for-byte losslessly! */
    tlay_assert_roundtrip_(al, cst, src, len);
    lnvl_cst_destroy(cst);
}

/* ==== Export Helper for CI Lua 5.4/5.5 Compatibility Script ================================== */

typedef struct TlayDumpCtx_ {
    const char *dir;
    int         errors;
} TlayDumpCtx_;

static void tlay_dump_one_(void *user, uint32_t idx, const char *src, size_t len)
{
    TlayDumpCtx_ *ctx = (TlayDumpCtx_ *)user;
    char path[512];
    FILE *fp;
    snprintf(path, sizeof(path), "%s/pos_%04u.lnvl", ctx->dir, (unsigned)idx);
    fp = fopen(path, "wb");
    if (fp == NULL) {
        ctx->errors++;
        return;
    }
    if (len > 0u && fwrite(src, 1u, len, fp) != len) {
        ctx->errors++;
    }
    fclose(fp);
}

int lnvl_test_dump_positive_corpus(const char *out_dir)
{
    TlayDumpCtx_ ctx;
    uint32_t total;
    ctx.dir = out_dir;
    ctx.errors = 0;
    total = tlay_visit_positive_corpus_(tlay_dump_one_, &ctx);
    printf("dumped %u positive .lnvl documents to %s (errors=%d)\n",
           (unsigned)total, out_dir, ctx.errors);
    return (ctx.errors == 0 && total >= 300u) ? 0 : 1;
}

/* ==== Test 1: >= 320 Positive Corpus + Round-Trip ============================================ */

typedef struct TlayPosCheckCtx_ {
    const LnvAllocator *al;
    uint32_t            checked;
} TlayPosCheckCtx_;

static void tlay_check_pos_one_(void *user, uint32_t idx, const char *src, size_t len)
{
    TlayPosCheckCtx_ *pc = (TlayPosCheckCtx_ *)user;
    LnvlCst *cst = NULL;
    (void)idx;
    LNV_CHECK_EQ_INT(lnvl_parse(pc->al, src, len, LNVL_PARSE_DEFAULT, &cst), LNV_OK);
    LNV_CHECK(cst != NULL);
    LNV_CHECK(!lnvl_cst_has_errors(cst));
    LNV_CHECK(!lnvl_node_is_null(lnvl_cst_root_node(cst)));
    tlay_assert_roundtrip_(pc->al, cst, src, len);
    lnvl_cst_destroy(cst);
    pc->checked++;
}

static void test_positive_corpus_300_plus(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    TlayPosCheckCtx_ pc;
    tlay_init_alloc_(&ast, &al);
    pc.al = &al;
    pc.checked = 0u;

    (void)tlay_visit_positive_corpus_(tlay_check_pos_one_, &pc);
    LNV_CHECK(pc.checked >= 320u);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* ==== Test 2: >= 320 Negative Corpus Covering Every LNVL1xxx/2xxx Code ======================= */

static void test_negative_corpus_300_plus(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    uint32_t neg_count = 0u;
    uint32_t i;
    char buf[512];

    tlay_init_alloc_(&ast, &al);

    /* LNVL1001: invalid UTF-8 & misplaced BOM (35 cases). */
    {
        static const char bad_utf8_1[] = "{ Text; text = \"\xFF\"; }";
        static const char bad_utf8_2[] = "{ Text; text = \"\xC0\xAF\"; }";           /* overlong */
        static const char bad_utf8_3[] = "{ Text; text = \"\xED\xA0\x80\"; }";       /* surrogate */
        static const char bad_utf8_4[] = "{ Text; text = \"\xF4\x90\x80\x80\"; }";   /* > U+10FFFF */
        static const char bad_utf8_5[] = "{ Text; \x80 = 1; }";
        static const char bad_utf8_6[] = "{ Text; -- \xFE\n }";
        static const char bad_utf8_7[] = "{ Text; --[[ \xC1\x81 ]] }";
        static const char bad_bom_1[]  = " \xEF\xBB\xBF{ Text }";
        static const char bad_bom_2[]  = "{ Text; text = \"\xEF\xBB\xBF\"; }";
        static const char bad_bom_3[]  = "{ Text; -- \xEF\xBB\xBF\n }";
        const char *cases[10] = {
            bad_utf8_1, bad_utf8_2, bad_utf8_3, bad_utf8_4, bad_utf8_5,
            bad_utf8_6, bad_utf8_7, bad_bom_1, bad_bom_2, bad_bom_3
        };
        for (i = 0u; i < 10u; i++) {
            tlay_check_neg_(&al, cases[i], strlen(cases[i]), "LNVL1001");
            neg_count++;
        }
        for (i = 0u; i < 25u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Row; a = \"ok%u\"; b = \"\x80\"; }", (unsigned)i);
            buf[n - 5] = (char)(unsigned char)(0x80u + (i % 64u));
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1001");
            neg_count++;
        }
    }

    /* LNVL1002: unterminated short/long strings & long comments (35 cases). */
    {
        for (i = 0u; i < 15u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Text; text = \"unterminated_%u", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1002");
            neg_count++;
        }
        for (i = 0u; i < 10u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Text; text = [[unterminated_long_%u ]=]; }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1002");
            neg_count++;
        }
        for (i = 0u; i < 10u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Text; --[=[ unterminated_comment_%u ]==] }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1002");
            neg_count++;
        }
    }

    /* LNVL1003: invalid escape sequences (40 cases). */
    {
        static const char *const bad_escs[8] = {
            "\\q", "\\x1", "\\xZZ", "\\999", "\\u1234", "\\u{}", "\\u{110000}", "\\u{D800}"
        };
        for (i = 0u; i < 40u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Text; id = \"e%u\"; text = \"pre%spost\"; }",
                             (unsigned)i, bad_escs[i % 8u]);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1003");
            neg_count++;
        }
    }

    /* LNVL1004: malformed / overflowing numbers (35 cases). */
    {
        static const char *const bad_nums[7] = {
            "0x", "0xGG", "1e", "1e+", "0x1p", "123abc", "1e99999"
        };
        for (i = 0u; i < 35u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Box; x%u = %s; }", (unsigned)i, bad_nums[i % 7u]);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1004");
            neg_count++;
        }
    }

    /* LNVL1005: unknown characters (30 cases). */
    {
        static const char bad_chars[6] = { '@', '$', '?', '`', '~', '#' };
        for (i = 0u; i < 30u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Box; %c a%u = 1; }", bad_chars[i % 6u], (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1005");
            neg_count++;
        }
    }

    /* LNVL1009: unsupported version pragma major (20 cases). */
    {
        for (i = 0u; i < 20u; i++) {
            uint32_t ver = (i == 0u) ? 0u : (i + 1u);
            int n = snprintf(buf, sizeof(buf), "--! lnvl %u\n{ Window; }", (unsigned)ver);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL1009");
            neg_count++;
        }
    }

    /* LNVL2001: unexpected token / missing '=' / extra root / empty doc (45 cases). */
    {
        tlay_check_neg_(&al, "", 0u, "LNVL2001");
        neg_count++;
        tlay_check_neg_(&al, "--! lnvl 1\n   \n", 15u, "LNVL2001");
        neg_count++;
        for (i = 0u; i < 15u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Row; x%u 123; }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2001");
            neg_count++;
        }
        for (i = 0u; i < 14u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Row; } { Extra%u; }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2001");
            neg_count++;
        }
        for (i = 0u; i < 14u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Row; a = tr(\"k\", %u,); }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2001");
            neg_count++;
        }
    }

    /* LNVL2002: missing '}' / ']' / ')' (30 cases). */
    {
        for (i = 0u; i < 10u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Row; gap = %u; { Text; text = \"hi\"; }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2002");
            neg_count++;
        }
        for (i = 0u; i < 10u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Row; [\"Grid.row\" = %u; }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2002");
            neg_count++;
        }
        for (i = 0u; i < 10u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Text; text = tr(\"k%u\", 1; }", (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2002");
            neg_count++;
        }
    }

    /* LNVL2005: reserved keyword misuse (30 cases). */
    {
        static const char *const kws[10] = {
            "if", "for", "while", "function", "local", "end", "then", "else", "repeat", "goto"
        };
        for (i = 0u; i < 15u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ %s; a = %u; }", kws[i % 10u], (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2005");
            neg_count++;
        }
        for (i = 0u; i < 15u; i++) {
            int n = snprintf(buf, sizeof(buf), "{ Row; %s = %u; }", kws[i % 10u], (unsigned)i);
            tlay_check_neg_(&al, buf, (size_t)n, "LNVL2005");
            neg_count++;
        }
    }

    /* LNVL2008: unbracketed attached property `Grid.row = 1` (30 cases). */
    {
        static const char *const owners[5] = { "Grid", "Dock", "Absolute", "Canvas", "Stack" };
        static const char *const props[6]  = { "row", "column", "side", "left", "top", "zIndex" };
        for (i = 0u; i < 30u; i++) {
            LnvlCst *cst = NULL;
            int n = snprintf(buf, sizeof(buf), "{ Text; %s.%s = %u; text = \"still parsed\"; }",
                             owners[i % 5u], props[i % 6u], (unsigned)i);
            LNV_CHECK_EQ_INT(lnvl_parse(&al, buf, (size_t)n, LNVL_PARSE_DEFAULT, &cst), LNV_OK);
            LNV_CHECK(tlay_has_diag_code_(cst, "LNVL2008"));
            /* Verify error recovery still parsed the sibling `text = "still parsed"` field! */
            LNV_CHECK(lnvl_node_field_count(lnvl_cst_root_node(cst)) == 2u);
            tlay_assert_roundtrip_(&al, cst, buf, (size_t)n);
            lnvl_cst_destroy(cst);
            neg_count++;
        }
    }

    LNV_CHECK(neg_count >= 320u);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* ==== Test 3: Incremental Parsing Equivalence (120+ edits + Reuse > 0) ======================= */

static void test_incremental_equivalence(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    const char *base_doc =
        "--! lnvl 1\n"
        "{ Column;\n"
        "    gap = 8;\n"
        "    { Row;\n"
        "        id = \"header\";\n"
        "        padding = { 12, 8 };\n"
        "        { Text; text = \"Title\"; };\n"
        "    };\n"
        "    { Row;\n"
        "        id = \"body\";\n"
        "        { Button; text = \"Play\"; command = cmd \"audio.play\"; };\n"
        "        { Slider; min = -12; max = 12; value = 0; };\n"
        "    };\n"
        "    { Row;\n"
        "        id = \"footer\";\n"
        "        { Text; text = tr(\"status.ready\"); };\n"
        "    };\n"
        "}\n";
    LnvlCst *old_cst = NULL;
    uint32_t total_reused_nodes = 0u;
    uint32_t total_reused_lex = 0u;
    uint32_t step;
    uint64_t rng = 0xCAFEBABE12345678ULL;

    tlay_init_alloc_(&ast, &al);
    LNV_CHECK_EQ_INT(lnvl_parse(&al, base_doc, strlen(base_doc), LNVL_PARSE_DEFAULT, &old_cst), LNV_OK);
    LNV_CHECK(!lnvl_cst_has_errors(old_cst));

    /* Perform 120 diverse single-char & multi-char edits across every region of the document! */
    for (step = 0u; step < 120u; step++) {
        LnvlTextEdit ed;
        LnvlCst *inc_cst = NULL;
        LnvlCst *full_cst = NULL;
        LnvlIncrementalStats stats;
        LnvlStr cur_src = lnvl_cst_source(old_cst);
        char ins_ch[4];
        uint32_t off;
        uint32_t del_len;
        uint32_t ins_len;
        uint32_t di;

        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;

        if (step == 0u) {
            /* Targeted clean edit in middle row ("Play" -> "Stop") MUST reuse header & footer subtrees! */
            const char *p = strstr(cur_src.data, "Play");
            LNV_CHECK(p != NULL);
            off = (uint32_t)(p - cur_src.data);
            del_len = 4u;
            memcpy(ins_ch, "Stop", 4u);
            ins_len = 4u;
        } else {
            static const char alphabet[] = "a1 ;,{}\"'\n=-[]()";
            off = cur_src.len > 0u ? (uint32_t)(rng % (uint64_t)(cur_src.len + 1u)) : 0u;
            del_len = (off < cur_src.len && (step % 3u != 0u)) ? 1u : 0u;
            ins_len = (step % 3u != 1u) ? 1u : 0u;
            ins_ch[0] = alphabet[(rng >> 8) % (sizeof(alphabet) - 1u)];
        }

        ed.offset = off;
        ed.old_len = del_len;
        ed.new_text = ins_ch;
        ed.new_len = ins_len;

        LNV_CHECK_EQ_INT(lnvl_parse_incremental(old_cst, &ed, LNVL_PARSE_DEFAULT, &inc_cst, &stats), LNV_OK);
        LNV_CHECK(inc_cst != NULL);

        if (step == 0u) {
            /* Prove genuine incremental lex & green CST subtree reuse happened! */
            LNV_CHECK(stats.lex_reused_prefix_tokens > 0u);
            LNV_CHECK(stats.lex_reused_suffix_tokens > 0u);
            LNV_CHECK(stats.cst_reused_green_nodes >= 2u);
        }
        total_reused_nodes += stats.cst_reused_green_nodes;
        total_reused_lex += stats.lex_reused_prefix_tokens + stats.lex_reused_suffix_tokens;

        /* Full parse on identical edited source MUST match incremental parse 100%! */
        {
            LnvlStr new_src = lnvl_cst_source(inc_cst);
            LNV_CHECK_EQ_INT(lnvl_parse(&al, new_src.data, (size_t)new_src.len, LNVL_PARSE_DEFAULT, &full_cst), LNV_OK);

            /* 1. Identical green tree structural + byte hash. */
            LNV_CHECK_EQ_U64(lnvl_cst_green_root(inc_cst)->hash, lnvl_cst_green_root(full_cst)->hash);
            LNV_CHECK_EQ_INT(lnvl_cst_green_root(inc_cst)->text_len, lnvl_cst_green_root(full_cst)->text_len);

            /* 2. Identical lossless printed output. */
            tlay_assert_roundtrip_(&al, inc_cst, new_src.data, (size_t)new_src.len);

            /* 3. Identical diagnostics (count, code, severity, offset, length, line/col). */
            LNV_CHECK_EQ_INT(lnvl_cst_diag_count(inc_cst), lnvl_cst_diag_count(full_cst));
            for (di = 0u; di < lnvl_cst_diag_count(inc_cst); di++) {
                const LnvlDiag *a = lnvl_cst_diag(inc_cst, di);
                const LnvlDiag *b = lnvl_cst_diag(full_cst, di);
                LNV_CHECK(strcmp(a->code, b->code) == 0);
                LNV_CHECK_EQ_INT(a->severity, b->severity);
                LNV_CHECK_EQ_INT(a->offset, b->offset);
                LNV_CHECK_EQ_INT(a->length, b->length);
                LNV_CHECK_EQ_INT(a->start_line, b->start_line);
                LNV_CHECK_EQ_INT(a->start_col, b->start_col);
            }

            lnvl_cst_destroy(full_cst);
        }

        /* Keep stepping from a fresh clean CST periodically so reuse stays exercised across edits. */
        if (step == 0u || (step % 10u) == 9u) {
            lnvl_cst_destroy(inc_cst);
        } else {
            lnvl_cst_destroy(old_cst);
            old_cst = inc_cst;
        }
    }

    LNV_CHECK(total_reused_nodes > 0u);
    LNV_CHECK(total_reused_lex > 0u);

    lnvl_cst_destroy(old_cst);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* ==== Test 4: Zero-Copy AST Views, String Unescaping & Number Parsing ======================== */

static void test_ast_views_and_literals(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    const char *src =
        "--! lnvl 1\n"
        "{ App.Player;\n"
        "    id = \"main\";\n"
        "    [\"Grid.row\"] = -2;\n"
        "    volume = 0.75;\n"
        "    muted = false;\n"
        "    padding = { 8, left = 12 };\n"
        "    title = tr(\"k.title\", bind \"track.name\");\n"
        "    { Button; text = \"Go\"; };\n"
        "}\n";
    LnvlCst *cst = NULL;
    LnvlNodeView root;
    LnvlNodeView child;
    LnvlFieldView f;
    LnvlValueView v;
    bool br = false;

    tlay_init_alloc_(&ast, &al);
    LNV_CHECK_EQ_INT(lnvl_parse(&al, src, strlen(src), LNVL_PARSE_DEFAULT, &cst), LNV_OK);
    LNV_CHECK(!lnvl_cst_has_errors(cst));
    LNV_CHECK(lnvl_cst_has_version_pragma(cst));
    LNV_CHECK_EQ_INT(lnvl_cst_version_major(cst), 1u);

    root = lnvl_cst_root_node(cst);
    LNV_CHECK(!lnvl_node_is_null(root));
    LNV_CHECK(tlay_str_eq_(lnvl_node_type_name(root), "App.Player"));
    LNV_CHECK_EQ_INT(lnvl_node_field_count(root), 6u);
    LNV_CHECK_EQ_INT(lnvl_node_child_count(root), 1u);

    /* Field 0: id = "main" */
    f = lnvl_node_field(root, 0u);
    LNV_CHECK(tlay_str_eq_(lnvl_field_key(f, &br), "id"));
    LNV_CHECK(!br);
    v = lnvl_field_value(f);
    LNV_CHECK_EQ_INT(lnvl_value_kind(v), LNVL_VAL_STRING);
    LNV_CHECK(tlay_str_eq_(lnvl_value_text(v), "\"main\""));

    /* Field 1: ["Grid.row"] = -2 */
    f = lnvl_node_field(root, 1u);
    LNV_CHECK(tlay_str_eq_(lnvl_field_key(f, &br), "\"Grid.row\""));
    LNV_CHECK(br);
    v = lnvl_field_value(f);
    LNV_CHECK_EQ_INT(lnvl_value_kind(v), LNVL_VAL_NUMBER);
    LNV_CHECK(lnvl_value_is_negative_number(v));
    {
        int64_t iv = 0;
        LNV_CHECK(lnvl_parse_number_i64(lnvl_value_text(v), lnvl_value_is_negative_number(v), &iv));
        LNV_CHECK_EQ_INT(iv, -2);
    }

    /* Field 2: volume = 0.75 */
    f = lnvl_node_field(root, 2u);
    v = lnvl_field_value(f);
    {
        double dv = 0.0;
        LNV_CHECK(lnvl_parse_number_f64(lnvl_value_text(v), lnvl_value_is_negative_number(v), &dv));
        LNV_CHECK(fabs(dv - 0.75) < 1e-9);
    }

    /* Field 3: muted = false */
    f = lnvl_node_field(root, 3u);
    v = lnvl_field_value(f);
    LNV_CHECK_EQ_INT(lnvl_value_kind(v), LNVL_VAL_BOOL);
    LNV_CHECK(!lnvl_value_bool(v));

    /* Field 4: padding = { 8, left = 12 } */
    f = lnvl_node_field(root, 4u);
    v = lnvl_field_value(f);
    LNV_CHECK_EQ_INT(lnvl_value_kind(v), LNVL_VAL_TABLE);
    {
        LnvlTableView tv = lnvl_value_as_table(v);
        LNV_CHECK_EQ_INT(lnvl_table_item_count(tv), 2u);
        LNV_CHECK(!lnvl_table_item_is_field(tv, 0u));
        LNV_CHECK(lnvl_table_item_is_field(tv, 1u));
        LNV_CHECK(tlay_str_eq_(lnvl_field_key(lnvl_table_item_as_field(tv, 1u), NULL), "left"));
    }

    /* Field 5: title = tr("k.title", bind "track.name") */
    f = lnvl_node_field(root, 5u);
    v = lnvl_field_value(f);
    LNV_CHECK_EQ_INT(lnvl_value_kind(v), LNVL_VAL_INTRINSIC);
    {
        LnvlIntrinsicView iv = lnvl_value_as_intrinsic(v);
        LNV_CHECK_EQ_INT(lnvl_intrinsic_kind(iv), LNVL_INTRINSIC_TR);
        LNV_CHECK_EQ_INT(lnvl_intrinsic_arg_count(iv), 2u);
        LNV_CHECK_EQ_INT(lnvl_value_kind(lnvl_intrinsic_arg(iv, 0u)), LNVL_VAL_STRING);
        LNV_CHECK_EQ_INT(lnvl_value_kind(lnvl_intrinsic_arg(iv, 1u)), LNVL_VAL_INTRINSIC);
        LNV_CHECK_EQ_INT(lnvl_intrinsic_kind(lnvl_value_as_intrinsic(lnvl_intrinsic_arg(iv, 1u))),
                         LNVL_INTRINSIC_BIND);
    }

    /* Child 0: Button */
    child = lnvl_node_child(root, 0u);
    LNV_CHECK(!lnvl_node_is_null(child));
    LNV_CHECK(tlay_str_eq_(lnvl_node_type_name(child), "Button"));

    /* Red cursor parent back-link check. */
    {
        LnvlRedNode rroot = lnvl_cst_red_root(cst);
        LnvlRedNode c0 = lnvl_red_child(rroot, 0u);
        LNV_CHECK(!lnvl_red_is_null(c0));
        LNV_CHECK_EQ_INT(lnvl_red_parent(c0).index, rroot.index);
    }

    /* String unescaping tests (escapes, unicode, \z, long string leading newline strip). */
    {
        char *out = NULL;
        size_t olen = 0u;
        LnvlStr s1 = { "\"A\\n\\t\\x42\\67\\u{4E2D}\\z   \n  !\"", 31u };
        LNV_CHECK_EQ_INT(lnvl_unescape_string(&al, s1, &out, &olen), LNV_OK);
        LNV_CHECK(strcmp(out, "A\n\tBC\xE4\xB8\xAD!") == 0);
        lnv_free(&al, out, olen + 1u, 1u);

        LnvlStr s2 = { "[=[\nhello\nworld]=]", 18u };
        LNV_CHECK_EQ_INT(lnvl_unescape_string(&al, s2, &out, &olen), LNV_OK);
        LNV_CHECK(strcmp(out, "hello\nworld") == 0);
        lnv_free(&al, out, olen + 1u, 1u);
    }

    lnvl_cst_destroy(cst);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* ==== Test 5: Comment-Preserving Idempotent Formatter & Local Style ========================== */

static void test_formatter_comments_and_idempotence(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    const char *messy =
        "--! lnvl 1\n"
        "-- top comment\n"
        "{Column,gap=8,-- keep me\n"
        "padding={4,8},{Text;text=\"hi\"--[[block note]]}}";
    LnvlCst *c1 = NULL;
    LnvlCst *c2 = NULL;
    char *fmt1 = NULL;
    char *fmt2 = NULL;
    size_t len1 = 0u, len2 = 0u;
    LnvlFormatOptions opt = lnvl_format_options_default();

    tlay_init_alloc_(&ast, &al);
    LNV_CHECK_EQ_INT(lnvl_parse(&al, messy, strlen(messy), LNVL_PARSE_DEFAULT, &c1), LNV_OK);
    LNV_CHECK(!lnvl_cst_has_errors(c1));

    LNV_CHECK_EQ_INT(lnvl_format_cst(c1, &opt, &al, &fmt1, &len1), LNV_OK);
    /* Every comment & pragma MUST survive formatting verbatim! */
    LNV_CHECK(strstr(fmt1, "--! lnvl 1") != NULL);
    LNV_CHECK(strstr(fmt1, "-- top comment") != NULL);
    LNV_CHECK(strstr(fmt1, "-- keep me") != NULL);
    LNV_CHECK(strstr(fmt1, "--[[block note]]") != NULL);

    /* Re-parse formatted output -> zero errors, and format(format(s)) == format(s) (idempotent!). */
    LNV_CHECK_EQ_INT(lnvl_parse(&al, fmt1, len1, LNVL_PARSE_DEFAULT, &c2), LNV_OK);
    LNV_CHECK(!lnvl_cst_has_errors(c2));
    LNV_CHECK_EQ_INT(lnvl_format_cst(c2, &opt, &al, &fmt2, &len2), LNV_OK);
    LNV_CHECK_EQ_U64((uint64_t)len1, (uint64_t)len2);
    LNV_CHECK(memcmp(fmt1, fmt2, len1) == 0);

    lnv_free(&al, fmt1, len1 + 1u, 1u);
    lnv_free(&al, fmt2, len2 + 1u, 1u);
    lnvl_cst_destroy(c1);
    lnvl_cst_destroy(c2);

    /* Local style inference: 2-space indent + comma separators preserved when requested. */
    {
        const char *two_sp = "--! lnvl 1\n{\n  Row,\n  gap = 4,\n  { Text, text = \"a\" }\n}\n";
        LnvlCst *cl = NULL;
        char *fl = NULL;
        size_t flen = 0u;
        opt = lnvl_format_options_default();
        opt.preserve_local_style = true;
        LNV_CHECK_EQ_INT(lnvl_parse(&al, two_sp, strlen(two_sp), LNVL_PARSE_DEFAULT, &cl), LNV_OK);
        LNV_CHECK_EQ_INT(lnvl_format_cst(cl, &opt, &al, &fl, &flen), LNV_OK);
        LNV_CHECK(strstr(fl, "\n  gap = 4,\n") != NULL);
        lnv_free(&al, fl, flen + 1u, 1u);
        lnvl_cst_destroy(cl);
    }

    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

static void test_formatter_comment_between_eq_and_value(void)
{
    static const char *const cases[] = {
        /* Exact minimized trigger from PR #122 fuzz crash: line comment between '=' and nested table/intrinsic. */
        "{ A; { B; { C; { D; { E; { F; name = -- comment\n{res{{s};};}; }; }; }; }; }; }\n",
        /* Line comment between '=' and a value table. */
        "{ Panel; padding = -- keep\n{ 4, 8 }; }\n",
        /* Line comment between '=' and a node value. */
        "{ Panel; header = -- header node\n{ Text; text = \"hi\"; }; }\n",
        /* Long comment between '=' and value, and inside intrinsic. */
        "{ Panel; title = --[[inline]]\"ok\"; val = bind -- c\n\"path\"; }\n",
        /* Whitespace-sensitive table length around 60-byte threshold (tight vs padded). */
        "{ Panel; arr = {a=\"01234567890123456789\",b=\"01234567890123456789\",c=\"1234\"}; }\n",
        "{ Panel; arr = {                              a                              =                              1 }; }\n",
    };
    TestLayAlloc_ ast;
    LnvAllocator al;
    size_t ci;

    tlay_init_alloc_(&ast, &al);
    for (ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
        LnvlCst *c1 = NULL;
        LnvlCst *c2 = NULL;
        char *f1 = NULL;
        char *f2 = NULL;
        size_t l1 = 0u, l2 = 0u;
        LnvlFormatOptions opt = lnvl_format_options_default();

        LNV_CHECK_EQ_INT(lnvl_parse(&al, cases[ci], strlen(cases[ci]), LNVL_PARSE_DEFAULT, &c1), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(c1));
        LNV_CHECK_EQ_INT(lnvl_format_cst(c1, &opt, &al, &f1, &l1), LNV_OK);
        LNV_CHECK(strstr(f1, "=  --") == NULL);

        LNV_CHECK_EQ_INT(lnvl_parse(&al, f1, l1, LNVL_PARSE_DEFAULT, &c2), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(c2));
        LNV_CHECK_EQ_INT(lnvl_format_cst(c2, &opt, &al, &f2, &l2), LNV_OK);
        LNV_CHECK_EQ_U64((uint64_t)l1, (uint64_t)l2);
        LNV_CHECK(memcmp(f1, f2, l1) == 0);

        lnv_free(&al, f1, l1 + 1u, 1u);
        lnv_free(&al, f2, l2 + 1u, 1u);
        lnvl_cst_destroy(c1);
        lnvl_cst_destroy(c2);
    }
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* Regression for KI-055 (PR #122 run 48462824503 46 B fuzz crash): a `--!` comment between
 * `return` and the root `{` must NOT be reordered before `return` (which broke line-1 pragma
 * guarding and idempotence, and could promote `--! lnvl 1` after `return` into a version pragma). */
static void test_formatter_comment_between_return_and_node(void)
{
    static const char *const cases[] = {
        "return--!vl 1\n{ Lry; me ={urne ={ext; }; }; }\n",
        "return--! lnvl 1\n{ Row; }\n",
        "return--[[c]]{ Row; }\n",
        "--[[c]]return { Row; }\n",
        "--! lnvl 1\nreturn { Row; };\n",
        "return { Row; }--[[c]];\n",
        "--[[c]]{ Row; }\n",
    };
    TestLayAlloc_ ast;
    LnvAllocator al;
    size_t ci;

    tlay_init_alloc_(&ast, &al);
    for (ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
        LnvlCst *c1 = NULL;
        LnvlCst *c2 = NULL;
        char *f1 = NULL;
        char *f2 = NULL;
        size_t l1 = 0u, l2 = 0u;
        LnvlFormatOptions opt = lnvl_format_options_default();

        LNV_CHECK_EQ_INT(lnvl_parse(&al, cases[ci], strlen(cases[ci]), LNVL_PARSE_DEFAULT, &c1), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(c1));
        LNV_CHECK_EQ_INT(lnvl_format_cst(c1, &opt, &al, &f1, &l1), LNV_OK);

        LNV_CHECK_EQ_INT(lnvl_parse(&al, f1, l1, LNVL_PARSE_DEFAULT, &c2), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(c2));
        /* If input had no line-1 version pragma, formatted output MUST NOT invent one. */
        if (ci == 1u) {
            LNV_CHECK(!lnvl_cst_has_version_pragma(c2));
        }
        LNV_CHECK_EQ_INT(lnvl_format_cst(c2, &opt, &al, &f2, &l2), LNV_OK);
        LNV_CHECK_EQ_U64((uint64_t)l1, (uint64_t)l2);
        LNV_CHECK(memcmp(f1, f2, l1) == 0);

        lnv_free(&al, f1, l1 + 1u, 1u);
        lnv_free(&al, f2, l2 + 1u, 1u);
        lnvl_cst_destroy(c1);
        lnvl_cst_destroy(c2);
    }
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* ==== Test 6: Nesting Depth Limit (256 -> LNVL2003), Fast Mode & OOM Injection =============== */

static void test_limits_fast_mode_and_oom(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    char *deep;
    size_t dpos = 0u;
    uint32_t i;
    LnvlCst *cst = NULL;

    tlay_init_alloc_(&ast, &al);

    /* 1. 257-level nested nodes MUST report LNVL2003 without stack overflow and round-trip losslessly! */
    deep = (char *)malloc(4096u);
    LNV_CHECK(deep != NULL);
    for (i = 0u; i < 257u; i++) {
        memcpy(deep + dpos, "{Row;", 5u);
        dpos += 5u;
    }
    for (i = 0u; i < 257u; i++) {
        deep[dpos++] = '}';
    }
    deep[dpos] = '\0';

    LNV_CHECK_EQ_INT(lnvl_parse(&al, deep, dpos, LNVL_PARSE_DEFAULT, &cst), LNV_OK);
    LNV_CHECK(tlay_has_diag_code_(cst, "LNVL2003"));
    tlay_assert_roundtrip_(&al, cst, deep, dpos);
    lnvl_cst_destroy(cst);
    free(deep);

    /* 2. LNVL_PARSE_FAST skips trivia nodes while still providing full AST views. */
    {
        const char *doc = "--! lnvl 1\n-- comment\n{ Row; gap = 4; { Text; text = \"x\"; }; }\n";
        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, strlen(doc), LNVL_PARSE_FAST, &cst), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(cst));
        LNV_CHECK(tlay_str_eq_(lnvl_node_type_name(lnvl_cst_root_node(cst)), "Row"));
        LNV_CHECK_EQ_INT(lnvl_node_child_count(lnvl_cst_root_node(cst)), 1u);
        lnvl_cst_destroy(cst);
    }

    /* 3. Missing version pragma emits LNVL6001 INFO (not error). */
    {
        const char *doc = "{ Row; }";
        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, strlen(doc), LNVL_PARSE_DEFAULT, &cst), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(cst));
        LNV_CHECK(tlay_has_diag_code_(cst, "LNVL6001"));
        lnvl_cst_destroy(cst);
    }

    /* 4. Systematic OOM injection across first 60 allocations: zero crashes, zero leaks! */
    {
        const char *doc = "--! lnvl 1\n{ Row; id = \"x\"; pad = { 1, 2 }; { Text; text = \"ok\"; }; }\n";
        uint32_t k;
        for (k = 1u; k <= 60u; k++) {
            ast.alloc_calls = 0u;
            ast.fail_at = (uint64_t)k;
            cst = NULL;
            {
                LnvResult r = lnvl_parse(&al, doc, strlen(doc), LNVL_PARSE_DEFAULT, &cst);
                if (r == LNV_OK) {
                    lnvl_cst_destroy(cst);
                    break;
                }
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(cst == NULL);
            }
            LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
        }
        ast.fail_at = 0u;
    }

    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* ==== Test 7: Incremental Reuse Must Never Drop Diagnostics in Erroneous Subtrees ============ */

static void assert_diags_equal_(const LnvlCst *inc, const LnvlCst *full)
{
    uint32_t n = lnvl_cst_diag_count(full);
    uint32_t i;
    LNV_CHECK_EQ_U64(lnvl_cst_green_root(inc)->hash, lnvl_cst_green_root(full)->hash);
    LNV_CHECK_EQ_INT(lnvl_cst_diag_count(inc), n);
    if (lnvl_cst_diag_count(inc) != n) return;
    for (i = 0u; i < n; i++) {
        const LnvlDiag *da = lnvl_cst_diag(inc, i);
        const LnvlDiag *db = lnvl_cst_diag(full, i);
        LNV_CHECK(da != NULL && db != NULL);
        if (da == NULL || db == NULL) continue;
        LNV_CHECK(strcmp(da->code, db->code) == 0);
        LNV_CHECK_EQ_INT(da->offset, db->offset);
        LNV_CHECK_EQ_INT(da->length, db->length);
    }
}

static void test_incremental_diag_preservation(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    tlay_init_alloc_(&ast, &al);

    /* 1. Exact 8-byte fuzz crash reproducer: `{}\0{{{{\x0f` with offset=4, old_len=1, new="{" */
    {
        static const unsigned char k_crash1[8] = { 0x7bu, 0x7du, 0x00u, 0x7bu, 0x7bu, 0x7bu, 0x7bu, 0x0fu };
        const char repl = '{';
        LnvlCst *orig = NULL, *inc = NULL, *full = NULL;
        LnvlTextEdit ed;
        LnvlStr s;
        LNV_CHECK_EQ_INT(lnvl_parse(&al, (const char *)k_crash1, sizeof(k_crash1), LNVL_PARSE_DEFAULT, &orig), LNV_OK);
        ed.offset = 4u;
        ed.old_len = 1u;
        ed.new_text = &repl;
        ed.new_len = 1u;
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(orig, &ed, LNVL_PARSE_DEFAULT, &inc, NULL), LNV_OK);
        s = lnvl_cst_source(inc);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);
        assert_diags_equal_(inc, full);
        lnvl_cst_destroy(full);
        lnvl_cst_destroy(inc);
        lnvl_cst_destroy(orig);
    }

    /* 2. Exact 4-byte fuzz crash reproducer: `{}\x91\x64` with offset=0 empty edit */
    {
        static const unsigned char k_crash2[4] = { 0x7bu, 0x7du, 0x91u, 0x64u };
        LnvlCst *orig = NULL, *inc = NULL, *full = NULL;
        LnvlTextEdit ed;
        LnvlStr s;
        LNV_CHECK_EQ_INT(lnvl_parse(&al, (const char *)k_crash2, sizeof(k_crash2), LNVL_PARSE_DEFAULT, &orig), LNV_OK);
        ed.offset = 0u;
        ed.old_len = 0u;
        ed.new_text = "";
        ed.new_len = 0u;
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(orig, &ed, LNVL_PARSE_DEFAULT, &inc, NULL), LNV_OK);
        s = lnvl_cst_source(inc);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);
        assert_diags_equal_(inc, full);
        lnvl_cst_destroy(full);
        lnvl_cst_destroy(inc);
        lnvl_cst_destroy(orig);
    }

    /* 3. Readable multi-line document: missing type name in root node BEFORE the edit point,
     * with a clean child subtree `{ Text; text = "kept"; }` that MUST still be reused! */
    {
        const char *doc =
            "--! lnvl 1\n"
            "{\n"
            "    ;\n"
            "    { Text; text = \"kept\"; };\n"
            "}\n"
            "-- trailing comment v1\n";
        const char *v1_pos = strstr(doc, "v1");
        LnvlCst *orig = NULL, *inc = NULL, *full = NULL;
        LnvlIncrementalStats stats;
        LnvlTextEdit ed;
        LnvlStr s;

        LNV_CHECK(v1_pos != NULL);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, strlen(doc), LNVL_PARSE_DEFAULT, &orig), LNV_OK);
        LNV_CHECK(tlay_has_diag_code_(orig, "LNVL2001"));

        ed.offset = (uint32_t)(v1_pos - doc);
        ed.old_len = 2u;
        ed.new_text = "v2";
        ed.new_len = 2u;
        memset(&stats, 0, sizeof(stats));
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(orig, &ed, LNVL_PARSE_DEFAULT, &inc, &stats), LNV_OK);
        s = lnvl_cst_source(inc);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);

        /* Must preserve LNVL2001 AND still reuse the clean child subtree! */
        assert_diags_equal_(inc, full);
        LNV_CHECK(tlay_has_diag_code_(inc, "LNVL2001"));
        LNV_CHECK(stats.cst_reused_green_nodes > 0u);

        lnvl_cst_destroy(full);
        lnvl_cst_destroy(inc);
        lnvl_cst_destroy(orig);
    }

    /* 4. CRLF merge across prefix newline boundary: inserting '\n' immediately after standalone '\r'
     * must not reuse the standalone '\r' token in the prefix (full lex merges "\r\n" into one token). */
    {
        const char *doc = "--! lnvl 1\n\n\r{ Text; text = \"ok\"; }\n";
        const char *cr_pos = strchr(doc, '\r');
        const char lf = '\n';
        LnvlCst *orig = NULL, *inc = NULL, *full = NULL;
        LnvlIncrementalStats stats;
        LnvlTextEdit ed;
        LnvlStr s;

        LNV_CHECK(cr_pos != NULL);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, strlen(doc), LNVL_PARSE_DEFAULT, &orig), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(orig));

        ed.offset = (uint32_t)(cr_pos - doc) + 1u;
        ed.old_len = 0u;
        ed.new_text = &lf;
        ed.new_len = 1u;
        memset(&stats, 0, sizeof(stats));
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(orig, &ed, LNVL_PARSE_DEFAULT, &inc, &stats), LNV_OK);
        s = lnvl_cst_source(inc);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);

        assert_diags_equal_(inc, full);
        LNV_CHECK(stats.lex_reused_prefix_tokens > 0u);

        lnvl_cst_destroy(full);
        lnvl_cst_destroy(inc);
        lnvl_cst_destroy(orig);
    }

    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* ==== Test 8: Sustained Incremental Reuse (50 consecutive edits + >8 dispersed edits) ======== */

static void test_incremental_sustained_reuse_50_edits(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    char doc[8192];
    size_t pos = 0u;
    uint32_t row_offsets[16];
    uint32_t r, iter;
    LnvlCst *cst = NULL;

    tlay_init_alloc_(&ast, &al);

    pos = lnv_test_addf(doc, sizeof(doc), pos, "--! lnvl 1\n{ Column;\n");
    for (r = 0u; r < 16u; r++) {
        size_t rstart = pos;
        pos = lnv_test_addf(doc, sizeof(doc), pos,
                                "  { Row; gap = 8; { Text; text = \"Item %02u\"; }; { Button; text = \"Go\"; }; };\n",
                                (unsigned)r);
        /* Byte offset of '8' in "  { Row; gap = 8;" */
        row_offsets[r] = (uint32_t)(rstart + 15u);
    }
    pos = lnv_test_addf(doc, sizeof(doc), pos, "}\n");

    LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, pos, LNVL_PARSE_DEFAULT, &cst), LNV_OK);
    LNV_CHECK(!lnvl_cst_has_errors(cst));

    /* 1. 50 consecutive single-character edits on the same line: MUST reuse green nodes on EVERY edit
     * (regression for period-8 store-cap full-reparse spike). */
    for (iter = 0u; iter < 50u; iter++) {
        char d = (char)('1' + (iter % 9u));
        LnvlTextEdit ed;
        LnvlCst *ncst = NULL;
        LnvlIncrementalStats st;
        ed.offset = row_offsets[8];
        ed.old_len = 1u;
        ed.new_text = &d;
        ed.new_len = 1u;
        memset(&st, 0, sizeof(st));
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(cst, &ed, LNVL_PARSE_DEFAULT, &ncst, &st), LNV_OK);
        LNV_CHECK(ncst != NULL && !lnvl_cst_has_errors(ncst));
        LNV_CHECK(st.cst_reused_green_nodes > 0u);
        LNV_CHECK(st.lex_reused_prefix_tokens > 0u);
        LNV_CHECK(st.lex_reused_suffix_tokens > 0u);
        doc[row_offsets[8]] = d;
        lnvl_cst_destroy(cst);
        cst = ncst;
    }
    tlay_assert_roundtrip_(&al, cst, doc, pos);

    /* 2. 12 dispersed edits across 12 distinct Row blocks (> LNVL_MAX_STORES_PER_CST = 8):
     * amortized single-store eviction must keep green reuse > 0 on EVERY edit and match full parse. */
    for (iter = 0u; iter < 12u; iter++) {
        char d = (char)('1' + ((iter + 3u) % 9u));
        LnvlTextEdit ed;
        LnvlCst *ncst = NULL;
        LnvlCst *full = NULL;
        LnvlIncrementalStats st;
        ed.offset = row_offsets[iter];
        ed.old_len = 1u;
        ed.new_text = &d;
        ed.new_len = 1u;
        memset(&st, 0, sizeof(st));
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(cst, &ed, LNVL_PARSE_DEFAULT, &ncst, &st), LNV_OK);
        LNV_CHECK(ncst != NULL && !lnvl_cst_has_errors(ncst));
        LNV_CHECK(st.cst_reused_green_nodes > 0u);
        doc[row_offsets[iter]] = d;
        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, pos, LNVL_PARSE_DEFAULT, &full), LNV_OK);
        assert_diags_equal_(ncst, full);
        LNV_CHECK_EQ_U64(lnvl_cst_green_root(ncst)->hash, lnvl_cst_green_root(full)->hash);
        lnvl_cst_destroy(full);
        lnvl_cst_destroy(cst);
        cst = ncst;
    }
    tlay_assert_roundtrip_(&al, cst, doc, pos);
    lnvl_cst_destroy(cst);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* Regression for KI-067 (G-07 Round 1 crash-f2f7cb43...): incremental reuse must verify
 * P->depth + subtree_brace_height <= LNVL_MAX_NESTING_DEPTH so a previously valid deep
 * subtree is never reused at a deeper parent nesting level where full parse emits LNVL2003. */
static void test_incremental_nesting_depth_limit(void)
{
    TestLayAlloc_ ast;
    LnvAllocator al;
    char *doc;
    size_t pos;
    uint32_t i;

    tlay_init_alloc_(&ast, &al);
    doc = (char *)malloc(8192u);
    LNV_CHECK(doc != NULL);

    /* Case 1: 256-level nested NODEs (valid) -> prepend "{Row;" (now 257 -> LNVL2003). */
    pos = 0u;
    for (i = 0u; i < LNVL_MAX_NESTING_DEPTH; i++) {
        memcpy(doc + pos, "{A;", 3u);
        pos += 3u;
    }
    for (i = 0u; i < LNVL_MAX_NESTING_DEPTH; i++) {
        doc[pos++] = '}';
    }
    doc[pos] = '\0';
    {
        LnvlCst *orig = NULL, *inc = NULL, *full = NULL;
        LnvlTextEdit ed;
        LnvlStr s;

        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, pos, LNVL_PARSE_DEFAULT, &orig), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(orig));

        ed.offset = 0u;
        ed.old_len = 0u;
        ed.new_text = "{A;";
        ed.new_len = 3u;
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(orig, &ed, LNVL_PARSE_DEFAULT, &inc, NULL), LNV_OK);
        s = lnvl_cst_source(inc);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);

        assert_diags_equal_(inc, full);
        LNV_CHECK(tlay_has_diag_code_(inc, "LNVL2003"));
        lnvl_cst_destroy(full);
        lnvl_cst_destroy(inc);
        lnvl_cst_destroy(orig);
    }

    /* Case 2: 255-level nested NODEs -> prepend "{A;" (now 256, exactly at limit -> still valid & reusable!). */
    pos = 0u;
    for (i = 0u; i < LNVL_MAX_NESTING_DEPTH - 1u; i++) {
        memcpy(doc + pos, "{A;", 3u);
        pos += 3u;
    }
    for (i = 0u; i < LNVL_MAX_NESTING_DEPTH - 1u; i++) {
        doc[pos++] = '}';
    }
    doc[pos] = '\0';
    {
        LnvlCst *orig = NULL, *inc = NULL, *full = NULL;
        LnvlIncrementalStats st;
        LnvlTextEdit ed;
        LnvlStr s;

        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, pos, LNVL_PARSE_DEFAULT, &orig), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(orig));

        ed.offset = 0u;
        ed.old_len = 0u;
        ed.new_text = "{A;";
        ed.new_len = 3u;
        memset(&st, 0, sizeof(st));
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(orig, &ed, LNVL_PARSE_DEFAULT, &inc, &st), LNV_OK);
        s = lnvl_cst_source(inc);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);

        assert_diags_equal_(inc, full);
        LNV_CHECK(!tlay_has_diag_code_(inc, "LNVL2003"));
        LNV_CHECK(st.cst_reused_green_nodes > 0u);
        lnvl_cst_destroy(full);
        lnvl_cst_destroy(inc);
        lnvl_cst_destroy(orig);
    }

    /* Case 3: 255-level nested VALUE_TABLE inside 1 NODE (= 256 total) -> insert extra '{' to reach 257. */
    pos = 0u;
    memcpy(doc + pos, "{A;x=", 5u);
    pos += 5u;
    for (i = 0u; i < LNVL_MAX_NESTING_DEPTH - 1u; i++) {
        doc[pos++] = '{';
    }
    for (i = 0u; i < LNVL_MAX_NESTING_DEPTH - 1u; i++) {
        doc[pos++] = '}';
    }
    doc[pos++] = '}';
    doc[pos] = '\0';
    {
        LnvlCst *orig = NULL, *inc = NULL, *full = NULL;
        LnvlTextEdit ed;
        LnvlStr s;

        LNV_CHECK_EQ_INT(lnvl_parse(&al, doc, pos, LNVL_PARSE_DEFAULT, &orig), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(orig));

        ed.offset = 5u;
        ed.old_len = 0u;
        ed.new_text = "{";
        ed.new_len = 1u;
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(orig, &ed, LNVL_PARSE_DEFAULT, &inc, NULL), LNV_OK);
        s = lnvl_cst_source(inc);
        LNV_CHECK_EQ_INT(lnvl_parse(&al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);

        assert_diags_equal_(inc, full);
        LNV_CHECK(tlay_has_diag_code_(inc, "LNVL2003"));
        lnvl_cst_destroy(full);
        lnvl_cst_destroy(inc);
        lnvl_cst_destroy(orig);
    }

    free(doc);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
}

/* KI-078 (11#2): mutual recursion in lnvl_p_intrinsic_ must obey LNVL_MAX_NESTING_DEPTH (256)
 * and preserve incremental/full parse parity. */
static void test_qa_intrinsic_recursion_depth_limit(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    const LnvAllocator *al;
    const uint32_t depth = 400u;
    size_t cap = (size_t)depth * 8u + 128u;
    char *doc = (char *)malloc(cap);
    size_t pos = 0u;
    uint32_t i;
    LnvlCst *cst = NULL, *inc = NULL, *full = NULL;
    LnvlTextEdit ed;
    LnvlStr s;
    LNV_REQUIRE(doc != NULL);
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    al = &tr.iface;

    pos = lnv_test_addf(doc, cap, pos, "--! lnvl 1\n{ Column; x = ");
    for (i = 0u; i < depth; ++i) {
        memcpy(doc + pos, "bind(", 5u);
        pos += 5u;
    }
    memcpy(doc + pos, "\"k\"", 3u);
    pos += 3u;
    for (i = 0u; i < depth; ++i) {
        doc[pos++] = ')';
    }
    pos = lnv_test_addf(doc, cap, pos, "; }\n");

    LNV_CHECK_EQ_INT(lnvl_parse(al, doc, pos, LNVL_PARSE_DEFAULT, &cst), LNV_OK);
    LNV_CHECK(lnvl_cst_has_errors(cst));
    LNV_CHECK(tlay_has_diag_code_(cst, "LNVL2003"));

    /* Incremental edit outside the deep intrinsic must stay identical to full parse. */
    ed.offset = 13u; /* 'C' in Column */
    ed.old_len = 6u;
    ed.new_text = "Row";
    ed.new_len = 3u;
    LNV_CHECK_EQ_INT(lnvl_parse_incremental(cst, &ed, LNVL_PARSE_DEFAULT, &inc, NULL), LNV_OK);
    s = lnvl_cst_source(inc);
    LNV_CHECK_EQ_INT(lnvl_parse(al, s.data, (size_t)s.len, LNVL_PARSE_DEFAULT, &full), LNV_OK);
    assert_diags_equal_(inc, full);
    LNV_CHECK(tlay_has_diag_code_(inc, "LNVL2003"));

    lnvl_cst_destroy(full);
    lnvl_cst_destroy(inc);
    lnvl_cst_destroy(cst);
    free(doc);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* KI-122 (11#10): LNVL_PARSE_FAST incremental parse must not reuse trivia-stripped green subtrees
 * (which previously caused spurious LNVL2001, cross-allocation pointer comparison UB, and 0 offsets). */
static void test_qa_incremental_fast_mode_parity(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    const LnvAllocator *al;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    al = &tr.iface;

    /* Case A: edit inside a node with multi-space trivia. */
    {
        static const char k_src[] = "--! lnvl 1\n{ Window;\n    { Text;   a = 1;   b = 2; };\n}\n";
        LnvlCst *cst1 = NULL, *cst2 = NULL, *full2 = NULL;
        LnvlTextEdit ed;
        LnvlStr s;
        const char *p2 = strchr(k_src, '2');
        LNV_REQUIRE(p2 != NULL);

        LNV_CHECK_EQ_INT(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_FAST, &cst1), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(cst1));

        ed.offset = (uint32_t)(p2 - k_src);
        ed.old_len = 1u;
        ed.new_text = "9";
        ed.new_len = 1u;
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(cst1, &ed, LNVL_PARSE_FAST, &cst2, NULL), LNV_OK);
        s = lnvl_cst_source(cst2);
        LNV_CHECK_EQ_INT(lnvl_parse(al, s.data, (size_t)s.len, LNVL_PARSE_FAST, &full2), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(cst2));
        assert_diags_equal_(cst2, full2);

        lnvl_cst_destroy(full2);
        lnvl_cst_destroy(cst2);
        lnvl_cst_destroy(cst1);
    }

    /* Case B: edit before a trivia-free child node {Text;} must preserve its non-zero red offset. */
    {
        static const char k_src[] = "--! lnvl 1\n{ Window; a = 1; {Text;}; }\n";
        LnvlCst *cst1 = NULL, *cst2 = NULL;
        LnvlTextEdit ed;
        LnvlNodeView root, ch;
        LnvlRange rng;
        const char *p1 = strchr(k_src, '1');
        p1 = strchr(p1 + 1, '1'); /* '1' in a = 1 */
        LNV_REQUIRE(p1 != NULL);

        LNV_CHECK_EQ_INT(lnvl_parse(al, k_src, strlen(k_src), LNVL_PARSE_FAST, &cst1), LNV_OK);
        ed.offset = (uint32_t)(p1 - k_src);
        ed.old_len = 1u;
        ed.new_text = "42";
        ed.new_len = 2u;
        LNV_CHECK_EQ_INT(lnvl_parse_incremental(cst1, &ed, LNVL_PARSE_FAST, &cst2, NULL), LNV_OK);
        LNV_CHECK(!lnvl_cst_has_errors(cst2));
        root = lnvl_cst_root_node(cst2);
        LNV_REQUIRE(lnvl_node_child_count(root) == 1u);
        ch = lnvl_node_child(root, 0u);
        rng = lnvl_node_range(ch);
        LNV_CHECK(rng.offset > 20u);

        lnvl_cst_destroy(cst2);
        lnvl_cst_destroy(cst1);
    }
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

LNV_TEST_SUITE(layout_syntax) = {
    { "layout.syntax.positive_corpus_300_plus", test_positive_corpus_300_plus },
    { "layout.syntax.negative_corpus_300_plus", test_negative_corpus_300_plus },
    { "layout.syntax.incremental_equivalence", test_incremental_equivalence },
    { "layout.syntax.ast_views_and_literals", test_ast_views_and_literals },
    { "layout.syntax.formatter_comments_and_idempotence", test_formatter_comments_and_idempotence },
    { "layout.syntax.formatter_comment_between_eq_and_value", test_formatter_comment_between_eq_and_value },
    { "layout.syntax.formatter_comment_between_return_and_node", test_formatter_comment_between_return_and_node },
    { "layout.syntax.limits_fast_mode_and_oom", test_limits_fast_mode_and_oom },
    { "layout.syntax.incremental_diag_preservation", test_incremental_diag_preservation },
    { "layout.syntax.incremental_sustained_reuse_50_edits", test_incremental_sustained_reuse_50_edits },
    { "layout.syntax.incremental_nesting_depth_limit", test_incremental_nesting_depth_limit },
    { "layout.syntax.qa_intrinsic_recursion_depth_limit", test_qa_intrinsic_recursion_depth_limit },
    { "layout.syntax.qa_incremental_fast_mode_parity", test_qa_incremental_fast_mode_parity },
};
LNV_TEST_SUITE_COUNT(layout_syntax);
