/*
 * Lunivect Gallery v1 scripted UI scrolling & hover benchmark (T2-BENCH-02, B-R2D-UI).
 * SPDX-License-Identifier: MIT
 *
 * Workload:
 *   Builds the Gallery v1 shell + showcase page via lunivect_gallery_ui onto an offscreen GPU
 *   render target (default 1920x1080 to match 01-budget.md §2 VRAM/UI budget) and drives a
 *   deterministic interaction script every frame:
 *     - Smooth pointer sweep across sidebar navigation buttons, top toolbar buttons, and page controls
 *       (exercising hit-testing, hover state transitions, and style cache hits);
 *     - Continuous wheel scrolling over the Gallery ScrollView content area (down and back up),
 *       exercising layout/clip updates, text/glyph rendering, and batching.
 *   Measures per-frame UI update CPU time, Render2D+UI draw CPU time, total CPU time, RHI GPU
 *   timestamp duration (when LnvGpuCaps::timestamp_queries is true), batch/instance/upload counts,
 *   steady-state heap allocations, and (on Windows) DXGI QueryVideoMemoryInfo VRAM usage.
 *
 * Usage:
 *   bench-gallery-ui [--backend d3d11|vulkan|metal] [--software] [--page overview]
 *                    [--width 1920] [--height 1080] [--scale 1.0]
 *                    [--frames 300] [--warmup 30] [--csv out.csv]
 */
#include "gallery_pages.h"
#include "test_synth_font.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#if defined(_WIN32)
#  include "bench_vram_win.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct GalBenchOpts {
    LnvGpuBackend backend;
    bool software;
    LnvGalleryPageId page;
    uint32_t width;
    uint32_t height;
    float scale;
    uint32_t frames;
    uint32_t warmup;
    const char *csv_path;
} GalBenchOpts;

typedef struct GalFrameRow {
    double ui_update_ms;
    double render_cpu_ms;
    double frame_cpu_ms;
    double gpu_time_ms;
    uint64_t gpu_frame;
    uint32_t batches;
    uint32_t instances;
    uint64_t upload_bytes;
    uint64_t alloc_delta;
} GalFrameRow;

static LnvGpuBackend gal_default_backend(void)
{
#if defined(_WIN32)
    return LNV_GPU_BACKEND_D3D11;
#elif defined(__APPLE__)
    return LNV_GPU_BACKEND_METAL;
#else
    return LNV_GPU_BACKEND_VULKAN;
#endif
}

static bool gal_parse_args(int argc, char **argv, GalBenchOpts *o)
{
    int i;
    o->backend = gal_default_backend();
    o->software = false;
    o->page = LNV_GAL_PAGE_OVERVIEW;
    o->width = 1920u;
    o->height = 1080u;
    o->scale = 1.0f;
    o->frames = 300u;
    o->warmup = 64u;
    o->csv_path = NULL;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--software") == 0) {
            o->software = true;
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            const char *b = argv[++i];
            if (strcmp(b, "d3d11") == 0) o->backend = LNV_GPU_BACKEND_D3D11;
            else if (strcmp(b, "vulkan") == 0) o->backend = LNV_GPU_BACKEND_VULKAN;
            else if (strcmp(b, "metal") == 0) o->backend = LNV_GPU_BACKEND_METAL;
            else {
                fprintf(stderr, "bench-gallery-ui: unknown backend '%s'\n", b);
                return false;
            }
        } else if (strcmp(argv[i], "--page") == 0 && i + 1 < argc) {
            if (!lnv_gallery_parse_page(argv[++i], &o->page)) {
                fprintf(stderr, "bench-gallery-ui: unknown page '%s'\n", argv[i]);
                return false;
            }
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            o->width = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            o->height = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            o->scale = (float)strtod(argv[++i], NULL);
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            o->frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
            o->warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            o->csv_path = argv[++i];
        } else {
            fprintf(stderr, "bench-gallery-ui: unknown option '%s'\n", argv[i]);
            return false;
        }
    }
    if (o->frames == 0u) o->frames = 1u;
    if (o->width < 320u) o->width = 320u;
    if (o->height < 240u) o->height = 240u;
    if (!(o->scale >= 0.5f && o->scale <= 4.0f)) o->scale = 1.0f;
    return true;
}

static int gal_cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da < db) ? -1 : (da > db ? 1 : 0);
}

static double gal_pct_sorted(const double *s, uint32_t n, double p)
{
    double idx;
    uint32_t lo, hi;
    if (n == 0u) return 0.0;
    idx = (double)(n - 1u) * (p / 100.0);
    lo = (uint32_t)idx;
    hi = (lo + 1u < n) ? (lo + 1u) : lo;
    return s[lo] + (s[hi] - s[lo]) * (idx - (double)lo);
}

static void gal_resolve_gpu_timings(LnvGpuDevice *dev, GalFrameRow *rows, uint32_t count,
                                    uint32_t *next_unresolved, uint64_t up_to_frame)
{
    while (*next_unresolved < count) {
        GalFrameRow *row = &rows[*next_unresolved];
        LnvGpuFrameTiming ft;
        LnvResult tr;
        if (row->gpu_frame == 0u || row->gpu_frame > up_to_frame) break;
        memset(&ft, 0, sizeof(ft));
        tr = lnv_gpu_frame_timing(dev, row->gpu_frame, &ft, NULL, 0u);
        if (tr == LNV_OK) {
            row->gpu_time_ms = (double)ft.gpu_ns * 1e-6;
            (*next_unresolved)++;
        } else if (tr == LNV_ERR_BUSY) {
            break;
        } else {
            row->gpu_time_ms = -1.0;
            (*next_unresolved)++;
        }
    }
}

static LnvFontCollection *gal_load_fonts(LnvTextEngine *te, void **out_plex_buf, uint8_t **out_synth_buf)
{
    LnvFontCollection *fc = NULL;
    LnvFontSource srcs[2];
    LnvFontCollectionDesc fcd;
    uint32_t src_count = 0u;
    void *plex_buf = NULL;
    size_t plex_sz = 0u;
    uint8_t *synth_buf = NULL;
    size_t synth_sz = 0u;

    *out_plex_buf = NULL;
    *out_synth_buf = NULL;
    memset(srcs, 0, sizeof(srcs));
    memset(&fcd, 0, sizeof(fcd));

#if defined(LNV_BENCH_FONT_PATH)
    {
        const char *env_fp = getenv("LNV_BENCH_FONT_PATH");
        FILE *fp = fopen((env_fp != NULL && env_fp[0] != '\0') ? env_fp : LNV_BENCH_FONT_PATH, "rb");
        if (fp != NULL) {
            if (fseek(fp, 0, SEEK_END) == 0) {
                long fsz = ftell(fp);
                if (fsz > 0 && fseek(fp, 0, SEEK_SET) == 0) {
                    plex_buf = malloc((size_t)fsz);
                    if (plex_buf != NULL && fread(plex_buf, 1u, (size_t)fsz, fp) == (size_t)fsz) {
                        plex_sz = (size_t)fsz;
                    } else {
                        free(plex_buf);
                        plex_buf = NULL;
                    }
                }
            }
            fclose(fp);
        }
    }
#endif
    synth_buf = lnv_build_synth_multiscript_ttf("GalBenchFallback", &synth_sz);
    if (plex_buf != NULL && plex_sz > 0u) {
        srcs[src_count].data = (const uint8_t *)plex_buf;
        srcs[src_count].data_size = plex_sz;
        src_count++;
    }
    if (synth_buf != NULL && synth_sz > 0u) {
        srcs[src_count].data = synth_buf;
        srcs[src_count].data_size = synth_sz;
        src_count++;
    }
    if (src_count > 0u) {
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = srcs;
        fcd.source_count = src_count;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        if (lnv_font_collection_create(te, &fcd, &fc) == LNV_OK) {
            *out_plex_buf = plex_buf;
            *out_synth_buf = synth_buf;
            return fc;
        }
    }
    free(plex_buf);
    free(synth_buf);
    return NULL;
}

/* Populate extra scrollable interactive cards inside the active page so even at 1080p the ScrollView overflows. */
static void gal_populate_scrollable_cards(LnvUi *ui, LnvNode page_root)
{
    uint32_t i;
    if (page_root.id == 0u) return;
    for (i = 0u; i < 24u; ++i) {
        LnvNode card = {0u}, row = {0u}, title = {0u}, btn = {0u}, prog = {0u};
        char buf[64];
        if (lnv_node_create(ui, LNV_WIDGET_PANEL, &card) != LNV_OK) break;
        {
            LnvValue v;
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness(10.0f, 8.0f, 10.0f, 8.0f);
            (void)lnv_node_set(ui, card, LNV_PROP_PADDING, &v);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_CORNER_RADII;
            v.u.radii = lnv_corner_radii(6.0f);
            (void)lnv_node_set(ui, card, LNV_PROP_CORNER_RADIUS, &v);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness_all(1.0f);
            (void)lnv_node_set(ui, card, LNV_PROP_BORDER_THICKNESS, &v);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_BRUSH;
            v.u.brush = lnv_paint_solid(lnv_color8(148u, 163u, 184u, 96u));
            (void)lnv_node_set(ui, card, LNV_PROP_BORDER_BRUSH, &v);
        }
        if (lnv_node_create(ui, LNV_WIDGET_ROW, &row) == LNV_OK) {
            (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 10.0f);
            (void)lnv_node_set_enum(ui, row, LNV_PROP_CROSS_ALIGN, 1u);
            if (lnv_node_create(ui, LNV_WIDGET_TEXT, &title) == LNV_OK) {
                (void)snprintf(buf, sizeof(buf), "Gallery item #%02u - layout, typography & hover state", i + 1u);
                (void)lnv_node_set_string(ui, title, LNV_PROP_TEXT, buf);
                (void)lnv_node_set_length(ui, title, LNV_PROP_WIDTH, lnv_length(1.0f, LNV_UNIT_FILL));
                (void)lnv_node_append(ui, row, title);
            }
            if (lnv_node_create(ui, LNV_WIDGET_PROGRESS_BAR, &prog) == LNV_OK) {
                (void)lnv_node_set_length(ui, prog, LNV_PROP_WIDTH, lnv_length_dp(140.0f));
                (void)lnv_node_set_float(ui, prog, LNV_PROP_VALUE, (float)((i * 17u) % 100u) / 100.0f);
                (void)lnv_node_append(ui, row, prog);
            }
            if (lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK) {
                (void)lnv_node_set_string(ui, btn, LNV_PROP_TEXT, (i % 3u == 0u) ? "Inspect" : "Action");
                if (i % 3u == 0u) (void)lnv_node_set_enum(ui, btn, LNV_PROP_VARIANT, 0u);
                (void)lnv_node_append(ui, row, btn);
            }
            (void)lnv_node_append(ui, card, row);
        }
        (void)lnv_node_append(ui, page_root, card);
    }
}

int main(int argc, char **argv)
{
    GalBenchOpts opt;
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuCaps caps;
    LnvRender2DTarget target;
    LnvGalleryOptions go;
    LnvGalleryState gal;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture rt = {0u};
    void *plex_buf = NULL;
    uint8_t *synth_buf = NULL;
    GalFrameRow *rows = NULL;
    double *s_upd = NULL, *s_ren = NULL, *s_tot = NULL, *s_gpu = NULL;
    uint32_t gpu_samples = 0u;
    uint32_t next_unresolved = 0u;
    bool timing_enabled = false;
    LnvRect hover_targets[16];
    uint32_t hover_count = 0u;
    LnvRect scroll_bounds = {0};
    LnvAllocStats alloc_before = {0}, alloc_after = {0};
    LnvRender2DStats last_stats;
    uint32_t f, total_frames;
    float log_w, log_h;
    int64_t sim_time_ns = 16 * LNV_NS_PER_MS;
    float scroll_max_seen = 0.0f;
    LnvResult r;
    int exit_code = 1;
#if defined(_WIN32)
    BenchVramInfo vram;
    memset(&vram, 0, sizeof(vram));
#endif

    memset(&gal, 0, sizeof(gal));
    memset(&caps, 0, sizeof(caps));
    memset(&last_stats, 0, sizeof(last_stats));
    if (!gal_parse_args(argc, argv, &opt)) return 2;

    log_w = (float)opt.width / opt.scale;
    log_h = (float)opt.height / opt.scale;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    r = lnv_context_create(&cd, &ctx);
    if (r != LNV_OK) {
        fprintf(stderr, "bench-gallery-ui: lnv_context_create failed: %s\n", lnv_result_name(r));
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }

    dd.backend = opt.backend;
    dd.flags = opt.software ? LNV_GPU_DEVICE_SOFTWARE : 0u;
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    if (r != LNV_OK) {
        const char *vk_opt = getenv("LNV_TEST_VK_OPTIONAL");
        if (opt.backend == LNV_GPU_BACKEND_VULKAN && vk_opt != NULL && vk_opt[0] == '1') {
            printf("SKIP bench-gallery-ui (LNV_TEST_VK_OPTIONAL=1): %s\n", lnv_context_last_error(ctx));
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_destroy(&tracker);
            return 0;
        }
        fprintf(stderr, "bench-gallery-ui: lnv_gpu_device_create(%s) failed: %s (%s)\n",
                lnv_gpu_backend_name(opt.backend), lnv_result_name(r), lnv_context_last_error(ctx));
        goto cleanup;
    }
    caps = lnv_gpu_caps_init();
    if (lnv_gpu_device_caps(dev, &caps) != LNV_OK) {
        fprintf(stderr, "bench-gallery-ui: lnv_gpu_device_caps failed\n");
        goto cleanup;
    }
    if (caps.timestamp_queries && lnv_gpu_set_timing(dev, true) == LNV_OK) {
        timing_enabled = true;
    }

    if (lnv_render2d_create(dev, NULL, &r2d) != LNV_OK ||
        lnv_text_engine_create(ctx, NULL, &te) != LNV_OK) {
        fprintf(stderr, "bench-gallery-ui: render2d/text create failed: %s\n", lnv_context_last_error(ctx));
        goto cleanup;
    }

    fc = gal_load_fonts(te, &plex_buf, &synth_buf);
    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    if (lnv_ui_create(ctx, &ud, &ui) != LNV_OK) {
        fprintf(stderr, "bench-gallery-ui: lnv_ui_create failed: %s\n", lnv_context_last_error(ctx));
        goto cleanup;
    }

    memset(&go, 0, sizeof(go));
    go.include_chrome = true;
    go.show_new_window_button = true;
    go.window_title = "Lunivect Gallery Benchmark";
    go.initial_page = opt.page;
    go.initial_theme = LNV_BUILTIN_THEME_LIGHT;
    go.initial_density = LNV_DENSITY_REGULAR;
    if (lnv_gallery_init(ctx, ui, r2d, &go, &gal) != LNV_OK) {
        fprintf(stderr, "bench-gallery-ui: lnv_gallery_init failed: %s\n", lnv_context_last_error(ctx));
        goto cleanup;
    }
    if (plex_buf != NULL) {
        (void)lnv_node_set_string(ui, lnv_ui_root(ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans");
    }
    gal_populate_scrollable_cards(ui, gal.active_page_node);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = opt.width;
    td.height = opt.height;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    td.debug_name = "bench.gallery.rt";
    if (lnv_gpu_texture_create(dev, &td, NULL, &rt) != LNV_OK) {
        fprintf(stderr, "bench-gallery-ui: render target create failed: %s\n", lnv_context_last_error(ctx));
        goto cleanup;
    }

    memset(&target, 0, sizeof(target));
    target.size = (uint32_t)sizeof(target);
    target.texture = rt;
    target.load = LNV_GPU_LOAD_CLEAR;
    target.clear_color = lnv_color8(245u, 247u, 250u, 255u);
    target.content_scale = opt.scale;

    /* Initial layout frame to populate widget bounds for the interaction script. */
    {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvCanvas *c = NULL;
        uint32_t i;
        fi.width = log_w;
        fi.height = log_h;
        fi.content_scale = opt.scale;
        fi.time_ns = sim_time_ns;
        sim_time_ns += 16 * LNV_NS_PER_MS;
        if (lnv_ui_begin_frame(ui, &fi) != LNV_OK || lnv_ui_update(ui) != LNV_OK) goto cleanup;
        if (lnv_gpu_begin_frame(dev, NULL) != LNV_OK ||
            lnv_render2d_begin(r2d, &target, &c) != LNV_OK ||
            lnv_ui_draw(ui, c) != LNV_OK ||
            lnv_render2d_end(r2d, c, NULL) != LNV_OK ||
            lnv_gpu_end_frame(dev) != LNV_OK) {
            goto cleanup;
        }
        for (i = 0u; i < (uint32_t)LNV_GAL_PAGE_COUNT && hover_count < 16u; ++i) {
            if (gal.nav_buttons[i].id != 0u) {
                LnvRect b = lnv_node_bounds(ui, gal.nav_buttons[i]);
                if (b.w > 0.0f) hover_targets[hover_count++] = b;
            }
        }
        for (i = 0u; i < 3u && hover_count < 16u; ++i) {
            if (gal.theme_buttons[i].id != 0u) {
                LnvRect b = lnv_node_bounds(ui, gal.theme_buttons[i]);
                if (b.w > 0.0f) hover_targets[hover_count++] = b;
            }
        }
        for (i = 0u; i < 3u && hover_count < 16u; ++i) {
            if (gal.density_buttons[i].id != 0u) {
                LnvRect b = lnv_node_bounds(ui, gal.density_buttons[i]);
                if (b.w > 0.0f) hover_targets[hover_count++] = b;
            }
        }
        if (gal.content_host.id != 0u) {
            scroll_bounds = lnv_node_bounds(ui, gal.content_host);
        }
        if (scroll_bounds.w <= 0.0f) {
            scroll_bounds = lnv_rect(log_w * 0.25f, 48.0f, log_w * 0.70f, log_h - 60.0f);
        }
    }

    rows = (GalFrameRow *)calloc(opt.frames, sizeof(GalFrameRow));
    s_upd = (double *)malloc((size_t)opt.frames * sizeof(double));
    s_ren = (double *)malloc((size_t)opt.frames * sizeof(double));
    s_tot = (double *)malloc((size_t)opt.frames * sizeof(double));
    s_gpu = (double *)malloc((size_t)opt.frames * sizeof(double));
    if (rows == NULL || s_upd == NULL || s_ren == NULL || s_tot == NULL || s_gpu == NULL) {
        fprintf(stderr, "bench-gallery-ui: out of memory\n");
        goto cleanup;
    }

    total_frames = opt.warmup + opt.frames;
    for (f = 0u; f < total_frames; ++f) {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvGpuFrameInfo ginfo;
        LnvCanvas *c = NULL;
        LnvAllocStats f_before = {0}, f_after = {0};
        LnvEvent ev;
        int64_t t0, t1, t2, t3;
        bool scroll_phase = ((f % 4u) < 2u);

        if (f == opt.warmup) {
            lnv_tracking_allocator_stats(&tracker, &alloc_before);
        }
        lnv_tracking_allocator_stats(&tracker, &f_before);

        /* Scripted hover + wheel scroll input: alternates pointer hover over interactive chrome/nav
         * buttons and smooth scrolling inside the Gallery ScrollView. */
        memset(&ev, 0, sizeof(ev));
        ev.timestamp_ns = sim_time_ns;
        if (scroll_phase) {
            float dir = ((f / 32u) % 2u == 0u) ? -1.0f : 1.0f;
            ev.type = LNV_EVENT_POINTER_MOVE;
            ev.u.pointer.x = scroll_bounds.x + scroll_bounds.w * 0.5f;
            ev.u.pointer.y = scroll_bounds.y + scroll_bounds.h * 0.5f;
            (void)lnv_ui_push_event(ui, &ev);

            ev.type = LNV_EVENT_POINTER_WHEEL;
            ev.u.pointer.wheel_y = dir * 1.5f;
            (void)lnv_ui_push_event(ui, &ev);
        } else if (hover_count > 0u) {
            const LnvRect *hb = &hover_targets[(f / 2u) % hover_count];
            ev.type = LNV_EVENT_POINTER_MOVE;
            ev.u.pointer.x = hb->x + hb->w * 0.5f;
            ev.u.pointer.y = hb->y + hb->h * 0.5f;
            (void)lnv_ui_push_event(ui, &ev);
        }

        fi.width = log_w;
        fi.height = log_h;
        fi.content_scale = opt.scale;
        fi.time_ns = sim_time_ns;
        sim_time_ns += 16 * LNV_NS_PER_MS;

        memset(&ginfo, 0, sizeof(ginfo));
        r = lnv_gpu_begin_frame(dev, &ginfo);
        if (r != LNV_OK) {
            fprintf(stderr, "bench-gallery-ui: begin_frame failed: %s\n", lnv_result_name(r));
            goto cleanup;
        }
        if (timing_enabled && ginfo.completed_frame > 0u && f > opt.warmup) {
            gal_resolve_gpu_timings(dev, rows, f - opt.warmup, &next_unresolved, ginfo.completed_frame);
        }

        t0 = lnv_time_now_ns();
        r = lnv_ui_begin_frame(ui, &fi);
        if (r == LNV_OK) r = lnv_ui_update(ui);
        t1 = lnv_time_now_ns();
        if (r != LNV_OK) {
            fprintf(stderr, "bench-gallery-ui: ui update failed: %s\n", lnv_result_name(r));
            goto cleanup;
        }

        r = lnv_render2d_begin(r2d, &target, &c);
        if (r == LNV_OK) r = lnv_ui_draw(ui, c);
        if (r == LNV_OK) r = lnv_render2d_end(r2d, c, NULL);
        t2 = lnv_time_now_ns();
        if (r != LNV_OK) {
            fprintf(stderr, "bench-gallery-ui: render2d draw failed: %s\n", lnv_result_name(r));
            goto cleanup;
        }

        r = lnv_gpu_end_frame(dev);
        t3 = lnv_time_now_ns();
        if (r != LNV_OK) {
            fprintf(stderr, "bench-gallery-ui: end_frame failed: %s\n", lnv_result_name(r));
            goto cleanup;
        }

        lnv_render2d_stats(r2d, &last_stats);
        lnv_tracking_allocator_stats(&tracker, &f_after);

        if (gal.content_host.id != 0u) {
            LnvValue sv;
            memset(&sv, 0, sizeof(sv));
            if (lnv_node_get(ui, gal.content_host, LNV_PROP_SCROLL_OFFSET, &sv) == LNV_OK &&
                sv.type == LNV_VALUE_POINT && sv.u.vec2.y > scroll_max_seen) {
                scroll_max_seen = sv.u.vec2.y;
            }
        }

        if (f >= opt.warmup) {
            uint32_t idx = f - opt.warmup;
            rows[idx].ui_update_ms = (double)(t1 - t0) * 1e-6;
            rows[idx].render_cpu_ms = (double)(t2 - t1) * 1e-6;
            rows[idx].frame_cpu_ms = (double)(t3 - t0) * 1e-6;
            rows[idx].gpu_time_ms = -1.0;
            rows[idx].gpu_frame = timing_enabled ? ginfo.frame : 0u;
            rows[idx].batches = last_stats.batches;
            rows[idx].instances = last_stats.instances;
            rows[idx].upload_bytes = last_stats.upload_bytes;
            rows[idx].alloc_delta = (uint64_t)(f_after.total_count - f_before.total_count);
        }
    }

    lnv_tracking_allocator_stats(&tracker, &alloc_after);
    (void)lnv_gpu_wait_idle(dev);
    if (timing_enabled) {
        gal_resolve_gpu_timings(dev, rows, opt.frames, &next_unresolved, UINT64_MAX);
    }

#if defined(_WIN32)
    (void)bench_vram_query_process(caps.device_name, opt.software, &vram);
#endif

    if (opt.csv_path != NULL) {
        FILE *csv = fopen(opt.csv_path, "wb");
        if (csv == NULL) {
            fprintf(stderr, "bench-gallery-ui: cannot open '%s'\n", opt.csv_path);
            goto cleanup;
        }
        fprintf(csv, "frame,ui_update_ms,render_cpu_ms,frame_cpu_ms,gpu_time_ms,batches,instances,upload_bytes,alloc_delta\n");
        for (f = 0u; f < opt.frames; ++f) {
            fprintf(csv, "%u,%.6f,%.6f,%.6f,%.6f,%u,%u,%llu,%llu\n",
                    f, rows[f].ui_update_ms, rows[f].render_cpu_ms, rows[f].frame_cpu_ms,
                    rows[f].gpu_time_ms, (unsigned)rows[f].batches, (unsigned)rows[f].instances,
                    (unsigned long long)rows[f].upload_bytes, (unsigned long long)rows[f].alloc_delta);
        }
        fclose(csv);
    }

    for (f = 0u; f < opt.frames; ++f) {
        s_upd[f] = rows[f].ui_update_ms;
        s_ren[f] = rows[f].render_cpu_ms;
        s_tot[f] = rows[f].frame_cpu_ms;
        if (rows[f].gpu_time_ms >= 0.0) {
            s_gpu[gpu_samples++] = rows[f].gpu_time_ms;
        }
    }
    qsort(s_upd, opt.frames, sizeof(double), gal_cmp_double);
    qsort(s_ren, opt.frames, sizeof(double), gal_cmp_double);
    qsort(s_tot, opt.frames, sizeof(double), gal_cmp_double);
    if (gpu_samples > 0u) qsort(s_gpu, gpu_samples, sizeof(double), gal_cmp_double);

#if defined(_WIN32)
    bench_vram_print(&vram);
#endif
    printf("bench-gallery-ui: backend=%s software=%d page=%s size=%ux%u scale=%.2f frames=%u warmup=%u "
           "batches=%u instances=%u upload_bytes=%llu steady_allocs=%llu max_scroll_y=%.1f "
           "ui_p50_ms=%.4f render_p50_ms=%.4f cpu_p50_ms=%.4f cpu_p99_ms=%.4f cpu_max_ms=%.4f "
           "gpu_samples=%u gpu_p50_ms=%.4f gpu_p99_ms=%.4f\n",
           lnv_gpu_backend_name(opt.backend), opt.software ? 1 : 0, lnv_gallery_page_slug(opt.page),
           (unsigned)opt.width, (unsigned)opt.height, (double)opt.scale,
           (unsigned)opt.frames, (unsigned)opt.warmup,
           (unsigned)last_stats.batches, (unsigned)last_stats.instances,
           (unsigned long long)last_stats.upload_bytes,
           (unsigned long long)(alloc_after.total_count - alloc_before.total_count),
           (double)scroll_max_seen,
           gal_pct_sorted(s_upd, opt.frames, 50.0),
           gal_pct_sorted(s_ren, opt.frames, 50.0),
           gal_pct_sorted(s_tot, opt.frames, 50.0),
           gal_pct_sorted(s_tot, opt.frames, 99.0),
           s_tot[opt.frames - 1u],
           (unsigned)gpu_samples,
           gpu_samples > 0u ? gal_pct_sorted(s_gpu, gpu_samples, 50.0) : -1.0,
           gpu_samples > 0u ? gal_pct_sorted(s_gpu, gpu_samples, 99.0) : -1.0);
    fflush(stdout);
    exit_code = 0;

cleanup:
    free(s_gpu);
    free(s_tot);
    free(s_ren);
    free(s_upd);
    free(rows);
    if (gal.ui != NULL) lnv_gallery_fini(&gal);
    if (ui != NULL) lnv_ui_destroy(ui);
    if (fc != NULL) lnv_font_collection_release(fc);
    free(plex_buf);
    free(synth_buf);
    if (rt.id != 0u && dev != NULL) lnv_gpu_texture_destroy(dev, rt);
    if (te != NULL) lnv_text_engine_destroy(te);
    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (dev != NULL) lnv_gpu_device_destroy(dev);
    if (ctx != NULL) lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    return exit_code;
}
