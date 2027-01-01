/*
 * The window in one block, for a reader that asks on another thread (RFC-0059 §3, Android): src/app/a11y_shot.c, which needs no system.
 * SPDX-License-Identifier: MIT
 */
#include "../../src/app/a11y_shot.h"
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"
#include "reader_list.h"
#include "widgets/picker_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SH_SCALE 2.0f

/* As Java has it: a copy of the block, which stays as it is. */
typedef struct Sh {
    PkUi f;
    LnvA11yShots_ s;
    LnvA11yTell_ tell;
    char *block;
    size_t size;
    uint32_t given;                     /* how many */
    int64_t ns;
} Sh;

static bool sh_open(Sh *t)
{
    memset(t, 0, sizeof(*t));
    if (!pk_open(&t->f, false)) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(t->f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    LNV_CHECK_OK(lnv_ui_register_widget_text_area(t->f.ui));
    lnv_a11y_shots_init_(&t->s, t->f.ui, &t->f.tr.iface);
    t->ns = 5 * LNV_NS_PER_SEC;
    return true;
}

static void sh_close(Sh *t)
{
    free(t->block);
    lnv_a11y_shots_destroy_(&t->s);
    pk_close(&t->f);
}

/* One frame, `ms` after the last one. */
static void sh_step(Sh *t, uint32_t ms)
{
    t->ns += (int64_t)ms * LNV_NS_PER_MS;
    pk_step(&t->f);
    lnv_a11y_shots_update_(&t->s, t->ns, SH_SCALE, &t->tell);
    if ((t->tell.what & LNV_A11Y_TELL_BLOCK_) == 0u) return;
    free(t->block);
    t->size = t->s.block.len;
    t->block = (char *)malloc(t->size);
    if (t->block != NULL) memcpy(t->block, t->s.block.data, t->size);
    t->given += 1u;
}

static LnvA11yShotHead_ sh_head(const Sh *t)
{
    LnvA11yShotHead_ h;
    memset(&h, 0, sizeof(h));
    if (t->block != NULL && t->size >= sizeof(h)) memcpy(&h, t->block, sizeof(h));
    return h;
}

static LnvA11yShotNode_ sh_at(const Sh *t, uint32_t i)
{
    LnvA11yShotNode_ n;
    memset(&n, 0, sizeof(n));
    if (i < sh_head(t).count) memcpy(&n, t->block + sizeof(LnvA11yShotHead_) + i * sizeof(n), sizeof(n));
    return n;
}

/* The text at `at` is `want`. */
static bool sh_says(const Sh *t, uint32_t at, const char *want)
{
    uint32_t size;
    if (at == 0u) return want[0] == '\0';
    if (at + sizeof(size) > t->size) return false;
    memcpy(&size, t->block + at, sizeof(size));
    return size <= t->size - at - sizeof(size) && size == strlen(want) && memcmp(t->block + at + sizeof(size), want, size) == 0;
}

/* The one with that name; a zero one, whose number is 0, if there is none. */
static LnvA11yShotNode_ sh_named(const Sh *t, const char *name)
{
    LnvA11yShotNode_ none;
    uint32_t i;
    for (i = 0u; i < sh_head(t).count; ++i) {
        const LnvA11yShotNode_ n = sh_at(t, i);
        if (n.name != 0u && sh_says(t, n.name, name)) return n;
    }
    memset(&none, 0, sizeof(none));
    return none;
}

static uint32_t sh_place(const Sh *t, uint32_t number)
{
    uint32_t i;
    for (i = 0u; i < sh_head(t).count && sh_at(t, i).number != number; ++i) { }
    return i;
}

static LnvNode sh_add(Sh *t, LnvWidgetClassId id, LnvNode parent, const char *text)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(t->f.ui, id, &n));
    if (text != NULL) LNV_CHECK_OK(lnv_node_set_string(t->f.ui, n, id == LNV_WIDGET_TEXT || id == LNV_WIDGET_BUTTON ? LNV_PROP_TEXT : LNV_PROP_ACCESSIBLE_NAME, text));
    LNV_CHECK_OK(lnv_node_append(t->f.ui, parent, n));
    return n;
}

static LnvNode sh_root(Sh *t) { return lnv_ui_root(t->f.ui); }

static void sh_size(Sh *t, LnvNode n, float w, float h)
{
    LNV_CHECK_OK(lnv_node_set_length(t->f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(t->f.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
}

static bool sh_text_is(Sh *t, LnvNode n, const char *want)
{
    const char *text = lnv_node_get_string(t->f.ui, n, LNV_PROP_TEXT, NULL);
    return strcmp(text != NULL ? text : "", want) == 0;
}

static uint64_t sh_used(Sh *t)
{
    LnvAllocStats a;
    lnv_tracking_allocator_stats(&t->f.tr, &a);
    return a.live_bytes;
}

static bool sh_ask(Sh *t, uint32_t number, int32_t what, int32_t from, int32_t to)
{
    LnvA11yAsk_ a;
    memset(&a, 0, sizeof(a));
    a.number = number;
    a.what = what;
    a.from = from;
    a.to = to;
    return lnv_a11y_shots_do_(&t->s, &a);
}

/* ==== What is in it =========================================================================== */

static void test_what_is_said(void)
{
    Sh t;
    LnvNode n;
    LnvA11yShotNode_ s;
    LnvA11yShotHead_ head;
    if (!sh_open(&t)) return;
    n = sh_add(&t, LNV_WIDGET_TEXT, sh_root(&t), "Title");
    LNV_CHECK_OK(lnv_node_set_int(t.f.ui, n, LNV_PROP_ACCESSIBLE_HEADING, 1));
    n = sh_add(&t, LNV_WIDGET_BUTTON, sh_root(&t), "Save");
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, n, LNV_PROP_ACCESSIBLE_DESCRIPTION, "on the disk"));
    n = sh_add(&t, LNV_WIDGET_SWITCH, sh_root(&t), "Lamp");
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, n, LNV_PROP_CHECKED, true));
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, n, LNV_PROP_ENABLED, false));
    n = sh_add(&t, LNV_WIDGET_CHECK_BOX, sh_root(&t), "All songs");
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, n, LNV_PROP_INDETERMINATE, true));
    n = sh_add(&t, LNV_WIDGET_RADIO_BUTTON, sh_root(&t), "Red");
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, n, LNV_PROP_CHECKED, true));
    n = sh_add(&t, LNV_WIDGET_SLIDER, sh_root(&t), "Volume");
    LNV_CHECK_OK(lnv_node_set_float(t.f.ui, n, LNV_PROP_MAX, 50.0f));
    LNV_CHECK_OK(lnv_node_set_float(t.f.ui, n, LNV_PROP_VALUE, 10.0f));
    n = sh_add(&t, LNV_WIDGET_TEXT_FIELD, sh_root(&t), "Name");
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, n, LNV_PROP_TEXT, "a\xF0\x9F\x98\x80\xE4\xB8\xAD" "b"));      /* one, two and one unit */
    LNV_CHECK_OK(lnv_node_focus(t.f.ui, n, LNV_FOCUS_TAB));
    n = sh_add(&t, LNV_WIDGET_TEXT_FIELD, sh_root(&t), "Secret");
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, n, LNV_PROP_PASSWORD, true));
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, n, LNV_PROP_TEXT, "hunter2"));
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);
    LNV_CHECK(t.tell.what == (LNV_A11Y_TELL_BLOCK_ | LNV_A11Y_TELL_TREE_));
    LNV_CHECK_EQ_U64(sh_head(&t).format, LNV_A11Y_SHOT_FORMAT_);
    LNV_CHECK_EQ_U64(sh_head(&t).count, 8u);
    head = sh_head(&t);
    LNV_CHECK(sh_says(&t, head.words[0], "Move up") && sh_says(&t, head.words[1], "Move down"));
    LNV_CHECK(sh_says(&t, head.words[2], "Link") && sh_says(&t, head.words[3], "Tab"));

    s = sh_named(&t, "Title");
    LNV_CHECK(s.kind == LNV_A11Y_IS_TEXT_ && s.up == -1 && s.from == -1);
    LNV_CHECK_EQ_U64(s.flags & ~LNV_A11Y_CAN_SHOW_, LNV_A11Y_SEEN_ | LNV_A11Y_STOP_ | LNV_A11Y_HEADING_);
    s = sh_named(&t, "Save");
    LNV_CHECK(s.kind == LNV_A11Y_IS_BUTTON_ && sh_says(&t, s.hint, "on the disk") && s.value == 0u);
    LNV_CHECK_EQ_U64(s.flags & (LNV_A11Y_CAN_CLICK_ | LNV_A11Y_CAN_FOCUS_ | LNV_A11Y_HEADING_ | LNV_A11Y_CHECKABLE_), LNV_A11Y_CAN_CLICK_ | LNV_A11Y_CAN_FOCUS_);
    s = sh_named(&t, "Lamp");
    LNV_CHECK(s.kind == LNV_A11Y_IS_SWITCH_);
    LNV_CHECK_EQ_U64(s.flags & (LNV_A11Y_CHECKABLE_ | LNV_A11Y_CHECKED_ | LNV_A11Y_DISABLED_ | LNV_A11Y_CAN_CLICK_ | LNV_A11Y_CAN_FOCUS_),
                     LNV_A11Y_CHECKABLE_ | LNV_A11Y_CHECKED_ | LNV_A11Y_DISABLED_);
    s = sh_named(&t, "All songs");                                      /* Android and iOS only know yes and no: the third is said */
    LNV_CHECK(s.kind == LNV_A11Y_IS_CHECK_BOX_ && sh_says(&t, s.value, "Partly checked"));
    LNV_CHECK_EQ_U64(s.flags & (LNV_A11Y_CHECKABLE_ | LNV_A11Y_CHECKED_ | LNV_A11Y_MIXED_), LNV_A11Y_CHECKABLE_ | LNV_A11Y_MIXED_);
    s = sh_named(&t, "Red");
    LNV_CHECK(s.kind == LNV_A11Y_IS_RADIO_ && (s.flags & (LNV_A11Y_CHECKED_ | LNV_A11Y_SELECTED_)) == LNV_A11Y_CHECKED_);
    s = sh_named(&t, "Volume");
    LNV_CHECK(s.kind == LNV_A11Y_IS_SLIDER_ && sh_says(&t, s.value, "20%") && s.low == 0.0f && s.high == 50.0f && s.now == 10.0f);
    LNV_CHECK_EQ_U64(s.flags & (LNV_A11Y_HAS_RANGE_ | LNV_A11Y_CAN_SET_ | LNV_A11Y_CAN_MORE_ | LNV_A11Y_CAN_LESS_),
                     LNV_A11Y_HAS_RANGE_ | LNV_A11Y_CAN_SET_ | LNV_A11Y_CAN_MORE_ | LNV_A11Y_CAN_LESS_);
    s = sh_named(&t, "Name");
    LNV_CHECK(s.kind == LNV_A11Y_IS_EDIT_ && sh_says(&t, s.value, "a\xF0\x9F\x98\x80\xE4\xB8\xAD" "b") && s.from >= 0 && s.to >= s.from && s.to <= 5);
    LNV_CHECK_EQ_U64(s.flags & (LNV_A11Y_CAN_WRITE_ | LNV_A11Y_CAN_CLICK_ | LNV_A11Y_FOCUSED_ | LNV_A11Y_PASSWORD_ | LNV_A11Y_LINES_),
                     LNV_A11Y_CAN_WRITE_ | LNV_A11Y_CAN_CLICK_ | LNV_A11Y_FOCUSED_);
    s = sh_named(&t, "Secret");
    LNV_CHECK((s.flags & LNV_A11Y_PASSWORD_) != 0u && s.from == -1);
    LNV_CHECK(sh_says(&t, s.value, "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"));
    {
        size_t i;
        for (i = 0u; i + 6u <= t.size; ++i) if (memcmp(t.block + i, "hunter", 6u) == 0) break;
        LNV_CHECK(i + 6u > t.size);                                     /* nowhere */
    }
    sh_close(&t);
}

/* What is selected, in UTF-16, and the way back. */
static void test_a_selection(void)
{
    Sh t;
    LnvNode n;
    LnvA11yShotNode_ s;
    LnvSemanticInfo info;
    if (!sh_open(&t)) return;
    n = sh_add(&t, LNV_WIDGET_TEXT_FIELD, sh_root(&t), "Name");
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, n, LNV_PROP_TEXT, "a\xF0\x9F\x98\x80\xE4\xB8\xAD" "b"));
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);
    LNV_CHECK(sh_ask(&t, sh_named(&t, "Name").number, LNV_A11Y_DO_MARK_, 3, 4));    /* the third character: after one byte and four */
    info = pk_info(&t.f, n, 0u);
    LNV_CHECK(info.text_sel_start == 5u && info.text_sel_end == 8u);
    sh_step(&t, 200u);
    s = sh_named(&t, "Name");
    LNV_CHECK(s.from == 3 && s.to == 4);
    LNV_CHECK(sh_ask(&t, s.number, LNV_A11Y_DO_MARK_, 5, 1));            /* the wrong way round is no other one */
    info = pk_info(&t.f, n, 0u);
    LNV_CHECK(info.text_sel_start == 1u && info.text_sel_end == 9u);
    LNV_CHECK(sh_ask(&t, s.number, LNV_A11Y_DO_MARK_, 99, 99));
    info = pk_info(&t.f, n, 0u);
    LNV_CHECK(info.text_sel_start == 9u && info.text_sel_end == 9u);
    LNV_CHECK(!sh_ask(&t, s.number, LNV_A11Y_DO_MARK_, -1, 2));

    /* Of several lines, and one that can only be read. */
    n = sh_add(&t, LNV_WIDGET_TEXT_AREA, sh_root(&t), "Letter");
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, n, LNV_PROP_TEXT, "\xE4\xB8\xAD\n\xF0\x9F\x98\x80z"));
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, n, LNV_PROP_READ_ONLY, true));
    sh_step(&t, 200u);
    s = sh_named(&t, "Letter");
    LNV_CHECK(s.kind == LNV_A11Y_IS_EDIT_ && (s.flags & (LNV_A11Y_LINES_ | LNV_A11Y_CAN_WRITE_)) == LNV_A11Y_LINES_);
    LNV_CHECK(sh_ask(&t, s.number, LNV_A11Y_DO_MARK_, 2, 4));
    info = pk_info(&t.f, n, 0u);
    LNV_CHECK(info.text_sel_start == 4u && info.text_sel_end == 8u);
    sh_step(&t, 200u);
    s = sh_named(&t, "Letter");
    LNV_CHECK(s.from == 2 && s.to == 4);
    sh_close(&t);
}

/* A list is around its rows; what only holds things together is not there; and a row that cannot be seen says so. */
static void test_what_is_around(void)
{
    static RdModel m;
    Sh t;
    LnvNode list, column, scroll, inner, last;
    LnvA11yShotNode_ row, around, s;
    if (!sh_open(&t)) return;
    column = sh_add(&t, LNV_WIDGET_COLUMN, sh_root(&t), NULL);
    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_LIST_VIEW, &list));
    rd_fill(t.f.ui, list, &m, 100u);
    LNV_CHECK_OK(lnv_node_append(t.f.ui, column, list));
    scroll = sh_add(&t, LNV_WIDGET_SCROLL_VIEW, column, NULL);
    sh_size(&t, scroll, 200.0f, 100.0f);
    inner = sh_add(&t, LNV_WIDGET_COLUMN, scroll, NULL);
    sh_size(&t, sh_add(&t, LNV_WIDGET_BUTTON, inner, "High"), 100.0f, 80.0f);
    sh_size(&t, sh_add(&t, LNV_WIDGET_BUTTON, inner, "Half"), 100.0f, 80.0f);
    last = sh_add(&t, LNV_WIDGET_BUTTON, inner, "Low");
    sh_size(&t, last, 100.0f, 80.0f);
    sh_add(&t, LNV_WIDGET_SCROLL_VIEW, column, NULL);                    /* nothing in it: nothing */
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, sh_add(&t, LNV_WIDGET_LIST_VIEW, column, NULL), LNV_PROP_FOCUSABLE, false));
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);
    sh_step(&t, 200u);

    row = sh_named(&t, "row 2");
    LNV_CHECK(row.number != 0u && row.up >= 0);
    LNV_CHECK(row.place == 2u && row.places == 100u);
    around = sh_at(&t, (uint32_t)row.up);
    LNV_CHECK(around.kind == LNV_A11Y_IS_LIST_ && around.up == -1 && around.places == 100u && (around.flags & LNV_A11Y_STOP_) == 0u);
    LNV_CHECK_EQ_U64(around.flags & (LNV_A11Y_CAN_FORWARD_ | LNV_A11Y_CAN_BACK_ | LNV_A11Y_ACROSS_), LNV_A11Y_CAN_FORWARD_);
    LNV_CHECK(around.scroll == 0 && around.scroll_most > (int32_t)((100.0f * 40.0f - 200.0f) * SH_SCALE) && around.scroll_most < 8000);
    LNV_CHECK(row.bottom - row.top == 80 && row.top == around.top + 2 + 80 && row.left == 2);         /* the list has a border */

    s = sh_named(&t, "High");
    around = sh_at(&t, (uint32_t)s.up);
    LNV_CHECK(around.kind == LNV_A11Y_IS_SCROLL_ && (around.flags & LNV_A11Y_CAN_FORWARD_) != 0u);
    LNV_CHECK((s.flags & LNV_A11Y_SEEN_) != 0u && s.bottom - s.top == 160);
    s = sh_named(&t, "Half");
    LNV_CHECK((s.flags & LNV_A11Y_SEEN_) != 0u && s.bottom - s.top == 40 && s.bottom == around.bottom);       /* the part of it that is seen */
    s = sh_named(&t, "Low");
    LNV_CHECK((s.flags & LNV_A11Y_SEEN_) == 0u && s.bottom - s.top == 160 && s.top > around.bottom);          /* where it would be */

    LNV_CHECK(sh_ask(&t, s.number, LNV_A11Y_DO_SHOW_, 0, 0));
    sh_step(&t, 16u);
    sh_step(&t, 500u);
    sh_step(&t, 500u);
    s = sh_named(&t, "Low");
    around = sh_at(&t, (uint32_t)s.up);
    LNV_CHECK((s.flags & LNV_A11Y_SEEN_) != 0u && s.bottom - s.top == 160);
    LNV_CHECK_EQ_U64(around.flags & (LNV_A11Y_CAN_FORWARD_ | LNV_A11Y_CAN_BACK_), LNV_A11Y_CAN_BACK_);
    LNV_CHECK(around.scroll == around.scroll_most && around.scroll_most == 280);
    {
        uint32_t i, rolls = 0u, hollow = 0u;
        for (i = 0u; i < sh_head(&t).count; ++i) {
            s = sh_at(&t, i);
            rolls += s.kind == LNV_A11Y_IS_SCROLL_ ? 1u : 0u;
            if ((s.flags & LNV_A11Y_STOP_) == 0u && (i + 1u == sh_head(&t).count || sh_at(&t, i + 1u).up != (int32_t)i)) hollow += 1u;
        }
        LNV_CHECK_EQ_U64(rolls, 1u);
        LNV_CHECK_EQ_U64(hollow, 0u);
    }
    sh_close(&t);
}

/* The columns of a table: headings, which are buttons if they sort, and no rows. */
static void test_a_header(void)
{
    LnvTableColumnDesc cols[2];
    LnvNode table = {0u};
    LnvA11yShotNode_ s;
    Sh t;
    if (!sh_open(&t)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(t.f.ui, LNV_WIDGETS_PRO));
    cols[0] = cols[1] = lnv_table_column_desc_default();
    cols[0].column_id = 1u;
    cols[0].title_utf8 = "Name";
    cols[0].sortable = true;
    cols[1].column_id = 2u;
    cols[1].title_utf8 = "Size";
    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_TABLE_VIEW, &table));
    LNV_CHECK_OK(lnv_table_view_set_columns(t.f.ui, table, cols, 2u));
    LNV_CHECK_OK(lnv_node_append(t.f.ui, sh_root(&t), table));
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);
    sh_step(&t, 200u);
    s = sh_named(&t, "Name");
    LNV_CHECK(s.kind == LNV_A11Y_IS_BUTTON_ && s.places == 0u && s.up >= 0 && sh_at(&t, (uint32_t)s.up).kind == LNV_A11Y_IS_LIST_);
    LNV_CHECK_EQ_U64(s.flags & (LNV_A11Y_HEADING_ | LNV_A11Y_CAN_CLICK_ | LNV_A11Y_STOP_), LNV_A11Y_HEADING_ | LNV_A11Y_CAN_CLICK_ | LNV_A11Y_STOP_);
    LNV_CHECK(sh_ask(&t, s.number, LNV_A11Y_DO_CLICK_, 0, 0));
    sh_step(&t, 200u);
    s = sh_named(&t, "Name");
    LNV_CHECK(sh_says(&t, s.value, "Sorted ascending"));
    s = sh_named(&t, "Size");
    LNV_CHECK(s.kind == LNV_A11Y_IS_TEXT_ && s.value == 0u);
    LNV_CHECK_EQ_U64(s.flags & (LNV_A11Y_HEADING_ | LNV_A11Y_CAN_CLICK_), LNV_A11Y_HEADING_);
    sh_close(&t);
}

/* A dialog is all there is while it is open, and says that it is one. */
static void test_a_dialog(void)
{
    Sh t;
    LnvNode a, dialog = {0u};
    LnvA11yShotNode_ s;
    uint32_t i;
    if (!sh_open(&t)) return;
    a = sh_add(&t, LNV_WIDGET_BUTTON, sh_root(&t), "Open");
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);
    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_DIALOG, &dialog));
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, dialog, LNV_PROP_TITLE, "Really?"));
    sh_add(&t, LNV_WIDGET_BUTTON, dialog, "Yes");
    LNV_CHECK_OK(lnv_dialog_open(t.f.ui, dialog, a));
    sh_step(&t, 16u);                                                   /* it does not wait for the next tenth of a second */
    LNV_CHECK((t.tell.what & (LNV_A11Y_TELL_SCREEN_ | LNV_A11Y_TELL_BLOCK_ | LNV_A11Y_TELL_FOCUS_)) == (LNV_A11Y_TELL_SCREEN_ | LNV_A11Y_TELL_BLOCK_ | LNV_A11Y_TELL_FOCUS_));
    LNV_CHECK_EQ_U64(sh_named(&t, "Open").number, 0u);
    s = sh_at(&t, 0u);
    LNV_CHECK(s.kind == LNV_A11Y_IS_DIALOG_ && sh_says(&t, s.name, "Really?") && (s.flags & LNV_A11Y_STOP_) == 0u);
    s = sh_named(&t, "Yes");
    LNV_CHECK(s.number != 0u && s.up == 0 && sh_place(&t, t.tell.to) < sh_head(&t).count);
    lnv_dialog_close(t.f.ui, dialog, 0);
    t.tell.what = 0u;
    for (i = 0u; i < 60u && (t.tell.what & LNV_A11Y_TELL_SCREEN_) == 0u; ++i) sh_step(&t, 16u);
    LNV_CHECK((t.tell.what & LNV_A11Y_TELL_SCREEN_) != 0u && sh_named(&t, "Open").number != 0u);
    sh_close(&t);
}

/* ==== When ==================================================================================== */

/* Nobody listens: nothing is made, whatever happens. */
static void test_nobody_listens(void)
{
    Sh t;
    LnvNode a;
    uint32_t i;
    uint64_t used;
    if (!sh_open(&t)) return;
    a = sh_add(&t, LNV_WIDGET_BUTTON, sh_root(&t), "A");
    sh_step(&t, 16u);
    used = sh_used(&t);
    for (i = 0u; i < 100u; ++i) {
        LNV_CHECK_OK(lnv_node_set_string(t.f.ui, a, LNV_PROP_TEXT, i % 2u == 0u ? "B" : "A"));
        sh_step(&t, 16u);
        LNV_CHECK(t.tell.what == 0u && t.tell.again_ns == 0);
    }
    LNV_CHECK_EQ_U64(t.s.count, 0u);
    LNV_CHECK_EQ_U64(sh_used(&t), used);
    LNV_CHECK(!sh_ask(&t, 1u, LNV_A11Y_DO_CLICK_, 0, 0));
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);
    LNV_CHECK(t.s.count == 1u && t.given == 1u);
    lnv_a11y_shots_on_(&t.s, false);
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, a, LNV_PROP_TEXT, "C"));
    sh_step(&t, 500u);
    LNV_CHECK(t.s.count == 1u && t.tell.what == 0u);
    LNV_CHECK_EQ_U64(sh_used(&t), used);                           /* all of it is gone */
    lnv_a11y_shots_on_(&t.s, true);                                     /* and it comes back */
    sh_step(&t, 16u);
    LNV_CHECK(t.given == 2u && sh_named(&t, "C").number != 0u);
    sh_close(&t);
}

static void test_how_often(void)
{
    Sh t;
    LnvNode clock, box;
    uint32_t i, trees = 0u, before;
    if (!sh_open(&t)) return;
    clock = sh_add(&t, LNV_WIDGET_TEXT, sh_root(&t), "0");
    box = sh_add(&t, LNV_WIDGET_COLUMN, sh_root(&t), NULL);
    sh_add(&t, LNV_WIDGET_BUTTON, box, "Go");
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);
    LNV_CHECK_EQ_U64(t.given, 1u);

    /* Nothing changes: it is looked at ten times in a second, and nobody is told anything. */
    for (i = 0u; i < 100u; ++i) {
        sh_step(&t, 10u);
        LNV_CHECK(t.tell.what == 0u);
    }
    LNV_CHECK(t.s.count >= 9u && t.s.count <= 11u && t.given == 1u);

    /* Something moves for a second: no more than ten, and the service is only told when it has come to rest. */
    for (i = 0u; i < 100u; ++i) {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness = lnv_thickness(0.0f, (float)i, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(t.f.ui, box, LNV_PROP_MARGIN, &v));
        sh_step(&t, 10u);
        LNV_CHECK((t.tell.what & LNV_A11Y_TELL_TREE_) == 0u && t.tell.again_ns > 0);
    }
    LNV_CHECK(t.given >= 10u && t.given <= 12u);
    for (i = 0u; i < 30u; ++i) {
        sh_step(&t, 10u);
        if ((t.tell.what & LNV_A11Y_TELL_TREE_) != 0u) trees += 1u;
    }
    LNV_CHECK_EQ_U64(trees, 1u);
    LNV_CHECK(t.tell.again_ns < 100 * LNV_NS_PER_MS && sh_named(&t, "Go").top == 198);

    /* A clock: the block has it at once, but the service is told once in a second. */
    before = t.given;
    trees = 0u;
    for (i = 0u; i < 300u; ++i) {
        char text[16];
        (void)snprintf(text, sizeof(text), "%u", (unsigned)(1000u + i));
        LNV_CHECK_OK(lnv_node_set_string(t.f.ui, clock, LNV_PROP_TEXT, text));
        sh_step(&t, 10u);
        if ((t.tell.what & LNV_A11Y_TELL_TREE_) != 0u) trees += 1u;
        LNV_CHECK((t.tell.what & (LNV_A11Y_TELL_NAME_ | LNV_A11Y_TELL_SCREEN_ | LNV_A11Y_TELL_FOCUS_)) == 0u);
    }
    LNV_CHECK(t.given - before >= 27u && t.given - before <= 31u);
    LNV_CHECK(trees >= 2u && trees <= 4u);
    for (i = 0u; i < 120u && t.s.words_owed; ++i) {                      /* the last one too, with nothing more happening */
        LNV_CHECK(t.tell.again_ns > 0);
        sh_step(&t, 10u);
    }
    LNV_CHECK(!t.s.words_owed && sh_named(&t, "1299").number != 0u);

    /* The cursor is on it: then that is told every time. */
    LNV_CHECK(sh_ask(&t, sh_named(&t, "1299").number, LNV_A11Y_DO_ON_, 0, 0));
    sh_step(&t, 10u);
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, clock, LNV_PROP_TEXT, "noon"));
    sh_step(&t, 10u);
    LNV_CHECK((t.tell.what & (LNV_A11Y_TELL_NAME_ | LNV_A11Y_TELL_BLOCK_)) == (LNV_A11Y_TELL_NAME_ | LNV_A11Y_TELL_BLOCK_));
    LNV_CHECK_EQ_U64(t.tell.to, sh_named(&t, "noon").number);

    /* One more thing: the service hears of it with the next block. */
    sh_step(&t, 200u);
    sh_add(&t, LNV_WIDGET_BUTTON, box, "New");
    sh_step(&t, 110u);
    LNV_CHECK((t.tell.what & LNV_A11Y_TELL_TREE_) != 0u && sh_named(&t, "New").number != 0u);

    /* Something is done for the service: it does not wait. */
    sh_step(&t, 10u);
    before = t.s.count;
    (void)sh_ask(&t, sh_named(&t, "New").number, LNV_A11Y_DO_FOCUS_, 0, 0);
    sh_step(&t, 10u);
    LNV_CHECK(t.s.count == before + 1u && (sh_named(&t, "New").flags & LNV_A11Y_FOCUSED_) != 0u);
    sh_close(&t);
}

/* ==== What the service wants ================================================================== */

static void on_click(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    *(uint32_t *)user += 1u;
}

static void test_doing(void)
{
    static RdModel m;
    Sh t;
    LnvNode button, off, field, slider, list;
    LnvA11yAsk_ a;
    LnvA11yShotNode_ s;
    uint32_t clicks = 0u, number;
    if (!sh_open(&t)) return;
    button = sh_add(&t, LNV_WIDGET_BUTTON, sh_root(&t), "Go");
    LNV_CHECK_OK(lnv_node_on(t.f.ui, button, LNV_UI_EVENT_CLICK, 0u, on_click, &clicks, NULL));
    off = sh_add(&t, LNV_WIDGET_BUTTON, sh_root(&t), "Not now");
    LNV_CHECK_OK(lnv_node_on(t.f.ui, off, LNV_UI_EVENT_CLICK, 0u, on_click, &clicks, NULL));
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, off, LNV_PROP_ENABLED, false));
    field = sh_add(&t, LNV_WIDGET_TEXT_FIELD, sh_root(&t), "Name");
    slider = sh_add(&t, LNV_WIDGET_SLIDER, sh_root(&t), "Volume");
    LNV_CHECK_OK(lnv_node_set_float(t.f.ui, slider, LNV_PROP_MAX, 100.0f));
    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_LIST_VIEW, &list));
    rd_fill(t.f.ui, list, &m, 100u);
    LNV_CHECK_OK(lnv_node_append(t.f.ui, sh_root(&t), list));
    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);

    number = sh_named(&t, "Go").number;
    LNV_CHECK(sh_ask(&t, number, LNV_A11Y_DO_CLICK_, 0, 0) && clicks == 1u);
    LNV_CHECK(!sh_ask(&t, sh_named(&t, "Not now").number, LNV_A11Y_DO_CLICK_, 0, 0) && clicks == 1u);
    LNV_CHECK(!sh_ask(&t, number, LNV_A11Y_DO_OPEN_, 0, 0) && !sh_ask(&t, number, LNV_A11Y_DO_UP_, 0, 0));
    LNV_CHECK(!sh_ask(&t, number, 99, 0, 0) && !sh_ask(&t, 0u, LNV_A11Y_DO_CLICK_, 0, 0) && !sh_ask(&t, 0x7FFFFFFFu, LNV_A11Y_DO_CLICK_, 0, 0));

    /* A click on a field is how somebody begins to write. */
    number = sh_named(&t, "Name").number;
    LNV_CHECK(sh_ask(&t, number, LNV_A11Y_DO_CLICK_, 0, 0) && lnv_ui_focused(t.f.ui).id == field.id);
    memset(&a, 0, sizeof(a));
    a.number = number;
    a.what = LNV_A11Y_DO_WRITE_;
    a.text = "Ada and more";
    a.text_len = 3u;
    LNV_CHECK(lnv_a11y_shots_do_(&t.s, &a));
    LNV_CHECK(sh_text_is(&t, field, "Ada"));
    a.text = NULL;
    LNV_CHECK(lnv_a11y_shots_do_(&t.s, &a) && sh_text_is(&t, field, ""));
    LNV_CHECK(sh_ask(&t, number, LNV_A11Y_DO_BLUR_, 0, 0) && lnv_ui_focused(t.f.ui).id == 0u);
    LNV_CHECK(!sh_ask(&t, number, LNV_A11Y_DO_BLUR_, 0, 0));

    a.number = sh_named(&t, "Volume").number;
    a.what = LNV_A11Y_DO_SET_;
    a.value = 40.0f;
    LNV_CHECK(lnv_a11y_shots_do_(&t.s, &a) && lnv_node_get_float(t.f.ui, slider, LNV_PROP_VALUE) == 40.0f);
    a.value = NAN;
    LNV_CHECK(!lnv_a11y_shots_do_(&t.s, &a));
    LNV_CHECK(sh_ask(&t, a.number, LNV_A11Y_DO_MORE_, 0, 0) && lnv_node_get_float(t.f.ui, slider, LNV_PROP_VALUE) > 40.0f);
    LNV_CHECK(sh_ask(&t, a.number, LNV_A11Y_DO_LESS_, 0, 0) && lnv_node_get_float(t.f.ui, slider, LNV_PROP_VALUE) == 40.0f);

    /* The cursor in a list: the service scrolls by itself, a page is not turned for it. */
    s = sh_named(&t, "row 4");
    LNV_CHECK(sh_ask(&t, s.number, LNV_A11Y_DO_ON_, 0, 0) && t.s.tree.cursor == s.number);
    sh_step(&t, 500u);
    LNV_CHECK_EQ_INT(sh_at(&t, (uint32_t)sh_named(&t, "row 4").up).scroll, 0);
    LNV_CHECK(sh_ask(&t, 12345u, LNV_A11Y_DO_OFF_, 0, 0) && t.s.tree.cursor == s.number);
    number = sh_at(&t, (uint32_t)s.up).number;
    LNV_CHECK(sh_ask(&t, number, LNV_A11Y_DO_SCROLL_, 0, 1));
    LNV_CHECK(!sh_ask(&t, number, LNV_A11Y_DO_SCROLL_, 1, 0) && !sh_ask(&t, number, LNV_A11Y_DO_SCROLL_, 0, 0));
    sh_step(&t, 16u);
    sh_step(&t, 500u);
    sh_step(&t, 500u);
    {
        const int32_t down = sh_at(&t, sh_place(&t, number)).scroll;     /* nine tenths of what is seen */
        LNV_CHECK(down > 350 && down < 370);
    }
    LNV_CHECK(sh_ask(&t, t.s.tree.cursor, LNV_A11Y_DO_OFF_, 0, 0) && t.s.tree.cursor == 0u);
    lnv_node_destroy(t.f.ui, button);
    sh_step(&t, 200u);
    LNV_CHECK_EQ_U64(sh_named(&t, "Go").number, 0u);
    sh_close(&t);
}

/* Without memory the service keeps what it has, and gets the rest as soon as there is some. */
static void test_no_memory(void)
{
    uint32_t after;
    for (after = 0u; after < 30u; ++after) {
        static RdModel m;
        Sh t;
        LnvNode list, a;
        if (!sh_open(&t)) return;
        a = sh_add(&t, LNV_WIDGET_BUTTON, sh_root(&t), "Go");
        LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_LIST_VIEW, &list));
        rd_fill(t.f.ui, list, &m, 50u);
        LNV_CHECK_OK(lnv_node_append(t.f.ui, sh_root(&t), list));
        pk_step(&t.f);
        lnv_tracking_allocator_fail_after(&t.f.tr, (int64_t)after);
        lnv_a11y_shots_on_(&t.s, true);
        lnv_a11y_shots_update_(&t.s, t.ns, SH_SCALE, &t.tell);
        LNV_CHECK(t.tell.what == 0u || (t.tell.what & LNV_A11Y_TELL_BLOCK_) != 0u);
        LNV_CHECK(t.tell.what != 0u || !t.s.on || t.tell.again_ns > 0);
        lnv_tracking_allocator_fail_after(&t.f.tr, -1);
        lnv_a11y_shots_on_(&t.s, true);
        LNV_CHECK_OK(lnv_node_set_string(t.f.ui, a, LNV_PROP_TEXT, "Went"));
        sh_step(&t, 200u);
        sh_step(&t, 200u);
        LNV_CHECK(sh_named(&t, "Went").number != 0u && sh_named(&t, "row 5").number != 0u);

        /* The name of what is being heard changes: that is not told without the block that has the new one. */
        LNV_CHECK(sh_ask(&t, sh_named(&t, "Went").number, LNV_A11Y_DO_ON_, 0, 0));
        sh_step(&t, 200u);
        sh_step(&t, 200u);
        LNV_CHECK_OK(lnv_node_set_string(t.f.ui, a, LNV_PROP_TEXT, "Back"));
        pk_step(&t.f);
        t.ns += 2 * LNV_NS_PER_SEC;
        lnv_tracking_allocator_fail_after(&t.f.tr, (int64_t)after);
        lnv_a11y_shots_update_(&t.s, t.ns, SH_SCALE, &t.tell);
        lnv_tracking_allocator_fail_after(&t.f.tr, -1);
        LNV_CHECK(t.tell.what == 0u || (t.tell.what & LNV_A11Y_TELL_BLOCK_) != 0u);
        LNV_CHECK(t.tell.what != 0u || t.tell.again_ns > 0);
        sh_close(&t);
    }
}

/* KI-351: Android snapshot marks unchecked checkable buttons and menu items as LNV_A11Y_CHECKABLE_. */
static LnvResult sh_ki351_custom_sem_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LNV_UNUSED(self);
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_BUTTON;
    io_info->base.name = "Custom Pin";
    io_info->flags |= LNV_SEM_FLAG_CHECKABLE;
    return LNV_OK;
}

static void sh_ki351_noop_cmd_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static void test_checkable_button_and_menu_item(void)
{
    Sh t;
    LnvNode tb, menu, mi_plain, mi_chk, custom_btn;
    LnvCommand c_save = {0u}, c_wrap = {0u};
    LnvCommandDesc cd;
    LnvToolBarItemDesc tbi[2];
    LnvA11yShotNode_ s;
    if (!sh_open(&t)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(t.f.ui, LNV_WIDGETS_PRO));

    cd = lnv_command_desc_default();
    cd.name = "sh.save";
    cd.label = "Save";
    cd.execute = sh_ki351_noop_cmd_;
    LNV_CHECK_OK(lnv_ui_command_create(t.f.ui, &cd, &c_save));
    cd = lnv_command_desc_default();
    cd.name = "sh.wrap";
    cd.label = "Wrap";
    cd.execute = sh_ki351_noop_cmd_;
    cd.checkable = true;
    cd.checked = false;
    LNV_CHECK_OK(lnv_ui_command_create(t.f.ui, &cd, &c_wrap));

    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_TOOL_BAR, &tb));
    LNV_CHECK_OK(lnv_node_append(t.f.ui, sh_root(&t), tb));
    tbi[0] = lnv_tool_bar_item_desc_default();
    tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[0].command_name = "sh.save";
    tbi[1] = lnv_tool_bar_item_desc_default();
    tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
    tbi[1].command_name = "sh.wrap";
    LNV_CHECK_OK(lnv_tool_bar_set_items(t.f.ui, tb, tbi, 2u));

    {
        static LnvWidgetCallbacks cb_tbl;
        LnvWidgetClassDesc wcd;
        LnvWidgetClassId cid = 0u;
        memset(&cb_tbl, 0, sizeof(cb_tbl));
        cb_tbl.size = (uint32_t)sizeof(cb_tbl);
        cb_tbl.semantic_info = sh_ki351_custom_sem_;
        memset(&wcd, 0, sizeof(wcd));
        wcd.size = (uint32_t)sizeof(wcd);
        wcd.name = "ShKi351Toggle";
        wcd.semantic_role = LNV_ROLE_BUTTON;
        wcd.callbacks = &cb_tbl;
        LNV_CHECK_OK(lnv_ui_register_widget(t.f.ui, &wcd, &cid));
        LNV_CHECK_OK(lnv_node_create(t.f.ui, cid, &custom_btn));
        LNV_CHECK_OK(lnv_node_set_length(t.f.ui, custom_btn, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(t.f.ui, custom_btn, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
        LNV_CHECK_OK(lnv_node_append(t.f.ui, sh_root(&t), custom_btn));
    }

    lnv_a11y_shots_on_(&t.s, true);
    sh_step(&t, 16u);

    s = sh_named(&t, "Save");
    LNV_CHECK(s.number != 0u && (s.flags & LNV_A11Y_CHECKABLE_) == 0u);
    s = sh_named(&t, "Wrap");
    LNV_CHECK(s.number != 0u && (s.flags & (LNV_A11Y_CHECKABLE_ | LNV_A11Y_CHECKED_)) == LNV_A11Y_CHECKABLE_);
    s = sh_named(&t, "Custom Pin");
    LNV_CHECK(s.number != 0u && (s.flags & (LNV_A11Y_CHECKABLE_ | LNV_A11Y_CHECKED_)) == LNV_A11Y_CHECKABLE_);

    /* Open menu with a plain item and an unchecked checkable item. */
    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_MENU, &menu));
    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_MENU_ITEM, &mi_plain));
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, mi_plain, LNV_PROP_TEXT, "Run"));
    LNV_CHECK_OK(lnv_node_append(t.f.ui, menu, mi_plain));
    LNV_CHECK_OK(lnv_node_create(t.f.ui, LNV_WIDGET_MENU_ITEM, &mi_chk));
    LNV_CHECK_OK(lnv_node_set_string(t.f.ui, mi_chk, LNV_PROP_TEXT, "Rulers"));
    LNV_CHECK_OK(lnv_node_set_bool(t.f.ui, mi_chk, LNV_PROP_CHECKABLE, true));
    LNV_CHECK_OK(lnv_node_append(t.f.ui, menu, mi_chk));
    LNV_CHECK_OK(lnv_menu_open(t.f.ui, menu, tb, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
    sh_step(&t, 200u);

    s = sh_named(&t, "Run");
    LNV_CHECK(s.number != 0u && (s.flags & LNV_A11Y_CHECKABLE_) == 0u);
    s = sh_named(&t, "Rulers");
    LNV_CHECK(s.number != 0u && (s.flags & (LNV_A11Y_CHECKABLE_ | LNV_A11Y_CHECKED_)) == LNV_A11Y_CHECKABLE_);

    lnv_menu_close(t.f.ui, menu);
    lnv_node_destroy(t.f.ui, menu);
    sh_close(&t);
}

LNV_TEST_SUITE(ui_shot) = {
    {"ui.shot.what_is_said", test_what_is_said},
    {"ui.shot.a_selection", test_a_selection},
    {"ui.shot.what_is_around", test_what_is_around},
    {"ui.shot.a_header", test_a_header},
    {"ui.shot.a_dialog", test_a_dialog},
    {"ui.shot.nobody_listens", test_nobody_listens},
    {"ui.shot.how_often", test_how_often},
    {"ui.shot.doing", test_doing},
    {"ui.shot.no_memory", test_no_memory},
    {"ui.shot.checkable_button_and_menu_item", test_checkable_button_and_menu_item},
};
LNV_TEST_SUITE_COUNT(ui_shot);
