/*
 * What one frame of an application costs, part by part (T6-RFC-05, RFC-0057): what could a separate render thread take off the UI thread?
 *
 * SPDX-License-Identifier: MIT
 *
 *   ui          the event, the changes of the application, lnv_ui_begin_frame and lnv_ui_update
 *   record      lnv_ui_draw: the controls are written into the canvas. A Viewport3D records and submits its picture in here too,
 *               which a render thread could do as well: for view3d, record + translate + submit is what it could take at most.
 *   translate   lnv_render2d_end: the canvas becomes commands of the GPU
 *   submit      lnv_gpu_submit and lnv_gpu_end_frame
 *
 * Without --window the program does what lnv_app_render_ of LnvApp does, in the same order, but draws into a texture, and starts a
 * frame every 1/144 s (--hz), so that the clocks of the processors are those of an application and not those of a loop without pauses.
 * --window opens a real window (of LnvApp) and shows one scene after the other: frame_window.c, which phones run as well.
 *
 *   bench-frame-parts [--scene home|table|icons|video|view3d|all] [--backend d3d11|d3d12|vulkan|metal|gles3] [--software]
 *                     [--width N --height N --scale S] [--seconds S] [--hz N] [--stall MS] [--window [--heat S]] [--csv FILE]
 *                     [--picture FILE]   the last frame, as PPM
 */
#include "frame_scenes.h"
#include "frame_window.h"
#include "lunivect/app.h"
#include "lunivect/core.h"
#include "lunivect/core/files.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"
#include "../common/bench_picture.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FP_MAX_FRAMES = 4096, FP_WARMUP = 90 };

static double fp_hz = 144.0;   /* --hz: frames a second without --window; a frame that takes longer than one of them is late */

typedef struct FpOpts {
    const char *scene, *csv, *picture;
    LnvGpuBackend backend;
    bool software, window;
    uint32_t width, height;
    float scale;
    double seconds;
    uint32_t stall_ms, heat_s;
} FpOpts;

typedef struct FpRow {
    double ui, record, translate, submit, gpu, gap;   /* milliseconds; gap: since the frame before was handed over */
    uint64_t gpu_frame;
    uint32_t passes;
    double layer_mb;
    bool stalled;
} FpRow;

static FpRow fp_rows[FP_MAX_FRAMES];
static double fp_sorted[FP_MAX_FRAMES];

typedef double (*FpPart)(const FpRow *row);
static double fp_ui(const FpRow *r) { return r->ui; }
static double fp_record(const FpRow *r) { return r->record; }
static double fp_translate(const FpRow *r) { return r->translate; }
static double fp_submit(const FpRow *r) { return r->submit; }
static double fp_rest(const FpRow *r) { return r->translate + r->submit; }
static double fp_most(const FpRow *r) { return r->record + r->translate + r->submit; }
static double fp_all(const FpRow *r) { return r->ui + r->record + r->translate + r->submit; }
static double fp_gpu(const FpRow *r) { return r->gpu; }
static double fp_layers(const FpRow *r) { return r->layer_mb; }
static double fp_passes(const FpRow *r) { return (double)r->passes; }

/* Sort the values of the frames without a stall. Returns how many there are. */
static uint32_t fp_sort(uint32_t n, FpPart part)
{
    uint32_t i, count = 0u;
    for (i = 0u; i < n; ++i) {
        if (!fp_rows[i].stalled && part(&fp_rows[i]) >= 0.0) fp_sorted[count++] = part(&fp_rows[i]);
    }
    fw_sort(fp_sorted, count);
    return count;
}

static void fp_print(const char *name, uint32_t n, FpPart part, const char *unit)
{
    const uint32_t count = fp_sort(n, part);
    printf("  %-22s P50 %8.3f  P95 %8.3f  P99 %8.3f  max %8.3f %s\n", name, fw_at(fp_sorted, count, 0.5), fw_at(fp_sorted, count, 0.95), fw_at(fp_sorted, count, 0.99), fw_at(fp_sorted, count, 1.0), unit);
}

/* ==== Without a window ======================================================================= */

static LnvFontCollection *fp_fonts(LnvTextEngine *te)
{
    LnvFontCollection *fc = NULL;
#if defined(LNV_BENCH_FONT_PATH)
    LnvFontSource src;
    LnvFontCollectionDesc d;
    memset(&src, 0, sizeof(src));
    memset(&d, 0, sizeof(d));
    src.path = LNV_BENCH_FONT_PATH;
    d.size = (uint32_t)sizeof(d);
    d.sources = &src;
    d.source_count = 1u;
    d.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    (void)fp_ok(lnv_font_collection_create(te, &d, &fc), "the font");
#else
    LNV_UNUSED(te);
#endif
    return fc;
}

/* How many targets the frame drew into, and the memory of the temporary textures it used. */
static void fp_targets(const Fp *fp, FpRow *row)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    lnv_render2d_stats(fp->r2d, &st);
    row->passes = st.render_passes;
    row->layer_mb = (double)st.layer_bytes / (1024.0 * 1024.0);
}

static void fp_times_of_gpu(LnvGpuDevice *dev, uint32_t n, uint32_t *next)
{
    while (*next < n) {
        FpRow *row = &fp_rows[*next];
        LnvGpuFrameTiming ft;
        LnvResult r;
        memset(&ft, 0, sizeof(ft));
        if (row->gpu_frame == 0u) break;
        r = lnv_gpu_frame_timing(dev, row->gpu_frame, &ft, NULL, 0u);
        if (r == LNV_ERR_BUSY) break;
        row->gpu = r == LNV_OK ? (double)ft.gpu_ns * 1e-6 : -1.0;
        ++*next;
    }
}

static void fp_report(const char *scene, uint32_t n, uint32_t stall_ms)
{
    double worst = 0.0;
    uint32_t i, late = 0u, saved = 0u, stalls = 0u, held = 0u;
    printf("%s: %u frames\n", scene, (unsigned)n);
    fp_print("ui", n, fp_ui, "ms");
    fp_print("record", n, fp_record, "ms");
    fp_print("translate", n, fp_translate, "ms");
    fp_print("submit", n, fp_submit, "ms");
    fp_print("translate + submit", n, fp_rest, "ms");
    fp_print("  + record", n, fp_most, "ms");
    fp_print("all of the CPU", n, fp_all, "ms");
    fp_print("GPU", n, fp_gpu, "ms");
    fp_print("layer textures", n, fp_layers, "MB");
    fp_print("render targets", n, fp_passes, "");
    for (i = 0u; i < n; ++i) {
        const FpRow *r = &fp_rows[i];
        if (r->stalled) {
            ++stalls;
            worst = fmax(worst, r->gap);
            continue;
        }
        if (fp_all(r) <= (1000.0 / fp_hz)) continue;
        ++late;
        if (fmax(r->ui + r->record, fp_rest(r)) <= (1000.0 / fp_hz)) ++saved;
        if (r->ui + r->record > (1000.0 / fp_hz)) ++held;
    }
    printf("  longer than %.2f ms: %u frames, of which a thread for translate + submit saves %u; ui + record are too long in %u\n",
           (1000.0 / fp_hz), (unsigned)late, (unsigned)saved, (unsigned)held);
    if (stalls != 0u) printf("  stall of %u ms, %u times: no new picture for up to %.1f ms\n", (unsigned)stall_ms, (unsigned)stalls, worst);
}

/* The rows of all scenes up to this one; the file is written again after each. */
static LnvStrBuf fp_csv_text;
static bool fp_csv(const char *path, const char *scene, uint32_t n)
{
    LnvStrBuf *all = &fp_csv_text;
    uint32_t i;
    LnvResult r = LNV_OK;
    if (lnv_strbuf_view(all).len == 0u) {
        r = lnv_strbuf_append_cstr(all, "scene,frame,ui_ms,record_ms,translate_ms,submit_ms,gpu_ms,gap_ms,targets,layer_mb,stalled\n");
    }
    for (i = 0u; i < n && r == LNV_OK; ++i) {
        const FpRow *row = &fp_rows[i];
        r = lnv_strbuf_appendf(all, "%s,%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%u,%.3f,%u\n", scene, (unsigned)i, row->ui, row->record, row->translate,
                               row->submit, row->gpu, row->gap, (unsigned)row->passes, row->layer_mb, row->stalled ? 1u : 0u);
    }
    if (r == LNV_OK) r = lnv_fs_write_all(path, lnv_strbuf_cstr(all), lnv_strbuf_view(all).len, LNV_FS_REPLACE);
    return r == LNV_OK;
}

/* What the last frame looks like, to see that it is what is meant to be measured. */
static bool fp_picture(const Fp *fp, const FpOpts *opt, LnvGpuTexture rt)
{
    const uint32_t w = opt->width, h = opt->height, pitch = (w * 4u + 255u) & ~255u;
    LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
    LnvGpuTextureRegion all;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuBuffer rb = {0u};
    uint8_t *px = (uint8_t *)malloc((size_t)pitch * h);
    bool ok;
    memset(&all, 0, sizeof(all));
    all.width = w;
    all.height = h;
    bd.byte_size = (uint64_t)pitch * h;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    ok = px != NULL && lnv_gpu_buffer_create(fp->dev, &bd, NULL, &rb) == LNV_OK && lnv_gpu_begin_frame(fp->dev, NULL) == LNV_OK;
    if (ok && lnv_gpu_acquire_command_buffer(fp->dev, &cmd) == LNV_OK) {
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &all, rb, 0u, pitch);
        ok = lnv_gpu_submit(fp->dev, cmd) == LNV_OK;
    }
    if (ok) {
        ok = lnv_gpu_end_frame(fp->dev) == LNV_OK && lnv_gpu_wait_idle(fp->dev) == LNV_OK &&
             lnv_gpu_buffer_read(fp->dev, rb, 0u, px, (uint64_t)pitch * h) == LNV_OK;
    }
    if (ok) ok = bench_picture_write(opt->picture, px, pitch, w, h);
    lnv_gpu_buffer_destroy(fp->dev, rb);
    free(px);
    return ok;
}

static void fp_offscreen(Fp *fp, const FpOpts *opt, const FpScene *s, bool append)
{
    const int64_t period = (int64_t)(1e9 / fp_hz);
    const uint32_t frames = (uint32_t)(opt->seconds * fp_hz);   /* fp_args: at most FP_MAX_FRAMES */
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    LnvGpuTexture rt = {0u};
    int64_t start, before = 0;
    uint32_t f, next = 0u;
    bool timing = false;
    dd.backend = opt->backend;
    dd.flags = opt->software ? LNV_GPU_DEVICE_SOFTWARE : 0u;
    if (!fp_ok(lnv_gpu_device_create(fp->ctx, &dd, &fp->dev), "the GPU device")) return;
    if (fp_ok(lnv_gpu_device_caps(fp->dev, &caps), "the GPU device") && (caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u) timing = lnv_gpu_set_timing(fp->dev, true) == LNV_OK;
    if (!append) printf("%s, %s, %ux%u at %.2f, a frame every %.2f ms\n", caps.device_name, lnv_gpu_backend_name(opt->backend),
                        (unsigned)opt->width, (unsigned)opt->height, (double)opt->scale, (1000.0 / fp_hz));
    if (fp_ok(lnv_render2d_create(fp->dev, NULL, &fp->r2d), "Render2D") && fp_ok(lnv_text_engine_create(fp->ctx, NULL, &te), "Text")) {
        LnvGpuTextureDesc td;
        fc = fp_fonts(te);
        ud.render2d = fp->r2d;
        ud.text = te;
        ud.fonts = fc;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = opt->width;
        td.height = opt->height;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        td.debug_name = "bench.frame";
        if (fp_ok(lnv_gpu_texture_create(fp->dev, &td, NULL, &rt), "the target") && fp_ok(lnv_ui_create(fp->ctx, &ud, &fp->ui), "the UI")) {
            if (fc != NULL) (void)fp_ok(lnv_node_set_string(fp->ui, lnv_ui_root(fp->ui), LNV_PROP_FONT_FAMILY, "IBM Plex Sans"), "the font");
            fp_scene_make(fp, s);
        }
    }
    memset(fp_rows, 0, sizeof(fp_rows));
    start = lnv_time_now_ns();
    for (f = 0u; f < (uint32_t)FP_WARMUP + frames && fp_result == LNV_OK; ++f) {
        const bool measured = f >= (uint32_t)FP_WARMUP;
        const bool stall = measured && opt->stall_ms != 0u && f % 72u == 36u;
        FpRow *row = &fp_rows[measured ? f - (uint32_t)FP_WARMUP : 0u];
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvGpuFrameInfo info;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvCanvas *canvas = NULL;
        LnvRender2DTarget t;
        LnvEvent ev;
        int64_t now = lnv_time_now_ns(), t0, tu, t1, t2, t3;
        if (start > now) lnv_sleep_ns(start - now);   /* the refresh that LnvApp waits for */
        else start = now;
        start += period;
        memset(&info, 0, sizeof(info));
        if (!fp_ok(lnv_gpu_begin_frame(fp->dev, &info), "a frame")) break;
        t0 = lnv_time_now_ns();
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = t0;
        ev.u.pointer.x = fp->w * 0.5f + (float)(f % 8u);
        ev.u.pointer.y = fp->h * 0.5f;
        (void)lnv_ui_push_event(fp->ui, &ev);
        fp->step(fp, (float)f / (float)fp_hz);
        if (stall) lnv_sleep_ns((int64_t)opt->stall_ms * LNV_NS_PER_MS);   /* what an application does that reads a file in a click handler */
        fi.width = fp->w;
        fi.height = fp->h;
        fi.content_scale = opt->scale;
        fi.time_ns = t0;
        (void)fp_ok(lnv_ui_begin_frame(fp->ui, &fi), "the UI");
        (void)fp_ok(lnv_ui_update(fp->ui), "the UI");
        tu = lnv_time_now_ns();
        (void)fp_ok(lnv_gpu_acquire_command_buffer(fp->dev, &cmd), "a command buffer");
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = lnv_color8(245u, 247u, 250u, 255u);
        t.content_scale = opt->scale;
        t.time_ns = t0;
        if (!fp_ok(lnv_render2d_begin(fp->r2d, &t, &canvas), "the canvas")) break;
        (void)fp_ok(lnv_ui_draw(fp->ui, canvas), "drawing the UI");
        t1 = lnv_time_now_ns();
        (void)fp_ok(lnv_render2d_end(fp->r2d, canvas, cmd), "the canvas");
        t2 = lnv_time_now_ns();
        (void)fp_ok(lnv_gpu_submit(fp->dev, cmd), "submitting");
        if (measured) fp_targets(fp, row);
        (void)fp_ok(lnv_gpu_end_frame(fp->dev), "the end of the frame");
        t3 = lnv_time_now_ns();
        row->ui = (double)(tu - t0) * 1e-6;
        row->record = (double)(t1 - tu) * 1e-6;
        row->translate = (double)(t2 - t1) * 1e-6;
        row->submit = (double)(t3 - t2) * 1e-6;
        row->gap = before != 0 ? (double)(t3 - before) * 1e-6 : 0.0;
        row->gpu = -1.0;
        row->gpu_frame = timing ? info.frame : 0u;
        row->stalled = stall;
        before = t3;
        if (measured) fp_times_of_gpu(fp->dev, f - (uint32_t)FP_WARMUP, &next);
    }
    if (fp_result == LNV_OK) fp_report(s->name, frames, opt->stall_ms);
    if (fp_result == LNV_OK && opt->csv != NULL && !fp_csv(opt->csv, s->name, frames)) (void)fp_ok(LNV_ERR_IO, "the CSV file");
    if (fp_result == LNV_OK && opt->picture != NULL && !fp_picture(fp, opt, rt)) (void)fp_ok(LNV_ERR_IO, "the picture");
    lnv_ui_destroy(fp->ui);
    fp_scene_destroy(fp);
    lnv_gpu_texture_destroy(fp->dev, rt);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    lnv_render2d_destroy(fp->r2d);
    lnv_gpu_device_destroy(fp->dev);
}

/* ==== With a window ========================================================================== */

static void fp_window_line(void *user, const char *text)
{
    LNV_UNUSED(user);
    puts(text);
}

static void fp_window_done(void *user)
{
    lnv_app_quit((LnvApp *)user);
}

static void fp_window(LnvContext *ctx, const FpOpts *opt)
{
    static FwRun run;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    dd.backend = opt->backend;
    ad.app_name = "Lunivect bench-frame-parts";
    ad.frame_stats_capacity = 10000u; /* FW_FRAMES and more: a slice of ten seconds at 240 Hz, and the CSV file */
    ad.gpu = &dd;
    run.ctx = ctx;
    run.scene = opt->scene;
    run.seconds = opt->seconds;
    run.heat_s = opt->heat_s;
    run.stall_ms = opt->stall_ms;
    run.line = fp_window_line;
    run.done = fp_window_done;
    if (!fp_ok(lnv_app_create(ctx, &ad, &run.app), "the app")) return;
    run.done_user = run.app;
    wd.title = "bench-frame-parts";
    wd.width = (int32_t)((float)opt->width / opt->scale);
    wd.height = (int32_t)((float)opt->height / opt->scale);
    wd.present_mode = LNV_GPU_PRESENT_FIFO;
    wd.ui = true;
    if (fp_ok(lnv_window_create(run.app, &wd, &run.win), "the window")) {
        if (fp_ok(fw_start(&run), "the first step")) (void)fp_ok(lnv_app_run(run.app), "the app");
        if (fp_result == LNV_OK && opt->csv != NULL) (void)fp_ok(lnv_app_write_frame_stats_csv(run.app, opt->csv), "the CSV file");
        lnv_window_destroy(run.win);
    }
    fw_end(&run);
    lnv_app_destroy(run.app);
}

/* ==== Command line =========================================================================== */

static int fp_usage(void)
{
    fprintf(stderr, "usage: bench-frame-parts [--scene home|table|icons|video|view3d|all] [--backend d3d11|d3d12|vulkan|metal|gles3] [--software]\n"
                    "                         [--width N --height N --scale S] [--seconds S] [--hz N] [--stall MS] [--window [--heat S]] [--csv FILE] [--picture FILE]\n");
    return 2;
}

static bool fp_args(int argc, char **argv, FpOpts *o)
{
    int i;
    for (i = 1; i < argc; ++i) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(a, "--software") == 0) { o->software = true; continue; }
        if (strcmp(a, "--window") == 0) { o->window = true; continue; }
        if (v == NULL) return false;
        ++i;
        if (strcmp(a, "--scene") == 0) o->scene = v;
        else if (strcmp(a, "--csv") == 0) o->csv = v;
        else if (strcmp(a, "--picture") == 0) o->picture = v;
        else if (strcmp(a, "--width") == 0) o->width = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(a, "--height") == 0) o->height = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(a, "--scale") == 0) o->scale = (float)strtod(v, NULL);
        else if (strcmp(a, "--seconds") == 0) o->seconds = strtod(v, NULL);
        else if (strcmp(a, "--hz") == 0) fp_hz = strtod(v, NULL);
        else if (strcmp(a, "--stall") == 0) o->stall_ms = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(a, "--heat") == 0) o->heat_s = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(a, "--backend") == 0) {
            if (strcmp(v, "d3d11") == 0) o->backend = LNV_GPU_BACKEND_D3D11;
            else if (strcmp(v, "d3d12") == 0) o->backend = LNV_GPU_BACKEND_D3D12;
            else if (strcmp(v, "vulkan") == 0) o->backend = LNV_GPU_BACKEND_VULKAN;
            else if (strcmp(v, "metal") == 0) o->backend = LNV_GPU_BACKEND_METAL;
            else if (strcmp(v, "gles3") == 0) o->backend = LNV_GPU_BACKEND_GLES3;
            else return false;
        } else return false;
    }
    return o->width >= 640u && o->width <= 7680u && o->height >= 480u && o->height <= 4320u && o->scale >= 0.5f && o->scale <= 4.0f &&
           o->seconds > 0.0 && o->seconds <= 20.0 && fp_hz >= 30.0 && fp_hz <= 200.0 && o->stall_ms <= 1000u && o->heat_s <= 600u && (o->heat_s == 0u || o->window);
}

int main(int argc, char **argv)
{
    static Fp fp;
    FpOpts opt;
    uint32_t i, ran = 0u;
    memset(&opt, 0, sizeof(opt));
    opt.scene = "all";
#if defined(_WIN32)
    opt.backend = LNV_GPU_BACKEND_D3D11;
#elif defined(__APPLE__)
    opt.backend = LNV_GPU_BACKEND_METAL;
#else
    opt.backend = LNV_GPU_BACKEND_VULKAN;
#endif
    opt.width = 2560u;
    opt.height = 1440u;
    opt.scale = 1.5f;
    opt.seconds = 6.0;
    if (!fp_args(argc, argv, &opt)) return fp_usage();
    lnv_strbuf_init(&fp_csv_text, lnv_default_allocator());
    for (i = 0u; fp_scene(i) != NULL && fp_result == LNV_OK; ++i) {
        const FpScene *s = fp_scene(i);
        LnvContext *ctx = NULL;
        if (strcmp(opt.scene, "all") != 0 && strcmp(opt.scene, s->name) != 0) continue;
        if (!fp_ok(lnv_context_create(NULL, &ctx), "the context")) break;
        ++ran;
        memset(&fp, 0, sizeof(fp));
        fp.ctx = ctx;
        fp.w = (float)opt.width / opt.scale;
        fp.h = (float)opt.height / opt.scale;
        if (opt.window) fp_window(ctx, &opt);
        else fp_offscreen(&fp, &opt, s, ran != 1u);
        if (fp_result != LNV_OK) fprintf(stderr, "bench-frame-parts: %s: %s: %s (%s)\n", s->name, fp_where, lnv_result_name(fp_result), lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        free(fp.gallery);
        if (opt.window) break;          /* it has shown all of them */
    }
    lnv_strbuf_destroy(&fp_csv_text);
    if (ran == 0u) return fp_usage();
    return fp_result == LNV_OK ? 0 : 1;
}
