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
#include "image_color.h"
#include "image_png.h"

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

/* A decoder of Wuffs. One table for each, and lnv_image_decode_png_ names only the first: a program that has pictures in its fonts and
 * reads none itself has no JPEG decoder in it (docs/decisions/2026-12-31-widget-groups.md). */
typedef struct LnvImageWuffs_ {
    LnvImageFormat format;
    size_t (*mem_size)(void);
    wuffs_base__status (*init)(void *mem, size_t mem_size);
    wuffs_base__status (*config)(void *mem, wuffs_base__image_config *ic, wuffs_base__io_buffer *src);
    uint64_t (*workbuf_len)(const void *mem);
    wuffs_base__status (*frame)(void *mem, wuffs_base__pixel_buffer *pb, wuffs_base__io_buffer *src, wuffs_base__slice_u8 work);
} LnvImageWuffs_;

typedef struct LnvImageDecoder_ {
    const LnvAllocator *allocator;
    const LnvImageWuffs_ *w;
    void *mem;
    size_t mem_size;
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
 * Not Wuffs' generic wuffs_base__image_decoder interface: that one calls the decoders through function pointers of another type (a
 * vtable of void*-taking functions), which UBSan's -fsanitize=function reports as undefined behaviour.
 */
static size_t lnv_image_png_mem_size_(void) { return sizeof__wuffs_png__decoder(); }

static wuffs_base__status lnv_image_png_init_(void *mem, size_t mem_size)
{
    return wuffs_png__decoder__initialize((wuffs_png__decoder *)mem, mem_size, WUFFS_VERSION, WUFFS_INITIALIZE__DEFAULT_OPTIONS);
}

static wuffs_base__status lnv_image_png_config_(void *mem, wuffs_base__image_config *ic, wuffs_base__io_buffer *src)
{
    return wuffs_png__decoder__decode_image_config((wuffs_png__decoder *)mem, ic, src);
}

static uint64_t lnv_image_png_workbuf_len_(const void *mem)
{
    return wuffs_png__decoder__workbuf_len((const wuffs_png__decoder *)mem).max_incl;
}

static wuffs_base__status lnv_image_png_frame_(void *mem, wuffs_base__pixel_buffer *pb, wuffs_base__io_buffer *src, wuffs_base__slice_u8 work)
{
    return wuffs_png__decoder__decode_frame((wuffs_png__decoder *)mem, pb, src, WUFFS_BASE__PIXEL_BLEND__SRC, work, NULL);
}

static const LnvImageWuffs_ lnv_image_wuffs_png_ = {
    LNV_IMAGE_FORMAT_PNG, lnv_image_png_mem_size_, lnv_image_png_init_, lnv_image_png_config_, lnv_image_png_workbuf_len_, lnv_image_png_frame_,
};

static size_t lnv_image_jpeg_mem_size_(void) { return sizeof__wuffs_jpeg__decoder(); }

static wuffs_base__status lnv_image_jpeg_init_(void *mem, size_t mem_size)
{
    return wuffs_jpeg__decoder__initialize((wuffs_jpeg__decoder *)mem, mem_size, WUFFS_VERSION, WUFFS_INITIALIZE__DEFAULT_OPTIONS);
}

static wuffs_base__status lnv_image_jpeg_config_(void *mem, wuffs_base__image_config *ic, wuffs_base__io_buffer *src)
{
    return wuffs_jpeg__decoder__decode_image_config((wuffs_jpeg__decoder *)mem, ic, src);
}

static uint64_t lnv_image_jpeg_workbuf_len_(const void *mem)
{
    return wuffs_jpeg__decoder__workbuf_len((const wuffs_jpeg__decoder *)mem).max_incl;
}

static wuffs_base__status lnv_image_jpeg_frame_(void *mem, wuffs_base__pixel_buffer *pb, wuffs_base__io_buffer *src, wuffs_base__slice_u8 work)
{
    return wuffs_jpeg__decoder__decode_frame((wuffs_jpeg__decoder *)mem, pb, src, WUFFS_BASE__PIXEL_BLEND__SRC, work, NULL);
}

static const LnvImageWuffs_ lnv_image_wuffs_jpeg_ = {
    LNV_IMAGE_FORMAT_JPEG, lnv_image_jpeg_mem_size_, lnv_image_jpeg_init_, lnv_image_jpeg_config_, lnv_image_jpeg_workbuf_len_, lnv_image_jpeg_frame_,
};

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

/* Over the blocks of an extension or of a frame, to behind the empty one that ends them, or to the end of the file. */
static size_t lnv_image_gif_skip_(const unsigned char *p, size_t size, size_t off)
{
    while (off < size) {
        const size_t block = p[off++];
        if (block == 0u) break;
        off = block > size - off ? size : off + block;
    }
    return off;
}

/* Goes through a GIF without decoding: its size, whether something in it is transparent, and how often it is shown (0: for ever). */
LnvResult lnv_image_gif_info_(LnvContext *ctx, const char *fn, const unsigned char *p, size_t size, LnvImageInfo *out, uint32_t *out_loops)
{
    uint32_t w, h, loops = 1u;
    size_t off = 13u;
    bool has_alpha = false, first = true;
    if (size < 13u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated GIF header", fn);
    w = lnv_image_le16_(p + 6);
    h = lnv_image_le16_(p + 8);
    if ((p[10] & 0x80u) != 0u) off += (size_t)3u << ((p[10] & 7u) + 1u);   /* the palette of all frames */
    while (off < size && (p[off] == 0x21u || p[off] == 0x2Cu)) {
        const unsigned char *b = p + off;
        const size_t left = size - off;
        if (b[0] == 0x21u) {
            if (left >= 5u && b[1] == 0xF9u && b[2] >= 4u && (b[3] & 1u) != 0u) has_alpha = true;
            /* An extension of Netscape, which all others have taken over: how often to do it again after the first time. */
            if (left >= 18u && b[1] == 0xFFu && b[2] == 11u &&
                (memcmp(b + 3, "NETSCAPE2.0", 11u) == 0 || memcmp(b + 3, "ANIMEXTS1.0", 11u) == 0)) {
                if (b[14] == 3u && b[15] == 1u) {
                    loops = lnv_image_le16_(b + 16);
                    if (loops != 0u) loops++;
                }
                off += 15u + (size_t)b[14];   /* Wuffs goes on even if this block is empty; both have to see the same frames */
            } else {
                off += 2u;
            }
            off = lnv_image_gif_skip_(p, size, off);
        } else {
            uint32_t x1, y1;
            if (left < 9u) break;   /* the size of the picture is known without the rest */
            x1 = (uint32_t)lnv_image_le16_(b + 1) + lnv_image_le16_(b + 5);
            y1 = (uint32_t)lnv_image_le16_(b + 3) + lnv_image_le16_(b + 7);
            if (first) {   /* as browsers do, and Wuffs */
                if (w < x1) w = x1;
                if (h < y1) h = y1;
                first = false;
            }
            if (b[1] != 0u || b[2] != 0u || b[3] != 0u || b[4] != 0u || x1 < w || y1 < h) has_alpha = true;
            if (left < 11u) break;
            off += 11u;   /* with the smallest code size */
            if ((b[9] & 0x80u) != 0u) off += (size_t)3u << ((b[9] & 7u) + 1u);
            off = lnv_image_gif_skip_(p, size, off);
        }
    }
    if (w == 0u || h == 0u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: empty GIF (%ux%u)", fn, (unsigned)w, (unsigned)h);
    out->format = LNV_IMAGE_FORMAT_GIF;
    out->width = w;
    out->height = h;
    out->has_alpha = has_alpha;
    if (out_loops != NULL) *out_loops = loops;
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
        has_alpha = (p[20] & 0x12u) != 0u;   /* has alpha, or moves: frames do not have to cover all of it */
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

/* Create the decoder `w` and read the header into `ic`. */
static LnvResult lnv_image_open_(LnvContext *ctx, const char *fn, const LnvImageWuffs_ *w, const void *data, size_t size, LnvImageDecoder_ *d,
                                 wuffs_base__io_buffer *src, wuffs_base__image_config *ic)
{
    wuffs_base__status st;
    memset(d, 0, sizeof(*d));
    d->allocator = lnv_context_allocator(ctx);
    d->w = w;
    d->mem_size = w->mem_size();
    d->mem = lnv_alloc(d->allocator, d->mem_size, LNV_IMAGE_DECODER_ALIGN_);
    if (d->mem == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (decoder)", fn);
    st = w->init(d->mem, d->mem_size);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(ctx, fn, st);
    /* closed = true: the whole file is here, so running out of data is an error, not a suspension */
    *src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)data, size, true);
    memset(ic, 0, sizeof(*ic));
    st = w->config(d->mem, ic, src);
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
    out->format = d->w->format;
    out->width = wuffs_base__pixel_config__width(&ic->pixcfg);
    out->height = wuffs_base__pixel_config__height(&ic->pixcfg);
    out->has_alpha = d->w->format == LNV_IMAGE_FORMAT_PNG && lnv_image_png_alpha_((const unsigned char *)data, size);   /* JPEG: none */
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
        return lnv_image_gif_info_(ctx, "lnv_image_info", (const unsigned char *)data, size, out_info, NULL);
    }
    if (fmt == LNV_IMAGE_FORMAT_WEBP) {
        return lnv_image_webp_info_(ctx, "lnv_image_info", (const unsigned char *)data, size, out_info);
    }
    if (fmt != LNV_IMAGE_FORMAT_PNG && fmt != LNV_IMAGE_FORMAT_JPEG) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "lnv_image_info: unsupported image format");
    }
    r = lnv_image_open_(ctx, "lnv_image_info", fmt == LNV_IMAGE_FORMAT_PNG ? &lnv_image_wuffs_png_ : &lnv_image_wuffs_jpeg_, data, size, &d, &src, &ic);
    if (r == LNV_OK) lnv_image_fill_info_(&d, data, size, &ic, out_info);
    lnv_image_decoder_free_(&d);
    return r;
}

static LnvResult lnv_image_check_desc_(LnvContext *ctx, const char *fn, const LnvImageDecodeDesc *dd)
{
    uint32_t ci;
    if (dd->alpha > LNV_IMAGE_ALPHA_PREMULTIPLIED) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown alpha mode %u", fn, (unsigned)dd->alpha);
    }
    if (dd->codec_count > LNV_IMAGE_MAX_CODECS_ || (dd->codec_count > 0u && dd->codecs == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec list (%u)", fn, (unsigned)dd->codec_count);
    }
    for (ci = 0u; ci < dd->codec_count; ++ci) {
        if (dd->codecs[ci] == NULL || dd->codecs[ci]->magic != LNV_IMAGE_CODEC_MAGIC_) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec entry at index %u", fn, (unsigned)ci);
        }
    }
    return LNV_OK;
}

/* A PNG or JPEG: as RGBA8, or with `deep` as BGRA with 16 bits per channel (PNG only, straight). `dd` is checked. */
static LnvResult lnv_image_decode_wuffs_(LnvContext *ctx, const char *fn, const LnvImageWuffs_ *w, const void *data, size_t size,
                                         const LnvImageDecodeDesc *dd, bool deep, LnvImage *out_image)
{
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
    r = lnv_image_open_(ctx, fn, w, data, size, &d, &src, &ic);
    if (r != LNV_OK) {
        lnv_image_decoder_free_(&d);
        return r;
    }
    lnv_image_fill_info_(&d, data, size, &ic, &info);
    pixels = (uint64_t)info.width * (uint64_t)info.height;
    r = lnv_image_check_dims_(ctx, fn, info.width, info.height, &dd->limits,
                              LNV_IMAGE_DEFAULT_MAX_DIMENSION, LNV_IMAGE_DEFAULT_MAX_PIXELS, &row, &bytes);
    if (r == LNV_OK && deep) {
        row *= 2u;
        if (row > UINT32_MAX || lnv_mul_overflow_size(bytes, 2u, &bytes)) {
            r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: %ux%u is too large", fn, (unsigned)info.width, (unsigned)info.height);
        }
    }
    if (r == LNV_OK) {
        work_len = w->workbuf_len(d.mem);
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
        if (w->format == LNV_IMAGE_FORMAT_JPEG) {
            size_t i;
            for (i = 3; i < bytes; i += 4) px[i] = 255u;
        }
        wuffs_base__pixel_config__set(&ic.pixcfg,
                                      deep ? WUFFS_BASE__PIXEL_FORMAT__BGRA_NONPREMUL_4X16LE : WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                      WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, info.width, info.height);
        st = wuffs_base__pixel_buffer__set_from_slice(&pb, &ic.pixcfg, wuffs_base__make_slice_u8(px, bytes));
        if (wuffs_base__status__is_ok(&st)) {
            st = w->frame(d.mem, &pb, &src, wuffs_base__make_slice_u8(work, (size_t)work_len));
        }
        if (!wuffs_base__status__is_ok(&st)) r = lnv_image_status_(ctx, fn, st);
    }
    if (work != NULL) lnv_free(d.allocator, work, (size_t)work_len, 16);
    lnv_image_decoder_free_(&d);
    if (r != LNV_OK) {
        if (px != NULL) lnv_free(d.allocator, px, bytes, 16);
        return r;
    }
    if (!deep && dd->alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED && info.has_alpha) lnv_image_premultiply_rgba8(px, (size_t)pixels);
    out_image->width = info.width;
    out_image->height = info.height;
    out_image->stride = (uint32_t)row;
    out_image->alpha = deep ? LNV_IMAGE_ALPHA_STRAIGHT : dd->alpha;
    out_image->pixels = px;
    out_image->pixels_size = bytes;
    out_image->allocator = d.allocator;
    return LNV_OK;
}

LnvResult lnv_image_decode(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                           LnvImage *out_image)
{
    static const char fn[] = "lnv_image_decode";
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    LnvImageFormat fmt;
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
        if (LNV_DESC_HAS(desc, LnvImageDecodeDesc, color)) dd.color = desc->color;
    }
    r = lnv_image_check_desc_(ctx, fn, &dd);
    if (r != LNV_OK) return r;
    if (dd.color != NULL) return dd.color->ops->decode(ctx, fn, data, size, &dd, out_image);

    fmt = lnv_image_detect(data, size);
    if (fmt == LNV_IMAGE_FORMAT_GIF || fmt == LNV_IMAGE_FORMAT_WEBP) {
        const LnvImageCodec *codec = NULL;
        r = lnv_image_find_codec_(ctx, fn, fmt, dd.codecs, dd.codec_count, &codec);
        if (r != LNV_OK) return r;
        return codec->decode_still(ctx, fn, data, size, &dd, out_image);
    }
    if (fmt != LNV_IMAGE_FORMAT_PNG && fmt != LNV_IMAGE_FORMAT_JPEG) return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: unsupported image format", fn);
    return lnv_image_decode_wuffs_(ctx, fn, fmt == LNV_IMAGE_FORMAT_PNG ? &lnv_image_wuffs_png_ : &lnv_image_wuffs_jpeg_, data, size, &dd, false,
                                   out_image);
}

/* Nothing here may name lnv_image_wuffs_jpeg_: the linker leaves the decoder out where only this is called. */
LnvResult lnv_image_decode_png_(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *dd, LnvImage *out_image)
{
    LnvResult r;
    memset(out_image, 0, sizeof(*out_image));
    r = lnv_image_check_desc_(ctx, fn, dd);
    if (r != LNV_OK) return r;
    if (lnv_image_detect(data, size) != LNV_IMAGE_FORMAT_PNG) return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: not a PNG", fn);
    return lnv_image_decode_wuffs_(ctx, fn, &lnv_image_wuffs_png_, data, size, dd, false, out_image);
}

LnvResult lnv_image_decode_png16_(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *dd,
                                  LnvImage *out_image)
{
    LnvResult r;
    memset(out_image, 0, sizeof(*out_image));
    r = lnv_image_check_desc_(ctx, fn, dd);
    return r == LNV_OK ? lnv_image_decode_wuffs_(ctx, fn, &lnv_image_wuffs_png_, data, size, dd, true, out_image) : r;
}

bool lnv_image_inflate_(const LnvAllocator *allocator, const uint8_t *src, size_t size, uint8_t *dst, size_t cap, size_t *out_size)
{
    const size_t mem = sizeof__wuffs_zlib__decoder(), work = (size_t)WUFFS_ZLIB__DECODER_WORKBUF_LEN_MAX_INCL_WORST_CASE;
    wuffs_zlib__decoder *z = (wuffs_zlib__decoder *)lnv_alloc(allocator, mem + work, LNV_IMAGE_DECODER_ALIGN_);
    wuffs_base__io_buffer in = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)src, size, true);
    wuffs_base__io_buffer out = wuffs_base__ptr_u8__writer(dst, cap);
    wuffs_base__status st;
    bool ok;
    *out_size = 0u;
    if (z == NULL) return false;
    st = wuffs_zlib__decoder__initialize(z, mem, WUFFS_VERSION, WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    if (wuffs_base__status__is_ok(&st)) {
        st = wuffs_zlib__decoder__transform_io(z, &out, &in, wuffs_base__make_slice_u8((uint8_t *)z + mem, work));
    }
    ok = wuffs_base__status__is_ok(&st) || st.repr == wuffs_base__suspension__short_write;   /* there is more than `cap` */
    *out_size = out.meta.wi;
    lnv_free(allocator, z, mem + work, LNV_IMAGE_DECODER_ALIGN_);
    return ok;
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

/* ---- Built-in APNG/PNG and single-frame JPEG animation drivers (RFC-0049 §3) ---------------- */

typedef struct LnvPngAnimDriver_ {
    wuffs_png__decoder *dec;
    size_t dec_size;
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    uint8_t *work;
    size_t work_len;
} LnvPngAnimDriver_;

static bool lnv_image_png_actl_(const unsigned char *p, size_t size, uint32_t *out_frames, uint32_t *out_plays)
{
    size_t off = 8u;
    while (size >= off && size - off >= 12u) {
        uint32_t len = lnv_image_be32_(p + off);
        const unsigned char *type = p + off + 4u;
        if (memcmp(type, "IDAT", 4u) == 0) return false;
        if (len > size - off - 12u) return false;
        if (memcmp(type, "acTL", 4u) == 0 && len == 8u) {
            *out_frames = lnv_image_be32_(p + off + 8u);
            *out_plays = lnv_image_be32_(p + off + 12u);
            return true;
        }
        off += 12u + (size_t)len;
    }
    return false;
}

static LnvResult lnv_png_anim_reset_dec_(LnvImageAnimation *a, LnvPngAnimDriver_ *d)
{
    wuffs_base__status st = wuffs_png__decoder__initialize(d->dec, d->dec_size, WUFFS_VERSION,
                                                           WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation", st);
    d->src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)a->data, a->data_size, true);
    memset(&d->ic, 0, sizeof(d->ic));
    st = wuffs_png__decoder__decode_image_config(d->dec, &d->ic, &d->src);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation", st);
    return LNV_OK;
}

static LnvResult lnv_png_anim_next_header_(LnvImageAnimation *a, LnvImageAnimFrameMeta_ *out_meta)
{
    LnvPngAnimDriver_ *d = (LnvPngAnimDriver_ *)a->driver;
    wuffs_base__frame_config fc;
    wuffs_base__rect_ie_u32 b;
    wuffs_base__status st;
    uint8_t disp;

    memset(&fc, 0, sizeof(fc));
    st = wuffs_png__decoder__decode_frame_config(d->dec, &fc, &d->src);
    if (st.repr == wuffs_base__note__end_of_data) return LNV_ERR_NOT_FOUND;
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation_next", st);

    b = wuffs_base__frame_config__bounds(&fc);
    if (b.min_incl_x > b.max_excl_x || b.min_incl_y > b.max_excl_y ||
        b.max_excl_x > a->info.width || b.max_excl_y > a->info.height) {
        return lnv_context_fail(a->ctx, LNV_ERR_INVALID_DATA, "lnv_image_animation_next: APNG frame bounds out of range");
    }
    out_meta->x = b.min_incl_x;
    out_meta->y = b.min_incl_y;
    out_meta->w = b.max_excl_x - b.min_incl_x;
    out_meta->h = b.max_excl_y - b.min_incl_y;
    out_meta->duration_ns = lnv_image_anim_norm_duration_(
        lnv_image_anim_flicks_to_ns_((uint64_t)wuffs_base__frame_config__duration(&fc)), false);
    disp = wuffs_base__frame_config__disposal(&fc);
    out_meta->disposal = disp == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_BACKGROUND ? LNV_IMAGE_DISPOSE_BACKGROUND_
                       : disp == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_PREVIOUS   ? LNV_IMAGE_DISPOSE_PREVIOUS_
                                                                                    : LNV_IMAGE_DISPOSE_NONE_;
    out_meta->overwrite = wuffs_base__frame_config__overwrite_instead_of_blend(&fc);
    return LNV_OK;
}

static LnvResult lnv_png_anim_decode_frame_(LnvImageAnimation *a, const LnvImageAnimFrameMeta_ *meta)
{
    LnvPngAnimDriver_ *d = (LnvPngAnimDriver_ *)a->driver;
    wuffs_base__pixel_config pc;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;

    wuffs_base__pixel_config__set(&pc, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                  WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, a->info.width, a->info.height);
    st = wuffs_base__pixel_buffer__set_from_slice(&pb, &pc, wuffs_base__make_slice_u8(a->canvas, a->canvas_bytes));
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation_next", st);

    st = wuffs_png__decoder__decode_frame(
        d->dec, &pb, &d->src,
        meta->overwrite ? WUFFS_BASE__PIXEL_BLEND__SRC : WUFFS_BASE__PIXEL_BLEND__SRC_OVER,
        wuffs_base__make_slice_u8(d->work, d->work_len), NULL);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation_next", st);
    return LNV_OK;
}

static LnvResult lnv_png_anim_rewind_(LnvImageAnimation *a)
{
    return lnv_png_anim_reset_dec_(a, (LnvPngAnimDriver_ *)a->driver);
}

static void lnv_png_anim_fini_(LnvImageAnimation *a)
{
    LnvPngAnimDriver_ *d = (LnvPngAnimDriver_ *)a->driver;
    if (d == NULL) return;
    if (d->work != NULL) lnv_free(a->alloc, d->work, d->work_len, 16u);
    if (d->dec != NULL) lnv_free(a->alloc, d->dec, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    d->work = NULL;
    d->dec = NULL;
}

static LnvResult lnv_png_anim_init_driver_(LnvImageAnimation *a)
{
    LnvPngAnimDriver_ *d = (LnvPngAnimDriver_ *)a->driver;
    uint64_t pixels = (uint64_t)a->info.width * (uint64_t)a->info.height;
    uint64_t work_len, work_cap;
    LnvResult r;

    d->dec_size = sizeof__wuffs_png__decoder();
    d->dec = (wuffs_png__decoder *)lnv_alloc(a->alloc, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (d->dec == NULL) return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (PNG decoder)");
    r = lnv_png_anim_reset_dec_(a, d);
    if (r != LNV_OK) return r;

    work_len = wuffs_png__decoder__workbuf_len(d->dec).max_incl;
    work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED_) / LNV_IMAGE_WORK_PER_PIXEL_
                   ? UINT64_MAX
                   : pixels * LNV_IMAGE_WORK_PER_PIXEL_ + LNV_IMAGE_WORK_FIXED_;
    if (work_len > work_cap || work_len > (uint64_t)SIZE_MAX) {
        return lnv_context_fail(a->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_image_animation_create: PNG work memory limit exceeded");
    }
    if (work_len > 0u) {
        d->work = (uint8_t *)lnv_alloc(a->alloc, (size_t)work_len, 16u);
        if (d->work == NULL) {
            return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (work)");
        }
        d->work_len = (size_t)work_len;
    }
    return LNV_OK;
}

static const LnvImageAnimOps_ lnv_png_anim_ops_ = {
    lnv_png_anim_init_driver_,
    lnv_png_anim_next_header_,
    lnv_png_anim_decode_frame_,
    lnv_png_anim_rewind_,
    lnv_png_anim_fini_,
};

LnvResult lnv_image_png_anim_probe_(LnvContext *ctx, const void *data, size_t size,
                                    LnvImageAnimationInfo *out_info, const LnvImageAnimOps_ **out_ops,
                                    size_t *out_driver_size)
{
    LnvImageInfo hinfo;
    uint32_t actl_frames = 1u, actl_plays = 1u;
    LnvResult r = lnv_image_info(ctx, data, size, &hinfo);
    if (r != LNV_OK) return r;
    out_info->format = LNV_IMAGE_FORMAT_PNG;
    out_info->width = hinfo.width;
    out_info->height = hinfo.height;
    out_info->has_alpha = hinfo.has_alpha;
    if (lnv_image_png_actl_((const unsigned char *)data, size, &actl_frames, &actl_plays)) {
        if (actl_frames == 0u) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "lnv_image_animation_create: APNG acTL has 0 frames");
        }
        out_info->frame_count = actl_frames;
        out_info->loop_count = actl_plays;
        if (actl_frames > 1u) out_info->has_alpha = true;   /* a frame may be cleared after it was shown */
    } else {
        out_info->frame_count = 1u;
        out_info->loop_count = 1u;
    }
    *out_ops = &lnv_png_anim_ops_;
    *out_driver_size = sizeof(LnvPngAnimDriver_);
    return LNV_OK;
}

typedef struct LnvJpegAnimDriver_ {
    wuffs_jpeg__decoder *dec;
    size_t dec_size;
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    uint8_t *work;
    size_t work_len;
    bool yielded;
} LnvJpegAnimDriver_;

static LnvResult lnv_jpeg_anim_next_header_(LnvImageAnimation *a, LnvImageAnimFrameMeta_ *out_meta)
{
    LnvJpegAnimDriver_ *d = (LnvJpegAnimDriver_ *)a->driver;
    if (d->yielded) return LNV_ERR_NOT_FOUND;
    d->yielded = true;
    out_meta->x = 0u;
    out_meta->y = 0u;
    out_meta->w = a->info.width;
    out_meta->h = a->info.height;
    out_meta->duration_ns = LNV_IMAGE_DEFAULT_FRAME_NS_;
    out_meta->disposal = LNV_IMAGE_DISPOSE_NONE_;
    out_meta->overwrite = true;
    return LNV_OK;
}

static LnvResult lnv_jpeg_anim_decode_frame_(LnvImageAnimation *a, const LnvImageAnimFrameMeta_ *meta)
{
    LnvJpegAnimDriver_ *d = (LnvJpegAnimDriver_ *)a->driver;
    wuffs_base__pixel_config pc;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;
    size_t i;
    LNV_UNUSED(meta);

    memset(a->canvas, 0, a->canvas_bytes);
    for (i = 3u; i < a->canvas_bytes; i += 4u) a->canvas[i] = 255u;
    wuffs_base__pixel_config__set(&pc, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                  WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, a->info.width, a->info.height);
    st = wuffs_base__pixel_buffer__set_from_slice(&pb, &pc, wuffs_base__make_slice_u8(a->canvas, a->canvas_bytes));
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation_next", st);
    st = wuffs_jpeg__decoder__decode_frame(d->dec, &pb, &d->src, WUFFS_BASE__PIXEL_BLEND__SRC,
                                           wuffs_base__make_slice_u8(d->work, d->work_len), NULL);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation_next", st);
    return LNV_OK;
}

static LnvResult lnv_jpeg_anim_rewind_(LnvImageAnimation *a)
{
    LnvJpegAnimDriver_ *d = (LnvJpegAnimDriver_ *)a->driver;
    wuffs_base__status st = wuffs_jpeg__decoder__initialize(d->dec, d->dec_size, WUFFS_VERSION,
                                                            WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation_rewind", st);
    d->src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)a->data, a->data_size, true);
    memset(&d->ic, 0, sizeof(d->ic));
    st = wuffs_jpeg__decoder__decode_image_config(d->dec, &d->ic, &d->src);
    if (!wuffs_base__status__is_ok(&st)) return lnv_image_status_(a->ctx, "lnv_image_animation_rewind", st);
    d->yielded = false;
    return LNV_OK;
}

static void lnv_jpeg_anim_fini_(LnvImageAnimation *a)
{
    LnvJpegAnimDriver_ *d = (LnvJpegAnimDriver_ *)a->driver;
    if (d == NULL) return;
    if (d->work != NULL) lnv_free(a->alloc, d->work, d->work_len, 16u);
    if (d->dec != NULL) lnv_free(a->alloc, d->dec, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    d->work = NULL;
    d->dec = NULL;
}

static LnvResult lnv_jpeg_anim_init_driver_(LnvImageAnimation *a)
{
    LnvJpegAnimDriver_ *d = (LnvJpegAnimDriver_ *)a->driver;
    uint64_t pixels = (uint64_t)a->info.width * (uint64_t)a->info.height;
    uint64_t work_len, work_cap;
    LnvResult r;

    d->dec_size = sizeof__wuffs_jpeg__decoder();
    d->dec = (wuffs_jpeg__decoder *)lnv_alloc(a->alloc, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (d->dec == NULL) return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (JPEG decoder)");
    r = lnv_jpeg_anim_rewind_(a);
    if (r != LNV_OK) return r;

    work_len = wuffs_jpeg__decoder__workbuf_len(d->dec).max_incl;
    work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED_) / LNV_IMAGE_WORK_PER_PIXEL_
                   ? UINT64_MAX
                   : pixels * LNV_IMAGE_WORK_PER_PIXEL_ + LNV_IMAGE_WORK_FIXED_;
    if (work_len > work_cap || work_len > (uint64_t)SIZE_MAX) {
        return lnv_context_fail(a->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_image_animation_create: JPEG work memory limit exceeded");
    }
    if (work_len > 0u) {
        d->work = (uint8_t *)lnv_alloc(a->alloc, (size_t)work_len, 16u);
        if (d->work == NULL) {
            return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (work)");
        }
        d->work_len = (size_t)work_len;
    }
    return LNV_OK;
}

static const LnvImageAnimOps_ lnv_jpeg_anim_ops_ = {
    lnv_jpeg_anim_init_driver_,
    lnv_jpeg_anim_next_header_,
    lnv_jpeg_anim_decode_frame_,
    lnv_jpeg_anim_rewind_,
    lnv_jpeg_anim_fini_,
};

LnvResult lnv_image_jpeg_anim_probe_(LnvContext *ctx, const void *data, size_t size,
                                     LnvImageAnimationInfo *out_info, const LnvImageAnimOps_ **out_ops,
                                     size_t *out_driver_size)
{
    LnvImageInfo hinfo;
    LnvResult r = lnv_image_info(ctx, data, size, &hinfo);
    if (r != LNV_OK) return r;
    out_info->format = LNV_IMAGE_FORMAT_JPEG;
    out_info->width = hinfo.width;
    out_info->height = hinfo.height;
    out_info->frame_count = 1u;
    out_info->loop_count = 1u;
    out_info->has_alpha = false;
    *out_ops = &lnv_jpeg_anim_ops_;
    *out_driver_size = sizeof(LnvJpegAnimDriver_);
    return LNV_OK;
}
