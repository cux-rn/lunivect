/*
 * Lunivect Image - decoding PNG and JPEG from memory into RGBA8 (T1-IMG-01, RFC-0004, ADR-0011).
 * SPDX-License-Identifier: MIT
 *
 * Input is untrusted: dimensions are checked against limits before any pixel memory is allocated,
 * every size computation is overflow-checked, and the decoder (Wuffs) is bounds-checked by
 * construction. Output is 8-bit RGBA, rows top to bottom; 16-bit files are reduced to 8 bits
 * (high byte), grey and palette images are expanded. Colour management (ICC profiles, gAMA, cHRM)
 * is not applied: the values are the file's, to be treated as sRGB.
 *
 * Threading: every function may be called on any thread (decoding has no shared state); `ctx`
 * only provides the allocator and the calling thread's error message.
 * @stability stable
 */
#ifndef LUNIVECT_IMAGE_H
#define LUNIVECT_IMAGE_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvImageFormat;
#define LNV_IMAGE_FORMAT_UNKNOWN 0u
#define LNV_IMAGE_FORMAT_PNG 1u
#define LNV_IMAGE_FORMAT_JPEG 2u
#define LNV_IMAGE_FORMAT_GIF 3u
#define LNV_IMAGE_FORMAT_WEBP 4u

/* A format that this program can read besides PNG and JPEG. Static, never freed. @stability experimental */
typedef struct LnvImageCodec LnvImageCodec;

/**
 * Built-in GIF image codec (static and animated). Pass in `codecs` to link only when needed.
 * @thread any-thread
 * @ownership Returns a static singleton; never freed.
 * @return Non-NULL pointer to the GIF codec descriptor.
 * @stability experimental
 */
LNV_API const LnvImageCodec *lnv_image_codec_gif(void);

/**
 * Built-in WebP image codec (static and animated). Pass in `codecs` to link only when needed.
 * @thread any-thread
 * @ownership Returns a static singleton; never freed.
 * @return Non-NULL pointer to the WebP codec descriptor.
 * @stability experimental
 */
LNV_API const LnvImageCodec *lnv_image_codec_webp(void);

typedef uint32_t LnvImageAlpha;
#define LNV_IMAGE_ALPHA_STRAIGHT 0u        /* colour not multiplied by alpha (as stored in PNG) */
#define LNV_IMAGE_ALPHA_PREMULTIPLIED 1u   /* colour = round(colour * alpha / 255) (what blending wants) */

/* Defaults for a zero field of LnvImageLimits. */
#define LNV_IMAGE_DEFAULT_MAX_DIMENSION 16384u                 /* = the GPU texture size limit */
#define LNV_IMAGE_DEFAULT_MAX_PIXELS (64ull * 1024u * 1024u)   /* 256 MiB of RGBA8 */

typedef struct LnvImageLimits {
    uint32_t max_width, max_height;   /* 0 = LNV_IMAGE_DEFAULT_MAX_DIMENSION */
    uint64_t max_pixels;              /* width * height; 0 = LNV_IMAGE_DEFAULT_MAX_PIXELS */
} LnvImageLimits;

typedef struct LnvImageInfo {
    LnvImageFormat format;
    uint32_t width, height;
    bool has_alpha;                   /* the file can carry transparency (alpha channel or tRNS) */
} LnvImageInfo;

typedef struct LnvImageDecodeDesc {
    uint32_t size;                    /* = sizeof(LnvImageDecodeDesc) */
    LnvImageAlpha alpha;              /* alpha convention of the output */
    LnvImageLimits limits;
    const LnvImageCodec *const *codecs; /* optional extra codecs (up to 8); borrowed; @stability experimental */
    uint32_t codec_count;               /* number of entries in `codecs` (0..8); @stability experimental */
} LnvImageDecodeDesc;

LNV_INLINE LnvImageDecodeDesc lnv_image_decode_desc_default(void)
{
    LnvImageDecodeDesc d;
    d.size = (uint32_t)sizeof(LnvImageDecodeDesc);
    d.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
    d.limits.max_width = 0;
    d.limits.max_height = 0;
    d.limits.max_pixels = 0;
    d.codecs = NULL;
    d.codec_count = 0u;
    return d;
}

/* A decoded image. Release with lnv_image_free. */
typedef struct LnvImage {
    uint32_t width, height;
    uint32_t stride;                  /* bytes per row = width * 4 */
    LnvImageAlpha alpha;
    uint8_t *pixels;                  /* RGBA8, `stride * height` bytes */
    size_t pixels_size;
    const LnvAllocator *allocator;    /* the context's allocator, for lnv_image_free */
} LnvImage;

/** The format the first bytes announce (PNG, JPEG, GIF or WebP signature), or LNV_IMAGE_FORMAT_UNKNOWN. @thread any-thread @ownership Borrows `data`. @return Detected `LnvImageFormat`. */
LNV_API LnvImageFormat lnv_image_detect(const void *data, size_t size);

/**
 * Read only the header: format, dimensions and whether there is alpha. Cheap; use it to check
 * sizes before deciding to decode. Works for PNG, JPEG, GIF and WebP without passing a codec.
 * @ownership Borrows `ctx` and `data`; writes caller-owned `*out_info`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (unknown format, or a variant the
 *         decoder does not handle), LNV_ERR_INVALID_DATA (corrupt or truncated header),
 *         LNV_ERR_OUT_OF_MEMORY.
 * @thread any-thread
 */
LNV_API LnvResult lnv_image_info(LnvContext *ctx, const void *data, size_t size, LnvImageInfo *out_info);

/**
 * Decode an image file held in memory into RGBA8. PNG and JPEG work out of the box; pass
 * `lnv_image_codec_gif()` or `lnv_image_codec_webp()` in `desc->codecs` for GIF or WebP.
 * For animated images, the composited first frame is returned.
 * @param desc NULL = defaults (straight alpha, default limits, PNG and JPEG only).
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_UNSUPPORTED; LNV_ERR_INVALID_DATA (corrupt or
 *         truncated data: nothing is returned, partial images are not); LNV_ERR_LIMIT_EXCEEDED (the
 *         header's dimensions exceed `desc->limits`; checked before allocating); LNV_ERR_OUT_OF_MEMORY.
 *         On failure `out_image` is zeroed.
 * @ownership The caller owns `out_image->pixels`; release them with lnv_image_free.
 * @thread any-thread
 */
LNV_API LnvResult lnv_image_decode(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                                   LnvImage *out_image);

/** Release the pixels and zero the struct. Accepts NULL and a zeroed image. @thread any-thread @ownership Consumes `image->pixels`. @return None. */
LNV_API void lnv_image_free(LnvImage *image);

/**
 * Convert `pixel_count` RGBA8 pixels in place from straight to premultiplied alpha:
 * c' = (c * a + 127) / 255, exactly.
 * @thread any-thread
 * @ownership Mutates caller-owned `pixels` in place.
 * @return None.
 */
LNV_API void lnv_image_premultiply_rgba8(uint8_t *pixels, size_t pixel_count);

/* ---- Animated image decoding (RFC-0049 §3, experimental) ------------------------------------ */

typedef struct LnvImageAnimation LnvImageAnimation;

#define LNV_IMAGE_ANIMATION_DEFAULT_MAX_DIMENSION 4096u
#define LNV_IMAGE_ANIMATION_DEFAULT_MAX_PIXELS (4096ull * 4096ull)

/** How to read a picture that moves. @stability experimental */
typedef struct LnvImageAnimationDesc {
    uint32_t size;                    /* = sizeof(LnvImageAnimationDesc) */
    LnvImageAlpha alpha;              /* of the frames */
    LnvImageLimits limits;            /* 0: 4096 x 4096 */
    const LnvImageCodec *const *codecs; /* optional extra codecs (up to 8); borrowed */
    uint32_t codec_count;
} LnvImageAnimationDesc;

LNV_INLINE LnvImageAnimationDesc lnv_image_animation_desc_default(void)
{
    LnvImageAnimationDesc d;
    d.size = (uint32_t)sizeof(LnvImageAnimationDesc);
    d.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
    d.limits.max_width = 0u;
    d.limits.max_height = 0u;
    d.limits.max_pixels = 0u;
    d.codecs = NULL;
    d.codec_count = 0u;
    return d;
}

/** What is known of it before the first frame. @stability experimental */
typedef struct LnvImageAnimationInfo {
    LnvImageFormat format;
    uint32_t width, height;
    uint32_t frame_count;             /* 0: not known before the end (GIF) */
    uint32_t loop_count;              /* how often it is shown; 0: for ever */
    bool has_alpha;
} LnvImageAnimationInfo;

/** One frame of it, put together with the ones before. @stability experimental */
typedef struct LnvImageFrame {
    const uint8_t *pixels;            /* RGBA8, the whole picture; until there is another frame, or an error */
    uint32_t stride;
    uint32_t index;                   /* from 0 */
    int64_t duration_ns;              /* how long it is shown */
    uint32_t dirty_x, dirty_y, dirty_width, dirty_height; /* what differs from the frame before */
} LnvImageFrame;

/**
 * Open an image in memory for frame-by-frame composited decoding (APNG, GIF, animated WebP, or a
 * single-frame still image). `data` must stay alive until `lnv_image_animation_destroy`.
 * Fails if the header is invalid, dimensions exceed limits, a required codec was not passed, or
 * frame 0 is corrupt.
 * @thread any-thread (one thread per animation instance at a time)
 * @ownership Borrows `ctx` and `data`; caller owns `*out_animation` (destroy with `lnv_image_animation_destroy`).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA,
 *         LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_image_animation_create(LnvContext *ctx, const void *data, size_t size,
                                             const LnvImageAnimationDesc *desc,
                                             LnvImageAnimation **out_animation);

/** Destroy an animation and release its buffers. Accepts NULL. @thread any-thread (exclusive) @ownership Consumes `animation`. @return None. @stability experimental */
LNV_API void lnv_image_animation_destroy(LnvImageAnimation *animation);

/** Query format, dimensions, frame count (0 when unknown as in GIF), loop count, and alpha. @thread any-thread (exclusive) @ownership Borrows `animation`; writes `*out_info`. @return LNV_OK or LNV_ERR_INVALID_ARGUMENT. @stability experimental */
LNV_API LnvResult lnv_image_animation_info(const LnvImageAnimation *animation, LnvImageAnimationInfo *out_info);

/**
 * Decode and composite the next frame. Returns `LNV_ERR_NOT_FOUND` after the last frame (call
 * `lnv_image_animation_rewind` to start again). If a frame after frame 0 is corrupt, returns
 * `LNV_ERR_INVALID_DATA` and ends playback (rewind still works).
 * @thread any-thread (exclusive)
 * @ownership Borrows `animation`; `out_frame->pixels` stays as it is until `next` gives another frame or an error other than
 *            LNV_ERR_NOT_FOUND, or until `destroy`.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, or LNV_ERR_OUT_OF_MEMORY.
 * @stability experimental
 */
LNV_API LnvResult lnv_image_animation_next(LnvImageAnimation *animation, LnvImageFrame *out_frame);

/** Reset playback to before frame 0 (also recovers after an end-of-stream, corrupt frame, or OOM on restore-previous). @thread any-thread (exclusive) @ownership Mutates `animation`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_INVALID_DATA. @stability experimental */
LNV_API LnvResult lnv_image_animation_rewind(LnvImageAnimation *animation);

/* ---- Dominant colour extraction (RFC-0049 §5, experimental) --------------------------------- */

/** A colour of a picture and how much of the picture it is. @stability experimental */
typedef struct LnvImageColor {
    LnvColor8 color;
    float share;                      /* of the pixels, 0..1 */
} LnvImageColor;

/**
 * Extract the dominant colours of a straight RGBA8 image, sorted most frequent first.
 * Transparent pixels (alpha < 128) are ignored; if none remain, `*out_count` is 0. The same picture gives the
 * same colours on every platform. Looks at 128 x 128 pixels at most; takes about 80 KB of stack and links no decoder.
 * @param max_colors Maximum number of colours to return (1..16).
 * @thread any-thread
 * @ownership Borrows `rgba`; writes `out_colors[0..*out_count-1]` and `*out_count`.
 * @return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
 * @stability experimental
 */
LNV_API LnvResult lnv_image_main_colors(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t stride,
                                        LnvImageColor *out_colors, uint32_t max_colors, uint32_t *out_count);

/**
 * Pick one lively colour from `colors[0..count-1]` as an accent colour and adjust its Oklab
 * lightness until its WCAG contrast against `background` is at least 3:1. Hue and chroma stay, as far as sRGB has such a colour:
 * on a very bright background it can become paler.
 * Returns false if all of them are grey, or have a `share` of 0, or if there are none.
 * @thread any-thread
 * @ownership Borrows `colors`; writes `*out_accent` on true.
 * @return true if a chromatic accent was produced, false otherwise.
 * @stability experimental
 */
LNV_API bool lnv_image_accent_color(const LnvImageColor *colors, uint32_t count, LnvColor8 background,
                                    LnvColor8 *out_accent);

LNV_EXTERN_C_END

#endif /* LUNIVECT_IMAGE_H */
