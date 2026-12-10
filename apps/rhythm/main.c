/*
 * Lunivect Rhythm - original 4K vertical-scrolling rhythm game executable (T4-VAL-02).
 * SPDX-License-Identifier: MIT
 *
 * Options:
 *   --software       Use software GPU adapter (WARP / lavapipe)
 *   --offline        Use deterministic offline audio engine (for CI / headless smoke)
 *   --autoplay       Start in Autoplay mode
 *   --editor         Start in minimal Chart Editor mode
 *   --track N        Select built-in track index (0..2)
 *   --frames N       Poll/render N frames and exit cleanly
 *
 * Interactive controls:
 *   D / F / J / K (or Arrow keys)   4K lanes
 *   1 / 2 / 3                       Switch built-in original tracks
 *   A                               Toggle Autoplay
 *   E                               Toggle minimal Chart Editor
 *   C                               Run 30-tap audio/visual calibration (Space to tap)
 *   - / =                           Decrease / increase scroll speed
 *   R                               Restart current track
 *   Esc                             Exit editor/calibration or quit
 */
#include "rhythm_core.h"
#include "lunivect/app.h"
#include "lunivect/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct RhythmAppCtx {
    LnvContext       *ctx;
    LnvApp           *app;
    LnvWindow        *win;
    LnvRender2D      *r2d;
    LnvTextEngine    *text;
    RhythmSession     session;
    RhythmEditor      editor;
    RhythmCalibSession calib;
    RhythmCalibStore  calib_store;
    bool              raw_input_active;
    bool              offline_audio;
    uint32_t          frames_rendered;
} RhythmAppCtx;

static void rhythm_drain_raw_input_(RhythmAppCtx *ra)
{
    LnvRawInputEvent evs[64];
    uint32_t cnt = 0u, i;
    if (!ra->raw_input_active || ra->app == NULL || ra->session.input == NULL) return;
    while (lnv_platform_raw_input_drain(lnv_app_platform(ra->app), evs, 64u, &cnt, NULL) == LNV_OK && cnt > 0u) {
        for (i = 0u; i < cnt; ++i) {
            bool pressed = (evs[i].flags & LNV_RAW_INPUT_EVENT_PRESSED) != 0u;
            bool repeat = (evs[i].flags & LNV_RAW_INPUT_EVENT_REPEAT) != 0u;
            lnv_g2d_input_push_key_edge(ra->session.input, evs[i].scancode,
                                        pressed, repeat, evs[i].timestamp_ns);
        }
    }
}

static bool on_rhythm_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    RhythmAppCtx *ra = (RhythmAppCtx *)user;
    LNV_UNUSED(app);
    if (ra == NULL || ev == NULL) return false;

    if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED) {
        lnv_app_quit(ra->app);
        return true;
    }

    if (ra->session.input != NULL) {
        lnv_g2d_input_push_event(ra->session.input, ev);
    }

    if (ev->type == LNV_EVENT_KEY_DOWN && !ev->u.key.repeat) {
        uint32_t sc = ev->u.key.scancode;
        if (sc == LNV_SCANCODE_ESCAPE) {
            if (ra->session.mode == RHYTHM_MODE_EDITOR || ra->session.mode == RHYTHM_MODE_CALIBRATE) {
                ra->session.mode = ra->session.cfg.autoplay ? RHYTHM_MODE_AUTOPLAY : RHYTHM_MODE_PLAY;
                return true;
            }
            lnv_app_quit(ra->app);
            return true;
        }
        if (sc == LNV_SCANCODE_A) {
            ra->session.cfg.autoplay = !ra->session.cfg.autoplay;
            ra->session.mode = ra->session.cfg.autoplay ? RHYTHM_MODE_AUTOPLAY : RHYTHM_MODE_PLAY;
            return true;
        }
        if (sc == RHYTHM_SCANCODE_E) {
            if (ra->session.mode == RHYTHM_MODE_EDITOR) {
                (void)rhythm_session_load_chart(&ra->session, &ra->editor.chart);
                ra->session.mode = ra->session.cfg.autoplay ? RHYTHM_MODE_AUTOPLAY : RHYTHM_MODE_PLAY;
            } else {
                rhythm_editor_destroy(&ra->editor);
                (void)rhythm_editor_init(&ra->editor, &ra->session.chart);
                ra->session.mode = RHYTHM_MODE_EDITOR;
            }
            return true;
        }
        if (sc == RHYTHM_SCANCODE_C) {
            rhythm_calib_session_init(&ra->calib, ev->timestamp_ns);
            ra->session.mode = RHYTHM_MODE_CALIBRATE;
            return true;
        }
        if (sc == RHYTHM_SCANCODE_R) {
            (void)rhythm_session_restart(&ra->session, 0);
            return true;
        }
        if (sc == RHYTHM_SCANCODE_1 || sc == RHYTHM_SCANCODE_2 || sc == RHYTHM_SCANCODE_3) {
            uint32_t idx = (sc == RHYTHM_SCANCODE_1) ? 0u : (sc == RHYTHM_SCANCODE_2 ? 1u : 2u);
            (void)rhythm_session_load_track(&ra->session, idx);
            return true;
        }
        if (sc == RHYTHM_SCANCODE_MINUS && ra->session.cfg.scroll_speed_px_s > 240.0f) {
            ra->session.cfg.scroll_speed_px_s -= 60.0f;
            return true;
        }
        if (sc == RHYTHM_SCANCODE_EQUALS && ra->session.cfg.scroll_speed_px_s < 1600.0f) {
            ra->session.cfg.scroll_speed_px_s += 60.0f;
            return true;
        }

        if (ra->session.mode == RHYTHM_MODE_CALIBRATE && sc == LNV_SCANCODE_SPACE) {
            int64_t delta = 0;
            if (rhythm_calib_session_record_tap(&ra->calib, ev->timestamp_ns, &delta) == LNV_OK &&
                ra->calib.sample_count >= RHYTHM_CALIB_TAPS) {
                int64_t med = 0;
                (void)rhythm_calib_session_finish_phase(&ra->calib, &med);
                if (ra->calib.audio_done && ra->calib.visual_done) {
                    RhythmCalibEntry entry;
                    rhythm_calib_derive_entry(&ra->calib, "default-audio", "default-display", 0, &entry);
                    (void)rhythm_calib_store_upsert(&ra->calib_store, &entry);
                    ra->session.cfg.audio_offset_ns = entry.audio_offset_ns;
                    ra->session.cfg.visual_offset_ns = entry.visual_offset_ns;
                    ra->session.cfg.input_offset_ns = entry.input_offset_ns;
                    ra->session.mode = RHYTHM_MODE_PLAY;
                }
            }
            return true;
        }

        if (ra->session.mode == RHYTHM_MODE_EDITOR) {
            double step = 1.0 / (double)(ra->editor.snap_divisor > 0u ? ra->editor.snap_divisor : 4u);
            if (sc == LNV_SCANCODE_RIGHT) {
                ra->editor.cursor_beat += step;
                return true;
            }
            if (sc == LNV_SCANCODE_LEFT && ra->editor.cursor_beat >= step) {
                ra->editor.cursor_beat -= step;
                return true;
            }
            if (sc == RHYTHM_SCANCODE_D || sc == RHYTHM_SCANCODE_F ||
                sc == RHYTHM_SCANCODE_J || sc == RHYTHM_SCANCODE_K) {
                uint8_t lane = (sc == RHYTHM_SCANCODE_D) ? 0u : (sc == RHYTHM_SCANCODE_F ? 1u : (sc == RHYTHM_SCANCODE_J ? 2u : 3u));
                (void)rhythm_editor_add_note(&ra->editor, lane, ra->editor.cursor_beat,
                                             ra->editor.cursor_beat, NULL);
                return true;
            }
            if (sc == LNV_SCANCODE_BACKSPACE && ra->editor.chart.note_count > 0u) {
                (void)rhythm_editor_delete_note(&ra->editor, ra->editor.chart.note_count - 1u);
                return true;
            }
            if (sc == LNV_SCANCODE_SPACE) {
                int64_t preview_ns = rhythm_chart_beat_to_ns(&ra->editor.chart, ra->editor.cursor_beat);
                (void)rhythm_session_load_chart(&ra->session, &ra->editor.chart);
                (void)rhythm_session_restart(&ra->session, preview_ns);
                return true;
            }
        }
    }
    return false;
}

static bool on_rhythm_frame_(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    RhythmAppCtx *ra = (RhythmAppCtx *)user;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    int64_t now_ns = lnv_time_now_ns();
    LnvResult r;
    LNV_UNUSED(app);
    if (ra == NULL || fr == NULL || ra->r2d == NULL) return false;

    rhythm_drain_raw_input_(ra);
    if (ra->offline_audio) {
        (void)rhythm_session_step_offline_audio(&ra->session, RHYTHM_SAMPLE_RATE / 60u, fr->present_time_ns);
    }
    (void)rhythm_session_update(&ra->session, now_ns, fr->present_time_ns);

    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = fr->target;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(11u, 14u, 23u, 255u);
    rt.content_scale = fr->scale > 0.0f ? fr->scale : 1.0f;
    rt.time_ns = fr->present_time_ns;

    r = lnv_render2d_begin(ra->r2d, &rt, &canvas);
    if (r == LNV_OK && canvas != NULL) {
        const RhythmEditor *ed = (ra->session.mode == RHYTHM_MODE_EDITOR) ? &ra->editor : NULL;
        float dip_w = (float)fr->width / rt.content_scale;
        float dip_h = (float)fr->height / rt.content_scale;
        (void)rhythm_session_render(&ra->session, canvas, dip_w, dip_h, ra->text, NULL, ed);
        (void)lnv_render2d_end(ra->r2d, canvas, fr->cmd);
    }
    if (ra->session.input != NULL) {
        lnv_g2d_input_begin_frame(ra->session.input);
    }
    ra->frames_rendered++;
    return true;
}

int main(int argc, char **argv)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    RhythmSessionConfig scfg = rhythm_session_config_default();
    RhythmAppCtx ra;
    uint32_t max_frames = 0u;
    bool software = false;
    bool start_editor = false;
    LnvResult r;
    int i, exit_code = 0;

    memset(&ra, 0, sizeof(ra));
    rhythm_calib_store_init(&ra.calib_store);

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--software") == 0) {
            software = true;
        } else if (strcmp(argv[i], "--offline") == 0) {
            scfg.offline_audio = true;
            ra.offline_audio = true;
        } else if (strcmp(argv[i], "--autoplay") == 0) {
            scfg.autoplay = true;
        } else if (strcmp(argv[i], "--editor") == 0) {
            start_editor = true;
        } else if (strcmp(argv[i], "--track") == 0 && i + 1 < argc) {
            scfg.track_index = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        }
    }

    r = lnv_context_create(&cd, &ra.ctx);
    if (r != LNV_OK) {
        fprintf(stderr, "lunivect-rhythm: lnv_context_create failed (%d)\n", (int)r);
        return 1;
    }

    if (software) gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "Lunivect Rhythm";
    ad.gpu = &gd;
    ad.callbacks.user = &ra;
    ad.callbacks.event = on_rhythm_event_;
    ad.callbacks.frame = on_rhythm_frame_;
    r = lnv_app_create(ra.ctx, &ad, &ra.app);
    if (r != LNV_OK) {
        fprintf(stderr, "lunivect-rhythm: lnv_app_create failed: %s\n", lnv_context_last_error(ra.ctx));
        lnv_context_destroy(ra.ctx);
        return 1;
    }

    /* Try enabling RFC-0018 Raw Input for sub-millisecond OS keyboard timestamps. */
    {
        LnvRawInputDesc rid;
        memset(&rid, 0, sizeof(rid));
        rid.size = (uint32_t)sizeof(rid);
        rid.devices = LNV_RAW_INPUT_KEYBOARD;
        if (lnv_platform_raw_input_enable(lnv_app_platform(ra.app), &rid) == LNV_OK) {
            ra.raw_input_active = true;
        }
    }

    r = lnv_render2d_create(lnv_app_device(ra.app), NULL, &ra.r2d);
    if (r != LNV_OK) {
        fprintf(stderr, "lunivect-rhythm: lnv_render2d_create failed: %s\n", lnv_context_last_error(ra.ctx));
        exit_code = 1;
        goto cleanup;
    }
    r = lnv_text_engine_create(ra.ctx, NULL, &ra.text);
    if (r != LNV_OK) {
        fprintf(stderr, "lunivect-rhythm: lnv_text_engine_create failed: %s\n", lnv_context_last_error(ra.ctx));
        exit_code = 1;
        goto cleanup;
    }

    r = rhythm_session_init(ra.ctx, ra.r2d, &scfg, NULL, &ra.session);
    if (r != LNV_OK) {
        fprintf(stderr, "lunivect-rhythm: rhythm_session_init failed (%d): %s\n",
                (int)r, lnv_context_last_error(ra.ctx));
        exit_code = 1;
        goto cleanup;
    }
    if (ra.raw_input_active && ra.session.input != NULL) {
        lnv_g2d_input_set_raw_keyboard_active(ra.session.input, true);
    }
    if (start_editor) {
        (void)rhythm_editor_init(&ra.editor, &ra.session.chart);
        ra.session.mode = RHYTHM_MODE_EDITOR;
    }

    wd.title = "Lunivect Rhythm (4K Validation App)";
    wd.width = 960;
    wd.height = 640;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;
    r = lnv_window_create(ra.app, &wd, &ra.win);
    if (r != LNV_OK) {
        fprintf(stderr, "lunivect-rhythm: lnv_window_create failed: %s\n", lnv_context_last_error(ra.ctx));
        exit_code = 1;
        goto cleanup;
    }

    if (max_frames > 0u) {
        bool quit = false;
        uint32_t polls = 0u;
        while (!quit && ra.frames_rendered < max_frames && polls < max_frames * 4u + 16u) {
            r = lnv_app_poll(ra.app, &quit);
            if (r != LNV_OK) { exit_code = 1; break; }
            polls++;
        }
    } else {
        r = lnv_app_run(ra.app);
        if (r != LNV_OK) exit_code = 1;
    }

cleanup:
    if (ra.win != NULL) lnv_window_destroy(ra.win);
    rhythm_editor_destroy(&ra.editor);
    rhythm_session_destroy(&ra.session);
    if (ra.text != NULL) lnv_text_engine_destroy(ra.text);
    if (ra.r2d != NULL) lnv_render2d_destroy(ra.r2d);
    if (ra.app != NULL) {
        if (ra.raw_input_active) lnv_platform_raw_input_disable(lnv_app_platform(ra.app));
        lnv_app_destroy(ra.app);
    }
    if (lnv_context_live_objects(ra.ctx) != 0u) {
        fprintf(stderr, "lunivect-rhythm: leaked %llu objects on exit\n",
                (unsigned long long)lnv_context_live_objects(ra.ctx));
        exit_code = 1;
    }
    lnv_context_destroy(ra.ctx);
    return exit_code;
}
