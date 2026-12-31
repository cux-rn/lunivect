/*
 * Lunivect Platform - self-contained BMP image clipboard codec (T5-PLAT-01 Part 3b, RFC-0026 §3.2-3.3).
 * SPDX-License-Identifier: MIT
 *
 * Intentionally self-contained within Lunivect::Platform (depends only on Lunivect::Core, never
 * Lunivect::Image; OQ-2 / tools/checks/modules.json):
 *   - Encode (set_image_rgba8): 14-byte BITMAPFILEHEADER + 124-byte BITMAPV5HEADER (BI_BITFIELDS,
 *     32bpp BGRA masks, bottom-up biHeight > 0, 4-byte aligned stride) submitted as "image/bmp".
 *   - Decode (get_image_rgba8): 14-byte BITMAPFILEHEADER + BITMAPINFOHEADER(40B) /
 *     BITMAPV4HEADER(108B) / BITMAPV5HEADER(124B), uncompressed BI_RGB (24/32bpp) and
 *     BI_BITFIELDS (32bpp), both bottom-up (biHeight > 0) and top-down (biHeight < 0, rejecting
 *     INT32_MIN), with overflow-checked stride/offset bounds and strict alpha semantics.
 */
#include "platform_internal.h"

#include <limits.h>
#include <string.h>

#define LNV_BMP_FILE_HDR_SIZE_   14u
#define LNV_BMP_INFO_HDR_SIZE_   40u
#define LNV_BMP_V4_HDR_SIZE_     108u
#define LNV_BMP_V5_HDR_SIZE_     124u
#define LNV_BMP_MAX_DIM_         16384u

#define LNV_BMP_BI_RGB_          0u
#define LNV_BMP_BI_RLE8_         1u
#define LNV_BMP_BI_RLE4_         2u
#define LNV_BMP_BI_BITFIELDS_    3u
#define LNV_BMP_BI_JPEG_         4u
#define LNV_BMP_BI_PNG_          5u
#define LNV_BMP_BI_ALPHABITF_    6u

#define LNV_BMP_LCS_SRGB_        0x73524742u /* 'sRGB' */

typedef struct LnvBmpChannelMask_ {
    uint32_t mask;
    uint32_t shift;
    uint32_t bits;
    uint32_t max_val;
} LnvBmpChannelMask_;

static LnvResult lnv_bmp_enter_(const LnvPlatform *p, const char *fn)
{
    if (lnv_context_check_thread(p->ctx) != LNV_OK) {
        return lnv_platform_fail_(p, LNV_ERR_WRONG_THREAD,
                                  "%s: called from a thread that does not own the platform", fn);
    }
    return LNV_OK;
}

static uint16_t lnv_bmp_rd_u16_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static uint32_t lnv_bmp_rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

static void lnv_bmp_wr_u16_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void lnv_bmp_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

/* Parse a 32-bit BI_BITFIELDS channel mask; returns false if non-contiguous. */
static bool lnv_bmp_parse_mask_(uint32_t mask, LnvBmpChannelMask_ *out)
{
    uint32_t shift = 0u;
    uint32_t shifted;
    uint32_t bits = 0u;

    out->mask = mask;
    out->shift = 0u;
    out->bits = 0u;
    out->max_val = 0u;
    if (mask == 0u) return true;

    while ((mask & (1u << shift)) == 0u) ++shift;
    shifted = mask >> shift;
    /* Contiguous run of 1-bits iff (shifted & (shifted + 1)) == 0 (unsigned wrap safe). */
    if ((shifted & (shifted + 1u)) != 0u) return false;
    while (bits < 32u && ((shifted >> bits) & 1u) != 0u) ++bits;
    out->shift = shift;
    out->bits = bits;
    out->max_val = shifted;
    return true;
}

static uint8_t lnv_bmp_extract_channel_(uint32_t px, const LnvBmpChannelMask_ *m)
{
    uint32_t v;
    if (m->bits == 0u) return 255u;
    v = (px & m->mask) >> m->shift;
    if (m->bits == 8u) return (uint8_t)v;
    if (m->bits > 8u) return (uint8_t)(v >> (m->bits - 8u));
    return (uint8_t)(((uint64_t)v * 255ull + ((uint64_t)m->max_val / 2ull)) / (uint64_t)m->max_val);
}

/* Check whether another non-BMP image MIME (e.g. image/png) is offered on the clipboard (RFC-0026 §3.2). */
static LnvResult lnv_bmp_classify_missing_(LnvPlatform *p, const char *fn)
{
    LnvStrBuf fmts;
    uint32_t fmt_count = 0u;
    LnvResult lr;

    lnv_strbuf_init(&fmts, p->allocator);
    lr = lnv_platform_clipboard_list_formats(p, &fmts, &fmt_count);
    if (lr == LNV_OK) {
        size_t pos = 0u;
        while (pos < fmts.len) {
            const char *entry = fmts.data + pos;
            size_t avail = fmts.len - pos;
            size_t elen = 0u;
            while (elen < avail && entry[elen] != '\0') ++elen;
            if (elen > 6u && memcmp(entry, "image/", 6u) == 0 &&
                !(elen == 9u && memcmp(entry, "image/bmp", 9u) == 0)) {
                char found[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
                size_t copy_n = elen < LNV_CLIPBOARD_MAX_MIME_LEN ? elen : LNV_CLIPBOARD_MAX_MIME_LEN;
                memcpy(found, entry, copy_n);
                found[copy_n] = '\0';
                lnv_strbuf_destroy(&fmts);
                return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                          "%s: clipboard has non-BMP image format '%s' (read via lnv_platform_clipboard_get_data)",
                                          fn, found);
            }
            pos += elen + (elen < avail ? 1u : 0u);
        }
        lnv_strbuf_destroy(&fmts);
        return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "%s: image/bmp is not on the clipboard", fn);
    }
    lnv_strbuf_destroy(&fmts);

    if (lr == LNV_ERR_OUT_OF_MEMORY || lr == LNV_ERR_BUSY) return lr;

    /* Fallback when backend omits list_formats (e.g., minimal host services): probe common image MIMEs. */
    {
        static const char *const probes[] = {
            "image/png", "image/tiff", "image/jpeg", "image/webp", "image/gif"
        };
        size_t i;
        for (i = 0u; i < sizeof(probes) / sizeof(probes[0]); ++i) {
            if (lnv_platform_clipboard_has_format(p, probes[i])) {
                return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                          "%s: clipboard has non-BMP image format '%s' (read via lnv_platform_clipboard_get_data)",
                                          fn, probes[i]);
            }
        }
    }
    return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "%s: image/bmp is not on the clipboard", fn);
}

void lnv_bmp_write_(uint8_t *bmp, uint32_t width, uint32_t height, const uint8_t *rgba8)
{
    const size_t header_bytes = LNV_BMP_HEADER_, row_bytes = (size_t)width * 4u, pixel_bytes = row_bytes * height;
    const size_t bmp_bytes = header_bytes + pixel_bytes;
    uint8_t *dib, *dst_pixels;
    uint32_t y;
    /* 14-byte BITMAPFILEHEADER */
    memset(bmp, 0, header_bytes);
    bmp[0] = (uint8_t)'B';
    bmp[1] = (uint8_t)'M';
    lnv_bmp_wr_u32_(bmp + 2u, (uint32_t)bmp_bytes);
    lnv_bmp_wr_u16_(bmp + 6u, 0u);
    lnv_bmp_wr_u16_(bmp + 8u, 0u);
    lnv_bmp_wr_u32_(bmp + 10u, (uint32_t)header_bytes);

    /* 124-byte BITMAPV5HEADER (BI_BITFIELDS, 32bpp BGRA masks, bottom-up biHeight > 0) */
    dib = bmp + LNV_BMP_FILE_HDR_SIZE_;
    lnv_bmp_wr_u32_(dib + 0u, LNV_BMP_V5_HDR_SIZE_);
    lnv_bmp_wr_u32_(dib + 4u, width);
    lnv_bmp_wr_u32_(dib + 8u, height); /* positive = bottom-up */
    lnv_bmp_wr_u16_(dib + 12u, 1u);    /* bV5Planes */
    lnv_bmp_wr_u16_(dib + 14u, 32u);   /* bV5BitCount */
    lnv_bmp_wr_u32_(dib + 16u, LNV_BMP_BI_BITFIELDS_);
    lnv_bmp_wr_u32_(dib + 20u, (uint32_t)pixel_bytes);
    lnv_bmp_wr_u32_(dib + 40u, 0x00FF0000u); /* bV5RedMask */
    lnv_bmp_wr_u32_(dib + 44u, 0x0000FF00u); /* bV5GreenMask */
    lnv_bmp_wr_u32_(dib + 48u, 0x000000FFu); /* bV5BlueMask */
    lnv_bmp_wr_u32_(dib + 52u, 0xFF000000u); /* bV5AlphaMask */
    lnv_bmp_wr_u32_(dib + 56u, LNV_BMP_LCS_SRGB_);

    /* Bottom-up rows, RGBA8 -> BGRA8 */
    dst_pixels = bmp + header_bytes;
    for (y = 0u; y < height; ++y) {
        const uint8_t *src_row = rgba8 + (size_t)(height - 1u - y) * row_bytes;
        uint8_t *dst_row = dst_pixels + (size_t)y * row_bytes;
        uint32_t x;
        for (x = 0u; x < width; ++x) {
            size_t o = (size_t)x * 4u;
            dst_row[o + 0u] = src_row[o + 2u]; /* B */
            dst_row[o + 1u] = src_row[o + 1u]; /* G */
            dst_row[o + 2u] = src_row[o + 0u]; /* R */
            dst_row[o + 3u] = src_row[o + 3u]; /* A */
        }
    }
}

LnvResult lnv_platform_clipboard_set_image_rgba8(LnvPlatform *platform,
                                                 uint32_t width, uint32_t height,
                                                 const uint8_t *rgba8)
{
    static const char fn[] = "lnv_platform_clipboard_set_image_rgba8";
    size_t row_bytes = 0u;
    size_t pixel_bytes = 0u;
    const size_t header_bytes = LNV_BMP_HEADER_;
    size_t bmp_bytes = 0u;
    uint8_t *bmp;
    LnvClipboardItem item;
    LnvResult r;

    LNV_VERIFY_ARG(platform != NULL && rgba8 != NULL);
    r = lnv_bmp_enter_(platform, fn);
    if (r != LNV_OK) return r;
    if (width == 0u || height == 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: image dimensions must be non-zero (%ux%u)",
                                  fn, (unsigned)width, (unsigned)height);
    }
    if (width > LNV_BMP_MAX_DIM_ || height > LNV_BMP_MAX_DIM_) {
        return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                  "%s: image dimensions %ux%u exceed maximum %u",
                                  fn, (unsigned)width, (unsigned)height, (unsigned)LNV_BMP_MAX_DIM_);
    }
    if (lnv_mul_overflow_size((size_t)width, 4u, &row_bytes) ||
        lnv_mul_overflow_size(row_bytes, (size_t)height, &pixel_bytes) ||
        lnv_add_overflow_size(header_bytes, pixel_bytes, &bmp_bytes)) {
        return lnv_platform_fail_(platform, LNV_ERR_OVERFLOW, "%s: BMP buffer size overflow", fn);
    }
    if (pixel_bytes > (size_t)LNV_CLIPBOARD_MAX_BYTES || bmp_bytes > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
        return lnv_platform_fail_(platform, LNV_ERR_LIMIT_EXCEEDED,
                                  "%s: encoded BMP (%zu bytes) exceeds %u byte clipboard limit",
                                  fn, bmp_bytes, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
    }
    if (platform->be->clipboard_set_data == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_UNSUPPORTED, "%s: not supported by the %s backend",
                                  fn, platform->be->name);
    }

    bmp = (uint8_t *)lnv_alloc(platform->allocator, bmp_bytes, 1u);
    if (bmp == NULL) {
        return lnv_platform_fail_(platform, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory allocating %zu-byte BMP",
                                  fn, bmp_bytes);
    }

    lnv_bmp_write_(bmp, width, height, rgba8);
    item.mime_type = "image/bmp";
    item.data = bmp;
    item.size = bmp_bytes;
    r = lnv_platform_clipboard_set_data(platform, &item, 1u);
    lnv_free(platform->allocator, bmp, bmp_bytes, 1u);
    return r;
}

LnvResult lnv_bmp_decode_(LnvPlatform *p, const uint8_t *bmp, size_t bmp_size,
                          LnvClipboardImage *out_image, const char *fn)
{
    uint32_t bf_off_bits;
    uint32_t bi_size;
    int32_t raw_w;
    int32_t raw_h;
    uint16_t planes;
    uint16_t bpp;
    uint32_t compression;
    bool top_down;
    uint32_t width;
    uint32_t height;
    size_t min_off_bits;
    size_t bits_per_row = 0u;
    size_t bits_padded = 0u;
    size_t src_stride = 0u;
    size_t src_pixel_bytes = 0u;
    size_t required_bmp_bytes = 0u;
    size_t dst_row_bytes = 0u;
    size_t out_bytes = 0u;
    const uint8_t *dib;
    LnvBmpChannelMask_ rm, gm, bm, am;
    uint8_t *rgba;
    uint32_t dst_y;

    memset(&rm, 0, sizeof(rm));
    memset(&gm, 0, sizeof(gm));
    memset(&bm, 0, sizeof(bm));
    memset(&am, 0, sizeof(am));

    if (bmp == NULL || bmp_size < LNV_BMP_FILE_HDR_SIZE_ + LNV_BMP_INFO_HDR_SIZE_) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: BMP payload (%zu bytes) is truncated or lacks file/DIB headers",
                                  fn, bmp_size);
    }
    if (bmp[0] != (uint8_t)'B' || bmp[1] != (uint8_t)'M') {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: payload does not start with BMP 'BM' file header", fn);
    }

    bf_off_bits = lnv_bmp_rd_u32_(bmp + 10u);
    dib = bmp + LNV_BMP_FILE_HDR_SIZE_;
    bi_size = lnv_bmp_rd_u32_(dib + 0u);
    if (bi_size == 12u || bi_size == 52u || bi_size == 56u || bi_size == 64u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "%s: unsupported DIB header size %u (expected 40, 108, or 124)",
                                  fn, (unsigned)bi_size);
    }
    if (bi_size != LNV_BMP_INFO_HDR_SIZE_ &&
        bi_size != LNV_BMP_V4_HDR_SIZE_ &&
        bi_size != LNV_BMP_V5_HDR_SIZE_) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: invalid DIB header size %u", fn, (unsigned)bi_size);
    }
    if ((size_t)bi_size > bmp_size - LNV_BMP_FILE_HDR_SIZE_) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: DIB header size %u exceeds payload (%zu bytes)",
                                  fn, (unsigned)bi_size, bmp_size);
    }

    raw_w = (int32_t)lnv_bmp_rd_u32_(dib + 4u);
    raw_h = (int32_t)lnv_bmp_rd_u32_(dib + 8u);
    planes = lnv_bmp_rd_u16_(dib + 12u);
    bpp = lnv_bmp_rd_u16_(dib + 14u);
    compression = lnv_bmp_rd_u32_(dib + 16u);

    if (planes != 1u) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: invalid BMP plane count %u (must be 1)", fn, (unsigned)planes);
    }
    if (raw_w <= 0 || raw_h == 0 || raw_h == INT32_MIN) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: invalid BMP dimensions (%d x %d)", fn, (int)raw_w, (int)raw_h);
    }
    top_down = (raw_h < 0);
    width = (uint32_t)raw_w;
    height = top_down ? (uint32_t)(-(int64_t)raw_h) : (uint32_t)raw_h;
    if (width > LNV_BMP_MAX_DIM_ || height > LNV_BMP_MAX_DIM_) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                  "%s: BMP dimensions %ux%u exceed maximum %u",
                                  fn, (unsigned)width, (unsigned)height, (unsigned)LNV_BMP_MAX_DIM_);
    }

    if (compression == LNV_BMP_BI_RLE8_ || compression == LNV_BMP_BI_RLE4_ ||
        compression == LNV_BMP_BI_JPEG_ || compression == LNV_BMP_BI_PNG_ ||
        compression == LNV_BMP_BI_ALPHABITF_) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "%s: unsupported BMP compression %u", fn, (unsigned)compression);
    }
    if (compression != LNV_BMP_BI_RGB_ && compression != LNV_BMP_BI_BITFIELDS_) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: unknown BMP compression %u", fn, (unsigned)compression);
    }

    if (bpp == 1u || bpp == 2u || bpp == 4u || bpp == 8u || bpp == 16u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "%s: unsupported BMP bit depth %u (expected 24 or 32)",
                                  fn, (unsigned)bpp);
    }
    if (compression == LNV_BMP_BI_RGB_) {
        if (bpp != 24u && bpp != 32u) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                      "%s: invalid BI_RGB bit depth %u", fn, (unsigned)bpp);
        }
        min_off_bits = LNV_BMP_FILE_HDR_SIZE_ + (size_t)bi_size;
    } else {
        /* BI_BITFIELDS: 32bpp only (16bpp already rejected above as UNSUPPORTED). */
        uint32_t r_mask = 0u, g_mask = 0u, b_mask = 0u, a_mask = 0u;
        if (bpp != 32u) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                      "%s: BI_BITFIELDS requires 32bpp (got %u)", fn, (unsigned)bpp);
        }
        if (bi_size == LNV_BMP_INFO_HDR_SIZE_) {
            min_off_bits = LNV_BMP_FILE_HDR_SIZE_ + LNV_BMP_INFO_HDR_SIZE_ + 12u;
            if (bmp_size < min_off_bits) {
                return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                          "%s: truncated BI_BITFIELDS mask table", fn);
            }
            r_mask = lnv_bmp_rd_u32_(dib + 40u);
            g_mask = lnv_bmp_rd_u32_(dib + 44u);
            b_mask = lnv_bmp_rd_u32_(dib + 48u);
            a_mask = 0u;
        } else {
            /* BITMAPV4HEADER (108B) or BITMAPV5HEADER (124B): masks are embedded at dib + 40..55. */
            min_off_bits = LNV_BMP_FILE_HDR_SIZE_ + (size_t)bi_size;
            r_mask = lnv_bmp_rd_u32_(dib + 40u);
            g_mask = lnv_bmp_rd_u32_(dib + 44u);
            b_mask = lnv_bmp_rd_u32_(dib + 48u);
            a_mask = lnv_bmp_rd_u32_(dib + 52u);
        }
        if (r_mask == 0u || g_mask == 0u || b_mask == 0u) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                      "%s: BI_BITFIELDS has zero RGB channel mask", fn);
        }
        if ((r_mask & g_mask) != 0u || (r_mask & b_mask) != 0u || (g_mask & b_mask) != 0u ||
            (a_mask & (r_mask | g_mask | b_mask)) != 0u) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                      "%s: BI_BITFIELDS channel masks overlap", fn);
        }
        if (!lnv_bmp_parse_mask_(r_mask, &rm) || !lnv_bmp_parse_mask_(g_mask, &gm) ||
            !lnv_bmp_parse_mask_(b_mask, &bm) || !lnv_bmp_parse_mask_(a_mask, &am)) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                      "%s: BI_BITFIELDS channel mask is non-contiguous", fn);
        }
    }

    if ((size_t)bf_off_bits < min_off_bits || (size_t)bf_off_bits > bmp_size) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: invalid BMP bfOffBits %u (min=%zu, payload=%zu)",
                                  fn, (unsigned)bf_off_bits, min_off_bits, bmp_size);
    }

    /* Overflow-checked row stride & pixel bounds (RFC-0026 §3.2). */
    if (lnv_mul_overflow_size((size_t)width, (size_t)bpp, &bits_per_row) ||
        lnv_add_overflow_size(bits_per_row, 31u, &bits_padded) ||
        lnv_mul_overflow_size(bits_padded / 32u, 4u, &src_stride) ||
        lnv_mul_overflow_size(src_stride, (size_t)height, &src_pixel_bytes) ||
        lnv_add_overflow_size((size_t)bf_off_bits, src_pixel_bytes, &required_bmp_bytes)) {
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "%s: BMP pixel offset/stride overflow", fn);
    }
    if (required_bmp_bytes > bmp_size) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "%s: truncated BMP pixel data (need %zu bytes, have %zu)",
                                  fn, required_bmp_bytes, bmp_size);
    }

    if (lnv_mul_overflow_size((size_t)width, 4u, &dst_row_bytes) ||
        lnv_mul_overflow_size(dst_row_bytes, (size_t)height, &out_bytes)) {
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "%s: RGBA8 output size overflow", fn);
    }
    if (out_bytes > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                  "%s: decoded RGBA8 image (%zu bytes) exceeds %u byte limit",
                                  fn, out_bytes, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
    }

    rgba = (uint8_t *)lnv_platform_clip_alloc_(p, out_bytes, 1u);
    if (rgba == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                  "%s: out of memory allocating %zu-byte RGBA8 buffer", fn, out_bytes);
    }

    if (bpp == 24u) {
        for (dst_y = 0u; dst_y < height; ++dst_y) {
            uint32_t src_y = top_down ? dst_y : (height - 1u - dst_y);
            const uint8_t *src_row = bmp + (size_t)bf_off_bits + (size_t)src_y * src_stride;
            uint8_t *dst_row = rgba + (size_t)dst_y * dst_row_bytes;
            uint32_t x;
            for (x = 0u; x < width; ++x) {
                size_t so = (size_t)x * 3u;
                size_t doff = (size_t)x * 4u;
                dst_row[doff + 0u] = src_row[so + 2u]; /* R */
                dst_row[doff + 1u] = src_row[so + 1u]; /* G */
                dst_row[doff + 2u] = src_row[so + 0u]; /* B */
                dst_row[doff + 3u] = 255u;             /* A */
            }
        }
    } else if (compression == LNV_BMP_BI_RGB_) {
        bool any_nonzero_alpha = false;
        for (dst_y = 0u; dst_y < height; ++dst_y) {
            uint32_t src_y = top_down ? dst_y : (height - 1u - dst_y);
            const uint8_t *src_row = bmp + (size_t)bf_off_bits + (size_t)src_y * src_stride;
            uint8_t *dst_row = rgba + (size_t)dst_y * dst_row_bytes;
            uint32_t x;
            for (x = 0u; x < width; ++x) {
                size_t o = (size_t)x * 4u;
                uint8_t a = src_row[o + 3u];
                if (a != 0u) any_nonzero_alpha = true;
                dst_row[o + 0u] = src_row[o + 2u]; /* R */
                dst_row[o + 1u] = src_row[o + 1u]; /* G */
                dst_row[o + 2u] = src_row[o + 0u]; /* B */
                dst_row[o + 3u] = a;               /* A */
            }
        }
        /* RFC-0026 §3.2: legacy 32bpp BI_RGB with all-zero alpha promotes to opaque A = 255. */
        if (!any_nonzero_alpha) {
            size_t i;
            for (i = 3u; i < out_bytes; i += 4u) rgba[i] = 255u;
        }
    } else {
        /* 32bpp BI_BITFIELDS */
        bool fast_bgra = (rm.mask == 0x00FF0000u && gm.mask == 0x0000FF00u && bm.mask == 0x000000FFu &&
                          (am.mask == 0xFF000000u || am.mask == 0u));
        for (dst_y = 0u; dst_y < height; ++dst_y) {
            uint32_t src_y = top_down ? dst_y : (height - 1u - dst_y);
            const uint8_t *src_row = bmp + (size_t)bf_off_bits + (size_t)src_y * src_stride;
            uint8_t *dst_row = rgba + (size_t)dst_y * dst_row_bytes;
            uint32_t x;
            if (fast_bgra) {
                bool keep_alpha = (am.mask == 0xFF000000u);
                for (x = 0u; x < width; ++x) {
                    size_t o = (size_t)x * 4u;
                    dst_row[o + 0u] = src_row[o + 2u];
                    dst_row[o + 1u] = src_row[o + 1u];
                    dst_row[o + 2u] = src_row[o + 0u];
                    dst_row[o + 3u] = keep_alpha ? src_row[o + 3u] : 255u;
                }
            } else {
                for (x = 0u; x < width; ++x) {
                    size_t o = (size_t)x * 4u;
                    uint32_t px = lnv_bmp_rd_u32_(src_row + o);
                    dst_row[o + 0u] = lnv_bmp_extract_channel_(px, &rm);
                    dst_row[o + 1u] = lnv_bmp_extract_channel_(px, &gm);
                    dst_row[o + 2u] = lnv_bmp_extract_channel_(px, &bm);
                    dst_row[o + 3u] = (am.bits != 0u) ? lnv_bmp_extract_channel_(px, &am) : 255u;
                }
            }
        }
    }

    out_image->width = width;
    out_image->height = height;
    out_image->rgba8 = rgba;
    return LNV_OK;
}

LnvResult lnv_platform_clipboard_get_image_rgba8(LnvPlatform *platform, LnvClipboardImage *out_image)
{
    static const char fn[] = "lnv_platform_clipboard_get_image_rgba8";
    uint8_t *bmp = NULL;
    size_t bmp_size = 0u;
    LnvResult r;

    if (out_image != NULL) memset(out_image, 0, sizeof(*out_image));
    LNV_VERIFY_ARG(platform != NULL && out_image != NULL);
    r = lnv_bmp_enter_(platform, fn);
    if (r != LNV_OK) return r;

    r = lnv_platform_clipboard_get_data(platform, "image/bmp", &bmp, &bmp_size);
    if (r == LNV_ERR_NOT_FOUND) {
        return lnv_bmp_classify_missing_(platform, fn);
    }
    if (r != LNV_OK) return r;

    r = lnv_bmp_decode_(platform, bmp, bmp_size, out_image, fn);
    lnv_platform_clipboard_free(platform, bmp);
    if (r != LNV_OK) {
        memset(out_image, 0, sizeof(*out_image));
    }
    return r;
}
