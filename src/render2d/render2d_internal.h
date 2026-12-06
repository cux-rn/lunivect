/*
 * Lunivect Render2D - internal structures and declarations.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_INTERNAL_H
#define LUNIVECT_RENDER2D_INTERNAL_H

#include "lunivect/core/memory.h"
#include "lunivect/render2d.h"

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
#define LNV_R2D_CLIPS_PER_CHUNK 255u   /* indices 1..255 valid; 0 = no analytical clip */
#define LNV_R2D_CLIP_BUF_BYTES 16384u  /* 256 * 64 bytes */
#define LNV_R2D_BLEND_COUNT 4u
#define LNV_R2D_TARGET_FMT_COUNT 5u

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

/* 64-byte analytical clip entry matching ClipTable (4 x float4). */
typedef struct LnvR2dClipEntry_ {
    float inv_xform[4];
    float inv_trans_hs[4];
    float radii[4];
    float meta[4];
} LnvR2dClipEntry_;

/* 32-byte FrameParams matching cbuffer FrameParams (b0). */
typedef struct LnvR2dFrameParams_ {
    float viewport_inv[4];
    float target_info[4];
} LnvR2dFrameParams_;

/* Display list item recorded by LnvCanvas and batched by lnv_render2d_end. */
typedef struct LnvR2dDrawItem_ {
    LnvR2dInstance_ inst;
    uint32_t blend;
    uint32_t scissor[4];       /* x, y, w, h in active pass physical pixels */
    uint32_t clip_chunk;       /* which 255-entry ClipTable chunk this instance references */
    uint32_t pass_idx;         /* 0 = main target; >0 = offscreen layer / clip-mask pass */
    uint64_t extra_tex_id;     /* 0 = dummy_rgba_2d; else LnvGpuTexture.id */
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

/* Recorded render pass node (pass 0 = main target; passes 1..N = offscreen layers/masks). */
typedef struct LnvR2dPass_ {
    LnvGpuTexture tex;
    LnvGpuFormat format;
    uint32_t origin_x;         /* physical origin relative to main canvas (0, 0) */
    uint32_t origin_y;
    uint32_t width;            /* active region width in physical pixels */
    uint32_t height;           /* active region height in physical pixels */
    uint32_t tex_w;            /* pooled texture width (>= width) */
    uint32_t tex_h;            /* pooled texture height (>= height) */
    uint32_t depth;            /* 0 = main pass; 1..LNV_CANVAS_MAX_LAYER_DEPTH */
    uint32_t pool_slot;        /* index into r->layer_pool (UINT32_MAX for pass 0) */
    uint32_t item_count;       /* draw items emitted into this pass */
    bool active;               /* false if discarded because item_count == 0 */
} LnvR2dPass_;

/* Cached gradient ramp row. */
typedef struct LnvR2dGradEntry_ {
    uint64_t hash;
    uint64_t last_pass_seq;
    uint32_t spread;
    uint32_t stop_count;
    LnvGradientStop stops[LNV_CANVAS_MAX_GRADIENT_STOPS];
    bool occupied;
} LnvR2dGradEntry_;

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
    bool initialized;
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

typedef struct LnvR2dImageRec_ {
    uint32_t width, height;
    LnvRender2DImageFormat format;
    bool dedicated;
    LnvGpuTexture dedicated_tex;
    uint8_t array_idx;
    uint16_t layer_idx;
    uint16_t atlas_x, atlas_y;   /* top-left of (w+2) x (h+2) slot including 1-px border */
    uint64_t last_used_frame;
    char debug_name[LNV_GPU_DEBUG_NAME_MAX];
} LnvR2dImageRec_;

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
        } analytical;
        struct {
            uint32_t prev_pass;
            uint32_t prev_origin_x;
            uint32_t prev_origin_y;
            uint32_t prev_pass_w;
            uint32_t prev_pass_h;
            uint32_t prev_scissor[4];
            bool prev_scissor_empty;
            uint32_t prev_clip_chunk;
            uint32_t prev_clip_index;
            bool prev_has_analytical;
            float prev_opacity;
            LnvCanvasBlend prev_blend;
            uint32_t child_pass;         /* UINT32_MAX if culled/empty */
            uint32_t parent_local_x;     /* child rect origin in parent pass pixels */
            uint32_t parent_local_y;
            float composite_opacity;
            LnvCanvasBlend composite_blend;
        } layer;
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

    LnvResult error;

    /* Active pass state (pass 0 = main target; >0 = offscreen layer / clip-mask pass) */
    uint32_t current_pass;
    uint32_t pass_origin_x;
    uint32_t pass_origin_y;
    uint32_t pass_w;
    uint32_t pass_h;
    uint32_t layer_depth;

    /* Current drawing state */
    LnvMat3 transform;
    uint32_t scissor[4];
    bool scissor_empty;
    uint32_t clip_chunk;
    uint32_t clip_index;       /* 0 = none; 1..255 = active entry within clip_chunk */
    bool has_analytical_clip;
    float opacity;
    LnvCanvasBlend blend;
    bool snapping;

    uint32_t stack_depth;
    LnvR2dStackEntry_ stack[LNV_CANVAS_MAX_STACK_DEPTH];
};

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

    /* GPU resources owned by Render2D */
    LnvGpuShader vs;
    LnvGpuShader ps;
    LnvGpuSampler smp_linear;
    LnvGpuSampler smp_nearest;
    LnvGpuTexture ramp_tex;
    LnvGpuTexture dummy_a8_arr;
    LnvGpuTexture dummy_rgba_arr;
    LnvGpuTexture dummy_rgba_2d;
    LnvGpuBuffer empty_clip_buf;
    LnvGpuPipeline pipelines[LNV_R2D_TARGET_FMT_COUNT][LNV_R2D_BLEND_COUNT];

    /* Gradient cache */
    LnvR2dGradEntry_ *grad_entries;
    uint32_t *grad_hash_slots; /* power-of-two open-addressing index (>= 2 * grad_capacity) */
    uint32_t grad_hash_cap;
    uint32_t grad_used_slots;
    uint8_t *ramp_pixels;      /* grad_capacity * 256 * 4 bytes */
    uint32_t grad_dirty_lo;
    uint32_t grad_dirty_hi;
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
    uint64_t pending_upload_bytes_for_pass;

    /* Reusable display list & analytical clip buffers (grow-only for steady-state zero alloc) */
    LnvArena frame_arena;
    LnvR2dDrawItem_ *items;
    uint32_t item_count;
    uint32_t item_capacity;

    LnvR2dClipEntry_ *clips;
    uint32_t clip_count;       /* total analytical clips recorded in current canvas */
    uint32_t clip_capacity;

    /* Render pass graph & size-bucketed offscreen layer texture pool (T2-R2D-02, RFC-0007 §6) */
    LnvR2dPass_ *passes;
    uint32_t pass_count;
    uint32_t pass_cap;
    LnvR2dLayerTex_ *layer_pool;
    uint32_t layer_pool_count;
    uint32_t layer_pool_cap;

    /* Active canvas state */
    bool canvas_open;
    struct LnvCanvas canvas;

    LnvRender2DStats last_stats;
};

/* Internal helpers shared between render2d.c, canvas.c and atlas.c */
void *lnv_r2d_alloc_zero_(const LnvAllocator *alloc, size_t size, size_t align);
bool lnv_r2d_target_is_linear_(LnvGpuFormat fmt);
LnvResult lnv_r2d_fail_(LnvRender2D *r, LnvResult err, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
void lnv_r2d_canvas_fail_(LnvCanvas *c, LnvResult err, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
LnvResult lnv_r2d_grad_acquire_(LnvRender2D *r, const LnvPaint *paint, uint32_t *out_row);
LnvResult lnv_r2d_push_item_(LnvRender2D *r, const LnvR2dDrawItem_ *item);
LnvResult lnv_r2d_push_clip_(LnvRender2D *r, const LnvR2dClipEntry_ *clip, uint32_t *out_chunk, uint32_t *out_index);
LnvResult lnv_r2d_pass_acquire_(LnvRender2D *r, LnvGpuFormat fmt, uint32_t depth, uint32_t origin_x,
                                uint32_t origin_y, uint32_t w, uint32_t h, uint32_t *out_pass_idx);
void lnv_r2d_pass_discard_empty_(LnvRender2D *r, uint32_t pass_idx);

/* Atlas & image lifecycle hooks called by render2d.c / canvas.c */
LnvResult lnv_r2d_atlas_init_(LnvRender2D *r);
void lnv_r2d_atlas_destroy_(LnvRender2D *r);
void lnv_r2d_atlas_reclaim_retired_(LnvRender2D *r);
LnvResult lnv_r2d_atlas_on_recovery_(LnvRender2D *r, uint64_t new_gen);
LnvResult lnv_r2d_atlas_flush_uploads_(LnvRender2D *r, uint64_t *out_upload_bytes);
LnvR2dImageRec_ *lnv_r2d_image_get_(LnvRender2D *r, LnvRender2DImage image);

#endif /* LUNIVECT_RENDER2D_INTERNAL_H */
