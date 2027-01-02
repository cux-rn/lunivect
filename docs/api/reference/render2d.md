# Module `render2d`

Generated from the headers below; do not edit.

## `lunivect/render2d.h`

Lunivect Render2D - 2D vector, primitive, gradient, shadow and image renderer.
SPDX-License-Identifier: MIT

Public API: docs/rfc/0007-render2d-api.md (Accepted).
Architecture: docs/rendering/02-renderer2d.md.

Conventions:
 - Coordinates are in DIP, origin top-left, y down. Physical pixels = DIP * content_scale.
 - Colors are sRGB-encoded straight-alpha LnvColor8; Render2D premultiplies internally and
   blends/interpolates in sRGB-encoded space (converting to linear for _SRGB / RGBA16_FLOAT
   targets).
 - Recording functions return void. A command that cannot be drawn (a value that is not finite, a limit that is exceeded, a
   handle that is stale, a feature that is not built in) is left out, and the rest of the canvas is drawn. The error is in the
   log, once and not in every frame; before lnv_render2d_end, lnv_canvas_error returns the first one, and
   lnv_context_last_error its text.
   If a push fails, nothing is drawn until the lnv_canvas_pop that belongs to it.
   Layers, clips and filters need textures. If the GPU has no room for one, only what needs it is missing: the error is in the log,
   and LnvRender2DStats::dropped_commands counts it.
 - Only without memory (LNV_ERR_OUT_OF_MEMORY), without a device (LNV_ERR_DEVICE_LOST) or when pushes and pops do not fit
   (LNV_ERR_PRECONDITION) the whole canvas is not drawn: later calls are ignored, and lnv_render2d_end returns the error.
 - Shapes with width <= 0 or height <= 0 draw nothing and are not errors.

@stability stable (except lnv_canvas_draw_yuv: @stability experimental)

### Objects and frames

#### `LnvRender2D`

```c
typedef struct LnvRender2D LnvRender2D;   /* system object, one per GPU device (or more) */
```

#### `LnvCanvas`

```c
typedef struct LnvCanvas LnvCanvas;       /* recording interface between begin and end */
```

```c
#define LNV_HANDLE_TAG_RENDER2D_IMAGE 0x31u
#define LNV_HANDLE_TAG_RENDER2D_SHADER 0x32u
```

Handle type tags (the low 8 bits of a handle). The Render2D module owns 0x30..0x3F.

#### `LnvRender2DDesc`

```c
typedef struct LnvRender2DDesc {
    uint32_t size;                 /* = sizeof(LnvRender2DDesc) */
    uint32_t atlas_page_size;      /* 0 = 1024; power of two in 256..4096 */
    uint32_t atlas_layers;         /* layers per atlas texture array; 0 = 4 for A8, 2 for RGBA8.
                                    * When Lunivect::Text is enabled, user images may occupy at most
                                    * (total_pages - 1) layers per format so >= 1 layer stays reserved for glyphs. */
    uint32_t atlas_max_arrays;     /* texture arrays per atlas format (A8, RGBA8); 0 = 2; 1..2 */
    uint32_t gradient_cache_size;  /* distinct gradients per frame, without those of two colours at 0 and 1; 0 = 256.
                                    * What does not fit keeps only the first and the last colour of its gradient */
    uint32_t flags;                /* none yet; must be 0 */
} LnvRender2DDesc;
```

#### `lnv_render2d_desc_default`

```c
LNV_INLINE LnvRender2DDesc lnv_render2d_desc_default(void)
;
```

#### `lnv_render2d_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_render2d_create(LnvGpuDevice *device, const LnvRender2DDesc *desc, LnvRender2D **out_render2d);
```

Create a Render2D for `device`. Creates its shaders, samplers and gradient ramp texture; atlas
texture arrays and target-format pipelines are created on first use.
@param desc NULL = defaults.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (the device lacks texture arrays
        with the needed layers), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
@ownership Caller owns it; destroy with lnv_render2d_destroy before the device.
@thread owner thread of the device
@stability stable

#### `lnv_render2d_destroy`

```c
LNV_API void lnv_render2d_destroy(LnvRender2D *render2d);
```

Destroy a Render2D and release its GPU and host resources. Accepts NULL.
Must not be called while a canvas is open (between begin and end).
@ownership Releases the object owned by the caller.
@return None.
@thread owner thread of the device
@stability stable

#### `LnvRender2DTarget`

```c
typedef struct LnvRender2DTarget {
    uint32_t size;                 /* = sizeof(LnvRender2DTarget) */
    LnvGpuTexture texture;         /* RENDER_TARGET; RGBA8/BGRA8 (UNORM or _SRGB) or RGBA16_FLOAT */
    LnvGpuLoadOp load;             /* LOAD keeps the contents, CLEAR uses clear_color */
    LnvColor8 clear_color;         /* sRGB-encoded, straight alpha */
    float content_scale;           /* physical pixels per DIP; 0 = 1 */
    int64_t time_ns;               /* passed to custom shaders; 0 is fine */
    /** LnvAppFrame::encoding (RFC-0055). EXTENDED_SRGB needs RGBA16_FLOAT.
     * @stability experimental */
    LnvGpuEncoding encoding;
    /** How bright 1.0 is in cd/m2, for HDR video: LnvAppFrame::white_nits. 0 = 203 (ITU-R BT.2408).
     * @stability experimental */
    float white_nits;
    /** The brightest light worth drawing, in times white: LnvAppFrame::headroom. 0 = 1. More than 1 only with EXTENDED_SRGB.
     * @stability experimental */
    float headroom;
} LnvRender2DTarget;
```

#### `lnv_render2d_target_default`

```c
LNV_INLINE LnvRender2DTarget lnv_render2d_target_default(void)
;
```

@thread any-thread
@ownership None.
@return A zeroed LnvRender2DTarget with `size` set; the texture is cleared to transparent, a DIP is a pixel.
@stability experimental

#### `lnv_render2d_begin`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_render2d_begin(LnvRender2D *render2d, const LnvRender2DTarget *target, LnvCanvas **out_canvas);
```

Start recording for `target`. Needs an open GPU frame (lnv_gpu_begin_frame). One canvas per
Render2D can be open at a time; several begin/end pairs per GPU frame are fine.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (no open GPU frame, or a canvas
        is already open), LNV_ERR_STALE_HANDLE, LNV_ERR_DEVICE_LOST.
@ownership *out_canvas belongs to the Render2D and is valid until lnv_render2d_end.
@thread owner thread
@stability stable

#### `lnv_render2d_end`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_render2d_end(LnvRender2D *render2d, LnvCanvas *canvas, LnvGpuCommandBuffer *cmd);
```

Finish recording: batch the canvas and record it as one render pass on the target. With `cmd`
NULL, Render2D acquires a command buffer and submits it; otherwise it records into `cmd`
(outside a render pass), and the caller submits. LNV_OK means that the canvas is drawn. Single commands may be missing: see
lnv_canvas_error (before this call) and LnvRender2DStats::dropped_commands (after it).
@return LNV_OK; LNV_ERR_PRECONDITION (not this Render2D's open canvas, or pushes left on the state stack);
        LNV_ERR_OUT_OF_MEMORY; LNV_ERR_DEVICE_LOST. Then nothing is drawn.
@ownership Ends the borrowed lifetime of `canvas`.
@thread owner thread
@stability stable

#### `lnv_canvas_size`

```c
LNV_API LnvVec2 lnv_canvas_size(const LnvCanvas *canvas);
```

Size of the canvas in DIP (target size / content_scale). Returns {0, 0} for NULL.
@return Canvas dimensions in DIP.
@ownership Value return.
@thread owner thread
@stability stable

#### `lnv_canvas_content_scale`

```c
LNV_API float lnv_canvas_content_scale(const LnvCanvas *canvas);
```

Content scale (physical pixels per DIP) of the canvas. Returns 0 for NULL.
@return Content scale (> 0 for valid canvases).
@ownership Value return.
@thread owner thread
@stability stable

#### `lnv_canvas_error`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_canvas_error(const LnvCanvas *canvas);
```

The first error of the canvas, or LNV_OK; if there is one that keeps all of it from being drawn, that one.
@return LNV_OK or an error; see the conventions at the top of this file for what each of them means for the picture.
@ownership Value return.
@thread owner thread
@stability stable

### State stack

```c
#define LNV_CANVAS_MAX_STACK_DEPTH 64u
```

One stack for all state. Every push_* adds one entry; lnv_canvas_pop removes the latest,
whatever its kind. At most LNV_CANVAS_MAX_STACK_DEPTH entries; the stack must be empty at end.
What is pushed beyond that is not drawn, but its pops still fit.

#### `lnv_canvas_push_guard`

```c
LNV_API void lnv_canvas_push_guard(LnvCanvas *canvas, const char *who);
```

Before code of somebody else draws on the canvas: a widget, a plugin, a script. Until lnv_canvas_pop_guard, lnv_canvas_pop cannot
remove what was pushed before: one too many is recorded as LNV_ERR_PRECONDITION, but the canvas is drawn. All errors in between
have `who` in front. Guards can be nested, and take none of the LNV_CANVAS_MAX_STACK_DEPTH places. Lunivect::UI has one around
each widget.
@param who For the log, such as the name of a class; borrowed until the guard is popped. May be NULL.
@return void (errors recorded on canvas).
@ownership Borrows `who` until lnv_canvas_pop_guard.
@thread owner thread
@stability experimental

#### `lnv_canvas_pop_guard`

```c
LNV_API void lnv_canvas_pop_guard(LnvCanvas *canvas);
```

After that code: pops what it has pushed and not popped, which is recorded as LNV_ERR_PRECONDITION, but the canvas is drawn;
then the guard itself. See lnv_canvas_error for whether there was a mistake. Without a guard the canvas is lost, as with a
lnv_canvas_pop too many.
@return void (errors recorded on canvas).
@ownership Ends the borrowing of `who`.
@thread owner thread
@stability experimental

#### `LnvCanvasBlend`

```c
typedef uint32_t LnvCanvasBlend;
```

```c
#define LNV_CANVAS_BLEND_NORMAL 0u     /* source-over (premultiplied) */
#define LNV_CANVAS_BLEND_ADD 1u        /* src + dst */
#define LNV_CANVAS_BLEND_SCREEN 2u     /* src + dst * (1 - src) */
#define LNV_CANVAS_BLEND_MULTIPLY 3u   /* src * dst + dst * (1 - src.a); exact over opaque destinations */
```

#### `LnvCornerRadii`

```c
typedef struct LnvCornerRadii {
    float top_left, top_right, bottom_right, bottom_left;
} LnvCornerRadii;
```

#### `lnv_corner_radii`

```c
LNV_INLINE LnvCornerRadii lnv_corner_radii(float r)
;
```

#### `lnv_canvas_push_transform`

```c
LNV_API void lnv_canvas_push_transform(LnvCanvas *canvas, const LnvMat3 *transform);
```

Post-multiply the current 2D affine transform by `transform` (current = current * transform).
@return void (errors recorded on canvas).
@ownership Borrows `transform` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_push_clip_rect`

```c
LNV_API void lnv_canvas_push_clip_rect(LnvCanvas *canvas, LnvRect rect);
```

Intersect the active clip region with `rect` in the current transform. Axis-aligned rects use
the hardware scissor rect; rotated/skewed rects use the 1-level analytical SDF clip.
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability stable

#### `lnv_canvas_push_clip_rounded_rect`

```c
LNV_API void lnv_canvas_push_clip_rounded_rect(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii);
```

Intersect the active clip region with a rounded rectangle. Uses the 1-level analytical SDF clip
when no analytical clip is active; nested rounded or rotated clips automatically promote to
pooled offscreen clip layers (up to LNV_CANVAS_MAX_LAYER_DEPTH).
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability stable

#### `lnv_canvas_push_opacity`

```c
LNV_API void lnv_canvas_push_opacity(LnvCanvas *canvas, float opacity);
```

Multiply subsequent primitive alpha by `opacity` (in [0, 1]). Overlaps are visible; use
lnv_canvas_push_layer for group opacity.
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability stable

#### `lnv_canvas_push_blend`

```c
LNV_API void lnv_canvas_push_blend(LnvCanvas *canvas, LnvCanvasBlend blend);
```

Change the blend mode for subsequent primitives (switching blend mode starts a new batch).
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability stable

#### `lnv_canvas_push_snapping`

```c
LNV_API void lnv_canvas_push_snapping(LnvCanvas *canvas, bool enabled);
```

Enable or disable pixel snapping (enabled by default).
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability stable

```c
#define LNV_CANVAS_MAX_LAYER_DEPTH 8u
```

Maximum simultaneous nesting depth of offscreen layers and promoted clip-mask layers (RFC-0007 §6).

```c
#define LNV_CANVAS_MAX_LAYER_FILTERS 16u
#define LNV_FILTER_MAX_SIGMA_PX 256.0f     /* larger values are clamped after scaling to pixels */
#define LNV_FILTER_MAX_RADIUS_PX 64.0f     /* spread and morphology radius; clamped the same way */
```

#### `LnvFilterKind`

```c
typedef uint32_t LnvFilterKind;
```

What a LnvFilterOp does and which member of `u` it uses. @stability experimental

```c
#define LNV_FILTER_NONE 0u                 /* passes the image through */
#define LNV_FILTER_GAUSSIAN_BLUR 1u        /* u.blur */
#define LNV_FILTER_DROP_SHADOW 2u          /* u.shadow: shadow or outer glow behind the image */
#define LNV_FILTER_INNER_SHADOW 3u         /* u.shadow: shadow or glow inside the image's own shape */
#define LNV_FILTER_COLOR_MATRIX 4u         /* u.matrix */
#define LNV_FILTER_MORPHOLOGY 5u           /* u.morphology */
#define LNV_FILTER_COLOR_LUT 6u            /* u.lut: tone curves, gradient maps, 3D look-up tables */
#define LNV_FILTER_OUTLINE 7u              /* u.outline: a line of even width along the image's shape */
#define LNV_FILTER_FADE 8u                 /* u.fade: opacity that changes along a line */
#define LNV_FILTER_NOISE 9u                /* u.noise: grain */
#define LNV_FILTER_BLOOM 10u               /* u.bloom: light that the image gives off */
#define LNV_FILTER_CUSTOM 11u              /* u.custom: a shader of the application, or one of lunivect/render2d_effects.h */
```

#### `LnvFilterTileMode`

```c
typedef uint32_t LnvFilterTileMode;
```

What a blur reads outside the image. @stability experimental

```c
#define LNV_FILTER_TILE_DECAL 0u           /* transparent: the edge fades out and the result grows */
#define LNV_FILTER_TILE_CLAMP 1u           /* the edge pixels repeat; the result keeps the image's size */
#define LNV_FILTER_TILE_MIRROR 2u          /* the image is reflected; keeps its size */
#define LNV_FILTER_TILE_REPEAT 3u          /* the image repeats; keeps its size */
```

#### `LnvFilterBlur`

```c
typedef struct LnvFilterBlur {
    float sigma_x, sigma_y;                /* standard deviation in DIP, >= 0 (CSS blur() radius) */
    LnvFilterTileMode tile_mode;
} LnvFilterBlur;
```

Parameters of LNV_FILTER_GAUSSIAN_BLUR. @stability experimental

```c
#define LNV_FILTER_SHADOW_ONLY 0x1u        /* draw the shadow without the image that casts it */
```

#### `LnvFilterShadow`

```c
typedef struct LnvFilterShadow {
    LnvVec2 offset;                        /* DIP, in the current transform */
    float sigma;                           /* DIP, >= 0; half of a CSS or Figma "blur" value */
    float spread;                          /* DIP; grows (or, if negative, shrinks) the shadow's shape */
    LnvColor8 color;
    float intensity;                       /* 0..1000 (more counts as 1000); scales the colour, not its alpha: > 1 glows */
    uint32_t flags;                        /* LNV_FILTER_SHADOW_ONLY (drop shadow only) */
} LnvFilterShadow;
```

Parameters of LNV_FILTER_DROP_SHADOW and LNV_FILTER_INNER_SHADOW. @stability experimental

#### `LnvFilterColorMatrix`

```c
typedef struct LnvFilterColorMatrix {
    float m[20];                           /* 4 rows (r, g, b, a) of 5: r, g, b, a, offset (0..1); as feColorMatrix */
} LnvFilterColorMatrix;
```

Parameters of LNV_FILTER_COLOR_MATRIX. @stability experimental

#### `LnvFilterMorphology`

```c
typedef struct LnvFilterMorphology {
    float radius_x, radius_y;              /* DIP; > 0 dilates, < 0 erodes; both must have the same sign */
} LnvFilterMorphology;
```

Parameters of LNV_FILTER_MORPHOLOGY. The element is a rectangle. @stability experimental

#### `LnvFilterCode`

```c
typedef const void *(*LnvFilterCode)(void);
```

What draws LNV_FILTER_COLOR_LUT, LNV_FILTER_OUTLINE or LNV_FILTER_BLOOM: `code` of their parameters. lnv_filter_color_lut(),
lnv_filter_outline() and lnv_filter_bloom() fill it in, and only a program that uses one of them contains its shaders. Static data that is
written by hand names lnv_filter_color_lut_code, lnv_filter_outline_code or lnv_filter_bloom_code. Without it, or with that of another
filter, the filter is refused with LNV_ERR_INVALID_ARGUMENT. Never call it. @stability experimental

#### `LnvFilterLutMode`

```c
typedef uint32_t LnvFilterLutMode;
```

How LNV_FILTER_COLOR_LUT reads its texture. A cube is N slices side by side; red grows to the right within a
slice, green downwards, blue from slice to slice (the order of .cube files). @stability experimental

```c
#define LNV_FILTER_LUT_CURVES 0u           /* W x 1: r, g, b and a each go through their own channel */
#define LNV_FILTER_LUT_GRADIENT 1u         /* W x 1: the brightness of a pixel picks its colour */
#define LNV_FILTER_LUT_CUBE 2u             /* N*N x N, N <= 65: a table of three dimensions */
```

#### `LnvFilterLut`

```c
typedef struct LnvFilterLut {
    LnvGpuTexture texture;                 /* 2D, SAMPLED, filterable and not _SRGB, else LNV_ERR_INVALID_ARGUMENT;
                                            * borrowed as in lnv_canvas_draw_texture */
    LnvFilterLutMode mode;
    float amount;                          /* 0 = unchanged .. 1 = the table's colour; clamped */
    LnvFilterCode code;                    /* lnv_filter_color_lut_code */
} LnvFilterLut;
```

Parameters of LNV_FILTER_COLOR_LUT. Works on unpremultiplied, sRGB-encoded colours like the colour matrix,
and interpolates linearly between entries. Alpha only changes in LNV_FILTER_LUT_CURVES.
@stability experimental

```c
#define LNV_CUBE_LUT_MAX_FILE_BYTES (16u * 1024u * 1024u) /* 16 MiB */
#define LNV_CUBE_LUT_MAX_1D_SIZE    4096u                 /* larger 1D tables resampled to 4096 */
#define LNV_CUBE_LUT_MIN_3D_SIZE    2u
#define LNV_CUBE_LUT_MAX_3D_SIZE    65u                   /* matches LNV_FILTER_LUT_CUBE limit */
#define LNV_CUBE_LUT_TITLE_MAX      256u                  /* UTF-8 bytes including NUL */
```

#### `LnvCubeLut`

```c
typedef struct LnvCubeLut {
    const LnvAllocator *alloc;     /* filled by lnv_cube_lut_parse; do not modify (used by lnv_cube_lut_free) */
    uint16_t *pixels;              /* RGBA16_FLOAT (4 x IEEE 754 binary16 per texel), width * height * 8 bytes */
    size_t byte_size;              /* = (size_t)width * height * 8u */
    uint32_t width;                /* 1D: 2..4096 (4096 if domain != [0,1]); 3D: N*N */
    uint32_t height;               /* 1D: 1;       3D: N (2..65; 65 if domain != [0,1]) */
    LnvFilterLutMode mode;         /* LNV_FILTER_LUT_CURVES (1D) or LNV_FILTER_LUT_CUBE (3D) */
    LnvGpuFormat format;           /* always LNV_GPU_FORMAT_RGBA16_FLOAT */
    char title[LNV_CUBE_LUT_TITLE_MAX]; /* optional validated UTF-8 TITLE (empty if absent/invalid), NUL-terminated */
} LnvCubeLut;
```

Parsed .cube look-up table ready to upload as RGBA16_FLOAT for LNV_FILTER_COLOR_LUT.
Pure CPU output; free with lnv_cube_lut_free.
@stability experimental

#### `lnv_cube_lut_default`

```c
LNV_INLINE LnvCubeLut lnv_cube_lut_default(void)
;
```

#### `lnv_cube_lut_parse`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_cube_lut_parse(LnvContext *ctx,
                                                    const LnvAllocator *alloc,
                                                    const void *data,
                                                    size_t data_size,
                                                    LnvCubeLut *out_lut);
```

Parse an Adobe/Resolve .cube LUT from memory without touching the GPU (RFC-0029 §3.2.3).
Supports TITLE (invalid UTF-8 dropped to empty), LUT_1D_SIZE, LUT_3D_SIZE, DOMAIN_MIN/MAX,
LUT_1D_INPUT_RANGE, LUT_3D_INPUT_RANGE, comments ('#'), blank lines, LF/CRLF/CR endings, and
leading UTF-8 BOM. Float parsing uses lnv_parse_f64 (ASCII-only, locale-independent); finite
values are clamped to [-65504, 65504] on read before interpolation/half-float conversion.
Output size: when domain is [0,1], keeps raw size (1D > 4096 resampled down to 4096); when
domain is not [0,1], resamples 1D to 4096 entries and 3D to 65^3.
1D tables write an identity alpha ramp so LNV_FILTER_LUT_CURVES preserves alpha.
Errors record the 1-based line number in lnv_context_last_error(ctx).
@param ctx Context receiving error messages (required).
@param alloc Allocator for output pixels and scratch buffers (NULL uses ctx's allocator).
@param data Borrowed input bytes.
@param data_size Length in bytes (1..LNV_CUBE_LUT_MAX_FILE_BYTES).
@param out_lut Output struct; reset to empty on failure.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_UNSUPPORTED (both 1D and 3D present), or LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns `*out_lut`; release with lnv_cube_lut_free. `alloc` must outlive `*out_lut`.
@thread any-thread
@stability experimental

#### `lnv_cube_lut_free`

```c
LNV_API void lnv_cube_lut_free(LnvCubeLut *lut);
```

Free pixels owned by `lut` and reset it to empty. Safe on NULL or zeroed/empty structs.
@ownership Releases `lut->pixels` using `lut->alloc`.
@return None.
@thread any-thread
@stability experimental

```c
#define LNV_FILTER_OUTLINE_ONLY 0x1u       /* draw the line without the image */
```

#### `LnvFilterOutline`

```c
typedef struct LnvFilterOutline {
    float outer, inner;                    /* width outside and inside the edge in DIP, >= 0; the same in all directions,
                                            * also under an uneven scale (its mean counts) */
    LnvColor8 color;
    uint32_t flags;                        /* LNV_FILTER_OUTLINE_ONLY */
    LnvFilterCode code;                    /* lnv_filter_outline_code */
} LnvFilterOutline;
```

Parameters of LNV_FILTER_OUTLINE. Corners are round. Like a shadow, the outer part lies behind the image and
shows through where that is translucent; there it is also thinner. The inner part runs where the image ends, next
to empty pixels: a gradient of alpha, or opaque things on a pale card, have no edges inside. Put an
outline before a blur or a shadow of the same chain, not after it: the edge of something soft is not well defined.
For the same reason the inner part gets thinner in a picture drawn at several times its size.
Costs least in a layer whose `bounds` fit the content; a plain border of a rectangle is cheaper as a stroke.
@stability experimental

#### `LnvFilterFade`

```c
typedef struct LnvFilterFade {
    LnvVec2 from, to;                      /* DIP, in the current transform */
    float from_opacity, to_opacity;        /* 0..1, clamped; also hold before `from` and after `to` */
} LnvFilterFade;
```

Parameters of LNV_FILTER_FADE. If both points are equal, `to_opacity` applies everywhere. @stability experimental

```c
#define LNV_FILTER_NOISE_COLOR 0x1u        /* independent noise in r, g and b instead of grey */
```

#### `LnvFilterNoise`

```c
typedef struct LnvFilterNoise {
    float amount;                          /* 0..1, clamped: components change by at most amount / 2 */
    float size;                            /* grain size in DIP (mean scale); at least one pixel */
    uint32_t seed;
    uint32_t flags;                        /* LNV_FILTER_NOISE_COLOR */
} LnvFilterNoise;
```

Parameters of LNV_FILTER_NOISE. The pattern depends only on the seed and moves with the transform's origin,
so it is the same on every backend and in every frame; change the seed to animate it.
@stability experimental

```c
#define LNV_FILTER_BLOOM_ONLY 0x1u         /* draw the light without the image */
```

#### `LnvFilterBloom`

```c
typedef struct LnvFilterBloom {
    float radius;                          /* DIP, >= 0: about how far the light is seen (mean scale; more than
                                            * LNV_FILTER_MAX_SIGMA_PX pixels count as that). A faint rest reaches
                                            * further, the more so the higher `intensity`. Below two pixels the light
                                            * gets weaker; 0 = none */
    float intensity;                       /* 0..1000 (more counts as 1000); 1 = as much light as the image has */
    float threshold;                       /* 0..1, clamped; 0 = everything gives light */
    float soft_knee;                       /* 0..1, clamped: how gradually the light sets in around the threshold */
    LnvColor8 tint;                        /* multiplies the light; white = the colours of the image */
    uint32_t flags;                        /* LNV_FILTER_BLOOM_ONLY */
    LnvFilterCode code;                    /* lnv_filter_bloom_code */
} LnvFilterBloom;
```

Parameters of LNV_FILTER_BLOOM: what is bright glows. Its light is the image blurred to several widths at once,
added to the image. Only colours change, alpha does not: beside the image the light is added to whatever is behind
the layer and never covers or darkens it. To let one thing glow and not the next, draw it into its own layer.

The part of a colour above `threshold` gives light. What counts is the largest of r, g and b, unpremultiplied and
sRGB-encoded in every target format, so that a pure blue is as bright as white. The light itself adds up as the
target stores it, like a blur: in sRGB-encoded values, or in linear light if the target is linear. An 8-bit target
ends at white; a float target keeps what is brighter.

Put filters that work on unpremultiplied colours (matrix, look-up table, noise) before a bloom, not after it: they
see nothing where alpha is 0 and would remove the light there. @stability experimental

#### `LnvFilterEffect`

```c
typedef struct LnvFilterEffect {
    uint32_t size;                         /* = sizeof(LnvFilterEffect) */
    const LnvGpuShaderDesc *fragment;      /* one per shader format (DXBC, DXIL, SPIR-V, MSL, GLSL); the device's is used */
    uint32_t fragment_count;
    uint32_t passes;                       /* 1..4: how often it runs, each time on what the pass before has returned */
    const char *debug_name;                /* optional */
    const void *internal;                  /* NULL */
} LnvFilterEffect;
```

A shader that works on the finished pixels of a layer (RFC-0052). tools/shaderc makes one from an .hlsl file (`--render2d-filter`, or
"mode": "render2d_filter"); include/lunivect/shaders/render2d_filter.hlsli says what the shader can use.
Static data: it is recognised by its address and has to stay for as long as any LnvRender2D that has drawn with it.
@stability experimental

#### `lnv_filter_effect_default`

```c
LNV_INLINE LnvFilterEffect lnv_filter_effect_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvFilterEffect with `size` set and one pass. @stability experimental

```c
#define LNV_FILTER_CUSTOM_MAX_OUTSET 256.0f
#define LNV_FILTER_CUSTOM_WHOLE 0x1u       /* the shader looks at any place of the layer, not only within `outset` */
#define LNV_FILTER_CUSTOM_CLAMP 0x2u       /* beside the layer its edge pixels repeat, and the result keeps the size of the layer: for a
```

#### `LnvFilterCustom`

```c
typedef struct LnvFilterCustom {
    LnvGpuTexture texture;                 /* optional: 2D, SAMPLED and filterable; lnv_texture() of the shader. From an _SRGB format the
                                            * shader gets linear numbers, so take another one for a map or a mask. Borrowed as in
                                            * lnv_canvas_draw_texture */
    const LnvFilterEffect *effect;
    const void *internal;                  /* set by lnv_filter_custom(): without it the filter is refused */
    float outset;                          /* DIP, 0..256: how far from a pixel the shader looks (all passes together), and by how much
                                            * the result is larger than the image; a `blur` adds three times its sigma to that */
    float blur;                            /* DIP, >= 0: sigma of what lnv_blurred() reads; must be 0 with a `texture` */
    uint32_t flags;                        /* LNV_FILTER_CUSTOM_* */
    float params[16];                      /* lnv_param[0..3] of the shader */
} LnvFilterCustom;
```

Parameters of LNV_FILTER_CUSTOM; make them with lnv_filter_custom() and change what you need. A transition between two filters with the same `effect` interpolates `outset`, `blur` and every number
of `params`; from or to no filter at all, `params` start or end at 0. So let the shader return the image unchanged when they are all 0.
@stability experimental

#### `LnvFilterOp`

```c
typedef struct LnvFilterOp {
    LnvFilterKind kind;
    uint32_t flags;                        /* reserved, must be 0 */
    union {
        LnvFilterBlur blur;
        LnvFilterShadow shadow;
        LnvFilterColorMatrix matrix;
        LnvFilterMorphology morphology;
        LnvFilterLut lut;
        LnvFilterOutline outline;
        LnvFilterFade fade;
        LnvFilterNoise noise;
        LnvFilterBloom bloom;
        LnvFilterCustom custom;
        float reserved[26];
    } u;
} LnvFilterOp;
```

One step of a layer's filter chain. Fixed size: new kinds fit into `reserved`. @stability experimental

#### `LnvCanvasLayer`

```c
typedef struct LnvCanvasLayer {
    uint32_t size;                   /* = sizeof(LnvCanvasLayer) */
    LnvRect bounds;                  /* DIP in the current transform; empty = the current clip bounds */
    float opacity;                   /* group opacity, 0..1 */
    LnvCanvasBlend blend;            /* how the layer is composited on pop */
    /* Tail extension (RFC-0029 §3.1, read via LNV_DESC_HAS; @stability experimental). */
    const LnvFilterOp *filters;      /* applied to the finished layer in order, before opacity and blend; copied */
    uint32_t filter_count;           /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
} LnvCanvasLayer;
```

#### `lnv_canvas_layer_default`

```c
LNV_INLINE LnvCanvasLayer lnv_canvas_layer_default(void)
;
```

Return a layer with opacity 1, normal blending, empty bounds and no filters. @stability experimental

#### `lnv_filter_blur`

```c
LNV_INLINE LnvFilterOp lnv_filter_blur(float sigma)
;
```

Blur with the same standard deviation in both directions and a transparent surrounding. @stability experimental

#### `lnv_filter_custom`

```c
LNV_API LnvFilterOp lnv_filter_custom(const LnvFilterEffect *effect, float outset, const float *params, uint32_t param_count);
```

The filter `effect` with its first `param_count` numbers (at most 16); the others are 0. A program that never calls this, nor anything
of lunivect/render2d_effects.h, does not contain the code for such filters.
@thread any-thread
@ownership Borrows `effect` for as long as the filter is used; copies `params`.
@return The filter; what is wrong with it is said when it is used.
@stability experimental

#### `lnv_filter_color_lut_code`

```c
LNV_API const void *lnv_filter_color_lut_code(void);
```

What LNV_FILTER_COLOR_LUT, LNV_FILTER_OUTLINE and LNV_FILTER_BLOOM are drawn with; see LnvFilterCode.
@thread any-thread
@ownership Returns static data of the library.
@return Never NULL.
@stability experimental

#### `lnv_filter_outline_code`

```c
LNV_API const void *lnv_filter_outline_code(void);
```

As lnv_filter_color_lut_code(). @thread any-thread @ownership Returns static data. @return Never NULL. @stability experimental

#### `lnv_filter_bloom_code`

```c
LNV_API const void *lnv_filter_bloom_code(void);
```

As lnv_filter_color_lut_code(). @thread any-thread @ownership Returns static data. @return Never NULL. @stability experimental

#### `lnv_filter_drop_shadow`

```c
LNV_INLINE LnvFilterOp lnv_filter_drop_shadow(LnvVec2 offset, float sigma, LnvColor8 color)
;
```

Drop shadow without spread; use a zero offset for an outer glow. @stability experimental

#### `lnv_filter_inner_shadow`

```c
LNV_INLINE LnvFilterOp lnv_filter_inner_shadow(LnvVec2 offset, float sigma, LnvColor8 color)
;
```

Inner shadow without spread; use a zero offset for an inner glow. @stability experimental

#### `lnv_filter_color_matrix`

```c
LNV_INLINE LnvFilterOp lnv_filter_color_matrix(const float m[20])
;
```

Colour matrix filter. The matrix works on unpremultiplied, sRGB-encoded components in 0..1
whatever the target format is; results are clamped to 0..1. @stability experimental

#### `lnv_filter_saturate`

```c
LNV_INLINE LnvFilterOp lnv_filter_saturate(float amount)
;
```

Saturation change: 0 = grey, 1 = unchanged, > 1 = more saturated (CSS saturate(), feColorMatrix weights). @stability experimental

#### `lnv_filter_gain_offset`

```c
LNV_INLINE LnvFilterOp lnv_filter_gain_offset(float gain, float offset)
;
```

Per-channel gain and offset: brightness(x) is (x, 0), contrast(x) is (x, 0.5 - 0.5x), invert is (-1, 1). @stability experimental

#### `lnv_filter_duotone`

```c
LNV_INLINE LnvFilterOp lnv_filter_duotone(LnvColor8 dark, LnvColor8 light)
;
```

Two-colour image: black becomes `dark`, white `light` (their alpha is ignored). @stability experimental

#### `lnv_filter_color_lut`

```c
LNV_INLINE LnvFilterOp lnv_filter_color_lut(LnvGpuTexture texture, LnvFilterLutMode mode)
;
```

Look-up table with full strength; see LnvFilterLut for the texture's layout. @stability experimental

#### `lnv_filter_outline`

```c
LNV_INLINE LnvFilterOp lnv_filter_outline(float width, LnvColor8 color)
;
```

Outline outside the shape. @stability experimental

#### `lnv_filter_fade`

```c
LNV_INLINE LnvFilterOp lnv_filter_fade(LnvVec2 from, LnvVec2 to)
;
```

Transparent at `from`, opaque at `to`: one end of a scrolling area. @stability experimental

#### `lnv_filter_noise`

```c
LNV_INLINE LnvFilterOp lnv_filter_noise(float amount)
;
```

Grey grain of one DIP. @stability experimental

#### `lnv_filter_bloom`

```c
LNV_INLINE LnvFilterOp lnv_filter_bloom(float radius, float intensity)
;
```

Light in the image's own colours, given off by all of it; see LnvFilterBloom. @stability experimental

#### `LnvCanvasBackdrop`

```c
typedef struct LnvCanvasBackdrop {
    uint32_t size;                   /* = sizeof(LnvCanvasBackdrop) */
    LnvRect rect;                    /* DIP in the current transform */
    LnvCornerRadii radii;            /* DIP */
    const LnvFilterOp *filters;      /* applied to the backdrop in order; copied */
    uint32_t filter_count;           /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
    float opacity;                   /* 0 = the backdrop as it was .. 1 = only the filtered one */
} LnvCanvasBackdrop;
```

A filtered copy of what is behind a shape: frosted glass (RFC-0029 §4.1). @stability experimental

#### `lnv_canvas_backdrop_default`

```c
LNV_INLINE LnvCanvasBackdrop lnv_canvas_backdrop_default(void)
;
```

Return a backdrop with sharp corners, opacity 1, no filters and an empty rectangle. @stability experimental

#### `LnvGlassShape`

```c
typedef struct LnvGlassShape {
    LnvRect rect;                    /* DIP in the current transform */
    LnvCornerRadii radii;            /* DIP; at least `bevel` of the glass, or the rim gets mitred corners */
} LnvGlassShape;
```

One piece of lnv_canvas_draw_glass. Array element, so without a `size`. @stability experimental

```c
#define LNV_CANVAS_MAX_GLASS_SHAPES 8u
```

#### `LnvCanvasGlass`

```c
typedef struct LnvCanvasGlass {
    uint32_t size;                   /* = sizeof(LnvCanvasGlass) */
    uint32_t shape_count;            /* 1..LNV_CANVAS_MAX_GLASS_SHAPES */
    const LnvGlassShape *shapes;     /* one piece of glass together; copied */
    const LnvFilterOp *filters;      /* applied to the backdrop before it is bent, usually a small blur; copied */
    uint32_t filter_count;           /* 0..LNV_CANVAS_MAX_LAYER_FILTERS */
    float merge;                     /* DIP: shapes closer than this flow into each other; 0 = they only overlap. Not more than
                                      * the radii of the shapes, or the outline gets corners where they meet */
    float bevel;                     /* DIP: width of the curved rim, at most half of a shape's shorter side */
    float depth;                     /* DIP: from the rim down to the backdrop; more bends further */
    float refraction;                /* refractive index, 1..3: 1 = no bending, 1.5 = window glass */
    float dispersion;                /* 0..1: how much red and blue are bent apart; above 0.25 looks cheap */
    LnvVec2 light;                   /* towards the light in the current transform, any length; (0, 0) = none */
    LnvColor8 tint;                  /* laid over the backdrop */
    LnvColor8 highlight;             /* light along the rim */
    LnvColor8 shadow;                /* beside the glass, never under it */
    float shadow_sigma;              /* DIP */
    LnvVec2 shadow_offset;           /* DIP */
    float opacity;                   /* 0 = nothing .. 1 */
} LnvCanvasGlass;
```

Thick glass that bends what is behind it: liquid glass (RFC-0029 §4.3). @stability experimental

#### `lnv_canvas_glass_default`

```c
LNV_INLINE LnvCanvasGlass lnv_canvas_glass_default(void)
;
```

Return clear glass with a rim of 12 DIP lit from the top left and a soft shadow, without shapes and filters.
@stability experimental

```c
#define LNV_CANVAS_MAX_PATH_POINTS 65536u
```

Of one path. Every path with so many can be filled and stroked, also after its curves have been cut into straight pieces and with
any number of separate parts; if that would take more than 2 million triangles, it is drawn with less precision, and only if that
does not help (tens of thousands of sharp corners with round joins on a very wide line) it is left out.

#### `lnv_canvas_push_clip_path`

```c
LNV_API void lnv_canvas_push_clip_path(LnvCanvas *canvas, const LnvPathData *path, LnvFillRule rule);
```

Intersect the active clip region with an arbitrary vector path rasterized into a pooled R8 mask
texture (RFC-0007 §3, §7). Supports nesting with scissor, analytical SDF clips, and other path
clips up to LNV_CANVAS_MAX_LAYER_DEPTH.
@param path Borrowed path data (validated with lnv_path_validate; at most LNV_CANVAS_MAX_PATH_POINTS).
@param rule Winding rule (LNV_FILL_NONZERO or LNV_FILL_EVEN_ODD).
@return void (errors recorded on canvas).
@ownership Borrows `path` and its arrays for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_push_layer`

```c
LNV_API void lnv_canvas_push_layer(LnvCanvas *canvas, const LnvCanvasLayer *layer);
```

Push an offscreen compositing layer (group opacity and blend mode, RFC-0007 §6).
Content drawn until the matching lnv_canvas_pop renders into a size-bucketed pooled offscreen
texture matching the target format and is composited back under the parent's active clip.
Exceeding LNV_CANVAS_MAX_LAYER_DEPTH records LNV_ERR_LIMIT_EXCEEDED.

`filters` run on the finished layer in order (RFC-0029 §3.2). Lengths are scaled by the current
transform. The result may extend past `bounds` (blur, shadow); it is clipped by the parent's clip
only, and content outside that clip still contributes to it. With filters, empty bounds mean
everything that can contribute, unless a blur in the chain repeats the edge (CLAMP, MIRROR, REPEAT):
the edge is then the parent's clip, and nothing outside it contributes. Set `bounds` whenever they are
known: the pooled textures are then no larger than the content and its reach. Edges are those of the
bounds' box in target pixels, also under a rotation. Blurring and shadows work on the values the target
stores, like blending does. A layer in which nothing was drawn stays empty. Unknown kinds or flags, non-finite
or negative parameters record LNV_ERR_INVALID_ARGUMENT, more than LNV_CANVAS_MAX_LAYER_FILTERS
LNV_ERR_LIMIT_EXCEEDED.
@param layer Layer descriptor (borrows for the call; size checked with LNV_DESC_HAS).
@return void (errors recorded on canvas).
@ownership Borrows `layer` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_backdrop`

```c
LNV_API void lnv_canvas_draw_backdrop(LnvCanvas *canvas, const LnvCanvasBackdrop *backdrop);
```

Replace what this canvas shows inside a rounded rectangle by a filtered copy of itself: frosted glass with a
blur, a tinted, brightened or grey area with other filters (RFC-0029 §4). Draw the glass' own colour, border and
content over it afterwards. For another shape, draw it under lnv_canvas_push_clip_path.

The backdrop is everything drawn on the canvas so far, including earlier backdrops, up to the nearest
enclosing layer with an opacity below 1, a blend mode or filters: of such a layer it sees only the layer's own
content. A blur takes in what is really around the rectangle, and repeats the last pixels where the canvas
ends; with a tile mode other than DECAL it repeats the edge of the rectangle instead and ignores what is
outside. lnv_canvas_push_opacity applies, lnv_canvas_push_blend does not. Filters that make the backdrop
translucent (shadow, outline, fade, a colour matrix that changes alpha) let the original show through. A colour
table is taken to keep alpha: use a matrix, not a table, to make the backdrop translucent.

It replaces the original only in the layer it is drawn in. A plain layer is seen through, but what lies below
that layer stays: where the canvas itself is translucent (a transparent window), its sharp original then shows
through the glass. The same can happen for glass under two clips that each need a mask (paths, rounded or
turned rectangles); if one of them was pushed under a blend mode other than NORMAL, the glass sees nothing. Draw glass
on a translucent canvas outside of layers and under at most one such clip.

What was on the target before this canvas (LNV_GPU_LOAD_LOAD) is not part of the backdrop. To have glass over
video or a 3D scene, draw that into the canvas as a texture.

Costs a second drawing of the items recorded so far that lie under the rectangle and the reach of the filters,
the filter passes, and a texture of the rectangle's size until the end of the frame, for each call: use it for
a few large surfaces, not for every row of a list.
@param backdrop Descriptor (size checked with LNV_DESC_HAS).
@return void (errors recorded on canvas; LNV_ERR_UNSUPPORTED if built with LNV_RENDER2D_FILTERS=OFF).
@ownership Borrows `backdrop` and its filters for the call.
@thread owner thread
@stability experimental

#### `lnv_canvas_draw_glass`

```c
LNV_API void lnv_canvas_draw_glass(LnvCanvas *canvas, const LnvCanvasGlass *glass);
```

Draw thick glass over what this canvas shows: the backdrop is filtered, bent inwards along the curved rim,
tinted and lit (RFC-0029 §4.3). Draw the content of the glass over it afterwards.

What it sees, what clips and opacity do and what it costs are as for lnv_canvas_draw_backdrop. The shapes of
one call are one piece of glass: they never show each other, and with `merge` they flow together when they
come close, as drops do. Separate calls see the glass drawn earlier. Put shapes that touch or merge into one
call, and shapes far apart into calls of their own: a call costs as much as the rectangle around all its shapes.
Shapes without a width or height are left out. The shadow does not get lighter for tiny shapes: when glass
grows from nothing, raise `opacity` along with its size.
Meant for a few floating controls and bars. Where the user asks for less transparency, fill the shapes with an
opaque colour instead.
@param glass Descriptor (size checked with LNV_DESC_HAS).
@return void (errors recorded on canvas; LNV_ERR_UNSUPPORTED if built with LNV_RENDER2D_FILTERS=OFF).
@ownership Borrows `glass`, its shapes and its filters for the call.
@thread owner thread
@stability experimental

#### `lnv_canvas_pop`

```c
LNV_API void lnv_canvas_pop(LnvCanvas *canvas);
```

Pop the most recent entry from the state stack. Popping an empty stack records
LNV_ERR_PRECONDITION.
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability stable

### Primitives, paint, stroke and shadow

#### `LnvPaintKind`

```c
typedef uint32_t LnvPaintKind;
```

```c
#define LNV_PAINT_SOLID 0u
#define LNV_PAINT_LINEAR_GRADIENT 1u
#define LNV_PAINT_RADIAL_GRADIENT 2u
#define LNV_PAINT_CONIC_GRADIENT 3u
```

```c
#define LNV_PAINT_WIDE 0x100u
```

Added to one of the kinds: the colours are LnvColor and may lie outside of sRGB (RFC-0055). lnv_paint_wide and lnv_paint_wide_stops
set it.

#### `LnvGradientSpread`

```c
typedef uint32_t LnvGradientSpread;
```

```c
#define LNV_GRADIENT_PAD 0u
#define LNV_GRADIENT_REPEAT 1u
#define LNV_GRADIENT_REFLECT 2u
```

```c
#define LNV_CANVAS_MAX_GRADIENT_STOPS 16u
```

#### `LnvGradientStop`

```c
typedef struct LnvGradientStop {
    float offset;
    LnvColor8 color;
} LnvGradientStop;
```

#### `LnvPaint`

```c
typedef struct LnvPaint {
    LnvPaintKind kind;
    LnvColor8 color;                 /* SOLID */
    LnvVec2 p0;                      /* LINEAR: start; RADIAL, CONIC: center (DIP, current transform) */
    LnvVec2 p1;                      /* LINEAR: end */
    float radius;                    /* RADIAL */
    float angle;                     /* CONIC: angle of offset 0, radians, clockwise from +x (y down) */
    const LnvGradientStop *stops;    /* gradients: 2..LNV_CANVAS_MAX_GRADIENT_STOPS, ascending in [0,1]; copied */
    uint32_t stop_count;
    LnvGradientSpread spread;
} LnvPaint;
```

#### `lnv_paint_solid`

```c
LNV_INLINE LnvPaint lnv_paint_solid(LnvColor8 color)
;
```

#### `lnv_paint_wide`

```c
LNV_API LnvPaint lnv_paint_wide(LnvColor color);
```

One colour that may be more saturated than sRGB has them or brighter than white (RFC-0055): lnv_color_p3, lnv_oklch_to_linear and
lnv_color_light make them. Shown as it is on targets with LNV_GPU_ENCODING_EXTENDED_SRGB, which are the windows that have
LnvWindowDesc::color on a screen that can show more than sRGB; on others lnv_color_fit_srgb8 of it is drawn. Works wherever a paint
does, the letters of LnvTextDrawDesc too.
@thread any-thread
@ownership Pure value.
@return The paint; components that are not finite count as 0.
@stability experimental

#### `LnvWideStop`

```c
typedef struct LnvWideStop {
    LnvGradientStop stop;
    LnvColor color;                  /* linear, straight alpha */
} LnvWideStop;
```

A stop with a wide colour. `stop.color` is what targets draw that are not LNV_GPU_ENCODING_EXTENDED_SRGB. @stability experimental

#### `lnv_wide_stop`

```c
LNV_API LnvWideStop lnv_wide_stop(float offset, LnvColor color);
```

A stop for lnv_paint_wide_stops; `stop.color` becomes lnv_color_fit_srgb8 of `color`.
@thread any-thread
@ownership Pure value.
@return The stop.
@stability experimental

#### `lnv_paint_wide_stops`

```c
LNV_INLINE LnvPaint lnv_paint_wide_stops(LnvPaint gradient, const LnvWideStop *stops, uint32_t stop_count)
;
```

`gradient` (LINEAR, RADIAL, CONIC, and DIAMOND of an LnvCanvasPaint) with wide colours: `stops` take the place of its own. The colours
between two stops are mixed as in every gradient, in premultiplied sRGB-encoded values.
@param stops 2..LNV_CANVAS_MAX_GRADIENT_STOPS, ascending; copied when the paint is drawn, so they have to live until then.
@thread any-thread
@ownership Pure value; it points to `stops`.
@return The paint.
@stability experimental

#### `LnvStroke`

```c
typedef struct LnvStroke {
    float width;                     /* DIP, > 0 */
    LnvStrokeAlign align;
    LnvStrokeCap cap;
    LnvStrokeJoin join;
    float miter_limit;               /* 0 = 4 */
} LnvStroke;
```

#### `LnvBoxShadow`

```c
typedef struct LnvBoxShadow {
    LnvVec2 offset;                  /* DIP */
    float blur;                      /* CSS blur radius in DIP (Gaussian sigma = blur / 2); 0 = hard edge */
    float spread;                    /* DIP; grows the shape, negative shrinks it */
    LnvColor8 color;
} LnvBoxShadow;
```

```c
#define LNV_CANVAS_MAX_POLYLINE_POINTS 1024u
```

#### `lnv_canvas_fill_rect`

```c
LNV_API void lnv_canvas_fill_rect(LnvCanvas *canvas, LnvRect rect, const LnvPaint *paint);
```

Fill an axis-aligned rectangle (in the current transform) with `paint`.
@return void (errors recorded on canvas).
@ownership Borrows `paint` (and any gradient stops) for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_fill_rounded_rect`

```c
LNV_API void lnv_canvas_fill_rounded_rect(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii,
                                          const LnvPaint *paint);
```

Fill a rounded rectangle with four independent corner radii (CSS overflow scaling applied).
@return void (errors recorded on canvas).
@ownership Borrows `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_fill_ellipse`

```c
LNV_API void lnv_canvas_fill_ellipse(LnvCanvas *canvas, LnvRect bounds, const LnvPaint *paint);
```

Fill an ellipse inscribed in `bounds`.
@return void (errors recorded on canvas).
@ownership Borrows `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_stroke_rect`

```c
LNV_API void lnv_canvas_stroke_rect(LnvCanvas *canvas, LnvRect rect, const LnvStroke *stroke, const LnvPaint *paint);
```

Stroke a rectangle with `stroke` (supports CENTER, INSIDE, OUTSIDE alignment).
@return void (errors recorded on canvas).
@ownership Borrows `stroke` and `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_stroke_rounded_rect`

```c
LNV_API void lnv_canvas_stroke_rounded_rect(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii,
                                            const LnvStroke *stroke, const LnvPaint *paint);
```

Stroke a rounded rectangle with four independent corner radii.
@return void (errors recorded on canvas).
@ownership Borrows `stroke` and `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_stroke_ellipse`

```c
LNV_API void lnv_canvas_stroke_ellipse(LnvCanvas *canvas, LnvRect bounds, const LnvStroke *stroke,
                                       const LnvPaint *paint);
```

Stroke an ellipse inscribed in `bounds`.
@return void (errors recorded on canvas).
@ownership Borrows `stroke` and `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_stroke_arc`

```c
LNV_API void lnv_canvas_stroke_arc(LnvCanvas *canvas, LnvVec2 center, float radius, float start_angle,
                                   float sweep_angle, const LnvStroke *stroke, const LnvPaint *paint);
```

Stroke a circular arc. Angles are in radians, clockwise from +x (y down); |sweep_angle| >= 2*pi
draws a full circle.
@return void (errors recorded on canvas).
@ownership Borrows `stroke` and `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_stroke_line`

```c
LNV_API void lnv_canvas_stroke_line(LnvCanvas *canvas, LnvVec2 from, LnvVec2 to, const LnvStroke *stroke,
                                    const LnvPaint *paint);
```

Stroke a single line segment from `from` to `to`.
@return void (errors recorded on canvas).
@ownership Borrows `stroke` and `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_stroke_polyline`

```c
LNV_API void lnv_canvas_stroke_polyline(LnvCanvas *canvas, const LnvVec2 *points, uint32_t count,
                                        const LnvStroke *stroke, const LnvPaint *paint);
```

Stroke a polyline of up to LNV_CANVAS_MAX_POLYLINE_POINTS vertices.
@return void (errors recorded on canvas).
@ownership Borrows `points`, `stroke` and `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_box_shadow`

```c
LNV_API void lnv_canvas_draw_box_shadow(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii,
                                        const LnvBoxShadow *shadow);
```

Draw an outer CSS-style box shadow around `rect` (with `radii`); not drawn inside `rect`.
@return void (errors recorded on canvas).
@ownership Borrows `shadow` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_inset_shadow`

```c
LNV_API void lnv_canvas_draw_inset_shadow(LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii,
                                          const LnvBoxShadow *shadow);
```

Draw a shadow that falls inside `rect` (with `radii`) from its edge, as CSS `box-shadow: inset` does; nothing is
drawn outside. `spread` narrows the opening, a negative one widens it.
@return void (errors recorded on canvas).
@ownership Borrows `shadow` for the call.
@thread owner thread
@stability experimental

#### `lnv_canvas_fill_path`

```c
LNV_API void lnv_canvas_fill_path(LnvCanvas *canvas, const LnvPathData *path, LnvFillRule rule, const LnvPaint *paint);
```

Fill a 2D vector path with `paint` using scale-adaptive Bezier flattening (0.25 physical px),
hole bridging, ear-clipping triangulation and a 1-physical-pixel AA fringe (RFC-0007 §7).
@param path Borrowed path data (at most LNV_CANVAS_MAX_PATH_POINTS points).
@param rule Winding rule (LNV_FILL_NONZERO or LNV_FILL_EVEN_ODD).
@return void (errors recorded on canvas).
@ownership Borrows `path` and `paint` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_stroke_path`

```c
LNV_API void lnv_canvas_stroke_path(LnvCanvas *canvas, const LnvPathData *path, const LnvStroke *stroke,
                                    const LnvPaint *paint);
```

Stroke a 2D vector path with `stroke` (caps, joins, miter_limit) and `paint` (RFC-0007 §7).
@param path Borrowed path data (at most LNV_CANVAS_MAX_PATH_POINTS points).
@return void (errors recorded on canvas).
@ownership Borrows `path`, `stroke` and `paint` for the call.
@thread owner thread
@stability stable

### Custom fragment shaders (T2-R2D-02, RFC-0007 §7)

```c
#define LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE 256u
```

#### `LnvRender2DShader`

```c
typedef struct LnvRender2DShader { uint64_t id; } LnvRender2DShader; /* generational handle; 0 = none */
```

#### `LnvRender2DShaderDesc`

```c
typedef struct LnvRender2DShaderDesc {
    uint32_t size;                         /* = sizeof(LnvRender2DShaderDesc) */
    const LnvGpuShaderDesc *fragment;      /* one per shader format (DXBC, SPIR-V, MSL); the device's is used */
    uint32_t fragment_count;
    uint32_t uniform_size;                 /* bytes, <= LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE (256) */
    const char *debug_name;                /* optional, copied */
} LnvRender2DShaderDesc;
```

#### `lnv_render2d_shader_desc_default`

```c
LNV_INLINE LnvRender2DShaderDesc lnv_render2d_shader_desc_default(void)
;
```

#### `lnv_render2d_shader_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_render2d_shader_create(LnvRender2D *render2d, const LnvRender2DShaderDesc *desc,
                                                            LnvRender2DShader *out_shader);
```

Create a custom fragment shader compiled with tools/shaderc's Render2D custom mode
(include/lunivect/shaders/render2d_custom.hlsli). Picks the entry in `desc->fragment` matching
the GPU device's shader format. Reflected `FrameParams` (group 0, binding 0) and `ClipTable`
(group 0, binding 1) uniform buffer sizes must match the current template (32 B and 16,320 B,
RFC-0022); shaders compiled against an older template are rejected with
LNV_ERR_INVALID_ARGUMENT and must be recompiled.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (no entry for device format),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
@ownership Caller owns the handle; destroy with lnv_render2d_shader_destroy before Render2D.
@thread owner thread
@stability stable

#### `lnv_render2d_shader_destroy`

```c
LNV_API void lnv_render2d_shader_destroy(LnvRender2D *render2d, LnvRender2DShader shader);
```

Destroy a custom fragment shader handle and release its pipelines and GPU shader.
Accepts null or stale handles. Must not be called while a canvas referencing it is open.
@ownership Releases the shader handle owned by the caller.
@return None.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_custom`

```c
LNV_API void lnv_canvas_draw_custom(LnvCanvas *canvas, LnvRect rect, LnvRender2DShader shader,
                                    const void *uniforms, LnvGpuTexture texture0, LnvGpuTexture texture1);
```

Fill `rect` (DIP, current transform; no pixel snapping) using custom fragment shader `shader`.
Copies `uniform_size` bytes from `uniforms` (may be NULL iff shader->uniform_size == 0).
`texture0` and `texture1` may be zero handles (bound to a 1x1 transparent dummy texture).
Respects scissor, analytical SDF clip, R8 path clip masks, layers, opacity, blend mode and
target color encoding automatically.
@return void (errors recorded on canvas).
@ownership Borrows `uniforms` for the call and `texture0`/`texture1` for the frame.
@thread owner thread
@stability stable

### Images, nine-patch and textures

#### `LnvRender2DImage`

```c
typedef struct LnvRender2DImage { uint64_t id; } LnvRender2DImage;   /* generational handle; 0 = none */
```

#### `LnvRender2DImageFormat`

```c
typedef uint32_t LnvRender2DImageFormat;
```

```c
#define LNV_RENDER2D_IMAGE_RGBA8 0u    /* sRGB-encoded, straight alpha (what Lunivect::Image decodes to) */
#define LNV_RENDER2D_IMAGE_A8 1u       /* coverage mask, drawn in the tint color (icons, masks) */
```

```c
#define LNV_RENDER2D_IMAGE_RGBA16F 2u
```

Four half floats in extended sRGB, straight alpha (what lnv_image_decode_wide gives for pictures with more colours than sRGB). Always
 a texture of its own. On a target that has only sRGB, what lies outside is clipped. @stability experimental

```c
#define LNV_RENDER2D_IMAGE_DEDICATED 0x1u   /* own texture instead of an atlas page */
```

#### `LnvRender2DImageDesc`

```c
typedef struct LnvRender2DImageDesc {
    uint32_t size;                   /* = sizeof(LnvRender2DImageDesc) */
    uint32_t width, height;          /* 1..LNV_GPU_TEXTURE_SIZE_LIMIT */
    LnvRender2DImageFormat format;
    const void *pixels;              /* optional (NULL = transparent); copied before returning */
    uint32_t row_pitch;              /* bytes; 0 = width * bytes per pixel */
    uint32_t flags;                  /* LNV_RENDER2D_IMAGE_* */
    const char *debug_name;          /* optional, copied */
} LnvRender2DImageDesc;
```

#### `lnv_render2d_image_desc_default`

```c
LNV_INLINE LnvRender2DImageDesc lnv_render2d_image_desc_default(void)
;
```

#### `lnv_render2d_image_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_render2d_image_create(LnvRender2D *render2d, const LnvRender2DImageDesc *desc,
                                                           LnvRender2DImage *out_image);
```

Create an image. It goes into an atlas page when both sides are at most atlas_page_size / 2 and
LNV_RENDER2D_IMAGE_DEDICATED is not set; otherwise it gets its own texture. Pixels are copied and
uploaded at the next lnv_render2d_begin, so this may be called outside GPU frames.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (atlas full: all arrays and
        layers in use), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_DEVICE_LOST.
@ownership Destroy with lnv_render2d_image_destroy (frees atlas space once the GPU is done).
@thread owner thread
@stability stable

#### `lnv_render2d_image_create_hdr`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_render2d_image_create_hdr(LnvRender2D *render2d, const LnvRender2DImageDesc *desc, float max_light,
                                                               LnvRender2DImage *out_image);
```

lnv_render2d_image_create for an RGBA16F picture that is brighter than white in places. lnv_canvas_draw_image maps it to the headroom
of the target, as video is mapped; nine-patches, patterns, meshes and particles only clip it.
@param max_light Its brightest pixel, in times white, linear, at least 1: LnvWideImage::max_light, or lnv_image_provider_max_light.
@return As lnv_render2d_image_create; LNV_ERR_INVALID_ARGUMENT also for other formats and if `max_light` is less than 1.
@ownership Destroy with lnv_render2d_image_destroy.
@thread owner thread
@stability experimental

#### `lnv_render2d_image_update`

```c
LNV_API LnvResult lnv_render2d_image_update(LnvRender2D *render2d, LnvRender2DImage image, uint32_t x, uint32_t y,
                                            uint32_t width, uint32_t height, const void *pixels, uint32_t row_pitch);
```

Replace a pixel region of `image`. Pixels are copied and uploaded at the next lnv_render2d_begin.
@param row_pitch Bytes between rows; 0 = width * bytes per pixel.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_DEVICE_LOST.
@ownership Borrows `pixels` for the call.
@thread owner thread
@stability stable

#### `lnv_render2d_image_destroy`

```c
LNV_API void lnv_render2d_image_destroy(LnvRender2D *render2d, LnvRender2DImage image);
```

Destroy `image`, immediately invalidating the handle and releasing its atlas region or texture
once the GPU finishes using it. Accepts null or stale handles.
@ownership Releases the image handle owned by the caller.
@return None.
@thread owner thread
@stability stable

#### `lnv_render2d_image_size`

```c
LNV_API LnvResult lnv_render2d_image_size(const LnvRender2D *render2d, LnvRender2DImage image,
                                          uint32_t *out_width, uint32_t *out_height);
```

Query the pixel dimensions given at image creation (RFC-0007 2026-12-09 revision).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (if destroyed), or LNV_ERR_WRONG_THREAD.
@ownership Writes to caller-provided `out_width` and `out_height` (zeroed on error).
@thread owner thread
@stability stable

#### `LnvCanvasSampling`

```c
typedef uint32_t LnvCanvasSampling;
```

```c
#define LNV_CANVAS_SAMPLING_LINEAR 0u
#define LNV_CANVAS_SAMPLING_NEAREST 1u
```

#### `lnv_canvas_draw_image`

```c
LNV_API void lnv_canvas_draw_image(LnvCanvas *canvas, LnvRender2DImage image, const LnvRect *src, LnvRect dst,
                                   LnvColor8 tint, LnvCanvasSampling sampling);
```

Draw an image into `dst` (DIP). `src` is in image pixels (NULL = whole image). `tint` multiplies
RGBA8 images (white = unchanged) and provides the color of A8 images.
@return void (errors recorded on canvas).
@ownership Borrows `src` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_nine_patch`

```c
LNV_API void lnv_canvas_draw_nine_patch(LnvCanvas *canvas, LnvRender2DImage image, LnvInsets src_insets, LnvRect dst,
                                        LnvInsets dst_insets, LnvColor8 tint);
```

Draw a nine-patch image: corners keep their size (`src_insets` in pixels -> `dst_insets` in DIP),
edges stretch along one axis, and the center stretches along both.
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_texture`

```c
LNV_API void lnv_canvas_draw_texture(LnvCanvas *canvas, LnvGpuTexture texture, const LnvRect *src, LnvRect dst,
                                     LnvColor8 tint, LnvCanvasSampling sampling);
```

Draw any 2D SAMPLED texture of the device (such as render-to-texture output). Contents are taken
as encoded like the target (sRGB-encoded for UNORM targets).
@return void (errors recorded on canvas).
@ownership Borrows `src` and `texture` for the frame.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_yuv`

```c
LNV_API void lnv_canvas_draw_yuv(LnvCanvas *canvas, const LnvGpuYuvFrame *frame, LnvRect dst,
                                 LnvColor8 tint, LnvCanvasSampling sampling);
```

Draw a YUV (or single-plane RGBA) video frame into `dst` (DIP) using Render2D's built-in
color-conversion shader (BT.601 / BT.709 / BT.2020 NCL, limited/full range, SDR sRGB->linear
on _SRGB / RGBA16_FLOAT targets; RFC-0019 §2.5). Respects transform, scissor, rounded-rect
SDF clip, R8 path clip masks, layers, opacity, and blend mode automatically.
PQ and HLG are mapped to what the target can show, LnvRender2DTarget::headroom times its white, with the curve of
ITU-R BT.2390; colours of BT.2020 and P3 that the target does not have lose chroma (RFC-0055 section 9). RGBA8 frames are
drawn as they are, whatever `color_space` says.
@return void (errors recorded on canvas sticky error state).
@ownership Borrows `frame` for the call and `frame->planes[0..plane_count-1]` for the GPU frame.
@thread owner thread
@stability experimental

### Shapes with every paint: dashes, trimming, patterns (RFC-0029 §5.2, §5.3)

#### `LnvCanvasShapeKind`

```c
typedef uint32_t LnvCanvasShapeKind;
```

```c
#define LNV_CANVAS_SHAPE_RECT 0u
#define LNV_CANVAS_SHAPE_ROUNDED_RECT 1u
#define LNV_CANVAS_SHAPE_ELLIPSE 2u
#define LNV_CANVAS_SHAPE_ARC 3u            /* stroke only */
#define LNV_CANVAS_SHAPE_LINE 4u           /* stroke only */
#define LNV_CANVAS_SHAPE_POLYLINE 5u       /* stroke only */
#define LNV_CANVAS_SHAPE_PATH 6u
```

#### `LnvCanvasShape`

```c
typedef struct LnvCanvasShape {
    uint32_t size;                   /* = sizeof(LnvCanvasShape) */
    LnvCanvasShapeKind kind;
    LnvRect rect;                    /* RECT, ROUNDED_RECT; ELLIPSE: its bounds */
    LnvCornerRadii radii;            /* ROUNDED_RECT */
    LnvVec2 p0, p1;                  /* LINE: from, to; ARC: p0 = center */
    float radius;                    /* ARC */
    float start_angle, sweep_angle;  /* ARC, as in lnv_canvas_stroke_arc */
    const LnvVec2 *points;           /* POLYLINE; borrowed for the call */
    uint32_t point_count;            /* 0..LNV_CANVAS_MAX_POLYLINE_POINTS */
    bool closed;                     /* POLYLINE: joined from the last point to the first */
    const LnvPathData *path;         /* PATH; borrowed for the call */
    LnvFillRule fill_rule;           /* PATH, when it is filled */
} LnvCanvasShape;
```

What to draw, in DIP in the current transform. Only the fields that belong to `kind` are read.
@stability experimental

#### `lnv_canvas_shape_rect`

```c
LNV_INLINE LnvCanvasShape lnv_canvas_shape_rect(LnvRect rect)
;
```

A rectangle. @return Value. @ownership Value return. @thread any-thread @stability experimental

#### `lnv_canvas_shape_rounded_rect`

```c
LNV_INLINE LnvCanvasShape lnv_canvas_shape_rounded_rect(LnvRect rect, LnvCornerRadii radii)
;
```

A rectangle with round corners. @return Value. @ownership Value return. @thread any-thread @stability experimental

#### `lnv_canvas_shape_ellipse`

```c
LNV_INLINE LnvCanvasShape lnv_canvas_shape_ellipse(LnvRect bounds)
;
```

The ellipse in `bounds`. @return Value. @ownership Value return. @thread any-thread @stability experimental

#### `lnv_canvas_shape_arc`

```c
LNV_INLINE LnvCanvasShape lnv_canvas_shape_arc(LnvVec2 center, float radius, float start_angle, float sweep_angle)
;
```

An arc of a circle, as in lnv_canvas_stroke_arc. @return Value. @ownership Value return. @thread any-thread @stability experimental

#### `lnv_canvas_shape_line`

```c
LNV_INLINE LnvCanvasShape lnv_canvas_shape_line(LnvVec2 from, LnvVec2 to)
;
```

A straight line. @return Value. @ownership Value return. @thread any-thread @stability experimental

#### `lnv_canvas_shape_polyline`

```c
LNV_INLINE LnvCanvasShape lnv_canvas_shape_polyline(const LnvVec2 *points, uint32_t count, bool closed)
;
```

Straight lines from point to point. @return Value. @ownership Borrows `points` until it is drawn. @thread any-thread
@stability experimental

#### `lnv_canvas_shape_path`

```c
LNV_INLINE LnvCanvasShape lnv_canvas_shape_path(const LnvPathData *path)
;
```

A path; filled with LNV_FILL_NONZERO. @return Value. @ownership Borrows `path` until it is drawn. @thread any-thread
@stability experimental

```c
#define LNV_PAINT_DIAMOND_GRADIENT 4u      /* |x| + |y| = radius around p0; `angle` turns it */
#define LNV_PAINT_PATTERN 5u               /* an image that repeats */
```

More values of LnvPaintKind, for LnvCanvasPaint only.

```c
#define LNV_CANVAS_PAINT_NO_DITHER 0x1u    /* gradients: leave the steps between two colours as they are */
```

#### `LnvCanvasPaint`

```c
typedef struct LnvCanvasPaint {
    uint32_t size;                   /* = sizeof(LnvCanvasPaint) */
    uint32_t flags;                  /* LNV_CANVAS_PAINT_* */
    LnvPaint paint;                  /* PATTERN: `color` multiplies the image, white = as it is */
    LnvMat3 transform;               /* affine: from the space of the paint to that of the shape. If it cannot be inverted,
                                      * nothing is drawn */
    LnvRender2DImage image;          /* PATTERN */
    LnvRect tile;                    /* PATTERN: where one copy lies, in the space of the paint; w or h 0 = one DIP for each
                                      * pixel of the image. No mipmaps: at less than half its size an image gets jagged */
    LnvFilterTileMode tile_x, tile_y; /* PATTERN; DECAL = nothing beside the one copy */
    LnvCanvasSampling sampling;      /* PATTERN */
} LnvCanvasPaint;
```

LnvPaint with more kinds and a transform. Gradients are dithered on targets with 8 bits, so that they have no visible steps; the
functions that take an LnvPaint never do that.
@stability experimental

#### `lnv_canvas_paint_from`

```c
LNV_INLINE LnvCanvasPaint lnv_canvas_paint_from(LnvPaint paint)
;
```

The same colours as `paint`, without a transform. @return Value. @ownership Borrows the stops until it is drawn.
@thread any-thread @stability experimental

#### `lnv_canvas_paint_solid`

```c
LNV_INLINE LnvCanvasPaint lnv_canvas_paint_solid(LnvColor8 color)
;
```

One colour. @return Value. @ownership Value return. @thread any-thread @stability experimental

#### `lnv_canvas_paint_pattern`

```c
LNV_INLINE LnvCanvasPaint lnv_canvas_paint_pattern(LnvRender2DImage image)
;
```

An image that repeats in both directions from (0, 0), one DIP for each of its pixels. @return Value.
@ownership Does not keep the image alive. @thread any-thread @stability experimental

#### `lnv_canvas_paint_diamond`

```c
LNV_INLINE LnvCanvasPaint lnv_canvas_paint_diamond(LnvVec2 center, float radius, const LnvGradientStop *stops,
                                                   uint32_t stop_count)
;
```

A gradient with square lines of equal colour that stand on a corner. @return Value.
@ownership Borrows the stops until it is drawn. @thread any-thread @stability experimental

```c
#define LNV_CANVAS_MAX_DASHES 64u          /* = LNV_PATH_OPS_MAX_DASHES */
#define LNV_CANVAS_MAX_STROKE_SEGMENTS 65536u /* straight pieces of one path that lnv_canvas_stroke_shape draws */
```

```c
#define LNV_CANVAS_STROKE_FIT_DASHES 0x1u  /* closed shapes: scale the dashes a little, so that they come out even */
```

#### `LnvCanvasStroke`

```c
typedef struct LnvCanvasStroke {
    uint32_t size;                   /* = sizeof(LnvCanvasStroke) */
    uint32_t flags;                  /* LNV_CANVAS_STROKE_* */
    LnvStroke stroke;                /* width (0 = nothing), align, cap, join, miter_limit. INSIDE and OUTSIDE only for RECT,
                                      * ROUNDED_RECT and ELLIPSE, LNV_ERR_UNSUPPORTED for the others: for them fill what
                                      * lnv_path_stroke_to_outline (path_ops.h) makes. The corners of a RECT stay sharp.
                                      * INSIDE never comes out of the shape: of an ellipse that is flatter than the line is wide
                                      * the edge is drawn twice as wide and clipped. Dashes are measured along the edge then, and
                                      * ROUND and SQUARE caps reach out by the width instead of half of it */
    const float *dashes;             /* DIP, >= 0, more than 1e7 counts as that: on, off, on, ...; an odd count is used twice;
                                      * all 0 = solid. Borrowed for the call */
    uint32_t dash_count;             /* 0..LNV_CANVAS_MAX_DASHES; 0 = solid */
    float dash_offset;               /* DIP: where in the pattern the shape begins; grows = the dashes move back */
    float trim_start, trim_end;      /* 0..1, clamped: the part of the length that is drawn; start >= end = nothing; 0 and 1 =
                                      * the same pixels as without trimming */
    float trim_offset;               /* moves that part along the shape; 1 = once around */
} LnvCanvasStroke;
```

LnvStroke with dashes, and of which only a part is drawn. For marching ants change `dash_offset` in each frame, for a line that
draws itself `trim_end`: neither makes new geometry.

Dashes begin at the upper left corner of a rectangle (behind the round corner), at the right end of an ellipse, both clockwise,
at the start of an arc, and at the beginning of each contour of a path. Trimming counts the length of the whole path, contour
after contour, and does not move the dashes. Every end gets the cap. Where a closed contour is drawn before and behind its
beginning, that is one dash with a join and not two ends as in lnv_path_stroke_to_outline.

On curves of a path dashes are not exact. Where the radius of the curve is at least twice the width of the line, the pixels at the
ends of BUTT and ROUND dashes are off by up to about a third of their coverage; SQUARE caps follow the curve. A polyline that
turns by less than 20 degrees is taken for a curve there. Where a line crosses itself, and in turns with a radius below half its
width (below all of it for INSIDE), a translucent paint is drawn twice. Beside corners sharper than about 30 degrees, and where
the pieces are shorter than twice the width, a dashed or trimmed polyline can miss a few pixels, and so can a dashed or trimmed
line INSIDE of an ellipse that it nearly covers (KI-2220).
@stability experimental

#### `lnv_canvas_stroke_default`

```c
LNV_INLINE LnvCanvasStroke lnv_canvas_stroke_default(float width)
;
```

Centered, with butt ends and miter joins, solid, all of its length. @return Value. @ownership Value return.
@thread any-thread @stability experimental

#### `lnv_canvas_stroke_shape`

```c
LNV_API void lnv_canvas_stroke_shape(LnvCanvas *canvas, const LnvCanvasShape *shape, const LnvCanvasStroke *stroke,
                                     const LnvCanvasPaint *paint);
```

Stroke a shape: dashed, trimmed, and with every LnvCanvasPaint. A solid stroke in one colour, or with a gradient that is not
dithered or transformed, draws the same pixels as the lnv_canvas_stroke_* functions, except for polylines, paths and ellipses
that are no circles: there, single pixels at the edges differ, lnv_canvas_stroke_polyline with ROUND joins always has round ends,
and lnv_canvas_stroke_ellipse leaves holes in flat ellipses (KI-2221).
The number of dashes costs nothing, and lines with the same stroke and paint are drawn together.
@return void (errors recorded on canvas).
@ownership Borrows its arguments for the call.
@thread owner thread
@stability experimental

#### `lnv_canvas_fill_shape`

```c
LNV_API void lnv_canvas_fill_shape(LnvCanvas *canvas, const LnvCanvasShape *shape, const LnvCanvasPaint *paint);
```

Fill a RECT, ROUNDED_RECT, ELLIPSE or PATH with every LnvCanvasPaint. One colour, or a gradient that is not dithered or
transformed, gives the same pixels as the lnv_canvas_fill_* functions.
@return void (errors recorded on canvas).
@ownership Borrows its arguments for the call.
@thread owner thread
@stability experimental

```c
#define LNV_CANVAS_BLEND_OVERLAY 4u
#define LNV_CANVAS_BLEND_DARKEN 5u
#define LNV_CANVAS_BLEND_LIGHTEN 6u
#define LNV_CANVAS_BLEND_COLOR_DODGE 7u
#define LNV_CANVAS_BLEND_COLOR_BURN 8u
#define LNV_CANVAS_BLEND_HARD_LIGHT 9u
#define LNV_CANVAS_BLEND_SOFT_LIGHT 10u
#define LNV_CANVAS_BLEND_DIFFERENCE 11u
#define LNV_CANVAS_BLEND_EXCLUSION 12u
#define LNV_CANVAS_BLEND_HUE 13u
#define LNV_CANVAS_BLEND_SATURATION 14u
#define LNV_CANVAS_BLEND_COLOR 15u
#define LNV_CANVAS_BLEND_LUMINOSITY 16u
#define LNV_CANVAS_BLEND_SUBTRACT 17u      /* max(Cb - Cs, 0) */
#define LNV_CANVAS_BLEND_DIVIDE 18u        /* min(Cb / Cs, 1); 0 / 0 = 0 */
#define LNV_CANVAS_BLEND_LINEAR_BURN 19u   /* max(Cb + Cs - 1, 0) */
#define LNV_CANVAS_BLEND_LINEAR_LIGHT 20u  /* Cb + 2 Cs - 1, clamped */
#define LNV_CANVAS_BLEND_VIVID_LIGHT 21u   /* Cs <= 0.5: burn with 2 Cs, else dodge with 2 Cs - 1 */
#define LNV_CANVAS_BLEND_PIN_LIGHT 22u     /* Cs <= 0.5: min(Cb, 2 Cs), else max(Cb, 2 Cs - 1) */
#define LNV_CANVAS_BLEND_HARD_MIX 23u      /* Cb + Cs >= 1 ? 1 : 0 */
#define LNV_CANVAS_BLEND_DARKER_COLOR 24u  /* the whole colour with the smaller luminosity; equal: Cb */
#define LNV_CANVAS_BLEND_LIGHTER_COLOR 25u
```

More values of LnvCanvasBlend, for lnv_canvas_push_blend_layer only. Cb, Cs: the colours of what is behind and of the layer,
unpremultiplied, 0..1. The first thirteen are those of CSS and of the W3C (Compositing and Blending Level 1).

```c
#define LNV_CANVAS_BLEND_SRC 26u
#define LNV_CANVAS_BLEND_DST 27u           /* the layer is not seen */
#define LNV_CANVAS_BLEND_DST_OVER 28u
#define LNV_CANVAS_BLEND_SRC_IN 29u
#define LNV_CANVAS_BLEND_DST_IN 30u        /* the layer is a mask for what is behind it */
#define LNV_CANVAS_BLEND_SRC_OUT 31u
#define LNV_CANVAS_BLEND_DST_OUT 32u       /* the layer is an eraser */
#define LNV_CANVAS_BLEND_SRC_ATOP 33u
#define LNV_CANVAS_BLEND_DST_ATOP 34u
#define LNV_CANVAS_BLEND_XOR 35u
#define LNV_CANVAS_BLEND_SRC_OVER LNV_CANVAS_BLEND_NORMAL
#define LNV_CANVAS_BLEND_PLUS LNV_CANVAS_BLEND_ADD
```

Porter-Duff: with NORMAL (SRC_OVER) and ADD (PLUS) the twelve operators.

#### `lnv_canvas_push_blend_layer`

```c
LNV_API void lnv_canvas_push_blend_layer(LnvCanvas *canvas, const LnvCanvasLayer *layer);
```

lnv_canvas_push_layer with every LnvCanvasBlend in `layer->blend`. What is behind the layer is drawn a second time, where the
layer is, for all modes but NORMAL, ADD, SCREEN, SRC, DST, DST_IN and DST_OUT. The colours are mixed as the target stores them.

The modes up to LIGHTER_COLOR see through plain groups (opacity 1, NORMAL, no filters) to what is behind those. The operators
from SRC on change only the layer that this one lies in, and there also where this layer is transparent: SRC, SRC_IN, SRC_OUT,
DST_IN and DST_ATOP clear everything within `bounds` and the clip that it does not cover. To cut something out, put it and its
mask into a layer of their own.

What was on a target that is opened with LNV_GPU_LOAD_LOAD counts as transparent. Built without layer filters
(LNV_RENDER2D_FILTERS=OFF): LNV_ERR_UNSUPPORTED for all modes from OVERLAY on, and MULTIPLY is that of lnv_canvas_push_layer.
@return void (errors recorded on canvas).
@ownership Copies `layer` and its filters.
@thread owner thread
@stability experimental

#### `LnvCanvasBorder`

```c
typedef struct LnvCanvasBorder {
    uint32_t size;                   /* = sizeof(LnvCanvasBorder) */
    LnvRect rect;                    /* the outer edge */
    LnvCornerRadii radii;            /* of the outer edge; the inner ones are smaller by the widths */
    LnvInsets widths;                /* DIP, >= 0. On whole pixels, but at least one, if snapping is on */
    LnvColor8 left, top, right, bottom;
} LnvCanvasBorder;
```

A border with a width and a colour for each side, as in CSS. @stability experimental

#### `lnv_canvas_border_default`

```c
LNV_INLINE LnvCanvasBorder lnv_canvas_border_default(LnvRect rect, LnvInsets widths, LnvColor8 color)
;
```

All sides in one colour, square corners. @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_canvas_draw_border`

```c
LNV_API void lnv_canvas_draw_border(LnvCanvas *canvas, const LnvCanvasBorder *border);
```

Draw a border inside of `border->rect`. Two sides meet along the line from the outer to the inner corner, without a seam if
they have the same colour. Two opposite widths that are more than the rectangle are made smaller in proportion.
@return void (errors recorded on canvas).
@ownership Borrows `border` for the call.
@thread owner thread
@stability experimental

#### `lnv_canvas_push_edge_fade`

```c
LNV_API void lnv_canvas_push_edge_fade(LnvCanvas *canvas, LnvRect rect, LnvInsets widths);
```

Begin a layer whose edges fade out, for content that goes on beyond them. Nothing is drawn outside `rect`. `widths` says how far
from each edge the content reaches its full opacity, in DIP; 0 = that edge does not fade. The fade is linear; in the corners both
directions are multiplied. Two opposite widths that are more than the rectangle are made smaller in proportion. Ends with
lnv_canvas_pop.

If all widths are 0 this is only a clip and not a layer, which costs nothing. That can be seen if the content has translucent
parts that cover each other under lnv_canvas_push_opacity, or a blend mode that clears what is behind (DST_IN, SRC and so on):
put lnv_canvas_push_layer around it, so that nothing jumps when the fade ends.
@return void (errors recorded on canvas).
@ownership Value arguments.
@thread owner thread
@stability experimental

```c
#define LNV_CANVAS_MAX_WARP_POINTS 33u     /* in a row or column of LnvCanvasWarp */
```

```c
#define LNV_CANVAS_WARP_HIDE_BACK 0x1u     /* what is seen from behind is left out; a transform of the canvas that mirrors does not count */
```

#### `LnvCanvasWarp`

```c
typedef struct LnvCanvasWarp {
    uint32_t size;                         /* = sizeof(LnvCanvasWarp) */
    const LnvMat4 *matrix;                 /* optional: takes (x, y, 0, 1) of the layer, after `points`, to (x, y, z, w); it is drawn at
                                            * x / w, y / w. What has w <= 0 is behind the eye and not drawn. Copied */
    const LnvVec2 *points;                 /* optional: columns * rows, row by row: where the points of an even grid over the bounds go.
                                            * Between them the layer is bent bilinearly. Copied */
    uint32_t columns, rows;                /* of `points`, 2..LNV_CANVAS_MAX_WARP_POINTS */
    uint32_t flags;                        /* LNV_CANVAS_WARP_* */
} LnvCanvasWarp;
```

How lnv_canvas_push_warp_layer bends a layer. @stability experimental

#### `lnv_canvas_warp_default`

```c
LNV_INLINE LnvCanvasWarp lnv_canvas_warp_default(void)
;
```

No matrix and no points: the layer stays flat. @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_canvas_push_warp_layer`

```c
LNV_API void lnv_canvas_push_warp_layer(LnvCanvas *canvas, const LnvCanvasLayer *layer, const LnvCanvasWarp *warp);
```

Like lnv_canvas_push_layer, but the finished layer is tilted or bent before it is put on the canvas: a card in perspective, a picture
whose corners are pulled apart, a flag. Its filters belong to the layer and are bent with it; opacity and blend mode come after that.
`layer->bounds` must not be empty, and nothing is drawn outside of them. A backdrop in the layer sees only this layer. The layer is
drawn as large as it is seen where it is largest, up to twice the size of the canvas; its edges are smooth. Ends with lnv_canvas_pop.
@return void (errors recorded on canvas: LNV_ERR_INVALID_ARGUMENT for empty bounds, a grid of the wrong size or numbers that are not
        finite; the layer is not drawn then, and its lnv_canvas_pop is still needed).
@ownership Borrows its arguments for the call.
@thread owner thread
@stability experimental

#### `lnv_mat4_tilt`

```c
LNV_API LnvMat4 lnv_mat4_tilt(LnvVec2 center, float x, float y, float distance);
```

The matrix of a card that is turned around `center` and seen from `distance` DIP in front of it. `y`: radians around the vertical line,
> 0 moves the right side away; after that `x`: around the horizontal line, > 0 moves the upper side away. `distance` 0: no perspective.
@return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_mat4_from_corners`

```c
LNV_API bool lnv_mat4_from_corners(LnvRect rect, const LnvVec2 corners[4], LnvMat4 *out);
```

The matrix that takes the corners of `rect` to `corners`: top left, top right, bottom right, bottom left.
@param out Written also if it fails: then it changes nothing.
@return False if the corners are no convex shape, `rect` is empty, or a number is not finite.
@ownership Borrows `corners` for the call.
@thread any-thread
@stability experimental

```c
#define LNV_CANVAS_MAX_MESH_SIZE 8u        /* points in a row or column of LnvCanvasMeshGradient */
```

```c
#define LNV_CANVAS_MAX_CURVES 65536u
```

Curves in one call of lnv_canvas_stroke_curves. @stability experimental

#### `LnvCanvasCurve`

```c
typedef struct LnvCanvasCurve {
    LnvVec2 p[4];                    /* DIP: start, two control points, end */
    LnvColor8 from, to;              /* sRGB, straight alpha: at p[0] and at p[3]; in between by the parameter of the curve */
    float width;                     /* DIP; 0 or less: not drawn */
} LnvCanvasCurve;
```

A cubic Bezier curve for lnv_canvas_stroke_curves. @stability experimental

#### `lnv_canvas_stroke_curves`

```c
LNV_API void lnv_canvas_stroke_curves(LnvCanvas *canvas, const LnvCanvasCurve *curves, uint32_t count);
```

Stroke many cubic Bezier curves: the wires of a node graph, a timeline, a chart. For thousands of them this costs a fraction of
lnv_canvas_stroke_path. They are drawn in the order of the array, their ends are cut straight, and those outside of the clip
cost next to nothing. The number of colours is not limited.
A translucent curve is drawn twice where it crosses itself, and at the inner side of a bend with a radius of less than half
its width. Where a curve turns back by exactly 180 degrees (a cusp), the line ends flat there.
A curve with a number that is not finite, or more than 1e9 pixels away, is left out, and the canvas records
LNV_ERR_INVALID_ARGUMENT; the others are drawn.
@param curves Borrowed for the call; `count` at most LNV_CANVAS_MAX_CURVES (else LNV_ERR_LIMIT_EXCEEDED, and nothing is drawn).
@return void (errors recorded on canvas).
@ownership Borrows `curves` for the call.
@thread owner thread
@stability experimental

#### `LnvCanvasMeshGradient`

```c
typedef struct LnvCanvasMeshGradient {
    uint32_t size;                   /* = sizeof(LnvCanvasMeshGradient) */
    uint32_t flags;                  /* LNV_CANVAS_PAINT_NO_DITHER */
    LnvRect rect;                    /* where the points lie if `points` is NULL: evenly, with the corners at its corners */
    uint32_t columns, rows;          /* 2..LNV_CANVAS_MAX_MESH_SIZE points */
    const LnvVec2 *points;           /* columns * rows, DIP, row by row; or NULL. Copied */
    const LnvColor8 *colors;         /* columns * rows. Copied */
} LnvCanvasMeshGradient;
```

A grid of coloured points for lnv_canvas_draw_mesh_gradient. @stability experimental

#### `lnv_canvas_mesh_gradient_default`

```c
LNV_INLINE LnvCanvasMeshGradient lnv_canvas_mesh_gradient_default(LnvRect rect, uint32_t columns, uint32_t rows,
                                                                  const LnvColor8 *colors)
;
```

An even grid over `rect`. @return Value. @ownership Borrows `colors` until it is drawn. @thread any-thread
@stability experimental

#### `lnv_canvas_draw_mesh_gradient`

```c
LNV_API void lnv_canvas_draw_mesh_gradient(LnvCanvas *canvas, const LnvCanvasMeshGradient *mesh);
```

Draw a smooth surface through coloured points: a background whose colours flow into each other, and that moves if the points
do. The colour at a point is exactly that of the point, and between two points there is no other colour than between theirs.
Where the mesh is folded, the later cell lies above. For another outline push a clip.
@return void (errors recorded on canvas).
@ownership Borrows its arguments for the call.
@thread owner thread
@stability experimental

### From a wide target to the screen (RFC-0055)

#### `LnvRender2DOutputDesc`

```c
typedef struct LnvRender2DOutputDesc {
    uint32_t size;                   /* = sizeof(LnvRender2DOutputDesc) */
    LnvGpuTexture source;            /* RGBA16_FLOAT, SAMPLED; drawn with LNV_GPU_ENCODING_EXTENDED_SRGB */
    LnvGpuTexture target;            /* RENDER_TARGET, as large as `source`; all of it is replaced */
    LnvGpuColorSpace color_space;    /* of `target`. SRGB and DISPLAY_P3: RGBA8_UNORM or BGRA8_UNORM; SCRGB_LINEAR: RGBA16_FLOAT */
    float white;                     /* SCRGB_LINEAR: what 1.0 becomes, LnvWindowDisplayColor::white; 0 = 1 */
    float headroom;                  /* SCRGB_LINEAR: more light than this is cut off, in times white; 0 = 1 */
} LnvRender2DOutputDesc;
```

What lnv_render2d_output converts, and into what. @stability experimental

#### `lnv_render2d_output_desc_default`

```c
LNV_INLINE LnvRender2DOutputDesc lnv_render2d_output_desc_default(void)
;
```

An LnvRender2DOutputDesc for SRGB, without textures.
@thread any-thread
@ownership Pure value.
@return The descriptor with its size set.
@stability experimental

#### `lnv_render2d_output`

```c
LNV_API LnvResult lnv_render2d_output(LnvRender2D *render2d, LnvGpuCommandBuffer *cmd, const LnvRender2DOutputDesc *desc);
```

Convert what was drawn with LNV_GPU_ENCODING_EXTENDED_SRGB to the values that a screen wants: the last step of a frame with wide
colours. Windows of App do it by themselves; this is for programs that have a swapchain of their own. Colours that the target does not
have are cut off component by component, as when they are drawn into an ordinary target. Needs an open GPU frame.
@param cmd Records into it, outside of a render pass, and the caller submits. NULL: into one of its own, and submits it.
@return LNV_OK; LNV_ERR_INVALID_ARGUMENT (NULL, a format or size that does not fit, an unknown colour space);
        LNV_ERR_STALE_HANDLE; LNV_ERR_UNSUPPORTED (no shaders for this device); LNV_ERR_OUT_OF_MEMORY; LNV_ERR_DEVICE_LOST.
@ownership Borrows the textures until the GPU is done with the frame.
@thread owner thread
@stability experimental

### Statistics

#### `LnvRender2DStats`

```c
typedef struct LnvRender2DStats {    /* the last lnv_render2d_end */
    uint32_t size;                   /* = sizeof(LnvRender2DStats) */
    uint32_t batches;
    uint32_t instances;
    uint32_t texture_binds;          /* bind group changes */
    uint32_t layers;                 /* incl. mask layers */
    uint32_t path_triangles;
    uint32_t gradients;              /* in the table; those of two colours do not need it */
    uint64_t upload_bytes;           /* atlas + ramps + instances */
    uint32_t atlas_layers_used[2];   /* [0] A8, [1] RGBA8 */
    uint32_t glyph_cache_hits;       /* glyph draws found in the atlas (T2-R2D-03) */
    uint32_t glyph_cache_misses;     /* glyphs rasterized and uploaded in this frame */
    uint32_t glyph_paths;            /* glyph draws above 96 physical px, filled as paths */
    uint32_t filter_passes;          /* steps of layer filters and backdrops (not counted in layers) */
    uint32_t dropped_commands;       /* commands that could not be drawn; the rest of the canvas is there */
    uint32_t approximated_gradients; /* commands with only the first and the last colour of their gradient: gradient_cache_size was used up */
    uint32_t layer_textures;         /* temporary textures behind layers and filter_passes; several of these share one where they can */
    uint64_t layer_bytes;            /* their memory */
    int64_t end_ns;                  /* how long lnv_render2d_end took, on the CPU */
    uint32_t render_passes;          /* what the GPU was given: the target, layers and filter_passes, where those that do not need each
                                        other are drawn side by side in one. Each draws into another texture than the one before */
} LnvRender2DStats;
```

Statistics from the last completed lnv_render2d_end (RFC-0021 §4.2 class ② output struct).
Initialize `size = sizeof(LnvRender2DStats)` (or use `lnv_render2d_stats_init()`) before calling
`lnv_render2d_stats`.

```c
#define LNV_RENDER2D_STATS_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvRender2DStats, glyph_paths))
```

Frozen 1.0 minimum byte size of LnvRender2DStats (RFC-0021 §3.3). Never update when appending 1.1+ fields.

#### `lnv_render2d_stats_init`

```c
LNV_INLINE LnvRender2DStats lnv_render2d_stats_init(void)
;
```

Return a zero-initialized LnvRender2DStats with `size = sizeof(LnvRender2DStats)`.

#### `lnv_render2d_stats`

```c
LNV_API void lnv_render2d_stats(const LnvRender2D *render2d, LnvRender2DStats *out_stats);
```

Copy statistics from the last completed lnv_render2d_end into `out_stats`. Zeroed if none yet.
Caller initializes `out_stats->size = sizeof(LnvRender2DStats)` (or `lnv_render2d_stats_init()`).
Writes at most `min(out_stats->size, sizeof(LnvRender2DStats))` bytes and writes back the number
of bytes populated. If `out_stats->size < sizeof(uint32_t)`, asserts in Debug and returns safely.
@return None.
@ownership Writes to caller-provided `out_stats`.
@thread owner thread
@stability stable

## `lunivect/render2d_effects.h`

Lunivect Render2D - ready-made filters: blurs with a direction, looks of old screens, distortions, corrections of pictures (RFC-0052).
SPDX-License-Identifier: MIT

Every function fills in one LnvFilterOp for the `filters` of a layer or a backdrop, or for the `filter` and `backdropFilter` of a control:

    LnvFilterOp f = lnv_effect_vignette(0.6f, 0.4f, 0.6f, lnv_color8(0, 0, 0, 255));
    LnvValue v = lnv_value_filters(&f, 1u);
    lnv_ui_set_property(ui, node, LNV_PROP_FILTER, &v);

Each is a shader of its own, and a program contains those whose function it calls.

Lengths are DIP and angles radians, clockwise from the x axis. Places are in the coordinates of the layer; for a control (0, 0) is the
top left of its box. A number that is out of range counts as the nearest one that is allowed, and NaN as 0. The first number, `amount`
or the like, can go down to 0, where the picture is unchanged: animate that one. A transition between two filters of the same
function interpolates all their numbers.

Beside the layer there is nothing, so blurs and distortions of something that fills its box, such as a photo, let what is behind show at the
edges. To repeat the edge pixels instead:

    f.u.custom.flags |= LNV_FILTER_CUSTOM_CLAMP;

@stability experimental

#### `lnv_effect_directional_blur`

```c
LNV_API LnvFilterOp lnv_effect_directional_blur(float angle, float length);
```

Blur along a line, as something looks that moves fast in that direction.
@param length From one end of the trace to the other, 0..512.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_zoom_blur`

```c
LNV_API LnvFilterOp lnv_effect_zoom_blur(LnvVec2 center, float amount);
```

Rays from `center` outwards, as if the picture came closer. They end at most 128 DIP beside the layer.
@param amount 0..0.95: how far on the way to `center` the other end of the ray is.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_spin_blur`

```c
LNV_API LnvFilterOp lnv_effect_spin_blur(LnvVec2 center, float angle);
```

Blur along arcs around `center`, as if the picture turned. They end at most 256 DIP beside the layer.
@param angle From one end of the arc to the other, 0..2 pi.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_progressive_blur`

```c
LNV_API LnvFilterOp lnv_effect_progressive_blur(LnvVec2 from, LnvVec2 to, float from_sigma, float to_sigma);
```

A blur that grows along a line: sigma `from_sigma` at `from` and before it, `to_sigma` at `to` and behind it. In a `backdropFilter`
the glass under a title bar that ends without an edge.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_displace`

```c
LNV_API LnvFilterOp lnv_effect_displace(LnvGpuTexture map, float x, float y);
```

Every pixel shows what is somewhere else, and `map` says where: its red moves along x and its green along y. 128 of 255 is no movement,
255 is `x` or `y` further, 0 as much back. The map is stretched over the layer.
@param map 2D, SAMPLED, filterable and not _SRGB; borrowed as in lnv_canvas_draw_texture. {0}: nothing is moved.
@param x -256..256.
@param y -256..256.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership Borrows the texture `map` as lnv_canvas_draw_texture does.
@thread any-thread
@stability experimental

#### `lnv_effect_wave`

```c
LNV_API LnvFilterOp lnv_effect_wave(float angle, float amplitude, float wavelength, float phase);
```

Waves that run in the direction `angle` and move the picture to and fro across it.
@param amplitude 0..256.
@param wavelength From one crest to the next, >= 1.
@param phase Grows with time to let the wave run; 2 pi is one wavelength.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_ripple`

```c
LNV_API LnvFilterOp lnv_effect_ripple(LnvVec2 center, float amplitude, float wavelength, float phase, float radius);
```

Rings on water around `center`, weaker further out and gone at `radius`.
@param amplitude 0..256.
@param wavelength >= 1.
@param phase Grows with time to let the rings run outwards.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_swirl`

```c
LNV_API LnvFilterOp lnv_effect_swirl(LnvVec2 center, float radius, float angle);
```

Turns a circle by `angle` in its middle and less and less towards `radius`. What is turned out of the box of the layer or control is cut
off: a circle that goes beyond it needs larger bounds.
@param angle -8 pi..8 pi.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_magnify`

```c
LNV_API LnvFilterOp lnv_effect_magnify(LnvVec2 place, LnvVec2 center, float radius, float zoom);
```

A magnifying glass: a circle that shows what is around another place, or around its own middle, larger. Towards its rim the picture
gets back to its own size, as in a thick lens. For the `backdropFilter` of a round popup next to a finger that selects text or picks a colour.
It enlarges the pixels that are there, so it is clear up to about 2; for more the content has to be drawn again (`MirrorView`).
@param place What is shown in the middle.
@param center Middle of the circle.
@param radius Of the circle.
@param zoom 1..16; 1 shows `place` as it is.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_vignette`

```c
LNV_API LnvFilterOp lnv_effect_vignette(float amount, float radius, float softness, LnvColor8 color);
```

The corners take on `color`.
@param amount 0..1.
@param radius Where it begins, as a share of the way from the middle to a corner, 0..2.
@param softness How much further out it is complete, in the same shares, 0..2.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_chromatic_aberration`

```c
LNV_API LnvFilterOp lnv_effect_chromatic_aberration(float amount);
```

Red and blue edges towards the corners, as a cheap lens makes them.
@param amount How far red and blue are moved in the corners, 0..64.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_pixelate`

```c
LNV_API LnvFilterOp lnv_effect_pixelate(float cell);
```

Squares of one colour each.
@param cell Size of a square, 0..256.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_dots`

```c
LNV_API LnvFilterOp lnv_effect_dots(float cell, float gap);
```

A panel of round lamps. Dark places between them are transparent: put something black behind.
@param cell From one lamp to the next, 0..256.
@param gap Between two lamps, 0..cell.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_scanlines`

```c
LNV_API LnvFilterOp lnv_effect_scanlines(float spacing, float strength);
```

Dark horizontal lines.
@param spacing From one line to the next, >= 1. Where that is less than two pixels, everything gets evenly darker instead.
@param strength 0..1.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_glitch`

```c
LNV_API LnvFilterOp lnv_effect_glitch(float amount, uint32_t seed);
```

Strips slip sideways and the colours come apart.
@param amount 0..1.
@param seed Another one is another moment: change it a few times per second while the glitch lasts.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_sharpen`

```c
LNV_API LnvFilterOp lnv_effect_sharpen(float amount, float sigma);
```

Makes edges stand out: adds `amount` times the difference to a blur of `sigma`.
@param amount 0..10; -1..0 makes the picture softer.
@param sigma 0..64; about 1 for a photo.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_hsl`

```c
LNV_API LnvFilterOp lnv_effect_hsl(float hue, float saturation, float lightness);
```

Hue, saturation and lightness.
@param hue Angle by which all hues are turned.
@param saturation -1 (grey)..1 (twice as much).
@param lightness -1 (black)..1 (white).
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_convolve`

```c
LNV_API LnvFilterOp lnv_effect_convolve(const float *kernel, float divisor, float bias);
```

Any filter of 3 x 3 pixels: each becomes the sum of its neighbours times `kernel`, divided by `divisor`, plus `bias`. Works on colours without
their alpha, which stays. Not interpolated in a useful way by transitions.
@param kernel Nine numbers, row by row from the top left; borrowed for the call. NULL: the picture stays as it is.
@param divisor 0 = the sum of the kernel, or 1 if that is 0.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership Borrows `kernel` for the call.
@thread any-thread
@stability experimental

#### `lnv_effect_chroma_key`

```c
LNV_API LnvFilterOp lnv_effect_chroma_key(LnvColor8 key, float similarity, float softness, float spill);
```

Makes a colour transparent, such as the green behind an actor.
@param similarity How far from `key` a hue is still taken away completely, 0..1; about 0.2.
@param softness How much further the picture is complete, 0..1; about 0.1.
@param spill How much further it loses some of its colour, so that no green light is left on the edges, 0..1; about 0.1.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_legible`

```c
LNV_API LnvFilterOp lnv_effect_legible(LnvColor8 text, LnvColor8 ground, float ratio);
```

Moves each colour towards `ground`, just as far as text of the colour `text` needs to be read on it; what is dark or light enough
stays as it is. After a blur in the `backdropFilter` of glass that carries text, whatever is behind it.
@param text Colour of the text; its alpha is ignored, as that of `ground`.
@param ground Where the contrast is enough, black for light text and white for dark; with one that is not, all becomes `ground`.
@param ratio Contrast after WCAG, 1..21: 4.5 for text, 3 for icons and large letters. Below 2 the effect fades out, and 1 is none.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_bevel`

```c
LNV_API LnvFilterOp lnv_effect_bevel(float size, float angle, float highlight, float shadow);
```

Raised edges with light and shadow, along the shape of the picture's alpha.
@param size Width of the edge, 0..64; 0 = none.
@param angle Where the light comes from: -3 pi / 4 is the top left.
@param highlight 0..1.
@param shadow 0..1.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

#### `lnv_effect_luminance_to_alpha`

```c
LNV_API LnvFilterOp lnv_effect_luminance_to_alpha(void);
```

What is bright becomes opaque and what is dark transparent. On a layer that is blended with LNV_CANVAS_BLEND_DST_IN: a mask that
hides by brightness.
@return The effect, for a list of filters. Numbers outside of the range are clamped.
@ownership None.
@thread any-thread
@stability experimental

## `lunivect/render2d_particles.h`

Lunivect Render2D - 2D particle pool for UI effects (T6-FX-08, RFC-0051 §2).
SPDX-License-Identifier: MIT

Unlinked when unused. One LnvParticles holds one pool of one style; create two for two kinds.

@stability experimental

#### `LnvParticles`

```c
typedef struct LnvParticles LnvParticles;
```

Opaque particle pool. @stability experimental

```c
#define LNV_PARTICLES_MAX 16384u
#define LNV_PARTICLE_MAX_COLORS 8u
#define LNV_PARTICLE_MAX_FORCES 8u
```

#### `LnvParticleLook`

```c
typedef uint32_t LnvParticleLook;
```

Shape drawn for each particle in a pool. @stability experimental

```c
#define LNV_PARTICLE_DISC   0u
#define LNV_PARTICLE_SOFT   1u   /* a disc without an edge: glow, dust */
#define LNV_PARTICLE_RECT   2u
#define LNV_PARTICLE_STREAK 3u   /* a line along the way it has come in the last `streak` seconds */
#define LNV_PARTICLE_IMAGE  4u
```

#### `LnvParticleStyle`

```c
typedef struct LnvParticleStyle {
    uint32_t size;                 /* = sizeof(LnvParticleStyle) */
    /* Birth */
    float rate;                    /* per second; 0: only lnv_particles_burst */
    LnvRect area;                  /* where; a point if it has no size, a line if it has only one side */
    bool ellipse;                  /* the ellipse in `area` instead */
    bool edge;                     /* only on its edge */
    float life_min, life_max;      /* seconds, > 0 */
    float speed_min, speed_max;    /* DIP per second */
    float angle, spread;           /* radians. 0: to the right, PI / 2: down. `spread`: the whole fan, 2 PI: everywhere */
    /* Way */
    LnvVec2 gravity;               /* DIP per second^2; also wind */
    float drag;                    /* what is lost of the speed in one second, 0..1. Not while `home_time` pulls: that has its own */
    float turbulence;              /* DIP per second^2; 0: none */
    float turbulence_size;         /* DIP, how large the swirls are, > 0 */
    float home_time;               /* seconds until it is about home again; 0: nothing pulls it */
    float spin_min, spin_max;      /* radians per second */
    float tumble_min, tumble_max;  /* radians per second: paper that turns over, its width becomes 0 and grows again */
    bool along;                    /* turned the way it flies; `spin` does not count then */
    /* Look */
    LnvParticleLook look;
    LnvRender2DImage image;        /* of LNV_PARTICLE_IMAGE, borrowed; tinted with the colour */
    LnvCanvasBlend blend;
    float size_min, size_max;      /* DIP, the width when it is born */
    float size_end;                /* what it is multiplied with at the end of its life */
    float aspect;                  /* height / width */
    float streak;                  /* seconds */
    float fade_in, fade_out;       /* shares of its life, 0..1 */
    LnvColor8 colors[LNV_PARTICLE_MAX_COLORS];
    uint32_t color_count;          /* 1..8 */
    bool colors_over_life;         /* goes through them while it lives; false: it is born with one of them */
} LnvParticleStyle;
```

Parameters of a particle pool. No number may be larger than 1,000,000 or smaller than -1,000,000; the same is true for homes, forces
and bursts, and a particle that gets farther away than that is gone. @stability experimental

#### `LnvParticleForce`

```c
typedef struct LnvParticleForce {
    LnvVec2 at;
    float radius;                  /* DIP, > 0: nothing beyond it */
    float push;                    /* DIP per second^2 in the middle, falls to 0 at `radius`. > 0: away, < 0: towards it */
    float swirl;                   /* the same, sideways */
} LnvParticleForce;
```

Local radial and tangential acceleration field. @stability experimental

#### `LnvParticleHome`

```c
typedef struct LnvParticleHome {
    LnvVec2 at;
    LnvColor8 color;               /* instead of the colours of the style */
} LnvParticleHome;
```

Target home position and colour for a home-bound particle. @stability experimental

#### `lnv_particle_style_default`

```c
LNV_INLINE LnvParticleStyle lnv_particle_style_default(void)
;
```

White discs of 4 DIP, 1 second, in all directions. @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_particle_style_confetti`

```c
LNV_INLINE LnvParticleStyle lnv_particle_style_confetti(void)
;
```

Tumbling colourful paper confetti preset (burst-driven). @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_particle_style_snow`

```c
LNV_INLINE LnvParticleStyle lnv_particle_style_snow(void)
;
```

Gentle drifting snow preset (rate-driven). @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_particle_style_sparks`

```c
LNV_INLINE LnvParticleStyle lnv_particle_style_sparks(void)
;
```

Additive fiery sparks preset (burst-driven). @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_particle_style_dust`

```c
LNV_INLINE LnvParticleStyle lnv_particle_style_dust(void)
;
```

Slow ambient floating dust preset (rate-driven). @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_particles_create`

```c
LNV_API LnvResult lnv_particles_create(LnvContext *ctx, uint32_t capacity, uint64_t seed,
                                       const LnvParticleStyle *style, LnvParticles **out);
```

Create a particle pool of up to `capacity` (1..LNV_PARTICLES_MAX) particles. All pool memory is allocated here.
@return LNV_OK on success, LNV_ERR_INVALID_ARGUMENT for bad parameters, LNV_ERR_OUT_OF_MEMORY on allocation failure.
@ownership Caller owns `*out` and must destroy it with lnv_particles_destroy. Borrows `ctx` until destroy.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_destroy`

```c
LNV_API void lnv_particles_destroy(LnvParticles *p);
```

Destroy a particle pool (NULL is a no-op).
@return void.
@ownership Releases `p`.
@thread any-thread (not concurrent with other calls on `p`)
@stability experimental

#### `lnv_particles_set_style`

```c
LNV_API LnvResult lnv_particles_set_style(LnvParticles *p, const LnvParticleStyle *style);
```

Replace the pool's style. Living particles keep what they were born with. Invalid styles leave `p` unchanged.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@ownership Borrows `p` and `style`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_style`

```c
LNV_API const LnvParticleStyle *lnv_particles_style(const LnvParticles *p);
```

Read the pool's current style (NULL if `p` is NULL).
@return Borrowed pointer valid until the next lnv_particles_set_style or lnv_particles_destroy.
@ownership Borrowed from `p`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_set_emitting`

```c
LNV_API void lnv_particles_set_emitting(LnvParticles *p, bool emitting);
```

Enable or disable continuous `rate` emission (true initially).
@return void.
@ownership Borrows `p`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_burst`

```c
LNV_API uint32_t lnv_particles_burst(LnvParticles *p, LnvVec2 at, uint32_t count);
```

Immediately spawn up to `count` particles from `area` shifted by `at`.
@return Number of particles actually spawned (bounded by remaining capacity).
@ownership Borrows `p`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_kick`

```c
LNV_API void lnv_particles_kick(LnvParticles *p, LnvVec2 from, float speed);
```

Add an outward impulse of `speed` DIP/s away from `from` to every live particle.
@return void.
@ownership Borrows `p`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_clear`

```c
LNV_API void lnv_particles_clear(LnvParticles *p);
```

Remove all live particles (and homes, if any).
@return void.
@ownership Borrows `p`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_set_forces`

```c
LNV_API LnvResult lnv_particles_set_forces(LnvParticles *p, const LnvParticleForce *forces, uint32_t count);
```

Set up to LNV_PARTICLE_MAX_FORCES local force fields (copied). Invalid arguments leave existing forces unchanged.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@ownership Borrows `p` and `forces`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_set_homes`

```c
LNV_API LnvResult lnv_particles_set_homes(LnvParticles *p, const LnvParticleHome *homes, uint32_t count);
```

Switch the pool into home-bound mode with `count` target homes (copied). Passing `count == 0` clears homes
and particles. Exceeding capacity returns LNV_ERR_LIMIT_EXCEEDED without changing `p`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_LIMIT_EXCEEDED.
@ownership Borrows `p` and `homes`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particle_homes_from_path`

```c
LNV_API LnvResult lnv_particle_homes_from_path(const LnvPathData *path, LnvFillRule rule, float spacing, LnvColor8 color,
                                               LnvParticleHome *out, uint32_t max, uint32_t *out_count);
```

Sample grid-aligned particle homes inside `path` using scanlines (flattening curves to 0.1 DIP).
Automatically widens `spacing` (clamped >= 0.25 DIP) if more than `max` points fit, if there were more than 65,536 rows or columns, or if
all lines together crossed the rows more than about four million times. Where the wider grid would miss a thin shape, every so many
points of the finer one are taken instead: whatever gets a point at `spacing` gets at least one.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (a point more than 10 million DIP away, or far too many curves), or
        LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `path` and writes into caller-owned `out`.
@thread any-thread
@stability experimental

#### `lnv_particle_homes_from_pixels`

```c
LNV_API LnvResult lnv_particle_homes_from_pixels(const uint8_t *rgba, uint32_t width, uint32_t height, size_t stride,
                                                 LnvRect dst, float spacing, LnvParticleHome *out, uint32_t max,
                                                 uint32_t *out_count);
```

Sample grid-aligned particle homes from non-premultiplied RGBA8 pixels whose alpha >= 128, laid over `dst`.
Automatically widens `spacing` (clamped >= 0.25 DIP) if more than `max` points fit, or if there were more than 16,777,216 to look at.
A row that the wider grid would miss is treated as in lnv_particle_homes_from_path.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_LIMIT_EXCEEDED (`dst` is more than 10 million DIP away or wide).
@ownership Borrows `rgba` and writes into caller-owned `out`.
@thread any-thread
@stability experimental

#### `lnv_particles_advance`

```c
LNV_API void lnv_particles_advance(LnvParticles *p, int64_t dt_ns);
```

Advance the simulation by `dt_ns` nanoseconds (<= 0 is a no-op; > 60 s clamps to 60 s; sub-steps <= 1/60 s).
@return void.
@ownership Borrows `p`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_draw`

```c
LNV_API void lnv_particles_draw(const LnvParticles *p, LnvCanvas *canvas, LnvVec2 origin);
```

Draw all visible live particles onto `canvas` with `origin` added to every position. Does not modify `p`.
@return void (errors recorded on `canvas`).
@ownership Borrows `p` and `canvas`.
@thread owner thread of `canvas`
@stability experimental

#### `lnv_particles_count`

```c
LNV_API uint32_t lnv_particles_count(const LnvParticles *p);
```

Current number of live particles in `p` (0 if `p` is NULL).
@return Live particle count.
@ownership Borrows `p`.
@thread any-thread (external sync per pool)
@stability experimental

#### `lnv_particles_at_rest`

```c
LNV_API bool lnv_particles_at_rest(const LnvParticles *p);
```

True when further lnv_particles_advance calls will produce no change that can be seen. Homes with gravity or turbulence, or with
rectangles that spin or tumble, never come to rest.
@return True if at rest (or if `p` is NULL).
@ownership Borrows `p`.
@thread any-thread (external sync per pool)
@stability experimental

## `lunivect/render2d_text.h`

Lunivect Render2D + Text - glyph and text layout drawing (T2-R2D-03, RFC-0008 §8).
SPDX-License-Identifier: MIT

Compiled and installed only when both Lunivect::Render2D and Lunivect::Text are enabled.
Text itself does not depend on Render2D or GPU.

@stability stable

#### `lnv_canvas_draw_text_layout`

```c
LNV_API void lnv_canvas_draw_text_layout(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin);
```

Draw every positioned glyph run and decoration rectangle of `layout` at `origin` (DIP, in the
canvas's current transform). The layout's engine must belong to the same LnvContext as the
canvas's Render2D (otherwise records LNV_ERR_INVALID_ARGUMENT and draws nothing).
@return void (errors recorded on canvas).
@ownership Borrows `layout` for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_glyph_run`

```c
LNV_API void lnv_canvas_draw_glyph_run(LnvCanvas *canvas, LnvTextEngine *engine, const LnvGlyphRun *run,
                                       LnvVec2 origin);
```

Draw a single positioned glyph run at `origin` (DIP, in the canvas's current transform), using
`engine` to rasterize or extract outlines for uncached glyphs. `engine` must belong to the same
LnvContext as the canvas's Render2D, and `run->face` must belong to a collection of `engine`
(otherwise records LNV_ERR_INVALID_ARGUMENT and draws nothing).
@return void (errors recorded on canvas).
@ownership Borrows `engine` and `run` (and its glyph/position arrays) for the call.
@thread owner thread
@stability stable

#### `lnv_canvas_draw_text_decorations`

```c
LNV_API void lnv_canvas_draw_text_decorations(LnvCanvas *canvas, const LnvTextLayout *layout,
                                              LnvVec2 origin, LnvColor8 color);
```

Draw the decorations of `layout` as lnv_canvas_draw_text_layout does, without the text: for a
widget that draws the glyph runs itself. `color` with alpha 0: the colours of the layout.
@return void (errors recorded on canvas).
@ownership Borrows `layout` for the call.
@thread same thread as the canvas
@stability experimental

#### `LnvGlyphChange`

```c
typedef struct LnvGlyphChange {
    LnvVec2 offset;                  /* DIP */
    LnvVec2 scale;                   /* about the centre of the box; 1, 1 */
    float rotation;                  /* radians, about the centre of the box */
    float opacity;                   /* 0..1 */
} LnvGlyphChange;
```

What to do with a piece of text. Set to "as it is" before each call. @stability experimental

#### `LnvGlyphChangeFn`

```c
typedef void (*LnvGlyphChangeFn)(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change);
```

Called while drawing, once per piece, in reading order. It must not allocate memory or use the canvas. A piece with a number that
is not finite is not drawn.
@stability experimental

#### `LnvTextPaintFn`

```c
typedef void (*LnvTextPaintFn)(void *user, LnvCanvas *canvas, LnvRect area);
```

Paints `area`, or as much of it as shall be seen; the letters are cut out of that. (0, 0) is the layout origin. It pops what it
pushes, and draws no text of its own.
@thread the thread that draws
@stability experimental

#### `LnvTextDrawDesc`

```c
typedef struct LnvTextDrawDesc {
    uint32_t size;                   /* = sizeof(LnvTextDrawDesc) */
    const LnvPaint *fill;            /* one paint for the whole text, (0, 0) is the layout origin; NULL: the colours of the layout.
                                      * Emoji and decorations that were given a colour keep theirs */
    LnvTextPaintFn paint;            /* instead of `fill`, for a picture, a pattern, several gradients; NULL: none */
    const LnvPaint *outline;         /* under all letters; NULL: none. Letters that are not opaque show it through. Emoji have none */
    float outline_width;             /* DIP, outside the letters; 0: none */
    LnvGlyphChangeFn change;         /* NULL: none. Decorations follow offset and opacity only, a space goes with the piece at its left */
    void *user;                      /* of both functions */
} LnvTextDrawDesc;
```

How to draw a text layout. @stability experimental

#### `lnv_text_draw_desc_default`

```c
LNV_INLINE LnvTextDrawDesc lnv_text_draw_desc_default(void)
;
```

The colours of the layout, no outline, nothing changed. @return Value. @ownership Value return. @thread any-thread
@stability experimental

#### `lnv_canvas_draw_text_layout_ex`

```c
LNV_API void lnv_canvas_draw_text_layout_ex(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin,
                                            const LnvTextDrawDesc *desc);
```

lnv_canvas_draw_text_layout with a gradient or an image instead of colours, an outline, and pieces that move by themselves
(RFC-0048 §2). A paint that is not one colour takes two layers. `desc` NULL: as lnv_canvas_draw_text_layout.
An `outline_width` that is negative or not finite is LNV_ERR_INVALID_ARGUMENT, and nothing is drawn.
@return void (errors recorded on canvas).
@ownership Borrows its arguments for the call.
@thread owner thread
@stability experimental

#### `lnv_particle_homes_from_text`

```c
LNV_API LnvResult lnv_particle_homes_from_text(LnvTextEngine *engine, const LnvTextLayout *layout, LnvVec2 origin,
                                               float spacing, LnvParticleHome *out, uint32_t max, uint32_t *out_count);
```

Sample grid-aligned particle homes from the glyph outlines of `layout` shifted by `origin` (RFC-0051 §2).
Each home takes its run's colour; colour/emoji glyphs are omitted. Automatically widens `spacing`
(clamped >= 0.25 DIP) if more than `max` points fit, as lnv_particle_homes_from_path does. Where letters of different colours overlap
there is a home for each of them.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (as lnv_particle_homes_from_path), or LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `engine` and `layout`; writes into caller-owned `out`.
@thread owner thread of `engine`
@stability experimental
