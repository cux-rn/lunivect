/*
 * SPDX-License-Identifier: MIT
 * Asynchronous image provider tests (T5-OPUS-I, RFC-0034).
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/image_provider.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

/* ---- Tiny uncompressed RGBA8 PNG encoder for deterministic in-memory fixtures ---------------- */

static uint32_t png_crc32_(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int b;
    for (i = 0u; i < len; ++i) {
        crc ^= data[i];
        for (b = 0; b < 8; ++b) {
            uint32_t m = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & m);
        }
    }
    return ~crc;
}

static uint32_t png_adler32_(const uint8_t *data, size_t len)
{
    uint32_t a = 1u, b = 0u;
    size_t i;
    for (i = 0u; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static void put_be32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static size_t put_chunk_(uint8_t *dst, const char type[4], const uint8_t *data, size_t len)
{
    uint32_t crc;
    put_be32_(dst, (uint32_t)len);
    memcpy(dst + 4u, type, 4u);
    if (len > 0u) memcpy(dst + 8u, data, len);
    crc = png_crc32_(dst + 4u, 4u + len);
    put_be32_(dst + 8u + len, crc);
    return 12u + len;
}

/* Build a valid RGBA8 PNG (straight alpha) from `rgba` (`w * h * 4` bytes). Caller calls `free`. */
static uint8_t *encode_png_rgba_(uint32_t w, uint32_t h, const uint8_t *rgba, size_t *out_len)
{
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    size_t row_bytes = (size_t)w * 4u + 1u;
    size_t raw_len = row_bytes * (size_t)h;
    size_t max_blocks = (raw_len + 65534u) / 65535u;
    size_t zlib_len = 2u + raw_len + max_blocks * 5u + 4u;
    size_t cap = 8u + 25u + (12u + zlib_len) + 12u;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    uint8_t *zlib = (uint8_t *)malloc(zlib_len);
    uint8_t *out = (uint8_t *)malloc(cap);
    uint8_t ihdr[13];
    size_t pos = 0u, rpos = 0u, zpos = 0u;
    uint32_t y;
    if (raw == NULL || zlib == NULL || out == NULL) {
        free(raw);
        free(zlib);
        free(out);
        return NULL;
    }
    for (y = 0u; y < h; ++y) {
        raw[(size_t)y * row_bytes] = 0u;
        memcpy(raw + (size_t)y * row_bytes + 1u, rgba + (size_t)y * (size_t)w * 4u, (size_t)w * 4u);
    }
    zlib[zpos++] = 0x78u;
    zlib[zpos++] = 0x01u;
    while (rpos < raw_len) {
        size_t rem = raw_len - rpos;
        size_t blk = rem > 65535u ? 65535u : rem;
        uint8_t final = (rpos + blk == raw_len) ? 1u : 0u;
        zlib[zpos++] = final;
        zlib[zpos++] = (uint8_t)(blk & 0xFFu);
        zlib[zpos++] = (uint8_t)((blk >> 8) & 0xFFu);
        zlib[zpos++] = (uint8_t)((~blk) & 0xFFu);
        zlib[zpos++] = (uint8_t)(((~blk) >> 8) & 0xFFu);
        memcpy(zlib + zpos, raw + rpos, blk);
        zpos += blk;
        rpos += blk;
    }
    put_be32_(zlib + zpos, png_adler32_(raw, raw_len));
    zpos += 4u;

    memcpy(out + pos, sig, 8u);
    pos += 8u;
    put_be32_(ihdr, w);
    put_be32_(ihdr + 4u, h);
    ihdr[8] = 8u;  /* bit depth */
    ihdr[9] = 6u;  /* RGBA */
    ihdr[10] = 0u;
    ihdr[11] = 0u;
    ihdr[12] = 0u;
    pos += put_chunk_(out + pos, "IHDR", ihdr, sizeof(ihdr));
    pos += put_chunk_(out + pos, "IDAT", zlib, zpos);
    pos += put_chunk_(out + pos, "IEND", NULL, 0u);
    free(raw);
    free(zlib);
    *out_len = pos;
    return out;
}

static uint8_t *make_solid_png_(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a, size_t *out_len)
{
    size_t n = (size_t)w * (size_t)h;
    uint8_t *rgba = (uint8_t *)malloc(n * 4u);
    uint8_t *png;
    size_t i;
    if (rgba == NULL) return NULL;
    for (i = 0u; i < n; ++i) {
        rgba[i * 4u + 0u] = r;
        rgba[i * 4u + 1u] = g;
        rgba[i * 4u + 2u] = b;
        rgba[i * 4u + 3u] = a;
    }
    png = encode_png_rgba_(w, h, rgba, out_len);
    free(rgba);
    return png;
}

static LnvResult dup_bytes_(const LnvAllocator *alloc, const uint8_t *src, size_t len,
                            uint8_t **out_bytes, size_t *out_size)
{
    uint8_t *buf = (uint8_t *)lnv_alloc(alloc, len, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(buf, src, len);
    *out_bytes = buf;
    *out_size = len;
    return LNV_OK;
}

static LnvContext *make_ctx_(uint32_t extra_flags)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    cd.flags = LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_PANIC_ON_LEAK |
               LNV_CONTEXT_CHECK_THREAD | extra_flags;
    if (lnv_context_create(&cd, &ctx) != LNV_OK || ctx == NULL) abort();
    return ctx;
}

static bool poll_until_(LnvImageProvider *p, LnvImageReadyView *out, int timeout_ms)
{
    int64_t deadline = lnv_time_now_ns() + (int64_t)timeout_ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < deadline) {
        *out = lnv_image_ready_view_init();
        if (lnv_image_provider_poll_ready(p, out)) return true;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    return false;
}

static LnvResult dummy_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                              size_t max_source_bytes, const LnvAllocator *allocator,
                              uint8_t **out_bytes, size_t *out_size)
{
    LNV_UNUSED(user);
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    LNV_UNUSED(allocator);
    *out_bytes = NULL;
    *out_size = 0u;
    return LNV_ERR_NOT_FOUND;
}

/* ---- 1. Struct layout, padding & desc compat ------------------------------------------------ */

static void test_layout_and_desc_compat(void)
{
    LnvImageReadyView v = lnv_image_ready_view_init();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProviderStats st = lnv_image_provider_stats_init();
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProvider *p = NULL;
    LnvImageSchemeDesc short_sd;
    LnvImageProviderStats short_st;

    size_t ptr_sz = sizeof(void *);
    size_t off_res = offsetof(LnvImageReadyView, reserved);
    size_t off_px = offsetof(LnvImageReadyView, rgba_pixels);
    LNV_CHECK(ptr_sz == 8u ? sizeof(LnvImageReadyView) == 48u : sizeof(LnvImageReadyView) == 40u);
    LNV_CHECK(off_res == 29u);
    LNV_CHECK(off_px == 32u);
    LNV_CHECK(v.reserved[0] == 0u && v.reserved[1] == 0u && v.reserved[2] == 0u);
    LNV_CHECK(sd.size == sizeof(LnvImageSchemeDesc));
    LNV_CHECK(pd.size == sizeof(LnvImageProviderDesc));
    LNV_CHECK(rd.size == sizeof(LnvImageRequestDesc));
    LNV_CHECK(st.size == sizeof(LnvImageProviderStats));
    LNV_CHECK(pd.output_alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED);

    LNV_REQUIRE(lnv_image_provider_create(ctx, NULL, &p) == LNV_OK);
    memset(&short_sd, 0, sizeof(short_sd));
    short_sd.size = 2u;
    LNV_CHECK(lnv_image_provider_register_scheme(p, &short_sd) == LNV_ERR_INVALID_ARGUMENT);
    memset(&short_st, 0, sizeof(short_st));
    short_st.size = 4u;
    LNV_CHECK(lnv_image_provider_get_stats(p, &short_st) == LNV_ERR_INVALID_ARGUMENT);

    lnv_image_provider_destroy(NULL);
    lnv_image_provider_destroy(p);
    lnv_context_destroy(ctx);
}

/* ---- 2. Scheme & URI validation boundaries -------------------------------------------------- */

static void test_scheme_and_uri_bounds(void)
{
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProvider *p = NULL;
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageReqId id = 0u;
    char long_uri[1030];
    char sname[8];
    uint32_t i;

    LNV_REQUIRE(lnv_image_provider_create(ctx, NULL, &p) == LNV_OK);

    sd.fetch = dummy_fetch_;
    sd.scheme = NULL;
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_INVALID_ARGUMENT);
    sd.scheme = "";
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_INVALID_ARGUMENT);
    sd.scheme = "HTTP";
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_INVALID_ARGUMENT);
    sd.scheme = "1bad";
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_INVALID_ARGUMENT);
    sd.scheme = "bad_char";
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_INVALID_ARGUMENT);
    sd.scheme = "a12345678901234567890123456789012"; /* 33 bytes */
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_INVALID_ARGUMENT);
    sd.scheme = "a1234567890123456789012345678901";  /* 32 bytes */
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_ALREADY_EXISTS);

    for (i = 1u; i < LNV_IMAGE_PROVIDER_MAX_SCHEMES; ++i) {
        (void)snprintf(sname, sizeof(sname), "s%u", (unsigned)i);
        sd.scheme = sname;
        LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    }
    sd.scheme = "overflow";
    LNV_CHECK(lnv_image_provider_register_scheme(p, &sd) == LNV_ERR_LIMIT_EXCEEDED);

    /* URI boundaries. */
    rd.uri = NULL;
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.uri = "";
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.uri = "no-colon";
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.uri = "S1://x";
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.uri = "s1://bad\nline";
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.uri = "s1://del\x7f";
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.uri = "s1://\xC0\xAF"; /* overlong invalid UTF-8 */
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    memset(long_uri, 'a', sizeof(long_uri));
    long_uri[0] = 's';
    long_uri[1] = '1';
    long_uri[2] = ':';
    long_uri[1025] = '\0';
    rd.uri = long_uri;
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.uri = "missing://ok";
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_UNSUPPORTED);
    rd.uri = "s1://ok";
    rd.fit_mode = 2u;
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.fit_mode = 0u;
    rd.priority = 3u;
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);
    rd.priority = LNV_IMAGE_PRIORITY_NORMAL;
    rd.flags = 1u << 8;
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_INVALID_ARGUMENT);

    lnv_image_provider_destroy(p);
    lnv_context_destroy(ctx);
}

/* ---- 3. Built-in lnv_image_fetch_file sandbox ----------------------------------------------- */

static void test_fetch_file_sandbox(void)
{
    char dir[512];
    char filepath[600];
    size_t png_len = 0u;
    uint8_t *png = make_solid_png_(8u, 8u, 200u, 100u, 50u, 255u, &png_len);
    LnvFileSystem *fs = NULL;
    const LnvAllocator *alloc = lnv_default_allocator();
    uint8_t *out = NULL;
    size_t out_sz = 0u;
    LnvAtomicU32 cancel;
    FILE *f;

    LNV_REQUIRE(png != NULL);
#if defined(_WIN32)
    (void)snprintf(dir, sizeof(dir), "lnv_img_sandbox_%lu", (unsigned long)GetCurrentProcessId());
    (void)CreateDirectoryA(dir, NULL);
#else
    (void)snprintf(dir, sizeof(dir), "/tmp/lnv_img_sandbox_%ld", (long)getpid());
    (void)mkdir(dir, 0700);
#endif
    (void)snprintf(filepath, sizeof(filepath), "%s/cover.png", dir);
    f = fopen(filepath, "wb");
    LNV_REQUIRE(f != NULL);
    LNV_REQUIRE(fwrite(png, 1u, png_len, f) == png_len);
    (void)fclose(f);

    LNV_REQUIRE(lnv_dir_file_system_create(alloc, dir, &fs) == LNV_OK);
    lnv_atomic_store_u32(&cancel, 0u, LNV_ORDER_RELAXED);

    LNV_CHECK(lnv_image_fetch_file(NULL, "file://cover.png", &cancel, 4096u, alloc, &out, &out_sz) ==
              LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_image_fetch_file(fs, "file://cover.png", &cancel, 4096u, alloc, &out, &out_sz) == LNV_OK);
    LNV_CHECK(out_sz == png_len && memcmp(out, png, png_len) == 0);
    lnv_free(alloc, out, out_sz, 1u);
    out = NULL;
    out_sz = 0u;

    LNV_CHECK(lnv_image_fetch_file(fs, "file:///cover.png", &cancel, 4096u, alloc, &out, &out_sz) == LNV_OK);
    lnv_free(alloc, out, out_sz, 1u);
    out = NULL;
    out_sz = 0u;

    LNV_CHECK(lnv_image_fetch_file(fs, "file://../escape.png", &cancel, 4096u, alloc, &out, &out_sz) != LNV_OK);
    LNV_CHECK(lnv_image_fetch_file(fs, "file://cover.png", &cancel, png_len - 1u, alloc, &out, &out_sz) ==
              LNV_ERR_LIMIT_EXCEEDED);
    lnv_atomic_store_u32(&cancel, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK(lnv_image_fetch_file(fs, "file://cover.png", &cancel, 4096u, alloc, &out, &out_sz) ==
              LNV_ERR_CANCELLED);

    lnv_dir_file_system_destroy(fs);
    (void)remove(filepath);
#if defined(_WIN32)
    (void)RemoveDirectoryA(dir);
#else
    (void)rmdir(dir);
#endif
    free(png);
}

/* ---- 4. on_ready notify & lock-free AB-BA deadlock regression (PR #398 pattern) ------------- */

typedef struct OnReadyCtx_ {
    LnvMutex ext_mu;
    LnvCondVar cv;
    LnvAtomicU32 notify_count;
    LnvAtomicU32 entered;
    LnvAtomicU32 destroyed;
    bool block_in_cb;
    bool timed_out;
    uint8_t *png;
    size_t png_len;
} OnReadyCtx_;

static LnvResult on_ready_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                                 size_t max_source_bytes, const LnvAllocator *allocator,
                                 uint8_t **out_bytes, size_t *out_size)
{
    OnReadyCtx_ *c = (OnReadyCtx_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    return dup_bytes_(allocator, c->png, c->png_len, out_bytes, out_size);
}

static void on_ready_cb_(void *user)
{
    OnReadyCtx_ *c = (OnReadyCtx_ *)user;
    LNV_CHECK(lnv_atomic_load_u32(&c->destroyed, LNV_ORDER_ACQUIRE) == 0u);
    (void)lnv_atomic_fetch_add_u32(&c->notify_count, 1u, LNV_ORDER_RELEASE);
    if (c->block_in_cb) {
        (void)lnv_atomic_store_u32(&c->entered, 1u, LNV_ORDER_RELEASE);
        lnv_mutex_lock(&c->ext_mu);
        lnv_cond_broadcast(&c->cv);
        lnv_mutex_unlock(&c->ext_mu);
    }
}

typedef struct WatchdogArg_ {
    LnvMutex mu;
    LnvCondVar cv;
    bool done;
    bool fired;
} WatchdogArg_;

static void watchdog_fn_(void *user)
{
    WatchdogArg_ *w = (WatchdogArg_ *)user;
    int64_t deadline = lnv_time_now_ns() + 2000 * LNV_NS_PER_MS;
    lnv_mutex_lock(&w->mu);
    while (!w->done) {
        int64_t rem = deadline - lnv_time_now_ns();
        if (rem <= 0) {
            w->fired = true;
            lnv_mutex_unlock(&w->mu);
            abort();
        }
        (void)lnv_cond_wait_timeout(&w->cv, &w->mu, rem);
    }
    lnv_mutex_unlock(&w->mu);
}

static void test_on_ready_and_deadlock(void)
{
    OnReadyCtx_ c;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id1 = 0u, id2 = 0u;
    LnvImageReadyView v;
    WatchdogArg_ wd;
    LnvThread *wd_thr = NULL;
    LnvImageProviderStats st = lnv_image_provider_stats_init();
    int64_t deadline;

    memset(&c, 0, sizeof(c));
    memset(&wd, 0, sizeof(wd));
    c.png = make_solid_png_(16u, 16u, 10u, 200u, 20u, 255u, &c.png_len);
    LNV_REQUIRE(c.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&c.ext_mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&c.cv) == LNV_OK);
    LNV_REQUIRE(lnv_mutex_init(&wd.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&wd.cv) == LNV_OK);

    pd.worker_count = 1u;
    pd.concurrency = 1u;
    pd.on_ready = on_ready_cb_;
    pd.on_ready_user = &c;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "mem";
    sd.fetch = on_ready_fetch_;
    sd.user = &c;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    /* Part A: two completions before poll => on_ready fires exactly once. */
    rd.uri = "mem://one";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id1, NULL) == LNV_OK);
    rd.uri = "mem://two";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id2, NULL) == LNV_OK);
    deadline = lnv_time_now_ns() + 2000 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < deadline) {
        st = lnv_image_provider_stats_init();
        LNV_REQUIRE(lnv_image_provider_get_stats(p, &st) == LNV_OK);
        if (st.completed_count == 2u) break;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    LNV_CHECK(st.completed_count == 2u);
    lnv_sleep_ns(10 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_atomic_load_u32(&c.notify_count, LNV_ORDER_ACQUIRE) == 1u);
    LNV_REQUIRE(poll_until_(p, &v, 500));
    lnv_image_provider_release(p, v.req_id);
    LNV_REQUIRE(poll_until_(p, &v, 500));
    lnv_image_provider_release(p, v.req_id);

    /* Part B: AB-BA lock-order deadlock proof (owner holds ext_mu and enters provider lock while
     * worker's on_ready tries to acquire ext_mu). Guarded by 2 s abort watchdog. */
    LNV_REQUIRE(lnv_thread_create(NULL, watchdog_fn_, &wd, "img-wd", &wd_thr) == LNV_OK);
    lnv_atomic_store_u32(&c.entered, 0u, LNV_ORDER_RELEASE);
    c.block_in_cb = true;
    lnv_mutex_lock(&c.ext_mu);
    rd.uri = "mem://three";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id1, NULL) == LNV_OK);
    while (lnv_atomic_load_u32(&c.entered, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_sleep_ns(LNV_NS_PER_MS);
    }
    /* Worker is now inside on_ready waiting for ext_mu; owner calls get_stats while holding ext_mu. */
    st = lnv_image_provider_stats_init();
    LNV_CHECK(lnv_image_provider_get_stats(p, &st) == LNV_OK);
    lnv_mutex_unlock(&c.ext_mu);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    lnv_image_provider_release(p, v.req_id);

    lnv_mutex_lock(&wd.mu);
    wd.done = true;
    lnv_cond_broadcast(&wd.cv);
    lnv_mutex_unlock(&wd.mu);
    lnv_thread_join(wd_thr);

    lnv_image_provider_destroy(p);
    lnv_atomic_store_u32(&c.destroyed, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK(lnv_atomic_load_u32(&c.notify_count, LNV_ORDER_ACQUIRE) == 2u);

    lnv_cond_destroy(&wd.cv);
    lnv_mutex_destroy(&wd.mu);
    lnv_cond_destroy(&c.cv);
    lnv_mutex_destroy(&c.ext_mu);
    free(c.png);
    lnv_context_destroy(ctx);
}

/* ---- 5. External LnvJobExecutor vs lazy private pool ---------------------------------------- */

typedef struct ExecSpy_ {
    const LnvJobExecutor *inner;
    LnvJobExecutor iface;
    LnvAtomicU32 submits;
    LnvAtomicU64 worker_tid;
    uint8_t *png;
    size_t png_len;
} ExecSpy_;

static LnvResult spy_submit_(void *self, LnvJob *jobs, size_t count)
{
    ExecSpy_ *s = (ExecSpy_ *)self;
    (void)lnv_atomic_fetch_add_u32(&s->submits, (uint32_t)count, LNV_ORDER_RELAXED);
    return s->inner->submit(s->inner->self, jobs, count);
}

static bool spy_help_(void *self)
{
    ExecSpy_ *s = (ExecSpy_ *)self;
    return s->inner->help != NULL ? s->inner->help(s->inner->self) : false;
}

static LnvResult spy_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                            size_t max_source_bytes, const LnvAllocator *allocator,
                            uint8_t **out_bytes, size_t *out_size)
{
    ExecSpy_ *s = (ExecSpy_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    lnv_atomic_store_u64(&s->worker_tid, lnv_thread_current_id(), LNV_ORDER_RELEASE);
    return dup_bytes_(allocator, s->png, s->png_len, out_bytes, out_size);
}

static void test_executor_and_lazy_pool(void)
{
    LnvContext *ctx = make_ctx_(0u);
    LnvJobPoolDesc jpd = lnv_job_pool_desc_default();
    LnvJobPool *pool = NULL;
    ExecSpy_ spy;
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;

    memset(&spy, 0, sizeof(spy));
    spy.png = make_solid_png_(8u, 8u, 1u, 2u, 3u, 255u, &spy.png_len);
    LNV_REQUIRE(spy.png != NULL);

    /* External executor path. */
    jpd.thread_count = 1u;
    LNV_REQUIRE(lnv_job_pool_create(&jpd, &pool) == LNV_OK);
    spy.inner = lnv_job_pool_executor(pool);
    spy.iface = lnv_job_executor_init();
    spy.iface.submit = spy_submit_;
    spy.iface.help = spy_help_;
    spy.iface.concurrency = spy.inner->concurrency;
    spy.iface.self = &spy;

    pd.jobs = &spy.iface;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "mem";
    sd.fetch = spy_fetch_;
    sd.user = &spy;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    rd.uri = "mem://ext";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY);
    LNV_CHECK(lnv_atomic_load_u32(&spy.submits, LNV_ORDER_ACQUIRE) >= 1u);
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_destroy(p);
    lnv_job_pool_destroy(pool);

    /* Inline context executor => lazy private pool runs on a background thread on first miss. */
    pd = lnv_image_provider_desc_default();
    pd.worker_count = 1u;
    lnv_atomic_store_u64(&spy.worker_tid, 0u, LNV_ORDER_RELEASE);
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    rd.uri = "mem://lazy";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY);
    LNV_CHECK(lnv_atomic_load_u64(&spy.worker_tid, LNV_ORDER_ACQUIRE) != 0u);
    LNV_CHECK(lnv_atomic_load_u64(&spy.worker_tid, LNV_ORDER_ACQUIRE) != lnv_thread_current_id());
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_destroy(p);

    free(spy.png);
    lnv_context_destroy(ctx);
}

/* ---- 6. Dedup, exact result count, pin refcount & harmless release -------------------------- */

typedef struct GateCtx_ {
    LnvMutex mu;
    LnvCondVar cv;
    bool open;
    bool entered;
    LnvAtomicU32 fetch_count;
    LnvAtomicU32 cancel_seen;
    char order[64];
    uint32_t order_len;
    uint8_t *png;
    size_t png_len;
} GateCtx_;

static LnvResult gate_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                             size_t max_source_bytes, const LnvAllocator *allocator,
                             uint8_t **out_bytes, size_t *out_size)
{
    GateCtx_ *g = (GateCtx_ *)user;
    const char *slash = strrchr(uri, '/');
    LNV_UNUSED(max_source_bytes);
    (void)lnv_atomic_fetch_add_u32(&g->fetch_count, 1u, LNV_ORDER_RELEASE);
    lnv_mutex_lock(&g->mu);
    g->entered = true;
    if (slash != NULL && slash[1] != '\0' && g->order_len < sizeof(g->order) - 1u) {
        g->order[g->order_len++] = slash[1];
        g->order[g->order_len] = '\0';
    }
    lnv_cond_broadcast(&g->cv);
    while (!g->open && (cancel_flag == NULL || lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) == 0u)) {
        (void)lnv_cond_wait_timeout(&g->cv, &g->mu, 2 * LNV_NS_PER_MS);
    }
    lnv_mutex_unlock(&g->mu);
    if (cancel_flag != NULL && lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
        (void)lnv_atomic_fetch_add_u32(&g->cancel_seen, 1u, LNV_ORDER_RELEASE);
        return LNV_ERR_CANCELLED;
    }
    return dup_bytes_(allocator, g->png, g->png_len, out_bytes, out_size);
}

static void gate_open_(GateCtx_ *g)
{
    lnv_mutex_lock(&g->mu);
    g->open = true;
    lnv_cond_broadcast(&g->cv);
    lnv_mutex_unlock(&g->mu);
}

static void gate_wait_entered_(GateCtx_ *g)
{
    int64_t deadline = lnv_time_now_ns() + 2000 * LNV_NS_PER_MS;
    lnv_mutex_lock(&g->mu);
    while (!g->entered && lnv_time_now_ns() < deadline) {
        (void)lnv_cond_wait_timeout(&g->cv, &g->mu, 2 * LNV_NS_PER_MS);
    }
    lnv_mutex_unlock(&g->mu);
}

static void test_dedup_and_exact_results(void)
{
    GateCtx_ g;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId ids[5];
    LnvImageReadyView v, imm;
    LnvImageProviderStats st;
    int i;

    memset(&g, 0, sizeof(g));
    g.png = make_solid_png_(16u, 16u, 100u, 150u, 200u, 255u, &g.png_len);
    LNV_REQUIRE(g.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);

    pd.worker_count = 2u;
    pd.concurrency = 2u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "gate";
    sd.fetch = gate_fetch_;
    sd.user = &g;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.uri = "gate://dup";
    for (i = 0; i < 5; ++i) {
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &ids[i], NULL) == LNV_OK);
        LNV_CHECK(ids[i] != 0u);
    }
    for (i = 1; i < 5; ++i) LNV_CHECK(ids[i] != ids[0]);

    gate_wait_entered_(&g);
    gate_open_(&g);

    for (i = 0; i < 5; ++i) {
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 16u && v.height == 16u);
        if (i < 4) {
            lnv_image_provider_release(p, v.req_id);
        } else {
            st = lnv_image_provider_stats_init();
            LNV_REQUIRE(lnv_image_provider_get_stats(p, &st) == LNV_OK);
            LNV_CHECK(st.pinned_bytes == 16u * 16u * 4u);
            LNV_CHECK(st.inflight_dedups == 4u);
            lnv_image_provider_release(p, v.req_id);
        }
    }
    LNV_CHECK(lnv_atomic_load_u32(&g.fetch_count, LNV_ORDER_ACQUIRE) == 1u);
    st = lnv_image_provider_stats_init();
    LNV_REQUIRE(lnv_image_provider_get_stats(p, &st) == LNV_OK);
    LNV_CHECK(st.pinned_bytes == 0u && st.lru_bytes == 16u * 16u * 4u);

    /* Immediate cache hit returns distinct req_id and from_cache == true. */
    imm = lnv_image_ready_view_init();
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &ids[0], &imm) == LNV_OK);
    LNV_CHECK(imm.status == LNV_IMAGE_STATUS_READY && imm.from_cache && imm.req_id == ids[0]);
    lnv_image_provider_release(p, ids[0]);
    lnv_image_provider_release(p, 999999u); /* harmless no-op */
    lnv_image_provider_release(NULL, ids[0]);

    lnv_image_provider_destroy(p);
    lnv_cond_destroy(&g.cv);
    lnv_mutex_destroy(&g.mu);
    free(g.png);
    lnv_context_destroy(ctx);
}

/* ---- 7. Priority, LIFO within priority, set_priority, and queue eviction -------------------- */

static void test_priority_lifo_and_eviction(void)
{
    GateCtx_ g;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u, id_l1 = 0u, id_l2 = 0u, id_n1 = 0u, id_h1 = 0u;
    LnvImageReadyView v;
    int i, cancelled = 0;

    memset(&g, 0, sizeof(g));
    g.png = make_solid_png_(8u, 8u, 255u, 0u, 0u, 255u, &g.png_len);
    LNV_REQUIRE(g.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);

    pd.worker_count = 1u;
    pd.concurrency = 1u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "gate";
    sd.fetch = gate_fetch_;
    sd.user = &g;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.uri = "gate://G";
    rd.priority = LNV_IMAGE_PRIORITY_HIGH;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    gate_wait_entered_(&g);

    /* Enqueue L1(a), L2(b), N1(c), N2(d), H1(e), H2(f). Promote a -> HIGH via set_priority. */
    rd.priority = LNV_IMAGE_PRIORITY_LOW;    rd.uri = "gate://a"; LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_l1, NULL) == LNV_OK);
    rd.priority = LNV_IMAGE_PRIORITY_LOW;    rd.uri = "gate://b"; LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_l2, NULL) == LNV_OK);
    rd.priority = LNV_IMAGE_PRIORITY_NORMAL; rd.uri = "gate://c"; LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_n1, NULL) == LNV_OK);
    rd.priority = LNV_IMAGE_PRIORITY_NORMAL; rd.uri = "gate://d"; LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    rd.priority = LNV_IMAGE_PRIORITY_HIGH;   rd.uri = "gate://e"; LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_h1, NULL) == LNV_OK);
    rd.priority = LNV_IMAGE_PRIORITY_HIGH;   rd.uri = "gate://f"; LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    lnv_image_provider_set_priority(p, id_l1, LNV_IMAGE_PRIORITY_HIGH);

    gate_open_(&g);
    for (i = 0; i < 7; ++i) {
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        lnv_image_provider_release(p, v.req_id);
    }
    /* Expected: G (blocking), then HIGH LIFO (a promoted last, f, e), NORMAL LIFO (d, c), LOW (b). */
    LNV_CHECK(strcmp(g.order, "Gafedcb") == 0);
    lnv_image_provider_destroy(p);

    /* Eviction test with max_queued_requests = 3. */
    memset(&g.open, 0, sizeof(g.open));
    g.entered = false;
    g.order_len = 0u;
    g.order[0] = '\0';
    pd = lnv_image_provider_desc_default();
    pd.worker_count = 1u;
    pd.concurrency = 1u;
    pd.max_queued_requests = 3u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.uri = "gate://G"; rd.priority = LNV_IMAGE_PRIORITY_HIGH;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    gate_wait_entered_(&g);

    rd.uri = "gate://1"; rd.priority = LNV_IMAGE_PRIORITY_LOW;    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_l1, NULL) == LNV_OK);
    rd.uri = "gate://2"; rd.priority = LNV_IMAGE_PRIORITY_HIGH;   LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_h1, NULL) == LNV_OK);
    rd.uri = "gate://3"; rd.priority = LNV_IMAGE_PRIORITY_HIGH;   LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_n1, NULL) == LNV_OK);
    /* Queue full with 1 LOW: adding 4th evicts oldest LOW (id_l1) -> CANCELLED. */
    rd.uri = "gate://4"; rd.priority = LNV_IMAGE_PRIORITY_HIGH;   LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_l2, NULL) == LNV_OK);
    /* Now queue has 3 HIGH jobs: 5th returns BUSY. */
    rd.uri = "gate://5"; rd.priority = LNV_IMAGE_PRIORITY_HIGH;
    LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_BUSY);

    gate_open_(&g);
    for (i = 0; i < 5; ++i) {
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        if (v.status == LNV_IMAGE_STATUS_CANCELLED) {
            LNV_CHECK(v.req_id == id_l1);
            cancelled++;
        }
        lnv_image_provider_release(p, v.req_id);
    }
    LNV_CHECK(cancelled == 1);

    lnv_image_provider_destroy(p);
    lnv_cond_destroy(&g.cv);
    lnv_mutex_destroy(&g.mu);
    free(g.png);
    lnv_context_destroy(ctx);
}

/* ---- 8. Owner-thread cancel (queued & in-flight shared cancel_flag) ------------------------- */

static void test_cancel_queued_and_inflight(void)
{
    GateCtx_ g;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id_a = 0u, id_b = 0u, id_c = 0u;
    LnvImageReadyView v;
    int i, saw_cancel = 0;

    memset(&g, 0, sizeof(g));
    g.png = make_solid_png_(8u, 8u, 0u, 255u, 0u, 255u, &g.png_len);
    LNV_REQUIRE(g.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);

    pd.worker_count = 1u;
    pd.concurrency = 1u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "gate";
    sd.fetch = gate_fetch_;
    sd.user = &g;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.uri = "gate://A";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_a, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_b, NULL) == LNV_OK);
    gate_wait_entered_(&g);

    /* Enqueue C and cancel while queued: fetch must never run for C. */
    rd.uri = "gate://C";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_c, NULL) == LNV_OK);
    lnv_image_provider_cancel(p, id_c);

    /* Cancel A alone: B still active, so in-flight cancel_flag stays 0. */
    lnv_image_provider_cancel(p, id_a);
    lnv_sleep_ns(15 * LNV_NS_PER_MS);
    LNV_CHECK(lnv_atomic_load_u32(&g.cancel_seen, LNV_ORDER_ACQUIRE) == 0u);

    /* Cancel B: now last waiter is gone, cancel_flag flips to 1 and worker aborts promptly. */
    lnv_image_provider_cancel(p, id_b);
    for (i = 0; i < 3; ++i) {
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        if (v.status == LNV_IMAGE_STATUS_CANCELLED) saw_cancel++;
        lnv_image_provider_release(p, v.req_id);
    }
    LNV_CHECK(saw_cancel == 3);
    lnv_image_provider_destroy(p);
    LNV_CHECK(lnv_atomic_load_u32(&g.fetch_count, LNV_ORDER_ACQUIRE) == 1u);
    LNV_CHECK(lnv_atomic_load_u32(&g.cancel_seen, LNV_ORDER_ACQUIRE) == 1u);
    lnv_cond_destroy(&g.cv);
    lnv_mutex_destroy(&g.mu);
    free(g.png);
    lnv_context_destroy(ctx);
}

/* ---- 9. max_decode_bytes peak-memory gate & oversized solo decode --------------------------- */

typedef struct PeakCtx_ {
    LnvImageProvider *p;
    LnvMutex mu;
    uint32_t max_workers;
    uint8_t *png;
    size_t png_len;
} PeakCtx_;

static LnvResult peak_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                             size_t max_source_bytes, const LnvAllocator *allocator,
                             uint8_t **out_bytes, size_t *out_size)
{
    PeakCtx_ *c = (PeakCtx_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    lnv_sleep_ns(5 * LNV_NS_PER_MS);
    return dup_bytes_(allocator, c->png, c->png_len, out_bytes, out_size);
}

static void test_max_decode_bytes_gate(void)
{
    PeakCtx_ c;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;
    LnvImageProviderStats st;
    int i;
    size_t max_seen = 0u;

    memset(&c, 0, sizeof(c));
    /* 64x64 RGBA8 = 16 KiB estimated decode size. */
    c.png = make_solid_png_(64u, 64u, 40u, 80u, 120u, 255u, &c.png_len);
    LNV_REQUIRE(c.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&c.mu) == LNV_OK);

    pd.worker_count = 3u;
    pd.concurrency = 3u;
    pd.max_decode_bytes = 20u * 1024u; /* fits at most 1 image at a time */
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    c.p = p;
    sd.scheme = "pk";
    sd.fetch = peak_fetch_;
    sd.user = &c;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    for (i = 0; i < 4; ++i) {
        char uri[32];
        (void)snprintf(uri, sizeof(uri), "pk://img%d", i);
        rd.uri = uri;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    }
    for (i = 0; i < 4; ++i) {
        for (;;) {
            st = lnv_image_provider_stats_init();
            LNV_REQUIRE(lnv_image_provider_get_stats(p, &st) == LNV_OK);
            if (st.active_decode_bytes > max_seen) max_seen = st.active_decode_bytes;
            v = lnv_image_ready_view_init();
            if (lnv_image_provider_poll_ready(p, &v)) {
                LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY);
                lnv_image_provider_release(p, v.req_id);
                break;
            }
            lnv_sleep_ns(LNV_NS_PER_MS);
        }
    }
    LNV_CHECK(max_seen <= 20u * 1024u);
    lnv_image_provider_destroy(p);

    /* Single oversized image (16 KiB > 4 KiB budget) must still decode alone. */
    pd = lnv_image_provider_desc_default();
    pd.worker_count = 1u;
    pd.concurrency = 1u;
    pd.max_decode_bytes = 4u * 1024u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    rd.uri = "pk://oversized";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY);
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_destroy(p);

    lnv_mutex_destroy(&c.mu);
    free(c.png);
    lnv_context_destroy(ctx);
}

/* ---- 10. Premultiplied sRGB scaling, straight exact copy, contain/cover, bucketing ---------- */

typedef struct MemBlob_ {
    uint8_t *edge_png;
    size_t edge_len;
    uint8_t *rect_png;
    size_t rect_len;
    uint8_t *tiny_png;
    size_t tiny_len;
} MemBlob_;

static LnvResult blob_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                             size_t max_source_bytes, const LnvAllocator *allocator,
                             uint8_t **out_bytes, size_t *out_size)
{
    MemBlob_ *b = (MemBlob_ *)user;
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    if (strcmp(uri, "b://edge") == 0) return dup_bytes_(allocator, b->edge_png, b->edge_len, out_bytes, out_size);
    if (strcmp(uri, "b://rect") == 0) return dup_bytes_(allocator, b->rect_png, b->rect_len, out_bytes, out_size);
    if (strcmp(uri, "b://tiny") == 0) return dup_bytes_(allocator, b->tiny_png, b->tiny_len, out_bytes, out_size);
    return LNV_ERR_NOT_FOUND;
}

static void test_premult_scale_and_bucketing(void)
{
    MemBlob_ b;
    uint8_t edge_rgba[4u * 4u * 4u];
    uint8_t tiny_rgba[4u] = {100u, 50u, 25u, 2u};
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;
    uint32_t y, x;

    /* 4x4: left half opaque red (255,0,0,255), right half fully transparent green (0,255,0,0). */
    for (y = 0u; y < 4u; ++y) {
        for (x = 0u; x < 4u; ++x) {
            uint8_t *px = edge_rgba + (y * 4u + x) * 4u;
            if (x < 2u) { px[0] = 255u; px[1] = 0u; px[2] = 0u; px[3] = 255u; }
            else { px[0] = 0u; px[1] = 255u; px[2] = 0u; px[3] = 0u; }
        }
    }
    b.edge_png = encode_png_rgba_(4u, 4u, edge_rgba, &b.edge_len);
    b.rect_png = make_solid_png_(64u, 32u, 20u, 40u, 200u, 255u, &b.rect_len);
    b.tiny_png = encode_png_rgba_(1u, 1u, tiny_rgba, &b.tiny_len);
    LNV_REQUIRE(b.edge_png != NULL && b.rect_png != NULL && b.tiny_png != NULL);

    /* Premultiplied scaling: 4x4 -> 2x2 edge blend has NO green bleed. */
    pd.worker_count = 1u;
    pd.output_alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "b";
    sd.fetch = blob_fetch_;
    sd.user = &b;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    /* Contain & Cover + bucketing checks. */
    rd.uri = "b://rect";
    rd.target_width = 33u; /* <= 64 => bucket 40 */
    rd.target_height = 0u;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 40u && v.height == 20u);
    lnv_image_provider_release(p, v.req_id);

    rd.target_width = 100u; /* 65..256 => bucket 128 */
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 128u && v.height == 64u);
    lnv_image_provider_release(p, v.req_id);

    rd.target_width = 300u; /* > 256 => bucket 320 */
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 320u && v.height == 160u);
    lnv_image_provider_release(p, v.req_id);

    rd.target_width = 33u;
    rd.target_height = 33u;
    rd.fit_mode = 1u; /* cover */
    rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 33u && v.height == 33u);
    lnv_image_provider_release(p, v.req_id);

    /* 4x4 with opaque red left (x=0,1) and transparent green right (x=2,3) -> 3x1 EXACT premult:
     * center pixel blends x=1 (red, a=255) and x=2 (transparent green, premult=0,0,0,0) => G must be 0. */
    rd.uri = "b://edge";
    rd.target_width = 3u;
    rd.target_height = 1u;
    rd.fit_mode = 1u;
    rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY && v.width == 3u && v.height == 1u);
    /* Wait: cover 4x4->3x1 crops vertically (center row). Center x=1 maps to src_x=1.5 (between 1 and 2). */
    LNV_CHECK(v.rgba_pixels[4u + 1u] == 0u);     /* G == 0 (no green bleed!) */
    LNV_CHECK(v.rgba_pixels[4u + 0u] >= 127u && v.rgba_pixels[4u + 0u] <= 129u);
    LNV_CHECK(v.rgba_pixels[4u + 3u] >= 127u && v.rgba_pixels[4u + 3u] <= 129u);
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_destroy(p);

    /* Straight output: exact 1x1 preserves (100,50,25,2), and 3x1 edge unpremultiplies back to ~255 red. */
    pd.output_alpha = LNV_IMAGE_ALPHA_STRAIGHT;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    rd.uri = "b://tiny";
    rd.target_width = 0u;
    rd.target_height = 0u;
    rd.fit_mode = 0u;
    rd.flags = 0u;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY && v.width == 1u && v.height == 1u);
    LNV_CHECK(v.rgba_pixels[0] == 100u && v.rgba_pixels[1] == 50u && v.rgba_pixels[2] == 25u && v.rgba_pixels[3] == 2u);
    lnv_image_provider_release(p, v.req_id);

    rd.uri = "b://edge";
    rd.target_width = 3u;
    rd.target_height = 1u;
    rd.fit_mode = 1u;
    rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY);
    LNV_CHECK(v.rgba_pixels[4u + 0u] == 255u && v.rgba_pixels[4u + 1u] == 0u);
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_destroy(p);

    free(b.edge_png);
    free(b.rect_png);
    free(b.tiny_png);
    lnv_context_destroy(ctx);
}

/* ---- 11. Failure-cache allowlist, non-cacheable errors, lazy-pool failure & 1024 cap -------- */

typedef struct FailCtx_ {
    LnvResult next_err;
    LnvAtomicU32 calls;
} FailCtx_;

static LnvResult fail_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                             size_t max_source_bytes, const LnvAllocator *allocator,
                             uint8_t **out_bytes, size_t *out_size)
{
    FailCtx_ *c = (FailCtx_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    LNV_UNUSED(allocator);
    *out_bytes = NULL;
    *out_size = 0u;
    (void)lnv_atomic_fetch_add_u32(&c->calls, 1u, LNV_ORDER_RELEASE);
    return c->next_err;
}

typedef struct FailAllocState_ {
    const LnvAllocator *base;
    bool fail_next;
} FailAllocState_;

static void *fa_alloc_(void *user, size_t size, size_t align)
{
    FailAllocState_ *s = (FailAllocState_ *)user;
    if (s->fail_next) return NULL;
    return s->base->alloc(s->base->user, size, align);
}

static void *fa_realloc_(void *user, void *ptr, size_t old_sz, size_t new_sz, size_t align)
{
    FailAllocState_ *s = (FailAllocState_ *)user;
    return s->base->realloc(s->base->user, ptr, old_sz, new_sz, align);
}

static void fa_free_(void *user, void *ptr, size_t size, size_t align)
{
    FailAllocState_ *s = (FailAllocState_ *)user;
    s->base->free(s->base->user, ptr, size, align);
}

static void test_failure_cache_allowlist(void)
{
    static const LnvResult k_cacheable[] = {
        LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA,
        LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED,
    };
    static const LnvResult k_transient[] = {
        LNV_ERR_CANCELLED, LNV_ERR_ACCESS_DENIED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO,
    };
    FailCtx_ fc;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v, imm;
    LnvImageProviderStats st;
    uint32_t i;

    pd.worker_count = 1u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "err";
    sd.fetch = fail_fetch_;
    sd.user = &fc;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    /* Repeatable errors MUST be cached. */
    for (i = 0u; i < (uint32_t)(sizeof(k_cacheable) / sizeof(k_cacheable[0])); ++i) {
        char uri[32];
        (void)snprintf(uri, sizeof(uri), "err://c%u", (unsigned)i);
        fc.next_err = k_cacheable[i];
        lnv_atomic_store_u32(&fc.calls, 0u, LNV_ORDER_RELEASE);
        rd.uri = uri;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(v.status == LNV_IMAGE_STATUS_FAILED && v.error == k_cacheable[i]);
        imm = lnv_image_ready_view_init();
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, &imm) == LNV_OK);
        LNV_CHECK(imm.status == LNV_IMAGE_STATUS_FAILED && imm.error == k_cacheable[i] && imm.from_cache);
        LNV_CHECK(lnv_atomic_load_u32(&fc.calls, LNV_ORDER_ACQUIRE) == 1u);
    }

    /* Transient errors MUST NOT be cached. */
    for (i = 0u; i < (uint32_t)(sizeof(k_transient) / sizeof(k_transient[0])); ++i) {
        char uri[32];
        (void)snprintf(uri, sizeof(uri), "err://t%u", (unsigned)i);
        fc.next_err = k_transient[i];
        lnv_atomic_store_u32(&fc.calls, 0u, LNV_ORDER_RELEASE);
        rd.uri = uri;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(v.status == (k_transient[i] == LNV_ERR_CANCELLED ? LNV_IMAGE_STATUS_CANCELLED : LNV_IMAGE_STATUS_FAILED));
        imm = lnv_image_ready_view_init();
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, &imm) == LNV_OK);
        LNV_CHECK(imm.status == LNV_IMAGE_STATUS_PENDING); /* miss: retried! */
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(lnv_atomic_load_u32(&fc.calls, LNV_ORDER_ACQUIRE) == 2u);
    }

    /* Cap at 1024 entries: insert 1026 repeatable failures and verify eviction of oldest. */
    lnv_image_provider_clear_cache(p);
    fc.next_err = LNV_ERR_NOT_FOUND;
    for (i = 0u; i < 1026u; ++i) {
        char uri[32];
        (void)snprintf(uri, sizeof(uri), "err://cap%u", (unsigned)i);
        rd.uri = uri;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
    }
    st = lnv_image_provider_stats_init();
    LNV_REQUIRE(lnv_image_provider_get_stats(p, &st) == LNV_OK);
    LNV_CHECK(st.failed_cache_entries == LNV_IMAGE_PROVIDER_MAX_FAILED_ENTRIES);

    lnv_atomic_store_u32(&fc.calls, 0u, LNV_ORDER_RELEASE);
    rd.uri = "err://cap0";
    imm = lnv_image_ready_view_init();
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, &imm) == LNV_OK);
    LNV_CHECK(imm.status == LNV_IMAGE_STATUS_PENDING);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(lnv_atomic_load_u32(&fc.calls, LNV_ORDER_ACQUIRE) == 1u);
    lnv_image_provider_destroy(p);
    lnv_context_destroy(ctx);

    /* Lazy pool-creation failure must NOT enter failure cache. */
    {
        FailAllocState_ fas;
        LnvAllocator fa;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *fctx = NULL;
        fas.base = lnv_default_allocator();
        fas.fail_next = false;
        fa.size = (uint32_t)sizeof(fa);
        fa.alloc = fa_alloc_;
        fa.realloc = fa_realloc_;
        fa.free = fa_free_;
        fa.user = &fas;
        cd.allocator = &fa;
        LNV_REQUIRE(lnv_context_create(&cd, &fctx) == LNV_OK);
        LNV_REQUIRE(lnv_image_provider_create(fctx, &pd, &p) == LNV_OK);
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        fas.fail_next = true;
        rd.uri = "err://poolfail";
        LNV_CHECK(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_ERR_OUT_OF_MEMORY);
        fas.fail_next = false;
        fc.next_err = LNV_ERR_IO;
        lnv_atomic_store_u32(&fc.calls, 0u, LNV_ORDER_RELEASE);
        imm = lnv_image_ready_view_init();
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, &imm) == LNV_OK);
        LNV_CHECK(imm.status == LNV_IMAGE_STATUS_PENDING);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(lnv_atomic_load_u32(&fc.calls, LNV_ORDER_ACQUIRE) == 1u);
        lnv_image_provider_destroy(p);
        lnv_context_destroy(fctx);
    }
}

/* ---- 12. invalidate(uri) & clear_cache ------------------------------------------------------ */

static void test_invalidate_and_clear_cache(void)
{
    GateCtx_ g;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id_pin = 0u, id = 0u;
    LnvImageReadyView v, imm;
    LnvImageProviderStats st;

    memset(&g, 0, sizeof(g));
    g.png = make_solid_png_(16u, 16u, 11u, 22u, 33u, 255u, &g.png_len);
    LNV_REQUIRE(g.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);
    g.open = true;

    pd.worker_count = 1u;
    pd.concurrency = 1u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "inv";
    sd.fetch = gate_fetch_;
    sd.user = &g;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.uri = "inv://a";
    rd.target_width = 32u;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_pin, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY);
    /* Keep v pinned! Also cache size 64. */
    rd.target_width = 64u;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    lnv_image_provider_release(p, v.req_id);

    lnv_image_provider_invalidate(p, "inv://a");
    /* Pinned 32x32 view must still be valid and readable until release. */
    LNV_CHECK(v.rgba_pixels != NULL);
    /* Re-requesting size 64 misses cache after invalidate. */
    imm = lnv_image_ready_view_init();
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, &imm) == LNV_OK);
    LNV_CHECK(imm.status == LNV_IMAGE_STATUS_PENDING);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_release(p, id_pin);

    /* In-flight invalidate: waiter still receives READY, but result does not enter LRU. */
    g.open = false;
    g.entered = false;
    rd.uri = "inv://b";
    rd.target_width = 16u;
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    gate_wait_entered_(&g);
    lnv_image_provider_invalidate(p, "inv://b");
    gate_open_(&g);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY);
    lnv_image_provider_release(p, v.req_id);

    imm = lnv_image_ready_view_init();
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, &imm) == LNV_OK);
    LNV_CHECK(imm.status == LNV_IMAGE_STATUS_PENDING); /* did NOT enter LRU! */
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    lnv_image_provider_release(p, v.req_id);

    lnv_image_provider_clear_cache(p);
    st = lnv_image_provider_stats_init();
    LNV_REQUIRE(lnv_image_provider_get_stats(p, &st) == LNV_OK);
    LNV_CHECK(st.lru_bytes == 0u && st.failed_cache_entries == 0u);

    lnv_image_provider_destroy(p);
    lnv_cond_destroy(&g.cv);
    lnv_mutex_destroy(&g.mu);
    free(g.png);
    lnv_context_destroy(ctx);
}

/* ---- 13. max_source_bytes & pixel-bomb decode_limits ---------------------------------------- */

static LnvResult bomb_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                             size_t max_source_bytes, const LnvAllocator *allocator,
                             uint8_t **out_bytes, size_t *out_size)
{
    LNV_UNUSED(user);
    LNV_UNUSED(cancel_flag);
    if (strcmp(uri, "x://big") == 0) {
        size_t sz = max_source_bytes + 1u;
        uint8_t *buf = (uint8_t *)lnv_alloc(allocator, sz, 1u);
        if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(buf, 0, sz);
        *out_bytes = buf;
        *out_size = sz;
        return LNV_OK;
    }
    /* Minimal valid-header PNG declaring 10000x10000 pixels (pixel bomb). */
    {
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        uint8_t hdr[8u + 25u + 12u + 12u];
        uint8_t ihdr[13];
        size_t pos = 0u;
        memset(ihdr, 0, sizeof(ihdr));
        put_be32_(ihdr, 10000u);
        put_be32_(ihdr + 4u, 10000u);
        ihdr[8] = 8u;
        ihdr[9] = 6u;
        memcpy(hdr + pos, sig, 8u);
        pos += 8u;
        pos += put_chunk_(hdr + pos, "IHDR", ihdr, sizeof(ihdr));
        pos += put_chunk_(hdr + pos, "IDAT", NULL, 0u);
        pos += put_chunk_(hdr + pos, "IEND", NULL, 0u);
        return dup_bytes_(allocator, hdr, pos, out_bytes, out_size);
    }
}

static void test_limits_and_zero_leak(void)
{
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;

    pd.worker_count = 1u;
    pd.max_source_bytes = 256u;
    pd.decode_limits.max_width = 512u;
    pd.decode_limits.max_height = 512u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "x";
    sd.fetch = bomb_fetch_;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.uri = "x://big";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_FAILED && v.error == LNV_ERR_LIMIT_EXCEEDED);

    rd.uri = "x://bomb";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_FAILED && v.error == LNV_ERR_LIMIT_EXCEEDED);

    lnv_image_provider_destroy(p);
    lnv_context_destroy(ctx);
}

/* ---- 14. Round 066 PR #410 failing-first regressions (#1-#8, Decisions A/B/C, coverage) ----- */

static void test_reg_fetch_file_tracking_alloc(void)
{
    char dir[512];
    char filepath[600];
    size_t png_len = 0u;
    uint8_t *png = make_solid_png_(8u, 8u, 10u, 200u, 100u, 255u, &png_len);
    LnvContext *ctx = make_ctx_(0u);
    LnvFileSystem *fs = NULL;
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;
    FILE *f;

    LNV_REQUIRE(png != NULL);
#if defined(_WIN32)
    (void)snprintf(dir, sizeof(dir), "lnv_img_reg1_%lu", (unsigned long)GetCurrentProcessId());
    (void)CreateDirectoryA(dir, NULL);
#else
    (void)snprintf(dir, sizeof(dir), "/tmp/lnv_img_reg1_%ld", (long)getpid());
    (void)mkdir(dir, 0700);
#endif
    (void)snprintf(filepath, sizeof(filepath), "%s/t.png", dir);
    f = fopen(filepath, "wb");
    LNV_REQUIRE(f != NULL);
    LNV_REQUIRE(fwrite(png, 1u, png_len, f) == png_len);
    (void)fclose(f);

    LNV_REQUIRE(lnv_dir_file_system_create(lnv_default_allocator(), dir, &fs) == LNV_OK);
    pd.worker_count = 1u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "file";
    sd.fetch = lnv_image_fetch_file;
    sd.user = fs;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    rd.uri = "file:///t.png";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 8u && v.height == 8u);
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_destroy(p);
    lnv_dir_file_system_destroy(fs);
    (void)remove(filepath);
#if defined(_WIN32)
    (void)RemoveDirectoryA(dir);
#else
    (void)rmdir(dir);
#endif
    free(png);
    lnv_context_destroy(ctx);
}

static void test_reg_re_request_after_cancel(void)
{
    GateCtx_ g;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id_a = 0u, id_b = 0u;
    LnvImageReadyView v;
    LnvImageStatus st_a = LNV_IMAGE_STATUS_PENDING, st_b = LNV_IMAGE_STATUS_PENDING;
    int i;

    memset(&g, 0, sizeof(g));
    g.png = make_solid_png_(16u, 16u, 50u, 100u, 200u, 255u, &g.png_len);
    LNV_REQUIRE(g.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);
    pd.worker_count = 2u;
    pd.concurrency = 2u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "gate";
    sd.fetch = gate_fetch_;
    sd.user = &g;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.uri = "gate://same";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_a, NULL) == LNV_OK);
    gate_wait_entered_(&g);
    lnv_image_provider_cancel(p, id_a);
    /* Immediately re-request same key while A's worker is still observing cancel_flag. */
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_b, NULL) == LNV_OK);
    gate_open_(&g);
    for (i = 0; i < 2; ++i) {
        LNV_REQUIRE(poll_until_(p, &v, 2000));
        if (v.req_id == id_a) st_a = v.status;
        if (v.req_id == id_b) st_b = v.status;
        lnv_image_provider_release(p, v.req_id);
    }
    printf("  reg_re_request_after_cancel: A=%u B=%u\n", (unsigned)st_a, (unsigned)st_b);
    LNV_CHECK(st_a == LNV_IMAGE_STATUS_CANCELLED);
    LNV_CHECK(st_b == LNV_IMAGE_STATUS_READY);
    lnv_image_provider_destroy(p);
    lnv_cond_destroy(&g.cv);
    lnv_mutex_destroy(&g.mu);
    free(g.png);
    lnv_context_destroy(ctx);
}

static void test_reg_on_ready_after_owner_enqueue(void)
{
    OnReadyCtx_ c;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id_x = 0u, id_y = 0u, id_h = 0u;
    LnvImageReadyView v;
    GateCtx_ g;
    int i;

    memset(&c, 0, sizeof(c));
    memset(&g, 0, sizeof(g));
    g.png = make_solid_png_(16u, 16u, 20u, 180u, 80u, 255u, &g.png_len);
    LNV_REQUIRE(g.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);
    LNV_REQUIRE(lnv_mutex_init(&c.ext_mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&c.cv) == LNV_OK);

    pd.worker_count = 1u;
    pd.concurrency = 1u;
    pd.on_ready = on_ready_cb_;
    pd.on_ready_user = &c;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "gate";
    sd.fetch = gate_fetch_;
    sd.user = &g;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    /* X blocks worker; Y is queued then cancelled (owner enqueue empties->non-empty). */
    rd.uri = "gate://X";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_x, NULL) == LNV_OK);
    gate_wait_entered_(&g);
    rd.uri = "gate://Y";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_y, NULL) == LNV_OK);
    lnv_image_provider_cancel(p, id_y);
    gate_open_(&g);
    lnv_sleep_ns(30 * LNV_NS_PER_MS);
    printf("  reg_on_ready_after_owner_enqueue: cancel_path notifies=%u\n",
           (unsigned)lnv_atomic_load_u32(&c.notify_count, LNV_ORDER_ACQUIRE));
    LNV_CHECK(lnv_atomic_load_u32(&c.notify_count, LNV_ORDER_ACQUIRE) == 1u);
    for (i = 0; i < 2; ++i) {
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        lnv_image_provider_release(p, v.req_id);
    }

    /* Cache hit with out_immediate == NULL MUST trigger on_ready and return from_cache == true. */
    lnv_atomic_store_u32(&c.notify_count, 0u, LNV_ORDER_RELEASE);
    rd.uri = "gate://X";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_h, NULL) == LNV_OK);
    printf("  reg_on_ready_after_owner_enqueue: cache_hit notifies=%u\n",
           (unsigned)lnv_atomic_load_u32(&c.notify_count, LNV_ORDER_ACQUIRE));
    LNV_CHECK(lnv_atomic_load_u32(&c.notify_count, LNV_ORDER_ACQUIRE) == 1u);
    LNV_REQUIRE(poll_until_(p, &v, 500));
    LNV_CHECK(v.req_id == id_h && v.status == LNV_IMAGE_STATUS_READY && v.from_cache);
    lnv_image_provider_release(p, v.req_id);

    lnv_image_provider_destroy(p);
    lnv_cond_destroy(&c.cv);
    lnv_mutex_destroy(&c.ext_mu);
    lnv_cond_destroy(&g.cv);
    lnv_mutex_destroy(&g.mu);
    free(g.png);
    lnv_context_destroy(ctx);
}

typedef struct ConcCtx_ {
    LnvMutex mu;
    LnvCondVar cv;
    bool open_low;
    uint32_t entered_low;
    uint32_t entered_high;
    uint32_t cur_running;
    uint32_t max_running;
    uint8_t *png;
    size_t png_len;
} ConcCtx_;

static LnvResult conc_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                             size_t max_source_bytes, const LnvAllocator *allocator,
                             uint8_t **out_bytes, size_t *out_size)
{
    ConcCtx_ *c = (ConcCtx_ *)user;
    bool is_high = (strstr(uri, "high") != NULL);
    LNV_UNUSED(max_source_bytes);
    lnv_mutex_lock(&c->mu);
    c->cur_running++;
    if (c->cur_running > c->max_running) c->max_running = c->cur_running;
    if (is_high) c->entered_high++;
    else c->entered_low++;
    lnv_cond_broadcast(&c->cv);
    while (!is_high && !c->open_low &&
           (cancel_flag == NULL || lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) == 0u)) {
        (void)lnv_cond_wait_timeout(&c->cv, &c->mu, 2 * LNV_NS_PER_MS);
    }
    c->cur_running--;
    lnv_mutex_unlock(&c->mu);
    if (cancel_flag != NULL && lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
        return LNV_ERR_CANCELLED;
    }
    return dup_bytes_(allocator, c->png, c->png_len, out_bytes, out_size);
}

static void test_reg_concurrency_and_unblocked_high(void)
{
    ConcCtx_ c;
    LnvContext *ctx = make_ctx_(0u);
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;
    int64_t deadline;
    int i;

    memset(&c, 0, sizeof(c));
    c.png = make_solid_png_(8u, 8u, 10u, 20u, 30u, 255u, &c.png_len);
    LNV_REQUIRE(c.png != NULL);
    LNV_REQUIRE(lnv_mutex_init(&c.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&c.cv) == LNV_OK);

    pd.worker_count = 4u;
    pd.concurrency = 4u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "cc";
    sd.fetch = conc_fetch_;
    sd.user = &c;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

    rd.priority = LNV_IMAGE_PRIORITY_LOW;
    rd.uri = "cc://low1";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    deadline = lnv_time_now_ns() + 1000 * LNV_NS_PER_MS;
    lnv_mutex_lock(&c.mu);
    while (c.entered_low < 1u && lnv_time_now_ns() < deadline) {
        (void)lnv_cond_wait_timeout(&c.cv, &c.mu, 2 * LNV_NS_PER_MS);
    }
    lnv_mutex_unlock(&c.mu);

    /* With 1 LOW stuck and 3 workers idle, HIGH must arrive promptly (< 500 ms). */
    rd.priority = LNV_IMAGE_PRIORITY_HIGH;
    rd.uri = "cc://high1";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    {
        bool got_high = poll_until_(p, &v, 500);
        printf("  reg_concurrency_and_unblocked_high: got_high=%d\n", got_high ? 1 : 0);
        LNV_CHECK(got_high && v.status == LNV_IMAGE_STATUS_READY);
        if (got_high) lnv_image_provider_release(p, v.req_id);
    }

    lnv_mutex_lock(&c.mu);
    c.open_low = true;
    lnv_cond_broadcast(&c.cv);
    lnv_mutex_unlock(&c.mu);
    (void)poll_until_(p, &v, 1000);
    lnv_image_provider_release(p, v.req_id);

    /* 4 simultaneous arriving LOW requests must reach max_running == 4. */
    lnv_mutex_lock(&c.mu);
    c.open_low = false;
    c.entered_low = 0u;
    c.max_running = 0u;
    lnv_mutex_unlock(&c.mu);
    rd.priority = LNV_IMAGE_PRIORITY_LOW;
    for (i = 0; i < 4; ++i) {
        char uri[32];
        (void)snprintf(uri, sizeof(uri), "cc://b%d", i);
        rd.uri = uri;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    }
    deadline = lnv_time_now_ns() + 500 * LNV_NS_PER_MS;
    lnv_mutex_lock(&c.mu);
    while (c.max_running < 4u && lnv_time_now_ns() < deadline) {
        (void)lnv_cond_wait_timeout(&c.cv, &c.mu, 2 * LNV_NS_PER_MS);
    }
    printf("  reg_concurrency_and_unblocked_high: max_running=%u (expected 4)\n", (unsigned)c.max_running);
    LNV_CHECK(c.max_running == 4u);
    c.open_low = true;
    lnv_cond_broadcast(&c.cv);
    lnv_mutex_unlock(&c.mu);
    for (i = 0; i < 4; ++i) {
        if (poll_until_(p, &v, 1000)) lnv_image_provider_release(p, v.req_id);
    }

    lnv_image_provider_destroy(p);
    lnv_cond_destroy(&c.cv);
    lnv_mutex_destroy(&c.mu);
    free(c.png);
    lnv_context_destroy(ctx);
}

typedef struct RejectExec_ {
    const LnvJobExecutor *inner;
    LnvJobExecutor iface;
    LnvAtomicU32 reject_left;
} RejectExec_;

static LnvResult reject_submit_(void *self, LnvJob *jobs, size_t count)
{
    RejectExec_ *r = (RejectExec_ *)self;
    uint32_t left = lnv_atomic_load_u32(&r->reject_left, LNV_ORDER_ACQUIRE);
    if (left > 0u) {
        lnv_atomic_store_u32(&r->reject_left, left - 1u, LNV_ORDER_RELEASE);
        return LNV_ERR_BUSY;
    }
    return r->inner->submit(r->inner->self, jobs, count);
}

static bool reject_help_(void *self)
{
    RejectExec_ *r = (RejectExec_ *)self;
    return r->inner->help != NULL ? r->inner->help(r->inner->self) : false;
}

static void test_reg_executor_reject_submit(void)
{
    LnvContext *ctx = make_ctx_(0u);
    LnvJobPoolDesc jpd = lnv_job_pool_desc_default();
    LnvJobPool *pool = NULL;
    RejectExec_ re;
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;
    LnvJobExecutor bad_ex;
    LnvResult rr;

    memset(&re, 0, sizeof(re));
    memset(&bad_ex, 0, sizeof(bad_ex));
    bad_ex.size = 0u;
    bad_ex.submit = reject_submit_;
    bad_ex.concurrency = 1u;
    pd.jobs = &bad_ex;
    rr = lnv_image_provider_create(ctx, &pd, &p);
    printf("  reg_executor_reject_submit: bad_ex_size res=%s\n", lnv_result_name(rr));
    LNV_CHECK(rr == LNV_ERR_INVALID_ARGUMENT);
    if (p != NULL) lnv_image_provider_destroy(p);

    jpd.thread_count = 1u;
    LNV_REQUIRE(lnv_job_pool_create(&jpd, &pool) == LNV_OK);
    re.inner = lnv_job_pool_executor(pool);
    re.iface = lnv_job_executor_init();
    re.iface.submit = reject_submit_;
    re.iface.help = reject_help_;
    re.iface.concurrency = re.inner->concurrency;
    re.iface.self = &re;
    lnv_atomic_store_u32(&re.reject_left, 1u, LNV_ORDER_RELEASE);

    pd = lnv_image_provider_desc_default();
    pd.jobs = &re.iface;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "err";
    sd.fetch = dummy_fetch_;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    rd.uri = "err://r1";
    rr = lnv_image_provider_request(p, &rd, &id, NULL);
    printf("  reg_executor_reject_submit: reject_res=%s id=%u\n", lnv_result_name(rr), (unsigned)id);
    LNV_CHECK(rr != LNV_OK && id == 0u);
    if (rr == LNV_OK) {
        (void)poll_until_(p, &v, 200);
    }
    lnv_image_provider_destroy(p);
    lnv_job_pool_destroy(pool);
    lnv_context_destroy(ctx);
}

static void test_reg_oom_no_lost_terminal_results(void)
{
    uint32_t lost = 0u;
    int k;
    size_t png_len = 0u;
    uint8_t *png = make_solid_png_(8u, 8u, 90u, 90u, 90u, 255u, &png_len);
    LnvJobPoolDesc jpd = lnv_job_pool_desc_default();
    LnvJobPool *pool = NULL;
    LNV_REQUIRE(png != NULL);
    jpd.thread_count = 1u;
    LNV_REQUIRE(lnv_job_pool_create(&jpd, &pool) == LNV_OK);
    for (k = 0; k < 60; ++k) {
        LnvTrackingAllocator tr;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProvider *p = NULL;
        OnReadyCtx_ oc;
        LnvImageReqId ids[4];
        bool seen[4] = {false, false, false, false};
        uint32_t accepted = 0u;
        int i;

        memset(&oc, 0, sizeof(oc));
        oc.png = png;
        oc.png_len = png_len;
        lnv_tracking_allocator_init(&tr, NULL);
        cd.allocator = &tr.iface;
        cd.flags = LNV_CONTEXT_PANIC_ON_LEAK;
        if (lnv_context_create(&cd, &ctx) != LNV_OK) {
            lnv_tracking_allocator_destroy(&tr);
            continue;
        }
        pd.jobs = lnv_job_pool_executor(pool);
        pd.concurrency = 1u;
        if (lnv_image_provider_create(ctx, &pd, &p) != LNV_OK) {
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_destroy(&tr);
            continue;
        }
        sd.scheme = "mem";
        sd.fetch = on_ready_fetch_;
        sd.user = &oc;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        lnv_tracking_allocator_fail_after(&tr, (int64_t)k);
        for (i = 0; i < 4; ++i) {
            char uri[32];
            LnvImageReqId id = 0u;
            (void)snprintf(uri, sizeof(uri), "mem://o%d_%d", k, i);
            rd.uri = uri;
            if (lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK && id != 0u) {
                ids[accepted++] = id;
            }
        }
        lnv_tracking_allocator_fail_after(&tr, -1);
        for (i = 0; i < (int)accepted; ++i) {
            LnvImageReadyView v;
            if (poll_until_(p, &v, 500)) {
                uint32_t j;
                for (j = 0u; j < accepted; ++j) {
                    if (ids[j] == v.req_id) seen[j] = true;
                }
                lnv_image_provider_release(p, v.req_id);
            }
        }
        for (i = 0; i < (int)accepted; ++i) {
            if (!seen[i]) lost++;
        }
        lnv_image_provider_destroy(p);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
    }
    lnv_job_pool_destroy(pool);
    printf("  reg_oom_no_lost_terminal_results: lost=%u\n", (unsigned)lost);
    LNV_CHECK(lost == 0u);
    free(png);
}

typedef struct AspectCase_ {
    uint32_t sw, sh, rw, rh, ew, eh;
} AspectCase_;

static LnvResult aspect_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                               size_t max_source_bytes, const LnvAllocator *allocator,
                               uint8_t **out_bytes, size_t *out_size)
{
    const AspectCase_ *ac = (const AspectCase_ *)user;
    size_t len = 0u;
    uint8_t *png = make_solid_png_(ac->sw, ac->sh, 100u, 150u, 200u, 255u, &len);
    LnvResult r;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    if (png == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = dup_bytes_(allocator, png, len, out_bytes, out_size);
    free(png);
    return r;
}

static void test_reg_max_target_dim_aspect_ratio(void)
{
    /* Use scaled-down cases (max_target_dim = 2048 would allocate 64 MiB per 4096x1024 uncompressed PNG;
     * use max_target_dim = 128 with exact 32x ratio to test identical logic fast under ASan/TSan). */
    static const AspectCase_ k_cases[] = {
        {256u, 64u, 0u, 0u, 128u, 32u},
        {64u, 256u, 0u, 0u, 32u, 128u},
        {10u, 500u, 20u, 0u, 3u, 128u},
        {500u, 10u, 0u, 20u, 128u, 3u},
    };
    LnvContext *ctx = make_ctx_(0u);
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProvider *p = NULL;
        LnvImageReqId id = 0u;
        LnvImageReadyView v;
        pd.worker_count = 1u;
        pd.max_target_dim = 128u;
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
        struct AspectCase_ case_copy = k_cases[i];
        sd.scheme = "asp";
        sd.fetch = aspect_fetch_;
        sd.user = &case_copy;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        rd.uri = "asp://x";
        rd.target_width = k_cases[i].rw;
        rd.target_height = k_cases[i].rh;
        rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 2000));
        printf("  reg_aspect[%u]: %ux%u req=%ux%u -> got=%ux%u (exp=%ux%u)\n",
               (unsigned)i, (unsigned)k_cases[i].sw, (unsigned)k_cases[i].sh,
               (unsigned)k_cases[i].rw, (unsigned)k_cases[i].rh,
               (unsigned)v.width, (unsigned)v.height,
               (unsigned)k_cases[i].ew, (unsigned)k_cases[i].eh);
        LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == k_cases[i].ew && v.height == k_cases[i].eh);
        lnv_image_provider_release(p, v.req_id);
        lnv_image_provider_destroy(p);
    }
    lnv_context_destroy(ctx);
}

static void test_reg_decision_b_no_ctx_pool_borrow(void)
{
    LnvJobPoolDesc jpd = lnv_job_pool_desc_default();
    LnvJobPool *ctx_pool = NULL;
    ExecSpy_ spy;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageReqId id = 0u;
    LnvImageReadyView v;

    memset(&spy, 0, sizeof(spy));
    spy.png = make_solid_png_(8u, 8u, 12u, 34u, 56u, 255u, &spy.png_len);
    LNV_REQUIRE(spy.png != NULL);
    jpd.thread_count = 1u;
    LNV_REQUIRE(lnv_job_pool_create(&jpd, &ctx_pool) == LNV_OK);
    spy.inner = lnv_job_pool_executor(ctx_pool);
    spy.iface = lnv_job_executor_init();
    spy.iface.submit = spy_submit_;
    spy.iface.help = spy_help_;
    spy.iface.concurrency = spy.inner->concurrency;
    spy.iface.self = &spy;
    cd.jobs = &spy.iface;
    cd.flags = LNV_CONTEXT_TRACK_ALLOCATIONS | LNV_CONTEXT_PANIC_ON_LEAK | LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    pd.jobs = NULL; /* Decision B: must NOT borrow lnv_context_jobs(ctx)! */
    pd.worker_count = 1u;
    LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
    sd.scheme = "mem";
    sd.fetch = spy_fetch_;
    sd.user = &spy;
    LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
    rd.uri = "mem://own";
    LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
    LNV_REQUIRE(poll_until_(p, &v, 1000));
    LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY);
    printf("  reg_decision_b: ctx_pool_submits=%u (expected 0)\n",
           (unsigned)lnv_atomic_load_u32(&spy.submits, LNV_ORDER_ACQUIRE));
    LNV_CHECK(lnv_atomic_load_u32(&spy.submits, LNV_ORDER_ACQUIRE) == 0u);
    LNV_CHECK(lnv_atomic_load_u64(&spy.worker_tid, LNV_ORDER_ACQUIRE) != lnv_thread_current_id());
    lnv_image_provider_release(p, v.req_id);
    lnv_image_provider_destroy(p);
    lnv_context_destroy(ctx);
    lnv_job_pool_destroy(ctx_pool);
    free(spy.png);
}

typedef struct RefImg_ {
    uint32_t sw, sh;
    uint8_t *rgba;
    uint8_t *png;
    size_t png_len;
} RefImg_;

static LnvResult ref_img_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                                size_t max_source_bytes, const LnvAllocator *allocator,
                                uint8_t **out_bytes, size_t *out_size)
{
    RefImg_ *ri = (RefImg_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    return dup_bytes_(allocator, ri->png, ri->png_len, out_bytes, out_size);
}

static uint32_t ref_area_max_diff_(const uint8_t *src, uint32_t sw, uint32_t sh,
                                   const uint8_t *got, uint32_t dw, uint32_t dh)
{
    uint32_t dy, dx, max_diff = 0u;
    for (dy = 0u; dy < dh; ++dy) {
        double y0 = ((double)dy * (double)sh) / (double)dh;
        double y1 = ((double)(dy + 1u) * (double)sh) / (double)dh;
        uint32_t sy0 = (uint32_t)y0;
        uint32_t sy1 = (uint32_t)y1;
        if (sy1 >= sh) sy1 = sh - 1u;
        for (dx = 0u; dx < dw; ++dx) {
            double x0 = ((double)dx * (double)sw) / (double)dw;
            double x1 = ((double)(dx + 1u) * (double)sw) / (double)dw;
            uint32_t sx0 = (uint32_t)x0;
            uint32_t sx1 = (uint32_t)x1;
            double acc[4] = {0.0, 0.0, 0.0, 0.0}, wsum = 0.0;
            uint32_t sy, sx, c;
            if (sx1 >= sw) sx1 = sw - 1u;
            for (sy = sy0; sy <= sy1; ++sy) {
                double wy0 = y0 > (double)sy ? y0 : (double)sy;
                double wy1 = y1 < (double)(sy + 1u) ? y1 : (double)(sy + 1u);
                double wy = wy1 - wy0;
                if (wy <= 0.0) continue;
                for (sx = sx0; sx <= sx1; ++sx) {
                    double wx0 = x0 > (double)sx ? x0 : (double)sx;
                    double wx1 = x1 < (double)(sx + 1u) ? x1 : (double)(sx + 1u);
                    double wx = wx1 - wx0;
                    double w;
                    const uint8_t *sp;
                    if (wx <= 0.0) continue;
                    w = wx * wy;
                    sp = src + ((size_t)sy * (size_t)sw + (size_t)sx) * 4u;
                    for (c = 0u; c < 4u; ++c) acc[c] += (double)sp[c] * w;
                    wsum += w;
                }
            }
            for (c = 0u; c < 4u; ++c) {
                int ev = (int)(acc[c] / wsum + 0.5);
                int gv = (int)got[((size_t)dy * (size_t)dw + (size_t)dx) * 4u + c];
                uint32_t d = (uint32_t)(ev > gv ? ev - gv : gv - ev);
                if (d > max_diff) max_diff = d;
            }
        }
    }
    return max_diff;
}

static void test_reg_area_avg_downscale_accuracy(void)
{
    static const struct { uint32_t sw, sh, dw, dh; } k_cases[] = {
        {255u, 255u, 64u, 64u},
        {512u, 512u, 257u, 257u},
        {1000u, 1000u, 256u, 256u},
        {7u, 7u, 1u, 1u},
        {1u, 4000u, 1u, 64u},
    };
    LnvContext *ctx = make_ctx_(0u);
    uint32_t i;
    for (i = 0u; i < 5u; ++i) {
        RefImg_ ri;
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProvider *p = NULL;
        LnvImageReqId id = 0u;
        LnvImageReadyView v;
        uint32_t y, x, diff;
        ri.sw = k_cases[i].sw;
        ri.sh = k_cases[i].sh;
        ri.rgba = (uint8_t *)malloc((size_t)ri.sw * (size_t)ri.sh * 4u);
        LNV_REQUIRE(ri.rgba != NULL);
        for (y = 0u; y < ri.sh; ++y) {
            for (x = 0u; x < ri.sw; ++x) {
                uint8_t *px = ri.rgba + ((size_t)y * (size_t)ri.sw + (size_t)x) * 4u;
                px[0] = (uint8_t)((x * 37u + y * 13u) & 255u);
                px[1] = (uint8_t)((x == ri.sw - 1u || y == ri.sh - 1u) ? 255u : ((y * 53u) & 255u));
                px[2] = (uint8_t)(((x ^ y) * 19u) & 255u);
                px[3] = 255u;
            }
        }
        ri.png = encode_png_rgba_(ri.sw, ri.sh, ri.rgba, &ri.png_len);
        LNV_REQUIRE(ri.png != NULL);
        pd.worker_count = 1u;
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
        sd.scheme = "ref";
        sd.fetch = ref_img_fetch_;
        sd.user = &ri;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        rd.uri = "ref://img";
        rd.target_width = k_cases[i].dw;
        rd.target_height = k_cases[i].dh;
        rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 5000));
        LNV_REQUIRE(v.status == LNV_IMAGE_STATUS_READY && v.width == k_cases[i].dw && v.height == k_cases[i].dh);
        diff = ref_area_max_diff_(ri.rgba, ri.sw, ri.sh, v.rgba_pixels, v.width, v.height);
        printf("  reg_area_avg[%u]: %ux%u->%ux%u max_diff=%u/255\n",
               (unsigned)i, (unsigned)ri.sw, (unsigned)ri.sh, (unsigned)v.width, (unsigned)v.height, (unsigned)diff);
        LNV_CHECK(diff <= 2u);
        lnv_image_provider_release(p, v.req_id);
        lnv_image_provider_destroy(p);
        free(ri.png);
        free(ri.rgba);
    }
    lnv_context_destroy(ctx);
}

typedef struct PeakAllocCtx_ {
    LnvImageProvider *p;
    LnvAtomicU64 peak_active_decode;
    LnvAtomicU32 calls;
    LnvResult fail_err;
    uint8_t *png;
    size_t png_len;
} PeakAllocCtx_;

static LnvResult peak_obs_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                                 size_t max_source_bytes, const LnvAllocator *allocator,
                                 uint8_t **out_bytes, size_t *out_size)
{
    PeakAllocCtx_ *c = (PeakAllocCtx_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    (void)lnv_atomic_fetch_add_u32(&c->calls, 1u, LNV_ORDER_RELEASE);
    if (c->fail_err != LNV_OK) return c->fail_err;
    return dup_bytes_(allocator, c->png, c->png_len, out_bytes, out_size);
}

typedef struct LiveDecPeak_ {
    LnvMutex mu;
    size_t cur;
    size_t peak;
    uint8_t *png;
    size_t png_len;
} LiveDecPeak_;

static void *ldp_alloc_(void *user, size_t size, size_t align)
{
    LiveDecPeak_ *s = (LiveDecPeak_ *)user;
    if (size == 128u * 128u * 4u) {
        lnv_mutex_lock(&s->mu);
        s->cur += size;
        if (s->cur > s->peak) s->peak = s->cur;
        lnv_mutex_unlock(&s->mu);
    }
    return lnv_default_allocator()->alloc(lnv_default_allocator()->user, size, align);
}

static void *ldp_realloc_(void *user, void *ptr, size_t old_sz, size_t new_sz, size_t align)
{
    LNV_UNUSED(user);
    return lnv_default_allocator()->realloc(lnv_default_allocator()->user, ptr, old_sz, new_sz, align);
}

static void ldp_free_(void *user, void *ptr, size_t size, size_t align)
{
    LiveDecPeak_ *s = (LiveDecPeak_ *)user;
    if (size == 128u * 128u * 4u && ptr != NULL) {
        lnv_mutex_lock(&s->mu);
        if (s->cur >= size) s->cur -= size;
        lnv_mutex_unlock(&s->mu);
    }
    lnv_default_allocator()->free(lnv_default_allocator()->user, ptr, size, align);
}

static LnvResult ldp_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                            size_t max_source_bytes, const LnvAllocator *allocator,
                            uint8_t **out_bytes, size_t *out_size)
{
    LiveDecPeak_ *s = (LiveDecPeak_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    return dup_bytes_(allocator, s->png, s->png_len, out_bytes, out_size);
}

static LnvResult fail_gate_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                                  size_t max_source_bytes, const LnvAllocator *allocator,
                                  uint8_t **out_bytes, size_t *out_size)
{
    GateCtx_ *g = (GateCtx_ *)user;
    LNV_UNUSED(uri);
    LNV_UNUSED(max_source_bytes);
    LNV_UNUSED(allocator);
    *out_bytes = NULL;
    *out_size = 0u;
    (void)lnv_atomic_fetch_add_u32(&g->fetch_count, 1u, LNV_ORDER_RELEASE);
    lnv_mutex_lock(&g->mu);
    g->entered = true;
    lnv_cond_broadcast(&g->cv);
    while (!g->open && (cancel_flag == NULL || lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) == 0u)) {
        (void)lnv_cond_wait_timeout(&g->cv, &g->mu, 2 * LNV_NS_PER_MS);
    }
    lnv_mutex_unlock(&g->mu);
    return LNV_ERR_NOT_FOUND;
}

static void test_reg_coverage_and_priority_recompute(void)
{
    /* 1. cover center crop on asymmetric 3-band image (red left, green center, blue right) + contain ratio. */
    {
        uint8_t bands[12u * 4u * 4u];
        uint32_t y, x;
        RefImg_ ri;
        LnvContext *ctx = make_ctx_(0u);
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProvider *p = NULL;
        LnvImageReqId id = 0u;
        LnvImageReadyView v;
        for (y = 0u; y < 4u; ++y) {
            for (x = 0u; x < 12u; ++x) {
                uint8_t *px = bands + (y * 12u + x) * 4u;
                px[0] = (x < 4u) ? 255u : 0u;
                px[1] = (x >= 4u && x < 8u) ? 255u : 0u;
                px[2] = (x >= 8u) ? 255u : 0u;
                px[3] = 255u;
            }
        }
        ri.sw = 12u; ri.sh = 4u; ri.rgba = bands;
        ri.png = encode_png_rgba_(12u, 4u, bands, &ri.png_len);
        LNV_REQUIRE(ri.png != NULL);
        pd.worker_count = 1u;
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
        sd.scheme = "ref"; sd.fetch = ref_img_fetch_; sd.user = &ri;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        rd.uri = "ref://bands";
        rd.target_width = 4u; rd.target_height = 4u; rd.fit_mode = 1u;
        rd.flags = LNV_IMAGE_REQUEST_EXACT_SIZE;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 4u && v.height == 4u);
        LNV_CHECK(v.rgba_pixels[0] == 0u && v.rgba_pixels[1] == 255u && v.rgba_pixels[2] == 0u);
        lnv_image_provider_release(p, v.req_id);

        rd.target_width = 6u; rd.target_height = 6u; rd.fit_mode = 0u;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(v.status == LNV_IMAGE_STATUS_READY && v.width == 6u && v.height == 2u);
        lnv_image_provider_release(p, v.req_id);
        lnv_image_provider_destroy(p);
        free(ri.png);
        lnv_context_destroy(ctx);
    }

    /* 2. LRU eviction actually re-fetches; clear_cache clears failure cache; invalidated inflight failure not cached. */
    {
        PeakAllocCtx_ c;
        GateCtx_ g;
        LnvContext *ctx = make_ctx_(0u);
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProvider *p = NULL;
        LnvImageReqId id = 0u, id_hi = 0u, id_lo = 0u;
        LnvImageReadyView v;
        LnvImageProviderStats st;
        memset(&c, 0, sizeof(c));
        memset(&g, 0, sizeof(g));
        c.png = make_solid_png_(16u, 16u, 1u, 2u, 3u, 255u, &c.png_len);
        g.png = c.png; g.png_len = c.png_len;
        LNV_REQUIRE(c.png != NULL);
        LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
        LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);

        pd.worker_count = 1u;
        pd.concurrency = 1u;
        pd.cache_budget_bytes = 16u * 16u * 4u; /* fits 1 image */
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
        sd.scheme = "p"; sd.fetch = peak_obs_fetch_; sd.user = &c;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);

        rd.uri = "p://a";
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        lnv_image_provider_release(p, v.req_id);
        rd.uri = "p://b";
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        lnv_image_provider_release(p, v.req_id);
        st = lnv_image_provider_stats_init();
        LNV_REQUIRE(lnv_image_provider_get_stats(p, &st) == LNV_OK);
        LNV_CHECK(st.evicted_count >= 1u);
        lnv_atomic_store_u32(&c.calls, 0u, LNV_ORDER_RELEASE);
        rd.uri = "p://a";
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        lnv_image_provider_release(p, v.req_id);
        LNV_CHECK(lnv_atomic_load_u32(&c.calls, LNV_ORDER_ACQUIRE) == 1u);

        /* clear_cache clears failure cache. */
        c.fail_err = LNV_ERR_NOT_FOUND;
        lnv_atomic_store_u32(&c.calls, 0u, LNV_ORDER_RELEASE);
        rd.uri = "p://miss";
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(v.status == LNV_IMAGE_STATUS_FAILED);
        lnv_image_provider_clear_cache(p);
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(lnv_atomic_load_u32(&c.calls, LNV_ORDER_ACQUIRE) == 2u);

        /* destroy cancels & waits for inflight job; invalidated inflight failure not cached. */
        lnv_image_provider_destroy(p);
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
        sd.scheme = "gate"; sd.fetch = gate_fetch_; sd.user = &g;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        rd.uri = "gate://G"; rd.priority = LNV_IMAGE_PRIORITY_HIGH;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        gate_wait_entered_(&g);
        /* Shared queued job priority recompute: LOW + HIGH -> cancel HIGH -> drops back below NORMAL. */
        rd.uri = "gate://S"; rd.priority = LNV_IMAGE_PRIORITY_LOW;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_lo, NULL) == LNV_OK);
        rd.priority = LNV_IMAGE_PRIORITY_HIGH;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id_hi, NULL) == LNV_OK);
        lnv_image_provider_cancel(p, id_hi);
        rd.uri = "gate://N"; rd.priority = LNV_IMAGE_PRIORITY_NORMAL;
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        g.order_len = 0u; g.order[0] = '\0';
        gate_open_(&g);
        {
            int k;
            for (k = 0; k < 4; ++k) {
                LNV_REQUIRE(poll_until_(p, &v, 1000));
                lnv_image_provider_release(p, v.req_id);
            }
        }
        printf("  reg_priority_recompute: order='%s' (expected 'NS')\n", g.order);
        LNV_CHECK(strcmp(g.order, "NS") == 0);

        /* destroy cancels & waits for inflight job. */
        g.open = false; g.entered = false;
        lnv_atomic_store_u32(&g.cancel_seen, 0u, LNV_ORDER_RELEASE);
        rd.uri = "gate://inflight_destroy";
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        gate_wait_entered_(&g);
        lnv_image_provider_destroy(p);
        LNV_CHECK(lnv_atomic_load_u32(&g.cancel_seen, LNV_ORDER_ACQUIRE) == 1u);

        lnv_cond_destroy(&g.cv);
        lnv_mutex_destroy(&g.mu);
        free(c.png);
        lnv_context_destroy(ctx);
    }

    /* 3. Invalidated in-flight failure must NOT enter failure cache. */
    {
        GateCtx_ g;
        LnvContext *ctx = make_ctx_(0u);
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProvider *p = NULL;
        LnvImageReqId id = 0u;
        LnvImageReadyView v, imm;
        memset(&g, 0, sizeof(g));
        g.png = NULL;
        LNV_REQUIRE(lnv_mutex_init(&g.mu) == LNV_OK);
        LNV_REQUIRE(lnv_cond_init(&g.cv) == LNV_OK);
        pd.worker_count = 1u;
        pd.concurrency = 1u;
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
        sd.scheme = "invf";
        sd.fetch = fail_gate_fetch_;
        sd.user = &g;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        rd.uri = "invf://fail";
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        gate_wait_entered_(&g);
        lnv_image_provider_invalidate(p, "invf://fail");
        gate_open_(&g);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(v.status == LNV_IMAGE_STATUS_FAILED && v.error == LNV_ERR_NOT_FOUND);
        imm = lnv_image_ready_view_init();
        LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, &imm) == LNV_OK);
        LNV_CHECK(imm.status == LNV_IMAGE_STATUS_PENDING);
        LNV_REQUIRE(poll_until_(p, &v, 1000));
        LNV_CHECK(lnv_atomic_load_u32(&g.fetch_count, LNV_ORDER_ACQUIRE) == 2u);
        lnv_image_provider_destroy(p);
        lnv_cond_destroy(&g.cv);
        lnv_mutex_destroy(&g.mu);
        lnv_context_destroy(ctx);
    }

    /* 4. Peak concurrent decode bytes enforced inside allocator (no polling race). */
    {
        LiveDecPeak_ ldp;
        LnvAllocator la;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvImageProviderDesc pd = lnv_image_provider_desc_default();
        LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
        LnvImageRequestDesc rd = lnv_image_request_desc_default();
        LnvImageProvider *p = NULL;
        LnvImageReqId id = 0u;
        LnvImageReadyView v;
        int i;
        memset(&ldp, 0, sizeof(ldp));
        ldp.png = make_solid_png_(128u, 128u, 10u, 20u, 30u, 255u, &ldp.png_len);
        LNV_REQUIRE(ldp.png != NULL);
        LNV_REQUIRE(lnv_mutex_init(&ldp.mu) == LNV_OK);
        la.size = (uint32_t)sizeof(la);
        la.alloc = ldp_alloc_;
        la.realloc = ldp_realloc_;
        la.free = ldp_free_;
        la.user = &ldp;
        cd.allocator = &la;
        cd.flags = 0u; /* observe exact lnv_image_decode pixel buffer size without tracking header */
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        pd.worker_count = 4u;
        pd.concurrency = 4u;
        pd.max_decode_bytes = 80000u; /* fits only 1x 128x128 RGBA8 (65536 B) decode at a time */
        LNV_REQUIRE(lnv_image_provider_create(ctx, &pd, &p) == LNV_OK);
        sd.scheme = "ldp";
        sd.fetch = ldp_fetch_;
        sd.user = &ldp;
        LNV_REQUIRE(lnv_image_provider_register_scheme(p, &sd) == LNV_OK);
        for (i = 0; i < 6; ++i) {
            char uri[32];
            (void)snprintf(uri, sizeof(uri), "ldp://%d", i);
            rd.uri = uri;
            rd.target_width = 16u;
            rd.target_height = 16u;
            LNV_REQUIRE(lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK);
        }
        for (i = 0; i < 6; ++i) {
            LNV_REQUIRE(poll_until_(p, &v, 2000));
            lnv_image_provider_release(p, v.req_id);
        }
        lnv_image_provider_destroy(p);
        printf("  reg_decode_peak_alloc: peak=%zu (limit=80000)\n", ldp.peak);
        LNV_CHECK(ldp.peak == 65536u);
        lnv_mutex_destroy(&ldp.mu);
        free(ldp.png);
        lnv_context_destroy(ctx);
    }
}

LNV_TEST_SUITE(image_provider) = {
    {"image_provider.layout_and_desc_compat", test_layout_and_desc_compat},
    {"image_provider.scheme_and_uri_bounds", test_scheme_and_uri_bounds},
    {"image_provider.fetch_file_sandbox", test_fetch_file_sandbox},
    {"image_provider.on_ready_and_deadlock", test_on_ready_and_deadlock},
    {"image_provider.executor_and_lazy_pool", test_executor_and_lazy_pool},
    {"image_provider.dedup_and_exact_results", test_dedup_and_exact_results},
    {"image_provider.priority_lifo_and_eviction", test_priority_lifo_and_eviction},
    {"image_provider.cancel_queued_and_inflight", test_cancel_queued_and_inflight},
    {"image_provider.max_decode_bytes_gate", test_max_decode_bytes_gate},
    {"image_provider.premult_scale_and_bucketing", test_premult_scale_and_bucketing},
    {"image_provider.failure_cache_allowlist", test_failure_cache_allowlist},
    {"image_provider.invalidate_and_clear_cache", test_invalidate_and_clear_cache},
    {"image_provider.limits_and_zero_leak", test_limits_and_zero_leak},
    {"image_provider.reg_fetch_file_tracking_alloc", test_reg_fetch_file_tracking_alloc},
    {"image_provider.reg_re_request_after_cancel", test_reg_re_request_after_cancel},
    {"image_provider.reg_on_ready_after_owner_enqueue", test_reg_on_ready_after_owner_enqueue},
    {"image_provider.reg_concurrency_and_unblocked_high", test_reg_concurrency_and_unblocked_high},
    {"image_provider.reg_executor_reject_submit", test_reg_executor_reject_submit},
    {"image_provider.reg_oom_no_lost_terminal_results", test_reg_oom_no_lost_terminal_results},
    {"image_provider.reg_max_target_dim_aspect_ratio", test_reg_max_target_dim_aspect_ratio},
    {"image_provider.reg_decision_b_no_ctx_pool_borrow", test_reg_decision_b_no_ctx_pool_borrow},
    {"image_provider.reg_area_avg_downscale_accuracy", test_reg_area_avg_downscale_accuracy},
    {"image_provider.reg_coverage_and_priority_recompute", test_reg_coverage_and_priority_recompute},
};
LNV_TEST_SUITE_COUNT(image_provider);
