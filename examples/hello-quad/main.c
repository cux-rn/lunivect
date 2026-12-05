/*
 * hello-quad - the smallest Lunivect application: a spinning, colored quad in one or more
 * windows, drawn with App (main loop, windows, frame scheduling) and GPU (RHI).
 * SPDX-License-Identifier: MIT
 *
 * Keys: Space switches between continuous rendering and on-demand rendering (then every click or
 * key turns the quad by 15 degrees and nothing is drawn in between); Escape quits.
 *
 * Options:
 *   --windows N        open N windows (1..4, default 1)
 *   --on-demand        start in on-demand mode
 *   --frames N         quit after N frames of the first window (smoke tests, CI)
 *   --seconds N        quit after N seconds (benchmarks: tools/bench; from another thread, lnv_app_quit)
 *   --software         use the software rasterizer (WARP, lavapipe)
 *   --backend NAME     d3d11 or vulkan (default: the best one built in)
 *   --stats FILE.csv   write the frame statistics on exit
 * On exit it prints the loop's wake-ups and frames (B-IDLE: an idle on-demand app does not wake).
 */
#include "lunivect/app.h"
#include "shaders/generated/quad.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HQ_MAX_WINDOWS 4

typedef struct Vertex { float x, y, r, g, b, a; } Vertex;
typedef struct Params { float xform[4]; } Params;

typedef struct HelloQuad {
    LnvApp *app;
    LnvGpuShader vs, ps;
    LnvGpuPipeline pipeline;
    LnvWindow *windows[HQ_MAX_WINDOWS];
    uint32_t window_count;
    bool continuous;
    double clicks;                 /* on-demand: quarter-turns / 6 (15 degrees each) */
    int64_t t0;                    /* time the animation started */
    uint64_t quit_after;           /* --frames */
    uint64_t first_window_frames;
    double quit_seconds;           /* --seconds */
    LnvResult setup_error;
} HelloQuad;

/* --seconds: a timer thread ends the run; lnv_app_quit may be called from any thread. */
static void hq_quit_later(void *user)
{
    HelloQuad *hq = (HelloQuad *)user;
    lnv_sleep_ns((int64_t)(hq->quit_seconds * 1e9));
    lnv_app_quit(hq->app);
}

static const Vertex g_quad[6] = {
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, -0.5f, 0.20f, 0.75f, 0.35f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f},
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f}, {-0.5f, 0.5f, 0.95f, 0.85f, 0.20f, 1.0f},
};

static bool hq_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    HelloQuad *hq = (HelloQuad *)user;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vb;
    Params p;
    double turns;
    memset(&att, 0, sizeof(att));
    att.texture = fr->target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[0] = 0.06f;   /* Lunivect "Slate Deep"-like background */
    att.clear[1] = 0.08f;
    att.clear[2] = 0.12f;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(fr->cmd, &rp);
    /* Vertices live in per-frame upload memory: nothing to re-upload after a device recovery. */
    if (lnv_gpu_frame_alloc(fr->device, sizeof(g_quad), 16, &vb) == LNV_OK) {
        memcpy(vb.data, g_quad, sizeof(g_quad));
        /* Animations are sampled at the predicted present time, never by counting frames (09 §4). */
        turns = hq->continuous ? (double)(fr->present_time_ns - hq->t0) * 1e-9 * 0.25 : hq->clicks / 24.0;
        p.xform[0] = (float)cos(turns * 6.283185307179586);
        p.xform[1] = (float)sin(turns * 6.283185307179586);
        p.xform[2] = fr->width > 0 ? (float)fr->height / (float)fr->width : 1.0f;
        p.xform[3] = 0.0f;
        lnv_gpu_cmd_set_pipeline(fr->cmd, hq->pipeline);
        lnv_gpu_cmd_set_viewport(fr->cmd, 0.0f, 0.0f, (float)fr->width, (float)fr->height, 0.0f, 1.0f);
        lnv_gpu_cmd_set_vertex_buffer(fr->cmd, 0, vb.buffer, vb.offset);
        lnv_gpu_cmd_push_uniforms(fr->cmd, 0, 0, &p, sizeof(p));
        lnv_gpu_cmd_draw(fr->cmd, 6, 1, 0, 0);
    }
    lnv_gpu_cmd_end_render_pass(fr->cmd);
    if (fr->window == hq->windows[0] && hq->quit_after != 0 && ++hq->first_window_frames >= hq->quit_after) {
        lnv_app_quit(app);
    }
    return false;   /* continuous windows render anyway; on-demand ones wait for the next click */
}

static void hq_set_mode(HelloQuad *hq, bool continuous)
{
    uint32_t i;
    hq->continuous = continuous;
    hq->t0 = lnv_time_now_ns() - (int64_t)(hq->clicks / 24.0 / 0.25 * 1e9);   /* continue from the same angle */
    for (i = 0; i < hq->window_count; ++i) {
        if (hq->windows[i] != NULL) lnv_window_set_frame_mode(hq->windows[i], continuous ? LNV_FRAME_CONTINUOUS : LNV_FRAME_ON_DEMAND);
    }
    printf("hello-quad: %s\n", continuous ? "continuous" : "on demand (click or press a key to turn the quad)");
}

/* On demand: turn the quad by 15 degrees and redraw every window (nothing is drawn otherwise). */
static void hq_turn(HelloQuad *hq)
{
    uint32_t i;
    if (hq->continuous) return;
    hq->clicks += 1.0;
    for (i = 0; i < hq->window_count; ++i) {
        if (hq->windows[i] != NULL) lnv_window_request_frame(hq->windows[i]);
    }
}

static bool hq_event(void *user, LnvApp *app, const LnvEvent *e)
{
    HelloQuad *hq = (HelloQuad *)user;
    if (e->type == LNV_EVENT_KEY_DOWN) {
        if (e->u.key.key == LNV_KEY_ESCAPE) {
            lnv_app_quit(app);
            return true;
        }
        if (e->u.key.key == LNV_KEY_SPACE) {
            if (!e->u.key.repeat) {
                if (hq->continuous) hq->clicks = (double)(lnv_time_now_ns() - hq->t0) * 1e-9 * 0.25 * 24.0;
                hq_set_mode(hq, !hq->continuous);
            }
            return true;
        }
        hq_turn(hq);
    } else if (e->type == LNV_EVENT_POINTER_DOWN) {
        hq_turn(hq);
    } else if (e->type == LNV_EVENT_GPU_DEVICE_LOST) {
        printf("hello-quad: GPU device lost, recovering\n");
    } else if (e->type == LNV_EVENT_GPU_DEVICE_RESTORED) {
        printf("hello-quad: GPU device restored\n");
    }
    return false;   /* App's defaults: closing the last window quits */
}

static bool hq_setup_gpu(HelloQuad *hq)
{
    LnvGpuDevice *dev = lnv_app_device(hq->app);
    LnvGpuCaps caps;
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget target;
    static const LnvGpuVertexBufferLayout vb = {sizeof(Vertex), LNV_GPU_STEP_VERTEX};
    static const LnvGpuVertexAttribute attrs[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT4, 8, 0}};
    lnv_gpu_device_caps(dev, &caps);
    if (!lnv_shader_quad_vs_main(caps.shader_format, &sd) || lnv_gpu_shader_create(dev, &sd, &hq->vs) != LNV_OK) return false;
    if (!lnv_shader_quad_ps_main(caps.shader_format, &sd) || lnv_gpu_shader_create(dev, &sd, &hq->ps) != LNV_OK) return false;
    memset(&pd, 0, sizeof(pd));
    memset(&target, 0, sizeof(target));
    target.format = LNV_GPU_FORMAT_BGRA8_UNORM;   /* the windows' swapchain format (LnvWindowDesc default) */
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = hq->vs;
    pd.fragment_shader = hq->ps;
    pd.vertex_buffers = &vb;
    pd.vertex_buffer_count = 1;
    pd.attributes = attrs;
    pd.attribute_count = 2;
    pd.color_targets = &target;
    pd.color_target_count = 1;
    pd.debug_name = "hello-quad";
    if (lnv_gpu_pipeline_create(dev, &pd, &hq->pipeline) != LNV_OK) return false;
    printf("hello-quad: %s on %s%s\n", lnv_gpu_backend_name(caps.backend), caps.device_name, caps.software ? " (software)" : "");
    return true;
}

static int hq_usage(void)
{
    fprintf(stderr, "usage: hello-quad [--windows N] [--on-demand] [--frames N] [--seconds N] [--software] [--backend d3d11|vulkan] "
                    "[--stats FILE.csv]\n");
    return 2;
}

int main(int argc, char **argv)
{
    HelloQuad hq;
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvAppCounters counters;
    const char *stats = NULL;
    uint32_t want_windows = 1, i;
    int64_t started;
    LnvThread *timer = NULL;
    LnvResult r;
    int arg, code = 0;
    memset(&hq, 0, sizeof(hq));
    hq.continuous = true;
    for (arg = 1; arg < argc; ++arg) {
        const char *a = argv[arg];
        const char *next = arg + 1 < argc ? argv[arg + 1] : NULL;
        if (strcmp(a, "--on-demand") == 0) {
            hq.continuous = false;
        } else if (strcmp(a, "--software") == 0) {
            gd.flags |= LNV_GPU_DEVICE_SOFTWARE;
        } else if (strcmp(a, "--windows") == 0 && next != NULL) {
            want_windows = (uint32_t)strtoul(next, NULL, 10);
            ++arg;
            if (want_windows < 1 || want_windows > HQ_MAX_WINDOWS) return hq_usage();
        } else if (strcmp(a, "--frames") == 0 && next != NULL) {
            hq.quit_after = (uint64_t)strtoull(next, NULL, 10);
            ++arg;
        } else if (strcmp(a, "--seconds") == 0 && next != NULL) {
            hq.quit_seconds = strtod(next, NULL);
            ++arg;
            if (!(hq.quit_seconds > 0.0)) return hq_usage();
        } else if (strcmp(a, "--backend") == 0 && next != NULL) {
            if (strcmp(next, "d3d11") == 0) gd.backend = LNV_GPU_BACKEND_D3D11;
            else if (strcmp(next, "vulkan") == 0) gd.backend = LNV_GPU_BACKEND_VULKAN;
            else if (strcmp(next, "metal") == 0) gd.backend = LNV_GPU_BACKEND_METAL;
            else return hq_usage();
            ++arg;
        } else if (strcmp(a, "--stats") == 0 && next != NULL) {
            stats = next;
            ++arg;
        } else {
            return hq_usage();
        }
    }

    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    ad.app_name = "Lunivect hello-quad";
    ad.gpu = &gd;
    ad.callbacks.user = &hq;
    ad.callbacks.event = hq_event;
    ad.callbacks.frame = hq_frame;
    r = lnv_app_create(ctx, &ad, &hq.app);
    if (r != LNV_OK) {
        fprintf(stderr, "hello-quad: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return 1;
    }
    if (!hq_setup_gpu(&hq)) {
        fprintf(stderr, "hello-quad: GPU setup failed: %s\n", lnv_context_last_error(ctx));
        code = 1;
    }
    for (i = 0; code == 0 && i < want_windows; ++i) {
        LnvWindowDesc wd = lnv_window_desc_default();
        char title[64];
        (void)snprintf(title, sizeof(title), want_windows > 1 ? "Lunivect hello-quad (%u/%u)" : "Lunivect hello-quad",
                       (unsigned)(i + 1), (unsigned)want_windows);
        wd.title = title;
        wd.width = 640;
        wd.height = 480;
        wd.frame_mode = hq.continuous ? LNV_FRAME_CONTINUOUS : LNV_FRAME_ON_DEMAND;
        if (lnv_window_create(hq.app, &wd, &hq.windows[i]) != LNV_OK) {
            fprintf(stderr, "hello-quad: window: %s\n", lnv_context_last_error(ctx));
            code = 1;
        }
        hq.window_count = i + 1;
    }
    if (code == 0) {
        hq_set_mode(&hq, hq.continuous);
        started = lnv_time_now_ns();
        if (hq.quit_seconds > 0.0 && lnv_thread_create(NULL, hq_quit_later, &hq, "quit timer", &timer) != LNV_OK) {
            fprintf(stderr, "hello-quad: cannot start the --seconds timer\n");
            code = 1;
        }
        r = code == 0 ? lnv_app_run(hq.app) : LNV_OK;
        if (timer != NULL) lnv_thread_join(timer);
        if (r != LNV_OK) {
            fprintf(stderr, "hello-quad: %s\n", lnv_context_last_error(ctx));
            code = 1;
        }
        lnv_app_counters(hq.app, &counters);
        printf("hello-quad: %.1f s, %llu frames, %llu loop wake-ups, %llu live-resize frames, %llu device recoveries\n",
               (double)(lnv_time_now_ns() - started) * 1e-9, (unsigned long long)counters.frames,
               (unsigned long long)counters.wakeups, (unsigned long long)counters.live_resize_frames,
               (unsigned long long)counters.device_recoveries);
        if (stats != NULL) {
            if (lnv_app_write_frame_stats_csv(hq.app, stats) == LNV_OK) printf("hello-quad: frame statistics in %s\n", stats);
            else code = 1;
        }
    }
    for (i = 0; i < hq.window_count; ++i) lnv_window_destroy(hq.windows[i]);
    if (lnv_app_device(hq.app) != NULL) {
        lnv_gpu_pipeline_destroy(lnv_app_device(hq.app), hq.pipeline);
        lnv_gpu_shader_destroy(lnv_app_device(hq.app), hq.vs);
        lnv_gpu_shader_destroy(lnv_app_device(hq.app), hq.ps);
    }
    lnv_app_destroy(hq.app);
    lnv_context_destroy(ctx);
    return code;
}
