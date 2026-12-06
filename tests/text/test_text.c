/*
 * Lunivect Text tests - engine, font collections, CSS matching, metrics, fallback cache,
 * platform font discovery (DirectWrite / fontconfig), concurrency and UAX #29 boundaries.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/text.h"
#include "text_internal.h"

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

/* ---- 4. System fonts, Han unification & Windows DirectWrite SA-script line breaking ---------- */

static void test_system_fonts(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *sys = NULL;
    LnvFontQuery q;
    LnvTextMatchResult_ m;
    LnvFontMetrics fm;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);
    sys = lnv_text_engine_system_fonts(eng);
    LNV_REQUIRE(sys != NULL);

    memset(&q, 0, sizeof(q));
    q.family = "system-ui";
    q.weight = 400u;
    m = lnv_text_match_font_(sys, &q, "en", 16.0f);

#if defined(_WIN32)
    /* Windows always has DirectWrite system fonts (Segoe UI, CJK fallbacks, Thai SA breaker). */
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
        printf("  text.system_fonts (Win): zh-Hans='%s' (id=%u), ja='%s' (id=%u)\n",
               lnv_font_face_family(zh.face), (unsigned)lnv_font_face_id(zh.face),
               lnv_font_face_family(ja.face), (unsigned)lnv_font_face_id(ja.face));
        LNV_CHECK(lnv_font_face_id(zh.face) != lnv_font_face_id(ja.face));
    }

    /* Windows DirectWrite SA-script Thai word breaking (ADR-0005 decision 7) */
    {
        /* "ภาษาไทยไม่มีช่องว่าง" (Thai: "Thai language has no spaces", 21 codepoints) */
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
        printf("  text.system_fonts (Win Thai SA): %u internal word breaks\n", (unsigned)internal_breaks);
        LNV_CHECK(internal_breaks >= 2u);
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
    /* macOS & Android system font discovery belong to their platform text tasks (RFC-0008 §2). */
    (void)fm;
    (void)m;
#endif

    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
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

#if defined(_WIN32)
    /* Windows system fonts: Han unification in layout glyph runs (zh-Hans vs ja -> distinct face_id)
     * + Thai SA-script DirectWrite line breaking (word boundary, not mid-word grapheme split). */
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

#if defined(_WIN32)
    /* 3. Real system font ligature caret test (Arabic "لا" U+0644 U+0627 forms a 1-glyph ligature in Segoe UI) */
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
    memset(&rd, 0, sizeof(rd));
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
    memset(&rd, 0, sizeof(rd));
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
    /* Also verify on a real system Arabic font ("محمد" split mid-word with a color change). */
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
};
LNV_TEST_SUITE_COUNT(text_core);
