/*
 * Fuzz target: clipboard BMP/DIB decoder & RGBA8 round-trip encoder (T5-PLAT-01 Part 3b, RFC-0026 §3.2).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation):
 *   - failed decodes leave `LnvClipboardImage` zeroed;
 *   - successful decodes report dimensions in 1..16384, total RGBA8 bytes <= LNV_CLIPBOARD_MAX_BYTES,
 *     and every returned byte is readable under ASan;
 *   - small valid decodes (<= 1 MiB RGBA8) round-trip bit-exact through
 *     `lnv_platform_clipboard_set_image_rgba8` -> `lnv_platform_clipboard_get_image_rgba8`;
 *   - zero memory leaked across iterations under `LnvTrackingAllocator`.
 */
#include "lunivect/platform.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct FuzzBmpState_ {
    bool inited;
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvPlatform *platform;
    const uint8_t *in_data;
    size_t in_size;
    uint8_t *rt_buf;
    size_t rt_cap;
    size_t rt_size;
    bool serving_rt;
} FuzzBmpState_;

static FuzzBmpState_ g_fuzz_bmp_;

static void fuzz_bmp_noop_log_(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
    LNV_UNUSED(rec);
}

static const LnvLogSink g_fuzz_bmp_log_ = {
    (uint32_t)sizeof(LnvLogSink), fuzz_bmp_noop_log_, NULL, LNV_LOG_OFF
};

static LnvResult fuzz_bmp_host_set_data_(void *user, const LnvClipboardItem *items, uint32_t count)
{
    FuzzBmpState_ *s = (FuzzBmpState_ *)user;
    if (count != 1u || items == NULL || strcmp(items[0].mime_type, "image/bmp") != 0) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (items[0].size > s->rt_cap) {
        uint8_t *grown = (uint8_t *)realloc(s->rt_buf, items[0].size);
        if (grown == NULL) return LNV_ERR_OUT_OF_MEMORY;
        s->rt_buf = grown;
        s->rt_cap = items[0].size;
    }
    if (items[0].size > 0u) {
        memcpy(s->rt_buf, items[0].data, items[0].size);
    }
    s->rt_size = items[0].size;
    return LNV_OK;
}

static LnvResult fuzz_bmp_host_get_data_(void *user, const char *mime_type, const LnvAllocator *allocator,
                                         size_t max_bytes, uint8_t **out_data, size_t *out_size)
{
    FuzzBmpState_ *s = (FuzzBmpState_ *)user;
    const uint8_t *src;
    size_t len;
    uint8_t *copy;

    if (strcmp(mime_type, "image/bmp") != 0) return LNV_ERR_NOT_FOUND;
    src = s->serving_rt ? s->rt_buf : s->in_data;
    len = s->serving_rt ? s->rt_size : s->in_size;
    if (len > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
    if (len == 0u) {
        *out_data = NULL;
        *out_size = 0u;
        return LNV_OK;
    }
    copy = (uint8_t *)lnv_alloc(allocator, len, 1u);
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(copy, src, len);
    *out_data = copy;
    *out_size = len;
    return LNV_OK;
}

static bool fuzz_bmp_host_has_format_(void *user, const char *mime_type)
{
    LNV_UNUSED(user);
    return strcmp(mime_type, "image/bmp") == 0;
}

static LnvResult fuzz_bmp_host_list_formats_(void *user, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LNV_UNUSED(user);
    if (out_count != NULL) *out_count = 1u;
    return lnv_strbuf_append(out_nul_separated, lnv_str_make("image/bmp\0", 10u));
}

static void fuzz_bmp_cleanup_(void)
{
    LnvAllocStats sf;
    if (!g_fuzz_bmp_.inited) return;
    lnv_platform_destroy(g_fuzz_bmp_.platform);
    lnv_context_destroy(g_fuzz_bmp_.ctx);
    lnv_tracking_allocator_stats(&g_fuzz_bmp_.tr, &sf);
    lnv_tracking_allocator_destroy(&g_fuzz_bmp_.tr);
    free(g_fuzz_bmp_.rt_buf);
    memset(&g_fuzz_bmp_, 0, sizeof(g_fuzz_bmp_));
    if (sf.live_bytes != 0u) abort();
}

static FuzzBmpState_ *fuzz_bmp_ensure_(void)
{
    if (!g_fuzz_bmp_.inited) {
        static const uint8_t warm_px[4] = {1u, 2u, 3u, 255u};
        LnvContextDesc cd = lnv_context_desc_default();
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformHostServices hs = lnv_platform_host_services_init();
        LnvClipboardImage warm_img;
        if (lnv_tracking_allocator_init(&g_fuzz_bmp_.tr, lnv_default_allocator()) != LNV_OK) abort();
        cd.allocator = &g_fuzz_bmp_.tr.iface;
        cd.log = &g_fuzz_bmp_log_;
        if (lnv_context_create(&cd, &g_fuzz_bmp_.ctx) != LNV_OK) abort();
        hs.user = &g_fuzz_bmp_;
        hs.set_clipboard_data = fuzz_bmp_host_set_data_;
        hs.get_clipboard_data = fuzz_bmp_host_get_data_;
        hs.has_clipboard_format = fuzz_bmp_host_has_format_;
        hs.list_clipboard_formats = fuzz_bmp_host_list_formats_;
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        pd.host = &hs;
        if (lnv_platform_create(g_fuzz_bmp_.ctx, &pd, &g_fuzz_bmp_.platform) != LNV_OK) abort();
        /* Warm up reusable internal tracking vectors (e.g. platform->clip_allocs) so per-iteration
         * live_bytes stays strictly invariant afterwards. */
        if (lnv_platform_clipboard_set_image_rgba8(g_fuzz_bmp_.platform, 1u, 1u, warm_px) != LNV_OK) abort();
        g_fuzz_bmp_.serving_rt = true;
        if (lnv_platform_clipboard_get_image_rgba8(g_fuzz_bmp_.platform, &warm_img) != LNV_OK) abort();
        lnv_platform_clipboard_free(g_fuzz_bmp_.platform, warm_img.rgba8);
        g_fuzz_bmp_.serving_rt = false;
        g_fuzz_bmp_.inited = true;
        (void)atexit(fuzz_bmp_cleanup_);
    }
    return &g_fuzz_bmp_;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FuzzBmpState_ *s = fuzz_bmp_ensure_();
    LnvAllocStats before_st, after_st;
    LnvClipboardImage img;
    LnvResult r;
    volatile uint32_t sink = 0u;

    lnv_tracking_allocator_stats(&s->tr, &before_st);

    /* Poison out_image before decoding to prove failure paths zero it completely. */
    img.width = 0xDEADBEEFu;
    img.height = 0xCAFEBABEu;
    img.rgba8 = (uint8_t *)(uintptr_t)0x1u;

    s->in_data = data;
    s->in_size = size;
    s->serving_rt = false;

    r = lnv_platform_clipboard_get_image_rgba8(s->platform, &img);
    if (r != LNV_OK) {
        if (img.width != 0u || img.height != 0u || img.rgba8 != NULL) abort();
    } else {
        size_t nbytes, i;
        if (img.width == 0u || img.width > 16384u || img.height == 0u || img.height > 16384u || img.rgba8 == NULL) {
            abort();
        }
        nbytes = (size_t)img.width * (size_t)img.height * 4u;
        if (nbytes > (size_t)LNV_CLIPBOARD_MAX_BYTES) abort();
        for (i = 0u; i < nbytes; ++i) sink += img.rgba8[i];

        /* Round-trip check on small decoded images (<= 262144 px = 1 MiB RGBA8). */
        if ((uint64_t)img.width * (uint64_t)img.height <= 262144ull) {
            LnvClipboardImage img2;
            if (lnv_platform_clipboard_set_image_rgba8(s->platform, img.width, img.height, img.rgba8) != LNV_OK) {
                abort();
            }
            s->serving_rt = true;
            if (lnv_platform_clipboard_get_image_rgba8(s->platform, &img2) != LNV_OK) abort();
            if (img2.width != img.width || img2.height != img.height || img2.rgba8 == NULL ||
                memcmp(img.rgba8, img2.rgba8, nbytes) != 0) {
                abort();
            }
            lnv_platform_clipboard_free(s->platform, img2.rgba8);
            s->serving_rt = false;
        }
        lnv_platform_clipboard_free(s->platform, img.rgba8);
    }

    lnv_tracking_allocator_stats(&s->tr, &after_st);
    if (after_st.live_bytes != before_st.live_bytes) abort();
    (void)sink;
    return 0;
}
