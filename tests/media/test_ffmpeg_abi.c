/*
 * Tests: Media optional runtime-dlopen FFmpeg ABI verification (T4S-TEST-01, ADR-0008 §5).
 * SPDX-License-Identifier: MIT
 *
 * Covers 59/57, 61/59, and mismatched-major rejection. Compiled directly alongside
 * src/media/media_video_ffmpeg.c with LNV_MEDIA_HAS_FFMPEG=1 (linking only Lunivect::Core
 * + libdl on Linux; never links any FFmpeg library) against isolated per-ABI mock libraries.
 */
#include "media_internal.h"
#include "lunivect/core/overflow.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef LNV_TEST_EXPECT_AVCODEC_MAJOR
#  error "LNV_TEST_EXPECT_AVCODEC_MAJOR must be defined"
#endif
#ifndef LNV_TEST_EXPECT_AVUTIL_MAJOR
#  error "LNV_TEST_EXPECT_AVUTIL_MAJOR must be defined"
#endif

static int g_failures_ = 0;

#define ABI_CHECK(cond)                                                                         \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            fprintf(stderr, "media.ffmpeg_abi FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            g_failures_++;                                                                      \
        }                                                                                       \
    } while (0)

/* ---- Minimal internal helpers required by src/media/media_video_ffmpeg.c -------------------- */

bool lnv_mr_read_exact_at_(LnvMediaReader_ *r, int64_t offset, void *out_buf, size_t bytes)
{
    if (r == NULL || r->mem_data == NULL || out_buf == NULL) return false;
    if (offset < 0 || (uint64_t)offset > (uint64_t)r->mem_size || bytes > r->mem_size - (size_t)offset) return false;
    memcpy(out_buf, r->mem_data + (size_t)offset, bytes);
    return true;
}

LnvMediaVideoFrame *lnv_media_video_frame_alloc_cpu_(const LnvAllocator *alloc,
                                                     const LnvMediaVideoFrameInfo *info,
                                                     const uint32_t plane_w[3],
                                                     const uint32_t plane_h[3],
                                                     const uint32_t plane_bpp[3],
                                                     uint32_t plane_count,
                                                     uint8_t *out_ptrs[3],
                                                     uint32_t out_pitch[3])
{
    LnvMediaVideoFrame *frame;
    size_t total_bytes = 0u;
    size_t plane_off[3] = { 0u, 0u, 0u };
    uint32_t p;

    if (alloc == NULL || info == NULL || plane_count == 0u || plane_count > 3u) return NULL;
    for (p = 0u; p < plane_count; ++p) {
        size_t raw_pitch = 0u;
        size_t aligned_pitch = 0u;
        size_t plane_bytes = 0u;
        if (lnv_mul_overflow_size((size_t)plane_w[p], (size_t)plane_bpp[p], &raw_pitch)) return NULL;
        if (raw_pitch > SIZE_MAX - 63u) return NULL;
        aligned_pitch = (raw_pitch + 63u) & ~(size_t)63u;
        if (aligned_pitch > UINT32_MAX) return NULL;
        if (lnv_mul_overflow_size(aligned_pitch, (size_t)plane_h[p], &plane_bytes)) return NULL;
        plane_off[p] = total_bytes;
        if (lnv_add_overflow_size(total_bytes, plane_bytes, &total_bytes)) return NULL;
        out_pitch[p] = (uint32_t)aligned_pitch;
    }

    frame = (LnvMediaVideoFrame *)lnv_alloc(alloc, sizeof(*frame), LNV_ALIGNOF(LnvMediaVideoFrame));
    if (frame == NULL) return NULL;
    memset(frame, 0, sizeof(*frame));
    frame->cpu_storage = (uint8_t *)lnv_alloc(alloc, total_bytes > 0u ? total_bytes : 1u, 64u);
    if (frame->cpu_storage == NULL) {
        lnv_free(alloc, frame, sizeof(*frame), LNV_ALIGNOF(LnvMediaVideoFrame));
        return NULL;
    }

    lnv_atomic_store_u32(&frame->refcount, 1u, LNV_ORDER_RELAXED);
    frame->alloc = alloc;
    frame->info = *info;
    frame->cpu_storage_bytes = total_bytes > 0u ? total_bytes : 1u;
    frame->cpu.plane_count = plane_count;
    for (p = 0u; p < plane_count; ++p) {
        uint8_t *ptr = frame->cpu_storage + plane_off[p];
        out_ptrs[p] = ptr;
        frame->cpu.data[p] = ptr;
        frame->cpu.row_pitch[p] = out_pitch[p];
        frame->cpu.width[p] = plane_w[p];
        frame->cpu.height[p] = plane_h[p];
    }
    return frame;
}

void lnv_media_video_frame_release(LnvMediaVideoFrame *frame)
{
    if (frame == NULL) return;
    if (lnv_atomic_fetch_sub_u32(&frame->refcount, 1u, LNV_ORDER_ACQ_REL) != 1u) return;
    if (frame->cpu_storage != NULL) {
        lnv_free(frame->alloc, frame->cpu_storage, frame->cpu_storage_bytes, 64u);
    }
    lnv_free(frame->alloc, frame, sizeof(*frame), LNV_ALIGNOF(LnvMediaVideoFrame));
}

/* ---- Main test entry ------------------------------------------------------------------------ */

int main(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvMediaVideoCapsQuery q;
    LnvMediaVideoCaps caps;
    LnvMediaSource src;
    LnvMediaVideoSample_ samples[4];
    LnvMediaVideoSampleTable_ tbl;
    LnvMediaVideoDecoder dec;
    LnvMediaVideoDecoderDesc ddesc;
    LnvAllocStats stats;
    /* 4 mock packets: [fmt_tag, Y, U, V] -> I420, I420_10LE, NV12, P010 */
    static const uint8_t k_pkts[16] = {
        0u, 0x42u, 0x55u, 0xAAu,
        1u, 0x31u, 0x20u, 0x15u,
        2u, 0x77u, 0x33u, 0x99u,
        3u, 0x60u, 0x40u, 0x80u,
    };
    const unsigned expect_avcodec = (unsigned)(LNV_TEST_EXPECT_AVCODEC_MAJOR);
    const unsigned expect_avutil = (unsigned)(LNV_TEST_EXPECT_AVUTIL_MAJOR);
    uint32_t i;

    if (lnv_tracking_allocator_init(&tr, NULL) != LNV_OK) {
        fprintf(stderr, "media.ffmpeg_abi FAIL: lnv_tracking_allocator_init failed\n");
        return 1;
    }
    cd.allocator = &tr.iface;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        fprintf(stderr, "media.ffmpeg_abi FAIL: lnv_context_create failed\n");
        return 1;
    }

    /* Prepare synthetic 4-sample source pointing into k_pkts. */
    memset(&src, 0, sizeof(src));
    src.ctx = ctx;
    src.alloc = lnv_context_allocator(ctx);
    src.reader.kind = LNV_MR_MEMORY;
    src.reader.is_seekable = true;
    src.reader.mem_data = k_pkts;
    src.reader.mem_size = sizeof(k_pkts);
    src.reader.total_size = (int64_t)sizeof(k_pkts);
    for (i = 0u; i < 4u; ++i) {
        memset(&samples[i], 0, sizeof(samples[i]));
        samples[i].offset = (uint64_t)(i * 4u);
        samples[i].size = 4u;
        samples[i].pts_ns = (int64_t)i * 33333333LL;
        samples[i].dts_ns = samples[i].pts_ns;
        samples[i].duration_ns = 33333333LL;
        samples[i].is_keyframe = (i == 0u || i == 2u);
    }
    memset(&tbl, 0, sizeof(tbl));
    tbl.samples = samples;
    tbl.count = 4u;
    tbl.cap = 4u;
    src.video_track_count = 1u;
    src.video_tables = &tbl;

    /* 1. Probe capabilities. */
    memset(&q, 0, sizeof(q));
    q.size = (uint32_t)sizeof(q);
    q.codec = LNV_MEDIA_CODEC_H264;
    q.width = 16u;
    q.height = 8u;
    q.bit_depth = 8u;
    memset(&caps, 0, sizeof(caps));
    caps.codec = q.codec;
    caps.preferred_layer = LNV_MEDIA_LAYER_NONE;
    lnv_media_ffmpeg_video_probe_caps_(ctx, NULL, &q, &caps);

    if (expect_avcodec == 0u) {
        /* Version mismatch path: loader must reject wrong major and leave layer NONE. */
        ABI_CHECK(!caps.software_supported);
        ABI_CHECK(caps.preferred_layer == LNV_MEDIA_LAYER_NONE);

        memset(&dec, 0, sizeof(dec));
        dec.ctx = ctx;
        dec.alloc = lnv_context_allocator(ctx);
        dec.source = &src;
        dec.track_index = 0u;
        dec.track.codec = LNV_MEDIA_CODEC_H264;
        memset(&ddesc, 0, sizeof(ddesc));
        ddesc.size = (uint32_t)sizeof(ddesc);
        ddesc.allow_software_fallback = true;
        ABI_CHECK(lnv_media_ffmpeg_video_create_(&dec, &ddesc) == LNV_ERR_UNSUPPORTED);
        printf("media.ffmpeg_abi.version_mismatch PASS (detail='%s')\n", caps.detail);
    } else {
        char expect_probe[64];
        char expect_dec[64];
        LnvMediaVideoFrame *f = NULL;
        int64_t actual_ns = -1;

        snprintf(expect_probe, sizeof(expect_probe), "ffmpeg-dlopen(avcodec.%u/avutil.%u)",
                 expect_avcodec, expect_avutil);
        snprintf(expect_dec, sizeof(expect_dec), "ffmpeg-dlopen(avcodec.%u)", expect_avcodec);

        ABI_CHECK(caps.software_supported);
        ABI_CHECK(caps.preferred_layer == LNV_MEDIA_LAYER_EXTERNAL_FFMPEG);
        ABI_CHECK(caps.max_bit_depth >= 10u);
        ABI_CHECK(strcmp(caps.detail, expect_probe) == 0);

        /* 2. Hardware-only request must be rejected cleanly by Layer 4 FFmpeg. */
        memset(&dec, 0, sizeof(dec));
        dec.ctx = ctx;
        dec.alloc = lnv_context_allocator(ctx);
        dec.source = &src;
        dec.track_index = 0u;
        dec.track.codec = LNV_MEDIA_CODEC_H264;
        memset(&ddesc, 0, sizeof(ddesc));
        ddesc.size = (uint32_t)sizeof(ddesc);
        ddesc.prefer_hardware = true;
        ddesc.allow_software_fallback = false;
        ABI_CHECK(lnv_media_ffmpeg_video_create_(&dec, &ddesc) == LNV_ERR_UNSUPPORTED);

        /* 3. Create decoder with software fallback allowed. */
        ddesc.prefer_hardware = false;
        ddesc.allow_software_fallback = true;
        ABI_CHECK(lnv_media_ffmpeg_video_create_(&dec, &ddesc) == LNV_OK);
        ABI_CHECK(dec.vtbl != NULL && dec.impl != NULL);
        ABI_CHECK(dec.decode_info.active_layer == LNV_MEDIA_LAYER_EXTERNAL_FFMPEG);
        ABI_CHECK(!dec.decode_info.hardware_active);
        ABI_CHECK(strcmp(dec.decode_info.detail, expect_dec) == 0);

        if (dec.vtbl != NULL) {
            /* 4. Decode all 4 pixel layouts and verify dimensions, PTS, and plane bytes. */
            const LnvYuvPixelLayout expect_layouts[4] = {
                LNV_YUV_LAYOUT_I420,
                LNV_YUV_LAYOUT_I420_10LE,
                LNV_YUV_LAYOUT_NV12,
                LNV_YUV_LAYOUT_P010,
            };
            for (i = 0u; i < 4u; ++i) {
                f = NULL;
                ABI_CHECK(dec.vtbl->read_frame(&dec, &f) == LNV_OK);
                ABI_CHECK(f != NULL);
                if (f != NULL) {
                    ABI_CHECK(f->info.width == 16u && f->info.height == 8u);
                    ABI_CHECK(f->info.pts_ns == samples[i].pts_ns);
                    ABI_CHECK(f->info.layout == expect_layouts[i]);
                    if (i == 0u) {
                        /* I420: Y=0x42, U=0x55, V=0xAA */
                        ABI_CHECK(f->cpu.plane_count == 3u);
                        ABI_CHECK(f->cpu.data[0][0] == 0x42u);
                        ABI_CHECK(f->cpu.data[1][0] == 0x55u);
                        ABI_CHECK(f->cpu.data[2][0] == 0xAAu);
                    } else if (i == 1u) {
                        /* I420_10LE: Y10 = (0x31 << 2) = 0x00C4 */
                        uint16_t y10 = (uint16_t)((uint16_t)f->cpu.data[0][0] | ((uint16_t)f->cpu.data[0][1] << 8));
                        ABI_CHECK(f->cpu.plane_count == 3u);
                        ABI_CHECK(y10 == (uint16_t)(0x31u << 2));
                    } else if (i == 2u) {
                        /* NV12: Y=0x77, UV=(0x33, 0x99) */
                        ABI_CHECK(f->cpu.plane_count == 2u);
                        ABI_CHECK(f->cpu.data[0][0] == 0x77u);
                        ABI_CHECK(f->cpu.data[1][0] == 0x33u && f->cpu.data[1][1] == 0x99u);
                    } else {
                        /* P010: Y16 = 0x6000, U16 = 0x4000, V16 = 0x8000 */
                        uint16_t y16 = (uint16_t)((uint16_t)f->cpu.data[0][0] | ((uint16_t)f->cpu.data[0][1] << 8));
                        uint16_t u16 = (uint16_t)((uint16_t)f->cpu.data[1][0] | ((uint16_t)f->cpu.data[1][1] << 8));
                        uint16_t v16 = (uint16_t)((uint16_t)f->cpu.data[1][2] | ((uint16_t)f->cpu.data[1][3] << 8));
                        ABI_CHECK(f->cpu.plane_count == 2u);
                        ABI_CHECK(y16 == 0x6000u && u16 == 0x4000u && v16 == 0x8000u);
                    }
                    lnv_media_video_frame_release(f);
                }
            }

            /* EOF returns LNV_OK with out_frame == NULL. */
            f = NULL;
            ABI_CHECK(dec.vtbl->read_frame(&dec, &f) == LNV_OK);
            ABI_CHECK(f == NULL);

            /* 5. FAST seek to keyframe 2 (66666666 ns). */
            ABI_CHECK(dec.vtbl->seek(&dec, samples[2].pts_ns, LNV_MEDIA_SEEK_FAST, &actual_ns) == LNV_OK);
            ABI_CHECK(actual_ns == samples[2].pts_ns);
            f = NULL;
            ABI_CHECK(dec.vtbl->read_frame(&dec, &f) == LNV_OK && f != NULL);
            if (f != NULL) {
                ABI_CHECK(f->info.pts_ns == samples[2].pts_ns && f->info.layout == LNV_YUV_LAYOUT_NV12);
                lnv_media_video_frame_release(f);
            }

            /* 6. EXACT seek to non-keyframe 3 (99999999 ns). */
            actual_ns = -1;
            ABI_CHECK(dec.vtbl->seek(&dec, samples[3].pts_ns, LNV_MEDIA_SEEK_EXACT, &actual_ns) == LNV_OK);
            ABI_CHECK(actual_ns == samples[3].pts_ns);
            f = NULL;
            ABI_CHECK(dec.vtbl->read_frame(&dec, &f) == LNV_OK && f != NULL);
            if (f != NULL) {
                ABI_CHECK(f->info.pts_ns == samples[3].pts_ns && f->info.layout == LNV_YUV_LAYOUT_P010);
                lnv_media_video_frame_release(f);
            }

            dec.vtbl->destroy(&dec);
        }

        /* 7. [12#5 / KI-139] Fatal receive_frame error must return INVALID_DATA (not EOF/OK). */
        {
            static const uint8_t k_err_pkt[4] = { 0xFEu, 0u, 0u, 0u };
            LnvMediaSource err_src = src;
            LnvMediaVideoSample_ err_smp;
            LnvMediaVideoSampleTable_ err_tbl;
            LnvMediaVideoDecoder err_dec;
            memset(&err_smp, 0, sizeof(err_smp));
            err_smp.offset = 0u;
            err_smp.size = 4u;
            err_smp.is_keyframe = true;
            memset(&err_tbl, 0, sizeof(err_tbl));
            err_tbl.samples = &err_smp;
            err_tbl.count = 1u;
            err_tbl.cap = 1u;
            err_src.reader.mem_data = k_err_pkt;
            err_src.reader.mem_size = sizeof(k_err_pkt);
            err_src.reader.total_size = (int64_t)sizeof(k_err_pkt);
            err_src.video_tables = &err_tbl;
            memset(&err_dec, 0, sizeof(err_dec));
            err_dec.ctx = ctx;
            err_dec.alloc = lnv_context_allocator(ctx);
            err_dec.source = &err_src;
            err_dec.track_index = 0u;
            err_dec.track.codec = LNV_MEDIA_CODEC_H264;
            ABI_CHECK(lnv_media_ffmpeg_video_create_(&err_dec, &ddesc) == LNV_OK);
            if (err_dec.vtbl != NULL) {
                f = NULL;
                ABI_CHECK(err_dec.vtbl->read_frame(&err_dec, &f) == LNV_ERR_INVALID_DATA);
                ABI_CHECK(f == NULL);
                err_dec.vtbl->destroy(&err_dec);
            }
        }

        /* 8. [28#32 / KI-139] CPU frame allocation OOM must return OUT_OF_MEMORY (not UNSUPPORTED). */
        {
            LnvMediaVideoDecoder oom_dec;
            memset(&oom_dec, 0, sizeof(oom_dec));
            oom_dec.ctx = ctx;
            oom_dec.alloc = lnv_context_allocator(ctx);
            oom_dec.source = &src;
            oom_dec.track_index = 0u;
            oom_dec.track.codec = LNV_MEDIA_CODEC_H264;
            ABI_CHECK(lnv_media_ffmpeg_video_create_(&oom_dec, &ddesc) == LNV_OK);
            if (oom_dec.vtbl != NULL) {
                f = NULL;
                lnv_tracking_allocator_fail_after(&tr, 0);
                ABI_CHECK(oom_dec.vtbl->read_frame(&oom_dec, &f) == LNV_ERR_OUT_OF_MEMORY);
                lnv_tracking_allocator_fail_after(&tr, -1);
                ABI_CHECK(f == NULL);
                oom_dec.vtbl->destroy(&oom_dec);
            }
        }

        /* 9. [12#5 / KI-139] MP4 avcC/hvcC extradata must be transferred via avcodec_parameters_to_context. */
        {
            static uint8_t k_extradata[4] = { 0x01u, 0x64u, 0x00u, 0x1Fu };
            static const uint8_t k_ext_pkt[4] = { 0xFDu, 0u, 0u, 0u };
            LnvMediaSource ext_src = src;
            LnvMediaVideoSample_ ext_smp;
            LnvMediaVideoSampleTable_ ext_tbl;
            LnvMediaVideoDecoder ext_dec;
            memset(&ext_smp, 0, sizeof(ext_smp));
            ext_smp.offset = 0u;
            ext_smp.size = 4u;
            ext_smp.is_keyframe = true;
            memset(&ext_tbl, 0, sizeof(ext_tbl));
            ext_tbl.samples = &ext_smp;
            ext_tbl.count = 1u;
            ext_tbl.cap = 1u;
            ext_tbl.extradata = k_extradata;
            ext_tbl.extradata_size = (uint32_t)sizeof(k_extradata);
            ext_src.reader.mem_data = k_ext_pkt;
            ext_src.reader.mem_size = sizeof(k_ext_pkt);
            ext_src.reader.total_size = (int64_t)sizeof(k_ext_pkt);
            ext_src.video_tables = &ext_tbl;
            memset(&ext_dec, 0, sizeof(ext_dec));
            ext_dec.ctx = ctx;
            ext_dec.alloc = lnv_context_allocator(ctx);
            ext_dec.source = &ext_src;
            ext_dec.track_index = 0u;
            ext_dec.track.codec = LNV_MEDIA_CODEC_H264;
            ABI_CHECK(lnv_media_ffmpeg_video_create_(&ext_dec, &ddesc) == LNV_OK);
            if (ext_dec.vtbl != NULL) {
                f = NULL;
                ABI_CHECK(ext_dec.vtbl->read_frame(&ext_dec, &f) == LNV_OK);
                ABI_CHECK(f != NULL);
                if (f != NULL) {
                    ABI_CHECK(f->cpu.data[0][0] == 4u);    /* extradata_size */
                    ABI_CHECK(f->cpu.data[1][0] == 0x01u); /* extradata[0] */
                    ABI_CHECK(f->cpu.data[2][0] == 0x64u); /* extradata[1] */
                    lnv_media_video_frame_release(f);
                }
                ext_dec.vtbl->destroy(&ext_dec);
            }
        }

        printf("media.ffmpeg_abi.%u_%u PASS (%s, 4 layouts + fast/exact seek + err/oom/extradata)\n",
               expect_avcodec, expect_avutil, caps.detail);
    }

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &stats);
    ABI_CHECK(stats.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&tr);

    return g_failures_ == 0 ? 0 : 1;
}
