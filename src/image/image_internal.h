/*
 * Lunivect Image - internal codec vtable, animation compositor, and shared helpers (RFC-0049).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_IMAGE_INTERNAL_H
#define LUNIVECT_IMAGE_INTERNAL_H

#include "lunivect/image.h"

#include <string.h>

#define LNV_IMAGE_DECODER_ALIGN_ 16u
#define LNV_IMAGE_WORK_PER_PIXEL_ 16u
#define LNV_IMAGE_WORK_FIXED_ (1u << 20)
#define LNV_IMAGE_MAX_CODECS_ 8u
#define LNV_IMAGE_CODEC_MAGIC_ 0x4C494331u /* 'LIC1' */
#define LNV_IMAGE_DEFAULT_FRAME_NS_ (100LL * 1000LL * 1000LL)
#define LNV_IMAGE_MAX_FRAME_NS_ (600LL * 1000LL * 1000LL * 1000LL)

#define LNV_IMAGE_DISPOSE_NONE_ 0u
#define LNV_IMAGE_DISPOSE_BACKGROUND_ 1u
#define LNV_IMAGE_DISPOSE_PREVIOUS_ 2u

typedef struct LnvImageAnimFrameMeta_ {
    uint32_t x, y, w, h;
    int64_t duration_ns;
    uint8_t disposal; /* LNV_IMAGE_DISPOSE_* */
    bool overwrite;   /* true = SRC, false = SRC_OVER */
} LnvImageAnimFrameMeta_;

typedef struct LnvImageAnimOps_ {
    LnvResult (*init_driver)(LnvImageAnimation *a);
    LnvResult (*next_header)(LnvImageAnimation *a, LnvImageAnimFrameMeta_ *out_meta);
    LnvResult (*decode_frame)(LnvImageAnimation *a, const LnvImageAnimFrameMeta_ *meta);
    LnvResult (*rewind)(LnvImageAnimation *a);
    void (*fini)(LnvImageAnimation *a);
} LnvImageAnimOps_;

struct LnvImageAnimation {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    const uint8_t *data;
    size_t data_size;
    LnvImageAnimationInfo info;
    LnvImageAlpha alpha;
    uint32_t stride;
    size_t canvas_bytes;
    uint8_t *canvas;      /* straight RGBA8 composited canvas */
    uint8_t *prev;        /* lazily allocated on first LNV_IMAGE_DISPOSE_PREVIOUS_ */
    uint8_t *out_buf;     /* what the frames show, if that is not the canvas: premultiplied, or with other colours */
    const struct LnvImageColorOps_ *color;   /* with `conv` */
    struct LnvImageConv_ *conv;              /* NULL: the colours are left as they are */
    const LnvImageAnimOps_ *ops;
    void *driver;
    size_t driver_size;
    LnvImageAnimFrameMeta_ frame0_meta;
    bool frame0_ready;
    bool has_prev_frame;
    bool ended;
    uint8_t pending_disposal;
    uint32_t prev_x, prev_y, prev_w, prev_h;
    uint32_t next_index;
};

struct LnvImageCodec {
    uint32_t magic;
    LnvImageFormat format;
    LnvResult (*decode_still)(LnvContext *ctx, const char *fn, const void *data, size_t size,
                              const LnvImageDecodeDesc *dd, LnvImage *out_image);
    LnvResult (*anim_probe)(LnvContext *ctx, const void *data, size_t size,
                            LnvImageAnimationInfo *out_info, const LnvImageAnimOps_ **out_ops,
                            size_t *out_driver_size);
};

/* Check dimensions against limits and compute overflow-checked RGBA8 stride & total byte size. */
LnvResult lnv_image_check_dims_(LnvContext *ctx, const char *fn, uint32_t w, uint32_t h,
                                const LnvImageLimits *limits, uint32_t def_max_dim, uint64_t def_max_px,
                                size_t *out_row, size_t *out_bytes);

/* Header-only parsers used by lnv_image_info without linking GIF or WebP codecs. */
LnvResult lnv_image_gif_info_(LnvContext *ctx, const char *fn, const unsigned char *p, size_t size, LnvImageInfo *out,
                              uint32_t *out_loops /* optional; 0 = for ever */);
LnvResult lnv_image_webp_info_(LnvContext *ctx, const char *fn, const unsigned char *p, size_t size, LnvImageInfo *out);

/* Look up a codec for `fmt` in `codecs[0..codec_count-1]`, or fail with an actionable message. */
LnvResult lnv_image_find_codec_(LnvContext *ctx, const char *fn, LnvImageFormat fmt,
                                const LnvImageCodec *const *codecs, uint32_t codec_count,
                                const LnvImageCodec **out_codec);

/* Built-in PNG/APNG and JPEG animation probes implemented in image.c (zero refs to image_anim.c). */
LnvResult lnv_image_png_anim_probe_(LnvContext *ctx, const void *data, size_t size,
                                    LnvImageAnimationInfo *out_info, const LnvImageAnimOps_ **out_ops,
                                    size_t *out_driver_size);
LnvResult lnv_image_jpeg_anim_probe_(LnvContext *ctx, const void *data, size_t size,
                                     LnvImageAnimationInfo *out_info, const LnvImageAnimOps_ **out_ops,
                                     size_t *out_driver_size);

LNV_INLINE int64_t lnv_image_anim_flicks_to_ns_(uint64_t flicks)
{
    const uint64_t fps = 705600000ull;
    const uint64_t ns_per_s = 1000000000ull;
    uint64_t q = flicks / fps;
    uint64_t r = flicks % fps;
    if (q >= (uint64_t)(LNV_IMAGE_MAX_FRAME_NS_ / 1000000000LL)) return LNV_IMAGE_MAX_FRAME_NS_;
    return (int64_t)(q * ns_per_s + (r * ns_per_s + fps / 2ull) / fps);
}

LNV_INLINE int64_t lnv_image_anim_norm_duration_(int64_t ns, bool is_gif)
{
    if (ns <= 0) return LNV_IMAGE_DEFAULT_FRAME_NS_;
    if (is_gif && ns <= 10LL * 1000LL * 1000LL) return LNV_IMAGE_DEFAULT_FRAME_NS_;
    if (ns > LNV_IMAGE_MAX_FRAME_NS_) return LNV_IMAGE_MAX_FRAME_NS_;
    return ns;
}

LNV_INLINE void lnv_image_composite_rgba8_(uint8_t *canvas, uint32_t canvas_w, const uint8_t *src,
                                                  uint32_t fx, uint32_t fy, uint32_t fw, uint32_t fh, bool overwrite)
{
    uint32_t y, x;
    for (y = 0u; y < fh; ++y) {
        uint8_t *dst_row = canvas + ((size_t)(fy + y) * (size_t)canvas_w + (size_t)fx) * 4u;
        const uint8_t *src_row = src + (size_t)y * (size_t)fw * 4u;
        if (overwrite) {
            memcpy(dst_row, src_row, (size_t)fw * 4u);
            continue;
        }
        for (x = 0u; x < fw; ++x) {
            const uint8_t *sp = src_row + (size_t)x * 4u;
            uint8_t *dp = dst_row + (size_t)x * 4u;
            uint32_t sa = sp[3];
            if (sa == 0u) continue;
            if (sa == 255u || dp[3] == 0u) {
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                dp[3] = (uint8_t)sa;
            } else {
                uint32_t da = dp[3];
                uint32_t inv = 255u - sa;
                uint32_t oa255 = sa * 255u + da * inv;
                uint32_t half = oa255 >> 1;
                dp[0] = (uint8_t)((sp[0] * sa * 255u + dp[0] * da * inv + half) / oa255);
                dp[1] = (uint8_t)((sp[1] * sa * 255u + dp[1] * da * inv + half) / oa255);
                dp[2] = (uint8_t)((sp[2] * sa * 255u + dp[2] * da * inv + half) / oa255);
                dp[3] = (uint8_t)((oa255 + 127u) / 255u);
            }
        }
    }
}

/* image_fetch_file.c: what both fetchers do before and after they have a path. A file that is empty or larger than allowed is an error. */
LnvResult lnv_img_fetch_begin_(const char *uri, const LnvAtomicU32 *cancel_flag, size_t max_source_bytes, const LnvAllocator *allocator,
                               uint8_t **out_bytes, size_t *out_size);
LnvResult lnv_img_fetch_read_(const LnvFileSystem *fs, const char *path, const LnvAtomicU32 *cancel_flag, size_t max_source_bytes,
                              const LnvAllocator *allocator, uint8_t **out_bytes, size_t *out_size);

#endif /* LUNIVECT_IMAGE_INTERNAL_H */
