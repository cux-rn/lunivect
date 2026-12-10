/*
 * libFuzzer target: untrusted video container demuxer (IVF & MP4) + AV1 decode smoke
 * (T4-MED-02, ADR-0008 §7, RFC-0019 §3.1).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/media.h"

#include <stddef.h>
#include <stdint.h>

static void fuzz_noop_log_(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const LnvLogSink silent_log = {fuzz_noop_log_, NULL, LNV_LOG_OFF};
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvMediaSource *src = NULL;
    if (size < 4u || size > 2u * 1024u * 1024u) return 0;
    cd.log = &silent_log;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 0;

    if (lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK) {
        LnvMediaSourceInfo sinfo;
        uint32_t vcnt, scnt, i;
        (void)lnv_media_source_info(src, &sinfo);
        vcnt = lnv_media_source_video_track_count(src);
        for (i = 0u; i < vcnt; ++i) {
            LnvMediaVideoTrackInfo vti;
            (void)lnv_media_source_video_track_info(src, i, &vti);
        }
        scnt = lnv_media_source_subtitle_track_count(src);
        for (i = 0u; i < scnt; ++i) {
            LnvMediaSubtitleTrackRef sref;
            (void)lnv_media_source_subtitle_track_info(src, i, &sref);
        }
        if (vcnt > 0u) {
            LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
            LnvMediaVideoDecoder *dec = NULL;
            vd.prefer_hardware = false;
            vd.max_dav1d_threads = 1u;
            if (lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK) {
                for (i = 0u; i < 4u; ++i) {
                    LnvMediaVideoFrame *frame = NULL;
                    if (lnv_media_video_decoder_read_frame(dec, &frame) != LNV_OK || frame == NULL) break;
                    LnvMediaVideoFrameInfo fi;
                    LnvMediaVideoCpuPlanes cp;
                    (void)lnv_media_video_frame_info(frame, &fi);
                    (void)lnv_media_video_frame_cpu_planes(frame, &cp);
                    lnv_media_video_frame_release(frame);
                }
                (void)lnv_media_video_decoder_seek(dec, 0, LNV_MEDIA_SEEK_FAST, NULL);
                lnv_media_video_decoder_destroy(dec);
            }
        }
        lnv_media_source_destroy(src);
    }

    lnv_context_destroy(ctx);
    return 0;
}
