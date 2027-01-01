/*
 * Lunivect GPU - resources: validation, creation, updates, readback, destruction.
 * SPDX-License-Identifier: MIT
 */
#include "gpu_internal.h"

#include <string.h>

#define LNV_GPU_MAX_BUFFER_SIZE ((uint64_t)1u << 31)
#define LNV_GPU_LOD_UNLIMITED 1000.0f

/* ==== Lookup ============================================================================================ */

LnvGpuBufferRec_ *lnv_gpu_buffer_rec_(const LnvGpuDevice *dev, LnvGpuBuffer h)
{
    return (LnvGpuBufferRec_ *)lnv_handle_table_get(&dev->buffers, h.id);
}

LnvGpuTextureRec_ *lnv_gpu_texture_rec_(const LnvGpuDevice *dev, LnvGpuTexture h)
{
    return (LnvGpuTextureRec_ *)lnv_handle_table_get(&dev->textures, h.id);
}

LnvGpuSamplerRec_ *lnv_gpu_sampler_rec_(const LnvGpuDevice *dev, LnvGpuSampler h)
{
    return (LnvGpuSamplerRec_ *)lnv_handle_table_get(&dev->samplers, h.id);
}

LnvGpuPipelineRec_ *lnv_gpu_pipeline_rec_(const LnvGpuDevice *dev, LnvGpuPipeline h)
{
    return (LnvGpuPipelineRec_ *)lnv_handle_table_get(&dev->pipelines, h.id);
}

LnvGpuComputePipelineRec_ *lnv_gpu_compute_pipeline_rec_(const LnvGpuDevice *dev, LnvGpuComputePipeline h)
{
    return (LnvGpuComputePipelineRec_ *)lnv_handle_table_get(&dev->compute_pipelines, h.id);
}

static LnvGpuShaderRec_ *lnv_gpu_shader_rec_(const LnvGpuDevice *dev, LnvGpuShader h)
{
    return (LnvGpuShaderRec_ *)lnv_handle_table_get(&dev->shaders, h.id);
}

static bool lnv_gpu_finite_(float v)
{
    return v == v && v < 3.0e38f && v > -3.0e38f;
}

static const char *lnv_gpu_format_name_(LnvGpuFormat f)
{
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(f);
    return info != NULL ? info->name : "UNKNOWN";
}

static void lnv_gpu_name_object_(LnvGpuDevice *dev, LnvGpuObjectType type, LnvGpuNative native, const char *name)
{
    if (dev->be->set_debug_name != NULL && name != NULL && name[0] != '\0') {
        dev->be->set_debug_name(dev->be_self, type, native, name);
    }
}

/* Destroy-side checks: destroy accepts stale handles silently (07-memory §2), but not wrong threads. */
static bool lnv_gpu_destroy_allowed_(const LnvGpuDevice *dev, const char *fn)
{
    if (lnv_context_check_thread(dev->ctx) != LNV_OK) {
        (void)lnv_gpu_fail_(dev, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
        return false;
    }
    return true;
}

/* ==== Buffers ============================================================================================ */

LnvResult lnv_gpu_buffer_create(LnvGpuDevice *device, const LnvGpuBufferDesc *desc, const void *initial_data,
                                LnvGpuBuffer *out_buffer)
{
    static const char fn[] = "lnv_gpu_buffer_create";
    LnvGpuBufferRec_ *rec;
    LnvGpuBufferDesc d;
    LnvGpuNative native = 0;
    void *payload = NULL;
    uint64_t id = 0;
    LnvResult r;
    LNV_VERIFY_ARG(out_buffer != NULL);
    out_buffer->id = 0;
    LNV_VERIFY_ARG(device != NULL && desc != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvGpuBufferDesc, debug_name)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    d = *desc;
    if (d.usage == 0) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: usage is empty", fn);
    if (d.usage & ~(uint32_t)0x7Fu) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown usage bits 0x%x", fn, (unsigned)d.usage);
    }
    if ((d.usage & LNV_GPU_BUFFER_STORAGE) && !(device->caps.features & LNV_GPU_FEATURE_STORAGE_BUFFERS)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: STORAGE buffers require LNV_GPU_FEATURE_STORAGE_BUFFERS", fn);
    }
    if ((d.usage & LNV_GPU_BUFFER_INDIRECT) && !(device->caps.features & LNV_GPU_FEATURE_INDIRECT_DRAW)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: INDIRECT buffers require LNV_GPU_FEATURE_INDIRECT_DRAW", fn);
    }
    if (d.byte_size == 0 || (d.byte_size & 3u) != 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: byte_size %llu must be a non-zero multiple of 4", fn,
                             (unsigned long long)d.byte_size);
    }
    if (d.byte_size > LNV_GPU_MAX_BUFFER_SIZE) {
        return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: byte_size %llu exceeds 2 GiB", fn,
                             (unsigned long long)d.byte_size);
    }
    if ((d.usage & LNV_GPU_BUFFER_UNIFORM) &&
        (d.usage & (LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_INDEX | LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_INDIRECT))) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: UNIFORM cannot be combined with VERTEX, INDEX, STORAGE, or INDIRECT", fn);
    }
    if ((d.usage & LNV_GPU_BUFFER_UNIFORM) && (d.byte_size & 15u) != 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: UNIFORM buffers need a byte_size multiple of 16", fn);
    }
    switch (d.memory) {
    case LNV_GPU_MEMORY_GPU: break;
    case LNV_GPU_MEMORY_UPLOAD:
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: UPLOAD memory is reserved; use lnv_gpu_frame_alloc", fn);
    case LNV_GPU_MEMORY_READBACK:
        if (d.usage != LNV_GPU_BUFFER_COPY_DST) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: READBACK buffers must have exactly COPY_DST usage", fn);
        }
        if (initial_data != NULL) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: READBACK buffers take no initial data", fn);
        }
        break;
    default: return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown memory type %u", fn, (unsigned)d.memory);
    }

    r = lnv_handle_table_create(&device->buffers, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    rec = (LnvGpuBufferRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuBufferDesc);
    d.debug_name = rec->name;
    lnv_gpu_backend_begin_(device);
    r = device->be->buffer_create(device->be_self, &d, initial_data, &native);
    if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&device->buffers, id);
        return lnv_gpu_backend_result_(device, r, fn);
    }
    rec->native = native;
    rec->desc = d;
    lnv_gpu_name_object_(device, LNV_GPU_OBJECT_BUFFER, native, rec->name);
    out_buffer->id = id;
    return LNV_OK;
}

void lnv_gpu_buffer_destroy(LnvGpuDevice *device, LnvGpuBuffer buffer)
{
    LnvGpuBufferRec_ *rec;
    LnvGpuNative native;
    if (device == NULL || buffer.id == 0) return;
    rec = lnv_gpu_buffer_rec_(device, buffer);
    if (rec == NULL || !lnv_gpu_destroy_allowed_(device, "lnv_gpu_buffer_destroy")) return;
    if (rec->flags & LNV_GPU_REC_INTERNAL) {
        (void)lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_buffer_destroy: per-frame upload memory is not destroyed by the caller");
        return;
    }
    native = rec->native;
    (void)lnv_handle_table_release(&device->buffers, buffer.id);
    lnv_gpu_retire_(device, LNV_GPU_OBJECT_BUFFER, native);
}

LnvResult lnv_gpu_buffer_update(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, const void *data,
                                uint64_t size)
{
    static const char fn[] = "lnv_gpu_buffer_update";
    LnvGpuBufferRec_ *rec;
    LnvGpuUploadChunk_ *chunk = NULL;
    uint64_t src_off = 0;
    LnvGpuCmd c;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    rec = lnv_gpu_buffer_rec_(device, buffer);
    if (rec == NULL) return lnv_gpu_fail_(device, LNV_ERR_STALE_HANDLE, "%s: invalid buffer handle", fn);
    if (!device->in_frame) return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: no open frame", fn);
    if (rec->desc.memory != LNV_GPU_MEMORY_GPU || !(rec->desc.usage & LNV_GPU_BUFFER_COPY_DST)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: buffer '%s' needs GPU memory and COPY_DST usage", fn,
                             rec->name);
    }
    if (data == NULL || size == 0 || (offset & 3u) != 0 || (size & 3u) != 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: data must be non-NULL, offset and size non-zero multiples of 4", fn);
    }
    if (offset > rec->desc.byte_size || size > rec->desc.byte_size - offset) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: range [%llu, +%llu) is outside buffer '%s' (%llu bytes)",
                             fn, (unsigned long long)offset, (unsigned long long)size, rec->name,
                             (unsigned long long)rec->desc.byte_size);
    }
    if (size > LNV_GPU_UPLOAD_MAX_ALLOC) return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: more than 256 MiB at once", fn);
    r = lnv_gpu_upload_alloc_(device, size, 16u, &chunk, &src_off);
    if (r != LNV_OK) return r;
    memcpy(chunk->cpu + src_off, data, (size_t)size);
    memset(&c, 0, sizeof(c));
    c.type = LNV_GPU_CMD_COPY_BUFFER;
    c.u.copy_buffer.src = chunk->native;
    c.u.copy_buffer.src_offset = src_off;
    c.u.copy_buffer.dst = rec->native;
    c.u.copy_buffer.dst_offset = offset;
    c.u.copy_buffer.size = size;
    if (lnv_vec_push(&device->pending, &c) != LNV_OK) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    if (device->diag_upload_bytes != 0) lnv_diag_counter_add(device->ctx, device->diag_upload_bytes, size);
    return LNV_OK;
}

LnvResult lnv_gpu_buffer_read(LnvGpuDevice *device, LnvGpuBuffer buffer, uint64_t offset, void *dst, uint64_t size)
{
    static const char fn[] = "lnv_gpu_buffer_read";
    LnvGpuBufferRec_ *rec;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    rec = lnv_gpu_buffer_rec_(device, buffer);
    if (rec == NULL) return lnv_gpu_fail_(device, LNV_ERR_STALE_HANDLE, "%s: invalid buffer handle", fn);
    if (rec->desc.memory != LNV_GPU_MEMORY_READBACK) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: buffer '%s' is not a READBACK buffer", fn, rec->name);
    }
    if (dst == NULL || size == 0 || offset > rec->desc.byte_size || size > rec->desc.byte_size - offset) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: invalid destination or range", fn);
    }
    lnv_gpu_update_completed_(device);
    if (rec->last_write_frame > device->completed) return LNV_ERR_BUSY;   /* expected while polling: not logged */
    lnv_gpu_backend_begin_(device);
    return lnv_gpu_backend_result_(device, device->be->buffer_read(device->be_self, rec->native, offset, dst, size), fn);
}

LnvResult lnv_gpu_buffer_desc(const LnvGpuDevice *device, LnvGpuBuffer buffer, LnvGpuBufferDesc *out_desc)
{
    const LnvGpuBufferRec_ *rec;
    LNV_VERIFY_ARG(device != NULL && out_desc != NULL);
    memset(out_desc, 0, sizeof(*out_desc));
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD,
                             "lnv_gpu_buffer_desc: called from a thread that does not own the device");
    }
    rec = lnv_gpu_buffer_rec_(device, buffer);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    *out_desc = rec->desc;
    return LNV_OK;
}

/* ==== Textures ============================================================================================= */

LnvResult lnv_gpu_resolve_region_(const LnvGpuTextureDesc *desc, const LnvGpuTextureRegion *in, LnvGpuTextureRegion *out)
{
    uint32_t mw, mh, layers;
    LnvGpuTextureRegion r;
    if (in != NULL) r = *in;
    else memset(&r, 0, sizeof(r));
    layers = desc->array_layers != 0 ? desc->array_layers : 1u;
    if (r.mip >= desc->mip_levels || r.layer >= layers) return LNV_ERR_INVALID_ARGUMENT;
    mw = desc->width >> r.mip;
    mh = desc->height >> r.mip;
    if (mw == 0) mw = 1;
    if (mh == 0) mh = 1;
    if (r.width == 0 && r.height == 0) {
        if (r.x != 0 || r.y != 0) return LNV_ERR_INVALID_ARGUMENT;
        r.width = mw;
        r.height = mh;
    }
    if (r.width == 0 || r.height == 0 || r.x > mw || r.width > mw - r.x || r.y > mh || r.height > mh - r.y) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out = r;
    return LNV_OK;
}

static bool lnv_gpu_texture_bytes_overflow_(uint32_t width, uint32_t height, uint32_t mips, uint32_t layers, uint32_t bpp)
{
    uint64_t total = 0;
    uint32_t m;
    for (m = 0; m < mips; ++m) {
        uint64_t mw = width >> m;
        uint64_t mh = height >> m;
        uint64_t px, bytes, layer_bytes;
        if (mw == 0) mw = 1;
        if (mh == 0) mh = 1;
        if (lnv_mul_overflow_u64(mw, mh, &px) || lnv_mul_overflow_u64(px, bpp, &bytes) ||
            lnv_mul_overflow_u64(bytes, layers, &layer_bytes) || lnv_add_overflow_u64(total, layer_bytes, &total)) {
            return true;
        }
    }
    return false;
}

uint32_t lnv_gpu_max_mips_(uint32_t w, uint32_t h)
{
    uint32_t m = w > h ? w : h, levels = 1;
    while (m > 1u) {
        m >>= 1;
        levels++;
    }
    return levels;
}

static bool lnv_gpu_src_span_overflow_(uint32_t height, uint64_t row_bytes, uint32_t row_pitch)
{
    uint64_t tail;
    if (height == 0u) return false;
    tail = (uint64_t)(height - 1u) * (uint64_t)row_pitch;
    return tail > (uint64_t)PTRDIFF_MAX || row_bytes > (uint64_t)PTRDIFF_MAX - tail;
}

static bool lnv_gpu_sample_count_ok_(uint32_t s)
{
    return s == 1u || s == 2u || s == 4u || s == 8u;
}

static bool lnv_gpu_is_texture_binding_(LnvGpuBindingKind k)
{
    return k == LNV_GPU_BINDING_TEXTURE || k == LNV_GPU_BINDING_TEXTURE_ARRAY || k == LNV_GPU_BINDING_TEXTURE_CUBE ||
           k == LNV_GPU_BINDING_TEXTURE_CUBE_ARRAY;
}

LnvResult lnv_gpu_texture_create(LnvGpuDevice *device, const LnvGpuTextureDesc *desc, const LnvGpuTextureData *initial,
                                 LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_texture_create";
    const LnvGpuFormatInfo *info;
    LnvGpuTextureRec_ *rec;
    LnvGpuTextureDesc d;
    LnvGpuNative native = 0;
    void *payload = NULL;
    uint64_t id = 0;
    bool is_depth;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0;
    LNV_VERIFY_ARG(device != NULL && desc != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvGpuTextureDesc, debug_name)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    memset(&d, 0, sizeof(d));
    d.size = desc->size;
    d.format = desc->format;
    d.width = desc->width;
    d.height = desc->height;
    d.mip_levels = desc->mip_levels;
    d.sample_count = desc->sample_count;
    d.usage = desc->usage;
    d.debug_name = desc->debug_name;
    if (LNV_DESC_HAS(desc, LnvGpuTextureDesc, dimension)) d.dimension = desc->dimension;
    if (LNV_DESC_HAS(desc, LnvGpuTextureDesc, array_layers)) d.array_layers = desc->array_layers;
    info = lnv_gpu_format_info(d.format);
    if (info == NULL) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown format %u", fn, (unsigned)d.format);
    is_depth = lnv_gpu_format_is_depth_(d.format);
    if (d.width == 0 || d.height == 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: size %ux%u has a zero dimension", fn, (unsigned)d.width,
                             (unsigned)d.height);
    }
    if (d.width > device->caps.max_texture_2d || d.height > device->caps.max_texture_2d) {
        return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: size %ux%u exceeds the limit %u", fn, (unsigned)d.width,
                             (unsigned)d.height, (unsigned)device->caps.max_texture_2d);
    }
    switch (d.dimension) {
    case LNV_GPU_TEXTURE_DIMENSION_2D:
        if (d.array_layers > 1u) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: 2D textures must have array_layers 0 or 1 (got %u; use 2D_ARRAY)", fn,
                                 (unsigned)d.array_layers);
        }
        d.array_layers = 1u;
        break;
    case LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY:
        if (d.array_layers == 0) d.array_layers = 1u;
        if (d.array_layers > device->caps.max_texture_array_layers) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: array_layers %u exceeds the limit %u", fn,
                                 (unsigned)d.array_layers, (unsigned)device->caps.max_texture_array_layers);
        }
        break;
    case LNV_GPU_TEXTURE_DIMENSION_CUBE:
        if (d.width != d.height) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: CUBE texture must be square (got %ux%u)", fn,
                                 (unsigned)d.width, (unsigned)d.height);
        }
        if (d.array_layers == 0) d.array_layers = 6u;
        if (d.array_layers != 6u) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: CUBE texture must have array_layers 0 or 6 (got %u)", fn,
                                 (unsigned)d.array_layers);
        }
        break;
    case LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY:
        if (!(device->caps.features & LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: CUBE_ARRAY textures are not supported on this device", fn);
        }
        if (d.width != d.height) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: CUBE_ARRAY texture must be square (got %ux%u)", fn,
                                 (unsigned)d.width, (unsigned)d.height);
        }
        if (d.array_layers < 6u || (d.array_layers % 6u) != 0u) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: CUBE_ARRAY array_layers must be a non-zero multiple of 6 (got %u)", fn,
                                 (unsigned)d.array_layers);
        }
        if (d.array_layers > device->caps.max_texture_array_layers) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: array_layers %u exceeds the limit %u", fn,
                                 (unsigned)d.array_layers, (unsigned)device->caps.max_texture_array_layers);
        }
        break;
    default:
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown texture dimension %u", fn, (unsigned)d.dimension);
    }
    if (d.mip_levels == 0) d.mip_levels = 1;
    if (d.mip_levels > lnv_gpu_max_mips_(d.width, d.height)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %u mip levels is more than a %ux%u texture has", fn,
                             (unsigned)d.mip_levels, (unsigned)d.width, (unsigned)d.height);
    }
    if (d.sample_count == 0) d.sample_count = 1;
    if (!lnv_gpu_sample_count_ok_(d.sample_count)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: sample_count %u must be 1, 2, 4, or 8", fn,
                             (unsigned)d.sample_count);
    }
    if (d.usage == 0) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: usage is empty", fn);
    if (d.usage & ~(uint32_t)0x3Fu) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown usage bits 0x%x", fn, (unsigned)d.usage);
    }
    if (d.usage & LNV_GPU_TEXTURE_STORAGE) {
        if (!(device->caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: STORAGE textures require LNV_GPU_FEATURE_STORAGE_TEXTURES", fn);
        }
        if (d.dimension != LNV_GPU_TEXTURE_DIMENSION_2D && d.dimension != LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: STORAGE usage is only valid on 2D and 2D_ARRAY textures", fn);
        }
        if (d.usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: STORAGE cannot be combined with DEPTH_STENCIL", fn);
        }
    }
    if (is_depth && !(d.usage & LNV_GPU_TEXTURE_DEPTH_STENCIL)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: depth/stencil format %s requires DEPTH_STENCIL usage", fn,
                             info->name);
    }
    if (!is_depth && (d.usage & LNV_GPU_TEXTURE_DEPTH_STENCIL)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: DEPTH_STENCIL usage requires a depth/stencil format, not %s",
                             fn, info->name);
    }
    if ((d.usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) && (d.usage & LNV_GPU_TEXTURE_RENDER_TARGET)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: DEPTH_STENCIL cannot be combined with RENDER_TARGET", fn);
    }
    if (is_depth && initial != NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: depth/stencil textures do not accept initial CPU data", fn);
    }
    if (d.sample_count > 1u) {
        if (d.sample_count > device->caps.max_msaa_samples) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: sample_count %u exceeds device max_msaa_samples %u", fn,
                                 (unsigned)d.sample_count, (unsigned)device->caps.max_msaa_samples);
        }
        if (d.dimension != LNV_GPU_TEXTURE_DIMENSION_2D || d.mip_levels != 1u || initial != NULL) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: multisampled textures must be 2D with mip_levels == 1 and no initial data", fn);
        }
        if ((d.usage & ~(LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_DEPTH_STENCIL)) != 0u) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: multisampled textures only allow RENDER_TARGET or DEPTH_STENCIL usage", fn);
        }
    }
    if (d.dimension != LNV_GPU_TEXTURE_DIMENSION_2D &&
        (d.usage & (LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_DEPTH_STENCIL)) != 0u &&
        !(device->caps.features & LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: arrayed/cube render targets require TEXTURE_2D_ARRAY_RENDER_TARGET", fn);
    }
    if ((d.usage & LNV_GPU_TEXTURE_RENDER_TARGET) && !info->renderable) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %s cannot be a render target", fn, info->name);
    }
    {
        LnvGpuFormatFeatures ff = lnv_gpu_device_format_features(device, d.format);
        if ((d.usage & LNV_GPU_TEXTURE_SAMPLED) && !(ff & LNV_GPU_FORMAT_FEATURE_SAMPLED)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: %s cannot be sampled on this device", fn, info->name);
        }
        if ((d.usage & LNV_GPU_TEXTURE_RENDER_TARGET) && !(ff & LNV_GPU_FORMAT_FEATURE_RENDER_TARGET)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: %s cannot be a render target on this device", fn, info->name);
        }
        if ((d.usage & LNV_GPU_TEXTURE_DEPTH_STENCIL) && !(ff & LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: %s cannot be a depth/stencil attachment on this device", fn,
                                 info->name);
        }
        if ((d.usage & LNV_GPU_TEXTURE_STORAGE) && !(ff & LNV_GPU_FORMAT_FEATURE_STORAGE)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: %s does not support STORAGE usage on this device", fn,
                                 info->name);
        }
        if (d.sample_count > 1u && !(ff & LNV_GPU_FORMAT_FEATURE_MSAA)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: %s does not support MSAA on this device", fn, info->name);
        }
    }
    if (lnv_gpu_texture_bytes_overflow_(d.width, d.height, d.mip_levels, d.array_layers, info->bytes_per_pixel)) {
        return lnv_gpu_fail_(device, LNV_ERR_OVERFLOW, "%s: texture byte size overflows", fn);
    }
    if (initial != NULL) {
        uint64_t min_pitch = (uint64_t)d.width * info->bytes_per_pixel;
        uint32_t layer;
        for (layer = 0; layer < d.array_layers; ++layer) {
            if (initial[layer].data == NULL || (uint64_t)initial[layer].row_pitch < min_pitch) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                     "%s: initial[%u] needs a pointer and row_pitch >= %llu", fn, (unsigned)layer,
                                     (unsigned long long)min_pitch);
            }
            if (lnv_gpu_src_span_overflow_(d.height, min_pitch, initial[layer].row_pitch)) {
                return lnv_gpu_fail_(device, LNV_ERR_OVERFLOW,
                                     "%s: initial[%u] source byte span overflows pointer arithmetic", fn, (unsigned)layer);
            }
        }
    }

    r = lnv_handle_table_create(&device->textures, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    rec = (LnvGpuTextureRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuTextureDesc);
    d.debug_name = rec->name;
    lnv_gpu_backend_begin_(device);
    r = device->be->texture_create(device->be_self, &d, initial, &native);
    if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&device->textures, id);
        return lnv_gpu_backend_result_(device, r, fn);
    }
    rec->native = native;
    rec->desc = d;
    lnv_gpu_name_object_(device, LNV_GPU_OBJECT_TEXTURE, native, rec->name);
    out_texture->id = id;
    return LNV_OK;
}

LnvResult lnv_gpu_texture_adopt_(LnvGpuDevice *device, const LnvGpuTextureDesc *desc, LnvGpuNative native,
                                 LnvGpuTexture *out_texture)
{
    LnvGpuTextureRec_ *rec;
    LnvGpuTextureDesc d = *desc;
    void *payload = NULL;
    uint64_t id = 0;
    LnvResult r = lnv_handle_table_create(&device->textures, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "texture import: %s", lnv_result_description(r));
    rec = (LnvGpuTextureRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuTextureDesc);
    d.debug_name = rec->name;
    d.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    d.array_layers = 1u;
    rec->native = native;
    rec->desc = d;
    rec->flags = LNV_GPU_REC_IMPORTED;
    lnv_gpu_name_object_(device, LNV_GPU_OBJECT_TEXTURE, native, rec->name);
    out_texture->id = id;
    return LNV_OK;
}

void lnv_gpu_texture_destroy(LnvGpuDevice *device, LnvGpuTexture texture)
{
    LnvGpuTextureRec_ *rec;
    LnvGpuNative native;
    if (device == NULL || texture.id == 0) return;
    rec = lnv_gpu_texture_rec_(device, texture);
    if (rec == NULL || !lnv_gpu_destroy_allowed_(device, "lnv_gpu_texture_destroy")) return;
    if (rec->flags & LNV_GPU_REC_INTERNAL) {
        (void)lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_texture_destroy: swapchain images belong to their swapchain");
        return;
    }
    native = rec->native;
    (void)lnv_handle_table_release(&device->textures, texture.id);
    lnv_gpu_retire_(device, LNV_GPU_OBJECT_TEXTURE, native);
}

LnvResult lnv_gpu_texture_update(LnvGpuDevice *device, LnvGpuTexture texture, const LnvGpuTextureRegion *region,
                                 const void *data, uint32_t row_pitch)
{
    static const char fn[] = "lnv_gpu_texture_update";
    const LnvGpuFormatInfo *info;
    LnvGpuTextureRec_ *rec;
    LnvGpuTextureRegion reg;
    LnvGpuUploadChunk_ *chunk = NULL;
    uint64_t src_off = 0, row_bytes, pitch, total;
    uint32_t y;
    LnvGpuCmd c;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    rec = lnv_gpu_texture_rec_(device, texture);
    if (rec == NULL) return lnv_gpu_fail_(device, LNV_ERR_STALE_HANDLE, "%s: invalid texture handle", fn);
    if (!device->in_frame) return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: no open frame", fn);
    if (rec->desc.sample_count > 1u || lnv_gpu_format_is_depth_(rec->desc.format)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: depth/stencil and multisampled textures do not support CPU texture_update", fn);
    }
    if (!(rec->desc.usage & LNV_GPU_TEXTURE_COPY_DST)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: texture '%s' lacks COPY_DST usage", fn, rec->name);
    }
    if (lnv_gpu_resolve_region_(&rec->desc, region, &reg) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: region is outside texture '%s' or its mip levels", fn,
                             rec->name);
    }
    info = lnv_gpu_format_info(rec->desc.format);
    if (info == NULL) return lnv_gpu_fail_(device, LNV_ERR_INVALID_DATA, "%s: texture '%s' has no valid format", fn, rec->name);
    row_bytes = (uint64_t)reg.width * info->bytes_per_pixel;
    if (data == NULL || (uint64_t)row_pitch < row_bytes) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: data must be non-NULL and row_pitch >= %llu", fn,
                             (unsigned long long)row_bytes);
    }
    if (lnv_gpu_src_span_overflow_(reg.height, row_bytes, row_pitch)) {
        return lnv_gpu_fail_(device, LNV_ERR_OVERFLOW, "%s: source byte span overflows pointer arithmetic", fn);
    }
    pitch = (row_bytes + LNV_GPU_COPY_PITCH_ALIGNMENT - 1u) & ~(uint64_t)(LNV_GPU_COPY_PITCH_ALIGNMENT - 1u);
    total = pitch * reg.height;
    if (total > LNV_GPU_UPLOAD_MAX_ALLOC) return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: more than 256 MiB at once", fn);
    r = lnv_gpu_upload_alloc_(device, total, LNV_GPU_COPY_OFFSET_ALIGNMENT, &chunk, &src_off);
    if (r != LNV_OK) return r;
    for (y = 0; y < reg.height; ++y) {
        memcpy(chunk->cpu + src_off + (size_t)((uint64_t)y * pitch),
               (const unsigned char *)data + (size_t)((uint64_t)y * (uint64_t)row_pitch), (size_t)row_bytes);
    }
    memset(&c, 0, sizeof(c));
    c.type = LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE;
    c.u.copy_texture.buffer = chunk->native;
    c.u.copy_texture.buffer_offset = src_off;
    c.u.copy_texture.row_pitch = (uint32_t)pitch;
    c.u.copy_texture.texture = rec->native;
    c.u.copy_texture.format = rec->desc.format;
    c.u.copy_texture.region = reg;
    if (lnv_vec_push(&device->pending, &c) != LNV_OK) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    if (device->diag_upload_bytes != 0) lnv_diag_counter_add(device->ctx, device->diag_upload_bytes, total);
    return LNV_OK;
}

LnvResult lnv_gpu_texture_desc(const LnvGpuDevice *device, LnvGpuTexture texture, LnvGpuTextureDesc *out_desc)
{
    const LnvGpuTextureRec_ *rec;
    LNV_VERIFY_ARG(device != NULL && out_desc != NULL);
    memset(out_desc, 0, sizeof(*out_desc));
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD,
                             "lnv_gpu_texture_desc: called from a thread that does not own the device");
    }
    rec = lnv_gpu_texture_rec_(device, texture);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    *out_desc = rec->desc;
    return LNV_OK;
}

/* ==== Samplers ============================================================================================== */

LnvResult lnv_gpu_sampler_create(LnvGpuDevice *device, const LnvGpuSamplerDesc *desc, LnvGpuSampler *out_sampler)
{
    static const char fn[] = "lnv_gpu_sampler_create";
    LnvGpuSamplerRec_ *rec;
    LnvGpuSamplerDesc d;
    LnvGpuNative native = 0;
    void *payload = NULL;
    uint64_t id = 0;
    LnvResult r;
    LNV_VERIFY_ARG(out_sampler != NULL);
    out_sampler->id = 0;
    LNV_VERIFY_ARG(device != NULL && desc != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvGpuSamplerDesc, debug_name)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    memset(&d, 0, sizeof(d));
    d.size = desc->size;
    d.min_filter = desc->min_filter;
    d.mag_filter = desc->mag_filter;
    d.mip_filter = desc->mip_filter;
    d.address_u = desc->address_u;
    d.address_v = desc->address_v;
    d.address_w = desc->address_w;
    d.min_lod = desc->min_lod;
    d.max_lod = desc->max_lod;
    d.max_anisotropy = desc->max_anisotropy;
    d.debug_name = desc->debug_name;
    if (LNV_DESC_HAS(desc, LnvGpuSamplerDesc, compare)) d.compare = desc->compare;
    if (d.compare > LNV_GPU_COMPARE_ALWAYS) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown compare op %u", fn, (unsigned)d.compare);
    }
    if (d.min_filter > LNV_GPU_FILTER_LINEAR || d.mag_filter > LNV_GPU_FILTER_LINEAR || d.mip_filter > LNV_GPU_FILTER_LINEAR) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown filter", fn);
    }
    if (d.address_u > LNV_GPU_ADDRESS_MIRROR_REPEAT || d.address_v > LNV_GPU_ADDRESS_MIRROR_REPEAT ||
        d.address_w > LNV_GPU_ADDRESS_MIRROR_REPEAT) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown address mode", fn);
    }
    if (!lnv_gpu_finite_(d.min_lod) || !lnv_gpu_finite_(d.max_lod) || d.min_lod < 0.0f || d.max_lod < d.min_lod) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: need 0 <= min_lod <= max_lod (finite)", fn);
    }
    if (d.min_lod == 0.0f && d.max_lod == 0.0f) d.max_lod = LNV_GPU_LOD_UNLIMITED;
    if (d.max_anisotropy == 0) d.max_anisotropy = 1;
    if (d.max_anisotropy > 16u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: max_anisotropy %u exceeds 16", fn, (unsigned)d.max_anisotropy);
    }
    if (d.max_anisotropy > 1u && (d.min_filter != LNV_GPU_FILTER_LINEAR || d.mag_filter != LNV_GPU_FILTER_LINEAR ||
                                  d.mip_filter != LNV_GPU_FILTER_LINEAR)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: anisotropic filtering needs LINEAR min, mag and mip filters", fn);
    }
    /* RFC-0022 B-09: silently clamp to device max_anisotropy (1 when ANISOTROPY feature is absent). */
    {
        uint32_t max_aniso = (device->caps.features & LNV_GPU_FEATURE_ANISOTROPY) ? device->caps.max_anisotropy : 1u;
        if (max_aniso < 1u) max_aniso = 1u;
        if (d.max_anisotropy > max_aniso) d.max_anisotropy = max_aniso;
    }
    r = lnv_handle_table_create(&device->samplers, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    rec = (LnvGpuSamplerRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuSamplerDesc);
    d.debug_name = rec->name;
    lnv_gpu_backend_begin_(device);
    r = device->be->sampler_create(device->be_self, &d, &native);
    if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&device->samplers, id);
        return lnv_gpu_backend_result_(device, r, fn);
    }
    rec->native = native;
    rec->desc = d;
    rec->desc.debug_name = NULL;   /* the record can move; the name lives in rec->name */
    lnv_gpu_name_object_(device, LNV_GPU_OBJECT_SAMPLER, native, rec->name);
    out_sampler->id = id;
    return LNV_OK;
}

void lnv_gpu_sampler_destroy(LnvGpuDevice *device, LnvGpuSampler sampler)
{
    LnvGpuSamplerRec_ *rec;
    LnvGpuNative native;
    if (device == NULL || sampler.id == 0) return;
    rec = lnv_gpu_sampler_rec_(device, sampler);
    if (rec == NULL || !lnv_gpu_destroy_allowed_(device, "lnv_gpu_sampler_destroy")) return;
    native = rec->native;
    (void)lnv_handle_table_release(&device->samplers, sampler.id);
    lnv_gpu_retire_(device, LNV_GPU_OBJECT_SAMPLER, native);
}

/* ==== Shaders ================================================================================================ */

/* Copy of a validated descriptor's code, entry point and bindings (one reference). */
static LnvGpuShaderCode_ *lnv_gpu_shader_code_new_(LnvGpuDevice *dev, const LnvGpuShaderDesc *d)
{
    LnvGpuShaderCode_ *c = (LnvGpuShaderCode_ *)lnv_alloc(dev->allocator, sizeof(LnvGpuShaderCode_), LNV_ALIGNOF(LnvGpuShaderCode_));
    size_t n = 0;
    if (c == NULL) return NULL;
    memset(c, 0, sizeof(*c));
    c->code = (unsigned char *)lnv_alloc(dev->allocator, d->code_size, 16);
    if (c->code == NULL) {
        lnv_free(dev->allocator, c, sizeof(LnvGpuShaderCode_), LNV_ALIGNOF(LnvGpuShaderCode_));
        return NULL;
    }
    memcpy(c->code, d->code, d->code_size);
    c->refs = 1;
    c->stage = d->stage;
    c->format = d->format;
    c->code_size = d->code_size;
    while (n < sizeof(c->entry) - 1u && d->entry_point[n] != '\0') ++n;   /* validated: 1..255 bytes */
    memcpy(c->entry, d->entry_point, n);
    c->binding_count = d->binding_count;
    if (d->binding_count != 0) memcpy(c->bindings, d->bindings, d->binding_count * sizeof(LnvGpuBindingDecl));
    c->workgroup_size[0] = d->workgroup_size[0];
    c->workgroup_size[1] = d->workgroup_size[1];
    c->workgroup_size[2] = d->workgroup_size[2];
    c->flags = d->flags;
    return c;
}

void lnv_gpu_shader_code_release_(LnvGpuDevice *dev, LnvGpuShaderCode_ *code)
{
    if (code == NULL || --code->refs != 0) return;
    lnv_free(dev->allocator, code->code, code->code_size, 16);
    lnv_free(dev->allocator, code, sizeof(LnvGpuShaderCode_), LNV_ALIGNOF(LnvGpuShaderCode_));
}

static const char *lnv_gpu_shader_format_name_(LnvGpuShaderFormat f)
{
    static const char *const names[LNV_GPU_SHADER_FORMAT_COUNT_] = {
        "none", "DXBC", "SPIR-V", "MSL", "DXIL", "metallib", "GLSL ES 300", "GLSL 330",
    };
    return f < LNV_GPU_SHADER_FORMAT_COUNT_ ? names[f] : "unknown";
}

static const char *lnv_gpu_binding_kind_text_(uint32_t kind)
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

static bool lnv_gpu_is_uav_binding_(LnvGpuBindingKind kind)
{
    return kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW || kind == LNV_GPU_BINDING_STORAGE_TEXTURE ||
           kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY;
}

static uint32_t lnv_gpu_slot_class_(LnvGpuBindingKind kind)
{
    if (lnv_gpu_is_texture_binding_(kind) || kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO) return LNV_GPU_BINDING_TEXTURE;
    if (lnv_gpu_is_uav_binding_(kind)) return LNV_GPU_BINDING_STORAGE_BUFFER_RW;
    return kind;
}

static bool lnv_gpu_shader_magic_ok_(LnvGpuShaderFormat format, const unsigned char *code, size_t size)
{
    switch (format) {
    case LNV_GPU_SHADER_SPIRV: {
        uint32_t magic;
        if (size < 20u || (size & 3u) != 0) return false;
        memcpy(&magic, code, 4);
        return magic == 0x07230203u;
    }
    case LNV_GPU_SHADER_DXBC:
    case LNV_GPU_SHADER_DXIL: return size >= 32u && memcmp(code, "DXBC", 4) == 0;
    case LNV_GPU_SHADER_METALLIB: return size >= 16u && memcmp(code, "MTLB", 4) == 0;
    case LNV_GPU_SHADER_MSL: return true;
    case LNV_GPU_SHADER_GLSL_ES3:
    case LNV_GPU_SHADER_GLSL_330: return size >= 12u && memcmp(code, "#version ", 9) == 0;
    default: return false;
    }
}

LnvResult lnv_gpu_shader_create(LnvGpuDevice *device, const LnvGpuShaderDesc *desc, LnvGpuShader *out_shader)
{
    static const char fn[] = "lnv_gpu_shader_create";
    LnvGpuShaderRec_ *rec;
    LnvGpuShaderCode_ *code;
    LnvGpuShaderDesc d;
    LnvGpuNative native = 0;
    void *payload = NULL;
    uint64_t id = 0;
    uint32_t i, j;
    LnvResult r;
    LNV_VERIFY_ARG(out_shader != NULL);
    out_shader->id = 0;
    LNV_VERIFY_ARG(device != NULL && desc != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvGpuShaderDesc, debug_name)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    memset(&d, 0, sizeof(d));
    d.size = desc->size;
    d.stage = desc->stage;
    d.format = desc->format;
    d.code = desc->code;
    d.code_size = desc->code_size;
    d.entry_point = desc->entry_point;
    d.bindings = desc->bindings;
    d.binding_count = desc->binding_count;
    d.debug_name = desc->debug_name;
    if (LNV_DESC_HAS(desc, LnvGpuShaderDesc, workgroup_size)) {
        d.workgroup_size[0] = desc->workgroup_size[0];
        d.workgroup_size[1] = desc->workgroup_size[1];
        d.workgroup_size[2] = desc->workgroup_size[2];
    }
    if (LNV_DESC_HAS(desc, LnvGpuShaderDesc, flags)) d.flags = desc->flags;
    if (d.flags & ~(uint32_t)LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown shader flags 0x%x", fn, (unsigned)d.flags);
    }
    if (d.stage != LNV_GPU_STAGE_VERTEX && d.stage != LNV_GPU_STAGE_FRAGMENT && d.stage != LNV_GPU_STAGE_COMPUTE) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: stage must be VERTEX, FRAGMENT, or COMPUTE", fn);
    }
    if (d.stage == LNV_GPU_STAGE_COMPUTE) {
        uint64_t xy = 0, inv = 0;
        if (!(device->caps.features & LNV_GPU_FEATURE_COMPUTE)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: compute shaders require LNV_GPU_FEATURE_COMPUTE", fn);
        }
        if (!LNV_DESC_HAS(desc, LnvGpuShaderDesc, workgroup_size) || d.workgroup_size[0] == 0u ||
            d.workgroup_size[1] == 0u || d.workgroup_size[2] == 0u) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: compute shader requires non-zero workgroup_size[3] (from [numthreads])", fn);
        }
        if (d.workgroup_size[0] > device->caps.max_compute_workgroup_size[0] ||
            d.workgroup_size[1] > device->caps.max_compute_workgroup_size[1] ||
            d.workgroup_size[2] > device->caps.max_compute_workgroup_size[2] ||
            lnv_mul_overflow_u64(d.workgroup_size[0], d.workgroup_size[1], &xy) ||
            lnv_mul_overflow_u64(xy, d.workgroup_size[2], &inv) ||
            inv > (uint64_t)device->caps.max_compute_workgroup_invocations) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED,
                                 "%s: compute workgroup_size (%u, %u, %u) exceeds device limits (%u, %u, %u; max %u)", fn,
                                 (unsigned)d.workgroup_size[0], (unsigned)d.workgroup_size[1], (unsigned)d.workgroup_size[2],
                                 (unsigned)device->caps.max_compute_workgroup_size[0],
                                 (unsigned)device->caps.max_compute_workgroup_size[1],
                                 (unsigned)device->caps.max_compute_workgroup_size[2],
                                 (unsigned)device->caps.max_compute_workgroup_invocations);
        }
    } else if (d.workgroup_size[0] != 0u || d.workgroup_size[1] != 0u || d.workgroup_size[2] != 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: non-compute shader must have workgroup_size == {0, 0, 0}", fn);
    }
    if (d.format != device->caps.shader_format) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: this %s device takes %s bytecode, not %s", fn,
                             lnv_gpu_backend_name(device->caps.backend), lnv_gpu_shader_format_name_(device->caps.shader_format),
                             lnv_gpu_shader_format_name_(d.format));
    }
    if (d.code == NULL || d.code_size == 0) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: no code", fn);
    if (d.code_size > LNV_GPU_MAX_SHADER_CODE_SIZE) {
        return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: code larger than 16 MiB", fn);
    }
    if (!lnv_gpu_shader_magic_ok_(d.format, (const unsigned char *)d.code, d.code_size)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_DATA, "%s: the code is not %s bytecode (bad header)", fn,
                             lnv_gpu_shader_format_name_(d.format));
    }
    if (d.entry_point != NULL) {
        size_t n = 0;
        while (n < 256u && d.entry_point[n] != '\0') ++n;
        if (n == 0 || n >= 256u) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: entry_point must be 1..255 bytes", fn);
    }
    if (d.binding_count > LNV_GPU_MAX_SHADER_BINDINGS || (d.binding_count != 0 && d.bindings == NULL)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding_count %u (max %u) without bindings array", fn,
                             (unsigned)d.binding_count, (unsigned)LNV_GPU_MAX_SHADER_BINDINGS);
    }
    {
        uint32_t n_ubo = 0u, n_tex = 0u, n_smp = 0u, n_sbuf = 0u, n_stex = 0u;
        for (i = 0; i < d.binding_count; ++i) {
            const LnvGpuBindingDecl *b = &d.bindings[i];
            if (b->group >= LNV_GPU_MAX_BIND_GROUPS || b->binding >= LNV_GPU_MAX_BINDINGS_PER_GROUP) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) is outside %u groups x %u bindings", fn,
                                     (unsigned)b->group, (unsigned)b->binding, (unsigned)LNV_GPU_MAX_BIND_GROUPS,
                                     (unsigned)LNV_GPU_MAX_BINDINGS_PER_GROUP);
            }
            if (b->kind < LNV_GPU_BINDING_UNIFORM_BUFFER || b->kind > LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) has an unknown kind", fn,
                                     (unsigned)b->group, (unsigned)b->binding);
            }
            if (lnv_gpu_is_uav_binding_(b->kind) && d.stage != LNV_GPU_STAGE_COMPUTE) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                     "%s: binding (%u, %u) (%s) is only valid in compute shaders", fn,
                                     (unsigned)b->group, (unsigned)b->binding, lnv_gpu_binding_kind_text_(b->kind));
            }
            if (b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO || b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW) {
                if (!(device->caps.features & LNV_GPU_FEATURE_STORAGE_BUFFERS)) {
                    return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                         "%s: binding (%u, %u) requires LNV_GPU_FEATURE_STORAGE_BUFFERS", fn,
                                         (unsigned)b->group, (unsigned)b->binding);
                }
                if (b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO && d.stage == LNV_GPU_STAGE_VERTEX &&
                    !(device->caps.features & LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS)) {
                    return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                         "%s: vertex binding (%u, %u) requires LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS", fn,
                                         (unsigned)b->group, (unsigned)b->binding);
                }
            }
            if (b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE || b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
                if (!(device->caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES)) {
                    return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                         "%s: binding (%u, %u) requires LNV_GPU_FEATURE_STORAGE_TEXTURES", fn,
                                         (unsigned)b->group, (unsigned)b->binding);
                }
                if (!(d.flags & LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY)) {
                    return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                         "%s: binding (%u, %u) (%s) requires LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY (RFC-0022 Rev-OQ-3)",
                                         fn, (unsigned)b->group, (unsigned)b->binding,
                                         lnv_gpu_binding_kind_text_(b->kind));
                }
            }
            if (b->min_size > LNV_GPU_MAX_UNIFORM_SIZE) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) min_size exceeds 64 KiB", fn,
                                     (unsigned)b->group, (unsigned)b->binding);
            }
            if (b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER && b->min_size > device->caps.max_uniform_block_size) {
                return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED,
                                     "%s: binding (%u, %u) min_size %u exceeds device max_uniform_block_size %u", fn,
                                     (unsigned)b->group, (unsigned)b->binding, (unsigned)b->min_size,
                                     (unsigned)device->caps.max_uniform_block_size);
            }
            {
                uint32_t limit = b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER ? LNV_GPU_MAX_UNIFORM_SLOTS
                               : (lnv_gpu_is_texture_binding_(b->kind) || b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO)
                                   ? LNV_GPU_MAX_TEXTURE_SLOTS
                               : lnv_gpu_is_uav_binding_(b->kind) ? LNV_GPU_MAX_STORAGE_SLOTS
                                                                  : LNV_GPU_MAX_SAMPLER_SLOTS;
                if (b->slot >= limit) {
                    return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) uses slot %u; %ss have %u slots", fn,
                                         (unsigned)b->group, (unsigned)b->binding, (unsigned)b->slot,
                                         lnv_gpu_binding_kind_text_(b->kind), (unsigned)limit);
                }
            }
            if (b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER) n_ubo++;
            else if (lnv_gpu_is_texture_binding_(b->kind)) n_tex++;
            else if (b->kind == LNV_GPU_BINDING_SAMPLER) n_smp++;
            else if (b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RO || b->kind == LNV_GPU_BINDING_STORAGE_BUFFER_RW) n_sbuf++;
            else if (b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE || b->kind == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) n_stex++;
            for (j = 0; j < i; ++j) {
                if (d.bindings[j].group == b->group && d.bindings[j].binding == b->binding) {
                    return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) is declared twice", fn,
                                         (unsigned)b->group, (unsigned)b->binding);
                }
                if (lnv_gpu_slot_class_(d.bindings[j].kind) == lnv_gpu_slot_class_(b->kind) && d.bindings[j].slot == b->slot) {
                    return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: bindings (%u, %u) and (%u, %u) both use %s slot %u", fn,
                                         (unsigned)d.bindings[j].group, (unsigned)d.bindings[j].binding, (unsigned)b->group,
                                         (unsigned)b->binding, lnv_gpu_binding_kind_text_(lnv_gpu_slot_class_(b->kind)),
                                         (unsigned)b->slot);
                }
            }
        }
        if (n_ubo > device->caps.max_uniform_blocks_per_stage) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED,
                                 "%s: shader declares %u uniform blocks, exceeding device limit %u", fn,
                                 (unsigned)n_ubo, (unsigned)device->caps.max_uniform_blocks_per_stage);
        }
        if (n_tex > device->caps.max_sampled_textures_per_stage) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED,
                                 "%s: shader declares %u sampled textures, exceeding device limit %u", fn,
                                 (unsigned)n_tex, (unsigned)device->caps.max_sampled_textures_per_stage);
        }
        if (n_smp > device->caps.max_samplers_per_stage) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED,
                                 "%s: shader declares %u samplers, exceeding device limit %u", fn,
                                 (unsigned)n_smp, (unsigned)device->caps.max_samplers_per_stage);
        }
        if (n_sbuf > device->caps.max_storage_buffers_per_stage) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED,
                                 "%s: shader declares %u storage buffers, exceeding device limit %u", fn,
                                 (unsigned)n_sbuf, (unsigned)device->caps.max_storage_buffers_per_stage);
        }
        if (n_stex > device->caps.max_storage_textures_per_stage) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED,
                                 "%s: shader declares %u storage textures, exceeding device limit %u", fn,
                                 (unsigned)n_stex, (unsigned)device->caps.max_storage_textures_per_stage);
        }
    }
    if (d.entry_point == NULL) d.entry_point = "main";
    code = lnv_gpu_shader_code_new_(device, &d);   /* kept to recreate the shader after device loss */
    if (code == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    r = lnv_handle_table_create(&device->shaders, &id, &payload);
    if (r != LNV_OK) {
        lnv_gpu_shader_code_release_(device, code);
        return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    }
    rec = (LnvGpuShaderRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuShaderDesc);
    d.debug_name = rec->name;
    lnv_gpu_backend_begin_(device);
    r = device->be->shader_create(device->be_self, &d, &native);
    if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&device->shaders, id);
        lnv_gpu_shader_code_release_(device, code);
        return lnv_gpu_backend_result_(device, r, fn);
    }
    rec->native = native;
    rec->code = code;
    rec->stage = d.stage;
    rec->binding_count = d.binding_count;
    rec->workgroup_size[0] = d.workgroup_size[0];
    rec->workgroup_size[1] = d.workgroup_size[1];
    rec->workgroup_size[2] = d.workgroup_size[2];
    rec->flags = d.flags;
    if (d.binding_count != 0) memcpy(rec->bindings, d.bindings, d.binding_count * sizeof(LnvGpuBindingDecl));
    lnv_gpu_name_object_(device, LNV_GPU_OBJECT_SHADER, native, rec->name);
    out_shader->id = id;
    return LNV_OK;
}

void lnv_gpu_shader_destroy(LnvGpuDevice *device, LnvGpuShader shader)
{
    LnvGpuShaderRec_ *rec;
    LnvGpuNative native;
    if (device == NULL || shader.id == 0) return;
    rec = lnv_gpu_shader_rec_(device, shader);
    if (rec == NULL || !lnv_gpu_destroy_allowed_(device, "lnv_gpu_shader_destroy")) return;
    native = rec->native;
    lnv_gpu_shader_code_release_(device, rec->code);
    (void)lnv_handle_table_release(&device->shaders, shader.id);
    lnv_gpu_retire_(device, LNV_GPU_OBJECT_SHADER, native);
}

/* ==== Pipelines ============================================================================================= */

static LnvResult lnv_gpu_merge_layout_(LnvGpuDevice *dev, LnvGpuLayout_ *layout, const LnvGpuShaderRec_ *s, const char *stage)
{
    uint32_t i;
    for (i = 0; i < s->binding_count; ++i) {
        const LnvGpuBindingDecl *b = &s->bindings[i];
        uint8_t *k = &layout->kind[b->group][b->binding];
        if (*k != 0 && *k != (uint8_t)b->kind) {
            return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_gpu_pipeline_create: binding (%u, %u) is a %s in the %s shader but a %s in the other",
                                 (unsigned)b->group, (unsigned)b->binding, lnv_gpu_binding_kind_text_(b->kind), stage,
                                 lnv_gpu_binding_kind_text_(*k));
        }
        *k = (uint8_t)b->kind;
        if (b->min_size > layout->min_size[b->group][b->binding]) layout->min_size[b->group][b->binding] = b->min_size;
    }
    return LNV_OK;
}

static uint32_t lnv_gpu_norm_write_mask_(uint32_t mask)
{
    if (mask == 0u) return LNV_GPU_WRITE_R | LNV_GPU_WRITE_G | LNV_GPU_WRITE_B | LNV_GPU_WRITE_A;
    return mask;
}

static bool lnv_gpu_blend_equal_(const LnvGpuColorTarget *a, const LnvGpuColorTarget *b)
{
    if (lnv_gpu_norm_write_mask_(a->write_mask) != lnv_gpu_norm_write_mask_(b->write_mask)) return false;
    if (a->blend.enabled != b->blend.enabled) return false;
    if (!a->blend.enabled) return true;
    return a->blend.src_color == b->blend.src_color && a->blend.dst_color == b->blend.dst_color &&
           a->blend.color_op == b->blend.color_op && a->blend.src_alpha == b->blend.src_alpha &&
           a->blend.dst_alpha == b->blend.dst_alpha && a->blend.alpha_op == b->blend.alpha_op;
}

static LnvResult lnv_gpu_check_blend_(LnvGpuDevice *dev, uint32_t i, const LnvGpuColorTarget *t)
{
    static const char fn[] = "lnv_gpu_pipeline_create";
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(t->format);
    LnvGpuFormatFeatures ff;
    if (info == NULL || !info->renderable) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: color target %u has format %s, which is not renderable", fn,
                             (unsigned)i, lnv_gpu_format_name_(t->format));
    }
    ff = lnv_gpu_device_format_features(dev, t->format);
    if (!(ff & LNV_GPU_FORMAT_FEATURE_RENDER_TARGET)) {
        return lnv_gpu_fail_(dev, LNV_ERR_UNSUPPORTED, "%s: color target %u format %s is not renderable on this device", fn,
                             (unsigned)i, info->name);
    }
    if ((t->write_mask & ~(uint32_t)0x1Fu) != 0 ||
        ((t->write_mask & LNV_GPU_WRITE_NONE) && (t->write_mask & ~LNV_GPU_WRITE_NONE) != 0)) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: color target %u has an invalid write_mask 0x%x", fn,
                             (unsigned)i, (unsigned)t->write_mask);
    }
    if (!t->blend.enabled) return LNV_OK;
    if (!info->blendable) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: color target %u enables blending but %s is not blendable", fn,
                             (unsigned)i, info->name);
    }
    if (!(ff & LNV_GPU_FORMAT_FEATURE_BLENDABLE)) {
        return lnv_gpu_fail_(dev, LNV_ERR_UNSUPPORTED, "%s: color target %u enables blending but %s is not blendable on this device", fn,
                             (unsigned)i, info->name);
    }
    if (t->blend.src_color >= LNV_GPU_BLEND_FACTOR_COUNT_ || t->blend.dst_color >= LNV_GPU_BLEND_FACTOR_COUNT_ ||
        t->blend.src_alpha >= LNV_GPU_BLEND_FACTOR_COUNT_ || t->blend.dst_alpha >= LNV_GPU_BLEND_FACTOR_COUNT_ ||
        t->blend.color_op > LNV_GPU_BLEND_OP_MAX || t->blend.alpha_op > LNV_GPU_BLEND_OP_MAX) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: color target %u has an unknown blend factor or operation", fn,
                             (unsigned)i);
    }
    return LNV_OK;
}

static LnvResult lnv_gpu_check_stencil_face_(LnvGpuDevice *dev, LnvGpuStencilFaceState *f)
{
    if (f->compare == LNV_GPU_COMPARE_NONE) f->compare = LNV_GPU_COMPARE_ALWAYS;
    if (f->compare > LNV_GPU_COMPARE_ALWAYS || f->fail_op > LNV_GPU_STENCIL_DECR_WRAP ||
        f->depth_fail_op > LNV_GPU_STENCIL_DECR_WRAP || f->pass_op > LNV_GPU_STENCIL_DECR_WRAP) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_pipeline_create: unknown stencil compare or op");
    }
    return LNV_OK;
}

LnvResult lnv_gpu_pipeline_create(LnvGpuDevice *device, const LnvGpuPipelineDesc *desc, LnvGpuPipeline *out_pipeline)
{
    static const char fn[] = "lnv_gpu_pipeline_create";
    const LnvGpuShaderRec_ *vs, *fs = NULL;
    LnvGpuPipelineRec_ *rec;
    LnvGpuLayout_ layout;
    LnvGpuPipelineDesc d;
    LnvGpuDepthStencilState ds_norm;
    bool has_depth = false;
    LnvGpuNative native = 0;
    void *payload = NULL;
    uint64_t id = 0;
    uint32_t i, j, used_locations = 0;
    LnvResult r;
    LNV_VERIFY_ARG(out_pipeline != NULL);
    out_pipeline->id = 0;
    LNV_VERIFY_ARG(device != NULL && desc != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvGpuPipelineDesc, debug_name)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    memset(&d, 0, sizeof(d));
    d.size = desc->size;
    d.vertex_shader = desc->vertex_shader;
    d.fragment_shader = desc->fragment_shader;
    d.vertex_buffers = desc->vertex_buffers;
    d.vertex_buffer_count = desc->vertex_buffer_count;
    d.attributes = desc->attributes;
    d.attribute_count = desc->attribute_count;
    d.topology = desc->topology;
    d.cull_mode = desc->cull_mode;
    d.front_face = desc->front_face;
    d.color_targets = desc->color_targets;
    d.color_target_count = desc->color_target_count;
    d.sample_count = desc->sample_count;
    d.debug_name = desc->debug_name;
    if (LNV_DESC_HAS(desc, LnvGpuPipelineDesc, depth_stencil)) d.depth_stencil = desc->depth_stencil;
    memset(&ds_norm, 0, sizeof(ds_norm));
    if (d.depth_stencil != NULL && d.depth_stencil->format != LNV_GPU_FORMAT_UNDEFINED) {
        LnvGpuFormatFeatures dff;
        ds_norm = *d.depth_stencil;
        has_depth = true;
        if (!lnv_gpu_format_is_depth_(ds_norm.format)) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: depth_stencil format %s is not a depth/stencil format",
                                 fn, lnv_gpu_format_name_(ds_norm.format));
        }
        dff = lnv_gpu_device_format_features(device, ds_norm.format);
        if (!(dff & LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: depth_stencil format %s is not supported on this device", fn,
                                 lnv_gpu_format_name_(ds_norm.format));
        }
        if (ds_norm.depth_compare == LNV_GPU_COMPARE_NONE) ds_norm.depth_compare = LNV_GPU_COMPARE_LESS;
        if (ds_norm.depth_compare > LNV_GPU_COMPARE_ALWAYS) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown depth_compare %u", fn,
                                 (unsigned)ds_norm.depth_compare);
        }
        if (ds_norm.stencil_test) {
            if (!lnv_gpu_format_has_stencil_(ds_norm.format)) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                     "%s: stencil_test is not valid with depth-only format %s", fn,
                                     lnv_gpu_format_name_(ds_norm.format));
            }
            r = lnv_gpu_check_stencil_face_(device, &ds_norm.stencil_front);
            if (r == LNV_OK) r = lnv_gpu_check_stencil_face_(device, &ds_norm.stencil_back);
            if (r != LNV_OK) return r;
        }
        if (!lnv_gpu_finite_(ds_norm.depth_bias_slope_scale) || !lnv_gpu_finite_(ds_norm.depth_bias_clamp)) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: depth_bias_slope_scale/clamp must be finite", fn);
        }
        if (!(device->caps.features & LNV_GPU_FEATURE_DEPTH_BIAS_CLAMP)) {
            ds_norm.depth_bias_clamp = 0.0f; /* RFC-0022 Rev-OQ-2 */
        }
        d.depth_stencil = &ds_norm;
    } else {
        d.depth_stencil = NULL;
    }

    vs = lnv_gpu_shader_rec_(device, d.vertex_shader);
    if (vs == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_STALE_HANDLE, "%s: the vertex shader handle is invalid", fn);
    }
    if (vs->stage != LNV_GPU_STAGE_VERTEX) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: vertex_shader has the wrong stage", fn);
    }
    if (d.fragment_shader.id != 0) {
        fs = lnv_gpu_shader_rec_(device, d.fragment_shader);
        if (fs == NULL) {
            return lnv_gpu_fail_(device, LNV_ERR_STALE_HANDLE, "%s: the fragment shader handle is invalid", fn);
        }
        if (fs->stage != LNV_GPU_STAGE_FRAGMENT) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: fragment_shader has the wrong stage", fn);
        }
    } else if (!(d.color_target_count == 0u && has_depth)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: fragment_shader may be omitted only for depth-only pipelines (color_target_count == 0)", fn);
    }
    if (d.vertex_buffer_count > LNV_GPU_MAX_VERTEX_BUFFERS || (d.vertex_buffer_count != 0 && d.vertex_buffers == NULL)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: vertex_buffer_count %u (max %u) without array", fn,
                             (unsigned)d.vertex_buffer_count, (unsigned)LNV_GPU_MAX_VERTEX_BUFFERS);
    }
    for (i = 0; i < d.vertex_buffer_count; ++i) {
        const LnvGpuVertexBufferLayout *vb = &d.vertex_buffers[i];
        if ((vb->stride & 3u) != 0 || vb->stride > LNV_GPU_MAX_VERTEX_STRIDE || vb->step > LNV_GPU_STEP_INSTANCE) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: vertex buffer %u: stride must be a multiple of 4 up to %u and step VERTEX or INSTANCE", fn,
                                 (unsigned)i, (unsigned)LNV_GPU_MAX_VERTEX_STRIDE);
        }
    }
    if (d.attribute_count > LNV_GPU_MAX_VERTEX_ATTRIBUTES || (d.attribute_count != 0 && d.attributes == NULL)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: attribute_count %u (max %u) without array", fn,
                             (unsigned)d.attribute_count, (unsigned)LNV_GPU_MAX_VERTEX_ATTRIBUTES);
    }
    for (i = 0; i < d.attribute_count; ++i) {
        const LnvGpuVertexAttribute *at = &d.attributes[i];
        uint32_t sz = lnv_gpu_vertex_format_size(at->format);
        if (sz == 0) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: attribute %u has an unknown format", fn, (unsigned)i);
        if (at->buffer >= d.vertex_buffer_count) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: attribute %u reads vertex buffer %u, but only %u are declared",
                                 fn, (unsigned)i, (unsigned)at->buffer, (unsigned)d.vertex_buffer_count);
        }
        if ((at->offset & 3u) != 0 || at->offset > d.vertex_buffers[at->buffer].stride ||
            sz > d.vertex_buffers[at->buffer].stride - at->offset) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: attribute %u (offset %u, %u bytes) does not fit in the stride %u of vertex buffer %u", fn,
                                 (unsigned)i, (unsigned)at->offset, (unsigned)sz,
                                 (unsigned)d.vertex_buffers[at->buffer].stride, (unsigned)at->buffer);
        }
        if (at->location >= 16u || (used_locations & (1u << at->location))) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: attribute %u: location %u is out of range or used twice",
                                 fn, (unsigned)i, (unsigned)at->location);
        }
        used_locations |= 1u << at->location;
    }
    if (d.topology > LNV_GPU_TOPOLOGY_POINT_LIST || d.cull_mode > LNV_GPU_CULL_BACK || d.front_face > LNV_GPU_FRONT_CW) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown topology, cull mode or front face", fn);
    }
    if (d.color_target_count > LNV_GPU_MAX_COLOR_TARGETS || (d.color_target_count == 0 && !has_depth) ||
        (d.color_target_count != 0 && d.color_targets == NULL)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: color_target_count must be 1..%u (or 0 with depth_stencil)", fn,
                             (unsigned)LNV_GPU_MAX_COLOR_TARGETS);
    }
    for (i = 0; i < d.color_target_count; ++i) {
        r = lnv_gpu_check_blend_(device, i, &d.color_targets[i]);
        if (r != LNV_OK) return r;
    }
    if (d.color_target_count > 1u && !(device->caps.features & LNV_GPU_FEATURE_INDEPENDENT_BLEND)) {
        for (i = 1u; i < d.color_target_count; ++i) {
            if (!lnv_gpu_blend_equal_(&d.color_targets[0], &d.color_targets[i])) {
                return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                                     "%s: color target %u blend/write_mask differs from target 0 but device lacks INDEPENDENT_BLEND",
                                     fn, (unsigned)i);
            }
        }
    }
    if (d.sample_count == 0) d.sample_count = 1;
    if (!lnv_gpu_sample_count_ok_(d.sample_count)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: sample_count %u must be 1, 2, 4, or 8", fn,
                             (unsigned)d.sample_count);
    }
    if (d.sample_count > 1u) {
        if (d.sample_count > device->caps.max_msaa_samples) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: sample_count %u exceeds device max_msaa_samples %u", fn,
                                 (unsigned)d.sample_count, (unsigned)device->caps.max_msaa_samples);
        }
        for (i = 0; i < d.color_target_count; ++i) {
            if (!(lnv_gpu_device_format_features(device, d.color_targets[i].format) & LNV_GPU_FORMAT_FEATURE_MSAA)) {
                return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: color target %u format %s does not support MSAA", fn,
                                     (unsigned)i, lnv_gpu_format_name_(d.color_targets[i].format));
            }
        }
        if (has_depth && !(lnv_gpu_device_format_features(device, ds_norm.format) & LNV_GPU_FORMAT_FEATURE_MSAA)) {
            return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: depth_stencil format %s does not support MSAA", fn,
                                 lnv_gpu_format_name_(ds_norm.format));
        }
    }
    memset(&layout, 0, sizeof(layout));
    r = lnv_gpu_merge_layout_(device, &layout, vs, "vertex");
    if (r == LNV_OK && fs != NULL) r = lnv_gpu_merge_layout_(device, &layout, fs, "fragment");
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&device->pipelines, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    rec = (LnvGpuPipelineRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuPipelineDesc);
    d.debug_name = rec->name;
    lnv_gpu_backend_begin_(device);
    device->pipeline_made = true;
    r = device->be->pipeline_create(device->be_self, &d, vs->native, fs != NULL ? fs->native : 0, &native);
    if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&device->pipelines, id);
        return lnv_gpu_backend_result_(device, r, fn);
    }
    rec->native = native;
    rec->color_count = d.color_target_count;
    for (j = 0; j < d.color_target_count; ++j) {
        rec->color_formats[j] = d.color_targets[j].format;
        rec->color_targets[j] = d.color_targets[j];
    }
    rec->vertex_buffer_count = d.vertex_buffer_count;
    for (j = 0; j < d.vertex_buffer_count; ++j) rec->vertex_buffers[j] = d.vertex_buffers[j];
    rec->attribute_count = d.attribute_count;
    for (j = 0; j < d.attribute_count; ++j) rec->attributes[j] = d.attributes[j];
    rec->topology = d.topology;
    rec->cull_mode = d.cull_mode;
    rec->front_face = d.front_face;
    rec->sample_count = d.sample_count;
    rec->has_depth = has_depth;
    if (has_depth) rec->depth_stencil = ds_norm;
    rec->layout = layout;
    /* The shaders may be destroyed before the pipeline: keep their code to recreate it. */
    rec->vs_code = vs->code;
    rec->fs_code = fs != NULL ? fs->code : NULL;
    vs->code->refs++;
    if (fs != NULL) fs->code->refs++;
    lnv_gpu_name_object_(device, LNV_GPU_OBJECT_PIPELINE, native, rec->name);
    out_pipeline->id = id;
    return LNV_OK;
}

void lnv_gpu_pipeline_destroy(LnvGpuDevice *device, LnvGpuPipeline pipeline)
{
    LnvGpuPipelineRec_ *rec;
    LnvGpuNative native;
    if (device == NULL || pipeline.id == 0) return;
    rec = lnv_gpu_pipeline_rec_(device, pipeline);
    if (rec == NULL || !lnv_gpu_destroy_allowed_(device, "lnv_gpu_pipeline_destroy")) return;
    native = rec->native;
    lnv_gpu_shader_code_release_(device, rec->vs_code);
    lnv_gpu_shader_code_release_(device, rec->fs_code);
    (void)lnv_handle_table_release(&device->pipelines, pipeline.id);
    lnv_gpu_retire_(device, LNV_GPU_OBJECT_PIPELINE, native);
}

/* ==== Compute pipelines (RFC-0022) =========================================================================== */

LNV_STATIC_ASSERT(LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0 <= sizeof(LnvGpuComputePipelineDesc),
                  "LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0 must never exceed sizeof(LnvGpuComputePipelineDesc)");
/* 1.0 baseline check only: remove if 1.1+ appends fields; NEVER modify LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0. */
LNV_STATIC_ASSERT(sizeof(LnvGpuComputePipelineDesc) - LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0 <
                      LNV_ALIGNOF(LnvGpuComputePipelineDesc),
                  "1.0 baseline LnvGpuComputePipelineDesc size mismatch");

LnvResult lnv_gpu_compute_pipeline_create(LnvGpuDevice *device, const LnvGpuComputePipelineDesc *desc,
                                          LnvGpuComputePipeline *out_pipeline)
{
    static const char fn[] = "lnv_gpu_compute_pipeline_create";
    const LnvGpuShaderRec_ *cs;
    LnvGpuComputePipelineRec_ *rec;
    LnvGpuLayout_ layout;
    LnvGpuComputePipelineDesc d;
    LnvGpuNative native = 0;
    void *payload = NULL;
    uint64_t id = 0;
    uint32_t i;
    bool has_storage_tex = false;
    LnvResult r;
    LNV_VERIFY_ARG(out_pipeline != NULL);
    out_pipeline->id = 0;
    LNV_VERIFY_ARG(device != NULL && desc != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (desc->size < LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: desc->size %u is smaller than LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0 (%u)", fn,
                             (unsigned)desc->size, (unsigned)LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0);
    }
    if (!(device->caps.features & LNV_GPU_FEATURE_COMPUTE) ||
        !LNV_DESC_HAS(device->be, LnvGpuBackendInterface, compute_pipeline_destroy) ||
        device->be->compute_pipeline_create == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: compute pipelines require LNV_GPU_FEATURE_COMPUTE", fn);
    }
    d = lnv_gpu_compute_pipeline_desc_default();
    d.compute_shader = desc->compute_shader;
    d.debug_name = desc->debug_name;
    cs = lnv_gpu_shader_rec_(device, d.compute_shader);
    if (cs == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_STALE_HANDLE, "%s: the compute shader handle is invalid", fn);
    }
    if (cs->stage != LNV_GPU_STAGE_COMPUTE) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: compute_shader must have stage LNV_GPU_STAGE_COMPUTE", fn);
    }
    for (i = 0; i < cs->binding_count; ++i) {
        LnvGpuBindingKind bk = cs->bindings[i].kind;
        if (bk == LNV_GPU_BINDING_STORAGE_TEXTURE || bk == LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY) {
            has_storage_tex = true;
            break;
        }
    }
    if (has_storage_tex && !(cs->flags & LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY)) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: compute shader declares STORAGE_TEXTURE without LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY (RFC-0022 Rev-OQ-3)",
                             fn);
    }
    memset(&layout, 0, sizeof(layout));
    r = lnv_gpu_merge_layout_(device, &layout, cs, "compute");
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&device->compute_pipelines, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    rec = (LnvGpuComputePipelineRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.debug_name = rec->name;
    lnv_gpu_backend_begin_(device);
    device->pipeline_made = true;
    r = device->be->compute_pipeline_create(device->be_self, &d, cs->native, &native);
    if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&device->compute_pipelines, id);
        return lnv_gpu_backend_result_(device, r, fn);
    }
    rec->native = native;
    rec->layout = layout;
    rec->cs_code = cs->code;
    cs->code->refs++;
    rec->workgroup_size[0] = cs->workgroup_size[0];
    rec->workgroup_size[1] = cs->workgroup_size[1];
    rec->workgroup_size[2] = cs->workgroup_size[2];
    lnv_gpu_name_object_(device, LNV_GPU_OBJECT_COMPUTE_PIPELINE, native, rec->name);
    out_pipeline->id = id;
    return LNV_OK;
}

void lnv_gpu_compute_pipeline_destroy(LnvGpuDevice *device, LnvGpuComputePipeline pipeline)
{
    LnvGpuComputePipelineRec_ *rec;
    LnvGpuNative native;
    if (device == NULL || pipeline.id == 0) return;
    rec = lnv_gpu_compute_pipeline_rec_(device, pipeline);
    if (rec == NULL || !lnv_gpu_destroy_allowed_(device, "lnv_gpu_compute_pipeline_destroy")) return;
    native = rec->native;
    lnv_gpu_shader_code_release_(device, rec->cs_code);
    (void)lnv_handle_table_release(&device->compute_pipelines, pipeline.id);
    lnv_gpu_retire_(device, LNV_GPU_OBJECT_COMPUTE_PIPELINE, native);
}

/* ==== Device teardown ======================================================================================== */

typedef struct LnvGpuLeakCount_ {
    uint32_t count;
} LnvGpuLeakCount_;

static void lnv_gpu_report_leak_(LnvGpuDevice *dev, LnvGpuLeakCount_ *lc, const char *kind, const char *name)
{
    if (lc->count++ < 8u) {
        LNV_LOG_ERRORF(dev->ctx, "gpu", "leak: %s '%s' was not destroyed before its device", kind,
                       name[0] != '\0' ? name : "(unnamed)");
    }
}

/* The device is idle (completed == last_ended), so natives are released directly.
 * Release each handle slot before reporting leaks or releasing natives (KI-163) so a re-entrant
 * lnv_gpu_*_destroy inside a custom log sink cannot double-release the same native handle. */
void lnv_gpu_resources_release_all_(LnvGpuDevice *dev)
{
    LnvGpuLeakCount_ lc;
    uint32_t cursor;
    uint64_t h;
    void *p;
    lc.count = 0;
    cursor = 0;
    while (lnv_handle_table_next(&dev->compute_pipelines, &cursor, &h, &p)) {
        LnvGpuComputePipelineRec_ *rec = (LnvGpuComputePipelineRec_ *)p;
        LnvGpuNative native = rec->native;
        LnvGpuShaderCode_ *cs_code = rec->cs_code;
        char name[LNV_GPU_DEBUG_NAME_MAX];
        lnv_gpu_copy_name_(name, rec->name);
        (void)lnv_handle_table_release(&dev->compute_pipelines, h);
        lnv_gpu_report_leak_(dev, &lc, "compute pipeline", name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_COMPUTE_PIPELINE, native);
        lnv_gpu_shader_code_release_(dev, cs_code);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->pipelines, &cursor, &h, &p)) {
        LnvGpuPipelineRec_ *rec = (LnvGpuPipelineRec_ *)p;
        LnvGpuNative native = rec->native;
        LnvGpuShaderCode_ *vs_code = rec->vs_code;
        LnvGpuShaderCode_ *fs_code = rec->fs_code;
        char name[LNV_GPU_DEBUG_NAME_MAX];
        lnv_gpu_copy_name_(name, rec->name);
        (void)lnv_handle_table_release(&dev->pipelines, h);
        lnv_gpu_report_leak_(dev, &lc, "pipeline", name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_PIPELINE, native);
        lnv_gpu_shader_code_release_(dev, vs_code);
        lnv_gpu_shader_code_release_(dev, fs_code);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->shaders, &cursor, &h, &p)) {
        LnvGpuShaderRec_ *rec = (LnvGpuShaderRec_ *)p;
        LnvGpuNative native = rec->native;
        LnvGpuShaderCode_ *code = rec->code;
        char name[LNV_GPU_DEBUG_NAME_MAX];
        lnv_gpu_copy_name_(name, rec->name);
        (void)lnv_handle_table_release(&dev->shaders, h);
        lnv_gpu_report_leak_(dev, &lc, "shader", name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_SHADER, native);
        lnv_gpu_shader_code_release_(dev, code);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->samplers, &cursor, &h, &p)) {
        LnvGpuSamplerRec_ *rec = (LnvGpuSamplerRec_ *)p;
        LnvGpuNative native = rec->native;
        char name[LNV_GPU_DEBUG_NAME_MAX];
        lnv_gpu_copy_name_(name, rec->name);
        (void)lnv_handle_table_release(&dev->samplers, h);
        lnv_gpu_report_leak_(dev, &lc, "sampler", name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_SAMPLER, native);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->textures, &cursor, &h, &p)) {
        LnvGpuTextureRec_ *rec = (LnvGpuTextureRec_ *)p;
        LnvGpuNative native;
        char name[LNV_GPU_DEBUG_NAME_MAX];
        if (rec->flags & LNV_GPU_REC_INTERNAL) continue;   /* swapchain images: released with their swapchain */
        native = rec->native;
        lnv_gpu_copy_name_(name, rec->name);
        (void)lnv_handle_table_release(&dev->textures, h);
        lnv_gpu_report_leak_(dev, &lc, "texture", name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_TEXTURE, native);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->buffers, &cursor, &h, &p)) {
        LnvGpuBufferRec_ *rec = (LnvGpuBufferRec_ *)p;
        LnvGpuNative native;
        char name[LNV_GPU_DEBUG_NAME_MAX];
        if (rec->flags & LNV_GPU_REC_INTERNAL) continue;   /* upload memory: released by the device */
        native = rec->native;
        lnv_gpu_copy_name_(name, rec->name);
        (void)lnv_handle_table_release(&dev->buffers, h);
        lnv_gpu_report_leak_(dev, &lc, "buffer", name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_BUFFER, native);
    }
    if (lc.count != 0) {
        LNV_LOG_ERRORF(dev->ctx, "gpu", "%u GPU resource(s) leaked; released with the device", (unsigned)lc.count);
    }
}
