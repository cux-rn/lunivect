/*
 * Lunivect Player Demo - Background video & Storyboard audio-clock orchestrator (T4-VAL-03).
 * SPDX-License-Identifier: MIT
 */
#include "player_bg.h"

#include "lunivect/media_ui.h"

#include <stdlib.h>
#include <string.h>

static void bg_reset_sb_props_(LnvPlayerBgState *bg)
{
    bg->sb_opacity = 1.0f;
    bg->sb_pos_x = 320.0f;
    bg->sb_pos_y = 240.0f;
    bg->sb_scale = 1.0f;
    bg->sb_rotation = 0.0f;
    bg->sb_tint = lnv_color8(255u, 255u, 255u, 255u);
}

static void bg_on_track_update_(const LnvTimelineTrackEvent *ev, void *user)
{
    LnvPlayerBgState *bg = (LnvPlayerBgState *)user;
    if (bg == NULL || ev == NULL || ev->phase == LNV_TIMELINE_TRACK_INACTIVE) return;
    switch (ev->prop_id) {
        case LNV_OSU_SB_PROP_OPACITY:
            if (ev->value.type == LNV_ANIM_VALUE_FLOAT) bg->sb_opacity = ev->value.v.f32;
            break;
        case LNV_OSU_SB_PROP_POS_X:
            if (ev->value.type == LNV_ANIM_VALUE_FLOAT) bg->sb_pos_x = ev->value.v.f32;
            break;
        case LNV_OSU_SB_PROP_POS_Y:
            if (ev->value.type == LNV_ANIM_VALUE_FLOAT) bg->sb_pos_y = ev->value.v.f32;
            break;
        case LNV_OSU_SB_PROP_SCALE:
            if (ev->value.type == LNV_ANIM_VALUE_FLOAT) bg->sb_scale = ev->value.v.f32;
            break;
        case LNV_OSU_SB_PROP_ROTATION:
            if (ev->value.type == LNV_ANIM_VALUE_FLOAT) bg->sb_rotation = ev->value.v.f32;
            break;
        case LNV_OSU_SB_PROP_COLOR:
            if (ev->value.type == LNV_ANIM_VALUE_COLOR) bg->sb_tint = lnv_color_to_srgb8(ev->value.v.color);
            break;
        default:
            break;
    }
}

static void bg_on_marker_(const LnvTimelineMarkerEvent *ev, void *user)
{
    LnvPlayerBgState *bg = (LnvPlayerBgState *)user;
    if (bg == NULL || ev == NULL) return;
    bg->markers_fired++;
    bg->last_marker_id = ev->marker_id;
}

LnvResult lnv_player_bg_init(LnvContext *ctx, LnvGpuDevice *gpu, LnvUi *ui,
                             LnvNode video_view, bool manual_video, LnvPlayerBgState *out_bg)
{
    LnvResult r;
    if (ctx == NULL || out_bg == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_bg, 0, sizeof(*out_bg));
    out_bg->ctx = ctx;
    out_bg->gpu = gpu;
    out_bg->ui = ui;
    out_bg->video_view = video_view;
    out_bg->video_manual = manual_video;
    bg_reset_sb_props_(out_bg);

    r = lnv_anim_driver_create(ctx, NULL, &out_bg->anim_driver);
    if (r != LNV_OK) {
        memset(out_bg, 0, sizeof(*out_bg));
        return r;
    }
    return LNV_OK;
}

void lnv_player_bg_close_video(LnvPlayerBgState *bg)
{
    if (bg == NULL) return;
    if (bg->ui != NULL && !lnv_node_is_null(bg->video_view)) {
        (void)lnv_video_view_set_frame(bg->ui, bg->video_view, NULL, 0u, 0u);
    }
    if (bg->video_player != NULL) {
        lnv_media_player_destroy(bg->video_player);
        bg->video_player = NULL;
    }
    if (bg->video_source != NULL) {
        lnv_media_source_destroy(bg->video_source);
        bg->video_source = NULL;
    }
    bg->video_active = false;
    bg->last_video_pts_ns = 0;
    bg->last_video_sync_err_ns = 0;
}

void lnv_player_bg_destroy(LnvPlayerBgState *bg)
{
    if (bg == NULL) return;
    lnv_player_bg_close_video(bg);
    if (bg->anim_driver != NULL) {
        if (bg->has_timeline) {
            lnv_timeline_destroy(bg->anim_driver, bg->timeline);
            bg->has_timeline = false;
        }
        lnv_anim_driver_destroy(bg->anim_driver);
        bg->anim_driver = NULL;
    }
    if (bg->storyboard != NULL) {
        lnv_storyboard_release(bg->storyboard);
        bg->storyboard = NULL;
    }
    memset(bg, 0, sizeof(*bg));
}

LnvResult lnv_player_bg_open_video(LnvPlayerBgState *bg, const char *video_path, int64_t offset_ms)
{
    LnvMediaPlayerDesc pd;
    LnvResult r;
    if (bg == NULL || video_path == NULL || video_path[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;

    lnv_player_bg_close_video(bg);
    r = lnv_media_source_open_fs(bg->ctx, NULL, video_path, NULL, &bg->video_source);
    if (r != LNV_OK) return r;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.gpu = bg->gpu;
    pd.flags = bg->video_manual ? LNV_MEDIA_PLAYER_MANUAL : 0u;
    r = lnv_media_player_create(bg->ctx, &pd, &bg->video_player);
    if (r != LNV_OK) {
        lnv_player_bg_close_video(bg);
        return r;
    }

    r = lnv_media_player_open(bg->video_player, bg->video_source);
    if (r != LNV_OK) {
        lnv_player_bg_close_video(bg);
        return r;
    }

    if (bg->video_manual) {
        (void)lnv_media_player_step_manual(bg->video_player, 1u, 0u);
    }
    r = lnv_media_player_play(bg->video_player);
    if (r != LNV_OK) {
        lnv_player_bg_close_video(bg);
        return r;
    }

    bg->video_offset_ms = offset_ms;
    bg->video_active = true;
    bg->video_frames_presented = 0u;
    bg->last_video_pts_ns = 0;
    bg->last_video_sync_err_ns = 0;
    return LNV_OK;
}

LnvResult lnv_player_bg_set_storyboard(LnvPlayerBgState *bg, LnvStoryboard *sb)
{
    LnvTimelineDesc td;
    uint64_t target_id = LNV_OSU_SB_TARGET_BG;
    LnvResult r;
    if (bg == NULL || bg->anim_driver == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (bg->has_timeline) {
        lnv_timeline_destroy(bg->anim_driver, bg->timeline);
        bg->has_timeline = false;
    }
    if (bg->storyboard != NULL) {
        lnv_storyboard_release(bg->storyboard);
        bg->storyboard = NULL;
    }
    bg_reset_sb_props_(bg);
    bg->markers_fired = 0u;
    bg->last_marker_id = 0u;
    bg->has_synced_generation = false;

    if (sb == NULL) return LNV_OK;

    lnv_storyboard_retain(sb);
    bg->storyboard = sb;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.clock = LNV_ANIM_CLOCK_CONTENT;
    td.flags = LNV_TIMELINE_EXTERNAL_SYNC | LNV_ANIM_ABSOLUTE_CLOCK;
    td.speed = 1.0f;
    td.target_ids = &target_id;
    td.target_id_count = 1u;
    td.default_target_id = target_id;
    td.on_track_update = bg_on_track_update_;
    td.on_marker = bg_on_marker_;
    td.user = bg;

    r = lnv_timeline_create(bg->anim_driver, sb, &td, &bg->timeline);
    if (r != LNV_OK) {
        lnv_storyboard_release(bg->storyboard);
        bg->storyboard = NULL;
        return r;
    }
    bg->has_timeline = true;
    return LNV_OK;
}

LnvResult lnv_player_bg_sync(LnvPlayerBgState *bg, int64_t audio_content_ns,
                             uint32_t audio_generation, int64_t host_present_ns)
{
    bool gen_changed;
    LnvResult r = LNV_OK;

    if (bg == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (audio_content_ns < 0) audio_content_ns = 0;

    gen_changed = (!bg->has_synced_generation || bg->synced_generation != audio_generation);

    /* 1. Drive Storyboard timeline directly from audio content clock (resets cleanly on generation+1). */
    if (bg->has_timeline && bg->anim_driver != NULL) {
        if (gen_changed) {
            bg_reset_sb_props_(bg);
        }
        r = lnv_timeline_sync_clock(bg->anim_driver, bg->timeline, audio_content_ns, audio_generation);
        if (r != LNV_OK) return r;
    }

    /* 2. Synchronize background video player + VideoView to audio content clock. */
    if (bg->video_active && bg->video_player != NULL) {
        int64_t vid_target_ns = audio_content_ns - bg->video_offset_ms * LNV_NS_PER_MS;
        LnvMediaPosition vpos;
        if (vid_target_ns < 0) vid_target_ns = 0;

        if (gen_changed && bg->has_synced_generation) {
            (void)lnv_media_player_seek(bg->video_player, vid_target_ns, LNV_MEDIA_SEEK_EXACT);
            if (bg->video_manual) {
                /* Execute the pending exact seek (which decodes and enqueues the landed key/target frame). */
                (void)lnv_media_player_step_manual(bg->video_player, 0u, 0u);
            }
        } else if (bg->video_manual) {
            /* In deterministic offline/manual mode, resync only on genuine large drift (> 150 ms). */
            int64_t drift = vid_target_ns - bg->last_video_pts_ns;
            if (drift < 0) drift = -drift;
            if (bg->video_frames_presented > 0u && drift > 150 * LNV_NS_PER_MS) {
                (void)lnv_media_player_seek(bg->video_player, vid_target_ns, LNV_MEDIA_SEEK_EXACT);
                (void)lnv_media_player_step_manual(bg->video_player, 0u, 0u);
            } else {
                (void)lnv_media_player_step_manual(bg->video_player, 1u, 0u);
            }
        }

        if (bg->ui != NULL && !lnv_node_is_null(bg->video_view)) {
            int64_t t_eval = host_present_ns;
            if (bg->video_manual && lnv_media_player_position(bg->video_player, &vpos) == LNV_OK) {
                /* Map desired video content position to the player's monotonic host anchor. */
                t_eval = vpos.host_time_ns + (vid_target_ns - vpos.content_ns);
                if (t_eval < 1) t_eval = 1;
            }
            r = lnv_media_player_sync_video_view(bg->video_player, bg->ui, bg->video_view, t_eval);
            if (r != LNV_OK) return r;
            if (lnv_media_player_position(bg->video_player, &vpos) == LNV_OK) {
                bg->last_video_sync_err_ns = vpos.av_sync_error_ns;
                bg->last_video_pts_ns = vid_target_ns + vpos.av_sync_error_ns;
                bg->video_frames_presented++;
            }
        } else {
            LnvMediaPresentedFrame pf;
            int64_t t_eval = host_present_ns;
            if (bg->video_manual && lnv_media_player_position(bg->video_player, &vpos) == LNV_OK) {
                t_eval = vpos.host_time_ns + (vid_target_ns - vpos.content_ns);
                if (t_eval < 1) t_eval = 1;
            }
            r = lnv_media_player_acquire_frame(bg->video_player, t_eval, &pf);
            if (r != LNV_OK) return r;
            if (pf.has_frame) {
                bg->video_frames_presented++;
                bg->last_video_pts_ns = pf.pts_ns;
                bg->last_video_sync_err_ns = pf.pts_ns - vid_target_ns;
            }
        }
    }

    bg->synced_generation = audio_generation;
    bg->has_synced_generation = true;
    bg->synced_content_ns = audio_content_ns;
    return LNV_OK;
}
