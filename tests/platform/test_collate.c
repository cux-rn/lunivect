/*
 * Lunivect Platform - tests: strings in the order of a language (RFC-0042 section 7).
 * SPDX-License-Identifier: MIT
 *
 * The systems do not agree about whole lists, so these tests only ask for what all of them must have in common, and that
 * lnv_collator_compare and lnv_collator_sort say the same and that it is an order, whatever the strings are.
 * On Linux the languages must be installed (locale-gen zh_CN.UTF-8 de_DE.UTF-8). Without them the tests of these languages
 * are skipped, unless LNV_TEST_LOCALES_REQUIRED is set.
 * On Android the order comes from Java, which a program that is started with adb does not have: only the text is tested here,
 * and examples/android-hello writes the rest to the log.
 */
#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L /* setenv */
#endif
#include "lnv_test.h"

#include "collate_internal.h"
#include "platform_internal.h"

#include "lunivect/core/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int sign_of(int x) { return (x > 0) - (x < 0); }

static LnvStr str_of(const char *s) { return lnv_str_from_cstr(s); }

#if !defined(__ANDROID__)
/* NULL if the system has no data for the language, or if it failed. */
static LnvCollator *open_language(const char *language, uint32_t flags)
{
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvCollator *c = NULL;
    d.language = language;
    d.flags = flags;
    LNV_CHECK_OK(lnv_collator_create(&d, &c));
    if (c != NULL && !lnv_collator_has_language(c)) {
        lnv_collator_destroy(c);
        c = NULL;
#if defined(LNV_PLATFORM_LINUX)
        if (getenv("LNV_TEST_LOCALES_REQUIRED") == NULL) printf("[SKIP] the language \"%s\" is not installed\n", language);
        else
#endif
        lnv_test_failf(__FILE__, __LINE__, "no data for \"%s\"", language);
    }
    return c;
}
#endif

/* ---- The text ------------------------------------------------------------------------------- */

static void test_collate_tags(void)
{
    static const char *const good[] = {"de", "zh-CN", "zh-Hant-TW", "sr-Latn-RS", "es-419", "de-CH-1901", "zh-u-co-stroke", "xx-YY", "fil", "abcdefgh"};
    static const char *const bad[] = {"", "-", "a", "-de", "de-", "de--DE", "de_DE", "de DE", "1a", "d1-DE", "abcdefghi", "de-abcdefghi", "de.UTF-8", "de@euro", "\xC3\xA4\xC3\xA4", "../x"};
    char longest[LNV_LOCALE_TAG_MAX_LEN + 1u];
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(good); ++i) {
        if (!lnv_locale_tag_ok_(good[i])) lnv_test_failf(__FILE__, __LINE__, "\"%s\" is a tag", good[i]);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(bad); ++i) {
        LnvCollatorDesc d = lnv_collator_desc_default();
        LnvCollator *c = (LnvCollator *)&d;
        d.language = bad[i];
        if (lnv_locale_tag_ok_(bad[i])) lnv_test_failf(__FILE__, __LINE__, "\"%s\" is no tag", bad[i]);
        LNV_CHECK_EQ_INT(lnv_collator_create(&d, &c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(c == NULL);
    }
    LNV_CHECK(!lnv_locale_tag_ok_(NULL));
    memset(longest, 'a', sizeof(longest));
    for (i = 2u; i < sizeof(longest); i += 3u) longest[i] = '-';
    longest[LNV_LOCALE_TAG_MAX_LEN - 2u] = 'a';
    longest[LNV_LOCALE_TAG_MAX_LEN - 1u] = '\0';
    LNV_CHECK(lnv_locale_tag_ok_(longest));                /* 255 bytes */
    longest[LNV_LOCALE_TAG_MAX_LEN - 1u] = 'a';
    longest[LNV_LOCALE_TAG_MAX_LEN] = '\0';
    LNV_CHECK(!lnv_locale_tag_ok_(longest));
}

static void test_collate_posix_names(void)
{
    static const struct { const char *language, *user, *want; } cases[] = {
        {"zh-CN", NULL, "zh_CN.UTF-8"},        {"zh", "", "zh_CN.UTF-8"},                {"zh-Hant", "zh_CN.UTF-8", "zh_TW.UTF-8"},
        {"de", "de_AT.UTF-8", "de_AT.UTF-8"},  {"sr-Latn", NULL, "sr_RS.UTF-8@latin"},   {"a", NULL, NULL},
        {NULL, "de_DE", "de_DE.UTF-8"},        {NULL, "de_DE.ISO-8859-1", "de_DE.UTF-8"}, {NULL, "de_DE@euro", "de_DE.UTF-8@euro"},
        {NULL, "ca_ES.UTF-8@valencia", "ca_ES.UTF-8@valencia"}, {NULL, "zh_CN.GB18030", "zh_CN.UTF-8"},
        {NULL, NULL, NULL},                    {NULL, "", NULL},                         {NULL, "C", NULL},
        {NULL, "POSIX", NULL},                 {NULL, "C.UTF-8", NULL},                  {NULL, "0123456789012345678901234567890123456789012345678", NULL},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        char out[64] = "?";
        const bool ok = lnv_locale_posix_name_(cases[i].language, cases[i].user, out, sizeof(out));
        if (ok != (cases[i].want != NULL) || (ok && strcmp(out, cases[i].want) != 0)) {
            lnv_test_failf(__FILE__, __LINE__, "%s, %s: \"%s\"", cases[i].language != NULL ? cases[i].language : "NULL", cases[i].user != NULL ? cases[i].user : "NULL", ok ? out : "nothing");
        }
    }
    {
        char out[17];
        LNV_CHECK(!lnv_locale_posix_name_(NULL, "de_DE@euro", out, 16u));
        LNV_CHECK(lnv_locale_posix_name_(NULL, "de_DE@euro", out, 17u) && strcmp(out, "de_DE.UTF-8@euro") == 0);
        LNV_CHECK(!lnv_locale_posix_name_("de-DE", NULL, out, 11u));
        LNV_CHECK(lnv_locale_posix_name_("de-DE", NULL, out, 12u));
    }
}

static void test_collate_cut(void)
{
    static const char *const letters[] = {"a", "\xC3\xA4", "\xE5\xBC\xA0", "\xF0\x9F\x98\x80"};
    char text[LNV_COLLATE_MAX_BYTES + 16u];
    size_t i, before;
    for (i = 0u; i < LNV_ARRAY_COUNT(letters); ++i) {
        const size_t n = strlen(letters[i]);
        for (before = 0u; before <= 4u; ++before) {      /* the letter ends 4 bytes before the limit, up to where it begins there */
            const size_t begin = LNV_COLLATE_MAX_BYTES - 4u + before;
            const size_t want = begin + n <= LNV_COLLATE_MAX_BYTES ? LNV_COLLATE_MAX_BYTES : begin;
            LnvStr s;
            memset(text, 'x', sizeof(text));
            memcpy(text + begin, letters[i], n);
            s = lnv_collate_cut_(lnv_str_make(text, sizeof(text)));
            LNV_CHECK(s.ptr == text);
            LNV_CHECK_EQ_INT(s.len, want);
        }
    }
    memset(text, 0x80, sizeof(text));                      /* not UTF-8: ends somewhere near */
    LNV_CHECK_EQ_INT(lnv_collate_cut_(lnv_str_make(text, sizeof(text))).len, LNV_COLLATE_MAX_BYTES - 3u);
    LNV_CHECK_EQ_INT(lnv_collate_cut_(lnv_str_make(text, LNV_COLLATE_MAX_BYTES)).len, LNV_COLLATE_MAX_BYTES);
    LNV_CHECK_EQ_INT(lnv_collate_cut_(lnv_str_make(text, 5u)).len, 5);
    LNV_CHECK_EQ_INT(lnv_collate_cut_(lnv_str_make(NULL, 0u)).len, 0);
}

static void test_collate_utf16(void)
{
    static const uint16_t want[] = {'a', 0xE4u, 0x5F20u, 0xD83Du, 0xDE00u, 0u, 0xFFFDu, 'b', 0xFFFDu, 0xDBFFu, 0xDFFFu, 0xFFFFu};
    static const char text[] = "a\xC3\xA4\xE5\xBC\xA0\xF0\x9F\x98\x80\0\xFF" "b\xE5\xBC\xF4\x8F\xBF\xBF\xEF\xBF\xBF";
    uint16_t out[LNV_COLLATE_MAX_BYTES];
    char full[LNV_COLLATE_MAX_BYTES];
    LNV_CHECK_EQ_INT(lnv_collate_utf16_(lnv_str_make(text, sizeof(text) - 1u), out), LNV_ARRAY_COUNT(want));
    LNV_CHECK(memcmp(out, want, sizeof(want)) == 0);
    memset(full, 0xFF, sizeof(full));                      /* the most units that there can be */
    LNV_CHECK_EQ_INT(lnv_collate_utf16_(lnv_str_make(full, sizeof(full)), out), LNV_COLLATE_MAX_BYTES);
    LNV_CHECK_EQ_INT(lnv_collate_utf16_(lnv_str_make("", 0u), out), 0);
}

/* `count` digits, the first not 0, with `zeros` before them. */
static size_t put_number(char *out, size_t zeros, size_t count, uint32_t *seed)
{
    size_t i;
    memset(out, '0', zeros);
    for (i = 0u; i < count; ++i) {
        *seed = *seed * 1103515245u + 12345u;
        out[zeros + i] = (char)((i == 0u ? '1' : '0') + (int)((*seed >> 16) % (i == 0u ? 9u : 10u)));
    }
    return zeros + count;
}

static void test_collate_numbers(void)
{
    static const struct { const char *from, *to; } cases[] = {
        {"", ""},         {"abc", "abc"},       {"2", "12"},          {"10", "210"},             {"0", "10"},          {"000", "10"},
        {"007", "17"},    {"a02b10", "a12b210"}, {"1.05", "11.15"},   {"12345678", "812345678"}, {"123456789", "91123456789"},
        {"1234567890123456", "981234567890123456"}, {"12345678901234567", "99112345678901234567"},
        {"\xE7\xAC\xAC" "2\xE9\x9B\x86", "\xE7\xAC\xAC" "12\xE9\x9B\x86"},
    };
    static const size_t counts[] = {1u, 2u, 7u, 8u, 9u, 15u, 16u, 17u, 24u, 25u, 80u, 500u, 1024u};
    static char a[LNV_COLLATE_MAX_BYTES + 1u], b[LNV_COLLATE_MAX_BYTES + 1u], x[LNV_COLLATE_SPELLED_MAX_], y[LNV_COLLATE_SPELLED_MAX_];
    uint32_t seed = 5u;
    size_t i, k;
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        const size_t n = lnv_collate_spell_numbers_(str_of(cases[i].from), 0u, x);
        if (strcmp(x, cases[i].to) != 0 || n != strlen(x)) lnv_test_failf(__FILE__, __LINE__, "\"%s\" gives \"%s\"", cases[i].from, x);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(counts); ++i) {       /* longer is larger, and of the same length it is as strcmp has it */
        for (k = 0u; k < LNV_ARRAY_COUNT(counts); ++k) {
            const size_t m = put_number(a, i % 3u <= LNV_COLLATE_MAX_BYTES - counts[i] ? i % 3u : 0u, counts[i], &seed);
            const size_t n = put_number(b, k % 2u <= LNV_COLLATE_MAX_BYTES - counts[k] ? k % 2u : 0u, counts[k], &seed);
            const int want = counts[i] != counts[k] ? (counts[i] < counts[k] ? -1 : 1) : sign_of(memcmp(a + m - counts[i], b + n - counts[k], counts[i]));
            (void)lnv_collate_spell_numbers_(lnv_str_make(a, m), 0u, x);
            (void)lnv_collate_spell_numbers_(lnv_str_make(b, n), 0u, y);
            if (sign_of(strcmp(x, y)) != want) lnv_test_failf(__FILE__, __LINE__, "numbers of %u and %u digits", (unsigned)counts[i], (unsigned)counts[k]);
        }
    }
    for (i = 0u; i < LNV_COLLATE_MAX_BYTES; ++i) a[i] = i % 2u == 0u ? '1' : 'a';   /* the longest result */
    LNV_CHECK_EQ_INT(lnv_collate_spell_numbers_(lnv_str_make(a, LNV_COLLATE_MAX_BYTES), 0u, x), LNV_COLLATE_SPELLED_MAX_ - 1u);
    LNV_CHECK_EQ_INT(lnv_collate_spell_numbers_(lnv_str_make("a\0" "2", 3u), 0u, x), 4);
    LNV_CHECK(memcmp(x, "a\x01" "12", 5u) == 0);
    LNV_CHECK_EQ_INT(lnv_collate_spell_numbers_(lnv_str_make("a\0" "02", 4u), LNV_COLLATE_DIGITS_AS_TEXT, x), 4);
    LNV_CHECK(memcmp(x, "a\x01" "02", 5u) == 0);
}

/* ---- The languages -------------------------------------------------------------------------- */

#if !defined(__ANDROID__)
static void check_before(const LnvCollator *c, const char *a, const char *b)
{
    if (lnv_collator_compare(c, str_of(a), str_of(b)) >= 0 || lnv_collator_compare(c, str_of(b), str_of(a)) <= 0) {
        lnv_test_failf(__FILE__, __LINE__, "\"%s\" is not before \"%s\"", a, b);
    }
}

#define LI "\xE6\x9D\x8E"          /* Li, before Zhang in pinyin and behind it as a number */
#define ZHANG "\xE5\xBC\xA0"
#define NUMBER "\xE7\xAC\xAC"      /* "number", in "episode number 2" */
#define EPISODE "\xE9\x9B\x86"

static void test_collate_chinese(void)
{
    static const char *const names[] = {"Zoe", ZHANG "\xE4\xB8\x89", NUMBER "10" EPISODE, "Bob", LI "\xE5\x9B\x9B", NUMBER "2" EPISODE, "alice", NUMBER "09" EPISODE};
    static const char *const tags[] = {"zh-CN", "zh", "zh-Hans-CN"};
    LnvStr items[LNV_ARRAY_COUNT(names)];
    uint32_t order[LNV_ARRAY_COUNT(names)], rank[LNV_ARRAY_COUNT(names)], i, t;
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) items[i] = str_of(names[i]);
    for (t = 0u; t < LNV_ARRAY_COUNT(tags); ++t) {
        LnvCollator *c = open_language(tags[t], 0u);
        if (c == NULL) continue;
        LNV_CHECK(lnv_collator_has_language(c));
        check_before(c, LI, ZHANG);
        check_before(c, NUMBER "2" EPISODE, NUMBER "10" EPISODE);
        check_before(c, "alice", "Bob");
        check_before(c, "Bob", "Zoe");
        LNV_CHECK_OK(lnv_collator_sort(c, items, LNV_ARRAY_COUNT(names), order, rank));
        for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) LNV_CHECK_EQ_INT(rank[order[i]], i);
        LNV_CHECK(rank[4] < rank[1]);                      /* Li, Zhang */
        LNV_CHECK(rank[5] < rank[7] && rank[7] < rank[2]); /* 2, 09, 10 */
        LNV_CHECK(rank[6] < rank[3] && rank[3] < rank[0]); /* alice, Bob, Zoe */
        lnv_collator_destroy(c);
    }
}

static void test_collate_german(void)
{
    LnvCollator *c = open_language("de-DE", 0u);
    if (c == NULL) return;
    check_before(c, "Apfel", "\xC3\x84pfel");
    check_before(c, "\xC3\x84pfel", "Birne");
    check_before(c, "Zebra 9", "Zebra 10");
    check_before(c, "a2", "A10");
    check_before(c, "A2", "a10");
    check_before(c, "Teil 02", "Teil 2");                  /* equal for the language: lnv_str_cmp_natural decides */
    LNV_CHECK_EQ_INT(lnv_collator_compare(c, LNV_STR("Teil"), LNV_STR("Teil")), 0);
    lnv_collator_destroy(c);
}

static void test_collate_digits_as_text(void)
{
    static const char *const tags[] = {"zh-CN", "de-DE"};
    uint32_t t;
    for (t = 0u; t < LNV_ARRAY_COUNT(tags); ++t) {
        LnvStr items[2];
        uint32_t order[2] = {9u, 9u};
        LnvCollator *c = open_language(tags[t], LNV_COLLATE_DIGITS_AS_TEXT);
        if (c == NULL) continue;
        check_before(c, "10", "2");
        check_before(c, "a10", "a2");
        items[0] = LNV_STR("2");
        items[1] = LNV_STR("10");
        LNV_CHECK_OK(lnv_collator_sort(c, items, 2u, order, NULL));
        LNV_CHECK(order[0] == 1u && order[1] == 0u);
        lnv_collator_destroy(c);
    }
}

/* What the user has set; whatever it is, it must work. */
static void test_collate_of_the_user(void)
{
    LnvCollator *c = NULL;
    LNV_CHECK_OK(lnv_collator_create(NULL, &c));
    LNV_REQUIRE(c != NULL);
    check_before(c, "a2", "a10");
    check_before(c, "alice", "Bob");
    lnv_collator_destroy(c);
}

#if defined(LNV_PLATFORM_LINUX)
static void check_natural(const LnvCollatorDesc *d)
{
    static const char *const names[] = {ZHANG, LI, "b10", "B2", "a", "\xC3\x84", "Z", "b2"};
    LnvCollator *c = NULL;
    LnvStr items[LNV_ARRAY_COUNT(names)];
    uint32_t order[LNV_ARRAY_COUNT(names)], i;
    LNV_CHECK_OK(lnv_collator_create(d, &c));
    LNV_REQUIRE(c != NULL);
    LNV_CHECK(!lnv_collator_has_language(c));
    for (i = 0u; i < LNV_ARRAY_COUNT(names); ++i) items[i] = str_of(names[i]);
    LNV_CHECK_OK(lnv_collator_sort(c, items, LNV_ARRAY_COUNT(names), order, NULL));
    for (i = 1u; i < LNV_ARRAY_COUNT(names); ++i) {
        LNV_CHECK(lnv_str_cmp_natural(items[order[i - 1u]], items[order[i]]) < 0);
        LNV_CHECK_EQ_INT(sign_of(lnv_collator_compare(c, items[i - 1u], items[i])), sign_of(lnv_str_cmp_natural(items[i - 1u], items[i])));
    }
    lnv_collator_destroy(c);
}

/* A program that runs on a system without the language, or in the locale "C". */
static void test_collate_without_language(void)
{
    static const char *const variables[] = {"LC_ALL", "LC_COLLATE", "LANG"};
    char *old[LNV_ARRAY_COUNT(variables)];
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvCollator *c = NULL;
    size_t i;
    d.language = "xx-YY";
    check_natural(&d);
    d.flags = LNV_COLLATE_DIGITS_AS_TEXT;                  /* also without a language */
    LNV_CHECK_OK(lnv_collator_create(&d, &c));
    LNV_CHECK(!lnv_collator_has_language(c));
    check_before(c, "a10", "A2");
    check_before(c, "A10", "a2");
    check_before(c, "a", "B");
    check_before(c, "[", "a");                             /* the letters are compared as small ones */
    check_before(c, "Z", "{");
    check_before(c, "@", "A");
    lnv_collator_destroy(c);

    d = lnv_collator_desc_default();
    for (i = 0u; i < LNV_ARRAY_COUNT(variables); ++i) {
        const char *v = getenv(variables[i]);
        old[i] = NULL;
        if (v != NULL) {
            old[i] = (char *)malloc(strlen(v) + 1u);
            if (old[i] != NULL) memcpy(old[i], v, strlen(v) + 1u);
        }
        (void)unsetenv(variables[i]);
    }
    check_natural(&d);                                     /* nothing is set */
    (void)setenv("LANG", "C.UTF-8", 1);
    check_natural(&d);
    c = open_language("de-DE", 0u);
    if (c != NULL) {                                       /* the first that is set counts: LC_ALL, LC_COLLATE, LANG */
        lnv_collator_destroy(c);
        (void)setenv("LANG", "de_DE", 1);                  /* which is Latin-1; the one with UTF-8 is taken */
        LNV_CHECK_OK(lnv_collator_create(&d, &c));
        LNV_CHECK(lnv_collator_has_language(c));
        lnv_collator_destroy(c);
        (void)setenv("LC_COLLATE", "C", 1);
        check_natural(&d);
        (void)setenv("LC_ALL", "de_DE.UTF-8", 1);
        LNV_CHECK_OK(lnv_collator_create(&d, &c));
        LNV_CHECK(lnv_collator_has_language(c));
        lnv_collator_destroy(c);
        (void)setenv("LC_ALL", "", 1);                     /* as good as not set */
        check_natural(&d);
        (void)setenv("LC_COLLATE", "", 1);
        LNV_CHECK_OK(lnv_collator_create(&d, &c));
        LNV_CHECK(lnv_collator_has_language(c));
        lnv_collator_destroy(c);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(variables); ++i) {
        if (old[i] != NULL) (void)setenv(variables[i], old[i], 1);
        else (void)unsetenv(variables[i]);
        free(old[i]);
    }
}
#endif

/* ---- Any strings ---------------------------------------------------------------------------- */

static uint32_t g_seed;

static uint32_t any(uint32_t below)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed % below;
}

/* Characters that the systems treat in odd ways: ignored ones, accents that stand alone, digits that are none, no characters. */
static uint32_t any_character(void)
{
    static const uint32_t odd[] = {
        0x2Du, 0x27u, 0xADu, 0x200Bu, 0x200Du, 0xFEFFu, 0xFFFDu, 0xFFFFu, 0xE000u, 0x10FFFFu, 0xFDD0u, 0u, 1u, 0x7Fu, 0x85u, 0x20u, 0xA0u, 0x3000u, 0x1F600u, 0x20000u, 0x1100u,
        0x1161u, 0xAC00u, 0x30FCu, 0x3042u, 0x30A2u, 0xFF76u, 0xFF9Eu, 0xE40u, 0xE01u, 0xF40u, 0x1D400u, 0xFF11u, 0x661u, 0xB2u, 0x2460u, 0x4E00u, 0x5341u, 0xFDFAu, 0x1F3FBu,
    };
    switch (any(11u)) {
    case 0u: case 1u: return '0' + any(10u);
    case 2u: return 'A' + any(4u);
    case 3u: return 'a' + any(4u);
    case 4u: return 0xC0u + any(0x40u);
    case 5u: return 0x300u + any(0x30u);
    case 6u: return 0x4E00u + any(0x5000u);
    case 7u: return 0x21u + any(0x1Fu);
    case 8u: return any(0x3000u);
    default: return odd[any((uint32_t)LNV_ARRAY_COUNT(odd))];
    }
}

/* Strings that are short enough to be alike often; some not UTF-8, some with a long number, some longer than the language looks. */
static size_t any_string(char *out, size_t cap)
{
    size_t n = 0u, letters = any(8u);
    const uint32_t kind = any(12u);
    if (kind == 0u) {                                      /* a common begin up to the limit or almost */
        n = LNV_COLLATE_MAX_BYTES - 4u + any(8u);
        memset(out, 'x', n);
    } else if (kind == 1u) {
        n = 1u + any(700u);
        memset(out, any(2u) == 0u ? '0' : '7', n);
    }
    for (; letters > 0u && n + 4u <= cap; --letters) {
        if (kind == 2u && any(3u) == 0u) out[n++] = (char)(0x80u + any(0x80u));
        else n += lnv_utf8_encode(any_character(), out + n);
    }
    return n;
}

enum { ANY_COUNT = 260, ANY_BYTES = 1200 };

typedef struct AnyList {
    char *bytes;
    LnvStr items[ANY_COUNT];
} AnyList;

static bool any_list_open(AnyList *l, uint32_t seed)
{
    uint32_t i;
    l->bytes = (char *)malloc((size_t)ANY_COUNT * ANY_BYTES);
    if (l->bytes == NULL) return false;
    g_seed = seed;
    for (i = 0u; i < ANY_COUNT; ++i) {
        char *const at = l->bytes + (size_t)i * ANY_BYTES;
        l->items[i] = lnv_str_make(at, any_string(at, ANY_BYTES));
        if (i > 0u && any(10u) == 0u) l->items[i] = l->items[any(i)];   /* the same again */
    }
    return true;
}

/* compare agrees with sort about every pair. So it is an order: it does not contradict itself. */
static void check_order(const LnvCollator *c, const AnyList *l, const char *what)
{
    static uint32_t order[ANY_COUNT], rank[ANY_COUNT];
    uint32_t i, k, bad = 0u;
    LNV_CHECK_OK(lnv_collator_sort(c, l->items, ANY_COUNT, order, rank));
    for (i = 0u; i < ANY_COUNT; ++i) {
        LNV_REQUIRE(order[i] < ANY_COUNT);
        for (k = 0u; k <= i; ++k) {
            const LnvStr a = l->items[order[k]], b = l->items[order[i]];
            const int want = lnv_str_eq(a, b) ? 0 : -1, there = sign_of(lnv_collator_compare(c, a, b)), back = sign_of(lnv_collator_compare(c, b, a));
            if (there != want || back != -want || (rank[order[k]] < rank[order[i]]) != (want != 0) || rank[order[i]] > i) ++bad;
            if (want == 0 && order[k] > order[i]) ++bad;   /* the first of two equal ones stays first */
        }
    }
    if (bad > 0u) lnv_test_failf(__FILE__, __LINE__, "%s: %u pairs are in disorder", what, (unsigned)bad);
}

static void test_collate_any_strings(void)
{
    static const char *const tags[] = {"zh-CN", "de-DE", "ja-JP", "th-TH", "xx-YY"};
    AnyList l;
    uint32_t t, seed;
    for (seed = 1u; seed <= 2u; ++seed) {
        LNV_REQUIRE(any_list_open(&l, seed * 2654435761u));
        for (t = 0u; t < 2u * LNV_ARRAY_COUNT(tags); ++t) {
            LnvCollatorDesc d = lnv_collator_desc_default();
            LnvCollator *c = NULL;
            d.language = tags[t / 2u];
            d.flags = t % 2u != 0u ? LNV_COLLATE_DIGITS_AS_TEXT : 0u;
            LNV_CHECK_OK(lnv_collator_create(&d, &c));
            if (c != NULL) check_order(c, &l, d.language);
            lnv_collator_destroy(c);
        }
        free(l.bytes);
    }
}

/* Beyond the limit only lnv_str_cmp_natural decides, also about what the language would order in another way. */
static void test_collate_long(void)
{
    static char a[LNV_COLLATE_MAX_BYTES + 8u], b[LNV_COLLATE_MAX_BYTES + 8u];
    LnvCollator *c = open_language("zh-CN", 0u);
    if (c == NULL) return;
    memset(a, 'x', LNV_COLLATE_MAX_BYTES);
    memset(b, 'x', LNV_COLLATE_MAX_BYTES);
    memcpy(a + LNV_COLLATE_MAX_BYTES - 3u, LI, 4u);
    memcpy(b + LNV_COLLATE_MAX_BYTES - 3u, ZHANG, 4u);
    check_before(c, a, b);
    memcpy(a + LNV_COLLATE_MAX_BYTES - 3u, "xx" LI, 6u);   /* begins before the limit and ends behind it */
    memcpy(b + LNV_COLLATE_MAX_BYTES - 3u, "xx" ZHANG, 6u);
    check_before(c, b, a);
    memcpy(a + LNV_COLLATE_MAX_BYTES - 3u, "xxx10", 6u);
    memcpy(b + LNV_COLLATE_MAX_BYTES - 3u, "xxx9", 5u);
    check_before(c, b, a);
    lnv_collator_destroy(c);
}

/* ---- Arguments, memory, threads ------------------------------------------------------------- */

static void test_collate_arguments(void)
{
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvCollator *c = (LnvCollator *)&d;
    LnvStr items[3];
    uint32_t order[3] = {7u, 7u, 7u}, rank[3] = {7u, 7u, 7u};
    LNV_CHECK_EQ_INT(d.size, sizeof(d));
    LNV_CHECK(d.flags == 0u && d.language == NULL && d.allocator == NULL && d.platform == NULL);
    LNV_CHECK_EQ_INT(lnv_collator_create(&d, NULL), LNV_ERR_INVALID_ARGUMENT);
    d.size = (uint32_t)(sizeof(d) - sizeof(void *));
    LNV_CHECK_EQ_INT(lnv_collator_create(&d, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(c == NULL);
    d.size = (uint32_t)sizeof(d);
    d.flags = 2u;
    LNV_CHECK_EQ_INT(lnv_collator_create(&d, &c), LNV_ERR_INVALID_ARGUMENT);
    d.flags = 0u;
    LNV_CHECK_OK(lnv_collator_create(&d, &c));
    LNV_REQUIRE(c != NULL);
    items[0] = LNV_STR("b");
    items[1] = lnv_str_make(NULL, 0u);
    items[2] = LNV_STR("a");
    LNV_CHECK_EQ_INT(lnv_collator_sort(NULL, items, 3u, order, rank), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_collator_sort(c, NULL, 3u, order, rank), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_collator_sort(c, items, 3u, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    items[1].len = 1u;
    LNV_CHECK_EQ_INT(lnv_collator_sort(c, items, 3u, order, rank), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_collator_sort(c, NULL, 0u, order, rank));
    LNV_CHECK(order[0] == 7u && order[2] == 7u && rank[0] == 7u && rank[2] == 7u);
    items[1].len = 0u;
    LNV_CHECK_OK(lnv_collator_sort(c, items, 3u, order, NULL));
    LNV_CHECK(order[0] == 1u && order[1] == 2u && order[2] == 0u);
    LNV_CHECK_OK(lnv_collator_sort(c, items, 3u, NULL, rank));
    LNV_CHECK(rank[0] == 2u && rank[1] == 0u && rank[2] == 1u);
    items[1] = LNV_STR("b");                               /* the same place, and the one behind them counts on */
    items[0] = LNV_STR("c");
    items[2] = LNV_STR("b");
    LNV_CHECK_OK(lnv_collator_sort(c, items, 3u, order, rank));
    LNV_CHECK(rank[1] == 0u && rank[2] == 0u && rank[0] == 2u && order[0] == 1u && order[1] == 2u && order[2] == 0u);
    LNV_CHECK_OK(lnv_collator_sort(c, items, 1u, order, rank));
    LNV_CHECK(order[0] == 0u && rank[0] == 0u);
    LNV_CHECK(lnv_collator_compare(c, lnv_str_make(NULL, 0u), LNV_STR("a")) < 0);
    LNV_CHECK_EQ_INT(lnv_collator_compare(c, lnv_str_make(NULL, 0u), LNV_STR("")), 0);
    LNV_CHECK(lnv_collator_compare(NULL, LNV_STR("a10"), LNV_STR("a9")) > 0);
    LNV_CHECK(!lnv_collator_has_language(NULL));
    lnv_collator_destroy(c);
    lnv_collator_destroy(NULL);
}

/* Every allocation fails once. The strings are long, so that their keys do not fit into the first guess. */
static void test_collate_no_memory(void)
{
    enum { COUNT = 12 };
    static char bytes[COUNT][600];
    LnvTrackingAllocator t;
    LnvAllocStats st;
    LnvStr items[COUNT];
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvCollator *c = NULL;
    uint32_t i;
    int fail;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, lnv_default_allocator()));
    d.language = "zh-CN";
    d.allocator = &t.iface;
    lnv_tracking_allocator_fail_after(&t, 0);
    LNV_CHECK_EQ_INT(lnv_collator_create(&d, &c), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(c == NULL);
    lnv_tracking_allocator_fail_after(&t, -1);
    LNV_CHECK_OK(lnv_collator_create(&d, &c));
    LNV_REQUIRE(c != NULL);
    for (i = 0u; i < COUNT; ++i) {
        size_t k;
        for (k = 0u; k + 3u <= sizeof(bytes[i]); k += 3u) memcpy(bytes[i] + k, i % 2u != 0u ? LI : ZHANG, 3u);
        items[i] = lnv_str_make(bytes[i], k - 3u * i);
    }
    for (fail = 0; fail < 40 && r != LNV_OK; ++fail) {
        uint32_t order[COUNT], rank[COUNT];
        memset(order, 0xEE, sizeof(order));
        memset(rank, 0xEE, sizeof(rank));
        lnv_tracking_allocator_fail_after(&t, fail);
        r = lnv_collator_sort(c, items, COUNT, order, rank);
        lnv_tracking_allocator_fail_after(&t, -1);
        if (r == LNV_OK) {
            LNV_CHECK(fail >= 1);
            LNV_CHECK(rank[COUNT - 1] == (lnv_collator_has_language(c) ? 0u : COUNT / 2u) && order[rank[3]] == 3u);
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            for (i = 0u; i < COUNT; ++i) LNV_CHECK(order[i] == 0xEEEEEEEEu && rank[i] == 0xEEEEEEEEu);
        }
        lnv_tracking_allocator_stats(&t, &st);
        LNV_CHECK_EQ_U64(st.live_count, 1u);               /* the collator */
    }
    LNV_CHECK_OK(r);
#if !defined(LNV_PLATFORM_APPLE)
    if (lnv_collator_has_language(c)) {
        LNV_CHECK(fail >= 5);                              /* the keys had to grow */
        LNV_CHECK(lnv_collator_compare(c, items[1], items[0]) < 0);
        for (fail = 0; fail < 2; ++fail) {
            lnv_tracking_allocator_fail_after(&t, fail);
            LNV_CHECK(lnv_collator_compare(c, items[1], items[0]) > 0);   /* as lnv_str_cmp_natural has it */
        }
        lnv_tracking_allocator_fail_after(&t, 0);
        LNV_CHECK(lnv_collator_compare(c, LNV_STR(LI), LNV_STR(ZHANG)) < 0);   /* short ones do not need any */
        lnv_tracking_allocator_fail_after(&t, -1);
    }
#endif
    lnv_collator_destroy(c);
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&t);
}

typedef struct ThreadWork {
    const LnvCollator *c;
    const AnyList *list;
    const uint32_t *order;
    uint32_t bad;
} ThreadWork;

static void thread_run(void *user)
{
    ThreadWork *w = (ThreadWork *)user;
    uint32_t order[ANY_COUNT], i, round;
    for (round = 0u; round < 4u; ++round) {
        if (lnv_collator_sort(w->c, w->list->items, ANY_COUNT, order, NULL) != LNV_OK || memcmp(order, w->order, sizeof(order)) != 0) ++w->bad;
        for (i = 1u; i < ANY_COUNT; ++i) {
            if (lnv_collator_compare(w->c, w->list->items[order[i - 1u]], w->list->items[order[i]]) > 0) ++w->bad;
        }
    }
}

static void test_collate_threads(void)
{
    enum { THREADS = 4 };
    static uint32_t order[ANY_COUNT];
    AnyList l;
    LnvThread *threads[THREADS];
    ThreadWork work[THREADS];
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvCollator *c = NULL;
    uint32_t i;
    d.language = "zh-CN";                                  /* without the data there is less to go wrong, but also something */
    LNV_CHECK_OK(lnv_collator_create(&d, &c));
    LNV_REQUIRE(c != NULL && any_list_open(&l, 99u));
    LNV_CHECK_OK(lnv_collator_sort(c, l.items, ANY_COUNT, order, NULL));
    for (i = 0u; i < THREADS; ++i) {
        work[i].c = c;
        work[i].list = &l;
        work[i].order = order;
        work[i].bad = 0u;
        threads[i] = NULL;
        LNV_CHECK_OK(lnv_thread_create(NULL, thread_run, &work[i], "collate", &threads[i]));
    }
    for (i = 0u; i < THREADS; ++i) {
        if (threads[i] != NULL) lnv_thread_join(threads[i]);
        LNV_CHECK_EQ_INT(work[i].bad, 0);
    }
    lnv_collator_destroy(c);
    free(l.bytes);
}

/* A list of a real size, with many keys that begin alike. */
static void test_collate_many(void)
{
    enum { COUNT = 20011 };
    char (*text)[24] = (char (*)[24])malloc((size_t)COUNT * 24u);
    LnvStr *items = (LnvStr *)malloc(COUNT * sizeof(LnvStr));
    uint32_t *order = (uint32_t *)malloc(COUNT * sizeof(uint32_t)), i;
    LnvCollator *c = NULL;
    LNV_CHECK_OK(lnv_collator_create(NULL, &c));
    if (c != NULL && text != NULL && items != NULL && order != NULL) {
        for (i = 0u; i < COUNT; ++i) {
            const int n = snprintf(text[i], sizeof(text[i]), "Titel %u", (unsigned)(i * 7919u % COUNT));
            items[i] = lnv_str_make(text[i], n > 0 ? (size_t)n : 0u);
        }
        LNV_CHECK_OK(lnv_collator_sort(c, items, COUNT, order, NULL));
        for (i = 0u; i < COUNT && order[i] * 7919ull % COUNT == i; ++i) {}
        LNV_CHECK_EQ_INT(i, COUNT);
    } else {
        lnv_test_fail(__FILE__, __LINE__, "no memory");
    }
    lnv_collator_destroy(c);
    free(order);
    free(items);
    free(text);
}

#if !defined(LNV_PLATFORM_WINDOWS) && !defined(LNV_PLATFORM_APPLE) && !defined(__ANDROID__)
static uint32_t g_test_strxfrm_calls = 0u;
static bool g_test_strxfrm_fail_second = false;

static size_t test_strxfrm_fail_(char *dst, const char *src, size_t n, void *locale)
{
    LNV_UNUSED(dst);
    LNV_UNUSED(src);
    LNV_UNUSED(n);
    LNV_UNUSED(locale);
    g_test_strxfrm_calls++;
    if (g_test_strxfrm_fail_second && g_test_strxfrm_calls == 1u) return 1024u;
    return (size_t)-1;
}

/* KI-1308: POSIX strxfrm_l returning (size_t)-1 must return LNV_ERR_IO in sort and fall back cleanly in compare. */
static void test_collate_strxfrm_error(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvCollator *c = NULL;
    LnvStr items[2];
    uint32_t order[2] = {99u, 98u}, rank[2] = {77u, 76u};
    void *saved_loc;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    d.allocator = &tr.iface;
    LNV_REQUIRE(lnv_collator_create(&d, &c) == LNV_OK);
    LNV_REQUIRE(c != NULL);
    saved_loc = c->locale;
    if (saved_loc == NULL) c->locale = (void *)(uintptr_t)1u;

    items[0] = LNV_STR("a10");
    items[1] = LNV_STR("a2");

    /* 1. Immediate (size_t)-1 error: sort returns LNV_ERR_IO without touching outputs; compare falls back to natural. */
    g_test_strxfrm_calls = 0u;
    g_test_strxfrm_fail_second = false;
    lnv_collate_set_strxfrm_for_test_(test_strxfrm_fail_);
    LNV_CHECK_EQ_INT(lnv_collator_sort(c, items, 2u, order, rank), LNV_ERR_IO);
    LNV_CHECK(order[0] == 99u && order[1] == 98u && rank[0] == 77u && rank[1] == 76u);
    LNV_CHECK(lnv_collator_compare(c, items[0], items[1]) > 0);
    LNV_CHECK(lnv_collator_compare(c, items[1], items[0]) < 0);

    /* 2. Error on the retry after buffer growth: still returns LNV_ERR_IO with outputs untouched. */
    g_test_strxfrm_calls = 0u;
    g_test_strxfrm_fail_second = true;
    LNV_CHECK_EQ_INT(lnv_collator_sort(c, items, 2u, order, rank), LNV_ERR_IO);
    LNV_CHECK(order[0] == 99u && order[1] == 98u && rank[0] == 77u && rank[1] == 76u);

    lnv_collate_set_strxfrm_for_test_(NULL);
    c->locale = saved_loc;
    lnv_collator_destroy(c);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_INT(st.live_count, 0);
    lnv_tracking_allocator_destroy(&tr);
}
#endif
#else
static void test_collate_without_java(void)
{
    LnvCollatorDesc d = lnv_collator_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvCollator *c = NULL;
    LNV_CHECK_EQ_INT(lnv_collator_create(&d, &c), LNV_ERR_PRECONDITION);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_CHECK_OK(lnv_platform_create(ctx, &pd, &d.platform));
    LNV_CHECK_EQ_INT(lnv_collator_create(&d, &c), LNV_ERR_PRECONDITION);
    LNV_CHECK(c == NULL);
    lnv_platform_destroy(d.platform);
    lnv_context_destroy(ctx);
}
#endif

LNV_TEST_SUITE(platform_collate) = {
    {"platform.collate.tags", test_collate_tags},
    {"platform.collate.posix_names", test_collate_posix_names},
    {"platform.collate.cut", test_collate_cut},
    {"platform.collate.utf16", test_collate_utf16},
    {"platform.collate.numbers", test_collate_numbers},
#if defined(__ANDROID__)
    {"platform.collate.without_java", test_collate_without_java},
#else
    {"platform.collate.chinese", test_collate_chinese},
    {"platform.collate.german", test_collate_german},
    {"platform.collate.digits_as_text", test_collate_digits_as_text},
    {"platform.collate.of_the_user", test_collate_of_the_user},
#if defined(LNV_PLATFORM_LINUX)
    {"platform.collate.without_language", test_collate_without_language},
#endif
#if !defined(LNV_PLATFORM_WINDOWS) && !defined(LNV_PLATFORM_APPLE) && !defined(__ANDROID__)
    {"platform.collate.strxfrm_error", test_collate_strxfrm_error},
#endif
    {"platform.collate.any_strings", test_collate_any_strings},
    {"platform.collate.long", test_collate_long},
    {"platform.collate.arguments", test_collate_arguments},
    {"platform.collate.no_memory", test_collate_no_memory},
    {"platform.collate.threads", test_collate_threads},
    {"platform.collate.many", test_collate_many},
#endif
};
LNV_TEST_SUITE_COUNT(platform_collate);
