/*
 * Lunivect App - tests: what a program on a Mac still has after a step of the main loop and after a window is closed (KI-2313, KI-2314).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "lunivect/core/time.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include "lunivect/text.h"
#include "lunivect/ui_widgets.h"
#include "../platform/mac_screen.h"

#include <Block.h>
#include <mach/mach.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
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

/* ==== Live resize pacing through LnvApp + LnvUi (KI-2412) =========================================== */

@interface LnvAppTestFakeDrawable_ : NSObject {
@public
    CFTimeInterval presented_time;
}
- (CFTimeInterval)presentedTime;
@end
@implementation LnvAppTestFakeDrawable_
- (CFTimeInterval)presentedTime { return presented_time; }
@end

@interface LnvAppTestPhBox_ : NSObject {
@public
    MTLDrawablePresentedHandler blk;
}
@end
@implementation LnvAppTestPhBox_
- (void)dealloc
{
    if (blk != nil) Block_release(blk);
    [super dealloc];
}
@end

typedef id (*ArNextImp_)(id, SEL);
typedef void (*ArVoidImp_)(id, SEL);
typedef void (*ArAddPhImp_)(id, SEL, MTLDrawablePresentedHandler);

static struct {
    Method m_next, m_sched, m_present, m_addph;
    ArNextImp_ orig_next;
    ArVoidImp_ orig_sched, orig_present;
    ArAddPhImp_ orig_addph;
    CAMetalLayer *target_layer;
    bool standin;
    int64_t standin_delay_ns;
    int64_t wait_ns, max_wait_ns, acq_ns, next_ns, sched_ns, drw_pres_ns;
    uint32_t wait_calls, wait_timeouts, acq_calls, next_calls, sched_calls, drw_pres_calls;
    atomic_uint ph_added, ph_fired, ph_seen, ph_dropped;
    atomic_bool active;
} g_ar;

static void ar_fire_standin_(LnvAppTestPhBox_ *box, int64_t delay_ns)
{
    [box retain];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay_ns),
                   dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
        @autoreleasepool {
            LnvAppTestFakeDrawable_ *fake = [[[LnvAppTestFakeDrawable_ alloc] init] autorelease];
            fake->presented_time = CACurrentMediaTime();
            atomic_fetch_add(&g_ar.ph_fired, 1u);
            atomic_fetch_add(&g_ar.ph_seen, 1u);
            if (box->blk != nil) box->blk((id<MTLDrawable>)fake);
            [box release];
        }
    });
}

static void ar_swiz_present(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    g_ar.orig_present(self, cmd);
    if (atomic_load(&g_ar.active)) {
        g_ar.drw_pres_ns += lnv_time_now_ns() - t0;
        g_ar.drw_pres_calls += 1u;
    }
}

static void ar_swiz_addph(id self, SEL cmd, MTLDrawablePresentedHandler block)
{
    if (!atomic_load(&g_ar.active) || block == nil) {
        g_ar.orig_addph(self, cmd, block);
        return;
    }
    atomic_fetch_add(&g_ar.ph_added, 1u);
    if (g_ar.standin) {
        LnvAppTestPhBox_ *box = [[[LnvAppTestPhBox_ alloc] init] autorelease];
        const bool with_tx = g_ar.target_layer != nil && g_ar.target_layer.presentsWithTransaction;
        const int64_t delay_ns = g_ar.standin_delay_ns;
        box->blk = Block_copy(block);
        if (with_tx) {
            [box retain];
            CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
                ar_fire_standin_(box, delay_ns);
                [box release];
            });
            CFRunLoopWakeUp(CFRunLoopGetMain());
        } else {
            ar_fire_standin_(box, delay_ns);
        }
        return;
    }
    {
        LnvAppTestPhBox_ *box = [[[LnvAppTestPhBox_ alloc] init] autorelease];
        box->blk = Block_copy(block);
        g_ar.orig_addph(self, cmd, ^(id<MTLDrawable> d) {
            atomic_fetch_add(&g_ar.ph_fired, 1u);
            if (d != nil && d.presentedTime > 0.0) atomic_fetch_add(&g_ar.ph_seen, 1u);
            else atomic_fetch_add(&g_ar.ph_dropped, 1u);
            if (box->blk != nil) box->blk(d);
        });
    }
}

static void ar_swiz_sched(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    g_ar.orig_sched(self, cmd);
    if (atomic_load(&g_ar.active)) {
        g_ar.sched_ns += lnv_time_now_ns() - t0;
        g_ar.sched_calls += 1u;
    }
}

static id ar_swiz_next(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    id d = g_ar.orig_next(self, cmd);
    if (atomic_load(&g_ar.active)) {
        g_ar.next_ns += lnv_time_now_ns() - t0;
        g_ar.next_calls += 1u;
    }
    if (d != nil && g_ar.m_addph == NULL) {
        Class cls = [d class];
        g_ar.m_present = class_getInstanceMethod(cls, @selector(present));
        g_ar.m_addph = class_getInstanceMethod(cls, @selector(addPresentedHandler:));
        if (g_ar.m_present != NULL) {
            g_ar.orig_present = (ArVoidImp_)method_setImplementation(g_ar.m_present, (IMP)ar_swiz_present);
        }
        if (g_ar.m_addph != NULL) {
            g_ar.orig_addph = (ArAddPhImp_)method_setImplementation(g_ar.m_addph, (IMP)ar_swiz_addph);
        }
    }
    return d;
}

static LnvResult ar_hook_wait(LnvGpuSwapchain *sc, int64_t timeout_ns)
{
    const int64_t t0 = lnv_time_now_ns();
    const LnvResult r = lnv_gpu_swapchain_wait(sc, timeout_ns);
    if (atomic_load(&g_ar.active)) {
        const int64_t dt = lnv_time_now_ns() - t0;
        g_ar.wait_ns += dt;
        if (dt > g_ar.max_wait_ns) g_ar.max_wait_ns = dt;
        g_ar.wait_calls += 1u;
        if (r == LNV_ERR_TIMEOUT) g_ar.wait_timeouts += 1u;
    }
    return r;
}

static LnvResult ar_hook_acquire(LnvGpuSwapchain *sc, LnvGpuTexture *out_texture)
{
    const int64_t t0 = lnv_time_now_ns();
    const LnvResult r = lnv_gpu_swapchain_acquire(sc, out_texture);
    if (atomic_load(&g_ar.active)) {
        g_ar.acq_ns += lnv_time_now_ns() - t0;
        g_ar.acq_calls += 1u;
    }
    return r;
}

typedef struct ArFx {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *win;
    double x, y;
    int64_t first_resize_ns, last_resize_ns;
    int64_t sum_gap_ns, max_gap_ns;
    uint32_t resizes, gaps, presents;
    int32_t last_w, last_h;
    bool log_steps;
} ArFx;

static bool ar_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    ArFx *f = (ArFx *)user;
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_WINDOW_RESIZED && f->log_steps) {
        const int64_t now = lnv_time_now_ns();
        if (ev->u.window.width != f->last_w || ev->u.window.height != f->last_h) {
            int64_t gap = 0;
            if (f->resizes == 0u) {
                f->first_resize_ns = now;
            } else {
                gap = now - f->last_resize_ns;
                f->sum_gap_ns += gap;
                if (gap > f->max_gap_ns) f->max_gap_ns = gap;
                f->gaps += 1u;
            }
            f->last_resize_ns = now;
            f->last_w = ev->u.window.width;
            f->last_h = ev->u.window.height;
            if (f->resizes < 12u) {
                printf("    app resize %2u (%4dx%4d): gap=%.2f ms\n",
                       f->resizes, (int)ev->u.window.width, (int)ev->u.window.height, (double)gap / 1e6);
            }
            f->resizes += 1u;
        }
    }
    return false;
}

static void ar_on_shown(const LnvPresentInfo *info, void *user)
{
    ArFx *f = (ArFx *)user;
    LNV_UNUSED(info);
    f->presents += 1u;
}

static void *ar_hand(void *user)
{
    ArFx *f = (ArFx *)user;
    int i;
    mac_mouse(kCGEventMouseMoved, f->x, f->y);
    usleep(150000);
    mac_mouse(kCGEventLeftMouseDown, f->x, f->y);
    usleep(40000);
    for (i = 1; i <= 120; ++i) {
        const double far = (i <= 60 ? i : 120 - i) * 4.0;
        mac_mouse(kCGEventLeftMouseDragged, f->x + far, f->y - far / 4.0);
        usleep(8000);
    }
    mac_mouse(kCGEventLeftMouseUp, f->x, f->y);
    usleep(150000);
    lnv_app_quit(f->app);
    return NULL;
}

static void ar_build_ui(LnvUi *ui)
{
    LnvNode scroll = {0u}, col = {0u};
    int i;
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &scroll) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), scroll) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_set_float(ui, col, LNV_PROP_GAP, 8.0f) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, scroll, col) == LNV_OK);
    for (i = 0; i < 24; ++i) {
        LnvNode t = {0u}, b = {0u};
        char buf[160];
        (void)snprintf(buf, sizeof(buf), "%d. 拖着窗口的边或角来回拉，看里面的文字排版、按钮和边框是不是一起跟着走，没有卡顿也没有闪黑。", i + 1);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TEXT, &t) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, t, LNV_PROP_TEXT, buf) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_enum(ui, t, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD) == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, t) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b) == LNV_OK);
        LNV_REQUIRE(lnv_node_set_string(ui, b, LNV_PROP_TEXT, "看起来对") == LNV_OK);
        LNV_REQUIRE(lnv_node_append(ui, col, b) == LNV_OK);
    }
}

static void ar_run_mode(ArFx *f, NSWindow *ns, const char *label, LnvFrameMode mode, bool standin)
{
    static LnvFrameStats stats[512];
    LnvAppCounters c0, c1;
    pthread_t hand;
    uint32_t nstats, i, live_n = 0u, norm_n = 0u;
    int64_t live_layout = 0, live_rec = 0, live_sub = 0, live_pres = 0, live_max = 0;
    double elapsed_s;

    lnv_window_set_frame_mode(f->win, mode);
    [ns setFrame:NSMakeRect(120, 220, 500, 360) display:YES];
    [ns orderFrontRegardless];
    (void)lnv_platform_window_raise(lnv_app_platform(f->app), lnv_window_platform(f->win), NULL);
    atomic_store(&g_ar.active, false);
    g_ar.standin = standin;
    g_ar.standin_delay_ns = 7 * LNV_NS_PER_MS;
    g_ar.wait_ns = g_ar.max_wait_ns = g_ar.acq_ns = g_ar.next_ns = g_ar.sched_ns = g_ar.drw_pres_ns = 0;
    g_ar.wait_calls = g_ar.wait_timeouts = g_ar.acq_calls = g_ar.next_calls = g_ar.sched_calls = g_ar.drw_pres_calls = 0u;
    atomic_store(&g_ar.ph_added, 0u);
    atomic_store(&g_ar.ph_fired, 0u);
    atomic_store(&g_ar.ph_seen, 0u);
    atomic_store(&g_ar.ph_dropped, 0u);

    /* Warm up normal frames first so standin marks the display as active (not silent). */
    atomic_store(&g_ar.active, true);
    for (i = 0u; i < 6u; ++i) {
        lnv_window_request_frame(f->win);
        LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
        lnv_sleep_ns(12 * LNV_NS_PER_MS);
    }
    /* Reset counters right before the drag. */
    g_ar.wait_ns = g_ar.max_wait_ns = g_ar.acq_ns = g_ar.next_ns = g_ar.sched_ns = g_ar.drw_pres_ns = 0;
    g_ar.wait_calls = g_ar.wait_timeouts = g_ar.acq_calls = g_ar.next_calls = g_ar.sched_calls = g_ar.drw_pres_calls = 0u;
    atomic_store(&g_ar.ph_added, 0u);
    atomic_store(&g_ar.ph_fired, 0u);
    atomic_store(&g_ar.ph_seen, 0u);
    atomic_store(&g_ar.ph_dropped, 0u);
    f->first_resize_ns = f->last_resize_ns = f->sum_gap_ns = f->max_gap_ns = 0;
    f->resizes = f->gaps = f->presents = 0u;
    f->last_w = f->last_h = 0;
    f->log_steps = true;

    lnv_app_counters(f->app, &c0);
    f->x = NSMaxX(ns.frame) - 2.0;
    f->y = NSMinY(ns.frame) + 2.0;
    LNV_REQUIRE(pthread_create(&hand, NULL, ar_hand, f) == 0);
    LNV_CHECK_OK(lnv_app_run(f->app));
    (void)pthread_join(hand, NULL);
    f->log_steps = false;
    atomic_store(&g_ar.active, false);
    lnv_app_counters(f->app, &c1);

    nstats = lnv_app_frame_stats(f->app, stats, (uint32_t)LNV_ARRAY_COUNT(stats));
    for (i = 0u; i < nstats; ++i) {
        if (stats[i].frame_number <= c0.frames || stats[i].frame_number > c1.frames) continue;
        if ((stats[i].flags & LNV_FRAME_STATS_LIVE_RESIZE) != 0u) {
            const int64_t lay = stats[i].t_record_begin_ns - stats[i].t_input_ns;
            const int64_t rec = stats[i].t_record_end_ns - stats[i].t_record_begin_ns;
            const int64_t sub = stats[i].t_submit_end_ns - stats[i].t_record_end_ns;
            const int64_t pres = stats[i].t_present_end_ns - stats[i].t_submit_end_ns;
            const int64_t tot = stats[i].t_present_end_ns - stats[i].t_input_ns;
            live_layout += lay;
            live_rec += rec;
            live_sub += sub;
            live_pres += pres;
            if (tot > live_max) live_max = tot;
            live_n += 1u;
        } else {
            norm_n += 1u;
        }
    }
    elapsed_s = f->gaps > 0u ? (double)(f->last_resize_ns - f->first_resize_ns) / 1e9 : 0.0;
    printf("  [%s] resizes=%u rate=%.1f/s gap(avg=%.2f max=%.2f ms) frames=%llu(live=%u norm=%u) | "
           "live(lay+acq=%.2f rec=%.2f sub=%.2f pres=%.2f max=%.2f ms) | "
           "hooks: wait=%.2f/%u(max=%.2f to=%u) acq=%.2f/%u next=%.2f/%u sched=%.2f/%u drwPres=%.2f/%u | "
           "ph(add=%u fire=%u seen=%u drop=%u)\n",
           label, f->resizes, elapsed_s > 0.0 ? (double)f->gaps / elapsed_s : 0.0,
           f->gaps > 0u ? (double)f->sum_gap_ns / f->gaps / 1e6 : 0.0, (double)f->max_gap_ns / 1e6,
           (unsigned long long)(c1.frames - c0.frames), live_n, norm_n,
           live_n > 0u ? (double)live_layout / live_n / 1e6 : 0.0,
           live_n > 0u ? (double)live_rec / live_n / 1e6 : 0.0,
           live_n > 0u ? (double)live_sub / live_n / 1e6 : 0.0,
           live_n > 0u ? (double)live_pres / live_n / 1e6 : 0.0, (double)live_max / 1e6,
           g_ar.wait_calls > 0u ? (double)g_ar.wait_ns / g_ar.wait_calls / 1e6 : 0.0, g_ar.wait_calls,
           (double)g_ar.max_wait_ns / 1e6, g_ar.wait_timeouts,
           g_ar.acq_calls > 0u ? (double)g_ar.acq_ns / g_ar.acq_calls / 1e6 : 0.0, g_ar.acq_calls,
           g_ar.next_calls > 0u ? (double)g_ar.next_ns / g_ar.next_calls / 1e6 : 0.0, g_ar.next_calls,
           g_ar.sched_calls > 0u ? (double)g_ar.sched_ns / g_ar.sched_calls / 1e6 : 0.0, g_ar.sched_calls,
           g_ar.drw_pres_calls > 0u ? (double)g_ar.drw_pres_ns / g_ar.drw_pres_calls / 1e6 : 0.0, g_ar.drw_pres_calls,
           atomic_load(&g_ar.ph_added), atomic_load(&g_ar.ph_fired), atomic_load(&g_ar.ph_seen), atomic_load(&g_ar.ph_dropped));
    LNV_CHECK(f->resizes >= 5u);
    LNV_CHECK_EQ_U64(g_ar.wait_timeouts, 0u);
    LNV_CHECK(g_ar.max_wait_ns < 50 * LNV_NS_PER_MS);
}

static void test_macos_resize(void)
{
    ArFx f;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvAppPresentHooksForTest_ hooks;
    LnvNativeSurface s;
    NSWindow *ns = nil;
    CAMetalLayer *layer = nil;
    const char *mouse = getenv("LNV_TEST_MOUSE");
    if (mouse == NULL || mouse[0] != '1') {
        printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        return;
    }
    memset(&f, 0, sizeof(f));
    memset(&g_ar, 0, sizeof(g_ar));
    memset(&hooks, 0, sizeof(hooks));
    hooks.wait_swapchain = ar_hook_wait;
    hooks.acquire_swapchain = ar_hook_acquire;
    lnv_app_set_present_hooks_for_test_(&hooks);

    LNV_REQUIRE(lnv_context_create(NULL, &f.ctx) == LNV_OK);
    ad.app_name = "Lunivect resize";
    ad.callbacks.event = ar_on_event;
    ad.callbacks.user = &f;
    LNV_REQUIRE(lnv_app_create(f.ctx, &ad, &f.app) == LNV_OK);
    wd.title = "Resize";
    wd.width = 500;
    wd.height = 360;
    wd.ui = true;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &f.win) == LNV_OK);
    ar_build_ui(lnv_window_ui(f.win));
    LNV_CHECK_OK(lnv_window_set_present_callback(f.win, ar_on_shown, &f));
    LNV_REQUIRE(lnv_platform_window_native_surface(lnv_window_platform(f.win), &s) == LNV_OK);
    ns = ((NSView *)s.window).window;
    layer = (CAMetalLayer *)s.layer;
    [ns setFrameOrigin:NSMakePoint(120, 220)];
    [ns orderFrontRegardless];
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    lnv_sleep_ns(50 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));

    g_ar.target_layer = layer;
    g_ar.m_next = class_getInstanceMethod([CAMetalLayer class], @selector(nextDrawable));
    if (g_ar.m_next != NULL) {
        g_ar.orig_next = (ArNextImp_)method_setImplementation(g_ar.m_next, (IMP)ar_swiz_next);
    }
    if (layer != nil && layer.device != nil) {
        id<MTLCommandQueue> q = [layer.device newCommandQueue];
        id<MTLCommandBuffer> cb = q != nil ? [q commandBuffer] : nil;
        if (cb != nil) {
            g_ar.m_sched = class_getInstanceMethod([cb class], @selector(waitUntilScheduled));
            if (g_ar.m_sched != NULL) {
                g_ar.orig_sched = (ArVoidImp_)method_setImplementation(g_ar.m_sched, (IMP)ar_swiz_sched);
            }
        }
        [q release];
    }

    ar_run_mode(&f, ns, "app on-demand vm", LNV_FRAME_ON_DEMAND, false);
    ar_run_mode(&f, ns, "app on-demand standin", LNV_FRAME_ON_DEMAND, true);
    ar_run_mode(&f, ns, "app continuous standin", LNV_FRAME_CONTINUOUS, true);

    atomic_store(&g_ar.active, false);
    if (g_ar.m_next != NULL && g_ar.orig_next != NULL) (void)method_setImplementation(g_ar.m_next, (IMP)g_ar.orig_next);
    if (g_ar.m_sched != NULL && g_ar.orig_sched != NULL) (void)method_setImplementation(g_ar.m_sched, (IMP)g_ar.orig_sched);
    if (g_ar.m_present != NULL && g_ar.orig_present != NULL) (void)method_setImplementation(g_ar.m_present, (IMP)g_ar.orig_present);
    if (g_ar.m_addph != NULL && g_ar.orig_addph != NULL) (void)method_setImplementation(g_ar.m_addph, (IMP)g_ar.orig_addph);
    lnv_app_set_present_hooks_for_test_(NULL);
    lnv_window_destroy(f.win);
    lnv_app_destroy(f.app);
    lnv_context_destroy(f.ctx);
}

LNV_TEST_SUITE(app_memory_macos) = {
    {"conformance.app.macos_pool", test_macos_pool},
    {"conformance.app.macos_closed_windows", test_macos_closed_windows},
    {"conformance.app.macos_resize", test_macos_resize},
};
LNV_TEST_SUITE_COUNT(app_memory_macos);
