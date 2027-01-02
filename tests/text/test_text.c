/*
 * Lunivect Text tests - engine, font collections, CSS matching, metrics, fallback cache,
 * platform font discovery (DirectWrite / fontconfig), concurrency and UAX #29 boundaries.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/text.h"
#if !defined(__ANDROID__)
#  define LNV_TEXT_ANDROID_HELPERS_TEST 1
#endif
#include "text_internal.h"
#include "test_color_fonts.h"
#include "test_feature_font.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Procedural minimal valid TrueType (.ttf) builder for deterministic tests ---------------- */

typedef struct TestFontSpec {
    const char *family;
    uint16_t weight;
    uint16_t width_class;
    bool italic;
    bool oblique;
    bool use_typo_metrics;
    int16_t hhea_asc, hhea_desc, hhea_gap;
    int16_t typo_asc, typo_desc, typo_gap;
    uint16_t cp_start, cp_end; /* inclusive BMP range mapped to glyphs 1..N */
} TestFontSpec;

static void w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t sfnt_checksum(const uint8_t *data, size_t len)
{
    uint32_t sum = 0u;
    size_t i;
    for (i = 0u; i + 3u < len; i += 4u) {
        sum += ((uint32_t)data[i] << 24) | ((uint32_t)data[i + 1u] << 16) |
               ((uint32_t)data[i + 2u] << 8) | (uint32_t)data[i + 3u];
    }
    if (i < len) {
        uint8_t tail[4] = {0, 0, 0, 0};
        memcpy(tail, data + i, len - i);
        sum += ((uint32_t)tail[0] << 24) | ((uint32_t)tail[1] << 16) |
               ((uint32_t)tail[2] << 8) | (uint32_t)tail[3];
    }
    return sum;
}

/* Build a valid minimal TrueType font in memory; caller frees returned buffer with free(). */
static uint8_t *build_test_ttf(const TestFontSpec *s, size_t *out_size)
{
    /* 10 tables in strict ascending tag order: OS/2, cmap, glyf, head, hhea, hmtx, loca, maxp, name, post */
    static const char *tags[10] = {"OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name", "post"};
    uint16_t num_glyphs = (uint16_t)(1u + (s->cp_end - s->cp_start + 1u));
    uint8_t t_os2[96];
    uint8_t t_cmap[44];
    uint8_t t_glyf[4] = {0, 0, 0, 0};
    uint8_t t_head[54];
    uint8_t t_hhea[36];
    uint8_t *t_hmtx;
    uint8_t *t_loca;
    uint8_t t_maxp[32];
    uint8_t t_name[256];
    uint8_t t_post[32];
    const uint8_t *tbls[10];
    size_t lens[10];
    size_t fam_len = strlen(s->family);
    size_t name_len;
    size_t total, pos, i;
    uint8_t *buf;

    memset(t_os2, 0, sizeof(t_os2));
    w16(t_os2 + 0, 4u);                                    /* version 4 */
    w16(t_os2 + 2, 500u);                                  /* xAvgCharWidth */
    w16(t_os2 + 4, s->weight);                             /* usWeightClass */
    w16(t_os2 + 6, s->width_class ? s->width_class : 5u);  /* usWidthClass */
    w16(t_os2 + 26, 50u);                                  /* yStrikeoutSize */
    w16(t_os2 + 28, 300u);                                 /* yStrikeoutPosition */
    {
        uint16_t fs = 0u;
        if (s->italic) fs |= 0x0001u;
        if (s->oblique) fs |= 0x0200u;
        if (s->weight >= 700u) fs |= 0x0020u;
        if (!s->italic && !s->oblique && s->weight < 700u) fs |= 0x0040u;
        if (s->use_typo_metrics) fs |= 0x0080u;
        w16(t_os2 + 62, fs);
    }
    w16(t_os2 + 64, s->cp_start);
    w16(t_os2 + 66, s->cp_end);
    w16(t_os2 + 68, (uint16_t)s->typo_asc);
    w16(t_os2 + 70, (uint16_t)s->typo_desc);
    w16(t_os2 + 72, (uint16_t)s->typo_gap);
    w16(t_os2 + 74, (uint16_t)(s->hhea_asc > 0 ? s->hhea_asc : 800));
    w16(t_os2 + 76, (uint16_t)(s->hhea_desc < 0 ? -s->hhea_desc : 200));
    w16(t_os2 + 86, 520u);                                 /* sxHeight */
    w16(t_os2 + 88, 720u);                                 /* sCapHeight */

    /* cmap format 4 with 2 segments: [cp_start..cp_end] -> glyph 1..N, plus sentinel 0xFFFF */
    memset(t_cmap, 0, sizeof(t_cmap));
    w16(t_cmap + 0, 0u);                                   /* version */
    w16(t_cmap + 2, 1u);                                   /* numTables */
    w16(t_cmap + 4, 3u);                                   /* platformID = Windows */
    w16(t_cmap + 6, 1u);                                   /* encodingID = Unicode BMP */
    w32(t_cmap + 8, 12u);                                  /* offset to subtable */
    w16(t_cmap + 12, 4u);                                  /* format 4 */
    w16(t_cmap + 14, 32u);                                 /* length */
    w16(t_cmap + 16, 0u);                                  /* language */
    w16(t_cmap + 18, 4u);                                  /* segCountX2 = 2 * 2 */
    w16(t_cmap + 20, 4u);                                  /* searchRange */
    w16(t_cmap + 22, 1u);                                  /* entrySelector */
    w16(t_cmap + 24, 0u);                                  /* rangeShift */
    w16(t_cmap + 26, s->cp_end);                           /* endCode[0] */
    w16(t_cmap + 28, 0xFFFFu);                             /* endCode[1] */
    w16(t_cmap + 30, 0u);                                  /* reservedPad */
    w16(t_cmap + 32, s->cp_start);                         /* startCode[0] */
    w16(t_cmap + 34, 0xFFFFu);                             /* startCode[1] */
    w16(t_cmap + 36, (uint16_t)(1 - (int)s->cp_start));    /* idDelta[0] */
    w16(t_cmap + 38, 1u);                                  /* idDelta[1] */
    w16(t_cmap + 40, 0u);                                  /* idRangeOffset[0] */
    w16(t_cmap + 42, 0u);                                  /* idRangeOffset[1] */

    memset(t_head, 0, sizeof(t_head));
    w32(t_head + 0, 0x00010000u);                          /* major/minor */
    w32(t_head + 12, 0x5F0F3CF5u);                         /* magicNumber */
    w16(t_head + 16, 0x000Bu);                             /* flags */
    w16(t_head + 18, 1000u);                               /* unitsPerEm */
    w16(t_head + 40, 600u);                                /* xMax */
    w16(t_head + 42, 800u);                                /* yMax */
    w16(t_head + 44, (uint16_t)((s->weight >= 700u ? 1u : 0u) | (s->italic ? 2u : 0u)));
    w16(t_head + 46, 8u);                                  /* lowestRecPPEM */
    w16(t_head + 48, 2u);                                  /* fontDirectionHint */
    w16(t_head + 50, 0u);                                  /* indexToLocFormat = short */

    memset(t_hhea, 0, sizeof(t_hhea));
    w32(t_hhea + 0, 0x00010000u);
    w16(t_hhea + 4, (uint16_t)s->hhea_asc);
    w16(t_hhea + 6, (uint16_t)s->hhea_desc);
    w16(t_hhea + 8, (uint16_t)s->hhea_gap);
    w16(t_hhea + 10, 600u);                                /* advanceWidthMax */
    w16(t_hhea + 34, num_glyphs);                          /* numberOfHMetrics */

    t_hmtx = (uint8_t *)calloc((size_t)num_glyphs, 4u);
    for (i = 0u; i < num_glyphs; ++i) {
        w16(t_hmtx + i * 4u, 600u);
        w16(t_hmtx + i * 4u + 2u, 50u);
    }
    t_loca = (uint8_t *)calloc((size_t)num_glyphs + 1u, 2u); /* all empty glyphs at offset 0 */

    memset(t_maxp, 0, sizeof(t_maxp));
    w32(t_maxp + 0, 0x00010000u);
    w16(t_maxp + 4, num_glyphs);

    memset(t_name, 0, sizeof(t_name));
    if (fam_len > 60u) fam_len = 60u;
    w16(t_name + 0, 0u);                                   /* format */
    w16(t_name + 2, 1u);                                   /* count */
    w16(t_name + 4, 18u);                                  /* stringOffset */
    w16(t_name + 6, 3u);                                   /* platformID = Windows */
    w16(t_name + 8, 1u);                                   /* encodingID = Unicode BMP */
    w16(t_name + 10, 0x0409u);                             /* en-US */
    w16(t_name + 12, 1u);                                  /* nameID = Font Family */
    w16(t_name + 14, (uint16_t)(fam_len * 2u));
    w16(t_name + 16, 0u);
    for (i = 0u; i < fam_len; ++i) {
        w16(t_name + 18u + i * 2u, (uint16_t)(unsigned char)s->family[i]);
    }
    name_len = 18u + fam_len * 2u;

    memset(t_post, 0, sizeof(t_post));
    w32(t_post + 0, 0x00030000u);                          /* format 3.0 */
    w16(t_post + 8, (uint16_t)(int16_t)-100);              /* underlinePosition */
    w16(t_post + 10, 60u);                                 /* underlineThickness */

    tbls[0] = t_os2;  lens[0] = sizeof(t_os2);
    tbls[1] = t_cmap; lens[1] = sizeof(t_cmap);
    tbls[2] = t_glyf; lens[2] = sizeof(t_glyf);
    tbls[3] = t_head; lens[3] = sizeof(t_head);
    tbls[4] = t_hhea; lens[4] = sizeof(t_hhea);
    tbls[5] = t_hmtx; lens[5] = (size_t)num_glyphs * 4u;
    tbls[6] = t_loca; lens[6] = ((size_t)num_glyphs + 1u) * 2u;
    tbls[7] = t_maxp; lens[7] = sizeof(t_maxp);
    tbls[8] = t_name; lens[8] = name_len;
    tbls[9] = t_post; lens[9] = sizeof(t_post);

    total = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) total += (lens[i] + 3u) & ~3u;
    buf = (uint8_t *)calloc(total, 1u);

    w32(buf + 0, 0x00010000u);
    w16(buf + 4, 10u);
    w16(buf + 6, 128u);
    w16(buf + 8, 3u);
    w16(buf + 10, 32u);

    pos = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) {
        uint8_t *rec = buf + 12u + i * 16u;
        memcpy(rec, tags[i], 4u);
        w32(rec + 4, sfnt_checksum(tbls[i], lens[i]));
        w32(rec + 8, (uint32_t)pos);
        w32(rec + 12, (uint32_t)lens[i]);
        memcpy(buf + pos, tbls[i], lens[i]);
        pos += (lens[i] + 3u) & ~3u;
    }

    free(t_hmtx);
    free(t_loca);
    *out_size = total;
    return buf;
}

/* ---- 1. Engine & collection validation, error paths & leak check ----------------------------- */

static void test_engine_validate(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvTextEngineDesc ed;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvAllocStats st;
    static const unsigned char garbage[64] = {0xDE, 0xAD, 0xBE, 0xEF, 1, 2, 3, 4};

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Forward-compatible desc->size check (API §2.1: LNV_DESC_HAS) */
    memset(&ed, 0, sizeof(ed));
    ed.size = 4u;
    LNV_CHECK_EQ_INT(lnv_text_engine_create(ctx, &ed, &eng), LNV_ERR_INVALID_ARGUMENT);
    ed.size = (uint32_t)sizeof(ed) + 32u;
    ed.flags = 0x80u;
    LNV_CHECK_EQ_INT(lnv_text_engine_create(ctx, &ed, &eng), LNV_ERR_INVALID_ARGUMENT);
    ed.flags = 0u;
    LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);
    LNV_CHECK(lnv_text_engine_system_fonts(eng) != NULL);

    /* Collection validation */
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = 4u;
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_ERR_INVALID_ARGUMENT);
    fcd.size = (uint32_t)sizeof(fcd) + 32u;
    fcd.flags = 0x40u;
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_ERR_INVALID_ARGUMENT);
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    fcd.source_count = 1u;
    fcd.sources = NULL;
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_ERR_INVALID_ARGUMENT);

    /* Corrupt blob -> LNV_ERR_INVALID_DATA */
    memset(&src, 0, sizeof(src));
    src.data = garbage;
    src.data_size = sizeof(garbage);
    fcd.sources = &src;
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_ERR_INVALID_DATA);

    /* Oversized blob -> LNV_ERR_LIMIT_EXCEEDED */
    src.data_size = (size_t)LNV_TEXT_MAX_FONT_BYTES + 1u;
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_ERR_LIMIT_EXCEEDED);

    /* Missing file -> LNV_ERR_IO */
    memset(&src, 0, sizeof(src));
    src.path = "this_font_file_does_not_exist_12345.ttf";
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_ERR_IO);

    /* Both path and data set -> LNV_ERR_INVALID_ARGUMENT */
    src.data = garbage;
    src.data_size = sizeof(garbage);
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_ERR_INVALID_ARGUMENT);

    /* Empty NO_SYSTEM collection succeeds */
    fcd.sources = NULL;
    fcd.source_count = 0u;
    LNV_CHECK_EQ_INT(lnv_font_collection_create(eng, &fcd, &col), LNV_OK);
    LNV_CHECK(col != NULL);
    lnv_font_collection_retain(col);
    lnv_font_collection_release(col);
    lnv_font_collection_release(col);

    /* NULL queries are safe */
    LNV_CHECK_EQ_INT(lnv_font_face_id(NULL), 0u);
    LNV_CHECK(strcmp(lnv_font_face_family(NULL), "") == 0);
    {
        LnvFontMetrics fm;
        lnv_font_face_metrics(NULL, 16.0f, &fm);
        LNV_CHECK_NEAR(fm.ascent, 0.0f, 1e-6);
    }

    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);

    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(st.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 2. App fonts, CSS matching, synthesis, metrics (hhea vs OS/2 typo) & fallback cache ----- */

static void test_app_fonts_matching_metrics(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvTextEngineDesc ed;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource srcs[4];
    TestFontSpec sp_reg = {"TestSans", 400, 5, false, false, false, 800, -200, 100, 900, -150, 50, 'A', 'Z'};
    TestFontSpec sp_bold = {"TestSans", 700, 5, false, false, true,  800, -200, 100, 900, -150, 50, 'A', 'Z'};
    TestFontSpec sp_ital = {"TestSans", 400, 5, true,  false, false, 800, -200, 100, 900, -150, 50, 'A', 'Z'};
    TestFontSpec sp_cjk  = {"TestCJK",  400, 5, false, false, false, 880, -120, 0,   880, -120, 0,  0x4E00, 0x4E10};
    uint8_t *blobs[4];
    size_t sizes[4];
    LnvFontQuery q;
    LnvTextMatchResult_ m_reg, m_bold, m_ital, m_synth, m_fb, m_miss;
    LnvFontMetrics fm;
    uint32_t i;
    LnvAllocStats st;

    blobs[0] = build_test_ttf(&sp_reg, &sizes[0]);
    blobs[1] = build_test_ttf(&sp_bold, &sizes[1]);
    blobs[2] = build_test_ttf(&sp_ital, &sizes[2]);
    blobs[3] = build_test_ttf(&sp_cjk, &sizes[3]);

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    memset(&ed, 0, sizeof(ed));
    ed.size = (uint32_t)sizeof(ed);
    ed.fallback_cache_entries = 16u; /* small cache to exercise LRU eviction */
    LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);

    memset(srcs, 0, sizeof(srcs));
    for (i = 0u; i < 4u; ++i) {
        srcs[i].data = blobs[i];
        srcs[i].data_size = sizes[i];
    }
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = srcs;
    fcd.source_count = 4u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    /* CSS family list with quoted name + case-insensitive match */
    memset(&q, 0, sizeof(q));
    q.family = "NoSuchFont, \"testsans\", sans-serif";
    q.weight = 400u;
    m_reg = lnv_text_match_font_(col, &q, "en", 20.0f);
    LNV_REQUIRE(m_reg.face != NULL);
    LNV_CHECK(strcmp(lnv_font_face_family(m_reg.face), "TestSans") == 0);
    LNV_CHECK_EQ_INT(m_reg.synthesis, 0u);
    LNV_CHECK(lnv_font_face_id(m_reg.face) != 0u);

    /* Bold face */
    q.weight = 700u;
    m_bold = lnv_text_match_font_(col, &q, "en", 20.0f);
    LNV_REQUIRE(m_bold.face != NULL);
    LNV_CHECK(lnv_font_face_id(m_bold.face) != lnv_font_face_id(m_reg.face));
    LNV_CHECK_EQ_INT(m_bold.synthesis, 0u);

    /* Italic face */
    q.weight = 400u;
    q.style = LNV_FONT_STYLE_ITALIC;
    m_ital = lnv_text_match_font_(col, &q, "en", 20.0f);
    LNV_REQUIRE(m_ital.face != NULL);
    LNV_CHECK(lnv_font_face_id(m_ital.face) != lnv_font_face_id(m_reg.face));
    LNV_CHECK_EQ_INT(m_ital.synthesis, 0u);

    /* Bold + Italic when only Regular Italic exists -> matches Italic + SYNTHETIC_BOLD */
    q.weight = 700u;
    q.style = LNV_FONT_STYLE_ITALIC;
    m_synth = lnv_text_match_font_(col, &q, "en", 20.0f);
    LNV_REQUIRE(m_synth.face != NULL);
    LNV_CHECK_EQ_INT(lnv_font_face_id(m_synth.face), lnv_font_face_id(m_ital.face));
    LNV_CHECK((m_synth.synthesis & LNV_FONT_SYNTHETIC_BOLD) != 0u);

    /* Metrics: Regular uses hhea (800/-200/100 @ 1000 upem -> 16/4/2 at size 20) */
    lnv_font_face_metrics(m_reg.face, 20.0f, &fm);
    LNV_CHECK_NEAR(fm.ascent, 16.0f, 1e-4);
    LNV_CHECK_NEAR(fm.descent, 4.0f, 1e-4);
    LNV_CHECK_NEAR(fm.line_gap, 2.0f, 1e-4);
    LNV_CHECK_NEAR(fm.underline_position, -2.0f, 1e-4);
    LNV_CHECK_NEAR(fm.underline_thickness, 1.2f, 1e-4);
    LNV_CHECK_NEAR(fm.strikeout_position, 6.0f, 1e-4);
    LNV_CHECK_NEAR(fm.strikeout_thickness, 1.0f, 1e-4);
    LNV_CHECK_NEAR(fm.x_height, 10.4f, 1e-4);
    LNV_CHECK_NEAR(fm.cap_height, 14.4f, 1e-4);

    /* Metrics: Bold has USE_TYPO_METRICS=true -> OS/2 typo (900/-150/50 -> 18/3/1 at size 20) */
    lnv_font_face_metrics(m_bold.face, 20.0f, &fm);
    LNV_CHECK_NEAR(fm.ascent, 18.0f, 1e-4);
    LNV_CHECK_NEAR(fm.descent, 3.0f, 1e-4);
    LNV_CHECK_NEAR(fm.line_gap, 1.0f, 1e-4);

    /* Per-cluster fallback + LRU eviction (capacity = 16, probe 32 distinct codepoints) */
    q.weight = 400u;
    q.style = LNV_FONT_STYLE_NORMAL;
    {
        uint32_t cp_cjk = 0x4E00u;
        uint32_t cp_miss = 0x9999u;
        m_fb = lnv_text_resolve_cluster_font_(col, &q, "zh-Hans", 16.0f, &cp_cjk, 1u);
        LNV_REQUIRE(m_fb.face != NULL);
        LNV_CHECK(strcmp(lnv_font_face_family(m_fb.face), "TestCJK") == 0);

        m_miss = lnv_text_resolve_cluster_font_(col, &q, "zh-Hans", 16.0f, &cp_miss, 1u);
        LNV_CHECK(m_miss.face == NULL);

        for (i = 0u; i < 26u; ++i) {
            uint32_t cp = (uint32_t)('A' + i);
            LnvTextMatchResult_ r = lnv_text_resolve_cluster_font_(col, &q, "en", 16.0f, &cp, 1u);
            LNV_REQUIRE(r.face != NULL);
            LNV_CHECK_EQ_INT(lnv_font_face_id(r.face), lnv_font_face_id(m_reg.face));
        }
        /* Re-query after LRU eviction still returns TestCJK */
        m_fb = lnv_text_resolve_cluster_font_(col, &q, "zh-Hans", 16.0f, &cp_cjk, 1u);
        LNV_REQUIRE(m_fb.face != NULL);
        LNV_CHECK(strcmp(lnv_font_face_family(m_fb.face), "TestCJK") == 0);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);

    for (i = 0u; i < 4u; ++i) free(blobs[i]);

    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(st.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 3. Multi-threaded retain/release + concurrent fallback cache (TSan verified) ------------ */

typedef struct WorkerArgs {
    LnvFontCollection *col;
    uint32_t expected_latin_id;
    uint32_t expected_cjk_id;
    int errors;
} WorkerArgs;

static void text_worker_fn(void *user)
{
    WorkerArgs *a = (WorkerArgs *)user;
    LnvFontQuery q;
    uint32_t iter;
    memset(&q, 0, sizeof(q));
    q.family = "ConcSans";
    q.weight = 400u;

    for (iter = 0u; iter < 400u; ++iter) {
        uint32_t cp_lat = (uint32_t)('A' + (iter % 26u));
        uint32_t cp_cjk = 0x4E00u + (iter % 16u);
        LnvTextMatchResult_ r1, r2;
        LnvFontMetrics fm;

        lnv_font_collection_retain(a->col);
        r1 = lnv_text_resolve_cluster_font_(a->col, &q, "en", 16.0f, &cp_lat, 1u);
        r2 = lnv_text_resolve_cluster_font_(a->col, &q, "zh-Hans", 16.0f, &cp_cjk, 1u);
        if (r1.face == NULL || lnv_font_face_id(r1.face) != a->expected_latin_id) a->errors++;
        if (r2.face == NULL || lnv_font_face_id(r2.face) != a->expected_cjk_id) a->errors++;
        if (r1.face != NULL) {
            lnv_font_face_metrics(r1.face, 16.0f, &fm);
            if (fabsf(fm.ascent - 12.8f) > 1e-3f) a->errors++;
        }
        (void)lnv_text_next_grapheme("e\xCC\x81x", 4u, 0u);
        (void)lnv_text_next_word("hello world", 11u, 0u, "en");
        lnv_font_collection_release(a->col);
    }
}

static void test_concurrent_matching_and_refcount(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvTextEngineDesc ed;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource srcs[2];
    TestFontSpec sp_lat = {"ConcSans", 400, 5, false, false, false, 800, -200, 0, 800, -200, 0, 'A', 'Z'};
    TestFontSpec sp_cjk = {"ConcCJK",  400, 5, false, false, false, 850, -150, 0, 850, -150, 0, 0x4E00, 0x4E10};
    uint8_t *b0, *b1;
    size_t s0, s1;
    LnvFontQuery q;
    LnvTextMatchResult_ m0, m1;
    uint32_t cp_lat = 'A', cp_cjk = 0x4E00u;
    LnvThread *threads[4] = {NULL, NULL, NULL, NULL};
    WorkerArgs args[4];
    int i;

    b0 = build_test_ttf(&sp_lat, &s0);
    b1 = build_test_ttf(&sp_cjk, &s1);

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    memset(&ed, 0, sizeof(ed));
    ed.size = (uint32_t)sizeof(ed);
    ed.fallback_cache_entries = 16u; /* force heavy concurrent LRU churn under TSan */
    LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);

    memset(srcs, 0, sizeof(srcs));
    srcs[0].data = b0; srcs[0].data_size = s0;
    srcs[1].data = b1; srcs[1].data_size = s1;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = srcs;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&q, 0, sizeof(q));
    q.family = "ConcSans";
    m0 = lnv_text_resolve_cluster_font_(col, &q, "en", 16.0f, &cp_lat, 1u);
    m1 = lnv_text_resolve_cluster_font_(col, &q, "zh-Hans", 16.0f, &cp_cjk, 1u);
    LNV_REQUIRE(m0.face != NULL && m1.face != NULL);

    for (i = 0; i < 4; ++i) {
        args[i].col = col;
        args[i].expected_latin_id = lnv_font_face_id(m0.face);
        args[i].expected_cjk_id = lnv_font_face_id(m1.face);
        args[i].errors = 0;
        LNV_REQUIRE(lnv_thread_create(NULL, text_worker_fn, &args[i], "text_worker", &threads[i]) == LNV_OK);
    }
    for (i = 0; i < 4; ++i) {
        lnv_thread_join(threads[i]);
        LNV_CHECK_EQ_INT(args[i].errors, 0);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(b0);
    free(b1);
}

/* ---- 4. System fonts, Han unification & OS SA-script line breaking --------------------------- */

#if defined(_WIN32) || defined(__APPLE__)
typedef struct SysFontWorkerArgs {
    LnvTextEngine *eng;
    LnvAtomicU32 *failures;
} SysFontWorkerArgs;

static void sys_font_worker_fn(void *arg)
{
    SysFontWorkerArgs *a = (SysFontWorkerArgs *)arg;
    static const char *const k_samples[] = {
        "Hello Lunivect 1.0",
        "\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C", /* 你好世界 */
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88", /* 日本語テスト */
        "\xEC\x95\x88\xEB\x85\x95\xED\x95\x98\xEC\x84\xB8\xEC\x9A\x94", /* 안녕하세요 */
        "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7", /* مرحبا */
        "\xE0\xB8\xA0\xE0\xB8\xB2\xE0\xB8\xA9\xE0\xB8\xB2\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2", /* ภาษาไทย */
    };
    static const char *const k_langs[] = {"en", "zh-Hans", "ja", "ko", "ar", "th"};
    int iter;
    size_t si;

    for (iter = 0; iter < 6; ++iter) {
        for (si = 0u; si < sizeof(k_samples) / sizeof(k_samples[0]); ++si) {
            LnvTextLayout *ly = NULL;
            LnvTextStyle st;
            LnvTextLayoutDesc ld;
            LnvTextMetrics tm;
            memset(&st, 0, sizeof(st));
            st.font.family = "system-ui";
            st.size = 16.0f;
            st.lang = k_langs[si];
            st.color = lnv_color8(255u, 255u, 255u, 255u);
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = NULL;
            ld.text = k_samples[si];
            ld.text_len = strlen(k_samples[si]);
            ld.styles = &st;
            ld.style_count = 1u;
            ld.max_width = 120.0f;
            ld.wrap = LNV_TEXT_WRAP_WORD;
            if (lnv_text_layout_create(a->eng, &ld, &ly) != LNV_OK) {
                lnv_atomic_fetch_add_u32(a->failures, 1u, LNV_ORDER_RELAXED);
                continue;
            }
            lnv_text_layout_metrics(ly, &tm);
            if (tm.missing_glyphs != 0u || tm.line_count == 0u) {
                lnv_atomic_fetch_add_u32(a->failures, 1u, LNV_ORDER_RELAXED);
            }
            lnv_text_layout_destroy(ly);
        }
    }
}
#endif

#if defined(_WIN32) || defined(__APPLE__)
/* A glyph that has been found has to be seen, too: on iOS the outlines of the Chinese font are in a format of its own (KI-2260). */
static void check_drawn(LnvTextEngine *eng, const LnvTextLayout *ly, const char *label)
{
    uint32_t r, g, seen = 0u;
    for (r = 0u; r < ly->run_count; ++r) {
        const LnvGlyphRun *run = &ly->runs[r].pub;
        for (g = 0u; g < run->glyph_count; ++g) {
            LnvGlyphRasterDesc rd;
            LnvGlyphBitmap bm;
            LnvPathData path;
            LnvResult res;
            uint32_t i, top = 0u;
            memset(&rd, 0, sizeof(rd));
            rd.size = (uint32_t)sizeof(rd);
            rd.size_px = 36.0f;
            rd.mode = LNV_GLYPH_RASTER_COLOR;
            res = lnv_text_rasterize_glyph(eng, run->face, run->glyphs[g], &rd, &bm);
            if (res != LNV_OK) {
                lnv_test_failf(__FILE__, __LINE__, "script '%s', '%s': glyph %u is not drawn: %s", label, lnv_font_face_family(run->face),
                               (unsigned)run->glyphs[g], lnv_result_name(res));
                continue;
            }
            for (i = 0u; i < bm.pitch * bm.height; ++i) top = bm.pixels[i] > top ? bm.pixels[i] : top;
            if (top < 200u) continue;
            seen++;
            LNV_CHECK(bm.width >= 2u && bm.width <= 80u && bm.height >= 2u && bm.height <= 80u && bm.left > -20 && bm.left < 20 && bm.top > -20 && bm.top <= 60);
            if (bm.format != LNV_GLYPH_BITMAP_A8) continue;
            /* What is stroked and warped is the same shape. */
            LNV_CHECK_OK(lnv_text_glyph_outline(eng, run->face, run->glyphs[g], 36.0f, 0u, &path));
            {
                float x0 = 1e9f, x1 = -1e9f;
                for (i = 0u; i < path.point_count; ++i) {
                    x0 = path.points[i].x < x0 ? path.points[i].x : x0;
                    x1 = path.points[i].x > x1 ? path.points[i].x : x1;
                }
                LNV_CHECK(path.verb_count >= 4u);
                LNV_CHECK(x0 > (float)bm.left - 3.0f && x1 < (float)bm.left + (float)bm.width + 3.0f && x1 - x0 > (float)bm.width - 3.0f);
            }
        }
    }
    if (seen == 0u) lnv_test_failf(__FILE__, __LINE__, "script '%s': nothing can be seen", label);
}
#endif

static void test_system_fonts(void)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats ast;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *sys = NULL;
    LnvFontQuery q;
    LnvTextMatchResult_ m;
    LnvFontMetrics fm;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    sys = lnv_text_engine_system_fonts(eng);
    LNV_REQUIRE(sys != NULL);

    memset(&q, 0, sizeof(q));
    q.family = "system-ui";
    q.weight = 400u;
    m = lnv_text_match_font_(sys, &q, "en", 16.0f);

#if defined(_WIN32) || defined(__APPLE__)
    /* Windows (DirectWrite) and macOS (Core Text) ship full system fonts, CJK fallbacks, and SA breakers. */
    LNV_REQUIRE(m.face != NULL);
    lnv_font_face_metrics(m.face, 16.0f, &fm);
    LNV_CHECK(fm.ascent > 0.0f);
    LNV_CHECK(fm.descent >= 0.0f);

    /* Generic families */
    q.family = "monospace";
    {
        LnvTextMatchResult_ mono = lnv_text_match_font_(sys, &q, "en", 16.0f);
        LNV_REQUIRE(mono.face != NULL);
        LNV_CHECK(lnv_font_face_id(mono.face) != lnv_font_face_id(m.face));
    }

    /* Han unification: U+9AA8 ('骨') under zh-Hans vs ja must select different fonts */
    {
        uint32_t han = 0x9AA8u;
        LnvTextMatchResult_ zh, ja;
        q.family = "system-ui";
        zh = lnv_text_resolve_cluster_font_(sys, &q, "zh-Hans", 16.0f, &han, 1u);
        ja = lnv_text_resolve_cluster_font_(sys, &q, "ja", 16.0f, &han, 1u);
        LNV_REQUIRE(zh.face != NULL && ja.face != NULL);
        printf("  text.system_fonts: zh-Hans='%s' (id=%u), ja='%s' (id=%u)\n",
               lnv_font_face_family(zh.face), (unsigned)lnv_font_face_id(zh.face),
               lnv_font_face_family(ja.face), (unsigned)lnv_font_face_id(ja.face));
        LNV_CHECK(lnv_font_face_id(zh.face) != lnv_font_face_id(ja.face));
    }

#if defined(__APPLE__)
    /* What the system's own font calls itself begins with a dot, and an application may hand it back. Core Text finds nothing by such a name
     * and gives Times New Roman: it has to be the system's font, also where the search for another character begins. */
    {
        static const char *const k_own[] = {"", ".SFCompact", ".SFUI", ".AppleSystemUIFont"};
        const uint32_t check_mark = 0x2713u, han = 0x9AA8u;
        size_t oi;
        printf("  text.system_fonts: system-ui is '%s'\n", lnv_font_face_family(m.face));
        for (oi = 0u; oi < sizeof(k_own) / sizeof(k_own[0]); ++oi) {
            const char *name = k_own[oi][0] != '\0' ? k_own[oi] : lnv_font_face_family(m.face);
            LnvTextMatchResult_ own, mark, mark_own, zh, zh_own;
            q.family = name;
            own = lnv_text_match_font_(sys, &q, "en", 16.0f);
            mark_own = lnv_text_resolve_cluster_font_(sys, &q, "en", 16.0f, &check_mark, 1u);
            zh_own = lnv_text_resolve_cluster_font_(sys, &q, "zh-Hans", 16.0f, &han, 1u);
            q.family = "system-ui";
            mark = lnv_text_resolve_cluster_font_(sys, &q, "en", 16.0f, &check_mark, 1u);
            zh = lnv_text_resolve_cluster_font_(sys, &q, "zh-Hans", 16.0f, &han, 1u);
            LNV_REQUIRE(own.face != NULL && mark.face != NULL && zh.face != NULL);
            if (own.face != m.face || mark_own.face != mark.face || zh_own.face != zh.face) {
                lnv_test_failf(__FILE__, __LINE__, "'%s' is '%s', not '%s'", name, lnv_font_face_family(own.face), lnv_font_face_family(m.face));
            }
        }
    }
#endif

    /* Multi-script zero-.notdef coverage (Latin, zh-Hans, ja, ko, ar, th, Emoji) */
    {
        static const struct {
            const char *label;
            const char *lang;
            const char *utf8;
        } k_scripts[] = {
            {"latin", "en", "Lunivect 1.0"},
            {"zh-Hans", "zh-Hans", "\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C"},
            {"ja", "ja", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\xAE\xE6\x96\x87\xE5\xAD\x97"},
            {"ko", "ko", "\xEC\x95\x88\xEB\x85\x95\xED\x95\x98\xEC\x84\xB8\xEC\x9A\x94"},
            {"ar", "ar", "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xD8\xA8\xD8\xA7\xD9\x84\xD8\xB9\xD8\xA7\xD9\x84\xD9\x85"},
            {"th", "th", "\xE0\xB8\xA0\xE0\xB8\xB2\xE0\xB8\xA9\xE0\xB8\xB2\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2"},
            {"emoji", "en", "\xF0\x9F\x98\x80"},
        };
        size_t si;
        for (si = 0u; si < sizeof(k_scripts) / sizeof(k_scripts[0]); ++si) {
            LnvTextLayout *ly = NULL;
            LnvTextStyle st;
            LnvTextLayoutDesc ld;
            LnvTextMetrics tm;
            memset(&st, 0, sizeof(st));
            st.font.family = "system-ui";
            st.size = 18.0f;
            st.lang = k_scripts[si].lang;
            st.color = lnv_color8(255u, 255u, 255u, 255u);
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = NULL;
            ld.text = k_scripts[si].utf8;
            ld.text_len = strlen(k_scripts[si].utf8);
            ld.styles = &st;
            ld.style_count = 1u;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_metrics(ly, &tm);
            if (tm.missing_glyphs != 0u) {
                lnv_test_failf(__FILE__, __LINE__, "script '%s' had %u missing glyphs",
                               k_scripts[si].label, (unsigned)tm.missing_glyphs);
            }
            check_drawn(eng, ly, k_scripts[si].label);
            lnv_text_layout_destroy(ly);
        }
    }

    /* Unassigned codepoint (U+0378) must NOT be satisfied by macOS LastResort; engine emits .notdef
     * uniformly across Windows and macOS (PR #203 follow-up). */
    {
        uint32_t unassigned_cp = 0x0378u;
        LnvTextBlob_ *fb_blob = NULL;
        uint32_t fb_idx = 0u;
        char fb_fam[64];
        LnvTextLayout *ly = NULL;
        LnvTextStyle st;
        LnvTextLayoutDesc ld;
        LnvTextMetrics tm;
        memset(fb_fam, 0, sizeof(fb_fam));
        LNV_CHECK(!lnv_text_plat_fallback_cluster_(eng->plat, lnv_context_allocator(ctx), &unassigned_cp, 1u,
                                                   "system-ui", 400u, LNV_FONT_STYLE_NORMAL, 1.0f, "en", false,
                                                   &fb_blob, &fb_idx, fb_fam, sizeof(fb_fam)));
        if (fb_blob != NULL) lnv_text_blob_release_(fb_blob);

        memset(&st, 0, sizeof(st));
        st.font.family = "system-ui";
        st.size = 18.0f;
        st.lang = "en";
        st.color = lnv_color8(255u, 255u, 255u, 255u);
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = NULL;
        ld.text = "\xCD\xB8"; /* U+0378 (unassigned) */
        ld.text_len = 2u;
        ld.styles = &st;
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK(tm.missing_glyphs == 1u);
        lnv_text_layout_destroy(ly);
    }

    /* OS SA-script Thai word breaking (DirectWrite on Windows, CFStringTokenizer on macOS; ADR-0005 #7) */
    {
        /* "ภาษาไทยไม่มีช่องว่าง" (Thai: "Thai language has no spaces", 20 codepoints) */
        static const uint32_t thai[] = {
            0x0E20, 0x0E32, 0x0E29, 0x0E32, 0x0E44, 0x0E17, 0x0E22,
            0x0E44, 0x0E21, 0x0E48, 0x0E21, 0x0E35, 0x0E0A, 0x0E48,
            0x0E2D, 0x0E07, 0x0E27, 0x0E48, 0x0E32, 0x0E07
        };
        uint8_t brks[sizeof(thai) / sizeof(thai[0])];
        uint32_t k, internal_breaks = 0u;
        LNV_CHECK(lnv_text_plat_sa_line_breaks_(eng->plat, thai, (uint32_t)(sizeof(thai) / sizeof(thai[0])),
                                                "th", brks));
        for (k = 0u; k + 1u < (uint32_t)(sizeof(thai) / sizeof(thai[0])); ++k) {
            if (brks[k] != 0u) internal_breaks++;
        }
        printf("  text.system_fonts (Thai SA): %u internal word breaks\n", (unsigned)internal_breaks);
        LNV_CHECK(internal_breaks >= 2u);
    }

    /* Concurrent multi-thread system-font fallback & SA breaking (verifies plat->lock thread safety) */
    {
        enum { NTHREADS = 4 };
        LnvThread *threads[NTHREADS];
        SysFontWorkerArgs args;
        LnvAtomicU32 failures;
        int ti;
        lnv_atomic_store_u32(&failures, 0u, LNV_ORDER_RELAXED);
        args.eng = eng;
        args.failures = &failures;
        for (ti = 0; ti < NTHREADS; ++ti) {
            LNV_REQUIRE(lnv_thread_create(NULL, sys_font_worker_fn, &args, "sys_font_worker", &threads[ti]) == LNV_OK);
        }
        for (ti = 0; ti < NTHREADS; ++ti) {
            lnv_thread_join(threads[ti]);
        }
        LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&failures, LNV_ORDER_RELAXED), 0u);
    }
#elif defined(__linux__) && !defined(__ANDROID__)
    if (m.face != NULL) {
        uint32_t lat = 'A';
        LnvTextMatchResult_ r = lnv_text_resolve_cluster_font_(sys, &q, "en", 16.0f, &lat, 1u);
        LNV_REQUIRE(r.face != NULL);
        lnv_font_face_metrics(r.face, 16.0f, &fm);
        LNV_CHECK(fm.ascent > 0.0f);
        printf("  text.system_fonts (Linux fontconfig): system-ui='%s' (id=%u)\n",
               lnv_font_face_family(r.face), (unsigned)lnv_font_face_id(r.face));
    }
#else
    /* Android system font discovery belongs to the Android platform text task (RFC-0008 §2). */
    (void)fm;
    (void)m;
#endif

    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    LNV_CHECK_EQ_U64(ast.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 5. Plain-text UAX #29 grapheme & word boundaries ---------------------------------------- */

static void test_boundaries_uax29(void)
{
    /* Empty & NULL safety */
    LNV_CHECK_EQ_INT(lnv_text_next_grapheme(NULL, 0u, 0u), 0u);
    LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(NULL, 0u, 0u), 0u);
    LNV_CHECK_EQ_INT(lnv_text_next_word("", 0u, 0u, "en"), 0u);
    LNV_CHECK_EQ_INT(lnv_text_prev_word("", 0u, 0u, "en"), 0u);

    /* CRLF is one grapheme cluster */
    {
        const char *s = "a\r\nb";
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 0u), 1u);
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 1u), 3u);
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 3u), 4u);
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 4u), 4u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(s, 4u, 4u), 3u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(s, 4u, 3u), 1u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(s, 4u, 2u), 1u); /* mid-CRLF snaps back */
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(s, 4u, 1u), 0u);
    }

    /* Combining acute accent: "e\xCC\x81x" = 4 bytes, 2 clusters ([0..3), [3..4)) */
    {
        const char *s = "e\xCC\x81x";
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 0u), 3u);
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 1u), 3u); /* mid-cluster snaps forward */
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 2u), 3u); /* mid-UTF-8 snaps forward */
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(s, 4u, 3u), 4u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(s, 4u, 4u), 3u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(s, 4u, 3u), 0u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(s, 4u, 2u), 0u);
    }

    /* Emoji ZWJ family sequence (U+1F468 U+200D U+1F469 U+200D U+1F467 = 18 bytes) + '!' = 2 clusters */
    {
        const char *zwj = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7!";
        size_t n = strlen(zwj);
        LNV_CHECK_EQ_INT(n, 19u);
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(zwj, n, 0u), 18u);
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(zwj, n, 18u), 19u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(zwj, n, 19u), 18u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(zwj, n, 18u), 0u);
    }

    /* Regional Indicator flag (JP: U+1F1EF U+1F1F5 = 8 bytes) = 1 cluster */
    {
        const char *flag = "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5z";
        LNV_CHECK_EQ_INT(lnv_text_next_grapheme(flag, 9u, 0u), 8u);
        LNV_CHECK_EQ_INT(lnv_text_prev_grapheme(flag, 9u, 8u), 0u);
    }

    /* Word boundaries (UAX #29) */
    {
        const char *s = "hello, world!";
        size_t n = strlen(s);
        LNV_CHECK_EQ_INT(lnv_text_next_word(s, n, 0u, "en"), 5u);   /* "hello" */
        LNV_CHECK_EQ_INT(lnv_text_next_word(s, n, 5u, "en"), 6u);   /* "," */
        LNV_CHECK_EQ_INT(lnv_text_next_word(s, n, 6u, "en"), 7u);   /* " " */
        LNV_CHECK_EQ_INT(lnv_text_next_word(s, n, 7u, "en"), 12u);  /* "world" */
        LNV_CHECK_EQ_INT(lnv_text_next_word(s, n, 12u, "en"), 13u); /* "!" */
        LNV_CHECK_EQ_INT(lnv_text_prev_word(s, n, 13u, "en"), 12u);
        LNV_CHECK_EQ_INT(lnv_text_prev_word(s, n, 12u, "en"), 7u);
        LNV_CHECK_EQ_INT(lnv_text_prev_word(s, n, 7u, "en"), 6u);
        LNV_CHECK_EQ_INT(lnv_text_prev_word(s, n, 6u, "en"), 5u);
        LNV_CHECK_EQ_INT(lnv_text_prev_word(s, n, 5u, "en"), 0u);
    }

    /* Invalid UTF-8 bytes never hang and always reach len */
    {
        const unsigned char bad_u[5] = {0xFFu, 0xFEu, 'a', 0x80u, 'b'};
        const char *bad = (const char *)bad_u;
        size_t p = 0u, steps = 0u;
        while (p < 5u && steps < 10u) {
            size_t next = lnv_text_next_grapheme(bad, 5u, p);
            LNV_CHECK(next > p && next <= 5u);
            p = next;
            steps++;
        }
        LNV_CHECK_EQ_INT(p, 5u);
    }
}

/* ---- 6. Paragraph layout validation & empty text --------------------------------------------- */

static void test_layout_validate(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextLayout *ly = NULL;
    LnvTextLayoutDesc ld;
    LnvTextStyle st;
    LnvTextStyleRun runs[2];
    LnvTextMetrics tm;
    LnvTextLine ln;
    LnvAllocStats ast;
    size_t sz = 0u;
    TestFontSpec sp = {"ValidFont", 400u, 5u, false, false, false, 800, -200, 100, 0, 0, 0, 0x20u, 0x7Eu};
    uint8_t *ttf = build_test_ttf(&sp, &sz);

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "ValidFont";
    st.size = 20.0f;
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    /* desc->size forward compatibility (API §2.1) */
    memset(&ld, 0, sizeof(ld));
    ld.size = 4u;
    ld.fonts = col;
    ld.text = "hi";
    ld.text_len = 2u;
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);

    /* Larger desc->size is accepted */
    ld.size = (uint32_t)sizeof(ld) + 64u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_destroy(ly);
    ly = NULL;

    /* Bad style size / NaN / Inf */
    ld.size = (uint32_t)sizeof(ld);
    st.size = 0.0f;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    st.size = -5.0f;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    st.size = (float)NAN;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    st.size = 20.0f;

    /* Bad runs: gap, out of order, bad style index, short coverage */
    runs[0].start = 0u;
    runs[0].end = 1u;
    runs[0].style = 0u;
    runs[1].start = 2u;
    runs[1].end = 2u;
    runs[1].style = 0u;
    ld.runs = runs;
    ld.run_count = 2u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    runs[1].start = 1u;
    runs[1].style = 1u; /* out of range */
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    ld.runs = NULL;
    ld.run_count = 0u;

    /* Oversized text */
    ld.text_len = (size_t)LNV_TEXT_MAX_LAYOUT_BYTES + 1u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_LIMIT_EXCEEDED);

    /* NUL-terminated SIZE_MAX */
    ld.text = "hello";
    ld.text_len = SIZE_MAX;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK_EQ_INT(tm.line_count, 1u);
    LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln));
    LNV_CHECK_EQ_INT(ln.start, 0u);
    LNV_CHECK_EQ_INT(ln.end, 5u);
    lnv_text_layout_destroy(ly);
    ly = NULL;

    /* Empty text produces 1 empty line with styles[0] metrics */
    ld.text = "";
    ld.text_len = 0u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK_EQ_INT(tm.line_count, 1u);
    LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 0u);
    LNV_CHECK(fabsf(tm.height - 22.0f) < 0.01f); /* (800+200+100)/1000 * 20 = 22 */
    lnv_text_layout_destroy(ly);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);

    lnv_tracking_allocator_stats(&tracker, &ast);
    LNV_CHECK_EQ_INT(ast.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(ast.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 7. Line height formula (RFC-0008 §4), alignment, tabs, letter spacing & decorations ----- */

static void test_layout_line_height_align_tabs_decorations(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource srcs[2];
    LnvTextStyle styles[2];
    LnvTextStyleRun runs[2];
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    LnvTextMetrics tm;
    LnvTextLine ln0, ln1;
    LnvTextDecorationRect dec;
    LnvAllocStats ast;
    size_t sz_a = 0u, sz_b = 0u;
    /* FontA: hhea asc=800 desc=200 gap=100 (natural line_h @20 = 22.0 DIP)
     * FontB: OS/2 USE_TYPO_METRICS asc=900 desc=300 gap=200 (natural line_h @20 = 28.0 DIP) */
    TestFontSpec sp_a = {"FontA", 400u, 5u, false, false, false, 800, -200, 100, 700, -150, 50, 0x20u, 0x7Eu};
    TestFontSpec sp_b = {"FontB", 400u, 5u, false, false, true, 750, -150, 0, 900, -300, 200, 0x20u, 0x7Eu};
    uint8_t *ttf_a = build_test_ttf(&sp_a, &sz_a);
    uint8_t *ttf_b = build_test_ttf(&sp_b, &sz_b);

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(srcs, 0, sizeof(srcs));
    srcs[0].data = ttf_a;
    srcs[0].data_size = sz_a;
    srcs[1].data = ttf_b;
    srcs[1].data_size = sz_b;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = srcs;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(styles, 0, sizeof(styles));
    styles[0].font.family = "FontA";
    styles[0].size = 20.0f;
    styles[0].color = lnv_color8(255u, 255u, 255u, 255u);
    styles[1].font.family = "FontB";
    styles[1].size = 20.0f;
    styles[1].color = lnv_color8(200u, 200u, 200u, 255u);

    /* Mixed FontA + FontB with line_height = 0 -> max ascent (18), max descent (6), max gap (4) = 28.0 DIP */
    runs[0].start = 0u;
    runs[0].end = 2u;
    runs[0].style = 0u;
    runs[1].start = 2u;
    runs[1].end = 4u;
    runs[1].style = 1u;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = "abCD";
    ld.text_len = 4u;
    ld.styles = styles;
    ld.style_count = 2u;
    ld.runs = runs;
    ld.run_count = 2u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
    LNV_CHECK(fabsf(ln0.ascent - 18.0f) < 0.01f);
    LNV_CHECK(fabsf(ln0.descent - 6.0f) < 0.01f);
    LNV_CHECK(fabsf(ln0.gap - 4.0f) < 0.01f);
    LNV_CHECK(fabsf(ln0.baseline - 20.0f) < 0.01f); /* half_gap 2.0 + ascent 18.0 */
    LNV_CHECK(fabsf(tm.height - 28.0f) < 0.01f);
    LNV_CHECK(fabsf(tm.width - 48.0f) < 0.01f); /* 4 glyphs * 600/1000 * 20 = 48.0 */
    lnv_text_layout_destroy(ly);

    /* Explicit line_height = 1.5 -> 1.5 * 20 = 30.0 DIP; half-leading = (30 - (16+4))*0.5 = 5 -> baseline = 21 */
    ld.runs = NULL;
    ld.run_count = 0u;
    ld.line_height = 1.5f;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
    LNV_CHECK(fabsf(tm.height - 30.0f) < 0.01f);
    LNV_CHECK(fabsf(ln0.baseline - 21.0f) < 0.01f);
    lnv_text_layout_destroy(ly);

    /* Tight line_height = 0.8 -> 16.0 DIP; negative half-leading = (16 - 20)*0.5 = -2 -> baseline = 14 */
    ld.line_height = 0.8f;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
    LNV_CHECK(fabsf(tm.height - 16.0f) < 0.01f);
    LNV_CHECK(fabsf(ln0.baseline - 14.0f) < 0.01f);
    lnv_text_layout_destroy(ly);

    /* Alignment with max_width == 0 aligns against widest line (RFC-0008 §4) */
    ld.line_height = 0.0f;
    ld.text = "abcdef\nab";
    ld.text_len = 9u;
    ld.max_width = 0.0f;
    ld.align = LNV_TEXT_ALIGN_CENTER;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK_EQ_INT(tm.line_count, 2u);
    LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
    LNV_CHECK(lnv_text_layout_line(ly, 1u, &ln1));
    LNV_CHECK(fabsf(ln0.x - 0.0f) < 0.01f);
    LNV_CHECK(fabsf(ln1.x - (72.0f - 24.0f) * 0.5f) < 0.01f);
    lnv_text_layout_destroy(ly);

    /* Tabs (tab_size=4 -> 4 * 12 = 48 DIP stops) and letter_spacing (+2 DIP/cluster) */
    styles[0].letter_spacing = 0.0f;
    ld.align = LNV_TEXT_ALIGN_LEFT;
    ld.text = "a\tb";
    ld.text_len = 3u;
    ld.tab_size = 4u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK(fabsf(tm.width - 60.0f) < 0.01f); /* 'a'(12) -> tab to 48 -> 'b'(12) = 60 */
    lnv_text_layout_destroy(ly);

    styles[0].letter_spacing = 2.0f;
    ld.text = "abc";
    ld.text_len = 3u;
    ld.tab_size = 0u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK(fabsf(tm.width - 42.0f) < 0.01f); /* 3 * (12 + 2) = 42 */
    lnv_text_layout_destroy(ly);

    /* Decorations: adjacent runs with same underline style merge into 1 rect; THICK doubles thickness */
    styles[0].letter_spacing = 0.0f;
    styles[0].decoration = LNV_TEXT_UNDERLINE | LNV_TEXT_STRIKETHROUGH;
    styles[0].decoration_style = LNV_TEXT_DECORATION_THICK;
    styles[0].decoration_color = lnv_color8(0u, 0u, 0u, 0u); /* inherits text color */
    styles[1] = styles[0];
    styles[1].font.family = "FontA"; /* same metrics -> should merge across adjacent runs! */
    runs[0].start = 0u;
    runs[0].end = 2u;
    runs[0].style = 0u;
    runs[1].start = 2u;
    runs[1].end = 4u;
    runs[1].style = 1u;
    ld.text = "abcd";
    ld.text_len = 4u;
    ld.runs = runs;
    ld.run_count = 2u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_text_layout_decoration_count(ly), 2u); /* 1 merged underline + 1 merged strikeout */
    LNV_CHECK(lnv_text_layout_decoration(ly, 0u, &dec));
    LNV_CHECK_EQ_INT(dec.style, LNV_TEXT_DECORATION_THICK);
    LNV_CHECK_EQ_INT(dec.color.r, 255u);
    LNV_CHECK(fabsf(dec.rect.w - 48.0f) < 0.05f);
    LNV_CHECK(fabsf(dec.rect.h - 2.4f) < 0.05f); /* 60/1000 * 20 * 2 (THICK) = 2.4 */
    lnv_text_layout_destroy(ly);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf_a);
    free(ttf_b);

    lnv_tracking_allocator_stats(&tracker, &ast);
    LNV_CHECK_EQ_INT(ast.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(ast.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 8. Wrapping, max_lines truncation, ellipsis ("…" & "..."), invalid UTF-8 & .notdef ------ */

static void test_layout_wrap_ellipsis_notdef(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    LnvTextMetrics tm;
    LnvTextLine ln0, ln1;
    LnvGlyphRun gr;
    LnvAllocStats ast;
    size_t sz = 0u;
    /* Covers 0x20..0x7A (' '..'z'), missing U+2026 (tests "..." fallback) and missing '{'|'}' (tests .notdef) */
    TestFontSpec sp = {"WrapFont", 400u, 5u, false, false, false, 800, -200, 0, 0, 0, 0, 0x20u, 0x7Au};
    uint8_t *ttf = build_test_ttf(&sp, &sz);

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "WrapFont";
    st.size = 20.0f; /* 12 DIP/char */
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    /* WRAP_WORD: "hello world" (5*12=60, ' '=12, 5*12=60) in max_width=65 -> 2 lines: "hello " & "world" */
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = "hello world";
    ld.text_len = 11u;
    ld.styles = &st;
    ld.style_count = 1u;
    ld.max_width = 65.0f;
    ld.wrap = LNV_TEXT_WRAP_WORD;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK_EQ_INT(tm.line_count, 2u);
    LNV_CHECK(!tm.truncated);
    LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
    LNV_CHECK(lnv_text_layout_line(ly, 1u, &ln1));
    LNV_CHECK_EQ_INT(ln0.start, 0u);
    LNV_CHECK_EQ_INT(ln0.end, 6u);
    LNV_CHECK_EQ_INT(ln1.start, 6u);
    LNV_CHECK_EQ_INT(ln1.end, 11u);
    LNV_CHECK(fabsf(ln0.width - 60.0f) < 0.01f); /* trailing space excluded from line width */
    lnv_text_layout_destroy(ly);

    /* Over-wide word breaks at grapheme boundaries: "abcdefgh" in max_width=36 -> 3 + 3 + 2 = 3 lines */
    ld.text = "abcdefgh";
    ld.text_len = 8u;
    ld.max_width = 36.0f;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK_EQ_INT(tm.line_count, 3u);
    lnv_text_layout_destroy(ly);

    /* max_lines=1 + ELLIPSIS (font lacks U+2026 -> "..." 3 glyphs = 36 DIP; fits "ab" + "..." <= 60) */
    ld.text = "hello world";
    ld.text_len = 11u;
    ld.max_width = 60.0f;
    ld.max_lines = 1u;
    ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK_EQ_INT(tm.line_count, 1u);
    LNV_CHECK(tm.truncated);
    LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
    LNV_CHECK(ln0.width <= 60.01f);
    LNV_CHECK(lnv_text_layout_run_count(ly) >= 2u);
    LNV_CHECK(lnv_text_layout_run(ly, lnv_text_layout_run_count(ly) - 1u, &gr));
    LNV_CHECK_EQ_INT(gr.glyph_count, 3u); /* "..." fallback */
    lnv_text_layout_destroy(ly);

    /* WRAP_NONE + max_width + ELLIPSIS trims single line */
    ld.max_lines = 0u;
    ld.wrap = LNV_TEXT_WRAP_NONE;
    ld.max_width = 60.0f;
    ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_metrics(ly, &tm);
    LNV_CHECK_EQ_INT(tm.line_count, 1u);
    LNV_CHECK(tm.truncated);
    LNV_CHECK(tm.width <= 60.01f);
    lnv_text_layout_destroy(ly);

    /* Trailing newline produces final empty line; invalid UTF-8 and missing glyphs counted in missing_glyphs */
    {
        const unsigned char raw[7] = {'a', '{', '}', 0xFFu, 'b', '\n', 0};
        ld.text = (const char *)raw;
        ld.text_len = 6u;
        ld.max_width = 0.0f;
        ld.wrap = LNV_TEXT_WRAP_WORD;
        ld.overflow = LNV_TEXT_OVERFLOW_CLIP;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK_EQ_INT(tm.line_count, 2u);       /* line 0 "a{}\xFFb\n", line 1 "" */
        LNV_CHECK_EQ_INT(tm.missing_glyphs, 3u);   /* '{', '}', U+FFFD */
        lnv_text_layout_destroy(ly);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);

    lnv_tracking_allocator_stats(&tracker, &ast);
    LNV_CHECK_EQ_INT(ast.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(ast.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 9. UAX #9 bidi reordering + normal vs strict line breaking + real multi-script ---------- */

static uint8_t *build_multi_range_ttf(const char *family, size_t *out_size)
{
    /* 4 BMP ranges + sentinel:
     *   0: 0x0020..0x007E (ASCII)
     *   1: 0x05D0..0x064A (Hebrew + Arabic)
     *   2: 0x2026..0x2026 (Ellipsis)
     *   3: 0x3000..0x30FC (CJK punctuation + Hiragana/Katakana + small kana)
     *   4: 0xFFFF..0xFFFF (sentinel) */
    static const uint16_t starts[5] = {0x0020u, 0x05D0u, 0x2026u, 0x3000u, 0xFFFFu};
    static const uint16_t ends[5] = {0x007Eu, 0x064Au, 0x2026u, 0x30FCu, 0xFFFFu};
    const uint16_t seg_count = 5u;
    uint16_t gid_next = 1u;
    uint16_t deltas[5];
    uint16_t num_glyphs;
    static const char *const tags[10] = {
        "OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name", "post"};
    uint8_t t_os2[96];
    uint8_t t_cmap[128];
    uint8_t t_glyf[4] = {0, 0, 0, 0};
    uint8_t t_head[54];
    uint8_t t_hhea[36];
    uint8_t *t_hmtx;
    uint8_t *t_loca;
    uint8_t t_maxp[32];
    uint8_t t_name[256];
    uint8_t t_post[32];
    const uint8_t *tbls[10];
    size_t lens[10];
    size_t fam_len = strlen(family);
    size_t cmap_len, name_len, total, pos, i;
    uint8_t *buf;

    for (i = 0u; i < 4u; ++i) {
        deltas[i] = (uint16_t)((int)gid_next - (int)starts[i]);
        gid_next = (uint16_t)(gid_next + (ends[i] - starts[i] + 1u));
    }
    deltas[4] = 1u;
    num_glyphs = gid_next;

    memset(t_os2, 0, sizeof(t_os2));
    w16(t_os2 + 0, 4u);
    w16(t_os2 + 2, 500u);
    w16(t_os2 + 4, 400u);
    w16(t_os2 + 6, 5u);
    w16(t_os2 + 26, 50u);
    w16(t_os2 + 28, 300u);
    w16(t_os2 + 62, 0x0040u);
    w16(t_os2 + 64, 0x0020u);
    w16(t_os2 + 66, 0x30FCu);
    w16(t_os2 + 68, 800u);
    w16(t_os2 + 70, (uint16_t)(int16_t)-200);
    w16(t_os2 + 74, 800u);
    w16(t_os2 + 76, 200u);
    w16(t_os2 + 86, 520u);
    w16(t_os2 + 88, 720u);

    memset(t_cmap, 0, sizeof(t_cmap));
    w16(t_cmap + 0, 0u);
    w16(t_cmap + 2, 1u);
    w16(t_cmap + 4, 3u);
    w16(t_cmap + 6, 1u);
    w32(t_cmap + 8, 12u);
    {
        size_t sub_len = 16u + (size_t)seg_count * 8u;
        size_t off = 12u;
        w16(t_cmap + off + 0, 4u);
        w16(t_cmap + off + 2, (uint16_t)sub_len);
        w16(t_cmap + off + 4, 0u);
        w16(t_cmap + off + 6, (uint16_t)(seg_count * 2u));
        w16(t_cmap + off + 8, 8u);   /* searchRange = 2 * 4 */
        w16(t_cmap + off + 10, 2u);  /* entrySelector = log2(4) */
        w16(t_cmap + off + 12, 2u);  /* rangeShift = 10 - 8 */
        for (i = 0u; i < seg_count; ++i) w16(t_cmap + off + 14u + i * 2u, ends[i]);
        w16(t_cmap + off + 14u + (size_t)seg_count * 2u, 0u);
        for (i = 0u; i < seg_count; ++i) w16(t_cmap + off + 16u + (size_t)seg_count * 2u + i * 2u, starts[i]);
        for (i = 0u; i < seg_count; ++i) w16(t_cmap + off + 16u + (size_t)seg_count * 4u + i * 2u, deltas[i]);
        for (i = 0u; i < seg_count; ++i) w16(t_cmap + off + 16u + (size_t)seg_count * 6u + i * 2u, 0u);
        cmap_len = off + sub_len;
    }

    memset(t_head, 0, sizeof(t_head));
    w32(t_head + 0, 0x00010000u);
    w32(t_head + 12, 0x5F0F3CF5u);
    w16(t_head + 16, 0x000Bu);
    w16(t_head + 18, 1000u);
    w16(t_head + 40, 600u);
    w16(t_head + 42, 800u);
    w16(t_head + 46, 8u);
    w16(t_head + 48, 2u);
    w16(t_head + 50, 0u);

    memset(t_hhea, 0, sizeof(t_hhea));
    w32(t_hhea + 0, 0x00010000u);
    w16(t_hhea + 4, 800u);
    w16(t_hhea + 6, (uint16_t)(int16_t)-200);
    w16(t_hhea + 8, 0u);
    w16(t_hhea + 10, 600u);
    w16(t_hhea + 34, num_glyphs);

    t_hmtx = (uint8_t *)calloc((size_t)num_glyphs, 4u);
    for (i = 0u; i < num_glyphs; ++i) {
        w16(t_hmtx + i * 4u, 600u);
        w16(t_hmtx + i * 4u + 2u, 50u);
    }
    t_loca = (uint8_t *)calloc((size_t)num_glyphs + 1u, 2u);

    memset(t_maxp, 0, sizeof(t_maxp));
    w32(t_maxp + 0, 0x00010000u);
    w16(t_maxp + 4, num_glyphs);

    memset(t_name, 0, sizeof(t_name));
    if (fam_len > 60u) fam_len = 60u;
    w16(t_name + 2, 1u);
    w16(t_name + 4, 18u);
    w16(t_name + 6, 3u);
    w16(t_name + 8, 1u);
    w16(t_name + 10, 0x0409u);
    w16(t_name + 12, 1u);
    w16(t_name + 14, (uint16_t)(fam_len * 2u));
    for (i = 0u; i < fam_len; ++i) w16(t_name + 18u + i * 2u, (uint16_t)(unsigned char)family[i]);
    name_len = 18u + fam_len * 2u;

    memset(t_post, 0, sizeof(t_post));
    w32(t_post + 0, 0x00030000u);
    w16(t_post + 8, (uint16_t)(int16_t)-100);
    w16(t_post + 10, 60u);

    tbls[0] = t_os2;  lens[0] = sizeof(t_os2);
    tbls[1] = t_cmap; lens[1] = cmap_len;
    tbls[2] = t_glyf; lens[2] = sizeof(t_glyf);
    tbls[3] = t_head; lens[3] = sizeof(t_head);
    tbls[4] = t_hhea; lens[4] = sizeof(t_hhea);
    tbls[5] = t_hmtx; lens[5] = (size_t)num_glyphs * 4u;
    tbls[6] = t_loca; lens[6] = ((size_t)num_glyphs + 1u) * 2u;
    tbls[7] = t_maxp; lens[7] = sizeof(t_maxp);
    tbls[8] = t_name; lens[8] = name_len;
    tbls[9] = t_post; lens[9] = sizeof(t_post);

    total = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) total += (lens[i] + 3u) & ~3u;
    buf = (uint8_t *)calloc(total, 1u);
    w32(buf + 0, 0x00010000u);
    w16(buf + 4, 10u);
    w16(buf + 6, 128u);
    w16(buf + 8, 3u);
    w16(buf + 10, 32u);
    pos = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) {
        uint8_t *rec = buf + 12u + i * 16u;
        memcpy(rec, tags[i], 4u);
        w32(rec + 4, sfnt_checksum(tbls[i], lens[i]));
        w32(rec + 8, (uint32_t)pos);
        w32(rec + 12, (uint32_t)lens[i]);
        memcpy(buf + pos, tbls[i], lens[i]);
        pos += (lens[i] + 3u) & ~3u;
    }
    free(t_hmtx);
    free(t_loca);
    *out_size = total;
    return buf;
}

static void test_layout_bidi_and_linebreak_modes(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    LnvTextMetrics tm;
    LnvTextLine ln0, ln1;
    LnvGlyphRun r0, r1;
    size_t sz = 0u;
    uint8_t *ttf = build_multi_range_ttf("MultiFont", &sz);

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "MultiFont";
    st.size = 20.0f; /* 12 DIP/char */
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    /* UAX #9 AUTO direction + L1-L2 visual reordering: Hebrew "שלום 123"
     * Paragraph starts with Hebrew (RTL -> rtl=true, START aligns RIGHT);
     * Visually left-to-right: "123" (even level 2, on the left) followed by "שלום " (odd level 1, on the right)! */
    {
        const char *heb = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 123";
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = heb;
        ld.text_len = strlen(heb);
        ld.styles = &st;
        ld.style_count = 1u;
        ld.max_width = 200.0f;
        ld.direction = LNV_TEXT_DIRECTION_AUTO;
        ld.align = LNV_TEXT_ALIGN_START;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
        LNV_CHECK(ln0.rtl);
        LNV_CHECK(ln0.x > 50.0f); /* RTL START = right-aligned inside 200 DIP */
        LNV_REQUIRE(lnv_text_layout_run_count(ly) >= 2u);
        LNV_CHECK(lnv_text_layout_run(ly, 0u, &r0));
        LNV_CHECK(lnv_text_layout_run(ly, 1u, &r1));
        /* Visual run 0 is LTR digits "123" (even level 2, later byte offset); run 1 is RTL Hebrew (odd level 1)! */
        LNV_CHECK_EQ_INT(r0.bidi_level & 1u, 0u);
        LNV_CHECK_EQ_INT(r1.bidi_level & 1u, 1u);
        LNV_CHECK(r0.text_start > r1.text_start);
        LNV_CHECK(r0.positions[0].x < r1.positions[0].x);
        lnv_text_layout_destroy(ly);
    }

    /* Japanese CJ normal vs strict (ADR-0005 decision 8): "あぁあ" (U+3042 U+3041 U+3042)
     * Each char = 12 DIP. In max_width = 18 DIP:
     *   NORMAL: break allowed before small kana 'ぁ' -> line 0 = "あ" (3 bytes), line 1 = "ぁ" or "ぁあ"
     *   STRICT: break forbidden before small kana 'ぁ' -> "あぁ" cannot break between them unless over-wide;
     *   Even clearer with max_width = 30 DIP on "ああぁ" (3 chars = 36 DIP):
     *     NORMAL: breaks before 'ぁ' -> line 0 = "ああ" (6 bytes), line 1 = "ぁ" (3 bytes)
     *     STRICT: break before 'ぁ' is forbidden, so breaks before second 'あ' -> line 0 = "あ" (3 bytes), line 1 = "あぁ" (6 bytes)! */
    {
        const char *jp = "\xE3\x81\x82\xE3\x81\x82\xE3\x81\x81"; /* ああぁ */
        st.lang = "ja";
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = jp;
        ld.text_len = strlen(jp);
        ld.styles = &st;
        ld.style_count = 1u;
        ld.max_width = 30.0f; /* fits 2 chars (24 DIP), not 3 (36 DIP) */
        ld.wrap = LNV_TEXT_WRAP_WORD;

        ld.line_break = LNV_TEXT_LINE_BREAK_NORMAL;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK_EQ_INT(tm.line_count, 2u);
        LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
        LNV_CHECK(lnv_text_layout_line(ly, 1u, &ln1));
        LNV_CHECK_EQ_INT(ln0.end, 6u); /* "ああ" | "ぁ" */
        LNV_CHECK_EQ_INT(ln1.start, 6u);
        lnv_text_layout_destroy(ly);

        ld.line_break = LNV_TEXT_LINE_BREAK_STRICT;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK_EQ_INT(tm.line_count, 2u);
        LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
        LNV_CHECK(lnv_text_layout_line(ly, 1u, &ln1));
        LNV_CHECK_EQ_INT(ln0.end, 3u); /* "あ" | "あぁ" (small kana forbidden at line start!) */
        LNV_CHECK_EQ_INT(ln1.start, 3u);
        lnv_text_layout_destroy(ly);
    }

    /* Chinese punctuation kinsoku: "ああ。" (U+3042 U+3042 U+3002) in max_width=30 -> '。' must not start line 1! */
    {
        const char *zh = "\xE3\x81\x82\xE3\x81\x82\xE3\x80\x82";
        st.lang = "zh-Hans";
        ld.text = zh;
        ld.text_len = strlen(zh);
        ld.max_width = 30.0f;
        ld.line_break = LNV_TEXT_LINE_BREAK_NORMAL;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_CHECK(lnv_text_layout_line(ly, 0u, &ln0));
        LNV_CHECK_EQ_INT(ln0.end, 3u); /* breaks before second char so '。' stays attached */
        lnv_text_layout_destroy(ly);
    }

    /* U+2026 ellipsis glyph used directly when present in font (1 glyph, not 3) */
    {
        st.lang = "en";
        ld.text = "hello world";
        ld.text_len = 11u;
        ld.max_width = 60.0f;
        ld.max_lines = 1u;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_CHECK(lnv_text_layout_run_count(ly) >= 2u);
        LNV_CHECK(lnv_text_layout_run(ly, lnv_text_layout_run_count(ly) - 1u, &r1));
        LNV_CHECK_EQ_INT(r1.glyph_count, 1u); /* U+2026 */
        lnv_text_layout_destroy(ly);
    }

#if defined(_WIN32) || defined(__APPLE__)
    /* Windows/macOS system fonts: Han unification in layout glyph runs (zh-Hans vs ja -> distinct face_id)
     * + OS SA-script line breaking (word boundary, not mid-word grapheme split). */
    {
        const char *han = "\xE9\xAA\xA8\xE7\x9B\xB4\xE6\xB5\xB7"; /* 骨直海 */
        LnvTextLayout *ly_zh = NULL, *ly_ja = NULL;
        LnvGlyphRun rz, rj;
        LnvTextStyle s_sys;
        memset(&s_sys, 0, sizeof(s_sys));
        s_sys.font.family = "sans-serif";
        s_sys.size = 20.0f;
        s_sys.color = lnv_color8(255u, 255u, 255u, 255u);

        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = NULL; /* engine system fonts */
        ld.text = han;
        ld.text_len = strlen(han);
        ld.styles = &s_sys;
        ld.style_count = 1u;

        s_sys.lang = "zh-Hans";
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_zh) == LNV_OK);
        s_sys.lang = "ja";
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_ja) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_run(ly_zh, 0u, &rz));
        LNV_REQUIRE(lnv_text_layout_run(ly_ja, 0u, &rj));
        LNV_CHECK(lnv_font_face_id(rz.face) != lnv_font_face_id(rj.face));
        lnv_text_layout_destroy(ly_zh);
        lnv_text_layout_destroy(ly_ja);

        /* Thai without spaces: DirectWrite SA word breaks let it wrap cleanly into multiple lines */
        {
            const char *thai =
                "\xE0\xB8\xA0\xE0\xB8\xB2\xE0\xB8\xA9\xE0\xB8\xB2\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2"
                "\xE0\xB9\x80\xE0\xB8\x9B\xE0\xB9\x87\xE0\xB8\x99\xE0\xB8\xA0\xE0\xB8\xB2\xE0\xB8\xA9\xE0\xB8\xB2"
                "\xE0\xB8\x97\xE0\xB8\xB2\xE0\xB8\x87\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xA3";
            s_sys.lang = "th";
            ld.text = thai;
            ld.text_len = strlen(thai);
            ld.max_width = 120.0f;
            ld.wrap = LNV_TEXT_WRAP_WORD;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_metrics(ly, &tm);
            LNV_CHECK(tm.line_count >= 2u);
            LNV_CHECK_EQ_INT(tm.missing_glyphs, 0u);
            lnv_text_layout_destroy(ly);
        }
    }
#endif

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* ---- 10. Multi-threaded concurrent layout (Linux TSan + glyph-for-glyph bit-exact check) ----- */

typedef struct LayoutWorkerArgs {
    LnvTextEngine *eng;
    LnvFontCollection *col;
    const LnvTextLayout *const *refs;
    const LnvTextLayoutDesc *descs;
    uint32_t case_count;
    uint32_t iterations;
    LnvAtomicU32 *failures;
} LayoutWorkerArgs;

static bool layouts_match_exact(const LnvTextLayout *a, const LnvTextLayout *b)
{
    LnvTextMetrics ma, mb;
    uint32_t i, rc_a, rc_b, dc_a, dc_b;

    lnv_text_layout_metrics(a, &ma);
    lnv_text_layout_metrics(b, &mb);
    if (ma.line_count != mb.line_count || ma.missing_glyphs != mb.missing_glyphs || ma.truncated != mb.truncated ||
        memcmp(&ma.width, &mb.width, sizeof(float)) != 0 || memcmp(&ma.height, &mb.height, sizeof(float)) != 0 ||
        memcmp(&ma.first_baseline, &mb.first_baseline, sizeof(float)) != 0) {
        return false;
    }
    for (i = 0u; i < ma.line_count; ++i) {
        LnvTextLine la, lb;
        if (!lnv_text_layout_line(a, i, &la) || !lnv_text_layout_line(b, i, &lb)) return false;
        if (la.start != lb.start || la.end != lb.end || la.rtl != lb.rtl ||
            memcmp(&la.x, &lb.x, sizeof(float)) != 0 || memcmp(&la.baseline, &lb.baseline, sizeof(float)) != 0 ||
            memcmp(&la.width, &lb.width, sizeof(float)) != 0) {
            return false;
        }
    }
    rc_a = lnv_text_layout_run_count(a);
    rc_b = lnv_text_layout_run_count(b);
    if (rc_a != rc_b) return false;
    for (i = 0u; i < rc_a; ++i) {
        LnvGlyphRun ra, rb;
        if (!lnv_text_layout_run(a, i, &ra) || !lnv_text_layout_run(b, i, &rb)) return false;
        if (lnv_font_face_id(ra.face) != lnv_font_face_id(rb.face) || ra.glyph_count != rb.glyph_count ||
            ra.bidi_level != rb.bidi_level || ra.line != rb.line || ra.text_start != rb.text_start ||
            ra.text_end != rb.text_end || ra.synthesis != rb.synthesis) {
            return false;
        }
        if (ra.glyph_count > 0u) {
            if (memcmp(ra.glyphs, rb.glyphs, (size_t)ra.glyph_count * sizeof(uint32_t)) != 0) return false;
            if (memcmp(ra.positions, rb.positions, (size_t)ra.glyph_count * sizeof(LnvVec2)) != 0) return false;
        }
    }
    dc_a = lnv_text_layout_decoration_count(a);
    dc_b = lnv_text_layout_decoration_count(b);
    if (dc_a != dc_b) return false;
    for (i = 0u; i < dc_a; ++i) {
        LnvTextDecorationRect da, db;
        if (!lnv_text_layout_decoration(a, i, &da) || !lnv_text_layout_decoration(b, i, &db)) return false;
        if (memcmp(&da, &db, sizeof(da)) != 0) return false;
    }
    return true;
}

static void layout_worker_fn(void *user)
{
    LayoutWorkerArgs *a = (LayoutWorkerArgs *)user;
    uint32_t it, c;
    for (it = 0u; it < a->iterations; ++it) {
        for (c = 0u; c < a->case_count; ++c) {
            LnvTextLayout *ly = NULL;
            if (lnv_text_layout_create(a->eng, &a->descs[c], &ly) != LNV_OK || ly == NULL) {
                (void)lnv_atomic_fetch_add_u32(a->failures, 1u, LNV_ORDER_RELAXED);
                continue;
            }
            if (!layouts_match_exact(ly, a->refs[c])) {
                (void)lnv_atomic_fetch_add_u32(a->failures, 1u, LNV_ORDER_RELAXED);
            }
            lnv_text_layout_destroy(ly);
        }
    }
}

static void test_layout_concurrent_tsan(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextStyle styles[2];
    LnvTextLayoutDesc descs[4];
    LnvTextLayout *refs[4] = {NULL, NULL, NULL, NULL};
    LnvThread *threads[8];
    LnvAtomicU32 failures;
    LayoutWorkerArgs args;
    size_t sz = 0u;
    uint8_t *ttf = build_multi_range_ttf("ConcurrentFont", &sz);
    uint32_t i;

    static const char *const texts[4] = {
        "The quick brown fox jumps over the lazy dog.\nSecond paragraph with\ttabs.",
        "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 12345 \xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9 world!",
        "\xE3\x81\x82\xE3\x81\x82\xE3\x81\x81\xE3\x81\x82\xE3\x80\x82hello world wrap test",
        "Truncated line with ellipsis at the end of a long sentence for concurrency stress."
    };

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(styles, 0, sizeof(styles));
    styles[0].font.family = "ConcurrentFont";
    styles[0].size = 18.0f;
    styles[0].color = lnv_color8(255u, 255u, 255u, 255u);
    styles[0].decoration = LNV_TEXT_UNDERLINE;
    styles[1] = styles[0];
    styles[1].size = 22.0f;
    styles[1].lang = "ja";

    for (i = 0u; i < 4u; ++i) {
        memset(&descs[i], 0, sizeof(descs[i]));
        descs[i].size = (uint32_t)sizeof(descs[i]);
        descs[i].fonts = col;
        descs[i].text = texts[i];
        descs[i].text_len = strlen(texts[i]);
        descs[i].styles = styles;
        descs[i].style_count = 2u;
        descs[i].max_width = 160.0f;
        descs[i].direction = LNV_TEXT_DIRECTION_AUTO;
        descs[i].align = (i == 2u) ? LNV_TEXT_ALIGN_CENTER : LNV_TEXT_ALIGN_START;
        descs[i].wrap = LNV_TEXT_WRAP_WORD;
        descs[i].line_break = (i == 2u) ? LNV_TEXT_LINE_BREAK_STRICT : LNV_TEXT_LINE_BREAK_NORMAL;
        if (i == 3u) {
            descs[i].max_lines = 2u;
            descs[i].overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        }
        LNV_REQUIRE(lnv_text_layout_create(eng, &descs[i], &refs[i]) == LNV_OK);
    }

    lnv_atomic_store_u32(&failures, 0u, LNV_ORDER_RELAXED);
    args.eng = eng;
    args.col = col;
    args.refs = (const LnvTextLayout *const *)refs;
    args.descs = descs;
    args.case_count = 4u;
    args.iterations = 35u;
    args.failures = &failures;

    for (i = 0u; i < 8u; ++i) {
        LNV_REQUIRE(lnv_thread_create(NULL, layout_worker_fn, &args, "text-layout-worker", &threads[i]) == LNV_OK);
    }
    for (i = 0u; i < 8u; ++i) {
        lnv_thread_join(threads[i]);
    }
    LNV_CHECK_EQ_INT(lnv_atomic_load_u32(&failures, LNV_ORDER_RELAXED), 0u);

    for (i = 0u; i < 4u; ++i) lnv_text_layout_destroy(refs[i]);
    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* ---- 11. Hit testing, carets (soft-wrap, bidi primary/secondary, ligatures), selection & move - */

static void caret_capture_log(void *user, const LnvLogRecord *record)
{
    uint32_t *count = (uint32_t *)user;
    if (record != NULL && record->level == LNV_LOG_WARN && record->module != NULL &&
        strcmp(record->module, "text") == 0) {
        (*count)++;
    }
}

static void test_caret_hit_test_selection_move(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvLogSink log_sink;
    uint32_t warn_count = 0u;
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    LnvTextPosition pos;
    LnvTextCaret c0, c1;
    LnvRect rects[8];
    LnvAllocStats ast;
    size_t sz = 0u;
    uint8_t *ttf = build_multi_range_ttf("CaretFont", &sz);

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    log_sink = lnv_log_sink_init();
    log_sink.write = caret_capture_log;
    log_sink.user = &warn_count;
    log_sink.min_level = LNV_LOG_WARN;
    cd.log = &log_sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "CaretFont";
    st.size = 20.0f; /* 12 DIP/char */
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    /* 1. Hit-test, soft-wrap UPSTREAM vs DOWNSTREAM caret, word/line/logical move */
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = "hello world";
    ld.text_len = 11u;
    ld.styles = &st;
    ld.style_count = 1u;
    ld.max_width = 65.0f; /* line 0: "hello " [0,6), line 1: "world" [6,11) */
    ld.wrap = LNV_TEXT_WRAP_WORD;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);

    /* Inside line 0: char 'e' is [12, 24) -> x=14 is left half (offset 1), x=22 is right half (offset 2) */
    LNV_CHECK(lnv_text_layout_hit_test(ly, lnv_vec2(14.0f, 10.0f), &pos));
    LNV_CHECK_EQ_INT(pos.offset, 1u);
    LNV_CHECK(lnv_text_layout_hit_test(ly, lnv_vec2(22.0f, 10.0f), &pos));
    LNV_CHECK_EQ_INT(pos.offset, 2u);
    /* Outside box returns false and clamps */
    LNV_CHECK(!lnv_text_layout_hit_test(ly, lnv_vec2(500.0f, 10.0f), &pos));
    LNV_CHECK_EQ_INT(pos.offset, 5u); /* visual end of "hello" (trailing space trimmed) */

    /* Soft-wrap boundary offset=6: UPSTREAM -> end of line 0; DOWNSTREAM -> start of line 1 */
    pos.offset = 6u;
    pos.affinity = LNV_TEXT_AFFINITY_UPSTREAM;
    lnv_text_layout_caret(ly, pos, &c0);
    pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    lnv_text_layout_caret(ly, pos, &c1);
    LNV_CHECK_EQ_INT(c0.line, 0u);
    LNV_CHECK_EQ_INT(c1.line, 1u);
    LNV_CHECK(fabsf(c0.primary.w) < 1e-6f);
    LNV_CHECK(c0.primary.x > 50.0f);
    LNV_CHECK(fabsf(c1.primary.x) < 0.01f);

    /* Multi-line selection rects: [2, 8) spans line 0 ("llo") and line 1 ("wo") -> 2 rects */
    LNV_CHECK_EQ_INT(lnv_text_layout_selection_rects(ly, 2u, 8u, NULL, 0u), 2u);
    LNV_CHECK_EQ_INT(lnv_text_layout_selection_rects(ly, 8u, 2u, rects, 8u), 2u); /* reversed order works */
    LNV_CHECK(fabsf(rects[0].x - 24.0f) < 0.05f);
    LNV_CHECK(fabsf(rects[1].x - 0.0f) < 0.05f);
    LNV_CHECK(fabsf(rects[1].w - 24.0f) < 0.05f);

    /* Logical NEXT/PREV and visual WORD_RIGHT/WORD_LEFT */
    pos.offset = 0u;
    pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    pos = lnv_text_layout_move(ly, pos, LNV_TEXT_MOVE_NEXT);
    LNV_CHECK_EQ_INT(pos.offset, 1u);
    pos = lnv_text_layout_move(ly, pos, LNV_TEXT_MOVE_PREV);
    LNV_CHECK_EQ_INT(pos.offset, 0u);
    pos = lnv_text_layout_move(ly, pos, LNV_TEXT_MOVE_WORD_RIGHT);
    LNV_CHECK_EQ_INT(pos.offset, 5u);
    pos = lnv_text_layout_move(ly, pos, LNV_TEXT_MOVE_WORD_LEFT);
    LNV_CHECK_EQ_INT(pos.offset, 0u);
    lnv_text_layout_destroy(ly);

    /* 2. Bidi split caret (primary + secondary), disjoint bidi selection & monotonic visual movement:
     *    "abc שלום def"
     *    Bytes: "abc " = [0,4), "שלום" = 4 Hebrew letters * 2 bytes = [4,12), " def" = [12,16). */
    {
        const char *bidi = "abc \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D def";
        uint32_t nrects, steps = 0u;
        float prev_x;

        ld.text = bidi;
        ld.text_len = strlen(bidi);
        ld.max_width = 0.0f;
        ld.wrap = LNV_TEXT_WRAP_WORD;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);

        /* Offset 4 is the bidi boundary between LTR "abc " and RTL "שלום":
         * UPSTREAM sits at x=48 (end of "abc "), DOWNSTREAM sits at x=96 (visual right edge of RTL "שלום")! */
        pos.offset = 4u;
        pos.affinity = LNV_TEXT_AFFINITY_UPSTREAM;
        lnv_text_layout_caret(ly, pos, &c0);
        pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        lnv_text_layout_caret(ly, pos, &c1);
        LNV_CHECK(c0.has_secondary);
        LNV_CHECK(c1.has_secondary);
        LNV_CHECK(fabsf(c0.primary.x - 48.0f) < 0.05f);
        LNV_CHECK(fabsf(c0.secondary.x - 96.0f) < 0.05f);
        LNV_CHECK(fabsf(c1.primary.x - c0.secondary.x) < 0.01f);
        LNV_CHECK(fabsf(c1.secondary.x - c0.primary.x) < 0.01f);

        /* Non-boundary byte offset (5 is mid-UTF-8 of first Hebrew letter [4,6)) snaps cleanly to 4 or 6;
         * in Debug builds, the once-only warning must route through Core's LnvLogSink. */
        pos.offset = 5u;
        pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        lnv_text_layout_caret(ly, pos, &c0);
        LNV_CHECK_EQ_INT(c0.line, 0u);
        lnv_text_layout_caret(ly, pos, &c0); /* second call must not warn again */
#if !defined(NDEBUG)
        LNV_CHECK_EQ_INT(warn_count, 1u);
#else
        (void)warn_count;
#endif

        /* Disjoint bidi selection [2, 8): selects "c " [24,48) + first 2 Hebrew letters "של" [72,96) -> 2 rects! */
        nrects = lnv_text_layout_selection_rects(ly, 2u, 8u, rects, 8u);
        LNV_CHECK_EQ_INT(nrects, 2u);
        LNV_CHECK(rects[0].x + rects[0].w < rects[1].x);
        LNV_CHECK(fabsf(rects[0].x - 24.0f) < 0.05f);
        LNV_CHECK(fabsf(rects[1].x - 72.0f) < 0.05f);

        /* Visual MOVE_RIGHT from LINE_START walks monotonically left-to-right across all 12 clusters! */
        pos.offset = 0u;
        pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        pos = lnv_text_layout_move(ly, pos, LNV_TEXT_MOVE_LINE_START);
        lnv_text_layout_caret(ly, pos, &c0);
        prev_x = c0.primary.x;
        for (steps = 0u; steps < 12u; ++steps) {
            pos = lnv_text_layout_move(ly, pos, LNV_TEXT_MOVE_RIGHT);
            lnv_text_layout_caret(ly, pos, &c1);
            LNV_CHECK(c1.primary.x > prev_x + 1.0f);
            prev_x = c1.primary.x;
        }
        LNV_CHECK(fabsf(prev_x - 144.0f) < 0.05f); /* 12 clusters * 12 DIP = 144 */

        /* Visual MOVE_LEFT walks monotonically right-to-left back to 0! */
        for (steps = 0u; steps < 12u; ++steps) {
            pos = lnv_text_layout_move(ly, pos, LNV_TEXT_MOVE_LEFT);
            lnv_text_layout_caret(ly, pos, &c1);
            LNV_CHECK(c1.primary.x < prev_x - 1.0f);
            prev_x = c1.primary.x;
        }
        LNV_CHECK(fabsf(prev_x) < 0.05f);

        lnv_text_layout_destroy(ly);
    }

#if defined(_WIN32) || defined(__APPLE__)
    /* 3. Real system font ligature caret test (Arabic "لا" U+0644 U+0627 forms a 1-glyph ligature) */
    {
        const char *lam_alef = "\xD9\x84\xD8\xA7"; /* لا (4 bytes = 2 grapheme clusters) */
        LnvTextStyle s_sys;
        memset(&s_sys, 0, sizeof(s_sys));
        s_sys.font.family = "sans-serif";
        s_sys.size = 24.0f;
        s_sys.lang = "ar";
        s_sys.color = lnv_color8(255u, 255u, 255u, 255u);

        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = NULL;
        ld.text = lam_alef;
        ld.text_len = 4u;
        ld.styles = &s_sys;
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);

        /* RTL: offset 0 is right edge, offset 2 is middle inside the ligature, offset 4 is left edge! */
        {
            LnvTextCaret cr, cm, cl;
            pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            pos.offset = 0u;
            lnv_text_layout_caret(ly, pos, &cr);
            pos.offset = 2u;
            lnv_text_layout_caret(ly, pos, &cm);
            pos.offset = 4u;
            lnv_text_layout_caret(ly, pos, &cl);
            LNV_CHECK(cl.primary.x < cm.primary.x && cm.primary.x < cr.primary.x);
        }
        lnv_text_layout_destroy(ly);
    }
#endif

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);

    lnv_tracking_allocator_stats(&tracker, &ast);
    LNV_CHECK_EQ_INT(ast.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(ast.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 12. core/path.h validation, FreeType grayscale rasterization & glyph outlines ----------- */

/* Build a minimal TTF covering 0x20..0x7E where glyph 34 ('A') has a real 400x700 square contour
 * (100,0)-(500,0)-(500,700)-(100,700) and glyph 1 (' ') is blank. */
static uint8_t *build_square_contour_ttf(size_t *out_size)
{
    static const char *const tags[10] = {
        "OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name", "post"};
    const uint16_t cp_start = 0x20u, cp_end = 0x7Eu;
    const uint16_t num_glyphs = (uint16_t)(1u + (cp_end - cp_start + 1u));
    /* Single 4-point contour: header(10) + endPts(2) + instrLen(2) + flags(4) + dx(8) + dy(8) = 34 bytes */
    uint8_t sq[34];
    uint8_t t_os2[96], t_cmap[44], t_head[54], t_hhea[36], t_maxp[32], t_name[64], t_post[32];
    uint8_t *t_hmtx, *t_loca, *buf;
    const uint8_t *tbls[10];
    size_t lens[10];
    size_t total, pos, i;

    memset(sq, 0, sizeof(sq));
    w16(sq + 0, 1u);     /* numberOfContours = 1 */
    w16(sq + 2, 100u);   /* xMin */
    w16(sq + 4, 0u);     /* yMin */
    w16(sq + 6, 500u);   /* xMax */
    w16(sq + 8, 700u);   /* yMax */
    w16(sq + 10, 3u);    /* endPtsOfContours[0] = 3 */
    w16(sq + 12, 0u);    /* instructionLength = 0 */
    sq[14] = 1u; sq[15] = 1u; sq[16] = 1u; sq[17] = 1u; /* 4 on-curve points, 16-bit signed deltas */
    w16(sq + 18, 100u); w16(sq + 20, 400u); w16(sq + 22, 0u); w16(sq + 24, (uint16_t)(int16_t)-400);
    w16(sq + 26, 0u);   w16(sq + 28, 0u);   w16(sq + 30, 700u); w16(sq + 32, 0u);

    memset(t_os2, 0, sizeof(t_os2));
    w16(t_os2 + 0, 4u); w16(t_os2 + 2, 500u); w16(t_os2 + 4, 400u); w16(t_os2 + 6, 5u);
    w16(t_os2 + 26, 50u); w16(t_os2 + 28, 300u);
    w16(t_os2 + 62, 0x0040u); w16(t_os2 + 64, cp_start); w16(t_os2 + 66, cp_end);
    w16(t_os2 + 68, 800u); w16(t_os2 + 70, (uint16_t)(int16_t)-200);
    w16(t_os2 + 74, 800u); w16(t_os2 + 76, 200u); w16(t_os2 + 86, 520u); w16(t_os2 + 88, 720u);

    memset(t_cmap, 0, sizeof(t_cmap));
    w16(t_cmap + 2, 1u); w16(t_cmap + 4, 3u); w16(t_cmap + 6, 1u); w32(t_cmap + 8, 12u);
    w16(t_cmap + 12, 4u); w16(t_cmap + 14, 32u); w16(t_cmap + 18, 4u); w16(t_cmap + 20, 4u); w16(t_cmap + 22, 1u);
    w16(t_cmap + 26, cp_end); w16(t_cmap + 28, 0xFFFFu);
    w16(t_cmap + 32, cp_start); w16(t_cmap + 34, 0xFFFFu);
    w16(t_cmap + 36, (uint16_t)(1 - (int)cp_start)); w16(t_cmap + 38, 1u);

    memset(t_head, 0, sizeof(t_head));
    w32(t_head + 0, 0x00010000u); w32(t_head + 12, 0x5F0F3CF5u);
    w16(t_head + 16, 0x000Bu); w16(t_head + 18, 1000u);
    w16(t_head + 40, 600u); w16(t_head + 42, 800u); w16(t_head + 46, 8u); w16(t_head + 48, 2u);

    memset(t_hhea, 0, sizeof(t_hhea));
    w32(t_hhea + 0, 0x00010000u); w16(t_hhea + 4, 800u); w16(t_hhea + 6, (uint16_t)(int16_t)-200);
    w16(t_hhea + 10, 600u); w16(t_hhea + 34, num_glyphs);

    t_hmtx = (uint8_t *)calloc((size_t)num_glyphs, 4u);
    for (i = 0u; i < num_glyphs; ++i) { w16(t_hmtx + i * 4u, 600u); w16(t_hmtx + i * 4u + 2u, 50u); }

    /* loca short format (offset / 2): glyph 0..33 empty [0,0], glyph 34 ('A') -> [0, 17], 35..end -> [17, 17] */
    t_loca = (uint8_t *)calloc((size_t)num_glyphs + 1u, 2u);
    for (i = 0u; i <= num_glyphs; ++i) {
        uint16_t off_words = (i <= 34u) ? 0u : 17u;
        w16(t_loca + i * 2u, off_words);
    }

    memset(t_maxp, 0, sizeof(t_maxp));
    w32(t_maxp + 0, 0x00010000u); w16(t_maxp + 4, num_glyphs); w16(t_maxp + 6, 4u); w16(t_maxp + 8, 1u);

    memset(t_name, 0, sizeof(t_name));
    w16(t_name + 2, 1u); w16(t_name + 4, 18u); w16(t_name + 6, 3u); w16(t_name + 8, 1u);
    w16(t_name + 10, 0x0409u); w16(t_name + 12, 1u); w16(t_name + 14, 12u);
    w16(t_name + 18, 'S'); w16(t_name + 20, 'q'); w16(t_name + 22, 'u');
    w16(t_name + 24, 'a'); w16(t_name + 26, 'r'); w16(t_name + 28, 'e');

    memset(t_post, 0, sizeof(t_post));
    w32(t_post + 0, 0x00030000u); w16(t_post + 8, (uint16_t)(int16_t)-100); w16(t_post + 10, 60u);

    tbls[0] = t_os2;  lens[0] = sizeof(t_os2);
    tbls[1] = t_cmap; lens[1] = sizeof(t_cmap);
    tbls[2] = sq;     lens[2] = sizeof(sq);
    tbls[3] = t_head; lens[3] = sizeof(t_head);
    tbls[4] = t_hhea; lens[4] = sizeof(t_hhea);
    tbls[5] = t_hmtx; lens[5] = (size_t)num_glyphs * 4u;
    tbls[6] = t_loca; lens[6] = ((size_t)num_glyphs + 1u) * 2u;
    tbls[7] = t_maxp; lens[7] = sizeof(t_maxp);
    tbls[8] = t_name; lens[8] = 30u;
    tbls[9] = t_post; lens[9] = sizeof(t_post);

    total = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) total += (lens[i] + 3u) & ~3u;
    buf = (uint8_t *)calloc(total, 1u);
    w32(buf + 0, 0x00010000u); w16(buf + 4, 10u); w16(buf + 6, 128u); w16(buf + 8, 3u); w16(buf + 10, 32u);
    pos = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) {
        uint8_t *rec = buf + 12u + i * 16u;
        memcpy(rec, tags[i], 4u);
        w32(rec + 4, sfnt_checksum(tbls[i], lens[i]));
        w32(rec + 8, (uint32_t)pos);
        w32(rec + 12, (uint32_t)lens[i]);
        memcpy(buf + pos, tbls[i], lens[i]);
        pos += (lens[i] + 3u) & ~3u;
    }
    free(t_hmtx);
    free(t_loca);
    *out_size = total;
    return buf;
}

typedef struct OffThreadRasterArgs {
    LnvTextEngine *eng;
    const LnvFontFace *face;
    LnvResult r_raster;
    LnvResult r_outline;
} OffThreadRasterArgs;

static void off_thread_raster_fn(void *user)
{
    OffThreadRasterArgs *a = (OffThreadRasterArgs *)user;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;
    LnvPathData path;
    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 20.0f;
    a->r_raster = lnv_text_rasterize_glyph(a->eng, a->face, 34u, &rd, &bm);
    a->r_outline = lnv_text_glyph_outline(a->eng, a->face, 34u, 20.0f, 0u, &path);
}

static void test_raster_and_outlines(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvFontQuery q;
    LnvTextMatchResult_ m;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm, bm_bold, bm_italic, bm_blank;
    LnvPathData path;
    LnvAllocStats ast;
    size_t sz = 0u;
    uint8_t *ttf = build_square_contour_ttf(&sz);

    /* 1. core/path.h lnv_path_validate unit checks */
    {
        static const LnvPathVerb v_ok[5] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_QUAD_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CLOSE};
        LnvVec2 p_ok[7];
        LnvPathData pd;
        uint32_t i;
        for (i = 0u; i < 7u; ++i) p_ok[i] = lnv_vec2((float)i, (float)i * 2.0f);

        memset(&pd, 0, sizeof(pd));
        LNV_CHECK_EQ_INT(lnv_path_validate(NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_validate(&pd), LNV_OK); /* empty path is valid */

        pd.verbs = v_ok;
        pd.verb_count = 5u;
        pd.points = p_ok;
        pd.point_count = 7u;
        LNV_CHECK_EQ_INT(lnv_path_validate(&pd), LNV_OK);

        pd.point_count = 6u; /* too few points */
        LNV_CHECK_EQ_INT(lnv_path_validate(&pd), LNV_ERR_INVALID_ARGUMENT);
        pd.point_count = 8u; /* too many points */
        LNV_CHECK_EQ_INT(lnv_path_validate(&pd), LNV_ERR_INVALID_ARGUMENT);

        {
            LnvPathVerb bad_v[1] = {99u};
            pd.verbs = bad_v;
            pd.verb_count = 1u;
            pd.point_count = 0u;
            LNV_CHECK_EQ_INT(lnv_path_validate(&pd), LNV_ERR_INVALID_ARGUMENT);
        }
        p_ok[2].x = (float)NAN;
        pd.verbs = v_ok;
        pd.verb_count = 5u;
        pd.point_count = 7u;
        LNV_CHECK_EQ_INT(lnv_path_validate(&pd), LNV_ERR_INVALID_ARGUMENT);
    }

    /* 2. FreeType grayscale rasterization & outlines */
    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&q, 0, sizeof(q));
    q.family = "Square";
    m = lnv_text_match_font_(col, &q, "en", 32.0f);
    LNV_REQUIRE(m.face != NULL);

    /* Validation: size_px > 512 -> LIMIT_EXCEEDED; bad subpixel_x -> INVALID_ARGUMENT */
    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 513.0f;
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
    rd.size_px = 32.0f;
    rd.subpixel_x = 4u;
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm), LNV_ERR_INVALID_ARGUMENT);
    rd.subpixel_x = 0u;

    /* Blank glyph (space, glyph 1): width=0, height=0, pixels=NULL */
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m.face, 1u, &rd, &bm_blank) == LNV_OK);
    LNV_CHECK_EQ_INT(bm_blank.width, 0u);
    LNV_CHECK_EQ_INT(bm_blank.height, 0u);
    LNV_CHECK(bm_blank.pixels == NULL);

    /* Square glyph ('A', glyph 34) at 40 px: 400x700/1000 * 40 = 16x28 px solid box! */
    rd.size_px = 40.0f;
    rd.hinting = LNV_GLYPH_HINTING_NONE;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm) == LNV_OK);
    LNV_CHECK(bm.width >= 15u && bm.width <= 18u);
    LNV_CHECK(bm.height >= 27u && bm.height <= 30u);
    LNV_CHECK(bm.pixels != NULL);
    LNV_CHECK(bm.top >= 26); /* y-up relative to pen position */
    /* Center pixel must be fully covered (255) */
    LNV_CHECK_EQ_INT(bm.pixels[(bm.height / 2u) * bm.pitch + (bm.width / 2u)], 255u);

    /* LIGHT hinting and subpixel_x = 2 succeed */
    {
        uint32_t w_none = bm.width;
        rd.hinting = LNV_GLYPH_HINTING_LIGHT;
        rd.subpixel_x = 2u;
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm) == LNV_OK);
        LNV_CHECK(bm.width >= w_none);
    }

    /* Synthetic bold widens the glyph; synthetic italic widens via 12 deg shear */
    {
        uint32_t base_w;
        rd.hinting = LNV_GLYPH_HINTING_NONE;
        rd.subpixel_x = 0u;
        rd.synthesis = 0u;
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm) == LNV_OK);
        base_w = bm.width;

        rd.synthesis = LNV_FONT_SYNTHETIC_BOLD;
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm_bold) == LNV_OK);
        LNV_CHECK(bm_bold.width > base_w);

        rd.synthesis = LNV_FONT_SYNTHETIC_ITALIC;
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm_italic) == LNV_OK);
        LNV_CHECK(bm_italic.width > base_w);
    }

    /* Glyph outline: passes lnv_path_validate, y-down (min_y ~ -70 for size 100), handles large size 2000 */
    LNV_REQUIRE(lnv_text_glyph_outline(eng, m.face, 34u, 100.0f, 0u, &path) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_path_validate(&path), LNV_OK);
    LNV_CHECK(path.verb_count >= 5u);
    LNV_CHECK(path.point_count >= 4u);
    {
        float min_y = 1e30f, max_y = -1e30f;
        uint32_t i;
        for (i = 0u; i < path.point_count; ++i) {
            if (path.points[i].y < min_y) min_y = path.points[i].y;
            if (path.points[i].y > max_y) max_y = path.points[i].y;
        }
        LNV_CHECK(fabsf(min_y - (-70.0f)) < 0.5f); /* y=700 up -> -70 down */
        LNV_CHECK(fabsf(max_y - 0.0f) < 0.5f);
    }
    LNV_REQUIRE(lnv_text_glyph_outline(eng, m.face, 34u, 2000.0f, LNV_FONT_SYNTHETIC_ITALIC, &path) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_path_validate(&path), LNV_OK);

    /* Off-owner-thread calls must return LNV_ERR_WRONG_THREAD */
    {
        OffThreadRasterArgs ota;
        LnvThread *th = NULL;
        memset(&ota, 0, sizeof(ota));
        ota.eng = eng;
        ota.face = m.face;
        LNV_REQUIRE(lnv_thread_create(NULL, off_thread_raster_fn, &ota, "off_raster", &th) == LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(ota.r_raster, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(ota.r_outline, LNV_ERR_WRONG_THREAD);
    }

    /* Borrowed font buffer lifetime regression (caught by fuzz_font under ASan):
     * freeing the borrowed buffer after lnv_font_collection_release and later loading an
     * identical font at a new address must never reuse a stale FT_Face pointing to freed memory. */
    lnv_font_collection_release(col);
    col = NULL;
    memset(ttf, 0xDD, sz);
    free(ttf);
    ttf = build_square_contour_ttf(&sz);
    src.data = ttf;
    src.data_size = sz;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);
    m = lnv_text_match_font_(col, &q, "en", 32.0f);
    LNV_REQUIRE(m.face != NULL);
    rd.size_px = 32.0f;
    rd.hinting = LNV_GLYPH_HINTING_NONE;
    rd.subpixel_x = 0u;
    rd.synthesis = 0u;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m.face, 34u, &rd, &bm) == LNV_OK);
    LNV_CHECK(bm.width > 0u && bm.height > 0u);
    LNV_CHECK_EQ_INT(bm.pixels[(bm.height / 2u) * bm.pitch + (bm.width / 2u)], 255u);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);

    lnv_tracking_allocator_stats(&tracker, &ast);
    LNV_CHECK_EQ_INT(ast.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(ast.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ---- 13. KI-041: Cross-style shaping context (Arabic cursive joining) & cache isolation ------ */

/* Minimal TrueType font with OpenType GSUB `arab` init/medi/fina SingleSubst lookups for U+0628
 * (Arabic letter Beh, dual-joining): nominal gid=1 -> init=2, medi=3, fina=4. */
static uint8_t *build_arabic_joining_ttf(size_t *out_size)
{
    static const char *const tags[11] = {
        "GSUB", "OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name", "post"};
    const uint16_t num_glyphs = 5u;
    uint8_t t_gsub[140];
    uint8_t t_os2[96], t_cmap[44], t_glyf[4] = {0}, t_head[54], t_hhea[36], t_maxp[32], t_name[64], t_post[32];
    uint8_t t_hmtx[20], t_loca[12];
    const uint8_t *tbls[11];
    size_t lens[11];
    size_t total, pos, i;
    uint8_t *buf;

    memset(t_gsub, 0, sizeof(t_gsub));
    w32(t_gsub + 0, 0x00010000u); /* GSUB v1.0 */
    w16(t_gsub + 4, 10u);         /* ScriptList */
    w16(t_gsub + 6, 34u);         /* FeatureList */
    w16(t_gsub + 8, 72u);         /* LookupList */
    /* ScriptList at 10 */
    w16(t_gsub + 10, 1u);
    memcpy(t_gsub + 12, "arab", 4u);
    w16(t_gsub + 16, 8u);         /* ScriptTable at 18 */
    w16(t_gsub + 18, 4u);         /* DefaultLangSys at 22 */
    w16(t_gsub + 20, 0u);
    w16(t_gsub + 22, 0u);         /* lookupOrder */
    w16(t_gsub + 24, 0xFFFFu);    /* reqFeatureIndex */
    w16(t_gsub + 26, 3u);         /* featureIndexCount */
    w16(t_gsub + 28, 0u);
    w16(t_gsub + 30, 1u);
    w16(t_gsub + 32, 2u);
    /* FeatureList at 34 */
    w16(t_gsub + 34, 3u);
    memcpy(t_gsub + 36, "fina", 4u); w16(t_gsub + 40, 20u); /* 54 */
    memcpy(t_gsub + 42, "init", 4u); w16(t_gsub + 46, 26u); /* 60 */
    memcpy(t_gsub + 48, "medi", 4u); w16(t_gsub + 52, 32u); /* 66 */
    w16(t_gsub + 56, 1u); w16(t_gsub + 58, 0u);
    w16(t_gsub + 62, 1u); w16(t_gsub + 64, 1u);
    w16(t_gsub + 68, 1u); w16(t_gsub + 70, 2u);
    /* LookupList at 72: 3 SingleSubst format-1 lookups mapping gid 1 -> fina(4), init(2), medi(3) */
    w16(t_gsub + 72, 3u);
    w16(t_gsub + 74, 8u);
    w16(t_gsub + 76, 28u);
    w16(t_gsub + 78, 48u);
    {
        static const uint16_t deltas[3] = {3u, 1u, 2u}; /* fina=+3 (4), init=+1 (2), medi=+2 (3) */
        for (i = 0u; i < 3u; ++i) {
            size_t lo = 80u + i * 20u;
            w16(t_gsub + lo + 0u, 1u);         /* LookupType = SingleSubst */
            w16(t_gsub + lo + 2u, 0u);         /* LookupFlag */
            w16(t_gsub + lo + 4u, 1u);         /* SubTableCount */
            w16(t_gsub + lo + 6u, 8u);         /* Subtable offset -> lo+8 */
            w16(t_gsub + lo + 8u, 1u);         /* SingleSubstFormat 1 */
            w16(t_gsub + lo + 10u, 6u);        /* Coverage offset -> lo+14 */
            w16(t_gsub + lo + 12u, deltas[i]); /* deltaGlyphID */
            w16(t_gsub + lo + 14u, 1u);        /* CoverageFormat 1 */
            w16(t_gsub + lo + 16u, 1u);        /* glyphCount */
            w16(t_gsub + lo + 18u, 1u);        /* glyphArray[0] = 1 */
        }
    }

    memset(t_os2, 0, sizeof(t_os2));
    w16(t_os2 + 0, 4u); w16(t_os2 + 2, 500u); w16(t_os2 + 4, 400u); w16(t_os2 + 6, 5u);
    w16(t_os2 + 62, 0x0040u); w16(t_os2 + 64, 0x0628u); w16(t_os2 + 66, 0x0628u);
    w16(t_os2 + 68, 800u); w16(t_os2 + 70, (uint16_t)(int16_t)-200);
    w16(t_os2 + 74, 800u); w16(t_os2 + 76, 200u);

    memset(t_cmap, 0, sizeof(t_cmap));
    w16(t_cmap + 2, 1u); w16(t_cmap + 4, 3u); w16(t_cmap + 6, 1u); w32(t_cmap + 8, 12u);
    w16(t_cmap + 12, 4u); w16(t_cmap + 14, 32u); w16(t_cmap + 18, 4u); w16(t_cmap + 20, 4u); w16(t_cmap + 22, 1u);
    w16(t_cmap + 26, 0x0628u); w16(t_cmap + 28, 0xFFFFu);
    w16(t_cmap + 32, 0x0628u); w16(t_cmap + 34, 0xFFFFu);
    w16(t_cmap + 36, (uint16_t)(1 - (int)0x0628)); w16(t_cmap + 38, 1u);

    memset(t_head, 0, sizeof(t_head));
    w32(t_head + 0, 0x00010000u); w32(t_head + 12, 0x5F0F3CF5u);
    w16(t_head + 16, 0x000Bu); w16(t_head + 18, 1000u);
    w16(t_head + 40, 600u); w16(t_head + 42, 800u); w16(t_head + 46, 8u); w16(t_head + 48, 2u);

    memset(t_hhea, 0, sizeof(t_hhea));
    w32(t_hhea + 0, 0x00010000u); w16(t_hhea + 4, 800u); w16(t_hhea + 6, (uint16_t)(int16_t)-200);
    w16(t_hhea + 10, 600u); w16(t_hhea + 34, num_glyphs);

    memset(t_hmtx, 0, sizeof(t_hmtx));
    for (i = 0u; i < num_glyphs; ++i) w16(t_hmtx + i * 4u, 500u);
    memset(t_loca, 0, sizeof(t_loca));

    memset(t_maxp, 0, sizeof(t_maxp));
    w32(t_maxp + 0, 0x00010000u); w16(t_maxp + 4, num_glyphs);

    memset(t_name, 0, sizeof(t_name));
    w16(t_name + 2, 1u); w16(t_name + 4, 18u); w16(t_name + 6, 3u); w16(t_name + 8, 1u);
    w16(t_name + 10, 0x0409u); w16(t_name + 12, 1u); w16(t_name + 14, 16u);
    w16(t_name + 18, 'A'); w16(t_name + 20, 'r'); w16(t_name + 22, 'a'); w16(t_name + 24, 'b');
    w16(t_name + 26, 'J'); w16(t_name + 28, 'o'); w16(t_name + 30, 'i'); w16(t_name + 32, 'n');

    memset(t_post, 0, sizeof(t_post));
    w32(t_post + 0, 0x00030000u); w16(t_post + 8, (uint16_t)(int16_t)-100); w16(t_post + 10, 60u);

    tbls[0] = t_gsub; lens[0] = sizeof(t_gsub);
    tbls[1] = t_os2;  lens[1] = sizeof(t_os2);
    tbls[2] = t_cmap; lens[2] = sizeof(t_cmap);
    tbls[3] = t_glyf; lens[3] = sizeof(t_glyf);
    tbls[4] = t_head; lens[4] = sizeof(t_head);
    tbls[5] = t_hhea; lens[5] = sizeof(t_hhea);
    tbls[6] = t_hmtx; lens[6] = sizeof(t_hmtx);
    tbls[7] = t_loca; lens[7] = sizeof(t_loca);
    tbls[8] = t_maxp; lens[8] = sizeof(t_maxp);
    tbls[9] = t_name; lens[9] = 34u;
    tbls[10] = t_post; lens[10] = sizeof(t_post);

    total = 12u + 11u * 16u;
    for (i = 0u; i < 11u; ++i) total += (lens[i] + 3u) & ~3u;
    buf = (uint8_t *)calloc(total, 1u);
    w32(buf + 0, 0x00010000u); w16(buf + 4, 11u); w16(buf + 6, 128u); w16(buf + 8, 3u); w16(buf + 10, 48u);
    pos = 12u + 11u * 16u;
    for (i = 0u; i < 11u; ++i) {
        uint8_t *rec = buf + 12u + i * 16u;
        memcpy(rec, tags[i], 4u);
        w32(rec + 4, sfnt_checksum(tbls[i], lens[i]));
        w32(rec + 8, (uint32_t)pos);
        w32(rec + 12, (uint32_t)lens[i]);
        memcpy(buf + pos, tbls[i], lens[i]);
        pos += (lens[i] + 3u) & ~3u;
    }
    *out_size = total;
    return buf;
}

static uint32_t collect_layout_glyphs(const LnvTextLayout *ly, uint32_t *out, uint32_t cap)
{
    uint32_t rc = lnv_text_layout_run_count(ly);
    uint32_t n = 0u, ri, gi;
    for (ri = 0u; ri < rc; ++ri) {
        LnvGlyphRun gr;
        if (!lnv_text_layout_run(ly, ri, &gr)) continue;
        for (gi = 0u; gi < gr.glyph_count && n < cap; ++gi) {
            out[n++] = gr.glyphs[gi];
        }
    }
    return n;
}

static void test_layout_style_boundary_context(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextStyle styles[2];
    LnvTextStyleRun runs[2];
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly_single = NULL, *ly_split = NULL, *ly_short = NULL;
    uint32_t g_single[16], g_split[16], g_short[16];
    uint32_t n_single, n_split, n_short, i;
    size_t sz = 0u;
    uint8_t *ttf = build_arabic_joining_ttf(&sz);
    /* Four Arabic Beh letters: "بببب" (8 UTF-8 bytes) */
    const char *word4 = "\xD8\xA8\xD8\xA8\xD8\xA8\xD8\xA8";
    const char *word2 = "\xD8\xA8\xD8\xA8";

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(styles, 0, sizeof(styles));
    styles[0].font.family = "ArabJoin";
    styles[0].size = 20.0f;
    styles[0].color = lnv_color8(255u, 255u, 255u, 255u);
    styles[1] = styles[0];
    styles[1].color = lnv_color8(255u, 80u, 80u, 255u);
    styles[1].size = 21.0f;                             /* which cuts the word; a colour alone does not */

    /* Prime shaping cache with standalone "بب" first (must produce [fina=4, init=2], NOT poison split "بب|بب"). */
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = word2;
    ld.text_len = 4u;
    ld.styles = &styles[0];
    ld.style_count = 1u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_short) == LNV_OK);
    n_short = collect_layout_glyphs(ly_short, g_short, 16u);
    LNV_REQUIRE(n_short == 2u);
    LNV_CHECK_EQ_INT(g_short[0], 4u); /* fina (visual left in RTL) */
    LNV_CHECK_EQ_INT(g_short[1], 2u); /* init (visual right in RTL) */
    lnv_text_layout_destroy(ly_short);

    /* Single-style 4-letter word: RTL visual order must be [fina=4, medi=3, medi=3, init=2]. */
    ld.text = word4;
    ld.text_len = 8u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_single) == LNV_OK);
    n_single = collect_layout_glyphs(ly_single, g_single, 16u);
    LNV_REQUIRE(n_single == 4u);
    LNV_CHECK_EQ_INT(g_single[0], 4u);
    LNV_CHECK_EQ_INT(g_single[1], 3u);
    LNV_CHECK_EQ_INT(g_single[2], 3u);
    LNV_CHECK_EQ_INT(g_single[3], 2u);

    /* Mid-word color split [0,4) style 0 + [4,8) style 1 must yield IDENTICAL glyph IDs (KI-041)! */
    runs[0].start = 0u; runs[0].end = 4u; runs[0].style = 0u;
    runs[1].start = 4u; runs[1].end = 8u; runs[1].style = 1u;
    ld.styles = styles;
    ld.style_count = 2u;
    ld.runs = runs;
    ld.run_count = 2u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_split) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly_split), 2u);
    n_split = collect_layout_glyphs(ly_split, g_split, 16u);
    LNV_REQUIRE(n_split == n_single);
    for (i = 0u; i < n_single; ++i) {
        LNV_CHECK_EQ_INT(g_split[i], g_single[i]);
    }
    lnv_text_layout_destroy(ly_split);
    lnv_text_layout_destroy(ly_single);

    /* Standalone "بب" after split layout must still return [fina=4, init=2] (cache key includes context). */
    ld.text = word2;
    ld.text_len = 4u;
    ld.styles = &styles[0];
    ld.style_count = 1u;
    ld.runs = NULL;
    ld.run_count = 0u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_short) == LNV_OK);
    n_short = collect_layout_glyphs(ly_short, g_short, 16u);
    LNV_REQUIRE(n_short == 2u);
    LNV_CHECK_EQ_INT(g_short[0], 4u);
    LNV_CHECK_EQ_INT(g_short[1], 2u);
    lnv_text_layout_destroy(ly_short);

    /* Also with the Arabic font of the system. That of macOS (Geeza Pro) has Apple's morx tables, with which a slice
     * does not come out as in the whole word: only what is shaped in one piece is right there (KI-072). */
    {
        const char *ar = "\xD9\x85\xD8\xAD\xD9\x85\xD8\xAF"; /* محمد (8 bytes) */
        LnvTextStyle s_sys[2];
        LnvTextStyleRun r_sys[2];
        memset(s_sys, 0, sizeof(s_sys));
        s_sys[0].font.family = "sans-serif";
        s_sys[0].size = 24.0f;
        s_sys[0].lang = "ar";
        s_sys[0].color = lnv_color8(255u, 255u, 255u, 255u);
        s_sys[1] = s_sys[0];
        s_sys[1].color = lnv_color8(80u, 200u, 255u, 255u);

        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = NULL;
        ld.text = ar;
        ld.text_len = 8u;
        ld.styles = &s_sys[0];
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_single) == LNV_OK);
        n_single = collect_layout_glyphs(ly_single, g_single, 16u);

        r_sys[0].start = 0u; r_sys[0].end = 4u; r_sys[0].style = 0u;
        r_sys[1].start = 4u; r_sys[1].end = 8u; r_sys[1].style = 1u;
        ld.styles = s_sys;
        ld.style_count = 2u;
        ld.runs = r_sys;
        ld.run_count = 2u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_split) == LNV_OK);
        n_split = collect_layout_glyphs(ly_split, g_split, 16u);

        LNV_CHECK_EQ_INT(n_split, n_single);
        for (i = 0u; i < n_single && i < n_split; ++i) {
            LNV_CHECK_EQ_INT(g_split[i], g_single[i]);
        }
        lnv_text_layout_destroy(ly_split);
        lnv_text_layout_destroy(ly_single);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

static void test_engine_context_and_face_ids(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng1 = NULL, *eng2 = NULL;
    LnvFontCollection *col1 = NULL, *col2 = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly1 = NULL, *ly2 = NULL;
    LnvGlyphRun run1, run2;
    uint32_t id1 = 0u, id2 = 0u;
    size_t sz = 0u;
    uint8_t *ttf = build_multi_range_ttf("DualEngFont", &sz);

    LNV_CHECK(lnv_text_engine_context(NULL) == NULL);
    LNV_CHECK(lnv_text_layout_engine(NULL) == NULL);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng1) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng2) == LNV_OK);
    LNV_CHECK(lnv_text_engine_context(eng1) == ctx);
    LNV_CHECK(lnv_text_engine_context(eng2) == ctx);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col1) == LNV_OK);
    LNV_REQUIRE(lnv_font_collection_create(eng2, &fcd, &col2) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "DualEngFont";
    st.size = 16.0f;
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col1;
    ld.text = "Hello";
    ld.text_len = 5u;
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_REQUIRE(lnv_text_layout_create(eng1, &ld, &ly1) == LNV_OK);
    LNV_CHECK(lnv_text_layout_engine(ly1) == eng1);

    ld.fonts = col2;
    LNV_REQUIRE(lnv_text_layout_create(eng2, &ld, &ly2) == LNV_OK);
    LNV_CHECK(lnv_text_layout_engine(ly2) == eng2);

    LNV_REQUIRE(lnv_text_layout_run(ly1, 0u, &run1));
    LNV_REQUIRE(lnv_text_layout_run(ly2, 0u, &run2));
    id1 = lnv_font_face_id(run1.face);
    id2 = lnv_font_face_id(run2.face);
    LNV_CHECK(id1 != 0u);
    LNV_CHECK(id2 != 0u);
    LNV_CHECK(id1 != id2);

    lnv_text_layout_destroy(ly2);
    lnv_text_layout_destroy(ly1);
    lnv_font_collection_release(col2);
    lnv_font_collection_release(col1);
    lnv_text_engine_destroy(eng2);
    lnv_text_engine_destroy(eng1);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* ---- 15. Color glyphs: face ownership, has_color, COLRv1 + double ref, COLRv0, CBDT/sbix, ---
 * ----     bombs/limits, UTS #51 Emoji presentation, and Windows seguiemj.ttf 51-glyph check -- */

typedef struct RefRgbaD {
    double r, g, b, a;
} RefRgbaD;

static double ref_clamp01(double v)
{
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static uint8_t ref_f2u8(double v)
{
    int iv = (int)(ref_clamp01(v) * 255.0 + 0.5);
    return (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
}

static RefRgbaD ref_premul_rgba8(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    double da = (double)a / 255.0;
    RefRgbaD o = {(double)r / 255.0 * da, (double)g / 255.0 * da, (double)b / 255.0 * da, da};
    return o;
}

static RefRgbaD ref_eval_3stop(int extend, double t, RefRgbaD c0, RefRgbaD c1, RefRgbaD c2)
{
    double u = t;
    if (extend == 0) {
        u = ref_clamp01(u);
    } else if (extend == 1) {
        u = u - floor(u);
    } else {
        u = u - 2.0 * floor(u * 0.5);
        if (u > 1.0) u = 2.0 - u;
    }
    if (u <= 0.5) {
        double f = u * 2.0;
        RefRgbaD o = {c0.r * (1.0 - f) + c1.r * f, c0.g * (1.0 - f) + c1.g * f,
                      c0.b * (1.0 - f) + c1.b * f, c0.a * (1.0 - f) + c1.a * f};
        return o;
    } else {
        double f = (u - 0.5) * 2.0;
        RefRgbaD o = {c1.r * (1.0 - f) + c2.r * f, c1.g * (1.0 - f) + c2.g * f,
                      c1.b * (1.0 - f) + c2.b * f, c1.a * (1.0 - f) + c2.a * f};
        return o;
    }
}

/* Independent double-precision W3C Compositing & Blending Level 1 reference for all 28 modes. */
static double ref_lum_d(double r, double g, double b) { return 0.3 * r + 0.59 * g + 0.11 * b; }
static double ref_sat_d(double r, double g, double b)
{
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    double mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    return mx - mn;
}

static void ref_clip_d(double *r, double *g, double *b)
{
    double l = ref_lum_d(*r, *g, *b);
    double n = *r < *g ? (*r < *b ? *r : *b) : (*g < *b ? *g : *b);
    double x = *r > *g ? (*r > *b ? *r : *b) : (*g > *b ? *g : *b);
    if (n < 0.0) {
        *r = l + ((*r - l) * l) / (l - n);
        *g = l + ((*g - l) * l) / (l - n);
        *b = l + ((*b - l) * l) / (l - n);
    }
    if (x > 1.0) {
        *r = l + ((*r - l) * (1.0 - l)) / (x - l);
        *g = l + ((*g - l) * (1.0 - l)) / (x - l);
        *b = l + ((*b - l) * (1.0 - l)) / (x - l);
    }
}

static void ref_set_lum_d(double *r, double *g, double *b, double l)
{
    double d = l - ref_lum_d(*r, *g, *b);
    *r += d; *g += d; *b += d;
    ref_clip_d(r, g, b);
}

static void ref_set_sat_d(double *r, double *g, double *b, double s)
{
    double *p[3] = {r, g, b}, *t;
    if (*p[0] > *p[1]) { t = p[0]; p[0] = p[1]; p[1] = t; }
    if (*p[1] > *p[2]) { t = p[1]; p[1] = p[2]; p[2] = t; }
    if (*p[0] > *p[1]) { t = p[0]; p[0] = p[1]; p[1] = t; }
    if (*p[2] > *p[0]) {
        *p[1] = ((*p[1] - *p[0]) * s) / (*p[2] - *p[0]);
        *p[2] = s;
    } else {
        *p[1] = 0.0;
        *p[2] = 0.0;
    }
    *p[0] = 0.0;
}

static double ref_sep_d(int mode, double cb, double cs)
{
    switch (mode) {
        case 13: return cb + cs - cb * cs;
        case 14: return cb <= 0.5 ? 2.0 * cb * cs : 1.0 - 2.0 * (1.0 - cb) * (1.0 - cs);
        case 15: return cb < cs ? cb : cs;
        case 16: return cb > cs ? cb : cs;
        case 17: return cb <= 0.0 ? 0.0 : (cs >= 1.0 ? 1.0 : (cb / (1.0 - cs) < 1.0 ? cb / (1.0 - cs) : 1.0));
        case 18: return cb >= 1.0 ? 1.0 : (cs <= 0.0 ? 0.0 : 1.0 - ((1.0 - cb) / cs < 1.0 ? (1.0 - cb) / cs : 1.0));
        case 19: return cs <= 0.5 ? 2.0 * cb * cs : 1.0 - 2.0 * (1.0 - cb) * (1.0 - cs);
        case 20:
            if (cs <= 0.5) return cb - (1.0 - 2.0 * cs) * cb * (1.0 - cb);
            return cb + (2.0 * cs - 1.0) * ((cb <= 0.25 ? ((16.0 * cb - 12.0) * cb + 4.0) * cb : sqrt(cb)) - cb);
        case 21: return fabs(cb - cs);
        case 22: return cb + cs - 2.0 * cb * cs;
        case 23: return cb * cs;
        default: return cs;
    }
}

static RefRgbaD ref_composite_d(int mode, RefRgbaD s, RefRgbaD d)
{
    RefRgbaD o = {0.0, 0.0, 0.0, 0.0};
    double isa = 1.0 - s.a, ida = 1.0 - d.a;
    switch (mode) {
        case 0: return o;
        case 1: return s;
        case 2: return d;
        case 3: o.r = s.r + d.r * isa; o.g = s.g + d.g * isa; o.b = s.b + d.b * isa; o.a = s.a + d.a * isa; return o;
        case 4: o.r = d.r + s.r * ida; o.g = d.g + s.g * ida; o.b = d.b + s.b * ida; o.a = d.a + s.a * ida; return o;
        case 5: o.r = s.r * d.a; o.g = s.g * d.a; o.b = s.b * d.a; o.a = s.a * d.a; return o;
        case 6: o.r = d.r * s.a; o.g = d.g * s.a; o.b = d.b * s.a; o.a = d.a * s.a; return o;
        case 7: o.r = s.r * ida; o.g = s.g * ida; o.b = s.b * ida; o.a = s.a * ida; return o;
        case 8: o.r = d.r * isa; o.g = d.g * isa; o.b = d.b * isa; o.a = d.a * isa; return o;
        case 9: o.r = s.r * d.a + d.r * isa; o.g = s.g * d.a + d.g * isa; o.b = s.b * d.a + d.b * isa; o.a = d.a; return o;
        case 10: o.r = d.r * s.a + s.r * ida; o.g = d.g * s.a + s.g * ida; o.b = d.b * s.a + s.b * ida; o.a = s.a; return o;
        case 11: o.r = s.r * ida + d.r * isa; o.g = s.g * ida + d.g * isa; o.b = s.b * ida + d.b * isa; o.a = s.a * ida + d.a * isa; return o;
        case 12: o.r = ref_clamp01(s.r + d.r); o.g = ref_clamp01(s.g + d.g); o.b = ref_clamp01(s.b + d.b); o.a = ref_clamp01(s.a + d.a); return o;
        default: break;
    }
    {
        double csr = s.a > 0.0 ? s.r / s.a : 0.0, csg = s.a > 0.0 ? s.g / s.a : 0.0, csb = s.a > 0.0 ? s.b / s.a : 0.0;
        double cbr = d.a > 0.0 ? d.r / d.a : 0.0, cbg = d.a > 0.0 ? d.g / d.a : 0.0, cbb = d.a > 0.0 ? d.b / d.a : 0.0;
        double br = 0.0, bg = 0.0, bb = 0.0;
        if (mode >= 13 && mode <= 23) {
            br = ref_sep_d(mode, cbr, csr);
            bg = ref_sep_d(mode, cbg, csg);
            bb = ref_sep_d(mode, cbb, csb);
        } else if (mode == 24) {
            br = csr; bg = csg; bb = csb;
            ref_set_sat_d(&br, &bg, &bb, ref_sat_d(cbr, cbg, cbb));
            ref_set_lum_d(&br, &bg, &bb, ref_lum_d(cbr, cbg, cbb));
        } else if (mode == 25) {
            br = cbr; bg = cbg; bb = cbb;
            ref_set_sat_d(&br, &bg, &bb, ref_sat_d(csr, csg, csb));
            ref_set_lum_d(&br, &bg, &bb, ref_lum_d(cbr, cbg, cbb));
        } else if (mode == 26) {
            br = csr; bg = csg; bb = csb;
            ref_set_lum_d(&br, &bg, &bb, ref_lum_d(cbr, cbg, cbb));
        } else if (mode == 27) {
            br = cbr; bg = cbg; bb = cbb;
            ref_set_lum_d(&br, &bg, &bb, ref_lum_d(csr, csg, csb));
        }
        o.r = ref_clamp01(ida * s.r + isa * d.r + s.a * d.a * br);
        o.g = ref_clamp01(ida * s.g + isa * d.g + s.a * d.a * bg);
        o.b = ref_clamp01(ida * s.b + isa * d.b + s.a * d.a * bb);
        o.a = ref_clamp01(s.a + d.a - s.a * d.a);
        return o;
    }
}

static bool px_near_rgba(const uint8_t *px, RefRgbaD ref, int tol)
{
    uint8_t ea = ref_f2u8(ref.a);
    uint8_t er = ref_f2u8(ref.r);
    uint8_t eg = ref_f2u8(ref.g);
    uint8_t eb = ref_f2u8(ref.b);
    if (er > ea) er = ea;
    if (eg > ea) eg = ea;
    if (eb > ea) eb = ea;
    return abs((int)px[0] - (int)er) <= tol && abs((int)px[1] - (int)eg) <= tol &&
           abs((int)px[2] - (int)eb) <= tol && abs((int)px[3] - (int)ea) <= tol;
}

static const LnvFontFace *load_single_face_from_ttf(LnvTextEngine *eng, const uint8_t *ttf, size_t sz,
                                                    LnvFontCollection **out_col)
{
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvFontQuery q;
    LnvTextMatchResult_ m;
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(eng, &fcd, out_col) != LNV_OK) return NULL;
    memset(&q, 0, sizeof(q));
    m = lnv_text_match_font_(*out_col, &q, "en", 32.0f);
    return m.face;
}

static void test_color_face_ownership_and_has_color(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng1 = NULL, *eng2 = NULL;
    LnvFontCollection *c_mono = NULL, *c_v1 = NULL, *c_v0 = NULL, *c_cbdt = NULL, *c_sbix = NULL;
    const LnvFontFace *f_mono, *f_v1, *f_v0, *f_cbdt, *f_sbix;
    size_t sz_mono = 0u, sz_v1 = 0u, sz_v0 = 0u, sz_cbdt = 0u, sz_sbix = 0u;
    uint8_t *t_mono = build_multi_range_ttf("OwnMono", &sz_mono);
    uint8_t *t_v1 = lnv_build_synth_colrv1_ttf("OwnV1", &sz_v1);
    uint8_t *t_v0 = lnv_build_synth_colrv0_ttf("OwnV0", &sz_v0);
    uint8_t *t_cbdt = lnv_build_synth_cbdt_ttf("OwnCBDT", &sz_cbdt);
    uint8_t *t_sbix = lnv_build_synth_sbix_ttf("OwnSbix", &sz_sbix);
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;
    LnvPathData path;

    LNV_CHECK(!lnv_font_face_has_color(NULL));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng1) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng2) == LNV_OK);

    f_mono = load_single_face_from_ttf(eng1, t_mono, sz_mono, &c_mono);
    f_v1 = load_single_face_from_ttf(eng1, t_v1, sz_v1, &c_v1);
    f_v0 = load_single_face_from_ttf(eng1, t_v0, sz_v0, &c_v0);
    f_cbdt = load_single_face_from_ttf(eng1, t_cbdt, sz_cbdt, &c_cbdt);
    f_sbix = load_single_face_from_ttf(eng1, t_sbix, sz_sbix, &c_sbix);
    LNV_REQUIRE(f_mono != NULL && f_v1 != NULL && f_v0 != NULL && f_cbdt != NULL && f_sbix != NULL);

    LNV_CHECK(!lnv_font_face_has_color(f_mono));
    LNV_CHECK(lnv_font_face_has_color(f_v1));
    LNV_CHECK(lnv_font_face_has_color(f_v0));
#if defined(LNV_HAS_IMAGE)
    LNV_CHECK(lnv_font_face_has_color(f_cbdt));
    LNV_CHECK(lnv_font_face_has_color(f_sbix));
#else
    LNV_CHECK(!lnv_font_face_has_color(f_cbdt));
    LNV_CHECK(!lnv_font_face_has_color(f_sbix));
#endif

    /* Face from eng1 passed to eng2 must be rejected with LNV_ERR_INVALID_ARGUMENT (RFC-0008 §7). */
    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 32.0f;
    rd.mode = LNV_GLYPH_RASTER_COLOR;
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng2, f_v1, TCF_V1_GID_SOLID, &rd, &bm), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_text_glyph_outline(eng2, f_v1, TCF_V1_GID_SOLID, 32.0f, 0u, &path), LNV_ERR_INVALID_ARGUMENT);

    lnv_font_collection_release(c_sbix);
    lnv_font_collection_release(c_cbdt);
    lnv_font_collection_release(c_v0);
    lnv_font_collection_release(c_v1);
    lnv_font_collection_release(c_mono);
    lnv_text_engine_destroy(eng2);
    lnv_text_engine_destroy(eng1);
    lnv_context_destroy(ctx);
    free(t_sbix);
    free(t_cbdt);
    free(t_v0);
    free(t_v1);
    free(t_mono);
}

static void test_color_colrv1_and_reference(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;
    LnvAllocStats st_before, st_after;
    size_t sz = 0u;
    uint8_t *ttf = lnv_build_synth_colrv1_ttf("RefV1", &sz);
    uint32_t m;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    /* 1. Solid + palette 0 / palette 1 / out-of-range palette -> 0 */
    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 64.0f;
    rd.mode = LNV_GLYPH_RASTER_COLOR;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_SOLID, &rd, &bm) == LNV_OK);
    LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
    LNV_CHECK_EQ_INT(bm.flags, 0u);
    LNV_CHECK_EQ_INT(bm.width, 64u);
    LNV_CHECK_EQ_INT(bm.height, 64u);
    {
        const uint8_t *center = bm.pixels + (size_t)32u * bm.pitch + 32u * 4u;
        LNV_CHECK(px_near_rgba(center, ref_premul_rgba8(240u, 40u, 40u, 255u), 1));
    }
    rd.palette = 1u;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_SOLID, &rd, &bm) == LNV_OK);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)32u * bm.pitch + 32u * 4u, ref_premul_rgba8(30u, 180u, 230u, 255u), 1));
    rd.palette = 99u; /* out of range -> palette 0 */
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_SOLID, &rd, &bm) == LNV_OK);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)32u * bm.pitch + 32u * 4u, ref_premul_rgba8(240u, 40u, 40u, 255u), 1));
    rd.palette = 0u;

    /* 2. Foreground 0xFFFF -> sets LNV_GLYPH_BITMAP_USES_FOREGROUND and reflects desc.foreground */
    rd.foreground = lnv_color8(40u, 200u, 120u, 128u);
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_FG, &rd, &bm) == LNV_OK);
    LNV_CHECK((bm.flags & LNV_GLYPH_BITMAP_USES_FOREGROUND) != 0u);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)32u * bm.pitch + 32u * 4u, ref_premul_rgba8(40u, 200u, 120u, 128u), 1));
    rd.foreground = lnv_color8(200u, 60u, 240u, 255u);
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_FG, &rd, &bm) == LNV_OK);
    LNV_CHECK((bm.flags & LNV_GLYPH_BITMAP_USES_FOREGROUND) != 0u);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)32u * bm.pitch + 32u * 4u, ref_premul_rgba8(200u, 60u, 240u, 255u), 1));

    /* 3. LinearGradient x (PAD, REPEAT, REFLECT) vs independent double-precision reference */
    {
        RefRgbaD c0 = ref_premul_rgba8(240u, 40u, 40u, 255u);
        RefRgbaD c1 = ref_premul_rgba8(250u, 210u, 40u, 128u);
        RefRgbaD c2 = ref_premul_rgba8(30u, 90u, 240u, 255u);
        int ext;
        for (ext = 0; ext < 3; ++ext) {
            uint32_t col_x;
            LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, (uint32_t)(TCF_V1_GID_LIN_PAD + ext), &rd, &bm) == LNV_OK);
            LNV_REQUIRE(bm.width == 64u && bm.height == 64u);
            for (col_x = 4u; col_x < 60u; col_x += 4u) {
                double lx = ((double)col_x + 0.5) * (1000.0 / 64.0);
                double t = (lx - 250.0) / 500.0;
                RefRgbaD exp = ref_eval_3stop(ext, t, c0, c1, c2);
                const uint8_t *px = bm.pixels + (size_t)32u * bm.pitch + (size_t)col_x * 4u;
                LNV_CHECK(px_near_rgba(px, exp, 2));
            }
        }
    }

    /* 4. RadialGradient x (PAD, REPEAT, REFLECT) vs independent double-precision reference */
    {
        RefRgbaD c0 = ref_premul_rgba8(240u, 40u, 40u, 255u);
        RefRgbaD c1 = ref_premul_rgba8(40u, 220u, 60u, 255u);
        RefRgbaD c2 = ref_premul_rgba8(30u, 90u, 240u, 255u);
        int ext;
        for (ext = 0; ext < 3; ++ext) {
            uint32_t col_x;
            LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, (uint32_t)(TCF_V1_GID_RAD_PAD + ext), &rd, &bm) == LNV_OK);
            LNV_REQUIRE(bm.width == 64u && bm.height == 64u);
            for (col_x = 6u; col_x < 58u; col_x += 4u) {
                double lx = ((double)col_x + 0.5) * (1000.0 / 64.0);
                double ly = (64.0 - 32.5) * (1000.0 / 64.0);
                double dpx = lx - 450.0, dpy = ly - 500.0;
                double dcx = 100.0, dcy = 0.0, dr = 300.0, r0 = 50.0;
                double a = dcx * dcx + dcy * dcy - dr * dr;
                double b = dpx * dcx + dpy * dcy + r0 * dr;
                double c = dpx * dpx + dpy * dpy - r0 * r0;
                double disc = b * b - a * c;
                const uint8_t *px = bm.pixels + (size_t)32u * bm.pitch + (size_t)col_x * 4u;
                if (disc >= 0.0) {
                    double sq = sqrt(disc);
                    double t1 = (b + sq) / a, t2 = (b - sq) / a;
                    double hi = t1 >= t2 ? t1 : t2, lo = t1 >= t2 ? t2 : t1;
                    double t = (r0 + hi * dr >= 0.0) ? hi : lo;
                    if (r0 + t * dr >= 0.0) {
                        LNV_CHECK(px_near_rgba(px, ref_eval_3stop(ext, t, c0, c1, c2), 2));
                    }
                }
            }
        }
    }

    /* 5. SweepGradient x (PAD incl. gap bisection, REPEAT, REFLECT) vs double-precision reference */
    {
        RefRgbaD c0 = ref_premul_rgba8(240u, 40u, 40u, 255u);
        RefRgbaD c1 = ref_premul_rgba8(40u, 220u, 60u, 255u);
        RefRgbaD c2 = ref_premul_rgba8(30u, 90u, 240u, 255u);
        /* Test angles: 90 deg (in sweep), 135 deg (mid), 180 deg, 270 deg (pad->end), 0 deg (pad->start) */
        static const double test_ang_deg[5] = {90.0, 135.0, 180.0, 270.0, 0.0};
        int ext, ai;
        for (ext = 0; ext < 3; ++ext) {
            LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, (uint32_t)(TCF_V1_GID_SWP_PAD + ext), &rd, &bm) == LNV_OK);
            LNV_REQUIRE(bm.width == 64u && bm.height == 64u);
            for (ai = 0; ai < 5; ++ai) {
                double rad = test_ang_deg[ai] * (3.14159265358979323846 / 180.0);
                uint32_t cx = (uint32_t)lround(32.0 + 18.0 * cos(rad));
                uint32_t cy = (uint32_t)lround(32.0 - 18.0 * sin(rad));
                double lx = ((double)cx + 0.5) * (1000.0 / 64.0) - 500.0;
                double ly = (64.0 - ((double)cy + 0.5)) * (1000.0 / 64.0) - 500.0;
                double ang = atan2(ly, lx) / (2.0 * 3.14159265358979323846);
                double delta, t;
                if (ang < 0.0) ang += 1.0;
                delta = ang - 0.125; /* start = 45 deg = 0.125 turns, span = 180 deg = 0.5 turns */
                delta = delta - floor(delta);
                if (ext == 0 && delta > 0.5) {
                    t = (delta > 0.75) ? 0.0 : 1.0;
                } else {
                    t = delta / 0.5;
                }
                LNV_CHECK(px_near_rgba(bm.pixels + (size_t)cy * bm.pitch + (size_t)cx * 4u,
                                       ref_eval_3stop(ext, t, c0, c1, c2), 2));
            }
        }
    }

    /* 6. Transforms showcase & ColrGlyph + ColrLayers + ClipBox */
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_TRANSFORMS, &rd, &bm) == LNV_OK);
    LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
    LNV_CHECK(bm.width == 64u && bm.height == 64u);

    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_COLR_GLYPH, &rd, &bm) == LNV_OK);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)8u * bm.pitch + 8u * 4u, ref_premul_rgba8(240u, 40u, 40u, 255u), 1));
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)32u * bm.pitch + 32u * 4u, ref_premul_rgba8(40u, 220u, 60u, 255u), 1));

    /* Synthetic italic widens the slanted COLR bitmap; synthetic bold is ignored on color. */
    {
        uint32_t plain_w = bm.width;
        rd.synthesis = LNV_FONT_SYNTHETIC_BOLD;
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_SOLID, &rd, &bm) == LNV_OK);
        LNV_CHECK_EQ_INT(bm.width, plain_w);
        rd.synthesis = LNV_FONT_SYNTHETIC_ITALIC;
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_SOLID, &rd, &bm) == LNV_OK);
        LNV_CHECK(bm.width > plain_w);
        rd.synthesis = 0u;
    }

    /* 7. All 28 W3C PaintComposite modes (0..27) vs independent double-precision reference */
    {
        RefRgbaD src = ref_premul_rgba8(220u, 90u, 40u, 204u);
        RefRgbaD dst = ref_premul_rgba8(40u, 140u, 210u, 178u);
        rd.size_px = 32.0f;
        for (m = 0u; m < 28u; ++m) {
            RefRgbaD exp = ref_composite_d((int)m, src, dst);
            const uint8_t *center;
            LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_COMP_BASE + m, &rd, &bm) == LNV_OK);
            LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
            LNV_REQUIRE(bm.width >= 16u && bm.height >= 16u);
            center = bm.pixels + (size_t)(bm.height / 2u) * bm.pitch + (size_t)(bm.width / 2u) * 4u;
            LNV_CHECK(px_near_rgba(center, exp, 1));
        }
    }

    /* 8. Glyph without COLR entry falls back to GRAY (LNV_GLYPH_BITMAP_A8) */
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_MONO, &rd, &bm) == LNV_OK);
    LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_A8);
    LNV_CHECK(bm.width > 0u && bm.height > 0u);

    /* 9. Steady-state zero allocations: after warm-up at 64 px, repeated COLRv1 rasterizations
     *    at <= 64 px must reuse engine->color_scratch & engine->raster_buf with 0 new allocs! */
    rd.size_px = 64.0f;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_COMP_BASE + 19u, &rd, &bm) == LNV_OK);
    lnv_tracking_allocator_stats(&tracker, &st_before);
    for (m = 1u; m <= 13u; ++m) {
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, m, &rd, &bm) == LNV_OK);
    }
    lnv_tracking_allocator_stats(&tracker, &st_after);
    LNV_CHECK_EQ_INT(st_after.total_count, st_before.total_count);

    /* 10. Oversized color scratch trim (PR #70 follow-up): a 512 px composite glyph needs > 12 MiB of
     *     compositor scratch (> 4 MiB threshold); after the call returns, engine->color_scratch must be
     *     released while out_bitmap->pixels (in raster_buf) stays valid and live_bytes stays < 4 MiB. */
    rd.size_px = 512.0f;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, TCF_V1_GID_COMP_BASE + 3u, &rd, &bm) == LNV_OK);
    LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
    LNV_CHECK_EQ_INT(bm.width, 512u);
    LNV_CHECK_EQ_INT(bm.height, 512u);
    LNV_CHECK(bm.pixels != NULL && bm.pixels[(256u * 512u + 256u) * 4u + 3u] > 200u);
    LNV_CHECK(eng->color_scratch == NULL);
    LNV_CHECK_EQ_INT(eng->color_scratch_cap, (size_t)0);
    lnv_tracking_allocator_stats(&tracker, &st_after);
    LNV_CHECK(st_after.live_bytes < (4u << 20));

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);

    lnv_tracking_allocator_stats(&tracker, &st_after);
    LNV_CHECK_EQ_INT(st_after.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(st_after.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

static void test_color_colrv1_var_and_colrv0(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col_var = NULL, *col_v0 = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvFontQuery q;
    LnvTextMatchResult_ m400, m900;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm400, bm900, bm;
    const LnvFontFace *f_v0;
    size_t sz_var = 0u, sz_v0 = 0u;
    uint8_t *t_var = lnv_build_synth_colrv1_var_ttf("VarV1", &sz_var);
    uint8_t *t_v0 = lnv_build_synth_colrv0_ttf("TestV0", &sz_v0);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    /* Variable COLRv1: wght=400 (dx=0, alpha=0.5) vs wght=900 (dx=+500 -> +32 px, alpha=1.0). */
    memset(&src, 0, sizeof(src));
    src.data = t_var;
    src.data_size = sz_var;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_var) == LNV_OK);

    memset(&q, 0, sizeof(q));
    q.family = "VarV1";
    q.weight = 400u;
    m400 = lnv_text_match_font_(col_var, &q, "en", 64.0f);
    q.weight = 900u;
    m900 = lnv_text_match_font_(col_var, &q, "en", 64.0f);
    LNV_REQUIRE(m400.face != NULL && m900.face != NULL);
    LNV_CHECK(lnv_font_face_id(m400.face) != lnv_font_face_id(m900.face));

    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 64.0f;
    rd.mode = LNV_GLYPH_RASTER_COLOR;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m400.face, 1u, &rd, &bm400) == LNV_OK);
    LNV_CHECK_EQ_INT(bm400.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
    {
        uint8_t a400 = bm400.pixels[(size_t)(bm400.height / 2u) * bm400.pitch + (size_t)(bm400.width / 2u) * 4u + 3u];
        int32_t left400 = bm400.left;
        LNV_CHECK(abs((int)a400 - 128) <= 2);

        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, m900.face, 1u, &rd, &bm900) == LNV_OK);
        LNV_CHECK_EQ_INT(bm900.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
        {
            uint8_t a900 = bm900.pixels[(size_t)(bm900.height / 2u) * bm900.pitch + (size_t)(bm900.width / 2u) * 4u + 3u];
            LNV_CHECK(abs((int)a900 - 255) <= 1);
            LNV_CHECK(abs((bm900.left - left400) - 32) <= 1);
        }
    }

    /* COLRv0: 2-layer red outer + blue inner, foreground 0xFFFF, and mono fallback to A8. */
    f_v0 = load_single_face_from_ttf(eng, t_v0, sz_v0, &col_v0);
    LNV_REQUIRE(f_v0 != NULL);
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, f_v0, 1u, &rd, &bm) == LNV_OK);
    LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
    LNV_CHECK_EQ_INT(bm.flags, 0u);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)4u * bm.pitch + 4u * 4u, ref_premul_rgba8(240u, 30u, 30u, 255u), 1));
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)32u * bm.pitch + 32u * 4u, ref_premul_rgba8(30u, 80u, 240u, 255u), 1));

    rd.foreground = lnv_color8(20u, 220u, 180u, 200u);
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, f_v0, 2u, &rd, &bm) == LNV_OK);
    LNV_CHECK((bm.flags & LNV_GLYPH_BITMAP_USES_FOREGROUND) != 0u);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)32u * bm.pitch + 32u * 4u, ref_premul_rgba8(20u, 220u, 180u, 200u), 1));

    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, f_v0, 3u, &rd, &bm) == LNV_OK);
    LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_A8);

    lnv_font_collection_release(col_v0);
    lnv_font_collection_release(col_var);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(t_v0);
    free(t_var);
}

static void test_color_cbdt_and_sbix(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *c_cbdt = NULL, *c_sbix = NULL;
    const LnvFontFace *f_cbdt, *f_sbix;
    size_t sz_cbdt = 0u, sz_sbix = 0u;
    uint8_t *t_cbdt = lnv_build_synth_cbdt_ttf("TestCBDT", &sz_cbdt);
    uint8_t *t_sbix = lnv_build_synth_sbix_ttf("TestSbix", &sz_sbix);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    f_cbdt = load_single_face_from_ttf(eng, t_cbdt, sz_cbdt, &c_cbdt);
    f_sbix = load_single_face_from_ttf(eng, t_sbix, sz_sbix, &c_sbix);
    LNV_REQUIRE(f_cbdt != NULL && f_sbix != NULL);

#if defined(LNV_HAS_IMAGE)
    {
        static const float sizes[4] = {24.0f, 32.0f, 48.0f, 96.0f};
        const LnvFontFace *faces[2];
        int fi, si;
        faces[0] = f_cbdt;
        faces[1] = f_sbix;

        for (fi = 0; fi < 2; ++fi) {
            for (si = 0; si < 4; ++si) {
                LnvGlyphRasterDesc rd;
                LnvGlyphBitmap bm;
                uint32_t qx0, qx1, qy0, qy1;
                rd = lnv_glyph_raster_desc_default();
                rd.size_px = sizes[si];
                rd.mode = LNV_GLYPH_RASTER_COLOR;
                LNV_REQUIRE(lnv_text_rasterize_glyph(eng, faces[fi], 1u, &rd, &bm) == LNV_OK);
                LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
                LNV_CHECK_EQ_INT(bm.flags, 0u);
                LNV_CHECK(abs((int)bm.width - (int)sizes[si]) <= 1);
                LNV_CHECK(abs((int)bm.height - (int)sizes[si]) <= 1);
                qx0 = bm.width / 4u;
                qx1 = (bm.width * 3u) / 4u;
                qy0 = bm.height / 4u;
                qy1 = (bm.height * 3u) / 4u;
                LNV_CHECK(px_near_rgba(bm.pixels + (size_t)qy0 * bm.pitch + (size_t)qx0 * 4u,
                                       ref_premul_rgba8(240u, 30u, 30u, 255u), 2));
                LNV_CHECK(px_near_rgba(bm.pixels + (size_t)qy0 * bm.pitch + (size_t)qx1 * 4u,
                                       ref_premul_rgba8(30u, 220u, 50u, 255u), 2));
                LNV_CHECK(px_near_rgba(bm.pixels + (size_t)qy1 * bm.pitch + (size_t)qx0 * 4u,
                                       ref_premul_rgba8(30u, 80u, 240u, 255u), 2));
                LNV_CHECK(px_near_rgba(bm.pixels + (size_t)qy1 * bm.pitch + (size_t)qx1 * 4u,
                                       ref_premul_rgba8(250u, 200u, 40u, 128u), 2));
            }
        }
    }
#else
    /* ADR-0005 decision 14: when Image is disabled, bitmap-only color glyphs count as uncovered. */
    {
        uint32_t cp_b = 'B';
        uint32_t cp_s = 'S';
        LNV_CHECK(!lnv_text_face_covers_cluster_(f_cbdt, &cp_b, 1u));
        LNV_CHECK(!lnv_text_face_covers_cluster_(f_sbix, &cp_s, 1u));
    }
#endif

    lnv_font_collection_release(c_sbix);
    lnv_font_collection_release(c_cbdt);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(t_sbix);
    free(t_cbdt);
}

#if defined(LNV_HAS_IMAGE)
/* 16 x 16, one colour. */
static const uint8_t k_red_jpeg[] = {
    0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43,
    0x00, 0x1B, 0x12, 0x14, 0x17, 0x14, 0x11, 0x1B, 0x17, 0x16, 0x17, 0x1E, 0x1C, 0x1B, 0x20, 0x28, 0x42, 0x2B, 0x28, 0x25, 0x25, 0x28, 0x51, 0x3A,
    0x3D, 0x30, 0x42, 0x60, 0x55, 0x65, 0x64, 0x5F, 0x55, 0x5D, 0x5B, 0x6A, 0x78, 0x99, 0x81, 0x6A, 0x71, 0x90, 0x73, 0x5B, 0x5D, 0x85, 0xB5, 0x86,
    0x90, 0x9E, 0xA3, 0xAB, 0xAD, 0xAB, 0x67, 0x80, 0xBC, 0xC9, 0xBA, 0xA6, 0xC7, 0x99, 0xA8, 0xAB, 0xA4, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0x1C, 0x1E,
    0x1E, 0x28, 0x23, 0x28, 0x4E, 0x2B, 0x2B, 0x4E, 0xA4, 0x6E, 0x5D, 0x6E, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4,
    0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4,
    0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xA4, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x10, 0x00, 0x10, 0x03,
    0x01, 0x11, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00, 0x15, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0xFF, 0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xC4, 0x00, 0x16, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x03, 0x05, 0xFF, 0xC4, 0x00, 0x14, 0x11, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00, 0x85, 0x06, 0xC0, 0x00, 0x00, 0xFF,
    0xD9,
};

/* What sbix calls "jpg " is allowed, and HarfBuzz gives only "png "; what is called "png " and is a JPEG is broken. Neither is drawn as an
 * empty place: the outline is there (KI-2286). It is for a glyph without a picture as well, like the letters of a font with emoji. */
static void test_color_sbix_other_formats(void)
{
    uint32_t round;
    for (round = 0u; round < 2u; ++round) {
        LnvContext *ctx = NULL;
        LnvTextEngine *eng = NULL;
        LnvFontCollection *col = NULL;
        const LnvFontFace *face;
        LnvGlyphRasterDesc rd = lnv_glyph_raster_desc_default();
        LnvGlyphBitmap bm;
        size_t size = 0u, i;
        uint32_t found = 0u;
        uint8_t *ttf = lnv_build_synth_sbix_glyf_ttf("OtherSbix", true, &size);
        for (i = 0u; ttf != NULL && i + 4u + sizeof(k_red_jpeg) <= size; ++i) {
            if (memcmp(ttf + i, "png ", 4u) != 0) continue;
            found += 1u;
            if (round == 0u) memcpy(ttf + i, "jpg ", 4u);
            memcpy(ttf + i + 4u, k_red_jpeg, sizeof(k_red_jpeg));
        }
        LNV_REQUIRE(found == 2u);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
        face = load_single_face_from_ttf(eng, ttf, size, &col);
        LNV_REQUIRE(face != NULL);
        rd.size_px = 32.0f;
        rd.mode = LNV_GLYPH_RASTER_COLOR;
        if (round == 1u) {
            LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 1u, &rd, &bm), LNV_ERR_INVALID_DATA);
            rd.mode = LNV_GLYPH_RASTER_GRAY;                                 /* what Render2D does then (RFC-0008 §8) */
        }
        LNV_CHECK_OK(lnv_text_rasterize_glyph(eng, face, 1u, &rd, &bm));
        LNV_REQUIRE(bm.pixels != NULL);
        LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_A8);
        LNV_CHECK(bm.width > 8u && bm.height > 8u && bm.pixels[bm.pitch * (bm.height / 2u) + bm.width / 2u] == 255u);
        rd.mode = LNV_GLYPH_RASTER_COLOR;
        LNV_CHECK_OK(lnv_text_rasterize_glyph(eng, face, 0u, &rd, &bm));     /* has no picture in either strike */
        LNV_REQUIRE(bm.pixels != NULL);
        LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_A8);
        LNV_CHECK(bm.width > 8u && bm.height > 8u);
        lnv_font_collection_release(col);
        lnv_text_engine_destroy(eng);
        lnv_context_destroy(ctx);
        free(ttf);
    }
}
#endif

static void test_color_bombs_and_limits(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;
    size_t sz = 0u;
    uint8_t *ttf = lnv_build_synth_colrv1_bombs_ttf("TestBombs", &sz);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 32.0f;
    rd.mode = LNV_GLYPH_RASTER_COLOR;

    /* GID 1: PaintColrGlyph cycle -> INVALID_DATA */
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 1u, &rd, &bm), LNV_ERR_INVALID_DATA);
    /* GID 3: Direct paint offset cycle -> INVALID_DATA */
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 3u, &rd, &bm), LNV_ERR_INVALID_DATA);
    /* GID 4: Depth bomb (40 > 32) -> LIMIT_EXCEEDED */
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 4u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
    /* GID 5: Paint-count DAG bomb (> 65536 visits) -> LIMIT_EXCEEDED */
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 5u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
    /* GID 6: Stop-count bomb (1025 > 1024) -> LIMIT_EXCEEDED */
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 6u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
    /* GID 7: Valid neighbor still succeeds cleanly! */
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, 7u, &rd, &bm) == LNV_OK);
    LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
    LNV_CHECK(px_near_rgba(bm.pixels + (size_t)16u * bm.pitch + 16u * 4u, ref_premul_rgba8(50u, 200u, 80u, 255u), 1));

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* Regression for KI-068 (G-07 Round 1 font timeout-cff50317... & slow-unit-76078513...):
 * exponential COLRv1 DAG must hit the internal pixel workload budget max(2^24, 256 * canvas_area)
 * with LNV_ERR_LIMIT_EXCEEDED before exhausting all 65536 paint visits, and recorded work must
 * never exceed the budget (no wall-clock timing assertion). */
static void test_color_colrv1_pixel_budget(void)
{
    static const float k_sizes[3] = {16.0f, 32.0f, 64.0f};
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;
    size_t sz = 0u;
    uint32_t i;
    uint8_t *ttf = lnv_build_synth_colrv1_bombs_ttf("BudgetBombs", &sz);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    for (i = 0u; i < 3u; ++i) {
        rd = lnv_glyph_raster_desc_default();
        rd.size_px = k_sizes[i];
        rd.mode = LNV_GLYPH_RASTER_COLOR;
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 5u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(eng->last_color_pixel_budget, LNV_TEXT_COLOR_PIXEL_BUDGET_MIN);
        LNV_CHECK(eng->last_color_pixel_work > 0u);
        LNV_CHECK(eng->last_color_pixel_work <= eng->last_color_pixel_budget);
        LNV_CHECK(eng->last_color_paints_visited < LNV_TEXT_MAX_COLOR_PAINTS);
    }

    /* Valid glyph (GID 7) still rasterizes cleanly well within budget. */
    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 64.0f;
    rd.mode = LNV_GLYPH_RASTER_COLOR;
    LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, 7u, &rd, &bm) == LNV_OK);
    LNV_CHECK(eng->last_color_pixel_work > 0u);
    LNV_CHECK(eng->last_color_pixel_work <= eng->last_color_pixel_budget);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

static void test_emoji_presentation_uts51(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource srcs[2];
    LnvFontCollectionDesc fcd;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    LnvGlyphRun run;
    size_t sz_m = 0u, sz_c = 0u;
    uint8_t *t_m = lnv_build_synth_emoji_pres_ttf("MonoEmojiTest", false, &sz_m);
    uint8_t *t_c = lnv_build_synth_emoji_pres_ttf("ColorEmojiTest", true, &sz_c);

    static const struct {
        const char *utf8;
        bool want_color;
    } cases[] = {
        {"A", false},                                                  /* plain ASCII -> text */
        {"\xE2\x9D\xA4\xEF\xB8\x8E", false},                          /* U+2764 U+FE0E (VS15) -> text */
        {"\xE2\x9D\xA4\xEF\xB8\x8F", true},                           /* U+2764 U+FE0F (VS16) -> color */
        {"\xF0\x9F\x98\x80", true},                                    /* U+1F600 (Emoji_Presentation=Yes) -> color */
        {"\xF0\x9F\x98\x80\xEF\xB8\x8E", false},                      /* U+1F600 U+FE0E (VS15 override) -> text */
        {"\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7", true}, /* ZWJ family -> color */
        {"\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8", true},                   /* US flag regional indicator pair -> color */
        {"1\xE2\x83\xA3", true},                                       /* keycap 1 + U+20E3 -> color */
        {"\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD", true},                   /* thumbs up + skin tone -> color */
    };
    size_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(srcs, 0, sizeof(srcs));
    srcs[0].data = t_m; srcs[0].data_size = sz_m;
    srcs[1].data = t_c; srcs[1].data_size = sz_c;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = srcs;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "MonoEmojiTest, ColorEmojiTest";
    st.size = 24.0f;
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = cases[i].utf8;
        ld.text_len = strlen(cases[i].utf8);
        ld.styles = &st;
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_run_count(ly) >= 1u);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &run));
        LNV_CHECK_EQ_INT(lnv_font_face_has_color(run.face) ? 1 : 0, cases[i].want_color ? 1 : 0);
        lnv_text_layout_destroy(ly);
    }

    /* Even if the color font is listed first, VS15 (U+FE0E) skips color fonts when a non-color face covers it! */
    st.font.family = "ColorEmojiTest, MonoEmojiTest";
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = "\xE2\x9D\xA4\xEF\xB8\x8E";
    ld.text_len = strlen(ld.text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &run));
    LNV_CHECK(!lnv_font_face_has_color(run.face));
    lnv_text_layout_destroy(ly);

#if defined(_WIN32) || (defined(__APPLE__) && defined(LNV_HAS_IMAGE))
    /* System fonts: grinning face selects color emoji font (has_color=true), while heart+VS15 selects non-color. */
    {
#if defined(_WIN32)
        st.font.family = "Segoe UI";
#else
        st.font.family = "system-ui";
#endif
        ld.fonts = NULL;
        ld.text = "\xF0\x9F\x98\x80"; /* 😀 */
        ld.text_len = strlen(ld.text);
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &run));
        LNV_CHECK(lnv_font_face_has_color(run.face));
        lnv_text_layout_destroy(ly);

        ld.text = "\xE2\x9D\xA4\xEF\xB8\x8E"; /* ❤︎ */
        ld.text_len = strlen(ld.text);
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &run));
        LNV_CHECK(!lnv_font_face_has_color(run.face));
        lnv_text_layout_destroy(ly);
    }
#endif

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(t_c);
    free(t_m);
}

#if defined(_WIN32)
static void test_win_seguiemj_51_glyphs(void)
{
    /* 48 PoC-T2 emoji sequences + 3 audit emoji (ice cream cone, wind chime, curly-haired woman). */
    static const char *const k_emoji[51] = {
        "\xF0\x9F\x98\x80", "\xF0\x9F\x98\x82", "\xF0\x9F\xA5\xB0", "\xF0\x9F\x98\x8E", "\xF0\x9F\xA4\xAF",
        "\xF0\x9F\xA5\xB6", "\xF0\x9F\xA4\xA0", "\xF0\x9F\xA5\xBA", "\xF0\x9F\xAB\xA0", "\xF0\x9F\x98\x88",
        "\xF0\x9F\x91\x8D", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBB", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD",
        "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBF", "\xF0\x9F\x91\x8B", "\xF0\x9F\x91\x8B\xF0\x9F\x8F\xBE",
        "\xF0\x9F\x99\x8F", "\xF0\x9F\x99\x8F\xF0\x9F\x8F\xBC",
        "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6",
        "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB", "\xF0\x9F\xA7\x91\xE2\x80\x8D\xF0\x9F\x9A\x80",
        "\xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x8C\x88",
        "\xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xE2\x9A\xA7\xEF\xB8\x8F",
        "\xF0\x9F\x90\x88\xE2\x80\x8D\xE2\xAC\x9B", "\xE2\x9D\xA4\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x94\xA5",
        "\xF0\x9F\x98\xAE\xE2\x80\x8D\xF0\x9F\x92\xA8",
        "\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8", "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5", "\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3",
        "\xF0\x9F\x87\xAC\xF0\x9F\x87\xA7", "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA", "\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7",
        "\xF0\x9F\x8C\x88", "\xF0\x9F\x94\xA5", "\xF0\x9F\x92\x8E", "\xF0\x9F\x8E\xA8",
        "\xF0\x9F\x9A\x80", "\xF0\x9F\x8E\xB8", "\xF0\x9F\x8C\xB8", "\xF0\x9F\x8D\x95",
        "\xE2\x9A\xBD", "\xF0\x9F\x8F\x86", "\xF0\x9F\x8E\x89", "\xF0\x9F\x94\xAE",
        "\xF0\x9F\xA6\x8B", "\xF0\x9F\x8C\x8D", "\xE2\x98\x80\xEF\xB8\x8F", "\xF0\x9F\x8C\x99",
        "\xF0\x9F\x8D\xA6", "\xF0\x9F\x8E\x90", "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\xA6\xB1"
    };
    const char *font_path = "C:/Windows/Fonts/seguiemj.ttf";
    FILE *fp = fopen(font_path, "rb");
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvTextStyle st;
    uint32_t i, color_ok = 0u;

    if (fp == NULL) return; /* Skip cleanly if system font is absent. */
    fclose(fp);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.path = font_path;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "Segoe UI Emoji";
    st.size = 32.0f;
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    for (i = 0u; i < 51u; ++i) {
        LnvTextLayoutDesc ld;
        LnvTextLayout *ly = NULL;
        LnvGlyphRun run;
        LnvGlyphRasterDesc rd;
        LnvGlyphBitmap bm;
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = k_emoji[i];
        ld.text_len = strlen(k_emoji[i]);
        ld.styles = &st;
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &run));
        LNV_REQUIRE(run.glyph_count >= 1u);

        rd = lnv_glyph_raster_desc_default();
        rd.size_px = 32.0f;
        rd.mode = LNV_GLYPH_RASTER_COLOR;
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, run.face, run.glyphs[0], &rd, &bm) == LNV_OK);
        LNV_CHECK(bm.width > 0u && bm.height > 0u && bm.pixels != NULL);
        if (bm.format == LNV_GLYPH_BITMAP_RGBA8_PREMUL) color_ok++;
        lnv_text_layout_destroy(ly);
    }
    LNV_CHECK(color_ok >= 44u);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
}
#endif

static void test_rfc0021_glyph_raster_desc_versioning(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face = NULL;
    size_t sz = 0u;
    uint8_t *ttf = build_square_contour_ttf(&sz);
    LnvGlyphBitmap bm;
    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    /* 1. size == 0 rejected */
    {
        LnvGlyphRasterDesc rd = lnv_glyph_raster_desc_default();
        rd.size = 0u;
        rd.size_px = 24.0f;
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 34u, &rd, &bm), LNV_ERR_INVALID_ARGUMENT);
    }

    /* 2. size == LNV_GLYPH_RASTER_DESC_SIZE_1_0 - 1 in ASan heap-redzone buffer rejected with zero OOB reads */
    {
        void *small_rd = malloc(LNV_GLYPH_RASTER_DESC_SIZE_1_0 - 1u);
        uint32_t bad_sz = (uint32_t)(LNV_GLYPH_RASTER_DESC_SIZE_1_0 - 1u);
        LNV_REQUIRE(small_rd != NULL);
        memset(small_rd, 0xA5, LNV_GLYPH_RASTER_DESC_SIZE_1_0 - 1u);
        memcpy(small_rd, &bad_sz, sizeof(bad_sz));
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 34u, (const LnvGlyphRasterDesc *)small_rd, &bm),
                         LNV_ERR_INVALID_ARGUMENT);
        free(small_rd);
    }

    /* 3. Exact LNV_GLYPH_RASTER_DESC_SIZE_1_0 heap buffer bordering ASan redzone works */
    {
        LnvGlyphRasterDesc *rd = (LnvGlyphRasterDesc *)malloc(LNV_GLYPH_RASTER_DESC_SIZE_1_0);
        LNV_REQUIRE(rd != NULL);
        *rd = lnv_glyph_raster_desc_default();
        rd->size = LNV_GLYPH_RASTER_DESC_SIZE_1_0;
        rd->size_px = 24.0f;
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 34u, rd, &bm), LNV_OK);
        LNV_CHECK(bm.width > 0u && bm.height > 0u);
        free(rd);
    }

    /* 4. Forward larger size & grown 1.1+ layout check */
    {
        typedef struct GrownGlyphRasterDesc_ { LnvGlyphRasterDesc base; uint64_t future_axis; } GrownGlyphRasterDesc_;
        GrownGlyphRasterDesc_ big_rd;
        LNV_STATIC_ASSERT(LNV_SIZE_THROUGH(GrownGlyphRasterDesc_, base.palette) == LNV_GLYPH_RASTER_DESC_SIZE_1_0,
                          "frozen 1.0 glyph raster desc size");
        LNV_STATIC_ASSERT(LNV_GLYPH_RASTER_DESC_SIZE_1_0 < sizeof(GrownGlyphRasterDesc_),
                          "grown glyph raster desc larger than 1.0");
        big_rd.base = lnv_glyph_raster_desc_default();
        big_rd.base.size = LNV_GLYPH_RASTER_DESC_SIZE_1_0;
        LNV_CHECK(!LNV_DESC_HAS(&big_rd.base, GrownGlyphRasterDesc_, future_axis));
        big_rd.base.size = (uint32_t)sizeof(big_rd);
        LNV_CHECK(LNV_DESC_HAS(&big_rd.base, GrownGlyphRasterDesc_, future_axis));
        big_rd.base.size_px = 24.0f;
        big_rd.future_axis = 0x123456789ABCDEF0ull;
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 34u, &big_rd.base, &bm), LNV_OK);
        LNV_CHECK(bm.width > 0u && bm.height > 0u);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* ---- T5-QA-01 regressions (Gemini review triage, docs/security/2026-12-14-gemini-triage-text-docs.md) */

/* Allocator that refuses any single request above `cap` bytes (instead of handing a multi-GiB
 * request to the system allocator) and records the largest request it saw. */
typedef struct QaCappedAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *parent;
    size_t cap;
    size_t largest;
} QaCappedAlloc_;

static void *qa_capped_alloc_(void *user, size_t size, size_t align)
{
    QaCappedAlloc_ *c = (QaCappedAlloc_ *)user;
    if (size > c->largest) c->largest = size;
    if (size > c->cap) return NULL;
    return lnv_alloc(c->parent, size, align);
}

static void *qa_capped_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    QaCappedAlloc_ *c = (QaCappedAlloc_ *)user;
    if (new_size > c->largest) c->largest = new_size;
    if (new_size > c->cap) return NULL;
    return lnv_realloc(c->parent, ptr, old_size, new_size, align);
}

static void qa_capped_free_(void *user, void *ptr, size_t size, size_t align)
{
    QaCappedAlloc_ *c = (QaCappedAlloc_ *)user;
    lnv_free(c->parent, ptr, size, align);
}

/* 09#1: fallback_cache_entries has an upper bound, and the open-addressing index always keeps at
 * least half of its buckets empty (a full table made every probe loop forever under the lock). */
static void test_fallback_cache_entries_bounds(void)
{
    static const uint32_t k_bad[3] = {LNV_TEXT_MAX_FALLBACK_CACHE_ENTRIES + 1u, 0x80000008u, UINT32_MAX};
    LnvTrackingAllocator tracker;
    QaCappedAlloc_ capped;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvTextEngineDesc ed;
    LnvAllocStats st;
    uint32_t i;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    memset(&capped, 0, sizeof(capped));
    capped.iface.size = (uint32_t)sizeof(LnvAllocator);
    capped.iface.alloc = qa_capped_alloc_;
    capped.iface.realloc = qa_capped_realloc_;
    capped.iface.free = qa_capped_free_;
    capped.iface.user = &capped;
    capped.parent = &tracker.iface;
    capped.cap = (size_t)256u << 20;
    cd.allocator = &capped.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    memset(&ed, 0, sizeof(ed));
    ed.size = (uint32_t)sizeof(ed);
    for (i = 0u; i < 3u; ++i) {
        ed.fallback_cache_entries = k_bad[i];
        eng = (LnvTextEngine *)(uintptr_t)1u;
        LNV_CHECK_EQ_INT(lnv_text_engine_create(ctx, &ed, &eng), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(eng == NULL);
    }
    /* Rejected before any cache allocation was attempted. */
    LNV_CHECK(capped.largest < ((size_t)64u << 20));

    /* Default, minimum and maximum: the index has at least twice as many buckets as nodes. */
    {
        static const uint32_t k_ok[4] = {0u, 1u, 4096u, LNV_TEXT_MAX_FALLBACK_CACHE_ENTRIES};
        for (i = 0u; i < 4u; ++i) {
            ed.fallback_cache_entries = k_ok[i];
            LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);
            LNV_CHECK(eng->fb_node_cap >= 16u);
            LNV_CHECK(eng->fb_node_cap <= LNV_TEXT_MAX_FALLBACK_CACHE_ENTRIES);
            LNV_CHECK((uint64_t)eng->fb_bucket_cap >= 2u * (uint64_t)eng->fb_node_cap);
            LNV_CHECK((eng->fb_bucket_cap & (eng->fb_bucket_cap - 1u)) == 0u);
            lnv_text_engine_destroy(eng);
            eng = NULL;
        }
    }

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* 09#2: every allocation failure inside lnv_text_engine_create unwinds cleanly. The tracking
 * allocator panics when a block is freed with a size other than the one it was allocated with
 * (fb_nodes allocated but fb_buckets not: the caps were still 0 at destroy). */
static void test_engine_create_oom_sweep(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngineDesc ed;
    LnvAllocStats base, st;
    bool succeeded = false;
    int64_t k;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    memset(&ed, 0, sizeof(ed));
    ed.size = (uint32_t)sizeof(ed);
    ed.fallback_cache_entries = 64u;
    lnv_tracking_allocator_stats(&tracker, &base);

    for (k = 0; k < 4096 && !succeeded; ++k) {
        LnvTextEngine *eng = (LnvTextEngine *)(uintptr_t)1u;
        LnvResult r;
        lnv_tracking_allocator_fail_after(&tracker, k);
        r = lnv_text_engine_create(ctx, &ed, &eng);
        lnv_tracking_allocator_fail_after(&tracker, -1);
        if (r == LNV_OK) {
            LNV_CHECK(eng != NULL);
            lnv_text_engine_destroy(eng);
            succeeded = true;
        } else {
            LNV_CHECK(eng == NULL);
            LNV_CHECK(r == LNV_ERR_OUT_OF_MEMORY);
        }
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, base.live_bytes);
        LNV_CHECK_EQ_U64(st.live_count, base.live_count);
    }
    LNV_CHECK(succeeded);

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* 09#4: releasing a collection purges its fallback entries; the freed slots must be reused.
 * Before the fix purged nodes stayed counted in fb_node_used but were unreachable from the LRU
 * list, so a full purge left a cache that could hold exactly one entry. */
static uint32_t qa_count_fallback_nodes(LnvTextEngine *eng, uint64_t collection_id)
{
    uint32_t i, n = 0u;
    lnv_mutex_lock(&eng->lock);
    for (i = 0u; i < eng->fb_node_used; ++i) {
        if (eng->fb_nodes[i].occupied && eng->fb_nodes[i].key.collection_id == collection_id) ++n;
    }
    lnv_mutex_unlock(&eng->lock);
    return n;
}

static void test_fallback_cache_purge_reuses_slots(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvTextEngineDesc ed;
    LnvFontCollection *col_a = NULL, *col_b = NULL, *col_c = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvFontQuery q;
    size_t sz = 0u;
    uint32_t i;
    TestFontSpec sp = {"PurgeSans", 400, 5, false, false, false, 800, -200, 0, 0, 0, 0, 'A', 'Z'};
    uint8_t *ttf = build_test_ttf(&sp, &sz);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    memset(&ed, 0, sizeof(ed));
    ed.size = (uint32_t)sizeof(ed);
    ed.fallback_cache_entries = 16u;
    LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);

    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    memset(&q, 0, sizeof(q));
    q.family = "PurgeSans";

    /* A and B fill the cache 8 + 8; releasing A purges half of it. */
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_a) == LNV_OK);
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_b) == LNV_OK);
    for (i = 0u; i < 8u; ++i) {
        uint32_t cp = (uint32_t)('A' + i);
        LNV_CHECK(lnv_text_resolve_cluster_font_(col_a, &q, "en", 16.0f, &cp, 1u).face != NULL);
        LNV_CHECK(lnv_text_resolve_cluster_font_(col_b, &q, "en", 16.0f, &cp, 1u).face != NULL);
    }
    LNV_CHECK_EQ_INT(qa_count_fallback_nodes(eng, col_b->collection_id), 8u);
    lnv_font_collection_release(col_a);
    LNV_CHECK_EQ_INT(qa_count_fallback_nodes(eng, col_b->collection_id), 8u);

    /* The 8 purged slots are reused: B grows to 16 entries without evicting anything. */
    for (i = 8u; i < 16u; ++i) {
        uint32_t cp = (uint32_t)('A' + i);
        LNV_CHECK(lnv_text_resolve_cluster_font_(col_b, &q, "en", 16.0f, &cp, 1u).face != NULL);
    }
    LNV_CHECK_EQ_INT(qa_count_fallback_nodes(eng, col_b->collection_id), 16u);

    /* Full purge, then a new collection gets the whole capacity back. */
    lnv_font_collection_release(col_b);
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_c) == LNV_OK);
    for (i = 0u; i < 16u; ++i) {
        uint32_t cp = (uint32_t)('A' + i);
        LNV_CHECK(lnv_text_resolve_cluster_font_(col_c, &q, "en", 16.0f, &cp, 1u).face != NULL);
    }
    LNV_CHECK_EQ_INT(qa_count_fallback_nodes(eng, col_c->collection_id), 16u);
    /* LRU still evicts the least recently used entry once full ('A' is the oldest). */
    {
        uint32_t cp = (uint32_t)'Q';
        LNV_CHECK(lnv_text_resolve_cluster_font_(col_c, &q, "en", 16.0f, &cp, 1u).face != NULL);
        LNV_CHECK_EQ_INT(qa_count_fallback_nodes(eng, col_c->collection_id), 16u);
    }

    lnv_font_collection_release(col_c);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* 09#5: every allocation failure inside lnv_text_layout_create unwinds without leaking (the four
 * glyph arrays were freed only when total_glyphs > 0, which was set after all four succeeded). */
static void test_layout_create_oom_sweep(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource src;
    LnvTextStyle st[2];
    LnvTextStyleRun runs[2];
    LnvTextLayoutDesc ld;
    LnvAllocStats ast;
    bool succeeded = false;
    int64_t k;
    size_t sz = 0u;
    static const char k_text[] = "hello world, wrapped text with an underline";
    TestFontSpec sp = {"OomFont", 400u, 5u, false, false, false, 800, -200, 0, 0, 0, 0, 0x20u, 0x7Au};
    uint8_t *ttf = build_test_ttf(&sp, &sz);

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(st, 0, sizeof(st));
    st[0].font.family = "OomFont";
    st[0].size = 20.0f;
    st[1] = st[0];
    st[1].decoration = LNV_TEXT_UNDERLINE;
    runs[0].start = 0u;
    runs[0].end = 12u;
    runs[0].style = 0u;
    runs[1].start = 12u;
    runs[1].end = sizeof(k_text) - 1u;
    runs[1].style = 1u;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = k_text;
    ld.text_len = sizeof(k_text) - 1u;
    ld.styles = st;
    ld.style_count = 2u;
    ld.runs = runs;
    ld.run_count = 2u;
    ld.max_width = 150.0f;
    ld.wrap = LNV_TEXT_WRAP_WORD;

    for (k = 0; k < 4096 && !succeeded; ++k) {
        LnvTextLayout *ly = (LnvTextLayout *)(uintptr_t)1u;
        LnvResult r;
        lnv_tracking_allocator_fail_after(&tracker, k);
        r = lnv_text_layout_create(eng, &ld, &ly);
        lnv_tracking_allocator_fail_after(&tracker, -1);
        if (r == LNV_OK) {
            LnvTextMetrics tm;
            lnv_text_layout_metrics(ly, &tm);
            LNV_CHECK(tm.line_count > 1u);
            LNV_CHECK(lnv_text_layout_decoration_count(ly) > 0u);
            lnv_text_layout_destroy(ly);
            succeeded = true;
        } else {
            LNV_CHECK(ly == NULL);
            LNV_CHECK(r == LNV_ERR_OUT_OF_MEMORY);
        }
    }
    LNV_CHECK(succeeded);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
    lnv_tracking_allocator_stats(&tracker, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_U64(ast.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* 09#6: font query values that are out of range must not reach float -> integer conversions
 * (UBSan float-cast-overflow): NaN/Inf variation values are rejected, and a huge but finite
 * stretch is matched with a saturated distance. */
static void test_layout_font_query_float_ranges(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    LnvFontVariation var;
    size_t sz = 0u;
    uint8_t *ttf = lnv_build_synth_colrv1_var_ttf("QaVarFont", &sz);

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    memset(&st, 0, sizeof(st));
    st.font.family = "QaVarFont";
    st.size = 20.0f;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = "S";
    ld.text_len = 1u;
    ld.styles = &st;
    ld.style_count = 1u;

    var.tag = LNV_FONT_TAG('w', 'g', 'h', 't');
    var.value = NAN;
    st.font.variations = &var;
    st.font.variation_count = 1u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(ly == NULL);
    var.value = INFINITY;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    var.value = -INFINITY;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);

    /* Finite out-of-axis values are clamped to the axis range. */
    var.value = 3.0e38f;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_destroy(ly);
    ly = NULL;
    var.tag = LNV_FONT_TAG('w', 'd', 't', 'h');
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_destroy(ly);
    ly = NULL;

    /* Huge finite stretch: CSS distance saturates instead of overflowing uint32_t. */
    st.font.variations = NULL;
    st.font.variation_count = 0u;
    st.font.stretch = 3.0e38f;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_destroy(ly);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* 09#3: COLRv1 glyphs without a ClipBox whose transforms push the outline bounds outside the
 * int32 range (or to Inf/NaN) are rejected with LNV_ERR_LIMIT_EXCEEDED. Before the fix the bounds
 * were converted with (int32_t)floorf(...) (UBSan float-cast-overflow) and usually returned an
 * empty bitmap with LNV_OK.
 *   GID 1 ('1'): 10 nested PaintTransform(scale 30000) -> PaintGlyph -> PaintSolid (overflows to Inf)
 *   GID 2 ('2'): 3 nested PaintTransform(scale 1000)   -> finite bounds far above INT32_MAX
 *   GID 3 ('3'): PaintGlyph -> PaintSolid (valid, no ClipBox) */
static uint8_t *qa_build_colrv1_unbounded_ttf(size_t *out_size)
{
    static const uint8_t pal0[1][4] = {{40u, 160u, 220u, 255u}};
    static const uint32_t k_levels[3] = {10u, 3u, 0u};
    static const double k_scale[3] = {30000.0, 1000.0, 1.0};
    TcfCmapPair_ pairs[3];
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0};
    TcfTable_ tbls[12];
    size_t bgl_off, bgl_patch[3];
    uint32_t g, i;
    uint8_t *ttf;

    for (i = 0u; i < 3u; ++i) {
        pairs[i].cp = (uint32_t)('1' + i);
        pairs[i].gid = (uint16_t)(1u + i);
    }
    tcf_build_base("QaUnbounded", 4u, pairs, 3u, true, &bt);
    tcf_build_cpal(pal0, NULL, 1u, &cpal);

    /* COLR v1 header (34 B): no layer list, no clip list. */
    tcf_u16(&colr, 1u);
    tcf_u16(&colr, 0u); tcf_u32(&colr, 0u); tcf_u32(&colr, 0u); tcf_u16(&colr, 0u);
    tcf_u32(&colr, 0u); /* [14] baseGlyphListOffset */
    tcf_u32(&colr, 0u); /* [18] layerListOffset */
    tcf_u32(&colr, 0u); /* [22] clipListOffset */
    tcf_u32(&colr, 0u); tcf_u32(&colr, 0u);

    bgl_off = colr.len;
    tcf_patch_u32(&colr, 14u, (uint32_t)bgl_off);
    tcf_u32(&colr, 3u);
    for (g = 0u; g < 3u; ++g) {
        tcf_u16(&colr, (uint16_t)(1u + g));
        bgl_patch[g] = colr.len;
        tcf_u32(&colr, 0u);
    }
    for (g = 0u; g < 3u; ++g) {
        tcf_patch_u32(&colr, bgl_patch[g], (uint32_t)(colr.len - bgl_off));
        for (i = 0u; i < k_levels[g]; ++i) {
            /* PaintTransform: format 12, Offset24 paint (+31), Offset24 Affine2x3 (+7). */
            tcf_u8(&colr, 12u); tcf_u24(&colr, 31u); tcf_u24(&colr, 7u);
            tcf_i32(&colr, tcf_fixed(k_scale[g])); tcf_i32(&colr, 0);
            tcf_i32(&colr, 0); tcf_i32(&colr, tcf_fixed(k_scale[g]));
            tcf_i32(&colr, 0); tcf_i32(&colr, 0);
        }
        /* PaintGlyph(GID 3 outline) -> PaintSolid(palette 0). */
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 3u);
        tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(1.0));
    }

    memcpy(tbls[0].tag, "COLR", 4u); tbls[0].data = colr.data; tbls[0].len = colr.len;
    memcpy(tbls[1].tag, "CPAL", 4u); tbls[1].data = cpal.data; tbls[1].len = cpal.len;
    memcpy(tbls[2].tag, "OS/2", 4u); tbls[2].data = bt.os2.data; tbls[2].len = bt.os2.len;
    memcpy(tbls[3].tag, "cmap", 4u); tbls[3].data = bt.cmap.data; tbls[3].len = bt.cmap.len;
    memcpy(tbls[4].tag, "glyf", 4u); tbls[4].data = bt.glyf.data; tbls[4].len = bt.glyf.len;
    memcpy(tbls[5].tag, "head", 4u); tbls[5].data = bt.head.data; tbls[5].len = bt.head.len;
    memcpy(tbls[6].tag, "hhea", 4u); tbls[6].data = bt.hhea.data; tbls[6].len = bt.hhea.len;
    memcpy(tbls[7].tag, "hmtx", 4u); tbls[7].data = bt.hmtx.data; tbls[7].len = bt.hmtx.len;
    memcpy(tbls[8].tag, "loca", 4u); tbls[8].data = bt.loca.data; tbls[8].len = bt.loca.len;
    memcpy(tbls[9].tag, "maxp", 4u); tbls[9].data = bt.maxp.data; tbls[9].len = bt.maxp.len;
    memcpy(tbls[10].tag, "name", 4u); tbls[10].data = bt.name.data; tbls[10].len = bt.name.len;
    memcpy(tbls[11].tag, "post", 4u); tbls[11].data = bt.post.data; tbls[11].len = bt.post.len;
    ttf = tcf_assemble_sfnt(tbls, 12u, out_size);
    tcf_buf_free(&colr);
    tcf_buf_free(&cpal);
    tcf_base_free(&bt);
    return ttf;
}

static void test_color_colrv1_unbounded_bbox(void)
{
    static const float k_sizes[3] = {16.0f, 32.0f, 64.0f};
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;
    size_t sz = 0u;
    uint32_t i;
    uint8_t *ttf = qa_build_colrv1_unbounded_ttf(&sz);

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    for (i = 0u; i < 3u; ++i) {
        rd = lnv_glyph_raster_desc_default();
        rd.size_px = k_sizes[i];
        rd.mode = LNV_GLYPH_RASTER_COLOR;
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 1u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 2u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, 3u, &rd, &bm) == LNV_OK);
        LNV_CHECK_EQ_INT(bm.format, LNV_GLYPH_BITMAP_RGBA8_PREMUL);
        LNV_CHECK(bm.width > 0u && bm.height > 0u);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* Regression for KI-287 (PR #342 Fuzz smoke 4/4 lnv_fuzz_font timeout on corpus seed
 * 70d9248eb52565a1b5c7ee413516c5a473a0b212): a COLRv1 glyph whose ClipBox / transformed outline
 * blows up to > 8x em (e.g. 20x em -> 640 px at 32 px, or 62.5x em -> 2000 px at 32 px) must be
 * rejected with LNV_ERR_LIMIT_EXCEEDED, while a 4x em glyph still rasterizes cleanly. */
static uint8_t *qa_build_colrv1_em_amp_ttf(size_t *out_size)
{
    static const uint8_t pal0[1][4] = {{200u, 120u, 40u, 255u}};
    static const double k_scale[2] = {20.0, 4.0};
    TcfCmapPair_ pairs[2];
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0};
    TcfTable_ tbls[12];
    size_t bgl_off, bgl_patch[2];
    uint32_t g;
    uint8_t *ttf;

    pairs[0].cp = (uint32_t)'A';
    pairs[0].gid = 1u;
    pairs[1].cp = (uint32_t)'B';
    pairs[1].gid = 2u;
    tcf_build_base("QaEmAmp", 4u, pairs, 2u, true, &bt);
    tcf_build_cpal(pal0, NULL, 1u, &cpal);

    tcf_u16(&colr, 1u);
    tcf_u16(&colr, 0u); tcf_u32(&colr, 0u); tcf_u32(&colr, 0u); tcf_u16(&colr, 0u);
    tcf_u32(&colr, 0u); tcf_u32(&colr, 0u); tcf_u32(&colr, 0u);
    tcf_u32(&colr, 0u); tcf_u32(&colr, 0u);

    bgl_off = colr.len;
    tcf_patch_u32(&colr, 14u, (uint32_t)bgl_off);
    tcf_u32(&colr, 2u);
    for (g = 0u; g < 2u; ++g) {
        tcf_u16(&colr, (uint16_t)(1u + g));
        bgl_patch[g] = colr.len;
        tcf_u32(&colr, 0u);
    }
    for (g = 0u; g < 2u; ++g) {
        tcf_patch_u32(&colr, bgl_patch[g], (uint32_t)(colr.len - bgl_off));
        tcf_u8(&colr, 12u); tcf_u24(&colr, 31u); tcf_u24(&colr, 7u);
        tcf_i32(&colr, tcf_fixed(k_scale[g])); tcf_i32(&colr, 0);
        tcf_i32(&colr, 0); tcf_i32(&colr, tcf_fixed(k_scale[g]));
        tcf_i32(&colr, 0); tcf_i32(&colr, 0);
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 3u);
        tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(1.0));
    }

    memcpy(tbls[0].tag, "COLR", 4u); tbls[0].data = colr.data; tbls[0].len = colr.len;
    memcpy(tbls[1].tag, "CPAL", 4u); tbls[1].data = cpal.data; tbls[1].len = cpal.len;
    memcpy(tbls[2].tag, "OS/2", 4u); tbls[2].data = bt.os2.data; tbls[2].len = bt.os2.len;
    memcpy(tbls[3].tag, "cmap", 4u); tbls[3].data = bt.cmap.data; tbls[3].len = bt.cmap.len;
    memcpy(tbls[4].tag, "glyf", 4u); tbls[4].data = bt.glyf.data; tbls[4].len = bt.glyf.len;
    memcpy(tbls[5].tag, "head", 4u); tbls[5].data = bt.head.data; tbls[5].len = bt.head.len;
    memcpy(tbls[6].tag, "hhea", 4u); tbls[6].data = bt.hhea.data; tbls[6].len = bt.hhea.len;
    memcpy(tbls[7].tag, "hmtx", 4u); tbls[7].data = bt.hmtx.data; tbls[7].len = bt.hmtx.len;
    memcpy(tbls[8].tag, "loca", 4u); tbls[8].data = bt.loca.data; tbls[8].len = bt.loca.len;
    memcpy(tbls[9].tag, "maxp", 4u); tbls[9].data = bt.maxp.data; tbls[9].len = bt.maxp.len;
    memcpy(tbls[10].tag, "name", 4u); tbls[10].data = bt.name.data; tbls[10].len = bt.name.len;
    memcpy(tbls[11].tag, "post", 4u); tbls[11].data = bt.post.data; tbls[11].len = bt.post.len;
    ttf = tcf_assemble_sfnt(tbls, 12u, out_size);
    tcf_buf_free(&colr);
    tcf_buf_free(&cpal);
    tcf_base_free(&bt);
    return ttf;
}

static void test_color_colrv1_em_canvas_cap(void)
{
    static const float k_sizes[3] = {16.0f, 32.0f, 64.0f};
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face;
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;
    size_t sz = 0u;
    uint32_t i;
    uint8_t *ttf = qa_build_colrv1_em_amp_ttf(&sz);

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    for (i = 0u; i < 3u; ++i) {
        rd = lnv_glyph_raster_desc_default();
        rd.size_px = k_sizes[i];
        rd.mode = LNV_GLYPH_RASTER_COLOR;
        LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 1u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);
        LNV_REQUIRE(lnv_text_rasterize_glyph(eng, face, 2u, &rd, &bm) == LNV_OK);
        LNV_CHECK(bm.width > 0u && bm.height > 0u);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* 09#9: outlines below 1 px keep their requested scale. FreeType clamps char sizes below 1 px to
 * 1 px, so the outline must be loaded at >= 1 px and scaled down (it came back at 1 px size). */
static void test_glyph_outline_sub_pixel_size(void)
{
    static const float k_sizes[4] = {0.25f, 0.5f, 1.0f, 4.0f};
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face;
    LnvPathData path;
    size_t sz = 0u;
    uint32_t si, i;
    uint8_t *ttf = build_square_contour_ttf(&sz);

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    for (si = 0u; si < 4u; ++si) {
        float min_y = 1e30f;
        LNV_REQUIRE(lnv_text_glyph_outline(eng, face, 34u, k_sizes[si], 0u, &path) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_path_validate(&path), LNV_OK);
        for (i = 0u; i < path.point_count; ++i) {
            if (path.points[i].y < min_y) min_y = path.points[i].y;
        }
        /* The contour top is y = 700 units at 1000 upem: -0.7 * size, y down. */
        LNV_CHECK_NEAR(min_y, -0.7f * k_sizes[si], 0.02f * k_sizes[si] + 1e-4f);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* 09#10: lnv_font_collection_create off the engine's owner thread reports LNV_ERR_WRONG_THREAD
 * like every other owner-thread text call (08-threading.md §5), not LNV_ERR_PRECONDITION. */
typedef struct QaOffThreadCollection_ {
    LnvTextEngine *eng;
    LnvResult r;
    LnvFontCollection *col;
} QaOffThreadCollection_;

static void qa_off_thread_collection_fn(void *user)
{
    QaOffThreadCollection_ *a = (QaOffThreadCollection_ *)user;
    LnvFontCollectionDesc fcd;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    a->col = (LnvFontCollection *)(uintptr_t)1u;
    a->r = lnv_font_collection_create(a->eng, &fcd, &a->col);
}

static void test_collection_create_wrong_thread(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvThread *th = NULL;
    QaOffThreadCollection_ args;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(&args, 0, sizeof(args));
    args.eng = eng;
    LNV_REQUIRE(lnv_thread_create(NULL, qa_off_thread_collection_fn, &args, "qa_off_col", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(args.r, LNV_ERR_WRONG_THREAD);
    LNV_CHECK(args.col == NULL);

    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
}

/* KI-115: layout.c trailing-space trimming, ellipsis cluster trimming, bidi item lookup, and
 * .notdef counting must scale as O(N log N), not O(N^2). Asserted via deterministic step counters. */
static void test_layout_linear_complexity(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_sz = 0u;
    TestFontSpec spec;
    uint64_t steps_200 = 0u, steps_400 = 0u, notdef_steps = 0u;
    uint32_t run_n[2] = { 200u, 400u };
    uint32_t ri;

    memset(&spec, 0, sizeof(spec));
    spec.family = "PerfSans";
    spec.weight = 400u;
    spec.use_typo_metrics = true;
    spec.hhea_asc = 800; spec.hhea_desc = -200; spec.hhea_gap = 0;
    spec.typo_asc = 800; spec.typo_desc = -200; spec.typo_gap = 0;
    spec.cp_start = 0x0020u; spec.cp_end = 0x007Eu;
    ttf = build_test_ttf(&spec, &ttf_sz);
    LNV_REQUIRE(ttf != NULL);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    LNV_REQUIRE(load_single_face_from_ttf(eng, ttf, ttf_sz, &col) != NULL);

    for (ri = 0u; ri < 2u; ++ri) {
        uint32_t nw = run_n[ri];
        size_t text_len = (size_t)nw * 3u;
        char *text = (char *)malloc(text_len + 1u);
        LnvTextStyle styles[2];
        LnvTextStyleRun *runs = (LnvTextStyleRun *)malloc((size_t)nw * sizeof(LnvTextStyleRun));
        LnvTextLayoutDesc ld;
        LnvTextMetrics tm;
        LnvTextLayout *lay = NULL;
        uint32_t wi;
        LNV_REQUIRE(text != NULL && runs != NULL);

        for (wi = 0u; wi < nw; ++wi) {
            text[(size_t)wi * 3u + 0u] = 'a';
            text[(size_t)wi * 3u + 1u] = 'b';
            text[(size_t)wi * 3u + 2u] = ' ';
            runs[wi].start = (size_t)wi * 3u;
            runs[wi].end = (size_t)wi * 3u + 3u;
            runs[wi].style = wi & 1u;
        }
        text[text_len] = '\0';

        memset(styles, 0, sizeof(styles));
        styles[0].font.family = "PerfSans";
        styles[0].font.weight = 400u;
        styles[0].font.stretch = 100.0f;
        styles[0].size = 16.0f;
        styles[0].color = lnv_color8(255, 255, 255, 255);
        styles[1] = styles[0];
        styles[1].color = lnv_color8(200, 50, 50, 255);

        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = text;
        ld.text_len = text_len;
        ld.styles = styles;
        ld.style_count = 2u;
        ld.runs = runs;
        ld.run_count = nw;
        ld.max_width = 24.0f; /* wraps every 2-letter word onto its own soft-wrapped line */
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;

        lnv_text_perf_reset_counters_();
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &lay) == LNV_OK);
        lnv_text_layout_metrics(lay, &tm);
        LNV_CHECK(tm.line_count >= nw / 2u);
        if (ri == 0u) steps_200 = lnv_text_perf_layout_scan_steps_();
        else steps_400 = lnv_text_perf_layout_scan_steps_();

        lnv_text_layout_destroy(lay);
        free(runs);
        free(text);
    }

    /* Doubling N from 200 -> 400: O(N log N) grows <= 2.6x; O(N^2) grows ~4.0x (> 160k steps). */
    LNV_CHECK(steps_200 > 0u);
    LNV_CHECK(steps_400 * 10u <= steps_200 * 26u);
    LNV_CHECK(steps_400 <= 20000u);

    /* .notdef heavy single run: 400 unmapped codepoints (U+0370 = 0xCD 0xB0 in UTF-8). */
    {
        const uint32_t ncp = 400u;
        uint8_t *utext = (uint8_t *)malloc((size_t)ncp * 2u + 1u);
        LnvTextStyle st;
        LnvTextLayoutDesc ld;
        LnvTextLayout *lay = NULL;
        LnvTextMetrics tm;
        uint32_t i;
        LNV_REQUIRE(utext != NULL);
        for (i = 0u; i < ncp; ++i) {
            utext[(size_t)i * 2u + 0u] = 0xCDu;
            utext[(size_t)i * 2u + 1u] = 0xB0u;
        }
        utext[(size_t)ncp * 2u] = 0u;
        memset(&st, 0, sizeof(st));
        st.font.family = "PerfSans";
        st.font.weight = 400u;
        st.font.stretch = 100.0f;
        st.size = 16.0f;
        st.color = lnv_color8(255, 255, 255, 255);
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = (const char *)utext;
        ld.text_len = (size_t)ncp * 2u;
        ld.styles = &st;
        ld.style_count = 1u;

        lnv_text_perf_reset_counters_();
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &lay) == LNV_OK);
        notdef_steps = lnv_text_perf_layout_scan_steps_();
        lnv_text_layout_metrics(lay, &tm);
        LNV_CHECK_EQ_U64(tm.missing_glyphs, ncp);
        /* Binary search: ~400 * 9 = 3600 steps; linear scan: ~80,000 steps. */
        LNV_CHECK(notdef_steps <= 6000u);

        lnv_text_layout_destroy(lay);
        free(utext);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* KI-116: caret/hit-test/selection/move must compute grapheme/word boundaries once per line/call
 * via layout->alloc rather than calling lnv_text_next_grapheme (O(N^2) + system malloc) per cluster. */
static void test_caret_linear_boundaries_and_alloc(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_sz = 0u;
    TestFontSpec spec;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextMetrics tm;
    LnvTextLayout *lay = NULL;
    char text[1201];
    size_t i;
    LnvAllocStats st_before, st_after;
    LnvTextPosition hit_pos, pos, moved;
    LnvTextCaret ct;
    LnvRect sel[4];
    uint32_t nsel;

    memset(&spec, 0, sizeof(spec));
    spec.family = "CaretSans";
    spec.weight = 400u;
    spec.use_typo_metrics = true;
    spec.hhea_asc = 800; spec.hhea_desc = -200; spec.hhea_gap = 0;
    spec.typo_asc = 800; spec.typo_desc = -200; spec.typo_gap = 0;
    spec.cp_start = 0x0020u; spec.cp_end = 0x007Eu;
    ttf = build_test_ttf(&spec, &ttf_sz);
    LNV_REQUIRE(ttf != NULL);

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    LNV_REQUIRE(load_single_face_from_ttf(eng, ttf, ttf_sz, &col) != NULL);

    /* Single line > 512 bytes (1200 bytes): 600-byte word + space + 599-byte word. */
    for (i = 0u; i < 600u; ++i) text[i] = (char)('a' + (i % 26u));
    text[600u] = ' ';
    for (i = 601u; i < 1200u; ++i) text[i] = (char)('a' + (i % 26u));
    text[1200u] = '\0';

    memset(&st, 0, sizeof(st));
    st.font.family = "CaretSans";
    st.font.weight = 400u;
    st.font.stretch = 100.0f;
    st.size = 16.0f;
    st.color = lnv_color8(255, 255, 255, 255);
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = text;
    ld.text_len = 1200u;
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &lay) == LNV_OK);
    lnv_text_layout_metrics(lay, &tm);
    LNV_CHECK_EQ_U64(tm.line_count, 1u);

    /* Hit test: <= 1 grapheme pass on the 1200-byte line (before fix: 1200 passes + 1200 system mallocs). */
    lnv_text_perf_reset_counters_();
    lnv_tracking_allocator_stats(&tr, &st_before);
    (void)lnv_text_layout_hit_test(lay, lnv_vec2(400.0f, 8.0f), &hit_pos);
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK(hit_pos.offset > 0u && hit_pos.offset < 1200u);
    LNV_CHECK(lnv_text_perf_boundary_passes_() <= 1u);
    LNV_CHECK_EQ_U64(st_after.live_bytes, st_before.live_bytes);
    LNV_CHECK(st_after.total_count > st_before.total_count);

    /* Caret query at byte 600: <= 2 boundary passes (snap + line box build), zero leak. */
    lnv_text_perf_reset_counters_();
    lnv_tracking_allocator_stats(&tr, &st_before);
    pos.offset = 600u;
    pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    lnv_text_layout_caret(lay, pos, &ct);
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK(ct.primary.h > 0.0f);
    LNV_CHECK(lnv_text_perf_boundary_passes_() <= 2u);
    LNV_CHECK_EQ_U64(st_after.live_bytes, st_before.live_bytes);

    /* Selection rects [100, 900]: <= 3 boundary passes, zero leak. */
    lnv_text_perf_reset_counters_();
    lnv_tracking_allocator_stats(&tr, &st_before);
    nsel = lnv_text_layout_selection_rects(lay, 100u, 900u, sel, 4u);
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK_EQ_U64(nsel, 1u);
    LNV_CHECK(sel[0].w > 0.0f);
    LNV_CHECK(lnv_text_perf_boundary_passes_() <= 3u);
    LNV_CHECK_EQ_U64(st_after.live_bytes, st_before.live_bytes);

    /* WORD_RIGHT across a 600-byte word: <= 3 boundary passes (before fix: > 1200 passes). */
    lnv_text_perf_reset_counters_();
    lnv_tracking_allocator_stats(&tr, &st_before);
    pos.offset = 0u;
    pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    moved = lnv_text_layout_move(lay, pos, LNV_TEXT_MOVE_WORD_RIGHT);
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK_EQ_U64(moved.offset, 600u);
    LNV_CHECK(lnv_text_perf_boundary_passes_() <= 3u);
    LNV_CHECK_EQ_U64(st_after.live_bytes, st_before.live_bytes);

    /* WORD_LEFT back from 1200 to 601: <= 3 boundary passes. */
    lnv_text_perf_reset_counters_();
    pos.offset = 1200u;
    pos.affinity = LNV_TEXT_AFFINITY_UPSTREAM;
    moved = lnv_text_layout_move(lay, pos, LNV_TEXT_MOVE_WORD_LEFT);
    LNV_CHECK_EQ_U64(moved.offset, 601u);
    LNV_CHECK(lnv_text_perf_boundary_passes_() <= 3u);

    lnv_text_layout_destroy(lay);
    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK_EQ_U64(st_after.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
    free(ttf);
}

/* COLRv1 affine inversion must reject NaN/Inf determinants and non-finite float outputs. */
static void test_color_colrv1_affine_invert_nonfinite(void)
{
    float out[6];
    float nan_v = (float)NAN;
    float inf_v = (float)INFINITY;

    LNV_CHECK(!lnv_text_color_affine_invert_for_test_(nan_v, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, out));
    LNV_CHECK(!lnv_text_color_affine_invert_for_test_(inf_v, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, out));
    /* det = 1e20 * 1e-20 = 1.0, but out->dy = -(1e20 * 1e25) overflows float to -Inf. */
    LNV_CHECK(!lnv_text_color_affine_invert_for_test_(1e20f, 0.0f, 0.0f, 1e-20f, 0.0f, 1e25f, out));
    /* Normal invertible transform still succeeds. */
    LNV_CHECK(lnv_text_color_affine_invert_for_test_(2.0f, 0.0f, 0.0f, 4.0f, 10.0f, -8.0f, out));
    LNV_CHECK_NEAR(out[0], 0.5f, 1e-6f);
    LNV_CHECK_NEAR(out[3], 0.25f, 1e-6f);
    LNV_CHECK_NEAR(out[4], -5.0f, 1e-6f);
    LNV_CHECK_NEAR(out[5], 2.0f, 1e-6f);
}

#if defined(__linux__) && !defined(__ANDROID__)
typedef struct LinuxIoLockTestCtx_ {
    LnvTextEngine *engine;
    LnvAtomicU32 armed;
    LnvAtomicU32 entered;
    LnvAtomicU32 peer_done;
    LnvAtomicU32 timed_out;
    LnvAtomicU32 worker_done;
    LnvTextBlob_ *worker_blob;
    bool worker_ok;
} LinuxIoLockTestCtx_;

static LnvResult linux_slow_file_loader_cb_(const LnvAllocator *alloc, const char *path,
                                            LnvTextBlob_ **out_blob, void *user)
{
    LinuxIoLockTestCtx_ *tc = (LinuxIoLockTestCtx_ *)user;
    uint32_t expected = 1u;
    if (lnv_atomic_cas_u32(&tc->armed, &expected, 0u, LNV_ORDER_ACQ_REL)) {
        int waited_ms = 0;
        lnv_atomic_store_u32(&tc->entered, 1u, LNV_ORDER_RELEASE);
        while (lnv_atomic_load_u32(&tc->peer_done, LNV_ORDER_ACQUIRE) == 0u && waited_ms < 2000) {
            lnv_sleep_ns(LNV_NS_PER_MS);
            waited_ms++;
        }
        if (lnv_atomic_load_u32(&tc->peer_done, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_atomic_store_u32(&tc->timed_out, 1u, LNV_ORDER_RELEASE);
        }
    }
    return lnv_text_blob_from_file_(alloc, path, out_blob);
}

static void linux_io_worker_fn_(void *user)
{
    LinuxIoLockTestCtx_ *tc = (LinuxIoLockTestCtx_ *)user;
    uint32_t fi = 0u;
    char fam[64];
    tc->worker_ok = lnv_text_plat_match_family_(tc->engine->plat, tc->engine->alloc, "sans-serif", 400u,
                                                LNV_FONT_STYLE_NORMAL, 100.0f, "en", &tc->worker_blob,
                                                &fi, fam, sizeof(fam));
    lnv_atomic_store_u32(&tc->worker_done, 1u, LNV_ORDER_RELEASE);
}

/* KI-117 (27#6): Fontconfig file I/O must happen outside plat->lock so concurrent matches are not blocked,
 * and racing threads loading the same uncached path deduplicate cleanly without leaking the losing blob. */
static void test_plat_linux_io_outside_lock(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvTextEngineDesc ed;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LinuxIoLockTestCtx_ tc;
    LnvThread *th = NULL;
    LnvTextBlob_ *peer_blob = NULL;
    LnvTextBlob_ *fb_blob = NULL;
    uint32_t peer_fi = 0u, fb_fi = 0u;
    uint32_t cp = (uint32_t)'A';
    char fam[64];
    int waited_ms = 0;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    memset(&ed, 0, sizeof(ed));
    ed.size = (uint32_t)sizeof(ed);
    LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);

    if (eng->plat != NULL) {
        memset(&tc, 0, sizeof(tc));
        tc.engine = eng;
        lnv_atomic_store_u32(&tc.armed, 1u, LNV_ORDER_RELAXED);
        lnv_text_plat_set_file_loader_for_test_(eng->plat, linux_slow_file_loader_cb_, &tc);

        LNV_REQUIRE(lnv_thread_create(NULL, linux_io_worker_fn_, &tc, "ki117_io_worker", &th) == LNV_OK);
        while (lnv_atomic_load_u32(&tc.entered, LNV_ORDER_ACQUIRE) == 0u &&
               lnv_atomic_load_u32(&tc.worker_done, LNV_ORDER_ACQUIRE) == 0u && waited_ms < 2000) {
            lnv_sleep_ns(LNV_NS_PER_MS);
            waited_ms++;
        }

        if (lnv_atomic_load_u32(&tc.entered, LNV_ORDER_ACQUIRE) != 0u) {
            /* Worker is blocked inside slow file loader; if plat->lock were held, this call would deadlock. */
            bool peer_ok = lnv_text_plat_match_family_(eng->plat, eng->alloc, "sans-serif", 400u,
                                                       LNV_FONT_STYLE_NORMAL, 100.0f, "en", &peer_blob,
                                                       &peer_fi, fam, sizeof(fam));
            lnv_atomic_store_u32(&tc.peer_done, 1u, LNV_ORDER_RELEASE);
            LNV_CHECK(peer_ok);
            LNV_CHECK(peer_blob != NULL);
        } else {
            lnv_atomic_store_u32(&tc.peer_done, 1u, LNV_ORDER_RELEASE);
        }

        lnv_thread_join(th);
        LNV_CHECK(lnv_atomic_load_u32(&tc.timed_out, LNV_ORDER_ACQUIRE) == 0u);
        if (peer_blob != NULL && tc.worker_ok) {
            /* Racing loads of the same path must deduplicate to the same cached blob. */
            LNV_CHECK(tc.worker_blob == peer_blob);
        }
        if (tc.worker_blob != NULL) lnv_text_blob_release_(tc.worker_blob);
        if (peer_blob != NULL) lnv_text_blob_release_(peer_blob);

        /* Also exercise fallback_cluster_ unlocked path cleanly. */
        lnv_text_plat_set_file_loader_for_test_(eng->plat, NULL, NULL);
        if (lnv_text_plat_fallback_cluster_(eng->plat, eng->alloc, &cp, 1u, "sans-serif", 400u,
                                            LNV_FONT_STYLE_NORMAL, 100.0f, "en", false, &fb_blob, &fb_fi,
                                            fam, sizeof(fam))) {
            LNV_CHECK(fb_blob != NULL);
            if (fb_blob != NULL) lnv_text_blob_release_(fb_blob);
        }
    }

    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}
#endif

#if !defined(__ANDROID__)
#  include "platform_android.c"
#endif

static void test_android_fonts_xml_and_matching(void)
{
    static const char k_sample_xml[] =
        "\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<!-- Android-style fonts.xml fixture -->\n"
        "<familyset version=\"23\">\n"
        "  <family name=\"sans-serif\">\n"
        "    <font weight=\"400\" style=\"normal\">Roboto-Regular.ttf\n"
        "      <axis tag=\"wght\" stylevalue=\"400\" />\n"
        "    </font>\n"
        "    <font weight=\"400\" style=\"italic\">Roboto-Italic.ttf</font>\n"
        "    <font weight=\"500\" style=\"normal\">Roboto-Medium.ttf</font>\n"
        "    <font weight=\"700\" style=\"normal\">Roboto-Bold.ttf</font>\n"
        "    <font weight=\"700\" style=\"italic\">Roboto-BoldItalic.ttf</font>\n"
        "  </family>\n"
        "  <family name=\"serif\">\n"
        "    <font weight=\"400\" style=\"normal\">NotoSerif-Regular.ttf</font>\n"
        "  </family>\n"
        "  <family name=\"monospace\">\n"
        "    <font weight=\"400\" style=\"normal\">DroidSansMono.ttf</font>\n"
        "  </family>\n"
        "  <alias name=\"arial\" to=\"sans-serif\" />\n"
        "  <alias name=\"sans-serif-medium\" to=\"sans-serif\" weight=\"500\" />\n"
        "  <alias name=\"loop-a\" to=\"loop-b\" />\n"
        "  <alias name=\"loop-b\" to=\"loop-a\" />\n"
        "  <family lang=\"ja\">\n"
        "    <font weight=\"400\" style=\"normal\" index=\"0\">NotoSansCJK-Regular.ttc</font>\n"
        "    <font weight=\"400\" style=\"normal\" index=\"0\" fallbackFor=\"serif\">NotoSerifCJK-Regular.ttc</font>\n"
        "  </family>\n"
        "  <family lang=\"ko\">\n"
        "    <font weight=\"400\" style=\"normal\" index=\"1\">NotoSansCJK-Regular.ttc</font>\n"
        "  </family>\n"
        "  <family lang=\"zh-Hans\">\n"
        "    <font weight=\"400\" style=\"normal\" index=\"2\">NotoSansCJK-Regular.ttc</font>\n"
        "  </family>\n"
        "  <family lang=\"zh-Hant,zh-Bopo\">\n"
        "    <font weight=\"400\" style=\"normal\" index=\"3\">NotoSansCJK-Regular.ttc</font>\n"
        "  </family>\n"
        "  <family lang=\"und-Arab\">\n"
        "    <font weight=\"400\" style=\"normal\">NotoNaskhArabic-Regular.ttf</font>\n"
        "  </family>\n"
        "  <family lang=\"th\">\n"
        "    <font weight=\"400\" style=\"normal\">NotoSansThai-Regular.ttf</font>\n"
        "  </family>\n"
        "  <family lang=\"und-Zsye\">\n"
        "    <font weight=\"400\" style=\"normal\">NotoColorEmoji.ttf</font>\n"
        "  </family>\n"
        "</familyset>\n";

    static const char *const k_bad_xmls[] = {
        "",
        "not xml at all",
        "<!DOCTYPE familyset><familyset/>",
        "<!-- unterminated comment <familyset/>",
        "<other/>",
        "<familyset><family name=\"a\"><font>x.ttf</font></familyset>",
        "<familyset><family name=\"a\"></other></family></familyset>",
        "<familyset/>trailing",
        "leading<familyset/>",
        "<familyset><family name=\"a\"><font weight=\"0\">x.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font weight=\"1001\">x.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font weight=\"abc\">x.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font style=\"bouncy\">x.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font index=\"-1\">x.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font index=\"70000\">x.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font></font></family></familyset>",
        "<familyset><family name=\"a\"><font>../evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>sub/evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>sub\\evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>..</font></family></familyset>",
        "<familyset><family name=\"a\"><font>.</font></family></familyset>",
        "<familyset><family name=\"a\"><font>C:evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>foo..bar.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>&#46;&#46;&#47;evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>..&#x2f;evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>..&#x5c;evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>.<axis/>./evil.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>bad&#x0a;name.ttf</font></family></familyset>",
        "<familyset><family name=\"a\"><font>&#0;bad.ttf</font></family></familyset>",
        "<familyset><font>orphan.ttf</font></familyset>",
        "<familyset><family name=\"a\"><family name=\"b\"/></family></familyset>",
        "<familyset><family name=\"a\"><font>ok.ttf<axis></font></family></familyset>",
        "<familyset><alias name=\"a\"/></familyset>",
        "<familyset><alias name=\"a\" to=\"b\" weight=\"0\"/></familyset>",
    };

    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LnvAndFontsTable_ tbl;
    char fam[64];
    const LnvAndFontEntry_ *e;
    const LnvAndFontEntry_ *cands[16];
    size_t nc, i;
    int score = 0;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());

    LNV_REQUIRE(lnv_and_fonts_xml_parse_(&tracker.iface, k_sample_xml, strlen(k_sample_xml), &tbl) == LNV_OK);
    LNV_CHECK_EQ_U64(tbl.family_count, 10u);
    LNV_CHECK_EQ_U64(tbl.alias_count, 4u);

    /* Generic families, aliases, weight/style, stem matching, unknown rejection, cycle guard. */
    e = lnv_and_fonts_table_match_family_(&tbl, "system-ui", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "Roboto-Regular.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "sans-serif", 700u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "Roboto-Bold.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "sans-serif", 400u, LNV_FONT_STYLE_ITALIC, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "Roboto-Italic.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "sans-serif", 700u, LNV_FONT_STYLE_OBLIQUE, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "Roboto-BoldItalic.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "arial", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "Roboto-Regular.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "sans-serif-medium", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "Roboto-Medium.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "serif", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "NotoSerif-Regular.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "monospace", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "DroidSansMono.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "Roboto", 700u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "Roboto-Bold.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "Noto Serif", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "NotoSerif-Regular.ttf") == 0);

    e = lnv_and_fonts_table_match_family_(&tbl, "emoji", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam));
    LNV_REQUIRE(e != NULL);
    LNV_CHECK(strcmp(e->filename, "NotoColorEmoji.ttf") == 0);

    LNV_CHECK(lnv_and_fonts_table_match_family_(&tbl, "NoSuchFamilyXYZ", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam)) == NULL);
    LNV_CHECK(lnv_and_fonts_table_match_family_(&tbl, "loop-a", 400u, LNV_FONT_STYLE_NORMAL, "en", fam, sizeof(fam)) == NULL);

    /* BCP-47 script distinction: zh-Hans vs zh-Hant vs ja vs ko. */
    LNV_CHECK(lnv_and_fonts_lang_matches_("zh-Hans", "zh-CN", &score) && score >= 90);
    LNV_CHECK(!lnv_and_fonts_lang_matches_("zh-Hans", "zh-Hant", &score));
    LNV_CHECK(!lnv_and_fonts_lang_matches_("zh-Hant,zh-Bopo", "zh-Hans", &score));
    LNV_CHECK(lnv_and_fonts_lang_matches_("zh-Hant,zh-Bopo", "zh-TW", &score) && score >= 90);
    LNV_CHECK(lnv_and_fonts_lang_matches_("zh-Hant,zh-Bopo", "zh-HK", &score) && score >= 90);
    LNV_CHECK(!lnv_and_fonts_lang_matches_("ja", "zh-Hans", &score));
    LNV_CHECK(!lnv_and_fonts_lang_matches_("ko", "ja", &score));
    LNV_CHECK(lnv_and_fonts_lang_matches_("und-Arab", "ar-SA", &score) && score >= 80);
    LNV_CHECK(lnv_and_fonts_lang_matches_("th", "th-TH", &score) && score >= 80);

    /* Fallback ordering preserves CJK script selection, fallbackFor, and skip_emoji. */
    nc = lnv_and_fonts_table_collect_fallbacks_(&tbl, 400u, LNV_FONT_STYLE_NORMAL, "zh-Hans", "sans-serif", true, cands, 16u);
    LNV_REQUIRE(nc >= 1u);
    LNV_CHECK_EQ_INT(cands[0]->face_index, 2u);
    for (i = 0u; i < nc; ++i) {
        LNV_CHECK(strcmp(cands[i]->filename, "NotoColorEmoji.ttf") != 0);
    }

    nc = lnv_and_fonts_table_collect_fallbacks_(&tbl, 400u, LNV_FONT_STYLE_NORMAL, "zh-Hant", "sans-serif", true, cands, 16u);
    LNV_REQUIRE(nc >= 1u);
    LNV_CHECK_EQ_INT(cands[0]->face_index, 3u);

    nc = lnv_and_fonts_table_collect_fallbacks_(&tbl, 400u, LNV_FONT_STYLE_NORMAL, "ja", "sans-serif", true, cands, 16u);
    LNV_REQUIRE(nc >= 1u);
    LNV_CHECK_EQ_INT(cands[0]->face_index, 0u);
    LNV_CHECK(strcmp(cands[0]->filename, "NotoSansCJK-Regular.ttc") == 0);

    nc = lnv_and_fonts_table_collect_fallbacks_(&tbl, 400u, LNV_FONT_STYLE_NORMAL, "ja", "serif", true, cands, 16u);
    LNV_REQUIRE(nc >= 1u);
    LNV_CHECK(strcmp(cands[0]->filename, "NotoSerifCJK-Regular.ttc") == 0);

    nc = lnv_and_fonts_table_collect_fallbacks_(&tbl, 400u, LNV_FONT_STYLE_NORMAL, "ko", "sans-serif", true, cands, 16u);
    LNV_REQUIRE(nc >= 1u);
    LNV_CHECK_EQ_INT(cands[0]->face_index, 1u);

    lnv_and_fonts_table_destroy_(&tbl);

    /* Reject malformed XML and path-traversal entries. */
    for (i = 0u; i < sizeof(k_bad_xmls) / sizeof(k_bad_xmls[0]); ++i) {
        LNV_CHECK(lnv_and_fonts_xml_parse_(&tracker.iface, k_bad_xmls[i], strlen(k_bad_xmls[i]), &tbl) == LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_U64(tbl.family_count, 0u);
        LNV_CHECK_EQ_U64(tbl.font_count, 0u);
    }

    /* Reject embedded NUL byte. */
    {
        static const char k_nul_xml[] = "<familyset>\0</familyset>";
        LNV_CHECK(lnv_and_fonts_xml_parse_(&tracker.iface, k_nul_xml, sizeof(k_nul_xml) - 1u, &tbl) == LNV_ERR_INVALID_DATA);
    }

    /* Reject oversized XML (> 512 KiB). */
    {
        size_t big_sz = LNV_AND_FONTS_XML_MAX_BYTES + 1u;
        char *big = (char *)malloc(big_sz);
        LNV_REQUIRE(big != NULL);
        memset(big, ' ', big_sz);
        memcpy(big, "<familyset/>", 12u);
        LNV_CHECK(lnv_and_fonts_xml_parse_(&tracker.iface, big, big_sz, &tbl) == LNV_ERR_INVALID_DATA);
        free(big);
    }

    /* Reject excessive nesting depth (> LNV_AND_FONTS_MAX_DEPTH). */
    {
        char deep[512];
        size_t pos = 0u;
        uint32_t d;
        memcpy(deep + pos, "<familyset>", 11u);
        pos += 11u;
        for (d = 0u; d < LNV_AND_FONTS_MAX_DEPTH + 2u; ++d) {
            memcpy(deep + pos, "<a>", 3u);
            pos += 3u;
        }
        for (d = 0u; d < LNV_AND_FONTS_MAX_DEPTH + 2u; ++d) {
            memcpy(deep + pos, "</a>", 4u);
            pos += 4u;
        }
        memcpy(deep + pos, "</familyset>", 12u);
        pos += 12u;
        LNV_CHECK(lnv_and_fonts_xml_parse_(&tracker.iface, deep, pos, &tbl) == LNV_ERR_INVALID_DATA);
    }

    /* Reject excessive family count (> LNV_AND_FONTS_MAX_FAMILIES). */
    {
        size_t cap = (size_t)(LNV_AND_FONTS_MAX_FAMILIES + 2u) * 20u + 64u;
        char *many = (char *)malloc(cap);
        size_t pos = 0u;
        uint32_t k;
        LNV_REQUIRE(many != NULL);
        memcpy(many + pos, "<familyset>", 11u);
        pos += 11u;
        for (k = 0u; k <= LNV_AND_FONTS_MAX_FAMILIES; ++k) {
            memcpy(many + pos, "<family></family>", 17u);
            pos += 17u;
        }
        memcpy(many + pos, "</familyset>", 12u);
        pos += 12u;
        LNV_CHECK(lnv_and_fonts_xml_parse_(&tracker.iface, many, pos, &tbl) == LNV_ERR_INVALID_DATA);
        free(many);
    }

    /* Filename safety helper direct checks. */
    LNV_CHECK(lnv_and_fonts_is_safe_filename_("Roboto-Regular.ttf"));
    LNV_CHECK(lnv_and_fonts_is_safe_filename_("NotoSansCJK-Regular.ttc"));
    LNV_CHECK(!lnv_and_fonts_is_safe_filename_(""));
    LNV_CHECK(!lnv_and_fonts_is_safe_filename_("/system/fonts/Roboto-Regular.ttf"));
    LNV_CHECK(!lnv_and_fonts_is_safe_filename_("..\\Roboto-Regular.ttf"));
    LNV_CHECK(!lnv_and_fonts_is_safe_filename_(" Roboto-Regular.ttf"));
    LNV_CHECK(!lnv_and_fonts_is_safe_filename_("Roboto-Regular.ttf "));

    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

static void test_android_utf16_sa_breaks(void)
{
    static const uint32_t k_cps[] = {'A', 0x1F600u, 0x0E20u, 0x0E32u, 0xD800u, 0x110000u};
    uint16_t u16[16];
    uint32_t map[16];
    size_t u16_len = 0u;
    uint8_t brks[sizeof(k_cps) / sizeof(k_cps[0])];

    memset(u16, 0, sizeof(u16));
    memset(map, 0, sizeof(map));
    LNV_REQUIRE(lnv_and_utf32_to_utf16_map_(k_cps, 6u, false, u16, 16u, map, &u16_len));
    LNV_CHECK_EQ_U64(u16_len, 7u);
    LNV_CHECK_EQ_INT(u16[0], 'A');
    LNV_CHECK_EQ_INT(u16[1], 0xD83Du);
    LNV_CHECK_EQ_INT(u16[2], 0xDE00u);
    LNV_CHECK_EQ_INT(u16[3], 0x0E20u);
    LNV_CHECK_EQ_INT(u16[4], 0x0E32u);
    LNV_CHECK_EQ_INT(u16[5], 0xFFFDu);
    LNV_CHECK_EQ_INT(u16[6], 0xFFFDu);
    LNV_CHECK_EQ_INT(map[0], 0u);
    LNV_CHECK_EQ_INT(map[1], 1u);
    LNV_CHECK_EQ_INT(map[2], 1u);
    LNV_CHECK_EQ_INT(map[3], 2u);
    LNV_CHECK_EQ_INT(map[4], 3u);
    LNV_CHECK_EQ_INT(map[5], 4u);
    LNV_CHECK_EQ_INT(map[6], 5u);

    /* Insufficient capacity returns false without overflowing. */
    LNV_CHECK(!lnv_and_utf32_to_utf16_map_(k_cps, 6u, false, u16, 6u, map, &u16_len));

    /* prefer_monochrome strips U+FE0F. */
    {
        static const uint32_t k_heart[] = {0x2764u, 0xFE0Fu};
        LNV_REQUIRE(lnv_and_utf32_to_utf16_map_(k_heart, 2u, true, u16, 16u, map, &u16_len));
        LNV_CHECK_EQ_U64(u16_len, 1u);
        LNV_CHECK_EQ_INT(u16[0], 0x2764u);
        LNV_CHECK_EQ_INT(map[0], 0u);
    }

    /* Empty input succeeds with 0 length. */
    LNV_CHECK(lnv_and_utf32_to_utf16_map_(NULL, 0u, false, NULL, 0u, NULL, &u16_len));
    LNV_CHECK_EQ_U64(u16_len, 0u);

    /* ICU UTF-16 boundary -> codepoint mapping ignores DONE/0/OOB/mid-surrogate. */
    LNV_REQUIRE(lnv_and_utf32_to_utf16_map_(k_cps, 6u, false, u16, 16u, map, &u16_len));
    memset(brks, 0, sizeof(brks));
    lnv_and_icu_boundary_to_cp_(map, u16_len, -1, 6u, brks);
    lnv_and_icu_boundary_to_cp_(map, u16_len, 0, 6u, brks);
    lnv_and_icu_boundary_to_cp_(map, u16_len, 2, 6u, brks); /* mid-surrogate pair: must ignore */
    lnv_and_icu_boundary_to_cp_(map, u16_len, 8, 6u, brks); /* out of bounds: must ignore */
    LNV_CHECK_EQ_INT(brks[0], 0u);
    LNV_CHECK_EQ_INT(brks[1], 0u);
    LNV_CHECK_EQ_INT(brks[2], 0u);
    LNV_CHECK_EQ_INT(brks[3], 0u);
    LNV_CHECK_EQ_INT(brks[4], 0u);
    LNV_CHECK_EQ_INT(brks[5], 0u);

    lnv_and_icu_boundary_to_cp_(map, u16_len, 1, 6u, brks); /* after 'A' */
    lnv_and_icu_boundary_to_cp_(map, u16_len, 3, 6u, brks); /* after U+1F600 */
    lnv_and_icu_boundary_to_cp_(map, u16_len, 7, 6u, brks); /* end of buffer */
    LNV_CHECK_EQ_INT(brks[0], 1u);
    LNV_CHECK_EQ_INT(brks[1], 1u);
    LNV_CHECK_EQ_INT(brks[2], 0u);
    LNV_CHECK_EQ_INT(brks[3], 0u);
    LNV_CHECK_EQ_INT(brks[4], 0u);
    LNV_CHECK_EQ_INT(brks[5], 1u);
}

static float ls_width_(LnvTextEngine *eng, LnvFontCollection *fc, const char *text, float spacing,
                       const LnvFontFeature *features, uint32_t feature_count)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextMetrics tm;
    LnvTextLayout *ly = NULL;
    memset(&st, 0, sizeof(st));
    memset(&ld, 0, sizeof(ld));
    memset(&tm, 0, sizeof(tm));
    st.font.family = "LnvFeatures";
    st.size = 100.0f;
    st.letter_spacing = spacing;
    st.features = features;
    st.feature_count = feature_count;
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = fc;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_CHECK_OK(lnv_text_layout_create(eng, &ld, &ly));
    if (ly != NULL) {
        lnv_text_layout_metrics(ly, &tm);
        lnv_text_layout_destroy(ly);
    }
    return tm.width;
}

/* letter_spacing goes after every grapheme cluster (text.h). A ligature is one glyph for several of them, so ligatures
 * that are only for looks have to go while there is a spacing (RFC-0038 §2.1; CSS Text 3 §8.2 says the same). */
static void test_letter_spacing_and_ligatures(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *fc = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    LnvFontFeature f[2];
    size_t size = 0u;
    uint8_t *ttf = lnv_build_synth_features_ttf("LnvFeatures", &size);
    float loose;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = size;
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &fc) == LNV_OK);

    f[0].tag = LNV_FONT_TAG('l', 'i', 'g', 'a');
    f[0].value = 0u;
    LNV_CHECK_NEAR(ls_width_(eng, fc, "fi", 0.0f, NULL, 0u), (float)LNV_FEATFONT_FI_ADV * 0.1f, 0.01f);
    loose = ls_width_(eng, fc, "fi", 0.0f, f, 1u);
    LNV_CHECK(fabsf(loose - (float)LNV_FEATFONT_FI_ADV * 0.1f) > 1.0f);
    LNV_CHECK_NEAR(ls_width_(eng, fc, "fi", 3.0f, NULL, 0u), loose + 6.0f, 0.01f);
    LNV_CHECK_NEAR(ls_width_(eng, fc, "fi", -3.0f, NULL, 0u), loose - 6.0f, 0.01f);
    /* Not what the text without a spacing gets from the shaping cache afterwards. */
    LNV_CHECK_NEAR(ls_width_(eng, fc, "fi", 0.0f, NULL, 0u), (float)LNV_FEATFONT_FI_ADV * 0.1f, 0.01f);
    /* Who asks for the ligature by name gets it, and other features still count. */
    f[0].value = 1u;
    LNV_CHECK_NEAR(ls_width_(eng, fc, "fi", 3.0f, f, 1u), (float)LNV_FEATFONT_FI_ADV * 0.1f + 3.0f, 0.01f);
    f[0].tag = LNV_FONT_TAG('t', 'n', 'u', 'm');
    LNV_CHECK_NEAR(ls_width_(eng, fc, "1fi", 3.0f, f, 1u), (float)LNV_FEATFONT_TNUM_ADV * 0.1f + loose + 9.0f, 0.01f);
    f[1] = f[0];
    f[0].value = 0u; /* of two with the same name the later one counts */
    LNV_CHECK_NEAR(ls_width_(eng, fc, "1", 0.0f, f, 2u), (float)LNV_FEATFONT_TNUM_ADV * 0.1f, 0.01f);

    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* ---- Colours do not cut a word (KI-072) -------------------------------------------------------- */

typedef struct Paint_ {
    LnvTextEngine *eng;
    LnvFontCollection *fc;
    LnvTextStyle st[3];                                    /* the same but for the colour */
    LnvTextStyleRun runs[64];
    LnvTextLayoutDesc d;
} Paint_;

static void paint_init_(Paint_ *p, LnvTextEngine *eng, LnvFontCollection *fc, const char *family)
{
    uint32_t i;
    memset(p, 0, sizeof(*p));
    p->eng = eng;
    p->fc = fc;
    for (i = 0u; i < 3u; ++i) {
        p->st[i].font.family = family;
        p->st[i].size = 100.0f;
        p->st[i].color = lnv_color8((uint8_t)(50u + i), 0u, 0u, 255u);
    }
    p->d.size = (uint32_t)sizeof(p->d);
    p->d.fonts = fc;
    p->d.styles = p->st;
    p->d.style_count = 3u;
}

/* `which`: for each byte of `text` the style, '0' to '2'. NULL: all in the first. */
static LnvTextLayout *painted_(Paint_ *p, const char *text, const char *which)
{
    LnvTextLayout *ly = NULL;
    const size_t n = strlen(text);
    size_t i;
    p->d.text = text;
    p->d.text_len = n;
    p->d.runs = NULL;
    p->d.run_count = 0u;
    for (i = 0u; which != NULL && i < n; ++i) {
        if (i == 0u || which[i] != which[i - 1u]) {
            p->runs[p->d.run_count].start = i;
            p->runs[p->d.run_count].style = (uint32_t)(which[i] - '0');
            p->d.run_count++;
        }
        p->runs[p->d.run_count - 1u].end = i + 1u;
    }
    if (which != NULL) p->d.runs = p->runs;
    LNV_CHECK_OK(lnv_text_layout_create(p->eng, &p->d, &ly));
    return ly;
}

static void test_colours_do_not_cut(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *fc = NULL;
    LnvFontSource src[2];
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    LnvFontFeature liga[2];
    LnvTextLayout *ly;
    LnvGlyphRun r[4];
    LnvTextDecorationRect dec;
    Paint_ p;
    size_t size = 0u;
    uint32_t i;
    uint8_t *latin = lnv_build_synth_features_ttf("LnvFeatures", &size), *arabic;
    const float fi = (float)LNV_FEATFONT_FI_ADV * 0.1f;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(src, 0, sizeof(src));
    src[0].data = latin;
    src[0].data_size = size;
    arabic = build_arabic_joining_ttf(&size);
    src[1].data = arabic;
    src[1].data_size = size;
    fcd.sources = src;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &fc) == LNV_OK);

    /* The ligature is one glyph, in the colour of its first letter; the line under the second one begins behind it. */
    paint_init_(&p, eng, fc, "LnvFeatures");
    p.st[1].decoration = LNV_TEXT_UNDERLINE;
    ly = painted_(&p, "1fi1", "0011");
    LNV_REQUIRE(ly != NULL && lnv_text_layout_run_count(ly) == 2u);
    LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r[0]) && lnv_text_layout_run(ly, 1u, &r[1]));
    LNV_CHECK_EQ_INT(r[0].glyph_count, 2u);
    LNV_CHECK_EQ_INT(r[1].glyph_count, 1u);
    LNV_CHECK(r[0].text_start == 0u && r[0].text_end == 3u && r[1].text_start == 3u && r[1].text_end == 4u);
    LNV_CHECK(r[0].style == 0u && r[1].style == 1u && r[1].color.r == 51u);
    LNV_CHECK_NEAR(r[1].positions[0].x - r[0].positions[1].x, fi, 0.01f);
    LNV_REQUIRE(lnv_text_layout_decoration_count(ly) == 1u && lnv_text_layout_decoration(ly, 0u, &dec));
    LNV_CHECK_NEAR(dec.rect.x, r[1].positions[0].x, 0.01f);
    lnv_text_layout_destroy(ly);

    /* A letter and its accent are one character. */
    ly = painted_(&p, "f\xCC\x81" "1", "0110");
    LNV_REQUIRE(ly != NULL);
    LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 1u);
    lnv_text_layout_destroy(ly);

    /* What changes the letters does cut: another size, another spacing, another feature; not the same feature from somewhere else. */
    for (i = 0u; i < 4u; ++i) {
        paint_init_(&p, eng, fc, "LnvFeatures");
        liga[0].tag = LNV_FONT_TAG('l', 'i', 'g', 'a');
        liga[0].value = 1u;
        liga[1] = liga[0];
        if (i == 0u) p.st[1].size = 90.0f;
        if (i == 1u) p.st[1].letter_spacing = 1.0f;
        if (i == 2u) p.st[1].features = &liga[0], p.st[1].feature_count = 1u;
        if (i == 3u) {
            p.st[0].features = &liga[0];
            p.st[1].features = &liga[1];
            p.st[0].feature_count = p.st[1].feature_count = 1u;
            p.st[1].lang = "";
        }
        ly = painted_(&p, "fi", "01");
        LNV_REQUIRE(ly != NULL);
        LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), i < 3u ? 2u : 1u);
        lnv_text_layout_destroy(ly);
    }

    /* From the right to the left: each run has the bytes of its letters, and they stand side by side. */
    paint_init_(&p, eng, fc, "ArabJoin");
    ly = painted_(&p, "\xD8\xA8\xD8\xA8\xD8\xA8\xD8\xA8", "00112211");
    LNV_REQUIRE(ly != NULL && lnv_text_layout_run_count(ly) == 4u);
    for (i = 0u; i < 4u; ++i) {
        LNV_REQUIRE(lnv_text_layout_run(ly, i, &r[i]));
        LNV_CHECK_EQ_INT(r[i].glyph_count, 1u);
        LNV_CHECK(r[i].text_start == 6u - 2u * i && r[i].text_end == 8u - 2u * i);
        LNV_CHECK_EQ_INT(r[i].style, i == 1u ? 2u : i == 3u ? 0u : 1u);
        LNV_CHECK_EQ_INT(r[i].glyphs[0], i == 0u ? 4u : i == 3u ? 2u : 3u);
    }
    lnv_text_layout_destroy(ly);

    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(latin);
    free(arabic);
}

/* Any text in any colours has the glyphs of the same text in one, in the same places, and each run has the colour of its first character. */
static void test_colours_move_nothing(void)
{
    static const char *const pieces[] = {"f", "i", "1", " ", "fi", "f\xCC\x81", "\xD8\xA8", "\xD8\xA8\xD8\xA8", "\n", "\t", "\xE4\xBD\xA0", "-"};
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *fc = NULL;
    LnvFontSource src[2];
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    size_t size = 0u;
    uint32_t round, seed = 20u;
    uint8_t *latin = lnv_build_synth_features_ttf("LnvFeatures", &size), *arabic;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(src, 0, sizeof(src));
    src[0].data = latin;
    src[0].data_size = size;
    arabic = build_arabic_joining_ttf(&size);
    src[1].data = arabic;
    src[1].data_size = size;
    fcd.sources = src;
    fcd.source_count = 2u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &fc) == LNV_OK);

    for (round = 0u; round < 400u; ++round) {
        static LnvVec2 at[2][256];
        uint32_t glyphs[2][256], count[2] = {0u, 0u}, pass, i, k;
        char text[128], which[128];
        LnvTextLayout *ly[2];
        size_t n = 0u;
        Paint_ p;
                paint_init_(&p, eng, fc, "LnvFeatures, ArabJoin");
        which[0] = '0';
        for (i = 0u; i < 24u; ++i) {
            const char *piece;
            seed = seed * 1103515245u + 12345u;
            piece = pieces[(seed >> 16) % (sizeof(pieces) / sizeof(pieces[0]))];
            memcpy(text + n, piece, strlen(piece));
            n += strlen(piece);
        }
        text[n] = '\0';
        for (i = 0u; i < n; ++i) {                          /* another colour where a character begins, now and then */
            seed = seed * 1103515245u + 12345u;
            if (i > 0u) which[i] = which[i - 1u];
            if (((unsigned char)text[i] & 0xC0u) != 0x80u && (seed >> 16) % 3u == 0u) which[i] = (char)('0' + (seed >> 20) % 3u);
        }
        which[n] = '\0';
        p.d.max_width = round % 4u == 0u ? 0.0f : 150.0f + (float)(round % 7u) * 60.0f;
        p.d.wrap = round % 4u == 0u ? LNV_TEXT_WRAP_NONE : LNV_TEXT_WRAP_WORD;
        p.d.align = round % 5u == 0u ? LNV_TEXT_ALIGN_JUSTIFY : LNV_TEXT_ALIGN_START;
        if (round % 6u == 1u) {
            p.d.max_lines = 2u;
            p.d.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        }
        for (pass = 0u; pass < 2u; ++pass) {
            ly[pass] = painted_(&p, text, pass == 0u ? NULL : which);
            LNV_REQUIRE(ly[pass] != NULL);
            for (i = 0u; i < lnv_text_layout_run_count(ly[pass]); ++i) {
                LnvGlyphRun r;
                LNV_REQUIRE(lnv_text_layout_run(ly[pass], i, &r));
                for (k = 0u; k < r.glyph_count && count[pass] < 256u; ++k) {
                    glyphs[pass][count[pass]] = r.glyphs[k];
                    at[pass][count[pass]++] = r.positions[k];
                }
                if (pass == 1u && p.d.max_lines == 0u) LNV_CHECK_EQ_INT(r.style, which[r.text_start] - '0');
            }
        }
        LNV_CHECK_EQ_INT(count[0], count[1]);
        for (i = 0u; i < count[0] && i < count[1]; ++i) {
            LNV_CHECK_EQ_INT(glyphs[0][i], glyphs[1][i]);
            LNV_CHECK_NEAR(at[0][i].x, at[1][i].x, 0.01f);
            LNV_CHECK_NEAR(at[0][i].y, at[1][i].y, 0.01f);
        }
        for (i = 0u; i <= n; ++i) {
            LnvTextPosition pos;
            LnvTextCaret a, b;
            if (i < n && (((unsigned char)text[i] & 0xC0u) == 0x80u || (unsigned char)text[i] == 0xCCu)) continue;   /* not within a character */
            memset(&pos, 0, sizeof(pos));
            pos.offset = i;
            lnv_text_layout_caret(ly[0], pos, &a);
            lnv_text_layout_caret(ly[1], pos, &b);
            LNV_CHECK_NEAR(a.primary.x, b.primary.x, 0.01f);
            LNV_CHECK_NEAR(a.primary.y, b.primary.y, 0.01f);
        }
        lnv_text_layout_destroy(ly[0]);
        lnv_text_layout_destroy(ly[1]);
        if (lnv_test_current_failed()) {
            printf("round %u: %s\n", (unsigned)round, which);
            break;
        }
    }
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(latin);
    free(arabic);
}

static void test_decorations_rfc0045(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    size_t sz = 0u;
    TestFontSpec sp = {"Deco45", 400u, 5u, false, false, false, 800, -200, 0, 700, -150, 0, 0x20u, 0x7Eu};
    uint8_t *ttf = build_test_ttf(&sp, &sz);
    LnvTextStyle styles[2];
    LnvTextStyleRun runs[2];
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly = NULL;
    LnvTextDecorationRect d0, d1, d2;
    LnvTextLine ln0;
    LnvGlyphRun gr;
    LnvFontMetrics fm;

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(styles, 0, sizeof(styles));
    styles[0].font.family = "Deco45";
    styles[0].size = 20.0f;
    styles[0].color = lnv_color8(20u, 30u, 40u, 255u);
    ld.fonts = col;
    ld.text = "abcd";
    ld.text_len = 4u;
    ld.styles = styles;
    ld.style_count = 1u;

    /* 1. Validation: unknown bit, unknown style, negative/non-finite thickness, non-finite offset. */
    styles[0].decoration = 0x8u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    styles[0].decoration = LNV_TEXT_UNDERLINE;
    styles[0].decoration_style = 6u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    styles[0].decoration_style = LNV_TEXT_DECORATION_WAVY;
    styles[0].decoration_thickness = -0.5f;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    styles[0].decoration_thickness = NAN;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    styles[0].decoration_thickness = INFINITY;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    styles[0].decoration_thickness = 2.0f;
    styles[0].decoration_offset = NAN;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    styles[0].decoration_offset = -INFINITY;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);

    /* 2. All 3 positions (UNDERLINE, STRIKETHROUGH, OVERLINE) with DOUBLE, explicit thickness & offset. */
    styles[0].decoration = LNV_TEXT_UNDERLINE | LNV_TEXT_STRIKETHROUGH | LNV_TEXT_OVERLINE;
    styles[0].decoration_style = LNV_TEXT_DECORATION_DOUBLE;
    styles[0].decoration_thickness = 2.0f;
    styles[0].decoration_offset = 3.0f;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_text_layout_decoration_count(ly), 3u);
    LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &ln0));
    LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &gr));
    lnv_font_face_metrics(gr.face, gr.size, &fm);

    LNV_REQUIRE(lnv_text_layout_decoration(ly, 0u, &d0)); /* underline */
    LNV_REQUIRE(lnv_text_layout_decoration(ly, 1u, &d1)); /* strikethrough */
    LNV_REQUIRE(lnv_text_layout_decoration(ly, 2u, &d2)); /* overline */
    LNV_CHECK_EQ_INT(d0.style, LNV_TEXT_DECORATION_DOUBLE);
    LNV_CHECK_NEAR(d0.thickness, 2.0f, 0.01f);
    LNV_CHECK_NEAR(d0.rect.h, 6.0f, 0.01f); /* 3 * thickness */
    LNV_CHECK_NEAR(d0.rect.y, (ln0.baseline - fm.underline_position) + 3.0f, 0.01f);

    LNV_CHECK_NEAR(d1.thickness, 2.0f, 0.01f);
    LNV_CHECK_NEAR(d1.rect.h, 6.0f, 0.01f);
    /* Strikethrough centered on baseline - strikeout_position + 0.5*t, unaffected by offset. */
    LNV_CHECK_NEAR(d1.rect.y + 0.5f * d1.rect.h, (ln0.baseline - fm.strikeout_position) + 0.5f * 2.0f, 0.01f);

    LNV_CHECK_NEAR(d2.thickness, 2.0f, 0.01f);
    LNV_CHECK_NEAR(d2.rect.h, 6.0f, 0.01f);
    /* Overline bottom sits at baseline - ascent - offset, growing upward by 3t. */
    LNV_CHECK_NEAR(d2.rect.y + d2.rect.h, (ln0.baseline - fm.ascent) - 3.0f, 0.01f);
    lnv_text_layout_destroy(ly);

    /* 3. WAVY & DASHED dimensions + merging honors thickness equality. */
    styles[0].decoration = LNV_TEXT_UNDERLINE;
    styles[0].decoration_style = LNV_TEXT_DECORATION_WAVY;
    styles[0].decoration_thickness = 1.5f;
    styles[0].decoration_offset = 0.0f;
    styles[1] = styles[0];
    styles[1].decoration_thickness = 2.5f;
    runs[0].start = 0u; runs[0].end = 2u; runs[0].style = 0u;
    runs[1].start = 2u; runs[1].end = 4u; runs[1].style = 1u;
    ld.style_count = 2u;
    ld.runs = runs;
    ld.run_count = 2u;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_text_layout_decoration_count(ly), 2u); /* different thickness -> not merged */
    LNV_REQUIRE(lnv_text_layout_decoration(ly, 0u, &d0));
    LNV_REQUIRE(lnv_text_layout_decoration(ly, 1u, &d1));
    LNV_CHECK_NEAR(d0.thickness, 1.5f, 0.01f);
    LNV_CHECK_NEAR(d0.rect.h, 4.5f, 0.01f);
    LNV_CHECK_NEAR(d1.thickness, 2.5f, 0.01f);
    LNV_CHECK_NEAR(d1.rect.h, 7.5f, 0.01f);
    lnv_text_layout_destroy(ly);

    styles[1].decoration_thickness = 1.5f;
    styles[0].decoration_style = LNV_TEXT_DECORATION_DASHED;
    styles[1].decoration_style = LNV_TEXT_DECORATION_DASHED;
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_text_layout_decoration_count(ly), 1u); /* identical -> merged */
    LNV_REQUIRE(lnv_text_layout_decoration(ly, 0u, &d0));
    LNV_CHECK_NEAR(d0.thickness, 1.5f, 0.01f);
    LNV_CHECK_NEAR(d0.rect.h, 1.5f, 0.01f);
    lnv_text_layout_destroy(ly);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* Simple independent reference oracle for RFC-0045 §2 on a fixed-advance line of clusters. */
static void ellipsis_oracle_pick_(const float *adv, const bool *is_space, uint32_t n, float max_w, float ell_w,
                                  LnvTextOverflow mode, uint32_t *out_p_end, uint32_t *out_s_start)
{
    float avail = max_w - ell_w;
    uint32_t p_end = 0u, s_start = n, i;
    if (avail <= 0.0f) {
        *out_p_end = 0u;
        *out_s_start = n;
        return;
    }
    if (mode == LNV_TEXT_OVERFLOW_ELLIPSIS) {
        float acc = 0.0f;
        for (i = 0u; i < n; ++i) {
            if (acc + adv[i] > avail + 1e-4f) break;
            acc += adv[i];
            if (!is_space[i]) p_end = i + 1u;
        }
    } else if (mode == LNV_TEXT_OVERFLOW_ELLIPSIS_START) {
        float acc = 0.0f;
        for (i = n; i > 0u; --i) {
            if (acc + adv[i - 1u] > avail + 1e-4f) break;
            acc += adv[i - 1u];
            if (!is_space[i - 1u]) s_start = i - 1u;
        }
    } else {
        float half = avail * 0.5f, p_raw = 0.0f, p_used = 0.0f;
        float s_raw = 0.0f, s_used = 0.0f, rem;
        for (i = 0u; i < n; ++i) {
            if (p_raw + adv[i] > half + 1e-4f) break;
            p_raw += adv[i];
            if (!is_space[i]) { p_end = i + 1u; p_used = p_raw; }
        }
        rem = avail - p_used;
        for (i = n; i > p_end; --i) {
            if (s_raw + adv[i - 1u] > rem + 1e-4f) break;
            s_raw += adv[i - 1u];
            if (!is_space[i - 1u]) { s_start = i - 1u; s_used = s_raw; }
        }
        rem = avail - s_used;
        p_raw = p_used;
        for (i = p_end; i < s_start; ++i) {
            if (p_raw + adv[i] > rem + 1e-4f) break;
            p_raw += adv[i];
            if (!is_space[i]) { p_end = i + 1u; p_used = p_raw; }
        }
    }
    *out_p_end = p_end;
    *out_s_start = s_start;
}

static void test_ellipsis_placement_and_oracle(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    size_t ttf_sz = 0u;
    uint8_t *ttf = lnv_build_synth_multiscript_ttf("EllMulti", &ttf_sz);
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly = NULL;
    LnvTextMetrics tm;
    LnvTextLine ln;
    uint32_t rng = 0x12345678u;
    uint32_t round;

    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "EllMulti";
    st.size = 20.0f;
    st.color = lnv_color8(20u, 20u, 20u, 255u);
    ld.fonts = col;
    ld.styles = &st;
    ld.style_count = 1u;

    /* Measure actual ellipsis width for this font (falls back to "..." = 3 glyphs when U+2026 is absent). */
    float ell_w = 0.0f;
    {
        ld.text = "abcdefgh";
        ld.text_len = 8u;
        ld.max_width = 1.0f;
        ld.wrap = LNV_TEXT_WRAP_NONE;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        ell_w = tm.width;
        LNV_CHECK(ell_w > 0.0f);
        lnv_text_layout_destroy(ly);
    }

    /* 1. Basic START & MIDDLE on path string; verify omitted byte range and line.end = paragraph end. */
    {
        const char *path = "/home/user/projects/lunivect/readme.txt";
        size_t plen = strlen(path);
        uint32_t rc;
        LnvGlyphRun r0, r1, r2;
        ld.text = path;
        ld.text_len = plen;
        ld.max_width = 140.0f;
        ld.wrap = LNV_TEXT_WRAP_NONE;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK(tm.truncated);
        LNV_CHECK(tm.width <= 140.05f);
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &ln));
        LNV_CHECK_EQ_U64(ln.start, 0u);
        LNV_CHECK_EQ_U64(ln.end, plen);
        rc = lnv_text_layout_run_count(ly);
        LNV_CHECK_EQ_INT(rc, 3u); /* prefix + ellipsis + suffix */
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
        LNV_REQUIRE(lnv_text_layout_run(ly, 1u, &r1));
        LNV_REQUIRE(lnv_text_layout_run(ly, 2u, &r2));
        LNV_CHECK_EQ_U64(r0.text_start, 0u);
        LNV_CHECK(r0.text_end > 0u && r0.text_end == r1.text_start);
        LNV_CHECK(r1.text_end > r1.text_start && r1.text_end == r2.text_start);
        LNV_CHECK(r2.text_start < plen && r2.text_end == plen);
        lnv_text_layout_destroy(ly);

        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_START;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK(tm.truncated);
        LNV_CHECK(tm.width <= 140.05f);
        LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 2u); /* ellipsis + suffix */
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
        LNV_REQUIRE(lnv_text_layout_run(ly, 1u, &r1));
        LNV_CHECK_EQ_U64(r0.text_start, 0u);
        LNV_CHECK(r0.text_end > 0u && r0.text_end == r1.text_start);
        LNV_CHECK(r1.text_start < plen && r1.text_end == plen);
        lnv_text_layout_destroy(ly);
    }

    /* 2. Rule 3: hidden following paragraphs or max_width==0 downgrade START/MIDDLE to ELLIPSIS. */
    {
        const char *two_p = "First paragraph is long enough\nSecond paragraph";
        LnvGlyphRun last_r;
        uint32_t rc;
        ld.text = two_p;
        ld.text_len = strlen(two_p);
        ld.max_width = 140.0f;
        ld.max_lines = 1u;
        ld.wrap = LNV_TEXT_WRAP_WORD;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        rc = lnv_text_layout_run_count(ly);
        LNV_REQUIRE(rc >= 1u);
        LNV_REQUIRE(lnv_text_layout_run(ly, rc - 1u, &last_r));
        LNV_CHECK_EQ_U64(last_r.text_start, last_r.text_end);
        lnv_text_layout_destroy(ly);

        ld.max_width = 0.0f;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_START;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        rc = lnv_text_layout_run_count(ly);
        LNV_REQUIRE(rc >= 1u);
        LNV_REQUIRE(lnv_text_layout_run(ly, rc - 1u, &last_r));
        LNV_CHECK_EQ_U64(last_r.text_start, last_r.text_end);
        lnv_text_layout_destroy(ly);

        ld.max_width = 140.0f;
        ld.max_lines = 0u;
        ld.wrap = LNV_TEXT_WRAP_NONE;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK_EQ_INT(tm.line_count, 2u);
        LNV_CHECK(tm.width <= 140.05f);
        {
            LnvGlyphRun r1;
            LNV_REQUIRE(lnv_text_layout_run_count(ly) >= 4u);
            LNV_REQUIRE(lnv_text_layout_run(ly, 1u, &r1));
            LNV_CHECK(r1.line == 0u && r1.text_end > r1.text_start);
        }
        lnv_text_layout_destroy(ly);
    }

    /* 2b. A line that ends in the middle of a paragraph (U+2028, VT, FF) is shortened by itself: what comes after it has its own line. */
    {
        static const char *const texts[3] = {"First line is long enough\xe2\x80\xa8Second one is long too", "First line is long enough\vSecond one is long too",
                                             "First line is long enough\fSecond one is long too"};
        uint32_t t, mode, ri;
        for (t = 0u; t < 3u; ++t) {
            for (mode = LNV_TEXT_OVERFLOW_ELLIPSIS_START; mode <= LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE; ++mode) {
                const size_t first = strlen("First line is long enough");
                LnvTextLine l0, l1;
                size_t shown_to = 0u;
                ld.text = texts[t];
                ld.text_len = strlen(texts[t]);
                ld.max_width = 140.0f;
                ld.max_lines = 0u;
                ld.wrap = LNV_TEXT_WRAP_NONE;
                ld.overflow = mode;
                LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
                LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0) && lnv_text_layout_line(ly, 1u, &l1));
                LNV_CHECK(!lnv_text_layout_line(ly, 2u, &ln));
                LNV_CHECK_EQ_U64(l0.end, l1.start);
                LNV_CHECK_EQ_U64(l1.end, ld.text_len);
                for (ri = 0u; ri < lnv_text_layout_run_count(ly); ++ri) {
                    LnvGlyphRun r;
                    LNV_REQUIRE(lnv_text_layout_run(ly, ri, &r));
                    if (r.line == 0u && r.text_end > shown_to) shown_to = r.text_end;
                    LNV_CHECK(r.text_start >= (r.line == 0u ? l0.start : l1.start) && r.text_end <= (r.line == 0u ? l0.end : l1.end));
                }
                LNV_CHECK_EQ_U64(shown_to, first);
                lnv_text_layout_destroy(ly);

                /* Only the first is shown: "..." at its end, as if a paragraph followed, whether it fits or not, and wrapped or not. */
                {
                    uint32_t k;
                    for (k = 0u; k < 4u; ++k) {
                        LnvGlyphRun last;
                        ld.max_width = (k & 1u) != 0u ? 140.0f : 2000.0f;
                        ld.max_lines = 1u;
                        ld.wrap = (k & 2u) != 0u ? LNV_TEXT_WRAP_NONE : LNV_TEXT_WRAP_WORD;
                        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
                        LNV_REQUIRE(lnv_text_layout_run_count(ly) >= 2u);
                        LNV_REQUIRE(lnv_text_layout_run(ly, lnv_text_layout_run_count(ly) - 1u, &last));
                        LNV_CHECK_EQ_U64(last.text_start, last.text_end);
                        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &last));
                        LNV_CHECK(last.text_start == 0u && last.text_end <= first);
                        lnv_text_layout_destroy(ly);
                    }
                }
            }
        }
    }

    /* 3. Edge cases: narrower than ellipsis, all spaces, RTL & mixed bidi, combining mark intact. */
    {
        LnvGlyphRun gr;
        ld.text = "abcdefgh";
        ld.text_len = 8u;
        ld.max_width = 6.0f;
        ld.max_lines = 0u;
        ld.wrap = LNV_TEXT_WRAP_NONE;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 1u);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &gr));
        LNV_CHECK_EQ_U64(gr.text_start, 0u);
        LNV_CHECK_EQ_U64(gr.text_end, 8u);
        lnv_text_layout_destroy(ly);

        ld.text = "            ";
        ld.text_len = 12u;
        ld.max_width = 60.0f;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 1u);
        lnv_text_layout_destroy(ly);

        /* Combining acute mark "e\xCC\x81" must never be split by ellipsis. */
        {
            const char *comb = "e\xCC\x81" "e\xCC\x81" "e\xCC\x81" "e\xCC\x81" "e\xCC\x81" "e\xCC\x81" "e\xCC\x81" "e\xCC\x81";
            size_t clen = strlen(comb);
            uint32_t rc, ri;
            ld.text = comb;
            ld.text_len = clen;
            ld.max_width = ell_w + 35.0f;
            ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            rc = lnv_text_layout_run_count(ly);
            for (ri = 0u; ri < rc; ++ri) {
                LNV_REQUIRE(lnv_text_layout_run(ly, ri, &gr));
                LNV_CHECK((gr.text_start % 3u) == 0u);
                LNV_CHECK((gr.text_end % 3u) == 0u);
            }
            lnv_text_layout_destroy(ly);
        }

        /* Pure Hebrew RTL with MIDDLE: ellipsis sits visually between suffix (left) and prefix (right). */
        {
            const char *heb = "\xD7\x90\xD7\x91\xD7\x92\xD7\x93\xD7\x94\xD7\x95\xD7\x96\xD7\x97\xD7\x98\xD7\x99";
            size_t hlen = strlen(heb);
            LnvGlyphRun r0, r1, r2;
            ld.text = heb;
            ld.text_len = hlen;
            ld.max_width = ell_w + 56.0f; /* room for ~2 prefix + ellipsis + ~2 suffix */
            ld.direction = LNV_TEXT_DIRECTION_AUTO;
            ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 3u);
            LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
            LNV_REQUIRE(lnv_text_layout_run(ly, 1u, &r1));
            LNV_REQUIRE(lnv_text_layout_run(ly, 2u, &r2));
            LNV_CHECK_EQ_INT(r1.bidi_level, 1u);
            LNV_CHECK_EQ_U64(r2.text_start, 0u);
            LNV_CHECK(r2.text_end > 0u && r2.text_end == r1.text_start);
            LNV_CHECK(r1.text_end > r1.text_start && r1.text_end == r0.text_start);
            LNV_CHECK(r0.text_end == hlen);
            lnv_text_layout_destroy(ly);
        }

        /* Mixed bidi LTR prefix + RTL suffix with MIDDLE: ellipsis gets paragraph level (0). */
        {
            const char *mix = "ABCD \xD7\x90\xD7\x91\xD7\x92\xD7\x93\xD7\x94\xD7\x95\xD7\x96\xD7\x97";
            LnvGlyphRun r0, r1, r2;
            ld.text = mix;
            ld.text_len = strlen(mix);
            ld.max_width = ell_w + 68.0f;
            ld.direction = LNV_TEXT_DIRECTION_LTR;
            ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 3u);
            LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
            LNV_REQUIRE(lnv_text_layout_run(ly, 1u, &r1));
            LNV_REQUIRE(lnv_text_layout_run(ly, 2u, &r2));
            LNV_CHECK_EQ_INT(r0.bidi_level, 0u);
            LNV_CHECK_EQ_INT(r1.bidi_level, 0u);
            LNV_CHECK_EQ_INT(r2.bidi_level, 1u);
            LNV_CHECK_EQ_U64(r0.text_end, r1.text_start);
            LNV_CHECK_EQ_U64(r1.text_end, r2.text_start);
            lnv_text_layout_destroy(ly);
        }
    }

    /* 4. 300-round randomized differential test against the independent oracle (proportional advances!). */
    {
        float glyph_adv[128];
        uint32_t ch;
        memset(glyph_adv, 0, sizeof(glyph_adv));
        for (ch = 32u; ch < 127u; ++ch) {
            char one[2];
            one[0] = (char)ch;
            one[1] = '\0';
            ld.text = one;
            ld.text_len = 1u;
            ld.max_width = 0.0f;
            ld.max_lines = 0u;
            ld.direction = LNV_TEXT_DIRECTION_LTR;
            ld.wrap = LNV_TEXT_WRAP_NONE;
            ld.overflow = LNV_TEXT_OVERFLOW_CLIP;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_metrics(ly, &tm);
            glyph_adv[ch] = tm.width;
            lnv_text_layout_destroy(ly);
        }

        for (round = 0u; round < 300u; ++round) {
            char buf[64];
            float adv[64];
            bool sp[64];
            float total_w = 0.0f;
            uint32_t len, ci, p_exp = 0u, s_exp = 0u;
            float max_w;
            LnvTextOverflow ov;

            rng = rng * 1664525u + 1013904223u;
            len = 4u + (rng % 36u);
            for (ci = 0u; ci < len; ++ci) {
                rng = rng * 1664525u + 1013904223u;
                if ((rng % 5u) == 0u) {
                    buf[ci] = ' ';
                    sp[ci] = true;
                } else {
                    buf[ci] = (char)('a' + (rng % 26u));
                    sp[ci] = false;
                }
                adv[ci] = glyph_adv[(unsigned char)buf[ci]];
                total_w += adv[ci];
            }
            buf[len] = '\0';
            rng = rng * 1664525u + 1013904223u;
            ov = 1u + (rng % 3u);
            rng = rng * 1664525u + 1013904223u;
            max_w = 6.0f + (float)(rng % (uint32_t)(total_w + 48.0f));

            ld.text = buf;
            ld.text_len = len;
            ld.max_width = max_w;
            ld.max_lines = 0u;
            ld.direction = LNV_TEXT_DIRECTION_LTR;
            ld.wrap = LNV_TEXT_WRAP_NONE;
            ld.overflow = ov;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_metrics(ly, &tm);
            if (total_w <= max_w + 1e-4f) {
                LNV_CHECK(!tm.truncated);
            } else {
                uint32_t rc = lnv_text_layout_run_count(ly), ri;
                uint32_t got_p = 0u, got_s = len;
                LNV_CHECK(tm.truncated);
                if (max_w >= ell_w) LNV_CHECK(tm.width <= max_w + 0.05f);
                ellipsis_oracle_pick_(adv, sp, len, max_w, ell_w, ov, &p_exp, &s_exp);
                if (ov == LNV_TEXT_OVERFLOW_ELLIPSIS) {
                    LnvGlyphRun gr0;
                    LNV_REQUIRE(rc >= 1u && rc <= 2u);
                    LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &gr0));
                    got_p = (rc == 2u) ? (uint32_t)gr0.text_end : 0u;
                } else {
                    /* Identify ellipsis run (covers [p, s]) vs prefix/suffix runs. */
                    for (ri = 0u; ri < rc; ++ri) {
                        LnvGlyphRun gr;
                        LNV_REQUIRE(lnv_text_layout_run(ly, ri, &gr));
                        if (ri == 0u && rc >= 2u && gr.text_start == 0u &&
                            !(rc == 2u && s_exp < len && p_exp == 0u)) {
                            got_p = (uint32_t)gr.text_end;
                        }
                        if (ri + 1u == rc && rc >= 2u && gr.text_end == len &&
                            !(rc == 2u && p_exp > 0u && s_exp == len)) {
                            got_s = (uint32_t)gr.text_start;
                        }
                    }
                }
                LNV_CHECK_EQ_INT(got_p, p_exp);
                LNV_CHECK_EQ_INT(got_s, s_exp);
            }
            lnv_text_layout_destroy(ly);
        }
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

static void test_ellipsis_caret_and_64k(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    size_t ttf_sz = 0u;
    uint8_t *ttf = lnv_build_synth_multiscript_ttf("EllCaret", &ttf_sz);
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly = NULL;
    float ell_w = 0.0f;
    uint32_t ci;

    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "EllCaret";
    st.size = 20.0f;
    st.color = lnv_color8(20u, 20u, 20u, 255u);
    ld.fonts = col;
    ld.styles = &st;
    ld.style_count = 1u;
    ld.wrap = LNV_TEXT_WRAP_NONE;

    {
        LnvTextMetrics tm;
        ld.text = "abcdefgh";
        ld.text_len = 8u;
        ld.max_width = 1.0f;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        ell_w = tm.width;
        lnv_text_layout_destroy(ly);
    }

    /* 1. Full 4-function caret/hit_test/move/selection_rects consistency on LTR, RTL, mixed MIDDLE & START. */
    {
        static const struct { const char *txt; LnvTextDirection dir; LnvTextOverflow ov; float extra_w; } cases[] = {
            {"abcdefghijkl", LNV_TEXT_DIRECTION_LTR, LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE, 56.0f},
            {"abcdefghijkl", LNV_TEXT_DIRECTION_LTR, LNV_TEXT_OVERFLOW_ELLIPSIS_START, 56.0f},
            {"\xD7\x90\xD7\x91\xD7\x92\xD7\x93\xD7\x94\xD7\x95\xD7\x96\xD7\x97\xD7\x98\xD7\x99",
             LNV_TEXT_DIRECTION_RTL, LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE, 56.0f},
            {"\xD7\x90\xD7\x91\xD7\x92\xD7\x93\xD7\x94\xD7\x95\xD7\x96\xD7\x97\xD7\x98\xD7\x99",
             LNV_TEXT_DIRECTION_RTL, LNV_TEXT_OVERFLOW_ELLIPSIS_START, 56.0f},
            {"ABCD \xD7\x90\xD7\x91\xD7\x92\xD7\x93\xD7\x94\xD7\x95\xD7\x96\xD7\x97",
             LNV_TEXT_DIRECTION_LTR, LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE, 68.0f},
        };
        for (ci = 0u; ci < LNV_ARRAY_COUNT(cases); ++ci) {
            size_t tlen = strlen(cases[ci].txt);
            LnvTextLine ln;
            LnvGlyphRun ell_r;
            bool found_ell = false;
            uint32_t rc;
            float ell_x0 = 0.0f, ell_x1 = 0.0f, ell_lead_x = 0.0f;
            size_t off;
            LnvTextPosition cur;

            ld.text = cases[ci].txt;
            ld.text_len = tlen;
            ld.direction = cases[ci].dir;
            ld.overflow = cases[ci].ov;
            ld.max_width = ell_w + cases[ci].extra_w;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &ln));
            rc = lnv_text_layout_run_count(ly);
            memset(&ell_r, 0, sizeof(ell_r));
            /* In MIDDLE: middle run (index 1 of 3); in START: run 0 (LTR) or run rc-1 (RTL). */
            {
                uint32_t ell_idx = 0u;
                if (cases[ci].ov == LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE) {
                    LNV_REQUIRE(rc == 3u);
                    ell_idx = 1u;
                } else {
                    LNV_REQUIRE(rc == 2u);
                    ell_idx = (cases[ci].dir == LNV_TEXT_DIRECTION_RTL) ? 1u : 0u;
                }
                LNV_REQUIRE(lnv_text_layout_run(ly, ell_idx, &ell_r));
                LNV_REQUIRE(ell_r.text_end > ell_r.text_start);
                ell_x0 = ell_r.positions[0].x;
                ell_x1 = ell_x0 + ell_w;
                ell_lead_x = ((ell_r.bidi_level & 1u) != 0u) ? ell_x1 : ell_x0;
                found_ell = true;
            }
            LNV_REQUIRE(found_ell);

            /* Walk every grapheme offset 0..tlen. */
            off = 0u;
            for (;;) {
                LnvTextPosition p = {off, LNV_TEXT_AFFINITY_DOWNSTREAM};
                LnvTextCaret ct;
                lnv_text_layout_caret(ly, p, &ct);
                LNV_CHECK(ct.primary.x >= ln.x - 0.5f && ct.primary.x <= ln.x + ln.width + 0.5f);
                if (off > ell_r.text_start && off < ell_r.text_end) {
                    LNV_CHECK_NEAR(ct.primary.x, ell_lead_x, 0.25f);
                }
                if (off == tlen) break;
                off = lnv_text_next_grapheme(cases[ci].txt, tlen, off);
            }

            /* Hit-test leading vs trailing half of ellipsis box. */
            {
                LnvTextPosition h_lead, h_trail;
                float cy = ln.baseline - ln.ascent * 0.5f;
                bool rtl_ell = (ell_r.bidi_level & 1u) != 0u;
                float lead_pt = rtl_ell ? (ell_x1 - 2.0f) : (ell_x0 + 2.0f);
                float trail_pt = rtl_ell ? (ell_x0 + 2.0f) : (ell_x1 - 2.0f);
                LNV_CHECK(lnv_text_layout_hit_test(ly, lnv_vec2(lead_pt, cy), &h_lead));
                LNV_CHECK(lnv_text_layout_hit_test(ly, lnv_vec2(trail_pt, cy), &h_trail));
                LNV_CHECK_EQ_U64(h_lead.offset, ell_r.text_start);
                LNV_CHECK_EQ_U64(h_trail.offset, ell_r.text_end);
            }

            /* Selection touching or crossing omitted range highlights the entire ellipsis box. */
            {
                LnvRect srects[8];
                uint32_t sn;
                size_t mid = lnv_text_next_grapheme(cases[ci].txt, tlen, ell_r.text_start);
                if (mid < ell_r.text_end) {
                    sn = lnv_text_layout_selection_rects(ly, ell_r.text_start, mid, srects, 8u);
                    LNV_CHECK_EQ_INT(sn, 1u);
                    LNV_CHECK_NEAR(srects[0].x, ell_x0, 0.25f);
                    LNV_CHECK_NEAR(srects[0].w, ell_w, 0.25f);
                }
                sn = lnv_text_layout_selection_rects(ly, 0u, tlen, srects, 8u);
                LNV_CHECK_EQ_INT(sn, 1u);
                LNV_CHECK_NEAR(srects[0].w, ln.width, 0.5f);
            }

            /* Visual MOVE_RIGHT from line start to line end crosses ellipsis in one step and never lands inside it. */
            cur = lnv_text_layout_move(ly, (LnvTextPosition){0u, LNV_TEXT_AFFINITY_DOWNSTREAM}, LNV_TEXT_MOVE_LINE_START);
            {
                uint32_t steps = 0u;
                LnvTextPosition end_p = lnv_text_layout_move(ly, cur, LNV_TEXT_MOVE_LINE_END);
                while (steps < 32u) {
                    LnvTextPosition nxt = lnv_text_layout_move(ly, cur, LNV_TEXT_MOVE_RIGHT);
                    LNV_CHECK(!(nxt.offset > ell_r.text_start && nxt.offset < ell_r.text_end));
                    if (nxt.offset == cur.offset && nxt.affinity == cur.affinity) break;
                    cur = nxt;
                    steps++;
                }
                LNV_CHECK_EQ_U64(cur.offset, end_p.offset);
                LNV_CHECK(steps <= 10u);
                while (steps > 0u) {
                    LnvTextPosition prv = lnv_text_layout_move(ly, cur, LNV_TEXT_MOVE_LEFT);
                    LNV_CHECK(!(prv.offset > ell_r.text_start && prv.offset < ell_r.text_end));
                    cur = prv;
                    steps--;
                }
            }
            lnv_text_layout_destroy(ly);
        }
    }

    /* 2. 64 KiB single-line ELLIPSIS_MIDDLE: linear O(n) scan steps, exact prefix/suffix. */
    {
        const size_t n64 = 65536u;
        char *big = (char *)malloc(n64 + 1u);
        uint64_t steps_end = 0u, steps_mid = 0u;
        LnvTextMetrics tm;
        LnvGlyphRun r0, r2;
        size_t k;
        LNV_REQUIRE(big != NULL);
        for (k = 0u; k < n64; ++k) big[k] = (char)('a' + (k % 26u));
        big[n64] = '\0';

        ld.text = big;
        ld.text_len = n64;
        ld.direction = LNV_TEXT_DIRECTION_LTR;
        ld.max_width = 240.0f;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        lnv_text_perf_reset_counters_();
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        steps_end = lnv_text_perf_layout_scan_steps_();
        lnv_text_layout_destroy(ly);

        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE;
        lnv_text_perf_reset_counters_();
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        steps_mid = lnv_text_perf_layout_scan_steps_();
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK(tm.truncated);
        LNV_CHECK(tm.width <= 240.05f);
        LNV_CHECK_EQ_INT(lnv_text_layout_run_count(ly), 3u);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
        LNV_REQUIRE(lnv_text_layout_run(ly, 2u, &r2));
        LNV_CHECK_EQ_U64(r0.text_start, 0u);
        LNV_CHECK_EQ_U64(r2.text_end, n64);
        LNV_CHECK(steps_mid <= steps_end * 2u + 1024u);
        lnv_text_layout_destroy(ly);
        free(big);
    }

    /* 3. A long run of what has no place of its own in a bidi line (WS, BN), in front of a letter: still linear. */
    {
        static const char *const unit[2] = {" ", "\xE2\x80\x8B"};
        const uint32_t n = 20000u;
        uint32_t u;
        for (u = 0u; u < 2u; ++u) {
            size_t ul = strlen(unit[u]);
            char *big = (char *)malloc((size_t)n * ul + 8u);
            uint32_t k;
            LNV_REQUIRE(big != NULL);
            big[0] = 'a';
            for (k = 0u; k < n; ++k) memcpy(big + 1u + (size_t)k * ul, unit[u], ul);
            memcpy(big + 1u + (size_t)n * ul, "b\nc", 4u);
            ld.text = big;
            ld.text_len = (size_t)n * ul + 4u;
            ld.wrap = LNV_TEXT_WRAP_NONE;
            ld.max_width = 0.0f;
            ld.max_lines = 1u;
            ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
            lnv_text_perf_reset_counters_();
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            LNV_CHECK(lnv_text_perf_layout_scan_steps_() <= (uint64_t)n * 16u);
            lnv_text_layout_destroy(ly);
            free(big);
        }
    }

    /* 4. A tab that turns out wider beside the ellipsis than it was in its place: what has no width does not go one by one. */
    {
        const uint32_t n = 3000u;
        char *big = (char *)malloc((size_t)n * 3u + 16u);
        LnvTextMetrics tm;
        uint32_t k;
        size_t at;
        LNV_REQUIRE(big != NULL);
        memcpy(big, "aaaaaaa", 7u);
        at = 7u;
        for (k = 0u; k < n; ++k, at += 3u) memcpy(big + at, "\xE2\x80\x8B", 3u);
        memcpy(big + at, "\tb", 2u);
        ld.text = big;
        ld.text_len = at + 2u;
        ld.max_lines = 0u;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS_START;
        for (ld.max_width = 20.0f; ld.max_width < 90.0f; ld.max_width += 5.0f) {
            lnv_text_perf_reset_counters_();
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_metrics(ly, &tm);
            LNV_CHECK(tm.truncated);
            LNV_CHECK(lnv_text_perf_layout_scan_steps_() <= (uint64_t)n * 16u);
            lnv_text_layout_destroy(ly);
        }
        free(big);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

static void test_justify_rfc0045(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    size_t ttf_sz = 0u;
    uint8_t *ttf = lnv_build_synth_multiscript_ttf("JustMulti", &ttf_sz);
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly = NULL, *ly_start = NULL;

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    memset(&src, 0, sizeof(src));
    src.data = ttf;
    src.data_size = ttf_sz;
    fcd = lnv_font_collection_desc_default();
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.font.family = "JustMulti";
    st.size = 16.0f;
    st.color = lnv_color8(20u, 20u, 20u, 255u);
    ld.fonts = col;
    ld.styles = &st;
    ld.style_count = 1u;
    ld.direction = LNV_TEXT_DIRECTION_LTR;
    ld.wrap = LNV_TEXT_WRAP_WORD;
    ld.align = LNV_TEXT_ALIGN_JUSTIFY;

    /* Invalid align enum still rejected. */
    ld.text = "hello world";
    ld.text_len = 11u;
    ld.max_width = 200.0f;
    ld.align = 6u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
    ld.align = LNV_TEXT_ALIGN_JUSTIFY;

    /* 1. Soft-wrapped Latin paragraph: soft-wrapped lines fill max_width (+-0.01), last line stays START,
     *    hard-break-ended line stays START, caret/hit_test/selection/decoration match expanded positions. */
    {
        const char *txt = "alpha beta gamma delta\nhard break line\nlast short";
        LnvTextMetrics tm;
        LnvTextLine l0, l1, l2, l3;
        LnvGlyphRun r0, r0s;
        LnvTextDecorationRect dec;
        LnvRect srects[8];
        uint32_t sc;
        LnvTextStyle st_u = st;
        st_u.decoration = LNV_TEXT_UNDERLINE;
        ld.styles = &st_u;
        ld.text = txt;
        ld.text_len = strlen(txt);
        ld.max_width = 180.0f;
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_START;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_start) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;
        ld.styles = &st;

        lnv_text_layout_metrics(ly, &tm);
        LNV_REQUIRE(tm.line_count == 4u);
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_REQUIRE(lnv_text_layout_line(ly, 1u, &l1));
        LNV_REQUIRE(lnv_text_layout_line(ly, 2u, &l2));
        LNV_REQUIRE(lnv_text_layout_line(ly, 3u, &l3));

        /* Line 0 is soft-wrapped -> fills max_width; line 1 ends with \n -> START; last line -> START. */
        LNV_CHECK_NEAR(l0.x, 0.0f, 0.01f);
        LNV_CHECK_NEAR(l0.width, 180.0f, 0.01f);
        LNV_CHECK_NEAR(l1.x, 0.0f, 0.01f);
        LNV_CHECK(l1.width < 179.0f);
        LNV_CHECK_NEAR(l2.x, 0.0f, 0.01f);
        LNV_CHECK(l2.width < 179.0f);
        LNV_CHECK_NEAR(l3.x, 0.0f, 0.01f);
        LNV_CHECK(l3.width < 179.0f);

        /* Inside Latin words, inter-letter spacing is unchanged vs START; only spaces grew. */
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
        LNV_REQUIRE(lnv_text_layout_run(ly_start, 0u, &r0s));
        LNV_REQUIRE(r0.glyph_count == r0s.glyph_count && r0.glyph_count >= 10u);
        LNV_CHECK_NEAR(r0.positions[1].x - r0.positions[0].x, r0s.positions[1].x - r0s.positions[0].x, 0.01f);
        LNV_CHECK_NEAR(r0.positions[4].x - r0.positions[3].x, r0s.positions[4].x - r0s.positions[3].x, 0.01f);
        /* 'b' (index 6, after "alpha ") moved right relative to START. */
        LNV_CHECK(r0.positions[6].x > r0s.positions[6].x + 1.0f);

        /* Selection rect & underline decoration of line 0 span [0, 180]. */
        sc = lnv_text_layout_selection_rects(ly, l0.start, l0.end, srects, 8u);
        LNV_REQUIRE(sc >= 1u);
        LNV_CHECK_NEAR(srects[0].x, 0.0f, 0.01f);
        LNV_CHECK_NEAR(srects[0].w, 180.0f, 0.01f);
        LNV_REQUIRE(lnv_text_layout_decoration(ly, 0u, &dec));
        LNV_CHECK_NEAR(dec.rect.x, 0.0f, 0.01f);
        LNV_CHECK_NEAR(dec.rect.w, 180.0f, 0.01f);

        /* Caret & hit_test at right-shifted word ("beta", offset 6) match its stretched x. */
        {
            LnvTextCaret c_beta, c_end;
            LnvTextPosition hp;
            LnvTextPosition p_beta = {6u, LNV_TEXT_AFFINITY_DOWNSTREAM};
            LnvTextPosition p_end = {l0.end, LNV_TEXT_AFFINITY_UPSTREAM};
            lnv_text_layout_caret(ly, p_beta, &c_beta);
            LNV_CHECK_NEAR(c_beta.primary.x, r0.positions[6].x, 0.02f);
            lnv_text_layout_caret(ly, p_end, &c_end);
            LNV_CHECK_NEAR(c_end.primary.x, 180.0f, 0.02f);
            LNV_REQUIRE(lnv_text_layout_hit_test(ly, lnv_vec2(r0.positions[6].x + 2.0f, l0.baseline), &hp));
            LNV_CHECK_EQ_U64(hp.offset, 6u);
        }

        lnv_text_layout_destroy(ly_start);
        lnv_text_layout_destroy(ly);
    }

    /* 2. Consecutive spaces, NBSP (U+00A0), and Ethiopic wordspace (U+1361) all stretch equally. */
    {
        const char *txt = "aa  bb  cc dd ee ff gg";
        LnvTextLine l0;
        LnvGlyphRun r0;
        ld.text = txt;
        ld.text_len = strlen(txt);
        ld.max_width = 140.0f;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_CHECK_NEAR(l0.width, 140.0f, 0.01f);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
        /* Two consecutive spaces at indices 2 and 3 both got the same expanded advance. */
        LNV_CHECK_NEAR(r0.positions[3].x - r0.positions[2].x, r0.positions[4].x - r0.positions[3].x, 0.01f);
        lnv_text_layout_destroy(ly);

        /* NBSP and U+1361 inside a soft-wrapped line. */
        {
            const char *txt_sp = "aa\xC2\xA0" "bb\xE1\x8D\xA1" "cc ddddddddd";
            ld.text = txt_sp;
            ld.text_len = strlen(txt_sp);
            ld.max_width = 120.0f;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
            LNV_CHECK_NEAR(l0.width, 120.0f, 0.01f);
            lnv_text_layout_destroy(ly);
        }
    }

    /* 3. Ellipsized line, WRAP_NONE, max_width==0, and single over-wide word all stay START. */
    {
        const char *txt = "alpha beta gamma delta epsilon";
        LnvTextLine l0;
        ld.text = txt;
        ld.text_len = strlen(txt);
        ld.max_width = 140.0f;
        ld.max_lines = 1u;
        ld.overflow = LNV_TEXT_OVERFLOW_ELLIPSIS;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_CHECK(l0.width < 139.0f);
        lnv_text_layout_destroy(ly);

        ld.max_lines = 0u;
        ld.overflow = LNV_TEXT_OVERFLOW_CLIP;
        ld.wrap = LNV_TEXT_WRAP_NONE;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_CHECK_NEAR(l0.x, 0.0f, 0.01f);
        lnv_text_layout_destroy(ly);

        ld.wrap = LNV_TEXT_WRAP_WORD;
        ld.max_width = 0.0f;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_CHECK_NEAR(l0.x, 0.0f, 0.01f);
        lnv_text_layout_destroy(ly);

        /* Single over-wide Latin word (no spaces, no CJK) breaks mid-word -> 0 opportunities -> START. */
        ld.text = "Supercalifragilisticexpialidocious";
        ld.text_len = strlen(ld.text);
        ld.max_width = 90.0f;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_CHECK(l0.width < 89.5f);
        lnv_text_layout_destroy(ly);
    }

    /* 4. Tab on a soft-wrapped line: only text AFTER the last tab justifies; runs before tab stay fixed. */
    {
        const char *txt = "a b\tc d e f g h i j";
        LnvTextLine l0;
        LnvGlyphRun r0, r0s;
        ld.text = txt;
        ld.text_len = strlen(txt);
        ld.max_width = 160.0f;
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_START;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_start) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;

        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_CHECK_NEAR(l0.width, 160.0f, 0.01f);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
        LNV_REQUIRE(lnv_text_layout_run(ly_start, 0u, &r0s));
        /* "a b" before '\t' did not stretch at all. */
        LNV_REQUIRE(r0.glyph_count == r0s.glyph_count && r0.glyph_count == 3u);
        LNV_CHECK_NEAR(r0.positions[2].x, r0s.positions[2].x, 0.01f);
        lnv_text_layout_destroy(ly_start);
        lnv_text_layout_destroy(ly);
    }

    /* 5. CJK + Latin mixed: CJK-CJK and CJK-Latin expand; space sides do not double-count; Latin-Latin stays fixed. */
    {
        /* "文本ab cd 矢量文本矢量文本" */
        const char *txt = "\xE6\x96\x87\xE6\x9C\xAC" "ab cd " "\xE7\x9F\xA2\xE9\x87\x8F\xE6\x96\x87\xE6\x9C\xAC\xE7\x9F\xA2\xE9\x87\x8F";
        LnvTextLine l0;
        LnvGlyphRun r0, r0s;
        float g_cjk_cjk, g_cjk_lat, g_lat_lat, g_sp, g_lat_sp_base, g_cjk_cjk_base, g_cjk_lat_base, g_sp_base;
        ld.text = txt;
        ld.text_len = strlen(txt);
        ld.max_width = 115.0f;
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_START;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_start) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;

        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_CHECK_NEAR(l0.width, 115.0f, 0.01f);

        /* Run 0 is "文本" (2 CJK), Run 1 is "ab cd " (Latin + spaces), Run 2 is CJK.
         * Check caret deltas directly across runs so run splits don't matter. */
        {
            LnvTextCaret c_wen, c_ben, c_a, c_b, c_sp, c_c;
            LnvTextCaret s_wen, s_ben, s_a, s_b, s_sp, s_c;
            LnvTextPosition p;
            p.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            p.offset = 0u;  lnv_text_layout_caret(ly, p, &c_wen); lnv_text_layout_caret(ly_start, p, &s_wen);
            p.offset = 3u;  lnv_text_layout_caret(ly, p, &c_ben); lnv_text_layout_caret(ly_start, p, &s_ben);
            p.offset = 6u;  lnv_text_layout_caret(ly, p, &c_a);   lnv_text_layout_caret(ly_start, p, &s_a);
            p.offset = 7u;  lnv_text_layout_caret(ly, p, &c_b);   lnv_text_layout_caret(ly_start, p, &s_b);
            p.offset = 8u;  lnv_text_layout_caret(ly, p, &c_sp);  lnv_text_layout_caret(ly_start, p, &s_sp);
            p.offset = 9u;  lnv_text_layout_caret(ly, p, &c_c);   lnv_text_layout_caret(ly_start, p, &s_c);

            g_cjk_cjk = (c_ben.primary.x - c_wen.primary.x) - (s_ben.primary.x - s_wen.primary.x);
            g_cjk_lat = (c_a.primary.x - c_ben.primary.x) - (s_a.primary.x - s_ben.primary.x);
            g_lat_lat = (c_b.primary.x - c_a.primary.x) - (s_b.primary.x - s_a.primary.x);
            g_sp = (c_c.primary.x - c_sp.primary.x) - (s_c.primary.x - s_sp.primary.x);
            g_lat_sp_base = (c_sp.primary.x - c_b.primary.x) - (s_sp.primary.x - s_b.primary.x);
            g_cjk_cjk_base = g_cjk_cjk;
            g_cjk_lat_base = g_cjk_lat;
            g_sp_base = g_sp;

            LNV_CHECK(g_cjk_cjk_base > 0.5f);
            LNV_CHECK_NEAR(g_cjk_lat_base, g_cjk_cjk_base, 0.02f);
            LNV_CHECK_NEAR(g_sp_base, g_cjk_cjk_base, 0.02f);
            LNV_CHECK_NEAR(g_lat_lat, 0.0f, 0.01f);
            LNV_CHECK_NEAR(g_lat_sp_base, 0.0f, 0.01f);
        }
        (void)r0;
        (void)r0s;
        lnv_text_layout_destroy(ly_start);
        lnv_text_layout_destroy(ly);
    }

    /* 6. Arabic RTL paragraph: cursive joins inside Arabic words never stretch; only spaces stretch;
     *    soft-wrapped line fills [0, max_width]; last RTL line aligns to START (right). */
    {
        /* Three Arabic words + fourth on line 2 (using codepoints 0x0627..0x064A in synth font). */
        const char *ar =
            "\xD8\xA7\xD8\xA8\xD8\xAA\xD8\xAB "
            "\xD8\xAC\xD8\xAD\xD8\xAE\xD8\xAF "
            "\xD8\xB0\xD8\xB1\xD8\xB2\xD8\xB3 "
            "\xD8\xB4\xD8\xB5\xD8\xB6\xD8\xB7";
        LnvTextLine l0, l1;
        LnvGlyphRun r0, r0s;
        ld.text = ar;
        ld.text_len = strlen(ar);
        ld.direction = LNV_TEXT_DIRECTION_RTL;
        ld.max_width = 130.0f;
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_START;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_start) == LNV_OK);
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;

        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &l0));
        LNV_REQUIRE(lnv_text_layout_line(ly, 1u, &l1));
        LNV_CHECK_NEAR(l0.x, 0.0f, 0.01f);
        LNV_CHECK_NEAR(l0.width, 130.0f, 0.01f);
        /* Last RTL line stays aligned to START (right): x + width == max_width, x > 0. */
        LNV_CHECK(l1.x > 1.0f);
        LNV_CHECK_NEAR(l1.x + l1.width, 130.0f, 0.01f);

        /* Inside each 4-letter Arabic word on line 0, letter spacing is identical to START (unbroken cursive). */
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &r0));
        LNV_REQUIRE(lnv_text_layout_run(ly_start, 0u, &r0s));
        LNV_REQUIRE(r0.glyph_count == r0s.glyph_count && r0.glyph_count >= 9u);
        LNV_CHECK_NEAR(r0.positions[1].x - r0.positions[0].x, r0s.positions[1].x - r0s.positions[0].x, 0.01f);
        LNV_CHECK_NEAR(r0.positions[2].x - r0.positions[1].x, r0s.positions[2].x - r0s.positions[1].x, 0.01f);
        LNV_CHECK_NEAR(r0.positions[3].x - r0.positions[2].x, r0s.positions[3].x - r0s.positions[2].x, 0.01f);
        /* The word space between the two Arabic words (glyph 4 -> glyph 5) expanded. */
        LNV_CHECK((r0.positions[5].x - r0.positions[4].x) > (r0s.positions[5].x - r0s.positions[4].x) + 1.0f);

        lnv_text_layout_destroy(ly_start);
        lnv_text_layout_destroy(ly);
    }

    /* What takes no room (U+200B: a line may end here) is not a second place between the same two characters. */
    {
        static const char k_plain[] = "\xE4\xB8\x80\xE4\xB8\x81\xE4\xB8\x83\xE4\xB8\x82\xE4\xB8\x83\xE4\xB8\x81\xE4\xB8\x80\xE4\xB8\x82";
        char marked[sizeof(k_plain) + 6u];
        LnvTextLine lp, lm;
        uint32_t k;
        memcpy(marked, k_plain, 6u);
        memcpy(marked + 6u, "\xE2\x80\x8B\xE2\x80\x8B", 6u);
        memcpy(marked + 12u, k_plain + 6u, sizeof(k_plain) - 6u);
        ld.direction = LNV_TEXT_DIRECTION_LTR;
        ld.align = LNV_TEXT_ALIGN_JUSTIFY;
        ld.max_width = 60.0f;
        ld.text = k_plain;
        ld.text_len = sizeof(k_plain) - 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_start) == LNV_OK);
        ld.text = marked;
        ld.text_len = sizeof(k_plain) + 5u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_line(ly_start, 0u, &lp));
        LNV_REQUIRE(lnv_text_layout_line(ly, 0u, &lm));
        LNV_REQUIRE(lp.end >= 9u && lm.end == lp.end + 6u);
        LNV_CHECK_NEAR(lp.width, 60.0f, 0.01f);
        LNV_CHECK_NEAR(lm.width, 60.0f, 0.01f);
        for (k = 0u; k < lp.end; k += 3u) {
            LnvTextPosition pos;
            LnvTextCaret cp, cm;
            pos.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
            pos.offset = k;
            lnv_text_layout_caret(ly_start, pos, &cp);
            pos.offset = k < 6u ? k : k + 6u;
            lnv_text_layout_caret(ly, pos, &cm);
            LNV_CHECK_NEAR(cm.primary.x, cp.primary.x, 0.02f);
        }
        lnv_text_layout_destroy(ly_start);
        lnv_text_layout_destroy(ly);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

/* KI-1328: each shaping cache entry must pack its header, glyphs, and text bytes into one heap
 * allocation so a full 4 MiB cache does not hold ~36,000 live blocks that swing by thousands on
 * normal LRU turnover. */
static void test_shape_cache_single_alloc_per_entry(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvTextEngineDesc ed = lnv_text_engine_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    TestFontSpec spec;
    size_t ttf_sz = 0u;
    uint8_t *ttf;
    LnvTextStyle style;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvAllocStats st0, st1, st2, st3, st_end;
    LnvTextLayout *ly = NULL;
    LnvTextMetrics tm;
    float widths[100];
    uint32_t i;
    char buf[64];

    memset(&spec, 0, sizeof(spec));
    spec.family = "PackMono";
    spec.weight = 400u;
    spec.cp_start = 0x20u;
    spec.cp_end = 0x7Eu;
    ttf = build_test_ttf(&spec, &ttf_sz);
    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    cd.flags &= ~(uint32_t)LNV_CONTEXT_TRACK_ALLOCATIONS;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    ed.shaping_cache_bytes = 64u * 1024u;
    LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);
    LNV_REQUIRE(load_single_face_from_ttf(eng, ttf, ttf_sz, &col) != NULL);

    memset(&style, 0, sizeof(style));
    style.font.family = "PackMono";
    style.size = 16.0f;
    style.color = lnv_color8(20u, 20u, 20u, 255u);
    ld.fonts = col;
    ld.styles = &style;
    ld.style_count = 1u;
    ld.direction = LNV_TEXT_DIRECTION_LTR;
    ld.wrap = LNV_TEXT_WRAP_WORD;
    ld.align = LNV_TEXT_ALIGN_START;
    ld.max_width = 800.0f;

    /* Warm up scratch buffers, fallback cache, and one cached entry. */
    ld.text = "warmup-0";
    ld.text_len = strlen(ld.text);
    LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
    lnv_text_layout_destroy(ly);
    ly = NULL;

    lnv_tracking_allocator_stats(&tracker, &st0);

    /* Insert 100 distinct entries: must add exactly 100 live heap blocks (1 per entry, not 3). */
    for (i = 0u; i < 100u; ++i) {
        (void)snprintf(buf, sizeof(buf), "entry-%03u-text", (unsigned)i);
        ld.text = buf;
        ld.text_len = strlen(buf);
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK_EQ_U64(tm.line_count, 1u);
        LNV_CHECK(tm.width > 0.0f);
        widths[i] = tm.width;
        lnv_text_layout_destroy(ly);
        ly = NULL;
    }
    lnv_tracking_allocator_stats(&tracker, &st1);
    LNV_CHECK_EQ_U64(st1.live_count - st0.live_count, 100u);

    /* Re-shaping the exact same 100 strings hits cache: 0 new blocks, identical glyphs and widths. */
    for (i = 0u; i < 100u; ++i) {
        LnvGlyphRun run;
        (void)snprintf(buf, sizeof(buf), "entry-%03u-text", (unsigned)i);
        ld.text = buf;
        ld.text_len = strlen(buf);
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &tm);
        LNV_CHECK_EQ_U64(tm.line_count, 1u);
        LNV_CHECK(tm.width == widths[i]);
        LNV_REQUIRE(lnv_text_layout_run_count(ly) == 1u);
        LNV_REQUIRE(lnv_text_layout_run(ly, 0u, &run));
        LNV_CHECK_EQ_U64(run.glyph_count, (uint64_t)ld.text_len);
        lnv_text_layout_destroy(ly);
        ly = NULL;
    }
    lnv_tracking_allocator_stats(&tracker, &st2);
    LNV_CHECK_EQ_U64(st2.live_count, st1.live_count);

    /* Overflow the 64 KiB shaping cache budget to exercise LRU eviction and freeing. */
    for (i = 0u; i < 400u; ++i) {
        (void)snprintf(buf, sizeof(buf), "evict-item-%04u-padding-0123456789abcdef", (unsigned)i);
        ld.text = buf;
        ld.text_len = strlen(buf);
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_destroy(ly);
        ly = NULL;
    }
    lnv_tracking_allocator_stats(&tracker, &st3);
    LNV_CHECK(st3.live_bytes - st0.live_bytes <= 64u * 1024u);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st_end);
    LNV_CHECK_EQ_U64(st_end.live_count, 0u);
    LNV_CHECK_EQ_U64(st_end.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tracker);
    free(ttf);
}

LNV_TEST_SUITE(text_core) = {
    {"text.engine_validate", test_engine_validate},
    {"text.app_fonts_matching_metrics", test_app_fonts_matching_metrics},
    {"text.concurrent_matching_and_refcount", test_concurrent_matching_and_refcount},
    {"text.system_fonts", test_system_fonts},
    {"text.boundaries_uax29", test_boundaries_uax29},
    {"text.layout_validate", test_layout_validate},
    {"text.layout_line_height_align_tabs_decorations", test_layout_line_height_align_tabs_decorations},
    {"text.decorations_rfc0045", test_decorations_rfc0045},
    {"text.layout_wrap_ellipsis_notdef", test_layout_wrap_ellipsis_notdef},
    {"text.ellipsis_placement_and_oracle", test_ellipsis_placement_and_oracle},
    {"text.ellipsis_caret_and_64k", test_ellipsis_caret_and_64k},
    {"text.justify_rfc0045", test_justify_rfc0045},
    {"text.letter_spacing_and_ligatures", test_letter_spacing_and_ligatures},
    {"text.colours_do_not_cut", test_colours_do_not_cut},
    {"text.colours_move_nothing", test_colours_move_nothing},
    {"text.layout_bidi_and_linebreak_modes", test_layout_bidi_and_linebreak_modes},
    {"text.layout_concurrent_tsan", test_layout_concurrent_tsan},
    {"text.caret_hit_test_selection_move", test_caret_hit_test_selection_move},
    {"text.raster_and_outlines", test_raster_and_outlines},
    {"text.layout_style_boundary_context", test_layout_style_boundary_context},
    {"text.engine_context_and_face_ids", test_engine_context_and_face_ids},
    {"text.color_face_ownership_and_has_color", test_color_face_ownership_and_has_color},
    {"text.color_colrv1_and_reference", test_color_colrv1_and_reference},
    {"text.color_colrv1_var_and_colrv0", test_color_colrv1_var_and_colrv0},
    {"text.color_cbdt_and_sbix", test_color_cbdt_and_sbix},
#if defined(LNV_HAS_IMAGE)
    {"text.color_sbix_other_formats", test_color_sbix_other_formats},
#endif
    {"text.color_bombs_and_limits", test_color_bombs_and_limits},
    {"text.color_colrv1_pixel_budget", test_color_colrv1_pixel_budget},
    {"text.emoji_presentation_uts51", test_emoji_presentation_uts51},
    {"text.rfc0021_glyph_raster_desc_versioning", test_rfc0021_glyph_raster_desc_versioning},
    {"text.fallback_cache_entries_bounds", test_fallback_cache_entries_bounds},
    {"text.engine_create_oom_sweep", test_engine_create_oom_sweep},
    {"text.fallback_cache_purge_reuses_slots", test_fallback_cache_purge_reuses_slots},
    {"text.layout_create_oom_sweep", test_layout_create_oom_sweep},
    {"text.layout_font_query_float_ranges", test_layout_font_query_float_ranges},
    {"text.color_colrv1_unbounded_bbox", test_color_colrv1_unbounded_bbox},
    {"text.color_colrv1_em_canvas_cap", test_color_colrv1_em_canvas_cap},
    {"text.glyph_outline_sub_pixel_size", test_glyph_outline_sub_pixel_size},
    {"text.collection_create_wrong_thread", test_collection_create_wrong_thread},
    {"text.layout_linear_complexity", test_layout_linear_complexity},
    {"text.caret_linear_boundaries_and_alloc", test_caret_linear_boundaries_and_alloc},
    {"text.color_colrv1_affine_invert_nonfinite", test_color_colrv1_affine_invert_nonfinite},
#if defined(_WIN32)
    {"text.win_seguiemj_51_glyphs", test_win_seguiemj_51_glyphs},
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    {"text.plat_linux_io_outside_lock", test_plat_linux_io_outside_lock},
#endif
    {"text.android_fonts_xml_and_matching", test_android_fonts_xml_and_matching},
    {"text.android_utf16_sa_breaks", test_android_utf16_sa_breaks},
    {"text.shape_cache_single_alloc_per_entry", test_shape_cache_single_alloc_per_entry},
};
LNV_TEST_SUITE_COUNT(text_core);
