/*
 * Lunivect Player Demo tests (T3-VAL-01).
 * SPDX-License-Identifier: MIT
 *
 *   1. `app.player_demo.functional`: headless end-to-end verification of 20,000 synthetic tracks,
 *      virtualized ListView, instant search filter (<= 50 ms Release), real Media WAV decode ->
 *      LnvMediaAudioFeeder -> Audio offline engine, waveform peak pyramid, 2048-pt FFT spectrum,
 *      STANDARD (10-band EQ + Stretch) vs BITPERFECT chain transparency, and dual .lnvl/.lnvlb load.
 *   2. `app.player_demo.golden.{d3d11,vulkan,metal}`: deterministic cross-backend offscreen Goldens
 *      (`player_demo_standard_100` & `player_demo_bitperfect_100`) using vendored IBM Plex Sans.
 */
#include "player_core.h"
#include "osu_importer.h"
#include "player_bg.h"
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_widgets.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <direct.h>
#  include <process.h>
#  include <sys/stat.h>
#  define lnv_test_mkdir_(p) _mkdir(p)
#  define lnv_test_rmdir_(p) _rmdir(p)
#  define lnv_test_getpid_() _getpid()
#else
#  include <sys/stat.h>
#  include <unistd.h>
#  define lnv_test_mkdir_(p) mkdir((p), 0700)
#  define lnv_test_rmdir_(p) rmdir(p)
#  define lnv_test_getpid_() ((int)getpid())
#endif

static void step_ui_frame_(LnvUi *ui, float w, float h, int64_t t_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ms * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void test_player_demo_functional(void)
{
    int pass;
    /* Pass 0: load .lnvl text; Pass 1: load compiled .lnvlb binary. */
    for (pass = 0; pass < 2; ++pass) {
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvUi *ui = NULL;
        LnvPlayerOptions po;
        LnvPlayerState st;
        double search_ms = 0.0;
        uint32_t realized = 0u;
        const LnvAudioPeak *peaks = NULL;
        uint32_t got_peaks = 0u;
        float max_peak = 0.0f;
        uint32_t k;

        cd.flags |= LNV_CONTEXT_CHECK_THREAD;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(ui, NULL));

        memset(&po, 0, sizeof(po));
        po.use_binary = (pass == 1);
        po.layout_path = po.use_binary ? LNV_PLAYER_DEMO_LNVLB_PATH : LNV_PLAYER_DEMO_LNVL_PATH;
        po.offline_audio = true;
        po.start_bitperfect = false;
        po.track_count = LNV_PLAYER_DEFAULT_TRACK_COUNT;
        po.theme = LNV_BUILTIN_THEME_DARK;

        LNV_REQUIRE(lnv_player_init(ctx, ui, &po, &st) == LNV_OK);
        LNV_CHECK_EQ_U64(st.track_count, 20000u);
        LNV_CHECK_EQ_U64(st.filtered_count, 20000u);

        step_ui_frame_(ui, 1120.0f, 700.0f, 16);

        /* Virtualized ListView must realize only visible + overscan rows, NOT 20,000! */
        realized = lnv_node_child_count(ui, st.n_list);
        LNV_CHECK(realized > 5u && realized < 120u);
        {
            /* Verify each realized row's text cells enforce single-line ellipsis (no 2nd-line clip). */
            LnvNode first_row = lnv_node_first_child(ui, st.n_list);
            LnvNode t_title = lnv_node_first_child(ui, first_row);
            LnvNode t_fmt = lnv_node_next_sibling(ui, t_title);
            LnvValue v;
            LNV_CHECK(!lnv_node_is_null(t_title) && !lnv_node_is_null(t_fmt));
            LNV_CHECK_OK(lnv_node_get(ui, t_title, LNV_PROP_MAX_LINES, &v));
            LNV_CHECK_EQ_INT(v.u.i, 1);
            LNV_CHECK_OK(lnv_node_get(ui, t_title, LNV_PROP_TEXT_OVERFLOW, &v));
            LNV_CHECK_EQ_U64((uint64_t)v.u.bits, (uint64_t)LNV_TEXT_OVERFLOW_ELLIPSIS);
            LNV_CHECK_OK(lnv_node_get(ui, t_fmt, LNV_PROP_MAX_LINES, &v));
            LNV_CHECK_EQ_INT(v.u.i, 1);
            LNV_CHECK_OK(lnv_node_get(ui, t_fmt, LNV_PROP_TEXT_OVERFLOW, &v));
            LNV_CHECK_EQ_U64((uint64_t)v.u.bits, (uint64_t)LNV_TEXT_OVERFLOW_ELLIPSIS);
        }

        /* Instant search over 20,000 tracks (<= 50 ms target in Release). */
        LNV_CHECK_OK(lnv_player_set_filter(&st, "Nocturne", &search_ms));
        LNV_CHECK(st.filtered_count > 500u && st.filtered_count < 2500u);
        printf("  [player-demo %s] filter('Nocturne') -> %u / 20000 tracks in %.2f ms\n",
               po.use_binary ? ".lnvlb" : ".lnvl", (unsigned)st.filtered_count, search_ms);
#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#    define LNV_PD_SANITIZED_ 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#  define LNV_PD_SANITIZED_ 1
#endif
#if defined(NDEBUG) && !defined(LNV_PD_SANITIZED_)
        LNV_CHECK(search_ms <= 50.0);
#endif
#undef LNV_PD_SANITIZED_

        LNV_CHECK_OK(lnv_player_set_filter(&st, "96k", &search_ms));
        LNV_CHECK(st.filtered_count > 1000u && st.filtered_count < 10000u);
        LNV_CHECK_OK(lnv_player_set_filter(&st, "Opus", &search_ms));
        LNV_CHECK(st.filtered_count > 1000u && st.filtered_count < 10000u);
        LNV_CHECK_OK(lnv_player_set_filter(&st, "", &search_ms));
        LNV_CHECK_EQ_U64(st.filtered_count, 20000u);

        /* A track changes places, and the one that is playing is the same as before. The search finds some, and then none can. */
        {
            const uint32_t row = 2u;
            step_ui_frame_(ui, 1120.0f, 700.0f, 20);
            LNV_CHECK_OK(lnv_list_view_set_selection(ui, st.n_list, &row, 1u)); /* and plays */
            step_ui_frame_(ui, 1120.0f, 700.0f, 22);
            LNV_CHECK_EQ_U64(st.current_track_idx, 2u);
            LNV_CHECK_OK(lnv_ui_move_selected(ui, st.n_list, 2));
            step_ui_frame_(ui, 1120.0f, 700.0f, 24);
            LNV_CHECK_EQ_U64(st.tracks[2].id, 3u);
            LNV_CHECK_EQ_U64(st.tracks[3].id, 4u);
            LNV_CHECK_EQ_U64(st.tracks[4].id, 2u);
            LNV_CHECK_EQ_U64(st.current_track_idx, 4u);
            LNV_CHECK(lnv_list_view_is_selected(ui, st.n_list, 4u));
            LNV_CHECK_OK(lnv_player_set_filter(&st, "Opus", &search_ms));
            step_ui_frame_(ui, 1120.0f, 700.0f, 26);
            LNV_CHECK_EQ_INT(lnv_ui_move_selected(ui, st.n_list, 1), LNV_ERR_PRECONDITION);
            LNV_CHECK_OK(lnv_player_set_filter(&st, "", &search_ms));
            step_ui_frame_(ui, 1120.0f, 700.0f, 28);
            LNV_CHECK_OK(lnv_ui_move_selected(ui, st.n_list, -2));
            LNV_CHECK_EQ_U64(st.tracks[2].id, 2u);
        }

        /* Waveform peak pyramid built via real Media decode -> LnvAudioWaveformBuilder. */
        LNV_REQUIRE(st.waveform != NULL);
        LNV_CHECK(lnv_audio_waveform_level_count(st.waveform) >= 1u);
        got_peaks = lnv_audio_waveform_level_peaks(st.waveform, 0u, &peaks);
        LNV_CHECK(got_peaks > 0u && peaks != NULL);
        for (k = 0u; k < got_peaks && k < 64u; ++k) {
            float a = fabsf(peaks[k].max_sample);
            if (a > max_peak) max_peak = a;
        }
        LNV_CHECK(max_peak > 0.1f);

        /* Enable stretch 1.25x / +2 st + EQ in STANDARD mode, pump real Media -> Audio offline render. */
        LNV_CHECK_OK(lnv_player_set_stretch(&st, 125.0f, 2.0f));
        LNV_CHECK_OK(lnv_player_step_offline(&st, 24u));
        LNV_CHECK(st.pos_sec > 0.05);
        LNV_CHECK(!st.chain_info.is_bitperfect);
        LNV_CHECK(st.chain_info.dsp_active);
        LNV_CHECK(st.peak_fft_db > -45.0f);

        /* Seek to 50% and verify content clock moves forward. */
        LNV_CHECK_OK(lnv_player_seek_fraction(&st, 0.5f));
        LNV_CHECK_OK(lnv_player_step_offline(&st, 8u));
        LNV_CHECK(st.pos_sec >= 0.90);

        /* Switch to BITPERFECT mode: integer S16 passthrough, DSP bypassed, chain transparency true! */
        LNV_CHECK_OK(lnv_player_set_bitperfect(&st, true));
        LNV_CHECK_OK(lnv_player_step_offline(&st, 16u));
        LNV_CHECK(st.chain_info.is_bitperfect);
        LNV_CHECK(!st.chain_info.dsp_active);
        LNV_CHECK(!st.chain_info.is_resampled);
        LNV_CHECK(st.peak_fft_db > -45.0f);

        /* Switch back to STANDARD and step UI cleanly. */
        LNV_CHECK_OK(lnv_player_set_bitperfect(&st, false));
        step_ui_frame_(ui, 1120.0f, 700.0f, 32);

        lnv_player_destroy(&st);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
}

/* ==== Offscreen Cross-Backend Goldens (D3D11 / Vulkan / Metal) =============================== */

static uint32_t pd_device_flags_(LnvGpuBackend backend)
{
    const char *hw = getenv("LNV_GOLDEN_HARDWARE");
    bool use_hw = (backend == LNV_GPU_BACKEND_METAL) ||
                  (hw != NULL && hw[0] != '\0' && strcmp(hw, "0") != 0);
#if defined(__ANDROID__)
    use_hw = true;
#endif
    uint32_t flags = use_hw ? 0u : LNV_GPU_DEVICE_SOFTWARE;
    const char *v = getenv("LNV_TEST_VK_VALIDATION");
    if (backend == LNV_GPU_BACKEND_VULKAN && v != NULL && v[0] == '1') {
        flags |= LNV_GPU_DEVICE_DEBUG;
    }
    return flags;
}

static const char *pd_backend_name_(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    default:                     return "unknown";
    }
}

static void render_and_check_golden_(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui,
                                     LnvGpuBackend backend, const char *scene_name,
                                     uint32_t W, uint32_t H, int64_t t_ms)
{
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    size_t row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    size_t total_bytes = row_bytes * (size_t)H;
    unsigned char *rgba = NULL;
    char msg[256];

    step_ui_frame_(ui, (float)W, (float)H, t_ms);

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
    rt.clear_color = lnv_color8(24u, 26u, 32u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = t_ms * LNV_NS_PER_MS;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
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

    if (!golden_check(pd_backend_name_(backend), scene_name, rgba, W, H, msg, sizeof(msg))) {
        lnv_test_fail(__FILE__, __LINE__, msg);
    }
    free(rgba);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
}

static void run_player_golden_suite_(LnvGpuBackend backend)
{
    const uint32_t W = 960u;
    const uint32_t H = 600u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *plex_ttf = NULL;
    size_t plex_sz = 0u;
    LnvUi *ui = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvPlayerOptions po;
    LnvPlayerState st;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = pd_device_flags_(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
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

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);

    memset(&po, 0, sizeof(po));
    po.use_binary = true;
    po.layout_path = LNV_PLAYER_DEMO_LNVLB_PATH;
    po.offline_audio = true;
    po.start_bitperfect = false;
    po.track_count = LNV_PLAYER_DEFAULT_TRACK_COUNT;
    po.theme = LNV_BUILTIN_THEME_DARK;
    LNV_REQUIRE(lnv_player_init(ctx, ui, &po, &st) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));

    /* Scene 1: STANDARD + EQ + Stretch (1.25x / +2 st), 20,000 tracks, live waveform + FFT spectrum. */
    LNV_CHECK_OK(lnv_player_set_stretch(&st, 125.0f, 2.0f));
    LNV_CHECK_OK(lnv_player_step_offline(&st, 24u));
    render_and_check_golden_(dev, r2d, ui, backend, "player_demo_standard_100", W, H, 32);

    /* Scene 2: BITPERFECT integer passthrough + filtered search "Nocturne" (pin filter text for determinism). */
    LNV_CHECK_OK(lnv_player_set_filter(&st, "Nocturne", NULL));
    {
        LnvValue fixed_lbl;
        memset(&fixed_lbl, 0, sizeof(fixed_lbl));
        fixed_lbl.type = LNV_VALUE_STRING;
        fixed_lbl.u.str.ptr = "Filter: deterministic";
        fixed_lbl.u.str.len = strlen(fixed_lbl.u.str.ptr);
        LNV_CHECK_OK(lnv_store_set(st.store, "lib.search_ms_text", &fixed_lbl));
    }
    LNV_CHECK_OK(lnv_player_set_bitperfect(&st, true));
    LNV_CHECK_OK(lnv_player_step_offline(&st, 16u));
    render_and_check_golden_(dev, r2d, ui, backend, "player_demo_bitperfect_100", W, H, 64);

    lnv_player_destroy(&st);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(plex_ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#if defined(LNV_GOLDEN_D3D11)
static void test_player_golden_d3d11(void) { run_player_golden_suite_(LNV_GPU_BACKEND_D3D11); }
#endif
#if defined(LNV_GOLDEN_VULKAN)
static void test_player_golden_vulkan(void) { run_player_golden_suite_(LNV_GPU_BACKEND_VULKAN); }
#endif
#if defined(LNV_GOLDEN_METAL)
static void test_player_golden_metal(void) { run_player_golden_suite_(LNV_GPU_BACKEND_METAL); }
#endif

/* ==== T4-VAL-03: Background video, Storyboard sync, read-only osu! import & endurance ======== */

static bool pd_write_text_file_(const char *path, const char *text)
{
    FILE *fp = fopen(path, "wb");
    size_t n;
    if (fp == NULL) return false;
    n = strlen(text);
    if (fwrite(text, 1u, n, fp) != n) {
        fclose(fp);
        return false;
    }
    fclose(fp);
    return true;
}

static bool pd_mkdir_utf8_(const char *path)
{
#if defined(_WIN32)
    WCHAR wpath[512];
    size_t wlen = 0u;
    if (lnv_utf8_to_utf16(path, strlen(path), NULL, 0u, &wlen) != LNV_OK || wlen + 1u > 512u) return false;
    (void)lnv_utf8_to_utf16(path, strlen(path), (uint16_t *)wpath, wlen, &wlen);
    wpath[wlen] = 0;
    return CreateDirectoryW(wpath, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
#else
    return mkdir(path, 0700) == 0;
#endif
}

static bool pd_write_text_file_utf8_(const char *path, const char *text)
{
#if defined(_WIN32)
    WCHAR wpath[512];
    size_t wlen = 0u;
    FILE *fp;
    size_t n;
    if (lnv_utf8_to_utf16(path, strlen(path), NULL, 0u, &wlen) != LNV_OK || wlen + 1u > 512u) return false;
    (void)lnv_utf8_to_utf16(path, strlen(path), (uint16_t *)wpath, wlen, &wlen);
    wpath[wlen] = 0;
    fp = _wfopen(wpath, L"wb");
    if (fp == NULL) return false;
    n = strlen(text);
    if (fwrite(text, 1u, n, fp) != n) { fclose(fp); return false; }
    fclose(fp);
    return true;
#else
    return pd_write_text_file_(path, text);
#endif
}

static void pd_remove_utf8_(const char *path)
{
#if defined(_WIN32)
    WCHAR wpath[512];
    size_t wlen = 0u;
    if (lnv_utf8_to_utf16(path, strlen(path), NULL, 0u, &wlen) == LNV_OK && wlen + 1u <= 512u) {
        (void)lnv_utf8_to_utf16(path, strlen(path), (uint16_t *)wpath, wlen, &wlen);
        wpath[wlen] = 0;
        (void)DeleteFileW(wpath);
    }
#else
    (void)remove(path);
#endif
}

static void pd_rmdir_utf8_(const char *path)
{
#if defined(_WIN32)
    WCHAR wpath[512];
    size_t wlen = 0u;
    if (lnv_utf8_to_utf16(path, strlen(path), NULL, 0u, &wlen) == LNV_OK && wlen + 1u <= 512u) {
        (void)lnv_utf8_to_utf16(path, strlen(path), (uint16_t *)wpath, wlen, &wlen);
        wpath[wlen] = 0;
        (void)RemoveDirectoryW(wpath);
    }
#else
    (void)rmdir(path);
#endif
}

static void test_osu_audit_regressions(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvOsuBeatmap bm;

    /* 1. Embedded NUL byte in path fields must be rejected and flag rejected_unsafe_path. */
    {
        static const uint8_t k_nul_osu[] =
            "osu file format v14\n[General]\nAudioFilename: a.mp3\0/../evil\n"
            "[Metadata]\nTitle: NulTest\n"
            "[Events]\n0,0,\"bg.png\0/../x\"\nVideo,0,\"v.mp4\0/../y\"\n"
            "Sprite,Background,Centre,\"sp.png\0/../z\",0,0\n";
        LNV_REQUIRE(lnv_osu_parse_beatmap_mem(k_nul_osu, sizeof(k_nul_osu) - 1u, &bm) == LNV_OK);
        LNV_CHECK(bm.rejected_unsafe_path);
        LNV_CHECK(bm.audio_file[0] == '\0');
        LNV_CHECK(bm.bg_image_file[0] == '\0');
        LNV_CHECK(!bm.has_bg_video);
        LNV_CHECK(bm.bg_video_file[0] == '\0');
    }

    /* 2. Integer overflow in BeatmapID / BeatmapSetID must be rejected, not silently saturated. */
    {
        static const char k_ovf_osu[] =
            "osu file format v14\n[Metadata]\nTitle: OvfTest\n"
            "BeatmapID: 99999999999999999999\nBeatmapSetID: -99999999999999999999\n";
        LNV_REQUIRE(lnv_osu_parse_beatmap_mem((const uint8_t *)k_ovf_osu, sizeof(k_ovf_osu) - 1u, &bm) == LNV_OK);
        LNV_CHECK_EQ_INT(bm.beatmap_id, 0);
        LNV_CHECK_EQ_INT(bm.beatmap_set_id, 0);
    }

    /* 3. Root stray .osb must NOT leak into child subdirectory beatmaps;
     *    Unicode CJK folder & .osu/.osb filenames must import cleanly on Windows & POSIX. */
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    {
        char root_dir[256], sub_ascii[320], sub_cjk[320];
        char stray_osb[384], ascii_osu[384], cjk_osu[384], cjk_osb[384];
        LnvOsuImportedEntry entries[8];
        uint32_t count = 0u, i;
        const LnvOsuBeatmap *bm_ascii = NULL, *bm_cjk = NULL;

        snprintf(root_dir, sizeof(root_dir), "%s/lnv_osu_audit_%d", LNV_GOLDEN_OUT_DIR, lnv_test_getpid_());
        (void)lnv_test_mkdir_(LNV_GOLDEN_OUT_DIR);
        LNV_REQUIRE(pd_mkdir_utf8_(root_dir));
        snprintf(sub_ascii, sizeof(sub_ascii), "%s/100_AsciiSet", root_dir);
        /* UTF-8 bytes for "101_日本語テスト" and "譜面" to stay pure ASCII in C source. */
        snprintf(sub_cjk, sizeof(sub_cjk), "%s/101_\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88", root_dir);
        LNV_REQUIRE(pd_mkdir_utf8_(sub_ascii));
        LNV_REQUIRE(pd_mkdir_utf8_(sub_cjk));

        snprintf(stray_osb, sizeof(stray_osb), "%s/stray.osb", root_dir);
        snprintf(ascii_osu, sizeof(ascii_osu), "%s/plain.osu", sub_ascii);
        snprintf(cjk_osu, sizeof(cjk_osu), "%s/\xE8\xAD\x9C\xE9\x9D\xA2.osu", sub_cjk);
        snprintf(cjk_osb, sizeof(cjk_osb), "%s/\xE8\xAD\x9C\xE9\x9D\xA2.osb", sub_cjk);

        LNV_REQUIRE(pd_write_text_file_utf8_(stray_osb,
            "[Events]\nSprite,Overlay,Centre,\"stray.png\",320,240\n F,0,0,500,0.0,1.0\n"));
        LNV_REQUIRE(pd_write_text_file_utf8_(ascii_osu,
            "osu file format v14\n[General]\nAudioFilename: a.ogg\n[Metadata]\nTitle: PlainSub\n"));
        LNV_REQUIRE(pd_write_text_file_utf8_(cjk_osu,
            "osu file format v14\n[General]\nAudioFilename: song.ogg\n[Metadata]\nTitle: CjkSet\n"));
        LNV_REQUIRE(pd_write_text_file_utf8_(cjk_osb,
            "[Events]\nSprite,Overlay,Centre,\"cjk.png\",320,240\n S,0,0,500,0.5,1.5\n"));

        LNV_REQUIRE(lnv_osu_import_dir(ctx, root_dir, entries, 8u, &count) == LNV_OK);
        LNV_CHECK_EQ_U64(count, 2u);
        for (i = 0u; i < count; ++i) {
            if (strcmp(entries[i].beatmap.title, "PlainSub") == 0) bm_ascii = &entries[i].beatmap;
            if (strcmp(entries[i].beatmap.title, "CjkSet") == 0) bm_cjk = &entries[i].beatmap;
        }
        LNV_REQUIRE(bm_ascii != NULL);
        LNV_REQUIRE(bm_cjk != NULL);
        /* Root stray.osb must not bleed into sub_ascii/plain.osu. */
        LNV_CHECK_EQ_U64(bm_ascii->sb_command_count, 0u);
        /* CJK sibling .osb must merge cleanly into CJK .osu (exactly 1 S command, not stray.osb's F). */
        LNV_CHECK_EQ_U64(bm_cjk->sb_command_count, 1u);

        pd_remove_utf8_(stray_osb);
        pd_remove_utf8_(ascii_osu);
        pd_remove_utf8_(cjk_osu);
        pd_remove_utf8_(cjk_osb);
        pd_rmdir_utf8_(sub_ascii);
        pd_rmdir_utf8_(sub_cjk);
        pd_rmdir_utf8_(root_dir);
    }
    lnv_context_destroy(ctx);
}

static void test_opus_bg_storyboard_osu(void)
{
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvUi *ui = NULL;
    LnvNode root = {0}, vv = {0};
    LnvPlayerBgState bg;
    char root_dir[256], set1_dir[320], set2_dir[320];
    char osu1_path[384], osb1_path[384], osu2_path[384];
    LnvOsuImportedEntry entries[8];
    uint32_t imported = 0u;
    const LnvOsuBeatmap *bm_valid = NULL;
    const LnvOsuBeatmap *bm_bad = NULL;
    LnvStoryboard *sb = NULL;
    char video_path[512];
    struct stat st_before, st_after;
    uint32_t i;

    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 1. Synthetic osu! directory read-only import + path-traversal rejection. */
    snprintf(root_dir, sizeof(root_dir), "%s/lnv_osu_val_%d", LNV_GOLDEN_OUT_DIR, lnv_test_getpid_());
    (void)lnv_test_mkdir_(LNV_GOLDEN_OUT_DIR);
    (void)lnv_test_mkdir_(root_dir);
    snprintf(set1_dir, sizeof(set1_dir), "%s/1001_Horizon", root_dir);
    snprintf(set2_dir, sizeof(set2_dir), "%s/1002_Malicious", root_dir);
    (void)lnv_test_mkdir_(set1_dir);
    (void)lnv_test_mkdir_(set2_dir);

    snprintf(osu1_path, sizeof(osu1_path), "%s/horizon_4k.osu", set1_dir);
    snprintf(osb1_path, sizeof(osb1_path), "%s/horizon.osb", set1_dir);
    snprintf(osu2_path, sizeof(osu2_path), "%s/traversal.osu", set2_dir);

    LNV_REQUIRE(pd_write_text_file_(osu1_path,
        "osu file format v14\n"
        "[General]\nAudioFilename: audio.wav\nAudioLeadIn: 250\nMode: 3\n"
        "[Metadata]\nTitle: Synthetic Horizon\nTitleUnicode: Synthetic Horizon\n"
        "Artist: Lunivect Synth\nCreator: Validator\nVersion: 4K\nBeatmapID: 1001\nBeatmapSetID: 500\n"
        "[Events]\n0,0,\"bg/cover.png\",0,0\nVideo,0,\"av1_bt601_8bit_gop15.mp4\"\n2,400,600\n"
        "Sprite,Background,Centre,\"bg/flash.png\",320,240\n"
        " F,0,0,1000,0.0,1.0\n"
        " M,0,0,1000,100,200,300,400\n"
        "[TimingPoints]\n0,333.333333,4,1,0,100,1,0\n"
        "[HitObjects]\n64,192,2000,1,0,0:0:0:0:\n"));
    LNV_REQUIRE(pd_write_text_file_(osb1_path,
        "[Events]\nSprite,Overlay,Centre,\"sb/ring.png\",320,240\n"
        "_S,0,0,1000,0.5,1.5\n"));
    LNV_REQUIRE(pd_write_text_file_(osu2_path,
        "osu file format v14\n"
        "[General]\nAudioFilename: ../../etc/passwd\n"
        "[Metadata]\nTitle: Traversal Probe\n"
        "[Events]\n0,0,\"C:\\Windows\\system.ini\"\nVideo,0,\"../secret.mp4\"\n"));

    LNV_REQUIRE(stat(osu1_path, &st_before) == 0);
    LNV_REQUIRE(lnv_osu_import_dir(ctx, root_dir, entries, 8u, &imported) == LNV_OK);
    LNV_CHECK_EQ_U64(imported, 2u);
    LNV_REQUIRE(stat(osu1_path, &st_after) == 0);
    /* Read-only invariant: source files are untouched (size & mtime identical). */
    LNV_CHECK_EQ_INT((int64_t)st_before.st_size, (int64_t)st_after.st_size);
    LNV_CHECK_EQ_INT((int64_t)st_before.st_mtime, (int64_t)st_after.st_mtime);

    for (i = 0u; i < imported; ++i) {
        if (strcmp(entries[i].beatmap.title, "Synthetic Horizon") == 0) bm_valid = &entries[i].beatmap;
        if (strcmp(entries[i].beatmap.title, "Traversal Probe") == 0) bm_bad = &entries[i].beatmap;
    }
    LNV_REQUIRE(bm_valid != NULL);
    LNV_REQUIRE(bm_bad != NULL);
    LNV_CHECK(strcmp(bm_valid->audio_file, "audio.wav") == 0);
    LNV_CHECK(strcmp(bm_valid->bg_image_file, "bg/cover.png") == 0);
    LNV_CHECK(bm_valid->has_bg_video);
    LNV_CHECK(strcmp(bm_valid->bg_video_file, "av1_bt601_8bit_gop15.mp4") == 0);
    LNV_CHECK(!bm_valid->rejected_unsafe_path);
    LNV_CHECK(fabs(bm_valid->bpm - 180.0) < 0.05);
    LNV_CHECK_EQ_U64(bm_valid->break_count, 1u);
    /* F + M(X,Y) from .osu + S from sibling .osb = 4 storyboard commands. */
    LNV_CHECK_EQ_U64(bm_valid->sb_command_count, 4u);

    /* Malicious traversal paths must all be rejected cleanly. */
    LNV_CHECK(bm_bad->rejected_unsafe_path);
    LNV_CHECK(bm_bad->audio_file[0] == '\0');
    LNV_CHECK(bm_bad->bg_image_file[0] == '\0');
    LNV_CHECK(!bm_bad->has_bg_video);
    LNV_CHECK(bm_bad->bg_video_file[0] == '\0');

    /* Windows reserved device names (per-segment, case-insensitive, bare or with extensions)
     * and segments ending with '.' or space must be rejected; safe near-lookalikes stay allowed. */
    {
        static const char *const k_rejected[] = {
            "CON", "con", "Con.ogg", "NUL", "sub/nul.mp4", "AUX.wav", "prn.txt",
            "COM0", "COM0.png", "COM1", "com9.mp3", "LPT0", "LPT0.png",
            "sub/LPT1/bg.png", "lpt9.tar.gz", "con .ogg",
            "CONIN$", "conin$.ogg", "CONOUT$", "sub/ConOut$.mp4",
            "COM\xC2\xB9", "com\xC2\xB2.mp3", "LPT\xC2\xB3.png", "sub/lpt\xC2\xB9/bg.png",
            "dir./file.png", "dir /file.png", "\"file.png.\"", "\"file.png \"",
            "sub/aux.bg.png", "PRN\\audio.ogg", "bad\x7F.ogg"
        };
        static const char *const k_allowed[] = {
            "audio.wav", "CONSOLE.ogg", "null_check.mp4", "COM10.wav",
            "LPT10.mp4", "my_con/sub.v2.png", "bg/cover.png"
        };
        char san[256];
        size_t k;
        LnvOsuBeatmap bm_dev;
        static const char k_dev_osu[] =
            "osu file format v14\n[General]\nAudioFilename: CON\n"
            "[Metadata]\nTitle: Device Name Probe\n"
            "[Events]\n0,0,\"aux.png\"\nVideo,0,\"sub/nul.mp4\"\n";

        for (k = 0u; k < sizeof(k_rejected) / sizeof(k_rejected[0]); ++k) {
            LNV_CHECK(!lnv_osu_sanitize_rel_path(k_rejected[k], san, sizeof(san)));
            LNV_CHECK(san[0] == '\0');
        }
        for (k = 0u; k < sizeof(k_allowed) / sizeof(k_allowed[0]); ++k) {
            LNV_CHECK(lnv_osu_sanitize_rel_path(k_allowed[k], san, sizeof(san)));
            LNV_CHECK(san[0] != '\0');
        }
        LNV_REQUIRE(lnv_osu_parse_beatmap_mem((const uint8_t *)k_dev_osu, sizeof(k_dev_osu) - 1u, &bm_dev) == LNV_OK);
        LNV_CHECK(bm_dev.rejected_unsafe_path);
        LNV_CHECK(bm_dev.audio_file[0] == '\0');
        LNV_CHECK(bm_dev.bg_image_file[0] == '\0');
        LNV_CHECK(!bm_dev.has_bg_video);
        LNV_CHECK(bm_dev.bg_video_file[0] == '\0');
    }

    /* Clean up synthetic temp files immediately after read-only import check. */
    (void)remove(osu1_path);
    (void)remove(osb1_path);
    (void)remove(osu2_path);
    (void)lnv_test_rmdir_(set1_dir);
    (void)lnv_test_rmdir_(set2_dir);
    (void)lnv_test_rmdir_(root_dir);

    /* 2. Compile osu! storyboard -> LnvStoryboard & orchestrate with VideoView + MediaPlayer. */
#if defined(LNV_GOLDEN_D3D11)
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#elif defined(LNV_GOLDEN_METAL)
    dd.backend = LNV_GPU_BACKEND_METAL;
#elif defined(LNV_GOLDEN_VULKAN)
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(ctx, &dd, &gpu) != LNV_OK) {
        dd.flags = 0u;
        LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &gpu) == LNV_OK);
    }
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_EXTENDED) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_VIDEO_VIEW, &vv) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, vv) == LNV_OK);

    LNV_REQUIRE(lnv_player_bg_init(ctx, gpu, ui, vv, true, &bg) == LNV_OK);
    LNV_REQUIRE(lnv_osu_build_storyboard(ctx, bm_valid, &sb) == LNV_OK);
    LNV_REQUIRE(lnv_player_bg_set_storyboard(&bg, sb) == LNV_OK);

    snprintf(video_path, sizeof(video_path), "%s/av1_bt601_8bit_gop15.mp4", LNV_MEDIA_FIXTURES_DIR);
    LNV_REQUIRE(lnv_player_bg_open_video(&bg, video_path, bm_valid->bg_video_offset_ms) == LNV_OK);

    /* Step audio content clock forward across 0..500 ms (gen=1), checking Storyboard & VideoView sync. */
    for (i = 0u; i <= 15u; ++i) {
        int64_t content_ns = (int64_t)i * 33333333LL;
        LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_player_bg_sync(&bg, content_ns, 1u, content_ns + 1000000LL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(gpu) == LNV_OK);
        if (i > 0u) {
            LNV_CHECK_NEAR((double)bg.last_video_sync_err_ns / (double)LNV_NS_PER_MS, 0.0, 34.0);
        }
    }
    /* At t = 500 ms: opacity == 0.5, pos_x == 200, pos_y == 300, scale == 1.0, break@400ms fired. */
    LNV_CHECK(fabsf(bg.sb_opacity - 0.5f) < 0.02f);
    LNV_CHECK(fabsf(bg.sb_pos_x - 200.0f) < 2.0f);
    LNV_CHECK(fabsf(bg.sb_pos_y - 300.0f) < 2.0f);
    LNV_CHECK(fabsf(bg.sb_scale - 1.0f) < 0.02f);
    LNV_CHECK(bg.markers_fired >= 2u);
    LNV_CHECK(bg.video_frames_presented >= 10u);

    /* Audio Seek backward to 200 ms with generation + 1 (gen=2): Storyboard & video must reset cleanly. */
    {
        uint32_t markers_before_seek = bg.markers_fired;
        LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_player_bg_sync(&bg, 200 * LNV_NS_PER_MS, 2u, 200 * LNV_NS_PER_MS + 1000000LL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(gpu) == LNV_OK);
        LNV_CHECK_EQ_U64(bg.synced_generation, 2u);
        LNV_CHECK(fabsf(bg.sb_opacity - 0.2f) < 0.02f);
        LNV_CHECK(fabsf(bg.sb_pos_x - 140.0f) < 2.0f);
        LNV_CHECK(fabsf(bg.sb_scale - 0.7f) < 0.02f);
        /* Backward seek must not spuriously fire future markers (break@400ms). */
        LNV_CHECK_EQ_U64(bg.markers_fired, markers_before_seek);
    }

    /* Audio Seek forward to 800 ms with generation + 1 (gen=3): values snap to t=800 ms accurately. */
    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_player_bg_sync(&bg, 800 * LNV_NS_PER_MS, 3u, 800 * LNV_NS_PER_MS + 1000000LL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(gpu) == LNV_OK);
    LNV_CHECK_EQ_U64(bg.synced_generation, 3u);
    LNV_CHECK(fabsf(bg.sb_opacity - 0.8f) < 0.02f);
    LNV_CHECK(fabsf(bg.sb_pos_x - 260.0f) < 2.0f);
    LNV_CHECK(fabsf(bg.sb_scale - 1.3f) < 0.02f);

    (void)lnv_gpu_wait_idle(gpu);
    lnv_storyboard_release(sb);
    lnv_player_bg_destroy(&bg);
    lnv_ui_destroy(ui);
    lnv_gpu_device_destroy(gpu);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_endurance_short(void)
{
    LnvTrackingAllocator trk;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvPlayerOptions po;
    LnvPlayerState st;
    LnvPlayerBgState bg;
    LnvOsuBeatmap bm;
    LnvStoryboard *sb = NULL;
    LnvAllocStats s_warm = {0}, s_mid = {0}, s_end = {0};
    uint32_t live_warm, live_end;
    uint32_t frame;
    const uint32_t k_warmup_frames = 200u;
    const uint32_t k_total_frames = 10000u;
    uint32_t gen = 1u;
    LnvNode no_node = {0};

    LNV_REQUIRE(lnv_tracking_allocator_init(&trk, NULL) == LNV_OK);
    cd.allocator = &trk.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    memset(&po, 0, sizeof(po));
    po.use_binary = true;
    po.layout_path = LNV_PLAYER_DEMO_LNVLB_PATH;
    po.offline_audio = true;
    po.start_bitperfect = false;
    po.track_count = 1000u;
    po.theme = LNV_BUILTIN_THEME_DARK;
    LNV_REQUIRE(lnv_player_init(ctx, ui, &po, &st) == LNV_OK);

    {
        static const char k_sb_osu[] =
            "osu file format v14\n[Metadata]\nTitle: Endurance\n[Events]\n"
            "Sprite,Background,Centre,\"bg.png\",320,240\n"
            " F,0,0,2000,0.2,1.0\n S,0,0,2000,0.9,1.1\n";
        LNV_REQUIRE(lnv_osu_parse_beatmap_mem((const uint8_t *)k_sb_osu, sizeof(k_sb_osu) - 1u, &bm) == LNV_OK);
    }
    LNV_REQUIRE(lnv_player_bg_init(ctx, NULL, NULL, no_node, true, &bg) == LNV_OK);
    LNV_REQUIRE(lnv_osu_build_storyboard(ctx, &bm, &sb) == LNV_OK);
    LNV_REQUIRE(lnv_player_bg_set_storyboard(&bg, sb) == LNV_OK);

    /* Warm up audio feeder + UI layout + Storyboard timeline caches for 200 frames. */
    for (frame = 0u; frame < k_warmup_frames; ++frame) {
        int64_t t_ns = (int64_t)(frame % 120u) * 16666667LL;
        LNV_REQUIRE(lnv_player_step_offline(&st, 1u) == LNV_OK);
        LNV_REQUIRE(lnv_player_bg_sync(&bg, t_ns, gen, t_ns) == LNV_OK);
        step_ui_frame_(ui, 1120.0f, 700.0f, (int64_t)(frame + 1u) * 16LL);
    }

    lnv_tracking_allocator_stats(&trk, &s_warm);
    live_warm = (uint32_t)lnv_context_live_objects(ctx);

    /* Sustained 10,000-frame offline endurance loop with periodic content-clock seeks (gen+1). */
    for (frame = 0u; frame < k_total_frames; ++frame) {
        int64_t t_ns;
        if (frame > 0u && (frame % 1000u) == 0u) {
            gen++;
            LNV_REQUIRE(lnv_player_seek_fraction(&st, 0.1f) == LNV_OK);
        }
        t_ns = (int64_t)((frame % 120u) * 16666667LL);
        /* Step offline audio + storyboard every frame, and periodic UI frame updates. */
        LNV_REQUIRE(lnv_player_step_offline(&st, 1u) == LNV_OK);
        LNV_REQUIRE(lnv_player_bg_sync(&bg, t_ns, gen, t_ns) == LNV_OK);
        if ((frame & 31u) == 0u) {
            step_ui_frame_(ui, 1120.0f, 700.0f, (int64_t)(k_warmup_frames + frame + 1u) * 16LL);
        }
        if (frame == k_total_frames / 2u) {
            lnv_tracking_allocator_stats(&trk, &s_mid);
        }
    }

    lnv_tracking_allocator_stats(&trk, &s_end);
    live_end = (uint32_t)lnv_context_live_objects(ctx);

    printf("  [endurance 10k frames] live_bytes: warm=%llu mid=%llu end=%llu | live_objs: warm=%u end=%u\n",
           (unsigned long long)s_warm.live_bytes, (unsigned long long)s_mid.live_bytes,
           (unsigned long long)s_end.live_bytes, (unsigned)live_warm, (unsigned)live_end);

    /* Zero unbounded memory or live-object growth over 10,000 sustained frames. */
    LNV_CHECK_EQ_U64(live_end, live_warm);
    LNV_CHECK(s_end.live_bytes <= s_warm.live_bytes + 4096u);
    LNV_CHECK(s_end.live_bytes <= s_mid.live_bytes + 4096u);

    /* Zero audio underruns across the sustained playback window. */
    {
        LnvAudioPosition apos;
        memset(&apos, 0, sizeof(apos));
        if (lnv_audio_stream_position(st.audio_output, st.audio_stream, &apos) == LNV_OK) {
            LNV_CHECK_EQ_U64(apos.underrun_count, 0u);
        }
    }

    lnv_storyboard_release(sb);
    lnv_player_bg_destroy(&bg);
    lnv_player_destroy(&st);
    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&trk, &s_end);
    LNV_CHECK_EQ_U64(s_end.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&trk);
}

static void test_locale_numeric_osu(void)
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
        fprintf(stdout, "[SKIP] app.player_demo.locale_numeric_osu: failed to snapshot current locale\n");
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
        fprintf(stdout, "[SKIP] app.player_demo.locale_numeric_osu: no comma-decimal locale installed\n");
        return;
    }

    {
        static const char k_osu[] =
            "osu file format v14\n"
            "[General]\nAudioFilename: audio.wav\nMode: 3\n"
            "[Metadata]\nTitle: LocaleOsu\n"
            "[Events]\n"
            "Sprite,Background,Centre,\"bg.png\",320,240\n"
            " F,0,0,1000,0.25,0.75\n"
            "[TimingPoints]\n0,333.333333,4,1,0,100,1,0\n"
            "[HitObjects]\n64,192,1500,1,0,0:0:0:0:\n";
        LnvOsuBeatmap bm;
        memset(&bm, 0, sizeof(bm));
        LNV_CHECK_EQ_INT(lnv_osu_parse_beatmap_mem((const uint8_t *)k_osu, strlen(k_osu), &bm), LNV_OK);
        LNV_CHECK(fabs(bm.bpm - 180.0) < 0.05);
        LNV_CHECK_EQ_U64(bm.sb_command_count, 1u);
        if (bm.sb_command_count >= 1u) {
            LNV_CHECK(fabsf(bm.sb_commands[0].start_val[0] - 0.25f) < 1e-5f);
            LNV_CHECK(fabsf(bm.sb_commands[0].end_val[0] - 0.75f) < 1e-5f);
        }
    }

    (void)setlocale(LC_ALL, saved);
}

LNV_TEST_SUITE(player_demo_all) = {
    { "app.player_demo.functional", test_player_demo_functional },
    { "app.player_demo.opus_bg_storyboard_osu", test_opus_bg_storyboard_osu },
    { "app.player_demo.osu_audit_regressions", test_osu_audit_regressions },
    { "app.player_demo.locale_numeric_osu", test_locale_numeric_osu },
    { "app.player_demo.endurance_short", test_endurance_short },
#if defined(LNV_GOLDEN_D3D11)
    { "app.player_demo.golden.d3d11", test_player_golden_d3d11 },
#endif
#if defined(LNV_GOLDEN_VULKAN)
    { "app.player_demo.golden.vulkan", test_player_golden_vulkan },
#endif
#if defined(LNV_GOLDEN_METAL)
    { "app.player_demo.golden.metal", test_player_golden_metal },
#endif
};
LNV_TEST_SUITE_COUNT(player_demo_all);

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(player_demo_all),
    };
    return lnv_test_run(suites, 1u, argc, argv);
}
