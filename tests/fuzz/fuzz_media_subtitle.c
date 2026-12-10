/*
 * libFuzzer target: untrusted SRT / WebVTT subtitle parser & zero-alloc query index
 * (T4-MED-03, ADR-0017 OQ-2, RFC-0019 §4).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/media.h"

#include <stddef.h>
#include <stdint.h>

static void fuzz_sub_noop_log_(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const LnvLogSink silent_log = {fuzz_sub_noop_log_, NULL, LNV_LOG_OFF};
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvMediaSubtitleTrack *tr = NULL;
    LnvMediaSubtitleFormat fmt;

    if (size == 0u || size > 256u * 1024u) return 0;
    cd.log = &silent_log;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 0;

    fmt = (LnvMediaSubtitleFormat)(data[0] % 3u);
    if (lnv_media_subtitle_open_memory(ctx, data + 1, size - 1u, fmt, &tr) == LNV_OK && tr != NULL) {
        LnvMediaSubtitleTrackInfo info;
        LnvMediaSubtitleCue cues[8];
        uint32_t cnt = 0u;
        (void)lnv_media_subtitle_info(tr, &info);
        if (info.cue_count > 0u) {
            LnvMediaSubtitleCue c;
            if (lnv_media_subtitle_cue_at(tr, 0u, &c) == LNV_OK) {
                (void)lnv_media_subtitle_query(tr, c.start_ns, cues, 8u, &cnt);
            }
            if (lnv_media_subtitle_cue_at(tr, info.cue_count - 1u, &c) == LNV_OK) {
                (void)lnv_media_subtitle_query(tr, c.start_ns, cues, 8u, &cnt);
                (void)lnv_media_subtitle_query(tr, c.end_ns, cues, 8u, &cnt);
            }
        }
        (void)lnv_media_subtitle_query(tr, 0, cues, 8u, &cnt);
        (void)lnv_media_subtitle_query(tr, info.duration_ns / 2, cues, 8u, &cnt);
        lnv_media_subtitle_destroy(tr);
    }

    lnv_context_destroy(ctx);
    return 0;
}
