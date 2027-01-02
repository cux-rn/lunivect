# Module `image`

Generated from the headers below; do not edit.

## `lunivect/image.h`

Lunivect Image - decoding PNG and JPEG from memory into RGBA8 (T1-IMG-01, RFC-0004, ADR-0011).
SPDX-License-Identifier: MIT

Input is untrusted: dimensions are checked against limits before any pixel memory is allocated,
every size computation is overflow-checked, and the decoder (Wuffs) is bounds-checked by
construction. Output is 8-bit RGBA, rows top to bottom; 16-bit files are reduced to 8 bits
(high byte), grey and palette images are expanded. What a file says about its colours (ICC
profiles, cICP, gAMA, cHRM) is applied only if `color` is set in the descriptor (RFC-0055);
otherwise the values are the file's, to be treated as sRGB.

Threading: every function may be called on any thread (decoding has no shared state); `ctx`
only provides the allocator and the calling thread's error message.
@stability stable

#### `LnvImageFormat`

```c
typedef uint32_t LnvImageFormat;
```

```c
#define LNV_IMAGE_FORMAT_UNKNOWN 0u
#define LNV_IMAGE_FORMAT_PNG 1u
#define LNV_IMAGE_FORMAT_JPEG 2u
#define LNV_IMAGE_FORMAT_GIF 3u
#define LNV_IMAGE_FORMAT_WEBP 4u
```

#### `LnvImageCodec`

```c
typedef struct LnvImageCodec LnvImageCodec;
```

A format that this program can read besides PNG and JPEG. Static, never freed. @stability experimental

#### `lnv_image_codec_gif`

```c
LNV_API const LnvImageCodec *lnv_image_codec_gif(void);
```

Built-in GIF image codec (static and animated). Pass in `codecs` to link only when needed.
@thread any-thread
@ownership Returns a static singleton; never freed.
@return Non-NULL pointer to the GIF codec descriptor.
@stability experimental

#### `lnv_image_codec_webp`

```c
LNV_API const LnvImageCodec *lnv_image_codec_webp(void);
```

Built-in WebP image codec (static and animated). Pass in `codecs` to link only when needed.
@thread any-thread
@ownership Returns a static singleton; never freed.
@return Non-NULL pointer to the WebP codec descriptor.
@stability experimental

#### `LnvImageAlpha`

```c
typedef uint32_t LnvImageAlpha;
```

```c
#define LNV_IMAGE_ALPHA_STRAIGHT 0u        /* colour not multiplied by alpha (as stored in PNG) */
#define LNV_IMAGE_ALPHA_PREMULTIPLIED 1u   /* colour = round(colour * alpha / 255) (what blending wants) */
```

```c
#define LNV_IMAGE_DEFAULT_MAX_DIMENSION 16384u                 /* = the GPU texture size limit */
#define LNV_IMAGE_DEFAULT_MAX_PIXELS (64ull * 1024u * 1024u)   /* 256 MiB of RGBA8 */
```

Defaults for a zero field of LnvImageLimits.

#### `LnvImageLimits`

```c
typedef struct LnvImageLimits {
    uint32_t max_width, max_height;   /* 0 = LNV_IMAGE_DEFAULT_MAX_DIMENSION */
    uint64_t max_pixels;              /* width * height; 0 = LNV_IMAGE_DEFAULT_MAX_PIXELS */
} LnvImageLimits;
```

#### `LnvImageInfo`

```c
typedef struct LnvImageInfo {
    LnvImageFormat format;
    uint32_t width, height;
    bool has_alpha;                   /* the file can carry transparency (alpha channel or tRNS) */
} LnvImageInfo;
```

#### `LnvImageColorMode`

```c
typedef struct LnvImageColorMode LnvImageColorMode;
```

What to do with the colours that a file describes (RFC-0055): lnv_image_color_srgb() or lnv_image_color_wide().
 Static, never freed. @stability experimental

#### `LnvImageDecodeDesc`

```c
typedef struct LnvImageDecodeDesc {
    uint32_t size;                    /* = sizeof(LnvImageDecodeDesc) */
    LnvImageAlpha alpha;              /* alpha convention of the output */
    LnvImageLimits limits;
    const LnvImageCodec *const *codecs; /* optional extra codecs (up to 8); borrowed; @stability experimental */
    uint32_t codec_count;               /* number of entries in `codecs` (0..8); @stability experimental */
    const LnvImageColorMode *color;     /* default NULL: the values of the file, to be treated as sRGB; @stability experimental */
} LnvImageDecodeDesc;
```

#### `lnv_image_decode_desc_default`

```c
LNV_INLINE LnvImageDecodeDesc lnv_image_decode_desc_default(void)
;
```

#### `LnvImage`

```c
typedef struct LnvImage {
    uint32_t width, height;
    uint32_t stride;                  /* bytes per row = width * 4 */
    LnvImageAlpha alpha;
    uint8_t *pixels;                  /* RGBA8, `stride * height` bytes */
    size_t pixels_size;
    const LnvAllocator *allocator;    /* the context's allocator, for lnv_image_free */
} LnvImage;
```

A decoded image. Release with lnv_image_free.

#### `lnv_image_detect`

```c
LNV_API LnvImageFormat lnv_image_detect(const void *data, size_t size);
```

The format the first bytes announce (PNG, JPEG, GIF or WebP signature), or LNV_IMAGE_FORMAT_UNKNOWN. @thread any-thread @ownership Borrows `data`. @return Detected `LnvImageFormat`.

#### `lnv_image_info`

```c
LNV_API LnvResult lnv_image_info(LnvContext *ctx, const void *data, size_t size, LnvImageInfo *out_info);
```

Read only the header: format, dimensions and whether there is alpha. Cheap; use it to check
sizes before deciding to decode. Works for PNG, JPEG, GIF and WebP without passing a codec.
@ownership Borrows `ctx` and `data`; writes caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (unknown format, or a variant the
        decoder does not handle), LNV_ERR_INVALID_DATA (corrupt or truncated header),
        LNV_ERR_OUT_OF_MEMORY.
@thread any-thread

#### `lnv_image_decode`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_image_decode(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                                                  LnvImage *out_image);
```

Decode an image file held in memory into RGBA8. PNG and JPEG work out of the box; pass
`lnv_image_codec_gif()` or `lnv_image_codec_webp()` in `desc->codecs` for GIF or WebP.
For animated images, the composited first frame is returned.
@param desc NULL = defaults (straight alpha, default limits, PNG and JPEG only).
@return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_UNSUPPORTED; LNV_ERR_INVALID_DATA (corrupt or
        truncated data: nothing is returned, partial images are not); LNV_ERR_LIMIT_EXCEEDED (the
        header's dimensions exceed `desc->limits`; checked before allocating); LNV_ERR_OUT_OF_MEMORY.
        On failure `out_image` is zeroed.
@ownership The caller owns `out_image->pixels`; release them with lnv_image_free.
@thread any-thread

#### `lnv_image_free`

```c
LNV_API void lnv_image_free(LnvImage *image);
```

Release the pixels and zero the struct. Accepts NULL and a zeroed image. @thread any-thread @ownership Consumes `image->pixels`. @return None.

#### `lnv_image_premultiply_rgba8`

```c
LNV_API void lnv_image_premultiply_rgba8(uint8_t *pixels, size_t pixel_count);
```

Convert `pixel_count` RGBA8 pixels in place from straight to premultiplied alpha:
c' = (c * a + 127) / 255, exactly.
@thread any-thread
@ownership Mutates caller-owned `pixels` in place.
@return None.

#### `lnv_image_color_srgb`

```c
LNV_API const LnvImageColorMode *lnv_image_color_srgb(void);
```

Convert to sRGB what a file describes with an ICC profile (matrix and curves, or grey), cICP, or gAMA and cHRM. Colours that sRGB
does not have are clipped; HDR (PQ, HLG) is tone mapped. A file that says nothing, or that it is sRGB, keeps every byte. A
description that is broken, or a profile that has only lookup tables, does not stop the decoding: the values are taken as sRGB.
@thread any-thread
@ownership Returns a static singleton; never freed.
@return For `color` in LnvImageDecodeDesc, LnvImageAnimationDesc and LnvImageProviderDesc. Never NULL.
@stability experimental

#### `lnv_image_color_wide`

```c
LNV_API const LnvImageColorMode *lnv_image_color_wide(void);
```

Keep all colours: half floats in extended sRGB for a file with colours outside of sRGB, with HDR, or with 16 bits per channel, and
RGBA8 for the others. For lnv_image_decode_wide and LnvImageProviderDesc; needs a window (or a target) that shows such colours to
make a difference, see lnv_window_color_auto.
@thread any-thread
@ownership Returns a static singleton; never freed.
@return For `color` in LnvImageProviderDesc; lnv_image_decode and lnv_image_animation_create refuse it. Never NULL.
@stability experimental

#### `LnvImageColorSource`

```c
typedef uint32_t LnvImageColorSource;
```

Where the description of the colours comes from. @stability experimental

```c
#define LNV_IMAGE_COLOR_NONE 0u    /* the file says nothing: sRGB */
#define LNV_IMAGE_COLOR_SRGB 1u    /* PNG sRGB, or a profile that is sRGB */
#define LNV_IMAGE_COLOR_GAMMA 2u   /* PNG gAMA, cHRM */
#define LNV_IMAGE_COLOR_ICC 3u
#define LNV_IMAGE_COLOR_CICP 4u    /* PNG cICP, or the cicp tag of a profile */
```

#### `LnvImageColorInfo`

```c
typedef struct LnvImageColorInfo {
    uint32_t size;                    /* = sizeof(LnvImageColorInfo) */
    LnvImageColorSource source;
    bool ignored;                     /* there is a description, but it is broken, too large or of a kind that is not read: sRGB */
    bool convert;                     /* the values are not sRGB */
    bool wide;                        /* some colours of its space lie outside of sRGB */
    bool hdr;                         /* PQ or HLG */
    float max_nits;                   /* HDR: how bright the brightest pixel is, from PNG cLLI, else mDCV, else 1000; otherwise 0 */
} LnvImageColorInfo;
```

What a file says about its colours. @stability experimental

#### `lnv_image_color_info_init`

```c
LNV_INLINE LnvImageColorInfo lnv_image_color_info_init(void)
;
```

#### `lnv_image_color_info`

```c
LNV_API LnvResult lnv_image_color_info(LnvContext *ctx, const void *data, size_t size, LnvImageColorInfo *out_info);
```

Read what a PNG, JPEG or WebP file says about its colours. Does not decode, and does not check the rest of the file.
@param out_info from lnv_image_color_info_init.
@ownership Borrows `ctx` and `data`; writes caller-owned `*out_info`.
@return LNV_OK (also for a file without a description, or with a broken one), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not an
        image), LNV_ERR_OUT_OF_MEMORY.
@thread any-thread
@stability experimental

#### `LnvImagePixels`

```c
typedef uint32_t LnvImagePixels;
```

How the pixels of a picture are stored. @stability experimental

```c
#define LNV_IMAGE_PIXELS_RGBA8 0u
#define LNV_IMAGE_PIXELS_RGBA16F 1u   /* four half floats, extended sRGB: LNV_RENDER2D_IMAGE_RGBA16F */
```

#### `LnvWideImage`

```c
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
```

A picture with all its colours. Release with lnv_wide_image_free. @stability experimental

#### `lnv_wide_image_init`

```c
LNV_INLINE LnvWideImage lnv_wide_image_init(void)
;
```

#### `lnv_image_decode_wide`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_image_decode_wide(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                                                       LnvWideImage *out_image);
```

As lnv_image_decode with lnv_image_color_wide(), whatever `desc->color` says.
@param desc NULL = defaults (straight alpha, default limits, PNG and JPEG only).
@param out_image from lnv_wide_image_init; what it held is not freed.
@return As lnv_image_decode. On failure `out_image` is as lnv_wide_image_init gives it.
@ownership The caller owns `out_image->pixels`; release them with lnv_wide_image_free.
@thread any-thread
@stability experimental

#### `lnv_wide_image_free`

```c
LNV_API void lnv_wide_image_free(LnvWideImage *image);
```

Release the pixels; the struct is then as from lnv_wide_image_init. Accepts NULL. @thread any-thread @ownership Consumes `image->pixels`. @return None. @stability experimental

#### `LnvImageAnimation`

```c
typedef struct LnvImageAnimation LnvImageAnimation;
```

```c
#define LNV_IMAGE_ANIMATION_DEFAULT_MAX_DIMENSION 4096u
#define LNV_IMAGE_ANIMATION_DEFAULT_MAX_PIXELS (4096ull * 4096ull)
```

#### `LnvImageAnimationDesc`

```c
typedef struct LnvImageAnimationDesc {
    uint32_t size;                    /* = sizeof(LnvImageAnimationDesc) */
    LnvImageAlpha alpha;              /* of the frames */
    LnvImageLimits limits;            /* 0: 4096 x 4096 */
    const LnvImageCodec *const *codecs; /* optional extra codecs (up to 8); borrowed */
    uint32_t codec_count;
    const LnvImageColorMode *color;   /* default NULL, or lnv_image_color_srgb() */
} LnvImageAnimationDesc;
```

How to read a picture that moves. @stability experimental

#### `lnv_image_animation_desc_default`

```c
LNV_INLINE LnvImageAnimationDesc lnv_image_animation_desc_default(void)
;
```

#### `LnvImageAnimationInfo`

```c
typedef struct LnvImageAnimationInfo {
    LnvImageFormat format;
    uint32_t width, height;
    uint32_t frame_count;             /* 0: not known before the end (GIF) */
    uint32_t loop_count;              /* how often it is shown; 0: for ever */
    bool has_alpha;
} LnvImageAnimationInfo;
```

What is known of it before the first frame. @stability experimental

#### `LnvImageFrame`

```c
typedef struct LnvImageFrame {
    const uint8_t *pixels;            /* RGBA8, the whole picture; until there is another frame, or an error */
    uint32_t stride;
    uint32_t index;                   /* from 0 */
    int64_t duration_ns;              /* how long it is shown */
    uint32_t dirty_x, dirty_y, dirty_width, dirty_height; /* what differs from the frame before */
} LnvImageFrame;
```

One frame of it, put together with the ones before. @stability experimental

#### `lnv_image_animation_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_image_animation_create(LnvContext *ctx, const void *data, size_t size,
                                                            const LnvImageAnimationDesc *desc,
                                                            LnvImageAnimation **out_animation);
```

Open an image in memory for frame-by-frame composited decoding (APNG, GIF, animated WebP, or a
single-frame still image). `data` must stay alive until `lnv_image_animation_destroy`.
Fails if the header is invalid, dimensions exceed limits, a required codec was not passed, or
frame 0 is corrupt.
@thread any-thread (one thread per animation instance at a time)
@ownership Borrows `ctx` and `data`; caller owns `*out_animation` (destroy with `lnv_image_animation_destroy`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA,
        LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_image_animation_destroy`

```c
LNV_API void lnv_image_animation_destroy(LnvImageAnimation *animation);
```

Destroy an animation and release its buffers. Accepts NULL. @thread any-thread (exclusive) @ownership Consumes `animation`. @return None. @stability experimental

#### `lnv_image_animation_info`

```c
LNV_API LnvResult lnv_image_animation_info(const LnvImageAnimation *animation, LnvImageAnimationInfo *out_info);
```

Query format, dimensions, frame count (0 when unknown as in GIF), loop count, and alpha. @thread any-thread (exclusive) @ownership Borrows `animation`; writes `*out_info`. @return LNV_OK or LNV_ERR_INVALID_ARGUMENT. @stability experimental

#### `lnv_image_animation_next`

```c
LNV_API LnvResult lnv_image_animation_next(LnvImageAnimation *animation, LnvImageFrame *out_frame);
```

Decode and composite the next frame. Returns `LNV_ERR_NOT_FOUND` after the last frame (call
`lnv_image_animation_rewind` to start again). If a frame after frame 0 is corrupt, returns
`LNV_ERR_INVALID_DATA` and ends playback (rewind still works).
@thread any-thread (exclusive)
@ownership Borrows `animation`; `out_frame->pixels` stays as it is until `next` gives another frame or an error other than
           LNV_ERR_NOT_FOUND, or until `destroy`.
@return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_image_animation_rewind`

```c
LNV_API LnvResult lnv_image_animation_rewind(LnvImageAnimation *animation);
```

Reset playback to before frame 0 (also recovers after an end-of-stream, corrupt frame, or OOM on restore-previous). @thread any-thread (exclusive) @ownership Mutates `animation`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_INVALID_DATA. @stability experimental

#### `LnvImageColor`

```c
typedef struct LnvImageColor {
    LnvColor8 color;
    float share;                      /* of the pixels, 0..1 */
} LnvImageColor;
```

A colour of a picture and how much of the picture it is. @stability experimental

#### `lnv_image_main_colors`

```c
LNV_API LnvResult lnv_image_main_colors(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t stride,
                                        LnvImageColor *out_colors, uint32_t max_colors, uint32_t *out_count);
```

Extract the dominant colours of a straight RGBA8 image, sorted most frequent first.
Transparent pixels (alpha < 128) are ignored; if none remain, `*out_count` is 0. The same picture gives the
same colours on every platform. Looks at 128 x 128 pixels at most; takes about 80 KB of stack and links no decoder.
@param max_colors Maximum number of colours to return (1..16).
@thread any-thread
@ownership Borrows `rgba`; writes `out_colors[0..*out_count-1]` and `*out_count`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_image_accent_color`

```c
LNV_API bool lnv_image_accent_color(const LnvImageColor *colors, uint32_t count, LnvColor8 background,
                                    LnvColor8 *out_accent);
```

Pick one lively colour from `colors[0..count-1]` as an accent colour and adjust its Oklab
lightness until its WCAG contrast against `background` is at least 3:1. Hue and chroma stay, as far as sRGB has such a colour:
on a very bright background it can become paler.
Returns false if all of them are grey, or have a `share` of 0, or if there are none.
@thread any-thread
@ownership Borrows `colors`; writes `*out_accent` on true.
@return true if a chromatic accent was produced, false otherwise.
@stability experimental

## `lunivect/image_provider.h`

Lunivect Image - asynchronous image provider (T5-OPUS-I, RFC-0034).
SPDX-License-Identifier: MIT

Fetches encoded image bytes via app-registered URL schemes on worker jobs (a private lazy
LnvJobPool by default, or an app-supplied LnvJobExecutor), decodes and resizes with premultiplied
sRGB area-averaging downscale / bilinear upscale to bucketed target pixels, deduplicates in-flight
keys, caches decoded pixels in a byte-budgeted pinned LRU, caches repeatable failures (bounded
to 1024), and notifies idle UIs outside provider locks.

No network client or default filesystem access is built in; register `lnv_image_fetch_file`
explicitly if you want `file://` loading from a sandboxed `LnvFileSystem`.
@stability experimental

#### `LnvImageProvider`

```c
typedef struct LnvImageProvider LnvImageProvider;
```

#### `LnvImageReqId`

```c
typedef uint32_t LnvImageReqId;           /* 0 = invalid */
```

#### `LnvImagePriority`

```c
typedef uint32_t LnvImagePriority;
```

```c
#define LNV_IMAGE_PRIORITY_LOW    0u      /* prefetch / near-viewport items */
#define LNV_IMAGE_PRIORITY_NORMAL 1u      /* default */
#define LNV_IMAGE_PRIORITY_HIGH   2u      /* visible viewport items */
```

#### `LnvImageStatus`

```c
typedef uint32_t LnvImageStatus;
```

```c
#define LNV_IMAGE_STATUS_PENDING   0u     /* queued or fetching/decoding */
#define LNV_IMAGE_STATUS_READY     1u     /* decoded pixels valid on owner thread until release/destroy */
#define LNV_IMAGE_STATUS_FAILED    2u     /* fetch, decode, or limit error */
#define LNV_IMAGE_STATUS_CANCELLED 3u     /* cancelled or evicted while queued */
```

#### `LnvImageRequestFlags`

```c
typedef uint32_t LnvImageRequestFlags;
```

```c
#define LNV_IMAGE_REQUEST_EXACT_SIZE (1u << 0) /* skip size bucketing; still preserves aspect & max_target_dim */
```

```c
#define LNV_IMAGE_PROVIDER_MAX_SCHEMES        32u
#define LNV_IMAGE_PROVIDER_MAX_FAILED_ENTRIES 1024u
```

#### `LnvImageSchemeFetchFn`

```c
typedef LnvResult (*LnvImageSchemeFetchFn)(void *user,
                                           const char *uri,
                                           const LnvAtomicU32 *cancel_flag,
                                           size_t max_source_bytes,
                                           const LnvAllocator *allocator,
                                           uint8_t **out_bytes,
                                           size_t *out_size);
```

Worker-thread callback that loads encoded image bytes for a custom URL scheme.
Returned `*out_bytes` must be allocated with `allocator` (freed via `lnv_free(allocator, *out_bytes, *out_size, 1)`)
and must not exceed `max_source_bytes`. Implementations must poll `cancel_flag` via
`lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE)` and return `LNV_ERR_CANCELLED` promptly
when non-zero, otherwise `lnv_image_provider_destroy` will block in `lnv_job_group_wait`.
Long-blocking sources (such as network I/O) should pass a dedicated `LnvJobExecutor`;
the default private pool only has `min(4, cpu/2)` worker threads.
Never touch UI/GPU/owner-thread objects or call back into `provider`.
@thread worker thread
@stability experimental

#### `LnvImageReadyNotifyFn`

```c
typedef void (*LnvImageReadyNotifyFn)(void *user);
```

Optional wake callback invoked once when the ready queue transitions from empty to non-empty,
regardless of whether the entry was pushed by a worker thread or the owner thread (including
`cancel`, full-queue eviction, and cache hits with `out_immediate == NULL`).
Always called with NO provider mutex held; never called after destroy returns.
Because it may fire synchronously inside `request` / `cancel`, the callback must only wake the
UI (e.g. `lnv_platform_wake` / `lnv_app_wake`) and must NEVER call back into `provider`.
@thread worker thread or owner thread
@stability experimental

#### `LnvImageSchemeDesc`

```c
typedef struct LnvImageSchemeDesc {
    uint32_t size;                        /* = sizeof(LnvImageSchemeDesc) */
    const char *scheme;                   /* lowercase ASCII [a-z][a-z0-9+.-]{0,31}, without "://" */
    LnvImageSchemeFetchFn fetch;          /* required */
    void *user;                           /* optional; must outlive destroy */
} LnvImageSchemeDesc;
```

#### `lnv_image_scheme_desc_default`

```c
LNV_INLINE LnvImageSchemeDesc lnv_image_scheme_desc_default(void)
;
```

#### `LnvImageProviderDesc`

```c
typedef struct LnvImageProviderDesc {
    uint32_t size;                        /* = sizeof(LnvImageProviderDesc) */
    const LnvJobExecutor *jobs;           /* NULL = private lazy LnvJobPool (does NOT borrow ctx jobs);
                                           * explicit executor risks blocking shared workers on slow IO
                                           * and running fetch on the owner thread during help-work. */
    uint32_t worker_count;                /* private lazy pool threads only; 0 = min(4, max(1, cpu/2)), cap 8 */
    uint32_t concurrency;                 /* max concurrent pull jobs; 0 = auto from pool/executor */
    LnvImageReadyNotifyFn on_ready;       /* optional lock-free wake callback */
    void *on_ready_user;                  /* borrowed; must outlive destroy */
    size_t cache_budget_bytes;            /* 0 = 64 MiB decoded RGBA8 LRU budget */
    size_t max_decode_bytes;              /* 0 = 128 MiB concurrent header-estimated decode peak */
    size_t max_source_bytes;              /* 0 = 16 MiB encoded source byte cap */
    uint32_t max_queued_requests;         /* 0 = 512, cap 4096 */
    uint32_t max_target_dim;              /* 0 = 2048 */
    LnvImageAlpha output_alpha;           /* default LNV_IMAGE_ALPHA_PREMULTIPLIED */
    LnvImageLimits decode_limits;         /* forwarded to lnv_image_decode */
    const LnvImageCodec *const *codecs;   /* optional extra codecs (up to 8); array borrowed until destroy; @stability experimental */
    uint32_t codec_count;                 /* number of entries in `codecs` (0..8); @stability experimental */
    const LnvImageColorMode *color;       /* default NULL, lnv_image_color_srgb() or lnv_image_color_wide(); @stability experimental */
} LnvImageProviderDesc;
```

#### `lnv_image_provider_desc_default`

```c
LNV_INLINE LnvImageProviderDesc lnv_image_provider_desc_default(void)
;
```

#### `LnvImageRequestDesc`

```c
typedef struct LnvImageRequestDesc {
    uint32_t size;                        /* = sizeof(LnvImageRequestDesc) */
    const char *uri;                      /* required UTF-8, <= 4096 B, must start with "scheme:" */
    uint32_t target_width;                /* 0 = aspect-derived; both 0 = source size, scaled down proportionally if exceeding max_target_dim */
    uint32_t target_height;               /* 0 = aspect-derived */
    uint32_t fit_mode;                    /* 0 = contain, 1 = cover (center crop to bucketed dims;
                                           * pass LNV_IMAGE_REQUEST_EXACT_SIZE for exact aspect ratio) */
    LnvImagePriority priority;            /* LOW / NORMAL / HIGH */
    LnvImageRequestFlags flags;           /* 0 or LNV_IMAGE_REQUEST_EXACT_SIZE */
} LnvImageRequestDesc;
```

#### `lnv_image_request_desc_default`

```c
LNV_INLINE LnvImageRequestDesc lnv_image_request_desc_default(void)
;
```

#### `LnvImageReadyView`

```c
typedef struct LnvImageReadyView {
    uint32_t size;                        /* = sizeof(LnvImageReadyView) */
    LnvImageReqId req_id;
    LnvImageStatus status;
    LnvResult error;                      /* set when status == LNV_IMAGE_STATUS_FAILED */
    uint32_t width;                       /* actual output width (may differ due to bucketing/aspect) */
    uint32_t height;                      /* actual output height */
    LnvImageAlpha alpha;
    bool from_cache;                      /* true on LRU or failure cache hit (incl. poll_ready) */
    uint8_t format;                       /* LNV_IMAGE_PIXELS_*: RGBA8, except with lnv_image_color_wide() for pictures that need more */
    uint8_t reserved[2];                  /* must be 0; eliminates internal and tail padding */
    const uint8_t *rgba_pixels;           /* valid until release(req_id) or destroy; rows of width * 4 bytes, or * 8 with RGBA16F */
    size_t byte_size;
} LnvImageReadyView;
```

#### `lnv_image_ready_view_init`

```c
LNV_INLINE LnvImageReadyView lnv_image_ready_view_init(void)
;
```

#### `LnvImageProviderStats`

```c
typedef struct LnvImageProviderStats {
    uint32_t size;                        /* = sizeof(LnvImageProviderStats) */
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t failed_cache_hits;
    uint64_t inflight_dedups;
    uint64_t completed_count;
    uint64_t failed_count;
    uint64_t cancelled_count;
    uint64_t evicted_count;
    uint64_t total_decode_ns;
    size_t lru_bytes;
    size_t pinned_bytes;
    size_t active_decode_bytes;
    uint32_t active_workers;
    uint32_t queued_requests;
    uint32_t inflight_requests;
    uint32_t failed_cache_entries;
} LnvImageProviderStats;
```

#### `lnv_image_provider_stats_init`

```c
LNV_INLINE LnvImageProviderStats lnv_image_provider_stats_init(void)
;
```

#### `lnv_image_provider_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_image_provider_create(LnvContext *ctx,
                                                           const LnvImageProviderDesc *desc,
                                                           LnvImageProvider **out);
```

Create an asynchronous image provider bound to `ctx`. Does not spawn threads on create.
@ownership Borrows `ctx`, `desc`, and `desc->jobs`; caller owns `*out` (destroy with `lnv_image_provider_destroy`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@thread owner thread
@stability experimental

#### `lnv_image_provider_destroy`

```c
LNV_API void lnv_image_provider_destroy(LnvImageProvider *provider);
```

Cancel all queued/in-flight requests, wait via `lnv_job_group_wait`, destroy any lazy pool,
and release all cached pixels. `on_ready` is never called after return. Accepts NULL.
@ownership Consumes `provider`; callers must not retain `LnvImageReadyView::rgba_pixels` past return.
@return None.
@thread owner thread
@stability experimental

#### `lnv_image_provider_register_scheme`

```c
LNV_API LnvResult lnv_image_provider_register_scheme(LnvImageProvider *provider,
                                                     const LnvImageSchemeDesc *scheme);
```

Register a custom URL scheme (append-only; overwriting is rejected).
@ownership Borrows `provider` and `scheme`; `scheme->user` must remain valid until destroy returns.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_WRONG_THREAD.
@thread owner thread
@stability experimental

#### `lnv_image_provider_request`

```c
LNV_API LnvResult lnv_image_provider_request(LnvImageProvider *provider,
                                             const LnvImageRequestDesc *req,
                                             LnvImageReqId *out_id,
                                             LnvImageReadyView *out_immediate);
```

Request an image at target pixel dimensions. Always assigns a distinct `*out_id` (even when deduplicated).
On LRU hit or repeatable-failure-cache hit, populates `*out_immediate` (caller passes initialized `size`)
and returns LNV_OK immediately. Only repeatable errors (`NOT_FOUND`, `INVALID_DATA`,
`UNSUPPORTED`, `LIMIT_EXCEEDED`) are cached; `CANCELLED`, `ACCESS_DENIED` (e.g. transient sharing
violation), `OUT_OF_MEMORY`, `IO`, and pool-creation failures are never cached.
Every non-immediate request yields exactly one terminal result via `lnv_image_provider_poll_ready`.
@ownership Borrows `provider` and `req`; writes `*out_id` and optionally `*out_immediate`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_BUSY, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@thread owner thread
@stability experimental

#### `lnv_image_provider_set_priority`

```c
LNV_API void lnv_image_provider_set_priority(LnvImageProvider *provider,
                                             LnvImageReqId id,
                                             LnvImagePriority priority);
```

Adjust priority of a queued request (effective until a worker pops it). No-op if unknown/started.
@ownership Borrows `provider`.
@return None.
@thread owner thread
@stability experimental

#### `lnv_image_provider_cancel`

```c
LNV_API void lnv_image_provider_cancel(LnvImageProvider *provider, LnvImageReqId id);
```

Cancel a request on the owner thread. Queued requests emit CANCELLED immediately; in-flight jobs
set their atomic `cancel_flag` once no active caller remains. No-op for NULL or unknown/finished `id`.
@ownership Borrows `provider`.
@return None.
@thread owner thread
@stability experimental

#### `lnv_image_provider_poll_ready`

```c
LNV_API bool lnv_image_provider_poll_ready(LnvImageProvider *provider,
                                           LnvImageReadyView *out_view);
```

Pop one completed result without blocking or running IO/decode.
Only `LNV_IMAGE_STATUS_READY` holds a pin that requires `lnv_image_provider_release`.
@ownership Borrows `provider`; writes caller-owned `out_view` (caller initializes `out_view->size`).
@return true if a view was written, false if the ready queue is empty or args are invalid.
@thread owner thread
@stability experimental

#### `lnv_image_provider_release`

```c
LNV_API void lnv_image_provider_release(LnvImageProvider *provider, LnvImageReqId id);
```

Release the pin associated with `id`. Harmless no-op for NULL, unknown, FAILED, or CANCELLED ids.
@ownership Releases pin held for `id`.
@return None.
@thread owner thread
@stability experimental

#### `lnv_image_provider_max_light`

```c
LNV_API float lnv_image_provider_max_light(LnvImageProvider *provider, LnvImageReqId id);
```

How bright the brightest pixel of a picture is that is READY and not released, in times white, linear. More than 1 only with
lnv_image_color_wide() for HDR pictures: make the image with lnv_render2d_image_create_hdr then.
@ownership Borrows `provider`.
@return At least 1; 1 also for NULL and for an id that has no picture.
@thread owner thread
@stability experimental

#### `lnv_image_provider_invalidate`

```c
LNV_API void lnv_image_provider_invalidate(LnvImageProvider *provider, const char *uri);
```

Drop all cached sizes and failure-cache entries for `uri`. Already-pinned views remain valid
until released; in-flight results for `uri` still deliver once to waiters but do not enter cache.
@ownership Borrows `provider` and `uri`.
@return None.
@thread owner thread
@stability experimental

#### `lnv_image_provider_clear_cache`

```c
LNV_API void lnv_image_provider_clear_cache(LnvImageProvider *provider);
```

Immediately free all unpinned LRU entries and clear the failure cache (e.g. on LNV_EVENT_LOW_MEMORY).
@ownership Borrows `provider`.
@return None.
@thread owner thread
@stability experimental

#### `lnv_image_provider_get_stats`

```c
LNV_API LnvResult lnv_image_provider_get_stats(const LnvImageProvider *provider,
                                               LnvImageProviderStats *out);
```

Snapshot cache, queue, decode, and memory statistics.
@ownership Borrows `provider`; writes caller-owned `out` (caller initializes `out->size`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@thread owner thread
@stability experimental

#### `lnv_image_fetch_file`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_image_fetch_file(void *user,
                                                      const char *uri,
                                                      const LnvAtomicU32 *cancel_flag,
                                                      size_t max_source_bytes,
                                                      const LnvAllocator *allocator,
                                                      uint8_t **out_bytes,
                                                      size_t *out_size);
```

Optional built-in `LnvImageSchemeFetchFn` backed by `lnv_fs_read_all`.
`user` must be a non-NULL borrowed `const LnvFileSystem *` (e.g. from `lnv_dir_file_system_create`).
Strips the `"file://"` prefix and one `'/'`, checks `cancel_flag`, and enforces `max_source_bytes` before reading.
What is left is a name in that file system ("file:///icons/a.png" and "file://icons/a.png" are "icons/a.png"), not a
path of this computer: for the address that `lnv_url_from_file_path` makes take `lnv_image_fetch_local_file`. `%XX` in it stands for
a byte ("my%20cover.png" is "my cover.png"), so a '%' of the name is written "%25"; '?' and '#' belong to the name.
Only linked into static binaries when explicitly referenced.
@ownership Borrows `user`, `uri`, `cancel_flag`, and `allocator`; caller frees `*out_bytes` via `lnv_free`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PARSE (a '%' without two hexadecimal digits), LNV_ERR_INVALID_DATA
        (the name is not UTF-8 or has U+0000 in it, or the file is empty), LNV_ERR_CANCELLED, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED (also "..", written as it is or as "%2E%2E", that leaves the folder),
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
@thread worker thread
@stability experimental

#### `lnv_image_fetch_local_file`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_image_fetch_local_file(void *user,
                                                            const char *uri,
                                                            const LnvAtomicU32 *cancel_flag,
                                                            size_t max_source_bytes,
                                                            const LnvAllocator *allocator,
                                                            uint8_t **out_bytes,
                                                            size_t *out_size);
```

The same for pictures anywhere on this computer: the address is the one that `lnv_url_from_file_path` makes of a whole path
("file:///C:/Photos/a%20b.jpg", "file:///home/me/a.png"). For a program in which the user chooses the files. **Do not
register it when addresses come from a document, a web page or another person**: whoever writes the address decides which
file is read. `lnv_image_fetch_file` reads only what is in one folder.
Files of other computers ("file://server/share/a.png") are refused on Windows, because to open one sends the sign-in of the
user there. Devices and pipes are refused, too.
@param user Not used; NULL.
@ownership Borrows `uri`, `cancel_flag`, and `allocator`; caller frees `*out_bytes` via `lnv_free`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a file: address, no whole path, a device or a pipe), LNV_ERR_UNSUPPORTED (another
        computer), LNV_ERR_PARSE, LNV_ERR_INVALID_DATA (the file is empty; an encoded '/' or U+0000), LNV_ERR_CANCELLED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_NOT_FOUND (also for a
        folder), LNV_ERR_ACCESS_DENIED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
@thread worker thread
@stability experimental

## `lunivect/image_ui.h`

Lunivect - Optional header-only inline bridge between Lunivect::Image and UI AnimatedImage
(T6-FX-11, RFC-0049 §4).
SPDX-License-Identifier: MIT

Pure LNV_INLINE helper: adds zero library targets and zero module dependency edges.
Include only in translation units that link both Lunivect::Image and Lunivect::UI.
@stability experimental

#### `lnv_img_ui_anim_next_`

```c
LNV_INLINE LnvResult lnv_img_ui_anim_next_(void *user, bool restart, LnvUiFrame *out_frame)
;
```

#### `lnv_img_ui_anim_release_`

```c
LNV_INLINE void lnv_img_ui_anim_release_(void *user)
;
```

#### `lnv_animated_image_set`

```c
LNV_INLINE LnvResult lnv_animated_image_set(LnvUi *ui, LnvNode node, LnvImageAnimation *animation)
;
```

Give `animation` to an `AnimatedImage` node, which plays it; NULL: the node has no picture. The one that the node had before is
destroyed. An animation that the node has already starts again. It has to be one with LNV_IMAGE_ALPHA_STRAIGHT, and the bytes of the
file that it was made from stay until the node has destroyed it.

@thread ui-thread
@ownership On `LNV_OK` the node owns `animation` and destroys it when it is replaced or the node goes. After an error it still
           belongs to the caller, and the node keeps what it had.
@return LNV_OK or the error from `lnv_image_animation_info` / `lnv_animated_image_set_frames`.
@stability experimental
