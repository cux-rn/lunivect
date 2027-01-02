/*
 * Lunivect Image - decoding PNG and JPEG from memory into RGBA8 (T1-IMG-01, RFC-0004, ADR-0011).
 * SPDX-License-Identifier: MIT
 *
 * Input is untrusted: dimensions are checked against limits before any pixel memory is allocated,
 * every size computation is overflow-checked, and the decoder (Wuffs) is bounds-checked by
 * construction. Output is 8-bit RGBA, rows top to bottom; 16-bit files are reduced to 8 bits
 * (high byte), grey and palette images are expanded. What a file says about its colours (ICC
 * profiles, cICP, gAMA, cHRM) is applied only if `color` is set in the descriptor (RFC-0055);
 * otherwise the values are the file's, to be treated as sRGB.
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

/** What to do with the colours that a file describes (RFC-0055): lnv_image_color_srgb() or lnv_image_color_wide().
 *  Static, never freed. @stability experimental */
typedef struct LnvImageColorMode LnvImageColorMode;

typedef struct LnvImageDecodeDesc {
    uint32_t size;                    /* = sizeof(LnvImageDecodeDesc) */
    LnvImageAlpha alpha;              /* alpha convention of the output */
    LnvImageLimits limits;
    const LnvImageCodec *const *codecs; /* optional extra codecs (up to 8); borrowed; @stability experimental */
    uint32_t codec_count;               /* number of entries in `codecs` (0..8); @stability experimental */
    const LnvImageColorMode *color;     /* default NULL: the values of the file, to be treated as sRGB; @stability experimental */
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
    d.color = NULL;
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
LNV_MUST_CHECK LNV_API LnvResult lnv_image_decode(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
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

/* ---- Colours of a file (RFC-0055, experimental) --------------------------------------------- */

/**
 * Convert to sRGB what a file describes with an ICC profile (matrix and curves, or grey), cICP, or gAMA and cHRM. Colours that sRGB
 * does not have are clipped; HDR (PQ, HLG) is tone mapped. A file that says nothing, or that it is sRGB, keeps every byte. A
 * description that is broken, or a profile that has only lookup tables, does not stop the decoding: the values are taken as sRGB.
 * @thread any-thread
 * @ownership Returns a static singleton; never freed.
 * @return For `color` in LnvImageDecodeDesc, LnvImageAnimationDesc and LnvImageProviderDesc. Never NULL.
 * @stability experimental
 */
LNV_API const LnvImageColorMode *lnv_image_color_srgb(void);

/**
 * Keep all colours: half floats in extended sRGB for a file with colours outside of sRGB, with HDR, or with 16 bits per channel, and
 * RGBA8 for the others. For lnv_image_decode_wide and LnvImageProviderDesc; needs a window (or a target) that shows such colours to
 * make a difference, see lnv_window_color_auto.
 * @thread any-thread
 * @ownership Returns a static singleton; never freed.
 * @return For `color` in LnvImageProviderDesc; lnv_image_decode and lnv_image_animation_create refuse it. Never NULL.
 * @stability experimental
 */
LNV_API const LnvImageColorMode *lnv_image_color_wide(void);

/** Where the description of the colours comes from. @stability experimental */
typedef uint32_t LnvImageColorSource;
#define LNV_IMAGE_COLOR_NONE 0u    /* the file says nothing: sRGB */
#define LNV_IMAGE_COLOR_SRGB 1u    /* PNG sRGB, or a profile that is sRGB */
#define LNV_IMAGE_COLOR_GAMMA 2u   /* PNG gAMA, cHRM */
#define LNV_IMAGE_COLOR_ICC 3u
#define LNV_IMAGE_COLOR_CICP 4u    /* PNG cICP, or the cicp tag of a profile */

/** What a file says about its colours. @stability experimental */
typedef struct LnvImageColorInfo {
    uint32_t size;                    /* = sizeof(LnvImageColorInfo) */
    LnvImageColorSource source;
    bool ignored;                     /* there is a description, but it is broken, too large or of a kind that is not read: sRGB */
    bool convert;                     /* the values are not sRGB */
    bool wide;                        /* some colours of its space lie outside of sRGB */
    bool hdr;                         /* PQ or HLG */
    float max_nits;                   /* HDR: how bright the brightest pixel is, from PNG cLLI, else mDCV, else 1000; otherwise 0 */
} LnvImageColorInfo;

LNV_INLINE LnvImageColorInfo lnv_image_color_info_init(void)
{
    LnvImageColorInfo i;
    i.size = (uint32_t)sizeof(LnvImageColorInfo);
    i.source = LNV_IMAGE_COLOR_NONE;
    i.ignored = false;
    i.convert = false;
    i.wide = false;
    i.hdr = false;
    i.max_nits = 0.0f;
    return i;
}

/**
 * Read what a PNG, JPEG or WebP file says about its colours. Does not decode, and does not check the rest of the file.
 * @param out_info from lnv_image_color_info_init.
 * @ownership Borrows `ctx` and `data`; writes caller-owned `*out_info`.
 * @return LNV_OK (also for a file without a description, or with a broken one), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not an
 *         image), LNV_ERR_OUT_OF_MEMORY.
 * @thread any-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_image_color_info(LnvContext *ctx, const void *data, size_t size, LnvImageColorInfo *out_info);

/** How the pixels of a picture are stored. @stability experimental */
typedef uint32_t LnvImagePixels;
#define LNV_IMAGE_PIXELS_RGBA8 0u
#define LNV_IMAGE_PIXELS_RGBA16F 1u   /* four half floats, extended sRGB: LNV_RENDER2D_IMAGE_RGBA16F */

/** A picture with all its colours. Release with lnv_wide_image_free. @stability experimental */
typedef struct LnvWideImage {
    uint32_t size;                    /* = sizeof(LnvWideImage) */
    uint32_t width, height;
    uint32_t stride;                  /* bytes per row = width * 4 or width * 8 */
    LnvImageAlpha alpha;
    LnvImagePixels format;            /* RGBA16F only if the file has colours that need it, or 16 bits per channel */
    float max_light;                  /* more than 1: make the image with lnv_render2d_image_create_hdr */
    uint8_t *pixels;                  /* `stride * height` bytes, aligned to 16 */
    size_t pixels_size;
    const LnvAllocator *allocator;    /* the context's allocator, for lnv_wide_image_free */
} LnvWideImage;

LNV_INLINE LnvWideImage lnv_wide_image_init(void)
{
    LnvWideImage i;
    i.size = (uint32_t)sizeof(LnvWideImage);
    i.width = 0u;
    i.height = 0u;
    i.stride = 0u;
    i.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
    i.format = LNV_IMAGE_PIXELS_RGBA8;
    i.max_light = 1.0f;
    i.pixels = NULL;
    i.pixels_size = 0u;
    i.allocator = NULL;
    return i;
}

/**
 * As lnv_image_decode with lnv_image_color_wide(), whatever `desc->color` says.
 * @param desc NULL = defaults (straight alpha, default limits, PNG and JPEG only).
 * @param out_image from lnv_wide_image_init; what it held is not freed.
 * @return As lnv_image_decode. On failure `out_image` is as lnv_wide_image_init gives it.
 * @ownership The caller owns `out_image->pixels`; release them with lnv_wide_image_free.
 * @thread any-thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_image_decode_wide(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                                                       LnvWideImage *out_image);

/** Release the pixels; the struct is then as from lnv_wide_image_init. Accepts NULL. @thread any-thread @ownership Consumes `image->pixels`. @return None. @stability experimental */
LNV_API void lnv_wide_image_free(LnvWideImage *image);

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
    const LnvImageColorMode *color;   /* default NULL, or lnv_image_color_srgb() */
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
    d.color = NULL;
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
LNV_MUST_CHECK LNV_API LnvResult lnv_image_animation_create(LnvContext *ctx, const void *data, size_t size,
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
