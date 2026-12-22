/*
 * libFuzzer target: MP3 audio decoder (T3-MED-01, ADR-0015 §3).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/media.h"
#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvMediaSource *src = NULL;
    if (size < 4u || size > 2u * 1024u * 1024u) return 0;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 0;
    if (lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK) {
        LnvMediaAudioDecoder *dec = NULL;
        if (lnv_media_audio_decoder_create(src, NULL, &dec) == LNV_OK) {
            uint8_t buf[256 * 8 * 4];
            uint32_t got = 0u, iter;
            for (iter = 0u; iter < 8u; iter++) {
                if (lnv_media_audio_decoder_read_frames(dec, buf, 256u, &got) != LNV_OK || got == 0u) break;
            }
            {
                /* Forward, back and past the end: the first seek makes the seek table. */
                const uint64_t targets[4] = { 30000u, 1000u, UINT64_MAX, 1u };
                for (iter = 0u; iter < 4u; iter++) {
                    if (lnv_media_audio_decoder_seek(dec, targets[iter], LNV_MEDIA_SEEK_EXACT, NULL) != LNV_OK) continue;
                    (void)lnv_media_audio_decoder_read_frames(dec, buf, 256u, &got);
                }
            }
            lnv_media_audio_decoder_destroy(dec);
        }
        lnv_media_source_destroy(src);
    }
    lnv_context_destroy(ctx);
    return 0;
}
