/*
 * Shared body of the animated image fuzz targets (fuzz_image_gif, fuzz_image_webp, fuzz_image_apng; RFC-0049 §8).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TESTS_FUZZ_IMAGE_ANIM_H
#define LUNIVECT_TESTS_FUZZ_IMAGE_ANIM_H

#include "lunivect/core.h"
#include "lunivect/image.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int g_fuzz_anim_poison_;

static void *lnv_fuzz_anim_alloc_(void *user, size_t size, size_t align)
{
    void *p = lnv_default_allocator()->alloc(lnv_default_allocator()->user, size, align);
    LNV_UNUSED(user);
    if (p != NULL) memset(p, g_fuzz_anim_poison_, size);
    return p;
}

static void *lnv_fuzz_anim_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user);
    return lnv_default_allocator()->realloc(lnv_default_allocator()->user, ptr, old_size, new_size, align);
}

static void lnv_fuzz_anim_free_(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    lnv_default_allocator()->free(lnv_default_allocator()->user, ptr, size, align);
}

static LnvContext *lnv_fuzz_anim_ctx_(void)
{
    static LnvAllocator a = {(uint32_t)sizeof(LnvAllocator), lnv_fuzz_anim_alloc_, lnv_fuzz_anim_realloc_, lnv_fuzz_anim_free_, NULL};
    static LnvContext *ctx;
    if (ctx == NULL) {
        LnvContextDesc cd = lnv_context_desc_default();
        cd.allocator = &a;
        if (lnv_context_create(&cd, &ctx) != LNV_OK) abort();
    }
    return ctx;
}

static int lnv_fuzz_image_anim_(const uint8_t *data, size_t size, LnvImageFormat want, const LnvImageCodec *codec)
{
    LnvContext *ctx = lnv_fuzz_anim_ctx_();
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvImageAnimation *a1 = NULL, *a2 = NULL;
    LnvImageAnimationInfo info;
    LnvImageFrame f1, f2;
    uint32_t frames = 0u, max_frames = 32u;
    size_t canvas_bytes, i;
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    LnvImageInfo header;
    LnvImage still;
    uint8_t *before;                  /* the frame before this one */

    if (lnv_image_detect(data, size) != want) return 0;
    ad.limits.max_width = 512u;
    ad.limits.max_height = 512u;
    ad.limits.max_pixels = 512u * 512u;
    if (codec != NULL) {
        ad.codecs = &codec;
        ad.codec_count = 1u;
    }

    g_fuzz_anim_poison_ = 0xA5;
    if (lnv_image_animation_create(ctx, data, size, &ad, &a1) != LNV_OK) {
        if (a1 != NULL) abort();
        return 0;
    }
    g_fuzz_anim_poison_ = 0x5A;
    if (lnv_image_animation_create(ctx, data, size, &ad, &a2) != LNV_OK) abort();
    if (lnv_image_animation_info(a1, &info) != LNV_OK) abort();
    if (info.width == 0u || info.height == 0u || info.width > 512u || info.height > 512u) abort();
    canvas_bytes = (size_t)info.width * (size_t)info.height * 4u;
    if (lnv_image_info(ctx, data, size, &header) != LNV_OK || header.width != info.width || header.height != info.height) abort();
    if (header.has_alpha && !info.has_alpha) abort();
    dd.codecs = ad.codecs;
    dd.codec_count = ad.codec_count;
    memset(&still, 0, sizeof(still));
    (void)lnv_image_decode(ctx, data, size, &dd, &still);
    before = (uint8_t *)malloc(canvas_bytes);
    if (before == NULL) abort();

    while (frames < max_frames) {
        LnvResult r1 = lnv_image_animation_next(a1, &f1);
        LnvResult r2 = lnv_image_animation_next(a2, &f2);
        if (r1 != r2) abort();
        if (r1 != LNV_OK) break;
        if (f1.stride != info.width * 4u || f1.index != frames) abort();
        if (f1.dirty_x > info.width || f1.dirty_y > info.height ||
            f1.dirty_width > info.width - f1.dirty_x || f1.dirty_height > info.height - f1.dirty_y) abort();
        if (memcmp(f1.pixels, f2.pixels, canvas_bytes) != 0) abort(); /* no uninitialized heap contents */
        if (frames > 0u) {                /* what is not in the rectangle has not changed */
            uint32_t y;
            for (y = 0u; y < info.height; ++y) {
                const size_t row = (size_t)y * f1.stride, from = (size_t)f1.dirty_x * 4u, to = from + (size_t)f1.dirty_width * 4u;
                if (y < f1.dirty_y || y - f1.dirty_y >= f1.dirty_height) {
                    if (memcmp(f1.pixels + row, before + row, f1.stride) != 0) abort();
                } else if (memcmp(f1.pixels + row, before + row, from) != 0 ||
                           memcmp(f1.pixels + row + to, before + row + to, f1.stride - to) != 0) {
                    abort();
                }
            }
        } else if (still.pixels != NULL && header.format != LNV_IMAGE_FORMAT_PNG) {
            /* The picture of a PNG that moves does not have to be one of its frames. */
            if (still.width != info.width || still.height != info.height || memcmp(still.pixels, f1.pixels, canvas_bytes) != 0) abort();
        }
        if (!info.has_alpha) {
            for (i = 3u; i < canvas_bytes; i += 4u) {
                if (f1.pixels[i] != 255u) abort();
            }
        }
        memcpy(before, f1.pixels, canvas_bytes);
        frames++;
    }

    /* Rewind on valid or corrupt files must yield the exact same frames again. */
    if (lnv_image_animation_rewind(a1) != LNV_OK || lnv_image_animation_rewind(a2) != LNV_OK) abort();
    {
        uint32_t j;
        for (j = 0u; j < frames; ++j) {
            if (lnv_image_animation_next(a1, &f1) != LNV_OK) abort();
            if (lnv_image_animation_next(a2, &f2) != LNV_OK) abort();
            if (memcmp(f1.pixels, f2.pixels, canvas_bytes) != 0) abort();
        }
    }

    lnv_image_animation_destroy(a2);
    lnv_image_animation_destroy(a1);
    lnv_image_free(&still);
    free(before);
    return 0;
}

#endif /* LUNIVECT_TESTS_FUZZ_IMAGE_ANIM_H */
