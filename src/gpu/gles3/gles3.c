/*
 * Lunivect GPU - OpenGL ES 3.0 / Desktop OpenGL 3.3 Core shared compatibility backend (ADR-0020).
 * SPDX-License-Identifier: MIT
 *
 * T7-GPU-01 Part 1 (3a): context creation, strict version/limit validation, caps and format_features,
 * buffers, upload/readback, textures (2D / 2D_ARRAY / CUBE / MSAA), samplers, render-pass clears,
 * buffer/texture copies, and per-frame glFenceSync completion tracking.
 */
#include "../common/gpu_internal.h"
#include "gles3_gl_defs.h"

#include <stdio.h>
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

typedef struct Gles3BoundSlot_ {
    bool set;
    LnvGpuBindingKind kind;
    LnvGpuNative object;
    uint64_t offset;
    uint64_t range;
} Gles3BoundSlot_;

typedef struct Gles3Device_ {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    uint32_t create_flags;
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

    /* Active render-pass state */
    bool in_pass;
    bool pass_is_default_fb;
    Gles3Swapchain_ *pass_swapchain;
    uint32_t pass_width;
    uint32_t pass_height;
    uint32_t pass_color_count;
    LnvGpuPassAttachment pass_attachments[LNV_GPU_MAX_COLOR_TARGETS];
    bool pass_has_depth;
    bool pass_depth_read_only;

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

static void gles3_fill_format_features_(Gles3Device_ *d)
{
    const LnvGlProbe_ *pr = &d->probe;
    bool has_msaa = pr->max_msaa_samples >= 2u;
    uint32_t fi;
    memset(d->fmt_features, 0, sizeof(d->fmt_features));

    for (fi = 1u; fi < LNV_GPU_FORMAT_COUNT_; ++fi) {
        LnvGpuFormat f = (LnvGpuFormat)fi;
        Gles3Fmt_ gm;
        LnvGpuFormatFeatures feat = 0u;
        if (!gles3_map_format_(pr, f, &gm)) continue;
        switch (f) {
        case LNV_GPU_FORMAT_R8_UNORM:
        case LNV_GPU_FORMAT_RG8_UNORM:
        case LNV_GPU_FORMAT_RGBA8_UNORM:
        case LNV_GPU_FORMAT_RGBA8_UNORM_SRGB:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                   LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
            if (f == LNV_GPU_FORMAT_RGBA8_UNORM || f == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB) {
                feat |= LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
            }
            if (has_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            break;
        case LNV_GPU_FORMAT_BGRA8_UNORM:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE;
            if (!pr->is_es || pr->has_bgra8_storage) {
                feat |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
                if (has_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            }
            break;
        case LNV_GPU_FORMAT_BGRA8_UNORM_SRGB:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                   LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
            if (has_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            break;
        case LNV_GPU_FORMAT_R16_FLOAT:
        case LNV_GPU_FORMAT_RG16_FLOAT:
        case LNV_GPU_FORMAT_RGBA16_FLOAT:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED;
            if (pr->has_texture_half_float_linear) feat |= LNV_GPU_FORMAT_FEATURE_FILTERABLE;
            if (pr->has_color_buffer_half_float) {
                feat |= LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
                if (pr->has_float_blend) feat |= LNV_GPU_FORMAT_FEATURE_BLENDABLE;
                if (has_msaa && (!pr->is_es || pr->has_color_buffer_float)) {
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
                if (has_msaa && !pr->is_es) {
                    feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
                }
            }
            break;
        case LNV_GPU_FORMAT_R32_UINT:
            /* Integer formats: never filterable, never blendable, never MSAA_RESOLVE (ADR-0020 §5). */
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
            if (has_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA;
            break;
        case LNV_GPU_FORMAT_R16_UNORM:
        case LNV_GPU_FORMAT_RG16_UNORM:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                   LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
            if (has_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE;
            break;
        case LNV_GPU_FORMAT_D16_UNORM:
        case LNV_GPU_FORMAT_D24_UNORM_S8_UINT:
        case LNV_GPU_FORMAT_D32_FLOAT:
        case LNV_GPU_FORMAT_D32_FLOAT_S8_UINT:
            feat = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL;
            if (has_msaa) feat |= LNV_GPU_FORMAT_FEATURE_MSAA;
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
    c->present_wait = false;

    /* ADR-0020 §5: strictly honest feature bits (compute, storage, indirect are 0 in 1.0 GLES3). */
    c->features = LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET;
    if (c->max_msaa_samples >= 2u) c->features |= LNV_GPU_FEATURE_MSAA_RESOLVE;
    if (pr->has_clip_control) c->features |= LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE;
    if (pr->has_base_vertex) c->features |= LNV_GPU_FEATURE_DRAW_BASE_VERTEX;
    if (pr->has_independent_blend) c->features |= LNV_GPU_FEATURE_INDEPENDENT_BLEND;
    if (pr->has_anisotropy) c->features |= LNV_GPU_FEATURE_ANISOTROPY;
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

/* ==== Helpers ================================================================================= */

static LNV_THREAD_LOCAL const LnvGlPlatformCtx_ *g_gles3_current_ctx_ = NULL;

static void gles3_ensure_current_(Gles3Device_ *d)
{
    if (d != NULL && d->plat_ctx != NULL && g_gles3_current_ctx_ != d->plat_ctx) {
        if (d->plat_ctx->make_current != NULL && d->plat_ctx->make_current(d->plat_ctx)) {
            g_gles3_current_ctx_ = d->plat_ctx;
        }
    }
}

static LnvGLenum gles3_check_err_(Gles3Device_ *d)
{
    return d->gl.GetError();
}

static void gles3_clear_errors_(Gles3Device_ *d)
{
    int i;
    for (i = 0; i < 16 && d->gl.GetError() != LNV_GL_NO_ERROR; ++i) {}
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
    LnvGLenum err;
    b = (Gles3Buffer_ *)gles3_zalloc_(d->alloc, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
    if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;

    b->size = desc->byte_size;
    b->usage = desc->usage;
    b->memory = desc->memory;
    b->target = gles3_buffer_target_(desc->usage, desc->memory);

    gles3_ensure_current_(d);
    gles3_clear_errors_(d);
    d->gl.GenBuffers(1, &b->id);
    if (b->id == 0u) {
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    d->gl.BindBuffer(b->target, b->id);
    d->gl.BufferData(b->target, (LnvGLsizeiptr)desc->byte_size, initial_data, gles3_buffer_usage_(desc->memory));
    d->gl.BindBuffer(b->target, 0u);
    err = gles3_check_err_(d);
    if (err != LNV_GL_NO_ERROR) {
        d->gl.DeleteBuffers(1, &b->id);
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        return err == LNV_GL_OUT_OF_MEMORY ? LNV_ERR_OUT_OF_MEMORY
                                           : lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 buffer_create GL error 0x%x", err);
    }
    *out = (LnvGpuNative)(uintptr_t)b;
    return LNV_OK;
}

static LnvResult gles3_upload_buffer_create_(void *self, uint64_t size, LnvGpuNative *out, void **out_mapped)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b;
    LnvGLenum err;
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

    gles3_ensure_current_(d);
    gles3_clear_errors_(d);
    d->gl.GenBuffers(1, &b->id);
    if (b->id == 0u) {
        lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, b->id);
    d->gl.BufferData(LNV_GL_COPY_READ_BUFFER, (LnvGLsizeiptr)size, NULL, LNV_GL_STREAM_DRAW);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
    err = gles3_check_err_(d);
    if (err != LNV_GL_NO_ERROR) {
        d->gl.DeleteBuffers(1, &b->id);
        lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
        lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
        return err == LNV_GL_OUT_OF_MEMORY ? LNV_ERR_OUT_OF_MEMORY
                                           : lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 upload_buffer GL error 0x%x", err);
    }
    *out = (LnvGpuNative)(uintptr_t)b;
    *out_mapped = b->cpu_upload;
    return LNV_OK;
}

static void gles3_upload_flush_(void *self, LnvGpuNative native, uint64_t offset, uint64_t size)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b = (Gles3Buffer_ *)(uintptr_t)native;
    if (b == NULL || b->cpu_upload == NULL || size == 0u) return;
    gles3_ensure_current_(d);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, b->id);
    d->gl.BufferSubData(LNV_GL_COPY_READ_BUFFER, (LnvGLintptr)offset, (LnvGLsizeiptr)size, b->cpu_upload + offset);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
}

static void gles3_buffer_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b = (Gles3Buffer_ *)(uintptr_t)native;
    if (b == NULL) return;
    gles3_ensure_current_(d);
    if (b->id != 0u) d->gl.DeleteBuffers(1, &b->id);
    if (b->cpu_upload != NULL) lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
    lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
}

static LnvResult gles3_buffer_read_(void *self, LnvGpuNative native, uint64_t offset, void *dst, uint64_t size)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b = (Gles3Buffer_ *)(uintptr_t)native;
    void *mapped;
    if (b == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (size == 0u) return LNV_OK;
    if (b->cpu_upload != NULL) {
        memcpy(dst, b->cpu_upload + offset, (size_t)size);
        return LNV_OK;
    }
    gles3_ensure_current_(d);
    gles3_clear_errors_(d);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, b->id);
    mapped = d->gl.MapBufferRange(LNV_GL_COPY_READ_BUFFER, (LnvGLintptr)offset, (LnvGLsizeiptr)size,
                                  LNV_GL_MAP_READ_BIT);
    if (mapped == NULL) {
        LnvGLenum err = gles3_check_err_(d);
        d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
        return lnv_context_fail(d->ctx, LNV_ERR_IO, "GLES3 buffer_read MapBufferRange failed (0x%x)", err);
    }
    memcpy(dst, mapped, (size_t)size);
    (void)d->gl.UnmapBuffer(LNV_GL_COPY_READ_BUFFER);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
    return LNV_OK;
}

/* ==== Textures ================================================================================ */

static void gles3_upload_subimage_(Gles3Device_ *d, const Gles3Texture_ *t, uint32_t mip, uint32_t layer,
                                   uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                   uint32_t row_pitch, const void *pixels_or_offset)
{
    uint32_t row_pixels = (row_pitch != 0u && t->fmt.bpp != 0u) ? (row_pitch / t->fmt.bpp) : 0u;
    d->gl.PixelStorei(LNV_GL_UNPACK_ALIGNMENT, 1);
    d->gl.PixelStorei(LNV_GL_UNPACK_ROW_LENGTH, (LnvGLint)row_pixels);
    d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_ROWS, 0);
    d->gl.PixelStorei(LNV_GL_UNPACK_SKIP_PIXELS, 0);

    d->gl.BindTexture(t->target, t->id);
    if (t->target == LNV_GL_TEXTURE_2D) {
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
    d->gl.BindTexture(t->target, 0u);
    d->gl.PixelStorei(LNV_GL_UNPACK_ROW_LENGTH, 0);
}

static LnvResult gles3_texture_create_(void *self, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                       LnvGpuNative *out)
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

    gles3_ensure_current_(d);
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
        d->gl.BindTexture(t->target, t->id);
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
        d->gl.BindTexture(t->target, 0u);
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

static void gles3_texture_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Texture_ *t = (Gles3Texture_ *)(uintptr_t)native;
    if (t == NULL) return;
    gles3_ensure_current_(d);
    if (t->id != 0u) {
        if (t->is_rbo) d->gl.DeleteRenderbuffers(1, &t->id);
        else d->gl.DeleteTextures(1, &t->id);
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

    gles3_ensure_current_(d);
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
    gles3_ensure_current_(d);
    if (s->id != 0u) d->gl.DeleteSamplers(1, &s->id);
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

    gles3_ensure_current_(d);
    r = gles3_compile_shader_obj_(d, gl_stage, (const char *)desc->code, desc->code_size, desc->debug_name, &s->id);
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
    gles3_ensure_current_(d);
    if (s->id != 0u) d->gl.DeleteShader(s->id);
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

static LnvResult gles3_pipeline_create_(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vs_nat,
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
    gles3_ensure_current_(d);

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
        d->gl.UseProgram(prog);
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
                d->gl.UseProgram(0u);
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
        d->gl.UseProgram(0u);
    }

    *out = (LnvGpuNative)(uintptr_t)p;
    return LNV_OK;
}

static void gles3_pipeline_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Pipeline_ *p = (Gles3Pipeline_ *)(uintptr_t)native;
    if (p == NULL) return;
    gles3_ensure_current_(d);
    if (d->cur_pipe == p) d->cur_pipe = NULL;
    if (p->program != 0u) d->gl.DeleteProgram(p->program);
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
    if (d->gl.DepthRangef != NULL) d->gl.DepthRangef(n, f);
    else if (d->gl.DepthRange != NULL) d->gl.DepthRange((double)n, (double)f);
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
    if (p == NULL || !p->has_depth || !p->depth_stencil.stencil_test) {
        d->gl.Disable(LNV_GL_STENCIL_TEST);
        return;
    }
    ds = &p->depth_stencil;
    d->gl.Enable(LNV_GL_STENCIL_TEST);
    d->gl.StencilFuncSeparate(LNV_GL_FRONT, gles3_compare_(ds->stencil_front.compare), (LnvGLint)d->stencil_ref,
                              ds->stencil_read_mask);
    d->gl.StencilFuncSeparate(LNV_GL_BACK, gles3_compare_(ds->stencil_back.compare), (LnvGLint)d->stencil_ref,
                              ds->stencil_read_mask);
    d->gl.StencilOpSeparate(LNV_GL_FRONT, gles3_stencil_op_(ds->stencil_front.fail_op),
                            gles3_stencil_op_(ds->stencil_front.depth_fail_op),
                            gles3_stencil_op_(ds->stencil_front.pass_op));
    d->gl.StencilOpSeparate(LNV_GL_BACK, gles3_stencil_op_(ds->stencil_back.fail_op),
                            gles3_stencil_op_(ds->stencil_back.depth_fail_op),
                            gles3_stencil_op_(ds->stencil_back.pass_op));
    d->gl.StencilMaskSeparate(LNV_GL_FRONT_AND_BACK, ds->stencil_write_mask);
}

static void gles3_apply_pipeline_(Gles3Device_ *d, const Gles3Pipeline_ *p)
{
    uint32_t i;
    d->cur_pipe = p;
    d->gl.UseProgram(p->program);

    /* NDC fix uniform: offscreen FBOs flip Y (-1) so row 0 is top; default swapchain FBO keeps +1.
     * Both remap HLSL depth [0, 1] -> GL [-1, +1] via z' = 2*z - w (u_lnv_ndc_fix = (y_sign, 2, -1, 0)). */
    if (p->ndc_fix_loc >= 0) {
        LnvGLfloat ndc[4];
        ndc[0] = d->pass_is_default_fb ? 1.0f : -1.0f;
        ndc[1] = 2.0f;
        ndc[2] = -1.0f;
        ndc[3] = 0.0f;
        d->gl.Uniform4fv(p->ndc_fix_loc, 1, ndc);
    }

    /* Cull & front-face winding (Y-flip on offscreen FBOs reverses screen-space triangle winding). */
    if (p->cull_mode == LNV_GPU_CULL_NONE) {
        d->gl.Disable(LNV_GL_CULL_FACE);
    } else {
        d->gl.Enable(LNV_GL_CULL_FACE);
        d->gl.CullFace(p->cull_mode == LNV_GPU_CULL_FRONT ? LNV_GL_FRONT : LNV_GL_BACK);
    }
    {
        bool cw = (p->front_face == LNV_GPU_FRONT_CW);
        if (!d->pass_is_default_fb) cw = !cw;
        d->gl.FrontFace(cw ? LNV_GL_CW : LNV_GL_CCW);
    }

    /* Depth & polygon offset */
    if (p->has_depth) {
        const LnvGpuDepthStencilState *ds = &p->depth_stencil;
        if (ds->depth_test) {
            LnvGpuCompareOp cmp = ds->depth_compare != 0u ? ds->depth_compare : LNV_GPU_COMPARE_LESS;
            d->gl.Enable(LNV_GL_DEPTH_TEST);
            d->gl.DepthFunc(gles3_compare_(cmp));
        } else {
            d->gl.Disable(LNV_GL_DEPTH_TEST);
        }
        d->gl.DepthMask((ds->depth_write && !d->pass_depth_read_only) ? LNV_GL_TRUE : LNV_GL_FALSE);
        if (ds->depth_bias != 0 || ds->depth_bias_slope_scale != 0.0f) {
            d->gl.Enable(LNV_GL_POLYGON_OFFSET_FILL);
            d->gl.PolygonOffset(ds->depth_bias_slope_scale, (LnvGLfloat)ds->depth_bias);
        } else {
            d->gl.Disable(LNV_GL_POLYGON_OFFSET_FILL);
        }
    } else {
        d->gl.Disable(LNV_GL_DEPTH_TEST);
        d->gl.DepthMask(LNV_GL_FALSE);
        d->gl.Disable(LNV_GL_POLYGON_OFFSET_FILL);
    }
    gles3_apply_stencil_state_(d, p);

    /* Color blend & write masks */
    if (p->color_count == 0u) {
        d->gl.Disable(LNV_GL_BLEND);
        d->gl.ColorMask(LNV_GL_FALSE, LNV_GL_FALSE, LNV_GL_FALSE, LNV_GL_FALSE);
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
    } else {
        const LnvGpuColorTarget *ct = &p->color_targets[0];
        LnvGLboolean r, g, b, a;
        gles3_color_write_mask_bits_(ct->write_mask, &r, &g, &b, &a);
        d->gl.ColorMask(r, g, b, a);
        if (ct->blend.enabled) {
            d->gl.Enable(LNV_GL_BLEND);
            d->gl.BlendFuncSeparate(gles3_blend_factor_(ct->blend.src_color),
                                    gles3_blend_factor_(ct->blend.dst_color),
                                    gles3_blend_factor_(ct->blend.src_alpha),
                                    gles3_blend_factor_(ct->blend.dst_alpha));
            d->gl.BlendEquationSeparate(gles3_blend_op_(ct->blend.color_op), gles3_blend_op_(ct->blend.alpha_op));
        } else {
            d->gl.Disable(LNV_GL_BLEND);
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

static void gles3_bind_draw_resources_(Gles3Device_ *d, uint32_t first_instance, int32_t base_vertex_emul)
{
    const Gles3Pipeline_ *p = d->cur_pipe;
    uint32_t i, new_mask = 0u, to_disable;

    /* 1. Vertex attributes (emulating first_instance via per-instance attribute offset). */
    d->gl.BindVertexArray(d->default_vao);
    for (i = 0u; i < p->attr_count; ++i) {
        const LnvGpuVertexAttribute *a = &p->attrs[i];
        const LnvGpuVertexBufferLayout *vbl;
        const Gles3Buffer_ *vb;
        LnvGLint comps = 0;
        LnvGLenum type = 0u;
        LnvGLboolean norm = LNV_GL_FALSE;
        bool is_int = false;
        uint64_t byte_off;

        if (a->buffer >= p->vb_count || a->buffer >= LNV_GPU_MAX_VERTEX_BUFFERS) continue;
        vb = d->vb_bufs[a->buffer];
        if (vb == NULL) continue;
        if (!gles3_map_vertex_fmt_(a->format, &comps, &type, &norm, &is_int)) continue;

        vbl = &p->vb_layouts[a->buffer];
        byte_off = d->vb_offsets[a->buffer] + (uint64_t)a->offset;
        if (vbl->step == LNV_GPU_STEP_INSTANCE && first_instance > 0u) {
            byte_off += (uint64_t)first_instance * (uint64_t)vbl->stride;
        } else if (vbl->step == LNV_GPU_STEP_VERTEX && base_vertex_emul > 0) {
            byte_off += (uint64_t)base_vertex_emul * (uint64_t)vbl->stride;
        }

        d->gl.BindBuffer(LNV_GL_ARRAY_BUFFER, vb->id);
        d->gl.EnableVertexAttribArray(a->location);
        if (is_int) {
            d->gl.VertexAttribIPointer(a->location, comps, type, (LnvGLsizei)vbl->stride,
                                       (const void *)(uintptr_t)byte_off);
        } else {
            d->gl.VertexAttribPointer(a->location, comps, type, norm, (LnvGLsizei)vbl->stride,
                                      (const void *)(uintptr_t)byte_off);
        }
        d->gl.VertexAttribDivisor(a->location, vbl->step == LNV_GPU_STEP_INSTANCE ? 1u : 0u);
        new_mask |= (1u << a->location);
    }
    to_disable = d->enabled_attrib_mask & ~new_mask;
    for (i = 0u; i < 16u; ++i) {
        if ((to_disable & (1u << i)) != 0u) d->gl.DisableVertexAttribArray(i);
    }
    d->enabled_attrib_mask = new_mask;

    /* 2. Uniform buffers */
    for (i = 0u; i < p->ubo_count; ++i) {
        const Gles3UboBinding_ *ub = &p->ubos[i];
        const Gles3BoundSlot_ *bs = &d->groups[ub->group][ub->binding];
        const Gles3Buffer_ *b;
        if (!bs->set || bs->object == 0u) continue;
        b = (const Gles3Buffer_ *)(uintptr_t)bs->object;
        d->gl.BindBufferRange(LNV_GL_UNIFORM_BUFFER, (LnvGLuint)ub->gl_point, b->id,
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
        d->gl.ActiveTexture(LNV_GL_TEXTURE0 + (LnvGLenum)cs->unit);
        if (tex != NULL && !tex->is_rbo && !tex->is_default_fb) {
            d->gl.BindTexture(tex->target, tex->id);
        }
        d->gl.BindSampler((LnvGLuint)cs->unit, smp_id);
    }
}

static LnvResult gles3_begin_pass_(Gles3Device_ *d, const LnvGpuCmd *cmd)
{
    uint32_t i;
    LnvGLenum draw_bufs[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLenum status;
    bool any_srgb = false;
    bool is_default = false;
    Gles3Swapchain_ *pass_sc = NULL;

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
    d->pass_color_count = cmd->u.begin_pass.count;
    d->pass_depth_read_only = (cmd->u.begin_pass.depth != NULL && cmd->u.begin_pass.depth->depth_read_only);
    for (i = 0u; i < cmd->u.begin_pass.count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
        d->pass_attachments[i] = cmd->u.begin_pass.attachments[i];
        {
            const Gles3Texture_ *t = (const Gles3Texture_ *)(uintptr_t)cmd->u.begin_pass.attachments[i].texture;
            if (t != NULL && t->is_default_fb) {
                is_default = true;
                pass_sc = t->swapchain;
            }
        }
    }
    d->pass_is_default_fb = is_default;
    d->pass_swapchain = pass_sc;

    if (is_default) {
        if (pass_sc == NULL || d->plat_ctx->swapchain_make_current == NULL ||
            !d->plat_ctx->swapchain_make_current(d->plat_ctx, pass_sc->plat_sc)) {
            return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "GLES3 begin_pass: swapchain make_current failed");
        }
        g_gles3_current_ctx_ = NULL; /* surface switched away from offscreen default */
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
        if (cmd->u.begin_pass.count > 0u) {
            LnvGpuFormat fmt = cmd->u.begin_pass.attachments[0].format;
            any_srgb = (fmt == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB || fmt == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB);
        }
        d->pass_has_depth = (cmd->u.begin_pass.depth != NULL);
    } else {
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->draw_fbo);
        for (i = 0u; i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
            if (i < cmd->u.begin_pass.count) {
                const LnvGpuPassAttachment *a = &cmd->u.begin_pass.attachments[i];
                const Gles3Texture_ *t = (const Gles3Texture_ *)(uintptr_t)a->texture;
                gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0 + i, t, a->mip_level, a->array_layer);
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

    d->gl.Disable(LNV_GL_SCISSOR_TEST);
    d->gl.Viewport(0, 0, (LnvGLsizei)cmd->u.begin_pass.width, (LnvGLsizei)cmd->u.begin_pass.height);
    gles3_set_depth_range_(d, 0.0f, 1.0f);
    d->gl.ColorMask(LNV_GL_TRUE, LNV_GL_TRUE, LNV_GL_TRUE, LNV_GL_TRUE);
    d->gl.DepthMask(LNV_GL_TRUE);
    d->gl.StencilMask(0xFFu);

    if (is_default) {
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
        d->gl.Disable(LNV_GL_SCISSOR_TEST);
        for (i = 0u; i < d->pass_color_count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
            const LnvGpuPassAttachment *a = &d->pass_attachments[i];
            if (a->resolve_texture != 0u) {
                const Gles3Texture_ *rt = (const Gles3Texture_ *)(uintptr_t)a->resolve_texture;
                LnvGLenum c0 = LNV_GL_COLOR_ATTACHMENT0;
                LnvGLenum rs, ds;
                d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, d->draw_fbo);
                d->gl.ReadBuffer(LNV_GL_COLOR_ATTACHMENT0 + i);
                d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->read_fbo);
                gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, c0, rt, a->resolve_mip, a->resolve_layer);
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
        /* Detach FBO attachments to prevent feedback loops if a rendered texture is sampled next. */
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, d->draw_fbo);
        for (i = 0u; i < d->pass_color_count && i < LNV_GPU_MAX_COLOR_TARGETS; ++i) {
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0 + i, NULL, 0u, 0u);
        }
        if (d->pass_has_depth) {
            gles3_attach_tex_(d, LNV_GL_DRAW_FRAMEBUFFER, LNV_GL_DEPTH_STENCIL_ATTACHMENT, NULL, 0u, 0u);
        }
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
    } else {
        d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
        /* Restore offscreen default surface for subsequent non-swapchain commands. */
        gles3_ensure_current_(d);
    }

    d->in_pass = false;
    d->pass_is_default_fb = false;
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
     * (R8/RG8/R16F/RG16F/R32F/RG32F/R32UI) fail on many mobile drivers if read as GL_RED/GL_RG. */
    direct_ok = (!d->probe.is_es) || (t->fmt.channels == 4u && t->fmt.pixel_fmt == LNV_GL_RGBA);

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
        /* Safe ES3 4-channel readback + exact channel/pitch repack into destination buffer. */
        LnvGLenum read_fmt = t->fmt.is_int ? LNV_GL_RGBA_INTEGER : LNV_GL_RGBA;
        LnvGLenum read_type = t->fmt.pixel_type;
        size_t read_bpp = (size_t)t->fmt.comp_bytes * 4u;
        size_t read_row_bytes = 0u, read_total = 0u, dst_total = 0u;
        unsigned char *tmp_rgba = NULL;
        unsigned char *tmp_dst = NULL;
        uint32_t row, col;

        if (lnv_mul_overflow_size((size_t)r->width, read_bpp, &read_row_bytes) ||
            lnv_mul_overflow_size(read_row_bytes, (size_t)r->height, &read_total) ||
            lnv_mul_overflow_size((size_t)pitch, (size_t)r->height, &dst_total)) {
            d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        tmp_rgba = (unsigned char *)lnv_alloc(d->alloc, read_total, 16u);
        tmp_dst = (unsigned char *)gles3_zalloc_(d->alloc, dst_total, 16u);
        if (tmp_rgba == NULL || tmp_dst == NULL) {
            if (tmp_rgba != NULL) lnv_free(d->alloc, tmp_rgba, read_total, 16u);
            if (tmp_dst != NULL) lnv_free(d->alloc, tmp_dst, dst_total, 16u);
            d->gl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, 0u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        d->gl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, 0u);
        d->gl.PixelStorei(LNV_GL_PACK_ALIGNMENT, 1);
        d->gl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, 0);
        d->gl.ReadPixels((LnvGLint)r->x, (LnvGLint)r->y, (LnvGLsizei)r->width, (LnvGLsizei)r->height,
                         read_fmt, read_type, tmp_rgba);
        for (row = 0u; row < r->height; ++row) {
            const unsigned char *srow = tmp_rgba + (size_t)row * read_row_bytes;
            unsigned char *drow = tmp_dst + (size_t)row * (size_t)pitch;
            if (t->fmt.pixel_fmt == LNV_GL_BGRA && t->fmt.bpp == 4u) {
                for (col = 0u; col < r->width; ++col) {
                    const unsigned char *sp = srow + (size_t)col * 4u;
                    unsigned char *dp = drow + (size_t)col * 4u;
                    dp[0] = sp[2];
                    dp[1] = sp[1];
                    dp[2] = sp[0];
                    dp[3] = sp[3];
                }
            } else {
                for (col = 0u; col < r->width; ++col) {
                    memcpy(drow + (size_t)col * (size_t)t->fmt.bpp, srow + (size_t)col * read_bpp, (size_t)t->fmt.bpp);
                }
            }
        }
        d->gl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, b->id);
        d->gl.BufferSubData(LNV_GL_COPY_WRITE_BUFFER, (LnvGLintptr)cmd->u.copy_texture.buffer_offset,
                            (LnvGLsizeiptr)dst_total, tmp_dst);
        d->gl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, 0u);
        lnv_free(d->alloc, tmp_rgba, read_total, 16u);
        lnv_free(d->alloc, tmp_dst, dst_total, 16u);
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

    d->gl.Disable(LNV_GL_SCISSOR_TEST);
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

static LnvResult gles3_execute_(void *self, uint64_t frame, const LnvGpuCmd *cmds, size_t count)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    size_t i;
    (void)frame;

    gles3_ensure_current_(d);
    for (i = 0u; i < count; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        LnvResult r = LNV_OK;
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
            LnvGLint vy = d->pass_is_default_fb ? ((LnvGLint)d->pass_height - ((LnvGLint)c->u.viewport.y + vh))
                                                : (LnvGLint)c->u.viewport.y;
            d->gl.Viewport(vx, vy, vw, vh);
            gles3_set_depth_range_(d, c->u.viewport.min_depth, c->u.viewport.max_depth);
            break;
        }
        case LNV_GPU_CMD_SET_SCISSOR: {
            LnvGLint sx = (LnvGLint)c->u.scissor.x;
            LnvGLsizei sw = (LnvGLsizei)c->u.scissor.width;
            LnvGLsizei sh = (LnvGLsizei)c->u.scissor.height;
            LnvGLint sy = d->pass_is_default_fb ? ((LnvGLint)d->pass_height - ((LnvGLint)c->u.scissor.y + sh))
                                                : (LnvGLint)c->u.scissor.y;
            d->gl.Enable(LNV_GL_SCISSOR_TEST);
            d->gl.Scissor(sx, sy, sw, sh);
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
                gles3_bind_draw_resources_(d, c->u.draw.first_instance, 0);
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
                bool has_bv = (d->gl.DrawElementsInstancedBaseVertex != NULL);
                int32_t bv_emul = (!has_bv && c->u.draw_indexed.base_vertex != 0) ? c->u.draw_indexed.base_vertex : 0;
                gles3_bind_draw_resources_(d, c->u.draw_indexed.first_instance, bv_emul);
                d->gl.BindBuffer(LNV_GL_ELEMENT_ARRAY_BUFFER, d->ib_buf->id);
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

/* ==== Swapchains ============================================================================== */

static LnvResult gles3_swapchain_create_(void *self, const LnvGpuSwapchainDesc *desc, LnvGpuNative *out,
                                         LnvGpuFormat *out_format)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc;
    LnvGpuFormat fmt = desc->format != LNV_GPU_FORMAT_UNDEFINED ? desc->format : LNV_GPU_FORMAT_RGBA8_UNORM;
    LnvResult r;

    if (fmt != LNV_GPU_FORMAT_RGBA8_UNORM && fmt != LNV_GPU_FORMAT_RGBA8_UNORM_SRGB) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3 swapchain_create: format %u unsupported (use RGBA8_UNORM or RGBA8_UNORM_SRGB)",
                                (unsigned)fmt);
    }
    if (d->plat_ctx == NULL || d->plat_ctx->swapchain_create == NULL) {
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED, "GLES3 swapchain_create: platform has no window surface");
    }
    sc = (Gles3Swapchain_ *)gles3_zalloc_(d->alloc, sizeof(*sc), LNV_ALIGNOF(Gles3Swapchain_));
    if (sc == NULL) return LNV_ERR_OUT_OF_MEMORY;

    r = d->plat_ctx->swapchain_create(d->plat_ctx, d->ctx, &desc->surface, desc->width, desc->height, &sc->plat_sc);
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

    *out = (LnvGpuNative)(uintptr_t)sc;
    *out_format = fmt;
    return LNV_OK;
}

static void gles3_swapchain_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    if (sc == NULL) return;
    if (d->plat_ctx != NULL && d->plat_ctx->swapchain_destroy != NULL) {
        d->plat_ctx->swapchain_destroy(d->plat_ctx, sc->plat_sc);
        g_gles3_current_ctx_ = NULL;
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
        sc->width = width;
        sc->height = height;
        sc->back_tex.desc.width = width;
        sc->back_tex.desc.height = height;
    }
    return r;
}

static LnvResult gles3_swapchain_acquire_(void *self, LnvGpuNative native, LnvGpuNative *out_texture,
                                          uint32_t *out_width, uint32_t *out_height)
{
    Gles3Swapchain_ *sc = (Gles3Swapchain_ *)(uintptr_t)native;
    (void)self;
    if (sc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (sc->width == 0u || sc->height == 0u) return LNV_ERR_BUSY;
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
        (void)d->plat_ctx->swapchain_make_current(d->plat_ctx, sc->plat_sc);
        g_gles3_current_ctx_ = NULL;
    }
    r = d->plat_ctx->swapchain_present(d->plat_ctx, d->ctx, sc->plat_sc);
    gles3_ensure_current_(d);
    return r;
}

/* ==== Per-frame completion tracking (glFenceSync) ============================================= */

static LnvResult gles3_end_frame_(void *self, uint64_t frame)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3SyncSlot_ *slot = &d->syncs[frame % LNV_GLES3_SYNC_RING];
    gles3_ensure_current_(d);
    if (slot->sync != NULL) {
        d->gl.DeleteSync(slot->sync);
        slot->sync = NULL;
    }
    slot->frame = frame;
    slot->sync = d->gl.FenceSync(LNV_GL_SYNC_GPU_COMMANDS_COMPLETE, 0u);
    d->gl.Flush();
    return LNV_OK;
}

static uint64_t gles3_completed_frame_(void *self)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    uint32_t i;
    gles3_ensure_current_(d);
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
    if (frame <= d->completed_frame) return LNV_OK;
    gles3_ensure_current_(d);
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
            return LNV_OK;
        }
    }
    d->gl.Finish();
    if (frame > d->completed_frame) d->completed_frame = frame;
    return LNV_OK;
}

/* ==== Device lifecycle & recovery ============================================================= */

static void gles3_release_context_objects_(Gles3Device_ *d)
{
    uint32_t i;
    if (d->plat_ctx != NULL && d->gl.DeleteFramebuffers != NULL) {
        gles3_ensure_current_(d);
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
    }
    if (d->plat_ctx != NULL) {
        if (g_gles3_current_ctx_ == d->plat_ctx) g_gles3_current_ctx_ = NULL;
        d->plat_ctx->destroy(d->plat_ctx);
        d->plat_ctx = NULL;
    }
    d->cur_pipe = NULL;
    d->enabled_attrib_mask = 0u;
    d->in_pass = false;
    d->pass_is_default_fb = false;
    d->pass_swapchain = NULL;
}

static LnvResult gles3_init_context_(Gles3Device_ *d)
{
    LnvResult r;
#if defined(LNV_PLATFORM_ANDROID)
    r = lnv_gles3_ctx_create_egl_(d->ctx, d->create_flags, &d->plat_ctx);
#elif defined(LNV_PLATFORM_LINUX)
    r = lnv_gles3_ctx_create_egl_(d->ctx, d->create_flags, &d->plat_ctx);
    if (r != LNV_OK) {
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
    g_gles3_current_ctx_ = d->plat_ctx;

    r = lnv_gles3_load_and_probe_(d->ctx, d->plat_ctx->get_proc, d->plat_ctx->get_proc_user, &d->gl, &d->probe);
    if (r != LNV_OK) {
        gles3_release_context_objects_(d);
        return r;
    }
    g_gles3_current_ctx_ = d->plat_ctx;

    if ((d->create_flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) != 0u && d->probe.software) {
        gles3_release_context_objects_(d);
        return lnv_context_fail(d->ctx, LNV_ERR_UNSUPPORTED,
                                "GLES3: REQUIRE_HARDWARE requested but only software renderer '%s' is available",
                                d->probe.renderer);
    }

    if (!d->probe.is_es) {
        d->gl.Enable(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
    }
    d->gl.GenFramebuffers(1, &d->draw_fbo);
    d->gl.GenFramebuffers(1, &d->read_fbo);
    d->gl.GenVertexArrays(1, &d->default_vao);
    if (d->draw_fbo == 0u || d->read_fbo == 0u || d->default_vao == 0u) {
        gles3_release_context_objects_(d);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    gles3_fill_caps_(d);
    gles3_fill_format_features_(d);
    return LNV_OK;
}

static void gles3_device_release_(void *self)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    if (d == NULL) return;
    gles3_release_context_objects_(d);
}

static LnvResult gles3_device_recreate_(void *self, const void *import, uint64_t completed)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    LnvResult r;
    (void)import;
    if (d == NULL) return LNV_ERR_INVALID_ARGUMENT;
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
    NULL,                         /* swapchain_wait */
    NULL, NULL, NULL, NULL, NULL, /* timing */
    gles3_format_features_,
    NULL, NULL                    /* compute: intentionally unsupported in 1.0 GLES3 */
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

    r = gles3_init_context_(d);
    if (r != LNV_OK) {
        gles3_destroy_(d);
        return r;
    }

    LNV_LOG_INFOF(ctx, "gpu", "GLES3 initialized: %s (%s %d.%d, renderer='%s', software=%d)",
                  d->probe.is_es ? "OpenGL ES" : "Desktop GL Core",
                  d->probe.vendor, d->probe.major, d->probe.minor, d->probe.renderer,
                  d->probe.software ? 1 : 0);

    *out_iface = &g_gles3_iface;
    *out_self = d;
    return LNV_OK;
}
