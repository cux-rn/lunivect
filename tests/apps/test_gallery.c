/*
 * Lunivect Gallery v1 tests: per-page offscreen Goldens (all 8 pages + 150% DPI + Dark/HC themes)
 * and 10-window open / arbitrary-order close / zero-leak stress test (T2-GAL-01).
 * SPDX-License-Identifier: MIT
 */
#include "gallery_pages.h"
#include "golden.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#if defined(LNV_GALLERY_HAS_APP)
#include "lunivect/app.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t gal_t_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = (backend == LNV_GPU_BACKEND_METAL) ? 0u : LNV_GPU_DEVICE_SOFTWARE;
    const char *v = getenv("LNV_TEST_VK_VALIDATION");
    if (backend == LNV_GPU_BACKEND_VULKAN && v != NULL && v[0] == '1') {
        flags |= LNV_GPU_DEVICE_DEBUG;
    }
    return flags;
}

static const char *gal_t_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11: return "d3d11";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL: return "metal";
    default: return "unknown";
    }
}

typedef struct GalGoldenCase {
    const char *scene_name;
    LnvGalleryPageId page;
    LnvBuiltinTheme theme;
    LnvDensity density;
    float scale;
    bool focus_input;
    uint32_t open_overlay; /* 0=none, 1=open Menu, 2=open modal Dialog */
} GalGoldenCase;

static const GalGoldenCase g_gal_golden_cases[] = {
    {"gallery_overview_100", LNV_GAL_PAGE_OVERVIEW, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_buttons_100", LNV_GAL_PAGE_BUTTONS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_selection_100", LNV_GAL_PAGE_SELECTION, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_range_100", LNV_GAL_PAGE_RANGE, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_input_100", LNV_GAL_PAGE_INPUT, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, true, 0u},
    {"gallery_media_100", LNV_GAL_PAGE_MEDIA, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_text_100", LNV_GAL_PAGE_TEXT, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_dpi_theme_100", LNV_GAL_PAGE_DPI_THEME, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_dpi_theme_150", LNV_GAL_PAGE_DPI_THEME, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.5f, false, 0u},
    {"gallery_buttons_dark_100", LNV_GAL_PAGE_BUTTONS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.0f, false, 0u},
    {"gallery_selection_hc_100", LNV_GAL_PAGE_SELECTION, LNV_BUILTIN_THEME_HIGH_CONTRAST, LNV_DENSITY_COMFORTABLE,
     1.0f, false, 0u},
    {"gallery_extended_100", LNV_GAL_PAGE_EXTENDED, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u},
    {"gallery_extended_dark_100", LNV_GAL_PAGE_EXTENDED, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.0f, false, 0u},
    {"gallery_overlays_tabs_100", LNV_GAL_PAGE_OVERLAYS_TABS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false,
     0u},
    {"gallery_overlays_menu_100", LNV_GAL_PAGE_OVERLAYS_TABS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false,
     1u},
    {"gallery_overlays_dialog_dark_100", LNV_GAL_PAGE_OVERLAYS_TABS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.0f,
     false, 2u},
};

static void gal_run_golden_suite(LnvGpuBackend backend)
{
    const float LOG_W = 640.0f;
    const float LOG_H = 420.0f;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *plex_ttf = NULL;
    size_t plex_sz = 0u;
    uint8_t *synth_ttf = NULL;
    size_t synth_sz = 0u;
    LnvUi *ui = NULL;
    LnvGalleryState gal;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    size_t ci;
    int64_t t_ms = 16;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = gal_t_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    /* Load vendored OFL-1.1 IBM Plex Sans Regular + deterministic multi-script synth fallback. */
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
    synth_ttf = lnv_build_synth_multiscript_ttf("GalFallback", &synth_sz);
    LNV_REQUIRE(synth_ttf != NULL && synth_sz > 0u);
    {
        LnvFontSource srcs[2];
        LnvFontCollectionDesc fcd;
        memset(srcs, 0, sizeof(srcs));
        memset(&fcd, 0, sizeof(fcd));
        srcs[0].data = (const uint8_t *)plex_ttf;
        srcs[0].data_size = plex_sz;
        srcs[1].data = synth_ttf;
        srcs[1].data_size = synth_sz;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = srcs;
        fcd.source_count = 2u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);

    memset(&go, 0, sizeof(go));
    go.include_chrome = false;
    go.show_new_window_button = false;
    go.window_title = "Lunivect Gallery";
    go.initial_page = LNV_GAL_PAGE_OVERVIEW;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, r2d, &go, &gal) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));

    for (ci = 0u; ci < sizeof(g_gal_golden_cases) / sizeof(g_gal_golden_cases[0]); ++ci) {
        const GalGoldenCase *gc = &g_gal_golden_cases[ci];
        uint32_t W = (uint32_t)(LOG_W * gc->scale + 0.5f);
        uint32_t H = (uint32_t)(LOG_H * gc->scale + 0.5f);
        LnvGpuTexture tex = {0u};
        LnvGpuBuffer readback = {0u};
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        size_t row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
        size_t total_bytes = row_bytes * (size_t)H;
        unsigned char *rgba = NULL;
        char msg[256];

        LNV_CHECK_OK(lnv_gallery_apply_theme(&gal, gc->theme, gc->density));
        LNV_CHECK_OK(lnv_gallery_select_page(&gal, gc->page));

        fi.width = LOG_W;
        fi.height = LOG_H;
        fi.content_scale = gc->scale;
        fi.time_ns = t_ms * LNV_NS_PER_MS;
        t_ms += 16;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        if (gc->open_overlay == 1u && gal.ov_menu.id != 0u && gal.ov_menu_btn.id != 0u) {
            LNV_CHECK_OK(lnv_menu_open(ui, gal.ov_menu, gal.ov_menu_btn, LNV_POPUP_BELOW, lnv_vec2(0.0f, 4.0f)));
            fi.time_ns = t_ms * LNV_NS_PER_MS;
            t_ms += 16;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
        } else if (gc->open_overlay == 2u && gal.ov_dialog.id != 0u && gal.ov_dialog_btn.id != 0u) {
            LNV_CHECK_OK(lnv_dialog_open(ui, gal.ov_dialog, gal.ov_dialog_btn));
            fi.time_ns = t_ms * LNV_NS_PER_MS;
            t_ms += 16;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
        }

        if (gc->focus_input && gal.input_primary_tf.id != 0u) {
            LnvEvent ev;
            LNV_CHECK_OK(lnv_node_focus(ui, gal.input_primary_tf, LNV_FOCUS_PROGRAM));
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
            ev.u.key.key = LNV_KEY_END;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            fi.time_ns = t_ms * LNV_NS_PER_MS;
            t_ms += 16;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
        }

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
        rt.clear_color = lnv_color8(248u, 249u, 251u, 255u);
        rt.content_scale = gc->scale;
        rt.time_ns = fi.time_ns;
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

        if (!golden_check(gal_t_backend_name(backend), gc->scene_name, rgba, W, H, msg, sizeof(msg))) {
            lnv_test_failf(__FILE__, __LINE__, "%s", msg);
        }
        free(rgba);
        lnv_gpu_buffer_destroy(dev, readback);
        lnv_gpu_texture_destroy(dev, tex);
    }

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(synth_ttf);
    free(plex_ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#if defined(LNV_GALLERY_HAS_APP)
static void test_gallery_multi_window_10_arbitrary_close(void)
{
    enum { NWIN = 10 };
    static const int close_order[NWIN] = {4, 0, 9, 2, 7, 1, 8, 3, 6, 5};
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindow *wins[NWIN];
    LnvGalleryState gals[NWIN];
    LnvAppCounters c0, c1;
    bool quit = false;
    int i;

    memset(wins, 0, sizeof(wins));
    memset(gals, 0, sizeof(gals));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
#if !defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    ad.app_name = "Gallery MultiWindow10 Test";
    ad.gpu = &gd;
    LNV_REQUIRE(lnv_app_create(ctx, &ad, &app) == LNV_OK);

    /* Open 10 independent Gallery windows covering all 8 pages + Dark/HC themes. */
    for (i = 0; i < NWIN; ++i) {
        LnvWindowDesc wd = lnv_window_desc_default();
        LnvGalleryOptions go;
        char title[48];
        (void)snprintf(title, sizeof(title), "Gallery Win %d", i);
        wd.title = title;
        wd.width = 480;
        wd.height = 320;
        wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME;
        wd.ui = true;
        wd.frame_mode = LNV_FRAME_CONTINUOUS;
        LNV_REQUIRE(lnv_window_create(app, &wd, &wins[i]) == LNV_OK);

        memset(&go, 0, sizeof(go));
        go.include_chrome = true;
        go.window_title = title;
        go.initial_page = (LnvGalleryPageId)(i % (int)LNV_GAL_PAGE_COUNT);
        go.initial_theme = (LnvBuiltinTheme)(i % 3);
        go.initial_density = (LnvDensity)(i % 3);
        LNV_REQUIRE(lnv_gallery_init(ctx, lnv_window_ui(wins[i]), lnv_app_render2d(app), &go, &gals[i]) == LNV_OK);
    }

    /* Render initial frames across all 10 windows. */
    for (i = 0; i < 2; ++i) {
        LNV_CHECK_OK(lnv_app_poll(app, &quit));
    }
    lnv_app_counters(app, &c0);
    LNV_CHECK(c0.frames >= (uint64_t)NWIN);

    /* Close all 10 windows in arbitrary non-sequential order; verify remaining windows keep rendering! */
    for (i = 0; i < NWIN; ++i) {
        int idx = close_order[i];
        lnv_gallery_fini(&gals[idx]);
        lnv_window_destroy(wins[idx]);
        wins[idx] = NULL;
        if (i + 1 < NWIN) {
            LNV_CHECK_OK(lnv_app_poll(app, &quit));
        }
    }
    lnv_app_counters(app, &c1);
    LNV_CHECK(c1.frames > c0.frames);

    lnv_app_destroy(app);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}
#endif

#if defined(LNV_GOLDEN_D3D11)
static void test_gallery_golden_d3d11(void) { gal_run_golden_suite(LNV_GPU_BACKEND_D3D11); }
#endif
#if defined(LNV_GOLDEN_VULKAN)
static void test_gallery_golden_vulkan(void) { gal_run_golden_suite(LNV_GPU_BACKEND_VULKAN); }
#endif
#if defined(LNV_GOLDEN_METAL)
static void test_gallery_golden_metal(void) { gal_run_golden_suite(LNV_GPU_BACKEND_METAL); }
#endif

LNV_TEST_SUITE(gallery_all) = {
#if defined(LNV_GOLDEN_D3D11)
    {"app.gallery.golden.d3d11", test_gallery_golden_d3d11},
#endif
#if defined(LNV_GOLDEN_VULKAN)
    {"app.gallery.golden.vulkan", test_gallery_golden_vulkan},
#endif
#if defined(LNV_GOLDEN_METAL)
    {"app.gallery.golden.metal", test_gallery_golden_metal},
#endif
#if defined(LNV_GALLERY_HAS_APP)
    {"app.gallery.multi_window_10", test_gallery_multi_window_10_arbitrary_close},
#endif
};
LNV_TEST_SUITE_COUNT(gallery_all);

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(gallery_all),
    };
    return lnv_test_run(suites, 1u, argc, argv);
}
