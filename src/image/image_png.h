/*
 * A PNG, and no other format: a colour glyph is one (RFC-0008 §7). lnv_image_decode has every format in it, so a program that draws text
 * would have the decoder for JPEG without ever using it.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_IMAGE_IMAGE_PNG_H
#define LUNIVECT_IMAGE_IMAGE_PNG_H

#include "lunivect/image.h"

LNV_EXTERN_C_BEGIN

/* lnv_image_decode for a PNG; LNV_ERR_UNSUPPORTED for anything else. `fn` is who asks, for the message. */
LnvResult lnv_image_decode_png_(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *dd, LnvImage *out_image);

LNV_EXTERN_C_END

#endif /* LUNIVECT_IMAGE_IMAGE_PNG_H */
