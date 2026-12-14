/*
 * Procedural synthetic color TrueType (.ttf) builders for Text, Render2D, Golden and fuzz tests.
 * SPDX-License-Identifier: MIT
 *
 * Covers COLRv1 (all paints, 3 gradients x 3 extends, all transforms, all 28 composite modes,
 * ColrLayers, ColrGlyph, ClipBox, Var nodes, 0xFFFF fg), COLRv0, CBDT/CBLC & sbix (embedded
 * stored-deflate PNG), cycle/depth/paint-count/stop-count bombs, and Emoji-presentation pairs.
 * No third-party font files are checked into the repository; everything is generated on the fly.
 */
#ifndef LNV_TEST_COLOR_FONTS_H
#define LNV_TEST_COLOR_FONTS_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct TcfBuf_ {
    uint8_t *data;
    size_t len;
    size_t cap;
} TcfBuf_;

static inline void tcf_buf_free(TcfBuf_ *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0u;
}

static inline void tcf_buf_reserve(TcfBuf_ *b, size_t extra)
{
    size_t need = b->len + extra;
    size_t nc;
    uint8_t *nd;
    if (need <= b->cap) return;
    nc = b->cap == 0u ? 256u : b->cap;
    while (nc < need) nc *= 2u;
    nd = (uint8_t *)realloc(b->data, nc);
    if (nd == NULL) abort();
    b->data = nd;
    b->cap = nc;
}

static inline void tcf_bytes(TcfBuf_ *b, const void *src, size_t n)
{
    if (n == 0u) return;
    tcf_buf_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static inline void tcf_u8(TcfBuf_ *b, uint8_t v)
{
    tcf_buf_reserve(b, 1u);
    b->data[b->len++] = v;
}

static inline void tcf_u16(TcfBuf_ *b, uint16_t v)
{
    uint8_t d[2];
    d[0] = (uint8_t)(v >> 8);
    d[1] = (uint8_t)(v & 0xFFu);
    tcf_bytes(b, d, 2u);
}

static inline void tcf_i16(TcfBuf_ *b, int16_t v)
{
    tcf_u16(b, (uint16_t)v);
}

static inline void tcf_u24(TcfBuf_ *b, uint32_t v)
{
    uint8_t d[3];
    d[0] = (uint8_t)((v >> 16) & 0xFFu);
    d[1] = (uint8_t)((v >> 8) & 0xFFu);
    d[2] = (uint8_t)(v & 0xFFu);
    tcf_bytes(b, d, 3u);
}

static inline void tcf_u32(TcfBuf_ *b, uint32_t v)
{
    uint8_t d[4];
    d[0] = (uint8_t)(v >> 24);
    d[1] = (uint8_t)((v >> 16) & 0xFFu);
    d[2] = (uint8_t)((v >> 8) & 0xFFu);
    d[3] = (uint8_t)(v & 0xFFu);
    tcf_bytes(b, d, 4u);
}

static inline void tcf_i32(TcfBuf_ *b, int32_t v)
{
    tcf_u32(b, (uint32_t)v);
}

static inline void tcf_patch_u24(TcfBuf_ *b, size_t off, uint32_t v)
{
    b->data[off + 0u] = (uint8_t)((v >> 16) & 0xFFu);
    b->data[off + 1u] = (uint8_t)((v >> 8) & 0xFFu);
    b->data[off + 2u] = (uint8_t)(v & 0xFFu);
}

static inline void tcf_patch_u32(TcfBuf_ *b, size_t off, uint32_t v)
{
    b->data[off + 0u] = (uint8_t)(v >> 24);
    b->data[off + 1u] = (uint8_t)((v >> 16) & 0xFFu);
    b->data[off + 2u] = (uint8_t)((v >> 8) & 0xFFu);
    b->data[off + 3u] = (uint8_t)(v & 0xFFu);
}

static inline int16_t tcf_f2dot14(double v)
{
    long iv = lround(v * 16384.0);
    if (iv < -32768) iv = -32768;
    if (iv > 32767) iv = 32767;
    return (int16_t)iv;
}

static inline int32_t tcf_fixed(double v)
{
    return (int32_t)llround(v * 65536.0);
}

/* ---- Minimal valid RGBA8 PNG encoder using stored (uncompressed) DEFLATE blocks -------------- */

static inline uint32_t tcf_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int bit;
    for (i = 0u; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline uint32_t tcf_adler32(const uint8_t *data, size_t len)
{
    uint32_t s1 = 1u, s2 = 0u;
    size_t i;
    for (i = 0u; i < len; ++i) {
        s1 = (s1 + (uint32_t)data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

static inline void tcf_png_chunk(TcfBuf_ *out, const char type[4], const uint8_t *payload, size_t len)
{
    size_t start;
    uint32_t crc;
    tcf_u32(out, (uint32_t)len);
    start = out->len;
    tcf_bytes(out, type, 4u);
    if (len > 0u) tcf_bytes(out, payload, len);
    crc = tcf_crc32(out->data + start, 4u + len);
    tcf_u32(out, crc);
}

/* Build a valid RGBA8 (color type 6, bit depth 8) PNG in `out` from straight RGBA pixels. */
static inline void tcf_make_png_rgba(uint32_t w, uint32_t h, const uint8_t *rgba, TcfBuf_ *out)
{
    static const uint8_t sig[8] = {137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u};
    TcfBuf_ ihdr = {0};
    TcfBuf_ raw = {0};
    TcfBuf_ z = {0};
    uint32_t y;
    size_t pos = 0u;

    tcf_bytes(out, sig, 8u);

    tcf_u32(&ihdr, w);
    tcf_u32(&ihdr, h);
    tcf_u8(&ihdr, 8u); /* bit depth */
    tcf_u8(&ihdr, 6u); /* RGBA */
    tcf_u8(&ihdr, 0u);
    tcf_u8(&ihdr, 0u);
    tcf_u8(&ihdr, 0u);
    tcf_png_chunk(out, "IHDR", ihdr.data, ihdr.len);
    tcf_buf_free(&ihdr);

    for (y = 0u; y < h; ++y) {
        tcf_u8(&raw, 0u); /* filter None */
        tcf_bytes(&raw, rgba + (size_t)y * (size_t)w * 4u, (size_t)w * 4u);
    }

    /* zlib header (CMF=0x78, FLG=0x01: deflate 32K window, no dict, checksum valid) */
    tcf_u8(&z, 0x78u);
    tcf_u8(&z, 0x01u);
    while (pos < raw.len) {
        size_t chunk = raw.len - pos;
        bool is_last = true;
        uint16_t len16, nlen16;
        if (chunk > 65535u) {
            chunk = 65535u;
            is_last = false;
        }
        len16 = (uint16_t)chunk;
        nlen16 = (uint16_t)~len16;
        tcf_u8(&z, is_last ? 0x01u : 0x00u);
        tcf_u8(&z, (uint8_t)(len16 & 0xFFu));
        tcf_u8(&z, (uint8_t)(len16 >> 8));
        tcf_u8(&z, (uint8_t)(nlen16 & 0xFFu));
        tcf_u8(&z, (uint8_t)(nlen16 >> 8));
        tcf_bytes(&z, raw.data + pos, chunk);
        pos += chunk;
    }
    tcf_u32(&z, tcf_adler32(raw.data, raw.len));
    tcf_png_chunk(out, "IDAT", z.data, z.len);
    tcf_buf_free(&z);
    tcf_buf_free(&raw);

    tcf_png_chunk(out, "IEND", NULL, 0u);
}

/* ---- Generic SFNT assembler (sorts tables by tag & computes table checksums) ----------------- */

typedef struct TcfTable_ {
    char tag[4];
    const uint8_t *data;
    size_t len;
} TcfTable_;

static inline uint32_t tcf_sfnt_checksum(const uint8_t *data, size_t len)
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

static inline uint8_t *tcf_assemble_sfnt(const TcfTable_ *in_tables, uint16_t count, size_t *out_size)
{
    TcfTable_ sorted[24];
    uint16_t i, j;
    size_t total, pos;
    uint16_t search_range = 16u, entry_sel = 0u;
    uint8_t *buf;

    if (count == 0u || count > 24u) return NULL;
    memcpy(sorted, in_tables, (size_t)count * sizeof(TcfTable_));
    /* Sort ascending by 4-byte ASCII tag. */
    for (i = 1u; i < count; ++i) {
        TcfTable_ key = sorted[i];
        j = i;
        while (j > 0u && memcmp(sorted[j - 1u].tag, key.tag, 4u) > 0) {
            sorted[j] = sorted[j - 1u];
            --j;
        }
        sorted[j] = key;
    }

    while ((uint16_t)(search_range * 2u) <= (uint16_t)(count * 16u)) {
        search_range = (uint16_t)(search_range * 2u);
        entry_sel++;
    }

    total = 12u + (size_t)count * 16u;
    for (i = 0u; i < count; ++i) total += (sorted[i].len + 3u) & ~(size_t)3u;

    buf = (uint8_t *)calloc(total, 1u);
    if (buf == NULL) return NULL;

    /* Offset table */
    buf[0] = 0x00u; buf[1] = 0x01u; buf[2] = 0x00u; buf[3] = 0x00u;
    buf[4] = (uint8_t)(count >> 8); buf[5] = (uint8_t)(count & 0xFFu);
    buf[6] = (uint8_t)(search_range >> 8); buf[7] = (uint8_t)(search_range & 0xFFu);
    buf[8] = (uint8_t)(entry_sel >> 8); buf[9] = (uint8_t)(entry_sel & 0xFFu);
    {
        uint16_t rs = (uint16_t)(count * 16u - search_range);
        buf[10] = (uint8_t)(rs >> 8); buf[11] = (uint8_t)(rs & 0xFFu);
    }

    pos = 12u + (size_t)count * 16u;
    for (i = 0u; i < count; ++i) {
        uint8_t *rec = buf + 12u + (size_t)i * 16u;
        uint32_t csum = tcf_sfnt_checksum(sorted[i].data, sorted[i].len);
        memcpy(rec, sorted[i].tag, 4u);
        rec[4] = (uint8_t)(csum >> 24); rec[5] = (uint8_t)((csum >> 16) & 0xFFu);
        rec[6] = (uint8_t)((csum >> 8) & 0xFFu); rec[7] = (uint8_t)(csum & 0xFFu);
        rec[8] = (uint8_t)(pos >> 24); rec[9] = (uint8_t)((pos >> 16) & 0xFFu);
        rec[10] = (uint8_t)((pos >> 8) & 0xFFu); rec[11] = (uint8_t)(pos & 0xFFu);
        rec[12] = (uint8_t)(sorted[i].len >> 24); rec[13] = (uint8_t)((sorted[i].len >> 16) & 0xFFu);
        rec[14] = (uint8_t)((sorted[i].len >> 8) & 0xFFu); rec[15] = (uint8_t)(sorted[i].len & 0xFFu);
        if (sorted[i].len > 0u) memcpy(buf + pos, sorted[i].data, sorted[i].len);
        pos += (sorted[i].len + 3u) & ~(size_t)3u;
    }

    *out_size = total;
    return buf;
}

/* Append a simple 4-point clockwise rectangle contour [x0, x1] x [y0, y1] to `glyf`. */
static inline void tcf_append_rect_glyph(TcfBuf_ *glyf, int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
    int16_t xs[4], ys[4];
    int16_t prev_x = 0, prev_y = 0;
    int i;

    xs[0] = x0; ys[0] = y0;
    xs[1] = x0; ys[1] = y1;
    xs[2] = x1; ys[2] = y1;
    xs[3] = x1; ys[3] = y0;

    tcf_i16(glyf, 1); /* numberOfContours = 1 */
    tcf_i16(glyf, x0);
    tcf_i16(glyf, y0);
    tcf_i16(glyf, x1);
    tcf_i16(glyf, y1);
    tcf_u16(glyf, 3u); /* endPtsOfContours[0] = 3 */
    tcf_u16(glyf, 0u); /* instructionLength = 0 */
    for (i = 0; i < 4; ++i) tcf_u8(glyf, 0x01u); /* on-curve, 16-bit dx & dy */
    for (i = 0; i < 4; ++i) {
        tcf_i16(glyf, (int16_t)(xs[i] - prev_x));
        prev_x = xs[i];
    }
    for (i = 0; i < 4; ++i) {
        tcf_i16(glyf, (int16_t)(ys[i] - prev_y));
        prev_y = ys[i];
    }
    while ((glyf->len & 3u) != 0u) tcf_u8(glyf, 0u);
}

typedef struct TcfCmapPair_ {
    uint32_t cp;
    uint16_t gid;
} TcfCmapPair_;

/* Build cmap format 12 (supports both BMP and SMP emoji codepoints >= U+10000). */
static inline void tcf_build_cmap12(const TcfCmapPair_ *pairs, uint32_t count, TcfBuf_ *out)
{
    uint32_t i;
    /* Header: version(2) + numTables(2) + 1 encoding record(8) = 12 bytes */
    tcf_u16(out, 0u);
    tcf_u16(out, 1u);
    tcf_u16(out, 3u);  /* Windows */
    tcf_u16(out, 10u); /* Unicode full repertoire */
    tcf_u32(out, 12u);

    /* Format 12 subtable: 16B header + count * 12B groups (one group per sorted pair) */
    tcf_u16(out, 12u);
    tcf_u16(out, 0u);
    tcf_u32(out, 16u + count * 12u);
    tcf_u32(out, 0u);
    tcf_u32(out, count);
    for (i = 0u; i < count; ++i) {
        tcf_u32(out, pairs[i].cp);
        tcf_u32(out, pairs[i].cp);
        tcf_u32(out, (uint32_t)pairs[i].gid);
    }
}

/* Build standard base tables shared by all synthetic color fonts (upem=1000, long loca). */
typedef struct TcfBaseTables_ {
    TcfBuf_ head, hhea, maxp, os2, hmtx, name, post, cmap, glyf, loca;
} TcfBaseTables_;

static inline void tcf_base_free(TcfBaseTables_ *bt)
{
    tcf_buf_free(&bt->head);
    tcf_buf_free(&bt->hhea);
    tcf_buf_free(&bt->maxp);
    tcf_buf_free(&bt->os2);
    tcf_buf_free(&bt->hmtx);
    tcf_buf_free(&bt->name);
    tcf_buf_free(&bt->post);
    tcf_buf_free(&bt->cmap);
    tcf_buf_free(&bt->glyf);
    tcf_buf_free(&bt->loca);
}

static inline void tcf_build_base(const char *family, uint16_t num_glyphs, const TcfCmapPair_ *cmap_pairs,
                                  uint32_t cmap_count, bool make_rect_glyphs, TcfBaseTables_ *bt)
{
    uint16_t g;
    size_t flen = strlen(family);
    size_t i;
    memset(bt, 0, sizeof(*bt));

    /* head (54 bytes, upem=1000, indexToLocFormat=1 long) */
    tcf_u32(&bt->head, 0x00010000u);
    tcf_u32(&bt->head, 0x00010000u);
    tcf_u32(&bt->head, 0u);
    tcf_u32(&bt->head, 0x5F0F3CF5u);
    tcf_u16(&bt->head, 0x000Bu);
    tcf_u16(&bt->head, 1000u);
    for (i = 0u; i < 16u; ++i) tcf_u8(&bt->head, 0u);
    tcf_i16(&bt->head, 0);
    tcf_i16(&bt->head, -200);
    tcf_i16(&bt->head, 1000);
    tcf_i16(&bt->head, 1000);
    tcf_u16(&bt->head, 0u);
    tcf_u16(&bt->head, 8u);
    tcf_i16(&bt->head, 2);
    tcf_i16(&bt->head, 1); /* long loca */
    tcf_i16(&bt->head, 0);

    /* hhea (36 bytes) */
    tcf_u32(&bt->hhea, 0x00010000u);
    tcf_i16(&bt->hhea, 800);
    tcf_i16(&bt->hhea, -200);
    tcf_i16(&bt->hhea, 0);
    tcf_u16(&bt->hhea, 1000u);
    for (i = 0u; i < 22u; ++i) tcf_u8(&bt->hhea, 0u);
    tcf_u16(&bt->hhea, num_glyphs);

    /* maxp (32 bytes) */
    tcf_u32(&bt->maxp, 0x00010000u);
    tcf_u16(&bt->maxp, num_glyphs);
    tcf_u16(&bt->maxp, 16u); /* maxPoints */
    tcf_u16(&bt->maxp, 4u);  /* maxContours */
    for (i = 0u; i < 22u; ++i) tcf_u8(&bt->maxp, 0u);

    /* OS/2 (96 bytes) */
    {
        uint8_t zeros[96];
        memset(zeros, 0, sizeof(zeros));
        tcf_bytes(&bt->os2, zeros, sizeof(zeros));
        bt->os2.data[1] = 4u; /* version 4 */
        bt->os2.data[2] = 0x03u; bt->os2.data[3] = 0xE8u; /* avgCharWidth 1000 */
        bt->os2.data[4] = 0x01u; bt->os2.data[5] = 0x90u; /* weight 400 */
        bt->os2.data[7] = 5u; /* width normal */
        bt->os2.data[63] = 0x40u; /* REGULAR */
        bt->os2.data[68] = 0x03u; bt->os2.data[69] = 0x20u; /* typoAsc 800 */
        bt->os2.data[70] = 0xFFu; bt->os2.data[71] = 0x38u; /* typoDesc -200 */
        bt->os2.data[74] = 0x03u; bt->os2.data[75] = 0x20u; /* winAsc 800 */
        bt->os2.data[76] = 0x00u; bt->os2.data[77] = 0xC8u; /* winDesc 200 */
        bt->os2.data[86] = 0x01u; bt->os2.data[87] = 0xF4u; /* xHeight 500 */
        bt->os2.data[88] = 0x02u; bt->os2.data[89] = 0xD0u; /* capHeight 720 */
    }

    /* hmtx */
    for (g = 0u; g < num_glyphs; ++g) {
        tcf_u16(&bt->hmtx, 1000u);
        tcf_i16(&bt->hmtx, 0);
    }

    /* name (family ID 1, Windows UTF-16BE en-US) */
    if (flen > 60u) flen = 60u;
    tcf_u16(&bt->name, 0u);
    tcf_u16(&bt->name, 1u);
    tcf_u16(&bt->name, 18u);
    tcf_u16(&bt->name, 3u);
    tcf_u16(&bt->name, 1u);
    tcf_u16(&bt->name, 0x0409u);
    tcf_u16(&bt->name, 1u);
    tcf_u16(&bt->name, (uint16_t)(flen * 2u));
    tcf_u16(&bt->name, 0u);
    for (i = 0u; i < flen; ++i) tcf_u16(&bt->name, (uint16_t)(unsigned char)family[i]);

    /* post (32 bytes, format 3.0) */
    tcf_u32(&bt->post, 0x00030000u);
    tcf_u32(&bt->post, 0u);
    tcf_i16(&bt->post, -100);
    tcf_i16(&bt->post, 50);
    for (i = 0u; i < 20u; ++i) tcf_u8(&bt->post, 0u);

    /* cmap format 12 */
    tcf_build_cmap12(cmap_pairs, cmap_count, &bt->cmap);

    /* glyf + loca (long offsets) */
    for (g = 0u; g < num_glyphs; ++g) {
        tcf_u32(&bt->loca, (uint32_t)bt->glyf.len);
        if (make_rect_glyphs) {
            if (g == 0u) {
                tcf_append_rect_glyph(&bt->glyf, 100, 0, 900, 800);
            } else {
                /* Full 1000x1000 square [0..1000] x [0..1000] so interior pixel checks are clean. */
                tcf_append_rect_glyph(&bt->glyf, 0, 0, 1000, 1000);
            }
        }
    }
    tcf_u32(&bt->loca, (uint32_t)bt->glyf.len);
    if (bt->glyf.len == 0u) tcf_u32(&bt->glyf, 0u);
}

/* Helper to emit CPAL v0 with 2 palettes of `n_entries` RGBA colors (converted to BGRA). */
static inline void tcf_build_cpal(const uint8_t (*pal0)[4], const uint8_t (*pal1)[4], uint16_t n_entries, TcfBuf_ *cpal)
{
    uint16_t num_pal = pal1 != NULL ? 2u : 1u;
    uint16_t i;
    tcf_u16(cpal, 0u); /* version 0 */
    tcf_u16(cpal, n_entries);
    tcf_u16(cpal, num_pal);
    tcf_u16(cpal, (uint16_t)(n_entries * num_pal));
    tcf_u32(cpal, (uint32_t)(12u + 2u * num_pal));
    tcf_u16(cpal, 0u);
    if (pal1 != NULL) tcf_u16(cpal, n_entries);
    for (i = 0u; i < n_entries; ++i) {
        tcf_u8(cpal, pal0[i][2]); tcf_u8(cpal, pal0[i][1]); tcf_u8(cpal, pal0[i][0]); tcf_u8(cpal, pal0[i][3]);
    }
    if (pal1 != NULL) {
        for (i = 0u; i < n_entries; ++i) {
            tcf_u8(cpal, pal1[i][2]); tcf_u8(cpal, pal1[i][1]); tcf_u8(cpal, pal1[i][0]); tcf_u8(cpal, pal1[i][3]);
        }
    }
}

/* ---- 1. Comprehensive COLRv1 test font ------------------------------------------------------- */
/*
 * Glyph IDs (upem = 1000, outline = [0, 1000] x [0, 1000]):
 *   1  ('S', 0x53): Solid palette[0] (red)
 *   2  ('F', 0x46): Solid foreground 0xFFFF (USES_FOREGROUND)
 *   3  ('L', 0x4C): LinearGradient PAD (3 stops)
 *   4  ('M', 0x4D): LinearGradient REPEAT
 *   5  ('N', 0x4E): LinearGradient REFLECT
 *   6  ('R', 0x52): RadialGradient PAD (2 circles)
 *   7  ('Q', 0x51): RadialGradient REPEAT
 *   8  ('P', 0x50): RadialGradient REFLECT
 *   9  ('W', 0x57): SweepGradient PAD (45..225 deg, exercises gap bisection)
 *   10 ('V', 0x56): SweepGradient REPEAT
 *   11 ('U', 0x55): SweepGradient REFLECT
 *   12 ('T', 0x54): Transforms showcase (Transform, Translate, Scale/Center/Uniform, Rotate/Center, Skew/Center)
 *   13 ('G', 0x47): PaintColrGlyph(1) + PaintColrLayers overlay (with ClipBox [0,0,1000,1000])
 *   14..41 (U+E000..U+E01B): All 28 PaintComposite modes (0..27) of src=palette[3] over backdrop=palette[4]
 *   42 ('X', 0x58): Plain monochrome glyph (no COLR entry -> COLOR falls back to GRAY A8)
 */
enum {
    TCF_V1_GID_SOLID = 1,
    TCF_V1_GID_FG = 2,
    TCF_V1_GID_LIN_PAD = 3,
    TCF_V1_GID_LIN_REP = 4,
    TCF_V1_GID_LIN_REF = 5,
    TCF_V1_GID_RAD_PAD = 6,
    TCF_V1_GID_RAD_REP = 7,
    TCF_V1_GID_RAD_REF = 8,
    TCF_V1_GID_SWP_PAD = 9,
    TCF_V1_GID_SWP_REP = 10,
    TCF_V1_GID_SWP_REF = 11,
    TCF_V1_GID_TRANSFORMS = 12,
    TCF_V1_GID_COLR_GLYPH = 13,
    TCF_V1_GID_COMP_BASE = 14, /* 14..41 = composite modes 0..27 */
    TCF_V1_GID_MONO = 42,
    TCF_V1_NUM_GLYPHS = 43
};

static inline void tcf_emit_3stop_colorline(TcfBuf_ *b, uint8_t extend, double t0, double t1, double t2,
                                            uint16_t c0, uint16_t c1, uint16_t c2)
{
    tcf_u8(b, extend);
    tcf_u16(b, 3u);
    tcf_i16(b, tcf_f2dot14(t0)); tcf_u16(b, c0); tcf_i16(b, tcf_f2dot14(1.0));
    tcf_i16(b, tcf_f2dot14(t1)); tcf_u16(b, c1); tcf_i16(b, tcf_f2dot14(1.0));
    tcf_i16(b, tcf_f2dot14(t2)); tcf_u16(b, c2); tcf_i16(b, tcf_f2dot14(1.0));
}

static inline uint8_t *lnv_build_synth_colrv1_ttf(const char *family, size_t *out_size)
{
    /* Palette 0 (RGBA straight):
     *   0: opaque red   (240,  40,  40, 255)
     *   1: opaque green ( 40, 220,  60, 255)
     *   2: opaque blue  ( 30,  90, 240, 255)
     *   3: composite src  (220,  90,  40, 204) ~ 0.8 alpha
     *   4: composite back ( 40, 140, 210, 178) ~ 0.7 alpha
     *   5: semi-transp gold (250, 210, 40, 128) */
    static const uint8_t pal0[6][4] = {
        {240u, 40u, 40u, 255u},   {40u, 220u, 60u, 255u},   {30u, 90u, 240u, 255u},
        {220u, 90u, 40u, 204u},   {40u, 140u, 210u, 178u},  {250u, 210u, 40u, 128u},
    };
    /* Palette 1 swaps primary colors so palette selection is visibly distinguishable. */
    static const uint8_t pal1[6][4] = {
        {30u, 180u, 230u, 255u},  {230u, 120u, 30u, 255u},  {180u, 40u, 220u, 255u},
        {220u, 90u, 40u, 204u},   {40u, 140u, 210u, 178u},  {250u, 210u, 40u, 128u},
    };

    TcfCmapPair_ pairs[42];
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0};
    TcfTable_ tbls[12];
    uint8_t *ttf;
    uint32_t i;
    size_t bgl_off, ll_off, cl_off;
    size_t bgl_rec_patch[41];
    size_t ll_patch[11];

    /* Sorted ascending by codepoint for cmap format 12. */
    pairs[0].cp = 'F'; pairs[0].gid = TCF_V1_GID_FG;
    pairs[1].cp = 'G'; pairs[1].gid = TCF_V1_GID_COLR_GLYPH;
    pairs[2].cp = 'L'; pairs[2].gid = TCF_V1_GID_LIN_PAD;
    pairs[3].cp = 'M'; pairs[3].gid = TCF_V1_GID_LIN_REP;
    pairs[4].cp = 'N'; pairs[4].gid = TCF_V1_GID_LIN_REF;
    pairs[5].cp = 'P'; pairs[5].gid = TCF_V1_GID_RAD_REF;
    pairs[6].cp = 'Q'; pairs[6].gid = TCF_V1_GID_RAD_REP;
    pairs[7].cp = 'R'; pairs[7].gid = TCF_V1_GID_RAD_PAD;
    pairs[8].cp = 'S'; pairs[8].gid = TCF_V1_GID_SOLID;
    pairs[9].cp = 'T'; pairs[9].gid = TCF_V1_GID_TRANSFORMS;
    pairs[10].cp = 'U'; pairs[10].gid = TCF_V1_GID_SWP_REF;
    pairs[11].cp = 'V'; pairs[11].gid = TCF_V1_GID_SWP_REP;
    pairs[12].cp = 'W'; pairs[12].gid = TCF_V1_GID_SWP_PAD;
    pairs[13].cp = 'X'; pairs[13].gid = TCF_V1_GID_MONO;
    for (i = 0u; i < 28u; ++i) {
        pairs[14u + i].cp = 0xE000u + i;
        pairs[14u + i].gid = (uint16_t)(TCF_V1_GID_COMP_BASE + i);
    }

    tcf_build_base(family != NULL ? family : "SynthCOLRv1", TCF_V1_NUM_GLYPHS, pairs, 42u, true, &bt);
    tcf_build_cpal(pal0, pal1, 6u, &cpal);

    /* COLR v1 header (34 bytes) */
    tcf_u16(&colr, 1u); /* version 1 */
    tcf_u16(&colr, 0u); tcf_u32(&colr, 0u); tcf_u32(&colr, 0u); tcf_u16(&colr, 0u); /* v0 empty */
    tcf_u32(&colr, 0u); /* [14] baseGlyphListOffset */
    tcf_u32(&colr, 0u); /* [18] layerListOffset */
    tcf_u32(&colr, 0u); /* [22] clipListOffset */
    tcf_u32(&colr, 0u); /* [26] varIdxMapOffset */
    tcf_u32(&colr, 0u); /* [30] itemVariationStoreOffset */

    /* BaseGlyphList for glyphs 1..41 (41 entries, sorted ascending) */
    bgl_off = colr.len;
    tcf_patch_u32(&colr, 14u, (uint32_t)bgl_off);
    tcf_u32(&colr, 41u);
    for (i = 0u; i < 41u; ++i) {
        tcf_u16(&colr, (uint16_t)(1u + i));
        bgl_rec_patch[i] = colr.len;
        tcf_u32(&colr, 0u);
    }

    /* LayerList: 9 transform layers (0..8) for glyph 12 + 2 layers (9..10) for glyph 13 = 11 entries */
    ll_off = colr.len;
    tcf_patch_u32(&colr, 18u, (uint32_t)ll_off);
    tcf_u32(&colr, 11u);
    for (i = 0u; i < 11u; ++i) {
        ll_patch[i] = colr.len;
        tcf_u32(&colr, 0u);
    }

    /* GID 1: PaintGlyph(1) -> PaintSolid(pal[0], alpha=1) */
    tcf_patch_u32(&colr, bgl_rec_patch[0], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(1.0));

    /* GID 2: PaintGlyph(2) -> PaintSolid(0xFFFF foreground, alpha=1) */
    tcf_patch_u32(&colr, bgl_rec_patch[1], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 2u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 0xFFFFu); tcf_i16(&colr, tcf_f2dot14(1.0));

    /* GIDs 3, 4, 5: LinearGradient PAD / REPEAT / REFLECT (p0=(250,0), p1=(750,0), p2=(250,500)) */
    for (i = 0u; i < 3u; ++i) {
        tcf_patch_u32(&colr, bgl_rec_patch[2u + i], (uint32_t)(colr.len - bgl_off));
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, (uint16_t)(3u + i));
        tcf_u8(&colr, 4u);  tcf_u24(&colr, 16u);
        tcf_i16(&colr, 250); tcf_i16(&colr, 0);
        tcf_i16(&colr, 750); tcf_i16(&colr, 0);
        tcf_i16(&colr, 250); tcf_i16(&colr, 500);
        tcf_emit_3stop_colorline(&colr, (uint8_t)i, 0.0, 0.5, 1.0, 0u, 5u, 2u);
    }

    /* GIDs 6, 7, 8: RadialGradient PAD / REPEAT / REFLECT (c0=(450,500), r0=50, c1=(550,500), r1=350) */
    for (i = 0u; i < 3u; ++i) {
        tcf_patch_u32(&colr, bgl_rec_patch[5u + i], (uint32_t)(colr.len - bgl_off));
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, (uint16_t)(6u + i));
        tcf_u8(&colr, 6u);  tcf_u24(&colr, 16u);
        tcf_i16(&colr, 450); tcf_i16(&colr, 500); tcf_u16(&colr, 50u);
        tcf_i16(&colr, 550); tcf_i16(&colr, 500); tcf_u16(&colr, 350u);
        tcf_emit_3stop_colorline(&colr, (uint8_t)i, 0.0, 0.5, 1.0, 0u, 1u, 2u);
    }

    /* GIDs 9, 10, 11: SweepGradient PAD / REPEAT / REFLECT (center=(500,500), 45..225 deg -> f2dot14 -0.75..+0.25) */
    for (i = 0u; i < 3u; ++i) {
        tcf_patch_u32(&colr, bgl_rec_patch[8u + i], (uint32_t)(colr.len - bgl_off));
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, (uint16_t)(9u + i));
        tcf_u8(&colr, 8u);  tcf_u24(&colr, 12u);
        tcf_i16(&colr, 500); tcf_i16(&colr, 500);
        tcf_i16(&colr, tcf_f2dot14(-0.75)); /* (-0.75 + 1) * 180 = 45 deg */
        tcf_i16(&colr, tcf_f2dot14(0.25));  /* (+0.25 + 1) * 180 = 225 deg */
        tcf_emit_3stop_colorline(&colr, (uint8_t)i, 0.0, 0.5, 1.0, 0u, 1u, 2u);
    }

    /* GID 12: PaintColrLayers (9 layers, indices 0..8) exercising every COLRv1 transform format! */
    tcf_patch_u32(&colr, bgl_rec_patch[11], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 1u); tcf_u8(&colr, 9u); tcf_u32(&colr, 0u);

    /* Layer 0: PaintTransform (format 12) */
    {
        size_t p_start = colr.len;
        tcf_patch_u32(&colr, ll_patch[0], (uint32_t)(p_start - ll_off));
        tcf_u8(&colr, 12u); tcf_u24(&colr, 31u); tcf_u24(&colr, 7u);
        /* Affine2x3 (24B): xx, yx, xy, yy, dx, dy */
        tcf_i32(&colr, tcf_fixed(0.25)); tcf_i32(&colr, 0);
        tcf_i32(&colr, 0); tcf_i32(&colr, tcf_fixed(0.25));
        tcf_i32(&colr, tcf_fixed(50.0)); tcf_i32(&colr, tcf_fixed(50.0));
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
        tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(1.0));
    }
    /* Layer 1: PaintTranslate (14) + PaintScale (16) */
    tcf_patch_u32(&colr, ll_patch[1], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 14u); tcf_u24(&colr, 8u); tcf_i16(&colr, 350); tcf_i16(&colr, 50);
    tcf_u8(&colr, 16u); tcf_u24(&colr, 8u); tcf_i16(&colr, tcf_f2dot14(0.25)); tcf_i16(&colr, tcf_f2dot14(0.2));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 1u); tcf_i16(&colr, tcf_f2dot14(1.0));
    /* Layer 2: PaintScaleAroundCenter (18) */
    tcf_patch_u32(&colr, ll_patch[2], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 18u); tcf_u24(&colr, 12u); tcf_i16(&colr, tcf_f2dot14(0.2)); tcf_i16(&colr, tcf_f2dot14(0.25));
    tcf_i16(&colr, 800); tcf_i16(&colr, 200);
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 2u); tcf_i16(&colr, tcf_f2dot14(1.0));
    /* Layer 3: PaintScaleUniform (20) */
    tcf_patch_u32(&colr, ll_patch[3], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 20u); tcf_u24(&colr, 6u); tcf_i16(&colr, tcf_f2dot14(0.18));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 3u); tcf_i16(&colr, tcf_f2dot14(1.0));
    /* Layer 4: PaintScaleUniformAroundCenter (22) */
    tcf_patch_u32(&colr, ll_patch[4], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 22u); tcf_u24(&colr, 10u); tcf_i16(&colr, tcf_f2dot14(0.2)); tcf_i16(&colr, 500); tcf_i16(&colr, 500);
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 4u); tcf_i16(&colr, tcf_f2dot14(1.0));
    /* Layer 5: PaintRotate (24) around origin */
    tcf_patch_u32(&colr, ll_patch[5], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 24u); tcf_u24(&colr, 6u); tcf_i16(&colr, tcf_f2dot14(0.1));
    tcf_u8(&colr, 20u); tcf_u24(&colr, 6u); tcf_i16(&colr, tcf_f2dot14(0.15));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 5u); tcf_i16(&colr, tcf_f2dot14(1.0));
    /* Layer 6: PaintRotateAroundCenter (26) */
    tcf_patch_u32(&colr, ll_patch[6], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 26u); tcf_u24(&colr, 10u); tcf_i16(&colr, tcf_f2dot14(0.25)); tcf_i16(&colr, 500); tcf_i16(&colr, 500);
    tcf_u8(&colr, 22u); tcf_u24(&colr, 10u); tcf_i16(&colr, tcf_f2dot14(0.22)); tcf_i16(&colr, 500); tcf_i16(&colr, 500);
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(0.75));
    /* Layer 7: PaintSkew (28) */
    tcf_patch_u32(&colr, ll_patch[7], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 28u); tcf_u24(&colr, 8u); tcf_i16(&colr, tcf_f2dot14(0.08)); tcf_i16(&colr, tcf_f2dot14(0.05));
    tcf_u8(&colr, 20u); tcf_u24(&colr, 6u); tcf_i16(&colr, tcf_f2dot14(0.18));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 1u); tcf_i16(&colr, tcf_f2dot14(0.8));
    /* Layer 8: PaintSkewAroundCenter (30) */
    tcf_patch_u32(&colr, ll_patch[8], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 30u); tcf_u24(&colr, 12u); tcf_i16(&colr, tcf_f2dot14(-0.1)); tcf_i16(&colr, tcf_f2dot14(0.06));
    tcf_i16(&colr, 700); tcf_i16(&colr, 700);
    tcf_u8(&colr, 22u); tcf_u24(&colr, 10u); tcf_i16(&colr, tcf_f2dot14(0.2)); tcf_i16(&colr, 700); tcf_i16(&colr, 700);
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 2u); tcf_i16(&colr, tcf_f2dot14(0.9));

    /* GID 13: PaintColrLayers(2, first=9): layer 9 = PaintColrGlyph(1), layer 10 = scaled green center square */
    tcf_patch_u32(&colr, bgl_rec_patch[12], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 1u); tcf_u8(&colr, 2u); tcf_u32(&colr, 9u);
    tcf_patch_u32(&colr, ll_patch[9], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 11u); tcf_u16(&colr, 1u); /* PaintColrGlyph(1) */
    tcf_patch_u32(&colr, ll_patch[10], (uint32_t)(colr.len - ll_off));
    tcf_u8(&colr, 22u); tcf_u24(&colr, 10u); tcf_i16(&colr, tcf_f2dot14(0.5)); tcf_i16(&colr, 500); tcf_i16(&colr, 500);
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 1u); tcf_i16(&colr, tcf_f2dot14(1.0));

    /* GIDs 14..41: All 28 PaintComposite modes (0..27) of src=pal[3] over backdrop=pal[4] */
    for (i = 0u; i < 28u; ++i) {
        tcf_patch_u32(&colr, bgl_rec_patch[13u + i], (uint32_t)(colr.len - bgl_off));
        /* PaintComposite (8B): format(1)=32, srcOff(3)=8, mode(1)=i, backOff(3)=19 */
        tcf_u8(&colr, 32u); tcf_u24(&colr, 8u); tcf_u8(&colr, (uint8_t)i); tcf_u24(&colr, 19u);
        /* src (11B): PaintGlyph(6B) + PaintSolid(5B) using pal[3] */
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
        tcf_u8(&colr, 2u);  tcf_u16(&colr, 3u); tcf_i16(&colr, tcf_f2dot14(1.0));
        /* backdrop (11B): PaintGlyph(6B) + PaintSolid(5B) using pal[4] */
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
        tcf_u8(&colr, 2u);  tcf_u16(&colr, 4u); tcf_i16(&colr, tcf_f2dot14(1.0));
    }

    /* ClipList: attach ClipBox [0, 0, 1000, 1000] to GIDs 1..13 (leaving 14..41 without ClipBox
     * so both ClipBox and bbox-prepass paths are exercised!). */
    cl_off = colr.len;
    tcf_patch_u32(&colr, 22u, (uint32_t)cl_off);
    tcf_u8(&colr, 1u);   /* format 1 */
    tcf_u32(&colr, 1u);  /* numClips = 1 */
    tcf_u16(&colr, 1u);  /* startGlyphID */
    tcf_u16(&colr, 13u); /* endGlyphID */
    tcf_u24(&colr, 12u); /* clipBoxOffset relative to ClipList start */
    tcf_u8(&colr, 1u);   /* ClipBoxFormat1 */
    tcf_i16(&colr, 0); tcf_i16(&colr, 0); tcf_i16(&colr, 1000); tcf_i16(&colr, 1000);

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

/* ---- 2. Variable COLRv1 test font (fvar 'wght' 400..900 + PaintVarTranslate + PaintVarSolid) - */
static inline uint8_t *lnv_build_synth_colrv1_var_ttf(const char *family, size_t *out_size)
{
    static const uint8_t pal0[1][4] = {{200u, 80u, 40u, 255u}};
    TcfCmapPair_ pair = {'V', 1u};
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0}, fvar = {0};
    TcfTable_ tbls[13];
    size_t bgl_off, ivs_off;
    uint8_t *ttf;

    tcf_build_base(family != NULL ? family : "SynthCOLRv1Var", 2u, &pair, 1u, true, &bt);
    tcf_build_cpal(pal0, NULL, 1u, &cpal);

    /* fvar: 1 axis 'wght' (min=400, default=400, max=900), 0 named instances. */
    tcf_u16(&fvar, 1u); tcf_u16(&fvar, 0u);  /* major=1, minor=0 */
    tcf_u16(&fvar, 16u);                     /* axesArrayOffset */
    tcf_u16(&fvar, 2u);                      /* reserved */
    tcf_u16(&fvar, 1u);                      /* axisCount = 1 */
    tcf_u16(&fvar, 20u);                     /* axisSize = 20 */
    tcf_u16(&fvar, 0u);                      /* instanceCount */
    tcf_u16(&fvar, 8u);                      /* instanceSize */
    /* VariationAxisRecord (20B) */
    tcf_bytes(&fvar, "wght", 4u);
    tcf_i32(&fvar, tcf_fixed(400.0));
    tcf_i32(&fvar, tcf_fixed(400.0));
    tcf_i32(&fvar, tcf_fixed(900.0));
    tcf_u16(&fvar, 0u);
    tcf_u16(&fvar, 256u);

    /* COLR v1 header (34B) */
    tcf_u16(&colr, 1u);
    tcf_u16(&colr, 0u); tcf_u32(&colr, 0u); tcf_u32(&colr, 0u); tcf_u16(&colr, 0u);
    tcf_u32(&colr, 0u); /* [14] baseGlyphListOffset */
    tcf_u32(&colr, 0u); /* [18] layerListOffset */
    tcf_u32(&colr, 0u); /* [22] clipListOffset */
    tcf_u32(&colr, 0u); /* [26] varIdxMapOffset = 0 (direct outer<<16 | inner) */
    tcf_u32(&colr, 0u); /* [30] itemVariationStoreOffset */

    /* BaseGlyphList: 1 entry (GID 1 -> PaintVarTranslate -> PaintGlyph(1) -> PaintVarSolid) */
    bgl_off = colr.len;
    tcf_patch_u32(&colr, 14u, (uint32_t)bgl_off);
    tcf_u32(&colr, 1u);
    tcf_u16(&colr, 1u);
    tcf_u32(&colr, 10u); /* paint immediately after 4+6=10B BaseGlyphList */

    /* PaintVarTranslate (format 15, 12B): dx=0, dy=0, varIndexBase=0 (reads inner 0=dx, inner 1=dy) */
    tcf_u8(&colr, 15u); tcf_u24(&colr, 12u); tcf_i16(&colr, 0); tcf_i16(&colr, 0); tcf_u32(&colr, 0u);
    /* PaintGlyph (format 10, 6B): gid=1 */
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    /* PaintVarSolid (format 3, 9B): pal[0], alpha=0.5 (0x2000), varIndexBase=2 (reads inner 2=alpha delta) */
    tcf_u8(&colr, 3u); tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(0.5)); tcf_u32(&colr, 2u);

    /* ItemVariationStore (at 4-byte boundary):
     *   Region 0: axis 0 start=0.0, peak=1.0, end=1.0 (active at wght=900)
     *   ItemVariationData[0]: 3 items (16-bit deltas):
     *     inner 0 (dx): +500 font units
     *     inner 1 (dy): 0
     *     inner 2 (alpha): +0.5 in F2Dot14 (+8192 -> alpha becomes 1.0 at wght=900!) */
    while ((colr.len & 3u) != 0u) tcf_u8(&colr, 0u);
    ivs_off = colr.len;
    tcf_patch_u32(&colr, 30u, (uint32_t)ivs_off);
    tcf_u16(&colr, 1u);  /* format = 1 */
    tcf_u32(&colr, 12u); /* variationRegionListOffset (from IVS start) */
    tcf_u16(&colr, 1u);  /* itemVariationDataCount = 1 */
    tcf_u32(&colr, 22u); /* itemVariationDataOffsets[0] = 12 + 10 = 22 */
    /* VariationRegionList (10B): axisCount=1, regionCount=1, region0=(0, 1.0, 1.0) */
    tcf_u16(&colr, 1u); tcf_u16(&colr, 1u);
    tcf_i16(&colr, 0); tcf_i16(&colr, 16384); tcf_i16(&colr, 16384);
    /* ItemVariationData (14B): itemCount=3, wordDeltaCount=1, regionIndexCount=1, regionIdx[0]=0 */
    tcf_u16(&colr, 3u); tcf_u16(&colr, 1u); tcf_u16(&colr, 1u); tcf_u16(&colr, 0u);
    tcf_i16(&colr, 500);  /* inner 0: dx +500 */
    tcf_i16(&colr, 0);    /* inner 1: dy 0 */
    tcf_i16(&colr, 8192); /* inner 2: alpha +0.5 */

    memcpy(tbls[0].tag, "COLR", 4u); tbls[0].data = colr.data; tbls[0].len = colr.len;
    memcpy(tbls[1].tag, "CPAL", 4u); tbls[1].data = cpal.data; tbls[1].len = cpal.len;
    memcpy(tbls[2].tag, "OS/2", 4u); tbls[2].data = bt.os2.data; tbls[2].len = bt.os2.len;
    memcpy(tbls[3].tag, "cmap", 4u); tbls[3].data = bt.cmap.data; tbls[3].len = bt.cmap.len;
    memcpy(tbls[4].tag, "fvar", 4u); tbls[4].data = fvar.data; tbls[4].len = fvar.len;
    memcpy(tbls[5].tag, "glyf", 4u); tbls[5].data = bt.glyf.data; tbls[5].len = bt.glyf.len;
    memcpy(tbls[6].tag, "head", 4u); tbls[6].data = bt.head.data; tbls[6].len = bt.head.len;
    memcpy(tbls[7].tag, "hhea", 4u); tbls[7].data = bt.hhea.data; tbls[7].len = bt.hhea.len;
    memcpy(tbls[8].tag, "hmtx", 4u); tbls[8].data = bt.hmtx.data; tbls[8].len = bt.hmtx.len;
    memcpy(tbls[9].tag, "loca", 4u); tbls[9].data = bt.loca.data; tbls[9].len = bt.loca.len;
    memcpy(tbls[10].tag, "maxp", 4u); tbls[10].data = bt.maxp.data; tbls[10].len = bt.maxp.len;
    memcpy(tbls[11].tag, "name", 4u); tbls[11].data = bt.name.data; tbls[11].len = bt.name.len;
    memcpy(tbls[12].tag, "post", 4u); tbls[12].data = bt.post.data; tbls[12].len = bt.post.len;

    ttf = tcf_assemble_sfnt(tbls, 13u, out_size);
    tcf_buf_free(&fvar);
    tcf_buf_free(&colr);
    tcf_buf_free(&cpal);
    tcf_base_free(&bt);
    return ttf;
}

/* ---- 3. COLRv0 test font (GID 1 = 2-layer red+blue, GID 2 = foreground 0xFFFF, GID 3 = mono) - */
static inline uint8_t *lnv_build_synth_colrv0_ttf(const char *family, size_t *out_size)
{
    static const uint8_t pal0[2][4] = {{240u, 30u, 30u, 255u}, {30u, 80u, 240u, 255u}};
    TcfCmapPair_ pairs[3] = {{'A', 1u}, {'B', 2u}, {'C', 3u}};
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0};
    TcfTable_ tbls[12];
    uint8_t *ttf;

    /* 5 glyphs: 0=.notdef, 1='A' (big rect), 2='B' (big rect), 3='C' (mono), 4=inner small rect */
    tcf_build_base(family != NULL ? family : "SynthCOLRv0", 5u, pairs, 3u, false, &bt);
    /* Populate custom glyf + loca and matching hmtx lsb (= xMin since head.flags bit 1 is set) */
    bt.glyf.len = 0u;
    bt.loca.len = 0u;
    bt.hmtx.len = 0u;
    tcf_u16(&bt.hmtx, 1000u); tcf_i16(&bt.hmtx, 100);
    tcf_u16(&bt.hmtx, 1000u); tcf_i16(&bt.hmtx, 0);
    tcf_u16(&bt.hmtx, 1000u); tcf_i16(&bt.hmtx, 0);
    tcf_u16(&bt.hmtx, 1000u); tcf_i16(&bt.hmtx, 100);
    tcf_u16(&bt.hmtx, 1000u); tcf_i16(&bt.hmtx, 250);
    tcf_u32(&bt.loca, 0u); tcf_append_rect_glyph(&bt.glyf, 100, 0, 900, 800);
    tcf_u32(&bt.loca, (uint32_t)bt.glyf.len); tcf_append_rect_glyph(&bt.glyf, 0, 0, 1000, 1000);
    tcf_u32(&bt.loca, (uint32_t)bt.glyf.len); tcf_append_rect_glyph(&bt.glyf, 0, 0, 1000, 1000);
    tcf_u32(&bt.loca, (uint32_t)bt.glyf.len); tcf_append_rect_glyph(&bt.glyf, 100, 100, 900, 900);
    tcf_u32(&bt.loca, (uint32_t)bt.glyf.len); tcf_append_rect_glyph(&bt.glyf, 250, 250, 750, 750);
    tcf_u32(&bt.loca, (uint32_t)bt.glyf.len);

    tcf_build_cpal(pal0, NULL, 2u, &cpal);

    /* COLR v0: 2 base glyph records (GID 1 -> layers 0..1; GID 2 -> layer 2), 3 layer records */
    tcf_u16(&colr, 0u); /* version 0 */
    tcf_u16(&colr, 2u); /* numBaseGlyphRecords */
    tcf_u32(&colr, 14u);
    tcf_u32(&colr, 14u + 12u); /* layerRecordsOffset */
    tcf_u16(&colr, 3u); /* numLayerRecords */
    /* BaseGlyphRecord[0]: GID 1, first=0, num=2 */
    tcf_u16(&colr, 1u); tcf_u16(&colr, 0u); tcf_u16(&colr, 2u);
    /* BaseGlyphRecord[1]: GID 2, first=2, num=1 */
    tcf_u16(&colr, 2u); tcf_u16(&colr, 2u); tcf_u16(&colr, 1u);
    /* LayerRecord[0]: GID 1, pal[0] (red outer) */
    tcf_u16(&colr, 1u); tcf_u16(&colr, 0u);
    /* LayerRecord[1]: GID 4, pal[1] (blue inner) */
    tcf_u16(&colr, 4u); tcf_u16(&colr, 1u);
    /* LayerRecord[2]: GID 2, 0xFFFF (foreground) */
    tcf_u16(&colr, 2u); tcf_u16(&colr, 0xFFFFu);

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

/* Fill a distinct 4-quadrant RGBA8 straight test image (TL=red, TR=green, BL=blue, BR=semi-gold). */
static inline void tcf_fill_quadrant_rgba(uint8_t *rgba, uint32_t w, uint32_t h)
{
    uint32_t y, x;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            uint8_t *p = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4u;
            if (y < h / 2u && x < w / 2u) {
                p[0] = 240u; p[1] = 30u; p[2] = 30u; p[3] = 255u;
            } else if (y < h / 2u) {
                p[0] = 30u; p[1] = 220u; p[2] = 50u; p[3] = 255u;
            } else if (x < w / 2u) {
                p[0] = 30u; p[1] = 80u; p[2] = 240u; p[3] = 255u;
            } else {
                p[0] = 250u; p[1] = 200u; p[2] = 40u; p[3] = 128u;
            }
        }
    }
}

/* ---- 4. CBDT/CBLC bitmap color test font (2 strikes: 32 ppem & 64 ppem, format 17 PNG) ------- */
static inline uint8_t *lnv_build_synth_cbdt_ttf(const char *family, size_t *out_size)
{
    TcfCmapPair_ pair = {'B', 1u};
    TcfBaseTables_ bt;
    TcfBuf_ cblc = {0}, cbdt = {0}, png32 = {0}, png64 = {0};
    TcfTable_ tbls[12];
    uint8_t px32[32 * 32 * 4];
    uint8_t px64[64 * 64 * 4];
    uint32_t cbdt_off32, cbdt_len32, cbdt_off64, cbdt_len64;
    uint32_t sub_off0, sub_off1;
    uint8_t *ttf;
    int k;

    tcf_build_base(family != NULL ? family : "SynthCBDT", 2u, &pair, 1u, false, &bt);
    tcf_fill_quadrant_rgba(px32, 32u, 32u);
    tcf_fill_quadrant_rgba(px64, 64u, 64u);
    tcf_make_png_rgba(32u, 32u, px32, &png32);
    tcf_make_png_rgba(64u, 64u, px64, &png64);

    /* CBDT v3.0: header (4B) + strike 32 (format 17: 5B small metrics + 4B len + png) + strike 64 */
    tcf_u16(&cbdt, 3u); tcf_u16(&cbdt, 0u);
    cbdt_off32 = (uint32_t)cbdt.len;
    tcf_u8(&cbdt, 32u); tcf_u8(&cbdt, 32u); tcf_u8(&cbdt, 2u); tcf_u8(&cbdt, 28u); tcf_u8(&cbdt, 32u);
    tcf_u32(&cbdt, (uint32_t)png32.len);
    tcf_bytes(&cbdt, png32.data, png32.len);
    cbdt_len32 = (uint32_t)cbdt.len - cbdt_off32;

    cbdt_off64 = (uint32_t)cbdt.len;
    tcf_u8(&cbdt, 64u); tcf_u8(&cbdt, 64u); tcf_u8(&cbdt, 4u); tcf_u8(&cbdt, 56u); tcf_u8(&cbdt, 64u);
    tcf_u32(&cbdt, (uint32_t)png64.len);
    tcf_bytes(&cbdt, png64.data, png64.len);
    cbdt_len64 = (uint32_t)cbdt.len - cbdt_off64;

    /* CBLC v3.0: 8B header + 2 * 48B BitmapSizeTable + 2 * (8B IndexSubTableArray + 16B IndexSubTable1) */
    sub_off0 = 8u + 96u;
    sub_off1 = sub_off0 + 24u;
    tcf_u16(&cblc, 3u); tcf_u16(&cblc, 0u); tcf_u32(&cblc, 2u);

    for (k = 0; k < 2; ++k) {
        uint8_t ppem = (k == 0) ? 32u : 64u;
        uint32_t sub_off = (k == 0) ? sub_off0 : sub_off1;
        uint8_t sbit_zero[24];
        memset(sbit_zero, 0, sizeof(sbit_zero));
        tcf_u32(&cblc, sub_off); /* indexSubTableArrayOffset */
        tcf_u32(&cblc, 24u);     /* indexTablesSize */
        tcf_u32(&cblc, 1u);      /* numberOfIndexSubTables */
        tcf_u32(&cblc, 0u);      /* colorRef */
        tcf_bytes(&cblc, sbit_zero, 24u); /* hori + vert SbitLineMetrics */
        tcf_u16(&cblc, 1u); tcf_u16(&cblc, 1u); /* startGlyphIndex, endGlyphIndex */
        tcf_u8(&cblc, ppem); tcf_u8(&cblc, ppem);
        tcf_u8(&cblc, 32u); /* bitDepth */
        tcf_u8(&cblc, 1u);  /* flags: horizontal */
    }
    /* Strike 0 subtable array + format 1 subtable */
    tcf_u16(&cblc, 1u); tcf_u16(&cblc, 1u); tcf_u32(&cblc, 8u);
    tcf_u16(&cblc, 1u); tcf_u16(&cblc, 17u); tcf_u32(&cblc, cbdt_off32);
    tcf_u32(&cblc, 0u); tcf_u32(&cblc, cbdt_len32);
    /* Strike 1 subtable array + format 1 subtable */
    tcf_u16(&cblc, 1u); tcf_u16(&cblc, 1u); tcf_u32(&cblc, 8u);
    tcf_u16(&cblc, 1u); tcf_u16(&cblc, 17u); tcf_u32(&cblc, cbdt_off64);
    tcf_u32(&cblc, 0u); tcf_u32(&cblc, cbdt_len64);

    memcpy(tbls[0].tag, "CBDT", 4u); tbls[0].data = cbdt.data; tbls[0].len = cbdt.len;
    memcpy(tbls[1].tag, "CBLC", 4u); tbls[1].data = cblc.data; tbls[1].len = cblc.len;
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
    tcf_buf_free(&png32);
    tcf_buf_free(&png64);
    tcf_buf_free(&cbdt);
    tcf_buf_free(&cblc);
    tcf_base_free(&bt);
    return ttf;
}

/* ---- 5. sbix bitmap color test font (2 strikes: 32 ppem & 64 ppem, 'png ') ------------------- */
static inline uint8_t *lnv_build_synth_sbix_ttf(const char *family, size_t *out_size)
{
    TcfCmapPair_ pair = {'S', 1u};
    TcfBaseTables_ bt;
    TcfBuf_ sbix = {0}, png32 = {0}, png64 = {0};
    TcfTable_ tbls[11];
    uint8_t px32[32 * 32 * 4];
    uint8_t px64[64 * 64 * 4];
    size_t s0_off, s1_off;
    uint8_t *ttf;

    tcf_build_base(family != NULL ? family : "SynthSbix", 2u, &pair, 1u, false, &bt);
    tcf_fill_quadrant_rgba(px32, 32u, 32u);
    tcf_fill_quadrant_rgba(px64, 64u, 64u);
    tcf_make_png_rgba(32u, 32u, px32, &png32);
    tcf_make_png_rgba(64u, 64u, px64, &png64);

    /* sbix header (8B) + 2 strike offsets (8B) = 16B */
    tcf_u16(&sbix, 1u); tcf_u16(&sbix, 1u); tcf_u32(&sbix, 2u);
    tcf_u32(&sbix, 0u); /* [8] strike 0 offset */
    tcf_u32(&sbix, 0u); /* [12] strike 1 offset */

    /* Strike 0 (32 ppem): 4B header + (numGlyphs+1)=3 * 4B offsets = 16B before glyph data */
    s0_off = sbix.len;
    tcf_patch_u32(&sbix, 8u, (uint32_t)s0_off);
    tcf_u16(&sbix, 32u); tcf_u16(&sbix, 72u);
    tcf_u32(&sbix, 16u); /* gid 0 empty */
    tcf_u32(&sbix, 16u); /* gid 1 start */
    tcf_u32(&sbix, (uint32_t)(16u + 8u + png32.len)); /* gid 1 end */
    tcf_i16(&sbix, 2); tcf_i16(&sbix, -4); /* originOffsetX, originOffsetY */
    tcf_bytes(&sbix, "png ", 4u);
    tcf_bytes(&sbix, png32.data, png32.len);

    /* Strike 1 (64 ppem) */
    s1_off = sbix.len;
    tcf_patch_u32(&sbix, 12u, (uint32_t)s1_off);
    tcf_u16(&sbix, 64u); tcf_u16(&sbix, 72u);
    tcf_u32(&sbix, 16u);
    tcf_u32(&sbix, 16u);
    tcf_u32(&sbix, (uint32_t)(16u + 8u + png64.len));
    tcf_i16(&sbix, 4); tcf_i16(&sbix, -8);
    tcf_bytes(&sbix, "png ", 4u);
    tcf_bytes(&sbix, png64.data, png64.len);

    memcpy(tbls[0].tag, "OS/2", 4u); tbls[0].data = bt.os2.data; tbls[0].len = bt.os2.len;
    memcpy(tbls[1].tag, "cmap", 4u); tbls[1].data = bt.cmap.data; tbls[1].len = bt.cmap.len;
    memcpy(tbls[2].tag, "glyf", 4u); tbls[2].data = bt.glyf.data; tbls[2].len = bt.glyf.len;
    memcpy(tbls[3].tag, "head", 4u); tbls[3].data = bt.head.data; tbls[3].len = bt.head.len;
    memcpy(tbls[4].tag, "hhea", 4u); tbls[4].data = bt.hhea.data; tbls[4].len = bt.hhea.len;
    memcpy(tbls[5].tag, "hmtx", 4u); tbls[5].data = bt.hmtx.data; tbls[5].len = bt.hmtx.len;
    memcpy(tbls[6].tag, "loca", 4u); tbls[6].data = bt.loca.data; tbls[6].len = bt.loca.len;
    memcpy(tbls[7].tag, "maxp", 4u); tbls[7].data = bt.maxp.data; tbls[7].len = bt.maxp.len;
    memcpy(tbls[8].tag, "name", 4u); tbls[8].data = bt.name.data; tbls[8].len = bt.name.len;
    memcpy(tbls[9].tag, "post", 4u); tbls[9].data = bt.post.data; tbls[9].len = bt.post.len;
    memcpy(tbls[10].tag, "sbix", 4u); tbls[10].data = sbix.data; tbls[10].len = sbix.len;

    ttf = tcf_assemble_sfnt(tbls, 11u, out_size);
    tcf_buf_free(&png32);
    tcf_buf_free(&png64);
    tcf_buf_free(&sbix);
    tcf_base_free(&bt);
    return ttf;
}

/* ---- 6. Malicious / Bomb COLRv1 test font (cycle, depth, paint-count, stop-count) ------------ */
/*
 *   GID 1 ('1'): PaintColrGlyph cycle (1 -> 2 -> 1)           -> LNV_ERR_INVALID_DATA
 *   GID 2 ('2'): Helper target of GID 1 (2 -> 1)              -> LNV_ERR_INVALID_DATA
 *   GID 3 ('3'): Direct paint-offset self-cycle               -> LNV_ERR_INVALID_DATA
 *   GID 4 ('4'): Depth bomb (40 nested PaintTranslate > 32)   -> LNV_ERR_LIMIT_EXCEEDED
 *   GID 5 ('5'): Paint-count DAG bomb (2^17 > 65536 visits)   -> LNV_ERR_LIMIT_EXCEEDED
 *   GID 6 ('6'): Stop-count bomb (1025 stops > 1024)          -> LNV_ERR_LIMIT_EXCEEDED
 *   GID 7 ('7'): Valid red solid glyph (sanity / Render2D bad-glyph neighbor test)
 */
static inline uint8_t *lnv_build_synth_colrv1_bombs_ttf(const char *family, size_t *out_size)
{
    static const uint8_t pal0[2][4] = {{230u, 50u, 50u, 255u}, {50u, 200u, 80u, 255u}};
    TcfCmapPair_ pairs[7];
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0};
    TcfTable_ tbls[12];
    size_t bgl_off, ll_off, cl_off;
    size_t bgl_patch[7];
    size_t dag_layer_patch[34]; /* 17 levels x 2 layers */
    uint32_t i;
    uint8_t *ttf;

    for (i = 0u; i < 7u; ++i) {
        pairs[i].cp = (uint32_t)('1' + i);
        pairs[i].gid = (uint16_t)(1u + i);
    }

    tcf_build_base(family != NULL ? family : "SynthBombs", 8u, pairs, 7u, true, &bt);
    tcf_build_cpal(pal0, NULL, 2u, &cpal);

    /* COLR v1 header (34B) */
    tcf_u16(&colr, 1u);
    tcf_u16(&colr, 0u); tcf_u32(&colr, 0u); tcf_u32(&colr, 0u); tcf_u16(&colr, 0u);
    tcf_u32(&colr, 0u); /* [14] baseGlyphListOffset */
    tcf_u32(&colr, 0u); /* [18] layerListOffset */
    tcf_u32(&colr, 0u); /* [22] clipListOffset */
    tcf_u32(&colr, 0u); tcf_u32(&colr, 0u);

    bgl_off = colr.len;
    tcf_patch_u32(&colr, 14u, (uint32_t)bgl_off);
    tcf_u32(&colr, 7u);
    for (i = 0u; i < 7u; ++i) {
        tcf_u16(&colr, (uint16_t)(1u + i));
        bgl_patch[i] = colr.len;
        tcf_u32(&colr, 0u);
    }

    ll_off = colr.len;
    tcf_patch_u32(&colr, 18u, (uint32_t)ll_off);
    tcf_u32(&colr, 34u);
    for (i = 0u; i < 34u; ++i) {
        dag_layer_patch[i] = colr.len;
        tcf_u32(&colr, 0u);
    }

    /* GID 1: PaintColrGlyph(2) */
    tcf_patch_u32(&colr, bgl_patch[0], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 11u); tcf_u16(&colr, 2u);

    /* GID 2: PaintColrGlyph(1) -> mutual cycle with GID 1! */
    tcf_patch_u32(&colr, bgl_patch[1], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 11u); tcf_u16(&colr, 1u);

    /* GID 3: PaintTranslate pointing to offset 0 (itself!) -> direct paint-table cycle! */
    tcf_patch_u32(&colr, bgl_patch[2], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 14u); tcf_u24(&colr, 0u); tcf_i16(&colr, 1); tcf_i16(&colr, 0);

    /* GID 4: 40 nested PaintTranslate nodes (depth 40 > LNV_TEXT_MAX_COLOR_DEPTH=32, no cycle) */
    tcf_patch_u32(&colr, bgl_patch[3], (uint32_t)(colr.len - bgl_off));
    for (i = 0u; i < 40u; ++i) {
        tcf_u8(&colr, 14u); tcf_u24(&colr, 8u); tcf_i16(&colr, 1); tcf_i16(&colr, 0);
    }
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(1.0));

    /* GID 5: DAG branching bomb: 17 levels of PaintColrLayers(2) each pointing twice to next level
     * -> depth = 17 (<= 32), no cycle, visits = 2^18 - 1 = 262,143 > LNV_TEXT_MAX_COLOR_PAINTS=65536! */
    {
        size_t level_off[18];
        for (i = 0u; i < 17u; ++i) {
            level_off[i] = colr.len;
            tcf_u8(&colr, 1u); tcf_u8(&colr, 2u); tcf_u32(&colr, i * 2u);
        }
        level_off[17] = colr.len;
        tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
        tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(1.0));
        tcf_patch_u32(&colr, bgl_patch[4], (uint32_t)(level_off[0] - bgl_off));
        for (i = 0u; i < 17u; ++i) {
            tcf_patch_u32(&colr, dag_layer_patch[i * 2u + 0u], (uint32_t)(level_off[i + 1u] - ll_off));
            tcf_patch_u32(&colr, dag_layer_patch[i * 2u + 1u], (uint32_t)(level_off[i + 1u] - ll_off));
        }
    }

    /* GID 6: PaintLinearGradient with 1025 stops (> LNV_TEXT_MAX_COLOR_STOPS = 1024) */
    tcf_patch_u32(&colr, bgl_patch[5], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 4u);  tcf_u24(&colr, 16u);
    tcf_i16(&colr, 0); tcf_i16(&colr, 0); tcf_i16(&colr, 1000); tcf_i16(&colr, 0); tcf_i16(&colr, 0); tcf_i16(&colr, 500);
    tcf_u8(&colr, 0u); /* PAD */
    tcf_u16(&colr, 1025u);
    for (i = 0u; i < 1025u; ++i) {
        tcf_i16(&colr, tcf_f2dot14((double)i / 1024.0));
        tcf_u16(&colr, (uint16_t)(i & 1u));
        tcf_i16(&colr, tcf_f2dot14(1.0));
    }

    /* GID 7: Valid solid green glyph */
    tcf_patch_u32(&colr, bgl_patch[6], (uint32_t)(colr.len - bgl_off));
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 1u); tcf_i16(&colr, tcf_f2dot14(1.0));

    /* ClipBox [0,0,1000,1000] on all 7 glyphs so bombs reach the render pass directly. */
    cl_off = colr.len;
    tcf_patch_u32(&colr, 22u, (uint32_t)cl_off);
    tcf_u8(&colr, 1u); tcf_u32(&colr, 1u);
    tcf_u16(&colr, 1u); tcf_u16(&colr, 7u); tcf_u24(&colr, 12u);
    tcf_u8(&colr, 1u); tcf_i16(&colr, 0); tcf_i16(&colr, 0); tcf_i16(&colr, 1000); tcf_i16(&colr, 1000);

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

/* ---- 7. Emoji presentation test font (mono or COLRv0 covering VS15/16, flags, keycap, skin, ZWJ) */
static inline uint8_t *lnv_build_synth_emoji_pres_ttf(const char *family, bool make_color, size_t *out_size)
{
    /* Sorted ascending codepoints covering:
     *   '1' (0x31), 'A' (0x41), U+20E3 (keycap), U+2764 (heart, text-default),
     *   U+1F1F8 (RI S), U+1F1FA (RI U), U+1F3FD (skin tone), U+1F44D (thumbs up),
     *   U+1F467 (girl), U+1F468 (man), U+1F469 (woman), U+1F600 (grinning face) */
    static const uint32_t cps[12] = {
        0x0031u, 0x0041u, 0x20E3u, 0x2764u, 0x1F1F8u, 0x1F1FAu,
        0x1F3FDu, 0x1F44Du, 0x1F467u, 0x1F468u, 0x1F469u, 0x1F600u
    };
    static const uint8_t pal0[1][4] = {{250u, 180u, 30u, 255u}};
    TcfCmapPair_ pairs[12];
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0};
    TcfTable_ tbls[12];
    uint16_t ntbl = 10u;
    uint32_t i;
    uint8_t *ttf;

    for (i = 0u; i < 12u; ++i) {
        pairs[i].cp = cps[i];
        pairs[i].gid = (uint16_t)(1u + i);
    }

    tcf_build_base(family, 13u, pairs, 12u, true, &bt);
    memcpy(tbls[0].tag, "OS/2", 4u); tbls[0].data = bt.os2.data; tbls[0].len = bt.os2.len;
    memcpy(tbls[1].tag, "cmap", 4u); tbls[1].data = bt.cmap.data; tbls[1].len = bt.cmap.len;
    memcpy(tbls[2].tag, "glyf", 4u); tbls[2].data = bt.glyf.data; tbls[2].len = bt.glyf.len;
    memcpy(tbls[3].tag, "head", 4u); tbls[3].data = bt.head.data; tbls[3].len = bt.head.len;
    memcpy(tbls[4].tag, "hhea", 4u); tbls[4].data = bt.hhea.data; tbls[4].len = bt.hhea.len;
    memcpy(tbls[5].tag, "hmtx", 4u); tbls[5].data = bt.hmtx.data; tbls[5].len = bt.hmtx.len;
    memcpy(tbls[6].tag, "loca", 4u); tbls[6].data = bt.loca.data; tbls[6].len = bt.loca.len;
    memcpy(tbls[7].tag, "maxp", 4u); tbls[7].data = bt.maxp.data; tbls[7].len = bt.maxp.len;
    memcpy(tbls[8].tag, "name", 4u); tbls[8].data = bt.name.data; tbls[8].len = bt.name.len;
    memcpy(tbls[9].tag, "post", 4u); tbls[9].data = bt.post.data; tbls[9].len = bt.post.len;

    if (make_color) {
        tcf_build_cpal(pal0, NULL, 1u, &cpal);
        tcf_u16(&colr, 0u);
        tcf_u16(&colr, 12u);
        tcf_u32(&colr, 14u);
        tcf_u32(&colr, 14u + 12u * 6u);
        tcf_u16(&colr, 12u);
        for (i = 0u; i < 12u; ++i) {
            tcf_u16(&colr, (uint16_t)(1u + i)); tcf_u16(&colr, (uint16_t)i); tcf_u16(&colr, 1u);
        }
        for (i = 0u; i < 12u; ++i) {
            tcf_u16(&colr, (uint16_t)(1u + i)); tcf_u16(&colr, 0u);
        }
        memcpy(tbls[10].tag, "COLR", 4u); tbls[10].data = colr.data; tbls[10].len = colr.len;
        memcpy(tbls[11].tag, "CPAL", 4u); tbls[11].data = cpal.data; tbls[11].len = cpal.len;
        ntbl = 12u;
    }

    ttf = tcf_assemble_sfnt(tbls, ntbl, out_size);
    tcf_buf_free(&colr);
    tcf_buf_free(&cpal);
    tcf_base_free(&bt);
    return ttf;
}

/*
 * Build a minimal COLRv1 font WITHOUT a ClipBox whose GID 1 ('A') nests 4 PaintTransform
 * nodes each scaling by (1000, 1000) -> 10^12 scaling over the base contour, overflowing
 * int32_t / float bounds if unchecked (T5-QA-01 09-text #3).
 */
static inline uint8_t *lnv_build_synth_colrv1_overflow_ttf(const char *family, size_t *out_size)
{
    static const uint8_t pal0[1][4] = {{230u, 50u, 50u, 255u}};
    TcfCmapPair_ pair = {(uint32_t)'A', 1u};
    TcfBaseTables_ bt;
    TcfBuf_ cpal = {0}, colr = {0};
    TcfTable_ tbls[12];
    size_t bgl_off, bgl_patch;
    uint32_t i;
    uint8_t *ttf;

    tcf_build_base(family != NULL ? family : "OverflowV1", 2u, &pair, 1u, true, &bt);
    tcf_build_cpal(pal0, NULL, 1u, &cpal);

    /* COLR v1 header (34B), clipListOffset = 0 (no ClipBox) */
    tcf_u16(&colr, 1u);
    tcf_u16(&colr, 0u); tcf_u32(&colr, 0u); tcf_u32(&colr, 0u); tcf_u16(&colr, 0u);
    tcf_u32(&colr, 0u); /* [14] baseGlyphListOffset */
    tcf_u32(&colr, 0u); /* [18] layerListOffset */
    tcf_u32(&colr, 0u); /* [22] clipListOffset = 0 (absent) */
    tcf_u32(&colr, 0u); tcf_u32(&colr, 0u);

    bgl_off = colr.len;
    tcf_patch_u32(&colr, 14u, (uint32_t)bgl_off);
    tcf_u32(&colr, 1u);
    tcf_u16(&colr, 1u);
    bgl_patch = colr.len;
    tcf_u32(&colr, 0u);

    tcf_patch_u32(&colr, bgl_patch, (uint32_t)(colr.len - bgl_off));
    /* 4 nested PaintTransform (format 12, 7B + 24B Affine2x3 = 31B each) scaling by 1000x per level */
    for (i = 0u; i < 4u; ++i) {
        tcf_u8(&colr, 12u); tcf_u24(&colr, 31u); tcf_u24(&colr, 7u);
        tcf_i32(&colr, tcf_fixed(1000.0)); tcf_i32(&colr, 0);
        tcf_i32(&colr, 0); tcf_i32(&colr, tcf_fixed(1000.0));
        tcf_i32(&colr, 0); tcf_i32(&colr, 0);
    }
    /* Leaf: PaintGlyph (format 10, 6B) -> PaintSolid (format 2, 5B) */
    tcf_u8(&colr, 10u); tcf_u24(&colr, 6u); tcf_u16(&colr, 1u);
    tcf_u8(&colr, 2u);  tcf_u16(&colr, 0u); tcf_i16(&colr, tcf_f2dot14(1.0));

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

#endif /* LNV_TEST_COLOR_FONTS_H */
