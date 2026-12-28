/*
 * Lunivect Image - ICC profiles with a matrix or for grey, ICC.1:2022 (RFC-0055 section 8.2).
 * SPDX-License-Identifier: MIT
 *
 * A profile comes from a file that nobody vouches for: every offset is checked before it is used, with subtractions that cannot wrap,
 * and nothing is copied or allocated. Profiles that only have lookup tables (printers, scanners) are not read.
 */
#include "image_color.h"

#include <math.h>

#define ICC_TAG_(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))
#define ICC_MAX_TAGS_ 100u
#define ICC_MAX_CURVE_ 4096u

typedef struct IccTag_ {
    const uint8_t *p;       /* NULL: the profile does not have it */
    uint32_t size;          /* at least 8 */
} IccTag_;

static uint32_t icc_u32_(const uint8_t *p) { return ICC_TAG_(p[0], p[1], p[2], p[3]); }
static uint32_t icc_u16_(const uint8_t *p) { return (uint32_t)p[0] << 8 | (uint32_t)p[1]; }

static float icc_fixed_(const uint8_t *p)
{
    const uint32_t u = icc_u32_(p);
    return (u & 0x80000000u) != 0u ? -(float)(0u - u) / 65536.0f : (float)u / 65536.0f;
}

/* `size` is that of the profile and at least 132 + 12 * count. false: the tag is there, but not inside of the profile. */
static bool icc_find_(const uint8_t *p, uint32_t size, uint32_t count, uint32_t sig, IccTag_ *out)
{
    uint32_t i;
    out->p = NULL;
    out->size = 0u;
    for (i = 0u; i < count; ++i) {
        const uint8_t *t = p + 132u + (size_t)i * 12u;
        uint32_t off, len;
        if (icc_u32_(t) != sig) continue;
        off = icc_u32_(t + 4);
        len = icc_u32_(t + 8);
        if (off > size || len > size - off || len < 8u) return false;
        out->p = p + off;
        out->size = len;
        return true;
    }
    return true;
}

static bool icc_curve_(const IccTag_ *t, LnvImageCurve_ *out)
{
    static const uint8_t params[5] = {1u, 3u, 4u, 5u, 7u};
    float v[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t type, i;
    if (t->p == NULL || t->size < 12u) return false;
    memset(out, 0, sizeof(*out));
    out->kind = LNV_IMAGE_CURVE_PARA_;
    out->g = 1.0f;
    out->a = 1.0f;
    if (icc_u32_(t->p) == ICC_TAG_('c', 'u', 'r', 'v')) {
        const uint32_t n = icc_u32_(t->p + 8);
        if (n > ICC_MAX_CURVE_ || n * 2u > t->size - 12u) return false;
        if (n == 0u) return true;
        if (n == 1u) {
            out->g = (float)icc_u16_(t->p + 12) / 256.0f;
            return out->g >= 0.1f && out->g <= 10.0f;
        }
        out->kind = LNV_IMAGE_CURVE_TABLE_;
        out->table = t->p + 12;
        out->count = n;
        return true;
    }
    if (icc_u32_(t->p) != ICC_TAG_('p', 'a', 'r', 'a')) return false;
    type = icc_u16_(t->p + 8);
    if (type > 4u || (uint32_t)params[type] * 4u > t->size - 12u) return false;
    for (i = 0u; i < params[type]; ++i) v[i] = icc_fixed_(t->p + 12u + i * 4u);
    out->g = v[0];
    if (!(out->g >= 0.1f && out->g <= 10.0f)) return false;
    if (type == 0u) return true;
    out->a = v[1];
    out->b = v[2];
    if (type >= 3u) {
        out->c = v[3];
        out->d = v[4];
        out->e = v[5];   /* 0 for type 3 */
        out->f = v[6];
        return true;
    }
    if (out->a == 0.0f) return false;
    out->d = -out->b / out->a;
    out->e = out->f = v[3];   /* 0 for type 1 */
    return true;
}

static bool icc_xyz_(const IccTag_ *t, float out[3])
{
    uint32_t i;
    if (t->p == NULL || t->size < 20u || icc_u32_(t->p) != ICC_TAG_('X', 'Y', 'Z', ' ')) return false;
    for (i = 0u; i < 3u; ++i) out[i] = icc_fixed_(t->p + 8u + i * 4u);
    return true;
}

bool lnv_image_icc_(const uint8_t *p, size_t size, LnvImageSpace_ *out, bool *out_cicp)
{
    /* From D50, the white of the connection space, to that of sRGB (Bradford), and to linear sRGB. */
    static const float d50_to_srgb[9] = {3.1341846f, -1.6172144f, -0.4906931f, -0.9787499f, 1.9161339f,
                                         0.0334337f, 0.0719637f,  -0.2289935f, 1.4057440f};
    static const uint32_t names[3][2] = {{ICC_TAG_('r', 'X', 'Y', 'Z'), ICC_TAG_('r', 'T', 'R', 'C')},
                                         {ICC_TAG_('g', 'X', 'Y', 'Z'), ICC_TAG_('g', 'T', 'R', 'C')},
                                         {ICC_TAG_('b', 'X', 'Y', 'Z'), ICC_TAG_('b', 'T', 'R', 'C')}};
    uint32_t total, count, cls, space, pcs, i, k;
    IccTag_ tag;
    memset(out, 0, sizeof(*out));
    *out_cicp = false;
    if (size < 132u) return false;
    total = icc_u32_(p);
    if (total < 132u || (size_t)total > size || icc_u32_(p + 36) != ICC_TAG_('a', 'c', 's', 'p')) return false;
    count = icc_u32_(p + 128);
    if (count > ICC_MAX_TAGS_ || count * 12u > total - 132u) return false;
    cls = icc_u32_(p + 12);
    space = icc_u32_(p + 16);
    pcs = icc_u32_(p + 20);
    if (cls != ICC_TAG_('m', 'n', 't', 'r') && cls != ICC_TAG_('s', 'c', 'n', 'r') && cls != ICC_TAG_('p', 'r', 't', 'r') &&
        cls != ICC_TAG_('s', 'p', 'a', 'c')) {
        return false;
    }
    if (pcs != ICC_TAG_('X', 'Y', 'Z', ' ') && pcs != ICC_TAG_('L', 'a', 'b', ' ')) return false;
    if (space == ICC_TAG_('G', 'R', 'A', 'Y')) {
        if (!icc_find_(p, total, count, ICC_TAG_('k', 'T', 'R', 'C'), &tag) || !icc_curve_(&tag, &out->curve[0])) return false;
        out->curve[1] = out->curve[2] = out->curve[0];
        out->to_srgb[0] = out->to_srgb[4] = out->to_srgb[8] = 1.0f;
        out->gray = true;
        out->lab = pcs == ICC_TAG_('L', 'a', 'b', ' ');
        return true;
    }
    if (space != ICC_TAG_('R', 'G', 'B', ' ')) return false;
    if (icc_find_(p, total, count, ICC_TAG_('c', 'i', 'c', 'p'), &tag) && tag.p != NULL && tag.size >= 12u &&
        icc_u32_(tag.p) == ICC_TAG_('c', 'i', 'c', 'p') && lnv_image_cicp_(tag.p + 8, out)) {
        *out_cicp = true;
        return true;
    }
    if (pcs != ICC_TAG_('X', 'Y', 'Z', ' ')) return false;
    for (i = 0u; i < 3u; ++i) {
        float xyz[3];
        if (!icc_find_(p, total, count, names[i][0], &tag) || !icc_xyz_(&tag, xyz)) return false;
        if (!icc_find_(p, total, count, names[i][1], &tag) || !icc_curve_(&tag, &out->curve[i])) return false;
        for (k = 0u; k < 3u; ++k) {
            out->to_srgb[k * 3u + i] = d50_to_srgb[k * 3u] * xyz[0] + d50_to_srgb[k * 3u + 1u] * xyz[1] + d50_to_srgb[k * 3u + 2u] * xyz[2];
        }
    }
    /* The colours are written with four digits, so white misses 1, 1, 1 by a little: a white page would become 254. */
    for (k = 0u; k < 3u; ++k) {
        float *row = out->to_srgb + k * 3u;
        const float sum = row[0] + row[1] + row[2];
        for (i = 0u; i < 3u; ++i) {
            if (!(fabsf(row[i]) < 100.0f)) return false;
            if (sum > 0.98f && sum < 1.02f) row[i] /= sum;
        }
    }
    return true;
}
