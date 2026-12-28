/*
 * Lunivect Image - internal: the colours of a file (RFC-0055 section 8).
 * SPDX-License-Identifier: MIT
 *
 * image.c, image_anim.c and image_provider.c reach the code only through LnvImageColorMode::ops, which only lnv_image_color_srgb()
 * and _wide() point to: a program that calls neither of them is linked without it.
 */
#ifndef LUNIVECT_IMAGE_COLOR_H
#define LUNIVECT_IMAGE_COLOR_H

#include "image_internal.h"

LNV_EXTERN_C_BEGIN

#define LNV_IMAGE_COLOR_MAX_PROFILE_ (4u * 1024u * 1024u)

#define LNV_IMAGE_CURVE_SRGB_ 0u
#define LNV_IMAGE_CURVE_PARA_ 1u
#define LNV_IMAGE_CURVE_TABLE_ 2u
#define LNV_IMAGE_CURVE_PQ_ 3u          /* gives cd/m2 / 10000 */
#define LNV_IMAGE_CURVE_HLG_ 4u         /* gives the light of the scene, 0..1 */

/* From a stored value 0..1 to light. */
typedef struct LnvImageCurve_ {
    uint32_t kind;
    float g, a, b, c, d, e, f;          /* PARA: x >= d ? (a x + b)^g + e : c x + f */
    const uint8_t *table;               /* TABLE: 16 bits, big-endian; borrowed from the profile */
    uint32_t count;                     /* TABLE: 2..4096 */
} LnvImageCurve_;

/* The space that a file describes. */
typedef struct LnvImageSpace_ {
    LnvImageCurve_ curve[3];
    float to_srgb[9];                   /* linear RGB of the file to linear sRGB, row by row; white is 1, 1, 1 in both */
    bool gray;                          /* a profile for grey pictures: all curves are the same, the matrix is 1 */
    bool lab;                           /* ... and they give L* / 100, not light */
} LnvImageSpace_;

float lnv_image_curve_(const LnvImageCurve_ *c, float x);
/* The matrix for primaries and a white given as x, y of red, green, blue, white. false: they are not a triangle around it. */
bool lnv_image_primaries_(const float xy[8], float out[9]);
/* The four bytes of a cICP chunk or a cicp tag (ITU-T H.273). false: not a kind that is read. */
bool lnv_image_cicp_(const uint8_t p[4], LnvImageSpace_ *out);
/* An ICC profile, ICC.1:2022. Borrows `p`: the curves point into it. false: broken, or a kind that is not read. */
bool lnv_image_icc_(const uint8_t *p, size_t size, LnvImageSpace_ *out, bool *out_cicp);

/* What the ops of a mode make for one picture. */
typedef struct LnvImageConv_ LnvImageConv_;

typedef struct LnvImageConvInfo_ {
    bool whole;                         /* 16 bits per channel: worth `decode` or `decode_wide` instead of `convert` */
    bool wide;                          /* `convert` gives half floats */
    float max_light;                    /* ... of which the brightest is this; otherwise 1 */
} LnvImageConvInfo_;

typedef struct LnvImageColorOps_ {
    /* lnv_image_decode with `dd->color` set; everything else in `dd` is checked. */
    LnvResult (*decode)(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *dd, LnvImage *out_image);
    /* What converts the straight RGBA8 pixels of this file; NULL if there is nothing to convert. `out_info` is always written. */
    LnvResult (*open)(LnvContext *ctx, const char *fn, const void *data, size_t size, LnvImageConv_ **out, LnvImageConvInfo_ *out_info);
    /* `out` has 4 or 8 bytes per pixel, as `wide` says; it may be `rgba` if that is 4. */
    void (*convert)(const LnvImageConv_ *conv, const uint8_t *rgba, void *out, size_t pixel_count, bool premultiply);
    void (*close)(LnvImageConv_ *conv);
    /* The part x, y, w, h of sw x sh premultiplied half floats as dw x dh, as the provider does it for 8 bits. NULL if the mode is not
     * wide, as the next one. */
    LnvResult (*scale)(const LnvAllocator *allocator, const uint16_t *src, uint32_t sw, uint32_t sh, const double part[4], uint16_t *dst,
                       uint32_t dw, uint32_t dh, bool straight);
    /* lnv_image_decode_wide, for the provider. */
    LnvResult (*decode_wide)(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *dd, LnvWideImage *out_image);
} LnvImageColorOps_;

struct LnvImageColorMode {
    bool wide;
    const LnvImageColorOps_ *ops;
};

/* image.c, where the Wuffs decoders are: */

/* What `size` bytes of a zlib stream hold, as far as `cap` goes; `*out_size` gets how much that is. false: broken before that. */
bool lnv_image_inflate_(const LnvAllocator *allocator, const uint8_t *src, size_t size, uint8_t *dst, size_t cap, size_t *out_size);
/* A PNG as four little-endian 16-bit values per pixel in the order B, G, R, A, straight. `out_image->stride` is width * 8. */
LnvResult lnv_image_decode_png16_(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *dd,
                                  LnvImage *out_image);

LNV_EXTERN_C_END

#endif /* LUNIVECT_IMAGE_COLOR_H */
