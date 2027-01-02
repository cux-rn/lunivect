/*
 * Lunivect UI tests: what a widget of an application tells a screen reader (ui_custom.h, RFC-0043 §8): that something has changed,
 * what is hidden from it (accessibleHidden), and the numbers of the parts.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_pro.h"
#include "ui_internal.h"
#include "widgets/picker_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AY_NONE LNV_PROP_ACCESSIBLE_HIDDEN_NONE
#define AY_SELF LNV_PROP_ACCESSIBLE_HIDDEN_SELF
#define AY_ALL LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE

/* ==== A class with rows, and a listener ====================================================== */

typedef struct AyRow_ { bool selected, gone; } AyRow_;

static struct {
    AyRow_ rows[4];
    uint32_t count, asked;
    uint32_t fewer;                     /* there are when it writes their numbers */
    uint32_t role;
    float value;
    LnvPropId told, untold;             /* properties with and without LNV_PROP_AFFECTS_SEMANTICS */
} g_ay;

static void ay_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(self);
    g_ay.asked++;
    out->role = g_ay.role;
    out->value = g_ay.value;
}
static uint32_t ay_children_(const LnvWidgetSelf *self, uint32_t *out, uint32_t max)
{
    uint32_t i;
    LNV_UNUSED(self);
    g_ay.asked++;
    for (i = 0u; out != NULL && i < g_ay.count - g_ay.fewer && i < max; ++i) out[i] = i + 1u;
    return g_ay.count - (out != NULL ? g_ay.fewer : 0u);
}
static LnvResult ay_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io)
{
    LNV_UNUSED(self);
    g_ay.asked++;
    if (sub_id == 0u) return LNV_OK;
    if (sub_id > g_ay.count || g_ay.rows[sub_id - 1u].gone) return LNV_ERR_NOT_FOUND;
    io->base.role = LNV_ROLE_LIST_ITEM;
    io->base.name = "row";
    if (g_ay.rows[sub_id - 1u].selected) io->base.states |= LNV_SEM_STATE_SELECTED;
    return LNV_OK;
}
static uint32_t ay_hit_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LNV_UNUSED(self);
    LNV_UNUSED(at);
    return g_ay.count > 0u ? 1u : 0u;
}
static uint32_t ay_focused_(const LnvWidgetSelf *self)
{
    LNV_UNUSED(self);
    return g_ay.count > 1u ? 2u : 0u;
}

static LnvWidgetClassId ay_class_(LnvUi *ui)
{
    static LnvWidgetCallbacks cb;
    LnvPropertyDesc props[2];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    memset(&g_ay, 0, sizeof(g_ay));
    g_ay.role = LNV_ROLE_LIST;
    g_ay.value = NAN;
    memset(props, 0, sizeof(props));
    props[0].name = "ayTold";
    props[0].type = LNV_VALUE_FLOAT;
    props[0].flags = LNV_PROP_AFFECTS_SEMANTICS;
    props[1].name = "ayUntold";
    props[1].type = LNV_VALUE_FLOAT;
    props[1].flags = LNV_PROP_AFFECTS_RENDER;
    cb = lnv_widget_callbacks_init();
    cb.semantics = ay_semantics_;
    cb.semantic_virtual_children = ay_children_;
    cb.semantic_info = ay_info_;
    cb.semantic_hit_test_sub_id = ay_hit_;
    cb.semantic_focused_sub_id = ay_focused_;
    d.name = "AyList";
    d.content = LNV_CONTENT_MULTIPLE;
    d.focusable = true;
    d.callbacks = &cb;
    d.properties = props;
    d.property_count = 2u;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    LNV_CHECK_OK(lnv_ui_find_property(ui, "ayTold", &g_ay.told));
    LNV_CHECK_OK(lnv_ui_find_property(ui, "ayUntold", &g_ay.untold));
    return id;
}

/* The events since the last time as text: "structure#2 value#3.1 state#3.1+4-8 focus#0 ". The numbers are those of g_ay_ids. */
static struct {
    char text[1024];
    LnvNode ids[24];
    uint32_t count;
    LnvWidgetClassId box;               /* any number of children, can be focused, and is nothing special */
} g_ay_log;

static uint32_t ay_number_(LnvNode n)
{
    uint32_t i;
    for (i = 0u; i < g_ay_log.count; ++i) {
        if (g_ay_log.ids[i].id == n.id) return i;
    }
    return 99u;
}
static void ay_note_(const LnvSemanticEvent *e)
{
    static const char *const names[] = {"?", "focus", "value", "state", "name", "structure", "sel", "live", "destroyed"};
    size_t len = strlen(g_ay_log.text);
    char *at = g_ay_log.text + len;
    const size_t room = sizeof(g_ay_log.text) - len;
    int n = snprintf(at, room, "%s#%u", names[e->kind < 9u ? e->kind : 0u], (unsigned)ay_number_(e->id.node));
    if (n > 0 && (size_t)n < room && e->id.sub_id != 0u) n += snprintf(at + n, room - (size_t)n, ".%u", (unsigned)e->id.sub_id);
    if (n > 0 && (size_t)n < room && e->kind == LNV_SEM_EVENT_STATE_CHANGED) {
        n += snprintf(at + n, room - (size_t)n, "+%x-%x", (unsigned)(e->new_states & ~e->old_states),
                      (unsigned)(e->old_states & ~e->new_states));
    }
    if (n > 0 && (size_t)n < room) snprintf(at + n, room - (size_t)n, " ");
}
static void ay_heard_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    uint32_t i;
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    for (i = 0u; i < count; ++i) ay_note_(&events[i]);
}
static void ay_heard_v2_(LnvUi *ui, const LnvSemanticEventV2 *events, uint32_t count, void *user)
{
    uint32_t i;
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    for (i = 0u; i < count; ++i) ay_note_(&events[i].base);
}
static void ay_logged_(PkUi *f, const char *want, int line)
{
    pk_step(f);
    if (strcmp(g_ay_log.text, want) != 0) {
        printf("line %d: '%s' instead of '%s'\n", line, g_ay_log.text, want);
        LNV_CHECK(false);
    }
    g_ay_log.text[0] = '\0';
}
#define AY_LOGGED(want) ay_logged_(&f, want, __LINE__)

/* Number 0 is the root, and then those that are made here. */
static bool ay_open_(PkUi *f, bool v2)
{
    LnvWidgetClassDesc box = lnv_widget_class_desc_default();
    if (!pk_open(f, false)) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    memset(&g_ay_log, 0, sizeof(g_ay_log));
    box.name = "AyBox";
    box.content = LNV_CONTENT_MULTIPLE;
    box.focusable = true;
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &box, &g_ay_log.box));
    g_ay_log.ids[g_ay_log.count++] = lnv_ui_root(f->ui);
    if (v2) LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(f->ui, ay_heard_v2_, NULL));
    else LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, ay_heard_, NULL));
    return true;
}
static LnvNode ay_add_(PkUi *f, LnvWidgetClassId id, LnvNode parent, const char *name)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, id, &n));
    if (name != NULL) LNV_CHECK_OK(lnv_node_set_string(f->ui, n, LNV_PROP_ACCESSIBLE_NAME, name));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    g_ay_log.ids[g_ay_log.count++] = n;
    return n;
}
static void ay_hide_(PkUi *f, LnvNode n, uint32_t how)
{
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, n, LNV_PROP_ACCESSIBLE_HIDDEN, how));
}

/* ==== Telling ================================================================================ */

static void test_a11y_changes(void)
{
    int v2;
    for (v2 = 0; v2 < 2; ++v2) {
        PkUi f;
        LnvNode n;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (!ay_open_(&f, v2 != 0)) return;
        n = ay_add_(&f, ay_class_(f.ui), lnv_ui_root(f.ui), NULL);
        g_ay.count = 3u;
        pk_step(&f);
        g_ay_log.text[0] = '\0';
        AY_LOGGED("");
        /* Each by itself, of the widget and of a part. */
        lnv_node_semantics_changed(f.ui, n, 0u, LNV_SEM_CHANGE_NAME);
        LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
        AY_LOGGED("name#1 ");
        lnv_node_semantics_changed(f.ui, n, 0u, LNV_SEM_CHANGE_VALUE);
        AY_LOGGED("value#1 ");
        lnv_node_semantics_changed(f.ui, n, 0u, LNV_SEM_CHANGE_TEXT_SEL);
        AY_LOGGED("sel#1 ");
        lnv_node_semantics_changed(f.ui, n, 0u, LNV_SEM_CHANGE_STRUCTURE);
        AY_LOGGED("structure#1 ");
        lnv_node_semantics_changed(f.ui, n, 2u, LNV_SEM_CHANGE_NAME);
        AY_LOGGED("name#1.2 ");
        lnv_node_semantics_changed(f.ui, n, 2u, LNV_SEM_CHANGE_VALUE);
        AY_LOGGED("value#1.2 ");
        lnv_node_semantics_changed(f.ui, n, 2u, LNV_SEM_CHANGE_TEXT_SEL); /* only the widget has a selection */
        AY_LOGGED("");
        lnv_node_semantics_changed(f.ui, n, 0u, 0xFFFFFFF0u); /* nothing that is known */
        AY_LOGGED("");
        /* All at once, twice: one event each, and the parts first. */
        lnv_node_semantics_changed(f.ui, n, 0u, 0xFFFFFFFFu);
        lnv_node_semantics_changed(f.ui, n, 0u, LNV_SEM_CHANGE_VALUE | LNV_SEM_CHANGE_NAME);
        lnv_node_semantics_changed(f.ui, n, 1u, LNV_SEM_CHANGE_STRUCTURE);
        AY_LOGGED("structure#1 name#1 value#1 sel#1 ");
        /* A property of the class says so by itself, and one that has nothing to do with it does not. */
        LNV_CHECK_OK(lnv_node_set_float(f.ui, n, g_ay.told, 1.0f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, n, g_ay.told, 2.0f));
        AY_LOGGED("value#1 ");
        LNV_CHECK_OK(lnv_node_set_float(f.ui, n, g_ay.untold, 1.0f));
        AY_LOGGED("");
        LNV_CHECK_OK(lnv_node_clear(f.ui, n, g_ay.told));
        AY_LOGGED("value#1 ");

        /* States: what they are now the UI asks for. */
        g_ay.rows[1].selected = true;
        lnv_node_semantic_states_changed(f.ui, n, 2u, LNV_SEM_STATE_SELECTED);
        AY_LOGGED("state#1.2+80-0 ");
        g_ay.rows[1].selected = false;
        g_ay.rows[2].selected = true;
        lnv_node_semantic_states_changed(f.ui, n, 2u, LNV_SEM_STATE_SELECTED);
        lnv_node_semantic_states_changed(f.ui, n, 3u, LNV_SEM_STATE_SELECTED);
        AY_LOGGED("state#1.2+0-80 state#1.3+80-0 ");
        /* Twice in a frame, the second time for another one: both count. (Expanded is only said.) */
        g_ay.rows[2].selected = false;
        lnv_node_semantic_states_changed(f.ui, n, 3u, LNV_SEM_STATE_SELECTED);
        lnv_node_semantic_states_changed(f.ui, n, 3u, LNV_SEM_STATE_EXPANDED);
        lnv_node_semantic_states_changed(f.ui, n, 3u, LNV_SEM_STATE_SELECTED);
        AY_LOGGED("state#1.3+0-84 ");
        lnv_node_semantic_states_changed(f.ui, n, 3u, 0u);
        AY_LOGGED("");
        /* On and off again: nothing has happened. */
        LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_INVALID, true));
        LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_INVALID, false));
        AY_LOGGED("");
        /* Together with one of the UI. */
        LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_INVALID, true));
        lnv_node_semantic_states_changed(f.ui, n, 0u, LNV_SEM_STATE_EXPANDED);
        pk_step(&f);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(n), &info));
        {
            char want[64];
            snprintf(want, sizeof(want), "state#1+%x-%x ", (unsigned)LNV_SEM_STATE_INVALID, (unsigned)LNV_SEM_STATE_EXPANDED);
            if (strcmp(g_ay_log.text, want) != 0) {
                printf("'%s' instead of '%s'\n", g_ay_log.text, want);
                LNV_CHECK(false);
            }
        }
        LNV_CHECK((info.base.states & LNV_SEM_STATE_INVALID) != 0u);
        g_ay_log.text[0] = '\0';
        /* A part that is not there, and a node that is gone. */
        g_ay.rows[0].gone = true;
        lnv_node_semantic_states_changed(f.ui, n, 1u, LNV_SEM_STATE_SELECTED);
        AY_LOGGED("");
        lnv_node_destroy(f.ui, n);
        pk_step(&f);
        g_ay_log.text[0] = '\0';
        lnv_node_semantics_changed(f.ui, n, 0u, 0xFFFFFFFFu);
        lnv_node_semantic_states_changed(f.ui, n, 0u, LNV_SEM_STATE_SELECTED);
        lnv_node_semantics_changed(NULL, n, 0u, 0xFFFFFFFFu);
        lnv_node_semantic_states_changed(NULL, n, 0u, LNV_SEM_STATE_SELECTED);
        AY_LOGGED("");
        pk_close(&f);
    }
}

/* Nobody listens: nobody is asked, and no frame is needed. */
static void test_a11y_nobody_listens(void)
{
    PkUi f;
    LnvNode n;
    if (!ay_open_(&f, false)) return;
    n = ay_add_(&f, ay_class_(f.ui), lnv_ui_root(f.ui), NULL);
    g_ay.count = 3u;
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, NULL, NULL));
    pk_step(&f);
    pk_step(&f);
    g_ay.asked = 0u;
    lnv_node_semantics_changed(f.ui, n, 0u, 0xFFFFFFFFu);
    lnv_node_semantic_states_changed(f.ui, n, 1u, LNV_SEM_STATE_SELECTED);
    ay_hide_(&f, n, AY_ALL);
    LNV_CHECK_EQ_U64(g_ay.asked, 0u);
    LNV_CHECK_EQ_U64(f.ui->sem_events.count, 0u);
    pk_close(&f);
}

/* ==== accessibleHidden ======================================================================= */

/* What a screen reader has, as text: "0(1(3 4) 2)", with ".1" for a virtual child. */
static void ay_tree_rec_(PkUi *f, LnvSemanticId id, char *out, size_t cap)
{
    LnvSemanticId kids[24];
    uint32_t i;
    const uint32_t count = lnv_ui_semantic_children_ex(f->ui, id, kids, 24u);
    size_t len = strlen(out);
    if (id.sub_id != 0u) snprintf(out + len, cap - len, ".%u", (unsigned)id.sub_id);
    else snprintf(out + len, cap - len, "%u", (unsigned)ay_number_(id.node));
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f->ui, id, NULL, 0u), count);
    if (count == 0u || count > 24u) return;
    for (i = 0u; i < count; ++i) {
        const LnvSemanticId up = lnv_ui_semantic_parent(f->ui, kids[i]);
        len = strlen(out);
        snprintf(out + len, cap - len, "%s", i == 0u ? "(" : " ");
        if (!lnv_semantic_id_equal(up, id)) {
            printf("parent of %u.%u is %u.%u, not %u\n", (unsigned)ay_number_(kids[i].node), (unsigned)kids[i].sub_id,
                   (unsigned)ay_number_(up.node), (unsigned)up.sub_id, (unsigned)ay_number_(id.node));
            LNV_CHECK(false);
        }
        ay_tree_rec_(f, kids[i], out, cap);
    }
    len = strlen(out);
    snprintf(out + len, cap - len, ")");
}
static void ay_tree_(PkUi *f, const char *want, int line)
{
    char text[512];
    text[0] = '\0';
    ay_tree_rec_(f, lnv_ui_semantic_root(f->ui), text, sizeof(text));
    if (strcmp(text, want) != 0) {
        printf("line %d: '%s' instead of '%s'\n", line, text, want);
        LNV_CHECK(false);
    }
}
#define AY_TREE(want) ay_tree_(&f, want, __LINE__)

/* The three values; the focus; the events around it. The tree: 0(1(2(3) 4) 5), 2 to 4 are in the panel 1. */
static void test_a11y_hidden(void)
{
    PkUi f;
    LnvNode n[6], none = {0u};
    LnvWidgetClassId list;
    LnvNode old[4];
    if (!ay_open_(&f, false)) return;
    list = ay_class_(f.ui);
    n[1] = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "one");
    n[2] = ay_add_(&f, g_ay_log.box, n[1], "two");
    n[3] = ay_add_(&f, list, n[2], "three");
    n[4] = ay_add_(&f, g_ay_log.box, n[1], "four");
    n[5] = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "five");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n[2], LNV_PROP_FOCUSABLE, true));
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    AY_TREE("0(1(2(3) 4) 5)");
    /* It goes, and what is in it moves up. */
    ay_hide_(&f, n[2], AY_SELF);
    AY_TREE("0(1(3 4) 5)");
    AY_LOGGED("structure#1 ");
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children(f.ui, n[1], old, 4u), 2u);
    LNV_CHECK(old[0].id == n[3].id && old[1].id == n[4].id);
    /* All of it goes. */
    ay_hide_(&f, n[2], AY_ALL);
    AY_TREE("0(1(4) 5)");
    AY_LOGGED("structure#1 ");
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children(f.ui, n[1], old, 4u), 1u);
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children(f.ui, n[2], old, 4u), 0u);
    /* Nothing of what is in there is told, also not that it has other children. */
    g_ay.count = 2u;
    lnv_node_semantics_changed(f.ui, n[3], 0u, 0xFu);
    lnv_node_semantics_changed(f.ui, n[3], 1u, 0xFu);
    lnv_node_semantic_states_changed(f.ui, n[3], 1u, LNV_SEM_STATE_SELECTED);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, n[3], LNV_PROP_ACCESSIBLE_NAME, "other"));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n[3], LNV_PROP_ENABLED, false));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n[3], LNV_PROP_ENABLED, true));
    (void)ay_add_(&f, g_ay_log.box, n[2], "six");
    ay_hide_(&f, n[3], AY_SELF);
    ay_hide_(&f, n[3], AY_NONE);
    AY_LOGGED("");
    lnv_node_destroy(f.ui, g_ay_log.ids[6]);
    AY_LOGGED("destroyed#6 "); /* a bridge can have it from before */
    /* It comes back: first that there is something, then what changes. What was different meanwhile is not told. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, n[2], LNV_PROP_ACCESSIBLE_NAME, "2"));
    ay_hide_(&f, n[2], AY_NONE);
    LNV_CHECK_OK(lnv_node_set_string(f.ui, n[3], LNV_PROP_ACCESSIBLE_NAME, "3"));
    lnv_node_semantics_changed(f.ui, n[3], 0u, LNV_SEM_CHANGE_VALUE);
    AY_TREE("0(1(2(3(.1 .2)) 4) 5)");
    AY_LOGGED("structure#1 name#3 value#3 ");
    /* Told and then hidden, in one frame. */
    lnv_node_semantics_changed(f.ui, n[3], 0u, LNV_SEM_CHANGE_VALUE);
    ay_hide_(&f, n[1], AY_ALL);
    AY_TREE("0(5)");
    AY_LOGGED("structure#0 ");

    /* The node with the focus is there all the same, where the outermost hidden one would be, and with its own parts. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, n[3], LNV_FOCUS_PROGRAM));
    AY_TREE("0(3(.1 .2) 5)");
    LNV_CHECK(lnv_ui_semantic_focused(f.ui).node.id == n[3].id);
    AY_LOGGED("structure#0 focus#3.2 ");
    lnv_node_semantics_changed(f.ui, n[3], 0u, LNV_SEM_CHANGE_VALUE | LNV_SEM_CHANGE_STRUCTURE);
    AY_LOGGED("structure#3 value#3 ");
    /* The focus goes on to a node around it: what is in that stays hidden. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, n[2], LNV_FOCUS_PROGRAM));
    AY_TREE("0(2 5)");
    AY_LOGGED("structure#2 structure#0 focus#2 ");
    lnv_node_semantics_changed(f.ui, n[3], 0u, LNV_SEM_CHANGE_VALUE | LNV_SEM_CHANGE_STRUCTURE);
    AY_LOGGED("");
    /* And away: it is hidden again. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
    AY_TREE("0(5)");
    AY_LOGGED("structure#0 focus#99 ");
    /* The focus is lost because the node goes. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, n[3], LNV_FOCUS_PROGRAM));
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    lnv_node_destroy(f.ui, n[3]);
    pk_step(&f);
    LNV_CHECK(strstr(g_ay_log.text, "destroyed#3 ") != NULL && strstr(g_ay_log.text, "structure#0 ") != NULL);
    g_ay_log.text[0] = '\0';
    LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
    pk_step(&f);
    AY_TREE("0(5)");
    pk_close(&f);
}

/* The first ones if there is no room for all, in the same order, and nothing behind them. Of a SplitView the virtual ones are the
 * last, of everything else the first. */
static void test_a11y_children_in_part(void)
{
    PkUi f;
    LnvNode parent[2], kid[2][3];
    LnvSemanticId all[8], some[8];
    LnvNode real[8];
    uint32_t i, k, max, count;
    if (!ay_open_(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_EXTENDED));
    parent[0] = ay_add_(&f, ay_class_(f.ui), lnv_ui_root(f.ui), "list");
    parent[1] = ay_add_(&f, LNV_WIDGET_SPLIT_VIEW, lnv_ui_root(f.ui), "split");
    g_ay.count = 2u;
    for (i = 0u; i < 2u; ++i) {
        for (k = 0u; k < 3u; ++k) kid[i][k] = ay_add_(&f, g_ay_log.box, parent[i], "kid");
    }
    pk_step(&f);
    for (i = 0u; i < 2u; ++i) {
        count = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(parent[i]), all, 8u);
        LNV_CHECK_EQ_U64(count, 5u);
        for (k = 0u; k < 5u; ++k) LNV_CHECK_EQ_INT(all[k].sub_id != 0u, i == 0u ? k < 2u : k >= 3u);
        for (k = 0u; k < 3u; ++k) LNV_CHECK(all[i == 0u ? k + 2u : k].node.id == kid[i][k].id);
        for (max = 0u; max < 8u; ++max) {
            memset(some, 0xAB, sizeof(some));
            LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(parent[i]), some, max), 5u);
            for (k = 0u; k < 8u; ++k) {
                if (k < max && k < 5u) LNV_CHECK(lnv_semantic_id_equal(some[k], all[k]) && some[k].reserved == 0u);
                else LNV_CHECK(some[k].sub_id == 0xABABABABu);
            }
            memset(real, 0xAB, sizeof(real));
            LNV_CHECK_EQ_U64(lnv_ui_semantic_children(f.ui, parent[i], real, max), 3u);
            for (k = 0u; k < 8u; ++k) {
                LNV_CHECK(real[k].id == (k < max && k < 3u ? kid[i][k].id : 0xABABABABABABABABull));
            }
        }
    }
    pk_close(&f);
}

/* Which part has the focus only the widget itself says, or the box whose text field is inside of it, while that is there. */
static void test_a11y_focus_in_a_part(void)
{
    static const char *const items[] = {"one", "two", "three"};
    PkUi f;
    LnvNode list, kid, box, field = {0u};
    LnvSemanticId at;
    if (!ay_open_(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    list = ay_add_(&f, ay_class_(f.ui), lnv_ui_root(f.ui), "list");
    kid = ay_add_(&f, g_ay_log.box, list, "kid");
    g_ay.count = 2u;
    LNV_CHECK_OK(lnv_node_focus(f.ui, kid, LNV_FOCUS_PROGRAM));
    pk_step(&f);
    at = lnv_ui_semantic_focused(f.ui);
    LNV_CHECK(at.node.id == kid.id && at.sub_id == 0u);

    box = ay_add_(&f, LNV_WIDGET_COMBO_BOX, lnv_ui_root(f.ui), "box");
    LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, box, items, 3u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, box, LNV_PROP_EDITABLE, true));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, box, LNV_PROP_SELECTED_INDEX, 1));
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_focus(f.ui, box, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_combo_box_set_open(f.ui, box, true));
    pk_step(&f);
    pk_step(&f);
    field = lnv_ui_focused(f.ui);
    LNV_CHECK(field.id != 0u && field.id != box.id);
    at = lnv_ui_semantic_focused(f.ui);
    LNV_CHECK(at.node.id == box.id && at.sub_id != 0u);
    ay_hide_(&f, box, AY_SELF);
    at = lnv_ui_semantic_focused(f.ui);
    LNV_CHECK(at.node.id == field.id && at.sub_id == 0u);
    pk_close(&f);
}

/* Whatever changes the children tells it once, about the node that has them for a screen reader. */
static void test_a11y_structure(void)
{
    PkUi f;
    LnvNode a, b, n, pop = {0u}, kids[4];
    LnvPopupDesc pd = lnv_popup_desc_default();
    if (!ay_open_(&f, false)) return;
    a = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "a");
    b = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "b");
    n = ay_add_(&f, g_ay_log.box, a, "n");
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    LNV_CHECK_OK(lnv_node_append(f.ui, b, n));
    AY_LOGGED("structure#1 structure#2 ");
    LNV_CHECK_OK(lnv_node_detach(f.ui, n));
    AY_LOGGED("destroyed#3 structure#2 ");
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, a, n, pop));
    AY_LOGGED("structure#1 ");
    LNV_CHECK_OK(lnv_node_create(f.ui, g_ay_log.box, &pop));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, pop, LNV_PROP_ACCESSIBLE_NAME, "pop"));
    g_ay_log.ids[g_ay_log.count++] = pop;
    pd.content = pop;
    pd.anchor = a;
    pd.flags = LNV_POPUP_NO_FOCUS;
    AY_LOGGED("name#4 ");
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    AY_TREE("0(1(3) 2 4)");
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children(f.ui, lnv_ui_root(f.ui), kids, 4u), 3u);
    LNV_CHECK(kids[2].id == pop.id);
    AY_LOGGED("structure#0 ");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, pop, LNV_PROP_VISIBILITY, 1u));
    AY_TREE("0(1(3) 2)");
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, pop, LNV_PROP_VISIBILITY, 0u));
    lnv_ui_close_popup(f.ui, pop);
    AY_TREE("0(1(3) 2)");
    pk_step(&f);
    LNV_CHECK(strstr(g_ay_log.text, "structure#0 ") != NULL);
    pk_close(&f);
}

/* Hidden by itself, with the focus: it is there, and what is in it is in it again. */
static void test_a11y_hidden_self_with_the_focus(void)
{
    PkUi f;
    LnvNode n[3], none = {0u};
    if (!ay_open_(&f, false)) return;
    n[1] = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), NULL); /* no name and no role: only the focus makes it something */
    n[2] = ay_add_(&f, g_ay_log.box, n[1], "two");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n[1], LNV_PROP_FOCUSABLE, true));
    ay_hide_(&f, n[1], AY_SELF);
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    AY_TREE("0(2)");
    LNV_CHECK_OK(lnv_node_focus(f.ui, n[1], LNV_FOCUS_PROGRAM));
    AY_TREE("0(1(2))");
    LNV_CHECK(lnv_ui_semantic_focused(f.ui).node.id == n[1].id);
    AY_LOGGED("structure#0 focus#1 ");
    LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
    AY_TREE("0(2)");
    AY_LOGGED("structure#0 focus#99 ");
    pk_close(&f);
}

/* A client can have a node from before it was hidden: that it is taken out is told all the same. */
static void test_a11y_hidden_and_taken_out(void)
{
    PkUi f;
    LnvNode n;
    if (!ay_open_(&f, false)) return;
    n = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "one");
    pk_step(&f);
    ay_hide_(&f, n, AY_ALL);
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    LNV_CHECK_OK(lnv_node_detach(f.ui, n));
    pk_step(&f);
    LNV_CHECK(strstr(g_ay_log.text, "destroyed#1 ") != NULL);
    lnv_node_destroy(f.ui, n);
    pk_close(&f);
}

/* The root of the window hides what is in it, and not itself. Popups are not in it. */
static void test_a11y_hidden_root(void)
{
    PkUi f;
    LnvNode n[3], none = {0u}, pop = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    if (!ay_open_(&f, false)) return;
    n[1] = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "one");
    n[2] = ay_add_(&f, g_ay_log.box, n[1], "two");
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, n[2], LNV_PROP_FOCUSABLE, true));
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    ay_hide_(&f, lnv_ui_root(f.ui), AY_ALL);
    AY_TREE("0");
    AY_LOGGED("structure#0 ");
    LNV_CHECK_OK(lnv_node_focus(f.ui, n[2], LNV_FOCUS_PROGRAM));
    AY_TREE("0(2)");
    AY_LOGGED("structure#0 focus#2 ");
    LNV_CHECK_OK(lnv_node_create(f.ui, g_ay_log.box, &pop));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, pop, LNV_PROP_ACCESSIBLE_NAME, "three"));
    g_ay_log.ids[g_ay_log.count++] = pop;
    pd.content = pop;
    pd.anchor = n[1];
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
    pk_step(&f);
    LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
    AY_TREE("0(3)");
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    ay_hide_(&f, pop, AY_ALL);
    AY_TREE("0");
    AY_LOGGED("structure#0 ");
    ay_hide_(&f, lnv_ui_root(f.ui), AY_SELF); /* means nothing for a root */
    AY_TREE("0(1(2))");
    pk_close(&f);
}

/* A node that is shown in a window of its own is not hidden with what is around it in the tree, and the other window has nothing of it. */
static void test_a11y_hidden_and_windows(void)
{
    PkUi f;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp = 0u;
    LnvNode around, mid, own, in;
    LnvSemanticId root, kid;
    int step;
    if (!ay_open_(&f, false)) return;
    around = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "around");
    mid = ay_add_(&f, g_ay_log.box, around, "mid");
    own = ay_add_(&f, g_ay_log.box, mid, "own");
    in = ay_add_(&f, g_ay_log.box, own, "in");
    m.width = m.height = 100.0f;
    m.content_scale = 1.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(f.ui, own, "Two", lnv_rect(0.0f, 0.0f, 100.0f, 100.0f), &m, &vp) == LNV_OK);
    pk_step(&f);
    for (step = 0; step < 6; ++step) { /* the focus in there; the node around it hidden, also the nearest one; or its own root */
        if (step == 1) ay_hide_(&f, around, AY_ALL);
        if (step == 2) LNV_CHECK_OK(lnv_node_focus(f.ui, in, LNV_FOCUS_PROGRAM));
        if (step == 3) ay_hide_(&f, own, AY_ALL);
        if (step == 4) {
            ay_hide_(&f, around, AY_NONE);
            ay_hide_(&f, mid, AY_ALL);
        }
        if (step == 5) ay_hide_(&f, own, AY_NONE);
        AY_TREE(step == 0 ? "0(1(2))" : step < 4 ? "0" : "0(1)");
        root = lnv_ui_semantic_root_for_viewport(f.ui, vp);
        LNV_CHECK(root.node.id == own.id);
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, root, &kid, 1u), 1u);
        LNV_CHECK(kid.node.id == in.id && lnv_ui_semantic_parent(f.ui, kid).node.id == own.id);
        g_ay_log.text[0] = '\0';
        lnv_node_semantics_changed(f.ui, in, 0u, LNV_SEM_CHANGE_VALUE);
        pk_step(&f);
        LNV_CHECK(strstr(g_ay_log.text, "value#4 ") != NULL);
    }
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(f.ui, vp, false));
    pk_close(&f);
}

/* What is under the pointer: a part of a hidden widget is not found, and what is around it is. */
static void test_a11y_hidden_hit_test(void)
{
    PkUi f;
    LnvNode outer, inner, kid, none = {0u};
    LnvWidgetClassId list;
    LnvSemanticId at;
    if (!ay_open_(&f, false)) return;
    list = ay_class_(f.ui);
    outer = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "outer");
    inner = ay_add_(&f, list, outer, "inner");
    kid = ay_add_(&f, g_ay_log.box, inner, "kid");
    g_ay.count = 1u;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    pk_step(&f);
    LNV_CHECK(lnv_node_window_bounds(f.ui, kid).w > 20.0f);
    at = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(10.0f, 10.0f));
    LNV_CHECK(at.node.id == inner.id && at.sub_id == 1u);
    ay_hide_(&f, inner, AY_SELF);
    at = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(10.0f, 10.0f));
    LNV_CHECK(at.node.id == kid.id && at.sub_id == 0u);
    ay_hide_(&f, inner, AY_ALL);
    at = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(10.0f, 10.0f));
    LNV_CHECK(at.node.id == outer.id && at.sub_id == 0u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, inner, LNV_FOCUS_PROGRAM));
    at = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(10.0f, 10.0f));
    LNV_CHECK(at.node.id == inner.id && at.sub_id == 1u);
    LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
    ay_hide_(&f, inner, AY_NONE);
    at = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(10.0f, 10.0f));
    LNV_CHECK(at.node.id == inner.id && at.sub_id == 1u);
    pk_close(&f);
}

/* A text that is read out when it changes is not when it is hidden; what the application announces itself is. */
static void test_a11y_hidden_live_region(void)
{
    PkUi f;
    LnvNode text;
    if (!ay_open_(&f, false)) return;
    text = ay_add_(&f, LNV_WIDGET_TEXT, lnv_ui_root(f.ui), NULL);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, text, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(f.ui, text, LNV_PROP_TEXT, "a"));
    AY_LOGGED("name#1 live#1 ");
    ay_hide_(&f, text, AY_SELF);
    pk_step(&f);
    g_ay_log.text[0] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(f.ui, text, LNV_PROP_TEXT, "b"));
    AY_LOGGED("");
    LNV_CHECK_OK(lnv_ui_semantic_announce(f.ui, lnv_semantic_id_node(text), LNV_LIVE_POLITE, "c"));
    AY_LOGGED("live#1 ");
    pk_close(&f);
}

/* A style can hide something as well, and a binding is not needed to try it. Tab goes on finding it. */
static void test_a11y_hidden_by_a_style(void)
{
    LnvStyleSetter s;
    LnvStyleRule rule, rules[2];
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode n;
    PkUi f;
    memset(&s, 0, sizeof(s));
    memset(&rule, 0, sizeof(rule));
    s.property = "accessibleHidden";
    s.value.type = LNV_VALUE_ENUM;
    s.value.u.bits = AY_SELF;
    rule.setters = &s;
    rule.setter_count = 1u;
    d.name = "AyMark";
    d.focusable = true;
    d.default_rules = &rule;
    d.default_rule_count = 1u;
    if (!ay_open_(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
    f.node = ay_add_(&f, id, lnv_ui_root(f.ui), "mark");
    (void)ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "two");
    pk_step(&f);
    AY_TREE("0(2)");
    pk_key(&f, LNV_KEY_TAB, 0u);
    LNV_CHECK(lnv_ui_focused(f.ui).id == f.node.id);
    AY_TREE("0(1 2)");
    /* A rule for a state: it comes and goes with that, and that is told. */
    rules[0] = rule;
    rules[0].states = LNV_STATE_SELECTED;
    d.name = "AyMarkTwo";
    d.default_rules = rules;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
    n = ay_add_(&f, id, lnv_ui_root(f.ui), "three");
    pk_step(&f);
    AY_TREE("0(1 2 3)");
    g_ay_log.text[0] = '\0';
    LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_SELECTED, true));
    AY_LOGGED("structure#0 ");
    AY_TREE("0(1 2)");
    LNV_CHECK_OK(lnv_node_set_state(f.ui, n, LNV_STATE_SELECTED, false));
    pk_step(&f);
    LNV_CHECK(strstr(g_ay_log.text, "structure#0 ") != NULL);
    AY_TREE("0(1 2 3)");
    pk_close(&f);
}

/* ==== Any tree, any values, against the text of the RFC ====================================== */

#define AY_NODES 14

static uint32_t g_ay_seed;
static uint32_t ay_rand_(uint32_t n)
{
    g_ay_seed = g_ay_seed * 1103515245u + 12345u;
    return (g_ay_seed >> 16) % n;
}

static struct {
    int parent[AY_NODES];
    uint32_t hidden[AY_NODES];
    bool named[AY_NODES], keys[AY_NODES];   /* it says something; the keys can reach it, and so it is there as well (RFC-0059 §5.2) */
    int focus;               /* -1: nowhere */
} g_ay_any;

static bool ay_expected_there_(int n)
{
    int up;
    if (n == 0 || n == g_ay_any.focus) return true;
    if (g_ay_any.hidden[n] != AY_NONE || (!g_ay_any.named[n] && !g_ay_any.keys[n])) return false;
    for (up = g_ay_any.parent[n]; up >= 0; up = g_ay_any.parent[up]) {
        if (g_ay_any.hidden[up] == AY_ALL) return false;
    }
    return true;
}
static int ay_expected_parent_(int n)
{
    int up = g_ay_any.parent[n];
    while (up > 0 && !ay_expected_there_(up)) up = g_ay_any.parent[up];
    return up;
}
/* In the order of the tree: the nodes are made in it, each after its parent and the children of earlier ones. */
static void ay_expected_tree_(PkUi *f, int n, char *out, size_t cap)
{
    LnvNode ch;
    bool any = false;
    int i, order[AY_NODES], count = 0;
    /* depth first */
    LnvNode stack[AY_NODES + 1];
    int depth = 0;
    snprintf(out + strlen(out), cap - strlen(out), "%d", n);
    stack[depth++] = lnv_ui_root(f->ui);
    while (depth > 0) {
        const LnvNode at = stack[--depth];
        LnvNode kids[AY_NODES];
        int k = 0;
        order[count++] = (int)ay_number_(at);
        for (ch = lnv_node_first_child(f->ui, at); ch.id != 0u; ch = lnv_node_next_sibling(f->ui, ch)) kids[k++] = ch;
        while (k > 0) stack[depth++] = kids[--k];
    }
    for (i = 0; i < count; ++i) {
        if (order[i] == 0 || !ay_expected_there_(order[i]) || ay_expected_parent_(order[i]) != n) continue;
        snprintf(out + strlen(out), cap - strlen(out), "%s", any ? " " : "(");
        any = true;
        ay_expected_tree_(f, order[i], out, cap);
    }
    if (any) snprintf(out + strlen(out), cap - strlen(out), ")");
}

static void test_a11y_hidden_any(void)
{
    int round, hidden_focus = 0;
    for (round = 0; round < 400; ++round) {
        PkUi f;
        LnvNode none = {0u};
        int i, step;
        g_ay_seed = (uint32_t)round * 6007u + 11u;
        memset(&g_ay_any, 0, sizeof(g_ay_any));
        if (!ay_open_(&f, round % 2 != 0)) return;
        g_ay_any.parent[0] = -1;
        g_ay_any.named[0] = true;
        for (i = 1; i < AY_NODES; ++i) {
            LnvNode n;
            g_ay_any.parent[i] = (int)ay_rand_((uint32_t)i);
            g_ay_any.named[i] = ay_rand_(3u) != 0u;
            g_ay_any.keys[i] = ay_rand_(3u) != 0u;
            n = ay_add_(&f, g_ay_log.box, g_ay_log.ids[g_ay_any.parent[i]], g_ay_any.named[i] ? "n" : NULL);
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, n, LNV_PROP_FOCUSABLE, g_ay_any.keys[i]));
        }
        g_ay_any.focus = -1;
        for (step = 0; step < 12; ++step) {
            char want[512], got[512];
            const int n = (int)ay_rand_(AY_NODES);
            if (ay_rand_(3u) != 0u || (n != 0 && !g_ay_any.keys[n])) {
                g_ay_any.hidden[n] = ay_rand_(3u);
                ay_hide_(&f, g_ay_log.ids[n], g_ay_any.hidden[n]);
            } else {
                g_ay_any.focus = n == 0 ? -1 : n;
                LNV_CHECK_OK(lnv_node_focus(f.ui, n == 0 ? none : g_ay_log.ids[n], LNV_FOCUS_PROGRAM));
            }
            if (ay_rand_(2u) != 0u) pk_step(&f);
            if (g_ay_any.focus > 0) {
                const int was = g_ay_any.focus;
                g_ay_any.focus = -1;
                hidden_focus += ay_expected_there_(was) ? 0 : 1;
                g_ay_any.focus = was;
            }
            want[0] = got[0] = '\0';
            ay_expected_tree_(&f, 0, want, sizeof(want));
            ay_tree_rec_(&f, lnv_ui_semantic_root(f.ui), got, sizeof(got));
            if (strcmp(want, got) != 0) {
                printf("round %d, step %d, focus %d: '%s' instead of '%s'\n", round, step, g_ay_any.focus, got, want);
                for (i = 0; i < AY_NODES; ++i) {
                    printf(" %d<%d:%u%s", i, g_ay_any.parent[i], (unsigned)g_ay_any.hidden[i], g_ay_any.named[i] ? "" : g_ay_any.keys[i] ? "+" : "-");
                }
                printf("\n");
                LNV_CHECK(false);
                break;
            }
            /* Parent and children must agree for every node (KI-1259): every exposed node has its expected parent
             * and appears in that parent's children, while a hidden named node has no semantic parent. */
            for (i = 1; i < AY_NODES; ++i) {
                const LnvSemanticId sid = lnv_semantic_id_node(g_ay_log.ids[i]);
                const LnvSemanticId up = lnv_ui_semantic_parent(f.ui, sid);
                if (ay_expected_there_(i)) {
                    LnvSemanticId kids[AY_NODES];
                    uint32_t k, cnt;
                    bool found = false;
                    LNV_CHECK_EQ_U64(up.node.id, g_ay_log.ids[ay_expected_parent_(i)].id);
                    cnt = lnv_ui_semantic_children_ex(f.ui, up, kids, AY_NODES);
                    for (k = 0u; k < cnt && k < AY_NODES; ++k) {
                        if (lnv_semantic_id_equal(kids[k], sid)) found = true;
                    }
                    LNV_CHECK(found);
                } else if (g_ay_any.named[i] || g_ay_any.keys[i]) {
                    LNV_CHECK_EQ_U64(up.node.id, 0u);
                }
            }
            /* Events are only about what is there: a tree that is built from them has nothing else. */
            for (i = 1; i < AY_NODES; ++i) {
                const size_t had = f.ui->sem_events.count;
                lnv_node_semantics_changed(f.ui, g_ay_log.ids[i], 1u, LNV_SEM_CHANGE_VALUE);
                if ((g_ay_any.named[i] || g_ay_any.keys[i]) && had < LNV_UI_MAX_SEMANTIC_EVENTS) {
                    LNV_CHECK_EQ_U64(f.ui->sem_events.count > had, ay_expected_there_(i));
                }
                f.ui->sem_events.count = had;
            }
            if (f.ui->sem_dedup_cap > 0u) memset(f.ui->sem_dedup_buckets, 0, (size_t)f.ui->sem_dedup_cap * sizeof(uint32_t));
            f.ui->sem_events.count = 0u;
        }
        pk_close(&f);
        if (lnv_test_current_failed()) return;
    }
    LNV_CHECK(hidden_focus > 100);
}

/* ==== Before `init` is done ================================================================== */

/* The callbacks for a screen reader read what `init` has made, so nobody may ask them before it is there, although a part that is
 * added in `init` changes the tree, and a property the name or the state. */
typedef struct AyDoc_ { const char *text; } AyDoc_;

static struct {
    uint32_t asked, early;
    bool fail;
} g_ay_doc;

static LnvResult ay_part_init_(const LnvWidgetSelf *self)
{
    LnvNode part = {0u};
    LNV_CHECK_OK(lnv_node_create(self->ui, LNV_WIDGET_BUTTON, &part));
    LNV_CHECK_OK(lnv_widget_append_internal(self, part));
    LNV_CHECK_OK(lnv_node_set_bool(self->ui, self->node, LNV_PROP_ENABLED, false));
    LNV_CHECK_OK(lnv_node_set_string(self->ui, self->node, LNV_PROP_ACCESSIBLE_NAME, "doc"));
    return LNV_OK;
}
static LnvResult ay_doc_init_(const LnvWidgetSelf *self)
{
    if (g_ay_doc.fail) return LNV_ERR_IO;
    ((AyDoc_ *)self->state)->text = "text";
    return LNV_OK;
}
static LnvResult ay_part_and_doc_init_(const LnvWidgetSelf *self)
{
    const LnvResult r = ay_part_init_(self);
    return r == LNV_OK ? ay_doc_init_(self) : r;
}
static void ay_doc_ask_(const LnvWidgetSelf *self)
{
    g_ay_doc.asked++;
    if (((const AyDoc_ *)self->state)->text == NULL) g_ay_doc.early++;
}
static void ay_doc_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(out);
    ay_doc_ask_(self);
}
static uint32_t ay_doc_children_(const LnvWidgetSelf *self, uint32_t *out, uint32_t max)
{
    ay_doc_ask_(self);
    if (out != NULL && max > 0u) out[0] = 1u;
    return 1u;
}
static LnvResult ay_doc_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io)
{
    LNV_UNUSED(sub_id);
    LNV_UNUSED(io);
    ay_doc_ask_(self);
    return LNV_OK;
}

static void test_a11y_not_before_init(void)
{
    int round;
    for (round = 0; round < 4; ++round) { /* bit 0: one class instead of two; bit 1: `init` fails */
        static LnvWidgetCallbacks below, cb;
        PkUi f;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId id = 0u;
        LnvNode n = {0u};
        if (!ay_open_(&f, false)) return;
        memset(&g_ay_doc, 0, sizeof(g_ay_doc));
        g_ay_doc.fail = round >= 2;
        below = lnv_widget_callbacks_init();
        cb = lnv_widget_callbacks_init();
        below.init = ay_part_init_;
        cb.init = round % 2 != 0 ? ay_part_and_doc_init_ : ay_doc_init_;
        cb.semantics = ay_doc_semantics_;
        cb.semantic_virtual_children = ay_doc_children_;
        cb.semantic_info = ay_doc_info_;
        d.name = "AyPart";
        d.callbacks = &below;
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
        d.name = "AyDoc";
        d.base = round % 2 != 0 ? NULL : "AyPart";
        d.callbacks = &cb;
        d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        d.state_size = sizeof(AyDoc_);
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
        LNV_CHECK_EQ_INT(lnv_node_create(f.ui, id, &n), g_ay_doc.fail ? LNV_ERR_IO : LNV_OK);
        LNV_CHECK_EQ_U64(g_ay_doc.asked, 0u);
        if (!g_ay_doc.fail) {
            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
            LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(n), NULL, 0u), 2u);
            LNV_CHECK(g_ay_doc.asked > 0u);
        }
        pk_step(&f);
        LNV_CHECK_EQ_U64(g_ay_doc.early, 0u);
        pk_close(&f);
    }
}

/* What a popup shows has no parent. That it is there while it has the focus is told as a change of the window. */
static void test_a11y_hidden_popup_with_the_focus(void)
{
    uint32_t how;
    for (how = AY_SELF; how <= AY_ALL; ++how) {
        PkUi f;
        LnvNode pop, none = {0u};
        LnvPopupDesc pd = lnv_popup_desc_default();
        if (!ay_open_(&f, false)) return;
        pop = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "one");
        LNV_CHECK_OK(lnv_node_detach(f.ui, pop));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, pop, LNV_PROP_FOCUSABLE, true));
        ay_hide_(&f, pop, how);
        pd.content = pop;
        pd.flags = LNV_POPUP_NO_FOCUS;
        LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
        pk_step(&f);
        g_ay_log.text[0] = '\0';
        AY_TREE("0");
        LNV_CHECK_OK(lnv_node_focus(f.ui, pop, LNV_FOCUS_PROGRAM));
        AY_TREE("0(1)");
        AY_LOGGED("structure#0 focus#1 ");
        LNV_CHECK_OK(lnv_node_focus(f.ui, none, LNV_FOCUS_PROGRAM));
        AY_TREE("0");
        AY_LOGGED("structure#0 focus#99 ");
        pk_close(&f);
    }
}

/* A widget that says fewer parts when it writes their numbers than when it has been asked how many: only those that it has written. */
static void test_a11y_fewer_parts(void)
{
    static const struct { uint32_t count, left; } all[] = {{5u, 2u}, {5u, 0u}, {100u, 40u}, {300u, 40u}};
    static LnvSemanticId ids[400];
    size_t i, k;
    for (i = 0u; i < LNV_ARRAY_COUNT(all); ++i) {
        PkUi f;
        LnvNode n;
        uint32_t heard = 0u;
        const char *at;
        if (!ay_open_(&f, false)) return;
        n = ay_add_(&f, ay_class_(f.ui), lnv_ui_root(f.ui), NULL);
        g_ay.count = all[i].count;
        pk_step(&f);
        g_ay.fewer = all[i].count - all[i].left;
        memset(ids, 0, sizeof(ids));
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(n), ids, 400u), all[i].left);
        for (k = 0u; k < 400u; ++k) {
            LNV_CHECK(ids[k].node.id == (k < all[i].left ? n.id : 0u) && ids[k].sub_id == (k < all[i].left ? (uint32_t)k + 1u : 0u));
        }
        memset(ids, 0, sizeof(ids));
        LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(n), ids, 1u), all[i].left);
        LNV_CHECK(ids[0].sub_id == (all[i].left > 0u ? 1u : 0u) && ids[1].node.id == 0u);
        g_ay_log.text[0] = '\0';
        lnv_node_destroy(f.ui, n);
        pk_step(&f);
        for (at = g_ay_log.text; (at = strstr(at, "destroyed#1.")) != NULL; at += 12) {
            LNV_CHECK_EQ_INT(atoi(at + 12), (int)++heard);
        }
        LNV_CHECK_EQ_U64(heard, all[i].left);
        pk_close(&f);
    }
}

/* ==== The numbers of the parts =============================================================== */

/* As ui_custom.h has them. */
static uint32_t ay_row_id_(uint64_t row) { return (uint32_t)(row % 0x7FFFFFFFu) + 1u; }
static uint64_t ay_row_of_(uint64_t first_in_view, uint32_t id)
{
    const uint64_t base = first_in_view % 0x7FFFFFFFu;
    return first_in_view + ((uint64_t)(id - 1u) + 0x7FFFFFFFu - base) % 0x7FFFFFFFu;
}

static void test_a11y_row_numbers(void)
{
    static const uint64_t firsts[] = {0u, 1u, 0x7FFFFFFDu, 0x7FFFFFFEu, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFDu, 0x1F4000000u,
                                      0x7FFFFFFFull * 0x7FFFFFFFull - 3u, 0xFFFFFFFFFFFFFF00ull};
    size_t i;
    uint64_t k;
    for (i = 0u; i < sizeof(firsts) / sizeof(firsts[0]); ++i) {
        for (k = 0u; k < 100u; ++k) {
            const uint32_t id = ay_row_id_(firsts[i] + k);
            LNV_CHECK(id != 0u && id < 0x80000000u);
            LNV_CHECK(ay_row_of_(firsts[i], id) == firsts[i] + k);
            if (k > 0u) LNV_CHECK(id != ay_row_id_(firsts[i] + k - 1u));
        }
    }
}

/* KI-1258: A node mutated and destroyed in the same frame must not emit any pending
 * change or live-region events after NODE_DESTROYED (neither v1 nor v2 observer). An
 * announcement such as "Row deleted" comes from the window instead. */
static void test_a11y_destroyed_drops_pending_events(void)
{
    int v2;
    for (v2 = 0; v2 < 2; ++v2) {
        PkUi f;
        LnvNode cb, tf, live, box, child;
        if (!ay_open_(&f, v2 != 0)) return;
        cb = ay_add_(&f, LNV_WIDGET_CHECK_BOX, lnv_ui_root(f.ui), "cb");       /* #1 */
        tf = ay_add_(&f, LNV_WIDGET_TEXT_FIELD, lnv_ui_root(f.ui), "tf");      /* #2 */
        live = ay_add_(&f, LNV_WIDGET_TEXT, lnv_ui_root(f.ui), "live");        /* #3 */
        box = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "box");             /* #4 */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, live, LNV_PROP_ACCESSIBLE_LIVE_REGION, LNV_LIVE_POLITE));
        pk_step(&f);
        g_ay_log.text[0] = '\0';

        LNV_CHECK_OK(lnv_node_set_bool(f.ui, cb, LNV_PROP_CHECKED, true));
        lnv_node_destroy(f.ui, cb);

        {
            LnvTextRange sel = {0u, 2u};
            LNV_CHECK_OK(lnv_node_set_string(f.ui, tf, LNV_PROP_TEXT, "abc"));
            LNV_CHECK_OK(lnv_text_field_set_selection(f.ui, tf, sel));
            lnv_node_destroy(f.ui, tf);
        }

        LNV_CHECK_OK(lnv_node_set_string(f.ui, live, LNV_PROP_TEXT, "hi"));
        LNV_CHECK_OK(lnv_ui_semantic_announce(f.ui, lnv_semantic_id_node(live), LNV_LIVE_ASSERTIVE, "bang"));
        lnv_node_destroy(f.ui, live);

        child = ay_add_(&f, LNV_WIDGET_BUTTON, box, "kid");                    /* #5 */
        LNV_UNUSED(child);
        LNV_CHECK_OK(lnv_node_set_string(f.ui, box, LNV_PROP_ACCESSIBLE_NAME, "box2"));
        lnv_node_destroy(f.ui, box);

        pk_step(&f);
        LNV_CHECK(strstr(g_ay_log.text, "destroyed#1 ") != NULL);
        LNV_CHECK(strstr(g_ay_log.text, "destroyed#2 ") != NULL);
        LNV_CHECK(strstr(g_ay_log.text, "destroyed#3 ") != NULL);
        LNV_CHECK(strstr(g_ay_log.text, "destroyed#4 ") != NULL);
        LNV_CHECK(strstr(g_ay_log.text, "state#1") == NULL);
        LNV_CHECK(strstr(g_ay_log.text, "value#2") == NULL);
        LNV_CHECK(strstr(g_ay_log.text, "sel#2") == NULL);
        LNV_CHECK(strstr(g_ay_log.text, "name#3") == NULL);
        LNV_CHECK(strstr(g_ay_log.text, "live#3") == NULL);
        LNV_CHECK(strstr(g_ay_log.text, "live#0 ") != NULL); /* what was announced is not lost: the window says it */
        LNV_CHECK(strstr(g_ay_log.text, "structure#4") == NULL);
        LNV_CHECK(strstr(g_ay_log.text, "name#4") == NULL);
        pk_close(&f);
    }
}

/* KI-1259: A focused container inside an accessibleHidden=subtree exposes only itself with no real
 * children; semantic_parent of its descendants returns {0} and mutating its real children emits no STRUCTURE_CHANGED. */
static void test_a11y_hidden_subtree_focused_container(void)
{
    int mode;
    for (mode = 0; mode < 2; ++mode) {
        PkUi f;
        LnvNode h, c, g, extra;
        LnvSemanticId parent_id;
        if (!ay_open_(&f, false)) return;
        h = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "h");      /* #1 */
        c = ay_add_(&f, g_ay_log.box, h, "c");                      /* #2 */
        g = ay_add_(&f, LNV_WIDGET_BUTTON, c, "g");                 /* #3 */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, h, LNV_PROP_FOCUSABLE, true));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, c, LNV_PROP_FOCUSABLE, true));
        ay_hide_(&f, h, AY_ALL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, mode == 0 ? c : h, LNV_FOCUS_PROGRAM));
        pk_step(&f);
        g_ay_log.text[0] = '\0';

        if (mode == 0) {
            AY_TREE("0(2)");
            LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(c), NULL, 0u), 0u);
            LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(f.ui, lnv_semantic_id_node(c)).node.id, lnv_ui_root(f.ui).id);
            parent_id = lnv_ui_semantic_parent(f.ui, lnv_semantic_id_node(g));
            LNV_CHECK_EQ_U64(parent_id.node.id, 0u);
            extra = ay_add_(&f, LNV_WIDGET_BUTTON, c, "extra");
            AY_LOGGED("");
            lnv_node_destroy(f.ui, extra);
            pk_step(&f);
            LNV_CHECK(strstr(g_ay_log.text, "structure#2") == NULL);
        } else {
            AY_TREE("0(1)");
            LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(h), NULL, 0u), 0u);
            LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(f.ui, lnv_semantic_id_node(h)).node.id, lnv_ui_root(f.ui).id);
            LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(f.ui, lnv_semantic_id_node(c)).node.id, 0u);
            LNV_CHECK_EQ_U64(lnv_ui_semantic_parent(f.ui, lnv_semantic_id_node(g)).node.id, 0u);
            extra = ay_add_(&f, LNV_WIDGET_BUTTON, h, "extra");
            AY_LOGGED("");
            lnv_node_destroy(f.ui, extra);
            pk_step(&f);
            LNV_CHECK(strstr(g_ay_log.text, "structure#1") == NULL);
        }
        pk_close(&f);
    }
}

static LnvResult ay_text_unit_cb_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t unit, uint32_t off,
                                  uint32_t *out_s, uint32_t *out_e)
{
    LNV_UNUSED(sub_id);
    LNV_UNUSED(unit);
    LNV_UNUSED(off);
    ay_doc_ask_(self);
    *out_s = 0u;
    *out_e = 0u;
    return LNV_OK;
}

static LnvResult ay_text_rects_cb_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t s, uint32_t e,
                                   LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total)
{
    LNV_UNUSED(sub_id);
    LNV_UNUSED(s);
    LNV_UNUSED(e);
    LNV_UNUSED(out_rects);
    LNV_UNUSED(max_rects);
    ay_doc_ask_(self);
    *out_total = 0u;
    return LNV_OK;
}

static LnvResult ay_text_hit_cb_(const LnvWidgetSelf *self, uint32_t sub_id, LnvVec2 pt, uint32_t *out_off)
{
    LNV_UNUSED(sub_id);
    LNV_UNUSED(pt);
    ay_doc_ask_(self);
    *out_off = 0u;
    return LNV_OK;
}

static LnvResult ay_text_base_init_(const LnvWidgetSelf *self)
{
    LnvSemanticId sid = lnv_semantic_id_node(self->node);
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t s = 0u, e = 0u, total = 0u, off = 0u;
    LnvRect r = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(self->ui, sid, 0u, 0u, &s, &e));
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(self->ui, sid, 0u, 0u, &r, 1u, &total));
    if (n != NULL) {
        n->layout.has_arranged = true;
        n->layout.bounds = lnv_rect(0.0f, 0.0f, 100.0f, 20.0f);
        LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(self->ui, sid, lnv_vec2(10.0f, 10.0f), &off));
        n->layout.has_arranged = false;
        n->layout.bounds = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    }
    return LNV_OK;
}

/* KI-2308: a widget of an application may say that it is a list of tabs. It is no TabView, and its state is its own. */
typedef struct AyTabs_ {
    unsigned char mark[512];
} AyTabs_;

static LnvResult ay_tabs_init_(const LnvWidgetSelf *self)
{
    memset(self->state, 0xA5, sizeof(AyTabs_));
    return LNV_OK;
}

static LnvResult ay_tabs_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io)
{
    LNV_UNUSED(self);
    if (sub_id == 0u) {
        io->base.role = LNV_ROLE_TAB_LIST;
        io->base.actions |= LNV_SEM_ACTION_SET_VALUE;
    }
    return LNV_OK;
}

static void test_a11y_a_tab_list_that_is_no_tab_view(void)
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvSemanticInfo info = lnv_semantic_info_init();
    const LnvValue second = lnv_value_int(1);
    LnvWidgetClassId id = 0u;
    LnvNode tabs = {0u};
    uint32_t i, other = 0u;
    PkUi f;
    if (!ay_open_(&f, false)) return;
    cb = lnv_widget_callbacks_init();
    cb.init = ay_tabs_init_;
    cb.semantic_info = ay_tabs_info_;
    d.name = "AyTabs";
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &cb;
    d.state_size = sizeof(AyTabs_);
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
    LNV_CHECK_OK(lnv_node_create(f.ui, id, &tabs));
    for (i = 0u; i < 3u; ++i) {
        LnvNode page = {0u};
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &page));
        LNV_CHECK_OK(lnv_node_append(f.ui, tabs, page));
    }
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), tabs));
    pk_step(&f);
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(tabs), &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_TAB_LIST);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action(f.ui, tabs, LNV_SEM_ACTION_SET_VALUE, &second), LNV_ERR_UNSUPPORTED);
    for (i = 0u; i < sizeof(AyTabs_); ++i) {
        if (((const unsigned char *)lnv_ui_get_node_(f.ui, tabs)->widget_state)[i] != 0xA5u) other++;
    }
    LNV_CHECK_EQ_U64(other, 0u);
    pk_step(&f);
    pk_close(&f);
}

/* KI-1267: lnv_ui_semantic_text_{unit_range,rects,hit_test} must use lnv_uisem_class_ so a derived
 * class's callbacks are never invoked before its init has completed. */
static void test_a11y_text_semantics_not_before_init(void)
{
    static LnvWidgetCallbacks base_cb, der_cb;
    PkUi f;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode n = {0u};
    LnvSemanticId sid;
    uint32_t s = 0u, e = 0u, total = 0u, off = 0u;
    LnvRect r = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    if (!ay_open_(&f, false)) return;
    memset(&g_ay_doc, 0, sizeof(g_ay_doc));
    base_cb = lnv_widget_callbacks_init();
    der_cb = lnv_widget_callbacks_init();
    base_cb.init = ay_text_base_init_;
    der_cb.init = ay_doc_init_;
    der_cb.semantic_text_unit_range = ay_text_unit_cb_;
    der_cb.semantic_text_rects = ay_text_rects_cb_;
    der_cb.semantic_text_hit_test = ay_text_hit_cb_;

    d.name = "AyTextBase";
    d.callbacks = &base_cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));

    d.name = "AyTextDer";
    d.base = "AyTextBase";
    d.callbacks = &der_cb;
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    d.state_size = sizeof(AyDoc_);
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));

    LNV_CHECK_OK(lnv_node_create(f.ui, id, &n));
    LNV_CHECK_EQ_U64(g_ay_doc.asked, 0u);
    LNV_CHECK_EQ_U64(g_ay_doc.early, 0u);

    /* After init completes, all three text semantic callbacks are invoked normally. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
    pk_step(&f);
    sid = lnv_semantic_id_node(n);
    LNV_CHECK_OK(lnv_ui_semantic_text_unit_range(f.ui, sid, 0u, 0u, &s, &e));
    LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, sid, 0u, 0u, &r, 1u, &total));
    LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, sid, lnv_vec2(10.0f, 10.0f), &off));
    LNV_CHECK_EQ_U64(g_ay_doc.asked, 3u);
    LNV_CHECK_EQ_U64(g_ay_doc.early, 0u);
    pk_close(&f);
}

/* ==== A value that a screen reader sets ====================================================== */

typedef struct AyTold { uint32_t value, change, commit; char order[16]; } AyTold;

static void ay_told_(LnvUi *ui, LnvUiEvent *e, void *user)
{
    AyTold *t = (AyTold *)user;
    const size_t n = strlen(t->order);
    LNV_UNUSED(ui);
    if (e->type == LNV_UI_EVENT_VALUE_CHANGED) ++t->value;
    if (e->type == LNV_UI_EVENT_CHANGE) ++t->change;
    if (e->type == LNV_UI_EVENT_VALUE_COMMITTED) ++t->commit;
    if (n + 1u < sizeof(t->order)) t->order[n] = e->type == LNV_UI_EVENT_VALUE_CHANGED ? 'v' : e->type == LNV_UI_EVENT_CHANGE ? 'c' : 'd';
}

static void ay_expect_told_(AyTold *t, const char *want, int line)
{
    if (strcmp(t->order, want) != 0) lnv_test_failf(__FILE__, line, "the application was told \"%s\", not \"%s\"", t->order, want);
    memset(t, 0, sizeof(*t));
}
#define AY_TOLD(t, want) ay_expect_told_((t), (want), __LINE__)

/* The application hears of it as if somebody had used the keys (KI-2266): the sound gets louder, not only the slider longer. */
static void test_a11y_told_like_the_keys(void)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_VALUE_CHANGED, LNV_UI_EVENT_CHANGE, LNV_UI_EVENT_VALUE_COMMITTED};
    static const LnvWidgetClassId classes[] = {LNV_WIDGET_SLIDER, LNV_WIDGET_TEXT_FIELD, LNV_WIDGET_TEXT_AREA, LNV_WIDGET_SPIN_BOX};
    PkUi f;
    LnvNode n[4];
    AyTold told;
    LnvValue v;
    LnvSemanticId id;
    uint32_t i, k;
    memset(&told, 0, sizeof(told));
    if (!pk_open(&f, false)) return;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    for (i = 0u; i < LNV_ARRAY_COUNT(classes); ++i) {
        LNV_CHECK_OK(lnv_node_create(f.ui, classes[i], &n[i]));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n[i]));
        for (k = 0u; k < LNV_ARRAY_COUNT(types); ++k) LNV_CHECK_OK(lnv_node_on(f.ui, n[i], types[k], 0u, ay_told_, &told, NULL));
    }
    pk_step(&f);
    memset(&told, 0, sizeof(told));

    id = lnv_semantic_id_node(n[0]);                                    /* 0 to 100, and no steps: a tenth of the way */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_INCREMENT, NULL));
    LNV_CHECK_NEAR(lnv_node_get_float(f.ui, n[0], LNV_PROP_VALUE), 10.0f, 1e-4f);
    AY_TOLD(&told, "vcd");
    LNV_CHECK_OK(lnv_node_set_float(f.ui, n[0], LNV_PROP_MAX, 1.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, n[0], LNV_PROP_VALUE, 0.5f));
    memset(&told, 0, sizeof(told));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_DECREMENT, NULL));
    LNV_CHECK_NEAR(lnv_node_get_float(f.ui, n[0], LNV_PROP_VALUE), 0.4f, 1e-4f);
    AY_TOLD(&told, "vcd");
    v = lnv_value_float(1.0f);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v));
    AY_TOLD(&told, "vcd");
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_INCREMENT, NULL));   /* it is at the end: nothing has happened */
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SET_VALUE, &v));
    AY_TOLD(&told, "");

    v = lnv_value_string("spoken", 6u);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(n[1]), LNV_SEM_ACTION_SET_VALUE, &v));
    AY_TOLD(&told, "vc");
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(n[1]), LNV_SEM_ACTION_SET_VALUE, &v));
    AY_TOLD(&told, "");
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(n[2]), LNV_SEM_ACTION_SET_VALUE, &v));
    pk_step(&f);
    AY_TOLD(&told, "vc");
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(n[3]), LNV_SEM_ACTION_INCREMENT, NULL));
    LNV_CHECK(told.change == 1u && told.commit == 1u);
    pk_close(&f);
}

/* KI-2149: fast path when no node/rule/default has set accessibleHidden, plus 1,000-value depth timing. */
static void ki2149_noop_obs_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    uint32_t *seen = (uint32_t *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(events);
    if (seen != NULL) *seen += count;
}

/* The fastest of the rounds: a machine that does something else at the same time only makes them slower. */
static double ki2149_measure_depth_ms_(uint32_t depth, bool with_observer)
{
    enum { N = 1000, ROUNDS = 5 };
    PkUi f;
    LnvNode parent, sliders[N];
    uint32_t d, i, r, seen = 0u;
    int64_t best = INT64_MAX;
    if (!pk_open(&f, false)) return 0.0;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    parent = lnv_ui_root(f.ui);
    for (d = 1u; d < depth; ++d) {
        LnvNode box = {0u};
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &box));
        LNV_CHECK_OK(lnv_node_append(f.ui, parent, box));
        parent = box;
    }
    for (i = 0u; i < N; ++i) {
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_SLIDER, &sliders[i]));
        LNV_CHECK_OK(lnv_node_append(f.ui, parent, sliders[i]));
    }
    pk_step(&f);
    if (with_observer) LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, ki2149_noop_obs_, &seen));

    for (r = 0u; r < ROUNDS; ++r) {
        const float val = (float)(r + 1u);
        const int64_t t0 = lnv_time_now_ns();
        int64_t took;
        for (i = 0u; i < N; ++i) {
            (void)lnv_node_set_float(f.ui, sliders[i], LNV_PROP_VALUE, val);
        }
        pk_step(&f);
        took = lnv_time_now_ns() - t0;
        if (took < best) best = took;
    }
    LNV_CHECK(!f.ui->sem_any_hidden);
    if (with_observer) LNV_CHECK_EQ_U64(seen, (uint64_t)N * ROUNDS);
    pk_close(&f);
    return (double)best / 1e6;
}

static void test_a11y_hidden_fast_path(void)
{
    double ms_no_obs, ms_d1, ms_d13, ms_d25;

    ms_no_obs = ki2149_measure_depth_ms_(25u, false);
    ms_d1 = ki2149_measure_depth_ms_(1u, true);
    ms_d13 = ki2149_measure_depth_ms_(13u, true);
    ms_d25 = ki2149_measure_depth_ms_(25u, true);
    printf("  [KI-2149 1000 values] no_obs(d25)=%.3f ms, d1=%.3f ms, d13=%.3f ms, d25=%.3f ms\n",
           ms_no_obs, ms_d1, ms_d13, ms_d25);
    /* Without ancestor walk when no accessibleHidden is used, depth 25 must not scale linearly with depth. */
    LNV_CHECK(ms_d25 < ms_d1 * 2.0 + 0.5);

    /* Functional check: theme rule, class default_rules, and class prop_defaults must all disable the fast path. */
    {
        /* 1. Theme style rule sets accessibleHidden = subtree. */
        PkUi f;
        LnvNode box, btn;
        LnvStyleSetter s;
        LnvStyleRule r;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvTheme *th = NULL;
        if (!ay_open_(&f, false)) return;
        box = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "box"); /* #1 */
        btn = ay_add_(&f, LNV_WIDGET_BUTTON, box, "btn");          /* #2 */
        LNV_UNUSED(btn);
        pk_step(&f);
        AY_TREE("0(1(2))");

        memset(&s, 0, sizeof(s));
        s.property = "accessibleHidden";
        s.value = lnv_value_enum(AY_ALL);
        memset(&r, 0, sizeof(r));
        r.style_class = "mute";
        r.setters = &s;
        r.setter_count = 1u;
        td.rules = &r;
        td.rule_count = 1u;
        LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &th));
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
        LNV_CHECK_OK(lnv_node_add_class(f.ui, box, "mute"));
        pk_step(&f);
        LNV_CHECK(f.ui->sem_any_hidden);
        AY_TREE("0");
        lnv_theme_release(th);
        pk_close(&f);
    }
    {
        /* 2. Custom class default_rules sets accessibleHidden = self. */
        PkUi f;
        LnvStyleSetter s;
        LnvStyleRule r;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId cid = 0u;
        LnvNode wrap, btn;
        if (!ay_open_(&f, false)) return;
        memset(&s, 0, sizeof(s));
        s.property = "accessibleHidden";
        s.value = lnv_value_enum(AY_SELF);
        memset(&r, 0, sizeof(r));
        r.setters = &s;
        r.setter_count = 1u;
        d.name = "Ki2149SelfHide";
        d.content = LNV_CONTENT_MULTIPLE;
        d.semantic_role = LNV_ROLE_GROUP;
        d.default_rules = &r;
        d.default_rule_count = 1u;
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cid));
        wrap = ay_add_(&f, cid, lnv_ui_root(f.ui), "wrap"); /* #1 */
        btn = ay_add_(&f, LNV_WIDGET_BUTTON, wrap, "btn");  /* #2 */
        LNV_UNUSED(btn);
        pk_step(&f);
        LNV_CHECK(f.ui->sem_any_hidden);
        AY_TREE("0(2)");
        pk_close(&f);
    }
    {
        /* 3. Custom class prop_defaults sets accessibleHidden = subtree. */
        static const char *const k_hide_vals[] = {"none", "self", "subtree"};
        PkUi f;
        LnvPropertyDesc prop;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId cid = 0u;
        LnvNode hide, btn;
        if (!ay_open_(&f, false)) return;
        memset(&prop, 0, sizeof(prop));
        prop.name = "accessibleHidden";
        prop.type = LNV_VALUE_ENUM;
        prop.value_names = k_hide_vals;
        prop.value_name_count = 3u;
        prop.default_value = lnv_value_enum(AY_ALL);
        d.name = "Ki2149PropDefHide";
        d.content = LNV_CONTENT_MULTIPLE;
        d.semantic_role = LNV_ROLE_GROUP;
        d.properties = &prop;
        d.property_count = 1u;
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cid));
        LNV_CHECK(f.ui->sem_any_hidden);
        hide = ay_add_(&f, cid, lnv_ui_root(f.ui), "hide"); /* #1 */
        btn = ay_add_(&f, LNV_WIDGET_BUTTON, hide, "btn");  /* #2 */
        LNV_UNUSED(btn);
        pk_step(&f);
        AY_TREE("0");
        pk_close(&f);
    }
}

/* KI-2175: moving, detaching, or turning into another viewport's root a focused node (or a subtree
 * containing it) inside accessibleHidden=subtree must emit STRUCTURE_CHANGED where it used to appear. */
static void test_a11y_hidden_focused_moved_and_viewport(void)
{
    /* Case 1: reparent focused node out of accessibleHidden=subtree into a visible sibling. */
    {
        PkUi f;
        LnvNode outer, hidden, mid, btn, dest;
        if (!ay_open_(&f, false)) return;
        outer = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "outer"); /* #1 */
        hidden = ay_add_(&f, g_ay_log.box, outer, "hidden");           /* #2 */
        mid = ay_add_(&f, g_ay_log.box, hidden, "mid");                /* #3 */
        btn = ay_add_(&f, LNV_WIDGET_BUTTON, mid, "btn");              /* #4 */
        dest = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "dest");   /* #5 */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, outer, LNV_PROP_FOCUSABLE, false));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, hidden, LNV_PROP_FOCUSABLE, false));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, mid, LNV_PROP_FOCUSABLE, false));
        ay_hide_(&f, hidden, AY_ALL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
        pk_step(&f);
        AY_TREE("0(1(4) 5)");
        g_ay_log.text[0] = '\0';

        LNV_CHECK_OK(lnv_node_append(f.ui, dest, btn));
        pk_step(&f);
        AY_TREE("0(1 5(4))");
        LNV_CHECK(strstr(g_ay_log.text, "structure#1 ") != NULL);
        LNV_CHECK(strstr(g_ay_log.text, "structure#5 ") != NULL);
        pk_close(&f);
    }

    /* Case 2: reparent intermediate container holding focused node out of hidden1 into hidden2. */
    {
        PkUi f;
        LnvNode outer, hidden1, mid, btn, dest, hidden2;
        if (!ay_open_(&f, false)) return;
        outer = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "outer"); /* #1 */
        hidden1 = ay_add_(&f, g_ay_log.box, outer, "hidden1");         /* #2 */
        mid = ay_add_(&f, g_ay_log.box, hidden1, "mid");               /* #3 */
        btn = ay_add_(&f, LNV_WIDGET_BUTTON, mid, "btn");              /* #4 */
        dest = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "dest");   /* #5 */
        hidden2 = ay_add_(&f, g_ay_log.box, dest, "hidden2");          /* #6 */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, outer, LNV_PROP_FOCUSABLE, false));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, hidden1, LNV_PROP_FOCUSABLE, false));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, mid, LNV_PROP_FOCUSABLE, false));
        ay_hide_(&f, hidden1, AY_ALL);
        ay_hide_(&f, hidden2, AY_ALL);
        LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
        pk_step(&f);
        AY_TREE("0(1(4) 5)");
        g_ay_log.text[0] = '\0';

        LNV_CHECK_OK(lnv_node_append(f.ui, hidden2, mid));
        pk_step(&f);
        AY_TREE("0(1 5)");
        LNV_CHECK(strstr(g_ay_log.text, "structure#1 ") != NULL);
        pk_close(&f);
    }

    /* Case 3: detach focused node directly, and detach container holding focused node. */
    {
        int sub;
        for (sub = 0; sub < 2; ++sub) {
            PkUi f;
            LnvNode outer, hidden, mid, btn;
            if (!ay_open_(&f, false)) return;
            outer = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "outer"); /* #1 */
            hidden = ay_add_(&f, g_ay_log.box, outer, "hidden");           /* #2 */
            mid = ay_add_(&f, g_ay_log.box, hidden, "mid");                /* #3 */
            btn = ay_add_(&f, LNV_WIDGET_BUTTON, mid, "btn");              /* #4 */
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, outer, LNV_PROP_FOCUSABLE, false));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, hidden, LNV_PROP_FOCUSABLE, false));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, mid, LNV_PROP_FOCUSABLE, false));
            ay_hide_(&f, hidden, AY_ALL);
            LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
            pk_step(&f);
            AY_TREE("0(1(4))");
            g_ay_log.text[0] = '\0';

            LNV_CHECK_OK(lnv_node_detach(f.ui, sub == 0 ? btn : mid));
            pk_step(&f);
            AY_TREE("0(1)");
            LNV_CHECK(strstr(g_ay_log.text, "structure#1 ") != NULL);
            lnv_node_destroy(f.ui, sub == 0 ? btn : mid);
            pk_close(&f);
        }
    }

    /* Case 4: focused node (or container holding focused node) becomes another viewport's root. */
    {
        int sub;
        for (sub = 0; sub < 2; ++sub) {
            PkUi f;
            LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
            LnvViewportId vp = 0u;
            LnvNode outer, hidden, mid, btn, target;
            if (!ay_open_(&f, false)) return;
            outer = ay_add_(&f, g_ay_log.box, lnv_ui_root(f.ui), "outer"); /* #1 */
            hidden = ay_add_(&f, g_ay_log.box, outer, "hidden");           /* #2 */
            mid = ay_add_(&f, g_ay_log.box, hidden, "mid");                /* #3 */
            btn = ay_add_(&f, LNV_WIDGET_BUTTON, mid, "btn");              /* #4 */
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, outer, LNV_PROP_FOCUSABLE, false));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, hidden, LNV_PROP_FOCUSABLE, false));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, mid, LNV_PROP_FOCUSABLE, false));
            ay_hide_(&f, hidden, AY_ALL);
            LNV_CHECK_OK(lnv_node_focus(f.ui, btn, LNV_FOCUS_PROGRAM));
            pk_step(&f);
            AY_TREE("0(1(4))");
            g_ay_log.text[0] = '\0';

            m.width = m.height = 100.0f;
            m.content_scale = 1.0f;
            target = (sub == 0) ? btn : mid;
            LNV_REQUIRE(lnv_ui_viewport_create_(f.ui, target, "Win2", lnv_rect(0.0f, 0.0f, 100.0f, 100.0f), &m, &vp) == LNV_OK);
            pk_step(&f);
            AY_TREE("0(1)");
            LNV_CHECK(strstr(g_ay_log.text, "structure#1 ") != NULL);

            LNV_CHECK_OK(lnv_ui_viewport_destroy_(f.ui, vp, false));
            pk_close(&f);
        }
    }
}

LNV_TEST_SUITE(ui_a11y) = {
    {"ui.a11y.told_like_the_keys", test_a11y_told_like_the_keys},
    {"ui.a11y.changes", test_a11y_changes},
    {"ui.a11y.nobody_listens", test_a11y_nobody_listens},
    {"ui.a11y.children_in_part", test_a11y_children_in_part},
    {"ui.a11y.focus_in_a_part", test_a11y_focus_in_a_part},
    {"ui.a11y.structure", test_a11y_structure},
    {"ui.a11y.hidden", test_a11y_hidden},
    {"ui.a11y.hidden_self_with_the_focus", test_a11y_hidden_self_with_the_focus},
    {"ui.a11y.hidden_and_taken_out", test_a11y_hidden_and_taken_out},
    {"ui.a11y.hidden_root", test_a11y_hidden_root},
    {"ui.a11y.hidden_and_windows", test_a11y_hidden_and_windows},
    {"ui.a11y.hidden_hit_test", test_a11y_hidden_hit_test},
    {"ui.a11y.hidden_live_region", test_a11y_hidden_live_region},
    {"ui.a11y.hidden_by_a_style", test_a11y_hidden_by_a_style},
    {"ui.a11y.hidden_any", test_a11y_hidden_any},
    {"ui.a11y.not_before_init", test_a11y_not_before_init},
    {"ui.a11y.hidden_popup_with_the_focus", test_a11y_hidden_popup_with_the_focus},
    {"ui.a11y.fewer_parts", test_a11y_fewer_parts},
    {"ui.a11y.row_numbers", test_a11y_row_numbers},
    {"ui.a11y.destroyed_drops_pending_events", test_a11y_destroyed_drops_pending_events},
    {"ui.a11y.hidden_subtree_focused_container", test_a11y_hidden_subtree_focused_container},
    {"ui.a11y.a_tab_list_that_is_no_tab_view", test_a11y_a_tab_list_that_is_no_tab_view},
    {"ui.a11y.text_semantics_not_before_init", test_a11y_text_semantics_not_before_init},
    {"ui.a11y.hidden_fast_path", test_a11y_hidden_fast_path},
    {"ui.a11y.hidden_focused_moved_and_viewport", test_a11y_hidden_focused_moved_and_viewport},
};
LNV_TEST_SUITE_COUNT(ui_a11y);
