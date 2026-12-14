/*
 * Lunivect Text tests - engine, font collections, CSS matching, metrics, fallback cache,
 * platform font discovery (DirectWrite / fontconfig), concurrency and UAX #29 boundaries.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/text.h"
#include "text_internal.h"
#include "test_color_fonts.h"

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
    styles[1].color = lnv_color8(255u, 80u, 80u, 255u); /* color-only change */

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

#if defined(_WIN32)
    /* Also verify on a real OpenType GSUB system Arabic font (Windows Segoe UI; "محمد" split mid-word
     * with a color change). Skipped on macOS (KI-072): macOS's default Arabic fallback (Geeza Pro)
     * uses Apple AAT morx tables whose cross-slice contextual substitutions differ from OpenType GSUB
     * context; the synthetic GSUB test above already validates KI-041 across all platforms. */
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
#endif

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

/* ---- T5-QA-01 Batch B1 (09-text.md) regression tests ----------------------------------------- */

typedef struct Qa01AllocRec_ {
    void *ptr;
    size_t size;
} Qa01AllocRec_;

typedef struct Qa01StrictAlloc_ {
    Qa01AllocRec_ recs[4096];
    uint32_t rec_count;
    uint32_t total_allocs;
    uint32_t fail_at;         /* 0 = never fail; >0 = fail on Nth alloc */
    size_t max_single_bytes;  /* 0 = unlimited */
    uint32_t size_mismatches;
    uint32_t unknown_frees;
    uint32_t live_count;
} Qa01StrictAlloc_;

static void *qa01_alloc_fn_(void *user, size_t size, size_t align)
{
    Qa01StrictAlloc_ *s = (Qa01StrictAlloc_ *)user;
    void *p;
    (void)align;
    s->total_allocs++;
    if (s->fail_at > 0u && s->total_allocs == s->fail_at) return NULL;
    if (s->max_single_bytes > 0u && size > s->max_single_bytes) return NULL;
    p = malloc(size > 0u ? size : 1u);
    if (p != NULL) {
        if (s->rec_count < 4096u) {
            s->recs[s->rec_count].ptr = p;
            s->recs[s->rec_count].size = size;
            s->rec_count++;
        }
        s->live_count++;
    }
    return p;
}

static void *qa01_realloc_fn_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    Qa01StrictAlloc_ *s = (Qa01StrictAlloc_ *)user;
    void *p;
    uint32_t i;
    (void)align;
    if (ptr == NULL) return qa01_alloc_fn_(user, new_size, align);
    s->total_allocs++;
    if (s->fail_at > 0u && s->total_allocs == s->fail_at) return NULL;
    if (s->max_single_bytes > 0u && new_size > s->max_single_bytes) return NULL;
    for (i = 0u; i < s->rec_count; ++i) {
        if (s->recs[i].ptr == ptr) {
            if (s->recs[i].size != old_size) s->size_mismatches++;
            p = realloc(ptr, new_size > 0u ? new_size : 1u);
            if (p != NULL) {
                s->recs[i].ptr = p;
                s->recs[i].size = new_size;
            }
            return p;
        }
    }
    s->unknown_frees++;
    return NULL;
}

static void qa01_free_fn_(void *user, void *ptr, size_t size, size_t align)
{
    Qa01StrictAlloc_ *s = (Qa01StrictAlloc_ *)user;
    uint32_t i;
    (void)align;
    if (ptr == NULL) return;
    for (i = 0u; i < s->rec_count; ++i) {
        if (s->recs[i].ptr == ptr) {
            if (s->recs[i].size != size) s->size_mismatches++;
            s->recs[i] = s->recs[--s->rec_count];
            s->live_count--;
            free(ptr);
            return;
        }
    }
    s->unknown_frees++;
    free(ptr);
}

static LnvAllocator qa01_make_allocator_(Qa01StrictAlloc_ *state)
{
    LnvAllocator a = lnv_allocator_init();
    a.alloc = qa01_alloc_fn_;
    a.realloc = qa01_realloc_fn_;
    a.free = qa01_free_fn_;
    a.user = state;
    return a;
}

static void test_qa01_fallback_cache_oom_and_clamp(void)
{
    /* 09-text #2: OOM in engine_init_fallback_cache must free with matching size (never size==0) */
    {
        uint32_t k;
        for (k = 1u; k <= 16u; ++k) {
            Qa01StrictAlloc_ st;
            LnvAllocator a;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *ctx = NULL;
            LnvTextEngine *eng = NULL;
            memset(&st, 0, sizeof(st));
            a = qa01_make_allocator_(&st);
            cd.allocator = &a;
            if (lnv_context_create(&cd, &ctx) != LNV_OK) continue;
            st.total_allocs = 0u;
            st.fail_at = k;
            if (lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK) {
                st.fail_at = 0u;
                lnv_text_engine_destroy(eng);
            }
            st.fail_at = 0u;
            lnv_context_destroy(ctx);
            LNV_CHECK_EQ_U64(st.size_mismatches, 0u);
            LNV_CHECK_EQ_U64(st.unknown_frees, 0u);
            LNV_CHECK_EQ_U64(st.live_count, 0u);
        }
    }

    /* 09-text #1: fallback_cache_entries >= (1u<<31) or (1u<<24) must clamp and keep bcap >= 2*ncap */
    {
        Qa01StrictAlloc_ st;
        LnvAllocator a;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvTextEngineDesc ed;
        LnvTextEngine *eng = NULL;
        LnvFontCollectionDesc fcd;
        LnvFontCollection *col = NULL;
        LnvTextStyle ts;
        uint32_t cp;

        memset(&st, 0, sizeof(st));
        st.max_single_bytes = 64u << 20;
        a = qa01_make_allocator_(&st);
        cd.allocator = &a;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        memset(&ed, 0, sizeof(ed));
        ed.size = (uint32_t)sizeof(ed);
        ed.fallback_cache_entries = 0x80000000u;
        LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);
        LNV_CHECK(eng->fb_node_cap >= 16u);
        LNV_CHECK(eng->fb_bucket_cap >= eng->fb_node_cap * 2u);

        memset(&fcd, 0, sizeof(fcd));
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);
        memset(&ts, 0, sizeof(ts));
        ts.size = 16.0f;
        ts.color = lnv_color8(255u, 255u, 255u, 255u);
        /* Insert >16 distinct fallback misses; wrapped bcap=16 would deadlock on #17. */
        for (cp = 0u; cp < 24u; ++cp) {
            char utf8[4];
            LnvTextLayoutDesc ld;
            LnvTextLayout *ly = NULL;
            uint32_t code = 0xE000u + cp;
            utf8[0] = (char)(0xE0u | ((code >> 12) & 0x0Fu));
            utf8[1] = (char)(0x80u | ((code >> 6) & 0x3Fu));
            utf8[2] = (char)(0x80u | (code & 0x3Fu));
            utf8[3] = '\0';
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = col;
            ld.text = utf8;
            ld.text_len = 3u;
            ld.styles = &ts;
            ld.style_count = 1u;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_destroy(ly);
        }
        lnv_font_collection_release(col);
        lnv_text_engine_destroy(eng);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(st.size_mismatches, 0u);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }

    /* 09-text #4: purging a destroyed collection must compact fb_node_used and reset LRU links */
    {
        LnvContext *ctx = NULL;
        LnvTextEngineDesc ed;
        LnvTextEngine *eng = NULL;
        LnvFontCollectionDesc fcd;
        LnvFontCollection *col1 = NULL, *col2 = NULL;
        LnvTextStyle ts;
        uint32_t cp, walk, count;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        memset(&ed, 0, sizeof(ed));
        ed.size = (uint32_t)sizeof(ed);
        ed.fallback_cache_entries = 16u;
        LNV_REQUIRE(lnv_text_engine_create(ctx, &ed, &eng) == LNV_OK);
        memset(&fcd, 0, sizeof(fcd));
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col1) == LNV_OK);
        memset(&ts, 0, sizeof(ts));
        ts.size = 16.0f;
        ts.color = lnv_color8(255u, 255u, 255u, 255u);

        /* Fill all 16 slots with col1. */
        for (cp = 0u; cp < 16u; ++cp) {
            char utf8[4];
            LnvTextLayoutDesc ld;
            LnvTextLayout *ly = NULL;
            uint32_t code = 0xE100u + cp;
            utf8[0] = (char)(0xE0u | ((code >> 12) & 0x0Fu));
            utf8[1] = (char)(0x80u | ((code >> 6) & 0x3Fu));
            utf8[2] = (char)(0x80u | (code & 0x3Fu));
            utf8[3] = '\0';
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = col1;
            ld.text = utf8;
            ld.text_len = 3u;
            ld.styles = &ts;
            ld.style_count = 1u;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_destroy(ly);
        }
        LNV_CHECK_EQ_U64(eng->fb_node_used, 16u);
        lnv_font_collection_release(col1);
        /* After purging col1, all 16 slots must be reclaimed (not stuck at fb_node_used == 16). */
        LNV_CHECK_EQ_U64(eng->fb_node_used, 0u);
        LNV_CHECK_EQ_U64(eng->fb_lru_head, UINT32_MAX);
        LNV_CHECK_EQ_U64(eng->fb_lru_tail, UINT32_MAX);

        /* New collection col2 must be able to fill all 16 slots cleanly. */
        LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col2) == LNV_OK);
        for (cp = 0u; cp < 16u; ++cp) {
            char utf8[4];
            LnvTextLayoutDesc ld;
            LnvTextLayout *ly = NULL;
            uint32_t code = 0xE200u + cp;
            utf8[0] = (char)(0xE0u | ((code >> 12) & 0x0Fu));
            utf8[1] = (char)(0x80u | ((code >> 6) & 0x3Fu));
            utf8[2] = (char)(0x80u | (code & 0x3Fu));
            utf8[3] = '\0';
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = col2;
            ld.text = utf8;
            ld.text_len = 3u;
            ld.styles = &ts;
            ld.style_count = 1u;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_destroy(ly);
        }
        LNV_CHECK_EQ_U64(eng->fb_node_used, 16u);
        count = 0u;
        for (walk = eng->fb_lru_head; walk != UINT32_MAX && count <= 20u; walk = eng->fb_nodes[walk].next) {
            count++;
        }
        LNV_CHECK_EQ_U64(count, 16u);

        lnv_font_collection_release(col2);
        lnv_text_engine_destroy(eng);
        lnv_context_destroy(ctx);
    }
}

static void test_qa01_colrv1_bbox_overflow(void)
{
    /* 09-text #3: 4 nested PaintTransform(1000,1000) without ClipBox must return LIMIT_EXCEEDED without UB */
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face = NULL;
    size_t sz = 0u;
    uint8_t *ttf = lnv_build_synth_colrv1_overflow_ttf("OverflowV1", &sz);
    LnvGlyphRasterDesc rd;
    LnvGlyphBitmap bm;

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, sz, &col);
    LNV_REQUIRE(face != NULL);

    rd = lnv_glyph_raster_desc_default();
    rd.size_px = 32.0f;
    rd.mode = LNV_GLYPH_RASTER_COLOR;
    memset(&bm, 0, sizeof(bm));
    LNV_CHECK_EQ_INT(lnv_text_rasterize_glyph(eng, face, 1u, &rd, &bm), LNV_ERR_LIMIT_EXCEEDED);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

static void test_qa01_layout_oom_and_float_validation(void)
{
    size_t ttf_sz = 0u;
    uint8_t *ttf = build_square_contour_ttf(&ttf_sz);
    LNV_REQUIRE(ttf != NULL);

    /* 09-text #5: OOM during final glyph/position/cluster/advance allocations must not leak */
    {
        Qa01StrictAlloc_ st;
        LnvAllocator a;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvTextEngine *eng = NULL;
        LnvFontCollection *col = NULL;
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        LnvTextStyle ts;
        uint32_t k, base_live;

        memset(&st, 0, sizeof(st));
        a = qa01_make_allocator_(&st);
        cd.allocator = &a;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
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

        memset(&ts, 0, sizeof(ts));
        ts.font.family = "SquareFont";
        ts.size = 16.0f;
        ts.color = lnv_color8(255u, 255u, 255u, 255u);
        /* Warm up engine caches before sweeping OOM on layout creation. */
        {
            LnvTextLayoutDesc ld;
            LnvTextLayout *ly = NULL;
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = col;
            ld.text = "ABCD";
            ld.text_len = 4u;
            ld.styles = &ts;
            ld.style_count = 1u;
            LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
            lnv_text_layout_destroy(ly);
        }
        base_live = st.live_count;

        for (k = 1u; k <= 40u; ++k) {
            LnvTextLayoutDesc ld;
            LnvTextLayout *ly = NULL;
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = col;
            ld.text = "ABCD";
            ld.text_len = 4u;
            ld.styles = &ts;
            ld.style_count = 1u;
            st.total_allocs = 0u;
            st.fail_at = k;
            if (lnv_text_layout_create(eng, &ld, &ly) == LNV_OK) {
                st.fail_at = 0u;
                lnv_text_layout_destroy(ly);
            }
            st.fail_at = 0u;
            LNV_CHECK_EQ_U64(st.live_count, base_live);
            LNV_CHECK_EQ_U64(st.size_mismatches, 0u);
        }

        lnv_font_collection_release(col);
        lnv_text_engine_destroy(eng);
        lnv_context_destroy(ctx);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }

    /* 09-text #6: NaN/Inf variation value must be rejected; huge font.stretch must not UB */
    {
        LnvContext *ctx = NULL;
        LnvTextEngine *eng = NULL;
        LnvFontCollection *col = NULL;
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        LnvTextStyle ts;
        LnvTextLayoutDesc ld;
        LnvTextLayout *ly = NULL;
        LnvFontVariation bad_var;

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

        memset(&ts, 0, sizeof(ts));
        ts.font.family = "SquareFont";
        ts.size = 16.0f;
        ts.color = lnv_color8(255u, 255u, 255u, 255u);
        bad_var.tag = LNV_FONT_TAG('w', 'g', 'h', 't');
        bad_var.value = (float)NAN;
        ts.font.variations = &bad_var;
        ts.font.variation_count = 1u;
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = "A";
        ld.text_len = 1u;
        ld.styles = &ts;
        ld.style_count = 1u;
        LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(ly == NULL);
        if (ly != NULL) { lnv_text_layout_destroy(ly); ly = NULL; }

        bad_var.value = (float)INFINITY;
        LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(ly == NULL);
        if (ly != NULL) { lnv_text_layout_destroy(ly); ly = NULL; }

        /* Huge finite stretch must clamp cleanly in css_stretch_dist without float-cast-overflow UB. */
        ts.font.variations = NULL;
        ts.font.variation_count = 0u;
        ts.font.stretch = 1e10f;
        LNV_CHECK_OK(lnv_text_layout_create(eng, &ld, &ly));
        LNV_REQUIRE(ly != NULL);
        lnv_text_layout_destroy(ly);

        lnv_font_collection_release(col);
        lnv_text_engine_destroy(eng);
        lnv_context_destroy(ctx);
    }

    free(ttf);
}

static void test_qa01_layout_and_caret_linear_scaling(void)
{
    size_t ttf_sz = 0u;
    uint8_t *ttf = build_square_contour_ttf(&ttf_sz);
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvTextStyle ts;

    LNV_REQUIRE(ttf != NULL);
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

    memset(&ts, 0, sizeof(ts));
    ts.font.family = "SquareFont";
    ts.size = 16.0f;
    ts.color = lnv_color8(255u, 255u, 255u, 255u);

    /* 09-text #7: alternating LTR/RTL runs (12000 repeats = 24000 runs) must lay out linearly */
    {
        const size_t reps = 12000u;
        char *buf = (char *)malloc(reps * 3u + 1u);
        size_t i;
        LnvTextLayoutDesc ld;
        LnvTextLayout *ly = NULL;
        LnvTextMetrics metrics;
        LNV_REQUIRE(buf != NULL);
        for (i = 0u; i < reps; ++i) {
            buf[i * 3u + 0u] = 'A';
            buf[i * 3u + 1u] = (char)0xD7u;
            buf[i * 3u + 2u] = (char)0x90u;
        }
        buf[reps * 3u] = '\0';
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = buf;
        ld.text_len = reps * 3u;
        ld.styles = &ts;
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        lnv_text_layout_metrics(ly, &metrics);
        LNV_CHECK_EQ_U64(metrics.line_count, 1u);
        LNV_CHECK_EQ_U64(metrics.missing_glyphs, reps);
        lnv_text_layout_destroy(ly);
        free(buf);
    }

    /* 09-text #8: 32 KiB single-line hit_test & MOVE_WORD_RIGHT/LEFT must precompute boundaries once */
    {
        const size_t words = 6400u;
        const size_t len = words * 5u;
        char *buf = (char *)malloc(len + 1u);
        size_t i;
        LnvTextLayoutDesc ld;
        LnvTextLayout *ly = NULL;
        LnvTextPosition hit_pos, p0, p1, p2;
        LNV_REQUIRE(buf != NULL);
        for (i = 0u; i < words; ++i) memcpy(buf + i * 5u, "ABCD ", 5u);
        buf[len] = '\0';
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = buf;
        ld.text_len = len;
        ld.styles = &ts;
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
        (void)lnv_text_layout_hit_test(ly, lnv_vec2(100.0f, 5.0f), &hit_pos);
        LNV_CHECK(hit_pos.offset < len);
        p0.offset = 0u;
        p0.affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
        p1 = lnv_text_layout_move(ly, p0, LNV_TEXT_MOVE_WORD_RIGHT);
        LNV_CHECK_EQ_U64(p1.offset, lnv_text_next_word(buf, len, 0u, NULL));
        p2 = lnv_text_layout_move(ly, p1, LNV_TEXT_MOVE_WORD_LEFT);
        LNV_CHECK_EQ_U64(p2.offset, 0u);
        lnv_text_layout_destroy(ly);
        free(buf);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(ttf);
}

typedef struct Qa01ColThreadArgs_ {
    LnvTextEngine *eng;
    LnvResult res;
} Qa01ColThreadArgs_;

static void qa01_col_wrong_thread_worker_(void *arg)
{
    Qa01ColThreadArgs_ *a = (Qa01ColThreadArgs_ *)arg;
    LnvFontCollectionDesc fcd;
    LnvFontCollection *col = NULL;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    a->res = lnv_font_collection_create(a->eng, &fcd, &col);
    if (col != NULL) lnv_font_collection_release(col);
}

static void test_qa01_tiny_outline_and_collection_thread(void)
{
    size_t ttf_sz = 0u;
    uint8_t *ttf = build_square_contour_ttf(&ttf_sz);
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    const LnvFontFace *face = NULL;
    LnvPathData out;
    Qa01ColThreadArgs_ args;
    LnvThread *th = NULL;

    LNV_REQUIRE(ttf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    face = load_single_face_from_ttf(eng, ttf, ttf_sz, &col);
    LNV_REQUIRE(face != NULL);

    /* 09-text #9: tiny valid positive size (0.005f) must clamp FT load_size >= 1.0f and scale outline accurately
     * (without the lower clamp, FreeType silently clamps to 1 pt and ctx.scale returns a 200x oversized outline). */
    memset(&out, 0, sizeof(out));
    LNV_CHECK_EQ_INT(lnv_text_glyph_outline(eng, face, 34u, 0.005f, 0u, &out), LNV_OK);
    LNV_CHECK(out.verb_count > 0u);
    {
        uint32_t pi;
        float max_abs = 0.0f;
        for (pi = 0u; pi < out.point_count; ++pi) {
            float ax = fabsf(out.points[pi].x);
            float ay = fabsf(out.points[pi].y);
            if (ax > max_abs) max_abs = ax;
            if (ay > max_abs) max_abs = ay;
        }
        LNV_CHECK(max_abs > 0.0f && max_abs < 0.02f);
    }

    /* 09-text #10: wrong-thread lnv_font_collection_create must return LNV_ERR_WRONG_THREAD */
    args.eng = eng;
    args.res = LNV_OK;
    LNV_REQUIRE(lnv_thread_create(NULL, qa01_col_wrong_thread_worker_, &args, "col-wrong-thread", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(args.res, LNV_ERR_WRONG_THREAD);

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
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
    {"text.layout_wrap_ellipsis_notdef", test_layout_wrap_ellipsis_notdef},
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
    {"text.color_bombs_and_limits", test_color_bombs_and_limits},
    {"text.color_colrv1_pixel_budget", test_color_colrv1_pixel_budget},
    {"text.emoji_presentation_uts51", test_emoji_presentation_uts51},
    {"text.rfc0021_glyph_raster_desc_versioning", test_rfc0021_glyph_raster_desc_versioning},
    {"text.qa01_fallback_cache_oom_and_clamp", test_qa01_fallback_cache_oom_and_clamp},
    {"text.qa01_colrv1_bbox_overflow", test_qa01_colrv1_bbox_overflow},
    {"text.qa01_layout_oom_and_float_validation", test_qa01_layout_oom_and_float_validation},
    {"text.qa01_layout_and_caret_linear_scaling", test_qa01_layout_and_caret_linear_scaling},
    {"text.qa01_tiny_outline_and_collection_thread", test_qa01_tiny_outline_and_collection_thread},
#if defined(_WIN32)
    {"text.win_seguiemj_51_glyphs", test_win_seguiemj_51_glyphs},
#endif
};
LNV_TEST_SUITE_COUNT(text_core);
