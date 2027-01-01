/*
 * Lunivect UI tests - what a list and a table show after the application has changed their rows from inside what they call (KI-2067).
 * SPDX-License-Identifier: MIT
 *
 * A model may change in each function that a view calls: in one of its own, in the delegate, in a handler. While the view is laid
 * out, its rows have the old numbers then and the model has the new ones. When nothing is left to do, each cell has to show the row
 * of the model that it stands for, and the rows that were selected are still the ones that are.
 */
#include "lnv_test.h"
#include "lunivect/ui_pro.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ==== The application ======================================================================== */

#define RW_ROWS 4300u
#define RW_CELLS 512u
#define RW_ROW_H 18.0f
#define RW_HEAD_H 20.0f

enum { RW_FIXED, RW_TILES, RW_HEIGHTS, RW_TABLE, RW_VIEWS };

/* The function in which the model changes. */
enum { RW_COUNT, RW_KEY, RW_TYPE, RW_FIND, RW_CREATE, RW_BIND, RW_UNBIND, RW_SELECTION, RW_SCROLL, RW_PLACES };

/* How it changes; RW_CHANGES: not at all. */
enum { RW_INSERT, RW_REMOVE, RW_MOVE, RW_UPDATE, RW_RESET, RW_CHANGES };

typedef struct RwRow_ {
    uint64_t key;
    uint32_t version;
} RwRow_;

typedef struct RwCell_ {
    uint64_t node;
    RwRow_ row; /* what it was filled with last */
} RwCell_;

typedef struct Rw_ {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode view;
    uint32_t kind;
    int64_t now;
    LnvListModel model;
    LnvListModelChangedFn changed;
    void *changed_user;
    RwRow_ row[RW_ROWS];
    uint32_t rows;
    uint64_t next_key;
    RwCell_ cell[RW_CELLS];
    uint32_t cells;
    bool many;      /* more rows than the list keeps the keys of */
    bool nothing;   /* the model says first that no row has come, */

    uint32_t place; /* here the model changes, */
    uint32_t nth;   /* in this call from now on, 0: no more, */
    uint32_t how;   /* like this, */
    uint32_t at;    /* and this is the row; it goes on from there */
    uint32_t odds;  /* > 0: anywhere and anyhow instead, once in so many calls */
    uint32_t left;  /* and so many times yet */
    uint32_t done[RW_PLACES]; /* how often it has changed in each of them */
    bool before;              /* a key is that of the row that was there before `nth` changed it */
    bool selects;             /* after `nth` it selects rows there as well, by the numbers that they have then */
    uint64_t seed;

    uint64_t selected[RW_ROWS]; /* the keys that the application has selected */
    uint32_t selections;
    uint64_t primary;           /* the last of them */
    uint32_t said_primary;      /* the row that the last SELECTION_CHANGE named */
} Rw_;

static Rw_ rw_;

static uint32_t rw_rnd_(uint32_t n)
{
    rw_.seed ^= rw_.seed << 13;
    rw_.seed ^= rw_.seed >> 7;
    rw_.seed ^= rw_.seed << 17;
    return (uint32_t)((rw_.seed >> 11) % n);
}

static void rw_tell_(LnvListChangeKind kind, uint32_t index, uint32_t count, uint32_t to)
{
    LnvListChange c;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.index = index;
    c.count = count;
    c.to_index = to;
    if (rw_.changed != NULL) rw_.changed(rw_.changed_user, &c);
}

static uint32_t rw_find_(uint64_t key)
{
    uint32_t i;
    for (i = 0u; i < rw_.rows; ++i) {
        if (rw_.row[i].key == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

/* Changes the rows from `at` on, or as many as there are, and says so. */
static void rw_change_(uint32_t how, uint32_t at)
{
    RwRow_ *r = rw_.row, moved[2];
    uint32_t i, to;
    if (at + 2u > rw_.rows) at = rw_.rows > 2u ? rw_.rows - 2u : 0u;
    switch (how) {
    case RW_INSERT:
        memmove(&r[at + 1u], &r[at], (rw_.rows - at) * sizeof(*r));
        r[at].key = ++rw_.next_key;
        r[at].version = 0u;
        rw_.rows++;
        rw_tell_(LNV_LIST_CHANGE_INSERT, at, 1u, 0u);
        break;
    case RW_REMOVE:
        memmove(&r[at], &r[at + 1u], (rw_.rows - at - 1u) * sizeof(*r));
        rw_.rows--;
        rw_tell_(LNV_LIST_CHANGE_REMOVE, at, 1u, 0u);
        break;
    case RW_MOVE:
        to = (at + 5u) % (rw_.rows - 1u);
        memcpy(moved, &r[at], sizeof(moved));
        memmove(&r[at], &r[at + 2u], (rw_.rows - at - 2u) * sizeof(*r));
        memmove(&r[to + 2u], &r[to], (rw_.rows - 2u - to) * sizeof(*r));
        memcpy(&r[to], moved, sizeof(moved));
        rw_tell_(LNV_LIST_CHANGE_MOVE, at, 2u, to);
        break;
    case RW_UPDATE:
        r[at].version++;
        r[at + 1u].version++;
        rw_tell_(LNV_LIST_CHANGE_UPDATE, at, 2u, 0u);
        break;
    default:
        for (i = 0u; i < rw_.rows / 2u; ++i) {
            const RwRow_ other = r[i];
            r[i] = r[rw_.rows - 1u - i];
            r[rw_.rows - 1u - i] = other;
        }
        for (i = 0u; i < rw_.rows; ++i) r[i].version++;
        rw_tell_(LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        break;
    }
}

static const uint32_t rw_some_[] = {3u, 8u, 9u};
static void rw_select_(const uint32_t *rows, uint32_t count);

static void rw_called_(uint32_t place)
{
    if (rw_.odds != 0u) {
        if (rw_.place < RW_PLACES && rw_.place != place) return;
        if (rw_.left == 0u || rw_rnd_(rw_.odds) != 0u) return;
        rw_.left--;
        rw_.done[place]++;
        rw_change_(rw_rnd_(RW_CHANGES), rw_rnd_(rw_.rows));
        return;
    }
    if (rw_.nth == 0u || rw_.place != place || --rw_.nth != 0u) return;
    rw_.done[place]++;
    if (rw_.nothing) rw_tell_(LNV_LIST_CHANGE_INSERT, 0u, 0u, 0u);
    if (rw_.how < RW_CHANGES) rw_change_(rw_.how, rw_.at);
    if (rw_.selects) rw_select_(rw_some_, 3u);
}

static uint32_t rw_count_(const LnvListModel *m)
{
    LNV_UNUSED(m);
    rw_called_(RW_COUNT);
    return rw_.rows;
}

static uint64_t rw_key_(const LnvListModel *m, uint32_t index)
{
    const uint64_t was = index < rw_.rows ? rw_.row[index].key : 0u;
    LNV_UNUSED(m);
    rw_called_(RW_KEY);
    return rw_.before ? was : index < rw_.rows ? rw_.row[index].key : 0u;
}

static uint32_t rw_type_(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    rw_called_(RW_TYPE);
    return index < rw_.rows && rw_.row[index].key % 5u == 0u ? 1u : 0u;
}

static uint32_t rw_index_of_(const LnvListModel *m, uint64_t key)
{
    LNV_UNUSED(m);
    rw_called_(RW_FIND);
    return rw_find_(key);
}

static LnvResult rw_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    rw_.changed = fn;
    rw_.changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void rw_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
    rw_.changed = NULL;
}

static const LnvListModelVtbl rw_vtbl_ = {(uint32_t)sizeof(LnvListModelVtbl), rw_count_, rw_key_, rw_type_, rw_index_of_,
                                          rw_subscribe_, rw_unsubscribe_};

static LnvResult rw_create_(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    const LnvResult r = lnv_node_create(ui, LNV_WIDGET_PANEL, out);
    LNV_UNUSED(type);
    LNV_UNUSED(user);
    if (r == LNV_OK) (void)lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, lnv_length_dp(RW_ROW_H));
    rw_called_(RW_CREATE);
    return r;
}

static void rw_fill_(LnvUi *ui, LnvNode n, uint32_t index)
{
    uint32_t i;
    for (i = 0u; i < rw_.cells && rw_.cell[i].node != n.id; ++i) {}
    LNV_CHECK(i < RW_CELLS);
    if (i >= RW_CELLS) return;
    if (i == rw_.cells) rw_.cells++;
    rw_.cell[i].node = n.id;
    memset(&rw_.cell[i].row, 0, sizeof(rw_.cell[i].row));
    if (index < rw_.rows) rw_.cell[i].row = rw_.row[index];
    if (rw_.kind == RW_HEIGHTS) {
        (void)lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(RW_ROW_H + (float)(rw_.cell[i].row.key % 4u) * 6.0f));
    }
    rw_called_(RW_BIND);
}

static void rw_bind_(LnvUi *ui, LnvNode n, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    rw_fill_(ui, n, index);
}

static void rw_unbind_(LnvUi *ui, LnvNode n, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    LNV_UNUSED(user);
    rw_called_(RW_UNBIND);
}

static void rw_bind_cell_(LnvUi *ui, LnvNode n, const LnvListModel *m, uint32_t row, uint32_t column, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(column);
    LNV_UNUSED(user);
    rw_fill_(ui, n, row);
}

static void rw_unbind_cell_(LnvUi *ui, LnvNode n, uint32_t column, void *user)
{
    LNV_UNUSED(column);
    rw_unbind_(ui, n, user);
}

static void rw_on_selection_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    rw_.said_primary = ((const LnvListSelectionEventArgs *)event->args)->primary_index;
    rw_called_(RW_SELECTION);
}

static void rw_on_scroll_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(event);
    LNV_UNUSED(user);
    rw_called_(RW_SCROLL);
}

/* ==== The view =============================================================================== */

static LnvResult rw_give_delegate_(void)
{
    LnvListViewDelegate d = lnv_list_view_delegate_default();
    LnvTableCellDelegate t = lnv_table_cell_delegate_default();
    d.create_item = t.create_cell = rw_create_;
    d.bind_item = rw_bind_;
    d.unbind_item = rw_unbind_;
    t.bind_cell = rw_bind_cell_;
    t.unbind_cell = rw_unbind_cell_;
    rw_.cells = 0u; /* these cells go, and other ones come */
    return rw_.kind == RW_TABLE ? lnv_table_view_set_delegate(rw_.ui, rw_.view, &t) : lnv_list_view_set_delegate(rw_.ui, rw_.view, &d);
}

static void rw_step_(void)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    rw_.now += 16 * LNV_NS_PER_MS;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = 1.0f;
    fi.time_ns = rw_.now;
    LNV_CHECK_OK(lnv_ui_begin_frame(rw_.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(rw_.ui));
}

/* The application is quiet, there are neither too many rows nor too few, and everything comes to rest. */
static void rw_rest_(void)
{
    uint32_t n = 0u;
    rw_.nth = rw_.odds = 0u;
    while (!rw_.many && rw_.rows < 50u) rw_change_(RW_INSERT, 0u);
    while (!rw_.many && rw_.rows > 90u) rw_change_(RW_REMOVE, rw_.rows - 2u);
    do {
        rw_step_();
        n++;
    } while (n < 20u && lnv_ui_needs_frame(rw_.ui, NULL));
    LNV_CHECK(n < 20u);
}

static bool rw_open_(uint32_t kind)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUi *ui;
    uint32_t i;
    memset(&rw_, 0, sizeof(rw_));
    rw_.kind = kind;
    rw_.model.vtbl = &rw_vtbl_;
    rw_.said_primary = LNV_LIST_NO_INDEX;
    rw_.rows = 60u;
    for (i = 0u; i < rw_.rows; ++i) rw_.row[i].key = ++rw_.next_key;
    LNV_CHECK_OK(lnv_context_create(&cd, &rw_.ctx));
    LNV_CHECK_OK(lnv_ui_create(rw_.ctx, NULL, &rw_.ui));
    ui = rw_.ui;
    if (ui == NULL) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(ui, kind == RW_TABLE ? LNV_WIDGET_TABLE_VIEW : LNV_WIDGET_LIST_VIEW, &rw_.view));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), rw_.view));
    LNV_CHECK_OK(lnv_node_set_length(ui, rw_.view, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, rw_.view, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, rw_.view, LNV_PROP_FOCUSABLE, true));
    LNV_CHECK_OK(lnv_node_set_enum(ui, rw_.view, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_MULTIPLE));
    if (kind == RW_FIXED || kind == RW_TILES) LNV_CHECK_OK(lnv_node_set_float(ui, rw_.view, LNV_PROP_ITEM_EXTENT, RW_ROW_H));
    if (kind == RW_TILES) LNV_CHECK_OK(lnv_node_set_float(ui, rw_.view, LNV_PROP_MIN_TILE_EXTENT, 90.0f));
    LNV_CHECK_OK(lnv_node_on(ui, rw_.view, LNV_UI_EVENT_SELECTION_CHANGE, 0u, rw_on_selection_, NULL, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, rw_.view, LNV_UI_EVENT_SCROLL, 0u, rw_on_scroll_, NULL, NULL));
    if (kind == RW_TABLE) {
        LnvTableColumnDesc c = lnv_table_column_desc_default();
        c.column_id = 1u;
        c.title_utf8 = "Name";
        LNV_CHECK_OK(lnv_node_set_float(ui, rw_.view, LNV_PROP_ROW_HEIGHT, RW_ROW_H));
        LNV_CHECK_OK(lnv_node_set_float(ui, rw_.view, LNV_PROP_HEADER_HEIGHT, RW_HEAD_H));
        LNV_CHECK_OK(lnv_table_view_set_columns(ui, rw_.view, &c, 1u));
    }
    LNV_CHECK_OK(rw_give_delegate_());
    LNV_CHECK_OK(kind == RW_TABLE ? lnv_table_view_set_model(ui, rw_.view, &rw_.model) : lnv_list_view_set_model(ui, rw_.view, &rw_.model));
    rw_rest_();
    return !lnv_test_current_failed();
}

static void rw_close_(void)
{
    lnv_ui_destroy(rw_.ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(rw_.ctx), 0u);
    lnv_context_destroy(rw_.ctx);
    LNV_CHECK(rw_.changed == NULL);
}

static uint32_t rw_is_[RW_ROWS]; /* the rows that are selected */

static uint32_t rw_selected_rows_(uint32_t *out)
{
    uint32_t n = 0u;
    if (rw_.kind == RW_TABLE) LNV_CHECK_OK(lnv_table_view_get_selected_rows(rw_.ui, rw_.view, out, RW_ROWS, &n));
    else n = lnv_list_view_selected_indices(rw_.ui, rw_.view, out, RW_ROWS);
    return n;
}

/* Selects these rows, of which a table takes the last one only, and remembers their keys. */
static void rw_select_(const uint32_t *rows, uint32_t count)
{
    uint32_t i;
    if (rw_.kind == RW_TABLE && count > 1u) {
        rows += count - 1u;
        count = 1u;
    }
    for (i = 0u; i < count; ++i) rw_.selected[i] = rw_.row[rows[i]].key;
    rw_.selections = count;
    rw_.primary = count > 0u ? rw_.selected[count - 1u] : 0u;
    if (rw_.kind == RW_TABLE) LNV_CHECK_OK(lnv_table_view_set_selected_row(rw_.ui, rw_.view, rows[0], true));
    else LNV_CHECK_OK(lnv_list_view_set_selection(rw_.ui, rw_.view, rows, count));
}

/* Each cell in view shows the row that it stands for, none shows the same one as another, and there are enough of them. */
static void rw_cells_match_(void)
{
    uint8_t seen[RW_ROWS];
    uint32_t shown = 0u, i;
    LnvValue at;
    LnvNode c = lnv_node_first_child(rw_.ui, rw_.view);
    memset(seen, 0, sizeof(seen));
    LNV_CHECK_OK(lnv_node_get(rw_.ui, rw_.view, LNV_PROP_SCROLL_OFFSET, &at));
    for (; c.id != 0u; c = lnv_node_next_sibling(rw_.ui, c)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(rw_.ui, c);
        uint32_t row;
        if (n->widget_id != LNV_WIDGET_PANEL || n->layout_cache.visibility != 0u || !(n->layout.bounds.h > 0.0f)) continue;
        if (rw_.kind == RW_TABLE) {
            row = (uint32_t)((n->layout.bounds.y - RW_HEAD_H + at.u.vec2.y) / RW_ROW_H + 0.5f);
        } else {
            LnvSemanticInfo info = lnv_semantic_info_init();
            LNV_CHECK_OK(lnv_ui_semantic_info(rw_.ui, lnv_semantic_id_node(c), &info));
            LNV_CHECK_EQ_U64(info.set_size, rw_.rows);
            row = info.pos_in_set - 1u;
        }
        for (i = 0u; i < rw_.cells && rw_.cell[i].node != c.id; ++i) {}
        if (row >= rw_.rows || i == rw_.cells || seen[row] != 0u || rw_.cell[i].row.key != rw_.row[row].key ||
            rw_.cell[i].row.version != rw_.row[row].version) {
            LNV_CHECK(row < rw_.rows && i < rw_.cells); /* a cell is there for no row, or was never filled */
            if (row < rw_.rows) LNV_CHECK_EQ_U64(seen[row], 0u);
            if (row < rw_.rows && i < rw_.cells) {
                LNV_CHECK_EQ_U64(rw_.cell[i].row.key, rw_.row[row].key);
                LNV_CHECK_EQ_U64(rw_.cell[i].row.version, rw_.row[row].version);
            }
            printf("  the row %u\n", (unsigned)row);
            return;
        }
        seen[row] = 1u;
        shown++;
    }
    LNV_CHECK(shown >= (rw_.rows < 6u ? rw_.rows : 6u));
}

/* Those rows are selected whose keys were, as far as they are there. `all`: false if some may be missing. */
static void rw_selection_matches_(bool all, bool told)
{
    uint32_t rows[RW_ROWS], n = rw_selected_rows_(rows), i, k, there = 0u;
    for (i = 0u; i < rw_.selections; ++i) there += rw_find_(rw_.selected[i]) != LNV_LIST_NO_INDEX ? 1u : 0u;
    for (i = 0u; i < n; ++i) {
        for (k = 0u; k < rw_.selections && rw_.selected[k] != rw_.row[rows[i]].key; ++k) {}
        LNV_CHECK(k < rw_.selections);
    }
    if (all) LNV_CHECK_EQ_U64(n, there);
    if (all && told && n > 0u) LNV_CHECK_EQ_U64(rw_.said_primary, rw_find_(rw_.primary)); /* a RESET has just said it */
}

/* Everything rests now. A RESET that turns the rows round is the proof that the view knows the keys of what is selected. */
static void rw_matches_(bool all)
{
    rw_rest_();
    rw_cells_match_();
    rw_selection_matches_(all, false);
    rw_change_(RW_RESET, 0u);
    rw_rest_();
    rw_cells_match_();
    rw_selection_matches_(all, rw_.kind != RW_TABLE); /* a table says nothing unless a row has gone */
}

/* ==== Tests ================================================================================== */

/* What the application does first. */
enum { RW_DO_RESET, RW_DO_INSERT, RW_DO_REMOVE, RW_DO_MOVE, RW_DO_UPDATE, RW_DO_TWO, RW_DO_SCROLL, RW_DO_DELEGATE, RW_DO_SELECT, RW_DOES };

static void rw_do_(uint32_t what)
{
    static const uint32_t some[] = {2u, 6u, 7u, 11u};
    switch (what) {
    case RW_DO_RESET: rw_change_(RW_RESET, 0u); break;
    case RW_DO_INSERT: rw_change_(RW_INSERT, 1u); break;
    case RW_DO_REMOVE: rw_change_(RW_REMOVE, 4u); break; /* a selected one, the first in view as well after a while */
    case RW_DO_MOVE: rw_change_(RW_MOVE, 3u); break;
    case RW_DO_UPDATE: rw_change_(RW_UPDATE, 5u); break;
    case RW_DO_TWO:
        rw_change_(RW_REMOVE, 8u);
        rw_change_(RW_MOVE, 0u);
        break;
    case RW_DO_SCROLL: { /* as a screen reader does: to the start or to the middle */
        LnvValue to;
        LNV_CHECK_OK(lnv_node_get(rw_.ui, rw_.view, LNV_PROP_SCROLL_OFFSET, &to));
        to.u.vec2 = lnv_vec2(-1.0f, to.u.vec2.y > 100.0f ? 0.0f : 50.0f);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(rw_.ui, lnv_semantic_id_node(rw_.view), LNV_SEM_ACTION_SCROLL, &to));
        break;
    }
    case RW_DO_DELEGATE: LNV_CHECK_OK(rw_give_delegate_()); break;
    default: rw_select_(some, 4u); break;
    }
}

static const char *const rw_places_[RW_PLACES] = {"count", "item_key", "item_view_type", "index_of_key", "create", "bind", "unbind",
                                                  "SELECTION_CHANGE", "SCROLL"};

/* In each function, in the first call and in a later one, the model changes in each way, after each thing that makes the view call
 * it. */
static void test_rows_change_in_every_call(void)
{
    static const uint32_t rows[] = {1u, 4u, 9u}, calls[] = {1u, 4u};
    uint32_t kind, place, how, what, k;
    for (kind = 0u; kind < RW_VIEWS; ++kind) {
        LNV_REQUIRE(rw_open_(kind));
        for (place = 0u; place < RW_PLACES; ++place) {
            for (how = 0u; how < RW_CHANGES; ++how) {
                for (what = 0u; what < RW_DOES; ++what) {
                    /* A table takes the row that has this number when it hears the key, and here another row has it by then. */
                    if (kind == RW_TABLE && what == RW_DO_SELECT && place == RW_KEY) continue;
                    for (k = 0u; k < 2u; ++k) {
                        rw_select_(rows, 3u);
                        rw_rest_();
                        rw_.place = place;
                        rw_.nth = calls[k];
                        rw_.how = how;
                        rw_.at = (place + how + what) % 8u;
                        rw_do_(what);
                        rw_step_();
                        rw_step_();
                        /* If the rows are turned round before all their keys have been read, those of some are known to nobody. */
                        rw_matches_(!(what == RW_DO_SELECT && place == RW_KEY));
                        if (!lnv_test_current_failed()) continue;
                        printf("  view %u: change %u in the call %u of %s, after %u\n", (unsigned)kind, (unsigned)how, (unsigned)calls[k],
                               rw_places_[place], (unsigned)what);
                        return;
                    }
                }
            }
        }
        for (place = 0u; place < RW_PLACES; ++place) {
            if (kind == RW_TABLE && place == RW_TYPE) continue; /* a table asks for none */
            LNV_CHECK(rw_.done[place] >= 5u);
        }
        rw_close_();
    }
}

/* Several changes one after the other, in whatever function is called then. */
static void test_rows_change_at_random(void)
{
    uint32_t kind, round, place, done;
    for (kind = 0u; kind < RW_VIEWS; ++kind) {
        LNV_REQUIRE(rw_open_(kind));
        rw_.seed = 0x9E3779B97F4A7C15ull * (kind + 1u);
        rw_.place = RW_PLACES;
        for (round = 0u; round < 400u; ++round) {
            const uint32_t rows[] = {rw_rnd_(4u), 4u + rw_rnd_(4u), 8u + rw_rnd_(3u)};
            const uint32_t what = rw_rnd_(RW_DO_SELECT);
            uint32_t steps = 1u + rw_rnd_(3u);
            rw_select_(rows, 3u);
            rw_rest_();
            rw_.odds = 3u + rw_rnd_(30u);
            rw_.left = 1u + rw_rnd_(4u);
            rw_do_(what);
            while (steps-- > 0u) rw_step_();
            rw_matches_(true);
            if (!lnv_test_current_failed()) continue;
            printf("  view %u, round %u, first %u\n", (unsigned)kind, (unsigned)round, (unsigned)what);
            return;
        }
        for (place = done = 0u; place < RW_PLACES; ++place) done += rw_.done[place];
        LNV_CHECK(done > 200u);
        rw_close_();
    }
}

/* The node of this row, which is in view. */
static LnvNode rw_node_(uint32_t row)
{
    LnvNode c = lnv_node_first_child(rw_.ui, rw_.view);
    for (; c.id != 0u; c = lnv_node_next_sibling(rw_.ui, c)) {
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (lnv_ui_get_node_(rw_.ui, c)->widget_id != LNV_WIDGET_PANEL) continue;
        LNV_CHECK_OK(lnv_ui_semantic_info(rw_.ui, lnv_semantic_id_node(c), &info));
        if (info.pos_in_set == row + 1u) break;
    }
    LNV_CHECK(c.id != 0u);
    return c;
}

static void rw_press_(LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(rw_.ui, &ev));
    rw_step_();
}

/* The keyboard is at this row, which is the only one selected. */
static void rw_go_to_(uint32_t row)
{
    uint32_t i;
    LNV_CHECK_OK(lnv_node_focus(rw_.ui, rw_.view, LNV_FOCUS_PROGRAM));
    rw_press_(LNV_KEY_HOME, 0u);
    for (i = 0u; i < row; ++i) rw_press_(LNV_KEY_DOWN, 0u);
    rw_rest_();
}

/* These rows, by the numbers that they have now, are the ones to be selected; the last one is the primary one. */
static void rw_expect_(uint32_t from, uint32_t count, uint32_t and_then)
{
    uint32_t i;
    rw_.selections = 0u;
    for (i = 0u; i < count; ++i) rw_.selected[rw_.selections++] = rw_.row[from + i].key;
    if (and_then != LNV_LIST_NO_INDEX) rw_.selected[rw_.selections++] = rw_.row[and_then].key;
    rw_.primary = rw_.selected[rw_.selections - 1u];
}

/* The ways to select rows, all of which ask the model for keys. */
enum { RW_BY_CLICK, RW_BY_TOGGLE, RW_BY_ARROW, RW_BY_SPACE, RW_BY_ALL, RW_EVENTS, RW_BY_MODE = RW_EVENTS, RW_BY_ACTION, RW_BY_CALL,
       RW_BY_CALL_AND_RESET, RW_WAYS };

static void rw_click_(uint32_t row, uint32_t mods)
{
    const LnvRect r = lnv_node_window_bounds(rw_.ui, rw_node_(row));
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.u.pointer.x = r.x + 0.5f * r.w;
    ev.u.pointer.y = r.y + 0.5f * r.h;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.mods = mods;
    ev.type = LNV_EVENT_POINTER_DOWN;
    LNV_CHECK_OK(lnv_ui_push_event(rw_.ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(rw_.ui, &ev));
}

static void rw_select_by_(uint32_t way)
{
    switch (way) {
    case RW_BY_CLICK:
        rw_expect_(7u, 1u, LNV_LIST_NO_INDEX);
        rw_click_(7u, 0u);
        break;
    case RW_BY_TOGGLE:
        rw_expect_(5u, 1u, 7u);
        rw_click_(7u, LNV_MOD_CTRL);
        break;
    case RW_BY_ARROW:
        rw_expect_(6u, 1u, LNV_LIST_NO_INDEX);
        rw_press_(LNV_KEY_DOWN, 0u);
        break;
    case RW_BY_SPACE:
        rw_expect_(5u, 1u, LNV_LIST_NO_INDEX);
        rw_press_(LNV_KEY_SPACE, 0u);
        break;
    case RW_BY_ALL:
        rw_expect_(1u, rw_.rows - 1u, 0u);
        rw_press_((LnvKey)'a', LNV_MOD_CTRL);
        break;
    case RW_BY_MODE:
        rw_expect_(9u, 1u, LNV_LIST_NO_INDEX);
        LNV_CHECK_OK(lnv_node_set_enum(rw_.ui, rw_.view, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_SINGLE));
        break;
    case RW_BY_ACTION:
        rw_expect_(5u, 1u, 8u);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(rw_.ui, lnv_semantic_id_node(rw_node_(8u)), LNV_SEM_ACTION_SELECT, NULL));
        break;
    default:
        rw_select_(rw_some_, 3u);
        if (way == RW_BY_CALL_AND_RESET) rw_change_(RW_RESET, 0u); /* at once: the keys have to be there */
        break;
    }
}

/* Whichever rows are selected now, those are the ones. */
static void rw_expect_these_(void)
{
    uint32_t i;
    rw_.selections = rw_selected_rows_(rw_is_);
    for (i = 0u; i < rw_.selections; ++i) rw_.selected[i] = rw_.row[rw_is_[i]].key;
    LNV_CHECK(rw_.said_primary < rw_.rows);
    if (rw_.said_primary < rw_.rows) rw_.primary = rw_.row[rw_.said_primary].key;
}

/* The model changes when it is asked for a key by something that selects rows: those rows are selected all the same, wherever
 * they are then, and the list knows their keys. */
static void test_rows_change_while_selected(void)
{
    uint32_t way, how, nth;
    uint64_t first;
    LNV_REQUIRE(rw_open_(RW_FIXED));
    for (way = 0u; way < RW_WAYS; ++way) {
        for (how = 0u; how < RW_RESET; ++how) { /* whose keys were not known before that one, nobody can find */
            for (nth = 1u; nth <= 6u; ++nth) {
                rw_.before = nth > 3u;
                LNV_CHECK_OK(lnv_node_set_enum(rw_.ui, rw_.view, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_MULTIPLE));
                rw_go_to_(5u);
                if (way == RW_BY_MODE) rw_select_(rw_some_, 3u);
                rw_rest_();
                rw_.place = RW_KEY;
                rw_.nth = (nth - 1u) % 3u + 1u;
                rw_.how = how;
                rw_.at = nth % 2u == 0u ? 7u : 0u; /* before all of them, or among them */
                first = rw_.row[5].key;
                rw_select_by_(way);
                rw_step_();
                if (nth == 4u && how == RW_REMOVE && way <= RW_BY_TOGGLE) { /* that row goes: nothing was clicked */
                    const uint64_t next = rw_.row[7].key; /* the keyboard is there now */
                    rw_.selections = 1u;
                    rw_.selected[0] = rw_.primary = first;
                    rw_matches_(true);
                    LNV_REQUIRE(rw_find_(next) + 1u < rw_.rows);
                    rw_press_(LNV_KEY_DOWN, 0u);
                    rw_expect_(rw_find_(next) + 1u, 1u, LNV_LIST_NO_INDEX);
                }
                rw_matches_(true);
                if (!lnv_test_current_failed()) continue;
                printf("  selected in the way %u, change %u when asked for the key %u\n", (unsigned)way, (unsigned)how, (unsigned)nth);
                return;
            }
        }
    }
    LNV_CHECK(rw_.done[RW_KEY] > 100u);
    rw_.before = false;

    /* The keyboard goes to the row that a screen reader has selected, and on from there. */
    rw_go_to_(5u);
    rw_select_by_(RW_BY_ACTION);
    rw_rest_();
    first = rw_.primary;
    rw_change_(RW_RESET, 0u);
    rw_rest_();
    LNV_REQUIRE(rw_find_(first) + 1u < rw_.rows);
    rw_press_(LNV_KEY_DOWN, 0u);
    rw_expect_(rw_find_(first) + 1u, 1u, LNV_LIST_NO_INDEX);
    rw_matches_(true);

    /* The application selects others when it is asked for the key of the row that the arrow goes to: that one is selected after them. */
    rw_go_to_(5u);
    rw_.place = RW_KEY;
    rw_.nth = 1u;
    rw_.how = RW_CHANGES;
    rw_.selects = true;
    rw_press_(LNV_KEY_DOWN, 0u);
    rw_step_();
    rw_.selects = false;
    LNV_CHECK_EQ_U64(rw_.nth, 0u);
    rw_expect_(6u, 1u, LNV_LIST_NO_INDEX);
    rw_matches_(true);

    /* A selected row goes, and the application selects others while the keys of the rest are read. */
    rw_select_(rw_some_, 3u);
    rw_rest_();
    rw_.place = RW_KEY;
    rw_.nth = 1u;
    rw_.selects = true;
    rw_change_(RW_REMOVE, 8u);
    rw_.selects = false;
    LNV_CHECK_EQ_U64(rw_.nth, 0u);
    rw_matches_(true);

    /* The rows are turned round before the first key is there: nobody knows any more which row was meant, and none is taken for it. */
    for (way = RW_BY_CLICK; way <= RW_BY_ARROW; ++way) {
        rw_go_to_(5u);
        rw_.place = RW_KEY;
        rw_.nth = 1u;
        rw_.how = RW_RESET;
        rw_expect_(5u, 1u, LNV_LIST_NO_INDEX);
        first = rw_.primary;
        rw_select_by_(way);
        rw_step_();
        LNV_CHECK_EQ_U64(rw_.nth, 0u);
        rw_.selections = 1u;
        rw_.selected[0] = rw_.primary = first;
        rw_matches_(true);
        if (!lnv_test_current_failed()) continue;
        printf("  selected in the way %u, all rows turned round\n", (unsigned)way);
        return;
    }

    /* The application selects three, and they are turned round between the keys: the primary one, whose key is read first, stays
     * selected, and the list knows the keys of all that do. */
    for (nth = 1u; nth <= 8u; ++nth) {
        rw_go_to_(5u);
        rw_.before = nth > 4u;
        rw_.place = RW_KEY;
        rw_.nth = (nth - 1u) % 4u + 1u;
        rw_.how = RW_RESET;
        rw_select_(rw_some_, 3u);
        first = rw_.primary;
        LNV_CHECK_EQ_U64(rw_.nth, 0u);
        rw_rest_();
        if (nth != 1u && nth != 5u) {
            rw_expect_these_();
            LNV_CHECK_EQ_U64(rw_.primary, first);
            rw_matches_(true);
        }
        if (!lnv_test_current_failed()) continue;
        printf("  selected by the application, all rows turned round when asked for the key %u\n", (unsigned)nth);
        return;
    }
    rw_close_();
}

/* More rows are selected than the list keeps the keys of. After a RESET the primary one is, if it was selected. */
static void test_rows_more_than_keys(void)
{
    uint64_t first;
    LNV_REQUIRE(rw_open_(RW_FIXED));
    rw_.many = true;
    while (rw_.rows < RW_ROWS - 10u) rw_.row[rw_.rows++].key = ++rw_.next_key;
    rw_tell_(LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    rw_go_to_(5u);
    first = rw_.row[0].key;
    rw_press_((LnvKey)'a', LNV_MOD_CTRL);
    rw_rest_();
    LNV_CHECK_EQ_U64(rw_.said_primary, 0u);
    rw_change_(RW_RESET, 0u);
    rw_rest_();
    rw_expect_these_();
    LNV_CHECK_EQ_U64(rw_.selections, 1u);
    LNV_CHECK_EQ_U64(rw_.primary, first);

    rw_go_to_(5u);
    rw_press_((LnvKey)'a', LNV_MOD_CTRL);
    rw_rest_();
    rw_click_(0u, LNV_MOD_CTRL); /* this one not */
    rw_step_();
    rw_expect_these_();
    LNV_CHECK_EQ_U64(rw_.selections, rw_.rows - 1u);
    rw_change_(RW_RESET, 0u);
    rw_rest_();
    LNV_CHECK_EQ_U64(rw_selected_rows_(rw_is_), 0u);
    rw_close_();
}

/* This row goes, and comes back with a RESET. */
static void rw_goes_and_comes_(uint32_t row, uint32_t how)
{
    const RwRow_ gone = rw_.row[row];
    if (how == RW_REMOVE) {
        rw_change_(RW_REMOVE, row);
    } else {
        memmove(&rw_.row[row], &rw_.row[row + 1u], (rw_.rows - row - 1u) * sizeof(gone));
        rw_.rows--;
        rw_tell_(LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    }
    rw_rest_();
    memmove(&rw_.row[row + 1u], &rw_.row[row], (rw_.rows - row) * sizeof(gone));
    rw_.row[row] = gone;
    rw_.rows++;
    rw_tell_(LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
}

/* A row that comes back is a new one: neither selected, nor the primary one, nor that of the keyboard. */
static void test_rows_come_back(void)
{
    LNV_REQUIRE(rw_open_(RW_FIXED));
    rw_select_(rw_some_, 3u);
    rw_rest_();
    rw_goes_and_comes_(9u, RW_RESET);
    rw_.selections = 2u;
    rw_.primary = 0u;
    rw_matches_(true);

    rw_select_(rw_some_, 1u); /* the only one */
    rw_rest_();
    rw_goes_and_comes_(3u, RW_REMOVE);
    rw_.selections = 0u;
    rw_matches_(true);

    rw_go_to_(5u);
    rw_goes_and_comes_(5u, RW_RESET);
    rw_press_(LNV_KEY_DOWN, 0u);
    rw_expect_(0u, 1u, LNV_LIST_NO_INDEX);
    rw_matches_(true);
    rw_close_();
}

/* The row of the keyboard goes, and the next one takes its place; its key is read when the list is as far as the model. */
static void test_rows_keyboard_goes_on(void)
{
    uint32_t how, nth;
    LNV_REQUIRE(rw_open_(RW_FIXED));
    for (how = 0u; how < RW_RESET; ++how) {
        for (nth = 0u; nth <= 2u; ++nth) { /* 0: nothing else happens */
            uint64_t next;
            rw_go_to_(5u);
            next = rw_.row[6].key;
            rw_.place = RW_KEY;
            rw_.nth = nth;
            rw_.how = how;
            rw_.at = 2u;
            rw_change_(RW_REMOVE, 5u);
            rw_step_();
            rw_rest_();
            rw_change_(RW_RESET, 0u);
            rw_rest_();
            LNV_REQUIRE(rw_find_(next) + 1u < rw_.rows);
            next = rw_.row[rw_find_(next) + 1u].key;
            rw_press_(LNV_KEY_DOWN, 0u);
            rw_expect_(rw_find_(next), 1u, LNV_LIST_NO_INDEX);
            rw_matches_(true);
            if (!lnv_test_current_failed()) continue;
            printf("  change %u when asked for the key %u\n", (unsigned)how, (unsigned)nth);
            return;
        }
    }

    /* A row comes while the keys are asked for, those of the two rows that are still selected and that of the keyboard, and all are
     * turned round before the next update. The key that the model gave last is that of another row, to which the keyboard does not
     * go: it starts at the first one. */
    for (nth = 1u; nth <= 3u; ++nth) {
        static const uint32_t rows[] = {5u, 8u, 9u};
        rw_go_to_(5u);
        rw_select_(rows, 3u);
        rw_.place = RW_KEY;
        rw_.nth = nth;
        rw_.how = RW_INSERT;
        rw_.at = 2u;
        rw_change_(RW_REMOVE, 5u);
        LNV_CHECK_EQ_U64(rw_.nth, 0u);
        rw_change_(RW_RESET, 0u);
        rw_rest_();
        rw_press_(LNV_KEY_DOWN, 0u);
        rw_expect_(0u, 1u, LNV_LIST_NO_INDEX);
        rw_matches_(true);
        if (!lnv_test_current_failed()) continue;
        printf("  turned round after the key %u\n", (unsigned)nth);
        return;
    }
    rw_close_();
}

/* The first row in view stays there when the rows are turned round at once after another change, and the next one does if it has
 * gone with that. */
static void test_rows_anchor_goes_on(void)
{
    uint32_t way;
    for (way = 0u; way < 5u; ++way) {
        LnvValue at;
        uint64_t first;
        LNV_REQUIRE(rw_open_(RW_FIXED));
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(rw_.ui, rw_.view, 20u, LNV_LIST_SCROLL_START, false));
        rw_rest_();
        first = rw_.row[way < 2u ? 20u : way == 2u ? 21u : way == 3u ? 22u : 25u].key;
        if (way == 0u) rw_change_(RW_INSERT, 3u);
        else if (way == 1u) rw_change_(RW_REMOVE, 3u);
        else if (way == 2u) rw_change_(RW_REMOVE, 20u);
        else if (way == 3u) rw_change_(RW_MOVE, 20u); /* both this one and the next */
        if (way == 4u) { /* and those around it */
            memmove(&rw_.row[15], &rw_.row[25], (rw_.rows - 25u) * sizeof(rw_.row[0]));
            rw_.rows -= 10u;
            rw_tell_(LNV_LIST_CHANGE_REMOVE, 15u, 10u, 0u);
        }
        rw_change_(RW_RESET, 0u);
        rw_rest_();
        LNV_CHECK_OK(lnv_node_get(rw_.ui, rw_.view, LNV_PROP_SCROLL_OFFSET, &at));
        LNV_CHECK_EQ_U64((uint32_t)(at.u.vec2.y / RW_ROW_H + 0.5f), rw_find_(first));
        rw_close_();
        if (!lnv_test_current_failed()) continue;
        printf("  way %u\n", (unsigned)way);
        return;
    }

    /* The list is scrolled, a row comes while others are filled, and all are turned round before the next update: which row is the
     * first one is not known, so the list stays where it is, and does not go to another row. */
    LNV_REQUIRE(rw_open_(RW_FIXED));
    for (way = 0u; way < 2u; ++way) {
        LnvValue at;
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(rw_.ui, rw_.view, 5u, LNV_LIST_SCROLL_START, false));
        rw_rest_();
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(rw_.ui, rw_.view, 20u, LNV_LIST_SCROLL_START, false));
        rw_.place = way == 0u ? RW_BIND : RW_UNBIND;
        rw_.nth = 1u;
        rw_.how = RW_INSERT;
        rw_.at = 0u;
        rw_step_();
        LNV_CHECK_EQ_U64(rw_.nth, 0u);
        rw_change_(RW_RESET, 0u);
        rw_rest_();
        LNV_CHECK_OK(lnv_node_get(rw_.ui, rw_.view, LNV_PROP_SCROLL_OFFSET, &at));
        LNV_CHECK_EQ_U64((uint32_t)(at.u.vec2.y / RW_ROW_H + 0.5f), 20u);
        rw_cells_match_();
    }
    rw_close_();
}

/* The model changes while a row is filled, and in the same update the user selects rows by what is in view: they are selected. After
 * a RESET the rows that were in view are none any more, so that a click does nothing, and the keyboard goes on from its row. */
static void test_rows_clicked_while_ahead(void)
{
    uint32_t way, how;
    uint64_t first;
    LNV_REQUIRE(rw_open_(RW_FIXED));
    for (way = 0u; way < RW_EVENTS; ++way) {
        for (how = 0u; how < RW_CHANGES; ++how) {
            rw_go_to_(5u);
            first = rw_.row[5].key;
            rw_change_(RW_UPDATE, 4u);
            rw_.place = RW_BIND;
            rw_.nth = 1u;
            rw_.how = how;
            rw_.at = 0u;
            rw_select_by_(way);
            rw_step_();
            LNV_CHECK_EQ_U64(rw_.nth, 0u);
            if (way == RW_BY_ALL) rw_expect_(1u, rw_.rows - 1u, 0u); /* with a new one */
            else if (how == RW_RESET) rw_expect_(rw_find_(first) + (way == RW_BY_ARROW ? 1u : 0u), 1u, LNV_LIST_NO_INDEX);
            rw_matches_(true);
            if (!lnv_test_current_failed()) continue;
            printf("  selected in the way %u, change %u\n", (unsigned)way, (unsigned)how);
            return;
        }
    }
    rw_close_();
}

/* The delegate is another one, and nothing has been laid out since: what the model says is taken in at once, as always. */
static void test_rows_change_after_delegate(void)
{
    const uint32_t *is = rw_is_;
    LNV_REQUIRE(rw_open_(RW_FIXED));
    rw_select_(rw_some_, 3u);
    LNV_CHECK_OK(rw_give_delegate_());
    rw_change_(RW_INSERT, 0u);
    LNV_CHECK_EQ_U64(rw_selected_rows_(rw_is_), 3u);
    LNV_CHECK_EQ_U64(is[0], 4u);
    LNV_CHECK_EQ_U64(is[1], 9u);
    LNV_CHECK_EQ_U64(is[2], 10u);
    rw_matches_(true);
    rw_close_();
}

/* The application changes the model while a row is filled, and selects rows there. After a RESET they are those that have these
 * numbers in the model. After the others the list counts them as it did before; whichever they are, it knows their keys. */
static void test_rows_selected_while_ahead(void)
{
    static const uint32_t shift[] = {1u, UINT32_MAX, 0u, 0u}; /* that of the last one of them when the list has taken it in */
    uint32_t how;
    LNV_REQUIRE(rw_open_(RW_FIXED));
    for (how = RW_INSERT; how <= RW_RESET; ++how) {
        rw_go_to_(5u);
        rw_change_(RW_UPDATE, 4u);
        rw_.place = RW_BIND;
        rw_.nth = 1u;
        rw_.how = how;
        rw_.at = 0u;
        rw_.selects = true;
        rw_step_();
        rw_.selects = false;
        LNV_CHECK_EQ_U64(rw_.nth, 0u);
        rw_rest_();
        if (how != RW_RESET) {
            rw_.said_primary += shift[how];
            rw_expect_these_();
        }
        LNV_CHECK_EQ_U64(rw_.selections, 3u);
        rw_matches_(true);
        if (!lnv_test_current_failed()) continue;
        printf("  change %u\n", (unsigned)how);
        return;
    }
    rw_close_();
}

/* A change of no rows makes the list read them all again; what the model says right after it is in that already. */
static void test_rows_change_of_none(void)
{
    static const uint32_t rows[] = {1u, 4u, 9u};
    uint32_t kind, how;
    for (kind = 0u; kind < RW_VIEWS; ++kind) {
        LNV_REQUIRE(rw_open_(kind));
        for (how = 0u; how < RW_CHANGES && !lnv_test_current_failed(); ++how) {
            rw_select_(rows, 3u);
            rw_rest_();
            rw_.nothing = true;
            rw_.place = RW_BIND;
            rw_.nth = 2u;
            rw_.how = how;
            rw_.at = 3u;
            LNV_CHECK_OK(rw_give_delegate_());
            rw_step_();
            LNV_CHECK_EQ_U64(rw_.nth, 0u);
            rw_.nothing = false;
            rw_matches_(true);
            if (lnv_test_current_failed()) printf("  view %u, change %u\n", (unsigned)kind, (unsigned)how);
        }
        rw_close_();
        if (lnv_test_current_failed()) return;
    }
}

/* A key may be 0 as well as any other number. */
static void test_rows_key_of_zero(void)
{
    static const uint32_t rows[] = {4u, 9u};
    uint32_t kind;
    for (kind = 0u; kind < RW_VIEWS; ++kind) {
        LNV_REQUIRE(rw_open_(kind));
        rw_.row[kind == RW_TABLE ? 9u : 4u].key = 0u;
        rw_tell_(LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        rw_rest_();
        rw_select_(rows, 2u);
        rw_matches_(true);
        rw_close_();
        if (!lnv_test_current_failed()) continue;
        printf("  view %u\n", (unsigned)kind);
        return;
    }
}

/* KI-2095: multiple model mutations including RESET triggered from item_key during click
 * must never select an unrelated third row. */
static void test_rows_item_key_multi_change_reset(void)
{
    uint32_t round, wrong = 0u, fired = 0u;
    LNV_REQUIRE(rw_open_(RW_FIXED));
    rw_.seed = 0x2095C0DE12345678ull;

    /* 1. Deterministic: INSERT then nested RESET inside item_key while clicking row 7. */
    {
        uint64_t old_key, clicked_key;
        uint32_t sel_cnt, i;
        LNV_CHECK_OK(lnv_node_set_enum(rw_.ui, rw_.view, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_SINGLE));
        rw_go_to_(5u);
        rw_rest_();
        old_key = rw_.row[5].key;
        clicked_key = rw_.row[7].key;
        rw_.place = RW_KEY;
        rw_.odds = 1u; /* fire on EVERY item_key call while left > 0 */
        rw_.left = 2u;
        rw_click_(7u, 0u);
        rw_step_();
        rw_rest_();
        rw_.odds = 0u;
        rw_.left = 0u;
        sel_cnt = rw_selected_rows_(rw_is_);
        for (i = 0u; i < sel_cnt; ++i) {
            uint64_t k = rw_.row[rw_is_[i]].key;
            if (k != old_key && k != clicked_key) wrong++;
        }
    }

    /* 2. 600 random histories where item_key mutates 2..4 times (forced to include RESET). */
    for (round = 0u; round < 600u; ++round) {
        uint64_t old_key, clicked_key;
        uint32_t sel_cnt, i;
        bool bad = false;
        LNV_CHECK_OK(lnv_node_set_enum(rw_.ui, rw_.view, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_SINGLE));
        rw_go_to_(5u);
        rw_rest_();
        old_key = rw_.row[5].key;
        clicked_key = rw_.row[7].key;
        rw_.before = (round & 1u) != 0u;
        rw_.place = RW_KEY;
        rw_.odds = 1u + rw_rnd_(2u);
        rw_.left = 2u + rw_rnd_(3u);
        rw_.done[RW_KEY] = 0u;
        rw_click_(7u, 0u);
        rw_step_();
        rw_rest_();
        rw_.odds = 0u;
        rw_.left = 0u;
        if (rw_.done[RW_KEY] >= 2u) fired++;
        sel_cnt = rw_selected_rows_(rw_is_);
        for (i = 0u; i < sel_cnt; ++i) {
            uint64_t k = rw_.row[rw_is_[i]].key;
            if (k != old_key && k != clicked_key) bad = true;
        }
        if (bad) wrong++;
    }
    printf("  KI-2095 item_key multi-change: fired=%u wrong=%u / 600\n", (unsigned)fired, (unsigned)wrong);
    LNV_CHECK(fired > 100u);
    LNV_CHECK_EQ_U64(wrong, 0u);

    /* 3. Same invariant under keyboard navigation (arrow down from row 5 -> row 6) and multi-select click. */
    wrong = 0u;
    fired = 0u;
    for (round = 0u; round < 200u; ++round) {
        uint64_t old_key, target_key;
        uint32_t sel_cnt, i;
        bool bad = false;
        const bool multi = (round & 1u) != 0u;
        LNV_CHECK_OK(lnv_node_set_enum(rw_.ui, rw_.view, LNV_PROP_SELECTION_MODE,
                                       multi ? LNV_PROP_SELECTION_MODE_MULTIPLE : LNV_PROP_SELECTION_MODE_SINGLE));
        rw_go_to_(5u);
        rw_rest_();
        old_key = rw_.row[5].key;
        target_key = rw_.row[multi ? 7u : 6u].key;
        rw_.before = (round & 2u) != 0u;
        rw_.place = RW_KEY;
        rw_.odds = 1u + rw_rnd_(2u);
        rw_.left = 2u + rw_rnd_(3u);
        rw_.done[RW_KEY] = 0u;
        if (multi) rw_click_(7u, LNV_MOD_CTRL);
        else rw_press_(LNV_KEY_DOWN, 0u);
        rw_step_();
        rw_rest_();
        rw_.odds = 0u;
        rw_.left = 0u;
        if (rw_.done[RW_KEY] >= 2u) fired++;
        sel_cnt = rw_selected_rows_(rw_is_);
        for (i = 0u; i < sel_cnt; ++i) {
            uint64_t k = rw_.row[rw_is_[i]].key;
            if (k != old_key && k != target_key) bad = true;
        }
        if (bad) wrong++;
    }
    printf("  KI-2095 item_key multi-change (arrow/multi): fired=%u wrong=%u / 200\n", (unsigned)fired, (unsigned)wrong);
    LNV_CHECK(fired > 30u);
    LNV_CHECK_EQ_U64(wrong, 0u);
    rw_close_();
}

LNV_TEST_SUITE(ui_widget_rows) = {
    {"ui.pro.rows_key_of_zero", test_rows_key_of_zero},
    {"ui.pro.rows_change_of_none", test_rows_change_of_none},
    {"ui.pro.rows_change_in_every_call", test_rows_change_in_every_call},
    {"ui.pro.rows_change_at_random", test_rows_change_at_random},
    {"ui.pro.rows_change_while_selected", test_rows_change_while_selected},
    {"ui.pro.rows_keyboard_goes_on", test_rows_keyboard_goes_on},
    {"ui.pro.rows_selected_while_ahead", test_rows_selected_while_ahead},
    {"ui.pro.rows_clicked_while_ahead", test_rows_clicked_while_ahead},
    {"ui.pro.rows_change_after_delegate", test_rows_change_after_delegate},
    {"ui.pro.rows_more_than_keys", test_rows_more_than_keys},
    {"ui.pro.rows_come_back", test_rows_come_back},
    {"ui.pro.rows_anchor_goes_on", test_rows_anchor_goes_on},
    {"ui.pro.rows_item_key_multi_change_reset", test_rows_item_key_multi_change_reset},
};
LNV_TEST_SUITE_COUNT(ui_widget_rows);
