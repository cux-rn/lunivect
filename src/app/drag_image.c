/*
 * Lunivect App - the picture of a drag for the system (RFC-0040 §3.4).
 * SPDX-License-Identifier: MIT
 */
#include "drag_image.h"
#include "lunivect/ui_drag.h"

#include <math.h>
#include <string.h>

void lnv_app_drag_image_drop_(LnvAppDragImage_ *im)
{
    if (im->device != NULL) {                /* what is not there, or belonged to a lost device, does not matter */
        lnv_gpu_texture_destroy(im->device, im->texture);
        lnv_gpu_buffer_destroy(im->device, im->pixels);
    }
    memset(im, 0, sizeof(*im));
}

void lnv_app_drag_image_tidy_(LnvAppDragImage_ *im, bool gone)
{
    if (gone || lnv_ui_draw_drag_image(im->ui, NULL, NULL, NULL) != LNV_OK) lnv_app_drag_image_drop_(im);
}

void lnv_app_drag_image_want_(LnvAppDragImage_ *im, LnvGpuDevice *device, LnvUi *ui, LnvViewportId viewport)
{
    lnv_app_drag_image_drop_(im);
    im->device = device;
    im->ui = ui;
    im->viewport = viewport;
}

static LnvResult lnv_app_drag_image_make_(LnvAppDragImage_ *im, LnvVec2 size, float scale)
{
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
    LnvResult r;
    im->width = (uint32_t)fminf(ceilf(size.x * scale), (float)LNV_APP_DRAG_IMAGE_MAX_);
    im->height = (uint32_t)fminf(ceilf(size.y * scale), (float)LNV_APP_DRAG_IMAGE_MAX_);
    im->pitch = (im->width * 4u + LNV_GPU_COPY_PITCH_ALIGNMENT - 1u) / LNV_GPU_COPY_PITCH_ALIGNMENT * LNV_GPU_COPY_PITCH_ALIGNMENT;
    td.format = im->format;
    td.width = im->width;
    td.height = im->height;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.debug_name = "drag image";
    r = lnv_gpu_texture_create(im->device, &td, NULL, &im->texture);
    if (r != LNV_OK) return r;
    bd.byte_size = (uint64_t)im->pitch * im->height;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "drag image";
    return lnv_gpu_buffer_create(im->device, &bd, NULL, &im->pixels);
}

void lnv_app_drag_image_draw_(LnvAppDragImage_ *im, LnvRender2D *render2d, LnvGpuCommandBuffer *cmd, LnvGpuFormat format, float scale)
{
    LnvRender2DTarget rt;
    LnvGpuTextureRegion all;
    LnvCanvas *canvas = NULL;
    LnvVec2 size, hotspot;
    LnvResult r, drawn;
    if (im->ui == NULL || (im->frame != 0u && im->generation == lnv_gpu_device_generation(im->device))) return;
    lnv_app_drag_image_want_(im, im->device, im->ui, im->viewport);
    r = lnv_ui_draw_drag_image(im->ui, NULL, &size, &hotspot);
    if (r == LNV_OK && !(size.x > 0.0f && size.y > 0.0f)) r = LNV_ERR_NOT_FOUND;
    if (r == LNV_OK) {
        const float most = (float)LNV_APP_DRAG_IMAGE_MAX_ / fmaxf(size.x, size.y);
        const float s = fminf(scale, most);  /* on a screen with a high resolution it can be smaller than in the window */
        /* Not _SRGB: that would multiply with alpha before the encoding, and Windows wants it the other way round. */
        const bool bgra = format == LNV_GPU_FORMAT_BGRA8_UNORM || format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
        im->format = bgra ? LNV_GPU_FORMAT_BGRA8_UNORM : LNV_GPU_FORMAT_RGBA8_UNORM;
        im->hotspot = lnv_vec2(hotspot.x * s, hotspot.y * s);
        r = lnv_app_drag_image_make_(im, size, s);
        memset(&rt, 0, sizeof(rt));          /* clear_color: nothing at all */
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = im->texture;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.content_scale = s;
        if (r == LNV_OK) r = lnv_render2d_begin(render2d, &rt, &canvas);
        if (r == LNV_OK) {
            drawn = lnv_ui_draw_drag_image(im->ui, canvas, NULL, NULL);
            if (drawn == lnv_canvas_error(canvas)) drawn = LNV_OK;   /* it is in the log; the rest is drawn */
            r = lnv_render2d_end(render2d, canvas, cmd);
            if (r == LNV_OK) r = drawn;
        }
    }
    if (r != LNV_OK) {                       /* what has gone wrong is in the log */
        lnv_app_drag_image_drop_(im);
        return;
    }
    memset(&all, 0, sizeof(all));
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, im->texture, &all, im->pixels, 0u, im->pitch);
    im->frame = lnv_gpu_current_frame(im->device);
    im->generation = lnv_gpu_device_generation(im->device);
}

uint8_t *lnv_app_drag_image_read_(const LnvAppDragImage_ *im, const LnvAllocator *alloc, size_t *out_bytes)
{
    const size_t bytes = (size_t)im->pitch * im->height;
    const uint32_t red = im->format == LNV_GPU_FORMAT_BGRA8_UNORM ? 2u : 0u;
    uint8_t *mem;
    uint32_t x, y, c;
    if (im->ui == NULL || im->frame == 0u || im->generation != lnv_gpu_device_generation(im->device) ||
        lnv_gpu_completed_frame(im->device) < im->frame) {
        return NULL;
    }
    mem = (uint8_t *)lnv_alloc(alloc, bytes, 1u);
    if (mem == NULL) return NULL;
    if (lnv_gpu_buffer_read(im->device, im->pixels, 0u, mem, (uint64_t)bytes) != LNV_OK) {
        lnv_free(alloc, mem, bytes, 1u);
        return NULL;
    }
    for (y = 0u; y < im->height; ++y) {      /* without the gaps between the rows, from the front: never over what is still to be read */
        const uint8_t *from = mem + (size_t)y * im->pitch;
        uint8_t *to = mem + (size_t)y * im->width * 4u;
        for (x = 0u; x < im->width; ++x, from += 4, to += 4) {
            const uint32_t px[4] = { from[red], from[1], from[2u - red], from[3] };
            for (c = 0u; c < 3u; ++c) {      /* it is multiplied with its alpha */
                const uint32_t v = px[3] > 0u ? (px[c] * 255u + px[3] / 2u) / px[3] : 0u;
                to[c] = (uint8_t)(v < 255u ? v : 255u);
            }
            to[3] = (uint8_t)px[3];
        }
    }
    *out_bytes = bytes;
    return mem;
}
