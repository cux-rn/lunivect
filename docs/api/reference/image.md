# Module `image`

Generated from the headers below; do not edit.

## `lunivect/image.h`

Lunivect Image - decoding PNG and JPEG from memory into RGBA8 (T1-IMG-01, RFC-0004, ADR-0011).
SPDX-License-Identifier: MIT

Input is untrusted: dimensions are checked against limits before any pixel memory is allocated,
every size computation is overflow-checked, and the decoder (Wuffs) is bounds-checked by
construction. Output is 8-bit RGBA, rows top to bottom; 16-bit files are reduced to 8 bits
(high byte), grey and palette images are expanded. Colour management (ICC profiles, gAMA, cHRM)
is not applied: the values are the file's, to be treated as sRGB.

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
```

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

#### `LnvImageDecodeDesc`

```c
typedef struct LnvImageDecodeDesc {
    uint32_t size;                    /* = sizeof(LnvImageDecodeDesc) */
    LnvImageAlpha alpha;              /* alpha convention of the output */
    LnvImageLimits limits;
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

The format the first bytes announce (PNG or JPEG signature), or LNV_IMAGE_FORMAT_UNKNOWN. @thread any-thread @ownership Borrows `data`. @return Detected `LnvImageFormat`.

#### `lnv_image_info`

```c
LNV_API LnvResult lnv_image_info(LnvContext *ctx, const void *data, size_t size, LnvImageInfo *out_info);
```

Read only the header: format, dimensions and whether there is alpha. Cheap; use it to check
sizes before deciding to decode.
@ownership Borrows `ctx` and `data`; writes caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not PNG or JPEG, or a variant the
        decoder does not handle), LNV_ERR_INVALID_DATA (corrupt or truncated header),
        LNV_ERR_OUT_OF_MEMORY.
@thread any-thread

#### `lnv_image_decode`

```c
LNV_API LnvResult lnv_image_decode(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc,
                                   LnvImage *out_image);
```

Decode a whole PNG or JPEG file held in memory. For animated PNG only the first frame is decoded.
@param desc NULL = defaults (straight alpha, default limits).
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
