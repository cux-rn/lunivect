/*
 * Fuzz target: an ICC profile, from its bytes to 16 converted pixels (RFC-0055 section 8.2).
 * SPDX-License-Identifier: MIT
 *
 * The profile is put into two PNG files of 4 x 4 pixels, with colours and in grey, whose compressed parts are stored as they are.
 * Invariants checked (abort on violation): the pictures are always decoded; what is ignored, or is sRGB, leaves every byte as it was;
 * alpha is not touched; half floats are finite; a grey profile keeps grey pixels grey.
 */
#include "lunivect/core.h"
#include "lunivect/image.h"

#include <stdlib.h>
#include <string.h>

#define ICC_MAX_ 60000u   /* one stored block of a zlib stream */

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static size_t fz_be32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
    return 4u;
}

static size_t fz_chunk_(uint8_t *out, const char *type, size_t len)   /* the data is there, behind 8 bytes */
{
    static uint32_t table[256];
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    if (table[1] == 0u) {
        uint32_t n, k;
        for (n = 0u; n < 256u; ++n) {
            uint32_t c = n;
            for (k = 0u; k < 8u; ++k) c = (c & 1u) != 0u ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
    }
    (void)fz_be32_(out, (uint32_t)len);
    memcpy(out + 4, type, 4u);
    for (i = 4u; i < len + 8u; ++i) crc = table[(crc ^ out[i]) & 0xFFu] ^ (crc >> 8);
    return len + 8u + fz_be32_(out + len + 8u, ~crc);
}

static size_t fz_stored_(uint8_t *out, const uint8_t *data, size_t size)
{
    uint32_t a = 1u, b = 0u;
    size_t i;
    out[0] = 0x78u;
    out[1] = 0x01u;
    out[2] = 1u;
    out[3] = (uint8_t)size;
    out[4] = (uint8_t)(size >> 8);
    out[5] = (uint8_t)~size;
    out[6] = (uint8_t)(~size >> 8);
    memcpy(out + 7, data, size);
    for (i = 0u; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return 7u + size + fz_be32_(out + 7u + size, b << 16 | a);
}

static size_t fz_png_(uint8_t *out, const uint8_t *icc, size_t size, bool gray)
{
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    uint8_t rows[4u * 17u];
    const uint32_t channels = gray ? 2u : 4u;
    size_t at = 8u, n;
    uint32_t i, k;
    memcpy(out, signature, 8u);
    (void)fz_be32_(out + at + 8u, 4u);
    (void)fz_be32_(out + at + 12u, 4u);
    memcpy(out + at + 16u, gray ? "\x08\x04\0\0\0" : "\x08\x06\0\0\0", 5u);
    at += fz_chunk_(out + at, "IHDR", 13u);
    memcpy(out + at + 8u, "x\0\0", 3u);
    at += fz_chunk_(out + at, "iCCP", 3u + fz_stored_(out + at + 11u, icc, size));
    for (i = 0u, n = 0u; i < 16u; ++i) {
        if (i % 4u == 0u) rows[n++] = 0u;
        for (k = 0u; k < channels; ++k) rows[n++] = k + 1u == channels ? (uint8_t)(255u - i) : (uint8_t)(i * 17u * (k + 1u) + k * 85u);
    }
    at += fz_chunk_(out + at, "IDAT", fz_stored_(out + at + 8u, rows, n));
    return at + fz_chunk_(out + at, "IEND", 0u);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static LnvContext *ctx;
    static uint8_t png[ICC_MAX_ + 512u];
    uint32_t gray;
    if (ctx == NULL && lnv_context_create(NULL, &ctx) != LNV_OK) abort();
    if (size == 0u || size > ICC_MAX_) return 0;
    for (gray = 0u; gray < 2u; ++gray) {
        const size_t len = fz_png_(png, data, size, gray != 0u);
        LnvImageDecodeDesc d = lnv_image_decode_desc_default();
        LnvImageColorInfo info = lnv_image_color_info_init();
        LnvImage plain, srgb;
        LnvWideImage wide = lnv_wide_image_init();
        size_t i;
        if (lnv_image_color_info(ctx, png, len, &info) != LNV_OK) abort();
        if (info.source == LNV_IMAGE_COLOR_NONE || info.source == LNV_IMAGE_COLOR_GAMMA || (info.ignored && info.convert)) abort();
        d.color = lnv_image_color_srgb();
        if (lnv_image_decode(ctx, png, len, NULL, &plain) != LNV_OK || lnv_image_decode(ctx, png, len, &d, &srgb) != LNV_OK ||
            lnv_image_decode_wide(ctx, png, len, NULL, &wide) != LNV_OK) {
            abort();
        }
        if (!info.convert && memcmp(plain.pixels, srgb.pixels, plain.pixels_size) != 0) abort();
        for (i = 0u; i < 16u; ++i) {
            const uint8_t *p = srgb.pixels + i * 4u;
            if (p[3] != plain.pixels[i * 4u + 3u]) abort();
            /* a profile for grey is only used for grey, and one for colours may tint it */
            if (gray != 0u && !info.convert && (p[0] != p[1] || p[1] != p[2])) abort();
        }
        if (wide.format == LNV_IMAGE_PIXELS_RGBA16F) {
            for (i = 1u; i < wide.pixels_size; i += 2u) {
                if ((wide.pixels[i] & 0x7Cu) == 0x7Cu) abort();
            }
        }
        lnv_image_free(&plain);
        lnv_image_free(&srgb);
        lnv_wide_image_free(&wide);
    }
    return 0;
}
