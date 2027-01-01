/*
 * Lunivect Text tests - lists of font families, fonts of symbols, and collections whose system fonts go with them
 * (RFC-0041 section 9.1 and 9.2, KI-2113).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* mkdtemp, setenv */
#endif
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/text.h"
#if !defined(__ANDROID__)
#  define LNV_TEXT_ANDROID_HELPERS_TEST 1
#endif
#include "text_internal.h"
#include "test_color_fonts.h"
#include "test_named_font.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ANDROID__)
#  include <unistd.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_FONTCONFIG)
#  include "test_font_folder.h"
#endif

#define FL_EN 0x0409u
#define FL_ZH_CN 0x0804u
#define FL_ZH_TW 0x0404u
#define FL_JA 0x0411u

#define FL_ZH_HEI "\xE5\x88\x97\xE8\xA1\xA8\xE9\xBB\x91\xE4\xBD\x93"  /* 列表黑体 */
#define FL_TW_HEI "\xE5\x88\x97\xE8\xA1\xA8\xE9\xBB\x91\xE9\xAB\x94"  /* 列表黑體 */
#define FL_JA_NAME "\xE3\x83\xAA\xE3\x82\xB9\xE3\x83\x88"             /* リスト */

typedef struct FlEngine {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvTextEngine *engine;
} FlEngine;

static void fl_open(FlEngine *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &f->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(f->ctx, NULL, &f->engine) == LNV_OK);
}

static uint64_t fl_live(FlEngine *f)
{
    LnvAllocStats st;
    lnv_tracking_allocator_stats(&f->tracker, &st);
    return st.live_bytes + lnv_text_mapped_bytes_();   /* includes mapped system fonts */
}

static void fl_close(FlEngine *f)
{
    lnv_text_engine_destroy(f->engine);
    lnv_context_destroy(f->ctx);
    LNV_CHECK_EQ_U64(fl_live(f), (uint64_t)0);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static uint8_t *fl_font(const LnvTestFontName *names, uint16_t count, uint32_t flags, size_t *out_size)
{
    size_t base_size = 0u;
    uint8_t *base = lnv_build_synth_multiscript_ttf("Base", &base_size);
    uint8_t *font = lnv_test_font_renamed(base, names, count, flags, out_size);
    free(base);
    return font;
}

static LnvFontFamilyInfo fl_get(const LnvFontFamilyList *list, uint32_t index)
{
    LnvFontFamilyInfo info;
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(info);
    info.name = "";
    info.local_name = "";
    LNV_CHECK_OK(lnv_font_family_list_get(list, index, &info));
    return info;
}

static void fl_expect(const LnvFontFamilyList *list, uint32_t index, const char *name, const char *local, uint32_t flags)
{
    LnvFontFamilyInfo info = fl_get(list, index);
    if (strcmp(info.name, name) != 0 || strcmp(info.local_name, local) != 0 || info.flags != flags) {
        lnv_test_failf(__FILE__, __LINE__, "family %u is '%s' ('%s', flags %u), expected '%s' ('%s', flags %u)",
                       (unsigned)index, info.name, info.local_name, (unsigned)info.flags, name, local, (unsigned)flags);
    }
}

/* ---- The fonts of the application -------------------------------------------------------------- */

static void test_font_list_app_fonts(void)
{
    static const LnvTestFontName hei[] = {{1u, FL_ZH_TW, FL_TW_HEI}, {1u, FL_EN, "Listed Hei"}, {1u, FL_JA, FL_JA_NAME},
                                          {1u, FL_ZH_CN, FL_ZH_HEI}};
    static const LnvTestFontName apple[] = {{1u, FL_EN, "apple"}};
    static const LnvTestFontName black[] = {{1u, FL_EN, "Zed Black"}, {16u, FL_EN, "Zed"}, {1u, FL_ZH_CN, FL_ZH_HEI " Black"},
                                            {16u, FL_ZH_CN, "Z" FL_ZH_HEI}};
    static const LnvTestFontName zed[] = {{1u, FL_EN, "ZED"}};
    static const LnvTestFontName unnamed[] = {{2u, FL_EN, "Regular"}};
    FlEngine f;
    LnvFontSource src[6];
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    LnvFontFamilyList *list = NULL;
    LnvFontFamilyInfo info;
    uint8_t *data[6];
    size_t i;

    memset(src, 0, sizeof(src));
    data[0] = fl_font(zed, 1u, 0u, &src[0].data_size); /* the same family as `black`, which has its local name */
    data[1] = fl_font(black, 4u, 0u, &src[1].data_size);
    data[2] = fl_font(hei, 4u, 0u, &src[2].data_size);
    data[3] = fl_font(apple, 1u, 0u, &src[3].data_size);
    data[4] = fl_font(unnamed, 1u, 0u, &src[4].data_size);
    data[5] = fl_font(apple, 1u, 0u, &src[5].data_size);
    for (i = 0u; i < 6u; ++i) src[i].data = data[i];

    fl_open(&f);
    cd.sources = src;
    cd.source_count = 6u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);

    /* Sorted by the name to show, without regard to case; every family once; a font without a name is left out. */
    LNV_REQUIRE(lnv_font_family_list_create(col, "en-GB", &list) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 3u);
    fl_expect(list, 0u, "apple", "apple", LNV_FONT_FAMILY_APP);
    fl_expect(list, 1u, "Listed Hei", "Listed Hei", LNV_FONT_FAMILY_APP);
    fl_expect(list, 2u, "ZED", "ZED", LNV_FONT_FAMILY_APP);
    lnv_font_family_list_destroy(list);

    /* The names in a language, and which of them is meant. */
    LNV_REQUIRE(lnv_font_family_list_create(col, "zh-Hans", &list) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 3u);
    fl_expect(list, 0u, "apple", "apple", LNV_FONT_FAMILY_APP);
    fl_expect(list, 1u, "ZED", "Z" FL_ZH_HEI, LNV_FONT_FAMILY_APP); /* the name does not change; 16 before 1 */
    fl_expect(list, 2u, "Listed Hei", FL_ZH_HEI, LNV_FONT_FAMILY_APP);
    lnv_font_family_list_destroy(list);
    LNV_REQUIRE(lnv_font_family_list_create(col, "zh-HK", &list) == LNV_OK); /* the other script of Chinese */
    fl_expect(list, 1u, "ZED", "ZED", LNV_FONT_FAMILY_APP);
    fl_expect(list, 2u, "Listed Hei", FL_TW_HEI, LNV_FONT_FAMILY_APP);
    lnv_font_family_list_destroy(list);
    LNV_REQUIRE(lnv_font_family_list_create(col, "ja_JP", &list) == LNV_OK);
    fl_expect(list, 2u, "Listed Hei", FL_JA_NAME, LNV_FONT_FAMILY_APP);
    lnv_font_family_list_destroy(list);
    LNV_REQUIRE(lnv_font_family_list_create(col, "fr", &list) == LNV_OK);
    fl_expect(list, 1u, "Listed Hei", "Listed Hei", LNV_FONT_FAMILY_APP);

    /* A list does not need the collection. What it refuses changes nothing. */
    lnv_font_collection_release(col);
    fl_expect(list, 0u, "apple", "apple", LNV_FONT_FAMILY_APP);
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(info);
    LNV_CHECK_EQ_INT(lnv_font_family_list_get(list, 3u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_font_family_list_get(NULL, 0u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_font_family_list_get(list, 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(info.name == NULL && info.local_name == NULL);
    info.size = (uint32_t)sizeof(info) - 1u;
    LNV_CHECK_EQ_INT(lnv_font_family_list_get(list, 0u, &info), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(info.name == NULL);
    lnv_font_family_list_destroy(list);
    lnv_font_family_list_destroy(NULL);
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(NULL), 0u);
    list = (LnvFontFamilyList *)(uintptr_t)1u;
    LNV_CHECK_EQ_INT(lnv_font_family_list_create(NULL, "en", &list), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(list == NULL);

    fl_close(&f);
    for (i = 0u; i < 6u; ++i) free(data[i]);
}

/* `font` with its table of names, or with `names` in its place, at the end of the file, where nothing is behind it. The caller
 * frees both. */
static uint8_t *fl_names_last(const uint8_t *font, size_t size, const uint8_t *names, size_t len, size_t *out_size)
{
    const uint32_t tables = ((uint32_t)font[4] << 8) | font[5];
    uint8_t *made = (uint8_t *)malloc(size + len);
    uint32_t i;
    *out_size = size + len;
    if (made == NULL) return NULL;
    memcpy(made, font, size);
    memcpy(made + size, names, len);
    for (i = 0u; i < tables; ++i) {
        uint8_t *rec = made + 12u + 16u * i;
        if (memcmp(rec, "name", 4u) != 0) continue;
        lnv_namedfont_put32_(rec + 8u, (uint32_t)size);
        lnv_namedfont_put32_(rec + 12u, (uint32_t)len);
    }
    return made;
}

/* A font file says that there is a name, or a record of one, behind the end of its table of names. */
static void test_font_list_names_outside(void)
{
    /* Two records, "Edge" in English and "OK" in Chinese; then the last character is not in the table. */
    static const uint8_t two[] = {0, 0, 0, 2, 0, 30, 0, 3, 0, 1, 4, 9, 0, 1, 0, 8, 0, 0, 0, 3, 0, 1, 8, 4, 0, 1, 0, 4, 0, 8,
                                  0, 'E', 0, 'd', 0, 'g', 0, 'e', 0, 'O', 0, 'K'};
    /* One record, and it says that there are 65535. */
    static const uint8_t many[] = {0, 0, 0xFF, 0xFF, 0, 18, 0, 3, 0, 1, 8, 4, 0, 1, 0, 8, 0, 0, 0, 'E', 0, 'd', 0, 'g', 0, 'e'};
    static const struct { const uint8_t *names; size_t len; uint32_t count; const char *local; } cases[] = {
        {two, sizeof(two), 1u, "OK"}, {two, sizeof(two) - 1u, 1u, "Edge"}, {two, sizeof(two) - 4u, 1u, "Edge"}, {many, sizeof(many), 0u, ""},
    };
    static const LnvTestFontName plain[] = {{1u, FL_EN, "Plain"}};
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        FlEngine f;
        LnvFontSource src;
        LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
        LnvFontCollection *col = NULL;
        LnvFontFamilyList *list = NULL;
        size_t size = 0u;
        uint8_t *font = fl_font(plain, 1u, 0u, &size), *data;
        memset(&src, 0, sizeof(src));
        data = fl_names_last(font, size, cases[i].names, cases[i].len, &src.data_size);
        LNV_REQUIRE(data != NULL);
        src.data = data;
        fl_open(&f);
        cd.sources = &src;
        cd.source_count = 1u;
        cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
        LNV_REQUIRE(lnv_font_family_list_create(col, "zh-CN", &list) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), cases[i].count);
        if (cases[i].count > 0u) fl_expect(list, 0u, "Edge", cases[i].local, LNV_FONT_FAMILY_APP);
        lnv_font_family_list_destroy(list);
        lnv_font_collection_release(col);
        fl_close(&f);
        free(data);
        free(font);
    }
}

/* A name of the longest length that is kept, and one more. */
static void test_font_list_long_names(void)
{
    char longest[128], longer[129];
    LnvTestFontName a[2], b[2];
    FlEngine f;
    LnvFontSource src[2];
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    LnvFontFamilyList *list = NULL;
    uint8_t *data[2];

    memset(longest, 'a', sizeof(longest));
    longest[127] = '\0';
    memset(longer, 'b', sizeof(longer));
    longer[128] = '\0';
    a[0].name_id = b[0].name_id = a[1].name_id = b[1].name_id = 1u;
    a[0].language = b[0].language = FL_EN;
    a[1].language = b[1].language = FL_ZH_CN;
    a[0].text = "A";
    a[1].text = longest;
    b[0].text = "B";
    b[1].text = longer;
    memset(src, 0, sizeof(src));
    data[0] = fl_font(a, 2u, 0u, &src[0].data_size);
    data[1] = fl_font(b, 2u, 0u, &src[1].data_size);
    src[0].data = data[0];
    src[1].data = data[1];
    fl_open(&f);
    cd.sources = src;
    cd.source_count = 2u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
    LNV_REQUIRE(lnv_font_family_list_create(col, "zh-CN", &list) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 2u);
    fl_expect(list, 0u, "A", longest, LNV_FONT_FAMILY_APP);
    fl_expect(list, 1u, "B", "B", LNV_FONT_FAMILY_APP);
    lnv_font_family_list_destroy(list);

    /* From a backend a longer one can also be the name itself, which could not be matched then. */
    LNV_REQUIRE(lnv_text_family_list_begin_(f.engine->alloc, &list) == LNV_OK);
    LNV_CHECK_OK(lnv_text_family_list_add_(list, longer, "C", 0u));
    LNV_CHECK_OK(lnv_text_family_list_add_(list, "", "D", 0u));
    LNV_CHECK_OK(lnv_text_family_list_add_(list, longest, longer, 0u));
    LNV_CHECK_OK(lnv_text_family_list_finish_(list));
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 1u);
    fl_expect(list, 0u, longest, longest, 0u);
    lnv_font_family_list_destroy(list);
    lnv_font_collection_release(col);
    fl_close(&f);
    free(data[0]);
    free(data[1]);
}

static void test_font_list_oom(void)
{
    static const LnvTestFontName one[] = {{1u, FL_EN, "One"}, {1u, FL_ZH_CN, FL_ZH_HEI}};
    static const LnvTestFontName two[] = {{1u, FL_EN, "Two"}};
    FlEngine f;
    LnvFontSource src[2];
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    uint8_t *data[2];
    uint64_t base;
    bool done = false;
    int64_t k;

    memset(src, 0, sizeof(src));
    data[0] = fl_font(one, 2u, 0u, &src[0].data_size);
    data[1] = fl_font(two, 1u, 0u, &src[1].data_size);
    src[0].data = data[0];
    src[1].data = data[1];
    fl_open(&f);
    cd.sources = src;
    cd.source_count = 2u; /* and the fonts of the system */
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
    base = fl_live(&f);
    for (k = 0; k < 256 && !done; ++k) {
        LnvFontFamilyList *list = (LnvFontFamilyList *)(uintptr_t)1u;
        LnvResult r;
        lnv_tracking_allocator_fail_after(&f.tracker, k);
        r = lnv_font_family_list_create(col, "zh-CN", &list);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        if (r == LNV_OK) {
            LNV_CHECK(lnv_font_family_list_count(list) >= 2u);
            fl_expect(list, 0u, "Two", "Two", LNV_FONT_FAMILY_APP);
            fl_expect(list, 1u, "One", FL_ZH_HEI, LNV_FONT_FAMILY_APP);
            done = true;
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(list == NULL);
        }
        lnv_font_family_list_destroy(list);
        LNV_CHECK_EQ_U64(fl_live(&f), base);
    }
    LNV_CHECK(done && k >= 3);
    lnv_font_collection_release(col);
    fl_close(&f);
    free(data[0]);
    free(data[1]);
}

static void test_font_list_symbol_fonts(void)
{
    static const LnvTestFontName n[] = {{1u, FL_EN, "Pictures"}};
    static const uint32_t flags[4] = {0u, LNV_TEST_FONT_SYMBOL_CMAP, LNV_TEST_FONT_SYMBOL_PANOSE,
                                      LNV_TEST_FONT_SYMBOL_CMAP | LNV_TEST_FONT_SYMBOL_PANOSE};
    FlEngine f;
    size_t i;

    LNV_CHECK(!lnv_font_face_is_symbol(NULL));
    fl_open(&f);
    for (i = 0u; i < 4u; ++i) {
        LnvFontSource src;
        LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
        LnvFontCollection *col = NULL;
        LnvFontQuery q;
        LnvTextMatchResult_ m;
        uint8_t *data;
        memset(&src, 0, sizeof(src));
        data = fl_font(n, 1u, flags[i], &src.data_size);
        src.data = data;
        cd.sources = &src;
        cd.source_count = 1u;
        cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
        memset(&q, 0, sizeof(q));
        q.family = "Pictures";
        m = lnv_text_match_font_(col, &q, "en", 16.0f);
        LNV_REQUIRE(m.face != NULL);
        LNV_CHECK_EQ_INT(lnv_font_face_is_symbol(m.face), flags[i] != 0u);
        lnv_font_collection_release(col);
        free(data);
    }
    fl_close(&f);
}

/* ---- Android: the table of fonts.xml ----------------------------------------------------------- */

static void test_font_list_android_table(void)
{
    static const char xml[] =
        "<familyset version=\"23\">\n"
        "  <family name=\"sans-serif\"><font weight=\"400\" style=\"normal\">Roboto-Regular.ttf</font></family>\n"
        "  <family name=\"cursive\"><font weight=\"400\" style=\"normal\">DancingScript-Regular.ttf</font></family>\n"
        "  <family name=\"empty\"></family>\n"
        "  <alias name=\"arial\" to=\"sans-serif\" />\n"
        "  <family lang=\"ja\"><font weight=\"400\" style=\"normal\" index=\"0\">NotoSansCJK-Regular.ttc</font>\n"
        "    <font weight=\"400\" style=\"normal\" index=\"0\" fallbackFor=\"serif\">NotoSerifCJK-Regular.ttc</font></family>\n"
        "  <family lang=\"ko\"><font weight=\"400\" style=\"normal\" index=\"1\">NotoSansCJK-Regular.ttc</font></family>\n"
        "  <family lang=\"und-Arab\"><font weight=\"400\" style=\"normal\">NotoNaskhArabic-Regular.ttf</font>\n"
        "    <font weight=\"700\" style=\"normal\">NotoNaskhArabic-Bold.ttf</font></family>\n"
        "  <family lang=\"und-Zsye\"><font weight=\"400\" style=\"normal\">NotoColorEmoji.ttf</font></family>\n"
        "</familyset>\n";
    static const char *const expected[] = {"cursive", "Noto Color Emoji", "Noto Naskh Arabic", "Noto Sans CJK",
                                           "Noto Serif CJK", "sans-serif"};
    LnvAndFontsTable_ tbl;
    LnvFontFamilyList *list = NULL;
    uint32_t i;

    memset(&tbl, 0, sizeof(tbl));
    LNV_REQUIRE(lnv_and_fonts_xml_parse_(lnv_default_allocator(), xml, sizeof(xml) - 1u, &tbl) == LNV_OK);
    LNV_REQUIRE(lnv_text_family_list_begin_(lnv_default_allocator(), &list) == LNV_OK);
    LNV_CHECK_OK(lnv_and_fonts_table_list_families_(&tbl, list));
    LNV_CHECK_OK(lnv_text_family_list_finish_(list));
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 6u);
    for (i = 0u; i < 6u; ++i) {
        char family[128];
        fl_expect(list, i, expected[i], expected[i], 0u);
        /* What is listed is found. */
        LNV_CHECK(lnv_and_fonts_table_match_family_(&tbl, expected[i], 400u, LNV_FONT_STYLE_NORMAL, "en", family,
                                                    sizeof(family)) != NULL);
    }
    lnv_font_family_list_destroy(list);
    lnv_and_fonts_table_destroy_(&tbl);
}

/* ---- The fonts of the system ------------------------------------------------------------------- */

/* On Linux the tests bring their own fonts, so that they do not depend on what is installed. */
typedef struct FlSystem {
    const char *families[3]; /* three that the system has */
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_FONTCONFIG)
    LnvTestFontFolder own;
#endif
    bool ready;
} FlSystem;

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_FONTCONFIG)

static void fl_system_open(FlSystem *s)
{
    static const LnvTestFontName a[] = {{1u, FL_ZH_TW, FL_TW_HEI}, {1u, FL_EN, "Listed Hei"}, {1u, FL_JA, FL_JA_NAME},
                                        {1u, FL_ZH_CN, FL_ZH_HEI}};
    static const LnvTestFontName b[] = {{1u, FL_EN, "Listed Hei Black"}, {16u, FL_EN, "Listed Hei"}};
    static const LnvTestFontName c[] = {{1u, FL_EN, "another"}};
    static const LnvTestFontName e[] = {{1u, FL_EN, "Zed"}};
    static const char d[] = "STARTFONT 2.1\nFONT -misc-Dots-Medium-R-Normal--8-80-75-75-C-80-ISO10646-1\nSIZE 8 75 75\n"
                            "FONTBOUNDINGBOX 8 8 0 0\nSTARTPROPERTIES 3\nFAMILY_NAME \"Dots\"\nFONT_ASCENT 8\nFONT_DESCENT 0\n"
                            "ENDPROPERTIES\nCHARS 1\nSTARTCHAR A\nENCODING 65\nSWIDTH 1000 0\nDWIDTH 8 0\nBBX 8 8 0 0\n"
                            "BITMAP\nFF\n81\n81\n81\n81\n81\n81\nFF\nENDCHAR\nENDFONT\n";
    uint8_t *font;
    size_t size;

    memset(s, 0, sizeof(*s));
    s->families[0] = "Listed Hei";
    s->families[1] = "another";
    s->families[2] = "Zed";
    lnv_test_fonts_open(&s->own);
    font = fl_font(a, 4u, 0u, &size);
    lnv_test_fonts_add(&s->own, "a.ttf", font, size);
    free(font);
    font = fl_font(b, 2u, 0u, &size);
    lnv_test_fonts_add(&s->own, "b.ttf", font, size);
    free(font);
    font = fl_font(c, 1u, 0u, &size);
    lnv_test_fonts_add(&s->own, "c.ttf", font, size);
    free(font);
    font = fl_font(e, 1u, 0u, &size);
    lnv_test_fonts_add(&s->own, "e.ttf", font, size);
    free(font);
    lnv_test_fonts_add(&s->own, "d.bdf", d, sizeof(d) - 1u); /* a font that the engine cannot use */
    lnv_test_fonts_use(&s->own);
    s->ready = true;
}

static void fl_system_close(FlSystem *s) { lnv_test_fonts_close(&s->own); }

/* Also run with FC_LANG=zh-cn: fontconfig then puts the Chinese name first in what it finds. */
static void test_font_list_fontconfig(void)
{
    FlSystem sys;
    FlEngine f;
    LnvFontFamilyList *list = NULL;
    LnvFontCollection *fonts;
    uint32_t i;

    fl_system_open(&sys);
    fl_open(&f);
    fonts = lnv_text_engine_system_fonts(f.engine);
    LNV_REQUIRE(lnv_font_family_list_create(fonts, "zh-Hans-CN", &list) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 3u);
    fl_expect(list, 0u, "another", "another", 0u);
    fl_expect(list, 1u, "Zed", "Zed", 0u);
    fl_expect(list, 2u, "Listed Hei", FL_ZH_HEI, 0u);
    lnv_font_family_list_destroy(list);
    LNV_REQUIRE(lnv_font_family_list_create(fonts, "zh-TW", &list) == LNV_OK);
    fl_expect(list, 2u, "Listed Hei", FL_TW_HEI, 0u);
    lnv_font_family_list_destroy(list);
    LNV_REQUIRE(lnv_font_family_list_create(fonts, "de", &list) == LNV_OK);
    fl_expect(list, 1u, "Listed Hei", "Listed Hei", 0u);
    for (i = 0u; i < lnv_font_family_list_count(list); ++i) {
        LnvFontQuery q;
        LnvTextMatchResult_ m;
        char quoted[160];
        (void)snprintf(quoted, sizeof(quoted), "\"%s\"", fl_get(list, i).name);
        memset(&q, 0, sizeof(q));
        q.family = quoted;
        m = lnv_text_match_font_(fonts, &q, "en", 16.0f);
        LNV_REQUIRE(m.face != NULL);
        if (strcmp(lnv_font_face_family(m.face), fl_get(list, i).name) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "'%s' is listed, but finds '%s'", fl_get(list, i).name,
                           lnv_font_face_family(m.face));
        }
    }
    lnv_font_family_list_destroy(list);
    /* The backend itself, which has no other fonts to fall back on: every name, whichever fontconfig puts first. */
    for (i = 0u; i < 5u; ++i) {
        static const char *const names[5] = {"Listed Hei", FL_ZH_HEI, FL_TW_HEI, "another", "Listed"};
        LnvTextBlob_ *blob = NULL;
        uint32_t face_index = 0u;
        char family[LNV_TEXT_FAMILY_NAME_CAP];
        bool found = lnv_text_plat_match_family_(f.engine->plat, f.engine->alloc, names[i], 400u, LNV_FONT_STYLE_NORMAL,
                                                 100.0f, "en", &blob, &face_index, family, sizeof(family));
        if (found != (i < 4u)) lnv_test_failf(__FILE__, __LINE__, "'%s': found %d", names[i], (int)found);
        if (found) LNV_CHECK(strcmp(family, i < 3u ? "Listed Hei" : "another") == 0);
        if (blob != NULL) lnv_text_blob_release_(blob);
    }
    fl_close(&f);
    fl_system_close(&sys);
}

#elif defined(_WIN32) || defined(__APPLE__)

static void fl_system_open(FlSystem *s)
{
    memset(s, 0, sizeof(*s));
    s->families[0] = "Arial";
    s->families[1] = "Courier New";
    s->families[2] = "Times New Roman";
    s->ready = true;
}

static void fl_system_close(FlSystem *s) { (void)s; }

#else

static void fl_system_open(FlSystem *s) { memset(s, 0, sizeof(*s)); }
static void fl_system_close(FlSystem *s) { (void)s; }

#endif

static int fl_ascii_cmp(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if (y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if (x != y || x == 0) return x - y;
    }
}

static void test_font_list_system(void)
{
    static const LnvTestFontName mine[] = {{1u, FL_EN, "zz mine"}};
    FlSystem sys;
    FlEngine f;
    LnvFontSource src;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL, *only = NULL;
    LnvFontFamilyList *list = NULL;
    LnvTestFontName same[1];
    uint8_t *data, *data2;
    uint64_t before;
    uint32_t i, k, count, found = 0u;

    fl_system_open(&sys);
    fl_open(&f);
    memset(&src, 0, sizeof(src));
    data = fl_font(mine, 1u, 0u, &src.data_size);
    src.data = data;
    cd.sources = &src;
    cd.source_count = 1u;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &only) == LNV_OK);

    LNV_REQUIRE(lnv_font_family_list_create(only, NULL, &list) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 1u);
    lnv_font_family_list_destroy(list);

    before = fl_live(&f);
    LNV_REQUIRE(lnv_font_family_list_create(col, NULL, &list) == LNV_OK);
    count = lnv_font_family_list_count(list);
    printf("  text.font_list.system: %u families\n", (unsigned)count);
    LNV_REQUIRE(count >= 1u);
    fl_expect(list, 0u, "zz mine", "zz mine", LNV_FONT_FAMILY_APP); /* those of the application first */
    for (i = 1u; i < count; ++i) {
        LnvFontFamilyInfo a = fl_get(list, i);
        LNV_CHECK_EQ_INT(a.flags, 0u);
        LNV_CHECK(a.name[0] != '\0' && strlen(a.name) <= 127u && lnv_utf8_validate(a.name, strlen(a.name), NULL));
        LNV_CHECK(a.local_name[0] != '\0' && strlen(a.local_name) <= 127u &&
                  lnv_utf8_validate(a.local_name, strlen(a.local_name), NULL));
        if (i > 1u) LNV_CHECK(fl_ascii_cmp(fl_get(list, i - 1u).local_name, a.local_name) <= 0);
        for (k = 1u; k < i; ++k) LNV_CHECK(fl_ascii_cmp(fl_get(list, k).name, a.name) != 0);
        for (k = 0u; k < 3u; ++k) found += sys.ready && strcmp(sys.families[k], a.name) == 0 ? 1u : 0u;
    }
    LNV_CHECK_EQ_INT(found, sys.ready ? 3u : 0u);
    lnv_font_family_list_destroy(list);
    LNV_CHECK_EQ_U64(fl_live(&f), before); /* no font has been loaded */
    lnv_font_collection_release(col);

    /* A font of the application hides the one of the system with its name. */
    if (sys.ready) {
        same[0].name_id = 1u;
        same[0].language = FL_EN;
        same[0].text = sys.families[1];
        data2 = fl_font(same, 1u, 0u, &src.data_size);
        src.data = data2;
        cd.flags = 0u;
        LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
        LNV_REQUIRE(lnv_font_family_list_create(col, "en", &list) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), count - 1u);
        fl_expect(list, 0u, sys.families[1], sys.families[1], LNV_FONT_FAMILY_APP);
        lnv_font_family_list_destroy(list);
        lnv_font_collection_release(col);
        free(data2);
    }

#if defined(_WIN32)
    /* The names that DirectWrite has in Chinese. A Windows without these fonts has nothing to compare. */
    LNV_REQUIRE(lnv_font_family_list_create(lnv_text_engine_system_fonts(f.engine), "zh-Hans", &list) == LNV_OK);
    for (i = 0u; i < lnv_font_family_list_count(list); ++i) {
        LnvFontFamilyInfo a = fl_get(list, i);
        if (strcmp(a.name, "Microsoft YaHei") == 0) {
            LNV_CHECK(strcmp(a.local_name, "\xE5\xBE\xAE\xE8\xBD\xAF\xE9\x9B\x85\xE9\xBB\x91") == 0); /* 微软雅黑 */
        }
        if (strcmp(a.name, "Microsoft JhengHei") == 0) LNV_CHECK(strcmp(a.local_name, a.name) == 0); /* only zh-TW */
        if (strcmp(a.name, "Arial") == 0) LNV_CHECK(strcmp(a.local_name, "Arial") == 0);
    }
    lnv_font_family_list_destroy(list);
#endif
    lnv_font_collection_release(only);
    fl_close(&f);
    free(data);
    fl_system_close(&sys);
}

/* ---- Collections whose system fonts go with them (KI-2113) -------------------------------------- */

static LnvTextLayout *fl_layout(LnvTextEngine *engine, LnvFontCollection *fonts, const char *family, const char *text)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *layout = NULL;
    memset(&st, 0, sizeof(st));
    st.font.family = family;
    st.size = 20.0f;
    ld.fonts = fonts;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_CHECK_OK(lnv_text_layout_create(engine, &ld, &layout));
    return layout;
}

static LnvFontCollection *fl_own_collection(LnvTextEngine *engine)
{
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    cd.flags = LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS;
    LNV_CHECK_OK(lnv_font_collection_create(engine, &cd, &col));
    return col;
}

/* Draws the first glyph, so that the rasterizer keeps the font open. */
static void fl_rasterize(LnvTextEngine *engine, const LnvTextLayout *layout)
{
    LnvGlyphRun run;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bmp;
    memset(&run, 0, sizeof(run));
    LNV_REQUIRE(lnv_text_layout_run(layout, 0u, &run) && run.glyph_count > 0u);
    memset(&rd, 0, sizeof(rd));
    rd.size = (uint32_t)sizeof(rd);
    rd.size_px = 20.0f;
    LNV_CHECK_OK(lnv_text_rasterize_glyph(engine, run.face, run.glyphs[0], &rd, &bmp));
}

/* The caches of shaped text and of numbers of fonts may grow; font files may not stay. */
#define FL_SLACK 16384u

static void test_font_list_own_system_fonts(void)
{
    FlSystem sys;
    FlEngine f;
    LnvFontCollection *own, *own2;
    LnvTextLayout *a, *b;
    LnvGlyphRun run;
    uint64_t base, with_a;
    uint32_t id;
    int round;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();

    fl_system_open(&sys);
    fl_open(&f);
    cd.flags = 0x4u;
    own = (LnvFontCollection *)(uintptr_t)1u;
    LNV_CHECK_EQ_INT(lnv_font_collection_create(f.engine, &cd, &own), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(own == NULL);
    if (!sys.ready) {
        fl_close(&f);
        fl_system_close(&sys);
        return;
    }

    /* The files go with the collection; the rasterizer had them open. */
    base = fl_live(&f);
    for (round = 0; round < 3; ++round) {
        own = fl_own_collection(f.engine);
        a = fl_layout(f.engine, own, sys.families[0], "Aa");
        b = fl_layout(f.engine, own, sys.families[1], "Aa");
        LNV_REQUIRE(a != NULL && b != NULL);
        fl_rasterize(f.engine, a);
        fl_rasterize(f.engine, b);
        LNV_CHECK(fl_live(&f) > base + FL_SLACK);
        lnv_font_collection_release(own); /* the layouts still hold it */
        fl_rasterize(f.engine, a);
        lnv_text_layout_destroy(a);
        fl_rasterize(f.engine, b);
        lnv_text_layout_destroy(b);
        LNV_CHECK(fl_live(&f) < base + FL_SLACK);
    }

    /* Of two collections with the same file, the second still has it. */
    own = fl_own_collection(f.engine);
    own2 = fl_own_collection(f.engine);
    a = fl_layout(f.engine, own, sys.families[0], "Aa");
    b = fl_layout(f.engine, own2, sys.families[0], "Aa");
    LNV_REQUIRE(a != NULL && b != NULL);
    memset(&run, 0, sizeof(run));
    LNV_CHECK(lnv_text_layout_run(a, 0u, &run));
    id = lnv_font_face_id(run.face);
    lnv_text_layout_destroy(a);
    lnv_font_collection_release(own);
    fl_rasterize(f.engine, b);
    LNV_CHECK(lnv_text_layout_run(b, 0u, &run));
    LNV_CHECK_EQ_INT(lnv_font_face_id(run.face), id);
    lnv_text_layout_destroy(b);
    lnv_font_collection_release(own2);
    LNV_CHECK(fl_live(&f) < base + FL_SLACK);

    /* What the engine itself has loaded stays, also when a collection for previews has used it and goes. */
    a = fl_layout(f.engine, NULL, sys.families[0], "Aa");
    LNV_REQUIRE(a != NULL);
    with_a = fl_live(&f);
    LNV_CHECK(with_a > base + FL_SLACK);
    own = fl_own_collection(f.engine);
    b = fl_layout(f.engine, own, sys.families[0], "Aa");
    LNV_REQUIRE(b != NULL);
    lnv_text_layout_destroy(b);
    lnv_font_collection_release(own);
    fl_rasterize(f.engine, a);
    LNV_CHECK(fl_live(&f) < with_a + FL_SLACK);
    /* Its file is still known, so the next one does not read it again. */
    own = fl_own_collection(f.engine);
    b = fl_layout(f.engine, own, sys.families[0], "Aa");
    LNV_REQUIRE(b != NULL);
    LNV_CHECK(fl_live(&f) < with_a + FL_SLACK);
    lnv_text_layout_destroy(b);
    lnv_font_collection_release(own);
    lnv_text_layout_destroy(a);
    LNV_CHECK(fl_live(&f) > base + FL_SLACK);

    fl_close(&f);
    fl_system_close(&sys);
}

typedef struct FlRelease {
    LnvTextLayout *layout;
    LnvFontCollection *fonts;
} FlRelease;

static void fl_release_thread(void *arg)
{
    FlRelease *r = (FlRelease *)arg;
    lnv_text_layout_destroy(r->layout);
    lnv_font_collection_release(r->fonts);
}

/* The last user of a collection is on another thread, which may not touch the rasterizer: the fonts that this one has open
 * go when it draws next. */
static void test_font_list_release_elsewhere(void)
{
    FlSystem sys;
    FlEngine f;
    FlRelease r;
    LnvThread *thread = NULL;
    LnvTextLayout *other;
    uint64_t base;

    fl_system_open(&sys);
    fl_open(&f);
    if (sys.ready) {
        other = fl_layout(f.engine, NULL, sys.families[1], "Aa");
        LNV_REQUIRE(other != NULL);
        fl_rasterize(f.engine, other);
        base = fl_live(&f);

        /* Not open in the rasterizer: gone at once. */
        r.fonts = fl_own_collection(f.engine);
        r.layout = fl_layout(f.engine, r.fonts, sys.families[0], "Aa");
        LNV_REQUIRE(r.layout != NULL);
        LNV_REQUIRE(lnv_thread_create(NULL, fl_release_thread, &r, "release", &thread) == LNV_OK);
        lnv_thread_join(thread);
        LNV_CHECK(fl_live(&f) < base + FL_SLACK);

        r.fonts = fl_own_collection(f.engine);
        r.layout = fl_layout(f.engine, r.fonts, sys.families[0], "Aa");
        LNV_REQUIRE(r.layout != NULL);
        fl_rasterize(f.engine, r.layout);
        LNV_REQUIRE(lnv_thread_create(NULL, fl_release_thread, &r, "release", &thread) == LNV_OK);
        lnv_thread_join(thread);
        fl_rasterize(f.engine, other);
        LNV_CHECK(fl_live(&f) < base + FL_SLACK);
        lnv_text_layout_destroy(other);
    }
    fl_close(&f);
    fl_system_close(&sys);
}

typedef struct FlWorker {
    LnvTextEngine *engine;
    LnvFontCollection *fonts; /* a reference of the thread */
    const FlSystem *sys;
    LnvAtomicU32 *done;
    uint32_t seed;
} FlWorker;

static void fl_worker(void *arg)
{
    FlWorker *w = (FlWorker *)arg;
    uint32_t i;
    for (i = 0u; i < 24u; ++i) {
        LnvTextLayout *layout = fl_layout(w->engine, w->fonts, w->sys->families[(w->seed + i) % 3u], "Preview");
        lnv_text_layout_destroy(layout);
    }
    lnv_font_collection_release(w->fonts);
    (void)lnv_atomic_fetch_add_u32(w->done, 1u, LNV_ORDER_RELEASE);
}

/* What a font picker does: threads lay out with collections that the owner makes, lets go and lists meanwhile. The last user of each is
 * a thread, while the owner draws with more fonts than the rasterizer keeps open, so that it opens and closes some all the time: the
 * thread may not look there for files that nobody uses. For TSan. */
static void test_font_list_threads(void)
{
    enum { THREADS = 3, ROUNDS = 4, DRAWN = LNV_TEXT_FT_CACHE_CAP + 1 };
    static const LnvTestFontName name[] = {{1u, FL_EN, "drawn"}};
    FlSystem sys;
    FlEngine f;
    LnvFontSource src;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvTextLayout *drawn[DRAWN];
    uint8_t *data;
    uint64_t base;
    int round, i;

    fl_system_open(&sys);
    fl_open(&f);
    memset(&src, 0, sizeof(src));
    data = fl_font(name, 1u, 0u, &src.data_size);
    src.data = data;
    cd.sources = &src;
    cd.source_count = 1u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (sys.ready) {
        LnvTextLayout *ui = fl_layout(f.engine, NULL, sys.families[2], "Aa");
        LNV_REQUIRE(ui != NULL);
        for (i = 0; i < DRAWN; ++i) {
            LnvFontCollection *one = NULL;
            LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &one) == LNV_OK);
            drawn[i] = fl_layout(f.engine, one, "drawn", "Aa");
            lnv_font_collection_release(one);
            LNV_REQUIRE(drawn[i] != NULL);
            fl_rasterize(f.engine, drawn[i]);
        }
        base = fl_live(&f);
        for (round = 0; round < ROUNDS; ++round) {
            LnvThread *threads[THREADS];
            FlWorker w[THREADS];
            LnvFontCollection *own = fl_own_collection(f.engine);
            LnvTextLayout *mine;
            LnvFontFamilyList *list = NULL;
            LnvAtomicU32 done;
            lnv_atomic_store_u32(&done, 0u, LNV_ORDER_RELAXED);
            for (i = 0; i < THREADS; ++i) {
                w[i].engine = f.engine;
                w[i].done = &done;
                w[i].fonts = own;
                w[i].sys = &sys;
                w[i].seed = (uint32_t)(i + round);
                lnv_font_collection_retain(own);
                LNV_REQUIRE(lnv_thread_create(NULL, fl_worker, &w[i], "preview", &threads[i]) == LNV_OK);
            }
            mine = fl_layout(f.engine, own, sys.families[0], "Mine");
            LNV_REQUIRE(mine != NULL);
            fl_rasterize(f.engine, mine);
            LNV_CHECK_OK(lnv_font_family_list_create(own, "ja", &list));
            lnv_font_family_list_destroy(list);
            lnv_font_collection_release(own);
            lnv_text_layout_destroy(mine);
            do {
                for (i = 0; i < DRAWN; ++i) fl_rasterize(f.engine, drawn[i]);
            } while (lnv_atomic_load_u32(&done, LNV_ORDER_ACQUIRE) < (uint32_t)THREADS);
            for (i = 0; i < THREADS; ++i) lnv_thread_join(threads[i]);
        }
        fl_rasterize(f.engine, ui);
        LNV_CHECK(fl_live(&f) < base + FL_SLACK);
        lnv_text_layout_destroy(ui);
        for (i = 0; i < DRAWN; ++i) lnv_text_layout_destroy(drawn[i]);
    }
    fl_close(&f);
    fl_system_close(&sys);
    free(data);
}

/* KI-1304: an empty typographic family name (name_id=16) must not shadow a non-empty name_id=1. */
static void test_font_list_empty_local_name(void)
{
    static const LnvTestFontName empty16[] = {
        {1u, FL_EN, "EmptySixteen"},
        {1u, FL_ZH_CN, FL_ZH_HEI},
        {16u, FL_ZH_CN, ""},
    };
    FlEngine f;
    LnvFontSource src;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    LnvFontFamilyList *list = NULL;
    uint8_t *data;

    memset(&src, 0, sizeof(src));
    data = fl_font(empty16, 3u, 0u, &src.data_size);
    LNV_REQUIRE(data != NULL);
    src.data = data;

    fl_open(&f);
    cd.sources = &src;
    cd.source_count = 1u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
    LNV_REQUIRE(lnv_font_family_list_create(col, "zh-CN", &list) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 1u);
    fl_expect(list, 0u, "EmptySixteen", FL_ZH_HEI, LNV_FONT_FAMILY_APP);
    lnv_font_family_list_destroy(list);
    lnv_font_collection_release(col);
    fl_close(&f);
    free(data);
}

/* KI-1305: BCP-47 singleton extensions (-u-, -x-, -t-) must terminate script/region scanning. */
static void test_font_list_lang_extension_subtags(void)
{
    int s_us = 0, s_ca = 0;

    /* fl_region_ via lnv_text_lang_score_ */
    LNV_CHECK(lnv_text_lang_score_("zh-CN", "zh-x-tw") > 0);
    LNV_CHECK(lnv_text_lang_score_("zh-TW", "zh-x-tw") == 0);
    LNV_CHECK(lnv_text_lang_score_("zh-CN", "zh-u-ca-hant") > 0);
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("en-US", "en-u-ca-gregory"),
                     lnv_text_lang_score_("en-CA", "en-u-ca-gregory"));
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("en", "en-u-ca-gregory"), 3);
    /* Real region before extension still applies. */
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("zh-TW", "zh-TW-u-ca-gregory"), 3);
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("zh-CN", "zh-TW-u-ca-gregory"), 0);

    /* Same rule in Android fonts.xml BCP-47 parser (and_parse_bcp47_). */
    LNV_CHECK(lnv_and_fonts_lang_matches_("zh-Hans", "zh-x-tw", &s_us));
    LNV_CHECK(s_us > 0);
    s_us = s_ca = 0;
    LNV_CHECK(lnv_and_fonts_lang_matches_("en-US", "en-u-ca-gregory", &s_us));
    LNV_CHECK(lnv_and_fonts_lang_matches_("en-CA", "en-u-ca-gregory", &s_ca));
    LNV_CHECK_EQ_INT(s_us, s_ca);
}

/* KI-2124 #2: separate scripts (sr-Latn vs sr-Cyrl, az-Latn vs az-Cyrl) and Windows LCID high bits (pt-BR vs pt-PT). */
static void test_font_list_lang_script_and_region(void)
{
    static const LnvTestFontName names[] = {
        {1u, 0x0409u, "MultiScript"},
        {1u, 0x0816u, "Tipo PT"},   /* pt-PT before pt-BR so first-match cannot pass by accident */
        {1u, 0x0416u, "Tipo BR"},   /* pt-BR */
        {1u, 0x281Au, "SerbCyrl"},  /* sr-Cyrl-RS before sr-Latn-RS */
        {1u, 0x241Au, "SerbLatn"},  /* sr-Latn-RS */
        {1u, 0x041Au, "Hrvatski"},  /* hr-HR (shares primary 0x1A with sr/bs) */
        {1u, 0x042Cu, "AzLatn"},    /* az-Latn-AZ before az-Cyrl-AZ */
        {1u, 0x082Cu, "AzCyrl"},    /* az-Cyrl-AZ */
    };
    static const struct {
        const char *lang;
        const char *want;
    } cases[] = {
        {"pt-BR", "Tipo BR"},
        {"pt-PT", "Tipo PT"},
        {"sr-Latn", "SerbLatn"},
        {"sr-Latn-RS", "SerbLatn"},
        {"sr-Cyrl", "SerbCyrl"},
        {"sr-Cyrl-RS", "SerbCyrl"},
        {"hr-HR", "Hrvatski"},
        {"az-Latn", "AzLatn"},
        {"az-Cyrl", "AzCyrl"},
    };
    FlEngine f;
    LnvFontSource src;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    uint8_t *data;
    size_t i;

    /* Script and region scoring in lnv_text_lang_score_. */
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("sr-Latn", "sr-Latn"), 3);
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("sr-Cyrl", "sr-Latn"), 0);
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("sr-Latn", "sr-Cyrl"), 0);
    LNV_CHECK(lnv_text_lang_score_("sr-Latn-RS", "sr-Latn") > lnv_text_lang_score_("sr", "sr-Latn"));
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("sr-Cyrl-RS", "sr-Latn"), 0);
    LNV_CHECK_EQ_INT(lnv_text_lang_score_("az-Latn-AZ", "az-Cyrl"), 0);
    LNV_CHECK(lnv_text_lang_score_("az-Cyrl-AZ", "az-Cyrl") > 0);
    LNV_CHECK(lnv_text_lang_score_("pt-BR", "pt-BR") > lnv_text_lang_score_("pt-PT", "pt-BR"));
    LNV_CHECK(lnv_text_lang_score_("pt-PT", "pt-PT") > lnv_text_lang_score_("pt-BR", "pt-PT"));
    LNV_CHECK(lnv_text_lang_score_("es-419", "es-419") > lnv_text_lang_score_("es-ES", "es-419"));

    memset(&src, 0, sizeof(src));
    data = fl_font(names, (uint16_t)(sizeof(names) / sizeof(names[0])), 0u, &src.data_size);
    LNV_REQUIRE(data != NULL);
    src.data = data;

    fl_open(&f);
    cd.sources = &src;
    cd.source_count = 1u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvFontFamilyList *list = NULL;
        LNV_REQUIRE(lnv_font_family_list_create(col, cases[i].lang, &list) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_font_family_list_count(list), 1u);
        fl_expect(list, 0u, "MultiScript", cases[i].want, LNV_FONT_FAMILY_APP);
        lnv_font_family_list_destroy(list);
    }
    lnv_font_collection_release(col);
    fl_close(&f);
    free(data);
}

#if defined(_WIN32)
static bool fl_list_has_family_(const LnvFontFamilyList *list, const char *name)
{
    uint32_t i, n = lnv_font_family_list_count(list);
    for (i = 0u; i < n; ++i) {
        LnvFontFamilyInfo info = fl_get(list, i);
        if (strcmp(info.name, name) == 0) return true;
    }
    return false;
}

static LnvTextLayout *fl_layout_ex_(LnvTextEngine *engine, const char *family, float size_dip,
                                    const LnvFontVariation *vars, uint32_t var_count, const char *text)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *layout = NULL;
    memset(&st, 0, sizeof(st));
    st.font.family = family;
    st.font.variations = vars;
    st.font.variation_count = var_count;
    st.size = size_dip;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_CHECK_OK(lnv_text_layout_create(engine, &ld, &layout));
    return layout;
}
#endif

/* KI-2121: Windows named instances sharing one variable font file (SegUIVar.ttf, SitkaVF.ttf)
 * must keep distinct variation axes, face IDs, family names, shaping advances, and glyph bitmaps. */
static void test_font_list_win_variable_families(void)
{
#if defined(_WIN32)
    static const struct {
        const char *a;
        const char *b;
    } pairs[] = {
        {"Segoe UI Variable Small", "Segoe UI Variable Display"},
        {"Segoe UI Variable Small", "Segoe UI Variable Text"},
        {"Sitka Banner", "Sitka Text"},
        {"Sitka Small", "Sitka Banner"},
    };
    static const char sample[] = "Hamburgfonts 0123456789";
    FlEngine f;
    LnvFontFamilyList *list = NULL;
    size_t pi;
    uint32_t checked = 0u;

    fl_open(&f);
    LNV_REQUIRE(lnv_font_family_list_create(lnv_text_engine_system_fonts(f.engine), "en-US", &list) == LNV_OK);

    for (pi = 0u; pi < sizeof(pairs) / sizeof(pairs[0]); ++pi) {
        LnvTextLayout *la, *lb;
        LnvGlyphRun ra, rb;
        LnvTextMetrics ma, mb;
        LnvGlyphRasterDesc rd;
        LnvGlyphBitmap ba, bb;
        uint8_t *copy_a = NULL;
        uint32_t aw = 0u, ah = 0u, apitch = 0u;
        bool pixels_differ = false;

        if (!fl_list_has_family_(list, pairs[pi].a) || !fl_list_has_family_(list, pairs[pi].b)) continue;
        checked++;

        la = fl_layout_ex_(f.engine, pairs[pi].a, 24.0f, NULL, 0u, sample);
        lb = fl_layout_ex_(f.engine, pairs[pi].b, 24.0f, NULL, 0u, sample);
        LNV_REQUIRE(la != NULL && lb != NULL);

        memset(&ra, 0, sizeof(ra));
        memset(&rb, 0, sizeof(rb));
        LNV_REQUIRE(lnv_text_layout_run(la, 0u, &ra) && ra.glyph_count > 0u);
        LNV_REQUIRE(lnv_text_layout_run(lb, 0u, &rb) && rb.glyph_count > 0u);

        lnv_text_layout_metrics(la, &ma);
        lnv_text_layout_metrics(lb, &mb);
        printf("  KI-2121 '%s' (got '%s', id=%u, w=%.3f) vs '%s' (got '%s', id=%u, w=%.3f)\n",
               pairs[pi].a, lnv_font_face_family(ra.face), (unsigned)lnv_font_face_id(ra.face), ma.width,
               pairs[pi].b, lnv_font_face_family(rb.face), (unsigned)lnv_font_face_id(rb.face), mb.width);

        LNV_CHECK(strcmp(lnv_font_face_family(ra.face), pairs[pi].a) == 0);
        LNV_CHECK(strcmp(lnv_font_face_family(rb.face), pairs[pi].b) == 0);
        LNV_CHECK(lnv_font_face_id(ra.face) != lnv_font_face_id(rb.face));
        LNV_CHECK(ma.width != mb.width);

        /* Verify FreeType rasterizes different outlines/metrics for the two instances. */
        memset(&rd, 0, sizeof(rd));
        rd.size = (uint32_t)sizeof(rd);
        rd.size_px = 40.0f;
        memset(&ba, 0, sizeof(ba));
        memset(&bb, 0, sizeof(bb));
        LNV_REQUIRE(lnv_text_rasterize_glyph(f.engine, ra.face, ra.glyphs[0], &rd, &ba) == LNV_OK);
        aw = ba.width;
        ah = ba.height;
        apitch = ba.pitch;
        if (aw > 0u && ah > 0u && ba.pixels != NULL) {
            size_t nb = (size_t)apitch * (size_t)ah;
            copy_a = (uint8_t *)malloc(nb);
            LNV_REQUIRE(copy_a != NULL);
            memcpy(copy_a, ba.pixels, nb);
        }
        LNV_REQUIRE(lnv_text_rasterize_glyph(f.engine, rb.face, rb.glyphs[0], &rd, &bb) == LNV_OK);
        if (aw != bb.width || ah != bb.height || apitch != bb.pitch) {
            pixels_differ = true;
        } else if (copy_a != NULL && bb.pixels != NULL) {
            pixels_differ = (memcmp(copy_a, bb.pixels, (size_t)apitch * (size_t)ah) != 0);
        }
        free(copy_a);
        LNV_CHECK(pixels_differ);

        lnv_text_layout_destroy(la);
        lnv_text_layout_destroy(lb);
    }

    /* Explicit opsz variation override on Display must still override the instance axis. */
    if (fl_list_has_family_(list, "Segoe UI Variable Small") &&
        fl_list_has_family_(list, "Segoe UI Variable Display")) {
        LnvFontVariation opsz_small;
        LnvTextLayout *la, *lb;
        LnvTextMetrics ma, mb;
        opsz_small.tag = LNV_FONT_TAG('o', 'p', 's', 'z');
        opsz_small.value = 8.0f;
        la = fl_layout_ex_(f.engine, "Segoe UI Variable Small", 24.0f, NULL, 0u, sample);
        lb = fl_layout_ex_(f.engine, "Segoe UI Variable Display", 24.0f, &opsz_small, 1u, sample);
        LNV_REQUIRE(la != NULL && lb != NULL);
        lnv_text_layout_metrics(la, &ma);
        lnv_text_layout_metrics(lb, &mb);
        LNV_CHECK(ma.width - mb.width > -0.1f && ma.width - mb.width < 0.1f);
        lnv_text_layout_destroy(la);
        lnv_text_layout_destroy(lb);
    }

    /* All 6 Sitka optical-size families keep distinct face IDs and report their own family name. */
    {
        static const char *const sitka[6] = {"Sitka Banner", "Sitka Display", "Sitka Heading",
                                             "Sitka Small",  "Sitka Subheading", "Sitka Text"};
        uint32_t ids[6] = {0u, 0u, 0u, 0u, 0u, 0u};
        uint32_t n_sitka = 0u, si, sj;
        for (si = 0u; si < 6u; ++si) {
            LnvTextLayout *ls;
            LnvGlyphRun rs;
            if (!fl_list_has_family_(list, sitka[si])) continue;
            ls = fl_layout_ex_(f.engine, sitka[si], 20.0f, NULL, 0u, "Ag");
            LNV_REQUIRE(ls != NULL);
            memset(&rs, 0, sizeof(rs));
            LNV_REQUIRE(lnv_text_layout_run(ls, 0u, &rs) && rs.glyph_count > 0u);
            LNV_CHECK(strcmp(lnv_font_face_family(rs.face), sitka[si]) == 0);
            ids[n_sitka] = lnv_font_face_id(rs.face);
            for (sj = 0u; sj < n_sitka; ++sj) {
                LNV_CHECK(ids[n_sitka] != ids[sj]);
            }
            n_sitka++;
            lnv_text_layout_destroy(ls);
        }
    }

    lnv_font_family_list_destroy(list);
    fl_close(&f);

    /* Older-Windows fallback: when IDWriteFontFace5 is unavailable, matching and rasterization still succeed. */
    {
        FlEngine f_old;
        LnvTextLayout *lo;
        fl_open(&f_old);
        lnv_text_plat_win_set_no_face5_for_test_(f_old.engine->plat, true);
        lo = fl_layout_ex_(f_old.engine, "Segoe UI Variable Display", 24.0f, NULL, 0u, sample);
        LNV_REQUIRE(lo != NULL);
        fl_rasterize(f_old.engine, lo);
        lnv_text_layout_destroy(lo);
        fl_close(&f_old);
    }
    (void)checked;
#endif
}

/* Synthetic single-family variable font with 'opsz' (8..72, default 14) + HVAR advance deltas for 'A'. */
static uint8_t *fl_build_opsz_ttf_(const char *name_id1, const char *name_id16, size_t *out_size)
{
    TcfCmapPair_ pair = {'A', 1u};
    TcfBaseTables_ bt;
    TcfBuf_ fvar = {0}, hvar = {0};
    TcfTable_ tbls[12];
    uint8_t *base, *final_ttf;
    size_t base_sz = 0u;

    tcf_build_base(name_id1 != NULL ? name_id1 : "OpszSingle", 2u, &pair, 1u, true, &bt);

    /* fvar: 1 axis 'opsz' (min=8, default=14, max=72), 0 named instances. */
    tcf_u16(&fvar, 1u); tcf_u16(&fvar, 0u);
    tcf_u16(&fvar, 16u);
    tcf_u16(&fvar, 2u);
    tcf_u16(&fvar, 1u);
    tcf_u16(&fvar, 20u);
    tcf_u16(&fvar, 0u);
    tcf_u16(&fvar, 8u);
    tcf_bytes(&fvar, "opsz", 4u);
    tcf_i32(&fvar, tcf_fixed(8.0));
    tcf_i32(&fvar, tcf_fixed(14.0));
    tcf_i32(&fvar, tcf_fixed(72.0));
    tcf_u16(&fvar, 0u);
    tcf_u16(&fvar, 256u);

    /* HVAR: direct mapping (advanceWidthMappingOffset=0) -> GID 1 ('A') delta -200 at opsz=8, +400 at opsz=72. */
    tcf_u16(&hvar, 1u); tcf_u16(&hvar, 0u);
    tcf_u32(&hvar, 20u); /* itemVariationStoreOffset */
    tcf_u32(&hvar, 0u);  /* advanceWidthMappingOffset = 0 (direct GID) */
    tcf_u32(&hvar, 0u);  /* lsbMappingOffset */
    tcf_u32(&hvar, 0u);  /* rsbMappingOffset */
    /* ItemVariationStore (at +20) */
    tcf_u16(&hvar, 1u);
    tcf_u32(&hvar, 12u); /* variationRegionListOffset */
    tcf_u16(&hvar, 1u);  /* itemVariationDataCount */
    tcf_u32(&hvar, 28u); /* itemVariationDataOffsets[0] = 12 + 16 */
    /* VariationRegionList (16B): axisCount=1, regionCount=2 */
    tcf_u16(&hvar, 1u); tcf_u16(&hvar, 2u);
    tcf_i16(&hvar, -16384); tcf_i16(&hvar, -16384); tcf_i16(&hvar, 0);     /* region 0: opsz 8..14 */
    tcf_i16(&hvar, 0);      tcf_i16(&hvar, 16384);  tcf_i16(&hvar, 16384); /* region 1: opsz 14..72 */
    /* ItemVariationData: itemCount=2 (GID 0, GID 1), wordDeltaCount=2, regionIndexCount=2 */
    tcf_u16(&hvar, 2u); tcf_u16(&hvar, 2u); tcf_u16(&hvar, 2u);
    tcf_u16(&hvar, 0u); tcf_u16(&hvar, 1u);
    tcf_i16(&hvar, 0);    tcf_i16(&hvar, 0);   /* GID 0 (.notdef) */
    tcf_i16(&hvar, -200); tcf_i16(&hvar, 400); /* GID 1 ('A') */

    memcpy(tbls[0].tag, "HVAR", 4u);  tbls[0].data = hvar.data;    tbls[0].len = hvar.len;
    memcpy(tbls[1].tag, "OS/2", 4u);  tbls[1].data = bt.os2.data;  tbls[1].len = bt.os2.len;
    memcpy(tbls[2].tag, "cmap", 4u);  tbls[2].data = bt.cmap.data; tbls[2].len = bt.cmap.len;
    memcpy(tbls[3].tag, "fvar", 4u);  tbls[3].data = fvar.data;    tbls[3].len = fvar.len;
    memcpy(tbls[4].tag, "glyf", 4u);  tbls[4].data = bt.glyf.data; tbls[4].len = bt.glyf.len;
    memcpy(tbls[5].tag, "head", 4u);  tbls[5].data = bt.head.data; tbls[5].len = bt.head.len;
    memcpy(tbls[6].tag, "hhea", 4u);  tbls[6].data = bt.hhea.data; tbls[6].len = bt.hhea.len;
    memcpy(tbls[7].tag, "hmtx", 4u);  tbls[7].data = bt.hmtx.data; tbls[7].len = bt.hmtx.len;
    memcpy(tbls[8].tag, "loca", 4u);  tbls[8].data = bt.loca.data; tbls[8].len = bt.loca.len;
    memcpy(tbls[9].tag, "maxp", 4u);  tbls[9].data = bt.maxp.data; tbls[9].len = bt.maxp.len;
    memcpy(tbls[10].tag, "name", 4u); tbls[10].data = bt.name.data; tbls[10].len = bt.name.len;
    memcpy(tbls[11].tag, "post", 4u); tbls[11].data = bt.post.data; tbls[11].len = bt.post.len;

    base = tcf_assemble_sfnt(tbls, 12u, &base_sz);
    tcf_buf_free(&hvar);
    tcf_buf_free(&fvar);
    tcf_base_free(&bt);
    if (base == NULL) return NULL;
    if (name_id16 == NULL) {
        *out_size = base_sz;
        return base;
    }
    {
        LnvTestFontName names[2];
        names[0].name_id = 1u;
        names[0].language = FL_EN;
        names[0].text = name_id1;
        names[1].name_id = 16u;
        names[1].language = FL_EN;
        names[1].text = name_id16;
        final_ttf = lnv_test_font_renamed(base, names, 2u, 0u, out_size);
        free(base);
        return final_ttf;
    }
}

static float fl_face_a_adv_norm_(const LnvFontFace *face)
{
    hb_codepoint_t gid = 0u;
    if (face == NULL || !hb_font_get_nominal_glyph(face->hb_font, (hb_codepoint_t)'A', &gid)) return -1.0f;
    return (float)hb_font_get_glyph_h_advance(face->hb_font, gid) / (float)face->upem;
}

/* KI-2121 follow-up: automatic opsz stays enabled when the OS family matches the file's own family
 * (name ID 16, else ID 1), and locks to the OS opsz only when the OS split the file into another family. */
static void test_font_list_auto_opsz(void)
{
    FlEngine f;
    size_t sz_single = 0u, sz_typo = 0u;
    uint8_t *ttf_single = fl_build_opsz_ttf_("OpszSingle", NULL, &sz_single);
    uint8_t *ttf_typo = fl_build_opsz_ttf_("OpszTypo Display", "OpszTypo", &sz_typo);
    LnvFontSource src[2];
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    LnvTextBlob_ *blob_single = NULL, *blob_typo = NULL;
    LnvFontFace *os_same = NULL, *os_split = NULL, *typo_same = NULL, *typo_split = NULL;
    LnvFontVariation v_default, v_display, v_explicit;

    LNV_REQUIRE(ttf_single != NULL && ttf_typo != NULL);
    fl_open(&f);

    memset(src, 0, sizeof(src));
    src[0].data = ttf_single;
    src[0].data_size = sz_single;
    src[1].data = ttf_typo;
    src[1].data_size = sz_typo;
    cd.sources = src;
    cd.source_count = 2u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);

    v_default.tag = LNV_FONT_TAG('o', 'p', 's', 'z');
    v_default.value = 14.0f;
    v_display.tag = LNV_FONT_TAG('o', 'p', 's', 'z');
    v_display.value = 48.0f;
    v_explicit.tag = LNV_FONT_TAG('o', 'p', 's', 'z');
    v_explicit.value = 8.0f;

    /* 1. Single-family font where OS reports override_family == file's name ID 1 ("OpszSingle") + default opsz=14:
     *    matching at 10 DIP vs 48 DIP must still vary opsz automatically. */
    LNV_REQUIRE(lnv_text_blob_create_borrowed_(f.engine->alloc, ttf_single, sz_single, &blob_single) == LNV_OK);
    LNV_REQUIRE(lnv_text_face_create_(f.engine, blob_single, 0u, "OpszSingle", &v_default, 1u, false, &os_same) == LNV_OK);
    LNV_REQUIRE(lnv_text_face_create_(f.engine, blob_single, 0u, "OpszSingle Display", &v_display, 1u, false, &os_split) == LNV_OK);
    {
        LnvFontFace *orig0 = col->app_faces[0];
        LnvFontFace *orig1 = col->app_faces[1];
        LnvFontQuery q;
        LnvTextMatchResult_ m10, m48, mexp;
        float adv10, adv48, adv_exp;

        col->app_faces[0] = os_same;
        col->app_faces[1] = os_split;

        memset(&q, 0, sizeof(q));
        q.family = "OpszSingle";
        m10 = lnv_text_match_font_(col, &q, "en", 10.0f);
        m48 = lnv_text_match_font_(col, &q, "en", 48.0f);
        LNV_REQUIRE(m10.face != NULL && m48.face != NULL);
        adv10 = fl_face_a_adv_norm_(m10.face);
        adv48 = fl_face_a_adv_norm_(m48.face);
        LNV_CHECK(lnv_font_face_id(m10.face) != lnv_font_face_id(m48.face));
        LNV_CHECK(adv48 > adv10 + 0.25f);

        /* 2. Split-family instance ("OpszSingle Display" != "OpszSingle"): opsz locks to OS value 48 across sizes. */
        q.family = "OpszSingle Display";
        m10 = lnv_text_match_font_(col, &q, "en", 10.0f);
        m48 = lnv_text_match_font_(col, &q, "en", 48.0f);
        LNV_REQUIRE(m10.face != NULL && m48.face != NULL);
        adv10 = fl_face_a_adv_norm_(m10.face);
        adv48 = fl_face_a_adv_norm_(m48.face);
        LNV_CHECK(lnv_font_face_id(m10.face) == lnv_font_face_id(m48.face));
        LNV_CHECK(fabsf(adv48 - adv10) < 0.001f);
        LNV_CHECK(adv10 > 1.15f);

        /* Explicit query opsz still overrides a locked OS instance. */
        q.variations = &v_explicit;
        q.variation_count = 1u;
        mexp = lnv_text_match_font_(col, &q, "en", 48.0f);
        LNV_REQUIRE(mexp.face != NULL);
        adv_exp = fl_face_a_adv_norm_(mexp.face);
        LNV_CHECK(adv_exp < 0.85f);

        col->app_faces[0] = orig0;
        col->app_faces[1] = orig1;
    }

    /* 3. Name ID 16 ("OpszTypo") takes precedence over Name ID 1 ("OpszTypo Display") when checking equality. */
    LNV_REQUIRE(lnv_text_blob_create_borrowed_(f.engine->alloc, ttf_typo, sz_typo, &blob_typo) == LNV_OK);
    LNV_REQUIRE(lnv_text_face_create_(f.engine, blob_typo, 0u, "OpszTypo", &v_default, 1u, false, &typo_same) == LNV_OK);
    LNV_REQUIRE(lnv_text_face_create_(f.engine, blob_typo, 0u, "OpszTypo Display", &v_display, 1u, false, &typo_split) == LNV_OK);
    {
        LnvFontFace *orig0 = col->app_faces[0];
        LnvFontFace *orig1 = col->app_faces[1];
        LnvFontQuery q;
        LnvTextMatchResult_ m10, m48;

        col->app_faces[0] = typo_same;
        col->app_faces[1] = typo_split;

        memset(&q, 0, sizeof(q));
        q.family = "OpszTypo";
        m10 = lnv_text_match_font_(col, &q, "en", 10.0f);
        m48 = lnv_text_match_font_(col, &q, "en", 48.0f);
        LNV_REQUIRE(m10.face != NULL && m48.face != NULL);
        LNV_CHECK(fl_face_a_adv_norm_(m48.face) > fl_face_a_adv_norm_(m10.face) + 0.25f);

        q.family = "OpszTypo Display";
        m10 = lnv_text_match_font_(col, &q, "en", 10.0f);
        m48 = lnv_text_match_font_(col, &q, "en", 48.0f);
        LNV_REQUIRE(m10.face != NULL && m48.face != NULL);
        LNV_CHECK(lnv_font_face_id(m10.face) == lnv_font_face_id(m48.face));
        LNV_CHECK(fabsf(fl_face_a_adv_norm_(m48.face) - fl_face_a_adv_norm_(m10.face)) < 0.001f);

        col->app_faces[0] = orig0;
        col->app_faces[1] = orig1;
    }

    /* 4. Collection face cache keeps distinct entries when override_family differs at identical axes. */
    {
        const LnvFontFace *c_split = lnv_text_collection_cache_face_(col, blob_single, 0u, "OpszSingle Text", &v_default, 1u);
        const LnvFontFace *c_same = lnv_text_collection_cache_face_(col, blob_single, 0u, "OpszSingle", &v_default, 1u);
        LNV_REQUIRE(c_split != NULL && c_same != NULL);
        LNV_CHECK(strcmp(lnv_font_face_family(c_split), "OpszSingle Text") == 0);
        LNV_CHECK(strcmp(lnv_font_face_family(c_same), "OpszSingle") == 0);
    }

    lnv_text_face_destroy_(f.engine, os_same);
    lnv_text_face_destroy_(f.engine, os_split);
    lnv_text_face_destroy_(f.engine, typo_same);
    lnv_text_face_destroy_(f.engine, typo_split);
    lnv_text_blob_release_(blob_single);
    lnv_text_blob_release_(blob_typo);
    lnv_font_collection_release(col);
    free(ttf_single);
    free(ttf_typo);

#if defined(_WIN32)
    /* 5. Windows system fonts: Segoe UI Variable (same as file ID 16 -> auto opsz),
     *    Segoe UI Variable Display & Sitka Text (different from file ID 16 -> locked OS opsz). */
    {
        static const char sample[] = "Hamburgfonts 0123456789";
        LnvFontFamilyList *list = NULL;
        LNV_REQUIRE(lnv_font_family_list_create(lnv_text_engine_system_fonts(f.engine), "en-US", &list) == LNV_OK);

        if (fl_list_has_family_(list, "Segoe UI Variable Display")) {
            LnvTextLayout *l10 = fl_layout_ex_(f.engine, "Segoe UI Variable Display", 10.0f, NULL, 0u, sample);
            LnvTextLayout *l36 = fl_layout_ex_(f.engine, "Segoe UI Variable Display", 36.0f, NULL, 0u, sample);
            LnvGlyphRun r10, r36;
            LnvTextMetrics m10, m36;
            memset(&r10, 0, sizeof(r10));
            memset(&r36, 0, sizeof(r36));
            LNV_REQUIRE(l10 != NULL && l36 != NULL);
            LNV_REQUIRE(lnv_text_layout_run(l10, 0u, &r10) && lnv_text_layout_run(l36, 0u, &r36));
            lnv_text_layout_metrics(l10, &m10);
            lnv_text_layout_metrics(l36, &m36);
            printf("  KI-2121 Display 10->%.4f/dip (id=%u), 36->%.4f/dip (id=%u)\n",
                   m10.width / 10.0f, (unsigned)lnv_font_face_id(r10.face),
                   m36.width / 36.0f, (unsigned)lnv_font_face_id(r36.face));
            LNV_CHECK(lnv_font_face_id(r10.face) == lnv_font_face_id(r36.face));
            LNV_CHECK(fabsf((m36.width / 36.0f) - (m10.width / 10.0f)) < 0.02f);

            /* Also exercise SegUIVar.ttf under its own family name "Segoe UI Variable" (same as name ID 16):
             * even with OS-supplied default opsz=10.5, auto opsz must differ across 8 DIP vs 36 DIP. */
            {
                LnvFontCollection *seg_col = NULL;
                LnvFontCollectionDesc scd = lnv_font_collection_desc_default();
                LnvFontSource ssrc;
                LnvFontFace *seg_os = NULL;
                LnvFontVariation seg_vars[2];
                memset(&ssrc, 0, sizeof(ssrc));
                ssrc.data = r10.face->blob->data;
                ssrc.data_size = r10.face->blob->size;
                scd.sources = &ssrc;
                scd.source_count = 1u;
                scd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
                LNV_REQUIRE(lnv_font_collection_create(f.engine, &scd, &seg_col) == LNV_OK);
                seg_vars[0].tag = LNV_FONT_TAG('w', 'g', 'h', 't');
                seg_vars[0].value = 400.0f;
                seg_vars[1].tag = LNV_FONT_TAG('o', 'p', 's', 'z');
                seg_vars[1].value = 10.5f;
                LNV_REQUIRE(lnv_text_face_create_(f.engine, r10.face->blob, r10.face->face_index,
                                                  "Segoe UI Variable", seg_vars, 2u, false, &seg_os) == LNV_OK);
                {
                    LnvFontFace *orig0 = seg_col->app_faces[0];
                    LnvFontQuery q;
                    LnvTextMatchResult_ s8, s36;
                    seg_col->app_faces[0] = seg_os;
                    memset(&q, 0, sizeof(q));
                    q.family = "Segoe UI Variable";
                    s8 = lnv_text_match_font_(seg_col, &q, "en", 8.0f);
                    s36 = lnv_text_match_font_(seg_col, &q, "en", 36.0f);
                    LNV_REQUIRE(s8.face != NULL && s36.face != NULL);
                    LNV_CHECK(lnv_font_face_id(s8.face) != lnv_font_face_id(s36.face));
                    seg_col->app_faces[0] = orig0;
                }
                lnv_text_face_destroy_(f.engine, seg_os);
                lnv_font_collection_release(seg_col);
            }
            lnv_text_layout_destroy(l10);
            lnv_text_layout_destroy(l36);
        }

        if (fl_list_has_family_(list, "Segoe UI Variable")) {
            LnvTextLayout *l8 = fl_layout_ex_(f.engine, "Segoe UI Variable", 8.0f, NULL, 0u, sample);
            LnvTextLayout *l36 = fl_layout_ex_(f.engine, "Segoe UI Variable", 36.0f, NULL, 0u, sample);
            LnvGlyphRun r8, r36;
            LnvTextMetrics m8, m36;
            memset(&r8, 0, sizeof(r8));
            memset(&r36, 0, sizeof(r36));
            LNV_REQUIRE(l8 != NULL && l36 != NULL);
            LNV_REQUIRE(lnv_text_layout_run(l8, 0u, &r8) && lnv_text_layout_run(l36, 0u, &r36));
            lnv_text_layout_metrics(l8, &m8);
            lnv_text_layout_metrics(l36, &m36);
            printf("  KI-2121 Segoe UI Variable 8->%.4f/dip (id=%u), 36->%.4f/dip (id=%u)\n",
                   m8.width / 8.0f, (unsigned)lnv_font_face_id(r8.face),
                   m36.width / 36.0f, (unsigned)lnv_font_face_id(r36.face));
            LNV_CHECK(lnv_font_face_id(r8.face) != lnv_font_face_id(r36.face));
            LNV_CHECK(fabsf((m36.width / 36.0f) - (m8.width / 8.0f)) > 0.05f);
            lnv_text_layout_destroy(l8);
            lnv_text_layout_destroy(l36);
        }

        if (fl_list_has_family_(list, "Sitka Text")) {
            LnvTextLayout *l10 = fl_layout_ex_(f.engine, "Sitka Text", 10.0f, NULL, 0u, sample);
            LnvTextLayout *l36 = fl_layout_ex_(f.engine, "Sitka Text", 36.0f, NULL, 0u, sample);
            LnvGlyphRun r10, r36;
            LnvTextMetrics m10, m36;
            memset(&r10, 0, sizeof(r10));
            memset(&r36, 0, sizeof(r36));
            LNV_REQUIRE(l10 != NULL && l36 != NULL);
            LNV_REQUIRE(lnv_text_layout_run(l10, 0u, &r10) && lnv_text_layout_run(l36, 0u, &r36));
            lnv_text_layout_metrics(l10, &m10);
            lnv_text_layout_metrics(l36, &m36);
            printf("  KI-2121 Sitka Text 10->%.4f/dip (id=%u), 36->%.4f/dip (id=%u)\n",
                   m10.width / 10.0f, (unsigned)lnv_font_face_id(r10.face),
                   m36.width / 36.0f, (unsigned)lnv_font_face_id(r36.face));
            LNV_CHECK(lnv_font_face_id(r10.face) == lnv_font_face_id(r36.face));
            LNV_CHECK(fabsf((m36.width / 36.0f) - (m10.width / 10.0f)) < 0.02f);
            lnv_text_layout_destroy(l10);
            lnv_text_layout_destroy(l36);
        }

        lnv_font_family_list_destroy(list);
    }
#endif
    fl_close(&f);
}

/* KI-2113 #2: system fonts from %WINDIR%\Fonts (Windows) or non-user-writable paths (POSIX) are memory-mapped,
 * unmapped cleanly on release, while app memory fonts remain unmapped. */
static void test_font_list_mapped_system_fonts(void)
{
    FlEngine f;
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *lay = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc cd = lnv_font_collection_desc_default();
    LnvFontCollection *col = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_sz = 0u;
    uint64_t before_mapped, after_app, after_sys;

    fl_open(&f);
    before_mapped = lnv_text_mapped_bytes_();

    /* App font loaded from memory must NOT be memory-mapped. */
    ttf = lnv_build_synth_multiscript_ttf("AppMemFont", &ttf_sz);
    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = ttf_sz;
    cd.sources = &src;
    cd.source_count = 1u;
    cd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f.engine, &cd, &col) == LNV_OK);
    after_app = lnv_text_mapped_bytes_();
    LNV_CHECK_EQ_U64(after_app, before_mapped);
    lnv_font_collection_release(col);
    free(ttf);

    /* Shaping with the default system font must map system font files (Windows %WINDIR%\Fonts;
     * non-writable system fonts on Linux/macOS/Android) and release the mapping on engine destroy. */
    memset(&st, 0, sizeof(st));
    st.size = 16.0f;
    ld.text = "Hello Lunivect";
    ld.text_len = strlen(ld.text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_REQUIRE(lnv_text_layout_create(f.engine, &ld, &lay) == LNV_OK);
    after_sys = lnv_text_mapped_bytes_();
#if defined(_WIN32) || defined(__APPLE__)
    LNV_CHECK(after_sys > before_mapped);
#elif defined(__ANDROID__)
    /* Nothing is mapped for root, who can write every file. An app never is; adb on a rooted phone can be. */
    if (geteuid() == 0) {
        LNV_CHECK_EQ_U64(after_sys, before_mapped);
    } else {
        LNV_CHECK(after_sys > before_mapped);
    }
#else
    /* Linux CI may run as root or without non-writable system fonts; still check zero leak on close. */
    LNV_UNUSED(after_sys);
#endif
    lnv_text_layout_destroy(lay);

    /* fl_close asserts st.live_bytes + lnv_text_mapped_bytes_() == 0. */
    fl_close(&f);
    LNV_CHECK_EQ_U64(lnv_text_mapped_bytes_(), 0u);
}

LNV_TEST_SUITE(text_font_list) = {
    {"text.font_list.app_fonts", test_font_list_app_fonts},
    {"text.font_list.names_outside", test_font_list_names_outside},
    {"text.font_list.long_names", test_font_list_long_names},
    {"text.font_list.oom", test_font_list_oom},
    {"text.font_list.symbol_fonts", test_font_list_symbol_fonts},
    {"text.font_list.android_table", test_font_list_android_table},
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_FONTCONFIG)
    {"text.font_list.fontconfig", test_font_list_fontconfig},
#endif
    {"text.font_list.system", test_font_list_system},
    {"text.font_list.own_system_fonts", test_font_list_own_system_fonts},
    {"text.font_list.release_elsewhere", test_font_list_release_elsewhere},
    {"text.font_list.threads", test_font_list_threads},
    {"text.font_list.empty_local_name", test_font_list_empty_local_name},
    {"text.font_list.lang_extension_subtags", test_font_list_lang_extension_subtags},
    {"text.font_list.lang_script_and_region", test_font_list_lang_script_and_region},
    {"text.font_list.win_variable_families", test_font_list_win_variable_families},
    {"text.font_list.auto_opsz", test_font_list_auto_opsz},
    {"text.font_list.mapped_system_fonts", test_font_list_mapped_system_fonts},
};
LNV_TEST_SUITE_COUNT(text_font_list);
