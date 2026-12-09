/*
 * libFuzzer target: FLAC Vorbis Comment & PICTURE metadata parser (T3-MED-01, ADR-0015 §3).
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
        LnvMediaMetadata *meta = NULL;
        if (lnv_media_source_read_metadata(src, NULL, &meta) == LNV_OK) {
            LnvMediaMetadataView mv;
            (void)lnv_media_metadata_view(meta, &mv);
            lnv_media_metadata_destroy(meta);
        }
        lnv_media_source_destroy(src);
    }
    lnv_context_destroy(ctx);
    return 0;
}
