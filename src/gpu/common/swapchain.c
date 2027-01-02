/*
 * Lunivect GPU - swapchains.
 * SPDX-License-Identifier: MIT
 *
 * The back buffer is exposed as one internal texture handle per swapchain. Its native object
 * is set by acquire and cleared by present, so a render pass that uses the image outside that
 * window fails validation instead of drawing into a stale buffer.
 */
#include "gpu_internal.h"

#if defined(LNV_PLATFORM_LINUX)
#  include <dlfcn.h>
#endif
#include <string.h>

bool lnv_gpu_swapchain_format_ok_(LnvGpuFormat f)
{
    return f == LNV_GPU_FORMAT_BGRA8_UNORM || f == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB || f == LNV_GPU_FORMAT_RGBA8_UNORM ||
           f == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB || f == LNV_GPU_FORMAT_RGBA16_FLOAT;
}

/* 0 goes with every colour space: the backend picks the format. */
static LnvResult lnv_gpu_check_color_space_(const LnvGpuDevice *dev, LnvGpuFormat format, LnvGpuColorSpace color_space, const char *fn)
{
    bool ok;
    if (color_space > LNV_GPU_COLOR_SPACE_SCRGB_LINEAR) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: unknown color space %u", fn, (unsigned)color_space);
    }
    if (color_space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR) ok = format == LNV_GPU_FORMAT_RGBA16_FLOAT;
    else if (color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3) ok = format == LNV_GPU_FORMAT_BGRA8_UNORM || format == LNV_GPU_FORMAT_RGBA8_UNORM;
    else ok = lnv_gpu_swapchain_format_ok_(format);
    if (format != LNV_GPU_FORMAT_UNDEFINED && !ok) {
        const LnvGpuFormatInfo *info = lnv_gpu_format_info(format);
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: %s does not go with color space %u", fn,
                             info != NULL ? info->name : "an unknown format", (unsigned)color_space);
    }
    if (color_space != LNV_GPU_COLOR_SPACE_SRGB && dev->be->swapchain_set_color_space == NULL) {
        return lnv_gpu_fail_(dev, LNV_ERR_UNSUPPORTED, "%s: the %s backend has no color space but sRGB", fn, dev->be->name);
    }
    return LNV_OK;
}

LnvResult lnv_gpu_swapchain_apply_color_space_(LnvGpuDevice *dev, LnvGpuNative native, LnvGpuFormat format,
                                               LnvGpuColorSpace color_space, LnvGpuFormat *out_format)
{
    LnvGpuFormat chosen = LNV_GPU_FORMAT_UNDEFINED;
    LnvResult r;
    if (dev->be->swapchain_set_color_space == NULL) return LNV_ERR_UNSUPPORTED;
    if (format == LNV_GPU_FORMAT_UNDEFINED && color_space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR) format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    r = dev->be->swapchain_set_color_space(dev->be_self, native, format, color_space, &chosen);
    if (r == LNV_OK && !lnv_gpu_swapchain_format_ok_(chosen)) r = LNV_ERR_INVALID_DATA;
    if (r == LNV_OK) *out_format = chosen;
    return r;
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
    d = lnv_gpu_swapchain_desc_default();
    d.surface = desc->surface;
    d.width = desc->width;
    d.height = desc->height;
    d.format = desc->format;
    d.present_mode = desc->present_mode;
    d.debug_name = desc->debug_name;
    if (LNV_DESC_HAS(desc, LnvGpuSwapchainDesc, alpha_mode)) {
        d.alpha_mode = desc->alpha_mode;
    }
    if (LNV_DESC_HAS(desc, LnvGpuSwapchainDesc, color_space)) {
        d.color_space = desc->color_space;
    }
    if (!lnv_native_surface_is_valid(&d.surface)) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: a %s surface without the handles that kind requires", fn,
                             lnv_native_surface_kind_name(d.surface.kind));
    }
    if (d.width == 0 || d.height == 0 || d.width > device->caps.max_texture_2d || d.height > device->caps.max_texture_2d) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: size %ux%u must be 1..%u in each dimension", fn,
                             (unsigned)d.width, (unsigned)d.height, (unsigned)device->caps.max_texture_2d);
    }
    if (d.format != LNV_GPU_FORMAT_UNDEFINED && !lnv_gpu_swapchain_format_ok_(d.format)) {
        const LnvGpuFormatInfo *info = lnv_gpu_format_info(d.format);
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: %s cannot be presented", fn,
                             info != NULL ? info->name : "an unknown format");
    }
    if (d.present_mode >= LNV_GPU_PRESENT_MODE_COUNT_) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown present mode %u", fn, (unsigned)d.present_mode);
    }
    if (!(device->caps.present_modes & (1u << d.present_mode))) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: present mode %u is not supported by this device", fn,
                             (unsigned)d.present_mode);
    }
    if (d.alpha_mode > LNV_GPU_ALPHA_PREMULTIPLIED) {
        return lnv_gpu_fail_(device, LNV_ERR_INVALID_ARGUMENT, "%s: unknown alpha_mode %u", fn,
                             (unsigned)d.alpha_mode);
    }
    if (d.alpha_mode == LNV_GPU_ALPHA_PREMULTIPLIED &&
        (device->caps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) == 0u) {
        return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED,
                             "%s: LNV_GPU_ALPHA_PREMULTIPLIED is not supported by this device", fn);
    }
    r = lnv_gpu_check_color_space_(device, d.format, d.color_space, fn);
    if (r != LNV_OK) return r;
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
    {
        LnvGpuFormat chosen_format = LNV_GPU_FORMAT_UNDEFINED;
        LnvGpuSwapchainDesc first = d;   /* backends make sRGB swapchains; other colour spaces are set afterwards */
        if (d.color_space != LNV_GPU_COLOR_SPACE_SRGB) {
            first.format = LNV_GPU_FORMAT_UNDEFINED;
            first.color_space = LNV_GPU_COLOR_SPACE_SRGB;
        }
        lnv_gpu_backend_begin_(device);
        r = device->be->swapchain_create(device->be_self, &first, &sc->native, &chosen_format);
        if (r == LNV_OK && (sc->native == 0 || !lnv_gpu_swapchain_format_ok_(chosen_format))) r = LNV_ERR_INVALID_DATA;
        if (r == LNV_OK && d.color_space != LNV_GPU_COLOR_SPACE_SRGB) {
            r = lnv_gpu_swapchain_apply_color_space_(device, sc->native, d.format, d.color_space, &chosen_format);
        }
        if (r != LNV_OK && sc->native != 0) device->be->swapchain_destroy(device->be_self, sc->native);
        if (r != LNV_OK) {
            (void)lnv_handle_table_release(&device->textures, id);
            lnv_free(device->allocator, sc, sizeof(LnvGpuSwapchain), LNV_ALIGNOF(LnvGpuSwapchain));
            return lnv_gpu_backend_result_(device, r, fn);
        }
        d.format = chosen_format;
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
    lnv_atomic_store_u32(&sc->format, (uint32_t)d.format, LNV_ORDER_RELEASE);
    sc->next = device->swapchains;
    device->swapchains = sc;
    *out_swapchain = sc;
    return LNV_OK;
}

static bool lnv_gpu_cmd_refs_swapchain_img_(const LnvGpuCommandBuffer *cmd, uint64_t tex_id, LnvGpuNative img_native)
{
    uint32_t k;
    size_t i;
    for (k = 0; k < cmd->pass_count; ++k) {
        if (cmd->pass_textures[k] == tex_id || cmd->pass_resolve_textures[k] == tex_id) return true;
    }
    if (img_native == 0) return false;
    for (i = 0; i < cmd->cmds.count; ++i) {
        const LnvGpuCmd *c = LNV_VEC_AT(&cmd->cmds, LnvGpuCmd, i);
        if (c->type == LNV_GPU_CMD_BEGIN_PASS) {
            for (k = 0; k < c->u.begin_pass.count; ++k) {
                if (c->u.begin_pass.attachments[k].texture == img_native ||
                    c->u.begin_pass.attachments[k].resolve_texture == img_native) {
                    return true;
                }
            }
        } else if (c->type == LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE || c->type == LNV_GPU_CMD_COPY_TEXTURE_TO_BUFFER) {
            if (c->u.copy_texture.texture == img_native) return true;
        } else if (c->type == LNV_GPU_CMD_COPY_TEXTURE) {
            if (c->u.copy_tex_to_tex->src == img_native || c->u.copy_tex_to_tex->dst == img_native) return true;
        }
    }
    return false;
}

void lnv_gpu_swapchain_destroy(LnvGpuSwapchain *swapchain)
{
    LnvGpuDevice *dev;
    LnvGpuSwapchain **link;
    LnvGpuTextureRec_ *img;
    LnvGpuNative img_native;
    uint64_t wait_target;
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
    img = lnv_gpu_swapchain_image_(swapchain);
    img_native = img != NULL ? img->native : 0;
    if (dev->in_frame) {
        uint32_t ci;
        for (ci = 0; ci < LNV_GPU_MAX_COMMAND_BUFFERS; ++ci) {
            LnvGpuCommandBuffer *cmd = &dev->cmd_pool[ci];
            if (cmd->in_use && cmd->error == LNV_OK &&
                lnv_gpu_cmd_refs_swapchain_img_(cmd, swapchain->image.id, img_native)) {
                cmd->error = LNV_ERR_STALE_HANDLE;
            }
        }
    }
    for (link = &dev->swapchains; *link != NULL; link = &(*link)->next) {
        if (*link == swapchain) {
            *link = swapchain->next;
            break;
        }
    }
    (void)lnv_handle_table_release(&dev->textures, swapchain->image.id);
    /* Swapchains bind borrowed host window/view handles (gpu.h: surface must stay valid until
     * swapchain destroy). Wait synchronously for prior frames and release immediately rather than
     * deferring across frames (KI-152). */
    wait_target = dev->in_frame ? dev->last_ended : lnv_gpu_retire_frame_(dev);
    if (wait_target > dev->completed && !lnv_gpu_lost_(dev)) {
        (void)lnv_gpu_wait_frame_(dev, wait_target);
    }
    lnv_gpu_release_native_(dev, LNV_GPU_OBJECT_SWAPCHAIN, swapchain->native);
    lnv_free(dev->allocator, swapchain, sizeof(LnvGpuSwapchain), LNV_ALIGNOF(LnvGpuSwapchain));
}

LnvGpuFormat lnv_gpu_swapchain_format(const LnvGpuSwapchain *swapchain)
{
    return swapchain != NULL ? (LnvGpuFormat)lnv_atomic_load_u32(&swapchain->format, LNV_ORDER_ACQUIRE)
                             : LNV_GPU_FORMAT_UNDEFINED;
}

/* The images of `swapchain` can be replaced only outside a frame. */
static LnvResult lnv_gpu_enter_to_change_(const LnvGpuSwapchain *swapchain, const char *fn)
{
    const LnvGpuDevice *dev = swapchain->device;
    LnvResult r = lnv_gpu_enter_(dev, fn);
    if (r != LNV_OK || !dev->in_frame) return r;
    if (swapchain->acquired && swapchain->acquired_frame == dev->frame) {
        return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: '%s' has an acquired image; present it first", fn, swapchain->name);
    }
    return lnv_gpu_fail_(dev, LNV_ERR_PRECONDITION, "%s: cannot change '%s' inside a frame", fn, swapchain->name);
}

uint32_t lnv_gpu_surface_color_spaces(LnvGpuDevice *device, const LnvNativeSurface *surface)
{
    const uint32_t srgb = 1u << LNV_GPU_COLOR_SPACE_SRGB;
    const uint32_t known = srgb | (1u << LNV_GPU_COLOR_SPACE_DISPLAY_P3) | (1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    const LnvGpuSwapchain *sc;
    LnvGpuNative native = 0;
    if (device == NULL || surface == NULL || device->be->surface_color_spaces == NULL || lnv_gpu_lost_(device) ||
        lnv_context_check_thread(device->ctx) != LNV_OK || !lnv_native_surface_is_valid(surface)) {
        return srgb;
    }
    for (sc = device->swapchains; sc != NULL && native == 0; sc = sc->next) {
        const LnvNativeSurface *s = &sc->desc.surface;
        if (s->kind == surface->kind && s->window == surface->window && s->window_id == surface->window_id && s->layer == surface->layer) {
            native = sc->native;
        }
    }
    return srgb | (device->be->surface_color_spaces(device->be_self, surface, native) & known);
}

LnvResult lnv_gpu_swapchain_set_color_space(LnvGpuSwapchain *swapchain, LnvGpuFormat format, LnvGpuColorSpace color_space)
{
    static const char fn[] = "lnv_gpu_swapchain_set_color_space";
    LnvGpuDevice *dev;
    LnvGpuTextureRec_ *img;
    LnvGpuFormat chosen = LNV_GPU_FORMAT_UNDEFINED;
    LnvResult r;
    LNV_VERIFY_ARG(swapchain != NULL);
    dev = swapchain->device;
    r = lnv_gpu_enter_to_change_(swapchain, fn);
    if (r != LNV_OK) return r;
    r = lnv_gpu_check_color_space_(dev, format, color_space, fn);
    if (r != LNV_OK) return r;
    if (color_space == swapchain->desc.color_space && (format == LNV_GPU_FORMAT_UNDEFINED || format == swapchain->desc.format)) return LNV_OK;
    lnv_gpu_backend_begin_(dev);
    r = lnv_gpu_swapchain_apply_color_space_(dev, swapchain->native, format, color_space, &chosen);
    if (r != LNV_OK) {
        LnvResult failed = lnv_gpu_backend_result_(dev, r, fn);
        /* The images may be gone although the format is as before: make them anew, or say that somebody has to. */
        if (r != LNV_ERR_UNSUPPORTED && !lnv_gpu_lost_(dev) && swapchain->width != 0u &&
            dev->be->swapchain_resize(dev->be_self, swapchain->native, swapchain->width, swapchain->height) != LNV_OK) {
            swapchain->needs_resize = true;
        }
        return failed;
    }
    swapchain->needs_resize = false;
    swapchain->acquired = false;
    swapchain->desc.format = chosen;
    swapchain->desc.color_space = color_space;
    lnv_atomic_store_u32(&swapchain->format, (uint32_t)chosen, LNV_ORDER_RELEASE);
    img = lnv_gpu_swapchain_image_(swapchain);
    if (img != NULL) img->desc.format = chosen;
    return LNV_OK;
}

LnvResult lnv_gpu_swapchain_resize(LnvGpuSwapchain *swapchain, uint32_t width, uint32_t height)
{
    static const char fn[] = "lnv_gpu_swapchain_resize";
    LnvGpuDevice *dev;
    LnvResult r;
    LNV_VERIFY_ARG(swapchain != NULL);
    dev = swapchain->device;
    r = lnv_gpu_enter_to_change_(swapchain, fn);
    if (r != LNV_OK) return r;
    if ((width == 0) != (height == 0) || width > dev->caps.max_texture_2d || height > dev->caps.max_texture_2d) {
        return lnv_gpu_fail_(dev, LNV_ERR_INVALID_ARGUMENT, "%s: size %ux%u must be 0x0 or 1..%u in each dimension", fn,
                             (unsigned)width, (unsigned)height, (unsigned)dev->caps.max_texture_2d);
    }
    if (!swapchain->needs_resize && width == swapchain->width && height == swapchain->height) return LNV_OK;
    lnv_gpu_backend_begin_(dev);
    r = dev->be->swapchain_resize(dev->be_self, swapchain->native, width, height);
    if (r != LNV_OK) {
        swapchain->needs_resize = true;
        swapchain->acquired = false;
        return lnv_gpu_backend_result_(dev, r, fn);
    }
    swapchain->needs_resize = false;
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

static uint32_t g_lnv_gpu_acquire_wait_ms_ = 1000u;
uint32_t lnv_gpu_acquire_wait_ms_(void) { return g_lnv_gpu_acquire_wait_ms_; }
void lnv_gpu_set_acquire_wait_for_test_(uint32_t ms) { g_lnv_gpu_acquire_wait_ms_ = ms; }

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
    if (swapchain->width == 0 || swapchain->needs_resize) return LNV_ERR_BUSY;   /* minimized or awaiting resize retry */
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
    r = lnv_gpu_backend_result_(dev, dev->be->swapchain_present(dev->be_self, swapchain->native), fn);
    if (r == LNV_OK) swapchain->present_count++;
    return r;
}

uint64_t lnv_gpu_swapchain_present_count(const LnvGpuSwapchain *swapchain)
{
    return swapchain != NULL ? swapchain->present_count : 0u;
}

LnvResult lnv_gpu_swapchain_set_present_feedback(LnvGpuSwapchain *swapchain, bool enabled)
{
    static const char fn[] = "lnv_gpu_swapchain_set_present_feedback";
    LnvGpuDevice *dev;
    LnvResult r;
    LNV_VERIFY_ARG(swapchain != NULL);
    dev = swapchain->device;
    r = lnv_gpu_enter_(dev, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(dev->be, LnvGpuBackendInterface, swapchain_poll_present_feedback) ||
        dev->be->swapchain_set_present_feedback == NULL || dev->be->swapchain_poll_present_feedback == NULL) {
        if (!enabled && !swapchain->feedback_enabled) return LNV_OK;
        return LNV_ERR_UNSUPPORTED;
    }
    if (swapchain->feedback_enabled == enabled) return LNV_OK;
    lnv_gpu_backend_begin_(dev);
    r = dev->be->swapchain_set_present_feedback(dev->be_self, swapchain->native, enabled, swapchain->present_count);
    if (r == LNV_ERR_UNSUPPORTED) {
        if (!enabled && !swapchain->feedback_enabled) return LNV_OK;
        return LNV_ERR_UNSUPPORTED;
    }
    r = lnv_gpu_backend_result_(dev, r, fn);
    if (r == LNV_OK) swapchain->feedback_enabled = enabled;
    return r;
}

uint32_t lnv_gpu_swapchain_poll_present_feedback(LnvGpuSwapchain *swapchain,
                                                 LnvGpuPresentFeedback *out, uint32_t capacity)
{
    LnvGpuDevice *dev;
    if (swapchain == NULL || out == NULL || capacity == 0u || !swapchain->feedback_enabled) return 0u;
    dev = swapchain->device;
    if (lnv_context_check_thread(dev->ctx) != LNV_OK || lnv_gpu_lost_(dev)) return 0u;
    if (!LNV_DESC_HAS(dev->be, LnvGpuBackendInterface, swapchain_poll_present_feedback) ||
        dev->be->swapchain_poll_present_feedback == NULL) {
        return 0u;
    }
    return dev->be->swapchain_poll_present_feedback(dev->be_self, swapchain->native, out, capacity);
}

#if defined(LNV_PLATFORM_LINUX)
typedef int (*LnvGpuX11ErrFn_)(void *dpy, void *ev);
typedef struct LnvGpuXWinAttr_ {
    int x, y, width, height, border_width, depth;
    void *visual;
    unsigned char pad[256];
} LnvGpuXWinAttr_;
typedef void *(*LnvGpuXOpenFn_)(const char *);
typedef int (*LnvGpuXCloseFn_)(void *);
typedef int (*LnvGpuXAttrsFn_)(void *, unsigned long, LnvGpuXWinAttr_ *);
typedef unsigned long (*LnvGpuXVisIdFn_)(void *);
typedef int (*LnvGpuXSyncFn_)(void *, int);
typedef LnvGpuX11ErrFn_ (*LnvGpuXSetErrFn_)(LnvGpuX11ErrFn_);

static LnvAtomicPtr g_lnv_gpu_x11_trap_dpy_;
static LnvAtomicU32 g_lnv_gpu_x11_trap_err_;
static LnvAtomicU64 g_lnv_gpu_x11_trap_prev_;

static LnvGpuX11ErrFn_ lnv_gpu_x11_load_prev_(void)
{
    uint64_t raw = lnv_atomic_load_u64(&g_lnv_gpu_x11_trap_prev_, LNV_ORDER_ACQUIRE);
    LnvGpuX11ErrFn_ fn = NULL;
    LNV_STATIC_ASSERT(sizeof(fn) <= sizeof(raw), "X11 error handler pointer fits in uint64_t");
    memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

static void lnv_gpu_x11_store_prev_(LnvGpuX11ErrFn_ fn)
{
    uint64_t raw = 0u;
    memcpy(&raw, &fn, sizeof(fn));
    lnv_atomic_store_u64(&g_lnv_gpu_x11_trap_prev_, raw, LNV_ORDER_RELEASE);
}

static int lnv_gpu_x11_trap_(void *dpy, void *ev)
{
    LnvGpuX11ErrFn_ prev = lnv_gpu_x11_load_prev_();
    if (dpy == NULL || dpy != lnv_atomic_load_ptr(&g_lnv_gpu_x11_trap_dpy_, LNV_ORDER_ACQUIRE)) {
        return prev != NULL ? prev(dpy, ev) : 0;
    }
    lnv_atomic_store_u32(&g_lnv_gpu_x11_trap_err_, 1u, LNV_ORDER_RELEASE);
    return 0;
}

static LnvOnce g_lnv_gpu_x11_once_ = LNV_ONCE_INIT;
static LnvGpuXOpenFn_ g_lnv_gpu_x11_open_ = NULL;
static LnvGpuXCloseFn_ g_lnv_gpu_x11_close_ = NULL;
static LnvGpuXAttrsFn_ g_lnv_gpu_x11_attrs_ = NULL;
static LnvGpuXVisIdFn_ g_lnv_gpu_x11_vid_ = NULL;
static LnvGpuXSyncFn_ g_lnv_gpu_x11_sync_ = NULL;
static LnvGpuXSetErrFn_ g_lnv_gpu_x11_set_err_ = NULL;

static void lnv_gpu_x11_probe_(void *user)
{
    void *lib;
    LNV_UNUSED(user);
    lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (lib != NULL) {
        void *s;
        s = dlsym(lib, "XOpenDisplay"); memcpy(&g_lnv_gpu_x11_open_, &s, sizeof(s));
        s = dlsym(lib, "XCloseDisplay"); memcpy(&g_lnv_gpu_x11_close_, &s, sizeof(s));
        s = dlsym(lib, "XGetWindowAttributes"); memcpy(&g_lnv_gpu_x11_attrs_, &s, sizeof(s));
        s = dlsym(lib, "XVisualIDFromVisual"); memcpy(&g_lnv_gpu_x11_vid_, &s, sizeof(s));
        s = dlsym(lib, "XSync"); memcpy(&g_lnv_gpu_x11_sync_, &s, sizeof(s));
        s = dlsym(lib, "XSetErrorHandler"); memcpy(&g_lnv_gpu_x11_set_err_, &s, sizeof(s));
    }
}

bool lnv_gpu_x11_window_visual_depth32_(void *dpy, uint64_t win_id, unsigned long *out_visual_id)
{
    void *use_dpy = dpy;
    bool own_dpy = false;
    LnvGpuXWinAttr_ wa;
    LnvGpuX11ErrFn_ before, prev_saved;
    int rc = 0;
    bool ok = false;

    if (out_visual_id != NULL) *out_visual_id = 0ul;
    if (win_id == 0u) return false;
    lnv_once(&g_lnv_gpu_x11_once_, lnv_gpu_x11_probe_, NULL);
    if (g_lnv_gpu_x11_attrs_ == NULL || g_lnv_gpu_x11_sync_ == NULL || g_lnv_gpu_x11_set_err_ == NULL) return false;
    if (out_visual_id != NULL && g_lnv_gpu_x11_vid_ == NULL) return false;
    if (use_dpy == NULL) {
        if (g_lnv_gpu_x11_open_ == NULL || g_lnv_gpu_x11_close_ == NULL) return false;
        use_dpy = g_lnv_gpu_x11_open_(NULL);
        if (use_dpy == NULL) return false;
        own_dpy = true;
    }

    (void)g_lnv_gpu_x11_sync_(use_dpy, 0);
    lnv_atomic_store_u32(&g_lnv_gpu_x11_trap_err_, 0u, LNV_ORDER_RELAXED);
    before = g_lnv_gpu_x11_set_err_(lnv_gpu_x11_trap_);
    if (before != lnv_gpu_x11_trap_) lnv_gpu_x11_store_prev_(before);
    lnv_atomic_store_ptr(&g_lnv_gpu_x11_trap_dpy_, use_dpy, LNV_ORDER_RELEASE);

    memset(&wa, 0, sizeof(wa));
    rc = g_lnv_gpu_x11_attrs_(use_dpy, (unsigned long)win_id, &wa);
    (void)g_lnv_gpu_x11_sync_(use_dpy, 0);

    prev_saved = lnv_gpu_x11_load_prev_();
    lnv_atomic_store_ptr(&g_lnv_gpu_x11_trap_dpy_, NULL, LNV_ORDER_RELEASE);
    (void)g_lnv_gpu_x11_set_err_(prev_saved != NULL ? prev_saved : before);

    if (lnv_atomic_load_u32(&g_lnv_gpu_x11_trap_err_, LNV_ORDER_ACQUIRE) == 0u &&
        rc != 0 && wa.depth == 32 && wa.visual != NULL) {
        if (out_visual_id != NULL) *out_visual_id = g_lnv_gpu_x11_vid_(wa.visual);
        ok = true;
    }
    if (own_dpy) (void)g_lnv_gpu_x11_close_(use_dpy);
    return ok;
}
#endif
