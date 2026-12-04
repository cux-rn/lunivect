/*
 * Lunivect GPU - swapchains.
 * SPDX-License-Identifier: MIT
 *
 * The back buffer is exposed as one internal texture handle per swapchain. Its native object
 * is set by acquire and cleared by present, so a render pass that uses the image outside that
 * window fails validation instead of drawing into a stale buffer.
 */
#include "gpu_internal.h"

#include <string.h>

static bool lnv_gpu_swapchain_format_ok_(LnvGpuFormat f)
{
    return f == LNV_GPU_FORMAT_BGRA8_UNORM || f == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB || f == LNV_GPU_FORMAT_RGBA8_UNORM ||
           f == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB || f == LNV_GPU_FORMAT_RGBA16_FLOAT;
}

static LnvGpuTextureRec_ *lnv_gpu_swapchain_image_(const LnvGpuSwapchain *sc)
{
    return lnv_gpu_texture_rec_(sc->device, sc->image);
}

LnvResult lnv_gpu_swapchain_create(LnvGpuDevice *device, const LnvGpuSwapchainDesc *desc, LnvGpuSwapchain **out_swapchain)
{
    static const char fn[] = "lnv_gpu_swapchain_create";
    LnvGpuSwapchainDesc d;
    LnvGpuSwapchain *sc;
    LnvGpuTextureRec_ *img;
    void *payload = NULL;
    uint64_t id = 0;
    LnvResult r;
    LNV_VERIFY_ARG(out_swapchain != NULL);
    *out_swapchain = NULL;
    LNV_VERIFY_ARG(device != NULL && desc != NULL);
    r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvGpuSwapchainDesc, debug_name)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    if (device->be->swapchain_create == NULL) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: the %s backend renders offscreen only", fn, device->be->name);
    }
    d = *desc;
    if (!lnv_native_surface_is_valid(&d.surface)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: a %s surface without the handles that kind requires", fn,
                             lnv_native_surface_kind_name(d.surface.kind));
    }
    if (d.width == 0 || d.height == 0 || d.width > device->caps.max_texture_2d || d.height > device->caps.max_texture_2d) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: size %ux%u must be 1..%u in each dimension", fn,
                             (unsigned)d.width, (unsigned)d.height, (unsigned)device->caps.max_texture_2d);
    }
    if (d.format == LNV_GPU_FORMAT_UNDEFINED) d.format = LNV_GPU_FORMAT_BGRA8_UNORM;
    if (!lnv_gpu_swapchain_format_ok_(d.format)) {
        const LnvGpuFormatInfo *info = lnv_gpu_format_info(d.format);
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %s cannot be presented", fn,
                             info != NULL ? info->name : "an unknown format");
    }
    if (d.present_mode >= LNV_GPU_PRESENT_MODE_COUNT) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown present mode %u", fn, (unsigned)d.present_mode);
    }
    if (!(device->caps.present_modes & (1u << d.present_mode))) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: present mode %u is not supported by this device", fn,
                             (unsigned)d.present_mode);
    }
    sc = (LnvGpuSwapchain *)lnv_alloc(device->allocator, sizeof(LnvGpuSwapchain), LNV_ALIGNOF(LnvGpuSwapchain));
    if (sc == NULL) return lnv_gpu_fail_(device, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(sc, 0, sizeof(*sc));
    sc->device = device;
    lnv_gpu_copy_name_(sc->name, d.debug_name);
    d.size = (uint32_t)sizeof(LnvGpuSwapchainDesc);
    d.debug_name = sc->name;
    r = lnv_handle_table_create(&device->textures, &id, &payload);
    if (r != LNV_OK) {
        lnv_free(device->allocator, sc, sizeof(LnvGpuSwapchain), LNV_ALIGNOF(LnvGpuSwapchain));
        return lnv_gpu_fail_(device, r, "%s: %s", fn, lnv_result_description(r));
    }
    lnv_gpu_backend_begin_(device);
    r = device->be->swapchain_create(device->be_self, &d, &sc->native);
    if (r == LNV_OK && sc->native == 0) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&device->textures, id);
        lnv_free(device->allocator, sc, sizeof(LnvGpuSwapchain), LNV_ALIGNOF(LnvGpuSwapchain));
        return lnv_gpu_backend_result_(device, r, fn);
    }
    img = (LnvGpuTextureRec_ *)payload;
    memset(img, 0, sizeof(*img));
    img->flags = LNV_GPU_REC_INTERNAL | LNV_GPU_REC_SWAPCHAIN_IMAGE;
    img->desc.size = (uint32_t)sizeof(LnvGpuTextureDesc);
    img->desc.format = d.format;
    img->desc.width = d.width;
    img->desc.height = d.height;
    img->desc.mip_levels = 1;
    img->desc.sample_count = 1;
    img->desc.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    img->desc.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    img->desc.array_layers = 1;
    lnv_gpu_copy_name_(img->name, sc->name);
    img->desc.debug_name = img->name;
    if (device->be->set_debug_name != NULL && sc->name[0] != '\0') {
        device->be->set_debug_name(device->be_self, LNV_GPU_OBJECT_SWAPCHAIN, sc->native, sc->name);
    }
    sc->image.id = id;
    sc->desc = d;   /* to recreate it after device loss (RFC-0001) */
    sc->width = d.width;
    sc->height = d.height;
    sc->format = d.format;
    sc->next = device->swapchains;
    device->swapchains = sc;
    *out_swapchain = sc;
    return LNV_OK;
}

void lnv_gpu_swapchain_destroy(LnvGpuSwapchain *swapchain)
{
    LnvGpuDevice *dev;
    LnvGpuSwapchain **link;
    if (swapchain == NULL) return;
    dev = swapchain->device;
    if (lnv_context_check_thread(dev->ctx) != LNV_OK) {
        (void)lnv_gpu_fail_(dev, LNV_ERR_WRONG_THREAD, "lnv_gpu_swapchain_destroy: called from a thread that does not own the device");
        return;
    }
    if (swapchain->acquired && dev->in_frame && swapchain->acquired_frame == dev->frame) {
        (void)lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "lnv_gpu_swapchain_destroy: '%s' is destroyed between acquire and present",
                            swapchain->name);
    }
    for (link = &dev->swapchains; *link != NULL; link = &(*link)->next) {
        if (*link == swapchain) {
            *link = swapchain->next;
            break;
        }
    }
    (void)lnv_handle_table_release(&dev->textures, swapchain->image.id);
    lnv_gpu_retire_(dev, LNV_GPU_OBJECT_SWAPCHAIN, swapchain->native);
    lnv_free(dev->allocator, swapchain, sizeof(LnvGpuSwapchain), LNV_ALIGNOF(LnvGpuSwapchain));
}

LnvResult lnv_gpu_swapchain_resize(LnvGpuSwapchain *swapchain, uint32_t width, uint32_t height)
{
    static const char fn[] = "lnv_gpu_swapchain_resize";
    LnvGpuDevice *dev;
    LnvResult r;
    LNV_VERIFY_ARG(swapchain != NULL);
    dev = swapchain->device;
    r = lnv_gpu_enter_(dev, fn);
    if (r != LNV_OK) return r;
    if (swapchain->acquired && dev->in_frame && swapchain->acquired_frame == dev->frame) {
        return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: '%s' has an acquired image; present it first", fn, swapchain->name);
    }
    if ((width == 0) != (height == 0) || width > dev->caps.max_texture_2d || height > dev->caps.max_texture_2d) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: size %ux%u must be 0x0 or 1..%u in each dimension", fn,
                             (unsigned)width, (unsigned)height, (unsigned)dev->caps.max_texture_2d);
    }
    if (width == swapchain->width && height == swapchain->height) return LNV_OK;
    lnv_gpu_backend_begin_(dev);
    r = dev->be->swapchain_resize(dev->be_self, swapchain->native, width, height);
    if (r != LNV_OK) return lnv_gpu_backend_result_(dev, r, fn);
    swapchain->width = width;
    swapchain->height = height;
    if (width != 0) {
        swapchain->desc.width = width;
        swapchain->desc.height = height;
    }
    swapchain->acquired = false;
    return LNV_OK;
}

LnvResult lnv_gpu_swapchain_wait(LnvGpuSwapchain *swapchain, int64_t timeout_ns)
{
    static const char fn[] = "lnv_gpu_swapchain_wait";
    LnvGpuDevice *dev;
    LnvResult r;
    LNV_VERIFY_ARG(swapchain != NULL);
    dev = swapchain->device;
    r = lnv_gpu_enter_(dev, fn);
    if (r != LNV_OK) return r;
    if (dev->in_frame) {
        return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: called inside a frame; wait before lnv_gpu_begin_frame", fn);
    }
    if (swapchain->width == 0 || dev->be->swapchain_wait == NULL) return LNV_OK;
    lnv_gpu_backend_begin_(dev);
    r = dev->be->swapchain_wait(dev->be_self, swapchain->native, timeout_ns);
    if (r == LNV_ERR_TIMEOUT) return LNV_ERR_TIMEOUT;   /* expected under load, not logged */
    return lnv_gpu_backend_result_(dev, r, fn);
}

LnvResult lnv_gpu_swapchain_acquire(LnvGpuSwapchain *swapchain, LnvGpuTexture *out_texture)
{
    static const char fn[] = "lnv_gpu_swapchain_acquire";
    LnvGpuDevice *dev;
    LnvGpuTextureRec_ *img;
    LnvGpuNative tex = 0;
    uint32_t w = 0, h = 0;
    LnvResult r;
    LNV_VERIFY_ARG(out_texture != NULL);
    out_texture->id = 0;
    LNV_VERIFY_ARG(swapchain != NULL);
    dev = swapchain->device;
    r = lnv_gpu_enter_(dev, fn);
    if (r != LNV_OK) return r;
    if (!dev->in_frame) return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: no open frame", fn);
    img = lnv_gpu_swapchain_image_(swapchain);
    if (swapchain->acquired) {
        if (swapchain->acquired_frame == dev->frame) {
            return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: '%s' is already acquired in this frame", fn, swapchain->name);
        }
        /* Acquired in an earlier frame and never presented: that image is dropped. */
        LNV_LOG_WARNF(dev->ctx, "gpu", "swapchain '%s': the image acquired in frame %llu was never presented", swapchain->name,
                      (unsigned long long)swapchain->acquired_frame);
        swapchain->acquired = false;
        img->native = 0;
    }
    if (swapchain->width == 0) return LNV_ERR_BUSY;   /* minimized: expected, not logged */
    lnv_gpu_backend_begin_(dev);
    r = dev->be->swapchain_acquire(dev->be_self, swapchain->native, &tex, &w, &h);
    if (r == LNV_ERR_BUSY) return LNV_ERR_BUSY;
    if (r == LNV_OK && (tex == 0 || w == 0 || h == 0)) r = LNV_ERR_INVALID_DATA;
    if (r != LNV_OK) return lnv_gpu_backend_result_(dev, r, fn);
    img->native = tex;
    img->desc.width = w;
    img->desc.height = h;
    swapchain->acquired = true;
    swapchain->acquired_frame = dev->frame;
    *out_texture = swapchain->image;
    return LNV_OK;
}

LnvResult lnv_gpu_swapchain_present(LnvGpuSwapchain *swapchain)
{
    static const char fn[] = "lnv_gpu_swapchain_present";
    LnvGpuDevice *dev;
    LnvGpuTextureRec_ *img;
    LnvResult r;
    LNV_VERIFY_ARG(swapchain != NULL);
    dev = swapchain->device;
    r = lnv_gpu_enter_(dev, fn);
    if (r != LNV_OK) return r;
    if (!swapchain->acquired || !dev->in_frame || swapchain->acquired_frame != dev->frame) {
        return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: '%s' has no image acquired in this frame", fn, swapchain->name);
    }
    img = lnv_gpu_swapchain_image_(swapchain);
    swapchain->acquired = false;
    img->native = 0;
    lnv_gpu_backend_begin_(dev);
    return lnv_gpu_backend_result_(dev, dev->be->swapchain_present(dev->be_self, swapchain->native), fn);
}
