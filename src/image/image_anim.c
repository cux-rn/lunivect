/*
 * Lunivect Image - frame-by-frame composited animation decoder (RFC-0049 §3).
 * SPDX-License-Identifier: MIT
 */
#include "image_color.h"

#include <string.h>

static void lnv_anim_clear_rect_(uint8_t *buf, uint32_t canvas_w, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t row;
    if (w == 0u || h == 0u) return;
    for (row = 0u; row < h; ++row) {
        memset(buf + ((size_t)(y + row) * (size_t)canvas_w + (size_t)x) * 4u, 0, (size_t)w * 4u);
    }
}

static void lnv_anim_copy_rect_(uint8_t *dst, const uint8_t *src, uint32_t canvas_w,
                                uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t row;
    if (w == 0u || h == 0u) return;
    for (row = 0u; row < h; ++row) {
        size_t off = ((size_t)(y + row) * (size_t)canvas_w + (size_t)x) * 4u;
        memcpy(dst + off, src + off, (size_t)w * 4u);
    }
}

/* From the canvas to what the frames show. */
static void lnv_anim_show_rect_(const LnvImageAnimation *a, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    const bool premultiply = a->alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED;
    uint32_t row;
    if (w == 0u || h == 0u || a->out_buf == NULL) return;
    for (row = 0u; row < h; ++row) {
        const size_t off = ((size_t)(y + row) * (size_t)a->info.width + (size_t)x) * 4u;
        if (a->conv != NULL) {
            a->color->convert(a->conv, a->canvas + off, a->out_buf + off, w, premultiply);
        } else {
            memcpy(a->out_buf + off, a->canvas + off, (size_t)w * 4u);
            lnv_image_premultiply_rgba8(a->out_buf + off, (size_t)w);
        }
    }
}

static void lnv_anim_rect_union_(uint32_t ax, uint32_t ay, uint32_t aw, uint32_t ah,
                                 uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh,
                                 uint32_t max_w, uint32_t max_h,
                                 uint32_t *ox, uint32_t *oy, uint32_t *ow, uint32_t *oh)
{
    uint32_t x0, y0, x1, y1;
    bool a_empty = (aw == 0u || ah == 0u);
    bool b_empty = (bw == 0u || bh == 0u);
    if (a_empty && b_empty) {
        *ox = 0u; *oy = 0u; *ow = 0u; *oh = 0u;
        return;
    }
    if (a_empty) {
        x0 = bx; y0 = by; x1 = bx + bw; y1 = by + bh;
    } else if (b_empty) {
        x0 = ax; y0 = ay; x1 = ax + aw; y1 = ay + ah;
    } else {
        uint32_t ax1 = ax + aw, ay1 = ay + ah;
        uint32_t bx1 = bx + bw, by1 = by + bh;
        x0 = ax < bx ? ax : bx;
        y0 = ay < by ? ay : by;
        x1 = ax1 > bx1 ? ax1 : bx1;
        y1 = ay1 > by1 ? ay1 : by1;
    }
    if (x0 > max_w) x0 = max_w;
    if (y0 > max_h) y0 = max_h;
    if (x1 > max_w) x1 = max_w;
    if (y1 > max_h) y1 = max_h;
    *ox = x0;
    *oy = y0;
    *ow = x1 > x0 ? (x1 - x0) : 0u;
    *oh = y1 > y0 ? (y1 - y0) : 0u;
}

static LnvResult lnv_anim_alloc_(LnvContext *ctx, const void *data, size_t size, const LnvImageAnimationDesc *dd,
                                 const LnvImageAnimationInfo *info, const LnvImageAnimOps_ *ops,
                                 size_t driver_size, LnvImageAnimation **out_anim)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    size_t row = 0u, bytes = 0u;
    LnvImageAnimation *a = NULL;
    LnvResult r;

    *out_anim = NULL;
    r = lnv_image_check_dims_(ctx, "lnv_image_animation_create", info->width, info->height, &dd->limits,
                              LNV_IMAGE_ANIMATION_DEFAULT_MAX_DIMENSION, LNV_IMAGE_ANIMATION_DEFAULT_MAX_PIXELS,
                              &row, &bytes);
    if (r != LNV_OK) return r;

    a = (LnvImageAnimation *)lnv_alloc(alloc, sizeof(*a), LNV_ALIGNOF(LnvImageAnimation));
    if (a == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory");
    }
    memset(a, 0, sizeof(*a));
    a->ctx = ctx;
    a->alloc = alloc;
    a->data = (const uint8_t *)data;
    a->data_size = size;
    a->info = *info;
    a->alpha = dd->alpha;
    a->stride = (uint32_t)row;
    a->canvas_bytes = bytes;
    a->ops = ops;
    a->driver_size = driver_size;

    a->canvas = (uint8_t *)lnv_alloc(alloc, bytes, 16u);
    if (a->canvas == NULL) {
        lnv_image_animation_destroy(a);
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (canvas)");
    }
    memset(a->canvas, 0, bytes);

    if (dd->color != NULL) {
        LnvImageConvInfo_ conv_info;
        a->color = dd->color->ops;
        r = a->color->open(ctx, "lnv_image_animation_create", data, size, &a->conv, &conv_info);
        if (r != LNV_OK) {
            lnv_image_animation_destroy(a);
            return r;
        }
    }
    if (dd->alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED || a->conv != NULL) {
        a->out_buf = (uint8_t *)lnv_alloc(alloc, bytes, 16u);
        if (a->out_buf == NULL) {
            lnv_image_animation_destroy(a);
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (frame)");
        }
        memset(a->out_buf, 0, bytes);
    }

    if (driver_size > 0u) {
        a->driver = lnv_alloc(alloc, driver_size, LNV_IMAGE_DECODER_ALIGN_);
        if (a->driver == NULL) {
            lnv_image_animation_destroy(a);
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (driver)");
        }
        memset(a->driver, 0, driver_size);
    }

    *out_anim = a;
    return LNV_OK;
}

/* Decode frame 0 eagerly during create so corrupt frame 0 fails lnv_image_animation_create (RFC-0049 §3). */
static LnvResult lnv_anim_finish_create_(LnvImageAnimation *a)
{
    LnvImageAnimFrameMeta_ meta;
    LnvResult r;
    memset(&meta, 0, sizeof(meta));
    r = a->ops->next_header(a, &meta);
    if (r == LNV_ERR_NOT_FOUND) {
        return lnv_context_fail(a->ctx, LNV_ERR_INVALID_DATA, "lnv_image_animation_create: image has no frames");
    }
    if (r != LNV_OK) return r;
    if (meta.disposal == LNV_IMAGE_DISPOSE_PREVIOUS_) meta.disposal = LNV_IMAGE_DISPOSE_BACKGROUND_;
    memset(a->canvas, 0, a->canvas_bytes);
    r = a->ops->decode_frame(a, &meta);
    if (r != LNV_OK) return r;
    lnv_anim_show_rect_(a, 0u, 0u, a->info.width, a->info.height);
    a->frame0_meta = meta;
    a->frame0_ready = true;
    a->has_prev_frame = false;
    a->ended = false;
    a->next_index = 0u;
    return LNV_OK;
}

LnvResult lnv_image_animation_create(LnvContext *ctx, const void *data, size_t size,
                                     const LnvImageAnimationDesc *desc, LnvImageAnimation **out_animation)
{
    static const char fn[] = "lnv_image_animation_create";
    LnvImageAnimationDesc dd = lnv_image_animation_desc_default();
    LnvImageAnimationInfo info;
    const LnvImageAnimOps_ *ops = NULL;
    size_t driver_size = 0u;
    LnvImageAnimation *a = NULL;
    LnvImageFormat fmt;
    uint32_t i;
    LnvResult r;

    LNV_VERIFY_ARG(out_animation != NULL);
    *out_animation = NULL;
    LNV_VERIFY_ARG(ctx != NULL && (data != NULL || size == 0u));

    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(uint32_t)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
        }
        if (LNV_DESC_HAS(desc, LnvImageAnimationDesc, alpha)) dd.alpha = desc->alpha;
        if (LNV_DESC_HAS(desc, LnvImageAnimationDesc, limits)) dd.limits = desc->limits;
        if (LNV_DESC_HAS(desc, LnvImageAnimationDesc, codec_count)) {
            dd.codecs = desc->codecs;
            dd.codec_count = desc->codec_count;
        }
        if (LNV_DESC_HAS(desc, LnvImageAnimationDesc, color)) dd.color = desc->color;
    }
    if (dd.color != NULL && dd.color->wide) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: frames have 8 bits: use lnv_image_color_srgb()", fn);
    }
    if (dd.alpha > LNV_IMAGE_ALPHA_PREMULTIPLIED) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown alpha mode %u", fn, (unsigned)dd.alpha);
    }
    if (dd.codec_count > LNV_IMAGE_MAX_CODECS_ || (dd.codec_count > 0u && dd.codecs == NULL)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec list (%u)", fn, (unsigned)dd.codec_count);
    }
    for (i = 0u; i < dd.codec_count; ++i) {
        if (dd.codecs[i] == NULL || dd.codecs[i]->magic != LNV_IMAGE_CODEC_MAGIC_) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid codec entry at index %u", fn, (unsigned)i);
        }
    }

    memset(&info, 0, sizeof(info));
    fmt = lnv_image_detect(data, size);
    if (fmt == LNV_IMAGE_FORMAT_PNG) {
        r = lnv_image_png_anim_probe_(ctx, data, size, &info, &ops, &driver_size);
    } else if (fmt == LNV_IMAGE_FORMAT_JPEG) {
        r = lnv_image_jpeg_anim_probe_(ctx, data, size, &info, &ops, &driver_size);
    } else if (fmt == LNV_IMAGE_FORMAT_GIF || fmt == LNV_IMAGE_FORMAT_WEBP) {
        const LnvImageCodec *codec = NULL;
        r = lnv_image_find_codec_(ctx, fn, fmt, dd.codecs, dd.codec_count, &codec);
        if (r != LNV_OK) return r;
        if (codec->anim_probe == NULL) {
            return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: codec does not support animation", fn);
        }
        r = codec->anim_probe(ctx, data, size, &info, &ops, &driver_size);
    } else {
        return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: unsupported image format", fn);
    }
    if (r != LNV_OK) return r;

    r = lnv_anim_alloc_(ctx, data, size, &dd, &info, ops, driver_size, &a);
    if (r != LNV_OK) return r;
    r = ops->init_driver(a);
    if (r != LNV_OK) {
        lnv_image_animation_destroy(a);
        return r;
    }
    r = lnv_anim_finish_create_(a);
    if (r != LNV_OK) {
        lnv_image_animation_destroy(a);
        return r;
    }
    *out_animation = a;
    return LNV_OK;
}

void lnv_image_animation_destroy(LnvImageAnimation *a)
{
    const LnvAllocator *alloc;
    if (a == NULL) return;
    alloc = a->alloc;
    if (a->ops != NULL && a->ops->fini != NULL) a->ops->fini(a);
    if (a->driver != NULL) lnv_free(alloc, a->driver, a->driver_size, LNV_IMAGE_DECODER_ALIGN_);
    if (a->prev != NULL) lnv_free(alloc, a->prev, a->canvas_bytes, 16u);
    if (a->conv != NULL) a->color->close(a->conv);
    if (a->out_buf != NULL) lnv_free(alloc, a->out_buf, a->canvas_bytes, 16u);
    if (a->canvas != NULL) lnv_free(alloc, a->canvas, a->canvas_bytes, 16u);
    lnv_free(alloc, a, sizeof(*a), LNV_ALIGNOF(LnvImageAnimation));
}

LnvResult lnv_image_animation_info(const LnvImageAnimation *a, LnvImageAnimationInfo *out_info)
{
    if (out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_info, 0, sizeof(*out_info));
    if (a == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_info = a->info;
    return LNV_OK;
}

LnvResult lnv_image_animation_next(LnvImageAnimation *a, LnvImageFrame *out_frame)
{
    LnvImageAnimFrameMeta_ meta;
    uint32_t dx = 0u, dy = 0u, dw = 0u, dh = 0u;
    uint32_t udx = 0u, udy = 0u, udw = 0u, udh = 0u;
    LnvResult r;

    if (out_frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_frame, 0, sizeof(*out_frame));
    if (a == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (a->ended) return LNV_ERR_NOT_FOUND;

    if (a->frame0_ready) {
        a->frame0_ready = false;
        a->has_prev_frame = true;
        a->pending_disposal = a->frame0_meta.disposal;
        a->prev_x = a->frame0_meta.x;
        a->prev_y = a->frame0_meta.y;
        a->prev_w = a->frame0_meta.w;
        a->prev_h = a->frame0_meta.h;
        a->next_index = 1u;
        out_frame->pixels = a->out_buf != NULL ? a->out_buf : a->canvas;
        out_frame->stride = a->stride;
        out_frame->index = 0u;
        out_frame->duration_ns = a->frame0_meta.duration_ns;
        out_frame->dirty_x = 0u;
        out_frame->dirty_y = 0u;
        out_frame->dirty_width = a->info.width;
        out_frame->dirty_height = a->info.height;
        return LNV_OK;
    }

    memset(&meta, 0, sizeof(meta));
    r = a->ops->next_header(a, &meta);
    if (r == LNV_ERR_NOT_FOUND) {
        a->ended = true;
        return LNV_ERR_NOT_FOUND;
    }
    if (r != LNV_OK) {
        a->ended = true;
        return r;
    }

    if (a->next_index == 0u && meta.disposal == LNV_IMAGE_DISPOSE_PREVIOUS_) {
        meta.disposal = LNV_IMAGE_DISPOSE_BACKGROUND_;
    }

    /* Lazily allocate the restore-previous buffer only when a frame actually asks for it.
     * On failure the animation ends cleanly and can still be rewound (RFC-0049 §3). */
    if (meta.disposal == LNV_IMAGE_DISPOSE_PREVIOUS_ && a->prev == NULL) {
        a->prev = (uint8_t *)lnv_alloc(a->alloc, a->canvas_bytes, 16u);
        if (a->prev == NULL) {
            a->ended = true;
            return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_next: out of memory (restore buffer)");
        }
        memset(a->prev, 0, a->canvas_bytes);
    }

    /* Apply disposal of the previously shown frame and record its dirty contribution. */
    if (!a->has_prev_frame) {
        memset(a->canvas, 0, a->canvas_bytes);
        dx = 0u; dy = 0u; dw = a->info.width; dh = a->info.height;
    } else if (a->pending_disposal == LNV_IMAGE_DISPOSE_BACKGROUND_) {
        lnv_anim_clear_rect_(a->canvas, a->info.width, a->prev_x, a->prev_y, a->prev_w, a->prev_h);
        dx = a->prev_x; dy = a->prev_y; dw = a->prev_w; dh = a->prev_h;
    } else if (a->pending_disposal == LNV_IMAGE_DISPOSE_PREVIOUS_ && a->prev != NULL) {
        lnv_anim_copy_rect_(a->canvas, a->prev, a->info.width, a->prev_x, a->prev_y, a->prev_w, a->prev_h);
        dx = a->prev_x; dy = a->prev_y; dw = a->prev_w; dh = a->prev_h;
    }

    /* Save canvas region BEFORE compositing if this frame requests RESTORE_PREVIOUS. */
    if (meta.disposal == LNV_IMAGE_DISPOSE_PREVIOUS_ && a->prev != NULL) {
        lnv_anim_copy_rect_(a->prev, a->canvas, a->info.width, meta.x, meta.y, meta.w, meta.h);
    }

    r = a->ops->decode_frame(a, &meta);
    if (r != LNV_OK) {
        a->ended = true;
        return r;
    }

    if (a->next_index == 0u) {
        udx = 0u; udy = 0u; udw = a->info.width; udh = a->info.height;
    } else {
        lnv_anim_rect_union_(dx, dy, dw, dh, meta.x, meta.y, meta.w, meta.h,
                             a->info.width, a->info.height, &udx, &udy, &udw, &udh);
    }

    lnv_anim_show_rect_(a, udx, udy, udw, udh);

    out_frame->pixels = a->out_buf != NULL ? a->out_buf : a->canvas;
    out_frame->stride = a->stride;
    out_frame->index = a->next_index;
    out_frame->duration_ns = meta.duration_ns;
    out_frame->dirty_x = udx;
    out_frame->dirty_y = udy;
    out_frame->dirty_width = udw;
    out_frame->dirty_height = udh;

    a->has_prev_frame = true;
    a->pending_disposal = meta.disposal;
    a->prev_x = meta.x;
    a->prev_y = meta.y;
    a->prev_w = meta.w;
    a->prev_h = meta.h;
    a->next_index++;
    return LNV_OK;
}

LnvResult lnv_image_animation_rewind(LnvImageAnimation *a)
{
    LnvResult r;
    if (a == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = a->ops->rewind(a);
    if (r != LNV_OK) return r;
    a->frame0_ready = false;
    a->has_prev_frame = false;
    a->ended = false;
    a->pending_disposal = LNV_IMAGE_DISPOSE_NONE_;
    a->prev_x = a->prev_y = a->prev_w = a->prev_h = 0u;
    a->next_index = 0u;
    return LNV_OK;
}
