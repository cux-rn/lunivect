/*
 * Lunivect Image - on-demand GIF codec (still & animated) via Wuffs (RFC-0049 §2, §3).
 * SPDX-License-Identifier: MIT
 */
#include "image_internal.h"

#include <string.h>

#if !defined(WUFFS_INCLUDE_GUARD)
#  define WUFFS_IMPLEMENTATION
#  define WUFFS_CONFIG__STATIC_FUNCTIONS
#  define WUFFS_CONFIG__MODULES
/* Omit BASE__CORE: image.c supplies the single definition of wuffs_base__* status strings. */
#  define WUFFS_CONFIG__MODULE__BASE__PIXCONV
#  define WUFFS_CONFIG__MODULE__BASE__INTERFACES
#  define WUFFS_CONFIG__MODULE__LZW
#  define WUFFS_CONFIG__MODULE__GIF
#  include <wuffs-v0.4.c>
#endif

static LnvResult lnv_gif_status_(LnvContext *ctx, const char *fn, wuffs_base__status st)
{
    const char *msg = wuffs_base__status__message(&st);
    LnvResult r = (msg != NULL && strstr(msg, "unsupported") != NULL) ? LNV_ERR_UNSUPPORTED : LNV_ERR_INVALID_DATA;
    return lnv_context_fail(ctx, r, "%s: %s", fn, msg != NULL ? msg : "GIF decoder error");
}

/* Scan GIF extension blocks for NETSCAPE2.0 / ANIMEXTS1.0 loop count:
 * absent -> 1; repeat == 0 -> 0 (forever); repeat == n -> n + 1 (RFC-0049 §3). */
static uint32_t lnv_gif_scan_loop_count_(const unsigned char *p, size_t size)
{
    size_t off = 13u;
    if (size < 13u) return 1u;
    if ((p[10] & 0x80u) != 0u) {
        size_t gct = 3u * ((size_t)1u << ((p[10] & 7u) + 1u));
        if (gct > size - off) return 1u;
        off += gct;
    }
    while (off < size) {
        unsigned char intro = p[off++];
        if (intro == 0x3Bu) break;
        if (intro == 0x21u) {
            unsigned char label;
            if (off >= size) break;
            label = p[off++];
            if (label == 0xFFu && size - off >= 16u && p[off] == 11u &&
                (memcmp(p + off + 1u, "NETSCAPE2.0", 11u) == 0 ||
                 memcmp(p + off + 1u, "ANIMEXTS1.0", 11u) == 0) &&
                p[off + 12u] >= 3u && p[off + 13u] == 1u) {
                uint32_t rep = (uint32_t)p[off + 14u] | ((uint32_t)p[off + 15u] << 8);
                return rep == 0u ? 0u : rep + 1u;
            }
            while (off < size) {
                size_t blk = p[off++];
                if (blk == 0u) break;
                if (blk > size - off) return 1u;
                off += blk;
            }
        } else if (intro == 0x2Cu) {
            unsigned char packed;
            if (size - off < 9u) break;
            packed = p[off + 8u];
            off += 9u;
            if ((packed & 0x80u) != 0u) {
                size_t lct = 3u * ((size_t)1u << ((packed & 7u) + 1u));
                if (lct > size - off) break;
                off += lct;
            }
            if (off >= size) break;
            off++;
            while (off < size) {
                size_t blk = p[off++];
                if (blk == 0u) break;
                if (blk > size - off) return 1u;
                off += blk;
            }
        } else {
            break;
        }
    }
    return 1u;
}

static LnvResult lnv_gif_decode_still_(LnvContext *ctx, const char *fn, const void *data, size_t size,
                                       const LnvImageDecodeDesc *dd, LnvImage *out_image)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    wuffs_gif__decoder *dec = NULL;
    size_t dec_size = sizeof__wuffs_gif__decoder();
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    wuffs_base__frame_config fc;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;
    uint32_t w = 0u, h = 0u;
    uint64_t pixels = 0u, work_len = 0u, work_cap = 0u;
    size_t row = 0u, bytes = 0u;
    uint8_t *px = NULL, *work = NULL;
    LnvResult r = LNV_OK;

    dec = (wuffs_gif__decoder *)lnv_alloc(alloc, dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (dec == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (GIF decoder)", fn);
    st = wuffs_gif__decoder__initialize(dec, dec_size, WUFFS_VERSION, WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_gif_status_(ctx, fn, st);
        goto done;
    }

    src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)data, size, true);
    memset(&ic, 0, sizeof(ic));
    st = wuffs_gif__decoder__decode_image_config(dec, &ic, &src);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_gif_status_(ctx, fn, st);
        goto done;
    }

    w = wuffs_base__pixel_config__width(&ic.pixcfg);
    h = wuffs_base__pixel_config__height(&ic.pixcfg);
    r = lnv_image_check_dims_(ctx, fn, w, h, &dd->limits,
                              LNV_IMAGE_DEFAULT_MAX_DIMENSION, LNV_IMAGE_DEFAULT_MAX_PIXELS, &row, &bytes);
    if (r != LNV_OK) goto done;

    pixels = (uint64_t)w * (uint64_t)h;
    work_len = wuffs_gif__decoder__workbuf_len(dec).max_incl;
    work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED_) / LNV_IMAGE_WORK_PER_PIXEL_
                   ? UINT64_MAX
                   : pixels * LNV_IMAGE_WORK_PER_PIXEL_ + LNV_IMAGE_WORK_FIXED_;
    if (work_len > work_cap || work_len > (uint64_t)SIZE_MAX) {
        r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: GIF decoder asks for %llu bytes of work memory", fn,
                             (unsigned long long)work_len);
        goto done;
    }

    px = (uint8_t *)lnv_alloc(alloc, bytes, 16u);
    work = work_len != 0u ? (uint8_t *)lnv_alloc(alloc, (size_t)work_len, 16u) : NULL;
    if (px == NULL || (work_len != 0u && work == NULL)) {
        r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%ux%u)", fn, (unsigned)w, (unsigned)h);
        goto done;
    }

    /* Start from transparent black (browser convention for frame 0; avoids uninitialized heap). */
    memset(px, 0, bytes);
    wuffs_base__pixel_config__set(&ic.pixcfg, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                  WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, w, h);
    st = wuffs_base__pixel_buffer__set_from_slice(&pb, &ic.pixcfg, wuffs_base__make_slice_u8(px, bytes));
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_gif_status_(ctx, fn, st);
        goto done;
    }

    memset(&fc, 0, sizeof(fc));
    st = wuffs_gif__decoder__decode_frame_config(dec, &fc, &src);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_gif_status_(ctx, fn, st);
        goto done;
    }
    st = wuffs_gif__decoder__decode_frame(
        dec, &pb, &src,
        wuffs_base__frame_config__overwrite_instead_of_blend(&fc) ? WUFFS_BASE__PIXEL_BLEND__SRC
                                                                  : WUFFS_BASE__PIXEL_BLEND__SRC_OVER,
        wuffs_base__make_slice_u8(work, (size_t)work_len), NULL);
    if (!wuffs_base__status__is_ok(&st)) {
        r = lnv_gif_status_(ctx, fn, st);
        goto done;
    }

    if (dd->alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED) {
        lnv_image_premultiply_rgba8(px, (size_t)pixels);
    }
    out_image->width = w;
    out_image->height = h;
    out_image->stride = (uint32_t)row;
    out_image->alpha = dd->alpha;
    out_image->pixels = px;
    out_image->pixels_size = bytes;
    out_image->allocator = alloc;
    px = NULL;

done:
    if (work != NULL) lnv_free(alloc, work, (size_t)work_len, 16u);
    if (px != NULL) lnv_free(alloc, px, bytes, 16u);
    if (dec != NULL) lnv_free(alloc, dec, dec_size, LNV_IMAGE_DECODER_ALIGN_);
    return r;
}

/* ---- GIF animation driver ------------------------------------------------------------------- */

typedef struct LnvGifAnimDriver_ {
    wuffs_gif__decoder *dec;
    size_t dec_size;
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    uint8_t *work;
    size_t work_len;
} LnvGifAnimDriver_;

static LnvResult lnv_gif_anim_reset_dec_(LnvImageAnimation *a, LnvGifAnimDriver_ *d)
{
    wuffs_base__status st = wuffs_gif__decoder__initialize(d->dec, d->dec_size, WUFFS_VERSION,
                                                           WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    if (!wuffs_base__status__is_ok(&st)) return lnv_gif_status_(a->ctx, "lnv_image_animation_rewind", st);
    d->src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)a->data, a->data_size, true);
    memset(&d->ic, 0, sizeof(d->ic));
    st = wuffs_gif__decoder__decode_image_config(d->dec, &d->ic, &d->src);
    if (!wuffs_base__status__is_ok(&st)) return lnv_gif_status_(a->ctx, "lnv_image_animation_rewind", st);
    return LNV_OK;
}

static LnvResult lnv_gif_anim_next_header_(LnvImageAnimation *a, LnvImageAnimFrameMeta_ *out_meta)
{
    LnvGifAnimDriver_ *d = (LnvGifAnimDriver_ *)a->driver;
    wuffs_base__frame_config fc;
    wuffs_base__rect_ie_u32 b;
    wuffs_base__status st;
    uint8_t disp;

    memset(&fc, 0, sizeof(fc));
    st = wuffs_gif__decoder__decode_frame_config(d->dec, &fc, &d->src);
    if (st.repr == wuffs_base__note__end_of_data) return LNV_ERR_NOT_FOUND;
    if (!wuffs_base__status__is_ok(&st)) return lnv_gif_status_(a->ctx, "lnv_image_animation_next", st);

    b = wuffs_base__frame_config__bounds(&fc);
    if (b.min_incl_x > a->info.width) b.min_incl_x = a->info.width;
    if (b.min_incl_y > a->info.height) b.min_incl_y = a->info.height;
    if (b.max_excl_x > a->info.width) b.max_excl_x = a->info.width;
    if (b.max_excl_y > a->info.height) b.max_excl_y = a->info.height;
    out_meta->x = b.min_incl_x;
    out_meta->y = b.min_incl_y;
    out_meta->w = b.max_excl_x > b.min_incl_x ? (b.max_excl_x - b.min_incl_x) : 0u;
    out_meta->h = b.max_excl_y > b.min_incl_y ? (b.max_excl_y - b.min_incl_y) : 0u;
    out_meta->duration_ns = lnv_image_anim_norm_duration_(
        lnv_image_anim_flicks_to_ns_((uint64_t)wuffs_base__frame_config__duration(&fc)), true);
    disp = wuffs_base__frame_config__disposal(&fc);
    out_meta->disposal = disp == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_BACKGROUND ? LNV_IMAGE_DISPOSE_BACKGROUND_
                       : disp == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_PREVIOUS   ? LNV_IMAGE_DISPOSE_PREVIOUS_
                                                                                    : LNV_IMAGE_DISPOSE_NONE_;
    out_meta->overwrite = wuffs_base__frame_config__overwrite_instead_of_blend(&fc);
    return LNV_OK;
}

static LnvResult lnv_gif_anim_decode_frame_(LnvImageAnimation *a, const LnvImageAnimFrameMeta_ *meta)
{
    LnvGifAnimDriver_ *d = (LnvGifAnimDriver_ *)a->driver;
    wuffs_base__pixel_config pc;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;

    wuffs_base__pixel_config__set(&pc, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                  WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, a->info.width, a->info.height);
    st = wuffs_base__pixel_buffer__set_from_slice(&pb, &pc, wuffs_base__make_slice_u8(a->canvas, a->canvas_bytes));
    if (!wuffs_base__status__is_ok(&st)) return lnv_gif_status_(a->ctx, "lnv_image_animation_next", st);

    st = wuffs_gif__decoder__decode_frame(
        d->dec, &pb, &d->src,
        meta->overwrite ? WUFFS_BASE__PIXEL_BLEND__SRC : WUFFS_BASE__PIXEL_BLEND__SRC_OVER,
        wuffs_base__make_slice_u8(d->work, d->work_len), NULL);
    if (!wuffs_base__status__is_ok(&st)) return lnv_gif_status_(a->ctx, "lnv_image_animation_next", st);
    return LNV_OK;
}

static LnvResult lnv_gif_anim_rewind_(LnvImageAnimation *a)
{
    return lnv_gif_anim_reset_dec_(a, (LnvGifAnimDriver_ *)a->driver);
}

static void lnv_gif_anim_fini_(LnvImageAnimation *a)
{
    LnvGifAnimDriver_ *d = (LnvGifAnimDriver_ *)a->driver;
    if (d == NULL) return;
    if (d->work != NULL) lnv_free(a->alloc, d->work, d->work_len, 16u);
    if (d->dec != NULL) lnv_free(a->alloc, d->dec, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    d->work = NULL;
    d->dec = NULL;
}

static LnvResult lnv_gif_anim_init_driver_(LnvImageAnimation *a)
{
    LnvGifAnimDriver_ *d = (LnvGifAnimDriver_ *)a->driver;
    uint64_t pixels = (uint64_t)a->info.width * (uint64_t)a->info.height;
    uint64_t work_len, work_cap;
    LnvResult r;

    d->dec_size = sizeof__wuffs_gif__decoder();
    d->dec = (wuffs_gif__decoder *)lnv_alloc(a->alloc, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (d->dec == NULL) return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (GIF decoder)");
    r = lnv_gif_anim_reset_dec_(a, d);
    if (r != LNV_OK) return r;

    work_len = wuffs_gif__decoder__workbuf_len(d->dec).max_incl;
    work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED_) / LNV_IMAGE_WORK_PER_PIXEL_
                   ? UINT64_MAX
                   : pixels * LNV_IMAGE_WORK_PER_PIXEL_ + LNV_IMAGE_WORK_FIXED_;
    if (work_len > work_cap || work_len > (uint64_t)SIZE_MAX) {
        return lnv_context_fail(a->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_image_animation_create: GIF work memory limit exceeded");
    }
    if (work_len > 0u) {
        d->work = (uint8_t *)lnv_alloc(a->alloc, (size_t)work_len, 16u);
        if (d->work == NULL) {
            return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (work)");
        }
        d->work_len = (size_t)work_len;
    }
    return LNV_OK;
}

static const LnvImageAnimOps_ lnv_gif_anim_ops_ = {
    lnv_gif_anim_init_driver_,
    lnv_gif_anim_next_header_,
    lnv_gif_anim_decode_frame_,
    lnv_gif_anim_rewind_,
    lnv_gif_anim_fini_,
};

static LnvResult lnv_gif_anim_probe_(LnvContext *ctx, const void *data, size_t size,
                                     LnvImageAnimationInfo *out_info, const LnvImageAnimOps_ **out_ops,
                                     size_t *out_driver_size)
{
    LnvImageInfo hinfo;
    LnvResult r;
    memset(&hinfo, 0, sizeof(hinfo));
    r = lnv_image_gif_info_(ctx, "lnv_image_animation_create", (const unsigned char *)data, size, &hinfo);
    if (r != LNV_OK) return r;
    out_info->format = LNV_IMAGE_FORMAT_GIF;
    out_info->width = hinfo.width;
    out_info->height = hinfo.height;
    out_info->frame_count = 0u; /* GIF does not declare total frame count up front (RFC-0049 §3). */
    out_info->loop_count = lnv_gif_scan_loop_count_((const unsigned char *)data, size);
    out_info->has_alpha = hinfo.has_alpha;
    *out_ops = &lnv_gif_anim_ops_;
    *out_driver_size = sizeof(LnvGifAnimDriver_);
    return LNV_OK;
}

static const LnvImageCodec lnv_gif_codec_ = {
    LNV_IMAGE_CODEC_MAGIC_,
    LNV_IMAGE_FORMAT_GIF,
    lnv_gif_decode_still_,
    lnv_gif_anim_probe_,
};

const LnvImageCodec *lnv_image_codec_gif(void)
{
    return &lnv_gif_codec_;
}
