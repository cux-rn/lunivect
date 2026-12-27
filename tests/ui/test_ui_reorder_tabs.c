/*
 * Lunivect UI tests - pages of a TabView that change place: by the application, and by the user
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "ui_derived.h"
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

enum { TB_IN_CHANGE = 0, TB_IN_SET, TB_IN_PREPARE, TB_IN_OVER, TB_IN_DROP, TB_IN_FINISH, TB_IN_CLOSE, TB_IN_LOST, TB_INS };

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
    LnvNode slot;                       /* another target, right of the TabView */
    char held;                          /* the page whose tab was pressed */
    LnvLogSink sink;
    uint32_t errors, warnings;
    char said[128];
    uint32_t drops;
    uint32_t keys;                      /* that have come as far as the board */
    uint32_t structures;                /* how often a reader has heard that the tabs are others now */
    bool moves;                         /* onDrop moves the page */
    bool no_memory;                     /* a frame may fail for that */
    LnvDragAction answer;               /* 0xFF: does not answer */
    LnvDropPlace place;                 /* of the last onDragOver or onDrop */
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

static void tb_said_at(TbUi *f, int line, const char *want)
{
    if (strcmp(f->said, want) != 0) lnv_test_failf(__FILE__, line, "said \"%s\", not \"%s\"", f->said, want);
    f->said[0] = '\0';
}
#define TB_SAID(f, want) tb_said_at((f), __LINE__, (want))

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

static uint32_t tb_enum(const TbUi *f, LnvPropId prop)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, f->tabs, prop, &v));
    return v.u.bits;
}

/* A point that is in the page, wherever the bar is. */
static LnvVec2 tb_middle(const TbUi *f)
{
    const uint32_t bar = tb_enum(f, LNV_PROP_TAB_PLACEMENT);
    const bool rtl = tb_enum(f, LNV_PROP_DIRECTION) == 2u;
    if (bar < 2u) return lnv_vec2(150.0f, 100.0f);
    return lnv_vec2((bar == 2u) != rtl ? 250.0f : 50.0f, 100.0f);
}

/* The page that is on the screen; '?': none. */
static char tb_seen(const TbUi *f)
{
    LnvNode at = lnv_ui_hit_test(f->ui, lnv_node_window_bounds(f->ui, f->tabs).w > 0.0f ? tb_middle(f) : lnv_vec2(-1.0f, -1.0f));
    while (at.id != 0u && tb_letter(f, at) == '?') at = lnv_node_parent(f->ui, at);
    return tb_letter(f, at);
}

static LnvNode tb_child_at(const TbUi *f, uint32_t index)
{
    LnvNode page = lnv_node_first_child(f->ui, f->tabs);
    while (page.id != 0u && index-- > 0u) page = lnv_node_next_sibling(f->ui, page);
    return page;
}

static uint32_t tb_count(const TbUi *f)
{
    uint32_t count = 0u;
    while (tb_child_at(f, count).id != 0u) count++;
    return count;
}

/* "2<C A": the tab A in front of C, which is the third. "all": the control. What every handler can rely on is checked as well. */
static void tb_log_place(TbUi *f, const char *what, LnvNode target, const LnvDragItems *items, const LnvDropPlace *place)
{
    const char *who = target.id == f->tabs.id ? "" : "slot ";
    char tab[2] = { 0, 0 };
    if (items->list.id == f->tabs.id && items->count > 0u) {
        LNV_CHECK(items->ui == f->ui && items->ids == NULL && items->count == 1u && items->range_count == 1u && items->ranges[0].count == 1u);
        tab[0] = tb_letter(f, tb_child_at(f, items->ranges[0].first));
        if (f->held != 0) LNV_CHECK_EQ_INT(tab[0], f->held); /* whatever has moved meanwhile */
    }
    if (place == NULL) {
        tb_log(f, "%s(%s%s)", what, who, tab);
        return;
    }
    f->place = *place;
    LNV_CHECK(place->key == 0u && place->parent == 0u && place->where != LNV_DROP_ON);
    if (place->where == LNV_DROP_CONTROL) {
        LNV_CHECK_EQ_U64(place->index, 0u);
        tb_log(f, "%s(%sall%s%s)", what, who, tab[0] != 0 ? " " : "", tab);
    } else {
        LnvNode before = tb_child_at(f, place->index);
        LNV_CHECK(target.id == f->tabs.id && place->index <= tb_count(f));
        if (before.id != 0u) tb_log(f, "%s(%u<%c %s)", what, (unsigned)place->index, tb_letter(f, before), tab);
        else tb_log(f, "%s(%u %s)", what, (unsigned)place->index, tab);
    }
}

static void tb_drag_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TbUi *f = (TbUi *)user;
    switch (ev->type) {
    case LNV_UI_EVENT_DRAG_PREPARE:
        tb_log_place(f, "prepare", ev->current, ((const LnvDragPrepareEventArgs *)ev->args)->items, NULL);
        tb_hook(f, TB_IN_PREPARE);
        break;
    case LNV_UI_EVENT_DRAG_OVER: {
        const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
        tb_log_place(f, "over", ev->current, a->items, &a->place);
        if (f->answer != 0xFFu) (void)lnv_ui_drop_accept(ui, f->answer & a->allowed, NULL);
        tb_hook(f, TB_IN_OVER);
        break;
    }
    case LNV_UI_EVENT_DRAG_LEAVE: tb_log(f, "leave(%s)", ev->current.id == f->tabs.id ? "" : "slot "); break;
    case LNV_UI_EVENT_DROP: {
        const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
        const bool here = ev->current.id == f->tabs.id && a->items->list.id == f->tabs.id && a->place.where == LNV_DROP_BEFORE;
        f->drops++;
        tb_log_place(f, "drop", ev->current, a->items, &a->place);
        if (f->moves && here) {
            LNV_CHECK_OK(lnv_node_insert_before(ui, f->tabs, tb_child_at(f, a->items->ranges[0].first), tb_child_at(f, a->place.index)));
        }
        tb_hook(f, TB_IN_DROP);
        break;
    }
    case LNV_UI_EVENT_DRAG_FINISH: {
        const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
        tb_log(f, "finish(%s%s%s%s)", a->action == LNV_DRAG_ACTION_MOVE ? "move" : a->action == LNV_DRAG_ACTION_COPY ? "copy" : "none",
               a->remove_source ? " remove" : "", a->cancelled ? " cancelled" : "", a->outside ? " outside" : "");
        tb_hook(f, TB_IN_FINISH);
        break;
    }
    default: break;
    }
}

static void tb_listen(TbUi *f, LnvNode node)
{
    static const LnvUiEventType types[] = { LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_OVER, LNV_UI_EVENT_DRAG_LEAVE, LNV_UI_EVENT_DROP,
                                            LNV_UI_EVENT_DRAG_FINISH };
    size_t i;
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) {
        LNV_CHECK_OK(lnv_node_on(f->ui, node, types[i], 0u, tb_drag_handler, f, NULL));
    }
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
        LNV_CHECK(a->new_index == selected || selected == 99 || /* 99: the last one */
                  lnv_node_get_bool(ui, tb_child_at(f, (uint32_t)selected), LNV_PROP_TAB_VIEW_DISABLED)); /* then it is another one */
        tb_log(f, "%d>%d %s", (int)a->old_index, (int)a->new_index, tb_order(f, order));
        tb_hook(f, TB_IN_CHANGE);
        break;
    }
    case LNV_UI_EVENT_FOCUS_LOST:
        tb_log(f, "lost");
        tb_hook(f, TB_IN_LOST);
        break;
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
        if (events[i].kind == LNV_SEM_EVENT_STRUCTURE_CHANGED && events[i].id.node.id == f->tabs.id) f->structures++;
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
    LnvResult r;
    f->now += ms * 1000000LL;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    r = lnv_ui_update(f->ui);
    LNV_CHECK(r == LNV_OK || (f->no_memory && r == LNV_ERR_OUT_OF_MEMORY));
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
    f->page[i] = tb_child(f, none, LNV_WIDGET_PANEL, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->page[i], LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->page[i], LNV_PROP_HEIGHT, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->page[i], LNV_PROP_TAB_VIEW_TITLE, title));
    f->scroll[i] = tb_child(f, f->page[i], LNV_WIDGET_SCROLL_VIEW, 150.0f, 160.0f);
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
    LnvValue none;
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
    memset(&none, 0, sizeof(none));
    none.type = LNV_VALUE_THICKNESS;
    LNV_CHECK_OK(lnv_node_set(f->ui, f->tabs, LNV_PROP_BORDER_THICKNESS, &none));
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
        f.structures = 0u;
        tb_move(&f, cases[i].page, cases[i].before);
        TB_EXPECT(&f, cases[i].heard); /* once, and with everything in its place */
        TB_IS(&f, cases[i].want);
        tb_step(&f, 25);
        LNV_CHECK((f.structures > 0u) == (strcmp(cases[i].want, cases[i].pages) != 0));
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
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 1)); /* A can be: "BaCD" */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[0], LNV_PROP_TAB_VIEW_DISABLED, true));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.tabs, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
    f.len = 0u;
    tb_move(&f, 'C', 'A'); /* to the number that selectedIndex has had all the time */
    TB_EXPECT(&f, "2>1 BcAD");
    LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
    tb_move(&f, 'C', 0);
    TB_EXPECT(&f, "1>3 BADc");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[0], LNV_PROP_TAB_VIEW_DISABLED, false));
    tb_move(&f, 'C', 'D');
    f.len = 0u;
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

/* selectedIndex can mean a page that is disabled, and another one is in view. */
static void tb_key(TbUi *f, LnvKey key, LnvKeyMods mods);
static void test_tabs_move_and_a_disabled_page(void)
{
    TbUi f;
    if (!tb_open(&f, "aBCD", false)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_DISABLED, true));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 1));
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.tabs, LNV_FOCUS_PROGRAM));
    f.len = 0u;
    tb_move(&f, 'A', 0); /* C is number 1 now, and that is what the property says already */
    TB_EXPECT(&f, "2>1 BcDA");
    tb_key(&f, LNV_KEY_RIGHT, 0u);
    TB_EXPECT(&f, "1>2 BCdA");
    tb_close(&f);
}

static void tb_do_b_to_the_front(TbUi *f)
{
    LNV_CHECK_OK(lnv_node_insert_before(f->ui, f->tabs, f->page[1], tb_child_at(f, 0u)));
}

/* While C comes into view, the field in A hears that it has lost the focus, and the application moves a page. */
static void test_tabs_move_while_another_page_comes(void)
{
    TbUi f;
    if (!tb_open(&f, "aCB", false)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui, f.field[0], LNV_FOCUS_PROGRAM));
    f.len = 0u;
    f.hook[TB_IN_LOST] = tb_do_b_to_the_front;
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 1));
    LNV_CHECK(f.hook[TB_IN_LOST] == NULL);
    TB_IS(&f, "BAc");
    tb_step(&f, 16);
    TB_IS(&f, "BAc");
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

static void tb_finger(TbUi *f, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = 7u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.clicks = 1u;
    (void)lnv_ui_push_event(f->ui, &ev);
    tb_step(f, 16);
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
    /* A press that was cancelled is over: a finger that is lifted there closes nothing. */
    tb_finger(&f, LNV_EVENT_POINTER_DOWN, 1.5f * TB_TAB, 16.0f);
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, TB_TAB - 14.0f, 16.0f);
    tb_pointer(&f, LNV_EVENT_POINTER_CANCEL, TB_TAB - 14.0f, 16.0f);
    f.len = 0u;
    tb_finger(&f, LNV_EVENT_POINTER_UP, TB_TAB - 14.0f, 16.0f);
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

static void tb_count_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    tb_log((TbUi *)user, "changed");
}

/* Nobody has seen a page yet: the numbers are what the application has said. */
static void test_tabs_move_before_the_first_layout(void)
{
    TbUi f;
    LnvNode tabs, page[3];
    uint32_t i;
    if (!tb_open(&f, "a", false)) return;
    tabs = tb_child(&f, f.board, LNV_WIDGET_TAB_VIEW, 200.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_on(f.ui, tabs, LNV_UI_EVENT_TAB_CHANGE, 0u, tb_count_change, &f, NULL));
    for (i = 0u; i < 3u; ++i) page[i] = tb_child(&f, tabs, LNV_WIDGET_PANEL, 50.0f, 50.0f);
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, tabs, page[2], page[0]));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX), 0);
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX), 0);
    TB_EXPECT(&f, "");
    /* Now one has been seen. */
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, tabs, page[0], page[2]));
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX), 1);
    TB_EXPECT(&f, "changed");
    tb_close(&f);
}

/* Another page comes into view, and the field in the old one loses the focus: what the application does to the pages then counts. */
static void tb_do_destroy_c(TbUi *f) { lnv_node_destroy(f->ui, f->page[2]); }
static void tb_do_select_first(TbUi *f) { LNV_CHECK_OK(lnv_node_set_int(f->ui, f->tabs, LNV_PROP_SELECTED_INDEX, 0)); }

static void test_tabs_pages_change_with_the_focus(void)
{
    static const struct { TbHook act; const char *want, *order; } cases[] = {
        { tb_do_destroy_c, "2>1 Ab", "Ab" }, { tb_do_select_first, "2>0 aBC", "aBC" }, { tb_do_destroy, "", NULL }, { tb_do_detach, "0>2 ABc", "ABc" },
    };
    size_t i;
    int way;
    for (way = 0; way < 2; ++way) {
        for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            char want[64], order[TB_PAGES + 2u];
            TbUi f;
            if (!tb_open(&f, "aBC", false)) return;
            LNV_CHECK_OK(lnv_node_focus(f.ui, f.field[0], LNV_FOCUS_PROGRAM));
            f.len = 0u;
            f.hook[TB_IN_LOST] = cases[i].act;
            if (way == 0) (void)lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 2);
            else (void)lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.tabs, 3u), LNV_SEM_ACTION_SELECT, NULL);
            (void)snprintf(want, sizeof(want), "lost%s%s", cases[i].want[0] != '\0' ? " " : "", cases[i].want);
            TB_EXPECT(&f, want);
            if (cases[i].order != NULL && strcmp(tb_order(&f, order), cases[i].order) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "%s, not %s", order, cases[i].order);
            }
            LNV_CHECK_EQ_U64(f.errors, 0u);
            tb_close(&f);
        }
    }
}

/* ==== The user moves a tab ==================================================================== */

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

static void tb_key(TbUi *f, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->now;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    (void)lnv_ui_push_event(f->ui, &ev);
    ev.type = LNV_EVENT_KEY_UP;
    (void)lnv_ui_push_event(f->ui, &ev);
    tb_step(f, 16);
}

/* As tb_open, with drag and drop, canReorder, and something at (310, 0) that takes text. */
static bool tb_open_drag(TbUi *f, const char *pages)
{
    if (!tb_open(f, pages, true)) return false;
    LNV_CHECK_OK(lnv_node_set_bool(f->ui, f->tabs, LNV_PROP_CAN_REORDER, true));
    f->slot = tb_child(f, f->board, LNV_WIDGET_PANEL, 80.0f, 80.0f);
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->slot, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(310.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->slot, LNV_PROP_DROP_TYPES, "text/plain"));
    tb_listen(f, f->tabs);
    tb_listen(f, f->slot);
    tb_step(f, 16);
    f->len = 0u;
    return true;
}

static LnvRect tb_drawn(const TbUi *f, uint32_t index)
{
    LnvRect r = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    LNV_CHECK(lnv_wtab_drawn_rect_for_test_(f->ui, f->tabs, index, &r));
    return r;
}

/* Where the tabs are drawn, from the first page to the last. */
static void tb_drawn_at(const TbUi *f, int line, const float *want, uint32_t count, bool vertical)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        const LnvRect r = tb_drawn(f, i);
        const float got = vertical ? r.y : r.x;
        if (!(fabsf(got - want[i]) < 0.01f)) lnv_test_failf(__FILE__, line, "tab %u is drawn at %g, not %g", (unsigned)i, (double)got, (double)want[i]);
    }
}
#define TB_DRAWN(f, a, b, c) do { const float want_[3] = { (a), (b), (c) }; tb_drawn_at((f), __LINE__, want_, 3u, false); } while (0)

/* Press the tab `letter`, which is the `index`th of those that are 64 wide, 20 from its left edge, and go far enough. */
static void tb_lift(TbUi *f, char letter, uint32_t index)
{
    const float x = (float)index * TB_TAB + 20.0f;
    f->held = letter;
    tb_pointer(f, LNV_EVENT_POINTER_DOWN, x, 16.0f);
    tb_pointer(f, LNV_EVENT_POINTER_MOVE, x + 9.0f, 16.0f);
}
static void tb_to(TbUi *f, float x, float y) { tb_pointer(f, LNV_EVENT_POINTER_MOVE, x, y); }
static void tb_up(TbUi *f, float x, float y) { tb_pointer(f, LNV_EVENT_POINTER_UP, x, y); }
static bool tb_dragging(const TbUi *f) { return lnv_uidrag_get_(f->ui)->own != NULL; }

static void test_tabs_drag(void)
{
    TbUi f;
    if (!tb_open_drag(&f, "aBC")) return;
    tb_lift(&f, 'A', 0u);
    LNV_CHECK(tb_dragging(&f));
    TB_EXPECT(&f, "prepare(A) over(0<A A)");
    TB_DRAWN(&f, 9.0f, 64.0f, 128.0f);
    lnv_ui_get_node_(f.ui, f.tabs)->dirty = 0u; /* as if it had been drawn */
    tb_to(&f, 32.0f, 16.0f);
    LNV_CHECK((lnv_ui_get_node_(f.ui, f.tabs)->dirty & LNV_UI_DIRTY_RENDER) != 0u); /* it goes along with every move */
    f.len = 0u;
    tb_to(&f, 60.0f, 16.0f); /* the tab is at 40 now, which is nearer to 64 than to 0 */
    TB_EXPECT(&f, "over(2<C A)");
    TB_DRAWN(&f, 40.0f, 0.0f, 128.0f);
    tb_to(&f, 60.0f, 120.0f); /* the whole TabView counts, by where it is along the bar */
    TB_EXPECT(&f, "over(2<C A)");
    tb_up(&f, 60.0f, 120.0f);
    TB_EXPECT(&f, "drop(2<C A) 0>1 BaC finish(move)");
    TB_IS(&f, "BaC");
    TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
    TB_SAID(&f, "Moved to 2 of 3");
    LNV_CHECK(!tb_dragging(&f));
    /* To the end, and past it. */
    tb_lift(&f, 'B', 0u);
    f.len = 0u;
    tb_to(&f, 290.0f, 16.0f);
    TB_DRAWN(&f, 236.0f, 0.0f, 64.0f);
    TB_EXPECT(&f, "over(3 B)");
    tb_up(&f, 290.0f, 16.0f);
    TB_EXPECT(&f, "drop(3 B) 0>2 ACb finish(move)");
    TB_IS(&f, "ACb");
    /* Back to where it was: nobody hears of a drop. */
    tb_lift(&f, 'A', 0u);
    tb_to(&f, 100.0f, 16.0f);
    tb_to(&f, 22.0f, 16.0f);
    f.len = 0u;
    tb_up(&f, 22.0f, 16.0f);
    TB_EXPECT(&f, "leave() finish(none)");
    TB_IS(&f, "aCB");
    TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
    LNV_CHECK_EQ_U64(f.warnings, 0u);
    tb_close(&f);
}

static void test_tabs_leave_and_escape(void)
{
    TbUi f;
    if (!tb_open_drag(&f, "aBC")) return;
    tb_lift(&f, 'A', 0u);
    tb_to(&f, 90.0f, 16.0f);
    f.len = 0u;
    tb_to(&f, 350.0f, 16.0f); /* beside the TabView: the tab is in its place again */
    TB_EXPECT(&f, "leave()");
    TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
    tb_to(&f, 90.0f, 16.0f);
    TB_DRAWN(&f, 70.0f, 0.0f, 128.0f);
    tb_key(&f, LNV_KEY_ESCAPE, 0u);
    TB_EXPECT(&f, "over(2<C A) leave() finish(none cancelled)");
    TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
    TB_IS(&f, "aBC");
    tb_up(&f, 90.0f, 16.0f);
    tb_lift(&f, 'A', 0u);
    tb_to(&f, 350.0f, 200.0f);
    f.len = 0u;
    tb_up(&f, 350.0f, 200.0f);
    TB_EXPECT(&f, "finish(none)");
    /* Refused: the tab follows the pointer, and nobody makes room. */
    f.answer = LNV_DRAG_ACTION_NONE;
    tb_lift(&f, 'A', 0u);
    tb_to(&f, 90.0f, 16.0f);
    TB_DRAWN(&f, 70.0f, 64.0f, 128.0f);
    f.len = 0u;
    tb_up(&f, 90.0f, 16.0f);
    TB_EXPECT(&f, "leave() finish(none)");
    TB_IS(&f, "aBC");
    tb_close(&f);
}

/* Every place of the pointer, at every place of the bar: the gap that is nearest to the tab, and the others where they fit. */
static void test_tabs_nearest_gap(void)
{
    static const uint32_t placements[] = { 0u, 1u, 2u, 3u }; /* top, bottom, start, end */
    size_t p;
    uint32_t held, rtl, step;
    for (p = 0u; p < sizeof(placements) / sizeof(placements[0]); ++p) {
        for (rtl = 0u; rtl < 2u; ++rtl) {
            const bool vertical = placements[p] >= 2u;
            const float size = vertical ? TB_BAR : TB_TAB, length = vertical ? 200.0f : 300.0f;
            TbUi f;
            if (!tb_open_drag(&f, "aBCD")) return;
            if (rtl != 0u) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_DIRECTION, 2u));
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_PLACEMENT, placements[p]));
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_BAR_ALIGNMENT, placements[p] == 1u ? 1u : 0u)); /* also not at 0 */
            f.moves = false;
            tb_step(&f, 16);
            for (held = 0u; held < 4u; ++held) {
                LnvRect at[4], r;
                float low = 1.0e9f;
                uint32_t i;
                for (i = 0u; i < 4u; ++i) {
                    at[i] = tb_drawn(&f, i);
                    low = fminf(low, vertical ? at[i].y : at[i].x);
                }
                r = at[held];
                f.held = (char)('A' + held);
                tb_pointer(&f, LNV_EVENT_POINTER_DOWN, r.x + 11.0f, r.y + 7.0f);
                for (step = 0u; step <= 60u; ++step) {
                    const float to = (float)step * (length - 1.0f) / 60.0f, grab = vertical ? 7.0f : 11.0f;
                    const float start = fmaxf(0.0f, fminf(to - grab, length - size));
                    float best = 1.0e9f, taken = 0.0f;
                    uint32_t gap = 0u, k, before = 0u;
                    tb_to(&f, vertical ? r.x + 11.0f : to, vertical ? to : r.y + 7.0f);
                    if (!tb_dragging(&f)) continue; /* not far enough yet */
                    for (k = 0u; k < 4u; ++k) { /* from left to right, or from top to bottom: the gap at `k` begins at low + k * size */
                        const float off = fabsf(start - (low + (float)k * size));
                        if (off < best - 0.001f) {
                            best = off;
                            gap = k;
                        }
                        if (off < best + 0.002f && off > best - 0.002f && k != gap) taken = 1.0f; /* between two of them: either is right */
                    }
                    if (taken != 0.0f && best > size * 0.5f - 0.01f) continue;
                    if (rtl != 0u && !vertical) gap = 3u - gap; /* in the order of the pages */
                    LNV_CHECK_EQ_INT(f.place.where, LNV_DROP_BEFORE);
                    if (gap == held) LNV_CHECK(f.place.index == held || f.place.index == held + 1u);
                    else LNV_CHECK_EQ_U64(f.place.index, gap < held ? gap : gap + 1u);
                    for (k = 0u; k < 4u; ++k) { /* the others stand one after the other, with the gap between them */
                        const LnvRect now = tb_drawn(&f, k);
                        uint32_t slot;
                        if (k == held) {
                            LNV_CHECK_NEAR(vertical ? now.y : now.x, start, 0.01f);
                            continue;
                        }
                        slot = before < gap ? before : before + 1u;
                        before++;
                        if (rtl != 0u && !vertical) slot = 3u - slot;
                        LNV_CHECK_NEAR(vertical ? now.y : now.x, low + (float)slot * size, 0.01f);
                        LNV_CHECK_NEAR(vertical ? now.x : now.y, vertical ? r.x : r.y, 0.01f);
                    }
                    if (lnv_test_current_failed()) {
                        printf("placement %u, rtl %u, tab %u, at %g\n", (unsigned)p, (unsigned)rtl, (unsigned)held, (double)to);
                        return;
                    }
                }
                LNV_CHECK(tb_dragging(&f));
                tb_key(&f, LNV_KEY_ESCAPE, 0u);
                tb_up(&f, 0.0f, 0.0f);
            }
            tb_close(&f);
        }
    }
}

/* What is not a tab, or not one that can be taken. */
static void test_tabs_not_from_there(void)
{
    static const char *const many = "aBCDEFGHIJ"; /* with arrows at both ends */
    TbUi f;
    uint32_t i;
    float left;
    if (!tb_open_drag(&f, "aBC")) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_CLOSABLE, true));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[2], LNV_PROP_TAB_VIEW_DISABLED, true));
    LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, tb_close_asked, &f, NULL));
    tb_step(&f, 16);
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 114.0f, 16.0f); /* the button of B */
    tb_to(&f, 100.0f, 16.0f);
    LNV_CHECK(!tb_dragging(&f));
    tb_up(&f, 100.0f, 16.0f);
    TB_EXPECT(&f, "prepare()");
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 114.0f, 16.0f);
    tb_up(&f, 115.0f, 16.0f);
    TB_EXPECT(&f, "close B");
    tb_lift(&f, 0, 2u); /* disabled */
    LNV_CHECK(!tb_dragging(&f));
    tb_up(&f, 100.0f, 16.0f);
    f.len = 0u;
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 230.0f, 16.0f); /* the bar behind the last tab */
    tb_to(&f, 100.0f, 16.0f);
    LNV_CHECK(!tb_dragging(&f));
    tb_up(&f, 100.0f, 16.0f);
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 250.0f, 150.0f); /* the page */
    tb_to(&f, 100.0f, 150.0f);
    LNV_CHECK(!tb_dragging(&f));
    tb_up(&f, 100.0f, 150.0f);
    TB_EXPECT(&f, "prepare() prepare()");
    tb_lift(&f, 'B', 1u); /* beside its button */
    LNV_CHECK(tb_dragging(&f));
    tb_key(&f, LNV_KEY_ESCAPE, 0u);
    tb_up(&f, 100.0f, 16.0f);
    tb_close(&f);

    if (!tb_open_drag(&f, many)) return;
    for (i = 0u; i < 2u; ++i) {
        const float x = i == 0u ? 290.0f : 10.0f;
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, x, 16.0f);
        tb_to(&f, 150.0f, 16.0f);
        LNV_CHECK(!tb_dragging(&f));
        tb_up(&f, 150.0f, 16.0f);
        left = tb_drawn(&f, 0u).x;
        LNV_CHECK_NEAR(left, i == 0u ? 24.0f - 48.0f : 24.0f, 0.01f); /* it scrolls as ever */
    }
    tb_close(&f);
}

/* ---- the application starts it, with content */

static void tb_do_start(TbUi *f)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    desc.text = "x";
    LNV_CHECK_OK(lnv_ui_start_drag(f->ui, f->tabs, &desc));
}

static void test_tabs_with_content(void)
{
    TbUi f;
    const LnvUiDropAsk_ *e;
    if (!tb_open_drag(&f, "aBC")) return;
    f.hook[TB_IN_PREPARE] = tb_do_start;
    tb_lift(&f, 'A', 0u);
    LNV_CHECK(tb_dragging(&f));
    tb_to(&f, 90.0f, 16.0f); /* there is a picture of it, so that the tabs stay, and a line shows the gap */
    TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
    e = lnv_uidrag_ask_of_(lnv_uidrag_get_(f.ui), f.tabs);
    LNV_REQUIRE(e != NULL);
    LNV_CHECK_NEAR(e->mark.x, 128.0f, 0.01f);
    LNV_CHECK_NEAR(e->mark.w, 0.0f, 0.01f);
    LNV_CHECK_NEAR(e->mark.h, TB_BAR, 0.01f);
    LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->parts.count, 1u);
    LNV_CHECK_NEAR(lnv_uidrag_get_(f.ui)->parts_size.x, TB_TAB, 0.01f);
    f.len = 0u;
    tb_to(&f, 350.0f, 40.0f);
    tb_up(&f, 350.0f, 40.0f);
    TB_EXPECT(&f, "leave() over(slot all A) drop(slot all A) finish(move remove)");
    TB_IS(&f, "aBC");
    /* From the page: that is the whole TabView. */
    f.held = 0;
    f.hook[TB_IN_PREPARE] = tb_do_start;
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 250.0f, 150.0f);
    tb_to(&f, 350.0f, 40.0f);
    tb_up(&f, 350.0f, 40.0f);
    TB_EXPECT(&f, "prepare() over(slot all) drop(slot all) finish(move remove)");
    tb_close(&f);
}

/* The line for content is between two tabs, however the bar goes. */
static void test_tabs_line(void)
{
    static const struct { uint32_t placement, direction; } bars[] = { { 0u, 1u }, { 0u, 2u }, { 1u, 1u }, { 2u, 1u }, { 3u, 1u }, { 2u, 2u } };
    size_t i;
    for (i = 0u; i < sizeof(bars) / sizeof(bars[0]); ++i) {
        const bool vertical = bars[i].placement >= 2u, mirrored = !vertical && bars[i].direction == 2u;
        const LnvUiDropAsk_ *e;
        LnvRect a, c;
        TbUi f;
        if (!tb_open_drag(&f, "aBC")) return;
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_PLACEMENT, bars[i].placement));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_DIRECTION, bars[i].direction));
        tb_step(&f, 16);
        a = c = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK(lnv_wtab_drawn_rect_for_test_(f.ui, f.tabs, 0u, &a) && lnv_wtab_drawn_rect_for_test_(f.ui, f.tabs, 2u, &c));
        f.hook[TB_IN_PREPARE] = tb_do_start;
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, a.x + 0.5f * a.w, a.y + 0.5f * a.h);
        tb_to(&f, 0.5f * (a.x + c.x + a.w), 0.5f * (a.y + c.y + a.h) + 1.0f); /* the middle of B */
        e = tb_dragging(&f) ? lnv_uidrag_ask_of_(lnv_uidrag_get_(f.ui), f.tabs) : NULL;
        if (e == NULL) {
            lnv_test_failf(__FILE__, __LINE__, "bar %u is not dragged over: a %.0f %.0f %.0f %.0f", (unsigned)i, (double)a.x, (double)a.y, (double)a.w, (double)a.h);
            return;
        }
        LNV_CHECK_EQ_U64(e->place.index, 2u);
        if (vertical) {
            LNV_CHECK_NEAR(e->mark.x, c.x, 0.01f);
            LNV_CHECK_NEAR(e->mark.y, c.y, 0.01f);
            LNV_CHECK_NEAR(e->mark.w, c.w, 0.01f);
            LNV_CHECK_NEAR(e->mark.h, 0.0f, 0.01f);
        } else {
            LNV_CHECK_NEAR(e->mark.x, mirrored ? c.x + c.w : c.x, 0.01f);
            LNV_CHECK_NEAR(e->mark.y, c.y, 0.01f);
            LNV_CHECK_NEAR(e->mark.w, 0.0f, 0.01f);
            LNV_CHECK_NEAR(e->mark.h, c.h, 0.01f);
        }
        tb_close(&f);
    }
}

static void tb_start_text(TbUi *f)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    desc.text = "x";
    f->held = 0;
    tb_pointer(f, LNV_EVENT_POINTER_DOWN, 350.0f, 40.0f);
    LNV_CHECK_OK(lnv_ui_start_drag(f->ui, f->slot, &desc));
}

/* A drag that rests on another tab goes to its page, also if the TabView does not take it. */
static void test_tabs_spring(void)
{
    TbUi f;
    if (!tb_open_drag(&f, "aBC")) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[2], LNV_PROP_TAB_VIEW_DISABLED, true));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.page[1], LNV_PROP_DROP_TYPES, "text/plain"));
    tb_listen(&f, f.page[1]);
    tb_step(&f, 16);
    tb_start_text(&f);
    tb_to(&f, 90.0f, 16.0f);
    f.len = 0u;
    tb_step(&f, 600);
    TB_EXPECT(&f, "");
    tb_to(&f, 95.0f, 20.0f); /* the same tab */
    tb_step(&f, 60);
    TB_EXPECT(&f, "");
    tb_step(&f, 40);
    TB_EXPECT(&f, "0>1 AbC");
    LNV_CHECK_EQ_INT(tb_seen(&f), 'B');
    tb_step(&f, 2000);
    tb_to(&f, 20.0f, 16.0f); /* not long enough */
    tb_step(&f, 500);
    tb_to(&f, 150.0f, 16.0f); /* disabled */
    tb_step(&f, 2000);
    tb_to(&f, 250.0f, 16.0f); /* no tab */
    tb_step(&f, 2000);
    TB_EXPECT(&f, "");
    tb_to(&f, 150.0f, 150.0f); /* and in the page it is taken */
    tb_up(&f, 150.0f, 150.0f);
    TB_EXPECT(&f, "over(slot all) drop(slot all) finish(move remove)");
    TB_IS(&f, "AbC");
    /* Pages move while it rests: it is still the same one that opens. */
    tb_start_text(&f);
    tb_to(&f, 20.0f, 16.0f);
    tb_step(&f, 600);
    tb_move(&f, 'A', 'C');
    f.len = 0u;
    tb_step(&f, 16); /* now B is there, which is in view */
    tb_step(&f, 900);
    TB_EXPECT(&f, "");
    tb_to(&f, 90.0f, 16.0f);
    tb_step(&f, 800);
    TB_EXPECT(&f, "0>1 BaC");
    tb_key(&f, LNV_KEY_ESCAPE, 0u);
    tb_up(&f, 90.0f, 16.0f);
    /* A tab of its own does not go anywhere: it would be another page than the one that moves. */
    f.held = 0;
    tb_lift(&f, 'B', 0u);
    tb_step(&f, 16);
    f.len = 0u;
    tb_to(&f, 90.0f, 16.0f);
    tb_step(&f, 900);
    tb_step(&f, 900);
    TB_EXPECT(&f, "over(2<C B) over(2<C B)"); /* the second one: it rests */
    tb_close(&f);
}

static void tb_do_add(TbUi *f) /* in front of all others */
{
    const char letter = f->page[5].id == 0u ? 'F' : f->page[6].id == 0u ? 'G' : 0;
    if (letter != 0 && lnv_node_is_valid(f->ui, f->tabs)) {
        LNV_CHECK_OK(lnv_node_insert_before(f->ui, f->tabs, tb_make_page(f, letter), lnv_node_first_child(f->ui, f->tabs)));
    }
}

/* Text for the TabView itself is for the whole control, wherever it is. */
static void test_tabs_take_other_things(void)
{
    TbUi f;
    if (!tb_open_drag(&f, "aBC")) return;
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.tabs, LNV_PROP_DROP_TYPES, "text/plain"));
    tb_start_text(&f);
    f.len = 0u;
    tb_to(&f, 90.0f, 16.0f);
    TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
    tb_up(&f, 90.0f, 150.0f);
    TB_EXPECT(&f, "over(all) over(all) drop(all) finish(move remove)");
    TB_IS(&f, "aBC");
    /* It stays the control when a page comes in at the last moment. */
    tb_start_text(&f);
    tb_to(&f, 90.0f, 16.0f);
    f.len = 0u;
    f.hook[TB_IN_OVER] = tb_do_add;
    tb_up(&f, 90.0f, 150.0f);
    TB_EXPECT(&f, "over(all) 0>1 FaBC drop(all) finish(move remove)");
    tb_close(&f);
}

/* ---- many tabs */

#define TB_MANY "aBCDEFGHIJ" /* 640 wide, in 300 - 2 * 24 */

static void test_tabs_scroll_at_the_edges(void)
{
    static const uint32_t placements[] = { 0u, 2u };
    size_t p;
    uint32_t rtl;
    for (p = 0u; p < 2u; ++p) {
        for (rtl = 0u; rtl < 2u; ++rtl) {
            const bool vertical = placements[p] >= 2u, mirrored = rtl != 0u && !vertical;
            TbUi f;
            float was, now;
            int i;
            LnvRect r;
            if (!tb_open_drag(&f, TB_MANY)) return;
            if (rtl != 0u) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_DIRECTION, 2u));
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_PLACEMENT, placements[p]));
            tb_step(&f, 16);
            if (mirrored) { /* it begins at the left, where the last page is */
                LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 0));
                tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 290.0f, 16.0f);
                for (i = 0; i < 20; ++i) {
                    tb_up(&f, 290.0f, 16.0f);
                    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 290.0f, 16.0f);
                }
                tb_up(&f, 290.0f, 16.0f);
            }
            r = tb_drawn(&f, 0u);
            LNV_CHECK_NEAR(vertical ? r.y : r.x, mirrored ? 300.0f - 24.0f - TB_TAB : 24.0f, 0.01f);
            f.held = 'A';
            f.len = 0u;
            tb_pointer(&f, LNV_EVENT_POINTER_DOWN, r.x + 20.0f, r.y + 10.0f);
            tb_to(&f, vertical ? r.x + 20.0f : 150.0f, vertical ? 100.0f : r.y + 10.0f);
            LNV_CHECK(tb_dragging(&f));
            was = vertical ? tb_drawn(&f, 9u).y : tb_drawn(&f, 9u).x;
            tb_step(&f, 100);
            now = vertical ? tb_drawn(&f, 9u).y : tb_drawn(&f, 9u).x;
            LNV_CHECK_NEAR(now, was, 0.01f); /* not in the middle */
            tb_to(&f, vertical ? r.x + 20.0f : mirrored ? 26.0f : 274.0f, vertical ? 174.0f : r.y + 10.0f);
            for (i = 0; i < 200; ++i) {
                LnvRect up;
                tb_step(&f, 16);
                up = tb_drawn(&f, 0u); /* it stays under the pointer meanwhile */
                if (vertical) LNV_CHECK_NEAR(up.y, 164.0f > 200.0f - 24.0f - TB_BAR ? 200.0f - 24.0f - TB_BAR : 164.0f, 0.01f);
                else LNV_CHECK_NEAR(up.x, mirrored ? 24.0f : 276.0f - TB_TAB, 0.01f);
            }
            LNV_CHECK_EQ_U64(f.place.index, 10u);
            LNV_CHECK(!lnv_uidrag_get_(f.ui)->scrolling); /* there is no more, so no more frames for it */
            now = vertical ? tb_drawn(&f, 9u).y + TB_BAR : mirrored ? tb_drawn(&f, 9u).x : tb_drawn(&f, 9u).x + TB_TAB;
            LNV_CHECK_NEAR(now, vertical ? 176.0f - TB_BAR : mirrored ? 24.0f + TB_TAB : 276.0f - TB_TAB, 0.01f); /* beside it */
            f.len = 0u;
            tb_up(&f, vertical ? r.x + 20.0f : mirrored ? 26.0f : 274.0f, vertical ? 174.0f : r.y + 10.0f);
            TB_IS(&f, "BCDEFGHIJa");
            r = tb_drawn(&f, 9u);
            LNV_CHECK_NEAR(vertical ? r.y + r.h : mirrored ? r.x : r.x + r.w, vertical ? 176.0f : mirrored ? 24.0f : 276.0f, 0.01f);
            /* Text scrolls the bar as well, but not while it is beside the bar. */
            if (!vertical) {
                const float x = mirrored ? 270.0f : 30.0f;
                tb_start_text(&f);
                tb_to(&f, x, 150.0f);
                was = tb_drawn(&f, 0u).x;
                for (i = 0; i < 5; ++i) tb_step(&f, 16);
                LNV_CHECK_NEAR(tb_drawn(&f, 0u).x, was, 0.01f);
                tb_to(&f, x, 16.0f);
                for (i = 0; i < 200; ++i) tb_step(&f, 16);
                LNV_CHECK_NEAR(tb_drawn(&f, 0u).x, mirrored ? 276.0f - TB_TAB : 24.0f, 0.01f);
            }
            tb_close(&f);
            if (lnv_test_current_failed()) {
                printf("placement %u, rtl %u\n", (unsigned)p, (unsigned)rtl);
                return;
            }
        }
    }
}

/* What is in the page has nothing to do with it, wherever the pointer is: it does not scroll, and nothing opens. */
static void test_tabs_pages_do_not_scroll(void)
{
    TbUi f;
    LnvValue v;
    int i;
    if (!tb_open_drag(&f, "aBC")) return;
    tb_lift(&f, 'A', 0u);
    tb_to(&f, 75.0f, 186.0f); /* the lower edge of the ScrollView in A */
    for (i = 0; i < 20; ++i) tb_step(&f, 16);
    LNV_CHECK(tb_dragging(&f));
    LNV_CHECK(!lnv_uidrag_get_(f.ui)->scrolling);
    LNV_CHECK_OK(lnv_node_get(f.ui, f.scroll[0], LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.y, 0.0f, 0.01f);
    tb_up(&f, 75.0f, 186.0f);
    TB_IS(&f, "BaC");
    /* Something else does scroll it. */
    tb_start_text(&f);
    tb_to(&f, 75.0f, 186.0f);
    for (i = 0; i < 20; ++i) tb_step(&f, 16);
    LNV_CHECK_OK(lnv_node_get(f.ui, f.scroll[0], LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK(v.u.vec2.y > 10.0f);
    tb_close(&f);
}

/* ---- without a pointer */

static void tb_count_keys(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((TbUi *)user)->keys++;
}

static void test_tabs_keys(void)
{
    static const struct { uint32_t placement, direction; LnvKey back, on; } ways[] = {
        { 0u, 1u, LNV_KEY_LEFT, LNV_KEY_RIGHT }, { 0u, 2u, LNV_KEY_RIGHT, LNV_KEY_LEFT }, { 1u, 1u, LNV_KEY_LEFT, LNV_KEY_RIGHT },
        { 2u, 1u, LNV_KEY_UP, LNV_KEY_DOWN },    { 3u, 2u, LNV_KEY_UP, LNV_KEY_DOWN },
    };
    size_t i;
    for (i = 0u; i < sizeof(ways) / sizeof(ways[0]); ++i) {
        const LnvKey other = ways[i].on == LNV_KEY_DOWN ? LNV_KEY_RIGHT : LNV_KEY_DOWN;
        TbUi f;
        if (!tb_open_drag(&f, "aBC")) return;
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_PLACEMENT, ways[i].placement));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_DIRECTION, ways[i].direction));
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.tabs, LNV_FOCUS_PROGRAM));
        tb_step(&f, 16);
        f.held = 'A';
        tb_key(&f, ways[i].on, LNV_MOD_ALT);
        TB_EXPECT(&f, "over(2<C A) drop(2<C A) 0>1 BaC");
        TB_SAID(&f, "Moved to 2 of 3");
        tb_key(&f, ways[i].on, LNV_MOD_ALT);
        TB_EXPECT(&f, "over(3 A) drop(3 A) 1>2 BCa");
        tb_key(&f, ways[i].on, LNV_MOD_ALT); /* at the end */
        TB_EXPECT(&f, "");
        tb_key(&f, ways[i].back, LNV_MOD_ALT);
        TB_EXPECT(&f, "over(1<C A) drop(1<C A) 2>1 BaC");
        LNV_CHECK_OK(lnv_node_on(f.ui, f.board, LNV_UI_EVENT_KEY_DOWN, 0u, tb_count_keys, &f, NULL));
        tb_key(&f, other, LNV_MOD_ALT);
        LNV_CHECK_EQ_U64(f.keys, 1u); /* it is for somebody else, and that one hears it */
        tb_key(&f, ways[i].back, LNV_MOD_ALT);
        tb_key(&f, ways[i].on, LNV_MOD_ALT);
        LNV_CHECK_EQ_U64(f.keys, 1u);
        f.drops -= 2u;
        f.len = 0u;
        tb_key(&f, ways[i].on, LNV_MOD_ALT | LNV_MOD_SHIFT);
        LNV_CHECK_EQ_U64(f.drops, 3u);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, f.tabs.id);
        /* From the page it is not for the TabView. */
        LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 1));
        tb_step(&f, 16);
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.field[0], LNV_FOCUS_PROGRAM));
        f.len = 0u;
        tb_key(&f, ways[i].on, LNV_MOD_ALT);
        LNV_CHECK_EQ_U64(f.drops, 3u);
        /* Without canReorder Alt changes nothing. */
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.tabs, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.tabs, LNV_PROP_CAN_REORDER, false));
        f.len = 0u;
        tb_key(&f, ways[i].on, LNV_MOD_ALT);
        TB_EXPECT(&f, "1>2 BAc");
        tb_close(&f);
        if (lnv_test_current_failed()) {
            printf("way %u\n", (unsigned)i);
            return;
        }
    }
}

/* A tab that was moved is seen, also from right to left. */
static void test_tabs_seen_after(void)
{
    TbUi f;
    if (!tb_open_drag(&f, "aBCDEFGHIJ")) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_DIRECTION, 2u));
    tb_step(&f, 16);
    f.held = 'A';
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 100));
    tb_step(&f, 16);
    TB_IS(&f, "BCDEFGHIJa");
    LNV_CHECK_NEAR(tb_drawn(&f, 9u).x, 24.0f, 0.01f);
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, -100));
    tb_step(&f, 16);
    TB_IS(&f, "aBCDEFGHIJ");
    LNV_CHECK_NEAR(tb_drawn(&f, 0u).x, 276.0f - TB_TAB, 0.01f);
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 5));
    tb_step(&f, 16);
    LNV_CHECK_NEAR(tb_drawn(&f, 5u).x, 24.0f, 0.01f); /* as far as is needed */
    tb_close(&f);
}

static void test_tabs_commands(void)
{
    TbUi f;
    LnvSemanticInfo info;
    const uint32_t both = LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD;
    LnvValue none;
    if (!tb_open_drag(&f, "aBCDEFGHIJ")) return;
    memset(&none, 0, sizeof(none));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[2], LNV_PROP_TAB_VIEW_DISABLED, true));
    tb_step(&f, 16);
    f.held = 'A';
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 2)); /* also past a disabled one */
    TB_EXPECT(&f, "over(3<D A) drop(3<D A) 0>2 BCaDEFGHIJ");
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 100));
    TB_EXPECT(&f, "over(10 A) drop(10 A) 2>9 BCDEFGHIJa");
    tb_step(&f, 16);
    TB_SAID(&f, "Moved to 10 of 10");
    LNV_CHECK_NEAR(tb_drawn(&f, 9u).x, 276.0f - TB_TAB, 0.01f); /* and it is to be seen */
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, -100));
    TB_EXPECT(&f, "over(0<B A) drop(0<B A) 9>0 aBCDEFGHIJ");
    tb_step(&f, 16);
    LNV_CHECK_NEAR(tb_drawn(&f, 0u).x, 24.0f, 0.01f);
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, -1));
    TB_EXPECT(&f, "");
    /* A screen reader moves any tab, and the page in view stays in view. */
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(info);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.tabs, 2u), &info));
    LNV_CHECK_EQ_U64(info.base.actions & both, both);
    f.held = 'B';
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.tabs, 2u), LNV_SEM_ACTION_MOVE_BACKWARD, &none));
    TB_EXPECT(&f, "over(0<A B) drop(0<A B) 0>1 BaCDEFGHIJ");
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.tabs, 1u), LNV_SEM_ACTION_MOVE_FORWARD, &none));
    TB_EXPECT(&f, "over(2<C B) drop(2<C B) 1>0 aBCDEFGHIJ");
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.tabs, 3u), LNV_SEM_ACTION_MOVE_FORWARD, &none),
                     LNV_ERR_PRECONDITION); /* disabled */
    f.answer = LNV_DRAG_ACTION_NONE;
    f.held = 'A';
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 1));
    TB_EXPECT(&f, "over(2<C A) leave()");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.tabs, LNV_PROP_CAN_REORDER, false));
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(f.tabs, 2u), &info));
    LNV_CHECK_EQ_U64(info.base.actions & both, 0u);
    LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.tabs, 2u), LNV_SEM_ACTION_MOVE_BACKWARD, &none) != LNV_OK);
    LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.tabs, 1), LNV_ERR_PRECONDITION);
    /* No page in view, or none at all. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.tabs, LNV_PROP_CAN_REORDER, true));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, -1));
    f.len = 0u;
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 1));
    TB_EXPECT(&f, "");
    tb_close(&f);
    if (!tb_open_drag(&f, "")) return;
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.tabs, 1));
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 20.0f, 16.0f);
    tb_to(&f, 50.0f, 16.0f);
    LNV_CHECK(!tb_dragging(&f));
    tb_close(&f);
}

/* A program that has not switched it on is told once, and nothing else is different. */
static void test_tabs_not_switched_on(void)
{
    TbUi f;
    if (!tb_open(&f, "aBC", false)) return;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.tabs, LNV_PROP_CAN_REORDER, true));
    LNV_CHECK_EQ_U64(f.warnings, 0u);
    tb_lift(&f, 'B', 1u);
    tb_to(&f, 10.0f, 16.0f);
    tb_up(&f, 10.0f, 16.0f);
    TB_EXPECT(&f, "0>1 AbC");
    tb_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    TB_EXPECT(&f, "1>2 ABc");
    LNV_CHECK_EQ_U64(f.warnings, 1u);
    LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.tabs, 1), LNV_ERR_PRECONDITION);
    tb_close(&f);
}

/* ==== The application does something meanwhile ================================================ */

static void tb_do_nothing(TbUi *f) { LNV_UNUSED(f); }
static void tb_do_cancel(TbUi *f) { LNV_CHECK_OK(lnv_ui_cancel_drag(f->ui)); }
static void tb_do_move_last(TbUi *f)
{
    if (lnv_node_is_valid(f->ui, f->tabs)) {
        LNV_CHECK_OK(lnv_node_insert_before(f->ui, f->tabs, lnv_node_last_child(f->ui, f->tabs), lnv_node_first_child(f->ui, f->tabs)));
    }
}
static void tb_do_out_and_in(TbUi *f) /* the page that is dragged is not there for a moment */
{
    LNV_CHECK_OK(lnv_node_detach(f->ui, f->page[1]));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->tabs, f->page[1]));
}
static void tb_do_no_reorder(TbUi *f) { LNV_CHECK_OK(lnv_node_set_bool(f->ui, f->tabs, LNV_PROP_CAN_REORDER, false)); }
static void tb_do_hide(TbUi *f) { LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->tabs, LNV_PROP_VISIBILITY, 2u)); }
static void tb_do_key(TbUi *f) { (void)lnv_ui_move_selected(f->ui, f->tabs, 1); }
static void tb_do_clear(TbUi *f)
{
    uint32_t i;
    for (i = 0u; i < TB_PAGES; ++i) lnv_node_destroy(f->ui, f->page[i]);
}
static void tb_do_start_again(TbUi *f)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    (void)lnv_ui_start_drag(f->ui, f->tabs, &desc);
}

static const TbHook tb_acts[] = { tb_do_nothing, tb_do_destroy, tb_do_destroy_b, tb_do_destroy_a, tb_do_move_b_to_the_end, tb_do_detach,
                                  tb_do_cancel, tb_do_add, tb_do_move_last, tb_do_out_and_in, tb_do_no_reorder, tb_do_hide, tb_do_key,
                                  tb_do_clear, tb_do_start_again };
#define TB_ACTS (sizeof(tb_acts) / sizeof(tb_acts[0]))

/* Whatever is done in any handler: the next one hears of the same tab, by its number of now, and it ends well. */
static void test_tabs_changes_in_handlers(void)
{
    uint32_t where, times, by_key;
    size_t i;
    for (i = 0u; i < TB_ACTS; ++i) {
        for (where = 0u; where < TB_INS; ++where) {
            for (times = 1u; times < 4u; ++times) {
                for (by_key = 0u; by_key < 2u; ++by_key) {
                    TbUi f;
                    uint32_t k;
                    if (where == TB_IN_SET || where == TB_IN_CLOSE || where == TB_IN_LOST) continue;
                    if (!tb_open_drag(&f, "aBCD")) return;
                    LNV_CHECK_OK(lnv_node_focus(f.ui, f.tabs, LNV_FOCUS_PROGRAM));
                    f.held = 'B';
                    if (by_key != 0u) LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 1));
                    f.hook[where] = tb_acts[i];
                    for (k = 0u; k < 6u; ++k) {
                        if (by_key != 0u) {
                            if (lnv_node_is_valid(f.ui, f.tabs) && lnv_node_get_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX) >= 0) {
                                const int32_t selected = lnv_node_get_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX);
                                f.held = tb_letter(&f, tb_child_at(&f, (uint32_t)selected));
                                if (f.held == '?') f.held = 0;
                            }
                            tb_key(&f, k < 3u ? LNV_KEY_RIGHT : LNV_KEY_LEFT, LNV_MOD_ALT);
                        } else {
                            tb_pointer(&f, k == 0u ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_MOVE, 80.0f + 30.0f * (float)k, 16.0f);
                        }
                        if (k == times && f.hook[where] == NULL && where == TB_IN_OVER) f.hook[where] = tb_acts[i];
                    }
                    tb_up(&f, 230.0f, 16.0f);
                    tb_step(&f, 16);
                    LNV_CHECK(!tb_dragging(&f));
                    if (lnv_node_is_valid(f.ui, f.tabs)) {
                        for (k = 0u; k < tb_count(&f); ++k) { /* nothing is lifted any more */
                            LnvRect a, r;
                            if (!lnv_wtab_drawn_rect_for_test_(f.ui, f.tabs, k, &a)) continue;
                            r = lnv_uidrag_rows_tab_view_.rect(f.ui, lnv_ui_get_node_(f.ui, f.tabs), k);
                            LNV_CHECK(a.x == r.x && a.y == r.y);
                        }
                    }
                    tb_close(&f);
                    if (lnv_test_current_failed()) {
                        printf("act %u, where %u, times %u, by key %u\n", (unsigned)i, (unsigned)where, (unsigned)times, (unsigned)by_key);
                        return;
                    }
                }
            }
        }
    }
}

/* Between two frames, as a timer does it. */
static void test_tabs_changes_while_dragging(void)
{
    TbUi f;
    if (!tb_open_drag(&f, "aBC")) return;
    tb_lift(&f, 'B', 1u);
    tb_do_add(&f);
    f.len = 0u;
    tb_step(&f, 16); /* now F is in front of all, and B is the third */
    TB_EXPECT(&f, "over(1<A B)"); /* where it is drawn, that is the second place */
    tb_to(&f, 190.0f, 16.0f);
    TB_EXPECT(&f, "over(4 B)");
    lnv_node_destroy(f.ui, f.page[0]);
    f.len = 0u;
    tb_step(&f, 16);
    TB_EXPECT(&f, ""); /* the end has gone along with it */
    LNV_CHECK_EQ_U64(lnv_uidrag_ask_of_(lnv_uidrag_get_(f.ui), f.tabs)->place.index, 3u);
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, f.tabs, f.page[2], f.page[5]));
    tb_to(&f, 160.0f, 16.0f);
    f.len = 0u;
    tb_step(&f, 16); /* the tabs are 64 wide now, and not between arrows */
    f.len = 0u;
    tb_up(&f, 160.0f, 16.0f);
    TB_EXPECT(&f, "leave() finish(none)"); /* C F B: it is in its place */
    tb_lift(&f, 'B', 2u);
    lnv_node_destroy(f.ui, f.page[1]);
    f.len = 0u;
    tb_step(&f, 16);
    TB_EXPECT(&f, "leave() finish(none cancelled)");
    tb_up(&f, 160.0f, 16.0f);
    LNV_CHECK_EQ_U64(tb_count(&f), 2u);
    tb_close(&f);
}

/* The end is still the end when a page comes in there at the last moment. */
static void tb_do_append(TbUi *f) { LNV_CHECK_OK(lnv_node_append(f->ui, f->tabs, tb_make_page(f, 'F'))); }

static void test_tabs_end_stays_the_end(void)
{
    TbUi f;
    if (!tb_open_drag(&f, "aBC")) return;
    tb_lift(&f, 'A', 0u);
    tb_to(&f, 185.0f, 16.0f);
    f.len = 0u;
    f.hook[TB_IN_OVER] = tb_do_append;
    tb_up(&f, 184.0f, 16.0f);
    TB_EXPECT(&f, "over(3 A) drop(4 A) 0>3 BCFa finish(move)");
    TB_IS(&f, "BCFa");
    tb_close(&f);
    /* And one that goes then takes the place along. */
    if (!tb_open_drag(&f, "aBCD")) return;
    tb_lift(&f, 'A', 0u);
    tb_to(&f, 148.0f, 16.0f);
    f.len = 0u;
    f.hook[TB_IN_OVER] = tb_do_destroy_b;
    tb_up(&f, 149.0f, 16.0f);
    TB_EXPECT(&f, "over(3<D A) drop(2<D A) 0>1 CaD finish(move)");
    TB_IS(&f, "CaD");
    tb_close(&f);
}

/* The tabs of a page that has a list, or a TabView, of its own. */
static void test_tabs_in_pages(void)
{
    TbUi f;
    LnvNode inner, page[2];
    LnvRect r;
    uint32_t i;
    if (!tb_open_drag(&f, "aBC")) return;
    lnv_node_destroy(f.ui, f.scroll[0]);
    inner = tb_child(&f, f.page[0], LNV_WIDGET_TAB_VIEW, 200.0f, 100.0f);
    for (i = 0u; i < 2u; ++i) page[i] = tb_child(&f, inner, LNV_WIDGET_PANEL, 100.0f, 50.0f);
    tb_step(&f, 16);
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 20.0f, TB_BAR + 16.0f); /* that one cannot be reordered, and the page of A is not A */
    tb_to(&f, 100.0f, TB_BAR + 16.0f);
    LNV_CHECK(!tb_dragging(&f));
    tb_up(&f, 100.0f, TB_BAR + 16.0f);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, inner, LNV_PROP_CAN_REORDER, true));
    f.len = 0u;
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 20.0f, TB_BAR + 16.0f);
    tb_to(&f, 100.0f, TB_BAR + 16.0f);
    LNV_CHECK(tb_dragging(&f));
    LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->source.id, inner.id);
    LNV_CHECK(lnv_wtab_drawn_rect_for_test_(f.ui, inner, 0u, &r));
    LNV_CHECK_NEAR(r.x, 81.0f, 0.01f); /* it has a border */
    TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
    tb_up(&f, 100.0f, TB_BAR + 16.0f);
    TB_EXPECT(&f, "");
    LNV_CHECK_EQ_U64(lnv_node_first_child(f.ui, inner).id, page[0].id); /* nobody listens */
    /* What happens to the pages of one TabView is nothing to a tab that is held in another one. */
    tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 20.0f, 16.0f);
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, inner, page[1], page[0]));
    (void)tb_child(&f, inner, LNV_WIDGET_PANEL, 100.0f, 50.0f);
    tb_to(&f, 90.0f, 16.0f);
    LNV_CHECK(tb_dragging(&f));
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, inner, page[0], page[1]));
    tb_up(&f, 90.0f, 16.0f);
    TB_IS(&f, "BaC");
    tb_close(&f);
}

static void test_tabs_out_of_memory(void)
{
    int64_t after;
    uint32_t moved = 0u, still = 0u;
    for (after = 0; after < 60; ++after) {
        TbUi f;
        if (!tb_open_drag(&f, "aBC")) return;
        f.no_memory = true;
        lnv_tracking_allocator_fail_after(&f.tracker, after);
        f.held = 'A';
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 20.0f, 16.0f);
        tb_to(&f, 60.0f, 16.0f);
        tb_to(&f, 90.0f, 16.0f);
        tb_up(&f, 90.0f, 16.0f);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        f.no_memory = false;
        tb_step(&f, 16);
        LNV_CHECK(!tb_dragging(&f));
        if (tb_child_at(&f, 0u).id == f.page[1].id) moved++;
        else still++;
        LNV_CHECK_EQ_U64(tb_count(&f), 3u);
        LNV_CHECK_EQ_INT(tb_seen(&f), 'A');
        TB_DRAWN(&f, 0.0f, 64.0f, 128.0f);
        tb_close(&f);
    }
    LNV_CHECK(moved > 0u && still > 0u);
}

/* Any tab, to any place, among tabs of different widths, some of which come and go: against a plain list of letters. */
static uint32_t g_tb_seed;
static uint32_t tb_random(uint32_t below)
{
    g_tb_seed = g_tb_seed * 1664525u + 1013904223u;
    return (g_tb_seed >> 8) % below;
}

static void test_tabs_at_random(void)
{
    uint32_t round, dropped = 0u;
    g_tb_seed = 20261225u;
    for (round = 0u; round < 60u; ++round) {
        TbUi f;
        char want[TB_PAGES + 2u], got[TB_PAGES + 2u];
        uint32_t step;
        if (!tb_open_drag(&f, "aBCDEFG")) return;
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_PLACEMENT, tb_random(4u)));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_DIRECTION, 1u + tb_random(2u)));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_OVERFLOW, tb_random(2u)));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_BAR_ALIGNMENT, tb_random(4u)));
        for (step = 0u; step < 3u; ++step) LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[tb_random(7u)], LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.page[tb_random(7u)], LNV_PROP_TAB_VIEW_ICON_NAME, "plus"));
        tb_step(&f, 16);
        for (step = 0u; step < 25u; ++step) {
            const uint32_t from = tb_random(7u), moves = 1u + tb_random(4u);
            const LnvRect r = tb_drawn(&f, from);
            const float x = r.x + 5.0f + (float)tb_random(20u), y = r.y + 5.0f + (float)tb_random(20u);
            const uint32_t before = f.drops;
            const char seen = tb_seen(&f);
            uint32_t k;
            char tab;
            tab = tb_letter(&f, tb_child_at(&f, from));
            f.held = tab;
            tb_pointer(&f, LNV_EVENT_POINTER_DOWN, x, y);
            for (k = 0u; k < moves; ++k) tb_to(&f, (float)tb_random(300u), (float)tb_random(200u));
            (void)tb_order(&f, want);
            if (tb_dragging(&f)) {
                const float ux = (float)tb_random(300u), uy = (float)tb_random(200u);
                tb_up(&f, ux, uy);
                if (f.drops != before) { /* what the last handler has heard is what has been done */
                    const uint32_t to = f.place.index;
                    char plain[TB_PAGES + 2u];
                    uint32_t i, len = 0u;
                    for (i = 0u; i <= 7u; ++i) {
                        if (i == to) plain[len++] = tab;
                        if (i < 7u && want[i] != tab && want[i] - 'a' + 'A' != tab) plain[len++] = (char)(want[i] >= 'a' ? want[i] - 'a' + 'A' : want[i]);
                    }
                    plain[len] = '\0';
                    (void)tb_order(&f, got);
                    for (i = 0u; got[i] != '\0'; ++i) got[i] = (char)(got[i] >= 'a' ? got[i] - 'a' + 'A' : got[i]);
                    if (strcmp(got, plain) != 0) lnv_test_failf(__FILE__, __LINE__, "%s from %s to %u: %s", plain, want, (unsigned)to, got);
                    dropped++;
                }
            } else {
                tb_up(&f, x, y);
            }
            LNV_CHECK(!tb_dragging(&f));
            LNV_CHECK(tb_seen(&f) == tab || tb_seen(&f) == seen);
            if (lnv_test_current_failed()) {
                printf("round %u, step %u\n", (unsigned)round, (unsigned)step);
                tb_close(&f);
                return;
            }
        }
        tb_close(&f);
    }
    LNV_CHECK(dropped > 400u);
}

static void tb_stuck_detach_b(TbUi *f)
{
    if (lnv_node_parent(f->ui, f->page[1]).id == f->tabs.id) {
        LNV_CHECK_OK(lnv_node_detach(f->ui, f->page[1]));
    }
}

typedef struct TbStuckCtx {
    TbUi *f;
    bool armed;
    uint32_t enters;
    uint32_t finishes;
} TbStuckCtx;

static void tb_stuck_enter(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TbStuckCtx *c = (TbStuckCtx *)user;
    LNV_UNUSED(ev);
    if (!c->armed) return;
    c->armed = false;
    c->enters++;
    if (lnv_node_parent(ui, c->f->page[1]).id == 0u) {
        LNV_CHECK_OK(lnv_node_append(ui, c->f->tabs, c->f->page[1]));
    }
}

static void tb_stuck_finish(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((TbStuckCtx *)user)->finishes++;
}

/* KI-1216 (TabView): detaching the dragged tab during POINTER_UP's onDragOver sets rows_lost=true, then re-attaching it in
 * onPointerEnter clears rows_lost=false before lnv_uidrag_step_. The drag must still cancel instead of staying stuck. */
static void test_tabs_stuck_on_release(void)
{
    TbUi f;
    TbStuckCtx c;
    if (!tb_open_drag(&f, "aBCD")) return;
    memset(&c, 0, sizeof(c));
    c.f = &f;
    LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_POINTER_ENTER, 0u, tb_stuck_enter, &c, NULL));
    LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_DRAG_FINISH, 0u, tb_stuck_finish, &c, NULL));
    tb_lift(&f, 'B', 1u);
    tb_to(&f, 140.0f, 16.0f);
    LNV_REQUIRE(tb_dragging(&f));
    f.hook[TB_IN_OVER] = tb_stuck_detach_b;
    c.armed = true;
    tb_up(&f, 150.0f, 16.0f);
    tb_step(&f, 16);
    LNV_CHECK_EQ_U64(c.enters, 1u);
    LNV_CHECK(!tb_dragging(&f));
    LNV_CHECK_EQ_U64(c.finishes, 1u);
    /* Must be able to start and finish a fresh drag right afterwards. */
    tb_lift(&f, 'C', 1u);
    LNV_CHECK(tb_dragging(&f));
    tb_up(&f, 10.0f, 16.0f);
    tb_step(&f, 16);
    LNV_CHECK(!tb_dragging(&f));
    LNV_CHECK_EQ_U64(c.finishes, 2u);
    tb_close(&f);
}

/* KI-2130: inserting a page before the viewed page keeps it in view and shifts selectedIndex;
 * inserting during onFocusLost never leaves two pages visible or ends on the wrong page;
 * inserting before any page has been viewed (layout setup) leaves selectedIndex untouched. */
static uint32_t tb_visible_count_(const TbUi *f)
{
    uint32_t vis = 0u;
    LnvNode p = lnv_node_first_child(f->ui, f->tabs);
    for (; p.id != 0u; p = lnv_node_next_sibling(f->ui, p)) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(f->ui, p);
        if (pn != NULL && (pn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) vis++;
    }
    return vis;
}

typedef struct Ki2130InsertCtx_ {
    TbUi   *f;
    char    before_letter; /* 0 = append */
    uint32_t max_visible_in_change;
    uint32_t changes;
} Ki2130InsertCtx_;

static void ki2130_on_lost_insert_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Ki2130InsertCtx_ *c = (Ki2130InsertCtx_ *)user;
    LnvNode at = { 0u };
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (c->before_letter != 0) at = c->f->page[c->before_letter - 'A'];
    LNV_CHECK_OK(lnv_node_insert_before(c->f->ui, c->f->tabs, tb_make_page(c->f, 'D'), at));
}

static void ki2130_on_tab_change_check_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    Ki2130InsertCtx_ *c = (Ki2130InsertCtx_ *)user;
    uint32_t vis = tb_visible_count_(c->f);
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (vis > c->max_visible_in_change) c->max_visible_in_change = vis;
    c->changes++;
}

static void test_tabs_ki2130_insert_before_viewed(void)
{
    /* 1. Inserting before viewed page B keeps B in view + focus intact, shifts selectedIndex 1->2, emits once. */
    {
        TbUi f;
        if (!tb_open(&f, "AbC", false)) return;
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.field[1], LNV_FOCUS_PROGRAM));
        f.len = 0u;
        LNV_CHECK_OK(lnv_node_insert_before(f.ui, f.tabs, tb_make_page(&f, 'D'), f.page[0]));
        TB_EXPECT(&f, "1>2 DAbC");
        TB_IS(&f, "DAbC");
        LNV_CHECK_EQ_INT(tb_seen(&f), 'B');
        LNV_CHECK_EQ_U64(tb_visible_count_(&f), 1u);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, f.field[1].id);

        /* Inserting after viewed page keeps selectedIndex=2, emits nothing, and hides the new page. */
        LNV_CHECK_OK(lnv_node_append(f.ui, f.tabs, tb_make_page(&f, 'E')));
        TB_EXPECT(&f, "");
        TB_IS(&f, "DAbCE");
        LNV_CHECK_EQ_INT(tb_seen(&f), 'B');
        LNV_CHECK_EQ_U64(tb_visible_count_(&f), 1u);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, f.field[1].id);
        tb_close(&f);
    }

    /* 2. Before any page has been viewed (e.g. layout sets selectedIndex=1 then adds pages): index stays 1. */
    {
        TbUi f;
        LnvNode tabs, p0, p1, p2;
        if (!tb_open(&f, "a", false)) return;
        tabs = tb_child(&f, f.board, LNV_WIDGET_TAB_VIEW, 200.0f, 100.0f);
        LNV_CHECK_OK(lnv_node_on(f.ui, tabs, LNV_UI_EVENT_TAB_CHANGE, 0u, tb_count_change, &f, NULL));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX, 1));
        f.len = 0u;
        p0 = tb_child(&f, tabs, LNV_WIDGET_PANEL, 50.0f, 50.0f);
        p1 = tb_child(&f, tabs, LNV_WIDGET_PANEL, 50.0f, 50.0f);
        p2 = tb_child(&f, tabs, LNV_WIDGET_PANEL, 50.0f, 50.0f);
        LNV_UNUSED(p0); LNV_UNUSED(p1); LNV_UNUSED(p2);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX), 1);
        tb_step(&f, 16);
        LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, tabs, LNV_PROP_SELECTED_INDEX), 1);
        LNV_CHECK((lnv_ui_get_node_(f.ui, p1)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
        LNV_CHECK((lnv_ui_get_node_(f.ui, p0)->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u);
        TB_EXPECT(&f, "");
        tb_close(&f);
    }

    /* 3. Re-entrant insert inside onFocusLost during switch 0->2: exactly 1 page visible on onTabChange, target C wins. */
    {
        static const char k_befores[4] = { 'A', 'B', 'C', 0 };
        static const int32_t k_expect_idx[4] = { 3, 3, 3, 2 };
        size_t i;
        int way;
        for (way = 0; way < 2; ++way) {
            for (i = 0u; i < 4u; ++i) {
                TbUi f;
                Ki2130InsertCtx_ ic;
                if (!tb_open(&f, "aBC", false)) return;
                memset(&ic, 0, sizeof(ic));
                ic.f = &f;
                ic.before_letter = k_befores[i];
                LNV_CHECK_OK(lnv_node_on(f.ui, f.field[0], LNV_UI_EVENT_FOCUS_LOST, 0u, ki2130_on_lost_insert_, &ic, NULL));
                LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_TAB_CHANGE, 0u, ki2130_on_tab_change_check_, &ic, NULL));
                LNV_CHECK_OK(lnv_node_focus(f.ui, f.field[0], LNV_FOCUS_PROGRAM));
                f.len = 0u;
                if (way == 0) (void)lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 2);
                else (void)lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.tabs, 3u), LNV_SEM_ACTION_SELECT, NULL);
                LNV_CHECK(ic.changes >= 1u);
                LNV_CHECK_EQ_U64(ic.max_visible_in_change, 1u);
                LNV_CHECK_EQ_U64(tb_visible_count_(&f), 1u);
                LNV_CHECK((lnv_ui_get_node_(f.ui, f.page[2])->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u);
                LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX), k_expect_idx[i]);
                tb_step(&f, 16);
                LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
                tb_close(&f);
            }
        }
    }
}

/* KI-2131: destroying the viewed page emits onTabChange even when the replacement page takes the same index. */
static void test_tabs_ki2131_destroy_viewed_same_index(void)
{
    /* Middle page B destroyed -> C takes index 1, old_index == new_index == 1. */
    {
        TbUi f;
        if (!tb_open(&f, "AbC", false)) return;
        f.len = 0u;
        lnv_node_destroy(f.ui, f.page[1]);
        TB_EXPECT(&f, "1>1 Ac");
        tb_step(&f, 16);
        LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
        tb_close(&f);
    }
    /* First page A destroyed -> B takes index 0, old_index == new_index == 0. */
    {
        TbUi f;
        if (!tb_open(&f, "aBC", false)) return;
        f.len = 0u;
        lnv_node_destroy(f.ui, f.page[0]);
        TB_EXPECT(&f, "0>0 bC");
        tb_step(&f, 16);
        LNV_CHECK_EQ_INT(tb_seen(&f), 'B');
        /* Destroying non-viewed page C emits nothing. */
        lnv_node_destroy(f.ui, f.page[2]);
        TB_EXPECT(&f, "");
        tb_close(&f);
    }
    /* Last page C destroyed -> B at index 1, old_index=2 new_index=1; sole page -> -1. */
    {
        TbUi f;
        if (!tb_open(&f, "ABc", false)) return;
        f.len = 0u;
        lnv_node_destroy(f.ui, f.page[2]);
        TB_EXPECT(&f, "2>1 Ab");
        lnv_node_destroy(f.ui, f.page[1]);
        TB_EXPECT(&f, "1>0 a");
        lnv_node_destroy(f.ui, f.page[0]);
        TB_EXPECT(&f, "0>-1 ");
        tb_close(&f);
    }
}

/* KI-2136: pressing a close button tracks the page handle, not its index across insert/remove. */
static void test_tabs_ki2136_close_button_across_insert_remove(void)
{
    /* 1. Press B's close button, insert D before A so A slides under pointer -> release requests nothing. */
    {
        TbUi f;
        LnvRect cr;
        if (!tb_open(&f, "aBC", false)) return;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[0], LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[2], LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, tb_close_asked, &f, NULL));
        tb_step(&f, 16);
        LNV_REQUIRE(lnv_wtab_tab_rects_for_test_(f.ui, f.tabs, 1u, NULL, &cr) && cr.w > 0.0f);
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f);
        LNV_CHECK_OK(lnv_node_insert_before(f.ui, f.tabs, tb_make_page(&f, 'D'), f.page[0]));
        tb_step(&f, 16);
        f.len = 0u;
        tb_pointer(&f, LNV_EVENT_POINTER_UP, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f);
        TB_EXPECT(&f, "");
        tb_close(&f);
    }
    /* 2. Press B's close button, destroy B so C slides into index 1 -> release requests nothing. */
    {
        TbUi f;
        LnvRect cr;
        if (!tb_open(&f, "aBC", false)) return;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[2], LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, tb_close_asked, &f, NULL));
        tb_step(&f, 16);
        LNV_REQUIRE(lnv_wtab_tab_rects_for_test_(f.ui, f.tabs, 1u, NULL, &cr) && cr.w > 0.0f);
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f);
        lnv_node_destroy(f.ui, f.page[1]);
        tb_step(&f, 16);
        f.len = 0u;
        tb_pointer(&f, LNV_EVENT_POINTER_UP, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f);
        TB_EXPECT(&f, "");
        tb_close(&f);
    }
    /* 3. Press B's close button, append E after C (B stays under pointer) -> release still closes B. */
    {
        TbUi f;
        LnvRect cr;
        if (!tb_open(&f, "aBC", false)) return;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_CLOSABLE, true));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.tabs, LNV_UI_EVENT_TAB_CLOSE_REQUESTED, 0u, tb_close_asked, &f, NULL));
        tb_step(&f, 16);
        LNV_REQUIRE(lnv_wtab_tab_rects_for_test_(f.ui, f.tabs, 1u, NULL, &cr) && cr.w > 0.0f);
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.tabs, tb_make_page(&f, 'E')));
        tb_step(&f, 16);
        f.len = 0u;
        tb_pointer(&f, LNV_EVENT_POINTER_UP, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f);
        TB_EXPECT(&f, "close B");
        tb_close(&f);
    }
}

/* KI-2137: selectedIndex is the requested page; disabling it shows nearest enabled without event and re-enabling restores it. */
static void test_tabs_ki2137_disable_viewed_page(void)
{
    TbUi f;
    if (!tb_open(&f, "AbC", false)) return;
    f.len = 0u;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_DISABLED, true));
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX), 1);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'C');
    TB_EXPECT(&f, "");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.page[1], LNV_PROP_TAB_VIEW_DISABLED, false));
    tb_step(&f, 16);
    LNV_CHECK_EQ_INT(lnv_node_get_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX), 1);
    LNV_CHECK_EQ_INT(tb_seen(&f), 'B');
    TB_EXPECT(&f, "");
    tb_close(&f);
}

/* KI-2135: selecting an off-screen tab (property, keyboard, semantics) scrolls it into view without stealing arrow scroll. */
static void test_tabs_ki2135_scroll_selected_tab_into_view(void)
{
    /* 1. Horizontal LTR: selectedIndex, Home key, semantic select, and arrow non-theft. */
    {
        TbUi f;
        LnvRect r, r_after;
        if (!tb_open(&f, "aBCDEFGHIJ", false)) return;
        /* Select off-screen tab 9 via property. */
        LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 9));
        tb_step(&f, 16);
        r = tb_drawn(&f, 9u);
        LNV_CHECK(r.x >= 23.5f && r.x + r.w <= 276.5f);

        /* Click prev arrow repeatedly without changing selection -> tab 9 moves right and stays scrolled! */
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 12.0f, 16.0f);
        tb_pointer(&f, LNV_EVENT_POINTER_UP, 12.0f, 16.0f);
        tb_pointer(&f, LNV_EVENT_POINTER_DOWN, 12.0f, 16.0f);
        tb_pointer(&f, LNV_EVENT_POINTER_UP, 12.0f, 16.0f);
        r_after = tb_drawn(&f, 9u);
        LNV_CHECK(r_after.x > r.x + 80.0f);
        /* An extra frame must NOT snap back to tab 9. */
        tb_step(&f, 16);
        LNV_CHECK_NEAR(tb_drawn(&f, 9u).x, r_after.x, 0.5f);

        /* Focus tab bar and press Home -> scrolls tab 0 into view. */
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.tabs, LNV_FOCUS_PROGRAM));
        tb_key(&f, LNV_KEY_HOME, 0u);
        r = tb_drawn(&f, 0u);
        LNV_CHECK(r.x >= 23.5f && r.x + r.w <= 276.5f);

        /* Semantic select tab 8 -> scrolls tab 8 into view. */
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_virtual(f.tabs, 9u), LNV_SEM_ACTION_SELECT, NULL));
        tb_step(&f, 16);
        r = tb_drawn(&f, 8u);
        LNV_CHECK(r.x >= 23.5f && r.x + r.w <= 276.5f);
        tb_close(&f);
    }

    /* 2. Horizontal RTL & Vertical bar: selecting off-screen last tab scrolls it into view. */
    {
        uint32_t mode;
        for (mode = 0u; mode < 2u; ++mode) {
            TbUi f;
            LnvRect r;
            if (!tb_open(&f, "aBCDEFGHIJ", false)) return;
            if (mode == 0u) {
                LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_DIRECTION, 2u));
            } else {
                LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.tabs, LNV_PROP_TAB_PLACEMENT, 2u));
            }
            tb_step(&f, 16);
            LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 9));
            tb_step(&f, 16);
            r = tb_drawn(&f, 9u);
            if (mode == 0u) {
                LNV_CHECK(r.x >= 23.5f && r.x + r.w <= 276.5f);
                /* In RTL tab 0 is at the far right end; selecting it must scroll it into view too. */
                LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 0));
                tb_step(&f, 16);
                r = tb_drawn(&f, 0u);
                LNV_CHECK(r.x >= 23.5f && r.x + r.w <= 276.5f);
            } else {
                LNV_CHECK(r.y >= 23.5f && r.y + r.h <= 176.5f);
                LNV_CHECK_OK(lnv_node_set_int(f.ui, f.tabs, LNV_PROP_SELECTED_INDEX, 0));
                tb_step(&f, 16);
                r = tb_drawn(&f, 0u);
                LNV_CHECK(r.y >= 23.5f && r.y + r.h <= 176.5f);
            }
            tb_close(&f);
        }
    }
}

LNV_TEST_SUITE(ui_reorder_tabs) = {
    { "ui.tabs.ki2130_insert_before_viewed", test_tabs_ki2130_insert_before_viewed },
    { "ui.tabs.ki2131_destroy_viewed_same_index", test_tabs_ki2131_destroy_viewed_same_index },
    { "ui.tabs.ki2136_close_button_across_insert_remove", test_tabs_ki2136_close_button_across_insert_remove },
    { "ui.tabs.ki2137_disable_viewed_page", test_tabs_ki2137_disable_viewed_page },
    { "ui.tabs.ki2135_scroll_selected_tab_into_view", test_tabs_ki2135_scroll_selected_tab_into_view },
    { "ui.tabs.page_in_view_stays", test_tabs_page_in_view_stays },
    { "ui.tabs.page_in_view_is_another_one", test_tabs_page_in_view_is_another_one },
    { "ui.tabs.move_before_the_first_layout", test_tabs_move_before_the_first_layout },
    { "ui.tabs.pages_change_with_the_focus", test_tabs_pages_change_with_the_focus },
    { "ui.tabs.move_with_a_binding", test_tabs_move_with_a_binding },
    { "ui.tabs.move_and_a_disabled_page", test_tabs_move_and_a_disabled_page },
    { "ui.tabs.move_while_another_page_comes", test_tabs_move_while_another_page_comes },
    { "ui.tabs.move_and_the_application", test_tabs_move_and_the_application },
    { "ui.tabs.move_under_the_close_button", test_tabs_move_under_the_close_button },
    { "ui.tabs.other_containers_as_before", test_tabs_other_containers_as_before },
    { "ui.reorder.tabs_drag", test_tabs_drag },
    { "ui.reorder.tabs_leave_and_escape", test_tabs_leave_and_escape },
    { "ui.reorder.tabs_nearest_gap", test_tabs_nearest_gap },
    { "ui.reorder.tabs_not_from_there", test_tabs_not_from_there },
    { "ui.reorder.tabs_with_content", test_tabs_with_content },
    { "ui.reorder.tabs_line", test_tabs_line },
    { "ui.reorder.tabs_spring", test_tabs_spring },
    { "ui.reorder.tabs_take_other_things", test_tabs_take_other_things },
    { "ui.reorder.tabs_scroll_at_the_edges", test_tabs_scroll_at_the_edges },
    { "ui.reorder.tabs_pages_do_not_scroll", test_tabs_pages_do_not_scroll },
    { "ui.reorder.tabs_keys", test_tabs_keys },
    { "ui.reorder.tabs_commands", test_tabs_commands },
    { "ui.reorder.tabs_seen_after", test_tabs_seen_after },
    { "ui.reorder.tabs_not_switched_on", test_tabs_not_switched_on },
    { "ui.reorder.tabs_changes_in_handlers", test_tabs_changes_in_handlers },
    { "ui.reorder.tabs_changes_while_dragging", test_tabs_changes_while_dragging },
    { "ui.reorder.tabs_end_stays_the_end", test_tabs_end_stays_the_end },
    { "ui.reorder.tabs_in_pages", test_tabs_in_pages },
    { "ui.reorder.tabs_out_of_memory", test_tabs_out_of_memory },
    { "ui.reorder.tabs_at_random", test_tabs_at_random },
    { "ui.reorder.tabs_stuck_on_release", test_tabs_stuck_on_release },
};
LNV_TEST_SUITE_COUNT(ui_reorder_tabs);
