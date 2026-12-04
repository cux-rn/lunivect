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
    if (d.usage & (LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_INDIRECT)) {
        return lnv_gpu_fail_(device, LNV_ERR_NOT_IMPLEMENTED, "%s: STORAGE and INDIRECT buffers are Phase 6", fn);
    }
    if (d.byte_size == 0 || (d.byte_size & 3u) != 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: byte_size %llu must be a non-zero multiple of 4", fn,
                             (unsigned long long)d.byte_size);
    }
    if (d.byte_size > LNV_GPU_MAX_BUFFER_SIZE) {
        return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: byte_size %llu exceeds 2 GiB", fn,
                             (unsigned long long)d.byte_size);
    }
    if ((d.usage & LNV_GPU_BUFFER_UNIFORM) && (d.usage & (LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_INDEX))) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                             "%s: UNIFORM cannot be combined with VERTEX or INDEX (D3D11 binds constant buffers separately)", fn);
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

static uint32_t lnv_gpu_max_mips_(uint32_t w, uint32_t h)
{
    uint32_t m = w > h ? w : h, levels = 1;
    while (m > 1u) {
        m >>= 1;
        levels++;
    }
    return levels;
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
    if (d.dimension != LNV_GPU_TEXTURE_DIMENSION_2D && d.dimension != LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown texture dimension %u", fn, (unsigned)d.dimension);
    }
    if (d.dimension == LNV_GPU_TEXTURE_DIMENSION_2D) {
        if (d.array_layers > 1u) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT,
                                 "%s: 2D textures must have array_layers 0 or 1 (got %u; use 2D_ARRAY)", fn,
                                 (unsigned)d.array_layers);
        }
        d.array_layers = 1u;
    } else {
        if (d.array_layers == 0) d.array_layers = 1u;
        if (d.array_layers > device->caps.max_texture_array_layers) {
            return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: array_layers %u exceeds the limit %u", fn,
                                 (unsigned)d.array_layers, (unsigned)device->caps.max_texture_array_layers);
        }
    }
    if (d.width == 0 || d.height == 0) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: size %ux%u has a zero dimension", fn, (unsigned)d.width,
                             (unsigned)d.height);
    }
    if (d.width > device->caps.max_texture_2d || d.height > device->caps.max_texture_2d) {
        return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: size %ux%u exceeds the limit %u", fn, (unsigned)d.width,
                             (unsigned)d.height, (unsigned)device->caps.max_texture_2d);
    }
    if (d.mip_levels == 0) d.mip_levels = 1;
    if (d.mip_levels > lnv_gpu_max_mips_(d.width, d.height)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %u mip levels is more than a %ux%u texture has", fn,
                             (unsigned)d.mip_levels, (unsigned)d.width, (unsigned)d.height);
    }
    if (d.sample_count == 0) d.sample_count = 1;
    if (d.sample_count != 1) {
        return lnv_gpu_fail_(device, LNV_ERR_NOT_IMPLEMENTED, "%s: multisampled textures are Phase 2", fn);
    }
    if (d.usage == 0) return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: usage is empty", fn);
    if (d.usage & ~(uint32_t)0x3Fu) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown usage bits 0x%x", fn, (unsigned)d.usage);
    }
    if (d.usage & (LNV_GPU_TEXTURE_STORAGE | LNV_GPU_TEXTURE_DEPTH_STENCIL)) {
        return lnv_gpu_fail_(device, LNV_ERR_NOT_IMPLEMENTED, "%s: STORAGE and DEPTH_STENCIL textures are Phase 6", fn);
    }
    if (d.dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY && (d.usage & LNV_GPU_TEXTURE_RENDER_TARGET)) {
        return lnv_gpu_fail_(device, LNV_ERR_NOT_IMPLEMENTED, "%s: 2D_ARRAY render targets are not implemented (RFC-0005)", fn);
    }
    if ((d.usage & LNV_GPU_TEXTURE_RENDER_TARGET) && !info->renderable) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %s cannot be a render target", fn, info->name);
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
    pitch = (row_bytes + LNV_GPU_COPY_PITCH_ALIGNMENT - 1u) & ~(uint64_t)(LNV_GPU_COPY_PITCH_ALIGNMENT - 1u);
    total = pitch * reg.height;
    if (total > LNV_GPU_UPLOAD_MAX_ALLOC) return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: more than 256 MiB at once", fn);
    r = lnv_gpu_upload_alloc_(device, total, LNV_GPU_COPY_OFFSET_ALIGNMENT, &chunk, &src_off);
    if (r != LNV_OK) return r;
    for (y = 0; y < reg.height; ++y) {
        memcpy(chunk->cpu + src_off + (uint64_t)y * pitch, (const unsigned char *)data + (size_t)y * row_pitch,
               (size_t)row_bytes);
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
    d = *desc;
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
    static const char *const names[LNV_GPU_SHADER_FORMAT_COUNT] = {"none", "DXBC", "SPIR-V", "MSL", "DXIL", "metallib"};
    return f < LNV_GPU_SHADER_FORMAT_COUNT ? names[f] : "unknown";
}

static const char *lnv_gpu_binding_kind_text_(uint32_t kind)
{
    switch (kind) {
    case LNV_GPU_BINDING_UNIFORM_BUFFER: return "uniform buffer";
    case LNV_GPU_BINDING_TEXTURE: return "texture";
    case LNV_GPU_BINDING_SAMPLER: return "sampler";
    case LNV_GPU_BINDING_TEXTURE_ARRAY: return "texture array";
    default: return "nothing";
    }
}

static uint32_t lnv_gpu_slot_class_(LnvGpuBindingKind kind)
{
    if (kind == LNV_GPU_BINDING_TEXTURE || kind == LNV_GPU_BINDING_TEXTURE_ARRAY) return LNV_GPU_BINDING_TEXTURE;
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
    d = *desc;
    if (d.stage != LNV_GPU_STAGE_VERTEX && d.stage != LNV_GPU_STAGE_FRAGMENT) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: stage must be exactly VERTEX or FRAGMENT", fn);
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
    for (i = 0; i < d.binding_count; ++i) {
        const LnvGpuBindingDecl *b = &d.bindings[i];
        if (b->group >= LNV_GPU_MAX_BIND_GROUPS || b->binding >= LNV_GPU_MAX_BINDINGS_PER_GROUP) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) is outside %u groups x %u bindings", fn,
                                 (unsigned)b->group, (unsigned)b->binding, (unsigned)LNV_GPU_MAX_BIND_GROUPS,
                                 (unsigned)LNV_GPU_MAX_BINDINGS_PER_GROUP);
        }
        if (b->kind < LNV_GPU_BINDING_UNIFORM_BUFFER || b->kind > LNV_GPU_BINDING_TEXTURE_ARRAY) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) has an unknown kind", fn,
                                 (unsigned)b->group, (unsigned)b->binding);
        }
        if (b->min_size > LNV_GPU_MAX_UNIFORM_SIZE) {
            return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) min_size exceeds 64 KiB", fn,
                                 (unsigned)b->group, (unsigned)b->binding);
        }
        {
            uint32_t limit = b->kind == LNV_GPU_BINDING_UNIFORM_BUFFER ? LNV_GPU_MAX_UNIFORM_SLOTS
                           : (b->kind == LNV_GPU_BINDING_TEXTURE || b->kind == LNV_GPU_BINDING_TEXTURE_ARRAY)
                               ? LNV_GPU_MAX_TEXTURE_SLOTS
                               : LNV_GPU_MAX_SAMPLER_SLOTS;
            if (b->slot >= limit) {
                return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: binding (%u, %u) uses slot %u; %ss have %u slots", fn,
                                     (unsigned)b->group, (unsigned)b->binding, (unsigned)b->slot,
                                     lnv_gpu_binding_kind_text_(b->kind), (unsigned)limit);
            }
        }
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

static LnvResult lnv_gpu_check_blend_(LnvGpuDevice *dev, uint32_t i, const LnvGpuColorTarget *t)
{
    static const char fn[] = "lnv_gpu_pipeline_create";
    const LnvGpuFormatInfo *info = lnv_gpu_format_info(t->format);
    if (info == NULL || !info->renderable) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: color target %u has format %s, which is not renderable", fn,
                             (unsigned)i, lnv_gpu_format_name_(t->format));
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
    if (t->blend.src_color >= LNV_GPU_BLEND_FACTOR_COUNT || t->blend.dst_color >= LNV_GPU_BLEND_FACTOR_COUNT ||
        t->blend.src_alpha >= LNV_GPU_BLEND_FACTOR_COUNT || t->blend.dst_alpha >= LNV_GPU_BLEND_FACTOR_COUNT ||
        t->blend.color_op > LNV_GPU_BLEND_OP_MAX || t->blend.alpha_op > LNV_GPU_BLEND_OP_MAX) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: color target %u has an unknown blend factor or operation", fn,
                             (unsigned)i);
    }
    return LNV_OK;
}

LnvResult lnv_gpu_pipeline_create(LnvGpuDevice *device, const LnvGpuPipelineDesc *desc, LnvGpuPipeline *out_pipeline)
{
    static const char fn[] = "lnv_gpu_pipeline_create";
    const LnvGpuShaderRec_ *vs, *fs;
    LnvGpuPipelineRec_ *rec;
    LnvGpuLayout_ layout;
    LnvGpuPipelineDesc d;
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
    d = *desc;
    vs = lnv_gpu_shader_rec_(device, d.vertex_shader);
    fs = lnv_gpu_shader_rec_(device, d.fragment_shader);
    if (vs == NULL || fs == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_STALE_HANDLE, "%s: the %s shader handle is invalid", fn, vs == NULL ? "vertex" : "fragment");
    }
    if (vs->stage != LNV_GPU_STAGE_VERTEX || fs->stage != LNV_GPU_STAGE_FRAGMENT) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: vertex_shader/fragment_shader have the wrong stage", fn);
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
    if (d.color_target_count == 0 || d.color_target_count > LNV_GPU_MAX_COLOR_TARGETS || d.color_targets == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: color_target_count must be 1..%u with an array", fn,
                             (unsigned)LNV_GPU_MAX_COLOR_TARGETS);
    }
    for (i = 0; i < d.color_target_count; ++i) {
        r = lnv_gpu_check_blend_(device, i, &d.color_targets[i]);
        if (r != LNV_OK) return r;
    }
    if (d.sample_count == 0) d.sample_count = 1;
    if (d.sample_count != 1) return lnv_gpu_fail_(device, LNV_ERR_NOT_IMPLEMENTED, "%s: multisampling is Phase 2", fn);
    memset(&layout, 0, sizeof(layout));
    r = lnv_gpu_merge_layout_(device, &layout, vs, "vertex");
    if (r == LNV_OK) r = lnv_gpu_merge_layout_(device, &layout, fs, "fragment");
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&device->pipelines, &id, &payload);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    rec = (LnvGpuPipelineRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    lnv_gpu_copy_name_(rec->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuPipelineDesc);
    d.debug_name = rec->name;
    lnv_gpu_backend_begin_(device);
    r = device->be->pipeline_create(device->be_self, &d, vs->native, fs->native, &native);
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
    rec->layout = layout;
    /* The shaders may be destroyed before the pipeline: keep their code to recreate it. */
    rec->vs_code = vs->code;
    rec->fs_code = fs->code;
    vs->code->refs++;
    fs->code->refs++;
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

/* The device is idle (completed == last_ended), so natives are released directly. */
void lnv_gpu_resources_release_all_(LnvGpuDevice *dev)
{
    LnvGpuLeakCount_ lc;
    uint32_t cursor;
    uint64_t h;
    void *p;
    lc.count = 0;
    cursor = 0;
    while (lnv_handle_table_next(&dev->pipelines, &cursor, &h, &p)) {
        LnvGpuPipelineRec_ *rec = (LnvGpuPipelineRec_ *)p;
        lnv_gpu_report_leak_(dev, &lc, "pipeline", rec->name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_PIPELINE, rec->native);
        lnv_gpu_shader_code_release_(dev, rec->vs_code);
        lnv_gpu_shader_code_release_(dev, rec->fs_code);
        (void)lnv_handle_table_release(&dev->pipelines, h);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->shaders, &cursor, &h, &p)) {
        LnvGpuShaderRec_ *rec = (LnvGpuShaderRec_ *)p;
        lnv_gpu_report_leak_(dev, &lc, "shader", rec->name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_SHADER, rec->native);
        lnv_gpu_shader_code_release_(dev, rec->code);
        (void)lnv_handle_table_release(&dev->shaders, h);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->samplers, &cursor, &h, &p)) {
        LnvGpuSamplerRec_ *rec = (LnvGpuSamplerRec_ *)p;
        lnv_gpu_report_leak_(dev, &lc, "sampler", rec->name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_SAMPLER, rec->native);
        (void)lnv_handle_table_release(&dev->samplers, h);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->textures, &cursor, &h, &p)) {
        LnvGpuTextureRec_ *rec = (LnvGpuTextureRec_ *)p;
        if (rec->flags & LNV_GPU_REC_INTERNAL) continue;   /* swapchain images: released with their swapchain */
        lnv_gpu_report_leak_(dev, &lc, "texture", rec->name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_TEXTURE, rec->native);
        (void)lnv_handle_table_release(&dev->textures, h);
    }
    cursor = 0;
    while (lnv_handle_table_next(&dev->buffers, &cursor, &h, &p)) {
        LnvGpuBufferRec_ *rec = (LnvGpuBufferRec_ *)p;
        if (rec->flags & LNV_GPU_REC_INTERNAL) continue;   /* upload memory: released by the device */
        lnv_gpu_report_leak_(dev, &lc, "buffer", rec->name);
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_BUFFER, rec->native);
        (void)lnv_handle_table_release(&dev->buffers, h);
    }
    if (lc.count != 0) {
        LNV_LOG_ERRORF(dev->ctx, "gpu", "%u GPU resource(s) leaked; released with the device", (unsigned)lc.count);
    }
}
