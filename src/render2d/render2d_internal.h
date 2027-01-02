/*
 * Lunivect Render2D - internal structures and declarations.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_INTERNAL_H
#define LUNIVECT_RENDER2D_INTERNAL_H

#include "lunivect/core/memory.h"
#include "lunivect/render2d.h"
#include "drawing_ops.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
#  define LNV_R2D_ALIGNOF(T) alignof(T)
#else
#  define LNV_R2D_ALIGNOF(T) _Alignof(T)
#endif

/* Layer filters (filter.c); 0 = push_layer with filters records LNV_ERR_UNSUPPORTED. */
#ifndef LNV_RENDER2D_HAS_FILTERS
#  define LNV_RENDER2D_HAS_FILTERS 1
#endif

#define LNV_R2D_PI 3.14159265358979323846f
#define LNV_R2D_TWO_PI 6.28318530717958647692f

/* Shader primitive kind codes (must match src/render2d/shaders/render2d.hlsl). */
#define LNV_R2D_KIND_RRECT      0u
#define LNV_R2D_KIND_ELLIPSE    1u
#define LNV_R2D_KIND_LINE       2u
#define LNV_R2D_KIND_ARC        3u
#define LNV_R2D_KIND_BOX_SHADOW 4u
#define LNV_R2D_KIND_IMAGE_RGBA 5u
#define LNV_R2D_KIND_IMAGE_A8   6u

/* Shader texture source codes (must match sample_image_tex in render2d.hlsl). */
#define LNV_R2D_TEX_NONE           0u
#define LNV_R2D_TEX_A8_0_LIN       1u
#define LNV_R2D_TEX_A8_1_LIN       2u
#define LNV_R2D_TEX_RGBA_0_LIN     3u
#define LNV_R2D_TEX_RGBA_1_LIN     4u
#define LNV_R2D_TEX_EXTRA_LIN      5u
#define LNV_R2D_TEX_EXTRA_NEAREST  6u
#define LNV_R2D_TEX_A8_0_NEAREST   7u
#define LNV_R2D_TEX_A8_1_NEAREST   8u
#define LNV_R2D_TEX_RGBA_0_NEAREST 9u
#define LNV_R2D_TEX_RGBA_1_NEAREST 10u

#define LNV_R2D_RAMP_WIDTH 256u
#define LNV_R2D_CLIPS_PER_CHUNK 203u   /* indices 1..203 valid; 0 = no analytical/mask clip (RFC-0022) */
#define LNV_R2D_CLIP_BUF_BYTES 16320u  /* 204 * 80 bytes (16-byte aligned, <= 16 KiB GLES 3.0 UBO min) */
#define LNV_R2D_CLIP_FLAG_SDF 1u
#define LNV_R2D_CLIP_FLAG_MASK 2u
#define LNV_R2D_BLEND_COUNT 4u
#define LNV_R2D_BLEND_ERASE LNV_R2D_BLEND_COUNT          /* dst * (1 - src.a); not in the API */
#define LNV_R2D_BLEND_STATE_COUNT (LNV_R2D_BLEND_COUNT + 1u)
#define LNV_R2D_TARGET_FMT_COUNT 6u    /* 0..4 user color formats, 5 = R8_UNORM internal mask */
#define LNV_R2D_WHITE_NITS 203.0f      /* of a target that does not say: the reference white of ITU-R BT.2408 */
#define LNV_R2D_LAYER_POOL_IDLE_FRAMES 180u /* release idle pooled textures unused for >= 180 frames */

/* 128-byte per-instance GPU layout (8 x FLOAT4 vertex attributes). */
typedef struct LnvR2dInstance_ {
    float quad[4];
    float xform_m[4];
    float xform_t_size[4];
    float params[4];
    float extra[4];
    float paint0[4];
    float paint1[4];
    float meta[4];
} LnvR2dInstance_;

/* 64-byte per-vertex GPU layout for triangulated paths (4 x FLOAT4 vertex attributes). */
typedef struct LnvR2dPathVertex_ {
    float pos[4];    /* (phys_x, phys_y, dip_x, dip_y) */
    float paint0[4]; /* solid premul RGBA | gradient params in DIP */
    float paint1[4]; /* (ramp_v, opacity, aa_coverage, clip_index) */
    float meta[4];   /* (paint_mode_spread, 0, 0, 0) */
} LnvR2dPathVertex_;

/* 64-byte per-instance GPU layout for custom fragment shaders (4 x FLOAT4 vertex attributes). */
typedef struct LnvR2dCustomInst_ {
    float xform_m[4];      /* (m00, m10, m01, m11) local DIP -> physical px */
    float xform_t_size[4]; /* (tx, ty) center phys px, (hx, hy) rect half-size in DIP */
    float quad_pad[4];     /* (quad_hx, quad_hy, opacity, clip_index) */
    float extra[4];        /* (time_sec, is_axis_aligned_phys, 0, 0) */
} LnvR2dCustomInst_;

#define LNV_R2D_MAX_SHADERS 4096u

typedef struct LnvR2dShaderRec_ {
    LnvGpuShader ps;
    LnvGpuShader vs;           /* 0 = the common one for the kind of the item */
    uint32_t uniform_size;
    uint32_t attr_count;       /* FLOAT4 attributes of an instance; 0 = as many as the kind of the item has */
    LnvGpuPipeline pipelines[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR2dShaderRec_;

/* 128-byte per-instance GPU layout for YUV video quads (8 x FLOAT4 vertex attributes; RFC-0019). */
typedef struct LnvR2dYuvInst_ {
    float xform_m[4];      /* (m00, m10, m01, m11) local DIP -> physical px */
    float xform_t_size[4]; /* (tx, ty) phys px, (hx, hy) half-size in local DIP */
    float uv_y[4];         /* (u0, v0, u1, v1) visible crop in luma plane UV */
    float uv_y_clamp[4];   /* (min_u, min_v, max_u, max_v) 0.5-texel inset luma clamp */
    float uv_c[4];         /* (cu0, cv0, cu1, cv1) visible crop in chroma plane UV */
    float uv_c_clamp[4];   /* (min_cu, min_cv, max_cu, max_cv) 0.5-texel inset chroma clamp */
    float tint[4];         /* premultiplied tint * opacity; HDR: (0xRRGGBB, a * opacity, brightest of the target, its white), nits */
    float meta[4];         /* (quad_pad_x, quad_pad_y, packed_cfg, clip_index + 256 * brightest nits of HDR content) */
} LnvR2dYuvInst_;

/* Display list item kind. */
#define LNV_R2D_DRAW_UBER   0u
#define LNV_R2D_DRAW_PATH   1u
#define LNV_R2D_DRAW_CUSTOM 2u
#define LNV_R2D_DRAW_YUV    3u
#define LNV_R2D_DRAW_RUN    4u   /* many instances in a buffer of their own, with a shader of fx.c */
#define LNV_R2D_DRAW_NOTHING 5u  /* what it reads has no texture: passes.c */

/* 80-byte clip entry matching ClipTable (5 x float4: optional SDF + optional R8 mask rect). */
typedef struct LnvR2dClipEntry_ {
    float inv_xform[4];
    float inv_trans_hs[4];
    float radii[4];
    float meta[4];      /* (aa_px_x, aa_px_y, axis_aligned_sharp, clip_flags) */
    float mask_rect[4]; /* (origin_x, origin_y, inv_tex_w, inv_tex_h) in pass phys px; until lnv_r2d_place_passes_: [2] = the pass */
} LnvR2dClipEntry_;

/* 32-byte FrameParams matching cbuffer FrameParams (b0). */
typedef struct LnvR2dFrameParams_ {
    float viewport_inv[4];
    float target_info[4];
} LnvR2dFrameParams_;

/* Where the shader of an item from fx.c finds its table of styles, and the instances of a run. */
typedef struct LnvR2dFxItem_ {
    uint64_t table_buf, table_off;
    uint64_t inst_buf, inst_off;
    uint32_t inst_count, vert_count;       /* of a triangle strip */
} LnvR2dFxItem_;

/* Display list item recorded by LnvCanvas and batched by lnv_render2d_end. */
typedef struct LnvR2dDrawItem_ {
    LnvR2dInstance_ inst;
    union {
        LnvR2dCustomInst_ custom_inst;   /* CUSTOM */
        LnvR2dFxItem_ fx;                /* RUN, and UBER and PATH with a `custom_shader` */
    };
    uint32_t blend;
    uint32_t scissor[4];       /* x, y, w, h in active pass physical pixels */
    uint32_t clip_chunk;       /* which 203-entry ClipTable chunk this item references */
    uint32_t pass_idx;         /* 0 = main target; >0 = offscreen layer / clip-mask pass */
    uint64_t extra_tex_id;     /* 0 = dummy_rgba_2d; else LnvGpuTexture.id */
    uint64_t mask_tex_id;      /* 0 = dummy_r8_2d; else R8 clip-mask LnvGpuTexture.id */
    uint8_t draw_kind;         /* LNV_R2D_DRAW_* */
    uint32_t path_vtx_first;
    uint32_t path_vtx_count;
    LnvR2dShaderRec_ *custom_shader;   /* CUSTOM, RUN; UBER, PATH: NULL = the usual one */
    const void *custom_uniforms; /* arena-allocated copy (custom_uniform_size bytes) */
    uint32_t custom_uniform_size;
    uint64_t custom_tex0_id;
    uint64_t custom_tex1_id;
} LnvR2dDrawItem_;

/* Size-bucketed offscreen texture pool slot (RFC-0007 §6, RFC-0009 frame-safe reuse). */
typedef struct LnvR2dLayerTex_ {
    LnvGpuTexture tex;
    LnvGpuFormat format;
    uint32_t width;
    uint32_t height;
    uint64_t last_used_frame;
    uint64_t prev_used_frame;  /* restored if pass ends up empty or canvas fails */
    bool in_use_in_canvas;
} LnvR2dLayerTex_;

/* ---- Layer filters (filter.c, RFC-0029 §3.2) ------------------------------------------------- */

#define LNV_R2D_BOX_LIMIT (1 << 20)   /* coordinates of boxes, in pixels */
#define LNV_R2D_FAR_PX 1e9f           /* a vertex shader can still take the square of a length: no corner becomes infinite */
#define LNV_R2D_BLOOM_LEVELS 7u       /* the coarsest cells of a bloom are 128 pixels wide */

/* Half-open integer box in main-canvas pixels; may lie partly or wholly outside the canvas. */
typedef struct LnvR2dBox_ {
    int32_t x0, y0, x1, y1;
} LnvR2dBox_;

/* One LnvFilterOp with its lengths in pixels. */
typedef struct LnvR2dFilterStep_ {
    LnvFilterKind kind;
    uint32_t mode;             /* tile mode, look-up mode, or flags */
    bool erode;
    float sigma_x, sigma_y;
    float radius_x, radius_y;  /* spread or morphology radius, >= 0 */
    float offset_x, offset_y;
    float color[4];            /* of the shadow, line or light: premultiplied, in the target's encoding, times intensity */
    union {
        float matrix[20];
        struct {
            uint64_t tex_id;
            uint32_t tex_w, tex_h;
            float amount;
        } lut;
        struct {
            float outer, inner;    /* widths */
        } outline;
        struct {
            float dx, dy, t0;      /* t = canvas pixel . (dx, dy) + t0 */
            float from, to;        /* opacities */
        } fade;
        struct {
            float amount, cell;    /* cell: size in pixels, >= 1 */
            float origin_x, origin_y;
            uint32_t seed;
        } noise;
        struct {
            uint32_t levels;       /* of the pyramid, 0..LNV_R2D_BLOOM_LEVELS */
            float top;             /* weight of the coarsest one; the others have 1 */
            int32_t reach;         /* pixels that the light is seen beside its source */
            float threshold, knee;
            int32_t grid_x, grid_y;   /* where the cells begin, so that light moves with its layer */
        } bloom;
        const struct LnvR2dFilterCustom_ *custom;   /* in the frame arena */
    } p;
    LnvR2dBox_ extent;         /* everything the input can cover */
    LnvR2dBox_ need;           /* the part of the result that is visible or read by later steps */
} LnvR2dFilterStep_;

/* LNV_FILTER_CUSTOM in pixels of the target. `radius_x`, `radius_y` of the step are the outset, `sigma_x`, `sigma_y` the blur. */
struct LnvR2dCustomHooks_;     /* filter_internal.h */
typedef struct LnvR2dFilterPart_ LnvR2dFilterPart_;   /* there as well: what an LnvFilterCode returns */
typedef struct LnvR2dFilterCustom_ {
    const struct LnvR2dCustomHooks_ *hooks;
    const LnvFilterEffect *effect;
    uint64_t tex_id;           /* 0 = none */
    bool whole;
    float to_px[6];            /* x = v[0] * pos.x + v[1] * pos.y + v[2], y with the other three */
    float to_pos[6];
    float unit;                /* pixels per DIP */
    float rect[4];             /* of the layer or control, in its own coordinates */
    float params[16];
} LnvR2dFilterCustom_;

/* LnvFilterEffect::internal of the effects in src/render2d/effects. */
typedef struct LnvR2dEffectInfo_ {
    uint32_t strengths;        /* if so many of the first `params` are all 0, nothing changes: the step is left out */
    float blur[4];             /* blur[0] > 0: every pass has its own lnv_blurred(), with this share of LnvFilterCustom::blur */
} LnvR2dEffectInfo_;

/* An LnvFilterEffect that has been drawn with. */
typedef struct LnvR2dEffectRec_ {
    const LnvFilterEffect *effect;
    LnvGpuShader ps;
    LnvGpuPipeline pipelines[LNV_R2D_TARGET_FMT_COUNT];
    bool refused;              /* the driver does not take the shader: not tried again in every frame */
} LnvR2dEffectRec_;

typedef struct LnvR2dFilterChain_ {
    uint32_t count;
    LnvR2dBox_ clip;           /* the visible area: what a texture too small for everything must hold */
    bool keeps_opaque;         /* what is opaque stays opaque: no shadow, outline, fade or change of alpha */
    bool repeat_strips;        /* KI-2243: layer pass is replay_only over repeat_extent; stitch edge strips into strip_box */
    uint32_t repeat_step;      /* index of the REPEAT Gaussian blur step whose input is stitched */
    LnvR2dBox_ strip_box;      /* stitched blur-input region covering visible area plus wrapped edge strips */
    LnvR2dBox_ repeat_extent;  /* full extent of the layer for modulo wrap offsets */
    LnvR2dFilterStep_ steps[LNV_CANVAS_MAX_LAYER_FILTERS];
} LnvR2dFilterChain_;

/* The result of a chain: `box` of the canvas shows (uv[0], uv[1]) to (uv[2], uv[3]) of the texture of `pass`. */
typedef struct LnvR2dFilterOut_ {
    uint32_t pass;     /* UINT32_MAX: nothing is visible */
    LnvR2dBox_ box;
    float uv[4];
    bool enlarge;      /* the texture is coarser than the canvas: sample it bilinearly */
} LnvR2dFilterOut_;

typedef uint32_t LnvR2dFilterShader_;
#define LNV_R2D_FILTER_PS_SAMPLE 0u
#define LNV_R2D_FILTER_PS_BLUR 1u
#define LNV_R2D_FILTER_PS_MORPH 2u
#define LNV_R2D_FILTER_PS_SHADOW 3u
#define LNV_R2D_FILTER_PS_MATRIX 4u
#define LNV_R2D_FILTER_PS_TILE 5u
#define LNV_R2D_FILTER_PS_LUT 6u
#define LNV_R2D_FILTER_PS_FADE 7u
#define LNV_R2D_FILTER_PS_NOISE 8u
#define LNV_R2D_FILTER_PS_EDGE 9u
#define LNV_R2D_FILTER_PS_OUTLINE 10u
#define LNV_R2D_FILTER_PS_BLOOM 11u
#define LNV_R2D_FILTER_PS_COUNT 12u
#define LNV_R2D_FILTER_PS_EFFECT 12u   /* the one that LnvR2dFilterDraw_::custom names */

#define LNV_R2D_FILTER_AT 6u   /* of the built-in ones: the row with the corners of the regions in tex0 and tex1, in uv */
typedef struct LnvR2dFilterRows_ {
    float v[11][4];
} LnvR2dFilterRows_;

/* 256 bytes, matching cbuffer FilterParams in shaders/render2d_filter.hlsl. */
typedef struct LnvR2dFilterParams_ {
    float size[4];
    float uv0[4];
    float lim0[4];
    float uv1[4];
    float lim1[4];
    LnvR2dFilterRows_ rows;
} LnvR2dFilterParams_;

/* cbuffer LnvCustomUniforms in shaders/render2d_backdrop.hlsl. */
typedef struct LnvR2dBackdropParams_ {
    float map[4];
    float lim[4];
    float radii[4];
    float mode[4];
} LnvR2dBackdropParams_;

/* cbuffer LnvCustomUniforms in shaders/render2d_glass.hlsl; begins like LnvR2dBackdropParams_. */
typedef struct LnvR2dGlassParams_ {
    float map[4];
    float lim[4];
    float axes[4];
    float optic[4];
    float light[4];
    float tint[4];
    float highlight[4];
    float shadow[4];
    float cast[4];
    float mode[4];
    float shape[LNV_CANVAS_MAX_GLASS_SHAPES][8];   /* centre, half size, radii */
} LnvR2dGlassParams_;

/* What a filter pass runs; arena-allocated, referenced by LnvR2dPass_::filter. */
typedef struct LnvR2dFilterDraw_ {
    LnvR2dFilterShader_ shader;
    const LnvR2dFilterCustom_ *custom;   /* of LNV_R2D_FILTER_PS_EFFECT */
    uint64_t tex0_id, tex1_id;
    LnvR2dFilterParams_ params;
    LnvGpuPipeline pipeline;   /* the rest is filled in by lnv_r2d_filter_prepare_ */
    LnvGpuBuffer ubuf;
    uint64_t ubuf_offset;
} LnvR2dFilterDraw_;

/* One replayed source pass inside LnvR2dReplay_. */
typedef struct LnvR2dReplaySeg_ {
    uint32_t pass;
    uint32_t item_count;
    int32_t shift_x;           /* subtracted from source coordinates (e.g. +-extent width for wrapped edge strips) */
    int32_t shift_y;
    bool has_clip;             /* restrict this segment to clip[] in the destination pass */
    uint32_t clip[4];
    LnvGpuTransient fp;        /* filled in by lnv_render2d_end */
} LnvR2dReplaySeg_;

/* What a backdrop or repeat-strip stitch shows: items of these passes, one over the other. Arena-allocated. */
typedef struct LnvR2dReplay_ {
    uint32_t count;
    bool clear_to_canvas;      /* starts with the clear colour of the main target instead of transparency */
    LnvR2dReplaySeg_ segs[LNV_CANVAS_MAX_LAYER_DEPTH + 1u];
} LnvR2dReplay_;

/* Recorded render pass node (pass 0 = main target; passes 1..N = offscreen layers / R8 masks).
 * They could run in the order in which their recording was finished (lnv_r2d_pass_complete_): whatever a pass
 * reads was finished before it, and pass 0 comes last. How they do run: lnv_r2d_place_passes_. */
typedef struct LnvR2dPass_ {
    LnvGpuTexture tex;         /* LNV_R2D_PASS_TEX_ until lnv_r2d_place_passes_ */
    LnvGpuFormat format;
    int32_t origin_x;          /* physical origin relative to main canvas (0, 0); filter grids: in cells */
    int32_t origin_y;
    uint32_t width;            /* active region width in physical pixels */
    uint32_t height;           /* active region height in physical pixels */
    uint32_t tex_w;            /* pooled texture width (>= width); until lnv_r2d_place_passes_: if it does not share one */
    uint32_t tex_h;            /* pooled texture height (>= height) */
    uint32_t cell_x, cell_y;   /* where in the texture it is */
    uint32_t group;            /* of the plan */
    bool shares;               /* other passes are drawn beside it */
    uint32_t next_run;         /* the pass finished after this one, 0 = none */
    uint32_t item_count;       /* draw items emitted into this pass */
    uint32_t path_vtx_count;   /* total path vertices emitted into this pass */
    bool is_mask;              /* true for R8_UNORM path clip mask passes */
    bool blends;               /* has items with a blend mode other than NORMAL */
    bool active;               /* false if discarded because unused / empty */
    bool replay_only;          /* true: never gets a texture or render pass; items are drawn only via replay passes */
    LnvR2dFilterDraw_ *filter; /* non-NULL: a filter pass; it has no draw items */
    LnvR2dReplay_ *replay;     /* non-NULL: a backdrop or strip stitch; it draws items of other passes */
} LnvR2dPass_;

/* Cached gradient ramp row. */
typedef struct LnvR2dGradEntry_ {
    uint64_t hash;
    uint64_t last_pass_seq;
    uint32_t spread;
    uint32_t key_size;         /* bytes of the stops in LnvR2dRamps_::keys; 0 = the row is empty */
    uint32_t stride;           /* sizeof(LnvGradientStop) or sizeof(LnvWideStop) */
    float headroom;            /* wide stops: that of the canvas; what is brighter is stored as bright as this */
    float light;               /* the brightest stop, for LnvRender2D::light */
} LnvR2dGradEntry_;

/* The colours of gradients, one row each: 256 texels, 8 bits each, or half floats for LNV_GPU_ENCODING_EXTENDED_SRGB. */
typedef struct LnvR2dRamps_ {
    uint8_t *pixels;           /* the one allocation; the others point into it */
    LnvR2dGradEntry_ *entries;
    uint8_t *keys;             /* the stops as they were given */
    uint32_t *slots;           /* power-of-two open-addressing index (>= 2 * grad_capacity) */
    size_t bytes;
    LnvGpuTexture tex;
    uint32_t used, dirty_lo, dirty_hi;
    uint32_t pitch;            /* of a row of `pixels`; 0 = not created yet */
} LnvR2dRamps_;

/* ---- Atlas & Image management (T2-R2D-01 PR 2, RFC-0007 §5) ---------------------------------- */

#define LNV_R2D_ATLAS_FMT_A8 0u
#define LNV_R2D_ATLAS_FMT_RGBA8 1u
#define LNV_R2D_MAX_IMAGES 65536u

typedef struct LnvR2dFreeRect_ {
    uint16_t x, y, w, h;
} LnvR2dFreeRect_;

typedef struct LnvR2dAtlasPage_ {
    LnvR2dFreeRect_ *free_rects;
    uint32_t free_count;
    uint32_t free_cap;
    uint32_t live_allocs;
    uint32_t orphaned_allocs;    /* in-flight frees whose pending_frees enqueue OOM'd (28#33) */
    uint64_t orphaned_frame;
    bool initialized;
    bool is_glyph_page;
    uint32_t glyph_gen;
    uint64_t lru_frame;
    uint64_t lru_seq;
    uint64_t last_canvas_seq;
    uint8_t *cpu_pixels;         /* lazy page_size * page_size * bpp shadow for batch uploads */
    uint32_t dirty_x0, dirty_y0, dirty_x1, dirty_y1;
} LnvR2dAtlasPage_;

typedef struct LnvR2dAtlasArray_ {
    LnvGpuTexture tex;
    uint32_t layer_count;
    LnvR2dAtlasPage_ *pages;
} LnvR2dAtlasArray_;

typedef struct LnvR2dAtlasPool_ {
    LnvR2dAtlasArray_ arrays[2];
    uint32_t array_count;
    uint32_t layers_used;
} LnvR2dAtlasPool_;

struct LnvR2dImageRec_;
typedef void (*LnvR2dDrawHdrFn_)(LnvCanvas *c, const struct LnvR2dImageRec_ *rec, LnvRect sr, LnvRect dst, LnvColor8 tint,
                                 LnvCanvasSampling sampling);

typedef struct LnvR2dImageRec_ {
    uint32_t width, height;
    LnvRender2DImageFormat format;
    bool dedicated;
    LnvGpuTexture dedicated_tex;
    uint8_t array_idx;
    uint16_t layer_idx;
    uint16_t atlas_x, atlas_y;   /* top-left of (w+2) x (h+2) slot including 1-px border */
    uint64_t last_used_frame;
    float max_light;             /* with draw_hdr: its brightest pixel, in times white */
    LnvR2dDrawHdrFn_ draw_hdr;   /* from lnv_render2d_image_create_hdr; programs without it are linked without image_hdr.c */
    LnvDrawing *drawing;         /* from lnv_render2d_image_from_drawing: all it shows, and one reference; no pixels, no texture */
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR2dImageRec_;

/* yuv.c: what lnv_canvas_draw_yuv and a picture with draw_hdr have in common. place: false if the quad is less than a pixel. */
bool lnv_r2d_yuv_place_(const LnvCanvas *c, LnvRect dst, LnvR2dYuvInst_ *yinst, bool *out_axis_aligned);
void lnv_r2d_yuv_push_(LnvCanvas *c, const LnvR2dYuvInst_ *yinst, uint64_t tex0, uint64_t tex1, uint64_t tex2, const char *fn);

typedef struct LnvR2dPendingUpload_ {
    uint64_t image_id;
    uint64_t queued_gen;
    LnvGpuTexture tex;
    uint32_t layer;
    uint32_t dst_x, dst_y, width, height, row_pitch;
    uint8_t *pixels;
    size_t byte_size;
} LnvR2dPendingUpload_;

typedef struct LnvR2dPendingFree_ {
    LnvRender2DImageFormat format;
    uint8_t array_idx;
    uint16_t layer_idx;
    uint16_t x, y, w, h;
    uint64_t used_frame;
} LnvR2dPendingFree_;

/* State stack entry kinds. */
typedef uint32_t LnvR2dStackKind_;
#define LNV_R2D_STACK_TRANSFORM       0u
#define LNV_R2D_STACK_CLIP_SCISSOR    1u
#define LNV_R2D_STACK_CLIP_ANALYTICAL 2u
#define LNV_R2D_STACK_OPACITY         3u
#define LNV_R2D_STACK_BLEND           4u
#define LNV_R2D_STACK_SNAPPING        5u
#define LNV_R2D_STACK_LAYER           6u
#define LNV_R2D_STACK_CLIP_MASK       7u
#define LNV_R2D_STACK_CLIP_PATH       8u
#define LNV_R2D_STACK_GUARD           9u
#define LNV_R2D_MAX_GUARDS            16u   /* on the stack, besides LNV_CANVAS_MAX_STACK_DEPTH others */

struct LnvR2dStackEntry_;
/* Draws a finished layer in lnv_canvas_pop, in place of an image: `layer` with the coordinates `uv` is what belongs into `box` (in
 * pixels of the main canvas); NULL = the layer is empty or not visible. */
typedef void (*LnvR2dComposite_)(LnvCanvas *c, const struct LnvR2dStackEntry_ *e, const LnvR2dPass_ *layer, const LnvR2dBox_ *box,
                                 const float uv[4]);

/* The innermost guard: pops stop at its entry, and at the pushes that had been lost before it. */
typedef struct LnvR2dGuard_ {
    const char *who;
    uint32_t at;               /* `stack_depth` with it on the stack; 0 = there is none */
    uint32_t lost;             /* `lost_depth` when it was pushed */
    uint32_t extra_pops;
} LnvR2dGuard_;

typedef struct LnvR2dStackEntry_ {
    LnvR2dStackKind_ kind;
    union {
        LnvMat3 prev_transform;
        struct {
            uint32_t prev_scissor[4];
            bool prev_scissor_empty;
        } scissor;
        struct {
            uint32_t prev_scissor[4];
            bool prev_scissor_empty;
            uint32_t prev_clip_chunk;
            uint32_t prev_clip_index;
            bool prev_has_analytical;
            bool prev_has_mask;
            uint64_t prev_mask_tex_id;
            uint32_t prev_mask_pass;
            bool prev_mask_used;
            LnvR2dClipEntry_ prev_clip_entry;
            uint32_t own_mask_pass;      /* UINT32_MAX if none / culled */
        } analytical;
        struct {
            uint32_t prev_pass;
            int32_t prev_origin_x;
            int32_t prev_origin_y;
            uint32_t prev_pass_w;
            uint32_t prev_pass_h;
            uint32_t prev_scissor[4];
            bool prev_scissor_empty;
            uint32_t prev_clip_chunk;
            uint32_t prev_clip_index;
            bool prev_has_analytical;
            bool prev_has_mask;
            uint64_t prev_mask_tex_id;
            uint32_t prev_mask_pass;
            bool prev_mask_used;
            LnvR2dClipEntry_ prev_clip_entry;
            float prev_opacity;
            LnvCanvasBlend prev_blend;
            uint32_t child_pass;         /* UINT32_MAX if culled/empty */
            float composite_opacity;
            LnvCanvasBlend composite_blend;
            LnvR2dFilterChain_ *filters; /* arena-allocated; NULL = none */
            LnvR2dComposite_ composite;  /* NULL = as an image with `composite_blend` */
            const void *data;            /* of `composite`: arena-allocated */
            void (*pop)(LnvCanvas *c);   /* does all of lnv_canvas_pop, for edge_fade.c and warp.c; NULL = as usual */
            LnvRect fade_rect;
            LnvInsets fade;
        } layer;
        LnvR2dGuard_ prev_guard;
        float prev_opacity;
        LnvCanvasBlend prev_blend;
        bool prev_snapping;
    } u;
} LnvR2dStackEntry_;

struct LnvCanvas {
    LnvRender2D *r2d;
    LnvGpuTexture target_tex;
    LnvGpuFormat target_format;
    uint32_t target_w;
    uint32_t target_h;
    LnvGpuLoadOp load;
    LnvColor8 clear_color;
    float content_scale;
    int64_t time_ns;
    bool extended;             /* LNV_GPU_ENCODING_EXTENDED_SRGB: RGBA16_FLOAT is not linear */
    float white_nits;          /* > 0 */
    float headroom;            /* >= 1 */
    LnvColor8 current;         /* lnv_r2d_canvas_set_current_ */
    /* While a function that draws text with its lines is running: draws a wave quickly (KI-2241). False: not this one. NULL: as paths.
     * Here because only a program that calls those needs the code. */
    bool (*waves)(LnvCanvas *c, const LnvRect *r, double line_left, float width, const LnvPaint *paint);
    const LnvPaint *ink;       /* while text with a wide colour is drawn: LNV_PAINT_SOLID | LNV_PAINT_WIDE; NULL = the colour of the run */

    LnvResult error;           /* nothing is drawn, and later calls are ignored: no memory, no device, a stack that does not fit */
    LnvResult first_error;     /* also those that only cost one command */
    uint32_t failed;           /* errors so far */
    uint32_t lost_depth;       /* pushes that failed, and all pushes since: until their pops nothing is drawn */
    LnvR2dGuard_ guard;
    uint32_t guards;           /* on the stack */
    uint32_t lost_guards;      /* that had no place on it; `lost_at`: `lost_depth` at the first of them */
    uint32_t lost_at;

    /* Active pass state (pass 0 = main target; >0 = offscreen layer / clip-mask pass) */
    uint32_t current_pass;
    int32_t pass_origin_x;
    int32_t pass_origin_y;
    uint32_t pass_w;
    uint32_t pass_h;
    uint32_t layer_depth;

    /* Current drawing state */
    LnvMat3 transform;
    uint32_t scissor[4];
    bool scissor_empty;
    uint32_t clip_chunk;
    uint32_t clip_index;       /* 0 = none; 1..203 = active entry within clip_chunk */
    bool has_analytical_clip;
    bool has_mask_clip;
    uint64_t mask_tex_id;
    uint32_t mask_pass;        /* active R8 mask pass index, or UINT32_MAX */
    bool mask_used;            /* true once at least one draw item samples mask_tex_id */
    LnvR2dClipEntry_ cur_clip_entry;
    float opacity;
    LnvCanvasBlend blend;
    bool snapping;
    LnvRect filter_box;        /* for the next chain that is resolved: what its shaders take for the box of the layer; w <= 0: its bounds */

    uint32_t stack_depth;
    LnvR2dStackEntry_ stack[LNV_CANVAS_MAX_STACK_DEPTH + LNV_R2D_MAX_GUARDS];
};

/* An error or warning that has been in the log. */
typedef struct LnvR2dSeen_ {
    uint32_t hash;
    uint64_t frame;
} LnvR2dSeen_;
#define LNV_R2D_SEEN_COUNT 32u

/* An item that draws what a pass drew: noted when it is recorded, because looking through thousands of items for it is slow. */
typedef struct LnvR2dPassItem_ {
    struct LnvR2dPassItem_ *next;
    uint32_t item;
    uint32_t nth;        /* of the items of the pass it is in */
} LnvR2dPassItem_;

typedef struct LnvR2dIdleTrack_ {
    uint32_t idle_frames;
    size_t frame_peak;
    size_t idle_peak;
} LnvR2dIdleTrack_;

struct LnvRender2D {
    LnvGpuDevice *device;
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvGpuCaps caps;
    uint64_t device_gen;

    /* Resolved config */
    uint32_t atlas_page_size;
    uint32_t atlas_layers_a8;
    uint32_t atlas_layers_rgba;
    uint32_t atlas_max_arrays;
    uint32_t grad_capacity;
    LnvR2dSeen_ seen[LNV_R2D_SEEN_COUNT];
    uint32_t pass_approximated_gradients;

    /* GPU resources owned by Render2D */
    LnvGpuShader vs;
    LnvGpuShader ps;
    LnvGpuShader path_vs;
    LnvGpuShader path_ps;
    LnvGpuShader custom_vs;
    LnvGpuShader yuv_vs;                /* yuv.c: these two are created on first use */
    LnvGpuShader yuv_ps;
    LnvGpuSampler smp_linear;
    LnvGpuSampler smp_nearest;
    LnvGpuTexture dummy_a8_arr;
    LnvGpuTexture dummy_rgba_arr;
    LnvGpuTexture dummy_rgba_2d;
    LnvGpuTexture dummy_r8_2d;
    LnvGpuBuffer empty_clip_buf;
    LnvGpuBuffer empty_custom_ubuf;
    LnvGpuPipeline pipelines[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    LnvGpuPipeline path_pipelines[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    LnvGpuPipeline yuv_pipelines[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_STATE_COUNT];
    LnvR2dShaderRec_ backdrop_shader;   /* created on first use */
    LnvR2dShaderRec_ glass_shader;      /* created on first use */
    LnvResult (*yuv_pipeline)(LnvRender2D *r, LnvGpuFormat fmt, LnvCanvasBlend blend, LnvGpuPipeline *out_pipe);   /* set by the first
                                           video that is recorded; programs without one are linked without yuv.c */
    struct LnvR2dFx_ *fx;               /* fx.c: created on first use */
    struct LnvR2dKept_ *kept;           /* kept.c: created on first use */
    struct LnvR2dOutput_ *output;       /* output.c: created on first use */
    void (*output_destroy)(LnvRender2D *r);
    LnvGpuShader filter_vs;    /* layer filters: created on first use */
    const LnvR2dFilterPart_ *filter_lut, *filter_outline, *filter_bloom;   /* of the first such filter that is drawn */
    LnvGpuShader filter_ps[LNV_R2D_FILTER_PS_COUNT];
    LnvGpuPipeline filter_pipelines[LNV_R2D_FILTER_PS_COUNT][LNV_R2D_TARGET_FMT_COUNT];
    LnvR2dEffectRec_ *effects; /* of LNV_FILTER_CUSTOM; as many as the program has, they are static data */
    uint32_t effect_count, effect_cap;
    bool bloom_8bit;           /* tests: as if the device could not draw into RGBA16_FLOAT */
    bool passes_apart;         /* tests: no two passes are drawn side by side */
    uint32_t textures_asked;   /* by the canvas that is finished */
    uint32_t textures_fail_from, textures_fail;   /* tests: so many of them cannot be made, from that one on */
    bool keep_at_once;         /* tests: shapes are kept, and drawn from what is kept, from the first time on */

    /* Custom fragment shader handle table (T2-R2D-02, RFC-0007 §7) */
    LnvHandleTable shaders;
    bool shaders_init;

    /* Gradient cache */
    LnvR2dRamps_ ramps[2];     /* [1]: canvases with LNV_GPU_ENCODING_EXTENDED_SRGB, created with their first gradient that needs a row */
    uint32_t grad_hash_cap;
    uint64_t pass_seq;         /* increments every lnv_render2d_begin */
    uint32_t pass_grad_used;
    bool dummy_dirty;

    /* Atlas pools (0 = A8, 1 = RGBA8), image handle table, deferred uploads & frees */
    LnvR2dAtlasPool_ atlases[2];
    LnvHandleTable images;
    bool images_init;
    LnvR2dPendingUpload_ *pending_uploads;
    uint32_t pending_upload_count;
    uint32_t pending_upload_cap;
    LnvR2dPendingFree_ *pending_frees;
    uint32_t pending_free_count;
    uint32_t pending_free_cap;
    LnvGpuTexture *pending_dedicated_destroys;
    uint32_t pending_dedicated_destroy_count;
    uint32_t pending_dedicated_destroy_cap;
    uint64_t pending_upload_bytes_for_pass;

    /* Reusable display list, path vertex & clip buffers (grow-only for steady-state zero alloc) */
    LnvArena frame_arena;
    LnvR2dPassItem_ *pass_items, **pass_items_end;   /* the items of this canvas that draw what a pass drew */
    LnvR2dDrawItem_ *items;
    uint32_t item_count;
    uint32_t item_capacity;

    LnvR2dPathVertex_ *path_verts;
    uint32_t path_vert_count;
    uint32_t path_vert_capacity;

    LnvR2dClipEntry_ *clips;
    uint32_t clip_count;       /* total clip entries recorded in current canvas */
    uint32_t clip_capacity;

    /* Render pass graph & size-bucketed offscreen layer texture pool (T2-R2D-02, RFC-0007 §6) */
    LnvR2dPass_ *passes;
    uint32_t pass_count;
    uint32_t pass_cap;
    uint32_t pass_first_run, pass_last_run;   /* list of finished passes (LnvR2dPass_::next_run), 0 = empty */
    LnvR2dLayerTex_ *layer_pool;
    uint32_t layer_pool_count;
    uint32_t layer_pool_cap;

    /* Active canvas state */
    bool canvas_open;
    struct LnvCanvas canvas;
    float light;               /* the brightest drawn into targets with LNV_GPU_ENCODING_EXTENDED_SRGB, in times white;
                                  lnv_r2d_take_light_ */
#if defined(LNV_DEBUG)
    uint64_t plain_target;     /* lnv_r2d_take_plain_ */
#endif

    /* Per-pass glyph statistics (RFC-0007 §9, T2-R2D-03) */
    uint32_t pass_glyph_hits;
    uint32_t pass_glyph_misses;
    uint32_t pass_glyph_paths;
    uint64_t glyph_lru_tick;

    /* Opaque glyph cache state (owned by glyph.c when LNV_HAS_TEXT is enabled) */
    void *glyph_cache;

    LnvRender2DStats last_stats;

    /* KI-2233: per-GPU-frame low-usage tracking for shrinking oversized reusable CPU buffers. */
    uint64_t reclaim_frame;
    LnvR2dIdleTrack_ path_vert_idle, item_idle, arena_idle;
};

/* Pure-CPU path tessellation output (allocated in arena; testable & fuzzable without GPU). */
typedef struct LnvR2dTessVert_ {
    float px, py;    /* physical pixel coordinates (relative to pass origin) */
    float dx, dy;    /* DIP coordinates (for gradient paint evaluation) */
    float cov;       /* 1.0 interior, 0.0 outer AA fringe edge */
} LnvR2dTessVert_;

typedef struct LnvR2dTessMesh_ {
    LnvR2dTessVert_ *verts;   /* triangle list: tri_count * 3 vertices */
    uint32_t tri_count;
    float min_px, min_py, max_px, max_py;
} LnvR2dTessMesh_;

/* Internal helpers shared between render2d.c, canvas.c, atlas.c and path.c */
void *lnv_r2d_alloc_zero_(const LnvAllocator *alloc, size_t size, size_t align);
/* Are colours in passes of this format stored without the curve of sRGB? */
bool lnv_r2d_is_linear_(const LnvCanvas *c, LnvGpuFormat fmt);
/* Is a texture of this format, drawn on this canvas, already in what the target stores, and not to be converted? */
bool lnv_r2d_is_stored_(const LnvCanvas *c, LnvGpuFormat target, LnvGpuFormat texture);
LnvResult lnv_r2d_fail_(LnvRender2D *r, LnvResult err, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
/* The same without a text: that of the first error is there already. */
void lnv_r2d_canvas_note_(LnvCanvas *c, LnvResult err);
/* Every push begins and ends with these, so that one that fails still has its pop. False: nothing to do. */
typedef struct LnvR2dPushMark_ {
    uint32_t depth, failed;
} LnvR2dPushMark_;
bool lnv_r2d_push_begin_(LnvCanvas *c, LnvR2dPushMark_ *out);
/* Nothing is left to pop but the guard itself. */
bool lnv_r2d_at_guard_(const LnvCanvas *c);
void lnv_r2d_push_end_(LnvCanvas *c, LnvR2dPushMark_ mark);
/* Whether this has not been in the log for the last 600 frames. Numbers in it do not count. */
bool lnv_r2d_is_news_(LnvRender2D *r, const char *text);
void lnv_r2d_canvas_fail_(LnvCanvas *c, LnvResult err, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
LnvResult lnv_r2d_grad_acquire_(LnvRender2D *r, const LnvPaint *paint, uint32_t *out_row);
#define LNV_R2D_PAINT_KIND_(paint) ((paint)->kind & ~LNV_PAINT_WIDE)
LNV_INLINE const LnvGradientStop *lnv_r2d_stop_(const LnvPaint *paint, uint32_t i)
{
    /* The first member of an LnvWideStop is an LnvGradientStop. */
    return (paint->kind & LNV_PAINT_WIDE) != 0u ? &((const LnvWideStop *)(const void *)paint->stops)[i].stop : &paint->stops[i];
}
#define LNV_R2D_PAINT_ITSELF_ UINT32_MAX
/* The colour of a paint, or of one of its stops, as the canvas stores it: sRGB-encoded, times alpha and `opacity`. LNV_PAINT_WIDE
 * counts where the target can show it. */
void lnv_r2d_paint_color_(LnvCanvas *c, const LnvPaint *paint, uint32_t stop, float opacity, float out[4]);
/* What fills a letter or a line of text that has the colour `color`. */
LnvPaint lnv_r2d_ink_(const LnvCanvas *c, LnvColor8 color);
void lnv_r2d_canvas_ink_(LnvCanvas *c, const LnvPaint *ink);   /* for the Text of src/ui */
uint16_t lnv_r2d_half_(float v);
LnvResult lnv_r2d_push_item_(LnvRender2D *r, const LnvR2dDrawItem_ *item);
/* `verts` NULL: only the room for them; the caller fills r->path_verts from *out_first on. */
LnvResult lnv_r2d_push_path_verts_(LnvRender2D *r, const LnvR2dPathVertex_ *verts, uint32_t count, uint32_t *out_first);
LnvResult lnv_r2d_push_clip_(LnvRender2D *r, const LnvR2dClipEntry_ *clip, uint32_t *out_chunk, uint32_t *out_index);
int lnv_r2d_target_format_index_(LnvGpuFormat fmt);
LnvResult lnv_r2d_pass_acquire_(LnvRender2D *r, LnvGpuFormat fmt, bool is_mask, int32_t origin_x, int32_t origin_y,
                                uint32_t w, uint32_t h, uint32_t *out_pass_idx);
/* Everything pass `pass_idx` draws is recorded. Call it once for each pass but the main one. */
void lnv_r2d_pass_complete_(LnvRender2D *r, uint32_t pass_idx);
void lnv_r2d_pass_discard_empty_(LnvRender2D *r, uint32_t pass_idx);
/* The id of the texture of a pass while the canvas is recorded: it gets one at the end (passes.c). Not a handle: those have a type in
 * their lowest 8 bits, which is not 0. */
#define LNV_R2D_PASS_TEX_(pass) (((uint64_t)(pass) << 32) | UINT64_C(0xFFFFFF00))
#define LNV_R2D_IS_PASS_TEX_(id) ((uint32_t)(id) == 0xFFFFFF00u)
#define LNV_R2D_PASS_OF_TEX_(id) ((uint32_t)((id) >> 32))
struct LnvR2dPlan_;
/* Everything is recorded: find out which passes can be drawn side by side, give all of them their textures and put these, and the places in
 * them, into the items, clips and filters. `out` lists the passes but the main one, in groups that are drawn together. */
LnvResult lnv_r2d_place_passes_(LnvRender2D *r, struct LnvR2dPlan_ *out, uint32_t *out_lost);
/* Whether `it`, recorded for pass `from`, may show in `replay` under segment `seg`. */
bool lnv_r2d_replay_shows_(const LnvRender2D *r, LnvR2dDrawItem_ *it, const LnvR2dPass_ *from, const LnvR2dPass_ *replay,
                           const LnvR2dReplaySeg_ *seg);

/* Layer filters (src/render2d/filter.c) */
/* What the canvas demands of a filter list, without reporting an error; src/ui checks property values with it. `r` may
 * be NULL: look-up textures then only have to be set. On failure *out_index is the filter, and *out_why says what is
 * wrong with it, or is NULL if the list itself is bad (too long, or NULL). */
LnvResult lnv_r2d_filter_check_(LnvRender2D *r, const LnvFilterOp *ops, uint32_t count, uint32_t *out_index,
                                const char **out_why);
LnvResult lnv_r2d_filter_validate_(LnvRender2D *r, const LnvFilterOp *ops, uint32_t count, const char *fn);
#if LNV_RENDER2D_HAS_FILTERS
/* Resolve a chain for the current transform. `*out_layer` is the area the layer must be recorded over
 * (maybe empty); `*out_chain` is NULL if no step changes anything. */
LnvResult lnv_r2d_filter_resolve_(LnvCanvas *c, const LnvFilterOp *ops, uint32_t count, const LnvMat3 *phys,
                                  bool has_bounds, LnvR2dBox_ bounds, LnvR2dBox_ clip, LnvR2dFilterChain_ **out_chain,
                                  LnvR2dBox_ *out_layer);
/* The same for a backdrop: `root` is all there is of it, and `bounds`, inside of it, the shape it is drawn into. */
LnvResult lnv_r2d_backdrop_resolve_(LnvCanvas *c, const LnvFilterOp *ops, uint32_t count, const LnvMat3 *phys,
                                    LnvR2dBox_ root, LnvR2dBox_ bounds, LnvR2dBox_ clip, LnvR2dFilterChain_ **out_chain,
                                    LnvR2dBox_ *out_area);   /* *out_chain = NULL: the filters change nothing */
/* Append the chain's passes behind `layer_pass` and say how to draw the result into the parent. */
LnvResult lnv_r2d_filter_emit_(LnvCanvas *c, const LnvR2dFilterChain_ *ch, uint32_t layer_pass, LnvR2dFilterOut_ *out);
/* The passes that, one over the other, show what is on the canvas now (canvas.c). Innermost first; the count is returned. */
uint32_t lnv_r2d_backdrop_passes_(const LnvCanvas *c, uint32_t passes[LNV_CANVAS_MAX_LAYER_DEPTH + 1u]);
/* Append a pass that shows `area` of what is visible in front of the current position: `passes`, innermost
 * first, as recorded so far. */
LnvResult lnv_r2d_backdrop_replay_(LnvCanvas *c, const uint32_t *passes, uint32_t count, LnvR2dBox_ area, uint32_t *out_pass);
/* The shader record of lnv_canvas_draw_backdrop, created on first use. */
LnvResult lnv_r2d_backdrop_shader_(LnvRender2D *r, LnvR2dShaderRec_ **out);
/* The same for lnv_canvas_draw_glass. */
LnvResult lnv_r2d_glass_shader_(LnvRender2D *r, LnvR2dShaderRec_ **out);
LnvResult lnv_r2d_filter_prepare_(LnvRender2D *r, uint64_t *upload_bytes);
void lnv_r2d_filter_draw_(LnvRender2D *r, const LnvR2dFilterDraw_ *d, LnvGpuCommandBuffer *cmd);
/* Texture `which` (0, 1) of the pass has moved: uv is now uv * (kx, ky) + (ox, oy). */
void lnv_r2d_filter_move_(LnvR2dFilterDraw_ *d, uint32_t which, float kx, float ky, float ox, float oy);
void lnv_r2d_filter_destroy_(LnvRender2D *r);
#endif
LnvR2dShaderRec_ *lnv_r2d_shader_get_(LnvRender2D *r, LnvRender2DShader shader);
void lnv_r2d_shader_release_gpu_(LnvRender2D *r, LnvR2dShaderRec_ *rec);

/* ---- Shapes with styles (fx.c, stroke.c, fill.c, mesh.c, blend.c, border.c, curves.c; RFC-0029 §5.1 to §5.3, §5.6) ---------------- */
/* A program that calls none of the functions that need this must not contain it: render2d.c and canvas.c reach it only through
 * LnvRender2D::fx, which those functions create. */

#define LNV_R2D_FX_TABLE_ROWS 1024u        /* of 4 floats: 16 KiB, StyleTable in shaders/render2d_fx.hlsli */
#define LNV_R2D_FX_PAINT_ROWS 8u
#define LNV_R2D_FX_STROKE_ROWS 4u
#define LNV_R2D_FX_MAX_RANGES (LNV_CANVAS_MAX_DASHES - 1u)   /* an odd count is used twice */
#define LNV_R2D_FX_STOP_ROWS (4u + LNV_CANVAS_MAX_GRADIENT_STOPS)
#define LNV_R2D_FX_MESH_ROWS (1u + LNV_CANVAS_MAX_MESH_SIZE * LNV_CANVAS_MAX_MESH_SIZE * 3u / 2u)   /* more than a stroke with stops */
#define LNV_R2D_FX_MAX_ROWS (LNV_R2D_FX_PAINT_ROWS + LNV_R2D_FX_MESH_ROWS)

/* A record of the table: the paint, then what the shader needs besides, then the stops of a gradient. The order of the first rows
 * is that of the FX_* constants in shaders/render2d_fx.hlsli. */
typedef struct LnvR2dFxStyle_ {
    float row[LNV_R2D_FX_MAX_ROWS][4];
    uint32_t rows;
    float stops[LNV_R2D_FX_STOP_ROWS][4];
    uint32_t stop_rows;
    uint64_t extra_tex_id;                 /* the texture of an image that is not in the atlas */
} LnvR2dFxStyle_;

typedef uint32_t LnvR2dFxShader_;
#define LNV_R2D_FX_STROKE 0u
#define LNV_R2D_FX_FILL 1u
#define LNV_R2D_FX_FILL_PATH 2u              /* a record has one vertex shader: that for paths */
#define LNV_R2D_FX_MESH 3u
#define LNV_R2D_FX_BLEND 4u
#define LNV_R2D_FX_BORDER 5u
#define LNV_R2D_FX_CURVES 6u
#define LNV_R2D_FX_WARP 7u
#define LNV_R2D_FX_SHADER_COUNT 8u

/* ---- What is kept of shapes from one frame to the next (kept.c) ------------------------------- */

#define LNV_R2D_KEPT_BYTES (8u << 20)
#define LNV_R2D_SHEETS 4u

typedef struct LnvR2dShapeKey_ {
    uint64_t a, b;
} LnvR2dShapeKey_;

typedef enum LnvR2dShapeState_ {
    LNV_R2D_SHAPE_NONE = 0,    /* the entry is free */
    LNV_R2D_SHAPE_SEEN,        /* nothing is kept yet */
    LNV_R2D_SHAPE_NEVER,       /* nor will be: it is too large, or there was no memory on the GPU */
    LNV_R2D_SHAPE_SPRITE,      /* pixels in the atlas */
    LNV_R2D_SHAPE_MESH,        /* triangles */
    LNV_R2D_SHAPE_BUFFER,      /* instances of a line (stroke.c) */
    LNV_R2D_SHAPE_FAILED       /* KI-2234: exceeded complexity limit; skip tessellation until content/transform changes */
} LnvR2dShapeState_;

typedef struct LnvR2dKeptShape_ {
    LnvR2dShapeKey_ key;
    uint64_t frame;            /* that it came in last */
    uint32_t next;             /* in its bucket, or of the free ones; + 1 */
    uint8_t state;             /* LnvR2dShapeState_ */
    uint8_t sheet;             /* SPRITE */
    uint16_t x, y, w, h;       /* SPRITE: where it is in the atlas; around it is a pixel of nothing */
    float left, top;           /* SPRITE: where it is drawn, from the whole pixels of the translation */
    uint32_t count;            /* MESH: triangles, BUFFER: instances */
    float box[4];              /* MESH, BUFFER */
    void *mem;                 /* SPRITE, MESH */
    size_t bytes;              /* of `mem` or `buffer` */
    LnvGpuBuffer buffer;       /* BUFFER */
    double total;              /* BUFFER */
} LnvR2dKeptShape_;

typedef struct LnvR2dSheet_ {
    uint64_t frame;            /* that something of it was drawn in last */
    uint32_t x, y, high;       /* where the next one goes, and how high its row is */
} LnvR2dSheet_;

typedef struct LnvR2dKept_ {
    /* Called by lnv_render2d_begin and lnv_render2d_destroy. */
    void (*begin)(LnvRender2D *r);
    void (*destroy)(LnvRender2D *r);
    LnvR2dKeptShape_ *shapes;
    uint32_t *buckets;         /* as many as entries; + 1 */
    uint32_t cap, used, unused, live;
    size_t bytes;
    uint64_t device_gen;
    uint64_t looked;           /* the last frame in which `begin` has looked at all of them; + 1 */
    bool has_page, give_up;    /* a layer of the atlas; text needs it */
    bool closed;               /* the sheet behind `sheet` is only waited for */
    uint8_t page_array;
    uint16_t page_layer;
    uint32_t sheet;
    uint64_t page_after;       /* the first frame in which a layer may be asked for again */
    LnvR2dSheet_ sheets[LNV_R2D_SHEETS];
} LnvR2dKept_;

/* No padding: it is hashed and compared as bytes. */
typedef struct LnvR2dShapeHead_ {
    float m[6];                /* the translation without its whole pixels */
    float width, miter;
    uint32_t kind, verbs, points;
} LnvR2dShapeHead_;

typedef enum LnvR2dInk_ {
    LNV_R2D_INK_FADES,         /* a gradient */
    LNV_R2D_INK_COVERS,        /* one colour that hides what is below: it makes no difference how often it is drawn */
    LNV_R2D_INK_THROUGH        /* one colour */
} LnvR2dInk_;

typedef struct LnvR2dKeep_ {
    LnvR2dKeptShape_ *shape;   /* NULL: nothing can be kept. Only until the next path */
    bool again;                /* it came in an earlier frame */
    double at[2];              /* whole pixels */
    LnvR2dShapeHead_ head;
} LnvR2dKeep_;

void lnv_r2d_key_add_(LnvR2dShapeKey_ *h, const void *data, size_t size);
/* The entry of a key if there is one. Whoever draws it sets its frame. */
LnvR2dKeptShape_ *lnv_r2d_kept_get_(LnvRender2D *r, const LnvR2dShapeKey_ *key);
/* The entry of a key, a new one if there is none. *out_before: the frame that it came in before, 0 if it is new. NULL: no memory, or too
 * many come in one frame. */
LnvR2dKeptShape_ *lnv_r2d_kept_find_(LnvRender2D *r, const LnvR2dShapeKey_ *key, uint64_t *out_before);
/* Afterwards the entry has `bytes`, and so does r->kept. */
bool lnv_r2d_kept_fits_(const LnvRender2D *r, size_t bytes);
/* True: out->shape has the pixels (SPRITE) or the triangles (MESH). */
bool lnv_r2d_kept_path_(LnvRender2D *r, const LnvPathData *path, LnvFillRule rule, const LnvStroke *stroke, LnvR2dInk_ ink, const LnvMat3 *mp,
                        LnvR2dKeep_ *out);
void lnv_r2d_kept_mesh_(const LnvR2dKeep_ *k, LnvR2dTessMesh_ *out_mesh);   /* from the whole pixels k->at */
/* Waves under text (KI-2241): LNV_R2D_WAVE_W columns of the wave of a line of text, as pixels in the atlas. Column 0 of part 0 is the pixel
 * in which the line begins, `at` / LNV_R2D_WAVE_FRACTIONS from its left edge; the middle of the wave is `down` / the same below the top of
 * row LNV_R2D_WAVE_TOP(width). `width`: of the stroke, 1 to LNV_R2D_WAVE_WIDTH_MOST pixels. NULL: there is no room for it now. */
#define LNV_R2D_WAVE_W 256
#define LNV_R2D_WAVE_FRACTIONS 32
#define LNV_R2D_WAVE_WIDTH_MOST 16
#define LNV_R2D_WAVE_TOP(width) ((int32_t)ceilf(1.5f * (width)))
#define LNV_R2D_WAVE_HIGH_MOST (3 * LNV_R2D_WAVE_WIDTH_MOST + 1) /* 2 * LNV_R2D_WAVE_TOP(the widest) + 1 */
const LnvR2dKeptShape_ *lnv_r2d_kept_wave_(LnvRender2D *r, float width, int32_t part, uint32_t at, uint32_t down);
/* LnvCanvas::waves */
bool lnv_r2d_wave_strips_(LnvCanvas *canvas, const LnvRect *r, double line_left, float width, const LnvPaint *paint);
/* `w` columns of a SPRITE from column `from` on, with its left upper corner at a whole pixel. */
void lnv_r2d_emit_sprite_(LnvCanvas *c, const LnvR2dKeptShape_ *e, float x, float y, uint32_t from, uint32_t w, const LnvPaint *paint);
/* lnv_canvas_fill_path. `triangles`: also a small one, for a caller that changes what has been recorded. */
void lnv_r2d_fill_path_(LnvCanvas *c, const LnvPathData *path, LnvFillRule rule, const LnvPaint *paint, bool triangles);
/* Keeps the path if it came in an earlier frame. True: draw what is kept now, it has pixels. False: draw the mesh, kept or not. */
bool lnv_r2d_keep_path_(LnvRender2D *r, LnvR2dKeep_ *k, const LnvPathData *path, const LnvR2dTessMesh_ *mesh);
void lnv_r2d_keep_failed_(LnvRender2D *r, LnvR2dKeep_ *k);

typedef struct LnvR2dFx_ {
    /* Called by lnv_render2d_begin and lnv_render2d_destroy. */
    void (*begin)(LnvRender2D *r);
    void (*destroy)(LnvRender2D *r);
    /* Called while drawing, with the pipeline set: bind the table of the item, and draw it if it is a RUN. */
    void (*bind)(LnvGpuCommandBuffer *cmd, const LnvR2dDrawItem_ *item);
    LnvR2dShaderRec_ shaders[LNV_R2D_FX_SHADER_COUNT];
    /* The table that is being filled, and the record that was written last: lines often have the same style. */
    LnvGpuTransient table;
    uint64_t table_seq;                    /* LnvRender2D::pass_seq that it belongs to */
    uint32_t table_rows;
    uint32_t last_at, last_rows;
    float last[LNV_R2D_FX_MAX_ROWS][4];
} LnvR2dFx_;

/* Everything below reports its errors on the canvas and then returns NULL or false. */
bool lnv_r2d_check_shape_(LnvCanvas *c, const LnvCanvasShape *shape, const char *fn);
LnvR2dFx_ *lnv_r2d_fx_(LnvCanvas *c, const char *fn);
/* `found` and `sd` are what the function of the generated header returned and wrote. */
LnvR2dShaderRec_ *lnv_r2d_fx_shader_(LnvCanvas *c, LnvR2dFxShader_ which, bool found, const LnvGpuShaderDesc *sd,
                                     const char *debug_name, const char *fn);
/* The vertex shader of `rec`, if it has one of its own. */
bool lnv_r2d_fx_vertex_shader_(LnvCanvas *c, LnvR2dShaderRec_ *rec, bool found, const LnvGpuShaderDesc *sd, const char *fn);
/* Also false without an error if there is nothing to draw. */
bool lnv_r2d_fx_paint_(LnvCanvas *c, const LnvCanvasPaint *paint, const char *fn, LnvR2dFxStyle_ *out);
/* The paint as an LnvPaint, if the shaders that every program has can draw it, or NULL. */
const LnvPaint *lnv_r2d_fx_plain_paint_(const LnvCanvasPaint *paint);
/* Put the record into a table. Afterwards io_item->fx says which one, *out_index where. NULL: the table of the item begins with the
 * record, for geometry that is kept and cannot say where it is. */
bool lnv_r2d_fx_style_(LnvCanvas *c, const LnvR2dFxStyle_ *style, const char *fn, LnvR2dDrawItem_ *io_item, uint32_t *out_index);
/* Premultiplied, with the opacity. */
void lnv_r2d_fx_color_(LnvColor8 col, float opacity, float out[4]);
/* Fill in what every item needs and record it. */
void lnv_r2d_fx_push_(LnvCanvas *c, LnvR2dDrawItem_ *item, const char *fn);

/* From canvas.c, for the files above. */
bool lnv_r2d_check_paint_(LnvCanvas *c, const LnvPaint *paint, const char *fn);
bool lnv_r2d_check_stroke_(LnvCanvas *c, const LnvStroke *stroke, const char *fn);
bool lnv_r2d_check_path_(LnvCanvas *c, const LnvPathData *path, const char *fn);
LnvCornerRadii lnv_r2d_clamp_radii_(LnvCornerRadii radii, float w, float h);
void lnv_r2d_aa_margin_(const float xform_m[4], float pad_px, float *out_mx, float *out_my);
LnvGpuBlendState lnv_r2d_blend_state_(LnvCanvasBlend blend);   /* render2d.c */

/* Path tessellation (src/render2d/path.c) */
#define LNV_R2D_MAX_PATH_TRIS 2097152u   /* of one path */
LnvResult lnv_r2d_path_tessellate_fill_(LnvArena *arena, const LnvPathData *path, LnvFillRule rule,
                                        const LnvMat3 *phys_from_dip, bool emit_aa_fringe,
                                        LnvR2dTessMesh_ *out_mesh);
/* With smooth edges, for just this place: `phys_from_dip` maps to whole pixels of the target, and the mesh must not be moved. Small and thin
 * shapes are exact then. */
LnvResult lnv_r2d_path_fill_here_(LnvArena *arena, const LnvPathData *path, LnvFillRule rule, const LnvMat3 *phys_from_dip, LnvR2dTessMesh_ *out_mesh);
LnvResult lnv_r2d_path_tessellate_stroke_(LnvArena *arena, const LnvPathData *path, const LnvStroke *stroke,
                                          const LnvMat3 *phys_from_dip, bool emit_aa_fringe,
                                          LnvR2dTessMesh_ *out_mesh);

/* The straight pieces of a path, in DIP. `tol_px`: how far they may be from a curve, in physical pixels. */
typedef struct LnvR2dFlatContour_ {
    uint32_t first, count;
    bool closed;
} LnvR2dFlatContour_;

typedef struct LnvR2dFlatPath_ {
    double (*points)[2];
    LnvR2dFlatContour_ *contours;
    uint32_t point_count, contour_count;
} LnvR2dFlatPath_;

LnvResult lnv_r2d_path_flatten_(LnvArena *arena, const LnvPathData *path, const LnvMat3 *phys_from_dip, double tol_px,
                                LnvR2dFlatPath_ *out);
LnvResult lnv_r2d_path_flatten_simplified_(LnvArena *arena, const LnvPathData *path, const LnvMat3 *phys_from_dip, double tol_px,
                                           LnvR2dFlatPath_ *out);

/* Atlas & image lifecycle hooks called by render2d.c / canvas.c / glyph.c */
LnvResult lnv_r2d_atlas_init_(LnvRender2D *r);
void lnv_r2d_atlas_destroy_(LnvRender2D *r);
void lnv_r2d_atlas_reclaim_retired_(LnvRender2D *r);
void lnv_r2d_atlas_flush_dedicated_destroys_(LnvRender2D *r);
LnvResult lnv_r2d_atlas_on_recovery_(LnvRender2D *r, uint64_t new_gen);
/* `shapes`: only what lnv_r2d_atlas_send_shape_ has left. */
LnvResult lnv_r2d_atlas_flush_uploads_(LnvRender2D *r, bool shapes, uint64_t *out_upload_bytes);
/* A layer of the A8 atlas for kept.c, which looks after it alone. False if there is none to spare. */
bool lnv_r2d_atlas_take_page_(LnvRender2D *r, uint8_t *out_arr, uint16_t *out_layer);
void lnv_r2d_atlas_give_page_(LnvRender2D *r, uint8_t arr, uint16_t layer);
/* Takes `pixels`, which r->alloc has allocated with an alignment of 16, also when it fails. They are sent at the end of the canvas. */
LnvResult lnv_r2d_atlas_send_shape_(LnvRender2D *r, uint8_t arr, uint16_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t *pixels, size_t bytes);
LnvResult lnv_r2d_atlas_alloc_glyph_slot_(LnvRender2D *r, uint32_t fmt_idx, uint16_t rw, uint16_t rh,
                                          uint8_t *out_arr, uint16_t *out_layer,
                                          uint16_t *out_x, uint16_t *out_y, uint32_t *out_gen,
                                          bool *out_evicted, uint8_t *out_ev_arr, uint16_t *out_ev_layer);
void lnv_r2d_atlas_touch_glyph_page_(LnvRender2D *r, uint32_t fmt_idx, uint8_t arr_idx, uint16_t layer_idx);
void lnv_r2d_atlas_write_glyph_pixels_(LnvRender2D *r, uint32_t fmt_idx, uint8_t arr_idx, uint16_t layer_idx,
                                       uint16_t slot_x, uint16_t slot_y,
                                       uint32_t glyph_w, uint32_t glyph_h,
                                       const uint8_t *pixels, uint32_t pitch);
LnvResult lnv_r2d_atlas_flush_glyph_pages_(LnvRender2D *r, uint64_t *out_upload_bytes);
LnvR2dImageRec_ *lnv_r2d_image_get_(LnvRender2D *r, LnvRender2DImage image);

/* Canvas internal emitters shared with glyph.c (T2-R2D-03, T2-TEXT-02) */
bool lnv_r2d_canvas_usable_(LnvCanvas *c);
bool lnv_r2d_canvas_is_axis_aligned_positive_(const LnvMat3 *m);
bool lnv_r2d_is_axis_aligned_any_(const LnvMat3 *m);
bool lnv_r2d_canvas_push_clip_or_box_(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii);
/* Whether something in `rect` can be seen: false if it is outside of the clip, which is taken as the box around it. */
bool lnv_r2d_canvas_shows_(const LnvCanvas *c, LnvRect rect);
struct LnvTextLayout;
/* lnv_canvas_draw_text_decorations for one that moves each line by itself; `line_dx` NULL: none of them. */
void lnv_r2d_draw_text_decorations_(LnvCanvas *canvas, const struct LnvTextLayout *layout, LnvVec2 origin, LnvColor8 color,
                                    float (*line_dx)(const void *user, uint32_t line), const void *user);
LnvMat3 lnv_r2d_canvas_phys_transform_(const LnvCanvas *c);
void lnv_r2d_canvas_emit_glyph_quad_phys_(LnvCanvas *c, float px, float py, float pw, float ph,
                                          float u0, float v0, float u1, float v1,
                                          uint8_t array_idx, uint16_t layer_idx, bool is_rgba, LnvColor8 color);
void lnv_r2d_canvas_emit_glyph_quad_dip_(LnvCanvas *c, LnvRect dst_dip,
                                         float u0, float v0, float u1, float v1,
                                         uint8_t array_idx, uint16_t layer_idx, bool is_rgba, LnvColor8 color);
void lnv_r2d_canvas_emit_glyph_mesh_(LnvCanvas *c, const LnvR2dTessMesh_ *mesh,
                                     float offset_px_x, float offset_px_y, LnvColor8 color);
extern uint32_t lnv_r2d_part_for_test_;

#if defined(LNV_HAS_TEXT)
struct LnvTextDecorationRect;
void lnv_r2d_glyph_destroy_(LnvRender2D *r);
void lnv_r2d_glyph_on_recovery_(LnvRender2D *r);
void lnv_r2d_glyph_cache_evict_page_(LnvRender2D *r, uint32_t fmt_idx, uint8_t ev_arr, uint16_t ev_layer);
size_t lnv_r2d_glyph_mesh_cache_bytes_(const LnvRender2D *r);
uint32_t lnv_r2d_glyph_mesh_bad_count_(const LnvRender2D *r);
/* One line, whole or a part, in `r`. `line_left`: where the line of text begins, from there dashes and waves are counted. `min_h`: of a
 * pixel, in DIP. */
void lnv_r2d_draw_decoration_one_(LnvCanvas *canvas, const struct LnvTextDecorationRect *dec, LnvRect r, double line_left, LnvColor8 color,
                                  float min_h);
struct LnvTextEngine;
/* False, with the error recorded, if this canvas cannot draw `layout` there. */
bool lnv_r2d_check_text_layout_(LnvCanvas *canvas, const struct LnvTextLayout *layout, LnvVec2 origin, const char *fn_name,
                                struct LnvTextEngine **out_engine);
#endif

#endif /* LUNIVECT_RENDER2D_INTERNAL_H */
