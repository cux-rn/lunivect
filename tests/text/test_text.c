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

LNV_TEST_SUITE(text_core) = {
    {"text.engine_validate", test_engine_validate},
    {"text.app_fonts_matching_metrics", test_app_fonts_matching_metrics},
    {"text.concurrent_matching_and_refcount", test_concurrent_matching_and_refcount},
    {"text.system_fonts", test_system_fonts},
    {"text.boundaries_uax29", test_boundaries_uax29},
};
LNV_TEST_SUITE_COUNT(text_core);
