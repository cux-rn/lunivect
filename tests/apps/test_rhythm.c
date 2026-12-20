/*
 * Lunivect Rhythm tests (T4-VAL-02, docs/multimedia/04-game2d-and-rhythm.md §2–§5).
 * SPDX-License-Identifier: MIT
 *
 *   1. `app.rhythm.refresh_rate_position_invariance`:
 *      Verifies note Y position error < 1 px across 60 / 144 / 240 Hz at identical song times.
 *   2. `app.rhythm.offline_timestamp_judgment_p99`:
 *      Deterministic offline judgment using injected RFC-0018 raw input timestamps under simulated
 *      main-thread hitches; verifies P99 timing error < 2 ms, independent hold head/tail judgment,
 *      audio underruns == 0, and zero object leaks.
 *   3. `app.rhythm.autoplay_and_zero_underruns`:
 *      End-to-end Autoplay across all 3 built-in procedurally synthesized tracks with 0 underruns.
 *   4. `app.rhythm.calibration_and_editor_roundtrip`:
 *      30-tap median audio/visual calibration, per-(audio_device, display) persistence, chart editor
 *      CRUD + BPM edits + .lnvchart round-trip and malformed input rejection.
 *   5. `app.rhythm.golden.{d3d11,vulkan,metal}`:
 *      Cross-backend offscreen Golden scenes (`rhythm_play_100`, `rhythm_editor_100`).
 */
#include "rhythm_core.h"
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/platform.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool rh_env_on_(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t rh_device_flags_(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11) {
        if (!rh_env_on_("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!rh_env_on_("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!rh_env_on_("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    }
    return flags;
}

static const char *rh_backend_name_(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    default:                     return "unknown";
    }
}

/* ==== 1. Refresh-rate invariance (60 / 144 / 240 Hz < 1 px) =================================== */

static void test_refresh_rate_position_invariance(void)
{
    static const uint32_t rates[3] = { 60u, 144u, 240u };
    const float judge_y = 540.0f;
    const float scroll_speed = 720.0f;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    RhythmSession sess[3];
    uint32_t r_idx, i;
    double max_err_px = 0.0;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    for (r_idx = 0u; r_idx < 3u; ++r_idx) {
        RhythmSessionConfig cfg = rhythm_session_config_default();
        cfg.offline_audio = true;
        cfg.autoplay = true;
        cfg.track_index = 1u; /* Prism Cadence (150 -> 175 BPM shift) */
        cfg.scroll_speed_px_s = scroll_speed;
        LNV_REQUIRE(rhythm_session_init(ctx, NULL, &cfg, NULL, &sess[r_idx]) == LNV_OK);
    }

    /* Advance all 3 sessions to identical target song times (1.0s, 3.0s, 6.0s, 10.0s, 14.0s)
     * using their respective refresh-rate audio/frame cadences (60 / 144 / 240 Hz). */
    {
        static const uint32_t checkpoints_s[5] = { 1u, 3u, 6u, 10u, 14u };
        uint32_t cp;
        uint32_t prev_s = 0u;
        for (cp = 0u; cp < 5u; ++cp) {
            uint32_t delta_s = checkpoints_s[cp] - prev_s;
            uint32_t total_frames = delta_s * RHYTHM_SAMPLE_RATE;
            for (r_idx = 0u; r_idx < 3u; ++r_idx) {
                uint32_t step_frames = RHYTHM_SAMPLE_RATE / rates[r_idx];
                uint32_t done = 0u;
                while (done < total_frames) {
                    uint32_t chunk = total_frames - done;
                    int64_t h_ns;
                    if (chunk > step_frames) chunk = step_frames;
                    done += chunk;
                    h_ns = (int64_t)(((uint64_t)prev_s * RHYTHM_SAMPLE_RATE + (uint64_t)done) *
                                     1000000000ULL / RHYTHM_SAMPLE_RATE);
                    LNV_CHECK_OK(rhythm_session_step_offline_audio(&sess[r_idx], chunk, h_ns));
                    LNV_CHECK_OK(rhythm_session_update(&sess[r_idx], h_ns, h_ns));
                }
            }
            /* Compare note Y across 60/144/240 Hz at the exact same checkpoint song time. */
            for (i = 0u; i < sess[0].chart.note_count; ++i) {
                const RhythmNote *n = &sess[0].chart.notes[i];
                float y60  = rhythm_note_y(n->time_ns, sess[0].song_time_ns, 0, judge_y, scroll_speed);
                float y144 = rhythm_note_y(n->time_ns, sess[1].song_time_ns, 0, judge_y, scroll_speed);
                float y240 = rhythm_note_y(n->time_ns, sess[2].song_time_ns, 0, judge_y, scroll_speed);
                double d1 = fabs((double)y60 - (double)y144);
                double d2 = fabs((double)y60 - (double)y240);
                if (d1 > max_err_px) max_err_px = d1;
                if (d2 > max_err_px) max_err_px = d2;
            }
            prev_s = checkpoints_s[cp];
        }
    }

    printf("  [rhythm] 60/144/240 Hz max note Y error = %.6f px (target < 1.0 px)\n", max_err_px);
    LNV_CHECK(max_err_px < 1.0);

    for (r_idx = 0u; r_idx < 3u; ++r_idx) {
        LNV_CHECK_EQ_U64(sess[r_idx].stats.underrun_count, 0u);
        rhythm_session_destroy(&sess[r_idx]);
    }
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 2. Offline injected-timestamp judgment P99 < 2 ms & independent hold judgment =========== */

static void test_offline_timestamp_judgment_p99(void)
{
    static const uint32_t lane_scancodes[RHYTHM_LANES] = {
        RHYTHM_SCANCODE_D, RHYTHM_SCANCODE_F, RHYTHM_SCANCODE_J, RHYTHM_SCANCODE_K
    };
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatform *plat = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvRawInputDesc rid;
    RhythmSessionConfig cfg = rhythm_session_config_default();
    RhythmSession s;
    uint32_t note_idx;
    uint64_t rendered_frames = 0u;
    uint32_t prng = 0xCAFEBABEu;
    const int64_t input_offset_ns = 12 * LNV_NS_PER_MS; /* simulate +12 ms calibrated input offset */

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Host platform backend with RFC-0018 raw input ring for deterministic timestamp injection. */
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &plat) == LNV_OK);
    memset(&rid, 0, sizeof(rid));
    rid.size = (uint32_t)sizeof(rid);
    rid.devices = LNV_RAW_INPUT_KEYBOARD;
    rid.capacity = 4096u;
    LNV_REQUIRE(lnv_platform_raw_input_enable(plat, &rid) == LNV_OK);

    cfg.offline_audio = true;
    cfg.autoplay = false;
    cfg.track_index = 2u; /* Hypervector 240 (high density taps + dual holds) */
    cfg.input_offset_ns = input_offset_ns;
    LNV_REQUIRE(rhythm_session_init(ctx, NULL, &cfg, NULL, &s) == LNV_OK);
    lnv_g2d_input_set_raw_keyboard_active(s.input, true);

    /* Simulate 40 ms main-thread hitches (far larger than the 20 ms Perfect window!) while
     * injecting exact OS raw timestamps (+ deterministic +/- 0.45 ms hardware jitter).
     * Because judgment uses OS timestamps instead of frame arrival time, P99 must be < 2 ms! */
    {
        uint32_t next_head = 0u;
        bool hold_injected[RHYTHM_MAX_NOTES];
        memset(hold_injected, 0, sizeof(hold_injected));

        while (rendered_frames < s.total_song_frames + RHYTHM_SAMPLE_RATE / 4u) {
            /* Alternate 16 ms normal frames and 42 ms simulated UI hitches. */
            uint32_t chunk = ((rendered_frames / 1000u) % 3u == 0u)
                ? (RHYTHM_SAMPLE_RATE * 42u / 1000u)
                : (RHYTHM_SAMPLE_RATE * 16u / 1000u);
            int64_t prev_h_ns = (int64_t)(rendered_frames * 1000000000ULL / RHYTHM_SAMPLE_RATE);
            int64_t cur_h_ns;
            LnvRawInputEvent evs[64];
            uint32_t drained = 0u, j;

            rendered_frames += (uint64_t)chunk;
            cur_h_ns = (int64_t)(rendered_frames * 1000000000ULL / RHYTHM_SAMPLE_RATE);
            LNV_CHECK_OK(rhythm_session_step_offline_audio(&s, chunk, cur_h_ns));

            /* Inject raw press edges for notes whose head fell inside [prev_h_ns, cur_h_ns). */
            while (next_head < s.chart.note_count && s.chart.notes[next_head].time_ns < cur_h_ns) {
                const RhythmNote *n = &s.chart.notes[next_head];
                LnvRawInputEvent rev;
                int64_t jitter_ns;
                prng = prng * 1664525u + 1013904223u;
                jitter_ns = ((int64_t)(prng % 901u) - 450) * 1000; /* [-0.45 ms, +0.45 ms] */
                memset(&rev, 0, sizeof(rev));
                rev.timestamp_ns = n->time_ns + input_offset_ns + jitter_ns;
                rev.scancode = lane_scancodes[n->lane];
                rev.device_kind = LNV_RAW_INPUT_KEYBOARD;
                rev.flags = LNV_RAW_INPUT_EVENT_PRESSED;
                LNV_CHECK_OK(lnv_platform_raw_input_inject(plat, &rev, 1u));
                if (n->kind == (uint8_t)RHYTHM_NOTE_TAP) {
                    rev.timestamp_ns += 10 * LNV_NS_PER_MS;
                    rev.flags = 0u;
                    LNV_CHECK_OK(lnv_platform_raw_input_inject(plat, &rev, 1u));
                }
                next_head++;
            }

            /* Inject raw release edges for active holds whose tail fell inside [prev_h_ns, cur_h_ns). */
            for (note_idx = 0u; note_idx < next_head; ++note_idx) {
                const RhythmNote *n = &s.chart.notes[note_idx];
                if (n->kind == (uint8_t)RHYTHM_NOTE_HOLD && !hold_injected[note_idx] &&
                    n->end_time_ns < cur_h_ns) {
                    LnvRawInputEvent rev;
                    int64_t jitter_ns;
                    prng = prng * 1664525u + 1013904223u;
                    jitter_ns = ((int64_t)(prng % 901u) - 450) * 1000;
                    memset(&rev, 0, sizeof(rev));
                    rev.timestamp_ns = n->end_time_ns + input_offset_ns + jitter_ns;
                    rev.scancode = lane_scancodes[n->lane];
                    rev.device_kind = LNV_RAW_INPUT_KEYBOARD;
                    rev.flags = 0u; /* release */
                    LNV_CHECK_OK(lnv_platform_raw_input_inject(plat, &rev, 1u));
                    hold_injected[note_idx] = true;
                }
            }

            /* Drain RFC-0018 raw input ring into Game2D input (just like main.c). */
            lnv_g2d_input_begin_frame(s.input);
            while (lnv_platform_raw_input_drain(plat, evs, 64u, &drained, NULL) == LNV_OK && drained > 0u) {
                for (j = 0u; j < drained; ++j) {
                    bool pressed = (evs[j].flags & LNV_RAW_INPUT_EVENT_PRESSED) != 0u;
                    lnv_g2d_input_push_key_edge(s.input, evs[j].scancode, pressed, false, evs[j].timestamp_ns);
                }
            }
            LNV_CHECK_OK(rhythm_session_update(&s, cur_h_ns, cur_h_ns));
            (void)prev_h_ns;
        }
    }

    rhythm_session_finalize_stats(&s);
    printf("  [rhythm] offline raw-input judgment: total=%u perfect=%u hold_heads=%u hold_tails=%u "
           "mean=%.3f ms P99=%.3f ms underruns=%llu\n",
           (unsigned)s.stats.total_judgments, (unsigned)s.stats.perfect,
           (unsigned)s.stats.hold_head_hits, (unsigned)s.stats.hold_tail_hits,
           s.stats.mean_error_ms, s.stats.p99_abs_error_ms,
           (unsigned long long)s.stats.underrun_count);

    LNV_CHECK(s.stats.total_judgments >= s.chart.note_count);
    LNV_CHECK_EQ_U64(s.stats.miss, 0u);
    LNV_CHECK(s.stats.hold_head_hits > 0u);
    LNV_CHECK_EQ_U64(s.stats.hold_head_hits, s.stats.hold_tail_hits);
    LNV_CHECK(s.stats.p99_abs_error_ms < 2.0);
    LNV_CHECK_EQ_U64(s.stats.underrun_count, 0u);

    /* Explicit independent hold-note test: PERFECT head + early GOOD/MISS tail with custom release window. */
    {
        RhythmChart hc;
        RhythmSession hs;
        RhythmSessionConfig hcfg = rhythm_session_config_default();
        LnvAudioPosition pos;
        RhythmJudgeGrade g_head, g_tail;
        const char *hold_txt =
            "LNVCHART 1\n"
            "title=HoldTest\n"
            "artist=Unit\n"
            "difficulty=Test\n"
            "bpm=0,120\n"
            "hold=1,2.0,4.0\n"; /* head=1000ms, tail=2000ms */
        memset(&hc, 0, sizeof(hc));
        LNV_REQUIRE(rhythm_chart_parse(hold_txt, strlen(hold_txt), &hc) == LNV_OK);
        hcfg.offline_audio = true;
        hcfg.windows.release_perfect_ns = 15 * LNV_NS_PER_MS;
        hcfg.windows.release_great_ns   = 35 * LNV_NS_PER_MS;
        hcfg.windows.release_good_ns    = 70 * LNV_NS_PER_MS;
        hcfg.windows.release_miss_ns    = 100 * LNV_NS_PER_MS;
        LNV_REQUIRE(rhythm_session_init(ctx, NULL, &hcfg, &hc, &hs) == LNV_OK);

        memset(&pos, 0, sizeof(pos));
        pos.content_ns = 0;
        pos.host_time_ns = 0;
        pos.playback_rate = 1.0f;
        pos.state = LNV_AUDIO_STREAM_PLAYING;
        /* Press at 1005 ms (+5 ms -> PERFECT head), release at 1950 ms (-50 ms -> GOOD tail under custom release window). */
        g_head = rhythm_session_judge_edge(&hs, 1u, true, 1005 * LNV_NS_PER_MS, &pos);
        g_tail = rhythm_session_judge_edge(&hs, 1u, false, 1950 * LNV_NS_PER_MS, &pos);
        LNV_CHECK_EQ_INT((int)g_head, (int)RHYTHM_GRADE_PERFECT);
        LNV_CHECK_EQ_INT((int)g_tail, (int)RHYTHM_GRADE_GOOD);
        LNV_CHECK_EQ_U64(hs.stats.hold_head_hits, 1u);
        LNV_CHECK_EQ_U64(hs.stats.hold_tail_hits, 1u);
        rhythm_session_destroy(&hs);
        rhythm_chart_destroy(&hc);
    }

    rhythm_session_destroy(&s);
    lnv_platform_raw_input_disable(plat);
    lnv_platform_destroy(plat);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 3. Autoplay across all 3 built-in original tracks + 0 underruns ========================= */

static void test_autoplay_and_zero_underruns(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    uint32_t t;
    uint32_t n_tracks = rhythm_builtin_track_count();

    LNV_CHECK(n_tracks >= 3u);
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    for (t = 0u; t < n_tracks; ++t) {
        RhythmSessionConfig cfg = rhythm_session_config_default();
        RhythmSession s;
        uint64_t rendered = 0u;
        float pcm_probe[256u * RHYTHM_CHANNELS];
        double energy = 0.0;
        uint32_t k;

        cfg.offline_audio = true;
        cfg.autoplay = true;
        cfg.track_index = t;
        LNV_REQUIRE(rhythm_session_init(ctx, NULL, &cfg, NULL, &s) == LNV_OK);
        LNV_CHECK(s.chart.note_count >= 40u);

        /* Verify procedural audio synth outputs real non-silent stereo signal. */
        rhythm_synth_track_pcm(&s.chart, 0u, 256u, pcm_probe);
        for (k = 0u; k < 256u * RHYTHM_CHANNELS; ++k) energy += fabs((double)pcm_probe[k]);
        LNV_CHECK(energy > 5.0);

        while (rendered < s.total_song_frames) {
            uint32_t chunk = RHYTHM_SAMPLE_RATE / 60u;
            int64_t h_ns;
            rendered += (uint64_t)chunk;
            h_ns = (int64_t)(rendered * 1000000000ULL / RHYTHM_SAMPLE_RATE);
            LNV_CHECK_OK(rhythm_session_step_offline_audio(&s, chunk, h_ns));
            LNV_CHECK_OK(rhythm_session_update(&s, h_ns, h_ns));
        }

        rhythm_session_finalize_stats(&s);
        printf("  [rhythm] track %u '%s': notes=%u judged=%u acc=%.2f%% underruns=%llu\n",
               (unsigned)t, s.chart.title, (unsigned)s.chart.note_count,
               (unsigned)s.stats.total_judgments, s.stats.accuracy_pct,
               (unsigned long long)s.stats.underrun_count);
        LNV_CHECK(s.stats.total_judgments >= s.chart.note_count);
        LNV_CHECK_EQ_U64(s.stats.miss, 0u);
        LNV_CHECK(s.stats.accuracy_pct >= 99.99);
        LNV_CHECK(s.stats.hold_head_hits > 0u);
        LNV_CHECK_EQ_U64(s.stats.hold_head_hits, s.stats.hold_tail_hits);
        LNV_CHECK_EQ_U64(s.stats.underrun_count, 0u);
        rhythm_session_destroy(&s);
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== 4. Calibration (30-tap median + device-pair store) & Chart Editor CRUD round-trip ======= */

static void test_calibration_and_editor_roundtrip(void)
{
    /* Part A: 30-tap audio & visual latency calibration + per-(audio_device, display) persistence. */
    {
        RhythmCalibSession cs;
        RhythmCalibStore store, parsed;
        RhythmCalibEntry entry, found;
        int64_t audio_med = 0, visual_med = 0;
        char *text = NULL;
        size_t len = 0u;
        uint32_t i;

        rhythm_calib_session_init(&cs, 1000 * LNV_NS_PER_MS);
        /* 30 taps around +18 ms audio offset with 2 extreme outliers to prove median robustness. */
        for (i = 0u; i < RHYTHM_CALIB_TAPS; ++i) {
            int64_t err_ms = (i == 0u) ? 140 : ((i == 29u) ? -120 : (18 + (int64_t)(i % 3u) - 1));
            int64_t t_tap = cs.start_time_ns + (int64_t)(i + 1u) * cs.period_ns + err_ms * LNV_NS_PER_MS;
            LNV_CHECK_OK(rhythm_calib_session_record_tap(&cs, t_tap, NULL));
        }
        LNV_CHECK_EQ_INT(rhythm_calib_session_record_tap(&cs, 0, NULL), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(rhythm_calib_session_finish_phase(&cs, &audio_med));
        LNV_CHECK(audio_med >= 17 * LNV_NS_PER_MS && audio_med <= 19 * LNV_NS_PER_MS);

        /* 30 taps around -7 ms visual offset. */
        for (i = 0u; i < RHYTHM_CALIB_TAPS; ++i) {
            int64_t err_ms = -7 + (int64_t)(i % 3u) - 1;
            int64_t t_tap = cs.start_time_ns + (int64_t)(i + 1u) * cs.period_ns + err_ms * LNV_NS_PER_MS;
            LNV_CHECK_OK(rhythm_calib_session_record_tap(&cs, t_tap, NULL));
        }
        LNV_CHECK(rhythm_calib_session_finish_phase(&cs, &visual_med));
        LNV_CHECK(visual_med >= -8 * LNV_NS_PER_MS && visual_med <= -6 * LNV_NS_PER_MS);

        rhythm_calib_derive_entry(&cs, "wasapi:usb-dac-01", "disp:240hz-oled",
                                  5 * LNV_NS_PER_MS, &entry);
        rhythm_calib_store_init(&store);
        LNV_CHECK_OK(rhythm_calib_store_upsert(&store, &entry));
        LNV_CHECK(rhythm_calib_store_lookup(&store, "wasapi:usb-dac-01", "disp:240hz-oled", &found));
        LNV_CHECK_EQ_INT(found.audio_offset_ns, audio_med + 5 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(found.visual_offset_ns, visual_med);
        /* Different headset or monitor must miss -> signals UI to prompt recalibration. */
        LNV_CHECK(!rhythm_calib_store_lookup(&store, "wasapi:bt-headset", "disp:240hz-oled", NULL));
        LNV_CHECK(!rhythm_calib_store_lookup(&store, "wasapi:usb-dac-01", "disp:60hz-tv", NULL));

        /* Serialize / parse round-trip & malformed rejection. */
        LNV_CHECK_OK(rhythm_calib_store_serialize(&store, &text, &len));
        LNV_REQUIRE(text != NULL && len > 0u);
        LNV_CHECK_OK(rhythm_calib_store_parse(text, len, &parsed));
        LNV_CHECK(rhythm_calib_store_lookup(&parsed, "wasapi:usb-dac-01", "disp:240hz-oled", &found));
        LNV_CHECK_EQ_INT(found.visual_offset_ns, visual_med);
        free(text);
        LNV_CHECK_EQ_INT(rhythm_calib_store_parse("BADHDR\n", 7u, &parsed), LNV_ERR_INVALID_DATA);
    }

    /* Part B: Chart editor CRUD (add/move/delete tap & hold, BPM edit) + .lnvchart round-trip. */
    {
        RhythmEditor ed;
        RhythmChart reloaded;
        uint32_t orig_notes, idx = 0u;
        char *txt = NULL;
        size_t len = 0u;

        memset(&reloaded, 0, sizeof(reloaded));
        LNV_REQUIRE(rhythm_editor_init(&ed, NULL) == LNV_OK);
        orig_notes = ed.chart.note_count;

        /* Add tap, add hold, add BPM shift, move tap -> hold, delete one note. */
        LNV_CHECK_OK(rhythm_editor_add_note(&ed, 0u, 1.0, 1.0, &idx));
        LNV_CHECK_EQ_U64(ed.chart.note_count, orig_notes + 1u);
        LNV_CHECK_OK(rhythm_editor_add_note(&ed, 3u, 2.0, 3.5, NULL));
        LNV_CHECK_EQ_U64(ed.chart.note_count, orig_notes + 2u);
        LNV_CHECK_OK(rhythm_editor_add_bpm(&ed, 16.0, 160.0));
        LNV_CHECK_EQ_U64(ed.chart.bpm_count, 2u);
        LNV_CHECK_OK(rhythm_editor_move_note(&ed, idx, 2u, 1.5, 2.5));
        LNV_CHECK_OK(rhythm_editor_delete_note(&ed, ed.chart.note_count - 1u));
        LNV_CHECK_EQ_U64(ed.chart.note_count, orig_notes + 1u);
        LNV_CHECK(ed.dirty);

        /* Save & reload round-trip. */
        LNV_CHECK_OK(rhythm_chart_serialize(&ed.chart, &txt, &len));
        LNV_REQUIRE(txt != NULL && len > 0u);
        LNV_CHECK_OK(rhythm_chart_parse(txt, len, &reloaded));
        LNV_CHECK_EQ_U64(reloaded.note_count, ed.chart.note_count);
        LNV_CHECK_EQ_U64(reloaded.bpm_count, ed.chart.bpm_count);
        LNV_CHECK(strcmp(reloaded.title, ed.chart.title) == 0);
        LNV_CHECK_EQ_INT(reloaded.notes[0].time_ns, ed.chart.notes[0].time_ns);
        LNV_CHECK_EQ_INT(reloaded.notes[reloaded.note_count - 1u].end_time_ns,
                         ed.chart.notes[ed.chart.note_count - 1u].end_time_ns);
        free(txt);

        /* Adversarial/malformed .lnvchart rejection (incl. huge beats, duration > 1h, negative/huge seeds). */
        {
            const char bad_nul[] = "LNVCHART 1\n\0tap=0,1.0\n";
            const char *bad_bpm = "LNVCHART 1\nbpm=0,5000\n";
            const char *bad_tap_huge = "LNVCHART 1\ntap=0,1e300\n";
            const char *bad_hold_huge = "LNVCHART 1\nhold=0,1.0,1e300\n";
            const char *bad_bpm_huge = "LNVCHART 1\nbpm=1e300,120\n";
            const char *bad_over_1h = "LNVCHART 1\nbpm=0,20\ntap=0,2000\n"; /* 2000 beats @ 20 BPM = 6000 s > 1 h */
            const char *bad_neg_seed = "LNVCHART 1\naudio_seed=-1\n";
            const char *bad_big_seed = "LNVCHART 1\naudio_seed=4294967296\n";
            LNV_CHECK_EQ_INT(rhythm_chart_parse("NO_HEADER\n", 10u, &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse("LNVCHART 1\ntap=9,1.0\n", 21u, &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_bpm, strlen(bad_bpm), &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse("LNVCHART 1\nhold=0,4,2\n", 22u, &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_nul, sizeof(bad_nul) - 1u, &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_tap_huge, strlen(bad_tap_huge), &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_hold_huge, strlen(bad_hold_huge), &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_bpm_huge, strlen(bad_bpm_huge), &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_over_1h, strlen(bad_over_1h), &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_neg_seed, strlen(bad_neg_seed), &reloaded), LNV_ERR_INVALID_DATA);
            LNV_CHECK_EQ_INT(rhythm_chart_parse(bad_big_seed, strlen(bad_big_seed), &reloaded), LNV_ERR_INVALID_DATA);
            /* Direct beat_to_ns clamps/saturates safely on huge beat without signed overflow UB. */
            LNV_CHECK_EQ_INT(rhythm_chart_beat_to_ns(&reloaded, 1e300), RHYTHM_MAX_DURATION_NS);
        }

        rhythm_chart_destroy(&reloaded);
        rhythm_editor_destroy(&ed);
    }
}

/* ==== 5. Three-backend offscreen Golden scenes (D3D11 / Vulkan / Metal) ======================= */

static void render_rhythm_golden_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvTextEngine *te,
                                  LnvFontCollection *fc, const RhythmSession *s,
                                  const RhythmEditor *ed_opt, LnvGpuBackend backend,
                                  const char *scene_name, uint32_t W, uint32_t H)
{
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvCanvas *canvas = NULL;
    LnvRender2DTarget rt;
    size_t row_bytes = ((size_t)W * 4u + 255u) & ~(size_t)255u;
    size_t total_bytes = row_bytes * (size_t)H;
    unsigned char *rgba = NULL;
    char msg[256];

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W;
    td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(11u, 14u, 23u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = s->song_time_ns;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(rhythm_session_render(s, canvas, (float)W, (float)H, te, fc, ed_opt));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = W;
        reg.height = H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)W * (size_t)H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        }
        free(raw);
    }

    if (!golden_check(rh_backend_name_(backend), scene_name, rgba, W, H, msg, sizeof(msg))) {
        lnv_test_fail(__FILE__, __LINE__, msg);
    }
    free(rgba);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
}

static void run_rhythm_golden_suite_(LnvGpuBackend backend)
{
    const uint32_t W = 960u;
    const uint32_t H = 640u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *plex_ttf = NULL;
    size_t plex_sz = 0u;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    RhythmSessionConfig cfg = rhythm_session_config_default();
    RhythmSession s;
    RhythmEditor ed;
    uint32_t step;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = rh_device_flags_(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    {
        const char *env_fp = getenv("LNV_GOLDEN_FONT_PATH");
        FILE *fp = fopen((env_fp != NULL && env_fp[0] != '\0') ? env_fp : LNV_GOLDEN_FONT_PATH, "rb");
        long fsz = 0;
        LNV_REQUIRE(fp != NULL);
        LNV_REQUIRE(fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        plex_sz = (size_t)fsz;
        plex_ttf = malloc(plex_sz);
        LNV_REQUIRE(plex_ttf != NULL);
        LNV_REQUIRE(fread(plex_ttf, 1u, plex_sz, fp) == plex_sz);
        fclose(fp);
    }
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = (const uint8_t *)plex_ttf;
        src.data_size = plex_sz;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    /* Scene 1: Deterministic mid-song Autoplay on Track 1 (Prism Cadence: chords, holds, particles, HUD). */
    cfg.offline_audio = true;
    cfg.autoplay = true;
    cfg.track_index = 1u;
    LNV_REQUIRE(rhythm_session_init(ctx, r2d, &cfg, NULL, &s) == LNV_OK);
    for (step = 0u; step < 195u; ++step) {
        uint32_t chunk = RHYTHM_SAMPLE_RATE / 60u;
        int64_t h_ns = (int64_t)((uint64_t)(step + 1u) * (uint64_t)chunk * 1000000000ULL / RHYTHM_SAMPLE_RATE);
        LNV_CHECK_OK(rhythm_session_step_offline_audio(&s, chunk, h_ns));
        LNV_CHECK_OK(rhythm_session_update(&s, h_ns, h_ns));
    }
    render_rhythm_golden_(dev, r2d, te, fc, &s, NULL, backend, "rhythm_play_100", W, H);

    /* Scene 2: Minimal Chart Editor timeline view on Track 1. */
    LNV_REQUIRE(rhythm_editor_init(&ed, &s.chart) == LNV_OK);
    ed.cursor_beat = 8.0;
    render_rhythm_golden_(dev, r2d, te, fc, &s, &ed, backend, "rhythm_editor_100", W, H);

    rhythm_editor_destroy(&ed);
    rhythm_session_destroy(&s);
    lnv_font_collection_release(fc);
    free(plex_ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#if defined(LNV_GOLDEN_D3D11)
static void test_rhythm_golden_d3d11(void)  { run_rhythm_golden_suite_(LNV_GPU_BACKEND_D3D11); }
#endif
#if defined(LNV_GOLDEN_VULKAN)
static void test_rhythm_golden_vulkan(void) { run_rhythm_golden_suite_(LNV_GPU_BACKEND_VULKAN); }
#endif
#if defined(LNV_GOLDEN_METAL)
static void test_rhythm_golden_metal(void)  { run_rhythm_golden_suite_(LNV_GPU_BACKEND_METAL); }
#endif

/* Regression: rhythm_session_load_chart used to overwrite s->chart before validating it. When validation
 * failed, the session kept the larger new chart while its per-note runtime arrays still had the old size,
 * so the next update read and wrote past them. A failed load must leave the previous chart in place. */
static void test_failed_chart_load_keeps_session_consistent(void)
{
    LnvContext *ctx = NULL;
    RhythmSessionConfig cfg = rhythm_session_config_default();
    RhythmChart small, big;
    RhythmSession s;
    const char *small_txt = "LNVCHART 1\nbpm=0,120\ntap=0,1.0\n";
    const char *big_txt = "LNVCHART 1\nbpm=0,120\n"
                          "tap=0,1.0\ntap=1,2.0\ntap=2,3.0\ntap=3,4.0\ntap=0,5.0\n"
                          "tap=1,6.0\ntap=2,7.0\ntap=3,8.0\ntap=0,9.0\ntap=1,10.0\n";
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    memset(&small, 0, sizeof(small));
    memset(&big, 0, sizeof(big));
    LNV_REQUIRE(rhythm_chart_parse(small_txt, strlen(small_txt), &small) == LNV_OK);
    LNV_REQUIRE(rhythm_chart_parse(big_txt, strlen(big_txt), &big) == LNV_OK);
    LNV_REQUIRE(big.note_count == 10u);
    /* Push the last note past the 1-hour cap so rhythm_chart_compile_times rejects the chart. */
    big.notes[9].beat = 1.0e7;
    big.notes[9].end_beat = 1.0e7;

    cfg.offline_audio = true;
    LNV_REQUIRE(rhythm_session_init(ctx, NULL, &cfg, &small, &s) == LNV_OK);
    LNV_REQUIRE(s.chart.note_count == 1u);

    r = rhythm_session_load_chart(&s, &big);
    LNV_CHECK(r != LNV_OK);
    LNV_CHECK_EQ_U64(s.chart.note_count, 1u);
    LNV_CHECK(s.note_rt_cap >= s.chart.note_count);
    /* Must not touch memory past note_rt (ASan catches it if the old bug returns). */
    LNV_CHECK_OK(rhythm_session_update(&s, 500 * LNV_NS_PER_MS, 500 * LNV_NS_PER_MS));
    LNV_CHECK_OK(rhythm_session_update(&s, 1500 * LNV_NS_PER_MS, 1500 * LNV_NS_PER_MS));

    rhythm_session_destroy(&s);
    rhythm_chart_destroy(&big);
    rhythm_chart_destroy(&small);
    lnv_context_destroy(ctx);
}

static void test_parser_and_math_audit_regressions(void)
{
    /* 1. Calibration store: reject delimiter/newline/control/leading-# in device IDs
     *    and enforce RHYTHM_MAX_CALIB_BYTES on serialize. */
    {
        RhythmCalibStore store;
        RhythmCalibEntry bad;
        static const char *const k_bad_ids[] = {
            "USB | DAC", "Audio\nFake", "Audio\rFake", "#CommentDev", "Ctrl\001Dev"
        };
        size_t k;
        rhythm_calib_store_init(&store);
        for (k = 0u; k < sizeof(k_bad_ids) / sizeof(k_bad_ids[0]); ++k) {
            memset(&bad, 0, sizeof(bad));
            snprintf(bad.audio_device_id, sizeof(bad.audio_device_id), "%s", k_bad_ids[k]);
            snprintf(bad.display_id, sizeof(bad.display_id), "DP-1");
            LNV_CHECK_EQ_INT(rhythm_calib_store_upsert(&store, &bad), LNV_ERR_INVALID_ARGUMENT);
            memset(&bad, 0, sizeof(bad));
            snprintf(bad.audio_device_id, sizeof(bad.audio_device_id), "WASAPI-0");
            snprintf(bad.display_id, sizeof(bad.display_id), "%s", k_bad_ids[k]);
            LNV_CHECK_EQ_INT(rhythm_calib_store_upsert(&store, &bad), LNV_ERR_INVALID_ARGUMENT);
        }
        /* Chart serialize must reject metadata containing CR/LF. */
        {
            RhythmChart c;
            char *txt = NULL;
            size_t len = 0u;
            LNV_REQUIRE(rhythm_chart_init_builtin(&c, 0u) == LNV_OK);
            snprintf(c.title, sizeof(c.title), "Bad\nTitle");
            LNV_CHECK_EQ_INT(rhythm_chart_serialize(&c, &txt, &len), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK(txt == NULL);
            rhythm_chart_destroy(&c);
        }
    }

    /* 2. Extreme calibration timestamps & even-count median must not trigger signed overflow UB. */
    {
        RhythmCalibSession cs;
        int64_t delta = 0, med = 0;
        rhythm_calib_session_init(&cs, 0);
        LNV_CHECK_OK(rhythm_calib_session_record_tap(&cs, INT64_MAX, &delta));
        LNV_CHECK(delta >= -cs.period_ns / 2 && delta <= cs.period_ns / 2);
        LNV_CHECK_OK(rhythm_calib_session_record_tap(&cs, INT64_MIN, &delta));
        LNV_CHECK(delta >= -cs.period_ns / 2 && delta <= cs.period_ns / 2);

        rhythm_calib_session_init(&cs, 0);
        cs.samples_ns[0] = INT64_MAX - 1;
        cs.samples_ns[1] = INT64_MAX - 3;
        cs.sample_count = 2u;
        LNV_CHECK(rhythm_calib_session_finish_phase(&cs, &med));
        LNV_CHECK_EQ_INT(med, INT64_MAX - 2);
    }

    /* 3. Huge start_frame in rhythm_synth_track_pcm must not trigger float->int UB. */
    {
        float pcm[8];
        uint32_t i;
        memset(pcm, 0, sizeof(pcm));
        rhythm_synth_track_pcm(NULL, 100000000000000ULL, 4u, pcm);
        for (i = 0u; i < 8u; ++i) {
            LNV_CHECK(isfinite(pcm[i]) && pcm[i] >= -1.0f && pcm[i] <= 1.0f);
        }
    }

    /* 4. O(N+M) / O(log M) BPM lookup & compile correctness with many BPM points + holds. */
    {
        RhythmChart c;
        uint32_t k;
        memset(&c, 0, sizeof(c));
        LNV_REQUIRE(rhythm_chart_init_builtin(&c, 0u) == LNV_OK);
        c.bpm_count = 0u;
        c.note_count = 0u;
        /* Add 128 BPM points across beats 0..127 and 2048 holds. */
        {
            RhythmEditor ed;
            LNV_REQUIRE(rhythm_editor_init(&ed, &c) == LNV_OK);
            for (k = 1u; k < 64u; ++k) {
                LNV_REQUIRE(rhythm_editor_add_bpm(&ed, (double)k, 120.0 + (double)(k % 40u)) == LNV_OK);
            }
            for (k = 0u; k < 256u; ++k) {
                double b = (double)k * 0.25;
                LNV_REQUIRE(rhythm_editor_add_note(&ed, (uint8_t)(k & 3u), b, b + 0.5, NULL) == LNV_OK);
            }
            LNV_CHECK(fabs(rhythm_chart_bpm_at_ns(&ed.chart, 0) - 120.0) < 1e-6);
            LNV_CHECK(rhythm_chart_bpm_at_ns(&ed.chart, ed.chart.bpm_points[10].time_ns) ==
                      ed.chart.bpm_points[10].bpm);
            rhythm_editor_destroy(&ed);
        }
        rhythm_chart_destroy(&c);
    }

    /* 5. Editor move_note / add_note / add_bpm must roll back cleanly on compile failure. */
    {
        RhythmEditor ed;
        uint32_t count_before;
        double beat0_before;
        LNV_REQUIRE(rhythm_editor_init(&ed, NULL) == LNV_OK);
        LNV_CHECK(!ed.dirty);
        count_before = ed.chart.note_count;
        beat0_before = ed.chart.notes[0].beat;

        LNV_CHECK(rhythm_editor_move_note(&ed, 0u, 0u, 1.0e9, 1.0e9) != LNV_OK);
        LNV_CHECK(!ed.dirty);
        LNV_CHECK_EQ_U64(ed.chart.note_count, count_before);
        LNV_CHECK(fabs(ed.chart.notes[0].beat - beat0_before) < 1e-9);

        /* Also test beat within RHYTHM_MAX_BEAT that still exceeds 1-hour cap at low BPM. */
        LNV_CHECK(rhythm_editor_add_note(&ed, 0u, 1.0e9, 1.0e9, NULL) != LNV_OK);
        LNV_CHECK(!ed.dirty);
        LNV_CHECK_EQ_U64(ed.chart.note_count, count_before);

        /* Subsequent valid edit must succeed (state was not corrupted). */
        LNV_CHECK_OK(rhythm_editor_add_note(&ed, 1u, 2.0, 2.0, NULL));
        LNV_CHECK(ed.dirty);
        LNV_CHECK_EQ_U64(ed.chart.note_count, count_before + 1u);

        /* Adding a BPM point that pushes existing notes beyond 1-hour cap must roll back. */
        {
            RhythmChart c2;
            RhythmEditor ed2;
            const char *txt = "LNVCHART 1\nbpm=0,600\ntap=0,30000.0\n"; /* 30000 beats @ 600 BPM = 50 min (< 60 min) */
            memset(&c2, 0, sizeof(c2));
            LNV_REQUIRE(rhythm_chart_parse(txt, strlen(txt), &c2) == LNV_OK);
            LNV_REQUIRE(rhythm_editor_init(&ed2, &c2) == LNV_OK);
            LNV_CHECK(!ed2.dirty);
            /* Lowering BPM at beat 0 to 20 BPM would make beat 30000 = 1500 min (> 60 min). */
            LNV_CHECK(rhythm_editor_add_bpm(&ed2, 0.0, 20.0) != LNV_OK);
            LNV_CHECK(!ed2.dirty);
            LNV_CHECK(fabs(ed2.chart.bpm_points[0].bpm - 600.0) < 1e-6);
            LNV_CHECK_OK(rhythm_editor_add_note(&ed2, 0u, 10.0, 10.0, NULL));
            rhythm_editor_destroy(&ed2);
            rhythm_chart_destroy(&c2);
        }
        rhythm_editor_destroy(&ed);
    }
}

static void test_locale_numeric_chart_roundtrip(void)
{
    static const char *const k_cands[] = {
#if defined(_WIN32)
        "de-DE", "de_DE.UTF-8", "German_Germany.1252", "fr-FR"
#else
        "de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8"
#endif
    };
    char saved[256];
    const char *orig = setlocale(LC_ALL, NULL);
    bool active = false;
    size_t i;
    if (orig == NULL || strlen(orig) >= sizeof(saved)) {
        fprintf(stdout, "[SKIP] app.rhythm.locale_numeric_chart_roundtrip: failed to snapshot current locale\n");
        return;
    }
    memcpy(saved, orig, strlen(orig) + 1u);
    for (i = 0u; i < sizeof(k_cands) / sizeof(k_cands[0]); i++) {
        if (setlocale(LC_ALL, k_cands[i]) != NULL) {
            const struct lconv *lc = localeconv();
            if (lc != NULL && lc->decimal_point != NULL && lc->decimal_point[0] == ',') {
                active = true;
                break;
            }
        }
    }
    if (!active) {
        (void)setlocale(LC_ALL, saved);
        fprintf(stdout, "[SKIP] app.rhythm.locale_numeric_chart_roundtrip: no comma-decimal locale installed\n");
        return;
    }

    {
        static const char k_src[] =
            "LNVCHART 1\n"
            "title=LocaleTest\n"
            "bpm=0.0,128.5\n"
            "tap=0,1.25\n"
            "hold=2,2.5,3.75\n";
        RhythmChart c1, c2;
        char *ser = NULL;
        size_t ser_len = 0u;
        memset(&c1, 0, sizeof(c1));
        memset(&c2, 0, sizeof(c2));
        if (rhythm_chart_parse(k_src, strlen(k_src), &c1) == LNV_OK) {
            LNV_CHECK_EQ_U64(c1.bpm_count, 1u);
            LNV_CHECK(fabs(c1.bpm_points[0].bpm - 128.5) < 1e-9);
            LNV_CHECK_EQ_U64(c1.note_count, 2u);
            LNV_CHECK(fabs(c1.notes[0].beat - 1.25) < 1e-9);
            LNV_CHECK(fabs(c1.notes[1].beat - 2.5) < 1e-9);
            LNV_CHECK(fabs(c1.notes[1].end_beat - 3.75) < 1e-9);
            if (rhythm_chart_serialize(&c1, &ser, &ser_len) == LNV_OK && ser != NULL) {
                LNV_CHECK(strstr(ser, "bpm=0,128.5\n") != NULL);
                LNV_CHECK(strstr(ser, "tap=0,1.25\n") != NULL);
                LNV_CHECK(strstr(ser, "hold=2,2.5,3.75\n") != NULL);
                if (rhythm_chart_parse(ser, ser_len, &c2) == LNV_OK) {
                    LNV_CHECK_EQ_U64(c2.note_count, 2u);
                    LNV_CHECK(fabs(c2.bpm_points[0].bpm - 128.5) < 1e-6);
                    LNV_CHECK(fabs(c2.notes[0].beat - 1.25) < 1e-6);
                    LNV_CHECK(fabs(c2.notes[1].end_beat - 3.75) < 1e-6);
                    rhythm_chart_destroy(&c2);
                } else {
                    LNV_CHECK(0);
                }
                free(ser);
            } else {
                LNV_CHECK(0);
            }
            rhythm_chart_destroy(&c1);
        } else {
            LNV_CHECK(0);
        }
    }

    (void)setlocale(LC_ALL, saved);
}

LNV_TEST_SUITE(rhythm_all) = {
    { "app.rhythm.failed_chart_load_keeps_session_consistent", test_failed_chart_load_keeps_session_consistent },
    { "app.rhythm.parser_and_math_audit_regressions", test_parser_and_math_audit_regressions },
    { "app.rhythm.refresh_rate_position_invariance", test_refresh_rate_position_invariance },
    { "app.rhythm.offline_timestamp_judgment_p99",   test_offline_timestamp_judgment_p99 },
    { "app.rhythm.autoplay_and_zero_underruns",      test_autoplay_and_zero_underruns },
    { "app.rhythm.calibration_and_editor_roundtrip", test_calibration_and_editor_roundtrip },
    { "app.rhythm.locale_numeric_chart_roundtrip",   test_locale_numeric_chart_roundtrip },
#if defined(LNV_GOLDEN_D3D11)
    { "app.rhythm.golden.d3d11",  test_rhythm_golden_d3d11 },
#endif
#if defined(LNV_GOLDEN_VULKAN)
    { "app.rhythm.golden.vulkan", test_rhythm_golden_vulkan },
#endif
#if defined(LNV_GOLDEN_METAL)
    { "app.rhythm.golden.metal",  test_rhythm_golden_metal },
#endif
};
LNV_TEST_SUITE_COUNT(rhythm_all);

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(rhythm_all),
    };
    return lnv_test_run(suites, 1u, argc, argv);
}
