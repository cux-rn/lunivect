/*
 * Lunivect UI tests - the windows of a DockSpace: each has tabs and a layout of its own, and panels go from one to another
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "lnv_test.h"
#include "lunivect/core/json.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

LnvResult lnv_dock_space_verify_for_test_(const LnvUi *ui, LnvNode dock);

/* ==== Fixture ================================================================================= */

/* A panel is a letter, which is its title. The DockSpace fills the main window, which is 800 by 600 and at (100, 100) on the desktop.
 *
 * A layout is written like this: "[aB|c] + d + [E/f]". Letters that stand together are a group, and the small one is the tab that is
 * shown; "|" puts two beside each other, "/" one above the other; behind each "+" is a window that floats. "'" follows a pinned one. */
#define DK_PANELS 10u
#define DK_W 800.0f
#define DK_H 600.0f
#define DK_X 100.0f
#define DK_Y 100.0f
#define DK_BAR 32.0f
#define DK_TEXT 256u

typedef struct DkUi DkUi;
typedef void (*DkHook)(DkUi *f);

typedef struct DkWindow {
    LnvViewportId viewport;             /* 0: none */
    LnvRect rect;
    char title[16];
} DkWindow;

struct DkUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t now;
    LnvNode dock;
    LnvNode panel[DK_PANELS];
    LnvNode field[DK_PANELS];           /* in the panel */
    DkWindow window[LNV_DOCK_MAX_FLOATING * 2u];
    uint32_t windows;
    bool no_windows;                    /* the host does not want to */
    bool blind;                         /* nobody knows where the windows are */
    bool tight;                         /* there may be no memory */
    uint32_t layouts, actives;          /* events */
    char about[8];                      /* the panels that they were about */
    char said[128];
    DkHook on_layout, on_active, on_create, on_destroy; /* once */
};

static const char *dk_id(uint32_t i, char out[2])
{
    out[0] = (char)('A' + i);
    out[1] = '\0';
    return out;
}

static void dk_hook(DkUi *f, DkHook *hook)
{
    const DkHook run = *hook;
    *hook = NULL;
    if (run != NULL) run(f);
}

static DkWindow *dk_window_of(DkUi *f, LnvViewportId viewport)
{
    size_t i;
    for (i = 0u; i < sizeof(f->window) / sizeof(f->window[0]); ++i) {
        if (f->window[i].viewport == viewport) return &f->window[i];
    }
    return NULL;
}

static LnvResult dk_create(void *user, const char *title, LnvRect hint, LnvViewportId viewport, uint64_t *out)
{
    DkUi *f = (DkUi *)user;
    DkWindow *w = dk_window_of(f, LNV_VIEWPORT_MAIN);
    if (f->no_windows || w == NULL) return LNV_ERR_UNSUPPORTED;
    w->viewport = viewport;
    w->rect = hint;
    (void)snprintf(w->title, sizeof(w->title), "%s", title);
    f->windows++;
    *out = (uint64_t)(w - f->window) + 1u;
    dk_hook(f, &f->on_create);
    return LNV_OK;
}

static void dk_destroy_window(void *user, uint64_t id)
{
    DkUi *f = (DkUi *)user;
    LNV_CHECK(id > 0u && f->window[id - 1u].viewport != 0u);
    f->window[id - 1u].viewport = 0u;
    f->windows--;
    dk_hook(f, &f->on_destroy);
}

static void dk_title(void *user, uint64_t id, const char *title)
{
    DkUi *f = (DkUi *)user;
    (void)snprintf(f->window[id - 1u].title, sizeof(f->window[0].title), "%s", title);
}

static void dk_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DkUi *f = (DkUi *)user;
    LNV_UNUSED(ui);
    if (ev->type == LNV_UI_EVENT_LAYOUT_CHANGE) {
        f->layouts++;
        dk_hook(f, &f->on_layout);
    } else {
        f->actives++;
        dk_hook(f, &f->on_active);
    }
}

static void dk_may(const DkUi *f, LnvResult r)
{
    if (r != LNV_ERR_OUT_OF_MEMORY || !f->tight) LNV_CHECK_OK(r);
}

static void dk_frame(DkUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    size_t i;
    f->now += ms * LNV_NS_PER_MS;
    fi.width = DK_W;
    fi.height = DK_H;
    fi.time_ns = f->now;
    for (i = 0u; i < sizeof(f->window) / sizeof(f->window[0]); ++i) {
        const DkWindow *w = &f->window[i];
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        if (w->viewport == 0u) continue;
        m.width = w->rect.w;
        m.height = w->rect.h;
        m.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_ui_set_viewport_metrics(f->ui, w->viewport, &m));
        if (!f->blind) lnv_ui_viewport_set_position_(f->ui, w->viewport, w->rect.x, w->rect.y);
    }
    dk_may(f, lnv_ui_begin_frame(f->ui, &fi));
    dk_may(f, lnv_ui_update(f->ui));
}

static bool dk_init_on(DkUi *f, const LnvAllocator *alloc)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    uint32_t i;
    memset(f, 0, sizeof(*f));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&f->tracker, alloc));
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = f;
    host.create_floating_window = dk_create;
    host.destroy_floating_window = dk_destroy_window;
    host.set_floating_window_title = dk_title;
    ud.host = &host;
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_DOCK_SPACE, &f->dock));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->dock));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->dock, LNV_UI_EVENT_LAYOUT_CHANGE, 0u, dk_handler, f, NULL));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->dock, LNV_UI_EVENT_ACTIVE_PANEL_CHANGE, 0u, dk_handler, f, NULL));
    for (i = 0u; i < DK_PANELS; ++i) {
        LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->panel[i]));
        LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_TEXT_FIELD, &f->field[i]));
        LNV_CHECK_OK(lnv_node_append(f->ui, f->panel[i], f->field[i]));
    }
    return true;
}

static bool dk_init(DkUi *f) { return dk_init_on(f, NULL); }

static void dk_done(DkUi *f)
{
    LnvAllocStats stats;
    uint32_t i;
    for (i = 0u; f->ui != NULL && i < DK_PANELS; ++i) { /* those that are not in the dock */
        if (f->panel[i].id != 0u && lnv_ui_get_node_(f->ui, f->panel[i]) != NULL && lnv_node_parent(f->ui, f->panel[i]).id == 0u) lnv_node_destroy(f->ui, f->panel[i]);
    }
    lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(f->windows, 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &stats);
    LNV_CHECK_EQ_U64(stats.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

/* ==== Layouts as text ========================================================================= */

static LnvResult dk_add(DkUi *f, uint32_t i, const char *anchor, LnvDockDropZone zone)
{
    LnvDockPanelDesc d = lnv_dock_panel_desc_default();
    char id[2];
    d.panel_id = dk_id(i, id);
    d.content = f->panel[i];
    return lnv_dock_space_add_panel(f->ui, f->dock, &d, anchor, zone, 0.5f);
}

static bool dk_has(const DkUi *f, uint32_t i)
{
    char id[2];
    bool floats;
    return lnv_dock_space_is_floating(f->ui, f->dock, dk_id(i, id), &floats) == LNV_OK;
}

/* A node of the tree as JSON; adds the panels that it has and that are not there yet. */
static const char *dk_read(DkUi *f, const char *at, LnvStrBuf *out)
{
    LnvStrBuf a, b, pinned;
    lnv_strbuf_init(&a, lnv_default_allocator());
    lnv_strbuf_init(&b, lnv_default_allocator());
    lnv_strbuf_init(&pinned, lnv_default_allocator());
    if (*at == '[') {
        bool vertical;
        at = dk_read(f, at + 1, &a);
        vertical = *at == '/';
        LNV_CHECK(*at == '/' || *at == '|');
        at = dk_read(f, at + 1, &b);
        LNV_CHECK(*at == ']');
        (void)lnv_strbuf_appendf(out, "{\"type\":\"split\",\"vertical\":%s,\"ratio\":0.5,\"first\":%s,\"second\":%s}", vertical ? "true" : "false",
                                 lnv_strbuf_cstr(&a), lnv_strbuf_cstr(&b));
        at++;
    } else {
        uint32_t count = 0u, active = 0u;
        for (; (*at >= 'A' && *at <= 'Z') || (*at >= 'a' && *at <= 'z') || *at == '\''; ++at) {
            const uint32_t i = (uint32_t)(*at >= 'a' ? *at - 'a' : *at - 'A');
            if (*at == '\'') {
                (void)lnv_strbuf_appendf(&pinned, "%s\"%c\"", pinned.len > 0u ? "," : "", at[-1] >= 'a' ? at[-1] - 'a' + 'A' : at[-1]);
                continue;
            }
            if (!dk_has(f, i)) LNV_CHECK_OK(dk_add(f, i, NULL, LNV_DOCK_DROP_CENTER));
            if (*at >= 'a') active = count;
            (void)lnv_strbuf_appendf(&a, "%s\"%c\"", count++ > 0u ? "," : "", (char)('A' + i));
        }
        (void)lnv_strbuf_appendf(out, "{\"type\":\"tabs\",\"panels\":[%s],\"active\":%u,\"pinned\":[%s]}", lnv_strbuf_cstr(&a), (unsigned)active,
                                 lnv_strbuf_cstr(&pinned));
    }
    lnv_strbuf_destroy(&a);
    lnv_strbuf_destroy(&b);
    lnv_strbuf_destroy(&pinned);
    return at;
}

/* The first window is at (1000, 100) and 300 by 200, and each of the next ones is 400 further right. */
static void dk_set(DkUi *f, const char *layout, char active)
{
    LnvStrBuf json, main, floating;
    uint32_t count = 0u;
    lnv_strbuf_init(&json, lnv_default_allocator());
    lnv_strbuf_init(&main, lnv_default_allocator());
    lnv_strbuf_init(&floating, lnv_default_allocator());
    if (*layout == '-') {
        (void)lnv_strbuf_append_cstr(&main, "null");
        layout++;
    } else {
        layout = dk_read(f, layout, &main);
    }
    for (; strncmp(layout, " + ", 3u) == 0; ++count) {
        (void)lnv_strbuf_appendf(&floating, "%s{\"x\":%u,\"y\":100,\"w\":300,\"h\":200,\"root\":", count > 0u ? "," : "", 1000u + 400u * (unsigned)count);
        layout = dk_read(f, layout + 3, &floating);
        (void)lnv_strbuf_append_cstr(&floating, "}");
    }
    LNV_CHECK(*layout == '\0');
    (void)lnv_strbuf_appendf(&json, "{\"version\":1,\"active\":\"%c\",\"root\":%s,\"floating\":[%s]}", active, lnv_strbuf_cstr(&main), lnv_strbuf_cstr(&floating));
    LNV_CHECK_OK(lnv_dock_space_load_layout(f->ui, f->dock, lnv_strbuf_cstr(&json), json.len));
    lnv_strbuf_destroy(&json);
    lnv_strbuf_destroy(&main);
    lnv_strbuf_destroy(&floating);
    dk_frame(f, 16);
    dk_frame(f, 16);
    f->layouts = f->actives = 0u;
}

static void dk_put(char *out, char c)
{
    const size_t len = strlen(out);
    if (len + 1u < DK_TEXT) {
        out[len] = c;
        out[len + 1u] = '\0';
    }
}

static void dk_write(const LnvJsonValue *v, char *out)
{
    const LnvJsonValue *panels = lnv_json_find(v, "panels"), *pinned = lnv_json_find(v, "pinned");
    uint64_t active = 0u;
    uint32_t i, k;
    bool vertical = false;
    if (panels == NULL) {
        (void)lnv_json_get_bool(lnv_json_find(v, "vertical"), &vertical);
        dk_put(out, '[');
        dk_write(lnv_json_find(v, "first"), out);
        dk_put(out, vertical ? '/' : '|');
        dk_write(lnv_json_find(v, "second"), out);
        dk_put(out, ']');
        return;
    }
    (void)lnv_json_get_u64(lnv_json_find(v, "active"), &active);
    for (i = 0u; i < lnv_json_count(panels); ++i) {
        LnvStr id = {0};
        (void)lnv_json_get_string(lnv_json_at(panels, i), &id);
        dk_put(out, (char)(i == active ? id.ptr[0] - 'A' + 'a' : id.ptr[0]));
        for (k = 0u; pinned != NULL && k < lnv_json_count(pinned); ++k) {
            LnvStr other = {0};
            (void)lnv_json_get_string(lnv_json_at(pinned, k), &other);
            if (other.len == id.len && other.ptr[0] == id.ptr[0]) dk_put(out, '\'');
        }
    }
}

/* Looks at everything that has to be true of any layout as well. */
static const char *dk_layout(DkUi *f, char out[DK_TEXT])
{
    LnvStrBuf json;
    LnvJsonDoc *doc = NULL;
    const LnvJsonValue *root, *floating;
    uint32_t i;
    out[0] = '\0';
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f->ui, f->dock));
    lnv_strbuf_init(&json, lnv_default_allocator());
    LNV_CHECK_OK(lnv_dock_space_save_layout(f->ui, f->dock, &json));
    LNV_CHECK_OK(lnv_json_parse(lnv_default_allocator(), lnv_strbuf_cstr(&json), json.len, NULL, &doc, NULL));
    if (doc != NULL) {
        root = lnv_json_find(lnv_json_root(doc), "root");
        floating = lnv_json_find(lnv_json_root(doc), "floating");
        if (lnv_json_type(root) == LNV_JSON_NULL) dk_put(out, '-');
        else dk_write(root, out);
        for (i = 0u; i < lnv_json_count(floating); ++i) {
            dk_put(out, ' ');
            dk_put(out, '+');
            dk_put(out, ' ');
            dk_write(lnv_json_find(lnv_json_at(floating, i), "root"), out);
        }
        LNV_CHECK_EQ_U64(f->windows, lnv_json_count(floating));
    }
    lnv_json_doc_destroy(doc);
    lnv_strbuf_destroy(&json);
    return out;
}

static void dk_is_at(DkUi *f, int line, const char *want)
{
    char got[DK_TEXT];
    if (strcmp(dk_layout(f, got), want) != 0) lnv_test_failf(__FILE__, line, "the layout is %s, not %s", got, want);
}
#define DK_IS(f, want) dk_is_at((f), __LINE__, (want))

static char dk_active(const DkUi *f)
{
    char id[8] = "";
    LNV_CHECK_OK(lnv_dock_space_active_panel(f->ui, f->dock, id, sizeof(id), NULL));
    return id[0] != '\0' ? id[0] : '-';
}

/* The window that has the panel; NULL: the main one. */
static DkWindow *dk_where(DkUi *f, char panel)
{
    const LnvViewportId viewport = lnv_ui_node_viewport_(f->ui, f->panel[panel - 'A']);
    return viewport != LNV_VIEWPORT_MAIN ? dk_window_of(f, viewport) : NULL;
}

static void dk_pointer(DkUi *f, LnvViewportId viewport, LnvEventType type, float x, float y, LnvPointerButton button)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : button;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP || button == LNV_BUTTON_NONE ? 0u : LNV_BUTTON_MASK(button);
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f->ui, viewport, &ev));
}

static void dk_click(DkUi *f, LnvViewportId viewport, float x, float y)
{
    dk_pointer(f, viewport, LNV_EVENT_POINTER_MOVE, x, y, LNV_BUTTON_NONE);
    dk_pointer(f, viewport, LNV_EVENT_POINTER_DOWN, x, y, LNV_BUTTON_LEFT);
    dk_pointer(f, viewport, LNV_EVENT_POINTER_UP, x, y, LNV_BUTTON_LEFT);
    dk_frame(f, 16);
}

static void dk_key(DkUi *f, LnvViewportId viewport, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->now;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f->ui, viewport, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f->ui, viewport, &ev));
    dk_frame(f, 16);
}

static void dk_close(DkUi *f, LnvViewportId viewport)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    dk_may(f, lnv_ui_push_event_viewport(f->ui, viewport, &ev));
    dk_frame(f, 16);
}

/* ==== The windows ============================================================================= */

static void test_windows_tabs(void)
{
    DkUi f;
    DkWindow *w;
    LnvRect a, b;
    LNV_REQUIRE(dk_init(&f));
    dk_set(&f, "[aB|c] + [Def/g]", 'A');
    DK_IS(&f, "[aB|c] + [DEf/g]");
    w = dk_where(&f, 'F');
    LNV_REQUIRE(w != NULL);
    LNV_CHECK(dk_where(&f, 'D') == w && dk_where(&f, 'G') == w && dk_where(&f, 'A') == NULL);
    LNV_CHECK(strcmp(w->title, "F") == 0);

    /* The content lies below the tabs: 300 wide, and half of 200 less the splitter high. */
    a = lnv_node_window_bounds(f.ui, f.panel['F' - 'A']);
    b = lnv_node_window_bounds(f.ui, f.panel['G' - 'A']);
    LNV_CHECK(a.x == 0.0f && a.w == 300.0f && b.x == 0.0f && b.w == 300.0f);
    LNV_CHECK(a.y > 0.0f && a.y <= DK_BAR && b.y > a.y + a.h + a.y && fabsf(a.h - b.h) < 1.0f);

    /* Its tabs are clicked there. */
    dk_click(&f, w->viewport, 50.0f, 10.0f);
    DK_IS(&f, "[aB|c] + [dEF/g]");
    LNV_CHECK_EQ_INT(dk_active(&f), 'D');
    LNV_CHECK(strcmp(w->title, "D") == 0 && lnv_ui_active_viewport(f.ui) == w->viewport);
    dk_click(&f, w->viewport, 50.0f, b.y - 5.0f);
    LNV_CHECK_EQ_INT(dk_active(&f), 'G');
    LNV_CHECK(strcmp(w->title, "G") == 0);

    /* Another title. */
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, f.dock, "G", "Gee"));
    LNV_CHECK_OK(lnv_dock_space_set_panel_title(f.ui, f.dock, "D", "Dee")); /* is not in front */
    LNV_CHECK(strcmp(w->title, "Gee") == 0);
    LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, f.dock, "A"));
    LNV_CHECK(strcmp(w->title, "Dee") == 0); /* none of them is active: the first group */

    /* The splitter moves, and only there. At 200 there was just room for the least height of both. */
    w->rect.h = 600.0f;
    dk_frame(&f, 16);
    a = lnv_node_window_bounds(f.ui, f.panel['D' - 'A']);
    dk_pointer(&f, w->viewport, LNV_EVENT_POINTER_DOWN, 150.0f, 300.0f, LNV_BUTTON_LEFT);
    dk_pointer(&f, w->viewport, LNV_EVENT_POINTER_MOVE, 150.0f, 340.0f, LNV_BUTTON_LEFT);
    dk_pointer(&f, w->viewport, LNV_EVENT_POINTER_UP, 150.0f, 340.0f, LNV_BUTTON_LEFT);
    dk_frame(&f, 16);
    b = lnv_node_window_bounds(f.ui, f.panel['D' - 'A']);
    if (fabsf(b.h - a.h - 40.0f) > 3.0f) lnv_test_failf(__FILE__, __LINE__, "from %.1f to %.1f, not 40 more", a.h, b.h);
    LNV_CHECK_EQ_U64(f.layouts, 1u);
    dk_done(&f);
}

/* What is at the same place in the main window is not meant. */
static void test_windows_click_is_for_one(void)
{
    DkUi f;
    DkWindow *w;
    LNV_REQUIRE(dk_init(&f));
    dk_set(&f, "aBC + [d/e]", 'D');
    w = dk_where(&f, 'D');
    LNV_REQUIRE(w != NULL);
    dk_click(&f, w->viewport, 250.0f, 110.0f);  /* in the bar of E, right of its tab */
    dk_click(&f, w->viewport, 250.0f, 10.0f);   /* there the main window has the tab of B */
    dk_click(&f, w->viewport, 290.0f, 60.0f);   /* in D */
    DK_IS(&f, "aBC + [d/e]");
    LNV_CHECK_EQ_U64(f.layouts, 0u);

    dk_done(&f);
}

static void test_windows_anchors(void)
{
    DkUi f;
    LnvRect where = {500.0f, 300.0f, 320.0f, 240.0f};
    LNV_REQUIRE(dk_init(&f));
    dk_set(&f, "[aB|cD] + e + f", 'A');
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "B", "E", LNV_DOCK_DROP_CENTER, 0.5f));
    DK_IS(&f, "[a|cD] + Eb + f");
    LNV_CHECK_EQ_INT(dk_active(&f), 'B');
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == dk_where(&f, 'E')->viewport);
    LNV_CHECK_EQ_U64(f.layouts, 1u);
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "D", "B", LNV_DOCK_DROP_TOP, 0.5f));
    DK_IS(&f, "[a|c] + [d/Eb] + f");
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "F", "D", LNV_DOCK_DROP_LEFT, 0.5f)); /* its window goes */
    DK_IS(&f, "[a|c] + [[f|d]/Eb]");
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "A", "C", LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "C", "F", LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "A", "F", LNV_DOCK_DROP_CENTER, 0.5f));
    DK_IS(&f, "- + [[FCa|d]/Eb]");
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "D", NULL, LNV_DOCK_DROP_CENTER, 0.5f)); /* the first one there */
    DK_IS(&f, "d + [FCa/Eb]");

    /* Out of a window that has others, and not out of one where it is alone. */
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, f.dock, "C", where));
    DK_IS(&f, "d + [Fa/Eb] + c");
    LNV_CHECK(dk_where(&f, 'C')->rect.x == 500.0f && dk_where(&f, 'C')->rect.w == 320.0f);
    f.layouts = 0u;
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, f.dock, "C", lnv_rect(0.0f, 0.0f, 400.0f, 400.0f)));
    LNV_CHECK_EQ_U64(f.layouts, 0u);
    LNV_CHECK(dk_where(&f, 'C')->rect.x == 500.0f);

    /* A new one, beside one that floats. */
    LNV_CHECK_OK(dk_add(&f, 'H' - 'A', "C", LNV_DOCK_DROP_RIGHT));
    DK_IS(&f, "d + [Fa/Eb] + [c|h]");
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, f.dock, "C"));
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, f.dock, "H"));
    f.panel['C' - 'A'].id = f.panel['H' - 'A'].id = 0u;
    DK_IS(&f, "d + [Fa/Eb]");

    /* The host has no more windows. */
    f.no_windows = true;
    LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, f.dock, "B", where), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, f.dock, "D", where), LNV_ERR_UNSUPPORTED);
    DK_IS(&f, "d + [Fa/Eb]");
    dk_done(&f);
}

/* The others go home, or they would be added to a group: a layout says where all of them are. */
static void dk_only(DkUi *f, const char *layout)
{
    uint32_t k;
    for (k = 0u; k < DK_PANELS; ++k) {
        char id[2];
        if (strchr(layout, 'A' + (int)k) == NULL && strchr(layout, 'a' + (int)k) == NULL && dk_has(f, k)) {
            LNV_CHECK_OK(lnv_dock_space_remove_panel(f->ui, f->dock, dk_id(k, id)));
            LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->panel[k]));
        }
    }
}

/* The keys go to the dock from every window: Ctrl+Tab to the next panel in any of them, Ctrl+W closes the one with the keyboard. */
static void test_windows_keys(void)
{
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    dk_only(&f, "abcde");
    dk_set(&f, "aB + [c/dE]", 'C');
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.dock, LNV_PROP_TAB_SWITCH_MODE, LNV_PROP_TAB_SWITCH_MODE_LINEAR));
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.field['C' - 'A'], LNV_FOCUS_PROGRAM));
    dk_frame(&f, 16);
    dk_key(&f, lnv_ui_active_viewport(f.ui), LNV_KEY_TAB, LNV_MOD_CTRL);
    LNV_CHECK_EQ_INT(dk_active(&f), 'D');
    dk_key(&f, lnv_ui_active_viewport(f.ui), LNV_KEY_TAB, LNV_MOD_CTRL);
    LNV_CHECK_EQ_INT(dk_active(&f), 'E');
    DK_IS(&f, "aB + [c/De]");
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == dk_where(&f, 'E')->viewport);
    dk_key(&f, lnv_ui_active_viewport(f.ui), LNV_KEY_TAB, LNV_MOD_CTRL);
    LNV_CHECK_EQ_INT(dk_active(&f), 'A');
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == LNV_VIEWPORT_MAIN);
    dk_key(&f, LNV_VIEWPORT_MAIN, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT);
    LNV_CHECK_EQ_INT(dk_active(&f), 'E');
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == dk_where(&f, 'E')->viewport);
    /* To the default group: out of the window, into the main one. */
    dk_key(&f, lnv_ui_active_viewport(f.ui), (LnvKey)'m', LNV_MOD_CTRL | LNV_MOD_SHIFT);
    DK_IS(&f, "ABe + [c/d]");
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == LNV_VIEWPORT_MAIN);
    dk_done(&f);
}

static void test_windows_close(void)
{
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    dk_set(&f, "[aB|c] + [dE/Fg] + h", 'D');
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.field['D' - 'A'], LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_INT(dk_active(&f), 'D');
    f.layouts = f.actives = 0u;
    dk_close(&f, dk_where(&f, 'D')->viewport);
    DK_IS(&f, "[ABdEFG|c] + h");
    LNV_CHECK_EQ_INT(dk_active(&f), 'D');
    LNV_CHECK_EQ_U64(f.layouts, 1u);
    LNV_CHECK_EQ_U64(f.actives, 0u);
    LNV_CHECK(lnv_ui_focused(f.ui).id == f.field['D' - 'A'].id && lnv_ui_active_viewport(f.ui) == LNV_VIEWPORT_MAIN);

    /* Into an empty one. */
    dk_only(&f, "[aB/Cd]");
    dk_set(&f, "- + [aB/Cd]", 'D');
    dk_close(&f, dk_where(&f, 'D')->viewport);
    DK_IS(&f, "ABCd");
    dk_done(&f);
}

static void test_windows_files(void)
{
    static const char *const layouts[] = {
        "a", "- + a", "- + [aB'|[c/DEf]]", "[a|b] + [c/d] + [E'f|g]", "[a'B|[c/[d|e]]] + Fg + h + [i/j]",
    };
    LnvStrBuf first, second;
    size_t i;
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    lnv_strbuf_init(&first, lnv_default_allocator());
    lnv_strbuf_init(&second, lnv_default_allocator());
    for (i = 0u; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        uint64_t window;
        dk_only(&f, layouts[i]);
        dk_set(&f, layouts[i], 'A');
        DK_IS(&f, layouts[i]);
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, f.dock, &first));
        window = f.window[0].viewport;
        LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, f.dock, lnv_strbuf_cstr(&first), first.len));
        LNV_CHECK_EQ_U64(f.window[0].viewport, window); /* the same windows */
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, f.dock, &second));
        LNV_CHECK(first.len == second.len && memcmp(lnv_strbuf_cstr(&first), lnv_strbuf_cstr(&second), first.len) == 0);
    }
    lnv_strbuf_destroy(&first);
    lnv_strbuf_destroy(&second);
    dk_done(&f);
}

/* A reader finds the tabs of a window in that window. */
static void test_windows_for_a_reader(void)
{
    DkUi f;
    DkWindow *w;
    LnvNode frame;
    LnvSemanticId kids[16];
    uint32_t count, i, tabs;
    LNV_REQUIRE(dk_init(&f));
    dk_set(&f, "aBC + [d/Ef]", 'F');
    w = dk_where(&f, 'D');
    LNV_REQUIRE(w != NULL);
    frame = lnv_node_parent(f.ui, f.panel['D' - 'A']);
    for (i = 0u; i < 2u; ++i) {
        const LnvNode at = i == 0u ? f.dock : frame;
        uint32_t k;
        count = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(at), kids, 16u);
        for (k = tabs = 0u; k < count && k < 16u; ++k) {
            LnvSemanticInfo info = lnv_semantic_info_init();
            if (lnv_ui_semantic_info(f.ui, kids[k], &info) != LNV_OK || info.base.role != LNV_ROLE_TAB) continue;
            tabs++;
            LNV_CHECK(info.viewport == (i == 0u ? LNV_VIEWPORT_MAIN : w->viewport));
        }
        LNV_CHECK_EQ_U64(tabs, 3u);
    }
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(frame, 0x20000u | 4u), LNV_SEM_ACTION_CLICK, NULL));
    DK_IS(&f, "aBC + [d/eF]");
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.dock, 0x20000u | 4u), LNV_SEM_ACTION_CLICK, NULL) != LNV_OK);
    dk_done(&f);
}

/* A DockSpace in a panel: windows do not come out of windows. */
static void test_windows_nested(void)
{
    DkUi f;
    LnvDockPanelDesc d = lnv_dock_panel_desc_default();
    LnvNode inner = {0u}, page = {0u};
    LNV_REQUIRE(dk_init(&f));
    dk_set(&f, "[a|b] + c", 'A');
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_DOCK_SPACE, &inner));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &page));
    lnv_node_destroy(f.ui, f.field[1]);         /* a panel has one child */
    f.field[1].id = 0u;
    LNV_CHECK_OK(lnv_node_append(f.ui, f.panel[1], inner));
    d.panel_id = "x";
    d.content = page;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, inner, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, inner, "x", lnv_rect(50.0f, 50.0f, 200.0f, 200.0f)));
    LNV_CHECK_EQ_INT(lnv_dock_space_float_panel(f.ui, f.dock, "B", lnv_rect(50.0f, 50.0f, 200.0f, 200.0f)), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_dock_space_dock_panel(f.ui, f.dock, "B", "C", LNV_DOCK_DROP_CENTER, 0.5f), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_dock_space_verify_for_test_(f.ui, f.dock));
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, inner, "x", NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "B", "C", LNV_DOCK_DROP_CENTER, 0.5f));
    DK_IS(&f, "a + Cb");
    dk_done(&f);
}

static uint32_t dk_rand(uint32_t *seed)
{
    *seed = *seed * 1664525u + 1013904223u;
    return *seed >> 16;
}

static uint32_t g_dk_seed;

/* One of the things that an application does; everything may fail, but never by halves. */
static void dk_do_something(DkUi *f)
{
    const uint32_t a = dk_rand(&g_dk_seed) % DK_PANELS, b = dk_rand(&g_dk_seed) % DK_PANELS, what = dk_rand(&g_dk_seed) % 16u;
    const LnvDockDropZone zone = (LnvDockDropZone)(dk_rand(&g_dk_seed) % 5u);
    char id[2], anchor[2];
    (void)dk_id(a, id);
    (void)dk_id(b, anchor);
    if (what < 4u) {
        (void)lnv_dock_space_float_panel(f->ui, f->dock, id, lnv_rect(1000.0f + 10.0f * (float)a, 100.0f, 300.0f, 200.0f));
    } else if (what < 10u) {
        (void)lnv_dock_space_dock_panel(f->ui, f->dock, id, what == 4u ? NULL : anchor, zone, 0.3f);
    } else if (what < 12u) {
        (void)lnv_dock_space_activate_panel(f->ui, f->dock, id);
    } else if (what == 12u) {
        if (lnv_dock_space_remove_panel(f->ui, f->dock, id) == LNV_OK) f->panel[a].id = 0u;
    } else if (what == 13u) {
        if (f->panel[a].id == 0u && lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->panel[a]) != LNV_OK) f->panel[a].id = 0u;
        if (f->panel[a].id != 0u && !dk_has(f, a)) (void)dk_add(f, a, dk_has(f, b) ? anchor : NULL, zone);
    } else if (what == 14u) {
        const DkWindow *w = &f->window[b];
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
        if (w->viewport != 0u) (void)lnv_ui_push_event_viewport(f->ui, w->viewport, &ev);
    } else {
        LnvStrBuf json;
        lnv_strbuf_init(&json, lnv_default_allocator());
        if (lnv_dock_space_save_layout(f->ui, f->dock, &json) == LNV_OK) {
            (void)lnv_dock_space_load_layout(f->ui, f->dock, lnv_strbuf_cstr(&json), json.len);
        }
        lnv_strbuf_destroy(&json);
    }
}

static void test_windows_at_random(void)
{
    uint32_t round, step;
    DkUi f;
    for (round = 0u; round < 30u; ++round) {
        LNV_REQUIRE(dk_init(&f));
        g_dk_seed = 1000u + round;
        dk_set(&f, round % 2u == 0u ? "[aB|[cD/E]] + [f/gH]" : "aBCDE + f + gHIJ", 'A');
        for (step = 0u; step < 120u; ++step) {
            char got[DK_TEXT];
            if (round % 3u == 0u) {
                DkHook *const hooks[4] = {&f.on_layout, &f.on_active, &f.on_create, &f.on_destroy};
                *hooks[dk_rand(&g_dk_seed) % 4u] = dk_do_something;
            }
            if (round % 5u == 1u && f.panel[step % DK_PANELS].id != 0u) (void)lnv_node_focus(f.ui, f.field[step % DK_PANELS], LNV_FOCUS_PROGRAM);
            dk_do_something(&f);
            f.on_layout = f.on_active = f.on_create = f.on_destroy = NULL;
            (void)dk_layout(&f, got);
            if (step % 4u == 0u) dk_frame(&f, 16);
            if (lnv_test_current_failed()) {
                lnv_test_failf(__FILE__, __LINE__, "round %u, step %u: %s", (unsigned)round, (unsigned)step, got);
                break;
            }
        }
        dk_done(&f);
        if (lnv_test_current_failed()) return;
    }
}

/* Memory runs out at every place, and then there is some again. */
static void test_windows_out_of_memory(void)
{
    static const char *const what[] = {"float", "dock", "beside", "load", "close", "add"};
    size_t i;
    for (i = 0u; i < sizeof(what) / sizeof(what[0]); ++i) {
        int64_t after;
        for (after = 0; after < 400; ++after) {
            char before[DK_TEXT], now[DK_TEXT];
            LnvStrBuf json;
            LnvResult r = LNV_OK;
            DkUi f;
            LNV_REQUIRE(dk_init(&f));
            lnv_strbuf_init(&json, lnv_default_allocator());
            dk_set(&f, "[aB|cD] + [e/Fg]", 'A');
            LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, f.dock, &json));
            LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "G", "A", LNV_DOCK_DROP_CENTER, 0.5f));
            LNV_CHECK_OK(lnv_dock_space_dock_panel(f.ui, f.dock, "F", "A", LNV_DOCK_DROP_CENTER, 0.5f));
            LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, f.dock, "F", lnv_rect(1400.0f, 100.0f, 300.0f, 200.0f)));
            (void)dk_layout(&f, before);
            f.tight = true;
            lnv_tracking_allocator_fail_after(&f.tracker, after);
            switch (i) {
            case 0u: r = lnv_dock_space_float_panel(f.ui, f.dock, "G", lnv_rect(1000.0f, 400.0f, 300.0f, 200.0f)); break;
            case 1u: r = lnv_dock_space_dock_panel(f.ui, f.dock, "A", "E", LNV_DOCK_DROP_CENTER, 0.5f); break;
            case 2u: r = lnv_dock_space_dock_panel(f.ui, f.dock, "B", "F", LNV_DOCK_DROP_TOP, 0.5f); break;
            case 3u: r = lnv_dock_space_load_layout(f.ui, f.dock, lnv_strbuf_cstr(&json), json.len); break;
            case 4u: dk_close(&f, dk_where(&f, 'E')->viewport); r = f.windows == 1u ? LNV_OK : LNV_ERR_OUT_OF_MEMORY; break;
            default: r = dk_add(&f, 'H' - 'A', "E", LNV_DOCK_DROP_LEFT); break;
            }
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            f.tight = false;
            (void)dk_layout(&f, now);
            if (r != LNV_OK && strcmp(before, now) != 0) lnv_test_failf(__FILE__, __LINE__, "%s, after %d: %s has become %s", what[i], (int)after, before, now);
            dk_frame(&f, 16);
            lnv_strbuf_destroy(&json);
            dk_done(&f);
            if (r == LNV_OK || lnv_test_current_failed()) break;
        }
        LNV_CHECK(after < 400);
    }
}

LNV_TEST_SUITE(ui_dock) = {
    { "ui.dock.windows_tabs", test_windows_tabs },
    { "ui.dock.windows_click_is_for_one", test_windows_click_is_for_one },
    { "ui.dock.windows_anchors", test_windows_anchors },
    { "ui.dock.windows_keys", test_windows_keys },
    { "ui.dock.windows_close", test_windows_close },
    { "ui.dock.windows_files", test_windows_files },
    { "ui.dock.windows_for_a_reader", test_windows_for_a_reader },
    { "ui.dock.windows_nested", test_windows_nested },
    { "ui.dock.windows_at_random", test_windows_at_random },
    { "ui.dock.windows_out_of_memory", test_windows_out_of_memory },
};
LNV_TEST_SUITE_COUNT(ui_dock);
