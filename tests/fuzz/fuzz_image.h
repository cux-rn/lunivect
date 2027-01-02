/*
 * SPDX-License-Identifier: MIT
 * Shared body of the image fuzz targets (fuzz_image_png.c, fuzz_image_jpeg.c; T1-IMG-01).
 * Invariants checked (abort on violation):
 *   - a successful decode has non-zero dimensions within the limits, stride = width * 4 and
 *     pixels_size = stride * height, agrees with lnv_image_info, and every pixel byte is readable;
 *   - a failed decode leaves the image zeroed; LNV_ERR_LIMIT_EXCEEDED only for headers beyond the limits;
 *   - premultiplied output is the straight output premultiplied by the documented formula.
 * Limits are small (4096 x 4096, 4 M pixels) so that the fuzzer explores parsing, not allocation.
 */
#ifndef LUNIVECT_TESTS_FUZZ_IMAGE_H
#define LUNIVECT_TESTS_FUZZ_IMAGE_H

#include "lunivect/core.h"
#include "lunivect/image.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void lnv_fuzz_image_noop_log_(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    LNV_UNUSED(record);
}

static LnvContext *lnv_fuzz_image_ctx_(void)
{
    static const LnvLogSink silent_log = {(uint32_t)sizeof(LnvLogSink), lnv_fuzz_image_noop_log_, NULL, LNV_LOG_OFF};
    static LnvContext *ctx;
    if (ctx == NULL) {
        LnvContextDesc cd = lnv_context_desc_default();
        cd.log = &silent_log;
        if (lnv_context_create(&cd, &ctx) != LNV_OK) abort();
    }
    return ctx;
}

static int lnv_fuzz_image_(const uint8_t *data, size_t size, LnvImageFormat want)
{
    LnvContext *ctx = lnv_fuzz_image_ctx_();
    LnvImageDecodeDesc d = lnv_image_decode_desc_default();
    LnvImageInfo info;
    LnvImage img, pre;
    LnvResult ri, r;
    volatile uint32_t sink = 0;
    size_t i;
    if (lnv_image_detect(data, size) != want) return 0;   /* keep each target on its own format */
    d.limits.max_width = 4096;
    d.limits.max_height = 4096;
    d.limits.max_pixels = 4u * 1024u * 1024u;
    ri = lnv_image_info(ctx, data, size, &info);
    r = lnv_image_decode(ctx, data, size, &d, &img);
    if (r != LNV_OK) {
        if (img.pixels != NULL || img.width != 0 || img.pixels_size != 0) abort();
        if (r == LNV_ERR_LIMIT_EXCEEDED &&
            (ri != LNV_OK || (info.width <= 4096 && info.height <= 4096 && (uint64_t)info.width * info.height <= d.limits.max_pixels))) {
            abort();
        }
        return 0;
    }
    if (ri != LNV_OK || info.width != img.width || info.height != img.height || info.format != want) abort();
    if (img.width == 0 || img.height == 0 || img.width > 4096 || img.height > 4096) abort();
    if (img.stride != img.width * 4u || img.pixels_size != (size_t)img.stride * img.height) abort();
    for (i = 0; i < img.pixels_size; ++i) sink += img.pixels[i];   /* ASan: every byte is in bounds */
    d.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    if (lnv_image_decode(ctx, data, size, &d, &pre) != LNV_OK || pre.pixels_size != img.pixels_size) abort();
    if (info.has_alpha) lnv_image_premultiply_rgba8(img.pixels, img.pixels_size / 4u);
    if (memcmp(img.pixels, pre.pixels, img.pixels_size) != 0) abort();
    lnv_image_free(&pre);
    lnv_image_free(&img);
    (void)sink;
    return 0;
}

#endif /* LUNIVECT_TESTS_FUZZ_IMAGE_H */
