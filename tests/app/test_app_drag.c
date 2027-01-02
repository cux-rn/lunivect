/*
 * Lunivect App - drags that leave a window (RFC-0040 §6.2, §9) on real windows.
 * Nothing is dragged and no mouse is moved: pointer events are made up, and instead of DoDragDrop a function of this file runs, which
 * plays Windows. It calls the source and the windows as Windows would.
 * SPDX-License-Identifier: MIT
 */
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef COBJMACROS
#    define COBJMACROS
#  endif
#  include <windows.h>
#  include <ole2.h>
#endif

#include "lnv_test.h"
#include "app_internal.h"
#include "../gpu/common/gpu_internal.h"
#include "../platform/drop_in.h"
#include "../platform/platform_internal.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Two windows, 200 x 150. Each has a card (0, 0, 60, 40), from which a drag begins, and to the right of it a box (60, 0, 60, 40), which takes
 * cards and text. */
typedef struct AdFx {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvApp *app;
    LnvPlatform *plat;
    LnvLogSink sink;
    uint32_t errors;                     /* in the log */
    LnvWindow *w[2];
    LnvUi *ui[2];
    LnvNode card[2], box[2];
    LnvUiDragDesc desc;
    LnvDataOffer offer;
    uint32_t provided, released, own_ends;
    char log[1024];
    uint32_t overs;
    uint32_t frames[2];
    int64_t last_present_ns[2], refresh_ns;
    bool backwards;                      /* a frame was told an earlier time than the one before */
    LnvVec2 let_go;                      /* what onDragFinish has said about the place */
    bool kept;                           /* onDragFinish has not told to delete the original */
    void (*on_over)(struct AdFx *f);
    void (*on_drop)(struct AdFx *f);
    void (*on_user)(struct AdFx *f);     /* LNV_EVENT_USER */
#if defined(_WIN32)
    void (*script)(struct AdFx *f);
    IDataObject *data;
    IDropSource *source;
    HRESULT hr;
    DWORD effect;
    DWORD may;                           /* what the source allows, as Windows knows it */
    DWORD told;                          /* the last answer of a window to it */
    bool arrow;                          /* we show the cursor ourselves */
#endif
    uint32_t drags;
} AdFx;

static void ad_note_(AdFx *f, const char *text)
{
    const size_t at = strlen(f->log);
    if (at + strlen(text) + 2u < sizeof(f->log)) (void)snprintf(f->log + at, sizeof(f->log) - at, "%s%s", at > 0u ? " " : "", text);
}

static bool ad_said_(AdFx *f, const char *want)
{
    const bool same = strcmp(f->log, want) == 0;
    if (!same) printf("  '%s', not '%s'\n", f->log, want);
    f->log[0] = '\0';
    return same;
}

static const char *ad_action_(LnvDragAction action)
{
    return action == LNV_DRAG_ACTION_MOVE ? "move" : (action == LNV_DRAG_ACTION_COPY ? "copy" : (action == 0u ? "none" : "?"));
}

static int ad_window_of_(const AdFx *f, const LnvUi *ui) { return ui == f->ui[1] ? 1 : 0; }

static LnvResult ad_provide_(void *user, const char *type, LnvStrBuf *out)
{
    AdFx *f = (AdFx *)user;
    f->provided++;
    return strcmp(type, "text/plain") == 0 ? lnv_strbuf_append(out, lnv_str_from_cstr("a card")) : LNV_ERR_IO;
}

static void ad_release_(void *user) { ((AdFx *)user)->released++; }

static void ad_on_prepare_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AdFx *f = (AdFx *)user;
    if (lnv_ui_start_drag(ui, ev->current, &f->desc) == LNV_OK) ad_note_(f, "start");
}

static void ad_on_over_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AdFx *f = (AdFx *)user;
    const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
    LNV_CHECK(a->external == (a->local == NULL));
    LNV_CHECK(a->external || a->local == f);
    LNV_UNUSED(ui);
    f->overs++;
    if (f->on_over != NULL) f->on_over(f);
}

static void ad_on_drop_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AdFx *f = (AdFx *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    char text[96];
    (void)snprintf(text, sizeof(text), "drop%d(%s %s%s%.*s)", ad_window_of_(f, ui), a->type, ad_action_(a->action), a->data_size > 0u ? " " : "",
                   (int)a->data_size, a->data != NULL ? (const char *)a->data : "");
    ad_note_(f, text);
    if (f->on_drop != NULL) f->on_drop(f);
}

static void ad_on_finish_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AdFx *f = (AdFx *)user;
    const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
    char text[96];
    f->let_go = a->position;
    (void)snprintf(text, sizeof(text), "finish%d(%s%s%s%s%s)", ad_window_of_(f, ui), ad_action_(a->action), a->remove_source ? " remove" : "",
                   a->cancelled ? " cancelled" : "", a->external ? " external" : "", a->outside ? " outside" : "");
    ad_note_(f, text);
}

static bool ad_frame_(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    AdFx *f = (AdFx *)user;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    const int i = fr->window == f->w[1] ? 1 : 0;
    LNV_UNUSED(app);
    memset(&att, 0, sizeof(att));
    att.texture = fr->target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(fr->cmd, &rp);
    lnv_gpu_cmd_end_render_pass(fr->cmd);
    if (fr->present_time_ns < f->last_present_ns[i]) f->backwards = true;
    f->last_present_ns[i] = fr->present_time_ns;
    f->refresh_ns = fr->refresh_interval_ns;
    f->frames[i]++;
    return false;
}

static bool ad_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(app);
    if (ev->type == LNV_EVENT_DRAG_OUT_COMPLETE) ((AdFx *)user)->own_ends++;     /* only those of the application itself */
    if (ev->type >= LNV_EVENT_DROP_BEGIN && ev->type <= LNV_EVENT_DROP_COMPLETE) ad_note_((AdFx *)user, "old");
    if (ev->type == LNV_EVENT_USER && ((AdFx *)user)->on_user != NULL) ((AdFx *)user)->on_user((AdFx *)user);
    return false;
}

static void ad_log_(void *user, const LnvLogRecord *rec)
{
    AdFx *f = (AdFx *)user;
    if (rec->level >= LNV_LOG_ERROR) f->errors++;
    if (rec->level >= lnv_log_default_sink()->min_level) lnv_log_default_sink()->write(lnv_log_default_sink()->user, rec);
}

static void ad_settle_(AdFx *f)
{
    LnvAppCounters c;
    uint64_t last;
    int i, quiet = 0;
    for (i = 0; i < 200 && quiet < 4; ++i) {
        lnv_app_counters(f->app, &c);
        last = c.frames;
        LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
        lnv_sleep_ns(3 * LNV_NS_PER_MS);
        lnv_app_counters(f->app, &c);
        quiet = c.frames == last ? quiet + 1 : 0;
    }
}

static void ad_paint_(LnvUi *ui, LnvNode n, LnvColor8 color)
{
    LnvValue fill;
    memset(&fill, 0, sizeof(fill));
    fill.type = LNV_VALUE_BRUSH;
    fill.u.brush.kind = LNV_PAINT_SOLID;
    fill.u.brush.color = color;
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &fill));
}

static LnvNode ad_panel_(AdFx *f, LnvUi *ui, float x, LnvColor8 color)
{
    LnvNode n = { 0u };
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    ad_paint_(ui, n, color);
    if (x == 0.0f) {
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DRAG_PREPARE, 0u, ad_on_prepare_, f, NULL));
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DRAG_FINISH, 0u, ad_on_finish_, f, NULL));
    } else {
        LNV_CHECK_OK(lnv_node_set_string(ui, n, LNV_PROP_DROP_TYPES, "app/card, text/plain"));
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DRAG_OVER, 0u, ad_on_over_, f, NULL));
        LNV_CHECK_OK(lnv_node_on(ui, n, LNV_UI_EVENT_DROP, 0u, ad_on_drop_, f, NULL));
    }
    return n;
}

static bool ad_window_(AdFx *f, int i)
{
    LnvWindowDesc d = lnv_window_desc_default();
    LnvNode row = { 0u };
    d.title = i == 0 ? "drag 0" : "drag 1";
    d.width = 200;
    d.height = 150;
    d.frame_mode = LNV_FRAME_ON_DEMAND;
    d.ui = true;
    LNV_CHECK_OK(lnv_window_create(f->app, &d, &f->w[i]));
    if (f->w[i] == NULL) return false;
    f->ui[i] = lnv_window_ui(f->w[i]);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui[i], LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_node_create(f->ui[i], LNV_WIDGET_ROW, &row));
    f->card[i] = ad_panel_(f, f->ui[i], 0.0f, lnv_color8(200u, 100u, 50u, 255u));
    f->box[i] = ad_panel_(f, f->ui[i], 60.0f, lnv_color8(0u, 0u, 255u, 255u));
    LNV_CHECK_OK(lnv_node_append(f->ui[i], row, f->card[i]));
    LNV_CHECK_OK(lnv_node_append(f->ui[i], row, f->box[i]));
    LNV_CHECK_OK(lnv_node_append(f->ui[i], lnv_ui_root(f->ui[i]), row));
    return true;
}

/* On a desktop that is not shown no frame is ever done, so there is never room in a swapchain. The tests say when there is. */
static bool g_ad_room_;
static LnvResult ad_wait_swapchain_(LnvGpuSwapchain *sc, int64_t timeout_ns)
{
    LNV_UNUSED(sc);
    LNV_UNUSED(timeout_ns);
    return g_ad_room_ ? LNV_OK : LNV_ERR_TIMEOUT;
}

static void ad_close_(AdFx *f)
{
    LnvAllocStats st;
    int i;
    for (i = 0; i < 2; ++i) lnv_window_destroy(f->w[i]);
    lnv_app_destroy(f->app);
    lnv_app_set_present_hooks_for_test_(NULL);
    lnv_gpu_set_acquire_wait_for_test_(1000u);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tr);
    LNV_CHECK(!f->backwards);
}

#if defined(_WIN32)
static AdFx *g_ad_;                      /* the function that stands for DoDragDrop has no user pointer */
static int32_t ad_do_drag_(void *data, void *source, uint32_t allowed, uint32_t *out_effect)
{
    AdFx *f = g_ad_;
    f->data = (IDataObject *)data;
    f->source = (IDropSource *)source;
    f->hr = DRAGDROP_S_CANCEL;
    f->effect = DROPEFFECT_NONE;
    f->drags++;
    f->may = allowed;
    f->told = DROPEFFECT_NONE;
    f->arrow = false;
    LNV_CHECK(allowed != 0u && (allowed & ~7u) == 0u);
    if (f->script != NULL) f->script(f);
    *out_effect = (uint32_t)f->effect;
    return (int32_t)f->hr;
}
#endif

#if defined(_WIN32)
/* As WindowFromPoint, which finds nothing on a desktop that is not shown; the second window lies above the first one, and a window of
 * another program above both. */
static HWND g_ad_above_;
static void *ad_window_at_(int32_t x, int32_t y)
{
    int i;
    if (g_ad_above_ != NULL) return g_ad_above_;
    for (i = 1; i >= 0; --i) {
        const HWND hwnd = g_ad_->w[i] != NULL ? (HWND)lnv_window_platform(g_ad_->w[i])->surface.window : NULL;
        RECT r;
        POINT pt;
        pt.x = x;
        pt.y = y;
        if (hwnd != NULL && GetWindowRect(hwnd, &r) && PtInRect(&r, pt)) return hwnd;
    }
    return NULL;
}

static int32_t g_ad_mouse_[2];
static bool ad_cursor_(int32_t *x, int32_t *y)
{
    *x = g_ad_mouse_[0];
    *y = g_ad_mouse_[1];
    return true;
}
static const LnvWin32DragForTest_ ad_windows_ = { ad_do_drag_, ad_window_at_, ad_cursor_ };
#endif

static bool ad_open_(AdFx *f, LnvAppDragDropFlags flags)
{
    static const char *const types[] = { "text/plain" };
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvAppPresentHooksForTest_ hooks;
    const char *optional = getenv("LNV_TEST_PLATFORM_OPTIONAL");
    LnvResult r;
    memset(f, 0, sizeof(*f));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&f->tr, NULL));
    f->sink = lnv_log_sink_init();
    f->sink.write = ad_log_;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    cd.allocator = &f->tr.iface;
    cd.log = &f->sink;
    LNV_CHECK_OK(lnv_context_create(&cd, &f->ctx));
#if defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_DEBUG;     /* Metal has no software device (RFC-0006) */
#else
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    ad.app_name = "Lunivect drag tests";
    ad.gpu = &gd;
    ad.callbacks.user = f;
    ad.callbacks.event = ad_event_;
    ad.callbacks.frame = ad_frame_;
    r = lnv_app_create(f->ctx, &ad, &f->app);
    if (r != LNV_OK) {
        if (r == LNV_ERR_UNSUPPORTED && optional != NULL && optional[0] == '1') printf("  SKIP: %s\n", lnv_context_last_error(f->ctx));
        else LNV_CHECK_OK(r);
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_destroy(&f->tr);
        return false;
    }
    f->plat = lnv_app_platform(f->app);
    g_ad_room_ = true;
    memset(&hooks, 0, sizeof(hooks));
    hooks.wait_swapchain = ad_wait_swapchain_;
    lnv_app_set_present_hooks_for_test_(&hooks);
    lnv_gpu_set_acquire_wait_for_test_(0u);
    if (!ad_window_(f, 0)) return false;
    LNV_CHECK_OK(lnv_app_enable_drag_drop(f->app, flags));       /* for the window that is there, and for the next one */
    if (!ad_window_(f, 1)) return false;
    f->offer = lnv_data_offer_default();
    f->offer.types = types;
    f->offer.type_count = 1u;
    f->offer.provide = ad_provide_;
    f->offer.release = ad_release_;
    f->offer.user = f;
    f->desc = lnv_ui_drag_desc_default();
    f->desc.local_type = "app/card";
    f->desc.local = f;
    f->desc.offer = &f->offer;
#if defined(_WIN32)
    g_ad_ = f;
    f->plat->win32_drag_for_test = &ad_windows_;
    g_ad_mouse_[0] = g_ad_mouse_[1] = -4000;                     /* over nothing */
#endif
    {
        LnvPlatformCapsEx caps_ex = lnv_platform_caps_ex_default();
        if (lnv_platform_caps_ex(f->plat, &caps_ex) == LNV_OK && caps_ex.window_position) {
            /* What another window covers gets nothing. */
            LNV_CHECK_OK(lnv_platform_window_set_position(lnv_window_platform(f->w[0]), 40, 60));
            LNV_CHECK_OK(lnv_platform_window_set_position(lnv_window_platform(f->w[1]), 600, 60));
        }
    }
    ad_settle_(f);
    f->errors = 0u;
    return true;
}

static void ad_pointer_(AdFx *f, int window, LnvEventType type, LnvPointerType kind, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.window_id = lnv_window_id(f->w[window]);
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.pointer.pointer_type = kind;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}

/* The card of the first window is held, and is still inside of it. */
static void ad_lift_(AdFx *f)
{
    ad_pointer_(f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 20.0f, 10.0f);
    LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
    ad_pointer_(f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 30.0f, 20.0f);
    ad_settle_(f);
}

static void ad_leave_(AdFx *f)
{
    ad_pointer_(f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 400.0f, 20.0f);
    LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
}

/* The content is let go of while its window is taken apart. The application must not destroy the app in there. */
static void ad_release_and_destroy_(void *user)
{
    AdFx *f = (AdFx *)user;
    f->released++;
    lnv_app_destroy(f->app);
}

static void test_ad_app_destroyed_in_release(void)
{
    AdFx f;
    LnvWindow *w;
    if (!ad_open_(&f, 0u)) return;
    f.offer.release = ad_release_and_destroy_;
    f.desc.flags = LNV_UI_DRAG_STAY_INSIDE;
    ad_lift_(&f);
    w = f.w[0];
    f.w[0] = NULL;
    lnv_window_destroy(w);
    LNV_CHECK(f.released == 1u && f.errors == 1u);               /* it says that it does not do that */
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    f.log[0] = '\0';
    ad_close_(&f);
}

/* A drag that stays, or that nobody can take further: it goes on inside, silently, and ends there. */
static void test_ad_stays_inside(void)
{
    AdFx f;
    int way;
    if (!ad_open_(&f, 0u)) return;
    for (way = 0; way < 2; ++way) {
        if (way == 1) f.desc.flags = LNV_UI_DRAG_STAY_INSIDE;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
        if (way == 0) continue;                                  /* there somebody can: the other tests */
#endif
        ad_lift_(&f);
        ad_leave_(&f);
        ad_settle_(&f);
        LNV_CHECK(ad_said_(&f, "start"));
        ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 90.0f, 20.0f);
        ad_settle_(&f);
        ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 90.0f, 20.0f);
        ad_settle_(&f);
        LNV_CHECK(ad_said_(&f, "drop0(app/card move) finish0(move remove)"));
#if defined(__APPLE__)
        if (way == 0) f.errors = 0u;                             /* the system refuses, because no button is pressed: it stays, too */
#endif
        LNV_CHECK(f.drags == 0u && f.errors == 0u && f.released == 1u);
        f.released = 0u;
    }
    ad_close_(&f);
}

#if defined(_WIN32)

/* Whatever comes after the drag. */
static void ad_let_go_(AdFx *f)
{
    if (f->w[0] != NULL) ad_pointer_(f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 400.0f, 20.0f);
    ad_settle_(f);
}

/* ==== What Windows does ======================================================================= */

static POINTL ad_screen_(const AdFx *f, int window, float x, float y)
{
    LnvPlatformWindow *pw = lnv_window_platform(f->w[window]);
    const float scale = lnv_platform_window_content_scale(pw);
    POINT pt;
    POINTL out;
    pt.x = (LONG)(x * scale);
    pt.y = (LONG)(y * scale);
    LNV_CHECK(ClientToScreen((HWND)pw->surface.window, &pt));
    out.x = pt.x;
    out.y = pt.y;
    return out;
}

/* IsWindowVisible says no for every window on a desktop that is not shown. */
static bool ad_shown_(HWND hwnd) { return (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_VISIBLE) != 0; }

static IDropTarget *ad_target_(const AdFx *f, int window)
{
    IDropTarget *t = (IDropTarget *)lnv_win32_drop_target_for_test_(lnv_window_platform(f->w[window]));
    LNV_CHECK(t != NULL);
    return t;
}

/* A window has answered, and Windows asks for the cursor. What really happens to the content: that can be a move that Windows does not know
 * of, because it would let other programs do it as well. Then there is an arrow, not the sign for a copy. */
static DWORD ad_shows_(AdFx *f, DWORD told)
{
    HRESULT hr;
    LNV_CHECK((told & f->may) == told);                          /* else Windows takes it for a refusal */
    f->told = told;
    (void)SetCursor(LoadCursor(NULL, IDC_CROSS));
    hr = IDropSource_GiveFeedback(f->source, told);
    f->arrow = hr == S_OK;
    if (!f->arrow) {
        LNV_CHECK(hr == DRAGDROP_S_USEDEFAULTCURSORS);
        return told;
    }
    LNV_CHECK(GetCursor() == LoadCursor(NULL, IDC_ARROW));
    LNV_CHECK(told != DROPEFFECT_NONE && (f->may & DROPEFFECT_MOVE) == 0u);
    return DROPEFFECT_MOVE;
}

/* What Windows hears of a move in one of our windows. */
static DWORD ad_moved_(const AdFx *f) { return (f->may & DROPEFFECT_MOVE) != 0u ? DROPEFFECT_MOVE : DROPEFFECT_COPY; }

static void ad_away_(AdFx *f, IDropTarget *t)
{
    const HRESULT hr = IDropTarget_DragLeave(t);
    LNV_CHECK(hr == S_OK);
    LNV_CHECK(ad_shows_(f, DROPEFFECT_NONE) == DROPEFFECT_NONE);
    /* Over another program, which copies. */
    LNV_CHECK(IDropSource_GiveFeedback(f->source, DROPEFFECT_COPY) == DRAGDROP_S_USEDEFAULTCURSORS);
}

/* The mouse rests for `ms` with the button down, and Windows asks again and again. S_OK, or what the source wants. */
static HRESULT ad_rest_(AdFx *f, int ms)
{
    const int64_t until = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    HRESULT hr;
    do {
        hr = IDropSource_QueryContinueDrag(f->source, FALSE, MK_LBUTTON);
        LNV_CHECK(IDropSource_GiveFeedback(f->source, f->told) == (f->arrow ? S_OK : DRAGDROP_S_USEDEFAULTCURSORS));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    } while (hr == S_OK && lnv_time_now_ns() < until);
    return hr;
}

/* Over the box of a window. What the cursor says. */
static DWORD ad_enter_(AdFx *f, int window, DWORD keys)
{
    DWORD effect = f->may;
    LNV_CHECK(IDropTarget_DragEnter(ad_target_(f, window), f->data, keys | MK_LBUTTON, ad_screen_(f, window, 90.0f, 20.0f), &effect) == S_OK);
    return ad_shows_(f, effect);
}

static DWORD ad_over_(AdFx *f, int window, DWORD keys)
{
    DWORD effect = f->may;
    LNV_CHECK(IDropTarget_DragOver(ad_target_(f, window), keys | MK_LBUTTON, ad_screen_(f, window, 91.0f, 21.0f), &effect) == S_OK);
    return ad_shows_(f, effect);
}

static void ad_drop_(AdFx *f, int window, DWORD keys)
{
    IDropTarget *t = ad_target_(f, window);
    const POINTL pt = ad_screen_(f, window, 90.0f, 20.0f);
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, FALSE, 0u) == DRAGDROP_S_DROP);
    f->effect = f->may;
    LNV_CHECK(IDropTarget_Drop(t, f->data, keys, pt, &f->effect) == S_OK);
    f->hr = DRAGDROP_S_DROP;
}

static HRESULT ad_ask_(AdFx *f, UINT id)
{
    FORMATETC fmt;
    STGMEDIUM m;
    HRESULT hr;
    memset(&fmt, 0, sizeof(fmt));
    memset(&m, 0, sizeof(m));
    fmt.cfFormat = (CLIPFORMAT)id;
    fmt.dwAspect = (DWORD)DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = (DWORD)TYMED_HGLOBAL;
    hr = IDataObject_GetData(f->data, &fmt, &m);
    if (hr == S_OK) ReleaseStgMedium(&m);
    return hr;
}

/* ==== The other window, and home ============================================================== */

static void ad_script_other_(AdFx *f)
{
    const uint32_t before[2] = { f->frames[0], f->frames[1] };
    const uint32_t overs = f->overs;
    LnvAppCounters c0, c1;
    int64_t since;
    LNV_CHECK(ad_rest_(f, 40) == S_OK);
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);
    LNV_CHECK(f->overs > overs);
    lnv_app_counters(f->app, &c0);
    since = lnv_time_now_ns();
    LNV_CHECK(ad_rest_(f, 200) == S_OK);
    since = lnv_time_now_ns() - since;
    lnv_app_counters(f->app, &c1);
    /* Windows calls back far more often than there are frames to show. */
    LNV_CHECK(f->refresh_ns > 0 && c1.frames - c0.frames <= 2u * (uint64_t)(since * 10 / (f->refresh_ns * 9) + 2));
    LNV_CHECK(f->frames[0] > before[0]);                         /* the preview has left the first one */
    LNV_CHECK(f->frames[1] > before[1]);                         /* and the box in the second one is marked */
    LNV_CHECK(c1.live_resize_frames == c0.live_resize_frames);
    LNV_CHECK(ad_over_(f, 1, MK_CONTROL) == (DWORD)((f->desc.allowed & LNV_DRAG_ACTION_COPY) != 0u ? DROPEFFECT_COPY : DROPEFFECT_MOVE));
    LNV_CHECK(ad_over_(f, 1, 0u) == DROPEFFECT_MOVE);
    ad_drop_(f, 1, 0u);
    LNV_CHECK(f->effect == ad_moved_(f));
}

static void ad_script_home_(AdFx *f)
{
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);
    ad_away_(f, ad_target_(f, 1));
    LNV_CHECK(ad_enter_(f, 0, MK_CONTROL) == DROPEFFECT_COPY);
    LNV_CHECK(ad_rest_(f, 60) == S_OK);
    ad_drop_(f, 0, MK_CONTROL);
    LNV_CHECK(f->effect == DROPEFFECT_COPY);
}

static void ad_script_nowhere_(AdFx *f)
{
    DWORD effect = f->may;
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);
    ad_away_(f, ad_target_(f, 1));
    /* Where no control wants it. The events of before are not for that: it is our own. */
    LNV_CHECK(IDropTarget_DragEnter(ad_target_(f, 1), f->data, MK_LBUTTON, ad_screen_(f, 1, 10.0f, 100.0f), &effect) == S_OK);
    LNV_CHECK_EQ_U64(effect, DROPEFFECT_NONE);
    ad_away_(f, ad_target_(f, 1));
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, FALSE, 0u) == DRAGDROP_S_DROP);
    f->hr = DRAGDROP_S_DROP;                                     /* nobody has set an effect */
}

static void ad_script_escape_(AdFx *f)
{
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
}

static void ad_script_word_(AdFx *f)
{
    FORMATETC fmt;
    STGMEDIUM m;
    memset(&fmt, 0, sizeof(fmt));
    memset(&m, 0, sizeof(m));
    fmt.cfFormat = CF_UNICODETEXT;
    fmt.dwAspect = (DWORD)DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = (DWORD)TYMED_HGLOBAL;
    LNV_CHECK(IDataObject_GetData(f->data, &fmt, &m) == S_OK);
    if (m.hGlobal != NULL) {
        const WCHAR *text = (const WCHAR *)GlobalLock(m.hGlobal);
        LNV_CHECK(text != NULL && wcscmp(text, L"a card") == 0);
        GlobalUnlock(m.hGlobal);
        ReleaseStgMedium(&m);
    }
    f->hr = DRAGDROP_S_DROP;
    f->effect = DROPEFFECT_COPY;
}

/* The end of another drag, which the application has begun itself, comes out of the queue just before that of this one. */
static void ad_script_foreign_(AdFx *f)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_DRAG_OUT_COMPLETE;
    ev.u.drag_out.drag_id = f->plat->active_drag_id;             /* only Windows says when this one is over */
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
    LNV_CHECK(f->plat->active_drag_payload != NULL && f->plat->active_drag_id != 0u && f->released == 5u);
    ad_script_other_(f);                                         /* whatever is queued before is handled while the drag runs */
    ev.u.drag_out.drag_id = UINT64_C(0xF00);
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}

/* A program that moves what it takes if it may, as an editor does with text, and copies it otherwise. */
static void ad_script_mover_(AdFx *f)
{
    LNV_CHECK(IDropSource_GiveFeedback(f->source, ad_moved_(f)) == DRAGDROP_S_USEDEFAULTCURSORS);
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, FALSE, 0u) == DRAGDROP_S_DROP);
    f->hr = DRAGDROP_S_DROP;
    if (ad_ask_(f, CF_UNICODETEXT) == S_OK) f->effect = ad_moved_(f);
}

static void ad_script_there_and_mover_(AdFx *f)
{
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);
    LNV_CHECK(ad_rest_(f, 20) == S_OK);
    ad_away_(f, ad_target_(f, 1));
    LNV_CHECK(ad_enter_(f, 0, 0u) == DROPEFFECT_MOVE);
    ad_away_(f, ad_target_(f, 0));
    ad_script_mover_(f);
}

/* It says so by itself, as Windows does while another program drags; the next time it goes on with this one. */
static void (*g_ad_after_)(AdFx *f);
static void ad_script_busy_once_(AdFx *f)
{
    f->script = g_ad_after_;
    f->hr = E_FAIL;
}

/* Other programs take nothing away unless the application has said that they may; its own windows do, in any case. */
static void test_ad_move_out(void)
{
    static const struct {
        void (*script)(AdFx *f);
        const char *said[2][2];                                  /* only MOVE is allowed or not; the flag */
    } ways[] = {
        { ad_script_mover_, { { "start finish0(copy external)", "start finish0(move remove external)" },
                              { "start finish0(none outside)", "start finish0(move remove external)" } } },
        { ad_script_there_and_mover_, { { "start finish0(copy external)", "start finish0(move remove external)" },
                                        { "start finish0(none outside)", "start finish0(move remove external)" } } },
        { ad_script_other_, { { "start drop1(app/card move) finish0(move remove)", "start drop1(app/card move) finish0(move remove)" },
                              { "start drop1(app/card move) finish0(move remove)", "start drop1(app/card move) finish0(move remove)" } } },
    };
    AdFx f;
    uint32_t i, drags = 0u;
    int only, flag, busy;
    if (!ad_open_(&f, 0u)) return;
    for (i = 0u; i < 3u * 8u; ++i) {                             /* the ways change first: one drag must not leave anything to the next one */
        const uint32_t way = i % 3u;
        only = (int)(i / 3u & 1u);
        flag = (int)(i / 6u & 1u);
        busy = (int)(i / 12u & 1u);
        f.desc.allowed = only != 0 ? LNV_DRAG_ACTION_MOVE : LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
        f.desc.flags = flag != 0 ? LNV_UI_DRAG_MOVE_OUT : 0u;
        g_ad_after_ = ways[way].script;
        f.script = busy != 0 ? ad_script_busy_once_ : g_ad_after_;
        drags = f.drags;
        ad_lift_(&f);
        ad_leave_(&f);
        if (busy != 0) {                                         /* half a second later it is tried again */
            const int64_t until = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;
            while (f.drags < drags + 2u && lnv_time_now_ns() < until) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5 * LNV_NS_PER_MS);
            }
        }
        LNV_CHECK_EQ_U64(f.drags, drags + (busy != 0 ? 2u : 1u));
        LNV_CHECK_EQ_U64(f.may, flag == 0 ? DROPEFFECT_COPY : (only != 0 ? DROPEFFECT_MOVE : DROPEFFECT_COPY | DROPEFFECT_MOVE));
        ad_let_go_(&f);
        if (!ad_said_(&f, ways[way].said[only][flag])) {
            LNV_CHECK(false);
            printf("  way %u, only %d, flag %d, busy %d\n", (unsigned)way, only, flag, busy);
        }
        LNV_CHECK(f.released == i + 1u && f.errors == 0u && f.own_ends == 0u);
    }
    /* A finger stays inside, where nothing is different. */
    f.desc.allowed = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    drags = f.drags;
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, 20.0f, 10.0f);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    lnv_sleep_ns(700 * LNV_NS_PER_MS);
    ad_settle_(&f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_TOUCH, 400.0f, 20.0f);
    ad_settle_(&f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_TOUCH, 90.0f, 20.0f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, 90.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, "start drop0(app/card move) finish0(move remove)"));
    LNV_CHECK(f.drags == drags && f.errors == 0u);
    ad_close_(&f);
}

static void test_ad_out(void)
{
    static const struct {
        void (*script)(AdFx *f);
        const char *said;
    } ways[] = {
        { ad_script_other_, "start drop1(app/card move) finish0(move remove)" },
        { ad_script_home_, "start drop0(app/card copy) finish0(copy)" },
        { ad_script_nowhere_, "start finish0(none outside)" },
        { ad_script_escape_, "start finish0(none cancelled)" },
        { ad_script_word_, "start finish0(copy external)" },
    };
    AdFx f;
    uint32_t i;
    if (!ad_open_(&f, LNV_APP_DRAG_DROP_OLD_EVENTS)) return;
    f.desc.flags = LNV_UI_DRAG_MOVE_OUT;                         /* Windows hears what happens; else see move_out */
    for (i = 0u; i < 5u; ++i) {
        f.script = ways[i].script;
        ad_lift_(&f);
        ad_leave_(&f);
        LNV_CHECK_EQ_U64(f.drags, i + 1u);
        ad_let_go_(&f);
        if (!ad_said_(&f, ways[i].said)) printf("  in way %u\n", (unsigned)i);
        LNV_CHECK_EQ_U64(f.released, i + 1u);
        LNV_CHECK_EQ_U64(f.provided, i < 4u ? 0u : 1u);          /* our own windows do not need it */
        LNV_CHECK(f.own_ends == 0u && f.errors == 0u);
    }
    f.script = ad_script_foreign_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start drop1(app/card move) finish0(move remove)"));
    LNV_CHECK(f.own_ends == 1u && f.released == 6u && f.errors == 0u);    /* the application hears of it, the control does not */
    /* A control works as before. */
    f.script = NULL;
    ad_lift_(&f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 90.0f, 20.0f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 90.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, "start drop0(app/card move) finish0(move remove)"));
    LNV_CHECK_EQ_U64(f.drags, 6u);
    ad_close_(&f);
}

/* ==== No room in the swapchains ================================================================ */

/* The screen is locked, or the window is on another desktop. Windows waits for each answer: a frame must not take a second then. */
static void ad_script_no_room_(AdFx *f)
{
    uint32_t before[2];
    LNV_CHECK(ad_rest_(f, 60) == S_OK);
    g_ad_room_ = false;
    before[0] = f->frames[0];
    before[1] = f->frames[1];
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);           /* the box is to be marked */
    LNV_CHECK(ad_rest_(f, 300) == S_OK);
    LNV_CHECK(f->frames[0] == before[0] && f->frames[1] == before[1]);
    g_ad_room_ = true;
    LNV_CHECK(ad_rest_(f, 60) == S_OK);
    LNV_CHECK(f->frames[1] > before[1]);
    ad_drop_(f, 1, 0u);
}

static void test_ad_no_room(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_no_room_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start drop1(app/card move) finish0(move remove)"));
    LNV_CHECK_EQ_U64(f.errors, 0u);
    ad_close_(&f);
}

/* ==== Another program is dragging something ==================================================== */

static void ad_script_busy_(AdFx *f) { f->hr = E_FAIL; }        /* Windows says so without a question to anybody */

static void test_ad_busy(void)
{
    AdFx f;
    int64_t since;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_busy_;
    ad_lift_(&f);
    since = lnv_time_now_ns();
    ad_leave_(&f);
    LNV_CHECK_EQ_U64(f.drags, 1u);
    f.script = ad_script_word_;                                  /* the other program is done */
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 410.0f, 20.0f);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    if (lnv_time_now_ns() - since < 500 * LNV_NS_PER_MS) LNV_CHECK_EQ_U64(f.drags, 1u);
    /* The mouse rests outside, and after half a second it is tried again. */
    while (f.drags < 2u && lnv_time_now_ns() - since < 10000 * LNV_NS_PER_MS) {
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    LNV_CHECK(lnv_time_now_ns() - since >= 500 * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(f.drags, 2u);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(copy external)"));
    LNV_CHECK(f.released == 1u && f.errors == 0u && f.own_ends == 0u);

    /* Or it is dropped inside, because the user has given up. */
    f.script = ad_script_busy_;
    ad_lift_(&f);
    ad_leave_(&f);
    LNV_CHECK_EQ_U64(f.drags, 3u);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 90.0f, 20.0f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 90.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, "start drop0(app/card move) finish0(move remove)"));
    LNV_CHECK(f.released == 2u && f.errors == 0u);
    ad_close_(&f);
}

/* ==== Where it was let go ======================================================================= */

static void ad_script_tear_off_(AdFx *f)
{
    LNV_CHECK(ad_rest_(f, 20) == S_OK);
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, FALSE, 0u) == DRAGDROP_S_DROP);
    f->hr = DRAGDROP_S_DROP;
}

static void test_ad_let_go(void)
{
    AdFx f;
    POINTL pt;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_tear_off_;
    /* On the desktop, below the first window: a panel would become a window there. */
    pt = ad_screen_(&f, 0, 30.0f, 400.0f);
    g_ad_mouse_[0] = pt.x;
    g_ad_mouse_[1] = pt.y;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none outside)"));
    LNV_CHECK(fabsf(f.let_go.x - 30.0f) <= 1.0f && fabsf(f.let_go.y - 400.0f) <= 1.0f);
    /* Over the second window, on nothing that takes it. */
    pt = ad_screen_(&f, 1, 10.0f, 100.0f);
    g_ad_mouse_[0] = pt.x;
    g_ad_mouse_[1] = pt.y;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none)"));
    LNV_CHECK(f.let_go.x > 200.0f);
    ad_close_(&f);
}

/* ==== Files that are made late ================================================================== */

static uint32_t g_ad_made_;
static LnvResult ad_make_files_(void *user)
{
    AdFx *f = (AdFx *)user;
    g_ad_made_++;
    LNV_CHECK_EQ_INT(lnv_node_set_bool(f->ui[0], f->card[0], LNV_PROP_ENABLED, false), LNV_ERR_PRECONDITION);
    return LNV_OK;
}
static LnvResult ad_provide_files_(void *user, const char *type, LnvStrBuf *out)
{
    ((AdFx *)user)->provided++;
    LNV_CHECK(strcmp(type, "text/uri-list") == 0);
    return lnv_strbuf_append_cstr(out, "file:///C:/late.txt");
}

static void ad_script_explorer_(AdFx *f)
{
    int i;
    for (i = 0; i < 4; ++i) LNV_CHECK(ad_ask_(f, CF_HDROP) == S_OK);
    LNV_CHECK(IDropSource_GiveFeedback(f->source, DROPEFFECT_COPY) == DRAGDROP_S_USEDEFAULTCURSORS);
    LNV_CHECK_EQ_U64(g_ad_made_, 0u);
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, FALSE, 0u) == DRAGDROP_S_DROP);
    LNV_CHECK_EQ_U64(g_ad_made_, 1u);
    for (i = 0; i < 7; ++i) LNV_CHECK(ad_ask_(f, CF_HDROP) == S_OK);
    f->hr = DRAGDROP_S_DROP;
    f->effect = DROPEFFECT_COPY;
}

/* Explorer has asked for the names, and then it is dropped into our other window. */
static void ad_script_explorer_and_back_(AdFx *f)
{
    LNV_CHECK(ad_ask_(f, CF_HDROP) == S_OK);
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);
    ad_drop_(f, 1, 0u);
}

static void test_ad_files_made_late(void)
{
    static const char *const types[] = { "text/uri-list" };
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    g_ad_made_ = 0u;
    f.offer.types = types;
    f.offer.provide = ad_provide_files_;
    f.offer.make_files = ad_make_files_;
    f.script = ad_script_explorer_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(copy external)"));
    LNV_CHECK(f.provided == 1u && g_ad_made_ == 1u && f.released == 1u);
    LNV_CHECK_EQ_U64(f.errors, 1u);                              /* what make_files has tried */
    /* The box takes the card, and nobody needs the files. */
    f.script = ad_script_explorer_and_back_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start drop1(app/card move) finish0(move remove)"));
    LNV_CHECK(f.provided == 2u && g_ad_made_ == 1u && f.released == 2u && f.errors == 1u);
    ad_close_(&f);
}

/* Our other window is closed while the drag is over it. It is gone for the user, who lets go over Explorer then. */
static void ad_close_target_(AdFx *f);
static void ad_script_closed_and_explorer_(AdFx *f)
{
    IDropTarget *t = ad_target_(f, 1);
    const HWND hwnd = (HWND)lnv_window_platform(f->w[1])->surface.window;
    IDropTarget_AddRef(t);
    LNV_CHECK(ad_ask_(f, CF_HDROP) == S_OK);
    LNV_CHECK(ad_shown_(hwnd));
    (void)ad_enter_(f, 1, 0u);
    LNV_CHECK(IsWindow(hwnd) && !ad_shown_(hwnd));         /* it only goes when the drag is over */
    LNV_CHECK(ad_rest_(f, 40) == S_OK);
    ad_away_(f, t);
    IDropTarget_Release(t);
    ad_script_explorer_(f);
}

static void test_ad_files_after_a_closed_window(void)
{
    static const char *const types[] = { "text/uri-list" };
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    g_ad_made_ = 0u;
    f.offer.types = types;
    f.offer.provide = ad_provide_files_;
    f.offer.make_files = ad_make_files_;
    f.on_over = ad_close_target_;
    f.script = ad_script_closed_and_explorer_;
    ad_lift_(&f);
    ad_leave_(&f);
    f.w[1] = NULL;
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(copy external)"));
    LNV_CHECK(f.provided == 1u && g_ad_made_ == 1u && f.released == 1u);
    ad_close_(&f);
}

/* Windows wants a mouse for it: with a finger the drag stays inside, and nothing is written to the log. */
static void test_ad_finger(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, 20.0f, 10.0f);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    lnv_sleep_ns(700 * LNV_NS_PER_MS);
    ad_settle_(&f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_TOUCH, 400.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, "start"));
    LNV_CHECK(f.drags == 0u && f.errors == 0u);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_TOUCH, 90.0f, 20.0f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, 90.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, "drop0(app/card move) finish0(move remove)"));
    ad_close_(&f);
}

/* ==== The windows go =========================================================================== */

static void ad_close_source_(AdFx *f)
{
    f->on_over = NULL;
    f->on_drop = NULL;
    lnv_window_destroy(f->w[0]);
    f->w[0] = NULL;
}

static void ad_close_target_(AdFx *f)
{
    f->on_over = NULL;
    f->on_drop = NULL;
    lnv_window_destroy(f->w[1]);
}

static void ad_script_until_told_(AdFx *f)
{
    (void)ad_enter_(f, 1, 0u);
    f->hr = ad_rest_(f, 100);                                    /* at once: the user must not have to let go first */
    LNV_CHECK(f->hr == DRAGDROP_S_CANCEL);
}

static void ad_script_drop_(AdFx *f)
{
    (void)ad_enter_(f, 1, 0u);
    ad_drop_(f, 1, 0u);
}

static void ad_script_over_and_away_(AdFx *f)
{
    LNV_CHECK(ad_enter_(f, 1, 0u) != DROPEFFECT_COPY);
    LNV_CHECK(ad_rest_(f, 40) == S_OK);
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, FALSE, 0u) == DRAGDROP_S_DROP);
    f->hr = DRAGDROP_S_DROP;
}

static void ad_script_close_source_(AdFx *f)
{
    ad_close_source_(f);
    f->hr = ad_rest_(f, 100);
}

static void test_ad_app_destroyed_in_release_outside(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    f.offer.release = ad_release_and_destroy_;
    f.script = ad_script_close_source_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_settle_(&f);
    LNV_CHECK(f.drags == 1u && f.released == 1u && f.errors == 1u);
    f.log[0] = '\0';
    ad_close_(&f);
}

static void test_ad_windows_go(void)
{
    AdFx f;
    /* The source goes while the drag is over the other window: that cancels it. */
    if (!ad_open_(&f, 0u)) return;
    f.on_over = ad_close_source_;
    f.script = ad_script_until_told_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none cancelled)"));
    LNV_CHECK(f.released == 1u && f.errors == 0u && f.own_ends == 0u);
    ad_close_(&f);

    /* It goes in onDrop: the target has the content, so nothing is cancelled. */
    if (!ad_open_(&f, 0u)) return;
    f.on_drop = ad_close_source_;
    f.script = ad_script_drop_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start drop1(app/card move) finish0(move remove)"));
    LNV_CHECK(f.released == 1u && f.errors == 0u && f.own_ends == 0u);
    ad_close_(&f);

    /* It goes while the drag is still inside, and its picture has been drawn. */
    if (!ad_open_(&f, 0u)) return;
    ad_lift_(&f);
    lnv_window_destroy(f.w[0]);
    f.w[0] = NULL;
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none cancelled)"));
    LNV_CHECK(f.drags == 0u && f.released == 1u && f.errors == 0u);
    ad_close_(&f);

    /* The target goes. */
    if (!ad_open_(&f, 0u)) return;
    f.on_over = ad_close_target_;
    f.script = ad_script_over_and_away_;
    ad_lift_(&f);
    ad_leave_(&f);
    f.w[1] = NULL;
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none outside)"));
    LNV_CHECK(f.released == 1u && f.errors == 0u);
    ad_close_(&f);

    if (!ad_open_(&f, 0u)) return;
    f.on_drop = ad_close_target_;
    f.script = ad_script_drop_;
    ad_lift_(&f);
    ad_leave_(&f);
    f.w[1] = NULL;
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start drop1(app/card move) finish0(move remove)"));
    LNV_CHECK(f.released == 1u && f.errors == 0u);
    ad_close_(&f);
}

/* lnv_app_run cannot return before the drag is over. */
static void ad_quit_(AdFx *f)
{
    f->on_over = NULL;
    lnv_app_quit(f->app);
}

static void test_ad_quit(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    f.on_over = ad_quit_;
    f.script = ad_script_until_told_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none cancelled)"));
    LNV_CHECK(f.drags == 1u && f.released == 1u && f.errors == 0u);
    ad_close_(&f);
}

/* The control that the drag comes from is destroyed while the drag is over the other window. */
static void ad_destroy_card_(AdFx *f)
{
    f->on_over = NULL;
    lnv_node_destroy(f->ui[0], f->card[0]);
}

static void test_ad_source_node_goes(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    f.on_over = ad_destroy_card_;
    f.script = ad_script_until_told_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none cancelled)"));
    LNV_CHECK(f.released == 1u && f.errors == 0u && f.own_ends == 0u);
    ad_close_(&f);
}

/* ==== The picture ============================================================================== */

static uint32_t g_ad_pictures_;
static int g_ad_middle_[4];
static void ad_middle_(int r, int g, int b, int a)
{
    g_ad_middle_[0] = r;
    g_ad_middle_[1] = g;
    g_ad_middle_[2] = b;
    g_ad_middle_[3] = a;
}
static void ad_script_picture_(AdFx *f)
{
    const LnvDragPayload_ *p = f->plat->active_drag_payload;
    const float scale = lnv_platform_window_content_scale(lnv_window_platform(f->w[0]));
    const uint32_t want_w = (uint32_t)ceilf(60.0f * scale), want_h = (uint32_t)ceilf(40.0f * scale);
    if (p == NULL || p->preview_rgba8 == NULL) return;
    g_ad_pictures_++;
    LNV_CHECK_EQ_U64(p->preview_w, want_w);
    LNV_CHECK_EQ_U64(p->preview_h, want_h);
    LNV_CHECK(p->preview_hotspot_x_dip == 20 && p->preview_hotspot_y_dip == 10);  /* where the card was pressed */
    if (p->preview_w == want_w && p->preview_h == want_h) {
        const uint8_t *px = p->preview_rgba8 + ((size_t)(want_h / 2u) * want_w + want_w / 2u) * 4u;
        bool same = true;
        int c;
        for (c = 0; c < 4; ++c) same = same && abs((int)px[c] - g_ad_middle_[c]) <= 3;
        LNV_CHECK(same);
        if (!same) printf("  the middle is %d %d %d %d\n", px[0], px[1], px[2], px[3]);
    }
}

static void test_ad_picture(void)
{
    AdFx f;
    int64_t since;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_picture_;
    g_ad_pictures_ = 0u;
    ad_middle_(200, 100, 50, 255);
    ad_lift_(&f);
    LNV_CHECK_OK(lnv_gpu_wait_idle(lnv_app_device(f.app)));
    ad_leave_(&f);
    LNV_CHECK(f.drags == 1u && g_ad_pictures_ == 1u);
    ad_let_go_(&f);

    /* Out of the window at once: nobody waits for the picture. */
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 20.0f, 10.0f);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    ad_leave_(&f);
    LNV_CHECK(f.drags == 2u && g_ad_pictures_ == 1u);
    ad_let_go_(&f);

    /* The device is lost when the picture has been drawn: it is drawn again. A control that has been made for it is all there is to see. */
    f.desc.preview = ad_panel_(&f, f.ui[0], 60.0f, lnv_color8(200u, 100u, 50u, 128u));
    ad_middle_(200, 100, 50, 128);
    ad_lift_(&f);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(lnv_app_device(f.app)));
    ad_settle_(&f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 31.0f, 21.0f);
    ad_settle_(&f);
    LNV_CHECK_OK(lnv_gpu_wait_idle(lnv_app_device(f.app)));
    ad_leave_(&f);
    LNV_CHECK(f.drags == 3u && g_ad_pictures_ == 2u);
    ad_let_go_(&f);

    /* It is drawn once, not with every frame. And it is still there after half a second in which another program drags something. */
    lnv_node_destroy(f.ui[0], f.desc.preview);
    f.desc.preview.id = 0u;
    ad_middle_(200, 100, 50, 255);
    ad_lift_(&f);
    ad_paint_(f.ui[0], f.card[0], lnv_color8(0u, 200u, 0u, 255u));
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 31.0f, 21.0f);
    ad_settle_(&f);
    LNV_CHECK_OK(lnv_gpu_wait_idle(lnv_app_device(f.app)));
    f.script = ad_script_busy_;
    ad_leave_(&f);
    LNV_CHECK(f.drags == 4u && g_ad_pictures_ == 2u);
    f.script = ad_script_picture_;
    since = lnv_time_now_ns();
    while (f.drags < 5u && lnv_time_now_ns() - since < 10000 * LNV_NS_PER_MS) {
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    LNV_CHECK(f.drags == 5u && g_ad_pictures_ == 3u);
    ad_let_go_(&f);

    /* None is wanted. */
    f.desc.preview.id = 0u;
    f.desc.flags = LNV_UI_DRAG_NO_PREVIEW;
    ad_lift_(&f);
    LNV_CHECK_OK(lnv_gpu_wait_idle(lnv_app_device(f.app)));
    ad_leave_(&f);
    LNV_CHECK(f.drags == 6u && g_ad_pictures_ == 3u);
    ad_let_go_(&f);
    ad_close_(&f);
}

/* ==== The device is lost while Windows holds the thread ======================================== */

static void ad_script_loss_(AdFx *f)
{
    uint32_t before;
    int64_t until;
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(lnv_app_device(f->app)));
    until = lnv_time_now_ns() + 10 * LNV_NS_PER_SEC;             /* another one is made while the drag goes on; that can take some time */
    do {
        LNV_CHECK(ad_rest_(f, 50) == S_OK);
    } while (lnv_gpu_device_is_lost(lnv_app_device(f->app)) && lnv_time_now_ns() < until);
    LNV_CHECK(!lnv_gpu_device_is_lost(lnv_app_device(f->app)));
    ad_away_(f, ad_target_(f, 1));
    LNV_CHECK(ad_rest_(f, 100) == S_OK);
    before = f->frames[1];
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_MOVE);
    LNV_CHECK(ad_rest_(f, 200) == S_OK);
    LNV_CHECK(f->frames[1] > before);
    ad_drop_(f, 1, 0u);
}

static void test_ad_device_loss(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_loss_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start drop1(app/card move) finish0(move remove)"));
    LNV_CHECK_EQ_U64(f.released, 1u);
    ad_close_(&f);
}

/* ==== Another window lies above ================================================================ */

static void test_ad_covered(void)
{
    AdFx f;
    int32_t x = 0, y = 0;
    if (!ad_open_(&f, 0u)) return;
    LNV_CHECK_OK(lnv_platform_window_set_position(lnv_window_platform(f.w[0]), 300, 300));
    LNV_CHECK_OK(lnv_platform_window_get_position(lnv_window_platform(f.w[0]), &x, &y));
    LNV_CHECK(SetWindowPos((HWND)lnv_window_platform(f.w[1])->surface.window, HWND_TOP, x, y + 100, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE));
    ad_settle_(&f);
    ad_lift_(&f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 90.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK_EQ_U64(f.drags, 0u);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 90.0f, 145.0f);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    LNV_CHECK_EQ_U64(f.drags, 1u);
    ad_let_go_(&f);
    ad_close_(&f);
}

/* The same if the drag cannot leave: another program drags something, it is a finger, or the application wants it to stay. No control that
 * the user does not see gets it. `outside`: that window is none of ours. */
static void test_ad_covered_and_stays(void)
{
    AdFx f;
    int32_t x = 0, y = 0;
    int way, foreign;
    HWND above = CreateWindowExW(0, L"STATIC", L"another program", WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    LNV_CHECK(above != NULL);
    if (!ad_open_(&f, 0u)) return;
    LNV_CHECK_OK(lnv_platform_window_set_position(lnv_window_platform(f.w[0]), 300, 300));
    LNV_CHECK_OK(lnv_platform_window_get_position(lnv_window_platform(f.w[0]), &x, &y));
    LNV_CHECK(SetWindowPos((HWND)lnv_window_platform(f.w[1])->surface.window, HWND_TOP, x + 70, y - 20, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE));
    ad_settle_(&f);
    f.script = ad_script_busy_;
    for (way = 0; way < 3; ++way) {
        for (foreign = 0; foreign < 2; ++foreign) {
            const LnvPointerType kind = way == 1 ? LNV_POINTER_TOUCH : LNV_POINTER_MOUSE;
            const uint32_t drags = f.drags;
            f.desc.flags = way == 2 ? LNV_UI_DRAG_STAY_INSIDE : 0u;
            ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, kind, 20.0f, 10.0f);
            LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
            if (way == 1) lnv_sleep_ns(700 * LNV_NS_PER_MS);
            ad_settle_(&f);
            ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, kind, 35.0f, 20.0f);
            ad_settle_(&f);
            LNV_CHECK_EQ_U64(f.drags, drags);
            if (foreign == 1) g_ad_above_ = above;
            f.overs = 0u;
            ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, kind, 100.0f, 20.0f);
            LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
            LNV_CHECK_EQ_U64(f.drags, drags + (way == 0 ? 1u : 0u));
            lnv_window_request_frame(f.w[0]);                    /* and the mouse rests there */
            ad_settle_(&f);
            ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, kind, 100.0f, 20.0f);
            ad_settle_(&f);
            if (!ad_said_(&f, foreign == 1 ? "start finish0(none outside)" : "start finish0(none)")) printf("  way %d, foreign %d\n", way, foreign);
            LNV_CHECK(f.overs == 0u && f.errors == 0u);
            g_ad_above_ = NULL;
        }
    }
    /* Beside the window it is the same question. */
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 20.0f, 10.0f);
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 220.0f, 20.0f);   /* only the second one is there */
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 220.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none)"));
    ad_close_(&f);
    DestroyWindow(above);
}

/* ==== Out of a floating window ================================================================== */

static LnvNode g_ad_dock_;
static int g_ad_dock_in_;               /* this window */
static uint32_t g_ad_floating_;          /* its window */
static int g_ad_into_;
static void ad_redock_(AdFx *f)
{
    f->on_over = NULL;
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f->ui[g_ad_dock_in_], g_ad_dock_, "cards", NULL, LNV_DOCK_DROP_CENTER, 0.5f));
}

static void ad_script_floating_(AdFx *f)
{
    LNV_CHECK_EQ_U64(f->plat->active_drag_source_wid, g_ad_floating_);
    LNV_CHECK(ad_enter_(f, g_ad_into_, 0u) == DROPEFFECT_MOVE);
    LNV_CHECK(ad_rest_(f, 40) == S_OK);
    ad_drop_(f, g_ad_into_, 0u);
}

static void ad_floating_pointer_(AdFx *f, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.window_id = g_ad_floating_;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}

/* A DockSpace in that window, with one panel. */
static void ad_dock_(AdFx *f, int window, LnvNode content)
{
    LnvUi *ui = f->ui[window];
    LnvDockPanelDesc pd = lnv_dock_panel_desc_default();
    g_ad_dock_in_ = window;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &g_ad_dock_));
    LNV_CHECK_OK(lnv_node_set_length(ui, g_ad_dock_, LNV_PROP_WIDTH, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, g_ad_dock_, LNV_PROP_HEIGHT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), g_ad_dock_));
    pd.panel_id = "cards";
    pd.title_utf8 = "Cards";
    pd.content = content;
    LNV_CHECK_OK(lnv_dock_space_add_panel(ui, g_ad_dock_, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    ad_settle_(f);
}

static LnvPlatformWindow *ad_float_(AdFx *f)
{
    LnvPlatformWindow *w, *found = NULL;
    LNV_CHECK_OK(lnv_dock_space_float_panel(f->ui[g_ad_dock_in_], g_ad_dock_, "cards", lnv_rect(900.0f, 60.0f, 200.0f, 160.0f)));
    ad_settle_(f);
    for (w = f->plat->windows; w != NULL; w = w->next) {
        if (w != lnv_window_platform(f->w[0]) && w != lnv_window_platform(f->w[1])) found = w;
    }
    LNV_CHECK(found != NULL);
    g_ad_floating_ = found != NULL ? found->id : 0u;
    return found;
}

/* The second window is closed while the drag is over it, and it has a floating one: both have to go at once, not when the user lets go. */
static void ad_script_closed_with_floating_(AdFx *f)
{
    IDropTarget *t = ad_target_(f, 1);
    LnvPlatformWindow *aux = lnv_platform_find_window_(f->plat, g_ad_floating_);
    const HWND hwnd = (HWND)lnv_window_platform(f->w[1])->surface.window;
    const HWND floating = aux != NULL ? (HWND)aux->surface.window : NULL;
    IDropTarget_AddRef(t);
    LNV_CHECK(ad_shown_(hwnd) && floating != NULL && ad_shown_(floating));
    (void)ad_enter_(f, 1, 0u);
    LNV_CHECK(IsWindow(hwnd) && !ad_shown_(hwnd));
    LNV_CHECK(IsWindow(floating) && !ad_shown_(floating));
    ad_away_(f, t);
    IDropTarget_Release(t);
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, FALSE, 0u) == DRAGDROP_S_DROP);
    f->hr = DRAGDROP_S_DROP;
}

static void test_ad_closed_with_floating(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    ad_dock_(&f, 1, ad_panel_(&f, f.ui[1], 0.0f, lnv_color8(200u, 100u, 50u, 255u)));
    if (ad_float_(&f) == NULL) return;
    f.on_over = ad_close_target_;
    f.script = ad_script_closed_with_floating_;
    ad_lift_(&f);
    ad_leave_(&f);
    f.w[1] = NULL;
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none outside)"));
    LNV_CHECK(lnv_platform_find_window_(f.plat, g_ad_floating_) == NULL);
    ad_close_(&f);
}

static void test_ad_floating(void)
{
    AdFx f;
    LnvRect at;
    LnvNode card;
    int i;
    if (!ad_open_(&f, 0u)) return;
    card = ad_panel_(&f, f.ui[0], 0.0f, lnv_color8(200u, 100u, 50u, 255u));
    ad_dock_(&f, 0, card);
    /* Into the window that it belongs to, which is another one for the system. Then into the second one, while the floating window is
     * closed: the card is still there, in the first one, so the drag goes on. */
    for (i = 0; i < 2; ++i) {
        g_ad_into_ = i;
        if (ad_float_(&f) == NULL) break;
        at = lnv_node_window_bounds(f.ui[0], card);
        f.script = ad_script_floating_;
        f.on_over = i == 1 ? ad_redock_ : NULL;
        ad_floating_pointer_(&f, LNV_EVENT_POINTER_DOWN, at.x + 10.0f, at.y + 10.0f);
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        ad_floating_pointer_(&f, LNV_EVENT_POINTER_MOVE, at.x + 20.0f, at.y + 20.0f);
        ad_settle_(&f);
        ad_floating_pointer_(&f, LNV_EVENT_POINTER_MOVE, 900.0f, at.y + 20.0f);
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        LNV_CHECK_EQ_U64(f.drags, (uint64_t)i + 1u);
        ad_settle_(&f);
        LNV_CHECK(ad_said_(&f, i == 0 ? "start drop0(app/card move) finish0(move remove)" : "start drop1(app/card move) finish0(move remove)"));
        LNV_CHECK(f.released == (uint32_t)i + 1u && f.errors == 0u);
        if (i == 0) LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui[0], g_ad_dock_, "cards", NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        ad_settle_(&f);
        LNV_CHECK(f.plat->windows != NULL && lnv_platform_find_window_(f.plat, g_ad_floating_) == NULL);
    }
    ad_close_(&f);
}

/* The panel goes back into its window while the drag is over it, and with that the floating window. Then the user lets go over Explorer. */
static LnvVec2 g_ad_box_;                /* a place in the panel */
static void ad_script_redocked_and_explorer_(AdFx *f)
{
    LnvPlatformWindow *pw = lnv_platform_find_window_(f->plat, g_ad_floating_);
    IDropTarget *t = pw != NULL ? (IDropTarget *)lnv_win32_drop_target_for_test_(pw) : NULL;
    const HWND hwnd = pw != NULL ? (HWND)pw->surface.window : NULL;
    const float scale = pw != NULL ? lnv_platform_window_content_scale(pw) : 1.0f;
    DWORD effect = f->may;
    POINT pt;
    POINTL at;
    LNV_CHECK(t != NULL);
    if (t == NULL) return;
    pt.x = (LONG)(g_ad_box_.x * scale);
    pt.y = (LONG)(g_ad_box_.y * scale);
    LNV_CHECK(ClientToScreen(hwnd, &pt));
    at.x = pt.x;
    at.y = pt.y;
    IDropTarget_AddRef(t);
    LNV_CHECK(ad_ask_(f, CF_HDROP) == S_OK);
    LNV_CHECK(ad_shown_(hwnd));
    LNV_CHECK(IDropTarget_DragEnter(t, f->data, MK_LBUTTON, at, &effect) == S_OK);
    LNV_CHECK(f->on_over == NULL);
    LNV_CHECK(ad_rest_(f, 40) == S_OK);
    LNV_CHECK(IsWindow(hwnd) && !ad_shown_(hwnd));
    ad_away_(f, t);
    IDropTarget_Release(t);
    ad_script_explorer_(f);
}

static void test_ad_files_after_a_docked_panel(void)
{
    static const char *const types[] = { "text/uri-list" };
    int i;
    for (i = 0; i < 2; ++i) {                                    /* the panel belongs to the window of the card, or to the other one */
        AdFx f;
        LnvNode box;
        LnvRect at;
        if (!ad_open_(&f, 0u)) return;
        box = ad_panel_(&f, f.ui[i], 60.0f, lnv_color8(0u, 0u, 255u, 255u));
        ad_dock_(&f, i, box);
        if (ad_float_(&f) == NULL) return;
        at = lnv_node_window_bounds(f.ui[i], box);
        g_ad_box_ = lnv_vec2(at.x + 20.0f, at.y + 20.0f);
        g_ad_made_ = 0u;
        f.offer.types = types;
        f.offer.provide = ad_provide_files_;
        f.offer.make_files = ad_make_files_;
        f.on_over = ad_redock_;
        f.script = ad_script_redocked_and_explorer_;
        ad_lift_(&f);
        ad_leave_(&f);
        ad_let_go_(&f);
        LNV_CHECK(ad_said_(&f, "start finish0(copy external)"));
        LNV_CHECK(f.provided == 1u && g_ad_made_ == 1u && f.released == 1u);
        ad_close_(&f);
    }
}

/* ==== A drag of the application itself ========================================================= */

static void ad_script_not_ours_(AdFx *f)
{
    LNV_CHECK(ad_enter_(f, 1, 0u) == DROPEFFECT_NONE);           /* it has a session, but not one that a UI could read */
    ad_drop_(f, 1, 0u);
    LNV_CHECK(f->effect == DROPEFFECT_NONE);
}

static void test_ad_own_drag(void)
{
    AdFx f;
    LnvDragDesc d = lnv_drag_desc_default();
    LnvAppCounters c0, c1;
    uint64_t id = 0u;
    if (!ad_open_(&f, LNV_APP_DRAG_DROP_OLD_EVENTS)) return;
    d.text_utf8 = "x";
    d.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    d.session = &f;
    f.script = ad_script_not_ours_;
    lnv_window_platform(f.w[0])->last_pointer_type = LNV_POINTER_MOUSE;
    LNV_CHECK_OK(lnv_platform_start_drag(f.plat, lnv_window_platform(f.w[0]), &d, &id));
    ad_settle_(&f);
    LNV_CHECK(ad_said_(&f, ""));
    LNV_CHECK(id != 0u && f.own_ends == 1u && f.overs == 0u);    /* and it hears of the end itself */
    /* A window whose border is pulled draws as before. */
    lnv_app_counters(f.app, &c0);
    lnv_platform_live_resize_(f.plat, lnv_window_platform(f.w[0]));
    lnv_app_counters(f.app, &c1);
    LNV_CHECK_EQ_U64(c1.live_resize_frames, c0.live_resize_frames + 1u);
    ad_close_(&f);
}

static void ad_script_rest_(AdFx *f)
{
    LnvAppCounters c0, c1;
    lnv_app_counters(f->app, &c0);
    LNV_CHECK(ad_rest_(f, 100) == S_OK);
    lnv_app_counters(f->app, &c1);
    LNV_CHECK(c1.live_resize_frames > c0.live_resize_frames);
    g_ad_room_ = false;
    LNV_CHECK(ad_rest_(f, 300) == S_OK);                         /* nor does Windows have to wait here */
    lnv_app_counters(f->app, &c0);
    LNV_CHECK_EQ_U64(c1.live_resize_frames, c0.live_resize_frames);
    g_ad_room_ = true;
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
}

static void ad_start_own_(AdFx *f)
{
    LnvDragDesc d = lnv_drag_desc_default();
    uint64_t id = 0u;
    d.allowed_actions = LNV_DRAG_ACTION_COPY;
    d.offer = &f->offer;
    lnv_window_platform(f->w[0])->last_pointer_type = LNV_POINTER_MOUSE;
    LNV_CHECK_OK(lnv_platform_start_drag(f->plat, lnv_window_platform(f->w[0]), &d, &id));
    LNV_CHECK(id != 0u);
}
static void ad_on_press_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ad_start_own_((AdFx *)user);
}

static void ad_push_user_(AdFx *f)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_USER;
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}
static void ad_start_and_draw_(AdFx *f)
{
    f->on_user = NULL;
    ad_start_own_(f);
    lnv_window_request_frame(f->w[0]);                           /* the frame after it comes in this iteration */
}

/* With an offer, windows are drawn while it runs. It should not begin in an event handler of a control; if it does, the UI cannot be updated,
 * and the log is not filled with that. */
static void test_ad_own_offer(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_rest_;
    ad_start_own_(&f);
    ad_settle_(&f);
    LNV_CHECK(f.drags == 1u && f.own_ends == 1u && f.released == 1u && f.errors == 0u);
    LNV_CHECK_OK(lnv_node_on(f.ui[0], f.box[0], LNV_UI_EVENT_POINTER_DOWN, 0u, ad_on_press_, &f, NULL));
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 90.0f, 20.0f);
    ad_settle_(&f);
    LNV_CHECK(f.drags == 2u && f.own_ends == 2u && f.released == 2u && f.errors == 0u);
    f.on_user = ad_start_and_draw_;
    ad_push_user_(&f);
    ad_settle_(&f);
    LNV_CHECK(f.drags == 3u && f.own_ends == 3u && f.released == 3u && f.errors == 0u);
    ad_close_(&f);
}

/* ==== Without memory =========================================================================== */

static uint32_t ad_count_(const AdFx *f, const char *what)
{
    const char *at;
    uint32_t n = 0u;
    for (at = strstr(f->log, what); at != NULL; at = strstr(at + 1, what)) ++n;
    return n;
}

/* There is no memory when the drag ends, and the queue of the events is full: its source hears of the end all the same, and the next drag
 * can go out. */
static void ad_script_full_(AdFx *f)
{
    LnvEvent ev;
    LNV_CHECK(IDropSource_QueryContinueDrag(f->source, TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_USER;
    lnv_tracking_allocator_fail_after(&f->tr, 0);
    while (lnv_platform_push_event(f->plat, &ev) == LNV_OK) {}
}

/* The queue is full before it begins, and it is over before Windows has asked for anything. */
static void ad_script_starved_(AdFx *f) { lnv_tracking_allocator_fail_after(&f->tr, 0); }

static void test_ad_end_without_memory(void)
{
    AdFx f;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_starved_;
    do ad_push_user_(&f); while (f.plat->queue.count < f.plat->queue.capacity);
    ad_start_own_(&f);
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    ad_settle_(&f);
    LNV_CHECK(f.own_ends == 1u && f.released == 1u);
    f.own_ends = f.released = f.drags = 0u;
    f.script = ad_script_full_;
    ad_lift_(&f);
    ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 400.0f, 20.0f);
    (void)lnv_app_poll(f.app, NULL);
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none cancelled)"));
    LNV_CHECK(f.drags == 1u && f.released == 1u && f.own_ends == 0u);
    f.script = ad_script_escape_;
    ad_lift_(&f);
    ad_leave_(&f);
    ad_let_go_(&f);
    LNV_CHECK(ad_said_(&f, "start finish0(none cancelled)"));
    LNV_CHECK(f.drags == 2u && f.released == 2u);
    ad_close_(&f);
}

static void test_ad_without_memory(void)
{
    AdFx f;
    int where;
    if (!ad_open_(&f, 0u)) return;
    f.script = ad_script_drop_;
    for (where = 0; where < 2; ++where) {                        /* from the start of the drag on, with its picture, or from where it leaves */
        uint32_t went = 0u, stayed = 0u;
        bool through = false;
        int64_t n;
        for (n = 0; n < 400 && !through; ++n) {
            const uint32_t drags = f.drags, released = f.released;
            LnvAllocStats before, after;
            uint32_t starts, ends;
            int i;
            if (where == 0) {
                ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 20.0f, 10.0f);
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 30.0f, 20.0f);
            } else {
                ad_lift_(&f);
                ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 400.0f, 20.0f);
            }
            lnv_tracking_allocator_stats(&f.tr, &before);
            lnv_tracking_allocator_fail_after(&f.tr, n);
            LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
            lnv_tracking_allocator_stats(&f.tr, &after);
            through = after.failed_count == before.failed_count;
            lnv_tracking_allocator_fail_after(&f.tr, -1);
            if (where == 0) ad_leave_(&f);
            if (f.drags > drags) went++;
            else stayed++;
            ad_let_go_(&f);
            for (i = 0; i < 100 && ad_count_(&f, "finish0") < ad_count_(&f, "start"); ++i) {   /* after an error the App lets the UI rest */
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(10 * LNV_NS_PER_MS);
            }
            starts = ad_count_(&f, "start");
            ends = ad_count_(&f, "finish0");
            if (ends != starts || starts > 1u || f.released != released + starts) {
                printf("  %d, %lld: '%s', released %u times\n", where, (long long)n, f.log, (unsigned)(f.released - released));
                LNV_CHECK(false);
                break;
            }
            f.log[0] = '\0';
        }
        printf("  %lld places, %u drags went out, %u did not\n", (long long)n, (unsigned)went, (unsigned)stayed);
        LNV_CHECK(through && went > 0u && stayed > 1u); /* how many went depends on whether a frame was drawn meanwhile */
    }
    ad_close_(&f);
}
#endif

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_APP_SDL3)
LNV_EXTERN_C_BEGIN
void *lnv_sdl_drag_state_for_test_(const LnvPlatform *p);
void lnv_x11_drag_set_no_grab_for_test_(void *state, bool no_grab);
void lnv_x11_drag_dispatch_motion_for_test_(void *state, int root_x, int root_y, unsigned long ev_time);
void lnv_x11_drag_dispatch_release_button_for_test_(void *state, unsigned int button, unsigned long ev_time);
LNV_EXTERN_C_END

/* Linux outgoing UI drag-out across windows (RFC-0040 §6.2, §8.4):
 * - Card drag with offer & session across two windows; own windows keep rendering frames during drag;
 * - TextField selection drag-out from window 0 into window 1;
 * - Async cancel via lnv_ui_cancel_drag while drag is active;
 * - On Wayland (no compositor press serial in synthetic test), falls back cleanly inside the window. */
static void test_ad_out_linux(void)
{
    AdFx f;
    LnvPlatformWindow *pw0, *pw1;
    if (!ad_open_(&f, 0u)) return;
    pw0 = lnv_window_platform(f.w[0]);
    pw1 = lnv_window_platform(f.w[1]);
    if (pw0->surface.kind == LNV_NATIVE_SURFACE_XLIB) {
        void *xstate = lnv_sdl_drag_state_for_test_(f.plat);
        int32_t x1 = 0, y1 = 0;
        float sc1 = lnv_platform_window_content_scale(pw1);
        LNV_REQUIRE(xstate != NULL);
        if (!(sc1 > 0.0f)) sc1 = 1.0f;
        LNV_CHECK_OK(lnv_platform_window_set_position(pw0, 40, 60));
        LNV_CHECK_OK(lnv_platform_window_set_position(pw1, 360, 60));
        ad_settle_(&f);
        LNV_CHECK_OK(lnv_platform_window_get_position(pw1, &x1, &y1));
        lnv_x11_drag_set_no_grab_for_test_(xstate, true);

        /* 1. Card drag from window 0 to window 1: frames keep rendering while active, session skips provide. */
        {
            uint32_t f0_before, f1_before;
            int step;
            ad_lift_(&f);
            ad_leave_(&f);
            for (step = 0; step < 30 && f.plat->active_drag_id == 0ull; ++step) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5LL * LNV_NS_PER_MS);
            }
            LNV_REQUIRE(f.plat->active_drag_id != 0ull);
            f0_before = f.frames[0];
            f1_before = f.frames[1];
            lnv_window_request_frame(f.w[0]);
            lnv_window_request_frame(f.w[1]);
            for (step = 0; step < 40 && (f.frames[0] == f0_before || f.frames[1] == f1_before); ++step) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5LL * LNV_NS_PER_MS);
            }
            LNV_CHECK(f.frames[0] > f0_before);
            LNV_CHECK(f.frames[1] > f1_before);

            lnv_x11_drag_dispatch_motion_for_test_(xstate,
                                                   (int)((float)x1 + 90.0f * sc1),
                                                   (int)((float)y1 + 20.0f * sc1), 1000ul);
            for (step = 0; step < 40 && f.overs == 0u; ++step) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5LL * LNV_NS_PER_MS);
            }
            LNV_CHECK(f.overs > 0u);
            lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 1050ul);
            for (step = 0; step < 60 && f.plat->active_drag_id != 0ull; ++step) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5LL * LNV_NS_PER_MS);
            }
            ad_settle_(&f);
            LNV_CHECK(ad_said_(&f, "start drop1(app/card move) finish0(move remove)"));
            LNV_CHECK_EQ_U64(f.provided, 0u);
            LNV_CHECK_EQ_U64(f.released, 1u);
            LNV_CHECK_EQ_U64(f.errors, 0u);
        }

        /* 2. Async cancel via lnv_ui_cancel_drag while an X11 drag is active. */
        {
            int step;
            f.released = 0u;
            ad_lift_(&f);
            ad_leave_(&f);
            for (step = 0; step < 30 && f.plat->active_drag_id == 0ull; ++step) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5LL * LNV_NS_PER_MS);
            }
            LNV_REQUIRE(f.plat->active_drag_id != 0ull);
            LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui[0]));
            ad_settle_(&f);
            LNV_CHECK_EQ_U64(f.plat->active_drag_id, 0ull);
            LNV_CHECK(ad_said_(&f, "start finish0(none cancelled)"));
            LNV_CHECK_EQ_U64(f.released, 1u);
            LNV_CHECK_EQ_U64(f.errors, 0u);
        }

        /* 3. TextField selection drag-out from window 0 to window 1. */
        {
            LnvNode tf0 = {0u}, tf1 = {0u};
            LnvRect b0, b1;
            const char *s0, *s1;
            int step;
            LNV_CHECK_OK(lnv_node_create(f.ui[0], LNV_WIDGET_TEXT_FIELD, &tf0));
            LNV_CHECK_OK(lnv_node_set_length(f.ui[0], tf0, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui[0], tf0, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
            LNV_CHECK_OK(lnv_node_set_string(f.ui[0], tf0, LNV_PROP_TEXT, "hello"));
            LNV_CHECK_OK(lnv_node_append(f.ui[0], lnv_ui_root(f.ui[0]), tf0));

            LNV_CHECK_OK(lnv_node_create(f.ui[1], LNV_WIDGET_TEXT_FIELD, &tf1));
            LNV_CHECK_OK(lnv_node_set_length(f.ui[1], tf1, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui[1], tf1, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
            LNV_CHECK_OK(lnv_node_append(f.ui[1], lnv_ui_root(f.ui[1]), tf1));
            ad_settle_(&f);

            /* Select all text in tf0 via Ctrl+A after focusing tf0. */
            LNV_CHECK_OK(lnv_node_focus(f.ui[0], tf0, LNV_FOCUS_PROGRAM));
            {
                LnvEvent kev;
                memset(&kev, 0, sizeof(kev));
                kev.type = LNV_EVENT_KEY_DOWN;
                kev.window_id = lnv_window_id(f.w[0]);
                kev.timestamp_ns = lnv_time_now_ns();
                kev.u.key.key = (LnvKey)'a';
                kev.u.key.mods = LNV_MOD_CTRL;
                LNV_CHECK_OK(lnv_platform_push_event(f.plat, &kev));
            }
            ad_settle_(&f);
            b0 = lnv_node_window_bounds(f.ui[0], tf0);
            b1 = lnv_node_window_bounds(f.ui[1], tf1);
            ad_pointer_(&f, 0, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, b0.x + 14.0f, b0.y + b0.h * 0.5f);
            LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
            ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, b0.x + 26.0f, b0.y + b0.h * 0.5f);
            ad_settle_(&f);
            ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 400.0f, b0.y + b0.h * 0.5f);
            for (step = 0; step < 30 && f.plat->active_drag_id == 0ull; ++step) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5LL * LNV_NS_PER_MS);
            }
            LNV_REQUIRE(f.plat->active_drag_id != 0ull);
            lnv_x11_drag_dispatch_motion_for_test_(xstate,
                                                   (int)((float)x1 + (b1.x + 20.0f) * sc1),
                                                   (int)((float)y1 + (b1.y + b1.h * 0.5f) * sc1), 2000ul);
            ad_settle_(&f);
            lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 2050ul);
            for (step = 0; step < 60 && f.plat->active_drag_id != 0ull; ++step) {
                LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
                lnv_sleep_ns(5LL * LNV_NS_PER_MS);
            }
            ad_settle_(&f);
            s0 = lnv_node_get_string(f.ui[0], tf0, LNV_PROP_TEXT, NULL);
            s1 = lnv_node_get_string(f.ui[1], tf1, LNV_PROP_TEXT, NULL);
            LNV_CHECK(s0 != NULL && strcmp(s0, "") == 0);
            LNV_CHECK(s1 != NULL && strcmp(s1, "hello") == 0);
        }

        lnv_x11_drag_set_no_grab_for_test_(xstate, false);
    } else {
        /* Wayland / headless: without a compositor pointer-press serial, start_drag fails cleanly
         * and LnvUi falls back to completing the drag inside the source window. */
        ad_lift_(&f);
        ad_leave_(&f);
        ad_settle_(&f);
        LNV_CHECK(ad_said_(&f, "start"));
        ad_pointer_(&f, 0, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 90.0f, 20.0f);
        ad_settle_(&f);
        ad_pointer_(&f, 0, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 90.0f, 20.0f);
        ad_settle_(&f);
        LNV_CHECK(ad_said_(&f, "drop0(app/card move) finish0(move remove)"));
        LNV_CHECK_EQ_U64(f.released, 1u);
    }
    ad_close_(&f);
}
#endif

LNV_TEST_SUITE(app_drag) = {
    {"conformance.app.drag.stays_inside", test_ad_stays_inside},
    {"conformance.app.drag.app_destroyed_in_release", test_ad_app_destroyed_in_release},
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_APP_SDL3)
    {"conformance.app.drag.out_linux", test_ad_out_linux},
#endif
#if defined(_WIN32)
    {"conformance.app.drag.out", test_ad_out},
    {"conformance.app.drag.move_out", test_ad_move_out},
    {"conformance.app.drag.no_room", test_ad_no_room},
    {"conformance.app.drag.busy", test_ad_busy},
    {"conformance.app.drag.let_go", test_ad_let_go},
    {"conformance.app.drag.files_made_late", test_ad_files_made_late},
    {"conformance.app.drag.files_after_a_closed_window", test_ad_files_after_a_closed_window},
    {"conformance.app.drag.finger", test_ad_finger},
    {"conformance.app.drag.windows_go", test_ad_windows_go},
    {"conformance.app.drag.app_destroyed_in_release_outside", test_ad_app_destroyed_in_release_outside},
    {"conformance.app.drag.quit", test_ad_quit},
    {"conformance.app.drag.source_node_goes", test_ad_source_node_goes},
    {"conformance.app.drag.picture", test_ad_picture},
    {"conformance.app.drag.device_loss", test_ad_device_loss},
    {"conformance.app.drag.covered", test_ad_covered},
    {"conformance.app.drag.covered_and_stays", test_ad_covered_and_stays},
    {"conformance.app.drag.floating", test_ad_floating},
    {"conformance.app.drag.closed_with_floating", test_ad_closed_with_floating},
    {"conformance.app.drag.files_after_a_docked_panel", test_ad_files_after_a_docked_panel},
    {"conformance.app.drag.own_drag", test_ad_own_drag},
    {"conformance.app.drag.own_offer", test_ad_own_offer},
    {"conformance.app.drag.end_without_memory", test_ad_end_without_memory},
    {"conformance.app.drag.without_memory", test_ad_without_memory},
#endif
};
LNV_TEST_SUITE_COUNT(app_drag);
