/*
 * device-test: what a phone or a tablet does with Lunivect (T7-IOS-01, RFC-0025 §13). Ten pages that say what to do and what to look
 * at, and a text file with what has been measured, for people who have the device but no computer with it.
 * SPDX-License-Identifier: MIT
 *
 *   --self-test   go through all pages without anybody, write down what is wrong, and end
 *                 On a phone also if there is a file self-test in the folder of the report; it is deleted then.
 *   --page <page> with it: that page alone (draw, touch, typing, system, sound, color, voice, life)
 *   --hold        with it: wait on each page until the file go-<page> is in the folder of the report (device_test.py in tools/ios and
 *                 tools/android takes a picture then), and wait at "away" until the program has been in the background
 *
 *   --bench "ARGUMENTS"
 *                 no pages: measure how long frames take, see measure.h. On iOS also if Info.plist has the key LNVBench
 *                 (tools/ios/bench_app.py puts it there)
 *
 * On iOS and on Android it is an application of its own (Info.plist and tools/ios/package_app.py; android/); elsewhere an ordinary program.
 */
#include "lunivect/app.h"
#include "lunivect/core/file_path.h"
#include "lunivect/core/files.h"
#include "lunivect/core/thread.h"
#include "lunivect/folders.h"
#include "lunivect/platform_ios.h"

#include "device.h"
#include "color.h"
#include "measure.h"
#include "sound.h"
#include "voice.h"
#include "system.h"
#include "typing.h"
#if !defined(LNV_PLATFORM_IOS) && !defined(LNV_PLATFORM_ANDROID)
#define DT_COMPUTER 1            /* it has the page for a computer, for a Mac or with --desk */
#include "desk_program.h"
#include "device_desk.h"
#endif
#include "report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(LNV_PLATFORM_ANDROID)
#include <android/log.h>
#endif
#if defined(LNV_PLATFORM_IOS) || defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_MACOS)
#define DT_OWN_FOLDER 1          /* dt_device_documents belongs to this program; elsewhere it is where it was started */
#endif

typedef struct Dt {
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *win;
    LnvUi *ui;
    LnvLogSink sink;
    LnvStrBuf folder, keep;      /* the folder that the user sees, and a file that they do not */
    DtReport report;
    DtPages pages;
    bool pages_made;
    int64_t main_ns;             /* main() was called */
    bool first_shown;
    int64_t first_given_ns;
    int64_t app_ns, window_ns, pages_ns;            /* when each was there, for the time of the launch */
    uint32_t built[2];                              /* what the Metal backend has made until then: libraries, pipelines */
    double built_ms[2], all_built_ms;
    int64_t back_ns;             /* it comes back, and nothing has been shown yet; 0: no */
    int64_t left_ns;             /* it went away; 0: it is here */
    uint32_t locale, locales, locales_before;       /* which of k_locale; how often the system has said that there is another */
    char locale_was[64];                            /* the first one of the user, before that */
    uint32_t returns, returns_before;               /* a window of the system's over this one counts, too, on Android */
    float width, height;         /* DIP */
    uint32_t pixel_w, pixel_h;
    float scale;
    uint32_t turns;
    uint32_t frames_runs;
    LnvThickness safe;           /* the last one that was told */
    uint32_t keys_told;          /* lines about the keyboard */
    bool sound_ticks;            /* p->ticks was called: the timer is not only for the page */
    int64_t dark_ns;             /* when to look whether anything is seen, where the timer does that; 0: not */
    bool seen;                   /* the display has used a frame since the program came to the front */
    bool dark;                   /* it had not when somebody looked; stays true */
    bool words;                  /* the system's label says so */

    /* From the finger on the glass to the picture of it: which frame has drawn the last thing that a finger did, and when that was. */
    int64_t touched_ns, heard_ns;    /* and when we were told */
    struct {
        uint64_t frame;
        int64_t touched_ns;
    } drawn[16];
    int64_t touch_lag_ns, worst_touch_lag_ns;
    uint32_t touch_lags;

    bool self_test, hold;
    bool computer;                /* the pages for one: desk.h */
    bool stays;                   /* after the self-test somebody goes on by hand */
    uint32_t only;                /* 1 + the page of k_only that --page names; 0: all */
    const char *bench;           /* --bench; NULL: the pages */
    DtDevice device;
    LnvThread *thread;
    LnvSemaphore stepped;
    uint32_t step, wait_ms, waited_ms, problems;
    uint64_t frames_before;
    uint32_t moves, turns_before, typing;
    float covered, covered_before;   /* by the keyboard, from below; and when it was looked at last */
    uint32_t drawables;          /* how many the layer has, if nobody plays with it */
    LnvResult turn;
} Dt;

static Dt dt;

/* ==== What Lunivect has to say =============================================================== */

/* The first launch after an installation is slow, and most of it may be the shaders (KI-2270): the backend writes how long each took. */
static void dt_on_built(const char *message)
{
    static const char *const what[3] = {"Metal: library in ", "Metal: pipeline in ", "Vulkan: pipeline in "};
    uint32_t i;
    for (i = 0u; i < 3u; ++i) {
        const size_t len = strlen(what[i]);
        if (strncmp(message, what[i], len) != 0) continue;
        dt.all_built_ms += strtod(message + len, NULL);
        if (dt.first_shown) continue;
        dt.built[i != 0u] += 1u;
        dt.built_ms[i != 0u] += strtod(message + len, NULL);
    }
}

/* What the keyboard has called, from where to where and how long, never what is typed: what somebody saw go wrong can be read there. */
#define DT_KEYS_TOLD 400u
static void dt_on_keyboard(const LnvLogRecord *record)
{
    if (strcmp(record->module, "ime") != 0 || dt.pages.probed || dt.keys_told > DT_KEYS_TOLD) return;
    dt.keys_told += 1u;
    if (dt.keys_told > DT_KEYS_TOLD) dt_report_line(&dt.report, "键盘：后面的不记了");
    else dt_report_line(&dt.report, "键盘：%s", record->message);
}

static void dt_on_log(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    if (record->level == LNV_LOG_TRACE) {
        dt_on_keyboard(record);
        return;
    }
    if (record->level < LNV_LOG_WARN) {
        dt_on_built(record->message);
        if (strncmp(record->message, "pipelines kept: ", 16u) == 0) dt_report_line(&dt.report, "存管线：%s", record->message + 16);
        return;
    }
    fprintf(stderr, "[%s] %s\n", record->module, record->message);
    dt_report_line(&dt.report, "%s %s：%s", record->level >= LNV_LOG_ERROR ? "错误" : "警告", record->module, record->message);
}

/* ==== Frames ================================================================================= */

static void dt_tell_costs(void)
{
    static LnvFrameStats stats[300];
    const uint32_t n = lnv_app_frame_stats(dt.app, stats, LNV_ARRAY_COUNT(stats));
    int64_t record = 0, submit = 0, gpu = 0;
    uint32_t i, timed = 0u;
    DtDevice now;
    char gpu_text[64];
    if (n == 0u) return;
    for (i = 0u; i < n; ++i) {
        record += stats[i].t_record_end_ns - stats[i].t_record_begin_ns;
        submit += stats[i].t_submit_end_ns - stats[i].t_record_end_ns;
        if (stats[i].gpu_time_ns >= 0) {
            gpu += stats[i].gpu_time_ns;
            timed += 1u;
        }
    }
    dt_device_read(&now);
    if (timed == 0u || snprintf(gpu_text, sizeof(gpu_text), "%.2f 毫秒", (double)gpu / timed / 1e6) <= 0) {
        (void)snprintf(gpu_text, sizeof(gpu_text), "%s", "这里量不到");
    }
    dt_report_line(&dt.report, "最近 %u 帧每帧平均：画 %.2f 毫秒，提交 %.2f 毫秒，显卡 %s；温度 %s，低电量模式%s", n, (double)record / n / 1e6,
                   (double)submit / n / 1e6, gpu_text, now.heat, now.low_power ? "开" : "关");
}

/* Who waits for whom: the display calls too seldom, or it calls and the layer has nothing to draw into. */
static void dt_tell_pace(void)
{
    const DtFrames *f = &dt.pages.frames;
    DtPace pace;
    if (f->lagged > 0u) {
        dt_report_line(&dt.report, "从取输入到看见：平均 %.1f 毫秒，最慢 %.1f 毫秒（%u 帧）", (double)f->lag_ns / f->lagged / 1e6,
                       (double)f->worst_lag_ns / 1e6, f->lagged);
    }
    if (dt_device_pace(lnv_window_platform(dt.win), &pace) != LNV_OK) return;
    dt_report_line(&dt.report, "%u 张画布轮着画：屏幕叫了 %u 次，请它每秒 %.0f 次，它给每帧 %.2f 毫秒；拿画布 %u 次，平均等 %.2f 毫秒，最久 %.2f 毫秒",
                   pace.drawables, pace.calls, (double)pace.asked, pace.interval_ms, pace.pictures, pace.wait_ms, pace.worst_wait_ms);
}

/* When the input for this frame was taken; 0: that is so long ago that nobody knows. */
static int64_t dt_taken(uint64_t frame)
{
    LnvFrameStats last[16];
    const uint32_t n = lnv_app_frame_stats(dt.app, last, LNV_ARRAY_COUNT(last));
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        if (last[i].frame_number == frame) return last[i].t_input_ns;
    }
    return 0;
}

static void dt_touch_seen(uint64_t frame, int64_t shown_ns)
{
    const uint32_t at = (uint32_t)(frame % LNV_ARRAY_COUNT(dt.drawn));
    const int64_t lag = shown_ns - dt.drawn[at].touched_ns;
    if (dt.drawn[at].touched_ns == 0 || dt.drawn[at].frame != frame) return;
    dt.drawn[at].touched_ns = 0;
    if (lag <= 0) return;
    dt.touch_lag_ns += lag;
    if (lag > dt.worst_touch_lag_ns) dt.worst_touch_lag_ns = lag;
    dt.touch_lags += 1u;
}

/* When the page is left. */
static void dt_tell_touches(void)
{
    if (dt.touch_lags > 0u) {
        dt_report_line(&dt.report, "从摸到屏幕到看见：平均 %.1f 毫秒，最慢 %.1f 毫秒（%u 帧）", (double)dt.touch_lag_ns / dt.touch_lags / 1e6,
                       (double)dt.worst_touch_lag_ns / 1e6, dt.touch_lags);
    }
    dt.touch_lag_ns = dt.worst_touch_lag_ns = 0;
    dt.touch_lags = 0u;
}

static void dt_on_shown(const LnvPresentInfo *info, void *user)
{
    const bool real = (info->flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) != 0u;
    const int64_t shown = real ? info->actual_display_ns : info->t_submit_end_ns;
    LNV_UNUSED(user);
    if (dt.first_given_ns == 0) dt.first_given_ns = info->t_submit_end_ns;
    if ((info->flags & LNV_PRESENT_INFO_DROPPED) != 0u) {
        dt_pages_frame_left_out(&dt.pages, info->t_submit_end_ns);
        return;
    }
    dt.seen = true;
    if (dt.words) {
        dt.words = false;
        dt_device_words(lnv_window_platform(dt.win), NULL);
        dt_report_line(&dt.report, "屏幕用上我们画的了");
    }
    if (!dt.first_shown) {
        dt.first_shown = true;
        dt_pages_set_start(&dt.pages, dt.first_given_ns - dt.main_ns, shown - dt.main_ns, (uint32_t)info->frame_number);
        dt_report_line(&dt.report, "启动：建好应用 %.0f，窗口 %.0f，页面 %.0f 毫秒；其中编着色器 %u 个 %.1f 毫秒，建管线 %u 个 %.1f 毫秒",
                       (double)(dt.app_ns - dt.main_ns) / 1e6, (double)(dt.window_ns - dt.main_ns) / 1e6, (double)(dt.pages_ns - dt.main_ns) / 1e6,
                       (unsigned)dt.built[0], dt.built_ms[0], (unsigned)dt.built[1], dt.built_ms[1]);
    }
    if (dt.back_ns != 0 && shown > dt.back_ns) {
        dt_pages_log(&dt.pages, "回来后第一帧 %.0f 毫秒", (double)(shown - dt.back_ns) / 1e6);
        dt.back_ns = 0;
    }
    if (real) dt_touch_seen(info->frame_number, shown);
#if defined(DT_COMPUTER)
    if (dt.computer) dt_desk_program_shown(shown, real ? dt_taken(info->frame_number) : 0);
#endif
    dt_pages_frame(&dt.pages, shown, real, real && dt.pages.page == DT_PAGE_DRAW ? dt_taken(info->frame_number) : 0);
    dt_color_shown(&dt.pages, info->frame_number, info->t_submit_end_ns, shown);
    dt_sound_shown(&dt.pages, info->frame_number, shown);
    if (dt.pages.frames_runs != dt.frames_runs) {
        dt.frames_runs = dt.pages.frames_runs;
        dt_tell_costs();
        dt_tell_pace();
    }
}

/* Only while the page for colours is open: the others are what an ordinary program is. */
static void dt_on_colors(void *user, bool wide)
{
    const LnvResult r = lnv_window_set_color(dt.win, wide ? lnv_window_color_auto() : NULL);
    LNV_UNUSED(user);
    if (r != LNV_OK) dt_report_line(&dt.report, "颜色：窗口%s：%s", wide ? "要广色域和 HDR" : "回到普通颜色", lnv_result_name(r));
    lnv_window_request_frame(dt.win);
}

static void dt_tell_colors(void)
{
    LnvWindowColorState state = lnv_window_color_state_init();
    LnvWindowDisplayColor display = lnv_window_display_color_init();
    if (lnv_window_color_state(dt.win, &state) != LNV_OK) return;
    if (lnv_platform_window_display_color(lnv_app_platform(dt.app), lnv_window_platform(dt.win), &display) != LNV_OK) return;
    dt_color_tell(&dt.pages, &display, state.color_space);
}

static void dt_on_tick(LnvApp *app, int64_t now_ns, void *user);

/* The timer is on while somebody needs it. */
static void dt_ticks(void)
{
    const bool on = dt.sound_ticks || dt.dark_ns != 0 || dt.pages.page == DT_PAGE_VOICE;
    (void)lnv_app_set_timer(dt.app, on ? 250 * LNV_NS_PER_MS : 0, on ? dt_on_tick : NULL, NULL);
}

static void dt_on_page(void *user, uint32_t page)
{
    LNV_UNUSED(user);
    /* VoiceOver can be turned on with the button at the side, and nothing says so to the program. */
    dt_ticks();
    dt_on_colors(user, page == DT_PAGE_COLOR && !dt.pages.color.narrow);
    dt_tell_touches();
    dt_report_line(&dt.report, "打开第 %u 页", page + 1u);
    if (page == DT_PAGE_DRAW) (void)dt_device_pace_begin(lnv_window_platform(dt.win), 0u);
    lnv_window_set_frame_mode(dt.win, dt_pages_moves(&dt.pages) ? LNV_FRAME_CONTINUOUS : LNV_FRAME_ON_DEMAND);
}

/* ==== Events ================================================================================= */

static void dt_look_at_window(bool sized)
{
    LnvWindowInsets in;
    memset(&in, 0, sizeof(in));
    in.size = (uint32_t)sizeof(in);
    (void)lnv_platform_window_get_insets(lnv_window_platform(dt.win), &in);
    if (in.ime_bottom != dt.covered) dt.pages.cover_steps += 1u;
    dt.covered = in.ime_bottom;
    /* The keyboard says something in every frame while it moves: not this. */
    if (!sized && in.safe_left == dt.safe.left && in.safe_top == dt.safe.top && in.safe_right == dt.safe.right && in.safe_bottom == dt.safe.bottom) return;
    dt.safe = lnv_thickness(in.safe_left, in.safe_top, in.safe_right, in.safe_bottom);
    dt_pages_set_window(&dt.pages, dt.width, dt.height, dt.pixel_w, dt.pixel_h, dt.scale, dt.safe);
}

static void dt_on_resized(const LnvWindowEventData *w)
{
    const float before_w = dt.width, before_h = dt.height;
    dt.width = (float)w->width;
    dt.height = (float)w->height;
    dt.pixel_w = (uint32_t)w->pixel_width;
    dt.pixel_h = (uint32_t)w->pixel_height;
    if (before_w > 0.0f && (before_w != dt.width || before_h != dt.height)) {
        dt_pages_log(&dt.pages, "大小变成 %.4g × %.4g", (double)dt.width, (double)dt.height);
        if ((before_w > before_h) != (dt.width > dt.height)) {
            dt.turns += 1u;
            if (dt.turns >= 2u) dt_pages_done(&dt.pages, DT_STEP_TURNED);
        } else {
            dt_pages_done(&dt.pages, DT_STEP_SPLIT);
        }
    }
    dt_look_at_window(true);
}

/* The user can touch the program, and the display has used nothing that was drawn: the glass is black (KI-2281). Whose fault that is, a line of
 * the system's in the same window tells: if it cannot be seen either, the system has not connected the window. */
#define DT_DARK_MS 3000u
static void dt_look_dark(void *user)
{
    LNV_UNUSED(user);
    if (!dt.pages_made || dt.seen || dt.words || dt.left_ns != 0) return;
    dt.dark = dt.words = true;
    dt_report_line(&dt.report, "可以操作 %u 秒了，屏幕一张都没有用上；放了一行系统自己的字", DT_DARK_MS / 1000u);
    dt_device_words(lnv_window_platform(dt.win), "这一行是系统自己的字。\n看得见它、看不见别的，就是 Lunivect 画的没有上屏。");
}

static bool dt_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    if (!dt.pages_made) return false;
#if defined(DT_COMPUTER)
    if (dt.computer) {
        dt_desk_program_event(ev);
        /* The other windows belong to this one. */
        if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED && ev->window_id == lnv_window_id(dt.win)) lnv_app_quit(app);
        if (ev->window_id != 0u && ev->window_id != lnv_window_id(dt.win)) return false;
    }
#endif
    dt_sound_event(&dt.pages, ev);
    switch (ev->type) {
    case LNV_EVENT_WILL_ENTER_BACKGROUND:
        dt.left_ns = ev->timestamp_ns;
        dt_film_rest(&dt.pages.sound.seen);
        dt_film_rest(&dt.pages.color.seen);
        dt_pages_log(&dt.pages, "离开");
        dt_report_mark(&dt.report, DT_MARK_BACKGROUND);
        break;
    case LNV_EVENT_WILL_ENTER_FOREGROUND:
        dt.back_ns = ev->timestamp_ns;
        dt.seen = false;
        dt_report_mark(&dt.report, DT_MARK_ACTIVE);
        if (dt.left_ns != 0) {
            dt.returns += 1u;
            dt_pages_log(&dt.pages, "回来，离开了 %.1f 秒", (double)(dt.back_ns - dt.left_ns) / 1e9);
            dt_pages_done(&dt.pages, dt.returns == 1u ? DT_STEP_LEFT : DT_STEP_LOCKED);
        }
        dt.left_ns = 0;
        break;
    case LNV_EVENT_DID_ENTER_BACKGROUND: dt_report_line(&dt.report, "已经在后台"); break;
    case LNV_EVENT_DID_ENTER_FOREGROUND: dt_report_line(&dt.report, "已经在前台"); break;
    case LNV_EVENT_WINDOW_FOCUS_GAINED:                        /* also after Siri has turned VoiceOver on */
        dt_pages_log(&dt.pages, "可以操作了");
        if (!dt_device_after(DT_DARK_MS, dt_look_dark, NULL)) {
            dt.dark_ns = lnv_time_now_ns() + DT_DARK_MS * LNV_NS_PER_MS;
            dt_ticks();
        }
        dt_voice_tell(&dt.pages);
        break;
    case LNV_EVENT_WINDOW_FOCUS_LOST: dt_pages_log(&dt.pages, "暂时不能操作"); break;
    case LNV_EVENT_SURFACE_CREATED: dt_report_line(&dt.report, "画面的表面建好"); break;
    case LNV_EVENT_SURFACE_DESTROYED: dt_pages_log(&dt.pages, "画面的表面没了"); break;
    case LNV_EVENT_WINDOW_SCALE_CHANGED: dt.scale = ev->u.window.scale; break;
    case LNV_EVENT_WINDOW_RESIZED: dt_on_resized(&ev->u.window); break;
    case LNV_EVENT_INSETS_CHANGED: dt_look_at_window(false); break;
    case LNV_EVENT_POINTER_DOWN:
    case LNV_EVENT_POINTER_MOVE:
        if (ev->timestamp_ns > dt.touched_ns) dt.touched_ns = ev->timestamp_ns;
        dt.heard_ns = lnv_time_now_ns();
        break;
    case LNV_EVENT_OPEN_FILES:
    case LNV_EVENT_FILE_DIALOG: dt_system_event(&dt.pages, ev); break;
    case LNV_EVENT_SYSTEM_PREFS_CHANGED:
    case LNV_EVENT_LOCALE_CHANGED:
        dt.locales += 1u;
        dt_system_tell(&dt.pages);
        break;
    case LNV_EVENT_THEME_CHANGED: dt_pages_log(&dt.pages, "系统换了深浅色"); break;
    case LNV_EVENT_LOW_MEMORY: dt_pages_log(&dt.pages, "系统说内存不够"); break;
    case LNV_EVENT_GPU_DEVICE_LOST:
        dt_pages_log(&dt.pages, "显卡设备丢失");
        dt_color_lost(&dt.pages, true);
        break;
    case LNV_EVENT_GPU_DEVICE_RESTORED:
        dt_pages_log(&dt.pages, "显卡设备恢复");
        dt_color_lost(&dt.pages, false);
        break;
    case LNV_EVENT_TERMINATING: dt_report_mark(&dt.report, DT_MARK_END); break;
    default: break;
    }
    return false;
}

/* For the film, which wants a picture with each frame. The layout covers all of the window. */
static bool dt_on_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    const bool main_one = fr->window == dt.win, ours = dt.pages_made && main_one;
    const bool sounds = ours && dt_sound_frame(&dt.pages, fr->frame_number, fr->present_time_ns);
    const bool shines = ours && dt_color_frame(&dt.pages, fr->frame_number, fr->present_time_ns);
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    const uint32_t at = (uint32_t)(fr->frame_number % LNV_ARRAY_COUNT(dt.drawn));
    LNV_UNUSED(user);
    if (main_one) {
        dt.drawn[at].frame = fr->frame_number;
        /* Of real fingers only, and if this frame is because of them: where nothing can be seen of a touch, none is drawn. */
        dt.drawn[at].touched_ns = !dt.self_test && fr->present_time_ns - dt.heard_ns < 50 * LNV_NS_PER_MS ? dt.touched_ns : 0;
        dt.touched_ns = 0;
    }
    if (ours && dt.pages.page == DT_PAGE_COLOR) dt_tell_colors();
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = fr->target;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = fr->scale;
    rt.time_ns = fr->present_time_ns;
    rt.encoding = fr->encoding;                                /* the target has more colours on one of the pages: RFC-0055 */
    rt.headroom = fr->headroom;
    if (lnv_render2d_begin(lnv_app_render2d(app), &rt, &canvas) == LNV_OK) (void)lnv_render2d_end(lnv_app_render2d(app), canvas, fr->cmd);
    return sounds || shines;
}

static void dt_on_tick(LnvApp *app, int64_t now_ns, void *user)
{
    LNV_UNUSED(app);
    LNV_UNUSED(user);
    if (!dt.pages_made) return;
    if (dt.dark_ns != 0 && now_ns >= dt.dark_ns) {
        dt.dark_ns = 0;
        dt_look_dark(NULL);
        dt_ticks();
    }
    if (dt.sound_ticks) dt_sound_tick(&dt.pages, now_ns);
    dt_voice_look(&dt.pages);
}

/* Something plays: from now on somebody looks after it, also in the background. */
static void dt_on_ticks(void *user)
{
    LNV_UNUSED(user);
    dt.sound_ticks = true;
    dt_ticks();
}

static const char *dt_on_share(void *user)
{
    LnvResult r;
    LNV_UNUSED(user);
    dt_report_line(&dt.report, "导出");
    r = dt_device_share(lnv_window_platform(dt.win), lnv_strbuf_cstr(&dt.report.path));
    if (r == LNV_OK) return "";
    dt_report_line(&dt.report, "导出失败：%s", lnv_result_name(r));
    return "这里没有分享面板。文件在上面说的文件夹里。";
}

/* ==== --self-test ============================================================================ */

#define DT_PATIENCE_MS 240000u          /* a simulator on a busy machine takes minutes to open another program */
#define DT_STUCK_NS (120 * LNV_NS_PER_SEC)

static void dt_say(const char *what, const char *name)
{
#if defined(LNV_PLATFORM_ANDROID)
    (void)__android_log_print(ANDROID_LOG_INFO, "LunivectTest", "DEVICE-TEST %s %s", what, name);     /* nobody has its output there */
#else
    printf("DEVICE-TEST %s %s\n", what, name);
    (void)fflush(stdout);
#endif
}

static void dt_expect(bool good, const char *what)
{
    dt_report_line(&dt.report, "自检：%s：%s", what, good ? "对" : "不对");
    if (good) return;
    dt.problems += 1u;
    dt_say("problem", what);
}

/* True: it is so, or has not come in `most_ms`. Else the step comes again soon. */
static bool dt_until(bool so, uint32_t most_ms)
{
    if (so || dt.waited_ms >= most_ms) return true;
    dt.wait_ms = 100u;
    dt.waited_ms += 100u;
    return false;
}

/* The picture `name` can be taken. Once more in 200 ms if nobody has said yet that it has been. */
static bool dt_shot(const char *name)
{
    LnvStrBuf go;
    LnvFileInfo info = lnv_file_info_default();
    bool named, there;
    if (!dt.hold) return true;
    lnv_strbuf_init(&go, lnv_context_allocator(dt.ctx));
    named = lnv_strbuf_appendf(&go, "%s/go-%s", lnv_strbuf_cstr(&dt.folder), name) == LNV_OK;
    if (named && dt.waited_ms == 0u) (void)lnv_fs_remove(lnv_strbuf_cstr(&go));     /* one from the last run is not an answer */
    if (dt.waited_ms == 0u) dt_say("shot", name);
    there = !named || lnv_fs_stat(lnv_strbuf_cstr(&go), 0u, &info) == LNV_OK;
    lnv_strbuf_destroy(&go);
    if (there || dt.waited_ms >= DT_PATIENCE_MS) return true;
    dt.wait_ms = 200u;
    dt.waited_ms += 200u;
    return false;
}

static LnvVec2 dt_in(LnvNode node, float x, float y)
{
    const LnvRect b = lnv_node_window_bounds(dt.ui, node);
    return lnv_vec2(b.x + b.w * x, b.y + b.h * y);
}

typedef enum DtTouches { DT_TOUCHES_HOLD, DT_TOUCHES_CANCEL, DT_TOUCHES_PINCH, DT_TOUCHES_SPREAD, DT_TOUCHES_LIST } DtTouches;

static void dt_touches(DtTouches part)
{
    const LnvPlatformWindow *w = lnv_window_platform(dt.win);
    LnvVec2 at[DT_TOUCHES];
    const LnvNode list = lnv_ui_find(dt.ui, lnv_ui_root(dt.ui), "list");
    uint32_t i;
    LnvResult r = LNV_OK;
    if (part == DT_TOUCHES_HOLD) {                         /* two on the pad, and they stay there for the picture */
        at[0] = dt_in(dt.pages.pad, 0.15f, 0.8f);
        at[1] = dt_in(dt.pages.pad, 0.85f, 0.8f);
        r = dt_device_touch(w, DT_TOUCH_DOWN, at, 2u);
        for (i = 1u; i <= 20u && r == LNV_OK; ++i) {
            at[0] = dt_in(dt.pages.pad, 0.15f + 0.01f * (float)i, 0.8f - 0.02f * (float)i);
            at[1] = dt_in(dt.pages.pad, 0.85f - 0.01f * (float)i, 0.8f - 0.02f * (float)i);
            r = dt_device_touch(w, DT_TOUCH_MOVE, at, 2u);
        }
        dt_expect(r == LNV_OK, "把两根手指放上去");
    } else if (part == DT_TOUCHES_CANCEL) {                  /* one is lifted, one taken away by the system */
        at[0] = dt_in(dt.pages.pad, 0.35f, 0.4f);
        at[1] = dt_in(dt.pages.pad, 0.65f, 0.4f);
        dt_expect(dt.pages.fingers.most == 2u && dt.pages.fingers.down == 2u, "两根手指都到了");
        dt_expect(dt.pages.fingers.finger[0].count > 60u, "一帧里的四个位置都到了");
        (void)dt_device_touch(w, DT_TOUCH_CANCEL, at, 2u);
    } else if (part == DT_TOUCHES_PINCH) {                  /* apart, on the picture */
        at[0] = dt_in(dt.pages.zoom, 0.45f, 0.5f);
        at[1] = dt_in(dt.pages.zoom, 0.55f, 0.5f);
        dt_expect(dt.pages.fingers.down == 0u && dt.pages.fingers.cancelled == 2u, "取消以后没有手指留下");
        (void)dt_device_touch(w, DT_TOUCH_DOWN, at, 2u);
    } else if (part == DT_TOUCHES_SPREAD) {
        const float n = (float)dt.moves;
        at[0] = dt_in(dt.pages.zoom, 0.45f - 0.015f * n, 0.5f - 0.01f * n);
        at[1] = dt_in(dt.pages.zoom, 0.55f + 0.015f * n, 0.5f + 0.01f * n);
        (void)dt_device_touch(w, DT_TOUCH_MOVE, at, 2u);
        if (dt.moves == 20u) (void)dt_device_touch(w, DT_TOUCH_UP, at, 2u);
    } else {                                  /* the list, and it goes on by itself */
        dt_expect(dt.pages.pinches == 1u && dt.pages.zoom_scale > 1.5f, "双指放大");
        at[0] = dt_in(list, 0.5f, 0.9f);
        (void)dt_device_touch(w, DT_TOUCH_DOWN, at, 1u);
        for (i = 1u; i <= 10u; ++i) {
            at[0] = dt_in(list, 0.5f, 0.9f - 0.07f * (float)i);
            (void)dt_device_touch(w, DT_TOUCH_MOVE, at, 1u);
        }
        (void)dt_device_touch(w, DT_TOUCH_UP, at, 1u);
    }
}

/* The keyboard. False: it is through. */
static bool dt_type_on(void)
{
    static DtTypingStep now;
    if (now.done) {
        static bool compared;
        dt.wait_ms = 16u;
        dt.pages.probed = true;
        if (!compared) compared = !dt_delete_frame(&dt.pages, lnv_window_platform(dt.win), dt_expect);
        else dt.pages.probed = dt_probe_frame(&dt.pages, dt_expect);
        return dt.pages.probed;
    }
    if (now.shot != NULL) {
        if (!dt_shot(now.shot)) return true;
    } else if (now.until_covered) {                        /* it is there, and stands still */
        const bool still = dt.covered > 0.0f && dt.covered == dt.covered_before;
        dt.covered_before = dt.covered;
        if (!dt_until(still, 6000u)) return true;
    } else if (now.until_free) {
        if (!dt_until(dt.covered == 0.0f, 10000u)) return true;
    }
    if (dt.typing == 0u) dt_say("keyboard", "asked for");  /* what the system says after this is about its keyboard */
    dt.waited_ms = 0u;
    now = dt_typing_step(&dt.pages, dt.typing, dt.covered, dt_expect);
    dt.wait_ms = now.wait_ms != 0u ? now.wait_ms : 1u; /* nothing is the end of it all */
    dt.typing += 1u + now.skip;
    return true;
}

/* The page for the system. False: it is through. */
static bool dt_system_on(void)
{
    static DtSystemStep now;
    static uint32_t step, waited;
    LnvStrBuf file;
    if (now.shot != NULL) {
        if (!dt_shot(now.shot)) return true;
        dt.waited_ms = 0u;
    }
    lnv_strbuf_init(&file, lnv_context_allocator(dt.ctx));
    (void)lnv_strbuf_appendf(&file, "%s/lunivect-self-test.txt", lnv_strbuf_cstr(&dt.folder));
    now = dt_system_step(&dt.pages, step, waited, lnv_strbuf_cstr(&file), dt_expect);
    lnv_strbuf_destroy(&file);
    waited = now.stay ? waited + now.wait_ms : 0u;
    if (!now.stay) step += 1u;
    dt.wait_ms = now.wait_ms != 0u ? now.wait_ms : 1u; /* nothing is the end of it all */
    return !now.done;
}

/* The page for sound. False: it is through. */
static bool dt_sound_on(void)
{
    static DtSystemStep now;
    static uint32_t step, waited;
    if (now.shot != NULL && !dt_shot(now.shot)) return true;
    dt.waited_ms = 0u;
    now = dt_sound_step(&dt.pages, step, waited, dt_expect);
    waited = now.stay ? waited + now.wait_ms : 0u;
    if (!now.stay) step += 1u;
    dt.wait_ms = now.wait_ms != 0u ? now.wait_ms : 1u; /* nothing is the end of it all */
    return !now.done;
}

/* The page for colours. False: it is through. */
static bool dt_color_on(void)
{
    static DtSystemStep now;
    static uint32_t step, waited;
    if (now.shot != NULL && !dt_shot(now.shot)) return true;
    dt.waited_ms = 0u;
    now = dt_color_step(&dt.pages, step, waited, dt_expect);
    waited = now.stay ? waited + now.wait_ms : 0u;
    if (!now.stay) step += 1u;
    dt.wait_ms = now.wait_ms != 0u ? now.wait_ms : 1u; /* nothing is the end of it all */
    return !now.done;
}

/* The page for those who listen. False: it is through. */
static bool dt_voice_on(void)
{
    static const DtReader reader = {dt_device_hear, dt_device_type, dt_device_plain_begin, dt_device_plain_end};
    static DtSystemStep now;
    static uint32_t step, waited;
    if (now.shot != NULL && !dt_shot(now.shot)) return true;
    dt.waited_ms = 0u;
    now = dt_voice_step(&dt.pages, &reader, step, waited, dt_expect);
    waited = now.stay ? waited + now.wait_ms : 0u;
    if (!now.stay) step += 1u;
    dt.wait_ms = now.wait_ms != 0u ? now.wait_ms : 1u; /* nothing is the end of it all */
    return !now.done;
}

/* For --page: where a page begins, and where the next one does. */
static const struct {
    const char *name;
    uint32_t first, after;
} k_only[] = {{"draw", 3u, 8u},    {"touch", 8u, 16u},  {"typing", 16u, 18u}, {"system", 18u, 20u},
              {"sound", 20u, 22u}, {"color", 22u, 24u}, {"voice", 24u, 26u},  {"life", 26u, 38u}};
#define DT_STEPS_OVER 100u

/* A computer has not all of the pages, and one of its own. The first step is not in the list: every step is followed by the next that is. */
#define DT_STEP_DESK 40u
static const uint8_t k_computer_step[] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 40u, 41u, 20u, 21u, 22u, 23u, 42u, 43u, 44u, 45u, 46u, 38u, 39u, DT_STEPS_OVER};
static uint32_t dt_step_after(uint32_t step)
{
    uint32_t i;
    if (!dt.computer) return step + 1u;
    if (step == 0u) return k_computer_step[0];
    for (i = 0u; i + 1u < LNV_ARRAY_COUNT(k_computer_step); ++i) if (k_computer_step[i] == step) return k_computer_step[i + 1u];
    return DT_STEPS_OVER;
}

/* The page for a computer. False: it is through. */
static bool dt_desk_on(void)
{
#if defined(DT_COMPUTER)
    static DtSystemStep now;
    static uint32_t step, waited;
    now = dt_desk_program_step(step, waited, dt_expect);
    waited = now.stay ? waited + now.wait_ms : 0u;
    if (!now.stay) step += 1u;
    dt.wait_ms = now.wait_ms != 0u ? now.wait_ms : 1u;
    return !now.done;
#else
    return false;
#endif
}

#if defined(DT_COMPUTER)
/* The file that says which build has looked at itself on this computer: opened again, it does not do so again. */
#define DT_CHECKED_NAME "checked"
static bool dt_checked(bool now)
{
    LnvStrBuf path;
    void *text = NULL;
    size_t len = 0u;
    bool yes = false;
    lnv_strbuf_init(&path, lnv_default_allocator());
    if (dt.device.build[0] != '\0' && lnv_strbuf_appendf(&path, "%s/" DT_CHECKED_NAME, lnv_strbuf_cstr(&dt.folder)) == LNV_OK) {
        if (now) yes = lnv_fs_write_all(lnv_strbuf_cstr(&path), dt.device.build, strlen(dt.device.build), 0u) == LNV_OK;
        else if (lnv_fs_read_all(lnv_native_file_system(), lnv_strbuf_cstr(&path), lnv_default_allocator(), 4096u, &text, &len) == LNV_OK) {
            yes = len == strlen(dt.device.build) && memcmp(text, dt.device.build, len) == 0;
            lnv_free(lnv_default_allocator(), text, len + 1u, 1u);
        }
    }
    lnv_strbuf_destroy(&path);
    return yes;
}

static void dt_hide(void *user, const char *name)
{
    LNV_UNUSED(user);
    dt_report_hide(name);
}

static void dt_title(const char *title) { (void)lnv_platform_window_set_title(lnv_window_platform(dt.win), title); }
#endif

/* It has looked at itself, and now it is somebody's turn. */
static void dt_by_hand(void)
{
#if defined(DT_COMPUTER)
    char text[160];
    (void)snprintf(text, sizeof(text), dt.problems == 0u ? "自检做完了，0 处不对。现在请你来。" : "自检做完了，%u 处不对，已经记下。现在请你来。", dt.problems);
    dt_desk_head(&dt.pages, text);
    dt_title("Lunivect Test");
    dt.self_test = false;
    (void)dt_checked(true);
    dt_sound_hush_over(&dt.pages);
    (void)lnv_platform_set_keep_awake(lnv_app_platform(dt.app), LNV_KEEP_AWAKE_OFF);
    dt_pages_open(&dt.pages, DT_PAGE_DESK);
#endif
}

/* KI-297: Arabic in Latin letters is written from left to right. "-": back to that of the system. */
static const struct {
    const char *tag, *what;
    LnvLocaleTextDirection way;
} k_locale[] = {{"ar-Latn-EG", "换语言：用拉丁字母写的阿拉伯文从左往右", LNV_LOCALE_DIRECTION_LTR},
                {"ar-EG", "换语言：阿拉伯文从右往左", LNV_LOCALE_DIRECTION_RTL},
                {"-", "换语言：回到系统的", LNV_LOCALE_DIRECTION_LTR}};

/* The system can run the display slower than it can go although the window has asked for all of it (KI-2275: one tablet gives 60 of 120). The
 * program has kept up then if it is as fast as that. */
static bool dt_shared_display(void)
{
    LnvDisplayInfo now;
    memset(&now, 0, sizeof(now));
    if (dt.pages.frames_full || lnv_platform_display_info(lnv_app_platform(dt.app), 0u, &now) != LNV_OK || now.refresh_rate <= 0.0f ||
        now.refresh_rate + 1.0f >= (float)dt.pages.max_fps) {
        return false;
    }
    dt_report_line(&dt.report, "自检：系统现在只给 %.0f 帧/秒，屏幕最高 %u", (double)now.refresh_rate, dt.pages.max_fps);
    dt_expect(dt_frames_at(&dt.pages.frames, now.refresh_rate), "画得和系统给的一样快");
    return true;
}

/* One step after the other. It says in wait_ms how long nothing is asked before the next one. False: that was the last. */
static bool dt_next_step(void)
{
    const LnvPlatformWindow *w = lnv_window_platform(dt.win);
    LnvAppCounters counters;
    bool stays = false;
    dt.wait_ms = 100u;
    lnv_app_counters(dt.app, &counters);
    switch (dt.step) {
    case 0u: dt.wait_ms = 1000u; break;                       /* the system's animation of opening it is over */
    case 1u: stays = !dt_shot("device"); break;
    case 2u: dt.wait_ms = 500u; break;
    case 3u:
        dt.frames_before = counters.frames;
        dt.wait_ms = 1500u;
        break;
    case 4u:
        dt_expect(dt.first_shown, "画出了第一帧");
        /* To ask is itself a frame: lnv_ui_post has the interface looked at, and that is drawn. */
        dt_report_line(&dt.report, "静止 1.5 秒：画了 %u 帧，其中 1 帧是自检自己要的", (unsigned)(counters.frames - dt.frames_before));
        dt_expect(counters.frames - dt.frames_before <= 1u, "静止时一帧都不画");
        dt_pages_open(&dt.pages, DT_PAGE_DRAW);
        break;
    case 5u: stays = !dt_until(dt.pages.frames_done, 20000u); break;
    case 6u: {
        DtPace pace;
        if (dt.drawables == 0u) {
            DtDevice device;
            const char *excuse;
            dt_device_read(&device);
            excuse = dt_pages_excuse(&device);
            dt_expect(dt.pages.frames_done, "动画一直在画");
            if (excuse != NULL) dt_report_line(&dt.report, "自检：帧数不算对错：%s", excuse);
            else if (!dt_shared_display()) dt_expect(dt.pages.frames_full, "画得和屏幕一样快");
            /* And once more with one picture more or less for the layer: is it faster then, and how much later is everything seen? */
            if (dt_device_pace(w, &pace) == LNV_OK && dt_device_pace_begin(w, pace.drawables == 2u ? 3u : 2u) == LNV_OK) {
                dt.drawables = pace.drawables;
                dt_pages_open(&dt.pages, DT_PAGE_DRAW);
                dt.step = 4u;
            }
        } else {
            (void)dt_device_pace_begin(w, dt.drawables);
        }
        break;
    }
    case 7u: stays = !dt_shot("draw"); break;
    case 8u:
        dt_pages_open(&dt.pages, DT_PAGE_TOUCH);
        dt.wait_ms = 500u;
        break;
    case 9u: dt_touches(DT_TOUCHES_HOLD); dt.wait_ms = 300u; break;
    case 10u: stays = !dt_shot("touch"); break;
    case 11u: dt_touches(DT_TOUCHES_CANCEL); dt.wait_ms = 300u; break;
    case 12u: dt_touches(DT_TOUCHES_PINCH); break;
    case 13u:                                                  /* a finger moves from frame to frame, not all at once */
        dt.moves += 1u;
        dt_touches(DT_TOUCHES_SPREAD);
        dt.wait_ms = dt.moves < 20u ? 16u : 300u;
        stays = dt.moves < 20u;
        break;
    case 14u: dt_touches(DT_TOUCHES_LIST); dt.wait_ms = 1500u; break;
    case 15u: stays = !dt_shot("touched"); break;
    case 16u:
        dt_pages_open(&dt.pages, DT_PAGE_TYPE);
        dt.wait_ms = 500u;
        break;
    case 17u: stays = dt_type_on(); break;
    case 18u:
        dt_pages_open(&dt.pages, DT_PAGE_SYSTEM);
        dt.wait_ms = 500u;
        break;
    case 19u: stays = dt_system_on(); break;
    case 20u:
        dt_pages_open(&dt.pages, DT_PAGE_SOUND);
        dt.wait_ms = 500u;
        break;
    case 21u: stays = dt_sound_on(); break;
    case 22u:
        dt_pages_open(&dt.pages, DT_PAGE_COLOR);
        dt.wait_ms = 500u;
        break;
    case 23u: stays = dt_color_on(); break;
    case 24u:
        dt_pages_open(&dt.pages, DT_PAGE_VOICE);
        dt.wait_ms = 500u;
        break;
    case 25u: stays = dt_voice_on(); break;
    case 26u:
        dt.turns = 0u;
        dt_pages_open(&dt.pages, DT_PAGE_LIFE);
        break;
    case 27u:
    case 30u: dt.turns_before = dt.turns; dt.turn = dt_device_turn(w, dt.width < dt.height); break;
    case 28u:
    case 31u:
        stays = !dt_until(dt.turns != dt.turns_before || dt.turn != LNV_OK || dt_device_turn_refused(), 10000u);
        if (!stays) dt.wait_ms = 1000u;                       /* the system's animation */
        break;
    case 29u: stays = !dt_shot("turned"); break;
    case 32u:
        if (dt.turn != LNV_OK || dt_device_turn_refused()) {
            dt_report_line(&dt.report, "自检：这个系统不让程序自己转方向，要用手转");
        } else {
            dt_expect(dt.turns == 2u && dt.pages.step[DT_STEP_TURNED], "转过来，再转回去");
        }
        dt.returns_before = dt.returns;
        if (dt.hold) dt_say("away", "now");
        break;
    case 33u:                                                  /* tools/ios/device_test.py opens another program, then this one */
        stays = !dt_until(!dt.hold || dt.returns != dt.returns_before, DT_PATIENCE_MS);
        if (!stays) dt.wait_ms = 1500u;
        break;
    case 34u:
        stays = dt.hold && !dt_until(dt.returns == dt.returns_before + 1u && dt.back_ns == 0 && (!dt.pages.sound.music_on || dt.pages.sound.done[DT_SOUND_LOCKED]),
                                     DT_STEP_PATIENCE_MS);
        if (stays) break;
        if (dt.hold) dt_expect(dt.returns == dt.returns_before + 1u && dt.back_ns == 0, "去后台再回来，又画出来了");
        if (dt.hold && dt.pages.sound.music_on) dt_expect(dt.pages.sound.done[DT_SOUND_LOCKED], "在后台音乐没有停");
        break;
    case 35u:
        dt.locales_before = dt.locales;
        if (dt.locale == 0u) {
            LnvStrBuf now;
            uint32_t count = 0u;
            lnv_strbuf_init(&now, lnv_default_allocator());
            if (lnv_platform_preferred_locales(lnv_app_platform(dt.app), &now, &count) != LNV_OK ||
                snprintf(dt.locale_was, sizeof(dt.locale_was), "%s", lnv_strbuf_cstr(&now)) >= (int)sizeof(dt.locale_was)) {
                dt.locale_was[0] = '\0';
            }
            lnv_strbuf_destroy(&now);
        }
        if (dt.hold && dt_device_takes_locale()) dt_say("locale", k_locale[dt.locale].tag);
        else dt.step = 36u;
        break;
    case 36u: {
        LnvStrBuf now;
        uint32_t count = 0u;
        const LnvLocaleTextDirection way = lnv_platform_default_text_direction(lnv_app_platform(dt.app));
        bool good;
        lnv_strbuf_init(&now, lnv_default_allocator());
        good = lnv_platform_preferred_locales(lnv_app_platform(dt.app), &now, &count) == LNV_OK && dt.locales != dt.locales_before &&
               (k_locale[dt.locale].tag[0] == '-' ? strcmp(lnv_strbuf_cstr(&now), dt.locale_was) == 0
                                                  : strcmp(lnv_strbuf_cstr(&now), k_locale[dt.locale].tag) == 0 && way == k_locale[dt.locale].way);
        stays = !dt_until(good, DT_STEP_PATIENCE_MS);
        if (!stays) {
            dt_report_line(&dt.report, "语言：换成 %s，系统说 %s，%s", k_locale[dt.locale].tag, lnv_strbuf_cstr(&now), way == LNV_LOCALE_DIRECTION_RTL ? "从右往左" : "从左往右");
            dt_expect(good, k_locale[dt.locale].what);
            dt.locale += 1u;
            if (dt.locale < LNV_ARRAY_COUNT(k_locale)) dt.step = 34u;
        }
        lnv_strbuf_destroy(&now);
        break;
    }
    case 37u: stays = !dt_shot("life"); break;
    case 38u:
        dt_pages_open(&dt.pages, DT_PAGE_RESULT);
        dt.wait_ms = 500u;
        break;
    case 39u: stays = !dt_shot("result"); break;
    case DT_STEP_DESK: dt_pages_open(&dt.pages, DT_PAGE_TYPE); dt.wait_ms = 500u; break;
    case DT_STEP_DESK + 1u: stays = !dt_shot("typing"); break;
    case DT_STEP_DESK + 2u: dt_pages_open(&dt.pages, DT_PAGE_VOICE); dt.wait_ms = 500u; break;
    case DT_STEP_DESK + 3u: stays = !dt_shot("voice"); break;
    case DT_STEP_DESK + 4u: dt_pages_open(&dt.pages, DT_PAGE_DESK); dt.wait_ms = 500u; break;
    case DT_STEP_DESK + 5u: stays = !dt_shot("desk"); break;
    case DT_STEP_DESK + 6u: stays = dt_desk_on(); break;
    default: {
        char text[48];
        dt_expect(!dt.dark, "程序在前面时，屏幕用上了画的东西");
        if (snprintf(text, sizeof(text), "%u problems", dt.problems) <= 0) text[0] = '\0';
        dt_report_line(&dt.report, "自检结束：%u 处不对", dt.problems);
        dt_say("done", text);
        if (dt.stays) dt_by_hand();
        else lnv_app_quit(dt.app);
        return false;
    }
    }
    if (!stays) {
        dt.step = dt.only != 0u && dt.step == 0u                              ? k_only[dt.only - 1u].first
                : dt.only != 0u && dt.step + 1u == k_only[dt.only - 1u].after ? DT_STEPS_OVER : dt_step_after(dt.step);
        dt.waited_ms = 0u;
    }
    /* Nobody touches it for minutes, and a phone that locks itself stays where it is. The page for the system lets it do so: every time. */
    (void)lnv_platform_set_keep_awake(lnv_app_platform(dt.app), LNV_KEEP_AWAKE_DISPLAY);
    return true;
}

static void dt_step_now(void *user)
{
    LNV_UNUSED(user);
    if (!dt_next_step()) dt.wait_ms = 0u;
    lnv_semaphore_post(&dt.stepped, 1u);
}

/* A turn of the program has taken what the last step did. The next one is after this turn and not within it, where nothing from outside comes:
 * what it types would be behind the step that looks for it, and a screen reader is told nothing during an update. */
static void dt_step_on_ui(LnvUi *ui, void *user)
{
    LNV_UNUSED(ui);
    if (!dt_device_later(dt_step_now, user)) dt_step_now(user);
}

/* Waits where the program itself must not: while nothing changes it sleeps, and that is one of the things to look at. */
static void dt_step_thread(void *user)
{
    uint32_t step;
    LNV_UNUSED(user);
    do {
        lnv_sleep_ns((int64_t)(dt.wait_ms + 1u) * LNV_NS_PER_MS);
        step = dt.step;
        if (lnv_ui_post(dt.ui, dt_step_on_ui, NULL) != LNV_OK) return;
        if (lnv_semaphore_wait_timeout(&dt.stepped, DT_STUCK_NS) == LNV_OK) continue;
        dt_report_line(&dt.report, "自检停在第 %u 步，两分钟没有动静：屏幕锁了，或者程序在后台", step);
        lnv_semaphore_wait(&dt.stepped);
        dt_report_line(&dt.report, "自检又往下走了");
    } while (dt.wait_ms != 0u);
}

/* ==== The program ============================================================================ */

/* What the window has now; from here on events tell. */
static void dt_first_size(void)
{
    const LnvPlatformWindow *w = lnv_window_platform(dt.win);
    int32_t width = 0, height = 0, pixel_w = 0, pixel_h = 0;
    lnv_platform_window_size(w, &width, &height);
    lnv_platform_window_pixel_size(w, &pixel_w, &pixel_h);
    dt.width = (float)width;
    dt.height = (float)height;
    dt.pixel_w = (uint32_t)pixel_w;
    dt.pixel_h = (uint32_t)pixel_h;
    dt.scale = lnv_platform_window_content_scale(w);
    dt_look_at_window(true);
}

static LnvResult dt_make(void *user, LnvApp **out_app)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvGpuCaps caps;
    LnvResult r;
    bool by_file = false;
    LNV_UNUSED(user);
    dt_device_read(&dt.device);
    if (dt.bench == NULL && dt.device.bench[0] != '\0') dt.bench = dt.device.bench;
    lnv_strbuf_init(&dt.folder, lnv_default_allocator());
    lnv_strbuf_init(&dt.keep, lnv_default_allocator());
    if (dt_device_documents(&dt.folder) == LNV_OK) {
#if defined(DT_OWN_FOLDER)
        by_file = dt_report_asked(lnv_strbuf_cstr(&dt.folder));
        if (by_file) dt.self_test = true;
#endif
#if defined(DT_COMPUTER)
        dt.computer = dt.computer || dt_desk_is_one();
        dt_desk_names(dt_hide, NULL);
        /* Opened as any other program is: it looks at itself first, and then somebody goes on. */
        if (dt.computer && !dt.self_test && dt.bench == NULL && !dt_checked(false)) dt.self_test = dt.stays = true;
#endif
        (void)dt_report_open(&dt.report, lnv_default_allocator(), lnv_strbuf_cstr(&dt.folder));
        dt_device_catch_crashes(lnv_strbuf_cstr(&dt.report.path));
    }
    dt_report_mark(&dt.report, DT_MARK_ACTIVE);
    dt.sink = lnv_log_sink_init();
    dt.sink.write = dt_on_log;
    dt.sink.min_level = LNV_LOG_TRACE;   /* dt_on_log takes the times and the keyboard from it, and nothing else below a warning */
    cd.log = &dt.sink;
    r = lnv_context_create(&cd, &dt.ctx);
    if (r != LNV_OK) return r;
    ad.app_name = "Lunivect Test";
    ad.callbacks.event = dt_on_event;
    ad.callbacks.frame = dt_on_frame;
    r = lnv_app_create(dt.ctx, &ad, &dt.app);
    dt.app_ns = lnv_time_now_ns();
    if (r == LNV_OK) {
        wd.title = "Lunivect Test";
        wd.width = 430;
        wd.height = 880;
        wd.min_width = 320;
        wd.min_height = 320;
        wd.ui = true;
        if (dt.computer) {
            wd.width = 860;
            wd.height = 700;
            wd.min_width = 560;
            wd.min_height = 420;
            if (dt.stays) wd.title = "Lunivect Test：先自己检查，约一分钟，请先别动鼠标键盘";
        }
        r = lnv_window_create(dt.app, &wd, &dt.win);
        dt.window_ns = lnv_time_now_ns();
    }
    if (r == LNV_OK) {
        dt.ui = lnv_window_ui(dt.win);
        if (dt.bench != NULL) {
            dt_report_line(&dt.report, "构建 %s", dt.device.build);
            r = dt_measure_begin(dt.ctx, dt.app, dt.win, &dt.report, lnv_strbuf_cstr(&dt.folder), dt.bench);
            if (r == LNV_OK) *out_app = dt.app;
            else dt_report_line(&dt.report, "量不了：%s：%s", lnv_result_name(r), lnv_context_last_error(dt.ctx));
            return r;
        }
        r = dt_pages_create(dt.ctx, dt.ui, &dt.report, &dt.pages);
        dt.pages_ns = lnv_time_now_ns();
    }
    if (r == LNV_OK) r = lnv_window_set_present_callback(dt.win, dt_on_shown, NULL);
    if (r != LNV_OK) {
        dt_report_line(&dt.report, "开不起来：%s：%s", lnv_result_name(r), lnv_context_last_error(dt.ctx));
        return r;
    }
    if (lnv_folder_path(lnv_app_platform(dt.app), LNV_FOLDER_CONFIG, "org.lunivect.devicetest", &dt.keep) == LNV_OK &&
        lnv_fs_make_dir(lnv_strbuf_cstr(&dt.keep), LNV_FS_PARENTS) == LNV_OK) {
        LnvStrBuf film;
        lnv_strbuf_init(&film, lnv_default_allocator());
        if (lnv_strbuf_appendf(&film, "%s/film.mp4", lnv_strbuf_cstr(&dt.keep)) == LNV_OK) {
            dt_sound_set(&dt.pages, lnv_app_platform(dt.app), lnv_window_platform(dt.win), lnv_app_device(dt.app), lnv_strbuf_cstr(&film),
                         dt_device_film);
        }
        lnv_strbuf_destroy(&film);
        (void)lnv_strbuf_append_cstr(&dt.keep, "/last-file");
    } else {
        lnv_strbuf_clear(&dt.keep);
    }
    if (dt.keep.len != 0u) {
        LnvStrBuf film;
        lnv_strbuf_init(&film, lnv_default_allocator());
        if (lnv_folder_path(lnv_app_platform(dt.app), LNV_FOLDER_CONFIG, "org.lunivect.devicetest", &film) == LNV_OK &&
            lnv_strbuf_append_cstr(&film, "/hdr.mp4") == LNV_OK) {
            dt_color_set(&dt.pages, lnv_app_device(dt.app), lnv_strbuf_cstr(&film), dt_device_film_hdr);
        }
        lnv_strbuf_destroy(&film);
    }
    if (dt.pages.color.gpu == NULL) dt_color_set(&dt.pages, lnv_app_device(dt.app), NULL, NULL);
    if (dt.self_test) dt_sound_hush(&dt.pages);
    dt_system_set(&dt.pages, lnv_app_platform(dt.app), lnv_window_platform(dt.win), dt.keep.len != 0u ? lnv_strbuf_cstr(&dt.keep) : NULL);
    dt_voice_set(&dt.pages, dt_device_listens);
    dt.pages.opened = dt_on_page;
    dt.pages.share = dt_on_share;
    dt.pages.ticks = dt_on_ticks;
    dt.pages.colors = dt_on_colors;
    dt.pages.built_ms = &dt.all_built_ms;
    dt.pages_made = true;
    memset(&caps, 0, sizeof(caps));
    caps.size = (uint32_t)sizeof(caps);
    (void)lnv_gpu_device_caps(lnv_app_device(dt.app), &caps);
    dt_report_line(&dt.report, "构建 %s", dt.device.build);
    dt.pages.simulated = dt.device.simulated;
    dt_pages_set_device(&dt.pages, &dt.device, caps.device_name, dt.report.broke_off);
#if defined(DT_COMPUTER)
    if (dt.computer) {
        r = dt_desk_program_begin(dt.app, dt.win, &dt.pages, lnv_strbuf_cstr(&dt.folder));
        if (r == LNV_OK && !dt.self_test) dt_pages_open(&dt.pages, DT_PAGE_DESK);
    }
#endif
    dt_first_size();
    if (dt.self_test) {
        dt_report_line(&dt.report, "自检开始：%s，%s", by_file ? "有一个文件叫 self-test" : dt.stays ? "双击打开" : "启动参数", dt.hold ? "每页等着拍照" : "不等任何人");
        dt.wait_ms = 100u;
        r = lnv_semaphore_init(&dt.stepped, 0u);
        if (r == LNV_OK) r = lnv_thread_create(lnv_default_allocator(), dt_step_thread, NULL, "self-test", &dt.thread);
    }
    if (r == LNV_OK) *out_app = dt.app;
    return r;
}

static void dt_end(void *user, LnvApp *app)
{
    LNV_UNUSED(user);
    dt_report_mark(&dt.report, DT_MARK_END);
    dt.pages_made = false;
    if (dt.thread != NULL) {
        dt.wait_ms = 0u;                                       /* closed in the middle: it stops after what it waits for */
        lnv_semaphore_post(&dt.stepped, 1u);
        lnv_thread_join(dt.thread);
        lnv_semaphore_destroy(&dt.stepped);
    }
#if defined(DT_COMPUTER)
    if (dt.computer) dt_desk_program_end();
#endif
    if (dt.bench == NULL) dt_pages_destroy(&dt.pages);
    lnv_window_destroy(dt.win);
    if (dt.bench != NULL && !dt_measure_end()) dt.problems += 1u;
    lnv_app_destroy(app);
    lnv_context_destroy(dt.ctx);
    dt_report_close(&dt.report);
    lnv_strbuf_destroy(&dt.keep);
    lnv_strbuf_destroy(&dt.folder);
}

#if defined(LNV_PLATFORM_ANDROID)
int dt_main(int argc, char **argv)
#else
int main(int argc, char **argv)
#endif
{
    int i;
#if !defined(LNV_PLATFORM_IOS)
    LnvApp *app = NULL;
    LnvResult r;
#endif
    dt.main_ns = lnv_time_now_ns();
    if (dt_plain_main(argc, argv)) return 0;
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--self-test") == 0) dt.self_test = true;
        if (strcmp(argv[i], "--hold") == 0) dt.hold = true;
#if defined(DT_COMPUTER)
        if (strcmp(argv[i], "--desk") == 0) dt.computer = true;
#endif
        if (strcmp(argv[i], "--bench") == 0 && i + 1 < argc) dt.bench = argv[++i];
        if (strcmp(argv[i], "--page") == 0 && i + 1 < argc) {
            uint32_t k;
            for (k = 0u, ++i; k < LNV_ARRAY_COUNT(k_only); ++k) if (strcmp(argv[i], k_only[k].name) == 0) dt.only = k + 1u;
        }
    }
#if defined(LNV_PLATFORM_IOS)
    return lnv_ios_main(argc, argv, dt_make, dt_end, NULL) == LNV_OK ? 0 : 1;
#else
    r = dt_make(NULL, &app);
    if (r != LNV_OK) return 1;
    r = lnv_app_run(app);
    dt_end(NULL, app);
    return r == LNV_OK && dt.problems == 0u ? 0 : 1;
#endif
}
