/*
 * Lunivect GPU - OpenGL ES 3.0 / Desktop OpenGL 3.3 Core shared compatibility backend (ADR-0020).
 * SPDX-License-Identifier: MIT
 *
 * T7-GPU-01 Part 1 (3a): context creation, strict version/limit validation, caps and format_features,
 * buffers, upload/readback, textures (2D / 2D_ARRAY / CUBE / MSAA), samplers, render-pass clears,
 * buffer/texture copies, and per-frame glFenceSync completion tracking.
 */
#include "../common/gpu_internal.h"
#include "lunivect/gpu_gles3.h"
#include "gles3_gl_defs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LNV_GLES3_SYNC_RING 8u
#define LNV_GLES3_MAX_COMBINED_SAMPLERS 32u
#define LNV_GLES3_MAX_UBO_BINDINGS 16u

typedef struct Gles3Fmt_ {
    LnvGLenum internal_fmt;
    LnvGLenum pixel_fmt;
    LnvGLenum pixel_type;
    uint32_t bpp;
    uint32_t channels;
    uint32_t comp_bytes;
    bool is_int;
    bool is_depth;
    bool has_stencil;
} Gles3Fmt_;

typedef struct Gles3Buffer_ {
    LnvGLuint id;
    LnvGLenum target;
    uint64_t size;
    LnvGpuBufferUsage usage;
    LnvGpuMemory memory;
    unsigned char *cpu_upload; /* non-NULL for per-frame upload buffers */
} Gles3Buffer_;

typedef struct Gles3Swapchain_ Gles3Swapchain_;

typedef struct Gles3Texture_ {
    LnvGLuint id;
    LnvGLenum target;          /* GL_TEXTURE_2D / 2D_ARRAY / CUBE_MAP, or GL_RENDERBUFFER for MSAA */
    bool is_rbo;
    bool is_default_fb;        /* true for swapchain backbuffer (FBO 0) */
    bool is_imported;          /* true for host-owned texture or FBO (never deleted by Lunivect) */
    bool is_host_fbo;          /* true for host-owned FBO wrapper (color-only, write-only) */
    bool y_up;                 /* true for GL bottom-left origin; false for top-down */
    Gles3Swapchain_ *swapchain;
    LnvGpuTextureDesc desc;
    Gles3Fmt_ fmt;
} Gles3Texture_;

struct Gles3Swapchain_ {
    void *plat_sc;
    LnvGpuFormat format;
    uint32_t width;
    uint32_t height;
    Gles3Texture_ back_tex;
    /* Lazy offscreen backing texture used when a pass targets this swapchain with depth, MRT, or MSAA resolve. */
    LnvGLuint backing_tex;
    uint32_t backing_w;
    uint32_t backing_h;
    bool has_backing_content;
    bool drew_direct_this_frame;
    Gles3Swapchain_ *next;
};

typedef struct Gles3Sampler_ {
    LnvGLuint id;
} Gles3Sampler_;

typedef struct Gles3Shader_ {
    LnvGLuint id;
    LnvGpuShaderStage stage;
    uint32_t binding_count;
    LnvGpuBindingDecl bindings[LNV_GPU_MAX_SHADER_BINDINGS];
} Gles3Shader_;

typedef struct Gles3UboBinding_ {
    uint8_t group;
    uint8_t binding;
    uint8_t gl_point;
} Gles3UboBinding_;

typedef struct Gles3CombinedSampler_ {
    uint8_t tex_group;
    uint8_t tex_binding;
    uint8_t smp_group;
    uint8_t smp_binding;
    bool has_sampler;
    uint8_t unit;
} Gles3CombinedSampler_;

typedef struct Gles3Pipeline_ {
    LnvGLuint program;
    LnvGLint ndc_fix_loc;
    LnvGpuTopology topology;
    LnvGpuCullMode cull_mode;
    LnvGpuFrontFace front_face;
    uint32_t color_count;
    LnvGpuColorTarget color_targets[LNV_GPU_MAX_COLOR_TARGETS];
    bool has_depth;
    LnvGpuDepthStencilState depth_stencil;
    uint32_t vb_count;
    LnvGpuVertexBufferLayout vb_layouts[LNV_GPU_MAX_VERTEX_BUFFERS];
    uint32_t attr_count;
    LnvGpuVertexAttribute attrs[LNV_GPU_MAX_VERTEX_ATTRIBUTES];
    uint32_t ubo_count;
    Gles3UboBinding_ ubos[LNV_GLES3_MAX_UBO_BINDINGS];
    uint32_t sampler_count;
    Gles3CombinedSampler_ samplers[LNV_GLES3_MAX_COMBINED_SAMPLERS];
} Gles3Pipeline_;

typedef struct Gles3SyncSlot_ {
    uint64_t frame;
    LnvGLsync sync;
} Gles3SyncSlot_;

typedef struct Gles3TimeSlot_ {
    uint64_t frame;               /* 0 = nothing to be read */
    LnvGLuint query[2];           /* at the beginning, at the end */
    bool disjoint;                /* the clock of the GPU was not steady meanwhile */
} Gles3TimeSlot_;

typedef struct Gles3BoundSlot_ {
    bool set;
    LnvGpuBindingKind kind;
    LnvGpuNative object;
    uint64_t offset;
    uint64_t range;
} Gles3BoundSlot_;

typedef struct Gles3AttribCache_ {
    bool valid;
    bool enabled;
    bool is_int;
    LnvGLuint buf_id;
    LnvGLint comps;
    LnvGLenum type;
    LnvGLboolean norm;
    LnvGLsizei stride;
    uint64_t byte_off;
    LnvGLuint divisor;
} Gles3AttribCache_;

typedef struct Gles3UboCache_ {
    bool valid;
    LnvGLuint buf_id;
    LnvGLintptr offset;
    LnvGLsizeiptr range;
} Gles3UboCache_;

typedef struct Gles3TexUnitCache_ {
    bool tex_valid;
    LnvGLenum target;
    LnvGLuint tex_id;
    bool smp_valid;
    LnvGLuint smp_id;
} Gles3TexUnitCache_;

typedef struct Gles3StateCache_ {
    bool prog_valid;
    LnvGLuint prog;
    bool vao_valid;
    LnvGLuint vao;
    bool array_buf_valid;
    LnvGLuint array_buf;
    bool elem_buf_valid;
    LnvGLuint elem_buf;
    bool attrib_mask_valid;
    Gles3AttribCache_ attribs[16];
    Gles3UboCache_ ubos[LNV_GLES3_MAX_UBO_BINDINGS];
    bool active_tex_valid;
    uint32_t active_tex;
    Gles3TexUnitCache_ units[LNV_GLES3_MAX_COMBINED_SAMPLERS];
    bool blend_valid;
    bool blend_enabled;
    LnvGLenum src_rgb, dst_rgb, src_a, dst_a, eq_rgb, eq_a;
    bool color_mask_valid;
    LnvGLboolean cm_r, cm_g, cm_b, cm_a;
    bool depth_valid;
    bool depth_test;
    LnvGLenum depth_func;
    bool poly_off_valid;
    bool poly_off_enabled;
    LnvGLfloat poly_off_factor, poly_off_units;
    bool depth_mask_valid;
    LnvGLboolean depth_mask;
    bool stencil_valid;
    bool stencil_test;
    LnvGLenum st_f_func, st_b_func;
    LnvGLint st_f_ref, st_b_ref;
    LnvGLuint st_f_rmask, st_b_rmask;
    LnvGLenum st_f_fail, st_f_dpfail, st_f_dppass;
    LnvGLenum st_b_fail, st_b_dpfail, st_b_dppass;
    LnvGLuint st_wmask;
    bool cull_valid;
    bool cull_enabled;
    LnvGLenum cull_mode;
    bool front_face_valid;
    LnvGLenum front_face;
    bool scissor_test_valid;
    bool scissor_enabled;
    bool scissor_box_valid;
    LnvGLint sx, sy;
    LnvGLsizei sw, sh;
    bool viewport_valid;
    LnvGLint vx, vy;
    LnvGLsizei vw, vh;
    bool depth_range_valid;
    LnvGLfloat dr_near, dr_far;
    bool ndc_fix_valid;
    LnvGLuint ndc_fix_prog;
    LnvGLfloat ndc_fix[4];
} Gles3StateCache_;

typedef struct Gles3SavedTexUnit_ {
    LnvGLint tex_2d;
    LnvGLint tex_2d_array;
    LnvGLint tex_cube;
    LnvGLint tex_cube_array;
    LnvGLint sampler;
} Gles3SavedTexUnit_;

typedef struct Gles3SavedUboSlot_ {
    LnvGLint buf;
    LnvGLint64 start;
    LnvGLint64 size;
} Gles3SavedUboSlot_;

typedef struct Gles3SavedGlState_ {
    bool active;
    bool is_execute;
    LnvGLint vao;
    LnvGLint program;
    LnvGLint draw_fbo;
    LnvGLint read_fbo;
    LnvGLint array_buf;
    LnvGLint elem_buf;
    LnvGLint pack_buf;
    LnvGLint unpack_buf;
    LnvGLint copy_read_buf;
    LnvGLint copy_write_buf;
    LnvGLint ubo_buf;

    LnvGLint viewport[4];
    LnvGLfloat depth_range[2];
    LnvGLboolean scissor_test;
    LnvGLint scissor_box[4];
    LnvGLboolean blend;
    LnvGLint blend_src_rgb;
    LnvGLint blend_dst_rgb;
    LnvGLint blend_src_a;
    LnvGLint blend_dst_a;
    LnvGLint blend_eq_rgb;
    LnvGLint blend_eq_a;
    LnvGLfloat blend_color[4];
    LnvGLboolean color_mask[4];
    bool has_ind_blend;
    uint32_t ind_blend_count;
    LnvGLboolean ind_blend_en[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLboolean ind_cmask[LNV_GPU_MAX_COLOR_TARGETS][4];
    LnvGLint ind_src_rgb[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLint ind_dst_rgb[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLint ind_src_a[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLint ind_dst_a[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLint ind_eq_rgb[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLint ind_eq_a[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLboolean cull_face;
    LnvGLint cull_mode;
    LnvGLint front_face;
    LnvGLboolean depth_test;
    LnvGLint depth_func;
    LnvGLboolean depth_mask;
    LnvGLboolean poly_offset_fill;
    LnvGLfloat poly_offset_factor;
    LnvGLfloat poly_offset_units;
    LnvGLboolean stencil_test;
    LnvGLint st_f_func, st_f_ref, st_f_rmask, st_f_fail, st_f_dpfail, st_f_dppass, st_f_wmask;
    LnvGLint st_b_func, st_b_ref, st_b_rmask, st_b_fail, st_b_dpfail, st_b_dppass, st_b_wmask;
    LnvGLboolean fb_srgb;
    LnvGLboolean cube_seamless;
    LnvGLboolean dither;
    bool has_clip_control;
    LnvGLint clip_origin;
    LnvGLint clip_depth_mode;

    LnvGLint active_texture;
    uint32_t saved_tex_mask;
    Gles3SavedTexUnit_ tex_units[LNV_GLES3_MAX_COMBINED_SAMPLERS];
    uint32_t saved_ubo_mask;
    Gles3SavedUboSlot_ ubos[LNV_GLES3_MAX_UBO_BINDINGS];

    LnvGLint pack_align, pack_row_len, pack_skip_rows, pack_skip_pixels;
    LnvGLint unpack_align, unpack_row_len, unpack_skip_rows, unpack_skip_pixels;
    LnvGLint unpack_skip_images, unpack_image_height;
} Gles3SavedGlState_;

typedef struct Gles3Device_ {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvGpuDevice *owner_dev;
    uint32_t create_flags;
    LnvNativeSurfaceKind compat_kind;
    void *compat_display;
    bool is_embedded;
    bool assume_dirty;
    bool is_lost;
    bool in_restore;
    LnvGpuGles3GetProcAddress embed_get_proc;
    void *embed_get_proc_user;
    Gles3SavedGlState_ *active_saved_state;
    LnvGlPlatformCtx_ *plat_ctx;
    LnvGlProcs_ gl;
    LnvGlProbe_ probe;
    LnvGpuCaps caps;
    LnvGpuFormatFeatures fmt_features[LNV_GPU_FORMAT_COUNT_];

    LnvGLuint draw_fbo;
    LnvGLuint read_fbo;
    LnvGLuint default_vao;
    LnvGLuint dummy_fs;        /* empty fragment shader for depth-only pipelines on ES 3.0 */

    uint64_t completed_frame;
    Gles3SyncSlot_ syncs[LNV_GLES3_SYNC_RING];
    Gles3TimeSlot_ times[LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    Gles3TimeSlot_ *time_open;    /* of the frame that has begun and not ended */
    Gles3Swapchain_ *sc_list_head;

    /* Active render-pass state */
    bool in_pass;
    bool pass_is_default_fb;
    bool pass_is_host_fbo;
    bool pass_y_up;
    Gles3Swapchain_ *pass_swapchain;
    uint32_t pass_width;
    uint32_t pass_height;
    uint32_t pass_actual_w;
    uint32_t pass_actual_h;
    uint32_t pass_color_count;
    LnvGpuPassAttachment pass_attachments[LNV_GPU_MAX_COLOR_TARGETS];
    bool pass_has_depth;
    bool pass_depth_has_stencil;
    bool pass_depth_read_only;
    LnvGpuStoreOp pass_depth_store;
    LnvGpuStoreOp pass_stencil_store;

    /* Per-pass draw state (reset on BEGIN_PASS) */
    const Gles3Pipeline_ *cur_pipe;
    uint32_t stencil_ref;
    uint32_t enabled_attrib_mask;
    const Gles3Buffer_ *vb_bufs[LNV_GPU_MAX_VERTEX_BUFFERS];
    uint64_t vb_offsets[LNV_GPU_MAX_VERTEX_BUFFERS];
    const Gles3Buffer_ *ib_buf;
    uint64_t ib_offset;
    LnvGpuIndexFormat ib_format;
    Gles3BoundSlot_ groups[LNV_GPU_MAX_BIND_GROUPS][LNV_GPU_MAX_BINDINGS_PER_GROUP];

    /* GL state mirror cache (invalidated on context loss/switch & embedded entry). */
    Gles3StateCache_ scache;
    LnvGles3CacheStats_ cache_stats;

    /* Internal test-only switches & hooks. */
    bool force_make_current_fail_for_test;
    bool force_no_base_vertex_for_test;
    bool disable_cache_for_test;
    LnvGles3InvalidateFbHook_ inv_fb_hook_for_test;
    void *inv_fb_user_for_test;
    unsigned char *capture_dst_for_test;
    uint32_t capture_w_for_test;
    uint32_t capture_h_for_test;
} Gles3Device_;

/* ==== Format mapping & honest capability probing (ADR-0020 §5) ================================ */

static bool gles3_map_format_(const LnvGlProbe_ *pr, LnvGpuFormat f, Gles3Fmt_ *out)
{
    memset(out, 0, sizeof(*out));
    switch (f) {
    case LNV_GPU_FORMAT_R8_UNORM:
        out->internal_fmt = LNV_GL_R8; out->pixel_fmt = LNV_GL_RED; out->pixel_type = LNV_GL_UNSIGNED_BYTE;
        out->bpp = 1u; out->channels = 1u; out->comp_bytes = 1u; return true;
    case LNV_GPU_FORMAT_RG8_UNORM:
        out->internal_fmt = LNV_GL_RG8; out->pixel_fmt = LNV_GL_RG; out->pixel_type = LNV_GL_UNSIGNED_BYTE;
        out->bpp = 2u; out->channels = 2u; out->comp_bytes = 1u; return true;
    case LNV_GPU_FORMAT_RGBA8_UNORM:
        out->internal_fmt = LNV_GL_RGBA8; out->pixel_fmt = LNV_GL_RGBA; out->pixel_type = LNV_GL_UNSIGNED_BYTE;
        out->bpp = 4u; out->channels = 4u; out->comp_bytes = 1u; return true;
    case LNV_GPU_FORMAT_RGBA8_UNORM_SRGB:
        out->internal_fmt = LNV_GL_SRGB8_ALPHA8; out->pixel_fmt = LNV_GL_RGBA; out->pixel_type = LNV_GL_UNSIGNED_BYTE;
        out->bpp = 4u; out->channels = 4u; out->comp_bytes = 1u; return true;
    case LNV_GPU_FORMAT_BGRA8_UNORM:
        if (!pr->has_bgra8) return false;
        out->internal_fmt = pr->is_es ? (pr->has_bgra8_storage ? LNV_GL_BGRA8_EXT : LNV_GL_BGRA) : LNV_GL_RGBA8;
        out->pixel_fmt = LNV_GL_BGRA; out->pixel_type = LNV_GL_UNSIGNED_BYTE;
        out->bpp = 4u; out->channels = 4u; out->comp_bytes = 1u; return true;
    case LNV_GPU_FORMAT_BGRA8_UNORM_SRGB:
        if (pr->is_es) return false; /* ADR-0020 §5: no standard ES extension */
        out->internal_fmt = LNV_GL_SRGB8_ALPHA8; out->pixel_fmt = LNV_GL_BGRA; out->pixel_type = LNV_GL_UNSIGNED_BYTE;
        out->bpp = 4u; out->channels = 4u; out->comp_bytes = 1u; return true;
    case LNV_GPU_FORMAT_R16_FLOAT:
        out->internal_fmt = LNV_GL_R16F; out->pixel_fmt = LNV_GL_RED; out->pixel_type = LNV_GL_HALF_FLOAT;
        out->bpp = 2u; out->channels = 1u; out->comp_bytes = 2u; return true;
    case LNV_GPU_FORMAT_RG16_FLOAT:
        out->internal_fmt = LNV_GL_RG16F; out->pixel_fmt = LNV_GL_RG; out->pixel_type = LNV_GL_HALF_FLOAT;
        out->bpp = 4u; out->channels = 2u; out->comp_bytes = 2u; return true;
    case LNV_GPU_FORMAT_RGBA16_FLOAT:
        out->internal_fmt = LNV_GL_RGBA16F; out->pixel_fmt = LNV_GL_RGBA; out->pixel_type = LNV_GL_HALF_FLOAT;
        out->bpp = 8u; out->channels = 4u; out->comp_bytes = 2u; return true;
    case LNV_GPU_FORMAT_R32_FLOAT:
        out->internal_fmt = LNV_GL_R32F; out->pixel_fmt = LNV_GL_RED; out->pixel_type = LNV_GL_FLOAT;
        out->bpp = 4u; out->channels = 1u; out->comp_bytes = 4u; return true;
    case LNV_GPU_FORMAT_RG32_FLOAT:
        out->internal_fmt = LNV_GL_RG32F; out->pixel_fmt = LNV_GL_RG; out->pixel_type = LNV_GL_FLOAT;
        out->bpp = 8u; out->channels = 2u; out->comp_bytes = 4u; return true;
    case LNV_GPU_FORMAT_RGBA32_FLOAT:
        out->internal_fmt = LNV_GL_RGBA32F; out->pixel_fmt = LNV_GL_RGBA; out->pixel_type = LNV_GL_FLOAT;
        out->bpp = 16u; out->channels = 4u; out->comp_bytes = 4u; return true;
    case LNV_GPU_FORMAT_R32_UINT:
        out->internal_fmt = LNV_GL_R32UI; out->pixel_fmt = LNV_GL_RED_INTEGER; out->pixel_type = LNV_GL_UNSIGNED_INT;
        out->bpp = 4u; out->channels = 1u; out->comp_bytes = 4u; out->is_int = true; return true;
    case LNV_GPU_FORMAT_R16_UNORM:
        if (!pr->has_norm16) return false;
        out->internal_fmt = LNV_GL_R16; out->pixel_fmt = LNV_GL_RED; out->pixel_type = LNV_GL_UNSIGNED_SHORT;
        out->bpp = 2u; out->channels = 1u; out->comp_bytes = 2u; return true;
    case LNV_GPU_FORMAT_RG16_UNORM:
        if (!pr->has_norm16) return false;
        out->internal_fmt = LNV_GL_RG16; out->pixel_fmt = LNV_GL_RG; out->pixel_type = LNV_GL_UNSIGNED_SHORT;
        out->bpp = 4u; out->channels = 2u; out->comp_bytes = 2u; return true;
    case LNV_GPU_FORMAT_D16_UNORM:
        out->internal_fmt = LNV_GL_DEPTH_COMPONENT16; out->pixel_fmt = LNV_GL_DEPTH_COMPONENT;
        out->pixel_type = LNV_GL_UNSIGNED_SHORT; out->bpp = 2u; out->channels = 1u; out->comp_bytes = 2u;
        out->is_depth = true; return true;
    case LNV_GPU_FORMAT_D24_UNORM_S8_UINT:
        out->internal_fmt = LNV_GL_DEPTH24_STENCIL8; out->pixel_fmt = LNV_GL_DEPTH_STENCIL;
        out->pixel_type = LNV_GL_UNSIGNED_INT_24_8; out->bpp = 4u; out->channels = 2u; out->comp_bytes = 4u;
        out->is_depth = true; out->has_stencil = true; return true;
    case LNV_GPU_FORMAT_D32_FLOAT:
        out->internal_fmt = LNV_GL_DEPTH_COMPONENT32F; out->pixel_fmt = LNV_GL_DEPTH_COMPONENT;
        out->pixel_type = LNV_GL_FLOAT; out->bpp = 4u; out->channels = 1u; out->comp_bytes = 4u;
        out->is_depth = true; return true;
    case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT:
        out->internal_fmt = LNV_GL_DEPTH32F_STENCIL8; out->pixel_fmt = LNV_GL_DEPTH_STENCIL;
        out->pixel_type = LNV_GL_FLOAT_32_UNSIGNED_INT_24_8_REV; out->bpp = 8u; out->channels = 2u; out->comp_bytes = 4u;
        out->is_depth = true; out->has_stencil = true; return true;
    default:
        return false;
    }
}

static uint32_t gles3_format_max_samples_(Gles3Device_ *d, const Gles3Fmt_ *gm)
{
    if (d->gl.GetInternalformativ != NULL && gm->internal_fmt != LNV_GL_BGRA) {
        LnvGLint num_counts = 0;
        d->gl.GetInternalformativ(LNV_GL_RENDERBUFFER, gm->internal_fmt, LNV_GL_NUM_SAMPLE_COUNTS, 1, &num_counts);
        if (d->gl.GetError() == LNV_GL_NO_ERROR && num_counts > 0) {
            LnvGLint max_s = 0;
            d->gl.GetInternalformativ(LNV_GL_RENDERBUFFER, gm->internal_fmt, LNV_GL_SAMPLES, 1, &max_s);
            if (d->gl.GetError() == LNV_GL_NO_ERROR && max_s >= 1) return (uint32_t)max_s;
        }
        return 1u;
    }
    if (gm->is_int) return d->probe.max_integer_samples;
    return d->probe.max_msaa_samples;
}

static void gles3_fill_format_features_(Gles3Device_ *d)
{
    const LnvGlProbe_ *pr = &d->probe;
    uint32_t fi;
    memset(d->fmt_features, 0, sizeof(d->fmt_features));

    for (fi = 1u; fi < LNV_GPU_FORMAT_COUNT_; ++fi) {
        LnvGpuFormat f = (LnvGpuFormat)fi;
        Gles3Fmt_ gm;
        LnvGpuFormatFeatures feat = 0u;
        bool fmt_msaa;
        if (!gles3_map_format_(pr, f, &gm)) continue;
        fmt_msaa = gles3_format_max_samples_(d, &gm) >= 2u;
        switch (f) {
        case LNV_GPU_FORMAT_R8_UNORM:
        case LNV_GPU_FORMAT_RG8_UNORM:
        case LNV_GPU_FORMAT_RGBA8_UNORM:
        case LNV_GPU_FORMAT_RGBA8_UNORM_SRGB:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                   LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
            if (f == LNV_GPU_FORMAT_RGBA8_UNORM ||
                (f == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB && d->plat_ctx != NULL && d->plat_ctx->has_srgb_swapchain)) {
                feat |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
            }
            if (fmt_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            break;
        case LNV_GPU_FORMAT_BGRA8_UNORM:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE;
            if (!pr->is_es || pr->has_bgra8_storage) {
                feat |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
                if (fmt_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            }
            break;
        case LNV_GPU_FORMAT_BGRA8_UNORM_SRGB:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                   LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
            if (fmt_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            break;
        case LNV_GPU_FORMAT_R16_FLOAT:
        case LNV_GPU_FORMAT_RG16_FLOAT:
        case LNV_GPU_FORMAT_RGBA16_FLOAT:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED;
            if (pr->has_texture_half_float_linear) feat |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
            if (pr->has_color_buffer_half_float) {
                /* 16F blending is supported with color_buffer_half_float/float without GL_EXT_float_blend (32F only). */
                feat |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
                if (fmt_msaa && (!pr->is_es || pr->has_color_buffer_float)) {
                    feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
                }
            }
            break;
        case LNV_GPU_FORMAT_R32_FLOAT:
        case LNV_GPU_FORMAT_RG32_FLOAT:
        case LNV_GPU_FORMAT_RGBA32_FLOAT:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED;
            if (pr->has_texture_float_linear && !pr->is_es) {
                /* Keep R-22 desktop baseline honest: 32F is filterable only if GL supports it. */
                feat |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
            }
            if (pr->has_color_buffer_float) {
                feat |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
                if (pr->has_float_blend) feat |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
                if (fmt_msaa && !pr->is_es) {
                    feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
                }
            }
            break;
        case LNV_GPU_FORMAT_R32_UINT:
            /* Integer formats: never filterable, never blendable, never MSAA_RESOLVE (ADR-0020 §5). */
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
            if (fmt_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA;
            break;
        case LNV_GPU_FORMAT_R16_UNORM:
        case LNV_GPU_FORMAT_RG16_UNORM:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                   LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
            if (fmt_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            break;
        case LNV_GPU_FORMAT_D16_UNORM:
        case LNV_GPU_FORMAT_D24_UNORM_S8_UINT:
        case LNV_GPU_FORMAT_D32_FLOAT:
        case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL;
            if (fmt_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA;
            break;
        default:
            break;
        }
        d->fmt_features[fi] = feat;
    }
}

static LnvGpuFormatFeatures gles3_format_features_(void *self, LnvGpuFormat format)
{
    const Gles3Device_ *d = (const Gles3Device_ *)self;
    if (d == NULL || format == LNV_GPU_FORMAT_UNDEFINED || format >= LNV_GPU_FORMAT_COUNT_) return 0u;
    return d->fmt_features[format];
}

static void gles3_caps_(void *self, LnvGpuCaps *out_caps)
{
    const Gles3Device_ *d = (const Gles3Device_ *)self;
    *out_caps = d->caps;
}

static uint32_t gles3_clamp_msaa_(uint32_t s)
{
    if (s >= 8u) return 8u;
    if (s >= 4u) return 4u;
    if (s >= 2u) return 2u;
    return 1u;
}

/* A window can be in Display P3, and there can be the half floats that everything is drawn in before (RFC-0055 section 10). */
static bool gles3_has_p3_(const Gles3Device_ *d)
{
    return !d->is_embedded && d->plat_ctx != NULL && d->plat_ctx->has_p3_swapchain &&
           (d->probe.has_color_buffer_float || d->probe.has_color_buffer_half_float);
}

static void gles3_fill_caps_(Gles3Device_ *d)
{
    const LnvGlProbe_ *pr = &d->probe;
    LnvGpuCaps *c = &d->caps;
    uint32_t min_ubo_stage;
    uint32_t min_tex_stage;
    memset(c, 0, sizeof(*c));
    c->size = (uint32_t)sizeof(LnvGpuCaps);
    c->backend = LNV_GPU_BACKEND_GLES3;
    c->shader_format = pr->is_es ? LNV_GPU_SHADER_GLSL_ES3 : LNV_GPU_SHADER_GLSL_330;
    c->software = pr->software;
    c->max_texture_2d = pr->max_texture_2d;
    c->max_texture_array_layers = pr->max_array_layers;
    c->uniform_offset_alignment = pr->uniform_offset_alignment;
    c->max_uniform_block_size = pr->max_uniform_block_size;
    min_ubo_stage = pr->max_vs_uniform_blocks < pr->max_fs_uniform_blocks ? pr->max_vs_uniform_blocks
                                                                          : pr->max_fs_uniform_blocks;
    min_tex_stage = pr->max_vs_textures < pr->max_fs_textures ? pr->max_vs_textures : pr->max_fs_textures;
    c->max_uniform_blocks_per_stage = min_ubo_stage;
    c->max_sampled_textures_per_stage = min_tex_stage;
    c->max_samplers_per_stage = min_tex_stage < 16u ? min_tex_stage : 16u;
    c->max_msaa_samples = gles3_clamp_msaa_(pr->max_msaa_samples);
    c->max_anisotropy = pr->max_anisotropy;
    c->present_modes = (1u << LNV_GPU_PRESENT_FIFO);
    c->timestamp_queries = false;
    c->present_wait = d->plat_ctx != NULL && d->plat_ctx->has_display_times;

    /* ADR-0020 §5: strictly honest feature bits (compute, storage, indirect are 0 in 1.0 GLES3). */
    c->features = LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET;
    if (c->max_msaa_samples >= 2u) c->features |= LNV_GPU_FEATURE_MSAA_RESOLVE;
    if (pr->has_clip_control) c->features |= LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE;
    if (pr->has_base_vertex) c->features |= LNV_GPU_FEATURE_DRAW_BASE_VERTEX;
    if (pr->has_independent_blend) c->features |= LNV_GPU_FEATURE_INDEPENDENT_BLEND;
    if (pr->has_anisotropy) c->features |= LNV_GPU_FEATURE_ANISOTROPY;
    if (gles3_has_p3_(d)) c->features |= LNV_GPU_FEAT_WIDE_SWAPCHAIN;
#if defined(LNV_PLATFORM_LINUX)
    if (d->plat_ctx != NULL && d->plat_ctx->has_transparent_swapchain && !d->is_embedded) {
        c->features |= LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN;
    }
#endif
    if (pr->timestamp_bits != 0u && !d->is_embedded) c->features |= LNV_GPU_FEAT_FRAME_TIMING;   /* the host has frames of its own */
    /* TEXTURE_CUBE_ARRAY stays 0 in 1.0 GLES3 (ADR-0020 §5: GLSL ES 300 / 330 skips TextureCubeArray). */

    {
        size_t n = strlen(pr->renderer);
        if (n >= sizeof(c->device_name)) n = sizeof(c->device_name) - 1u;
        memcpy(c->device_name, pr->renderer, n);
        c->device_name[n] = '\0';
        n = strlen(pr->version);
        if (n >= sizeof(c->driver_version)) n = sizeof(c->driver_version) - 1u;
        memcpy(c->driver_version, pr->version, n);
        c->driver_version[n] = '\0';
    }
}

/* ==== State cache & Helpers =================================================================== */

static void gles3_sc_invalidate_all_(Gles3Device_ *d)
{
    memset(&d->scache, 0, sizeof(d->scache));
}

static void gles3_sc_on_delete_buffer_(Gles3Device_ *d, LnvGLuint id)
{
    uint32_t i;
    if (id == 0u) return;
    if (d->scache.array_buf == id) d->scache.array_buf_valid = false;
    if (d->scache.elem_buf == id) d->scache.elem_buf_valid = false;
    for (i = 0u; i < 16u; ++i) {
        if (d->scache.attribs[i].buf_id == id) d->scache.attribs[i].valid = false;
    }
    for (i = 0u; i < LNV_GLES3_MAX_UBO_BINDINGS; ++i) {
        if (d->scache.ubos[i].buf_id == id) d->scache.ubos[i].valid = false;
    }
}

static void gles3_sc_on_delete_texture_(Gles3Device_ *d, LnvGLuint id)
{
    uint32_t i;
    if (id == 0u) return;
    for (i = 0u; i < LNV_GLES3_MAX_COMBINED_SAMPLERS; ++i) {
        if (d->scache.units[i].tex_id == id) d->scache.units[i].tex_valid = false;
    }
}

static void gles3_sc_on_delete_sampler_(Gles3Device_ *d, LnvGLuint id)
{
    uint32_t i;
    if (id == 0u) return;
    for (i = 0u; i < LNV_GLES3_MAX_COMBINED_SAMPLERS; ++i) {
        if (d->scache.units[i].smp_id == id) d->scache.units[i].smp_valid = false;
    }
}

static void gles3_sc_on_delete_program_(Gles3Device_ *d, LnvGLuint id)
{
    if (id == 0u) return;
    if (d->scache.prog == id) d->scache.prog_valid = false;
    if (d->scache.ndc_fix_prog == id) d->scache.ndc_fix_valid = false;
}

static void gles3_sc_use_program_(Gles3Device_ *d, LnvGLuint prog)
{
    if (d->scache.prog_valid && d->scache.prog == prog) return;
    d->gl.UseProgram(prog);
    d->scache.prog_valid = true;
    d->scache.prog = prog;
    d->cache_stats.prog_binds++;
}

static void gles3_sc_bind_vao_(Gles3Device_ *d, LnvGLuint vao)
{
    if (d->scache.vao_valid && d->scache.vao == vao) return;
    d->gl.BindVertexArray(vao);
    d->scache.vao_valid = true;
    d->scache.vao = vao;
    d->scache.elem_buf_valid = false; /* GL_ELEMENT_ARRAY_BUFFER binding is VAO state */
    d->scache.attrib_mask_valid = false;
    memset(d->scache.attribs, 0, sizeof(d->scache.attribs));
    d->cache_stats.vao_binds++;
}

static void gles3_sc_bind_buffer_(Gles3Device_ *d, LnvGLenum target, LnvGLuint id)
{
    if (target == LNV_GL_ARRAY_BUFFER) {
        if (d->scache.array_buf_valid && d->scache.array_buf == id) return;
        d->gl.BindBuffer(target, id);
        d->scache.array_buf_valid = true;
        d->scache.array_buf = id;
        d->cache_stats.buf_binds++;
        return;
    }
    if (target == LNV_GL_ELEMENT_ARRAY_BUFFER) {
        if (d->scache.elem_buf_valid && d->scache.elem_buf == id) return;
        d->gl.BindBuffer(target, id);
        d->scache.elem_buf_valid = true;
        d->scache.elem_buf = id;
        d->cache_stats.buf_binds++;
        return;
    }
    d->gl.BindBuffer(target, id);
}

static bool gles3_is_lost_(const Gles3Device_ *d)
{
    if (d == NULL || d->is_lost) return true;
    if (d->owner_dev != NULL && lnv_gpu_lost_(d->owner_dev) && !d->in_restore) return true;
    return false;
}

static void gles3_embed_save_tex_unit_(Gles3Device_ *d, uint32_t unit)
{
    Gles3SavedGlState_ *s = d->active_saved_state;
    Gles3SavedTexUnit_ *u;
    if (s == NULL || unit >= LNV_GLES3_MAX_COMBINED_SAMPLERS) return;
    if ((s->saved_tex_mask & (1u << unit)) != 0u) return;
    s->saved_tex_mask |= (1u << unit);
    u = &s->tex_units[unit];
    d->gl.ActiveTexture(LNV_GL_TEXTURE0 + (LnvGLenum)unit);
    d->scache.active_tex_valid = true;
    d->scache.active_tex = unit;
    d->gl.GetIntegerv(LNV_GL_TEXTURE_BINDING_2D, &u->tex_2d);
    d->gl.GetIntegerv(LNV_GL_TEXTURE_BINDING_2D_ARRAY, &u->tex_2d_array);
    d->gl.GetIntegerv(LNV_GL_TEXTURE_BINDING_CUBE_MAP, &u->tex_cube);
    if (d->probe.has_cube_array) {
        d->gl.GetIntegerv(LNV_GL_TEXTURE_BINDING_CUBE_MAP_ARRAY, &u->tex_cube_array);
    }
    d->gl.GetIntegerv(LNV_GL_SAMPLER_BINDING, &u->sampler);
}

static void gles3_embed_save_ubo_slot_(Gles3Device_ *d, uint32_t gl_point)
{
    Gles3SavedGlState_ *s = d->active_saved_state;
    Gles3SavedUboSlot_ *u;
    if (s == NULL || gl_point >= LNV_GLES3_MAX_UBO_BINDINGS) return;
    if ((s->saved_ubo_mask & (1u << gl_point)) != 0u) return;
    s->saved_ubo_mask |= (1u << gl_point);
    u = &s->ubos[gl_point];
    d->gl.GetIntegeri_v(LNV_GL_UNIFORM_BUFFER_BINDING, (LnvGLuint)gl_point, &u->buf);
    d->gl.GetInteger64i_v(LNV_GL_UNIFORM_BUFFER_START, (LnvGLuint)gl_point, &u->start);
    d->gl.GetInteger64i_v(LNV_GL_UNIFORM_BUFFER_SIZE, (LnvGLuint)gl_point, &u->size);
}

static void gles3_embed_drain_host_errors_(Gles3Device_ *d, const char *where)
{
#ifndef NDEBUG
    int i;
    if (!d->is_embedded || gles3_is_lost_(d) || d->gl.GetError == NULL) return;
    for (i = 0; i < 16; ++i) {
        LnvGLenum e = d->gl.GetError();
        if (e == LNV_GL_NO_ERROR) break;
        LNV_LOG_WARNF(d->ctx, "gpu", "GLES3 embed (%s): drained pre-existing host GL error 0x%x",
                      where, (unsigned)e);
    }
#else
    LNV_UNUSED(d);
    LNV_UNUSED(where);
#endif
}

static void gles3_embed_check_new_errors_(Gles3Device_ *d, const char *where)
{
#ifndef NDEBUG
    int i;
    if (!d->is_embedded || gles3_is_lost_(d) || d->gl.GetError == NULL) return;
    for (i = 0; i < 16; ++i) {
        LnvGLenum e = d->gl.GetError();
        if (e == LNV_GL_NO_ERROR) break;
        LNV_LOG_WARNF(d->ctx, "gpu", "GLES3 embed (%s): GL error 0x%x after Lunivect call",
                      where, (unsigned)e);
    }
#else
    LNV_UNUSED(d);
    LNV_UNUSED(where);
#endif
}

static bool gles3_embed_enter_(Gles3Device_ *d, Gles3SavedGlState_ *s, bool is_execute, const char *where)
{
    uint32_t i;
    memset(s, 0, sizeof(*s));
    if (!d->is_embedded || gles3_is_lost_(d)) return false;
    gles3_sc_invalidate_all_(d);
    gles3_embed_drain_host_errors_(d, where);
    if (d->assume_dirty || d->active_saved_state != NULL) {
        if (is_execute) {
            if (!d->probe.is_es) d->gl.Enable(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
            d->gl.Disable(LNV_GL_DITHER);
            if (d->probe.has_clip_control && d->gl.ClipControl != NULL) {
                d->gl.ClipControl(LNV_GL_LOWER_LEFT, LNV_GL_ZERO_TO_ONE);
            }
        }
        return false;
    }

    s->active = true;
    s->is_execute = is_execute;
    d->gl.GetIntegerv(LNV_GL_VERTEX_ARRAY_BINDING, &s->vao);
    d->gl.GetIntegerv(LNV_GL_CURRENT_PROGRAM, &s->program);
    d->gl.GetIntegerv(LNV_GL_DRAW_FRAMEBUFFER_BINDING, &s->draw_fbo);
    d->gl.GetIntegerv(LNV_GL_READ_FRAMEBUFFER_BINDING, &s->read_fbo);
    d->gl.GetIntegerv(LNV_GL_ARRAY_BUFFER_BINDING, &s->array_buf);
    if (s->vao != 0) {
        d->gl.GetIntegerv(LNV_GL_ELEMENT_ARRAY_BUFFER_BINDING, &s->elem_buf);
    }
    d->gl.GetIntegerv(LNV_GL_PIXEL_PACK_BUFFER_BINDING, &s->pack_buf);
    d->gl.GetIntegerv(LNV_GL_PIXEL_UNPACK_BUFFER_BINDING, &s->unpack_buf);
    d->gl.GetIntegerv(LNV_GL_COPY_READ_BUFFER_BINDING, &s->copy_read_buf);
    d->gl.GetIntegerv(LNV_GL_COPY_WRITE_BUFFER_BINDING, &s->copy_write_buf);
    d->gl.GetIntegerv(LNV_GL_UNIFORM_BUFFER_BINDING, &s->ubo_buf);
    d->gl.GetIntegerv(LNV_GL_ACTIVE_TEXTURE, &s->active_texture);

    d->gl.GetIntegerv(LNV_GL_PACK_ALIGNMENT, &s->pack_align);
    d->gl.GetIntegerv(LNV_GL_PACK_ROW_LENGTH, &s->pack_row_len);
    d->gl.GetIntegerv(LNV_GL_PACK_SKIP_ROWS, &s->pack_skip_rows);
    d->gl.GetIntegerv(LNV_GL_PACK_SKIP_PIXELS, &s->pack_skip_pixels);
    d->gl.GetIntegerv(LNV_GL_UNPACK_ALIGNMENT, &s->unpack_align);
    d->gl.GetIntegerv(LNV_GL_UNPACK_ROW_LENGTH, &s->unpack_row_len);
    d->gl.GetIntegerv(LNV_GL_UNPACK_SKIP_ROWS, &s->unpack_skip_rows);
    d->gl.GetIntegerv(LNV_GL_UNPACK_SKIP_PIXELS, &s->unpack_skip_pixels);
    d->gl.GetIntegerv(LNV_GL_UNPACK_SKIP_IMAGES, &s->unpack_skip_images);
    d->gl.GetIntegerv(LNV_GL_UNPACK_IMAGE_HEIGHT, &s->unpack_image_height);

    if (is_execute) {
        d->gl.GetIntegerv(LNV_GL_VIEWPORT, s->viewport);
        d->gl.GetFloatv(LNV_GL_DEPTH_RANGE, s->depth_range);
        s->scissor_test = d->gl.IsEnabled(LNV_GL_SCISSOR_TEST);
        d->gl.GetIntegerv(LNV_GL_SCISSOR_BOX, s->scissor_box);
        s->blend = d->gl.IsEnabled(LNV_GL_BLEND);
        d->gl.GetIntegerv(LNV_GL_BLEND_SRC_RGB, &s->blend_src_rgb);
        d->gl.GetIntegerv(LNV_GL_BLEND_DST_RGB, &s->blend_dst_rgb);
        d->gl.GetIntegerv(LNV_GL_BLEND_SRC_ALPHA, &s->blend_src_a);
        d->gl.GetIntegerv(LNV_GL_BLEND_DST_ALPHA, &s->blend_dst_a);
        d->gl.GetIntegerv(LNV_GL_BLEND_EQUATION_RGB, &s->blend_eq_rgb);
        d->gl.GetIntegerv(LNV_GL_BLEND_EQUATION_ALPHA, &s->blend_eq_a);
        d->gl.GetFloatv(LNV_GL_BLEND_COLOR, s->blend_color);
        d->gl.GetBooleanv(LNV_GL_COLOR_WRITEMASK, s->color_mask);

        if (d->probe.has_independent_blend && d->gl.IsEnabledi != NULL &&
            d->gl.GetBooleani_v != NULL && d->gl.BlendFuncSeparatei != NULL &&
            d->gl.BlendEquationSeparatei != NULL && d->gl.ColorMaski != NULL &&
            d->gl.Enablei != NULL && d->gl.Disablei != NULL) {
            uint32_t cnt = d->probe.max_draw_buffers < LNV_GPU_MAX_COLOR_TARGETS
                               ? d->probe.max_draw_buffers
                               : LNV_GPU_MAX_COLOR_TARGETS;
            s->has_ind_blend = true;
            s->ind_blend_count = cnt;
            for (i = 0u; i < cnt; ++i) {
                s->ind_blend_en[i] = d->gl.IsEnabledi(LNV_GL_BLEND, i);
                d->gl.GetBooleani_v(LNV_GL_COLOR_WRITEMASK, i, s->ind_cmask[i]);
                d->gl.GetIntegeri_v(LNV_GL_BLEND_SRC_RGB, i, &s->ind_src_rgb[i]);
                d->gl.GetIntegeri_v(LNV_GL_BLEND_DST_RGB, i, &s->ind_dst_rgb[i]);
                d->gl.GetIntegeri_v(LNV_GL_BLEND_SRC_ALPHA, i, &s->ind_src_a[i]);
                d->gl.GetIntegeri_v(LNV_GL_BLEND_DST_ALPHA, i, &s->ind_dst_a[i]);
                d->gl.GetIntegeri_v(LNV_GL_BLEND_EQUATION_RGB, i, &s->ind_eq_rgb[i]);
                d->gl.GetIntegeri_v(LNV_GL_BLEND_EQUATION_ALPHA, i, &s->ind_eq_a[i]);
            }
        }

        s->cull_face = d->gl.IsEnabled(LNV_GL_CULL_FACE);
        d->gl.GetIntegerv(LNV_GL_CULL_FACE_MODE, &s->cull_mode);
        d->gl.GetIntegerv(LNV_GL_FRONT_FACE, &s->front_face);
        s->depth_test = d->gl.IsEnabled(LNV_GL_DEPTH_TEST);
        d->gl.GetIntegerv(LNV_GL_DEPTH_FUNC, &s->depth_func);
        d->gl.GetBooleanv(LNV_GL_DEPTH_WRITEMASK, &s->depth_mask);
        s->poly_offset_fill = d->gl.IsEnabled(LNV_GL_POLYGON_OFFSET_FILL);
        d->gl.GetFloatv(LNV_GL_POLYGON_OFFSET_FACTOR, &s->poly_offset_factor);
        d->gl.GetFloatv(LNV_GL_POLYGON_OFFSET_UNITS, &s->poly_offset_units);

        s->stencil_test = d->gl.IsEnabled(LNV_GL_STENCIL_TEST);
        d->gl.GetIntegerv(LNV_GL_STENCIL_FUNC, &s->st_f_func);
        d->gl.GetIntegerv(LNV_GL_STENCIL_REF, &s->st_f_ref);
        d->gl.GetIntegerv(LNV_GL_STENCIL_VALUE_MASK, &s->st_f_rmask);
        d->gl.GetIntegerv(LNV_GL_STENCIL_FAIL, &s->st_f_fail);
        d->gl.GetIntegerv(LNV_GL_STENCIL_PASS_DEPTH_FAIL, &s->st_f_dpfail);
        d->gl.GetIntegerv(LNV_GL_STENCIL_PASS_DEPTH_PASS, &s->st_f_dppass);
        d->gl.GetIntegerv(LNV_GL_STENCIL_WRITEMASK, &s->st_f_wmask);
        d->gl.GetIntegerv(LNV_GL_STENCIL_BACK_FUNC, &s->st_b_func);
        d->gl.GetIntegerv(LNV_GL_STENCIL_BACK_REF, &s->st_b_ref);
        d->gl.GetIntegerv(LNV_GL_STENCIL_BACK_VALUE_MASK, &s->st_b_rmask);
        d->gl.GetIntegerv(LNV_GL_STENCIL_BACK_FAIL, &s->st_b_fail);
        d->gl.GetIntegerv(LNV_GL_STENCIL_BACK_PASS_DEPTH_FAIL, &s->st_b_dpfail);
        d->gl.GetIntegerv(LNV_GL_STENCIL_BACK_PASS_DEPTH_PASS, &s->st_b_dppass);
        d->gl.GetIntegerv(LNV_GL_STENCIL_BACK_WRITEMASK, &s->st_b_wmask);

        if (!d->probe.is_es) {
            s->fb_srgb = d->gl.IsEnabled(LNV_GL_FRAMEBUFFER_SRGB);
            s->cube_seamless = d->gl.IsEnabled(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
            d->gl.Enable(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
        }
        s->dither = d->gl.IsEnabled(LNV_GL_DITHER);
        d->gl.Disable(LNV_GL_DITHER);
        if (d->probe.has_clip_control && d->gl.ClipControl != NULL) {
            s->has_clip_control = true;
            d->gl.GetIntegerv(LNV_GL_CLIP_ORIGIN, &s->clip_origin);
            d->gl.GetIntegerv(LNV_GL_CLIP_DEPTH_MODE, &s->clip_depth_mode);
            d->gl.ClipControl(LNV_GL_LOWER_LEFT, LNV_GL_ZERO_TO_ONE);
        }
    }

    d->active_saved_state = s;
    return true;
}

static void gles3_embed_leave_(Gles3Device_ *d, Gles3SavedGlState_ *s, bool owns_save, const char *where)
{
    uint32_t i;
    if (!d->is_embedded || gles3_is_lost_(d)) {
        if (owns_save) d->active_saved_state = NULL;
        return;
    }
    if (owns_save && s->active) {
        d->active_saved_state = NULL;

        for (i = 0u; i < LNV_GLES3_MAX_COMBINED_SAMPLERS; ++i) {
            if ((s->saved_tex_mask & (1u << i)) != 0u) {
                const Gles3SavedTexUnit_ *u = &s->tex_units[i];
                d->gl.ActiveTexture(LNV_GL_TEXTURE0 + (LnvGLenum)i);
                d->gl.BindTexture(LNV_GL_TEXTURE_2D, (LnvGLuint)u->tex_2d);
                d->gl.BindTexture(LNV_GL_TEXTURE_2D_ARRAY, (LnvGLuint)u->tex_2d_array);
                d->gl.BindTexture(LNV_GL_TEXTURE_CUBE_MAP, (LnvGLuint)u->tex_cube);
                if (d->probe.has_cube_array) {
                    d->gl.BindTexture(LNV_GL_TEXTURE_CUBE_MAP_ARRAY, (LnvGLuint)u->tex_cube_array);
                }
                d->gl.BindSampler((LnvGLuint)i, (LnvGLuint)u->sampler);
            }
        }
        d->gl.ActiveTexture((LnvGLenum)s->active_texture);

        for (i = 0u; i < LNV_GLES3_MAX_UBO_BINDINGS; ++i) {
            if ((s->saved_ubo_mask & (1u << i)) != 0u) {
                const Gles3SavedUboSlot_ *u = &s->ubos[i];
                if (u->buf != 0 && u->size > 0) {
                    d->gl.BindBufferRange(LNV_GL_UNIFORM_BUFFER, (LnvGLuint)i, (LnvGLuint)u->buf,
                                          (LnvGLintptr)u->start, (LnvGLsizeiptr)u->size);
                } else {
                    d->gl.BindBufferBase(LNV_GL_UNIFORM_BUFFER, (LnvGLuint)i, (LnvGLuint)u->buf);
                }
            }
        }
        d->gl.BindBuffer(LNV_GL_UNIFORM_BUFFER, (LnvGLuint)s->ubo_buf);
        d->gl.BindBuffer(LNV_GL_ARRAY_BUFFER, (LnvGLuint)s->array_buf);
        d->gl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, (LnvGLuint)s->pack_buf);
        d->gl.BindBuffer(LNV_GL_PIXEL_UNPACK_BUFFER, (LnvGLuint)s->unpack_buf);
        d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, (LnvGLuint)s->copy_read_buf);
        d->gl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, (LnvGLuint)s->copy_write_buf);
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, (LnvGLuint)s->draw_fbo);
        d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, (LnvGLuint)s->read_fbo);
        d->gl.UseProgram((LnvGLuint)s->program);
        d->gl.BindVertexArray((LnvGLuint)s->vao);
        if (s->vao != 0) {
            d->gl.BindBuffer(LNV_GL_ELEMENT_ARRAY_BUFFER, (LnvGLuint)s->elem_buf);
        }

        d->gl.PixelStorei(LNV_GL_PACK_ALIGNMENT, s->pack_align);
        d->gl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, s->pack_row_len);
        d->gl.PixelStorei(LNV_GL_PACK_SKIP_ROWS, s->pack_skip_rows);
        d->gl.PixelStorei(LNV_GL_PACK_SKIP_PIXELS, s->pack_skip_pixels);
        d->gl.PixelStorei(LNV_GL_UNPACK_ALIGNMENT, s->unpack_align);
        d->gl.PixelStorei(LNV_GL_UNPACK_ROW_LENGTH, s->unpack_row_len);
        d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_ROWS, s->unpack_skip_rows);
        d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_PIXELS, s->unpack_skip_pixels);
        d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_IMAGES, s->unpack_skip_images);
        d->gl.PixelStorei(LNV_GL_UNPACK_IMAGE_HEIGHT, s->unpack_image_height);

        if (s->is_execute) {
            d->gl.Viewport(s->viewport[0], s->viewport[1], s->viewport[2], s->viewport[3]);
            if (d->gl.DepthRangef != NULL) {
                d->gl.DepthRangef(s->depth_range[0], s->depth_range[1]);
            } else if (d->gl.DepthRange != NULL) {
                d->gl.DepthRange((double)s->depth_range[0], (double)s->depth_range[1]);
            }
            if (s->scissor_test) d->gl.Enable(LNV_GL_SCISSOR_TEST);
            else d->gl.Disable(LNV_GL_SCISSOR_TEST);
            d->gl.Scissor(s->scissor_box[0], s->scissor_box[1], s->scissor_box[2], s->scissor_box[3]);

            d->gl.BlendColor(s->blend_color[0], s->blend_color[1], s->blend_color[2], s->blend_color[3]);
            if (s->blend) d->gl.Enable(LNV_GL_BLEND);
            else d->gl.Disable(LNV_GL_BLEND);
            d->gl.BlendFuncSeparate((LnvGLenum)s->blend_src_rgb, (LnvGLenum)s->blend_dst_rgb,
                                    (LnvGLenum)s->blend_src_a, (LnvGLenum)s->blend_dst_a);
            d->gl.BlendEquationSeparate((LnvGLenum)s->blend_eq_rgb, (LnvGLenum)s->blend_eq_a);
            d->gl.ColorMask(s->color_mask[0], s->color_mask[1], s->color_mask[2], s->color_mask[3]);
            if (s->has_ind_blend) {
                for (i = 0u; i < s->ind_blend_count; ++i) {
                    if (s->ind_blend_en[i]) d->gl.Enablei(LNV_GL_BLEND, i);
                    else d->gl.Disablei(LNV_GL_BLEND, i);
                    d->gl.ColorMaski(i, s->ind_cmask[i][0], s->ind_cmask[i][1],
                                     s->ind_cmask[i][2], s->ind_cmask[i][3]);
                    d->gl.BlendFuncSeparatei(i, (LnvGLenum)s->ind_src_rgb[i], (LnvGLenum)s->ind_dst_rgb[i],
                                             (LnvGLenum)s->ind_src_a[i], (LnvGLenum)s->ind_dst_a[i]);
                    d->gl.BlendEquationSeparatei(i, (LnvGLenum)s->ind_eq_rgb[i], (LnvGLenum)s->ind_eq_a[i]);
                }
            }

            if (s->cull_face) d->gl.Enable(LNV_GL_CULL_FACE);
            else d->gl.Disable(LNV_GL_CULL_FACE);
            d->gl.CullFace((LnvGLenum)s->cull_mode);
            d->gl.FrontFace((LnvGLenum)s->front_face);

            if (s->depth_test) d->gl.Enable(LNV_GL_DEPTH_TEST);
            else d->gl.Disable(LNV_GL_DEPTH_TEST);
            d->gl.DepthFunc((LnvGLenum)s->depth_func);
            d->gl.DepthMask(s->depth_mask);
            if (s->poly_offset_fill) d->gl.Enable(LNV_GL_POLYGON_OFFSET_FILL);
            else d->gl.Disable(LNV_GL_POLYGON_OFFSET_FILL);
            d->gl.PolygonOffset(s->poly_offset_factor, s->poly_offset_units);

            if (s->stencil_test) d->gl.Enable(LNV_GL_STENCIL_TEST);
            else d->gl.Disable(LNV_GL_STENCIL_TEST);
            d->gl.StencilFuncSeparate(LNV_GL_FRONT, (LnvGLenum)s->st_f_func, s->st_f_ref, (LnvGLuint)s->st_f_rmask);
            d->gl.StencilOpSeparate(LNV_GL_FRONT, (LnvGLenum)s->st_f_fail, (LnvGLenum)s->st_f_dpfail,
                                    (LnvGLenum)s->st_f_dppass);
            d->gl.StencilMaskSeparate(LNV_GL_FRONT, (LnvGLuint)s->st_f_wmask);
            d->gl.StencilFuncSeparate(LNV_GL_BACK, (LnvGLenum)s->st_b_func, s->st_b_ref, (LnvGLuint)s->st_b_rmask);
            d->gl.StencilOpSeparate(LNV_GL_BACK, (LnvGLenum)s->st_b_fail, (LnvGLenum)s->st_b_dpfail,
                                    (LnvGLenum)s->st_b_dppass);
            d->gl.StencilMaskSeparate(LNV_GL_BACK, (LnvGLuint)s->st_b_wmask);

            if (s->dither) d->gl.Enable(LNV_GL_DITHER);
            if (!d->probe.is_es) {
                if (s->fb_srgb) d->gl.Enable(LNV_GL_FRAMEBUFFER_SRGB);
                else d->gl.Disable(LNV_GL_FRAMEBUFFER_SRGB);
                if (s->cube_seamless) d->gl.Enable(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
                else d->gl.Disable(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
            }
            if (s->has_clip_control && d->gl.ClipControl != NULL) {
                d->gl.ClipControl((LnvGLenum)s->clip_origin, (LnvGLenum)s->clip_depth_mode);
            }
        }
        gles3_sc_invalidate_all_(d);
    }
    gles3_embed_check_new_errors_(d, where);
}

static void gles3_sc_bind_ubo_range_(Gles3Device_ *d, uint32_t gl_point, LnvGLuint buf_id,
                                     LnvGLintptr offset, LnvGLsizeiptr range)
{
    gles3_embed_save_ubo_slot_(d, gl_point);
    if (gl_point < LNV_GLES3_MAX_UBO_BINDINGS) {
        Gles3UboCache_ *c = &d->scache.ubos[gl_point];
        if (c->valid && c->buf_id == buf_id && c->offset == offset && c->range == range) return;
        d->gl.BindBufferRange(LNV_GL_UNIFORM_BUFFER, (LnvGLuint)gl_point, buf_id, offset, range);
        c->valid = true;
        c->buf_id = buf_id;
        c->offset = offset;
        c->range = range;
        d->cache_stats.ubo_binds++;
        return;
    }
    d->gl.BindBufferRange(LNV_GL_UNIFORM_BUFFER, (LnvGLuint)gl_point, buf_id, offset, range);
    d->cache_stats.ubo_binds++;
}

static void gles3_sc_active_texture_(Gles3Device_ *d, uint32_t unit)
{
    if (d->scache.active_tex_valid && d->scache.active_tex == unit) return;
    d->gl.ActiveTexture(LNV_GL_TEXTURE0 + (LnvGLenum)unit);
    d->scache.active_tex_valid = true;
    d->scache.active_tex = unit;
}

static void gles3_sc_bind_texture_(Gles3Device_ *d, uint32_t unit, LnvGLenum target, LnvGLuint id)
{
    gles3_embed_save_tex_unit_(d, unit);
    if (unit < LNV_GLES3_MAX_COMBINED_SAMPLERS) {
        Gles3TexUnitCache_ *u = &d->scache.units[unit];
        if (u->tex_valid && u->target == target && u->tex_id == id) {
            /* Cache hits must still switch GL_ACTIVE_TEXTURE to `unit` so subsequent
             * TexSubImage2D/TexSubImage3D/TexParameteri (e.g. gles3_upload_subimage_ on unit 0)
             * operate on `unit` rather than the previously active unit. Reproduces on both
             * desktop NVIDIA GL 3.3 Core and Android Qualcomm Adreno 650/750. */
            gles3_sc_active_texture_(d, unit);
            return;
        }
        gles3_sc_active_texture_(d, unit);
        d->gl.BindTexture(target, id);
        u->tex_valid = true;
        u->target = target;
        u->tex_id = id;
        d->cache_stats.tex_binds++;
        return;
    }
    gles3_sc_active_texture_(d, unit);
    d->gl.BindTexture(target, id);
    d->cache_stats.tex_binds++;
}

static void gles3_sc_bind_sampler_(Gles3Device_ *d, uint32_t unit, LnvGLuint smp_id)
{
    gles3_embed_save_tex_unit_(d, unit);
    if (unit < LNV_GLES3_MAX_COMBINED_SAMPLERS) {
        Gles3TexUnitCache_ *u = &d->scache.units[unit];
        if (u->smp_valid && u->smp_id == smp_id) return;
        d->gl.BindSampler((LnvGLuint)unit, smp_id);
        u->smp_valid = true;
        u->smp_id = smp_id;
        d->cache_stats.smp_binds++;
        return;
    }
    d->gl.BindSampler((LnvGLuint)unit, smp_id);
    d->cache_stats.smp_binds++;
}

static void gles3_sc_set_scissor_test_(Gles3Device_ *d, bool enabled)
{
    if (d->scache.scissor_test_valid && d->scache.scissor_enabled == enabled) return;
    if (enabled) d->gl.Enable(LNV_GL_SCISSOR_TEST);
    else d->gl.Disable(LNV_GL_SCISSOR_TEST);
    d->scache.scissor_test_valid = true;
    d->scache.scissor_enabled = enabled;
}

static void gles3_sc_set_scissor_(Gles3Device_ *d, LnvGLint x, LnvGLint y, LnvGLsizei w, LnvGLsizei h)
{
    gles3_sc_set_scissor_test_(d, true);
    if (d->scache.scissor_box_valid && d->scache.sx == x && d->scache.sy == y &&
        d->scache.sw == w && d->scache.sh == h) {
        return;
    }
    d->gl.Scissor(x, y, w, h);
    d->scache.scissor_box_valid = true;
    d->scache.sx = x; d->scache.sy = y; d->scache.sw = w; d->scache.sh = h;
}

static void gles3_sc_set_viewport_(Gles3Device_ *d, LnvGLint x, LnvGLint y, LnvGLsizei w, LnvGLsizei h)
{
    if (d->scache.viewport_valid && d->scache.vx == x && d->scache.vy == y &&
        d->scache.vw == w && d->scache.vh == h) {
        return;
    }
    d->gl.Viewport(x, y, w, h);
    d->scache.viewport_valid = true;
    d->scache.vx = x; d->scache.vy = y; d->scache.vw = w; d->scache.vh = h;
}

static void gles3_sc_set_color_mask_(Gles3Device_ *d, LnvGLboolean r, LnvGLboolean g, LnvGLboolean b, LnvGLboolean a)
{
    if (d->scache.color_mask_valid && d->scache.cm_r == r && d->scache.cm_g == g &&
        d->scache.cm_b == b && d->scache.cm_a == a) {
        return;
    }
    d->gl.ColorMask(r, g, b, a);
    d->scache.color_mask_valid = true;
    d->scache.cm_r = r; d->scache.cm_g = g; d->scache.cm_b = b; d->scache.cm_a = a;
}

static void gles3_sc_set_depth_mask_(Gles3Device_ *d, LnvGLboolean flag)
{
    if (d->scache.depth_mask_valid && d->scache.depth_mask == flag) return;
    d->gl.DepthMask(flag);
    d->scache.depth_mask_valid = true;
    d->scache.depth_mask = flag;
}

static void gles3_sc_set_cull_(Gles3Device_ *d, LnvGpuCullMode mode)
{
    bool en = (mode != LNV_GPU_CULL_NONE);
    LnvGLenum gl_mode = (mode == LNV_GPU_CULL_FRONT) ? LNV_GL_FRONT : LNV_GL_BACK;
    if (d->scache.cull_valid && d->scache.cull_enabled == en && (!en || d->scache.cull_mode == gl_mode)) return;
    if (!en) {
        if (!d->scache.cull_valid || d->scache.cull_enabled) d->gl.Disable(LNV_GL_CULL_FACE);
    } else {
        if (!d->scache.cull_valid || !d->scache.cull_enabled) d->gl.Enable(LNV_GL_CULL_FACE);
        if (!d->scache.cull_valid || d->scache.cull_mode != gl_mode) d->gl.CullFace(gl_mode);
        d->scache.cull_mode = gl_mode;
    }
    d->scache.cull_valid = true;
    d->scache.cull_enabled = en;
}

static void gles3_sc_set_front_face_(Gles3Device_ *d, LnvGLenum ff)
{
    if (d->scache.front_face_valid && d->scache.front_face == ff) return;
    d->gl.FrontFace(ff);
    d->scache.front_face_valid = true;
    d->scache.front_face = ff;
}

static void gles3_sc_set_ndc_fix_(Gles3Device_ *d, LnvGLuint prog, LnvGLint loc, const LnvGLfloat ndc[4])
{
    if (loc < 0) return;
    if (d->scache.ndc_fix_valid && d->scache.ndc_fix_prog == prog &&
        d->scache.ndc_fix[0] == ndc[0] && d->scache.ndc_fix[1] == ndc[1] &&
        d->scache.ndc_fix[2] == ndc[2] && d->scache.ndc_fix[3] == ndc[3]) {
        return;
    }
    d->gl.Uniform4fv(loc, 1, ndc);
    d->scache.ndc_fix_valid = true;
    d->scache.ndc_fix_prog = prog;
    memcpy(d->scache.ndc_fix, ndc, sizeof(d->scache.ndc_fix));
}

static void gles3_invalidate_fb_(Gles3Device_ *d, LnvGLenum target, LnvGLsizei count, const LnvGLenum *atts)
{
    if (count <= 0) return;
    if (d->inv_fb_hook_for_test != NULL) {
        d->inv_fb_hook_for_test(target, count, atts, d->inv_fb_user_for_test);
    }
    if (d->gl.InvalidateFramebuffer != NULL) {
        d->gl.InvalidateFramebuffer(target, count, atts);
    }
}

static LnvResult gles3_ensure_current_(Gles3Device_ *d)
{
    if (gles3_is_lost_(d) || d->force_make_current_fail_for_test) return LNV_ERR_DEVICE_LOST;
    if (d->is_embedded) return LNV_OK;
    if (d->plat_ctx == NULL) return LNV_ERR_DEVICE_LOST;
    if (d->plat_ctx->is_current != NULL && d->plat_ctx->is_current(d->plat_ctx)) return LNV_OK;
    if (d->plat_ctx->make_current == NULL || !d->plat_ctx->make_current(d->plat_ctx)) {
        d->is_lost = true;
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "GLES3: failed to make GL context current");
    }
    gles3_sc_invalidate_all_(d);
    return LNV_OK;
}

static LnvResult gles3_check_reset_(Gles3Device_ *d, const char *where)
{
    if (d != NULL && d->gl.GetGraphicsResetStatus != NULL) {
        LnvGLenum rst = d->gl.GetGraphicsResetStatus();
        if (rst != LNV_GL_NO_ERROR) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST,
                                    "GLES3 %s: GPU context reset detected (0x%x)", where, (unsigned)rst);
        }
    }
    return LNV_OK;
}

static void gles3_sc_destroy_backing_(Gles3Device_ *d, Gles3Swapchain_ *sc)
{
    if (sc == NULL) return;
    if (sc->backing_tex != 0u && d != NULL && d->plat_ctx != NULL && d->gl.DeleteTextures != NULL &&
        gles3_ensure_current_(d) == LNV_OK) {
        gles3_sc_on_delete_texture_(d, sc->backing_tex);
        d->gl.DeleteTextures(1, &sc->backing_tex);
    }
    sc->backing_tex = 0u;
    sc->backing_w = 0u;
    sc->backing_h = 0u;
    sc->has_backing_content = false;
    sc->drew_direct_this_frame = false;
}

static void gles3_clear_errors_(Gles3Device_ *d)
{
    int i;
    if (gles3_is_lost_(d) || d->gl.GetError == NULL) return;
#ifndef NDEBUG
    if (d->is_embedded && d->active_saved_state != NULL) return;
#endif
    for (i = 0; i < 16 && d->gl.GetError() != LNV_GL_NO_ERROR; ++i) {}
}

static LnvResult gles3_sc_ensure_backing_(Gles3Device_ *d, Gles3Swapchain_ *sc, uint32_t w, uint32_t h)
{
    Gles3Fmt_ gm;
    LnvGLenum err;
    if (sc == NULL || w == 0u || h == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (sc->backing_tex != 0u && sc->backing_w == w && sc->backing_h == h) return LNV_OK;
    if (sc->backing_tex != 0u) {
        gles3_sc_on_delete_texture_(d, sc->backing_tex);
        d->gl.DeleteTextures(1, &sc->backing_tex);
        sc->backing_tex = 0u;
        sc->backing_w = 0u;
        sc->backing_h = 0u;
    }
    if (!gles3_map_format_(&d->probe, sc->format, &gm)) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3: unsupported swapchain backing format %u",
                                (unsigned)sc->format);
    }
    gles3_clear_errors_(d);
    d->gl.GenTextures(1, &sc->backing_tex);
    if (sc->backing_tex == 0u) return LNV_ERR_OUT_OF_MEMORY;
    gles3_sc_bind_texture_(d, 0u, LNV_GL_TEXTURE_2D, sc->backing_tex);
    d->gl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_BASE_LEVEL, 0);
    d->gl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MAX_LEVEL, 0);
    d->gl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MIN_FILTER, LNV_GL_NEAREST);
    d->gl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MAG_FILTER, LNV_GL_NEAREST);
    if (d->probe.has_tex_storage && d->gl.TexStorage2D != NULL) {
        d->gl.TexStorage2D(LNV_GL_TEXTURE_2D, 1, gm.internal_fmt, (LnvGLsizei)w, (LnvGLsizei)h);
    } else {
        d->gl.TexImage2D(LNV_GL_TEXTURE_2D, 0, (LnvGLint)gm.internal_fmt, (LnvGLsizei)w, (LnvGLsizei)h, 0,
                         gm.pixel_fmt, gm.pixel_type, NULL);
    }
    gles3_sc_bind_texture_(d, 0u, LNV_GL_TEXTURE_2D, 0u);
    err = d->gl.GetError();
    if (err != LNV_GL_NO_ERROR) {
        gles3_sc_on_delete_texture_(d, sc->backing_tex);
        d->gl.DeleteTextures(1, &sc->backing_tex);
        sc->backing_tex = 0u;
        return lnv_context_fail(d->ctx, err == LNV_GL_OUT_OF_MEMORY ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_IO,
                                "GLES3: failed to allocate swapchain backing texture (0x%x)", (unsigned)err);
    }
    sc->backing_w = w;
    sc->backing_h = h;
    return LNV_OK;
}

/* Promote previously direct-drawn FBO 0 pixels into sc->backing_tex (with Y-flip) so a later
 * pass in the same frame that needs depth/MRT/resolve composites seamlessly on top. */
static LnvResult gles3_sc_promote_direct_to_backing_(Gles3Device_ *d, Gles3Swapchain_ *sc)
{
    uint32_t aw = sc->width, ah = sc->height;
    LnvGLenum c0 = LNV_GL_COLOR_ATTACHMENT0;
    LnvGLenum ds;
    LnvGLenum filter;
    LnvResult r = LNV_OK;
    LnvResult cur_r;
    if (!sc->drew_direct_this_frame || sc->backing_tex == 0u) return LNV_OK;
    if (d->plat_ctx->swapchain_make_current == NULL) return LNV_ERR_UNSUPPORTED;
    r = d->plat_ctx->swapchain_make_current(d->plat_ctx, d->ctx, sc->plat_sc);
    if (r != LNV_OK) return r;
    gles3_sc_invalidate_all_(d);
    if (d->plat_ctx->swapchain_query_size != NULL) {
        (void)d->plat_ctx->swapchain_query_size(d->plat_ctx, sc->plat_sc, &aw, &ah);
    }
    if (aw == 0u) aw = sc->backing_w;
    if (ah == 0u) ah = sc->backing_h;

    gles3_sc_set_scissor_test_(d, false);
    if (!d->probe.is_es) d->gl.Disable(LNV_GL_FRAMEBUFFER_SRGB);
    d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
    d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->read_fbo);
    d->gl.FramebufferTexture2D(LNV_GL_DRAW_FRAMEBUFFER, c0, LNV_GL_TEXTURE_2D, sc->backing_tex, 0);
    d->gl.DrawBuffers(1, &c0);
    ds = d->gl.CheckFramebufferStatus(LNV_GL_DRAW_FRAMEBUFFER);
    if (ds != LNV_GL_FRAMEBUFFER_COMPLETE) {
        r = lnv_context_fail(d->ctx, LNV_ERR_IO,
                             "GLES3 swapchain promote: incomplete backing FBO (status=0x%x)", (unsigned)ds);
    } else {
        LnvGLenum err;
        gles3_clear_errors_(d);
        filter = (aw == sc->backing_w && ah == sc->backing_h) ? LNV_GL_NEAREST : LNV_GL_LINEAR;
        /* FBO 0 top (ah) -> backing_tex row 0 (Lunivect top); FBO 0 bottom (0) -> backing_tex row backing_h. */
        d->gl.BlitFramebuffer(0, 0, (LnvGLsizei)aw, (LnvGLsizei)ah,
                              0, (LnvGLsizei)sc->backing_h, (LnvGLsizei)sc->backing_w, 0,
                              LNV_GL_COLOR_BUFFER_BIT, filter);
        err = d->gl.GetError();
        if (err != LNV_GL_NO_ERROR) {
            r = lnv_context_fail(d->ctx, LNV_ERR_IO,
                                 "GLES3 swapchain promote: glBlitFramebuffer failed (0x%x)", (unsigned)err);
        }
    }
    d->gl.FramebufferTexture2D(LNV_GL_DRAW_FRAMEBUFFER, c0, LNV_GL_TEXTURE_2D, 0u, 0);
    d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
    d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
    sc->drew_direct_this_frame = false;
    sc->has_backing_content = (r == LNV_OK);
    cur_r = gles3_ensure_current_(d);
    return (r != LNV_OK) ? r : cur_r;
}

static uint16_t gles3_f32_to_f16_(float f)
{
    uint32_t bits = 0u;
    uint32_t sign, exp, mant;
    memcpy(&bits, &f, sizeof(bits));
    sign = (bits >> 16u) & 0x8000u;
    exp = (bits >> 23u) & 0xFFu;
    mant = bits & 0x007FFFFFu;
    if (exp == 0xFFu) {
        return (uint16_t)(sign | 0x7C00u | (mant != 0u ? (0x0200u | (mant >> 13u)) : 0u));
    }
    if (exp > 142u) {
        return (uint16_t)(sign | 0x7C00u);
    }
    if (exp < 113u) {
        if (exp < 103u) return (uint16_t)sign;
        mant |= 0x00800000u;
        {
            uint32_t shift = 113u - exp;
            uint32_t sub = mant >> (shift + 13u);
            uint32_t rem = mant & ((1u << (shift + 13u)) - 1u);
            uint32_t half = 1u << (shift + 12u);
            if (rem > half || (rem == half && (sub & 1u) != 0u)) sub++;
            return (uint16_t)(sign | sub);
        }
    }
    {
        uint32_t h_exp = (exp - 112u) << 10u;
        uint32_t h_mant = mant >> 13u;
        uint32_t rem = mant & 0x1FFFu;
        if (rem > 0x1000u || (rem == 0x1000u && (h_mant & 1u) != 0u)) {
            h_mant++;
            if (h_mant == 0x400u) {
                h_mant = 0u;
                h_exp += 0x400u;
            }
        }
        return (uint16_t)(sign | h_exp | h_mant);
    }
}

static LnvGLenum gles3_check_err_(Gles3Device_ *d)
{
    return d->gl.GetError();
}

static LnvGLenum gles3_buffer_target_(LnvGpuBufferUsage usage, LnvGpuMemory mem)
{
    if (mem == LNV_GPU_MEMORY_READBACK) return LNV_GL_PIXEL_PACK_BUFFER;
    if ((usage & LNV_GPU_BUFFER_UNIFORM) != 0u) return LNV_GL_UNIFORM_BUFFER;
    if ((usage & LNV_GPU_BUFFER_INDEX) != 0u) return LNV_GL_ELEMENT_ARRAY_BUFFER;
    return LNV_GL_ARRAY_BUFFER;
}

static LnvGLenum gles3_buffer_usage_(LnvGpuMemory mem)
{
    if (mem == LNV_GPU_MEMORY_READBACK) return LNV_GL_STREAM_READ;
    if (mem == LNV_GPU_MEMORY_UPLOAD) return LNV_GL_DYNAMIC_DRAW;
    return LNV_GL_STATIC_DRAW;
}

/* ==== Buffers ================================================================================= */

static void *gles3_zalloc_(const LnvAllocator *a, size_t size, size_t align)
{
    void *p = lnv_alloc(a, size, align);
    if (p != NULL) memset(p, 0, size);
    return p;
}

static LnvResult gles3_buffer_create_(void *self, const LnvGpuBufferDesc *desc, const void *initial_data,
                                      LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b;
    Gles3SavedGlState_ saved;
    bool owns_save;
    LnvGLenum err;
    LnvResult r = LNV_OK;
    b = (Gles3Buffer_ *)gles3_zalloc_(d->alloc, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
    if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;

    b->size = desc->byte_size;
    b->usage = desc->usage;
    b->memory = desc->memory;
    b->target = gles3_buffer_target_(desc->usage, desc->memory);

    r = gles3_ensure_current_(d);
    if (r != LNV_OK) {
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        return r;
    }
    owns_save = gles3_embed_enter_(d, &saved, false, "buffer_create");
    gles3_clear_errors_(d);
    d->gl.GenBuffers(1, &b->id);
    if (b->id == 0u) {
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        r = LNV_ERR_OUT_OF_MEMORY;
        goto done;
    }
    gles3_sc_bind_buffer_(d, b->target, b->id);
    d->gl.BufferData(b->target, (LnvGLsizeiptr)desc->byte_size, initial_data, gles3_buffer_usage_(desc->memory));
    gles3_sc_bind_buffer_(d, b->target, 0u);
    err = gles3_check_err_(d);
    if (err != LNV_GL_NO_ERROR) {
        d->gl.DeleteBuffers(1, &b->id);
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        r = err == LNV_GL_OUT_OF_MEMORY ? LNV_ERR_OUT_OF_MEMORY
                                        : lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 buffer_create GL error 0x%x", err);
        goto done;
    }
    *out = (LnvGpuNative)(uintptr_t)b;
done:
    gles3_embed_leave_(d, &saved, owns_save, "buffer_create");
    return r;
}

static LnvResult gles3_upload_buffer_create_(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b;
    Gles3SavedGlState_ saved;
    bool owns_save;
    LnvGLenum err;
    LnvResult r = LNV_OK;
    if (size > (uint64_t)SIZE_MAX) return LNV_ERR_OUT_OF_MEMORY;
    b = (Gles3Buffer_ *)gles3_zalloc_(d->alloc, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
    if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;
    b->cpu_upload = (unsigned char *)lnv_alloc(d->alloc, (size_t)size, 16u);
    if (b->cpu_upload == NULL) {
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    b->size = size;
    b->usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_INDEX | LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_SRC;
    b->memory = LNV_GPU_MEMORY_UPLOAD;
    b->target = LNV_GL_COPY_READ_BUFFER;

    r = gles3_ensure_current_(d);
    if (r != LNV_OK) {
        lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        return r;
    }
    owns_save = gles3_embed_enter_(d, &saved, false, "upload_buffer_create");
    gles3_clear_errors_(d);
    d->gl.GenBuffers(1, &b->id);
    if (b->id == 0u) {
        lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        r = LNV_ERR_OUT_OF_MEMORY;
        goto done;
    }
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, b->id);
    d->gl.BufferData(LNV_GL_COPY_READ_BUFFER, (LnvGLsizeiptr)size, NULL, LNV_GL_STREAM_DRAW);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
    err = gles3_check_err_(d);
    if (err != LNV_GL_NO_ERROR) {
        d->gl.DeleteBuffers(1, &b->id);
        lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        r = err == LNV_GL_OUT_OF_MEMORY ? LNV_ERR_OUT_OF_MEMORY
                                        : lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 upload_buffer GL error 0x%x", err);
        goto done;
    }
    *out = (LnvGpuNative)(uintptr_t)b;
    *out_mapped = b->cpu_upload;
done:
    gles3_embed_leave_(d, &saved, owns_save, "upload_buffer_create");
    return r;
}

static void gles3_upload_flush_(void *self, LnvGpuNative native, uint64_t offset, uint64_t size)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b = (Gles3Buffer_ *)(uintptr_t)native;
    Gles3SavedGlState_ saved;
    bool owns_save;
    if (b == NULL || b->cpu_upload == NULL || size == 0u) return;
    if (gles3_ensure_current_(d) != LNV_OK) return;
    owns_save = gles3_embed_enter_(d, &saved, false, "upload_flush");
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, b->id);
    d->gl.BufferSubData(LNV_GL_COPY_READ_BUFFER, (LnvGLintptr)offset, (LnvGLsizeiptr)size, b->cpu_upload + offset);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
    gles3_embed_leave_(d, &saved, owns_save, "upload_flush");
}

static void gles3_buffer_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b = (Gles3Buffer_ *)(uintptr_t)native;
    if (b == NULL) return;
    if (b->id != 0u && gles3_ensure_current_(d) == LNV_OK) {
        Gles3SavedGlState_ saved;
        bool owns_save = gles3_embed_enter_(d, &saved, false, "buffer_destroy");
        gles3_sc_on_delete_buffer_(d, b->id);
        d->gl.DeleteBuffers(1, &b->id);
        gles3_embed_leave_(d, &saved, owns_save, "buffer_destroy");
    }
    if (b->cpu_upload != NULL) lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
    lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
}

static LnvResult gles3_buffer_read_(void *self, LnvGpuNative native, uint64_t offset, void *dst, uint64_t size)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b = (Gles3Buffer_ *)(uintptr_t)native;
    Gles3SavedGlState_ saved;
    bool owns_save;
    void *mapped;
    LnvResult r = LNV_OK;
    if (b == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (size == 0u) return LNV_OK;
    if (b->cpu_upload != NULL) {
        memcpy(dst, b->cpu_upload + offset, (size_t)size);
        return LNV_OK;
    }
    r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;
    owns_save = gles3_embed_enter_(d, &saved, false, "buffer_read");
    gles3_clear_errors_(d);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, b->id);
    mapped = d->gl.MapBufferRange(LNV_GL_COPY_READ_BUFFER, (LnvGLintptr)offset, (LnvGLsizeiptr)size,
                                  LNV_GL_MAP_READ_BIT);
    if (mapped == NULL) {
        LnvGLenum err = gles3_check_err_(d);
        d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
        r = lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 buffer_read MapBufferRange failed (0x%x)", err);
        goto done;
    }
    memcpy(dst, mapped, (size_t)size);
    (void)d->gl.UnmapBuffer(LNV_GL_COPY_READ_BUFFER);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
done:
    gles3_embed_leave_(d, &saved, owns_save, "buffer_read");
    return r;
}

/* ==== Textures ================================================================================ */

static void gles3_upload_subimage_(Gles3Device_ *d, const Gles3Texture_ *t, uint32_t mip, uint32_t layer,
                                   uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                   uint32_t row_pitch, const void *pixels_or_offset)
{
    bool unaligned_pitch = (row_pitch != 0u && t->fmt.bpp != 0u && (row_pitch % t->fmt.bpp) != 0u);
    uint32_t row_pixels = (!unaligned_pitch && row_pitch != 0u && t->fmt.bpp != 0u)
                              ? (row_pitch / t->fmt.bpp)
                              : 0u;
    d->gl.PixelStorei(LNV_GL_UNPACK_ALIGNMENT, 1);
    d->gl.PixelStorei(LNV_GL_UNPACK_ROW_LENGTH, (LnvGLint)row_pixels);
    d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_ROWS, 0);
    d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_PIXELS, 0);
    d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_IMAGES, 0);
    d->gl.PixelStorei(LNV_GL_UNPACK_IMAGE_HEIGHT, 0);

    gles3_sc_bind_texture_(d, 0u, t->target, t->id);
    if (unaligned_pitch && pixels_or_offset != NULL) {
        /* Client initial data allows arbitrary byte row_pitch >= width * bpp (40#1). */
        const unsigned char *base = (const unsigned char *)pixels_or_offset;
        uint32_t row;
        for (row = 0u; row < h; ++row) {
            const void *row_ptr = base + (size_t)row * (size_t)row_pitch;
            if (t->target == LNV_GL_TEXTURE_2D) {
                d->gl.TexSubImage2D(LNV_GL_TEXTURE_2D, (LnvGLint)mip, (LnvGLint)x, (LnvGLint)(y + row),
                                    (LnvGLsizei)w, 1, t->fmt.pixel_fmt, t->fmt.pixel_type, row_ptr);
            } else if (t->target == LNV_GL_TEXTURE_CUBE_MAP) {
                LnvGLenum face = LNV_GL_TEXTURE_CUBE_MAP_POSITIVE_X + (LnvGLenum)layer;
                d->gl.TexSubImage2D(face, (LnvGLint)mip, (LnvGLint)x, (LnvGLint)(y + row),
                                    (LnvGLsizei)w, 1, t->fmt.pixel_fmt, t->fmt.pixel_type, row_ptr);
            } else {
                d->gl.TexSubImage3D(t->target, (LnvGLint)mip, (LnvGLint)x, (LnvGLint)(y + row), (LnvGLint)layer,
                                    (LnvGLsizei)w, 1, 1, t->fmt.pixel_fmt, t->fmt.pixel_type, row_ptr);
            }
        }
    } else if (t->target == LNV_GL_TEXTURE_2D) {
        d->gl.TexSubImage2D(LNV_GL_TEXTURE_2D, (LnvGLint)mip, (LnvGLint)x, (LnvGLint)y,
                            (LnvGLsizei)w, (LnvGLsizei)h, t->fmt.pixel_fmt, t->fmt.pixel_type, pixels_or_offset);
    } else if (t->target == LNV_GL_TEXTURE_CUBE_MAP) {
        LnvGLenum face = LNV_GL_TEXTURE_CUBE_MAP_POSITIVE_X + (LnvGLenum)layer;
        d->gl.TexSubImage2D(face, (LnvGLint)mip, (LnvGLint)x, (LnvGLint)y,
                            (LnvGLsizei)w, (LnvGLsizei)h, t->fmt.pixel_fmt, t->fmt.pixel_type, pixels_or_offset);
    } else {
        d->gl.TexSubImage3D(t->target, (LnvGLint)mip, (LnvGLint)x, (LnvGLint)y, (LnvGLint)layer,
                            (LnvGLsizei)w, (LnvGLsizei)h, 1, t->fmt.pixel_fmt, t->fmt.pixel_type, pixels_or_offset);
    }
    gles3_sc_bind_texture_(d, 0u, t->target, 0u);
    d->gl.PixelStorei(LNV_GL_UNPACK_ROW_LENGTH, 0);
}

static LnvResult gles3_texture_create_impl_(void *self, const LnvGpuTextureDesc *desc,
                                            const LnvGpuTextureData *initial, LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Texture_ *t;
    Gles3Fmt_ gm;
    LnvGLenum err;
    uint32_t mips = desc->mip_levels ? desc->mip_levels : 1u;
    uint32_t layers = desc->array_layers ? desc->array_layers : 1u;
    uint32_t samples = desc->sample_count ? desc->sample_count : 1u;

    if (!gles3_map_format_(&d->probe, desc->format, &gm)) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3 texture_create: unsupported format %u",
                                (unsigned)desc->format);
    }
    if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3 texture_create: CUBE_ARRAY not yet enabled");
    }

    t = (Gles3Texture_ *)gles3_zalloc_(d->alloc, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
    if (t == NULL) return LNV_ERR_OUT_OF_MEMORY;
    t->desc = *desc;
    t->desc.mip_levels = mips;
    t->desc.array_layers = layers;
    t->desc.sample_count = samples;
    t->fmt = gm;

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) {
            lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
            return cr;
        }
    }
    if (d->is_embedded) gles3_sc_invalidate_all_(d);
    gles3_clear_errors_(d);
    if (samples > 1u) {
        /* MSAA attachment: GLES 3.0 core supports multisampled Renderbuffers (glTexStorage2DMultisample is ES 3.1). */
        t->is_rbo = true;
        t->target = LNV_GL_RENDERBUFFER;
        d->gl.GenRenderbuffers(1, &t->id);
        if (t->id == 0u) {
            lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        d->gl.BindRenderbuffer(LNV_GL_RENDERBUFFER, t->id);
        d->gl.RenderbufferStorageMultisample(LNV_GL_RENDERBUFFER, (LnvGLsizei)samples, gm.internal_fmt,
                                             (LnvGLsizei)desc->width, (LnvGLsizei)desc->height);
        d->gl.BindRenderbuffer(LNV_GL_RENDERBUFFER, 0u);
    } else {
        if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) t->target = LNV_GL_TEXTURE_2D_ARRAY;
        else if (desc->dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE) t->target = LNV_GL_TEXTURE_CUBE_MAP;
        else t->target = LNV_GL_TEXTURE_2D;

        d->gl.GenTextures(1, &t->id);
        if (t->id == 0u) {
            lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        gles3_sc_bind_texture_(d, 0u, t->target, t->id);
        d->gl.TexParameteri(t->target, LNV_GL_TEXTURE_BASE_LEVEL, 0);
        d->gl.TexParameteri(t->target, LNV_GL_TEXTURE_MAX_LEVEL, (LnvGLint)(mips - 1u));
        d->gl.TexParameteri(t->target, LNV_GL_TEXTURE_MIN_FILTER, LNV_GL_NEAREST);
        d->gl.TexParameteri(t->target, LNV_GL_TEXTURE_MAG_FILTER, LNV_GL_NEAREST);

        if (d->probe.has_tex_storage && gm.internal_fmt != LNV_GL_BGRA) {
            if (t->target == LNV_GL_TEXTURE_2D || t->target == LNV_GL_TEXTURE_CUBE_MAP) {
                d->gl.TexStorage2D(t->target, (LnvGLsizei)mips, gm.internal_fmt,
                                   (LnvGLsizei)desc->width, (LnvGLsizei)desc->height);
            } else {
                d->gl.TexStorage3D(t->target, (LnvGLsizei)mips, gm.internal_fmt,
                                   (LnvGLsizei)desc->width, (LnvGLsizei)desc->height, (LnvGLsizei)layers);
            }
        } else {
            uint32_t m;
            for (m = 0u; m < mips; ++m) {
                uint32_t mw = desc->width >> m;
                uint32_t mh = desc->height >> m;
                if (mw == 0u) mw = 1u;
                if (mh == 0u) mh = 1u;
                if (t->target == LNV_GL_TEXTURE_2D) {
                    d->gl.TexImage2D(LNV_GL_TEXTURE_2D, (LnvGLint)m, (LnvGLint)gm.internal_fmt,
                                     (LnvGLsizei)mw, (LnvGLsizei)mh, 0, gm.pixel_fmt, gm.pixel_type, NULL);
                } else if (t->target == LNV_GL_TEXTURE_CUBE_MAP) {
                    uint32_t face;
                    for (face = 0u; face < 6u; ++face) {
                        d->gl.TexImage2D(LNV_GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, (LnvGLint)m,
                                         (LnvGLint)gm.internal_fmt, (LnvGLsizei)mw, (LnvGLsizei)mh, 0,
                                         gm.pixel_fmt, gm.pixel_type, NULL);
                    }
                } else {
                    d->gl.TexImage3D(t->target, (LnvGLint)m, (LnvGLint)gm.internal_fmt,
                                     (LnvGLsizei)mw, (LnvGLsizei)mh, (LnvGLsizei)layers, 0,
                                     gm.pixel_fmt, gm.pixel_type, NULL);
                }
            }
        }
        gles3_sc_bind_texture_(d, 0u, t->target, 0u);
    }

    err = gles3_check_err_(d);
    if (err != LNV_GL_NO_ERROR) {
        if (t->is_rbo) d->gl.DeleteRenderbuffers(1, &t->id);
        else d->gl.DeleteTextures(1, &t->id);
        lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
        return err == LNV_GL_OUT_OF_MEMORY ? LNV_ERR_OUT_OF_MEMORY
                                           : lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 texture_create GL error 0x%x", err);
    }

    if (initial != NULL && !t->is_rbo) {
        uint32_t ly;
        d->gl.BindBuffer(LNV_GL_PIXEL_UNPACK_BUFFER, 0u);
        for (ly = 0u; ly < layers; ++ly) {
            if (initial[ly].data != NULL) {
                gles3_upload_subimage_(d, t, 0u, ly, 0u, 0u, desc->width, desc->height,
                                       initial[ly].row_pitch, initial[ly].data);
            }
        }
    }

    *out = (LnvGpuNative)(uintptr_t)t;
    return LNV_OK;
}

static LnvResult gles3_texture_create_(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                       LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3SavedGlState_ saved;
    bool owns_save;
    LnvResult r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;
    owns_save = gles3_embed_enter_(d, &saved, false, "texture_create");
    r = gles3_texture_create_impl_(self, desc, initial, out);
    gles3_embed_leave_(d, &saved, owns_save, "texture_create");
    return r;
}

static void gles3_texture_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Texture_ *t = (Gles3Texture_ *)(uintptr_t)native;
    if (t == NULL) return;
    if (t->is_imported) {
        lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
        return;
    }
    if (t->id != 0u && gles3_ensure_current_(d) == LNV_OK) {
        Gles3SavedGlState_ saved;
        bool owns_save = gles3_embed_enter_(d, &saved, false, "texture_destroy");
        if (t->is_rbo) {
            d->gl.DeleteRenderbuffers(1, &t->id);
        } else {
            gles3_sc_on_delete_texture_(d, t->id);
            d->gl.DeleteTextures(1, &t->id);
        }
        gles3_embed_leave_(d, &saved, owns_save, "texture_destroy");
    }
    lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
}

/* ==== Samplers ================================================================================ */

static LnvGLenum gles3_wrap_(LnvGpuAddressMode m)
{
    switch (m) {
    case LNV_GPU_ADDRESS_REPEAT: return LNV_GL_REPEAT;
    case LNV_GPU_ADDRESS_MIRROR_REPEAT: return LNV_GL_MIRRORED_REPEAT;
    default: return LNV_GL_CLAMP_TO_EDGE;
    }
}

static LnvGLenum gles3_compare_(LnvGpuCompareOp op)
{
    switch (op) {
    case LNV_GPU_COMPARE_NEVER: return LNV_GL_NEVER;
    case LNV_GPU_COMPARE_LESS: return LNV_GL_LESS;
    case LNV_GPU_COMPARE_EQUAL: return LNV_GL_EQUAL;
    case LNV_GPU_COMPARE_LESS_EQUAL: return LNV_GL_LEQUAL;
    case LNV_GPU_COMPARE_GREATER: return LNV_GL_GREATER;
    case LNV_GPU_COMPARE_NOT_EQUAL: return LNV_GL_NOTEQUAL;
    case LNV_GPU_COMPARE_GREATER_EQUAL: return LNV_GL_GEQUAL;
    default: return LNV_GL_ALWAYS;
    }
}

static LnvResult gles3_sampler_create_(void *self, const LnvGpuSamplerDesc *desc, LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Sampler_ *s;
    LnvGLenum min_f, mag_f;
    s = (Gles3Sampler_ *)gles3_zalloc_(d->alloc, sizeof(*s), LNV_ALIGNOF(Gles3Sampler_));
    if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) {
            lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Sampler_));
            return cr;
        }
    }
    if (d->is_embedded) {
        Gles3SavedGlState_ saved;
        bool owns_save = gles3_embed_enter_(d, &saved, false, "sampler_create");
        d->gl.GenSamplers(1, &s->id);
        if (s->id == 0u) {
            gles3_embed_leave_(d, &saved, owns_save, "sampler_create");
            lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Sampler_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        mag_f = (desc->mag_filter == LNV_GPU_FILTER_LINEAR) ? LNV_GL_LINEAR : LNV_GL_NEAREST;
        if (desc->min_filter == LNV_GPU_FILTER_LINEAR) {
            min_f = (desc->mip_filter == LNV_GPU_FILTER_LINEAR) ? LNV_GL_LINEAR_MIPMAP_LINEAR : LNV_GL_LINEAR_MIPMAP_NEAREST;
        } else {
            min_f = (desc->mip_filter == LNV_GPU_FILTER_LINEAR) ? LNV_GL_NEAREST_MIPMAP_LINEAR : LNV_GL_NEAREST_MIPMAP_NEAREST;
        }
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_MIN_FILTER, (LnvGLint)min_f);
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_MAG_FILTER, (LnvGLint)mag_f);
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_WRAP_S, (LnvGLint)gles3_wrap_(desc->address_u));
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_WRAP_T, (LnvGLint)gles3_wrap_(desc->address_v));
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_WRAP_R, (LnvGLint)gles3_wrap_(desc->address_w));
        d->gl.SamplerParameterf(s->id, LNV_GL_TEXTURE_MIN_LOD, desc->min_lod);
        d->gl.SamplerParameterf(s->id, LNV_GL_TEXTURE_MAX_LOD, desc->max_lod);
        if (desc->compare != 0u) {
            d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_COMPARE_MODE, (LnvGLint)LNV_GL_COMPARE_REF_TO_TEXTURE);
            d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_COMPARE_FUNC, (LnvGLint)gles3_compare_(desc->compare));
        } else {
            d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_COMPARE_MODE, (LnvGLint)LNV_GL_NONE);
        }
        if (d->probe.has_anisotropy) {
            uint32_t aniso = desc->max_anisotropy ? desc->max_anisotropy : 1u;
            if (aniso > d->caps.max_anisotropy) aniso = d->caps.max_anisotropy;
            d->gl.SamplerParameterf(s->id, LNV_GL_TEXTURE_MAX_ANISOTROPY_EXT, (LnvGLfloat)aniso);
        }
        gles3_embed_leave_(d, &saved, owns_save, "sampler_create");
        *out = (LnvGpuNative)(uintptr_t)s;
        return LNV_OK;
    }
    d->gl.GenSamplers(1, &s->id);
    if (s->id == 0u) {
        lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Sampler_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    mag_f = (desc->mag_filter == LNV_GPU_FILTER_LINEAR) ? LNV_GL_LINEAR : LNV_GL_NEAREST;
    if (desc->min_filter == LNV_GPU_FILTER_LINEAR) {
        min_f = (desc->mip_filter == LNV_GPU_FILTER_LINEAR) ? LNV_GL_LINEAR_MIPMAP_LINEAR : LNV_GL_LINEAR_MIPMAP_NEAREST;
    } else {
        min_f = (desc->mip_filter == LNV_GPU_FILTER_LINEAR) ? LNV_GL_NEAREST_MIPMAP_LINEAR : LNV_GL_NEAREST_MIPMAP_NEAREST;
    }
    d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_MIN_FILTER, (LnvGLint)min_f);
    d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_MAG_FILTER, (LnvGLint)mag_f);
    d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_WRAP_S, (LnvGLint)gles3_wrap_(desc->address_u));
    d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_WRAP_T, (LnvGLint)gles3_wrap_(desc->address_v));
    d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_WRAP_R, (LnvGLint)gles3_wrap_(desc->address_w));
    d->gl.SamplerParameterf(s->id, LNV_GL_TEXTURE_MIN_LOD, desc->min_lod);
    d->gl.SamplerParameterf(s->id, LNV_GL_TEXTURE_MAX_LOD, desc->max_lod);
    if (desc->compare != 0u) {
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_COMPARE_MODE, (LnvGLint)LNV_GL_COMPARE_REF_TO_TEXTURE);
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_COMPARE_FUNC, (LnvGLint)gles3_compare_(desc->compare));
    } else {
        d->gl.SamplerParameteri(s->id, LNV_GL_TEXTURE_COMPARE_MODE, (LnvGLint)LNV_GL_NONE);
    }
    if (d->probe.has_anisotropy) {
        uint32_t aniso = desc->max_anisotropy ? desc->max_anisotropy : 1u;
        if (aniso > d->caps.max_anisotropy) aniso = d->caps.max_anisotropy;
        d->gl.SamplerParameterf(s->id, LNV_GL_TEXTURE_MAX_ANISOTROPY_EXT, (LnvGLfloat)aniso);
    }

    *out = (LnvGpuNative)(uintptr_t)s;
    return LNV_OK;
}

static void gles3_sampler_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Sampler_ *s = (Gles3Sampler_ *)(uintptr_t)native;
    if (s == NULL) return;
    if (s->id != 0u && gles3_ensure_current_(d) == LNV_OK) {
        Gles3SavedGlState_ saved;
        bool owns_save = gles3_embed_enter_(d, &saved, false, "sampler_destroy");
        gles3_sc_on_delete_sampler_(d, s->id);
        d->gl.DeleteSamplers(1, &s->id);
        gles3_embed_leave_(d, &saved, owns_save, "sampler_destroy");
    }
    lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Sampler_));
}

/* ==== Shaders & Pipelines (Part 2 / 3b) ======================================================= */

static LnvGLenum gles3_topology_(LnvGpuTopology t)
{
    switch (t) {
    case LNV_GPU_TOPOLOGY_TRIANGLE_STRIP: return LNV_GL_TRIANGLE_STRIP;
    case LNV_GPU_TOPOLOGY_LINE_LIST: return LNV_GL_LINES;
    case LNV_GPU_TOPOLOGY_LINE_STRIP: return LNV_GL_LINE_STRIP;
    case LNV_GPU_TOPOLOGY_POINT_LIST: return LNV_GL_POINTS;
    default: return LNV_GL_TRIANGLES;
    }
}

static LnvGLenum gles3_blend_factor_(LnvGpuBlendFactor f)
{
    switch (f) {
    case LNV_GPU_BLEND_ZERO: return LNV_GL_ZERO;
    case LNV_GPU_BLEND_ONE: return LNV_GL_ONE;
    case LNV_GPU_BLEND_SRC_COLOR: return LNV_GL_SRC_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_COLOR: return LNV_GL_ONE_MINUS_SRC_COLOR;
    case LNV_GPU_BLEND_SRC_ALPHA: return LNV_GL_SRC_ALPHA;
    case LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA: return LNV_GL_ONE_MINUS_SRC_ALPHA;
    case LNV_GPU_BLEND_DST_COLOR: return LNV_GL_DST_COLOR;
    case LNV_GPU_BLEND_ONE_MINUS_DST_COLOR: return LNV_GL_ONE_MINUS_DST_COLOR;
    case LNV_GPU_BLEND_DST_ALPHA: return LNV_GL_DST_ALPHA;
    case LNV_GPU_BLEND_ONE_MINUS_DST_ALPHA: return LNV_GL_ONE_MINUS_DST_ALPHA;
    default: return LNV_GL_ONE;
    }
}

static LnvGLenum gles3_blend_op_(LnvGpuBlendOp op)
{
    switch (op) {
    case LNV_GPU_BLEND_OP_SUBTRACT: return LNV_GL_FUNC_SUBTRACT;
    case LNV_GPU_BLEND_OP_REVERSE_SUBTRACT: return LNV_GL_FUNC_REVERSE_SUBTRACT;
    case LNV_GPU_BLEND_OP_MIN: return LNV_GL_MIN;
    case LNV_GPU_BLEND_OP_MAX: return LNV_GL_MAX;
    default: return LNV_GL_FUNC_ADD;
    }
}

static LnvGLenum gles3_stencil_op_(LnvGpuStencilOp op)
{
    switch (op) {
    case LNV_GPU_STENCIL_ZERO: return LNV_GL_ZERO;
    case LNV_GPU_STENCIL_REPLACE: return LNV_GL_REPLACE;
    case LNV_GPU_STENCIL_INCR_CLAMP: return LNV_GL_INCR;
    case LNV_GPU_STENCIL_DECR_CLAMP: return LNV_GL_DECR;
    case LNV_GPU_STENCIL_INVERT: return LNV_GL_INVERT;
    case LNV_GPU_STENCIL_INCR_WRAP: return LNV_GL_INCR_WRAP;
    case LNV_GPU_STENCIL_DECR_WRAP: return LNV_GL_DECR_WRAP;
    default: return LNV_GL_KEEP;
    }
}

static bool gles3_is_tex_kind_(LnvGpuBindingKind k)
{
    return k == LNV_GPU_BINDING_TEXTURE || k == LNV_GPU_BINDING_TEXTURE_ARRAY ||
           k == LNV_GPU_BINDING_TEXTURE_CUBE || k == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY;
}

static LnvResult gles3_compile_shader_obj_(Gles3Device_ *d, LnvGLenum gl_stage, const char *src, size_t len,
                                           const char *label, LnvGLuint *out_id)
{
    LnvGLuint id;
    LnvGLint ok = 0;
    LnvGLint gl_len = (LnvGLint)len;
    const LnvGLchar *ptrs[1];

    *out_id = 0u;
    id = d->gl.CreateShader(gl_stage);
    if (id == 0u) return LNV_ERR_OUT_OF_MEMORY;
    ptrs[0] = (const LnvGLchar *)src;
    d->gl.ShaderSource(id, 1, ptrs, &gl_len);
    d->gl.CompileShader(id);
    d->gl.GetShaderiv(id, LNV_GL_COMPILE_STATUS, &ok);
    if (ok == 0) {
        char log_buf[1024];
        LnvGLsizei out_len = 0;
        memset(log_buf, 0, sizeof(log_buf));
        d->gl.GetShaderInfoLog(id, (LnvGLsizei)(sizeof(log_buf) - 1u), &out_len, log_buf);
        d->gl.DeleteShader(id);
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "GLES3 shader compile (%s): %s",
                                label ? label : "unnamed", log_buf);
    }
    *out_id = id;
    return LNV_OK;
}

static LnvResult gles3_shader_create_(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Shader_ *s;
    LnvGLenum gl_stage;
    LnvResult r;

    if (desc->format != d->caps.shader_format) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "GLES3 shader_create: format %u does not match device format %u",
                                (unsigned)desc->format, (unsigned)d->caps.shader_format);
    }
    if (desc->stage == LNV_GPU_STAGE_VERTEX) gl_stage = LNV_GL_VERTEX_SHADER;
    else if (desc->stage == LNV_GPU_STAGE_FRAGMENT) gl_stage = LNV_GL_FRAGMENT_SHADER;
    else return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3 shader_create: unsupported stage %u",
                                 (unsigned)desc->stage);

    if (desc->code == NULL || desc->code_size == 0u || desc->code_size > (size_t)INT32_MAX) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    s = (Gles3Shader_ *)gles3_zalloc_(d->alloc, sizeof(*s), LNV_ALIGNOF(Gles3Shader_));
    if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;
    s->stage = desc->stage;
    s->binding_count = desc->binding_count <= LNV_GPU_MAX_SHADER_BINDINGS ? desc->binding_count
                                                                          : LNV_GPU_MAX_SHADER_BINDINGS;
    if (s->binding_count > 0u && desc->bindings != NULL) {
        memcpy(s->bindings, desc->bindings, (size_t)s->binding_count * sizeof(LnvGpuBindingDecl));
    }

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) {
            lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Shader_));
            return cr;
        }
    }
    {
        Gles3SavedGlState_ saved;
        bool owns_save = gles3_embed_enter_(d, &saved, false, "shader_create");
        r = gles3_compile_shader_obj_(d, gl_stage, (const char *)desc->code, desc->code_size, desc->debug_name, &s->id);
        gles3_embed_leave_(d, &saved, owns_save, "shader_create");
    }
    if (r != LNV_OK) {
        lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Shader_));
        return r;
    }
    *out = (LnvGpuNative)(uintptr_t)s;
    return LNV_OK;
}

static void gles3_shader_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Shader_ *s = (Gles3Shader_ *)(uintptr_t)native;
    if (s == NULL) return;
    if (s->id != 0u && gles3_ensure_current_(d) == LNV_OK) {
        Gles3SavedGlState_ saved;
        bool owns_save = gles3_embed_enter_(d, &saved, false, "shader_destroy");
        d->gl.DeleteShader(s->id);
        gles3_embed_leave_(d, &saved, owns_save, "shader_destroy");
    }
    lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Shader_));
}

static bool gles3_find_binding_by_slot_(const Gles3Shader_ *sh, bool want_ubo, bool want_tex, bool want_smp,
                                        uint32_t slot, uint8_t *out_group, uint8_t *out_binding)
{
    uint32_t i;
    if (sh == NULL) return false;
    for (i = 0u; i < sh->binding_count; ++i) {
        const LnvGpuBindingDecl *b = &sh->bindings[i];
        if (b->slot != slot) continue;
        if (want_ubo && b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
            *out_group = (uint8_t)b->group;
            *out_binding = (uint8_t)b->binding;
            return true;
        }
        if (want_tex && gles3_is_tex_kind_(b->kind)) {
            *out_group = (uint8_t)b->group;
            *out_binding = (uint8_t)b->binding;
            return true;
        }
        if (want_smp && b->kind == LNV_GPU_BINDING_SAMPLER) {
            *out_group = (uint8_t)b->group;
            *out_binding = (uint8_t)b->binding;
            return true;
        }
    }
    return false;
}

static bool gles3_parse_combined_sampler_name_(const char *name, char *out_stage, uint32_t *out_t, uint32_t *out_s)
{
    const char *p = name;
    unsigned long tv = 0ul, sv = 0ul;
    if (strncmp(p, "lnv_s_", 6u) != 0) return false;
    p += 6u;
    if (*p != 'v' && *p != 'f') return false;
    *out_stage = *p++;
    if (p[0] != '_' || p[1] != 't') return false;
    p += 2u;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') {
        tv = tv * 10ul + (unsigned long)(*p - '0');
        ++p;
    }
    if (p[0] != '_' || p[1] != 's') return false;
    p += 2u;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') {
        sv = sv * 10ul + (unsigned long)(*p - '0');
        ++p;
    }
    if (*p != '\0' && *p != '[') return false;
    *out_t = (uint32_t)tv;
    *out_s = (uint32_t)sv;
    return true;
}

static LnvResult gles3_ensure_dummy_fs_(Gles3Device_ *d)
{
    const char *src;
    if (d->dummy_fs != 0u) return LNV_OK;
    src = d->probe.is_es ? "#version 300 es\nvoid main() {}\n" : "#version 330 core\nvoid main() {}\n";
    return gles3_compile_shader_obj_(d, LNV_GL_FRAGMENT_SHADER, src, strlen(src), "lnv_dummy_depth_fs", &d->dummy_fs);
}

static LnvResult gles3_pipeline_create_impl_(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vs_nat,
                                             LnvGpuNative fs_nat, LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    const Gles3Shader_ *vs = (const Gles3Shader_ *)(uintptr_t)vs_nat;
    const Gles3Shader_ *fs = (const Gles3Shader_ *)(uintptr_t)fs_nat;
    Gles3Pipeline_ *p;
    LnvGLuint prog;
    LnvGLint ok = 0;
    uint32_t slot;

    if (vs == NULL) return LNV_ERR_INVALID_ARGUMENT;
    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) return cr;
    }
    if (d->is_embedded) gles3_sc_invalidate_all_(d);

    if (fs == NULL) {
        LnvResult dr = gles3_ensure_dummy_fs_(d);
        if (dr != LNV_OK) return dr;
    }

    p = (Gles3Pipeline_ *)gles3_zalloc_(d->alloc, sizeof(*p), LNV_ALIGNOF(Gles3Pipeline_));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;

    prog = d->gl.CreateProgram();
    if (prog == 0u) {
        lnv_free(d->alloc, p, sizeof(*p), LNV_ALIGNOF(Gles3Pipeline_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    d->gl.AttachShader(prog, vs->id);
    d->gl.AttachShader(prog, fs != NULL ? fs->id : d->dummy_fs);
    d->gl.LinkProgram(prog);
    d->gl.GetProgramiv(prog, LNV_GL_LINK_STATUS, &ok);
    if (ok == 0) {
        char log_buf[1024];
        LnvGLsizei out_len = 0;
        memset(log_buf, 0, sizeof(log_buf));
        d->gl.GetProgramInfoLog(prog, (LnvGLsizei)(sizeof(log_buf) - 1u), &out_len, log_buf);
        d->gl.DeleteProgram(prog);
        lnv_free(d->alloc, p, sizeof(*p), LNV_ALIGNOF(Gles3Pipeline_));
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_DATA, "GLES3 pipeline link (%s): %s",
                                desc->debug_name ? desc->debug_name : "unnamed", log_buf);
    }

    p->program = prog;
    p->ndc_fix_loc = d->gl.GetUniformLocation(prog, "u_lnv_ndc_fix");
    p->topology = desc->topology;
    p->cull_mode = desc->cull_mode;
    p->front_face = desc->front_face;
    p->color_count = desc->color_target_count <= LNV_GPU_MAX_COLOR_TARGETS ? desc->color_target_count
                                                                           : LNV_GPU_MAX_COLOR_TARGETS;
    if (p->color_count > 0u && desc->color_targets != NULL) {
        memcpy(p->color_targets, desc->color_targets, (size_t)p->color_count * sizeof(LnvGpuColorTarget));
    }
    if (LNV_DESC_HAS(desc, LnvGpuPipelineDesc, depth_stencil) && desc->depth_stencil != NULL &&
        desc->depth_stencil->format != LNV_GPU_FORMAT_UNDEFINED) {
        p->has_depth = true;
        p->depth_stencil = *desc->depth_stencil;
    }
    p->vb_count = desc->vertex_buffer_count <= LNV_GPU_MAX_VERTEX_BUFFERS ? desc->vertex_buffer_count
                                                                          : LNV_GPU_MAX_VERTEX_BUFFERS;
    if (p->vb_count > 0u && desc->vertex_buffers != NULL) {
        memcpy(p->vb_layouts, desc->vertex_buffers, (size_t)p->vb_count * sizeof(LnvGpuVertexBufferLayout));
    }
    p->attr_count = desc->attribute_count <= LNV_GPU_MAX_VERTEX_ATTRIBUTES ? desc->attribute_count
                                                                           : LNV_GPU_MAX_VERTEX_ATTRIBUTES;
    if (p->attr_count > 0u && desc->attributes != NULL) {
        memcpy(p->attrs, desc->attributes, (size_t)p->attr_count * sizeof(LnvGpuVertexAttribute));
    }

    /* Deterministic UBO block binding (ADR-0020 §4.2): lnv_vb<slot> and lnv_fb<slot>. */
    for (slot = 0u; slot < LNV_GPU_MAX_UNIFORM_SLOTS; ++slot) {
        int st;
        for (st = 0; st < 2; ++st) {
            char bname[24];
            LnvGLuint bidx;
            uint8_t grp = 0u, bnd = 0u;
            uint32_t k;
            uint8_t gl_pt = 0xFFu;
            const Gles3Shader_ *sh = (st == 0) ? vs : fs;
            (void)snprintf(bname, sizeof(bname), st == 0 ? "lnv_vb%u" : "lnv_fb%u", (unsigned)slot);
            bidx = d->gl.GetUniformBlockIndex(prog, bname);
            if (bidx == LNV_GL_INVALID_INDEX) continue;
            if (!gles3_find_binding_by_slot_(sh, true, false, false, slot, &grp, &bnd)) {
                grp = 0u;
                bnd = (uint8_t)slot;
            }
            for (k = 0u; k < p->ubo_count; ++k) {
                if (p->ubos[k].group == grp && p->ubos[k].binding == bnd) {
                    gl_pt = p->ubos[k].gl_point;
                    break;
                }
            }
            if (gl_pt == 0xFFu) {
                if (p->ubo_count >= LNV_GLES3_MAX_UBO_BINDINGS) {
                    d->gl.DeleteProgram(prog);
                    lnv_free(d->alloc, p, sizeof(*p), LNV_ALIGNOF(Gles3Pipeline_));
                    return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "GLES3 pipeline: too many UBO bindings");
                }
                gl_pt = (uint8_t)p->ubo_count;
                p->ubos[p->ubo_count].group = grp;
                p->ubos[p->ubo_count].binding = bnd;
                p->ubos[p->ubo_count].gl_point = gl_pt;
                p->ubo_count++;
            }
            d->gl.UniformBlockBinding(prog, bidx, (LnvGLuint)gl_pt);
        }
    }

    /* Deterministic combined-sampler reflection (ADR-0020 §4.2): lnv_s_<v|f>_t<tex>_s<smp>. */
    {
        LnvGLint num_uni = 0, ui;
        d->gl.GetProgramiv(prog, LNV_GL_ACTIVE_UNIFORMS, &num_uni);
        gles3_sc_use_program_(d, prog);
        for (ui = 0; ui < num_uni; ++ui) {
            char uname[128];
            LnvGLsizei ulen = 0;
            LnvGLint usize = 0;
            LnvGLenum utype = 0u;
            char stage_ch = 0;
            uint32_t t_slot = 0u, s_slot = 0u;
            LnvGLint loc;
            const Gles3Shader_ *sh;
            Gles3CombinedSampler_ *cs;

            memset(uname, 0, sizeof(uname));
            d->gl.GetActiveUniform(prog, (LnvGLuint)ui, (LnvGLsizei)(sizeof(uname) - 1u), &ulen, &usize, &utype, uname);
            if (!gles3_parse_combined_sampler_name_(uname, &stage_ch, &t_slot, &s_slot)) continue;
            loc = d->gl.GetUniformLocation(prog, uname);
            if (loc < 0) continue;
            if (p->sampler_count >= LNV_GLES3_MAX_COMBINED_SAMPLERS) {
                gles3_sc_use_program_(d, 0u);
                gles3_sc_on_delete_program_(d, prog);
                d->gl.DeleteProgram(prog);
                lnv_free(d->alloc, p, sizeof(*p), LNV_ALIGNOF(Gles3Pipeline_));
                return lnv_context_fail(d->ctx, LNV_ERR_LIMIT_EXCEEDED, "GLES3 pipeline: too many combined samplers");
            }
            sh = (stage_ch == 'v') ? vs : fs;
            cs = &p->samplers[p->sampler_count];
            memset(cs, 0, sizeof(*cs));
            if (!gles3_find_binding_by_slot_(sh, false, true, false, t_slot, &cs->tex_group, &cs->tex_binding)) {
                cs->tex_group = 1u;
                cs->tex_binding = (uint8_t)t_slot;
            }
            if (s_slot != 255u) {
                cs->has_sampler = true;
                if (!gles3_find_binding_by_slot_(sh, false, false, true, s_slot, &cs->smp_group, &cs->smp_binding)) {
                    cs->smp_group = 1u;
                    cs->smp_binding = (uint8_t)s_slot;
                }
            }
            cs->unit = (uint8_t)p->sampler_count;
            d->gl.Uniform1i(loc, (LnvGLint)cs->unit);
            p->sampler_count++;
        }
        gles3_sc_use_program_(d, 0u);
    }

    *out = (LnvGpuNative)(uintptr_t)p;
    return LNV_OK;
}

static LnvResult gles3_pipeline_create_(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vs_nat,
                                        LnvGpuNative fs_nat, LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3SavedGlState_ saved;
    bool owns_save;
    LnvResult r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;
    owns_save = gles3_embed_enter_(d, &saved, false, "pipeline_create");
    r = gles3_pipeline_create_impl_(self, desc, vs_nat, fs_nat, out);
    gles3_embed_leave_(d, &saved, owns_save, "pipeline_create");
    return r;
}

static void gles3_pipeline_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Pipeline_ *p = (Gles3Pipeline_ *)(uintptr_t)native;
    if (p == NULL) return;
    if (d->cur_pipe == p) d->cur_pipe = NULL;
    if (p->program != 0u && gles3_ensure_current_(d) == LNV_OK) {
        Gles3SavedGlState_ saved;
        bool owns_save = gles3_embed_enter_(d, &saved, false, "pipeline_destroy");
        gles3_sc_on_delete_program_(d, p->program);
        d->gl.DeleteProgram(p->program);
        gles3_embed_leave_(d, &saved, owns_save, "pipeline_destroy");
    }
    lnv_free(d->alloc, p, sizeof(*p), LNV_ALIGNOF(Gles3Pipeline_));
}

/* ==== FBO attachment & command execution ====================================================== */

static void gles3_attach_tex_(Gles3Device_ *d, LnvGLenum fbo_target, LnvGLenum attachment, const Gles3Texture_ *t,
                              uint32_t mip, uint32_t layer)
{
    if (t == NULL) {
        d->gl.FramebufferTexture2D(fbo_target, attachment, LNV_GL_TEXTURE_2D, 0u, 0);
        return;
    }
    if (t->is_rbo) {
        d->gl.FramebufferRenderbuffer(fbo_target, attachment, LNV_GL_RENDERBUFFER, t->id);
    } else if (t->target == LNV_GL_TEXTURE_2D) {
        d->gl.FramebufferTexture2D(fbo_target, attachment, LNV_GL_TEXTURE_2D, t->id, (LnvGLint)mip);
    } else if (t->target == LNV_GL_TEXTURE_CUBE_MAP) {
        d->gl.FramebufferTexture2D(fbo_target, attachment, LNV_GL_TEXTURE_CUBE_MAP_POSITIVE_X + (LnvGLenum)layer,
                                   t->id, (LnvGLint)mip);
    } else {
        d->gl.FramebufferTextureLayer(fbo_target, attachment, t->id, (LnvGLint)mip, (LnvGLint)layer);
    }
}

static void gles3_set_depth_range_(Gles3Device_ *d, float n, float f)
{
    if (d->scache.depth_range_valid && d->scache.dr_near == n && d->scache.dr_far == f) return;
    if (d->gl.DepthRangef != NULL) d->gl.DepthRangef(n, f);
    else if (d->gl.DepthRange != NULL) d->gl.DepthRange((double)n, (double)f);
    d->scache.depth_range_valid = true;
    d->scache.dr_near = n;
    d->scache.dr_far = f;
}

static void gles3_color_write_mask_bits_(uint32_t wm, LnvGLboolean *r, LnvGLboolean *g, LnvGLboolean *b, LnvGLboolean *a)
{
    if ((wm & LNV_GPU_WRITE_NONE) != 0u) {
        *r = *g = *b = *a = LNV_GL_FALSE;
    } else if (wm == 0u) {
        *r = *g = *b = *a = LNV_GL_TRUE;
    } else {
        *r = (wm & LNV_GPU_WRITE_R) ? LNV_GL_TRUE : LNV_GL_FALSE;
        *g = (wm & LNV_GPU_WRITE_G) ? LNV_GL_TRUE : LNV_GL_FALSE;
        *b = (wm & LNV_GPU_WRITE_B) ? LNV_GL_TRUE : LNV_GL_FALSE;
        *a = (wm & LNV_GPU_WRITE_A) ? LNV_GL_TRUE : LNV_GL_FALSE;
    }
}

static void gles3_apply_stencil_state_(Gles3Device_ *d, const Gles3Pipeline_ *p)
{
    const LnvGpuDepthStencilState *ds;
    bool en = (p != NULL && p->has_depth && p->depth_stencil.stencil_test);
    if (!en) {
        if (!d->scache.stencil_valid || d->scache.stencil_test) {
            d->gl.Disable(LNV_GL_STENCIL_TEST);
            d->scache.stencil_valid = true;
            d->scache.stencil_test = false;
        }
        return;
    }
    ds = &p->depth_stencil;
    {
        LnvGLenum ff = gles3_compare_(ds->stencil_front.compare);
        LnvGLenum bf = gles3_compare_(ds->stencil_back.compare);
        LnvGLint ref = (LnvGLint)d->stencil_ref;
        LnvGLuint rmask = ds->stencil_read_mask;
        LnvGLenum f_sfail = gles3_stencil_op_(ds->stencil_front.fail_op);
        LnvGLenum f_dpfail = gles3_stencil_op_(ds->stencil_front.depth_fail_op);
        LnvGLenum f_dppass = gles3_stencil_op_(ds->stencil_front.pass_op);
        LnvGLenum b_sfail = gles3_stencil_op_(ds->stencil_back.fail_op);
        LnvGLenum b_dpfail = gles3_stencil_op_(ds->stencil_back.depth_fail_op);
        LnvGLenum b_dppass = gles3_stencil_op_(ds->stencil_back.pass_op);
        LnvGLuint wmask = ds->stencil_write_mask;
        if (d->scache.stencil_valid && d->scache.stencil_test &&
            d->scache.st_f_func == ff && d->scache.st_f_ref == ref && d->scache.st_f_rmask == rmask &&
            d->scache.st_b_func == bf && d->scache.st_b_ref == ref && d->scache.st_b_rmask == rmask &&
            d->scache.st_f_fail == f_sfail && d->scache.st_f_dpfail == f_dpfail && d->scache.st_f_dppass == f_dppass &&
            d->scache.st_b_fail == b_sfail && d->scache.st_b_dpfail == b_dpfail && d->scache.st_b_dppass == b_dppass &&
            d->scache.st_wmask == wmask) {
            return;
        }
        if (!d->scache.stencil_valid || !d->scache.stencil_test) d->gl.Enable(LNV_GL_STENCIL_TEST);
        d->gl.StencilFuncSeparate(LNV_GL_FRONT, ff, ref, rmask);
        d->gl.StencilFuncSeparate(LNV_GL_BACK, bf, ref, rmask);
        d->gl.StencilOpSeparate(LNV_GL_FRONT, f_sfail, f_dpfail, f_dppass);
        d->gl.StencilOpSeparate(LNV_GL_BACK, b_sfail, b_dpfail, b_dppass);
        d->gl.StencilMaskSeparate(LNV_GL_FRONT_AND_BACK, wmask);
        d->scache.stencil_valid = true;
        d->scache.stencil_test = true;
        d->scache.st_f_func = ff; d->scache.st_f_ref = ref; d->scache.st_f_rmask = rmask;
        d->scache.st_b_func = bf; d->scache.st_b_ref = ref; d->scache.st_b_rmask = rmask;
        d->scache.st_f_fail = f_sfail; d->scache.st_f_dpfail = f_dpfail; d->scache.st_f_dppass = f_dppass;
        d->scache.st_b_fail = b_sfail; d->scache.st_b_dpfail = b_dpfail; d->scache.st_b_dppass = b_dppass;
        d->scache.st_wmask = wmask;
    }
}

static void gles3_apply_pipeline_(Gles3Device_ *d, const Gles3Pipeline_ *p)
{
    uint32_t i;
    d->cur_pipe = p;
    gles3_sc_use_program_(d, p->program);

    /* NDC fix uniform (ADR-0020 §4.3):
     * - x: offscreen FBOs flip Y (-1) so row 0 is top; default swapchain FBO keeps +1.
     * - y, z: when GL_ZERO_TO_ONE clip control is active keep z unchanged (1, 0); otherwise remap
     *         HLSL [0, 1] -> GL [-1, +1] via z' = 2*z - w (2, -1).
     * - w: actual pass surface height on FBO 0 so FS gl_FragCoord.y maps to top-down (h - gl_FragCoord.y). */
    if (p->ndc_fix_loc >= 0) {
        LnvGLfloat ndc[4];
        ndc[0] = d->pass_y_up ? 1.0f : -1.0f;
        if (d->probe.has_clip_control && d->gl.ClipControl != NULL) {
            ndc[1] = 1.0f;
            ndc[2] = 0.0f;
        } else {
            ndc[1] = 2.0f;
            ndc[2] = -1.0f;
        }
        ndc[3] = d->pass_y_up ? (LnvGLfloat)d->pass_actual_h : 0.0f;
        gles3_sc_set_ndc_fix_(d, p->program, p->ndc_fix_loc, ndc);
    }

    /* Cull & front-face winding (Y-flip on offscreen FBOs reverses screen-space triangle winding). */
    gles3_sc_set_cull_(d, p->cull_mode);
    {
        bool cw = (p->front_face == LNV_GPU_FRONT_CW);
        if (!d->pass_y_up) cw = !cw;
        gles3_sc_set_front_face_(d, cw ? LNV_GL_CW : LNV_GL_CCW);
    }

    /* Depth & polygon offset */
    if (p->has_depth) {
        const LnvGpuDepthStencilState *ds = &p->depth_stencil;
        bool dt_en = ds->depth_test;
        LnvGLenum dt_fn = gles3_compare_(ds->depth_compare != 0u ? ds->depth_compare : LNV_GPU_COMPARE_LESS);
        bool po_en = (ds->depth_bias != 0 || ds->depth_bias_slope_scale != 0.0f);
        LnvGLfloat po_f = ds->depth_bias_slope_scale;
        LnvGLfloat po_u = (LnvGLfloat)ds->depth_bias;
        if (!d->scache.depth_valid || d->scache.depth_test != dt_en || (dt_en && d->scache.depth_func != dt_fn)) {
            if (!dt_en) {
                if (!d->scache.depth_valid || d->scache.depth_test) d->gl.Disable(LNV_GL_DEPTH_TEST);
            } else {
                if (!d->scache.depth_valid || !d->scache.depth_test) d->gl.Enable(LNV_GL_DEPTH_TEST);
                if (!d->scache.depth_valid || d->scache.depth_func != dt_fn) d->gl.DepthFunc(dt_fn);
                d->scache.depth_func = dt_fn;
            }
            d->scache.depth_valid = true;
            d->scache.depth_test = dt_en;
        }
        gles3_sc_set_depth_mask_(d, (ds->depth_write && !d->pass_depth_read_only) ? LNV_GL_TRUE : LNV_GL_FALSE);
        if (!d->scache.poly_off_valid || d->scache.poly_off_enabled != po_en ||
            (po_en && (d->scache.poly_off_factor != po_f || d->scache.poly_off_units != po_u))) {
            if (!po_en) {
                if (!d->scache.poly_off_valid || d->scache.poly_off_enabled) d->gl.Disable(LNV_GL_POLYGON_OFFSET_FILL);
            } else {
                if (!d->scache.poly_off_valid || !d->scache.poly_off_enabled) d->gl.Enable(LNV_GL_POLYGON_OFFSET_FILL);
                d->gl.PolygonOffset(po_f, po_u);
                d->scache.poly_off_factor = po_f;
                d->scache.poly_off_units = po_u;
            }
            d->scache.poly_off_valid = true;
            d->scache.poly_off_enabled = po_en;
        }
    } else {
        if (!d->scache.depth_valid || d->scache.depth_test) {
            d->gl.Disable(LNV_GL_DEPTH_TEST);
            d->scache.depth_valid = true;
            d->scache.depth_test = false;
        }
        gles3_sc_set_depth_mask_(d, LNV_GL_FALSE);
        if (!d->scache.poly_off_valid || d->scache.poly_off_enabled) {
            d->gl.Disable(LNV_GL_POLYGON_OFFSET_FILL);
            d->scache.poly_off_valid = true;
            d->scache.poly_off_enabled = false;
        }
    }
    gles3_apply_stencil_state_(d, p);

    /* Color blend & write masks */
    if (p->color_count == 0u) {
        if (!d->scache.blend_valid || d->scache.blend_enabled) {
            d->gl.Disable(LNV_GL_BLEND);
            d->scache.blend_valid = true;
            d->scache.blend_enabled = false;
        }
        gles3_sc_set_color_mask_(d, LNV_GL_FALSE, LNV_GL_FALSE, LNV_GL_FALSE, LNV_GL_FALSE);
    } else if (p->color_count > 1u && d->probe.has_independent_blend && d->gl.Enablei != NULL &&
               d->gl.Disablei != NULL && d->gl.BlendFuncSeparatei != NULL &&
               d->gl.BlendEquationSeparatei != NULL && d->gl.ColorMaski != NULL) {
        for (i = 0u; i < p->color_count; ++i) {
            const LnvGpuColorTarget *ct = &p->color_targets[i];
            LnvGLboolean r, g, b, a;
            gles3_color_write_mask_bits_(ct->write_mask, &r, &g, &b, &a);
            d->gl.ColorMaski(i, r, g, b, a);
            if (ct->blend.enabled) {
                d->gl.Enablei(LNV_GL_BLEND, i);
                d->gl.BlendFuncSeparatei(i, gles3_blend_factor_(ct->blend.src_color),
                                         gles3_blend_factor_(ct->blend.dst_color),
                                         gles3_blend_factor_(ct->blend.src_alpha),
                                         gles3_blend_factor_(ct->blend.dst_alpha));
                d->gl.BlendEquationSeparatei(i, gles3_blend_op_(ct->blend.color_op),
                                             gles3_blend_op_(ct->blend.alpha_op));
            } else {
                d->gl.Disablei(LNV_GL_BLEND, i);
            }
        }
        /* Per-target blend/mask calls invalidate single-target cache mirror. */
        d->scache.blend_valid = false;
        d->scache.color_mask_valid = false;
    } else {
        const LnvGpuColorTarget *ct = &p->color_targets[0];
        LnvGLboolean r, g, b, a;
        gles3_color_write_mask_bits_(ct->write_mask, &r, &g, &b, &a);
        gles3_sc_set_color_mask_(d, r, g, b, a);
        if (!ct->blend.enabled) {
            if (!d->scache.blend_valid || d->scache.blend_enabled) {
                d->gl.Disable(LNV_GL_BLEND);
                d->scache.blend_valid = true;
                d->scache.blend_enabled = false;
            }
        } else {
            LnvGLenum sr = gles3_blend_factor_(ct->blend.src_color);
            LnvGLenum dr = gles3_blend_factor_(ct->blend.dst_color);
            LnvGLenum sa = gles3_blend_factor_(ct->blend.src_alpha);
            LnvGLenum da = gles3_blend_factor_(ct->blend.dst_alpha);
            LnvGLenum er = gles3_blend_op_(ct->blend.color_op);
            LnvGLenum ea = gles3_blend_op_(ct->blend.alpha_op);
            if (!d->scache.blend_valid || !d->scache.blend_enabled ||
                d->scache.src_rgb != sr || d->scache.dst_rgb != dr ||
                d->scache.src_a != sa || d->scache.dst_a != da ||
                d->scache.eq_rgb != er || d->scache.eq_a != ea) {
                if (!d->scache.blend_valid || !d->scache.blend_enabled) d->gl.Enable(LNV_GL_BLEND);
                d->gl.BlendFuncSeparate(sr, dr, sa, da);
                d->gl.BlendEquationSeparate(er, ea);
                d->scache.blend_valid = true;
                d->scache.blend_enabled = true;
                d->scache.src_rgb = sr; d->scache.dst_rgb = dr;
                d->scache.src_a = sa; d->scache.dst_a = da;
                d->scache.eq_rgb = er; d->scache.eq_a = ea;
            }
        }
    }
}

static bool gles3_map_vertex_fmt_(LnvGpuVertexFormat fmt, LnvGLint *out_comps, LnvGLenum *out_type,
                                  LnvGLboolean *out_norm, bool *out_is_int)
{
    *out_norm = LNV_GL_FALSE;
    *out_is_int = false;
    switch (fmt) {
    case LNV_GPU_VERTEX_FLOAT:     *out_comps = 1; *out_type = LNV_GL_FLOAT; return true;
    case LNV_GPU_VERTEX_FLOAT2:    *out_comps = 2; *out_type = LNV_GL_FLOAT; return true;
    case LNV_GPU_VERTEX_FLOAT3:    *out_comps = 3; *out_type = LNV_GL_FLOAT; return true;
    case LNV_GPU_VERTEX_FLOAT4:    *out_comps = 4; *out_type = LNV_GL_FLOAT; return true;
    case LNV_GPU_VERTEX_UNORM8X4:  *out_comps = 4; *out_type = LNV_GL_UNSIGNED_BYTE; *out_norm = LNV_GL_TRUE; return true;
    case LNV_GPU_VERTEX_UINT8X4:   *out_comps = 4; *out_type = LNV_GL_UNSIGNED_BYTE; *out_is_int = true; return true;
    case LNV_GPU_VERTEX_UNORM16X2: *out_comps = 2; *out_type = LNV_GL_UNSIGNED_SHORT; *out_norm = LNV_GL_TRUE; return true;
    case LNV_GPU_VERTEX_UINT32:    *out_comps = 1; *out_type = LNV_GL_UNSIGNED_INT; *out_is_int = true; return true;
    default: return false;
    }
}

static LnvResult gles3_bind_draw_resources_(Gles3Device_ *d, uint32_t first_instance, int32_t base_vertex_emul)
{
    const Gles3Pipeline_ *p = d->cur_pipe;
    uint32_t i, new_mask = 0u, to_disable;

    /* 1. Vertex attributes (emulating first_instance and fallback base_vertex via buffer offsets). */
    gles3_sc_bind_vao_(d, d->default_vao);
    for (i = 0u; i < p->attr_count; ++i) {
        const LnvGpuVertexAttribute *a = &p->attrs[i];
        const LnvGpuVertexBufferLayout *vbl;
        const Gles3Buffer_ *vb;
        LnvGLint comps = 0;
        LnvGLenum type = 0u;
        LnvGLboolean norm = LNV_GL_FALSE;
        bool is_int = false;
        uint64_t byte_off;
        LnvGLuint divisor;

        if (a->buffer >= p->vb_count || a->buffer >= LNV_GPU_MAX_VERTEX_BUFFERS) continue;
        vb = d->vb_bufs[a->buffer];
        if (vb == NULL) continue;
        if (!gles3_map_vertex_fmt_(a->format, &comps, &type, &norm, &is_int)) continue;
        if (a->location >= 16u) continue;

        vbl = &p->vb_layouts[a->buffer];
        if (d->vb_offsets[a->buffer] > (uint64_t)INT64_MAX || (uint64_t)a->offset > (uint64_t)INT64_MAX - d->vb_offsets[a->buffer]) {
            return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT, "GLES3 draw: vertex attribute offset overflow");
        }
        {
            int64_t base_off = (int64_t)(d->vb_offsets[a->buffer] + (uint64_t)a->offset);
            if (vbl->step == LNV_GPU_STEP_INSTANCE && first_instance > 0u) {
                uint64_t add = 0u;
                if (lnv_mul_overflow_u64((uint64_t)first_instance, (uint64_t)vbl->stride, &add) ||
                    add > (uint64_t)(INT64_MAX - base_off)) {
                    return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                            "GLES3 draw: first_instance (%u) vertex offset overflow",
                                            (unsigned)first_instance);
                }
                base_off += (int64_t)add;
            } else if (vbl->step == LNV_GPU_STEP_VERTEX && base_vertex_emul != 0) {
                uint64_t mag = (base_vertex_emul < 0)
                                   ? (uint64_t)(-(int64_t)base_vertex_emul)
                                   : (uint64_t)base_vertex_emul;
                uint64_t delta = 0u;
                if (lnv_mul_overflow_u64(mag, (uint64_t)vbl->stride, &delta) || delta > (uint64_t)INT64_MAX) {
                    return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                            "GLES3 draw_indexed: base_vertex (%d) offset overflow",
                                            (int)base_vertex_emul);
                }
                if (base_vertex_emul < 0) {
                    if ((int64_t)delta > base_off) {
                        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                                "GLES3 draw_indexed: negative base_vertex (%d) yields negative vertex offset (%lld)",
                                                (int)base_vertex_emul, (long long)(base_off - (int64_t)delta));
                    }
                    base_off -= (int64_t)delta;
                } else {
                    if (delta > (uint64_t)(INT64_MAX - base_off)) {
                        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                                "GLES3 draw_indexed: positive base_vertex (%d) offset overflow",
                                                (int)base_vertex_emul);
                    }
                    base_off += (int64_t)delta;
                }
            }
            byte_off = (uint64_t)base_off;
        }

        divisor = (vbl->step == LNV_GPU_STEP_INSTANCE) ? 1u : 0u;
        {
            Gles3AttribCache_ *ac = &d->scache.attribs[a->location];
            if (!ac->valid || !ac->enabled) {
                d->gl.EnableVertexAttribArray(a->location);
            }
            if (!ac->valid || ac->buf_id != vb->id || ac->comps != comps || ac->type != type ||
                ac->norm != norm || ac->is_int != is_int || ac->stride != (LnvGLsizei)vbl->stride ||
                ac->byte_off != byte_off) {
                gles3_sc_bind_buffer_(d, LNV_GL_ARRAY_BUFFER, vb->id);
                if (is_int) {
                    d->gl.VertexAttribIPointer(a->location, comps, type, (LnvGLsizei)vbl->stride,
                                               (const void *)(uintptr_t)byte_off);
                } else {
                    d->gl.VertexAttribPointer(a->location, comps, type, norm, (LnvGLsizei)vbl->stride,
                                              (const void *)(uintptr_t)byte_off);
                }
                d->cache_stats.attrib_updates++;
            }
            if (!ac->valid || ac->divisor != divisor) {
                d->gl.VertexAttribDivisor(a->location, divisor);
            }
            ac->valid = true;
            ac->enabled = true;
            ac->is_int = is_int;
            ac->buf_id = vb->id;
            ac->comps = comps;
            ac->type = type;
            ac->norm = norm;
            ac->stride = (LnvGLsizei)vbl->stride;
            ac->byte_off = byte_off;
            ac->divisor = divisor;
        }
        new_mask |= (1u << a->location);
    }
    to_disable = d->scache.attrib_mask_valid ? (d->enabled_attrib_mask & ~new_mask) : (~new_mask & 0xFFFFu);
    for (i = 0u; i < 16u; ++i) {
        if ((to_disable & (1u << i)) != 0u) {
            d->gl.DisableVertexAttribArray(i);
            d->scache.attribs[i].enabled = false;
        }
    }
    d->scache.attrib_mask_valid = true;
    d->enabled_attrib_mask = new_mask;

    /* 2. Uniform buffers */
    for (i = 0u; i < p->ubo_count; ++i) {
        const Gles3UboBinding_ *ub = &p->ubos[i];
        const Gles3BoundSlot_ *bs = &d->groups[ub->group][ub->binding];
        const Gles3Buffer_ *b;
        if (!bs->set || bs->object == 0u) continue;
        b = (const Gles3Buffer_ *)(uintptr_t)bs->object;
        gles3_sc_bind_ubo_range_(d, (uint32_t)ub->gl_point, b->id,
                                 (LnvGLintptr)bs->offset, (LnvGLsizeiptr)bs->range);
    }

    /* 3. Combined texture + sampler units */
    for (i = 0u; i < p->sampler_count; ++i) {
        const Gles3CombinedSampler_ *cs = &p->samplers[i];
        const Gles3BoundSlot_ *ts = &d->groups[cs->tex_group][cs->tex_binding];
        const Gles3Texture_ *tex = (ts->set && ts->object != 0u) ? (const Gles3Texture_ *)(uintptr_t)ts->object : NULL;
        LnvGLuint smp_id = 0u;
        if (cs->has_sampler) {
            const Gles3BoundSlot_ *ss = &d->groups[cs->smp_group][cs->smp_binding];
            if (ss->set && ss->object != 0u) {
                smp_id = ((const Gles3Sampler_ *)(uintptr_t)ss->object)->id;
            }
        }
        if (tex != NULL && !tex->is_rbo && !tex->is_default_fb) {
            gles3_sc_bind_texture_(d, (uint32_t)cs->unit, tex->target, tex->id);
        }
        gles3_sc_bind_sampler_(d, (uint32_t)cs->unit, smp_id);
    }
    return LNV_OK;
}

static LnvResult gles3_begin_pass_(Gles3Device_ *d, const LnvGpuCmd *cmd)
{
    uint32_t i;
    LnvGLenum draw_bufs[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLenum status;
    bool any_srgb = false;
    bool use_direct_fbo0 = false;
    bool use_host_fbo = false;
    const Gles3Texture_ *host_fbo_tex = NULL;
    Gles3Swapchain_ *direct_sc = NULL;

    /* Reset per-pass state (backend/gpu.h: nothing is inherited across passes). */
    d->cur_pipe = NULL;
    d->stencil_ref = 0u;
    for (i = 0u; i < LNV_GPU_MAX_VERTEX_BUFFERS; ++i) {
        d->vb_bufs[i] = NULL;
        d->vb_offsets[i] = 0u;
    }
    d->ib_buf = NULL;
    d->ib_offset = 0u;
    d->ib_format = LNV_GPU_INDEX_U16;
    memset(d->groups, 0, sizeof(d->groups));

    d->pass_width = cmd->u.begin_pass.width;
    d->pass_height = cmd->u.begin_pass.height;
    d->pass_actual_w = d->pass_width;
    d->pass_actual_h = d->pass_height;
    d->pass_color_count = cmd->u.begin_pass.count;
    d->pass_depth_read_only = (cmd->u.begin_pass.depth != NULL && cmd->u.begin_pass.depth->depth_read_only);
    d->pass_depth_has_stencil = false;
    d->pass_depth_store = LNV_GPU_STORE_STORE;
    d->pass_stencil_store = LNV_GPU_STORE_STORE;
    for (i = 0u; i < cmd->u.begin_pass.count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
        d->pass_attachments[i] = cmd->u.begin_pass.attachments[i];
    }

    /* Hybrid swapchain path (PR #327 review #3):
     * - Single color attachment targeting swapchain with NO depth, NO MSAA resolve, and no prior
     *   backing-texture content this frame -> render directly to FBO 0 (zero-copy fast path).
     * - Depth attachment, MRT, MSAA resolve to swapchain, or follow-up pass after backing promotion
     *   -> render into sc->backing_tex (promoting any earlier direct FBO 0 pass first) and Y-flip blit
     *   at present. */
    /* Reject pairing any host-imported FBO with depth, MRT, or MSAA resolve (RFC-0027 §2). */
    for (i = 0u; i < cmd->u.begin_pass.count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
        const LnvGpuPassAttachment *a = &cmd->u.begin_pass.attachments[i];
        const Gles3Texture_ *t = (const Gles3Texture_ *)(uintptr_t)a->texture;
        const Gles3Texture_ *rt = (const Gles3Texture_ *)(uintptr_t)a->resolve_texture;
        if (rt != NULL && rt->is_host_fbo) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                    "GLES3 begin_pass: imported host FBO cannot be an MSAA resolve target");
        }
        if (t != NULL && t->is_host_fbo) {
            if (cmd->u.begin_pass.count != 1u || cmd->u.begin_pass.depth != NULL || a->resolve_texture != 0u) {
                return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                        "GLES3 begin_pass: imported host FBO is color-only without depth/MRT/resolve");
            }
            use_host_fbo = true;
            host_fbo_tex = t;
        }
    }

    if (!use_host_fbo && cmd->u.begin_pass.count == 1u && cmd->u.begin_pass.depth == NULL &&
        cmd->u.begin_pass.attachments[0].resolve_texture == 0u) {
        const Gles3Texture_ *t0 = (const Gles3Texture_ *)(uintptr_t)cmd->u.begin_pass.attachments[0].texture;
        if (t0 != NULL && t0->is_default_fb && t0->swapchain != NULL && !t0->swapchain->has_backing_content) {
            use_direct_fbo0 = true;
            direct_sc = t0->swapchain;
        }
    }

    d->pass_is_default_fb = use_direct_fbo0 || use_host_fbo;
    d->pass_is_host_fbo = use_host_fbo;
    if (use_direct_fbo0) {
        d->pass_y_up = true;
    } else if (use_host_fbo) {
        d->pass_y_up = host_fbo_tex->y_up;
    } else if (cmd->u.begin_pass.count > 0u) {
        const Gles3Texture_ *t0 = (const Gles3Texture_ *)(uintptr_t)cmd->u.begin_pass.attachments[0].texture;
        d->pass_y_up = (t0 != NULL && t0->is_imported && t0->y_up);
    } else {
        d->pass_y_up = false;
    }
    d->pass_swapchain = direct_sc;

    if (use_host_fbo) {
        LnvGpuFormat fmt = cmd->u.begin_pass.attachments[0].format;
        d->pass_actual_w = host_fbo_tex->desc.width;
        d->pass_actual_h = host_fbo_tex->desc.height;
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, host_fbo_tex->id);
        any_srgb = (fmt == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB || fmt == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB);
        d->pass_has_depth = false;
    } else if (use_direct_fbo0) {
        uint32_t aw = d->pass_width, ah = d->pass_height;
        LnvResult cr;
        if (direct_sc == NULL || d->plat_ctx->swapchain_make_current == NULL) {
            return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3 begin_pass: swapchain surface unavailable");
        }
        cr = d->plat_ctx->swapchain_make_current(d->plat_ctx, d->ctx, direct_sc->plat_sc);
        if (cr != LNV_OK) return cr;
        gles3_sc_invalidate_all_(d);
        if (d->plat_ctx->swapchain_query_size != NULL) {
            (void)d->plat_ctx->swapchain_query_size(d->plat_ctx, direct_sc->plat_sc, &aw, &ah);
        }
        if (aw > 0u) d->pass_actual_w = aw;
        if (ah > 0u) d->pass_actual_h = ah;
        direct_sc->drew_direct_this_frame = true;

        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
        {
            LnvGpuFormat fmt = cmd->u.begin_pass.attachments[0].format;
            any_srgb = (fmt == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB || fmt == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB);
        }
        d->pass_has_depth = false;
    } else {
        /* Pre-allocate/promote backing_tex for any swapchain referenced as color or resolve target. */
        for (i = 0u; i < cmd->u.begin_pass.count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
            const LnvGpuPassAttachment *a = &cmd->u.begin_pass.attachments[i];
            const Gles3Texture_ *t = (const Gles3Texture_ *)(uintptr_t)a->texture;
            const Gles3Texture_ *rt = (const Gles3Texture_ *)(uintptr_t)a->resolve_texture;
            if (t != NULL && t->is_default_fb && t->swapchain != NULL) {
                Gles3Swapchain_ *sc = t->swapchain;
                LnvResult br = gles3_sc_ensure_backing_(d, sc, sc->width, sc->height);
                if (br != LNV_OK) return br;
                if (sc->drew_direct_this_frame) {
                    if (a->load != LNV_GPU_LOAD_CLEAR) {
                        br = gles3_sc_promote_direct_to_backing_(d, sc);
                        if (br != LNV_OK) return br;
                    } else {
                        sc->drew_direct_this_frame = false;
                    }
                }
                sc->has_backing_content = true;
            }
            if (rt != NULL && rt->is_default_fb && rt->swapchain != NULL) {
                Gles3Swapchain_ *rsc = rt->swapchain;
                LnvResult br = gles3_sc_ensure_backing_(d, rsc, rsc->width, rsc->height);
                if (br != LNV_OK) return br;
            }
        }

        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->draw_fbo);
        for (i = 0u; i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
            if (i < cmd->u.begin_pass.count) {
                const LnvGpuPassAttachment *a = &cmd->u.begin_pass.attachments[i];
                const Gles3Texture_ *t = (const Gles3Texture_ *)(uintptr_t)a->texture;
                if (t != NULL && t->is_default_fb && t->swapchain != NULL) {
                    d->gl.FramebufferTexture2D(LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0 + i,
                                               LNV_GL_TEXTURE_2D, t->swapchain->backing_tex, 0);
                } else {
                    gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0 + i, t, a->mip_level,
                                      a->array_layer);
                }
                draw_bufs[i] = LNV_GL_COLOR_ATTACHMENT0 + i;
                if (a->format == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB || a->format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB) {
                    any_srgb = true;
                }
            } else {
                gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0 + i, NULL, 0u, 0u);
                draw_bufs[i] = LNV_GL_NONE;
            }
        }
        if (cmd->u.begin_pass.depth != NULL) {
            const LnvGpuPassDepthAttachment *dp = cmd->u.begin_pass.depth;
            const Gles3Texture_ *dt = (const Gles3Texture_ *)(uintptr_t)dp->texture;
            LnvGLenum datt = dt->fmt.has_stencil ? LNV_GL_DEPTH_STENCIL_ATTACHMENT : LNV_GL_DEPTH_ATTACHMENT;
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_DEPTH_ATTACHMENT, NULL, 0u, 0u);
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_STENCIL_ATTACHMENT, NULL, 0u, 0u);
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, datt, dt, dp->mip_level, dp->array_layer);
            d->pass_has_depth = true;
            d->pass_depth_has_stencil = dt->fmt.has_stencil;
            d->pass_depth_store = dp->depth_store;
            d->pass_stencil_store = dp->stencil_store;
        } else {
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_DEPTH_STENCIL_ATTACHMENT, NULL, 0u, 0u);
            d->pass_has_depth = false;
        }

        if (cmd->u.begin_pass.count > 0u) {
            d->gl.DrawBuffers((LnvGLsizei)cmd->u.begin_pass.count, draw_bufs);
        } else {
            LnvGLenum none = LNV_GL_NONE;
            d->gl.DrawBuffers(1, &none);
        }
        status = d->gl.CheckFramebufferStatus(LNV_GL_DRAW_FRAMEBUFFER);
        if (status != LNV_GL_FRAMEBUFFER_COMPLETE) {
            d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 begin_pass: incomplete FBO (status=0x%x)", status);
        }
    }

    if (!d->probe.is_es) {
        if (any_srgb) d->gl.Enable(LNV_GL_FRAMEBUFFER_SRGB);
        else d->gl.Disable(LNV_GL_FRAMEBUFFER_SRGB);
    }

    gles3_sc_set_scissor_test_(d, false);
    {
        LnvGLint init_vy = d->pass_y_up ? ((LnvGLint)d->pass_actual_h - (LnvGLint)d->pass_height) : 0;
        gles3_sc_set_viewport_(d, 0, init_vy, (LnvGLsizei)d->pass_width, (LnvGLsizei)d->pass_height);
    }
    gles3_set_depth_range_(d, 0.0f, 1.0f);
    gles3_sc_set_color_mask_(d, LNV_GL_TRUE, LNV_GL_TRUE, LNV_GL_TRUE, LNV_GL_TRUE);
    gles3_sc_set_depth_mask_(d, LNV_GL_TRUE);
    d->gl.StencilMask(0xFFu);
    d->scache.stencil_valid = false;

    if (use_direct_fbo0 || use_host_fbo) {
        if (cmd->u.begin_pass.count > 0u && cmd->u.begin_pass.attachments[0].load == LNV_GPU_LOAD_CLEAR) {
            const float *c = cmd->u.begin_pass.attachments[0].clear;
            d->gl.ClearColor(c[0], c[1], c[2], c[3]);
            d->gl.Clear(LNV_GL_COLOR_BUFFER_BIT);
        }
    } else {
        for (i = 0u; i < cmd->u.begin_pass.count; ++i) {
            const LnvGpuPassAttachment *a = &cmd->u.begin_pass.attachments[i];
            if (a->load == LNV_GPU_LOAD_CLEAR) {
                if (a->format == LNV_GPU_FORMAT_R32_UINT) {
                    LnvGLuint cv[4];
                    cv[0] = (LnvGLuint)a->clear[0];
                    cv[1] = (LnvGLuint)a->clear[1];
                    cv[2] = (LnvGLuint)a->clear[2];
                    cv[3] = (LnvGLuint)a->clear[3];
                    d->gl.ClearBufferuiv(LNV_GL_COLOR, (LnvGLint)i, cv);
                } else {
                    d->gl.ClearBufferfv(LNV_GL_COLOR, (LnvGLint)i, a->clear);
                }
            }
        }
        if (cmd->u.begin_pass.depth != NULL) {
            const LnvGpuPassDepthAttachment *dp = cmd->u.begin_pass.depth;
            const Gles3Texture_ *dt = (const Gles3Texture_ *)(uintptr_t)dp->texture;
            bool cd = (dp->depth_load == LNV_GPU_LOAD_CLEAR);
            bool cs = dt->fmt.has_stencil && (dp->stencil_load == LNV_GPU_LOAD_CLEAR);
            if (cd && cs) {
                d->gl.ClearBufferfi(LNV_GL_DEPTH_STENCIL, 0, dp->clear_depth, (LnvGLint)dp->clear_stencil);
            } else if (cd) {
                LnvGLfloat dv = dp->clear_depth;
                d->gl.ClearBufferfv(LNV_GL_DEPTH, 0, &dv);
            } else if (cs) {
                d->gl.ClearStencil((LnvGLint)dp->clear_stencil);
                d->gl.Clear(LNV_GL_STENCIL_BUFFER_BIT);
            }
        }
    }

    d->in_pass = true;
    return LNV_OK;
}

static LnvResult gles3_end_pass_(Gles3Device_ *d)
{
    uint32_t i;
    LnvResult r = LNV_OK;

    if (!d->pass_is_default_fb) {
        /* Perform MSAA resolve via glBlitFramebuffer for any attachment with resolve_texture != 0. */
        gles3_sc_set_scissor_test_(d, false);
        for (i = 0u; i < d->pass_color_count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
            const LnvGpuPassAttachment *a = &d->pass_attachments[i];
            if (a->resolve_texture != 0u) {
                const Gles3Texture_ *rt = (const Gles3Texture_ *)(uintptr_t)a->resolve_texture;
                LnvGLenum c0 = LNV_GL_COLOR_ATTACHMENT0;
                LnvGLenum rs, ds;
                d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, d->draw_fbo);
                d->gl.ReadBuffer(LNV_GL_COLOR_ATTACHMENT0 + i);
                d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->read_fbo);
                if (rt->is_default_fb && rt->swapchain != NULL) {
                    d->gl.FramebufferTexture2D(LNV_GL_DRAW_FRAMEBUFFER, c0, LNV_GL_TEXTURE_2D,
                                               rt->swapchain->backing_tex, 0);
                    rt->swapchain->has_backing_content = true;
                    rt->swapchain->drew_direct_this_frame = false;
                } else {
                    gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, c0, rt, a->resolve_mip, a->resolve_layer);
                }
                d->gl.DrawBuffers(1, &c0);
                rs = d->gl.CheckFramebufferStatus(LNV_GL_READ_FRAMEBUFFER);
                ds = d->gl.CheckFramebufferStatus(LNV_GL_DRAW_FRAMEBUFFER);
                if (rs == LNV_GL_FRAMEBUFFER_COMPLETE && ds == LNV_GL_FRAMEBUFFER_COMPLETE) {
                    d->gl.BlitFramebuffer(0, 0, (LnvGLsizei)d->pass_width, (LnvGLsizei)d->pass_height,
                                          0, 0, (LnvGLsizei)d->pass_width, (LnvGLsizei)d->pass_height,
                                          LNV_GL_COLOR_BUFFER_BIT, LNV_GL_NEAREST);
                } else {
                    r = lnv_context_fail(d->ctx, LNV_ERR_IO,
                                         "GLES3 end_pass MSAA resolve: incomplete FBO (read=0x%x draw=0x%x)", rs, ds);
                }
                gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, c0, NULL, 0u, 0u);
                d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
                d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
                if (r != LNV_OK) break;
            }
        }
        /* Hint TBDR drivers to discard DONT_CARE attachments before detaching (ADR-0020 §2.2). */
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->draw_fbo);
        {
            LnvGLenum inv_atts[LNV_GPU_MAX_COLOR_TARGETS + 2u];
            LnvGLsizei inv_count = 0;
            for (i = 0u; i < d->pass_color_count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
                if (d->pass_attachments[i].store == LNV_GPU_STORE_DONT_CARE) {
                    inv_atts[inv_count++] = LNV_GL_COLOR_ATTACHMENT0 + i;
                }
            }
            if (d->pass_has_depth) {
                bool dd = (d->pass_depth_store == LNV_GPU_STORE_DONT_CARE);
                bool sd = (d->pass_depth_has_stencil && d->pass_stencil_store == LNV_GPU_STORE_DONT_CARE);
                if (d->pass_depth_has_stencil && dd && sd) {
                    inv_atts[inv_count++] = LNV_GL_DEPTH_STENCIL_ATTACHMENT;
                } else {
                    if (dd) inv_atts[inv_count++] = LNV_GL_DEPTH_ATTACHMENT;
                    if (sd) inv_atts[inv_count++] = LNV_GL_STENCIL_ATTACHMENT;
                }
            }
            if (inv_count > 0) {
                gles3_invalidate_fb_(d, LNV_GL_DRAW_FRAMEBUFFER, inv_count, inv_atts);
            }
        }
        /* Detach FBO attachments to prevent feedback loops if a rendered texture is sampled next. */
        for (i = 0u; i < d->pass_color_count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0 + i, NULL, 0u, 0u);
        }
        if (d->pass_has_depth) {
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_DEPTH_STENCIL_ATTACHMENT, NULL, 0u, 0u);
        }
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
    } else if (d->pass_is_host_fbo) {
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
    } else {
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
        if (d->pass_color_count > 0u && d->pass_attachments[0].store == LNV_GPU_STORE_DONT_CARE) {
            LnvGLenum inv_def[1] = {LNV_GL_COLOR};
            gles3_invalidate_fb_(d, LNV_GL_FRAMEBUFFER, 1, inv_def);
        }
        /* Flush FBO 0 commands before switching back to the offscreen surface (required on Mesa GLX). */
        if (d->gl.Flush != NULL) d->gl.Flush();
        /* Restore offscreen default surface for subsequent non-swapchain commands. */
        r = gles3_ensure_current_(d);
    }

    d->in_pass = false;
    d->pass_is_default_fb = false;
    d->pass_is_host_fbo = false;
    d->pass_y_up = false;
    d->pass_swapchain = NULL;
    d->cur_pipe = NULL;
    return r;
}

static LnvResult gles3_copy_texture_to_buffer_(Gles3Device_ *d, const LnvGpuCmd *cmd)
{
    const Gles3Texture_ *t = (const Gles3Texture_ *)(uintptr_t)cmd->u.copy_texture.texture;
    const Gles3Buffer_ *b = (const Gles3Buffer_ *)(uintptr_t)cmd->u.copy_texture.buffer;
    const LnvGpuTextureRegion *r = &cmd->u.copy_texture.region;
    uint32_t pitch = cmd->u.copy_texture.row_pitch;
    LnvGLenum status;
    bool direct_ok;

    if (t == NULL || b == NULL) return LNV_ERR_INVALID_ARGUMENT;

    d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, d->read_fbo);
    gles3_attach_tex_(d, LNV_GL_READ_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0, t, r->mip, r->layer);
    d->gl.ReadBuffer(LNV_GL_COLOR_ATTACHMENT0);
    status = d->gl.CheckFramebufferStatus(LNV_GL_READ_FRAMEBUFFER);
    if (status != LNV_GL_FRAMEBUFFER_COMPLETE) {
        d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
        return lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 copy_texture_to_buffer: incomplete read FBO (0x%x)", status);
    }

    /* GLES 3.0 §4.3.2 guarantees glReadPixels for 4-channel RGBA/RGBA_INTEGER; 1/2-channel formats
     * (R8/RG8/R16F/RG16F/R32F/RG32F/R32UI) fail on many mobile drivers if read as GL_RED/GL_RG.
     * In addition, ES only guarantees RGBA+FLOAT (not RGBA+HALF_FLOAT) for float FBOs unless
     * GL_IMPLEMENTATION_COLOR_READ_FORMAT/TYPE report RGBA+HALF_FLOAT. */
    direct_ok = (!d->probe.is_es) || (t->fmt.channels == 4u && t->fmt.pixel_fmt == LNV_GL_RGBA);
    {
        bool f16_via_f32 = false;
        if (d->probe.is_es && t->fmt.pixel_type == LNV_GL_HALF_FLOAT) {
            LnvGLint impl_fmt = 0, impl_type = 0;
            d->gl.GetIntegerv(LNV_GL_IMPLEMENTATION_COLOR_READ_FORMAT, &impl_fmt);
            d->gl.GetIntegerv(LNV_GL_IMPLEMENTATION_COLOR_READ_TYPE, &impl_type);
            if ((LnvGLenum)impl_fmt != LNV_GL_RGBA || (LnvGLenum)impl_type != LNV_GL_HALF_FLOAT) {
                direct_ok = false;
                f16_via_f32 = true;
            }
        }

        gles3_clear_errors_(d);
        if (direct_ok) {
            uint32_t row_pixels = (pitch != 0u && t->fmt.bpp != 0u) ? (pitch / t->fmt.bpp) : 0u;
            d->gl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, b->id);
            d->gl.PixelStorei(LNV_GL_PACK_ALIGNMENT, 1);
            d->gl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, (LnvGLint)row_pixels);
            d->gl.PixelStorei(LNV_GL_PACK_SKIP_ROWS, 0);
            d->gl.PixelStorei(LNV_GL_PACK_SKIP_PIXELS, 0);
            d->gl.ReadPixels((LnvGLint)r->x, (LnvGLint)r->y, (LnvGLsizei)r->width, (LnvGLsizei)r->height,
                             t->fmt.pixel_fmt, t->fmt.pixel_type, (void *)(uintptr_t)cmd->u.copy_texture.buffer_offset);
            d->gl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, 0);
            d->gl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, 0u);
        } else {
            /* Safe ES3 4-channel readback + per-row exact write (only row_bytes per row so
             * minimum-size buffers `pitch*(h-1) + row_bytes` never overflow and padding bytes
             * are never clobbered). */
            LnvGLenum read_fmt = t->fmt.is_int ? LNV_GL_RGBA_INTEGER : LNV_GL_RGBA;
            LnvGLenum read_type = f16_via_f32 ? LNV_GL_FLOAT : t->fmt.pixel_type;
            size_t read_comp = f16_via_f32 ? 4u : (size_t)t->fmt.comp_bytes;
            size_t read_bpp = read_comp * 4u;
            size_t read_row_bytes = 0u, read_total = 0u, row_bytes = 0u;
            unsigned char *tmp_rgba = NULL;
            unsigned char *tmp_row = NULL;
            uint32_t row, col;

            if (lnv_mul_overflow_size((size_t)r->width, read_bpp, &read_row_bytes) ||
                lnv_mul_overflow_size(read_row_bytes, (size_t)r->height, &read_total) ||
                lnv_mul_overflow_size((size_t)r->width, (size_t)t->fmt.bpp, &row_bytes)) {
                gles3_attach_tex_(d, LNV_GL_READ_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0, NULL, 0u, 0u);
                d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            tmp_rgba = (unsigned char *)lnv_alloc(d->alloc, read_total, 16u);
            tmp_row = (unsigned char *)lnv_alloc(d->alloc, row_bytes, 16u);
            if (tmp_rgba == NULL || tmp_row == NULL) {
                if (tmp_rgba != NULL) lnv_free(d->alloc, tmp_rgba, read_total, 16u);
                if (tmp_row != NULL) lnv_free(d->alloc, tmp_row, row_bytes, 16u);
                gles3_attach_tex_(d, LNV_GL_READ_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0, NULL, 0u, 0u);
                d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            d->gl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, 0u);
            d->gl.PixelStorei(LNV_GL_PACK_ALIGNMENT, 1);
            d->gl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, 0);
            d->gl.PixelStorei(LNV_GL_PACK_SKIP_ROWS, 0);
            d->gl.PixelStorei(LNV_GL_PACK_SKIP_PIXELS, 0);
            d->gl.ReadPixels((LnvGLint)r->x, (LnvGLint)r->y, (LnvGLsizei)r->width, (LnvGLsizei)r->height,
                             read_fmt, read_type, tmp_rgba);
            d->gl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, b->id);
            for (row = 0u; row < r->height; ++row) {
                const unsigned char *srow = tmp_rgba + (size_t)row * read_row_bytes;
                if (f16_via_f32) {
                    uint32_t ch;
                    for (col = 0u; col < r->width; ++col) {
                        const float *sp = (const float *)(const void *)(srow + (size_t)col * 16u);
                        uint16_t *dp = (uint16_t *)(void *)(tmp_row + (size_t)col * (size_t)t->fmt.bpp);
                        for (ch = 0u; ch < t->fmt.channels; ++ch) {
                            dp[ch] = gles3_f32_to_f16_(sp[ch]);
                        }
                    }
                } else if (t->fmt.pixel_fmt == LNV_GL_BGRA && t->fmt.bpp == 4u) {
                    for (col = 0u; col < r->width; ++col) {
                        const unsigned char *sp = srow + (size_t)col * 4u;
                        unsigned char *dp = tmp_row + (size_t)col * 4u;
                        dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = sp[3];
                    }
                } else {
                    for (col = 0u; col < r->width; ++col) {
                        memcpy(tmp_row + (size_t)col * (size_t)t->fmt.bpp, srow + (size_t)col * read_bpp,
                               (size_t)t->fmt.bpp);
                    }
                }
                d->gl.BufferSubData(LNV_GL_COPY_WRITE_BUFFER,
                                    (LnvGLintptr)(cmd->u.copy_texture.buffer_offset + (uint64_t)row * (uint64_t)pitch),
                                    (LnvGLsizeiptr)row_bytes, tmp_row);
            }
            d->gl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, 0u);
            lnv_free(d->alloc, tmp_rgba, read_total, 16u);
            lnv_free(d->alloc, tmp_row, row_bytes, 16u);
        }
    }

    gles3_attach_tex_(d, LNV_GL_READ_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0, NULL, 0u, 0u);
    d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
    {
        LnvGLenum err = gles3_check_err_(d);
        if (err != LNV_GL_NO_ERROR) {
            return lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 copy_texture_to_buffer GL error 0x%x", err);
        }
    }
    return LNV_OK;
}

static LnvResult gles3_copy_texture_to_texture_(Gles3Device_ *d, const LnvGpuCopyTexture *ct)
{
    const Gles3Texture_ *src = (const Gles3Texture_ *)(uintptr_t)ct->src;
    const Gles3Texture_ *dst = (const Gles3Texture_ *)(uintptr_t)ct->dst;
    LnvGLenum att;
    LnvGLbitfield mask;
    LnvGLenum rs, ds;
    if (src == NULL || dst == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (src->fmt.is_depth) {
        att = src->fmt.has_stencil ? LNV_GL_DEPTH_STENCIL_ATTACHMENT : LNV_GL_DEPTH_ATTACHMENT;
        mask = LNV_GL_DEPTH_BUFFER_BIT | (src->fmt.has_stencil ? LNV_GL_STENCIL_BUFFER_BIT : 0u);
    } else {
        att = LNV_GL_COLOR_ATTACHMENT0;
        mask = LNV_GL_COLOR_BUFFER_BIT;
    }

    d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, d->read_fbo);
    d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->draw_fbo);
    gles3_attach_tex_(d, LNV_GL_READ_FRAMEBUFFER, att, src, ct->src_region.mip, ct->src_region.layer);
    gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, att, dst, ct->dst_region.mip, ct->dst_region.layer);
    if (!src->fmt.is_depth) {
        LnvGLenum c0 = LNV_GL_COLOR_ATTACHMENT0;
        d->gl.ReadBuffer(c0);
        d->gl.DrawBuffers(1, &c0);
    } else {
        LnvGLenum none = LNV_GL_NONE;
        d->gl.ReadBuffer(none);
        d->gl.DrawBuffers(1, &none);
    }
    rs = d->gl.CheckFramebufferStatus(LNV_GL_READ_FRAMEBUFFER);
    ds = d->gl.CheckFramebufferStatus(LNV_GL_DRAW_FRAMEBUFFER);
    if (rs != LNV_GL_FRAMEBUFFER_COMPLETE || ds != LNV_GL_FRAMEBUFFER_COMPLETE) {
        gles3_attach_tex_(d, LNV_GL_READ_FRAMEBUFFER, att, NULL, 0u, 0u);
        gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, att, NULL, 0u, 0u);
        d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
        return lnv_context_fail(d->ctx, LNV_ERR_IO,
                                "GLES3 copy_texture: incomplete blit FBO (read=0x%x draw=0x%x)", rs, ds);
    }

    gles3_sc_set_scissor_test_(d, false);
    if (!d->probe.is_es) d->gl.Disable(LNV_GL_FRAMEBUFFER_SRGB);
    d->gl.BlitFramebuffer((LnvGLint)ct->src_region.x, (LnvGLint)ct->src_region.y,
                          (LnvGLint)(ct->src_region.x + ct->src_region.width),
                          (LnvGLint)(ct->src_region.y + ct->src_region.height),
                          (LnvGLint)ct->dst_region.x, (LnvGLint)ct->dst_region.y,
                          (LnvGLint)(ct->dst_region.x + ct->dst_region.width),
                          (LnvGLint)(ct->dst_region.y + ct->dst_region.height),
                          mask, LNV_GL_NEAREST);

    gles3_attach_tex_(d, LNV_GL_READ_FRAMEBUFFER, att, NULL, 0u, 0u);
    gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, att, NULL, 0u, 0u);
    d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
    d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
    return LNV_OK;
}

static LnvResult gles3_execute_impl_(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    size_t i;
    (void)frame;

    if (d->disable_cache_for_test) gles3_sc_invalidate_all_(d);
    for (i = 0u; i < count; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        LnvResult r = LNV_OK;
        if (d->disable_cache_for_test) gles3_sc_invalidate_all_(d);
        switch (c->type) {
        case LNV_GPU_CMD_BEGIN_PASS:
            r = gles3_begin_pass_(d, c);
            break;
        case LNV_GPU_CMD_END_PASS:
            r = gles3_end_pass_(d);
            break;
        case LNV_GPU_CMD_SET_PIPELINE:
            gles3_apply_pipeline_(d, (const Gles3Pipeline_ *)(uintptr_t)c->u.set_pipeline.pipeline);
            break;
        case LNV_GPU_CMD_SET_VIEWPORT: {
            LnvGLint vx = (LnvGLint)c->u.viewport.x;
            LnvGLint vw = (LnvGLsizei)c->u.viewport.width;
            LnvGLint vh = (LnvGLsizei)c->u.viewport.height;
            LnvGLint vy = d->pass_y_up ? ((LnvGLint)d->pass_actual_h - ((LnvGLint)c->u.viewport.y + vh))
                                       : (LnvGLint)c->u.viewport.y;
            gles3_sc_set_viewport_(d, vx, vy, vw, vh);
            gles3_set_depth_range_(d, c->u.viewport.min_depth, c->u.viewport.max_depth);
            break;
        }
        case LNV_GPU_CMD_SET_SCISSOR: {
            LnvGLint sx = (LnvGLint)c->u.scissor.x;
            LnvGLsizei sw = (LnvGLsizei)c->u.scissor.width;
            LnvGLsizei sh = (LnvGLsizei)c->u.scissor.height;
            LnvGLint sy = d->pass_y_up ? ((LnvGLint)d->pass_actual_h - ((LnvGLint)c->u.scissor.y + sh))
                                       : (LnvGLint)c->u.scissor.y;
            gles3_sc_set_scissor_(d, sx, sy, sw, sh);
            break;
        }
        case LNV_GPU_CMD_SET_STENCIL_REF:
            d->stencil_ref = c->u.stencil_ref.reference & 0xFFu;
            if (d->cur_pipe != NULL) gles3_apply_stencil_state_(d, d->cur_pipe);
            break;
        case LNV_GPU_CMD_SET_VERTEX_BUFFER:
            if (c->u.vertex_buffer.slot < LNV_GPU_MAX_VERTEX_BUFFERS) {
                d->vb_bufs[c->u.vertex_buffer.slot] = (const Gles3Buffer_ *)(uintptr_t)c->u.vertex_buffer.buffer;
                d->vb_offsets[c->u.vertex_buffer.slot] = c->u.vertex_buffer.offset;
            }
            break;
        case LNV_GPU_CMD_SET_INDEX_BUFFER:
            d->ib_buf = (const Gles3Buffer_ *)(uintptr_t)c->u.index_buffer.buffer;
            d->ib_offset = c->u.index_buffer.offset;
            d->ib_format = c->u.index_buffer.format;
            break;
        case LNV_GPU_CMD_SET_BIND_GROUP: {
            uint32_t g = c->u.bind_group.group;
            uint32_t bi;
            if (g < LNV_GPU_MAX_BIND_GROUPS) {
                memset(d->groups[g], 0, sizeof(d->groups[g]));
                for (bi = 0u; bi < c->u.bind_group.count; ++bi) {
                    const LnvGpuResolvedBinding *rb = &c->u.bind_group.bindings[bi];
                    if (rb->binding < LNV_GPU_MAX_BINDINGS_PER_GROUP) {
                        Gles3BoundSlot_ *bs = &d->groups[g][rb->binding];
                        bs->set = true;
                        bs->kind = rb->kind;
                        bs->object = rb->object;
                        bs->offset = rb->offset;
                        bs->range = rb->range;
                    }
                }
            }
            break;
        }
        case LNV_GPU_CMD_DRAW:
            if (d->cur_pipe != NULL && c->u.draw.vertex_count > 0u && c->u.draw.instance_count > 0u) {
                r = gles3_bind_draw_resources_(d, c->u.draw.first_instance, 0);
                if (r != LNV_OK) break;
                d->gl.DrawArraysInstanced(gles3_topology_(d->cur_pipe->topology), (LnvGLint)c->u.draw.first_vertex,
                                          (LnvGLsizei)c->u.draw.vertex_count, (LnvGLsizei)c->u.draw.instance_count);
            }
            break;
        case LNV_GPU_CMD_DRAW_INDEXED:
            if (d->cur_pipe != NULL && d->ib_buf != NULL && c->u.draw_indexed.index_count > 0u &&
                c->u.draw_indexed.instance_count > 0u) {
                bool is_u32 = (d->ib_format == LNV_GPU_INDEX_U32);
                LnvGLenum idx_type = is_u32 ? LNV_GL_UNSIGNED_INT : LNV_GL_UNSIGNED_SHORT;
                uint64_t idx_bytes = d->ib_offset + (uint64_t)c->u.draw_indexed.first_index * (is_u32 ? 4u : 2u);
                bool has_bv = (d->gl.DrawElementsInstancedBaseVertex != NULL) && !d->force_no_base_vertex_for_test;
                int32_t bv_emul = (!has_bv && c->u.draw_indexed.base_vertex != 0) ? c->u.draw_indexed.base_vertex : 0;
                r = gles3_bind_draw_resources_(d, c->u.draw_indexed.first_instance, bv_emul);
                if (r != LNV_OK) break;
                gles3_sc_bind_buffer_(d, LNV_GL_ELEMENT_ARRAY_BUFFER, d->ib_buf->id);
                if (has_bv && c->u.draw_indexed.base_vertex != 0) {
                    d->gl.DrawElementsInstancedBaseVertex(gles3_topology_(d->cur_pipe->topology),
                                                          (LnvGLsizei)c->u.draw_indexed.index_count, idx_type,
                                                          (const void *)(uintptr_t)idx_bytes,
                                                          (LnvGLsizei)c->u.draw_indexed.instance_count,
                                                          (LnvGLint)c->u.draw_indexed.base_vertex);
                } else {
                    d->gl.DrawElementsInstanced(gles3_topology_(d->cur_pipe->topology),
                                                (LnvGLsizei)c->u.draw_indexed.index_count, idx_type,
                                                (const void *)(uintptr_t)idx_bytes,
                                                (LnvGLsizei)c->u.draw_indexed.instance_count);
                }
            }
            break;
        case LNV_GPU_CMD_COPY_BUFFER: {
            const Gles3Buffer_ *sb = (const Gles3Buffer_ *)(uintptr_t)c->u.copy_buffer.src;
            const Gles3Buffer_ *db = (const Gles3Buffer_ *)(uintptr_t)c->u.copy_buffer.dst;
            d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, sb->id);
            d->gl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, db->id);
            d->gl.CopyBufferSubData(LNV_GL_COPY_READ_BUFFER, LNV_GL_COPY_WRITE_BUFFER,
                                    (LnvGLintptr)c->u.copy_buffer.src_offset,
                                    (LnvGLintptr)c->u.copy_buffer.dst_offset,
                                    (LnvGLsizeiptr)c->u.copy_buffer.size);
            d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
            d->gl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, 0u);
            break;
        }
        case LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE: {
            const Gles3Buffer_ *sb = (const Gles3Buffer_ *)(uintptr_t)c->u.copy_texture.buffer;
            const Gles3Texture_ *dt = (const Gles3Texture_ *)(uintptr_t)c->u.copy_texture.texture;
            const LnvGpuTextureRegion *reg = &c->u.copy_texture.region;
            d->gl.BindBuffer(LNV_GL_PIXEL_UNPACK_BUFFER, sb->id);
            gles3_upload_subimage_(d, dt, reg->mip, reg->layer, reg->x, reg->y, reg->width, reg->height,
                                   c->u.copy_texture.row_pitch, (const void *)(uintptr_t)c->u.copy_texture.buffer_offset);
            d->gl.BindBuffer(LNV_GL_PIXEL_UNPACK_BUFFER, 0u);
            break;
        }
        case LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER:
            r = gles3_copy_texture_to_buffer_(d, c);
            break;
        case LNV_GPU_CMD_COPY_TEXTURE:
            r = gles3_copy_texture_to_texture_(d, c->u.copy_tex_to_tex);
            break;
        default:
            r = lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                 "GLES3 execute: command %u is not supported by GLES 3.0 / GL 3.3 Core",
                                 (unsigned)c->type);
            break;
        }
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static LnvResult gles3_execute_(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3SavedGlState_ saved;
    bool owns_save;
    LnvResult r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;
    owns_save = gles3_embed_enter_(d, &saved, true, "execute");
    r = gles3_execute_impl_(self, frame, cmds, count);
    gles3_embed_leave_(d, &saved, owns_save, "execute");
    return r;
}

/* ==== Timing of frames (RFC-0005) ============================================================= */

/*
 * Two timestamps for a frame: before its first command, and at the swap (or its end). A GPU that draws in tiles puts off what it is told
 * until the target changes, or longer: the last timestamp comes after a glFlush, or it is taken before anything was drawn (0.02 ms for
 * every frame of an Adreno). For the same reason there are no scopes: LNV_GPU_FEAT_FRAME_TIMING without timestamp_queries. And
 * GL_TIME_ELAPSED is no way out: an Adreno 650 counts the tiles of each target again, and tells 100 ms for a frame of 20.
 */
static void gles3_time_stop_(Gles3Device_ *d)
{
    if (d->time_open == NULL) return;
    d->gl.Flush();
    d->gl.QueryCounter(d->time_open->query[1], LNV_GL_TIMESTAMP);
    d->time_open = NULL;
}

static void gles3_timing_destroy_(void *self)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    uint32_t i;
    if (!gles3_is_lost_(d) && gles3_ensure_current_(d) == LNV_OK) {
        for (i = 0u; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
            if (d->times[i].query[0] != 0u) d->gl.DeleteQueries(2, d->times[i].query);
        }
    }
    d->time_open = NULL;
    memset(d->times, 0, sizeof(d->times));
}

static LnvResult gles3_timing_create_(void *self, uint32_t count)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    uint32_t i;
    LnvResult r = gles3_ensure_current_(d);
    LNV_UNUSED(count);
    if (r != LNV_OK) return r;
    for (i = 0u; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) {
        d->gl.GenQueries(2, d->times[i].query);
        if (d->times[i].query[0] == 0u) {
            gles3_timing_destroy_(d);
            return lnv_context_fail(d->ctx, LNV_ERR_OUT_OF_MEMORY, "GLES3 timing: glGenQueries failed");
        }
    }
    return gles3_check_reset_(d, "timing");
}

static LnvResult gles3_timing_begin_frame_(void *self, uint64_t frame)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3TimeSlot_ *t = &d->times[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    LnvResult r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;
    t->frame = frame;
    t->disjoint = false;
    d->gl.QueryCounter(t->query[0], LNV_GL_TIMESTAMP);
    d->time_open = t;
    return LNV_OK;
}

static LnvResult gles3_timing_end_frame_(void *self, uint64_t frame)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    LnvResult r = gles3_ensure_current_(d);
    LNV_UNUSED(frame);
    if (r != LNV_OK) return r;
    gles3_time_stop_(d);
    return LNV_OK;
}

static LnvResult gles3_timing_read_(void *self, uint64_t frame, uint64_t *out_ns, uint32_t count, bool *out_valid)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3TimeSlot_ *t = &d->times[frame % LNV_GPU_MAX_FRAMES_IN_FLIGHT];
    LnvGLuint64 begin = 0u, end = 0u;
    LnvResult r = gles3_ensure_current_(d);
    *out_valid = false;
    if (r != LNV_OK) return r;
    if (d->probe.is_es) {
        LnvGLint disjoint = 0;
        d->gl.GetIntegerv(LNV_GL_GPU_DISJOINT_EXT, &disjoint);     /* since it was asked the last time */
        if (disjoint != 0) {
            uint32_t i;
            for (i = 0u; i < LNV_GPU_MAX_FRAMES_IN_FLIGHT; ++i) d->times[i].disjoint = true;
        }
    }
    if (t->frame != frame || count < 2u) return LNV_OK;
    t->frame = 0u;
    if (t->disjoint) return LNV_OK;
    d->gl.GetQueryObjectui64v(t->query[0], LNV_GL_QUERY_RESULT, &begin);   /* the fence of the frame came after them: no waiting */
    d->gl.GetQueryObjectui64v(t->query[1], LNV_GL_QUERY_RESULT, &end);
    out_ns[0] = 0u;
    out_ns[1] = (end - begin) & (~(uint64_t)0u >> (64u - d->probe.timestamp_bits));     /* the counter begins again some time */
    *out_valid = true;
    return LNV_OK;
}

/* ==== Swapchains ============================================================================== */

static LnvResult gles3_swapchain_create_(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out,
                                         LnvGpuFormat *out_format)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc;
    LnvGpuFormat fmt = desc->format != LNV_GPU_FORMAT_UNDEFINED ? desc->format : LNV_GPU_FORMAT_RGBA8_UNORM;
    bool srgb = (fmt == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB);
    bool premul = LNV_DESC_HAS(desc, LnvGpuSwapchainDesc, alpha_mode) &&
                  desc->alpha_mode == LNV_GPU_ALPHA_PREMULTIPLIED;
    LnvResult r;

    if (d->is_embedded) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 swapchain_create: unavailable on an imported embedded device");
    }
    if (fmt != LNV_GPU_FORMAT_RGBA8_UNORM && fmt != LNV_GPU_FORMAT_RGBA8_UNORM_SRGB) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 swapchain_create: format %u unsupported (use RGBA8_UNORM or RGBA8_UNORM_SRGB)",
                                (unsigned)fmt);
    }
    if (d->plat_ctx == NULL || d->plat_ctx->swapchain_create == NULL) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3 swapchain_create: platform has no window surface");
    }
    if (srgb && !d->plat_ctx->has_srgb_swapchain) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 swapchain_create: sRGB swapchain unsupported by platform driver");
    }
    r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;

    sc = (Gles3Swapchain_ *)gles3_zalloc_(d->alloc, sizeof(*sc), LNV_ALIGNOF(Gles3Swapchain_));
    if (sc == NULL) return LNV_ERR_OUT_OF_MEMORY;

    r = d->plat_ctx->swapchain_create(d->plat_ctx, d->ctx, &desc->surface, desc->width, desc->height, srgb,
                                      premul, &sc->plat_sc);
    if (r != LNV_OK) {
        lnv_free(d->alloc, sc, sizeof(*sc), LNV_ALIGNOF(Gles3Swapchain_));
        return r;
    }
    sc->format = fmt;
    sc->width = desc->width;
    sc->height = desc->height;
    sc->back_tex.is_default_fb = true;
    sc->back_tex.swapchain = sc;
    sc->back_tex.desc.size = (uint32_t)sizeof(LnvGpuTextureDesc);
    sc->back_tex.desc.format = fmt;
    sc->back_tex.desc.width = desc->width;
    sc->back_tex.desc.height = desc->height;
    sc->back_tex.desc.mip_levels = 1u;
    sc->back_tex.desc.array_layers = 1u;
    sc->back_tex.desc.sample_count = 1u;
    sc->back_tex.desc.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    sc->back_tex.desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;

    sc->next = d->sc_list_head;
    d->sc_list_head = sc;

    *out = (LnvGpuNative)(uintptr_t)sc;
    *out_format = fmt;
    return LNV_OK;
}

static void gles3_swapchain_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    Gles3Swapchain_ **pp;
    if (sc == NULL) return;
    for (pp = &d->sc_list_head; *pp != NULL; pp = &(*pp)->next) {
        if (*pp == sc) {
            *pp = sc->next;
            break;
        }
    }
    gles3_sc_destroy_backing_(d, sc);
    if (d->plat_ctx != NULL && d->plat_ctx->swapchain_destroy != NULL) {
        d->plat_ctx->swapchain_destroy(d->plat_ctx, sc->plat_sc);
    }
    lnv_free(d->alloc, sc, sizeof(*sc), LNV_ALIGNOF(Gles3Swapchain_));
}

static LnvResult gles3_swapchain_resize_(void *self, LnvGpuNative native, uint32_t width, uint32_t height)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    LnvResult r = LNV_OK;
    if (sc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (d->plat_ctx != NULL && d->plat_ctx->swapchain_resize != NULL) {
        r = d->plat_ctx->swapchain_resize(d->plat_ctx, sc->plat_sc, width, height);
    }
    if (r == LNV_OK) {
        if (sc->width != width || sc->height != height) {
            gles3_sc_destroy_backing_(d, sc);
        } else {
            sc->has_backing_content = false;
            sc->drew_direct_this_frame = false;
        }
        sc->width = width;
        sc->height = height;
        sc->back_tex.desc.width = width;
        sc->back_tex.desc.height = height;
    }
    return r;
}

static uint32_t gles3_surface_color_spaces_(void *self, const LnvNativeSurface *surface, LnvGpuNative swapchain)
{
    const uint32_t srgb = 1u << LNV_GPU_COLOR_SPACE_SRGB;
    LNV_UNUSED(swapchain);
    return surface->kind == LNV_NATIVE_SURFACE_ANDROID && gles3_has_p3_((const Gles3Device_ *)self) ? srgb | (1u << LNV_GPU_COLOR_SPACE_DISPLAY_P3) : srgb;
}

static LnvResult gles3_swapchain_set_color_space_(void *self, LnvGpuNative native, LnvGpuFormat format, LnvGpuColorSpace color_space,
                                                  LnvGpuFormat *out_format)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    const bool p3 = color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3;
    LnvResult r;
    if (color_space > LNV_GPU_COLOR_SPACE_DISPLAY_P3 || (p3 && !gles3_has_p3_(d))) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3: the window does not have color space %u", (unsigned)color_space);
    }
    if (format == LNV_GPU_FORMAT_UNDEFINED) format = LNV_GPU_FORMAT_RGBA8_UNORM;
    if (format != LNV_GPU_FORMAT_RGBA8_UNORM && format != LNV_GPU_FORMAT_RGBA8_UNORM_SRGB) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3: a window cannot have format %u", (unsigned)format);
    }
    r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;
    if (p3 || format != sc->format || d->plat_ctx->swapchain_set_p3 != NULL) {
        if (d->plat_ctx->swapchain_set_p3 == NULL) return LNV_ERR_UNSUPPORTED;
        r = d->plat_ctx->swapchain_set_p3(d->plat_ctx, d->ctx, sc->plat_sc, p3, format == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB);
        gles3_sc_invalidate_all_(d);
        if (r != LNV_OK) return r;
    }
    if (format != sc->format) gles3_sc_destroy_backing_(d, sc);
    sc->has_backing_content = false;
    sc->drew_direct_this_frame = false;
    sc->format = sc->back_tex.desc.format = format;
    *out_format = format;
    return LNV_OK;
}

static LnvResult gles3_swapchain_acquire_(void *self, LnvGpuNative native, LnvGpuNative *out_texture,
                                          uint32_t *out_width, uint32_t *out_height)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    if (sc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (sc->width == 0u || sc->height == 0u) return LNV_ERR_BUSY;
    if (d->plat_ctx != NULL && d->plat_ctx->swapchain_wait != NULL) (void)d->plat_ctx->swapchain_wait(d->plat_ctx, sc->plat_sc, LNV_NS_PER_SEC);
    *out_texture = (LnvGpuNative)(uintptr_t)&sc->back_tex;
    *out_width = sc->width;
    *out_height = sc->height;
    return LNV_OK;
}

static LnvResult gles3_swapchain_present_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    LnvResult r;
    if (sc == NULL || d->plat_ctx == NULL || d->plat_ctx->swapchain_present == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (d->plat_ctx->swapchain_make_current != NULL) {
        r = d->plat_ctx->swapchain_make_current(d->plat_ctx, d->ctx, sc->plat_sc);
        if (r != LNV_OK) {
            sc->has_backing_content = false;
            sc->drew_direct_this_frame = false;
            (void)gles3_ensure_current_(d);
            return r;
        }
        gles3_sc_invalidate_all_(d);
    }
    /* If any pass this frame wrote or resolved into sc->backing_tex, Y-flip blit it onto FBO 0 now. */
    if (sc->has_backing_content && sc->backing_tex != 0u) {
        uint32_t aw = sc->width, ah = sc->height;
        LnvGLenum c0 = LNV_GL_COLOR_ATTACHMENT0;
        LnvGLenum rs;
        LnvGLenum filter;
        LnvResult blit_r = LNV_OK;
        if (d->plat_ctx->swapchain_query_size != NULL) {
            (void)d->plat_ctx->swapchain_query_size(d->plat_ctx, sc->plat_sc, &aw, &ah);
        }
        if (aw == 0u) aw = sc->backing_w;
        if (ah == 0u) ah = sc->backing_h;

        gles3_sc_set_scissor_test_(d, false);
        if (!d->probe.is_es) d->gl.Disable(LNV_GL_FRAMEBUFFER_SRGB);
        d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, d->read_fbo);
        d->gl.FramebufferTexture2D(LNV_GL_READ_FRAMEBUFFER, c0, LNV_GL_TEXTURE_2D, sc->backing_tex, 0);
        d->gl.ReadBuffer(c0);
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
        rs = d->gl.CheckFramebufferStatus(LNV_GL_READ_FRAMEBUFFER);
        if (rs != LNV_GL_FRAMEBUFFER_COMPLETE) {
            blit_r = lnv_context_fail(d->ctx, LNV_ERR_IO,
                                      "GLES3 swapchain present: incomplete backing read FBO (status=0x%x)",
                                      (unsigned)rs);
        } else {
            LnvGLenum err;
            gles3_clear_errors_(d);
            filter = (aw == sc->backing_w && ah == sc->backing_h) ? LNV_GL_NEAREST : LNV_GL_LINEAR;
            /* backing_tex row 0 (Lunivect top) -> FBO 0 top (ah); row backing_h -> FBO 0 bottom (0). */
            d->gl.BlitFramebuffer(0, 0, (LnvGLsizei)sc->backing_w, (LnvGLsizei)sc->backing_h,
                                  0, (LnvGLsizei)ah, (LnvGLsizei)aw, 0,
                                  LNV_GL_COLOR_BUFFER_BIT, filter);
            err = d->gl.GetError();
            if (err != LNV_GL_NO_ERROR) {
                blit_r = lnv_context_fail(d->ctx, LNV_ERR_IO,
                                          "GLES3 swapchain present: glBlitFramebuffer failed (0x%x)",
                                          (unsigned)err);
            }
        }
        d->gl.FramebufferTexture2D(LNV_GL_READ_FRAMEBUFFER, c0, LNV_GL_TEXTURE_2D, 0u, 0);
        d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
        if (blit_r != LNV_OK) {
            sc->has_backing_content = false;
            sc->drew_direct_this_frame = false;
            (void)gles3_ensure_current_(d);
            return blit_r;
        }
        if (d->gl.Flush != NULL) d->gl.Flush();
    }

    /* Optional one-shot test capture immediately before swap (reads finalized FBO 0 top-down). */
    if (d->capture_dst_for_test != NULL && d->capture_w_for_test > 0u && d->capture_h_for_test > 0u) {
        size_t row_bytes = (size_t)d->capture_w_for_test * 4u;
        size_t total_bytes = row_bytes * (size_t)d->capture_h_for_test;
        unsigned char *raw = (unsigned char *)lnv_alloc(d->alloc, total_bytes, 16u);
        if (raw != NULL) {
            uint32_t y;
            d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
            d->gl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, 0u);
            d->gl.PixelStorei(LNV_GL_PACK_ALIGNMENT, 1);
            d->gl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, 0);
            d->gl.ReadPixels(0, 0, (LnvGLsizei)d->capture_w_for_test, (LnvGLsizei)d->capture_h_for_test,
                             LNV_GL_RGBA, LNV_GL_UNSIGNED_BYTE, raw);
            for (y = 0u; y < d->capture_h_for_test; ++y) {
                memcpy(d->capture_dst_for_test + (size_t)y * row_bytes,
                       raw + (size_t)(d->capture_h_for_test - 1u - y) * row_bytes, row_bytes);
            }
            lnv_free(d->alloc, raw, total_bytes, 16u);
        }
        d->capture_dst_for_test = NULL;
        d->capture_w_for_test = 0u;
        d->capture_h_for_test = 0u;
    }

    gles3_time_stop_(d);
    /* Flush GL commands on the backing/FBO 0 drawable before presenting. */
    if (d->gl.Flush != NULL) d->gl.Flush();
    r = d->plat_ctx->swapchain_present(d->plat_ctx, d->ctx, sc->plat_sc);
    sc->has_backing_content = false;
    sc->drew_direct_this_frame = false;
    (void)gles3_ensure_current_(d);
    return r;
}

/* ==== Per-frame completion tracking (glFenceSync) ============================================= */

static LnvResult gles3_end_frame_(void *self, uint64_t frame)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3SyncSlot_ *slot = &d->syncs[frame % LNV_GLES3_SYNC_RING];
    Gles3SavedGlState_ saved;
    bool owns_save;
    LnvResult r = gles3_ensure_current_(d);
    if (r != LNV_OK) return r;
    owns_save = gles3_embed_enter_(d, &saved, false, "end_frame");
    r = gles3_check_reset_(d, "end_frame");
    if (r != LNV_OK) goto done;
    if (slot->sync != NULL) {
        d->gl.DeleteSync(slot->sync);
        slot->sync = NULL;
    }
    slot->frame = frame;
    slot->sync = d->gl.FenceSync(LNV_GL_SYNC_GPU_COMMANDS_COMPLETE, 0u);
    if (slot->sync == NULL) {
        r = lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "GLES3 end_frame: glFenceSync returned NULL");
        goto done;
    }
    d->gl.Flush();
    r = gles3_check_reset_(d, "end_frame");
done:
    gles3_embed_leave_(d, &saved, owns_save, "end_frame");
    return r;
}

static uint64_t gles3_completed_frame_(void *self)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    uint32_t i;
    if (gles3_ensure_current_(d) != LNV_OK) return d->completed_frame;
    for (i = 0u; i < LNV_GLES3_SYNC_RING; ++i) {
        Gles3SyncSlot_ *slot = &d->syncs[i];
        if (slot->sync != NULL && slot->frame > d->completed_frame) {
            LnvGLenum st = d->gl.ClientWaitSync(slot->sync, 0u, 0ull);
            if (st == LNV_GL_ALREADY_SIGNALED || st == LNV_GL_CONDITION_SATISFIED) {
                d->completed_frame = slot->frame;
                d->gl.DeleteSync(slot->sync);
                slot->sync = NULL;
            }
        }
    }
    return d->completed_frame;
}

static LnvResult gles3_wait_frame_(void *self, uint64_t frame)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    uint32_t i;
    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) return cr;
        cr = gles3_check_reset_(d, "wait_frame");
        if (cr != LNV_OK) return cr;
    }
    if (frame <= d->completed_frame) return LNV_OK;
    for (i = 0u; i < LNV_GLES3_SYNC_RING; ++i) {
        Gles3SyncSlot_ *slot = &d->syncs[i];
        if (slot->frame == frame && slot->sync != NULL) {
            LnvGLenum st = d->gl.ClientWaitSync(slot->sync, LNV_GL_SYNC_FLUSH_COMMANDS_BIT,
                                                (LnvGLuint64)5000000000ull);
            if (st == LNV_GL_WAIT_FAILED) {
                return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "GLES3 wait_frame: glClientWaitSync failed");
            }
            if (st == LNV_GL_TIMEOUT_EXPIRED) {
                d->gl.Finish();
            }
            d->gl.DeleteSync(slot->sync);
            slot->sync = NULL;
            if (frame > d->completed_frame) d->completed_frame = frame;
            return gles3_check_reset_(d, "wait_frame");
        }
    }
    d->gl.Finish();
    if (frame > d->completed_frame) d->completed_frame = frame;
    return gles3_check_reset_(d, "wait_frame");
}

/* ==== Device lifecycle & recovery ============================================================= */

static void gles3_release_context_objects_(Gles3Device_ *d)
{
    uint32_t i;
    Gles3Swapchain_ *sc;
    bool can_delete_gl = !gles3_is_lost_(d) && d->gl.DeleteFramebuffers != NULL &&
                         (d->is_embedded || (d->plat_ctx != NULL && gles3_ensure_current_(d) == LNV_OK));
    if (can_delete_gl) {
        Gles3SavedGlState_ saved;
        bool owns_save = d->is_embedded ? gles3_embed_enter_(d, &saved, false, "release_context_objects") : false;
        for (sc = d->sc_list_head; sc != NULL; sc = sc->next) {
            if (sc->backing_tex != 0u && d->gl.DeleteTextures != NULL) {
                d->gl.DeleteTextures(1, &sc->backing_tex);
            }
            sc->backing_tex = 0u;
            sc->backing_w = 0u;
            sc->backing_h = 0u;
            sc->has_backing_content = false;
            sc->drew_direct_this_frame = false;
        }
        for (i = 0u; i < LNV_GLES3_SYNC_RING; ++i) {
            if (d->syncs[i].sync != NULL) {
                d->gl.DeleteSync(d->syncs[i].sync);
                d->syncs[i].sync = NULL;
            }
            d->syncs[i].frame = 0u;
        }
        if (d->dummy_fs != 0u) { d->gl.DeleteShader(d->dummy_fs); d->dummy_fs = 0u; }
        if (d->draw_fbo != 0u) { d->gl.DeleteFramebuffers(1, &d->draw_fbo); d->draw_fbo = 0u; }
        if (d->read_fbo != 0u) { d->gl.DeleteFramebuffers(1, &d->read_fbo); d->read_fbo = 0u; }
        if (d->default_vao != 0u) { d->gl.DeleteVertexArrays(1, &d->default_vao); d->default_vao = 0u; }
        if (d->is_embedded) gles3_embed_leave_(d, &saved, owns_save, "release_context_objects");
    } else {
        for (sc = d->sc_list_head; sc != NULL; sc = sc->next) {
            sc->backing_tex = 0u;
            sc->backing_w = 0u;
            sc->backing_h = 0u;
            sc->has_backing_content = false;
            sc->drew_direct_this_frame = false;
        }
        /* Old context lost or unavailable: drop all stale handles without making any GL call. */
        for (i = 0u; i < LNV_GLES3_SYNC_RING; ++i) {
            d->syncs[i].sync = NULL;
            d->syncs[i].frame = 0u;
        }
        d->dummy_fs = 0u;
        d->draw_fbo = 0u;
        d->read_fbo = 0u;
        d->default_vao = 0u;
    }
    if (d->plat_ctx != NULL) {
        d->plat_ctx->destroy(d->plat_ctx);
        d->plat_ctx = NULL;
    }
    gles3_sc_invalidate_all_(d);
    d->cur_pipe = NULL;
    d->enabled_attrib_mask = 0u;
    d->in_pass = false;
    d->pass_is_default_fb = false;
    d->pass_is_host_fbo = false;
    d->pass_y_up = false;
    d->pass_swapchain = NULL;
}

static LnvResult gles3_init_embedded_context_(Gles3Device_ *d, const LnvGpuGles3Import *import)
{
    LnvResult r;
    Gles3SavedGlState_ saved;
    bool owns_save;
    if (import == NULL || import->get_proc_address == NULL) {
        return lnv_context_fail(d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "GLES3 embedded init: get_proc_address is required");
    }
    d->is_embedded = true;
    d->plat_ctx = NULL;
    d->embed_get_proc = import->get_proc_address;
    d->embed_get_proc_user = import->get_proc_user;
    d->assume_dirty = (import->flags & LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY) != 0u;

    /* Temporarily mark not-lost only for probing the caller's new current context. */
    d->is_lost = false;
    d->in_restore = true;
    r = lnv_gles3_load_and_probe_(d->ctx, d->embed_get_proc, d->embed_get_proc_user, &d->gl, &d->probe);
    if (r != LNV_OK) {
        d->is_lost = true;
        d->in_restore = false;
        memset(&d->gl, 0, sizeof(d->gl));
        return r;
    }
    if ((d->create_flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) != 0u && d->probe.software) {
        d->is_lost = true;
        d->in_restore = false;
        memset(&d->gl, 0, sizeof(d->gl));
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: REQUIRE_HARDWARE requested but only software renderer '%s' is available",
                                d->probe.renderer);
    }
    if ((d->create_flags & LNV_GPU_DEVICE_SOFTWARE) != 0u && !d->probe.software) {
        d->is_lost = true;
        d->in_restore = false;
        memset(&d->gl, 0, sizeof(d->gl));
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: LNV_GPU_DEVICE_SOFTWARE requested but '%s' is a hardware renderer",
                                d->probe.renderer);
    }

    owns_save = gles3_embed_enter_(d, &saved, false, "init_embedded_context");
    d->gl.GenFramebuffers(1, &d->draw_fbo);
    d->gl.GenFramebuffers(1, &d->read_fbo);
    d->gl.GenVertexArrays(1, &d->default_vao);
    if (d->draw_fbo == 0u || d->read_fbo == 0u || d->default_vao == 0u) {
        if (d->draw_fbo != 0u) { d->gl.DeleteFramebuffers(1, &d->draw_fbo); d->draw_fbo = 0u; }
        if (d->read_fbo != 0u) { d->gl.DeleteFramebuffers(1, &d->read_fbo); d->read_fbo = 0u; }
        if (d->default_vao != 0u) { d->gl.DeleteVertexArrays(1, &d->default_vao); d->default_vao = 0u; }
        gles3_embed_leave_(d, &saved, owns_save, "init_embedded_context");
        d->is_lost = true;
        d->in_restore = false;
        return LNV_ERR_OUT_OF_MEMORY;
    }
    gles3_fill_caps_(d);
    gles3_fill_format_features_(d);
    gles3_embed_leave_(d, &saved, owns_save, "init_embedded_context");
    gles3_sc_invalidate_all_(d);
    return LNV_OK;
}

static LnvResult gles3_init_context_(Gles3Device_ *d)
{
    LnvResult r;
    LnvNativeSurface compat_surf;
    memset(&compat_surf, 0, sizeof(compat_surf));
    compat_surf.kind = d->compat_kind;
    compat_surf.display = d->compat_display;
#if defined(LNV_PLATFORM_ANDROID)
    r = lnv_gles3_ctx_create_egl_(d->ctx, d->create_flags,
                                  compat_surf.kind != LNV_NATIVE_SURFACE_NONE ? &compat_surf : NULL,
                                  &d->plat_ctx);
#elif defined(LNV_PLATFORM_LINUX)
    r = lnv_gles3_ctx_create_egl_(d->ctx, d->create_flags,
                                  compat_surf.kind != LNV_NATIVE_SURFACE_NONE ? &compat_surf : NULL,
                                  &d->plat_ctx);
    if (d->compat_kind == LNV_NATIVE_SURFACE_WAYLAND) {
        /* Never fall back to GLX/X11 when caller explicitly bound a Wayland display. */
    } else if (r == LNV_OK && !d->plat_ctx->has_window_surface) {
        /* Upgrade surfaceless EGL to windowed GLX whenever DISPLAY is set and caller did not bind
         * a Wayland display — including Wayland+XWayland sessions where WAYLAND_DISPLAY is also set
         * (e.g. SDL_VIDEO_DRIVER=x11; KI-1000). */
        const char *x_dpy = getenv("DISPLAY");
        if (x_dpy != NULL && x_dpy[0] != '\0') {
            LnvGlPlatformCtx_ *glx_ctx = NULL;
            LnvGlProcs_ glx_gl;
            LnvGlProbe_ glx_probe;
            memset(&glx_gl, 0, sizeof(glx_gl));
            memset(&glx_probe, 0, sizeof(glx_probe));
            /* Unbind & release surfaceless EGL before calling glXMakeContextCurrent: GLVND forbids
             * switching a thread directly from an active EGL context to a GLX context (BadAccess). */
            d->plat_ctx->destroy(d->plat_ctx);
            d->plat_ctx = NULL;
            if (lnv_gles3_ctx_create_glx_(d->ctx, d->create_flags, &glx_ctx) == LNV_OK &&
                glx_ctx->has_window_surface &&
                lnv_gles3_load_and_probe_(d->ctx, glx_ctx->get_proc, glx_ctx->get_proc_user,
                                          &glx_gl, &glx_probe) == LNV_OK &&
                !((d->create_flags & LNV_GPU_DEVICE_SOFTWARE) != 0u && !glx_probe.software) &&
                !((d->create_flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) != 0u && glx_probe.software)) {
                d->plat_ctx = glx_ctx;
            } else {
                if (glx_ctx != NULL) glx_ctx->destroy(glx_ctx);
                r = lnv_gles3_ctx_create_egl_(d->ctx, d->create_flags,
                                              compat_surf.kind != LNV_NATIVE_SURFACE_NONE ? &compat_surf : NULL,
                                              &d->plat_ctx);
            }
        }
    } else if (r != LNV_OK) {
        r = lnv_gles3_ctx_create_glx_(d->ctx, d->create_flags, &d->plat_ctx);
    }
#elif defined(LNV_PLATFORM_WINDOWS)
    r = lnv_gles3_ctx_create_wgl_(d->ctx, d->create_flags, &d->plat_ctx);
#else
    r = lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3 backend is not supported on this platform");
#endif
    if (r != LNV_OK) {
        gles3_release_context_objects_(d);
        return r;
    }

    r = lnv_gles3_load_and_probe_(d->ctx, d->plat_ctx->get_proc, d->plat_ctx->get_proc_user, &d->gl, &d->probe);
    if (r != LNV_OK) {
        gles3_release_context_objects_(d);
        return r;
    }

    if ((d->create_flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) != 0u && d->probe.software) {
        r = lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                             "GLES3: REQUIRE_HARDWARE requested but only software renderer '%s' is available",
                             d->probe.renderer);
        gles3_release_context_objects_(d);
        return r;
    }
    if ((d->create_flags & LNV_GPU_DEVICE_SOFTWARE) != 0u && !d->probe.software) {
        r = lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                             "GLES3: LNV_GPU_DEVICE_SOFTWARE requested but '%s' is a hardware renderer",
                             d->probe.renderer);
        gles3_release_context_objects_(d);
        return r;
    }

    if (!d->probe.is_es) {
        d->gl.Enable(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
    }
    /* On by default in OpenGL, and Adreno does it in 8 bit sRGB targets: a pixel would depend on its place in the texture. */
    d->gl.Disable(LNV_GL_DITHER);
    /* ADR-0020 §4.3 / §5: actually configure [0, 1] clip depth whenever DEPTH_CLIP_ZERO_TO_ONE is advertised. */
    if (d->probe.has_clip_control && d->gl.ClipControl != NULL) {
        d->gl.ClipControl(LNV_GL_LOWER_LEFT, LNV_GL_ZERO_TO_ONE);
    }
    d->gl.GenFramebuffers(1, &d->draw_fbo);
    d->gl.GenFramebuffers(1, &d->read_fbo);
    d->gl.GenVertexArrays(1, &d->default_vao);
    if (d->draw_fbo == 0u || d->read_fbo == 0u || d->default_vao == 0u) {
        gles3_release_context_objects_(d);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    if (!d->plat_ctx->has_robustness || d->gl.GetGraphicsResetStatus == NULL) {
        LNV_LOG_INFOF(d->ctx, "gpu",
                      "GLES3: context robustness extension unavailable; driver GPU reset detection disabled");
    }

    gles3_fill_caps_(d);
    gles3_fill_format_features_(d);
    gles3_sc_invalidate_all_(d);
    return LNV_OK;
}

static void gles3_device_release_(void *self)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    if (d == NULL) return;
    if (d->is_embedded) {
        /* Host may already have destroyed or unbound the old GL context before calling
         * lnv_gpu_device_lost (RFC-0027 §1): mark lost first so release makes zero GL calls. */
        d->is_lost = true;
        d->in_restore = false;
        gles3_release_context_objects_(d);
        memset(&d->gl, 0, sizeof(d->gl));
        return;
    }
    gles3_release_context_objects_(d);
}

static LnvResult gles3_device_recreate_(void *self, const void *import, uint64_t completed)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    LnvResult r;
    if (d == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (d->is_embedded) {
        r = gles3_init_embedded_context_(d, (const LnvGpuGles3Import *)import);
        if (r != LNV_OK) return r;
        d->completed_frame = completed;
        return LNV_OK;
    }
    (void)import;
    d->is_lost = false;
    r = gles3_init_context_(d);
    if (r != LNV_OK) return r;
    d->completed_frame = completed;
    return LNV_OK;
}

static void gles3_destroy_(void *self)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    const LnvAllocator *alloc;
    if (d == NULL) return;
    alloc = d->alloc;
    gles3_release_context_objects_(d);
    lnv_free(alloc, d, sizeof(*d), LNV_ALIGNOF(Gles3Device_));
}

static LnvResult gles3_swapchain_wait_(void *self, LnvGpuNative native, int64_t timeout_ns)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    if (sc == NULL || d->plat_ctx == NULL || d->plat_ctx->swapchain_wait == NULL) return LNV_OK;
    return d->plat_ctx->swapchain_wait(d->plat_ctx, sc->plat_sc, timeout_ns);
}

static LnvResult gles3_swapchain_set_present_feedback_(void *self, LnvGpuNative native, bool enabled, uint64_t present_count)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    if (sc == NULL || d->plat_ctx == NULL || d->plat_ctx->swapchain_set_present_feedback == NULL) return LNV_ERR_UNSUPPORTED;
    return d->plat_ctx->swapchain_set_present_feedback(d->plat_ctx, sc->plat_sc, enabled, present_count);
}

static uint32_t gles3_swapchain_poll_present_feedback_(void *self, LnvGpuNative native, LnvGpuPresentFeedback *out, uint32_t capacity)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    if (sc == NULL || d->plat_ctx == NULL || d->plat_ctx->swapchain_poll_present_feedback == NULL) return 0u;
    return d->plat_ctx->swapchain_poll_present_feedback(d->plat_ctx, sc->plat_sc, out, capacity);
}

static const LnvGpuBackendInterface g_gles3_iface = {
    (uint32_t)sizeof(LnvGpuBackendInterface),
    LNV_GPU_BACKEND_GLES3,
    "gles3",
    gles3_destroy_,
    gles3_caps_,
    gles3_buffer_create_,
    gles3_upload_buffer_create_,
    gles3_buffer_destroy_,
    gles3_upload_flush_,
    gles3_buffer_read_,
    gles3_texture_create_,
    gles3_texture_destroy_,
    gles3_sampler_create_,
    gles3_sampler_destroy_,
    gles3_shader_create_,
    gles3_shader_destroy_,
    gles3_pipeline_create_,
    gles3_pipeline_destroy_,
    NULL, /* set_debug_name */
    gles3_execute_,
    gles3_end_frame_,
    gles3_completed_frame_,
    gles3_wait_frame_,
    gles3_swapchain_create_,
    gles3_swapchain_destroy_,
    gles3_swapchain_resize_,
    gles3_swapchain_acquire_,
    gles3_swapchain_present_,
    gles3_device_release_,
    gles3_device_recreate_,
    gles3_swapchain_wait_,
    gles3_timing_create_,
    gles3_timing_destroy_,
    gles3_timing_begin_frame_,
    gles3_timing_end_frame_,
    gles3_timing_read_,
    gles3_format_features_,
    NULL, NULL,                   /* compute: intentionally unsupported in 1.0 GLES3 */
    gles3_swapchain_set_present_feedback_,
    gles3_swapchain_poll_present_feedback_,
    gles3_surface_color_spaces_,
    gles3_swapchain_set_color_space_,
    NULL, NULL, NULL,   /* pipeline cache */
};

LnvResult lnv_gpu_gles3_backend_create_(LnvContext *ctx, const LnvGpuDeviceDesc *desc,
                                        const struct LnvGpuGles3Import *import,
                                        const LnvGpuBackendInterface **out_iface, void **out_self)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    Gles3Device_ *d;
    LnvResult r;
    (void)import;

    d = (Gles3Device_ *)gles3_zalloc_(alloc, sizeof(*d), LNV_ALIGNOF(Gles3Device_));
    if (d == NULL) return LNV_ERR_OUT_OF_MEMORY;
    d->ctx = ctx;
    d->alloc = alloc;
    d->create_flags = desc->flags;
    d->is_embedded = (import != NULL);
    {
        bool no_cache_on = false;
#if defined(_MSC_VER)
        char *no_cache = NULL;
        size_t no_cache_len = 0u;
        if (_dupenv_s(&no_cache, &no_cache_len, "LNV_GLES3_DISABLE_CACHE") == 0 && no_cache != NULL) {
            no_cache_on = (no_cache[0] != '\0' && strcmp(no_cache, "0") != 0);
            free(no_cache);
        }
#else
        const char *no_cache = getenv("LNV_GLES3_DISABLE_CACHE");
        no_cache_on = (no_cache != NULL && no_cache[0] != '\0' && strcmp(no_cache, "0") != 0);
#endif
        d->disable_cache_for_test = no_cache_on;
    }
    if (desc->compatible_surface != NULL) {
        d->compat_kind = desc->compatible_surface->kind;
        d->compat_display = desc->compatible_surface->display;
    }

    if (import != NULL) {
        r = gles3_init_embedded_context_(d, import);
        d->in_restore = false;
    } else {
        r = gles3_init_context_(d);
    }
    if (r != LNV_OK) {
        gles3_destroy_(d);
        return r;
    }

    LNV_LOG_INFOF(ctx, "gpu", "GLES3 initialized: %s (%s %d.%d, renderer='%s', software=%d, embedded=%d)",
                  d->probe.is_es ? "OpenGL ES" : "Desktop GL Core",
                  d->probe.vendor, d->probe.major, d->probe.minor, d->probe.renderer,
                  d->probe.software ? 1 : 0, d->is_embedded ? 1 : 0);

    *out_iface = &g_gles3_iface;
    *out_self = d;
    return LNV_OK;
}

/* ==== Public Embedded GLES3 / GL 3.3 Core API (RFC-0027) ====================================== */

static bool gles3_sample_count_valid_(uint32_t s)
{
    return s == 0u || s == 1u || s == 2u || s == 4u || s == 8u;
}

LnvResult lnv_gpu_device_import_gles3(LnvContext *ctx, const LnvGpuGles3Import *import,
                                      const LnvGpuDeviceDesc *desc, LnvGpuDevice **out_device)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const LnvGpuBackendInterface *iface = NULL;
    void *self = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(out_device != NULL);
    *out_device = NULL;
    LNV_VERIFY_ARG(ctx != NULL && import != NULL);
    if (!LNV_DESC_HAS(import, LnvGpuGles3Import, flags) || import->get_proc_address == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_gpu_device_import_gles3: need size and get_proc_address");
    }
    if ((import->flags & ~LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY) != 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_gpu_device_import_gles3: unknown flags 0x%x", (unsigned)import->flags);
    }
    if (desc != NULL) {
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, flags)) dd.flags = desc->flags;
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, frames_in_flight)) dd.frames_in_flight = desc->frames_in_flight;
        if (LNV_DESC_HAS(desc, LnvGpuDeviceDesc, upload_ring_size)) dd.upload_ring_size = desc->upload_ring_size;
    }
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD,
                                "lnv_gpu_device_import_gles3: not the context's owner thread");
    }
    r = lnv_gpu_gles3_backend_create_(ctx, &dd, import, &iface, &self);
    if (r != LNV_OK) return r;
    r = lnv_gpu_device_create_custom(ctx, &dd, iface, self, out_device);
    if (r != LNV_OK) {
        iface->destroy(self);
        return r;
    }
    (*out_device)->origin = LNV_GPU_ORIGIN_IMPORTED;
    ((Gles3Device_ *)self)->owner_dev = *out_device;
    return LNV_OK;
}

LnvResult lnv_gpu_device_restore_gles3(LnvGpuDevice *device, const LnvGpuGles3Import *import)
{
    static const char fn[] = "lnv_gpu_device_restore_gles3";
    Gles3Device_ *d;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    d = (Gles3Device_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_GLES3);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (d == NULL || device->origin != LNV_GPU_ORIGIN_IMPORTED) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not an imported GLES3 device", fn);
    }
    if (!LNV_DESC_HAS(import, LnvGpuGles3Import, flags) || import->get_proc_address == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need size and get_proc_address", fn);
    }
    if ((import->flags & ~LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY) != 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags 0x%x", fn, (unsigned)import->flags);
    }
    if (!device->released) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: report loss with lnv_gpu_device_lost first", fn);
    }
    if (device->in_frame) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: cannot restore while a frame is open", fn);
    }
    r = lnv_gpu_device_rebuild_(device, import, fn);
    d->in_restore = false;
    return r;
}

LnvResult lnv_gpu_texture_import_gles3(LnvGpuDevice *device, const LnvGpuGles3TextureImport *import,
                                       LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_gles3";
    const uint32_t known = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET |
                           LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    Gles3Device_ *d;
    Gles3Texture_ *t;
    Gles3Fmt_ gm;
    LnvGpuTextureDesc desc;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0u;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (Gles3Device_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_GLES3);
    if (d == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not a GLES3 device", fn);
    }
    if (!LNV_DESC_HAS(import, LnvGpuGles3TextureImport, debug_name) || import->texture == 0u ||
        import->width == 0u || import->height == 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: need size, non-zero texture, width, and height", fn);
    }
    if (import->usage == 0u || (import->usage & ~known) != 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: usage must be a subset of SAMPLED | RENDER_TARGET | COPY_SRC | COPY_DST", fn);
    }
    if (import->width > d->caps.max_texture_2d || import->height > d->caps.max_texture_2d) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: texture size %ux%u exceeds max_texture_2d %u",
                             fn, import->width, import->height, d->caps.max_texture_2d);
    }
    if (!gles3_map_format_(&d->probe, import->format, &gm)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: unsupported format %u", fn, (unsigned)import->format);
    }
    if ((import->usage & LNV_GPU_TEXTURE_RENDER_TARGET) != 0u &&
        (gles3_format_features_(d, import->format) & LNV_GPU_FORMAT_FEATURE_RENDER_TARGET) == 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: format %u is not renderable", fn,
                             (unsigned)import->format);
    }
    if (gles3_is_lost_(d)) {
        return lnv_gpu_fail_(device, LNV_ERR_DEVICE_LOST, "%s: device is lost", fn);
    }

    t = (Gles3Texture_ *)gles3_zalloc_(d->alloc, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
    if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    t->id = (LnvGLuint)import->texture;
    t->target = LNV_GL_TEXTURE_2D;
    t->is_imported = true;
    t->is_host_fbo = false;
    t->y_up = import->y_up;
    t->fmt = gm;

    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.format = import->format;
    desc.width = import->width;
    desc.height = import->height;
    desc.mip_levels = 1u;
    desc.sample_count = 1u;
    desc.usage = import->usage;
    desc.debug_name = import->debug_name;
    desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    desc.array_layers = 1u;
    t->desc = desc;

    r = lnv_gpu_texture_adopt_(device, &desc, (LnvGpuNative)(uintptr_t)t, out_texture);
    if (r != LNV_OK) {
        lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
    }
    return r;
}

LnvResult lnv_gpu_texture_import_gles3_fbo(LnvGpuDevice *device, const LnvGpuGles3FboImport *import,
                                           LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_import_gles3_fbo";
    Gles3Device_ *d;
    Gles3Texture_ *t;
    Gles3Fmt_ gm;
    LnvGpuTextureDesc desc;
    uint32_t samples;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0u;
    LNV_VERIFY_ARG(device != NULL && import != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    d = (Gles3Device_ *)lnv_gpu_backend_self_(device, LNV_GPU_BACKEND_GLES3);
    if (d == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: not a GLES3 device", fn);
    }
    if (!LNV_DESC_HAS(import, LnvGpuGles3FboImport, debug_name) ||
        import->width == 0u || import->height == 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: need size, non-zero width, and non-zero height", fn);
    }
    if (!gles3_sample_count_valid_(import->sample_count)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: invalid sample_count %u (expected 0, 1, 2, 4, or 8)",
                             fn, import->sample_count);
    }
    samples = import->sample_count == 0u ? 1u : import->sample_count;
    if (samples > d->caps.max_msaa_samples) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: sample_count %u exceeds max_msaa_samples %u",
                             fn, samples, d->caps.max_msaa_samples);
    }
    if (import->width > d->caps.max_texture_2d || import->height > d->caps.max_texture_2d) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: FBO size %ux%u exceeds max_texture_2d %u",
                             fn, import->width, import->height, d->caps.max_texture_2d);
    }
    if (!gles3_map_format_(&d->probe, import->format, &gm) ||
        (gles3_format_features_(d, import->format) & LNV_GPU_FORMAT_FEATURE_RENDER_TARGET) == 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: format %u is not renderable",
                             fn, (unsigned)import->format);
    }
    if (gles3_is_lost_(d)) {
        return lnv_gpu_fail_(device, LNV_ERR_DEVICE_LOST, "%s: device is lost", fn);
    }

    t = (Gles3Texture_ *)gles3_zalloc_(d->alloc, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
    if (t == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    t->id = (LnvGLuint)import->fbo;
    t->target = LNV_GL_FRAMEBUFFER;
    t->is_imported = true;
    t->is_host_fbo = true;
    t->y_up = import->y_up;
    t->fmt = gm;

    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.format = import->format;
    desc.width = import->width;
    desc.height = import->height;
    desc.mip_levels = 1u;
    desc.sample_count = samples;
    desc.usage = LNV_GPU_TEXTURE_RENDER_TARGET; /* color-only, write-only (ADR-0020 OQ-4) */
    desc.debug_name = import->debug_name;
    desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    desc.array_layers = 1u;
    t->desc = desc;

    r = lnv_gpu_texture_adopt_(device, &desc, (LnvGpuNative)(uintptr_t)t, out_texture);
    if (r != LNV_OK) {
        lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
    }
    return r;
}

/* ==== Internal test-only hooks (not LNV_API) ================================================== */

void lnv_gles3_force_make_current_fail_for_test_(LnvGpuDevice *dev, bool fail)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) d->force_make_current_fail_for_test = fail;
}

bool lnv_gles3_handles_zero_for_test_(const LnvGpuDevice *dev)
{
    const Gles3Device_ *d = (const Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    uint32_t i;
    if (d == NULL) return false;
    if (d->dummy_fs != 0u || d->draw_fbo != 0u || d->read_fbo != 0u || d->default_vao != 0u) return false;
    for (i = 0u; i < LNV_GLES3_SYNC_RING; ++i) {
        if (d->syncs[i].sync != NULL || d->syncs[i].frame != 0u) return false;
    }
    return true;
}

void lnv_gles3_force_no_base_vertex_for_test_(LnvGpuDevice *dev, bool disable)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) d->force_no_base_vertex_for_test = disable;
}

void lnv_gles3_cache_stats_reset_for_test_(LnvGpuDevice *dev)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) memset(&d->cache_stats, 0, sizeof(d->cache_stats));
}

void lnv_gles3_cache_stats_get_for_test_(const LnvGpuDevice *dev, LnvGles3CacheStats_ *out)
{
    const Gles3Device_ *d = (const Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (out == NULL) return;
    if (d == NULL) memset(out, 0, sizeof(*out));
    else *out = d->cache_stats;
}

void lnv_gles3_invalidate_cache_for_test_(LnvGpuDevice *dev)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) gles3_sc_invalidate_all_(d);
}

void lnv_gles3_set_embedded_for_test_(LnvGpuDevice *dev, bool embedded)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) d->is_embedded = embedded;
}

void lnv_gles3_set_cache_enabled_for_test_(LnvGpuDevice *dev, bool enabled)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) {
        d->disable_cache_for_test = !enabled;
        if (!enabled) gles3_sc_invalidate_all_(d);
    }
}

void lnv_gles3_set_invalidate_fb_hook_for_test_(LnvGpuDevice *dev, LnvGles3InvalidateFbHook_ fn, void *user)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) {
        d->inv_fb_hook_for_test = fn;
        d->inv_fb_user_for_test = user;
    }
}

void lnv_gles3_capture_next_present_for_test_(LnvGpuDevice *dev, unsigned char *dst_top_down, uint32_t w, uint32_t h)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL) {
        d->capture_dst_for_test = dst_top_down;
        d->capture_w_for_test = w;
        d->capture_h_for_test = h;
    }
}

bool lnv_gles3_has_window_surface_for_test_(const LnvGpuDevice *dev)
{
    const Gles3Device_ *d = (const Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    return (d != NULL && d->plat_ctx != NULL && d->plat_ctx->has_window_surface);
}

static bool gles3_plat_false_for_test_(LnvGlPlatformCtx_ *self)
{
    (void)self;
    return false;
}

void lnv_gles3_set_plat_make_current_fail_for_test_(LnvGpuDevice *dev)
{
    Gles3Device_ *d = (Gles3Device_ *)lnv_gpu_backend_self_(dev, LNV_GPU_BACKEND_GLES3);
    if (d != NULL && d->plat_ctx != NULL) {
        d->plat_ctx->is_current = gles3_plat_false_for_test_;
        d->plat_ctx->make_current = gles3_plat_false_for_test_;
    }
}
