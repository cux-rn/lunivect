/*
 * Lunivect Gallery v1 tests: per-page offscreen Goldens (all 8 pages + 150% DPI + Dark/HC themes)
 * and 10-window open / arbitrary-order close / zero-leak stress test (T2-GAL-01).
 * SPDX-License-Identifier: MIT
 */
#include "../../src/app/a11y_tree.h"
#include "gallery_pages.h"
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/ui_machine.h"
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
    bool rtl;
    uint32_t pro_focus_mode; /* 0=none, 1=PropertyGrid Tab+Down, 2=TreeView Tab+Down, 3=TableView Tab+Down, 4=SVG picture three times as large */
} GalGoldenCase;

static const GalGoldenCase g_gal_golden_cases[] = {
    {"gallery_overview_100", LNV_GAL_PAGE_OVERVIEW, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_buttons_100", LNV_GAL_PAGE_BUTTONS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_selection_100", LNV_GAL_PAGE_SELECTION, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_range_100", LNV_GAL_PAGE_RANGE, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_input_100", LNV_GAL_PAGE_INPUT, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, true, 0u, false, 0u},
    {"gallery_media_100", LNV_GAL_PAGE_MEDIA, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_text_100", LNV_GAL_PAGE_TEXT, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_dpi_theme_100", LNV_GAL_PAGE_DPI_THEME, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_dpi_theme_150", LNV_GAL_PAGE_DPI_THEME, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.5f, false, 0u, false, 0u},
    {"gallery_buttons_dark_100", LNV_GAL_PAGE_BUTTONS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.0f, false, 0u, false, 0u},
    {"gallery_selection_hc_100", LNV_GAL_PAGE_SELECTION, LNV_BUILTIN_THEME_HIGH_CONTRAST, LNV_DENSITY_COMFORTABLE,
     1.0f, false, 0u, false, 0u},
    {"gallery_extended_100", LNV_GAL_PAGE_EXTENDED, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_extended_dark_100", LNV_GAL_PAGE_EXTENDED, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.0f, false, 0u, false, 0u},
    {"gallery_overlays_tabs_100", LNV_GAL_PAGE_OVERLAYS_TABS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false,
     0u, false, 0u},
    {"gallery_overlays_menu_100", LNV_GAL_PAGE_OVERLAYS_TABS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false,
     1u, false, 0u},
    {"gallery_overlays_dialog_dark_100", LNV_GAL_PAGE_OVERLAYS_TABS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.0f,
     false, 2u, false, 0u},
    {"gallery_motion_100", LNV_GAL_PAGE_MOTION, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_color_100", LNV_GAL_PAGE_COLOR, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_svg_100", LNV_GAL_PAGE_SVG, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_svg_dark_125", LNV_GAL_PAGE_SVG, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_REGULAR, 1.25f, false, 0u, false, 4u},
#if defined(LNV_HAS_VIEWPORT3D)
    {"gallery_3d_100", LNV_GAL_PAGE_3D, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
#endif
    /* T5-UI-08 Part 3: IDE Pro Widgets across Light/Dark, 150% DPI, and RTL with long-name ellipsis + footer. */
    {"gallery_workbench_100", LNV_GAL_PAGE_WORKBENCH, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u, false, 0u},
    {"gallery_pro_light_100", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u,
     false, 1u},
    {"gallery_pro_dark_100", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.0f, false, 0u,
     false, 1u},
    {"gallery_pro_dark_150", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.5f, false, 0u,
     false, 1u},
    {"gallery_pro_rtl_100", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.0f, false, 0u,
     true, 1u},
    /* T5-UI-08 Part 4: 125% and 200% HiDPI Gallery Pro Widgets across Light/Dark, RTL, and real keyboard focus. */
    {"gallery_pro_light_125", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.25f, false, 0u,
     false, 1u},
    {"gallery_pro_dark_125", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 1.25f, false, 0u,
     false, 2u},
    {"gallery_pro_light_200", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 2.0f, false, 0u,
     false, 3u},
    {"gallery_pro_dark_200", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 2.0f, false, 0u,
     false, 1u},
    {"gallery_pro_rtl_125", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR, 1.25f, false, 0u,
     true, 1u},
    {"gallery_pro_rtl_200", LNV_GAL_PAGE_PRO_WIDGETS, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT, 2.0f, false, 0u,
     true, 2u},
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
    go.device = dev;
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
        LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, gc->rtl ? 2u : 1u));
        LNV_CHECK_OK(lnv_gallery_select_page(&gal, gc->page));

        fi.width = LOG_W;
        fi.height = LOG_H;
        fi.content_scale = gc->scale;
        fi.time_ns = t_ms * LNV_NS_PER_MS;
        t_ms += 16;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        if (gc->pro_focus_mode != 0u) {
            /* Drive real keyboard focus (LNV_FOCUS_TAB + Down) on the target Pro Widget so visible
               focus rings, active row accents, and PropertyGrid full-name footers render deterministically. */
            LnvNode target = {0u};
            LnvEvent ev;
            if (gc->pro_focus_mode == 1u) target = gal.pro_pgrid;
            else if (gc->pro_focus_mode == 2u) target = gal.pro_tree;
            else if (gc->pro_focus_mode == 3u) target = gal.pro_table;
            if (target.id != 0u) {
                LNV_CHECK_OK(lnv_node_focus(ui, target, LNV_FOCUS_TAB));
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_KEY_DOWN;
                ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
                ev.u.key.key = LNV_KEY_DOWN;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                fi.time_ns = t_ms * LNV_NS_PER_MS;
                t_ms += 16;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
            }
        }

        if (gc->pro_focus_mode == 4u) {
            LnvEvent ev;
            uint32_t k;
            LNV_CHECK_OK(lnv_node_focus(ui, gal.svg_slider, LNV_FOCUS_TAB));
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
            ev.u.key.key = LNV_KEY_RIGHT;
            for (k = 0u; k < 20u; ++k) LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            for (k = 0u; k < 2u; ++k) {
                fi.time_ns = t_ms * LNV_NS_PER_MS;
                t_ms += 16;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
                LNV_CHECK_OK(lnv_node_scroll_into_view(ui, gal.svg_view, false));
            }
        }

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

        /* Pin the Text page marquee at a fixed scrolling time (1.5 s pause + 0.75 s scroll)
         * so goldens deterministically capture both 16 DIP edge fades (RFC-0048 §3, §5). */
        if (gc->page == LNV_GAL_PAGE_TEXT) {
            static const int64_t k_marquee_steps[2] = {1500, 750};
            uint32_t ms_i;
            for (ms_i = 0u; ms_i < 2u; ++ms_i) {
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
                LNV_CHECK_OK(lnv_gpu_end_frame(dev));

                t_ms += k_marquee_steps[ms_i];
                fi.time_ns = t_ms * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
            }
        }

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

/* Offscreen Gallery smoke with engine system fonts (ud.fonts = NULL, KI-048 / T4S-MAC-01):
 * renders LNV_GAL_PAGE_OVERVIEW and LNV_GAL_PAGE_TEXT without any bundled application font,
 * verifying system font discovery draws visible content and leaks zero objects. */
static void test_gallery_system_fonts_smoke(void)
{
    const uint32_t W = 640u;
    const uint32_t H = 420u;
    const size_t row_bytes = ((size_t)W * 4u + 255u) & ~(size_t)255u;
    const size_t total_bytes = row_bytes * (size_t)H;
    static const LnvGalleryPageId k_pages[3] = {LNV_GAL_PAGE_OVERVIEW, LNV_GAL_PAGE_TEXT, LNV_GAL_PAGE_PRO_WIDGETS};
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvGalleryState gal;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    size_t pi;
    int64_t t_ms = 16;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
#if defined(LNV_GOLDEN_METAL)
    gd.backend = LNV_GPU_BACKEND_METAL;
    gd.flags = 0u;
#elif defined(LNV_GOLDEN_D3D11)
    gd.backend = LNV_GPU_BACKEND_D3D11;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#else
    gd.backend = LNV_GPU_BACKEND_VULKAN;
    gd.flags = gal_t_device_flags(LNV_GPU_BACKEND_VULKAN);
#endif
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = NULL; /* engine system fonts only (no bundled font files) */
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);

    memset(&go, 0, sizeof(go));
    go.include_chrome = false;
    go.initial_page = LNV_GAL_PAGE_OVERVIEW;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, r2d, &go, &gal) == LNV_OK);

#if defined(_WIN32)
    /* Verify that theme token "font.mono" ("monospace") actually resolves to a fixed-width system font
       (e.g. Consolas) on Windows, distinct from the proportional UI font. */
    {
        LnvTextStyle st_mono;
        LnvTextStyle st_sans;
        LnvTextLayoutDesc ld_i, ld_w;
        LnvTextLayout *lay_i = NULL, *lay_w = NULL;
        LnvTextMetrics mi, mw;
        memset(&st_mono, 0, sizeof(st_mono));
        st_mono.font.family = "monospace";
        st_mono.font.weight = 400u;
        st_mono.size = 14.0f;
        st_mono.color = lnv_color8(255u, 255u, 255u, 255u);
        memset(&ld_i, 0, sizeof(ld_i));
        ld_i.size = (uint32_t)sizeof(ld_i);
        ld_i.text = "iii";
        ld_i.text_len = 3u;
        ld_i.styles = &st_mono;
        ld_i.style_count = 1u;
        ld_w = ld_i;
        ld_w.text = "WWW";
        LNV_REQUIRE(lnv_text_layout_create(te, &ld_i, &lay_i) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_create(te, &ld_w, &lay_w) == LNV_OK);
        lnv_text_layout_metrics(lay_i, &mi);
        lnv_text_layout_metrics(lay_w, &mw);
        LNV_CHECK(mi.width > 5.0f && fabsf(mi.width - mw.width) < 0.1f);
        lnv_text_layout_destroy(lay_i);
        lnv_text_layout_destroy(lay_w);

        st_sans = st_mono;
        st_sans.font.family = "sans-serif";
        ld_i.styles = &st_sans;
        ld_w.styles = &st_sans;
        LNV_REQUIRE(lnv_text_layout_create(te, &ld_i, &lay_i) == LNV_OK);
        LNV_REQUIRE(lnv_text_layout_create(te, &ld_w, &lay_w) == LNV_OK);
        lnv_text_layout_metrics(lay_i, &mi);
        lnv_text_layout_metrics(lay_w, &mw);
        LNV_CHECK(mw.width > mi.width * 1.4f);
        lnv_text_layout_destroy(lay_i);
        lnv_text_layout_destroy(lay_w);
    }
#endif

    for (pi = 0u; pi < 3u; ++pi) {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        LnvGpuTexture tex = {0u};
        LnvGpuBuffer readback = {0u};
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        unsigned char *raw = NULL;
        size_t non_clear = 0u;
        uint32_t y, x;

        if (k_pages[pi] == LNV_GAL_PAGE_PRO_WIDGETS) {
            LNV_CHECK_OK(lnv_gallery_apply_theme(&gal, LNV_BUILTIN_THEME_DARK, LNV_DENSITY_COMPACT));
        } else {
            LNV_CHECK_OK(lnv_gallery_apply_theme(&gal, LNV_BUILTIN_THEME_LIGHT, LNV_DENSITY_REGULAR));
        }
        LNV_CHECK_OK(lnv_gallery_select_page(&gal, k_pages[pi]));
        fi.width = (float)W;
        fi.height = (float)H;
        fi.content_scale = 1.0f;
        fi.time_ns = t_ms * LNV_NS_PER_MS;
        t_ms += 16;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        if (k_pages[pi] == LNV_GAL_PAGE_PRO_WIDGETS && gal.pro_pgrid.id != 0u) {
            LnvEvent ev;
            LNV_CHECK_OK(lnv_node_focus(ui, gal.pro_pgrid, LNV_FOCUS_TAB));
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
            ev.u.key.key = LNV_KEY_DOWN;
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
        rt.content_scale = 1.0f;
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

        raw = (unsigned char *)malloc(total_bytes);
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) {
            const unsigned char *row = raw + (size_t)y * row_bytes;
            for (x = 0u; x < W; ++x) {
                if (row[x * 4u + 0u] != 248u || row[x * 4u + 1u] != 249u || row[x * 4u + 2u] != 251u) {
                    non_clear++;
                }
            }
        }
        LNV_CHECK(non_clear > 1000u);
        free(raw);
        lnv_gpu_buffer_destroy(dev, readback);
        lnv_gpu_texture_destroy(dev, tex);
    }

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_gallery_pro_widgets_sort_and_property_edit(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRect tb;
    LnvEvent ev;
    uint32_t col = 0u, sel_rows[4], sel_total = 0u;
    LnvSortDirection dir = LNV_SORT_NONE;
    bool pending = true;
    uint32_t initial_sel_sym = 0u;
    LnvValue v;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, NULL, &gal) == LNV_OK);
    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_PRO_WIDGETS));

    fi.width = 640.0f;
    fi.height = 420.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    /* 1. Initial sort state: Size DESC, committed (sort_pending == false), selected row 1 has stable identity. */
    LNV_CHECK_OK(lnv_table_view_get_sort_state(ui, gal.pro_table, &col, &dir, NULL, &pending));
    LNV_CHECK_EQ_INT((int)col, 2);
    LNV_CHECK_EQ_INT((int)dir, (int)LNV_SORT_DESC);
    LNV_CHECK(!pending);
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(ui, gal.pro_table, sel_rows, 4u, &sel_total));
    LNV_REQUIRE(sel_total == 1u && sel_rows[0] == 1u);
    initial_sel_sym = gal.pro_table_model.order[sel_rows[0]];

    /* Click Size column header (col 2: x in [84, 148], y in [0, 26]): flips to Size ASC & reorders rows! */
    tb = lnv_node_window_bounds(ui, gal.pro_table);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = tb.x + 115.0f;
    ev.u.pointer.y = tb.y + 12.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 32 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_CHECK_OK(lnv_table_view_get_sort_state(ui, gal.pro_table, &col, &dir, NULL, &pending));
    LNV_CHECK_EQ_INT((int)col, 2);
    LNV_CHECK_EQ_INT((int)dir, (int)LNV_SORT_ASC);
    LNV_CHECK(!pending);
    /* Smallest symbol (wtv_draw = 2150 B, index 2) must now be at row 0! */
    LNV_CHECK_EQ_INT((int)gal.pro_table_model.order[0], 2);
    /* Selected symbol identity must be preserved across sort! */
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(ui, gal.pro_table, sel_rows, 4u, &sel_total));
    LNV_REQUIRE(sel_total == 1u && sel_rows[0] < 5u);
    LNV_CHECK_EQ_INT((int)gal.pro_table_model.order[sel_rows[0]], (int)initial_sel_sym);

    /* Click Symbol column header (col 1: x in [0, 84]): sorts Symbol ASC, then second click sorts Symbol DESC! */
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.x = tb.x + 30.0f;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 48 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_table_view_get_sort_state(ui, gal.pro_table, &col, &dir, NULL, &pending));
    LNV_CHECK_EQ_INT((int)col, 1);
    LNV_CHECK_EQ_INT((int)dir, (int)LNV_SORT_ASC);
    LNV_CHECK(!pending);
    LNV_CHECK_EQ_INT((int)gal.pro_table_model.order[0], 0); /* "ui_draw" alphabetically first */
    LNV_CHECK_OK(lnv_table_view_get_selected_rows(ui, gal.pro_table, sel_rows, 4u, &sel_total));
    LNV_REQUIRE(sel_total == 1u && sel_rows[0] < 5u);
    LNV_CHECK_EQ_INT((int)gal.pro_table_model.order[sel_rows[0]], (int)initial_sel_sym);

    ev.type = LNV_EVENT_POINTER_DOWN;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns = 64 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_table_view_get_sort_state(ui, gal.pro_table, &col, &dir, NULL, &pending));
    LNV_CHECK_EQ_INT((int)col, 1);
    LNV_CHECK_EQ_INT((int)dir, (int)LNV_SORT_DESC);
    LNV_CHECK(!pending);
    LNV_CHECK_EQ_INT((int)gal.pro_table_model.order[0], 2); /* "wtv_draw" alphabetically last */

    /* 2. PropertyGrid property writes: genuine writeback + strict type & range validation (no fake LNV_OK). */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = 0.35f;
    LNV_CHECK_OK(lnv_property_grid_set_value(ui, gal.pro_pgrid, 1u, &v));
    LNV_CHECK_NEAR(gal.pro_prop_src.split_ratio, 0.35f, 1e-5f);
    /* Out-of-range float & wrong type must fail without modifying stored value. */
    v.u.f = 2.0f;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(ui, gal.pro_pgrid, 1u, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_NEAR(gal.pro_prop_src.split_ratio, 0.35f, 1e-5f);
    v.type = LNV_VALUE_INT32;
    v.u.i = 1;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(ui, gal.pro_pgrid, 1u, &v), LNV_ERR_INVALID_ARGUMENT);

    v.type = LNV_VALUE_FLOAT;
    v.u.f = 2.5f;
    LNV_CHECK_OK(lnv_property_grid_set_value(ui, gal.pro_pgrid, 2u, &v));
    LNV_CHECK_NEAR(gal.pro_prop_src.border_dip, 2.5f, 1e-5f);
    v.u.f = -1.0f;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(ui, gal.pro_pgrid, 2u, &v), LNV_ERR_INVALID_ARGUMENT);

    v.type = LNV_VALUE_COLOR;
    v.u.color = lnv_color8(10u, 20u, 30u, 255u);
    LNV_CHECK_OK(lnv_property_grid_set_value(ui, gal.pro_pgrid, 3u, &v));
    LNV_CHECK_EQ_INT((int)gal.pro_prop_src.accent_col.r, 10);
    v.type = LNV_VALUE_BOOL;
    v.u.b = false;
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(ui, gal.pro_pgrid, 3u, &v), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_OK(lnv_property_grid_set_value(ui, gal.pro_pgrid, 4u, &v));
    LNV_CHECK(!gal.pro_prop_src.snap_grid);
    LNV_CHECK_EQ_INT(lnv_property_grid_set_value(ui, gal.pro_pgrid, 99u, &v), LNV_ERR_NOT_FOUND);

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#if defined(LNV_GOLDEN_D3D11) || defined(LNV_GOLDEN_VULKAN) || defined(LNV_GOLDEN_METAL)
static uint32_t gal_count_nonbg_pixels_(const unsigned char *rgba, uint32_t img_w, uint32_t img_h,
                                        uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                                        uint32_t ref_x, uint32_t ref_y)
{
    uint32_t x, y, cnt = 0u;
    const unsigned char *bg;
    if (ref_x >= img_w || ref_y >= img_h) return 0u;
    bg = rgba + ((size_t)ref_y * (size_t)img_w + (size_t)ref_x) * 4u;
    if (x1 > img_w) x1 = img_w;
    if (y1 > img_h) y1 = img_h;
    for (y = y0; y < y1; ++y) {
        for (x = x0; x < x1; ++x) {
            const unsigned char *p = rgba + ((size_t)y * (size_t)img_w + (size_t)x) * 4u;
            int dr = (int)p[0] - (int)bg[0];
            int dg = (int)p[1] - (int)bg[1];
            int db = (int)p[2] - (int)bg[2];
            if (dr < 0) dr = -dr;
            if (dg < 0) dg = -dg;
            if (db < 0) db = -db;
            if (dr > 18 || dg > 18 || db > 18) cnt++;
        }
    }
    return cnt;
}

/* Failing-first regression for KI-183:
 * Under RTL direction, PropertyGrid (group header/name/value/desc), SpinBox, and Toast must use
 * logical START alignment (tp.align = 0u) rather than double-flipping to END (2u), so text aligns
 * to the RIGHT leading edge next to chevrons/badges instead of clinging to the LEFT trailing edge. */
static void test_gallery_pro_widgets_rtl_text_alignment(void)
{
    LnvGpuBackend backend =
#if defined(LNV_GOLDEN_D3D11)
        LNV_GPU_BACKEND_D3D11;
#elif defined(LNV_GOLDEN_VULKAN)
        LNV_GPU_BACKEND_VULKAN;
#else
        LNV_GPU_BACKEND_METAL;
#endif
    const uint32_t W = 640u, H = 420u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *plex_ttf = NULL;
    size_t plex_sz = 0u;
    LnvUi *ui = NULL;
    LnvGalleryState gal;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    size_t row_bytes = (((size_t)W * 4u) + 255u) & ~(size_t)255u;
    size_t total_bytes = row_bytes * (size_t)H;
    unsigned char *rgba = NULL;
    LnvRect r_pg, r_spin, r_toast;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = gal_t_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    {
        FILE *fp = fopen(LNV_GOLDEN_FONT_PATH, "rb");
        long fsz = 0;
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        LNV_REQUIRE(fp != NULL && fseek(fp, 0, SEEK_END) == 0);
        fsz = ftell(fp);
        LNV_REQUIRE(fsz > 0 && fseek(fp, 0, SEEK_SET) == 0);
        plex_sz = (size_t)fsz;
        plex_ttf = malloc(plex_sz);
        LNV_REQUIRE(plex_ttf != NULL && fread(plex_ttf, 1u, plex_sz, fp) == plex_sz);
        fclose(fp);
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
    memset(&go, 0, sizeof(go));
    go.initial_page = LNV_GAL_PAGE_PRO_WIDGETS;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, r2d, &go, &gal) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, 2u)); /* RTL */

    fi.width = (float)W;
    fi.height = (float)H;
    fi.content_scale = 1.0f;
    fi.time_ns = 16 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    r_pg = lnv_node_window_bounds(ui, gal.pro_pgrid);
    r_spin = lnv_node_window_bounds(ui, gal.pro_spin);
    r_toast = lnv_node_window_bounds(ui, gal.pro_toast);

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
    rt.content_scale = 1.0f;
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
        LNV_REQUIRE(raw != NULL && lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < H; ++y) memcpy(rgba + (size_t)y * (size_t)W * 4u, raw + (size_t)y * row_bytes, (size_t)W * 4u);
        free(raw);
    }

    /* 1. PropertyGrid RTL "Layout" header: text ink must sit in the RIGHT half (next to chevron), not the LEFT half. */
    {
        uint32_t x0 = (uint32_t)(r_pg.x + 12.0f);
        uint32_t xm = (uint32_t)(r_pg.x + r_pg.w * 0.5f);
        uint32_t x1 = (uint32_t)(r_pg.x + r_pg.w - 24.0f);
        uint32_t y0 = (uint32_t)(r_pg.y + 4.0f);
        uint32_t y1 = (uint32_t)(r_pg.y + 20.0f);
        uint32_t left_ink = gal_count_nonbg_pixels_(rgba, W, H, x0, y0, xm, y1, x0, y0);
        uint32_t right_ink = gal_count_nonbg_pixels_(rgba, W, H, xm, y0, x1, y1, x0, y0);
        LNV_CHECK(right_ink > 20u && left_ink == 0u);
    }

    /* 2. SpinBox RTL "1.50": text ink must sit in the RIGHT half of the value box (away from left stepper). */
    {
        uint32_t x0 = (uint32_t)(r_spin.x + 28.0f);
        uint32_t xm = (uint32_t)(r_spin.x + 28.0f + (r_spin.w - 36.0f) * 0.5f);
        uint32_t x1 = (uint32_t)(r_spin.x + r_spin.w - 6.0f);
        uint32_t y0 = (uint32_t)(r_spin.y + 5.0f);
        uint32_t y1 = (uint32_t)(r_spin.y + r_spin.h - 5.0f);
        uint32_t left_ink = gal_count_nonbg_pixels_(rgba, W, H, x0, y0, xm, y1, x0, y0);
        uint32_t right_ink = gal_count_nonbg_pixels_(rgba, W, H, xm, y0, x1, y1, x0, y0);
        LNV_CHECK(right_ink > 15u && left_ink < right_ink);
    }

    /* 3. Toast RTL "Layout saved.": text ink must sit in the RIGHT half (next to green badge), not hugging left 'x'. */
    {
        uint32_t x0 = (uint32_t)(r_toast.x + 30.0f);
        uint32_t xm = (uint32_t)(r_toast.x + 30.0f + (r_toast.w - 72.0f) * 0.5f);
        uint32_t x1 = (uint32_t)(r_toast.x + r_toast.w - 42.0f);
        uint32_t y0 = (uint32_t)(r_toast.y + 18.0f);
        uint32_t y1 = (uint32_t)(r_toast.y + r_toast.h - 18.0f);
        uint32_t left_ink = gal_count_nonbg_pixels_(rgba, W, H, x0, y0, xm, y1, x0, y0);
        uint32_t right_ink = gal_count_nonbg_pixels_(rgba, W, H, xm, y0, x1, y1, x0, y0);
        LNV_CHECK(right_ink > 25u && right_ink > left_ink);
    }

    /* 4. ComboBox RTL "Vulkan": text ink must sit in the RIGHT half (away from left chevron). */
    {
        LnvRect r_combo = lnv_node_window_bounds(ui, gal.pro_combo);
        uint32_t x0 = (uint32_t)(r_combo.x + 24.0f);
        uint32_t xm = (uint32_t)(r_combo.x + 24.0f + (r_combo.w - 30.0f) * 0.5f);
        uint32_t x1 = (uint32_t)(r_combo.x + r_combo.w - 6.0f);
        uint32_t y0 = (uint32_t)(r_combo.y + 5.0f);
        uint32_t y1 = (uint32_t)(r_combo.y + r_combo.h - 5.0f);
        uint32_t left_ink = gal_count_nonbg_pixels_(rgba, W, H, x0, y0, xm, y1, x0, y0);
        uint32_t right_ink = gal_count_nonbg_pixels_(rgba, W, H, xm, y0, x1, y1, x0, y0);
        LNV_CHECK(right_ink > 20u && left_ink < right_ink);
    }

    /* 5. TreeView RTL "src" row: LTR label text must align next to the RIGHT chevron, not the left border. */
    {
        LnvRect r_tree = lnv_node_window_bounds(ui, gal.pro_tree);
        uint32_t x0 = (uint32_t)(r_tree.x + 6.0f);
        uint32_t xm = (uint32_t)(r_tree.x + 6.0f + (r_tree.w - 28.0f) * 0.5f);
        uint32_t x1 = (uint32_t)(r_tree.x + r_tree.w - 22.0f);
        uint32_t y0 = (uint32_t)(r_tree.y + 4.0f);
        uint32_t y1 = (uint32_t)(r_tree.y + 20.0f);
        uint32_t left_ink = gal_count_nonbg_pixels_(rgba, W, H, x0, y0, xm, y1, x0, y0);
        uint32_t right_ink = gal_count_nonbg_pixels_(rgba, W, H, xm, y0, x1, y1, x0, y0);
        LNV_CHECK(right_ink > 15u && left_ink == 0u);
    }

    /* 6. TableView RTL "Symbol" column (right column in RTL): row 1 ("ui_draw") aligns to the RIGHT start edge. */
    {
        LnvRect r_tbl = lnv_node_window_bounds(ui, gal.pro_table);
        uint32_t col_x0 = (uint32_t)(r_tbl.x + r_tbl.w - 72.0f + 6.0f);
        uint32_t col_x1 = (uint32_t)(r_tbl.x + r_tbl.w - 6.0f);
        uint32_t col_xm = (col_x0 + col_x1) / 2u;
        uint32_t y0 = (uint32_t)(r_tbl.y + 26.0f + 24.0f + 4.0f);
        uint32_t y1 = (uint32_t)(r_tbl.y + 26.0f + 24.0f + 20.0f);
        uint32_t left_ink = gal_count_nonbg_pixels_(rgba, W, H, col_x0, y0, col_xm, y1, col_x0, y0);
        uint32_t right_ink = gal_count_nonbg_pixels_(rgba, W, H, col_xm, y0, col_x1, y1, col_x0, y0);
        LNV_CHECK(right_ink > 15u && right_ink > left_ink);
    }

    free(rgba);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(plex_ttf);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}
#endif

static void gal_push_key_(LnvUi *ui, LnvKey key, LnvKeyMods mods, int64_t *t_ms, float scale)
{
    LnvEvent ev;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = (*t_ms) * LNV_NS_PER_MS;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.width = 640.0f;
    fi.height = 420.0f;
    fi.content_scale = scale;
    fi.time_ns = (*t_ms) * LNV_NS_PER_MS;
    *t_ms += 16;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

/* T5-UI-08 Part 4: Multi-DPI (100%/125%/150%/200%) real keyboard focus traversal & interaction
 * across Light/Dark and LTR/RTL on the Gallery Pro Widgets page. */
static void test_gallery_pro_widgets_hidpi_keyboard_focus_and_interaction(void)
{
    static const float k_scales[4] = {1.0f, 1.25f, 1.5f, 2.0f};
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryState gal;
    int64_t t_ms = 16;
    size_t si;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, NULL, &gal) == LNV_OK);

    for (si = 0u; si < 4u; ++si) {
        int dir_i;
        for (dir_i = 0; dir_i < 2; ++dir_i) {
            bool rtl = (dir_i == 1);
            float scale = k_scales[si];
            LnvBuiltinTheme theme = (si % 2u == 0u) ? LNV_BUILTIN_THEME_LIGHT : LNV_BUILTIN_THEME_DARK;
            LnvDensity density = (si % 2u == 0u) ? LNV_DENSITY_REGULAR : LNV_DENSITY_COMPACT;
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            LnvRect r_tree, r_table, r_pgrid, r_spin, r_ta;
            double spin_v = 0.0;
            uint32_t sel_rows[4], sel_total = 0u;
            uint32_t col = 0u;
            LnvSortDirection sdir = LNV_SORT_NONE;
            bool pending = true;
            bool saw_combo = false, saw_tree = false, saw_table = false, saw_pgrid = false, saw_ta = false;
            int step;

            LNV_CHECK_OK(lnv_gallery_apply_theme(&gal, theme, density));
            LNV_CHECK_OK(lnv_node_set_enum(ui, lnv_ui_root(ui), LNV_PROP_DIRECTION, rtl ? 2u : 1u));
            LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_PRO_WIDGETS));

            fi.width = 640.0f;
            fi.height = 420.0f;
            fi.content_scale = scale;
            fi.time_ns = t_ms * LNV_NS_PER_MS;
            t_ms += 16;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));

            /* 1. Layout bounds sanity across 100%/125%/150%/200% and LTR/RTL mirroring. */
            r_spin = lnv_node_window_bounds(ui, gal.pro_spin);
            r_tree = lnv_node_window_bounds(ui, gal.pro_tree);
            r_table = lnv_node_window_bounds(ui, gal.pro_table);
            r_pgrid = lnv_node_window_bounds(ui, gal.pro_pgrid);
            r_ta = lnv_node_window_bounds(ui, gal.pro_textarea);
            LNV_CHECK(r_spin.w > 80.0f && r_spin.h > 20.0f && r_spin.x >= 0.0f && r_spin.x + r_spin.w <= 640.5f);
            LNV_CHECK(r_tree.w > 100.0f && r_tree.h > 150.0f && r_tree.x >= 0.0f && r_tree.x + r_tree.w <= 640.5f);
            LNV_CHECK(r_table.w > 130.0f && r_table.h > 150.0f && r_table.x >= 0.0f && r_table.x + r_table.w <= 640.5f);
            LNV_CHECK(r_pgrid.w > 140.0f && r_pgrid.h > 150.0f && r_pgrid.x >= 0.0f && r_pgrid.x + r_pgrid.w <= 640.5f);
            LNV_CHECK(r_ta.w > 200.0f && r_ta.h > 55.0f && r_ta.y + r_ta.h <= 420.5f);
            {
                LnvRect r_toast = lnv_node_window_bounds(ui, gal.pro_toast);
                LNV_CHECK(r_pgrid.y + r_pgrid.h <= r_ta.y + 0.5f);
                LNV_CHECK(r_pgrid.y + r_pgrid.h <= r_toast.y + 0.5f);
                LNV_CHECK(r_toast.y + r_toast.h <= 420.5f);
            }
            if (!rtl) {
                LNV_CHECK(r_tree.x + r_tree.w <= r_table.x + 0.5f);
                LNV_CHECK(r_table.x + r_table.w <= r_pgrid.x + 0.5f);
            } else {
                LNV_CHECK(r_pgrid.x + r_pgrid.w <= r_table.x + 0.5f);
                LNV_CHECK(r_table.x + r_table.w <= r_tree.x + 0.5f);
            }

            /* 1b. PropertyGrid last row (`snapToPixelGrid`, row 5) MUST fit completely above the 46 DIP
             *     description footer (no half-clipped bottom row) AND be clickable across all 4 scales & LTR/RTL. */
            {
                uint32_t pg_rows = 0u;
                LnvValue rh_v;
                float row_h = 24.0f;
                float list_h = r_pgrid.h - 46.0f;
                bool before_snap = gal.pro_prop_src.snap_grid;
                LnvEvent pev;
                LNV_CHECK_OK(lnv_property_grid_visible_count(ui, gal.pro_pgrid, &pg_rows));
                LNV_REQUIRE(pg_rows == 6u);
                memset(&rh_v, 0, sizeof(rh_v));
                if (lnv_node_get(ui, gal.pro_pgrid, LNV_PROP_ROW_HEIGHT, &rh_v) == LNV_OK &&
                    rh_v.type == LNV_VALUE_FLOAT && rh_v.u.f >= 16.0f) {
                    row_h = rh_v.u.f;
                }
                LNV_CHECK((float)pg_rows * row_h <= list_h - 1.0f);
                /* Click lower half of the last row (row index 5: y = 5*row_h + 0.75*row_h),
                 * which was previously clipped behind the description footer, and verify toggle! */
                memset(&pev, 0, sizeof(pev));
                pev.type = LNV_EVENT_POINTER_DOWN;
                pev.timestamp_ns = t_ms * LNV_NS_PER_MS;
                pev.u.pointer.pointer_id = 1u;
                pev.u.pointer.button = LNV_BUTTON_LEFT;
                pev.u.pointer.x = r_pgrid.x + r_pgrid.w * 0.5f;
                pev.u.pointer.y = r_pgrid.y + (float)(pg_rows - 1u) * row_h + row_h * 0.75f;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
                fi.time_ns = t_ms * LNV_NS_PER_MS;
                t_ms += 16;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
                LNV_CHECK(gal.pro_prop_src.snap_grid == !before_snap);
                /* Click again to restore original state. */
                pev.timestamp_ns = t_ms * LNV_NS_PER_MS;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &pev));
                fi.time_ns = t_ms * LNV_NS_PER_MS;
                t_ms += 16;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
                LNV_CHECK(gal.pro_prop_src.snap_grid == before_snap);
            }

            /* 2. Real keyboard Tab traversal from SpinBox visits ComboBox, TreeView, TableView, PropertyGrid, TextArea
             *    and sets LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE on each visited control. */
            LNV_CHECK_OK(lnv_node_focus(ui, gal.pro_spin, LNV_FOCUS_TAB));
            LNV_CHECK((lnv_node_states(ui, gal.pro_spin) & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) ==
                      (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE));
            /* SpinBox real Up/Down keyboard stepping. */
            gal_push_key_(ui, LNV_KEY_UP, 0u, &t_ms, scale);
            LNV_CHECK_OK(lnv_spin_box_get_value(ui, gal.pro_spin, &spin_v));
            LNV_CHECK_NEAR(spin_v, 1.75, 1e-6);
            gal_push_key_(ui, LNV_KEY_DOWN, 0u, &t_ms, scale);
            LNV_CHECK_OK(lnv_spin_box_get_value(ui, gal.pro_spin, &spin_v));
            LNV_CHECK_NEAR(spin_v, 1.50, 1e-6);

            for (step = 0; step < 12; ++step) {
                LnvNode f;
                gal_push_key_(ui, LNV_KEY_TAB, 0u, &t_ms, scale);
                f = lnv_ui_focused(ui);
                LNV_REQUIRE(f.id != 0u);
                LNV_CHECK((lnv_node_states(ui, f) & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) ==
                          (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE));
                if (f.id == gal.pro_combo.id) saw_combo = true;
                if (f.id == gal.pro_tree.id) saw_tree = true;
                if (f.id == gal.pro_table.id) saw_table = true;
                if (f.id == gal.pro_pgrid.id) saw_pgrid = true;
                if (f.id == gal.pro_textarea.id) saw_ta = true;
            }
            LNV_CHECK(saw_combo && saw_tree && saw_table && saw_pgrid && saw_ta);

            /* 3. Real Shift+Tab backwards traversal from PropertyGrid lands back on TableView. */
            LNV_CHECK_OK(lnv_node_focus(ui, gal.pro_pgrid, LNV_FOCUS_TAB));
            gal_push_key_(ui, LNV_KEY_TAB, LNV_MOD_SHIFT, &t_ms, scale);
            LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, gal.pro_table.id);
            LNV_CHECK((lnv_node_states(ui, gal.pro_table) & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) ==
                      (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE));

            /* TableView real Down/Up row navigation + RTL-aware header sort click. */
            gal_push_key_(ui, LNV_KEY_DOWN, 0u, &t_ms, scale);
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(ui, gal.pro_table, sel_rows, 4u, &sel_total));
            LNV_CHECK(sel_total == 1u && sel_rows[0] == 2u);
            gal_push_key_(ui, LNV_KEY_UP, 0u, &t_ms, scale);
            LNV_CHECK_OK(lnv_table_view_get_selected_rows(ui, gal.pro_table, sel_rows, 4u, &sel_total));
            LNV_CHECK(sel_total == 1u && sel_rows[0] == 1u);

            {
                LnvEvent ev;
                /* Size column (col 2, 64dp) sits on right half in LTR and left half in RTL. */
                float size_hdr_x = rtl ? (r_table.x + 32.0f) : (r_table.x + 115.0f);
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_POINTER_DOWN;
                ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
                ev.u.pointer.pointer_id = 1u;
                ev.u.pointer.button = LNV_BUTTON_LEFT;
                ev.u.pointer.x = size_hdr_x;
                ev.u.pointer.y = r_table.y + 12.0f;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                ev.type = LNV_EVENT_POINTER_UP;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                fi.time_ns = t_ms * LNV_NS_PER_MS;
                t_ms += 16;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
                LNV_CHECK_OK(lnv_table_view_get_sort_state(ui, gal.pro_table, &col, &sdir, NULL, &pending));
                LNV_CHECK_EQ_INT((int)col, 2);
                LNV_CHECK_EQ_INT((int)sdir, (int)LNV_SORT_ASC);
                LNV_CHECK(!pending);
            }

            /* 4. TextArea real text input while keyboard-focused via Tab. */
            LNV_CHECK_OK(lnv_node_focus(ui, gal.pro_textarea, LNV_FOCUS_TAB));
            {
                LnvEvent ev;
                LnvValue tv;
                memset(&ev, 0, sizeof(ev));
                ev.type = LNV_EVENT_TEXT_INPUT;
                ev.timestamp_ns = t_ms * LNV_NS_PER_MS;
                ev.u.text.text = "/*ok*/";
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                fi.time_ns = t_ms * LNV_NS_PER_MS;
                t_ms += 16;
                LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
                LNV_CHECK_OK(lnv_ui_update(ui));
                memset(&tv, 0, sizeof(tv));
                LNV_CHECK_OK(lnv_node_get(ui, gal.pro_textarea, LNV_PROP_TEXT, &tv));
                LNV_CHECK(tv.type == LNV_VALUE_STRING && tv.u.str.ptr != NULL &&
                          strstr(tv.u.str.ptr, "/*ok*/") != NULL);
            }
        }
    }

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void gal_count_primary_buttons_(LnvUi *ui, LnvNode n, uint32_t *out_count)
{
    LnvNode c;
    if (n.id == 0u) return;
    if (lnv_node_widget(ui, n) == LNV_WIDGET_BUTTON) {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        if (lnv_node_get(ui, n, LNV_PROP_VARIANT, &v) == LNV_OK && v.type == LNV_VALUE_ENUM && v.u.bits == 0u) {
            (*out_count)++;
        }
    }
    for (c = lnv_node_first_child(ui, n); c.id != 0u; c = lnv_node_next_sibling(ui, c)) {
        gal_count_primary_buttons_(ui, c, out_count);
    }
}

/* T5-UI-08 Part 5: Verify titlebar text & header button baseline alignment, left-aligned sidebar
 * nav rows with vector icons, and single primary accent CTA (Notify) on Pro Widgets page. */
static void test_gallery_header_nav_and_accent_polish(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions gopts;
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    static const float scales[2] = {1.0f, 1.5f};
    size_t si, i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);

    memset(&gopts, 0, sizeof(gopts));
    gopts.initial_page = LNV_GAL_PAGE_PRO_WIDGETS;
    gopts.initial_theme = LNV_BUILTIN_THEME_DARK;
    gopts.initial_density = LNV_DENSITY_COMPACT;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &gopts, &gal) == LNV_OK);

    for (si = 0u; si < 2u; ++si) {
        LnvNode bar_main, title_node, btn0;
        LnvRect r_title, r_btn0;
        uint32_t primary_count = 0u;

        fi.width = 640.0f;
        fi.height = 420.0f;
        fi.content_scale = scales[si];
        fi.time_ns = (int64_t)((si + 1u) * 16u) * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));

        /* 1. Single primary CTA on Pro Widgets page (only Notify; active nav/theme/density use .selected). */
        gal_count_primary_buttons_(ui, gal.window_node, &primary_count);
        LNV_CHECK_EQ_INT((int)primary_count, 1);
        LNV_CHECK(lnv_node_has_class(ui, gal.nav_buttons[LNV_GAL_PAGE_PRO_WIDGETS], "selected"));
        LNV_CHECK(lnv_node_has_class(ui, gal.theme_buttons[LNV_BUILTIN_THEME_DARK], "selected"));
        LNV_CHECK(lnv_node_has_class(ui, gal.density_buttons[LNV_DENSITY_COMPACT], "selected"));

        /* 2. Header title text vertically aligned inside button height on shared baseline (not top-pinned). */
        btn0 = gal.theme_buttons[0];
        bar_main = lnv_node_parent(ui, btn0);
        LNV_REQUIRE(bar_main.id != 0u);
        title_node = lnv_node_first_child(ui, bar_main);
        LNV_REQUIRE(title_node.id != 0u && lnv_node_widget(ui, title_node) == LNV_WIDGET_TEXT);
        r_title = lnv_node_window_bounds(ui, title_node);
        r_btn0 = lnv_node_window_bounds(ui, btn0);
        /* Previously CROSS_ALIGN=1 (start) pinned title to r_btn0.y; baseline alignment centers it within btn height. */
        LNV_CHECK(r_title.y > r_btn0.y + 1.0f);
        LNV_CHECK(fabsf((r_title.y + r_title.h * 0.5f) - (r_btn0.y + r_btn0.h * 0.5f)) <= 2.5f);

        /* 2b. Theme group and Density group have a clear visual gap (> 12 DIP) between them. */
        {
            LnvRect r_t2 = lnv_node_window_bounds(ui, gal.theme_buttons[2]);
            LnvRect r_d0 = lnv_node_window_bounds(ui, gal.density_buttons[0]);
            LNV_CHECK(r_d0.x - (r_t2.x + r_t2.w) >= 12.0f);
        }

        /* 3. Sidebar nav buttons have left-aligned [accent bar Panel, Icon, Text] children. */
        for (i = 0u; i < (size_t)LNV_GAL_PAGE_COUNT; ++i) {
            LnvNode nb = gal.nav_buttons[i];
            LnvNode row = lnv_node_first_child(ui, nb);
            LnvNode bar = row.id != 0u ? lnv_node_first_child(ui, row) : (LnvNode){0u};
            LnvNode ico = bar.id != 0u ? lnv_node_next_sibling(ui, bar) : (LnvNode){0u};
            LnvNode lbl = ico.id != 0u ? lnv_node_next_sibling(ui, ico) : (LnvNode){0u};
            LnvRect r_nb = lnv_node_window_bounds(ui, nb);
            LnvRect r_ico = lnv_node_window_bounds(ui, ico);
            LnvRect r_lbl = lnv_node_window_bounds(ui, lbl);
            LNV_REQUIRE(row.id != 0u && bar.id != 0u && ico.id != 0u && lbl.id != 0u);
            LNV_CHECK_EQ_INT((int)lnv_node_widget(ui, bar), (int)LNV_WIDGET_PANEL);
            LNV_CHECK_EQ_INT((int)lnv_node_widget(ui, ico), (int)LNV_WIDGET_ICON);
            LNV_CHECK_EQ_INT((int)lnv_node_widget(ui, lbl), (int)LNV_WIDGET_TEXT);
            LNV_CHECK(lnv_node_has_class(ui, nb, "nav"));
            /* Leading icon sits near left edge (within 22 DIP padding+bar), label immediately to its right. */
            LNV_CHECK(r_ico.x >= r_nb.x && (r_ico.x - r_nb.x) <= 22.0f);
            LNV_CHECK(r_lbl.x >= r_ico.x + r_ico.w + 4.0f);
        }
    }

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_gallery_workbench_page(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvGalleryPageId parsed = LNV_GAL_PAGE_OVERVIEW;
    uint32_t cnt = 0u;
    bool pinned = false, dirty = false;
    char act[64];
    size_t act_len = 0u;

    LNV_CHECK(lnv_gallery_parse_page("workbench", &parsed) && parsed == LNV_GAL_PAGE_WORKBENCH);
    LNV_CHECK(strcmp(lnv_gallery_page_slug(LNV_GAL_PAGE_WORKBENCH), "workbench") == 0);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);

    memset(&go, 0, sizeof(go));
    go.initial_page = LNV_GAL_PAGE_WORKBENCH;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &go, &gal) == LNV_OK);

    fi.width = 960.0f;
    fi.height = 640.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    LNV_REQUIRE(gal.wb_menu_model != NULL);
    LNV_REQUIRE(gal.wb_menu_bar.id != 0u && gal.wb_tool_bar.id != 0u &&
                gal.wb_dock.id != 0u && gal.wb_status_bar.id != 0u);
    LNV_CHECK_OK(lnv_dock_space_panel_count(ui, gal.wb_dock, &cnt));
    LNV_CHECK_EQ_INT((int)cnt, 5);
    LNV_CHECK_OK(lnv_dock_space_active_panel(ui, gal.wb_dock, act, sizeof(act), &act_len));
    LNV_CHECK(strcmp(act, "main_c") == 0);
    {
        char ttl[64];
        size_t ttl_len = 0u;
        LnvSemanticId kids[8];
        uint32_t kcnt, ki;
        bool saw_title_in_status = false;
        LNV_CHECK_OK(lnv_dock_space_panel_title(ui, gal.wb_dock, "main_c", ttl, sizeof(ttl), &ttl_len));
        LNV_CHECK(strcmp(ttl, "main.c") == 0 && ttl_len == 6u);
        kcnt = lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(gal.wb_status_bar), kids, 8u);
        for (ki = 0u; ki < kcnt; ++ki) {
            LnvSemanticInfo si = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(ui, kids[ki], &si) == LNV_OK && si.base.name != NULL &&
                strstr(si.base.name, "main.c") != NULL && strstr(si.base.name, "main_c") == NULL) {
                saw_title_in_status = true;
            }
        }
        LNV_CHECK(saw_title_in_status);
    }
    LNV_CHECK_OK(lnv_dock_space_is_panel_pinned(ui, gal.wb_dock, "main_c", &pinned));
    LNV_CHECK_OK(lnv_dock_space_is_panel_dirty(ui, gal.wb_dock, "main_c", &dirty));
    LNV_CHECK(pinned && dirty);

    /* Switch away and back: cleans up MenuModel & commands without leaks. */
    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_OVERVIEW));
    LNV_CHECK(gal.wb_menu_model == NULL && gal.wb_dock.id == 0u);
    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_WORKBENCH));
    LNV_CHECK(gal.wb_menu_model != NULL && gal.wb_dock.id != 0u);

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* Whoever cannot see it hears what each thing of a page is: none of the controls is without a name (RFC-0059 §5.2). */
static void test_gallery_all_is_heard(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvA11yTree_ tree;
    LnvStrBuf text;
    int page, step;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    memset(&go, 0, sizeof(go));
    go.initial_page = LNV_GAL_PAGE_OVERVIEW;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &go, &gal) == LNV_OK);
    lnv_a11y_tree_init_(&tree, ui, lnv_default_allocator(), NULL, NULL);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, lnv_a11y_observe_, &tree));
    lnv_strbuf_init(&text, lnv_default_allocator());
    fi.width = 1200.0f;
    fi.height = 1600.0f;
    for (page = 0; page < (int)LNV_GAL_PAGE_COUNT; ++page) {
        const LnvA11yStop_ *stops;
        LnvA11yNews_ news;
        uint32_t n = 0u, i;
        LNV_CHECK_OK(lnv_gallery_select_page(&gal, (LnvGalleryPageId)page));
        for (step = 0; step < 3; ++step) {
            fi.time_ns += 16000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            (void)lnv_a11y_news_(&tree, fi.time_ns, &news);
        }
        stops = lnv_a11y_stops_(&tree, &n);
        if (n < 5u) lnv_test_failf(__FILE__, __LINE__, "page %s: only %u things", lnv_gallery_page_slug((LnvGalleryPageId)page), (unsigned)n);
        for (i = 0u; i < n; ++i) {
            LnvA11yNode_ node;
            lnv_strbuf_clear(&text);
            LNV_CHECK_OK(lnv_a11y_read_(ui, stops[i].id, &text, &node));
            if (node.name[0] == '\0') {
                const char *name = lnv_node_name(ui, stops[i].id.node);
                lnv_test_failf(__FILE__, __LINE__, "page %s: a widget of class %u \"%s\" (part %u, role %u) has no name",
                               lnv_gallery_page_slug((LnvGalleryPageId)page), (unsigned)lnv_node_widget(ui, stops[i].id.node), name != NULL ? name : "",
                               (unsigned)stops[i].id.sub_id, (unsigned)node.role);
            }
        }
    }
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(ui, NULL, NULL));
    lnv_a11y_tree_destroy_(&tree);
    lnv_strbuf_destroy(&text);
    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void gal_t_color_state(void *user, const LnvGalleryState *st, char *out, size_t cap)
{
    LNV_UNUSED(st);
    (void)snprintf(out, cap, "%s", (const char *)user);
}

/* The page of the colors says what the window has, and says it again only if it is something else. */
static void test_gallery_color_page(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvValue v;
    char said[32] = "display: sRGB";

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    memset(&go, 0, sizeof(go));
    LNV_REQUIRE(lnv_gallery_parse_page("color", &go.initial_page));
    LNV_CHECK_EQ_INT(go.initial_page, LNV_GAL_PAGE_COLOR);
    go.color_state = gal_t_color_state;
    go.callback_user = said;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &go, &gal) == LNV_OK);
    fi.width = 960.0f; fi.height = 640.0f; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_get(ui, gal.color_state_text, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && strncmp(v.u.str.ptr, said, v.u.str.len) == 0 && v.u.str.len == strlen(said));

    memcpy(said, "display: HDR", sizeof("display: HDR"));
    lnv_gallery_update_color_state(&gal);
    LNV_CHECK_OK(lnv_node_get(ui, gal.color_state_text, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && strncmp(v.u.str.ptr, said, v.u.str.len) == 0 && v.u.str.len == strlen(said));
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    lnv_gallery_update_color_state(&gal);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));   /* nothing new to say */

    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_OVERVIEW));
    lnv_gallery_update_color_state(&gal);   /* the text is gone */

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* The page of the SVG pictures: its icons are there, and the picture grows about the middle of its view. */
static void test_gallery_svg_page(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvEvent ev;
    LnvValue v;
    LnvRect view;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    memset(&go, 0, sizeof(go));
    LNV_REQUIRE(lnv_gallery_parse_page("svg", &go.initial_page));
    LNV_CHECK_EQ_INT(go.initial_page, LNV_GAL_PAGE_SVG);
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &go, &gal) == LNV_OK);
    fi.width = 960.0f; fi.height = 900.0f; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK(lnv_ui_icon_exists(ui, "svg-arrow-left"));
    LNV_CHECK(lnv_ui_icon_exists(ui, "svg-trash"));
    LNV_CHECK(!lnv_ui_icon_exists(ui, "svg-none"));

    LNV_CHECK_OK(lnv_node_focus(ui, gal.svg_slider, LNV_FOCUS_TAB));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = 16000000LL;
    ev.u.key.key = LNV_KEY_END;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
    fi.time_ns += 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_OK(lnv_node_get(ui, gal.svg_picture, LNV_PROP_WIDTH, &v));
    LNV_CHECK_NEAR(v.u.length.value, 320.0f * 16.0f, 0.01f);
    view = lnv_node_bounds(ui, gal.svg_view);
    LNV_CHECK(view.w > 100.0f && view.h > 100.0f);
    LNV_CHECK_OK(lnv_node_get(ui, gal.svg_view, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.x, view.w * 0.5f * 15.0f, 1.0f);   /* the middle of before, sixteen times as far */
    LNV_CHECK_NEAR(v.u.vec2.y, view.h * 0.5f * 15.0f, 1.0f);

    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_OVERVIEW));
    LNV_CHECK(gal.svg_slider.id == 0u && gal.svg_view.id == 0u);
    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_SVG));   /* the icons a second time */
    LNV_CHECK(lnv_ui_icon_exists(ui, "svg-trash"));

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* Without a device the page of the 3D scene says so; with one the button makes the ring turn, and leaving the page lets go of it all. */
static void test_gallery_3d_page(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGalleryOptions go;
    LnvGalleryState gal;
    int with;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (with = 0; with < 2; ++with) {
        LnvGpuDevice *dev = NULL;
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
        if (with == 1 && lnv_gpu_device_create(ctx, &gd, &dev) != LNV_OK) break;
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        memset(&go, 0, sizeof(go));
        LNV_REQUIRE(lnv_gallery_parse_page("3d", &go.initial_page));
        LNV_CHECK_EQ_INT(go.initial_page, LNV_GAL_PAGE_3D);
        go.device = dev;
        LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &go, &gal) == LNV_OK);
#if defined(LNV_HAS_VIEWPORT3D)
        LNV_CHECK_EQ_INT(gal.scene3d != NULL, with == 1);
        LNV_CHECK_EQ_INT(gal.v3d_view.id != 0u, with == 1);
        if (with == 1) {
            LnvClickEventArgs click;
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            const char *text = NULL;
            memset(&click, 0, sizeof(click));
            click.button = LNV_BUTTON_LEFT;
            fi.width = 960.0f; fi.height = 900.0f; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
            LNV_CHECK_OK(lnv_ui_dispatch(ui, gal.v3d_spin, LNV_UI_EVENT_CLICK, &click));
            text = lnv_node_get_string(ui, gal.v3d_spin, LNV_PROP_TEXT, NULL);
            LNV_CHECK(text != NULL && strcmp(text, "Stop") == 0);
            LNV_CHECK_OK(lnv_ui_dispatch(ui, gal.v3d_spin, LNV_UI_EVENT_CLICK, &click));
            text = lnv_node_get_string(ui, gal.v3d_spin, LNV_PROP_TEXT, NULL);
            LNV_CHECK(text != NULL && strcmp(text, "Turn the ring") == 0);
        }
#endif
        LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_OVERVIEW));
        LNV_CHECK(gal.scene3d == NULL && gal.v3d_view.id == 0u && gal.v3d_spin.id == 0u);
        LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_3D));
        lnv_gallery_fini(&gal);
        LNV_CHECK(gal.scene3d == NULL);
        lnv_ui_destroy(ui);
        lnv_gpu_device_destroy(dev);
    }
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void gal_mot_frame(LnvUi *ui, LnvUiFrameInfo *fi, int64_t ms)
{
    fi->time_ns += ms * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void gal_mot_pointer(LnvUi *ui, const LnvUiFrameInfo *fi, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = fi->time_ns;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

/* The button with four states and the dot that follows the pointer, each of them a state machine. */
static void test_gallery_motion_machines(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvNode puck;
    LnvRect play, fail, track;
    LnvValue v;
    float x, last;
    int i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    memset(&go, 0, sizeof(go));
    go.initial_page = LNV_GAL_PAGE_MOTION;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &go, &gal) == LNV_OK);
    fi.width = 960.0f;
    fi.height = 640.0f;
    fi.content_scale = 1.0f;
    gal_mot_frame(ui, &fi, 16);
    play = lnv_node_window_bounds(ui, gal.mot_play_btn);
    fail = lnv_node_window_bounds(ui, gal.mot_fail_btn);
    track = lnv_node_window_bounds(ui, gal.mot_track);
    LNV_REQUIRE(play.w > 0.0f && fail.w > 0.0f && track.w > 0.0f);
    LNV_CHECK(strcmp(lnv_node_machine_state(ui, gal.mot_play_btn), "paused") == 0);

#define GAL_CLICK(r) \
    do { \
        gal_mot_pointer(ui, &fi, LNV_EVENT_POINTER_DOWN, (r).x + (r).w * 0.5f, (r).y + (r).h * 0.5f); \
        gal_mot_pointer(ui, &fi, LNV_EVENT_POINTER_UP, (r).x + (r).w * 0.5f, (r).y + (r).h * 0.5f); \
        gal_mot_frame(ui, &fi, 16); \
    } while (0)
#define GAL_STATE(name) \
    do { \
        gal_mot_frame(ui, &fi, 0); \
        LNV_CHECK(strcmp(lnv_node_machine_state(ui, gal.mot_play_btn), name) == 0); \
        LNV_CHECK(strcmp(lnv_node_get_string(ui, gal.mot_state_text, LNV_PROP_TEXT, NULL), name) == 0); \
    } while (0)
    GAL_CLICK(fail); /* it does not load: nothing happens */
    GAL_STATE("paused");
    GAL_CLICK(play);
    GAL_STATE("loading");
    GAL_CLICK(play);
    GAL_STATE("paused");
    GAL_CLICK(play);
    gal_mot_frame(ui, &fi, 950);
    GAL_STATE("playing");
    GAL_CLICK(play);
    GAL_STATE("paused");
    GAL_CLICK(play);
    GAL_CLICK(fail);
    GAL_STATE("failed");
    gal_mot_frame(ui, &fi, 1550);
    GAL_STATE("paused");
#undef GAL_CLICK
#undef GAL_STATE

    puck = lnv_ui_find(ui, gal.mot_track, "puck");
    x = track.x + track.w * 0.5f;
    gal_mot_pointer(ui, &fi, LNV_EVENT_POINTER_DOWN, x, track.y + 20.0f);
    gal_mot_frame(ui, &fi, 16);
    for (i = 1; i <= 6; ++i) {
        gal_mot_pointer(ui, &fi, LNV_EVENT_POINTER_MOVE, x + 10.0f * (float)i, track.y + 20.0f);
        gal_mot_frame(ui, &fi, 16);
    }
    LNV_CHECK_OK(lnv_node_get(ui, puck, LNV_PROP_TRANSLATE_X, &v));
    LNV_CHECK_NEAR(v.u.f, 60.0f, 0.001f);
    gal_mot_pointer(ui, &fi, LNV_EVENT_POINTER_UP, x + 60.0f, track.y + 20.0f);
    gal_mot_frame(ui, &fi, 16);
    gal_mot_frame(ui, &fi, 16);
    LNV_CHECK_OK(lnv_node_get(ui, puck, LNV_PROP_TRANSLATE_X, &v));
    last = v.u.f;
    LNV_CHECK(last > 60.0f); /* on with the speed of the hand, before it comes back */
    for (i = 0; i < 200; ++i) gal_mot_frame(ui, &fi, 16);
    LNV_CHECK_OK(lnv_node_get(ui, puck, LNV_PROP_TRANSLATE_X, &v));
    LNV_CHECK(v.u.f == 0.0f);

    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_OVERVIEW));
    LNV_CHECK(gal.mot_play_btn.id == 0u && gal.mot_track.id == 0u);
    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_MOTION));
    LNV_CHECK(gal.mot_play_btn.id != 0u);
    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_gallery_motion_page_smoke(void)
{
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGalleryOptions go;
    LnvGalleryState gal;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvEvent ev;
    LnvRect r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ud.text = te;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    memset(&go, 0, sizeof(go));
    go.initial_page = LNV_GAL_PAGE_MOTION;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    LNV_REQUIRE(lnv_gallery_init(ctx, ui, NULL, &go, &gal) == LNV_OK);

    fi.width = 960.0f; fi.height = 640.0f; fi.content_scale = 1.0f; fi.time_ns = 16000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(lnv_node_child_count(ui, gal.mot_task_list), 3u);

    {
        LnvNode btns[6] = {
            gal.mot_add_btn, gal.mot_reorder_btn, gal.mot_remove_btn,
            gal.mot_tab_btns[1], gal.mot_cover_toggle_btn, gal.mot_dialog_btn,
        };
        int i;
        for (i = 0; i < 6; ++i) {
            r = lnv_node_window_bounds(ui, btns[i]);
            LNV_CHECK(r.w > 0.0f && r.h > 0.0f);
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_DOWN;
            ev.u.pointer.x = r.x + r.w * 0.5f; ev.u.pointer.y = r.y + r.h * 0.5f; ev.u.pointer.button = LNV_BUTTON_LEFT;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            ev.type = LNV_EVENT_POINTER_UP;
            LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
            fi.time_ns += 50000000LL;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
        }
    }
    LNV_CHECK_EQ_U64(gal.mot_active_tab, 1u);
    LNV_CHECK(gal.mot_detail_open);
    LNV_CHECK(gal.mot_dialog.id != 0u);
    LNV_CHECK_OK(lnv_gallery_select_page(&gal, LNV_GAL_PAGE_OVERVIEW));
    fi.time_ns += 500000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));

    lnv_gallery_fini(&gal);
    lnv_ui_destroy(ui);
    lnv_text_engine_destroy(te);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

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
    {"app.gallery.system_fonts_smoke", test_gallery_system_fonts_smoke},
    {"app.gallery.pro_widgets_sort_and_property_edit", test_gallery_pro_widgets_sort_and_property_edit},
    {"app.gallery.pro_widgets_hidpi_keyboard_focus_and_interaction",
     test_gallery_pro_widgets_hidpi_keyboard_focus_and_interaction},
    {"app.gallery.header_nav_and_accent_polish", test_gallery_header_nav_and_accent_polish},
    {"app.gallery.workbench_page", test_gallery_workbench_page},
    {"app.gallery.all_is_heard", test_gallery_all_is_heard},
    {"app.gallery.motion_page_smoke", test_gallery_motion_page_smoke},
    {"app.gallery.motion_machines", test_gallery_motion_machines},
    {"app.gallery.color_page", test_gallery_color_page},
    {"app.gallery.3d_page", test_gallery_3d_page},
    {"app.gallery.svg_page", test_gallery_svg_page},
#if defined(LNV_GOLDEN_D3D11) || defined(LNV_GOLDEN_VULKAN) || defined(LNV_GOLDEN_METAL)
    {"app.gallery.pro_widgets_rtl_text_alignment", test_gallery_pro_widgets_rtl_text_alignment},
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
