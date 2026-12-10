/*
 * Lunivect Player Demo - Background video & Storyboard audio-clock orchestrator (T4-VAL-03).
 * SPDX-License-Identifier: MIT
 *
 * Application-layer orchestration (zero Media -> Animation module dependency):
 *   - Drives an optional LnvMediaPlayer + VideoView widget synchronized to the audio content clock.
 *   - Drives an LnvTimeline (LNV_TIMELINE_EXTERNAL_SYNC) compiled from an osu! LnvStoryboard via
 *     lnv_timeline_sync_clock(driver, tl, content_ns, generation), resetting deterministically on
 *     every audio seek (generation + 1) with zero steady-state heap allocations.
 */
#ifndef LUNIVECT_PLAYER_BG_H
#define LUNIVECT_PLAYER_BG_H

#include "osu_importer.h"

#include "lunivect/animation.h"
#include "lunivect/gpu.h"
#include "lunivect/media.h"
#include "lunivect/ui.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LnvPlayerBgState {
    LnvContext       *ctx;
    LnvGpuDevice     *gpu;
    LnvUi            *ui;
    LnvNode           video_view;

    /* Optional background video player (Media). */
    LnvMediaSource   *video_source;
    LnvMediaPlayer   *video_player;
    int64_t           video_offset_ms;
    bool              video_manual;
    bool              video_active;
    uint64_t          video_frames_presented;
    int64_t           last_video_pts_ns;
    int64_t           last_video_sync_err_ns;

    /* Audio-content-clock-driven Storyboard (Animation T4-ANIM-02). */
    LnvAnimDriver    *anim_driver;
    LnvStoryboard    *storyboard;
    LnvTimeline       timeline;
    bool              has_timeline;

    /* Evaluated storyboard layer properties (updated in zero-alloc callbacks). */
    float             sb_opacity;
    float             sb_pos_x;
    float             sb_pos_y;
    float             sb_scale;
    float             sb_rotation;
    LnvColor8         sb_tint;

    /* Synchronization & marker telemetry. */
    uint32_t          synced_generation;
    bool              has_synced_generation;
    int64_t           synced_content_ns;
    uint32_t          markers_fired;
    uint32_t          last_marker_id;
} LnvPlayerBgState;

LnvResult lnv_player_bg_init(LnvContext *ctx, LnvGpuDevice *gpu, LnvUi *ui,
                             LnvNode video_view, bool manual_video, LnvPlayerBgState *out_bg);
void      lnv_player_bg_destroy(LnvPlayerBgState *bg);

/* Attach/replace background video file and start playback from offset. */
LnvResult lnv_player_bg_open_video(LnvPlayerBgState *bg, const char *video_path, int64_t offset_ms);
void      lnv_player_bg_close_video(LnvPlayerBgState *bg);

/* Attach/replace compiled LnvStoryboard (retained by bg; creates LNV_TIMELINE_EXTERNAL_SYNC timeline). */
LnvResult lnv_player_bg_set_storyboard(LnvPlayerBgState *bg, LnvStoryboard *sb);

/* Synchronize both Storyboard timeline and background VideoView to audio content clock (content_ns, generation).
 * Must be called inside lnv_gpu_begin_frame/end_frame when gpu != NULL and video is active. */
LnvResult lnv_player_bg_sync(LnvPlayerBgState *bg, int64_t audio_content_ns,
                             uint32_t audio_generation, int64_t host_present_ns);

#ifdef __cplusplus
}
#endif

#endif /* LUNIVECT_PLAYER_BG_H */
