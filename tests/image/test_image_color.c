/*
 * Lunivect Image tests - what a file says about its colours (RFC-0055 section 8). SPDX-License-Identifier: MIT
 *
 * The files and what they have to become are from make_color_images.py, which works that out on its own.
 */
#include "image_color_expected.h"
#include "image_data.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/image.h"
#include "lunivect/image_provider.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CASES_ (sizeof(k_color_cases) / sizeof(k_color_cases[0]))

typedef struct IclAlloc_ {
    LnvTrackingAllocator track;
    LnvAllocator iface;
    size_t fail_at, count;      /* 1-based; 0: never */
    size_t largest;
} IclAlloc_;

static void *icl_alloc_(void *user, size_t size, size_t align)
{
    IclAlloc_ *a = (IclAlloc_ *)user;
    if (size > a->largest) a->largest = size;
    if (++a->count == a->fail_at) return NULL;
    return a->track.iface.alloc(a->track.iface.user, size, align);
}

static void *icl_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    IclAlloc_ *a = (IclAlloc_ *)user;
    if (++a->count == a->fail_at) return NULL;
    return a->track.iface.realloc(a->track.iface.user, ptr, old_size, new_size, align);
}

static void icl_free_(void *user, void *ptr, size_t size, size_t align)
{
    IclAlloc_ *a = (IclAlloc_ *)user;
    a->track.iface.free(a->track.iface.user, ptr, size, align);
}

static LnvContext *icl_context_(IclAlloc_ *a)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    memset(a, 0, sizeof(*a));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&a->track, NULL));
    a->iface.size = (uint32_t)sizeof(LnvAllocator);
    a->iface.alloc = icl_alloc_;
    a->iface.realloc = icl_realloc_;
    a->iface.free = icl_free_;
    a->iface.user = a;
    cd.allocator = &a->iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    return ctx;
}

static void icl_context_end_(LnvContext *ctx, IclAlloc_ *a)
{
    LnvAllocStats stats;
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&a->track, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&a->track);
}

static unsigned char *icl_file_(const char *name, size_t *len)
{
    char path[64];
    (void)snprintf(path, sizeof(path), "color/%s", name);
    return lnv_image_test_data_(path, len);
}

static LnvImageDecodeDesc icl_desc_(const LnvImageColorMode *mode, LnvImageAlpha alpha)
{
    static const LnvImageCodec *webp[1];
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    webp[0] = lnv_image_codec_webp();
    dd.alpha = alpha;
    dd.codecs = webp;
    dd.codec_count = 1u;
    dd.color = mode;
    return dd;
}

static float icl_half_(const uint8_t *p)
{
    const uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8, e = (h >> 10) & 31u, m = h & 1023u;
    const float v = e == 0u ? (float)m / 16777216.0f : e == 31u ? 1e9f : ldexpf((float)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

static bool icl_near_(const char *file, uint32_t pixel, const uint8_t *got, const uint8_t *want, int by)
{
    uint32_t k;
    for (k = 0u; k < 4u; ++k) {
        if (abs((int)got[k] - (int)want[k]) > (k < 3u ? by : 0)) {
            lnv_test_failf(__FILE__, __LINE__, "%s, pixel %u: %u %u %u %u, want %u %u %u %u", file, (unsigned)pixel, got[0], got[1], got[2],
                           got[3], want[0], want[1], want[2], want[3]);
            return false;
        }
    }
    return true;
}

/* The 16 pixels of a file: JPEG has blocks of 8 x 8 of each. */
static const uint8_t *icl_pixel_(const uint8_t *pixels, uint32_t width, uint32_t stride, uint32_t bytes, uint32_t i)
{
    const uint32_t cell = width / 4u, at = cell > 1u ? 3u : 0u;
    return pixels + (size_t)((i / 4u) * cell + at) * stride + (size_t)((i % 4u) * cell + at) * bytes;
}

/* ---- tests ---------------------------------------------------------------------------------- */

static void test_files(void)
{
    IclAlloc_ alloc;
    LnvContext *ctx = icl_context_(&alloc);
    size_t n;
    for (n = 0u; n < CASES_; ++n) {
        const ColorCase *c = &k_color_cases[n];
        const LnvImageDecodeDesc raw = icl_desc_(NULL, LNV_IMAGE_ALPHA_STRAIGHT);
        LnvImageDecodeDesc dd = icl_desc_(lnv_image_color_srgb(), LNV_IMAGE_ALPHA_STRAIGHT);
        LnvImageColorInfo info = lnv_image_color_info_init();
        LnvImage plain, image, premul;
        LnvWideImage wide = lnv_wide_image_init(), wide_premul = lnv_wide_image_init();
        size_t len = 0u;
        uint32_t i, k;
        bool good = true;
        unsigned char *data = icl_file_(c->file, &len);
        LNV_REQUIRE(data != NULL);
        LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
        if (info.source != c->source || info.ignored != c->ignored || info.convert != c->convert || info.wide != c->wide || info.hdr != c->hdr ||
            fabsf(info.max_nits - c->max_nits) > 0.01f) {
            lnv_test_failf(__FILE__, __LINE__, "%s: source %u, ignored %d, convert %d, wide %d, hdr %d, %.1f nits", c->file, (unsigned)info.source,
                           info.ignored, info.convert, info.wide, info.hdr, (double)info.max_nits);
        }

        LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &raw, &plain));
        LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &image));
        LNV_REQUIRE(plain.pixels != NULL && image.pixels != NULL);
        LNV_CHECK(image.width == plain.width && image.height == plain.height && image.stride == plain.stride);
        LNV_CHECK(image.alpha == LNV_IMAGE_ALPHA_STRAIGHT && image.pixels_size == plain.pixels_size);
        if (c->srgb == NULL) {
            LNV_CHECK(memcmp(image.pixels, plain.pixels, plain.pixels_size) == 0);   /* every byte */
        } else {
            for (i = 0u; i < 16u && good; ++i) good = icl_near_(c->file, i, icl_pixel_(image.pixels, image.width, image.stride, 4u, i), c->srgb[i], 1);
        }
        dd.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
        LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &premul));
        LNV_CHECK_EQ_U64(premul.alpha, LNV_IMAGE_ALPHA_PREMULTIPLIED);
        lnv_image_premultiply_rgba8(image.pixels, (size_t)image.width * image.height);
        LNV_CHECK(premul.pixels != NULL && memcmp(premul.pixels, image.pixels, image.pixels_size) == 0);

        dd.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
        LNV_CHECK_OK(lnv_image_decode_wide(ctx, data, len, &dd, &wide));
        dd.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
        LNV_CHECK_OK(lnv_image_decode_wide(ctx, data, len, &dd, &wide_premul));
        LNV_REQUIRE(wide.pixels != NULL && wide_premul.pixels != NULL);
        LNV_CHECK(wide.width == plain.width && wide.height == plain.height && wide.alpha == LNV_IMAGE_ALPHA_STRAIGHT);
        if (c->extended == NULL) {
            LNV_CHECK_EQ_U64(wide.format, LNV_IMAGE_PIXELS_RGBA8);
            LNV_CHECK_EQ_U64(wide.stride, wide.width * 4u);
            LNV_CHECK(wide.max_light == 1.0f);
            lnv_image_free(&image);
            dd.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
            LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &image));
            LNV_CHECK(memcmp(wide.pixels, image.pixels, image.pixels_size) == 0);
            LNV_CHECK(memcmp(wide_premul.pixels, premul.pixels, premul.pixels_size) == 0);
        } else {
            LNV_CHECK_EQ_U64(wide.format, LNV_IMAGE_PIXELS_RGBA16F);
            LNV_CHECK_EQ_U64(wide.stride, wide.width * 8u);
            LNV_CHECK_EQ_U64(wide.pixels_size, (size_t)wide.stride * wide.height);
            LNV_CHECK_NEAR(wide.max_light, c->hdr ? c->max_nits / 203.0f : 1.0f, 1e-3f);
            for (i = 0u, good = true; i < 16u && good; ++i) {
                const uint8_t *p = icl_pixel_(wide.pixels, wide.width, wide.stride, 8u, i);
                const uint8_t *q = icl_pixel_(wide_premul.pixels, wide.width, wide.stride, 8u, i);
                const float a = c->extended[i][3];
                for (k = 0u; k < 4u && good; ++k) {
                    const float want = c->extended[i][k], v = icl_half_(p + k * 2u), w = icl_half_(q + k * 2u);
                    const float by = (fabsf(want) > 1.0f ? fabsf(want) : 1.0f) / 1024.0f;
                    if (!(fabsf(v - want) <= by) || !(fabsf(w - (k < 3u ? want * a : want)) <= by)) {
                        lnv_test_failf(__FILE__, __LINE__, "%s, pixel %u.%u: %.5f and %.5f, want %.5f, alpha %.3f", c->file, (unsigned)i, (unsigned)k,
                                       (double)v, (double)w, (double)want, (double)a);
                        good = false;
                    }
                }
            }
        }
        lnv_image_free(&plain);
        lnv_image_free(&image);
        lnv_image_free(&premul);
        lnv_wide_image_free(&wide);
        lnv_wide_image_free(&wide_premul);
        LNV_CHECK(wide.size == (uint32_t)sizeof(wide) && wide.pixels == NULL);
        free(data);
    }
    icl_context_end_(ctx, &alloc);
}

/* Without a profile: `wide` keeps the 16 bits, `srgb` gives what there was before. */
static void test_sixteen_bits(void)
{
    LnvContext *ctx = NULL;
    LnvImageDecodeDesc dd = icl_desc_(lnv_image_color_srgb(), LNV_IMAGE_ALPHA_STRAIGHT);
    LnvImage plain, image;
    LnvWideImage wide = lnv_wide_image_init();
    size_t len = 0u;
    uint32_t i, k, between = 0u;
    unsigned char *data = icl_file_("deep.png", &len);
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_image_decode(ctx, data, len, NULL, &plain));
    LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &image));
    LNV_CHECK(memcmp(plain.pixels, image.pixels, plain.pixels_size) == 0);
    LNV_CHECK_OK(lnv_image_decode_wide(ctx, data, len, NULL, &wide));
    LNV_REQUIRE(wide.pixels != NULL);
    LNV_CHECK_EQ_U64(wide.format, LNV_IMAGE_PIXELS_RGBA16F);
    LNV_CHECK(wide.max_light == 1.0f);
    for (i = 0u; i < 16u; ++i) {
        for (k = 0u; k < 4u; ++k) {
            const float v = icl_half_(wide.pixels + i * 8u + k * 2u), high = (float)plain.pixels[i * 4u + k];
            LNV_CHECK(v * 65535.0f >= high * 256.0f - 32.0f && v * 65535.0f <= high * 256.0f + 255.0f + 32.0f);
            if (fabsf(v * 255.0f - floorf(v * 255.0f + 0.5f)) > 0.2f) ++between;
        }
    }
    LNV_CHECK(between > 8u);   /* the low bytes are there */
    lnv_image_free(&plain);
    lnv_image_free(&image);
    lnv_wide_image_free(&wide);
    free(data);
    lnv_context_destroy(ctx);
}

static uint32_t icl_be32_(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void icl_put32_(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static unsigned char *icl_chunk_(unsigned char *png, size_t len, const char *type)
{
    size_t off = 8u;
    while (off + 12u <= len) {
        if (memcmp(png + off + 4u, type, 4u) == 0) return png + off;
        off += 12u + icl_be32_(png + off);
    }
    LNV_CHECK(false);
    return png;
}

/* Five descriptions that contradict each other: the best counts, and a broken one leaves the word to the next. */
static void test_order(void)
{
    static const struct {
        const char *type;
        uint32_t source;
        bool convert;
    } order[] = {{"cICP", LNV_IMAGE_COLOR_CICP, true}, {"iCCP", LNV_IMAGE_COLOR_ICC, true}, {"sRGB", LNV_IMAGE_COLOR_SRGB, false},
                 {"gAMA", LNV_IMAGE_COLOR_GAMMA, true}};
    LnvContext *ctx = NULL;
    LnvImageColorInfo info = lnv_image_color_info_init();
    size_t len = 0u;
    uint32_t i, k;
    unsigned char *data = icl_file_("all.png", &len), *copy;
    LNV_REQUIRE(data != NULL);
    copy = (unsigned char *)malloc(len);
    LNV_REQUIRE(copy != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    memcpy(copy, data, len);
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
        LNV_CHECK_EQ_U64(info.source, order[i].source);
        LNV_CHECK(info.convert == order[i].convert && !info.ignored);
        icl_chunk_(data, len, order[i].type)[4] = 'x';   /* another kind */
    }
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));   /* cHRM alone: with the curve of sRGB */
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_GAMMA && info.convert && info.wide);

    memcpy(data, copy, len);
    icl_chunk_(data, len, "cICP")[8 + 2] = 1u;   /* YCbCr */
    icl_chunk_(data, len, "iCCP")[8 + 7] ^= 0xFFu;
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_SRGB && !info.ignored && !info.convert);
    icl_chunk_(data, len, "sRGB")[4] = 'x';
    memset(icl_chunk_(data, len, "gAMA") + 8, 0, 4u);
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_GAMMA && info.ignored && !info.convert && !info.wide);
    /* The triangle of cHRM has no area; and a white outside of it */
    memcpy(data, copy, len);
    for (i = 0u; i < 3u; ++i) icl_chunk_(data, len, order[i].type)[4] = 'x';
    for (k = 1u; k < 4u; ++k) memcpy(icl_chunk_(data, len, "cHRM") + 8u + k * 8u, icl_chunk_(copy, len, "cHRM") + 8u + 8u, 8u);
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_GAMMA && info.ignored);
    memcpy(icl_chunk_(data, len, "cHRM") + 8u, "\0\1\x5F\x90\0\0\x27\x10", 8u);   /* 0.9, 0.1 */
    memcpy(icl_chunk_(data, len, "cHRM") + 16u, icl_chunk_(copy, len, "cHRM") + 16u, 24u);
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_GAMMA && info.ignored);

    /* 45455 is what is written for sRGB, and what lies next to it is meant so. */
    memcpy(data, copy, len);
    for (i = 0u; i < 3u; ++i) icl_chunk_(data, len, order[i].type)[4] = 'x';
    icl_chunk_(data, len, "cHRM")[4] = 'x';
    for (i = 45400u; i <= 45510u; ++i) {
        icl_put32_(icl_chunk_(data, len, "gAMA") + 8, i);
        LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
        LNV_CHECK(info.source == LNV_IMAGE_COLOR_GAMMA && !info.ignored && info.convert == (i < 45405u || i > 45505u));
    }
    /* The first of two counts, here one that cannot be read, */
    memcpy(data, copy, len);
    LNV_REQUIRE(icl_chunk_(data, len, "gAMA") < icl_chunk_(data, len, "iCCP") && icl_chunk_(data, len, "gAMA") < icl_chunk_(data, len, "cICP"));
    memcpy(icl_chunk_(data, len, "gAMA") + 4, "cICP", 4u);
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_ICC && !info.ignored && info.convert);
    /* and what comes after the picture does not. */
    memcpy(data, copy, len);
    memcpy(icl_chunk_(data, len, "cHRM") + 4, "IDAT", 4u);   /* it is the first of them */
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_NONE && !info.convert);
    free(copy);
    free(data);
    lnv_context_destroy(ctx);
}

/* cICP: what is read, and what is not. */
static void test_cicp(void)
{
    static const struct {
        unsigned char p[4];
        bool ignored, convert, wide, hdr;
    } c[] = {{{1, 1, 0, 1}, false, false, false, false}, {{1, 13, 0, 1}, false, false, false, false}, {{1, 4, 0, 1}, false, true, false, false},
             {{9, 15, 0, 1}, false, true, true, false},  {{12, 6, 0, 1}, false, true, true, false},   {{1, 16, 0, 1}, false, true, false, true},
             {{9, 18, 0, 1}, false, true, true, true},   {{2, 13, 0, 1}, true, false, false, false},  {{1, 2, 0, 1}, true, false, false, false},
             {{1, 13, 1, 1}, true, false, false, false}, {{1, 13, 0, 0}, true, false, false, false},  {{1, 13, 0, 2}, true, false, false, false},
             {{0, 0, 0, 0}, true, false, false, false},  {{255, 255, 255, 255}, true, false, false, false}};
    LnvContext *ctx = NULL;
    size_t len = 0u, i;
    unsigned char *data = icl_file_("cicp_p3.png", &len);
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    for (i = 0u; i < sizeof(c) / sizeof(c[0]); ++i) {
        LnvImageColorInfo info = lnv_image_color_info_init();
        memcpy(icl_chunk_(data, len, "cICP") + 8, c[i].p, 4u);
        LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
        if (info.source != LNV_IMAGE_COLOR_CICP || info.ignored != c[i].ignored || info.convert != c[i].convert || info.wide != c[i].wide ||
            info.hdr != c[i].hdr) {
            lnv_test_failf(__FILE__, __LINE__, "%u %u %u %u: source %u, ignored %d, convert %d, wide %d, hdr %d", c[i].p[0], c[i].p[1], c[i].p[2],
                           c[i].p[3], (unsigned)info.source, info.ignored, info.convert, info.wide, info.hdr);
        }
        LNV_CHECK_NEAR(info.max_nits, c[i].hdr ? 1000.0f : 0.0f, 0.01f);
    }
    free(data);
    /* The brightest pixel, else the brightest that the screen of its author can do. HLG is of no fixed brightness: 1000. */
    data = icl_file_("cicp_pq.png", &len);
    LNV_REQUIRE(data != NULL);
    for (i = 0u; i < 4u; ++i) {
        static const float nits[4] = {2000.0f, 1000.0f, 4000.0f, 1000.0f};
        LnvImageColorInfo info = lnv_image_color_info_init();
        icl_chunk_(data, len, "cICP")[8 + 1] = i == 1u ? 18u : 16u;
        if (i == 2u) icl_chunk_(data, len, "cLLI")[4] = 'x';
        if (i == 3u) icl_chunk_(data, len, "mDCV")[4] = 'x';
        LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
        LNV_CHECK(info.hdr);
        LNV_CHECK_NEAR(info.max_nits, nits[i], 0.01f);
    }
    free(data);
    lnv_context_destroy(ctx);
}

/* Where the profile of a JPEG with one segment starts, and its size. */
static unsigned char *icl_jpeg_profile_(unsigned char *jpg, size_t len, size_t *out_size)
{
    size_t off = 2u;
    while (off + 4u <= len) {
        const uint32_t n = (uint32_t)jpg[off + 2u] << 8 | jpg[off + 3u];
        if (jpg[off + 1u] == 0xE2u) {
            *out_size = n - 16u;
            return jpg + off + 18u;
        }
        off += 2u + n;
    }
    LNV_CHECK(false);
    return jpg;
}

static unsigned char *icl_tag_(unsigned char *icc, const char *name)   /* its entry in the table */
{
    uint32_t i;
    for (i = 0u; i < icl_be32_(icc + 128); ++i) {
        if (memcmp(icc + 132u + i * 12u, name, 4u) == 0) return icc + 132u + i * 12u;
    }
    LNV_CHECK(false);
    return icc;
}

/* Profiles with one thing wrong: the picture is decoded as if there were none. The JPEG has its profile as it is, not compressed. */
static void test_broken_profiles(void)
{
    LnvContext *ctx = NULL;
    size_t len = 0u, size = 0u;
    uint32_t i, still = 0u;
    unsigned char *data = icl_file_("p3.jpg", &len), *copy;
    LnvImage plain;
    LNV_REQUIRE(data != NULL);
    copy = (unsigned char *)malloc(len);
    LNV_REQUIRE(copy != NULL);
    memcpy(copy, data, len);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_image_decode(ctx, data, len, NULL, &plain));
    for (i = 0u; i < 24u; ++i) {
        const LnvImageDecodeDesc dd = icl_desc_(lnv_image_color_srgb(), LNV_IMAGE_ALPHA_STRAIGHT);
        LnvImageColorInfo info = lnv_image_color_info_init();
        LnvImage image;
        unsigned char *icc, *trc;
        bool fine = false;
        memcpy(data, copy, len);
        icc = icl_jpeg_profile_(data, len, &size);
        trc = icc + icl_be32_(icl_tag_(icc, "gTRC") + 4);
        switch (i) {
        case 0u: icl_put32_(icc, (uint32_t)size + 1u); break;                       /* longer than what is there */
        case 1u: icl_put32_(icc, 131u); break;
        case 2u: icc[36] = 'x'; break;                                              /* acsp */
        case 3u: memcpy(icc + 12, "link", 4u); break;
        case 4u: memcpy(icc + 16, "CMYK", 4u); break;
        case 5u: memcpy(icc + 20, "RGB ", 4u); break;
        case 6u: memcpy(icc + 20, "Lab ", 4u); break;                               /* not with a matrix */
        case 7u: icl_put32_(icc + 128, 101u); break;
        case 8u: icl_put32_(icc + 128, 0xFFFFFFFFu); break;
        case 9u: icl_put32_(icc + 128, 3u); break;                                  /* bXYZ and the curves are not in it */
        case 10u: icl_put32_(icl_tag_(icc, "rXYZ") + 4, (uint32_t)size - 19u); break;
        case 11u: icl_put32_(icl_tag_(icc, "rXYZ") + 4, 0xFFFFFFF0u); break;
        case 12u: icl_put32_(icl_tag_(icc, "rXYZ") + 8, 0xFFFFFFF0u); break;
        case 13u: icl_put32_(icl_tag_(icc, "rXYZ") + 8, 19u); break;
        case 14u: icl_put32_(icl_tag_(icc, "gTRC") + 8, 11u); break;
        case 15u: icl_put32_(trc + 8, 2u); break;                                   /* two entries, where there is room for one */
        case 16u: icl_put32_(trc + 8, 0x80000001u); break;
        case 17u: icl_put32_(trc + 8, 4097u); break;
        case 18u: trc[12] = trc[13] = 0u; break;                                    /* an exponent of 0 */
        case 19u: trc[12] = 10u; trc[13] = 1u; break;                               /* and one of more than 10 */
        case 20u: memcpy(trc, "para", 4u); trc[8] = 0u; trc[9] = 5u; break;
        case 21u: memcpy(trc, "curx", 4u); break;
        case 22u: icl_put32_(icc + icl_be32_(icl_tag_(icc, "rXYZ") + 4) + 8u, 0x7FFFFFFFu); break;   /* 32768 */
        default: fine = true; icc[4] = 'x'; break;                                  /* what made it does not matter */
        }
        LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
        LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &image));
        LNV_REQUIRE(image.pixels != NULL);
        if (info.source != LNV_IMAGE_COLOR_ICC || info.ignored == fine || info.convert != fine ||
            (memcmp(image.pixels, plain.pixels, plain.pixels_size) == 0) == fine) {
            lnv_test_failf(__FILE__, __LINE__, "change %u: source %u, ignored %d, convert %d", (unsigned)i, (unsigned)info.source, info.ignored,
                           info.convert);
        } else {
            ++still;
        }
        lnv_image_free(&image);
    }
    LNV_CHECK_EQ_U64(still, 24u);
    lnv_image_free(&plain);
    free(copy);
    free(data);
    lnv_context_destroy(ctx);
}

/* The profile of a JPEG in parts: none may be missing, or be there twice. */
static void test_jpeg_parts(void)
{
    LnvContext *ctx = NULL;
    size_t len = 0u, off = 2u, at[3] = {0u, 0u, 0u};
    uint32_t i;
    LnvImageColorInfo info = lnv_image_color_info_init();
    unsigned char *data = icl_file_("p3_parts.jpg", &len);
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    while (off + 4u <= len && data[off + 1u] == 0xE2u) {
        LNV_REQUIRE(data[off + 16u] >= 1u && data[off + 16u] <= 3u);
        at[data[off + 16u] - 1u] = off;
        off += 2u + ((uint32_t)data[off + 2u] << 8 | data[off + 3u]);
    }
    LNV_REQUIRE(at[0] != 0u && at[1] != 0u && at[2] != 0u);
    for (i = 0u; i < 7u; ++i) {
        unsigned char *second = data + at[1] + 16u;
        const unsigned char seq = second[0], all = second[1];
        switch (i) {
        case 0u: second[0] = 1u; break;     /* twice the first */
        case 1u: second[0] = 0u; break;
        case 2u: second[0] = 4u; break;     /* 4 of 3 */
        case 3u: second[1] = 4u; break;     /* 2 of 4 */
        case 4u: data[at[1] + 1u] = 0xE3u; break;   /* it is not there */
        case 5u: data[at[2] + 4u] = 'X'; break;     /* another kind of APP2 */
        default: break;
        }
        LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
        LNV_CHECK_EQ_U64(info.source, LNV_IMAGE_COLOR_ICC);
        LNV_CHECK(info.ignored == (i < 6u) && info.convert == (i == 6u));
        second[0] = seq;
        second[1] = all;
        data[at[1] + 1u] = 0xE2u;
        data[at[2] + 4u] = 'I';
    }
    free(data);
    lnv_context_destroy(ctx);
}

/* The header of a WebP says whether there is a profile. */
static void test_webp_flag(void)
{
    LnvContext *ctx = NULL;
    size_t len = 0u;
    unsigned char *data = icl_file_("p3.webp", &len);
    LnvImageColorInfo info = lnv_image_color_info_init();
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_REQUIRE(memcmp(data + 12, "VP8X", 4u) == 0 && (data[20] & 0x20u) != 0u && memcmp(data + 30, "ICCP", 4u) == 0);
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_ICC && info.convert && !info.ignored);
    data[30] = 'X';
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_ICC && !info.convert && info.ignored);
    data[30] = 'I';
    data[20] = (unsigned char)(data[20] & ~0x20u);
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_NONE && !info.convert && !info.ignored);
    free(data);
    lnv_context_destroy(ctx);
}

/* Cut off after every byte, in memory of just that size: no more is read than there is. */
static void test_every_length(void)
{
    static const char *const files[] = {"p3_parts.jpg", "all.png", "p3.webp", "gray_lab.png", "cicp_pq.png", "lut_mab.png"};
    LnvContext *ctx = NULL;
    size_t f, n, len = 0u;
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    for (f = 0u; f < sizeof(files) / sizeof(files[0]); ++f) {
        unsigned char *data = icl_file_(files[f], &len);
        LNV_REQUIRE(data != NULL);
        for (n = 0u; n < len; ++n) {
            const LnvImageDecodeDesc dd = icl_desc_(lnv_image_color_srgb(), LNV_IMAGE_ALPHA_STRAIGHT);
            LnvImageColorInfo info = lnv_image_color_info_init();
            LnvWideImage wide = lnv_wide_image_init();
            LnvImage image;
            unsigned char *part = (unsigned char *)malloc(n != 0u ? n : 1u);
            LnvResult r;
            LNV_REQUIRE(part != NULL);
            memcpy(part, data, n);
            r = lnv_image_color_info(ctx, part, n, &info);
            LNV_CHECK(r == LNV_OK || (n < 12u && r == LNV_ERR_UNSUPPORTED));
            r = lnv_image_decode(ctx, part, n, &dd, &image);
            LNV_CHECK(r == LNV_OK || (r != LNV_ERR_INVALID_ARGUMENT && image.pixels == NULL && image.width == 0u));
            lnv_image_free(&image);
            r = lnv_image_decode_wide(ctx, part, n, &dd, &wide);
            LNV_CHECK(r == LNV_OK || (r != LNV_ERR_INVALID_ARGUMENT && wide.pixels == NULL && wide.width == 0u && wide.size == sizeof(wide)));
            lnv_wide_image_free(&wide);
            free(part);
        }
        free(data);
    }
    lnv_context_destroy(ctx);
}

static void test_bombs(void)
{
    IclAlloc_ alloc;
    LnvContext *ctx = icl_context_(&alloc);
    LnvImageColorInfo info = lnv_image_color_info_init();
    size_t len = 0u;
    unsigned char *data = icl_file_("bomb.png", &len);
    LNV_REQUIRE(data != NULL);
    alloc.largest = 0u;
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));   /* what comes after the size that it says is not looked at */
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_ICC && !info.ignored && info.wide);
    LNV_CHECK(alloc.largest < 128u * 1024u);
    free(data);
    data = icl_file_("huge.png", &len);
    LNV_REQUIRE(data != NULL);
    alloc.largest = 0u;
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.source == LNV_IMAGE_COLOR_ICC && info.ignored);
    LNV_CHECK(alloc.largest < 128u * 1024u);
    free(data);
    icl_context_end_(ctx, &alloc);
}

static void test_oom(void)
{
    static const char *const files[] = {"p3_parts.jpg", "p3_table.png", "deep_p3.png", "cicp_hlg.png", "small.png"};
    size_t f, len = 0u;
    for (f = 0u; f < sizeof(files) / sizeof(files[0]); ++f) {
        IclAlloc_ alloc;
        LnvContext *ctx = icl_context_(&alloc);
        const LnvImageDecodeDesc dd = icl_desc_(lnv_image_color_srgb(), LNV_IMAGE_ALPHA_PREMULTIPLIED);
        unsigned char *data = icl_file_(files[f], &len);
        size_t at;
        uint32_t kind;
        LNV_REQUIRE(data != NULL);
        for (kind = 0u; kind < 2u; ++kind) {
            LnvResult r = LNV_ERR_OUT_OF_MEMORY;
            for (at = 1u; at < 40u && r != LNV_OK; ++at) {
                LnvImage image;
                LnvWideImage wide = lnv_wide_image_init();
                LnvAllocStats before, after;
                lnv_tracking_allocator_stats(&alloc.track, &before);
                alloc.count = 0u;
                alloc.fail_at = at;
                r = kind == 0u ? lnv_image_decode(ctx, data, len, &dd, &image) : lnv_image_decode_wide(ctx, data, len, &dd, &wide);
                alloc.fail_at = 0u;
                /* A profile that could not be unpacked for want of memory for the unpacker is ignored: the picture is there. */
                LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
                if (kind == 0u) lnv_image_free(&image);
                else lnv_wide_image_free(&wide);
                lnv_tracking_allocator_stats(&alloc.track, &after);
                LNV_CHECK_EQ_U64(after.live_count, before.live_count);
                if (r == LNV_OK && alloc.count >= at) r = LNV_ERR_OUT_OF_MEMORY;   /* one failed: go on */
            }
            LNV_CHECK_OK(r);
        }
        free(data);
        icl_context_end_(ctx, &alloc);
    }
}

static void test_arguments(void)
{
    LnvContext *ctx = NULL;
    LnvImageDecodeDesc dd = icl_desc_(lnv_image_color_wide(), LNV_IMAGE_ALPHA_STRAIGHT);
    LnvImageColorInfo info = lnv_image_color_info_init();
    LnvWideImage wide = lnv_wide_image_init();
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvImageAnimation *anim = NULL;
    LnvImage image, plain;
    size_t len = 0u;
    unsigned char *data = icl_file_("p3_para3.png", &len);
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK(lnv_image_color_srgb() != NULL && lnv_image_color_srgb() == lnv_image_color_srgb());
    LNV_CHECK(lnv_image_color_wide() != NULL && lnv_image_color_wide() != lnv_image_color_srgb());
    LNV_CHECK(lnv_image_decode(ctx, data, len, &dd, &image) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(image.pixels == NULL && strstr(lnv_context_last_error(ctx), "lnv_image_decode_wide") != NULL);
    ad.color = lnv_image_color_wide();
    LNV_CHECK(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_ERR_INVALID_ARGUMENT && anim == NULL);

    dd.alpha = 7u;
    LNV_CHECK(lnv_image_decode_wide(ctx, data, len, &dd, &wide) == LNV_ERR_INVALID_ARGUMENT);
    dd = icl_desc_(NULL, LNV_IMAGE_ALPHA_STRAIGHT);
    dd.size = 4u;
    LNV_CHECK(lnv_image_decode_wide(ctx, data, len, &dd, &wide) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_image_decode_wide(ctx, data, len, NULL, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_image_decode_wide(NULL, data, len, NULL, &wide) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_image_decode_wide(ctx, NULL, len, NULL, &wide) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_image_decode_wide(ctx, "no picture", 10u, NULL, &wide) == LNV_ERR_UNSUPPORTED);
    wide.size = 8u;
    LNV_CHECK(lnv_image_decode_wide(ctx, data, len, NULL, &wide) == LNV_ERR_INVALID_ARGUMENT);
    lnv_wide_image_free(NULL);

    LNV_CHECK(lnv_image_color_info(ctx, data, len, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_image_color_info(NULL, data, len, &info) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_image_color_info(ctx, "no picture", 10u, &info) == LNV_ERR_UNSUPPORTED);
    info.size = 0u;
    LNV_CHECK(lnv_image_color_info(ctx, data, len, &info) == LNV_ERR_INVALID_ARGUMENT);
    /* A program that was built when the struct ended after `source` */
    info = lnv_image_color_info_init();
    info.size = 8u;
    info.max_nits = 42.0f;
    LNV_CHECK_OK(lnv_image_color_info(ctx, data, len, &info));
    LNV_CHECK(info.size == 8u && info.source == LNV_IMAGE_COLOR_ICC && !info.convert && info.max_nits == 42.0f);

    /* ... and one that does not know of `color`: what is behind its descriptor is not read. */
    dd = icl_desc_(lnv_image_color_srgb(), LNV_IMAGE_ALPHA_STRAIGHT);
    dd.size = (uint32_t)offsetof(LnvImageDecodeDesc, color);
    LNV_CHECK_OK(lnv_image_decode(ctx, data, len, NULL, &plain));
    LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &image));
    LNV_CHECK(image.pixels != NULL && memcmp(image.pixels, plain.pixels, plain.pixels_size) == 0);
    lnv_image_free(&image);
    lnv_image_free(&plain);
    /* The limits hold here too */
    dd = icl_desc_(NULL, LNV_IMAGE_ALPHA_STRAIGHT);
    dd.limits.max_width = 3u;
    wide = lnv_wide_image_init();
    LNV_CHECK(lnv_image_decode_wide(ctx, data, len, &dd, &wide) == LNV_ERR_LIMIT_EXCEEDED && wide.pixels == NULL);
    free(data);
    lnv_context_destroy(ctx);
}

/* KI-2245: lossless with alpha and a profile was refused. Also through the player, which opens still pictures too. */
static void test_webp_lossless_alpha(void)
{
    LnvContext *ctx = NULL;
    const LnvImageDecodeDesc dd = icl_desc_(NULL, LNV_IMAGE_ALPHA_STRAIGHT);
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvImageAnimation *anim = NULL;
    LnvImageFrame frame;
    LnvImage png, webp;
    size_t png_len = 0u, len = 0u;
    unsigned char *data = icl_file_("p3.webp", &len), *other = icl_file_("none.png", &png_len);
    LNV_REQUIRE(data != NULL && other != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_image_decode(ctx, other, png_len, NULL, &png));
    LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &webp));
    LNV_REQUIRE(png.pixels != NULL && webp.pixels != NULL);
    LNV_CHECK(memcmp(png.pixels, webp.pixels, png.pixels_size) == 0);
    ad.codecs = dd.codecs;
    ad.codec_count = dd.codec_count;
    LNV_CHECK_OK(lnv_image_animation_create(ctx, data, len, &ad, &anim));
    LNV_REQUIRE(anim != NULL);
    LNV_CHECK_OK(lnv_image_animation_next(anim, &frame));
    LNV_CHECK(frame.pixels != NULL && memcmp(frame.pixels, png.pixels, png.pixels_size) == 0);
    lnv_image_animation_destroy(anim);
    lnv_image_free(&png);
    lnv_image_free(&webp);
    free(data);
    free(other);
    lnv_context_destroy(ctx);
}

/* Each frame of a picture that moves; the second changes only a part. */
static void test_animation(void)
{
    LnvContext *ctx = NULL;
    size_t len = 0u;
    uint32_t alpha, f;
    unsigned char *data = icl_file_("p3_anim.png", &len);
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    for (alpha = 0u; alpha < 2u; ++alpha) {
        const LnvImageDecodeDesc dd = icl_desc_(lnv_image_color_srgb(), alpha);
        LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
        LnvImageAnimation *anim = NULL, *raw = NULL;
        LnvImage still;
        ad.alpha = alpha;
        LNV_CHECK_OK(lnv_image_animation_create(ctx, data, len, &ad, &raw));
        ad.color = lnv_image_color_srgb();
        LNV_CHECK_OK(lnv_image_animation_create(ctx, data, len, &ad, &anim));
        LNV_CHECK_OK(lnv_image_decode(ctx, data, len, &dd, &still));   /* the first frame */
        LNV_REQUIRE(anim != NULL && raw != NULL && still.pixels != NULL);
        for (f = 0u; f < 3u; ++f) {   /* the third after a rewind */
            LnvImageFrame a, b;
            uint32_t x, y;
            if (f == 2u) {
                LNV_CHECK(lnv_image_animation_next(anim, &a) == LNV_ERR_NOT_FOUND);
                LNV_CHECK_OK(lnv_image_animation_rewind(anim));
                LNV_CHECK_OK(lnv_image_animation_rewind(raw));
            }
            LNV_CHECK_OK(lnv_image_animation_next(anim, &a));
            LNV_CHECK_OK(lnv_image_animation_next(raw, &b));
            LNV_REQUIRE(a.pixels != NULL && b.pixels != NULL);
            LNV_CHECK(a.dirty_x == b.dirty_x && a.dirty_width == b.dirty_width && a.stride == b.stride);
            for (y = 0u; y < 4u; ++y) {
                for (x = 0u; x < 4u; ++x) {
                    const uint8_t *p = a.pixels + y * a.stride + x * 4u, *q = still.pixels + y * still.stride + x * 4u;
                    const bool inside = f == 1u && x >= 1u && x < 3u && y >= 1u && y < 3u;
                    /* P3 10, 200, 30 as sRGB: outside, so red is 0 */
                    static const uint8_t green[4] = {0u, 203u, 0u, 255u};
                    if (inside) LNV_CHECK(p[0] == 0u && abs((int)p[1] - 203) <= 2 && p[3] == green[3]);
                    else LNV_CHECK(memcmp(p, q, 4u) == 0);
                    if (inside) LNV_CHECK(memcmp(b.pixels + y * b.stride + x * 4u, "\x0A\xC8\x1E\xFF", 4u) == 0);
                }
            }
        }
        lnv_image_free(&still);
        lnv_image_animation_destroy(anim);
        lnv_image_animation_destroy(raw);
    }
    free(data);
    lnv_context_destroy(ctx);
}

/* ---- the provider --------------------------------------------------------------------------- */

typedef struct IclSource_ {
    const unsigned char *data;
    size_t len;
    IclAlloc_ *alloc;   /* with a failure that is due after the file is there, or NULL */
    size_t fail_at;
} IclSource_;

static LnvResult icl_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag, size_t max_source_bytes, const LnvAllocator *allocator,
                            uint8_t **out_bytes, size_t *out_size)
{
    IclSource_ *s = (IclSource_ *)user;
    uint8_t *copy = (uint8_t *)lnv_alloc(allocator, s->len, 1u);
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(copy, s->data, s->len);
    *out_bytes = copy;
    *out_size = s->len;
    if (s->alloc != NULL) {
        s->alloc->count = 0u;
        s->alloc->fail_at = s->fail_at;
    }
    return LNV_OK;
}

static LnvImageProvider *icl_provider_(LnvContext *ctx, IclSource_ *source, const LnvImageColorMode *mode, LnvImageAlpha alpha)
{
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageProvider *p = NULL;
    pd.worker_count = 1u;
    pd.output_alpha = alpha;
    pd.color = mode;
    sd.scheme = "mem";
    sd.fetch = icl_fetch_;
    sd.user = source;
    LNV_CHECK_OK(lnv_image_provider_create(ctx, &pd, &p));
    LNV_CHECK_OK(lnv_image_provider_register_scheme(p, &sd));
    return p;
}

static bool icl_wait_(LnvImageProvider *p, LnvImageReadyView *out)
{
    const int64_t until = lnv_time_now_ns() + 5 * LNV_NS_PER_SEC;
    while (lnv_time_now_ns() < until) {
        *out = lnv_image_ready_view_init();
        if (lnv_image_provider_poll_ready(p, out)) return true;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    return false;
}

/* The size of the file: what lnv_image_decode and _wide give. Half of it: the mean of four, converted after that. */
static void test_provider(void)
{
    static const char *const files[] = {"p3_para3.png", "cicp_pq8.png", "deep_p3.png", "cicp_pq.png", "deep.png", "small.png", "none.png"};
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    size_t f;
    uint32_t mode, alpha, i, k;
    cd.flags = LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_PANIC_ON_LEAK | LNV_CONTEXT_CHECK_THREAD;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    for (f = 0u; f < sizeof(files) / sizeof(files[0]); ++f) {
        IclSource_ source = {NULL, 0u, NULL, 0u};
        unsigned char *data = icl_file_(files[f], &source.len);
        LNV_REQUIRE(data != NULL);
        source.data = data;
        for (mode = 0u; mode < 4u; ++mode) {
            const bool wide = mode >= 2u;
            LnvImageProvider *p;
            LnvImageRequestDesc rd = lnv_image_request_desc_default();
            LnvImageReqId id = 0u;
            LnvImageReadyView v, again;
            LnvWideImage want = lnv_wide_image_init();
            LnvImage small;
            LnvImageDecodeDesc dd;
            alpha = mode & 1u;
            dd = icl_desc_(lnv_image_color_srgb(), alpha);
            p = icl_provider_(ctx, &source, wide ? lnv_image_color_wide() : lnv_image_color_srgb(), alpha);
            LNV_REQUIRE(p != NULL);
            rd.uri = "mem://a";
            LNV_CHECK_OK(lnv_image_provider_request(p, &rd, &id, NULL));
            LNV_REQUIRE(icl_wait_(p, &v));
            LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY && v.rgba_pixels != NULL);
            LNV_CHECK(v.width == 4u && v.height == 4u && v.alpha == alpha);
            if (wide) {
                LNV_CHECK_OK(lnv_image_decode_wide(ctx, data, source.len, &dd, &want));
            } else {
                LNV_CHECK_OK(lnv_image_decode(ctx, data, source.len, &dd, &small));
                want.format = LNV_IMAGE_PIXELS_RGBA8;
                want.pixels = small.pixels;
                want.pixels_size = small.pixels_size;
                want.allocator = small.allocator;
            }
            LNV_REQUIRE(want.pixels != NULL);
            LNV_CHECK_EQ_U64(v.format, want.format);
            LNV_CHECK_EQ_U64(v.byte_size, want.pixels_size);
            LNV_CHECK_EQ_U64(v.byte_size, want.format == LNV_IMAGE_PIXELS_RGBA16F ? 128u : 64u);
            LNV_CHECK(v.byte_size == want.pixels_size && memcmp(v.rgba_pixels, want.pixels, want.pixels_size) == 0);
            LNV_CHECK_NEAR(lnv_image_provider_max_light(p, id), want.max_light, 1e-6f);
            LNV_CHECK((want.max_light > 1.5f) == (wide && strstr(files[f], "pq") != NULL));

            /* From the cache */
            again = lnv_image_ready_view_init();
            lnv_image_provider_release(p, id);
            LNV_CHECK(lnv_image_provider_max_light(p, id) == 1.0f);
            LNV_CHECK_OK(lnv_image_provider_request(p, &rd, &id, &again));
            LNV_CHECK(again.status == LNV_IMAGE_STATUS_READY && again.from_cache && again.format == want.format);
            LNV_CHECK_NEAR(lnv_image_provider_max_light(p, id), want.max_light, 1e-6f);
            lnv_image_provider_release(p, id);

            /* 2 x 2, and the 16-bit ones also larger */
            rd.target_width = rd.target_height = 2u;
            rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
            LNV_CHECK_OK(lnv_image_provider_request(p, &rd, &id, NULL));
            LNV_REQUIRE(icl_wait_(p, &v));
            LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY && v.rgba_pixels != NULL);
            LNV_CHECK(v.width == 2u && v.height == 2u && v.format == want.format);
            if (want.format == LNV_IMAGE_PIXELS_RGBA16F && strstr(files[f], "deep") != NULL) {
                for (i = 0u; i < 4u; ++i) {
                    float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                    for (k = 0u; k < 16u; ++k) {
                        const uint8_t *px = want.pixels + ((i / 2u) * 8u + (i % 2u) * 2u + (k / 8u) * 4u + (k / 4u) % 2u) * 8u;
                        const float a = alpha != 0u || k % 4u == 3u ? 1.0f : icl_half_(px + 6u);
                        sum[k % 4u] += icl_half_(px + (k % 4u) * 2u) * a / 4.0f;
                    }
                    for (k = 0u; k < 4u; ++k) {
                        LNV_CHECK_NEAR(icl_half_(v.rgba_pixels + i * 8u + k * 2u), sum[k] / (alpha != 0u || k == 3u ? 1.0f : sum[3]), 2e-3f);
                    }
                }
            } else if (f == 0u) {
                size_t len = 0u;
                unsigned char *half = icl_file_("p3_half.png", &len);
                LNV_REQUIRE(half != NULL);
                if (wide) {
                    LnvWideImage h = lnv_wide_image_init();
                    LNV_CHECK_OK(lnv_image_decode_wide(ctx, half, len, &dd, &h));
                    LNV_REQUIRE(h.pixels != NULL);
                    for (i = 0u; i < 4u; ++i) {
                        for (k = 0u; k < 4u; ++k) {
                            LNV_CHECK_NEAR(icl_half_(v.rgba_pixels + i * 8u + k * 2u), icl_half_(h.pixels + ((i / 2u) * 8u + (i % 2u) * 2u) * 8u + k * 2u), 0.01f);
                        }
                    }
                    lnv_wide_image_free(&h);
                } else {
                    LnvImage h;
                    LNV_CHECK_OK(lnv_image_decode(ctx, half, len, &dd, &h));
                    LNV_REQUIRE(h.pixels != NULL);
                    for (i = 0u; i < 4u; ++i) (void)icl_near_("p3_half.png", i, v.rgba_pixels + i * 4u, h.pixels + ((i / 2u) * 8u + (i % 2u) * 2u) * 4u, 2);
                    lnv_image_free(&h);
                }
                free(half);
            }
            lnv_image_provider_release(p, id);
            rd.target_width = rd.target_height = 9u;
            LNV_CHECK_OK(lnv_image_provider_request(p, &rd, &id, NULL));
            LNV_REQUIRE(icl_wait_(p, &v));
            LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY && v.rgba_pixels != NULL);
            LNV_CHECK(v.width == 9u && v.height == 9u && v.format == want.format);
            /* The corners are those of the picture; both alpha are 1 at the top */
            if (v.format == LNV_IMAGE_PIXELS_RGBA16F) {
                for (k = 0u; k < 4u; ++k) {
                    LNV_CHECK_NEAR(icl_half_(v.rgba_pixels + k * 2u), icl_half_(want.pixels + k * 2u), 2e-3f);
                    LNV_CHECK_NEAR(icl_half_(v.rgba_pixels + 8u * 8u + k * 2u), icl_half_(want.pixels + 3u * 8u + k * 2u), 2e-3f);
                }
            } else {
                (void)icl_near_(files[f], 0u, v.rgba_pixels, want.pixels, 1);
                (void)icl_near_(files[f], 3u, v.rgba_pixels + 8u * 4u, want.pixels + 3u * 4u, 1);
            }
            lnv_image_provider_release(p, id);
            lnv_image_provider_destroy(p);
            lnv_wide_image_free(&want);
        }
        free(data);
    }
    LNV_CHECK(lnv_image_provider_max_light(NULL, 1u) == 1.0f);
    lnv_context_destroy(ctx);
}

/* Every allocation of the worker fails once: an error or the picture, and nothing is left behind. */
static void test_provider_oom(void)
{
    static const struct {
        const char *file;
        bool wide;
    } runs[] = {{"p3_table.png", false}, {"p3_para3.png", true}, {"deep_p3.png", true}, {"deep_p3.png", false}};
    size_t n, at;
    for (n = 0u; n < sizeof(runs) / sizeof(runs[0]); ++n) {
        IclAlloc_ alloc;
        LnvContext *ctx = icl_context_(&alloc);
        IclSource_ source = {NULL, 0u, &alloc, 0u};
        unsigned char *data = icl_file_(runs[n].file, &source.len);
        LnvImageProvider *p;
        uint32_t ready = 0u, failed = 0u;
        LNV_REQUIRE(data != NULL);
        source.data = data;
        p = icl_provider_(ctx, &source, runs[n].wide ? lnv_image_color_wide() : lnv_image_color_srgb(), LNV_IMAGE_ALPHA_PREMULTIPLIED);
        LNV_REQUIRE(p != NULL);
        for (at = 1u; at < 40u && ready < 6u; ++at) {
            LnvImageRequestDesc rd = lnv_image_request_desc_default();
            LnvImageReadyView v;
            LnvImageReqId id = 0u;
            source.fail_at = at;
            rd.uri = "mem://a";
            rd.target_width = rd.target_height = 2u;
            rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
            LNV_CHECK_OK(lnv_image_provider_request(p, &rd, &id, NULL));
            LNV_REQUIRE(icl_wait_(p, &v));
            alloc.fail_at = 0u;
            LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY || (v.status == LNV_IMAGE_STATUS_FAILED && v.error == LNV_ERR_OUT_OF_MEMORY));
            if (v.status == LNV_IMAGE_STATUS_READY) ++ready;
            else ++failed;
            lnv_image_provider_release(p, id);
            lnv_image_provider_clear_cache(p);
        }
        LNV_CHECK(ready == 6u && failed >= 5u);
        lnv_image_provider_destroy(p);
        free(data);
        icl_context_end_(ctx, &alloc);
    }
}

LNV_TEST_SUITE(image_color) = {
    {"image_color.files", test_files},
    {"image_color.sixteen_bits", test_sixteen_bits},
    {"image_color.order", test_order},
    {"image_color.cicp", test_cicp},
    {"image_color.broken_profiles", test_broken_profiles},
    {"image_color.jpeg_parts", test_jpeg_parts},
    {"image_color.every_length", test_every_length},
    {"image_color.bombs", test_bombs},
    {"image_color.oom", test_oom},
    {"image_color.arguments", test_arguments},
    {"image_color.webp_flag", test_webp_flag},
    {"image_color.webp_lossless_alpha", test_webp_lossless_alpha},
    {"image_color.animation", test_animation},
    {"image_color.provider", test_provider},
    {"image_color.provider_oom", test_provider_oom},
};
LNV_TEST_SUITE_COUNT(image_color);
