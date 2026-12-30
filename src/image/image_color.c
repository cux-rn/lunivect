/*
 * Lunivect Image - what a file says about its colours, and the conversion to sRGB (RFC-0055 sections 8.1 and 8.3).
 * SPDX-License-Identifier: MIT
 *
 * The containers are walked here, without the decoders: only the few blocks with descriptions are looked at, and each length is
 * checked against what is left. A description that is broken does not stop the picture from being decoded; it is shown as sRGB.
 */
#include "image_color.h"

#include <math.h>

#define COLOR_MAX_CHUNKS_ 1024u
#define COLOR_ENCODE_ 4096u             /* entries of the table from light to sRGB */
#define COLOR_DEEP_ 4096u               /* ... and from 16-bit values to light */
#define COLOR_TONE_ 1024u
#define COLOR_WHITE_NITS_ 203.0f        /* of HDR pictures: ITU-R BT.2408 */

/* ==== Curves and primaries ==================================================================== */

static float color_encode_(float v)     /* 0..1 and more */
{
    return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

static float color_pq_to_light_(float e)    /* SMPTE ST 2084; 1 = 10000 cd/m2 */
{
    const float p = powf(e > 0.0f ? e : 0.0f, 1.0f / 78.84375f);
    const float n = p - 0.8359375f;
    return n > 0.0f ? powf(n / (18.8515625f - 18.6875f * p), 1.0f / 0.1593017578125f) : 0.0f;
}

static float color_light_to_pq_(float y)
{
    const float p = powf(y > 0.0f ? y : 0.0f, 0.1593017578125f);
    return powf((0.8359375f + 18.8515625f * p) / (1.0f + 18.6875f * p), 78.84375f);
}

float lnv_image_curve_(const LnvImageCurve_ *c, float x)
{
    float v = 0.0f;
    switch (c->kind) {
    case LNV_IMAGE_CURVE_SRGB_: v = x <= 0.04045f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f); break;
    case LNV_IMAGE_CURVE_PARA_:
        if (x >= c->d) {
            const float base = c->a * x + c->b;
            v = (base > 0.0f ? powf(base, c->g) : 0.0f) + c->e;
        } else {
            v = c->c * x + c->f;
        }
        break;
    case LNV_IMAGE_CURVE_TABLE_: {
        const float at = x * (float)(c->count - 1u);
        uint32_t i = (uint32_t)at;
        float lo, hi;
        if (i > c->count - 2u) i = c->count - 2u;
        lo = (float)((uint32_t)c->table[i * 2u] << 8 | c->table[i * 2u + 1u]);
        hi = (float)((uint32_t)c->table[i * 2u + 2u] << 8 | c->table[i * 2u + 3u]);
        v = (lo + (hi - lo) * (at - (float)i)) / 65535.0f;
        break;
    }
    case LNV_IMAGE_CURVE_PQ_: v = color_pq_to_light_(x); break;
    default: v = x <= 0.5f ? x * x / 3.0f : (expf((x - 0.55991073f) / 0.17883277f) + 0.28466892f) / 12.0f; break;   /* HLG */
    }
    return v >= 0.0f && v <= 1.0f ? v : v > 1.0f ? 1.0f : 0.0f;   /* not a number: 0 */
}

/* The inverse of m, row by row. false: it has none. */
static bool color_invert_(const double m[9], double out[9])
{
    const double a = m[4] * m[8] - m[5] * m[7], b = m[5] * m[6] - m[3] * m[8], c = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * a + m[1] * b + m[2] * c;
    if (!(fabs(det) > 1e-9)) return false;
    out[0] = a / det;
    out[1] = (m[2] * m[7] - m[1] * m[8]) / det;
    out[2] = (m[1] * m[5] - m[2] * m[4]) / det;
    out[3] = b / det;
    out[4] = (m[0] * m[8] - m[2] * m[6]) / det;
    out[5] = (m[2] * m[3] - m[0] * m[5]) / det;
    out[6] = c / det;
    out[7] = (m[1] * m[6] - m[0] * m[7]) / det;
    out[8] = (m[0] * m[4] - m[1] * m[3]) / det;
    return true;
}

static void color_multiply_(const double a[9], const double b[9], double out[9])
{
    uint32_t r, c;
    for (r = 0u; r < 3u; ++r) {
        for (c = 0u; c < 3u; ++c) out[r * 3u + c] = a[r * 3u] * b[c] + a[r * 3u + 1u] * b[3u + c] + a[r * 3u + 2u] * b[6u + c];
    }
}

bool lnv_image_primaries_(const float xy[8], float out[9])
{
    static const double bradford[9] = {0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
    /* From the responses of Bradford, those to the white of the file being 1, to linear sRGB: xyz_to_srgb * bradford^-1 * diag(bradford * D65). */
    static const double cones_to_srgb[9] = {2.389642070777,  -1.345786324488, -0.043855746195, -0.137441703899, 1.161774578722,
                                            -0.024332874902, -0.039809396461, -0.074484913455, 1.114294309906};
    double p[9], inv[9], scale[3], white[3], from, m[9], n[9];
    uint32_t i, k;
    for (i = 0u; i < 4u; ++i) {
        const double x = xy[i * 2u], y = xy[i * 2u + 1u];
        if (!(x >= 0.0 && x <= 1.0 && y > 1e-3 && y <= 1.0 && x + y <= 1.0 + 1e-6)) {
            /* The primaries of some spaces are no colours that exist, but those are cameras, not files. */
            return false;
        }
        if (i < 3u) {
            p[i] = x / y;
            p[3u + i] = 1.0;
            p[6u + i] = (1.0 - x - y) / y;
        } else {
            white[0] = x / y;
            white[1] = 1.0;
            white[2] = (1.0 - x - y) / y;
        }
    }
    if (!color_invert_(p, inv)) return false;
    for (i = 0u; i < 3u; ++i) {
        scale[i] = inv[i * 3u] * white[0] + inv[i * 3u + 1u] * white[1] + inv[i * 3u + 2u] * white[2];
        if (!(scale[i] > 1e-6)) return false;   /* the white lies outside of the triangle */
    }
    for (i = 0u; i < 9u; ++i) p[i] *= scale[i % 3u];
    color_multiply_(bradford, p, m);
    for (i = 0u; i < 3u; ++i) {
        from = m[i * 3u] + m[i * 3u + 1u] + m[i * 3u + 2u];   /* of the white, which is the sum of the three */
        if (!(from > 1e-6)) return false;
        for (k = 0u; k < 3u; ++k) m[i * 3u + k] /= from;
    }
    color_multiply_(cones_to_srgb, m, n);
    for (i = 0u; i < 9u; ++i) out[i] = (float)n[i];
    return true;
}

bool lnv_image_cicp_(const uint8_t p[4], LnvImageSpace_ *out)
{
    static const float primaries[3][8] = {{0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f, 0.3127f, 0.3290f},     /* 1: BT.709 */
                                          {0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f, 0.3127f, 0.3290f},     /* 9: BT.2020 */
                                          {0.680f, 0.320f, 0.265f, 0.690f, 0.150f, 0.060f, 0.3127f, 0.3290f}};    /* 12: P3, D65 */
    LnvImageCurve_ c;
    uint32_t which;
    memset(out, 0, sizeof(*out));
    memset(&c, 0, sizeof(c));
    if (p[0] == 1u) which = 0u;
    else if (p[0] == 9u) which = 1u;
    else if (p[0] == 12u) which = 2u;
    else return false;
    if (p[2] != 0u || p[3] != 1u) return false;   /* pixels are RGB, and of full range */
    switch (p[1]) {
    case 1u: case 6u: case 13u: case 14u: case 15u: c.kind = LNV_IMAGE_CURVE_SRGB_; break;
    case 4u: c.kind = LNV_IMAGE_CURVE_PARA_; c.g = 2.2f; c.a = 1.0f; break;
    case 8u: c.kind = LNV_IMAGE_CURVE_PARA_; c.g = 1.0f; c.a = 1.0f; break;
    case 16u: c.kind = LNV_IMAGE_CURVE_PQ_; break;
    case 18u: c.kind = LNV_IMAGE_CURVE_HLG_; break;
    default: return false;
    }
    out->curve[0] = out->curve[1] = out->curve[2] = c;
    return lnv_image_primaries_(primaries[which], out->to_srgb);
}

/* ==== What a file says ======================================================================== */

typedef struct ColorFile_ {
    LnvImageColorInfo info;
    LnvImageSpace_ space;               /* if info.convert; its curves may point into `profile` or into the file */
    uint8_t *profile;                   /* put together from the file, or NULL */
    size_t profile_size;
    bool deep;                          /* a PNG with 16 bits per channel */
} ColorFile_;

static uint32_t color_be32_(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3]; }
static uint32_t color_le32_(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | (uint32_t)p[0]; }

static void color_file_free_(const LnvAllocator *allocator, ColorFile_ *f)
{
    if (f->profile != NULL) lnv_free(allocator, f->profile, f->profile_size, 16u);
    f->profile = NULL;
}

static bool color_is_hdr_(const LnvImageSpace_ *s) { return s->curve[0].kind >= LNV_IMAGE_CURVE_PQ_; }

/* Within half a step of 8 bits of sRGB, everywhere on the grey axis, and about as near in its colours: then nothing is converted. */
static bool color_is_srgb_(const LnvImageSpace_ *s)
{
    uint32_t i, k;
    if (color_is_hdr_(s) || s->lab) return false;
    for (i = 0u; i < 9u; ++i) {
        if (!(fabsf(s->to_srgb[i] - (i % 4u == 0u ? 1.0f : 0.0f)) < 1.0f / 1024.0f)) return false;
    }
    for (k = 0u; k < 3u; ++k) {
        for (i = 0u; i <= 16u; ++i) {
            const float x = (float)i / 16.0f;
            if (!(fabsf(color_encode_(lnv_image_curve_(&s->curve[k], x)) - x) < 1.0f / 512.0f)) return false;
        }
    }
    return true;
}

/* A description that can be read: the best one that the file has. */
static void color_accept_(ColorFile_ *f, LnvImageColorSource source, const LnvImageSpace_ *space)
{
    uint32_t i;
    f->space = *space;
    f->info.ignored = false;
    f->info.convert = !color_is_srgb_(space);
    f->info.source = !f->info.convert && source == LNV_IMAGE_COLOR_ICC ? LNV_IMAGE_COLOR_SRGB : source;
    f->info.hdr = color_is_hdr_(space);
    f->info.wide = false;
    for (i = 0u; i < 9u && f->info.convert && !space->gray; ++i) {
        if (space->to_srgb[i] < -0.002f) f->info.wide = true;
    }
}

static void color_refuse_(ColorFile_ *f, LnvImageColorSource source)
{
    memset(&f->space, 0, sizeof(f->space));
    f->info.source = source;
    f->info.ignored = true;
}

static bool color_profile_(ColorFile_ *f, const uint8_t *p, size_t size, bool gray_picture)
{
    LnvImageSpace_ space;
    bool cicp = false;
    if (!lnv_image_icc_(p, size, &space, &cicp) || (space.gray && !gray_picture)) {
        color_refuse_(f, LNV_IMAGE_COLOR_ICC);
        return false;
    }
    color_accept_(f, cicp ? LNV_IMAGE_COLOR_CICP : LNV_IMAGE_COLOR_ICC, &space);
    return true;
}

/* The profile of an iCCP chunk: a name, a method, and a zlib stream. Its size is in its first four bytes. */
static LnvResult color_png_profile_(const LnvAllocator *allocator, ColorFile_ *f, const uint8_t *p, uint32_t len, bool gray)
{
    uint8_t head[128];
    size_t got = 0u, size;
    uint32_t name = 0u;
    while (name < len && name < 80u && p[name] != 0u) ++name;
    if (name >= 80u || len - name < 3u || p[name + 1u] != 0u) {
        color_refuse_(f, LNV_IMAGE_COLOR_ICC);
        return LNV_OK;
    }
    p += name + 2u;
    len -= name + 2u;
    if (!lnv_image_inflate_(allocator, p, len, head, sizeof(head), &got) || got < sizeof(head)) {
        color_refuse_(f, LNV_IMAGE_COLOR_ICC);
        return LNV_OK;
    }
    size = color_be32_(head);
    if (size < sizeof(head) || size > LNV_IMAGE_COLOR_MAX_PROFILE_) {
        color_refuse_(f, LNV_IMAGE_COLOR_ICC);
        return LNV_OK;
    }
    f->profile = (uint8_t *)lnv_alloc(allocator, size, 16u);
    if (f->profile == NULL) return LNV_ERR_OUT_OF_MEMORY;
    f->profile_size = size;
    if (!lnv_image_inflate_(allocator, p, len, f->profile, size, &got) || got < size || !color_profile_(f, f->profile, size, gray)) {
        color_refuse_(f, LNV_IMAGE_COLOR_ICC);
        color_file_free_(allocator, f);
    }
    return LNV_OK;
}

static LnvResult color_read_png_(const LnvAllocator *allocator, ColorFile_ *f, const uint8_t *p, size_t size)
{
    const uint8_t *cicp = NULL, *iccp = NULL, *gama = NULL, *chrm = NULL, *clli = NULL, *mdcv = NULL;
    uint32_t cicp_len = 0u, iccp_len = 0u, i;
    bool srgb = false, gray;
    size_t off = 8u;
    LnvImageSpace_ space;
    if (size < 33u) return LNV_OK;
    f->deep = p[24] == 16u;
    gray = p[25] == 0u || p[25] == 4u;
    for (i = 0u; i < COLOR_MAX_CHUNKS_ && size - off >= 12u; ++i) {
        const uint32_t len = color_be32_(p + off);
        const uint8_t *type = p + off + 4u, *data = p + off + 8u;
        if ((size_t)len > size - off - 12u) break;
        if (memcmp(type, "IDAT", 4u) == 0 || memcmp(type, "IEND", 4u) == 0) break;
        /* The first of a kind counts; a second one is an error of the file. */
        if (memcmp(type, "cICP", 4u) == 0 && cicp == NULL) { cicp = data; cicp_len = len; }
        else if (memcmp(type, "iCCP", 4u) == 0 && iccp == NULL) { iccp = data; iccp_len = len; }
        else if (memcmp(type, "sRGB", 4u) == 0 && len == 1u) srgb = true;
        else if (memcmp(type, "gAMA", 4u) == 0 && len == 4u && gama == NULL) gama = data;
        else if (memcmp(type, "cHRM", 4u) == 0 && len == 32u && chrm == NULL) chrm = data;
        else if (memcmp(type, "cLLI", 4u) == 0 && len == 8u && clli == NULL) clli = data;
        else if (memcmp(type, "mDCV", 4u) == 0 && len == 24u && mdcv == NULL) mdcv = data;
        off += 12u + (size_t)len;
    }
    /* The order is that of the standard. One that is broken leaves the word to the next. */
    if (cicp != NULL) {
        if (cicp_len == 4u && lnv_image_cicp_(cicp, &space)) {
            color_accept_(f, LNV_IMAGE_COLOR_CICP, &space);
            if (f->info.hdr) {
                const uint32_t most = clli != NULL ? color_be32_(clli) : 0u, screen = mdcv != NULL ? color_be32_(mdcv + 16) : 0u;
                f->info.max_nits = space.curve[0].kind == LNV_IMAGE_CURVE_HLG_ ? 1000.0f
                                   : most != 0u ? (float)most / 10000.0f : screen != 0u ? (float)screen / 10000.0f : 1000.0f;
            }
            return LNV_OK;
        }
        color_refuse_(f, LNV_IMAGE_COLOR_CICP);
    }
    if (iccp != NULL) {
        const LnvResult r = color_png_profile_(allocator, f, iccp, iccp_len, gray);
        if (r != LNV_OK || !f->info.ignored) return r;
    }
    if (srgb) {
        f->info.ignored = false;
        f->info.source = LNV_IMAGE_COLOR_SRGB;
        return LNV_OK;
    }
    if (gama != NULL || chrm != NULL) {
        const uint32_t g = gama != NULL ? color_be32_(gama) : 45455u;
        float xy[8] = {0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f, 0.3127f, 0.3290f};
        memset(&space, 0, sizeof(space));
        for (i = 0u; i < 8u && chrm != NULL; ++i) xy[(i + 6u) % 8u] = (float)color_be32_(chrm + i * 4u) / 100000.0f;   /* the white is first */
        /* 45455 is what programs write that mean sRGB. */
        if (g < 45405u || g > 45505u) {
            space.curve[0].kind = LNV_IMAGE_CURVE_PARA_;
            space.curve[0].g = g != 0u ? 100000.0f / (float)g : 0.0f;
            space.curve[0].a = 1.0f;
        }
        space.curve[1] = space.curve[2] = space.curve[0];
        if ((space.curve[0].kind == LNV_IMAGE_CURVE_PARA_ && !(space.curve[0].g >= 0.1f && space.curve[0].g <= 10.0f)) ||
            !lnv_image_primaries_(xy, space.to_srgb)) {
            color_refuse_(f, LNV_IMAGE_COLOR_GAMMA);
        } else {
            color_accept_(f, LNV_IMAGE_COLOR_GAMMA, &space);
        }
    }
    return LNV_OK;
}

/* A profile larger than 64 KB comes in several segments, each with its number and how many there are. */
static LnvResult color_read_jpeg_(const LnvAllocator *allocator, ColorFile_ *f, const uint8_t *p, size_t size)
{
    const uint8_t *part[255];
    uint32_t part_len[255];
    uint32_t total = 0u, count = 0u, components = 3u, i;
    size_t off = 2u, bytes = 0u, at = 0u;
    bool broken = false;
    for (i = 0u; i < 255u; ++i) {
        part[i] = NULL;
        part_len[i] = 0u;
    }
    while (size - off >= 4u) {
        uint32_t marker, len;
        if (p[off] != 0xFFu) break;
        marker = p[off + 1u];
        if (marker == 0xFFu) { ++off; continue; }                                            /* filling */
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) { off += 2u; continue; }   /* without a length */
        if (marker == 0xD9u || marker == 0xDAu) break;
        len = (uint32_t)p[off + 2u] << 8 | p[off + 3u];
        if (len < 2u || (size_t)len > size - off - 2u) break;
        if (marker >= 0xC0u && marker <= 0xCFu && marker != 0xC4u && marker != 0xC8u && marker != 0xCCu && len >= 8u) components = p[off + 9u];
        if (marker == 0xE2u && len >= 16u && memcmp(p + off + 4u, "ICC_PROFILE", 12u) == 0) {
            const uint32_t seq = p[off + 16u], all = p[off + 17u];
            if (count == 0u) total = all;
            if (seq == 0u || seq > all || all != total || part[seq - 1u] != NULL) {
                broken = true;
            } else {
                part[seq - 1u] = p + off + 18u;
                part_len[seq - 1u] = len - 16u;
                bytes += len - 16u;
            }
            ++count;
        }
        off += 2u + (size_t)len;
    }
    if (count == 0u) return LNV_OK;
    if (broken || count != total || bytes > LNV_IMAGE_COLOR_MAX_PROFILE_) {
        color_refuse_(f, LNV_IMAGE_COLOR_ICC);
        return LNV_OK;
    }
    if (total == 1u) {
        (void)color_profile_(f, part[0], part_len[0], components == 1u);
        return LNV_OK;
    }
    if (bytes == 0u) {
        color_refuse_(f, LNV_IMAGE_COLOR_ICC);
        return LNV_OK;
    }
    f->profile = (uint8_t *)lnv_alloc(allocator, bytes, 16u);
    if (f->profile == NULL) return LNV_ERR_OUT_OF_MEMORY;
    f->profile_size = bytes;
    for (i = 0u; i < total; ++i) {
        memcpy(f->profile + at, part[i], part_len[i]);
        at += part_len[i];
    }
    if (!color_profile_(f, f->profile, bytes, components == 1u)) color_file_free_(allocator, f);
    return LNV_OK;
}

static void color_read_webp_(ColorFile_ *f, const uint8_t *p, size_t size)
{
    size_t off = 12u;
    uint32_t i;
    if (size < 30u || memcmp(p + 12, "VP8X", 4u) != 0 || (p[20] & 0x20u) == 0u) return;
    for (i = 0u; i < COLOR_MAX_CHUNKS_ && off < size && size - off >= 8u; ++i) {
        const uint32_t len = color_le32_(p + off + 4u);
        if ((size_t)len > size - off - 8u) break;
        if (memcmp(p + off, "ICCP", 4u) == 0) {
            if (len > LNV_IMAGE_COLOR_MAX_PROFILE_) color_refuse_(f, LNV_IMAGE_COLOR_ICC);
            else (void)color_profile_(f, p + off + 8u, len, false);
            return;
        }
        off += 8u + (size_t)len;
        if ((len & 1u) != 0u) ++off;
    }
    color_refuse_(f, LNV_IMAGE_COLOR_ICC);   /* announced, but not there */
}

static LnvResult color_read_(LnvContext *ctx, const char *fn, const void *data, size_t size, ColorFile_ *f)
{
    const LnvAllocator *allocator = lnv_context_allocator(ctx);
    const uint8_t *p = (const uint8_t *)data;
    const LnvImageFormat format = lnv_image_detect(data, size);
    LnvResult r = LNV_OK;
    memset(f, 0, sizeof(*f));
    f->info = lnv_image_color_info_init();
    if (format == LNV_IMAGE_FORMAT_PNG) r = color_read_png_(allocator, f, p, size);
    else if (format == LNV_IMAGE_FORMAT_JPEG) r = color_read_jpeg_(allocator, f, p, size);
    else if (format == LNV_IMAGE_FORMAT_WEBP) color_read_webp_(f, p, size);
    else if (format != LNV_IMAGE_FORMAT_GIF) return lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED, "%s: unsupported image format", fn);
    if (r != LNV_OK) return lnv_context_fail(ctx, r, "%s: out of memory (color profile)", fn);
    if (f->info.ignored) f->info.convert = f->info.wide = f->info.hdr = false;
    return LNV_OK;
}

LnvResult lnv_image_color_info(LnvContext *ctx, const void *data, size_t size, LnvImageColorInfo *out_info)
{
    static const char fn[] = "lnv_image_color_info";
    ColorFile_ f;
    LnvResult r;
    size_t n;
    LNV_VERIFY_ARG(ctx != NULL && out_info != NULL && (data != NULL || size == 0u));
    if (out_info->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: out_info->size %u is too small", fn, (unsigned)out_info->size);
    }
    r = color_read_(ctx, fn, data, size, &f);
    if (r != LNV_OK) return r;
    color_file_free_(lnv_context_allocator(ctx), &f);
    n = (size_t)out_info->size < sizeof(f.info) ? (size_t)out_info->size : sizeof(f.info);
    f.info.size = (uint32_t)n;
    memcpy(out_info, &f.info, n);
    return LNV_OK;
}

/* ==== The conversion ========================================================================== */

struct LnvImageConv_ {
    const LnvAllocator *allocator;
    size_t bytes;
    bool convert;                       /* false: only from 16 bits to half floats */
    bool wide;                          /* to extended sRGB, in half floats */
    bool deep;                          /* the pixels have 16 bits */
    bool hdr, hlg;
    float max_light;                    /* wide: more than 1 with HDR */
    float m[9];
    float peak_pq;                      /* HDR to sRGB: the brightest of the picture as PQ */
    float tone[COLOR_TONE_ + 1u];       /* ... and what to multiply light with, over its PQ value / peak_pq */
    float encode[COLOR_ENCODE_ + 2u];   /* light 0..1 to sRGB 0..1 */
    float *light[3];                    /* stored value to light: 256, or COLOR_DEEP_ + 2 with 16 bits */
};

static float color_lookup_(const float *table, float at)   /* `at` counts entries, and is inside */
{
    const uint32_t i = (uint32_t)at;
    return table[i] + (table[i + 1u] - table[i]) * (at - (float)i);
}

/* BT.2390 section 5.4.1, as render2d_yuv.hlsl does it for video: what light of `x` (0..1 in PQ, of the peak) is multiplied with. */
static float color_tone_(float x, float peak_pq, float target_pq)
{
    const float ratio = target_pq / peak_pq, ks = 1.5f * ratio - 0.5f > 0.0f ? 1.5f * ratio - 0.5f : 0.0f;
    float t, t2, t3, e2, from;
    if (ratio >= 1.0f || x <= ks) return 1.0f;
    t = (x - ks) / (1.0f - ks);
    t2 = t * t;
    t3 = t2 * t;
    e2 = (2.0f * t3 - 3.0f * t2 + 1.0f) * ks + (t3 - 2.0f * t2 + t) * (1.0f - ks) + (3.0f * t2 - 2.0f * t3) * ratio;
    from = color_pq_to_light_(x * peak_pq);
    return from > 0.0f ? color_pq_to_light_(e2 * peak_pq) / from : 1.0f;
}

/* `shallow`: the pixels will have 8 bits, whatever the file has. */
static LnvResult color_open_(LnvContext *ctx, const char *fn, const void *data, size_t size, bool wide, bool shallow, LnvImageConv_ **out,
                             LnvImageConvInfo_ *out_info)
{
    const LnvAllocator *allocator = lnv_context_allocator(ctx);
    LnvImageConv_ *c;
    ColorFile_ f;
    size_t entries, bytes;
    uint32_t i, k;
    LnvResult r = color_read_(ctx, fn, data, size, &f);
    *out = NULL;
    out_info->whole = out_info->wide = false;
    out_info->max_light = 1.0f;
    if (r != LNV_OK) return r;
    if (f.deep && (f.info.convert || wide)) out_info->whole = true;
    if (shallow) f.deep = false;
    if (!f.info.convert && !(wide && f.deep)) {
        color_file_free_(allocator, &f);
        return LNV_OK;
    }
    entries = f.deep ? COLOR_DEEP_ + 2u : 256u;
    bytes = sizeof(LnvImageConv_) + 3u * entries * sizeof(float);
    c = (LnvImageConv_ *)lnv_alloc(allocator, bytes, 16u);
    if (c == NULL) {
        color_file_free_(allocator, &f);
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (colors)", fn);
    }
    memset(c, 0, sizeof(*c));
    c->allocator = allocator;
    c->bytes = bytes;
    c->convert = f.info.convert;
    c->deep = f.deep;
    c->hdr = f.info.hdr;
    c->hlg = f.info.hdr && f.space.curve[0].kind == LNV_IMAGE_CURVE_HLG_;
    c->wide = wide && (f.info.wide || f.info.hdr || f.deep);
    c->max_light = 1.0f;
    memcpy(c->m, f.space.to_srgb, sizeof(c->m));
    for (i = 0u; i <= COLOR_ENCODE_; ++i) c->encode[i] = color_encode_((float)i / (float)COLOR_ENCODE_);
    c->encode[COLOR_ENCODE_ + 1u] = c->encode[COLOR_ENCODE_];
    for (k = 0u; k < 3u && c->convert; ++k) {
        float *t = c->light[k] = (float *)(void *)(c + 1) + k * entries;
        const float last = f.deep ? (float)COLOR_DEEP_ : 255.0f;
        for (i = 0u; i < entries; ++i) {
            const float x = (float)i / last;
            t[i] = lnv_image_curve_(&f.space.curve[k], x < 1.0f ? x : 1.0f);
            if (f.space.lab) {   /* L* / 100 to light */
                const float l = (t[i] * 100.0f + 16.0f) / 116.0f;
                t[i] = l > 6.0f / 29.0f ? l * l * l : 3.0f * (6.0f / 29.0f) * (6.0f / 29.0f) * (l - 4.0f / 29.0f);
            }
        }
    }
    if (c->hdr) {
        float peak = f.info.max_nits;
        peak = peak >= COLOR_WHITE_NITS_ ? peak : COLOR_WHITE_NITS_;
        peak = peak <= 10000.0f ? peak : 10000.0f;
        c->max_light = peak / COLOR_WHITE_NITS_;
        c->peak_pq = color_light_to_pq_(peak / 10000.0f);
        for (i = 0u; i <= COLOR_TONE_; ++i) {
            c->tone[i] = color_tone_((float)i / (float)COLOR_TONE_, c->peak_pq, color_light_to_pq_(COLOR_WHITE_NITS_ / 10000.0f));
        }
    }
    color_file_free_(allocator, &f);
    out_info->wide = c->wide;
    out_info->max_light = c->wide ? c->max_light : 1.0f;
    *out = c;
    return LNV_OK;
}

static void color_close_(LnvImageConv_ *c)
{
    if (c != NULL) lnv_free(c->allocator, c, c->bytes, 16u);
}

/* Light of one HDR pixel, as the curves give it, to linear sRGB in times white; for a target that has only sRGB also mapped to it. */
static void color_hdr_(const LnvImageConv_ *c, float rgb[3])
{
    float v[3], most, k = 1.0f;
    uint32_t i;
    for (i = 0u; i < 3u; ++i) v[i] = c->m[i * 3u] * rgb[0] + c->m[i * 3u + 1u] * rgb[1] + c->m[i * 3u + 2u] * rgb[2];
    if (c->hlg) {   /* light of the scene: that of a display with 1000 cd/m2, whose system gamma is 1.2 */
        const float y = 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
        k = y > 1e-6f ? 0.1f * powf(y, 0.2f) : 0.0f;
    }
    if (!c->wide) {
        most = rgb[0] > rgb[1] ? rgb[0] : rgb[1];
        most = (most > rgb[2] ? most : rgb[2]) * k;
        if (most > COLOR_WHITE_NITS_ * 0.1f / 10000.0f) {   /* nothing is mapped so far down */
            const float x = color_light_to_pq_(most) / c->peak_pq;
            k *= x < 1.0f ? color_lookup_(c->tone, x * (float)COLOR_TONE_) : COLOR_WHITE_NITS_ / 10000.0f / most;
        }
    }
    k *= 10000.0f / COLOR_WHITE_NITS_;
    for (i = 0u; i < 3u; ++i) v[i] *= k;
    if (!c->wide) {   /* less chroma until nothing is below 0 */
        const float y = 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
        const float low = v[0] < v[1] ? (v[0] < v[2] ? v[0] : v[2]) : (v[1] < v[2] ? v[1] : v[2]);
        if (low < 0.0f) {
            const float t = y > 0.0f ? y / (y - low) : 0.0f;
            for (i = 0u; i < 3u; ++i) v[i] = y > 0.0f ? y + (v[i] - y) * t : 0.0f;
        }
    }
    rgb[0] = v[0];
    rgb[1] = v[1];
    rgb[2] = v[2];
}

/* From light to a value of 8 bits. */
static uint8_t color_store_(const LnvImageConv_ *c, float v)
{
    if (!(v > 0.0f)) return 0u;
    return v >= 1.0f ? 255u : (uint8_t)(color_lookup_(c->encode, v * (float)COLOR_ENCODE_) * 255.0f + 0.5f);
}

static uint16_t color_half_(float v)
{
    uint32_t u, sign;
    memcpy(&u, &v, sizeof(u));
    sign = (u >> 16) & 0x8000u;
    u &= 0x7FFFFFFFu;
    if (u >= 0x477FE000u) return (uint16_t)(sign | (u > 0x7F800000u ? 0u : 0x7BFFu));   /* the largest; not a number: 0 */
    if (u < 0x38800000u) {   /* less than the smallest normal one */
        const float a = v < 0.0f ? -v : v;
        return (uint16_t)(sign | (uint32_t)(a * 16777216.0f + 0.5f));
    }
    u += 0x0FFFu + ((u >> 13) & 1u);   /* to the nearest, to even in the middle */
    return (uint16_t)(sign | ((u - 0x38000000u) >> 13));
}

/* Extended sRGB: the curve goes on above 1, and is mirrored below 0. */
static float color_extend_(const LnvImageConv_ *c, float v)
{
    const float a = v < 0.0f ? -v : v;
    const float e = a < 1.0f ? color_lookup_(c->encode, a * (float)COLOR_ENCODE_) : color_encode_(a);
    return v < 0.0f ? -e : e;
}

static float color_light_(const LnvImageConv_ *c, uint32_t channel, uint32_t value)
{
    return c->deep ? color_lookup_(c->light[channel], (float)value * ((float)COLOR_DEEP_ / 65535.0f)) : c->light[channel][value];
}

/* Straight pixels, with 8 bits as R, G, B, A or with 16 as B, G, R, A, to straight RGBA8 (`out` may be `in` if that has 8 bits). */
static void color_to_rgba8_(const LnvImageConv_ *c, const void *in, uint8_t *out, size_t count)
{
    const uint8_t *p = (const uint8_t *)in;
    const float *const m = c->m;
    uint32_t last[3] = {0x10000u, 0u, 0u};
    size_t i;
    for (i = 0u; i < count; ++i, out += 4) {
        uint32_t r, g, b;
        float v[3];
        if (c->deep) {
            b = (uint32_t)p[0] | (uint32_t)p[1] << 8;
            g = (uint32_t)p[2] | (uint32_t)p[3] << 8;
            r = (uint32_t)p[4] | (uint32_t)p[5] << 8;
            out[3] = p[7];
            p += 8;
        } else {
            r = p[0];
            g = p[1];
            b = p[2];
            out[3] = p[3];
            p += 4;
        }
        if (r == last[0] && g == last[1] && b == last[2]) {   /* areas of one colour are common */
            memcpy(out, out - 4, 3u);
            continue;
        }
        last[0] = r;
        last[1] = g;
        last[2] = b;
        v[0] = color_light_(c, 0u, r);
        v[1] = color_light_(c, 1u, g);
        v[2] = color_light_(c, 2u, b);
        if (c->hdr) {
            color_hdr_(c, v);
            out[0] = color_store_(c, v[0]);
            out[1] = color_store_(c, v[1]);
            out[2] = color_store_(c, v[2]);
        } else {
            out[0] = color_store_(c, m[0] * v[0] + m[1] * v[1] + m[2] * v[2]);
            out[1] = color_store_(c, m[3] * v[0] + m[4] * v[1] + m[5] * v[2]);
            out[2] = color_store_(c, m[6] * v[0] + m[7] * v[1] + m[8] * v[2]);
        }
    }
}

/* ... to half floats in extended sRGB. */
static void color_to_half_(const LnvImageConv_ *c, const void *in, uint16_t *out, size_t count, bool premultiply)
{
    const uint8_t *p = (const uint8_t *)in;
    const float *const m = c->m;
    size_t i;
    uint32_t k;
    for (i = 0u; i < count; ++i, out += 4) {
        uint32_t s[3];
        float v[3], a;
        if (c->deep) {
            s[2] = (uint32_t)p[0] | (uint32_t)p[1] << 8;
            s[1] = (uint32_t)p[2] | (uint32_t)p[3] << 8;
            s[0] = (uint32_t)p[4] | (uint32_t)p[5] << 8;
            a = (float)((uint32_t)p[6] | (uint32_t)p[7] << 8) / 65535.0f;
            p += 8;
        } else {
            s[0] = p[0];
            s[1] = p[1];
            s[2] = p[2];
            a = (float)p[3] / 255.0f;
            p += 4;
        }
        for (k = 0u; k < 3u; ++k) v[k] = c->convert ? color_light_(c, k, s[k]) : (float)s[k] / (c->deep ? 65535.0f : 255.0f);
        if (c->hdr) {
            color_hdr_(c, v);
        } else if (c->convert) {
            const float r = v[0], g = v[1], b = v[2];
            for (k = 0u; k < 3u; ++k) v[k] = m[k * 3u] * r + m[k * 3u + 1u] * g + m[k * 3u + 2u] * b;
        }
        for (k = 0u; k < 3u; ++k) out[k] = color_half_((c->convert ? color_extend_(c, v[k]) : v[k]) * (premultiply ? a : 1.0f));
        out[3] = color_half_(a);
    }
}

/* ==== Decoding ================================================================================ */

static LnvResult color_decode_(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *dd, LnvImage *out)
{
    LnvImageDecodeDesc plain = *dd;
    LnvImageConv_ *c = NULL;
    LnvImageConvInfo_ info;
    LnvResult r;
    size_t count;
    if (dd->color->wide) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: with lnv_image_color_wide() use lnv_image_decode_wide", fn);
    }
    plain.color = NULL;
    r = color_open_(ctx, fn, data, size, false, false, &c, &info);
    if (r != LNV_OK) return r;
    if (c == NULL) return lnv_image_decode(ctx, data, size, &plain, out);
    plain.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
    if (c->deep) {   /* the 8 bits go to the front of the 16; the rest of the memory is given back with a smaller copy */
        LnvImage deep;
        r = lnv_image_decode_png16_(ctx, fn, data, size, &plain, &deep);
        if (r == LNV_OK) {
            count = (size_t)deep.width * deep.height;
            *out = deep;
            out->stride = deep.width * 4u;
            out->pixels_size = count * 4u;
            out->pixels = (uint8_t *)lnv_alloc(c->allocator, out->pixels_size, 16u);
            if (out->pixels != NULL) color_to_rgba8_(c, deep.pixels, out->pixels, count);
            else r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%ux%u)", fn, (unsigned)deep.width, (unsigned)deep.height);
            lnv_image_free(&deep);
        }
    } else {
        r = lnv_image_decode(ctx, data, size, &plain, out);
        if (r == LNV_OK) color_to_rgba8_(c, out->pixels, out->pixels, (size_t)out->width * out->height);
    }
    color_close_(c);
    if (r != LNV_OK) {
        memset(out, 0, sizeof(*out));
        return r;
    }
    if (dd->alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED) {
        lnv_image_premultiply_rgba8(out->pixels, (size_t)out->width * out->height);
        out->alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    }
    return LNV_OK;
}

static LnvResult color_decode_wide_(LnvContext *ctx, const char *fn, const void *data, size_t size, const LnvImageDecodeDesc *desc, LnvWideImage *out)
{
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    LnvImageAlpha alpha;
    LnvImageConv_ *c = NULL;
    LnvImageConvInfo_ info;
    LnvImage image;
    size_t count, bytes;
    LnvResult r;
    if (desc != NULL) memcpy(&dd, desc, desc->size < sizeof(dd) ? desc->size : sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.color = NULL;
    alpha = dd.alpha;
    r = color_open_(ctx, fn, data, size, true, false, &c, &info);
    if (r != LNV_OK) return r;
    if (c != NULL && alpha <= LNV_IMAGE_ALPHA_PREMULTIPLIED) dd.alpha = LNV_IMAGE_ALPHA_STRAIGHT;   /* others are refused by the decoder */
    r = c != NULL && c->deep ? lnv_image_decode_png16_(ctx, fn, data, size, &dd, &image) : lnv_image_decode(ctx, data, size, &dd, &image);
    if (r != LNV_OK) {
        color_close_(c);
        return r;
    }
    out->width = image.width;
    out->height = image.height;
    out->alpha = alpha;
    out->allocator = image.allocator;
    out->max_light = 1.0f;
    count = (size_t)image.width * image.height;
    if (c == NULL || !c->wide) {   /* 8 bits are enough */
        if (c != NULL) {
            color_to_rgba8_(c, image.pixels, image.pixels, count);
            if (alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED) lnv_image_premultiply_rgba8(image.pixels, count);
        }
        out->format = LNV_IMAGE_PIXELS_RGBA8;
        out->stride = image.stride;
        out->pixels = image.pixels;
        out->pixels_size = image.pixels_size;
        color_close_(c);
        return LNV_OK;
    }
    out->format = LNV_IMAGE_PIXELS_RGBA16F;
    out->stride = image.width * 8u;
    out->max_light = c->max_light;
    if (c->deep) {   /* the same size: in place */
        color_to_half_(c, image.pixels, (uint16_t *)(void *)image.pixels, count, alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED);
        out->pixels = image.pixels;
        out->pixels_size = image.pixels_size;
        color_close_(c);
        return LNV_OK;
    }
    if (lnv_mul_overflow_size(count, 8u, &bytes) || (out->pixels = (uint8_t *)lnv_alloc(image.allocator, bytes, 16u)) == NULL) {
        r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%ux%u)", fn, (unsigned)image.width, (unsigned)image.height);
    } else {
        out->pixels_size = bytes;
        color_to_half_(c, image.pixels, (uint16_t *)(void *)out->pixels, count, alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED);
    }
    lnv_image_free(&image);
    color_close_(c);
    return r;
}

LnvResult lnv_image_decode_wide(LnvContext *ctx, const void *data, size_t size, const LnvImageDecodeDesc *desc, LnvWideImage *out_image)
{
    static const char fn[] = "lnv_image_decode_wide";
    LnvWideImage image = lnv_wide_image_init();
    LnvResult r;
    LNV_VERIFY_ARG(out_image != NULL);
    if (out_image->size != (uint32_t)sizeof(LnvWideImage)) {
        return ctx != NULL ? lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: out_image->size %u, want %u", fn, (unsigned)out_image->size,
                                              (unsigned)sizeof(LnvWideImage))
                           : LNV_ERR_INVALID_ARGUMENT;
    }
    *out_image = image;
    LNV_VERIFY_ARG(ctx != NULL && (data != NULL || size == 0u));
    if (desc != NULL && !LNV_DESC_HAS(desc, LnvImageDecodeDesc, limits)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    r = color_decode_wide_(ctx, fn, data, size, desc, &image);
    if (r == LNV_OK) *out_image = image;
    return r;
}

void lnv_wide_image_free(LnvWideImage *image)
{
    if (image == NULL) return;
    if (image->pixels != NULL && image->allocator != NULL) lnv_free(image->allocator, image->pixels, image->pixels_size, 16u);
    *image = lnv_wide_image_init();
}

/* ==== Scaling half floats, for the provider ==================================================== */

static void color_unhalf_(const uint16_t *h, float out[4])
{
    uint32_t k;
    for (k = 0u; k < 4u; ++k) {
        const uint32_t u = (uint32_t)(h[k] & 0x7FFFu) << 13;
        float v;
        memcpy(&v, &u, sizeof(v));
        v *= 5.192296858534828e33f;   /* 2^112, the difference of the exponents */
        out[k] = (h[k] & 0x8000u) != 0u ? -v : v;
    }
}

/* What pixel `i` of the result is made of: `count` of the source, from `first`; the weights of the ends and of those between. */
typedef struct ColorSpan_ {
    uint32_t first, count;
    float head, between, tail;
} ColorSpan_;

static ColorSpan_ color_span_(double from, double length, uint32_t result, uint32_t i, uint32_t size)
{
    const double step = length / (double)result;
    ColorSpan_ s;
    if (length >= (double)result) {   /* smaller: the mean of the area */
        double a = from + (double)i * step, b = from + (double)(i + 1u) * step, scale;
        uint32_t last;
        a = a > 0.0 ? a : 0.0;
        b = b < (double)size ? b : (double)size;
        s.first = (uint32_t)a;
        if (s.first >= size) s.first = size - 1u;
        last = (uint32_t)b;
        if ((double)last >= b && last > s.first) --last;
        if (last >= size) last = size - 1u;
        s.count = last - s.first + 1u;
        if (s.count == 1u) {
            s.head = 1.0f;
            s.between = s.tail = 0.0f;
            return s;
        }
        scale = 1.0 / (b - a);
        s.head = (float)(((double)(s.first + 1u) - a) * scale);
        s.between = (float)scale;
        s.tail = (float)((b - (double)last) * scale);
    } else {   /* larger: between the two nearest */
        double at = from + ((double)i + 0.5) * step - 0.5;
        at = at > 0.0 ? at : 0.0;
        at = at < (double)(size - 1u) ? at : (double)(size - 1u);
        s.first = (uint32_t)at;
        s.count = s.first + 1u < size ? 2u : 1u;
        s.tail = (float)(at - (double)s.first);
        s.head = s.count == 2u ? 1.0f - s.tail : 1.0f;
        s.between = 0.0f;
    }
    return s;
}

static float color_weight_(const ColorSpan_ *s, uint32_t k) { return k == 0u ? s->head : k + 1u < s->count ? s->between : s->tail; }

static LnvResult color_scale_(const LnvAllocator *allocator, const uint16_t *src, uint32_t sw, uint32_t sh, const double part[4], uint16_t *dst,
                              uint32_t dw, uint32_t dh, bool straight)
{
    const size_t row_bytes = (size_t)dw * 4u * sizeof(float);
    float *row = (float *)lnv_alloc(allocator, row_bytes, 16u);
    uint32_t x, y, i, j, k;
    if (row == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (y = 0u; y < dh; ++y) {
        const ColorSpan_ ys = color_span_(part[1], part[3], dh, y, sh);
        memset(row, 0, row_bytes);
        for (j = 0u; j < ys.count; ++j) {
            const uint16_t *line = src + (size_t)(ys.first + j) * sw * 4u;
            const float wy = color_weight_(&ys, j);
            for (x = 0u; x < dw; ++x) {
                const ColorSpan_ xs = color_span_(part[0], part[2], dw, x, sw);
                for (i = 0u; i < xs.count; ++i) {
                    const float w = wy * color_weight_(&xs, i);
                    float v[4];
                    color_unhalf_(line + (size_t)(xs.first + i) * 4u, v);
                    for (k = 0u; k < 4u; ++k) row[x * 4u + k] += v[k] * w;
                }
            }
        }
        for (x = 0u; x < dw; ++x, dst += 4) {
            const float *v = row + (size_t)x * 4u, a = v[3];
            const float by = !straight ? 1.0f : a > 0.0f ? 1.0f / a : 0.0f;
            for (k = 0u; k < 3u; ++k) dst[k] = color_half_(v[k] * by);
            dst[3] = color_half_(a);
        }
    }
    lnv_free(allocator, row, row_bytes, 16u);
    return LNV_OK;
}

/* ==== The two modes =========================================================================== */

static LnvResult color_open_srgb_(LnvContext *ctx, const char *fn, const void *data, size_t size, LnvImageConv_ **out, LnvImageConvInfo_ *out_info)
{
    return color_open_(ctx, fn, data, size, false, true, out, out_info);
}

static LnvResult color_open_wide_(LnvContext *ctx, const char *fn, const void *data, size_t size, LnvImageConv_ **out, LnvImageConvInfo_ *out_info)
{
    return color_open_(ctx, fn, data, size, true, true, out, out_info);
}

static void color_convert_srgb_(const LnvImageConv_ *c, const uint8_t *rgba, void *out, size_t count, bool premultiply)
{
    color_to_rgba8_(c, rgba, (uint8_t *)out, count);
    if (premultiply) lnv_image_premultiply_rgba8((uint8_t *)out, count);
}

static void color_convert_wide_(const LnvImageConv_ *c, const uint8_t *rgba, void *out, size_t count, bool premultiply)
{
    if (c->wide) color_to_half_(c, rgba, (uint16_t *)out, count, premultiply);
    else color_convert_srgb_(c, rgba, out, count, premultiply);
}

const LnvImageColorMode *lnv_image_color_srgb(void)
{
    static const LnvImageColorOps_ ops = {color_decode_, color_open_srgb_, color_convert_srgb_, color_close_, NULL, NULL};
    static const LnvImageColorMode mode = {false, &ops};
    return &mode;
}

const LnvImageColorMode *lnv_image_color_wide(void)
{
    static const LnvImageColorOps_ ops = {color_decode_, color_open_wide_, color_convert_wide_, color_close_, color_scale_, color_decode_wide_};
    static const LnvImageColorMode mode = {true, &ops};
    return &mode;
}
