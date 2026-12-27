/* LogView, see log_view.h.
 * SPDX-License-Identifier: MIT */
#include "log_view.h"
#include "lunivect/render2d_text.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_widgets.h"

#include <math.h>

typedef struct LogView { /* all 0 at first */
    LogViewSource source;
    LogViewRange selected;
    uint64_t anchor, caret; /* the selection goes from one to the other, in either direction */
    LnvVec2 pointer;
    bool dragging;
    bool arranged;
    float row_height;    /* 0 until there is a font */
    LnvRect area;        /* last box from arrange, so set_source/set_count can sync ScrollArea before the next frame */
    LnvTextLayout *text; /* the lines in view, made for: */
    LogViewRange text_lines;
    double text_row_height;
    uint64_t text_key;
    LnvColor8 text_color;
    LnvPropId selection_color;
    LnvUiEventType on_activate;
    char spoken[LOG_VIEW_MAX_LINE + 1u]; /* the last line that a screen reader has asked for */
} LogView;

/* Where the content is, and which lines are in view. */
static LnvScrollState scroll_of(const LnvWidgetSelf *self)
{
    LnvScrollState scroll = lnv_scroll_state_init();
    (void)lnv_scroll_area_state(self->ui, self->node, &scroll);
    return scroll;
}

static uint64_t line_at(const LnvWidgetSelf *self, LnvVec2 at)
{
    const LnvScrollState scroll = scroll_of(self);
    uint64_t line;
    (void)lnv_scroll_row_at(&scroll, at.y, &line); /* beside the lines it is the nearest one */
    return line;
}

static bool is_selected(LogViewRange r, uint64_t line) { return line >= r.first && line - r.first < r.count; }

/* A line for the screen; `buf` has LOG_VIEW_MAX_LINE bytes. What would begin another line in a layout, such as the \r of a file
 * from Windows, becomes spaces: all lines below would be one too low. */
static size_t read_line(const LogView *s, uint64_t line, char *buf)
{
    size_t n, i;
    if (s->source.read == NULL || line >= s->source.count) return 0u;
    n = s->source.read(s->source.user, line, buf, LOG_VIEW_MAX_LINE);
    for (i = 0u; i < n; ++i) {
        if ((buf[i] >= '\n' && buf[i] <= '\r') || (buf[i] >= '\x1C' && buf[i] <= '\x1E')) buf[i] = ' ';
        else if (n - i >= 2u && memcmp(buf + i, "\xC2\x85", 2u) == 0) memset(buf + i, ' ', 2u);
        else if (n - i >= 3u && memcmp(buf + i, "\xE2\x80\xA8", 3u) == 0) memset(buf + i, ' ', 3u); /* U+2028 */
        else if (n - i >= 3u && memcmp(buf + i, "\xE2\x80\xA9", 3u) == 0) memset(buf + i, ' ', 3u);
    }
    return n;
}

/* Append lines until there are `max` bytes. */
static LnvResult read_lines(const LogView *s, LogViewRange r, size_t max, LnvStrBuf *text)
{
    char line[LOG_VIEW_MAX_LINE];
    LnvResult result = LNV_OK;
    uint64_t i;
    for (i = 0u; result == LNV_OK && i < r.count && text->len + sizeof(line) < max; ++i) {
        result = lnv_strbuf_append(text, lnv_str_make(line, read_line(s, r.first + i, line)));
        if (result == LNV_OK) result = lnv_strbuf_append_char(text, '\n');
    }
    return result;
}

/* ---- layout and drawing ---- */

static LnvResult on_init(const LnvWidgetSelf *self)
{
    LogView *s = (LogView *)self->state;
    const LnvResult r = lnv_ui_find_property(self->ui, "selectionColor", &s->selection_color);
    return r == LNV_OK ? lnv_ui_find_event(self->ui, "onLineActivate", &s->on_activate) : r;
}
static void on_fini(const LnvWidgetSelf *self) { lnv_text_layout_destroy(((LogView *)self->state)->text); }

static LnvMeasureResult on_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LogView *s = (LogView *)self->state;
    LnvTextLayout *sample;
    LnvTextMetrics metrics;
    LnvMeasureResult m;
    if (lnv_widget_make_text(self, "0", 1u, 0.0f, 0.0f, &sample) == LNV_OK) { /* the font may be another one now */
        lnv_text_layout_metrics(sample, &metrics);
        lnv_text_layout_destroy(sample);
        s->row_height = metrics.height + 2.0f;
    }
    m.size = lnv_vec2(lnv_clampf(480.0f, c.min_width, c.max_width), lnv_clampf(12.0f * s->row_height, c.min_height, c.max_height));
    m.baseline = NAN;
    return m;
}

static void set_scroll_content(LnvUi *ui, LnvNode node, const LogView *s)
{
    LnvScrollContent c = lnv_scroll_content_default();
    c.flags = LNV_SCROLL_STICK_BOTTOM;
    c.area = s->area;
    c.row_height = (double)s->row_height;
    c.row_count = s->source.count;
    (void)lnv_scroll_area_set_content(ui, node, &c, NULL);
}

static void on_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    LogView *s = (LogView *)self->state;
    s->area = box;
    s->arranged = true;
    set_scroll_content(self->ui, self->node, s);
}

/* One layout for all lines in view. `draw` runs in each frame, so it is kept until something else is needed. */
static void update_text(const LnvWidgetSelf *self, const LnvScrollState *scroll)
{
    LogView *s = (LogView *)self->state;
    const LogViewRange view = {scroll->first_row, scroll->rows_in_view};
    LnvTextStyle style;
    LnvStrBuf text;
    uint64_t key;
    if (lnv_node_text_style(self->ui, self->node, &style, &key) != LNV_OK) return;
    if (s->text != NULL && s->text_lines.first == view.first && s->text_lines.count == view.count && s->text_key == key &&
        s->text_row_height == scroll->row_height && memcmp(&s->text_color, &style.color, sizeof(style.color)) == 0) return;
    lnv_text_layout_destroy(s->text);
    s->text = NULL;
    s->text_lines = view;
    s->text_key = key;
    s->text_row_height = scroll->row_height;
    s->text_color = style.color;
    lnv_strbuf_init(&text, lnv_context_allocator(lnv_ui_context(self->ui)));
    if (read_lines(s, view, SIZE_MAX, &text) == LNV_OK) {
        (void)lnv_widget_make_text(self, text.data, text.len, 0.0f, (float)scroll->row_height, &s->text);
    }
    lnv_strbuf_destroy(&text);
}

static void on_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LogView *s = (LogView *)self->state;
    const LnvScrollState scroll = scroll_of(self);
    LnvPaint paint;
    LnvValue color;
    uint32_t i;
    LNV_UNUSED(bounds); /* background and border are there already */
    if (scroll.rows_in_view == 0u || lnv_node_get(self->ui, self->node, s->selection_color, &color) != LNV_OK) return;
    paint = lnv_paint_solid(color.u.color);
    update_text(self, &scroll);
    lnv_canvas_push_clip_rect(canvas, scroll.view);
    for (i = 0u; i < scroll.rows_in_view; ++i) {
        const uint64_t line = scroll.first_row + i;
        if (is_selected(s->selected, line)) lnv_canvas_fill_rect(canvas, lnv_scroll_row_rect(&scroll, line), &paint);
    }
    if (s->text != NULL) lnv_canvas_draw_text_layout(canvas, s->text, lnv_vec2(scroll.view.x + 6.0f, scroll.first_row_y));
    lnv_canvas_pop(canvas);
}

/* ---- input ---- */

/* Handlers of the application run in here and may destroy the node: do not touch the state after it. */
static void select_lines(const LnvWidgetSelf *self, uint64_t anchor, uint64_t caret, bool reveal)
{
    LogView *s = (LogView *)self->state;
    const LnvScrollState scroll = scroll_of(self);
    const LogViewRange before = s->selected;
    LogViewRange now;
    uint64_t line;
    if (caret >= s->source.count) return;
    now.first = anchor < caret ? anchor : caret;
    now.count = (anchor < caret ? caret : anchor) - now.first + 1u;
    s->selected = now;
    s->anchor = anchor;
    s->caret = caret;
    if (now.first != before.first || now.count != before.count) {
        lnv_node_invalidate_render(self->ui, self->node);
        for (line = scroll.first_row; lnv_scroll_row_in_view(&scroll, line); ++line) {
            if (is_selected(before, line) == is_selected(now, line)) continue;
            lnv_node_semantic_states_changed(self->ui, self->node, lnv_scroll_row_id(line), LNV_SEM_STATE_SELECTED);
        }
        (void)lnv_ui_dispatch(self->ui, self->node, LNV_UI_EVENT_SELECTION_CHANGE, &now);
    }
    if (reveal) (void)lnv_scroll_area_reveal_row(self->ui, self->node, caret, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false);
}

static bool copy_selection(const LnvWidgetSelf *self)
{
    const LogView *s = (const LogView *)self->state;
    LnvStrBuf text;
    LnvResult r;
    lnv_strbuf_init(&text, lnv_context_allocator(lnv_ui_context(self->ui)));
    r = read_lines(s, s->selected, LOG_VIEW_MAX_COPY, &text); /* never all of a log without end */
    if (r == LNV_OK && text.len > 0u) r = lnv_ui_set_clipboard_text(self->ui, lnv_strbuf_cstr(&text));
    lnv_strbuf_destroy(&text);
    return r == LNV_OK;
}

static bool open_line(const LnvWidgetSelf *self, const LogView *s)
{
    const uint64_t line = s->caret;
    return s->selected.count > 0u && lnv_ui_dispatch(self->ui, self->node, s->on_activate, &line) == LNV_OK;
}

static bool on_key(const LnvWidgetSelf *self, const LnvKeyEventData *key)
{
    LogView *s = (LogView *)self->state;
    const LnvKeyMods mods = lnv_key_mods_normalize(key->mods);
    const uint64_t in_view = scroll_of(self).rows_in_view, page = in_view > 3u ? in_view - 3u : 1u;
    const uint64_t last = s->source.count - 1u, at = s->caret;
    uint64_t to = 0u;
    if (s->source.count == 0u) return false;
    if (mods == LNV_MOD_PRIMARY && key->key == (LnvKey)'c') return copy_selection(self);
    if (mods == LNV_MOD_PRIMARY && key->key == (LnvKey)'a') {
        select_lines(self, 0u, last, false);
        return true;
    }
    if ((mods & ~LNV_MOD_SHIFT) != 0u) return false;
    switch (key->key) {
    case LNV_KEY_UP: to = at > 0u ? at - 1u : 0u; break;
    case LNV_KEY_DOWN: to = s->selected.count == 0u ? 0u : at < last ? at + 1u : last; break;
    case LNV_KEY_PAGEUP: to = at > page ? at - page : 0u; break;
    case LNV_KEY_PAGEDOWN: to = last - at > page ? at + page : last; break;
    case LNV_KEY_HOME: break;
    case LNV_KEY_END: to = last; break;
    case LNV_KEY_RETURN: return open_line(self, s);
    default: return false;
    }
    select_lines(self, mods == LNV_MOD_SHIFT ? s->anchor : to, to, true);
    return true;
}

static bool on_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    LogView *s = (LogView *)self->state;
    uint64_t line;
    switch (e->type) {
    case LNV_UI_EVENT_POINTER_DOWN: /* a finger comes here only when it has tapped or rested, not when it scrolls */
        line = line_at(self, e->position);
        if (e->input->u.pointer.button == LNV_BUTTON_RIGHT && !is_selected(s->selected, line)) select_lines(self, line, line, false);
        if (e->input->u.pointer.button != LNV_BUTTON_LEFT) return false; /* a menu of the application is for what is selected now */
        s->dragging = lnv_node_capture_pointer(self->ui, self->node, e->input->u.pointer.pointer_id) == LNV_OK;
        s->pointer = e->position;
        select_lines(self, (e->input->u.pointer.mods & LNV_MOD_SHIFT) != 0u ? s->anchor : line, line, false);
        return true;
    case LNV_UI_EVENT_POINTER_MOVE:
        if (!s->dragging) return false;
        s->pointer = e->position;
        select_lines(self, s->anchor, line_at(self, e->position), false);
        (void)lnv_scroll_area_follow_pointer(self->ui, self->node, e); /* outside of the view: scroll, and SCROLL comes */
        return true;
    case LNV_UI_EVENT_SCROLL:
        if (s->dragging && lnv_node_eq(e->target, self->node)) select_lines(self, s->anchor, line_at(self, s->pointer), false);
        return false;
    case LNV_UI_EVENT_POINTER_UP:
    case LNV_UI_EVENT_POINTER_CANCEL: s->dragging = false; return false;
    case LNV_UI_EVENT_DOUBLE_CLICK: /* of any button */
        return ((const LnvClickEventArgs *)e->args)->button == LNV_BUTTON_LEFT && open_line(self, s);
    case LNV_UI_EVENT_KEY_DOWN: return on_key(self, &e->input->u.key);
    default: return false;
    }
}

/* ---- screen readers: each line in view is an item of the list, which the UI makes ---- */

static LnvResult on_row(const LnvWidgetSelf *self, uint64_t line, LnvSemanticInfo *info)
{
    LogView *s = (LogView *)self->state;
    if (line >= s->source.count) return LNV_ERR_NOT_FOUND;
    s->spoken[read_line(s, line, s->spoken)] = '\0';
    info->base.name = s->spoken;
    info->base.states = is_selected(s->selected, line) ? LNV_SEM_STATE_SELECTED : 0u;
    info->base.actions |= LNV_SEM_ACTION_SELECT;
    return LNV_OK;
}

static LnvResult on_row_action(const LnvWidgetSelf *self, uint64_t line, uint32_t action, const LnvValue *arg)
{
    const LogView *s = (const LogView *)self->state;
    LNV_UNUSED(arg);
    if (line >= s->source.count) return LNV_ERR_NOT_FOUND;
    if (action != LNV_SEM_ACTION_SELECT) return LNV_ERR_UNSUPPORTED;
    select_lines(self, line, line, true);
    return LNV_OK;
}

static uint64_t on_focused_row(const LnvWidgetSelf *self)
{
    const LogView *s = (const LogView *)self->state;
    return s->selected.count > 0u && s->caret < s->source.count ? s->caret : UINT64_MAX;
}

static LnvResult on_info(const LnvWidgetSelf *self, uint32_t id, LnvSemanticInfo *info)
{
    LNV_UNUSED(self);
    if (id != 0u) return LNV_ERR_NOT_FOUND;
    info->flags |= LNV_SEM_FLAG_MULTISELECT;
    return LNV_OK;
}

/* ---- the class ---- */

LnvResult log_view_register(LnvUi *ui)
{
    static LnvWidgetCallbacks cb; /* has to outlive the UI. The rest is copied; it is static only to be 0 at first */
    static LnvPropertyDesc color;
    static LnvStyleSetter setters[4];
    static LnvStyleRule rules[2];
    static const LnvEventDesc events[2] = {{"onSelectionChange", LNV_ROUTING_BUBBLE}, {"onLineActivate", LNV_ROUTING_BUBBLE}};
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvResult r = lnv_ui_register_widget_scroll_area(ui);
    if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    cb = lnv_widget_callbacks_init();
    cb.init = on_init;
    cb.fini = on_fini;
    cb.measure = on_measure;
    cb.arrange = on_arrange;
    cb.draw = on_draw;
    cb.event = on_event;
    cb.semantic_info = on_info;
    cb.semantic_row = on_row;
    cb.semantic_row_action = on_row_action;
    cb.semantic_focused_row = on_focused_row;
    color.name = "selectionColor";
    color.type = LNV_VALUE_COLOR;
    color.flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_BINDABLE;
    setters[0].property = "fontFamily"; /* the rest is the look of ScrollArea */
    setters[0].token = "font.mono";
    setters[1].property = "selectionColor";
    setters[1].token = "color.list.selected";
    rules[0].setters = setters;
    rules[0].setter_count = 2u;
    setters[2].property = "foreground";
    setters[2].token = "color.textDisabled";
    setters[3].property = "selectionColor";
    setters[3].token = "color.list.hover"; /* gray */
    rules[1].states = LNV_STATE_DISABLED;
    rules[1].setters = &setters[2];
    rules[1].setter_count = 2u;
    d.name = LOG_VIEW_CLASS;
    d.base = "ScrollArea";
    d.properties = &color;
    d.property_count = 1u;
    d.events = events;
    d.event_count = LNV_ARRAY_COUNT(events);
    d.semantic_role = LNV_ROLE_LIST;
    d.focusable = true;
    d.callbacks = &cb;
    d.state_size = sizeof(LogView);
    d.default_rules = rules;
    d.default_rule_count = LNV_ARRAY_COUNT(rules);
    return lnv_ui_register_widget(ui, &d, NULL);
}

/* ---- for the application ---- */

/* The state can move, so nobody keeps the pointer. NULL if `node` is not a LogView. */
static LogView *state_of(LnvUi *ui, LnvNode node)
{
    LnvWidgetClassId id = 0u;
    void *state = NULL;
    if (lnv_ui_find_widget(ui, LOG_VIEW_CLASS, &id) != LNV_OK) return NULL;
    return lnv_node_widget_state(ui, node, id, &state) == LNV_OK ? (LogView *)state : NULL;
}

LnvResult log_view_set_source(LnvUi *ui, LnvNode node, const LogViewSource *source)
{
    LogView *s = state_of(ui, node);
    LnvResult r;
    if (s == NULL || source == NULL || source->read == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&s->selected, 0, sizeof(s->selected));
    s->anchor = s->caret = 0u;
    s->source = *source;
    s->text_lines.count = 0u; /* read again */
    r = log_view_set_count(ui, node, source->count);
    if (r == LNV_OK) lnv_node_semantics_changed(ui, node, 0u, LNV_SEM_CHANGE_STRUCTURE);
    return r;
}

LnvResult log_view_set_count(LnvUi *ui, LnvNode node, uint64_t count)
{
    LogView *s = state_of(ui, node);
    if (s == NULL || s->source.read == NULL || count < s->source.count) return LNV_ERR_INVALID_ARGUMENT;
    s->source.count = count;
    if (s->arranged && s->row_height > 0.0f) set_scroll_content(ui, node, s);
    lnv_node_invalidate_layout(ui, node);
    return LNV_OK;
}

LogViewRange log_view_selection(LnvUi *ui, LnvNode node)
{
    const LogView *s = state_of(ui, node);
    LogViewRange none = {0u, 0u};
    return s != NULL ? s->selected : none;
}
