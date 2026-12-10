/*
 * Tests: string views, string buffer, UTF-8/UTF-16, hashing, interning.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <stdio.h>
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

LNV_TEST_SUITE(text) = {
    {"text.str_views", test_str_views},
    {"text.strbuf", test_strbuf},
    {"text.utf8_decode_cases", test_utf8_decode_cases},
    {"text.utf8_roundtrip_all_scalars", test_utf8_roundtrip_all_scalars},
    {"text.utf8_sanitize_count", test_utf8_sanitize_count},
    {"text.utf16", test_utf16},
    {"text.hash", test_hash},
    {"text.crc32c", test_crc32c},
    {"text.intern", test_intern},
};
LNV_TEST_SUITE_COUNT(text);
