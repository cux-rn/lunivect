/*
 * Lunivect Image tests - LnvImageAnimation for APNG, GIF, and WebP (RFC-0049 §3, §8).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t ia_rotr_(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void ia_sha_block_(uint32_t h[8], const unsigned char *p)
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    uint32_t w[64], a, b, c, d, e, f, g, hh;
    int i;
    for (i = 0; i < 16; ++i) {
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    }
    for (i = 16; i < 64; ++i) {
        uint32_t s0 = ia_rotr_(w[i - 15], 7) ^ ia_rotr_(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ia_rotr_(w[i - 2], 17) ^ ia_rotr_(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hh = h[7];
    for (i = 0; i < 64; ++i) {
        uint32_t t1 = hh + (ia_rotr_(e, 6) ^ ia_rotr_(e, 11) ^ ia_rotr_(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t t2 = (ia_rotr_(a, 2) ^ ia_rotr_(a, 13) ^ ia_rotr_(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void ia_sha256_hex_(const unsigned char *data, size_t len, char out[65])
{
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    unsigned char tail[128];
    size_t i, rest, tail_len;
    for (i = 0u; i + 64u <= len; i += 64u) ia_sha_block_(h, data + i);
    rest = len - i;
    memset(tail, 0, sizeof(tail));
    memcpy(tail, data + i, rest);
    tail[rest] = 0x80u;
    tail_len = rest + 9u <= 64u ? 64u : 128u;
    for (i = 0u; i < 8u; ++i) tail[tail_len - 1u - i] = (unsigned char)(((uint64_t)len * 8u) >> (8u * i));
    ia_sha_block_(h, tail);
    if (tail_len == 128u) ia_sha_block_(h, tail + 64);
    for (i = 0u; i < 8u; ++i) (void)snprintf(out + i * 8u, 9u, "%08x", (unsigned)h[i]);
}

static unsigned char *ia_read_data_(const char *name, size_t *len)
{
    const char *dir = getenv("LNV_IMAGE_TEST_DATA");
    char path[1024];
    FILE *f;
    unsigned char *d;
    long n;
    *len = 0u;
    (void)snprintf(path, sizeof(path), "%s/%s", dir != NULL ? dir : "tests/image/data", name);
    f = fopen(path, "rb");
    if (f == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "cannot open %s", path);
        return NULL;
    }
    (void)fseek(f, 0, SEEK_END);
    n = ftell(f);
    (void)fseek(f, 0, SEEK_SET);
    d = (unsigned char *)malloc(n > 0 ? (size_t)n : 1u);
    if (d != NULL && n > 0 && fread(d, 1u, (size_t)n, f) != (size_t)n) {
        free(d);
        d = NULL;
    }
    fclose(f);
    *len = n > 0 ? (size_t)n : 0u;
    return d;
}

typedef struct IaRefRow_ {
    char file[64];
    char fmt[16];
    unsigned w, h, loop_count, frame_idx, dur_ms, max_diff;
    char ref[96];
} IaRefRow_;

static int ia_load_refs_(IaRefRow_ *rows, int max)
{
    size_t len = 0u, start = 0u, i;
    unsigned char *txt = ia_read_data_("refs_anim.txt", &len);
    int n = 0;
    if (txt == NULL) return 0;
    for (i = 0u; i <= len && n < max; ++i) {
        char line[256];
        size_t l;
        if (i < len && txt[i] != '\n') continue;
        l = i - start < sizeof(line) - 1u ? i - start : sizeof(line) - 1u;
        memcpy(line, txt + start, l);
        line[l] = '\0';
        start = i + 1u;
        if (line[0] == '#' || line[0] == '\0') continue;
        if (sscanf(line, "%63s %15s %u %u %u %u %u %u %95s", rows[n].file, rows[n].fmt, &rows[n].w, &rows[n].h,
                   &rows[n].loop_count, &rows[n].frame_idx, &rows[n].dur_ms, &rows[n].max_diff, rows[n].ref) == 9) {
            ++n;
        }
    }
    free(txt);
    return n;
}

typedef struct IaFailAlloc_ {
    LnvTrackingAllocator track;
    LnvAllocator iface;
    size_t fail_at;
    size_t count;
} IaFailAlloc_;

static void *ia_fail_alloc_(void *user, size_t size, size_t align)
{
    IaFailAlloc_ *fa = (IaFailAlloc_ *)user;
    fa->count++;
    if (fa->fail_at != 0u && fa->count == fa->fail_at) return NULL;
    return fa->track.iface.alloc(fa->track.iface.user, size, align);
}

static void *ia_fail_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    IaFailAlloc_ *fa = (IaFailAlloc_ *)user;
    fa->count++;
    if (fa->fail_at != 0u && fa->count == fa->fail_at) return NULL;
    return fa->track.iface.realloc(fa->track.iface.user, ptr, old_size, new_size, align);
}

static void ia_fail_free_(void *user, void *ptr, size_t size, size_t align)
{
    IaFailAlloc_ *fa = (IaFailAlloc_ *)user;
    fa->track.iface.free(fa->track.iface.user, ptr, size, align);
}

static void ia_fail_init_(IaFailAlloc_ *fa)
{
    memset(fa, 0, sizeof(*fa));
    LNV_REQUIRE(lnv_tracking_allocator_init(&fa->track, NULL) == LNV_OK);
    fa->iface.size = (uint32_t)sizeof(LnvAllocator);
    fa->iface.alloc = ia_fail_alloc_;
    fa->iface.realloc = ia_fail_realloc_;
    fa->iface.free = ia_fail_free_;
    fa->iface.user = fa;
}

static void ia_check_frame_ref_(const IaRefRow_ *row, const LnvImageFrame *fr, size_t bytes)
{
    LNV_CHECK_EQ_U64(fr->index, row->frame_idx);
    LNV_CHECK(fr->duration_ns == (int64_t)row->dur_ms * 1000000LL);
    if (row->max_diff == 0u) {
        char sha[65];
        ia_sha256_hex_(fr->pixels, bytes, sha);
        if (strcmp(sha, row->ref) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "%s frame %u: sha mismatch (%s != %s)", row->file, row->frame_idx, sha, row->ref);
        }
    } else {
        size_t rlen = 0u, b;
        unsigned char *rpx = ia_read_data_(row->ref, &rlen);
        unsigned max_d = 0u;
        LNV_REQUIRE(rpx != NULL && rlen == bytes);
        for (b = 0u; b < bytes; ++b) {
            int d = (int)fr->pixels[b] - (int)rpx[b];
            unsigned ad = (unsigned)(d < 0 ? -d : d);
            if (ad > max_d) max_d = ad;
        }
        if (max_d > row->max_diff) {
            lnv_test_failf(__FILE__, __LINE__, "%s frame %u: max diff %u > %u", row->file, row->frame_idx, max_d, row->max_diff);
        }
        free(rpx);
    }
}

/* ---- Tests ---------------------------------------------------------------------------------- */

static void test_reference_frames(void)
{
    LnvContext *ctx = NULL;
    const LnvImageCodec *codecs[2];
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    IaRefRow_ rows[64];
    int n, i = 0;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    ad.codecs = codecs;
    ad.codec_count = 2u;

    n = ia_load_refs_(rows, 64);
    LNV_CHECK(n >= 18);
    while (i < n) {
        int j = i;
        size_t len = 0u;
        unsigned char *data;
        LnvImageAnimation *anim = NULL;
        LnvImageAnimationInfo info;
        LnvImageFrame fr;
        LnvImageFormat want_fmt = strcmp(rows[i].fmt, "gif") == 0 ? LNV_IMAGE_FORMAT_GIF
                                : strcmp(rows[i].fmt, "webp") == 0 ? LNV_IMAGE_FORMAT_WEBP
                                : LNV_IMAGE_FORMAT_PNG;
        int pass;

        while (j < n && strcmp(rows[j].file, rows[i].file) == 0) ++j;
        data = ia_read_data_(rows[i].file, &len);
        LNV_REQUIRE(data != NULL);
        if (lnv_image_animation_create(ctx, data, len, &ad, &anim) != LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "%s: create failed: %s", rows[i].file, lnv_context_last_error(ctx));
            free(data);
            i = j;
            continue;
        }
        LNV_CHECK_OK(lnv_image_animation_info(anim, &info));
        LNV_CHECK(info.format == want_fmt);
        LNV_CHECK_EQ_U64(info.width, rows[i].w);
        LNV_CHECK_EQ_U64(info.height, rows[i].h);
        LNV_CHECK_EQ_U64(info.loop_count, rows[i].loop_count);
        if (want_fmt == LNV_IMAGE_FORMAT_GIF) {
            LNV_CHECK_EQ_U64(info.frame_count, 0u);
        } else {
            LNV_CHECK_EQ_U64(info.frame_count, (uint64_t)(j - i));
        }

        /* Pass 0: first run; Pass 1: after rewind (must produce identical frames). */
        for (pass = 0; pass < 2; ++pass) {
            int k;
            if (pass == 1) LNV_REQUIRE(lnv_image_animation_rewind(anim) == LNV_OK);
            for (k = i; k < j; ++k) {
                LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
                LNV_CHECK(fr.stride == info.width * 4u);
                ia_check_frame_ref_(&rows[k], &fr, (size_t)fr.stride * info.height);
            }
            LNV_CHECK_EQ_INT(lnv_image_animation_next(anim, &fr), LNV_ERR_NOT_FOUND);
            LNV_CHECK_EQ_INT(lnv_image_animation_next(anim, &fr), LNV_ERR_NOT_FOUND);
        }

        /* Also verify lnv_image_decode on animated files returns composited frame 0 (RFC-0049 §2). */
        {
            LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
            LnvImage still;
            LnvImageFrame f0;
            dd.codecs = codecs;
            dd.codec_count = 2u;
            LNV_REQUIRE(lnv_image_animation_rewind(anim) == LNV_OK);
            LNV_REQUIRE(lnv_image_animation_next(anim, &f0) == LNV_OK);
            LNV_REQUIRE(lnv_image_decode(ctx, data, len, &dd, &still) == LNV_OK);
            LNV_CHECK(still.width == info.width && still.height == info.height);
            LNV_CHECK(memcmp(still.pixels, f0.pixels, still.pixels_size) == 0);
            lnv_image_free(&still);
        }

        /* Premultiplied animation output matches straight premultiplied frame by frame. */
        {
            LnvImageAnimationDesc ap = ad;
            LnvImageAnimation *panim = NULL;
            LnvImageFrame fs, fp;
            uint8_t *tmp = (uint8_t *)malloc((size_t)info.width * info.height * 4u);
            int k;
            ap.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
            LNV_REQUIRE(tmp != NULL);
            LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ap, &panim) == LNV_OK);
            LNV_REQUIRE(lnv_image_animation_rewind(anim) == LNV_OK);
            for (k = i; k < j; ++k) {
                LNV_REQUIRE(lnv_image_animation_next(anim, &fs) == LNV_OK);
                LNV_REQUIRE(lnv_image_animation_next(panim, &fp) == LNV_OK);
                memcpy(tmp, fs.pixels, (size_t)info.width * info.height * 4u);
                lnv_image_premultiply_rgba8(tmp, (size_t)info.width * info.height);
                LNV_CHECK(memcmp(tmp, fp.pixels, (size_t)info.width * info.height * 4u) == 0);
            }
            free(tmp);
            lnv_image_animation_destroy(panim);
        }

        lnv_image_animation_destroy(anim);
        free(data);
        i = j;
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_dirty_rects(void)
{
    LnvContext *ctx = NULL;
    const LnvImageCodec *codecs[2];
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    size_t len = 0u;
    unsigned char *data;
    LnvImageAnimation *anim = NULL;
    LnvImageFrame fr;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    ad.codecs = codecs;
    ad.codec_count = 2u;

    /* GIF: f0 (0,0,16,16) NONE -> f1 (4,4,8,8) BG -> f2 (6,6,8,8) PREV -> f3 (10,10,6,6) NONE. */
    data = ia_read_data_("anim_gif_disposals.gif", &len);
    LNV_REQUIRE(data != NULL);
    LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_OK);

    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 0u && fr.dirty_y == 0u && fr.dirty_width == 16u && fr.dirty_height == 16u);

    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 4u && fr.dirty_y == 4u && fr.dirty_width == 8u && fr.dirty_height == 8u);

    /* Frame 2 dirty MUST include Frame 1's cleared (4,4,8,8) union (6,6,8,8) = (4,4,10,10). */
    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 4u && fr.dirty_y == 4u && fr.dirty_width == 10u && fr.dirty_height == 10u);

    /* Frame 3 dirty MUST include Frame 2's restored (6,6,8,8) union (10,10,6,6) = (6,6,10,10). */
    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 6u && fr.dirty_y == 6u && fr.dirty_width == 10u && fr.dirty_height == 10u);

    lnv_image_animation_destroy(anim);
    free(data);

    /* WebP: f0 (0,0,16,16) NONE -> f1 (2,2,10,10) BG -> f2 (4,4,10,10) NONE -> f3 (6,6,8,8) NONE. */
    data = ia_read_data_("anim_webp_ops.webp", &len);
    LNV_REQUIRE(data != NULL);
    LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_OK);

    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 0u && fr.dirty_y == 0u && fr.dirty_width == 16u && fr.dirty_height == 16u);
    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 2u && fr.dirty_y == 2u && fr.dirty_width == 10u && fr.dirty_height == 10u);
    /* Frame 2 dirty MUST include Frame 1's cleared (2,2,10,10) union (4,4,10,10) = (2,2,12,12). */
    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 2u && fr.dirty_y == 2u && fr.dirty_width == 12u && fr.dirty_height == 12u);
    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
    LNV_CHECK(fr.dirty_x == 6u && fr.dirty_y == 6u && fr.dirty_width == 8u && fr.dirty_height == 8u);

    lnv_image_animation_destroy(anim);
    free(data);
    lnv_context_destroy(ctx);
}

static void test_still_and_missing_codec(void)
{
    static const char *const k_stills[4] = {"rgba8.png", "q90_420.jpg", "still_alpha.gif", "still_lossless.webp"};
    const LnvImageCodec *codecs[2];
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvContext *ctx = NULL;
    size_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    ad.codecs = codecs;
    ad.codec_count = 2u;

    for (i = 0u; i < 4u; ++i) {
        size_t len = 0u;
        unsigned char *data = ia_read_data_(k_stills[i], &len);
        LnvImageAnimation *anim = NULL;
        LnvImageAnimationInfo info;
        LnvImageFrame fr;
        LNV_REQUIRE(data != NULL);
        if (i >= 2u) {
            /* Without codec, create must fail with LNV_ERR_UNSUPPORTED. */
            LNV_CHECK_EQ_INT(lnv_image_animation_create(ctx, data, len, NULL, &anim), LNV_ERR_UNSUPPORTED);
            LNV_CHECK(anim == NULL);
        }
        LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_OK);
        LNV_CHECK_OK(lnv_image_animation_info(anim, &info));
        LNV_CHECK_EQ_U64(info.loop_count, 1u);
        if (info.format != LNV_IMAGE_FORMAT_GIF) LNV_CHECK_EQ_U64(info.frame_count, 1u);
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
        LNV_CHECK(fr.index == 0u && fr.duration_ns > 0 && fr.dirty_width == info.width && fr.dirty_height == info.height);
        LNV_CHECK_EQ_INT(lnv_image_animation_next(anim, &fr), LNV_ERR_NOT_FOUND);
        LNV_REQUIRE(lnv_image_animation_rewind(anim) == LNV_OK);
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
        LNV_CHECK(fr.index == 0u);
        lnv_image_animation_destroy(anim);
        free(data);
    }

    lnv_image_animation_destroy(NULL);
    lnv_context_destroy(ctx);
}

static void test_corrupt_limits_and_4billion(void)
{
    static const char *const k_corrupt_mid[3] = {"anim_gif_corrupt_f2.gif", "anim_apng_corrupt_f2.png", "anim_webp_corrupt_f2.webp"};
    static const char *const k_corrupt_f0[4] = {"truncated.png", "truncated.gif", "truncated.webp", "anim_webp_oob_frame.webp"};
    static const char *const k_huge[3] = {"huge.png", "huge.gif", "huge.webp"};
    const LnvImageCodec *codecs[2];
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvTrackingAllocator track;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAllocStats st0, st1;
    size_t i;

    LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
    cd.allocator = &track.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    ad.codecs = codecs;
    ad.codec_count = 2u;

    /* Corrupt frame 0 or OOB frame -> create fails cleanly. */
    for (i = 0u; i < 4u; ++i) {
        size_t len = 0u;
        unsigned char *data = ia_read_data_(k_corrupt_f0[i], &len);
        LnvImageAnimation *anim = NULL;
        LNV_REQUIRE(data != NULL);
        LNV_CHECK_EQ_INT(lnv_image_animation_create(ctx, data, len, &ad, &anim), LNV_ERR_INVALID_DATA);
        LNV_CHECK(anim == NULL);
        free(data);
    }

    /* Oversized headers exceed default 4096x4096 animation limit before allocating pixels. */
    for (i = 0u; i < 3u; ++i) {
        size_t len = 0u;
        unsigned char *data = ia_read_data_(k_huge[i], &len);
        LnvImageAnimation *anim = NULL;
        LNV_REQUIRE(data != NULL);
        lnv_tracking_allocator_stats(&track, &st0);
        LNV_CHECK_EQ_INT(lnv_image_animation_create(ctx, data, len, &ad, &anim), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(anim == NULL);
        lnv_tracking_allocator_stats(&track, &st1);
        LNV_CHECK(st1.peak_bytes - st0.peak_bytes < 1024u * 1024u);
        LNV_CHECK_EQ_U64(st1.live_bytes, st0.live_bytes);
        free(data);
    }

    /* Corrupt later frame: create succeeds, frame 0 decodes, corrupt frame returns INVALID_DATA,
     * next call returns NOT_FOUND, and rewind recovers frame 0 identically. */
    for (i = 0u; i < 3u; ++i) {
        size_t len = 0u;
        unsigned char *data = ia_read_data_(k_corrupt_mid[i], &len);
        LnvImageAnimation *anim = NULL;
        LnvImageFrame fr;
        LnvResult r = LNV_OK;
        uint8_t f0_copy[16 * 16 * 4];
        bool saw_invalid = false;
        int guard = 0;

        LNV_REQUIRE(data != NULL);
        LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_OK);
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
        memcpy(f0_copy, fr.pixels, sizeof(f0_copy));
        while (guard++ < 10) {
            r = lnv_image_animation_next(anim, &fr);
            if (r == LNV_ERR_INVALID_DATA) {
                saw_invalid = true;
                break;
            }
            LNV_REQUIRE(r == LNV_OK);
        }
        LNV_CHECK(saw_invalid);
        LNV_CHECK_EQ_INT(lnv_image_animation_next(anim, &fr), LNV_ERR_NOT_FOUND);
        LNV_REQUIRE(lnv_image_animation_rewind(anim) == LNV_OK);
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
        LNV_CHECK(memcmp(f0_copy, fr.pixels, sizeof(f0_copy)) == 0);
        lnv_image_animation_destroy(anim);
        free(data);
    }

    /* APNG claiming 4 billion frames must not preallocate per-frame tables. */
    {
        size_t len = 0u;
        unsigned char *data = ia_read_data_("anim_apng_4billion.png", &len);
        LnvImageAnimation *anim = NULL;
        LnvImageFrame fr;
        LnvResult r;
        LNV_REQUIRE(data != NULL);
        lnv_tracking_allocator_stats(&track, &st0);
        LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_OK);
        lnv_tracking_allocator_stats(&track, &st1);
        LNV_CHECK(st1.peak_bytes - st0.peak_bytes < 1024u * 1024u);
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
        r = lnv_image_animation_next(anim, &fr);
        LNV_CHECK(r == LNV_ERR_NOT_FOUND || r == LNV_ERR_INVALID_DATA);
        lnv_image_animation_destroy(anim);
        free(data);
    }

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&track, &st1);
    LNV_CHECK_EQ_U64(st1.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&track);
}

/* A file that ends anywhere: an error or the frames before, and nothing is read behind the end. Each piece is in memory of its own size,
 * so that a sanitizer sees it (the fuzzer found a GIF that ends in the description of a frame). */
static void test_every_length(void)
{
    static const char *const k_files[8] = {"anim_gif_disposals.gif", "anim_gif_once.gif", "still_opaque.gif", "anim_apng_ops.png",
                                           "anim_webp_ops.webp", "anim_webp_lossy_alpha.webp", "still_lossless.webp", "still_lossy.webp"};
    const LnvImageCodec *codecs[2];
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    size_t i, len;

    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    ad.codecs = codecs;
    ad.codec_count = 2u;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    for (i = 0u; i < 8u; ++i) {
        size_t full = 0u;
        LnvImageInfo want, info;
        unsigned char *data = ia_read_data_(k_files[i], &full);
        LNV_REQUIRE(data != NULL);
        LNV_REQUIRE(lnv_image_info(ctx, data, full, &want) == LNV_OK);
        for (len = 1u; len < full; ++len) {
            unsigned char *part = (unsigned char *)malloc(len);
            LnvImageAnimation *anim = NULL;
            LnvImageFrame fr;
            LnvResult r;
            uint32_t frames = 0u;
            LNV_REQUIRE(part != NULL);
            memcpy(part, data, len);
            if (lnv_image_info(ctx, part, len, &info) == LNV_OK) LNV_CHECK(info.width > 0u && info.width <= want.width && info.height <= want.height);
            r = lnv_image_animation_create(ctx, part, len, &ad, &anim);
            LNV_CHECK((r == LNV_OK) == (anim != NULL));
            while (r == LNV_OK && frames < 20u) {
                r = lnv_image_animation_next(anim, &fr);
                frames++;
            }
            LNV_CHECK(r != LNV_OK && r != LNV_ERR_OUT_OF_MEMORY);
            lnv_image_animation_destroy(anim);
            free(part);
        }
        free(data);
    }
    lnv_context_destroy(ctx);
}

static void test_oom_and_lazy_prev(void)
{
    static const char *const k_files[3] = {"anim_gif_disposals.gif", "anim_apng_ops.png", "anim_webp_ops.webp"};
    const LnvImageCodec *codecs[2];
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    size_t i;

    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    ad.codecs = codecs;
    ad.codec_count = 2u;

    /* Fail every allocation step during create + full frame decode, and verify rewind recovery on OOM. */
    for (i = 0u; i < 3u; ++i) {
        size_t len = 0u, step;
        unsigned char *data = ia_read_data_(k_files[i], &len);
        bool full_ok = false;
        LNV_REQUIRE(data != NULL);
        for (step = 1u; step <= 40u; ++step) {
            IaFailAlloc_ fa;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *ctx = NULL;
            LnvImageAnimation *anim = NULL;
            LnvAllocStats st;
            LnvResult r;

            ia_fail_init_(&fa);
            cd.allocator = &fa.iface;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            fa.count = 0u;
            fa.fail_at = step;
            r = lnv_image_animation_create(ctx, data, len, &ad, &anim);
            if (r != LNV_OK) {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(anim == NULL);
            } else {
                bool oom_in_next = false;
                LnvImageFrame fr;
                for (;;) {
                    r = lnv_image_animation_next(anim, &fr);
                    if (r == LNV_ERR_NOT_FOUND) break;
                    if (r == LNV_ERR_OUT_OF_MEMORY) {
                        oom_in_next = true;
                        break;
                    }
                    LNV_REQUIRE(r == LNV_OK);
                }
                if (oom_in_next) {
                    /* After OOM (e.g. lazy restore-previous buffer), rewind must recover cleanly. */
                    fa.fail_at = 0u;
                    LNV_REQUIRE(lnv_image_animation_rewind(anim) == LNV_OK);
                    LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK);
                    LNV_CHECK_EQ_U64(fr.index, 0u);
                } else {
                    full_ok = true;
                }
                lnv_image_animation_destroy(anim);
            }
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_stats(&fa.track, &st);
            LNV_CHECK_EQ_U64(st.live_bytes, 0u);
            lnv_tracking_allocator_destroy(&fa.track);
            if (full_ok) break;
        }
        LNV_CHECK(full_ok);
        free(data);
    }

    /* Explicitly verify restore-previous buffer is lazily allocated ONLY on frame 2 of anim_gif_disposals.gif. */
    {
        LnvTrackingAllocator track;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvImageAnimation *anim = NULL;
        LnvImageFrame fr;
        LnvAllocStats s1, s2;
        size_t len = 0u;
        unsigned char *data = ia_read_data_("anim_gif_disposals.gif", &len);
        LNV_REQUIRE(data != NULL);
        LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
        cd.allocator = &track.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_OK);
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK); /* frame 0 (NONE) */
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK); /* frame 1 (BACKGROUND) */
        lnv_tracking_allocator_stats(&track, &s1);
        LNV_REQUIRE(lnv_image_animation_next(anim, &fr) == LNV_OK); /* frame 2 (PREVIOUS -> allocates prev) */
        lnv_tracking_allocator_stats(&track, &s2);
        LNV_CHECK(s2.live_bytes >= s1.live_bytes + 16u * 16u * 4u);
        lnv_image_animation_destroy(anim);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&track, &s2);
        LNV_CHECK_EQ_U64(s2.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&track);
        free(data);
    }
}

LNV_TEST_SUITE(image_anim) = {
    {"image_anim.reference_frames", test_reference_frames},
    {"image_anim.dirty_rects", test_dirty_rects},
    {"image_anim.still_and_missing_codec", test_still_and_missing_codec},
    {"image_anim.corrupt_limits_and_4billion", test_corrupt_limits_and_4billion},
    {"image_anim.oom_and_lazy_prev", test_oom_and_lazy_prev},
    {"image_anim.every_length", test_every_length},
};
LNV_TEST_SUITE_COUNT(image_anim);
