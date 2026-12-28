/*
 * Lunivect Image - internal codec vtable and shared helpers (RFC-0049).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_IMAGE_INTERNAL_H
#define LUNIVECT_IMAGE_INTERNAL_H

#include "lunivect/image.h"

#define LNV_IMAGE_DECODER_ALIGN_ 16u
#define LNV_IMAGE_WORK_PER_PIXEL_ 16u
#define LNV_IMAGE_WORK_FIXED_ (1u << 20)
#define LNV_IMAGE_MAX_CODECS_ 8u
#define LNV_IMAGE_CODEC_MAGIC_ 0x4C494331u /* 'LIC1' */

typedef struct LnvImageAnimation LnvImageAnimation;
typedef struct LnvImageAnimationDesc LnvImageAnimationDesc;

struct LnvImageCodec {
    uint32_t magic;
    LnvImageFormat format;
    LnvResult (*decode_still)(LnvContext *ctx, const char *fn, const void *data, size_t size,
                              const LnvImageDecodeDesc *dd, LnvImage *out_image);
    LnvResult (*anim_open)(LnvContext *ctx, const void *data, size_t size,
                           const LnvImageAnimationDesc *dd, LnvImageAnimation **out_anim);
};

/* Check dimensions against limits and compute overflow-checked RGBA8 stride & total byte size. */
LnvResult lnv_image_check_dims_(LnvContext *ctx, const char *fn, uint32_t w, uint32_t h,
                                const LnvImageLimits *limits, uint32_t def_max_dim, uint64_t def_max_px,
                                size_t *out_row, size_t *out_bytes);

/* Header-only parsers used by lnv_image_info without linking GIF or WebP codecs. */
LnvResult lnv_image_gif_info_(LnvContext *ctx, const char *fn, const unsigned char *p, size_t size, LnvImageInfo *out);
LnvResult lnv_image_webp_info_(LnvContext *ctx, const char *fn, const unsigned char *p, size_t size, LnvImageInfo *out);

/* Look up a codec for `fmt` in `codecs[0..codec_count-1]`, or fail with an actionable message. */
LnvResult lnv_image_find_codec_(LnvContext *ctx, const char *fn, LnvImageFormat fmt,
                                const LnvImageCodec *const *codecs, uint32_t codec_count,
                                const LnvImageCodec **out_codec);

#endif /* LUNIVECT_IMAGE_INTERNAL_H */
