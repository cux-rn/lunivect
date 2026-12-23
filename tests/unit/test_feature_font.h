/*
 * The font of test_synth_font.h with digits that are not equally wide and a few OpenType features, for letterSpacing
 * and fontFeatures (RFC-0038):
 *   tnum  every digit as wide as the others (without it, '1' is the narrowest)
 *   ss01  'a' has two other forms, ss01=1 and ss01=2, each with a width of its own
 *   liga  "fi" is one glyph (on unless switched off)
 * The digits are drawn with seven segments, so that a person can read them in a picture.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_TEST_FEATURE_FONT_H
#define LNV_TEST_FEATURE_FONT_H

#include "test_synth_font.h"

/* Advances in 1/1000 em. */
#define LNV_FEATFONT_DIGIT_ADV(d) ((uint16_t)((d) == 1 ? 260 : 460 + 20 * (d)))
#define LNV_FEATFONT_TNUM_ADV 640u
#define LNV_FEATFONT_SS01_1_ADV 700u
#define LNV_FEATFONT_SS01_2_ADV 900u
#define LNV_FEATFONT_FI_ADV 1000u

#define LNV_FEATFONT_BASE_GLYPHS_ 502u
#define LNV_FEATFONT_GLYPHS_ 515u /* + 10 digits, 2 forms of 'a', "fi" */

/* Seven segments in a box of `w` units, starting at `x`: 0 top, 1 top right, 2 bottom right, 3 bottom, 4 bottom left,
 * 5 top left, 6 middle. */
static void lnv_featfont_digit_(LnvSynthBuf *glyf, unsigned digit, int16_t x, int16_t w)
{
    static const uint8_t segs[10] = {0x3Fu, 0x06u, 0x5Bu, 0x4Fu, 0x66u, 0x6Du, 0x7Du, 0x07u, 0x7Fu, 0x6Fu};
    LnvSynthPt pts[28];
    uint16_t ends[7];
    uint16_t n = 0u, nc = 0u;
    int16_t r = (int16_t)(x + w);
    unsigned s;
    for (s = 0u; s < 7u; ++s) {
        int16_t x0 = x, x1 = r, y0 = 0, y1 = 0;
        if ((segs[digit] & (1u << s)) == 0u) continue;
        switch (s) {
        case 0u: x0 = (int16_t)(x + 90); x1 = (int16_t)(r - 90); y0 = 640; y1 = 720; break;
        case 1u: x0 = (int16_t)(r - 80); y0 = 370; y1 = 720; break;
        case 2u: x0 = (int16_t)(r - 80); y0 = 0; y1 = 350; break;
        case 3u: x0 = (int16_t)(x + 90); x1 = (int16_t)(r - 90); y0 = 0; y1 = 80; break;
        case 4u: x1 = (int16_t)(x + 80); y0 = 0; y1 = 350; break;
        case 5u: x1 = (int16_t)(x + 80); y0 = 370; y1 = 720; break;
        default: x0 = (int16_t)(x + 90); x1 = (int16_t)(r - 90); y0 = 320; y1 = 400; break;
        }
        n = lnv_synth_add_box(pts, n, x0, y0, x1, y1, 0);
        ends[nc++] = (uint16_t)(n - 1u);
    }
    lnv_synth_emit_glyph(glyf, pts, n, ends, nc);
}

static uint32_t lnv_featfont_u32_(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t lnv_featfont_gid_(char c) { return (uint16_t)(3u + ((uint32_t)(uint8_t)c - 0x21u)); }

static void lnv_featfont_gsub_(LnvSynthBuf *g)
{
    static const char *const tags[3] = {"liga", "ss01", "tnum"};
    uint16_t i;
    /* The header has 10 bytes; the script list follows at 10, the feature list at 34, the lookups at 72. */
    lnv_sb_u32(g, 0x00010000u);
    lnv_sb_u16(g, 10u); lnv_sb_u16(g, 34u); lnv_sb_u16(g, 72u);
    lnv_sb_u16(g, 1u); lnv_sb_bytes(g, "DFLT", 4u); lnv_sb_u16(g, 8u);
    lnv_sb_u16(g, 4u); lnv_sb_u16(g, 0u);                    /* script: default language system, no others */
    lnv_sb_u16(g, 0u); lnv_sb_u16(g, 0xFFFFu); lnv_sb_u16(g, 3u);
    lnv_sb_u16(g, 0u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, 2u);
    lnv_sb_u16(g, 3u);
    for (i = 0u; i < 3u; ++i) {
        lnv_sb_bytes(g, tags[i], 4u);
        lnv_sb_u16(g, (uint16_t)(20u + 6u * i));
    }
    for (i = 0u; i < 3u; ++i) { lnv_sb_u16(g, 0u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, i); }
    lnv_sb_u16(g, 3u); lnv_sb_u16(g, 8u); lnv_sb_u16(g, 40u); lnv_sb_u16(g, 68u);
    /* 0: ligature f + i */
    lnv_sb_u16(g, 4u); lnv_sb_u16(g, 0u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, 8u);
    lnv_sb_u16(g, 1u); lnv_sb_u16(g, 18u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, 8u);
    lnv_sb_u16(g, 1u); lnv_sb_u16(g, 4u);
    lnv_sb_u16(g, 514u); lnv_sb_u16(g, 2u); lnv_sb_u16(g, lnv_featfont_gid_('i'));
    lnv_sb_u16(g, 1u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, lnv_featfont_gid_('f'));
    /* 1: alternates of 'a' (lookup type 3) */
    lnv_sb_u16(g, 3u); lnv_sb_u16(g, 0u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, 8u);
    lnv_sb_u16(g, 1u); lnv_sb_u16(g, 14u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, 8u);
    lnv_sb_u16(g, 2u); lnv_sb_u16(g, 512u); lnv_sb_u16(g, 513u);
    lnv_sb_u16(g, 1u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, lnv_featfont_gid_('a'));
    /* 2: digits to tabular ones */
    lnv_sb_u16(g, 1u); lnv_sb_u16(g, 0u); lnv_sb_u16(g, 1u); lnv_sb_u16(g, 8u);
    lnv_sb_u16(g, 1u); lnv_sb_u16(g, 6u); lnv_sb_u16(g, (uint16_t)(502u - lnv_featfont_gid_('0')));
    lnv_sb_u16(g, 2u); lnv_sb_u16(g, 1u);
    lnv_sb_u16(g, lnv_featfont_gid_('0')); lnv_sb_u16(g, lnv_featfont_gid_('9')); lnv_sb_u16(g, 0u);
}

/* Caller frees with free(). */
static inline uint8_t *lnv_build_synth_features_ttf(const char *family_name, size_t *out_size)
{
    size_t base_size = 0u;
    uint8_t *base = lnv_build_synth_multiscript_ttf(family_name, &base_size);
    const uint8_t *tab[10];
    uint32_t len[10];
    uint32_t offsets[11];
    LnvSynthBuf glyf = {0}, loca = {0}, hmtx = {0}, gsub = {0}, out = {0};
    LnvSynthBuf copy[10];
    /* As the base font has them: OS/2 cmap glyf head hhea hmtx loca maxp name post. */
    enum { T_GLYF = 2, T_HEAD = 3, T_HHEA = 4, T_HMTX = 5, T_LOCA = 6, T_MAXP = 7 };
    uint32_t i, cur, adj;
    size_t head_off = 0u;
    uint16_t gid;

    (void)base_size;
    memset(copy, 0, sizeof(copy));
    for (i = 0u; i < 10u; ++i) {
        const uint8_t *rec = base + 12u + (size_t)i * 16u;
        tab[i] = base + lnv_featfont_u32_(rec + 8u);
        len[i] = lnv_featfont_u32_(rec + 12u);
    }

    for (gid = 0u; gid < LNV_FEATFONT_GLYPHS_; ++gid) {
        uint16_t adv;
        int16_t lsb = 40;
        lnv_sb_u32(&loca, (uint32_t)glyf.len);
        if (gid >= lnv_featfont_gid_('0') && gid <= lnv_featfont_gid_('9')) {
            unsigned d = (unsigned)(gid - lnv_featfont_gid_('0'));
            adv = LNV_FEATFONT_DIGIT_ADV((int)d);
            lnv_featfont_digit_(&glyf, d, d == 1u ? (int16_t)-180 : (int16_t)40, d == 1u ? (int16_t)400 : (int16_t)(adv - 80));
        } else if (gid < LNV_FEATFONT_BASE_GLYPHS_) {
            uint32_t a = lnv_featfont_u32_(tab[T_LOCA] + 4u * (size_t)gid);
            uint32_t b = lnv_featfont_u32_(tab[T_LOCA] + 4u * (size_t)gid + 4u);
            lnv_sb_bytes(&glyf, tab[T_GLYF] + a, (size_t)(b - a));
            lnv_sb_bytes(&hmtx, tab[T_HMTX] + 4u * (size_t)gid, 4u);
            continue;
        } else if (gid < 512u) {
            adv = LNV_FEATFONT_TNUM_ADV;
            lnv_featfont_digit_(&glyf, (unsigned)(gid - 502u), gid == 503u ? (int16_t)-60 : (int16_t)80, 480);
        } else {
            LnvSynthPt pts[12];
            uint16_t ends[3];
            uint16_t n = 0u, nc = 0u, k, bars = gid == 514u ? 2u : (uint16_t)(gid - 511u);
            adv = gid == 512u ? LNV_FEATFONT_SS01_1_ADV : gid == 513u ? LNV_FEATFONT_SS01_2_ADV : LNV_FEATFONT_FI_ADV;
            /* A frame of upright bars with a line below: one bar for ss01=1, two for ss01=2 and "fi". */
            n = lnv_synth_add_box(pts, n, 40, 0, (int16_t)(adv - 40u), 80, 0);
            ends[nc++] = (uint16_t)(n - 1u);
            for (k = 0u; k < bars; ++k) {
                int16_t bx = (int16_t)(120 + 300 * (int)k);
                n = lnv_synth_add_box(pts, n, bx, 100, (int16_t)(bx + 100), gid == 514u ? 720 : 520, 0);
                ends[nc++] = (uint16_t)(n - 1u);
            }
            lnv_synth_emit_glyph(&glyf, pts, n, ends, nc);
        }
        lnv_sb_u16(&hmtx, adv);
        lnv_sb_s16(&hmtx, lsb);
    }
    lnv_sb_u32(&loca, (uint32_t)glyf.len);
    lnv_featfont_gsub_(&gsub);

    for (i = 0u; i < 10u; ++i) {
        if (i == T_GLYF) { copy[i] = glyf; continue; }
        if (i == T_HMTX) { copy[i] = hmtx; continue; }
        if (i == T_LOCA) { copy[i] = loca; continue; }
        lnv_sb_bytes(&copy[i], tab[i], len[i]);
    }
    memset(copy[T_HEAD].data + 8, 0, 4u);
    copy[T_HHEA].data[34] = (uint8_t)(LNV_FEATFONT_GLYPHS_ >> 8);
    copy[T_HHEA].data[35] = (uint8_t)(LNV_FEATFONT_GLYPHS_ & 0xFFu);
    copy[T_MAXP].data[4] = (uint8_t)(LNV_FEATFONT_GLYPHS_ >> 8);
    copy[T_MAXP].data[5] = (uint8_t)(LNV_FEATFONT_GLYPHS_ & 0xFFu);
    copy[T_MAXP].data[9] = 7u; /* contours of an 8 */

    /* "GSUB" sorts before the others. */
    lnv_sb_u32(&out, 0x00010000u);
    lnv_sb_u16(&out, 11u); lnv_sb_u16(&out, 128u); lnv_sb_u16(&out, 3u); lnv_sb_u16(&out, 48u);
    cur = 12u + 11u * 16u;
    for (i = 0u; i < 11u; ++i) {
        const LnvSynthBuf *t = i == 0u ? &gsub : &copy[i - 1u];
        offsets[i] = cur;
        if (i == T_HEAD + 1) head_off = cur;
        lnv_sb_bytes(&out, i == 0u ? (const void *)"GSUB" : (const void *)(base + 12u + (size_t)(i - 1u) * 16u), 4u);
        lnv_sb_u32(&out, lnv_synth_checksum(t->data, t->len));
        lnv_sb_u32(&out, offsets[i]);
        lnv_sb_u32(&out, (uint32_t)t->len);
        cur += (uint32_t)((t->len + 3u) & ~(size_t)3u);
    }
    for (i = 0u; i < 11u; ++i) {
        const LnvSynthBuf *t = i == 0u ? &gsub : &copy[i - 1u];
        lnv_sb_bytes(&out, t->data, t->len);
        lnv_sb_pad4(&out);
    }
    adj = 0xB1B0AFBAu - lnv_synth_checksum(out.data, out.len);
    out.data[head_off + 8u] = (uint8_t)(adj >> 24);
    out.data[head_off + 9u] = (uint8_t)((adj >> 16) & 0xFFu);
    out.data[head_off + 10u] = (uint8_t)((adj >> 8) & 0xFFu);
    out.data[head_off + 11u] = (uint8_t)(adj & 0xFFu);

    for (i = 0u; i < 10u; ++i) free(copy[i].data);
    free(gsub.data);
    free(base);
    *out_size = out.len;
    return out.data;
}

#endif
