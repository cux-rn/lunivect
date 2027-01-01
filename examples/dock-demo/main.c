/*
 * Tabs that are dragged (RFC-0023 §2.7): a DockSpace with panels that say what to try. For looking at, not a test.
 * SPDX-License-Identifier: MIT
 *
 * The DockSpace does all of it itself. What an application adds is the panels, and that it keeps the layout when that changes.
 */
#include "lunivect/app.h"
#include "lunivect/ui_pro.h"

#include <stdio.h>
#include <string.h>

enum { DEMO_PANELS = 7 };

typedef struct DemoPanel {
    const char *id, *title;
    const char *beside;                     /* and where: an id from above */
    LnvDockDropZone zone;
    float ratio;
    bool stays;                             /* cannot become a window */
    const char *text;
} DemoPanel;

static const DemoPanel demo_panels[DEMO_PANELS] = {
    {"start", "先看这里", NULL, LNV_DOCK_DROP_CENTER, 0.5f, false,
     "每个面板写着一件要试的事，按住它的标签拖就行。\n\n"
     "1. 沿标签栏拖：标签跟着鼠标，别的让开；松开就换了位置。\n"
     "2. 拖到别的面板上：中间出来五个标记。鼠标放在标记上，蓝色盖住的就是松开以后它占的地方。\n"
     "3. 拖的时候按 Esc：回到原处，什么都没变。\n\n"
     "下面那一行写着布局变了几次：只有松开而且真的换了地方才加一。"},
    {"edge", "停到整条边", "start", LNV_DOCK_DROP_CENTER, 0.5f, false,
     "把这个标签拖到窗口最左、最右、最下的边上（或者放在边上的那个标记上）：它会占整条边，不是只占旁边那一组。"},
    {"back", "拖出去再拖回来", "start", LNV_DOCK_DROP_CENTER, 0.5f, false,
     "1. 把这个标签拖到窗口外面松开：在那里变成一个小窗口，鼠标还在标签上，大小和原来差不多。\n"
     "2. 按住小窗口里的标签（不是标题栏），拖回大窗口：标记照样出来，松开就停回去，小窗口关掉。\n"
     "3. 拖两个出去，再把一个拖进另一个小窗口里。\n"
     "4. 大窗口被小窗口盖住的地方，拖过去停的应该是小窗口。"},
    {"files", "文件", "start", LNV_DOCK_DROP_LEFT, 0.25f, false,
     "单独在一组里。拖到自己身上松开：不动。拖到右边那一组的左边：也不动，它本来就在那里。"},
    {"search", "搜索", "files", LNV_DOCK_DROP_CENTER, 0.5f, false, "和“文件”在一组，可以互换位置。"},
    {"output", "输出", "start", LNV_DOCK_DROP_BOTTOM, 0.3f, false, "很矮的一组：放不下五个标记，只按鼠标靠近哪一边算，靠近中间就是合并标签。"},
    {"stays", "不能出去的", "output", LNV_DOCK_DROP_CENTER, 0.5f, true,
     "这个面板不许变成窗口。拖到窗口外面：鼠标变成禁止的样子，松开留在原处。拖进小窗口也不行。"},
};

typedef struct Demo {
    LnvApp *app;
    LnvWindow *win;
    LnvUi *ui;
    LnvNode dock, status;
    LnvBuiltinTheme theme;
    LnvStrBuf first;                        /* the layout to go back to */
    uint32_t changes;
} Demo;

static LnvResult demo_padding(LnvUi *ui, LnvNode n, LnvThickness t)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = t;
    return lnv_node_set(ui, n, LNV_PROP_PADDING, &v);
}

static LnvResult demo_text(LnvUi *ui, LnvNode parent, const char *utf8, LnvNode *out)
{
    LnvNode n = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, &n);
    if (r == LNV_OK) r = lnv_node_set_string(ui, n, LNV_PROP_TEXT, utf8);
    if (r == LNV_OK) r = lnv_node_set_float(ui, n, LNV_PROP_FONT_SIZE, 14.0f);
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

static LnvResult demo_say(Demo *d)
{
    char line[96];
    (void)snprintf(line, sizeof(line), "布局变了 %u 次", (unsigned)d->changes);
    return lnv_node_set_string(d->ui, d->status, LNV_PROP_TEXT, line);
}

/* An application writes lnv_dock_space_save_layout to a file here. */
static void demo_on_layout(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Demo *d = (Demo *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    d->changes++;
    (void)demo_say(d);
}

static void demo_on_reset(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Demo *d = (Demo *)user;
    LNV_UNUSED(ev);
    if (lnv_dock_space_load_layout(ui, d->dock, lnv_strbuf_cstr(&d->first), d->first.len) != LNV_OK) return;
    d->changes = 0u;
    (void)demo_say(d);
}

static void demo_use_theme(Demo *d, LnvBuiltinTheme theme)
{
    LnvTheme *t = NULL;
    if (lnv_theme_create_builtin(lnv_app_context(d->app), theme, NULL, &t) != LNV_OK) return;
    if (lnv_app_set_theme(d->app, t) == LNV_OK) d->theme = theme;
    lnv_theme_release(t);
}

static void demo_on_theme(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Demo *d = (Demo *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    demo_use_theme(d, d->theme == LNV_BUILTIN_THEME_LIGHT ? LNV_BUILTIN_THEME_DARK
                      : d->theme == LNV_BUILTIN_THEME_DARK ? LNV_BUILTIN_THEME_HIGH_CONTRAST : LNV_BUILTIN_THEME_LIGHT);
}

static LnvResult demo_build(Demo *d)
{
    LnvUi *ui = d->ui;
    LnvNode page = {0u}, bar = {0u};
    uint32_t i;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &page);
    if (r == LNV_OK) r = lnv_node_append(ui, lnv_ui_root(ui), page);
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_DOCK_SPACE, &d->dock);
    if (r == LNV_OK) r = lnv_node_set_length(ui, d->dock, LNV_PROP_HEIGHT, lnv_length_fill(1.0f));
    if (r == LNV_OK) r = lnv_node_set_bool(ui, d->dock, LNV_PROP_ALLOW_CLOSE, false);
    if (r == LNV_OK) r = lnv_node_append(ui, page, d->dock);
    for (i = 0u; r == LNV_OK && i < (uint32_t)DEMO_PANELS; ++i) {
        const DemoPanel *p = &demo_panels[i];
        LnvDockPanelDesc desc = lnv_dock_panel_desc_default();
        desc.panel_id = p->id;
        desc.title_utf8 = p->title;
        desc.floatable = !p->stays;
        r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &desc.content);
        if (r == LNV_OK) r = demo_padding(ui, desc.content, lnv_thickness_all(14.0f));
        if (r == LNV_OK) r = demo_text(ui, desc.content, p->text, NULL);
        if (r == LNV_OK) r = lnv_dock_space_add_panel(ui, d->dock, &desc, p->beside, p->zone, p->ratio);
    }
    if (r == LNV_OK) r = lnv_dock_space_activate_panel(ui, d->dock, "start");
    if (r == LNV_OK) r = lnv_node_create(ui, LNV_WIDGET_ROW, &bar);
    if (r == LNV_OK) r = demo_padding(ui, bar, lnv_thickness(14.0f, 8.0f, 14.0f, 8.0f));
    if (r == LNV_OK) r = lnv_node_set_float(ui, bar, LNV_PROP_GAP, 12.0f);
    if (r == LNV_OK) r = lnv_node_set_enum(ui, bar, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_CENTER);
    if (r == LNV_OK) r = lnv_node_append(ui, page, bar);
    if (r == LNV_OK) r = demo_button(ui, bar, "恢复开始时的布局", demo_on_reset, d);
    if (r == LNV_OK) r = demo_button(ui, bar, "深色 / 高对比度 / 浅色", demo_on_theme, d);
    if (r == LNV_OK) r = demo_text(ui, bar, "", &d->status);
    if (r == LNV_OK) r = demo_say(d);
    if (r == LNV_OK) r = lnv_dock_space_save_layout(ui, d->dock, &d->first);
    if (r == LNV_OK) r = lnv_node_on(ui, d->dock, LNV_UI_EVENT_LAYOUT_CHANGE, 0u, demo_on_layout, d, NULL);
    return r;
}

int main(void)
{
    LnvContext *ctx = NULL;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    Demo d;
    LnvResult r;
    memset(&d, 0, sizeof(d));
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    lnv_strbuf_init(&d.first, lnv_default_allocator());
    ad.app_name = "Lunivect dock-demo";
    r = lnv_app_create(ctx, &ad, &d.app);
    if (r == LNV_OK) {
        demo_use_theme(&d, lnv_platform_system_theme(lnv_app_platform(d.app)) == LNV_THEME_DARK ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT);
        wd.title = "拖标签";
        wd.width = 960;
        wd.height = 640;
        wd.min_width = 480;
        wd.min_height = 360;
        wd.ui = true;
        r = lnv_window_create(d.app, &wd, &d.win);
    }
    if (r == LNV_OK) {
        d.ui = lnv_window_ui(d.win);
        r = lnv_ui_register_builtin_widgets(d.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO);
    }
    if (r == LNV_OK) r = demo_build(&d);
    if (r == LNV_OK) r = lnv_app_run(d.app);
    if (r != LNV_OK) fprintf(stderr, "dock-demo: %s: %s\n", lnv_result_name(r), lnv_context_last_error(ctx));
    lnv_window_destroy(d.win);
    lnv_app_destroy(d.app);
    lnv_strbuf_destroy(&d.first);
    lnv_context_destroy(ctx);
    return r == LNV_OK ? 0 : 1;
}
