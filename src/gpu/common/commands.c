/*
 * Lunivect GPU - command recording and validation.
 * SPDX-License-Identifier: MIT
 *
 * Every recording call validates against the current state and resolves handles to natives,
 * so the backend receives a stream it can execute without further checks (see the rules in
 * lunivect/backend/gpu.h). The first failure puts the command buffer in an error state;
 * later calls are ignored and lnv_gpu_submit reports the error.
 */
#include "gpu_internal.h"

#include <stdio.h>
#include <string.h>

void lnv_gpu_cmd_reset_(LnvGpuCommandBuffer *cmd)
{
    lnv_vec_clear(&cmd->cmds);
    lnv_vec_clear(&cmd->readback_writes);
    cmd->error = LNV_OK;
    cmd->draws = 0;
    cmd->in_pass = false;
    cmd->in_compute = false;
    cmd->compute_pipeline = 0;
    cmd->pass_count = 0;
    cmd->pass_width = cmd->pass_height = 0;
    cmd->pass_sample_count = 1u;
    memset(cmd->pass_formats, 0, sizeof(cmd->pass_formats));
    memset(cmd->pass_textures, 0, sizeof(cmd->pass_textures));
    memset(cmd->pass_resolve_textures, 0, sizeof(cmd->pass_resolve_textures));
    cmd->pass_has_depth = false;
    cmd->pass_depth_read_only = false;
    cmd->pass_depth_format = LNV_GPU_FORMAT_UNDEFINED;
    cmd->pass_depth_texture = 0;
    cmd->pipeline = 0;
    memset(cmd->vb_id, 0, sizeof(cmd->vb_id));
    memset(cmd->vb_offset, 0, sizeof(cmd->vb_offset));
    cmd->ib_id = 0;
    cmd->ib_offset = 0;
    cmd->ib_format = LNV_GPU_INDEX_U16;
    memset(cmd->groups, 0, sizeof(cmd->groups));
    cmd->timing_depth = 0;
    cmd->timing_scope_count = 0;
    cmd->timing_dropped = 0;
}

LnvResult lnv_gpu_acquire_command_buffer(LnvGpuDevice *device, LnvGpuCommandBuffer **out_cmd)
{
    uint32_t i;
    LnvResult r;
    LNV_VERIFY_ARG(out_cmd != NULL);
    *out_cmd = NULL;
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, "lnv_gpu_acquire_command_buffer");
    if (r != LNV_OK) return r;
    if (!device->in_frame) return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "lnv_gpu_acquire_command_buffer: no open frame");
    for (i = 0; i < LNV_GPU_MAX_COMMAND_BUFFERS; ++i) {
        LnvGpuCommandBuffer *cmd = &device->cmd_pool[i];
        if (!cmd->in_use) {
            lnv_gpu_cmd_reset_(cmd);
            cmd->in_use = true;
            *out_cmd = cmd;
            return LNV_OK;
        }
    }
    return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "lnv_gpu_acquire_command_buffer: %u command buffers are already in use",
                         (unsigned)LNV_GPU_MAX_COMMAND_BUFFERS);
}

LnvResult lnv_gpu_cmd_error(const LnvGpuCommandBuffer *cmd)
{
    LNV_VERIFY_ARG(cmd != NULL);
    return cmd->error;
}

/* ==== Helpers ================================================================================================ */

static bool lnv_gpu_cmd_usable_(const LnvGpuCommandBuffer *cmd)
{
    return cmd != NULL && cmd->in_use && cmd->error == LNV_OK;
}

static void lnv_gpu_cmd_fail_(LnvGpuCommandBuffer *cmd, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
static void lnv_gpu_cmd_fail_(LnvGpuCommandBuffer *cmd, LnvResult r, const char *fmt, ...)
{
    va_list args;
    if (cmd->error != LNV_OK) return;
    cmd->error = r;
    va_start(args, fmt);
    (void)lnv_gpu_failv_(cmd->device, r, fmt, args);
    va_end(args);
}

static LnvGpuCmd *lnv_gpu_cmd_push_(LnvGpuCommandBuffer *cmd, LnvGpuCmdType type)
{
    void *p = NULL;
    if (lnv_vec_emplace(&cmd->cmds, &p) != LNV_OK) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_OUT_OF_MEMORY, "command recording: out of memory");
        return NULL;
    }
    memset(p, 0, sizeof(LnvGpuCmd));
    ((LnvGpuCmd *)p)->type = type;
    return (LnvGpuCmd *)p;
}

static bool lnv_gpu_cmd_in_pass_(LnvGpuCommandBuffer *cmd, const char *fn)
{
    if (cmd->in_pass) return true;
    lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: only valid inside a render pass", fn);
    return false;
}

static bool lnv_gpu_cmd_in_compute_(LnvGpuCommandBuffer *cmd, const char *fn)
{
    if (cmd->in_compute) return true;
    lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: only valid inside a compute pass", fn);
    return false;
}

static bool lnv_gpu_cmd_in_any_pass_(LnvGpuCommandBuffer *cmd, const char *fn)
{
    if (cmd->in_pass || cmd->in_compute) return true;
    lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: only valid inside a render or compute pass", fn);
    return false;
}

static bool lnv_gpu_cmd_outside_pass_(LnvGpuCommandBuffer *cmd, const char *fn)
{
    if (!cmd->in_pass && !cmd->in_compute) return true;
    lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION,
                      cmd->in_compute ? "%s: not allowed inside a compute pass" : "%s: not allowed inside a render pass",
                      fn);
    return false;
}

static bool lnv_gpu_finite4_(float a, float b, float c, float d)
{
    float v[4];
    int i;
    v[0] = a; v[1] = b; v[2] = c; v[3] = d;
    for (i = 0; i < 4; ++i) {
        if (!(v[i] == v[i]) || v[i] > 3.0e38f || v[i] < -3.0e38f) return false;
    }
    return true;
}

static const char *lnv_gpu_fmt_name_(LnvGpuFormat f)
{
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(f);
    return info != NULL ? info->name : "UNKNOWN";
}

static const char *lnv_gpu_binding_kind_name_(uint32_t kind)
{
    switch (kind) {
    case LNV_GPU_BINDING_UNIFORM_BUFFER: return "uniform buffer";
    case LNV_GPU_BINDING_TEXTURE: return "texture";
    case LNV_GPU_BINDING_SAMPLER: return "sampler";
    case LNV_GPU_BINDING_TEXTURE_ARRAY: return "texture array";
    case LNV_GPU_BINDING_TEXTURE_CUBE: return "cube texture";
    case LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY: return "cube texture array";
    case LNV_GPU_BINDING_STORAGE_BUFFER_RO: return "read-only storage buffer";
    case LNV_GPU_BINDING_STORAGE_BUFFER_RW: return "read-write storage buffer";
    case LNV_GPU_BINDING_STORAGE_TEXTURE: return "storage texture";
    case LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY: return "storage texture array";
    default: return "nothing";
    }
}

static void lnv_gpu_mip_dims_(const LnvGpuTextureDesc *desc, uint32_t mip, uint32_t *out_w, uint32_t *out_h)
{
    uint32_t mw = desc->width >> mip;
    uint32_t mh = desc->height >> mip;
    *out_w = mw != 0 ? mw : 1u;
    *out_h = mh != 0 ? mh : 1u;
}

/* ==== Render passes ============================================================================================ */

LNV_STATIC_ASSERT(LNV_GPU_RENDER_PASS_DESC_SIZE_1_0 <= sizeof(LnvGpuRenderPassDesc),
                  "LNV_GPU_RENDER_PASS_DESC_SIZE_1_0 must never exceed sizeof(LnvGpuRenderPassDesc)");
LNV_STATIC_ASSERT(sizeof(LnvGpuCmd) <= 64u, "LnvGpuCmd must stay within the 64-byte command budget");

void lnv_gpu_cmd_begin_render_pass(LnvGpuCommandBuffer *cmd, const LnvGpuRenderPassDesc *desc)
{
    static const char fn[] = "lnv_gpu_cmd_begin_render_pass";
    LnvGpuDevice *dev;
    LnvGpuPassAttachment *atts = NULL;
    LnvGpuPassDepthAttachment *depth_att = NULL;
    bool have_size = false;
    LnvGpuCmd *c;
    uint32_t i, j, w = 0, h = 0, samples = 1u;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_outside_pass_(cmd, fn)) return;
    dev = cmd->device;
    if (desc == NULL || desc->size < LNV_GPU_RENDER_PASS_DESC_SIZE_1_0) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: desc must be non-NULL with size >= LNV_GPU_RENDER_PASS_DESC_SIZE_1_0 (%u)", fn,
                          (unsigned)LNV_GPU_RENDER_PASS_DESC_SIZE_1_0);
        return;
    }
    if (desc->color_count > LNV_GPU_MAX_COLOR_TARGETS || (desc->color_count != 0 && desc->color == NULL) ||
        (desc->color_count == 0 && desc->depth_stencil == NULL)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: need 1..%u color attachments (or 0 with depth_stencil)", fn,
                          (unsigned)LNV_GPU_MAX_COLOR_TARGETS);
        return;
    }
    if (desc->color_count != 0) {
        atts = (LnvGpuPassAttachment *)lnv_arena_alloc_zero(&dev->frame_arena, desc->color_count * sizeof(LnvGpuPassAttachment),
                                                            LNV_ALIGNOF(LnvGpuPassAttachment));
        if (atts == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
            return;
        }
    }
    memset(cmd->pass_textures, 0, sizeof(cmd->pass_textures));
    memset(cmd->pass_resolve_textures, 0, sizeof(cmd->pass_resolve_textures));
    for (i = 0; i < desc->color_count; ++i) {
        const LnvGpuColorAttachment *a = &desc->color[i];
        const LnvGpuTextureRec_ *rec = lnv_gpu_texture_rec_(dev, a->texture);
        uint32_t layers, mw = 0, mh = 0, sc;
        if (rec == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: attachment %u is not a valid texture", fn, (unsigned)i);
            return;
        }
        if (rec->native == 0) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: attachment %u is a swapchain image that is not acquired", fn,
                              (unsigned)i);
            return;
        }
        if (!(rec->desc.usage & LNV_GPU_TEXTURE_RENDER_TARGET)) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: texture '%s' lacks RENDER_TARGET usage", fn, rec->name);
            return;
        }
        layers = rec->desc.array_layers != 0 ? rec->desc.array_layers : 1u;
        if (a->mip_level >= rec->desc.mip_levels || a->array_layer >= layers) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                              "%s: attachment %u mip %u / layer %u is out of bounds (%u mips, %u layers)", fn, (unsigned)i,
                              (unsigned)a->mip_level, (unsigned)a->array_layer, (unsigned)rec->desc.mip_levels,
                              (unsigned)layers);
            return;
        }
        if (a->load > LNV_GPU_LOAD_DONT_CARE || a->store > LNV_GPU_STORE_DONT_CARE) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: attachment %u has an unknown load or store op", fn, (unsigned)i);
            return;
        }
        if (a->load == LNV_GPU_LOAD_CLEAR && !lnv_gpu_finite4_(a->clear[0], a->clear[1], a->clear[2], a->clear[3])) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: attachment %u has a non-finite clear color", fn, (unsigned)i);
            return;
        }
        if (a->load == LNV_GPU_LOAD_CLEAR && rec->desc.format == LNV_GPU_FORMAT_R32_UINT) {
            uint32_t k;
            for (k = 0u; k < 4u; ++k) {
                if (a->clear[k] < 0.0f || a->clear[k] >= 4294967296.0f) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: attachment %u R32_UINT clear[%u] is out of [0, 2^32) range", fn,
                                      (unsigned)i, (unsigned)k);
                    return;
                }
            }
        }
        lnv_gpu_mip_dims_(&rec->desc, a->mip_level, &mw, &mh);
        sc = rec->desc.sample_count != 0 ? rec->desc.sample_count : 1u;
        if (!have_size) {
            w = mw;
            h = mh;
            samples = sc;
            have_size = true;
        } else if (mw != w || mh != h) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: attachment %u is %ux%u but attachment 0 is %ux%u", fn,
                              (unsigned)i, (unsigned)mw, (unsigned)mh, (unsigned)w, (unsigned)h);
            return;
        } else if (sc != samples) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                              "%s: attachment %u sample_count %u differs from attachment 0 (%u)", fn, (unsigned)i, (unsigned)sc,
                              (unsigned)samples);
            return;
        }
        for (j = 0; j < i; ++j) {
            if (cmd->pass_textures[j] == a->texture.id || cmd->pass_resolve_textures[j] == a->texture.id) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: texture '%s' is attached twice", fn, rec->name);
                return;
            }
        }
        atts[i].texture = rec->native;
        atts[i].format = rec->desc.format;
        atts[i].load = a->load;
        atts[i].store = a->store;
        memcpy(atts[i].clear, a->clear, sizeof(atts[i].clear));
        atts[i].mip_level = a->mip_level;
        atts[i].array_layer = a->array_layer;
        if (a->resolve_texture.id != 0) {
            const LnvGpuTextureRec_ *rrec = lnv_gpu_texture_rec_(dev, a->resolve_texture);
            LnvGpuFormatFeatures rff;
            uint32_t rlayers, rw = 0, rh = 0;
            if (rrec == NULL) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: attachment %u resolve_texture is invalid", fn, (unsigned)i);
                return;
            }
            if (rrec->native == 0) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: attachment %u resolve_texture is not acquired", fn, (unsigned)i);
                return;
            }
            if (!(dev->caps.features & LNV_GPU_FEATURE_MSAA_RESOLVE)) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_UNSUPPORTED, "%s: MSAA resolve is not supported on this device", fn);
                return;
            }
            rff = lnv_gpu_device_format_features(dev, rec->desc.format);
            if (!(rff & LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE)) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_UNSUPPORTED, "%s: format %s does not support MSAA resolve", fn,
                                  lnv_gpu_fmt_name_(rec->desc.format));
                return;
            }
            if (sc <= 1u || (rrec->desc.sample_count != 0 && rrec->desc.sample_count != 1u)) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: MSAA resolve requires source sample_count > 1 and resolve sample_count == 1", fn);
                return;
            }
            if (!(rrec->desc.usage & LNV_GPU_TEXTURE_RENDER_TARGET)) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: resolve_texture '%s' lacks RENDER_TARGET usage", fn,
                                  rrec->name);
                return;
            }
            if (rrec->desc.format != rec->desc.format) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: resolve_texture format %s differs from attachment format %s", fn,
                                  lnv_gpu_fmt_name_(rrec->desc.format), lnv_gpu_fmt_name_(rec->desc.format));
                return;
            }
            rlayers = rrec->desc.array_layers != 0 ? rrec->desc.array_layers : 1u;
            if (a->resolve_mip >= rrec->desc.mip_levels || a->resolve_layer >= rlayers) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: resolve mip/layer out of bounds", fn);
                return;
            }
            lnv_gpu_mip_dims_(&rrec->desc, a->resolve_mip, &rw, &rh);
            if (rw != mw || rh != mh) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: resolve_texture mip size %ux%u differs from attachment size %ux%u", fn, (unsigned)rw,
                                  (unsigned)rh, (unsigned)mw, (unsigned)mh);
                return;
            }
            if (a->resolve_texture.id == a->texture.id) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: resolve_texture cannot equal attachment texture", fn);
                return;
            }
            for (j = 0; j < i; ++j) {
                if (cmd->pass_textures[j] == a->resolve_texture.id || cmd->pass_resolve_textures[j] == a->resolve_texture.id) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: resolve_texture '%s' is attached twice", fn,
                                      rrec->name);
                    return;
                }
            }
            atts[i].resolve_texture = rrec->native;
            atts[i].resolve_mip = a->resolve_mip;
            atts[i].resolve_layer = a->resolve_layer;
            cmd->pass_resolve_textures[i] = a->resolve_texture.id;
        }
        cmd->pass_formats[i] = rec->desc.format;
        cmd->pass_textures[i] = a->texture.id;
    }

    if (desc->depth_stencil != NULL) {
        const LnvGpuDepthStencilAttachment *da = desc->depth_stencil;
        const LnvGpuTextureRec_ *drec = lnv_gpu_texture_rec_(dev, da->texture);
        uint32_t dlayers, dw = 0, dh = 0, dsc;
        if (drec == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: depth_stencil texture handle is invalid", fn);
            return;
        }
        if (!(drec->desc.usage & LNV_GPU_TEXTURE_DEPTH_STENCIL)) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: depth_stencil texture '%s' lacks DEPTH_STENCIL usage", fn,
                              drec->name);
            return;
        }
        dlayers = drec->desc.array_layers != 0 ? drec->desc.array_layers : 1u;
        if (da->mip_level >= drec->desc.mip_levels || da->array_layer >= dlayers) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: depth_stencil mip/layer out of bounds", fn);
            return;
        }
        if (da->depth_load > LNV_GPU_LOAD_DONT_CARE || da->depth_store > LNV_GPU_STORE_DONT_CARE ||
            da->stencil_load > LNV_GPU_LOAD_DONT_CARE || da->stencil_store > LNV_GPU_STORE_DONT_CARE) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: depth_stencil has an unknown load or store op", fn);
            return;
        }
        if (da->depth_read_only && da->depth_load == LNV_GPU_LOAD_CLEAR) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                              "%s: depth_read_only attachment cannot use LNV_GPU_LOAD_CLEAR", fn);
            return;
        }
        if (da->depth_load == LNV_GPU_LOAD_CLEAR &&
            (!lnv_gpu_finite4_(da->clear_depth, 0.0f, 0.0f, 0.0f) || da->clear_depth < 0.0f || da->clear_depth > 1.0f)) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: clear_depth %g must be finite in [0, 1]", fn,
                              (double)da->clear_depth);
            return;
        }
        lnv_gpu_mip_dims_(&drec->desc, da->mip_level, &dw, &dh);
        dsc = drec->desc.sample_count != 0 ? drec->desc.sample_count : 1u;
        if (!have_size) {
            w = dw;
            h = dh;
            samples = dsc;
            have_size = true;
        } else if (dw != w || dh != h) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                              "%s: depth_stencil is %ux%u but color attachment is %ux%u", fn, (unsigned)dw, (unsigned)dh,
                              (unsigned)w, (unsigned)h);
            return;
        } else if (dsc != samples) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                              "%s: depth_stencil sample_count %u differs from color attachment (%u)", fn, (unsigned)dsc,
                              (unsigned)samples);
            return;
        }
        depth_att = (LnvGpuPassDepthAttachment *)lnv_arena_alloc_zero(
            &dev->frame_arena, sizeof(LnvGpuPassDepthAttachment), LNV_ALIGNOF(LnvGpuPassDepthAttachment));
        if (depth_att == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
            return;
        }
        depth_att->texture = drec->native;
        depth_att->format = drec->desc.format;
        depth_att->mip_level = da->mip_level;
        depth_att->array_layer = da->array_layer;
        depth_att->depth_load = da->depth_load;
        depth_att->depth_store = da->depth_store;
        depth_att->clear_depth = da->clear_depth;
        depth_att->stencil_load = da->stencil_load;
        depth_att->stencil_store = da->stencil_store;
        depth_att->clear_stencil = da->clear_stencil & 0xFFu;
        depth_att->depth_read_only = da->depth_read_only;
    }

    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_BEGIN_PASS);
    if (c == NULL) return;
    c->u.begin_pass.attachments = atts;
    c->u.begin_pass.depth = depth_att;
    c->u.begin_pass.count = desc->color_count;
    c->u.begin_pass.width = w;
    c->u.begin_pass.height = h;
    c->u.begin_pass.sample_count = samples;
    cmd->in_pass = true;
    cmd->pass_count = desc->color_count;
    cmd->pass_width = w;
    cmd->pass_height = h;
    cmd->pass_sample_count = samples;
    cmd->pass_has_depth = depth_att != NULL;
    cmd->pass_depth_read_only = depth_att != NULL ? depth_att->depth_read_only : false;
    cmd->pass_depth_format = depth_att != NULL ? depth_att->format : LNV_GPU_FORMAT_UNDEFINED;
    cmd->pass_depth_texture = depth_att != NULL ? desc->depth_stencil->texture.id : 0;
    cmd->pipeline = 0;
    memset(cmd->vb_id, 0, sizeof(cmd->vb_id));
    cmd->ib_id = 0;
    memset(cmd->groups, 0, sizeof(cmd->groups));
}

void lnv_gpu_cmd_end_render_pass(LnvGpuCommandBuffer *cmd)
{
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_pass_(cmd, "lnv_gpu_cmd_end_render_pass")) return;
    if (lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_END_PASS) == NULL) return;
    cmd->in_pass = false;
    cmd->pass_has_depth = false;
    cmd->pass_depth_read_only = false;
    cmd->pass_depth_format = LNV_GPU_FORMAT_UNDEFINED;
    cmd->pass_depth_texture = 0;
    memset(cmd->pass_textures, 0, sizeof(cmd->pass_textures));
    memset(cmd->pass_resolve_textures, 0, sizeof(cmd->pass_resolve_textures));
}

void lnv_gpu_cmd_set_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuPipeline pipeline)
{
    static const char fn[] = "lnv_gpu_cmd_set_pipeline";
    const LnvGpuPipelineRec_ *rec;
    LnvGpuCmd *c;
    uint32_t i;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_pass_(cmd, fn)) return;
    rec = lnv_gpu_pipeline_rec_(cmd->device, pipeline);
    if (rec == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid pipeline handle", fn);
        return;
    }
    if (rec->color_count != cmd->pass_count) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: pipeline '%s' has %u color targets but the pass has %u attachments",
                          fn, rec->name, (unsigned)rec->color_count, (unsigned)cmd->pass_count);
        return;
    }
    for (i = 0; i < rec->color_count; ++i) {
        if (rec->color_formats[i] != cmd->pass_formats[i]) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: pipeline '%s' target %u is %s but attachment %u is %s", fn,
                              rec->name, (unsigned)i, lnv_gpu_fmt_name_(rec->color_formats[i]), (unsigned)i,
                              lnv_gpu_fmt_name_(cmd->pass_formats[i]));
            return;
        }
    }
    if (rec->sample_count != cmd->pass_sample_count) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: pipeline '%s' sample_count %u does not match pass sample_count %u", fn, rec->name,
                          (unsigned)rec->sample_count, (unsigned)cmd->pass_sample_count);
        return;
    }
    if (rec->has_depth != cmd->pass_has_depth ||
        (rec->has_depth && rec->depth_stencil.format != cmd->pass_depth_format)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: pipeline '%s' depth_stencil format %s does not match pass depth format %s", fn, rec->name,
                          rec->has_depth ? lnv_gpu_fmt_name_(rec->depth_stencil.format) : "NONE",
                          cmd->pass_has_depth ? lnv_gpu_fmt_name_(cmd->pass_depth_format) : "NONE");
        return;
    }
    if (cmd->pass_depth_read_only && rec->has_depth && rec->depth_stencil.depth_write) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: pipeline '%s' has depth_write == true in a depth_read_only render pass", fn, rec->name);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_PIPELINE);
    if (c == NULL) return;
    c->u.set_pipeline.pipeline = rec->native;
    cmd->pipeline = pipeline.id;
}

void lnv_gpu_cmd_set_viewport(LnvGpuCommandBuffer *cmd, float x, float y, float width, float height, float min_depth,
                              float max_depth)
{
    static const char fn[] = "lnv_gpu_cmd_set_viewport";
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_pass_(cmd, fn)) return;
    if (!lnv_gpu_finite4_(x, y, width, height) || !lnv_gpu_finite4_(min_depth, max_depth, 0.0f, 0.0f) || width <= 0.0f ||
        height <= 0.0f || x < 0.0f || y < 0.0f || x + width > (float)cmd->pass_width || y + height > (float)cmd->pass_height ||
        min_depth < 0.0f || max_depth > 1.0f || min_depth > max_depth) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: (%g, %g, %g x %g, depth %g..%g) must lie inside the %ux%u attachment with 0 <= min <= max <= 1",
                          fn, (double)x, (double)y, (double)width, (double)height, (double)min_depth, (double)max_depth,
                          (unsigned)cmd->pass_width, (unsigned)cmd->pass_height);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_VIEWPORT);
    if (c == NULL) return;
    c->u.viewport.x = x;
    c->u.viewport.y = y;
    c->u.viewport.width = width;
    c->u.viewport.height = height;
    c->u.viewport.min_depth = min_depth;
    c->u.viewport.max_depth = max_depth;
}

void lnv_gpu_cmd_set_scissor(LnvGpuCommandBuffer *cmd, uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    static const char fn[] = "lnv_gpu_cmd_set_scissor";
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_pass_(cmd, fn)) return;
    if (x > cmd->pass_width || width > cmd->pass_width - x || y > cmd->pass_height || height > cmd->pass_height - y) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: (%u, %u, %u x %u) is outside the %ux%u attachment", fn,
                          (unsigned)x, (unsigned)y, (unsigned)width, (unsigned)height, (unsigned)cmd->pass_width,
                          (unsigned)cmd->pass_height);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_SCISSOR);
    if (c == NULL) return;
    c->u.scissor.x = x;
    c->u.scissor.y = y;
    c->u.scissor.width = width;
    c->u.scissor.height = height;
}

void lnv_gpu_cmd_set_stencil_reference(LnvGpuCommandBuffer *cmd, uint32_t reference)
{
    static const char fn[] = "lnv_gpu_cmd_set_stencil_reference";
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_pass_(cmd, fn)) return;
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_STENCIL_REF);
    if (c == NULL) return;
    c->u.stencil_ref.reference = reference & 0xFFu;
}

void lnv_gpu_cmd_set_vertex_buffer(LnvGpuCommandBuffer *cmd, uint32_t slot, LnvGpuBuffer buffer, uint64_t offset)
{
    static const char fn[] = "lnv_gpu_cmd_set_vertex_buffer";
    const LnvGpuBufferRec_ *rec;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_pass_(cmd, fn)) return;
    if (slot >= LNV_GPU_MAX_VERTEX_BUFFERS) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: slot %u >= %u", fn, (unsigned)slot, (unsigned)LNV_GPU_MAX_VERTEX_BUFFERS);
        return;
    }
    rec = lnv_gpu_buffer_rec_(cmd->device, buffer);
    if (rec == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid buffer handle", fn);
        return;
    }
    if (!(rec->desc.usage & LNV_GPU_BUFFER_VERTEX)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: buffer '%s' lacks VERTEX usage", fn, rec->name);
        return;
    }
    if ((offset & 3u) != 0 || offset > rec->desc.byte_size) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: offset %llu must be a multiple of 4 within the buffer", fn,
                          (unsigned long long)offset);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_VERTEX_BUFFER);
    if (c == NULL) return;
    c->u.vertex_buffer.slot = slot;
    c->u.vertex_buffer.buffer = rec->native;
    c->u.vertex_buffer.offset = offset;
    cmd->vb_id[slot] = buffer.id;
    cmd->vb_offset[slot] = offset;
}

void lnv_gpu_cmd_set_index_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset, LnvGpuIndexFormat format)
{
    static const char fn[] = "lnv_gpu_cmd_set_index_buffer";
    const LnvGpuBufferRec_ *rec;
    LnvGpuCmd *c;
    uint64_t isize;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_pass_(cmd, fn)) return;
    if (format > LNV_GPU_INDEX_U32) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: unknown index format", fn);
        return;
    }
    rec = lnv_gpu_buffer_rec_(cmd->device, buffer);
    if (rec == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid buffer handle", fn);
        return;
    }
    if (!(rec->desc.usage & LNV_GPU_BUFFER_INDEX)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: buffer '%s' lacks INDEX usage", fn, rec->name);
        return;
    }
    isize = format == LNV_GPU_INDEX_U16 ? 2u : 4u;
    if ((offset % isize) != 0 || offset > rec->desc.byte_size) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: offset %llu must be a multiple of the index size within the buffer",
                          fn, (unsigned long long)offset);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_INDEX_BUFFER);
    if (c == NULL) return;
    c->u.index_buffer.buffer = rec->native;
    c->u.index_buffer.offset = offset;
    c->u.index_buffer.format = format;
    cmd->ib_id = buffer.id;
    cmd->ib_offset = offset;
    cmd->ib_format = format;
}

/* ==== Bind groups ================================================================================================ */

static void lnv_gpu_emit_bind_group_(LnvGpuCommandBuffer *cmd, uint32_t group)
{
    LnvGpuBindState_ *st = &cmd->groups[group];
    LnvGpuResolvedBinding *out = NULL;
    LnvGpuCmd *c;
    uint32_t b, n = 0, count = 0;
    for (b = 0; b < LNV_GPU_MAX_BINDINGS_PER_GROUP; ++b) {
        if (st->set_mask & (1u << b)) count++;
    }
    if (count != 0) {
        out = (LnvGpuResolvedBinding *)lnv_arena_alloc(&cmd->device->frame_arena, count * sizeof(LnvGpuResolvedBinding),
                                                       LNV_ALIGNOF(LnvGpuResolvedBinding));
        if (out == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_OUT_OF_MEMORY, "bind group: out of memory");
            return;
        }
        for (b = 0; b < LNV_GPU_MAX_BINDINGS_PER_GROUP; ++b) {
            if (!(st->set_mask & (1u << b))) continue;
            out[n].binding = b;
            out[n].kind = st->kind[b];
            out[n].object = st->native[b];
            out[n].offset = st->offset[b];
            out[n].range = st->range[b];
            out[n].mip_level = st->mip_level[b];
            out[n].array_layer = st->array_layer[b];
            st->emitted_kind[b] = st->kind[b];
            n++;
        }
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_BIND_GROUP);
    if (c == NULL) return;
    c->u.bind_group.group = group;
    c->u.bind_group.count = count;
    c->u.bind_group.bindings = out;
}

static bool lnv_gpu_texture_is_writable_attachment_(const LnvGpuCommandBuffer *cmd, uint64_t id)
{
    uint32_t i;
    if (!cmd->in_pass) return false;
    for (i = 0; i < cmd->pass_count; ++i) {
        if (cmd->pass_textures[i] == id || cmd->pass_resolve_textures[i] == id) return true;
    }
    if (cmd->pass_has_depth && !cmd->pass_depth_read_only && cmd->pass_depth_texture == id) return true;
    return false;
}

void lnv_gpu_cmd_set_bind_group(LnvGpuCommandBuffer *cmd, uint32_t group, const LnvGpuBindGroupDesc *desc)
{
    static const char fn[] = "lnv_gpu_cmd_set_bind_group";
    LnvGpuDevice *dev;
    LnvGpuBindState_ st;
    uint32_t i;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_any_pass_(cmd, fn)) return;
    dev = cmd->device;
    if (group >= LNV_GPU_MAX_BIND_GROUPS || desc == NULL || desc->entry_count > LNV_GPU_MAX_BINDINGS_PER_GROUP ||
        (desc->entry_count != 0 && desc->entries == NULL)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: group must be < %u with at most %u entries", fn,
                          (unsigned)LNV_GPU_MAX_BIND_GROUPS, (unsigned)LNV_GPU_MAX_BINDINGS_PER_GROUP);
        return;
    }
    memset(&st, 0, sizeof(st));
    for (i = 0; i < desc->entry_count; ++i) {
        const LnvGpuBindGroupEntry *e = &desc->entries[i];
        uint32_t b = e->binding, set = 0;
        if (b >= LNV_GPU_MAX_BINDINGS_PER_GROUP || (st.set_mask & (1u << b))) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: entry %u: binding %u is out of range or repeated", fn,
                              (unsigned)i, (unsigned)b);
            return;
        }
        set = (e->buffer.id != 0) + (e->texture.id != 0) + (e->sampler.id != 0);
        if (set != 1u) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: entry %u must set exactly one of buffer, texture, sampler", fn,
                              (unsigned)i);
            return;
        }
        if (e->buffer.id != 0) {
            const LnvGpuBufferRec_ *rec = lnv_gpu_buffer_rec_(dev, e->buffer);
            uint64_t range;
            if (rec == NULL) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: entry %u: invalid buffer handle", fn, (unsigned)i);
                return;
            }
            if (rec->desc.usage & LNV_GPU_BUFFER_UNIFORM) {
                if ((e->offset & (uint64_t)(dev->caps.uniform_offset_alignment - 1u)) != 0 || e->offset >= rec->desc.byte_size) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: entry %u: offset %llu must be a multiple of %u inside the buffer", fn, (unsigned)i,
                                      (unsigned long long)e->offset, (unsigned)dev->caps.uniform_offset_alignment);
                    return;
                }
                range = e->range;
                if (range == 0) {
                    range = rec->desc.byte_size - e->offset;
                    if (range > dev->caps.max_uniform_block_size) range = dev->caps.max_uniform_block_size;
                }
                if (range > LNV_GPU_MAX_UNIFORM_SIZE || range > rec->desc.byte_size - e->offset) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: entry %u: range %llu exceeds 64 KiB or the buffer", fn,
                                      (unsigned)i, (unsigned long long)range);
                    return;
                }
                if (range > dev->caps.max_uniform_block_size) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_LIMIT_EXCEEDED,
                                      "%s: entry %u: uniform range %llu exceeds device max_uniform_block_size %u", fn,
                                      (unsigned)i, (unsigned long long)range, (unsigned)dev->caps.max_uniform_block_size);
                    return;
                }
                st.kind[b] = LNV_GPU_BINDING_UNIFORM_BUFFER;
            } else if (rec->desc.usage & LNV_GPU_BUFFER_STORAGE) {
                uint32_t align = dev->caps.storage_offset_alignment;
                if (!(dev->caps.features & LNV_GPU_FEATURE_STORAGE_BUFFERS) || align == 0u) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_UNSUPPORTED,
                                      "%s: entry %u: storage buffers require LNV_GPU_FEATURE_STORAGE_BUFFERS", fn, (unsigned)i);
                    return;
                }
                if ((e->offset & (uint64_t)(align - 1u)) != 0 || e->offset >= rec->desc.byte_size) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: entry %u: storage buffer offset %llu must be a multiple of %u inside the buffer", fn,
                                      (unsigned)i, (unsigned long long)e->offset, (unsigned)align);
                    return;
                }
                range = e->range != 0 ? e->range : (rec->desc.byte_size - e->offset);
                if (range == 0 || (range & 3u) != 0 || range > rec->desc.byte_size - e->offset) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: entry %u: storage buffer range %llu must be a non-zero multiple of 4 within buffer", fn,
                                      (unsigned)i, (unsigned long long)range);
                    return;
                }
                st.kind[b] = LNV_GPU_BINDING_STORAGE_BUFFER_RO;
            } else {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: entry %u: buffer '%s' lacks UNIFORM or STORAGE usage", fn,
                                  (unsigned)i, rec->name);
                return;
            }
            st.entry_type[b] = 1u;
            st.usage[b] = rec->desc.usage;
            st.id[b] = e->buffer.id;
            st.native[b] = rec->native;
            st.offset[b] = e->offset;
            st.range[b] = range;
        } else if (e->texture.id != 0) {
            const LnvGpuTextureRec_ *rec = lnv_gpu_texture_rec_(dev, e->texture);
            uint32_t layers;
            if (rec == NULL) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: entry %u: invalid texture handle", fn, (unsigned)i);
                return;
            }
            if (!(rec->desc.usage & (LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_STORAGE)) || rec->native == 0) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: entry %u: texture '%s' lacks SAMPLED or STORAGE usage", fn,
                                  (unsigned)i, rec->name);
                return;
            }
            layers = rec->desc.array_layers != 0 ? rec->desc.array_layers : 1u;
            if (e->mip_level >= rec->desc.mip_levels || e->array_layer >= layers) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: entry %u: mip_level %u / array_layer %u out of bounds (%u mips, %u layers)", fn,
                                  (unsigned)i, (unsigned)e->mip_level, (unsigned)e->array_layer,
                                  (unsigned)rec->desc.mip_levels, (unsigned)layers);
                return;
            }
            if (lnv_gpu_texture_is_writable_attachment_(cmd, e->texture.id)) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: entry %u: texture '%s' is a writable attachment of this pass and cannot be sampled in it",
                                  fn, (unsigned)i, rec->name);
                return;
            }
            if (rec->desc.usage & LNV_GPU_TEXTURE_SAMPLED) {
                st.kind[b] = rec->desc.dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY  ? LNV_GPU_BINDING_TEXTURE_ARRAY
                           : rec->desc.dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE      ? LNV_GPU_BINDING_TEXTURE_CUBE
                           : rec->desc.dimension == LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY ? LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY
                                                                                         : LNV_GPU_BINDING_TEXTURE;
            } else {
                st.kind[b] = rec->desc.dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY ? LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY
                                                                                       : LNV_GPU_BINDING_STORAGE_TEXTURE;
            }
            st.entry_type[b] = 2u;
            st.usage[b] = rec->desc.usage;
            st.dim[b] = rec->desc.dimension;
            st.id[b] = e->texture.id;
            st.native[b] = rec->native;
            st.mip_level[b] = e->mip_level;
            st.array_layer[b] = e->array_layer;
        } else {
            const LnvGpuSamplerRec_ *rec = lnv_gpu_sampler_rec_(dev, e->sampler);
            if (rec == NULL) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: entry %u: invalid sampler handle", fn, (unsigned)i);
                return;
            }
            st.entry_type[b] = 3u;
            st.kind[b] = LNV_GPU_BINDING_SAMPLER;
            st.id[b] = e->sampler.id;
            st.native[b] = rec->native;
        }
        st.set_mask |= 1u << b;
    }
    cmd->groups[group] = st;
    lnv_gpu_emit_bind_group_(cmd, group);
}

void lnv_gpu_cmd_push_uniforms(LnvGpuCommandBuffer *cmd, uint32_t group, uint32_t binding, const void *data, uint32_t size)
{
    static const char fn[] = "lnv_gpu_cmd_push_uniforms";
    LnvGpuDevice *dev;
    LnvGpuUploadChunk_ *chunk = NULL;
    LnvGpuBindState_ *st;
    uint64_t off = 0, padded;
    LnvResult r;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_any_pass_(cmd, fn)) return;
    dev = cmd->device;
    if (group >= LNV_GPU_MAX_BIND_GROUPS || binding >= LNV_GPU_MAX_BINDINGS_PER_GROUP || data == NULL || size == 0 ||
        size > LNV_GPU_MAX_UNIFORM_SIZE) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: need group < %u, binding < %u, data and 1..65536 bytes", fn,
                          (unsigned)LNV_GPU_MAX_BIND_GROUPS, (unsigned)LNV_GPU_MAX_BINDINGS_PER_GROUP);
        return;
    }
    padded = ((uint64_t)size + 15u) & ~(uint64_t)15u;   /* constant buffers are 16-byte granular */
    if (padded > dev->caps.max_uniform_block_size) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_LIMIT_EXCEEDED, "%s: uniform size %llu exceeds device max_uniform_block_size %u", fn,
                          (unsigned long long)padded, (unsigned)dev->caps.max_uniform_block_size);
        return;
    }
    r = lnv_gpu_upload_alloc_(dev, padded, dev->caps.uniform_offset_alignment, &chunk, &off);
    if (r != LNV_OK) {
        cmd->error = r;   /* message already recorded */
        return;
    }
    memcpy(chunk->cpu + off, data, size);
    if (padded > size) memset(chunk->cpu + off + size, 0, (size_t)(padded - size));
    st = &cmd->groups[group];
    st->entry_type[binding] = 1u;
    st->usage[binding] = LNV_GPU_BUFFER_UNIFORM;
    st->kind[binding] = LNV_GPU_BINDING_UNIFORM_BUFFER;
    st->id[binding] = chunk->handle.id;
    st->native[binding] = chunk->native;
    st->offset[binding] = off;
    st->range[binding] = padded;
    st->mip_level[binding] = 0u;
    st->array_layer[binding] = 0u;
    st->set_mask |= 1u << binding;
    if (dev->diag_upload_bytes != 0) lnv_diag_counter_add(dev->ctx, dev->diag_upload_bytes, padded);
    lnv_gpu_emit_bind_group_(cmd, group);
}

/* ==== Draws & Compute ============================================================================================= */

static bool lnv_gpu_validate_layout_groups_(LnvGpuCommandBuffer *cmd, const char *fn, const LnvGpuLayout_ *layout,
                                            const char *pipe_name, bool is_compute)
{
    LnvGpuDevice *dev = cmd->device;
    uint32_t g, b;
    /* Track active resource bindings for compute RW/RO conflict detection (RFC-0022 §3.5). */
    uint64_t active_id[LNV_GPU_MAX_SHADER_BINDINGS];
    uint32_t active_mip[LNV_GPU_MAX_SHADER_BINDINGS];
    uint32_t active_layer[LNV_GPU_MAX_SHADER_BINDINGS];
    uint8_t active_rw[LNV_GPU_MAX_SHADER_BINDINGS];
    uint8_t active_type[LNV_GPU_MAX_SHADER_BINDINGS];
    uint32_t active_count = 0u;
    for (g = 0; g < LNV_GPU_MAX_BIND_GROUPS; ++g) {
        LnvGpuBindState_ *st = &cmd->groups[g];
        bool reemit = false;
        for (b = 0; b < LNV_GPU_MAX_BINDINGS_PER_GROUP; ++b) {
            uint32_t kind = layout->kind[g][b];
            bool alive = true;
            if (kind == 0) continue;
            if (!(st->set_mask & (1u << b))) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: pipeline '%s' uses binding (%u, %u), a %s, which is not set", fn,
                                  pipe_name, (unsigned)g, (unsigned)b, lnv_gpu_binding_kind_name_(kind));
                return false;
            }
            if (kind == LNV_GPU_BINDING_UNIFORM_BUFFER) {
                LnvGpuBuffer h;
                if (st->entry_type[b] != 1u || !(st->usage[b] & LNV_GPU_BUFFER_UNIFORM)) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) expects a uniform buffer", fn,
                                      (unsigned)g, (unsigned)b);
                    return false;
                }
                h.id = st->id[b];
                alive = lnv_gpu_buffer_rec_(dev, h) != NULL;
                if (alive && st->range[b] < layout->min_size[g][b]) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) binds %llu bytes; the shader reads %u",
                                      fn, (unsigned)g, (unsigned)b, (unsigned long long)st->range[b],
                                      (unsigned)layout->min_size[g][b]);
                    return false;
                }
            } else if (kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO || kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW) {
                LnvGpuBuffer h;
                if (st->entry_type[b] != 1u || !(st->usage[b] & LNV_GPU_BUFFER_STORAGE)) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) expects a %s", fn, (unsigned)g,
                                      (unsigned)b, lnv_gpu_binding_kind_name_(kind));
                    return false;
                }
                h.id = st->id[b];
                alive = lnv_gpu_buffer_rec_(dev, h) != NULL;
            } else if (kind == LNV_GPU_BINDING_TEXTURE || kind == LNV_GPU_BINDING_TEXTURE_ARRAY ||
                       kind == LNV_GPU_BINDING_TEXTURE_CUBE || kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY) {
                LnvGpuTextureDimension want_dim = kind == LNV_GPU_BINDING_TEXTURE_ARRAY      ? LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY
                                                : kind == LNV_GPU_BINDING_TEXTURE_CUBE       ? LNV_GPU_TEXTURE_DIMENSION_CUBE
                                                : kind == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY ? LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY
                                                                                             : LNV_GPU_TEXTURE_DIMENSION_2D;
                LnvGpuTexture h;
                if (st->entry_type[b] != 2u || !(st->usage[b] & LNV_GPU_TEXTURE_SAMPLED) || st->dim[b] != want_dim) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) expects a %s but a %s is bound", fn,
                                      (unsigned)g, (unsigned)b, lnv_gpu_binding_kind_name_(kind),
                                      lnv_gpu_binding_kind_name_(st->kind[b]));
                    return false;
                }
                if (st->mip_level[b] != 0u || st->array_layer[b] != 0u) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: binding (%u, %u) sampled texture must have mip_level == 0 and array_layer == 0", fn,
                                      (unsigned)g, (unsigned)b);
                    return false;
                }
                h.id = st->id[b];
                alive = lnv_gpu_texture_rec_(dev, h) != NULL;
            } else if (kind == LNV_GPU_BINDING_STORAGE_TEXTURE || kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
                LnvGpuTextureDimension want_dim = kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY
                                                      ? LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY
                                                      : LNV_GPU_TEXTURE_DIMENSION_2D;
                LnvGpuTexture h;
                if (st->entry_type[b] != 2u || !(st->usage[b] & LNV_GPU_TEXTURE_STORAGE) || st->dim[b] != want_dim) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: binding (%u, %u) expects a %s (matching dimension and STORAGE usage)", fn,
                                      (unsigned)g, (unsigned)b, lnv_gpu_binding_kind_name_(kind));
                    return false;
                }
                if (kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY && st->array_layer[b] != 0u) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                      "%s: binding (%u, %u) STORAGE_TEXTURE_ARRAY binds full array (array_layer must be 0)", fn,
                                      (unsigned)g, (unsigned)b);
                    return false;
                }
                h.id = st->id[b];
                alive = lnv_gpu_texture_rec_(dev, h) != NULL;
            } else {
                LnvGpuSampler h;
                if (st->entry_type[b] != 3u) {
                    lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) expects a sampler but a %s is bound", fn,
                                      (unsigned)g, (unsigned)b, lnv_gpu_binding_kind_name_(st->kind[b]));
                    return false;
                }
                h.id = st->id[b];
                alive = lnv_gpu_sampler_rec_(dev, h) != NULL;
            }
            if (!alive) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: the %s at binding (%u, %u) was destroyed", fn,
                                  lnv_gpu_binding_kind_name_(kind), (unsigned)g, (unsigned)b);
                return false;
            }
            if (is_compute && st->entry_type[b] != 3u) {
                bool rw = kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW || kind == LNV_GPU_BINDING_STORAGE_TEXTURE ||
                          kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY;
                uint32_t k;
                for (k = 0; k < active_count; ++k) {
                    if (active_id[k] == st->id[b] && (rw || active_rw[k])) {
                        bool same_sub = true;
                        if (rw && active_rw[k] && st->entry_type[b] == 2u && active_type[k] == 2u &&
                            kind == LNV_GPU_BINDING_STORAGE_TEXTURE &&
                            (active_mip[k] != st->mip_level[b] || active_layer[k] != st->array_layer[b])) {
                            same_sub = false;
                        }
                        if (same_sub) {
                            lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                              "%s: resource at binding (%u, %u) cannot be bound as both writable storage and another binding in the same dispatch",
                                              fn, (unsigned)g, (unsigned)b);
                            return false;
                        }
                    }
                }
                if (active_count < LNV_GPU_MAX_SHADER_BINDINGS) {
                    active_id[active_count] = st->id[b];
                    active_mip[active_count] = st->mip_level[b];
                    active_layer[active_count] = st->array_layer[b];
                    active_rw[active_count] = rw ? 1u : 0u;
                    active_type[active_count] = st->entry_type[b];
                    active_count++;
                }
            }
            if (st->emitted_kind[b] != (LnvGpuBindingKind)kind) {
                st->kind[b] = (LnvGpuBindingKind)kind;
                reemit = true;
            }
        }
        if (reemit) {
            lnv_gpu_emit_bind_group_(cmd, g);
            if (cmd->error != LNV_OK) return false;
        }
    }
    return true;
}

static bool lnv_gpu_validate_draw_(LnvGpuCommandBuffer *cmd, const char *fn, bool indexed, bool indirect, uint32_t count,
                                   uint32_t instance_count, uint32_t first, uint32_t first_instance)
{
    LnvGpuDevice *dev = cmd->device;
    const LnvGpuPipelineRec_ *pipe;
    LnvGpuPipeline ph;
    uint32_t i;
    if (!lnv_gpu_cmd_in_pass_(cmd, fn)) return false;
    if (cmd->pipeline == 0) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: no pipeline is set", fn);
        return false;
    }
    ph.id = cmd->pipeline;
    pipe = lnv_gpu_pipeline_rec_(dev, ph);
    if (pipe == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: the pipeline was destroyed after it was set", fn);
        return false;
    }
    for (i = 0; i < pipe->vertex_buffer_count; ++i) {
        const LnvGpuVertexBufferLayout *l = &pipe->vertex_buffers[i];
        const LnvGpuBufferRec_ *vb;
        LnvGpuBuffer bh;
        uint64_t avail, need = 0;
        if (cmd->vb_id[i] == 0) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: pipeline '%s' reads vertex buffer slot %u, which is not set", fn,
                              pipe->name, (unsigned)i);
            return false;
        }
        bh.id = cmd->vb_id[i];
        vb = lnv_gpu_buffer_rec_(dev, bh);
        if (vb == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: the buffer in vertex slot %u was destroyed", fn, (unsigned)i);
            return false;
        }
        if (!indirect) {
            avail = vb->desc.byte_size - cmd->vb_offset[i];
            if (l->step == LNV_GPU_STEP_INSTANCE) {
                if (instance_count != 0) need = ((uint64_t)first_instance + instance_count) * l->stride;
            } else if (!indexed && count != 0) {
                need = ((uint64_t)first + count) * l->stride;
            }
            if (need > avail) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                                  "%s: vertex slot %u needs %llu bytes but buffer '%s' has %llu after the offset", fn,
                                  (unsigned)i, (unsigned long long)need, vb->name, (unsigned long long)avail);
                return false;
            }
        }
    }
    if (indexed) {
        const LnvGpuBufferRec_ *ib;
        LnvGpuBuffer bh;
        if (cmd->ib_id == 0) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: no index buffer is set", fn);
            return false;
        }
        bh.id = cmd->ib_id;
        ib = lnv_gpu_buffer_rec_(dev, bh);
        if (ib == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: the index buffer was destroyed", fn);
            return false;
        }
        if (!indirect) {
            uint64_t need = ((uint64_t)first + count) * (cmd->ib_format == LNV_GPU_INDEX_U16 ? 2u : 4u);
            if (need > ib->desc.byte_size - cmd->ib_offset) {
                lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: indices [%u, %u) exceed index buffer '%s'", fn,
                                  (unsigned)first, (unsigned)(first + count), ib->name);
                return false;
            }
        }
    }
    return lnv_gpu_validate_layout_groups_(cmd, fn, &pipe->layout, pipe->name, false);
}

void lnv_gpu_cmd_draw(LnvGpuCommandBuffer *cmd, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                      uint32_t first_instance)
{
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd)) return;
    if (!lnv_gpu_validate_draw_(cmd, "lnv_gpu_cmd_draw", false, false, vertex_count, instance_count, first_vertex,
                                first_instance)) {
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_DRAW);
    if (c == NULL) return;
    c->u.draw.vertex_count = vertex_count;
    c->u.draw.instance_count = instance_count;
    c->u.draw.first_vertex = first_vertex;
    c->u.draw.first_instance = first_instance;
    cmd->draws++;
}

void lnv_gpu_cmd_draw_indexed(LnvGpuCommandBuffer *cmd, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                              int32_t base_vertex, uint32_t first_instance)
{
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd)) return;
    if (base_vertex != 0 && !(cmd->device->caps.features & LNV_GPU_FEATURE_DRAW_BASE_VERTEX)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_UNSUPPORTED,
                          "lnv_gpu_cmd_draw_indexed: non-zero base_vertex (%d) is not supported by this device",
                          (int)base_vertex);
        return;
    }
    if (!lnv_gpu_validate_draw_(cmd, "lnv_gpu_cmd_draw_indexed", true, false, index_count, instance_count, first_index,
                                first_instance)) {
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_DRAW_INDEXED);
    if (c == NULL) return;
    c->u.draw_indexed.index_count = index_count;
    c->u.draw_indexed.instance_count = instance_count;
    c->u.draw_indexed.first_index = first_index;
    c->u.draw_indexed.base_vertex = base_vertex;
    c->u.draw_indexed.first_instance = first_instance;
    cmd->draws++;
}

static const LnvGpuBufferRec_ *lnv_gpu_validate_indirect_buf_(LnvGpuCommandBuffer *cmd, const char *fn, LnvGpuBuffer buffer,
                                                              uint64_t offset, uint64_t arg_bytes)
{
    const LnvGpuBufferRec_ *rec;
    if (!(cmd->device->caps.features & LNV_GPU_FEATURE_INDIRECT_DRAW)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_UNSUPPORTED, "%s: indirect draw/dispatch requires LNV_GPU_FEATURE_INDIRECT_DRAW", fn);
        return NULL;
    }
    rec = lnv_gpu_buffer_rec_(cmd->device, buffer);
    if (rec == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid indirect buffer handle", fn);
        return NULL;
    }
    if (!(rec->desc.usage & LNV_GPU_BUFFER_INDIRECT)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: buffer '%s' lacks LNV_GPU_BUFFER_INDIRECT usage", fn, rec->name);
        return NULL;
    }
    if ((offset & 3u) != 0 || offset > rec->desc.byte_size || arg_bytes > rec->desc.byte_size - offset) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: offset %llu must be a multiple of 4 with at least %llu bytes remaining in '%s'", fn,
                          (unsigned long long)offset, (unsigned long long)arg_bytes, rec->name);
        return NULL;
    }
    return rec;
}

void lnv_gpu_cmd_draw_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset)
{
    static const char fn[] = "lnv_gpu_cmd_draw_indirect";
    const LnvGpuBufferRec_ *rec;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd)) return;
    if (!lnv_gpu_validate_draw_(cmd, fn, false, true, 0u, 0u, 0u, 0u)) return;
    rec = lnv_gpu_validate_indirect_buf_(cmd, fn, buffer, offset, sizeof(LnvGpuDrawIndirectArgs));
    if (rec == NULL) return;
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_DRAW_INDIRECT);
    if (c == NULL) return;
    c->u.indirect.buffer = rec->native;
    c->u.indirect.offset = offset;
    cmd->draws++;
}

void lnv_gpu_cmd_draw_indexed_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset)
{
    static const char fn[] = "lnv_gpu_cmd_draw_indexed_indirect";
    const LnvGpuBufferRec_ *rec;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd)) return;
    if (!lnv_gpu_validate_draw_(cmd, fn, true, true, 0u, 0u, 0u, 0u)) return;
    rec = lnv_gpu_validate_indirect_buf_(cmd, fn, buffer, offset, sizeof(LnvGpuDrawIndexedIndirectArgs));
    if (rec == NULL) return;
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_DRAW_INDEXED_INDIRECT);
    if (c == NULL) return;
    c->u.indirect.buffer = rec->native;
    c->u.indirect.offset = offset;
    cmd->draws++;
}

void lnv_gpu_cmd_begin_compute_pass(LnvGpuCommandBuffer *cmd)
{
    static const char fn[] = "lnv_gpu_cmd_begin_compute_pass";
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_outside_pass_(cmd, fn)) return;
    if (!(cmd->device->caps.features & LNV_GPU_FEATURE_COMPUTE)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_UNSUPPORTED, "%s: compute passes require LNV_GPU_FEATURE_COMPUTE", fn);
        return;
    }
    if (lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_BEGIN_COMPUTE_PASS) == NULL) return;
    cmd->in_compute = true;
    cmd->compute_pipeline = 0;
    memset(cmd->groups, 0, sizeof(cmd->groups));
}

void lnv_gpu_cmd_end_compute_pass(LnvGpuCommandBuffer *cmd)
{
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_compute_(cmd, "lnv_gpu_cmd_end_compute_pass")) return;
    if (lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_END_COMPUTE_PASS) == NULL) return;
    cmd->in_compute = false;
    cmd->compute_pipeline = 0;
    memset(cmd->groups, 0, sizeof(cmd->groups));
}

void lnv_gpu_cmd_set_compute_pipeline(LnvGpuCommandBuffer *cmd, LnvGpuComputePipeline pipeline)
{
    static const char fn[] = "lnv_gpu_cmd_set_compute_pipeline";
    const LnvGpuComputePipelineRec_ *rec;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_in_compute_(cmd, fn)) return;
    rec = lnv_gpu_compute_pipeline_rec_(cmd->device, pipeline);
    if (rec == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid compute pipeline handle", fn);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_SET_COMPUTE_PIPELINE);
    if (c == NULL) return;
    c->u.set_pipeline.pipeline = rec->native;
    cmd->compute_pipeline = pipeline.id;
}

static bool lnv_gpu_validate_dispatch_(LnvGpuCommandBuffer *cmd, const char *fn)
{
    const LnvGpuComputePipelineRec_ *pipe;
    LnvGpuComputePipeline ph;
    if (!lnv_gpu_cmd_in_compute_(cmd, fn)) return false;
    if (cmd->compute_pipeline == 0) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: no compute pipeline is set", fn);
        return false;
    }
    ph.id = cmd->compute_pipeline;
    pipe = lnv_gpu_compute_pipeline_rec_(cmd->device, ph);
    if (pipe == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: the compute pipeline was destroyed after it was set", fn);
        return false;
    }
    return lnv_gpu_validate_layout_groups_(cmd, fn, &pipe->layout, pipe->name, true);
}

void lnv_gpu_cmd_dispatch(LnvGpuCommandBuffer *cmd, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z)
{
    static const char fn[] = "lnv_gpu_cmd_dispatch";
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd)) return;
    if (!lnv_gpu_validate_dispatch_(cmd, fn)) return;
    if (groups_x > cmd->device->caps.max_compute_workgroups[0] ||
        groups_y > cmd->device->caps.max_compute_workgroups[1] ||
        groups_z > cmd->device->caps.max_compute_workgroups[2]) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_LIMIT_EXCEEDED,
                          "%s: dispatch (%u, %u, %u) exceeds device max_compute_workgroups (%u, %u, %u)", fn,
                          (unsigned)groups_x, (unsigned)groups_y, (unsigned)groups_z,
                          (unsigned)cmd->device->caps.max_compute_workgroups[0],
                          (unsigned)cmd->device->caps.max_compute_workgroups[1],
                          (unsigned)cmd->device->caps.max_compute_workgroups[2]);
        return;
    }
    if (groups_x == 0u || groups_y == 0u || groups_z == 0u) return;
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_DISPATCH);
    if (c == NULL) return;
    c->u.dispatch.groups_x = groups_x;
    c->u.dispatch.groups_y = groups_y;
    c->u.dispatch.groups_z = groups_z;
}

void lnv_gpu_cmd_dispatch_indirect(LnvGpuCommandBuffer *cmd, LnvGpuBuffer buffer, uint64_t offset)
{
    static const char fn[] = "lnv_gpu_cmd_dispatch_indirect";
    const LnvGpuBufferRec_ *rec;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd)) return;
    if (!lnv_gpu_validate_dispatch_(cmd, fn)) return;
    rec = lnv_gpu_validate_indirect_buf_(cmd, fn, buffer, offset, sizeof(LnvGpuDispatchIndirectArgs));
    if (rec == NULL) return;
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_DISPATCH_INDIRECT);
    if (c == NULL) return;
    c->u.indirect.buffer = rec->native;
    c->u.indirect.offset = offset;
}

/* ==== Copies ======================================================================================================== */

void lnv_gpu_cmd_copy_buffer(LnvGpuCommandBuffer *cmd, LnvGpuBuffer src, uint64_t src_offset, LnvGpuBuffer dst,
                             uint64_t dst_offset, uint64_t size)
{
    static const char fn[] = "lnv_gpu_cmd_copy_buffer";
    LnvGpuDevice *dev;
    LnvGpuBufferRec_ *s, *d;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_outside_pass_(cmd, fn)) return;
    dev = cmd->device;
    s = lnv_gpu_buffer_rec_(dev, src);
    d = lnv_gpu_buffer_rec_(dev, dst);
    if (s == NULL || d == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid %s buffer handle", fn, s == NULL ? "source" : "destination");
        return;
    }
    if (!(s->desc.usage & LNV_GPU_BUFFER_COPY_SRC) || !(d->desc.usage & LNV_GPU_BUFFER_COPY_DST)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: source needs COPY_SRC ('%s') and destination COPY_DST ('%s')", fn,
                          s->name, d->name);
        return;
    }
    if (size == 0 || ((src_offset | dst_offset | size) & 3u) != 0 || src_offset > s->desc.byte_size ||
        size > s->desc.byte_size - src_offset || dst_offset > d->desc.byte_size || size > d->desc.byte_size - dst_offset) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: offsets and size must be multiples of 4 and inside both buffers", fn);
        return;
    }
    if (src.id == dst.id && src_offset < dst_offset + size && dst_offset < src_offset + size) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: source and destination ranges overlap", fn);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_COPY_BUFFER);
    if (c == NULL) return;
    c->u.copy_buffer.src = s->native;
    c->u.copy_buffer.src_offset = src_offset;
    c->u.copy_buffer.dst = d->native;
    c->u.copy_buffer.dst_offset = dst_offset;
    c->u.copy_buffer.size = size;
    if (d->desc.memory == LNV_GPU_MEMORY_READBACK) {
        if (lnv_vec_push(&cmd->readback_writes, &dst) != LNV_OK) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
    }
}

void lnv_gpu_cmd_copy_texture_to_buffer(LnvGpuCommandBuffer *cmd, LnvGpuTexture src, const LnvGpuTextureRegion *region,
                                        LnvGpuBuffer dst, uint64_t dst_offset, uint32_t row_pitch)
{
    static const char fn[] = "lnv_gpu_cmd_copy_texture_to_buffer";
    LnvGpuDevice *dev;
    const LnvGpuTextureRec_ *t;
    LnvGpuBufferRec_ *d;
    const LnvGpuFormatInfo *info;
    LnvGpuTextureRegion reg;
    uint64_t row_bytes, need;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_outside_pass_(cmd, fn)) return;
    dev = cmd->device;
    t = lnv_gpu_texture_rec_(dev, src);
    d = lnv_gpu_buffer_rec_(dev, dst);
    if (t == NULL || d == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid %s handle", fn, t == NULL ? "texture" : "buffer");
        return;
    }
    if (t->desc.sample_count > 1u || lnv_gpu_format_is_depth_(t->desc.format)) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: depth/stencil and multisampled textures cannot be copied to a readback buffer", fn);
        return;
    }
    if (!(t->desc.usage & LNV_GPU_TEXTURE_COPY_SRC) || t->native == 0) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: texture '%s' lacks COPY_SRC usage", fn, t->name);
        return;
    }
    if (d->desc.memory != LNV_GPU_MEMORY_READBACK) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: buffer '%s' is not a READBACK buffer", fn, d->name);
        return;
    }
    if (lnv_gpu_resolve_region_(&t->desc, region, &reg) != LNV_OK) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: region is outside texture '%s' or its mip levels", fn, t->name);
        return;
    }
    info = lnv_gpu_format_info(t->desc.format);
    if (info == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_DATA, "%s: texture '%s' has no valid format", fn, t->name);
        return;
    }
    row_bytes = (uint64_t)reg.width * info->bytes_per_pixel;
    if ((row_pitch % LNV_GPU_COPY_PITCH_ALIGNMENT) != 0 || (uint64_t)row_pitch < row_bytes ||
        (dst_offset % LNV_GPU_COPY_OFFSET_ALIGNMENT) != 0) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: row_pitch must be a multiple of %u and >= %llu; dst_offset a multiple of %u", fn,
                          (unsigned)LNV_GPU_COPY_PITCH_ALIGNMENT, (unsigned long long)row_bytes,
                          (unsigned)LNV_GPU_COPY_OFFSET_ALIGNMENT);
        return;
    }
    need = (uint64_t)row_pitch * (reg.height - 1u) + row_bytes;
    if (dst_offset > d->desc.byte_size || need > d->desc.byte_size - dst_offset) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: the copy needs %llu bytes after offset %llu; buffer '%s' has %llu",
                          fn, (unsigned long long)need, (unsigned long long)dst_offset, d->name,
                          (unsigned long long)d->desc.byte_size);
        return;
    }
    c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER);
    if (c == NULL) return;
    c->u.copy_texture.buffer = d->native;
    c->u.copy_texture.buffer_offset = dst_offset;
    c->u.copy_texture.row_pitch = row_pitch;
    c->u.copy_texture.texture = t->native;
    c->u.copy_texture.format = t->desc.format;
    c->u.copy_texture.region = reg;
    if (lnv_vec_push(&cmd->readback_writes, &dst) != LNV_OK) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    }
}

void lnv_gpu_cmd_copy_texture(LnvGpuCommandBuffer *cmd, LnvGpuTexture src, const LnvGpuTextureRegion *src_region,
                              LnvGpuTexture dst, const LnvGpuTextureRegion *dst_region)
{
    static const char fn[] = "lnv_gpu_cmd_copy_texture";
    LnvGpuDevice *dev;
    const LnvGpuTextureRec_ *s, *d;
    LnvGpuTextureRegion sr, dr;
    LnvGpuCmd *c;
    if (!lnv_gpu_cmd_usable_(cmd) || !lnv_gpu_cmd_outside_pass_(cmd, fn)) return;
    dev = cmd->device;
    if (src_region == NULL || dst_region == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: src_region and dst_region must be non-NULL", fn);
        return;
    }
    s = lnv_gpu_texture_rec_(dev, src);
    d = lnv_gpu_texture_rec_(dev, dst);
    if (s == NULL || d == NULL) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_STALE_HANDLE, "%s: invalid %s texture handle", fn, s == NULL ? "source" : "destination");
        return;
    }
    if (!(s->desc.usage & LNV_GPU_TEXTURE_COPY_SRC) || s->native == 0 || !(d->desc.usage & LNV_GPU_TEXTURE_COPY_DST) ||
        d->native == 0) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: source needs COPY_SRC ('%s') and destination needs COPY_DST ('%s')", fn, s->name, d->name);
        return;
    }
    if (s->desc.format != d->desc.format) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: format mismatch (%s vs %s)", fn,
                          lnv_gpu_fmt_name_(s->desc.format), lnv_gpu_fmt_name_(d->desc.format));
        return;
    }
    if (s->desc.sample_count > 1u || d->desc.sample_count > 1u) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: sample_count must be 1 for both textures", fn);
        return;
    }
    if (lnv_gpu_resolve_region_(&s->desc, src_region, &sr) != LNV_OK ||
        lnv_gpu_resolve_region_(&d->desc, dst_region, &dr) != LNV_OK) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT, "%s: region is outside texture bounds", fn);
        return;
    }
    if (sr.width != dr.width || sr.height != dr.height) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: source region %ux%u differs from destination region %ux%u", fn, (unsigned)sr.width,
                          (unsigned)sr.height, (unsigned)dr.width, (unsigned)dr.height);
        return;
    }
    if (src.id == dst.id && sr.mip == dr.mip && sr.layer == dr.layer &&
        sr.x < dr.x + dr.width && dr.x < sr.x + sr.width && sr.y < dr.y + dr.height && dr.y < sr.y + sr.height) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_INVALID_ARGUMENT,
                          "%s: source and destination rectangles overlap on the same subresource", fn);
        return;
    }
    {
        LnvGpuCopyTexture *ct = (LnvGpuCopyTexture *)lnv_arena_alloc_zero(
            &dev->frame_arena, sizeof(LnvGpuCopyTexture), LNV_ALIGNOF(LnvGpuCopyTexture));
        if (ct == NULL) {
            lnv_gpu_cmd_fail_(cmd, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
            return;
        }
        c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_COPY_TEXTURE);
        if (c == NULL) return;
        ct->src = s->native;
        ct->src_region = sr;
        ct->dst = d->native;
        ct->dst_region = dr;
        ct->format = s->desc.format;
        c->u.copy_tex_to_tex = ct;
    }
}

/* ==== GPU timing scopes (RFC-0005) ============================================================================ */

void lnv_gpu_cmd_begin_timing(LnvGpuCommandBuffer *cmd, const char *label)
{
    static const char fn[] = "lnv_gpu_cmd_begin_timing";
    uint32_t depth;
    if (!lnv_gpu_cmd_usable_(cmd) || !cmd->device->frame_timing_active) return;
    if (!lnv_gpu_cmd_outside_pass_(cmd, fn)) return;
    depth = cmd->timing_depth++;
    if (cmd->timing_scope_count < LNV_GPU_MAX_TIMING_SCOPES && cmd->device->caps.timestamp_queries) {
        LnvGpuCmd *c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_TIMESTAMP);
        uint32_t s;
        if (c == NULL) {
            cmd->timing_depth--;
            return;
        }
        s = cmd->timing_scope_count++;
        cmd->timing_scopes[s].label = label;
        cmd->timing_scopes[s].depth = depth;
        c->u.timestamp.index = 2u * s;   /* local begin index; remapped on submit */
        if (depth < LNV_GPU_MAX_TIMING_SCOPES) cmd->timing_stack[depth] = s;
    } else {
        cmd->timing_dropped++;
        if (depth < LNV_GPU_MAX_TIMING_SCOPES) cmd->timing_stack[depth] = UINT32_MAX;
    }
}

void lnv_gpu_cmd_end_timing(LnvGpuCommandBuffer *cmd)
{
    static const char fn[] = "lnv_gpu_cmd_end_timing";
    uint32_t depth;
    if (!lnv_gpu_cmd_usable_(cmd) || !cmd->device->frame_timing_active) return;
    if (!lnv_gpu_cmd_outside_pass_(cmd, fn)) return;
    if (cmd->timing_depth == 0) {
        lnv_gpu_cmd_fail_(cmd, LNV_ERR_PRECONDITION, "%s: no open timing scope", fn);
        return;
    }
    depth = --cmd->timing_depth;
    if (depth < LNV_GPU_MAX_TIMING_SCOPES && cmd->timing_stack[depth] != UINT32_MAX) {
        LnvGpuCmd *c = lnv_gpu_cmd_push_(cmd, LNV_GPU_CMD_TIMESTAMP);
        if (c == NULL) return;
        c->u.timestamp.index = 2u * cmd->timing_stack[depth] + 1u;   /* local end index; remapped on submit */
    }
}
