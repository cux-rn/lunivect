/*
 * Lunivect Text tests - animation piece chunking (RFC-0048 §2.1 & §5).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/text.h"
#include "test_synth_font.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct PieceFx {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvTextEngine *engine;
    LnvFontCollection *col;
    uint8_t *ttf;
} PieceFx;

static void pt_zeros(LnvSynthBuf *b, size_t n)
{
    size_t i;
    for (i = 0u; i < n; ++i) lnv_sb_u8(b, 0u);
}

static void pt_i16(LnvSynthBuf *b, int16_t v)
{
    lnv_sb_u16(b, (uint16_t)v);
}

/* Build a minimal TTF with a real GSUB liga lookup mapping f+f+i -> single ligature glyph,
 * plus coverage of ASCII, Arabic (U+0621..U+064A), Devanagari (U+0900..U+097F), combining acute
 * (U+0301), and emoji/ZWJ/skin-tone via supplementary cmap format 12. */
static uint8_t *build_pieces_ttf_(size_t *out_size)
{
    static const uint32_t ranges[][2] = {
        {0x0020u, 0x007Eu},
        {0x0300u, 0x036Fu},
        {0x0621u, 0x064Au},
        {0x0900u, 0x097Fu},
        {0x200Cu, 0x200Du},
        {0x2026u, 0x2026u},
        {0x1F3FBu, 0x1F3FFu},
        {0x1F44Du, 0x1F44Du},
        {0x1F466u, 0x1F469u},
    };
    const size_t n_ranges = sizeof(ranges) / sizeof(ranges[0]);
    uint32_t start_gids[9];
    uint32_t gid = 1u, gid_f = 0u, gid_i = 0u, gid_ffi = 0u, total_glyphs;
    LnvSynthBuf os2, cmap, glyf, head, hhea, hmtx, loca, maxp, name_t, post, gsub, out;
    LnvSynthPt pts[4];
    uint16_t ends[1] = {3u};
    size_t i;
    uint32_t g;

    for (i = 0u; i < n_ranges; ++i) {
        start_gids[i] = gid;
        if (ranges[i][0] <= 'f' && 'f' <= ranges[i][1]) gid_f = gid + ('f' - ranges[i][0]);
        if (ranges[i][0] <= 'i' && 'i' <= ranges[i][1]) gid_i = gid + ('i' - ranges[i][0]);
        gid += ranges[i][1] - ranges[i][0] + 1u;
    }
    gid_ffi = gid++;
    total_glyphs = gid;

    memset(&os2, 0, sizeof(os2));
    memset(&cmap, 0, sizeof(cmap));
    memset(&glyf, 0, sizeof(glyf));
    memset(&head, 0, sizeof(head));
    memset(&hhea, 0, sizeof(hhea));
    memset(&hmtx, 0, sizeof(hmtx));
    memset(&loca, 0, sizeof(loca));
    memset(&maxp, 0, sizeof(maxp));
    memset(&name_t, 0, sizeof(name_t));
    memset(&post, 0, sizeof(post));
    memset(&gsub, 0, sizeof(gsub));
    memset(&out, 0, sizeof(out));

    /* OS/2 v4 */
    lnv_sb_u16(&os2, 4u); pt_zeros(&os2, 2u);
    lnv_sb_u16(&os2, 400u); lnv_sb_u16(&os2, 5u);
    pt_zeros(&os2, 54u);
    lnv_sb_u16(&os2, 0x0040u);
    lnv_sb_u16(&os2, 0x0020u); lnv_sb_u16(&os2, 0xFFFFu);
    pt_i16(&os2, 800); pt_i16(&os2, -200); pt_i16(&os2, 0);
    lnv_sb_u16(&os2, 800u); lnv_sb_u16(&os2, 200u);
    pt_zeros(&os2, 18u);

    /* cmap format 12 (Windows UCS-4) */
    lnv_sb_u16(&cmap, 0u); lnv_sb_u16(&cmap, 1u);
    lnv_sb_u16(&cmap, 3u); lnv_sb_u16(&cmap, 10u); lnv_sb_u32(&cmap, 12u);
    lnv_sb_u16(&cmap, 12u); lnv_sb_u16(&cmap, 0u);
    lnv_sb_u32(&cmap, (uint32_t)(16u + n_ranges * 12u));
    lnv_sb_u32(&cmap, 0u);
    lnv_sb_u32(&cmap, (uint32_t)n_ranges);
    for (i = 0u; i < n_ranges; ++i) {
        lnv_sb_u32(&cmap, ranges[i][0]);
        lnv_sb_u32(&cmap, ranges[i][1]);
        lnv_sb_u32(&cmap, start_gids[i]);
    }

    /* glyf + loca (long format) + hmtx */
    (void)lnv_synth_add_box(pts, 0u, 50, 0, 550, 700, 0);
    for (g = 0u; g < total_glyphs; ++g) {
        uint16_t adv = (g == gid_ffi) ? 1400u : 600u;
        lnv_sb_u32(&loca, (uint32_t)glyf.len);
        if (g == 1u) {
            /* space: empty outline */
        } else {
            lnv_synth_emit_glyph(&glyf, pts, 4u, ends, 1u);
        }
        lnv_sb_u16(&hmtx, adv);
        pt_i16(&hmtx, 50);
    }
    lnv_sb_u32(&loca, (uint32_t)glyf.len);

    /* head (indexToLocFormat = 1 -> long) */
    lnv_sb_u32(&head, 0x00010000u); lnv_sb_u32(&head, 0x00010000u);
    lnv_sb_u32(&head, 0u); lnv_sb_u32(&head, 0x5F0F3CF5u);
    lnv_sb_u16(&head, 0x000Bu); lnv_sb_u16(&head, 1000u);
    pt_zeros(&head, 16u);
    pt_i16(&head, 0); pt_i16(&head, -200); pt_i16(&head, 1400); pt_i16(&head, 800);
    lnv_sb_u16(&head, 0u); lnv_sb_u16(&head, 8u); pt_i16(&head, 2);
    pt_i16(&head, 1); pt_i16(&head, 0);

    /* hhea (36 bytes) */
    lnv_sb_u32(&hhea, 0x00010000u);
    pt_i16(&hhea, 800); pt_i16(&hhea, -200); pt_i16(&hhea, 0);
    lnv_sb_u16(&hhea, 1400u);
    pt_zeros(&hhea, 20u);
    pt_i16(&hhea, 0);
    lnv_sb_u16(&hhea, (uint16_t)total_glyphs);

    /* maxp */
    lnv_sb_u32(&maxp, 0x00010000u);
    lnv_sb_u16(&maxp, (uint16_t)total_glyphs);
    lnv_sb_u16(&maxp, 8u); lnv_sb_u16(&maxp, 2u);
    pt_zeros(&maxp, 22u);

    /* name */
    {
        const char *fam = "PiecesFont";
        size_t flen = strlen(fam);
        lnv_sb_u16(&name_t, 0u); lnv_sb_u16(&name_t, 1u); lnv_sb_u16(&name_t, 18u);
        lnv_sb_u16(&name_t, 3u); lnv_sb_u16(&name_t, 1u); lnv_sb_u16(&name_t, 0x0409u);
        lnv_sb_u16(&name_t, 1u); lnv_sb_u16(&name_t, (uint16_t)(flen * 2u)); lnv_sb_u16(&name_t, 0u);
        for (i = 0u; i < flen; ++i) lnv_sb_u16(&name_t, (uint16_t)(uint8_t)fam[i]);
    }

    /* post */
    lnv_sb_u32(&post, 0x00030000u);
    lnv_sb_u32(&post, 0u);
    pt_i16(&post, -100); pt_i16(&post, 50);
    pt_zeros(&post, 20u);

    /* GSUB: DFLT + latn default language -> liga -> lookup 0 (type 4 ligature: f + f + i -> gid_ffi) */
    lnv_sb_u32(&gsub, 0x00010000u);
    lnv_sb_u16(&gsub, 10u); /* ScriptList */
    lnv_sb_u16(&gsub, 30u); /* FeatureList */
    lnv_sb_u16(&gsub, 44u); /* LookupList */
    /* ScriptList at 10 (20 bytes): 1 script DFLT */
    lnv_sb_u16(&gsub, 1u);
    lnv_sb_bytes(&gsub, "DFLT", 4u); lnv_sb_u16(&gsub, 8u);
    lnv_sb_u16(&gsub, 4u); lnv_sb_u16(&gsub, 0u); /* Script: defaultLangSys=4 */
    lnv_sb_u16(&gsub, 0u); lnv_sb_u16(&gsub, 0xFFFFu); lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 0u);
    /* FeatureList at 30 (14 bytes): 1 feature 'liga' -> lookup 0 */
    lnv_sb_u16(&gsub, 1u);
    lnv_sb_bytes(&gsub, "liga", 4u); lnv_sb_u16(&gsub, 8u);
    lnv_sb_u16(&gsub, 0u); lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 0u);
    /* LookupList at 44: 1 lookup at +4 */
    lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 4u);
    /* Lookup 0: type 4 (ligature), flag 0, 1 subtable at +8 */
    lnv_sb_u16(&gsub, 4u); lnv_sb_u16(&gsub, 0u); lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 8u);
    /* LigatureSubst format 1: coverage at +8, 1 ligatureSet at +14 */
    lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 8u); lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 14u);
    /* Coverage format 1 (6 bytes): gid_f */
    lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, (uint16_t)gid_f);
    /* LigatureSet (4 bytes): 1 ligature at +4 */
    lnv_sb_u16(&gsub, 1u); lnv_sb_u16(&gsub, 4u);
    /* Ligature: glyph=gid_ffi, compCount=3, comps=[gid_f, gid_i] */
    lnv_sb_u16(&gsub, (uint16_t)gid_ffi); lnv_sb_u16(&gsub, 3u);
    lnv_sb_u16(&gsub, (uint16_t)gid_f); lnv_sb_u16(&gsub, (uint16_t)gid_i);

    /* Pack SFNT */
    {
        const char *tags[11] = {"GSUB", "OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name", "post"};
        const LnvSynthBuf *tbls[11] = {&gsub, &os2, &cmap, &glyf, &head, &hhea, &hmtx, &loca, &maxp, &name_t, &post};
        uint32_t offset = 12u + 11u * 16u;
        lnv_sb_u32(&out, 0x00010000u);
        lnv_sb_u16(&out, 11u); lnv_sb_u16(&out, 128u); lnv_sb_u16(&out, 3u); lnv_sb_u16(&out, 48u);
        for (i = 0u; i < 11u; ++i) {
            lnv_sb_bytes(&out, tags[i], 4u);
            lnv_sb_u32(&out, 0u);
            lnv_sb_u32(&out, offset);
            lnv_sb_u32(&out, (uint32_t)tbls[i]->len);
            offset += (uint32_t)((tbls[i]->len + 3u) & ~3u);
        }
        for (i = 0u; i < 11u; ++i) {
            lnv_sb_bytes(&out, tbls[i]->data, tbls[i]->len);
            while ((out.len & 3u) != 0u) lnv_sb_u8(&out, 0u);
        }
    }

    free(os2.data); free(cmap.data); free(glyf.data); free(head.data); free(hhea.data);
    free(hmtx.data); free(loca.data); free(maxp.data); free(name_t.data); free(post.data); free(gsub.data);
    *out_size = out.len;
    return out.data;
}

static void piece_fx_open(PieceFx *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvFontSource src;
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    size_t sz = 0u;

    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &f->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(f->ctx, NULL, &f->engine) == LNV_OK);
    f->ttf = build_pieces_ttf_(&sz);
    LNV_REQUIRE(f->ttf != NULL && sz > 0u);
    memset(&src, 0, sizeof(src));
    src.data = f->ttf;
    src.data_size = sz;
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(f->engine, &fcd, &f->col) == LNV_OK);
}

static void piece_fx_close(PieceFx *f)
{
    LnvAllocStats st;
    if (f->col != NULL) lnv_font_collection_release(f->col);
    if (f->engine != NULL) lnv_text_engine_destroy(f->engine);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    free(f->ttf);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static LnvTextLayout *piece_make_layout(PieceFx *f, const char *text)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
    LnvTextLayout *ly = NULL;

    memset(&st, 0, sizeof(st));
    st.font.family = "PiecesFont";
    st.size = 20.0f;
    st.color = lnv_color8(255u, 255u, 255u, 255u);
    ld.fonts = f->col;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    if (lnv_text_layout_create(f->engine, &ld, &ly) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_text_layout_create failed");
        return NULL;
    }
    return ly;
}

static void check_piece_str(const char *text, const LnvTextLayout *ly, uint32_t idx, uint32_t total,
                            uint32_t line, const char *want)
{
    LnvGlyphPiece p;
    size_t wlen = strlen(want);
    LNV_REQUIRE(lnv_text_layout_piece(ly, idx, &p));
    LNV_CHECK_EQ_U64(p.index, idx);
    LNV_CHECK_EQ_U64(p.count, total);
    LNV_CHECK_EQ_U64(p.line, line);
    LNV_CHECK_EQ_U64(p.text_end - p.text_start, wlen);
    LNV_CHECK(memcmp(text + p.text_start, want, wlen) == 0);
    LNV_CHECK(p.box.w > 0.0f && p.box.h > 0.0f);
}

static void test_pieces_ascii_and_whitespace(void)
{
    PieceFx f;
    LnvTextLayout *ly;
    LnvGlyphPiece p;
    const char *s = "  Hi   ok  ";

    piece_fx_open(&f);
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(NULL), 0u);
    LNV_CHECK(!lnv_text_layout_piece(NULL, 0u, &p));

    ly = piece_make_layout(&f, "");
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 0u);
    LNV_CHECK(!lnv_text_layout_piece(ly, 0u, &p));
    lnv_text_layout_destroy(ly);

    ly = piece_make_layout(&f, "   \t  ");
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 0u);
    lnv_text_layout_destroy(ly);

    ly = piece_make_layout(&f, s);
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 4u);
    check_piece_str(s, ly, 0u, 4u, 0u, "H");
    check_piece_str(s, ly, 1u, 4u, 0u, "i");
    check_piece_str(s, ly, 2u, 4u, 0u, "o");
    check_piece_str(s, ly, 3u, 4u, 0u, "k");
    LNV_CHECK(!lnv_text_layout_piece(ly, 4u, &p));
    LNV_CHECK(!lnv_text_layout_piece(ly, 0u, NULL));
    lnv_text_layout_destroy(ly);
    piece_fx_close(&f);
}

static void test_pieces_ffi_ligature(void)
{
    PieceFx f;
    const char *s = "affix";
    LnvTextLayout *ly;
    LnvGlyphPiece p1;

    piece_fx_open(&f);
    ly = piece_make_layout(&f, s);
    /* a | ffi | x -> 3 pieces because GSUB liga merges f+f+i into one glyph cluster. */
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 3u);
    check_piece_str(s, ly, 0u, 3u, 0u, "a");
    check_piece_str(s, ly, 1u, 3u, 0u, "ffi");
    check_piece_str(s, ly, 2u, 3u, 0u, "x");
    LNV_REQUIRE(lnv_text_layout_piece(ly, 1u, &p1));
    LNV_CHECK(fabsf(p1.box.w - 28.0f) < 0.1f); /* 1400 / 1000 * 20 DIP */
    lnv_text_layout_destroy(ly);
    piece_fx_close(&f);
}

static void test_pieces_arabic_and_devanagari(void)
{
    PieceFx f;
    /* Arabic: two words including Hamza (U+0621, Joining_Type=U) inside the second word. */
    const char *ar = "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xD9\x82\xD8\xB1\xD8\xA7\xD8\xA1\xD8\xA9";
    /* Devanagari: "नमस्ते दुनिया" (two words separated by space). */
    const char *hi = "\xE0\xA4\xA8\xE0\xA4\xAE\xE0\xA4\xB8\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x87 "
                     "\xE0\xA4\xA6\xE0\xA5\x81\xE0\xA4\xA8\xE0\xA4\xBF\xE0\xA4\xAF\xE0\xA4\xBE";
    LnvTextLayout *ly;
    LnvGlyphPiece p0, p1;

    piece_fx_open(&f);
    ly = piece_make_layout(&f, ar);
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 2u);
    check_piece_str(ar, ly, 0u, 2u, 0u, "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7");
    check_piece_str(ar, ly, 1u, 2u, 0u, "\xD9\x82\xD8\xB1\xD8\xA7\xD8\xA1\xD8\xA9");
    LNV_REQUIRE(lnv_text_layout_piece(ly, 0u, &p0));
    LNV_REQUIRE(lnv_text_layout_piece(ly, 1u, &p1));
    /* RTL: reading-order piece 0 lies visually to the RIGHT of piece 1. */
    LNV_CHECK(p0.box.x > p1.box.x);
    lnv_text_layout_destroy(ly);

    ly = piece_make_layout(&f, hi);
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 2u);
    check_piece_str(hi, ly, 0u, 2u, 0u, "\xE0\xA4\xA8\xE0\xA4\xAE\xE0\xA4\xB8\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x87");
    check_piece_str(hi, ly, 1u, 2u, 0u, "\xE0\xA4\xA6\xE0\xA5\x81\xE0\xA4\xA8\xE0\xA4\xBF\xE0\xA4\xAF\xE0\xA4\xBE");
    lnv_text_layout_destroy(ly);
    piece_fx_close(&f);
}

static void test_pieces_emoji_combining_crlf(void)
{
    PieceFx f;
    /* Thumbs up + medium skin tone (U+1F44D U+1F3FD), ZWJ family (U+1F468 ZWJ U+1F469 ZWJ U+1F467),
     * combining acute (e + U+0301), and CRLF. */
    const char *s = "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD "
                    "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7 "
                    "e\xCC\x81\r\nz";
    LnvTextLayout *ly;

    piece_fx_open(&f);
    ly = piece_make_layout(&f, s);
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 4u);
    check_piece_str(s, ly, 0u, 4u, 0u, "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD");
    check_piece_str(s, ly, 1u, 4u, 0u, "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7");
    check_piece_str(s, ly, 2u, 4u, 0u, "e\xCC\x81");
    check_piece_str(s, ly, 3u, 4u, 1u, "z");
    lnv_text_layout_destroy(ly);
    piece_fx_close(&f);
}

static void test_pieces_mixed_bidi_reading_order(void)
{
    PieceFx f;
    const char *s = "ab \xD9\x85\xD8\xB1 cd";
    LnvTextLayout *ly;

    piece_fx_open(&f);
    ly = piece_make_layout(&f, s);
    LNV_CHECK_EQ_U64(lnv_text_layout_piece_count(ly), 5u);
    check_piece_str(s, ly, 0u, 5u, 0u, "a");
    check_piece_str(s, ly, 1u, 5u, 0u, "b");
    check_piece_str(s, ly, 2u, 5u, 0u, "\xD9\x85\xD8\xB1");
    check_piece_str(s, ly, 3u, 5u, 0u, "c");
    check_piece_str(s, ly, 4u, 5u, 0u, "d");
    lnv_text_layout_destroy(ly);
    piece_fx_close(&f);
}

/* The "…" is a piece, also at the end, where it stands for no bytes: letters that are drawn one by one do not lose it. There are no
 * spaces in these texts, so all of the line is in pieces. */
static void test_pieces_ellipsis(void)
{
    static const char *const texts[3] = {
        "abcdefghijklmnop",
        "\xD7\x90\xD7\x91\xD7\x92\xD7\x93\xD7\x94\xD7\x95\xD7\x96\xD7\x97\xD7\x98\xD7\x99""abc\xD7\x90\xD7\x91",
        "ab\xD7\x90\xD7\x91\xD7\x92""cde\xD7\x93\xD7\x94\xD7\x95""fgh",
    };
    PieceFx f;
    uint32_t o, k, j, n, w;
    piece_fx_open(&f);
    for (k = 0u; k < 3u; ++k) {
        for (o = LNV_TEXT_OVERFLOW_ELLIPSIS; o <= LNV_TEXT_OVERFLOW_ELLIPSIS_MIDDLE; ++o) {
            for (w = 20u; w < 160u; w += 10u) {
                LnvTextStyle st;
                LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
                LnvTextLayout *ly = NULL;
                LnvTextMetrics tm;
                size_t last = 0u;
                float sum = 0.0f;
                memset(&st, 0, sizeof(st));
                st.font.family = "PiecesFont";
                st.size = 20.0f;
                ld.fonts = f.col;
                ld.text = texts[k];
                ld.text_len = strlen(texts[k]);
                ld.styles = &st;
                ld.style_count = 1u;
                ld.max_width = (float)w;
                ld.max_lines = 1u;
                ld.wrap = LNV_TEXT_WRAP_NONE;
                ld.overflow = o;
                LNV_REQUIRE(lnv_text_layout_create(f.engine, &ld, &ly) == LNV_OK);
                lnv_text_layout_metrics(ly, &tm);
                n = lnv_text_layout_piece_count(ly);
                for (j = 0u; j < n; ++j) {
                    LnvGlyphPiece p;
                    LNV_REQUIRE(lnv_text_layout_piece(ly, j, &p));
                    LNV_CHECK(p.text_start >= last && p.text_end >= p.text_start);
                    last = p.text_end;
                    sum += p.box.w;
                }
                if (fabsf(sum - tm.width) > 0.1f) {
                    lnv_test_failf(__FILE__, __LINE__, "text %u, overflow %u, %u DIP: the pieces are %.1f wide, the line %.1f", (unsigned)k,
                                   (unsigned)o, (unsigned)w, (double)sum, (double)tm.width);
                }
                lnv_text_layout_destroy(ly);
            }
        }
    }
    piece_fx_close(&f);
}

LNV_TEST_SUITE(text_pieces) = {
    {"text.pieces.ellipsis", test_pieces_ellipsis},
    {"text.pieces.ascii_and_whitespace", test_pieces_ascii_and_whitespace},
    {"text.pieces.ffi_ligature", test_pieces_ffi_ligature},
    {"text.pieces.arabic_and_devanagari", test_pieces_arabic_and_devanagari},
    {"text.pieces.emoji_combining_crlf", test_pieces_emoji_combining_crlf},
    {"text.pieces.mixed_bidi_reading_order", test_pieces_mixed_bidi_reading_order},
};
LNV_TEST_SUITE_COUNT(text_pieces);
