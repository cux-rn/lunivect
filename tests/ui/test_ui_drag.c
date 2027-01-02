/*
 * Lunivect UI tests - dragging between controls and what a host needs for more (RFC-0040 §14 items 1 and 3).
 * SPDX-License-Identifier: MIT
 *
 * Pointer events are made up; there is no window and no drag of the system. Everything that a node hears is written to a
 * line of text, and the tests compare that line.
 */
#include "ui_drag_internal.h"
#include "lnv_test.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Fixture ================================================================================= */

typedef struct DrUi DrUi;

typedef struct DrNode {
    DrUi *f;
    const char *name;
    LnvNode node;
    /* as a source */
    bool starts;                 /* calls lnv_ui_start_drag in onDragPrepare */
    LnvUiEventType starts_in;    /* or in this event */
    bool handles_prepare;
    LnvUiDragDesc desc;
    LnvResult started;
    /* as a target */
    bool answers;
    LnvDragAction answer;
    const char *answer_type;
    bool handles_over;
    LnvResult answered;
    /* anything else, after the line has been written */
    void (*hook)(struct DrNode *self, LnvUiEvent *ev);
    LnvUiEventType hook_in;
} DrNode;

#define DR_MAX_NODES 12

struct DrUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t now;
    char log[4096];
    size_t len;
    bool quiet;
    bool no_memory;              /* events may get lost */
    DrNode nodes[DR_MAX_NODES];
    uint32_t count;
    uint32_t cursor_calls;
    LnvSystemCursor cursor;
    void (*on_cursor)(DrUi *f);  /* what the application does when it is told of the cursor */
    LnvViewportId viewport;      /* where dr_pointer happens */
};

static void dr_log(DrUi *f, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
static void dr_log(DrUi *f, const char *fmt, ...)
{
    va_list args;
    int n;
    if (f->quiet || f->len >= sizeof(f->log) - 1u) return;
    if (f->len > 0u) f->log[f->len++] = ' ';
    va_start(args, fmt);
    n = vsnprintf(f->log + f->len, sizeof(f->log) - f->len, fmt, args);
    va_end(args);
    if (n > 0) f->len += (size_t)n < sizeof(f->log) - f->len ? (size_t)n : sizeof(f->log) - f->len - 1u;
}

static void dr_expect_at(DrUi *f, int line, const char *want)
{
    f->log[f->len] = '\0';
    if (strcmp(f->log, want) != 0) lnv_test_failf(__FILE__, line, "heard:\n    %s\n  wanted:\n    %s", f->log, want);
    f->len = 0u;
    f->log[0] = '\0';
}
#define DR_EXPECT(f, want) dr_expect_at((f), __LINE__, (want))

static const char *dr_action(LnvDragAction a)
{
    switch (a) {
    case LNV_DRAG_ACTION_NONE: return "none";
    case LNV_DRAG_ACTION_COPY: return "copy";
    case LNV_DRAG_ACTION_MOVE: return "move";
    case LNV_DRAG_ACTION_LINK: return "link";
    default: return "?";
    }
}

static void dr_place(char out[32], const LnvDropPlace *p)
{
    out[0] = '\0';
    if (p->where == LNV_DROP_BEFORE) (void)snprintf(out, 32u, "@before%u", (unsigned)p->index);
    if (p->where == LNV_DROP_ON) (void)snprintf(out, 32u, "@on%u", (unsigned)p->index);
}

static void dr_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    DrNode *self = (DrNode *)user;
    DrUi *f = self->f;
    char place[32];
    switch (ev->type) {
    case LNV_UI_EVENT_DRAG_PREPARE: {
        const LnvDragPrepareEventArgs *a = (const LnvDragPrepareEventArgs *)ev->args;
        LNV_CHECK(a->size == sizeof(*a) && a->items != NULL);
        dr_log(f, "prepare(%s)", self->name);
        if (self->starts && self->starts_in == 0u) self->started = lnv_ui_start_drag(ui, self->node, &self->desc);
        if (self->handles_prepare) ev->handled = true;
        break;
    }
    case LNV_UI_EVENT_DRAG_OVER: {
        const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
        LNV_CHECK(a->size == sizeof(*a) && a->items != NULL && a->type != NULL);
        LNV_CHECK((a->proposed & a->allowed) == a->proposed && a->proposed != 0u);
        LNV_CHECK(a->external == (a->local_type == NULL && a->local == NULL) || !a->external);
        dr_place(place, &a->place);
        dr_log(f, "over(%s%s%s%s %s %s)", self->name, place, (a->flags & LNV_DRAG_OVER_ENTERED) != 0u ? " new" : "",
               (a->flags & LNV_DRAG_OVER_DWELL) != 0u ? " dwell" : "", dr_action(a->proposed), a->type);
        if (self->answers) self->answered = lnv_ui_drop_accept(ui, self->answer, self->answer_type);
        if (self->handles_over) ev->handled = true;
        break;
    }
    case LNV_UI_EVENT_DRAG_LEAVE: dr_log(f, "leave(%s)", self->name); break;
    case LNV_UI_EVENT_DROP: {
        const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
        LNV_CHECK(a->size == sizeof(*a) && a->items != NULL && a->type != NULL);
        dr_place(place, &a->place);
        dr_log(f, "drop(%s%s %s %s", self->name, place, dr_action(a->action), a->type);
        if (a->result != LNV_OK) {
            dr_log(f, "failed)");
            LNV_CHECK(a->data == NULL && a->files == NULL);
        } else if (a->files != NULL) {
            uint32_t i;
            for (i = 0u; i < a->file_count; ++i) dr_log(f, "[%s]", a->files[i]);
            dr_log(f, "%u skipped)", (unsigned)a->skipped);
        } else if (a->data != NULL) {
            dr_log(f, "'%.*s')", (int)a->data_size, (const char *)a->data);
        } else {
            dr_log(f, "-)");
        }
        break;
    }
    case LNV_UI_EVENT_DRAG_FINISH: {
        const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
        LNV_CHECK(a->size == sizeof(*a) && a->items != NULL);
        LNV_CHECK(!a->remove_source || a->action == LNV_DRAG_ACTION_MOVE);
        LNV_CHECK(!(a->cancelled && a->action != LNV_DRAG_ACTION_NONE));
        dr_log(f, "finish(%s %s%s%s%s%s%s)", self->name, dr_action(a->action), a->remove_source ? " remove" : "",
               a->cancelled ? " cancelled" : "", a->external ? " external" : "", a->outside ? " outside" : "",
               a->result != LNV_OK ? " failed" : "");
        break;
    }
    case LNV_UI_EVENT_DRAG_START: dr_log(f, "start(%s)", self->name); break;
    case LNV_UI_EVENT_DRAG_MOVE: dr_log(f, "move(%s)", self->name); break;
    case LNV_UI_EVENT_DRAG_END: dr_log(f, "end(%s)", self->name); break;
    case LNV_UI_EVENT_POINTER_CANCEL: dr_log(f, "cancel(%s)", self->name); break;
    case LNV_UI_EVENT_LONG_PRESS: dr_log(f, "long(%s)", self->name); break;
    case LNV_UI_EVENT_CLICK: dr_log(f, "click(%s)", self->name); break;
    case LNV_UI_EVENT_KEY_DOWN: dr_log(f, "key(%s)", self->name); break;
    default: break;
    }
    if (self->starts && self->starts_in == ev->type) self->started = lnv_ui_start_drag(ui, self->node, &self->desc);
    if (self->hook != NULL && self->hook_in == ev->type) self->hook(self, ev);
}

static LnvResult dr_host_open(void *user, const char *title_utf8, LnvRect placement_hint, LnvViewportId viewport,
                              uint64_t *out_host_win_id)
{
    LNV_UNUSED(user);
    LNV_UNUSED(title_utf8);
    LNV_UNUSED(placement_hint);
    *out_host_win_id = viewport;
    return LNV_OK;
}

static void dr_host_close(void *user, uint64_t host_win_id)
{
    LNV_UNUSED(user);
    LNV_UNUSED(host_win_id);
}

static LnvResult dr_host_cursor(void *user, LnvSystemCursor cursor)
{
    DrUi *f = (DrUi *)user;
    f->cursor = cursor;
    f->cursor_calls++;
    if (f->on_cursor != NULL) f->on_cursor(f);
    return LNV_OK;
}

static void dr_step(DrUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now += ms * 1000000LL;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void dr_listen(DrNode *n, LnvUiEventType type)
{
    LNV_CHECK_OK(lnv_node_on(n->f->ui, n->node, type, 0u, dr_handler, n, NULL));
}

/* A node of `widget` in `parent` that writes down what it hears. */
static DrNode *dr_node(DrUi *f, LnvNode parent, LnvWidgetClassId widget, const char *name, LnvRect r)
{
    static const LnvUiEventType types[] = { LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_OVER, LNV_UI_EVENT_DRAG_LEAVE,
                                            LNV_UI_EVENT_DROP, LNV_UI_EVENT_DRAG_FINISH };
    DrNode *n = &f->nodes[f->count++];
    size_t i;
    memset(n, 0, sizeof(*n));
    n->f = f;
    n->name = name;
    n->desc = lnv_ui_drag_desc_default();
    n->started = LNV_ERR_NOT_IMPLEMENTED;
    n->answered = LNV_ERR_NOT_IMPLEMENTED;
    LNV_CHECK(f->count <= DR_MAX_NODES);
    LNV_CHECK_OK(lnv_node_create(f->ui, widget, &n->node));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n->node));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(r.x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(r.y)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_HEIGHT, lnv_length_dp(r.h)));
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) dr_listen(n, types[i]);
    return n;
}

static void dr_types(DrNode *n, const char *types)
{
    LNV_CHECK_OK(lnv_node_set_string(n->f->ui, n->node, LNV_PROP_DROP_TYPES, types));
}

static bool dr_open_with(DrUi *f, const LnvUiDragHost *host)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices services;
    memset(f, 0, sizeof(*f));
    memset(&services, 0, sizeof(services));
    services.size = (uint32_t)sizeof(services);
    services.user = f;
    services.set_cursor = dr_host_cursor;
    services.create_floating_window = dr_host_open;
    services.destroy_floating_window = dr_host_close;
    ud.host = &services;
    f->now = 1000000000LL;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) !=
            LNV_OK ||
        lnv_ui_enable_drag_drop(f->ui, host) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "fixture");
        return false;
    }
    return true;
}

/* The usual scene: a card at (10, 10) 40 x 20 that can be dragged as "app/card", and a box at (100, 10) 80 x 60 that
 * takes such cards, both in an Absolute that fills the 400 x 300 of the window. */
typedef struct DrScene {
    DrUi f;
    LnvNode board;
    DrNode *card;
    DrNode *box;
} DrScene;

static bool dr_scene_with(DrScene *s, const LnvUiDragHost *host)
{
    if (!dr_open_with(&s->f, host)) return false;
    LNV_CHECK_OK(lnv_node_create(s->f.ui, LNV_WIDGET_ABSOLUTE, &s->board));
    LNV_CHECK_OK(lnv_node_append(s->f.ui, lnv_ui_root(s->f.ui), s->board));
    s->card = dr_node(&s->f, s->board, LNV_WIDGET_PANEL, "card", lnv_rect(10.0f, 10.0f, 40.0f, 20.0f));
    s->box = dr_node(&s->f, s->board, LNV_WIDGET_PANEL, "box", lnv_rect(100.0f, 10.0f, 80.0f, 60.0f));
    s->card->starts = true;
    s->card->desc.local_type = "app/card";
    s->card->desc.local = s;
    dr_types(s->box, "app/card");
    dr_step(&s->f, 16);
    return true;
}

static bool dr_scene(DrScene *s) { return dr_scene_with(s, NULL); }

static void dr_close(DrUi *f)
{
    LnvAllocStats st;
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static uint64_t dr_allocs(DrUi *f)
{
    LnvAllocStats st;
    lnv_tracking_allocator_stats(&f->tracker, &st);
    return st.total_count;
}

/* ---- input ---------------------------------------------------------------------------------- */

static void dr_pointer(DrUi *f, LnvEventType type, LnvPointerType kind, uint64_t id, LnvPointerButton button, float x, float y,
                       LnvKeyMods mods)
{
    LnvEvent ev;
    LnvResult r;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = kind;
    ev.u.pointer.pointer_id = id;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.button = button;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.mods = mods;
    r = lnv_ui_push_event_viewport(f->ui, f->viewport, &ev);
    LNV_CHECK(r == LNV_OK || (f->no_memory && r == LNV_ERR_OUT_OF_MEMORY));
}

static void dr_down(DrUi *f, float x, float y)
{
    dr_pointer(f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, x, y, 0u);
    dr_step(f, 16);
}

static void dr_move(DrUi *f, float x, float y)
{
    dr_pointer(f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, x, y, 0u);
    dr_step(f, 16);
}

static void dr_up(DrUi *f, float x, float y)
{
    dr_pointer(f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, x, y, 0u);
    dr_step(f, 16);
}

static void dr_key(DrUi *f, LnvEventType type, LnvKey key, LnvKeyMods mods, bool repeat)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    ev.u.key.repeat = repeat;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    dr_step(f, 16);
}

static void dr_window(DrUi *f, LnvEventType type)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    dr_step(f, 16);
}

/* Presses the card and drags it over nothing. */
static void dr_lift(DrScene *s)
{
    dr_down(&s->f, 20.0f, 20.0f);
    dr_move(&s->f, 60.0f, 100.0f);
    DR_EXPECT(&s->f, "prepare(card)");
    LNV_CHECK_OK(s->card->started);
}

static LnvStates dr_states(DrNode *n)
{
    const LnvUiNode_ *u = lnv_ui_get_node_(n->f->ui, n->node);
    return u != NULL ? u->states : 0u;
}

/* ==== One drag ================================================================================ */

static void test_move(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 23.0f, 22.0f);
    DR_EXPECT(&s.f, "");
    dr_move(&s.f, 25.0f, 20.0f);
    DR_EXPECT(&s.f, "prepare(card)");
    LNV_CHECK_OK(s.card->started);
    LNV_CHECK((dr_states(s.card) & LNV_STATE_DRAGGED) != 0u);
    LNV_CHECK((dr_states(s.card) & (LNV_STATE_PRESSED | LNV_STATE_HOVER)) == 0u);
    dr_move(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card)");
    LNV_CHECK((dr_states(s.box) & LNV_STATE_DROP_TARGET) != 0u);
    LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) == 0u);
    dr_move(&s.f, 112.0f, 20.0f);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "over(box move app/card)"); /* once for the move, not again without one */
    dr_up(&s.f, 113.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box move app/card) drop(box move app/card -) finish(card move remove)");
    LNV_CHECK((dr_states(s.box) & LNV_STATE_DROP_TARGET) == 0u);
    LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) != 0u);
    LNV_CHECK((dr_states(s.card) & LNV_STATE_DRAGGED) == 0u);
    dr_up(&s.f, 113.0f, 20.0f);
    dr_down(&s.f, 20.0f, 20.0f);
    dr_up(&s.f, 20.0f, 20.0f);
    DR_EXPECT(&s.f, "");
    dr_close(&s.f);
}

/* Without anybody who starts a drag there are the same gestures as ever, and the same ones as without drag and drop. */
static void test_gestures_stay(void)
{
    int round;
    for (round = 0; round < 2; ++round) {
        DrScene s;
        if (!dr_scene(&s)) return;
        dr_listen(s.card, LNV_UI_EVENT_DRAG_START);
        dr_listen(s.card, LNV_UI_EVENT_DRAG_MOVE);
        dr_listen(s.card, LNV_UI_EVENT_DRAG_END);
        dr_listen(s.card, LNV_UI_EVENT_CLICK);
        s.card->starts = false;
        s.card->handles_prepare = round == 1;
        dr_down(&s.f, 20.0f, 20.0f);
        dr_move(&s.f, 110.0f, 20.0f);
        dr_move(&s.f, 111.0f, 20.0f);
        dr_up(&s.f, 111.0f, 20.0f);
        DR_EXPECT(&s.f, "prepare(card) start(card) move(card) end(card)");
        LNV_CHECK((dr_states(s.card) & LNV_STATE_DRAGGED) == 0u);
        dr_down(&s.f, 20.0f, 20.0f);
        dr_up(&s.f, 20.0f, 20.0f);
        DR_EXPECT(&s.f, "click(card)");
        dr_close(&s.f);
    }
}

/* Whoever is pressed is asked first; `handled` keeps the container from being asked. */
static void test_prepare_bubbles(void)
{
    DrScene s;
    DrNode *inner;
    if (!dr_scene(&s)) return;
    inner = dr_node(&s.f, s.card->node, LNV_WIDGET_PANEL, "inner", lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
    dr_step(&s.f, 16);
    dr_down(&s.f, 12.0f, 12.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "prepare(inner) prepare(card)");
    LNV_CHECK_OK(s.card->started);
    dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, false);
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "finish(card none cancelled)");
    inner->handles_prepare = true;
    dr_down(&s.f, 12.0f, 12.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "prepare(inner)");
    dr_up(&s.f, 60.0f, 100.0f);
    /* The first one who starts has it. */
    inner->handles_prepare = false;
    inner->starts = true;
    dr_down(&s.f, 12.0f, 12.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    LNV_CHECK_OK(inner->started);
    LNV_CHECK_EQ_INT(s.card->started, LNV_ERR_BUSY);
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "prepare(inner) prepare(card) finish(inner none)");
    /* Only the left button drags. */
    dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_RIGHT, 12.0f, 12.0f, 0u);
    dr_move(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "");
    dr_close(&s.f);
}

static void dr_count_event(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ++*(uint32_t *)user;
}

static void test_start_in_gestures(void)
{
    DrScene s;
    uint32_t moves = 0u;
    if (!dr_scene(&s)) return;
    LNV_CHECK_OK(lnv_node_on(s.f.ui, s.card->node, LNV_UI_EVENT_POINTER_MOVE, 0u, dr_count_event, &moves, NULL));
    dr_listen(s.card, LNV_UI_EVENT_DRAG_START);
    dr_listen(s.card, LNV_UI_EVENT_DRAG_END);
    dr_listen(s.card, LNV_UI_EVENT_DRAG_MOVE);
    dr_listen(s.card, LNV_UI_EVENT_POINTER_CANCEL);
    s.card->starts_in = LNV_UI_EVENT_DRAG_START;
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "prepare(card) start(card) cancel(card) end(card)");
    LNV_CHECK_OK(s.card->started);
    LNV_CHECK_EQ_U64(moves, 0u);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    dr_close(&s.f);
}

/* ==== Actions ================================================================================= */

static void test_actions(void)
{
    static const struct {
        LnvDragAction source, target;
        LnvKeyMods mods;
        const char *want;
    } k[] = {
        { 3u, 3u, 0u, "move" },
        { 3u, 1u, 0u, "copy" },
        { 1u, 3u, 0u, "copy" },
        { 5u, 7u, 0u, "copy" },
        { 4u, 7u, 0u, "link" },
#if defined(__APPLE__)
        { 7u, 7u, LNV_MOD_ALT, "copy" },
        { 7u, 7u, LNV_MOD_SUPER, "move" },
        { 7u, 7u, LNV_MOD_CTRL, "link" },
        { 3u, 3u, LNV_MOD_CTRL, "move" },
#else
        { 7u, 7u, LNV_MOD_CTRL, "copy" },
        { 7u, 7u, LNV_MOD_SHIFT, "move" },
        { 7u, 7u, LNV_MOD_CTRL | LNV_MOD_SHIFT, "link" },
        { 3u, 3u, LNV_MOD_CTRL | LNV_MOD_SHIFT, "move" }, /* a link is not to be had */
        { 1u, 3u, LNV_MOD_SHIFT, "copy" },
#endif
    };
    size_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        DrScene s;
        char want[128];
        LnvValue v;
        if (!dr_scene(&s)) return;
        s.card->desc.allowed = k[i].source;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_FLAGS;
        v.u.bits = k[i].target;
        LNV_CHECK_OK(lnv_node_set(s.f.ui, s.box->node, LNV_PROP_DROP_ACTIONS, &v));
        dr_lift(&s);
        dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 110.0f, 20.0f, k[i].mods);
        dr_step(&s.f, 16);
        (void)snprintf(want, sizeof(want), "over(box new %s app/card)", k[i].want);
        DR_EXPECT(&s.f, want);
        dr_close(&s.f);
    }
}

/* A target that can do nothing that the source allows is not one. */
static void test_no_common_action(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    s.card->desc.allowed = LNV_DRAG_ACTION_LINK;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    dr_close(&s.f);
}

static void test_modifiers_without_a_move(void)
{
#if defined(__APPLE__)
    const LnvKey key = LNV_KEY_SCANCODE_MASK | 0xE2u;
    const LnvKeyMods mod = LNV_MOD_ALT;
#else
    const LnvKey key = LNV_KEY_SCANCODE_MASK | 0xE0u;
    const LnvKeyMods mod = LNV_MOD_CTRL;
#endif
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card)");
    dr_key(&s.f, LNV_EVENT_KEY_DOWN, key, mod, false);
    DR_EXPECT(&s.f, "over(box copy app/card)");
    dr_key(&s.f, LNV_EVENT_KEY_UP, key, 0u, false);
    DR_EXPECT(&s.f, "over(box move app/card)");
    dr_key(&s.f, LNV_EVENT_KEY_DOWN, key, mod, false);
    dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, 110.0f, 20.0f, mod);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "over(box copy app/card) drop(box copy app/card -) finish(card copy)");
    dr_close(&s.f);
}

/* The keys count as they are when the drag begins, not as they were when the button went down. */
static void test_modifiers_at_the_start(void)
{
#if defined(__APPLE__)
    const LnvKeyMods mod = LNV_MOD_ALT;
#else
    const LnvKeyMods mod = LNV_MOD_CTRL;
#endif
    int way;
    for (way = 0; way < 4; ++way) {
        DrScene s;
        bool before = (way & 1) != 0, now = (way & 2) != 0;
        if (!dr_scene(&s)) return;
        dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, 20.0f, 20.0f, before ? mod : 0u);
        dr_step(&s.f, 16);
        dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 110.0f, 20.0f, now ? mod : 0u);
        dr_step(&s.f, 16);
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, now ? "prepare(card) over(box new copy app/card)" : "prepare(card) over(box new move app/card)");
        dr_close(&s.f);
    }
}

/* ==== Ends without a drop ===================================================================== */

static void dr_cancel_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_ui_cancel_drag(self->f->ui));
}

static void test_cancel(void)
{
    int way;
    for (way = 0; way < 8; ++way) {
        DrScene s;
        if (!dr_scene(&s)) return;
        dr_lift(&s);
        dr_move(&s.f, 110.0f, 20.0f);
        DR_EXPECT(&s.f, "over(box new move app/card)");
        switch (way) {
        case 0: dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, false); break;
        case 1:
            dr_pointer(&s.f, LNV_EVENT_POINTER_CANCEL, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 110.0f, 20.0f, 0u);
            dr_step(&s.f, 16);
            break;
        case 2: dr_window(&s.f, LNV_EVENT_WINDOW_FOCUS_LOST); break;
        case 3:
            lnv_node_destroy(s.f.ui, s.card->node);
            dr_step(&s.f, 16);
            break;
        case 4:
            LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
            LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
            break;
        case 5: /* in a handler of the target */
            s.box->hook = dr_cancel_hook;
            s.box->hook_in = LNV_UI_EVENT_DRAG_OVER;
            dr_move(&s.f, 111.0f, 20.0f);
            DR_EXPECT(&s.f, "over(box move app/card) leave(box) finish(card none cancelled)");
            dr_step(&s.f, 16);
            break;
        case 6: /* pressed again without a release: nobody has told us */
            dr_down(&s.f, 300.0f, 200.0f);
            break;
        default:
            lnv_ui_destroy(s.f.ui);
            s.f.ui = NULL;
            break;
        }
        if (way != 5) DR_EXPECT(&s.f, "leave(box) finish(card none cancelled)");
        if (s.f.ui != NULL) {
            LNV_CHECK((dr_states(s.box) & LNV_STATE_DROP_TARGET) == 0u);
            dr_move(&s.f, 112.0f, 20.0f);
            dr_up(&s.f, 112.0f, 20.0f);
            DR_EXPECT(&s.f, "");
            LNV_CHECK((dr_states(s.card) & LNV_STATE_DRAGGED) == 0u);
        }
        dr_close(&s.f);
    }
}

/* Escape ends the drag and nothing else, however long the key is held; the rest of the press belongs to nobody. */
static void test_escape(void)
{
    DrScene s;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvNode menu;
    if (!dr_scene(&s)) return;
    LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_PANEL, &menu));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, menu, LNV_PROP_WIDTH, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, menu, LNV_PROP_HEIGHT, lnv_length_dp(10.0f)));
    dr_listen(s.box, LNV_UI_EVENT_CLICK);
    dr_lift(&s);
    pd.content = menu;
    pd.anchor = s.box->node;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(s.f.ui, &pd));
    dr_step(&s.f, 16);
    dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, false);
    DR_EXPECT(&s.f, "finish(card none cancelled)");
    dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, true);
    LNV_CHECK(lnv_uipop_is_open_(s.f.ui, menu));
    dr_key(&s.f, LNV_EVENT_KEY_UP, LNV_KEY_ESCAPE, 0u, false);
    dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, false);
    LNV_CHECK(!lnv_uipop_is_open_(s.f.ui, menu));
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) == 0u);
    dr_up(&s.f, 110.0f, 20.0f);
    LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) != 0u);
    DR_EXPECT(&s.f, "");
    dr_down(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "click(box)");
    lnv_node_destroy(s.f.ui, menu);
    dr_close(&s.f);
}

static void test_let_go_over_nothing(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_lift(&s);
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    dr_lift(&s);
    dr_move(&s.f, -20.0f, 50.0f);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_NOT_ALLOWED);
    dr_up(&s.f, -20.0f, 50.0f);
    DR_EXPECT(&s.f, "finish(card none outside)");
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_DEFAULT);
    dr_close(&s.f);
}

/* The cursor says "not here" only as long as there is a drag, however it ends. */
static void test_cursor(void)
{
    int way;
    for (way = 0; way < 6; ++way) {
        DrScene s;
        if (!dr_scene(&s)) return;
        s.card->desc.flags = LNV_UI_DRAG_NO_PREVIEW;
        dr_lift(&s);
        LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_NOT_ALLOWED);
        dr_move(&s.f, 110.0f, 20.0f);
        LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_DEFAULT);
        dr_move(&s.f, 60.0f, 100.0f);
        LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_NOT_ALLOWED);
        switch (way) {
        case 0:
            dr_pointer(&s.f, LNV_EVENT_POINTER_CANCEL, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 60.0f, 100.0f, 0u);
            dr_step(&s.f, 16);
            break;
        case 1: LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui)); break;
        case 2: dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, false); break;
        case 3: dr_window(&s.f, LNV_EVENT_WINDOW_FOCUS_LOST); break;
        case 4: lnv_node_destroy(s.f.ui, s.card->node); break;
        default: dr_up(&s.f, 60.0f, 100.0f); break;
        }
        LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_DEFAULT);
        dr_close(&s.f);
    }
}

/* Cancelled by a handler while the release is dealt with: no button is down any more, so nothing is waited for. */
static void test_cancelled_with_the_release(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_lift(&s);
    s.box->hook = dr_cancel_hook;
    s.box->hook_in = LNV_UI_EVENT_DRAG_OVER;
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) leave(box) finish(card none cancelled)");
    LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) != 0u);
    dr_move(&s.f, 60.0f, 100.0f);
    LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) == 0u);
    dr_close(&s.f);
}

static void dr_buttons(DrUi *f, LnvEventType type, float x, float y, uint32_t buttons)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = buttons;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    dr_step(f, 16);
}

/* After a cancel the rest of the press belongs to nobody. The release may never come, if it was in another window: a host
 * that tells which buttons are down says so with the next move. Without that it takes the next press. */
static void test_release_that_never_comes(void)
{
    int tells;
    for (tells = 0; tells < 2; ++tells) {
        DrScene s;
        uint32_t left = tells != 0 ? LNV_BUTTON_MASK(LNV_BUTTON_LEFT) : 0u;
        if (!dr_scene(&s)) return;
        dr_buttons(&s.f, LNV_EVENT_POINTER_DOWN, 20.0f, 20.0f, left);
        dr_buttons(&s.f, LNV_EVENT_POINTER_MOVE, 60.0f, 100.0f, left);
        dr_window(&s.f, LNV_EVENT_WINDOW_FOCUS_LOST);
        DR_EXPECT(&s.f, "prepare(card) finish(card none cancelled)");
        dr_buttons(&s.f, LNV_EVENT_POINTER_MOVE, 110.0f, 20.0f, left); /* still down */
        LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) == 0u);
        dr_buttons(&s.f, LNV_EVENT_POINTER_MOVE, 111.0f, 20.0f, 0u);
        LNV_CHECK(((dr_states(s.box) & LNV_STATE_HOVER) != 0u) == (tells != 0));
        dr_buttons(&s.f, LNV_EVENT_POINTER_DOWN, 111.0f, 20.0f, left);
        LNV_CHECK((dr_states(s.box) & LNV_STATE_HOVER) != 0u);
        dr_buttons(&s.f, LNV_EVENT_POINTER_UP, 111.0f, 20.0f, 0u);
        DR_EXPECT(&s.f, "");
        dr_close(&s.f);
    }
}

/* ==== Nodes that go away ====================================================================== */

static LnvNode g_dr_victim;

static void dr_destroy_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    lnv_node_destroy(self->f->ui, g_dr_victim);
}

static void test_destroyed_in_handlers(void)
{
    static const LnvUiEventType types[] = { LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_OVER, LNV_UI_EVENT_DRAG_LEAVE,
                                            LNV_UI_EVENT_DROP, LNV_UI_EVENT_DRAG_FINISH };
    static const char *const want[5][3] = {
        /* the card, the box, all of it */
        { "prepare(card) finish(card none cancelled)",
          "prepare(card) finish(card none)",
          "prepare(card) finish(card none cancelled)" },
        { "prepare(card) over(box new move app/card) leave(box) finish(card none cancelled)",
          "prepare(card) over(box new move app/card) finish(card none)",
          "prepare(card) over(box new move app/card) leave(box) finish(card none cancelled)" },
        { "prepare(card) over(box new move app/card) leave(box) finish(card none cancelled)",
          "prepare(card) over(box new move app/card) leave(box) finish(card none)",
          "prepare(card) over(box new move app/card) leave(box) finish(card none cancelled)" },
        /* In onDrop the source goes: nobody knows yet what the target will say, so nothing must be deleted. */
        { "prepare(card) over(box new move app/card) drop(box move app/card -) finish(card none)",
          "prepare(card) over(box new move app/card) drop(box move app/card -) finish(card move remove)",
          "prepare(card) over(box new move app/card) drop(box move app/card -) finish(card none)" },
        { "prepare(card) over(box new move app/card) drop(box move app/card -) finish(card move remove)",
          "prepare(card) over(box new move app/card) drop(box move app/card -) finish(card move remove)",
          "prepare(card) over(box new move app/card) drop(box move app/card -) finish(card move remove)" },
    };
    size_t i, k;
    for (i = 0u; i < 5u; ++i) {
        for (k = 0u; k < 3u; ++k) {
            DrScene s;
            DrNode *who;
            if (!dr_scene(&s)) return;
            who = types[i] == LNV_UI_EVENT_DRAG_PREPARE || types[i] == LNV_UI_EVENT_DRAG_FINISH ? s.card : s.box;
            who->hook = dr_destroy_hook;
            who->hook_in = types[i];
            g_dr_victim = k == 0u ? s.card->node : k == 1u ? s.box->node : s.board;
            dr_down(&s.f, 20.0f, 20.0f);
            dr_move(&s.f, 60.0f, 100.0f);
            dr_move(&s.f, 110.0f, 20.0f);
            if (types[i] == LNV_UI_EVENT_DRAG_LEAVE) dr_move(&s.f, 60.0f, 100.0f);
            dr_up(&s.f, types[i] == LNV_UI_EVENT_DRAG_LEAVE ? 60.0f : 110.0f, 20.0f);
            DR_EXPECT(&s.f, want[i][k]);
            dr_step(&s.f, 16);
            dr_close(&s.f);
        }
    }
}

static float dr_offset(DrUi *f, LnvNode view);

/* The application does something in the hit_test of a control of its own, or when it is told of the cursor (KI-2068). */
enum { DR_ENDS_SOURCE, DR_ENDS_CANCEL, DR_ENDS_BOX, DR_ENDS_ITSELF, DR_ENDS_ALL, DR_ENDS_ANOTHER, DR_ENDS_COUNT };

typedef struct DrEnds {
    DrScene *s;
    LnvNode hit;        /* the control with the hit_test */
    uint32_t what;
    uint32_t left;      /* in the call that is so many away, 0: not at all */
    bool in_cursor;
    uint32_t finishes, others; /* onDragFinish of the card and of the box */
    uint32_t started;   /* drags of the box */
    LnvNode view;       /* a view that scrolls, and where it was then */
    float offset;
} DrEnds;

static DrEnds g_dr_ends;

static void dr_ends_now(void)
{
    DrScene *s = g_dr_ends.s;
    LnvUi *ui = s->f.ui;
    if (g_dr_ends.left == 0u || --g_dr_ends.left != 0u) return;
    if (g_dr_ends.view.id != 0u) g_dr_ends.offset = dr_offset(&s->f, g_dr_ends.view);
    switch (g_dr_ends.what) {
    case DR_ENDS_SOURCE: lnv_node_destroy(ui, s->card->node); break;
    case DR_ENDS_CANCEL: LNV_CHECK_OK(lnv_ui_cancel_drag(ui)); break;
    case DR_ENDS_BOX: lnv_node_destroy(ui, s->box->node); break;
    case DR_ENDS_ITSELF: lnv_node_destroy(ui, g_dr_ends.hit); break;
    case DR_ENDS_ALL: lnv_node_destroy(ui, s->board); break;
    default: { /* the source goes, and the next drag begins */
        LnvUiDragDesc d = lnv_ui_drag_desc_default();
        d.local_type = "app/card";
        lnv_node_destroy(ui, s->card->node);
        if (lnv_ui_start_drag(ui, s->box->node, &d) == LNV_OK) g_dr_ends.started++;
        break;
    }
    }
}

static bool dr_ends_hit_test(const LnvWidgetSelf *self, LnvVec2 pt)
{
    LNV_UNUSED(self);
    if (!g_dr_ends.in_cursor) dr_ends_now();
    return pt.x >= 0.0f && pt.y >= 0.0f && pt.x < 80.0f && pt.y < 60.0f;
}

static void dr_ends_cursor(DrUi *f)
{
    LNV_UNUSED(f);
    if (g_dr_ends.in_cursor) dr_ends_now();
}

static void dr_ends_finish_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    if (self == g_dr_ends.s->card) g_dr_ends.finishes++;
    else g_dr_ends.others++;
}

/* A control of the class with the hit_test at `r`, over everything else. */
static LnvNode dr_ends_control(DrScene *s, LnvRect r)
{
    static LnvWidgetCallbacks callbacks;
    LnvWidgetClassDesc cd;
    LnvWidgetClassId id = 0u;
    LnvNode n = { 0u };
    callbacks = lnv_widget_callbacks_init();
    callbacks.hit_test = dr_ends_hit_test;
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "Ends";
    cd.base = "Control";
    cd.callbacks = &callbacks;
    LNV_CHECK_OK(lnv_ui_register_widget(s->f.ui, &cd, &id));
    LNV_CHECK_OK(lnv_node_create(s->f.ui, id, &n));
    LNV_CHECK_OK(lnv_node_append(s->f.ui, s->board, n));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(r.x)));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(r.y)));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    LNV_CHECK_OK(lnv_node_set_length(s->f.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(r.h)));
    LNV_CHECK_OK(lnv_node_set_enum(s->f.ui, n, LNV_PROP_CURSOR, LNV_CURSOR_POINTER));
    return n;
}

/* false: the application was not called that often. */
static bool dr_ends_once(uint32_t script, uint32_t nth)
{
    DrScene s;
    DrUi *f = &s.f;
    uint32_t i;
    bool reached;
    if (!dr_scene(&s)) return false;
    f->quiet = true;
    g_dr_ends.s = &s;
    g_dr_ends.left = 0u;
    g_dr_ends.finishes = g_dr_ends.others = g_dr_ends.started = 0u;
    g_dr_ends.view.id = 0u;
    g_dr_ends.hit = dr_ends_control(&s, lnv_rect(200.0f, 10.0f, 80.0f, 60.0f));
    f->on_cursor = dr_ends_cursor;
    s.card->desc.text = "what is dragged"; /* has to be there still when the types are compared */
    s.card->desc.flags = LNV_UI_DRAG_NO_PREVIEW;
    s.card->hook = s.box->hook = dr_ends_finish_hook;
    s.card->hook_in = s.box->hook_in = LNV_UI_EVENT_DRAG_FINISH;
    dr_types(s.box, "text/plain");
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, s.card->node, LNV_PROP_CURSOR, LNV_CURSOR_POINTER));
    dr_step(f, 16);
    dr_down(f, 20.0f, 20.0f);
    g_dr_ends.left = nth;
    dr_move(f, 60.0f, 100.0f);
    dr_move(f, 110.0f, 20.0f);
    switch (script) {
    case 0u: /* here and there, and dropped after a while */
        dr_move(f, 210.0f, 20.0f);
        dr_step(f, 16);
        dr_move(f, 120.0f, 30.0f);
        dr_step(f, 800);
        dr_up(f, 120.0f, 30.0f);
        break;
    case 1u:
        dr_move(f, 210.0f, 20.0f);
        dr_key(f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, false);
        dr_up(f, 210.0f, 20.0f);
        break;
    case 2u: dr_up(f, 110.0f, 20.0f); break;
    default:
        dr_move(f, 60.0f, 200.0f);
        dr_window(f, LNV_EVENT_WINDOW_FOCUS_LOST);
        dr_up(f, 60.0f, 200.0f);
        break;
    }
    reached = g_dr_ends.left == 0u;
    g_dr_ends.left = 0u;
    for (i = 0u; i < 3u; ++i) dr_step(f, 16);
    LNV_CHECK_EQ_U64(g_dr_ends.finishes, s.card->started == LNV_OK ? 1u : 0u); /* each drag is told of its end once */
    LNV_CHECK_EQ_U64(g_dr_ends.others, g_dr_ends.started);
    LNV_CHECK(!lnv_uidrag_get_(f->ui)->over && lnv_uidrag_get_(f->ui)->own == NULL);
    LNV_CHECK_EQ_U64(f->ui->callback_depth, 0u);
    dr_close(f);
    return reached;
}

static void test_ended_while_the_library_asks(void)
{
    uint32_t in_cursor, what, script, nth, times = 0u;
    for (in_cursor = 0u; in_cursor < 2u; ++in_cursor) {
        for (what = 0u; what < DR_ENDS_COUNT; ++what) {
            for (script = 0u; script < 4u; ++script) {
                g_dr_ends.in_cursor = in_cursor != 0u;
                g_dr_ends.what = what;
                for (nth = 1u; dr_ends_once(script, nth); ++nth) times++;
                if (lnv_test_current_failed()) {
                    printf("  %s, action %u, script %u, call %u\n", in_cursor != 0u ? "set_cursor" : "hit_test", (unsigned)what,
                           (unsigned)script, (unsigned)nth);
                    return;
                }
            }
        }
    }
    LNV_CHECK(times > 300u);
}

/* ==== Who is asked ============================================================================ */

static void test_parent_is_asked_after_a_refusal(void)
{
    DrScene s;
    DrNode *inner;
    if (!dr_scene(&s)) return;
    inner = dr_node(&s.f, s.box->node, LNV_WIDGET_PANEL, "inner", lnv_rect(0.0f, 0.0f, 30.0f, 30.0f));
    dr_types(inner, "app/card");
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 170.0f, 60.0f);
    DR_EXPECT(&s.f, "over(box new move app/card)");
    dr_move(&s.f, 110.0f, 20.0f); /* the one in the middle takes over */
    DR_EXPECT(&s.f, "over(inner new move app/card) leave(box)");
    LNV_CHECK((dr_states(inner) & LNV_STATE_DROP_TARGET) != 0u && (dr_states(s.box) & LNV_STATE_DROP_TARGET) == 0u);
    inner->answers = true;
    inner->answer = LNV_DRAG_ACTION_NONE;
    dr_move(&s.f, 111.0f, 20.0f);
    DR_EXPECT(&s.f, "over(inner move app/card) over(box new move app/card)");
    LNV_CHECK_OK(inner->answered);
    LNV_CHECK((dr_states(inner) & LNV_STATE_DROP_TARGET) == 0u && (dr_states(s.box) & LNV_STATE_DROP_TARGET) != 0u);
    inner->handles_over = true;
    dr_move(&s.f, 112.0f, 20.0f);
    DR_EXPECT(&s.f, "over(inner move app/card) leave(box)");
    LNV_CHECK((dr_states(s.box) & LNV_STATE_DROP_TARGET) == 0u);
    dr_up(&s.f, 112.0f, 20.0f);
    DR_EXPECT(&s.f, "leave(inner) finish(card none)");
    /* Of two that have been asked only the one that takes it gets onDrop, and the other one hears of the end first. */
    inner->handles_over = false;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(inner new move app/card) over(box new move app/card) leave(inner) drop(box move app/card -) "
                    "finish(card move remove)");
    dr_close(&s.f);
}

static void test_leave_comes_first(void)
{
    DrScene s;
    DrNode *next;
    if (!dr_scene(&s)) return;
    next = dr_node(&s.f, s.board, LNV_WIDGET_PANEL, "next", lnv_rect(200.0f, 10.0f, 80.0f, 60.0f));
    dr_types(next, "app/other, app/card");
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_move(&s.f, 210.0f, 20.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) leave(box) over(next new move app/card) leave(next)");
    LNV_CHECK_OK(lnv_node_set_bool(s.f.ui, next->node, LNV_PROP_ENABLED, false));
    dr_step(&s.f, 16);
    dr_move(&s.f, 210.0f, 20.0f);
    DR_EXPECT(&s.f, "");
    dr_types(next, "app/other");
    LNV_CHECK_OK(lnv_node_set_bool(s.f.ui, next->node, LNV_PROP_ENABLED, true));
    dr_step(&s.f, 16);
    dr_move(&s.f, 211.0f, 20.0f);
    DR_EXPECT(&s.f, "");
    dr_types(next, "app/*"); /* it changes its mind below a pointer that does not move */
    dr_step(&s.f, 16);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "over(next new move app/card)");
    dr_types(next, "");
    dr_step(&s.f, 16);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "leave(next)");
    dr_close(&s.f);
}

/* Something else comes below a pointer that rests: it is asked with the next frame, and a frame is asked for. */
static void test_layout_changes_below(void)
{
    DrScene s;
    int64_t deadline = INT64_MAX;
    if (!dr_scene(&s)) return;
    dr_lift(&s);
    dr_step(&s.f, 16);
    LNV_CHECK(!lnv_ui_needs_frame(s.f.ui, &deadline));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, s.box->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, s.box->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(80.0f)));
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "");
    LNV_CHECK(lnv_ui_needs_frame(s.f.ui, &deadline));
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "over(box new move app/card)");
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, s.box->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(200.0f)));
    dr_step(&s.f, 16);
    /* Before onDrop there is another look, so the box that has gone does not get it. */
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "leave(box) finish(card none)");
    dr_close(&s.f);
}

static void test_popups(void)
{
    DrScene s;
    DrNode *in_menu;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvNode menu;
    if (!dr_scene(&s)) return;
    LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_ABSOLUTE, &menu));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, menu, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, menu, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    in_menu = dr_node(&s.f, menu, LNV_WIDGET_PANEL, "item", lnv_rect(0.0f, 0.0f, 20.0f, 20.0f));
    dr_types(in_menu, "app/card");
    dr_lift(&s);
    pd.content = menu;
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = LNV_POPUP_MODAL;
    LNV_CHECK_OK(lnv_ui_open_popup(s.f.ui, &pd));
    dr_step(&s.f, 16);
    dr_move(&s.f, 110.0f, 20.0f); /* the dialog keeps the box from being reached */
    DR_EXPECT(&s.f, "");
    dr_move(&s.f, 170.0f, 130.0f);
    dr_up(&s.f, 170.0f, 130.0f);
    DR_EXPECT(&s.f, "over(item new move app/card) drop(item move app/card -) finish(card move remove)");
    lnv_ui_close_popup(s.f.ui, menu);
    lnv_node_destroy(s.f.ui, menu);
    dr_close(&s.f);
}

/* A tool window of the same UI: its own coordinates, its own targets, and it can be closed with a drag in it. */
static void test_viewports(void)
{
    int closes;
    for (closes = 0; closes < 2; ++closes) {
        DrScene s;
        DrNode *tool, *a, *b;
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        LnvViewportId viewport = LNV_VIEWPORT_MAIN;
        if (!dr_scene(&s)) return;
        tool = dr_node(&s.f, s.board, LNV_WIDGET_ABSOLUTE, "tool", lnv_rect(200.0f, 100.0f, 200.0f, 150.0f));
        a = dr_node(&s.f, tool->node, LNV_WIDGET_PANEL, "a", lnv_rect(10.0f, 10.0f, 40.0f, 20.0f));
        b = dr_node(&s.f, tool->node, LNV_WIDGET_PANEL, "b", lnv_rect(100.0f, 10.0f, 80.0f, 60.0f));
        a->starts = true;
        a->desc.local_type = "app/card";
        dr_types(b, "app/card");
        m.width = 200.0f;
        m.height = 150.0f;
        LNV_REQUIRE(lnv_ui_viewport_create_(s.f.ui, tool->node, "Tool", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, &viewport) ==
                    LNV_OK);
        dr_step(&s.f, 16);
        s.f.viewport = viewport;
        dr_down(&s.f, 20.0f, 20.0f);
        dr_move(&s.f, 60.0f, 100.0f);
        dr_move(&s.f, 110.0f, 20.0f);
        DR_EXPECT(&s.f, "prepare(a) prepare(tool) over(b new move app/card)");
        if (closes != 0) {
            LNV_CHECK_OK(lnv_ui_viewport_destroy_(s.f.ui, viewport, true));
            dr_step(&s.f, 16);
            DR_EXPECT(&s.f, "leave(b) finish(a none cancelled)");
        } else {
            dr_up(&s.f, 110.0f, 20.0f);
            DR_EXPECT(&s.f, "drop(b move app/card -) finish(a move remove)");
        }
        dr_close(&s.f);
    }
}

/* Neither a disabled control nor one in a disabled group is asked. */
static void test_disabled_targets(void)
{
    DrScene s;
    DrNode *group;
    if (!dr_scene(&s)) return;
    group = dr_node(&s.f, s.board, LNV_WIDGET_ABSOLUTE, "group", lnv_rect(200.0f, 100.0f, 100.0f, 100.0f));
    dr_types(dr_node(&s.f, group->node, LNV_WIDGET_PANEL, "in", lnv_rect(0.0f, 0.0f, 50.0f, 50.0f)), "app/card");
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 210.0f, 110.0f);
    DR_EXPECT(&s.f, "over(in new move app/card)");
    LNV_CHECK_OK(lnv_node_set_bool(s.f.ui, group->node, LNV_PROP_ENABLED, false));
    dr_step(&s.f, 16);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "leave(in)");
    LNV_CHECK_OK(lnv_node_set_bool(s.f.ui, s.box->node, LNV_PROP_ENABLED, false));
    dr_step(&s.f, 16);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    dr_close(&s.f);
}

/* ==== Answers ================================================================================= */

static void test_answers(void)
{
    static const char *const files[] = {
#if defined(_WIN32)
        "C:\\a b.txt"
#else
        "/a b.txt"
#endif
    };
    DrScene s;
    if (!dr_scene(&s)) return;
    LNV_CHECK_EQ_INT(lnv_ui_drop_accept(s.f.ui, LNV_DRAG_ACTION_NONE, NULL), LNV_ERR_PRECONDITION);
    s.card->desc.text = "hello";
    s.card->desc.files = files;
    s.card->desc.file_count = 1u;
    dr_types(s.box, "app/card, text/plain, text/uri-list");
    s.box->answers = true;
    s.box->answer = LNV_DRAG_ACTION_COPY;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    LNV_CHECK_OK(s.box->answered);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box copy app/card -) finish(card copy)");
    s.box->answer_type = "text/plain";
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box copy text/plain 'hello') finish(card copy)");
    s.box->answer_type = "text/uri-list";
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
#if defined(_WIN32)
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box copy text/uri-list [C:\\a b.txt] 0 skipped) finish(card copy)");
#else
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box copy text/uri-list [/a b.txt] 0 skipped) finish(card copy)");
#endif
    /* What is not on offer cannot be asked for, and then the proposal stands. */
    s.box->answer_type = "image/png";
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK_EQ_INT(s.box->answered, LNV_ERR_INVALID_ARGUMENT);
    s.box->answer_type = NULL;
    s.box->answer = LNV_DRAG_ACTION_LINK;
    dr_move(&s.f, 111.0f, 20.0f);
    LNV_CHECK_EQ_INT(s.box->answered, LNV_ERR_INVALID_ARGUMENT);
    s.box->answer = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dr_move(&s.f, 112.0f, 20.0f);
    LNV_CHECK_EQ_INT(s.box->answered, LNV_ERR_INVALID_ARGUMENT);
    dr_up(&s.f, 112.0f, 20.0f);
    s.f.len = 0u;
    LNV_CHECK_EQ_INT(lnv_ui_drop_accept(s.f.ui, LNV_DRAG_ACTION_NONE, NULL), LNV_ERR_PRECONDITION);
    dr_close(&s.f);
}

static void dr_refuse_drop_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_EQ_INT(lnv_ui_drop_accept(self->f->ui, LNV_DRAG_ACTION_COPY, "text/plain"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_ui_cancel_drag(self->f->ui)); /* too late, and no error */
    LNV_CHECK_OK(lnv_ui_drop_accept(self->f->ui, LNV_DRAG_ACTION_NONE, NULL));
}

/* A move must not delete anything that nobody has taken. */
static void test_nothing_taken(void)
{
    DrScene s;
    DrNode *deaf;
    uint32_t previews = 0u;
    if (!dr_scene(&s)) return;
    s.box->hook = dr_refuse_drop_hook;
    s.box->hook_in = LNV_UI_EVENT_DROP;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card none)");
    /* A control that has forgotten onDrop. */
    deaf = &s.f.nodes[s.f.count++];
    memset(deaf, 0, sizeof(*deaf));
    LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_PANEL, &deaf->node));
    LNV_CHECK_OK(lnv_node_append(s.f.ui, s.board, deaf->node));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, deaf->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, deaf->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, deaf->node, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, deaf->node, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_string(s.f.ui, deaf->node, LNV_PROP_DROP_TYPES, "*/*"));
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 210.0f, 20.0f);
    dr_up(&s.f, 210.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    /* onDrop does not come down from the root: a handler for that phase never runs, so it takes nothing. */
    LNV_CHECK_OK(lnv_node_on(s.f.ui, deaf->node, LNV_UI_EVENT_DROP, LNV_HANDLER_PREVIEW, dr_count_event, &previews, NULL));
    dr_lift(&s);
    dr_move(&s.f, 210.0f, 20.0f);
    dr_up(&s.f, 210.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    LNV_CHECK_EQ_U64(previews, 0u);
    /* With another one that does run it does. */
    LNV_CHECK_OK(lnv_node_on(s.f.ui, deaf->node, LNV_UI_EVENT_DROP, 0u, dr_count_event, &previews, NULL));
    dr_lift(&s);
    dr_move(&s.f, 210.0f, 20.0f);
    dr_up(&s.f, 210.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card move remove)");
    LNV_CHECK_EQ_U64(previews, 1u);
    /* Dropped on itself: it is there already. */
    dr_types(s.card, "app/card");
    dr_step(&s.f, 16);
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 30.0f, 20.0f);
    dr_up(&s.f, 30.0f, 20.0f);
    DR_EXPECT(&s.f, "prepare(card) over(card new move app/card) drop(card move app/card -) finish(card move)");
    dr_close(&s.f);
}

/* ==== Dwelling and scrolling ================================================================== */

/* A list of rows of 20 DIP whose places are between two rows near their border, and on a row elsewhere. */
typedef struct DrRows {
    uint32_t rows;
} DrRows;

static uint32_t g_dr_dragged_rows;

static bool g_dr_rows_have_ids; /* as a tree does */
static bool g_dr_rows_no_keys;
static bool g_dr_rows_in_pieces; /* the one at the pointer and the one after the next */

static bool dr_rows_items(const LnvWidgetSelf *self, LnvVec2 pt, LnvDragItems *out)
{
    static LnvListRange range, pieces[2];
    static uint64_t ids[8];
    LNV_CHECK_EQ_INT(lnv_node_set_bool(self->ui, self->node, LNV_PROP_ENABLED, false), LNV_ERR_PRECONDITION);
    if (g_dr_dragged_rows == 0u) return false;
    range.first = (uint32_t)(pt.y / 20.0f);
    range.count = g_dr_dragged_rows;
    out->count = range.count;
    if (g_dr_rows_have_ids) {
        uint32_t i;
        for (i = 0u; i < range.count; ++i) ids[i] = 100u + range.first + range.count - 1u - i;
        out->ids = ids;
        return true;
    }
    if (g_dr_rows_in_pieces) {
        pieces[0].first = range.first;
        pieces[1].first = range.first + 2u;
        pieces[0].count = pieces[1].count = 1u;
        out->count = out->range_count = 2u;
        out->ranges = pieces;
        return true;
    }
    out->range_count = 1u;
    out->ranges = &range;
    return true;
}

static bool dr_rows_place(const LnvWidgetSelf *self, LnvVec2 pt, LnvDropPlace *out, LnvRect *out_mark)
{
    uint32_t row = (uint32_t)(pt.y / 20.0f);
    float in = pt.y - (float)row * 20.0f;
    LNV_UNUSED(self);
    if (row >= 5u) return false;
    out->where = LNV_DROP_ON;
    out->index = row;
    *out_mark = lnv_rect(0.0f, (float)row * 20.0f, 100.0f, 20.0f);
    if (in < 5.0f || in >= 15.0f) {
        out->where = LNV_DROP_BEFORE;
        out->index = row + (in >= 15.0f ? 1u : 0u);
        *out_mark = lnv_rect(0.0f, (float)out->index * 20.0f, 100.0f, 0.0f);
    }
    out->key = g_dr_rows_no_keys ? 0u : 100u + out->index;
    return true;
}

static DrNode *dr_rows_node(DrScene *s, const char *name, LnvRect r)
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc cd;
    LnvWidgetClassId id = 0u;
    cb = lnv_widget_callbacks_init();
    cb.drag_items = dr_rows_items;
    cb.drop_place = dr_rows_place;
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "TestRows";
    cd.base = "Absolute";
    cd.content = LNV_CONTENT_MULTIPLE;
    cd.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(s->f.ui, &cd, &id));
    return dr_node(&s->f, s->board, id, name, r);
}

static void test_places(void)
{
    int pass;
    for (pass = 0; pass < 2; ++pass) { /* with and without keys */
        DrScene s;
        DrNode *rows;
        g_dr_rows_no_keys = pass == 1;
        if (!dr_scene(&s)) return;
        rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
        dr_types(rows, "app/card");
        dr_step(&s.f, 16);
        dr_lift(&s);
        dr_move(&s.f, 210.0f, 102.0f);
        dr_move(&s.f, 210.0f, 110.0f);
        dr_move(&s.f, 210.0f, 118.0f);
        dr_move(&s.f, 210.0f, 215.0f);
        dr_up(&s.f, 210.0f, 121.0f);
        DR_EXPECT(&s.f, "over(rows@before0 new move app/card) over(rows@on0 move app/card) over(rows@before1 move app/card) "
                        "over(rows move app/card) over(rows@before1 move app/card) drop(rows@before1 move app/card -) "
                        "finish(card move remove)");
        dr_close(&s.f);
    }
    g_dr_rows_no_keys = false;
}

static void dr_items_hook(DrNode *self, LnvUiEvent *ev)
{
    const LnvDragItems *items = ev->type == LNV_UI_EVENT_DROP ? ((const LnvDropEventArgs *)ev->args)->items
                                                              : ((const LnvDragOverEventArgs *)ev->args)->items;
    LNV_CHECK(items->ui == self->f->ui && items->list.id == self->node.id);
    LNV_CHECK_EQ_U64(items->count, 3u);
    LNV_CHECK_EQ_U64(items->range_count, 1u);
    LNV_CHECK(items->ids == NULL && items->ranges != NULL && items->ranges[0].first == 2u && items->ranges[0].count == 3u);
}

/* Rows of a list: they are copied when the drag starts, and moved within their list they are not to be deleted again. */
static void test_rows(void)
{
    DrScene s;
    DrNode *rows;
    LnvVec2 size;
    if (!dr_scene(&s)) return;
    rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
    rows->starts = true;
    rows->desc.local_type = "app/row";
    rows->hook = dr_items_hook;
    rows->hook_in = LNV_UI_EVENT_DROP;
    dr_types(rows, "app/row");
    dr_step(&s.f, 16);
    g_dr_dragged_rows = 3u;
    dr_down(&s.f, 210.0f, 150.0f);
    dr_move(&s.f, 210.0f, 121.0f);
    LNV_CHECK_OK(rows->started);
    LNV_CHECK((dr_states(rows) & LNV_STATE_DRAGGED) == 0u); /* the rows are, not the list */
    LNV_CHECK_OK(lnv_ui_draw_drag_image(s.f.ui, NULL, &size, NULL));
    LNV_CHECK_NEAR(size.x, 106.0f, 0.0f); /* with their number */
    g_dr_dragged_rows = 1u;
    dr_up(&s.f, 210.0f, 121.0f);
    DR_EXPECT(&s.f, "prepare(rows) over(rows@before1 new move app/row) drop(rows@before1 move app/row -) finish(rows move)");
    dr_close(&s.f);
}

/* Rows 2 and 4 are dragged. What is in row 0 would take rows 0 and 2 along, so it goes with them; what is in row 1 does not. */
static void test_rows_in_pieces(void)
{
    static const char *const names[] = { "slot0", "slot1", "slot2", "slot3" };
    uint32_t to;
    for (to = 0u; to < 4u; ++to) {
        DrScene s;
        DrNode *rows;
        uint32_t r;
        char want[128];
        if (!dr_scene(&s)) return;
        rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
        rows->starts = true;
        rows->desc.local_type = "app/row";
        for (r = 0u; r < 4u; ++r) {
            DrNode *slot = dr_node(&s.f, rows->node, LNV_WIDGET_PANEL, names[r], lnv_rect(50.0f, (float)r * 20.0f, 50.0f, 20.0f));
            dr_types(slot, "app/row");
        }
        dr_step(&s.f, 16);
        g_dr_dragged_rows = 1u;
        g_dr_rows_in_pieces = true;
        dr_down(&s.f, 210.0f, 150.0f);
        dr_move(&s.f, 260.0f, 110.0f + (float)to * 20.0f);
        dr_up(&s.f, 260.0f, 110.0f + (float)to * 20.0f);
        g_dr_rows_in_pieces = false;
        g_dr_dragged_rows = 0u;
        if (to % 2u == 0u) {
            DR_EXPECT(&s.f, "prepare(rows) finish(rows none)");
        } else {
            (void)snprintf(want, sizeof(want), "prepare(rows) over(%s new move app/row) drop(%s move app/row -) finish(rows move remove)",
                           names[to], names[to]);
            DR_EXPECT(&s.f, want);
        }
        dr_close(&s.f);
    }
}

static void test_dwell(void)
{
    DrScene s;
    DrNode *rows;
    int64_t deadline = 0, since;
    if (!dr_scene(&s)) return;
    rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
    dr_types(rows, "app/card");
    rows->answers = true;
    rows->answer = LNV_DRAG_ACTION_NONE; /* a target that refuses is told as well: a folder can open */
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 210.0f, 110.0f);
    since = s.f.now;
    DR_EXPECT(&s.f, "over(rows@on0 new move app/card)");
    LNV_CHECK(!lnv_ui_needs_frame(s.f.ui, &deadline));
    LNV_CHECK(deadline == since + 700000000LL);
    dr_step(&s.f, 400);
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 212.0f, 111.0f, 0u);
    dr_step(&s.f, 299); /* the same row: the time goes on */
    DR_EXPECT(&s.f, "over(rows@on0 move app/card)");
    LNV_CHECK(!lnv_ui_needs_frame(s.f.ui, &deadline));
    LNV_CHECK(deadline == since + 700000000LL);
    dr_step(&s.f, 1);
    DR_EXPECT(&s.f, "over(rows@on0 dwell move app/card)");
    LNV_CHECK(!lnv_ui_needs_frame(s.f.ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);
    dr_step(&s.f, 5000);
    DR_EXPECT(&s.f, "");
    dr_move(&s.f, 212.0f, 130.0f);
    dr_step(&s.f, 699);
    DR_EXPECT(&s.f, "over(rows@on1 move app/card)");
    dr_step(&s.f, 1);
    DR_EXPECT(&s.f, "over(rows@on1 dwell move app/card)");
    dr_close(&s.f);
}

static LnvNode dr_scroll_view(DrUi *f, LnvNode parent, LnvRect r, float content_h)
{
    LnvNode view, content;
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_SCROLL_VIEW, &view));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, view));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, view, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(r.x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, view, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(r.y)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, view, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, view, LNV_PROP_HEIGHT, lnv_length_dp(r.h)));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &content));
    LNV_CHECK_OK(lnv_node_append(f->ui, view, content));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, content, LNV_PROP_HEIGHT, lnv_length_dp(content_h)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, content, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    return view;
}

static float dr_offset(DrUi *f, LnvNode view)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, view, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2.y;
}

/* `ms` in frames of 10 ms. */
static void dr_run(DrUi *f, int ms)
{
    for (; ms > 0; ms -= 10) dr_step(f, 10);
}

static void test_edge_scroll(void)
{
    DrScene s;
    LnvNode view;
    int64_t deadline;
    float at;
    if (!dr_scene(&s)) return;
    view = dr_scroll_view(&s.f, s.board, lnv_rect(200.0f, 50.0f, 100.0f, 200.0f), 2000.0f);
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 250.0f, 100.0f); /* in the middle nothing happens */
    dr_run(&s.f, 100);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), 0.0f, 0.0f);
    dr_move(&s.f, 250.0f, 52.0f); /* at the top it is at its start */
    dr_run(&s.f, 100);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), 0.0f, 0.0f);
    LNV_CHECK(!lnv_ui_needs_frame(s.f.ui, &deadline));
    /* 12 of the 24 DIP from the edge: a quarter of 1200 DIP per second. */
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 250.0f, 238.0f, 0u);
    dr_step(&s.f, 10);
    at = dr_offset(&s.f, view);
    LNV_CHECK_NEAR(at, 0.0f, 0.0f);
    LNV_CHECK(lnv_ui_needs_frame(s.f.ui, &deadline));
    dr_run(&s.f, 1000);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), 300.0f, 1.0f);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), floorf(dr_offset(&s.f, view)), 0.0f); /* whole pixels */
    /* At the very edge the full speed, but not more than a tenth of a second at once. */
    dr_move(&s.f, 250.0f, 249.5f);
    at = dr_offset(&s.f, view);
    dr_run(&s.f, 500);
    LNV_CHECK_NEAR(dr_offset(&s.f, view) - at, 1200.0f * 0.5f * (23.5f / 24.0f) * (23.5f / 24.0f), 2.0f);
    at = dr_offset(&s.f, view);
    dr_step(&s.f, 5000);
    LNV_CHECK_NEAR(dr_offset(&s.f, view) - at, 120.0f * (23.5f / 24.0f) * (23.5f / 24.0f), 1.5f);
    /* To the end, and then it stops asking for frames. */
    dr_run(&s.f, 3000);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), 1800.0f, 0.5f);
    dr_step(&s.f, 16);
    dr_step(&s.f, 16);
    LNV_CHECK(!lnv_ui_needs_frame(s.f.ui, &deadline));
    /* Back again. */
    dr_move(&s.f, 250.0f, 51.0f);
    dr_run(&s.f, 200);
    LNV_CHECK(dr_offset(&s.f, view) < 1700.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    at = dr_offset(&s.f, view);
    dr_run(&s.f, 200);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), at, 0.0f);
    dr_close(&s.f);
}

/* The user is stronger than an animation that runs. */
static void test_edge_scroll_stops_animations(void)
{
    DrScene s;
    LnvNode view;
    if (!dr_scene(&s)) return;
    view = dr_scroll_view(&s.f, s.board, lnv_rect(200.0f, 50.0f, 100.0f, 200.0f), 4000.0f);
    dr_step(&s.f, 16);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(s.f.ui, view, lnv_vec2(0.0f, 1000.0f), false));
    dr_step(&s.f, 16);
    dr_lift(&s);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(s.f.ui, view, lnv_vec2(0.0f, 3000.0f), true));
    dr_move(&s.f, 210.0f, 51.0f); /* at the top edge: back */
    dr_run(&s.f, 500);
    LNV_CHECK(dr_offset(&s.f, view) < 1000.0f);
    dr_close(&s.f);
}

/* How far `node` is from the start and from the end of its content sideways. */
static LnvUiScrollRange_ dr_range(DrUi *f, LnvNode node)
{
    LnvUiScrollRange_ range;
    const LnvUiNode_ *n = lnv_ui_get_node_(f->ui, node);
    memset(&range, 0, sizeof(range));
    if (n != NULL) lnv_uireg_class_by_slot_(f->ui, n->class_slot)->hooks->scroll_range(f->ui, n, &range);
    return range;
}

/* Sideways, and in a table from right to left, where the content goes on to the left. */
static void test_edge_scroll_sideways(void)
{
    int rtl;
    for (rtl = 0; rtl < 2; ++rtl) {
        DrScene s;
        LnvNode view;
        LnvUiScrollRange_ range;
        if (!dr_scene(&s)) return;
        if (rtl == 0) {
            view = dr_scroll_view(&s.f, s.board, lnv_rect(200.0f, 50.0f, 100.0f, 100.0f), 80.0f);
            LNV_CHECK_OK(lnv_node_set_length(s.f.ui, lnv_node_first_child(s.f.ui, view), LNV_PROP_WIDTH, lnv_length_dp(1000.0f)));
            LNV_CHECK_OK(lnv_node_set_enum(s.f.ui, view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
        } else {
            LnvTableColumnDesc cols[4];
            uint32_t i;
            LNV_REQUIRE(lnv_node_create(s.f.ui, LNV_WIDGET_TABLE_VIEW, &view) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(s.f.ui, view, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(200.0f)));
            LNV_CHECK_OK(lnv_node_set_length(s.f.ui, view, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(50.0f)));
            LNV_CHECK_OK(lnv_node_set_length(s.f.ui, view, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_length(s.f.ui, view, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
            LNV_CHECK_OK(lnv_node_set_enum(s.f.ui, view, LNV_PROP_DIRECTION, 2u));
            for (i = 0u; i < 4u; ++i) {
                cols[i] = lnv_table_column_desc_default();
                cols[i].column_id = i + 1u;
                cols[i].title_utf8 = "Column";
                cols[i].width_dip = 250.0f;
            }
            LNV_CHECK_OK(lnv_table_view_set_columns(s.f.ui, view, cols, 4u));
            LNV_CHECK_OK(lnv_node_append(s.f.ui, s.board, view));
        }
        dr_step(&s.f, 16);
        dr_lift(&s);
        dr_move(&s.f, rtl != 0 ? 299.0f : 201.0f, 100.0f); /* where it is at its start already */
        dr_run(&s.f, 100);
        range = dr_range(&s.f, view);
        LNV_CHECK_NEAR(range.back[0], 0.0, 0.0);
        LNV_CHECK(range.forward[0] > 500.0);
        dr_move(&s.f, rtl != 0 ? 201.0f : 299.0f, 100.0f);
        dr_run(&s.f, 100);
        range = dr_range(&s.f, view);
        LNV_CHECK(range.back[0] > 50.0);
        LNV_CHECK_NEAR(range.back[1], 0.0, 0.0);
        dr_close(&s.f);
    }
}

/* The tree has been moved up for the keyboard on the screen, a popup has not. */
static void test_keyboard_pan(void)
{
    DrScene s;
    DrNode *rows, *item;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvNode menu;
    LnvVec2 at;
    if (!dr_scene(&s)) return;
    rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
    dr_types(rows, "app/card");
    LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_ABSOLUTE, &menu));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, menu, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, menu, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    item = dr_node(&s.f, menu, LNV_WIDGET_PANEL, "item", lnv_rect(0.0f, 0.0f, 20.0f, 20.0f));
    dr_step(&s.f, 16);
    dr_lift(&s);
    s.f.ui->ime_pan_y = -50.0f;
    at = lnv_uiev_vp_to_local_(s.f.ui, lnv_ui_get_node_(s.f.ui, rows->node), lnv_vec2(210.0f, 60.0f));
    LNV_CHECK(at.x == 10.0f && at.y == 10.0f);
    pd.content = menu;
    LNV_CHECK_OK(lnv_ui_open_popup(s.f.ui, &pd));
    at = lnv_uiev_vp_to_local_(s.f.ui, lnv_ui_get_node_(s.f.ui, item->node), lnv_vec2(210.0f, 60.0f));
    LNV_CHECK_NEAR(at.y, 60.0f, 0.0f);
    s.f.ui->ime_pan_y = 0.0f;
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    lnv_node_destroy(s.f.ui, menu);
    dr_close(&s.f);
}

/* The innermost view that can still move does; below 96 DIP the zone is a quarter of the view. */
static void test_edge_scroll_nested(void)
{
    DrScene s;
    LnvNode outer, inner;
    LnvValue zero;
    if (!dr_scene(&s)) return;
    outer = dr_scroll_view(&s.f, s.board, lnv_rect(200.0f, 50.0f, 100.0f, 200.0f), 1000.0f);
    inner = dr_scroll_view(&s.f, lnv_node_first_child(s.f.ui, outer), lnv_rect(0.0f, 160.0f, 100.0f, 40.0f), 100.0f);
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 250.0f, 239.0f); /* 11 from the edge of the inner one, whose zone is 10 */
    dr_run(&s.f, 10); /* not longer, or the outer one brings the edge of the inner one closer */
    LNV_CHECK_NEAR(dr_offset(&s.f, inner), 0.0f, 0.0f);
    LNV_CHECK(dr_offset(&s.f, outer) > 0.0f);
    memset(&zero, 0, sizeof(zero));
    zero.type = LNV_VALUE_POINT;
    LNV_CHECK_OK(lnv_node_set(s.f.ui, outer, LNV_PROP_SCROLL_OFFSET, &zero));
    dr_step(&s.f, 16);
    dr_move(&s.f, 250.0f, 249.0f);
    dr_run(&s.f, 40);
    LNV_CHECK(dr_offset(&s.f, inner) > 0.0f);
    LNV_CHECK_NEAR(dr_offset(&s.f, outer), 0.0f, 0.0f);
    dr_run(&s.f, 400);
    LNV_CHECK_NEAR(dr_offset(&s.f, inner), 60.0f, 0.5f);
    LNV_CHECK(dr_offset(&s.f, outer) > 0.0f);
    dr_close(&s.f);
}

/* ==== Fingers and pens ======================================================================== */

/* A view does not scroll any more for a drag that the application has ended in the hit test for that (KI-2068). */
static void test_ended_while_it_scrolls(void)
{
    uint32_t nth;
    for (nth = 1u; nth < 9u; ++nth) {
        DrScene s;
        uint32_t i;
        if (!dr_scene(&s)) return;
        s.f.quiet = true;
        g_dr_ends.s = &s;
        g_dr_ends.in_cursor = false;
        g_dr_ends.what = DR_ENDS_CANCEL;
        g_dr_ends.left = 0u;
        g_dr_ends.view = dr_scroll_view(&s.f, s.board, lnv_rect(200.0f, 100.0f, 100.0f, 100.0f), 1000.0f);
        g_dr_ends.hit = dr_ends_control(&s, lnv_rect(0.0f, 200.0f, 80.0f, 60.0f));
        dr_step(&s.f, 16);
        dr_down(&s.f, 20.0f, 20.0f);
        dr_move(&s.f, 60.0f, 100.0f);
        dr_move(&s.f, 250.0f, 198.0f);
        for (i = 0u; i < 5u; ++i) dr_step(&s.f, 16);
        LNV_CHECK(dr_offset(&s.f, g_dr_ends.view) > 0.0f);
        g_dr_ends.left = nth;
        for (i = 0u; i < 9u && g_dr_ends.left != 0u; ++i) dr_step(&s.f, 16);
        LNV_CHECK_EQ_U64(g_dr_ends.left, 0u);
        LNV_CHECK_NEAR(dr_offset(&s.f, g_dr_ends.view), g_dr_ends.offset, 0.0f);
        dr_close(&s.f);
        if (lnv_test_current_failed()) {
            printf("  call %u\n", (unsigned)nth);
            return;
        }
    }
}

static void dr_touch(DrUi *f, LnvEventType type, uint64_t id, float x, float y)
{
    dr_pointer(f, type, LNV_POINTER_TOUCH, id, LNV_BUTTON_LEFT, x, y, 0u);
}

static void test_touch(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_listen(s.card, LNV_UI_EVENT_LONG_PRESS);
    dr_listen(s.card, LNV_UI_EVENT_DRAG_START);
    dr_listen(s.card, LNV_UI_EVENT_CLICK);
    /* Moving at once is scrolling. */
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 20.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 7u, 40.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_touch(&s.f, LNV_EVENT_POINTER_UP, 7u, 40.0f, 20.0f);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "start(card)");
    /* After half a second it is lifted, and any move drags. */
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 20.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_step(&s.f, 480);
    DR_EXPECT(&s.f, "");
    dr_step(&s.f, 40);
    DR_EXPECT(&s.f, "prepare(card)");
    LNV_CHECK_OK(s.card->started);
    dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 7u, 24.0f, 20.0f); /* the finger trembles */
    dr_step(&s.f, 16);
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 8u, 110.0f, 20.0f); /* another one does not matter */
    dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 8u, 150.0f, 20.0f);
    dr_touch(&s.f, LNV_EVENT_POINTER_UP, 8u, 150.0f, 20.0f);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "");
    dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 7u, 110.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_touch(&s.f, LNV_EVENT_POINTER_UP, 7u, 110.0f, 20.0f);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    /* Lifted and put down again: the menu of the long press opens after all. */
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 20.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_step(&s.f, 600);
    dr_touch(&s.f, LNV_EVENT_POINTER_UP, 7u, 21.0f, 20.0f);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "prepare(card) finish(card none cancelled) long(card)");
    /* Nobody starts: the long press as ever, and no second question when the finger moves then. */
    s.card->starts = false;
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 20.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_step(&s.f, 600);
    dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 7u, 60.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_touch(&s.f, LNV_EVENT_POINTER_UP, 7u, 60.0f, 20.0f);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "prepare(card) long(card) start(card)");
    /* Started in onLongPress: put down again, it was no long press for anybody else. */
    s.card->starts = true;
    s.card->starts_in = LNV_UI_EVENT_LONG_PRESS;
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 20.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_step(&s.f, 600);
    dr_touch(&s.f, LNV_EVENT_POINTER_UP, 7u, 20.0f, 20.0f);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "prepare(card) long(card) finish(card none cancelled)");
    dr_close(&s.f);
}

/* What another finger holds goes on while the first one drags. */
static void test_second_finger(void)
{
    float value[2];
    int with;
    for (with = 0; with < 2; ++with) {
        DrScene s;
        DrNode *slider;
        LnvValue v;
        uint32_t moves = 0u;
        if (!dr_scene(&s)) return;
        slider = dr_node(&s.f, s.board, LNV_WIDGET_SLIDER, "slider", lnv_rect(100.0f, 150.0f, 200.0f, 24.0f));
        LNV_CHECK_OK(lnv_node_on(s.f.ui, slider->node, LNV_UI_EVENT_POINTER_MOVE, LNV_HANDLER_HANDLED_TOO, dr_count_event,
                                 &moves, NULL));
        dr_step(&s.f, 16);
        if (with != 0) {
            dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 1u, 20.0f, 20.0f);
            dr_step(&s.f, 16);
            dr_step(&s.f, 600);
            dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 1u, 60.0f, 60.0f);
            dr_step(&s.f, 16);
            LNV_CHECK_OK(s.card->started);
        }
        dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 2u, 120.0f, 162.0f);
        dr_step(&s.f, 16);
        dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 2u, 180.0f, 162.0f); /* begins its own gesture */
        dr_step(&s.f, 16);
        dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 2u, 260.0f, 162.0f);
        dr_step(&s.f, 16);
        LNV_CHECK_EQ_U64(moves, 2u);
        LNV_CHECK_OK(lnv_node_get(s.f.ui, slider->node, LNV_PROP_VALUE, &v));
        value[with] = v.u.f;
        dr_close(&s.f);
    }
    LNV_CHECK(value[0] > 50.0f);
    LNV_CHECK_NEAR(value[1], value[0], 0.0f);
}

static void dr_start_and_cancel_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_ui_start_drag(self->f->ui, self->node, &self->desc));
    LNV_CHECK_OK(lnv_ui_cancel_drag(self->f->ui));
}

/* Begun and ended again in the same handler: the control has lost the pointer all the same. */
static void test_started_and_cancelled_at_once(void)
{
    DrScene s;
    uint32_t moves = 0u;
    if (!dr_scene(&s)) return;
    s.card->starts = false;
    LNV_CHECK_OK(lnv_node_on(s.f.ui, s.card->node, LNV_UI_EVENT_POINTER_MOVE, 0u, dr_count_event, &moves, NULL));
    dr_listen(s.card, LNV_UI_EVENT_DRAG_START);
    dr_listen(s.card, LNV_UI_EVENT_DRAG_END);
    dr_listen(s.card, LNV_UI_EVENT_POINTER_CANCEL);
    s.card->hook = dr_start_and_cancel_hook;
    s.card->hook_in = LNV_UI_EVENT_DRAG_START;
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    dr_move(&s.f, 61.0f, 100.0f);
    dr_up(&s.f, 61.0f, 100.0f);
    DR_EXPECT(&s.f, "prepare(card) start(card) cancel(card) end(card) finish(card none cancelled)");
    LNV_CHECK_EQ_U64(moves, 0u);
    dr_close(&s.f);
}

static void dr_handled_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    ev->handled = true;
}

/* A pen drags like a mouse, after 8 DIP. If its long press has opened something, moving it is not a drag any more. */
static void test_pen(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_listen(s.card, LNV_UI_EVENT_LONG_PRESS);
    dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_PEN, 3u, LNV_BUTTON_LEFT, 20.0f, 20.0f, 0u);
    dr_step(&s.f, 16);
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, 3u, LNV_BUTTON_NONE, 27.0f, 20.0f, 0u);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "");
    dr_step(&s.f, 600);
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, 3u, LNV_BUTTON_NONE, 60.0f, 100.0f, 0u);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "long(card) prepare(card)");
    dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_PEN, 3u, LNV_BUTTON_LEFT, 60.0f, 100.0f, 0u);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "finish(card none)");
    s.card->hook = dr_handled_hook;
    s.card->hook_in = LNV_UI_EVENT_LONG_PRESS;
    dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_PEN, 3u, LNV_BUTTON_LEFT, 20.0f, 20.0f, 0u);
    dr_step(&s.f, 16);
    dr_step(&s.f, 600);
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, 3u, LNV_BUTTON_NONE, 60.0f, 100.0f, 0u);
    dr_step(&s.f, 16);
    dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_PEN, 3u, LNV_BUTTON_LEFT, 60.0f, 100.0f, 0u);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "long(card)");
    /* That was the last press, also when its release has been lost. */
    dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_PEN, 3u, LNV_BUTTON_LEFT, 20.0f, 20.0f, 0u);
    dr_step(&s.f, 16);
    dr_step(&s.f, 600);
    DR_EXPECT(&s.f, "long(card)");
    dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_PEN, 3u, LNV_BUTTON_LEFT, 20.0f, 20.0f, 0u);
    dr_step(&s.f, 16);
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, 3u, LNV_BUTTON_NONE, 60.0f, 100.0f, 0u);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "prepare(card)");
    dr_close(&s.f);
}

/* Controls that use the movement themselves keep it, inside of a card that can be dragged. */
static void dr_hold_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_CHECK_OK(lnv_node_capture_pointer(self->f->ui, self->node, ev->input->u.pointer.pointer_id));
}

static void test_controls_in_a_card(void)
{
    static const struct {
        LnvWidgetClassId widget;
        bool asks;
    } k[] = {
        { LNV_WIDGET_SLIDER, false },    { LNV_WIDGET_TEXT_FIELD, false }, { LNV_WIDGET_TEXT_AREA, false },
        { LNV_WIDGET_BUTTON, true },     { LNV_WIDGET_CHECK_BOX, true },   { LNV_WIDGET_PANEL, true },
    };
    static const LnvWidgetClassId busy[] = {
        LNV_WIDGET_SLIDER,     LNV_WIDGET_SPLIT_VIEW, LNV_WIDGET_TABLE_VIEW,    LNV_WIDGET_DOCK_SPACE,      LNV_WIDGET_TEXT_FIELD,
        LNV_WIDGET_TEXT_AREA,  LNV_WIDGET_RICH_TEXT,  LNV_WIDGET_PROPERTY_GRID, LNV_WIDGET_COMMAND_PALETTE,
    };
    size_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        DrScene s;
        if (!dr_scene(&s)) return;
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, s.card->node, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, s.card->node, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
        (void)dr_node(&s.f, s.card->node, k[i].widget, "in", lnv_rect(0.0f, 0.0f, 80.0f, 40.0f));
        dr_step(&s.f, 16);
        dr_down(&s.f, 30.0f, 28.0f);
        dr_move(&s.f, 60.0f, 28.0f);
        if (k[i].asks) {
            DR_EXPECT(&s.f, "prepare(in) prepare(card)");
        } else {
            DR_EXPECT(&s.f, "");
        }
        dr_close(&s.f);
    }
    /* Only a press that these controls hold belongs to them: the header of a table, and not its rows. */
    for (i = 0u; i < sizeof(busy) / sizeof(busy[0]); ++i) {
        DrScene s;
        DrNode *in;
        if (!dr_scene(&s)) return;
        s.card->starts = false;
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, s.card->node, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, s.card->node, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        in = dr_node(&s.f, s.card->node, busy[i], "in", lnv_rect(0.0f, 0.0f, 80.0f, 200.0f));
        in->hook = dr_hold_hook;
        in->hook_in = LNV_UI_EVENT_POINTER_DOWN;
        dr_listen(in, LNV_UI_EVENT_POINTER_DOWN);
        dr_step(&s.f, 16);
        dr_down(&s.f, 30.0f, 190.0f);
        LNV_CHECK_EQ_U64(s.f.ui->pointers[0].capture_node.id, in->node.id); /* and not something in it */
        dr_move(&s.f, 60.0f, 190.0f);
        dr_up(&s.f, 60.0f, 190.0f);
        if (s.f.len != 0u) lnv_test_failf(__FILE__, __LINE__, "widget %u", (unsigned)busy[i]);
        DR_EXPECT(&s.f, "");
        if (busy[i] == LNV_WIDGET_TABLE_VIEW) {
            in->hook_in = LNV_UI_EVENT_POINTER_DOWN;
            in->hook = dr_hold_hook;
            dr_down(&s.f, 30.0f, 190.0f); /* held, and its release is lost */
            in->hook = NULL;
            dr_down(&s.f, 30.0f, 190.0f);
            dr_move(&s.f, 60.0f, 190.0f);
            dr_up(&s.f, 60.0f, 190.0f);
            DR_EXPECT(&s.f, "prepare(in) prepare(card)");
        }
        dr_close(&s.f);
    }
}

/* ==== Content ================================================================================= */

typedef struct DrOffer {
    uint32_t provided, released;
    LnvResult result;
    LnvUi *ui;
    LnvNode node;
    LnvUi *other;                /* the UI that it is dropped in, if that is another one */
    LnvNode other_node;
    const char *list;
    uint32_t made;               /* the files */
    LnvResult make_result;
} DrOffer;

static LnvResult dr_provide(void *user, const char *type, LnvStrBuf *out)
{
    DrOffer *o = (DrOffer *)user;
    o->provided++;
    LNV_CHECK_EQ_INT(lnv_node_set_bool(o->ui, o->node, LNV_PROP_ENABLED, false), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_cancel_drag(o->ui), LNV_ERR_PRECONDITION);
    if (o->other != NULL) {
        LNV_CHECK_EQ_INT(lnv_node_set_bool(o->other, o->other_node, LNV_PROP_ENABLED, false), LNV_ERR_PRECONDITION);
    }
    if (o->result != LNV_OK) return o->result;
    if (strcmp(type, "text/uri-list") == 0) return lnv_strbuf_append_cstr(out, o->list);
    return lnv_strbuf_append_cstr(out, type);
}

static void dr_release(void *user) { ((DrOffer *)user)->released++; }

/* Nothing may be changed in here either. */
static LnvResult dr_make_files(void *user)
{
    DrOffer *o = (DrOffer *)user;
    o->made++;
    LNV_CHECK(o->provided > 0u && o->released == 0u);
    LNV_CHECK_EQ_INT(lnv_node_set_bool(o->ui, o->node, LNV_PROP_ENABLED, false), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_ui_cancel_drag(o->ui), LNV_ERR_PRECONDITION);
    if (o->other != NULL) {
        LNV_CHECK_EQ_INT(lnv_node_set_bool(o->other, o->other_node, LNV_PROP_ENABLED, false), LNV_ERR_PRECONDITION);
    }
    return o->make_result;
}

static uint32_t g_dr_type_count_;

static void dr_type_count_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    g_dr_type_count_ = ((const LnvDragOverEventArgs *)ev->args)->type_count;
}

static void test_offer(void)
{
    static const char *const types[] = { "image/png", "text/html", "text/uri-list", "text/plain" };
    DrScene s;
    DrOffer o;
    LnvDataOffer offer = lnv_data_offer_default();
    int i;
    if (!dr_scene(&s)) return;
    memset(&o, 0, sizeof(o));
    o.ui = s.f.ui;
    o.node = s.box->node;
#if defined(_WIN32)
    o.list = "# comment\r\nfile:///C:/%C3%A4%20b.txt\r\nhttp://example.com/x\r\nfile://localhost/D:/c\r\nfile://nas/s/d";
#else
    o.list = "# comment\r\nfile:///%C3%A4%20b.txt\r\nhttp://example.com/x\r\nfile://localhost/c";
#endif
    offer.types = types;
    offer.type_count = 3u;
    offer.provide = dr_provide;
    offer.release = dr_release;
    offer.user = &o;
    s.card->desc.offer = &offer;
    s.card->desc.text = "plain";
    dr_types(s.box, "text/html, image/*");
    s.box->hook = dr_type_count_hook;
    s.box->hook_in = LNV_UI_EVENT_DRAG_OVER;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(g_dr_type_count_, 4u); /* the picture once, and the text */
    LNV_CHECK_EQ_U64(o.provided, 0u);       /* only when it is dropped */
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move text/html) drop(box move text/html 'text/html') finish(card move remove)");
    LNV_CHECK_EQ_U64(o.provided, 1u);
    LNV_CHECK_EQ_U64(o.released, 1u);
    dr_types(s.box, "text/plain;charset=utf-8, text/plain");
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move text/plain) drop(box move text/plain 'plain') finish(card move remove)");
    LNV_CHECK_EQ_U64(o.provided, 1u);
    LNV_CHECK_EQ_U64(o.released, 2u);
    dr_types(s.box, "text/uri-list");
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
#if defined(_WIN32)
    DR_EXPECT(&s.f, "over(box new move text/uri-list) drop(box move text/uri-list [C:\\\xC3\xA4 b.txt] [D:\\c] [\\\\nas\\s\\d] 1 skipped) "
                    "finish(card copy)");
#else
    DR_EXPECT(&s.f, "over(box new move text/uri-list) drop(box move text/uri-list [/\xC3\xA4 b.txt] [/c] 1 skipped) "
                    "finish(card copy)");
#endif
    /* An offer with a text of its own is asked for it, also when the description has another one. */
    dr_types(s.box, "text/plain");
    offer.types = &types[3];
    offer.type_count = 1u;
    for (i = 0; i < 2; ++i) {
        o.provided = 0u;
        s.card->desc.text = i == 0 ? "plain" : NULL;
        dr_lift(&s);
        dr_move(&s.f, 110.0f, 20.0f);
        dr_up(&s.f, 110.0f, 20.0f);
        DR_EXPECT(&s.f, "over(box new move text/plain) drop(box move text/plain 'text/plain') finish(card move remove)");
        LNV_CHECK_EQ_U64(g_dr_type_count_, 1u);
        LNV_CHECK_EQ_U64(o.provided, 1u);
    }
    LNV_CHECK_EQ_U64(o.released, 5u);
    dr_types(s.box, "text/uri-list");
    offer.types = types;
    offer.type_count = 3u;
    o.released = 3u;
    /* It cannot be made: the target is told, and the original stays. */
    o.result = LNV_ERR_IO;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move text/uri-list) drop(box move text/uri-list failed) finish(card none)");
    LNV_CHECK_EQ_U64(o.released, 4u);
    /* Cancelled, and with the UI. */
    dr_lift(&s);
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    LNV_CHECK_EQ_U64(o.released, 5u);
    dr_up(&s.f, 60.0f, 100.0f);
    s.f.len = 0u;
    dr_lift(&s);
    lnv_ui_destroy(s.f.ui);
    s.f.ui = NULL;
    LNV_CHECK_EQ_U64(o.released, 6u);
    dr_close(&s.f);
}

/* Files that are only made when somebody is about to open them. */
static void test_files_made_late(void)
{
    static const char *const types[] = { "text/uri-list", "text/html" };
    static const struct {
        const char *takes, *list;
        LnvResult provide, make;
        uint32_t provided, made;
        const char *want;
    } k[] = {
#if defined(_WIN32)
        { "text/uri-list", "file:///C:/a", LNV_OK, LNV_OK, 1u, 1u,
          "over(box new move text/uri-list) drop(box move text/uri-list [C:\\a] 0 skipped) finish(card move remove)" },
#else
        { "text/uri-list", "file:///a", LNV_OK, LNV_OK, 1u, 1u,
          "over(box new move text/uri-list) drop(box move text/uri-list [/a] 0 skipped) finish(card move remove)" },
#endif
        { "text/uri-list", "file:///C:/a", LNV_OK, LNV_ERR_IO, 1u, 1u,
          "over(box new move text/uri-list) drop(box move text/uri-list failed) finish(card none)" },
        { "text/uri-list", "file:///C:/a", LNV_ERR_IO, LNV_OK, 1u, 0u,
          "over(box new move text/uri-list) drop(box move text/uri-list failed) finish(card none)" },
        { "text/uri-list", "", LNV_OK, LNV_OK, 1u, 0u,
          "over(box new move text/uri-list) drop(box move text/uri-list '') finish(card move remove)" },
        { "text/html", "", LNV_OK, LNV_OK, 1u, 0u, "over(box new move text/html) drop(box move text/html 'text/html') finish(card move remove)" },
        { "app/card", "", LNV_OK, LNV_OK, 0u, 0u, "over(box new move app/card) drop(box move app/card -) finish(card move remove)" },
        { "app/none", "", LNV_OK, LNV_OK, 0u, 0u, "finish(card none)" },
    };
    LnvDataOffer offer = lnv_data_offer_default();
    DrOffer o;
    DrScene s;
    size_t i;
    LNV_CHECK(offer.make_files == NULL);
    if (!dr_scene(&s)) return;
    offer.types = types;
    offer.type_count = 2u;
    offer.provide = dr_provide;
    offer.release = dr_release;
    offer.make_files = dr_make_files;
    offer.user = &o;
    s.card->desc.offer = &offer;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        memset(&o, 0, sizeof(o));
        o.ui = s.f.ui;
        o.node = s.box->node;
        o.list = k[i].list;
        o.result = k[i].provide;
        o.make_result = k[i].make;
        dr_types(s.box, k[i].takes);
        dr_lift(&s);
        dr_move(&s.f, 110.0f, 20.0f);
        LNV_CHECK_EQ_U64(o.provided, 0u);
        dr_up(&s.f, 110.0f, 20.0f);
        DR_EXPECT(&s.f, k[i].want);
        LNV_CHECK_EQ_U64(o.provided, k[i].provided);
        LNV_CHECK_EQ_U64(o.made, k[i].made);
        LNV_CHECK_EQ_U64(o.released, 1u);
    }
    /* Files of the description are there already (offer carries another type, plus make_files). */
    {
#if defined(_WIN32)
        static const char *const files[] = { "C:\\a" };
#else
        static const char *const files[] = { "/a" };
#endif
        memset(&o, 0, sizeof(o));
        o.ui = s.f.ui;
        o.node = s.box->node;
        offer.types = &types[1];
        offer.type_count = 1u;
        s.card->desc.files = files;
        s.card->desc.file_count = 1u;
        dr_types(s.box, "text/uri-list");
        dr_lift(&s);
        dr_move(&s.f, 110.0f, 20.0f);
        dr_up(&s.f, 110.0f, 20.0f);
#if defined(_WIN32)
        DR_EXPECT(&s.f, "over(box new move text/uri-list) drop(box move text/uri-list [C:\\a] 0 skipped) finish(card move remove)");
#else
        DR_EXPECT(&s.f, "over(box new move text/uri-list) drop(box move text/uri-list [/a] 0 skipped) finish(card move remove)");
#endif
        LNV_CHECK(o.provided == 0u && o.made == 0u && o.released == 1u);
        s.card->desc.files = NULL;
        s.card->desc.file_count = 0u;
        offer.types = types;
        offer.type_count = 2u;
    }
    /* A program from before that: what is behind its structure is something else. */
    memset(&o, 0, sizeof(o));
    o.ui = s.f.ui;
    o.node = s.box->node;
    o.list = "";
    offer.size = (uint32_t)LNV_SIZE_THROUGH(LnvDataOffer, user);
    dr_types(s.box, "text/uri-list");
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    o.list = "file:///C:/a";
    dr_up(&s.f, 110.0f, 20.0f);
    s.f.len = 0u;
    LNV_CHECK(o.provided == 1u && o.made == 0u && o.released == 1u);
    offer.size -= 1u;
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    LNV_CHECK_EQ_INT(s.card->started, LNV_ERR_INVALID_ARGUMENT);
    dr_up(&s.f, 60.0f, 100.0f);
    s.f.len = 0u;
    dr_close(&s.f);
}

static void test_start_errors(void)
{
    static const char *const relative[] = { "a.txt" };
    static const char *const bad_types[] = { "image" };
    static const char *const good_types[] = { "text/html" };
    static char long_type[LNV_TRANSFER_MAX_TYPE_LEN + 2u];
    DrScene s;
    DrOffer o;
    LnvDataOffer offer = lnv_data_offer_default();
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LnvNode gone;
    LnvUi *ui;
    if (!dr_scene(&s)) return;
    ui = s.f.ui;
    memset(&o, 0, sizeof(o));
    LNV_CHECK_EQ_INT(lnv_ui_enable_drag_drop(ui, NULL), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(NULL, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_PRECONDITION); /* nothing is pressed */
    dr_down(&s.f, 20.0f, 20.0f);
    d.allowed = 0u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    d.allowed = 8u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_ui_drag_desc_default();
    d.flags = 8u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_ui_drag_desc_default();
    d.files = relative;
    d.file_count = 1u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    d.file_count = LNV_TRANSFER_MAX_FILES + 1u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_LIMIT_EXCEEDED);
    d = lnv_ui_drag_desc_default();
    d.text = "\xFF";
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_ui_drag_desc_default();
    d.local_type = "a,b";
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    memset(long_type, 'x', sizeof(long_type) - 1u);
    d.local_type = long_type;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    d = lnv_ui_drag_desc_default();
    offer.user = &o;
    offer.release = dr_release;
    offer.provide = dr_provide;
    d.offer = &offer;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT); /* no types */
    offer.type_count = 1u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    offer.types = good_types;
    offer.type_count = 0u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    offer.type_count = 1u;
    offer.provide = NULL;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    offer.provide = dr_provide;
    offer.types = bad_types;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    offer.type_count = LNV_TRANSFER_MAX_TYPES + 1u;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(o.released, 0u); /* it still belongs to the caller */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &gone));
    lnv_node_destroy(ui, gone);
    d = lnv_ui_drag_desc_default();
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, gone, &d), LNV_ERR_STALE_HANDLE);
    d.preview = gone;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, s.card->node, &d), LNV_ERR_STALE_HANDLE);
    DR_EXPECT(&s.f, "");
    dr_close(&s.f);
    /* Without lnv_ui_enable_drag_drop. */
    {
        LnvContext *ctx = NULL;
        LnvNode n;
        LnvVec2 size;
        LnvDropReply reply;
        LnvDropInput in = lnv_drop_input_default();
        LnvDragOutEventData end;
        memset(&end, 0, sizeof(end));
        d = lnv_ui_drag_desc_default();
        LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
        LNV_CHECK_OK(lnv_ui_create(ctx, NULL, &ui));
        n = lnv_ui_root(ui);
        LNV_CHECK_EQ_INT(lnv_ui_start_drag(ui, n, &d), LNV_ERR_PRECONDITION);
        LNV_CHECK_OK(lnv_ui_cancel_drag(ui));
        LNV_CHECK_EQ_INT(lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_ui_drop_input(ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_ui_drag_out_finished(ui, &end), LNV_ERR_NOT_FOUND);
        LNV_CHECK_EQ_INT(lnv_ui_draw_drag_image(ui, NULL, &size, NULL), LNV_ERR_NOT_FOUND);
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
    }
}

static void test_out_of_memory(void)
{
    int64_t fail;
    bool ok = false;
    for (fail = 0; fail < 64 && !ok; ++fail) {
        DrScene s;
        LnvUiDragDesc d = lnv_ui_drag_desc_default();
        DrOffer o;
        LnvDataOffer offer = lnv_data_offer_default();
        static const char *const types[] = { "text/html" };
        LnvResult r;
        if (!dr_scene(&s)) return;
        memset(&o, 0, sizeof(o));
        o.ui = s.f.ui;
        o.node = s.box->node;
        offer.types = types;
        offer.type_count = 1u;
        offer.provide = dr_provide;
        offer.release = dr_release;
        offer.user = &o;
        d.offer = &offer;
        d.text = "text";
        dr_types(s.box, "text/html");
        dr_step(&s.f, 16);
        dr_down(&s.f, 20.0f, 20.0f);
        s.f.no_memory = true;
        lnv_tracking_allocator_fail_after(&s.f.tracker, fail);
        r = lnv_ui_start_drag(s.f.ui, s.card->node, &d);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        if (r == LNV_OK) {
            dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 110.0f, 20.0f, 0u);
            (void)lnv_ui_update(s.f.ui);
            dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, 110.0f, 20.0f, 0u);
            (void)lnv_ui_update(s.f.ui);
        }
        lnv_tracking_allocator_fail_after(&s.f.tracker, -1);
        LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
        dr_step(&s.f, 16);
        LNV_CHECK_EQ_U64(o.released, r == LNV_OK ? 1u : 0u);
        s.f.log[s.f.len] = '\0';
        ok = strstr(s.f.log, "drop(box move text/html 'text/html') finish(card move remove)") != NULL;
        if (r == LNV_OK) LNV_CHECK(strstr(s.f.log, "finish(card") != NULL);
        dr_close(&s.f);
    }
    LNV_CHECK(ok);
    LNV_CHECK(fail > 1);
}

/* ==== dropTypes =============================================================================== */

static void test_matching(void)
{
    static const char *const types[] = { "image/png", "Text/Plain; charset=utf-8", "text/html", "image/jpeg" };
    static const struct {
        const char *drop_types, *local;
        uint32_t want; /* 99: none */
    } k[] = {
        { "", NULL, 99u },
        { ",, ,", NULL, 99u },
        { "text/plain", NULL, 1u },
        { "TEXT/plain", NULL, 1u },
        { "text/plain;charset=utf-8", NULL, 99u }, /* with a parameter it is taken literally */
        { "text/plain; charset=utf-8", NULL, 1u },
        { "text/pla", NULL, 99u },
        { "text/plains", NULL, 99u },
        { "text/*", NULL, 1u },
        { "text/html, image/*", NULL, 2u }, /* the order of the target counts */
        { "image/*, text/html", NULL, 0u },
        { " image/jpeg ,image/png", NULL, 3u },
        { "*/*", NULL, 0u },
        { "*", NULL, 99u },
        { "*/png", NULL, 99u },
        { "image/", NULL, 99u },
        { "video/*", NULL, 99u },
        { "text/html, app/card", "app/card", LNV_UIDRAG_LOCAL_ }, /* the object before any copy of it */
        { "text/html, app/card", "app/other", 2u },
        { "*/*", "card", LNV_UIDRAG_LOCAL_ },
        { "Card", "card", LNV_UIDRAG_LOCAL_ },
        { "app/*", "app/card", LNV_UIDRAG_LOCAL_ },
        { "app/*", "application/card", 99u },
        { "app/x", "app/x  ;y=z", LNV_UIDRAG_LOCAL_ },
        { "app/x;y=z", "app/x  ;y=z", 99u },
    };
    uint32_t got;
    size_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        got = 99u;
        (void)lnv_uidrag_match_(k[i].drop_types, strlen(k[i].drop_types), types, 4u, UINT32_MAX, k[i].local, &got);
        if (got != k[i].want) {
            lnv_test_failf(__FILE__, __LINE__, "\"%s\" with %s: %u, not %u", k[i].drop_types, k[i].local ? k[i].local : "-",
                           (unsigned)got, (unsigned)k[i].want);
        }
    }
    LNV_CHECK(lnv_uidrag_match_("*/*", 3u, types, 4u, 2u, NULL, &got) && got == 2u);
    LNV_CHECK(!lnv_uidrag_match_("image/*", 7u, types, 4u, 2u, NULL, &got));
}

static void test_property_limits(void)
{
    DrScene s;
    char text[4096];
    uint32_t i;
    if (!dr_scene(&s)) return;
    memset(text, 'x', LNV_TRANSFER_MAX_TYPE_LEN);
    text[LNV_TRANSFER_MAX_TYPE_LEN] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(s.f.ui, s.box->node, LNV_PROP_DROP_TYPES, text));
    for (i = 0u; i < LNV_UI_MAX_DROP_TYPES; ++i) memcpy(text + i * 4u, "a/b,", 4u);
    text[LNV_UI_MAX_DROP_TYPES * 4u - 1u] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(s.f.ui, s.box->node, LNV_PROP_DROP_TYPES, text));
    text[LNV_UI_MAX_DROP_TYPES * 4u - 1u] = ',';
    text[LNV_UI_MAX_DROP_TYPES * 4u] = '\0';
    LNV_CHECK_EQ_INT(lnv_node_set_string(s.f.ui, s.box->node, LNV_PROP_DROP_TYPES, text), LNV_ERR_LIMIT_EXCEEDED);
    memset(text, ' ', LNV_UI_MAX_DROP_TYPES_BYTES + 1u);
    text[LNV_UI_MAX_DROP_TYPES_BYTES + 1u] = '\0';
    LNV_CHECK_EQ_INT(lnv_node_set_string(s.f.ui, s.box->node, LNV_PROP_DROP_TYPES, text), LNV_ERR_LIMIT_EXCEEDED);
    /* The two states belong to the UI. */
    LNV_CHECK_EQ_INT(lnv_node_set_state(s.f.ui, s.box->node, LNV_STATE_DROP_TARGET, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_state(s.f.ui, s.box->node, LNV_STATE_DRAGGED, true), LNV_ERR_INVALID_ARGUMENT);
    dr_close(&s.f);
}

/* ==== A host, and two UIs ===================================================================== */

typedef struct DrHost {
    LnvDataOffer offer;
    bool has_offer;
    void *session;
    LnvDragAction allowed;
    uint32_t prepared, started, cancelled, looked;
    bool copies;
    LnvResult result;
    uint64_t id;
    LnvUi *finish_in_start;
    bool id_late;                  /* the UI hears the number of the drag only when `start` returns */
    void (*run)(struct DrHost *h); /* the whole drag before `start` returns, as on Windows */
    DrUi *from, *to;
} DrHost;

static void dr_host_prepare(void *user, LnvViewportId viewport)
{
    LNV_CHECK_EQ_U64(viewport, LNV_VIEWPORT_MAIN);
    ((DrHost *)user)->prepared++;
}

static LnvResult dr_host_start(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed, void *session,
                               uint64_t *out_drag_id)
{
    DrHost *h = (DrHost *)user;
    LNV_CHECK_EQ_U64(viewport, LNV_VIEWPORT_MAIN);
    h->started++;
    if (h->result != LNV_OK) return h->result;
    h->offer = *offer;
    h->has_offer = true;
    h->session = session;
    h->allowed = allowed;
    ++h->id;
    if (!h->id_late) *out_drag_id = h->id;
    if (h->finish_in_start != NULL) {
        LNV_CHECK_OK(lnv_ui_cancel_drag(h->finish_in_start));
        LNV_CHECK_EQ_U64(h->cancelled, h->id_late ? 0u : 1u); /* now: on Windows the drag goes on until this function returns */
    }
    *out_drag_id = h->id;
    if (h->run != NULL) h->run(h);
    if (h->result != LNV_OK) h->has_offer = false; /* then it owns nothing */
    return h->result;
}

static void dr_host_cancel(void *user, uint64_t drag_id)
{
    DrHost *h = (DrHost *)user;
    LNV_CHECK_EQ_U64(drag_id, h->id);
    h->cancelled++;
}

static LnvUiDragHost dr_host(DrHost *h)
{
    LnvUiDragHost host = lnv_ui_drag_host_default();
    memset(h, 0, sizeof(*h));
    host.user = h;
    host.prepare = dr_host_prepare;
    host.start = dr_host_start;
    host.cancel = dr_host_cancel;
    return host;
}

static void dr_host_release(DrHost *h)
{
    if (h->has_offer) h->offer.release(h->offer.user);
    h->has_offer = false;
}

/* What the system would do with the drag of `h` over a window; `drop`: and let go there. */
static LnvDropReply dr_over(DrUi *f, DrHost *h, LnvDropPhase phase, float x, float y)
{
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    in.phase = phase;
    in.position = lnv_vec2(x, y);
    in.allowed = h->allowed;
    in.types = h->offer.types;
    in.type_count = h->offer.type_count;
    in.session = h->session;
    LNV_CHECK_OK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply));
    return reply;
}

static LnvDragOutEventData dr_ended(const DrHost *h, LnvDragAction action, bool accepted)
{
    LnvDragOutEventData end;
    memset(&end, 0, sizeof(end));
    end.drag_id = h->id;
    end.action = action;
    end.accepted = accepted;
    end.remove_source = accepted && action == LNV_DRAG_ACTION_MOVE;
    return end;
}

/* Out of the window, over another program, into a second UI, back, and dropped there. */
static void test_two_uis(void)
{
    DrScene a, b;
    DrHost ha, hb;
    LnvUiDragHost host_a = dr_host(&ha), host_b = dr_host(&hb);
    LnvDropReply reply;
    LnvDragOutEventData end;
    LnvStrBuf buf;
    if (!dr_scene_with(&a, &host_a)) return;
    if (!dr_scene_with(&b, &host_b)) return;
    a.card->desc.text = "words";
    dr_lift(&a);
    LNV_CHECK_EQ_U64(ha.prepared, 1u);
    dr_move(&a.f, 110.0f, 20.0f);
    dr_move(&a.f, 500.0f, 20.0f);
    DR_EXPECT(&a.f, "over(box new move app/card) leave(box)");
    LNV_CHECK_EQ_U64(ha.started, 1u);
    LNV_CHECK_EQ_U64(ha.prepared, 1u);
    LNV_CHECK(ha.has_offer && ha.offer.type_count == 1u && strcmp(ha.offer.types[0], "text/plain") == 0);
    LNV_CHECK_EQ_U64(ha.allowed, LNV_DRAG_ACTION_COPY); /* others may not move it; the second UI does, below */
    LNV_CHECK((dr_states(a.card) & LNV_STATE_DRAGGED) != 0u);
    /* Another program may ask for the content. */
    lnv_strbuf_init(&buf, lnv_default_allocator());
    LNV_CHECK_OK(ha.offer.provide(ha.offer.user, "text/plain", &buf));
    LNV_CHECK(buf.len == 5u && strcmp(lnv_strbuf_cstr(&buf), "words") == 0);
    LNV_CHECK_EQ_INT(ha.offer.provide(ha.offer.user, "image/png", &buf), LNV_ERR_NOT_FOUND);
    lnv_strbuf_destroy(&buf);
    /* Over the second window it is the object itself. */
    reply = dr_over(&b.f, &ha, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
    reply = dr_over(&b.f, &ha, LNV_DROP_PHASE_OVER, 60.0f, 100.0f);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    reply = dr_over(&b.f, &ha, LNV_DROP_PHASE_OVER, 111.0f, 20.0f);
    LNV_CHECK((dr_states(b.box) & LNV_STATE_DROP_TARGET) != 0u);
    (void)dr_over(&b.f, &ha, LNV_DROP_PHASE_LEAVE, 0.0f, 0.0f);
    LNV_CHECK((dr_states(b.box) & LNV_STATE_DROP_TARGET) == 0u);
    DR_EXPECT(&b.f, "over(box new move app/card) leave(box) over(box new move app/card) leave(box)");
    /* Back over the first one, which hears of its own drag through the system now. */
    reply = dr_over(&a.f, &ha, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
    (void)dr_over(&a.f, &ha, LNV_DROP_PHASE_LEAVE, 0.0f, 0.0f);
    DR_EXPECT(&a.f, "over(box new move app/card) leave(box)");
    (void)dr_over(&b.f, &ha, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    reply = dr_over(&b.f, &ha, LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
    DR_EXPECT(&b.f, "over(box new move app/card) drop(box move app/card -)");
    DR_EXPECT(&a.f, "");
    end = dr_ended(&ha, LNV_DRAG_ACTION_COPY, true); /* whatever the system has made of it */
    end.drag_id = 77u;
    LNV_CHECK_EQ_INT(lnv_ui_drag_out_finished(a.f.ui, &end), LNV_ERR_NOT_FOUND);
    end.drag_id = ha.id;
    LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
    LNV_CHECK_EQ_INT(lnv_ui_drag_out_finished(a.f.ui, &end), LNV_ERR_NOT_FOUND);
    DR_EXPECT(&a.f, "finish(card move remove)");
    /* The host has not let go of it yet; the drag is over all the same. */
    reply = dr_over(&b.f, &ha, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    DR_EXPECT(&b.f, "");
    dr_host_release(&ha);
    dr_close(&a.f);
    dr_close(&b.f);
}

/* Content for another UI is made while neither of the two can be changed. The target has the same handle as the source
 * there, and is another control all the same. */
static void test_offer_for_another_ui(void)
{
    static const char *const types[] = { "text/html" };
    DrScene a, b;
    DrHost h;
    DrOffer o;
    LnvUiDragHost host = dr_host(&h);
    LnvDataOffer offer = lnv_data_offer_default();
    LnvDragOutEventData end;
    if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
    memset(&o, 0, sizeof(o));
    o.ui = a.f.ui;
    o.node = a.box->node;
    o.other = b.f.ui;
    o.other_node = b.box->node;
    LNV_CHECK_EQ_U64(a.card->node.id, b.card->node.id);
    offer.types = types;
    offer.type_count = 1u;
    offer.provide = dr_provide;
    offer.release = dr_release;
    offer.user = &o;
    a.card->desc.offer = &offer;
    dr_types(b.card, "text/html");
    dr_lift(&a);
    dr_move(&a.f, 500.0f, 20.0f);
    (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 20.0f, 20.0f);
    (void)dr_over(&b.f, &h, LNV_DROP_PHASE_DROP, 20.0f, 20.0f);
    DR_EXPECT(&b.f, "over(card new move text/html) drop(card move text/html 'text/html')");
    LNV_CHECK_EQ_U64(o.provided, 1u);
    end = dr_ended(&h, LNV_DRAG_ACTION_MOVE, true);
    LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
    DR_EXPECT(&a.f, "finish(card move remove)");
    LNV_CHECK_EQ_U64(o.released, 0u); /* the system has it still */
    dr_host_release(&h);
    LNV_CHECK_EQ_U64(o.released, 1u);
    dr_close(&a.f);
    dr_close(&b.f);
}

/* The system asks the UI for them, and it does not make them twice. */
static void test_files_for_the_system(void)
{
    static const char *const types[] = { "text/uri-list" };
    int way;
    for (way = 0; way < 4; ++way) {
        DrScene a, b;
        DrHost h;
        DrOffer o;
        LnvUiDragHost host = dr_host(&h);
        LnvDataOffer offer = lnv_data_offer_default();
        LnvDragOutEventData end;
        LnvStrBuf buf;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        memset(&o, 0, sizeof(o));
        o.ui = a.f.ui;
        o.node = a.box->node;
        o.list = "file:///C:/a";
        o.make_result = way == 2 ? LNV_ERR_IO : LNV_OK;
        offer.types = types;
        offer.type_count = 1u;
        offer.provide = dr_provide;
        offer.release = dr_release;
        offer.make_files = way == 3 ? NULL : dr_make_files;
        offer.user = &o;
        a.card->desc.offer = &offer;
        dr_types(b.box, "text/uri-list");
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        LNV_CHECK(h.has_offer && (h.offer.make_files != NULL) == (way != 3));
        lnv_strbuf_init(&buf, lnv_default_allocator());
        LNV_CHECK_OK(h.offer.provide(h.offer.user, "text/uri-list", &buf));
        lnv_strbuf_destroy(&buf);
        LNV_CHECK_EQ_U64(o.made, 0u);
        if (way == 3) {
            /* there is nothing to ask */
        } else if (way == 0) {
            /* Released over the second window: that one makes them, if its control wants files. */
            o.other = b.f.ui;
            o.other_node = b.box->node;
            (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
            LNV_CHECK_OK(h.offer.make_files(h.offer.user));
            LNV_CHECK_EQ_U64(o.made, 0u);
            (void)dr_over(&b.f, &h, LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
            LNV_CHECK_EQ_U64(o.made, 1u);
        } else {
            LNV_CHECK_EQ_INT(h.offer.make_files(h.offer.user), o.make_result);
            LNV_CHECK_EQ_INT(h.offer.make_files(h.offer.user), o.make_result);
            LNV_CHECK_EQ_U64(o.made, 1u);
        }
        b.f.len = 0u;
        end = dr_ended(&h, way == 1 || way == 3 ? LNV_DRAG_ACTION_COPY : LNV_DRAG_ACTION_NONE, way == 1 || way == 3);
        end.result = o.make_result;
        dr_host_release(&h);
        LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
        DR_EXPECT(&a.f, way == 0 ? "finish(card move remove)" : (way == 2 ? "finish(card none failed)" : "finish(card copy external)"));
        LNV_CHECK_EQ_U64(o.released, 1u);
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

/* While the system drags, both windows go on, and the drop comes before the function that has started it returns. */
static void dr_run_in_start(DrHost *h)
{
    LnvDropReply reply = dr_over(h->to, h, LNV_DROP_PHASE_OVER, 60.0f, 100.0f);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    reply = dr_over(h->to, h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(reply.action, h->copies ? LNV_DRAG_ACTION_COPY : LNV_DRAG_ACTION_MOVE);
    dr_step(h->from, 16);
    dr_step(h->to, 700);
    (void)dr_over(h->to, h, LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
}

static void test_inside_start(void)
{
    int same;
    for (same = 0; same < 2; ++same) {
        DrScene a, b;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        h.run = dr_run_in_start;
        h.from = &a.f;
        h.to = same != 0 ? &a.f : &b.f;
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        LNV_CHECK_EQ_U64(h.started, 1u);
        DR_EXPECT(h.to, "over(box new move app/card) over(box dwell move app/card) drop(box move app/card -)");
        dr_step(&a.f, 16);
        dr_host_release(&h);
        end = dr_ended(&h, LNV_DRAG_ACTION_MOVE, true);
        LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
        DR_EXPECT(&a.f, "finish(card move remove)");
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

static void test_other_programs_take_it(void)
{
    static const struct {
        LnvDragAction action;
        bool accepted, remove;
        LnvResult result;
        const char *want;
        const char *unasked;     /* without LNV_UI_DRAG_MOVE_OUT nothing is deleted, whatever the host says; NULL: the same */
    } k[] = {
        { LNV_DRAG_ACTION_COPY, true, false, LNV_OK, "finish(card copy external)", NULL },
        { LNV_DRAG_ACTION_MOVE, true, true, LNV_OK, "finish(card move remove external)", "finish(card move external)" },
        { LNV_DRAG_ACTION_MOVE, true, false, LNV_OK, "finish(card move external)", NULL }, /* the other one has moved it already */
        { LNV_DRAG_ACTION_NONE, false, false, LNV_OK, "finish(card none cancelled)", NULL },
        /* Only what has been moved is deleted, whatever else the host says. */
        { LNV_DRAG_ACTION_COPY, true, true, LNV_OK, "finish(card copy external)", NULL },
        { LNV_DRAG_ACTION_NONE, true, true, LNV_OK, "finish(card none external)", NULL },
        { LNV_DRAG_ACTION_MOVE, true, true, LNV_ERR_IO, "finish(card move external failed)", NULL },
        { LNV_DRAG_ACTION_MOVE, false, true, LNV_ERR_IO, "finish(card none failed)", NULL },
    };
    size_t i;
    for (i = 0u; i < 2u * sizeof(k) / sizeof(k[0]); ++i) {
        const size_t way = i / 2u;
        const bool may = (i & 1u) != 0u;
        DrScene s;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        if (!dr_scene_with(&s, &host)) return;
        if (may) s.card->desc.flags = LNV_UI_DRAG_MOVE_OUT;
        dr_lift(&s);
        dr_move(&s.f, 60.0f, -1.0f);
        LNV_CHECK_EQ_U64(h.allowed, may ? 3u : LNV_DRAG_ACTION_COPY);
        LNV_CHECK(h.has_offer && h.offer.type_count == 1u);
        LNV_CHECK(strcmp(h.offer.types[0], "application/x-lunivect-drag") == 0); /* nothing for others */
        end = dr_ended(&h, k[way].action, k[way].accepted);
        end.remove_source = k[way].remove;
        end.result = k[way].result;
        dr_host_release(&h);
        LNV_CHECK_OK(lnv_ui_drag_out_finished(s.f.ui, &end));
        DR_EXPECT(&s.f, may || k[way].unasked == NULL ? k[way].want : k[way].unasked);
        /* The button is up; the next press is a new one. */
        dr_down(&s.f, 20.0f, 20.0f);
        dr_up(&s.f, 20.0f, 20.0f);
        DR_EXPECT(&s.f, "");
        dr_close(&s.f);
    }
}

/* What others may do with it and get to see, and what our own windows may do. */
static void test_what_others_may(void)
{
    static const struct {
        LnvDragAction allowed;
        LnvUiDragFlags flags;
        LnvDragAction others;
        bool shown;                    /* the text; else there is only what no other program knows */
        LnvDragAction ours;            /* what a control of our second window gets proposed */
    } k[] = {
        { 3u, 0u, 1u, true, LNV_DRAG_ACTION_MOVE },
        { 7u, 0u, 5u, true, LNV_DRAG_ACTION_MOVE },
        { LNV_DRAG_ACTION_COPY, 0u, LNV_DRAG_ACTION_COPY, true, LNV_DRAG_ACTION_COPY },
        { LNV_DRAG_ACTION_LINK, 0u, LNV_DRAG_ACTION_LINK, true, LNV_DRAG_ACTION_LINK },
        { LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK, 0u, LNV_DRAG_ACTION_LINK, true, LNV_DRAG_ACTION_MOVE },
        { LNV_DRAG_ACTION_MOVE, 0u, LNV_DRAG_ACTION_COPY, false, LNV_DRAG_ACTION_MOVE },
        { LNV_DRAG_ACTION_MOVE, LNV_UI_DRAG_MOVE_OUT, LNV_DRAG_ACTION_MOVE, true, LNV_DRAG_ACTION_MOVE },
        { 7u, LNV_UI_DRAG_MOVE_OUT, 7u, true, LNV_DRAG_ACTION_MOVE },
        { LNV_DRAG_ACTION_COPY, LNV_UI_DRAG_MOVE_OUT, LNV_DRAG_ACTION_COPY, true, LNV_DRAG_ACTION_COPY },
    };
    size_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        const bool move = k[i].ours == LNV_DRAG_ACTION_MOVE, link = k[i].ours == LNV_DRAG_ACTION_LINK;
        DrScene a, b;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        LnvDropInput in = lnv_drop_input_default();
        LnvDropReply reply;
        LnvValue all;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        memset(&all, 0, sizeof(all));
        all.type = LNV_VALUE_FLAGS;
        all.u.bits = 7u;
        LNV_CHECK_OK(lnv_node_set(b.f.ui, b.box->node, LNV_PROP_DROP_ACTIONS, &all));
        a.card->desc.text = "words";
        a.card->desc.allowed = k[i].allowed;
        a.card->desc.flags = k[i].flags;
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        LNV_CHECK(h.has_offer && h.offer.type_count == 1u);
        LNV_CHECK_EQ_U64(h.allowed, k[i].others);
        LNV_CHECK(strcmp(h.offer.types[0], k[i].shown ? "text/plain" : "application/x-lunivect-drag") == 0);
        /* The system proposes one of those that it knows; that says something only if they are all there are. */
        in.position = lnv_vec2(110.0f, 20.0f);
        in.allowed = h.allowed;
        in.proposed = h.allowed & (0u - h.allowed);
        in.types = h.offer.types;
        in.type_count = h.offer.type_count;
        in.session = h.session;
        LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_U64(reply.action, h.allowed == k[i].allowed ? in.proposed : k[i].ours);
        reply = dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        LNV_CHECK_EQ_U64(reply.action, k[i].ours);
        b.f.len = 0u;
        reply = dr_over(&b.f, &h, LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
        LNV_CHECK_EQ_U64(reply.action, k[i].ours);
        DR_EXPECT(&b.f, move ? "drop(box move app/card -)" : (link ? "drop(box link app/card -)" : "drop(box copy app/card -)"));
        end = dr_ended(&h, reply.action & h.allowed, (reply.action & h.allowed) != 0u);
        dr_host_release(&h);
        LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
        DR_EXPECT(&a.f, move ? "finish(card move remove)" : (link ? "finish(card link)" : "finish(card copy)"));
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

static LnvVec2 g_dr_place_;
static void dr_note_place(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    g_dr_place_ = ((const LnvDragFinishEventArgs *)ev->args)->position;
}

static void test_host_cannot(void)
{
    DrScene s;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    if (!dr_scene_with(&s, &host)) return;
    h.result = LNV_ERR_UNSUPPORTED;
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    dr_move(&s.f, 510.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 1u); /* it is not tried again */
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    /* Something that is not to leave does not even ask, and needs no picture. */
    h.result = LNV_OK;
    h.prepared = 0u;
    s.card->desc.flags = LNV_UI_DRAG_STAY_INSIDE;
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 1u);
    LNV_CHECK_EQ_U64(h.prepared, 0u);
    dr_up(&s.f, 500.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none outside)");
    dr_close(&s.f);
}

/* Another program drags something: the drag goes on inside, and now and then the host is asked again. */
static void test_host_is_busy(void)
{
    DrScene s;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    LnvDragOutEventData end;
    int64_t deadline = INT64_MAX, since;
    int i;
    if (!dr_scene_with(&s, &host)) return;
    h.result = LNV_ERR_BUSY;
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    since = s.f.now;
    LNV_CHECK_EQ_U64(h.started, 1u);
    LNV_CHECK_EQ_U64(h.prepared, 1u);
    for (i = 0; i < 4; ++i) dr_move(&s.f, 500.0f + (float)i, 20.0f);     /* not with each movement */
    LNV_CHECK_EQ_U64(h.started, 1u);
    (void)lnv_ui_needs_frame(s.f.ui, &deadline);
    LNV_CHECK(deadline == since + 500000000LL);
    dr_step(&s.f, 499 - (s.f.now - since) / 1000000);
    LNV_CHECK_EQ_U64(h.started, 1u);
    dr_step(&s.f, 1);                                           /* the mouse need not move for it */
    LNV_CHECK_EQ_U64(h.started, 2u);
    /* Inside there is nothing to ask for, and a control works as always. */
    dr_move(&s.f, 110.0f, 20.0f);
    dr_step(&s.f, 600);
    LNV_CHECK_EQ_U64(h.started, 2u);
    deadline = INT64_MAX;
    (void)lnv_ui_needs_frame(s.f.ui, &deadline);
    LNV_CHECK(deadline > s.f.now);                              /* it does not go on asking for frames */
    s.f.len = 0u;
    /* Outside again: at once. It goes out this time. */
    h.result = LNV_OK;
    dr_move(&s.f, 500.0f, 20.0f);
    DR_EXPECT(&s.f, "leave(box)");
    LNV_CHECK_EQ_U64(h.started, 3u);
    LNV_CHECK(h.has_offer);
    dr_host_release(&h);
    end = dr_ended(&h, LNV_DRAG_ACTION_COPY, true);
    LNV_CHECK_OK(lnv_ui_drag_out_finished(s.f.ui, &end));
    DR_EXPECT(&s.f, "finish(card copy external)");
    /* The next drag does not wait for what the one before has met. */
    h.result = LNV_ERR_BUSY;
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    dr_up(&s.f, 500.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none outside)");
    LNV_CHECK_EQ_U64(h.started, 4u);
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 5u);
    dr_up(&s.f, 500.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none outside)");
    deadline = INT64_MAX;
    LNV_CHECK(!lnv_ui_needs_frame(s.f.ui, &deadline) && deadline == INT64_MAX);     /* nothing is left of it */
    dr_step(&s.f, 600);
    LNV_CHECK_EQ_U64(h.started, 5u);
    dr_close(&s.f);
}

/* What the system tells about a drag that nobody has taken. */
static void test_let_go_outside(void)
{
    static const struct {
        bool dropped, outside;
        LnvResult result;
        const char *want;
        bool known;                                             /* the place */
    } k[] = {
        { true, true, LNV_OK, "finish(card none outside)", true },
        { true, false, LNV_OK, "finish(card none)", true },     /* over one of our windows */
        { false, false, LNV_OK, "finish(card none cancelled)", false },
        { false, true, LNV_OK, "finish(card none cancelled)", false },   /* it says nothing without the other */
        { false, false, LNV_ERR_IO, "finish(card none failed)", false },
    };
    size_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        DrScene s;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        if (!dr_scene_with(&s, &host)) return;
        s.card->hook_in = LNV_UI_EVENT_DRAG_FINISH;
        s.card->hook = dr_note_place;
        g_dr_place_ = lnv_vec2(1.0f, 1.0f);
        dr_lift(&s);
        dr_move(&s.f, 500.0f, 20.0f);
        dr_host_release(&h);
        end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
        end.dropped = k[i].dropped;
        end.outside = k[i].outside;
        end.result = k[i].result;
        end.x = -30.0f;
        end.y = 700.0f;
        LNV_CHECK_OK(lnv_ui_drag_out_finished(s.f.ui, &end));
        DR_EXPECT(&s.f, k[i].want);
        if (k[i].known) LNV_CHECK(g_dr_place_.x == -30.0f && g_dr_place_.y == 700.0f);
        else LNV_CHECK(isnan(g_dr_place_.x) && isnan(g_dr_place_.y));
        dr_close(&s.f);
    }
}

static void test_cancel_outside(void)
{
    int way;
    for (way = 0; way < 5; ++way) {
        DrScene s;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        if (!dr_scene_with(&s, &host)) return;
        dr_lift(&s);
        if (way >= 3) h.finish_in_start = s.f.ui;
        h.id_late = way == 4;
        dr_move(&s.f, 500.0f, 20.0f);
        if (way == 0) LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
        if (way == 1) lnv_node_destroy(s.f.ui, s.card->node);
        if (way == 2) {
            lnv_ui_destroy(s.f.ui);
            s.f.ui = NULL;
        }
        DR_EXPECT(&s.f, "finish(card none cancelled)");
        LNV_CHECK_EQ_U64(h.cancelled, 1u);
        if (s.f.ui != NULL) {
            end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
            LNV_CHECK_EQ_INT(lnv_ui_drag_out_finished(s.f.ui, &end), LNV_ERR_NOT_FOUND);
            dr_step(&s.f, 16);
        }
        /* The system can still ask: `local` is gone, the texts are not. */
        dr_host_release(&h);
        dr_close(&s.f);
    }
}

/* It has been dropped in a window of this program, and then the source goes before the host reports the end: what has become of
 * the content is known, and it must not be reported as cancelled. */
static void test_dropped_and_gone(void)
{
    int way;
    for (way = 0; way < 6; ++way) {
        const bool copy = way >= 3;
        DrScene a, b;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        if (copy) a.card->desc.allowed = LNV_DRAG_ACTION_COPY;
        h.run = dr_run_in_start;
        h.copies = copy;
        h.from = &a.f;
        h.to = &b.f;
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        DR_EXPECT(&a.f, "");
        end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
        if (way % 3 == 0) {
            LNV_CHECK_OK(lnv_ui_cancel_drag(a.f.ui)); /* too late: nothing happens, and the end comes as usual */
            DR_EXPECT(&a.f, "");
            LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
        } else if (way % 3 == 1) {
            lnv_node_destroy(a.f.ui, a.card->node);
        } else {
            lnv_ui_destroy(a.f.ui);
            a.f.ui = NULL;
        }
        DR_EXPECT(&a.f, copy ? "finish(card copy)" : "finish(card move remove)");
        LNV_CHECK_EQ_U64(h.cancelled, 0u);
        if (a.f.ui != NULL) LNV_CHECK_EQ_INT(lnv_ui_drag_out_finished(a.f.ui, &end), LNV_ERR_NOT_FOUND);
        dr_host_release(&h);
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

/* Another window can lie over ours: then the pointer is in the viewport, and what is below it is something else. */
static bool dr_covered(void *user, LnvViewportId viewport, LnvVec2 at, bool *out_ours)
{
    LNV_CHECK_EQ_U64(viewport, LNV_VIEWPORT_MAIN);
    ((DrHost *)user)->looked++;
    *out_ours = at.x < 120.0f; /* ours from 100 to 120, and that of another program from there on */
    return at.x >= 100.0f && at.x < 130.0f;
}

static void test_another_window_above(void)
{
    DrScene s;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    LnvDragOutEventData end;
    if (!dr_scene_with(&s, &host)) return;
    lnv_uidrag_set_covered_for_app_(s.f.ui, dr_covered);
    dr_lift(&s);
    dr_move(&s.f, 60.0f, 100.0f);
    LNV_CHECK_EQ_U64(h.started, 0u);
    LNV_CHECK(h.looked > 0u);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 1u);
    DR_EXPECT(&s.f, ""); /* the box is not asked */
    dr_host_release(&h);
    end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
    LNV_CHECK_OK(lnv_ui_drag_out_finished(s.f.ui, &end));
    DR_EXPECT(&s.f, "finish(card none cancelled)");
    /* The box is not asked either if the drag does not leave, or if the system does not take it. */
    s.card->desc.flags = LNV_UI_DRAG_STAY_INSIDE;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 1u);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_NOT_ALLOWED); /* the picture of the drag may be hidden by that window */
    dr_move(&s.f, 60.0f, 100.0f);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_DEFAULT);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_NOT_ALLOWED);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_DEFAULT);
    /* Above the viewport there is the title bar of the window itself: that is not outside of the program. Further to the right there is
     * another program. */
    dr_lift(&s);
    dr_move(&s.f, 60.0f, -10.0f);
    dr_up(&s.f, 60.0f, -10.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    dr_lift(&s);
    dr_move(&s.f, 300.0f, -10.0f);
    dr_up(&s.f, 300.0f, -10.0f);
    DR_EXPECT(&s.f, "finish(card none outside)");
    s.card->desc.flags = 0u;
    h.result = LNV_ERR_UNSUPPORTED;
    dr_lift(&s);
    dr_move(&s.f, 135.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card)");
    dr_move(&s.f, 125.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 2u);
    dr_up(&s.f, 125.0f, 20.0f);
    DR_EXPECT(&s.f, "leave(box) finish(card none outside)");
    dr_close(&s.f);
}

/* ==== Drags from other programs =============================================================== */

static LnvDropInput dr_foreign(LnvDropPhase phase, float x, float y)
{
    static const char *const types[] = { "bad,type", "text/html", "text/plain", "text/uri-list" };
    LnvDropInput in = lnv_drop_input_default();
    in.phase = phase;
    in.position = lnv_vec2(x, y);
    in.allowed = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_LINK;
    in.types = types;
    in.type_count = 4u;
    return in;
}

static void dr_external_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    if (ev->type == LNV_UI_EVENT_DRAG_OVER) {
        const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
        LNV_CHECK(a->external && a->items->ui == NULL && a->local == NULL && a->local_type == NULL);
        LNV_CHECK_EQ_U64(a->type_count, 3u); /* without what cannot be a type */
        LNV_CHECK_NEAR(ev->position.x, 10.0f, 0.0f);
    }
}

static void test_foreign(void)
{
    DrScene s;
    LnvDropInput in;
    LnvDropReply reply;
    LnvValue all;
    if (!dr_scene(&s)) return;
    dr_types(s.box, "text/plain, text/html");
    memset(&all, 0, sizeof(all));
    all.type = LNV_VALUE_FLAGS;
    all.u.bits = 7u;
    LNV_CHECK_OK(lnv_node_set(s.f.ui, s.box->node, LNV_PROP_DROP_ACTIONS, &all));
    s.box->hook = dr_external_hook;
    s.box->hook_in = LNV_UI_EVENT_DRAG_OVER;
    dr_step(&s.f, 16);
    in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY); /* by default copying, from another program */
    LNV_CHECK_EQ_U64(reply.type, 2u);                     /* in the list as it was given */
    in.proposed = LNV_DRAG_ACTION_LINK;                   /* the system knows better than the keys */
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_LINK);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply)); /* the same again: nobody is bothered */
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_LINK);
    DR_EXPECT(&s.f, "over(box new copy text/plain) over(box link text/plain)");
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = "text/plain";
    in.data = (const uint8_t *)"abc";
    in.data_size = 3u;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_LINK);
    DR_EXPECT(&s.f, "drop(box link text/plain 'abc')");
    /* The content that has come is not of the type that would be proposed now. */
    in = dr_foreign(LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
    in.type = "text/html";
    in.data = (const uint8_t *)"<b>";
    in.data_size = 3u;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
    DR_EXPECT(&s.f, "over(box new copy text/html) drop(box copy text/html '<b>')");
    /* It could not be fetched. */
    in.result = LNV_ERR_TIMEOUT;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    DR_EXPECT(&s.f, "over(box new copy text/html) drop(box copy text/html failed)");
    /* Files, on nobody. */
    in = dr_foreign(LNV_DROP_PHASE_DROP, 60.0f, 100.0f);
    in.type = "text/uri-list";
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    in.phase = LNV_DROP_PHASE_LEAVE;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    DR_EXPECT(&s.f, "over(box new copy text/plain) leave(box)");
    /* A drag of the system has no source here that could cancel it, and the UI can go while it is over it. */
    in.phase = LNV_DROP_PHASE_OVER;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    DR_EXPECT(&s.f, "over(box new copy text/plain)");
    dr_close(&s.f);
}

static void dr_input_hook(DrNode *self, LnvUiEvent *ev)
{
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    LNV_UNUSED(ev);
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(self->f->ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
}

/* A drag of the system has not said good-bye when the user begins one here: its target hears of the end first. */
static void test_foreign_forgotten(void)
{
    DrScene s;
    LnvDropInput in;
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    dr_types(s.box, "app/card, text/plain");
    dr_step(&s.f, 16);
    in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new copy text/plain) prepare(card) leave(box) over(box new move app/card) drop(box move app/card -) "
                    "finish(card move remove)");
    dr_close(&s.f);
}

/* Outside of the window the system shows what can be done, not this cursor. */
static void test_cursor_outside(void)
{
    DrScene s;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    if (!dr_scene_with(&s, &host)) return;
    s.card->desc.flags = LNV_UI_DRAG_NO_PREVIEW;
    dr_lift(&s);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_NOT_ALLOWED);
    dr_move(&s.f, 500.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 1u);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_DEFAULT);
    dr_host_release(&h);
    dr_close(&s.f);
}

/* ==== Not into itself ========================================================================= */

/* A target inside of what is dragged is not there for it: the content would go with the original that the source deletes. */
static void test_into_itself(void)
{
    int way;
    for (way = 0; way < 5; ++way) {
        DrScene s;
        DrNode *group, *part, *in;
        if (!dr_scene(&s)) return;
        /* In the group: a part on the left with a slot in it, and another slot next to that part. */
        group = dr_node(&s.f, s.board, LNV_WIDGET_ABSOLUTE, "group", lnv_rect(200.0f, 100.0f, 80.0f, 60.0f));
        part = dr_node(&s.f, group->node, LNV_WIDGET_ABSOLUTE, "part", lnv_rect(0.0f, 0.0f, 40.0f, 60.0f));
        in = dr_node(&s.f, part->node, LNV_WIDGET_PANEL, "in", lnv_rect(20.0f, 0.0f, 20.0f, 20.0f));
        dr_types(in, "app/card");
        dr_types(dr_node(&s.f, group->node, LNV_WIDGET_PANEL, "beside", lnv_rect(60.0f, 0.0f, 20.0f, 20.0f)), "app/card");
        group->starts = way != 3;
        part->starts = way == 3; /* the group is dragged by its part, and shown as a whole */
        group->desc.local_type = part->desc.local_type = "app/card";
        if (way == 2) group->desc.preview = part->node; /* only this part of the group is dragged */
        if (way == 3) part->desc.preview = group->node;
        if (way == 4) group->desc.preview = s.box->node; /* only a picture: the box is no part of the group */
        dr_types(group, way == 1 || way == 3 ? "app/card" : "");
        dr_types(part, way == 2 || way == 3 ? "app/card" : "");
        dr_step(&s.f, 16);
        dr_down(&s.f, 205.0f, 140.0f);
        dr_move(&s.f, 225.0f, 110.0f); /* in the slot of the part */
        dr_move(&s.f, 270.0f, 110.0f); /* in the one beside */
        if (way == 4) dr_move(&s.f, 110.0f, 20.0f);
        dr_up(&s.f, way == 4 ? 110.0f : 270.0f, way == 4 ? 20.0f : 110.0f);
        switch (way) {
        case 0: DR_EXPECT(&s.f, "prepare(part) prepare(group) finish(group none)"); break;
        case 4:
            DR_EXPECT(&s.f, "prepare(part) prepare(group) over(box new move app/card) drop(box move app/card -) "
                            "finish(group move remove)");
            break;
        case 1: /* the source itself may be asked, and keeps what it has */
            DR_EXPECT(&s.f, "prepare(part) prepare(group) over(group new move app/card) over(group move app/card) "
                            "drop(group move app/card -) finish(group move)");
            break;
        case 2:
            DR_EXPECT(&s.f, "prepare(part) prepare(group) over(beside new move app/card) drop(beside move app/card -) "
                            "finish(group move remove)");
            break;
        default:
            DR_EXPECT(&s.f, "prepare(part) prepare(group) over(part new move app/card) leave(part) finish(part none)");
            break;
        }
        dr_close(&s.f);
    }
}

/* Whoever is around it is asked as ever; and so it is when the drag comes back through the system. Another UI may have a
 * node with the same handle, which is another one. */
static void test_into_itself_and_around(void)
{
    int way;
    for (way = 0; way < 3; ++way) {
        DrScene a, b;
        DrScene *to = way == 2 ? &b : &a;
        DrScene *each[2];
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        int i;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        each[0] = &a;
        each[1] = &b;
        for (i = 0; i < 2; ++i) {
            DrNode *slot = dr_node(&each[i]->f, each[i]->card->node, LNV_WIDGET_PANEL, "in", lnv_rect(0.0f, 0.0f, 40.0f, 20.0f));
            dr_types(slot, "app/card");
            LNV_CHECK_OK(lnv_node_append(each[i]->f.ui, each[i]->box->node, each[i]->card->node));
            LNV_CHECK_OK(lnv_node_set_length(each[i]->f.ui, each[i]->card->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(0.0f)));
            LNV_CHECK_OK(lnv_node_set_length(each[i]->f.ui, each[i]->card->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(0.0f)));
            dr_step(&each[i]->f, 16);
        }
        dr_down(&a.f, 105.0f, 15.0f);
        if (way == 0) {
            dr_move(&a.f, 115.0f, 15.0f);
            dr_up(&a.f, 115.0f, 15.0f);
            DR_EXPECT(&a.f, "prepare(in) prepare(card) prepare(box) over(box new move app/card) drop(box move app/card -) finish(card move remove)");
        } else {
            dr_move(&a.f, 500.0f, 15.0f);
            DR_EXPECT(&a.f, "prepare(in) prepare(card) prepare(box)");
            (void)dr_over(&to->f, &h, LNV_DROP_PHASE_OVER, 115.0f, 15.0f);
            (void)dr_over(&to->f, &h, LNV_DROP_PHASE_DROP, 115.0f, 15.0f);
            DR_EXPECT(&to->f, way == 1 ? "over(box new move app/card) drop(box move app/card -)"
                                       : "over(in new move app/card) drop(in move app/card -)");
            end = dr_ended(&h, LNV_DRAG_ACTION_MOVE, true);
            LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
            DR_EXPECT(&a.f, "finish(card move remove)");
            dr_host_release(&h);
        }
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

/* Rows of a list that tells which ones are dragged: slots in those are not there for them, and slots in the others are. */
static void test_rows_into_rows(void)
{
    static const struct {
        uint32_t rows;          /* that are dragged, from the one that is pressed on */
        float to;               /* the row where it is let go */
        const char *want;
    } k[] = {
        { 1u, 1.0f, "prepare(rows) finish(rows none)" },
        { 1u, 3.0f, "prepare(rows) over(slot3 new move app/row) drop(slot3 move app/row -) finish(rows move remove)" },
        { 2u, 2.0f, "prepare(rows) finish(rows none)" },
        { 2u, 3.0f, "prepare(rows) over(slot3 new move app/row) drop(slot3 move app/row -) finish(rows move remove)" },
        { 2u, 0.0f, "prepare(rows) over(slot0 new move app/row) drop(slot0 move app/row -) finish(rows move remove)" },
    };
    static const char *const names[] = { "slot0", "slot1", "slot2", "slot3" };
    size_t i;
    for (i = 0u; i < 2u * sizeof(k) / sizeof(k[0]); ++i) {
        const size_t c = i % (sizeof(k) / sizeof(k[0]));
        DrScene s;
        DrNode *rows;
        uint32_t r;
        g_dr_rows_have_ids = c != i;
        if (!dr_scene(&s)) return;
        rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
        rows->starts = true;
        rows->desc.local_type = "app/row";
        for (r = 0u; r < 4u; ++r) {
            DrNode *slot = dr_node(&s.f, rows->node, LNV_WIDGET_PANEL, names[r], lnv_rect(50.0f, (float)r * 20.0f, 50.0f, 20.0f));
            dr_types(slot, "app/row");
        }
        dr_step(&s.f, 16);
        g_dr_dragged_rows = k[c].rows;
        dr_down(&s.f, 210.0f, 130.0f);
        dr_move(&s.f, 260.0f, 130.0f); /* its own slot */
        g_dr_dragged_rows = 1u;        /* at another place the list would take that row only */
        dr_move(&s.f, 260.0f, 110.0f + k[c].to * 20.0f);
        dr_up(&s.f, 260.0f, 110.0f + k[c].to * 20.0f);
        DR_EXPECT(&s.f, k[c].want);
        g_dr_dragged_rows = 0u;
        g_dr_rows_have_ids = false;
        dr_close(&s.f);
    }
}

/* ---- the lists that there are ---------------------------------------------------------------- */

static uint32_t dr_ten(const LnvListModel *model)
{
    LNV_UNUSED(model);
    return 10u;
}

static uint64_t dr_ten_key(const LnvListModel *model, uint32_t index)
{
    LNV_UNUSED(model);
    return index + 1u;
}

static LnvResult dr_no_subscribe(LnvListModel *model, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void dr_no_unsubscribe(LnvListModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static const LnvListModelVtbl g_dr_ten_vtbl = { (uint32_t)sizeof(LnvListModelVtbl), dr_ten, dr_ten_key, NULL, NULL,
                                                dr_no_subscribe, dr_no_unsubscribe };

/* Ten nodes without any below them. */
static uint32_t dr_tree_count(const LnvTreeModel *model, uint64_t parent_id)
{
    LNV_UNUSED(model);
    return parent_id == LNV_TREE_ROOT_ID ? 10u : 0u;
}

static uint64_t dr_tree_id(const LnvTreeModel *model, uint64_t parent_id, uint32_t child_index)
{
    LNV_UNUSED(model);
    LNV_UNUSED(parent_id);
    return 1000u + child_index;
}

static bool dr_tree_has_children(const LnvTreeModel *model, uint64_t node_id)
{
    return dr_tree_count(model, node_id) > 0u;
}

static LnvResult dr_tree_subscribe(LnvTreeModel *model, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void dr_tree_unsubscribe(LnvTreeModel *model, uint64_t token)
{
    LNV_UNUSED(model);
    LNV_UNUSED(token);
}

static const LnvTreeModelVtbl g_dr_tree_vtbl = { (uint32_t)sizeof(LnvTreeModelVtbl), dr_tree_count, dr_tree_id,
                                                 dr_tree_has_children, NULL, dr_tree_subscribe, dr_tree_unsubscribe };

/* What a slot in a row hears; its x is the column. */
static void dr_slot_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvRect at = lnv_node_window_bounds(ui, ev->current);
    dr_log((DrUi *)user, "%s(%d,%d)", ev->type == LNV_UI_EVENT_DROP ? "drop" : ev->type == LNV_UI_EVENT_DRAG_LEAVE ? "leave" : "over",
           (int)at.x, (int)at.y);
}

static void dr_tree_bind(LnvUi *ui, LnvNode item, const LnvTreeModel *model, uint64_t id, uint32_t depth, bool expanded,
                         bool has_children, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(item);
    LNV_UNUSED(model);
    LNV_UNUSED(id);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
}

static LnvResult dr_item_with_slot(LnvUi *ui, void *user, LnvNode *out)
{
    LnvNode slot;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_STACK, out);
    if (r != LNV_OK) return r;
    r = lnv_node_create(ui, LNV_WIDGET_PANEL, &slot);
    if (r != LNV_OK) return r;
    LNV_CHECK_OK(lnv_node_append(ui, *out, slot));
    LNV_CHECK_OK(lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, slot, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_string(ui, slot, LNV_PROP_DROP_TYPES, "app/row"));
    LNV_CHECK_OK(lnv_node_on(ui, slot, LNV_UI_EVENT_DRAG_OVER, 0u, dr_slot_handler, user, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, slot, LNV_UI_EVENT_DRAG_LEAVE, 0u, dr_slot_handler, user, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, slot, LNV_UI_EVENT_DROP, 0u, dr_slot_handler, user, NULL));
    return LNV_OK;
}

static LnvResult dr_list_item(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out)
{
    LNV_UNUSED(view_type);
    return dr_item_with_slot(ui, user, out);
}

static void dr_list_bind(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t index, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(item);
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
}

static LnvResult dr_table_cell(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out)
{
    LNV_UNUSED(column_id);
    return dr_item_with_slot(ui, user, out);
}

static LnvNode g_dr_first_cell; /* of the second row */

static void dr_table_bind(LnvUi *ui, LnvNode cell, const LnvListModel *model, uint32_t row, uint32_t column_id, void *user)
{
    if (row == 1u && column_id == 1u) g_dr_first_cell = cell;
    dr_list_bind(ui, cell, model, row, user);
}

/* From one row into the slot of another one, and not into its own, in any column of it. The last one is the table again, with a
 * picture of the first cell only: the rest of the row is dragged all the same. */
static void test_built_in_rows_into_rows(void)
{
    static const LnvWidgetClassId widgets[] = { LNV_WIDGET_LIST_VIEW, LNV_WIDGET_TABLE_VIEW, LNV_WIDGET_TREE_VIEW };
    static const char *const want[] = { "over(201,141) drop(201,141) finish(list move remove)",
                                        "over(288,170) drop(288,170) finish(list move remove)",
                                        "over(226,140) drop(226,140) finish(list move remove)" };
    int way;
    for (way = 0; way < 4; ++way) {
        const int table = way == 3 ? 1 : way;
        static LnvListModel model = { &g_dr_ten_vtbl };
        static LnvTreeModel tree = { &g_dr_tree_vtbl };
        DrScene s;
        DrNode *list;
        float top = 100.0f;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        int may;
        if (!dr_scene_with(&s, &host)) return;
        list = dr_node(&s.f, s.board, widgets[table], "list", lnv_rect(200.0f, 100.0f, 160.0f, 150.0f));
        if (table == 2) {
            LnvTreeViewDelegate dg = lnv_tree_view_delegate_default();
            dg.create_item = dr_list_item;
            dg.bind_item = dr_tree_bind;
            dg.user = &s.f;
            LNV_CHECK_OK(lnv_tree_view_set_delegate(s.f.ui, list->node, &dg));
            LNV_CHECK_OK(lnv_tree_view_set_model(s.f.ui, list->node, &tree));
            LNV_CHECK_OK(lnv_node_set_float(s.f.ui, list->node, LNV_PROP_ITEM_EXTENT, 20.0f));
        } else if (table != 0) {
            LnvTableCellDelegate dg = lnv_table_cell_delegate_default();
            LnvTableColumnDesc cols[2];
            LnvValue v;
            uint32_t i;
            for (i = 0u; i < 2u; ++i) {
                cols[i] = lnv_table_column_desc_default();
                cols[i].column_id = i + 1u;
                cols[i].title_utf8 = "Column";
                cols[i].width_dip = 80.0f;
            }
            dg.create_cell = dr_table_cell;
            dg.bind_cell = dr_table_bind;
            dg.user = &s.f;
            LNV_CHECK_OK(lnv_table_view_set_columns(s.f.ui, list->node, cols, 2u));
            LNV_CHECK_OK(lnv_table_view_set_delegate(s.f.ui, list->node, &dg));
            LNV_CHECK_OK(lnv_table_view_set_model(s.f.ui, list->node, &model));
            LNV_CHECK_OK(lnv_node_set_float(s.f.ui, list->node, LNV_PROP_ROW_HEIGHT, 20.0f));
            LNV_CHECK_OK(lnv_node_get(s.f.ui, list->node, LNV_PROP_HEADER_HEIGHT, &v));
            top += v.u.f;
        } else {
            LnvListViewDelegate dg = lnv_list_view_delegate_default();
            dg.create_item = dr_list_item;
            dg.bind_item = dr_list_bind;
            dg.user = &s.f;
            LNV_CHECK_OK(lnv_list_view_set_delegate(s.f.ui, list->node, &dg));
            LNV_CHECK_OK(lnv_list_view_set_model(s.f.ui, list->node, &model));
            LNV_CHECK_OK(lnv_node_set_float(s.f.ui, list->node, LNV_PROP_ITEM_EXTENT, 20.0f));
        }
        list->starts = true;
        list->desc.local_type = "app/row";
        dr_step(&s.f, 16);
        dr_step(&s.f, 16);
        if (way == 3) list->desc.preview = g_dr_first_cell;
        s.f.len = 0u;
        dr_down(&s.f, 210.0f, top + 30.0f); /* the second row; in the tree that is the indentation */
        dr_move(&s.f, 220.0f, top + 30.0f);
        dr_move(&s.f, 320.0f, top + 30.0f);
        LNV_CHECK_OK(list->started);
        DR_EXPECT(&s.f, "prepare(list)");
        dr_move(&s.f, 320.0f, top + 50.0f);
        dr_up(&s.f, 320.0f, top + 50.0f);
        DR_EXPECT(&s.f, want[table]);
        for (may = 0; may < 2; ++may) {     /* out of the window: rows are like everything else */
            LnvDragOutEventData end;
            list->desc.flags = may != 0 ? LNV_UI_DRAG_MOVE_OUT : 0u;
            dr_down(&s.f, 210.0f, top + 30.0f);
            dr_move(&s.f, 220.0f, top + 30.0f);
            dr_move(&s.f, 500.0f, top + 30.0f);
            LNV_CHECK_EQ_U64(h.started, (uint64_t)may + 1u);
            LNV_CHECK_EQ_U64(h.allowed, may != 0 ? 3u : LNV_DRAG_ACTION_COPY);
            s.f.len = 0u;
            end = dr_ended(&h, LNV_DRAG_ACTION_MOVE, true);
            dr_host_release(&h);
            LNV_CHECK_OK(lnv_ui_drag_out_finished(s.f.ui, &end));
            DR_EXPECT(&s.f, may != 0 ? "finish(list move remove external)" : "finish(list move external)");
        }
        dr_close(&s.f);
    }
}

/* ==== One drag comes over the UI while another one is over it ================================= */

/* An offer of `types` that counts its calls in `o`. */
static LnvDataOffer dr_offer(DrOffer *o, const char *const *types, uint32_t count, DrScene *source)
{
    LnvDataOffer offer = lnv_data_offer_default();
    memset(o, 0, sizeof(*o));
    o->ui = source->f.ui;
    o->node = source->box->node;
    offer.types = types;
    offer.type_count = count;
    offer.provide = dr_provide;
    offer.release = dr_release;
    offer.user = o;
    return offer;
}

static const char *const g_dr_html[] = { "text/html" };

/* A finger has lifted the card and rests, and a drag of the system comes over the UI. When the finger moves, that one
 * leaves first; the system may go on talking about it. */
static void test_held_and_another_drag(void)
{
    int way;
    for (way = 0; way < 3; ++way) {
        DrScene s;
        LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        LnvDropReply reply;
        if (!dr_scene(&s)) return;
        dr_types(s.box, "app/card, text/plain");
        dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 5u, 20.0f, 20.0f);
        dr_step(&s.f, 16);
        dr_step(&s.f, 600);
        DR_EXPECT(&s.f, "prepare(card)");
        LNV_CHECK_OK(s.card->started);
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        if (way > 0) { /* the target that is left ends the drag that comes: with a move, or with the release */
            s.box->hook = dr_cancel_hook;
            s.box->hook_in = LNV_UI_EVENT_DRAG_LEAVE;
        }
        dr_touch(&s.f, way == 2 ? LNV_EVENT_POINTER_UP : LNV_EVENT_POINTER_MOVE, 5u, 120.0f, 30.0f);
        dr_step(&s.f, 16);
        if (way == 0) {
            DR_EXPECT(&s.f, "over(box new copy text/plain) leave(box) over(box new move app/card)");
            LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
            LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
            in.phase = LNV_DROP_PHASE_LEAVE;
            LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
            DR_EXPECT(&s.f, "");
        } else {
            DR_EXPECT(&s.f, "over(box new copy text/plain) leave(box) finish(card none cancelled)");
            s.box->hook = NULL;
        }
        if (way != 2) dr_touch(&s.f, LNV_EVENT_POINTER_UP, 5u, 120.0f, 30.0f);
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, way == 0 ? "drop(box move app/card -) finish(card move remove)" : "");
        /* The next press is a new one. */
        dr_listen(s.card, LNV_UI_EVENT_CLICK);
        dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 5u, 20.0f, 20.0f);
        dr_step(&s.f, 16);
        dr_touch(&s.f, LNV_EVENT_POINTER_UP, 5u, 20.0f, 20.0f);
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, "click(card)");
        dr_close(&s.f);
    }
}

/* The same with a drag of another UI, whose content is counted. */
static void test_held_and_another_ui(void)
{
    DrScene a, b;
    DrHost h;
    DrOffer o;
    LnvUiDragHost host = dr_host(&h);
    LnvDataOffer offer;
    LnvDragOutEventData end;
    if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
    offer = dr_offer(&o, g_dr_html, 1u, &a);
    a.card->desc.offer = &offer;
    dr_lift(&a);
    dr_move(&a.f, 500.0f, 20.0f);
    dr_touch(&b.f, LNV_EVENT_POINTER_DOWN, 5u, 20.0f, 20.0f);
    dr_step(&b.f, 16);
    dr_step(&b.f, 600);
    (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    dr_touch(&b.f, LNV_EVENT_POINTER_MOVE, 5u, 120.0f, 30.0f);
    dr_step(&b.f, 16);
    dr_touch(&b.f, LNV_EVENT_POINTER_UP, 5u, 120.0f, 30.0f);
    dr_step(&b.f, 16);
    DR_EXPECT(&b.f, "prepare(card) over(box new move app/card) leave(box) over(box new move app/card) "
                    "drop(box move app/card -) finish(card move remove)");
    (void)dr_over(&b.f, &h, LNV_DROP_PHASE_LEAVE, 0.0f, 0.0f);
    end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
    LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
    LNV_CHECK_EQ_U64(o.released, 0u);
    dr_host_release(&h);
    LNV_CHECK_EQ_U64(o.released, 1u);
    DR_EXPECT(&a.f, "finish(card none cancelled)");
    dr_close(&a.f);
    dr_close(&b.f);
}

static void dr_over_in_start(DrHost *h)
{
    (void)dr_over(h->to, h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    h->result = LNV_ERR_IO; /* and then it cannot after all */
}

/* The host brings the drag over the UI and then says that it has not begun one. */
static void test_host_cannot_after_all(void)
{
    int way;
    for (way = 0; way < 2; ++way) {
        DrScene s;
        DrHost h;
        DrOffer o;
        LnvUiDragHost host = dr_host(&h);
        LnvDataOffer offer;
        if (!dr_scene_with(&s, &host)) return;
        offer = dr_offer(&o, g_dr_html, 1u, &s);
        s.card->desc.offer = &offer;
        h.run = dr_over_in_start;
        h.to = &s.f;
        if (way == 1) {
            s.box->hook = dr_cancel_hook;
            s.box->hook_in = LNV_UI_EVENT_DRAG_LEAVE;
        }
        dr_lift(&s);
        dr_move(&s.f, 500.0f, 20.0f);
        if (way == 0) {
            DR_EXPECT(&s.f, "over(box new move app/card) leave(box)");
            dr_move(&s.f, 112.0f, 20.0f);
            dr_up(&s.f, 112.0f, 20.0f);
            DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
        } else {
            DR_EXPECT(&s.f, "over(box new move app/card) leave(box) finish(card none cancelled)");
            dr_move(&s.f, 112.0f, 20.0f);
            dr_up(&s.f, 112.0f, 20.0f);
            DR_EXPECT(&s.f, "");
        }
        LNV_CHECK_EQ_U64(h.started, 1u);
        LNV_CHECK_EQ_U64(h.cancelled, 0u);
        LNV_CHECK_EQ_U64(o.released, 1u);
        dr_close(&s.f);
    }
}

static LnvUi *g_dr_source_ui;

static void dr_cancel_source_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_ui_cancel_drag(g_dr_source_ui));
}

static void dr_host_cancel_and_release(void *user, uint64_t drag_id)
{
    dr_host_cancel(user, drag_id);
    dr_host_release((DrHost *)user);
}

/* A handler in the second UI ends the drag of the first one, and the host lets go of the content at once: nobody else has
 * it then while lnv_ui_drop_input still works with it. */
static void test_content_goes_in_a_handler(void)
{
    static const struct {
        LnvUiEventType in;
        LnvDropPhase phase;
        float x;
        const char *want;
    } k[] = {
        { LNV_UI_EVENT_DRAG_LEAVE, LNV_DROP_PHASE_LEAVE, 110.0f, "over(box new move app/card) leave(box)" },
        { LNV_UI_EVENT_DRAG_LEAVE, LNV_DROP_PHASE_OVER, 60.0f, "over(box new move app/card) leave(box)" },
        { LNV_UI_EVENT_DRAG_LEAVE, LNV_DROP_PHASE_DROP, 60.0f, "over(box new move app/card) leave(box)" },
        { LNV_UI_EVENT_DRAG_OVER, LNV_DROP_PHASE_OVER, 110.0f, "over(box new move app/card) leave(box)" },
        { LNV_UI_EVENT_DRAG_OVER, LNV_DROP_PHASE_DROP, 110.0f, "over(box new move app/card) leave(box)" },
        { LNV_UI_EVENT_DROP, LNV_DROP_PHASE_DROP, 110.0f, "over(box new move app/card) drop(box move app/card -)" },
    };
    size_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        DrScene a, b;
        DrHost h;
        DrOffer o;
        LnvUiDragHost host = dr_host(&h);
        LnvDataOffer offer;
        host.cancel = dr_host_cancel_and_release;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        offer = dr_offer(&o, g_dr_html, 1u, &a);
        a.card->desc.offer = &offer;
        g_dr_source_ui = a.f.ui;
        b.box->hook = dr_cancel_source_hook;
        b.box->hook_in = k[i].in;
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        if (k[i].in != LNV_UI_EVENT_DRAG_OVER) (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        LNV_CHECK_EQ_U64(dr_over(&b.f, &h, k[i].phase, k[i].x, 20.0f).action,
                         k[i].in == LNV_UI_EVENT_DROP ? LNV_DRAG_ACTION_MOVE : LNV_DRAG_ACTION_NONE);
        DR_EXPECT(&b.f, k[i].want);
        DR_EXPECT(&a.f, "finish(card none cancelled)");
        LNV_CHECK_EQ_U64(h.cancelled, 1u);
        LNV_CHECK_EQ_U64(o.released, 1u); /* with the end of the call */
        LNV_CHECK((dr_states(b.box) & LNV_STATE_DROP_TARGET) == 0u);
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

static DrNode *g_dr_starter;

static void dr_start_hook(DrNode *self, LnvUiEvent *ev)
{
    DrNode *n = g_dr_starter;
    LNV_UNUSED(ev);
    g_dr_starter = NULL;
    if (n != NULL) n->started = lnv_ui_start_drag(self->f->ui, n->node, &n->desc);
}

/* lnv_ui_start_drag lets a drag of the system leave first, and the handlers of that can do anything: whoever is told that
 * it has begun gets one onDragFinish, and what was offered is released once. */
static void test_started_while_another_leaves(void)
{
    int way;
    for (way = 0; way < 2; ++way) {
        DrScene s;
        DrNode *second;
        DrOffer o, o2;
        LnvDataOffer offer, offer2;
        LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        LnvDropReply reply;
        if (!dr_scene(&s)) return;
        second = dr_node(&s.f, s.board, LNV_WIDGET_PANEL, "second", lnv_rect(200.0f, 200.0f, 40.0f, 20.0f));
        offer = dr_offer(&o, g_dr_html, 1u, &s);
        offer2 = dr_offer(&o2, g_dr_html, 1u, &s);
        s.card->desc.offer = &offer;
        second->desc.offer = &offer2;
        dr_types(s.box, "text/plain");
        dr_step(&s.f, 16);
        dr_down(&s.f, 20.0f, 20.0f);
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        g_dr_victim = s.card->node;
        g_dr_starter = second;
        s.box->hook = way == 0 ? dr_destroy_hook : dr_start_hook;
        s.box->hook_in = LNV_UI_EVENT_DRAG_LEAVE;
        dr_move(&s.f, 60.0f, 100.0f);
        LNV_CHECK_EQ_INT(s.card->started, way == 0 ? LNV_ERR_STALE_HANDLE : LNV_ERR_BUSY);
        dr_move(&s.f, 61.0f, 100.0f);
        dr_up(&s.f, 61.0f, 100.0f);
        LNV_CHECK_EQ_U64(o.released, 0u); /* it still belongs to the caller */
        if (way == 0) {
            DR_EXPECT(&s.f, "over(box new copy text/plain) prepare(card) leave(box)");
            LNV_CHECK_EQ_U64(o2.released, 0u);
        } else {
            DR_EXPECT(&s.f, "over(box new copy text/plain) prepare(card) leave(box) finish(second none)");
            LNV_CHECK_OK(second->started);
            LNV_CHECK_EQ_U64(o2.released, 1u);
        }
        dr_close(&s.f);
    }
}

/* The UI is going: whoever is told of the end of its drag cannot begin another one with a second finger. */
static void test_started_while_destroyed(void)
{
    DrScene s;
    DrOffer o, o2;
    LnvDataOffer offer, offer2;
    DrNode *second;
    if (!dr_scene(&s)) return;
    second = dr_node(&s.f, s.board, LNV_WIDGET_PANEL, "second", lnv_rect(200.0f, 200.0f, 40.0f, 20.0f));
    offer = dr_offer(&o, g_dr_html, 1u, &s);
    offer2 = dr_offer(&o2, g_dr_html, 1u, &s);
    s.card->desc.offer = &offer;
    second->desc.offer = &offer2;
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 210.0f, 210.0f);
    dr_step(&s.f, 16);
    g_dr_starter = second;
    s.card->hook = dr_start_hook;
    s.card->hook_in = LNV_UI_EVENT_DRAG_FINISH;
    lnv_ui_destroy(s.f.ui);
    s.f.ui = NULL;
    DR_EXPECT(&s.f, "finish(card none cancelled)");
    LNV_CHECK_EQ_INT(second->started, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(o.released, 1u);
    LNV_CHECK_EQ_U64(o2.released, 0u); /* it still belongs to the caller */
    dr_close(&s.f);
}

/* A second start while a drag is over its target changes nothing about that. */
static void test_started_twice(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card)");
    dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, 9u, LNV_BUTTON_LEFT, 20.0f, 20.0f, 0u);
    dr_step(&s.f, 16);
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(s.f.ui, s.card->node, &s.card->desc), LNV_ERR_BUSY);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "drop(box move app/card -) finish(card move remove)");
    dr_close(&s.f);
}

/* ==== The source ends while its drag is over another UI ======================================= */

/* A drag of `a` over `x`, `y` of the viewport of `b`. */
static void dr_over_in(DrScene *b, DrHost *h, LnvViewportId viewport, LnvDropPhase phase, float x, float y, LnvResult want)
{
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    in.phase = phase;
    in.position = lnv_vec2(x, y);
    in.allowed = h->allowed;
    in.types = h->offer.types;
    in.type_count = h->offer.type_count;
    in.session = h->session;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(b->f.ui, viewport, &in, &reply), want);
    LNV_CHECK(want == LNV_OK || reply.action == LNV_DRAG_ACTION_NONE);
}

/* Whatever the other UI does, it does not keep the content: not below nobody, not in a window that is gone. */
static void test_content_is_released(void)
{
    int way;
    for (way = 0; way < 5; ++way) {
        DrScene a, b;
        DrNode *tool, *in_tool;
        DrHost h;
        DrOffer o;
        LnvUiDragHost host = dr_host(&h);
        LnvDataOffer offer;
        LnvDragOutEventData end;
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        LnvViewportId viewport = LNV_VIEWPORT_MAIN;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        offer = dr_offer(&o, g_dr_html, 1u, &a);
        a.card->desc.offer = &offer;
        tool = dr_node(&b.f, b.board, LNV_WIDGET_ABSOLUTE, "tool", lnv_rect(200.0f, 100.0f, 200.0f, 150.0f));
        in_tool = dr_node(&b.f, tool->node, LNV_WIDGET_PANEL, "in", lnv_rect(0.0f, 0.0f, 50.0f, 50.0f));
        dr_types(in_tool, "app/card");
        m.width = 200.0f;
        m.height = 150.0f;
        LNV_REQUIRE(lnv_ui_viewport_create_(b.f.ui, tool->node, "Tool", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, &viewport) ==
                    LNV_OK);
        dr_step(&b.f, 16);
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        switch (way) {
        case 0: /* over nothing */
        case 1: /* the same; the first UI ends with its context, and the second one has not had another frame */
            dr_over_in(&b, &h, LNV_VIEWPORT_MAIN, LNV_DROP_PHASE_OVER, 500.0f, 20.0f, LNV_OK);
            break;
        case 2: /* over a target */
            dr_over_in(&b, &h, LNV_VIEWPORT_MAIN, LNV_DROP_PHASE_OVER, 110.0f, 20.0f, LNV_OK);
            break;
        default: /* the window with the target is closed; then the system says that it has left it, or nothing more */
            dr_over_in(&b, &h, viewport, LNV_DROP_PHASE_OVER, 10.0f, 10.0f, LNV_OK);
            lnv_node_destroy(b.f.ui, tool->node);
            dr_step(&b.f, 16);
            DR_EXPECT(&b.f, "over(in new move app/card)");
            LNV_CHECK(!lnv_ui_viewport_exists_(b.f.ui, viewport));
            LNV_CHECK(!lnv_uidrag_get_(b.f.ui)->over);
            if (way == 3) dr_over_in(&b, &h, viewport, LNV_DROP_PHASE_LEAVE, 0.0f, 0.0f, LNV_OK);
            dr_over_in(&b, &h, viewport, LNV_DROP_PHASE_OVER, 10.0f, 10.0f, LNV_ERR_NOT_FOUND);
            break;
        }
        LNV_CHECK_EQ_U64(o.released, 0u);
        if (way == 1) {
            lnv_ui_destroy(a.f.ui);
            a.f.ui = NULL;
            LNV_CHECK_EQ_U64(h.cancelled, 1u);
        } else {
            end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
            LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
        }
        dr_host_release(&h);
        LNV_CHECK_EQ_U64(o.released, 1u);
        DR_EXPECT(&b.f, way == 2 ? "over(box new move app/card) leave(box)" : "");
        dr_close(&a.f); /* with its context */
        dr_step(&b.f, 16);
        DR_EXPECT(&b.f, "");
        dr_close(&b.f);
    }
}

/* The source has had its onDragFinish, and what `local` points to may be gone: nobody may be given it any more. */
static void test_source_gone_before_the_drop(void)
{
    DrScene s;
    DrNode *inner;
    if (!dr_scene(&s)) return;
    inner = dr_node(&s.f, s.box->node, LNV_WIDGET_PANEL, "inner", lnv_rect(0.0f, 0.0f, 30.0f, 30.0f));
    dr_types(inner, "app/card");
    inner->answers = true;
    inner->answer = LNV_DRAG_ACTION_NONE;
    inner->hook = dr_destroy_hook;
    inner->hook_in = LNV_UI_EVENT_DRAG_LEAVE;
    g_dr_victim = s.card->node;
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(inner new move app/card) over(box new move app/card) leave(inner) finish(card none) "
                    "leave(box)");
    LNV_CHECK((dr_states(s.box) & LNV_STATE_DROP_TARGET) == 0u);
    dr_close(&s.f);
}

static void test_source_gone_while_over_another_ui(void)
{
    DrScene a, b;
    DrNode *inner;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
    dr_lift(&a);
    dr_move(&a.f, 500.0f, 20.0f);
    (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    DR_EXPECT(&b.f, "over(box new move app/card)");
    LNV_CHECK_OK(lnv_ui_cancel_drag(a.f.ui));
    DR_EXPECT(&a.f, "finish(card none cancelled)");
    DR_EXPECT(&b.f, "leave(box)"); /* at once, not with its next frame */
    LNV_CHECK((dr_states(b.box) & LNV_STATE_DROP_TARGET) == 0u);
    dr_step(&b.f, 800);
    dr_host_release(&h);
    /* The first one that is asked ends the drag; the one around it is not asked any more. */
    inner = dr_node(&b.f, b.box->node, LNV_WIDGET_PANEL, "inner", lnv_rect(0.0f, 0.0f, 30.0f, 30.0f));
    dr_types(inner, "app/card");
    inner->answers = true;
    inner->answer = LNV_DRAG_ACTION_NONE;
    inner->hook = dr_cancel_source_hook;
    inner->hook_in = LNV_UI_EVENT_DRAG_OVER;
    g_dr_source_ui = a.f.ui;
    dr_step(&b.f, 16);
    dr_up(&a.f, 500.0f, 20.0f);
    dr_lift(&a);
    dr_move(&a.f, 500.0f, 20.0f);
    (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    DR_EXPECT(&b.f, "over(inner new move app/card) leave(inner)");
    DR_EXPECT(&a.f, "finish(card none cancelled)");
    dr_host_release(&h);
    dr_close(&a.f);
    dr_close(&b.f);
}

/* Another drag comes without a good-bye of the last one: the answer of a target was about types that are gone. */
static void test_foreign_other_types(void)
{
    static const char *const first[] = { "text/html", "text/plain", "application/c" };
    static const char *const longer[] = {
        "text/html", "application/a-name-that-is-long-enough-for-the-characters-of-all-types-to-need-another-block-of-memory"
    };
    static const char *const only_the_first_differs[] = { "text/htm", "text/plain", "application/c" };
    static const struct {
        const char *const *types;
        uint32_t count;
        uint32_t type;
        const char *want;
    } next[] = {
        { longer, 2u, 0u, "over(box new copy text/html) leave(box) over(box new copy text/html) drop(box copy text/html '<b>')" },
        { first, 2u, 0u, "over(box new copy text/html) leave(box) over(box new copy text/html) drop(box copy text/html '<b>')" },
        { only_the_first_differs, 3u, 2u,
          "over(box new copy text/html) leave(box) over(box new copy application/c) drop(box copy application/c '<b>')" },
    };
    size_t i;
    for (i = 0u; i < sizeof(next) / sizeof(next[0]); ++i) {
        DrScene s;
        LnvDropInput in;
        LnvDropReply reply;
        if (!dr_scene(&s)) return;
        dr_types(s.box, "text/html, application/c");
        dr_step(&s.f, 16);
        s.box->answers = true;
        s.box->answer = LNV_DRAG_ACTION_COPY;
        s.box->answer_type = "application/c";
        in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        in.types = first;
        in.type_count = 3u;
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_OK(s.box->answered);
        LNV_CHECK_EQ_U64(reply.type, 2u);
        s.box->answers = false;
        in.types = next[i].types;
        in.type_count = next[i].count;
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_U64(reply.type, next[i].type);
        in.phase = LNV_DROP_PHASE_DROP;
        in.type = in.types[reply.type];
        in.data = (const uint8_t *)"<b>";
        in.data_size = 3u;
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        DR_EXPECT(&s.f, next[i].want);
        dr_close(&s.f);
    }
}

/* A target may ask for any type on offer, also for one that `dropTypes` does not name; then that is what comes. */
static void test_foreign_asked_for(void)
{
    DrScene s;
    LnvDropInput in;
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    dr_types(s.box, "text/html");
    dr_step(&s.f, 16);
    s.box->answers = true;
    s.box->answer = LNV_DRAG_ACTION_COPY;
    s.box->answer_type = "text/plain";
    in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_OK(s.box->answered);
    LNV_CHECK_EQ_U64(reply.type, 2u);
    s.box->answers = false; /* the content is there: this is what is proposed now */
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = "text/plain";
    in.data = (const uint8_t *)"abc";
    in.data_size = 3u;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
    DR_EXPECT(&s.f, "over(box new copy text/html) over(box copy text/plain) drop(box copy text/plain 'abc')");
    /* Content that nobody has asked for goes to nobody. */
    in.phase = LNV_DROP_PHASE_OVER;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    in.phase = LNV_DROP_PHASE_DROP;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    DR_EXPECT(&s.f, "over(box new copy text/html) leave(box)");
    /* A target that has refused has not asked for anything, whatever it has named. */
    s.box->answers = true;
    s.box->answer = LNV_DRAG_ACTION_NONE;
    in.phase = LNV_DROP_PHASE_OVER;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_OK(s.box->answered);
    in.phase = LNV_DROP_PHASE_DROP;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    DR_EXPECT(&s.f, "over(box new copy text/html) leave(box)");
    dr_close(&s.f);
}

/* A drop is the last thing that is heard of a drag: also when it is refused, the target must not go on waiting. */
static void test_refused_drop(void)
{
    static const char *const null_type[] = { NULL };
    int way;
    for (way = 0; way < 7; ++way) {
        DrScene s;
        LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        LnvDropReply reply;
        LnvResult want = LNV_ERR_INVALID_ARGUMENT;
        LnvViewportId viewport = LNV_VIEWPORT_MAIN;
        if (!dr_scene(&s)) return;
        dr_types(s.box, "text/plain");
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, "over(box new copy text/plain)");
        in = dr_foreign(LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
        in.type = "text/plain";
        in.data = (const uint8_t *)"abc";
        in.data_size = 3u;
        switch (way) {
        case 0:
            in.data_size = LNV_TRANSFER_MAX_BYTES + 1u;
            want = LNV_ERR_LIMIT_EXCEEDED;
            break;
        case 1: in.type = "image/png"; break;
        case 2: in.position.x = NAN; break;
        case 3: in.data = NULL; break;
        case 4: in.type = NULL; break;
        case 5:
            in.type = "text/uri-list";
            in.files = null_type;
            in.file_count = 1u;
            break;
        default:
            viewport = 99u;
            want = LNV_ERR_NOT_FOUND;
            break;
        }
        LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, viewport, &in, &reply), want);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
        DR_EXPECT(&s.f, "leave(box)");
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, "");
        dr_close(&s.f);
    }
}

static void test_foreign_errors(void)
{
    static const char *const null_type[] = { NULL };
    DrScene s;
    LnvDropInput in;
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    /* KI-1223: out must be reset to NONE even when ui or in is NULL. */
    reply.action = LNV_DRAG_ACTION_MOVE;
    reply.type = 7u;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(NULL, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(reply.action == LNV_DRAG_ACTION_NONE && reply.type == 0u);
    reply.action = LNV_DRAG_ACTION_COPY;
    reply.type = 5u;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, NULL, &reply), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(reply.action == LNV_DRAG_ACTION_NONE && reply.type == 0u);
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, 99u, &in, &reply), LNV_ERR_NOT_FOUND);
    in.phase = 3u;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_INVALID_ARGUMENT);
    in = dr_foreign(LNV_DROP_PHASE_OVER, NAN, 20.0f);
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_INVALID_ARGUMENT);
    in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    in.types = null_type;
    in.type_count = 1u;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_INVALID_ARGUMENT);
    in = dr_foreign(LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
    in.type = "image/png";
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_INVALID_ARGUMENT);
    in.type = "text/plain";
    in.data = (const uint8_t *)"";
    in.data_size = LNV_TRANSFER_MAX_BYTES + 1u;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_LIMIT_EXCEEDED);
    in = dr_foreign(LNV_DROP_PHASE_DROP, 110.0f, 20.0f); /* what is it? */
    in.type = NULL;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_INVALID_ARGUMENT);
    in.result = LNV_ERR_IO; /* it could not be read, so nothing is missing */
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    in = dr_foreign(LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
    in.type = "text/uri-list";
    in.files = null_type;
    in.file_count = 1u;
    LNV_CHECK_EQ_INT(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply), LNV_ERR_INVALID_ARGUMENT);
    s.f.len = 0u;
    /* Not in a handler. */
    s.card->hook = dr_input_hook;
    s.card->hook_in = LNV_UI_EVENT_DRAG_PREPARE;
    dr_lift(&s);
    /* And there is only one drag at a time: this one goes on as if nothing had been. */
    in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    dr_close(&s.f);
}

/* ==== Preview ================================================================================= */

static void test_picture(void)
{
    DrScene s;
    LnvVec2 size, hotspot;
    LnvNode own;
    LnvUi *ui;
    if (!dr_scene(&s)) return;
    ui = s.f.ui;
    LNV_CHECK_EQ_INT(lnv_ui_draw_drag_image(ui, NULL, &size, &hotspot), LNV_ERR_NOT_FOUND);
    dr_lift(&s);
    LNV_CHECK_OK(lnv_ui_draw_drag_image(ui, NULL, &size, &hotspot));
    LNV_CHECK(size.x == 40.0f && size.y == 20.0f && hotspot.x == 10.0f && hotspot.y == 10.0f);
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    /* The number of things makes it a little larger. */
    s.card->desc.count = 12u;
    dr_lift(&s);
    LNV_CHECK_OK(lnv_ui_draw_drag_image(ui, NULL, &size, &hotspot));
    LNV_CHECK(size.x == 46.0f && size.y == 26.0f && hotspot.x == 10.0f && hotspot.y == 16.0f);
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    s.card->desc.count = 0u;
    /* A node of its own that is not in the tree gets its styles and its size for it, and scaled down if it is large. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &own));
    LNV_CHECK_OK(lnv_node_set_length(ui, own, LNV_PROP_WIDTH, lnv_length_dp(512.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, own, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    s.card->desc.preview = own;
    s.card->desc.hotspot = lnv_vec2(256.0f, 50.0f);
    dr_lift(&s);
    LNV_CHECK_OK(lnv_ui_draw_drag_image(ui, NULL, &size, &hotspot));
    LNV_CHECK_NEAR(size.x, 256.0f, 0.01f);
    LNV_CHECK_NEAR(size.y, 50.0f, 0.01f);
    LNV_CHECK_NEAR(hotspot.x, 128.0f, 0.01f);
    LNV_CHECK_NEAR(hotspot.y, 25.0f, 0.01f);
    /* With the number it is not larger, and the pointer always holds a point of the preview. */
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    s.card->desc.count = 2u;
    s.card->desc.hotspot = lnv_vec2(1000.0f, -5.0f);
    dr_lift(&s);
    LNV_CHECK_OK(lnv_ui_draw_drag_image(ui, NULL, &size, &hotspot));
    LNV_CHECK_NEAR(size.x, 256.0f, 0.01f);
    LNV_CHECK_NEAR(size.y, 100.0f * 250.0f / 512.0f + 6.0f, 0.01f);
    LNV_CHECK_NEAR(hotspot.x, 250.0f, 0.01f);
    LNV_CHECK_NEAR(hotspot.y, 6.0f, 0.01f);
    s.card->desc.count = 0u;
    dr_up(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "finish(card none)");
    dr_lift(&s);
    LNV_CHECK_OK(lnv_node_set_length(ui, own, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    dr_step(&s.f, 16);
    LNV_CHECK_OK(lnv_ui_draw_drag_image(ui, NULL, &size, NULL));
    LNV_CHECK_NEAR(size.x, 50.0f, 0.01f);
    /* A percentage is of the 1024 that a preview may have, once. */
    LNV_CHECK_OK(lnv_node_set_length(ui, own, LNV_PROP_WIDTH, lnv_length(12.5f, LNV_UNIT_PERCENT)));
    dr_step(&s.f, 16);
    LNV_CHECK_OK(lnv_ui_draw_drag_image(ui, NULL, &size, NULL));
    LNV_CHECK_NEAR(size.x, 128.0f, 0.01f);
    lnv_node_destroy(ui, own); /* then there is none, and the drag goes on */
    LNV_CHECK_EQ_INT(lnv_ui_draw_drag_image(ui, NULL, &size, NULL), LNV_ERR_NOT_FOUND);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    dr_close(&s.f);
}

/* The insertion line lies on the edge between two rows, and never half outside of the control. */
static void test_line(void)
{
    LnvVec2 size = lnv_vec2(100.0f, 60.0f);
    LnvRect r = lnv_uidrag_line_(lnv_rect(4.0f, 20.0f, 92.0f, 0.0f), size, 2.0f, 1.0f);
    LNV_CHECK(r.x == 4.0f && r.y == 19.0f && r.w == 92.0f && r.h == 2.0f);
    LNV_CHECK_NEAR(lnv_uidrag_line_(lnv_rect(4.0f, 0.0f, 92.0f, 0.0f), size, 2.0f, 1.0f).y, 0.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_uidrag_line_(lnv_rect(4.0f, 60.0f, 92.0f, 0.0f), size, 2.0f, 1.0f).y, 58.0f, 0.0f);
    r = lnv_uidrag_line_(lnv_rect(100.0f, 5.0f, 0.0f, 50.0f), size, 3.0f, 1.0f); /* between columns or tabs */
    LNV_CHECK(r.x == 97.0f && r.y == 5.0f && r.w == 3.0f && r.h == 50.0f);
    LNV_CHECK_NEAR(lnv_uidrag_line_(lnv_rect(0.0f, 20.3f, 9.0f, 0.0f), size, 2.0f, 1.5f).y * 1.5f, 29.0f, 0.001f);
}

static float dr_opacity(DrNode *n)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(n->f->ui, n->node, LNV_PROP_OPACITY, &v));
    return v.u.f;
}

/* A theme can give both states a look. */
static void test_styles(void)
{
    DrScene s;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvStyleRule rules[2];
    LnvStyleSetter half, quarter;
    LnvTheme *theme = NULL;
    if (!dr_scene(&s)) return;
    memset(rules, 0, sizeof(rules));
    memset(&half, 0, sizeof(half));
    memset(&quarter, 0, sizeof(quarter));
    half.property = quarter.property = "opacity";
    half.value.type = quarter.value.type = LNV_VALUE_FLOAT;
    half.value.u.f = 0.5f;
    quarter.value.u.f = 0.25f;
    rules[0].widget = rules[1].widget = "Panel";
    rules[0].states = LNV_STATE_DROP_TARGET;
    rules[0].setters = &half;
    rules[1].states = LNV_STATE_DRAGGED;
    rules[1].setters = &quarter;
    rules[0].setter_count = rules[1].setter_count = 1u;
    td.rules = rules;
    td.rule_count = 2u;
    LNV_REQUIRE(lnv_theme_create(s.f.ctx, &td, &theme) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(s.f.ui, theme));
    lnv_theme_release(theme);
    dr_step(&s.f, 16);
    dr_lift(&s);
    LNV_CHECK_NEAR(dr_opacity(s.card), 0.25f, 1e-6f);
    LNV_CHECK_NEAR(dr_opacity(s.box), 1.0f, 1e-6f);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_step(&s.f, 16);
    LNV_CHECK_NEAR(dr_opacity(s.box), 0.5f, 1e-6f);
    dr_up(&s.f, 110.0f, 20.0f);
    dr_step(&s.f, 16);
    LNV_CHECK_NEAR(dr_opacity(s.card), 1.0f, 1e-6f);
    LNV_CHECK_NEAR(dr_opacity(s.box), 1.0f, 1e-6f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    dr_close(&s.f);
}

static void test_no_preview(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    s.card->desc.flags = LNV_UI_DRAG_NO_PREVIEW;
    dr_lift(&s);
    LNV_CHECK_EQ_INT(lnv_ui_draw_drag_image(s.f.ui, NULL, NULL, NULL), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_NOT_ALLOWED);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK_EQ_INT(s.f.cursor, LNV_CURSOR_DEFAULT);
    dr_close(&s.f);
}

/* ==== Cost ==================================================================================== */

static void test_no_allocations(void)
{
    DrScene s;
    DrNode *rows;
    LnvNode view;
    uint64_t before;
    int i;
    if (!dr_scene(&s)) return;
    rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
    view = dr_scroll_view(&s.f, s.board, lnv_rect(320.0f, 50.0f, 60.0f, 200.0f), 100000.0f);
    dr_types(rows, "app/card");
    s.card->desc.count = 3u;
    dr_step(&s.f, 16);
    s.f.quiet = true;
    dr_down(&s.f, 20.0f, 20.0f);
    before = 0u;
    for (i = 0; i < 400; ++i) {
        if (i == 200) before = dr_allocs(&s.f);
        switch (i % 4) {
        case 0: dr_move(&s.f, 110.0f + (float)(i % 7), 20.0f); break;
        case 1: dr_move(&s.f, 210.0f, 101.0f + (float)(i % 90)); break;
        case 2: dr_move(&s.f, 350.0f, 246.0f); break;
        default: dr_step(&s.f, 16); break;
        }
    }
    LNV_CHECK_OK(s.card->started);
    LNV_CHECK(dr_offset(&s.f, view) > 100.0f);
    LNV_CHECK_EQ_U64(dr_allocs(&s.f) - before, 0u);
    dr_close(&s.f);
}

/* ==== What is easily lost ===================================================================== */

/* Out of the window and back through the system onto the source itself: it keeps what it has. */
static void test_back_on_its_source(void)
{
    DrScene s;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    LnvDragOutEventData end;
    if (!dr_scene_with(&s, &host)) return;
    dr_types(s.card, "app/card");
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    (void)dr_over(&s.f, &h, LNV_DROP_PHASE_OVER, 20.0f, 20.0f);
    (void)dr_over(&s.f, &h, LNV_DROP_PHASE_DROP, 20.0f, 20.0f);
    end = dr_ended(&h, LNV_DRAG_ACTION_MOVE, true);
    LNV_CHECK_OK(lnv_ui_drag_out_finished(s.f.ui, &end));
    DR_EXPECT(&s.f, "over(card new move app/card) drop(card move app/card -) finish(card move)");
    dr_host_release(&h);
    dr_close(&s.f);
}

static void dr_all_actions(DrNode *n)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLAGS;
    v.u.bits = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK;
    LNV_CHECK_OK(lnv_node_set(n->f->ui, n->node, LNV_PROP_DROP_ACTIONS, &v));
}

/* Which action a drag of another program is proposed with. */
static void test_foreign_actions(void)
{
    static const struct {
        LnvDragAction allowed, proposed;
        LnvKeyMods mods;
        LnvDragAction want;
    } k[] = {
        /* Without a word of the system it is copied: the original belongs to somebody else. */
        { LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE, LNV_DRAG_ACTION_NONE, 0u, LNV_DRAG_ACTION_COPY },
        { LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK, LNV_DRAG_ACTION_NONE, 0u, LNV_DRAG_ACTION_MOVE },
        { LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE, LNV_DRAG_ACTION_MOVE, 0u, LNV_DRAG_ACTION_MOVE },
        { LNV_DRAG_ACTION_LINK, LNV_DRAG_ACTION_MOVE, 0u, LNV_DRAG_ACTION_LINK },
    };
    size_t i;
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        DrScene s;
        LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        LnvDropReply reply;
        if (!dr_scene(&s)) return;
        dr_all_actions(s.box);
        dr_types(s.box, "text/plain");
        in.allowed = k[i].allowed;
        in.proposed = k[i].proposed;
        in.mods = k[i].mods;
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_U64(reply.action, k[i].want);
        dr_close(&s.f);
    }
}

static void dr_wrong_answers_hook(DrNode *self, LnvUiEvent *ev)
{
    LnvUi *ui = self->f->ui;
    if (ev->type == LNV_UI_EVENT_DROP) {
        LNV_CHECK_EQ_INT(lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_LINK, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_COPY, "text/html"), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_COPY, NULL));
    }
}

/* An answer in onDrop counts only if the source allows it. */
static void test_answers_in_drop(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_all_actions(s.box);
    s.box->hook = dr_wrong_answers_hook;
    s.box->hook_in = LNV_UI_EVENT_DROP;
    dr_lift(&s);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card copy)");
    dr_close(&s.f);
}

static uint32_t g_dr_skipped;

static void dr_skipped_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    g_dr_skipped = ((const LnvDropEventArgs *)ev->args)->skipped;
}

/* The content is here: the target cannot ask for another one while it is dropped, and hears what is missing. */
static void test_foreign_content_is_here(void)
{
#if defined(_WIN32)
    static const char *const files[] = { "C:\\a" };
#else
    static const char *const files[] = { "/a" };
#endif
    DrScene s;
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    dr_types(s.box, "text/*");
    s.box->answers = true;
    s.box->answer = LNV_DRAG_ACTION_COPY;
    s.box->answer_type = "text/plain";
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.type, 2u);
    s.box->answer_type = "text/html";
    in = dr_foreign(LNV_DROP_PHASE_DROP, 120.0f, 20.0f);
    in.type = "text/plain";
    in.data = (const uint8_t *)"abc";
    in.data_size = 3u;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_INT(s.box->answered, LNV_ERR_INVALID_ARGUMENT);
    DR_EXPECT(&s.f, "over(box new copy text/html) over(box copy text/plain) drop(box copy text/plain 'abc')");
    s.box->answers = false;
    s.box->hook = dr_skipped_hook;
    s.box->hook_in = LNV_UI_EVENT_DROP;
    in.type = "text/uri-list";
    in.files = files;
    in.file_count = 1u;
    in.skipped = 3u;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(g_dr_skipped, 3u);
    dr_close(&s.f);
}

static LnvDragAction g_dr_says;

static void dr_says_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_ui_drop_accept(self->f->ui, g_dr_says, NULL));
}

/* Files of which some have not arrived are not moved: the source would delete what nobody has. Unless the target says so. */
static void test_skipped_files_are_kept(void)
{
#if defined(_WIN32)
    static const char *const files[] = { "C:\\a" };
#else
    static const char *const files[] = { "/a" };
#endif
    uint32_t k;
    for (k = 0u; k < 5u; ++k) {     /* nothing is missing; the target says nothing; it says MOVE; there is no COPY; it says NONE */
        static const LnvDragAction told[] = { LNV_DRAG_ACTION_MOVE, LNV_DRAG_ACTION_COPY, LNV_DRAG_ACTION_MOVE, LNV_DRAG_ACTION_NONE,
                                              LNV_DRAG_ACTION_NONE };
        DrScene s;
        LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        LnvDropReply reply;
        if (!dr_scene(&s)) return;
        dr_types(s.box, "text/uri-list");
        in.allowed = k == 3u ? (uint32_t)LNV_DRAG_ACTION_MOVE : (uint32_t)(LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_COPY);
        in.proposed = LNV_DRAG_ACTION_MOVE;
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_MOVE);
        if (k == 2u || k == 4u) {
            g_dr_says = k == 2u ? LNV_DRAG_ACTION_MOVE : LNV_DRAG_ACTION_NONE;
            s.box->hook = dr_says_hook;
            s.box->hook_in = LNV_UI_EVENT_DROP;
        }
        in.phase = LNV_DROP_PHASE_DROP;
        in.type = "text/uri-list";
        in.files = files;
        in.file_count = 1u;
        in.skipped = k == 0u ? 0u : 1u;
        LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        if (reply.action != told[k]) lnv_test_failf(__FILE__, __LINE__, "%u: the source hears %d", (unsigned)k, (int)reply.action);
        dr_close(&s.f);
    }
}

/* Nothing of a drag is left for the next one. */
static void test_nothing_is_left(void)
{
    DrScene s;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    LnvNode view;
    LnvValue v;
    float at;
    if (!dr_scene_with(&s, &host)) return;
    view = dr_scroll_view(&s.f, s.board, lnv_rect(200.0f, 50.0f, 100.0f, 200.0f), 2000.0f);
    dr_types(s.box, "text/plain");
    dr_step(&s.f, 16);
    /* What the system has proposed, and the type of what it has brought. */
    in.allowed = 7u;
    in.proposed = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = "text/plain"; /* the third one on offer; the drag that follows has only one */
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    DR_EXPECT(&s.f, "over(box new copy text/plain) drop(box copy text/plain -)");
    s.card->desc.local_type = NULL;
    s.card->desc.text = "words";
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    dr_up(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move text/plain) drop(box move text/plain 'words') finish(card move remove)");
    /* When it has scrolled for the last time. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, 500.0f);
    LNV_CHECK_OK(lnv_node_set(s.f.ui, view, LNV_PROP_SCROLL_OFFSET, &v));
    dr_lift(&s);
    dr_move(&s.f, 250.0f, 248.0f);
    dr_run(&s.f, 100);
    dr_up(&s.f, 250.0f, 248.0f);
    at = dr_offset(&s.f, view);
    LNV_CHECK(at > 500.0f);
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 250.0f, 248.0f);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), at, 0.0f);
    dr_up(&s.f, 250.0f, 248.0f);
    s.f.len = 0u;
    /* That the host could not take it. */
    h.result = LNV_ERR_UNSUPPORTED;
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 1u);
    dr_up(&s.f, 500.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card none outside)");
    h.result = LNV_OK;
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    LNV_CHECK_EQ_U64(h.started, 2u);
    LNV_CHECK(h.has_offer);
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    dr_host_release(&h);
    dr_close(&s.f);
}

static LnvKeyMods g_dr_mods;
static LnvDragAction g_dr_allowed;
static LnvVec2 g_dr_finish_at;
static LnvResult g_dr_finish_result;

static void dr_args_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    if (ev->type == LNV_UI_EVENT_DRAG_OVER) {
        g_dr_mods = ((const LnvDragOverEventArgs *)ev->args)->mods;
        g_dr_allowed = ((const LnvDragOverEventArgs *)ev->args)->allowed;
    }
    if (ev->type == LNV_UI_EVENT_DROP) g_dr_mods = ((const LnvDropEventArgs *)ev->args)->mods;
    if (ev->type == LNV_UI_EVENT_DRAG_FINISH) {
        g_dr_finish_at = ((const LnvDragFinishEventArgs *)ev->args)->position;
        g_dr_finish_result = ((const LnvDragFinishEventArgs *)ev->args)->result;
    }
}

/* A target is asked again when the keys or what is allowed change, also if it is proposed the same. */
static void test_arguments(void)
{
    DrScene s;
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    s.box->hook = dr_args_hook;
    s.box->hook_in = LNV_UI_EVENT_DRAG_OVER;
    dr_lift(&s);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(g_dr_mods, 0u);
    dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT), LNV_MOD_SHIFT, false);
    DR_EXPECT(&s.f, "over(box new move app/card) over(box move app/card)");
    LNV_CHECK_EQ_U64(g_dr_mods, LNV_MOD_SHIFT);
    s.box->hook_in = LNV_UI_EVENT_DROP;
    g_dr_mods = 0u;
    dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, 110.0f, 20.0f, LNV_MOD_SHIFT);
    dr_step(&s.f, 16);
    DR_EXPECT(&s.f, "drop(box move app/card -) finish(card move remove)");
    LNV_CHECK_EQ_U64(g_dr_mods, LNV_MOD_SHIFT);
    dr_types(s.box, "text/plain");
    s.box->hook_in = LNV_UI_EVENT_DRAG_OVER;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(g_dr_allowed, LNV_DRAG_ACTION_COPY);
    in.allowed |= LNV_DRAG_ACTION_MOVE;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(g_dr_allowed, LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE);
    DR_EXPECT(&s.f, "over(box new copy text/plain) over(box copy text/plain)");
    dr_close(&s.f);
}

/* Where and how it ended: outside of the windows nobody knows the place. */
static void test_end_arguments(void)
{
    int way;
    for (way = 0; way < 3; ++way) {
        DrScene s;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvDragOutEventData end;
        if (!dr_scene_with(&s, &host)) return;
        s.card->hook = dr_args_hook;
        s.card->hook_in = LNV_UI_EVENT_DRAG_FINISH;
        dr_lift(&s);
        if (way != 0) dr_move(&s.f, 500.0f, 20.0f);
        if (way < 2) {
            LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
            LNV_CHECK_EQ_INT(g_dr_finish_result, LNV_OK);
        } else {
            end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
            end.result = LNV_ERR_IO;
            LNV_CHECK_OK(lnv_ui_drag_out_finished(s.f.ui, &end));
            LNV_CHECK_EQ_INT(g_dr_finish_result, LNV_ERR_IO);
        }
        if (way == 0) {
            LNV_CHECK(g_dr_finish_at.x == 60.0f && g_dr_finish_at.y == 100.0f);
        } else {
            LNV_CHECK(isnan(g_dr_finish_at.x) && isnan(g_dr_finish_at.y));
        }
        dr_host_release(&h);
        dr_close(&s.f);
    }
}

/* ==== Several windows, pointers and threads =================================================== */

/* A second window of the same UI with a target "there" in it, 200 x 150. */
static DrNode *dr_tool(DrScene *s, LnvViewportId *out)
{
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    DrNode *tool = dr_node(&s->f, s->board, LNV_WIDGET_ABSOLUTE, "tool", lnv_rect(200.0f, 100.0f, 200.0f, 150.0f));
    DrNode *there = dr_node(&s->f, tool->node, LNV_WIDGET_PANEL, "there", lnv_rect(100.0f, 10.0f, 80.0f, 60.0f));
    dr_types(there, "app/card, text/plain");
    m.width = 200.0f;
    m.height = 150.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(s->f.ui, tool->node, "Tool", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, out));
    dr_step(&s->f, 16);
    return there;
}

static void dr_focus_lost_in(DrUi *f, LnvViewportId viewport)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
    ev.timestamp_ns = f->now;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(f->ui, viewport, &ev));
    dr_step(f, 16);
}

/* What happens in another window has nothing to do with the pointer that drags here, whatever its number. */
static void test_other_window(void)
{
    DrScene s;
    DrNode *there;
    LnvViewportId tool = LNV_VIEWPORT_MAIN;
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    there = dr_tool(&s, &tool);
    dr_lift(&s);
    s.f.viewport = tool;
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK((dr_states(there) & LNV_STATE_HOVER) != 0u);
    dr_focus_lost_in(&s.f, tool);
    DR_EXPECT(&s.f, "");
    s.f.viewport = LNV_VIEWPORT_MAIN;
    dr_move(&s.f, 110.0f, 20.0f);
    DR_EXPECT(&s.f, "over(box new move app/card)");
    /* Cancelled with the button down: the rest of the press goes to nobody, but only of that one. */
    dr_focus_lost_in(&s.f, LNV_VIEWPORT_MAIN);
    DR_EXPECT(&s.f, "leave(box) finish(card none cancelled)");
    s.f.viewport = tool;
    dr_move(&s.f, 10.0f, 100.0f);
    LNV_CHECK((dr_states(there) & LNV_STATE_HOVER) == 0u);
    dr_move(&s.f, 110.0f, 20.0f);
    LNV_CHECK((dr_states(there) & LNV_STATE_HOVER) != 0u);
    s.f.viewport = LNV_VIEWPORT_MAIN;
    dr_up(&s.f, 60.0f, 100.0f);
    /* A drag of the system goes from one window to the other: first it leaves the target here. */
    dr_types(s.box, "text/plain");
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, tool, &in, &reply));
    in.position = lnv_vec2(10.0f, 100.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, tool, &in, &reply));
    DR_EXPECT(&s.f, "over(box new copy text/plain) leave(box) over(there new copy text/plain) leave(there)");
    dr_close(&s.f);
}

/* Started without a question, a drag takes the pointer that has pressed the source, and of several the last one. */
static void test_which_pointer(void)
{
    int way;
    for (way = 0; way < 3; ++way) {
        DrScene s;
        uint64_t want = way == 0 ? 2u : 1u, other = 3u - want;
        if (!dr_scene(&s)) return;
        s.card->starts = false;
        dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_PEN, 1u, LNV_BUTTON_LEFT, 20.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        /* 1: the later one is somewhere else; 2: the earlier one is */
        dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_PEN, 2u, LNV_BUTTON_LEFT, way == 1 ? 300.0f : 22.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        if (way == 2) {
            dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_PEN, 2u, LNV_BUTTON_LEFT, 22.0f, 20.0f, 0u);
            dr_step(&s.f, 16);
        }
        LNV_CHECK_OK(lnv_ui_start_drag(s.f.ui, s.card->node, &s.card->desc));
        dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, other, LNV_BUTTON_NONE, 115.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        s.f.len = 0u; /* the other one has its own gesture */
        dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, want, LNV_BUTTON_NONE, 110.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, "over(box new move app/card)");
        dr_close(&s.f);
    }
}

static void dr_external_only_hook(DrNode *self, LnvUiEvent *ev)
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    LNV_UNUSED(self);
    LNV_CHECK(a->external && a->local == NULL && a->local_type == NULL && a->items->ui == NULL);
}

/* A UI of another thread gets the content as one of another program would: nothing of the source is touched there. */
static void dr_other_thread(void *user)
{
    const DrHost *h = (const DrHost *)user;
    DrScene b;
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    if (!dr_scene(&b)) return;
    dr_types(b.box, "app/card, text/plain");
    b.box->hook = dr_external_only_hook;
    b.box->hook_in = LNV_UI_EVENT_DROP;
    in.position = lnv_vec2(110.0f, 20.0f);
    in.allowed = h->allowed;
    in.types = h->offer.types;
    in.type_count = h->offer.type_count;
    in.session = h->session;
    LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = "text/plain";
    in.data = (const uint8_t *)"words";
    in.data_size = 5u;
    LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    DR_EXPECT(&b.f, "over(box new copy text/plain) drop(box copy text/plain 'words')");
    dr_close(&b.f);
}

static void test_ui_of_another_thread(void)
{
    DrScene a;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    LnvDragOutEventData end;
    LnvThread *thread = NULL;
    if (!dr_scene_with(&a, &host)) return;
    a.card->desc.text = "words";
    dr_lift(&a);
    dr_move(&a.f, 500.0f, 20.0f);
    LNV_CHECK_OK(lnv_thread_create(NULL, dr_other_thread, &h, "drop", &thread));
    lnv_thread_join(thread);
    end = dr_ended(&h, LNV_DRAG_ACTION_COPY, true);
    LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
    DR_EXPECT(&a.f, "finish(card copy external)");
    dr_host_release(&h);
    dr_close(&a.f);
}

/* ==== The host, and the edges of the window =================================================== */

static void test_host_details(void)
{
    static const char *const two[] = { "text/html", "app/data" };
    DrScene s, b;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    DrOffer o;
    LnvDataOffer offer;
    LnvDropReply reply;
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    if (!dr_scene_with(&s, &host) || !dr_scene(&b)) return;
    /* A finger that rests may still be lifted: there is no picture before it moves. */
    dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 1u, 20.0f, 20.0f);
    dr_step(&s.f, 16);
    dr_step(&s.f, 600);
    dr_step(&s.f, 16);
    LNV_CHECK_OK(s.card->started);
    LNV_CHECK_EQ_U64(h.prepared, 0u);
    dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 1u, 60.0f, 100.0f);
    dr_step(&s.f, 16);
    LNV_CHECK_EQ_U64(h.prepared, 1u);
    dr_touch(&s.f, LNV_EVENT_POINTER_UP, 1u, 60.0f, 100.0f);
    dr_step(&s.f, 16);
    s.f.len = 0u;
    /* The window ends before its width and its height. */
    dr_lift(&s);
    dr_move(&s.f, 399.5f, 299.5f);
    LNV_CHECK_EQ_U64(h.started, 0u);
    dr_move(&s.f, 400.0f, 100.0f);
    LNV_CHECK_EQ_U64(h.started, 1u);
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    dr_host_release(&h);
    dr_up(&s.f, 60.0f, 100.0f);
    s.f.len = 0u;
    dr_lift(&s);
    dr_move(&s.f, 100.0f, 300.0f);
    LNV_CHECK_EQ_U64(h.started, 2u);
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    dr_host_release(&h);
    dr_up(&s.f, 60.0f, 100.0f);
    s.f.len = 0u;
    /* The reply names a type by its place in the list of the system. */
    offer = dr_offer(&o, two, 2u, &s);
    s.card->desc.offer = &offer;
    dr_types(b.box, "app/data");
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    reply = dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LNV_CHECK_EQ_U64(reply.type, 1u);
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    dr_host_release(&h);
    b.f.len = 0u;
    /* Dropped where nobody wants it, whoever has been asked hears at once that it is over. */
    dr_types(b.box, "text/plain");
    b.box->answers = true;
    b.box->answer = LNV_DRAG_ACTION_NONE;
    LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = "text/plain";
    LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    DR_EXPECT(&b.f, "over(box new copy text/plain) leave(box)");
    /* So it is when the UI goes. */
    in.phase = LNV_DROP_PHASE_OVER;
    LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    lnv_ui_destroy(b.f.ui);
    b.f.ui = NULL;
    DR_EXPECT(&b.f, "over(box new copy text/plain) leave(box)");
    dr_close(&s.f);
    dr_close(&b.f);
}

/* While the own drag is with the system, one of another program can come over the UI. The end of the one is not that of
 * the other. */
static void test_own_and_foreign(void)
{
    DrScene s;
    DrHost h;
    LnvUiDragHost host = dr_host(&h);
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    if (!dr_scene_with(&s, &host)) return;
    dr_types(s.box, "text/plain");
    dr_lift(&s);
    dr_move(&s.f, 500.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    DR_EXPECT(&s.f, "over(box new copy text/plain) finish(card none cancelled)");
    in.phase = LNV_DROP_PHASE_LEAVE;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    DR_EXPECT(&s.f, "leave(box)");
    dr_host_release(&h);
    dr_close(&s.f);
}

/* ==== Handlers that begin something else ====================================================== */

/* Who has refused hears that the drag is gone before the drop, and can start another one then: nothing is dropped. */
static void test_drag_starts_before_the_drop(void)
{
    DrScene s;
    DrNode *in_box;
    LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    in_box = dr_node(&s.f, s.box->node, LNV_WIDGET_PANEL, "inner", lnv_rect(0.0f, 0.0f, 40.0f, 30.0f));
    dr_types(in_box, "text/plain");
    dr_types(s.box, "text/plain, app/card");
    in_box->answers = true;
    in_box->answer = LNV_DRAG_ACTION_NONE;
    in_box->hook = dr_start_hook;
    in_box->hook_in = LNV_UI_EVENT_DRAG_LEAVE;
    dr_step(&s.f, 16);
    dr_down(&s.f, 20.0f, 20.0f);
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
    g_dr_starter = s.card;
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = "text/plain";
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_OK(s.card->started);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    DR_EXPECT(&s.f, "over(inner new copy text/plain) over(box new copy text/plain) leave(inner) leave(box)");
    dr_move(&s.f, 170.0f, 60.0f);
    dr_up(&s.f, 170.0f, 60.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    dr_close(&s.f);
}

static void dr_give_to_box_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_capture_pointer(self->f->ui, self->f->nodes[1].node, 0u));
}

/* A handler of onDragPrepare can give the pointer to another control: that one gets the gesture. */
static void test_prepare_gives_the_pointer_away(void)
{
    DrScene s;
    if (!dr_scene(&s)) return;
    dr_listen(s.card, LNV_UI_EVENT_DRAG_START);
    dr_listen(s.box, LNV_UI_EVENT_DRAG_START);
    s.card->starts = false;
    s.card->hook = dr_give_to_box_hook;
    s.card->hook_in = LNV_UI_EVENT_DRAG_PREPARE;
    dr_down(&s.f, 20.0f, 20.0f);
    dr_move(&s.f, 60.0f, 100.0f);
    DR_EXPECT(&s.f, "prepare(card) start(box)");
    dr_close(&s.f);
}

static void dr_prepare_items_hook(DrNode *self, LnvUiEvent *ev)
{
    const LnvDragItems *items = ((const LnvDragPrepareEventArgs *)ev->args)->items;
    LNV_CHECK(items->ui == self->f->ui && items->count == 2u && items->ranges != NULL && items->ranges[0].first == 1u);
    self->answered = LNV_OK;
}

/* Whoever is asked hears which rows a list around the pressed control would drag. */
static void test_prepare_in_a_row(void)
{
    DrScene s;
    DrNode *rows, *in_row;
    if (!dr_scene(&s)) return;
    rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
    in_row = dr_node(&s.f, rows->node, LNV_WIDGET_PANEL, "in", lnv_rect(0.0f, 20.0f, 50.0f, 20.0f));
    rows->hook = in_row->hook = dr_prepare_items_hook;
    rows->hook_in = in_row->hook_in = LNV_UI_EVENT_DRAG_PREPARE;
    dr_step(&s.f, 16);
    g_dr_dragged_rows = 2u;
    dr_down(&s.f, 210.0f, 130.0f);
    dr_move(&s.f, 260.0f, 130.0f);
    g_dr_dragged_rows = 0u;
    LNV_CHECK_OK(rows->answered);
    LNV_CHECK_OK(in_row->answered);
    dr_close(&s.f);
}

/* The list changes below the pointer: what was a target is one of the dragged rows now, and is told so. */
static void test_target_becomes_dragged(void)
{
    DrScene s;
    DrNode *rows, *slot;
    if (!dr_scene(&s)) return;
    rows = dr_rows_node(&s, "rows", lnv_rect(200.0f, 100.0f, 100.0f, 120.0f));
    rows->starts = true;
    rows->desc.local_type = "app/row";
    slot = dr_node(&s.f, rows->node, LNV_WIDGET_PANEL, "slot", lnv_rect(0.0f, 0.0f, 50.0f, 20.0f));
    dr_types(slot, "app/row");
    dr_step(&s.f, 16);
    g_dr_dragged_rows = 1u;
    dr_down(&s.f, 210.0f, 130.0f);
    dr_move(&s.f, 210.0f, 110.0f);
    DR_EXPECT(&s.f, "prepare(rows) over(slot new move app/row)");
    g_dr_dragged_rows = 2u; /* now also the row above */
    dr_move(&s.f, 211.0f, 110.0f);
    DR_EXPECT(&s.f, "leave(slot)");
    LNV_CHECK((dr_states(slot) & LNV_STATE_DROP_TARGET) == 0u);
    g_dr_dragged_rows = 0u;
    dr_close(&s.f);
}

static DrHost *g_dr_over_host;

static void dr_cancel_other_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_ui_cancel_drag(g_dr_over_host->from->ui));
    dr_host_release(g_dr_over_host);
    dr_log(self->f, "through");
}

/* The drag ends in a handler of the other UI that has nothing to do with it. Nobody is told before that is through, and
 * nothing is kept after the next frame, which it asks for. */
static void test_source_ends_in_another_handler(void)
{
    int over;
    for (over = 0; over < 2; ++over) {
        DrScene a, b;
        DrHost h;
        DrOffer o;
        LnvUiDragHost host = dr_host(&h);
        LnvDataOffer offer;
        LnvClickEventArgs click;
        int64_t deadline = INT64_MAX;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        offer = dr_offer(&o, g_dr_html, 1u, &a);
        a.card->desc.offer = &offer;
        dr_listen(b.card, LNV_UI_EVENT_CLICK);
        b.card->hook = dr_cancel_other_hook;
        b.card->hook_in = LNV_UI_EVENT_CLICK;
        h.from = &a.f;
        g_dr_over_host = &h;
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, over != 0 ? 110.0f : 60.0f, over != 0 ? 20.0f : 100.0f);
        dr_step(&b.f, 16);
        b.f.len = 0u;
        LNV_CHECK(!lnv_ui_needs_frame(b.f.ui, &deadline));
        memset(&click, 0, sizeof(click));
        (void)lnv_uiev_dispatch_internal_(b.f.ui, b.card->node, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE, b.f.now, true,
                                          lnv_vec2(20.0f, 20.0f), NULL, &click);
        DR_EXPECT(&b.f, "click(card) through");
        LNV_CHECK_EQ_U64(o.released, 0u);
        LNV_CHECK(lnv_ui_needs_frame(b.f.ui, &deadline));
        dr_step(&b.f, 16);
        DR_EXPECT(&b.f, over != 0 ? "leave(box)" : "");
        LNV_CHECK_EQ_U64(o.released, 1u);
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

/* ==== Scrolling, in detail ==================================================================== */

static void test_edge_scroll_details(void)
{
    DrScene s;
    LnvNode view;
    LnvValue v;
    float at;
    if (!dr_scene(&s)) return;
    view = dr_scroll_view(&s.f, s.board, lnv_rect(200.0f, 50.0f, 100.0f, 200.0f), 2000.0f);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness.top = 40.0f;
    LNV_CHECK_OK(lnv_node_set(s.f.ui, view, LNV_PROP_CONTENT_INSETS, &v));
    dr_step(&s.f, 16);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, 500.0f);
    LNV_CHECK_OK(lnv_node_set(s.f.ui, view, LNV_PROP_SCROLL_OFFSET, &v));
    dr_lift(&s);
    at = dr_offset(&s.f, view);
    /* Three quarters of a pixel in 10 ms. When it turns round, that has not been moved and is not owed. */
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 250.0f, 232.0f, 0u);
    dr_step(&s.f, 10);
    dr_step(&s.f, 10);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), at, 0.0f);
    /* The edge is where the content begins, below a bar that covers the first 40 DIP. */
    dr_pointer(&s.f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_NONE, 250.0f, 108.0f, 0u);
    dr_step(&s.f, 10);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), at, 0.0f);
    dr_step(&s.f, 10);
    LNV_CHECK_NEAR(dr_offset(&s.f, view), at - 1.0f, 0.0f);
    dr_close(&s.f);
}

/* ==== The source ends, or another drag begins, in the middle of something ===================== */

static void dr_source_is_busy_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(ev);
    LNV_CHECK(g_dr_source_ui->callback_depth > 0u);
    LNV_CHECK_EQ_INT(lnv_ui_update(g_dr_source_ui), LNV_ERR_PRECONDITION);
#if !defined(LNV_DEBUG)
    lnv_ui_destroy(g_dr_source_ui); /* refused as in any handler; a debug build stops here */
#endif
}

/* The other UI is told at once that the drag is over. Its handlers run in the middle of a call into the first UI, which has to be
 * there afterwards. */
static void test_source_ends_over_another_ui(void)
{
    int way;
    for (way = 0; way < 4; ++way) {
        DrScene a, b;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        g_dr_source_ui = a.f.ui;
        b.box->hook = dr_source_is_busy_hook;
        b.box->hook_in = LNV_UI_EVENT_DRAG_LEAVE;
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
        if (way == 0) {
            LNV_CHECK_OK(lnv_ui_cancel_drag(a.f.ui));
        } else if (way == 1) {
            lnv_node_destroy(a.f.ui, a.card->node);
        } else if (way == 2) {
            LnvDragOutEventData end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
            LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
        } else {
            lnv_ui_destroy(a.f.ui);
            a.f.ui = NULL;
        }
        DR_EXPECT(&a.f, "finish(card none cancelled)");
        DR_EXPECT(&b.f, "over(box new move app/card) leave(box)");
        if (a.f.ui != NULL) dr_step(&a.f, 16);
        dr_host_release(&h);
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

static DrHost *g_dr_late_host;
static DrScene *g_dr_late_over;
static LnvDropPhase g_dr_late_phase;

static void dr_late_input_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(ev);
    dr_over_in(g_dr_late_over, g_dr_late_host, LNV_VIEWPORT_MAIN, g_dr_late_phase, 110.0f, 20.0f, LNV_OK);
}

/* onDragFinish frees what `local` points to and then lets the messages of the system through, a dialog for example: nobody is
 * given that content any more. */
static void test_input_while_the_source_is_told(void)
{
    static const LnvDropPhase phases[] = { LNV_DROP_PHASE_OVER, LNV_DROP_PHASE_DROP };
    size_t i;
    for (i = 0u; i < sizeof(phases) / sizeof(phases[0]); ++i) {
        DrScene a, b;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        g_dr_late_host = &h;
        g_dr_late_over = &b;
        g_dr_late_phase = phases[i];
        a.card->hook = dr_late_input_hook;
        a.card->hook_in = LNV_UI_EVENT_DRAG_FINISH;
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        LNV_CHECK_OK(lnv_ui_cancel_drag(a.f.ui));
        DR_EXPECT(&a.f, "finish(card none cancelled)");
        DR_EXPECT(&b.f, "");
        LNV_CHECK(!lnv_uidrag_get_(b.f.ui)->over);
        dr_host_release(&h);
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

static void dr_cancel_and_start_hook(DrNode *self, LnvUiEvent *ev)
{
    if (g_dr_starter == NULL) return;
    LNV_CHECK_OK(lnv_ui_cancel_drag(g_dr_source_ui));
    dr_start_hook(self, ev);
}

/* A drag leaves for another place in the same UI, and is replaced in that onDragLeave by one that the UI starts itself. What
 * comes with the input is over or has to wait; the new one goes on and can be dropped. */
static void test_started_in_the_leave_of_another(void)
{
    int foreign;
    for (foreign = 0; foreign < 2; ++foreign) {
        DrScene a, b;
        DrNode *tool;
        DrHost h;
        LnvUiDragHost host = dr_host(&h);
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        LnvViewportId viewport = LNV_VIEWPORT_MAIN;
        if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
        b.card->starts = false;
        tool = dr_node(&b.f, b.board, LNV_WIDGET_ABSOLUTE, "tool", lnv_rect(200.0f, 100.0f, 200.0f, 150.0f));
        m.width = 200.0f;
        m.height = 150.0f;
        LNV_REQUIRE(lnv_ui_viewport_create_(b.f.ui, tool->node, "Tool", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, &viewport) ==
                    LNV_OK);
        dr_step(&b.f, 16);
        dr_lift(&a);
        dr_move(&a.f, 500.0f, 20.0f);
        dr_down(&b.f, 20.0f, 20.0f); /* another pointer, on the card of the second UI */
        dr_over_in(&b, &h, LNV_VIEWPORT_MAIN, LNV_DROP_PHASE_OVER, 110.0f, 20.0f, LNV_OK);
        g_dr_source_ui = a.f.ui;
        g_dr_starter = b.card;
        b.box->hook = dr_cancel_and_start_hook;
        b.box->hook_in = LNV_UI_EVENT_DRAG_LEAVE;
        b.f.len = 0u;
        if (foreign != 0) {
            LnvDropInput in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
            LnvDropReply reply;
            LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
            LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
        } else {
            dr_over_in(&b, &h, viewport, LNV_DROP_PHASE_OVER, 10.0f, 10.0f, LNV_OK);
        }
        LNV_CHECK_OK(b.card->started);
        DR_EXPECT(&b.f, "leave(box)");
        LNV_CHECK(lnv_uidrag_get_(b.f.ui)->over && !lnv_uidrag_get_(b.f.ui)->system);
        LNV_CHECK_NEAR(lnv_uidrag_get_(b.f.ui)->pos.x, 20.0f, 1e-6f);
        dr_move(&b.f, 112.0f, 25.0f);
        dr_up(&b.f, 112.0f, 25.0f);
        DR_EXPECT(&b.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
        dr_host_release(&h);
        dr_close(&a.f);
        dr_close(&b.f);
    }
}

/* The same in the onDragOver of a drag from another program: the target around that one is not asked for it any more. */
static void test_started_in_the_over_of_another(void)
{
    DrScene s;
    DrNode *in;
    LnvDropInput input = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
    LnvDropReply reply;
    if (!dr_scene(&s)) return;
    s.card->starts = false;
    dr_types(s.box, "app/card, text/plain");
    in = dr_node(&s.f, s.box->node, LNV_WIDGET_PANEL, "in", lnv_rect(0.0f, 0.0f, 40.0f, 40.0f));
    dr_types(in, "text/plain");
    in->answers = true;
    in->answer = LNV_DRAG_ACTION_NONE;
    dr_step(&s.f, 16);
    dr_down(&s.f, 20.0f, 20.0f);
    s.f.len = 0u;
    g_dr_starter = s.card;
    in->hook = dr_start_hook;
    in->hook_in = LNV_UI_EVENT_DRAG_OVER;
    LNV_CHECK_OK(lnv_ui_drop_input(s.f.ui, LNV_VIEWPORT_MAIN, &input, &reply));
    LNV_CHECK_OK(s.card->started);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    DR_EXPECT(&s.f, "over(in new copy text/plain) leave(in)");
    dr_move(&s.f, 170.0f, 60.0f);
    dr_up(&s.f, 170.0f, 60.0f);
    DR_EXPECT(&s.f, "over(box new move app/card) drop(box move app/card -) finish(card move remove)");
    dr_close(&s.f);
}

static uint32_t g_dr_finishes;

static void dr_start_again_hook(DrNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    if (g_dr_finishes++ == 0u) self->started = lnv_ui_start_drag(self->f->ui, self->node, &self->desc);
}

/* The source goes, and begins again in its onDragFinish with a finger that is down elsewhere: that drag ends with it as well. */
static void test_started_again_by_a_source_that_goes(void)
{
    int in_drop;
    for (in_drop = 0; in_drop < 2; ++in_drop) {
        DrScene s;
        DrOffer o;
        LnvDataOffer offer;
        if (!dr_scene(&s)) return;
        offer = dr_offer(&o, g_dr_html, 1u, &s);
        g_dr_finishes = 0u;
        dr_lift(&s);
        dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 300.0f, 200.0f);
        dr_step(&s.f, 16);
        s.card->desc.offer = &offer; /* of the second drag */
        s.card->hook = dr_start_again_hook;
        s.card->hook_in = LNV_UI_EVENT_DRAG_FINISH;
        if (in_drop == 0) {
            lnv_node_destroy(s.f.ui, s.card->node);
        } else {
            g_dr_victim = s.card->node;
            s.box->hook = dr_destroy_hook;
            s.box->hook_in = LNV_UI_EVENT_DROP;
            dr_move(&s.f, 110.0f, 20.0f);
            dr_up(&s.f, 110.0f, 20.0f);
        }
        LNV_CHECK_OK(s.card->started);
        LNV_CHECK_EQ_U64(g_dr_finishes, 2u);
        LNV_CHECK_EQ_U64(o.released, 1u);
        LNV_CHECK(lnv_uidrag_get_(s.f.ui)->own == NULL);
        dr_step(&s.f, 16);
        s.f.len = 0u;
        dr_touch(&s.f, LNV_EVENT_POINTER_MOVE, 7u, 110.0f, 20.0f);
        dr_touch(&s.f, LNV_EVENT_POINTER_UP, 7u, 110.0f, 20.0f);
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, "");
        dr_close(&s.f);
    }
}

/* While a control is being destroyed, others in it hear of that: that the focus goes, or that their popup is closed. A drag that one of
 * them begins there has no source a moment later. */
static LnvNode g_dr_source;
static LnvResult g_dr_started, g_dr_moved;
static void dr_start_source(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    desc.text = "x";
    g_dr_started = lnv_ui_start_drag(ui, g_dr_source, &desc);
    g_dr_moved = lnv_node_append(ui, lnv_ui_root(ui), g_dr_source);
}

static void test_started_in_what_is_destroyed(void)
{
    int how;
    for (how = 0; how < 2; ++how) {
        DrScene s;
        DrNode *in;
        LnvNode around;
        if (!dr_scene(&s)) return;
        LNV_CHECK_OK(lnv_node_create(s.f.ui, LNV_WIDGET_ABSOLUTE, &around));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, around, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(s.f.ui, around, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
        in = dr_node(&s.f, around, LNV_WIDGET_BUTTON, "in", lnv_rect(0.0f, 0.0f, 80.0f, 60.0f));
        in->starts = false;
        if (how == 0) {
            LNV_CHECK_OK(lnv_node_append(s.f.ui, s.board, around));
        } else {
            LnvPopupDesc pd = lnv_popup_desc_default();
            dr_touch(&s.f, LNV_EVENT_POINTER_DOWN, 7u, 300.0f, 200.0f); /* closing it does not take this one away */
            pd.content = around;
            pd.placement = LNV_POPUP_CENTER;
            LNV_CHECK_OK(lnv_ui_open_popup(s.f.ui, &pd));
        }
        dr_step(&s.f, 16);
        if (how == 0) {
            LnvRect at = lnv_node_window_bounds(s.f.ui, in->node);
            dr_down(&s.f, at.x + 10.0f, at.y + 10.0f);
        }
        LNV_CHECK_OK(lnv_node_focus(s.f.ui, in->node, LNV_FOCUS_POINTER));
        dr_step(&s.f, 16);
        s.f.len = 0u;
        g_dr_source = in->node;
        g_dr_started = g_dr_moved = LNV_ERR_NOT_FOUND;
        LNV_CHECK_OK(lnv_node_on(s.f.ui, how == 0 ? in->node : around, how == 0 ? LNV_UI_EVENT_FOCUS_LOST : LNV_UI_EVENT_POPUP_CLOSED, 0u,
                                 dr_start_source, NULL, NULL));
        lnv_node_destroy(s.f.ui, around);
        LNV_CHECK_EQ_INT(g_dr_started, LNV_ERR_STALE_HANDLE); /* what is in a popup is as good as gone too (KI-2125) */
        LNV_CHECK_EQ_INT(g_dr_moved, LNV_ERR_STALE_HANDLE); /* and nobody can keep it */
        LNV_CHECK(lnv_uidrag_get_(s.f.ui)->own == NULL);
        DR_EXPECT(&s.f, "");
        dr_step(&s.f, 16);
        dr_move(&s.f, 110.0f, 20.0f);
        dr_step(&s.f, 16);
        dr_up(&s.f, 110.0f, 20.0f);
        DR_EXPECT(&s.f, "");
        dr_close(&s.f);
    }
}

/* The picture is a part of the source, and the source is in a target: that one is not a part of what is dragged. */
static void test_source_in_a_target(void)
{
    DrScene s;
    DrNode *source, *part;
    if (!dr_scene(&s)) return;
    source = dr_node(&s.f, s.box->node, LNV_WIDGET_ABSOLUTE, "source", lnv_rect(0.0f, 0.0f, 60.0f, 60.0f));
    part = dr_node(&s.f, source->node, LNV_WIDGET_PANEL, "part", lnv_rect(0.0f, 0.0f, 30.0f, 30.0f));
    source->starts = true;
    source->desc.local_type = "app/card";
    source->desc.preview = part->node;
    dr_step(&s.f, 16);
    dr_down(&s.f, 105.0f, 15.0f);
    dr_move(&s.f, 115.0f, 20.0f);
    dr_up(&s.f, 115.0f, 20.0f);
    DR_EXPECT(&s.f, "prepare(part) prepare(source) prepare(box) over(box new move app/card) drop(box move app/card -) "
                    "finish(source move remove)");
    dr_close(&s.f);
}

static bool dr_bin_event(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    return ev->type == LNV_UI_EVENT_DROP;
}

/* A control whose class takes the drop itself, without a handler of the application. */
static void test_class_takes_the_drop(void)
{
    static LnvWidgetCallbacks callbacks;
    LnvWidgetClassDesc cd;
    LnvWidgetClassId id = 0u;
    DrScene s;
    LnvNode bin = { 0u };
    if (!dr_scene(&s)) return;
    callbacks = lnv_widget_callbacks_init();
    callbacks.event = dr_bin_event;
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "Bin";
    cd.base = "Panel";
    cd.callbacks = &callbacks;
    LNV_CHECK_OK(lnv_ui_register_widget(s.f.ui, &cd, &id));
    LNV_CHECK_OK(lnv_node_create(s.f.ui, id, &bin));
    LNV_CHECK_OK(lnv_node_append(s.f.ui, s.board, bin));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, bin, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, bin, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(s.f.ui, bin, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_string(s.f.ui, bin, LNV_PROP_DROP_TYPES, "app/card"));
    dr_step(&s.f, 16);
    dr_lift(&s);
    dr_move(&s.f, 310.0f, 20.0f);
    dr_up(&s.f, 310.0f, 20.0f);
    DR_EXPECT(&s.f, "finish(card move remove)");
    dr_close(&s.f);
}

typedef struct DrReentryProbe {
    LnvUi *watch_ui;
    uint32_t calls;
    uint32_t seen_depth;
    LnvResult update_r;
} DrReentryProbe;

static void dr_reentry_check(DrReentryProbe *p)
{
    p->calls++;
    p->seen_depth = p->watch_ui->callback_depth;
    p->update_r = lnv_ui_update(p->watch_ui);
#if !defined(LNV_DEBUG)
    lnv_ui_destroy(p->watch_ui); /* refused re-entrantly; debug build asserts */
#endif
}

static void dr_reentry_release(void *user) { dr_reentry_check((DrReentryProbe *)user); }

static void dr_reentry_prepare(void *user, LnvViewportId viewport)
{
    LNV_UNUSED(viewport);
    dr_reentry_check((DrReentryProbe *)user);
}

static void dr_reentry_in_host_start(DrHost *h)
{
    LnvUi *ui = h->from->ui;
    LNV_CHECK_EQ_U64(ui->callback_depth, 0u);
    LNV_CHECK(ui->no_destroy_depth > 0u);
    LNV_CHECK_OK(lnv_ui_update(ui)); /* host.start may still update the UI */
#if !defined(LNV_DEBUG)
    lnv_ui_destroy(ui); /* refused re-entrantly; debug build asserts */
#endif
}

static LnvResult dr_reentry_provide(void *user, const char *type, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    return lnv_strbuf_append_cstr(out, type);
}

static LnvUi *g_dr_destroy_ui_;
static LnvNode g_dr_destroy_node_;
static LnvNode g_dr_deferred_node_;

static void dr_fini_destroys_source(const LnvWidgetSelf *self)
{
    lnv_node_destroy(self->ui, g_dr_destroy_node_);
}

static void dr_destroy_deferred_on_prepare(void *user, LnvViewportId viewport)
{
    LNV_UNUSED(user);
    LNV_UNUSED(viewport);
    lnv_node_destroy(g_dr_destroy_ui_, g_dr_deferred_node_);
}

/* KI-1215: drag entry points that invoke offer.release or host.prepare must hold callback_depth so a callback cannot
 * destroy LnvUi mid-call (and lnv_uidrag_destroy_ / host.start must reject re-entrant lnv_ui_destroy too). */
static void test_destroy_in_callbacks(void)
{
    int way;
    for (way = 0; way < 8; ++way) {
        DrScene a, b;
        DrHost h;
        DrReentryProbe probe;
        LnvUiDragHost host = dr_host(&h);
        LnvDataOffer offer = lnv_data_offer_default();
        memset(&probe, 0, sizeof(probe));
        offer.types = g_dr_html;
        offer.type_count = 1u;
        offer.provide = dr_reentry_provide;
        offer.release = dr_reentry_release;
        offer.user = &probe;

        if (way == 7) {
            /* KI-1215 review: a deferred destroy flushed by lnv_ui_end_call_ inside lnv_uidrag_hand_over_ destroys
             * the drag source; host.start must not be called and the payload must be released exactly once. */
            LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
            LnvWidgetClassDesc cd;
            LnvWidgetClassId cid = 0u;
            host.prepare = dr_destroy_deferred_on_prepare;
            if (!dr_scene_with(&a, &host)) return;
            cb.fini = dr_fini_destroys_source;
            memset(&cd, 0, sizeof(cd));
            cd.size = (uint32_t)sizeof(cd);
            cd.name = "TestFiniDestroysDragSource";
            cd.base = "Panel";
            cd.callbacks = &cb;
            LNV_CHECK_OK(lnv_ui_register_widget(a.f.ui, &cd, &cid));
            LNV_CHECK_OK(lnv_node_create(a.f.ui, cid, &g_dr_deferred_node_));
            LNV_CHECK_OK(lnv_node_append(a.f.ui, a.board, g_dr_deferred_node_));
            dr_step(&a.f, 16);
            a.card->desc.offer = &offer;
            g_dr_destroy_ui_ = a.f.ui;
            g_dr_destroy_node_ = a.card->node;
            probe.watch_ui = a.f.ui;
            dr_down(&a.f, 20.0f, 20.0f);
            dr_move(&a.f, 500.0f, 20.0f);
            LNV_CHECK_EQ_U64(h.started, 0u);
            LNV_CHECK_EQ_U64(probe.calls, 1u);
            if (h.started > 0u) dr_host_release(&h);
            dr_close(&a.f);
            continue;
        }

        if (way == 6) {
            /* lnv_uidrag_updated_ -> host.start: update still allowed, destroy refused. */
            if (!dr_scene_with(&a, &host)) return;
            h.from = &a.f;
            h.run = dr_reentry_in_host_start;
            dr_lift(&a);
            dr_move(&a.f, 500.0f, 20.0f);
            LNV_CHECK_EQ_U64(h.started, 1u);
            LNV_CHECK_EQ_U64(a.f.ui->no_destroy_depth, 0u);
            dr_host_release(&h);
            dr_close(&a.f);
            continue;
        }

        if (way == 3) {
            /* lnv_uidrag_updated_ -> host.prepare */
            host.prepare = dr_reentry_prepare;
            host.user = &probe;
            if (!dr_scene_with(&a, &host)) return;
            probe.watch_ui = a.f.ui;
            dr_lift(&a); /* triggers update -> lnv_uidrag_updated_ -> host.prepare */
            LNV_CHECK_EQ_U64(probe.calls, 1u);
            LNV_CHECK(probe.seen_depth > 0u);
            LNV_CHECK_EQ_INT(probe.update_r, LNV_ERR_PRECONDITION);
            dr_close(&a.f);
            continue;
        }

        if (way == 2) {
            /* lnv_ui_drop_input releasing the last payload ref after onDrop cancelled the source UI. */
            host.cancel = dr_host_cancel_and_release;
            if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
            a.card->desc.offer = &offer;
            g_dr_source_ui = a.f.ui;
            b.box->hook = dr_cancel_source_hook;
            b.box->hook_in = LNV_UI_EVENT_DROP;
            probe.watch_ui = b.f.ui;
            dr_lift(&a);
            dr_move(&a.f, 500.0f, 20.0f);
            (void)dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
            (void)dr_over(&b.f, &h, LNV_DROP_PHASE_DROP, 110.0f, 20.0f);
            LNV_CHECK_EQ_U64(probe.calls, 1u);
            LNV_CHECK(probe.seen_depth > 0u);
            LNV_CHECK_EQ_INT(probe.update_r, LNV_ERR_PRECONDITION);
            dr_close(&a.f);
            dr_close(&b.f);
            continue;
        }

        if (!dr_scene_with(&a, way == 1 ? &host : NULL)) return;
        a.card->desc.offer = &offer;
        probe.watch_ui = a.f.ui;
        dr_lift(&a);
        if (way == 0) {
            /* lnv_ui_cancel_drag -> offer.release */
            LNV_CHECK_OK(lnv_ui_cancel_drag(a.f.ui));
        } else if (way == 1) {
            /* lnv_ui_drag_out_finished -> offer.release (host already released its ref) */
            LnvDragOutEventData end;
            dr_move(&a.f, 500.0f, 20.0f);
            LNV_REQUIRE(h.started == 1u);
            dr_host_release(&h);
            end = dr_ended(&h, LNV_DRAG_ACTION_NONE, false);
            LNV_CHECK_OK(lnv_ui_drag_out_finished(a.f.ui, &end));
        } else if (way == 4) {
            /* lnv_node_destroy -> lnv_uidrag_node_leaving_ -> offer.release */
            lnv_node_destroy(a.f.ui, a.card->node);
        } else {
            /* lnv_ui_destroy -> lnv_uidrag_destroy_ -> offer.release */
            lnv_ui_destroy(a.f.ui);
            a.f.ui = NULL;
        }
        LNV_CHECK_EQ_U64(probe.calls, 1u);
        LNV_CHECK(probe.seen_depth > 0u);
        LNV_CHECK_EQ_INT(probe.update_r, LNV_ERR_PRECONDITION);
        dr_close(&a.f);
    }
}

/* KI-1219: lnv_ui_start_drag uses the same MIME canonicalization as platform and rejects malformed or
 * canonically duplicate offer types (including text/uri-list when files are also given), while leaving local_type alone. */
static void test_offer_mime_validation(void)
{
    static const char *const bad_mimes[] = {
        "/", "text/", "/plain", "a/b/c", "text/plain;bad", "text/plain; k=", "text/plain;  k=v", "text /plain",
    };
    static const char *const dup_exact[] = { "image/png", "image/png" };
    static const char *const dup_case[] = { "text/html", "TEXT/HTML" };
    static const char *const dup_param[] = { "text/plain; charset=utf-8", "TEXT/PLAIN;CHARSET=utf-8" };
    static const char *const uri_lower[] = { "text/uri-list" };
    static const char *const uri_upper[] = { "TEXT/URI-LIST" };
    static const char *const ok_distinct[] = { "text/plain", "text/plain; charset=utf-8", "text/plain; k=A", "text/plain; k=a" };
#if defined(_WIN32)
    static const char *const abs_files[] = { "C:\\a.txt" };
#else
    static const char *const abs_files[] = { "/a.txt" };
#endif
    DrScene s;
    DrOffer o;
    LnvDataOffer offer = lnv_data_offer_default();
    LnvUiDragDesc d;
    size_t i;
    if (!dr_scene(&s)) return;
    memset(&o, 0, sizeof(o));
    offer.provide = dr_provide;
    offer.release = dr_release;
    offer.user = &o;
    dr_down(&s.f, 20.0f, 20.0f);
    for (i = 0u; i < sizeof(bad_mimes) / sizeof(bad_mimes[0]); ++i) {
        d = lnv_ui_drag_desc_default();
        offer.types = &bad_mimes[i];
        offer.type_count = 1u;
        d.offer = &offer;
        LNV_CHECK_EQ_INT(lnv_ui_start_drag(s.f.ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    }
    d = lnv_ui_drag_desc_default();
    d.offer = &offer;
    offer.type_count = 2u;
    offer.types = dup_exact;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(s.f.ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    offer.types = dup_case;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(s.f.ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    offer.types = dup_param;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(s.f.ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    d.files = abs_files;
    d.file_count = 1u;
    offer.type_count = 1u;
    offer.types = uri_lower;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(s.f.ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    offer.types = uri_upper;
    LNV_CHECK_EQ_INT(lnv_ui_start_drag(s.f.ui, s.card->node, &d), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(o.released, 0u);
    /* Valid distinct canonical types and a non-MIME local_type still start cleanly. */
    d = lnv_ui_drag_desc_default();
    d.local_type = "custom item (v1)";
    offer.types = ok_distinct;
    offer.type_count = 4u;
    d.offer = &offer;
    LNV_CHECK_OK(lnv_ui_start_drag(s.f.ui, s.card->node, &d));
    LNV_CHECK_OK(lnv_ui_cancel_drag(s.f.ui));
    LNV_CHECK_EQ_U64(o.released, 1u);
    dr_close(&s.f);

    /* KI-1219 review: mixed-case / spaced MIME offer names are stored & compared canonically while offer.provide
     * still receives the application's original string, and lnv_ui_drop_accept canonicalizes MIME arguments. */
    {
        static const char *const mixed[] = { "Text/HTML", "text/html; Charset=x" };
        int pass;
        for (pass = 0; pass < 2; ++pass) {
            DrScene a, b;
            DrHost h;
            LnvUiDragHost host = dr_host(&h);
            DrOffer mo;
            LnvDataOffer moffer = lnv_data_offer_default();
            LnvDropReply reply;
            if (!dr_scene_with(&a, &host) || !dr_scene(&b)) return;
            memset(&mo, 0, sizeof(mo));
            mo.ui = a.f.ui;
            mo.node = a.box->node;
            moffer.types = mixed;
            moffer.type_count = 2u;
            moffer.provide = dr_provide;
            moffer.release = dr_release;
            moffer.user = &mo;
            a.card->desc.local_type = NULL;
            a.card->desc.offer = &moffer;
            dr_types(a.box, "text/html, text/html;charset=x");
            a.box->answers = true;
            a.box->answer = LNV_DRAG_ACTION_MOVE;
            a.box->answer_type = pass == 0 ? "text/html" : "TEXT/HTML; CHARSET=x";
            dr_lift(&a);
            dr_move(&a.f, 110.0f, 20.0f);
            LNV_CHECK_OK(a.box->answered);
            dr_up(&a.f, 110.0f, 20.0f);
            if (pass == 0) {
                DR_EXPECT(&a.f, "over(box new move text/html) drop(box move text/html 'Text/HTML') finish(card move remove)");
            } else {
                DR_EXPECT(&a.f, "over(box new move text/html) drop(box move text/html;charset=x 'text/html; Charset=x') finish(card move remove)");
            }
            LNV_CHECK_EQ_U64(mo.provided, 1u);
            LNV_CHECK_EQ_U64(mo.released, 1u);

            /* System round-trip: host gets canonical names, lnv_ui_drop_input matches out.type == 1 for second type,
             * and host offer.provide forwards original spelling back to the app. */
            mo.provided = 0u;
            mo.released = 0u;
            dr_types(b.box, "text/html;charset=x");
            b.box->answers = true;
            b.box->answer = LNV_DRAG_ACTION_COPY;
            b.box->answer_type = pass == 0 ? "text/html;charset=x" : "Text/HTML; Charset=x";
            dr_lift(&a);
            dr_move(&a.f, 500.0f, 20.0f);
            LNV_REQUIRE(h.started == 1u && h.offer.type_count == 2u);
            LNV_CHECK(strcmp(h.offer.types[0], "text/html") == 0);
            LNV_CHECK(strcmp(h.offer.types[1], "text/html;charset=x") == 0);
            reply = dr_over(&b.f, &h, LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
            LNV_CHECK_OK(b.box->answered);
            LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_COPY);
            LNV_CHECK_EQ_U64(reply.type, 1u);
            {
                LnvStrBuf sb;
                lnv_strbuf_init(&sb, NULL);
                LNV_CHECK_OK(h.offer.provide(h.offer.user, "text/html;charset=x", &sb));
                LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "text/html; Charset=x") == 0);
                lnv_strbuf_destroy(&sb);
            }
            (void)dr_over(&b.f, &h, LNV_DROP_PHASE_LEAVE, 110.0f, 20.0f);
            dr_host_release(&h);
            LNV_CHECK_OK(lnv_ui_cancel_drag(a.f.ui));
            LNV_CHECK_EQ_U64(mo.released, 1u);
            dr_close(&a.f);
            dr_close(&b.f);
        }
        /* Parameter value case stays significant; non-MIME foreign format names still match verbatim. */
        {
            static const char *const foreign_types[] = { "CustomFormat", "text/html;charset=x" };
            DrScene b;
            LnvDropInput in;
            LnvDropReply reply;
            if (!dr_scene(&b)) return;
            dr_types(b.box, "CustomFormat, text/html;charset=x");
            b.box->answers = true;
            b.box->answer = LNV_DRAG_ACTION_COPY;
            b.box->answer_type = "text/html;charset=X";
            in = dr_foreign(LNV_DROP_PHASE_OVER, 110.0f, 20.0f);
            in.types = foreign_types;
            in.type_count = 2u;
            LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
            LNV_CHECK_EQ_INT(b.box->answered, LNV_ERR_INVALID_ARGUMENT);
            b.box->answer_type = "customformat";
            in.position.x = 112.0f;
            LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
            LNV_CHECK_EQ_INT(b.box->answered, LNV_ERR_INVALID_ARGUMENT);
            b.box->answer_type = "CustomFormat";
            in.position.x = 114.0f;
            LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
            LNV_CHECK_OK(b.box->answered);
            LNV_CHECK_EQ_U64(reply.type, 0u);
            in = dr_foreign(LNV_DROP_PHASE_LEAVE, 114.0f, 20.0f);
            LNV_CHECK_OK(lnv_ui_drop_input(b.f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
            dr_close(&b.f);
        }
    }
}

/* KI-2230: dragging started with right or middle mouse button ends only when that initiating button is released;
 * pressing/releasing left button meanwhile must not end it, and Escape still cancels it cleanly. */
static void test_right_and_middle_button(void)
{
    static const LnvPointerButton k_btns[2] = {LNV_BUTTON_RIGHT, LNV_BUTTON_MIDDLE};
    int bi;
    for (bi = 0; bi < 2; ++bi) {
        DrScene s;
        LnvPointerButton btn = k_btns[bi];
        if (!dr_scene(&s)) return;
        dr_listen(s.card, LNV_UI_EVENT_DRAG_START);
        dr_listen(s.card, LNV_UI_EVENT_DRAG_END);
        dr_listen(s.card, LNV_UI_EVENT_POINTER_CANCEL);
        s.card->starts_in = LNV_UI_EVENT_DRAG_START;

        dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 0u, btn, 20.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        dr_move(&s.f, 60.0f, 100.0f);
        DR_EXPECT(&s.f, "start(card) cancel(card) end(card)");
        LNV_CHECK_OK(s.card->started);
        dr_move(&s.f, 110.0f, 20.0f);
        DR_EXPECT(&s.f, "over(box new move app/card)");

        /* Left button down + up while right/middle drag is active must NOT end or cancel the drag. */
        dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, 110.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 0u, LNV_BUTTON_LEFT, 110.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        LNV_CHECK(lnv_uidrag_get_(s.f.ui)->own != NULL);
        DR_EXPECT(&s.f, "");

        /* Releasing the initiating button completes the drop and fires onDragFinish. */
        dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 0u, btn, 110.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, "drop(box move app/card -) finish(card move remove)");
        LNV_CHECK(lnv_uidrag_get_(s.f.ui)->own == NULL);

        /* Escape cancels a right/middle-button drag, and releasing that button clears the dead press. */
        dr_pointer(&s.f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 0u, btn, 20.0f, 20.0f, 0u);
        dr_step(&s.f, 16);
        dr_move(&s.f, 60.0f, 100.0f);
        DR_EXPECT(&s.f, "start(card) cancel(card) end(card)");
        dr_key(&s.f, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE, 0u, false);
        dr_key(&s.f, LNV_EVENT_KEY_UP, LNV_KEY_ESCAPE, 0u, false);
        dr_step(&s.f, 16);
        DR_EXPECT(&s.f, "finish(card none cancelled)");
        LNV_CHECK(lnv_uidrag_get_(s.f.ui)->own == NULL);
        LNV_CHECK(lnv_uidrag_get_(s.f.ui)->dead);
        dr_pointer(&s.f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, 0u, btn, 60.0f, 100.0f, 0u);
        dr_step(&s.f, 16);
        LNV_CHECK(!lnv_uidrag_get_(s.f.ui)->dead);
        dr_close(&s.f);
    }
}

LNV_TEST_SUITE(ui_drag) = {
    {"ui.drag.source_ends_in_another_handler", test_source_ends_in_another_handler},
    {"ui.drag.back_on_its_source", test_back_on_its_source},
    {"ui.drag.foreign_actions", test_foreign_actions},
    {"ui.drag.answers_in_drop", test_answers_in_drop},
    {"ui.drag.foreign_content_is_here", test_foreign_content_is_here},
    {"ui.drag.skipped_files_are_kept", test_skipped_files_are_kept},
    {"ui.drag.nothing_is_left", test_nothing_is_left},
    {"ui.drag.arguments", test_arguments},
    {"ui.drag.end_arguments", test_end_arguments},
    {"ui.drag.other_window", test_other_window},
    {"ui.drag.which_pointer", test_which_pointer},
    {"ui.drag.ui_of_another_thread", test_ui_of_another_thread},
    {"ui.drag.host_details", test_host_details},
    {"ui.drag.own_and_foreign", test_own_and_foreign},
    {"ui.drag.drag_starts_before_the_drop", test_drag_starts_before_the_drop},
    {"ui.drag.prepare_gives_the_pointer_away", test_prepare_gives_the_pointer_away},
    {"ui.drag.prepare_in_a_row", test_prepare_in_a_row},
    {"ui.drag.target_becomes_dragged", test_target_becomes_dragged},
    {"ui.drag.edge_scroll_details", test_edge_scroll_details},
    {"ui.drag.move", test_move},
    {"ui.drag.gestures_stay", test_gestures_stay},
    {"ui.drag.prepare_bubbles", test_prepare_bubbles},
    {"ui.drag.start_in_gestures", test_start_in_gestures},
    {"ui.drag.actions", test_actions},
    {"ui.drag.no_common_action", test_no_common_action},
    {"ui.drag.modifiers_without_a_move", test_modifiers_without_a_move},
    {"ui.drag.modifiers_at_the_start", test_modifiers_at_the_start},
    {"ui.drag.cancel", test_cancel},
    {"ui.drag.cursor", test_cursor},
    {"ui.drag.cursor_outside", test_cursor_outside},
    {"ui.drag.cancelled_with_the_release", test_cancelled_with_the_release},
    {"ui.drag.release_that_never_comes", test_release_that_never_comes},
    {"ui.drag.escape", test_escape},
    {"ui.drag.host_is_busy", test_host_is_busy},
    {"ui.drag.let_go_outside", test_let_go_outside},
    {"ui.drag.files_made_late", test_files_made_late},
    {"ui.drag.files_for_the_system", test_files_for_the_system},
    {"ui.drag.let_go_over_nothing", test_let_go_over_nothing},
    {"ui.drag.destroyed_in_handlers", test_destroyed_in_handlers},
    {"ui.drag.ended_while_the_library_asks", test_ended_while_the_library_asks},
    {"ui.drag.ended_while_it_scrolls", test_ended_while_it_scrolls},
    {"ui.drag.parent_is_asked_after_a_refusal", test_parent_is_asked_after_a_refusal},
    {"ui.drag.leave_comes_first", test_leave_comes_first},
    {"ui.drag.layout_changes_below", test_layout_changes_below},
    {"ui.drag.popups", test_popups},
    {"ui.drag.viewports", test_viewports},
    {"ui.drag.disabled_targets", test_disabled_targets},
    {"ui.drag.answers", test_answers},
    {"ui.drag.nothing_taken", test_nothing_taken},
    {"ui.drag.into_itself", test_into_itself},
    {"ui.drag.into_itself_and_around", test_into_itself_and_around},
    {"ui.drag.rows_into_rows", test_rows_into_rows},
    {"ui.drag.rows_in_pieces", test_rows_in_pieces},
    {"ui.drag.built_in_rows_into_rows", test_built_in_rows_into_rows},
    {"ui.drag.places", test_places},
    {"ui.drag.rows", test_rows},
    {"ui.drag.dwell", test_dwell},
    {"ui.drag.edge_scroll", test_edge_scroll},
    {"ui.drag.edge_scroll_nested", test_edge_scroll_nested},
    {"ui.drag.edge_scroll_stops_animations", test_edge_scroll_stops_animations},
    {"ui.drag.edge_scroll_sideways", test_edge_scroll_sideways},
    {"ui.drag.keyboard_pan", test_keyboard_pan},
    {"ui.drag.touch", test_touch},
    {"ui.drag.second_finger", test_second_finger},
    {"ui.drag.started_and_cancelled_at_once", test_started_and_cancelled_at_once},
    {"ui.drag.pen", test_pen},
    {"ui.drag.controls_in_a_card", test_controls_in_a_card},
    {"ui.drag.offer", test_offer},
    {"ui.drag.offer_mime_validation", test_offer_mime_validation},
    {"ui.drag.start_errors", test_start_errors},
    {"ui.drag.out_of_memory", test_out_of_memory},
    {"ui.drag.matching", test_matching},
    {"ui.drag.property_limits", test_property_limits},
    {"ui.drag.two_uis", test_two_uis},
    {"ui.drag.inside_start", test_inside_start},
    {"ui.drag.offer_for_another_ui", test_offer_for_another_ui},
    {"ui.drag.other_programs_take_it", test_other_programs_take_it},
    {"ui.drag.what_others_may", test_what_others_may},
    {"ui.drag.host_cannot", test_host_cannot},
    {"ui.drag.cancel_outside", test_cancel_outside},
    {"ui.drag.dropped_and_gone", test_dropped_and_gone},
    {"ui.drag.another_window_above", test_another_window_above},
    {"ui.drag.foreign", test_foreign},
    {"ui.drag.foreign_forgotten", test_foreign_forgotten},
    {"ui.drag.held_and_another_drag", test_held_and_another_drag},
    {"ui.drag.held_and_another_ui", test_held_and_another_ui},
    {"ui.drag.host_cannot_after_all", test_host_cannot_after_all},
    {"ui.drag.content_goes_in_a_handler", test_content_goes_in_a_handler},
    {"ui.drag.started_while_another_leaves", test_started_while_another_leaves},
    {"ui.drag.started_while_destroyed", test_started_while_destroyed},
    {"ui.drag.started_twice", test_started_twice},
    {"ui.drag.started_in_the_leave_of_another", test_started_in_the_leave_of_another},
    {"ui.drag.started_in_the_over_of_another", test_started_in_the_over_of_another},
    {"ui.drag.started_again_by_a_source_that_goes", test_started_again_by_a_source_that_goes},
    {"ui.drag.source_ends_over_another_ui", test_source_ends_over_another_ui},
    {"ui.drag.input_while_the_source_is_told", test_input_while_the_source_is_told},
    {"ui.drag.started_in_what_is_destroyed", test_started_in_what_is_destroyed},
    {"ui.drag.source_in_a_target", test_source_in_a_target},
    {"ui.drag.class_takes_the_drop", test_class_takes_the_drop},
    {"ui.drag.destroy_in_callbacks", test_destroy_in_callbacks},
    {"ui.drag.content_is_released", test_content_is_released},
    {"ui.drag.source_gone_before_the_drop", test_source_gone_before_the_drop},
    {"ui.drag.source_gone_while_over_another_ui", test_source_gone_while_over_another_ui},
    {"ui.drag.foreign_other_types", test_foreign_other_types},
    {"ui.drag.foreign_asked_for", test_foreign_asked_for},
    {"ui.drag.refused_drop", test_refused_drop},
    {"ui.drag.foreign_errors", test_foreign_errors},
    {"ui.drag.picture", test_picture},
    {"ui.drag.line", test_line},
    {"ui.drag.styles", test_styles},
    {"ui.drag.no_preview", test_no_preview},
    {"ui.drag.no_allocations", test_no_allocations},
    {"ui.drag.right_and_middle_button", test_right_and_middle_button},
};
LNV_TEST_SUITE_COUNT(ui_drag);
