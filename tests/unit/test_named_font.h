/*
 * Gives a TrueType font other names, one for each language, and can make it a font of symbols (RFC-0041 section 9).
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_TEST_NAMED_FONT_H
#define LNV_TEST_NAMED_FONT_H

#include "test_synth_font.h"

typedef struct LnvTestFontName {
    uint16_t name_id;  /* 1 family, 16 typographic family */
    uint16_t language; /* of Windows: 0x0409 en-US, 0x0804 zh-CN, 0x0404 zh-TW, 0x0411 ja */
    const char *text;  /* UTF-8, up to U+FFFF */
} LnvTestFontName;

#define LNV_TEST_FONT_SYMBOL_CMAP 0x1u   /* the characters are in a (3,0) table */
#define LNV_TEST_FONT_SYMBOL_PANOSE 0x2u /* the family kind is 5, pictures */

static uint32_t lnv_namedfont_u32_(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void lnv_namedfont_put32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* UTF-8 to UTF-16BE. */
static void lnv_namedfont_utf16_(LnvSynthBuf *out, const char *s)
{
    const uint8_t *p = (const uint8_t *)s;
    while (*p != 0u) {
        uint32_t c = *p++;
        if (c >= 0xE0u && p[0] != 0u && p[1] != 0u) {
            c = ((c & 0x0Fu) << 12) | ((uint32_t)(p[0] & 0x3Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
            p += 2;
        } else if (c >= 0xC0u && p[0] != 0u) {
            c = ((c & 0x1Fu) << 6) | (uint32_t)(p[0] & 0x3Fu);
            p += 1;
        }
        lnv_sb_u16(out, (uint16_t)c);
    }
}

/* A copy of the font `src` with these names, sorted by language and then by name_id. Caller frees with free(). */
static uint8_t *lnv_test_font_renamed(const uint8_t *src, const LnvTestFontName *names, uint16_t count, uint32_t flags,
                                      size_t *out_size)
{
    LnvSynthBuf name = {0}, text = {0}, out = {0};
    uint16_t tables = (uint16_t)(((uint16_t)src[4] << 8) | src[5]);
    uint16_t i;

    lnv_sb_u16(&name, 0u);
    lnv_sb_u16(&name, count);
    lnv_sb_u16(&name, (uint16_t)(6u + 12u * count));
    for (i = 0u; i < count; ++i) {
        size_t at = text.len;
        lnv_namedfont_utf16_(&text, names[i].text);
        lnv_sb_u16(&name, 3u);
        lnv_sb_u16(&name, 1u);
        lnv_sb_u16(&name, names[i].language);
        lnv_sb_u16(&name, names[i].name_id);
        lnv_sb_u16(&name, (uint16_t)(text.len - at));
        lnv_sb_u16(&name, (uint16_t)at);
    }
    lnv_sb_bytes(&name, text.data, text.len);

    lnv_sb_bytes(&out, src, 12u + 16u * (size_t)tables);
    for (i = 0u; i < tables; ++i) {
        size_t rec = 12u + 16u * (size_t)i;
        const uint8_t *data = src + lnv_namedfont_u32_(src + rec + 8u);
        size_t len = lnv_namedfont_u32_(src + rec + 12u);
        size_t at;
        bool is_name = memcmp(src + rec, "name", 4u) == 0;
        lnv_sb_pad4(&out);
        at = out.len;
        if (is_name) {
            data = name.data;
            len = name.len;
        }
        lnv_sb_bytes(&out, data, len);
        if (out.data == NULL) break;
        if (memcmp(src + rec, "cmap", 4u) == 0 && (flags & LNV_TEST_FONT_SYMBOL_CMAP) != 0u) out.data[at + 7u] = 0u;
        if (memcmp(src + rec, "OS/2", 4u) == 0 && (flags & LNV_TEST_FONT_SYMBOL_PANOSE) != 0u) out.data[at + 32u] = 5u;
        lnv_namedfont_put32_(out.data + rec + 4u, lnv_synth_checksum(out.data + at, len));
        lnv_namedfont_put32_(out.data + rec + 8u, (uint32_t)at);
        lnv_namedfont_put32_(out.data + rec + 12u, (uint32_t)len);
    }
    lnv_sb_pad4(&out);
    free(name.data);
    free(text.data);
    *out_size = out.len;
    return out.data;
}

#endif /* LNV_TEST_NAMED_FONT_H */
