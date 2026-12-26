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
    LnvVec2 pointer; bool dragging;
    float row_h;       /* 0 until there is a font */
    uint64_t text_key;
    LnvTextLayout *text; /* the lines in view, made for: */
    LogViewRange text_lines;
    LnvColor8 text_color;
    LnvPropId selection_color; LnvUiEventType on_activate;
    char spoken[LOG_VIEW_MAX_LINE + 1u]; /* the last line that a screen reader has asked for */
} LogView;

/* ---- where things are ---- */

static LogViewRange lines_in_view(const LnvWidgetSelf *self, LnvScrollState *out_scroll) /* out_scroll can be NULL */
{
    const LogView *s = (const LogView *)self->state;
    LnvScrollState scroll = lnv_scroll_state_init();
    LogViewRange r = {0u, 0u};
    const LnvResult found = lnv_scroll_area_state(self->ui, self->node, &scroll);
    if (out_scroll != NULL) *out_scroll = scroll;
    if (found != LNV_OK || s->row_h <= 0.0f) return r;
    if (scroll.y > 0.0) r.first = (uint64_t)(scroll.y / (double)s->row_h);
    if (r.first < s->source.count) r.count = (uint64_t)(scroll.view.h / s->row_h) + 2u; /* two can be cut off */
    if (r.count > s->source.count - r.first) r.count = s->source.count - r.first;
    return r;
}

static LnvRect rect_of(const LogView *s, const LnvScrollState *scroll, LogViewRange r)
{
    const float y = scroll->view.y + (float)((double)r.first * (double)s->row_h - scroll->y); /* first subtract, as double */
    return lnv_rect(scroll->view.x, y, scroll->view.w, (float)r.count * s->row_h);
}

static uint64_t line_at(const LnvWidgetSelf *self, LnvVec2 at)
{
    const LogView *s = (const LogView *)self->state;
    LnvScrollState scroll;
    double line;
    if (lines_in_view(self, &scroll).count == 0u) return 0u;
    line = floor((scroll.y + (double)(at.y - scroll.view.y)) / (double)s->row_h);
    return line < 0.0 ? 0u : line < (double)s->source.count ? (uint64_t)line : s->source.count - 1u;
}

/* The number of a line for screen readers: unique among the lines in view, and never 0. */
static uint32_t id_of(uint64_t line) { return (uint32_t)(line % 0x7FFFFFFFu) + 1u; }

/* Append lines until there are `max` bytes. */
static LnvResult read_lines(const LogView *s, LogViewRange r, size_t max, LnvStrBuf *text)
{
    char line[LOG_VIEW_MAX_LINE];
    LnvResult result = LNV_OK;
    uint64_t i;
    for (i = 0u; result == LNV_OK && i < r.count && text->len + sizeof(line) < max; ++i) {
        const size_t n = s->source.read(s->source.user, r.first + i, line, sizeof(line));
        result = lnv_strbuf_append(text, lnv_str_make(line, n));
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

static LnvTextLayout *make_text(const LnvWidgetSelf *self, LnvStr text, const LnvTextStyle *style, float line_height)
{
    LnvTextLayoutDesc d = lnv_text_layout_desc_default();
    LnvTextLayout *layout = NULL;
    d.fonts = lnv_ui_fonts(self->ui);
    d.text = text.ptr;
    d.text_len = text.len;
    d.styles = style;
    d.style_count = 1u;
    d.wrap = LNV_TEXT_WRAP_NONE;
    d.line_height = line_height / style->size; /* 0: as the font wants it */
    (void)lnv_text_layout_create(lnv_ui_text_engine(self->ui), &d, &layout);
    return layout; /* NULL if there is no memory: nothing to see, and the next frame tries again */
}

static LnvMeasureResult on_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LogView *s = (LogView *)self->state;
    LnvTextLayout *sample = NULL;
    LnvTextMetrics metrics;
    LnvTextStyle style;
    LnvMeasureResult m;
    uint64_t key = 0u;
    if (lnv_node_text_style(self->ui, self->node, &style, &key) == LNV_OK && key != s->text_key) { /* another font or size */
        sample = make_text(self, lnv_str_make("0", 1u), &style, 0.0f);
    }
    if (sample != NULL) {
        lnv_text_layout_metrics(sample, &metrics);
        lnv_text_layout_destroy(sample);
        s->row_h = ceilf(metrics.height) + 2.0f;
        s->text_key = key;
        s->text_lines.count = 0u; /* make the text again */
    }
    m.size = lnv_vec2(lnv_clampf(480.0f, c.min_width, c.max_width), lnv_clampf(12.0f * s->row_h, c.min_height, c.max_height));
    m.baseline = NAN;
    return m;
}

static void on_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    const LogView *s = (const LogView *)self->state;
    LnvScrollContent c = lnv_scroll_content_default();
    c.flags = LNV_SCROLL_STICK_BOTTOM;
    c.area = box;
    c.height = (double)s->source.count * (double)s->row_h;
    (void)lnv_scroll_area_set_content(self->ui, self->node, &c, NULL);
}

/* One layout for all lines in view. `draw` runs in each frame, so it is kept until other lines or another color are needed. */
static void update_text(const LnvWidgetSelf *self, LogViewRange view)
{
    LogView *s = (LogView *)self->state;
    LnvTextStyle style;
    LnvStrBuf text;
    if (lnv_node_text_style(self->ui, self->node, &style, NULL) != LNV_OK) return;
    if (s->text != NULL && s->text_lines.first == view.first && s->text_lines.count == view.count &&
        memcmp(&s->text_color, &style.color, sizeof(style.color)) == 0) return;
    lnv_text_layout_destroy(s->text);
    s->text = NULL;
    s->text_lines = view;
    s->text_color = style.color;
    lnv_strbuf_init(&text, lnv_context_allocator(lnv_ui_context(self->ui)));
    if (read_lines(s, view, SIZE_MAX, &text) == LNV_OK) s->text = make_text(self, lnv_strbuf_view(&text), &style, s->row_h);
    lnv_strbuf_destroy(&text);
}

static void on_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LogView *s = (LogView *)self->state;
    LnvScrollState scroll;
    const LogViewRange view = lines_in_view(self, &scroll);
    LnvPaint paint;
    LnvValue color;
    LNV_UNUSED(bounds); /* background and border are there already */
    if (view.count == 0u || lnv_node_get(self->ui, self->node, s->selection_color, &color) != LNV_OK) return;
    paint = lnv_paint_solid(color.u.color);
    update_text(self, view);
    lnv_canvas_push_clip_rect(canvas, scroll.view);
    lnv_canvas_fill_rect(canvas, rect_of(s, &scroll, s->selected), &paint);
    if (s->text != NULL) lnv_canvas_draw_text_layout(canvas, s->text, lnv_vec2(scroll.view.x + 6.0f, rect_of(s, &scroll, view).y));
    lnv_canvas_pop(canvas);
}

/* ---- input ---- */

/* Handlers of the application run in here and may destroy the node: do not touch the state after it. */
static void select_lines(const LnvWidgetSelf *self, uint64_t anchor, uint64_t caret, bool reveal)
{
    LogView *s = (LogView *)self->state;
    const double y = (double)caret * (double)s->row_h, h = (double)s->row_h;
    const LogViewRange before = s->selected;
    LogViewRange now;
    if (caret >= s->source.count) return;
    now.first = anchor < caret ? anchor : caret;
    now.count = (anchor < caret ? caret : anchor) - now.first + 1u;
    s->selected = now;
    s->anchor = anchor;
    s->caret = caret;
    if (now.first != before.first || now.count != before.count) {
        lnv_node_invalidate_render(self->ui, self->node);
        lnv_node_semantic_states_changed(self->ui, self->node, id_of(caret), LNV_SEM_STATE_SELECTED);
        (void)lnv_ui_dispatch(self->ui, self->node, LNV_UI_EVENT_SELECTION_CHANGE, &now);
    }
    if (reveal) (void)lnv_scroll_area_reveal(self->ui, self->node, NAN, y, 0.0, h, LNV_LIST_SCROLL_NEAREST, false);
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
    const uint64_t in_view = lines_in_view(self, NULL).count, page = in_view > 3u ? in_view - 3u : 1u;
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
        if (e->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        s->dragging = lnv_node_capture_pointer(self->ui, self->node, e->input->u.pointer.pointer_id) == LNV_OK;
        s->pointer = e->position;
        line = line_at(self, e->position);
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
    case LNV_UI_EVENT_DOUBLE_CLICK: return open_line(self, s);
    case LNV_UI_EVENT_KEY_DOWN: return on_key(self, &e->input->u.key);
    default: return false;
    }
}

/* ---- screen readers: each line in view is an item of the list ---- */

static uint64_t line_of(const LnvWidgetSelf *self, uint32_t id)
{
    const uint64_t first = lines_in_view(self, NULL).first;
    return first + ((uint64_t)(id - 1u) + 0x7FFFFFFFu - first % 0x7FFFFFFFu) % 0x7FFFFFFFu;
}

static uint32_t on_children(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    const LogViewRange view = lines_in_view(self, NULL);
    uint32_t i;
    for (i = 0u; i < (uint32_t)view.count && i < max; ++i) out_ids[i] = id_of(view.first + i);
    return (uint32_t)view.count;
}

static LnvResult on_info(const LnvWidgetSelf *self, uint32_t id, LnvSemanticInfo *info)
{
    LogView *s = (LogView *)self->state;
    const LnvRect box = lnv_node_window_bounds(self->ui, self->node);
    LnvScrollState scroll;
    const LogViewRange view = lines_in_view(self, &scroll), line = {line_of(self, id), 1u};
    LnvRect r;
    if (id == 0u) {
        info->flags |= LNV_SEM_FLAG_MULTISELECT;
        return LNV_OK;
    }
    if (line.first - view.first >= view.count) return LNV_ERR_NOT_FOUND;
    r = rect_of(s, &scroll, line);
    s->spoken[s->source.read(s->source.user, line.first, s->spoken, LOG_VIEW_MAX_LINE)] = '\0';
    info->base.role = LNV_ROLE_LIST_ITEM;
    info->base.name = s->spoken;
    info->base.states = line.first - s->selected.first < s->selected.count ? LNV_SEM_STATE_SELECTED : 0u;
    info->base.actions = LNV_SEM_ACTION_SELECT | LNV_SEM_ACTION_SCROLL_INTO_VIEW;
    info->bounds_dip = lnv_rect(box.x + r.x, box.y + r.y, r.w, r.h);
    info->pos_in_set = line.first < UINT32_MAX ? (uint32_t)line.first + 1u : 0u;
    info->set_size = s->source.count <= UINT32_MAX ? (uint32_t)s->source.count : 0u;
    return LNV_OK;
}

static LnvResult on_action(const LnvWidgetSelf *self, uint32_t id, uint32_t action, const LnvValue *arg)
{
    LNV_UNUSED(arg);
    if (id == 0u || (action != LNV_SEM_ACTION_SELECT && action != LNV_SEM_ACTION_SCROLL_INTO_VIEW)) return LNV_ERR_UNSUPPORTED;
    select_lines(self, line_of(self, id), line_of(self, id), true);
    return LNV_OK;
}

static uint32_t on_focused_part(const LnvWidgetSelf *self)
{
    const LogView *s = (const LogView *)self->state;
    const LogViewRange view = lines_in_view(self, NULL);
    return s->selected.count > 0u && s->caret - view.first < view.count ? id_of(s->caret) : 0u; /* out of view it is no part */
}

static uint32_t on_part_at(const LnvWidgetSelf *self, LnvVec2 at)
{
    LnvScrollState scroll;
    const LogViewRange view = lines_in_view(self, &scroll);
    const LnvRect lines = rect_of((const LogView *)self->state, &scroll, view);
    return at.y >= scroll.view.y && at.y < lines.y + lines.h ? id_of(line_at(self, at)) : 0u;
}

/* ---- the class ---- */

LnvResult log_view_register(LnvUi *ui)
{
    static LnvWidgetCallbacks cb; /* has to outlive the UI. The rest is copied; it is static only to be 0 at first */
    static LnvPropertyDesc color;
    static LnvStyleSetter setters[7];
    static LnvStyleRule rules[2];
    static const char *const look[7][2] = { /* a property and the token of the theme that it takes; the last is for the focus */
        {"background", "color.surface"}, {"borderBrush", "color.border"}, {"borderThickness", "border.thin"},
        {"cornerRadius", "radius.sm"}, {"fontFamily", "font.mono"}, {"selectionColor", "color.list.selected"},
        {"borderBrush", "color.focusRing"}};
    static const LnvEventDesc events[2] = {{"onSelectionChange", LNV_ROUTING_BUBBLE}, {"onLineActivate", LNV_ROUTING_BUBBLE}};
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    uint32_t i;
    LnvResult r = lnv_ui_register_widget_scroll_area(ui);
    if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    cb = lnv_widget_callbacks_init();
    cb.init = on_init;
    cb.fini = on_fini;
    cb.measure = on_measure;
    cb.arrange = on_arrange;
    cb.draw = on_draw;
    cb.event = on_event;
    cb.semantic_virtual_children = on_children;
    cb.semantic_info = on_info;
    cb.semantic_action = on_action;
    cb.semantic_focused_sub_id = on_focused_part;
    cb.semantic_hit_test_sub_id = on_part_at;
    color.name = "selectionColor";
    color.type = LNV_VALUE_COLOR;
    color.flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_BINDABLE;
    for (i = 0u; i < 7u; ++i) {
        setters[i].property = look[i][0];
        setters[i].token = look[i][1];
    }
    rules[0].setters = setters;
    rules[0].setter_count = 6u;
    rules[1].states = LNV_STATE_FOCUSED;
    rules[1].setters = &setters[6];
    rules[1].setter_count = 1u;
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
    if (s == NULL || source == NULL || source->read == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&s->selected, 0, sizeof(s->selected));
    s->anchor = s->caret = 0u;
    s->source = *source;
    return log_view_set_count(ui, node, source->count);
}

LnvResult log_view_set_count(LnvUi *ui, LnvNode node, uint64_t count)
{
    LogView *s = state_of(ui, node);
    if (s == NULL || s->source.read == NULL || count < s->source.count) return LNV_ERR_INVALID_ARGUMENT;
    s->source.count = count;
    s->text_lines.count = 0u; /* read again */
    lnv_node_invalidate_layout(ui, node);
    lnv_node_semantics_changed(ui, node, 0u, LNV_SEM_CHANGE_STRUCTURE);
    return LNV_OK;
}

LogViewRange log_view_selection(LnvUi *ui, LnvNode node)
{
    const LogView *s = state_of(ui, node);
    LogViewRange none = {0u, 0u};
    return s != NULL ? s->selected : none;
}
