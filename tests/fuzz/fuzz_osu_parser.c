/*
 * Lunivect Fuzz Target - Read-only osu! .osu/.osb parser & Storyboard builder (T4-VAL-03).
 * SPDX-License-Identifier: MIT
 */
#include "osu_importer.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvOsuBeatmap bm;
    LnvContext *ctx = NULL;
    char clean[LNV_OSU_MAX_PATH];

    if (data == NULL || size == 0u) return 0;

    /* 1. Path sanitizer against arbitrary bytes. */
    {
        char raw[256];
        size_t n = size < sizeof(raw) - 1u ? size : sizeof(raw) - 1u;
        memcpy(raw, data, n);
        raw[n] = '\0';
        (void)lnv_osu_sanitize_rel_path(raw, clean, sizeof(clean));
    }

    /* 2. Beatmap (.osu) parser + standalone storyboard (.osb) overlay. */
    if (lnv_osu_parse_beatmap_mem(data, size, &bm) != LNV_OK) {
        memset(&bm, 0, sizeof(bm));
        bm.bpm = 120.0;
    }
    (void)lnv_osu_parse_osb_mem(data, size, &bm);

    /* 3. Compile parsed commands into an LnvStoryboard via LnvStoryboardBuilder. */
    if (lnv_context_create(NULL, &ctx) == LNV_OK) {
        LnvStoryboard *sb = NULL;
        if (lnv_osu_build_storyboard(ctx, &bm, &sb) == LNV_OK && sb != NULL) {
            uint32_t tc = lnv_storyboard_track_count(sb);
            if (tc > 0u) {
                LnvTimelineTrackPhase ph = 0u;
                LnvAnimValue val;
                (void)lnv_storyboard_sample_track(sb, 0u, 500 * LNV_NS_PER_MS, &ph, &val);
            }
            lnv_storyboard_release(sb);
        }
        lnv_context_destroy(ctx);
    }
    return 0;
}
