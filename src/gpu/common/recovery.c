/*
 * Lunivect GPU - device loss recovery (RFC-0001, RHI §7, 07-memory-and-lifetime §4).
 * SPDX-License-Identifier: MIT
 *
 * After loss every native object is released while the records (handles, descriptors, shader
 * code) stay. Recovery asks the backend for a new device and recreates each live object from its
 * record, so handles and swapchain pointers remain valid. Buffer and texture contents are not
 * restored: owners re-upload when lnv_gpu_device_generation changes.
 */
#include "gpu_internal.h"

#include <stddef.h>
#include <string.h>

/* lnv_gpu_release_table_ reaches every record's native through the record's first member. */
LNV_STATIC_ASSERT(offsetof(LnvGpuBufferRec_, native) == 0, "native first");
LNV_STATIC_ASSERT(offsetof(LnvGpuTextureRec_, native) == 0, "native first");
LNV_STATIC_ASSERT(offsetof(LnvGpuSamplerRec_, native) == 0, "native first");
LNV_STATIC_ASSERT(offsetof(LnvGpuShaderRec_, native) == 0, "native first");
LNV_STATIC_ASSERT(offsetof(LnvGpuPipelineRec_, native) == 0, "native first");
LNV_STATIC_ASSERT(offsetof(LnvGpuComputePipelineRec_, native) == 0, "native first");

uint64_t lnv_gpu_device_generation(const LnvGpuDevice *device)
{
    return device != NULL ? device->generation : 0;
}

/* Release the natives of every record in `table`, keeping the records. */
static void lnv_gpu_release_table_(LnvGpuDevice *dev, LnvHandleTable *table, LnvGpuObjectType type)
{
    uint32_t cursor = 0;
    uint64_t h;
    void *p;
    while (lnv_handle_table_next(table, &cursor, &h, &p)) {
        LnvGpuNative *native = (LnvGpuNative *)p;   /* every record starts with its native */
        lnv_gpu_release_native_(dev, type, *native);
        *native = 0;
    }
}

void lnv_gpu_device_release_natives_(LnvGpuDevice *dev)
{
    LnvGpuSwapchain *sc;
    size_t i;
    lnv_gpu_set_lost_(dev, true);
    if (dev->released) return;
    /* Nothing runs on a lost device any more: deferred destruction completes now. */
    dev->completed = dev->last_ended;
    for (i = dev->retired_head; i < dev->retired.count; ++i) {
        const LnvGpuRetired_ *e = LNV_VEC_AT(&dev->retired, LnvGpuRetired_, i);
        lnv_gpu_release_native_(dev, e->type, e->native);
    }
    lnv_vec_clear(&dev->retired);
    dev->retired_head = 0;
    lnv_vec_clear(&dev->pending);
    lnv_gpu_upload_release_all_(dev);   /* recreated on demand by later frames */
    for (sc = dev->swapchains; sc != NULL; sc = sc->next) {
        LnvGpuTextureRec_ *img = lnv_gpu_texture_rec_(dev, sc->image);
        if (img != NULL) img->native = 0;   /* the back buffer belongs to the swapchain */
        sc->acquired = false;
        lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_SWAPCHAIN, sc->native);
        sc->native = 0;
    }
    lnv_gpu_release_table_(dev, &dev->compute_pipelines, LNV_GPU_OBJECT_COMPUTE_PIPELINE);
    lnv_gpu_release_table_(dev, &dev->pipelines, LNV_GPU_OBJECT_PIPELINE);
    lnv_gpu_release_table_(dev, &dev->shaders, LNV_GPU_OBJECT_SHADER);
    lnv_gpu_release_table_(dev, &dev->samplers, LNV_GPU_OBJECT_SAMPLER);
    lnv_gpu_release_table_(dev, &dev->textures, LNV_GPU_OBJECT_TEXTURE);   /* imported ones: Lunivect's wrapper */
    lnv_gpu_release_table_(dev, &dev->buffers, LNV_GPU_OBJECT_BUFFER);
    lnv_gpu_timing_release_(dev);
    if (dev->be->device_release != NULL) dev->be->device_release(dev->be_self);
    dev->released = true;
}

static uint32_t lnv_gpu_imported_textures_(const LnvGpuDevice *dev)
{
    uint32_t cursor = 0, n = 0;
    uint64_t h;
    void *p;
    while (lnv_handle_table_next(&dev->textures, &cursor, &h, &p)) {
        if (((const LnvGpuTextureRec_ *)p)->flags & LNV_GPU_REC_IMPORTED) n++;
    }
    return n;
}

static void lnv_gpu_name_(LnvGpuDevice *dev, LnvGpuObjectType type, LnvGpuNative native, const char *name)
{
    if (dev->be->set_debug_name != NULL && name[0] != '\0') dev->be->set_debug_name(dev->be_self, type, native, name);
}

static void lnv_gpu_shader_desc_from_code_(const LnvGpuShaderCode_ *c, const char *name, LnvGpuShaderDesc *d)
{
    memset(d, 0, sizeof(*d));
    d->size = (uint32_t)sizeof(LnvGpuShaderDesc);
    d->stage = c->stage;
    d->format = c->format;
    d->code = c->code;
    d->code_size = c->code_size;
    d->entry_point = c->entry;
    d->bindings = c->binding_count != 0 ? c->bindings : NULL;
    d->binding_count = c->binding_count;
    d->debug_name = name;
    d->workgroup_size[0] = c->workgroup_size[0];
    d->workgroup_size[1] = c->workgroup_size[1];
    d->workgroup_size[2] = c->workgroup_size[2];
    d->flags = c->flags;
}

static LnvResult lnv_gpu_recreate_compute_pipeline_(LnvGpuDevice *dev, LnvGpuComputePipelineRec_ *rec)
{
    const LnvGpuBackendInterface *be = dev->be;
    LnvGpuShaderDesc sd;
    LnvGpuComputePipelineDesc d;
    LnvGpuNative cs = 0, native = 0;
    LnvResult r;
    if (!LNV_DESC_HAS(be, LnvGpuBackendInterface, compute_pipeline_destroy) || be->compute_pipeline_create == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    lnv_gpu_shader_desc_from_code_(rec->cs_code, "", &sd);
    r = be->shader_create(dev->be_self, &sd, &cs);
    if (r == LNV_OK) {
        d = lnv_gpu_compute_pipeline_desc_default();
        d.debug_name = rec->name;
        r = be->compute_pipeline_create(dev->be_self, &d, cs, &native);
        if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    }
    if (cs != 0) be->shader_destroy(dev->be_self, cs);
    if (r == LNV_OK) rec->native = native;
    return r;
}

/* A pipeline's shaders may be gone: create temporary shader objects from the kept code. */
static LnvResult lnv_gpu_recreate_pipeline_(LnvGpuDevice *dev, LnvGpuPipelineRec_ *rec)
{
    const LnvGpuBackendInterface *be = dev->be;
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc d;
    LnvGpuNative vs = 0, fs = 0, native = 0;
    LnvResult r;
    lnv_gpu_shader_desc_from_code_(rec->vs_code, "", &sd);
    r = be->shader_create(dev->be_self, &sd, &vs);
    if (r == LNV_OK && rec->fs_code != NULL) {
        lnv_gpu_shader_desc_from_code_(rec->fs_code, "", &sd);
        r = be->shader_create(dev->be_self, &sd, &fs);
    }
    if (r == LNV_OK) {
        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(LnvGpuPipelineDesc);
        d.vertex_buffers = rec->vertex_buffer_count != 0 ? rec->vertex_buffers : NULL;
        d.vertex_buffer_count = rec->vertex_buffer_count;
        d.attributes = rec->attribute_count != 0 ? rec->attributes : NULL;
        d.attribute_count = rec->attribute_count;
        d.topology = rec->topology;
        d.cull_mode = rec->cull_mode;
        d.front_face = rec->front_face;
        d.color_targets = rec->color_count != 0 ? rec->color_targets : NULL;
        d.color_target_count = rec->color_count;
        d.sample_count = rec->sample_count != 0 ? rec->sample_count : 1u;
        d.debug_name = rec->name;
        d.depth_stencil = rec->has_depth ? &rec->depth_stencil : NULL;
        r = be->pipeline_create(dev->be_self, &d, vs, fs, &native);
        if (r == LNV_OK && native == 0) r = LNV_ERR_INVALID_DATA;
    }
    if (vs != 0) be->shader_destroy(dev->be_self, vs);
    if (fs != 0) be->shader_destroy(dev->be_self, fs);
    if (r == LNV_OK) rec->native = native;
    return r;
}

/* Recreate every live object on the backend's new device. Stops at the first failure; the caller
 * releases whatever was recreated. */
static LnvResult lnv_gpu_recreate_objects_(LnvGpuDevice *dev, const char **out_kind)
{
    const LnvGpuBackendInterface *be = dev->be;
    LnvGpuSwapchain *sc;
    uint32_t cursor;
    uint64_t h;
    void *p;
    LnvResult r = LNV_OK;

    *out_kind = "buffer";
    cursor = 0;
    while (r == LNV_OK && lnv_handle_table_next(&dev->buffers, &cursor, &h, &p)) {
        LnvGpuBufferRec_ *rec = (LnvGpuBufferRec_ *)p;
        LnvGpuBufferDesc d = rec->desc;
        d.debug_name = rec->name;
        r = be->buffer_create(dev->be_self, &d, NULL, &rec->native);
        if (r == LNV_OK && rec->native == 0) r = LNV_ERR_INVALID_DATA;
        if (r == LNV_OK) lnv_gpu_name_(dev, LNV_GPU_OBJECT_BUFFER, rec->native, rec->name);
        rec->last_write_frame = 0;
    }
    if (r == LNV_OK) *out_kind = "texture";
    cursor = 0;
    while (r == LNV_OK && lnv_handle_table_next(&dev->textures, &cursor, &h, &p)) {
        LnvGpuTextureRec_ *rec = (LnvGpuTextureRec_ *)p;
        LnvGpuTextureDesc d = rec->desc;
        if (rec->flags & LNV_GPU_REC_INTERNAL) continue;   /* swapchain images */
        d.debug_name = rec->name;
        r = be->texture_create(dev->be_self, &d, NULL, &rec->native);
        if (r == LNV_OK && rec->native == 0) r = LNV_ERR_INVALID_DATA;
        if (r == LNV_OK) lnv_gpu_name_(dev, LNV_GPU_OBJECT_TEXTURE, rec->native, rec->name);
    }
    if (r == LNV_OK) *out_kind = "sampler";
    cursor = 0;
    while (r == LNV_OK && lnv_handle_table_next(&dev->samplers, &cursor, &h, &p)) {
        LnvGpuSamplerRec_ *rec = (LnvGpuSamplerRec_ *)p;
        LnvGpuSamplerDesc d = rec->desc;
        d.debug_name = rec->name;
        r = be->sampler_create(dev->be_self, &d, &rec->native);
        if (r == LNV_OK && rec->native == 0) r = LNV_ERR_INVALID_DATA;
        if (r == LNV_OK) lnv_gpu_name_(dev, LNV_GPU_OBJECT_SAMPLER, rec->native, rec->name);
    }
    if (r == LNV_OK) *out_kind = "shader";
    cursor = 0;
    while (r == LNV_OK && lnv_handle_table_next(&dev->shaders, &cursor, &h, &p)) {
        LnvGpuShaderRec_ *rec = (LnvGpuShaderRec_ *)p;
        LnvGpuShaderDesc d;
        lnv_gpu_shader_desc_from_code_(rec->code, rec->name, &d);
        r = be->shader_create(dev->be_self, &d, &rec->native);
        if (r == LNV_OK && rec->native == 0) r = LNV_ERR_INVALID_DATA;
        if (r == LNV_OK) lnv_gpu_name_(dev, LNV_GPU_OBJECT_SHADER, rec->native, rec->name);
    }
    if (r == LNV_OK) *out_kind = "pipeline";
    cursor = 0;
    while (r == LNV_OK && lnv_handle_table_next(&dev->pipelines, &cursor, &h, &p)) {
        LnvGpuPipelineRec_ *rec = (LnvGpuPipelineRec_ *)p;
        r = lnv_gpu_recreate_pipeline_(dev, rec);
        if (r == LNV_OK) lnv_gpu_name_(dev, LNV_GPU_OBJECT_PIPELINE, rec->native, rec->name);
    }
    if (r == LNV_OK) *out_kind = "compute pipeline";
    cursor = 0;
    while (r == LNV_OK && lnv_handle_table_next(&dev->compute_pipelines, &cursor, &h, &p)) {
        LnvGpuComputePipelineRec_ *rec = (LnvGpuComputePipelineRec_ *)p;
        r = lnv_gpu_recreate_compute_pipeline_(dev, rec);
        if (r == LNV_OK) lnv_gpu_name_(dev, LNV_GPU_OBJECT_COMPUTE_PIPELINE, rec->native, rec->name);
    }
    if (r == LNV_OK) *out_kind = "swapchain";
    for (sc = dev->swapchains; r == LNV_OK && sc != NULL; sc = sc->next) {
        LnvGpuSwapchainDesc d = sc->desc;
        LnvGpuFormat chosen = LNV_GPU_FORMAT_UNDEFINED;
        d.debug_name = sc->name;
        if (d.color_space != LNV_GPU_COLOR_SPACE_SRGB) {
            d.format = LNV_GPU_FORMAT_UNDEFINED;
            d.color_space = LNV_GPU_COLOR_SPACE_SRGB;
        }
        r = be->swapchain_create(dev->be_self, &d, &sc->native, &chosen);
        if (r == LNV_OK && (sc->native == 0 || chosen == LNV_GPU_FORMAT_UNDEFINED)) r = LNV_ERR_INVALID_DATA;
        if (r == LNV_OK && sc->desc.color_space != LNV_GPU_COLOR_SPACE_SRGB) {
            LnvResult cr = lnv_gpu_swapchain_apply_color_space_(dev, sc->native, sc->desc.format, sc->desc.color_space, &chosen);
            if (cr == LNV_ERR_DEVICE_LOST) {
                r = cr;
            } else if (cr != LNV_OK) {   /* the display changed meanwhile: an ordinary swapchain is better than none */
                LNV_LOG_WARNF(dev->ctx, "gpu", "swapchain '%s' is sRGB after the device was lost: %s", sc->name,
                              lnv_result_description(cr));
                sc->desc.color_space = LNV_GPU_COLOR_SPACE_SRGB;
            }
        }
        if (r == LNV_OK) {
            LnvGpuTextureRec_ *img = lnv_gpu_texture_rec_(dev, sc->image);
            lnv_atomic_store_u32(&sc->format, (uint32_t)chosen, LNV_ORDER_RELEASE);
            sc->desc.format = chosen;
            if (img != NULL) img->desc.format = chosen;
        }
        if (r == LNV_OK && sc->width == 0) r = be->swapchain_resize(dev->be_self, sc->native, 0, 0);   /* still minimized */
        if (r == LNV_OK) {
            sc->needs_resize = false;
            sc->acquired = false;
        }
        if (r == LNV_OK && sc->feedback_enabled &&
            LNV_DESC_HAS(be, LnvGpuBackendInterface, swapchain_poll_present_feedback) &&
            be->swapchain_set_present_feedback != NULL) {
            LnvResult fr = be->swapchain_set_present_feedback(dev->be_self, sc->native, true, sc->present_count);
            if (fr != LNV_OK) sc->feedback_enabled = false;
        }
        if (r == LNV_OK) lnv_gpu_name_(dev, LNV_GPU_OBJECT_SWAPCHAIN, sc->native, sc->name);
    }
    return r;
}

LnvResult lnv_gpu_device_rebuild_(LnvGpuDevice *dev, const void *import, const char *fn)
{
    LnvGpuCaps caps;
    const char *kind = "device";
    uint32_t imported;
    LnvResult r;
    if (!lnv_gpu_lost_(dev)) return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: the device is not lost", fn);
    if (dev->in_frame) {
        return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: frame %llu is still open; call lnv_gpu_end_frame first", fn,
                             (unsigned long long)dev->frame);
    }
    if (dev->be->device_recreate == NULL || dev->be->device_release == NULL) {
        return lnv_gpu_fail_(dev, LNV_ERR_NOT_IMPLEMENTED, "%s: the %s backend cannot recover from device loss yet", fn,
                             dev->be->name);
    }
    imported = lnv_gpu_imported_textures_(dev);
    if (imported != 0) {
        return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION,
                             "%s: %u imported texture(s) belong to the old device; destroy them first, then import again", fn,
                             (unsigned)imported);
    }
    lnv_gpu_device_release_natives_(dev);
    lnv_gpu_backend_begin_(dev);
    r = dev->be->device_recreate(dev->be_self, import, dev->last_ended);
    if (r != LNV_OK) {
        (void)lnv_gpu_backend_result_(dev, r, fn);
        return r;
    }
    memset(&caps, 0, sizeof(caps));
    dev->be->caps(dev->be_self, &caps);
    if (caps.shader_format != dev->caps.shader_format) {
        dev->be->device_release(dev->be_self);
        return lnv_gpu_fail_(dev, LNV_ERR_UNSUPPORTED, "%s: the new device takes different shader bytecode", fn);
    }
    lnv_gpu_finalize_caps_(dev->be, &caps);

    dev->released = false;   /* from here on, failures release what was recreated */
    lnv_gpu_backend_begin_(dev);
    r = lnv_gpu_recreate_objects_(dev, &kind);
    if (r == LNV_OK) {
        r = lnv_gpu_publish_caps_snapshot_(dev, &caps);
        if (r != LNV_OK) kind = "caps snapshot";
    }
    if (r == LNV_OK) {
        r = lnv_gpu_timing_recreate_(dev);
        if (r != LNV_OK) kind = "timing queries";
    }
    if (r != LNV_OK) {
        (void)lnv_gpu_backend_result_(dev, r, fn);
        lnv_gpu_device_release_natives_(dev);
        return lnv_gpu_fail_(dev, r, "%s: recreating a %s on the new device failed: %s", fn, kind,
                             lnv_context_last_error(dev->ctx));
    }
    lnv_gpu_set_lost_(dev, false);
    dev->completed = dev->last_ended;
    dev->host_completed = dev->last_ended;
    dev->generation++;
    LNV_LOG_INFOF(dev->ctx, "gpu", "device recovered from loss (generation %llu) on '%s'", (unsigned long long)dev->generation,
                  dev->caps.device_name);
    return LNV_OK;
}

LnvResult lnv_gpu_device_recover(LnvGpuDevice *device)
{
    static const char fn[] = "lnv_gpu_device_recover";
    LNV_VERIFY_ARG(device != NULL);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (device->origin == LNV_GPU_ORIGIN_IMPORTED) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: an imported device is restored by its host: lnv_gpu_device_lost, then the backend's restore "
                             "function (e.g. lnv_gpu_device_restore_d3d11, lnv_gpu_device_restore_metal)", fn);
    }
    return lnv_gpu_device_rebuild_(device, NULL, fn);
}

LnvResult lnv_gpu_device_lost(LnvGpuDevice *device)
{
    static const char fn[] = "lnv_gpu_device_lost";
    LNV_VERIFY_ARG(device != NULL);
    if (lnv_context_check_thread(device->ctx) != LNV_OK) {
        return lnv_gpu_fail_(device, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the device", fn);
    }
    if (device->in_frame) {
        return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: frame %llu is still open; call lnv_gpu_end_frame first", fn,
                             (unsigned long long)device->frame);
    }
    lnv_gpu_device_release_natives_(device);
    return LNV_OK;
}
