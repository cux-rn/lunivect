/*
 * Lunivect App - lnv_app_set_menu_model on real windows (RFC-0028 §2.4, T5-WB-02).
 * The native menu of macOS is a stand-in: the menu functions of the platform backend are replaced, so the
 * bridge runs on every desktop. The real NSMenu is not covered here.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "app_menu_bridge_internal.h"
#include "../platform/platform_internal.h"
#include "../gpu/test_backend.h"
#include "lunivect/core/time.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AMW_MAX_ITEMS 600u

typedef struct AmwItem_ {
    uint32_t id;
    uint32_t role;
    uint32_t kind;
    char label[64];
    bool enabled;
    bool checked;
    LnvAppMenuShortcut shortcut;
} AmwItem_;

/* The stand-in for the native menu. The platform functions have no user pointer. */
static struct {
    const LnvPlatformBackendIface *orig;
    bool native;
    LnvResult result;      /* of the next pushes */
    uint32_t pushes;
    uint32_t states;
    uint64_t epoch;
    AmwItem_ items[AMW_MAX_ITEMS];
    uint32_t count;
} g_amw_menu;

/* True: no window is opened. The platform is the one for hosts and the graphics device the one for tests. */
static bool g_amw_host;
static TestBackend g_amw_tb;
static const LnvPlatformBackendIface *g_amw_real;
static LnvPlatformBackendIface g_amw_windowless;

static LnvResult amw_window_create_(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    LnvPlatformWindowDesc d = *desc;
    d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.host_surface.window = w;
    d.host_scale = 1.0f;
    d.min_width = d.min_height = 0;
    d.parent = NULL;
    d.flags &= LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_RESIZABLE;
    return g_amw_real->window_create(p, w, &d);
}

static LnvResult amw_window_show_(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(show);
    return LNV_OK;
}

/* Only so that there is one: amw_init_ puts amw_set_state_ before it. */
static LnvResult amw_host_state_(void *user, uint32_t item_id, bool enabled, bool checked)
{
    LNV_UNUSED(user);
    LNV_UNUSED(item_id);
    LNV_UNUSED(enabled);
    LNV_UNUSED(checked);
    return LNV_ERR_UNSUPPORTED;
}

static LnvResult amw_create_platform_(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out)
{
    LnvPlatformDesc d = *desc;
    LnvResult r;
    d.backend = LNV_PLATFORM_BACKEND_HOST;
    r = lnv_platform_create(ctx, &d, out);
    if (r != LNV_OK) return r;
    g_amw_real = (*out)->be;
    g_amw_windowless = *g_amw_real;
    g_amw_windowless.window_create = amw_window_create_;
    g_amw_windowless.window_show = amw_window_show_;
    (*out)->be = &g_amw_windowless;
    (*out)->host.set_app_menu_item_state = amw_host_state_;
    return LNV_OK;
}

static LnvResult amw_create_device_(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out)
{
    LNV_UNUSED(desc);
    return lnv_gpu_device_create_custom(ctx, NULL, &g_amw_tb.iface, &g_amw_tb, out);
}

typedef struct AmwFx_ {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvApp *app;
    LnvPlatform *plat;
    LnvPlatformBackendIface be;
    LnvLogSink sink;
    LnvMenuModel *m;
    uint32_t missing_bar_warnings;
    uint32_t error_logs;
    uint32_t close_requests;
    uint32_t events;
    LnvWindow *w1, *w2;
    LnvUi *u1, *u2;
    LnvNode bar1, bar2, tf, btn, panel;    /* in w1: Column [ bar1, tf, btn, panel ] */
    uint32_t id1, id2;
} AmwFx_;

/* How often a command ran, in which UI, and what it does then. */
typedef struct AmwRuns_ {
    uint32_t n;
    LnvUi *ui;
    void (*then)(LnvUi *ui, LnvCommand cmd, void *user);
    void *user;
} AmwRuns_;

static void amw_run_(LnvUi *ui, LnvCommand cmd, void *user)
{
    AmwRuns_ *r = (AmwRuns_ *)user;
    r->n++;
    r->ui = ui;
    if (r->then != NULL) r->then(ui, cmd, r->user);
}

static void amw_record_(const LnvAppMenuItem *items, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        if (g_amw_menu.count < AMW_MAX_ITEMS) {
            AmwItem_ *it = &g_amw_menu.items[g_amw_menu.count++];
            memset(it, 0, sizeof(*it));
            it->id = items[i].item_id;
            it->role = items[i].role;
            it->kind = items[i].kind;
            it->enabled = items[i].enabled;
            it->checked = items[i].checked;
            it->shortcut = items[i].shortcut;
            (void)snprintf(it->label, sizeof(it->label), "%s", items[i].label_utf8 != NULL ? items[i].label_utf8 : "---");
        }
        amw_record_(items[i].submenu_items, items[i].submenu_count);
    }
}

static LnvResult amw_set_menu_(LnvPlatform *p, const LnvAppMenuItem *tops, uint32_t count,
                               const LnvAppMenuMirror_ *mirror, uint64_t epoch)
{
    LNV_UNUSED(p);
    LNV_UNUSED(mirror);
    if (g_amw_menu.result != LNV_OK) return g_amw_menu.result;
    g_amw_menu.pushes++;
    g_amw_menu.epoch = epoch;
    g_amw_menu.count = 0u;
    amw_record_(tops, count);
    return LNV_OK;
}

static LnvResult amw_set_state_(LnvPlatform *p, uint32_t id, bool enabled, bool checked)
{
    uint32_t i;
    LNV_UNUSED(p);
    g_amw_menu.states++;
    for (i = 0u; i < g_amw_menu.count; ++i) {
        if (g_amw_menu.items[i].id == id) {
            g_amw_menu.items[i].enabled = enabled;
            g_amw_menu.items[i].checked = checked;
        }
    }
    return LNV_OK;
}

static void amw_caps_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    if (g_amw_menu.orig->caps_ex != NULL) g_amw_menu.orig->caps_ex(p, out);
    out->app_menu = g_amw_menu.native;
}

static const AmwItem_ *amw_item_(const char *label)
{
    static AmwItem_ none;
    uint32_t i;
    for (i = 0u; i < g_amw_menu.count; ++i) {
        if (strcmp(g_amw_menu.items[i].label, label) == 0) return &g_amw_menu.items[i];
    }
    memset(&none, 0, sizeof(none));   /* id 0, disabled */
    return &none;
}

static void amw_log_(void *user, const LnvLogRecord *rec)
{
    AmwFx_ *f = (AmwFx_ *)user;
    if (rec->level >= LNV_LOG_ERROR) f->error_logs++;
    if (rec->message != NULL && strstr(rec->message, "no MenuBar") != NULL) f->missing_bar_warnings++;
}

static bool amw_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    AmwFx_ *f = (AmwFx_ *)user;
    LNV_UNUSED(app);
    f->events++;
    if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED) f->close_requests++;
    return false;
}

static void amw_poll_(AmwFx_ *f, int n)
{
    while (n-- > 0) LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
}

static LnvWindow *amw_window_(AmwFx_ *f, const char *title, uint32_t flags, LnvNode *out_bar)
{
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui;
    LnvNode col = {0u};
    wd.title = title;
    wd.width = 320;
    wd.height = 200;
    wd.flags |= flags;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_CHECK_OK(lnv_window_create(f->app, &wd, &w));
    if (w == NULL) return NULL;
    ui = lnv_window_ui(w);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(
        ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
    if (out_bar != NULL) {
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_MENU_BAR, out_bar));
        LNV_CHECK_OK(lnv_node_append(ui, col, *out_bar));
    }
    return w;
}

static LnvNode amw_add_(LnvUi *ui, LnvNode parent, LnvWidgetClassId widget)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(ui, widget, &n));
    LNV_CHECK_OK(lnv_node_append(ui, parent, n));
    return n;
}

static bool amw_init_(AmwFx_ *f, bool native)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    const char *optional = getenv("LNV_TEST_PLATFORM_OPTIONAL");
    LnvResult r;
    memset(f, 0, sizeof(*f));
    memset(&g_amw_menu, 0, sizeof(g_amw_menu));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&f->tr, NULL));
    f->sink = lnv_log_sink_init();
    f->sink.write = amw_log_;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    cd.allocator = &f->tr.iface;
    cd.log = &f->sink;
    LNV_CHECK_OK(lnv_context_create(&cd, &f->ctx));
#if defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_DEBUG;   /* Metal has no software device (RFC-0006) */
#else
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    ad.app_name = "MenuApp";
    ad.gpu = &gd;
    ad.callbacks.user = f;
    ad.callbacks.event = amw_event_;
    if (g_amw_host) {
        LnvAppPresentHooksForTest_ hooks;
        memset(&hooks, 0, sizeof(hooks));
        hooks.create_platform = amw_create_platform_;
        hooks.create_device = amw_create_device_;
        tb_init(&g_amw_tb, false);
#if defined(__APPLE__)
        g_amw_tb.caps.shader_format = LNV_GPU_SHADER_MSL;
#endif
        lnv_app_set_present_hooks_for_test_(&hooks);
    }
    r = lnv_app_create(f->ctx, &ad, &f->app);
    if (r != LNV_OK) {
        if (r == LNV_ERR_UNSUPPORTED && optional != NULL && optional[0] == '1') {
            printf("  SKIP: %s\n", lnv_context_last_error(f->ctx));
        } else {
            LNV_CHECK_OK(r);
        }
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_destroy(&f->tr);
        return false;
    }
    f->plat = lnv_app_platform(f->app);
    g_amw_menu.orig = f->plat->be;
    g_amw_menu.native = native;
    f->be = *f->plat->be;
    f->be.set_app_menu = amw_set_menu_;
    f->be.set_app_menu_item_state = amw_set_state_;
    f->be.caps_ex = amw_caps_;
    f->plat->be = &f->be;
    return true;
}

static void amw_push_(AmwFx_ *f, LnvEventType type, uint32_t window_id)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.window_id = window_id;
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}

static void amw_push_key_(AmwFx_ *f, uint32_t window_id, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.window_id = window_id;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}

/* The user chooses `item` while the window `target` is in front. As the platform does it, with the menu and the
 * focus of this moment. */
static void amw_choose_(AmwFx_ *f, const AmwItem_ *item, uint32_t target)
{
    LnvEvent ev;
    LNV_CHECK(item->id != 0u);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_APP_MENU_ACTIVATED;
    ev.u.app_menu.menu_epoch = g_amw_menu.epoch;
    ev.u.app_menu.item_id = item->id;
    ev.u.app_menu.role = item->role;
    ev.u.app_menu.target_window_id = target;
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}

static void amw_focus_window_(AmwFx_ *f, uint32_t id)
{
    if (f->id1 != 0u && f->id1 != id) amw_push_(f, LNV_EVENT_WINDOW_FOCUS_LOST, f->id1);
    if (f->id2 != 0u && f->id2 != id) amw_push_(f, LNV_EVENT_WINDOW_FOCUS_LOST, f->id2);
    amw_push_(f, LNV_EVENT_WINDOW_FOCUS_GAINED, id);
    amw_poll_(f, 1);
}

/* Until the window system has sent what follows from new windows, above all who has the focus. */
static void amw_settle_(AmwFx_ *f)
{
    int i, quiet = 0;
    for (i = 0; i < 300 && quiet < 15; ++i) {
        uint32_t before = f->events;
        amw_poll_(f, 1);
        quiet = (f->events == before) ? quiet + 1 : 0;
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
}

/* Two windows. w1: Column [ bar1, TextField tf, Button btn, Panel panel ], in front. w2: Column [ bar2 ]. */
static void amw_two_windows_(AmwFx_ *f)
{
    LnvNode col;
    f->w1 = amw_window_(f, "w1", 0u, &f->bar1);
    f->w2 = amw_window_(f, "w2", 0u, &f->bar2);
    f->u1 = lnv_window_ui(f->w1);
    f->u2 = lnv_window_ui(f->w2);
    f->id1 = lnv_window_id(f->w1);
    f->id2 = lnv_window_id(f->w2);
    col = lnv_node_parent(f->u1, f->bar1);
    f->tf = amw_add_(f->u1, col, LNV_WIDGET_TEXT_FIELD);
    f->btn = amw_add_(f->u1, col, LNV_WIDGET_BUTTON);
    f->panel = amw_add_(f->u1, col, LNV_WIDGET_PANEL);
    LNV_CHECK_OK(lnv_node_set_bool(f->u1, f->panel, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_length(f->u1, f->panel, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    amw_settle_(f);
    amw_focus_window_(f, f->id1);
}

static void amw_fini_(AmwFx_ *f)
{
    LnvAllocStats st;
    if (f->w1 != NULL) lnv_window_destroy(f->w1);
    if (f->w2 != NULL) lnv_window_destroy(f->w2);
    f->plat->be = g_amw_menu.orig;
    lnv_app_destroy(f->app);
    lnv_menu_model_destroy(f->m);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tr);
    if (g_amw_host) {
        tb_free(&g_amw_tb);
        lnv_app_set_present_hooks_for_test_(NULL);
        g_amw_host = false;
    }
}

static LnvMenuModelItem amw_cmd_(const char *name, uint32_t role, const char *label)
{
    LnvMenuModelItem i;
    memset(&i, 0, sizeof(i));
    i.kind = LNV_MENU_MODEL_COMMAND;
    i.command_name = name;
    i.role = role;
    i.label_utf8 = label;
    return i;
}

static LnvMenuModelItem amw_sub_(const char *label, const LnvMenuModelItem *children, uint32_t count)
{
    LnvMenuModelItem i;
    memset(&i, 0, sizeof(i));
    i.kind = LNV_MENU_MODEL_SUBMENU;
    i.label_utf8 = label;
    i.children = children;
    i.child_count = count;
    return i;
}

static LnvCommand amw_command_(LnvUi *ui, const char *name, const char *label, AmwRuns_ *runs, LnvNode scope,
                               char primary_key)
{
    LnvCommandDesc d = lnv_command_desc_default();
    LnvCommand c = {0u};
    d.name = name;
    d.label = label;
    d.execute = amw_run_;
    d.user = runs;
    d.scope = scope;
    if (primary_key != '\0') {
        d.shortcut.key = (LnvKey)primary_key;
        d.shortcut.mods = LNV_MOD_PRIMARY;
    }
    LNV_CHECK_OK(lnv_ui_command_create(ui, &d, &c));
    return c;
}

/* File: file.save, file.close (Close), app.quit (Quit) | Edit: edit.undo, edit.redo, edit.copy, edit.comment */
static void amw_model_(AmwFx_ *f)
{
    LnvMenuModelItem file[3], edit[4], tops[2];
    file[0] = amw_cmd_("file.save", 0u, NULL);
    file[1] = amw_cmd_("file.close", LNV_APP_MENU_ROLE_CLOSE_WINDOW, NULL);
    file[2] = amw_cmd_("app.quit", LNV_APP_MENU_ROLE_QUIT, NULL);
    edit[0] = amw_cmd_("edit.undo", LNV_APP_MENU_ROLE_UNDO, NULL);
    edit[1] = amw_cmd_("edit.redo", LNV_APP_MENU_ROLE_REDO, NULL);
    edit[2] = amw_cmd_("edit.copy", LNV_APP_MENU_ROLE_COPY, NULL);
    edit[3] = amw_cmd_("edit.comment", 0u, NULL);
    tops[0] = amw_sub_("&File", file, 3u);
    tops[1] = amw_sub_("&Edit", edit, 4u);
    LNV_CHECK_OK(lnv_menu_model_create(f->ctx, tops, 2u, &f->m));
}

static uint32_t amw_tops_(LnvUi *ui, LnvNode bar)
{
    return lnv_ui_semantic_children_ex(ui, lnv_semantic_id_node(bar), NULL, 0u);
}

static float amw_height_(LnvUi *ui, LnvNode bar)
{
    return lnv_node_window_bounds(ui, bar).h;
}

/* ==== Windows with their own menu bars ======================================================== */

typedef struct AmwLateBar_ {
    LnvNode parent;
    LnvNode bar;
} AmwLateBar_;

static void amw_add_bar_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AmwLateBar_ *l = (AmwLateBar_ *)user;
    LNV_UNUSED(ev);
    l->bar = amw_add_(ui, l->parent, LNV_WIDGET_MENU_BAR);
}

static void test_amw_late_bars(void)
{
    AmwFx_ f;
    LnvNode none = {0u}, late, detached = {0u};
    AmwLateBar_ l;
    LnvEvent ev;
    LnvRect r;
    memset(&l, 0, sizeof(l));
    if (!amw_init_(&f, false)) return;
    amw_model_(&f);
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));   /* before there is any window */

    /* A window that never had the focus, not even shown. */
    f.w2 = amw_window_(&f, "hidden", LNV_PLATFORM_WINDOW_HIDDEN, &f.bar2);
    f.u2 = lnv_window_ui(f.w2);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(amw_tops_(f.u2, f.bar2), 2u);

    /* A bar added to a window that is already there, by the application and by a handler of the UI. */
    f.w1 = amw_window_(&f, "w1", 0u, NULL);
    f.u1 = lnv_window_ui(f.w1);
    amw_settle_(&f);
    l.parent = lnv_node_first_child(f.u1, lnv_ui_root(f.u1));
    late = amw_add_(f.u1, l.parent, LNV_WIDGET_MENU_BAR);
    LNV_CHECK_OK(lnv_node_create(f.u1, LNV_WIDGET_MENU_BAR, &detached));
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, late), 2u);
    f.btn = amw_add_(f.u1, l.parent, LNV_WIDGET_BUTTON);
    LNV_CHECK_OK(lnv_node_set_length(f.u1, f.btn, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.u1, f.btn, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_on(f.u1, f.btn, LNV_UI_EVENT_CLICK, 0u, amw_add_bar_cb_, &l, NULL));
    amw_settle_(&f);
    r = lnv_node_window_bounds(f.u1, f.btn);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.pointer.x = r.x + r.w * 0.5f;
    ev.u.pointer.y = r.y + r.h * 0.5f;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(f.u1, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f.u1, &ev));
    amw_settle_(&f);
    LNV_CHECK(l.bar.id != none.id);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, l.bar), 2u);

    /* A bar that waited outside the tree. */
    LNV_CHECK_OK(lnv_node_append(f.u1, l.parent, detached));
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, detached), 2u);
    amw_fini_(&f);
}

static void test_amw_own_model(void)
{
    AmwFx_ f;
    LnvNode own;
    LnvMenuModel *mine = NULL;
    LnvMenuModelItem one = amw_sub_("Mine", NULL, 0u);
    if (!amw_init_(&f, false)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &one, 1u, &mine));
    own = amw_add_(f.u1, lnv_node_parent(f.u1, f.bar1), LNV_WIDGET_MENU_BAR);
    LNV_CHECK_OK(lnv_menu_bar_set_model(f.u1, own, mine));

    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, f.bar1), 2u);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 1u);
    amw_focus_window_(&f, f.id2);
    amw_focus_window_(&f, f.id1);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 1u);
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, NULL));
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, f.bar1), 0u);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 1u);

    /* Without a model of its own it shows the one of the application. */
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    LNV_CHECK_OK(lnv_menu_bar_set_model(f.u1, own, NULL));
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 2u);
    LNV_CHECK_OK(lnv_menu_bar_set_model(f.u1, own, mine));
    lnv_menu_model_destroy(mine);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 2u);

    /* The end of the model unbinds all. */
    lnv_menu_model_destroy(f.m);
    f.m = NULL;
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 0u);
    LNV_CHECK_EQ_U64(amw_tops_(f.u2, f.bar2), 0u);
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, NULL));
    amw_fini_(&f);
}

static void test_amw_missing_bar_warning(void)
{
    AmwFx_ f;
    if (!amw_init_(&f, false)) return;
    amw_model_(&f);
    f.w1 = amw_window_(&f, "without", 0u, NULL);
    f.id1 = lnv_window_id(f.w1);
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    LNV_CHECK_EQ_U64(f.missing_bar_warnings, 1u);
    f.w2 = amw_window_(&f, "with", 0u, &f.bar2);
    f.id2 = lnv_window_id(f.w2);
    amw_settle_(&f);
    amw_focus_window_(&f, f.id2);
    amw_focus_window_(&f, f.id1);
    LNV_CHECK_EQ_U64(f.missing_bar_warnings, 1u);
    amw_fini_(&f);
}

static void test_amw_bind_oom(void)
{
    AmwFx_ f;
    LnvNode bars[6];
    int64_t k;
    uint32_t i, failed = 0u;
    bool done = false;
    if (!amw_init_(&f, false)) return;
    f.w1 = amw_window_(&f, "w1", 0u, &bars[0]);
    f.u1 = lnv_window_ui(f.w1);
    for (i = 1u; i < 6u; ++i) bars[i] = amw_add_(f.u1, lnv_node_parent(f.u1, bars[0]), LNV_WIDGET_MENU_BAR);
    amw_settle_(&f);
    for (k = 0; k < 40 && !done; ++k) {
        LnvResult r;
        uint32_t bound = 0u;
        /* From the start each time, so that no table has room left from before. */
        lnv_menu_model_destroy(f.m);
        lnv_app_menu_bridge_destroy_(f.app);
        amw_model_(&f);
        lnv_tracking_allocator_fail_after(&f.tr, k);
        r = lnv_app_set_menu_model(f.app, f.m);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        for (i = 0u; i < 6u; ++i) bound += amw_tops_(f.u1, bars[i]) == 2u ? 1u : 0u;
        if (r == LNV_OK) {
            LNV_CHECK_EQ_U64(bound, 6u);
            done = true;
        } else {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            failed++;
            if (bound > 0u) {
                /* The model stays attached, and what is missing follows. */
                amw_poll_(&f, 1);
                for (i = 0u; i < 6u; ++i) LNV_CHECK_EQ_U64(amw_tops_(f.u1, bars[i]), 2u);
            }
        }
    }
    LNV_CHECK(done);
    LNV_CHECK(failed >= 3u);
    amw_fini_(&f);
}

typedef struct AmwDestroy_ {
    AmwFx_ *f;
    bool armed;
} AmwDestroy_;

static void amw_destroy_all_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    AmwDestroy_ *d = (AmwDestroy_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (!d->armed) return;
    d->armed = false;
    LNV_CHECK_EQ_INT(lnv_app_set_menu_model(d->f->app, NULL), LNV_ERR_PRECONDITION);
    lnv_window_destroy(d->f->w1);
    lnv_window_destroy(d->f->w2);
    d->f->w1 = d->f->w2 = NULL;
    lnv_menu_model_destroy(d->f->m);
    d->f->m = NULL;
}

/* Binding another model closes an open menu, which gives the focus back, and the handler closes everything. */
static void test_amw_destroyed_while_binding(void)
{
    AmwFx_ f;
    AmwDestroy_ d;
    LnvMenuModel *first = NULL;
    LnvMenuModelItem one = amw_sub_("&One", NULL, 0u);
    LnvSemanticId kid;
    if (!amw_init_(&f, false)) return;
    d.f = &f;
    d.armed = false;
    amw_model_(&f);
    amw_two_windows_(&f);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &one, 1u, &first));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, first));
    LNV_CHECK_OK(lnv_node_on(f.u1, f.tf, LNV_UI_EVENT_FOCUS_GAINED, 0u, amw_destroy_all_cb_, &d, NULL));
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.tf, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.u1, lnv_semantic_id_node(f.bar1), &kid, 1u), 1u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.u1, kid, LNV_SEM_ACTION_EXPAND, NULL));
    LNV_CHECK(lnv_ui_focused(f.u1).id != f.tf.id);
    d.armed = true;
    (void)lnv_app_set_menu_model(f.app, f.m);
    LNV_CHECK(!d.armed);
    amw_poll_(&f, 1);
    lnv_menu_model_destroy(first);
    amw_fini_(&f);
}

/* ==== The native menu ========================================================================= */

static void test_amw_native_scope(void)
{
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ save, comment;
    uint32_t pushes;
    memset(&save, 0, sizeof(save));
    memset(&comment, 0, sizeof(comment));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    (void)amw_command_(f.u1, "file.save", "&Save", &save, none, 's');
    (void)amw_command_(f.u1, "edit.comment", "Comment Line", &comment, f.panel, '/');
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.panel, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 1u);
    LNV_CHECK(amw_item_("Save")->enabled);
    LNV_CHECK(amw_item_("Comment Line")->enabled);
    LNV_CHECK_EQ_U64(amw_item_("Comment Line")->shortcut.key, (LnvKey)'/');
    /* No such command anywhere. */
    LNV_CHECK_EQ_U64(amw_item_("Undo")->role, LNV_APP_MENU_ROLE_UNDO);
    LNV_CHECK(!amw_item_("Undo")->enabled);
    amw_choose_(&f, amw_item_("Comment Line"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(comment.n, 1u);

    /* Elsewhere it is greyed out but keeps its name, and the menu is the same one. */
    pushes = g_amw_menu.pushes;
    g_amw_menu.states = 0u;
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.btn, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(!amw_item_("Comment Line")->enabled);
    LNV_CHECK_EQ_U64(g_amw_menu.states, 1u);
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.panel, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Comment Line")->enabled);
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, pushes);

    /* In the other window the commands are other ones. */
    amw_focus_window_(&f, f.id2);
    LNV_CHECK(!amw_item_("file.save")->enabled && amw_item_("file.save")->id != 0u);
    amw_fini_(&f);
}

static void test_amw_native_target(void)
{
    uint32_t order;
    for (order = 0u; order < 2u; ++order) {
        AmwFx_ f;
        LnvNode none = {0u}, dock, pa = {0u}, pb = {0u};
        AmwRuns_ s1, s2;
        LnvDockPanelDesc pd;
        LnvWindow *it;
        uint32_t float_id = 0u;
        memset(&s1, 0, sizeof(s1));
        memset(&s2, 0, sizeof(s2));
        if (!amw_init_(&f, true)) return;
        amw_model_(&f);
        if (order == 0u) f.w2 = amw_window_(&f, "w2", 0u, NULL);
        f.w1 = amw_window_(&f, "w1", 0u, NULL);
        if (order == 1u) f.w2 = amw_window_(&f, "w2", 0u, NULL);
        f.u1 = lnv_window_ui(f.w1);
        f.u2 = lnv_window_ui(f.w2);
        f.id1 = lnv_window_id(f.w1);
        f.id2 = lnv_window_id(f.w2);
        dock = amw_add_(f.u1, lnv_ui_root(f.u1), LNV_WIDGET_DOCK_SPACE);
        LNV_CHECK_OK(lnv_node_create(f.u1, LNV_WIDGET_PANEL, &pa));
        LNV_CHECK_OK(lnv_node_create(f.u1, LNV_WIDGET_PANEL, &pb));
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "a";
        pd.title_utf8 = "A";
        pd.content = pa;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.u1, dock, &pd, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
        pd = lnv_dock_panel_desc_default();
        pd.panel_id = "b";
        pd.title_utf8 = "B";
        pd.content = pb;
        LNV_CHECK_OK(lnv_dock_space_add_panel(f.u1, dock, &pd, "a", LNV_DOCK_DROP_RIGHT, 0.4f));
        amw_poll_(&f, 2);
        LNV_CHECK_OK(lnv_dock_space_float_panel(f.u1, dock, "b", lnv_rect(80.0f, 80.0f, 200.0f, 150.0f)));
        amw_settle_(&f);
        for (it = lnv_app_first_window_internal_(f.app); it != NULL; it = lnv_app_next_window_internal_(it)) {
            if (it != f.w1 && it != f.w2) float_id = lnv_app_window_id_internal_(it);
        }
        LNV_CHECK(float_id != 0u);
        (void)amw_command_(f.u1, "file.save", "Save1", &s1, none, '\0');
        (void)amw_command_(f.u2, "file.save", "Save2", &s2, none, '\0');
        amw_focus_window_(&f, f.id2);
        LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
        LNV_CHECK(amw_item_("Save2")->enabled);

        /* A floating panel has the menu of the window it was torn from. */
        amw_focus_window_(&f, float_id);
        LNV_CHECK(amw_item_("Save1")->enabled);
        amw_choose_(&f, amw_item_("Save1"), float_id);
        amw_poll_(&f, 1);
        LNV_CHECK_EQ_U64(s1.n, 1u);
        LNV_CHECK_EQ_U64(s2.n, 0u);
        amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_LOST, float_id);

        /* While another application is in front the menu stays as it was. */
        amw_focus_window_(&f, f.id2);
        amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_LOST, f.id2);
        g_amw_menu.pushes = 0u;
        amw_poll_(&f, 2);
        LNV_CHECK_EQ_U64(g_amw_menu.pushes, 0u);
        amw_choose_(&f, amw_item_("Save2"), 0u);
        amw_poll_(&f, 1);
        LNV_CHECK_EQ_U64(s2.n, 1u);

        /* Chosen for one window while another one is in front when it arrives. */
        amw_focus_window_(&f, f.id1);
        amw_choose_(&f, amw_item_("Save1"), f.id2);
        amw_poll_(&f, 1);
        LNV_CHECK_EQ_U64(s1.n, 1u);
        LNV_CHECK_EQ_U64(s2.n, 2u);
        /* The window is gone: no other one gets the command. */
        lnv_window_destroy(f.w2);
        f.w2 = NULL;
        amw_choose_(&f, amw_item_("Save1"), f.id2);
        amw_poll_(&f, 1);
        LNV_CHECK_EQ_U64(s1.n, 1u);
        amw_fini_(&f);
    }
}

static void amw_relabel_(LnvUi *ui, LnvCommand cmd, void *user)
{
    static const char *const names[4] = {"Undo Typing", "Undo Paste", "Undo Cut", "Undo Move"};
    AmwRuns_ *r = (AmwRuns_ *)user;
    LNV_CHECK_OK(lnv_ui_command_set_label(ui, cmd, names[r->n & 3u]));
}

/* The platform drops choices made in an older menu, so a new one must wait for the events before it. */
static void test_amw_native_batches(void)
{
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ save, undo;
    LnvCommand c_save, c_undo;
    uint32_t i;
    memset(&save, 0, sizeof(save));
    memset(&undo, 0, sizeof(undo));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    c_save = amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    c_undo = amw_command_(f.u1, "edit.comment", "Undo Step", &undo, none, '\0');
    undo.then = amw_relabel_;
    undo.user = &undo;
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));

    /* Three times in one batch, and each run gives the item another label. */
    g_amw_menu.pushes = 0u;
    for (i = 0u; i < 3u; ++i) amw_choose_(&f, amw_item_("Undo Step"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(undo.n, 3u);
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 1u);
    LNV_CHECK(amw_item_("Undo Move")->enabled);

    /* A shortcut right after the window came to the front. */
    amw_focus_window_(&f, f.id2);
    amw_focus_window_(&f, f.id1);
    amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_LOST, f.id1);
    amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_GAINED, f.id2);
    amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_LOST, f.id2);
    amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_GAINED, f.id1);
    amw_choose_(&f, amw_item_("Save"), f.id1);
    g_amw_menu.pushes = 0u;
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(save.n, 1u);
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 0u);   /* the same window, the same menu */

    /* Commands that are not in the menu do not count, several changes count once, a state is no new menu. */
    for (i = 0u; i < 300u; ++i) {
        char name[32];
        (void)snprintf(name, sizeof(name), "x.%u", (unsigned)i);
        (void)amw_command_(f.u1, name, "X", &save, none, '\0');
        if (i % 100u == 0u) amw_poll_(&f, 1);
    }
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 0u);
    {
        /* They do not even make the bridge look: building the menu to compare it would allocate. */
        LnvCommand c_other = amw_command_(f.u1, "x.other", "X", &save, none, '\0');
        LnvAllocStats before, after;
        amw_settle_(&f);
        LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_other, "Y"));
        lnv_tracking_allocator_stats(&f.tr, &before);
        amw_poll_(&f, 1);
        lnv_tracking_allocator_stats(&f.tr, &after);
        LNV_CHECK_EQ_U64(after.total_count - before.total_count, 0u);
    }
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_save, "Save All"));
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_undo, "Undo Again"));
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 0u);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 1u);
    LNV_CHECK(amw_item_("Save All")->enabled && amw_item_("Undo Again")->enabled);
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_save, "Other"));
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_save, "Save All"));
    g_amw_menu.states = 0u;
    lnv_ui_command_set_enabled(f.u1, c_save, false);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 1u);
    LNV_CHECK_EQ_U64(g_amw_menu.states, 1u);
    LNV_CHECK(!amw_item_("Save All")->enabled);
    lnv_ui_command_set_enabled(f.u1, c_save, true);
    amw_poll_(&f, 1);
    /* Another shortcut is a new menu. */
    {
        LnvKeyChord chord;
        memset(&chord, 0, sizeof(chord));
        chord.first.key = (LnvKey)'e';
        chord.first.mods = LNV_MOD_PRIMARY;
        LNV_CHECK_OK(lnv_ui_keymap_set_user(f.u1, "file.save", &chord, 1u));
    }
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(g_amw_menu.pushes, 2u);
    LNV_CHECK_EQ_U64(amw_item_("Save All")->shortcut.key, (LnvKey)'e');

    /* The item of a command that is gone. */
    lnv_ui_command_destroy(f.u1, c_save);
    amw_poll_(&f, 1);
    LNV_CHECK(!amw_item_("file.save")->enabled && amw_item_("file.save")->id != 0u);
    LNV_CHECK_EQ_U64(amw_item_("Save All")->id, 0u);
    c_save = amw_command_(f.u1, "file.save", "Back", &save, none, '\0');
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Back")->enabled);

    /* The window with the commands is closed, and no other one is left. */
    lnv_window_destroy(f.w2);
    f.w2 = NULL;
    f.id2 = 0u;
    lnv_window_destroy(f.w1);
    f.w1 = NULL;
    amw_poll_(&f, 1);
    LNV_CHECK(!amw_item_("file.save")->enabled && amw_item_("file.save")->id != 0u);
    amw_fini_(&f);
}

static void amw_new_items_(LnvUi *ui, LnvCommand cmd, void *user)
{
    AmwFx_ *f = (AmwFx_ *)user;
    LnvMenuModelItem item = amw_cmd_("file.save", 0u, "Kill"), top = amw_sub_("New", &item, 1u);
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_CHECK_OK(lnv_menu_model_set_items(f->m, &top, 1u));
}

static void amw_kill_model_(LnvUi *ui, LnvCommand cmd, void *user)
{
    AmwFx_ *f = (AmwFx_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    lnv_menu_model_destroy(f->m);
    f->m = NULL;
}

static void test_amw_native_model_changes(void)
{
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ save;
    memset(&save, 0, sizeof(save));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    (void)amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    save.then = amw_new_items_;
    save.user = &f;
    amw_choose_(&f, amw_item_("Save"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(save.n, 1u);
    LNV_CHECK_EQ_U64(amw_item_("Save")->id, 0u);
    LNV_CHECK(amw_item_("Kill")->enabled);
    /* The menu of the platform comes back, and so do the bars, without a model. */
    LNV_CHECK_NEAR(amw_height_(f.u1, f.bar1), 0.0f, 0.01f);
    save.then = amw_kill_model_;
    amw_choose_(&f, amw_item_("Kill"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(save.n, 2u);
    LNV_CHECK_EQ_U64(g_amw_menu.count, 0u);
    amw_poll_(&f, 1);
    LNV_CHECK(amw_height_(f.u1, f.bar1) > 20.0f);
    amw_fini_(&f);
}

static void test_amw_native_refused(void)
{
    static LnvMenuModelItem tops[LNV_MENU_MODEL_MAX_TOP_MENUS];
    AmwFx_ f;
    LnvNode none = {0u}, keep, own;
    LnvMenuModel *mine = NULL;
    LnvMenuModelItem one = amw_sub_("Mine", NULL, 0u), item = amw_cmd_("file.save", 0u, "S");
    AmwRuns_ save;
    LnvCommand c_save;
    uint32_t i;
    memset(&save, 0, sizeof(save));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    c_save = amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    /* The application wants this one to stay, and that one shows something else. */
    keep = amw_add_(f.u1, lnv_node_parent(f.u1, f.bar1), LNV_WIDGET_MENU_BAR);
    LNV_CHECK_OK(lnv_node_set_bool(f.u1, keep, LNV_PROP_AUTO_HIDE_ON_NATIVE_APP_MENU, false));
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &one, 1u, &mine));
    own = amw_add_(f.u1, lnv_node_parent(f.u1, f.bar1), LNV_WIDGET_MENU_BAR);

    /* The platform refuses: the menu is in the window. */
    g_amw_menu.result = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_app_set_menu_model(f.app, f.m), LNV_ERR_IO);
    amw_poll_(&f, 1);
    LNV_CHECK(amw_height_(f.u1, f.bar1) > 20.0f);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, f.bar1), 2u);

    /* It takes the menu later: the bar goes, except those that were told otherwise. */
    g_amw_menu.result = LNV_OK;
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_save, "Save Now"));
    amw_poll_(&f, 2);
    LNV_CHECK(amw_item_("Save Now")->enabled);
    LNV_CHECK_NEAR(amw_height_(f.u1, f.bar1), 0.0f, 0.01f);
    LNV_CHECK(amw_height_(f.u1, keep) > 20.0f);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, keep), 2u);
    LNV_CHECK_NEAR(amw_height_(f.u1, own), 0.0f, 0.01f);
    LNV_CHECK_OK(lnv_menu_bar_set_model(f.u1, own, mine));
    amw_poll_(&f, 2);
    LNV_CHECK(amw_height_(f.u1, own) > 20.0f);

    /* Busy with a drag: no change now, but it is not forgotten. */
    g_amw_menu.result = LNV_ERR_PRECONDITION;
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_save, "Save Later"));
    amw_poll_(&f, 2);
    LNV_CHECK_NEAR(amw_height_(f.u1, f.bar1), 0.0f, 0.01f);
    LNV_CHECK(amw_item_("Save Now")->enabled);
    g_amw_menu.result = LNV_OK;
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Save Later")->enabled);

    /* One menu too many with the application menu. The old menu does not stay behind. */
    for (i = 0u; i < LNV_MENU_MODEL_MAX_TOP_MENUS; ++i) tops[i] = amw_sub_("T", &item, 1u);
    LNV_CHECK_OK(lnv_menu_model_set_items(f.m, tops, LNV_MENU_MODEL_MAX_TOP_MENUS));
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(g_amw_menu.count, 0u);
    LNV_CHECK(amw_height_(f.u1, f.bar1) > 20.0f);
    LNV_CHECK_EQ_INT(lnv_app_set_menu_model(f.app, f.m), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, NULL));
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 1u);
    lnv_menu_model_destroy(mine);
    amw_fini_(&f);
}

/* QUIT and CLOSE_WINDOW: the command or the default, never both. */
static void test_amw_native_command_roles(void)
{
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ quit, close;
    LnvCommand c_quit, c_close;
    bool quitting = true;
    memset(&quit, 0, sizeof(quit));
    memset(&close, 0, sizeof(close));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    /* No commands yet: the platform asks the application to quit, no id is needed (RFC-0026 §7.1). */
    LNV_CHECK_EQ_U64(amw_item_("Quit")->role, LNV_APP_MENU_ROLE_QUIT);
    LNV_CHECK_EQ_U64(amw_item_("Quit")->id, 0u);
    LNV_CHECK(amw_item_("Quit")->enabled);
    LNV_CHECK(amw_item_("Close Window")->enabled);

    c_quit = amw_command_(f.u1, "app.quit", "Quit It", &quit, none, '\0');
    c_close = amw_command_(f.u1, "file.close", "Close It", &close, none, '\0');
    amw_poll_(&f, 1);
    amw_choose_(&f, amw_item_("Quit It"), f.id1);
    amw_choose_(&f, amw_item_("Close It"), f.id1);
    LNV_CHECK_OK(lnv_app_poll(f.app, &quitting));
    LNV_CHECK_EQ_U64(quit.n, 1u);
    LNV_CHECK_EQ_U64(close.n, 1u);
    LNV_CHECK(!quitting);
    LNV_CHECK_EQ_U64(f.close_requests, 0u);

    /* A window that has just been closed took nothing with it: the command still asks. */
    amw_choose_(&f, amw_item_("Quit It"), 9999u);
    LNV_CHECK_OK(lnv_app_poll(f.app, &quitting));
    LNV_CHECK_EQ_U64(quit.n, 2u);
    LNV_CHECK(!quitting);

    lnv_ui_command_set_enabled(f.u1, c_quit, false);
    amw_poll_(&f, 1);
    LNV_CHECK(!amw_item_("Quit It")->enabled);
    lnv_ui_command_set_enabled(f.u1, c_quit, true);
    amw_poll_(&f, 1);

    /* The commands go away behind the choice: the default action is left. */
    lnv_ui_command_destroy(f.u1, c_close);
    amw_choose_(&f, amw_item_("Close It"), f.id1);
    LNV_CHECK_OK(lnv_app_poll(f.app, &quitting));
    LNV_CHECK_EQ_U64(close.n, 1u);
    LNV_CHECK_EQ_U64(f.close_requests, 1u);
    LNV_CHECK(!quitting);   /* w2 is still open */
    lnv_ui_command_destroy(f.u1, c_quit);
    amw_choose_(&f, amw_item_("Quit It"), f.id1);
    LNV_CHECK_OK(lnv_app_poll(f.app, &quitting));
    LNV_CHECK_EQ_U64(quit.n, 2u);
    LNV_CHECK(quitting);
    amw_fini_(&f);
}

static bool amw_text_is_(const AmwFx_ *f, const char *want)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f->u1, f->tf, LNV_PROP_TEXT, &v));
    return v.type == LNV_VALUE_STRING && v.u.str.len == strlen(want) && memcmp(v.u.str.ptr, want, v.u.str.len) == 0;
}

/* Edit > Undo, Redo and Copy: the text control first, else the command itself, once. */
static void test_amw_native_edit_roles(void)
{
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ undo, redo, copy, other;
    LnvCommand c_undo;
    memset(&undo, 0, sizeof(undo));
    memset(&redo, 0, sizeof(redo));
    memset(&copy, 0, sizeof(copy));
    memset(&other, 0, sizeof(other));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    c_undo = amw_command_(f.u1, "edit.undo", "Undo", &undo, none, '\0');
    (void)amw_command_(f.u1, "edit.redo", "Redo", &redo, none, 'y');
    (void)amw_command_(f.u1, "edit.copy", "Copy", &copy, none, 'c');
    (void)amw_command_(f.u1, "app.zoom", "Zoom", &other, none, 'z');   /* has the usual key of Undo */
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));

    LNV_CHECK_OK(lnv_node_focus(f.u1, f.btn, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    amw_choose_(&f, amw_item_("Undo"), f.id1);
    amw_choose_(&f, amw_item_("Redo"), f.id1);
    amw_choose_(&f, amw_item_("Copy"), f.id1);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(undo.n, 1u);
    LNV_CHECK_EQ_U64(redo.n, 1u);
    LNV_CHECK_EQ_U64(copy.n, 1u);
    LNV_CHECK_EQ_U64(other.n, 0u);
    lnv_ui_command_set_enabled(f.u1, c_undo, false);
    amw_poll_(&f, 1);
    LNV_CHECK(!amw_item_("Undo")->enabled);

    /* In the text field: greyed out only there where the field is not. The key typed just before comes first. */
    LNV_CHECK_OK(lnv_node_set_string(f.u1, f.tf, LNV_PROP_TEXT, "hello"));
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.tf, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Undo")->enabled);
    amw_push_key_(&f, f.id1, LNV_KEY_END, 0u);
    amw_push_key_(&f, f.id1, LNV_KEY_BACKSPACE, 0u);
    amw_choose_(&f, amw_item_("Undo"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK(amw_text_is_(&f, "hello"));
    amw_push_key_(&f, f.id1, LNV_KEY_BACKSPACE, 0u);
    amw_poll_(&f, 1);
    LNV_CHECK(amw_text_is_(&f, "hell"));
    lnv_ui_command_set_enabled(f.u1, c_undo, true);
    amw_poll_(&f, 1);
    amw_choose_(&f, amw_item_("Undo"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK(amw_text_is_(&f, "hello"));
    LNV_CHECK_EQ_U64(undo.n, 1u);
    LNV_CHECK_EQ_U64(other.n, 0u);

    /* Nothing is selected, so the field has nothing to copy and the command runs. */
    amw_push_key_(&f, f.id1, LNV_KEY_END, 0u);
    amw_choose_(&f, amw_item_("Copy"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(copy.n, 2u);
    amw_push_key_(&f, f.id1, (LnvKey)'a', LNV_MOD_PRIMARY);
    amw_choose_(&f, amw_item_("Copy"), f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(copy.n, 2u);
    amw_fini_(&f);
}

/* KI-1284 case 4 + keymap mutation refresh: focus switch moves shortcut to the active panel's
 * menu item, and editing the keymap on an out-of-menu chord command refreshes the native menu. */
static void test_amw_ki1284_shortcut_focus_and_keymap_refresh(void)
{
    AmwFx_ f;
    LnvNode col, pb = {0u};
    AmwRuns_ ra, rb, rh;
    LnvCommand ch = {0u};
    LnvCommandDesc cd;
    LnvMenuModelItem items[2], top;
    LnvKeyChord chord;

    memset(&ra, 0, sizeof(ra));
    memset(&rb, 0, sizeof(rb));
    memset(&rh, 0, sizeof(rh));
    if (!amw_init_(&f, true)) return;
    amw_two_windows_(&f);

    col = lnv_node_parent(f.u1, f.panel);
    pb = amw_add_(f.u1, col, LNV_WIDGET_PANEL);
    LNV_CHECK_OK(lnv_node_set_bool(f.u1, pb, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_length(f.u1, pb, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));

    (void)amw_command_(f.u1, "pa.dup", "Panel A Dup", &ra, f.panel, 'd');
    (void)amw_command_(f.u1, "pb.dup", "Panel B Dup", &rb, pb, 'd');
    /* Out-of-menu command that will later receive a chord override on Primary+D, Primary+X. */
    cd = lnv_command_desc_default();
    cd.name = "hidden.chord";
    cd.label = "Hidden Chord";
    cd.execute = amw_run_;
    cd.user = &rh;
    LNV_CHECK_OK(lnv_ui_command_create(f.u1, &cd, &ch));

    items[0] = amw_cmd_("pa.dup", LNV_APP_MENU_ROLE_NONE, NULL);
    items[1] = amw_cmd_("pb.dup", LNV_APP_MENU_ROLE_NONE, NULL);
    top = amw_sub_("&Edit", items, 2u);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &top, 1u, &f.m));

    /* Focus panel A -> Panel A Dup gets 'd', Panel B Dup gets none. */
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.panel, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    LNV_CHECK(amw_item_("Panel A Dup")->enabled);
    LNV_CHECK(!amw_item_("Panel B Dup")->enabled);
    LNV_CHECK_EQ_U64(amw_item_("Panel A Dup")->shortcut.key, (uint64_t)'d');
    LNV_CHECK_EQ_U64(amw_item_("Panel B Dup")->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);

    /* Switch focus to panel B -> shortcut moves to Panel B Dup! */
    LNV_CHECK_OK(lnv_node_focus(f.u1, pb, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(!amw_item_("Panel A Dup")->enabled);
    LNV_CHECK(amw_item_("Panel B Dup")->enabled);
    LNV_CHECK_EQ_U64(amw_item_("Panel A Dup")->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);
    LNV_CHECK_EQ_U64(amw_item_("Panel B Dup")->shortcut.key, (uint64_t)'d');

    /* Bind out-of-menu command to two-chord Primary+D, Primary+X in pb's scope -> menu refreshes & clears 'd'! */
    memset(&chord, 0, sizeof(chord));
    chord.first.key = (LnvKey)'d';
    chord.first.mods = LNV_MOD_PRIMARY;
    chord.second.key = (LnvKey)'x';
    chord.second.mods = LNV_MOD_PRIMARY;
    /* Scope-matched chord: move hidden.chord to pb scope so it conflicts at the same scope level. */
    lnv_ui_command_destroy(f.u1, ch);
    cd.scope = pb;
    LNV_CHECK_OK(lnv_ui_command_create(f.u1, &cd, &ch));
    LNV_CHECK_OK(lnv_ui_keymap_set_user(f.u1, "hidden.chord", &chord, 1u));
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(amw_item_("Panel B Dup")->shortcut.key, (uint64_t)LNV_KEY_UNKNOWN);

    /* Reset keymap override -> menu refreshes & restores 'd' on Panel B Dup! */
    LNV_CHECK_OK(lnv_ui_keymap_reset_user(f.u1, "hidden.chord"));
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(amw_item_("Panel B Dup")->shortcut.key, (uint64_t)'d');

    amw_fini_(&f);
}

/* Swapping a menu item's command_name while keeping label/state identical must bump menu_epoch (KI-1286). */
static void test_amw_native_command_swap_bumps_epoch(void)
{
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ safe, danger;
    LnvMenuModelItem item, top;
    AmwItem_ queued;
    uint64_t old_epoch;
    memset(&safe, 0, sizeof(safe));
    memset(&danger, 0, sizeof(danger));
    if (!amw_init_(&f, true)) return;
    amw_two_windows_(&f);
    (void)amw_command_(f.u1, "cmd.safe", "Apply", &safe, none, '\0');
    (void)amw_command_(f.u1, "cmd.danger", "Apply", &danger, none, '\0');
    item = amw_cmd_("cmd.safe", 0u, "Apply");
    top = amw_sub_("&File", &item, 1u);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &top, 1u, &f.m));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    queued = *amw_item_("Apply");
    old_epoch = g_amw_menu.epoch;
    LNV_CHECK(queued.id != 0u);

    /* Queue an activation from the old menu, then swap command_name before polling it. */
    amw_choose_(&f, &queued, f.id1);
    item = amw_cmd_("cmd.danger", 0u, "Apply");
    top = amw_sub_("&File", &item, 1u);
    LNV_CHECK_OK(lnv_menu_model_set_items(f.m, &top, 1u));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    LNV_CHECK(g_amw_menu.epoch != old_epoch);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(safe.n, 0u);
    LNV_CHECK_EQ_U64(danger.n, 0u);
    amw_fini_(&f);
}

static void amw_choose_checked_(AmwFx_ *f, const char *label, uint32_t target, bool new_checked)
{
    uint32_t i;
    LnvEvent ev;
    AmwItem_ *item = NULL;
    for (i = 0u; i < g_amw_menu.count; ++i) {
        if (strcmp(g_amw_menu.items[i].label, label) == 0) {
            item = &g_amw_menu.items[i];
            break;
        }
    }
    LNV_CHECK(item != NULL && item->id != 0u);
    if (item == NULL) return;
    /* Match macOS Cocoa: NSMenuItem flips its checkmark before queuing APP_MENU_ACTIVATED. */
    item->checked = new_checked;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_APP_MENU_ACTIVATED;
    ev.u.app_menu.menu_epoch = g_amw_menu.epoch;
    ev.u.app_menu.item_id = item->id;
    ev.u.app_menu.role = item->role;
    ev.u.app_menu.target_window_id = target;
    ev.u.app_menu.checked = new_checked;
    LNV_CHECK_OK(lnv_platform_push_event(f->plat, &ev));
}

static void amw_toggle_checked_cb_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvCommandInfo info = lnv_command_info_default();
    LNV_UNUSED(user);
    if (lnv_ui_command_get_info(ui, cmd, &info) == LNV_OK) {
        LNV_CHECK_OK(lnv_ui_command_set_checked(ui, cmd, !info.checked));
    }
}

/* Native checkbox/radio auto-toggle must be reconciled when the command keeps its old checked state (KI-1287). */
static void test_amw_native_checked_revert(void)
{
    AmwFx_ f;
    AmwRuns_ radio, locked, toggle;
    LnvCommandDesc d;
    LnvCommand c_radio = {0u}, c_locked = {0u}, c_toggle = {0u};
    LnvMenuModelItem items[3], top;
    uint32_t states_before;
    memset(&radio, 0, sizeof(radio));
    memset(&locked, 0, sizeof(locked));
    memset(&toggle, 0, sizeof(toggle));
    toggle.then = amw_toggle_checked_cb_;
    if (!amw_init_(&f, true)) return;
    amw_two_windows_(&f);

    d = lnv_command_desc_default();
    d.name = "view.mode_a";
    d.label = "Mode A";
    d.checkable = true;
    d.checked = true;
    d.radio_group = "view.mode";
    d.execute = amw_run_;
    d.user = &radio;
    LNV_CHECK_OK(lnv_ui_command_create(f.u1, &d, &c_radio));

    d = lnv_command_desc_default();
    d.name = "view.locked";
    d.label = "Locked";
    d.checkable = true;
    d.checked = true;
    d.execute = amw_run_;
    d.user = &locked;
    LNV_CHECK_OK(lnv_ui_command_create(f.u1, &d, &c_locked));

    d = lnv_command_desc_default();
    d.name = "view.toggle";
    d.label = "Toggle";
    d.checkable = true;
    d.checked = true;
    d.execute = amw_run_;
    d.user = &toggle;
    LNV_CHECK_OK(lnv_ui_command_create(f.u1, &d, &c_toggle));

    items[0] = amw_cmd_("view.mode_a", 0u, "Mode A");
    items[1] = amw_cmd_("view.locked", 0u, "Locked");
    items[2] = amw_cmd_("view.toggle", 0u, "Toggle");
    top = amw_sub_("&View", items, 3u);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &top, 1u, &f.m));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    LNV_CHECK_EQ_U64(amw_item_("Mode A")->kind, LNV_APP_MENU_ITEM_CHECKBOX);
    LNV_CHECK(amw_item_("Mode A")->checked);
    LNV_CHECK(amw_item_("Locked")->checked);
    LNV_CHECK(amw_item_("Toggle")->checked);

    /* Clicking an already-checked radio item: OS flips it off, command leaves it checked -> bridge restores it. */
    states_before = g_amw_menu.states;
    amw_choose_checked_(&f, "Mode A", f.id1, false);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(radio.n, 1u);
    LNV_CHECK(g_amw_menu.states > states_before);
    LNV_CHECK(amw_item_("Mode A")->checked);

    /* Clicking a checkbox that refuses to uncheck -> bridge restores checkmark. */
    states_before = g_amw_menu.states;
    amw_choose_checked_(&f, "Locked", f.id1, false);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(locked.n, 1u);
    LNV_CHECK(g_amw_menu.states > states_before);
    LNV_CHECK(amw_item_("Locked")->checked);

    /* Clicking a checkbox that actually toggles off -> bridge notes OS already flipped it, no redundant push. */
    states_before = g_amw_menu.states;
    amw_choose_checked_(&f, "Toggle", f.id1, false);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(toggle.n, 1u);
    LNV_CHECK(!amw_item_("Toggle")->checked);
    LNV_CHECK_EQ_U64(g_amw_menu.states, states_before);

    /* Disabled right before delivery: OS flipped it, command does not run -> bridge still restores checked=true. */
    lnv_ui_command_set_enabled(f.u1, c_locked, false);
    amw_choose_checked_(&f, "Locked", f.id1, false);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(locked.n, 1u);
    LNV_CHECK(!amw_item_("Locked")->enabled);
    LNV_CHECK(amw_item_("Locked")->checked);

    LNV_UNUSED(c_radio);
    LNV_UNUSED(c_toggle);
    amw_fini_(&f);
}

static void amw_noop_cmd_listener_(LnvUi *ui, LnvCommand cmd, LnvCommandChangeFlags changed, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(changed);
    LNV_UNUSED(user);
}

/* Native menu bridge uses an internal command listener so it never consumes the 64 public
 * listener slots, and an attach failure retries on the next sync instead of rebuilding every frame (KI-1291). */
static void test_amw_native_internal_listener_quota(void)
{
    AmwFx_ f;
    LnvNode none = {0u};
    LnvWindow *w3 = NULL;
    LnvUi *u3;
    AmwRuns_ save;
    LnvCommand c_save, c_save3;
    LnvCommandListenerId ids[LNV_UI_MAX_COMMAND_LISTENERS];
    LnvCommandListenerId extra = 0u;
    LnvAllocStats st0, st1;
    uint32_t i;
    memset(&save, 0, sizeof(save));
    memset(ids, 0, sizeof(ids));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    c_save = amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));

    /* All 64 public listener slots remain available to the application. */
    for (i = 0u; i < LNV_UI_MAX_COMMAND_LISTENERS; ++i) {
        LNV_CHECK_OK(lnv_ui_command_add_listener(f.u1, amw_noop_cmd_listener_, NULL, &ids[i]));
        LNV_CHECK(ids[i] != 0u);
    }
    LNV_CHECK_EQ_INT(lnv_ui_command_add_listener(f.u1, amw_noop_cmd_listener_, NULL, &extra),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_save, "Save All"));
    amw_poll_(&f, 2);
    LNV_CHECK(amw_item_("Save All")->enabled);
    for (i = 0u; i < LNV_UI_MAX_COMMAND_LISTENERS; ++i) {
        lnv_ui_command_remove_listener(f.u1, ids[i]);
    }

    /* Pre-filling all 64 public slots on another window before focusing it must still observe
     * command changes without per-frame menu rebuilds or limit errors. */
    for (i = 0u; i < LNV_UI_MAX_COMMAND_LISTENERS; ++i) {
        LNV_CHECK_OK(lnv_ui_command_add_listener(f.u2, amw_noop_cmd_listener_, NULL, &ids[i]));
    }
    amw_focus_window_(&f, f.id2);
    amw_poll_(&f, 1);
    lnv_tracking_allocator_stats(&f.tr, &st0);
    amw_poll_(&f, 4);
    lnv_tracking_allocator_stats(&f.tr, &st1);
    LNV_CHECK_EQ_U64(st1.total_count - st0.total_count, 0u);
    for (i = 0u; i < LNV_UI_MAX_COMMAND_LISTENERS; ++i) {
        lnv_ui_command_remove_listener(f.u2, ids[i]);
    }

    /* Without memory for the listener there is no menu. It comes by itself as soon as there is memory again, and
     * after that a poll without news costs nothing. */
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, NULL));
    w3 = amw_window_(&f, "w3", 0u, NULL);
    u3 = lnv_window_ui(w3);
    c_save3 = amw_command_(u3, "file.save", "Save 3", &save, none, 's');
    amw_settle_(&f);
    amw_focus_window_(&f, f.id1);
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    amw_poll_(&f, 1);
    /* Queue focus switch to w3 (never observed before), then fail allocations during the flush. */
    amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_LOST, f.id1);
    amw_push_(&f, LNV_EVENT_WINDOW_FOCUS_GAINED, lnv_window_id(w3));
    lnv_tracking_allocator_fail_after(&f.tr, 0);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(g_amw_menu.count, 0u);
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    amw_poll_(&f, 2);
    LNV_CHECK(amw_item_("Save 3")->enabled);
    lnv_tracking_allocator_stats(&f.tr, &st0);
    amw_poll_(&f, 3);
    lnv_tracking_allocator_stats(&f.tr, &st1);
    LNV_CHECK_EQ_U64(st1.total_count - st0.total_count, 0u);
    LNV_CHECK_OK(lnv_ui_command_set_label(u3, c_save3, "Save 3 Now"));
    amw_poll_(&f, 2);
    LNV_CHECK(amw_item_("Save 3 Now")->enabled);

    lnv_window_destroy(w3);
    amw_fini_(&f);
}

static bool amw_has_label_(const char *label)
{
    uint32_t i;
    for (i = 0u; i < g_amw_menu.count; ++i) {
        if (strcmp(g_amw_menu.items[i].label, label) == 0) return true;
    }
    return false;
}

static void amw_hidden_window_(AmwFx_ *f)
{
    LnvNode col;
    f->w1 = amw_window_(f, "w1", LNV_PLATFORM_WINDOW_HIDDEN, &f->bar1);
    f->u1 = lnv_window_ui(f->w1);
    f->id1 = lnv_window_id(f->w1);
    col = lnv_node_parent(f->u1, f->bar1);
    f->tf = amw_add_(f->u1, col, LNV_WIDGET_TEXT_FIELD);
    amw_focus_window_(f, f->id1);
}

/* KI-375 #3a: native activation carrying a stale menu_epoch must be ignored. */
static void test_amw_ki375_stale_epoch_ignored(void)
{
    AmwFx_ f;
    AmwRuns_ save;
    LnvCommand c_save = {0u};
    LnvNode none = {0u};
    LnvMenuModelItem items[2], top;
    AmwItem_ snap;
    uint64_t old_epoch;
    LnvEvent ev;

    memset(&save, 0, sizeof(save));
    if (!amw_init_(&f, true)) return;
    amw_hidden_window_(&f);
    c_save = amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    (void)c_save;
    items[0] = amw_cmd_("file.save", 0u, NULL);
    top = amw_sub_("&File", items, 1u);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &top, 1u, &f.m));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    amw_poll_(&f, 2);

    snap = *amw_item_("Save");
    LNV_REQUIRE(snap.id != 0u);
    old_epoch = g_amw_menu.epoch;

    /* Mutate model (add a second item) so menu_epoch advances while Save keeps the same item_id. */
    items[1] = amw_cmd_("file.other", 0u, NULL);
    top = amw_sub_("&File", items, 2u);
    LNV_CHECK_OK(lnv_menu_model_set_items(f.m, &top, 1u));
    amw_poll_(&f, 2);
    LNV_REQUIRE(g_amw_menu.epoch != old_epoch);
    LNV_REQUIRE(amw_item_("Save")->id == snap.id);

    /* Activation with stale old_epoch must NOT execute (both through platform queue and directly into bridge). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_APP_MENU_ACTIVATED;
    ev.u.app_menu.menu_epoch = old_epoch;
    ev.u.app_menu.item_id = snap.id;
    ev.u.app_menu.role = snap.role;
    ev.u.app_menu.target_window_id = f.id1;
    LNV_CHECK_OK(lnv_platform_push_event(f.plat, &ev));
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(save.n, 0u);
    LNV_CHECK(!lnv_app_menu_bridge_on_activated_(f.app, &ev));
    LNV_CHECK_EQ_U64(save.n, 0u);

    /* Activation with current epoch executes once. */
    ev.u.app_menu.menu_epoch = g_amw_menu.epoch;
    LNV_CHECK_OK(lnv_platform_push_event(f.plat, &ev));
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(save.n, 1u);
    amw_fini_(&f);
}

/* KI-375 #3b: native menu activation of a disabled command must not execute or call execute() with error. */
static void test_amw_ki375_native_disabled_not_executed(void)
{
    AmwFx_ f;
    AmwRuns_ save;
    LnvCommand c_save = {0u};
    LnvNode none = {0u};
    LnvMenuModelItem item, top;
    AmwItem_ snap;

    memset(&save, 0, sizeof(save));
    if (!amw_init_(&f, true)) return;
    amw_hidden_window_(&f);
    c_save = amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    item = amw_cmd_("file.save", 0u, NULL);
    top = amw_sub_("&File", &item, 1u);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &top, 1u, &f.m));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    amw_poll_(&f, 2);

    snap = *amw_item_("Save");
    LNV_REQUIRE(snap.id != 0u);
    /* Disable the command right before activation arrives (before the platform mirror reflects it). */
    lnv_ui_command_set_enabled(f.u1, c_save, false);

    f.error_logs = 0u;
    lnv_context_clear_error(f.ctx);
    amw_choose_(&f, &snap, f.id1);
    amw_poll_(&f, 1);
    LNV_CHECK_EQ_U64(save.n, 0u);
    LNV_CHECK_EQ_U64(f.error_logs, 0u);
    LNV_CHECK(lnv_context_last_error(f.ctx)[0] == '\0');
    amw_fini_(&f);
}

/* KI-375 #3c: destroying a MenuBar's own model after steady state falls back to the app menu model. */
static void test_amw_ki375_own_model_destroy_falls_back_to_app_menu(void)
{
    AmwFx_ f;
    LnvNode own;
    LnvMenuModel *mine = NULL;
    LnvMenuModelItem one = amw_sub_("Mine", NULL, 0u);

    if (!amw_init_(&f, false)) return;
    amw_model_(&f);
    amw_hidden_window_(&f);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &one, 1u, &mine));
    own = amw_add_(f.u1, lnv_node_parent(f.u1, f.bar1), LNV_WIDGET_MENU_BAR);
    LNV_CHECK_OK(lnv_menu_bar_set_model(f.u1, own, mine));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    /* Settle bridge so its observed menu_bar_seq equals ui->menu_bar_seq BEFORE destroying `mine`. */
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 1u);

    lnv_menu_model_destroy(mine);
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_U64(amw_tops_(f.u1, own), 2u);
    amw_fini_(&f);
}

/* KI-375 #3d: LnvAppDesc::app_name is forwarded to the native macOS auto-generated application menu. */
static void test_amw_ki375_native_menu_receives_app_name(void)
{
    AmwFx_ f;
    LnvMenuModelItem item = amw_cmd_("file.save", 0u, NULL);
    LnvMenuModelItem top = amw_sub_("&File", &item, 1u);

    if (!amw_init_(&f, true)) return;
    amw_hidden_window_(&f);
    LNV_CHECK_OK(lnv_menu_model_create(f.ctx, &top, 1u, &f.m));
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    amw_poll_(&f, 2);

    LNV_CHECK(amw_has_label_("MenuApp"));
    LNV_CHECK(amw_has_label_("Hide MenuApp"));
    LNV_CHECK(!amw_has_label_("App"));
    amw_fini_(&f);
}

/* KI-333: a command and the keys typed before it, in one batch. `first` has its key, `second` is chosen in the menu. */
typedef struct AmwOrder_ {
    char got[16];
    uint32_t n;
} AmwOrder_;

static void amw_ran_(int line, const AmwOrder_ *o, const char *want)
{
    if (strcmp(o->got, want) != 0) lnv_test_failf(__FILE__, line, "ran \"%s\", not \"%s\"", o->got, want);
}

static void amw_first_(LnvUi *ui, LnvCommand cmd, void *user)
{
    AmwOrder_ *o = (AmwOrder_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (o->n < sizeof(o->got) - 1u) o->got[o->n++] = 'k';
}

static void amw_second_(LnvUi *ui, LnvCommand cmd, void *user)
{
    AmwOrder_ *o = (AmwOrder_ *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (o->n < sizeof(o->got) - 1u) o->got[o->n++] = 'm';
}

static void test_amw_native_after_keys(void)
{
    g_amw_host = true;
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ key, save;
    AmwOrder_ o;
    memset(&key, 0, sizeof(key));
    memset(&save, 0, sizeof(save));
    memset(&o, 0, sizeof(o));
    key.then = amw_first_;
    save.then = amw_second_;
    key.user = save.user = &o;
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    (void)amw_command_(f.u1, "x.key", "Key", &key, none, 'j');
    (void)amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    (void)amw_command_(f.u1, "app.quit", "Quit", &save, none, '\0');
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    amw_poll_(&f, 2);

    /* In the order of the user, whichever comes first. */
    amw_push_key_(&f, f.id1, (LnvKey)'j', LNV_MOD_PRIMARY);
    amw_choose_(&f, amw_item_("Save"), f.id1);
    amw_poll_(&f, 1);
    amw_poll_(&f, 1);
    amw_ran_(__LINE__, &o, "km");
    amw_choose_(&f, amw_item_("Save"), f.id1);
    amw_push_key_(&f, f.id1, (LnvKey)'j', LNV_MOD_PRIMARY);
    amw_choose_(&f, amw_item_("Save"), f.id1);
    amw_choose_(&f, amw_item_("Quit"), f.id1);      /* asks whether to save what was typed */
    amw_poll_(&f, 2);
    amw_ran_(__LINE__, &o, "kmmkmm");

    /* In a window that is not updated now the command does not wait for it, and the key does: until the window is back. */
    memset(&o, 0, sizeof(o));
    amw_push_(&f, LNV_EVENT_WINDOW_MINIMIZED, f.id1);
    amw_push_key_(&f, f.id1, (LnvKey)'j', LNV_MOD_PRIMARY);
    amw_choose_(&f, amw_item_("Save"), f.id1);
    amw_poll_(&f, 1);
    amw_ran_(__LINE__, &o, "m");
    amw_push_(&f, LNV_EVENT_WINDOW_RESTORED, f.id1);
    amw_poll_(&f, 2);
    amw_ran_(__LINE__, &o, "mk");
    /* Nor when the window goes only after the choice was made. */
    memset(&o, 0, sizeof(o));
    amw_push_key_(&f, f.id1, (LnvKey)'j', LNV_MOD_PRIMARY);
    amw_choose_(&f, amw_item_("Save"), f.id1);
    amw_push_(&f, LNV_EVENT_WINDOW_MINIMIZED, f.id1);
    amw_poll_(&f, 1);
    amw_ran_(__LINE__, &o, "m");
    amw_push_(&f, LNV_EVENT_WINDOW_RESTORED, f.id1);
    amw_poll_(&f, 2);
    amw_ran_(__LINE__, &o, "mk");
    amw_fini_(&f);
}

typedef struct AmwClose_ {
    AmwFx_ *f;
} AmwClose_;

static void amw_close_first_(LnvUi *ui, LnvCommand cmd, void *user)
{
    AmwFx_ *f = ((AmwClose_ *)user)->f;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    lnv_window_destroy(f->w1);
    f->w1 = NULL;
}

/* KI-373, 1: a command closes its window, and nothing happens after that. */
static void test_amw_native_after_close(void)
{
    uint32_t with_other;
    for (with_other = 0u; with_other < 2u; ++with_other) {
        AmwFx_ f;
        LnvNode none = {0u};
        AmwRuns_ save, other;
        AmwClose_ c;
        memset(&save, 0, sizeof(save));
        memset(&other, 0, sizeof(other));
        save.then = amw_close_first_;
        save.user = &c;
        c.f = &f;
        g_amw_host = true;             /* each time: amw_fini_ takes it back */
        if (!amw_init_(&f, true)) return;
        amw_model_(&f);
        amw_two_windows_(&f);
        (void)amw_command_(f.u1, "file.save", "Save", &save, none, 's');
        (void)amw_command_(f.u2, "file.save", "Save2", &other, none, 's');
        if (with_other == 0u) {
            lnv_window_destroy(f.w2);
            f.w2 = NULL;
            f.id2 = 0u;
            amw_poll_(&f, 1);
        }
        LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
        LNV_CHECK(amw_item_("Save")->enabled);
        amw_choose_(&f, amw_item_("Save"), f.id1);
        amw_poll_(&f, 1);
        LNV_CHECK_EQ_U64(save.n, 1u);
        LNV_CHECK(!amw_has_label_("Save"));
        if (with_other == 0u) LNV_CHECK(!amw_item_("file.save")->enabled && amw_item_("file.save")->id != 0u);
        else LNV_CHECK(amw_item_("Save2")->enabled);
        amw_fini_(&f);
    }
}

/* KI-373, 2: without memory once, the native menu is back soon, without any event. */
static void test_amw_native_memory_back(void)
{
    g_amw_host = true;
    AmwFx_ f;
    LnvNode none = {0u};
    AmwRuns_ save;
    LnvCommand c_save;
    int64_t now, look = 0;
    int i;
    memset(&save, 0, sizeof(save));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    c_save = amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    amw_poll_(&f, 2);
    LNV_CHECK_EQ_INT(lnv_app_menu_bridge_deadline_(f.app), INT64_MAX);
    LNV_CHECK_OK(lnv_ui_command_set_label(f.u1, c_save, "Save As"));
    lnv_tracking_allocator_fail_after(&f.tr, 0);
    amw_poll_(&f, 1);
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    LNV_CHECK_EQ_U64(g_amw_menu.count, 0u);
    now = lnv_time_now_ns();
    LNV_CHECK(lnv_app_menu_bridge_deadline_(f.app) <= now + 250 * LNV_NS_PER_MS);
    for (i = 0; i < 100 && look <= now; ++i) {      /* the MenuBar in the window first */
        amw_poll_(&f, 1);
        now = lnv_time_now_ns();
        look = lnv_app_next_look_(f.app, now);
        if (g_amw_menu.count != 0u) break;
    }
    LNV_CHECK(look <= now + 250 * LNV_NS_PER_MS);   /* the loop does not sleep for good */
    lnv_sleep_ns(300 * LNV_NS_PER_MS);
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Save As")->enabled);
    LNV_CHECK_EQ_INT(lnv_app_menu_bridge_deadline_(f.app), INT64_MAX);
    amw_fini_(&f);
}

/* KI-373, 3: only a focus with other commands around it makes the menu again. */
static void test_amw_native_same_scope(void)
{
    g_amw_host = true;
    AmwFx_ f;
    LnvNode none = {0u}, other, kid;
    AmwRuns_ save, comment;
    LnvAllocStats st0, st1;
    int i;
    memset(&save, 0, sizeof(save));
    memset(&comment, 0, sizeof(comment));
    if (!amw_init_(&f, true)) return;
    amw_model_(&f);
    amw_two_windows_(&f);
    other = amw_add_(f.u1, lnv_node_parent(f.u1, f.btn), LNV_WIDGET_BUTTON);
    kid = amw_add_(f.u1, f.panel, LNV_WIDGET_BUTTON);
    (void)amw_command_(f.u1, "file.save", "Save", &save, none, 's');
    (void)amw_command_(f.u1, "edit.comment", "Comment", &comment, f.panel, '/');
    LNV_CHECK_OK(lnv_app_set_menu_model(f.app, f.m));
    for (i = 0; i < 4; ++i) {      /* until all that the focus itself needs is there */
        LNV_CHECK_OK(lnv_node_focus(f.u1, (i & 1) != 0 ? f.btn : other, LNV_FOCUS_PROGRAM));
        amw_poll_(&f, 2);
    }
    lnv_tracking_allocator_stats(&f.tr, &st0);
    LNV_CHECK_OK(lnv_node_focus(f.u1, other, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 2);
    lnv_tracking_allocator_stats(&f.tr, &st1);
    LNV_CHECK_EQ_U64(st1.total_count - st0.total_count, 0u);
    LNV_CHECK(!amw_item_("Comment")->enabled);
    /* In the panel, whichever node of it. */
    LNV_CHECK_OK(lnv_node_focus(f.u1, kid, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Comment")->enabled);
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.panel, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Comment")->enabled);
    /* A text control gets Copy whether there is a command or not. */
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.btn, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(!amw_item_("Copy")->enabled && !amw_item_("Comment")->enabled);
    LNV_CHECK_OK(lnv_node_focus(f.u1, f.tf, LNV_FOCUS_PROGRAM));
    amw_poll_(&f, 1);
    LNV_CHECK(amw_item_("Copy")->enabled);
    amw_fini_(&f);
}

LNV_TEST_SUITE(app_menu_windows) = {
    {"app.menu.native_after_keys", test_amw_native_after_keys},
    {"app.menu.native_after_close", test_amw_native_after_close},
    {"app.menu.native_memory_back", test_amw_native_memory_back},
    {"app.menu.native_same_scope", test_amw_native_same_scope},
    {"conformance.app.menu.late_bars", test_amw_late_bars},
    {"conformance.app.menu.own_model", test_amw_own_model},
    {"conformance.app.menu.missing_bar_warning", test_amw_missing_bar_warning},
    {"conformance.app.menu.bind_oom", test_amw_bind_oom},
    {"conformance.app.menu.destroyed_while_binding", test_amw_destroyed_while_binding},
    {"conformance.app.menu.native_scope", test_amw_native_scope},
    {"conformance.app.menu.native_target", test_amw_native_target},
    {"conformance.app.menu.native_batches", test_amw_native_batches},
    {"conformance.app.menu.native_model_changes", test_amw_native_model_changes},
    {"conformance.app.menu.native_refused", test_amw_native_refused},
    {"conformance.app.menu.native_command_roles", test_amw_native_command_roles},
    {"conformance.app.menu.native_edit_roles", test_amw_native_edit_roles},
    {"conformance.app.menu.native_command_swap_bumps_epoch", test_amw_native_command_swap_bumps_epoch},
    {"conformance.app.menu.native_checked_revert", test_amw_native_checked_revert},
    {"conformance.app.menu.native_internal_listener_quota", test_amw_native_internal_listener_quota},
    {"conformance.app.menu.ki1284_shortcut_focus_and_keymap_refresh", test_amw_ki1284_shortcut_focus_and_keymap_refresh},
    {"conformance.app.menu.ki375_stale_epoch_ignored", test_amw_ki375_stale_epoch_ignored},
    {"conformance.app.menu.ki375_native_disabled_not_executed", test_amw_ki375_native_disabled_not_executed},
    {"conformance.app.menu.ki375_own_model_destroy_falls_back_to_app_menu", test_amw_ki375_own_model_destroy_falls_back_to_app_menu},
    {"conformance.app.menu.ki375_native_menu_receives_app_name", test_amw_ki375_native_menu_receives_app_name},
};
LNV_TEST_SUITE_COUNT(app_menu_windows);
