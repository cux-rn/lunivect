/*
 * Lunivect Image - PNG and JPEG decoding with Wuffs, plus format detection, header parsing,
 * and on-demand codec dispatch for GIF and WebP (T1-IMG-01, RFC-0004, RFC-0049, ADR-0011).
 * SPDX-License-Identifier: MIT
 *
 * Wuffs is compiled into this translation unit with every function static, so the library exports
 * no wuffs_* symbols (a host may link its own Wuffs). GIF and WebP live in separate translation
 * units (codec_gif.c, codec_webp.c) so programs using only PNG and JPEG do not link them; in
 * single-TU amalgamation/unity builds all required Wuffs modules are enabled once here.
 */
#include "image_internal.h"

#include <string.h>

#define WUFFS_IMPLEMENTATION
#define WUFFS_CONFIG__STATIC_FUNCTIONS
#define WUFFS_CONFIG__MODULES
#define WUFFS_CONFIG__MODULE__BASE
#define WUFFS_CONFIG__MODULE__ADLER32
#define WUFFS_CONFIG__MODULE__CRC32
#define WUFFS_CONFIG__MODULE__DEFLATE
#define WUFFS_CONFIG__MODULE__ZLIB
#define WUFFS_CONFIG__MODULE__PNG
#define WUFFS_CONFIG__MODULE__JPEG
#if defined(LNV_AMALGAMATION) || defined(LNV_UNITY_IMAGE)
#  define WUFFS_CONFIG__MODULE__LZW
#  define WUFFS_CONFIG__MODULE__GIF
#  define WUFFS_CONFIG__MODULE__VP8
#  define WUFFS_CONFIG__MODULE__WEBP
#endif
#include <wuffs-v0.4.c>

typedef struct LnvImageDecoder_ {
    const LnvAllocator *allocator;
    void *mem;
    size_t mem_size;
    LnvImageFormat format;
} LnvImageDecoder_;

static uint16_t lnv_image_le16_(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t lnv_image_le24_(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static uint32_t lnv_image_le32_(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t lnv_image_be32_(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

/*
 * The concrete decoders are called directly, not through Wuffs' generic wuffs_base__image_decoder
 * interface: that one calls them through function pointers of another type (a vtable of
 * void*-taking functions), which UBSan's -fsanitize=function reports as undefined behaviour.
 */
static wuffs_base__status lnv_image_wuffs_config_(LnvImageDecoder_ *d, wuffs_base__image_config *ic, wuffs_base__io_buffer *src)
{
    if (d->format == LNV_IMAGE_FORMAT_PNG) return wuffs_png__decoder__decode_image_config((wuffs_png__decoder *)d->mem, ic, src);
    return wuffs_jpeg__decoder__decode_image_config((wuffs_jpeg__decoder *)d->mem, ic, src);
}

static uint64_t lnv_image_wuffs_workbuf_len_(const LnvImageDecoder_ *d)
{
    if (d->format == LNV_IMAGE_FORMAT_PNG) return wuffs_png__decoder__workbuf_len((const wuffs_png__decoder *)d->mem).max_incl;
    return wuffs_jpeg__decoder__workbuf_len((const wuffs_jpeg__decoder *)d->mem).max_incl;
}

static wuffs_base__status lnv_image_wuffs_frame_(LnvImageDecoder_ *d, wuffs_base__pixel_buffer *pb, wuffs_base__io_buffer *src,
                                                 wuffs_base__slice_u8 work)
{
    if (d->format == LNV_IMAGE_FORMAT_PNG) {
        return wuffs_png__decoder__decode_frame((wuffs_png__decoder *)d->mem, pb, src, WUFFS_BASE__PIXEL_BLEND__SRC, work, NULL);
    }
    return wuffs_jpeg__decoder__decode_frame((wuffs_jpeg__decoder *)d->mem, pb, src, WUFFS_BASE__PIXEL_BLEND__SRC, work, NULL);
}

LnvImageFormat lnv_image_detect(const void *data, size_t size)
{
    static const unsigned char png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    const unsigned char *p = (const unsigned char *)data;
    if (p == NULL) return LNV_IMAGE_FORMAT_UNKNOWN;
    if (size >= 8u && memcmp(p, png_sig, 8u) == 0) return LNV_IMAGE_FORMAT_PNG;
    if (size >= 3u && p[0] == 0xFFu && p[1] == 0xD8u && p[2] == 0xFFu) return LNV_IMAGE_FORMAT_JPEG;
    if (size >= 6u && (memcmp(p, "GIF87a", 6u) == 0 || memcmp(p, "GIF89a", 6u) == 0)) return LNV_IMAGE_FORMAT_GIF;
    if (size >= 12u && memcmp(p, "RIFF", 4u) == 0 && memcmp(p + 8, "WEBP", 4u) == 0) return LNV_IMAGE_FORMAT_WEBP;
    return LNV_IMAGE_FORMAT_UNKNOWN;
}

LnvResult lnv_image_check_dims_(LnvContext *ctx, const char *fn, uint32_t w, uint32_t h,
                                const LnvImageLimits *limits, uint32_t def_max_dim, uint64_t def_max_px,
                                size_t *out_row, size_t *out_bytes)
{
    uint32_t max_w = (limits != NULL && limits->max_width != 0u) ? limits->max_width : def_max_dim;
    uint32_t max_h = (limits != NULL && limits->max_height != 0u) ? limits->max_height : def_max_dim;
    uint64_t max_px = (limits != NULL && limits->max_pixels != 0u) ? limits->max_pixels : def_max_px;
    uint64_t pixels = (uint64_t)w * (uint64_t)h;
    size_t row = 0u, bytes = 0u;
    if (w == 0u || h == 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: the image is empty (%ux%u)", fn, (unsigned)w, (unsigned)h);
    }
    if (w > max_w || h > max_h || pixels > max_px) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: %ux%u exceeds the limits (%ux%u, %llu pixels)", fn,
                                (unsigned)w, (unsigned)h, (unsigned)max_w, (unsigned)max_h, (unsigned long long)max_px);
    }
    if (lnv_mul_overflow_size((size_t)w, 4u, &row) || lnv_mul_overflow_size(row, (size_t)h, &bytes)) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: %ux%u does not fit in memory on this platform", fn,
                                (unsigned)w, (unsigned)h);
    }
    if (out_row != NULL) *out_row = row;
    if (out_bytes != NULL) *out_bytes = bytes;
    return LNV_OK;
}

LnvResult lnv_image_find_codec_(LnvContext *ctx, const char *fn, LnvImageFormat fmt,
                                const LnvImageCodec *const *codecs, uint32_t codec_count,
                                const LnvImageCodec **out_codec)
{
    uint32_t i;
    if (codec_count > LNV_IMAGE_MAX_CODECS_ || (codec_count > 0u && codecs == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec list (%u)", fn, (unsigned)codec_count);
    }
    for (i = 0u; i < codec_count; ++i) {
        if (codecs[i] == NULL || codecs[i]->magic != LNV_IMAGE_CODEC_MAGIC_) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec entry at index %u", fn, (unsigned)i);
        }
        if (codecs[i]->format == fmt) {
            if (out_codec != NULL) *out_codec = codecs[i];
            return LNV_OK;
        }
    }
    if (fmt == LNV_IMAGE_FORMAT_GIF) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: GIF: pass lnv_image_codec_gif() in codecs", fn);
    }
    if (fmt == LNV_IMAGE_FORMAT_WEBP) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: WebP: pass lnv_image_codec_webp() in codecs", fn);
    }
    return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: unsupported image format", fn);
}

/* Header-only GIF parser: reads logical screen dimensions and scans blocks for transparency
 * (GCE transparent flag or sub-rect frame smaller than the logical screen). */
LnvResult lnv_image_gif_info_(LnvContext *ctx, const char *fn, const unsigned char *p, size_t size, LnvImageInfo *out)
{
    uint32_t w, h;
    size_t off = 13u;
    bool has_alpha = false;
    if (size < 13u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated GIF header", fn);
    w = lnv_image_le16_(p + 6);
    h = lnv_image_le16_(p + 8);
    if (w == 0u || h == 0u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: empty GIF (%ux%u)", fn, w, h);
    if ((p[10] & 0x80u) != 0u) {
        size_t gct = 3u * ((size_t)1u << ((p[10] & 7u) + 1u));
        if (gct > size - off) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated GIF global colour table", fn);
        off += gct;
    }
    while (off < size) {
        unsigned char intro = p[off++];
        if (intro == 0x3Bu) break;
        if (intro == 0x21u) {
            unsigned char label;
            if (off >= size) break;
            label = p[off++];
            if (label == 0xF9u && off + 5u <= size && p[off] >= 4u) {
                if ((p[off + 1u] & 1u) != 0u) has_alpha = true;
            }
            while (off < size) {
                size_t blk = p[off++];
                if (blk == 0u) break;
                if (blk > size - off) { off = size; break; }
                off += blk;
            }
        } else if (intro == 0x2Cu) {
            uint32_t fx, fy, fw, fh;
            unsigned char packed;
            if (size - off < 9u) break;
            fx = lnv_image_le16_(p + off);
            fy = lnv_image_le16_(p + off + 2u);
            fw = lnv_image_le16_(p + off + 4u);
            fh = lnv_image_le16_(p + off + 6u);
            packed = p[off + 8u];
            off += 9u;
            if (fx != 0u || fy != 0u || fw < w || fh < h) has_alpha = true;
            if ((packed & 0x80u) != 0u) {
                size_t lct = 3u * ((size_t)1u << ((packed & 7u) + 1u));
                if (lct > size - off) break;
                off += lct;
            }
            if (off >= size) break;
            off++; /* LZW minimum code size */
            while (off < size) {
                size_t blk = p[off++];
                if (blk == 0u) break;
                if (blk > size - off) { off = size; break; }
                off += blk;
            }
        } else {
            break;
        }
    }
    out->format = LNV_IMAGE_FORMAT_GIF;
    out->width = w;
    out->height = h;
    out->has_alpha = has_alpha;
    return LNV_OK;
}

/* Header-only WebP parser: handles simple VP8 (lossy), VP8L (lossless), and extended VP8X. */
LnvResult lnv_image_webp_info_(LnvContext *ctx, const char *fn, const unsigned char *p, size_t size, LnvImageInfo *out)
{
    uint32_t ck_size, w = 0u, h = 0u;
    bool has_alpha = false;
    if (size < 20u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated WebP header", fn);
    ck_size = lnv_image_le32_(p + 16);
    if (memcmp(p + 12, "VP8 ", 4u) == 0) {
        if (ck_size < 10u || size < 30u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated VP8 header", fn);
        if ((p[20] & 1u) != 0u || p[23] != 0x9Du || p[24] != 0x01u || p[25] != 0x2Au) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: invalid VP8 keyframe header", fn);
        }
        w = (uint32_t)(lnv_image_le16_(p + 26) & 0x3FFFu);
        h = (uint32_t)(lnv_image_le16_(p + 28) & 0x3FFFu);
        has_alpha = false;
    } else if (memcmp(p + 12, "VP8L", 4u) == 0) {
        uint32_t bits;
        if (ck_size < 5u || size < 25u || p[20] != 0x2Fu) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: invalid VP8L header", fn);
        }
        bits = lnv_image_le32_(p + 21);
        w = (bits & 0x3FFFu) + 1u;
        h = ((bits >> 14) & 0x3FFFu) + 1u;
        has_alpha = ((bits >> 28) & 1u) != 0u;
    } else if (memcmp(p + 12, "VP8X", 4u) == 0) {
        if (ck_size < 10u || size < 30u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated VP8X header", fn);
        w = lnv_image_le24_(p + 24) + 1u;
        h = lnv_image_le24_(p + 27) + 1u;
        has_alpha = (p[20] & 0x10u) != 0u;
    } else {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: unknown WebP chunk", fn);
    }
    if (w == 0u || h == 0u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: empty WebP (%ux%u)", fn, w, h);
    out->format = LNV_IMAGE_FORMAT_WEBP;
    out->width = w;
    out->height = h;
    out->has_alpha = has_alpha;
    return LNV_OK;
}

/* A Wuffs error as a Lunivect result: "unsupported" variants are LNV_ERR_UNSUPPORTED, everything
 * else (bad data, truncation, a suspension on closed input) is LNV_ERR_INVALID_DATA. */
static LnvResult lnv_image_status_(LnvContext *ctx, const char *fn, wuffs_base__status st)
{
    const char *msg = wuffs_base__status__message(&st);
    LnvResult r = (msg != NULL && strstr(msg, "unsupported") != NULL) ? LNV_ERR_UNSUPPORTED : LNV_ERR_INVALID_DATA;
    return lnv_context_fail(ctx, r, "%s: %s", fn, msg != NULL ? msg : "decoder error");
}

static void lnv_image_decoder_free_(LnvImageDecoder_ *d)
{
    if (d->mem != NULL) lnv_free(d->allocator, d->mem, d->mem_size, LNV_IMAGE_DECODER_ALIGN_);
    d->mem = NULL;
}

/* Detect PNG/JPEG, create its decoder and read the header into `ic`. */
static LnvResult lnv_image_open_(LnvContext *ctx, const char *fn, const void *data, size_t size, LnvImageDecoder_ *d,
                                 wuffs_base__io_buffer *src, wuffs_base__image_config *ic)
{
    wuffs_base__status st;
    memset(d, 0, sizeof(*d));
    d->allocator = lnv_context_allocator(ctx);
    d->format = lnv_image_detect(data, size);
    if (d->format != LNV_IMAGE_FORMAT_PNG && d->format != LNV_IMAGE_FORMAT_JPEG) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: unsupported image format", fn);
    }
    d->mem_size = d->format == LNV_IMAGE_FORMAT_PNG ? sizeof__wuffs_png__decoder() : sizeof__wuffs_jpeg__decoder();
    d->mem = lnv_alloc(d->allocator, d->mem_size, LNV_IMAGE_DECODER_ALIGN_);
    if (d->mem == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (decoder)", fn);
    if (d->format == LNV_IMAGE_FORMAT_PNG) {
        st = wuffs_png__decoder__initialize((wuffs_png__decoder *)d->mem, d->mem_size, WUFFS_VERSION,
                                            WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    } else {
        st = wuffs_jpeg__decoder__initialize((wuffs_jpeg__decoder *)d->mem, d->mem_size, WUFFS_VERSION,
                                             WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    }
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(ctx, fn, st);
    /* closed = true: the whole file is here, so running out of data is an error, not a suspension */
    *src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)data, size, true);
    memset(ic, 0, sizeof(*ic));
    st = lnv_image_wuffs_config_(d, ic, src);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(ctx, fn, st);
    return LNV_OK;
}

/* Whether a PNG declares transparency: colour type 4 or 6 (grey or RGB with alpha), or a tRNS
 * chunk before the image data. Wuffs reports every palette image as possibly transparent, so this
 * reads the file itself; every chunk length is checked against the remaining bytes. */
static bool lnv_image_png_alpha_(const unsigned char *p, size_t size)
{
    size_t off = 8;
    if (size < 33) return false;   /* signature + IHDR; Wuffs has already accepted the header */
    if (p[25] == 4 || p[25] == 6) return true;
    while (size - off >= 12) {
        uint32_t len = lnv_image_be32_(p + off);
        const unsigned char *type = p + off + 4;
        if (memcmp(type, "IDAT", 4) == 0) return false;
        if (memcmp(type, "tRNS", 4) == 0) return true;
        if (len > size - off - 12) return false;
        off += 12u + (size_t)len;
    }
    return false;
}

static void lnv_image_fill_info_(const LnvImageDecoder_ *d, const void *data, size_t size, const wuffs_base__image_config *ic,
                                 LnvImageInfo *out)
{
    out->format = d->format;
    out->width = wuffs_base__pixel_config__width(&ic->pixcfg);
    out->height = wuffs_base__pixel_config__height(&ic->pixcfg);
    out->has_alpha = d->format == LNV_IMAGE_FORMAT_PNG && lnv_image_png_alpha_((const unsigned char *)data, size);   /* JPEG: none */
}

LnvResult lnv_image_info(LnvContext *ctx, const void *data, size_t size, LnvImageInfo *out_info)
{
    LnvImageFormat fmt;
    LnvImageDecoder_ d;
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    LnvResult r;
    LNV_VERIFY_ARG(out_info != NULL);
    memset(out_info, 0, sizeof(*out_info));
    LNV_VERIFY_ARG(ctx != NULL && (data != NULL || size == 0));
    fmt = lnv_image_detect(data, size);
    if (fmt == LNV_IMAGE_FORMAT_GIF) {
        return lnv_image_gif_info_(ctx, "lnv_image_info", (const unsigned char *)data, size, out_info);
    }
    if (fmt == LNV_IMAGE_FORMAT_WEBP) {
        return lnv_image_webp_info_(ctx, "lnv_image_info", (const unsigned char *)data, size, out_info);
    }
    r = lnv_image_open_(ctx, "lnv_image_info", data, size, &d, &src, &ic);
    if (r == LNV_OK) lnv_image_fill_info_(&d, data, size, &ic, out_info);
    lnv_image_decoder_free_(&d);
    return r;
}

LnvResult lnv_image_decode(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                           LnvImage *out_image)
{
    static const char fn[] = "lnv_image_decode";
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    LnvImageFormat fmt;
    LnvImageDecoder_ d;
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;
    LnvImageInfo info;
    uint64_t pixels, work_len = 0, work_cap;
    size_t row = 0, bytes = 0;
    uint8_t *px = NULL, *work = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(out_image != NULL);
    memset(out_image, 0, sizeof(*out_image));
    LNV_VERIFY_ARG(ctx != NULL && (data != NULL || size == 0));
    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvImageDecodeDesc, limits)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
        }
        dd.alpha = desc->alpha;
        dd.limits = desc->limits;
        if (LNV_DESC_HAS(desc, LnvImageDecodeDesc, codec_count)) {
            dd.codecs = desc->codecs;
            dd.codec_count = desc->codec_count;
        }
    }
    if (dd.alpha > LNV_IMAGE_ALPHA_PREMULTIPLIED) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown alpha mode %u", fn, (unsigned)dd.alpha);
    }
    if (dd.codec_count > LNV_IMAGE_MAX_CODECS_ || (dd.codec_count > 0u && dd.codecs == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec list (%u)", fn, (unsigned)dd.codec_count);
    }
    {
        uint32_t ci;
        for (ci = 0u; ci < dd.codec_count; ++ci) {
            if (dd.codecs[ci] == NULL || dd.codecs[ci]->magic != LNV_IMAGE_CODEC_MAGIC_) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec entry at index %u", fn, (unsigned)ci);
            }
        }
    }

    fmt = lnv_image_detect(data, size);
    if (fmt == LNV_IMAGE_FORMAT_GIF || fmt == LNV_IMAGE_FORMAT_WEBP) {
        const LnvImageCodec *codec = NULL;
        r = lnv_image_find_codec_(ctx, fn, fmt, dd.codecs, dd.codec_count, &codec);
        if (r != LNV_OK) return r;
        return codec->decode_still(ctx, fn, data, size, &dd, out_image);
    }

    r = lnv_image_open_(ctx, fn, data, size, &d, &src, &ic);
    if (r != LNV_OK) {
        lnv_image_decoder_free_(&d);
        return r;
    }
    lnv_image_fill_info_(&d, data, size, &ic, &info);
    pixels = (uint64_t)info.width * (uint64_t)info.height;
    r = lnv_image_check_dims_(ctx, fn, info.width, info.height, &dd.limits,
                              LNV_IMAGE_DEFAULT_MAX_DIMENSION, LNV_IMAGE_DEFAULT_MAX_PIXELS, &row, &bytes);
    if (r == LNV_OK) {
        work_len = lnv_image_wuffs_workbuf_len_(&d);
        work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED_) / LNV_IMAGE_WORK_PER_PIXEL_
                       ? UINT64_MAX
                       : pixels * LNV_IMAGE_WORK_PER_PIXEL_ + LNV_IMAGE_WORK_FIXED_;
        if (work_len > work_cap || work_len > (uint64_t)SIZE_MAX) {
            r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: the decoder asks for %llu bytes of work memory", fn,
                                 (unsigned long long)work_len);
        }
    }
    if (r == LNV_OK) {
        px = (uint8_t *)lnv_alloc(d.allocator, bytes, 16);
        work = work_len != 0 ? (uint8_t *)lnv_alloc(d.allocator, (size_t)work_len, 16) : NULL;
        if (px == NULL || (work_len != 0 && work == NULL)) {
            r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%ux%u)", fn, (unsigned)info.width,
                                 (unsigned)info.height);
        }
    }
    if (r == LNV_OK) {
        /* A malformed file can decode "successfully" without every pixel being written (found by
         * fuzz_image_jpeg; tests/image/data/unwritten_pixels.jpg): start from transparent black, or
         * opaque black for JPEG, which has no alpha, so that no old heap contents reach the image. */
        memset(px, 0, bytes);
        if (d.format == LNV_IMAGE_FORMAT_JPEG) {
            size_t i;
            for (i = 3; i < bytes; i += 4) px[i] = 255u;
        }
        wuffs_base__pixel_config__set(&ic.pixcfg, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL, WUFFS_BASE__PIXEL_SUBSAMPLING__NONE,
                                      info.width, info.height);
        st = wuffs_base__pixel_buffer__set_from_slice(&pb, &ic.pixcfg, wuffs_base__make_slice_u8(px, bytes));
        if (wuffs_base__status__is_ok(&st)) {
            st = lnv_image_wuffs_frame_(&d, &pb, &src, wuffs_base__make_slice_u8(work, (size_t)work_len));
        }
        if (!wuffs_base__status__is_ok(&st)) r = lnv_image_status_(ctx, fn, st);
    }
    if (work != NULL) lnv_free(d.allocator, work, (size_t)work_len, 16);
    lnv_image_decoder_free_(&d);
    if (r != LNV_OK) {
        if (px != NULL) lnv_free(d.allocator, px, bytes, 16);
        return r;
    }
    if (dd.alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED && info.has_alpha) lnv_image_premultiply_rgba8(px, (size_t)pixels);
    out_image->width = info.width;
    out_image->height = info.height;
    out_image->stride = (uint32_t)row;
    out_image->alpha = dd.alpha;
    out_image->pixels = px;
    out_image->pixels_size = bytes;
    out_image->allocator = d.allocator;
    return LNV_OK;
}

void lnv_image_free(LnvImage *image)
{
    if (image == NULL) return;
    if (image->pixels != NULL && image->allocator != NULL) lnv_free(image->allocator, image->pixels, image->pixels_size, 16);
    memset(image, 0, sizeof(*image));
}

void lnv_image_premultiply_rgba8(uint8_t *pixels, size_t pixel_count)
{
    size_t i;
    if (pixels == NULL) return;
    for (i = 0; i < pixel_count; ++i) {
        uint8_t *p = pixels + i * 4u;
        uint32_t a = p[3];
        if (a == 255u) continue;
        p[0] = (uint8_t)(((uint32_t)p[0] * a + 127u) / 255u);
        p[1] = (uint8_t)(((uint32_t)p[1] * a + 127u) / 255u);
        p[2] = (uint8_t)(((uint32_t)p[2] * a + 127u) / 255u);
    }
}
