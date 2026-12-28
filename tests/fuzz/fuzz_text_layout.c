/*
 * Fuzz target: arbitrary UTF-8, style runs, layout options, hit-test, carets, selection & navigation
 * (T2-TEXT-01, RFC-0008 Test Plan).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/text.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static LnvContext *g_fuzz_ly_ctx = NULL;
static LnvTextEngine *g_fuzz_ly_eng = NULL;
static LnvFontCollection *g_fuzz_ly_col = NULL;
static uint8_t *g_fuzz_ly_ttf = NULL;

static void fuzz_layout_noop_log(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
}

static const LnvLogSink g_fuzz_ly_log = {(uint32_t)sizeof(LnvLogSink), fuzz_layout_noop_log, NULL, LNV_LOG_OFF};

static void fl_w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void fl_w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint8_t *fl_build_ttf(size_t *out_sz)
{
    static const uint16_t starts[5] = {0x0020u, 0x05D0u, 0x2026u, 0x3000u, 0xFFFFu};
    static const uint16_t ends[5] = {0x007Eu, 0x064Au, 0x2026u, 0x30FCu, 0xFFFFu};
    static const char *const tags[10] = {"OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name", "post"};
    uint16_t deltas[5];
    uint16_t gid = 1u;
    uint16_t ng;
    uint8_t t_os2[96], t_cmap[128], t_glyf[4] = {0}, t_head[54], t_hhea[36], t_maxp[32], t_name[64], t_post[32];
    uint8_t *t_hmtx, *t_loca, *buf;
    const uint8_t *tbls[10];
    size_t lens[10];
    size_t cmap_len, total, pos, i;

    for (i = 0u; i < 4u; ++i) {
        deltas[i] = (uint16_t)((int)gid - (int)starts[i]);
        gid = (uint16_t)(gid + (ends[i] - starts[i] + 1u));
    }
    deltas[4] = 1u;
    ng = gid;

    memset(t_os2, 0, sizeof(t_os2));
    fl_w16(t_os2 + 0, 4u);
    fl_w16(t_os2 + 4, 400u);
    fl_w16(t_os2 + 6, 5u);
    fl_w16(t_os2 + 62, 0x0040u);
    fl_w16(t_os2 + 68, 800u);
    fl_w16(t_os2 + 70, (uint16_t)(int16_t)-200);

    memset(t_cmap, 0, sizeof(t_cmap));
    fl_w16(t_cmap + 2, 1u);
    fl_w16(t_cmap + 4, 3u);
    fl_w16(t_cmap + 6, 1u);
    fl_w32(t_cmap + 8, 12u);
    {
        size_t off = 12u;
        size_t sl = 16u + 5u * 8u;
        fl_w16(t_cmap + off + 0, 4u);
        fl_w16(t_cmap + off + 2, (uint16_t)sl);
        fl_w16(t_cmap + off + 6, 10u);
        fl_w16(t_cmap + off + 8, 8u);
        fl_w16(t_cmap + off + 10, 2u);
        fl_w16(t_cmap + off + 12, 2u);
        for (i = 0u; i < 5u; ++i) fl_w16(t_cmap + off + 14u + i * 2u, ends[i]);
        for (i = 0u; i < 5u; ++i) fl_w16(t_cmap + off + 26u + i * 2u, starts[i]);
        for (i = 0u; i < 5u; ++i) fl_w16(t_cmap + off + 36u + i * 2u, deltas[i]);
        cmap_len = off + sl;
    }

    memset(t_head, 0, sizeof(t_head));
    fl_w32(t_head + 0, 0x00010000u);
    fl_w32(t_head + 12, 0x5F0F3CF5u);
    fl_w16(t_head + 16, 0x000Bu);
    fl_w16(t_head + 18, 1000u);
    fl_w16(t_head + 40, 600u);
    fl_w16(t_head + 42, 800u);
    fl_w16(t_head + 46, 8u);
    fl_w16(t_head + 48, 2u);

    memset(t_hhea, 0, sizeof(t_hhea));
    fl_w32(t_hhea + 0, 0x00010000u);
    fl_w16(t_hhea + 4, 800u);
    fl_w16(t_hhea + 6, (uint16_t)(int16_t)-200);
    fl_w16(t_hhea + 10, 600u);
    fl_w16(t_hhea + 34, ng);

    t_hmtx = (uint8_t *)calloc((size_t)ng, 4u);
    for (i = 0u; i < ng; ++i) fl_w16(t_hmtx + i * 4u, 600u);
    t_loca = (uint8_t *)calloc((size_t)ng + 1u, 2u);

    memset(t_maxp, 0, sizeof(t_maxp));
    fl_w32(t_maxp + 0, 0x00010000u);
    fl_w16(t_maxp + 4, ng);

    memset(t_name, 0, sizeof(t_name));
    fl_w16(t_name + 2, 1u);
    fl_w16(t_name + 4, 18u);
    fl_w16(t_name + 6, 3u);
    fl_w16(t_name + 8, 1u);
    fl_w16(t_name + 10, 0x0409u);
    fl_w16(t_name + 12, 1u);
    fl_w16(t_name + 14, 8u);
    fl_w16(t_name + 18, 'F');
    fl_w16(t_name + 20, 'u');
    fl_w16(t_name + 22, 'z');
    fl_w16(t_name + 24, 'z');

    memset(t_post, 0, sizeof(t_post));
    fl_w32(t_post + 0, 0x00030000u);
    fl_w16(t_post + 8, (uint16_t)(int16_t)-100);
    fl_w16(t_post + 10, 60u);

    tbls[0] = t_os2;  lens[0] = sizeof(t_os2);
    tbls[1] = t_cmap; lens[1] = cmap_len;
    tbls[2] = t_glyf; lens[2] = sizeof(t_glyf);
    tbls[3] = t_head; lens[3] = sizeof(t_head);
    tbls[4] = t_hhea; lens[4] = sizeof(t_hhea);
    tbls[5] = t_hmtx; lens[5] = (size_t)ng * 4u;
    tbls[6] = t_loca; lens[6] = ((size_t)ng + 1u) * 2u;
    tbls[7] = t_maxp; lens[7] = sizeof(t_maxp);
    tbls[8] = t_name; lens[8] = 26u;
    tbls[9] = t_post; lens[9] = sizeof(t_post);

    total = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) total += (lens[i] + 3u) & ~3u;
    buf = (uint8_t *)calloc(total, 1u);
    fl_w32(buf + 0, 0x00010000u);
    fl_w16(buf + 4, 10u);
    fl_w16(buf + 6, 128u);
    fl_w16(buf + 8, 3u);
    fl_w16(buf + 10, 32u);
    pos = 12u + 10u * 16u;
    for (i = 0u; i < 10u; ++i) {
        uint8_t *rec = buf + 12u + i * 16u;
        memcpy(rec, tags[i], 4u);
        fl_w32(rec + 8, (uint32_t)pos);
        fl_w32(rec + 12, (uint32_t)lens[i]);
        memcpy(buf + pos, tbls[i], lens[i]);
        pos += (lens[i] + 3u) & ~3u;
    }
    free(t_hmtx);
    free(t_loca);
    *out_sz = total;
    return buf;
}

static void fuzz_layout_shutdown(void)
{
    if (g_fuzz_ly_col != NULL) {
        lnv_font_collection_release(g_fuzz_ly_col);
        g_fuzz_ly_col = NULL;
    }
    if (g_fuzz_ly_eng != NULL) {
        lnv_text_engine_destroy(g_fuzz_ly_eng);
        g_fuzz_ly_eng = NULL;
    }
    if (g_fuzz_ly_ctx != NULL) {
        lnv_context_destroy(g_fuzz_ly_ctx);
        g_fuzz_ly_ctx = NULL;
    }
    if (g_fuzz_ly_ttf != NULL) {
        free(g_fuzz_ly_ttf);
        g_fuzz_ly_ttf = NULL;
    }
}

static bool fuzz_layout_init(void)
{
    LnvContextDesc cd;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    size_t ttf_sz = 0u;

    if (g_fuzz_ly_col != NULL) return true;
    cd = lnv_context_desc_default();
    cd.log = &g_fuzz_ly_log;
    if (lnv_context_create(&cd, &g_fuzz_ly_ctx) != LNV_OK) return false;
    if (lnv_text_engine_create(g_fuzz_ly_ctx, NULL, &g_fuzz_ly_eng) != LNV_OK) {
        fuzz_layout_shutdown();
        return false;
    }
    g_fuzz_ly_ttf = fl_build_ttf(&ttf_sz);
    memset(&src, 0, sizeof(src));
    src.data = g_fuzz_ly_ttf;
    src.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(g_fuzz_ly_eng, &fcd, &g_fuzz_ly_col) != LNV_OK) {
        fuzz_layout_shutdown();
        return false;
    }
    (void)atexit(fuzz_layout_shutdown);
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvTextStyle styles[3];
    LnvTextStyleRun runs[3];
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    const char *text;
    size_t text_len;
    uint8_t cfg0, cfg1, cfg2, cfg3;
    LnvTextMetrics tm;
    LnvTextPosition pos;
    LnvTextCaret caret;
    LnvRect sel[8];

    if (size < 4u || size > 4096u) return 0;
    if (!fuzz_layout_init()) return 0;

    cfg0 = data[0];
    cfg1 = data[1];
    cfg2 = data[2];
    cfg3 = data[3];
    text = (const char *)(data + 4u);
    text_len = size - 4u;

    memset(styles, 0, sizeof(styles));
    styles[0].font.family = "Fuzz";
    styles[0].size = 10.0f + (float)(cfg0 & 0x1Fu);
    styles[0].color = lnv_color8(255u, 255u, 255u, 255u);
    styles[0].letter_spacing = (cfg0 & 0x20u) ? 1.5f : 0.0f;
    styles[0].decoration = (cfg0 >> 5) & 7u;
    styles[0].decoration_style = (uint32_t)(cfg1 % 6u);
    styles[0].decoration_thickness = (cfg3 & 0x20u) ? (0.5f + (float)(cfg0 & 3u)) : 0.0f;
    styles[0].decoration_offset = (cfg3 & 0x40u) ? ((float)((int)(cfg1 & 7u) - 3)) : 0.0f;
    styles[1] = styles[0];
    styles[1].size = 14.0f;
    styles[1].lang = "ja";
    styles[2] = styles[0];
    styles[2].size = 20.0f;
    styles[2].lang = "ar";

    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = g_fuzz_ly_col;
    ld.text = text;
    ld.text_len = text_len;
    ld.styles = styles;
    ld.style_count = 3u;
    ld.max_width = (cfg1 & 0x0Fu) == 0u ? 0.0f : (float)(cfg1 & 0x0Fu) * 18.0f;
    ld.max_lines = (cfg1 >> 4) & 0x07u;
    ld.direction = cfg2 % 3u;
    ld.align = (cfg2 >> 2) % 6u;
    ld.wrap = (cfg2 >> 5) % 3u;
    ld.line_break = cfg3 & 1u;
    ld.overflow = (cfg3 >> 1) & 3u;
    ld.line_height = (cfg3 & 8u) ? 1.4f : 0.0f;
    ld.tab_size = (cfg3 >> 4) & 3u;

    if (text_len >= 3u && (cfg3 & 0x80u) != 0u) {
        size_t s1 = text_len / 3u;
        size_t s2 = (text_len * 2u) / 3u;
        runs[0].start = 0u;
        runs[0].end = s1;
        runs[0].style = 0u;
        runs[1].start = s1;
        runs[1].end = s2;
        runs[1].style = 1u;
        runs[2].start = s2;
        runs[2].end = text_len;
        runs[2].style = 2u;
        ld.runs = runs;
        ld.run_count = 3u;
    }

    if (lnv_text_layout_create(g_fuzz_ly_eng, &ld, &ly) == LNV_OK && ly != NULL) {
        lnv_text_layout_metrics(ly, &tm);
        if (tm.width < -0.01f || tm.height < -0.01f) abort();
        (void)lnv_text_layout_hit_test(ly, lnv_vec2((float)cfg1, (float)cfg2), &pos);
        if (pos.offset > text_len) abort();
        lnv_text_layout_caret(ly, pos, &caret);
        if (tm.line_count > 0u && caret.line >= tm.line_count) abort();
        (void)lnv_text_layout_selection_rects(ly, text_len / 4u, (text_len * 3u) / 4u, sel, 8u);
        {
            LnvTextPosition mv = lnv_text_layout_move(ly, pos, (LnvTextMovement)(cfg3 & 7u));
            if (mv.offset > text_len) abort();
        }
        {
            uint32_t pc = lnv_text_layout_piece_count(ly), pi;
            size_t prev_end = 0u;
            for (pi = 0u; pi < pc; ++pi) {
                LnvGlyphPiece piece;
                if (!lnv_text_layout_piece(ly, pi, &piece)) abort();
                if (piece.index != pi || piece.count != pc) abort();
                if (tm.line_count > 0u && piece.line >= tm.line_count) abort();
                if (piece.text_start >= piece.text_end || piece.text_end > text_len) abort();
                if (piece.text_start < prev_end) abort();
                if (!(piece.box.w >= 0.0f) || !(piece.box.h >= 0.0f)) abort();
                prev_end = piece.text_end;
            }
            {
                LnvGlyphPiece oob;
                if (lnv_text_layout_piece(ly, pc, &oob)) abort();
            }
        }
        lnv_text_layout_destroy(ly);
    }
    return 0;
}
