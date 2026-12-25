/*
 * Lunivect UI tests - pages of a TabView that change place: by the application, and by the user
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "lnv_test.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ==== Fixture ================================================================================= */

/* A page is a letter, which is its title. The TabView is at (0, 0) and 300 by 200, and a tab is 64 wide. */
#define TB_PAGES 26u
#define TB_TAB 64.0f
#define TB_BAR 32.0f

typedef struct TbUi TbUi;
typedef void (*TbHook)(TbUi *f);

enum { TB_IN_CHANGE = 0, TB_IN_SET, TB_IN_PREPARE, TB_IN_OVER, TB_IN_DROP, TB_IN_FINISH, TB_IN_CLOSE, TB_INS };

struct TbUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t now;
    LnvModel model;                     /* of selectedIndex, when it is bound */
    LnvModelChangedFn changed;
    void *changed_user;
    int32_t value;
    bool refuses;                       /* what is written stays as it was */
    uint32_t sets;
    LnvNode board;
    LnvNode tabs;
    LnvNode page[TB_PAGES];
    LnvNode scroll[TB_PAGES];
    LnvNode field[TB_PAGES];
    LnvLogSink sink;
    uint32_t errors, warnings;
    char said[128];
    uint32_t drops;
    bool moves;                         /* onDrop moves the page */
    LnvDragAction answer;               /* 0xFF: does not answer */
    char log[2048];
    size_t len;
    TbHook hook[TB_INS];
};

static void tb_log(TbUi *f, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
static void tb_log(TbUi *f, const char *fmt, ...)
{
    va_list args;
    int n;
    if (f->len >= sizeof(f->log) - 1u) return;
    if (f->len > 0u) f->log[f->len++] = ' ';
    va_start(args, fmt);
    n = vsnprintf(f->log + f->len, sizeof(f->log) - f->len, fmt, args);
    va_end(args);
    if (n > 0) f->len += (size_t)n < sizeof(f->log) - f->len ? (size_t)n : sizeof(f->log) - f->len - 1u;
}

static void tb_expect_at(TbUi *f, int line, const char *want)
{
    f->log[f->len] = '\0';
    if (strcmp(f->log, want) != 0) lnv_test_failf(__FILE__, line, "heard:\n    %s\n  wanted:\n    %s", f->log, want);
    f->len = 0u;
    f->log[0] = '\0';
}
#define TB_EXPECT(f, want) tb_expect_at((f), __LINE__, (want))

static char tb_letter(const TbUi *f, LnvNode page)
{
    uint32_t i;
    for (i = 0u; i < TB_PAGES; ++i) {
        if (page.id != 0u && f->page[i].id == page.id) return (char)('A' + i);
    }
    return '?';
}

/* The pages from first to last. The one that selectedIndex means is a small letter. */
static const char *tb_order(TbUi *f, char out[TB_PAGES + 2u])
{
    const int32_t selected = lnv_node_get_int(f->ui, f->tabs, LNV_PROP_SELECTED_INDEX);
    LnvNode page = lnv_node_first_child(f->ui, f->tabs);
    uint32_t i = 0u;
    for (; page.id != 0u && i < TB_PAGES; page = lnv_node_next_sibling(f->ui, page)) {
        char c = tb_letter(f, page);
        out[i] = (int32_t)i == selected && c != '?' ? (char)(c - 'A' + 'a') : c;
        i++;
    }
    out[i] = '\0';
    return out;
}

static void tb_is_at(TbUi *f, int line, const char *want)
{
    char got[TB_PAGES + 2u];
    if (strcmp(tb_order(f, got), want) != 0) lnv_test_failf(__FILE__, line, "the pages are %s, not %s", got, want);
}
#define TB_IS(f, want) tb_is_at((f), __LINE__, (want))

static void tb_hook(TbUi *f, uint32_t where)
{
    TbHook hook = f->hook[where];
    f->hook[where] = NULL; /* once */
    if (hook != NULL) hook(f);
}

/* The page that is on the screen; '?': none. */
static char tb_seen(const TbUi *f)
{
    LnvNode at = lnv_ui_hit_test(f->ui, lnv_vec2(150.0f, 150.0f));
    while (at.id != 0u && tb_letter(f, at) == '?') at = lnv_node_parent(f->ui, at);
    return tb_letter(f, at);
}

static void tb_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TbUi *f = (TbUi *)user;
    char order[TB_PAGES + 2u];
    switch (ev->type) {
    case LNV_UI_EVENT_TAB_CHANGE: {
        const LnvTabChangeEventArgs *a = (const LnvTabChangeEventArgs *)ev->args;
        const int32_t selected = lnv_node_get_int(ui, f->tabs, LNV_PROP_SELECTED_INDEX);
        if (ev->target.id != f->tabs.id) break;
        LNV_CHECK(a->new_index == selected || selected == 99); /* 99: the last one */
        tb_log(f, "%d>%d %s", (int)a->old_index, (int)a->new_index, tb_order(f, order));
        tb_hook(f, TB_IN_CHANGE);
        break;
    }
    case LNV_UI_EVENT_FOCUS_LOST: tb_log(f, "lost"); break;
    case LNV_UI_EVENT_FOCUS_GAINED: tb_log(f, "gained"); break;
    case LNV_UI_EVENT_POPUP_CLOSED: tb_log(f, "closed"); break;
    default: break;
    }
}

static void tb_heard(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    TbUi *f = (TbUi *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION) (void)snprintf(f->said, sizeof(f->said), "%s", events[i].announcement);
    }
}

static void tb_logged(void *user, const LnvLogRecord *record)
{
    TbUi *f = (TbUi *)user;
    if (record->level >= LNV_LOG_ERROR) f->errors++;
    if (record->level == LNV_LOG_WARN && strstr(record->message, "canReorder") != NULL) f->warnings++;
}

static void tb_step(TbUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now += ms * 1000000LL;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static LnvNode tb_child(TbUi *f, LnvNode parent, LnvWidgetClassId widget, float w, float h)
{
    LnvNode n = { 0u };
    LNV_CHECK_OK(lnv_node_create(f->ui, widget, &n));
    if (parent.id != 0u) LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    return n;
}

/* A page that is not in the TabView yet: a text field in something that scrolls. */
static LnvNode tb_make_page(TbUi *f, char letter)
{
    const uint32_t i = (uint32_t)(letter - 'A');
    const char title[2] = { letter, 0 };
    LnvNode none = { 0u }, column;
    f->page[i] = tb_child(f, none, LNV_WIDGET_PANEL, 300.0f, 168.0f);
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->page[i], LNV_PROP_TAB_VIEW_TITLE, title));
    f->scroll[i] = tb_child(f, f->page[i], LNV_WIDGET_SCROLL_VIEW, 300.0f, 168.0f);
    column = tb_child(f, f->scroll[i], LNV_WIDGET_COLUMN, 280.0f, 600.0f);
    f->field[i] = tb_child(f, column, LNV_WIDGET_TEXT_FIELD, 200.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_on(f->ui, f->field[i], LNV_UI_EVENT_FOCUS_LOST, 0u, tb_handler, f, NULL));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->field[i], LNV_UI_EVENT_FOCUS_GAINED, 0u, tb_handler, f, NULL));
    return f->page[i];
}

/* `pages`: from first to last; the small letter is the one in view. */
static bool tb_open(TbUi *f, const char *pages, bool enable)
{
    LnvContextDesc desc = lnv_context_desc_default();
    int32_t selected = 0, i;
    memset(f, 0, sizeof(*f));
    f->moves = true;
    f->answer = 0xFFu;
    f->sink.size = (uint32_t)sizeof(f->sink);
    f->sink.write = tb_logged;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    lnv_tracking_allocator_init(&f->tracker, NULL);
    desc.log = &f->sink;
    desc.allocator = &f->tracker.iface;
    desc.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_CHECK_OK(lnv_context_create(&desc, &f->ctx));
    if (f->ctx == NULL) return false;
    LNV_CHECK_OK(lnv_ui_create(f->ctx, NULL, &f->ui));
    if (f->ui == NULL) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    if (enable) LNV_CHECK_OK(lnv_ui_enable_drag_drop(f->ui, NULL));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, tb_heard, f));
    f->board = tb_child(f, lnv_ui_root(f->ui), LNV_WIDGET_ABSOLUTE, 400.0f, 300.0f);
    f->tabs = tb_child(f, f->board, LNV_WIDGET_TAB_VIEW, 300.0f, 200.0f);
    for (i = 0; pages[i] != '\0'; ++i) {
        const bool in_view = pages[i] >= 'a';
        if (in_view) selected = i;
        LNV_CHECK_OK(lnv_node_append(f->ui, f->tabs, tb_make_page(f, in_view ? (char)(pages[i] - 'a' + 'A') : pages[i])));
    }
    LNV_CHECK_OK(lnv_node_set_int(f->ui, f->tabs, LNV_PROP_SELECTED_INDEX, selected));
    LNV_CHECK_OK(lnv_node_on(f->ui, f->tabs, LNV_UI_EVENT_TAB_CHANGE, 0u, tb_handler, f, NULL));
    tb_step(f, 16);
    tb_step(f, 16);
    f->len = 0u;
    return true;
}

static void tb_close(TbUi *f)
{
    LnvAllocStats stats;
    memset(f->hook, 0, sizeof(f->hook));
    lnv_ui_destroy(f->ui);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &stats);
    LNV_CHECK_EQ_U64(stats.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

/* `before` 0: to the end. */
static void tb_move(TbUi *f, char page, char before)
{
    LnvNode at = { 0u };
    if (before != 0) at = f->page[before - 'A'];
    LNV_CHECK_OK(lnv_node_insert_before(f->ui, f->tabs, f->page[page - 'A'], at));
}

/* ==== The application moves a page ============================================================ */

/* The page in view stays in view with all that it has, and selectedIndex goes with it. */
static void test_tabs_page_in_view_stays(void)
{
    static const struct {
        const char *pages;
        char page, before; /* 0: to the end */
        const char *want, *heard;
    } cases[] = {
        { "AbC", 'B', 'A', "bAC", "1>0 bAC" },          { "AbC", 'B', 0, "ACb", "1>2 ACb" },
        { "AbCDE", 'B', 'E', "ACDbE", "1>3 ACDbE" },    { "AbC", 'A', 0, "bCA", "1>0 bCA" },
        { "AbC", 'C', 'A', "CAb", "1>2 CAb" },          { "AbCD", 'D', 'C', "AbDC", "" },
        { "ABcD", 'B', 'A', "BAcD", "" },               { "AbC", 'B', 'C', "AbC", "" },
        { "ABc", 'C', 0, "ABc", "" },                   { "AbC", 'A', 'B', "AbC", "" },
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        TbUi f;
        LnvNode popup = { 0u }, field, page;
        LnvPopupDesc pd = lnv_popup_desc_default();
        LnvValue half;
        LnvAnim anim;
        float top;
        char seen;
        if (!tb_open(&f, cases[i].pages, false)) return;
        seen = tb_seen(&f);
        page = f.page[seen - 'A'];
        field = f.field[seen - 'A'];
        LNV_CHECK_OK(lnv_node_focus(f.ui, field, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, f.scroll[seen - 'A'], lnv_vec2(0.0f, 40.0f), false));
        popup = tb_child(&f, popup, LNV_WIDGET_PANEL, 40.0f, 10.0f);
        LNV_CHECK_OK(lnv_node_on(f.ui, popup, LNV_UI_EVENT_POPUP_CLOSED, 0u, tb_handler, &f, NULL));
        pd.content = popup;
        pd.anchor = field;
        LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
        memset(&half, 0, sizeof(half));
        half.type = LNV_VALUE_FLOAT;
        half.u.f = 0.5f;
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, page, LNV_PROP_OPACITY, &half, 100000000LL, lnv_easing_preset(LNV_EASE_LINEAR), &anim));
        tb_step(&f, 50);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, page, LNV_PROP_OPACITY), 0.75f, 0.01f);
        top = lnv_node_window_bounds(f.ui, field).y;
        LNV_CHECK(top < 0.0f);
        LNV_CHECK((lnv_ui_get_node_(f.ui, popup)->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u);
        f.len = 0u;
        f.errors = 0u;
        tb_move(&f, cases[i].page, cases[i].before);
        TB_EXPECT(&f, cases[i].heard); /* once, and with everything in its place */
        TB_IS(&f, cases[i].want);
        tb_step(&f, 25);
        LNV_CHECK_EQ_INT(tb_seen(&f), seen);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, field.id);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, page, LNV_PROP_OPACITY), 0.625f, 0.01f);
        LNV_CHECK_NEAR(lnv_node_window_bounds(f.ui, field).y, top, 0.01f);
        LNV_CHECK((lnv_ui_get_node_(f.ui, popup)->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u);
        LNV_CHECK_EQ_U64(f.errors, 0u);
        TB_EXPECT(&f, "");
        lnv_ui_close_popup(f.ui, popup);
        lnv_node_destroy(f.ui, popup);
        tb_close(&f);
        if (lnv_test_current_failed()) {
            printf("case %u\n", (unsigned)i);
            return;
        }
    }
}

/* What selectedIndex says need not be the page in view: it can be a page that is disabled, or behind the last one. */
static void test_tabs_page_in_view_is_another_one(void)
{
    TbUi f;
    if (!tb_open(&f, "AbCD", false)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_DISABLED, true));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.tabs, LNV_PROP_WIDTH, lnv_length_dp(299.0f))); /* the TabView looks only then */
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
    f.len = 0u;
    tb_move(&f, 'B', 'A'); /* C stays where it is, but the page at 1 can be selected now */
    TB_EXPECT(&f, "");
    TB_IS(&f, "BAcD");
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 99));
    tb_step(&f, 16);
    f.len = 0u;
    LNV_CHECK_EQ_INT(tb_seen(&f), 'D');
    tb_move(&f, 'D', 'B');
    TB_EXPECT(&f, "3>0 dBAC");
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, -1)); /* none */
    tb_step(&f, 16);
    f.len = 0u;
    tb_move(&f, 'D', 0);
    TB_EXPECT(&f, "");
    TB_IS(&f, "BACD");
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX), -1);
    tb_close(&f);
}

/* ---- selectedIndex is bound */

static void tb_change(TbUi *f, int32_t value)
{
    f->value = value;
    if (f->changed != NULL) f->changed(f->changed_user, "page");
}

static LnvResult tb_get(LnvModel *m, const char *path, LnvValue *out)
{
    const TbUi *f = (const TbUi *)(void *)((char *)m - offsetof(TbUi, model));
    LNV_UNUSED(path);
    memset(out, 0, sizeof(*out));
    out->type = LNV_VALUE_INT32;
    out->u.i = f->value;
    return LNV_OK;
}

static LnvResult tb_set(LnvModel *m, const char *path, const LnvValue *value)
{
    TbUi *f = (TbUi *)(void *)((char *)m - offsetof(TbUi, model));
    char order[TB_PAGES + 2u];
    const int32_t was = f->value;
    f->sets++;
    f->value = value->u.i;
    tb_log(f, "set %d", (int)value->u.i);
    if (lnv_node_is_valid(f->ui, f->tabs)) { /* the pages are in their places already */
        LnvNode page = lnv_node_first_child(f->ui, f->tabs);
        uint32_t i;
        LNV_UNUSED(tb_order(f, order));
        for (i = 0u; page.id != 0u; ++i) page = lnv_node_next_sibling(f->ui, page);
        LNV_CHECK(value->u.i < (int32_t)i);
    }
    if (f->changed != NULL) f->changed(f->changed_user, path); /* what has just been written: the binding knows that */
    if (f->refuses) tb_change(f, was);
    tb_hook(f, TB_IN_SET);
    return LNV_OK;
}

static LnvResult tb_subscribe(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    TbUi *f = (TbUi *)(void *)((char *)m - offsetof(TbUi, model));
    LNV_UNUSED(path);
    f->changed = fn;
    f->changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void tb_unsubscribe(LnvModel *m, uint64_t token)
{
    TbUi *f = (TbUi *)(void *)((char *)m - offsetof(TbUi, model));
    LNV_UNUSED(token);
    f->changed = NULL;
}

static const LnvModelVtbl tb_vtbl = { (uint32_t)sizeof(LnvModelVtbl), tb_get, tb_set, tb_subscribe, tb_unsubscribe };

static void tb_bind(TbUi *f)
{
    LnvBindingDesc bd = lnv_binding_desc_default();
    f->model.vtbl = &tb_vtbl;
    f->value = lnv_node_get_int(f->ui, f->tabs, LNV_PROP_SELECTED_INDEX);
    bd.model = &f->model;
    bd.path = "page";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(f->ui, f->tabs, LNV_PROP_SELECTED_INDEX, &bd, NULL));
    tb_step(f, 16);
    f->len = 0u;
}

static void tb_do_go_to_last(TbUi *f) { tb_change(f, 2); }
static void tb_do_select_last(TbUi *f) { LNV_CHECK_OK(lnv_node_set_int(f->ui, f->tabs, LNV_PROP_SELECTED_INDEX, 2)); }
static void tb_do_destroy(TbUi *f) { lnv_node_destroy(f->ui, f->tabs); }
static void tb_do_destroy_b(TbUi *f) { lnv_node_destroy(f->ui, f->page[1]); }
static void tb_do_destroy_a(TbUi *f) { lnv_node_destroy(f->ui, f->page[0]); }
static void tb_do_move_b_to_the_end(TbUi *f) { tb_move(f, 'B', 0); }
static void tb_do_detach(TbUi *f) { LNV_CHECK_OK(lnv_node_detach(f->ui, f->tabs)); }

static void test_tabs_move_with_a_binding(void)
{
    TbUi f;
    if (!tb_open(&f, "AbC", false)) return;
    tb_bind(&f);
    tb_move(&f, 'B', 'A');
    TB_EXPECT(&f, "set 0 1>0 bAC");
    LNV_CHECK_EQ_INT(f.value, 0);
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'B');
    tb_move(&f, 'C', 'A'); /* nothing to say */
    TB_EXPECT(&f, "");
    TB_IS(&f, "bCA");
    f.hook[TB_IN_SET] = tb_do_select_last; /* what is written in there counts, and is told once */
    tb_move(&f, 'C', 'B');
    TB_EXPECT(&f, "set 1 set 2 0>2 CBa");
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'A');
    TB_EXPECT(&f, "");
    f.refuses = true; /* the model stays at 2, and a binding looks at the next frame: then it is another page */
    tb_move(&f, 'A', 'C');
    TB_EXPECT(&f, "set 0 2>0 aCB");
    tb_step(&f, 16);
    TB_EXPECT(&f, "0>2 ACb");
    LNV_CHECK_EQ_INT(tb_seen(&f), 'B');
    f.refuses = false;
    f.hook[TB_IN_SET] = tb_do_go_to_last;
    tb_move(&f, 'B', 'C');
    TB_EXPECT(&f, "set 1 2>1 AbC");
    tb_step(&f, 16);
    TB_EXPECT(&f, "1>2 ABc");
    LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
    tb_close(&f);
}

/* The model, or onTabChange, does something else with the pages. */
static void test_tabs_move_and_the_application(void)
{
    static const TbHook acts[] = { tb_do_destroy, tb_do_destroy_b, tb_do_destroy_a, tb_do_move_b_to_the_end, tb_do_detach };
    static const uint32_t wheres[] = { TB_IN_CHANGE, TB_IN_SET };
    size_t i, k;
    for (i = 0u; i < sizeof(acts) / sizeof(acts[0]); ++i) {
        for (k = 0u; k < 2u; ++k) {
            TbUi f;
            if (!tb_open(&f, "AbC", false)) return;
            tb_bind(&f);
            LNV_CHECK_OK(lnv_node_focus(f.ui, f.field[1], LNV_FOCUS_PROGRAM));
            f.hook[wheres[k]] = acts[i];
            tb_move(&f, 'B', 'A');
            LNV_CHECK(f.hook[wheres[k]] == NULL);
            tb_step(&f, 16);
            if (lnv_node_is_valid(f.ui, f.tabs)) {
                const int32_t selected = lnv_node_get_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX);
                LNV_CHECK_EQ_INT(selected, f.value);
                if (acts[i] == tb_do_move_b_to_the_end) TB_IS(&f, "ACb");
                if (acts[i] == tb_do_destroy_a) TB_IS(&f, "bC");
                if (acts[i] == tb_do_destroy_b) LNV_CHECK_EQ_INT(tb_seen(&f), 'A' + (selected == 0 ? 0 : 2));
            }
            tb_close(&f);
            if (lnv_test_current_failed()) {
                printf("act %u, where %u\n", (unsigned)i, (unsigned)k);
                return;
            }
        }
    }
}

/* Between pressing a close button and letting go, the pages move: the button that is under the pointer then is of another one. */
static void tb_pointer(TbUi *f, LnvEventType type, float x, float y);
static void tb_close_asked(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    tb_log((TbUi *)user, "close %c", tb_letter((const TbUi *)user, ((const LnvTabCloseEventArgs *)ev->args)->page));
}

static void test_tabs_move_under_the_close_button(void)
{
    TbUi f;
    if (!tb_open(&f, "aBC", false)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[0], LNV_PROP_TAB_VIEW_CLOSABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_CLOSABLE, true));
    LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, tb_close_asked, &f, NULL));
    tb_step(&f, 16);
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, TB_TAB - 14.0f, 16.0f);
    tb_pointer(&f, LNV_EVENT_POINTER_UP, TB_TAB - 14.0f, 16.0f);
    TB_EXPECT(&f, "close A");
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, TB_TAB - 14.0f, 16.0f);
    tb_move(&f, 'B', 'A');
    tb_step(&f, 16);
    f.len = 0u;
    tb_pointer(&f, LNV_EVENT_POINTER_UP, TB_TAB - 14.0f, 16.0f);
    TB_EXPECT(&f, "");
    tb_close(&f);
}

/* Other containers go on as before: focus stays, and nobody is told. */
static void test_tabs_other_containers_as_before(void)
{
    TbUi f;
    LnvNode row, kid[3], none = { 0u };
    uint32_t i;
    if (!tb_open(&f, "a", false)) return;
    row = tb_child(&f, f.board, LNV_WIDGET_ROW, 90.0f, 20.0f);
    for (i = 0u; i < 3u; ++i) kid[i] = tb_child(&f, row, LNV_WIDGET_TEXT_FIELD, 30.0f, 20.0f);
    LNV_CHECK_OK(lnv_node_on(f.ui, kid[1], LNV_UI_EVENT_FOCUS_LOST, 0u, tb_handler, &f, NULL));
    LNV_CHECK_OK(lnv_node_focus(f.ui, kid[1], LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, row, kid[1], kid[0]));
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, row, kid[0], none));
    TB_EXPECT(&f, "");
    LNV_CHECK_EQ_U64(lnv_node_first_child(f.ui, row).id, kid[1].id);
    LNV_CHECK_EQ_U64(lnv_node_last_child(f.ui, row).id, kid[0].id);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, kid[1].id);
    tb_close(&f);
}

/* ---- input */

static void tb_pointer(TbUi *f, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.clicks = 1u;
    (void)lnv_ui_push_event(f->ui, &ev);
    tb_step(f, 16);
}

LNV_TEST_SUITE(ui_reorder_tabs) = {
    { "ui.tabs.page_in_view_stays", test_tabs_page_in_view_stays },
    { "ui.tabs.page_in_view_is_another_one", test_tabs_page_in_view_is_another_one },
    { "ui.tabs.move_with_a_binding", test_tabs_move_with_a_binding },
    { "ui.tabs.move_and_the_application", test_tabs_move_and_the_application },
    { "ui.tabs.move_under_the_close_button", test_tabs_move_under_the_close_button },
    { "ui.tabs.other_containers_as_before", test_tabs_other_containers_as_before },
};
LNV_TEST_SUITE_COUNT(ui_reorder_tabs);
