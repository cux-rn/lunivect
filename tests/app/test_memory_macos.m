/*
 * Lunivect App - tests: what a program on a Mac still has after a step of the main loop and after a window is closed (KI-2313, KI-2314).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "lunivect/core/time.h"

#import <Foundation/Foundation.h>

#include <mach/mach.h>
#include <stdio.h>
#include <string.h>

static uint32_t g_mm_gone;

@interface LnvTestInThePool_ : NSObject
@end
@implementation LnvTestInThePool_
- (void)dealloc
{
    g_mm_gone += 1u;
    [super dealloc];
}
@end

typedef struct MmFx {
    LnvContext *ctx;
    LnvApp *app;
    uint32_t made, left_most, quit_after;
} MmFx;

/* In it, what Cocoa does in nearly every call: an object that nobody has to release. */
static bool mm_frame(void *user, LnvApp *app, const LnvAppFrame *frame)
{
    MmFx *f = (MmFx *)user;
    LnvGpuColorAttachment to;
    LnvGpuRenderPassDesc pass = lnv_gpu_render_pass_desc_default();
    memset(&to, 0, sizeof(to));
    to.texture = frame->target;
    to.load = LNV_GPU_LOAD_CLEAR;
    to.store = LNV_GPU_STORE_STORE;
    to.clear[3] = 1.0f;
    pass.color = &to;
    pass.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(frame->cmd, &pass);
    lnv_gpu_cmd_end_render_pass(frame->cmd);
    if (f->made - g_mm_gone > f->left_most) f->left_most = f->made - g_mm_gone;
    (void)[[[LnvTestInThePool_ alloc] init] autorelease];
    f->made += 1u;
    if (f->quit_after != 0u && f->made >= f->quit_after) lnv_app_quit(app);
    return false;
}

static bool mm_open(MmFx *f)
{
    LnvAppDesc ad = lnv_app_desc_default();
    memset(f, 0, sizeof(*f));
    g_mm_gone = 0u;
    LNV_CHECK_OK(lnv_context_create(NULL, &f->ctx));
    ad.app_name = "Lunivect memory";
    ad.callbacks.frame = mm_frame;
    ad.callbacks.user = f;
    if (lnv_app_create(f->ctx, &ad, &f->app) == LNV_OK) return true;
    lnv_test_failf(__FILE__, __LINE__, "%s", lnv_context_last_error(f->ctx));
    lnv_context_destroy(f->ctx);
    return false;
}

static LnvWindow *mm_window(MmFx *f, const char *title, int32_t width, int32_t height)
{
    LnvWindowDesc d = lnv_window_desc_default();
    LnvWindow *w = NULL;
    d.title = title;
    d.width = width;
    d.height = height;
    d.frame_mode = LNV_FRAME_CONTINUOUS;
    LNV_CHECK_OK(lnv_window_create(f->app, &d, &w));
    return w;
}

static void mm_run(MmFx *f, int frames)
{
    LnvAppCounters c;
    uint64_t until;
    const int64_t late = lnv_time_now_ns() + 5 * LNV_NS_PER_SEC;
    lnv_app_counters(f->app, &c);
    until = c.frames + (uint64_t)frames;
    while (c.frames < until && lnv_time_now_ns() < late) {
        LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
        lnv_app_counters(f->app, &c);
    }
}

/* A program in C has no pool of its own: nothing may stay that a callback, or Cocoa below it, has left for one. */
static void test_macos_pool(void)
{
    MmFx f;
    if (!mm_open(&f)) return;
    (void)mm_window(&f, "pool", 200, 150);
    mm_run(&f, 5);
    LNV_CHECK(f.made >= 5u);
    LNV_CHECK_EQ_U64(g_mm_gone, f.made);
    f.left_most = 0u;
    f.quit_after = f.made + 5u;
    LNV_CHECK_OK(lnv_app_run(f.app));
    LNV_CHECK(f.made >= f.quit_after);
    LNV_CHECK_EQ_U64(f.left_most, 0u);          /* in the next step, not at the end of it all */
    LNV_CHECK_EQ_U64(g_mm_gone, f.made);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);
}

static double mm_megabytes(void)
{
    task_vm_info_data_t m;
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    memset(&m, 0, sizeof(m));
    (void)task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&m, &n);
    return (double)m.phys_footprint / (1024.0 * 1024.0);
}

/* A picture of 800 x 600 has 1.8 MB. The system keeps the last one of every window that is closed, if nobody tells it not to (KI-2314). */
static void test_macos_closed_windows(void)
{
    MmFx f;
    double before = 0.0, after;
    int64_t slowest = 0;
    int i;
    if (!mm_open(&f)) return;
    (void)mm_window(&f, "stays", 200, 150);
    for (i = 0; i < 25; ++i) {
        LnvWindow *w = mm_window(&f, "closed", 800, 600);
        int64_t took;
        mm_run(&f, 6);
        took = lnv_time_now_ns();
        lnv_window_destroy(w);
        took = lnv_time_now_ns() - took;
        if (took > slowest) slowest = took;
        mm_run(&f, 6);
        if (i == 4) before = mm_megabytes();
    }
    mm_run(&f, 30);
    after = mm_megabytes();
    printf("  20 windows: %.1f MB before, %.1f MB after; %.1f ms to close the slowest\n", before, after, (double)slowest / 1e6);
    LNV_CHECK(after - before < 15.0);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);
}

LNV_TEST_SUITE(app_memory_macos) = {
    {"conformance.app.macos_pool", test_macos_pool},
    {"conformance.app.macos_closed_windows", test_macos_closed_windows},
};
LNV_TEST_SUITE_COUNT(app_memory_macos);
