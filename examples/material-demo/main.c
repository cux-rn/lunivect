/*
 * Materials under a window (RFC-0054 §4): four windows, one for each material and an ordinary one. For looking at, not a test.
 * SPDX-License-Identifier: MIT
 *
 * What an application does for it is one line, LnvWindowDesc::material. Where the system has no materials the window is an ordinary
 * one; the line at the top of each window says what it really has.
 */
#include "lunivect/app.h"

#include <stdio.h>
#include <string.h>

enum { DEMO_WINDOWS = 4, DEMO_W = 560, DEMO_H = 400 };

typedef struct DemoKind {
    LnvWindowMaterial material;
    LnvPlatformWindowFlags flags;
    const char *title;
    const char *look;                       /* what to look at */
} DemoKind;

static const DemoKind demo_kinds[DEMO_WINDOWS] = {
    {LNV_WINDOW_MATERIAL_MAIN, 0u, "1 主窗口（云母）",
     "· 整个背景带一点桌面壁纸的颜色，很淡；看不到后面的窗口。\n"
     "· 把窗口拖到壁纸颜色不同的地方，背景颜色慢慢跟着变。\n"
     "· 标题栏和下面是连着的一整片，中间没有线。\n"
     "· 点一下别的窗口，这里变成纯色：这是系统做的，正常。"},
    {LNV_WINDOW_MATERIAL_TABBED, LNV_PLATFORM_WINDOW_CUSTOM_CHROME, "2 带标签页的窗口（另一种云母），标题栏是自己画的",
     "· 比 1 号窗口的壁纸颜色更明显一点。\n"
     "· 右上角只有一套按钮，下面没有透出系统的另一套。\n"
     "· 四个角是圆的，窗口外面有阴影，和 1 号一样。\n"
     "· 拖标题栏能移动，双击能最大化，拖边能改大小。"},
    {LNV_WINDOW_MATERIAL_TRANSIENT, 0u, "3 临时面板（亚克力）",
     "· 能看到后面的窗口和桌面，是模糊的。\n"
     "· 把它拖到别的窗口上面，后面的东西跟着动。\n"
     "· 点一下别的窗口，这里变成纯色：这是系统做的，正常。"},
    {LNV_WINDOW_MATERIAL_NONE, 0u, "4 普通窗口，用来对比",
     "· 背景是主题的纯色，和以前一样。\n"
     "· 切换深浅时，标题栏跟着系统设置，不跟着这里的主题。"},
};

static const char demo_all[] =
    "每个窗口都看：拖右边和下边快速改大小，边上不闪黑、不露出桌面。切换深浅，字一直看得清，标题栏也跟着变（4 号除外）。"
    "高对比度主题下 1、2、3 号的背景都是不透明的。";

typedef struct Demo Demo;

typedef struct DemoWindow {
    Demo *demo;
    LnvWindow *win;
    LnvUi *ui;
    LnvNode has, panel, look, all;
    uint32_t index;
} DemoWindow;

struct Demo {
    LnvApp *app;
    LnvBuiltinTheme theme;
    int say;                                /* the lines are written this many times more */
    DemoWindow windows[DEMO_WINDOWS];
};

/* ==== The page ================================================================================ */

static LnvResult demo_padding(LnvUi *ui, LnvNode n, LnvThickness t)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = t;
    return lnv_node_set(ui, n, LNV_PROP_PADDING, &v);
}

static LnvResult demo_text(LnvUi *ui, LnvNode parent, const char *utf8, float size, LnvNode *out)
{
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_set_float(ui, n, LNV_PROP_FONT_SIZE, size);
    if (r == LNV_OK) r = lnv_node_set_enum(ui, n, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_WORD);
    if (r == LNV_OK) r = lnv_node_append(ui, parent, n);
    if (out != NULL) *out = n;
    return r;
}

static LnvResult demo_button(LnvUi *ui, LnvNode parent, const char *utf8, LnvUiHandlerFn on_click, void *user)
{
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_on(ui, n, LNV_UI_EVENT_CLICK, 0u, on_click, user, NULL);
    if (r == LNV_OK) r = lnv_node_append(ui, parent, n);
    return r;
}

/* The three buttons of a title bar that the application draws. App has the commands. */
static LnvResult demo_chrome_button(LnvUi *ui, LnvNode bar, const char *icon, const char *command, LnvWindowHit hit)
{
    LnvNode b = {0u}, i = {0u}, everywhere = {0u};
    LnvValue v;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_BUTTON, &b);
    if (r == LNV_OK) r = lnv_node_set_length(ui, b, LNV_PROP_WIDTH, lnv_length_dp(44.0f));
    if (r == LNV_OK) r = lnv_node_set_length(ui, b, LNV_PROP_HEIGHT, lnv_length_dp(32.0f));
    if (r == LNV_OK) r = lnv_node_set_enum(ui, b, LNV_PROP_VARIANT, 2u);   /* ghost */
    if (r == LNV_OK) r = lnv_node_set_enum(ui, b, LNV_PROP_WINDOW_CHROME, hit);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_COMMAND;
    if (r == LNV_OK && lnv_ui_find_command(ui, command, everywhere, &v.u.command) == LNV_OK) r = lnv_node_set(ui, b, LNV_PROP_COMMAND, &v);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_ICON, &i);
    if (r == LNV_OK) r = lnv_node_set_string(ui, i, LNV_PROP_ICON_NAME, icon);
    if (r == LNV_OK) r = lnv_node_set_float(ui, i, LNV_PROP_ICON_SIZE, 14.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, b, i);
    if (r == LNV_OK) r = lnv_node_append(ui, bar, b);
    return r;
}

static LnvResult demo_title_bar(LnvUi *ui, LnvNode column, const char *title)
{
    LnvNode bar = {0u}, text = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_ROW, &bar);
    if (r == LNV_OK) r = lnv_node_set_length(ui, bar, LNV_PROP_HEIGHT, lnv_length_dp(40.0f));
    if (r == LNV_OK) r = lnv_node_set_enum(ui, bar, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CAPTION);
    if (r == LNV_OK) r = lnv_node_set_enum(ui, bar, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
    if (r == LNV_OK) r = demo_padding(ui, bar, lnv_thickness(16.0f, 0.0f, 4.0f, 0.0f));
    if (r == LNV_OK) r = lnv_node_append(ui, column, bar);
    if (r == LNV_OK) r = demo_text(ui, bar, title, 13.0f, &text);
    if (r == LNV_OK) r = lnv_node_set_length(ui, text, LNV_PROP_WIDTH, lnv_length_fill(1.0f));
    if (r == LNV_OK) r = demo_chrome_button(ui, bar, "minimize", "window.minimize", LNV_WINDOW_HIT_MINIMIZE);
    if (r == LNV_OK) r = demo_chrome_button(ui, bar, "maximize", "window.maximize", LNV_WINDOW_HIT_MAXIMIZE);
    if (r == LNV_OK) r = demo_chrome_button(ui, bar, "close", "window.close", LNV_WINDOW_HIT_CLOSE);
    return r;
}

/* The panel is half transparent, so the material shows through it, too. */
static LnvResult demo_colors(LnvUi *ui, LnvNode panel, LnvBuiltinTheme theme)
{
    const bool dark = theme == LNV_BUILTIN_THEME_DARK;
    LnvValue v;
    LnvResult r;
    if (theme == LNV_BUILTIN_THEME_HIGH_CONTRAST) {
        r = lnv_node_clear(ui, panel, LNV_PROP_BACKGROUND);
        if (r == LNV_OK) r = lnv_node_clear(ui, panel, LNV_PROP_BORDER_BRUSH);
        return r;
    }
    v = lnv_value_brush(lnv_paint_solid(dark ? lnv_color8(255u, 255u, 255u, 15u) : lnv_color8(255u, 255u, 255u, 150u)));
    r = lnv_node_set(ui, panel, LNV_PROP_BACKGROUND, &v);
    v = lnv_value_brush(lnv_paint_solid(dark ? lnv_color8(255u, 255u, 255u, 24u) : lnv_color8(0u, 0u, 0u, 20u)));
    if (r == LNV_OK) r = lnv_node_set(ui, panel, LNV_PROP_BORDER_BRUSH, &v);
    return r;
}

static LnvResult demo_build(LnvUi *ui, uint32_t index, LnvUiHandlerFn on_theme, LnvUiHandlerFn on_contrast, LnvUiHandlerFn on_material, DemoWindow *w)
{
    const DemoKind *k = &demo_kinds[index];
    LnvNode page = {0u}, body = {0u}, inner = {0u}, buttons = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    if (r == LNV_OK && (k->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) != 0u) r = demo_title_bar(ui, page, k->title);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &body);
    if (r == LNV_OK) r = demo_padding(ui, body, lnv_thickness(20.0f, 14.0f, 20.0f, 20.0f));
    if (r == LNV_OK) r = lnv_node_set_float(ui, body, LNV_PROP_GAP, 12.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, page, body);
    if (r == LNV_OK) r = demo_text(ui, body, "", 14.0f, &w->has);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_PANEL, &w->panel);
    if (r == LNV_OK) r = demo_padding(ui, w->panel, lnv_thickness_all(14.0f));
    if (r == LNV_OK) r = lnv_node_append(ui, body, w->panel);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &inner);
    if (r == LNV_OK) r = lnv_node_set_float(ui, inner, LNV_PROP_GAP, 10.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, w->panel, inner);
    if (r == LNV_OK) r = demo_text(ui, inner, k->look, 14.0f, &w->look);
    if (r == LNV_OK) r = demo_text(ui, inner, demo_all, 13.0f, &w->all);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_ROW, &buttons);
    if (r == LNV_OK) r = lnv_node_set_float(ui, buttons, LNV_PROP_GAP, 8.0f);
    if (r == LNV_OK) r = lnv_node_append(ui, body, buttons);
    if (r == LNV_OK) r = demo_button(ui, buttons, "切换深浅", on_theme, w);
    if (r == LNV_OK) r = demo_button(ui, buttons, "高对比度", on_contrast, w);
    if (r == LNV_OK && k->material != LNV_WINDOW_MATERIAL_NONE) r = demo_button(ui, buttons, "这个窗口换一种材质", on_material, w);
    if (r == LNV_OK) r = demo_colors(ui, w->panel, LNV_BUILTIN_THEME_LIGHT);
    return r;
}

static LnvResult demo_say(LnvUi *ui, LnvNode text, LnvWindowMaterial wanted, LnvWindowMaterial has)
{
    static const char *const names[] = {"没有，不透明的底色", "主窗口（云母）", "带标签页的窗口（另一种云母）", "临时面板（亚克力）"};
    char line[256];
    (void)snprintf(line, sizeof(line), "现在的材质：%s%s", names[has],
                   wanted != has ? "。要的不是这个：高对比度主题不用材质；不是高对比度的话，就是系统或显卡后端不支持" : "");
    return lnv_node_set_string(ui, text, LNV_PROP_TEXT, line);
}

/* ==== The application ========================================================================= */

static LnvWindowMaterial demo_wanted[DEMO_WINDOWS];

static void demo_refresh(Demo *d)
{
    uint32_t i;
    for (i = 0u; i < (uint32_t)DEMO_WINDOWS; ++i) {
        DemoWindow *w = &d->windows[i];
        (void)demo_colors(w->ui, w->panel, d->theme);
        (void)demo_say(w->ui, w->has, demo_wanted[i], lnv_window_material(w->win));
        lnv_window_request_frame(w->win);
    }
}

/* A window gets its material with a frame, so what it has is known a little later. */
static void demo_later(Demo *d)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_USER;
    (void)lnv_platform_push_event(lnv_app_platform(d->app), &ev);
}

static void demo_use_theme(Demo *d, LnvBuiltinTheme theme)
{
    LnvTheme *t = NULL;
    if (lnv_theme_create_builtin(lnv_app_context(d->app), theme, NULL, &t) != LNV_OK) return;
    if (lnv_app_set_theme(d->app, t) == LNV_OK) d->theme = theme;
    lnv_theme_release(t);
    d->say = 3;
    demo_later(d);
}

static void demo_on_theme(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Demo *d = ((DemoWindow *)user)->demo;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    demo_use_theme(d, d->theme == LNV_BUILTIN_THEME_DARK ? LNV_BUILTIN_THEME_LIGHT : LNV_BUILTIN_THEME_DARK);
}

static void demo_on_contrast(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    demo_use_theme(((DemoWindow *)user)->demo, LNV_BUILTIN_THEME_HIGH_CONTRAST);
}

static void demo_on_material(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DemoWindow *w = (DemoWindow *)user;
    const LnvWindowMaterial next = demo_wanted[w->index] % LNV_WINDOW_MATERIAL_TRANSIENT + 1u;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (lnv_window_set_material(w->win, next) != LNV_OK) return;
    demo_wanted[w->index] = next;
    w->demo->say = 3;
    demo_later(w->demo);
}

/* App closes the windows, and ends with the last one. */
static bool demo_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    Demo *d = (Demo *)user;
    LNV_UNUSED(app);
    if (ev->type != LNV_EVENT_USER) return false;
    demo_refresh(d);
    if (--d->say > 0) demo_later(d);
    return true;
}

/* Two by two in the middle of the first display. */
static void demo_place(Demo *d, uint32_t index)
{
    LnvDisplayInfoEx di = lnv_display_info_ex_default();
    LnvPlatformWindow *pw = lnv_window_platform(d->windows[index].win);
    int32_t w, h, gap, left, top;
    if (lnv_platform_display_info_ex(lnv_app_platform(d->app), 0u, &di) != LNV_OK) return;
    w = (int32_t)((float)DEMO_W * di.coord_scale);
    h = (int32_t)((float)(DEMO_H + 32) * di.coord_scale);
    gap = (int32_t)(24.0f * di.coord_scale);
    left = di.usable_x + (di.usable_w - 2 * w - gap) / 2;
    top = di.usable_y + (di.usable_h - 2 * h - gap) / 2;
    if (left < di.usable_x) left = di.usable_x;
    if (top < di.usable_y) top = di.usable_y;
    left += (int32_t)(index % 2u) * (w + gap);
    top += (int32_t)(index / 2u) * (h + gap);
    /* On a small display they lie over each other, but all title bars can be reached. */
    if (left + w > di.usable_x + di.usable_w) left = di.usable_x + di.usable_w - w;
    if (top + h > di.usable_y + di.usable_h) top = di.usable_y + di.usable_h - h;
    (void)lnv_platform_window_set_position(pw, left, top);
}

int main(void)
{
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    Demo d;
    LnvResult r;
    uint32_t i;
    memset(&d, 0, sizeof(d));
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    ad.app_name = "Lunivect material-demo";
    ad.callbacks.user = &d;
    ad.callbacks.event = demo_on_event;
    r = lnv_app_create(ctx, &ad, &d.app);
    if (r == LNV_OK) {
        demo_use_theme(&d, lnv_platform_system_theme(lnv_app_platform(d.app)) == LNV_THEME_DARK ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT);
    }
    for (i = 0u; r == LNV_OK && i < (uint32_t)DEMO_WINDOWS; ++i) {
        LnvWindowDesc wd = lnv_window_desc_default();
        DemoWindow *w = &d.windows[i];
        w->demo = &d;
        w->index = i;
        wd.title = demo_kinds[i].title;
        wd.width = DEMO_W;
        wd.height = DEMO_H;
        wd.min_width = 420;
        wd.min_height = 320;
        wd.ui = true;
        wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN | demo_kinds[i].flags;
        wd.material = demo_wanted[i] = demo_kinds[i].material;
        r = lnv_window_create(d.app, &wd, &w->win);
        if (r != LNV_OK) break;
        w->ui = lnv_window_ui(w->win);
        r = lnv_ui_register_builtin_widgets(w->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
        if (r == LNV_OK) r = demo_build(w->ui, i, demo_on_theme, demo_on_contrast, demo_on_material, w);
        if (r == LNV_OK) demo_place(&d, i);
        if (r == LNV_OK) r = lnv_platform_window_show(lnv_window_platform(w->win));
    }
    if (r == LNV_OK) {
        demo_refresh(&d);
        r = lnv_app_run(d.app);
    }
    if (r != LNV_OK) fprintf(stderr, "material-demo: %s: %s\n", lnv_result_name(r), lnv_context_last_error(ctx));
    for (i = 0u; i < (uint32_t)DEMO_WINDOWS; ++i) lnv_window_destroy(d.windows[i].win);
    lnv_app_destroy(d.app);
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
}
