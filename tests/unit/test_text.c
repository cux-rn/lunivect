/*
 * Tests: string views, string buffer, UTF-8/UTF-16, hashing, interning.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "../../src/core/core_json_internal.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_str_views(void)
{
    LnvStr s = LNV_STR("hello world");
    LNV_CHECK(lnv_str_eq(s, lnv_str_from_cstr("hello world")));
    LNV_CHECK(!lnv_str_eq(s, LNV_STR("hello")));
    LNV_CHECK(lnv_str_starts_with(s, LNV_STR("hello")));
    LNV_CHECK(lnv_str_ends_with(s, LNV_STR("world")));
    LNV_CHECK(!lnv_str_ends_with(LNV_STR("ld"), s));
    LNV_CHECK_EQ_U64(lnv_str_find(s, LNV_STR("o w")), 4);
    LNV_CHECK(lnv_str_find(s, LNV_STR("xyz")) == SIZE_MAX);
    LNV_CHECK_EQ_U64(lnv_str_find_char(s, 'w'), 6);
    LNV_CHECK(lnv_str_eq(lnv_str_slice(s, 6, 100), LNV_STR("world")));
    LNV_CHECK(lnv_str_cmp(LNV_STR("abc"), LNV_STR("abd")) < 0);
    LNV_CHECK(lnv_str_cmp(LNV_STR("ab"), LNV_STR("abc")) < 0);
    LNV_CHECK(lnv_str_cmp(LNV_STR("abc"), LNV_STR("abc")) == 0);
    LNV_CHECK(lnv_str_from_cstr(NULL).len == 0);
}

static void test_strbuf(void)
{
    LnvStrBuf b;
    int i;
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "") == 0);
    for (i = 0; i < 1000; ++i) LNV_CHECK_OK(lnv_strbuf_append_char(&b, (char)('a' + i % 26)));
    LNV_CHECK_EQ_U64(b.len, 1000);
    LNV_CHECK(strlen(lnv_strbuf_cstr(&b)) == 1000);
    lnv_strbuf_clear(&b);
    LNV_CHECK_OK(lnv_strbuf_appendf(&b, "%d-%s-%.2f", 42, "x", 1.5));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "42-x-1.50") == 0);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "!"));
    LNV_CHECK(lnv_str_eq(lnv_strbuf_view(&b), LNV_STR("42-x-1.50!")));
    lnv_strbuf_destroy(&b);
}

/* [KI-381] What is added may be the text itself, also when it has to move for it. */
static void test_strbuf_adds_its_own_text(void)
{
    LnvStrBuf b;
    int i;
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "abcdefghij"));
    for (i = 0; i < 6; ++i) LNV_CHECK_OK(lnv_strbuf_append(&b, lnv_strbuf_view(&b)));
    LNV_CHECK_EQ_U64(b.len, 640);
    LNV_CHECK_OK(lnv_strbuf_append(&b, lnv_str_slice(lnv_strbuf_view(&b), 635, 640)));
    LNV_CHECK_OK(lnv_strbuf_append(&b, LNV_STR("01234")));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, lnv_strbuf_cstr(&b)));
    LNV_REQUIRE(b.len == 1300u && strlen(lnv_strbuf_cstr(&b)) == 1300u);
    for (i = 0; i < 1300; ++i) {
        const int k = i % 650;
        const char want = k < 640 ? (char)('a' + k % 10) : (k < 645 ? (char)('f' + k - 640) : (char)('0' + k - 645));
        if (b.data[i] != want) {
            LNV_CHECK_EQ_INT(b.data[i], want);
            break;
        }
    }
    lnv_strbuf_destroy(&b);
}

typedef struct DecodeCase {
    const char *bytes;
    size_t len;
    uint32_t cps[8];
    size_t count;
} DecodeCase;

static void test_utf8_decode_cases(void)
{
    /* Expected results follow the Unicode "maximal subpart" practice (WHATWG Encoding). */
    static const DecodeCase cases[] = {
        {"A", 1, {0x41}, 1},
        {"\xC3\xA9", 2, {0xE9}, 1},
        {"\xE4\xB8\xAD", 3, {0x4E2D}, 1},
        {"\xF0\x9F\x98\x80", 4, {0x1F600}, 1},
        {"\xEF\xBF\xBD", 3, {0xFFFD}, 1},                      /* literal U+FFFD is valid */
        {"\x80", 1, {0xFFFD}, 1},                              /* lone continuation */
        {"\xC0\xAF", 2, {0xFFFD, 0xFFFD}, 2},                  /* overlong lead byte */
        {"\xE0\x80\xAF", 3, {0xFFFD, 0xFFFD, 0xFFFD}, 3},      /* overlong 3-byte */
        {"\xED\xA0\x80", 3, {0xFFFD, 0xFFFD, 0xFFFD}, 3},      /* surrogate */
        {"\xF4\x90\x80\x80", 4, {0xFFFD, 0xFFFD, 0xFFFD, 0xFFFD}, 4}, /* > U+10FFFF */
        {"\xE4\xB8", 2, {0xFFFD}, 1},                          /* truncated */
        {"\xE4\xB8" "A", 3, {0xFFFD, 0x41}, 2},                /* truncated then ASCII (not consumed) */
        {"\xF0\x9F\x98" "\xC3\xA9", 5, {0xFFFD, 0xE9}, 2},
        {"\xFF\xFE", 2, {0xFFFD, 0xFFFD}, 2},
    };
    size_t c;
    for (c = 0; c < LNV_ARRAY_COUNT(cases); ++c) {
        size_t off = 0, n = 0;
        uint32_t got[16];
        while (off < cases[c].len && n < 16) got[n++] = lnv_utf8_decode(cases[c].bytes, cases[c].len, &off);
        LNV_CHECK_EQ_U64(n, cases[c].count);
        if (n == cases[c].count) {
            size_t i;
            for (i = 0; i < n; ++i) LNV_CHECK_EQ_U64(got[i], cases[c].cps[i]);
        }
        LNV_CHECK(lnv_utf8_validate(cases[c].bytes, cases[c].len, NULL) == (c < 5));
    }
}

static void test_utf8_roundtrip_all_scalars(void)
{
    uint32_t cp;
    char buf[4];
    for (cp = 0; cp <= 0x10FFFFu; ++cp) {
        size_t n, off = 0;
        uint32_t back;
        if (cp >= 0xD800u && cp <= 0xDFFFu) continue;
        n = lnv_utf8_encode(cp, buf);
        if (!lnv_utf8_validate(buf, n, NULL)) { LNV_CHECK_EQ_U64(cp, 0xFFFFFFFFu); break; }
        back = lnv_utf8_decode(buf, n, &off);
        if (back != cp || off != n) { LNV_CHECK_EQ_U64(back, cp); break; }
    }
    LNV_CHECK_EQ_U64(lnv_utf8_encode(0xD800u, buf), 3);   /* surrogate -> U+FFFD */
    LNV_CHECK((unsigned char)buf[0] == 0xEF);
}

static void test_utf8_sanitize_count(void)
{
    LnvStrBuf b;
    size_t err = 0;
    const char bad[] = "ok\xC3(\xE2\x82\xAC";
    lnv_strbuf_init(&b, NULL);
    LNV_CHECK(!lnv_utf8_validate(bad, sizeof(bad) - 1u, &err));
    LNV_CHECK_EQ_U64(err, 2);
    LNV_CHECK_OK(lnv_utf8_sanitize(bad, sizeof(bad) - 1u, &b));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "ok\xEF\xBF\xBD(\xE2\x82\xAC") == 0);
    LNV_CHECK(lnv_utf8_validate(b.data, b.len, NULL));
    LNV_CHECK_EQ_U64(lnv_utf8_count("a\xE4\xB8\xAD\xF0\x9F\x98\x80", 8), 3);
    lnv_strbuf_destroy(&b);
}

static void test_utf16(void)
{
    const char *s = "A\xE4\xB8\xAD\xF0\x9F\x98\x80";   /* A, U+4E2D, U+1F600 */
    uint16_t w[8];
    char back[16];
    size_t n = 0, m = 0;
    const uint16_t lone[] = {0x41, 0xD800};
    LNV_CHECK_OK(lnv_utf8_to_utf16(s, strlen(s), NULL, 0, &n));
    LNV_CHECK_EQ_U64(n, 4);
    LNV_CHECK_OK(lnv_utf8_to_utf16(s, strlen(s), w, 8, &n));
    LNV_CHECK(w[0] == 0x41 && w[1] == 0x4E2D && w[2] == 0xD83D && w[3] == 0xDE00);
    LNV_CHECK_EQ_INT(lnv_utf8_to_utf16(s, strlen(s), w, 2, &n), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_utf16_to_utf8(w, 4, back, sizeof(back), &m));
    LNV_CHECK(m == strlen(s) && memcmp(back, s, m) == 0);
    LNV_CHECK_EQ_INT(lnv_utf16_to_utf8(lone, 2, back, sizeof(back), &m), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_utf8_to_utf16("\xC0\x80", 2, w, 8, &n), LNV_ERR_INVALID_DATA);
}

static void test_hash(void)
{
    uint64_t h1 = lnv_hash_bytes("abc", 3, 0), h2 = lnv_hash_bytes("abd", 3, 0);
    LNV_CHECK(h1 != h2);
    LNV_CHECK(lnv_hash_bytes("abc", 3, 1) != h1);
    LNV_CHECK(lnv_hash_bytes("", 0, 0) != lnv_hash_bytes("\0", 1, 0));
    LNV_CHECK(lnv_hash_bytes("12345678abc", 11, 0) == lnv_hash_bytes("12345678abc", 11, 0));
}

static void test_crc32c(void)
{
    uint8_t zeros[32];
    uint8_t ones[32];
    uint8_t asc[32];
    uint8_t desc[32];
    size_t i, split;
    uint32_t c;

    memset(zeros, 0x00, sizeof(zeros));
    memset(ones, 0xFF, sizeof(ones));
    for (i = 0; i < 32u; ++i) {
        asc[i] = (uint8_t)i;
        desc[i] = (uint8_t)(31u - i);
    }

    /* RFC 3720 Appendix B.4 Castagnoli CRC32C standard test vectors */
    LNV_CHECK_EQ_U64(lnv_crc32c(NULL, 0u), 0x00000000u);
    LNV_CHECK_EQ_U64(lnv_crc32c(NULL, 16u), 0x00000000u);
    LNV_CHECK_EQ_U64(lnv_crc32c("", 0u), 0x00000000u);
    LNV_CHECK_EQ_U64(lnv_crc32c("123456789", 9u), 0xE3069283u);
    LNV_CHECK_EQ_U64(lnv_crc32c(zeros, 32u), 0x8A9136AAu);
    LNV_CHECK_EQ_U64(lnv_crc32c(ones, 32u), 0x62A8AB43u);
    LNV_CHECK_EQ_U64(lnv_crc32c(asc, 32u), 0x46DD794Eu);
    LNV_CHECK_EQ_U64(lnv_crc32c(desc, 32u), 0x113FDB5Cu);

    /* Multi-chunk streaming equals one-shot bit-for-bit across every split point */
    {
        static const char digits[] = "123456789";
        for (split = 0u; split <= 9u; ++split) {
            c = lnv_crc32c_update(0u, digits, split);
            c = lnv_crc32c_update(c, NULL, 5u);
            c = lnv_crc32c_update(c, "ignored", 0u);
            c = lnv_crc32c_update(c, &digits[split], 9u - split);
            LNV_CHECK_EQ_U64(c, 0xE3069283u);
        }
    }

    /* Byte-by-byte streaming over 32-byte ascending sequence */
    c = 0u;
    for (i = 0u; i < 32u; ++i) {
        c = lnv_crc32c_update(c, &asc[i], 1u);
    }
    LNV_CHECK_EQ_U64(c, 0x46DD794Eu);
}

static void test_intern(void)
{
    LnvStrIntern in;
    uint32_t a = 0, b = 0, c = 0, i;
    char buf[32];
    lnv_str_intern_init(&in, NULL, 0x9E3779B97F4A7C15ull);
    LNV_CHECK_OK(lnv_str_intern(&in, LNV_STR("width"), &a));
    LNV_CHECK_OK(lnv_str_intern(&in, LNV_STR("height"), &b));
    LNV_CHECK_OK(lnv_str_intern(&in, LNV_STR("width"), &c));
    LNV_CHECK(a != 0 && a == c && a != b);
    LNV_CHECK(lnv_str_eq(lnv_str_intern_get(&in, b), LNV_STR("height")));
    LNV_CHECK_EQ_U64(lnv_str_intern_find(&in, LNV_STR("missing")), 0);
    for (i = 0; i < 5000; ++i) {
        uint32_t id;
        int n = snprintf(buf, sizeof(buf), "key%u", (unsigned)i);
        LNV_CHECK_OK(lnv_str_intern(&in, lnv_str_make(buf, (size_t)n), &id));
        LNV_CHECK(lnv_str_intern_find(&in, lnv_str_make(buf, (size_t)n)) == id);
    }
    LNV_CHECK_EQ_U64(lnv_str_intern_count(&in), 5002);
    LNV_CHECK(lnv_str_intern_get(&in, 99999).len == 0);
    lnv_str_intern_destroy(&in);
}

static void test_numfmt_c_locale(void)
{
    double v = 0.0;
    size_t consumed = 0u;
    char buf[64];
    size_t out_len = 0u;

    /* 1. Argument validation & empty / non-numeric / leading whitespace rejection */
    LNV_CHECK_EQ_INT(lnv_parse_f64(NULL, 3u, &v, &consumed), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_parse_f64("1.5", 3u, NULL, &consumed), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_parse_f64("", 0u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_U64(consumed, 0u);
    LNV_CHECK_EQ_INT(lnv_parse_f64(" 1.5", 4u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64("abc", 3u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64(".", 1u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64("+", 1u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64("-", 1u, &v, &consumed), LNV_ERR_INVALID_DATA);

    /* 2. inf / nan / hex rejection */
    LNV_CHECK_EQ_INT(lnv_parse_f64("inf", 3u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64("-inf", 4u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64("infinity", 8u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64("nan", 3u, &v, &consumed), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_parse_f64("+NaN", 4u, &v, &consumed), LNV_ERR_INVALID_DATA);
    /* Hex literal stops after '0' (not parsed as hex 16) */
    LNV_CHECK_EQ_INT(lnv_parse_f64("0x10", 4u, &v, &consumed), LNV_OK);
    LNV_CHECK_EQ_U64(consumed, 1u);
    LNV_CHECK(v == 0.0);

    /* 3. Slice length truncation & non-NUL-terminated input */
    {
        const char raw_no_nul[5] = {'1', '2', '.', '5', '9'};
        LNV_CHECK_EQ_INT(lnv_parse_f64(raw_no_nul, 4u, &v, &consumed), LNV_OK);
        LNV_CHECK_EQ_U64(consumed, 4u);
        LNV_CHECK(fabs(v - 12.5) < 1e-12);
    }
    /* Truncated mid-exponent ("1.5e" -> consumes "1.5", leaves "e") */
    LNV_CHECK_EQ_INT(lnv_parse_f64("1.5e2", 4u, &v, &consumed), LNV_OK);
    LNV_CHECK_EQ_U64(consumed, 3u);
    LNV_CHECK(fabs(v - 1.5) < 1e-12);
    /* Trailing unit ("12.5dp" -> consumes 4) */
    LNV_CHECK_EQ_INT(lnv_parse_f64("12.5dp", 6u, &v, &consumed), LNV_OK);
    LNV_CHECK_EQ_U64(consumed, 4u);
    LNV_CHECK(fabs(v - 12.5) < 1e-12);
    /* Optional out_consumed = NULL */
    LNV_CHECK_EQ_INT(lnv_parse_f64("-.25e+2", 7u, &v, NULL), LNV_OK);
    LNV_CHECK(fabs(v - (-25.0)) < 1e-12);

    /* 4. Overflow -> LNV_ERR_LIMIT_EXCEEDED with +/-HUGE_VAL; underflow -> LNV_OK (0.0) */
    LNV_CHECK_EQ_INT(lnv_parse_f64("1e500", 5u, &v, &consumed), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(consumed, 5u);
    LNV_CHECK(isinf(v) && v > 0.0);
    LNV_CHECK_EQ_INT(lnv_parse_f64("-1e500", 6u, &v, &consumed), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(consumed, 6u);
    LNV_CHECK(isinf(v) && v < 0.0);
    LNV_CHECK_EQ_INT(lnv_parse_f64("1e-500", 6u, &v, &consumed), LNV_OK);
    LNV_CHECK_EQ_U64(consumed, 6u);
    LNV_CHECK(v == 0.0);

    /* 5. Overlong decimal token (> 127 bytes) rejected cleanly */
    {
        char big[140];
        memset(big, '1', sizeof(big));
        LNV_CHECK_EQ_INT(lnv_parse_f64(big, sizeof(big), &v, &consumed), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_U64(consumed, 0u);
    }

    /* 6. lnv_format_f64 validation, non-finite rejection, length query & truncation */
    LNV_CHECK_EQ_INT(lnv_format_f64(0.5, 0, buf, sizeof(buf), &out_len), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_format_f64(0.5, 18, buf, sizeof(buf), &out_len), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_format_f64((double)HUGE_VAL, 6, buf, sizeof(buf), &out_len), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_format_f64(-(double)HUGE_VAL, 6, buf, sizeof(buf), &out_len), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_format_f64((double)NAN, 6, buf, sizeof(buf), &out_len),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_format_f64(0.5, 6, NULL, 10u, &out_len), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_format_f64(0.5, 6, NULL, 0u, NULL), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_EQ_INT(lnv_format_f64(-12.345, 6, NULL, 0u, &out_len), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(out_len, 7u); /* "-12.345" */
    buf[0] = 'X';
    LNV_CHECK_EQ_INT(lnv_format_f64(-12.345, 6, buf, 7u, &out_len), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(out_len, 7u);
    LNV_CHECK_EQ_INT(buf[0], '\0');
    LNV_CHECK_EQ_INT(lnv_format_f64(-12.345, 6, buf, 8u, &out_len), LNV_OK);
    LNV_CHECK_EQ_U64(out_len, 7u);
    LNV_CHECK(strcmp(buf, "-12.345") == 0);

    /* 7. German / comma-decimal locale independence */
    {
        static const char *const k_cands[] = {
#if defined(_WIN32)
            "de-DE", "de_DE.UTF-8", "German_Germany.1252", "fr-FR"
#else
            "de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8"
#endif
        };
        char saved[256];
        const char *orig = setlocale(LC_ALL, NULL);
        bool active = false;
        size_t i;
        if (orig == NULL || strlen(orig) >= sizeof(saved)) {
            fprintf(stdout, "[SKIP] text.numfmt_c_locale (comma locale): failed to snapshot current locale\n");
            return;
        }
        memcpy(saved, orig, strlen(orig) + 1u);
        for (i = 0u; i < sizeof(k_cands) / sizeof(k_cands[0]); i++) {
            if (setlocale(LC_ALL, k_cands[i]) != NULL) {
                const struct lconv *lc = localeconv();
                if (lc != NULL && lc->decimal_point != NULL && lc->decimal_point[0] == ',') {
                    active = true;
                    break;
                }
            }
        }
        if (!active) {
            (void)setlocale(LC_ALL, saved);
            fprintf(stdout, "[SKIP] text.numfmt_c_locale (comma locale): no comma-decimal locale installed\n");
            return;
        }

        /* Prove CRT uses ',' under this locale, while Core API strictly uses '.' */
        (void)snprintf(buf, sizeof(buf), "%.1f", 0.5);
        LNV_CHECK(strcmp(buf, "0,5") == 0);

        LNV_CHECK_EQ_INT(lnv_parse_f64("0.5", 3u, &v, &consumed), LNV_OK);
        LNV_CHECK_EQ_U64(consumed, 3u);
        LNV_CHECK(fabs(v - 0.5) < 1e-12);

        LNV_CHECK_EQ_INT(lnv_parse_f64("-12.75e-2", 9u, &v, &consumed), LNV_OK);
        LNV_CHECK_EQ_U64(consumed, 9u);
        LNV_CHECK(fabs(v - (-0.1275)) < 1e-12);

        /* Comma is NOT accepted as a decimal separator */
        LNV_CHECK_EQ_INT(lnv_parse_f64("0,5", 3u, &v, &consumed), LNV_OK);
        LNV_CHECK_EQ_U64(consumed, 1u);
        LNV_CHECK(v == 0.0);

        LNV_CHECK_EQ_INT(lnv_format_f64(0.5, 6, buf, sizeof(buf), &out_len), LNV_OK);
        LNV_CHECK(strcmp(buf, "0.5") == 0);
        LNV_CHECK_EQ_INT(lnv_format_f64(-12.345, 14, buf, sizeof(buf), &out_len), LNV_OK);
        LNV_CHECK(strcmp(buf, "-12.345") == 0);

        (void)setlocale(LC_ALL, saved);
    }
}

static uint64_t test_f64_bits_(double x)
{
    uint64_t b = 0u;
    memcpy(&b, &x, sizeof(b));
    return b;
}

static uint64_t test_rng_next_(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 2685821657736338717ULL;
}

static void test_parse_f64_fast_path_bit_exact(void)
{
    static const char *const k_edges[] = {
        "0", "+0", "-0", "0.0", "-0.0", "0.0000", "-0.0000",
        "0e0", "-0e0", "0e999", "-0e999", "0e-999", "-0e-999",
        "0.000e999999999999", "-0.000e999999999999",
        /* 15 significant digits (fast path) */
        "999999999999999", "-999999999999999",
        "123456789012345", "-123456789012345",
        "123456789012345e22", "123456789012345e-22",
        "1.23456789012345e22", "1.23456789012345e-8",
        "123456789012345000", "-123456789012345000",
        "900719925474099", "999999999999999e22", "999999999999999e-22",
        "999999999999995e-22", "35184372088832e-22",
        "1.2345678901234500000000", "0.000000123456789012345",
        /* 16 significant digits (fallback) */
        "9007199254740993", "1000000000000001", "1234567890123456",
        "-1234567890123456", "1.234567890123456e0",
        "1.234567890123456e22", "1.234567890123456e-22",
        "9999999999999999", "10000000000000009e-22",
        /* Exponent 22 / -22 vs 23 / -23 boundaries */
        "1e22", "-1e22", "1e-22", "-1e-22", "5e-22", "5e-23",
        "1e23", "-1e23", "1e-23", "-1e-23",
        "123456789012345e23", "123456789012345e-23",
        "10000000000000000000000", "100000000000000000000000",
        "0.0000000000000000000001", "0.00000000000000000000001",
        "0.123456789012345e-7", "0.123456789012345e-8",
        "123456789012345e8", "123456789012345e9",
        /* Truncated exponents / suffixes */
        "12345.6789e", "1.5e+", "1.5e-", "0.25x", "-0.0abc",
        /* Exact half-way rounding stresses */
        "2.225073858507201e-22", "9.00719925474099e15",
        "1.00000000000001e-22", "1.000000000000001e-22"
    };
    char saved_loc[256];
    const char *orig_loc = setlocale(LC_NUMERIC, NULL);
    bool restored = false;
    uint64_t rng = 0x5EED1234F00DC0DEULL;
    size_t i;
    size_t mismatches = 0u;

    if (orig_loc != NULL && strlen(orig_loc) < sizeof(saved_loc)) {
        memcpy(saved_loc, orig_loc, strlen(orig_loc) + 1u);
        restored = true;
    }
    LNV_CHECK(setlocale(LC_NUMERIC, "C") != NULL);

    for (i = 0u; i < sizeof(k_edges) / sizeof(k_edges[0]); ++i) {
        const char *s = k_edges[i];
        size_t slen = strlen(s);
        char *endp = NULL;
        double ref = strtod(s, &endp);
        double got = 0.0;
        size_t consumed = 0u;
        LnvResult r = lnv_parse_f64(s, slen, &got, &consumed);
        size_t ref_consumed = (size_t)(endp - s);
        if (r != LNV_OK || consumed != ref_consumed ||
            test_f64_bits_(got) != test_f64_bits_(ref)) {
            if (mismatches < 10u) {
                fprintf(stderr,
                        "edge mismatch [%s]: r=%d consumed=%zu/%zu got=%016llx ref=%016llx\n",
                        s, (int)r, consumed, ref_consumed,
                        (unsigned long long)test_f64_bits_(got),
                        (unsigned long long)test_f64_bits_(ref));
            }
            mismatches++;
        }
    }

    for (i = 0u; i < 240000u; ++i) {
        char buf[120];
        size_t pos = 0u;
        uint64_t r0 = test_rng_next_(&rng);
        uint64_t r1 = test_rng_next_(&rng);
        int sign_kind = (int)(r0 % 3u);
        size_t lead_zeros = (size_t)((r0 >> 4) % 4u);
        size_t sig = 1u + (size_t)((r0 >> 8) % 20u); /* 1..20 significant digits */
        size_t trail_zeros = (size_t)((r0 >> 16) % 4u);
        size_t total_digits = lead_zeros + sig + trail_zeros;
        int dot_kind = (int)((r0 >> 20) % 4u); /* 0=none, 1=before, 2=inside, 3=after */
        size_t dot_pos = 0u;
        int has_exp = (int)((r0 >> 24) & 1u);
        int exp_v = (int)((r1 % 61u)) - 30; /* -30..30 */
        char exp_ch = ((r1 >> 8) & 1u) ? 'E' : 'e';
        int exp_plus = (int)((r1 >> 9) & 1u);
        size_t d;
        char *endp = NULL;
        double ref;
        double got = 0.0;
        size_t consumed = 0u;
        LnvResult res;

        if (dot_kind == 1) dot_pos = 0u;
        else if (dot_kind == 2) {
            dot_pos = (total_digits > 1u) ? (1u + (size_t)((r0 >> 28) % (total_digits - 1u))) : 0u;
        }
        else if (dot_kind == 3) dot_pos = total_digits;

        if (sign_kind == 1) buf[pos++] = '+';
        else if (sign_kind == 2) buf[pos++] = '-';

        for (d = 0u; d < total_digits; ++d) {
            if (dot_kind != 0 && d == dot_pos) buf[pos++] = '.';
            if (d < lead_zeros || d >= lead_zeros + sig) {
                buf[pos++] = '0';
            } else {
                uint64_t rd = test_rng_next_(&rng);
                if (d == lead_zeros || d == lead_zeros + sig - 1u) {
                    buf[pos++] = (char)('1' + (rd % 9u));
                } else {
                    buf[pos++] = (char)('0' + (rd % 10u));
                }
            }
        }
        if (dot_kind == 3 && dot_pos == total_digits) buf[pos++] = '.';

        if (has_exp) {
            buf[pos++] = exp_ch;
            if (exp_v < 0) {
                buf[pos++] = '-';
                exp_v = -exp_v;
            } else if (exp_plus) {
                buf[pos++] = '+';
            }
            if (exp_v >= 10) buf[pos++] = (char)('0' + (exp_v / 10));
            buf[pos++] = (char)('0' + (exp_v % 10));
        }
        buf[pos] = '\0';

        ref = strtod(buf, &endp);
        res = lnv_parse_f64(buf, pos, &got, &consumed);
        if (res != LNV_OK || consumed != pos || (size_t)(endp - buf) != pos ||
            test_f64_bits_(got) != test_f64_bits_(ref)) {
            if (mismatches < 10u) {
                fprintf(stderr,
                        "fuzz mismatch [%s]: r=%d consumed=%zu/%zu got=%016llx ref=%016llx\n",
                        buf, (int)res, consumed, pos,
                        (unsigned long long)test_f64_bits_(got),
                        (unsigned long long)test_f64_bits_(ref));
            }
            mismatches++;
        }
    }

    if (restored) (void)setlocale(LC_NUMERIC, saved_loc);
    LNV_CHECK_EQ_U64(mismatches, 0u);
}

static void test_json_internal(void)
{
    const LnvAllocator *alloc = lnv_default_allocator();
    LnvJsonDoc doc;

    /* Normal parse + f64 extraction */
    {
        const char *js = "{\"id\":\"panel_1\",\"i\":42,\"f\":0.25}";
        LnvJsonLimits lim = lnv_json_limits_default();
        double v = 0.0;
        LNV_CHECK_OK(lnv_json_parse_ex(alloc, js, strlen(js), &lim, &doc));
        LNV_CHECK(!lnv_json_obj_has_duplicate_keys(doc.root));
        LNV_CHECK(lnv_json_str_is_clean_id(lnv_json_obj_get(doc.root, "id"), 64u));
        LNV_CHECK(!lnv_json_str_is_clean_id(lnv_json_obj_get(doc.root, "id"), 4u));
        LNV_CHECK(lnv_json_get_f64(lnv_json_obj_get(doc.root, "i"), &v));
        LNV_CHECK(v == 42.0);
        LNV_CHECK(lnv_json_get_f64(lnv_json_obj_get(doc.root, "f"), &v));
        LNV_CHECK(fabs(v - 0.25) < 1e-12);
        LNV_CHECK(!lnv_json_get_f64(lnv_json_obj_get(doc.root, "id"), &v));
        lnv_json_doc_destroy(&doc);
    }

    /* Limit checks: max_bytes, max_depth, max_nodes, max_arena */
    {
        const char *js = "{\"a\":[1,2,3]}";
        LnvJsonLimits lim = lnv_json_limits_default();
        lim.max_bytes = 5u;
        LNV_CHECK_EQ_INT(lnv_json_parse_ex(alloc, js, strlen(js), &lim, &doc), LNV_ERR_LIMIT_EXCEEDED);

        lim = lnv_json_limits_default();
        lim.max_depth = 1u;
        LNV_CHECK_EQ_INT(lnv_json_parse_ex(alloc, js, strlen(js), &lim, &doc), LNV_ERR_LIMIT_EXCEEDED);

        lim = lnv_json_limits_default();
        lim.max_nodes = 2u;
        LNV_CHECK_EQ_INT(lnv_json_parse_ex(alloc, js, strlen(js), &lim, &doc), LNV_ERR_LIMIT_EXCEEDED);

        /* Arena cap (small budget returns OUT_OF_MEMORY with zero leaks). */
        {
            LnvTrackingAllocator t;
            const char *big = "{\"a\":\"0123456789abcdef0123456789abcdef\",\"b\":[1,2,3,4,5,6,7,8]}";
            LNV_CHECK_OK(lnv_tracking_allocator_init(&t, NULL));
            lim = lnv_json_limits_default();
            lim.max_arena = 32u;
            LNV_CHECK_EQ_INT(lnv_json_parse_ex(&t.iface, big, strlen(big), &lim, &doc), LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(doc.root == NULL);
            LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, NULL, NULL), 0u);
            lnv_tracking_allocator_destroy(&t);
        }

        /* Failing-allocator OOM sweep across parse allocations: zero leaks on every failure. */
        {
            const char *sample = "{\"version\":1,\"root\":{\"type\":\"tabs\",\"panels\":[\"alpha\",\"beta\"],\"active\":0},\"floating\":[]}";
            int k;
            for (k = 0; k < 16; ++k) {
                LnvTrackingAllocator t;
                LnvResult pr;
                LNV_CHECK_OK(lnv_tracking_allocator_init(&t, NULL));
                lnv_tracking_allocator_fail_after(&t, k);
                pr = lnv_json_parse_ex(&t.iface, sample, strlen(sample), NULL, &doc);
                if (pr == LNV_OK) {
                    lnv_json_doc_destroy(&doc);
                } else {
                    LNV_CHECK_EQ_INT(pr, LNV_ERR_OUT_OF_MEMORY);
                    LNV_CHECK(doc.root == NULL);
                }
                lnv_tracking_allocator_fail_after(&t, -1);
                LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, NULL, NULL), 0u);
                lnv_tracking_allocator_destroy(&t);
                if (pr == LNV_OK) break;
            }
        }
    }

    /* Duplicate keys (raw and escaped) & clean ID checks (embedded NUL, control chars, DEL, empty) */
    {
        const char *dup_js = "{\"a\":1,\"a\":2}";
        const char *esc_dup_js = "{\"version\":1,\"ver\\u0073ion\":2}";
        const char *bad_id_js = "{\"nul\":\"a\\u0000b\",\"ctrl\":\"a\\u0007b\",\"del\":\"a\\u007fb\",\"empty\":\"\"}";
        LNV_CHECK_OK(lnv_json_parse(alloc, dup_js, strlen(dup_js), &doc));
        LNV_CHECK(lnv_json_obj_has_duplicate_keys(doc.root));
        lnv_json_doc_destroy(&doc);

        LNV_CHECK_OK(lnv_json_parse(alloc, esc_dup_js, strlen(esc_dup_js), &doc));
        LNV_CHECK(lnv_json_obj_has_duplicate_keys(doc.root));
        lnv_json_doc_destroy(&doc);

        LNV_CHECK_OK(lnv_json_parse(alloc, bad_id_js, strlen(bad_id_js), &doc));
        LNV_CHECK(!lnv_json_str_is_clean_id(lnv_json_obj_get(doc.root, "nul"), 64u));
        LNV_CHECK(!lnv_json_str_is_clean_id(lnv_json_obj_get(doc.root, "ctrl"), 64u));
        LNV_CHECK(!lnv_json_str_is_clean_id(lnv_json_obj_get(doc.root, "del"), 64u));
        LNV_CHECK(!lnv_json_str_is_clean_id(lnv_json_obj_get(doc.root, "empty"), 64u));
        lnv_json_doc_destroy(&doc);
    }

    /* lnv_json_write_f64: KI-401 17-digit double round-trip (non-integers & boundaries),
     * NaN/Inf rejected, and exact i64 path preserved for LSP integer IDs. */
    {
        static const double cases[] = {
            0.0,
            0.5,
            1.0000000001,
            -3.141592653589793,
            0.1234567890123456,
            1e-300,
            1e300,
            2.2250738585072014e-308,
            1.7976931348623157e+308
        };
        size_t i;
        LnvStrBuf sb;
        lnv_strbuf_init(&sb, alloc);
        for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            double out_v = 0.0;
            lnv_strbuf_clear(&sb);
            LNV_CHECK_OK(lnv_json_write_f64(&sb, cases[i]));
            LNV_CHECK_OK(lnv_json_parse(alloc, lnv_strbuf_cstr(&sb), sb.len, &doc));
            LNV_CHECK(lnv_json_get_f64(doc.root, &out_v));
            LNV_CHECK(out_v == cases[i]);
            lnv_json_doc_destroy(&doc);
        }
        LNV_CHECK_EQ_INT(lnv_json_write_f64(&sb, (double)NAN), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_json_write_f64(&sb, (double)INFINITY), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_json_write_f64(&sb, -(double)INFINITY), LNV_ERR_INVALID_ARGUMENT);

        /* Exact int64 round-trip remains on the integer path. */
        {
            int64_t out_i = 0;
            lnv_strbuf_clear(&sb);
            LNV_CHECK_OK(lnv_json_write_i64(&sb, INT64_MAX));
            LNV_CHECK_OK(lnv_json_parse(alloc, lnv_strbuf_cstr(&sb), sb.len, &doc));
            LNV_CHECK(doc.root->kind == LNV_JSON_INT64);
            LNV_CHECK(lnv_json_get_i64(doc.root, &out_i));
            LNV_CHECK(out_i == INT64_MAX);
            lnv_json_doc_destroy(&doc);
        }
        lnv_strbuf_destroy(&sb);
    }
}

LNV_TEST_SUITE(text) = {
    {"text.str_views", test_str_views},
    {"text.strbuf", test_strbuf},
    {"text.strbuf_adds_its_own_text", test_strbuf_adds_its_own_text},
    {"text.utf8_decode_cases", test_utf8_decode_cases},
    {"text.utf8_roundtrip_all_scalars", test_utf8_roundtrip_all_scalars},
    {"text.utf8_sanitize_count", test_utf8_sanitize_count},
    {"text.utf16", test_utf16},
    {"text.hash", test_hash},
    {"text.crc32c", test_crc32c},
    {"text.intern", test_intern},
    {"text.numfmt_c_locale", test_numfmt_c_locale},
    {"text.parse_f64_fast_path_bit_exact", test_parse_f64_fast_path_bit_exact},
    {"text.json_internal", test_json_internal},
};
LNV_TEST_SUITE_COUNT(text);
