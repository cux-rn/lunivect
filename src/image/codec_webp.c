/*
 * Lunivect Image - on-demand WebP codec via Wuffs (RFC-0049 §2, §3).
 * SPDX-License-Identifier: MIT
 */
#include "image_internal.h"

#include <string.h>

#if !defined(WUFFS_INCLUDE_GUARD)
#  define WUFFS_IMPLEMENTATION
#  define WUFFS_CONFIG__STATIC_FUNCTIONS
#  define WUFFS_CONFIG__MODULES
/* Omit BASE__CORE: image.c supplies the single definition of wuffs_base__* status strings. */
#  define WUFFS_CONFIG__MODULE__BASE__PIXCONV
#  define WUFFS_CONFIG__MODULE__BASE__INTERFACES
#  define WUFFS_CONFIG__MODULE__VP8
#  define WUFFS_CONFIG__MODULE__WEBP
#  include <wuffs-v0.4.c>
#endif

static LnvResult lnv_webp_status_(LnvContext *ctx, const char *fn, wuffs_base__status st)
{
    const char *msg = wuffs_base__status__message(&st);
    LnvResult r = (msg != NULL && strstr(msg, "unsupported") != NULL) ? LNV_ERR_UNSUPPORTED : LNV_ERR_INVALID_DATA;
    return lnv_context_fail(ctx, r, "%s: %s", fn, msg != NULL ? msg : "WebP decoder error");
}

static LnvResult lnv_webp_decode_still_(LnvContext *ctx, const char *fn, const void *data, size_t size,
                                        const LnvImageDecodeDesc *dd, LnvImage *out_image)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    LnvImageInfo info;
    wuffs_webp__decoder *dec = NULL;
    size_t dec_size = sizeof__wuffs_webp__decoder();
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    wuffs_base__frame_config fc;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;
    uint32_t w = 0u, h = 0u;
    uint64_t pixels = 0u, work_len = 0u, work_cap = 0u;
    size_t row = 0u, bytes = 0u;
    uint8_t *px = NULL, *work = NULL;
    LnvResult r;

    /* Check header and dimension limits before allocating the WebP decoder or any pixels. */
    memset(&info, 0, sizeof(info));
    r = lnv_image_webp_info_(ctx, fn, (const unsigned char *)data, size, &info);
    if (r != LNV_OK) return r;
    r = lnv_image_check_dims_(ctx, fn, info.width, info.height, &dd->limits,
                              LNV_IMAGE_DEFAULT_MAX_DIMENSION, LNV_IMAGE_DEFAULT_MAX_PIXELS, &row, &bytes);
    if (r != LNV_OK) return r;

    dec = (wuffs_webp__decoder *)lnv_alloc(alloc, dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (dec == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (WebP decoder)", fn);
    st = wuffs_webp__decoder__initialize(dec, dec_size, WUFFS_VERSION, WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_webp_status_(ctx, fn, st);
        goto done;
    }

    src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)data, size, true);
    memset(&ic, 0, sizeof(ic));
    st = wuffs_webp__decoder__decode_image_config(dec, &ic, &src);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_webp_status_(ctx, fn, st);
        goto done;
    }

    w = wuffs_base__pixel_config__width(&ic.pixcfg);
    h = wuffs_base__pixel_config__height(&ic.pixcfg);
    r = lnv_image_check_dims_(ctx, fn, w, h, &dd->limits,
                              LNV_IMAGE_DEFAULT_MAX_DIMENSION, LNV_IMAGE_DEFAULT_MAX_PIXELS, &row, &bytes);
    if (r != LNV_OK) goto done;

    /* For VP8X extended files (e.g. ALPH + VP8), workbuf_len is only finalized after frame config. */
    memset(&fc, 0, sizeof(fc));
    st = wuffs_webp__decoder__decode_frame_config(dec, &fc, &src);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_webp_status_(ctx, fn, st);
        goto done;
    }

    pixels = (uint64_t)w * (uint64_t)h;
    work_len = wuffs_webp__decoder__workbuf_len(dec).max_incl;
    /* Wuffs VP8X sets VP8's HAS_ALPHA_SIDE_CHANNEL quirk only inside decode_frame when it sees
     * the ALPH chunk, adding w*h bytes to the workbuf requirement after workbuf_len() was queried. */
    if (info.has_alpha && work_len <= UINT64_MAX - pixels) work_len += pixels;
    work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED_) / LNV_IMAGE_WORK_PER_PIXEL_
                   ? UINT64_MAX
                   : pixels * LNV_IMAGE_WORK_PER_PIXEL_ + LNV_IMAGE_WORK_FIXED_;
    if (work_len > work_cap || work_len > (uint64_t)SIZE_MAX) {
        r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: WebP decoder asks for %llu bytes of work memory", fn,
                             (unsigned long long)work_len);
        goto done;
    }

    px = (uint8_t *)lnv_alloc(alloc, bytes, 16u);
    work = work_len != 0u ? (uint8_t *)lnv_alloc(alloc, (size_t)work_len, 16u) : NULL;
    if (px == NULL || (work_len != 0u && work == NULL)) {
        r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%ux%u)", fn, (unsigned)w, (unsigned)h);
        goto done;
    }

    memset(px, 0, bytes);
    wuffs_base__pixel_config__set(&ic.pixcfg, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                  WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, w, h);
    st = wuffs_base__pixel_buffer__set_from_slice(&pb, &ic.pixcfg, wuffs_base__make_slice_u8(px, bytes));
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_webp_status_(ctx, fn, st);
        goto done;
    }

    st = wuffs_webp__decoder__decode_frame(dec, &pb, &src, WUFFS_BASE__PIXEL_BLEND__SRC,
                                           wuffs_base__make_slice_u8(work, (size_t)work_len), NULL);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_webp_status_(ctx, fn, st);
        goto done;
    }

    if (dd->alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED && info.has_alpha) {
        lnv_image_premultiply_rgba8(px, (size_t)pixels);
    }
    out_image->width = w;
    out_image->height = h;
    out_image->stride = (uint32_t)row;
    out_image->alpha = dd->alpha;
    out_image->pixels = px;
    out_image->pixels_size = bytes;
    out_image->allocator = alloc;
    px = NULL;

done:
    if (work != NULL) lnv_free(alloc, work, (size_t)work_len, 16u);
    if (px != NULL) lnv_free(alloc, px, bytes, 16u);
    if (dec != NULL) lnv_free(alloc, dec, dec_size, LNV_IMAGE_DECODER_ALIGN_);
    return r;
}

static const LnvImageCodec lnv_webp_codec_ = {
    LNV_IMAGE_CODEC_MAGIC_,
    LNV_IMAGE_FORMAT_WEBP,
    lnv_webp_decode_still_,
    NULL,
};

const LnvImageCodec *lnv_image_codec_webp(void)
{
    return &lnv_webp_codec_;
}
