/*
 * Deterministic multi-script synthetic TrueType font builder for Render2D + Text tests,
 * cross-OS Golden scenes, and 128 px outline-triangulation benchmarks.
 * SPDX-License-Identifier: MIT
 *
 * Covers ASCII/Latin, diacritics (incl. zero-width combining mark U+0301), Greek, Cyrillic,
 * Hebrew (RTL), Arabic (RTL), Devanagari, Thai, and CJK with distinct curved + multi-contour
 * outlines so every platform (Windows, Linux, macOS, Android) renders identical geometry.
 */
#ifndef LNV_TEST_SYNTH_FONT_H
#define LNV_TEST_SYNTH_FONT_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct LnvSynthBuf {
    uint8_t *data;
    size_t len;
    size_t cap;
} LnvSynthBuf;

static int lnv_sb_reserve(LnvSynthBuf *b, size_t add)
{
    if (b->len + add <= b->cap) return 1;
    {
        size_t ncap = b->cap ? b->cap * 2u : 4096u;
        uint8_t *p;
        while (ncap < b->len + add) ncap *= 2u;
        p = (uint8_t *)realloc(b->data, ncap);
        if (p == NULL) return 0;
        b->data = p;
        b->cap = ncap;
    }
    return 1;
}

static void lnv_sb_u8(LnvSynthBuf *b, uint8_t v)
{
    if (lnv_sb_reserve(b, 1u)) b->data[b->len++] = v;
}

static void lnv_sb_u16(LnvSynthBuf *b, uint16_t v)
{
    if (lnv_sb_reserve(b, 2u)) {
        b->data[b->len++] = (uint8_t)(v >> 8);
        b->data[b->len++] = (uint8_t)(v & 0xFFu);
    }
}

static void lnv_sb_s16(LnvSynthBuf *b, int16_t v) { lnv_sb_u16(b, (uint16_t)v); }

static void lnv_sb_u32(LnvSynthBuf *b, uint32_t v)
{
    if (lnv_sb_reserve(b, 4u)) {
        b->data[b->len++] = (uint8_t)((v >> 24) & 0xFFu);
        b->data[b->len++] = (uint8_t)((v >> 16) & 0xFFu);
        b->data[b->len++] = (uint8_t)((v >> 8) & 0xFFu);
        b->data[b->len++] = (uint8_t)(v & 0xFFu);
    }
}

static void lnv_sb_bytes(LnvSynthBuf *b, const void *p, size_t n)
{
    if (n > 0u && lnv_sb_reserve(b, n)) {
        memcpy(b->data + b->len, p, n);
        b->len += n;
    }
}

static void lnv_sb_pad4(LnvSynthBuf *b)
{
    while ((b->len & 3u) != 0u) lnv_sb_u8(b, 0u);
}

typedef struct LnvSynthPt {
    int16_t x;
    int16_t y;
    uint8_t on;
} LnvSynthPt;

/* Append one simple glyph with `n_contours` contours; contour k ends at `end_pts[k]`. */
static void lnv_synth_emit_glyph(LnvSynthBuf *glyf, const LnvSynthPt *pts, uint16_t n_pts,
                                 const uint16_t *end_pts, uint16_t n_contours)
{
    int16_t xmin = 0, ymin = 0, xmax = 0, ymax = 0;
    int16_t prev_x = 0, prev_y = 0;
    uint16_t i;

    if (n_pts == 0u || n_contours == 0u) return;
    xmin = xmax = pts[0].x;
    ymin = ymax = pts[0].y;
    for (i = 1u; i < n_pts; ++i) {
        if (pts[i].x < xmin) xmin = pts[i].x;
        if (pts[i].x > xmax) xmax = pts[i].x;
        if (pts[i].y < ymin) ymin = pts[i].y;
        if (pts[i].y > ymax) ymax = pts[i].y;
    }

    lnv_sb_s16(glyf, (int16_t)n_contours);
    lnv_sb_s16(glyf, xmin);
    lnv_sb_s16(glyf, ymin);
    lnv_sb_s16(glyf, xmax);
    lnv_sb_s16(glyf, ymax);
    for (i = 0u; i < n_contours; ++i) lnv_sb_u16(glyf, end_pts[i]);
    lnv_sb_u16(glyf, 0u); /* instructionLength */
    for (i = 0u; i < n_pts; ++i) lnv_sb_u8(glyf, pts[i].on ? 0x01u : 0x00u);
    for (i = 0u; i < n_pts; ++i) {
        lnv_sb_s16(glyf, (int16_t)(pts[i].x - prev_x));
        prev_x = pts[i].x;
    }
    for (i = 0u; i < n_pts; ++i) {
        lnv_sb_s16(glyf, (int16_t)(pts[i].y - prev_y));
        prev_y = pts[i].y;
    }
    lnv_sb_pad4(glyf);
}

/* Add a CW outer rounded-octagon/oval contour (8 on-curve + 8 off-curve quadratic control points). */
static uint16_t lnv_synth_add_oval(LnvSynthPt *dst, uint16_t idx, int16_t x0, int16_t y0,
                                   int16_t x1, int16_t y1, int ccw)
{
    int16_t xm = (int16_t)((x0 + x1) / 2);
    int16_t ym = (int16_t)((y0 + y1) / 2);
    /* CW in Y-up font space: top -> right -> bottom -> left */
    LnvSynthPt cw[8] = {
        { xm, y1, 1u }, { x1, y1, 0u },
        { x1, ym, 1u }, { x1, y0, 0u },
        { xm, y0, 1u }, { x0, y0, 0u },
        { x0, ym, 1u }, { x0, y1, 0u }
    };
    uint16_t i;
    for (i = 0u; i < 8u; ++i) {
        dst[idx + i] = ccw ? cw[(8u - i) & 7u] : cw[i];
    }
    return (uint16_t)(idx + 8u);
}

/* Add a CW or CCW axis-aligned rectangle contour (4 on-curve points). */
static uint16_t lnv_synth_add_box(LnvSynthPt *dst, uint16_t idx, int16_t x0, int16_t y0,
                                  int16_t x1, int16_t y1, int ccw)
{
    if (!ccw) {
        dst[idx + 0u].x = x0; dst[idx + 0u].y = y1; dst[idx + 0u].on = 1u;
        dst[idx + 1u].x = x1; dst[idx + 1u].y = y1; dst[idx + 1u].on = 1u;
        dst[idx + 2u].x = x1; dst[idx + 2u].y = y0; dst[idx + 2u].on = 1u;
        dst[idx + 3u].x = x0; dst[idx + 3u].y = y0; dst[idx + 3u].on = 1u;
    } else {
        dst[idx + 0u].x = x0; dst[idx + 0u].y = y0; dst[idx + 0u].on = 1u;
        dst[idx + 1u].x = x1; dst[idx + 1u].y = y0; dst[idx + 1u].on = 1u;
        dst[idx + 2u].x = x1; dst[idx + 2u].y = y1; dst[idx + 2u].on = 1u;
        dst[idx + 3u].x = x0; dst[idx + 3u].y = y1; dst[idx + 3u].on = 1u;
    }
    return (uint16_t)(idx + 4u);
}

/* Deterministic distinct geometry per glyph index:
 *  - gid 0: .notdef hollow frame
 *  - gid 1: space (empty)
 *  - gid 2: combining mark (zero-width accent chevron above cap height)
 *  - gid >= 3: varied curved multi-contour glyphs (ovals with holes, arches, diamonds, bars) */
static void lnv_synth_build_glyph(LnvSynthBuf *glyf, uint16_t gid, uint16_t *out_adv, int16_t *out_lsb)
{
    LnvSynthPt pts[32];
    uint16_t ends[4];
    uint16_t n = 0u, nc = 0u;

    if (gid == 0u) {
        n = lnv_synth_add_box(pts, n, 60, 0, 540, 720, 0);
        ends[nc++] = (uint16_t)(n - 1u);
        n = lnv_synth_add_box(pts, n, 140, 80, 460, 640, 1);
        ends[nc++] = (uint16_t)(n - 1u);
        lnv_synth_emit_glyph(glyf, pts, n, ends, nc);
        *out_adv = 600u; *out_lsb = 60;
        return;
    }
    if (gid == 1u) {
        *out_adv = 340u; *out_lsb = 0;
        return;
    }
    if (gid == 2u) {
        /* Zero-width combining acute accent placed above the previous glyph. */
        pts[0].x = -260; pts[0].y = 760; pts[0].on = 1u;
        pts[1].x = -120; pts[1].y = 880; pts[1].on = 1u;
        pts[2].x = -80;  pts[2].y = 830; pts[2].on = 1u;
        pts[3].x = -220; pts[3].y = 720; pts[3].on = 1u;
        ends[0] = 3u;
        lnv_synth_emit_glyph(glyf, pts, 4u, ends, 1u);
        *out_adv = 0u; *out_lsb = -260;
        return;
    }

    {
        uint32_t h = (uint32_t)gid * 2654435761u;
        uint32_t kind = h % 6u;
        int16_t w = (int16_t)(520 + (int16_t)((h >> 8) % 180u));
        int16_t top = (int16_t)(560 + (int16_t)((h >> 16) % 180u));
        int16_t bot = ((h >> 24) & 3u) == 0u ? -100 : 0;

        if (kind == 0u) {
            /* Curved ring (outer CW oval + inner CCW oval hole) — exercises quadratic curves + holes. */
            n = lnv_synth_add_oval(pts, n, 50, bot, (int16_t)(w - 50), top, 0);
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_oval(pts, n, 150, (int16_t)(bot + 100), (int16_t)(w - 150), (int16_t)(top - 100), 1);
            ends[nc++] = (uint16_t)(n - 1u);
        } else if (kind == 1u) {
            /* Left stem + curved bowl with inner hole (like B/P/R). */
            n = lnv_synth_add_box(pts, n, 50, bot, 150, top, 0);
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_oval(pts, n, 190, (int16_t)(bot + 160), (int16_t)(w - 40), top, 0);
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_oval(pts, n, 270, (int16_t)(bot + 240), (int16_t)(w - 120), (int16_t)(top - 80), 1);
            ends[nc++] = (uint16_t)(n - 1u);
        } else if (kind == 2u) {
            /* Curved A-frame / triangle arch with inner cutout. */
            int16_t xm = (int16_t)(w / 2);
            pts[n].x = 50;             pts[n].y = bot; pts[n].on = 1u; n++;
            pts[n].x = (int16_t)(xm - 60); pts[n].y = top; pts[n].on = 0u; n++;
            pts[n].x = xm;             pts[n].y = top; pts[n].on = 1u; n++;
            pts[n].x = (int16_t)(xm + 60); pts[n].y = top; pts[n].on = 0u; n++;
            pts[n].x = (int16_t)(w - 50);  pts[n].y = bot; pts[n].on = 1u; n++;
            pts[n].x = (int16_t)(w - 150); pts[n].y = bot; pts[n].on = 1u; n++;
            pts[n].x = xm;             pts[n].y = (int16_t)(top - 180); pts[n].on = 1u; n++;
            pts[n].x = 150;            pts[n].y = bot; pts[n].on = 1u; n++;
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_box(pts, n, 140, (int16_t)(bot + 150), (int16_t)(w - 140), (int16_t)(bot + 230), 0);
            ends[nc++] = (uint16_t)(n - 1u);
        } else if (kind == 3u) {
            /* CJK / ideograph-like multi-bar square with inner window + horizontal stroke. */
            n = lnv_synth_add_box(pts, n, 50, 40, (int16_t)(w - 50), top, 0);
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_box(pts, n, 140, 140, (int16_t)(w - 140), (int16_t)(top - 100), 1);
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_box(pts, n, 170, (int16_t)(top / 2 - 35), (int16_t)(w - 170), (int16_t)(top / 2 + 35), 0);
            ends[nc++] = (uint16_t)(n - 1u);
        } else if (kind == 4u) {
            /* Curved wave / S-ribbon (2 stacked ovals + horizontal connector). */
            int16_t ym = (int16_t)((bot + top) / 2);
            n = lnv_synth_add_oval(pts, n, 60, (int16_t)(ym - 40), (int16_t)(w - 60), top, 0);
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_oval(pts, n, 150, (int16_t)(ym + 40), (int16_t)(w - 150), (int16_t)(top - 80), 1);
            ends[nc++] = (uint16_t)(n - 1u);
            n = lnv_synth_add_box(pts, n, 60, bot, (int16_t)(w - 60), (int16_t)(bot + 110), 0);
            ends[nc++] = (uint16_t)(n - 1u);
        } else {
            /* Pillar + curved diamond crest. */
            int16_t xm = (int16_t)(w / 2);
            int16_t ym = (int16_t)((bot + top) / 2);
            n = lnv_synth_add_box(pts, n, (int16_t)(xm - 55), bot, (int16_t)(xm + 55), top, 0);
            ends[nc++] = (uint16_t)(n - 1u);
            pts[n].x = 40;             pts[n].y = ym;  pts[n].on = 1u; n++;
            pts[n].x = xm;             pts[n].y = top; pts[n].on = 0u; n++;
            pts[n].x = (int16_t)(w - 40); pts[n].y = ym;  pts[n].on = 1u; n++;
            pts[n].x = xm;             pts[n].y = bot; pts[n].on = 0u; n++;
            ends[nc++] = (uint16_t)(n - 1u);
        }
        lnv_synth_emit_glyph(glyf, pts, n, ends, nc);
        *out_adv = (uint16_t)(w + 40);
        *out_lsb = 40;
    }
}

static uint32_t lnv_synth_checksum(const uint8_t *data, size_t len)
{
    uint32_t sum = 0u;
    size_t i;
    for (i = 0u; i < len; i += 4u) {
        uint32_t w = 0u;
        if (i + 0u < len) w |= ((uint32_t)data[i + 0u]) << 24;
        if (i + 1u < len) w |= ((uint32_t)data[i + 1u]) << 16;
        if (i + 2u < len) w |= ((uint32_t)data[i + 2u]) << 8;
        if (i + 3u < len) w |= ((uint32_t)data[i + 3u]);
        sum += w;
    }
    return sum;
}

typedef struct LnvSynthRange {
    uint16_t start_cp;
    uint16_t end_cp;
    uint16_t base_gid;
} LnvSynthRange;

/* Build a complete deterministic multi-script TrueType font in memory. Caller frees with free(). */
static inline uint8_t *lnv_build_synth_multiscript_ttf(const char *family_name, size_t *out_size)
{
    /* Sorted non-overlapping BMP cmap ranges covering 8 scripts + combining mark. */
    static const LnvSynthRange kRanges[] = {
        { 0x0020u, 0x0020u, 1u },   /* Space */
        { 0x0021u, 0x007Eu, 3u },   /* ASCII printable (94 glyphs: 3..96) */
        { 0x00C0u, 0x00FFu, 97u },  /* Latin-1 accented (64 glyphs: 97..160) */
        { 0x0301u, 0x0301u, 2u },   /* Combining acute accent (zero-width) */
        { 0x0391u, 0x03C9u, 161u }, /* Greek (57 glyphs: 161..217) */
        { 0x0410u, 0x044Fu, 218u }, /* Cyrillic (64 glyphs: 218..281) */
        { 0x05D0u, 0x05EAu, 282u }, /* Hebrew RTL (27 glyphs: 282..308) */
        { 0x0621u, 0x064Au, 309u }, /* Arabic RTL (42 glyphs: 309..350) */
        { 0x0905u, 0x0939u, 351u }, /* Devanagari (53 glyphs: 351..403) */
        { 0x0E01u, 0x0E2Eu, 404u }, /* Thai (46 glyphs: 404..449) */
        { 0x4E00u, 0x4E2Fu, 450u }, /* CJK block sample (48 glyphs: 450..497) */
        { 0x6587u, 0x6587u, 498u }, /* 文 */
        { 0x672Cu, 0x672Cu, 499u }, /* 本 */
        { 0x77E2u, 0x77E2u, 500u }, /* 矢 */
        { 0x91CFu, 0x91CFu, 501u }, /* 量 */
    };
    const uint16_t num_glyphs = 502u;
    const uint16_t num_ranges = (uint16_t)(sizeof(kRanges) / sizeof(kRanges[0]));
    LnvSynthBuf t_os2 = {0}, t_cmap = {0}, t_glyf = {0}, t_head = {0}, t_hhea = {0};
    LnvSynthBuf t_hmtx = {0}, t_loca = {0}, t_maxp = {0}, t_name = {0}, t_post = {0};
    LnvSynthBuf out = {0};
    uint16_t gid, r;
    uint16_t max_adv = 600u;

    /* glyf + loca + hmtx */
    for (gid = 0u; gid < num_glyphs; ++gid) {
        uint16_t adv = 600u;
        int16_t lsb = 0;
        lnv_sb_u32(&t_loca, (uint32_t)t_glyf.len);
        lnv_synth_build_glyph(&t_glyf, gid, &adv, &lsb);
        if (adv > max_adv) max_adv = adv;
        lnv_sb_u16(&t_hmtx, adv);
        lnv_sb_s16(&t_hmtx, lsb);
    }
    lnv_sb_u32(&t_loca, (uint32_t)t_glyf.len);

    /* head (54 bytes) */
    lnv_sb_u32(&t_head, 0x00010000u);
    lnv_sb_u32(&t_head, 0x00010000u);
    lnv_sb_u32(&t_head, 0u);          /* checkSumAdjustment patched later */
    lnv_sb_u32(&t_head, 0x5F0F3CF5u); /* magicNumber */
    lnv_sb_u16(&t_head, 0x000Bu);
    lnv_sb_u16(&t_head, 1000u);       /* unitsPerEm */
    lnv_sb_u32(&t_head, 0u); lnv_sb_u32(&t_head, 0u);
    lnv_sb_u32(&t_head, 0u); lnv_sb_u32(&t_head, 0u);
    lnv_sb_s16(&t_head, -300); lnv_sb_s16(&t_head, -200);
    lnv_sb_s16(&t_head, 900);  lnv_sb_s16(&t_head, 900);
    lnv_sb_u16(&t_head, 0u);
    lnv_sb_u16(&t_head, 8u);
    lnv_sb_s16(&t_head, 2);
    lnv_sb_s16(&t_head, 1); /* indexToLocFormat = 32-bit */
    lnv_sb_s16(&t_head, 0);

    /* hhea (36 bytes) */
    lnv_sb_u32(&t_hhea, 0x00010000u);
    lnv_sb_s16(&t_hhea, 800);  /* ascent */
    lnv_sb_s16(&t_hhea, -200); /* descent */
    lnv_sb_s16(&t_hhea, 200);  /* lineGap */
    lnv_sb_u16(&t_hhea, max_adv);
    lnv_sb_s16(&t_hhea, -300); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 900);
    lnv_sb_s16(&t_hhea, 1); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0);
    lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0);
    lnv_sb_s16(&t_hhea, 0);
    lnv_sb_u16(&t_hhea, num_glyphs);

    /* maxp (32 bytes, v1.0) */
    lnv_sb_u32(&t_maxp, 0x00010000u);
    lnv_sb_u16(&t_maxp, num_glyphs);
    lnv_sb_u16(&t_maxp, 32u); /* maxPoints */
    lnv_sb_u16(&t_maxp, 4u);  /* maxContours */
    for (r = 0u; r < 11u; ++r) lnv_sb_u16(&t_maxp, 0u);

    /* OS/2 (v4, 96 bytes) */
    lnv_sb_u16(&t_os2, 4u);
    lnv_sb_s16(&t_os2, 600);
    lnv_sb_u16(&t_os2, 400u); /* usWeightClass */
    lnv_sb_u16(&t_os2, 5u);   /* usWidthClass */
    lnv_sb_u16(&t_os2, 0u);
    lnv_sb_s16(&t_os2, 650); lnv_sb_s16(&t_os2, 600); lnv_sb_s16(&t_os2, 0); lnv_sb_s16(&t_os2, 75);
    lnv_sb_s16(&t_os2, 650); lnv_sb_s16(&t_os2, 600); lnv_sb_s16(&t_os2, 0); lnv_sb_s16(&t_os2, 350);
    lnv_sb_s16(&t_os2, 50);  /* yStrikeoutSize */
    lnv_sb_s16(&t_os2, 280); /* yStrikeoutPosition */
    lnv_sb_s16(&t_os2, 0);
    for (r = 0u; r < 10u; ++r) lnv_sb_u8(&t_os2, 0u); /* panose */
    lnv_sb_u32(&t_os2, 0u); lnv_sb_u32(&t_os2, 0u); lnv_sb_u32(&t_os2, 0u); lnv_sb_u32(&t_os2, 0u);
    lnv_sb_bytes(&t_os2, "LNV ", 4u);
    lnv_sb_u16(&t_os2, 0x00C0u); /* REGULAR | USE_TYPO_METRICS */
    lnv_sb_u16(&t_os2, 0x0020u); lnv_sb_u16(&t_os2, 0x91CFu);
    lnv_sb_s16(&t_os2, 800); lnv_sb_s16(&t_os2, -200); lnv_sb_s16(&t_os2, 200);
    lnv_sb_u16(&t_os2, 800u); lnv_sb_u16(&t_os2, 200u);
    lnv_sb_u32(&t_os2, 1u); lnv_sb_u32(&t_os2, 0u);
    lnv_sb_s16(&t_os2, 500); lnv_sb_s16(&t_os2, 720);
    lnv_sb_u16(&t_os2, 0u); lnv_sb_u16(&t_os2, 0x0020u); lnv_sb_u16(&t_os2, 0u);

    /* post (v3.0, 32 bytes) */
    lnv_sb_u32(&t_post, 0x00030000u);
    lnv_sb_u32(&t_post, 0u);
    lnv_sb_s16(&t_post, -100); /* underlinePosition */
    lnv_sb_s16(&t_post, 55);   /* underlineThickness */
    lnv_sb_u32(&t_post, 0u);
    lnv_sb_u32(&t_post, 0u); lnv_sb_u32(&t_post, 0u); lnv_sb_u32(&t_post, 0u); lnv_sb_u32(&t_post, 0u);

    /* cmap (format 4, platform 3 encoding 1) */
    {
        uint16_t seg_count = (uint16_t)(num_ranges + 1u);
        uint16_t seg_x2 = (uint16_t)(seg_count * 2u);
        uint16_t search_range = 2u, entry_sel = 0u;
        uint16_t fmt4_len = (uint16_t)(16u + (uint16_t)seg_count * 8u);
        while ((uint16_t)(search_range * 2u) <= seg_x2) { search_range = (uint16_t)(search_range * 2u); entry_sel++; }
        lnv_sb_u16(&t_cmap, 0u);
        lnv_sb_u16(&t_cmap, 1u);
        lnv_sb_u16(&t_cmap, 3u); lnv_sb_u16(&t_cmap, 1u); lnv_sb_u32(&t_cmap, 12u);
        lnv_sb_u16(&t_cmap, 4u);
        lnv_sb_u16(&t_cmap, fmt4_len);
        lnv_sb_u16(&t_cmap, 0u);
        lnv_sb_u16(&t_cmap, seg_x2);
        lnv_sb_u16(&t_cmap, search_range);
        lnv_sb_u16(&t_cmap, entry_sel);
        lnv_sb_u16(&t_cmap, (uint16_t)(seg_x2 - search_range));
        for (r = 0u; r < num_ranges; ++r) lnv_sb_u16(&t_cmap, kRanges[r].end_cp);
        lnv_sb_u16(&t_cmap, 0xFFFFu);
        lnv_sb_u16(&t_cmap, 0u); /* reservedPad */
        for (r = 0u; r < num_ranges; ++r) lnv_sb_u16(&t_cmap, kRanges[r].start_cp);
        lnv_sb_u16(&t_cmap, 0xFFFFu);
        for (r = 0u; r < num_ranges; ++r) {
            int16_t delta = (int16_t)((int32_t)kRanges[r].base_gid - (int32_t)kRanges[r].start_cp);
            lnv_sb_s16(&t_cmap, delta);
        }
        lnv_sb_s16(&t_cmap, 1);
        for (r = 0u; r < seg_count; ++r) lnv_sb_u16(&t_cmap, 0u);
    }

    /* name (family name + "Regular", UTF-16BE platform 3 encoding 1) */
    {
        const char *sub = "Regular";
        size_t flen = strlen(family_name);
        size_t slen = strlen(sub);
        uint16_t fbytes = (uint16_t)(flen * 2u);
        uint16_t sbytes = (uint16_t)(slen * 2u);
        size_t k;
        lnv_sb_u16(&t_name, 0u);
        lnv_sb_u16(&t_name, 2u);
        lnv_sb_u16(&t_name, (uint16_t)(6u + 2u * 12u));
        lnv_sb_u16(&t_name, 3u); lnv_sb_u16(&t_name, 1u); lnv_sb_u16(&t_name, 0x0409u);
        lnv_sb_u16(&t_name, 1u); lnv_sb_u16(&t_name, fbytes); lnv_sb_u16(&t_name, 0u);
        lnv_sb_u16(&t_name, 3u); lnv_sb_u16(&t_name, 1u); lnv_sb_u16(&t_name, 0x0409u);
        lnv_sb_u16(&t_name, 2u); lnv_sb_u16(&t_name, sbytes); lnv_sb_u16(&t_name, fbytes);
        for (k = 0u; k < flen; ++k) { lnv_sb_u8(&t_name, 0u); lnv_sb_u8(&t_name, (uint8_t)family_name[k]); }
        for (k = 0u; k < slen; ++k) { lnv_sb_u8(&t_name, 0u); lnv_sb_u8(&t_name, (uint8_t)sub[k]); }
    }

    /* Assemble SFNT directory (10 tables sorted alphabetically by tag). */
    {
        struct { const char *tag; LnvSynthBuf *buf; } tbls[10] = {
            { "OS/2", &t_os2 },
            { "cmap", &t_cmap },
            { "glyf", &t_glyf },
            { "head", &t_head },
            { "hhea", &t_hhea },
            { "hmtx", &t_hmtx },
            { "loca", &t_loca },
            { "maxp", &t_maxp },
            { "name", &t_name },
            { "post", &t_post },
        };
        uint32_t offsets[10];
        uint32_t cur = 12u + 10u * 16u;
        size_t head_off = 0u;
        uint32_t total_cs, adj;
        uint32_t i;

        for (i = 0u; i < 10u; ++i) {
            offsets[i] = cur;
            if (strcmp(tbls[i].tag, "head") == 0) head_off = cur;
            cur += (uint32_t)((tbls[i].buf->len + 3u) & ~3u);
        }

        lnv_sb_u32(&out, 0x00010000u);
        lnv_sb_u16(&out, 10u);
        lnv_sb_u16(&out, 128u); /* searchRange = 8 * 16 */
        lnv_sb_u16(&out, 3u);   /* entrySelector = log2(8) */
        lnv_sb_u16(&out, 32u);  /* rangeShift = 10*16 - 128 */
        for (i = 0u; i < 10u; ++i) {
            lnv_sb_bytes(&out, tbls[i].tag, 4u);
            lnv_sb_u32(&out, lnv_synth_checksum(tbls[i].buf->data, tbls[i].buf->len));
            lnv_sb_u32(&out, offsets[i]);
            lnv_sb_u32(&out, (uint32_t)tbls[i].buf->len);
        }
        for (i = 0u; i < 10u; ++i) {
            lnv_sb_bytes(&out, tbls[i].buf->data, tbls[i].buf->len);
            lnv_sb_pad4(&out);
        }
        total_cs = lnv_synth_checksum(out.data, out.len);
        adj = 0xB1B0AFBAu - total_cs;
        out.data[head_off + 8u]  = (uint8_t)((adj >> 24) & 0xFFu);
        out.data[head_off + 9u]  = (uint8_t)((adj >> 16) & 0xFFu);
        out.data[head_off + 10u] = (uint8_t)((adj >> 8) & 0xFFu);
        out.data[head_off + 11u] = (uint8_t)(adj & 0xFFu);
    }

    free(t_os2.data); free(t_cmap.data); free(t_glyf.data); free(t_head.data); free(t_hhea.data);
    free(t_hmtx.data); free(t_loca.data); free(t_maxp.data); free(t_name.data); free(t_post.data);
    *out_size = out.len;
    return out.data;
}

/* Build a minimal synthetic TrueType font with configurable `post.underlineThickness` and an
 * optional high-vertex-count glyph on 'Z' (for testing thin dotted decorations and mesh cache
 * byte budget limits). Caller frees with free(). */
static inline uint8_t *lnv_build_synth_edge_ttf(const char *family_name, int16_t underline_thickness,
                                                uint16_t huge_z_verts, size_t *out_size)
{
    /* Glyphs: 0=.notdef, 1=space, 2..27='A'..'Z' */
    const uint16_t num_glyphs = 28u;
    LnvSynthBuf t_os2 = {0}, t_cmap = {0}, t_glyf = {0}, t_head = {0}, t_hhea = {0};
    LnvSynthBuf t_hmtx = {0}, t_loca = {0}, t_maxp = {0}, t_name = {0}, t_post = {0};
    LnvSynthBuf out = {0};
    uint16_t gid, r;
    uint16_t max_pts = 32u;

    if (huge_z_verts > max_pts) max_pts = huge_z_verts;

    for (gid = 0u; gid < num_glyphs; ++gid) {
        uint16_t adv = 600u;
        int16_t lsb = 40;
        lnv_sb_u32(&t_loca, (uint32_t)t_glyf.len);
        if (gid == 27u && huge_z_verts >= 64u) {
            /* Single CW convex polygon contour with `huge_z_verts` on-curve vertices. */
            LnvSynthPt *pts = (LnvSynthPt *)malloc((size_t)huge_z_verts * sizeof(LnvSynthPt));
            uint16_t end_pt = (uint16_t)(huge_z_verts - 1u);
            uint16_t k;
            if (pts != NULL) {
                for (k = 0u; k < huge_z_verts; ++k) {
                    /* CW in Y-up space: angle decreases from 2*pi to 0 */
                    double ang = -6.28318530717958647692 * (double)k / (double)huge_z_verts;
                    double rad = (k & 1u) ? 450.0 : 180.0;
                    pts[k].x = (int16_t)(460.0 + rad * cos(ang));
                    pts[k].y = (int16_t)(460.0 + rad * sin(ang));
                    pts[k].on = 1u;
                }
                lnv_synth_emit_glyph(&t_glyf, pts, huge_z_verts, &end_pt, 1u);
                free(pts);
            }
            adv = 860u;
            lsb = 60;
        } else {
            lnv_synth_build_glyph(&t_glyf, gid == 0u ? 0u : (gid == 1u ? 1u : (uint16_t)(gid + 3u)), &adv, &lsb);
        }
        lnv_sb_u16(&t_hmtx, adv);
        lnv_sb_s16(&t_hmtx, lsb);
    }
    lnv_sb_u32(&t_loca, (uint32_t)t_glyf.len);

    /* head */
    lnv_sb_u32(&t_head, 0x00010000u); lnv_sb_u32(&t_head, 0x00010000u);
    lnv_sb_u32(&t_head, 0u);          lnv_sb_u32(&t_head, 0x5F0F3CF5u);
    lnv_sb_u16(&t_head, 0x000Bu);     lnv_sb_u16(&t_head, 1000u);
    lnv_sb_u32(&t_head, 0u); lnv_sb_u32(&t_head, 0u); lnv_sb_u32(&t_head, 0u); lnv_sb_u32(&t_head, 0u);
    lnv_sb_s16(&t_head, -100); lnv_sb_s16(&t_head, -200); lnv_sb_s16(&t_head, 900); lnv_sb_s16(&t_head, 900);
    lnv_sb_u16(&t_head, 0u); lnv_sb_u16(&t_head, 8u); lnv_sb_s16(&t_head, 2);
    lnv_sb_s16(&t_head, 1);  lnv_sb_s16(&t_head, 0);

    /* hhea */
    lnv_sb_u32(&t_hhea, 0x00010000u);
    lnv_sb_s16(&t_hhea, 800); lnv_sb_s16(&t_hhea, -200); lnv_sb_s16(&t_hhea, 200);
    lnv_sb_u16(&t_hhea, 900u);
    lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 900);
    lnv_sb_s16(&t_hhea, 1); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0);
    lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0); lnv_sb_s16(&t_hhea, 0);
    lnv_sb_s16(&t_hhea, 0);
    lnv_sb_u16(&t_hhea, num_glyphs);

    /* maxp */
    lnv_sb_u32(&t_maxp, 0x00010000u);
    lnv_sb_u16(&t_maxp, num_glyphs);
    lnv_sb_u16(&t_maxp, max_pts);
    lnv_sb_u16(&t_maxp, 4u);
    for (r = 0u; r < 11u; ++r) lnv_sb_u16(&t_maxp, 0u);

    /* OS/2 */
    lnv_sb_u16(&t_os2, 4u); lnv_sb_s16(&t_os2, 600); lnv_sb_u16(&t_os2, 400u); lnv_sb_u16(&t_os2, 5u);
    lnv_sb_u16(&t_os2, 0u);
    lnv_sb_s16(&t_os2, 650); lnv_sb_s16(&t_os2, 600); lnv_sb_s16(&t_os2, 0); lnv_sb_s16(&t_os2, 75);
    lnv_sb_s16(&t_os2, 650); lnv_sb_s16(&t_os2, 600); lnv_sb_s16(&t_os2, 0); lnv_sb_s16(&t_os2, 350);
    lnv_sb_s16(&t_os2, underline_thickness); lnv_sb_s16(&t_os2, 280); lnv_sb_s16(&t_os2, 0);
    for (r = 0u; r < 10u; ++r) lnv_sb_u8(&t_os2, 0u);
    lnv_sb_u32(&t_os2, 0u); lnv_sb_u32(&t_os2, 0u); lnv_sb_u32(&t_os2, 0u); lnv_sb_u32(&t_os2, 0u);
    lnv_sb_bytes(&t_os2, "LNV ", 4u);
    lnv_sb_u16(&t_os2, 0x00C0u);
    lnv_sb_u16(&t_os2, 0x0020u); lnv_sb_u16(&t_os2, 0x005Au);
    lnv_sb_s16(&t_os2, 800); lnv_sb_s16(&t_os2, -200); lnv_sb_s16(&t_os2, 200);
    lnv_sb_u16(&t_os2, 800u); lnv_sb_u16(&t_os2, 200u);
    lnv_sb_u32(&t_os2, 1u); lnv_sb_u32(&t_os2, 0u);
    lnv_sb_s16(&t_os2, 500); lnv_sb_s16(&t_os2, 720);
    lnv_sb_u16(&t_os2, 0u); lnv_sb_u16(&t_os2, 0x0020u); lnv_sb_u16(&t_os2, 0u);

    /* post */
    lnv_sb_u32(&t_post, 0x00030000u); lnv_sb_u32(&t_post, 0u);
    lnv_sb_s16(&t_post, -100);
    lnv_sb_s16(&t_post, underline_thickness);
    lnv_sb_u32(&t_post, 0u);
    lnv_sb_u32(&t_post, 0u); lnv_sb_u32(&t_post, 0u); lnv_sb_u32(&t_post, 0u); lnv_sb_u32(&t_post, 0u);

    /* cmap: U+0020 -> 1, U+0041..U+005A ('A'..'Z') -> 2..27 */
    {
        static const LnvSynthRange kr[2] = { { 0x0020u, 0x0020u, 1u }, { 0x0041u, 0x005Au, 2u } };
        uint16_t seg_count = 3u;
        lnv_sb_u16(&t_cmap, 0u); lnv_sb_u16(&t_cmap, 1u);
        lnv_sb_u16(&t_cmap, 3u); lnv_sb_u16(&t_cmap, 1u); lnv_sb_u32(&t_cmap, 12u);
        lnv_sb_u16(&t_cmap, 4u); lnv_sb_u16(&t_cmap, (uint16_t)(16u + seg_count * 8u)); lnv_sb_u16(&t_cmap, 0u);
        lnv_sb_u16(&t_cmap, 6u); lnv_sb_u16(&t_cmap, 4u); lnv_sb_u16(&t_cmap, 1u); lnv_sb_u16(&t_cmap, 2u);
        lnv_sb_u16(&t_cmap, kr[0].end_cp); lnv_sb_u16(&t_cmap, kr[1].end_cp); lnv_sb_u16(&t_cmap, 0xFFFFu);
        lnv_sb_u16(&t_cmap, 0u);
        lnv_sb_u16(&t_cmap, kr[0].start_cp); lnv_sb_u16(&t_cmap, kr[1].start_cp); lnv_sb_u16(&t_cmap, 0xFFFFu);
        lnv_sb_s16(&t_cmap, (int16_t)((int32_t)kr[0].base_gid - (int32_t)kr[0].start_cp));
        lnv_sb_s16(&t_cmap, (int16_t)((int32_t)kr[1].base_gid - (int32_t)kr[1].start_cp));
        lnv_sb_s16(&t_cmap, 1);
        for (r = 0u; r < seg_count; ++r) lnv_sb_u16(&t_cmap, 0u);
    }

    /* name */
    {
        const char *sub = "Regular";
        size_t flen = strlen(family_name), slen = strlen(sub), k;
        uint16_t fbytes = (uint16_t)(flen * 2u), sbytes = (uint16_t)(slen * 2u);
        lnv_sb_u16(&t_name, 0u); lnv_sb_u16(&t_name, 2u); lnv_sb_u16(&t_name, 30u);
        lnv_sb_u16(&t_name, 3u); lnv_sb_u16(&t_name, 1u); lnv_sb_u16(&t_name, 0x0409u);
        lnv_sb_u16(&t_name, 1u); lnv_sb_u16(&t_name, fbytes); lnv_sb_u16(&t_name, 0u);
        lnv_sb_u16(&t_name, 3u); lnv_sb_u16(&t_name, 1u); lnv_sb_u16(&t_name, 0x0409u);
        lnv_sb_u16(&t_name, 2u); lnv_sb_u16(&t_name, sbytes); lnv_sb_u16(&t_name, fbytes);
        for (k = 0u; k < flen; ++k) { lnv_sb_u8(&t_name, 0u); lnv_sb_u8(&t_name, (uint8_t)family_name[k]); }
        for (k = 0u; k < slen; ++k) { lnv_sb_u8(&t_name, 0u); lnv_sb_u8(&t_name, (uint8_t)sub[k]); }
    }

    {
        struct { const char *tag; LnvSynthBuf *buf; } tbls[10] = {
            { "OS/2", &t_os2 }, { "cmap", &t_cmap }, { "glyf", &t_glyf }, { "head", &t_head },
            { "hhea", &t_hhea }, { "hmtx", &t_hmtx }, { "loca", &t_loca }, { "maxp", &t_maxp },
            { "name", &t_name }, { "post", &t_post },
        };
        uint32_t offsets[10], cur = 12u + 10u * 16u, i, total_cs, adj;
        size_t head_off = 0u;
        for (i = 0u; i < 10u; ++i) {
            offsets[i] = cur;
            if (strcmp(tbls[i].tag, "head") == 0) head_off = cur;
            cur += (uint32_t)((tbls[i].buf->len + 3u) & ~3u);
        }
        lnv_sb_u32(&out, 0x00010000u); lnv_sb_u16(&out, 10u);
        lnv_sb_u16(&out, 128u); lnv_sb_u16(&out, 3u); lnv_sb_u16(&out, 32u);
        for (i = 0u; i < 10u; ++i) {
            lnv_sb_bytes(&out, tbls[i].tag, 4u);
            lnv_sb_u32(&out, lnv_synth_checksum(tbls[i].buf->data, tbls[i].buf->len));
            lnv_sb_u32(&out, offsets[i]);
            lnv_sb_u32(&out, (uint32_t)tbls[i].buf->len);
        }
        for (i = 0u; i < 10u; ++i) {
            lnv_sb_bytes(&out, tbls[i].buf->data, tbls[i].buf->len);
            lnv_sb_pad4(&out);
        }
        total_cs = lnv_synth_checksum(out.data, out.len);
        adj = 0xB1B0AFBAu - total_cs;
        out.data[head_off + 8u]  = (uint8_t)((adj >> 24) & 0xFFu);
        out.data[head_off + 9u]  = (uint8_t)((adj >> 16) & 0xFFu);
        out.data[head_off + 10u] = (uint8_t)((adj >> 8) & 0xFFu);
        out.data[head_off + 11u] = (uint8_t)(adj & 0xFFu);
    }

    free(t_os2.data); free(t_cmap.data); free(t_glyf.data); free(t_head.data); free(t_hhea.data);
    free(t_hmtx.data); free(t_loca.data); free(t_maxp.data); free(t_name.data); free(t_post.data);
    *out_size = out.len;
    return out.data;
}

#endif /* LNV_TEST_SYNTH_FONT_H */
