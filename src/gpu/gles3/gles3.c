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

typedef struct Gles3Texture_ {
    LnvGLuint id;
    LnvGLenum target;          /* GL_TEXTURE_2D / 2D_ARRAY / CUBE_MAP, or GL_RENDERBUFFER for MSAA */
    bool is_rbo;
    LnvGpuTextureDesc desc;
    Gles3Fmt_ fmt;
} Gles3Texture_;

typedef struct Gles3Sampler_ {
    LnvGLuint id;
} Gles3Sampler_;

typedef struct Gles3SyncSlot_ {
    uint64_t frame;
    LnvGLsync sync;
} Gles3SyncSlot_;

typedef struct Gles3Device_ {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvGlPlatformCtx_ *plat_ctx;
    LnvGlProcs_ gl;
    LnvGlProbe_ probe;
    LnvGpuCaps caps;
    LnvGpuFormatFeatures fmt_features[LNV_GPU_FORMAT_COUNT_];

    LnvGLuint draw_fbo;
    LnvGLuint read_fbo;
    LnvGLuint default_vao;

    uint64_t completed_frame;
    Gles3SyncSlot_ syncs[LNV_GLES3_SYNC_RING];
    bool in_pass;
    uint32_t pass_color_count;
    bool pass_has_depth;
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
            if (f == LNV_GPU_FORMAT_RGBA8_UNORM || f == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB) {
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

static LnvResult gles3_ensure_current_(Gles3Device_ *d)
{
    if (d == NULL || d->plat_ctx == NULL) return LNV_ERR_DEVICE_LOST;
    if (d->plat_ctx->is_current != NULL && d->plat_ctx->is_current(d->plat_ctx)) return LNV_OK;
    if (d->plat_ctx->make_current == NULL || !d->plat_ctx->make_current(d->plat_ctx)) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "GLES3: failed to make GL context current");
    }
    return LNV_OK;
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

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) {
            lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
            return cr;
        }
    }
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

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) {
            lnv_free(d->alloc, b->cpu_upload, (size_t)b->size, 16u);
            lnv_free(d->alloc, b, sizeof(*b), LNV_ALIGNOF(Gles3Buffer_));
            return cr;
        }
    }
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
    if (gles3_ensure_current_(d) != LNV_OK) return;
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, b->id);
    d->gl.BufferSubData(LNV_GL_COPY_READ_BUFFER, (LnvGLintptr)offset, (LnvGLsizeiptr)size, b->cpu_upload + offset);
    d->gl.BindBuffer(LNV_GL_COPY_READ_BUFFER, 0u);
}

static void gles3_buffer_destroy_(void *self, LnvGpuNative native)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3Buffer_ *b = (Gles3Buffer_ *)(uintptr_t)native;
    if (b == NULL) return;
    if (b->id != 0u && gles3_ensure_current_(d) == LNV_OK) d->gl.DeleteBuffers(1, &b->id);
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
    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) return cr;
    }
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

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) {
            lnv_free(d->alloc, t, sizeof(*t), LNV_ALIGNOF(Gles3Texture_));
            return cr;
        }
    }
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
    if (t->id != 0u && gles3_ensure_current_(d) == LNV_OK) {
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

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) {
            lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Sampler_));
            return cr;
        }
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
    if (s->id != 0u && gles3_ensure_current_(d) == LNV_OK) d->gl.DeleteSamplers(1, &s->id);
    lnv_free(d->alloc, s, sizeof(*s), LNV_ALIGNOF(Gles3Sampler_));
}

/* ==== Shaders & Pipelines (Part 3b) =========================================================== */

static LnvResult gles3_shader_create_(void *self, const LnvGpuShaderDesc *desc, LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    (void)desc;
    (void)out;
    return lnv_context_fail(d->ctx, LNV_ERR_NOT_IMPLEMENTED,
                            "GLES3 shader_create: scheduled for T7-GPU-01 Part 2 (3b)");
}

static void gles3_shader_destroy_(void *self, LnvGpuNative native)
{
    (void)self;
    (void)native;
}

static LnvResult gles3_pipeline_create_(void *self, const LnvGpuPipelineDesc *desc, LnvGpuNative vs, LnvGpuNative fs,
                                        LnvGpuNative *out)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    (void)desc;
    (void)vs;
    (void)fs;
    (void)out;
    return lnv_context_fail(d->ctx, LNV_ERR_NOT_IMPLEMENTED,
                            "GLES3 pipeline_create: scheduled for T7-GPU-01 Part 2 (3b)");
}

static void gles3_pipeline_destroy_(void *self, LnvGpuNative native)
{
    (void)self;
    (void)native;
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

static LnvResult gles3_begin_pass_(Gles3Device_ *d, const LnvGpuCmd *cmd)
{
    uint32_t i;
    LnvGLenum draw_bufs[LNV_GPU_MAX_COLOR_TARGETS];
    LnvGLenum status;
    bool any_srgb = false;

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

    if (!d->probe.is_es) {
        if (any_srgb) d->gl.Enable(LNV_GL_FRAMEBUFFER_SRGB);
        else d->gl.Disable(LNV_GL_FRAMEBUFFER_SRGB);
    }

    d->gl.Disable(LNV_GL_SCISSOR_TEST);
    d->gl.Viewport(0, 0, (LnvGLsizei)cmd->u.begin_pass.width, (LnvGLsizei)cmd->u.begin_pass.height);
    d->gl.ColorMask(LNV_GL_TRUE, LNV_GL_TRUE, LNV_GL_TRUE, LNV_GL_TRUE);
    d->gl.DepthMask(LNV_GL_TRUE);
    d->gl.StencilMask(0xFFu);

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
            LnvGLint sv = (LnvGLint)dp->clear_stencil;
            /* ClearBufferiv is ES 3.0 / GL 3.3 core, or use glClear(STENCIL_BUFFER_BIT). */
            d->gl.ClearStencil(sv);
            d->gl.Clear(LNV_GL_STENCIL_BUFFER_BIT);
        }
    }

    d->in_pass = true;
    d->pass_color_count = cmd->u.begin_pass.count;
    return LNV_OK;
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

    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) return cr;
    }
    for (i = 0u; i < count; ++i) {
        const LnvGpuCmd *c = &cmds[i];
        LnvResult r = LNV_OK;
        switch (c->type) {
        case LNV_GPU_CMD_BEGIN_PASS:
            r = gles3_begin_pass_(d, c);
            break;
        case LNV_GPU_CMD_END_PASS:
            d->gl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, 0u);
            d->in_pass = false;
            break;
        case LNV_GPU_CMD_SET_VIEWPORT:
            d->gl.Viewport((LnvGLint)c->u.viewport.x, (LnvGLint)c->u.viewport.y,
                           (LnvGLsizei)c->u.viewport.width, (LnvGLsizei)c->u.viewport.height);
            break;
        case LNV_GPU_CMD_SET_SCISSOR:
            d->gl.Enable(LNV_GL_SCISSOR_TEST);
            d->gl.Scissor((LnvGLint)c->u.scissor.x, (LnvGLint)c->u.scissor.y,
                          (LnvGLsizei)c->u.scissor.width, (LnvGLsizei)c->u.scissor.height);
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
            r = lnv_context_fail(d->ctx, LNV_ERR_NOT_IMPLEMENTED,
                                 "GLES3 execute: command %u scheduled for T7-GPU-01 Part 2 (3b)", (unsigned)c->type);
            break;
        }
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

/* ==== Per-frame completion tracking (glFenceSync) ============================================= */

static LnvResult gles3_end_frame_(void *self, uint64_t frame)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    Gles3SyncSlot_ *slot = &d->syncs[frame % LNV_GLES3_SYNC_RING];
    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) return cr;
    }
    if (slot->sync != NULL) {
        d->gl.DeleteSync(slot->sync);
        slot->sync = NULL;
    }
    slot->frame = frame;
    slot->sync = d->gl.FenceSync(LNV_GL_SYNC_GPU_COMMANDS_COMPLETE, 0u);
    if (slot->sync == NULL) {
        return lnv_context_fail(d->ctx, LNV_ERR_DEVICE_LOST, "GLES3 end_frame: glFenceSync returned NULL");
    }
    d->gl.Flush();
    return LNV_OK;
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
    if (frame <= d->completed_frame) return LNV_OK;
    {
        LnvResult cr = gles3_ensure_current_(d);
        if (cr != LNV_OK) return cr;
    }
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

/* ==== Device lifecycle ======================================================================== */

static void gles3_destroy_(void *self)
{
    Gles3Device_ *d = (Gles3Device_ *)self;
    const LnvAllocator *alloc;
    uint32_t i;
    if (d == NULL) return;
    alloc = d->alloc;
    if (d->plat_ctx != NULL && d->gl.DeleteFramebuffers != NULL && gles3_ensure_current_(d) == LNV_OK) {
        for (i = 0u; i < LNV_GLES3_SYNC_RING; ++i) {
            if (d->syncs[i].sync != NULL) d->gl.DeleteSync(d->syncs[i].sync);
        }
        if (d->draw_fbo != 0u) d->gl.DeleteFramebuffers(1, &d->draw_fbo);
        if (d->read_fbo != 0u) d->gl.DeleteFramebuffers(1, &d->read_fbo);
        if (d->default_vao != 0u) d->gl.DeleteVertexArrays(1, &d->default_vao);
    }
    if (d->plat_ctx != NULL) {
        d->plat_ctx->destroy(d->plat_ctx);
    }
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
    NULL, NULL, NULL, NULL, NULL, /* swapchain: Part 3b */
    NULL, NULL,                   /* recovery: Part 3b */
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

#if defined(LNV_PLATFORM_ANDROID)
    r = lnv_gles3_ctx_create_egl_(ctx, desc->flags, &d->plat_ctx);
#elif defined(LNV_PLATFORM_LINUX)
    r = lnv_gles3_ctx_create_egl_(ctx, desc->flags, &d->plat_ctx);
    if (r != LNV_OK) {
        r = lnv_gles3_ctx_create_glx_(ctx, desc->flags, &d->plat_ctx);
    }
#elif defined(LNV_PLATFORM_WINDOWS)
    r = lnv_gles3_ctx_create_wgl_(ctx, desc->flags, &d->plat_ctx);
#else
    r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "GLES3 backend is not supported on this platform");
#endif
    if (r != LNV_OK) {
        gles3_destroy_(d);
        return r;
    }

    r = lnv_gles3_load_and_probe_(ctx, d->plat_ctx->get_proc, d->plat_ctx->get_proc_user, &d->gl, &d->probe);
    if (r != LNV_OK) {
        gles3_destroy_(d);
        return r;
    }

    if ((desc->flags & LNV_GPU_DEVICE_REQUIRE_HARDWARE) != 0u && d->probe.software) {
        r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                             "GLES3: REQUIRE_HARDWARE requested but only software renderer '%s' is available",
                             d->probe.renderer);
        gles3_destroy_(d);
        return r;
    }
    if ((desc->flags & LNV_GPU_DEVICE_SOFTWARE) != 0u && !d->probe.software) {
        r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                             "GLES3: LNV_GPU_DEVICE_SOFTWARE requested but '%s' is a hardware renderer",
                             d->probe.renderer);
        gles3_destroy_(d);
        return r;
    }

    if (!d->probe.is_es) {
        d->gl.Enable(LNV_GL_TEXTURE_CUBE_MAP_SEAMLESS);
    }
    /* ADR-0020 §4.3 / §5: actually configure [0, 1] clip depth whenever DEPTH_CLIP_ZERO_TO_ONE is advertised. */
    if (d->probe.has_clip_control && d->gl.ClipControl != NULL) {
        d->gl.ClipControl(LNV_GL_LOWER_LEFT, LNV_GL_ZERO_TO_ONE);
    }
    d->gl.GenFramebuffers(1, &d->draw_fbo);
    d->gl.GenFramebuffers(1, &d->read_fbo);
    d->gl.GenVertexArrays(1, &d->default_vao);
    if (d->draw_fbo == 0u || d->read_fbo == 0u || d->default_vao == 0u) {
        gles3_destroy_(d);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    gles3_fill_caps_(d);
    gles3_fill_format_features_(d);

    LNV_LOG_INFOF(ctx, "gpu", "GLES3 initialized: %s (%s %d.%d, renderer='%s', software=%d)",
                  d->probe.is_es ? "OpenGL ES" : "Desktop GL Core",
                  d->probe.vendor, d->probe.major, d->probe.minor, d->probe.renderer,
                  d->probe.software ? 1 : 0);

    *out_iface = &g_gles3_iface;
    *out_self = d;
    return LNV_OK;
}
