/*
 * Fuzz target: what PNG, JPEG and WebP files say about their colours, and the conversion (RFC-0055 section 8).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - lnv_image_color_info works for every file of a known format; what is ignored is not converted, and only HDR has a brightness;
 *   - with lnv_image_color_srgb() and lnv_image_decode_wide exactly the files are decoded that are decoded without, to the same size;
 *   - nothing is converted unless lnv_image_color_info says so, and alpha never is;
 *   - half floats are finite.
 */
#include "lunivect/core.h"
#include "lunivect/image.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static LnvContext *ctx;
    static const LnvImageCodec *codecs[1];
    const LnvImageFormat format = lnv_image_detect(data, size);
    LnvImageColorInfo info = lnv_image_color_info_init();
    LnvImageDecodeDesc d = lnv_image_decode_desc_default();
    LnvImage plain, srgb;
    LnvWideImage wide = lnv_wide_image_init();
    LnvResult r;
    size_t i;
    if (ctx == NULL) {
        if (lnv_context_create(NULL, &ctx) != LNV_OK) abort();
        codecs[0] = lnv_image_codec_webp();
    }
    if (format != LNV_IMAGE_FORMAT_PNG && format != LNV_IMAGE_FORMAT_JPEG && format != LNV_IMAGE_FORMAT_WEBP) return 0;
    if (lnv_image_color_info(ctx, data, size, &info) != LNV_OK || info.size != sizeof(info)) abort();
    if (info.source > LNV_IMAGE_COLOR_CICP || (info.ignored && (info.convert || info.source == LNV_IMAGE_COLOR_NONE))) abort();
    if (!info.convert && (info.wide || info.hdr)) abort();
    if (info.hdr ? !(info.max_nits > 0.0f && info.max_nits < 500000.0f) : info.max_nits != 0.0f) abort();

    d.limits.max_width = 256;
    d.limits.max_height = 256;
    d.codecs = codecs;
    d.codec_count = 1u;
    r = lnv_image_decode(ctx, data, size, &d, &plain);
    d.color = lnv_image_color_srgb();
    if (lnv_image_decode(ctx, data, size, &d, &srgb) != r || lnv_image_decode_wide(ctx, data, size, &d, &wide) != r) abort();
    if (r != LNV_OK) {
        if (srgb.pixels != NULL || wide.pixels != NULL) abort();
        return 0;
    }
    if (srgb.width != plain.width || srgb.height != plain.height || srgb.pixels_size != plain.pixels_size || srgb.stride != plain.stride) abort();
    if (wide.width != plain.width || wide.height != plain.height || wide.pixels_size != (size_t)wide.stride * wide.height) abort();
    if (!info.convert && memcmp(srgb.pixels, plain.pixels, plain.pixels_size) != 0) abort();
    for (i = 3u; i < plain.pixels_size; i += 4u) {
        if (srgb.pixels[i] != plain.pixels[i]) abort();
    }
    if (!(wide.max_light >= 1.0f && wide.max_light <= 50.0f) || (!info.hdr && wide.max_light != 1.0f)) abort();
    if (wide.format == LNV_IMAGE_PIXELS_RGBA16F) {
        if (wide.stride != wide.width * 8u) abort();
        for (i = 1u; i < wide.pixels_size; i += 2u) {
            if ((wide.pixels[i] & 0x7Cu) == 0x7Cu) abort();
        }
    } else if (wide.format != LNV_IMAGE_PIXELS_RGBA8 || memcmp(wide.pixels, srgb.pixels, srgb.pixels_size) != 0) {
        abort();
    }
    lnv_image_free(&plain);
    lnv_image_free(&srgb);
    lnv_wide_image_free(&wide);
    return 0;
}
