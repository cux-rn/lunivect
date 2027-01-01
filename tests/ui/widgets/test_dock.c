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
char lnv_wds_drag_for_test_(const LnvUi *ui, LnvNode dock, LnvRect *out_rect);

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
    bool minimized;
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
    bool mirrored;                      /* from right to left */
    uint32_t layouts, actives;          /* events */
    char said[128];
    LnvSystemCursor cursor;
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
    w->minimized = false;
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

static LnvResult dk_cursor(void *user, LnvSystemCursor cursor)
{
    ((DkUi *)user)->cursor = cursor;
    return LNV_OK;
}

static void dk_heard(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    DkUi *f = (DkUi *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION) (void)snprintf(f->said, sizeof(f->said), "%s", events[i].announcement);
    }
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
        lnv_ui_viewport_set_position_(f->ui, w->viewport, w->rect.x, w->rect.y, f->blind || w->minimized ? 0.0f : 1.0f);
    }
    lnv_ui_viewport_set_position_(f->ui, LNV_VIEWPORT_MAIN, DK_X, DK_Y, f->blind ? 0.0f : 1.0f);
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
    host.set_cursor = dk_cursor;
    ud.host = &host;
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, dk_heard, f));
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

/* The same where the test goes on with what it gets: a window of its own, which is none of the others, when the panel is in none. */
static DkWindow *dk_window(DkUi *f, char panel)
{
    static DkWindow none;
    DkWindow *w = dk_where(f, panel);
    LNV_CHECK(w != NULL);
    if (w != NULL) return w;
    memset(&none, 0, sizeof(none));
    return &none;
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
    dk_may(f, lnv_ui_push_event_viewport(f->ui, viewport, &ev));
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
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == dk_window(&f, 'E')->viewport);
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
    LNV_CHECK(dk_window(&f, 'C')->rect.x == 500.0f && dk_window(&f, 'C')->rect.w == 320.0f);
    f.layouts = 0u;
    LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, f.dock, "C", lnv_rect(0.0f, 0.0f, 400.0f, 400.0f)));
    LNV_CHECK_EQ_U64(f.layouts, 0u);
    LNV_CHECK(dk_window(&f, 'C')->rect.x == 500.0f);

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
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == dk_window(&f, 'E')->viewport);
    dk_key(&f, lnv_ui_active_viewport(f.ui), LNV_KEY_TAB, LNV_MOD_CTRL);
    LNV_CHECK_EQ_INT(dk_active(&f), 'A');
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == LNV_VIEWPORT_MAIN);
    dk_key(&f, LNV_VIEWPORT_MAIN, LNV_KEY_TAB, LNV_MOD_CTRL | LNV_MOD_SHIFT);
    LNV_CHECK_EQ_INT(dk_active(&f), 'E');
    LNV_CHECK(lnv_ui_active_viewport(f.ui) == dk_window(&f, 'E')->viewport);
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
    dk_close(&f, dk_window(&f, 'D')->viewport);
    DK_IS(&f, "[ABdEFG|c] + h");
    LNV_CHECK_EQ_INT(dk_active(&f), 'D');
    LNV_CHECK_EQ_U64(f.layouts, 1u);
    LNV_CHECK_EQ_U64(f.actives, 0u);
    LNV_CHECK(lnv_ui_focused(f.ui).id == f.field['D' - 'A'].id && lnv_ui_active_viewport(f.ui) == LNV_VIEWPORT_MAIN);

    /* Into an empty one. */
    dk_only(&f, "[aB/Cd]");
    dk_set(&f, "- + [aB/Cd]", 'D');
    dk_close(&f, dk_window(&f, 'D')->viewport);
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
            case 4u: dk_close(&f, dk_window(&f, 'E')->viewport); r = f.windows == 1u ? LNV_OK : LNV_ERR_OUT_OF_MEMORY; break;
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

/* ==== A tab is dragged ======================================================================== */

#define DK_MAIN LNV_VIEWPORT_MAIN

/* `layout`, and none of the other panels that are left from before. */
static void dk_just(DkUi *f, const char *layout, char active)
{
    uint32_t i;
    for (i = 0u; i < DK_PANELS; ++i) {
        char id[2];
        if (!dk_has(f, i) || strchr(layout, 'A' + (int)i) != NULL || strchr(layout, 'a' + (int)i) != NULL) continue;
        LNV_CHECK_OK(lnv_dock_space_remove_panel(f->ui, f->dock, dk_id(i, id)));
        LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_PANEL, &f->panel[i]));
        LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_TEXT_FIELD, &f->field[i]));
        LNV_CHECK_OK(lnv_node_append(f->ui, f->panel[i], f->field[i]));
    }
    dk_set(f, layout, active);
}

static LnvViewportId dk_view(DkUi *f, char panel)
{
    const DkWindow *w = dk_where(f, panel);
    return w != NULL ? w->viewport : DK_MAIN;
}

/* The tab of the panel, in its window. */
static LnvRect dk_tab(DkUi *f, char panel)
{
    const LnvNode at = dk_where(f, panel) != NULL ? lnv_node_parent(f->ui, f->panel[panel - 'A']) : f->dock;
    LnvSemanticId kids[32];
    const uint32_t count = lnv_ui_semantic_children_ex(f->ui, lnv_semantic_id_node(at), kids, 32u);
    uint32_t i;
    for (i = 0u; i < count && i < 32u; ++i) {
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_semantic_info(f->ui, kids[i], &info) != LNV_OK || info.base.role != LNV_ROLE_TAB) continue;
        if (info.base.name != NULL && info.base.name[0] == panel) return info.bounds_dip;
    }
    lnv_test_failf(__FILE__, __LINE__, "there is no tab %c", panel);
    return lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
}

/* The content of the panel, in its window. */
static LnvRect dk_page(DkUi *f, char panel) { return lnv_node_window_bounds(f->ui, f->panel[panel - 'A']); }

static LnvVec2 dk_mid(LnvRect r) { return lnv_vec2(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }

static char dk_drag(const DkUi *f) { return lnv_wds_drag_for_test_(f->ui, f->dock, NULL); }

/* So far from its left edge a tab is held: not at the end that has the button to close it. */
static float dk_hold(const DkUi *f, LnvRect tab) { return f->mirrored ? tab.w - 10.0f : 10.0f; }

/* The button goes down on the tab, and the pointer moves by 8 along the bar. */
static LnvVec2 dk_take(DkUi *f, char panel)
{
    const LnvRect tab = dk_tab(f, panel);
    const LnvViewportId viewport = dk_view(f, panel);
    const LnvVec2 at = lnv_vec2(tab.x + dk_hold(f, tab), tab.y + 12.0f);
    dk_pointer(f, viewport, LNV_EVENT_POINTER_MOVE, at.x, at.y, LNV_BUTTON_NONE);
    dk_pointer(f, viewport, LNV_EVENT_POINTER_DOWN, at.x, at.y, LNV_BUTTON_LEFT);
    dk_frame(f, 16);
    f->layouts = f->actives = 0u;
    f->said[0] = '\0';
    dk_pointer(f, viewport, LNV_EVENT_POINTER_MOVE, at.x + (f->mirrored ? -8.0f : 8.0f), at.y, LNV_BUTTON_LEFT);
    dk_frame(f, 16);
    LNV_CHECK(dk_drag(f) != '\0');
    return at;
}

/* Drags `panel` to a place on the desktop or, if nobody knows that, in its own window, and looks at what there is to see. */
static void dk_to(DkUi *f, LnvViewportId from, LnvVec2 desk)
{
    DkWindow *w = from != DK_MAIN ? dk_window_of(f, from) : NULL;
    const LnvVec2 at = f->blind ? desk : lnv_vec2(desk.x - (w != NULL ? w->rect.x : DK_X), desk.y - (w != NULL ? w->rect.y : DK_Y));
    dk_pointer(f, from, LNV_EVENT_POINTER_MOVE, at.x, at.y, LNV_BUTTON_LEFT);
    dk_frame(f, 16);
}

static void dk_drop(DkUi *f, LnvViewportId from, LnvVec2 desk)
{
    DkWindow *w = from != DK_MAIN ? dk_window_of(f, from) : NULL;
    const LnvVec2 at = f->blind ? desk : lnv_vec2(desk.x - (w != NULL ? w->rect.x : DK_X), desk.y - (w != NULL ? w->rect.y : DK_Y));
    dk_pointer(f, from, LNV_EVENT_POINTER_UP, at.x, at.y, LNV_BUTTON_LEFT);
    dk_frame(f, 16);
    LNV_CHECK_EQ_INT(dk_drag(f), '\0');
}

/* A point of the window with the panel `in`, on the desktop. */
static LnvVec2 dk_desk(DkUi *f, char in, LnvVec2 at)
{
    const DkWindow *w = dk_where(f, in);
    if (f->blind) return at;
    return lnv_vec2(at.x + (w != NULL ? w->rect.x : DK_X), at.y + (w != NULL ? w->rect.y : DK_Y));
}

/* The group that was shown is the one of the tab and the page below it, which lie on whole pixels. */
static bool dk_same_place(LnvRect shown, LnvRect page, LnvRect tab)
{
    return fabsf(shown.x - page.x) < 1.01f && fabsf(shown.x + shown.w - page.x - page.w) < 1.01f && fabsf(shown.y - tab.y) < 1.01f &&
           fabsf(shown.y + shown.h - page.y - page.h) < 1.01f;
}

/* Lets go of `panel` at `at` in the window of the panel `in`. Nothing changes before, and then `panel` has the place that was shown.
 * `drop`: what it is, as lnv_wds_drag_for_test_ says it. */
static void dk_carry(DkUi *f, int line, char panel, char in, LnvVec2 at, char drop, const char *want)
{
    char before[DK_TEXT], now[DK_TEXT];
    const LnvViewportId from = dk_view(f, panel);
    const LnvVec2 desk = dk_desk(f, in, at);
    LnvRect shown, page, tab;
    uint32_t layouts;
    (void)dk_take(f, panel);
    (void)dk_layout(f, before);
    dk_to(f, from, desk);
    if (lnv_wds_drag_for_test_(f->ui, f->dock, &shown) != drop) {
        lnv_test_failf(__FILE__, line, "%c over %c is '%c', not '%c'", panel, in, lnv_wds_drag_for_test_(f->ui, f->dock, NULL), drop);
    }
    if ((f->cursor == LNV_CURSOR_NOT_ALLOWED) != (drop == '!')) lnv_test_failf(__FILE__, line, "the cursor is %d", (int)f->cursor);
    if (strcmp(dk_layout(f, now), before) != 0 || f->layouts != 0u) lnv_test_failf(__FILE__, line, "%s has become %s", before, now);
    dk_drop(f, from, desk);
    layouts = f->layouts;
    dk_frame(f, 16);
    dk_is_at(f, line, want);
    if (layouts != (strcmp(before, want) != 0 ? 1u : 0u)) lnv_test_failf(__FILE__, line, "onLayoutChange came %u times", (unsigned)layouts);
    if (dk_active(f) != panel) lnv_test_failf(__FILE__, line, "%c is active, not %c", dk_active(f), panel);
    if (drop != 'd') return;
    page = dk_page(f, panel);
    tab = dk_tab(f, panel);
    if (!dk_same_place(shown, page, tab)) {
        lnv_test_failf(__FILE__, line, "shown at %.1f %.1f %.1f %.1f; it is at %.1f %.1f %.1f %.1f below its tab", (double)shown.x, (double)shown.y,
                       (double)shown.w, (double)shown.h, (double)page.x, (double)page.y, (double)page.w, (double)page.h);
    }
}
#define DK_CARRY(f, panel, in, at, drop, want) dk_carry((f), __LINE__, (panel), (in), (at), (drop), (want))

/* Beside another tab: just past the middle of it, or before that. */
static LnvVec2 dk_past(DkUi *f, char panel, char other, bool past)
{
    const LnvRect from = dk_tab(f, panel), to = dk_tab(f, other);
    /* The edge that leads has to pass the middle of the other one. */
    const float lead = to.x + to.w * 0.5f + dk_hold(f, from) - (to.x > from.x ? from.w : 0.0f);
    return lnv_vec2(lead + ((to.x > from.x) == past ? 3.0f : -3.0f), to.y + 10.0f);
}

static void test_drag_along_the_bar(void)
{
    DkUi f;
    LnvVec2 at;
    LnvRect tab;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aBCD|e] + fG", 'A');
    DK_CARRY(&f, 'A', 'B', dk_past(&f, 'A', 'B', false), 'r', "[aBCD|e] + fG");
    DK_CARRY(&f, 'A', 'B', dk_past(&f, 'A', 'B', true), 'r', "[BaCD|e] + fG");
    DK_CARRY(&f, 'A', 'D', dk_past(&f, 'A', 'D', true), 'r', "[BCDa|e] + fG");
    DK_CARRY(&f, 'D', 'B', dk_past(&f, 'D', 'B', true), 'r', "[dBCA|e] + fG");
    DK_CARRY(&f, 'F', 'G', dk_past(&f, 'F', 'G', true), 'r', "[dBCA|e] + Gf");

    /* Pinned ones are in front, and stay there. */
    dk_just(&f, "A'B'cD", 'C');
    DK_CARRY(&f, 'C', 'A', dk_past(&f, 'C', 'A', true), 'r', "A'B'cD");
    DK_CARRY(&f, 'D', 'A', dk_past(&f, 'D', 'A', true), 'r', "A'B'dC");
    DK_CARRY(&f, 'A', 'C', dk_past(&f, 'A', 'C', true), 'r', "B'a'DC");

    /* It holds on to the bar for a little, and then there are the marks: of its own group. */
    dk_just(&f, "aBC", 'A');
    at = dk_take(&f, 'B');
    tab = dk_tab(&f, 'B');
    dk_to(&f, DK_MAIN, dk_desk(&f, 'B', lnv_vec2(at.x, tab.y + tab.h + 6.0f)));
    LNV_CHECK_EQ_INT(dk_drag(&f), 'r');
    dk_to(&f, DK_MAIN, dk_desk(&f, 'B', lnv_vec2(at.x + 300.0f, tab.y + tab.h + 100.0f)));
    LNV_CHECK(dk_drag(&f) != 'r');
    dk_to(&f, DK_MAIN, dk_desk(&f, 'B', lnv_vec2(at.x, tab.y + tab.h + 6.0f)));
    LNV_CHECK(dk_drag(&f) != 'r');
    dk_drop(&f, DK_MAIN, dk_desk(&f, 'B', dk_mid(dk_page(&f, 'B'))));
    DK_IS(&f, "AbC");
    LNV_CHECK_EQ_U64(f.layouts, 0u);
    dk_done(&f);
}

static LnvVec2 dk_mark(DkUi *f, char panel, LnvDockDropZone zone)
{
    LnvVec2 at = dk_mid(dk_page(f, panel));
    if (zone == LNV_DOCK_DROP_LEFT) at.x -= 36.0f;
    if (zone == LNV_DOCK_DROP_RIGHT) at.x += 36.0f;
    if (zone == LNV_DOCK_DROP_TOP) at.y -= 36.0f;
    if (zone == LNV_DOCK_DROP_BOTTOM) at.y += 36.0f;
    return at;
}

static void test_drag_to_a_group(void)
{
    static const char *const to[5] = {"[a|Cb]", "[a|[b|c]]", "[a|[c|b]]", "[a|[b/c]]", "[a|[c/b]]"};
    static const char *const from_alone[5] = {"Ba", "[a|b]", "[b|a]", "[a/b]", "[b/a]"};
    LnvDockDropZone zone;
    LnvRect page;
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    for (zone = LNV_DOCK_DROP_CENTER; zone <= LNV_DOCK_DROP_BOTTOM; ++zone) {
        dk_just(&f, "[aB|c]", 'A');
        DK_CARRY(&f, 'B', 'C', dk_mark(&f, 'C', zone), 'd', to[zone]);

        /* The group that it was alone in goes, and the others get that place. */
        dk_just(&f, "[a|b]", 'A');
        DK_CARRY(&f, 'A', 'B', dk_mark(&f, 'B', zone), zone == LNV_DOCK_DROP_LEFT ? '=' : 'd', from_alone[zone]);
    }
    dk_just(&f, "[a|[b/[c|d]]]", 'A');
    DK_CARRY(&f, 'C', 'B', dk_mark(&f, 'B', LNV_DOCK_DROP_RIGHT), 'd', "[a|[[b|c]/d]]");
    dk_just(&f, "[[aB|c]/d]", 'A');
    DK_CARRY(&f, 'D', 'C', dk_mark(&f, 'C', LNV_DOCK_DROP_TOP), 'd', "[aB|[d/c]]");

    /* Beside the marks: in the outer quarter to that side, else in the group. */
    dk_just(&f, "[aB|c]", 'A');
    page = dk_page(&f, 'C');
    DK_CARRY(&f, 'B', 'C', lnv_vec2(page.x + page.w * 0.5f, page.y + page.h * 0.8f), 'd', "[a|[c/b]]");
    dk_just(&f, "[aB|c]", 'A');
    DK_CARRY(&f, 'B', 'C', lnv_vec2(page.x + page.w * 0.35f, page.y + page.h * 0.35f), 'd', "[a|Cb]");

    /* Too low for the marks: only the place counts. */
    dk_just(&f, "[a/[b/[c/d]]]", 'A');
    page = dk_page(&f, 'D');
    DK_CARRY(&f, 'A', 'D', lnv_vec2(page.x + page.w * 0.5f + 36.0f, page.y + page.h * 0.5f), 'd', "[b/[c/Da]]");

    /* On the tabs of another group: last there. */
    dk_just(&f, "[aB|Cd]", 'A');
    DK_CARRY(&f, 'B', 'C', dk_mid(dk_tab(&f, 'C')), 'd', "[a|CDb]");

    /* Its own group can be split, if there is another tab. */
    dk_just(&f, "aB", 'A');
    DK_CARRY(&f, 'B', 'A', dk_mark(&f, 'A', LNV_DOCK_DROP_LEFT), 'd', "[b|a]");
    dk_done(&f);
}

static LnvVec2 dk_edge(LnvDockDropZone zone, bool mark)
{
    const float in = mark ? 24.0f : 12.0f;
    switch (zone) {
    case LNV_DOCK_DROP_LEFT: return lnv_vec2(in, mark ? DK_H * 0.5f : 200.0f);
    case LNV_DOCK_DROP_RIGHT: return lnv_vec2(DK_W - in, mark ? DK_H * 0.5f : 200.0f);
    case LNV_DOCK_DROP_TOP: return lnv_vec2(mark ? DK_W * 0.5f : 120.0f, 28.0f + in);
    default: return lnv_vec2(mark ? DK_W * 0.5f : 120.0f, DK_H - in);
    }
}

/* Beside everything that the window has. */
static void test_drag_to_an_edge(void)
{
    static const char *const to[5] = {"", "[c|[aB|d]]", "[[aB|d]|c]", "[c/[aB|d]]", "[[aB|d]/c]"};
    LnvDockDropZone zone;
    uint32_t mark;
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    for (zone = LNV_DOCK_DROP_LEFT; zone <= LNV_DOCK_DROP_BOTTOM; ++zone) {
        for (mark = 0u; mark < 2u; ++mark) {
            LnvRect shown;
            dk_just(&f, "[aB|cD]", 'A');
            DK_CARRY(&f, 'C', 'A', dk_edge(zone, mark != 0u), 'd', to[zone]);
            shown = dk_page(&f, 'C');
            LNV_CHECK(zone <= LNV_DOCK_DROP_RIGHT ? fabsf(shown.w - 199.0f) < 1.5f : fabsf(shown.h + 28.0f - 149.0f) < 1.5f); /* a quarter */
        }
    }
    /* One group has no edges of its own: that is the same as beside the group. */
    dk_just(&f, "aB", 'A');
    DK_CARRY(&f, 'B', 'A', lnv_vec2(12.0f, 200.0f), 'd', "[b|a]");
    LNV_CHECK(fabsf(dk_page(&f, 'B').w - 398.0f) < 1.5f);
    dk_done(&f);
}

/* Where it is already; the ratio of the splitter does not count. */
static void test_drag_to_where_it_is(void)
{
    DkUi f;
    LnvRect page;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aB|[c/d]] + e", 'A');
    page = dk_page(&f, 'A');
    DK_CARRY(&f, 'A', 'A', dk_mid(page), '=', "[aB|[c/d]] + e");
    DK_CARRY(&f, 'C', 'C', dk_mid(dk_page(&f, 'C')), '=', "[aB|[c/d]] + e");
    DK_CARRY(&f, 'C', 'C', lnv_vec2(dk_page(&f, 'C').x + 20.0f, dk_mid(dk_page(&f, 'C')).y), '=', "[aB|[c/d]] + e");
    DK_CARRY(&f, 'C', 'D', dk_mark(&f, 'D', LNV_DOCK_DROP_TOP), '=', "[aB|[c/d]] + e");
    DK_CARRY(&f, 'D', 'C', dk_mark(&f, 'C', LNV_DOCK_DROP_BOTTOM), '=', "[aB|[c/d]] + e");
    DK_CARRY(&f, 'E', 'E', dk_mid(dk_page(&f, 'E')), '=', "[aB|[c/d]] + e");
    DK_CARRY(&f, 'E', 'E', lnv_vec2(150.0f, 900.0f), '=', "[aB|[c/d]] + e");   /* it has a window for itself already */
    dk_just(&f, "[a|[b/c]]", 'A');
    DK_CARRY(&f, 'A', 'A', dk_edge(LNV_DOCK_DROP_LEFT, false), '=', "[a|[b/c]]");
    DK_CARRY(&f, 'A', 'A', dk_edge(LNV_DOCK_DROP_TOP, false), 'd', "[a/[b/c]]");
    dk_just(&f, "[a|[b/c]]", 'A');                                              /* above its neighbour, not above everything */
    DK_CARRY(&f, 'B', 'A', dk_edge(LNV_DOCK_DROP_TOP, false), 'd', "[b/[a|c]]");
    dk_just(&f, "a", 'A');
    DK_CARRY(&f, 'A', 'A', lnv_vec2(20.0f, 300.0f), '=', "a");
    dk_done(&f);
}

static void test_drag_out(void)
{
    DkUi f;
    DkWindow *w;
    LnvRect page, tab;
    LNV_REQUIRE(dk_init(&f));

    /* As large as it was, and with the pointer at the same place of its tab. */
    dk_just(&f, "[aB|c]", 'A');
    page = dk_page(&f, 'A');
    tab = dk_tab(&f, 'B');
    DK_CARRY(&f, 'B', 'A', lnv_vec2(900.0f, 50.0f), 'f', "[a|c] + b");
    w = dk_where(&f, 'B');
    LNV_REQUIRE(w != NULL);
    LNV_CHECK(fabsf(w->rect.w - dk_page(&f, 'A').w) < 0.01f && fabsf(w->rect.h - DK_H) < 0.01f);
    LNV_CHECK(fabsf(1000.0f - w->rect.x - 10.0f * dk_tab(&f, 'B').w / tab.w) < 0.01f && w->rect.y == 150.0f - 12.0f); /* it is wider now */
    LNV_CHECK(page.w == w->rect.w && f.said[0] == '\0');

    /* From one window that floats, so that there are two. */
    dk_just(&f, "a + bC", 'A');
    DK_CARRY(&f, 'C', 'B', lnv_vec2(400.0f, 300.0f), 'f', "a + b + c");

    /* Not if the application does not want that: for one panel, for none, or if the host cannot. */
    dk_just(&f, "[aB|c]", 'A');
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.dock, LNV_PROP_ALLOW_FLOATING, false));
    DK_CARRY(&f, 'B', 'A', lnv_vec2(900.0f, 50.0f), '!', "[Ab|c]");
    LNV_CHECK(strcmp(f.said, "Cannot drop here") == 0);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.dock, LNV_PROP_ALLOW_FLOATING, true));
    f.no_windows = true;
    (void)dk_take(&f, 'B');
    dk_to(&f, DK_MAIN, lnv_vec2(1000.0f, 150.0f));
    dk_drop(&f, DK_MAIN, lnv_vec2(1000.0f, 150.0f));
    DK_IS(&f, "[Ab|c]");
    LNV_CHECK(strcmp(f.said, "Cannot drop here") == 0 && f.layouts == 0u);
    f.no_windows = false;

    /* Nobody knows where the windows are: out is out of the one that it comes from. */
    f.blind = true;
    dk_just(&f, "[aB|c] + d", 'A');
    DK_CARRY(&f, 'B', 'A', lnv_vec2(1000.0f, 50.0f), 'f', "[a|c] + d + b");
    DK_CARRY(&f, 'A', 'C', dk_mark(&f, 'C', LNV_DOCK_DROP_CENTER), 'd', "Ca + d + b");
    dk_done(&f);
}

/* A panel that must not float does not go into a window that does. */
static void test_drag_what_does_not_float(void)
{
    LnvDockPanelDesc d = lnv_dock_panel_desc_default();
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    d.panel_id = "A";
    d.content = f.panel[0];
    d.floatable = false;
    LNV_CHECK_OK(lnv_dock_space_add_panel(f.ui, f.dock, &d, NULL, LNV_DOCK_DROP_CENTER, 0.5f));
    dk_just(&f, "aB + c", 'A');
    DK_CARRY(&f, 'A', 'B', lnv_vec2(300.0f, 800.0f), '!', "aB + c");
    DK_CARRY(&f, 'A', 'C', dk_mid(dk_page(&f, 'C')), '!', "aB + c");
    DK_CARRY(&f, 'A', 'B', dk_past(&f, 'A', 'B', true), 'r', "Ba + c");
    dk_done(&f);
}

static void test_drag_back(void)
{
    LnvDockDropZone zone;
    DkUi f;
    DkWindow *w;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[a|b] + cD + e", 'A');
    DK_CARRY(&f, 'D', 'B', dk_mark(&f, 'B', LNV_DOCK_DROP_CENTER), 'd', "[a|Bd] + c + e");
    DK_CARRY(&f, 'C', 'A', dk_mark(&f, 'A', LNV_DOCK_DROP_BOTTOM), 'd', "[[a/c]|Bd] + e"); /* the last one: its window goes */
    LNV_CHECK_EQ_U64(f.windows, 1u);
    DK_CARRY(&f, 'D', 'E', dk_mark(&f, 'E', LNV_DOCK_DROP_CENTER), 'd', "[[a/c]|b] + Ed");
    LNV_CHECK_EQ_U64(lnv_ui_active_viewport(f.ui), dk_view(&f, 'D'));
    DK_CARRY(&f, 'E', 'A', dk_edge(LNV_DOCK_DROP_LEFT, true), 'd', "[e|[[a/c]|b]] + d");

    /* From one window to another, and all the others at once into a third one. */
    dk_just(&f, "a + b + cD", 'A');
    DK_CARRY(&f, 'B', 'D', dk_mark(&f, 'C', LNV_DOCK_DROP_CENTER), 'd', "a + CDb");
    /* Nothing is in the main window: it takes the whole of it. */
    dk_just(&f, "- + aB", 'A');
    DK_CARRY(&f, 'B', 'C', lnv_vec2(30.0f, 500.0f), 'd', "b + a");
    DK_CARRY(&f, 'B', 'A', dk_mid(dk_page(&f, 'A')), 'd', "- + Ab");

    /* A window that floats lies over the main one, and the one that was used last over the others. */
    for (zone = 0u; zone < 2u; ++zone) {
        dk_just(&f, "aB + c + d", 'A');
        dk_window(&f, 'C')->rect = lnv_rect(200.0f, 200.0f, 300.0f, 200.0f);
        dk_window(&f, 'D')->rect = lnv_rect(200.0f, 200.0f, 300.0f, 200.0f);
        dk_frame(&f, 16);
        LNV_CHECK_OK(lnv_dock_space_activate_panel(f.ui, f.dock, zone == 0u ? "C" : "D"));
        DK_CARRY(&f, 'B', 'C', dk_mid(dk_page(&f, 'C')), 'd', zone == 0u ? "a + Cb + d" : "a + c + Db");
    }

    /* A window that is minimized is nowhere. */
    dk_just(&f, "aB + c", 'A');
    w = dk_where(&f, 'C');
    LNV_REQUIRE(w != NULL);
    w->minimized = true;
    (void)dk_take(&f, 'B');
    dk_to(&f, DK_MAIN, dk_desk(&f, 'C', dk_mid(dk_page(&f, 'C'))));
    LNV_CHECK_EQ_INT(dk_drag(&f), 'f');
    dk_key(&f, DK_MAIN, LNV_KEY_ESCAPE, 0u);
    dk_done(&f);
}

static bool dk_covered(void *user, LnvViewportId viewport, LnvVec2 at, bool *out_ours)
{
    LNV_UNUSED(user);
    LNV_UNUSED(viewport);
    *out_ours = at.x < 400.0f;
    return at.y > 300.0f;
}

/* With drag and drop turned on the host may know what is in front of the window. */
static void test_drag_and_what_is_in_front(void)
{
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
    lnv_uidrag_set_covered_for_app_(f.ui, dk_covered);
    dk_just(&f, "aB + c", 'A');
    dk_window(&f, 'C')->rect = lnv_rect(100.0f, 400.0f, 700.0f, 300.0f); /* and something else is in front of both on the right */
    dk_frame(&f, 16);
    DK_CARRY(&f, 'B', 'A', lnv_vec2(500.0f, 500.0f), 'f', "a + c + b");
    dk_just(&f, "aB + c", 'A');
    dk_window(&f, 'C')->rect = lnv_rect(100.0f, 400.0f, 300.0f, 200.0f);
    dk_frame(&f, 16);
    DK_CARRY(&f, 'B', 'A', lnv_vec2(150.0f, 420.0f), 'd', "a + Cb");
    DK_CARRY(&f, 'B', 'A', lnv_vec2(500.0f, 200.0f), 'd', "Ab + c");
    dk_done(&f);
}

static void dk_over(DkUi *f, LnvVec2 at)
{
    (void)dk_take(f, 'B');
    dk_to(f, dk_view(f, 'B'), at);
}

static void dk_hook_remove(DkUi *f)
{
    LNV_CHECK_OK(lnv_dock_space_remove_panel(f->ui, f->dock, "B"));
    f->panel[1].id = f->field[1].id = 0u;
}

/* Whatever ends it: nothing has changed that did not change by itself, and the rest of the press does nothing. */
static void test_drag_ends_early(void)
{
    static const char *const what[] = {"escape",  "the window is left", "the button is up", "the panel goes", "load",   "another panel goes",
                                       "disable", "the dock goes",      "no longer there",  "the window goes", "it floats meanwhile", "cancel"};
    size_t i;
    for (i = 0u; i < sizeof(what) / sizeof(what[0]); ++i) {
        const LnvVec2 at = lnv_vec2(700.0f, 300.0f);
        char before[DK_TEXT], now[DK_TEXT];
        const char *want = before;
        bool on = true;             /* it still is, afterwards */
        LnvViewportId from;
        LnvStrBuf json;
        LnvEvent ev;
        DkUi f;
        LNV_REQUIRE(dk_init(&f));
        lnv_strbuf_init(&json, lnv_default_allocator());
        dk_just(&f, i == 9u ? "[a|d] + Bc" : "[aBe|d] + c", 'A');
        LNV_CHECK_OK(lnv_dock_space_save_layout(f.ui, f.dock, &json));
        dk_over(&f, at);
        from = dk_view(&f, 'B');
        LNV_CHECK_EQ_INT(dk_drag(&f), 'd');
        (void)dk_layout(&f, before);
        f.layouts = f.actives = 0u;
        memset(&ev, 0, sizeof(ev));
        ev.timestamp_ns = f.now;
        switch (i) {
        case 0u: dk_key(&f, DK_MAIN, LNV_KEY_ESCAPE, 0u); on = false; break;
        case 1u:
            ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
            LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, from, &ev));
            on = false;
            break;
        case 2u: dk_pointer(&f, from, LNV_EVENT_POINTER_MOVE, 600.0f, 200.0f, LNV_BUTTON_NONE); on = false; break;
        case 3u: dk_hook_remove(&f); want = "[Ae|d] + c"; on = false; break;
        case 4u: LNV_CHECK_OK(lnv_dock_space_load_layout(f.ui, f.dock, lnv_strbuf_cstr(&json), json.len)); want = "[aBE|d] + c"; on = false; break;
        case 5u:
            LNV_CHECK_OK(lnv_dock_space_remove_panel(f.ui, f.dock, "D"));    /* that of the marks, in fact */
            f.panel['D' - 'A'].id = f.field['D' - 'A'].id = 0u;
            want = "AbE + c";
            break;
        case 6u: LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.dock, LNV_PROP_ENABLED, false)); on = false; break;
        case 7u: lnv_node_destroy(f.ui, f.dock); on = false; break;
        case 8u: LNV_CHECK_OK(lnv_node_detach(f.ui, f.dock)); on = false; break;
        case 9u: dk_close(&f, from); want = NULL; on = false; break;
        case 10u:
            LNV_CHECK_OK(lnv_dock_space_float_panel(f.ui, f.dock, "B", lnv_rect(1400.0f, 100.0f, 300.0f, 200.0f)));
            want = "[Ae|d] + c + b";
            on = false;
            break;
        default:
            ev.type = LNV_EVENT_POINTER_CANCEL;
            ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
            ev.u.pointer.pointer_id = 1u;
            LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, from, &ev));
            on = false;
            break;
        }
        f.layouts = 0u;
        if (i != 7u) {
            dk_frame(&f, 16);
            dk_frame(&f, 16);
            if ((dk_drag(&f) != '\0') != on) lnv_test_failf(__FILE__, __LINE__, "%s: '%c'", what[i], dk_drag(&f));
            if (!on && i != 8u && strcmp(f.said, "Drag cancelled") != 0) lnv_test_failf(__FILE__, __LINE__, "%s: \"%s\" was said", what[i], f.said);
        }
        if (on) {
            dk_key(&f, DK_MAIN, LNV_KEY_ESCAPE, 0u);
            LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
        }
        if (i != 9u && i != 2u) {
            dk_pointer(&f, from, LNV_EVENT_POINTER_MOVE, 30.0f, 300.0f, LNV_BUTTON_LEFT);
            dk_pointer(&f, from, LNV_EVENT_POINTER_UP, 30.0f, 300.0f, LNV_BUTTON_LEFT);
        }
        dk_frame(&f, 16);
        if (want != NULL && i != 7u && i != 8u) {
            if (strcmp(dk_layout(&f, now), want) != 0) lnv_test_failf(__FILE__, __LINE__, "%s: %s has become %s, not %s", what[i], before, now, want);
        }
        if (f.layouts != 0u) lnv_test_failf(__FILE__, __LINE__, "%s: onLayoutChange", what[i]);

        /* And the next one is like any other. */
        if (i == 0u || i == 1u || i == 2u || i == 11u) {
            (void)dk_take(&f, 'E');
            dk_to(&f, DK_MAIN, dk_desk(&f, 'D', dk_mid(dk_page(&f, 'D'))));
            dk_drop(&f, DK_MAIN, dk_desk(&f, 'D', dk_mid(dk_page(&f, 'D'))));
            DK_IS(&f, "[Ab|De] + c");
        }
        if (i == 7u) memset(f.panel, 0, sizeof(f.panel));
        if (i == 8u) lnv_node_destroy(f.ui, f.dock);
        if (i == 8u) memset(f.panel, 0, sizeof(f.panel));
        lnv_strbuf_destroy(&json);
        dk_done(&f);
        if (lnv_test_current_failed()) return;
    }
}

static void dk_count(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ++*(uint32_t *)user;
}

/* Escape is still down when the drag has ended: that is not one for the application, which might close something. */
static void test_drag_and_a_long_escape(void)
{
    uint32_t heard = 0u;
    LnvEvent ev;
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aB|d] + c", 'A');
    LNV_CHECK_OK(lnv_node_on(f.ui, lnv_ui_root(f.ui), LNV_UI_EVENT_KEY_DOWN, 0u, dk_count, &heard, NULL));
    dk_over(&f, lnv_vec2(700.0f, 300.0f));
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f.now;
    ev.u.key.key = LNV_KEY_ESCAPE;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, DK_MAIN, &ev));
    dk_frame(&f, 16);
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    ev.u.key.repeat = true;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, DK_MAIN, &ev));
    dk_frame(&f, 16);
    LNV_CHECK_EQ_U64(heard, 0u);
    ev.type = LNV_EVENT_KEY_UP;
    ev.u.key.repeat = false;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f.ui, DK_MAIN, &ev));
    dk_key(&f, DK_MAIN, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_U64(heard, 1u);
    dk_done(&f);
}

/* The interface goes while a tab is dragged. */
static void test_drag_and_the_end(void)
{
    uint32_t on;
    DkUi f;
    for (on = 0u; on < 2u; ++on) {
        LNV_REQUIRE(dk_init(&f));
        if (on != 0u) LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
        dk_just(&f, "[aB|d] + c", 'A');
        dk_over(&f, lnv_vec2(700.0f, 300.0f));
        dk_done(&f);
    }
}

/* A handler does something while the panel is let go. */
static void test_drag_and_the_handlers(void)
{
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aB|d] + c", 'A');
    dk_over(&f, dk_desk(&f, 'D', dk_mid(dk_page(&f, 'D'))));
    f.on_layout = dk_hook_remove;
    dk_drop(&f, DK_MAIN, dk_desk(&f, 'D', dk_mid(dk_page(&f, 'D'))));
    DK_IS(&f, "[a|d] + c");
    dk_done(&f);
}

static void dk_touch(DkUi *f, LnvViewportId viewport, LnvEventType type, LnvVec2 at)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = 7u;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.pressure = 0.5f;
    ev.u.pointer.x = at.x;
    ev.u.pointer.y = at.y;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f->ui, viewport, &ev));
}

static void test_drag_with_a_finger(void)
{
    DkUi f;
    LnvVec2 at;
    uint32_t i;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aB|d] + c", 'A');
    at = dk_mid(dk_tab(&f, 'B'));

    /* It moves at once: nothing. */
    dk_touch(&f, DK_MAIN, LNV_EVENT_POINTER_DOWN, at);
    dk_frame(&f, 16);
    dk_touch(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, lnv_vec2(at.x, at.y + 60.0f));
    dk_frame(&f, 16);
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    dk_touch(&f, DK_MAIN, LNV_EVENT_POINTER_UP, lnv_vec2(at.x, at.y + 60.0f));
    dk_frame(&f, 16);
    DK_IS(&f, "[Ab|d] + c");

    /* It has rested. */
    dk_touch(&f, DK_MAIN, LNV_EVENT_POINTER_DOWN, at);
    for (i = 0u; i < 50u; ++i) dk_frame(&f, 16);
    LNV_CHECK_EQ_INT(dk_drag(&f), 'r');
    at = dk_mid(dk_page(&f, 'D'));
    dk_touch(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, at);
    dk_frame(&f, 16);
    LNV_CHECK_EQ_INT(dk_drag(&f), 'd');
    dk_touch(&f, DK_MAIN, LNV_EVENT_POINTER_UP, at);
    dk_frame(&f, 16);
    DK_IS(&f, "[a|Db] + c");
    dk_done(&f);
}

/* From right to left: the first tab is at the right, and left is still left. */
static void test_drag_from_right_to_left(void)
{
    DkUi f;
    DkWindow *w;
    LnvRect a, b;
    LNV_REQUIRE(dk_init(&f));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, lnv_ui_root(f.ui), LNV_PROP_DIRECTION, 2u));
    f.mirrored = true;
    dk_just(&f, "[aBC|d]", 'A');
    a = dk_tab(&f, 'A');
    b = dk_tab(&f, 'B');
    LNV_CHECK(a.x > b.x);
    DK_CARRY(&f, 'A', 'B', dk_past(&f, 'A', 'B', true), 'r', "[BaC|d]");
    DK_CARRY(&f, 'C', 'B', dk_past(&f, 'C', 'B', true), 'r', "[cBA|d]");
    DK_CARRY(&f, 'C', 'D', dk_mark(&f, 'D', LNV_DOCK_DROP_LEFT), 'd', "[bA|[c|d]]");
    LNV_CHECK(dk_page(&f, 'C').x < dk_page(&f, 'D').x);
    DK_CARRY(&f, 'C', 'B', dk_edge(LNV_DOCK_DROP_RIGHT, true), 'd', "[[bA|d]|c]");
    LNV_CHECK(dk_page(&f, 'C').x > dk_page(&f, 'D').x);

    /* Its tab in the new window is at the right edge, and the pointer on it. */
    DK_CARRY(&f, 'B', 'A', lnv_vec2(1000.0f, 50.0f), 'f', "[[a|d]|c] + b");
    w = dk_where(&f, 'B');
    LNV_REQUIRE(w != NULL);
    b = dk_tab(&f, 'B');
    LNV_CHECK(b.x + b.w > w->rect.w - 1.0f);
    LNV_CHECK(1100.0f - w->rect.x > b.x + b.w * 0.8f && 1100.0f - w->rect.x < b.x + b.w && fabsf(150.0f - w->rect.y - 12.0f) < 0.01f);
    dk_done(&f);
}

/* Said after it has been let go: the place among the tabs, and if it is a window of its own that says it. */
static void test_drag_for_a_reader(void)
{
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aBC|dE]", 'A');
    DK_CARRY(&f, 'B', 'D', dk_mid(dk_page(&f, 'D')), 'd', "[Ac|DEb]");
    LNV_CHECK(strcmp(f.said, "Moved to 3 of 3") == 0);
    DK_CARRY(&f, 'C', 'A', dk_past(&f, 'C', 'A', true), 'r', "[cA|DEb]");
    LNV_CHECK(strcmp(f.said, "Moved to 1 of 2") == 0);
    DK_CARRY(&f, 'C', 'A', dk_mid(dk_page(&f, 'C')), '=', "[cA|DEb]");
    LNV_CHECK(f.said[0] == '\0');
    dk_done(&f);
}

/* An application has things of its own to drag as well. */
static void test_drag_beside_the_engine(void)
{
    DkUi f;
    LNV_REQUIRE(dk_init(&f));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
    dk_just(&f, "[aB|d] + c", 'A');
    DK_CARRY(&f, 'B', 'D', dk_mid(dk_page(&f, 'D')), 'd', "[a|Db] + c");
    dk_over(&f, lnv_vec2(200.0f, 300.0f));
    LNV_CHECK(dk_drag(&f) != '\0');
    LNV_CHECK_EQ_INT(lnv_ui_enable_drag_drop(f.ui, NULL), LNV_ERR_ALREADY_EXISTS);
    dk_key(&f, DK_MAIN, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    dk_done(&f);

    /* It is turned on while a tab is dragged. */
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aB|d] + c", 'A');
    dk_over(&f, lnv_vec2(700.0f, 300.0f));
    LNV_CHECK_EQ_INT(dk_drag(&f), 'd');
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(f.ui, NULL));
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    dk_drop(&f, DK_MAIN, lnv_vec2(700.0f, 300.0f));
    DK_IS(&f, "[Ab|d] + c");
    DK_CARRY(&f, 'B', 'D', dk_mid(dk_page(&f, 'D')), 'd', "[a|Db] + c");
    dk_done(&f);
}

/* Other things in the same place: what is clicked is clicked, and what has a button of its own is not dragged. */
static void test_drag_starts_on_a_tab(void)
{
    DkUi f;
    LnvRect tab;
    LNV_REQUIRE(dk_init(&f));
    dk_just(&f, "[aB|d]", 'A');
    tab = dk_tab(&f, 'B');
    dk_click(&f, DK_MAIN, tab.x + 20.0f, 12.0f);
    DK_IS(&f, "[Ab|d]");
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_DOWN, tab.x + tab.w + 30.0f, 12.0f, LNV_BUTTON_LEFT); /* the bar */
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, tab.x + tab.w + 90.0f, 12.0f, LNV_BUTTON_LEFT);
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_UP, tab.x + tab.w + 90.0f, 12.0f, LNV_BUTTON_LEFT);
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_DOWN, 300.0f, 300.0f, LNV_BUTTON_LEFT); /* a page */
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, 400.0f, 300.0f, LNV_BUTTON_LEFT);
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_UP, 400.0f, 300.0f, LNV_BUTTON_LEFT);
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_DOWN, tab.x + 20.0f, 12.0f, LNV_BUTTON_RIGHT);
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, tab.x + 60.0f, 12.0f, LNV_BUTTON_RIGHT);
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_UP, tab.x + 60.0f, 12.0f, LNV_BUTTON_RIGHT);
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, tab.x + tab.w - 12.0f, DK_BAR * 0.5f, LNV_BUTTON_NONE);     /* the cross in the tab */
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_DOWN, tab.x + tab.w - 12.0f, DK_BAR * 0.5f, LNV_BUTTON_LEFT);
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, 300.0f, 300.0f, LNV_BUTTON_LEFT);
    LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
    dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_UP, 300.0f, 300.0f, LNV_BUTTON_LEFT);
    dk_frame(&f, 16);
    DK_IS(&f, "[Ab|d]");
    dk_done(&f);
}

/* Any panel to any place: what is shown is what comes of it. */
static void test_drag_at_random(void)
{
    static const char *const from[] = {"[aB|[cD/E]] + [f/gH]", "aBCDE + f + gHI", "[[a|b]/[c|[d/eF]]] + [g|h]", "- + [aB|c] + [d/e]", "[[[a|b]|[c|d]]/e]"};
    uint32_t round, step, i;
    DkUi f;
    for (round = 0u; round < 25u; ++round) {
        LNV_REQUIRE(dk_init(&f));
        g_dk_seed = 500u + round;
        for (i = 0u; i < DK_PANELS; ++i) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.field[i], LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED)); /* it hangs out of a low page */
        dk_just(&f, from[round % 5u], 'A');
        for (step = 0u; step < 40u; ++step) {
            const char panel = (char)('A' + dk_rand(&g_dk_seed) % DK_PANELS), in = (char)('A' + dk_rand(&g_dk_seed) % DK_PANELS);
            char before[DK_TEXT], now[DK_TEXT];
            LnvViewportId from_window;
            LnvRect shown, page, tab;
            LnvVec2 desk, size;
            char drop;
            DkWindow *w;
            if (!dk_has(&f, (uint32_t)(panel - 'A')) || !dk_has(&f, (uint32_t)(in - 'A')) || dk_tab(&f, panel).w < 60.0f) continue; /* or the button */
            (void)dk_take(&f, panel);
            from_window = dk_view(&f, panel);
            (void)dk_layout(&f, before);
            w = dk_where(&f, in);
            size = w != NULL ? lnv_vec2(w->rect.w, w->rect.h) : lnv_vec2(DK_W, DK_H);
            desk = dk_desk(&f, in, lnv_vec2(size.x * (float)(dk_rand(&g_dk_seed) % 1100u) / 1000.0f, size.y * (float)(dk_rand(&g_dk_seed) % 1100u) / 1000.0f));
            dk_to(&f, from_window, desk);
            drop = lnv_wds_drag_for_test_(f.ui, f.dock, &shown);
            dk_drop(&f, from_window, desk);
            dk_frame(&f, 16);
            (void)dk_layout(&f, now);
            page = dk_page(&f, panel);
            tab = dk_tab(&f, panel);
            if (((drop == '=' || drop == '!') && strcmp(before, now) != 0) || ((drop == 'd' || drop == 'f') && strcmp(before, now) == 0) ||
                f.layouts != (strcmp(before, now) != 0 ? 1u : 0u) || dk_active(&f) != panel ||
                (drop == 'd' && !dk_same_place(shown, page, tab))) {
                lnv_test_failf(__FILE__, __LINE__, "round %u, step %u: %c to (%.0f, %.0f) is '%c': %s, %s; shown %.1f %.1f %.1f %.1f, is %.1f %.1f %.1f %.1f",
                               (unsigned)round, (unsigned)step, panel, (double)desk.x, (double)desk.y, drop, before, now, (double)shown.x, (double)shown.y,
                               (double)shown.w, (double)shown.h, (double)page.x, (double)page.y, (double)page.w, (double)page.h);
            }
            if (lnv_test_current_failed()) break;
        }
        dk_done(&f);
        if (lnv_test_current_failed()) return;
    }
}

static void test_drag_out_of_memory(void)
{
    uint32_t what;
    for (what = 0u; what < 3u; ++what) {
        int64_t after;
        for (after = 0; after < 300; ++after) {
            char before[DK_TEXT], now[DK_TEXT];
            LnvVec2 at;
            LnvRect tab;
            bool done;
            DkUi f;
            LNV_REQUIRE(dk_init(&f));
            dk_just(&f, "[AbC|d] + e", 'B');
            (void)dk_layout(&f, before);
            tab = dk_tab(&f, 'B');
            at = what == 0u ? lnv_vec2(700.0f, 300.0f) : what == 1u ? lnv_vec2(300.0f, 800.0f) : dk_past(&f, 'B', 'C', true);
            f.tight = true;
            lnv_tracking_allocator_fail_after(&f.tracker, after);
            dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_DOWN, tab.x + 10.0f, 12.0f, LNV_BUTTON_LEFT);
            dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_MOVE, at.x, at.y, LNV_BUTTON_LEFT);
            dk_frame(&f, 16);
            dk_pointer(&f, DK_MAIN, LNV_EVENT_POINTER_UP, at.x, at.y, LNV_BUTTON_LEFT);
            dk_frame(&f, 16);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            f.tight = false;
            if (dk_drag(&f) != '\0') dk_drop(&f, DK_MAIN, dk_desk(&f, 'A', at));       /* there was no memory to say that */
            (void)dk_layout(&f, now);
            done = strcmp(now, what == 0u ? "[Ac|Db] + e" : what == 1u ? "[Ac|d] + e + b" : "[ACb|d] + e") == 0;
            if (!done && strcmp(before, now) != 0) lnv_test_failf(__FILE__, __LINE__, "%u, after %d: %s has become %s", (unsigned)what, (int)after, before, now);
            LNV_CHECK_EQ_INT(dk_drag(&f), '\0');
            dk_frame(&f, 16);
            dk_done(&f);
            if (done || lnv_test_current_failed()) break;
        }
        if (after == 300) lnv_test_failf(__FILE__, __LINE__, "%u is never done", (unsigned)what);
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
    { "ui.dock.drag_along_the_bar", test_drag_along_the_bar },
    { "ui.dock.drag_to_a_group", test_drag_to_a_group },
    { "ui.dock.drag_to_an_edge", test_drag_to_an_edge },
    { "ui.dock.drag_to_where_it_is", test_drag_to_where_it_is },
    { "ui.dock.drag_out", test_drag_out },
    { "ui.dock.drag_what_does_not_float", test_drag_what_does_not_float },
    { "ui.dock.drag_back", test_drag_back },
    { "ui.dock.drag_and_what_is_in_front", test_drag_and_what_is_in_front },
    { "ui.dock.drag_ends_early", test_drag_ends_early },
    { "ui.dock.drag_and_a_long_escape", test_drag_and_a_long_escape },
    { "ui.dock.drag_and_the_end", test_drag_and_the_end },
    { "ui.dock.drag_and_the_handlers", test_drag_and_the_handlers },
    { "ui.dock.drag_with_a_finger", test_drag_with_a_finger },
    { "ui.dock.drag_from_right_to_left", test_drag_from_right_to_left },
    { "ui.dock.drag_for_a_reader", test_drag_for_a_reader },
    { "ui.dock.drag_beside_the_engine", test_drag_beside_the_engine },
    { "ui.dock.drag_starts_on_a_tab", test_drag_starts_on_a_tab },
    { "ui.dock.drag_at_random", test_drag_at_random },
    { "ui.dock.drag_out_of_memory", test_drag_out_of_memory },
};
LNV_TEST_SUITE_COUNT(ui_dock);
