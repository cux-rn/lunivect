/*
 * Executable verification of runnable C snippets extracted from docs/guides/ (TR-DOC-01).
 *
 * Includes the generated `guide_run_snippets.c` (extracted from guides 01, 02, 05, 06, 07, 18) and
 * executes the real guide functions against a headless software GPU, temporary working directory,
 * and widget-test-host with zero desktop windows and zero system-side effects.
 * SPDX-License-Identifier: MIT
 */
#include "guide_run_snippets.c"

#if defined(_WIN32)
#  include <direct.h>
#  define lnv_doc_chdir_ _chdir
#  define lnv_doc_getcwd_ _getcwd
#else
#  include <unistd.h>
#  define lnv_doc_chdir_ chdir
#  define lnv_doc_getcwd_ getcwd
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_doc_failures = 0;

#define DOC_CHECK(cond, msg)                                                                   \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));                  \
            ++g_doc_failures;                                                                  \
        }                                                                                      \
    } while (0)

static bool make_temp_workdir(LnvStrBuf *out_dir)
{
    LnvStrBuf base;
    char leaf[64];
    LnvResult r;
    lnv_strbuf_init(&base, NULL);
    r = lnv_folder_path(NULL, LNV_FOLDER_TEMP, NULL, &base);
    if (r != LNV_OK) {
        lnv_strbuf_destroy(&base);
        return false;
    }
    (void)snprintf(leaf, sizeof(leaf), "lnv-guide-run-%llu", (unsigned long long)lnv_time_now_ns());
    r = lnv_file_path_append(&base, lnv_str_from_cstr(leaf));
    if (r == LNV_OK) r = lnv_fs_make_dir(lnv_strbuf_cstr(&base), LNV_FS_PARENTS);
    if (r == LNV_OK) r = lnv_strbuf_append(out_dir, lnv_strbuf_view(&base));
    lnv_strbuf_destroy(&base);
    return r == LNV_OK;
}

static void run_guide_01(LnvContext *ctx, const char *workdir)
{
    char prev_cwd[1024];
    LnvEvent open_ev;
    const char *sample_paths[1] = {"sample.txt"};

    guide_01_getting_started_00(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    guide_01_getting_started_01(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    guide_01_getting_started_02(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    guide_01_getting_started_05(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    guide_01_getting_started_06(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);

    memset(&open_ev, 0, sizeof(open_ev));
    open_ev.type = LNV_EVENT_OPEN_FILES;
    open_ev.u.open_files.paths = sample_paths;
    open_ev.u.open_files.count = 1u;
    on_event(&open_ev);

    guide_01_getting_started_10(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);

    if (lnv_doc_getcwd_(prev_cwd, (int)sizeof(prev_cwd)) != NULL && lnv_doc_chdir_(workdir) == 0) {
        LnvFileInfo info = lnv_file_info_default();
        guide_01_getting_started_04(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        /* After guide 01 §1.9 runs, exports/2026 must be cleaned up by lnv_fs_remove_tree. */
        DOC_CHECK(lnv_fs_stat("exports/2026", 0u, &info) == LNV_ERR_NOT_FOUND,
                  "guide 01 §1.9 remove_tree left exports/2026 behind");
        (void)lnv_doc_chdir_(prev_cwd);
    } else {
        DOC_CHECK(false, "failed to switch into temp workdir for guide 01 §1.9");
    }
}

static void run_guide_02_and_06_and_18(LnvContext *ctx)
{
    LnvGpuDeviceDesc gdesc = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvGpuTextureDesc tdesc = lnv_gpu_texture_desc_default();
    LnvGpuTexture target = {0u};
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvRender2DImage board_img = {0u};
    LnvGpuFrameInfo fi;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvResult r;

    gdesc.flags = LNV_GPU_DEVICE_SOFTWARE;
    r = lnv_gpu_device_create(ctx, &gdesc, &gpu);
    if (r != LNV_OK) {
        /* On macOS there is no software GPU device; fall back to default hardware device. */
        gdesc.flags = 0u;
        r = lnv_gpu_device_create(ctx, &gdesc, &gpu);
    }
    DOC_CHECK(r == LNV_OK && gpu != NULL, "lnv_gpu_device_create for guides 02/06/18");
    if (r != LNV_OK || gpu == NULL) return;

    /* Guide 18 diagnostics helper */
    diag_print_caps(ctx, gpu, NULL);

    r = lnv_text_engine_create(ctx, NULL, &te);
    DOC_CHECK(r == LNV_OK && te != NULL, "lnv_text_engine_create");
    r = lnv_render2d_create(gpu, NULL, &r2d);
    DOC_CHECK(r == LNV_OK && r2d != NULL, "lnv_render2d_create");

    if (te != NULL) {
        /* Guide 06 embedding snippet: creates & destroys its own r2d + ui with LnvUiHostServices */
        guide_06_embedding_00(ctx, gpu, NULL, NULL, NULL, te);
    }

    if (r2d != NULL && te != NULL) {
        DOC_CHECK(board_create(r2d, &board_img) == LNV_OK, "guide 02 board_create");

        tdesc.width = 640u;
        tdesc.height = 480u;
        tdesc.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        tdesc.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        DOC_CHECK(lnv_gpu_texture_create(gpu, &tdesc, NULL, &target) == LNV_OK, "offscreen target");

        if (target.id != 0u) {
            memset(&fi, 0, sizeof(fi));
            DOC_CHECK(lnv_gpu_begin_frame(gpu, &fi) == LNV_OK, "lnv_gpu_begin_frame");

            memset(&rt, 0, sizeof(rt));
            rt.size = (uint32_t)sizeof(rt);
            rt.texture = target;
            rt.load = LNV_GPU_LOAD_CLEAR;
            rt.clear_color = lnv_color8(255u, 255u, 255u, 255u);
            rt.content_scale = 1.0f;
            if (lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK && canvas != NULL) {
                LnvTextStyle ts;
                LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
                LnvTextLayout *tl = NULL;
                LnvCanvasPaint pat = lnv_canvas_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
                LnvCanvasShape disc = lnv_canvas_shape_ellipse(lnv_rect(20.0f, 160.0f, 100.0f, 100.0f));

                guide_02_render2d_and_text_01(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                pat.paint.kind = LNV_PAINT_PATTERN;
                pat.image = board_img;
                pat.tile = lnv_rect(0.0f, 0.0f, 16.0f, 16.0f);
                lnv_canvas_fill_shape(canvas, &disc, &pat);
                guide_02_render2d_and_text_04(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                guide_02_render2d_and_text_05(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                guide_02_render2d_and_text_06(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                guide_02_render2d_and_text_07(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                guide_02_render2d_and_text_09(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                guide_02_render2d_and_text_10(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                guide_02_render2d_and_text_17(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);
                guide_02_render2d_and_text_18(ctx, gpu, canvas, NULL, NULL, te, NULL, r2d);

                /* Exercise wave_piece and jitter_piece from guide 02 §2.6 with a real layout */
                memset(&ts, 0, sizeof(ts));
                ts.font.family = "system-ui";
                ts.size = 16.0f;
                ts.color = lnv_color8(24u, 28u, 36u, 255u);
                ld.text = "Hello Lunivect";
                ld.text_len = strlen(ld.text);
                ld.styles = &ts;
                ld.style_count = 1u;
                if (lnv_text_layout_create(te, &ld, &tl) == LNV_OK && tl != NULL) {
                    float phase = 1.2f;
                    uint32_t seed = 42u;
                    LnvTextDrawDesc d = lnv_text_draw_desc_default();
                    d.change = wave_piece;
                    d.user = &phase;
                    lnv_canvas_draw_text_layout_ex(canvas, tl, lnv_vec2(24.0f, 80.0f), &d);
                    d.change = jitter_piece;
                    d.user = &seed;
                    lnv_canvas_draw_text_layout_ex(canvas, tl, lnv_vec2(24.0f, 110.0f), &d);
                    lnv_text_layout_destroy(tl);
                }

                DOC_CHECK(lnv_canvas_error(canvas) == LNV_OK, "guide 02 canvas recorded an error");
                DOC_CHECK(lnv_render2d_end(r2d, canvas, NULL) == LNV_OK, "lnv_render2d_end");
            } else {
                DOC_CHECK(false, "lnv_render2d_begin failed");
            }
            DOC_CHECK(lnv_gpu_end_frame(gpu) == LNV_OK, "lnv_gpu_end_frame");
            lnv_gpu_texture_destroy(gpu, target);
        }
        lnv_render2d_image_destroy(r2d, board_img);
    }

    if (r2d != NULL) lnv_render2d_destroy(r2d);
    if (te != NULL) lnv_text_engine_destroy(te);
    lnv_gpu_device_destroy(gpu);
}

static void run_guide_05(LnvContext *ctx)
{
    /* Exercise the guide 05 audio flow cleanly (headless CI without an audio device may return an error,
     * which the snippet handles cleanly via goto fail with zero leaks). */
    guide_05_audio_and_clocks_00(ctx, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
}

static void label_fini_test_(const LnvWidgetSelf *self)
{
    LabelState *s = (LabelState *)self->state;
    lnv_text_layout_destroy(s->text);
    s->text = NULL;
}

static void run_guide_07(const char *workdir)
{
    char prev_cwd[1024];
    Host *h;

    /* 1. Run the complete Meter program (`main()`) from guide 07 §7.2 and verify meter.png output. */
    if (lnv_doc_getcwd_(prev_cwd, (int)sizeof(prev_cwd)) != NULL && lnv_doc_chdir_(workdir) == 0) {
        FILE *fp;
        unsigned char sig[8];
        int rc = lnv_guide_07_custom_widgets_main_00();
        DOC_CHECK(rc == 0, "guide 07 §7.2 Meter main() returned non-zero");
        fp = fopen("meter.png", "rb");
        DOC_CHECK(fp != NULL, "guide 07 §7.2 did not write meter.png");
        if (fp != NULL) {
            size_t got = fread(sig, 1u, sizeof(sig), fp);
            fclose(fp);
            DOC_CHECK(got == 8u && sig[0] == 0x89u && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G',
                      "guide 07 §7.2 meter.png is not a valid PNG");
        }
        (void)lnv_doc_chdir_(prev_cwd);
    } else {
        DOC_CHECK(false, "failed to switch into temp workdir for guide 07 Meter");
    }

    /* 2. Register and run custom widget helpers from guide 07 (§7.5–§7.15) and guide 02 §2.7 effects. */
    h = host_open(320u, 240u, 1.5f, LNV_BUILTIN_THEME_LIGHT);
    if (h != NULL) {
        static LnvWidgetCallbacks dummy_cbs, label_cbs, cells_cbs, rows_cbs, editor_cbs;
        LnvUi *ui = host_ui(h);
        LnvNode n = {0u}, panel = {0u};
        LnvWidgetClassDesc d;
        LnvKeyEventData key;
        uint64_t caret = 0u;
        const LnvVec2 bez[4] = {{0.0f, 0.0f}, {40.0f, 0.0f}, {60.0f, 40.0f}, {100.0f, 40.0f}};

        dummy_cbs = lnv_widget_callbacks_init();
        DOC_CHECK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK,
                  "register builtin widgets for guide 07");
        DOC_CHECK(bytes_register(ui, &dummy_cbs) == LNV_OK, "guide 07 bytes_register");
        DOC_CHECK(look_register(ui, &dummy_cbs) == LNV_OK, "guide 07 look_register");
        DOC_CHECK(hold_button_register(ui) == LNV_OK, "guide 07 hold_button_register");
        DOC_CHECK(engine_register(ui) == LNV_OK, "guide 07 engine_register");

        label_cbs = lnv_widget_callbacks_init();
        label_cbs.measure = label_measure;
        label_cbs.draw = label_draw;
        label_cbs.fini = label_fini_test_;
        d = lnv_widget_class_desc_default();
        d.name = "GuideLabel";
        d.state_size = sizeof(LabelState);
        d.callbacks = &label_cbs;
        DOC_CHECK(lnv_ui_register_widget(ui, &d, NULL) == LNV_OK, "register GuideLabel");

        cells_cbs = lnv_widget_callbacks_init();
        cells_cbs.measure = cells_measure;
        cells_cbs.draw = cells_draw;
        cells_cbs.fini = cells_fini;
        d = lnv_widget_class_desc_default();
        d.name = "GuideCells";
        d.state_size = sizeof(CellsState);
        d.callbacks = &cells_cbs;
        DOC_CHECK(lnv_ui_register_widget(ui, &d, NULL) == LNV_OK, "register GuideCells");

        rows_cbs = lnv_widget_callbacks_init();
        rows_cbs.arrange = rows_arrange;
        rows_cbs.draw = rows_draw;
        d = lnv_widget_class_desc_default();
        d.name = "GuideRows";
        d.base = "ScrollArea";
        d.state_size = sizeof(RowsState);
        d.callbacks = &rows_cbs;
        DOC_CHECK(lnv_ui_register_widget(ui, &d, NULL) == LNV_OK, "register GuideRows");

        editor_cbs = lnv_widget_callbacks_init();
        editor_cbs.init = editor_init;
        editor_cbs.measure = editor_measure;
        editor_cbs.arrange = editor_arrange;
        d = lnv_widget_class_desc_default();
        d.name = "GuideEditor";
        d.callbacks = &editor_cbs;
        DOC_CHECK(lnv_ui_register_widget(ui, &d, NULL) == LNV_OK, "register GuideEditor");

        DOC_CHECK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &panel) == LNV_OK, "create Column");
        if (panel.id != 0u) {
            const char *names[5] = {"EngineView", "GuideLabel", "GuideCells", "GuideRows", "GuideEditor"};
            uint32_t i;
            LnvFilterOp fx[2];
            LnvValue fv;
            fx[0] = lnv_effect_vignette(0.7f, 0.4f, 0.6f, lnv_color8(0u, 0u, 0u, 255u));
            fx[1] = lnv_effect_legible(lnv_color8(255u, 255u, 255u, 255u), lnv_color8(20u, 24u, 40u, 255u), 4.5f);
            fv = lnv_value_filters(fx, 2u);
            DOC_CHECK(lnv_node_set(ui, panel, LNV_PROP_FILTER, &fv) == LNV_OK, "set guide 02 effects on node");

            for (i = 0u; i < 5u; ++i) {
                n.id = 0u;
                DOC_CHECK(lnv_node_create_by_name(ui, names[i], &n) == LNV_OK, names[i]);
                if (n.id != 0u) DOC_CHECK(lnv_node_append(ui, panel, n) == LNV_OK, "append widget");
            }
            DOC_CHECK(lnv_node_append(ui, lnv_ui_root(ui), panel) == LNV_OK, "append panel");
            host_frame(h, 16u);
        }

        memset(&key, 0, sizeof(key));
        key.key = LNV_KEY_DOWN;
        DOC_CHECK(caret_key(&key, 100u, 16u, 10u, &caret) && caret == 16u, "guide 07 caret_key DOWN");
        key.key = LNV_KEY_END;
        key.mods = LNV_MOD_CTRL;
        DOC_CHECK(caret_key(&key, 100u, 16u, 10u, &caret) && caret == 99u, "guide 07 caret_key Ctrl+End");
        DOC_CHECK(timeline_step(100.0, 64.0) == 1.0, "guide 07 timeline_step");
        DOC_CHECK(curve_distance(bez, lnv_vec2(0.0f, 0.0f)) < 0.01f, "guide 07 curve_distance");

        host_close(h);
    } else {
        DOC_CHECK(false, "host_open failed for guide 07");
    }
}

int main(void)
{
    LnvContext *ctx = NULL;
    LnvStrBuf workdir;

    lnv_strbuf_init(&workdir, NULL);
    DOC_CHECK(make_temp_workdir(&workdir), "make_temp_workdir");
    DOC_CHECK(lnv_context_create(NULL, &ctx) == LNV_OK && ctx != NULL, "lnv_context_create");

    if (ctx != NULL && workdir.len > 0u) {
        run_guide_01(ctx, lnv_strbuf_cstr(&workdir));
        run_guide_02_and_06_and_18(ctx);
        run_guide_05(ctx);
        run_guide_07(lnv_strbuf_cstr(&workdir));
        DOC_CHECK(lnv_context_live_objects(ctx) == 0u, "live_objects must be 0 before context destroy");
        lnv_context_destroy(ctx);
    }
    if (workdir.len > 0u) (void)lnv_fs_remove_tree(lnv_strbuf_cstr(&workdir), NULL, NULL);
    lnv_strbuf_destroy(&workdir);

    if (g_doc_failures != 0) {
        fprintf(stderr, "doc.guides.run FAILED (%d check(s))\n", g_doc_failures);
        return 1;
    }
    printf("doc.guides.run passed.\n");
    return 0;
}
