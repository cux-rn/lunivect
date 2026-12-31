/*
 * See frame_window.h.
 * SPDX-License-Identifier: MIT
 */
#include "frame_window.h"
#include "frame_pace.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FW_FRAMES = 4096, FW_WARMUP_MS = 1500, FW_AFTER_MS = 250, FW_SLICE_S = 10 };
enum { FW_MAKE, FW_RUN, FW_DONE };

/* What the display said about a frame, and the canvas of a frame. By number, the newest FW_FRAMES of them. */
typedef struct FwShown {
    uint64_t frame;
    int64_t at_ns;               /* 0: it has not said */
} FwShown;

typedef struct FwCanvas {
    double translate_ms, layer_mb;
    uint32_t passes, layer_textures, batches;
} FwCanvas;

static LnvFrameStats fw_stats[FW_FRAMES];
static FwShown fw_shown[FW_FRAMES];
static FwCanvas fw_canvases[FW_FRAMES];
static double fw_v[FW_FRAMES];
static int64_t fw_refresh_ns;

static int fw_compare(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

void fw_sort(double *v, uint32_t n)
{
    qsort(v, n, sizeof(double), fw_compare);
}

double fw_at(const double *sorted, uint32_t n, double p)
{
    return n == 0u ? -1.0 : sorted[(uint32_t)(p * (double)(n - 1u) + 0.5)];
}

LNV_PRINTF_FORMAT(2, 3) static void fw_say(const FwRun *run, const char *fmt, ...)
{
    char text[256];
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    run->line(run->user, text);
}

static void fw_part(const FwRun *run, const char *name, uint32_t n, const char *unit)
{
    if (n == 0u) {
        fw_say(run, "  %-20s not measured", name);
        return;
    }
    fw_sort(fw_v, n);
    fw_say(run, "  %-20s P50 %8.3f  P95 %8.3f  P99 %8.3f  max %8.3f %s", name, fw_at(fw_v, n, 0.5), fw_at(fw_v, n, 0.95), fw_at(fw_v, n, 0.99),
           fw_at(fw_v, n, 1.0), unit);
}

static void fw_on_shown(const LnvPresentInfo *info, void *user)
{
    FwShown *s = &fw_shown[info->frame_number % FW_FRAMES];
    LNV_UNUSED(user);
    s->frame = info->frame_number;
    s->at_ns = (info->flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) != 0u ? info->actual_display_ns : 0;
    if (info->refresh_period_ns > 0) fw_refresh_ns = info->refresh_period_ns;
}

static int64_t fw_when_shown(const LnvFrameStats *s)
{
    const FwShown *k = &fw_shown[s->frame_number % FW_FRAMES];
    return k->frame == s->frame_number ? k->at_ns : 0;
}

static double fw_refresh_ms(const FwRun *run)
{
    LnvDisplayInfo d;
    if (fw_refresh_ns > 0) return (double)fw_refresh_ns * 1e-6;
    memset(&d, 0, sizeof(d));
    if (lnv_platform_display_info(lnv_app_platform(run->app), 0u, &d) == LNV_OK && d.refresh_rate > 0.0f) return 1000.0 / (double)d.refresh_rate;
    return 0.0;
}

/* The frames that began in from .. to. */
static uint32_t fw_collect(const FwRun *run, int64_t from, int64_t to)
{
    uint32_t n = lnv_app_frame_stats(run->app, fw_stats, (uint32_t)FW_FRAMES), i, kept = 0u;
    for (i = 0u; i < n; ++i) {
        if (fw_stats[i].t_record_begin_ns >= from && fw_stats[i].t_record_begin_ns < to) fw_stats[kept++] = fw_stats[i];
    }
    return kept;
}

typedef double (*FwPart)(const LnvFrameStats *s);
static double fw_update(const LnvFrameStats *s) { return (double)(s->t_record_begin_ns - s->t_wait_end_ns) * 1e-6; }
static double fw_record(const LnvFrameStats *s) { return (double)(s->t_record_end_ns - s->t_record_begin_ns) * 1e-6; }
static double fw_submit(const LnvFrameStats *s) { return (double)(s->t_submit_end_ns - s->t_record_end_ns) * 1e-6; }
static double fw_present(const LnvFrameStats *s) { return (double)(s->t_present_end_ns - s->t_submit_end_ns) * 1e-6; }
static double fw_cpu(const LnvFrameStats *s) { return (double)(s->t_present_end_ns - s->t_wait_end_ns) * 1e-6; }
static double fw_gpu(const LnvFrameStats *s) { return s->gpu_time_ns >= 0 ? (double)s->gpu_time_ns * 1e-6 : -1.0; }
static double fw_seen(const LnvFrameStats *s) { return fw_when_shown(s) != 0 ? (double)(fw_when_shown(s) - s->t_input_ns) * 1e-6 : -1.0; }

/* How many of the frames before it are still to be seen when a frame takes its input: what a frame has to wait behind. */
static uint32_t fw_behind(uint32_t n)
{
    uint32_t i, k, count = 0u;
    for (i = 8u; i < n; ++i) {
        uint32_t ahead = 0u;
        for (k = 1u; k <= 8u && ahead <= 8u; ++k) {
            const int64_t at = fw_when_shown(&fw_stats[i - k]);
            if (at == 0) ahead = 9u;
            else if (at > fw_stats[i].t_input_ns) ++ahead;
        }
        if (ahead <= 8u) fw_v[count++] = (double)ahead;
    }
    return count;
}

static uint32_t fw_take(uint32_t n, FwPart part)
{
    uint32_t i, count = 0u;
    for (i = 0u; i < n; ++i) {
        const double v = part(&fw_stats[i]);
        if (v >= 0.0) fw_v[count++] = v;
    }
    return count;
}

/* How often a picture came, and what was missed. */
static void fw_pace(const FwRun *run, const char *what, uint32_t n)
{
    static int64_t at[FW_FRAMES];
    const double refresh = fw_refresh_ms(run);
    uint32_t i, shown = 0u;
    bool display = true;
    for (i = 0u; i < n; ++i) {
        if (fw_when_shown(&fw_stats[i]) != 0) at[shown++] = fw_when_shown(&fw_stats[i]);
    }
    if (shown + shown / 8u < n) {                    /* it does not say it, or not of most of them */
        display = false;
        for (shown = 0u; shown < n; ++shown) at[shown] = fw_stats[shown].t_present_end_ns;
    }
    if (shown < 2u) {
        fw_say(run, "%s: %u frames, too few to say anything", what, (unsigned)n);
        return;
    }
    fw_say(run, "%s: %u frames, %.1f a second, a refresh is %.2f ms, %u missed (%s)", what, (unsigned)n,
           (double)(shown - 1u) * 1e9 / (double)(at[shown - 1u] - at[0]), refresh, (unsigned)bench_missed(at, shown, refresh),
           display ? "by the times of the display" : "by the times of handing over: the display says none");
    for (i = 1u; i < shown; ++i) fw_v[i - 1u] = (double)(at[i] - at[i - 1u]) * 1e-6;
    fw_part(run, "picture to picture", shown - 1u, "ms");
}

static void fw_report(const FwRun *run)
{
    const uint32_t n = fw_collect(run, run->t_from_ns, run->t_to_ns), c = run->seen < (uint32_t)FW_FRAMES ? run->seen : (uint32_t)FW_FRAMES;
    uint32_t i, k;
    fw_pace(run, fp_scene(run->index)->name, n);
    fw_part(run, "input and update", fw_take(n, fw_update), "ms");
    fw_part(run, "record + translate", fw_take(n, fw_record), "ms");
    for (i = 0u; i < c; ++i) fw_v[i] = fw_canvases[i].translate_ms;
    fw_part(run, "  translate", c, "ms");
    fw_part(run, "submit", fw_take(n, fw_submit), "ms");
    for (i = 0u, k = 0u; i < n && i < c; ++i, ++k) fw_v[k] = fw_submit(&fw_stats[i]) + fw_canvases[i].translate_ms;
    fw_part(run, "translate + submit", k, "ms");
    fw_part(run, "present", fw_take(n, fw_present), "ms");
    fw_part(run, "all of the CPU", fw_take(n, fw_cpu), "ms");
    fw_part(run, "GPU", fw_take(n, fw_gpu), "ms");
    fw_part(run, "input to display", fw_take(n, fw_seen), "ms");
    fw_part(run, "unseen at the input", fw_behind(n), "frames");
    if (c != 0u) {
        const FwCanvas *last = &fw_canvases[(run->seen - 1u) % (uint32_t)FW_FRAMES];
        for (i = 0u; i < c; ++i) fw_v[i] = fw_canvases[i].layer_mb;
        fw_sort(fw_v, c);
        fw_say(run, "  the canvas: %u passes, each into another target; %u batches; %u temporary textures with %.1f MB (at most %.1f MB)",
               (unsigned)last->passes, (unsigned)last->batches, (unsigned)last->layer_textures, last->layer_mb, fw_at(fw_v, c, 1.0));
    }
}

static void fw_heat_line(const FwRun *run, int64_t from, int64_t to)
{
    const uint32_t n = fw_collect(run, from, to);
    char what[64];
    uint32_t k;
    double cpu, gpu, gpu99;
    (void)snprintf(what, sizeof(what), "after %3u s", (unsigned)((to - run->t_from_ns) / LNV_NS_PER_SEC));
    fw_pace(run, what, n);
    k = fw_take(n, fw_cpu);
    fw_sort(fw_v, k);
    cpu = fw_at(fw_v, k, 0.5);
    k = fw_take(n, fw_gpu);
    fw_sort(fw_v, k);
    gpu = fw_at(fw_v, k, 0.5);
    gpu99 = fw_at(fw_v, k, 0.99);
    fw_say(run, "  CPU P50 %.3f ms, GPU P50 %.3f P99 %.3f ms, the device is %s", cpu, gpu, gpu99, run->warmth != NULL ? run->warmth(run->user) : "not asked");
}

/* The canvas of the frame before this one. */
static void fw_note_canvas(FwRun *run)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    FwCanvas *c = &fw_canvases[run->seen % (uint32_t)FW_FRAMES];
    lnv_render2d_stats(run->fp.r2d, &st);
    c->translate_ms = (double)st.end_ns * 1e-6;
    c->layer_mb = (double)st.layer_bytes / (1024.0 * 1024.0);
    c->passes = 1u + st.layers + st.filter_passes;
    c->layer_textures = st.layer_textures;
    c->batches = st.batches;
    run->seen++;
}

static void fw_make(FwRun *run)
{
    Fp *fp = &run->fp;
    const FpScene *s;
    int32_t w = 0, h = 0, pw = 0, ph = 0;
    const LnvPlatformWindow *pwin = lnv_window_platform(run->win);
    while ((s = fp_scene(run->index)) != NULL && strcmp(run->scene, "all") != 0 && strcmp(run->scene, s->name) != 0) run->index++;
    if (s == NULL || fp_result != LNV_OK) {
        run->phase = FW_DONE;
        return;
    }
    lnv_platform_window_size(pwin, &w, &h);
    lnv_platform_window_pixel_size(pwin, &pw, &ph);
    memset(fp, 0, sizeof(*fp));
    fp->ctx = run->ctx;
    fp->dev = lnv_app_device(run->app);
    fp->r2d = lnv_app_render2d(run->app);
    fp->ui = lnv_window_ui(run->win);
    fp->w = (float)w;
    fp->h = (float)h;
    if (run->frame == 0u) {
        LnvGpuCaps caps = lnv_gpu_caps_init();
        (void)lnv_gpu_device_caps(fp->dev, &caps);
        fw_say(run, "frame parts: %s, %s, %d x %d DIP, %d x %d pixels", caps.device_name, lnv_gpu_backend_name(caps.backend), (int)w, (int)h, (int)pw, (int)ph);
    }
    fp_scene_make(fp, s);
    run->t_scene_ns = lnv_time_now_ns();
    run->t_from_ns = run->t_scene_ns + (int64_t)FW_WARMUP_MS * LNV_NS_PER_MS;
    run->t_to_ns = run->t_from_ns + (run->heat_s != 0u ? (int64_t)run->heat_s * LNV_NS_PER_SEC : (int64_t)(run->seconds * 1e9));
    run->seen = 0u;
    run->phase = FW_RUN;
    if (run->heat_s != 0u) fw_say(run, "heat: %s for %u s", s->name, (unsigned)run->heat_s);
}

/* Its nodes go before what they show; the gallery stays, it is the last one. */
static void fw_unmake(FwRun *run)
{
    if (run->fp.page.id == 0u) {
        run->phase = FW_DONE;
        return;
    }
    lnv_node_destroy(run->fp.ui, run->fp.page);
    fp_scene_destroy(&run->fp);
    memset(&run->fp, 0, sizeof(run->fp));
    run->index++;
    run->phase = FW_MAKE;
}

/* Runs in lnv_ui_update, and asks for the next one. */
static void fw_step(LnvUi *ui, void *user)
{
    FwRun *run = (FwRun *)user;
    const int64_t now = lnv_time_now_ns();
    if (run->phase == FW_MAKE) {
        fw_make(run);
    } else if (run->phase == FW_RUN) {
        if (now >= run->t_from_ns && now < run->t_to_ns) fw_note_canvas(run);
        if (run->heat_s != 0u && now >= run->t_from_ns + (int64_t)((run->frame + 1u) * FW_SLICE_S) * LNV_NS_PER_SEC) {
            const int64_t from = run->t_from_ns + (int64_t)(run->frame * FW_SLICE_S) * LNV_NS_PER_SEC;
            fw_heat_line(run, from, from + (int64_t)FW_SLICE_S * LNV_NS_PER_SEC);
            run->frame++;
        }
        if (now >= run->t_to_ns + (int64_t)FW_AFTER_MS * LNV_NS_PER_MS || fp_result != LNV_OK) {     /* the last ones are shown, and timed */
            if (fp_result == LNV_OK && run->heat_s == 0u) fw_report(run);
            if (run->heat_s != 0u) run->phase = FW_DONE;
            else fw_unmake(run);
            run->frame = 1u;
        } else {
            run->fp.step(&run->fp, (float)((double)(now - run->t_scene_ns) * 1e-9));
            if (run->stall_ms != 0u && run->heat_s == 0u && ++run->frame % 72u == 0u) lnv_sleep_ns((int64_t)run->stall_ms * LNV_NS_PER_MS);
        }
    }
    if (fp_result != LNV_OK) run->phase = FW_DONE;
    if (run->phase == FW_DONE) {
        lnv_window_set_frame_mode(run->win, LNV_FRAME_ON_DEMAND);
        (void)lnv_window_set_present_callback(run->win, NULL, NULL);
        if (fp_result != LNV_OK) fw_say(run, "stopped: %s: %s: %s", fp_where, lnv_result_name(fp_result), lnv_context_last_error(run->ctx));
        run->done(run->done_user);
        return;
    }
    (void)fp_ok(lnv_ui_post(ui, fw_step, run), "the next step");
}

LnvResult fw_start(FwRun *run)
{
    LnvResult r = lnv_window_set_present_callback(run->win, fw_on_shown, run);
    run->phase = FW_MAKE;
    run->index = 0u;
    run->frame = 0u;
    if (r == LNV_OK) r = lnv_ui_post(lnv_window_ui(run->win), fw_step, run);
    if (r == LNV_OK) lnv_window_set_frame_mode(run->win, LNV_FRAME_CONTINUOUS);
    return r;
}

void fw_end(FwRun *run)
{
    if (run->fp.dev == NULL) return;
    fp_scene_destroy(&run->fp);
    free(run->fp.gallery);
    memset(&run->fp, 0, sizeof(run->fp));
}
