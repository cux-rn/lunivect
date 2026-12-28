/*
 * Lunivect UI - ColorWell: a button that shows a colour and opens a ColorPicker (T5-PAR-08, RFC-0041 section 8.5).
 * SPDX-License-Identifier: MIT
 *
 * The picker in the popup has no colour of its own: it asks this control to write what the user does (lnv_wwell_write_), and
 * the property tells it what to show.
 */
#include "widget_color_picker.h"

#include "lunivect/ui_pickers.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <string.h>

#define LNV_WWELL_WIDTH_ 44.0f
#define LNV_WWELL_PAD_   8.0f   /* of the popup */

typedef struct LnvUiColorWellState_ {
    LnvWclrSwatches_ swatches;   /* first: see widget_color_picker.h; has the picker in the popup */
    LnvNode self;                /* for the handlers of the popup */
    LnvNode popup;
    LnvColor8 color;
    /* The colour from when the popup was opened, or that the program has set since then. Escape goes back to it. */
    LnvColor8 base;
    bool user_changed;           /* since then, by the user */
    bool replaced;               /* ... and the program has put something else in its place */
    bool show_alpha, wants_open;
    bool own_write;              /* of `color` */
    bool writing;                /* onChange for it is still to come ... */
    bool commit_waits;           /* ... and onValueCommitted, because the popup has closed in between, after it */
    bool is_open;
    char hex[LNV_WCLR_HEX_BYTES_];   /* for a screen reader */
} LnvUiColorWellState_;

static LnvUiColorWellState_ *lnv_wwell_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL && n->widget_id == LNV_WIDGET_COLOR_WELL ? (LnvUiColorWellState_ *)n->widget_state : NULL;
}

/* The user has chosen this. */
static LnvResult lnv_wwell_write_(LnvUi *ui, LnvNode node, LnvColor8 color)
{
    LnvUiColorWellState_ *st = lnv_wwell_state_(ui, node);
    bool had_changed, outer;
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    had_changed = st->user_changed;
    outer = st->writing;
    if (!outer) st->commit_waits = false;
    st->writing = true;
    st->user_changed = true;   /* before a model that is bound can put something else in its place */
    st->own_write = true;
    r = lnv_node_set_color(ui, node, LNV_PROP_COLOR, color);
    st = lnv_wwell_state_(ui, node);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    st->own_write = false;
    st->writing = outer;
    if (r != LNV_OK) st->user_changed = had_changed;
    return r;
}

static void lnv_wwell_written_(LnvUi *ui, LnvNode node)
{
    LnvUiColorWellState_ *st;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    st = lnv_wwell_state_(ui, node);
    if (st == NULL || !st->commit_waits || st->writing) return;
    st->commit_waits = false;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
}

/* The property follows; the program may have bound it. */
static LnvResult lnv_wwell_write_open_(LnvUi *ui, LnvNode node, LnvUiColorWellState_ *st, bool open)
{
    LnvResult r;
    if (st->wants_open == open) return LNV_OK;
    r = lnv_node_set_bool(ui, node, LNV_PROP_OPEN, open);
    return lnv_wwell_state_(ui, node) != NULL ? r : LNV_ERR_STALE_HANDLE;
}

/* ==== The popup ============================================================================== */

static void lnv_wwell_close_(LnvUi *ui, LnvNode node)
{
    const LnvUiColorWellState_ *st = lnv_wwell_state_(ui, node);
    if (st != NULL && st->is_open) lnv_ui_close_popup(ui, st->popup);
}

static void lnv_wwell_on_closed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvNode node = *(const LnvNode *)user;
    const LnvPopupClosedEventArgs *args = (const LnvPopupClosedEventArgs *)ev->args;
    const bool escaped = args != NULL && args->reason == LNV_POPUP_CLOSE_ESCAPE;
    LnvUiColorWellState_ *st = lnv_wwell_state_(ui, node);
    LnvColor8 base, color;
    bool tell, changed, replaced;
    if (st == NULL || !st->is_open) return;
    base = st->base;
    color = st->color;
    changed = st->user_changed;
    replaced = st->replaced;
    st->is_open = false;
    lnv_uisem_notify_state_(ui, lnv_semantic_id_node(node), LNV_SEM_STATE_EXPANDED, 0u);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    (void)lnv_wwell_write_open_(ui, node, st, false);
    st = lnv_wwell_state_(ui, node);
    if (st == NULL) return;
    if (st->is_open) {   /* the program has opened it again at once: the choosing goes on, and is not committed yet */
        const bool same = lnv_wclr_same_(st->color, color);
        if (same) st->base = base;
        st->replaced = replaced || (changed && !same);
        st->user_changed = changed;
        return;
    }
    lnv_wclr_leave_hosted_(ui, st->swatches.picker);   /* a text that was being typed has counted when the focus left it */
    tell = !lnv_wclr_same_(st->color, st->base);
    if (escaped) {
        tell = tell && lnv_wwell_write_(ui, node, st->base) == LNV_OK;
        st = lnv_wwell_state_(ui, node);
        if (st == NULL) return;
    } else {
        tell = tell || st->replaced;
    }
    st->user_changed = st->replaced = false;
    if (!tell) return;
    if (escaped) lnv_wwell_written_(ui, node);
    else if (st->writing) st->commit_waits = true;
    else (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
}

static bool lnv_wwell_is_open_key_(LnvKey key, LnvKeyMods mods)
{
    return (key == LNV_KEY_DOWN || key == LNV_KEY_UP) && mods == LNV_MOD_ALT;
}

/* Return in the text field when there is nothing left to take over. */
static void lnv_wwell_on_popup_submit_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ev->handled = true;
    lnv_wwell_close_(ui, *(const LnvNode *)user);
}

/* Keys that the picker has not used. */
static void lnv_wwell_on_popup_key_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvNode node = *(const LnvNode *)user;
    LnvKey key;
    LnvKeyMods mods;
    if (ev->input == NULL) return;
    key = ev->input->u.key.key;
    mods = ev->input->u.key.mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT);
    if (lnv_wwell_is_open_key_(key, mods) || (key == LNV_KEY_RETURN && mods == 0u)) {
        ev->handled = true;
        lnv_wwell_close_(ui, node);
    } else if (key == LNV_KEY_TAB && (mods & ~(LnvKeyMods)LNV_MOD_SHIFT) == 0u) {
        ev->handled = mods != 0u;   /* back to this control, and forward to what is behind it */
        lnv_wwell_close_(ui, node);
    }
}

static void lnv_wwell_destroy_popup_(LnvUi *ui, LnvUiColorWellState_ *st)
{
    const LnvNode popup = st->popup;
    const LnvNode none = {0u};
    st->is_open = false;   /* nobody is told */
    lnv_wclr_set_host_(ui, st->swatches.picker, none, NULL, NULL);
    st->popup = st->swatches.picker = none;
    if (popup.id == 0u) return;
    lnv_ui_close_popup(ui, popup);
    if (lnv_ui_get_node_(ui, popup) != NULL) lnv_node_destroy(ui, popup);
}

static LnvResult lnv_wwell_make_popup_(LnvUi *ui, LnvNode node, LnvUiColorWellState_ *st)
{
    LnvNode picker = {0u};
    LnvValue v;
    LnvResult r;
    if (lnv_ui_get_node_(ui, st->popup) != NULL && lnv_ui_get_node_(ui, st->swatches.picker) != NULL) return LNV_OK;
    lnv_wwell_destroy_popup_(ui, st);   /* what the program has left of it */
    st->self = node;
    r = lnv_node_create(ui, LNV_WIDGET_PANEL, &st->popup);
    if (r != LNV_OK) return r;
    r = lnv_node_create(ui, LNV_WIDGET_COLOR_PICKER, &picker);
    if (r == LNV_OK) {
        r = lnv_node_append(ui, st->popup, picker);
        if (r != LNV_OK) lnv_node_destroy(ui, picker);
    }
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(LNV_WWELL_PAD_);
    if (r == LNV_OK) r = lnv_node_set(ui, st->popup, LNV_PROP_PADDING, &v);
    if (r == LNV_OK) r = lnv_node_on(ui, st->popup, LNV_UI_EVENT_POPUP_CLOSED, 0u, lnv_wwell_on_closed_, &st->self, NULL);
    if (r == LNV_OK) r = lnv_node_on(ui, st->popup, LNV_UI_EVENT_KEY_DOWN, 0u, lnv_wwell_on_popup_key_, &st->self, NULL);
    if (r == LNV_OK) r = lnv_node_on(ui, st->popup, LNV_UI_EVENT_SUBMIT, 0u, lnv_wwell_on_popup_submit_, &st->self, NULL);
    if (r != LNV_OK) {
        lnv_wwell_destroy_popup_(ui, st);
        return r;
    }
    st->swatches.picker = picker;
    lnv_wclr_set_host_(ui, picker, node, lnv_wwell_write_, lnv_wwell_written_);
    return LNV_OK;
}

static LnvResult lnv_wwell_open_(LnvUi *ui, LnvNode node, LnvFocusReason reason)
{
    LnvUiColorWellState_ *st = lnv_wwell_state_(ui, node);
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (st->is_open) return LNV_OK;
    r = lnv_wwell_make_popup_(ui, node, st);
    if (r == LNV_OK) r = lnv_wclr_show_hosted_(ui, st->swatches.picker, st->color, st->show_alpha);
    if (r != LNV_OK) return r;
    lnv_w_style_popup_(ui, lnv_ui_get_node_(ui, node), st->popup);
    pd.content = st->popup;
    pd.anchor = node;
    pd.offset = lnv_vec2(0.0f, 2.0f);
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    r = lnv_ui_open_popup(ui, &pd);
    if (r != LNV_OK) return r;
    st->is_open = true;
    st->base = st->color;
    st->user_changed = st->replaced = false;   /* `commit_waits` is for what the user has chosen before, and still comes */
    r = lnv_wwell_write_open_(ui, node, st, true);
    st = lnv_wwell_state_(ui, node);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (r != LNV_OK) {
        st->is_open = false;
        lnv_ui_close_popup(ui, st->popup);
        return r;
    }
    if (!st->is_open) return LNV_OK; /* a bound model closed the popup immediately */
    lnv_uisem_notify_state_(ui, lnv_semantic_id_node(node), 0u, LNV_SEM_STATE_EXPANDED);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    (void)lnv_node_focus(ui, st->swatches.picker, reason);
    return LNV_OK;
}

static void lnv_wwell_open_by_user_(LnvUi *ui, LnvNode node, LnvFocusReason reason)
{
    const LnvResult r = lnv_wwell_open_(ui, node, reason);
    if (r != LNV_OK && r != LNV_ERR_STALE_HANDLE) (void)lnv_ui_fail_(ui, r, "ColorWell: the colors could not be opened");
}

/* ==== Widget callbacks ======================================================================= */

static LnvResult lnv_wwell_init_(const LnvWidgetSelf *self)
{
    LnvUiColorWellState_ *st = (LnvUiColorWellState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->color = st->base = lnv_color8(0u, 0u, 0u, 255u);
    return LNV_OK;
}

static void lnv_wwell_fini_(const LnvWidgetSelf *self)
{
    LnvUiColorWellState_ *st = (LnvUiColorWellState_ *)self->state;
    if (st == NULL) return;
    lnv_wwell_destroy_popup_(self->ui, st);
    lnv_free(self->ui->alloc, st->swatches.all, st->swatches.count * sizeof(LnvWclrSwatch_), LNV_ALIGNOF(LnvWclrSwatch_));
}

static LnvMeasureResult lnv_wwell_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const float h = n != NULL ? fmaxf(12.0f, lnv_w_theme_float_(self->ui, n, "control.height", 28.0f)) : 28.0f;
    LnvMeasureResult m;
    m.size.x = fmaxf(c.min_width, fminf(LNV_WWELL_WIDTH_, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(h, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wwell_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiColorWellState_ *st = (const LnvUiColorWellState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const float inset = fminf(4.0f, fminf(bounds.w, bounds.h) * 0.25f);
    LnvCornerRadii radii;
    LnvPaint paint;
    LnvStroke stroke;
    bool active, disabled;
    if (st == NULL || n == NULL) return;
    active = st->is_open || (n->states & LNV_STATE_FOCUSED) != 0u;
    disabled = (n->states & LNV_STATE_DISABLED) != 0u;
    radii = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
    if (disabled) lnv_canvas_push_opacity(canvas, 0.45f);
    paint = lnv_paint_solid((n->states & LNV_STATE_HOVER) != 0u && !disabled
                                ? lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(0xE4u, 0xE9u, 0xF2u, 0xFFu))
                                : lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu)));
    lnv_canvas_fill_rounded_rect(canvas, bounds, radii, &paint);
    lnv_wclr_draw_color_(ui, n, canvas, lnv_rect(bounds.x + inset, bounds.y + inset, bounds.w - 2.0f * inset, bounds.h - 2.0f * inset), 3.0f, st->color);
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = active ? 1.5f : 1.0f;
    stroke.align = LNV_STROKE_INSIDE;
    paint = lnv_paint_solid(active ? lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu))
                                   : lnv_w_theme_color_(ui, n, "color.borderStrong", lnv_color8(0xB4u, 0xBFu, 0xCEu, 0xFFu)));
    lnv_canvas_stroke_rounded_rect(canvas, bounds, radii, &stroke, &paint);
    if (disabled) lnv_canvas_pop(canvas);
    lnv_w_draw_focus_ring_(ui, n, canvas, bounds, radii);
}

static bool lnv_wwell_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    const LnvNode node = self->node;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiColorWellState_ *st = (const LnvUiColorWellState_ *)self->state;
    if (st == NULL || n == NULL || event == NULL || (n->states & LNV_STATE_DISABLED) != 0u) return false;
    switch (event->type) {
    case LNV_UI_EVENT_POINTER_DOWN: {
        const bool dismissed = ui->popup_dismiss_anchor.id == node.id;   /* this press has just closed the popup */
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        (void)lnv_node_focus(ui, node, LNV_FOCUS_POINTER);
        if (!dismissed) lnv_wwell_open_by_user_(ui, node, LNV_FOCUS_POINTER);
        return true;
    }
    case LNV_UI_EVENT_CLICK:   /* that of a pointer has been a press before */
        if (event->input == NULL) lnv_wwell_open_by_user_(ui, node, LNV_FOCUS_TAB);
        return true;
    case LNV_UI_EVENT_KEY_DOWN: {
        const LnvKeyMods mods = event->input == NULL ? 0u : event->input->u.key.mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT);
        const LnvKey key = event->input == NULL ? 0u : event->input->u.key.key;
        if (!lnv_wwell_is_open_key_(key, mods) && (mods != 0u || (key != LNV_KEY_RETURN && key != LNV_KEY_SPACE))) return false;
        lnv_wwell_open_by_user_(ui, node, LNV_FOCUS_TAB);
        return true;
    }
    default: return false;
    }
}

static void lnv_wwell_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiColorWellState_ *st = (LnvUiColorWellState_ *)self->state;
    LnvUi *ui = self->ui;
    LnvValue v;
    LnvResult r = LNV_OK;
    bool own;
    if (st == NULL || (prop != LNV_PROP_COLOR && prop != LNV_PROP_SHOW_ALPHA && prop != LNV_PROP_OPEN) ||
        lnv_node_get(ui, self->node, prop, &v) != LNV_OK) {
        return;
    }
    own = st->own_write;
    st->own_write = false;   /* a model that hears of it can write again at once: that is the program's */
    if (prop == LNV_PROP_COLOR) {
        const LnvColor8 c = lnv_uival_color8_(&v, st->color);
        if (lnv_wclr_same_(c, st->color)) return;
        if (st->is_open) r = lnv_wclr_show_hosted_(ui, st->swatches.picker, c, st->show_alpha);
        if (r == LNV_OK) {
            st->color = c;
            if (!own) {   /* the program's: Escape goes back to this */
                st->replaced = st->user_changed;
                st->base = st->color;
            }
            lnv_uisem_notify_value_(ui, lnv_semantic_id_node(self->node));
        }
    } else if (prop == LNV_PROP_SHOW_ALPHA) {
        if (st->is_open) r = lnv_wclr_show_hosted_(ui, st->swatches.picker, st->color, v.u.b);
        if (r == LNV_OK) st->show_alpha = v.u.b;
    } else {
        st->wants_open = v.u.b;
        if (v.u.b) r = lnv_wwell_open_(ui, self->node, LNV_FOCUS_PROGRAM);
        else lnv_wwell_close_(ui, self->node);
        st = lnv_wwell_state_(ui, self->node);
        if (r != LNV_OK && st != NULL) st->wants_open = false;   /* the property goes back, and this is not called for that */
    }
    if (r != LNV_OK && r != LNV_ERR_STALE_HANDLE) ui->prop_refused = r;
}

/* ==== Semantics ============================================================================== */

static void lnv_wwell_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LnvUiColorWellState_ *st = (LnvUiColorWellState_ *)self->state;
    if (st == NULL) return;
    lnv_wclr_hex_(st->color, st->color.a < 255u, st->hex);
    out->value_text = st->hex;
    out->actions |= LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
    if (st->is_open) out->states |= LNV_SEM_STATE_EXPANDED;
}

static LnvResult lnv_wwell_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LNV_UNUSED(arg);
    if (sub_id != 0u || (action != LNV_SEM_ACTION_EXPAND && action != LNV_SEM_ACTION_COLLAPSE)) return LNV_ERR_UNSUPPORTED;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->states & LNV_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;
    if (action == LNV_SEM_ACTION_EXPAND) return lnv_wwell_open_(self->ui, self->node, LNV_FOCUS_TAB);
    lnv_wwell_close_(self->ui, self->node);
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_color_well_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wwell_init_, lnv_wwell_fini_, lnv_wwell_measure_, NULL, lnv_wwell_draw_,
    lnv_wwell_event_, lnv_wwell_semantics_, lnv_wwell_prop_changed_, NULL,
    NULL, NULL, lnv_wwell_sem_action_,
    NULL, NULL
};

static bool lnv_wwell_leave_(const LnvWidgetSelf *self)
{
    LnvUiColorWellState_ *st = (LnvUiColorWellState_ *)self->state;
    lnv_wwell_destroy_popup_(self->ui, st);
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_color_well_ = LNV_UI_LEAVE_HOOKS_(lnv_wwell_leave_);

LnvResult lnv_ui_register_widget_color_well(LnvUi *ui)
{
    LnvResult r = LNV_OK;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_widget_color_well");
    if (r != LNV_OK) return r;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_COLOR_WELL) != NULL) return LNV_ERR_ALREADY_EXISTS;
    /* What the popup consists of. */
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_PANEL) == NULL) r = lnv_ui_register_widget_panel(ui);
    if (r == LNV_OK && lnv_uireg_class_by_id_(ui, LNV_WIDGET_COLOR_PICKER) == NULL) r = lnv_ui_register_widget_color_picker(ui);
    if (r == LNV_OK) {
        r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_color_well_, &lnv_cb_color_well_,
                                              sizeof(LnvUiColorWellState_), LNV_ALIGNOF(LnvUiColorWellState_));
    }
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_COLOR_WELL, &lnv_hooks_color_well_);
    return r;
}
