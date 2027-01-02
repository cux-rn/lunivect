/*
 * libFuzzer target: Ogg Vorbis audio decoder (T3-MED-01, ADR-0015 §3).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/media.h"
#include <stddef.h>
#include <stdint.h>

static void fuzz_vorbis_noop_log_(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    LNV_UNUSED(record);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const LnvLogSink silent_log = {(uint32_t)sizeof(LnvLogSink), fuzz_vorbis_noop_log_, NULL, LNV_LOG_OFF};
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvMediaSource *src = NULL;
    if (size < 4u || size > 2u * 1024u * 1024u) return 0;
    cd.log = &silent_log;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 0;
    if (lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK) {
        LnvMediaAudioDecoder *dec = NULL;
        if (lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK) {
            uint8_t buf[256 * 8 * 4];
            uint32_t got = 0u, iter;
            for (iter = 0u; iter < 8u; iter++) {
                if (lnv_media_audio_decoder_read_frames(dec, buf, 256u, &got) != LNV_OK || got == 0u) break;
            }
            lnv_media_audio_decoder_destroy(dec);
        }
        lnv_media_source_destroy(src);
    }
    lnv_context_destroy(ctx);
    return 0;
}
