/*
 * Lunivect Image tests - GIF/WebP on-demand codecs, header info, OOM, and provider integration (RFC-0049 §2).
 * SPDX-License-Identifier: MIT
 */
#include "image_data.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/image.h"
#include "lunivect/image_provider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Local SHA-256 & data helpers (self-contained) ------------------------------------------ */

static uint32_t ic_rotr_(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void ic_sha_block_(uint32_t h[8], const unsigned char *p)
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
        uint32_t s0 = ic_rotr_(w[i - 15], 7) ^ ic_rotr_(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ic_rotr_(w[i - 2], 17) ^ ic_rotr_(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hh = h[7];
    for (i = 0; i < 64; ++i) {
        uint32_t t1 = hh + (ic_rotr_(e, 6) ^ ic_rotr_(e, 11) ^ ic_rotr_(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t t2 = (ic_rotr_(a, 2) ^ ic_rotr_(a, 13) ^ ic_rotr_(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void ic_sha256_hex_(const unsigned char *data, size_t len, char out[65])
{
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    unsigned char tail[128];
    size_t i, rest, tail_len;
    for (i = 0u; i + 64u <= len; i += 64u) ic_sha_block_(h, data + i);
    rest = len - i;
    memset(tail, 0, sizeof(tail));
    memcpy(tail, data + i, rest);
    tail[rest] = 0x80u;
    tail_len = rest + 9u <= 64u ? 64u : 128u;
    for (i = 0u; i < 8u; ++i) tail[tail_len - 1u - i] = (unsigned char)(((uint64_t)len * 8u) >> (8u * i));
    ic_sha_block_(h, tail);
    if (tail_len == 128u) ic_sha_block_(h, tail + 64);
    for (i = 0u; i < 8u; ++i) (void)snprintf(out + i * 8u, 9u, "%08x", (unsigned)h[i]);
}

typedef struct IcExtraRef_ {
    char name[64];
    char fmt[16];
    unsigned width, height, has_alpha, max_diff;
    char ref[96];
} IcExtraRef_;

static int ic_load_extra_refs_(IcExtraRef_ *out, int max)
{
    size_t len = 0u, start = 0u, i;
    unsigned char *txt = lnv_image_test_data_("refs_extra.txt", &len);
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
        if (sscanf(line, "%63s %15s %u %u %u %u %95s", out[n].name, out[n].fmt, &out[n].width, &out[n].height,
                   &out[n].has_alpha, &out[n].max_diff, out[n].ref) == 7) {
            ++n;
        }
    }
    free(txt);
    return n;
}

/* ---- Failing allocator for OOM tests -------------------------------------------------------- */

typedef struct IcFailAlloc_ {
    LnvTrackingAllocator track;
    LnvAllocator iface;
    size_t fail_at;   /* 1-based allocation index to fail; 0 = never fail */
    size_t count;
} IcFailAlloc_;

static void *ic_fail_alloc_(void *user, size_t size, size_t align)
{
    IcFailAlloc_ *fa = (IcFailAlloc_ *)user;
    fa->count++;
    if (fa->fail_at != 0u && fa->count == fa->fail_at) return NULL;
    return fa->track.iface.alloc(fa->track.iface.user, size, align);
}

static void *ic_fail_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    IcFailAlloc_ *fa = (IcFailAlloc_ *)user;
    fa->count++;
    if (fa->fail_at != 0u && fa->count == fa->fail_at) return NULL;
    return fa->track.iface.realloc(fa->track.iface.user, ptr, old_size, new_size, align);
}

static void ic_fail_free_(void *user, void *ptr, size_t size, size_t align)
{
    IcFailAlloc_ *fa = (IcFailAlloc_ *)user;
    fa->track.iface.free(fa->track.iface.user, ptr, size, align);
}

static void ic_fail_alloc_init_(IcFailAlloc_ *fa)
{
    memset(fa, 0, sizeof(*fa));
    LNV_REQUIRE(lnv_tracking_allocator_init(&fa->track, NULL) == LNV_OK);
    fa->iface.size = (uint32_t)sizeof(LnvAllocator);
    fa->iface.alloc = ic_fail_alloc_;
    fa->iface.realloc = ic_fail_realloc_;
    fa->iface.free = ic_fail_free_;
    fa->iface.user = fa;
}

static void ic_fail_alloc_fini_(IcFailAlloc_ *fa)
{
    lnv_tracking_allocator_destroy(&fa->track);
}

/* ---- Tests ---------------------------------------------------------------------------------- */

static void test_detect_and_info_no_codec(void)
{
    LnvContext *ctx = NULL;
    IcExtraRef_ refs[16];
    int n, i;
    LnvImageInfo info;
    size_t len = 0u;
    unsigned char *data;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* Signature detection for all 4 formats + short/unknown rejections. */
    LNV_CHECK(lnv_image_detect("GIF87a", 6u) == LNV_IMAGE_FORMAT_GIF);
    LNV_CHECK(lnv_image_detect("GIF89a", 6u) == LNV_IMAGE_FORMAT_GIF);
    LNV_CHECK(lnv_image_detect("GIF89", 5u) == LNV_IMAGE_FORMAT_UNKNOWN);
    LNV_CHECK(lnv_image_detect("RIFF\x10\x00\x00\x00WEBP", 12u) == LNV_IMAGE_FORMAT_WEBP);
    LNV_CHECK(lnv_image_detect("RIFF\x10\x00\x00\x00WEB", 11u) == LNV_IMAGE_FORMAT_UNKNOWN);
    LNV_CHECK(lnv_image_detect("RIFF\x10\x00\x00\x00WAVE", 12u) == LNV_IMAGE_FORMAT_UNKNOWN);

    n = ic_load_extra_refs_(refs, 16);
    LNV_CHECK(n >= 6);
    for (i = 0; i < n; ++i) {
        LnvImageFormat want_fmt = strcmp(refs[i].fmt, "gif") == 0 ? LNV_IMAGE_FORMAT_GIF : LNV_IMAGE_FORMAT_WEBP;
        data = lnv_image_test_data_(refs[i].name, &len);
        if (data == NULL) continue;
        LNV_CHECK(lnv_image_detect(data, len) == want_fmt);
        LNV_CHECK_OK(lnv_image_info(ctx, data, len, &info));
        LNV_CHECK(info.format == want_fmt);
        LNV_CHECK_EQ_U64(info.width, refs[i].width);
        LNV_CHECK_EQ_U64(info.height, refs[i].height);
        LNV_CHECK_EQ_INT((int)info.has_alpha, (int)refs[i].has_alpha);
        free(data);
    }

    /* Oversized headers still parse cleanly in lnv_image_info without allocating pixels. */
    data = lnv_image_test_data_("huge.gif", &len);
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_image_info(ctx, data, len, &info));
    LNV_CHECK(info.format == LNV_IMAGE_FORMAT_GIF && info.width == 65535u && info.height == 65535u);
    free(data);

    data = lnv_image_test_data_("huge.webp", &len);
    LNV_REQUIRE(data != NULL);
    LNV_CHECK_OK(lnv_image_info(ctx, data, len, &info));
    LNV_CHECK(info.format == LNV_IMAGE_FORMAT_WEBP && info.width == 100000u && info.height == 100000u);
    free(data);

    /* Truncated/corrupt headers fail with LNV_ERR_INVALID_DATA. */
    LNV_CHECK_EQ_INT(lnv_image_info(ctx, "GIF89a\x01\x00", 8u, &info), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_image_info(ctx, "RIFF\x04\x00\x00\x00WEBP", 12u, &info), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_image_info(ctx, "RIFF\x10\x00\x00\x00WEBPXXXX\x04\x00\x00\x00\x00\x00\x00\x00", 24u, &info),
                     LNV_ERR_INVALID_DATA);

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_missing_codec_and_args(void)
{
    LnvContext *ctx = NULL;
    LnvImage img;
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    const LnvImageCodec *only_gif[1];
    const LnvImageCodec *too_many[9];
    const LnvImageCodec *has_null[1] = {NULL};
    size_t gif_len = 0u, webp_len = 0u;
    unsigned char *gif_data = lnv_image_test_data_("still_opaque.gif", &gif_len);
    unsigned char *webp_data = lnv_image_test_data_("still_lossless.webp", &webp_len);
    int i;

    LNV_REQUIRE(gif_data != NULL && webp_data != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* Missing GIF codec -> UNSUPPORTED with actionable error naming lnv_image_codec_gif(). */
    LNV_CHECK_EQ_INT(lnv_image_decode(ctx, gif_data, gif_len, NULL, &img), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(strstr(lnv_context_last_error(ctx), "GIF: pass lnv_image_codec_gif() in codecs") != NULL);
    LNV_CHECK(img.pixels == NULL);

    /* Missing WebP codec -> UNSUPPORTED with actionable error naming lnv_image_codec_webp(). */
    LNV_CHECK_EQ_INT(lnv_image_decode(ctx, webp_data, webp_len, NULL, &img), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(strstr(lnv_context_last_error(ctx), "WebP: pass lnv_image_codec_webp() in codecs") != NULL);

    /* Passing only GIF codec still rejects WebP. */
    only_gif[0] = lnv_image_codec_gif();
    dd.codecs = only_gif;
    dd.codec_count = 1u;
    LNV_CHECK_EQ_INT(lnv_image_decode(ctx, webp_data, webp_len, &dd, &img), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(strstr(lnv_context_last_error(ctx), "WebP: pass lnv_image_codec_webp() in codecs") != NULL);

    /* Invalid codec arguments. */
    dd = lnv_image_decode_desc_default();
    dd.codecs = NULL;
    dd.codec_count = 1u;
    LNV_CHECK_EQ_INT(lnv_image_decode(ctx, gif_data, gif_len, &dd, &img), LNV_ERR_INVALID_ARGUMENT);

    for (i = 0; i < 9; ++i) too_many[i] = lnv_image_codec_gif();
    dd.codecs = too_many;
    dd.codec_count = 9u;
    LNV_CHECK_EQ_INT(lnv_image_decode(ctx, gif_data, gif_len, &dd, &img), LNV_ERR_INVALID_ARGUMENT);

    dd.codecs = has_null;
    dd.codec_count = 1u;
    LNV_CHECK_EQ_INT(lnv_image_decode(ctx, gif_data, gif_len, &dd, &img), LNV_ERR_INVALID_ARGUMENT);

    free(gif_data);
    free(webp_data);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_decode_reference_pixels(void)
{
    LnvContext *ctx = NULL;
    const LnvImageCodec *codecs[2];
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    IcExtraRef_ refs[16];
    int n, i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    dd.codecs = codecs;
    dd.codec_count = 2u;

    n = ic_load_extra_refs_(refs, 16);
    LNV_CHECK(n >= 6);
    for (i = 0; i < n; ++i) {
        size_t len = 0u;
        unsigned char *data = lnv_image_test_data_(refs[i].name, &len);
        LnvImage img;
        if (data == NULL) continue;
        if (lnv_image_decode(ctx, data, len, &dd, &img) != LNV_OK) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %s", refs[i].name, lnv_context_last_error(ctx));
            free(data);
            continue;
        }
        LNV_CHECK_EQ_U64(img.width, refs[i].width);
        LNV_CHECK_EQ_U64(img.height, refs[i].height);
        LNV_CHECK(img.stride == img.width * 4u && img.pixels_size == (size_t)img.stride * img.height);
        if (refs[i].max_diff == 0u) {
            char sha[65];
            ic_sha256_hex_(img.pixels, img.pixels_size, sha);
            if (strcmp(sha, refs[i].ref) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "%s: sha mismatch (%s != %s)", refs[i].name, sha, refs[i].ref);
            }
        } else {
            size_t ref_len = 0u, b;
            unsigned char *ref_px = lnv_image_test_data_(refs[i].ref, &ref_len);
            unsigned max_seen = 0u;
            LNV_REQUIRE(ref_px != NULL && ref_len == img.pixels_size);
            for (b = 0u; b < img.pixels_size; ++b) {
                int diff = (int)img.pixels[b] - (int)ref_px[b];
                unsigned ad = (unsigned)(diff < 0 ? -diff : diff);
                if (ad > max_seen) max_seen = ad;
            }
            if (max_seen > refs[i].max_diff) {
                lnv_test_failf(__FILE__, __LINE__, "%s: max channel diff %u > %u", refs[i].name, max_seen, refs[i].max_diff);
            }
            free(ref_px);
        }

        /* Also check premultiplied alpha mode on alpha fixtures. */
        if (refs[i].has_alpha != 0u) {
            LnvImageDecodeDesc dp = dd;
            LnvImage pre;
            size_t b;
            dp.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
            LNV_REQUIRE(lnv_image_decode(ctx, data, len, &dp, &pre) == LNV_OK);
            lnv_image_premultiply_rgba8(img.pixels, img.pixels_size / 4u);
            for (b = 0u; b < img.pixels_size; ++b) {
                if (img.pixels[b] != pre.pixels[b]) {
                    lnv_test_failf(__FILE__, __LINE__, "%s: premultiplied pixel byte %u mismatch", refs[i].name, (unsigned)b);
                    break;
                }
            }
            lnv_image_free(&pre);
        }

        lnv_image_free(&img);
        free(data);
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_limits_invalid_and_oom(void)
{
    static const char *const k_oom_files[3] = {"still_alpha.gif", "still_lossless.webp", "still_lossy_alpha.webp"};
    const LnvImageCodec *codecs[2];
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    size_t i;

    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();
    dd.codecs = codecs;
    dd.codec_count = 2u;

    /* Huge GIF/WebP refused before pixel allocation; truncated files return INVALID_DATA. */
    {
        LnvTrackingAllocator track;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvAllocStats b0, b1;
        LnvImage img;
        size_t len = 0u;
        unsigned char *data;

        LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
        cd.allocator = &track.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

        data = lnv_image_test_data_("huge.gif", &len);
        LNV_REQUIRE(data != NULL);
        lnv_tracking_allocator_stats(&track, &b0);
        LNV_CHECK_EQ_INT(lnv_image_decode(ctx, data, len, &dd, &img), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(img.pixels == NULL);
        lnv_tracking_allocator_stats(&track, &b1);
        LNV_CHECK(b1.peak_bytes - b0.peak_bytes < 1024u * 1024u);
        LNV_CHECK_EQ_U64(b1.live_bytes, b0.live_bytes);
        free(data);

        data = lnv_image_test_data_("huge.webp", &len);
        LNV_REQUIRE(data != NULL);
        lnv_tracking_allocator_stats(&track, &b0);
        LNV_CHECK_EQ_INT(lnv_image_decode(ctx, data, len, &dd, &img), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(img.pixels == NULL);
        lnv_tracking_allocator_stats(&track, &b1);
        LNV_CHECK(b1.peak_bytes - b0.peak_bytes < 1024u * 1024u);
        LNV_CHECK_EQ_U64(b1.live_bytes, b0.live_bytes);
        free(data);

        data = lnv_image_test_data_("truncated.gif", &len);
        LNV_REQUIRE(data != NULL);
        LNV_CHECK_EQ_INT(lnv_image_decode(ctx, data, len, &dd, &img), LNV_ERR_INVALID_DATA);
        LNV_CHECK(img.pixels == NULL);
        free(data);

        data = lnv_image_test_data_("truncated.webp", &len);
        LNV_REQUIRE(data != NULL);
        LNV_CHECK_EQ_INT(lnv_image_decode(ctx, data, len, &dd, &img), LNV_ERR_INVALID_DATA);
        LNV_CHECK(img.pixels == NULL);
        free(data);

        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&track, &b1);
        LNV_CHECK_EQ_U64(b1.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&track);
    }

    /* Fail every single allocation in turn for GIF, lossless WebP, and lossy+alpha WebP. */
    for (i = 0u; i < 3u; ++i) {
        size_t len = 0u, step;
        unsigned char *data = lnv_image_test_data_(k_oom_files[i], &len);
        bool succeeded = false;
        LNV_REQUIRE(data != NULL);
        for (step = 1u; step <= 32u; ++step) {
            IcFailAlloc_ fa;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvContext *ctx = NULL;
            LnvImage img;
            LnvAllocStats st;
            LnvResult r;

            ic_fail_alloc_init_(&fa);
            cd.allocator = &fa.iface;
            LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
            fa.count = 0u;
            fa.fail_at = step;
            r = lnv_image_decode(ctx, data, len, &dd, &img);
            if (r == LNV_OK) {
                lnv_image_free(&img);
                succeeded = true;
            } else {
                LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
                LNV_CHECK(img.pixels == NULL);
            }
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_stats(&fa.track, &st);
            LNV_CHECK_EQ_U64(st.live_bytes, 0u);
            ic_fail_alloc_fini_(&fa);
            if (succeeded) break;
        }
        LNV_CHECK(succeeded);
        free(data);
    }
}

typedef struct IcMemBlob_ {
    const char *uri;
    const unsigned char *bytes;
    size_t size;
} IcMemBlob_;

static LnvResult ic_mem_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                               size_t max_source_bytes, const LnvAllocator *allocator,
                               uint8_t **out_bytes, size_t *out_size)
{
    const IcMemBlob_ *blobs = (const IcMemBlob_ *)user;
    int i;
    LNV_UNUSED(cancel_flag);
    for (i = 0; blobs[i].uri != NULL; ++i) {
        if (strcmp(blobs[i].uri, uri) == 0) {
            uint8_t *copy;
            if (blobs[i].size > max_source_bytes) return LNV_ERR_LIMIT_EXCEEDED;
            copy = (uint8_t *)lnv_alloc(allocator, blobs[i].size, 1u);
            if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
            memcpy(copy, blobs[i].bytes, blobs[i].size);
            *out_bytes = copy;
            *out_size = blobs[i].size;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static void ic_wait_ready_(LnvImageProvider *p, LnvImageReqId id, LnvImageReadyView *out)
{
    int tries;
    for (tries = 0; tries < 500; ++tries) {
        LnvImageReadyView v = lnv_image_ready_view_init();
        if (lnv_image_provider_poll_ready(p, &v) && v.req_id == id) {
            *out = v;
            return;
        }
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    lnv_test_failf(__FILE__, __LINE__, "timed out waiting for provider req %u", (unsigned)id);
}

static void test_provider_codecs(void)
{
    LnvContext *ctx = NULL;
    size_t gif_len = 0u, webp_len = 0u;
    unsigned char *gif_data = lnv_image_test_data_("still_alpha.gif", &gif_len);
    unsigned char *webp_data = lnv_image_test_data_("still_lossless.webp", &webp_len);
    IcMemBlob_ blobs[3];
    const LnvImageCodec *codecs[2];

    LNV_REQUIRE(gif_data != NULL && webp_data != NULL);
    blobs[0].uri = "mem://a.gif"; blobs[0].bytes = gif_data; blobs[0].size = gif_len;
    blobs[1].uri = "mem://b.webp"; blobs[1].bytes = webp_data; blobs[1].size = webp_len;
    blobs[2].uri = NULL; blobs[2].bytes = NULL; blobs[2].size = 0u;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    codecs[0] = lnv_image_codec_gif();
    codecs[1] = lnv_image_codec_webp();

    /* Provider without codecs fails GIF and WebP with LNV_ERR_UNSUPPORTED. */
    {
        LnvImageProvider *prov = NULL;
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rq = lnv_image_request_desc_default();
        LnvImageReqId id = 0u;
        LnvImageReadyView rv = lnv_image_ready_view_init();
        pd.worker_count = 1u;
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &prov) == LNV_OK);
        sd.scheme = "mem"; sd.fetch = ic_mem_fetch_; sd.user = blobs;
        LNV_REQUIRE(lnv_image_provider_register_scheme(prov, &sd) == LNV_OK);

        rq.uri = "mem://a.gif";
        LNV_REQUIRE(lnv_image_provider_request(prov, &rq, &id, NULL) == LNV_OK);
        ic_wait_ready_(prov, id, &rv);
        LNV_CHECK_EQ_INT((int)rv.status, (int)LNV_IMAGE_STATUS_FAILED);
        LNV_CHECK_EQ_INT(rv.error, LNV_ERR_UNSUPPORTED);
        lnv_image_provider_release(prov, id);

        lnv_image_provider_destroy(prov);
    }

    /* Provider with GIF + WebP codecs decodes both cleanly. */
    {
        LnvImageProvider *prov = NULL;
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rq = lnv_image_request_desc_default();
        LnvImageReqId id = 0u;
        LnvImageReadyView rv = lnv_image_ready_view_init();
        pd.worker_count = 1u;
        pd.codecs = codecs;
        pd.codec_count = 2u;
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &prov) == LNV_OK);
        sd.scheme = "mem"; sd.fetch = ic_mem_fetch_; sd.user = blobs;
        LNV_REQUIRE(lnv_image_provider_register_scheme(prov, &sd) == LNV_OK);

        rq.uri = "mem://a.gif";
        LNV_REQUIRE(lnv_image_provider_request(prov, &rq, &id, NULL) == LNV_OK);
        ic_wait_ready_(prov, id, &rv);
        LNV_CHECK_EQ_INT((int)rv.status, (int)LNV_IMAGE_STATUS_READY);
        LNV_CHECK(rv.width == 24u && rv.height == 18u && rv.rgba_pixels != NULL);
        lnv_image_provider_release(prov, id);

        rq.uri = "mem://b.webp";
        LNV_REQUIRE(lnv_image_provider_request(prov, &rq, &id, NULL) == LNV_OK);
        ic_wait_ready_(prov, id, &rv);
        LNV_CHECK_EQ_INT((int)rv.status, (int)LNV_IMAGE_STATUS_READY);
        LNV_CHECK(rv.width == 24u && rv.height == 18u && rv.rgba_pixels != NULL);
        lnv_image_provider_release(prov, id);

        lnv_image_provider_destroy(prov);
    }

    free(gif_data);
    free(webp_data);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* The size that lnv_image_info gives, that of the decoded picture, and that of the animation are one. */
static void check_one_size_(LnvContext *ctx, const LnvImageCodec *codec, const unsigned char *data, size_t len, uint32_t w, uint32_t h, bool alpha)
{
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvImageAnimationInfo ai;
    LnvImageAnimation *a = NULL;
    LnvImageInfo info;
    LnvImageFrame f;
    LnvImage img;
    dd.codecs = ad.codecs = &codec;
    dd.codec_count = ad.codec_count = codec != NULL ? 1u : 0u;
    LNV_CHECK_OK(lnv_image_info(ctx, data, len, &info));
    LNV_CHECK(info.width == w && info.height == h && info.has_alpha == alpha);
    LNV_REQUIRE(lnv_image_decode(ctx, data, len, &dd, &img) == LNV_OK);
    LNV_CHECK(img.width == w && img.height == h);
    LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &a) == LNV_OK);
    LNV_CHECK_OK(lnv_image_animation_info(a, &ai));
    LNV_CHECK(ai.width == w && ai.height == h && ai.has_alpha == alpha);
    LNV_REQUIRE(lnv_image_animation_next(a, &f) == LNV_OK);
    LNV_CHECK(f.stride == img.stride && memcmp(f.pixels, img.pixels, img.pixels_size) == 0);
    lnv_image_animation_destroy(a);
    lnv_image_free(&img);
}

static void test_one_size_for_all(void)
{
    LnvContext *ctx = NULL;
    size_t len = 0u;
    unsigned char *data = lnv_image_test_data_("still_opaque.gif", &len);
    LnvImageInfo info;

    LNV_REQUIRE(data != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_OK(lnv_image_info(ctx, data, len, &info));
    /* Some programs write a screen that is smaller than the first frame, or none at all. Browsers make it as large as that frame. */
    data[6] = 5u;
    data[8] = 3u;
    check_one_size_(ctx, lnv_image_codec_gif(), data, len, info.width, info.height, false);
    data[6] = data[7] = data[8] = data[9] = 0u;
    check_one_size_(ctx, lnv_image_codec_gif(), data, len, info.width, info.height, false);
    /* A larger one leaves something open around it. */
    data[6] = (unsigned char)(info.width + 3u);
    data[8] = (unsigned char)(info.height + 1u);
    check_one_size_(ctx, lnv_image_codec_gif(), data, len, info.width + 3u, info.height + 1u, true);
    free(data);

    /* The frames of these do not cover the whole picture, or are taken away: that is transparent, whatever the header says. */
    data = lnv_image_test_data_("anim_webp_ops.webp", &len);
    LNV_REQUIRE(data != NULL);
    data[20] = (unsigned char)(data[20] & ~0x10u);
    LNV_REQUIRE(lnv_image_info(ctx, data, len, &info) == LNV_OK);
    check_one_size_(ctx, lnv_image_codec_webp(), data, len, info.width, info.height, true);
    free(data);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* A GIF of 2 x 2 pixels, put together from blocks. */
static size_t ic_put_(unsigned char *at, size_t len, const void *block, size_t size)
{
    memcpy(at + len, block, size);
    return len + size;
}

static void test_gif_blocks(void)
{
    static const unsigned char head[] = {'G', 'I', 'F', '8', '9', 'a', 2, 0, 2, 0, 0x80, 0, 0, 200, 30, 30, 0, 0, 0};
    static const unsigned char data[] = {8, 6, 0, 1, 8, 4, 16, 16, 0};   /* four pixels of colour 0 */
    static const unsigned char palette[] = {0x21, 0xF9, 0x3B, 0, 0, 0};  /* colours that look like blocks */
    /* Loops: {how often to do it again, or -1; which name}, before the first frame and after the second one. */
    static const struct { int first, second; bool other_name, beyond, own_palette; uint32_t loops; } k[] = {
        {-1, -1, false, false, false, 1u}, {-1, -1, false, true, false, 1u}, {3, -1, true, false, false, 4u}, {3, 0, false, false, false, 0u},
        {0, 7, false, true, true, 8u}, {-1, 2, false, false, true, 3u},
    };
    LnvContext *ctx = NULL;
    size_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        unsigned char gif[256];
        size_t len = ic_put_(gif, 0u, head, sizeof(head));
        const LnvImageCodec *codec = lnv_image_codec_gif();
        LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
        LnvImageAnimationInfo info;
        LnvImageAnimation *a = NULL;
        LnvImageFrame f;
        int part, frames = 0;
        for (part = 0; part < 4; ++part) {
            if (part == 0 || part == 3) {
                const int again = part == 0 ? k[i].first : k[i].second;
                unsigned char loop[19] = {0x21, 0xFF, 11, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0', 3, 1, 0, 0, 0};
                if (again < 0) continue;
                if (k[i].other_name) memcpy(loop + 3, "ANIMEXTS1.0", 11u);
                loop[16] = (unsigned char)again;
                len = ic_put_(gif, len, loop, sizeof(loop));
            } else {
                unsigned char frame[10] = {0x2C, 0, 0, 0, 0, 2, 0, 2, 0, 0};
                if (part == 2 && k[i].beyond) {   /* only the first one can make the picture larger */
                    frame[5] = 9u;
                    frame[7] = 5u;
                }
                if (k[i].own_palette) frame[9] = 0x80u;
                len = ic_put_(gif, len, frame, sizeof(frame));
                if (k[i].own_palette) len = ic_put_(gif, len, palette, sizeof(palette));
                len = ic_put_(gif, len, data, sizeof(data));
            }
        }
        gif[len++] = 0x3Bu;
        ad.codecs = &codec;
        ad.codec_count = 1u;
        LNV_REQUIRE(lnv_image_animation_create(ctx, gif, len, &ad, &a) == LNV_OK);
        LNV_CHECK_OK(lnv_image_animation_info(a, &info));
        LNV_CHECK_EQ_U64(info.loop_count, k[i].loops);
        LNV_CHECK(info.width == 2u && info.height == 2u && !info.has_alpha);
        while (lnv_image_animation_next(a, &f) == LNV_OK) frames++;
        LNV_CHECK_EQ_INT(frames, k[i].beyond ? 1 : 2);   /* there are too few pixels for a larger one */
        lnv_image_animation_destroy(a);
    }
    lnv_context_destroy(ctx);
}

/* KI-2257: the header says that nothing is transparent, the pixels say otherwise. The header is what counts, for everybody. */
static void test_webp_says_opaque(void)
{
    LnvContext *ctx = NULL;
    const LnvImageCodec *webp = lnv_image_codec_webp();
    LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
    LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
    LnvImageAnimation *anim = NULL;
    LnvImageFrame frame;
    LnvImageInfo info;
    LnvImage before, straight, premul;
    size_t len = 0u, i, clear = 0u, wrong = 0u;
    unsigned char *data = lnv_image_test_data_("still_lossless.webp", &len);
    LNV_REQUIRE(data != NULL && len > 25u && memcmp(data + 12, "VP8L", 4u) == 0);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    dd.codecs = &webp;
    dd.codec_count = 1u;
    dd.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
    LNV_REQUIRE(lnv_image_decode(ctx, data, len, &dd, &before) == LNV_OK);
    data[24] = (unsigned char)(data[24] & ~0x10u);      /* alpha_is_used */
    LNV_CHECK_OK(lnv_image_info(ctx, data, len, &info));
    LNV_CHECK(!info.has_alpha);
    LNV_REQUIRE(lnv_image_decode(ctx, data, len, &dd, &straight) == LNV_OK);
    dd.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    LNV_REQUIRE(lnv_image_decode(ctx, data, len, &dd, &premul) == LNV_OK);
    LNV_REQUIRE(straight.pixels_size == before.pixels_size && premul.pixels_size == before.pixels_size);
    for (i = 0u; i < before.pixels_size; i += 4u) {
        clear += before.pixels[i + 3u] != 255u;
        wrong += straight.pixels[i + 3u] != 255u || memcmp(straight.pixels + i, before.pixels + i, 3u) != 0;
    }
    LNV_CHECK(clear != 0u);
    LNV_CHECK_EQ_U64(wrong, 0u);
    LNV_CHECK(memcmp(straight.pixels, premul.pixels, premul.pixels_size) == 0);
    ad.codecs = &webp;
    ad.codec_count = 1u;
    LNV_REQUIRE(lnv_image_animation_create(ctx, data, len, &ad, &anim) == LNV_OK);
    LNV_REQUIRE(lnv_image_animation_next(anim, &frame) == LNV_OK);
    LNV_CHECK(memcmp(frame.pixels, straight.pixels, straight.pixels_size) == 0);
    lnv_image_animation_destroy(anim);
    lnv_image_free(&before);
    lnv_image_free(&straight);
    lnv_image_free(&premul);
    free(data);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(image_codecs) = {
    {"image_codecs.detect_and_info_no_codec", test_detect_and_info_no_codec},
    {"image_codecs.missing_codec_and_args", test_missing_codec_and_args},
    {"image_codecs.decode_reference_pixels", test_decode_reference_pixels},
    {"image_codecs.limits_invalid_and_oom", test_limits_invalid_and_oom},
    {"image_codecs.provider_codecs", test_provider_codecs},
    {"image_codecs.one_size_for_all", test_one_size_for_all},
    {"image_codecs.gif_blocks", test_gif_blocks},
    {"image_codecs.webp_says_opaque", test_webp_says_opaque},
};
LNV_TEST_SUITE_COUNT(image_codecs);
