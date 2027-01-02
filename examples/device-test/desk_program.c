/*
 * What is behind the page for a computer: see desk_program.h.
 * SPDX-License-Identifier: MIT
 */
#include "desk_program.h"
#include "device_desk.h"

#include "lunivect/core/files.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
#include <string.h>

#define DT_GLASS 3u
#define DT_FULL_MS 2500u           /* to look at the two kinds of full screen, for --self-test */

/* Where full screen is. */
#define DT_FULL_OFF 0u
#define DT_FULL_COMES 1u
#define DT_FULL_ON 2u
#define DT_FULL_GOES 3u

typedef struct DtGlass {
    LnvWindow *window;
    LnvNode has;                 /* a line that says which material the window has */
} DtGlass;

static struct {
    LnvApp *app;
    LnvWindow *window;
    LnvPlatformWindow *w;
    DtPages *p;
    DtDeskHost host;
    LnvStrBuf file;
    LnvMenuModel *menu;
    LnvResult menu_set;
    DtGlass glass[DT_GLASS];

    bool warned;                 /* what is on the clipboard cannot be put back, and the user has read it */
    bool kept;
    bool asked;                  /* another program wanted what we have copied */
    int64_t ours;                /* the number of the clipboard when that was there */

    uint32_t full;
    bool numbers;                /* the small window of Metal's */
    struct {
        uint32_t frames;
        int64_t lag_ns;
    } seen[2];                   /* with the layer for drags, without it */
    uint32_t layer_off;          /* 1: it is */

    int64_t gone_ns, back_ns;    /* 0: no */
    bool away;

    bool resizing;               /* live resize drag in progress (KI-2412) */
    int64_t resize_begin_ns, resize_last_ns, resize_gap_sum_ns, resize_gap_max_ns;
    int32_t resize_w, resize_h;
    uint32_t resize_steps, resize_gaps;
} d;

/* ==== The menus =============================================================================== */

static void on_by_mouse(LnvUi *ui, LnvCommand command, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
    LNV_UNUSED(user);
    dt_desk_done(d.p, DT_DESK_MENU, DT_DESK_FIRST);
}

static void on_by_key(LnvUi *ui, LnvCommand command, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(command);
    LNV_UNUSED(user);
    dt_desk_done(d.p, DT_DESK_MENU, DT_DESK_SECOND);
}

static LnvMenuModelItem dt_item(const char *label, const char *command, uint32_t role)
{
    LnvMenuModelItem i = lnv_menu_model_item_default();
    i.label_utf8 = label;
    i.command_name = command;
    i.role = role;
    return i;
}

static LnvMenuModelItem dt_line(void)
{
    LnvMenuModelItem i = lnv_menu_model_item_default();
    i.kind = LNV_MENU_MODEL_SEPARATOR;
    return i;
}

static LnvMenuModelItem dt_menu(const char *label, uint32_t role, const LnvMenuModelItem *items, uint32_t count)
{
    LnvMenuModelItem i = lnv_menu_model_item_default();
    i.kind = LNV_MENU_MODEL_SUBMENU;
    i.label_utf8 = label;
    i.role = role;
    i.children = items;
    i.child_count = count;
    return i;
}

static LnvResult dt_menus(void)
{
    LnvUi *ui = lnv_window_ui(d.window);
    LnvCommandDesc c = lnv_command_desc_default();
    LnvCommand made;
    LnvMenuModelItem app[8], try_it[2], edit[7], window[3], top[4];
    LnvResult r;
    c.name = "desk.mouse";
    c.label = "用鼠标点我";
    c.execute = on_by_mouse;
    r = lnv_ui_command_create(ui, &c, &made);
    c.name = "desk.key";
    c.label = "用键盘按我";
    c.shortcut.key = (LnvKey)'1';
    c.shortcut.mods = LNV_MOD_PRIMARY;
    c.execute = on_by_key;
    if (r == LNV_OK) r = lnv_ui_command_create(ui, &c, &made);
    /* The names of the first menu are ours, because App has only English ones. */
    app[0] = dt_menu("服务", LNV_APP_MENU_ROLE_SERVICES, NULL, 0u);
    app[1] = dt_line();
    app[2] = dt_item("隐藏 Lunivect Test", NULL, LNV_APP_MENU_ROLE_HIDE);
    app[3] = dt_item("隐藏其他", NULL, LNV_APP_MENU_ROLE_HIDE_OTHERS);
    app[4] = dt_item("全部显示", NULL, LNV_APP_MENU_ROLE_SHOW_ALL);
    app[5] = dt_line();
    app[6] = dt_item("退出 Lunivect Test", "app.quit", LNV_APP_MENU_ROLE_QUIT);
    try_it[0] = dt_item(NULL, "desk.mouse", LNV_APP_MENU_ROLE_NONE);
    try_it[1] = dt_item(NULL, "desk.key", LNV_APP_MENU_ROLE_NONE);
    edit[0] = dt_item("撤销", "edit.undo", LNV_APP_MENU_ROLE_UNDO);
    edit[1] = dt_item("重做", "edit.redo", LNV_APP_MENU_ROLE_REDO);
    edit[2] = dt_line();
    edit[3] = dt_item("剪切", "edit.cut", LNV_APP_MENU_ROLE_CUT);
    edit[4] = dt_item("拷贝", "edit.copy", LNV_APP_MENU_ROLE_COPY);
    edit[5] = dt_item("粘贴", "edit.paste", LNV_APP_MENU_ROLE_PASTE);
    edit[6] = dt_item("全选", "edit.selectAll", LNV_APP_MENU_ROLE_SELECT_ALL);
    window[0] = dt_item("最小化", NULL, LNV_APP_MENU_ROLE_MINIMIZE);
    window[1] = dt_item("缩放", NULL, LNV_APP_MENU_ROLE_ZOOM);
    window[2] = dt_item("进入全屏幕", NULL, LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN);
    top[0] = dt_menu("Lunivect Test", LNV_APP_MENU_ROLE_NONE, app, 7u);
    top[1] = dt_menu("试一试", LNV_APP_MENU_ROLE_NONE, try_it, 2u);
    top[2] = dt_menu("编辑", LNV_APP_MENU_ROLE_NONE, edit, 7u);
    top[3] = dt_menu("窗口", LNV_APP_MENU_ROLE_WINDOW_MENU, window, 3u);
    if (r == LNV_OK) r = lnv_menu_model_create(lnv_app_context(d.app), top, 4u, &d.menu);
    if (r == LNV_OK) r = lnv_app_set_menu_model(d.app, d.menu);
    return r;
}

/* ==== The clipboard =========================================================================== */

static const char *const k_types[] = {"text/rtf", "text/html", "text/plain;charset=utf-8"};
static const char *const k_rich[] = {
    "{\\rtf1\\ansi{\\colortbl;\\red200\\green0\\blue0;}\\fs48\\b\\cf1 Lunivect \\u32418?\\u-32142?\\u30340?\\u31895?\\u20307?\\u23383?}",
    "<b style=\"color:#c80000;font-size:24px\">Lunivect 红色的粗体字</b>", "Lunivect 红色的粗体字"};

static void dt_was_asked(LnvUi *ui, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    if (d.p != NULL) dt_desk_done(d.p, DT_DESK_CLIP, DT_DESK_FIRST);
}

/* A program pastes it. The page hears of it afterwards: this runs in the middle of something of the system's. */
static LnvResult dt_give(void *user, const char *type, LnvStrBuf *out)
{
    uint32_t i;
    LNV_UNUSED(user);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_types); ++i) {
        if (strcmp(type, k_types[i]) != 0) continue;
        if (!d.asked && d.window != NULL) d.asked = lnv_ui_post(lnv_window_ui(d.window), dt_was_asked, NULL) == LNV_OK;
        return lnv_strbuf_append_cstr(out, k_rich[i]);
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult dt_copy(void)
{
    LnvDataOffer offer = lnv_data_offer_default();
    bool empty = false;
    LnvResult r;
    if (!d.kept) {
        d.kept = dt_desk_clip_keep(&empty) == LNV_OK;
        if (!d.kept && !d.warned) {
            d.warned = true;
            dt_desk_say(d.p, DT_DESK_CLIP, "剪贴板里现在的东西，做完以后放不回去。不要它了就再按一次“复制”；还要的话跳过这一步。");
            return LNV_OK;
        }
    }
    offer.types = k_types;
    offer.type_count = (uint32_t)LNV_ARRAY_COUNT(k_types);
    offer.provide = dt_give;
    d.asked = false;
    r = lnv_platform_clipboard_set_offer(lnv_app_platform(d.app), &offer);
    d.ours = dt_desk_clip_count();
    if (r == LNV_OK) dt_desk_say(d.p, DT_DESK_CLIP, "复制好了，去“文本编辑”里粘贴。");
    return r;
}

/* Puts back what the user had there, if nothing newer is. */
static bool dt_put_back(int64_t count)
{
    const bool can = d.kept && count == dt_desk_clip_count();
    const bool did = can && dt_desk_clip_back() == LNV_OK;
    if (can) d.kept = d.warned = false;
    return did;
}

static LnvResult dt_paste(void)
{
    LnvPlatform *platform = lnv_app_platform(d.app);
    const int64_t count = dt_desk_clip_count();
    LnvStrBuf types;
    uint32_t n = 0u, i;
    size_t rich = 0u, plain = 0u;
    LnvResult r;
    if (d.ours == count) {
        dt_desk_say(d.p, DT_DESK_CLIP, "剪贴板里还是这个程序自己放的。先在“文本编辑”里选几个字，按 ⌘C。");
        return LNV_OK;
    }
    lnv_strbuf_init(&types, lnv_default_allocator());
    r = lnv_platform_clipboard_list_formats(platform, &types, &n);
    lnv_strbuf_destroy(&types);
    for (i = 0u; i < LNV_ARRAY_COUNT(k_types) && r == LNV_OK; ++i) {
        uint8_t *data = NULL;
        size_t size = 0u;
        if (lnv_platform_clipboard_get_data(platform, k_types[i], &data, &size) != LNV_OK) continue;
        if (i < 2u && size > rich) rich = size;
        if (i == 2u) plain = size;
        lnv_platform_clipboard_free(platform, data);
    }
    if (r != LNV_OK) return r;
    if (rich > 0u && plain > 0u) dt_desk_done(d.p, DT_DESK_CLIP, DT_DESK_SECOND);
    /* How much, never what. */
    dt_desk_say(d.p, DT_DESK_CLIP, "读到 %u 种格式，文字 %u 字节，带样子的 %u 字节。%s", n, (unsigned)plain, (unsigned)rich,
                dt_put_back(count) ? "原来的东西放回剪贴板了。" : "");
    return LNV_OK;
}

/* ==== Three windows =========================================================================== */

static LnvResult dt_glass_page(LnvUi *ui, const char *title, LnvNode *out_has)
{
    LnvNode column = {0u}, panel = {0u}, n = {0u};
    LnvValue v;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &column);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(20.0f);
    if (r == LNV_OK) r = lnv_node_set(ui, column, LNV_PROP_PADDING, &v);
    if (r == LNV_OK) r = lnv_node_set_float(ui, column, LNV_PROP_GAP, 14.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), column);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, out_has);
    if (r == LNV_OK) r = lnv_node_set_string(ui, *out_has, LNV_PROP_TEXT, title);
    if (r == LNV_OK) r = lnv_node_set_float(ui, *out_has, LNV_PROP_FONT_SIZE, 18.0f);
    if (r == LNV_OK) r = lnv_node_set_enum(ui, *out_has, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD);
    if (r == LNV_OK) r = lnv_node_append(ui, column, *out_has);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_PANEL, &panel);
    if (r == LNV_OK) r = lnv_node_set(ui, panel, LNV_PROP_PADDING, &v);
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(128u, 128u, 128u, 40u)));
    if (r == LNV_OK) r = lnv_node_set(ui, panel, LNV_PROP_BACKGROUND, &v);
    if (r == LNV_OK) r = lnv_node_append(ui, column, panel);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_TEXT, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, "拖着标题栏动一动：这行字一直看得清，窗口里透出后面的颜色。");
    if (r == LNV_OK) r = lnv_node_set_enum(ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD);
    if (r == LNV_OK) r = lnv_node_append(ui, panel, n);
    return r;
}

static LnvResult dt_glass_windows(void)
{
    static const struct {
        LnvWindowMaterial material;
        const char *title;
    } kind[DT_GLASS] = {{LNV_WINDOW_MATERIAL_MAIN, "一：主窗口"}, {LNV_WINDOW_MATERIAL_TABBED, "二：标题栏"}, {LNV_WINDOW_MATERIAL_TRANSIENT, "三：浮层"}};
    LnvResult r = LNV_OK;
    uint32_t i, shown = 0u;
    for (i = 0u; i < DT_GLASS && r == LNV_OK; ++i) {
        DtGlass *g = &d.glass[i];
        if (g->window == NULL) {
            LnvWindowDesc wd = lnv_window_desc_default();
            wd.title = kind[i].title;
            wd.width = 340;
            wd.height = 220;
            wd.ui = true;
            wd.material = kind[i].material;
            r = lnv_window_create(d.app, &wd, &g->window);
            if (r == LNV_OK) r = lnv_ui_register_builtin_widgets(lnv_window_ui(g->window), LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
            if (r == LNV_OK) r = dt_glass_page(lnv_window_ui(g->window), kind[i].title, &g->has);
        } else {                                               /* closed is hidden */
            r = lnv_platform_window_show(lnv_window_platform(g->window));
        }
        if (r == LNV_OK) shown += 1u;
    }
    if (shown == DT_GLASS) dt_desk_done(d.p, DT_DESK_GLASS, DT_DESK_FIRST);
    return r;
}

/* ==== Full screen ============================================================================= */

static void dt_full_ask(void)
{
    char text[256];
    (void)snprintf(text, sizeof(text), "第 %u 次，共 2 次。%s", d.p->desk.answers + 1u,
                   d.numbers ? "屏幕角上那块系统的小字里，最上面几行有一个词：“Direct”或者“Composited”。是哪一个？等两秒，数字稳了再看。"
                             : "这台电脑上没有系统的小字，按“找不到”。");
    dt_pages_say(d.p, "desk.ask", text);
}

static void dt_full_leave(void)
{
    if (d.layer_off != 0u) (void)dt_desk_drop_layer(d.w, true);
    d.layer_off = 0u;
    if (d.numbers) (void)dt_desk_numbers(d.w, false);
    d.numbers = false;
    if (d.full == DT_FULL_ON || d.full == DT_FULL_COMES) {
        d.full = DT_FULL_GOES;
        if (lnv_platform_window_set_fullscreen(d.w, false) != LNV_OK) d.full = DT_FULL_OFF;
    }
    if (d.p->page == DT_PAGE_FULL) dt_pages_open(d.p, DT_PAGE_DESK);
}

static LnvResult dt_full_enter(bool numbers)
{
    LnvResult r;
    if (d.full != DT_FULL_OFF) return LNV_ERR_BUSY;
    memset(d.seen, 0, sizeof(d.seen));
    d.p->desk.answers = 0u;
    r = lnv_platform_window_set_fullscreen(d.w, true);
    if (r != LNV_OK) return r;
    d.full = DT_FULL_COMES;
    d.numbers = numbers && dt_desk_numbers(d.w, true) == LNV_OK;
    dt_full_ask();
    dt_pages_open(d.p, DT_PAGE_FULL);
    return LNV_OK;
}

static LnvResult dt_full_layer_off(void)
{
    const LnvResult r = dt_desk_drop_layer(d.w, false);
    d.layer_off = 1u;
    if (r != LNV_OK) dt_desk_say(d.p, DT_DESK_FULL, "收拖放的那一层关不掉：%s", lnv_result_name(r));
    return r;
}

static void dt_full_lag(void)
{
    if (d.seen[0].frames < 30u || d.seen[1].frames < 30u) {
        dt_report_line(d.p->report, "桌面：全屏时从画到看见：屏幕没有说几时看见（%u 帧和 %u 帧说了），量不出来", d.seen[0].frames, d.seen[1].frames);
        return;
    }
    dt_report_line(d.p->report, "桌面：全屏时从画到看见：能拖文件进来时 %.1f 毫秒，关掉以后 %.1f 毫秒", (double)d.seen[0].lag_ns / d.seen[0].frames / 1e6,
                   (double)d.seen[1].lag_ns / d.seen[1].frames / 1e6);
}

static void dt_answer(void *user)
{
    LNV_UNUSED(user);
    if (d.p->desk.answers < 2u) {
        (void)dt_full_layer_off();
        dt_full_ask();
        return;
    }
    dt_full_lag();
    dt_full_leave();
}

static LnvResult dt_act(void *user, uint32_t what)
{
    LNV_UNUSED(user);
    switch (what) {
    case DT_DESK_ACT_COPY: return dt_copy();
    case DT_DESK_ACT_PASTE: return dt_paste();
    case DT_DESK_ACT_GLASS: return dt_glass_windows();
    case DT_DESK_ACT_FULL: return dt_full_enter(true);
    default: return LNV_ERR_INVALID_ARGUMENT;
    }
}

/* ==== Gone and back =========================================================================== */

static void dt_on_gone(void *user, uint32_t what)
{
    static const char *const names[] = {"锁屏", "解锁", "屏幕灭了", "屏幕亮了", "睡了", "醒了"};
    const int64_t now = lnv_time_now_ns();
    LNV_UNUSED(user);
    if (d.p == NULL || what >= LNV_ARRAY_COUNT(names)) return;
    dt_report_line(d.p->report, "桌面：%s", names[what]);
    if (what == DT_DESK_LOCKED || what == DT_DESK_DARK || what == DT_DESK_ASLEEP) {
        if (!d.away) d.gone_ns = now;
        d.away = true;
    } else if (d.away && what != DT_DESK_AWAKE) {              /* the screen of a Mac that wakes up is still dark */
        d.back_ns = now;
        lnv_window_request_frame(d.window);
        if (what == DT_DESK_UNLOCKED) d.away = false;
    }
}

void dt_desk_program_shown(int64_t shown_ns, int64_t taken_ns)
{
    if (d.p == NULL) return;
    if (d.back_ns != 0 && shown_ns > d.back_ns) {
        const double took = (double)(shown_ns - d.back_ns) / 1e6, gone = (double)(d.back_ns - d.gone_ns) / 1e9;
        d.back_ns = 0;
        dt_desk_done(d.p, DT_DESK_LOCK, DT_DESK_FIRST);
        dt_desk_say(d.p, DT_DESK_LOCK, "离开了 %.0f 秒，回来以后 %.0f 毫秒看见第一帧", gone, took);
    }
    if (d.full == DT_FULL_ON && taken_ns != 0 && shown_ns > taken_ns) {
        d.seen[d.layer_off].frames += 1u;
        d.seen[d.layer_off].lag_ns += shown_ns - taken_ns;
    }
}

static void dt_on_resize_live(void *user, bool ended, const DtDeskResizeHw *hw)
{
    LNV_UNUSED(user);
    if (d.p == NULL) return;
    if (!ended) {
        d.resizing = true;
        d.resize_begin_ns = lnv_time_now_ns();
        d.resize_last_ns = d.resize_gap_sum_ns = d.resize_gap_max_ns = 0;
        d.resize_steps = d.resize_gaps = 0u;
        d.resize_w = d.resize_h = 0;
        lnv_platform_window_size(d.w, &d.resize_w, &d.resize_h);
        return;
    }
    d.resizing = false;
    if (d.resize_steps == 0u) return;
    {
        static LnvFrameStats stats[256];
        const uint32_t wid = lnv_window_id(d.window);
        const uint32_t n = lnv_app_frame_stats(d.app, stats, (uint32_t)LNV_ARRAY_COUNT(stats));
        uint32_t i, frames = 0u;
        int64_t lay_acq_ns = 0, draw_ns = 0, present_ns = 0;
        DtDeskResize sum;
        memset(&sum, 0, sizeof(sum));
        for (i = 0u; i < n; ++i) {
            if (stats[i].window_id != wid || stats[i].t_input_ns < d.resize_begin_ns) continue;
            if ((stats[i].flags & LNV_FRAME_STATS_LIVE_RESIZE) == 0u) continue;
            if (stats[i].t_record_begin_ns >= stats[i].t_input_ns) lay_acq_ns += stats[i].t_record_begin_ns - stats[i].t_input_ns;
            if (stats[i].t_submit_end_ns >= stats[i].t_record_begin_ns) draw_ns += stats[i].t_submit_end_ns - stats[i].t_record_begin_ns;
            if (stats[i].t_present_end_ns >= stats[i].t_submit_end_ns) present_ns += stats[i].t_present_end_ns - stats[i].t_submit_end_ns;
            frames += 1u;
        }
        sum.steps = d.resize_steps;
        sum.frames = frames;
        if (d.resize_gaps > 0u) sum.avg_gap_ms = (double)d.resize_gap_sum_ns / d.resize_gaps / 1e6;
        sum.max_gap_ms = (double)d.resize_gap_max_ns / 1e6;
        if (hw != NULL) {
            sum.wait_ms = hw->wait_ms;
            sum.next_ms = hw->next_ms;
            sum.sched_ms = hw->sched_ms;
        }
        if (frames > 0u) {
            const double lay_acq_ms = (double)lay_acq_ns / frames / 1e6;
            sum.layout_ms = lay_acq_ms > sum.next_ms ? lay_acq_ms - sum.next_ms : 0.0;
            sum.draw_ms = (double)draw_ns / frames / 1e6;
            sum.present_ms = (double)present_ns / frames / 1e6;
        }
        dt_desk_resize_tell(d.p, &sum);
    }
}

void dt_desk_program_event(const LnvEvent *event)
{
    if (d.p == NULL || event->window_id != lnv_window_id(d.window)) return;
    if (event->type == LNV_EVENT_WINDOW_RESIZED && d.resizing) {
        if (event->u.window.width != d.resize_w || event->u.window.height != d.resize_h) {
            const int64_t now = lnv_time_now_ns();
            if (d.resize_steps > 0u) {
                const int64_t gap = now - d.resize_last_ns;
                d.resize_gap_sum_ns += gap;
                if (gap > d.resize_gap_max_ns) d.resize_gap_max_ns = gap;
                d.resize_gaps += 1u;
            }
            d.resize_last_ns = now;
            d.resize_w = event->u.window.width;
            d.resize_h = event->u.window.height;
            d.resize_steps += 1u;
        }
    }
    if (event->type == LNV_EVENT_WINDOW_ENTER_FULLSCREEN && d.full == DT_FULL_COMES) d.full = DT_FULL_ON;
    if (event->type == LNV_EVENT_WINDOW_LEAVE_FULLSCREEN) {    /* also by the user, before there are two answers */
        d.full = DT_FULL_OFF;
        if (d.p->page == DT_PAGE_FULL) dt_full_leave();
    }
}

/* ==== Beginning and end ======================================================================= */

LnvResult dt_desk_program_begin(LnvApp *app, LnvWindow *window, DtPages *pages, const char *folder)
{
    LnvResult r;
    memset(&d, 0, sizeof(d));
    d.app = app;
    d.window = window;
    d.w = lnv_window_platform(window);
    d.p = pages;
    d.ours = -1;
    d.host.act = dt_act;
    d.host.answer = dt_answer;
    lnv_strbuf_init(&d.file, lnv_default_allocator());
    r = lnv_strbuf_appendf(&d.file, "%s/out", folder);
    if (r == LNV_OK) r = lnv_fs_make_dir(lnv_strbuf_cstr(&d.file), LNV_FS_PARENTS);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(&d.file, "/lunivect.txt");
    if (r == LNV_OK) d.host.file = lnv_strbuf_cstr(&d.file);
    else dt_report_line(pages->report, "没有地方放要拖出去的文件：%s", lnv_result_name(r));
    r = lnv_app_enable_drag_drop(app, 0u);
    if (r != LNV_OK) dt_report_line(pages->report, "拖放开不起来：%s", lnv_result_name(r));
    dt_desk_set(pages, &d.host);
    d.menu_set = dt_menus();
    if (d.menu_set != LNV_OK) dt_report_line(pages->report, "菜单做不出来：%s", lnv_result_name(d.menu_set));
    dt_desk_watch(dt_on_gone, NULL);
    dt_desk_resize_watch(d.w, dt_on_resize_live, NULL);
    return LNV_OK;
}

void dt_desk_program_end(void)
{
    uint32_t i;
    if (d.p == NULL) return;
    dt_desk_resize_watch(NULL, NULL, NULL);
    dt_desk_watch(NULL, NULL);
    (void)dt_put_back(d.ours);                                 /* still what we have copied: nobody needs that any more */
    d.p = NULL;
    for (i = 0u; i < DT_GLASS; ++i) if (d.glass[i].window != NULL) lnv_window_destroy(d.glass[i].window);
    lnv_menu_model_destroy(d.menu);
    lnv_strbuf_destroy(&d.file);
    memset(&d, 0, sizeof(d));
}

/* ==== --self-test ============================================================================= */

static void dt_wait_line(void *user, const char *line) { dt_report_line((DtReport *)user, "桌面：%s", line); }

DtSystemStep dt_desk_program_step(uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what))
{
    DtSystemStep s;
    memset(&s, 0, sizeof(s));
    s.wait_ms = 100u;
    switch (step) {
    case 0u:
        expect(d.menu_set == LNV_OK, "菜单做好了");
        dt_desk_waits(dt_wait_line, d.p->report);
        expect(dt_glass_windows() == LNV_OK, "三种窗口背景都开得了");
        s.wait_ms = 1500u;
        break;
    case 1u: {
        uint32_t i, have = 0u;
        for (i = 0u; i < DT_GLASS; ++i) {
            if (d.glass[i].window == NULL) continue;
            have += lnv_window_material(d.glass[i].window) != LNV_WINDOW_MATERIAL_NONE ? 1u : 0u;
            (void)lnv_platform_window_hide(lnv_window_platform(d.glass[i].window));
        }
        dt_report_line(d.p->report, "桌面：%u 个窗口里有 %u 个真的有背景", DT_GLASS, have);
        expect(dt_full_enter(false) == LNV_OK, "进全屏");
        break;
    }
    case 2u:
        if (!dt_step_wait(&s, d.full == DT_FULL_ON, waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(d.full == DT_FULL_ON, "已经全屏");
        s.wait_ms = DT_FULL_MS;
        break;
    case 3u:
        expect(dt_full_layer_off() == LNV_OK, "拖放那一层在，关得掉");
        s.wait_ms = DT_FULL_MS;
        break;
    case 4u:
        dt_full_lag();
        dt_full_leave();
        break;
    case 5u:
        if (!dt_step_wait(&s, d.full == DT_FULL_OFF, waited_ms, DT_STEP_PATIENCE_MS)) break;
        expect(d.full == DT_FULL_OFF, "从全屏回来");
        s.wait_ms = 1000u;                                     /* the system's animation */
        break;
    default:
        dt_desk_forget(d.p, DT_DESK_GLASS);                    /* somebody still has to look at them */
        s.done = true;
        break;
    }
    return s;
}
