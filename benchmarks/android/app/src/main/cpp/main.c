/*
 * The benchmarks of benchmarks/app in a window of an Android device (T7-IOS-01, RFC-0057). A program of the command line has no window
 * there. The results are in the log, with the tag LunivectBench; "BENCH done" is the last of them.
 * SPDX-License-Identifier: MIT
 */
#include "bench_session.h"
#include "lunivect/app.h"
#include "lunivect/platform_android.h"

#include <android/log.h>
#include <jni.h>
#include <stdio.h>
#include <string.h>

#define FB_SAY(...) __android_log_print(ANDROID_LOG_INFO, "LunivectBench", __VA_ARGS__)

static char fb_backend[16], fb_arguments[256];
static BsRun fb_run;

static void fb_copy(JNIEnv *env, jstring from, char *to, size_t cap)
{
    const char *s = (*env)->GetStringUTFChars(env, from, NULL);
    if (s == NULL) return;
    (void)snprintf(to, cap, "%s", s);
    (*env)->ReleaseStringUTFChars(env, from, s);
}

JNIEXPORT void JNICALL
Java_org_lunivect_framebench_BenchActivity_nativeSetArguments(JNIEnv *env, jclass cls, jstring backend, jstring arguments)
{
    LNV_UNUSED(cls);
    fb_copy(env, backend, fb_backend, sizeof(fb_backend));
    fb_copy(env, arguments, fb_arguments, sizeof(fb_arguments));
}

static void fb_line(void *user, const char *text)
{
    LNV_UNUSED(user);
    FB_SAY("%s", text);
}

static void fb_log(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
    FB_SAY("[%s] %s", rec->module, rec->message);
}

static void fb_done(void *user, bool good)
{
    FB_SAY("BENCH done: %s", good ? "good" : "not all of it");
    lnv_app_quit((LnvApp *)user);
}

void lnv_android_main(void *game_activity, const void *saved_state, size_t saved_state_size)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvLogSink sink = lnv_log_sink_init();
    LnvContext *ctx = NULL;
    LnvResult r;
    LNV_UNUSED(game_activity);
    LNV_UNUSED(saved_state);
    LNV_UNUSED(saved_state_size);
    sink.write = fb_log;
    sink.min_level = LNV_LOG_WARN;
    cd.log = &sink;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return;
    if (strcmp(fb_backend, "gles3") == 0) gd.backend = LNV_GPU_BACKEND_GLES3;
    if (strcmp(fb_backend, "vulkan") == 0) gd.backend = LNV_GPU_BACKEND_VULKAN;
    ad.app_name = "Lunivect Frame Bench";
    ad.frame_stats_capacity = 10000u; /* FW_FRAMES and more: a slice of ten seconds at 240 Hz */
    ad.gpu = &gd;
    memset(&fb_run, 0, sizeof(fb_run));
    fb_run.ctx = ctx;
    fb_run.line = fb_line;
    fb_run.done = fb_done;
    r = lnv_app_create(ctx, &ad, &fb_run.app);
    if (r == LNV_OK) {
        fb_run.user = fb_run.app;
        wd.title = "Lunivect Frame Bench";
        wd.ui = true;
        r = lnv_window_create(fb_run.app, &wd, &fb_run.win);
        if (r == LNV_OK) r = bs_start(&fb_run, fb_arguments);
        if (r == LNV_OK) r = lnv_app_run(fb_run.app);
    }
    FB_SAY("BENCH end: %s %s", lnv_result_name(r), r == LNV_OK ? "" : lnv_context_last_error(ctx));
    lnv_window_destroy(fb_run.win);
    bs_end(&fb_run);
    lnv_app_destroy(fb_run.app);
    lnv_context_destroy(ctx);
}
