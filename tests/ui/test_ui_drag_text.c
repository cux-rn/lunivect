/*
 * Lunivect UI tests - dragging selected text out of TextField and TextArea, and dropping text into them (RFC-0040 §8.4).
 * SPDX-License-Identifier: MIT
 *
 * Pointer events are made up; there is no window, no drag of the system and no clipboard but the one in here. A text control is
 * written down as its text with the selection in brackets, or with a bar where the caret is: "one [two] three", "one |two".
 */
#include "ui_drag_internal.h"
#include "widgets/widget_text_edit_common.h"
#include "lnv_test.h"
#include "test_feature_font.h"
#include "lunivect/ui_pickers.h"
#include "lunivect/ui_pro.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Fixture ================================================================================= */

#define TD_FONT 0x1u             /* text is laid out with a font; else every character is as wide as any other */
#define TD_NO_DRAG 0x2u          /* the program has not enabled drag and drop */
#define TD_GPU 0x4u              /* can be drawn */
/* Held down: what another program or the application drags is moved where that is possible. */
#if defined(__APPLE__)
#define TD_MOVES LNV_MOD_SUPER
#else
#define TD_MOVES LNV_MOD_SHIFT
#endif
#define TD_W 400
#define TD_H 300

typedef struct TdUi TdUi;
typedef struct TdNode {
    TdUi *f;
    const char *name;
    LnvNode node;
    /* what its handlers do, after they have written a line */
    bool handles_prepare, handles_over, handles_drop;
    bool answers;
    LnvDragAction answer;
    const char *answer_type;
    bool starts;
    LnvUiDragDesc desc;
    void (*hook)(struct TdNode *self, LnvUiEvent *ev);
    LnvUiEventType hook_in;
} TdNode;

struct TdUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvTextEngine *engine;
    LnvFontCollection *fonts;
    uint8_t *ttf;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvUi *ui;
    uint32_t flags;
    float scale;
    int64_t now;
    char clip[4096];
    char log[4096];
    size_t len;
    LnvNode board;
    TdNode a, b, area;           /* two TextFields and a TextArea */
    LnvKeyMods mods;             /* of the pointer events */
    LnvSystemCursor cursor;
    uint32_t announced;
    char said[128];
};

static void td_log(TdUi *f, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
static void td_log(TdUi *f, const char *fmt, ...)
{
    va_list args;
    int n;
    if (f->len >= sizeof(f->log) - 2u) return;
    if (f->len > 0u) f->log[f->len++] = ' ';
    va_start(args, fmt);
    n = vsnprintf(f->log + f->len, sizeof(f->log) - f->len, fmt, args);
    va_end(args);
    if (n > 0) f->len += (size_t)n < sizeof(f->log) - f->len ? (size_t)n : sizeof(f->log) - f->len - 1u;
}

static void td_heard_at(TdUi *f, int line, const char *want)
{
    f->log[f->len] = '\0';
    if (strcmp(f->log, want) != 0) lnv_test_failf(__FILE__, line, "heard:\n    %s\n  wanted:\n    %s", f->log, want);
    f->len = 0u;
    f->log[0] = '\0';
}
#define TD_HEARD(f, want) td_heard_at((f), __LINE__, (want))

static const char *td_action(LnvDragAction a)
{
    return a == LNV_DRAG_ACTION_NONE ? "none" : a == LNV_DRAG_ACTION_COPY ? "copy" : a == LNV_DRAG_ACTION_MOVE ? "move" : "link";
}

static void td_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TdNode *self = (TdNode *)user;
    TdUi *f = self->f;
    switch (ev->type) {
    case LNV_UI_EVENT_DRAG_PREPARE: {
        const LnvDragPrepareEventArgs *a = (const LnvDragPrepareEventArgs *)ev->args;
        LNV_CHECK_EQ_U64(a->items->count, 0u);
        td_log(f, "prepare(%s)", self->name);
        if (self->starts) LNV_CHECK_OK(lnv_ui_start_drag(ui, self->node, &self->desc));
        if (self->handles_prepare) ev->handled = true;
        break;
    }
    case LNV_UI_EVENT_DRAG_OVER: {
        const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
        LNV_CHECK_EQ_U64(a->place.where, LNV_DROP_CONTROL); /* nobody is told between which characters */
        LNV_CHECK_EQ_U64(a->place.index, 0u);
        if ((a->flags & LNV_DRAG_OVER_ENTERED) != 0u) td_log(f, "over(%s %s %s)", self->name, td_action(a->proposed), a->type);
        if (self->answers) LNV_CHECK_OK(lnv_ui_drop_accept(ui, self->answer, self->answer_type));
        if (self->handles_over) ev->handled = true;
        break;
    }
    case LNV_UI_EVENT_DRAG_LEAVE: td_log(f, "leave(%s)", self->name); break;
    case LNV_UI_EVENT_DROP: {
        const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
        LNV_CHECK_EQ_U64(a->place.where, LNV_DROP_CONTROL);
        td_log(f, "drop(%s %s %s '%.*s')", self->name, td_action(a->action), a->type, (int)a->data_size,
               a->data != NULL ? (const char *)a->data : "");
        if (self->handles_drop) ev->handled = true;
        break;
    }
    case LNV_UI_EVENT_DRAG_FINISH: {
        const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
        td_log(f, "finish(%s %s%s%s%s)", self->name, td_action(a->action), a->remove_source ? " remove" : "",
               a->cancelled ? " cancelled" : "", a->external ? " external" : "");
        break;
    }
    case LNV_UI_EVENT_CHANGE: td_log(f, "change(%s)", self->name); break;
    case LNV_UI_EVENT_SELECTION_CHANGE: td_log(f, "selection(%s)", self->name); break;
    case LNV_UI_EVENT_LONG_PRESS: td_log(f, "long(%s)", self->name); break;
    default: break;
    }
    if (self->hook != NULL && self->hook_in == ev->type) self->hook(self, ev);
}

static void td_listen(TdNode *n, LnvUiEventType type) { LNV_CHECK_OK(lnv_node_on(n->f->ui, n->node, type, 0u, td_handler, n, NULL)); }

static LnvResult td_set_clip(void *user, const char *utf8)
{
    TdUi *f = (TdUi *)user;
    (void)snprintf(f->clip, sizeof(f->clip), "%s", utf8);
    return LNV_OK;
}

static LnvResult td_get_clip(void *user, LnvStrBuf *out) { return lnv_strbuf_append(out, lnv_str_make(((TdUi *)user)->clip, strlen(((TdUi *)user)->clip))); }

static LnvResult td_set_cursor(void *user, LnvSystemCursor cursor)
{
    ((TdUi *)user)->cursor = cursor;
    return LNV_OK;
}

static LnvResult td_text_input(void *user, bool enabled, LnvRect caret)
{
    LNV_UNUSED(user);
    LNV_UNUSED(enabled);
    LNV_UNUSED(caret);
    return LNV_OK;
}

static void td_said(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    TdUi *f = (TdUi *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind != LNV_SEM_EVENT_LIVE_REGION || events[i].announcement == NULL) continue;
        f->announced++;
        (void)snprintf(f->said, sizeof(f->said), "%s", events[i].announcement);
    }
}

static void td_step(TdUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now += ms * LNV_NS_PER_MS;
    fi.width = (float)TD_W;
    fi.height = (float)TD_H;
    fi.content_scale = f->scale;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

/* A node on the board that writes down what it hears of drags, and when its text changes. */
static void td_add(TdUi *f, TdNode *n, LnvWidgetClassId widget, const char *name, LnvRect r)
{
    static const LnvUiEventType types[] = { LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_FINISH, LNV_UI_EVENT_CHANGE };
    size_t i;
    memset(n, 0, sizeof(*n));
    n->f = f;
    n->name = name;
    n->desc = lnv_ui_drag_desc_default();
    LNV_CHECK_OK(lnv_node_create(f->ui, widget, &n->node));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->board, n->node));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(r.x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(r.y)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n->node, LNV_PROP_HEIGHT, lnv_length_dp(r.h)));
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) td_listen(n, types[i]);
}

/* All that a target hears. */
static void td_listen_drops(TdNode *n)
{
    td_listen(n, LNV_UI_EVENT_DRAG_OVER);
    td_listen(n, LNV_UI_EVENT_DRAG_LEAVE);
    td_listen(n, LNV_UI_EVENT_DROP);
}

static bool td_open_with(TdUi *f, uint32_t flags, const LnvUiDragHost *host)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices services;
    memset(f, 0, sizeof(*f));
    memset(&services, 0, sizeof(services));
    services.size = (uint32_t)sizeof(services);
    services.user = f;
    services.set_clipboard_text = td_set_clip;
    services.get_clipboard_text = td_get_clip;
    services.set_cursor = td_set_cursor;
    services.set_text_input = td_text_input;
    ud.host = &services;
    f->flags = flags;
    f->scale = 1.0f;
    f->now = 1000000000LL;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &f->ctx));
    if ((flags & TD_GPU) != 0u) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvGpuTextureDesc td;
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#if defined(__APPLE__) || defined(__ANDROID__)
        gd.flags = 0u;
#endif
        if (lnv_gpu_device_create(f->ctx, &gd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) {
            printf("  SKIP: no GPU device\n");
            lnv_gpu_device_destroy(f->dev);
            lnv_context_destroy(f->ctx);
            lnv_tracking_allocator_destroy(&f->tracker);
            return false;
        }
        ud.render2d = f->r2d;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = TD_W;
        td.height = TD_H;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex));
    }
    if ((flags & TD_FONT) != 0u) {
        LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
        LnvFontSource src;
        memset(&src, 0, sizeof(src));
        f->ttf = lnv_build_synth_features_ttf("LnvFeatures", &src.data_size);
        src.data = f->ttf;
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_CHECK_OK(lnv_text_engine_create(f->ctx, NULL, &f->engine));
        LNV_CHECK_OK(lnv_font_collection_create(f->engine, &fcd, &f->fonts));
        ud.text = f->engine;
        ud.fonts = f->fonts;
    }
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) !=
            LNV_OK ||
        lnv_ui_register_widget_color_picker(f->ui) != LNV_OK || lnv_ui_register_widget_date_time_picker(f->ui) != LNV_OK ||
        ((flags & TD_NO_DRAG) == 0u && lnv_ui_enable_drag_drop(f->ui, host) != LNV_OK)) {
        lnv_test_failf(__FILE__, __LINE__, "fixture");
        return false;
    }
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, td_said, f));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->board));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->board));
    td_add(f, &f->a, LNV_WIDGET_TEXT_FIELD, "a", lnv_rect(10.0f, 10.0f, 220.0f, 30.0f));
    td_add(f, &f->b, LNV_WIDGET_TEXT_FIELD, "b", lnv_rect(10.0f, 60.0f, 220.0f, 30.0f));
    td_add(f, &f->area, LNV_WIDGET_TEXT_AREA, "area", lnv_rect(10.0f, 110.0f, 220.0f, 110.0f));
    td_step(f, 16);
    return true;
}

static bool td_open(TdUi *f, uint32_t flags) { return td_open_with(f, flags, NULL); }

static void td_close(TdUi *f)
{
    LnvAllocStats st;
    lnv_ui_destroy(f->ui);
    lnv_font_collection_release(f->fonts);
    lnv_text_engine_destroy(f->engine);
    if (f->dev != NULL) lnv_gpu_texture_destroy(f->dev, f->tex);
    lnv_render2d_destroy(f->r2d);
    lnv_gpu_device_destroy(f->dev);
    free(f->ttf);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static void td_draw(TdUi *f)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = 1.0f;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
}

/* ---- input ---------------------------------------------------------------------------------- */

static void td_event(TdUi *f, LnvEventType type, LnvPointerType kind, LnvPointerButton button, uint32_t clicks, LnvVec2 at)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = kind;
    ev.u.pointer.pointer_id = kind == LNV_POINTER_TOUCH ? 7u : 0u;
    ev.u.pointer.x = at.x;
    ev.u.pointer.y = at.y;
    ev.u.pointer.button = button;
    ev.u.pointer.clicks = clicks;
    ev.u.pointer.mods = f->mods;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

static void td_clicks(TdUi *f, LnvVec2 at, uint32_t clicks)
{
    td_event(f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, clicks, at);
    td_step(f, 16);
}

static void td_down(TdUi *f, LnvVec2 at) { td_clicks(f, at, 1u); }

static void td_move(TdUi *f, LnvVec2 at)
{
    td_event(f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, at);
    td_step(f, 16);
}

static void td_up(TdUi *f, LnvVec2 at)
{
    td_event(f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, at);
    td_step(f, 16);
}

static void td_key(TdUi *f, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->now;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    ev.type = LNV_EVENT_KEY_UP;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    td_step(f, 16);
}

static void td_focus(TdNode *n)
{
    LNV_CHECK_OK(lnv_node_focus(n->f->ui, n->node, LNV_FOCUS_PROGRAM));
    td_step(n->f, 16);
}

static bool td_has_focus(TdNode *n) { return lnv_ui_focused(n->f->ui).id == n->node.id; }

static void td_undo(TdNode *n)
{
    td_focus(n);
    td_key(n->f, (LnvKey)'z', LNV_MOD_PRIMARY);
}

static void td_redo(TdNode *n)
{
    td_focus(n);
    td_key(n->f, (LnvKey)'y', LNV_MOD_PRIMARY);
}

static void td_paste(TdNode *n, const char *text)
{
    (void)snprintf(n->f->clip, sizeof(n->f->clip), "%s", text);
    td_focus(n);
    td_key(n->f, (LnvKey)'v', LNV_MOD_PRIMARY);
}

/* ---- text ----------------------------------------------------------------------------------- */

static const char *td_text(TdNode *n)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(n->f->ui, n->node, LNV_PROP_TEXT, &v));
    return v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL ? v.u.str.ptr : "";
}

static void td_selection(TdNode *n, uint32_t *out_lo, uint32_t *out_hi)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(n->f->ui, lnv_semantic_id_node(n->node), &info));
    LNV_CHECK(info.has_text_selection);
    *out_lo = info.text_sel_start;
    *out_hi = info.text_sel_end;
}

/* The text with its selection. */
static void td_state(TdNode *n, char *out, size_t cap)
{
    const char *text = td_text(n);
    uint32_t lo = 0u, hi = 0u;
    int len;
    td_selection(n, &lo, &hi);
    if (lo == hi) len = snprintf(out, cap, "%.*s|%s", (int)lo, text, text + lo);
    else len = snprintf(out, cap, "%.*s[%.*s]%s", (int)lo, text, (int)(hi - lo), text + lo, text + hi);
    LNV_CHECK(len >= 0 && (size_t)len < cap);
}

static void td_is_at(TdNode *n, int line, const char *want)
{
    char got[2048];
    td_state(n, got, sizeof(got));
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "%s: is '%s', wanted '%s'", n->name, got, want);
}
#define TD_IS(n, want) td_is_at((n), __LINE__, (want))

static void td_select(TdNode *n, uint32_t lo, uint32_t hi)
{
    uint32_t i, l = 0u, h = 0u;
    if (n == &n->f->area) {
        LnvTextRange r;
        r.start_byte = lo;
        r.end_byte = hi;
        LNV_CHECK_OK(lnv_text_area_set_selection(n->f->ui, n->node, r));
        td_step(n->f, 16);
        return;
    }
    td_focus(n);
    td_key(n->f, LNV_KEY_HOME, 0u);
    for (i = 0u; i < 4096u; ++i) {
        td_selection(n, &l, &h);
        if (h >= lo) break;
        td_key(n->f, LNV_KEY_RIGHT, 0u);
    }
    for (i = 0u; i < 4096u && h < hi; ++i) {
        td_key(n->f, LNV_KEY_RIGHT, LNV_MOD_SHIFT);
        td_selection(n, &l, &h);
    }
    LNV_CHECK_EQ_U64(l, lo);
    LNV_CHECK_EQ_U64(h, hi);
}

/* Sets what td_state writes. There is nothing to undo then. */
static void td_set(TdNode *n, const char *state)
{
    char text[2048];
    uint32_t len = 0u, lo = UINT32_MAX, hi = UINT32_MAX;
    for (; *state != '\0'; ++state) {
        if (*state == '[' || *state == '|') lo = len;
        if (*state == ']' || *state == '|') hi = len;
        if (*state != '[' && *state != ']' && *state != '|') text[len++] = *state;
        LNV_CHECK(len < sizeof(text));
    }
    text[len] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(n->f->ui, n->node, LNV_PROP_TEXT, text));
    td_step(n->f, 16);
    if (lo != UINT32_MAX) td_select(n, lo, hi);
    n->f->len = 0u;
}

/* ---- where things are ----------------------------------------------------------------------- */

static uint32_t td_next(const char *s, uint32_t at) { return (uint32_t)lnv_te_next_grapheme_crlf_(s, strlen(s), at); }

/* The character that begins at `byte`, in the window; false: it cannot be seen. */
static bool td_char(TdNode *n, uint32_t byte, LnvRect *out)
{
    const LnvUiNode_ *u = lnv_ui_get_node_(n->f->ui, n->node);
    LnvRect box = lnv_node_window_bounds(n->f->ui, n->node);
    const char *text = td_text(n);
    if ((n->f->flags & TD_FONT) != 0u) {
        uint32_t total = 0u;
        LNV_CHECK_OK(lnv_ui_semantic_text_rects(n->f->ui, lnv_semantic_id_node(n->node), byte, td_next(text, byte), out, 1u, &total));
        return total > 0u && out->w > 0.0f;
    } else {
        const float w = 14.0f * 0.55f;
        const bool field = n != &n->f->area;
        LnvRect cr = lnv_w_content_rect_(u, box);
        LNV_CHECK(field || memchr(text, '\n', byte) == NULL); /* only in the first line */
        *out = lnv_rect(cr.x + (field ? 0.0f : 8.0f) + (float)lnv_te_count_cps_(text, byte) * w, field ? cr.y : cr.y + 6.0f, w,
                        field ? cr.h : 18.0f);
        return true;
    }
}

/* In the middle of that character. */
static LnvVec2 td_on(TdNode *n, uint32_t byte)
{
    LnvRect r = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    LNV_CHECK(td_char(n, byte, &r));
    return lnv_vec2(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
}

/* Where the caret in front of `byte` is, or behind the last one. */
static LnvVec2 td_at(TdNode *n, uint32_t byte)
{
    const char *text = td_text(n);
    LnvRect r = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    if (text[0] == '\0') {
        LnvRect box = lnv_node_window_bounds(n->f->ui, n->node);
        return lnv_vec2(box.x + 12.0f, box.y + 12.0f);
    }
    if (text[byte] == '\0' || text[byte] == '\n' || text[byte] == '\r') {
        LNV_CHECK(td_char(n, (uint32_t)lnv_te_prev_grapheme_crlf_(text, strlen(text), byte), &r));
        return lnv_vec2(r.x + r.w - 0.3f, r.y + r.h * 0.5f);
    }
    LNV_CHECK(td_char(n, byte, &r));
    return lnv_vec2(r.x + 0.3f, r.y + r.h * 0.5f);
}

/* What it has answered; all zero: it is not one of those that are asked. */
static const LnvUiDropAsk_ *td_ask(TdNode *n)
{
    static LnvUiDropAsk_ none;
    const LnvUiDrag_ *d = lnv_uidrag_get_(n->f->ui);
    const LnvUiDropAsk_ *e = d != NULL && d->over ? lnv_uidrag_ask_of_(d, n->node) : NULL;
    return e != NULL ? e : &none;
}

static bool td_asked(TdNode *n) { return td_ask(n)->node.id != 0u; }
static bool td_is_target(TdNode *n) { return (lnv_ui_get_node_(n->f->ui, n->node)->states & LNV_STATE_DROP_TARGET) != 0u; }
static bool td_dragging(TdUi *f) { return lnv_uidrag_get_(f->ui)->own != NULL; }

/* A press there takes hold of the selected text. If it does not, the selection is another one afterwards. */
static bool td_grabs(TdNode *n, LnvVec2 at)
{
    bool grabs;
    td_down(n->f, at);
    grabs = lnv_uidrag_get_(n->f->ui)->text_press.id == n->node.id;
    td_event(n->f, LNV_EVENT_POINTER_CANCEL, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, at);
    td_step(n->f, 16);
    LNV_CHECK_EQ_U64(lnv_uidrag_get_(n->f->ui)->text_press.id, 0u);
    return grabs;
}

static size_t td_popups(TdUi *f) { return f->ui->popups.count; }

/* Presses in the selection of `from` and moves to `to`, in some steps. */
static void td_carry(TdNode *from, uint32_t on, LnvVec2 to)
{
    LnvVec2 p = td_on(from, on);
    td_down(from->f, p);
    td_move(from->f, lnv_vec2(p.x + 6.0f, p.y));
    td_move(from->f, lnv_vec2((p.x + to.x) * 0.5f, (p.y + to.y) * 0.5f));
    td_move(from->f, to);
}

/* The whole drag, from the character `on` to the place in front of `at`. */
static void td_drag(TdNode *from, uint32_t on, TdNode *to, uint32_t at)
{
    LnvVec2 p = td_at(to, at);
    td_carry(from, on, p);
    td_up(from->f, p);
}

/* A drag of another program over `at`; `text` NULL: it is not let go. */
static LnvDropReply td_foreign(TdUi *f, LnvVec2 at, const char *text, LnvDragAction allowed)
{
    static const char *const types[] = { "text/html", "text/plain;charset=utf-8" };
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    in.phase = text != NULL ? LNV_DROP_PHASE_DROP : LNV_DROP_PHASE_OVER;
    in.position = at;
    in.allowed = allowed;
    in.mods = f->mods;
    in.types = types;
    in.type_count = 2u;
    if (text != NULL) {
        in.type = types[1];
        in.data = (const uint8_t *)text;
        in.data_size = strlen(text);
    }
    LNV_CHECK_OK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply));
    return reply;
}

/* ==== The property =========================================================================== */

/* Properties of the built-in classes have the numbers of their LNV_PROP_ names, not ones that are given to those of applications. */
static void test_property_numbers(void)
{
    TdUi f;
    LnvPropId id = 0u;
    size_t i;
    if (!td_open(&f, 0u)) return;
    LNV_CHECK_OK(lnv_ui_find_property(f.ui, "textDrag", &id));
    LNV_CHECK_EQ_U64(id, LNV_PROP_TEXT_DRAG);
    for (i = 0u; i < f.ui->props.count; ++i) {
        const LnvUiPropEntry_ *p = *LNV_VEC_AT(&f.ui->props, LnvUiPropEntry_ *, i);
        if (p->id >= LNV_UI_CUSTOM_ID_FIRST) lnv_test_failf(__FILE__, __LINE__, "%s is not in lnv_uireg_builtin_props_", p->name);
    }
    td_close(&f);
}

/* ==== Pressing ================================================================================ */

/* Without a move the press unselects when it is let go, and the caret is where the press was. */
static void test_press_in_selection(void)
{
    uint32_t flags;
    for (flags = TD_FONT; flags <= TD_FONT; ++flags) {
        TdUi f;
        TdNode *nodes[2];
        size_t i;
        if (!td_open(&f, flags)) return;
        td_listen(&f.area, LNV_UI_EVENT_SELECTION_CHANGE);
        nodes[0] = &f.a;
        nodes[1] = &f.area;
        for (i = 0u; i < 2u; ++i) {
            LnvVec2 p;
            td_set(nodes[i], "one [two] three");
            p = td_at(nodes[i], 5u);
            td_down(&f, p);
            TD_IS(nodes[i], "one [two] three");
            LNV_CHECK(td_has_focus(nodes[i]));
            td_move(&f, lnv_vec2(p.x + 1.0f, p.y)); /* a hand trembles */
            TD_IS(nodes[i], "one [two] three");
            TD_HEARD(&f, "");
            td_up(&f, lnv_vec2(p.x + 1.0f, p.y));
            TD_IS(nodes[i], "one t|wo three");
            TD_HEARD(&f, i == 0u ? "" : "selection(area)");
            /* The highlight does not fill the height of a TextField, but it is the only line there is. */
            td_set(nodes[i], "one [two] three");
            p = td_on(nodes[i], 5u);
            p.y = lnv_node_window_bounds(f.ui, nodes[i]->node).y + 1.0f;
            LNV_CHECK(td_grabs(nodes[i], p) == (i == 0u));
            td_set(nodes[i], "one t|wo three");
            /* It is no drag of the pointer any more, and a new press selects as ever. */
            td_move(&f, td_at(nodes[i], 10u));
            TD_IS(nodes[i], "one t|wo three");
            td_down(&f, td_at(nodes[i], 1u));
            TD_IS(nodes[i], "o|ne two three");
            td_move(&f, td_at(nodes[i], 6u));
            td_up(&f, td_at(nodes[i], 6u));
            TD_IS(nodes[i], "o[ne tw]o three");
            TD_HEARD(&f, i == 0u ? "" : "selection(area) selection(area)");
            /* A key changes the selection while the button is down: that is the one that counts. */
            td_down(&f, td_at(nodes[i], 4u));
            td_key(&f, LNV_KEY_BACKSPACE, 0u);
            TD_IS(nodes[i], "o|o three");
            td_up(&f, td_at(nodes[i], 4u));
            TD_IS(nodes[i], "o|o three");
            /* So it is when something else is selected now: that is not what has been pressed. */
            td_set(nodes[i], "one [two] three");
            td_down(&f, td_at(nodes[i], 5u));
            td_key(&f, LNV_KEY_END, 0u);
            td_key(&f, LNV_KEY_LEFT, LNV_MOD_SHIFT);
            TD_IS(nodes[i], "one two thre[e]");
            td_move(&f, td_at(nodes[i], 8u));
            LNV_CHECK(!td_dragging(&f));
            TD_IS(nodes[i], "one t[wo ]three");
            td_up(&f, td_at(nodes[i], 8u));
            f.len = 0u;
        }
        td_close(&f);
    }
}

/* Every other press does what it does without drag and drop, at once. */
static void test_other_presses(void)
{
    uint32_t flags;
    for (flags = TD_FONT; flags <= (TD_FONT | TD_NO_DRAG); flags += TD_NO_DRAG) {
        TdUi f;
        TdNode *nodes[2];
        size_t i;
        if (!td_open(&f, flags)) return;
        nodes[0] = &f.a;
        nodes[1] = &f.area;
        for (i = 0u; i < 2u; ++i) {
            TdNode *n = nodes[i];
            LnvVec2 p;
            /* Beside the selection. */
            td_set(n, "one [two] three");
            td_down(&f, td_at(n, 9u));
            TD_IS(n, "one two t|hree");
            td_up(&f, td_at(n, 9u));
            /* To the right of the text, which has nothing to drag, although the nearest character is selected. */
            td_set(n, "one two [three]");
            p = td_at(n, 13u);
            td_down(&f, lnv_vec2(p.x + 20.0f, p.y));
            TD_IS(n, "one two three|");
            td_up(&f, lnv_vec2(p.x + 20.0f, p.y));
            /* Twice, three times. */
            td_set(n, "one [two three]");
            td_clicks(&f, td_on(n, 9u), 2u);
            TD_IS(n, "one two [three]");
            td_move(&f, td_on(n, 5u));
            TD_IS(n, "one [two three]");
            td_up(&f, td_on(n, 5u));
            td_set(n, "one [two] three");
            td_clicks(&f, td_on(n, 5u), 3u);
            TD_IS(n, "[one two three]");
            td_up(&f, td_on(n, 5u));
            /* With Shift it makes the selection larger or smaller. */
            td_set(n, "one [two] three");
            f.mods = LNV_MOD_SHIFT;
            td_down(&f, td_at(n, 6u));
            TD_IS(n, "one [tw]o three");
            td_move(&f, td_at(n, 11u));
            TD_IS(n, "one [two thr]ee");
            td_up(&f, td_at(n, 11u));
            f.mods = 0u;
            /* The menu is for the selection, also with the other button down. */
            td_set(n, "one [two] three");
            td_event(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, LNV_BUTTON_RIGHT, 1u, td_on(n, 5u));
            td_step(&f, 16);
            TD_IS(n, "one [two] three");
            td_event(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, LNV_BUTTON_RIGHT, 1u, td_on(n, 5u));
            LNV_CHECK_EQ_U64(td_popups(&f), 1u);
            td_key(&f, LNV_KEY_ESCAPE, 0u);
            if ((flags & TD_NO_DRAG) != 0u) { /* there nothing waits */
                td_set(n, "one [two] three");
                td_down(&f, td_at(n, 5u));
                TD_IS(n, "one t|wo three");
                td_move(&f, td_at(n, 9u));
                TD_IS(n, "one t[wo t]hree");
                td_up(&f, td_at(n, 9u));
                TD_HEARD(&f, "");
                continue;
            }
            td_set(n, "one [two] three");
            td_down(&f, td_on(n, 5u));
            td_event(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, LNV_BUTTON_RIGHT, 1u, td_on(n, 5u));
            td_step(&f, 16);
            td_up(&f, td_on(n, 5u));
            TD_IS(n, "one [two] three");
            td_event(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, LNV_BUTTON_RIGHT, 1u, td_on(n, 5u));
            LNV_CHECK_EQ_U64(td_popups(&f), 1u);
            td_key(&f, LNV_KEY_ESCAPE, 0u);
            TD_HEARD(&f, "");
        }
        td_close(&f);
    }
}

/* ==== Within one control ====================================================================== */

static void test_move_within(void)
{
    uint32_t flags;
    for (flags = 0u; flags <= TD_FONT; ++flags) {
        TdUi f;
        TdNode *nodes[2];
        size_t i;
        if (!td_open(&f, flags)) return;
        nodes[0] = &f.a;
        nodes[1] = &f.area;
        for (i = 0u; i < 2u; ++i) {
            TdNode *n = nodes[i];
            LnvVec2 p;
            td_listen_drops(n);
            td_set(n, "one [two ]three");
            p = td_at(n, 13u);
            td_carry(n, 5u, p);
            LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->text_press.id, 0u);
            /* While it is over the text nothing has changed. */
            TD_IS(n, "one [two ]three");
            LNV_CHECK(td_is_target(n));
            LNV_CHECK((lnv_ui_get_node_(f.ui, n->node)->states & LNV_STATE_DRAGGED) == 0u);
            LNV_CHECK(td_ask(n)->text && td_ask(n)->text_at == 13u && td_ask(n)->action == LNV_DRAG_ACTION_MOVE);
            LNV_CHECK_NEAR(td_ask(n)->mark.w, 0.0f, 0.0f);
            LNV_CHECK(td_ask(n)->mark.h > 8.0f);
            LNV_CHECK_NEAR(td_ask(n)->mark.x + lnv_node_window_bounds(f.ui, n->node).x, p.x, 0.5f);
            td_up(&f, p);
            TD_IS(n, "one three[two ]");
            LNV_CHECK(!td_is_target(n) && !td_dragging(&f));
            LNV_CHECK(td_has_focus(n));
            TD_HEARD(&f, i == 0u ? "prepare(a) over(a move text/plain) drop(a move text/plain 'two ') change(a) finish(a move)"
                                 : "prepare(area) over(area move text/plain) drop(area move text/plain 'two ') change(area) finish(area move)");
            /* One step, with the selection. */
            td_undo(n);
            TD_IS(n, "one [two ]three");
            td_redo(n);
            TD_IS(n, "one three[two ]");
            td_undo(n);
            td_undo(n);
            TD_IS(n, "one [two ]three");
            /* To the left. */
            td_set(n, "one two [three]");
            td_drag(n, 10u, n, 1u);
            TD_IS(n, "o[three]ne two ");
            td_undo(n);
            TD_IS(n, "one two [three]");
            td_redo(n);
            TD_IS(n, "o[three]ne two ");
            /* And typing afterwards is a step of its own. */
            td_paste(n, "x");
            TD_IS(n, "ox|ne two ");
            td_undo(n);
            TD_IS(n, "o[three]ne two ");
            td_undo(n);
            TD_IS(n, "one two [three]");
            f.len = 0u;
        }
        td_close(&f);
    }
}

/* With the key for copying, which can be pressed or let go at any time. */
static void test_copy_within(void)
{
    TdUi f;
    TdNode *nodes[2];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.a;
    nodes[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        TdNode *n = nodes[i];
        LnvVec2 p;
        td_set(n, "one [two ]three");
        p = td_at(n, 0u);
        td_carry(n, 5u, p);
        LNV_CHECK_EQ_U64(td_ask(n)->action, LNV_DRAG_ACTION_MOVE);
#if defined(__APPLE__)
        f.mods = LNV_MOD_ALT;
#else
        f.mods = LNV_MOD_CTRL;
#endif
        td_move(&f, p);
        LNV_CHECK_EQ_U64(td_ask(n)->action, LNV_DRAG_ACTION_COPY);
        td_up(&f, p);
        TD_IS(n, "[two ]one two three");
        td_undo(n);
        TD_IS(n, "one [two ]three");
        td_undo(n);
        TD_IS(n, "one [two ]three");
        /* Right beside the original there is room for a second one; in it there is not. */
        td_drag(n, 5u, n, 4u);
        TD_IS(n, "one [two ]two three");
        td_undo(n);
        td_drag(n, 5u, n, 8u);
        TD_IS(n, "one two [two ]three");
        td_undo(n);
        f.len = 0u;
        td_drag(n, 5u, n, 6u);
        TD_IS(n, "one [two ]three");
        TD_HEARD(&f, i == 0u ? "prepare(a) finish(a none)" : "prepare(area) finish(area none)");
        f.mods = 0u;
    }
    td_close(&f);
}

/* Back to where it was: nothing happens, there is nothing to undo, and nobody is told that it was refused. */
static void test_drop_on_itself(void)
{
    static const uint32_t places[] = { 4u, 5u, 7u };
    TdUi f;
    TdNode *nodes[2];
    size_t i, k;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.a;
    nodes[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        TdNode *n = nodes[i];
        td_listen_drops(n);
        td_set(n, "one [two] three");
        for (k = 0u; k < 3u; ++k) {
            LnvVec2 p = td_at(n, places[k]);
            td_carry(n, 5u, td_at(n, 12u));
            td_move(&f, p);
            LNV_CHECK(td_is_target(n));
            LNV_CHECK((td_ask(n)->mark.h > 0.0f) == (places[k] != 5u)); /* no line in the text that is dragged */
            td_up(&f, p);
            TD_IS(n, "one [two] three");
            TD_HEARD(&f, i == 0u ? "prepare(a) over(a move text/plain) leave(a) finish(a none)"
                                 : "prepare(area) over(area move text/plain) leave(area) finish(area none)");
        }
        LNV_CHECK_EQ_U64(f.announced, 0u);
        td_undo(n);
        TD_IS(n, "one [two] three");
        TD_HEARD(&f, "");
    }
    /* Whatever takes text around the control does not get it either: it would be deleted here. */
    td_close(&f);
}

/* Escape, and the pointer let go where nothing takes text. */
static void test_cancelled(void)
{
    TdUi f;
    LnvVec2 p;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.a, "one [two] three");
    p = td_at(&f.a, 12u);
    td_carry(&f.a, 5u, p);
    td_key(&f, LNV_KEY_ESCAPE, 0u);
    LNV_CHECK(!td_dragging(&f));
    td_up(&f, p);
    TD_IS(&f.a, "one [two] three");
    TD_HEARD(&f, "prepare(a) finish(a none cancelled)");
    td_carry(&f.a, 5u, lnv_vec2(300.0f, 250.0f));
    td_up(&f, lnv_vec2(300.0f, 250.0f));
    TD_IS(&f.a, "one [two] three");
    TD_HEARD(&f, "prepare(a) finish(a none)");
    td_undo(&f.a);
    TD_IS(&f.a, "one [two] three");
    td_close(&f);
}

/* ==== Between controls ======================================================================== */

/* One step of undo on both sides, whatever the two are. */
static void test_move_between(void)
{
    TdUi f;
    TdNode *from, *to;
    int way;
    if (!td_open(&f, TD_FONT)) return;
    for (way = 0; way < 3; ++way) {
        from = way == 1 ? &f.area : &f.a;
        to = way == 0 ? &f.b : way == 1 ? &f.a : &f.area;
        td_set(from, "one [two ]three");
        td_set(to, "vi[er f]\xC3\xBCnf");
        td_carry(from, 5u, td_at(to, 3u));
        TD_IS(from, "one [two ]three");
        TD_IS(to, "vi[er f]\xC3\xBCnf");
        td_up(&f, td_at(to, 3u));
        TD_IS(from, "one |three");
        TD_IS(to, "vie[two ]r f\xC3\xBCnf");
        LNV_CHECK(td_has_focus(to));
        TD_HEARD(&f, way == 0 ? "prepare(a) change(b) change(a) finish(a move)"
                   : way == 1 ? "prepare(area) change(a) change(area) finish(area move)"
                              : "prepare(a) change(area) change(a) finish(a move)");
        td_undo(to);
        TD_IS(to, "vi[er f]\xC3\xBCnf");
        td_undo(to);
        TD_IS(to, "vi[er f]\xC3\xBCnf");
        td_undo(from);
        TD_IS(from, "one [two ]three");
        td_undo(from);
        TD_IS(from, "one [two ]three");
        td_redo(from);
        TD_IS(from, "one |three");
        td_redo(to);
        TD_IS(to, "vie[two ]r f\xC3\xBCnf");
    }
    /* Into one that is empty. */
    td_set(&f.b, "|");
    td_set(&f.a, "[one]");
    td_drag(&f.a, 1u, &f.b, 0u);
    TD_IS(&f.b, "[one]");
    TD_IS(&f.a, "|");
    td_close(&f);
}

/* Several lines into a control for one: they are joined, as pasting does it. That is all of the text, so the source goes. */
static void test_lines_into_a_field(void)
{
    TdUi f;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.area, "ein[s\nzwei\r\nd]rei");
    td_set(&f.b, "a|b");
    td_drag(&f.area, 6u, &f.b, 1u);
    TD_IS(&f.b, "a[szweid]b");
    TD_IS(&f.area, "ein|rei");
    td_undo(&f.area);
    TD_IS(&f.area, "ein[s\nzwei\r\nd]rei");
    td_set(&f.b, "a|b");
    td_paste(&f.b, "s\nzwei\r\nd");
    TD_IS(&f.b, "aszweid|b");
    /* A TextArea takes them as they are. */
    td_set(&f.a, "x");
    td_drag(&f.area, 6u, &f.area, 0u);
    TD_IS(&f.area, "[s\nzwei\r\nd]einrei");
    td_undo(&f.area);
    TD_IS(&f.area, "ein[s\nzwei\r\nd]rei");
    td_close(&f);
}

/* What does not fit is not lost: then the source keeps all of it. */
static void test_max_length(void)
{
    TdUi f;
    TdNode *to[2];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    to[0] = &f.b;
    to[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        LNV_CHECK_OK(lnv_node_set_int(f.ui, to[i]->node, LNV_PROP_MAX_LENGTH, 6));
        td_set(&f.a, "[\xC3\xA4" "bcd]ef");
        td_set(to[i], "12|34");
        td_drag(&f.a, 3u, to[i], 1u);
        TD_IS(to[i], "1[\xC3\xA4" "b]234");
        TD_IS(&f.a, "[\xC3\xA4" "bcd]ef");
        TD_HEARD(&f, i == 0u ? "prepare(a) change(b) finish(a copy)" : "prepare(a) change(area) finish(a copy)");
        td_undo(to[i]);
        TD_IS(to[i], "12|34");
        /* Full: nothing at all, and nothing to undo. */
        td_set(to[i], "12345|6");
        td_drag(&f.a, 3u, to[i], 1u);
        TD_IS(to[i], "12345|6");
        TD_IS(&f.a, "[\xC3\xA4" "bcd]ef");
        TD_HEARD(&f, "prepare(a) finish(a none)");
        td_undo(to[i]);
        TD_IS(to[i], "12345|6");
        /* A part of it goes in, and by chance the text goes on with what is missing. */
        td_set(&f.a, "[ab]");
        td_set(to[i], "|xb345");
        td_drag(&f.a, 0u, to[i], 1u);
        TD_IS(to[i], "x[a]b345");
        TD_IS(&f.a, "[ab]");
        td_set(&f.a, "[\xC3\xA4" "bcd]ef");
        /* Pasting does the same. */
        td_set(to[i], "1|234");
        td_paste(to[i], "\xC3\xA4" "bcd");
        TD_IS(to[i], "1\xC3\xA4" "b|234");
        /* In the control itself there are not more characters than before, even if there are too many. */
        LNV_CHECK_OK(lnv_node_set_int(f.ui, to[i]->node, LNV_PROP_MAX_LENGTH, 0));
        td_set(to[i], "123456[78]9");
        LNV_CHECK_OK(lnv_node_set_int(f.ui, to[i]->node, LNV_PROP_MAX_LENGTH, 6));
        td_drag(to[i], 7u, to[i], 1u);
        TD_IS(to[i], "1[78]234569");
        td_undo(to[i]);
        TD_IS(to[i], "123456[78]9");
        td_redo(to[i]);
        TD_IS(to[i], "1[78]234569");
    }
    td_close(&f);
}

static void td_shorten_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_set_string(self->f->ui, self->node, LNV_PROP_TEXT, "short"));
}

static void td_three_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    if (strlen(td_text(self)) > 3u) LNV_CHECK_OK(lnv_node_set_string(self->f->ui, self->node, LNV_PROP_TEXT, "ooo"));
}

static void td_destroy_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    lnv_node_destroy(self->f->ui, self->node);
}

static void td_destroy_a_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    lnv_node_destroy(self->f->ui, self->f->a.node);
}

static void td_change_a_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_set_string(self->f->ui, self->f->a.node, LNV_PROP_TEXT, "one TWO three"));
}

static const char *td_new_text;

static void td_new_text_hook(TdNode *self, LnvUiEvent *ev)
{
    const char *text = td_new_text;
    LNV_UNUSED(ev);
    td_new_text = NULL; /* once */
    if (text != NULL) LNV_CHECK_OK(lnv_node_set_string(self->f->ui, self->node, LNV_PROP_TEXT, text));
}

/* onDrop gives the control another text and leaves the insertion to it: the place where it was let go can be outside of that text, or
 * in the middle of a character. */
static void test_other_text_in_drop(void)
{
    static const struct {
        bool own;                /* the text is of the control itself */
        const char *before;
        uint32_t at;
        const char *text, *after, *source;
    } cases[] = {
        { false, "one two three|", 13u, "\xC3\xA9\xE6\xBC\xA2", "\xC3\xA9\xE6\xBC\xA2[two]", "x|y" },
        { false, "ab\xE6\xBC\xA2\xE6\xBC\xA2|", 5u, "\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2", "\xE6\xBC\xA2[two]\xE6\xBC\xA2\xE6\xBC\xA2", "x|y" },
        { false, "one two three|", 13u, "", "[two]", "x|y" },
        { true, "one [two] three", 13u, "one two x", "one  x[two]", NULL },
        { true, "one [two] three", 11u, "one two\xE6\xBC\xA2\xE6\xBC\xA2", "one \xE6\xBC\xA2[two]\xE6\xBC\xA2", NULL },
        { true, "one [two] three", 13u, "one two", "one [two]", NULL },
    };
    size_t i, k;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        TdUi f;
        TdNode *to[2];
        if (!td_open(&f, TD_FONT)) return;
        to[0] = &f.b;
        to[1] = &f.area;
        for (k = 0u; k < 2u; ++k) {
            td_set(&f.a, "x[two]y");
            td_set(to[k], cases[i].before);
            td_listen_drops(to[k]);
            to[k]->hook = td_new_text_hook;
            to[k]->hook_in = LNV_UI_EVENT_DROP;
            td_new_text = cases[i].text;
            if (cases[i].own) td_drag(to[k], 5u, to[k], cases[i].at);
            else td_drag(&f.a, 2u, to[k], cases[i].at);
            LNV_CHECK(td_new_text == NULL);
            TD_IS(to[k], cases[i].after);
            if (cases[i].source != NULL) TD_IS(&f.a, cases[i].source);
        }
        td_close(&f);
    }
}

static LnvNode td_locked;
static LnvPropId td_lock;

static void td_lock_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_set_bool(self->f->ui, td_locked, td_lock, td_lock == LNV_PROP_READ_ONLY));
}

/* While the text is on its way its source is locked, say because the application is saving: nothing is taken out of it any more. */
static void test_source_is_locked(void)
{
    static const LnvPropId props[] = { LNV_PROP_READ_ONLY, LNV_PROP_ENABLED };
    size_t i, k;
    for (i = 0u; i < 2u; ++i) {
        for (k = 0u; k < 2u; ++k) {
            TdUi f;
            TdNode *from;
            if (!td_open(&f, TD_FONT)) return;
            from = k == 0u ? &f.a : &f.area;
            td_set(from, "one [two] three");
            td_set(&f.b, "x|y");
            td_locked = from->node;
            td_lock = props[i];
            f.b.hook = td_lock_hook;
            f.b.hook_in = LNV_UI_EVENT_CHANGE;
            td_drag(from, 5u, &f.b, 1u);
            TD_IS(from, "one [two] three");
            TD_IS(&f.b, "x[two]y");
            td_close(&f);
        }
    }
}

/* Longer text whose characters are of three bytes each, somewhere in the middle and at both ends. */
static void test_long_selection(void)
{
    static const uint32_t places[] = { 0u, 3u, 72u, 75u, 78u, 81u, 84u, 87u };
    TdUi f;
    TdNode *nodes[2];
    char text[] = "\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2"
                  "\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2"
                  "\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2\xE6\xBC\xA2";
    size_t i, k;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.a;
    nodes[1] = &f.area;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.a.node, LNV_PROP_WIDTH, lnv_length_dp(380.0f)));
    for (i = 0u; i < 2u; ++i) {
        LNV_CHECK_OK(lnv_node_set_float(f.ui, nodes[i]->node, LNV_PROP_FONT_SIZE, 8.0f));
        td_set(nodes[i], text);
        for (k = 0u; k < sizeof(places) / sizeof(places[0]); ++k) {
            td_select(nodes[i], 0u, (uint32_t)sizeof(text) - 1u);
            LNV_CHECK(td_grabs(nodes[i], td_on(nodes[i], places[k])));
        }
    }
    td_close(&f);
}

/* A handler of the application changes the text that has just been dropped, or one of the two controls goes: the source deletes only
 * what is somewhere else now, and only what has been dragged. */
static void test_changed_by_handlers(void)
{
    static const struct {
        void (*hook)(TdNode *self, LnvUiEvent *ev);
        const char *a, *b;
    } cases[] = {
        { td_shorten_hook, "one [two] three", "short|" },
        { td_destroy_hook, "one [two] three", NULL },
        { td_destroy_a_hook, NULL, "x[two]y" },
        { td_change_a_hook, "one [TWO] three", "x[two]y" },
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        TdUi f;
        if (!td_open(&f, TD_FONT)) return;
        td_set(&f.a, "one [two] three");
        td_set(&f.b, "x|y");
        f.b.hook = cases[i].hook;
        f.b.hook_in = LNV_UI_EVENT_CHANGE;
        td_drag(&f.a, 5u, &f.b, 1u);
        if (cases[i].a != NULL) TD_IS(&f.a, cases[i].a);
        else LNV_CHECK(lnv_ui_get_node_(f.ui, f.a.node) == NULL);
        if (cases[i].b == NULL) LNV_CHECK(lnv_ui_get_node_(f.ui, f.b.node) == NULL);
        else if (i == 0u) LNV_CHECK(strcmp(td_text(&f.b), "short") == 0);
        else TD_IS(&f.b, cases[i].b);
        LNV_CHECK(!td_dragging(&f));
        td_close(&f);
    }
}

static void td_lines_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    if (strchr(td_text(self), '\n') != NULL) LNV_CHECK_OK(lnv_node_set_string(self->f->ui, self->node, LNV_PROP_TEXT, "xaby"));
}

static void td_disable_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_set_bool(self->f->ui, self->node, LNV_PROP_ENABLED, false));
}

/* A line break that a TextArea has lost is a loss, and one that has been disabled by onDrop gets nothing. */
static void test_more_handlers(void)
{
    TdUi f;
    LnvDropReply reply;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.area, "x|y");
    f.area.hook = td_lines_hook;
    f.area.hook_in = LNV_UI_EVENT_CHANGE;
    f.mods = TD_MOVES; /* the other program would delete it */
    reply = td_foreign(&f, td_at(&f.area, 1u), "a\nb", LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE);
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
    f.mods = 0u;
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    td_listen_drops(&f.b);
    f.b.hook = td_disable_hook;
    f.b.hook_in = LNV_UI_EVENT_DROP;
    td_drag(&f.a, 5u, &f.b, 1u);
    LNV_CHECK(strcmp(td_text(&f.b), "xy") == 0);
    TD_IS(&f.a, "one [two] three");
    td_close(&f);
}

/* The application has a limit of its own, and the text that is left looks as if the dragged one were in it. */
static void test_limit_of_a_handler(void)
{
    TdUi f;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.a, "[o]ne");
    td_set(&f.b, "o|oo");
    f.b.hook = td_three_hook;
    f.b.hook_in = LNV_UI_EVENT_CHANGE;
    td_drag(&f.a, 0u, &f.b, 1u);
    LNV_CHECK(strcmp(td_text(&f.b), "ooo") == 0);
    TD_IS(&f.a, "[o]ne");
    f.b.hook = NULL;
    td_close(&f);
}

/* ==== Who takes nothing ======================================================================= */

static void test_who_takes_nothing(void)
{
    static const LnvPropId props[] = { LNV_PROP_READ_ONLY, LNV_PROP_PASSWORD, LNV_PROP_ENABLED, LNV_PROP_TEXT_DRAG };
    size_t i;
    for (i = 0u; i < 4u; ++i) {
        TdUi f;
        LnvVec2 p;
        const bool value = props[i] == LNV_PROP_READ_ONLY || props[i] == LNV_PROP_PASSWORD;
        if (!td_open(&f, TD_FONT)) return;
        td_listen_drops(&f.b);
        td_set(&f.a, "one [two] three");
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.b.node, LNV_PROP_TEXT, "xy"));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, props[i], value));
        td_step(&f, 16);
        p = lnv_vec2(30.0f, 75.0f);
        td_carry(&f.a, 5u, p);
        LNV_CHECK(!td_is_target(&f.b) && !td_asked(&f.b));
        td_up(&f, p);
        LNV_CHECK(strcmp(td_text(&f.b), "xy") == 0);
        TD_IS(&f.a, "one [two] three");
        TD_HEARD(&f, "prepare(a) finish(a none)");
        LNV_CHECK_EQ_U64(f.announced, 1u);
        LNV_CHECK(strcmp(f.said, "Cannot drop here") == 0);
        /* It can become so while the text is over it. */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, props[i], !value));
        td_step(&f, 16);
        td_carry(&f.a, 5u, p);
        LNV_CHECK(td_is_target(&f.b));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, props[i], value));
        td_step(&f, 16);
        LNV_CHECK(!td_is_target(&f.b));
        td_up(&f, p);
        LNV_CHECK(strcmp(td_text(&f.b), "xy") == 0);
        TD_HEARD(&f, "prepare(a) over(b move text/plain) leave(b) finish(a none)");
        td_close(&f);
    }
}

/* What is around a control that takes no text is asked, as always; it is not when the text comes from that control. */
static void test_around_the_control(void)
{
    TdUi f;
    TdNode panel;
    if (!td_open(&f, TD_FONT)) return;
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.board, LNV_PROP_DROP_TYPES, "text/plain"));
    memset(&panel, 0, sizeof(panel));
    panel.f = &f;
    panel.name = "panel";
    panel.node = f.board;
    td_listen_drops(&panel);
    td_listen(&panel, LNV_UI_EVENT_DRAG_PREPARE);
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    /* The selection is dragged, not the panel, which is not even asked. */
    td_carry(&f.a, 5u, td_at(&f.b, 1u));
    TD_HEARD(&f, "prepare(a) over(panel move text/plain) leave(panel)");
    td_up(&f, td_at(&f.b, 1u));
    TD_IS(&f.b, "x[two]y");
    TD_HEARD(&f, "change(b) change(a) finish(a move)");
    td_set(&f.a, "one [two] three");
    td_drag(&f.a, 5u, &f.a, 5u);
    TD_IS(&f.a, "one [two] three");
    td_up(&f, td_at(&f.a, 5u));
    f.len = 0u;
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, LNV_PROP_READ_ONLY, true));
    td_carry(&f.a, 5u, td_at(&f.b, 1u));
    td_up(&f, td_at(&f.b, 1u));
    TD_IS(&f.a, "one | three"); /* the panel has taken it */
    f.log[f.len] = '\0';
    LNV_CHECK(strstr(f.log, "drop(panel move text/plain 'two')") != NULL);
    td_close(&f);
}

/* A field that is read only gives copies; one with a password gives nothing, and one with textDrag = false neither. */
static void test_who_gives_what(void)
{
    TdUi f;
    LnvVec2 p;
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.b, "x|y");
    for (i = 0u; i < 2u; ++i) {
        TdNode *n = i == 0u ? &f.a : &f.area;
        td_set(n, "one [two] three");
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, n->node, LNV_PROP_READ_ONLY, true));
        td_carry(n, 5u, td_at(&f.b, 1u));
        LNV_CHECK_EQ_U64(td_ask(&f.b)->allowed, LNV_DRAG_ACTION_COPY);
        f.mods = TD_MOVES; /* "move" where it is possible */
        td_move(&f, td_at(&f.b, 1u));
        LNV_CHECK_EQ_U64(td_ask(&f.b)->action, LNV_DRAG_ACTION_COPY);
        td_up(&f, td_at(&f.b, 1u));
        f.mods = 0u;
        TD_IS(&f.b, "x[two]y");
        TD_IS(n, "one [two] three");
        /* It takes nothing, from itself neither. */
        td_drag(n, 5u, n, 0u);
        TD_IS(n, "one [two] three");
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, n->node, LNV_PROP_READ_ONLY, false));
        td_set(&f.b, "x|y");
    }
    for (i = 0u; i < 2u; ++i) {
        td_set(&f.a, "one [two] three");
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.a.node, i == 0u ? LNV_PROP_PASSWORD : LNV_PROP_TEXT_DRAG, i == 0u));
        td_step(&f, 16);
        p = lnv_vec2(lnv_node_window_bounds(f.ui, f.a.node).x + 40.0f, 25.0f);
        td_down(&f, p);
        td_move(&f, lnv_vec2(p.x + 20.0f, p.y));
        LNV_CHECK(!td_dragging(&f));
        td_up(&f, lnv_vec2(p.x + 20.0f, p.y));
        TD_HEARD(&f, ""); /* and nobody is asked */
        LNV_CHECK(strcmp(td_text(&f.b), "xy") == 0);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.a.node, i == 0u ? LNV_PROP_PASSWORD : LNV_PROP_TEXT_DRAG, i != 0u));
        td_step(&f, 16);
        if (i == 1u) { /* it has selected from the press on */
            uint32_t lo, hi;
            td_selection(&f.a, &lo, &hi);
            LNV_CHECK(hi > lo && !(lo == 4u && hi == 7u));
        }
    }
    td_close(&f);
}

/* ==== The application ========================================================================= */

/* What the application drags has a text for others as well, perhaps the title of a song. A text control takes that, but the song stays:
 * nobody has moved it anywhere. Unless the application says that it may go. */
static void test_drags_of_the_application(void)
{
    static const struct {
        LnvDragAction allowed;
        LnvUiDragFlags flags;
        LnvKeyMods mods;
        const char *heard, *text;
    } cases[] = {
        { LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE, 0u, 0u, "over(b copy text/plain) drop(b copy text/plain 'song') change(b) finish(card copy)",
          "x[song]y" },
        { LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE, 0u, TD_MOVES,
          "over(b copy text/plain) drop(b copy text/plain 'song') change(b) finish(card copy)", "x[song]y" },
        { LNV_DRAG_ACTION_MOVE, 0u, 0u, "finish(card none)", "x|y" },
        { LNV_DRAG_ACTION_LINK, 0u, 0u, "finish(card none)", "x|y" },
        { LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE, LNV_UI_DRAG_MOVE_OUT, 0u,
          "over(b move text/plain) drop(b move text/plain 'song') change(b) finish(card move remove)", "x[song]y" },
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        TdUi f;
        TdNode card;
        LnvVec2 p;
        if (!td_open(&f, TD_FONT)) return;
        td_add(&f, &card, LNV_WIDGET_PANEL, "card", lnv_rect(300.0f, 10.0f, 40.0f, 40.0f));
        td_set(&f.a, "[t]");
        td_carry(&f.a, 0u, lnv_vec2(300.0f, 250.0f)); /* one of text before it, which has other rules */
        td_up(&f, lnv_vec2(300.0f, 250.0f));
        card.starts = true;
        card.desc.text = "song";
        card.desc.allowed = cases[i].allowed;
        card.desc.flags = cases[i].flags;
        td_set(&f.b, "x|y");
        td_listen_drops(&f.b);
        p = td_at(&f.b, 1u);
        td_down(&f, lnv_vec2(310.0f, 20.0f));
        f.mods = cases[i].mods;
        td_move(&f, lnv_vec2(310.0f, 100.0f));
        TD_HEARD(&f, "prepare(card)");
        td_move(&f, p);
        if (td_asked(&f.b)) LNV_CHECK((td_ask(&f.b)->allowed & LNV_DRAG_ACTION_MOVE) == (cases[i].flags != 0u ? LNV_DRAG_ACTION_MOVE : 0u));
        LNV_CHECK(td_is_target(&f.b) == (cases[i].text[1] == '['));
        td_up(&f, p);
        TD_HEARD(&f, cases[i].heard);
        TD_IS(&f.b, cases[i].text);
        td_close(&f);
    }
}

static void td_append_hook(TdNode *self, LnvUiEvent *ev)
{
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    LNV_CHECK_OK(lnv_node_set_string_n(self->f->ui, self->node, LNV_PROP_TEXT, (const char *)a->data, a->data_size));
}

/* The application is asked first, and the control does the rest if it has not answered. */
static void test_handlers_of_the_application(void)
{
    TdUi f;
    if (!td_open(&f, TD_FONT)) return;
    td_listen_drops(&f.b);
    /* It has only looked. */
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    td_drag(&f.a, 5u, &f.b, 1u);
    TD_IS(&f.b, "x[two]y");
    TD_HEARD(&f, "prepare(a) over(b move text/plain) drop(b move text/plain 'two') change(b) change(a) finish(a move)");
    /* It has done it, and has said so. */
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    f.b.handles_drop = true;
    f.b.hook = td_append_hook;
    f.b.hook_in = LNV_UI_EVENT_DROP;
    td_drag(&f.a, 5u, &f.b, 1u);
    LNV_CHECK(strcmp(td_text(&f.b), "two") == 0);
    TD_IS(&f.a, "one | three");
    TD_HEARD(&f, "prepare(a) over(b move text/plain) drop(b move text/plain 'two') change(a) finish(a move)");
    f.b.handles_drop = false;
    f.b.hook = NULL;
    /* It changes what is done. */
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    f.b.answers = true;
    f.b.answer = LNV_DRAG_ACTION_COPY;
    td_drag(&f.a, 5u, &f.b, 1u);
    TD_IS(&f.b, "x[two]y");
    TD_IS(&f.a, "one [two] three");
    TD_HEARD(&f, "prepare(a) over(b move text/plain) drop(b copy text/plain 'two') change(b) finish(a copy)");
    /* It wants none of it: no line follows the pointer. */
    td_set(&f.b, "x|y");
    f.b.answer = LNV_DRAG_ACTION_NONE;
    f.b.handles_over = true;
    td_carry(&f.a, 5u, td_at(&f.b, 1u));
    LNV_CHECK(!td_is_target(&f.b) && lnv_uidrag_get_(f.ui)->target.id == 0u);
    td_up(&f, td_at(&f.b, 1u));
    TD_IS(&f.b, "x|y");
    TD_IS(&f.a, "one [two] three");
    TD_HEARD(&f, "prepare(a) over(b move text/plain) leave(b) finish(a none)");
    td_close(&f);
}

/* dropTypes names the type, and somebody hears onDrop: then the text is up to the application, as with any control. */
static void test_drop_types_of_the_application(void)
{
    TdUi f;
    LnvValue actions;
    if (!td_open(&f, TD_FONT)) return;
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.b.node, LNV_PROP_DROP_TYPES, "text/plain"));
    /* Nobody does. */
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    td_drag(&f.a, 5u, &f.b, 1u);
    TD_IS(&f.b, "x[two]y");
    td_listen_drops(&f.b);
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    td_carry(&f.a, 5u, td_at(&f.b, 1u));
    LNV_CHECK(td_asked(&f.b) && !td_ask(&f.b)->text); /* all of it is highlighted */
    td_up(&f, td_at(&f.b, 1u));
    TD_IS(&f.b, "x|y");
    TD_IS(&f.a, "one | three");
    TD_HEARD(&f, "prepare(a) over(b move text/plain) drop(b move text/plain 'two') change(a) finish(a move)");
    /* Also without textDrag, and when it can only be read. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, LNV_PROP_TEXT_DRAG, false));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, LNV_PROP_READ_ONLY, true));
    td_set(&f.a, "one [two] three");
    td_drag(&f.a, 5u, &f.b, 1u);
    TD_HEARD(&f, "prepare(a) over(b move text/plain) drop(b move text/plain 'two') change(a) finish(a move)");
    /* Another type, and text is still for the control. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, LNV_PROP_TEXT_DRAG, true));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, LNV_PROP_READ_ONLY, false));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.b.node, LNV_PROP_DROP_TYPES, "text/uri-list"));
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    td_drag(&f.a, 5u, &f.b, 1u);
    TD_IS(&f.b, "x[two]y");
    /* Only copies, by property. */
    memset(&actions, 0, sizeof(actions));
    actions.type = LNV_VALUE_FLAGS;
    actions.u.bits = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_node_set(f.ui, f.b.node, LNV_PROP_DROP_ACTIONS, &actions));
    td_set(&f.a, "one [two] three");
    td_set(&f.b, "x|y");
    td_drag(&f.a, 5u, &f.b, 1u);
    TD_IS(&f.b, "x[two]y");
    TD_IS(&f.a, "one [two] three");
    td_close(&f);
}

/* onDragPrepare at the control: the application can keep the text where it is, or drag something else. */
static void test_prepare(void)
{
    TdUi f;
    LnvVec2 p;
    if (!td_open(&f, TD_FONT)) return;
    /* Then the press is one like any other, and selects from where it was. */
    td_set(&f.a, "one [two] three");
    f.a.handles_prepare = true;
    td_down(&f, td_at(&f.a, 5u));
    td_move(&f, td_at(&f.a, 9u));
    LNV_CHECK(!td_dragging(&f));
    TD_IS(&f.a, "one t[wo t]hree");
    td_move(&f, td_at(&f.a, 11u));
    TD_IS(&f.a, "one t[wo thr]ee");
    td_up(&f, td_at(&f.a, 11u));
    TD_HEARD(&f, "prepare(a)");
    td_set(&f.area, "one [two] three");
    f.area.handles_prepare = true;
    td_down(&f, td_at(&f.area, 5u));
    td_move(&f, td_at(&f.area, 9u));
    TD_IS(&f.area, "one t[wo t]hree");
    td_up(&f, td_at(&f.area, 9u));
    TD_HEARD(&f, "prepare(area)");
    f.a.handles_prepare = false;
    /* What the application drags is its own business: nothing is deleted for it. */
    td_set(&f.a, "one [two] three");
    f.a.starts = true;
    f.a.desc.text = "2";
    f.a.desc.flags = LNV_UI_DRAG_MOVE_OUT;
    td_set(&f.b, "x|y");
    p = td_at(&f.b, 1u);
    td_carry(&f.a, 5u, p);
    td_up(&f, p);
    TD_IS(&f.b, "x[2]y");
    TD_IS(&f.a, "one [two] three");
    TD_HEARD(&f, "prepare(a) change(b) finish(a move remove)");
    td_close(&f);
}

/* ==== Other programs ========================================================================== */

typedef struct TdHost {
    LnvDataOffer offer;
    void *session;
    LnvDragAction allowed;
    uint32_t started;
    LnvVec2 size, hotspot;       /* of the picture */
    LnvUi *ui;
} TdHost;

static void td_host_prepare(void *user, LnvViewportId viewport)
{
    TdHost *h = (TdHost *)user;
    LNV_UNUSED(viewport);
    LNV_CHECK_OK(lnv_ui_draw_drag_image(h->ui, NULL, &h->size, &h->hotspot));
}

static LnvResult td_host_start(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed, void *session,
                               uint64_t *out_drag_id)
{
    TdHost *h = (TdHost *)user;
    LNV_UNUSED(viewport);
    h->offer = *offer;
    h->allowed = allowed;
    h->session = session;
    *out_drag_id = ++h->started;
    return LNV_OK;
}

static void td_host_cancel(void *user, uint64_t drag_id)
{
    LNV_UNUSED(user);
    LNV_UNUSED(drag_id);
}

static LnvUiDragHost td_host(TdHost *h)
{
    LnvUiDragHost host = lnv_ui_drag_host_default();
    memset(h, 0, sizeof(*h));
    host.user = h;
    host.prepare = td_host_prepare;
    host.start = td_host_start;
    host.cancel = td_host_cancel;
    return host;
}

static LnvDropReply td_over(TdUi *f, TdHost *h, LnvDropPhase phase, LnvVec2 at)
{
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    in.phase = phase;
    in.position = at;
    in.allowed = h->allowed;
    in.types = h->offer.types;
    in.type_count = h->offer.type_count;
    in.session = h->session;
    LNV_CHECK_OK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply));
    return reply;
}

static void td_finished(TdUi *f, TdHost *h, LnvDragAction action)
{
    LnvDragOutEventData end;
    memset(&end, 0, sizeof(end));
    end.drag_id = h->started;
    end.action = action;
    end.accepted = action != LNV_DRAG_ACTION_NONE;
    end.dropped = true;
    end.remove_source = action == LNV_DRAG_ACTION_MOVE; /* a program that takes no notice of what it may do */
    LNV_CHECK_OK(lnv_ui_drag_out_finished(f->ui, &end));
    h->offer.release(h->offer.user);
}

/* Others get a copy, and nothing happens to the text here. Another window of the program moves it, and so does this one when the drag
 * comes back. */
static void test_out_of_the_window(void)
{
    TdUi f, g;
    TdHost h;
    LnvUiDragHost host = td_host(&h);
    LnvDropReply reply;
    LnvStrBuf buf;
    if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
    h.ui = f.ui;
    td_set(&f.a, "one [two] three");
    td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
    LNV_CHECK_EQ_U64(h.started, 1u);
    LNV_CHECK(h.size.x > 10.0f && h.size.y > 10.0f && h.hotspot.x >= 0.0f && h.hotspot.y >= 0.0f);
    LNV_CHECK_EQ_U64(h.allowed, LNV_DRAG_ACTION_COPY);
    LNV_CHECK(h.offer.type_count == 1u && strcmp(h.offer.types[0], "text/plain") == 0);
    lnv_strbuf_init(&buf, lnv_default_allocator());
    LNV_CHECK_OK(h.offer.provide(h.offer.user, "text/plain", &buf));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&buf), "two") == 0);
    lnv_strbuf_destroy(&buf);
    td_finished(&f, &h, LNV_DRAG_ACTION_MOVE);
    TD_IS(&f.a, "one [two] three");
    TD_HEARD(&f, "prepare(a) finish(a move external)");
    td_up(&f, lnv_vec2(500.0f, 20.0f));

    /* The other window. */
    td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
    td_set(&g.b, "x|y");
    reply = td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 1u));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
    reply = td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 1u));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
    TD_IS(&g.b, "x[two]y");
    td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
    TD_IS(&f.a, "one | three");
    TD_HEARD(&f, "prepare(a) change(a) finish(a move)");
    td_undo(&f.a);
    TD_IS(&f.a, "one [two] three");
    td_up(&f, lnv_vec2(500.0f, 20.0f));

    /* Back into the same control: one step. */
    f.len = 0u;
    td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
    reply = td_over(&f, &h, LNV_DROP_PHASE_OVER, td_at(&f.a, 5u));
    LNV_CHECK(td_ask(&f.a)->text && td_ask(&f.a)->mark.h <= 0.0f);
    reply = td_over(&f, &h, LNV_DROP_PHASE_DROP, td_at(&f.a, 0u));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
    TD_IS(&f.a, "[two]one  three");
    td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
    TD_IS(&f.a, "[two]one  three");
    td_undo(&f.a);
    TD_IS(&f.a, "one [two] three");
    td_up(&f, lnv_vec2(500.0f, 20.0f));

    /* And onto itself: that is no drop. */
    td_listen_drops(&f.a);
    f.len = 0u;
    td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
    reply = td_over(&f, &h, LNV_DROP_PHASE_DROP, td_at(&f.a, 5u));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    td_finished(&f, &h, LNV_DRAG_ACTION_NONE);
    TD_IS(&f.a, "one [two] three");
    TD_HEARD(&f, "prepare(a) over(a move text/plain) leave(a) over(a move text/plain) leave(a) finish(a none)");
    td_close(&f);
    td_close(&g);
}

static void td_foreign_leaves(TdUi *f)
{
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    in.phase = LNV_DROP_PHASE_LEAVE;
    LNV_CHECK_OK(lnv_ui_drop_input(f->ui, LNV_VIEWPORT_MAIN, &in, &reply));
}

static void test_from_other_programs(void)
{
    TdUi f;
    TdNode *nodes[2];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.a;
    nodes[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        TdNode *n = nodes[i];
        LnvDropReply reply;
        td_set(n, "one [two] three");
        td_focus(&f.b);
        /* The line follows the pointer, and what the control had stays: when the drag leaves nothing has happened. */
        reply = td_foreign(&f, td_at(n, 1u), NULL, LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
        LNV_CHECK_EQ_U64(reply.type, 1u);
        LNV_CHECK_EQ_U64(td_ask(n)->text_at, 1u);
        (void)td_foreign(&f, td_at(n, 6u), NULL, LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE);
        LNV_CHECK_EQ_U64(td_ask(n)->text_at, 6u);
        LNV_CHECK(td_ask(n)->mark.h > 0.0f); /* this is not its own text */
        td_step(&f, 16);
        TD_IS(n, "one [two] three");
        td_foreign_leaves(&f);
        td_step(&f, 16);
        TD_IS(n, "one [two] three");
        LNV_CHECK(!td_is_target(n) && td_has_focus(&f.b));
        TD_HEARD(&f, "");
        reply = td_foreign(&f, td_at(n, 6u), "sch\xC3\xB6n", LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
        td_step(&f, 16);
        TD_IS(n, "one tw[sch\xC3\xB6n]o three");
        LNV_CHECK(td_has_focus(n));
        TD_HEARD(&f, i == 0u ? "change(a)" : "change(area)");
        td_undo(n);
        TD_IS(n, "one [two] three");
        td_redo(n);
        TD_IS(n, "one tw[sch\xC3\xB6n]o three");
        /* That program deletes its text if it is asked to: only when all of it is here. */
        LNV_CHECK_OK(lnv_node_set_int(f.ui, n->node, LNV_PROP_MAX_LENGTH, 4));
        td_set(n, "|ab");
        f.mods = TD_MOVES;
        reply = td_foreign(&f, td_at(n, 1u), "12", LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
        TD_IS(n, "a[12]b");
        td_set(n, "|ab");
        /* A source that has not allowed a copy does not hear of one. */
        td_set(n, "|ab");
        reply = td_foreign(&f, td_at(n, 1u), "123", LNV_DRAG_ACTION_MOVE);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
        TD_IS(n, "a[12]b");
        td_set(n, "|ab");
        reply = td_foreign(&f, td_at(n, 1u), "12", LNV_DRAG_ACTION_MOVE);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_MOVE);
        td_set(n, "|ab");
        reply = td_foreign(&f, td_at(n, 1u), "123", LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_COPY);
        TD_IS(n, "a[12]b");
        f.mods = 0u;
        /* Nothing, and what is no text. */
        f.len = 0u;
        reply = td_foreign(&f, td_at(n, 1u), "", LNV_DRAG_ACTION_COPY);
        LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
        TD_IS(n, "a[12]b");
        TD_HEARD(&f, "");
        td_set(n, "|ab");
        (void)td_foreign(&f, td_at(n, 1u), "\xFF\xC3", LNV_DRAG_ACTION_COPY);
        LNV_CHECK(lnv_utf8_validate(td_text(n), strlen(td_text(n)), NULL));
    }
    td_close(&f);
}

/* The content did not come: no text, no focus. And a type that is no text is not for the control. */
static void test_from_other_programs_failed(void)
{
    static const char *const types[] = { "text/plain", "image/png" };
    TdUi f;
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.a, "x|y");
    td_focus(&f.b);
    in.phase = LNV_DROP_PHASE_DROP;
    in.position = td_at(&f.a, 1u);
    in.allowed = LNV_DRAG_ACTION_COPY;
    in.types = types;
    in.type_count = 1u;
    in.type = types[0];
    in.result = LNV_ERR_IO;
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    TD_IS(&f.a, "x|y");
    LNV_CHECK(td_has_focus(&f.b));
    in.phase = LNV_DROP_PHASE_OVER;
    in.types = types + 1;
    in.type = NULL;
    in.result = LNV_OK;
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.action, LNV_DRAG_ACTION_NONE);
    LNV_CHECK(!td_is_target(&f.a));
    td_foreign_leaves(&f);
    td_close(&f);
}

static void td_html_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_ui_drop_accept(self->f->ui, LNV_DRAG_ACTION_COPY, "text/html"));
}

static LnvResult td_provide_html(void *user, const char *type, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    return lnv_strbuf_append(out, strcmp(type, "text/html") == 0 ? lnv_str_make("<i>s</i>", 8u) : lnv_str_make("s", 1u));
}

/* The application asks for another type of the same drag: it is not inserted as if it were text. */
static void test_another_type(void)
{
    static const char *const types[] = { "text/html", "text/plain" };
    TdUi f;
    TdNode card;
    LnvDataOffer offer = lnv_data_offer_default();
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.a, "x|y");
    td_listen_drops(&f.a);
    f.a.hook = td_html_hook;
    f.a.hook_in = LNV_UI_EVENT_DRAG_OVER;
    in.phase = LNV_DROP_PHASE_OVER;
    in.position = td_at(&f.a, 1u);
    in.allowed = LNV_DRAG_ACTION_COPY;
    in.types = types;
    in.type_count = 2u;
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_U64(reply.type, 0u);
    in.phase = LNV_DROP_PHASE_DROP;
    in.type = types[0];
    in.data = (const uint8_t *)"<b>z</b>";
    in.data_size = 8u;
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    TD_IS(&f.a, "x|y");
    TD_HEARD(&f, "over(a copy text/plain) drop(a copy text/html '<b>z</b>')");
    /* Also when it comes from here. */
    td_add(&f, &card, LNV_WIDGET_PANEL, "card", lnv_rect(300.0f, 10.0f, 40.0f, 40.0f));
    offer.types = types;
    offer.type_count = 2u;
    offer.provide = td_provide_html;
    card.starts = true;
    card.desc.offer = &offer;
    td_down(&f, lnv_vec2(310.0f, 20.0f));
    td_move(&f, lnv_vec2(310.0f, 100.0f));
    td_move(&f, td_at(&f.a, 1u));
    td_up(&f, td_at(&f.a, 1u));
    TD_IS(&f.a, "x|y");
    f.len = 0u;
    td_down(&f, lnv_vec2(310.0f, 20.0f));
    td_move(&f, lnv_vec2(310.0f, 100.0f));
    td_event(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, td_at(&f.a, 1u)); /* asked and let go at once */
    td_up(&f, td_at(&f.a, 1u));
    TD_IS(&f.a, "x|y");
    TD_HEARD(&f, "prepare(card) over(a copy text/plain) drop(a copy text/html '<i>s</i>') finish(card copy)");
    f.a.hook = NULL;
    td_down(&f, lnv_vec2(310.0f, 20.0f));
    td_move(&f, lnv_vec2(310.0f, 100.0f));
    td_move(&f, td_at(&f.a, 1u));
    td_up(&f, td_at(&f.a, 1u));
    TD_IS(&f.a, "x[s]y");
    td_close(&f);
}

/* ==== Scrolling =============================================================================== */

static uint32_t td_first_line_seen(TdNode *n)
{
    LnvRect r;
    uint32_t at = 0u, line = 0u;
    const char *text = td_text(n);
    while (text[at] != '\0' && !td_char(n, at, &r)) {
        const char *end = strchr(text + at, '\n');
        if (end == NULL) break;
        at = (uint32_t)(end - text) + 1u;
        line++;
    }
    return line;
}

/* At the edges the text moves below the pointer, and the line with it. */
static void test_edge_scroll(void)
{
    TdUi f;
    char text[512];
    LnvRect box, r;
    size_t len = 0u, before;
    int i;
    if (!td_open(&f, TD_FONT | TD_GPU)) return;
    for (i = 0; i < 30 && len + 16u < sizeof(text); ++i) {
        const int n = snprintf(text + len, sizeof(text) - len, "zeile %02d\n", i);
        if (n < 0 || (size_t)n >= sizeof(text) - len) break;
        len += (size_t)n;
    }
    LNV_CHECK(i == 30);
    td_set(&f.a, "[xy]z");
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.area.node, LNV_PROP_TEXT, text));
    td_step(&f, 16);
    box = lnv_node_window_bounds(f.ui, f.area.node);
    td_carry(&f.a, 0u, lnv_vec2(box.x + 30.0f, box.y + box.h - 3.0f));
    before = td_ask(&f.area)->text_at;
    LNV_CHECK_EQ_U64(td_first_line_seen(&f.area), 0u);
    for (i = 0; i < 60; ++i) {
        td_step(&f, 16); /* the pointer rests */
        LNV_CHECK(td_ask(&f.area)->mark.h > 0.0f && td_ask(&f.area)->mark.y + td_ask(&f.area)->mark.h <= box.h);
    }
    LNV_CHECK(td_first_line_seen(&f.area) > 5u);
    LNV_CHECK(td_ask(&f.area)->text_at > before + 50u);
    td_move(&f, lnv_vec2(box.x + 30.0f, box.y + 3.0f));
    for (i = 0; i < 200; ++i) td_step(&f, 16);
    LNV_CHECK_EQ_U64(td_first_line_seen(&f.area), 0u);
    LNV_CHECK(td_ask(&f.area)->text_at < 10u);
    td_up(&f, lnv_vec2(box.x + 30.0f, box.y + 3.0f));
    LNV_CHECK(strstr(td_text(&f.area), "xy") != NULL && strchr(td_text(&f.area), 'x') < td_text(&f.area) + 10);

    /* A TextField goes sideways, and back to its caret when the drag has left. */
    td_set(&f.a, "[xy]z");
    td_set(&f.b, "|abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    LNV_CHECK(td_char(&f.b, 0u, &r) && !td_char(&f.b, 61u, &r));
    box = lnv_node_window_bounds(f.ui, f.b.node);
    td_carry(&f.a, 0u, lnv_vec2(box.x + box.w - 3.0f, box.y + 15.0f));
    for (i = 0; i < 100; ++i) {
        td_step(&f, 16);
        td_draw(&f);
    }
    LNV_CHECK(!td_char(&f.b, 0u, &r) && td_char(&f.b, 61u, &r));
    LNV_CHECK_EQ_U64(td_ask(&f.b)->text_at, 62u);
    td_move(&f, lnv_vec2(300.0f, 250.0f));
    td_draw(&f);
    LNV_CHECK(td_char(&f.b, 0u, &r)); /* its caret is seen again */
    TD_IS(&f.b, "|abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    td_move(&f, lnv_vec2(box.x + box.w - 3.0f, box.y + 15.0f));
    for (i = 0; i < 100; ++i) td_step(&f, 16);
    td_move(&f, lnv_vec2(box.x + 3.0f, box.y + 15.0f));
    for (i = 0; i < 100; ++i) td_step(&f, 16);
    LNV_CHECK(td_char(&f.b, 0u, &r));
    td_up(&f, lnv_vec2(box.x + 3.0f, box.y + 15.0f));
    LNV_CHECK(strncmp(td_text(&f.b), "xyabc", 5u) == 0);
    /* One that takes nothing does not scroll either. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.b.node, LNV_PROP_READ_ONLY, true));
    td_set(&f.a, "[xy]z");
    td_carry(&f.a, 0u, lnv_vec2(box.x + box.w - 3.0f, box.y + 15.0f));
    for (i = 0; i < 100; ++i) td_step(&f, 16);
    LNV_CHECK(td_char(&f.b, 0u, &r));
    td_close(&f);
}

/* Lines that are wrapped, a text that has been scrolled, and a window at 150 %. */
static void test_wrapped_scrolled_scaled(void)
{
    static const float scales[] = { 1.0f, 1.5f };
    static const char text[] = "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omikron pi rho sigma tau upsilon\n"
                               "phi chi psi omega\nalpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omikron pi rho";
    size_t s;
    for (s = 0u; s < 2u; ++s) {
        TdUi f;
        LnvTextRange r;
        LnvRect q;
        const uint32_t len = (uint32_t)sizeof(text) - 1u;
        uint32_t at, tried = 0u;
        if (!td_open(&f, TD_FONT)) return;
        f.scale = scales[s];
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.area.node, LNV_PROP_TEXT, text));
        td_step(&f, 16);
        /* A selection over the end of a row: both parts can be dragged, what is beside the shorter row cannot. */
        r.start_byte = 6u;
        r.end_byte = 60u;
        LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, f.area.node, r));
        td_step(&f, 16);
        for (at = 0u; at < len; at = td_next(text, at)) {
            if (text[at] == ' ' || text[at] == '\n' || !td_char(&f.area, at, &q)) continue;
            LNV_CHECK(td_grabs(&f.area, lnv_vec2(q.x + q.w * 0.5f, q.y + q.h * 0.5f)) == (at >= 6u && at < 60u));
            LNV_CHECK_OK(lnv_text_area_set_selection(f.ui, f.area.node, r));
            tried++;
        }
        LNV_CHECK(tried > 60u);
        /* Every place that can be seen is found from the point where its caret is. */
        for (at = 0u; at < len; at = td_next(text, at)) {
            LnvRect caret;
            if (!td_char(&f.area, at, &q)) continue;
            LNV_CHECK_EQ_U64(lnv_uidrag_edit_area_.place(f.ui, lnv_ui_get_node_(f.ui, f.area.node),
                                                         lnv_vec2(q.x + 0.3f - 10.0f, q.y + q.h * 0.5f - 110.0f), &caret), at);
            LNV_CHECK_NEAR(caret.x + 10.0f, q.x, 0.01f);
            LNV_CHECK(caret.y + 110.0f <= q.y + q.h && caret.y + 110.0f + caret.h >= q.y);
        }
        /* To the end, which is out of view at first. */
        LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, f.area.node, 2u));
        td_step(&f, 16);
        LNV_CHECK(!td_char(&f.area, 0u, &q) && td_char(&f.area, 130u, &q));
        td_set(&f.a, "[xy]z");
        LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, f.area.node, 2u));
        td_step(&f, 16);
        td_drag(&f.a, 0u, &f.area, 130u);
        LNV_CHECK(strlen(td_text(&f.area)) == len + 2u && strncmp(td_text(&f.area) + 130u, "xy", 2u) == 0);
        td_close(&f);
    }
}

/* ==== Characters ============================================================================== */

/* The line is never in a character, in both directions of writing, and what is dragged is all of it. */
static void test_whole_characters(void)
{
    /* e with a combining accent; a family; a flag; two Hebrew words with digits between them */
    static const char *const texts[] = {
        "ae\xCC\x81k \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7 \xF0\x9F\x87\xA9\xF0\x9F\x87\xAA z",
        "ab \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 12 \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D cd",
        "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 12 ab",
    };
    size_t t, i;
    uint32_t dir;
    for (dir = 0u; dir < 2u; ++dir) {
        TdUi f;
        TdNode *nodes[2];
        if (!td_open(&f, TD_FONT)) return;
        nodes[0] = &f.b;
        nodes[1] = &f.area;
        for (i = 0u; i < 2u; ++i) {
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, nodes[i]->node, LNV_PROP_DIRECTION, dir == 0u ? LNV_TEXT_DIRECTION_LTR : LNV_TEXT_DIRECTION_RTL));
        }
        for (i = 0u; i < 2u; ++i) {
            for (t = 0u; t < 3u; ++t) {
                LnvRect box = lnv_node_window_bounds(f.ui, nodes[i]->node);
                const char *text = texts[t];
                const size_t len = strlen(text);
                uint32_t seen = 0u, places = 0u, at;
                float x;
                char bytes[128];
                memset(bytes, 0, sizeof(bytes));
                td_set(nodes[i], text);
                td_set(&f.a, "[*]");
                td_carry(&f.a, 0u, lnv_vec2(box.x + 9.0f, box.y + 14.0f));
                for (x = 1.0f; x < box.w - 1.0f; x += 1.5f) {
                    size_t p;
                    td_move(&f, lnv_vec2(box.x + x, box.y + 14.0f));
                    p = td_ask(nodes[i])->text_at;
                    LNV_CHECK(p <= len);
                    if (bytes[p]++ == 0) seen++;
                }
                for (at = 0u; at < len; at = td_next(text, at)) {
                    places++;
                    LNV_CHECK(bytes[at] != 0); /* every place can be reached */
                }
                LNV_CHECK_EQ_U64(seen, places + 1u); /* the end as well, and no others */
                td_key(&f, LNV_KEY_ESCAPE, 0u);
                td_up(&f, lnv_vec2(300.0f, 250.0f));
            }
        }
        td_close(&f);
    }
}

/* Text of the other direction in the selection has a highlight in two pieces: both can be dragged, what is between them cannot. */
static void test_two_directions(void)
{
    static const char text[] = "ab \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D cd";
    TdUi f;
    TdNode *nodes[2];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.a;
    nodes[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        TdNode *n = nodes[i];
        uint32_t at;
        td_set(n, text);
        td_select(n, 1u, 5u); /* "b ", and the first Hebrew letter, which is on the right of the others */
        for (at = 0u; at < sizeof(text) - 1u; at = td_next(text, at)) {
            LNV_CHECK(td_grabs(n, td_on(n, at)) == (at >= 1u && at < 5u));
            td_select(n, 1u, 5u);
        }
        td_set(&f.b, "x|y");
        td_drag(n, 3u, &f.b, 1u);
        TD_IS(&f.b, "x[b \xD7\xA9]y");
        LNV_CHECK(strcmp(td_text(n), "a\xD7\x9C\xD7\x95\xD7\x9D cd") == 0);
        td_undo(n);
        TD_IS(n, "a[b \xD7\xA9]\xD7\x9C\xD7\x95\xD7\x9D cd");
    }
    td_close(&f);
}

/* ==== Input methods, fingers and pens ========================================================= */

static void td_compose(TdUi *f, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_EDITING;
    ev.timestamp_ns = f->now;
    ev.u.editing.text = text;
    ev.u.editing.cursor = -1;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    td_step(f, 16);
}

size_t lnv_text_field_preedit_for_test_(const LnvUi *ui, LnvNode node, char *buf, size_t cap, int32_t *out_cursor);
size_t lnv_text_area_preedit_for_test_(const LnvUi *ui, LnvNode node, char *buf, size_t cap, int32_t *out_cursor);

static size_t td_preedit(TdNode *n)
{
    char buf[64];
    if (n == &n->f->area) return lnv_text_area_preedit_for_test_(n->f->ui, n->node, buf, sizeof(buf), NULL);
    return lnv_text_field_preedit_for_test_(n->f->ui, n->node, buf, sizeof(buf), NULL);
}

static void test_input_method(void)
{
    TdUi f;
    TdNode *nodes[2];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.a;
    nodes[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        TdNode *n = nodes[i];
        LnvVec2 p;
        /* It composes in place of the selection, and there is nothing to drag: the press ends it and selects. */
        td_set(n, "one [two] three");
        td_focus(n);
        p = td_on(n, 4u);
        td_compose(&f, "ni hao");
        LNV_CHECK_EQ_U64(td_preedit(n), 6u);
        td_down(&f, p);
        td_move(&f, lnv_vec2(p.x + 30.0f, p.y));
        LNV_CHECK(!td_dragging(&f));
        td_up(&f, lnv_vec2(p.x + 30.0f, p.y));
        TD_HEARD(&f, "");
        /* Text that comes from elsewhere: the places are those of the text without what is composed, which goes. */
        td_set(n, "one |two three");
        td_focus(n);
        td_compose(&f, "ni");
        (void)td_foreign(&f, td_at(n, 0u), NULL, LNV_DRAG_ACTION_COPY);
        LNV_CHECK_EQ_U64(td_ask(n)->text_at, 0u);
        LNV_CHECK_EQ_U64(td_preedit(n), 2u); /* it goes on until the text comes */
        (void)td_foreign(&f, lnv_vec2(lnv_node_window_bounds(f.ui, n->node).x + 200.0f, p.y), NULL, LNV_DRAG_ACTION_COPY);
        LNV_CHECK_EQ_U64(td_ask(n)->text_at, 13u);
        (void)td_foreign(&f, lnv_vec2(lnv_node_window_bounds(f.ui, n->node).x + 200.0f, p.y), "!", LNV_DRAG_ACTION_COPY);
        LNV_CHECK_EQ_U64(td_preedit(n), 0u);
        td_step(&f, 16);
        TD_IS(n, "one two three[!]");
        td_undo(n);
        TD_IS(n, "one |two three");
        /* What it composes afterwards goes into the place of the selection. */
        td_compose(&f, "ni");
        LNV_CHECK_EQ_U64(td_preedit(n), 2u);
        td_compose(&f, "");
        f.len = 0u;
    }
    td_close(&f);
}

static void td_finger(TdUi *f, LnvEventType type, LnvVec2 at)
{
    td_event(f, type, LNV_POINTER_TOUCH, LNV_BUTTON_LEFT, 1u, at);
    td_step(f, 16);
}

/* A finger that rests on the selection lifts it. Anywhere else it selects a word as ever, and one that moves at once selects in a
 * TextField and scrolls a TextArea. */
static void test_finger(void)
{
    TdUi f;
    TdNode *nodes[2];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.a;
    nodes[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        TdNode *n = nodes[i];
        LnvVec2 p;
        td_listen(n, LNV_UI_EVENT_LONG_PRESS);
        td_set(n, "one [two ]three");
        p = td_on(n, 5u);
        td_finger(&f, LNV_EVENT_POINTER_DOWN, p);
        td_step(&f, 600);
        LNV_CHECK(td_dragging(&f));
        TD_IS(n, "one [two ]three");
        td_finger(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(p.x + 20.0f, p.y));
        td_finger(&f, LNV_EVENT_POINTER_MOVE, td_at(n, 13u));
        td_finger(&f, LNV_EVENT_POINTER_UP, td_at(n, 13u));
        TD_IS(n, "one three[two ]");
        TD_HEARD(&f, i == 0u ? "prepare(a) change(a) finish(a move)" : "prepare(area) change(area) finish(area move)");
        /* Put down again where it was: the selection stays, and the application may show its menu. */
        td_set(n, "one [two ]three");
        td_finger(&f, LNV_EVENT_POINTER_DOWN, p);
        td_step(&f, 600);
        td_finger(&f, LNV_EVENT_POINTER_UP, p);
        TD_IS(n, "one [two ]three");
        TD_HEARD(&f, i == 0u ? "prepare(a) finish(a none cancelled) long(a)" : "prepare(area) finish(area none cancelled) long(area)");
        /* A tap. */
        td_finger(&f, LNV_EVENT_POINTER_DOWN, td_at(n, 5u));
        td_finger(&f, LNV_EVENT_POINTER_UP, td_at(n, 5u));
        TD_IS(n, "one t|wo three");
        /* A word, and on by words. */
        td_set(n, "one [two ]three");
        td_finger(&f, LNV_EVENT_POINTER_DOWN, td_on(n, 10u));
        td_step(&f, 600);
        TD_IS(n, "one two [three]");
        td_finger(&f, LNV_EVENT_POINTER_MOVE, td_on(n, 5u));
        TD_IS(n, "one [two three]");
        td_finger(&f, LNV_EVENT_POINTER_UP, td_on(n, 5u));
        TD_HEARD(&f, i == 0u ? "long(a)" : "long(area)");
        /* The application drags nothing: then it is the word, also in the selection. */
        td_set(n, "one [two three]");
        n->handles_prepare = true;
        td_finger(&f, LNV_EVENT_POINTER_DOWN, td_on(n, 10u));
        td_step(&f, 600);
        TD_IS(n, "one two [three]");
        td_finger(&f, LNV_EVENT_POINTER_UP, td_on(n, 10u));
        n->handles_prepare = false;
        f.len = 0u;
    }
    /* At once. */
    td_set(&f.a, "one [two ]three");
    td_finger(&f, LNV_EVENT_POINTER_DOWN, td_at(&f.a, 5u));
    td_finger(&f, LNV_EVENT_POINTER_MOVE, td_at(&f.a, 9u));
    td_finger(&f, LNV_EVENT_POINTER_MOVE, td_at(&f.a, 10u));
    TD_IS(&f.a, "one t[wo th]ree");
    td_finger(&f, LNV_EVENT_POINTER_UP, td_at(&f.a, 10u));
    td_set(&f.area, "[1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12]");
    LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, f.area.node, 0u));
    td_step(&f, 16);
    td_finger(&f, LNV_EVENT_POINTER_DOWN, td_on(&f.area, 4u));
    td_finger(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(30.0f, 130.0f));
    td_finger(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(30.0f, 100.0f));
    LNV_CHECK(!td_dragging(&f));
    LNV_CHECK(td_first_line_seen(&f.area) > 0u);
    td_finger(&f, LNV_EVENT_POINTER_UP, lnv_vec2(30.0f, 100.0f));
    TD_IS(&f.area, "[1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12]");
    TD_HEARD(&f, "");
    td_close(&f);
}

/* A pen is like a mouse. */
static void test_pen(void)
{
    TdUi f;
    LnvVec2 p, to;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.a, "one [two ]three");
    p = td_on(&f.a, 5u);
    to = td_at(&f.a, 0u);
    td_event(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_PEN, LNV_BUTTON_LEFT, 1u, p);
    td_step(&f, 16);
    td_event(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, LNV_BUTTON_NONE, 0u, lnv_vec2(p.x + 12.0f, p.y));
    td_step(&f, 16);
    LNV_CHECK(td_dragging(&f));
    td_event(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_PEN, LNV_BUTTON_NONE, 0u, to);
    td_event(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_PEN, LNV_BUTTON_LEFT, 1u, to);
    td_step(&f, 16);
    TD_IS(&f.a, "[two ]one three");
    td_close(&f);
}

/* ==== The picture ============================================================================= */

/* Its size; the node that shows the text goes with the drag, which ends here. */
static LnvVec2 td_picture(TdUi *f)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(f->ui);
    LnvVec2 size = lnv_vec2(0.0f, 0.0f), hot;
    LnvNode node;
    LNV_CHECK_OK(lnv_ui_draw_drag_image(f->ui, NULL, &size, &hot));
    LNV_CHECK(hot.x >= 0.0f && hot.y >= 0.0f);
    td_draw(f);
    LNV_CHECK_EQ_U64(d->parts.count, 1u);
    node = LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u)->node;
    LNV_CHECK(lnv_ui_get_node_(f->ui, node) != NULL);
    td_key(f, LNV_KEY_ESCAPE, 0u);
    td_up(f, lnv_vec2(300.0f, 20.0f));
    LNV_CHECK(lnv_ui_get_node_(f->ui, node) == NULL && d->parts.count == 0u);
    return size;
}

/* A few lines of the text, cut when there is more, and gone afterwards. */
static void test_picture(void)
{
    TdUi f;
    LnvVec2 one, many, lines, blank;
    char text[3000];
    size_t i;
    if (!td_open(&f, TD_FONT | TD_GPU)) return;
    td_set(&f.area, "[two]");
    td_carry(&f.area, 1u, lnv_vec2(300.0f, 20.0f));
    one = td_picture(&f);
    LNV_CHECK(one.x > 12.0f && one.x < 60.0f && one.y > 12.0f && one.y < 40.0f);
    for (i = 0u; i + 1u < sizeof(text); ++i) text[i] = i % 8u == 7u ? ' ' : (char)('a' + i % 26u);
    memcpy(text + 510, "\xE6\xBC\xA2\xE5\xAD\x97", 6u); /* the cut is in one of these */
    text[sizeof(text) - 1u] = '\0';
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.area.node, LNV_PROP_TEXT, text));
    td_step(&f, 16);
    td_select(&f.area, 0u, (uint32_t)sizeof(text) - 1u);
    LNV_CHECK_OK(lnv_text_area_scroll_to_line(f.ui, f.area.node, 0u));
    td_step(&f, 16);
    td_carry(&f.area, 1u, lnv_vec2(300.0f, 20.0f));
    many = td_picture(&f);
    LNV_CHECK(many.x > 150.0f && many.x <= 252.5f);
    LNV_CHECK(many.y > one.y * 1.5f && many.y < one.y * 3.0f);
    td_set(&f.area, "[1\n2\n3\n4\n5\n6]");
    td_carry(&f.area, 4u, lnv_vec2(300.0f, 20.0f));
    lines = td_picture(&f);
    LNV_CHECK_NEAR(lines.y, many.y, 0.6f);
    td_set(&f.area, "[\n\n  two]");
    td_carry(&f.area, 4u, lnv_vec2(300.0f, 20.0f));
    lines = td_picture(&f);
    LNV_CHECK_NEAR(lines.x, one.x, 0.6f); /* the empty lines in front of it are left out */
    LNV_CHECK_NEAR(lines.y, one.y, 0.6f);
    td_set(&f.area, "a[   ]b");
    td_carry(&f.area, 2u, lnv_vec2(300.0f, 20.0f));
    blank = td_picture(&f);
    LNV_CHECK(blank.x < one.x);
    td_close(&f);
}

/* ==== Controls with a TextField inside ======================================================== */

/* The first TextField in `node`. */
static LnvNode td_inner(TdUi *f, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(f->ui, node);
    LnvNode none = { 0u }, child;
    if (n == NULL || n->widget_id == LNV_WIDGET_TEXT_FIELD) return n != NULL ? node : none;
    for (child = lnv_node_first_child(f->ui, node); child.id != 0u; child = lnv_node_next_sibling(f->ui, child)) {
        LnvNode got = td_inner(f, child);
        if (got.id != 0u) return got;
    }
    return none;
}

/* A ComboBox that can be edited, and the hexadecimal field of a ColorPicker: they hear of it as of anything that is typed. */
static void test_in_other_controls(void)
{
    TdUi f;
    TdNode combo, picker, inner;
    LnvValue v;
    if (!td_open(&f, TD_FONT)) return;
    td_add(&f, &combo, LNV_WIDGET_COMBO_BOX, "combo", lnv_rect(240.0f, 10.0f, 150.0f, 30.0f));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, combo.node, LNV_PROP_EDITABLE, true));
    td_step(&f, 16);
    memset(&inner, 0, sizeof(inner));
    inner.f = &f;
    inner.name = "inner";
    inner.node = td_inner(&f, combo.node);
    LNV_REQUIRE(inner.node.id != 0u);
    td_set(&f.a, "one [two] three");
    td_drag(&f.a, 5u, &inner, 0u);
    TD_IS(&inner, "[two]");
    TD_IS(&f.a, "one | three");
    td_key(&f, LNV_KEY_RETURN, 0u); /* as with typed text */
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f.ui, combo.node, LNV_PROP_TEXT, &v));
    LNV_CHECK(v.type == LNV_VALUE_STRING && strcmp(v.u.str.ptr, "two") == 0);
    td_drag(&inner, 1u, &f.a, 0u);
    TD_IS(&f.a, "[two]one  three");
    TD_IS(&inner, "|");
    lnv_node_destroy(f.ui, combo.node);

    td_add(&f, &picker, LNV_WIDGET_COLOR_PICKER, "picker", lnv_rect(240.0f, 10.0f, 150.0f, 280.0f));
    td_step(&f, 16);
    inner.node = td_inner(&f, picker.node);
    LNV_REQUIRE(inner.node.id != 0u);
    td_focus(&inner);
    td_key(&f, (LnvKey)'a', LNV_MOD_PRIMARY);
    td_key(&f, LNV_KEY_BACKSPACE, 0u);
    TD_IS(&inner, "|");
    (void)td_foreign(&f, td_at(&inner, 0u), "#336699", LNV_DRAG_ACTION_COPY);
    td_step(&f, 16);
    TD_IS(&inner, "[#336699]");
    td_key(&f, LNV_KEY_RETURN, 0u);
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f.ui, picker.node, LNV_PROP_COLOR, &v));
    LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.r == 0x33u && v.u.color.g == 0x66u && v.u.color.b == 0x99u);
    td_close(&f);
}

/* SpinBox and DateTimePicker have no caret, no selection and no pasting, and take no text. */
static void test_not_in_these(void)
{
    static const LnvWidgetClassId ids[] = { LNV_WIDGET_SPIN_BOX, LNV_WIDGET_DATE_TIME_PICKER };
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TdUi f;
        TdNode n;
        LnvVec2 p = lnv_vec2(270.0f, 25.0f);
        if (!td_open(&f, TD_FONT)) return;
        td_add(&f, &n, ids[i], "n", lnv_rect(240.0f, 10.0f, 150.0f, 30.0f));
        td_step(&f, 16);
        td_set(&f.a, "[12]");
        td_carry(&f.a, 1u, p);
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->target.id, 0u);
        td_up(&f, p);
        TD_IS(&f.a, "[12]");
        td_close(&f);
    }
}

/* ==== Readers of the screen =================================================================== */

typedef struct TdHeard {
    LnvNode node;
    uint32_t value, selection, focus;
} TdHeard;

static void td_count_events(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    TdHeard *h = (TdHeard *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].id.node.id != h->node.id) continue;
        if (events[i].kind == LNV_SEM_EVENT_VALUE_CHANGED) h->value++;
        if (events[i].kind == LNV_SEM_EVENT_TEXT_SEL_CHANGED) h->selection++;
        if (events[i].kind == LNV_SEM_EVENT_FOCUS_CHANGED) h->focus++;
    }
}

/* Dropped text is told like pasted text. */
static void test_told_like_pasting(void)
{
    TdUi f;
    TdNode *nodes[2];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    nodes[0] = &f.b;
    nodes[1] = &f.area;
    for (i = 0u; i < 2u; ++i) {
        TdHeard pasted, dropped;
        memset(&pasted, 0, sizeof(pasted));
        memset(&dropped, 0, sizeof(dropped));
        pasted.node = dropped.node = nodes[i]->node;
        td_set(nodes[i], "x|y");
        td_focus(nodes[i]);
        LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, td_count_events, &pasted));
        td_paste(nodes[i], "two");
        td_step(&f, 16);
        LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, td_said, &f));
        td_set(nodes[i], "x|y");
        td_focus(nodes[i]);
        LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, td_count_events, &dropped));
        (void)td_foreign(&f, td_at(nodes[i], 1u), "two", LNV_DRAG_ACTION_COPY);
        td_step(&f, 16);
        LNV_CHECK_OK(lnv_ui_set_semantic_observer(f.ui, td_said, &f));
        LNV_CHECK(pasted.value > 0u && pasted.selection > 0u);
        LNV_CHECK_EQ_U64(dropped.value, pasted.value);
        LNV_CHECK_EQ_U64(dropped.selection, pasted.selection);
        LNV_CHECK_EQ_U64(dropped.focus, 0u);
    }
    td_close(&f);
}

/* ==== Without memory ========================================================================== */

/* At any allocation: the text is in one of the two places afterwards, or in both, and never in none. */
static void test_out_of_memory(void)
{
    int64_t fail;
    uint32_t moved = 0u;
    int way;
    for (way = 0; way < 3; ++way) {
        for (fail = 0; fail < 200; ++fail) {
            TdUi f;
            TdNode *to;
            LnvVec2 p, q;
            bool here, there;
            if (!td_open(&f, 0u)) return;
            to = way == 0 ? &f.b : way == 1 ? &f.area : &f.a;
            td_set(&f.a, "one [two ]three");
            if (way != 2) td_set(to, "x|y");
            p = td_on(&f.a, 5u);
            q = td_at(to, way == 2 ? 13u : 1u);
            td_down(&f, p);
            td_event(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, lnv_vec2(p.x + 6.0f, p.y));
            td_event(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, LNV_BUTTON_NONE, 0u, q);
            td_event(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, q);
            lnv_tracking_allocator_fail_after(&f.tracker, fail);
            (void)lnv_ui_update(f.ui);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            td_step(&f, 16);
            LNV_CHECK(!td_dragging(&f));
            here = strstr(td_text(&f.a), "two") != NULL;
            there = way == 2 || strstr(td_text(to), "two") != NULL;
            LNV_CHECK(here || there);
            if (way == 2) LNV_CHECK_EQ_U64(strlen(td_text(&f.a)), 13u);
            if (way == 2 ? strcmp(td_text(&f.a), "one threetwo ") == 0 : !here && there) moved++;
            td_close(&f);
        }
        LNV_CHECK(moved > 0u);
        moved = 0u;
    }
}

/* ==== A model of text ========================================================================= */

typedef struct TdState {
    char text[160];
    uint32_t lo, hi;
} TdState;

#define TD_UNDO 40
typedef struct TdModel {         /* what one control should be */
    TdNode *n;
    TdState now;
    TdState before[TD_UNDO], after[TD_UNDO];
    uint32_t steps, done;        /* how many there are, and how many of them have not been undone */
    uint32_t limit;              /* maxLength */
    bool lines;
} TdModel;

static uint32_t td_random(uint32_t *seed)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static uint32_t td_places(const char *s)
{
    uint32_t at = 0u, count = 1u;
    while (s[at] != '\0') {
        at = td_next(s, at);
        count++;
    }
    return count;
}

/* The n-th place between two characters. */
static uint32_t td_place(const char *s, uint32_t n)
{
    uint32_t at = 0u;
    while (n-- > 0u) at = td_next(s, at);
    return at;
}

/* Puts `ins` in place of [lo, hi), and selects it from `sel` on. One step. */
static void td_model_put(TdModel *m, uint32_t lo, uint32_t hi, const char *ins, bool select)
{
    TdState s;
    int len;
    if (m->steps > m->done) m->steps = m->done;
    LNV_REQUIRE(m->steps < TD_UNDO);
    m->before[m->steps] = m->now;
    len = snprintf(s.text, sizeof(s.text), "%.*s%s%s", (int)lo, m->now.text, ins, m->now.text + hi);
    LNV_REQUIRE(len >= 0 && (size_t)len < sizeof(s.text));
    s.hi = lo + (uint32_t)strlen(ins);
    s.lo = select ? lo : s.hi;
    m->now = m->after[m->steps] = s;
    m->done = ++m->steps;
}

/* What pasting makes of `text` in [lo, hi). false: some of it is lost, and `out` has the rest. */
static bool td_model_clean(const TdModel *m, uint32_t lo, uint32_t hi, const char *text, char *out, size_t cap)
{
    uint32_t kept = lnv_te_count_cps_(m->now.text, lo) + lnv_te_count_cps_(m->now.text + hi, strlen(m->now.text + hi));
    size_t len = 0u;
    for (; *text != '\0'; ++text) {
        if (!m->lines && *text == '\n') continue;
        if (((uint8_t)*text & 0xC0u) != 0x80u && m->limit > 0u && kept++ >= m->limit) break;
        LNV_CHECK(len + 1u < cap);
        out[len++] = *text;
    }
    out[len] = '\0';
    return *text == '\0';
}

static bool td_model_same(const TdModel *m, uint32_t seed, uint32_t step, const char *what)
{
    uint32_t lo = 0u, hi = 0u;
    td_selection(m->n, &lo, &hi);
    if (strcmp(td_text(m->n), m->now.text) == 0 && lo == m->now.lo && hi == m->now.hi) return true;
    lnv_test_failf(__FILE__, __LINE__, "seed %u step %u (%s): %s is '%s' [%u, %u), should be '%s' [%u, %u)", (unsigned)seed, (unsigned)step,
                   what, m->n->name, td_text(m->n), (unsigned)lo, (unsigned)hi, m->now.text, (unsigned)m->now.lo, (unsigned)m->now.hi);
    return false;
}

static void td_random_text(uint32_t *seed, bool lines, uint32_t most, char *out, size_t cap)
{
    static const char *const pieces[] = { "a", "b", "c", " ", "d ", "\xC3\xBC", "\xE6\xBC\xA2", "\xF0\x9F\x98\x80", "\n", "ef\n" };
    uint32_t n = td_random(seed) % (most + 1u);
    size_t len = 0u;
    out[0] = '\0';
    while (n-- > 0u) {
        const char *p = pieces[td_random(seed) % (lines ? 10u : 8u)];
        LNV_REQUIRE(len + strlen(p) < cap);
        memcpy(out + len, p, strlen(p) + 1u);
        len += strlen(p);
    }
}

/* Random selections, drags, pastes, undos and redos in three controls, against the same done to strings. */
static bool td_random_run(uint32_t start)
{
    uint32_t seed = start * 2654435761u + 1u, step;
    TdModel m[3];
    TdUi f;
    size_t i;
    bool same = true;
    if (!td_open(&f, TD_FONT)) return false;
    memset(m, 0, sizeof(m));
    m[0].n = &f.a;
    m[1].n = &f.b;
    m[2].n = &f.area;
    m[1].limit = 9u;
    m[2].lines = true;
    LNV_CHECK_OK(lnv_node_set_int(f.ui, f.b.node, LNV_PROP_MAX_LENGTH, 9));
    for (step = 0u; step < 36u && same; ++step) {
        TdModel *x = &m[td_random(&seed) % 3u], *y = &m[td_random(&seed) % 3u];
        const uint32_t what = td_random(&seed) % 12u, places = td_places(x->now.text);
        const char *name = "select";
        char text[160], clean[160];
        LnvRect r;
        if (step == 0u || what == 0u) { /* the program sets the text: nothing can be undone then */
            for (i = 0u; i < 3u; ++i) {
                td_random_text(&seed, m[i].lines, m[i].limit > 0u ? m[i].limit / 2u : 8u, text, sizeof(text)); /* undoing obeys the limit */
                td_set(m[i].n, "?"); /* the text that is there already would be nothing new, and the steps would stay */
                td_set(m[i].n, text);
                td_select(m[i].n, 0u, 0u);
                memcpy(m[i].now.text, text, sizeof(text));
                m[i].now.lo = m[i].now.hi = m[i].steps = m[i].done = 0u;
            }
            name = "set";
        } else if (what < 4u) {
            uint32_t p = td_random(&seed) % places, q = td_random(&seed) % places;
            x->now.lo = td_place(x->now.text, p < q ? p : q);
            x->now.hi = td_place(x->now.text, p < q ? q : p);
            td_select(x->n, x->now.lo, x->now.hi);
        } else if (what == 4u) {
            td_random_text(&seed, true, 4u, text, sizeof(text));
            if (text[0] != '\0') {
                (void)td_model_clean(x, x->now.lo, x->now.hi, text, clean, sizeof(clean));
                td_paste(x->n, text);
                if (clean[0] != '\0' || x->now.hi > x->now.lo) td_model_put(x, x->now.lo, x->now.hi, clean, false);
            }
            name = "paste";
        } else if (what == 5u) {
            td_undo(x->n);
            if (x->done > 0u) x->now = x->before[--x->done];
            name = "undo";
        } else if (what == 6u) {
            td_redo(x->n);
            if (x->done < x->steps) x->now = x->after[x->done++];
            name = "redo";
        } else if (x->now.hi > x->now.lo) { /* a drag, the most often */
            uint32_t on = x->now.lo, to = td_place(y->now.text, td_random(&seed) % td_places(y->now.text)), tries = 0u;
            const bool copy = td_random(&seed) % 3u == 0u, foreign = td_random(&seed) % 5u == 0u;
            LnvVec2 p;
            const uint32_t back = to > 0u && (y->now.text[to] == '\0' || y->now.text[to] == '\n')
                                      ? (uint32_t)lnv_te_prev_grapheme_crlf_(y->now.text, strlen(y->now.text), to) : to;
            name = copy ? "copy" : foreign ? "foreign" : "move";
            while (tries++ < 40u && (x->now.text[on] == '\n' || !td_char(x->n, on, &r))) {
                on = td_next(x->now.text, on);
                if (on >= x->now.hi) break;
            }
            if (on >= x->now.hi || !td_char(x->n, on, &r)) continue;
            /* On an empty line there is no character to go by. */
            if (y->now.text[0] != '\0' && (y->now.text[back] == '\n' || !td_char(y->n, back, &r))) continue;
            p = td_at(y->n, to);
            (void)snprintf(text, sizeof(text), "%.*s", (int)(x->now.hi - x->now.lo), x->now.text + x->now.lo);
            if (foreign) {
                (void)td_foreign(&f, p, text, LNV_DRAG_ACTION_COPY);
                td_step(&f, 16);
                (void)td_model_clean(y, to, to, text, clean, sizeof(clean));
                if (clean[0] != '\0') td_model_put(y, to, to, clean, true);
            } else {
                td_carry(x->n, on, p);
                f.mods = copy ? LNV_MOD_CTRL : 0u;
#if defined(__APPLE__)
                f.mods = copy ? LNV_MOD_ALT : 0u;
#endif
                td_up(&f, p);
                f.mods = 0u;
                if (x == y && to > x->now.lo && to < x->now.hi) {
                    /* into itself */
                } else if (x == y && !copy) {
                    if (to != x->now.lo && to != x->now.hi) { /* one step: what is between the two changes places with it */
                        const uint32_t lo = x->now.lo, hi = x->now.hi, len = hi - lo, at = to < lo ? to : to - len;
                        TdState before = x->now;
                        char rest[160];
                        (void)snprintf(rest, sizeof(rest), "%.*s%s", (int)lo, x->now.text, x->now.text + hi);
                        td_model_put(x, 0u, (uint32_t)strlen(x->now.text), rest, false);
                        x->now.lo = x->now.hi = at;
                        x->steps = --x->done;
                        td_model_put(x, at, at, text, true);
                        x->before[x->done - 1u] = before;
                    }
                } else {
                    const bool all = td_model_clean(y, to, to, text, clean, sizeof(clean));
                    if (clean[0] != '\0') {
                        td_model_put(y, to, to, clean, true);
                        if (!copy && all) td_model_put(x, x->now.lo, x->now.hi, "", false);
                    }
                }
            }
        }
        for (i = 0u; i < 3u && same; ++i) same = td_model_same(&m[i], start, step, name);
    }
    td_close(&f);
    return same;
}

#ifndef TD_RUNS                  /* more of them by hand */
#define TD_RUNS 60u
#endif

static void test_random(void)
{
    uint32_t i;
    for (i = 1u; i <= TD_RUNS; ++i) {
        if (!td_random_run(i)) return;
    }
}

/* ==== The same document in two controls ======================================================== */

/* What the target writes into the model is news for the source, which must not delete anything from its old text: it would write the
 * document back without what has just been moved. Whatever goes wrong, the text is in the model at least once. */

typedef struct TdDoc {
    LnvModel model;              /* a slow one, for td_doc_slow */
    LnvContext *ctx;
    LnvStore *store;
    char text[256];              /* of the slow one */
    bool refuses;
    LnvModelChangedFn fn[4];
    void *user[4];
} TdDoc;

static bool td_convert_fails;
static uint32_t td_convert_calls, td_convert_at; /* in the call with this number it does something; 0: never */
static int td_convert_does;
static TdNode *td_convert_node[2];               /* the source and the target */
static TdHost *td_convert_host;
static LnvNode td_convert_box;
static LnvSubscription td_convert_sub;           /* of the source */

static void td_doc_open(TdDoc *d, const char *text, const LnvAllocator *alloc)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvValue v;
    memset(d, 0, sizeof(*d));
    cd.allocator = alloc;
    LNV_CHECK_OK(lnv_context_create(&cd, &d->ctx));
    LNV_CHECK_OK(lnv_store_create(d->ctx, NULL, &d->store));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = text;
    v.u.str.len = strlen(text);
    LNV_CHECK_OK(lnv_store_set(d->store, "doc", &v));
}

static void td_doc_close(TdDoc *d)
{
    lnv_store_destroy(d->store);
    lnv_context_destroy(d->ctx);
}

static LnvSubscription td_doc_bind_as(TdUi *f, LnvNode node, LnvModel *model, LnvBindingConvertFn convert, LnvBindingMode mode)
{
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvSubscription sub = { 0u };
    bd.path = "doc";
    bd.model = model;
    bd.mode = mode;
    bd.convert = convert;
    LNV_CHECK_OK(lnv_node_bind(f->ui, node, LNV_PROP_TEXT, &bd, &sub));
    return sub;
}

static void td_doc_bind(TdDoc *d, TdUi *f, LnvNode node)
{
    (void)td_doc_bind_as(f, node, lnv_store_model(d->store), NULL, LNV_BINDING_TWO_WAY);
}

static const char *td_doc_text(TdDoc *d)
{
    LnvValue v;
    size_t len;
    LNV_CHECK_OK(lnv_store_get(d->store, "doc", &v));
    len = v.u.str.len < sizeof(d->text) ? v.u.str.len : sizeof(d->text) - 1u;
    if (len > 0u) memcpy(d->text, v.u.str.ptr, len);
    d->text[len] = '\0';
    return d->text;
}

static void td_text_is(TdNode *n, const char *want, int line)
{
    if (strcmp(td_text(n), want) != 0) lnv_test_failf(__FILE__, line, "%s: is '%s', wanted '%s'", n->name, td_text(n), want);
}

static void td_doc_is(TdDoc *d, const char *want, int line)
{
    if (strcmp(td_doc_text(d), want) != 0) lnv_test_failf(__FILE__, line, "the model: is '%s', wanted '%s'", d->text, want);
}

static void td_pair(TdUi *f, size_t i, TdNode **out_from, TdNode **out_to)
{
    *out_from = i == 2u ? &f->area : &f->a;
    *out_to = i == 0u ? &f->b : i == 1u ? &f->area : &f->a;
}

static void test_same_document(void)
{
    static const struct {
        const char *text;
        uint32_t at;             /* "two " at 4 goes here */
        const char *want, *action;
    } cases[] = {
        { "one two three", 13u, "one threetwo ", "move" },
        { "one two three", 9u, "one ttwo hree", "move" },
        { "one two three", 8u, "one two three", "move" },
        { "one two three", 4u, "one two three", "move" },
        { "one two three", 3u, "onetwo  three", "move" },
        { "one two three", 0u, "two one three", "move" },
        { "two two two two", 0u, "two two two two", "move" },
        { "two two two two", 15u, "two two twotwo ", "move" },
        { "one two three", 6u, "one two three", "move" }, /* into itself, in the other view: nothing happens */
    };
    size_t i, k;
    for (i = 0u; i < 3u; ++i) {
        for (k = 0u; k < sizeof(cases) / sizeof(cases[0]); ++k) {
            TdUi f;
            TdDoc d;
            TdNode *from, *to;
            char want[64];
            if (!td_open(&f, TD_FONT)) return;
            td_doc_open(&d, cases[k].text, NULL);
            td_pair(&f, i, &from, &to);
            td_doc_bind(&d, &f, from->node);
            td_doc_bind(&d, &f, to->node);
            td_step(&f, 16);
            td_select(from, 4u, 8u);
            f.len = 0u;
            td_drag(from, 5u, to, cases[k].at);
            td_step(&f, 16);
            td_text_is(from, cases[k].want, __LINE__);
            td_text_is(to, cases[k].want, __LINE__);
            td_doc_is(&d, cases[k].want, __LINE__);
            (void)snprintf(want, sizeof(want), "finish(%s %s)", from->name, cases[k].action);
            f.log[f.len] = '\0';
            LNV_CHECK(strstr(f.log, want) != NULL);
            td_close(&f);
            td_doc_close(&d);
        }
    }
}

/* Texts of few different characters, where what has been moved is often the same as what is next to it. */
static void test_same_document_random(void)
{
    static const char *const letters[] = { "a", "b", " ", "\xE6\xBC\xA2", "\xF0\x9F\x98\x80" };
    uint32_t r = 20261227u, run, inside = 0u;
    TdUi f;
    TdDoc d;
    TdNode *all[3];
    size_t i;
    if (!td_open(&f, TD_FONT)) return;
    td_doc_open(&d, "", NULL);
    all[0] = &f.a;
    all[1] = &f.b;
    all[2] = &f.area;
    for (i = 0u; i < 3u; ++i) td_doc_bind(&d, &f, all[i]->node);
    for (run = 0u; run < 400u; ++run) {
        char text[96], part[96], want[256];
        LnvValue v;
        const uint32_t count = 1u + (td_random(&r) >> 4) % 8u, kinds = 1u + (td_random(&r) >> 4) % 5u;
        const uint32_t source = (td_random(&r) >> 4) % 3u, target = (source + 1u + (td_random(&r) >> 4) % 2u) % 3u;
        uint32_t lo, hi, at, places;
        text[0] = '\0';
        for (i = 0u; i < count; ++i) {
            const char *c = letters[(td_random(&r) >> 4) % kinds];
            const size_t len = strlen(text);
            if (len + strlen(c) < sizeof(text)) memcpy(text + len, c, strlen(c) + 1u);
        }
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_STRING;
        v.u.str.ptr = text;
        v.u.str.len = strlen(text);
        LNV_CHECK_OK(lnv_store_set(d.store, "doc", &v));
        td_step(&f, 16);
        places = td_places(text);
        lo = td_place(text, (td_random(&r) >> 4) % (places - 1u));
        hi = td_next(text, lo);
        while (text[hi] != '\0' && (td_random(&r) >> 4) % 2u == 0u) hi = td_next(text, hi);
        at = td_place(text, (td_random(&r) >> 4) % places);
        (void)snprintf(part, sizeof(part), "%.*s", (int)(hi - lo), text + lo);
        if (at <= lo) (void)snprintf(want, sizeof(want), "%.*s%s%.*s%s", (int)at, text, part, (int)(lo - at), text + at, text + hi);
        else if (at >= hi) (void)snprintf(want, sizeof(want), "%.*s%.*s%s%s", (int)lo, text, (int)(at - hi), text + hi, part, text + at);
        else (void)snprintf(want, sizeof(want), "%s", text); /* into itself */
        inside += at > lo && at < hi ? 1u : 0u;
        td_select(all[source], lo, hi);
        td_drag(all[source], lo, all[target], at);
        td_step(&f, 16);
        if (strcmp(td_doc_text(&d), want) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "run %u: '%s' [%u, %u) from %s to %s at %u: is '%s', wanted '%s'", run, text, lo, hi,
                           all[source]->name, all[target]->name, at, d.text, want);
            break;
        }
        for (i = 0u; i < 3u; ++i) td_text_is(all[i], d.text, __LINE__);
    }
    LNV_CHECK(inside > 10u);
    td_close(&f);
    td_doc_close(&d);
}

/* Two windows, with and without a frame of the source before it hears that the drag is over. */
static void test_same_document_in_windows(void)
{
    size_t i;
    for (i = 0u; i < 8u; ++i) {
        TdUi f, g;
        TdHost h;
        TdDoc d;
        LnvUiDragHost host = td_host(&h);
        TdNode *from, *to;
        const uint32_t at = (i & 1u) != 0u ? 13u : 0u;
        const char *want = (i & 1u) != 0u ? "one threetwo " : "two one three";
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        td_doc_open(&d, "one two three", NULL);
        from = (i & 2u) != 0u ? &f.area : &f.a;
        to = (i & 2u) != 0u ? &g.b : &g.area;
        td_doc_bind(&d, &f, from->node);
        td_doc_bind(&d, &g, to->node);
        td_step(&f, 16);
        td_step(&g, 16);
        td_select(from, 4u, 8u);
        td_carry(from, 5u, lnv_vec2(500.0f, 20.0f));
        (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(to, at));
        LNV_CHECK_EQ_U64(td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(to, at)).action, LNV_DRAG_ACTION_MOVE);
        if ((i & 4u) != 0u) td_step(&f, 16);
        td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
        td_step(&f, 16);
        td_step(&g, 16);
        td_text_is(from, want, __LINE__);
        td_text_is(to, want, __LINE__);
        td_doc_is(&d, want, __LINE__);
        td_up(&f, lnv_vec2(500.0f, 20.0f));
        td_close(&f);
        td_close(&g);
        td_doc_close(&d);
    }
}

static LnvResult td_convert(void *user, const LnvValue *in, LnvValue *out, bool to_model)
{
    /* What it returns is its own: `in` can be gone after what it does below, which can also come by here again. */
    static char texts[4][256];
    static uint32_t next;
    char *text = texts[next++ % 4u];
    LNV_UNUSED(user);
    if (td_convert_fails && !to_model) return LNV_ERR_INVALID_ARGUMENT;
    LNV_CHECK(in->u.str.len < sizeof(texts[0]));
    if (in->u.str.len > 0u) memcpy(text, in->u.str.ptr, in->u.str.len);
    text[in->u.str.len] = '\0';
    *out = *in;
    out->u.str.ptr = text;
    if (++td_convert_calls == td_convert_at) {
        LnvUi *ui = td_convert_node[0]->f->ui;
        switch (td_convert_does) {
        case 0: lnv_node_destroy(ui, td_convert_node[0]->node); break;
        case 1: lnv_node_destroy(ui, td_convert_node[1]->node); break;
        case 2: lnv_node_destroy(ui, td_convert_node[0]->f->board); break;
        case 3: (void)lnv_ui_unsubscribe(ui, td_convert_sub); break;
        case 4: (void)lnv_node_set_string(ui, td_convert_node[0]->node, LNV_PROP_TEXT, "one two three, and more"); break;
        case 6: td_finished(td_convert_node[0]->f, td_convert_host, LNV_DRAG_ACTION_COPY); break;
        case 7: lnv_node_destroy(ui, td_convert_box); break;
        default: (void)lnv_node_set_bool(ui, td_convert_node[0]->node, LNV_PROP_ENABLED, false); break;
        }
    }
    return LNV_OK;
}

/* The converters are asked in the middle of all this, and can do anything. */
static void test_converters_that_destroy(void)
{
    uint32_t cases = 0u;
    size_t i;
    for (i = 0u; i < 36u; ++i) {
        uint32_t k, most = 1u;
        for (k = 0u; k <= most; ++k) { /* the first one goes undisturbed, and counts */
            const uint32_t at = i >= 18u ? 13u : 0u;
            TdUi f;
            TdDoc d;
            TdNode *from, *to;
            LnvVec2 p;
            if (!td_open(&f, TD_FONT)) return;
            td_doc_open(&d, "one two three", NULL);
            td_pair(&f, i % 3u, &from, &to);
            td_convert_node[0] = from;
            td_convert_node[1] = to;
            td_convert_does = (int)(i / 3u % 6u);
            td_convert_at = 0u;
            td_convert_sub = td_doc_bind_as(&f, from->node, lnv_store_model(d.store), td_convert, LNV_BINDING_TWO_WAY);
            (void)td_doc_bind_as(&f, to->node, lnv_store_model(d.store), td_convert, LNV_BINDING_TWO_WAY);
            td_step(&f, 16);
            td_select(from, 4u, 8u);
            p = td_at(to, at);
            td_carry(from, 5u, p);
            td_convert_calls = 0u;
            td_convert_at = k;
            td_up(&f, p);
            td_step(&f, 16);
            td_convert_at = 0u;
            if (td_convert_calls > most) most = td_convert_calls < 40u ? td_convert_calls : 40u;
            cases++;
            LNV_CHECK(!td_dragging(&f));
            if (strstr(td_doc_text(&d), "two") == NULL) {
                lnv_test_failf(__FILE__, __LINE__, "%s to %s at %u, call %u does %d: the model has '%s'", from->name, to->name, at, k,
                               td_convert_does, d.text);
            }
            td_close(&f);
            td_doc_close(&d);
        }
    }
    LNV_CHECK(cases > 200u);
}

static void td_longer_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_set_string(self->f->ui, td_convert_node[0]->node, LNV_PROP_TEXT, "one two threeabcd"));
}

static LnvStore *td_saves_to;

static void td_save_hook(TdNode *self, LnvUiEvent *ev)
{
    LnvValue v;
    LNV_UNUSED(ev);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = td_text(self);
    v.u.str.len = strlen(v.u.str.ptr);
    LNV_CHECK_OK(lnv_store_set(td_saves_to, "doc", &v));
}

/* What onDragFinish has told the source. */
static bool td_told(TdUi *f, const TdNode *from, const char *action)
{
    char want[64];
    (void)snprintf(want, sizeof(want), "finish(%s %s)", from->name, action);
    f->log[f->len] = '\0';
    return strstr(f->log, want) != NULL;
}

/* The target only shows the document. What is typed there goes into the model if the application puts it there, and else it is gone with
 * the next change, which is the one that the source makes: the text goes back. */
static void test_target_binds_one_way(void)
{
    size_t i;
    for (i = 0u; i < 12u; ++i) {
        const bool saves = (i / 3u & 1u) != 0u;
        TdUi f;
        TdDoc d;
        TdNode *from, *to;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "one two three", NULL);
        td_pair(&f, i % 3u, &from, &to);
        td_doc_bind(&d, &f, from->node);
        (void)td_doc_bind_as(&f, to->node, lnv_store_model(d.store), i >= 6u ? td_convert : NULL, LNV_BINDING_ONE_WAY);
        td_step(&f, 16);
        td_saves_to = d.store;
        if (saves) {
            to->hook = td_save_hook;
            to->hook_in = LNV_UI_EVENT_CHANGE;
        }
        td_select(from, 4u, 8u);
        td_drag(from, 5u, to, 13u);
        td_step(&f, 16);
        td_doc_is(&d, saves ? "one threetwo " : "one two three", __LINE__);
        td_text_is(from, saves ? "one threetwo " : "one two three", __LINE__);
        td_text_is(to, saves ? "one threetwo " : "one two three", __LINE__);
        LNV_CHECK(td_told(&f, from, saves ? "move" : "copy"));
        td_close(&f);
        td_doc_close(&d);
    }
}

/* What the target has lost can also be there once more, in the same place: it is too short for that. */
static void test_as_many_as_before(void)
{
    size_t i;
    for (i = 0u; i < 6u; ++i) {
        TdUi f;
        TdDoc d;
        TdNode *from, *to;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "two two two x", NULL);
        td_pair(&f, i % 3u, &from, &to);
        td_doc_bind(&d, &f, from->node);
        (void)td_doc_bind_as(&f, to->node, lnv_store_model(d.store), NULL, LNV_BINDING_ONE_WAY);
        td_step(&f, 16);
        td_select(from, 0u, 4u);
        td_drag(from, 1u, to, i < 3u ? 0u : 4u);
        td_step(&f, 16);
        td_doc_is(&d, "two two two x", __LINE__);
        td_text_is(from, "two two two x", __LINE__);
        LNV_CHECK(td_told(&f, from, "copy"));
        td_close(&f);
        td_doc_close(&d);
    }
}

static void td_other_text_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_set_string(self->f->ui, td_convert_node[1]->node, LNV_PROP_TEXT, "two abcde"));
}

/* The application puts another text into the target when the source has given its own away. That is as long, and has the same words where
 * they would be if the source had been before them in the same document. */
static void test_as_long_as_before(void)
{
    size_t i;
    for (i = 0u; i < 3u; ++i) {
        TdUi f;
        TdNode *from, *to;
        if (!td_open(&f, TD_FONT)) return;
        td_pair(&f, i, &from, &to);
        td_set(from, "one [two ]three");
        td_set(to, "two x");
        from->hook = td_other_text_hook;
        from->hook_in = LNV_UI_EVENT_CHANGE;
        td_convert_node[1] = to;
        td_drag(from, 5u, to, 4u);
        from->hook = NULL;
        td_step(&f, 16);
        TD_IS(from, "one [two ]three");
        td_text_is(to, "two abcde", __LINE__);
        LNV_CHECK(td_told(&f, from, "copy"));
        td_close(&f);
    }
}

/* The text of the model does not get into the source, or not all of it. What the source would write back is without the new text then, or
 * without the end: either everything is as it was before, or nothing goes. */
static void test_source_is_behind(void)
{
    static const struct {
        bool area;               /* which has room for 13 characters; else the converter fails */
        const char *text;
        uint32_t lo, hi, at;
        const char *want;
    } cases[] = {
        { false, "one two three", 4u, 8u, 0u, "one two three" },
        { false, "one two three", 4u, 8u, 13u, "one two three" },
        { true, "one two three", 4u, 8u, 0u, "two one two three" },
        { true, "one two three", 4u, 8u, 13u, "one two three" },     /* it shows what it had before */
        { true, "ab ab ab ab X", 3u, 6u, 0u, "ab ab ab ab ab X" },   /* and here only the same where the text was */
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        TdUi f;
        TdDoc d;
        TdNode *from;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, cases[i].text, NULL);
        from = cases[i].area ? &f.area : &f.a;
        if (cases[i].area) LNV_CHECK_OK(lnv_node_set_int(f.ui, from->node, LNV_PROP_MAX_LENGTH, 13));
        (void)td_doc_bind_as(&f, from->node, lnv_store_model(d.store), cases[i].area ? NULL : td_convert, LNV_BINDING_TWO_WAY);
        td_doc_bind(&d, &f, f.b.node);
        td_step(&f, 16);
        td_select(from, cases[i].lo, cases[i].hi);
        td_carry(from, cases[i].lo + 1u, td_at(&f.b, cases[i].at));
        td_convert_fails = true;
        td_up(&f, td_at(&f.b, cases[i].at));
        td_convert_fails = false;
        LNV_CHECK(td_told(&f, from, "copy"));
        td_step(&f, 16);
        td_doc_is(&d, cases[i].want, __LINE__);
        td_text_is(&f.b, cases[i].want, __LINE__);
        td_close(&f);
        td_doc_close(&d);
    }
}

static LnvResult td_slow_get(LnvModel *m, const char *path, LnvValue *out)
{
    TdDoc *d = (TdDoc *)m;
    LNV_UNUSED(path);
    out->type = LNV_VALUE_STRING;
    out->u.str.ptr = d->text;
    out->u.str.len = strlen(d->text);
    return LNV_OK;
}

static LnvResult td_slow_set(LnvModel *m, const char *path, const LnvValue *v)
{
    TdDoc *d = (TdDoc *)m;
    LNV_UNUSED(path);
    if (d->refuses) return LNV_ERR_PRECONDITION;
    LNV_CHECK(v->u.str.len < sizeof(d->text));
    memcpy(d->text, v->u.str.ptr, v->u.str.len);
    d->text[v->u.str.len] = '\0';
    return LNV_OK;
}

static LnvResult td_slow_subscribe(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    TdDoc *d = (TdDoc *)m;
    uint64_t i = 0u;
    LNV_UNUSED(path);
    while (i < 3u && d->fn[i] != NULL) i++;
    d->fn[i] = fn;
    d->user[i] = user;
    *out_token = i + 1u;
    return LNV_OK;
}

static void td_slow_unsubscribe(LnvModel *m, uint64_t token) { ((TdDoc *)m)->fn[token - 1u] = NULL; }

static const LnvModelVtbl td_slow = {(uint32_t)sizeof(LnvModelVtbl), td_slow_get, td_slow_set, td_slow_subscribe, td_slow_unsubscribe};

/* A model that takes nothing: the target shows what is in there again, and the source has not deleted anything. */
static void test_unwilling_models(void)
{
    size_t i;
    for (i = 0u; i < 6u; ++i) {
        const bool both = i >= 3u;
        TdUi f;
        TdDoc d;
        TdNode *from, *to;
        if (!td_open(&f, TD_FONT)) return;
        memset(&d, 0, sizeof(d));
        d.model.vtbl = &td_slow;
        d.refuses = true;
        (void)snprintf(d.text, sizeof(d.text), "one two three");
        td_pair(&f, i % 3u, &from, &to);
        if (both) (void)td_doc_bind_as(&f, from->node, &d.model, NULL, LNV_BINDING_TWO_WAY);
        (void)td_doc_bind_as(&f, to->node, &d.model, NULL, LNV_BINDING_TWO_WAY);
        td_step(&f, 16);
        if (!both) td_set(from, "one two three");
        td_select(from, 4u, 8u);
        td_drag(from, 5u, to, 0u);
        td_step(&f, 16);
        TD_IS(from, "one [two ]three");
        td_text_is(to, "one two three", __LINE__);
        LNV_CHECK(strcmp(d.text, "one two three") == 0 && td_told(&f, from, "copy"));
        td_close(&f);
    }
}

/* The document of `inner` under another name. */
typedef struct TdView {
    LnvModel model;
    LnvModel *inner;
} TdView;

static LnvResult td_view_get(LnvModel *m, const char *path, LnvValue *out)
{
    LNV_UNUSED(path);
    m = ((TdView *)m)->inner;
    return m->vtbl->get(m, "doc", out);
}

static LnvResult td_view_set(LnvModel *m, const char *path, const LnvValue *v)
{
    LNV_UNUSED(path);
    m = ((TdView *)m)->inner;
    return m->vtbl->set(m, "doc", v);
}

static LnvResult td_view_subscribe(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(path);
    m = ((TdView *)m)->inner;
    return m->vtbl->subscribe(m, "doc", fn, user, out_token);
}

static void td_view_unsubscribe(LnvModel *m, uint64_t token)
{
    m = ((TdView *)m)->inner;
    m->vtbl->unsubscribe(m, token);
}

/* Nobody can write there: what a layout makes of `text = bind "doc"`. */
static const LnvModelVtbl td_view_only = {(uint32_t)sizeof(LnvModelVtbl), td_view_get, NULL, td_view_subscribe, td_view_unsubscribe};
static const LnvModelVtbl td_view_both = {(uint32_t)sizeof(LnvModelVtbl), td_view_get, td_view_set, td_view_subscribe, td_view_unsubscribe};

/* Nobody can tell by the bindings that both show the same document: the target only shows it, the source writes there with a two-way
 * binding or with a handler of the application. */
static void test_same_document_by_another_name(void)
{
    size_t i;
    for (i = 0u; i < 12u; ++i) {
        const bool handler = (i / 3u & 1u) != 0u, saves = i >= 6u;
        TdUi f;
        TdDoc d;
        TdView view[2];
        TdNode *from, *to;
        const char *want = saves ? "one threetwo " : "one two three";
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "one two three", NULL);
        td_pair(&f, i % 3u, &from, &to);
        view[0].model.vtbl = view[1].model.vtbl = &td_view_only;
        view[0].inner = view[1].inner = lnv_store_model(d.store);
        td_saves_to = d.store;
        if (handler) {
            (void)td_doc_bind_as(&f, from->node, &view[0].model, NULL, LNV_BINDING_ONE_WAY);
            from->hook = td_save_hook;
            from->hook_in = LNV_UI_EVENT_CHANGE;
        } else {
            td_doc_bind(&d, &f, from->node);
        }
        (void)td_doc_bind_as(&f, to->node, &view[1].model, NULL, LNV_BINDING_ONE_WAY);
        if (saves) {
            to->hook = td_save_hook;
            to->hook_in = LNV_UI_EVENT_CHANGE;
        }
        td_step(&f, 16);
        td_select(from, 4u, 8u);
        td_drag(from, 5u, to, 13u);
        td_step(&f, 16);
        td_doc_is(&d, want, __LINE__);
        td_text_is(from, want, __LINE__);
        td_text_is(to, want, __LINE__);
        LNV_CHECK(td_told(&f, from, saves ? "move" : "copy"));
        td_close(&f);
        td_doc_close(&d);
    }
}

static LnvResult td_loud_set(LnvModel *m, const char *path, const LnvValue *v)
{
    TdDoc *d = (TdDoc *)m;
    size_t i;
    LNV_UNUSED(path);
    LNV_CHECK(v->u.str.len < sizeof(d->text));
    for (i = 0u; i < v->u.str.len; ++i) d->text[i] = (char)toupper((unsigned char)v->u.str.ptr[i]);
    d->text[i] = '\0';
    return LNV_OK;
}

static const LnvModelVtbl td_loud = {(uint32_t)sizeof(LnvModelVtbl), td_slow_get, td_loud_set, td_slow_subscribe, td_slow_unsubscribe};

/* A model that writes everything in capitals, and so never has the text that the control has. That is nothing to worry about. */
static void test_model_with_its_own_spelling(void)
{
    size_t i;
    for (i = 0u; i < 6u; ++i) {
        const bool source = i < 3u;
        TdUi f;
        TdDoc d;
        TdNode *from, *to, *bound;
        if (!td_open(&f, TD_FONT)) return;
        memset(&d, 0, sizeof(d));
        d.model.vtbl = &td_loud;
        td_pair(&f, i % 3u, &from, &to);
        bound = source ? from : to;
        (void)td_doc_bind_as(&f, bound->node, &d.model, NULL, LNV_BINDING_TWO_WAY);
        td_step(&f, 16);
        td_focus(bound);
        td_paste(bound, source ? "one two three" : "xy");
        LNV_CHECK(strcmp(d.text, source ? "ONE TWO THREE" : "XY") == 0);
        td_set(source ? to : from, source ? "xy" : "one two three");
        td_select(from, 4u, 8u);
        td_drag(from, 5u, to, 1u);
        td_text_is(from, "one three", __LINE__);
        td_text_is(to, "xtwo y", __LINE__);
        LNV_CHECK(strcmp(d.text, source ? "ONE THREE" : "XTWO Y") == 0 && td_told(&f, from, "move"));
        td_close(&f);
    }
}

static void td_as_long_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    LNV_CHECK_OK(lnv_node_set_string(self->f->ui, td_convert_node[0]->node, LNV_PROP_TEXT, "xtwo abcdefghijkl"));
}

/* The source has grown by as much as has been dropped, and has that in the same place, but it is not the same document: nothing goes. */
static void test_not_the_same_document(void)
{
    size_t i;
    for (i = 0u; i < 3u; ++i) {
        TdUi f;
        TdNode *from, *to;
        if (!td_open(&f, TD_FONT)) return;
        td_pair(&f, i, &from, &to);
        td_set(from, "one [two ]three");
        td_set(to, "xy|");
        td_convert_node[0] = from;
        to->hook = td_as_long_hook;
        to->hook_in = LNV_UI_EVENT_CHANGE;
        td_select(from, 4u, 8u);
        td_drag(from, 5u, to, 1u);
        td_text_is(from, "xtwo abcdefghijkl", __LINE__);
        td_text_is(to, "xtwo y", __LINE__);
        LNV_CHECK(td_told(&f, from, "copy"));
        td_close(&f);
    }
}

/* An editable ComboBox below the others, and its field. */
static LnvNode td_combo(TdUi *f, TdNode *field)
{
    LnvNode combo;
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_COMBO_BOX, &combo));
    LNV_CHECK_OK(lnv_node_set_bool(f->ui, combo, LNV_PROP_EDITABLE, true));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, combo, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, combo, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(230.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, combo, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->board, combo));
    memset(field, 0, sizeof(*field));
    field->f = f;
    field->name = "combo";
    field->node = lnv_node_first_child(f->ui, combo);
    while (field->node.id != 0u && lnv_ui_get_node_(f->ui, field->node)->widget_id != LNV_WIDGET_TEXT_FIELD) {
        field->node = lnv_node_next_sibling(f->ui, field->node);
    }
    LNV_CHECK(field->node.id != 0u);
    return combo;
}

/* The field of a ComboBox writes to the model of the box, and later: when it is left. Of the same document, or of the same under another
 * name (`alias`), it has something new that is not there yet: the change that the source makes throws that away, and the text goes back.
 * What is dragged out of the field is stored at once: the user has left it long ago. */
static void test_same_document_in_combo_box(void)
{
    size_t i;
    for (i = 0u; i < 12u; ++i) {
        const bool into = (i & 1u) != 0u, other = (i & 4u) != 0u, alias = i >= 8u;
        const uint32_t at = (i & 2u) != 0u ? 13u : 0u;
        const char *twice = at == 0u ? "two one two three" : "one two threetwo ";
        const char *moved = at == 0u ? "two one three" : "one threetwo ";
        TdUi f;
        TdDoc d, d2;
        TdView view;
        TdNode field;
        LnvNode combo;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "one two three", NULL);
        td_doc_open(&d2, "one two three", NULL);
        view.model.vtbl = &td_view_both;
        view.inner = lnv_store_model(d.store);
        combo = td_combo(&f, &field);
        td_doc_bind(&d, &f, combo);
        if (alias) (void)td_doc_bind_as(&f, f.a.node, &view.model, NULL, LNV_BINDING_TWO_WAY);
        else td_doc_bind(other ? &d2 : &d, &f, f.a.node);
        td_step(&f, 16);
        td_select(into ? &f.a : &field, 4u, 8u);
        td_drag(into ? &f.a : &field, 5u, into ? &field : &f.a, at);
        td_step(&f, 16);
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.b.node, LNV_FOCUS_PROGRAM));
        td_step(&f, 16);
        td_step(&f, 16);
        if (other) { /* nothing special about two documents */
            td_text_is(into ? &f.a : &field, "one three", __LINE__);
            td_text_is(into ? &field : &f.a, twice, __LINE__);
            if (into) td_doc_is(&d, twice, __LINE__);
        } else if (into) {
            td_doc_is(&d, "one two three", __LINE__);
            td_text_is(&f.a, "one two three", __LINE__);
            td_text_is(&field, "one two three", __LINE__);
            LNV_CHECK(td_told(&f, &f.a, "copy"));
        } else {
            td_doc_is(&d, moved, __LINE__);
            td_text_is(&f.a, moved, __LINE__);
            td_text_is(&field, moved, __LINE__);
        }
        td_close(&f);
        td_doc_close(&d);
        td_doc_close(&d2);
    }
}

static void td_type(TdUi *f, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_INPUT;
    ev.timestamp_ns = f->now;
    ev.u.text.text = text;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    td_step(f, 16);
}

/* Out of the field of a ComboBox, in this window or in another one, perhaps after something has been typed there: the model has all of it at
 * once, and a target that only shows the same document takes nothing away with it when the box is left later. */
static void test_out_of_a_combo_box(void)
{
    size_t i;
    for (i = 0u; i < 16u; ++i) {
        const bool typed = (i & 1u) != 0u, away = (i & 2u) != 0u, shows = (i & 4u) != 0u, other = (i & 8u) != 0u;
        const char *stays = typed ? "one threeNEW" : "one three";
        const char *whole = typed ? "one two threeNEW" : "one two three";
        const char *moved = typed ? "two one threeNEW" : "two one three";
        TdUi f, g;
        TdHost h;
        TdDoc d, d2;
        TdNode field, *to;
        LnvNode combo;
        LnvUiDragHost host = td_host(&h);
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        to = away ? &g.b : &f.b;
        td_doc_open(&d, "one two three", NULL);
        td_doc_open(&d2, "xy", NULL);
        combo = td_combo(&f, &field);
        td_doc_bind(&d, &f, combo);
        (void)td_doc_bind_as(to->f, to->node, lnv_store_model(other ? d2.store : d.store), NULL, shows ? LNV_BINDING_ONE_WAY : LNV_BINDING_TWO_WAY);
        td_step(&f, 16);
        td_step(&g, 16);
        if (typed) {
            td_focus(&field);
            td_key(&f, LNV_KEY_END, 0u);
            td_type(&f, "NEW");
        }
        td_select(&field, 4u, 8u);
        if (away) {
            td_carry(&field, 5u, lnv_vec2(500.0f, 20.0f));
            td_step(&g, 16);
            (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(to, 0u));
            (void)td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(to, 0u));
            td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
        } else {
            td_drag(&field, 5u, to, 0u);
        }
        td_step(&f, 16);
        td_step(&g, 16);
        td_doc_is(&d, other ? stays : shows ? whole : moved, __LINE__); /* and not only when the box is left again */
        LNV_CHECK_OK(lnv_node_focus(f.ui, field.node, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.area.node, LNV_FOCUS_PROGRAM));
        td_step(&f, 16);
        td_step(&g, 16);
        td_doc_is(&d, other ? stays : shows ? whole : moved, __LINE__);
        td_text_is(&field, other ? stays : shows ? whole : moved, __LINE__);
        td_text_is(to, other ? "two xy" : shows ? whole : moved, __LINE__);
        td_close(&f);
        td_close(&g);
        td_doc_close(&d);
        td_doc_close(&d2);
    }
}

/* The same with items: the list does not stay open where nobody is, an item that has been moved to does not take the place of the text, and
 * a box that cannot be edited goes on showing the item that is selected. */
static void test_out_of_a_combo_box_with_items(void)
{
    static const char *const items[] = { "one", "one three", "one two three" };
    size_t i;
    for (i = 0u; i < 6u; ++i) {
        const bool edits = i < 4u, typed = (i & 1u) != 0u, down = i >= 2u && edits;
        const char *stays = !edits ? "one two three" : typed ? "one threeN" : "one three";
        TdUi f;
        TdDoc d;
        TdNode field;
        LnvNode combo;
        LnvValue v;
        LnvSemanticInfo info = lnv_semantic_info_init();
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "one two three", NULL);
        combo = td_combo(&f, &field);
        LNV_CHECK_OK(lnv_combo_box_set_items(f.ui, combo, items, 3u));
        if (edits) {
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, combo, LNV_PROP_FILTERABLE, i == 2u));
            td_doc_bind(&d, &f, combo);
        } else {
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, combo, LNV_PROP_FILTERABLE, true));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, combo, LNV_PROP_EDITABLE, false));
            LNV_CHECK_OK(lnv_node_set_int(f.ui, combo, LNV_PROP_SELECTED_INDEX, 2));
        }
        td_step(&f, 16);
        field.node = lnv_node_first_child(f.ui, combo);
        while (field.node.id != 0u && lnv_ui_get_node_(f.ui, field.node)->widget_id != LNV_WIDGET_TEXT_FIELD) {
            field.node = lnv_node_next_sibling(f.ui, field.node);
        }
        td_focus(&field);
        if (typed) {
            td_key(&f, LNV_KEY_END, 0u);
            td_type(&f, "N");
        }
        if (typed && down) td_key(&f, LNV_KEY_DOWN, 0u);
        if (typed && !edits) { /* what has been typed can be dragged as well, and is only then taken back */
            td_select(&field, 13u, 14u);
            td_drag(&field, 13u, &f.b, 0u);
        } else {
            td_select(&field, 4u, 8u);
            td_drag(&field, 5u, &f.b, 0u);
        }
        td_step(&f, 16);
        td_text_is(&f.b, typed && !edits ? "N" : "two ", __LINE__);
        td_text_is(&field, stays, __LINE__);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(combo), &info));
        LNV_CHECK((info.base.states & LNV_SEM_STATE_EXPANDED) == 0u);
        if (edits) {
            td_doc_is(&d, stays, __LINE__);
            td_undo(&field);
            td_text_is(&field, typed ? "one two threeN" : "one two three", __LINE__);
        } else {
            LNV_CHECK_OK(lnv_node_get(f.ui, combo, LNV_PROP_SELECTED_INDEX, &v));
            LNV_CHECK_EQ_U64((uint64_t)v.u.i, 2u);
        }
        td_close(&f);
        td_doc_close(&d);
    }
}

static void td_clear(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_set_string(ui, ev->current, LNV_PROP_TEXT, ""));
}

/* What has been typed there is stored when the drag starts, as if the user had left the box, and not when the text is only pressed. A finger
 * that rests lifts the text: that is a drag, also if it does not go anywhere. If the application empties the box when it hears of the text, there is nothing to drag. */
static void test_combo_box_only_pressed(void)
{
    size_t i;
    for (i = 0u; i < 5u; ++i) { /* the mouse goes up again, or it rests before; a finger rests; the drag is cancelled; the box is emptied */
        TdUi f;
        TdDoc d;
        TdNode field;
        LnvNode combo;
        LnvVec2 p;
        const LnvPointerType kind = i == 2u ? LNV_POINTER_TOUCH : LNV_POINTER_MOUSE;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "one two three", NULL);
        combo = td_combo(&f, &field);
        td_doc_bind(&d, &f, combo);
        td_step(&f, 16);
        td_focus(&field);
        td_key(&f, LNV_KEY_END, 0u);
        td_type(&f, "NEW");
        td_select(&field, 4u, 8u);
        td_doc_is(&d, "one two three", __LINE__);
        p = td_on(&field, 5u);
        td_event(&f, LNV_EVENT_POINTER_DOWN, kind, LNV_BUTTON_LEFT, 1u, p);
        td_step(&f, 16);
        if (i == 1u || i == 2u) td_step(&f, 1000);
        if (i == 3u) {
            td_move(&f, lnv_vec2(p.x + 30.0f, p.y));
            LNV_CHECK(td_dragging(&f));
            td_key(&f, LNV_KEY_ESCAPE, 0u);
        }
        if (i == 4u) {
            LNV_CHECK_OK(lnv_node_on(f.ui, combo, LNV_UI_EVENT_CHANGE, 0u, td_clear, NULL, NULL));
            td_move(&f, lnv_vec2(p.x + 30.0f, p.y));
        }
        LNV_CHECK(td_dragging(&f) == (i == 2u));
        td_event(&f, LNV_EVENT_POINTER_UP, kind, LNV_BUTTON_LEFT, 1u, p);
        td_step(&f, 16);
        td_doc_is(&d, i < 2u ? "one two three" : i == 4u ? "" : "one two threeNEW", __LINE__);
        td_text_is(&field, i == 4u ? "" : "one two threeNEW", __LINE__);
        td_focus(&f.a);
        td_step(&f, 16);
        td_doc_is(&d, i == 4u ? "" : "one two threeNEW", __LINE__); /* which is what happens then in any case */
        td_close(&f);
        td_doc_close(&d);
    }
}

static TdDoc *td_kept_in;

static void td_keep(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvValue v;
    LNV_UNUSED(ev);
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(ui, ((TdNode *)user)->node, LNV_PROP_TEXT, &v));
    LNV_CHECK_OK(lnv_store_set(td_kept_in->store, "doc", &v));
}

/* The model of the target has something new that the target does not have yet when the text is dropped: the application has just stored what
 * has been typed into the source (0), or it has changed the model itself, and the text comes from another program (1). */
static void test_target_is_behind(void)
{
    size_t i;
    for (i = 0u; i < 4u; ++i) {
        const bool foreign = (i & 1u) != 0u;
        TdUi f;
        TdDoc d;
        TdNode *to;
        if (!td_open(&f, TD_FONT)) return;
        to = i < 2u ? &f.b : &f.area;
        td_doc_open(&d, "one two three", NULL);
        td_doc_bind(&d, &f, to->node);
        td_kept_in = &d;
        if (foreign) {
            LnvValue v;
            td_step(&f, 16);
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_STRING;
            v.u.str.ptr = "one two threeNEW";
            v.u.str.len = 16u;
            LNV_CHECK_OK(lnv_store_set(d.store, "doc", &v));
            (void)td_foreign(&f, td_at(to, 0u), "zz", LNV_DRAG_ACTION_COPY);
            td_step(&f, 16);
            td_doc_is(&d, "zzone two threeNEW", __LINE__);
        } else {
            (void)td_doc_bind_as(&f, f.a.node, lnv_store_model(d.store), NULL, LNV_BINDING_ONE_WAY);
            LNV_CHECK_OK(lnv_node_on(f.ui, f.a.node, LNV_UI_EVENT_FOCUS_LOST, 0u, td_keep, &f.a, NULL));
            td_step(&f, 16);
            td_focus(&f.a);
            td_key(&f, LNV_KEY_END, 0u);
            td_type(&f, "NEW");
            td_select(&f.a, 4u, 8u);
            td_drag(&f.a, 5u, to, 0u);
            td_step(&f, 16);
            td_doc_is(&d, "two one two threeNEW", __LINE__); /* the application stores what is left of the source when that is left again */
            td_text_is(&f.a, "two one threeNEW", __LINE__);
        }
        td_close(&f);
        td_doc_close(&d);
    }
}

/* Close to the same document, and not the same: everything is as ever. */
static void test_other_documents(void)
{
    size_t i;
    for (i = 0u; i < 9u; ++i) {
        TdUi f;
        TdDoc d;
        TdNode *from, *to;
        LnvValue v;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "one two three", NULL);
        td_pair(&f, i % 3u, &from, &to);
        td_set(from, "one [two ]three");
        td_set(to, "xy|");
        if (i < 3u) { /* another value of the same model, which the target only shows */
            LnvBindingDesc bd = lnv_binding_desc_default();
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_STRING;
            v.u.str.ptr = "xy";
            v.u.str.len = 2u;
            LNV_CHECK_OK(lnv_store_set(d.store, "other", &v));
            td_doc_bind(&d, &f, from->node);
            bd.path = "other";
            bd.model = lnv_store_model(d.store);
            LNV_CHECK_OK(lnv_node_bind(f.ui, to->node, LNV_PROP_TEXT, &bd, NULL));
        } else if (i < 6u) { /* the model has no such value yet */
            LnvBindingDesc bd = lnv_binding_desc_default();
            bd.path = "nothing";
            bd.model = lnv_store_model(d.store);
            bd.mode = LNV_BINDING_TWO_WAY;
            LNV_CHECK_OK(lnv_node_bind(f.ui, from->node, LNV_PROP_TEXT, &bd, NULL));
        } else { /* the application adds as much to the source as has been put into the target */
            td_convert_node[0] = from;
            to->hook = td_longer_hook;
            to->hook_in = LNV_UI_EVENT_CHANGE;
        }
        td_step(&f, 16);
        td_select(from, 4u, 8u);
        td_drag(from, 5u, to, 1u);
        td_step(&f, 16);
        td_text_is(from, i < 6u ? "one three" : "one threeabcd", __LINE__);
        td_text_is(to, "xtwo y", __LINE__);
        td_close(&f);
        td_doc_close(&d);
    }
}

typedef struct TdFail {
    LnvAllocator iface;
    uint32_t seen, at;           /* the allocation with this number fails; 0: none */
    bool on;                     /* and all after it */
    size_t big;                  /* and those of so many bytes; 0: none */
} TdFail;

static bool td_fail_now(TdFail *a, size_t size)
{
    a->seen++;
    return (a->at != 0u && (a->on ? a->seen >= a->at : a->seen == a->at)) || (a->big != 0u && size >= a->big);
}

static void *td_fail_alloc(void *user, size_t size, size_t align)
{
    const LnvAllocator *d = lnv_default_allocator();
    return td_fail_now((TdFail *)user, size) ? NULL : d->alloc(d->user, size, align);
}

static void *td_fail_realloc(void *user, void *p, size_t old_size, size_t size, size_t align)
{
    const LnvAllocator *d = lnv_default_allocator();
    return td_fail_now((TdFail *)user, size) ? NULL : d->realloc(d->user, p, old_size, size, align);
}

static void td_fail_free(void *user, void *p, size_t size, size_t align)
{
    const LnvAllocator *d = lnv_default_allocator();
    LNV_UNUSED(user);
    d->free(d->user, p, size, align);
}

/* When it is let go there is no memory, once or from then on, in the UI or in the model. */
static void test_same_document_without_memory(void)
{
    uint32_t cases = 0u;
    size_t i;
    for (i = 0u; i < 24u; ++i) { /* 3 pairs, 2 places, once or for good, in the UI or in the store */
        const uint32_t at = (i / 3u & 1u) != 0u ? 13u : 0u;
        const bool in_store = i >= 12u;
        uint32_t k, most = 1u;
        for (k = 0u; k <= most; ++k) { /* the first one goes undisturbed, and counts */
            TdUi f;
            TdDoc d;
            TdNode *from, *to;
            TdFail fail;
            LnvVec2 p;
            memset(&fail, 0, sizeof(fail));
            fail.iface = *lnv_default_allocator();
            fail.iface.user = &fail;
            fail.iface.alloc = td_fail_alloc;
            fail.iface.realloc = td_fail_realloc;
            fail.iface.free = td_fail_free;
            fail.on = (i / 6u & 1u) != 0u;
            if (!td_open(&f, TD_FONT)) return;
            td_doc_open(&d, "one two three", in_store ? &fail.iface : NULL);
            if (!in_store) f.tracker.parent = &fail.iface;
            td_pair(&f, i % 3u, &from, &to);
            td_doc_bind(&d, &f, from->node);
            td_doc_bind(&d, &f, to->node);
            td_step(&f, 16);
            td_select(from, 4u, 8u);
            p = td_at(to, at);
            td_carry(from, 5u, p);
            fail.seen = 0u;
            fail.at = k;
            td_event(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, p);
            (void)lnv_ui_update(f.ui);
            fail.at = 0u;
            if (fail.seen > most) most = fail.seen;
            if (most > 200u) most = 200u;
            td_step(&f, 16);
            td_step(&f, 16);
            cases++;
            if (strstr(td_doc_text(&d), "two ") == NULL || strstr(d.text, "thr") == NULL) {
                lnv_test_failf(__FILE__, __LINE__, "%s to %s at %u, allocation %u%s%s: the model has '%s'", from->name, to->name, at, k,
                               fail.on ? " and on" : "", in_store ? " of the store" : "", d.text);
            }
            /* What it could not get at once it gets later. (What could not be written, from a TextArea or into the store, is only written
             * with the next change, as when something is typed.) */
            if (!in_store && from != &f.area) td_text_is(from, d.text, __LINE__);
            LNV_CHECK(strcmp(td_text(from), "one two three") != 0 || strcmp(d.text, "one two three") == 0);
            f.tracker.parent = lnv_default_allocator();
            td_close(&f);
            td_doc_close(&d);
        }
    }
    LNV_CHECK(cases > 200u);
}

/* A model that has the new text at once, and says so later: the one of the target is asked. */
static void test_models_that_say_it_late(void)
{
    size_t i, k;
    for (i = 0u; i < 12u; ++i) {
        const bool shows = i / 3u == 1u, other = i / 3u == 2u, combo = i / 3u == 3u;
        TdUi f;
        TdDoc d, d2;
        TdNode *from, *to, field;
        LnvNode bound;
        if (!td_open(&f, TD_FONT)) return;
        memset(&d, 0, sizeof(d));
        d.model.vtbl = &td_slow;
        (void)snprintf(d.text, sizeof(d.text), "one two three");
        d2 = d;
        td_pair(&f, i % 3u, &from, &to);
        bound = to->node;
        if (combo) {
            bound = td_combo(&f, &field);
            to = &field;
        }
        (void)td_doc_bind_as(&f, from->node, &d.model, NULL, LNV_BINDING_TWO_WAY);
        (void)td_doc_bind_as(&f, bound, other ? &d2.model : &d.model, NULL, shows ? LNV_BINDING_ONE_WAY : LNV_BINDING_TWO_WAY);
        td_step(&f, 16);
        td_select(from, 4u, 8u);
        td_drag(from, 5u, to, 13u);
        for (k = 0u; k < 4u; ++k) {
            if (d.fn[k] != NULL) d.fn[k](d.user[k], "doc");
        }
        td_step(&f, 16);
        td_text_is(from, other ? "one three" : "one two three", __LINE__);
        td_text_is(to, other ? "one two threetwo " : "one two three", __LINE__);
        LNV_CHECK(strcmp(d.text, other ? "one three" : "one two three") == 0 && td_told(&f, from, other ? "move" : "copy"));
        td_close(&f);
    }
}

static void td_type_hook(TdNode *self, LnvUiEvent *ev)
{
    const LnvTextRange r = { 0u, 0u };
    LNV_UNUSED(ev);
    if (strcmp(td_text(self), "one three!") == 0) LNV_CHECK_OK(lnv_text_area_replace_range(self->f->ui, self->node, r, "x ", 2u));
}

static void td_destroy_target_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    if (strcmp(td_text(self), "two one three!") == 0) lnv_node_destroy(self->f->ui, td_convert_node[1]->node);
}

/* The control around the target goes, and that is noticed only after its bindings are through: the text goes with it. */
static void test_target_goes_with_what_is_around_it(void)
{
    TdUi f;
    TdDoc d;
    TdNode box, field;
    if (!td_open(&f, TD_FONT)) return;
    td_doc_open(&d, "one two three", NULL);
    td_add(&f, &box, LNV_WIDGET_ABSOLUTE, "box", lnv_rect(10.0f, 225.0f, 300.0f, 70.0f));
    td_add(&f, &field, LNV_WIDGET_TEXT_FIELD, "field", lnv_rect(10.0f, 5.0f, 280.0f, 34.0f));
    LNV_CHECK_OK(lnv_node_append(f.ui, box.node, field.node));
    td_doc_bind(&d, &f, f.a.node);
    (void)td_doc_bind_as(&f, f.b.node, lnv_store_model(d.store), td_convert, LNV_BINDING_ONE_WAY);
    td_step(&f, 16);
    td_select(&f.a, 4u, 8u);
    td_convert_node[0] = &f.a;
    td_convert_box = box.node;
    td_convert_does = 7;
    td_convert_calls = 0u;
    td_convert_at = 1u; /* the first one is asked when the source has given the text away */
    td_drag(&f.a, 5u, &field, 0u);
    td_convert_at = 0u;
    td_step(&f, 16);
    LNV_CHECK(lnv_ui_get_node_(f.ui, field.node) == NULL);
    td_doc_is(&d, "one two three", __LINE__);
    TD_IS(&f.a, "one [two ]three");
    LNV_CHECK(td_told(&f, &f.a, "copy"));
    td_close(&f);
    td_doc_close(&d);
}

/* The text has been taken out and is back, as if neither had been: it is selected, and the steps before are there to be undone. Neither
 * maxLength nor readOnly keeps it out, which the application can have set when it heard of the change. */
static void test_goes_back(void)
{
    size_t i;
    for (i = 0u; i < 15u; ++i) {
        const size_t what = i / 3u; /* nothing else, maxLength, readOnly, or the application writes something as well or destroys the target */
        TdUi f;
        TdDoc d;
        TdNode *from, *to;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, "one two three", NULL);
        td_pair(&f, i % 3u, &from, &to);
        if (what == 3u && from != &f.area) {
            td_close(&f);
            td_doc_close(&d);
            continue;
        }
        td_doc_bind(&d, &f, from->node);
        (void)td_doc_bind_as(&f, to->node, lnv_store_model(d.store), NULL, what == 4u ? LNV_BINDING_TWO_WAY : LNV_BINDING_ONE_WAY);
        td_step(&f, 16);
        td_focus(from);
        td_key(&f, LNV_KEY_END, 0u);
        td_paste(from, "!");
        if (what == 1u) LNV_CHECK_OK(lnv_node_set_int(f.ui, from->node, LNV_PROP_MAX_LENGTH, 5)); /* it is longer already */
        if (what >= 2u) {
            td_locked = from->node;
            td_lock = LNV_PROP_READ_ONLY;
            from->hook = what == 2u ? td_lock_hook : what == 3u ? td_type_hook : td_destroy_target_hook;
            from->hook_in = LNV_UI_EVENT_CHANGE;
            td_convert_node[1] = to;
        }
        td_select(from, 4u, 8u);
        f.len = 0u;
        td_drag(from, 5u, to, 0u);
        td_step(&f, 16);
        from->hook = NULL;
        LNV_CHECK(td_told(&f, from, "copy"));
        if (what == 4u) { /* the first one is what the target has written: the other one is behind it again */
            td_doc_is(&d, "two one two three!", __LINE__);
            TD_IS(from, "two one [two ]three!");
        } else if (what == 3u) { /* the older steps do not fit any more */
            td_doc_is(&d, "x ontwo e three!", __LINE__);
            td_undo(from);
            td_doc_is(&d, "x ontwo e three!", __LINE__);
        } else {
            TD_IS(from, "one [two ]three!");
            td_doc_is(&d, "one two three!", __LINE__);
            td_text_is(to, "one two three!", __LINE__);
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, from->node, LNV_PROP_READ_ONLY, false));
            LNV_CHECK_OK(lnv_node_set_int(f.ui, from->node, LNV_PROP_MAX_LENGTH, 0));
            td_redo(from);
            td_doc_is(&d, "one two three!", __LINE__);
            td_undo(from);
            td_doc_is(&d, "one two three", __LINE__);
            td_undo(from);
            td_doc_is(&d, "one two three", __LINE__);
            td_redo(from);
            td_doc_is(&d, "one two three!", __LINE__);
        }
        td_close(&f);
        td_doc_close(&d);
    }
}

/* Two windows, of which one, or what is in it, goes while the other one is not through with it. */
enum { TD_GO_TARGET_UI, TD_GO_TARGET, TD_GO_TEXT, TD_GO_SOURCE_UI, TD_GO_TAKEN, TD_GO_TARGET_UI_THEN, TD_GO_TARGET_THEN, TD_GO_SOURCE_THEN,
       TD_GO_KINDS };
static TdUi *td_go_f, *td_go_g;
static int td_go;

static void td_go_now(void)
{
    const int what = td_go;
    td_go = TD_GO_KINDS;
    switch (what) {
    case TD_GO_TARGET_UI:
    case TD_GO_TARGET_UI_THEN:
        lnv_ui_destroy(td_go_g->ui);
        td_go_g->ui = NULL;
        break;
    case TD_GO_TARGET:
    case TD_GO_TARGET_THEN: lnv_node_destroy(td_go_g->ui, td_go_g->b.node); break;
    case TD_GO_TEXT: td_set(&td_go_g->b, "else"); break;
    case TD_GO_SOURCE_UI:
        lnv_ui_destroy(td_go_f->ui);
        td_go_f->ui = NULL;
        break;
    case TD_GO_TAKEN: /* the next one is dropped there before the first drag is over */
        td_set(&td_go_g->area, "[new]");
        td_drag(&td_go_g->area, 1u, &td_go_g->b, 0u);
        break;
    case TD_GO_SOURCE_THEN: lnv_node_destroy(td_go_f->ui, td_go_f->a.node); break;
    default: break;
    }
}

static void td_go_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(ev);
    td_go_now();
}

static void test_windows_that_go(void)
{
    static const struct {
        const char *doc, *target, *action;
    } cases[TD_GO_KINDS] = {
        { "one two three", NULL, "copy" }, { "one two three", NULL, "copy" }, { "one two three", "else", "copy" },
        { "one three", "xtwo y", "move" }, { "one two three", "newxtwo y", "copy" }, { "one two three", NULL, "copy" },
        { "one two three", NULL, "copy" }, { "one three", "xtwo y", NULL },
    };
    int i;
    for (i = 0; i < 2 * TD_GO_KINDS; ++i) {
        const int what = i % TD_GO_KINDS;
        TdUi f, g;
        TdHost h;
        TdDoc d;
        LnvUiDragHost host = td_host(&h);
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        td_doc_open(&d, "one two three", NULL);
        td_doc_bind(&d, &f, f.a.node);
        td_set(&g.b, "xy");
        td_step(&f, 16);
        td_select(&f.a, 4u, 8u);
        td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
        (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 1u));
        LNV_CHECK_EQ_U64(td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 1u)).action, LNV_DRAG_ACTION_MOVE);
        td_go_f = &f;
        td_go_g = &g;
        td_go = what;
        if (what >= TD_GO_TARGET_UI_THEN) { /* while the source deletes its text */
            f.a.hook = td_go_hook;
            f.a.hook_in = LNV_UI_EVENT_CHANGE;
        } else {
            td_go_now();
        }
        if (i >= TD_GO_KINDS && f.ui != NULL) td_step(&f, 16);
        if (f.ui != NULL) td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
        else h.offer.release(h.offer.user);
        LNV_CHECK(td_go == TD_GO_KINDS);
        td_doc_is(&d, cases[what].doc, __LINE__);
        if (cases[what].target != NULL) td_text_is(&g.b, cases[what].target, __LINE__);
        LNV_CHECK(cases[what].action != NULL ? td_told(&f, &f.a, cases[what].action) : !td_told(&f, &f.a, ""));
        if (f.ui != NULL) {
            td_step(&f, 16);
            LNV_CHECK(lnv_uidrag_get_(f.ui)->owed == NULL);
            if (what != TD_GO_SOURCE_THEN) td_text_is(&f.a, cases[what].doc, __LINE__);
        }
        if (g.ui != NULL) LNV_CHECK(lnv_uidrag_get_(g.ui)->took == NULL);
        td_close(&f);
        td_close(&g);
        td_doc_close(&d);
    }
}

static void td_ends_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    self->hook = NULL;
    if (td_go == 0) {
        lnv_node_destroy(td_go_f->ui, td_go_f->a.node);
    } else if (td_go == 1) {
        lnv_ui_destroy(td_go_f->ui);
        td_go_f->ui = NULL;
    } else {
        td_finished(td_go_f, td_convert_host, LNV_DRAG_ACTION_COPY);
    }
}

/* The source, or its window, goes while the target puts the text in, or the drag is over in there: the target keeps nothing of it. */
static void test_source_goes_while_it_is_put_in(void)
{
    for (td_go = 0; td_go < 3; ++td_go) {
        TdUi f, g;
        TdHost h;
        LnvUiDragHost host = td_host(&h);
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        td_set(&f.a, "one [two ]three");
        td_set(&g.b, "xy");
        td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
        (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 1u));
        td_go_f = &f;
        td_convert_host = &h;
        g.b.hook = td_ends_hook;
        g.b.hook_in = LNV_UI_EVENT_CHANGE;
        (void)td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 1u));
        LNV_CHECK(g.b.hook == NULL && lnv_uidrag_get_(g.ui)->took == NULL);
        td_text_is(&g.b, "xtwo y", __LINE__);
        if (td_go == 2) TD_IS(&f.a, "one [two ]three");
        else h.offer.release(h.offer.user);
        td_close(&f); /* all of its memory has to be back now */
        td_step(&g, 16);
        td_close(&g);
    }
}

/* The source has the same text when the drag is over, but something else is selected, or nothing: that is not what has been dragged, and it
 * stays. */
static void test_selected_elsewhere_when_it_is_over(void)
{
    int i;
    for (i = 0; i < 4; ++i) {
        TdUi f, g;
        TdHost h;
        TdNode *from;
        LnvUiDragHost host = td_host(&h);
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        from = i < 2 ? &f.a : &f.area;
        td_set(from, "one [two ]three");
        td_set(&g.b, "xy");
        td_carry(from, 5u, lnv_vec2(500.0f, 20.0f));
        (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 1u));
        LNV_CHECK_EQ_U64(td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 1u)).action, LNV_DRAG_ACTION_MOVE);
        td_key(&f, LNV_KEY_HOME, 0u);
        if ((i & 1) != 0) td_key(&f, LNV_KEY_RIGHT, LNV_MOD_SHIFT);
        td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
        TD_IS(from, (i & 1) != 0 ? "[o]ne two three" : "|one two three");
        td_text_is(&g.b, "xtwo y", __LINE__);
        LNV_CHECK(td_told(&f, from, "copy"));
        td_close(&f);
        td_close(&g);
    }
}

/* A host that drops the same thing in two windows: only the last one counts. */
static void test_dropped_twice(void)
{
    TdUi f, g, k;
    TdHost h;
    LnvUiDragHost host = td_host(&h);
    if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT) || !td_open(&k, TD_FONT)) return;
    h.ui = f.ui;
    td_set(&f.a, "one [two ]three");
    td_set(&g.b, "xy");
    td_set(&k.b, "uv");
    td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
    (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 1u));
    (void)td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 1u));
    LNV_CHECK(lnv_uidrag_get_(g.ui)->took != NULL);
    (void)td_over(&k, &h, LNV_DROP_PHASE_OVER, td_at(&k.b, 1u));
    (void)td_over(&k, &h, LNV_DROP_PHASE_DROP, td_at(&k.b, 1u));
    LNV_CHECK(lnv_uidrag_get_(g.ui)->took == NULL && lnv_uidrag_get_(k.ui)->took != NULL);
    td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
    LNV_CHECK(lnv_uidrag_get_(k.ui)->took == NULL);
    TD_IS(&f.a, "one |three");
    td_text_is(&g.b, "xtwo y", __LINE__);
    td_text_is(&k.b, "utwo v", __LINE__);
    td_close(&f);
    td_close(&g);
    td_close(&k);
}

/* The system says that the drag is over in the middle of an update, while the bindings of the source or of the target are at it: nobody can
 * tell what is there, and nothing goes. */
static void test_over_in_an_update(void)
{
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TdUi f, g;
        TdHost h;
        TdDoc d;
        LnvUiDragHost host = td_host(&h);
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        td_doc_open(&d, "one two three", NULL);
        (void)td_doc_bind_as(&f, f.a.node, lnv_store_model(d.store), i == 0u ? td_convert : NULL, LNV_BINDING_TWO_WAY);
        td_doc_bind(&d, &g, g.b.node);
        (void)td_doc_bind_as(&g, g.a.node, lnv_store_model(d.store), i == 1u ? td_convert : NULL, LNV_BINDING_ONE_WAY);
        td_step(&f, 16);
        td_step(&g, 16);
        td_select(&f.a, 4u, 8u);
        td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
        (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 0u));
        (void)td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 0u));
        td_convert_node[0] = &f.a;
        td_convert_node[1] = &g.b;
        td_convert_host = &h;
        td_convert_does = 6;
        td_convert_calls = 0u;
        td_convert_at = 1u;
        td_step(i == 0u ? &f : &g, 16);
        td_convert_at = 0u;
        LNV_CHECK(td_convert_calls > 0u && td_told(&f, &f.a, "copy"));
        td_step(&f, 16);
        td_step(&g, 16);
        td_doc_is(&d, "two one two three", __LINE__);
        td_text_is(&f.a, "two one two three", __LINE__);
        td_text_is(&g.b, "two one two three", __LINE__);
        td_close(&f);
        td_close(&g);
        td_doc_close(&d);
    }
}

static void td_finish_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    self->hook = NULL;
    td_finished(td_convert_node[0]->f, td_convert_host, LNV_DRAG_ACTION_COPY);
}

/* The system says that the drag is over while the target, or what is around it, is being destroyed: it is still there, with the text. */
static void test_over_while_the_target_goes(void)
{
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TdUi f, g;
        TdHost h;
        LnvUiDragHost host = td_host(&h);
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        td_set(&f.a, "one [two ]three");
        td_set(&g.b, "xy");
        td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
        (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 1u));
        (void)td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 1u));
        td_text_is(&g.b, "xtwo y", __LINE__);
        LNV_CHECK_OK(lnv_node_focus(g.ui, g.b.node, LNV_FOCUS_PROGRAM));
        td_listen(&g.b, LNV_UI_EVENT_FOCUS_LOST);
        g.b.hook = td_finish_hook;
        g.b.hook_in = LNV_UI_EVENT_FOCUS_LOST;
        td_convert_node[0] = &f.a;
        td_convert_host = &h;
        lnv_node_destroy(g.ui, i == 0u ? g.b.node : g.board);
        LNV_CHECK(g.b.hook == NULL && td_told(&f, &f.a, "copy"));
        td_step(&f, 16);
        TD_IS(&f.a, "one [two ]three");
        td_close(&f);
        td_close(&g);
    }
}

/* The text cannot go back at once because there is no memory: later it does. */
static void test_goes_back_without_memory(void)
{
    uint32_t cases = 0u, owed = 0u, typed = 0u;
    size_t i;
    for (i = 0u; i < 6u; ++i) { /* 3 pairs, once or for good */
        uint32_t k, most = 1u;
        for (k = 0u; k <= most; ++k) { /* the first one goes undisturbed, and counts */
            const bool types = (k & 1u) != 0u;
            TdUi f;
            TdDoc d;
            TdNode *from, *to;
            TdFail fail;
            LnvVec2 p;
            bool waits;
            memset(&fail, 0, sizeof(fail));
            fail.iface = *lnv_default_allocator();
            fail.iface.user = &fail;
            fail.iface.alloc = td_fail_alloc;
            fail.iface.realloc = td_fail_realloc;
            fail.iface.free = td_fail_free;
            fail.on = (i / 3u & 1u) != 0u;
            if (!td_open(&f, TD_FONT)) return;
            td_doc_open(&d, "one two three", NULL);
            f.tracker.parent = &fail.iface;
            td_pair(&f, i % 3u, &from, &to);
            td_doc_bind(&d, &f, from->node);
            (void)td_doc_bind_as(&f, to->node, lnv_store_model(d.store), NULL, LNV_BINDING_ONE_WAY);
            td_step(&f, 16);
            td_focus(from);
            td_key(&f, LNV_KEY_END, 0u);
            td_paste(from, "!");
            td_select(from, 4u, 8u);
            p = td_at(to, 0u);
            td_carry(from, 5u, p);
            fail.seen = 0u;
            fail.at = k;
            td_event(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, LNV_BUTTON_LEFT, 1u, p);
            (void)lnv_ui_update(f.ui);
            fail.at = 0u;
            if (fail.seen > most) most = fail.seen < 200u ? fail.seen : 200u;
            waits = lnv_uidrag_get_(f.ui)->owed != NULL;
            owed += waits ? 1u : 0u;
            LNV_CHECK(!waits || lnv_ui_needs_frame(f.ui, NULL));
            if (types && waits) { /* a key comes before it is back */
                typed++;
                (void)snprintf(f.clip, sizeof(f.clip), "x");
                LNV_CHECK_OK(lnv_node_focus(f.ui, from->node, LNV_FOCUS_PROGRAM));
                td_key(&f, (LnvKey)'v', LNV_MOD_PRIMARY);
                td_text_is(from, "one two xthree!", __LINE__);
                td_undo(from); /* that does not take anything away: the older steps do not fit any more */
                td_text_is(from, "one two xthree!", __LINE__);
                LNV_CHECK_OK(lnv_node_set_string(f.ui, from->node, LNV_PROP_TEXT, "one two three!"));
            }
            td_step(&f, 16);
            td_step(&f, 16);
            LNV_CHECK(lnv_uidrag_get_(f.ui)->owed == NULL);
            /* A TextArea that could not write to the model has not changed anything there: the target still has the text. */
            if (strcmp(td_text(from), "one two three!") != 0 &&
                (from != &f.area || strcmp(td_text(to), "two one two three!") != 0 || strcmp(td_doc_text(&d), "one two three!") != 0)) {
                f.log[f.len] = '\0';
                lnv_test_failf(__FILE__, __LINE__, "%s to %s, allocation %u%s: the source has '%s', the target '%s', the model '%s':%s",
                               from->name, to->name, k, fail.on ? " and on" : "", td_text(from), td_text(to), td_doc_text(&d), f.log);
            }
            td_undo(from);
            LNV_CHECK(strstr(td_text(from), "two ") != NULL);
            cases++;
            f.tracker.parent = lnv_default_allocator();
            td_close(&f);
            td_doc_close(&d);
        }
    }
    if (cases <= 100u || owed <= 3u || typed <= 1u) lnv_test_failf(__FILE__, __LINE__, "%u cases, %u waited, %u typed", cases, owed, typed);
}

static TdFail *td_low;

static void td_low_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(self);
    LNV_UNUSED(ev);
    td_low->big = 8000u;
}

/* A long text waits for memory, and a short one is moved meanwhile: that would have to wait as well if something went wrong, so it stays. */
static void test_two_go_back(void)
{
    static char text[9001];
    int64_t deadline = INT64_MAX;
    TdUi f;
    TdDoc d;
    TdFail fail;
    LnvValue v;
    memset(text, 'a', sizeof(text) - 1u);
    text[sizeof(text) - 1u] = '\0';
    memset(&fail, 0, sizeof(fail));
    fail.iface = *lnv_default_allocator();
    fail.iface.user = &fail;
    fail.iface.alloc = td_fail_alloc;
    fail.iface.realloc = td_fail_realloc;
    fail.iface.free = td_fail_free;
    if (!td_open(&f, TD_FONT)) return;
    td_doc_open(&d, text, NULL);
    f.tracker.parent = &fail.iface;
    td_doc_bind(&d, &f, f.a.node);
    (void)td_doc_bind_as(&f, f.b.node, lnv_store_model(d.store), NULL, LNV_BINDING_ONE_WAY);
    td_step(&f, 16);
    td_set(&f.area, "one [two] three");
    td_focus(&f.a);
    td_key(&f, (LnvKey)'a', LNV_MOD_PRIMARY);
    td_low = &fail;
    f.a.hook = td_low_hook;
    f.a.hook_in = LNV_UI_EVENT_CHANGE;
    td_drag(&f.a, sizeof(text) - 4u, &f.b, 0u);   /* its end is what can be seen */
    LNV_CHECK(lnv_uidrag_get_(f.ui)->owed != NULL && strcmp(td_text(&f.a), "") == 0);
    f.len = 0u;
    td_drag(&f.area, 5u, &f.b, 0u);
    LNV_CHECK(lnv_uidrag_get_(f.ui)->owed != NULL && td_told(&f, &f.area, "copy"));
    td_text_is(&f.b, "two", __LINE__);
    TD_IS(&f.area, "one [two] three");
    f.a.hook = NULL;
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline)); /* it is tried again at once, not when somebody moves the mouse */
    fail.big = 0u;
    td_step(&f, 16);
    td_step(&f, 16);
    LNV_CHECK(lnv_uidrag_get_(f.ui)->owed == NULL);
    LNV_CHECK(strcmp(td_text(&f.a), text) == 0);
    LNV_CHECK_OK(lnv_store_get(d.store, "doc", &v));
    LNV_CHECK_EQ_U64(v.u.str.len, sizeof(text) - 1u);
    f.tracker.parent = lnv_default_allocator();
    td_close(&f);
    td_doc_close(&d);
}

static LnvValue td_big;

static void td_big_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    self->hook = NULL;
    LNV_CHECK_OK(lnv_node_set(self->f->ui, self->node, LNV_PROP_TEXT, &td_big));
    LNV_CHECK_OK(lnv_node_set_string(self->f->ui, td_convert_node[1]->node, LNV_PROP_TEXT, "else"));
}

/* The text cannot go back because the application has made the source as long as it can be: that is not going to change, so nobody waits for
 * it, no frame is asked for, and it does not turn up in whatever the source shows later. */
static void test_no_room_to_go_back(void)
{
    size_t i;
    memset(&td_big, 0, sizeof(td_big));
    for (i = 0u; i < 2u; ++i) { /* a field with too many bytes, an area with too many lines */
        const size_t len = i == 0u ? 10u << 20 : LNV_TEXT_AREA_MAX_LINES - 1u;
        char *text = (char *)malloc(len);
        int64_t deadline = INT64_MAX;
        TdNode *from;
        TdUi f;
        if (text == NULL || !td_open(&f, 0u)) {
            free(text);
            LNV_CHECK(false);
            return;
        }
        memset(text, i == 0u ? 'a' : '\n', len);
        td_big.type = LNV_VALUE_STRING;
        td_big.u.str.ptr = text;
        td_big.u.str.len = len;
        from = i == 0u ? &f.a : &f.area;
        td_set(from, i == 0u ? "one [two ]three" : "one [two\n]three");
        td_set(&f.b, "xy|");
        from->hook = td_big_hook;
        from->hook_in = LNV_UI_EVENT_CHANGE;
        td_convert_node[1] = &f.b;
        td_drag(from, 5u, &f.b, 0u);
        LNV_CHECK(from->hook == NULL && td_told(&f, from, "copy"));
        LNV_CHECK(lnv_uidrag_get_(f.ui)->owed == NULL);
        td_step(&f, 16);
        td_step(&f, 16);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, from->node, LNV_PROP_TEXT, "uno due tre"));
        td_step(&f, 16);
        td_step(&f, 16);
        td_text_is(from, "uno due tre", __LINE__);
        td_text_is(&f.b, "else", __LINE__);
        td_close(&f);
        free(text);
    }
}

/* ==== What the review found missing ============================================================ */

static void td_other_finger(TdUi *f, LnvEventType type, LnvVec2 at)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = 8u;
    ev.u.pointer.x = at.x;
    ev.u.pointer.y = at.y;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
    td_step(f, 16);
}

/* A press waits for its own finger: another one that is lifted from the control does not end it. */
static void test_two_fingers(void)
{
    TdUi f;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.a, "one [two] three");
    td_other_finger(&f, LNV_EVENT_POINTER_DOWN, td_on(&f.a, 9u));
    td_set(&f.a, "one [two] three");
    td_finger(&f, LNV_EVENT_POINTER_DOWN, td_on(&f.a, 5u));
    td_other_finger(&f, LNV_EVENT_POINTER_UP, td_on(&f.a, 9u));
    LNV_CHECK(lnv_uidrag_get_(f.ui)->text_press.id == f.a.node.id);
    TD_IS(&f.a, "one [two] three");
    td_step(&f, 600);
    LNV_CHECK(td_dragging(&f));
    td_finger(&f, LNV_EVENT_POINTER_CANCEL, td_on(&f.a, 5u));
    td_close(&f);
}

/* Whoever goes on with the keyboard while the button is down has given the press up: nothing is dragged when the pointer moves. */
static void test_focus_goes(void)
{
    TdUi f;
    LnvVec2 p;
    if (!td_open(&f, TD_FONT)) return;
    td_set(&f.a, "one [two] three");
    p = td_on(&f.a, 5u);
    td_down(&f, p);
    LNV_CHECK(lnv_uidrag_get_(f.ui)->text_press.id == f.a.node.id);
    td_key(&f, LNV_KEY_TAB, 0u);
    LNV_CHECK(!td_has_focus(&f.a));
    td_move(&f, lnv_vec2(p.x + 20.0f, p.y));
    LNV_CHECK(!td_dragging(&f));
    td_up(&f, lnv_vec2(p.x + 20.0f, p.y));
    td_close(&f);
}

/* While it composes, no line is drawn: it would be in the place that the text has without what is composed. */
static void test_no_line_while_composing(void)
{
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TdUi f;
        TdNode *n;
        if (!td_open(&f, TD_FONT)) return;
        n = i == 0u ? &f.a : &f.area;
        td_set(n, "one |two three");
        td_focus(n);
        (void)td_foreign(&f, td_at(n, 9u), NULL, LNV_DRAG_ACTION_COPY);
        LNV_CHECK(td_asked(n) && td_ask(n)->mark.h > 0.0f);
        td_compose(&f, "ni hao");
        (void)td_foreign(&f, td_at(n, 9u), NULL, LNV_DRAG_ACTION_COPY);
        LNV_CHECK(td_asked(n) && td_ask(n)->mark.h <= 0.0f);
        td_close(&f);
    }
}

static uint32_t td_row_count(const LnvListModel *m) { LNV_UNUSED(m); return 2u; }
static LnvResult td_row_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out = 1u;
    return LNV_OK;
}
static void td_row_unsubscribe(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static LnvResult td_row_create(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out)
{
    TdNode *row = (TdNode *)user;
    LnvNode n;
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &n);
    LNV_UNUSED(view_type);
    if (r != LNV_OK) return r;
    if (row->node.id == 0u) { /* the first one */
        row->node = n;
        td_listen(row, LNV_UI_EVENT_DRAG_PREPARE);
    }
    *out = n;
    return LNV_OK;
}

static void td_row_bind(LnvUi *ui, LnvNode node, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_set_string(ui, node, LNV_PROP_TEXT, "one two three"));
}

/* A TextField in the row of a list: it is the text that is dragged, not the row, and nobody is told of a row (td_handler looks). */
static void test_in_a_row(void)
{
    static const LnvListModelVtbl vt = {(uint32_t)sizeof(LnvListModelVtbl), td_row_count, NULL, NULL, NULL, td_row_subscribe, td_row_unsubscribe};
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TdUi f;
        LnvListModel model;
        LnvListViewDelegate dg = lnv_list_view_delegate_default();
        TdNode row, list;
        if (!td_open(&f, TD_FONT)) return;
        memset(&row, 0, sizeof(row));
        row.f = &f;
        row.name = "row";
        model.vtbl = &vt;
        dg.create_item = td_row_create;
        dg.bind_item = td_row_bind;
        dg.user = &row;
        td_add(&f, &list, LNV_WIDGET_LIST_VIEW, "list", lnv_rect(10.0f, 225.0f, 220.0f, 70.0f));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, list.node, LNV_PROP_CAN_REORDER, i == 1u));
        LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, list.node, &dg));
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, list.node, &model));
        td_step(&f, 16);
        LNV_CHECK(row.node.id != 0u);
        td_select(&row, 4u, 7u);
        td_set(&f.b, "x|y");
        f.len = 0u;
        td_carry(&row, 5u, td_at(&f.b, 1u));
        LNV_CHECK(td_dragging(&f) && lnv_uidrag_get_(f.ui)->own->by_text);
        td_up(&f, td_at(&f.b, 1u));
        TD_IS(&f.b, "x[two]y");
        LNV_CHECK(strcmp(td_text(&row), "one  three") == 0);
        TD_HEARD(&f, "prepare(row) change(b) change(list)");
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, list.node, NULL));
        td_close(&f);
    }
}

static LnvUi *td_kept;
static uint32_t td_kept_calls;

static LnvResult td_convert_kept(void *user, const LnvValue *in, LnvValue *out, bool to_model)
{
    LNV_UNUSED(user);
    LNV_UNUSED(to_model);
    if (td_kept != NULL) {
        td_kept_calls++;
        LNV_CHECK(td_kept->callback_depth > 0u); /* else this could destroy it */
    }
    *out = *in;
    return LNV_OK;
}

static void td_empty_hook(TdNode *self, LnvUiEvent *ev)
{
    LNV_UNUSED(ev);
    self->hook = NULL;
    LNV_CHECK_OK(lnv_node_set_string(self->f->ui, self->node, LNV_PROP_TEXT, ""));
}

/* What the target runs while it is looked at cannot destroy the window of the source. A handler of the source that leaves nothing of it does
 * not make the text go back behind its end. And the window of the source can go while the text waits for memory. */
static void test_goes_back_and_the_source_changes(void)
{
    static char text[9001];
    size_t i;
    for (i = 0u; i < 3u; ++i) {
        TdUi f, g;
        TdHost h;
        TdDoc d;
        TdFail fail;
        TdNode *from;
        LnvUiDragHost host = td_host(&h);
        memset(text, 'a', sizeof(text) - 1u);
        text[sizeof(text) - 1u] = '\0';
        memset(&fail, 0, sizeof(fail));
        fail.iface = *lnv_default_allocator();
        fail.iface.user = &fail;
        fail.iface.alloc = td_fail_alloc;
        fail.iface.realloc = td_fail_realloc;
        fail.iface.free = td_fail_free;
        if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
        h.ui = f.ui;
        f.tracker.parent = &fail.iface;
        from = i == 1u ? &f.area : &f.a;
        td_doc_open(&d, i == 2u ? text : "one two three", NULL);
        td_doc_bind(&d, &f, from->node);
        (void)td_doc_bind_as(&g, g.b.node, lnv_store_model(d.store), td_convert_kept, LNV_BINDING_ONE_WAY);
        td_step(&f, 16);
        td_step(&g, 16);
        if (i == 2u) {
            td_focus(from);
            td_key(&f, (LnvKey)'a', LNV_MOD_PRIMARY);
        } else {
            td_select(from, 4u, 8u);
        }
        td_carry(from, i == 2u ? sizeof(text) - 4u : 5u, lnv_vec2(500.0f, 20.0f));   /* of a long text the end can be seen */
        (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 0u));
        (void)td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 0u));
        td_low = &fail;
        from->hook = i == 0u ? NULL : i == 1u ? td_empty_hook : td_low_hook;
        from->hook_in = LNV_UI_EVENT_CHANGE;
        td_kept = f.ui;
        td_kept_calls = 0u;
        td_finished(&f, &h, LNV_DRAG_ACTION_COPY);
        td_kept = NULL;
        LNV_CHECK(td_kept_calls > 0u && td_told(&f, from, "copy"));
        if (i == 2u) {
            LNV_CHECK(lnv_uidrag_get_(f.ui)->owed != NULL);
        } else {
            LNV_CHECK(lnv_uidrag_get_(f.ui)->owed == NULL);
            TD_IS(from, i == 0u ? "one [two ]three" : "[two ]");
        }
        f.tracker.parent = lnv_default_allocator();
        td_close(&f); /* all of its memory has to be back */
        td_close(&g);
        td_doc_close(&d);
    }
}

static struct {
    char text[64];
    LnvListModelChangedFn fn;
    void *user;
    LnvListChangeKind kind;
    TdUi *ends;                  /* the drag of this UI is over when the next row gets its text; NULL: none */
    TdHost *host;
    uint32_t bound;
} td_doc_rows;

static LnvResult td_doc_row_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out)
{
    LNV_UNUSED(m);
    td_doc_rows.fn = fn;
    td_doc_rows.user = user;
    *out = 1u;
    return LNV_OK;
}

static void td_doc_row_bind(LnvUi *ui, LnvNode node, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_set_string(ui, node, LNV_PROP_TEXT, td_doc_rows.text));
    td_doc_rows.bound++;
    if (td_doc_rows.ends != NULL) {
        TdUi *f = td_doc_rows.ends;
        td_doc_rows.ends = NULL;
        td_finished(f, td_doc_rows.host, LNV_DRAG_ACTION_COPY);
    }
}

static void td_doc_row_hook(TdNode *self, LnvUiEvent *ev)
{
    LnvListChange change;
    LNV_UNUSED(ev);
    memset(&change, 0, sizeof(change));
    change.kind = td_doc_rows.kind;
    change.count = 2u;
    (void)snprintf(td_doc_rows.text, sizeof(td_doc_rows.text), "%s", td_text(self));
    td_doc_rows.fn(td_doc_rows.user, &change);
}

/* The rows of a list show what is edited beside it, and get the text from their delegate: that also throws away what is dropped there. */
static void test_into_a_row_of_the_same_document(void)
{
    static const LnvListModelVtbl vt = {(uint32_t)sizeof(LnvListModelVtbl), td_row_count, NULL, NULL, NULL, td_doc_row_subscribe, td_row_unsubscribe};
    size_t i;
    for (i = 0u; i < 2u; ++i) {
        TdUi f;
        LnvListModel model;
        LnvListViewDelegate dg = lnv_list_view_delegate_default();
        TdNode row, list, *from;
        if (!td_open(&f, TD_FONT)) return;
        from = i == 0u ? &f.a : &f.area;
        memset(&row, 0, sizeof(row));
        row.f = &f;
        row.name = "row";
        model.vtbl = &vt;
        dg.create_item = td_row_create;
        dg.bind_item = td_doc_row_bind;
        dg.user = &row;
        (void)snprintf(td_doc_rows.text, sizeof(td_doc_rows.text), "one two three");
        td_doc_rows.kind = LNV_LIST_CHANGE_UPDATE;
        td_add(&f, &list, LNV_WIDGET_LIST_VIEW, "list", lnv_rect(10.0f, 225.0f, 220.0f, 70.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, list.node, &dg));
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, list.node, &model));
        td_step(&f, 16);
        td_set(from, "one [two ]three");
        from->hook = td_doc_row_hook;
        from->hook_in = LNV_UI_EVENT_CHANGE;
        td_drag(from, 5u, &row, 0u);
        td_step(&f, 16);
        TD_IS(from, "one [two ]three");
        td_text_is(&row, "one two three", __LINE__);
        LNV_CHECK(td_told(&f, from, "copy"));
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, list.node, NULL));
        td_close(&f);
    }
}

/* The system says that the drag is over while a list in the window of the target is giving its rows their text, and that makes the source
 * tell the list that everything in it is new: the list takes that in when it is through with this. */
static void test_over_while_a_list_takes_in(void)
{
    static const LnvListModelVtbl vt = {(uint32_t)sizeof(LnvListModelVtbl), td_row_count, NULL, NULL, NULL, td_doc_row_subscribe, td_row_unsubscribe};
    LnvListViewDelegate dg = lnv_list_view_delegate_default();
    LnvListModel model;
    LnvListChange change;
    TdNode row, list;
    TdUi f, g;
    TdHost h;
    LnvUiDragHost host = td_host(&h);
    if (!td_open_with(&f, TD_FONT, &host) || !td_open(&g, TD_FONT)) return;
    h.ui = f.ui;
    memset(&row, 0, sizeof(row));
    row.f = &g;
    row.name = "row";
    model.vtbl = &vt;
    dg.create_item = td_row_create;
    dg.bind_item = td_doc_row_bind;
    dg.user = &row;
    (void)snprintf(td_doc_rows.text, sizeof(td_doc_rows.text), "one two three");
    td_add(&g, &list, LNV_WIDGET_LIST_VIEW, "list", lnv_rect(10.0f, 225.0f, 220.0f, 70.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(g.ui, list.node, &dg));
    LNV_CHECK_OK(lnv_list_view_set_model(g.ui, list.node, &model));
    td_step(&g, 16);
    td_set(&f.a, "one [two ]three");
    td_set(&g.b, "xy");
    td_carry(&f.a, 5u, lnv_vec2(500.0f, 20.0f));
    (void)td_over(&g, &h, LNV_DROP_PHASE_OVER, td_at(&g.b, 1u));
    (void)td_over(&g, &h, LNV_DROP_PHASE_DROP, td_at(&g.b, 1u));
    f.a.hook = td_doc_row_hook;
    f.a.hook_in = LNV_UI_EVENT_CHANGE;
    td_doc_rows.kind = LNV_LIST_CHANGE_RESET;
    td_doc_rows.ends = &f;
    td_doc_rows.host = &h;
    memset(&change, 0, sizeof(change));
    change.kind = LNV_LIST_CHANGE_UPDATE;
    change.count = 2u;
    td_doc_rows.fn(td_doc_rows.user, &change);
    td_step(&g, 16);
    LNV_CHECK(td_doc_rows.ends == NULL && td_told(&f, &f.a, "move"));
    TD_IS(&f.a, "one |three");
    td_text_is(&g.b, "xtwo y", __LINE__);
    td_doc_rows.bound = 0u;
    td_step(&g, 16);
    td_step(&g, 16);
    td_text_is(&row, "one three", __LINE__);
    LNV_CHECK_EQ_U64(td_doc_rows.bound, 2u); /* each of the two rows once */
    td_doc_rows.kind = LNV_LIST_CHANGE_UPDATE;
    LNV_CHECK_OK(lnv_list_view_set_model(g.ui, list.node, NULL));
    td_close(&f);
    td_close(&g);
}

typedef struct TdMismatchCtx {
    LnvStore *a_store;
    bool armed;
} TdMismatchCtx;

static void td_mismatch_on_b_change(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TdMismatchCtx *m = (TdMismatchCtx *)user;
    LnvValue v;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (!m->armed) return;
    m->armed = false;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_STRING;
    v.u.str.ptr = "XabYZZ"; /* length 4 + 2 == put_size + put_len with "ab" at offset 1, but not the original doc */
    v.u.str.len = 6u;
    LNV_CHECK_OK(lnv_store_set(m->a_store, "doc", &v));
}

/* KI-1217: two TextFields bound to the same multiline model dragging a selection containing '\n' into itself must delete
 * put_len (not text_len) so '\n' is preserved, and report copy if the text after deletion does not match the original. */
static void test_same_document_multiline_inside(void)
{
    static const struct {
        const char *text;
        uint32_t lo, hi, at;
    } cases[] = {
        { "a\nbx", 0u, 3u, 1u },
        { "ab\ncdx", 0u, 5u, 1u },
        { "ab\ncdx", 0u, 5u, 2u },
        { "a\n\nbx", 0u, 4u, 1u },
        { "a\r\nbx", 0u, 4u, 1u },
    };
    size_t k;
    for (k = 0u; k < sizeof(cases) / sizeof(cases[0]); ++k) {
        TdUi f;
        TdDoc d;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&d, cases[k].text, NULL);
        td_doc_bind(&d, &f, f.a.node);
        td_doc_bind(&d, &f, f.b.node);
        td_step(&f, 16);
        td_select(&f.a, cases[k].lo, cases[k].hi);
        f.len = 0u;
        td_drag(&f.a, cases[k].lo, &f.b, cases[k].at);
        td_step(&f, 16);
        td_text_is(&f.a, cases[k].text, __LINE__);
        td_text_is(&f.b, cases[k].text, __LINE__);
        td_doc_is(&d, cases[k].text, __LINE__);
        LNV_CHECK(td_told(&f, &f.a, "move"));
        td_close(&f);
        td_doc_close(&d);
    }
    /* When after deleting put_len the text does not match the original, treat as not moved (copy) and restore source. */
    {
        TdUi f;
        TdDoc da, db;
        TdMismatchCtx m;
        if (!td_open(&f, TD_FONT)) return;
        td_doc_open(&da, "a\nbx", NULL);
        td_doc_open(&db, "a\nbx", NULL);
        td_doc_bind(&da, &f, f.a.node);
        td_doc_bind(&db, &f, f.b.node);
        td_step(&f, 16);
        memset(&m, 0, sizeof(m));
        m.a_store = da.store;
        m.armed = true;
        LNV_CHECK_OK(lnv_node_on(f.ui, f.b.node, LNV_UI_EVENT_CHANGE, 0u, td_mismatch_on_b_change, &m, NULL));
        td_select(&f.a, 0u, 3u);
        f.len = 0u;
        td_drag(&f.a, 0u, &f.b, 1u);
        td_step(&f, 16);
        LNV_CHECK(!m.armed);
        td_text_is(&f.a, "XabYZZ", __LINE__);
        td_doc_is(&da, "XabYZZ", __LINE__);
        LNV_CHECK(td_told(&f, &f.a, "copy"));
        td_close(&f);
        td_doc_close(&da);
        td_doc_close(&db);
    }
}

/* KI-2164: moving a short selection across a distance wider than half the TextArea undo budget must not wipe
 * undo history, must undo/redo in one step, and must evict as an atomic pair when the budget fills later. */
static void test_move_over_budget_keeps_undo(void)
{
    TdUi f;
    if (!td_open(&f, 0u)) return;
    LNV_CHECK_OK(lnv_text_area_set_undo_budget_for_test_(f.ui, f.area.node, 22u));

    /* 14-byte single-line document: single-replace move would need 2*14+2 = 30 B > 22 B budget. */
    td_set(&f.area, "|heaaaaaaaaaawo");
    td_paste(&f.area, "!");
    TD_IS(&f.area, "!|heaaaaaaaaaawo");

    /* Drag "he" (2 B) across the middle to the end (byte 15): paired undo needs only (2+2)*2 = 8 B. */
    td_select(&f.area, 1u, 3u);
    td_drag(&f.area, 2u, &f.area, 15u);
    TD_IS(&f.area, "!aaaaaaaaaawo[he]");

    /* One undo restores the move with selection; a second undo restores the earlier paste. */
    td_undo(&f.area);
    TD_IS(&f.area, "![he]aaaaaaaaaawo");
    td_undo(&f.area);
    TD_IS(&f.area, "|heaaaaaaaaaawo");
    td_redo(&f.area);
    TD_IS(&f.area, "!|heaaaaaaaaaawo");
    td_redo(&f.area);
    TD_IS(&f.area, "!aaaaaaaaaawo[he]");

    /* Also drag to the left across the middle. */
    td_drag(&f.area, 14u, &f.area, 1u);
    TD_IS(&f.area, "![he]aaaaaaaaaawo");
    td_undo(&f.area);
    TD_IS(&f.area, "!aaaaaaaaaawo[he]");
    td_redo(&f.area);
    TD_IS(&f.area, "![he]aaaaaaaaaawo");

    /* Budget eviction must drop the paired move entries together (never leaving a half-undone move). */
    td_set(&f.area, "|heaaaaaaaaaawo");
    td_select(&f.area, 0u, 2u);
    td_drag(&f.area, 1u, &f.area, 14u);
    TD_IS(&f.area, "aaaaaaaaaawo[he]");
    td_select(&f.area, 0u, 0u);
    /* Inserting 16 B (18 B undo entry) + 8 B move = 26 B > 22 B budget -> entire move pair is evicted atomically. */
    td_paste(&f.area, "0123456789abcdef");
    td_undo(&f.area);
    TD_IS(&f.area, "|aaaaaaaaaawohe");
    /* Further undo must be a no-op (not delete "he" without putting it back). */
    td_undo(&f.area);
    TD_IS(&f.area, "|aaaaaaaaaawohe");

    td_close(&f);
}

/* ==== Suite =================================================================================== */

LNV_TEST_SUITE(ui_drag_text) = {
    {"ui.text_drag.two_fingers", test_two_fingers},
    {"ui.text_drag.focus_goes", test_focus_goes},
    {"ui.text_drag.no_line_while_composing", test_no_line_while_composing},
    {"ui.text_drag.in_a_row", test_in_a_row},
    {"ui.text_drag.into_a_row_of_the_same_document", test_into_a_row_of_the_same_document},
    {"ui.text_drag.over_while_a_list_takes_in", test_over_while_a_list_takes_in},
    {"ui.text_drag.same_document", test_same_document},
    {"ui.text_drag.same_document_multiline_inside", test_same_document_multiline_inside},
    {"ui.text_drag.same_document_random", test_same_document_random},
    {"ui.text_drag.same_document_in_windows", test_same_document_in_windows},
    {"ui.text_drag.same_document_in_combo_box", test_same_document_in_combo_box},
    {"ui.text_drag.same_document_without_memory", test_same_document_without_memory},
    {"ui.text_drag.source_is_behind", test_source_is_behind},
    {"ui.text_drag.out_of_a_combo_box", test_out_of_a_combo_box},
    {"ui.text_drag.out_of_a_combo_box_with_items", test_out_of_a_combo_box_with_items},
    {"ui.text_drag.combo_box_only_pressed", test_combo_box_only_pressed},
    {"ui.text_drag.target_is_behind", test_target_is_behind},
    {"ui.text_drag.other_documents", test_other_documents},
    {"ui.text_drag.converters_that_destroy", test_converters_that_destroy},
    {"ui.text_drag.target_binds_one_way", test_target_binds_one_way},
    {"ui.text_drag.unwilling_models", test_unwilling_models},
    {"ui.text_drag.models_that_say_it_late", test_models_that_say_it_late},
    {"ui.text_drag.goes_back", test_goes_back},
    {"ui.text_drag.target_goes_with_what_is_around_it", test_target_goes_with_what_is_around_it},
    {"ui.text_drag.as_many_as_before", test_as_many_as_before},
    {"ui.text_drag.as_long_as_before", test_as_long_as_before},
    {"ui.text_drag.over_while_the_target_goes", test_over_while_the_target_goes},
    {"ui.text_drag.two_go_back", test_two_go_back},
    {"ui.text_drag.no_room_to_go_back", test_no_room_to_go_back},
    {"ui.text_drag.goes_back_without_memory", test_goes_back_without_memory},
    {"ui.text_drag.windows_that_go", test_windows_that_go},
    {"ui.text_drag.source_goes_while_it_is_put_in", test_source_goes_while_it_is_put_in},
    {"ui.text_drag.goes_back_and_the_source_changes", test_goes_back_and_the_source_changes},
    {"ui.text_drag.dropped_twice", test_dropped_twice},
    {"ui.text_drag.selected_elsewhere_when_it_is_over", test_selected_elsewhere_when_it_is_over},
    {"ui.text_drag.over_in_an_update", test_over_in_an_update},
    {"ui.text_drag.same_document_by_another_name", test_same_document_by_another_name},
    {"ui.text_drag.model_with_its_own_spelling", test_model_with_its_own_spelling},
    {"ui.text_drag.not_the_same_document", test_not_the_same_document},
    {"ui.text_drag.property_numbers", test_property_numbers},
    {"ui.text_drag.press_in_selection", test_press_in_selection},
    {"ui.text_drag.other_presses", test_other_presses},
    {"ui.text_drag.move_within", test_move_within},
    {"ui.text_drag.copy_within", test_copy_within},
    {"ui.text_drag.drop_on_itself", test_drop_on_itself},
    {"ui.text_drag.cancelled", test_cancelled},
    {"ui.text_drag.move_between", test_move_between},
    {"ui.text_drag.lines_into_a_field", test_lines_into_a_field},
    {"ui.text_drag.max_length", test_max_length},
    {"ui.text_drag.changed_by_handlers", test_changed_by_handlers},
    {"ui.text_drag.long_selection", test_long_selection},
    {"ui.text_drag.source_is_locked", test_source_is_locked},
    {"ui.text_drag.other_text_in_drop", test_other_text_in_drop},
    {"ui.text_drag.more_handlers", test_more_handlers},
    {"ui.text_drag.limit_of_a_handler", test_limit_of_a_handler},
    {"ui.text_drag.who_takes_nothing", test_who_takes_nothing},
    {"ui.text_drag.around_the_control", test_around_the_control},
    {"ui.text_drag.who_gives_what", test_who_gives_what},
    {"ui.text_drag.drags_of_the_application", test_drags_of_the_application},
    {"ui.text_drag.handlers_of_the_application", test_handlers_of_the_application},
    {"ui.text_drag.drop_types_of_the_application", test_drop_types_of_the_application},
    {"ui.text_drag.prepare", test_prepare},
    {"ui.text_drag.out_of_the_window", test_out_of_the_window},
    {"ui.text_drag.from_other_programs", test_from_other_programs},
    {"ui.text_drag.from_other_programs_failed", test_from_other_programs_failed},
    {"ui.text_drag.another_type", test_another_type},
    {"ui.text_drag.edge_scroll", test_edge_scroll},
    {"ui.text_drag.wrapped_scrolled_scaled", test_wrapped_scrolled_scaled},
    {"ui.text_drag.whole_characters", test_whole_characters},
    {"ui.text_drag.two_directions", test_two_directions},
    {"ui.text_drag.input_method", test_input_method},
    {"ui.text_drag.finger", test_finger},
    {"ui.text_drag.pen", test_pen},
    {"ui.text_drag.picture", test_picture},
    {"ui.text_drag.in_other_controls", test_in_other_controls},
    {"ui.text_drag.not_in_these", test_not_in_these},
    {"ui.text_drag.told_like_pasting", test_told_like_pasting},
    {"ui.text_drag.out_of_memory", test_out_of_memory},
    {"ui.text_drag.random", test_random},
    {"ui.text_drag.move_over_budget_keeps_undo", test_move_over_budget_keeps_undo},
};
LNV_TEST_SUITE_COUNT(ui_drag_text);
