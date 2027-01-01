/*
 * The pages of the device-test: see pages.h.
 * SPDX-License-Identifier: MIT
 */
#include "color.h"
#include "desk.h"
#include "sound.h"
#include "voice.h"
#include "system.h"
#include "typing.h"

#include "lunivect/render2d_text.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const unsigned char dt_layout[] = {
#include "device-test.lnvl.inc" /* the bytes of the file: embed.cmake */
};

static const char *const k_title[DT_PAGE_ALL] = {"这台设备", "画图", "触摸", "打字", "系统功能", "声音和视频", "颜色", "读屏", "前后台", "导出", "用手做", "全屏"};
/* Of a computer, in the order of the tabs. */
static const uint32_t k_computer[] = {DT_PAGE_DEVICE, DT_PAGE_DRAW, DT_PAGE_TYPE, DT_PAGE_SOUND, DT_PAGE_COLOR, DT_PAGE_VOICE, DT_PAGE_DESK, DT_PAGE_RESULT};

/* One for each finger. */
static const LnvColor8 k_color[DT_FINGERS] = {{229u, 72u, 77u, 255u},  {0u, 114u, 245u, 255u}, {46u, 158u, 91u, 255u}, {245u, 145u, 0u, 255u},
                                              {142u, 78u, 198u, 255u}, {0u, 162u, 199u, 255u}, {214u, 64u, 159u, 255u}, {120u, 120u, 120u, 255u},
                                              {153u, 105u, 60u, 255u}, {70u, 90u, 200u, 255u}};

/* ==== Values ================================================================================= */

static void dt_set(DtPages *p, const char *path, LnvValue v) { (void)lnv_store_set(p->store, path, &v); }
static void dt_set_text(DtPages *p, const char *path, const char *text) { dt_set(p, path, lnv_value_string(text, strlen(text))); }

static void dt_setf(DtPages *p, const char *path, const char *format, ...) LNV_PRINTF_FORMAT(3, 4);
static void dt_setf(DtPages *p, const char *path, const char *format, ...)
{
    char text[512];
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (n >= 0) dt_set_text(p, path, text);
}

void dt_pages_say(DtPages *p, const char *path, const char *text) { dt_set_text(p, path, text); }

/* The colour alone does not say it to somebody who listens. */
static void tell_tabs(const DtPages *p)
{
    char name[8];
    uint32_t i;
    for (i = 0u; i <= DT_PAGE_DESK; ++i) {
        (void)snprintf(name, sizeof(name), "tab%u", (unsigned)i);
        (void)lnv_node_set_state(p->ui, lnv_ui_find(p->ui, lnv_ui_root(p->ui), name), LNV_STATE_SELECTED, i == p->page);
    }
}

/* What Lunivect itself says is English unless the application has something else: the menu of a text field, and what a screen reader hears. */
static LnvResult speak_chinese(LnvUi *ui)
{
    static const LnvUiStringEntry words[] = {
        {LNV_UI_STR_CUT, "剪切"},           {LNV_UI_STR_COPY, "复制"},      {LNV_UI_STR_PASTE, "粘贴"},
        {LNV_UI_STR_SELECT_ALL, "全选"},    {LNV_UI_STR_MOVE_UP, "上移"},   {LNV_UI_STR_MOVE_DOWN, "下移"},
        {LNV_UI_STR_EXPAND, "展开"},        {LNV_UI_STR_COLLAPSE, "收起"},  {LNV_UI_STR_TAB_POSITION, "第 {0} 个，共 {1} 个"},
        {LNV_UI_STR_TOAST_DISMISS, "关闭"}, {LNV_UI_STR_COMBO_EMPTY, "没有内容"},
        {LNV_UI_STR_LINK, "链接"},          {LNV_UI_STR_TAB, "标签页"},
        {LNV_UI_STR_SORTED_UP, "升序"},     {LNV_UI_STR_SORTED_DOWN, "降序"},   {LNV_UI_STR_PARTLY_CHECKED, "部分选中"},
    };
    return lnv_ui_set_string_overrides(ui, words, (uint32_t)LNV_ARRAY_COUNT(words));
}

void dt_pages_open(DtPages *p, uint32_t page)
{
    uint32_t i;
    if (page >= (p->computer ? DT_PAGE_ALL : DT_PAGE_COUNT)) return;
    if (p->page == DT_PAGE_SOUND) dt_sound_leave(p);
    p->page = page;
    dt_set(p, "ui.page", lnv_value_int((int32_t)page));
    dt_set_text(p, "ui.title", k_title[page]);
    if (!p->computer) {
        dt_setf(p, "ui.count", "%u / %u", page + 1u, DT_PAGE_COUNT);
    } else {
        dt_set_text(p, "ui.count", "");
        for (i = 0u; i < LNV_ARRAY_COUNT(k_computer); ++i) {
            if (k_computer[i] == page) dt_setf(p, "ui.count", "%u / %u", i + 1u, (unsigned)LNV_ARRAY_COUNT(k_computer));
        }
    }
    if (page == DT_PAGE_DRAW) {
        dt_frames_begin(&p->frames, p->max_fps);
        p->frames_told_ns = 0;
        p->frames_left_out = 0u;
        p->frames_done = p->frames_full = false;
        dt_set_text(p, "draw.frames", "正在量……");
    }
    if (p->inst != NULL) tell_tabs(p);
    if (page == DT_PAGE_SYSTEM) dt_system_tell(p);
    if (page == DT_PAGE_VOICE) dt_voice_tell(p);
    if (p->opened != NULL) p->opened(p->user, page);
    dt_color_open(p, page == DT_PAGE_COLOR);
    dt_desk_look(p);
}

void dt_pages_computer(DtPages *p)
{
    p->computer = true;
    dt_set(p, "ui.computer", lnv_value_bool(true));
    dt_sound_computer(p);
    dt_voice_tell(p);
    dt_pages_open(p, p->page);
}

void dt_pages_set_device(DtPages *p, const DtDevice *d, const char *gpu, bool broke_off)
{
    p->max_fps = d->max_fps;
    dt_set_text(p, "dev.model", d->model[0] != '\0' ? d->model : "不知道");
    dt_set_text(p, "dev.system", d->system[0] != '\0' ? d->system : "不知道");
    dt_setf(p, "dev.screen", "%u × %u 像素，%.4g 倍", d->pixel_w, d->pixel_h, (double)d->scale);
    if (d->max_fps > 0u) {
        dt_setf(p, "dev.refresh", "最高 %u 帧/秒%s", d->max_fps, d->low_power ? "（低电量模式开着，会降到 60）" : "");
    } else {
        dt_set_text(p, "dev.refresh", "不知道");
    }
    dt_set_text(p, "dev.gamut", d->gamut[0] != '\0' ? d->gamut : "不知道");
    if (d->headroom > 1.0f) {
        dt_setf(p, "dev.headroom", "最亮可以到白色的 %.3g 倍", (double)d->headroom);
    } else {
        dt_set_text(p, "dev.headroom", d->headroom > 0.0f ? "不能比白色更亮" : "不知道");
    }
    dt_set_text(p, "dev.gpu", gpu);
    dt_set(p, "dev.broke", lnv_value_bool(broke_off));
    dt_report_line(p->report, "设备：%s，%s，%u×%u 像素，%.4g 倍，最高 %u 帧/秒，%s，亮度 %.3g 倍，%s，低电量模式%s，温度 %s", d->model, d->system,
                   d->pixel_w, d->pixel_h, (double)d->scale, d->max_fps, d->gamut, (double)d->headroom, gpu, d->low_power ? "开" : "关",
                   d->heat);
}

void dt_pages_set_window(DtPages *p, float width, float height, uint32_t pixel_w, uint32_t pixel_h, float scale, LnvThickness safe)
{
    dt_set(p, "ui.flat", lnv_value_bool(height < 500.0f));      /* a phone on its side */
    dt_setf(p, "dev.window", "%.4g × %.4g 点（%u × %u 像素）", (double)width, (double)height, pixel_w, pixel_h);
    dt_setf(p, "dev.insets", "上 %.4g，下 %.4g，左 %.4g，右 %.4g", (double)safe.top, (double)safe.bottom, (double)safe.left, (double)safe.right);
    dt_report_line(p->report, "窗口：%.4g×%.4g 点，%u×%u 像素，%.4g 倍，安全区 上%.4g 下%.4g 左%.4g 右%.4g", (double)width, (double)height, pixel_w,
                   pixel_h, (double)scale, (double)safe.top, (double)safe.bottom, (double)safe.left, (double)safe.right);
}

/* While the system still shows how a program opens it may say of the first frames that nobody saw them. Then the one that it does speak of is
 * the next that something asked for, and with a page that stands still that can be a second later (KI-2270). */
void dt_pages_set_start(DtPages *p, int64_t given_ns, int64_t seen_ns, uint32_t frame)
{
    dt_setf(p, "dev.start", "%.0f 毫秒画好第一帧", (double)given_ns / 1e6);
    dt_report_line(p->report, "启动：第一帧 %.0f 毫秒交出去；系统说看见的第一个是第 %u 帧，%.0f 毫秒", (double)given_ns / 1e6, (unsigned)frame,
                   (double)seen_ns / 1e6);
}

/* ==== Frames ================================================================================== */

bool dt_pages_moves(const DtPages *p) { return p->page == DT_PAGE_DRAW || p->page == DT_PAGE_FULL; }

const char *dt_pages_excuse(const DtDevice *d)
{
    if (d->simulated) return "模拟器和虚拟机看电脑忙不忙";
    if (d->low_power) return "低电量模式开着";
    if (d->hot) return "设备太热";
    return NULL;
}

void dt_pages_frame(DtPages *p, int64_t shown_ns, bool real, int64_t taken_ns)
{
    DtFrames *f = &p->frames;
    char text[256];
    const char *verdict;
    int n;
    if (p->page != DT_PAGE_DRAW) return;
    /* A display that says when it was does not say it of every frame on a Mac. Silent for a second: it no longer does. */
    if (!real && p->frames_real && f->last_ns != 0 && shown_ns - f->last_ns < LNV_NS_PER_SEC) return;
    if (real != p->frames_real) {                      /* the first news from the display: what was counted before is of another kind */
        p->frames_real = real;
        dt_frames_begin(f, p->max_fps);
    }
    dt_frames_add(f, shown_ns);
    if (real) dt_frames_lag(f, taken_ns);
    if (f->count == 0u || (p->frames_told_ns != 0 && shown_ns - p->frames_told_ns < 500 * LNV_NS_PER_MS)) return;
    p->frames_told_ns = shown_ns;
    if (f->period_ns == 0) {
        verdict = "";
    } else {
        verdict = dt_frames_full_speed(f) ? "到了最高。" : "没有到最高。";
    }
    n = snprintf(text, sizeof(text), "平均每秒 %.1f 帧（屏幕最高 %u），最慢一帧 %.1f 毫秒，%u 帧里慢了 %u 帧。%s", (double)dt_frames_per_second(f),
                 p->max_fps, (double)f->worst_ns / 1e6, f->count, f->late, verdict);
    if (n < 0) return;
    if (p->frames_left_out > 0u) {
        const size_t at = strlen(text);
        (void)snprintf(text + at, sizeof(text) - at, "系统说有 %u 帧没有上屏。", p->frames_left_out);
    }
    dt_set_text(p, "draw.frames", text);
    if (!p->frames_done && f->sum_ns >= 5 * LNV_NS_PER_SEC) {
        p->frames_done = true;
        p->frames_full = dt_frames_full_speed(f);
        p->frames_runs += 1u;
        dt_report_line(p->report, "量帧 5 秒（%s）：%s", real ? "屏幕给的时间" : "程序自己的时间", text);
    }
}

void dt_pages_frame_left_out(DtPages *p, int64_t given_ns)
{
    if (p->page != DT_PAGE_DRAW) return;
    p->frames_left_out += 1u;
    dt_pages_frame(p, given_ns, false, 0);
}

static void on_measure(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    dt_pages_open((DtPages *)user, DT_PAGE_DRAW);
}

/* Goes there and back in four seconds. Marks on the ground show a jump better than an empty strip does. */
static void draw_strip(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect b, void *user)
{
    const double phase = fmod((double)lnv_ui_time_ns(ui) / 4e9, 1.0);
    const float way = (float)(phase < 0.5 ? phase * 2.0 : 2.0 - phase * 2.0);
    const LnvPaint mark = lnv_paint_solid(lnv_color8(128u, 128u, 128u, 90u));
    const LnvPaint block = lnv_paint_solid(k_color[1]);
    float x;
    LNV_UNUSED(node);
    LNV_UNUSED(user);
    for (x = b.x + 20.0f; x < b.x + b.w; x += 20.0f) lnv_canvas_fill_rect(canvas, lnv_rect(x, b.y, 1.0f, b.h), &mark);
    lnv_canvas_fill_rounded_rect(canvas, lnv_rect(b.x + 4.0f + way * (b.w - 48.0f), b.y + (b.h - 40.0f) * 0.5f, 40.0f, 40.0f),
                                 lnv_corner_radii(8.0f), &block);
}

/* Bands of colour, behind the glass. */
static void draw_scene(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect b, void *user)
{
    static const LnvGradientStop stops[4] = {{0.0f, {0u, 114u, 245u, 255u}}, {0.4f, {142u, 78u, 198u, 255u}}, {0.7f, {229u, 72u, 77u, 255u}}, {1.0f, {255u, 178u, 36u, 255u}}};
    static const LnvGradientStop light[2] = {{0.0f, {255u, 255u, 255u, 230u}}, {1.0f, {255u, 255u, 255u, 0u}}};
    LnvPaint paint = lnv_paint_solid(k_color[0]);
    float x;
    uint32_t i = 0u;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(user);
    paint.kind = LNV_PAINT_LINEAR_GRADIENT;
    paint.p0 = lnv_vec2(b.x, b.y);
    paint.p1 = lnv_vec2(b.x + b.w, b.y + b.h);
    paint.stops = stops;
    paint.stop_count = 4u;
    lnv_canvas_fill_rect(canvas, b, &paint);
    paint = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 200u));
    for (x = b.x + 12.0f; x < b.x + b.w; x += 36.0f, ++i) {
        paint.color = i % 2u == 0u ? lnv_color8(255u, 255u, 255u, 200u) : lnv_color8(16u, 24u, 40u, 180u);
        lnv_canvas_fill_rect(canvas, lnv_rect(x, b.y, 10.0f, b.h), &paint);
    }
    paint.kind = LNV_PAINT_RADIAL_GRADIENT;
    paint.p0 = lnv_vec2(b.x + b.w * 0.82f, b.y + b.h * 0.25f);
    paint.radius = b.h * 0.5f;
    paint.stops = light;
    paint.stop_count = 2u;
    lnv_canvas_fill_rect(canvas, b, &paint);
}

/* ==== Touch ================================================================================== */

static void dt_tell_fingers(DtPages *p)
{
    dt_setf(p, "touch.fingers", "现在 %u 根手指，同时最多 %u 根，收到 %u 个位置", p->fingers.down, p->fingers.most, p->fingers.events);
}

static void on_pad(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    uint64_t id;
    uint32_t number = 0u;
    if (e->input == NULL) return;
    id = e->input->u.pointer.pointer_id;
    switch (e->type) {
    case LNV_UI_EVENT_POINTER_DOWN:
        number = dt_fingers_down(&p->fingers, id, e->position);
        if (number != 0u && lnv_node_capture_pointer(ui, p->pad, id) != LNV_OK) dt_report_line(p->report, "触摸：没有抓住 %u 号手指", number);
        if (number != 0u) dt_report_line(p->report, "触摸：%u 号按下（%.1f，%.1f）", number, (double)e->position.x, (double)e->position.y);
        break;
    case LNV_UI_EVENT_POINTER_MOVE:
        number = dt_fingers_move(&p->fingers, id, e->position);
        break;
    default:
        number = dt_fingers_up(&p->fingers, id, e->type == LNV_UI_EVENT_POINTER_CANCEL);
        if (number != 0u) {
            dt_report_line(p->report, "触摸：%u 号%s，一共 %u 个位置", number, e->type == LNV_UI_EVENT_POINTER_CANCEL ? "被系统取消" : "松开",
                           p->fingers.finger[number - 1u].count);
        }
        break;
    }
    if (number == 0u) return;
    e->handled = true;
    dt_tell_fingers(p);
    lnv_node_invalidate_render(ui, p->pad);
}

static LnvTextLayout *dt_number(DtPages *p, uint32_t index)
{
    LnvTextLayoutDesc d = lnv_text_layout_desc_default();
    LnvTextStyle style;
    char text[8];
    if (p->number[index] != NULL) return p->number[index];
    if (snprintf(text, sizeof(text), "%u", index + 1u) <= 0) return NULL;
    memset(&style, 0, sizeof(style));
    style.font.weight = 700u;
    style.size = 22.0f;
    style.color = k_color[index];
    d.fonts = lnv_ui_fonts(p->ui);
    d.text = text;
    d.text_len = strlen(text);
    d.styles = &style;
    d.style_count = 1u;
    if (lnv_text_layout_create(lnv_ui_text_engine(p->ui), &d, &p->number[index]) != LNV_OK) p->number[index] = NULL;
    return p->number[index];
}

static void draw_pad(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect b, void *user)
{
    DtPages *p = (DtPages *)user;
    LnvStroke line;
    uint32_t i, k;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    memset(&line, 0, sizeof(line));
    line.width = 4.0f;
    line.cap = LNV_STROKE_CAP_ROUND;
    for (i = 0u; i < DT_FINGERS; ++i) {
        const DtFinger *f = &p->fingers.finger[i];
        LnvPaint paint = lnv_paint_solid(k_color[i]);
        LnvVec2 at, before;
        if (f->count == 0u) continue;
        before = dt_finger_place(f, 0u);
        for (k = 1u; k < f->count; ++k) {
            at = dt_finger_place(f, k);
            lnv_canvas_stroke_line(canvas, lnv_vec2(b.x + before.x, b.y + before.y), lnv_vec2(b.x + at.x, b.y + at.y), &line, &paint);
            before = at;
        }
        if (f->down) {
            /* The finger covers what is under it: a ring around it, and the number above. */
            const LnvTextLayout *number = dt_number(p, i);
            const LnvRect ring = lnv_rect(b.x + before.x - 34.0f, b.y + before.y - 34.0f, 68.0f, 68.0f);
            paint.color.a = 60u;
            lnv_canvas_fill_ellipse(canvas, ring, &paint);
            if (number != NULL) lnv_canvas_draw_text_layout(canvas, number, lnv_vec2(b.x + before.x - 7.0f, b.y + before.y - 68.0f));
        }
    }
}

static void dt_tell_zoom(DtPages *p)
{
    dt_setf(p, "touch.zoom", "双指：%.2f 倍，%.0f°", (double)p->zoom_scale, (double)p->zoom_turn * 57.29578);
}

static void on_zoom(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    LnvGesturePhase phase;
    if (e->args == NULL) return;
    if (e->type == LNV_UI_EVENT_PINCH) {
        const LnvPinchEventArgs *a = (const LnvPinchEventArgs *)e->args;
        phase = a->phase;
        if (phase == LNV_GESTURE_BEGIN) p->pinches += 1u;
        p->zoom_scale *= a->scale;
        if (p->zoom_scale < 0.2f) p->zoom_scale = 0.2f;
        if (p->zoom_scale > 8.0f) p->zoom_scale = 8.0f;
    } else {
        const LnvRotateEventArgs *a = (const LnvRotateEventArgs *)e->args;
        phase = a->phase;
        p->zoom_turn -= a->rotation_rad;               /* counter-clockwise is positive there */
    }
    if (phase == LNV_GESTURE_END && e->type == LNV_UI_EVENT_PINCH) {
        dt_report_line(p->report, "双指缩放：%.2f 倍，转了 %.0f°", (double)p->zoom_scale, (double)p->zoom_turn * 57.29578);
    }
    e->handled = true;
    dt_tell_zoom(p);
    lnv_node_invalidate_render(ui, p->zoom);
}

static void draw_zoom(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect b, void *user)
{
    const DtPages *p = (const DtPages *)user;
    const LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(b.x + b.w * 0.5f, b.y + b.h * 0.5f),
                                   lnv_mat3_mul(lnv_mat3_rotate(p->zoom_turn), lnv_mat3_scale(p->zoom_scale, p->zoom_scale)));
    uint32_t i;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    lnv_canvas_push_transform(canvas, &m);
    for (i = 0u; i < 16u; ++i) {
        const LnvPaint paint = lnv_paint_solid((i + i / 4u) % 2u == 0u ? k_color[1] : k_color[3]);
        lnv_canvas_fill_rect(canvas, lnv_rect(-32.0f + 16.0f * (float)(i % 4u), -32.0f + 16.0f * (float)(i / 4u), 16.0f, 16.0f), &paint);
    }
    lnv_canvas_pop(canvas);
}

/* ==== What has happened ====================================================================== */

void dt_pages_log(DtPages *p, const char *format, ...)
{
    char *line = p->log[p->log_next];
    LnvStrBuf all;
    uint32_t i;
    int n;
    va_list args;
    va_start(args, format);
    n = vsnprintf(line, sizeof(p->log[0]), format, args);
    va_end(args);
    if (n < 0) return;
    dt_report_line(p->report, "%s", line);
    p->log_next = (p->log_next + 1u) % DT_LOG_LINES;
    if (p->log_count < DT_LOG_LINES) p->log_count += 1u;
    lnv_strbuf_init(&all, lnv_context_allocator(p->ctx));
    for (i = 0u; i < p->log_count; ++i) {
        const uint32_t at = (p->log_next + DT_LOG_LINES - 1u - i) % DT_LOG_LINES;
        if (lnv_strbuf_appendf(&all, "%s%s", i > 0u ? "\n" : "", p->log[at]) != LNV_OK) break;
    }
    dt_set_text(p, "life.log", lnv_strbuf_cstr(&all));
    lnv_strbuf_destroy(&all);
}

static void dt_tell_step(DtPages *p, DtStep step)
{
    static const char *const path[DT_STEP_COUNT] = {"life.left", "life.locked", "life.turned", "life.split"};
    static const char *const what[DT_STEP_COUNT] = {"切到别的 App，过几秒再回来", "锁屏，过几秒再打开", "把设备横过来，再竖回去（先关掉方向锁定）",
                                                    "和别的 App 并排（分屏），拖中间的分隔线。iPhone 没有"};
    dt_setf(p, path[step], "%s  %u. %s", p->step[step] ? "✓" : "○", step + 1u, what[step]);
}

void dt_pages_done(DtPages *p, DtStep step)
{
    if (step >= DT_STEP_COUNT || p->step[step]) return;
    p->step[step] = true;
    dt_tell_step(p, step);
}

/* ==== The buttons ============================================================================= */

static void on_page(LnvUi *ui, LnvUiEvent *e, void *user)
{
    const char *name = lnv_node_name(ui, e->current);
    if (name != NULL && strncmp(name, "tab", 3u) == 0) dt_pages_open((DtPages *)user, (uint32_t)strtoul(name + 3, NULL, 10));
}

static void on_share(LnvUi *ui, LnvUiEvent *e, void *user)
{
    DtPages *p = (DtPages *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    if (p->share != NULL) dt_set_text(p, "out.status", p->share(p->user));
}

/* ==== Making it =============================================================================== */

static LnvResult dt_rows(DtPages *p)
{
    const LnvNode rows = lnv_ui_find(p->ui, lnv_ui_root(p->ui), "rows");
    LnvResult r = LNV_OK;
    uint32_t i;
    for (i = 0u; i < 60u && r == LNV_OK; ++i) {
        LnvNode row = {0u};
        char text[48];
        (void)snprintf(text, sizeof(text), "第 %u 行", i + 1u);
        r = lnv_node_create(p->ui, LNV_WIDGET_TEXT, &row);
        if (r == LNV_OK) r = lnv_node_set_string(p->ui, row, LNV_PROP_TEXT, text);
        if (r == LNV_OK) r = lnv_node_append(p->ui, rows, row);
    }
    return r;
}

LnvResult dt_pages_create(LnvContext *ctx, LnvUi *ui, DtReport *report, DtPages *p)
{
    static const struct {
        const char *name;
        LnvUiHandlerFn fn;
    } handlers[] = {{"onPage", on_page}, {"onMeasure", on_measure}, {"onShare", on_share}};
    static const uint32_t pointer[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_POINTER_MOVE, LNV_UI_EVENT_POINTER_UP, LNV_UI_EVENT_POINTER_CANCEL};
    static const uint32_t gesture[] = {LNV_UI_EVENT_PINCH, LNV_UI_EVENT_ROTATE};
    LnvLayoutInstantiateDesc id = lnv_layout_instantiate_desc_default();
    LnvLayoutDiagList *diags = NULL;
    LnvNode root;
    uint32_t i;
    LnvResult r;
    memset(p, 0, sizeof(*p));
    p->ctx = ctx;
    p->ui = ui;
    p->report = report;
    p->zoom_scale = 1.0f;
    r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO);
    for (i = 0u; i < LNV_ARRAY_COUNT(handlers) && r == LNV_OK; ++i) r = lnv_ui_register_handler(ui, handlers[i].name, handlers[i].fn, p);
    if (r == LNV_OK) r = dt_typing_register(p);
    if (r == LNV_OK) r = dt_system_register(p);
    if (r == LNV_OK) r = dt_sound_register(p);
    if (r == LNV_OK) r = dt_color_register(p);
    if (r == LNV_OK) r = dt_voice_register(p);
    if (r == LNV_OK) r = dt_desk_register(p);
    if (r == LNV_OK) r = speak_chinese(ui);
    if (r == LNV_OK) r = lnv_store_create(ctx, NULL, &p->store);
    if (r != LNV_OK) return r;
    dt_pages_open(p, DT_PAGE_DEVICE);
    dt_set(p, "ui.flat", lnv_value_bool(false));
    dt_set(p, "ui.computer", lnv_value_bool(false));
    dt_set(p, "dev.broke", lnv_value_bool(false));
    dt_set_text(p, "dev.start", "正在量……");
    dt_set_text(p, "draw.frames", "");
    dt_set_text(p, "life.log", "还没有");
    dt_set_text(p, "out.status", "");
    dt_system_begin(p);
    dt_sound_begin(p);
    dt_color_begin(p);
    dt_voice_begin(p);
    dt_desk_begin(p);
    for (i = 0u; i < DT_STEP_COUNT; ++i) dt_tell_step(p, i);
    dt_tell_fingers(p);
    dt_tell_zoom(p);

    r = lnv_layout_load_text(ctx, (const char *)dt_layout, sizeof(dt_layout), NULL, &p->doc, &diags);
    for (i = 0u; i < lnv_layout_diag_count(diags); ++i) {
        LnvLayoutDiag d;
        if (lnv_layout_diag_get(diags, i, &d) == LNV_OK) dt_report_line(report, "device-test.lnvl:%u:%u: %s: %s", d.line, d.column, d.code, d.message);
    }
    lnv_layout_diag_list_destroy(diags);
    id.model = lnv_store_model(p->store);
    if (r == LNV_OK) r = lnv_layout_instantiate(ui, p->doc, &id, &p->inst);
    if (r != LNV_OK) return r;
    tell_tabs(p);
    root = lnv_ui_root(ui);
    p->strip = lnv_ui_find(ui, root, "strip");
    p->pad = lnv_ui_find(ui, root, "pad");
    p->zoom = lnv_ui_find(ui, root, "zoom");
    r = lnv_ui_canvas_set_draw(ui, p->strip, draw_strip, p);
    if (r == LNV_OK) r = lnv_ui_canvas_set_draw(ui, lnv_ui_find(ui, root, "scene"), draw_scene, p);
    if (r == LNV_OK) r = lnv_ui_canvas_set_draw(ui, lnv_ui_find(ui, root, "fullStrip"), draw_strip, p);
    if (r == LNV_OK) r = lnv_ui_canvas_set_draw(ui, p->pad, draw_pad, p);
    if (r == LNV_OK) r = lnv_ui_canvas_set_draw(ui, p->zoom, draw_zoom, p);
    for (i = 0u; i < LNV_ARRAY_COUNT(pointer) && r == LNV_OK; ++i) r = lnv_node_on(ui, p->pad, pointer[i], 0u, on_pad, p, NULL);
    for (i = 0u; i < LNV_ARRAY_COUNT(gesture) && r == LNV_OK; ++i) r = lnv_node_on(ui, p->zoom, gesture[i], 0u, on_zoom, p, NULL);
    if (r == LNV_OK) r = dt_rows(p);
    if (r == LNV_OK) r = dt_typing_create(p);
    if (r == LNV_OK) r = dt_color_create(p);
    if (r == LNV_OK) r = dt_voice_create(p);
    if (r == LNV_OK) r = dt_desk_create(p);
    return r;
}

void dt_pages_destroy(DtPages *p)
{
    uint32_t i;
    dt_sound_end(p);
    dt_color_end(p);
    dt_voice_end(p);
    for (i = 0u; i < DT_FINGERS; ++i) lnv_text_layout_destroy(p->number[i]);
    lnv_layout_instance_destroy(p->inst);
    lnv_layout_doc_release(p->doc);
    lnv_store_destroy(p->store);
    memset(p, 0, sizeof(*p));
}
