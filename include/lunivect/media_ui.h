/*
 * Lunivect - Optional header-only inline bridge between Lunivect::Media and Lunivect::UI VideoView
 * (T4-MED-03, RFC-0019 §6.3 OQ-3).
 * SPDX-License-Identifier: MIT
 *
 * Pure LNV_INLINE helper: adds zero library targets and zero module dependency edges in modules.json.
 * Include only in translation units that link both Lunivect::Media and Lunivect::UI.
 */
#ifndef LUNIVECT_MEDIA_UI_H
#define LUNIVECT_MEDIA_UI_H

#include "lunivect/media.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

#define LNV_MEDIA_UI_MAX_SUBTITLE_CUES_ 8u
#define LNV_MEDIA_UI_MAX_SUBTITLE_SPANS_ 64u

/**
 * Synchronize the current presented video frame and active subtitles from `player` into `video_view`
 * at `t_present_ns` (RFC-0019 §6.3).
 * Zero heap allocations in steady state: stack-allocates up to 8 active cues, only updates the
 * VideoView frame when `presented.changed` or video became unavailable, and relies on VideoView's
 * byte-identical subtitle cache short-circuit to avoid re-shaping unchanged cues.
 *
 * @thread ui-thread (must match both `player` and `ui` owner thread)
 * @ownership Borrows `player` and `ui`; frame textures remain borrowed from `player` until next sync.
 * @return LNV_OK or the first error from acquire_frame / active_subtitles / video_view_set_*.
 * @stability experimental
 */
LNV_INLINE LnvResult lnv_media_player_sync_video_view(LnvMediaPlayer *player, LnvUi *ui, LnvNode video_view,
                                                      int64_t t_present_ns)
{
    LnvMediaPresentedFrame pf;
    LnvMediaSubtitleCue mcues[LNV_MEDIA_UI_MAX_SUBTITLE_CUES_];
    LnvVideoSubtitleCue vcues[LNV_MEDIA_UI_MAX_SUBTITLE_CUES_];
    LnvVideoSubtitleSpan vspans[LNV_MEDIA_UI_MAX_SUBTITLE_CUES_][LNV_MEDIA_UI_MAX_SUBTITLE_SPANS_];
    uint32_t sub_count = 0u;
    uint32_t clamped_cues;
    uint32_t i;
    LnvResult r;

    if (player == NULL || ui == NULL) return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_media_player_acquire_frame(player, t_present_ns, &pf);
    if (r != LNV_OK) return r;

    if (pf.has_frame) {
        if (pf.changed) {
            r = lnv_video_view_set_frame(ui, video_view, &pf.yuv, pf.display_width, pf.display_height);
            if (r != LNV_OK) return r;
        }
    } else if (pf.changed) {
        r = lnv_video_view_set_frame(ui, video_view, NULL, 0u, 0u);
        if (r != LNV_OK) return r;
    }

    r = lnv_media_player_active_subtitles(player, t_present_ns, mcues, LNV_MEDIA_UI_MAX_SUBTITLE_CUES_, &sub_count);
    if (r != LNV_OK) return r;

    clamped_cues = (sub_count <= LNV_MEDIA_UI_MAX_SUBTITLE_CUES_) ? sub_count : LNV_MEDIA_UI_MAX_SUBTITLE_CUES_;
    for (i = 0u; i < clamped_cues; ++i) {
        uint32_t sc = mcues[i].span_count;
        uint32_t j;
        if (sc > LNV_MEDIA_UI_MAX_SUBTITLE_SPANS_) sc = LNV_MEDIA_UI_MAX_SUBTITLE_SPANS_;
        for (j = 0u; j < sc; ++j) {
            vspans[i][j].byte_offset = mcues[i].spans[j].byte_offset;
            vspans[i][j].byte_len = mcues[i].spans[j].byte_len;
            vspans[i][j].style_flags = mcues[i].spans[j].flags;
            vspans[i][j].color = mcues[i].spans[j].color;
        }
        vcues[i].utf8 = mcues[i].utf8;
        vcues[i].utf8_size = mcues[i].utf8_size;
        vcues[i].spans = (sc > 0u) ? vspans[i] : NULL;
        vcues[i].span_count = sc;
        vcues[i].align = mcues[i].align;
        vcues[i].line_percent = mcues[i].line_percent;
    }
    return lnv_video_view_set_subtitle(ui, video_view, clamped_cues > 0u ? vcues : NULL, clamped_cues);
}

LNV_EXTERN_C_END

#endif /* LUNIVECT_MEDIA_UI_H */
