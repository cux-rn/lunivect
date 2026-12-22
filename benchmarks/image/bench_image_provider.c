/*
 * Lunivect Image - async image provider benchmark (T5-OPUS-I, RFC-0034).
 * Generates valid baseline 1024x1024 YCbCr 4:4:4 JPEG images in memory and decodes/resizes
 * N distinct URIs (default 1000) to 256x256, reporting total wall time and max poll_ready time.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/image_provider.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BENCH_VARIANTS 16u

typedef struct Buf_ {
    uint8_t *data;
    size_t len;
    size_t cap;
    uint32_t bit_buf;
    int bit_cnt;
} Buf_;

static void buf_put_(Buf_ *b, uint8_t v)
{
    if (b->len >= b->cap) {
        size_t ncap = b->cap == 0u ? 4096u : b->cap * 2u;
        uint8_t *nd = (uint8_t *)realloc(b->data, ncap);
        if (nd == NULL) abort();
        b->data = nd;
        b->cap = ncap;
    }
    b->data[b->len++] = v;
}

static void buf_put_stuffed_(Buf_ *b, uint8_t v)
{
    buf_put_(b, v);
    if (v == 0xFFu) buf_put_(b, 0x00u);
}

static void buf_bits_(Buf_ *b, uint32_t code, int n)
{
    b->bit_buf = (b->bit_buf << n) | (code & ((1u << n) - 1u));
    b->bit_cnt += n;
    while (b->bit_cnt >= 8) {
        b->bit_cnt -= 8;
        buf_put_stuffed_(b, (uint8_t)((b->bit_buf >> b->bit_cnt) & 0xFFu));
    }
}

static void buf_flush_bits_(Buf_ *b)
{
    if (b->bit_cnt > 0) {
        int pad = 8 - b->bit_cnt;
        buf_bits_(b, (1u << pad) - 1u, pad);
    }
}

/* Standard ITU-T T.81 Annex K DC Huffman encoding (category 0..11). */
static void encode_dc_(Buf_ *b, int diff, bool is_chroma)
{
    static const uint16_t lum_code[12] = {0x00, 0x02, 0x03, 0x04, 0x05, 0x06, 0x0E, 0x1E, 0x3E, 0x7E, 0xFE, 0x1FE};
    static const uint8_t lum_len[12] = {2, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9};
    static const uint16_t chr_code[12] = {0x00, 0x01, 0x02, 0x06, 0x0E, 0x1E, 0x3E, 0x7E, 0xFE, 0x1FE, 0x3FE, 0x7FE};
    static const uint8_t chr_len[12] = {2, 2, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    int mag = diff < 0 ? -diff : diff;
    int cat = 0;
    int tmp = mag;
    while (tmp > 0) {
        cat++;
        tmp >>= 1;
    }
    if (is_chroma) buf_bits_(b, chr_code[cat], chr_len[cat]);
    else buf_bits_(b, lum_code[cat], lum_len[cat]);
    if (cat > 0) {
        uint32_t bits = diff < 0 ? (uint32_t)(diff + (1 << cat) - 1) : (uint32_t)diff;
        buf_bits_(b, bits, cat);
    }
}

/* EOB for AC (symbol 0x00). */
static void encode_ac_eob_(Buf_ *b, bool is_chroma)
{
    if (is_chroma) buf_bits_(b, 0x00u, 2); /* Annex K Table K.6: 00 */
    else buf_bits_(b, 0x0Au, 4);           /* Annex K Table K.5: 1010 */
}

static uint8_t *make_jpeg_1024_(uint32_t seed, size_t *out_len)
{
    static const uint8_t dqt_hdr[] = {0xFF, 0xDB, 0x00, 0x43, 0x00};
    static const uint8_t sof0[] = {
        0xFF, 0xC0, 0x00, 0x11, 0x08, 0x04, 0x00, 0x04, 0x00, 0x03,
        0x01, 0x11, 0x00, 0x02, 0x11, 0x00, 0x03, 0x11, 0x00
    };
    static const uint8_t dht_dc_l[] = {
        0xFF, 0xC4, 0x00, 0x1F, 0x00,
        0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
    };
    static const uint8_t dht_dc_c[] = {
        0xFF, 0xC4, 0x00, 0x1F, 0x01,
        0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11
    };
    static const uint8_t dht_ac_l[] = {
        0xFF, 0xC4, 0x00, 0x17, 0x10,
        0, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x01, 0x02, 0x03, 0x00
    };
    static const uint8_t dht_ac_c[] = {
        0xFF, 0xC4, 0x00, 0x14, 0x11,
        0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x00
    };
    static const uint8_t sos[] = {
        0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00
    };
    Buf_ b;
    uint32_t i, my, mx;
    int prev_y = 0, prev_cb = 0, prev_cr = 0;
    memset(&b, 0, sizeof(b));
    buf_put_(&b, 0xFFu);
    buf_put_(&b, 0xD8u);
    for (i = 0u; i < sizeof(dqt_hdr); ++i) buf_put_(&b, dqt_hdr[i]);
    for (i = 0u; i < 64u; ++i) buf_put_(&b, 16u);
    for (i = 0u; i < sizeof(sof0); ++i) buf_put_(&b, sof0[i]);
    for (i = 0u; i < sizeof(dht_dc_l); ++i) buf_put_(&b, dht_dc_l[i]);
    for (i = 0u; i < sizeof(dht_dc_c); ++i) buf_put_(&b, dht_dc_c[i]);
    for (i = 0u; i < sizeof(dht_ac_l); ++i) buf_put_(&b, dht_ac_l[i]);
    for (i = 0u; i < sizeof(dht_ac_c); ++i) buf_put_(&b, dht_ac_c[i]);
    for (i = 0u; i < sizeof(sos); ++i) buf_put_(&b, sos[i]);

    /* 1024x1024 = 128 x 128 8x8 MCUs. */
    for (my = 0u; my < 128u; ++my) {
        for (mx = 0u; mx < 128u; ++mx) {
            int yv = (int)(((mx + my + seed * 3u) & 31u) - 16);
            int cb = (int)(((mx * 2u + seed * 5u) & 15u) - 8);
            int cr = (int)(((my * 2u + seed * 7u) & 15u) - 8);
            encode_dc_(&b, yv - prev_y, false);
            encode_ac_eob_(&b, false);
            prev_y = yv;
            encode_dc_(&b, cb - prev_cb, true);
            encode_ac_eob_(&b, true);
            prev_cb = cb;
            encode_dc_(&b, cr - prev_cr, true);
            encode_ac_eob_(&b, true);
            prev_cr = cr;
        }
    }
    buf_flush_bits_(&b);
    buf_put_(&b, 0xFFu);
    buf_put_(&b, 0xD9u);
    *out_len = b.len;
    return b.data;
}

typedef struct BenchStore_ {
    uint8_t *blobs[BENCH_VARIANTS];
    size_t lens[BENCH_VARIANTS];
} BenchStore_;

static LnvResult bench_fetch_(void *user, const char *uri, const LnvAtomicU32 *cancel_flag,
                              size_t max_source_bytes, const LnvAllocator *allocator,
                              uint8_t **out_bytes, size_t *out_size)
{
    BenchStore_ *s = (BenchStore_ *)user;
    unsigned idx = 0u;
    uint8_t *copy;
    LNV_UNUSED(cancel_flag);
    LNV_UNUSED(max_source_bytes);
    if (sscanf(uri, "bench://%u", &idx) != 1) return LNV_ERR_NOT_FOUND;
    idx %= BENCH_VARIANTS;
    copy = (uint8_t *)lnv_alloc(allocator, s->lens[idx], 1u);
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(copy, s->blobs[idx], s->lens[idx]);
    *out_bytes = copy;
    *out_size = s->lens[idx];
    return LNV_OK;
}

int main(int argc, char **argv)
{
    uint32_t count = 1000u;
    uint32_t target = 256u;
    uint32_t workers = 0u;
    int i;
    BenchStore_ store;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvImageInfo info;
    LnvImageProviderDesc pd = lnv_image_provider_desc_default();
    LnvImageSchemeDesc sd = lnv_image_scheme_desc_default();
    LnvImageProvider *p = NULL;
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    LnvImageReadyView v;
    LnvImageProviderStats st = lnv_image_provider_stats_init();
    uint32_t sent = 0u, done = 0u, failed = 0u;
    int64_t t0, t1, max_poll_ns = 0;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--count") == 0 && i + 1 < argc) count = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) target = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--workers") == 0 && i + 1 < argc) workers = (uint32_t)strtoul(argv[++i], NULL, 10);
    }

    memset(&store, 0, sizeof(store));
    for (i = 0; i < (int)BENCH_VARIANTS; ++i) {
        store.blobs[i] = make_jpeg_1024_((uint32_t)i, &store.lens[i]);
    }
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_image_info(ctx, store.blobs[0], store.lens[0], &info) != LNV_OK ||
        info.format != LNV_IMAGE_FORMAT_JPEG || info.width != 1024u || info.height != 1024u) {
        fprintf(stderr, "bench-image-provider: generated JPEG check failed (%ux%u fmt=%u)\n",
                (unsigned)info.width, (unsigned)info.height, (unsigned)info.format);
        lnv_context_destroy(ctx);
        for (i = 0; i < (int)BENCH_VARIANTS; ++i) free(store.blobs[i]);
        return 2;
    }

    pd.worker_count = workers;
    pd.max_queued_requests = count <= 4096u ? (count > 512u ? count : 512u) : 4096u;
    pd.cache_budget_bytes = 64u * 1024u * 1024u;
    if (lnv_image_provider_create(ctx, &pd, &p) != LNV_OK) return 3;
    sd.scheme = "bench";
    sd.fetch = bench_fetch_;
    sd.user = &store;
    if (lnv_image_provider_register_scheme(p, &sd) != LNV_OK) return 4;

    t0 = lnv_time_now_ns();
    while (done < count) {
        while (sent < count && (sent - done) < pd.max_queued_requests) {
            char uri[64];
            LnvImageReqId id = 0u;
            (void)snprintf(uri, sizeof(uri), "bench://%u", (unsigned)sent);
            rd.uri = uri;
            rd.target_width = target;
            rd.target_height = target;
            rd.priority = LNV_IMAGE_PRIORITY_NORMAL;
            if (lnv_image_provider_request(p, &rd, &id, NULL) == LNV_OK) {
                sent++;
            } else {
                break;
            }
        }
        {
            int64_t pt0 = lnv_time_now_ns();
            v = lnv_image_ready_view_init();
            while (lnv_image_provider_poll_ready(p, &v)) {
                int64_t pdt = lnv_time_now_ns() - pt0;
                if (pdt > max_poll_ns) max_poll_ns = pdt;
                if (v.status == LNV_IMAGE_STATUS_READY) {
                    lnv_image_provider_release(p, v.req_id);
                } else {
                    failed++;
                }
                done++;
                pt0 = lnv_time_now_ns();
                v = lnv_image_ready_view_init();
            }
            {
                int64_t pdt = lnv_time_now_ns() - pt0;
                if (pdt > max_poll_ns) max_poll_ns = pdt;
            }
        }
        if (done < count) lnv_sleep_ns(200u * 1000u);
    }
    t1 = lnv_time_now_ns();
    (void)lnv_image_provider_get_stats(p, &st);

    {
        double total_ms = (double)(t1 - t0) / 1e6;
        double rate = total_ms > 0.0 ? ((double)count * 1000.0) / total_ms : 0.0;
        double max_poll_us = (double)max_poll_ns / 1e3;
        printf("bench-image-provider: %ux 1024x1024 JPEG -> %ux%u (jpeg=%zu B)\n",
               (unsigned)count, (unsigned)target, (unsigned)target, store.lens[0]);
        printf("  total_ms=%.2f images_per_sec=%.2f max_poll_ready_us=%.2f\n",
               total_ms, rate, max_poll_us);
        printf("  completed=%llu failed=%llu cache_misses=%llu evicted=%llu\n",
               (unsigned long long)st.completed_count,
               (unsigned long long)failed,
               (unsigned long long)st.cache_misses,
               (unsigned long long)st.evicted_count);
    }

    lnv_image_provider_destroy(p);
    lnv_context_destroy(ctx);
    for (i = 0; i < (int)BENCH_VARIANTS; ++i) free(store.blobs[i]);
    return failed == 0u ? 0 : 5;
}
