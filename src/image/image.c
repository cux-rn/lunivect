/*
 * Lunivect Image - PNG and JPEG decoding with Wuffs (T1-IMG-01, RFC-0004, ADR-0011).
 * SPDX-License-Identifier: MIT
 *
 * Wuffs is compiled into this translation unit with every function static, so the library exports
 * no wuffs_* symbols (a host may link its own Wuffs). Its source is reached through a SYSTEM
 * include directory (third_party/CMakeLists.txt, lnv_wuffs): third-party code is not held to the
 * project's warning flags.
 *
 * Order of work for untrusted input: format from the signature -> header (dimensions) -> limits ->
 * overflow-checked sizes -> allocate -> decode. Nothing is allocated for a file whose header asks
 * for more than the limits allow.
 */
#include "lunivect/image.h"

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
#include <wuffs-v0.4.c>

#define LNV_IMAGE_DECODER_ALIGN 16u
/* Work memory a decoder may ask for, beyond which the file is refused: 16 bytes per pixel covers
 * 16-bit RGBA PNG rows and progressive JPEG coefficients, plus a fixed allowance for small images. */
#define LNV_IMAGE_WORK_PER_PIXEL 16u
#define LNV_IMAGE_WORK_FIXED (1u << 20)

typedef struct LnvImageDecoder_ {
    const LnvAllocator *allocator;
    void *mem;
    size_t mem_size;
    LnvImageFormat format;
} LnvImageDecoder_;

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
    if (size >= 8 && memcmp(p, png_sig, 8) == 0) return LNV_IMAGE_FORMAT_PNG;
    if (size >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return LNV_IMAGE_FORMAT_JPEG;
    return LNV_IMAGE_FORMAT_UNKNOWN;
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
    if (d->mem != NULL) lnv_free(d->allocator, d->mem, d->mem_size, LNV_IMAGE_DECODER_ALIGN);
    d->mem = NULL;
}

/* Detect the format, create its decoder and read the header into `ic`. */
static LnvResult lnv_image_open_(LnvContext *ctx, const char *fn, const void *data, size_t size, LnvImageDecoder_ *d,
                                 wuffs_base__io_buffer *src, wuffs_base__image_config *ic)
{
    wuffs_base__status st;
    memset(d, 0, sizeof(*d));
    d->allocator = lnv_context_allocator(ctx);
    d->format = lnv_image_detect(data, size);
    if (d->format == LNV_IMAGE_FORMAT_UNKNOWN) {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: not a PNG or JPEG file", fn);
    }
    d->mem_size = d->format == LNV_IMAGE_FORMAT_PNG ? sizeof__wuffs_png__decoder() : sizeof__wuffs_jpeg__decoder();
    d->mem = lnv_alloc(d->allocator, d->mem_size, LNV_IMAGE_DECODER_ALIGN);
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

static uint32_t lnv_image_be32_(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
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
    LnvImageDecoder_ d;
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    LnvResult r;
    LNV_VERIFY_ARG(out_info != NULL);
    memset(out_info, 0, sizeof(*out_info));
    LNV_VERIFY_ARG(ctx != NULL && (data != NULL || size == 0));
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
    LnvImageDecoder_ d;
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;
    LnvImageInfo info;
    uint32_t max_w, max_h;
    uint64_t max_px, pixels, work_len = 0, work_cap;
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
        dd = *desc;
    }
    if (dd.alpha > LNV_IMAGE_ALPHA_PREMULTIPLIED) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown alpha mode %u", fn, (unsigned)dd.alpha);
    }
    max_w = dd.limits.max_width != 0 ? dd.limits.max_width : LNV_IMAGE_DEFAULT_MAX_DIMENSION;
    max_h = dd.limits.max_height != 0 ? dd.limits.max_height : LNV_IMAGE_DEFAULT_MAX_DIMENSION;
    max_px = dd.limits.max_pixels != 0 ? dd.limits.max_pixels : LNV_IMAGE_DEFAULT_MAX_PIXELS;

    r = lnv_image_open_(ctx, fn, data, size, &d, &src, &ic);
    if (r != LNV_OK) {
        lnv_image_decoder_free_(&d);
        return r;
    }
    lnv_image_fill_info_(&d, data, size, &ic, &info);
    pixels = (uint64_t)info.width * (uint64_t)info.height;
    if (info.width == 0 || info.height == 0) {
        r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: the image is empty (%ux%u)", fn, (unsigned)info.width,
                             (unsigned)info.height);
    } else if (info.width > max_w || info.height > max_h || pixels > max_px) {
        r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: %ux%u exceeds the limits (%ux%u, %llu pixels)", fn,
                             (unsigned)info.width, (unsigned)info.height, (unsigned)max_w, (unsigned)max_h,
                             (unsigned long long)max_px);
    } else if (lnv_mul_overflow_size((size_t)info.width, 4u, &row) || lnv_mul_overflow_size(row, (size_t)info.height, &bytes)) {
        r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: %ux%u does not fit in memory on this platform", fn,
                             (unsigned)info.width, (unsigned)info.height);
    }
    if (r == LNV_OK) {
        work_len = lnv_image_wuffs_workbuf_len_(&d);
        work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED) / LNV_IMAGE_WORK_PER_PIXEL
                       ? UINT64_MAX
                       : pixels * LNV_IMAGE_WORK_PER_PIXEL + LNV_IMAGE_WORK_FIXED;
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
