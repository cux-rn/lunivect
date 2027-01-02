/*
 * Lunivect UI - Derived semantics tree, virtual children, extended queries,
 * and incremental semantic change observer (RFC-0011 §11, RFC-0017 §2-§3).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lunivect/ui_custom.h"

#include <math.h>
#include <string.h>

/* ==== Property Read Helpers ================================================================== */

static const char *lnv_uisem_str_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || pe->type != LNV_VALUE_STRING || !lnv_uiprop_is_applicable_(ui, n, pe)) return NULL;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && v.u.str.len > 0u) {
        return v.u.str.ptr;
    }
    return NULL;
}

static bool lnv_uisem_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float *out_f)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || pe->type != LNV_VALUE_FLOAT || !lnv_uiprop_is_applicable_(ui, n, pe)) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) {
        *out_f = v.u.f;
        return true;
    }
    return false;
}

static bool lnv_uisem_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || pe->type != LNV_VALUE_BOOL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_BOOL ? v.u.b : def_v;
}

static uint32_t lnv_uisem_heading_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvValue v;
    (void)lnv_uiprop_eval_(ui, n, lnv_uireg_prop_by_id_(ui, LNV_PROP_ACCESSIBLE_HEADING), &v);
    return v.type == LNV_VALUE_INT32 && v.u.i >= 1 && v.u.i <= 6 ? (uint32_t)v.u.i : 0u;
}

static bool lnv_uisem_enum_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, uint32_t *out_bits)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || pe->type != LNV_VALUE_ENUM || !lnv_uiprop_is_applicable_(ui, n, pe)) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_ENUM) {
        *out_bits = v.u.bits;
        return true;
    }
    return false;
}

static bool lnv_uisem_parent_is_widget_(const LnvUi *ui, const LnvUiNode_ *n, LnvWidgetClassId wid,
                                        const LnvUiNode_ **out_parent)
{
    const LnvUiNode_ *pn;
    const LnvUiClassEntry_ *wcls;
    if (out_parent != NULL) *out_parent = NULL;
    if (n == NULL || n->parent.id == 0u) return false;
    pn = lnv_ui_get_node_(ui, n->parent);
    wcls = lnv_uireg_class_by_id_(ui, wid);
    if (pn != NULL && wcls != NULL && lnv_uireg_class_is_a_(ui, pn->class_slot, wcls->slot)) {
        if (out_parent != NULL) *out_parent = pn;
        return true;
    }
    return false;
}

/* ==== Base Semantics Derivation (RFC-0011 §11) =============================================== */

static uint32_t lnv_uisem_role_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    /* Direct realized children of ListView expose LNV_ROLE_LIST_ITEM (RFC-0014 §3.3), direct page nodes of TabView
     * LNV_ROLE_TAB_PANEL (RFC-0017 §2.5). */
    if (lnv_uisem_parent_is_widget_(ui, n, LNV_WIDGET_LIST_VIEW, NULL)) return LNV_ROLE_LIST_ITEM;
    if (lnv_uisem_parent_is_widget_(ui, n, LNV_WIDGET_TAB_VIEW, NULL)) return LNV_ROLE_TAB_PANEL;
    if ((cls == NULL || cls->semantic_role == LNV_ROLE_GENERIC) &&
        lnv_uisem_parent_is_widget_(ui, n, LNV_WIDGET_TABLE_VIEW, NULL)) {
        return LNV_ROLE_TABLE_CELL;
    }
    return cls != NULL ? cls->semantic_role : LNV_ROLE_GENERIC;
}

/* What a node says by itself. The strings belong to its properties. */
typedef struct LnvUiSemStrings_ { const char *name, *description, *value_text; } LnvUiSemStrings_;

static LnvUiSemStrings_ lnv_uisem_strings_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t role)
{
    LnvUiSemStrings_ s;
    s.name = lnv_uisem_str_prop_(ui, n, LNV_PROP_ACCESSIBLE_NAME);
    s.description = lnv_uisem_str_prop_(ui, n, LNV_PROP_ACCESSIBLE_DESCRIPTION);
    s.value_text = role == LNV_ROLE_TEXT_FIELD ? lnv_uisem_str_prop_(ui, n, LNV_PROP_TEXT) : NULL;
    if (s.name == NULL && role != LNV_ROLE_TEXT_FIELD && role != LNV_ROLE_TEXT_AREA) {
        s.name = lnv_uisem_str_prop_(ui, n, role == LNV_ROLE_WINDOW || role == LNV_ROLE_DIALOG ? LNV_PROP_TITLE
                                            : role == LNV_ROLE_TAB_PANEL ? LNV_PROP_TAB_VIEW_TITLE : LNV_PROP_TEXT);
    }
    /* What is asked for in the empty field is better than nothing, and it is still said when there is something in it. */
    if (s.name == NULL) s.name = lnv_uisem_str_prop_(ui, n, LNV_PROP_PLACEHOLDER);
    return s;
}

/* The class of `n` as far as its callbacks can be asked something: NULL before all of `init` is done and after it has failed, because
 * the state of the class, or that of one that extends it, is not there. `init` can add parts and set properties, and with a screen
 * reader that asks. */
static const LnvUiClassEntry_ *lnv_uisem_class_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return n->layout.not_begun == 0u ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
}

/* A widget has been asked, and what its callback has destroyed goes now. With that the node can be gone (false), or its strings: `was`
 * is what they were before. */
static bool lnv_uisem_asked_(const LnvUi *ui, LnvNode node, const LnvUiSemStrings_ *was, LnvSemantics *io)
{
    const LnvUiNode_ *n;
    const char *name;
    LnvUiSemStrings_ now;
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return false;
    now = lnv_uisem_strings_(ui, n, lnv_uisem_role_(ui, n));
    if (io->name == was->name) io->name = now.name;
    if (io->description == was->description) io->description = now.description;
    if (io->value_text == was->value_text) io->value_text = now.value_text;
    /* Explicit `accessibleName` always overrides widget-derived name (RFC-0011 §11). */
    name = lnv_uisem_str_prop_(ui, n, LNV_PROP_ACCESSIBLE_NAME);
    if (name != NULL) io->name = name;
    return true;
}

static bool lnv_uisem_hears_clicks_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_uiev_hears_(ui, n, UINT64_C(1) << LNV_UI_EVENT_CLICK, true);
}

static bool lnv_uisem_is_heard_in_(const LnvUi *ui, LnvNode h);

/* A box is a button for a screen reader if it hears of clicks and has a name, or nothing in it that is heard (RFC-0059 §5.2): the
 * background of a page often hears of them too, to take the focus from what has it. */
static bool lnv_uisem_is_clicked_(const LnvUi *ui, const LnvUiNode_ *n, const LnvSemantics *sem)
{
    if ((sem->role != LNV_ROLE_GENERIC && sem->role != LNV_ROLE_GROUP) || !lnv_uisem_hears_clicks_(ui, n)) return false;
    if (sem->name != NULL && sem->name[0] != '\0') return true;
    return !lnv_uisem_is_heard_in_(ui, n->self_handle) && !lnv_uisem_has_parts_for_app_(ui, n->self_handle);
}

/* A name of nothing but white space is none (KI-2295): there is nothing to hear, and a reader would stop there all the same. */
static const char *lnv_uisem_heard_(const char *name)
{
    size_t len, at = 0u;
    if (name == NULL || ((uint8_t)name[0] > 0x20u && (uint8_t)name[0] < 0x80u)) return name;
    len = strlen(name);
    while (at < len) {
        const uint32_t c = lnv_utf8_decode(name, len, &at);
        const bool blank = c <= 0x20u || c == 0x85u || c == 0xA0u || c == 0x1680u || (c >= 0x2000u && c <= 0x200Du) || c == 0x2028u || c == 0x2029u ||
                           c == 0x202Fu || c == 0x205Fu || c == 0x2060u || c == 0x3000u || c == 0xFEFFu;
        if (!blank) return name;
    }
    return "";
}

LnvResult lnv_ui_semantics(const LnvUi *ui, LnvNode node, LnvSemantics *out)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    LnvUiSemStrings_ own;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && out != NULL);
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    cls = lnv_uisem_class_(ui, n);
    memset(out, 0, sizeof(*out));
    out->role = lnv_uisem_role_(ui, n);
    out->value = NAN;
    out->min_value = NAN;
    out->max_value = NAN;

    /* Default accessible name / description derivation (RFC-0011 §11). */
    own = lnv_uisem_strings_(ui, n, out->role);
    out->name = own.name;
    out->description = own.description;
    out->value_text = own.value_text;

    /* Default value derivation. */
    if (out->role != LNV_ROLE_TEXT_FIELD) {
        float fv = 0.0f;
        if (lnv_uisem_float_prop_(ui, n, LNV_PROP_VALUE, &fv)) out->value = fv;
        if (lnv_uisem_float_prop_(ui, n, LNV_PROP_MIN, &fv)) out->min_value = fv;
        if (lnv_uisem_float_prop_(ui, n, LNV_PROP_MAX, &fv)) out->max_value = fv;
    }

    /* Default state derivation from node states + layout/property flags. */
    if ((n->states & LNV_STATE_CHECKED) != 0u) out->states |= LNV_SEM_STATE_CHECKED;
    if ((n->states & LNV_STATE_DISABLED) != 0u || (n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u) {
        out->states |= LNV_SEM_STATE_DISABLED;
    }
    if ((n->states & LNV_STATE_INVALID) != 0u) out->states |= LNV_SEM_STATE_INVALID;
    if ((n->states & LNV_STATE_SELECTED) != 0u) out->states |= LNV_SEM_STATE_SELECTED;
    if ((n->states & LNV_STATE_FOCUSED) != 0u) out->states |= LNV_SEM_STATE_FOCUSED;
    if (lnv_uisem_bool_prop_(ui, n, LNV_PROP_FOCUSABLE, false)) out->states |= LNV_SEM_STATE_FOCUSABLE;
    if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        out->states |= LNV_SEM_STATE_HIDDEN;
    }
    if (lnv_uisem_bool_prop_(ui, n, LNV_PROP_READ_ONLY, false)) out->states |= LNV_SEM_STATE_READ_ONLY;

    /* Default action derivation by role & focusability. */
    if (out->role == LNV_ROLE_BUTTON || out->role == LNV_ROLE_CHECKBOX || out->role == LNV_ROLE_SWITCH ||
        out->role == LNV_ROLE_LINK || out->role == LNV_ROLE_MENU_ITEM) {
        out->actions |= LNV_SEM_ACTION_CLICK;
    } else if (out->role == LNV_ROLE_RADIO) {
        out->actions |= LNV_SEM_ACTION_CLICK | LNV_SEM_ACTION_SELECT;
        if ((out->states & LNV_SEM_STATE_CHECKED) != 0u) out->states |= LNV_SEM_STATE_SELECTED;
    } else if (out->role == LNV_ROLE_SLIDER) {
        out->actions |= LNV_SEM_ACTION_SET_VALUE | LNV_SEM_ACTION_INCREMENT | LNV_SEM_ACTION_DECREMENT;
    } else if (out->role == LNV_ROLE_TEXT_FIELD ||
               (out->role == LNV_ROLE_TEXT_AREA && (out->states & LNV_SEM_STATE_READ_ONLY) == 0u)) {
        out->actions |= LNV_SEM_ACTION_SET_VALUE;
    } else if (out->role == LNV_ROLE_TAB_LIST && n->child_count > 0u) {
        out->actions |= LNV_SEM_ACTION_SET_VALUE;
    }
    if (lnv_uisem_is_clicked_(ui, n, out)) out->actions |= LNV_SEM_ACTION_CLICK;
    if ((out->states & LNV_SEM_STATE_FOCUSABLE) != 0u) out->actions |= LNV_SEM_ACTION_FOCUS;
    if (n->layout.has_arranged) out->actions |= LNV_SEM_ACTION_SCROLL_INTO_VIEW;

    /* Widget class callback may override or augment any semantic field. Raise callback_depth per ui_internal.h. */
    if (cls != NULL && cls->resolved_cb.semantics != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantics), &self);
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        cls->resolved_cb.semantics(&self, out);
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
        if (!lnv_uisem_asked_(ui, node, &own, out)) {
            memset(out, 0, sizeof(*out));
            return LNV_ERR_STALE_HANDLE;
        }
    }
    out->name = lnv_uisem_heard_(out->name);
    return LNV_OK;
}

/* ==== accessibleHidden (RFC-0043 §8.2) ======================================================= */
/*
 * A node that hides itself is transparent: what is in it moves up. One that hides its subtree is left out with all that is in it.
 * Either way the node with the focus is there, in the place of the outermost node that hides it, or a screen reader would be nowhere.
 * The root of a window is always there; it can hide what is in it.
 */

#define LNV_UISEM_WINDOW_ROOT_ (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)

static uint32_t lnv_uisem_hides_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t v = LNV_PROP_ACCESSIBLE_HIDDEN_NONE;
    if (!ui->sem_any_hidden) return LNV_PROP_ACCESSIBLE_HIDDEN_NONE;
    (void)lnv_uisem_enum_prop_(ui, n, LNV_PROP_ACCESSIBLE_HIDDEN, &v);
    return v;
}

/* The outermost node that hides everything in it and that `n` is or is in, within its window; NULL: none. *out_focused (may be
 * NULL): the node with the focus, if `n` is that or in that and it is there although it is hidden; else id 0. */
static const LnvUiNode_ *lnv_uisem_hidden_by_(const LnvUi *ui, const LnvUiNode_ *n, LnvNode *out_focused)
{
    const LnvUiNode_ *by = NULL;
    LnvNode focused = {0u}, passed = {0u};
    if (!ui->sem_any_hidden) {
        if (out_focused != NULL) *out_focused = focused;
        return NULL;
    }
    while (n != NULL) {
        if (n->self_handle.id == ui->focused_node.id) passed = n->self_handle;
        if (lnv_uisem_hides_(ui, n) == LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE) {
            by = n;
            focused = passed;
        }
        n = (n->flags & LNV_UISEM_WINDOW_ROOT_) == 0u && n->parent.id != 0u ? lnv_ui_get_node_(ui, n->parent) : NULL;
    }
    if (out_focused != NULL) *out_focused = focused;
    return by;
}

/* Does a screen reader find the node, as far as accessibleHidden goes? */
static bool lnv_uisem_is_there_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvNode focused;
    if (!ui->sem_any_hidden || n->self_handle.id == ui->focused_node.id || (n->flags & LNV_UISEM_WINDOW_ROOT_) != 0u) return true;
    return lnv_uisem_hides_(ui, n) == LNV_PROP_ACCESSIBLE_HIDDEN_NONE && lnv_uisem_hidden_by_(ui, n, &focused) == NULL;
}

/* The node with the focus if it is inside of `n` and in the same window; else NULL. */
static const LnvUiNode_ *lnv_uisem_focus_in_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *f = ui->focused_node.id != 0u ? lnv_ui_get_node_(ui, ui->focused_node) : NULL, *up = f;
    while (up != NULL && up->parent.id != n->self_handle.id) {
        up = (up->flags & LNV_UISEM_WINDOW_ROOT_) == 0u && up->parent.id != 0u ? lnv_ui_get_node_(ui, up->parent) : NULL;
    }
    return up != NULL && (up->flags & LNV_UISEM_WINDOW_ROOT_) == 0u ? f : NULL;
}

/* The parts that a widget makes itself: how many there are, and the numbers of as many as there is room for. The rows of a
 * ScrollArea come first. What the callback has destroyed stays until the caller flushes it. */
static uint32_t lnv_uisem_parts_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t *out_ids, uint32_t max)
{
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uisem_class_(ui, n) : NULL;
    uint32_t count = 0u;
    if (cls == NULL) return 0u;
    if (cls->resolved_cb.semantic_row != NULL) count = cls->hooks->area->row_parts(ui, n, out_ids, max);
    if (cls->resolved_cb.semantic_virtual_children != NULL) {
        const uint32_t room = count < max ? max - count : 0u;
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_virtual_children), &self);
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        count += cls->resolved_cb.semantic_virtual_children(&self, room > 0u ? out_ids + count : NULL, room);
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
    }
    return count;
}

bool lnv_uisem_has_parts_for_app_(const LnvUi *ui, LnvNode node)
{
    const uint32_t count = lnv_uisem_parts_(ui, lnv_ui_get_node_(ui, node), NULL, 0u);
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    return count != 0u;
}

/* Its items are parts of it, but they are shown in a popup, which does not move or turn with the box. */
static bool lnv_uisem_is_combo_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *combo = lnv_uireg_class_by_id_(ui, LNV_WIDGET_COMBO_BOX);
    return combo != NULL && lnv_uireg_class_is_a_(ui, n->class_slot, combo->slot);
}

bool lnv_uisem_can_cover_for_app_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uisem_class_(ui, n) : NULL;
    return cls != NULL && (cls->semantic_role == LNV_ROLE_MENU || cls->resolved_cb.semantics != NULL || cls->resolved_cb.semantic_info != NULL);
}

static bool lnv_uisem_is_shown_(const LnvUiNode_ *n)
{
    return n->layout_cache.visibility == 0u && (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u;
}

/* Nothing is said about `h`, whose semantics are `sem`: it is only around other things. */
static bool lnv_uisem_is_plain_(const LnvUi *ui, LnvNode h, const LnvSemantics *sem)
{
    if (sem->role != LNV_ROLE_GENERIC) return false;
    if (sem->name != NULL && sem->name[0] != '\0') return false;
    if (sem->description != NULL && sem->description[0] != '\0') return false;
    /* A container exposing widget-owned virtual children (e.g. SplitView) is never transparent. */
    return !lnv_uisem_has_parts_for_app_(ui, h);
}

/* Whether somebody who cannot see it hears of anything in `h`. A picture without a name is only for show. */
static bool lnv_uisem_is_heard_in_(const LnvUi *ui, LnvNode h)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, h);
    LnvNode ch = {0u};
    if (n != NULL) ch = n->first_child;
    while (ch.id != 0u) {
        const LnvNode child = ch;
        LnvSemantics sem;
        uint32_t hides;
        n = lnv_ui_get_node_(ui, child);
        if (n == NULL) break;
        ch = n->next_sibling;
        if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u || !lnv_uisem_is_shown_(n)) continue;
        hides = lnv_uisem_hides_(ui, n);
        if (hides == LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE) continue;
        /* It is heard of itself, or something in it is. Asked first, so that nobody looks through the same nodes again and again. */
        if (hides == LNV_PROP_ACCESSIBLE_HIDDEN_NONE && lnv_uisem_hears_clicks_(ui, n)) return true;
        if (hides == LNV_PROP_ACCESSIBLE_HIDDEN_NONE && (n->flags & LNV_UI_NODE_FLAG_FRAME) == 0u && lnv_ui_semantics(ui, child, &sem) == LNV_OK) {
            const bool named = (sem.name != NULL && sem.name[0] != '\0') || sem.labelled_by.id != 0u;
            const bool show = sem.role == LNV_ROLE_IMAGE || sem.role == LNV_ROLE_CANVAS || sem.role == LNV_ROLE_TEXT || sem.role == LNV_ROLE_SEPARATOR;
            const bool group = sem.role == LNV_ROLE_GROUP && !named;      /* a box as well, only that it is drawn */
            if (show ? named : (sem.states & LNV_SEM_STATE_FOCUSABLE) != 0u || !(group || lnv_uisem_is_plain_(ui, child, &sem))) return true;
        }
        if (lnv_uisem_is_heard_in_(ui, child)) return true;
    }
    return false;
}

/* What is written in `top`, or shown there and has a name, one after the other: the name of a row that is made of cells. A control in
 * it says itself what it is. */
LnvResult lnv_uisem_words_in_(const LnvUi *ui, LnvNode top, LnvStrBuf *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, top);
    LnvSemantics sem;
    LnvResult r = LNV_OK;
    LnvNode ch;
    if (n == NULL || !lnv_uisem_is_shown_(n) || out->len >= LNV_UI_MAX_ROW_NAME_) return LNV_OK;
    if (lnv_uisem_hides_(ui, n) == LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE) return LNV_OK;
    if (lnv_uisem_hides_(ui, n) == LNV_PROP_ACCESSIBLE_HIDDEN_NONE && lnv_ui_semantics(ui, top, &sem) == LNV_OK) {
        const bool shows = sem.role == LNV_ROLE_TEXT || sem.role == LNV_ROLE_IMAGE || sem.role == LNV_ROLE_CANVAS || sem.role == LNV_ROLE_GRAPH;
        if ((shows || sem.role == LNV_ROLE_TABLE_CELL) && sem.name != NULL && sem.name[0] != '\0') {
            if (out->len != 0u) r = lnv_strbuf_append_cstr(out, ", ");
            return r == LNV_OK ? lnv_strbuf_append_cstr(out, sem.name) : r;
        }
        if (!shows && sem.role != LNV_ROLE_GENERIC && sem.role != LNV_ROLE_TABLE_CELL) return LNV_OK;
    }
    n = lnv_ui_get_node_(ui, top);
    ch.id = n != NULL ? n->first_child.id : 0u;
    while (ch.id != 0u && r == LNV_OK) {
        r = lnv_uisem_words_in_(ui, ch, out);
        n = lnv_ui_get_node_(ui, ch);
        ch.id = n != NULL ? n->next_sibling.id : 0u;
    }
    return r;
}

static void lnv_uisem_say_nameless_(const LnvUi *ui, LnvNode h)
{
#if defined(LNV_DEBUG)
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, h);
    LnvUiClassEntry_ *cls = n != NULL ? *LNV_VEC_AT(&ui->self_mut->classes, LnvUiClassEntry_ *, n->class_slot) : NULL;
    const char *name = lnv_node_name(ui, h);
    if (cls == NULL || cls->said_nameless) return;
    cls->said_nameless = true;
    LNV_LOG_WARNF(ui->ctx, "ui", "a screen reader cannot say what this '%s' is (\"%s\"): give it an accessibleName, or its class a semantic_role",
                  cls->name, name != NULL ? name : "");
#else
    LNV_UNUSED(ui);
    LNV_UNUSED(h);
#endif
}

static bool lnv_uisem_is_transparent_(const LnvUi *ui, LnvNode h)
{
    LnvSemantics sem;
    const LnvUiNode_ *n;
    n = lnv_ui_get_node_(ui, h);
    if (n != NULL && (n->flags & LNV_UI_NODE_FLAG_FRAME) != 0u) return true;
    if (n != NULL) {
        const bool hides = lnv_uisem_hides_(ui, n) != LNV_PROP_ACCESSIBLE_HIDDEN_NONE;
        if (h.id == ui->focused_node.id && (hides || lnv_uisem_hidden_by_(ui, n, NULL) != NULL)) return false;
        if (hides) return true;
    }
    if (lnv_ui_semantics(ui, h, &sem) != LNV_OK) return true;
    if (!lnv_uisem_is_plain_(ui, h, &sem)) return false;
    /* Something that can be used and says nothing: a reader has to stop there all the same. */
    if ((sem.states & LNV_SEM_STATE_FOCUSABLE) == 0u && (sem.actions & LNV_SEM_ACTION_CLICK) == 0u) return true;
    lnv_uisem_say_nameless_(ui, h);
    return false;
}

static bool lnv_uisem_has_observer_(const LnvUi *ui)
{
    return ui != NULL && (ui->sem_observer != NULL || ui->sem_observer_v2 != NULL);
}

static LnvSemanticId lnv_uisem_nearest_nontransparent_(const LnvUi *ui, LnvNode h)
{
    LnvSemanticId none = {{0u}, 0u, 0u};
    LnvNode cur = h, focused = {0u};
    uint32_t guard = 0u;
    const LnvUiNode_ *by = lnv_uisem_hidden_by_(ui, lnv_ui_get_node_(ui, h), &focused);
    /* A focused node inside an accessibleHidden=subtree exposes only itself, never its real descendants (KI-1259). */
    if (focused.id != 0u && focused.id == h.id) return lnv_semantic_id_node(focused);
    if (by != NULL) cur = by->self_handle; /* transparent, or the root of the window */
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        if (n == NULL) break;
        if ((n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) {
            return lnv_semantic_id_node(cur);
        }
        if (!lnv_uisem_is_transparent_(ui, cur)) {
            return lnv_ui_get_node_(ui, cur) != NULL ? lnv_semantic_id_node(cur) : none;
        }
        /* Re-lookup after lnv_uisem_is_transparent_ (may invoke callbacks and reallocate ui->nodes). */
        n = lnv_ui_get_node_(ui, cur);
        if (n == NULL) break;
        if ((n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            LnvNode vp_root = lnv_ui_viewport_root_(ui, lnv_ui_node_viewport_(ui, cur));
            return vp_root.id != 0u ? lnv_semantic_id_node(vp_root) : lnv_semantic_id_node(cur);
        }
        cur = n->parent;
    }
    return none;
}

/* ==== Children Enumeration (RFC-0011 §11 & RFC-0017 §2.3-§2.5) =============================== */

/* Where the children go: one of the two, or neither. */
typedef struct LnvUiSemList_ {
    LnvNode *nodes;
    LnvSemanticId *ids;
    uint32_t max, total;
} LnvUiSemList_;

static void lnv_uisem_collect_rec_(const LnvUi *ui, LnvNode parent_h, LnvUiSemList_ *list);

/* `n` as a child: itself, what is in it, or nothing. */
static void lnv_uisem_collect_one_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiSemList_ *list)
{
    LnvNode h = n->self_handle;
    if (h.id != ui->focused_node.id && lnv_uisem_hides_(ui, n) == LNV_PROP_ACCESSIBLE_HIDDEN_SUBTREE) {
        n = lnv_uisem_focus_in_(ui, n);
        if (n == NULL) return;
        h = n->self_handle;
    } else if (lnv_uisem_is_transparent_(ui, h)) {
        lnv_uisem_collect_rec_(ui, h, list);
        return;
    }
    if (list->total < list->max) {
        if (list->nodes != NULL) list->nodes[list->total] = h;
        if (list->ids != NULL) list->ids[list->total] = lnv_semantic_id_node(h);
    }
    list->total++;
}

static void lnv_uisem_collect_rec_(const LnvUi *ui, LnvNode parent_h, LnvUiSemList_ *list)
{
    const LnvUiNode_ *parent = lnv_ui_get_node_(ui, parent_h);
    LnvNode ch;
    if (parent == NULL) return;
    ch = parent->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        ch = cn->next_sibling;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u && lnv_uisem_is_shown_(cn)) lnv_uisem_collect_one_(ui, cn, list);
    }
}

/* The nodes that are children of `h` for a screen reader. */
static void lnv_uisem_collect_real_(const LnvUi *ui, LnvNode h, LnvUiSemList_ *list)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, h);
    if (n == NULL) return;
    if (lnv_uisem_hidden_by_(ui, n, NULL) == NULL) {
        lnv_uisem_collect_rec_(ui, h, list);
    } else if ((n->flags & LNV_UISEM_WINDOW_ROOT_) != 0u) {
        n = lnv_uisem_focus_in_(ui, n);
        if (n != NULL) lnv_uisem_collect_one_(ui, n, list);
    }
}

/* Open popups belonging to this viewport are under its semantic root. */
static void lnv_uisem_collect_popups_(const LnvUi *ui, LnvNode root, LnvUiSemList_ *list)
{
    const LnvViewportId my_vp = lnv_ui_node_viewport_(ui, root);
    size_t i;
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        const LnvUiNode_ *pn = pe->viewport == my_vp ? lnv_ui_get_node_(ui, pe->content) : NULL;
        if (pn != NULL && lnv_uisem_is_shown_(pn)) lnv_uisem_collect_one_(ui, pn, list);
    }
}

uint32_t lnv_ui_semantic_children(const LnvUi *ui, LnvNode node, LnvNode *out, uint32_t max)
{
    const LnvUiNode_ *n;
    bool is_root;
    LnvUiSemList_ list;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return 0u;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return 0u;
    is_root = (n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u;

    ui->self_mut->callback_depth++;
    memset(&list, 0, sizeof(list));
    list.nodes = out;
    list.max = max;
    lnv_uisem_collect_real_(ui, node, &list);
    if (is_root) lnv_uisem_collect_popups_(ui, node, &list);
    ui->self_mut->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    return list.total;
}

static void lnv_uisem_collect_virtual_(const LnvUi *ui, LnvNode owner_h, LnvUiSemList_ *list)
{
    uint32_t vcnt = lnv_uisem_parts_(ui, lnv_ui_get_node_(ui, owner_h), NULL, 0u);
    uint32_t stack_ids[256];
    uint32_t *buf = stack_ids;
    uint32_t cap = 256u;
    bool heap_buf = false;
    uint32_t i, write_n, got;

    if (vcnt == 0u) return;

    if (list->ids == NULL || list->total >= list->max) {
        list->total += vcnt;
        return;
    }

    write_n = list->max - list->total;
    if (write_n > vcnt) write_n = vcnt;
    if (write_n > cap) {
        buf = (uint32_t *)lnv_alloc(ui->alloc, (size_t)write_n * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (buf == NULL) {
            /* Graceful fallback: fill up to stack capacity, still report exact total count. */
            buf = stack_ids;
            write_n = cap;
        } else {
            cap = write_n;
            heap_buf = true;
        }
    }
    got = lnv_uisem_parts_(ui, lnv_ui_get_node_(ui, owner_h), buf, write_n);
    if (got < vcnt) vcnt = got; /* now it says fewer, and has not written the others */
    if (write_n > vcnt) write_n = vcnt;
    for (i = 0u; i < write_n; ++i) list->ids[list->total + i] = lnv_semantic_id_virtual(owner_h, buf[i]);
    if (heap_buf) {
        lnv_free(ui->alloc, buf, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    list->total += vcnt;
}

LnvSemanticId lnv_ui_semantic_root(const LnvUi *ui)
{
    LnvSemanticId none = {{0u}, 0u, 0u};
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK || ui->root.id == 0u) return none;
    return lnv_semantic_id_node(ui->root);
}

LnvSemanticId lnv_ui_semantic_root_for_viewport(const LnvUi *ui, LnvViewportId viewport)
{
    LnvSemanticId none = {{0u}, 0u, 0u};
    LnvNode root_h;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return none;
    root_h = lnv_ui_viewport_root_(ui, viewport);
    if (root_h.id == 0u || lnv_ui_get_node_(ui, root_h) == NULL) return none;
    return lnv_semantic_id_node(root_h);
}

LnvViewportId lnv_ui_semantic_viewport(const LnvUi *ui, LnvSemanticId id)
{
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK || id.reserved != 0u || id.node.id == 0u) {
        return LNV_VIEWPORT_MAIN;
    }
    if (lnv_ui_get_node_(ui, id.node) == NULL) return LNV_VIEWPORT_MAIN;
    return lnv_ui_node_viewport_(ui, id.node);
}

/* Who knows the part `sub_id` of a ScrollArea with rows: NULL if that is not a row. */
static const LnvUiAreaHooks_ *lnv_uisem_rows_(const LnvUiClassEntry_ *cls, uint32_t sub_id)
{
    return cls != NULL && cls->resolved_cb.semantic_row != NULL && sub_id < LNV_SCROLL_PART_ID ? cls->hooks->area : NULL;
}

LnvResult lnv_ui_semantic_info(const LnvUi *ui, LnvSemanticId id, LnvSemanticInfo *out_info)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    const LnvUiAreaHooks_ *rows;
    LnvSemanticInfo tmp;
    uint32_t saved_size;
    size_t copy_sz;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && out_info != NULL);
    saved_size = out_info->size;
    if (saved_size < LNV_SIZE_THROUGH(LnvSemanticInfo, col_count)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    copy_sz = saved_size < sizeof(LnvSemanticInfo) ? (size_t)saved_size : sizeof(LnvSemanticInfo);
    memset(out_info, 0, copy_sz);
    out_info->size = saved_size;

    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    if (id.reserved != 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    cls = lnv_uisem_class_(ui, n);

    memset(&tmp, 0, sizeof(tmp));
    tmp.size = (uint32_t)copy_sz;
    tmp.base.value = NAN;
    tmp.base.min_value = NAN;
    tmp.base.max_value = NAN;
    tmp.step = NAN;
    tmp.scroll_h_percent = -1.0f;
    tmp.scroll_v_percent = -1.0f;
    tmp.scroll_h_view_percent = 100.0f;
    tmp.scroll_v_view_percent = 100.0f;
    tmp.viewport = lnv_ui_node_viewport_(ui, id.node);

    if (id.sub_id == 0u) {
        float step_v = 0.0f;
        uint32_t enum_v = 0u;
        const LnvUiNode_ *lv_parent = NULL;

        r = lnv_ui_semantics(ui, id.node, &tmp.base);
        if (r != LNV_OK) return r;

        /* Re-lookup node and class after lnv_ui_semantics (which may invoke widget callbacks). */
        n = lnv_ui_get_node_(ui, id.node);
        if (n == NULL) return LNV_ERR_STALE_HANDLE;
        cls = lnv_uisem_class_(ui, n);

        if (n->layout.has_arranged) {
            tmp.bounds_dip = lnv_node_window_bounds(ui, id.node);
        }
        if (lnv_uisem_float_prop_(ui, n, LNV_PROP_STEP, &step_v)) {
            tmp.step = step_v;
        }
        if (lnv_uisem_enum_prop_(ui, n, LNV_PROP_ACCESSIBLE_LIVE_REGION, &enum_v)) {
            if (enum_v <= LNV_LIVE_ASSERTIVE) tmp.live_region = enum_v;
        }
        tmp.level = lnv_uisem_heading_(ui, n);
        if (lnv_uisem_enum_prop_(ui, n, LNV_PROP_ORIENTATION, &enum_v)) {
            tmp.flags |= (enum_v == 1u) ? LNV_SEM_FLAG_VERTICAL : LNV_SEM_FLAG_HORIZONTAL;
        }
        if (lnv_uisem_parent_is_widget_(ui, n, LNV_WIDGET_LIST_VIEW, &lv_parent)) {
            (void)ui->kind.list_view->row_info(ui, lv_parent, id.node, &tmp);
        }
        if (n->parent.id != 0u) {
            const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
            const LnvUiClassEntry_ *pcls = pn != NULL ? lnv_uisem_class_(ui, pn) : NULL;
            if (pcls != NULL && pcls->child_sem != NULL && pcls->child_sem->info != NULL) {
                (void)pcls->child_sem->info(ui, pn, id.node, &tmp);
            }
        }
        if (cls != NULL && cls->resolved_cb.semantic_info != NULL) {
            const LnvUiSemStrings_ was = lnv_uisem_strings_(ui, n, lnv_uisem_role_(ui, n));
            LnvWidgetSelf self;
            lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_info), &self);
            ui->self_mut->callback_depth += LNV_UI_ASKING_;
            r = cls->resolved_cb.semantic_info(&self, 0u, &tmp);
            ui->self_mut->callback_depth -= LNV_UI_ASKING_;
            if (r != LNV_OK) {
                lnv_ui_flush_deferred_destroys_(ui->self_mut);
                return r;
            }
            if (!lnv_uisem_asked_(ui, id.node, &was, &tmp.base)) return LNV_ERR_STALE_HANDLE;
        }
        if (cls != NULL && cls->hooks != NULL && cls->hooks->area != NULL) {
            cls->hooks->area->semantic_info(ui, lnv_ui_get_node_(ui, id.node), &tmp);
        }
        tmp.viewport = lnv_ui_node_viewport_(ui, id.node);
        n = lnv_ui_get_node_(ui, id.node);
        if (n != NULL && n->layout.has_arranged) tmp.bounds_dip = lnv_uiev_seen_box_(ui, n, tmp.bounds_dip);
        tmp.base.name = lnv_uisem_heard_(tmp.base.name);
        memcpy(out_info, &tmp, copy_sz);
        out_info->size = (uint32_t)copy_sz;
        return LNV_OK;
    }

    /* Virtual child (`sub_id != 0`). */
    rows = lnv_uisem_rows_(cls, id.sub_id);
    if (rows == NULL && (cls == NULL || cls->resolved_cb.semantic_info == NULL)) {
        return LNV_ERR_NOT_FOUND;
    }
    {
        LnvWidgetSelf self;
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        if (rows != NULL) {
            r = rows->row_info(ui, n, id.sub_id, &tmp);
        } else {
            lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_info), &self);
            r = cls->resolved_cb.semantic_info(&self, id.sub_id, &tmp);
        }
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
        lnv_ui_flush_deferred_destroys_(ui->self_mut);
        if (r != LNV_OK) return r;
        /* The strings are the widget's own: with the node they are gone. */
        n = lnv_ui_get_node_(ui, id.node);
        if (n == NULL) return LNV_ERR_STALE_HANDLE;
        if ((n->states & LNV_STATE_DISABLED) != 0u || (n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u) {
            tmp.base.states |= LNV_SEM_STATE_DISABLED;
        }
        if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
            tmp.base.states |= LNV_SEM_STATE_HIDDEN;
        }
    }
    tmp.viewport = lnv_ui_node_viewport_(ui, id.node);
    if (n->layout.has_arranged && !lnv_uisem_is_combo_(ui, n)) tmp.bounds_dip = lnv_uiev_seen_box_(ui, n, tmp.bounds_dip);
    tmp.base.name = lnv_uisem_heard_(tmp.base.name);
    memcpy(out_info, &tmp, copy_sz);
    out_info->size = (uint32_t)copy_sz;
    return LNV_OK;
}

LnvSemanticId lnv_ui_semantic_parent(const LnvUi *ui, LnvSemanticId id)
{
    LnvSemanticId none = {{0u}, 0u, 0u};
    const LnvUiNode_ *n;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK || id.reserved != 0u) return none;
    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return none;

    if (id.sub_id != 0u) {
        /* Validate virtual sub_id exists before returning owner. */
        LnvSemanticInfo probe = lnv_semantic_info_init();
        if (!lnv_uisem_is_there_(ui, n)) return none;
        if (lnv_ui_semantic_info(ui, id, &probe) != LNV_OK) return none;
        return lnv_uisem_nearest_nontransparent_(ui, id.node);
    }

    if ((n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) return none;
    /* A node hidden by accessibleHidden is absent from every parent's semantic children, so it has no semantic parent (KI-1259). */
    if (!lnv_uisem_is_there_(ui, n)) return none;
    if ((n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        LnvNode vp_root = lnv_ui_viewport_root_(ui, lnv_ui_node_viewport_(ui, id.node));
        return vp_root.id != 0u ? lnv_semantic_id_node(vp_root) : none;
    }
    if (n->parent.id == 0u) return none;
    return lnv_uisem_nearest_nontransparent_(ui, n->parent);
}

uint32_t lnv_ui_semantic_children_ex(const LnvUi *ui, LnvSemanticId id, LnvSemanticId *out, uint32_t max)
{
    const LnvUiNode_ *n;
    bool is_root;
    LnvUiSemList_ list;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK || id.reserved != 0u) return 0u;
    if (id.sub_id != 0u) return 0u; /* Phase 4: virtual children are leaves */
    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return 0u;
    is_root = (n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u;

    ui->self_mut->callback_depth++;
    memset(&list, 0, sizeof(list));
    list.ids = out;
    list.max = max;
    /* RFC-0017 §2.4-§2.5 ordering: SplitView lists panes then splitters; default is virtual then real (e.g. TabView). */
    if (n->widget_id == LNV_WIDGET_SPLIT_VIEW) {
        lnv_uisem_collect_real_(ui, id.node, &list);
        lnv_uisem_collect_virtual_(ui, id.node, &list);
    } else {
        lnv_uisem_collect_virtual_(ui, id.node, &list);
        lnv_uisem_collect_real_(ui, id.node, &list);
    }
    if (is_root) lnv_uisem_collect_popups_(ui, id.node, &list);
    ui->self_mut->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    return list.total;
}

/* The part of the widget that has the focus; 0: the widget itself, or it is gone. */
static uint32_t lnv_uisem_focused_part_(const LnvUi *ui, LnvNode h)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, h);
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uisem_class_(ui, n) : NULL;
    LnvWidgetSelf self;
    uint32_t id = 0u;
    bool rows;
    if (cls == NULL) return 0u;
    rows = cls->resolved_cb.semantic_row != NULL;
    if (cls->resolved_cb.semantic_focused_sub_id != NULL) {
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_focused_sub_id), &self);
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        id = cls->resolved_cb.semantic_focused_sub_id(&self);
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
        lnv_ui_flush_deferred_destroys_(ui->self_mut);
        if (lnv_ui_get_node_(ui, h) == NULL) return 0u;
    }
    return rows ? cls->hooks->area->row_focused(ui, h, id) : id;
}

LnvSemanticId lnv_ui_semantic_focused(const LnvUi *ui)
{
    LnvSemanticId none = {{0u}, 0u, 0u};
    const LnvUiNode_ *n;
    LnvNode focused;
    uint32_t sid;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return none;
    focused = ui->focused_node;
    if (lnv_ui_get_node_(ui, focused) == NULL) return none;
    sid = lnv_uisem_focused_part_(ui, focused);
    if (sid != 0u) return lnv_semantic_id_virtual(focused, sid);
    /* Editable ComboBox keeps keyboard focus on its internal TextField child; expose the
     * ComboBox's highlighted dropdown row as the focused semantic item (43#18). */
    n = lnv_ui_get_node_(ui, ui->focused_node);
    if (n != NULL && n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL && (pn->widget_id == LNV_WIDGET_COMBO_BOX ||
                           pn->widget_id == LNV_WIDGET_COMMAND_PALETTE) && lnv_uisem_is_there_(ui, pn)) {
            const LnvNode parent_h = n->parent;
            sid = lnv_uisem_focused_part_(ui, parent_h);
            if (sid != 0u) return lnv_semantic_id_virtual(parent_h, sid);
        }
    }
    return lnv_uisem_nearest_nontransparent_(ui, ui->focused_node);
}

/* The item of a combo box that is at `at` in the window; `popup` has been hit there. {0}: there is none. */
static LnvSemanticId lnv_uisem_item_at_(const LnvUi *ui, LnvNode popup, LnvVec2 at)
{
    LnvSemanticId none = {{0u}, 0u, 0u};
    size_t i;
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        const LnvUiNode_ *box = pe->content.id == popup.id ? lnv_ui_get_node_(ui, pe->anchor) : NULL;
        const LnvUiClassEntry_ *cls = box != NULL && lnv_uisem_is_combo_(ui, box) && lnv_uisem_is_there_(ui, box) ? lnv_uisem_class_(ui, box) : NULL;
        LnvWidgetSelf self;
        LnvRect corner;
        LnvNode h;
        uint32_t sub;
        if (cls == NULL || cls->resolved_cb.semantic_hit_test_sub_id == NULL) continue;
        h = box->self_handle;
        corner = lnv_node_window_bounds(ui, h);
        lnv_ui_self_(ui, box, cls, LNV_UI_CB_(semantic_hit_test_sub_id), &self);
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        sub = cls->resolved_cb.semantic_hit_test_sub_id(&self, lnv_vec2(at.x - corner.x, at.y - corner.y));
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
        return sub != 0u ? lnv_semantic_id_virtual(h, sub) : none;
    }
    return none;
}

LnvSemanticId lnv_ui_semantic_hit_test(const LnvUi *ui, LnvVec2 point_dip)
{
    LnvSemanticId none = {{0u}, 0u, 0u};
    bool blocked_below = false;
    LnvNode hit = {0u};
    LnvNode cur;
    uint32_t guard = 0u;

    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return none;

    hit = lnv_uipop_hit_test_(ui, LNV_VIEWPORT_MAIN, point_dip, &blocked_below);
    if (hit.id == 0u && !blocked_below) {
        const LnvUiNode_ *root_n = lnv_ui_get_node_(ui, ui->root);
        if (root_n != NULL) {
            hit = lnv_uiev_hit_test_node_(ui, root_n, point_dip);
        }
    }
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    if (hit.id == 0u) return none;

    /* Check hit node and ancestors for virtual child hit-test (e.g. TabView header, SplitView splitter).
     * Keep callback_depth raised across the walk so callbacks invoked by hit-test or transparency queries
     * cannot reclaim nodes mid-loop, and re-lookup `cn`/`cls` after each callback (KI-1257). */
    cur = hit;
    ui->self_mut->callback_depth++;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        const LnvUiClassEntry_ *cls;
        if (cn == NULL) break;
        cls = lnv_uisem_class_(ui, cn);
        if (cls != NULL && (cls->resolved_cb.semantic_hit_test_sub_id != NULL || cls->resolved_cb.semantic_row != NULL) &&
            lnv_uisem_is_there_(ui, cn)) {
            LnvVec2 local_pt = lnv_uiev_window_to_local_(ui, cn, point_dip);
            LnvWidgetSelf self;
            uint32_t sid = 0u;
            if (cls->resolved_cb.semantic_hit_test_sub_id != NULL) {
                lnv_ui_self_(ui, cn, cls, LNV_UI_CB_(semantic_hit_test_sub_id), &self);
                ui->self_mut->callback_depth += LNV_UI_ASKING_;
                sid = cls->resolved_cb.semantic_hit_test_sub_id(&self, local_pt);
                ui->self_mut->callback_depth -= LNV_UI_ASKING_;
                cn = lnv_ui_get_node_(ui, cur);
                if (cn == NULL) break;
                cls = lnv_uisem_class_(ui, cn);
            }
            /* Not where a child is, such as an editor in the row. */
            if (sid == 0u && cls != NULL && cls->resolved_cb.semantic_row != NULL &&
                lnv_uisem_nearest_nontransparent_(ui, hit).node.id == cur.id) {
                cn = lnv_ui_get_node_(ui, cur);
                cls = cn != NULL ? lnv_uisem_class_(ui, cn) : NULL;
                if (cn == NULL) break;
                if (cls != NULL && cls->hooks != NULL && cls->hooks->area != NULL) {
                    sid = cls->hooks->area->row_at(ui, cn, local_pt);
                }
            }
            if (sid != 0u) {
                ui->self_mut->callback_depth--;
                lnv_ui_flush_deferred_destroys_(ui->self_mut);
                return lnv_semantic_id_virtual(cur, sid);
            }
            cn = lnv_ui_get_node_(ui, cur);
            if (cn == NULL) break;
        }
        if ((cn->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            const LnvSemanticId item = lnv_uisem_item_at_(ui, cur, point_dip);
            if (item.sub_id != 0u) {
                ui->self_mut->callback_depth--;
                lnv_ui_flush_deferred_destroys_(ui->self_mut);
                return item;
            }
            cn = lnv_ui_get_node_(ui, cur);
            if (cn == NULL) break;
        }
        cur = cn->parent;
    }
    ui->self_mut->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui->self_mut);

    return lnv_uisem_nearest_nontransparent_(ui, hit);
}

/* ==== Semantic Actions (RFC-0011 §11 & RFC-0017 §2.3) ======================================== */

/* What a screen reader has set is told as if it had been done with the keys (KI-2266). `old_v` has to be a copy. */
static void lnv_uisem_tell_value_(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *old_v, const LnvValue *new_v)
{
    const LnvUiNode_ *n;
    LnvValueChangedEventArgs va;
    if (old_v->type == new_v->type) {
        if (new_v->type == LNV_VALUE_FLOAT && fabsf(new_v->u.f - old_v->u.f) <= 1e-6f) return;
        if (new_v->type == LNV_VALUE_STRING && new_v->u.str.len == old_v->u.str.len &&
            (new_v->u.str.len == 0u || memcmp(new_v->u.str.ptr, old_v->u.str.ptr, new_v->u.str.len) == 0)) return;
    }
    memset(&va, 0, sizeof(va));
    va.property = prop;
    va.old_value = *old_v;
    va.new_value = *new_v;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE, &va);
    if (lnv_ui_get_node_(ui, node) == NULL) return;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    n = lnv_ui_get_node_(ui, node);
    if (n != NULL && lnv_uisem_role_(ui, n) == LNV_ROLE_SLIDER) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
    }
}

/* Copy an interned LNV_VALUE_STRING into a caller-owned stack or heap buffer so subsequent
 * lnv_node_set calls or VALUE_CHANGED listeners cannot free the pointer under our feet. */
static LnvResult lnv_uisem_copy_str_val_(LnvUi *ui, LnvValue *v, char *stack_buf, size_t stack_cap,
                                         char **out_heap, size_t *out_cap)
{
    *out_heap = NULL;
    *out_cap = 0u;
    if (v->type != LNV_VALUE_STRING) return LNV_OK;
    if (v->u.str.ptr == NULL || v->u.str.len == 0u) {
        v->u.str.ptr = "";
        v->u.str.len = 0u;
        return LNV_OK;
    }
    if (v->u.str.len < stack_cap) {
        memcpy(stack_buf, v->u.str.ptr, v->u.str.len);
        stack_buf[v->u.str.len] = '\0';
        v->u.str.ptr = stack_buf;
        return LNV_OK;
    }
    if (v->u.str.len == SIZE_MAX) {
        return lnv_ui_fail_(ui, LNV_ERR_OVERFLOW,
                            "lnv_ui_semantic_action(SET_VALUE): string length overflow");
    }
    *out_cap = v->u.str.len + 1u;
    *out_heap = (char *)lnv_alloc(ui->alloc, *out_cap, 1u);
    if (*out_heap == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(*out_heap, v->u.str.ptr, v->u.str.len);
    (*out_heap)[v->u.str.len] = '\0';
    v->u.str.ptr = *out_heap;
    return LNV_OK;
}

static LnvResult lnv_uisem_action_(LnvUi *ui, LnvSemanticId id, uint32_t action, const LnvValue *arg)
{
    LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    LnvSemanticInfo info;
    LnvResult r;

    r = lnv_ui_check_mutable_(ui, "lnv_ui_semantic_action_ex");
    if (r != LNV_OK) return r;
    if (id.reserved != 0u || action == 0u || (action & (action - 1u)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_semantic_action_ex: expected a single action bit and reserved == 0");
    }
    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    info = lnv_semantic_info_init();
    r = lnv_ui_semantic_info(ui, id, &info);
    if (r != LNV_OK) return r;
    if ((info.base.states & (LNV_SEM_STATE_DISABLED | LNV_SEM_STATE_HIDDEN)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_semantic_action_ex: target is disabled or hidden");
    }
    if ((action == LNV_SEM_ACTION_SET_VALUE || action == LNV_SEM_ACTION_INCREMENT ||
         action == LNV_SEM_ACTION_DECREMENT) &&
        (info.base.states & LNV_SEM_STATE_READ_ONLY) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_semantic_action_ex: target is read-only");
    }
    if ((info.base.actions & action) == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_UNSUPPORTED, "lnv_ui_semantic_action_ex: action 0x%x is not supported",
                            (unsigned)action);
    }

    /* Re-lookup node and class after lnv_ui_semantic_info (which may invoke widget callbacks). */
    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    cls = lnv_uisem_class_(ui, n);
    if (id.sub_id != 0u) {
        const LnvUiAreaHooks_ *rows = lnv_uisem_rows_(cls, id.sub_id);
        if (rows != NULL) return rows->row_action(ui, id.node, id.sub_id, action, arg);
        if (cls == NULL || cls->resolved_cb.semantic_action == NULL) {
            return LNV_ERR_UNSUPPORTED;
        }
        {
            LnvWidgetSelf self;
            lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_action), &self);
            return cls->resolved_cb.semantic_action(&self, id.sub_id, action, arg);
        }
    }

    /* Real node (`sub_id == 0`): give widget class custom semantic_action first chance. */
    if (cls != NULL && cls->resolved_cb.semantic_action != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_action), &self);
        r = cls->resolved_cb.semantic_action(&self, 0u, action, arg);
        if (r != LNV_ERR_UNSUPPORTED) return r;
        /* Re-lookup node after semantic_action callback; stop if destroyed. */
        n = lnv_ui_get_node_(ui, id.node);
        if (n == NULL) return LNV_ERR_STALE_HANDLE;
    }
    if (action == LNV_SEM_ACTION_SCROLL && cls != NULL && cls->hooks != NULL && cls->hooks->area != NULL) {
        return cls->hooks->area->semantic_scroll(ui, id.node, arg);
    }

    /* ListView realized row actions (SELECT / DESELECT / SCROLL_INTO_VIEW / MOVE_*). */
    if (info.base.role == LNV_ROLE_LIST_ITEM &&
        (action == LNV_SEM_ACTION_SELECT || action == LNV_SEM_ACTION_DESELECT || action == LNV_SEM_ACTION_SCROLL_INTO_VIEW ||
         action == LNV_SEM_ACTION_MOVE_BACKWARD || action == LNV_SEM_ACTION_MOVE_FORWARD)) {
        const LnvUiNode_ *lv_parent = NULL;
        if (lnv_uisem_parent_is_widget_(ui, n, LNV_WIDGET_LIST_VIEW, &lv_parent)) {
            r = ui->kind.list_view->row_action(ui, lv_parent->self_handle, id.node, action, arg);
            if (r != LNV_ERR_UNSUPPORTED) return r;
        }
    }
    if (n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        const LnvUiClassEntry_ *pcls = pn != NULL ? lnv_uisem_class_(ui, pn) : NULL;
        if (pcls != NULL && pcls->child_sem != NULL && pcls->child_sem->action != NULL) {
            r = pcls->child_sem->action(ui, pn->self_handle, id.node, action, arg);
            if (r != LNV_ERR_UNSUPPORTED) return r;
            n = lnv_ui_get_node_(ui, id.node);
            if (n == NULL) return LNV_ERR_STALE_HANDLE;
        }
    }

    if (action == LNV_SEM_ACTION_FOCUS) {
        r = lnv_node_focus(ui, id.node, LNV_FOCUS_PROGRAM);
        return (r == LNV_OK && lnv_ui_get_node_(ui, id.node) == NULL) ? LNV_ERR_STALE_HANDLE : r;
    }
    if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
        return lnv_node_scroll_into_view(ui, id.node, false);
    }
    if (action == LNV_SEM_ACTION_CLICK || (action == LNV_SEM_ACTION_SELECT && info.base.role == LNV_ROLE_RADIO)) {
        LnvClickEventArgs ca;
        ca.button = LNV_BUTTON_LEFT;
        ca.clicks = 1u;
        ca.mods = 0u;
        (void)lnv_uiev_dispatch_ext_(ui, id.node, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE, &ca);
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_SET_VALUE) {
        const LnvUiPropEntry_ *pe;
        LnvValue old_v, new_v;
        char old_str_stack[256], new_str_stack[256];
        char *old_str_heap = NULL, *new_str_heap = NULL;
        size_t old_str_cap = 0u, new_str_cap = 0u;
        const LnvAllocator *alloc = ui->alloc;
        if (arg == NULL) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_semantic_action(SET_VALUE): arg is NULL");
        }
        if (lnv_ui_kind_(ui, n) == LNV_WIDGET_TAB_VIEW) {
            return ui->kind.tab_view->set_value(ui, id.node, arg);
        }
        pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_VALUE);
        if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
            pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_TEXT);
        }
        if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
            return LNV_ERR_UNSUPPORTED;
        }
        (void)lnv_uiprop_eval_(ui, n, pe, &old_v);
        /* Copy old string before lnv_node_set releases the interned pool entry (36#1). */
        r = lnv_uisem_copy_str_val_(ui, &old_v, old_str_stack, sizeof(old_str_stack), &old_str_heap, &old_str_cap);
        if (r != LNV_OK) return r;
        r = lnv_node_set(ui, id.node, pe->id, arg);
        if (r != LNV_OK) {
            if (old_str_heap != NULL) lnv_free(alloc, old_str_heap, old_str_cap, 1u);
            return r;
        }
        n = lnv_ui_get_node_(ui, id.node);
        if (n != NULL) {
            (void)lnv_uiprop_eval_(ui, n, pe, &new_v);
            /* Copy new string as well: a VALUE_CHANGED listener can overwrite the property before later listeners run. */
            r = lnv_uisem_copy_str_val_(ui, &new_v, new_str_stack, sizeof(new_str_stack), &new_str_heap, &new_str_cap);
            if (r == LNV_OK) {
                lnv_uisem_tell_value_(ui, id.node, pe->id, &old_v, &new_v);
            }
        }
        if (new_str_heap != NULL) lnv_free(alloc, new_str_heap, new_str_cap, 1u);
        if (old_str_heap != NULL) lnv_free(alloc, old_str_heap, old_str_cap, 1u);
        return r;
    }
    if (action == LNV_SEM_ACTION_INCREMENT || action == LNV_SEM_ACTION_DECREMENT) {
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_VALUE);
        float cur = 0.0f, step = 0.0f, lo = -INFINITY, hi = INFINITY, next;
        LnvValue old_v, nv;
        if (pe == NULL || pe->type != LNV_VALUE_FLOAT || !lnv_uiprop_is_applicable_(ui, n, pe)) {
            return LNV_ERR_UNSUPPORTED;
        }
        (void)lnv_uiprop_eval_(ui, n, pe, &old_v);
        cur = old_v.u.f;
        (void)lnv_uisem_float_prop_(ui, n, LNV_PROP_STEP, &step);
        (void)lnv_uisem_float_prop_(ui, n, LNV_PROP_MIN, &lo);
        (void)lnv_uisem_float_prop_(ui, n, LNV_PROP_MAX, &hi);
        /* Without steps a tenth of the way, as the sliders of the systems do it: a hundred swipes are too many. */
        if (!(step > 0.0f)) step = isfinite(lo) && isfinite(hi) && hi > lo ? (hi - lo) * 0.1f : 1.0f;
        next = (action == LNV_SEM_ACTION_INCREMENT) ? (cur + step) : (cur - step);
        if (isfinite(lo) && next < lo) next = lo;
        if (isfinite(hi) && next > hi) next = hi;
        memset(&nv, 0, sizeof(nv));
        nv.type = LNV_VALUE_FLOAT;
        nv.u.f = next;
        r = lnv_node_set(ui, id.node, LNV_PROP_VALUE, &nv);
        if (r != LNV_OK) return r;
        if (lnv_ui_get_node_(ui, id.node) != NULL) lnv_uisem_tell_value_(ui, id.node, LNV_PROP_VALUE, &old_v, &nv);
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

/* Widgets, models and handlers of the application run in here: what they destroy stays until the action is done. */
LnvResult lnv_ui_semantic_action_ex(LnvUi *ui, LnvSemanticId id, uint32_t action, const LnvValue *arg)
{
    const LnvResult r = lnv_ui_begin_call_(ui);
    return r == LNV_OK ? lnv_ui_end_call_(ui, lnv_uisem_action_(ui, id, action, arg)) : r;
}

LnvResult lnv_ui_semantic_action(LnvUi *ui, LnvNode node, uint32_t action, const LnvValue *arg)
{
    return lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(node), action, arg);
}

/* ==== Incremental Semantic Event Queue & Observer (RFC-0017 §3) ============================== */

static uint64_t lnv_uisem_ev_hash_(LnvSemanticEventKind kind, LnvSemanticId id)
{
    uint64_t h = id.node.id ^ ((uint64_t)id.sub_id << 32) ^ ((uint64_t)kind * 0x9E3779B97F4A7C15ULL);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBULL;
    h ^= h >> 31;
    return h;
}

static void lnv_uisem_dedup_clear_(LnvUi *ui)
{
    if (ui->sem_dedup_buckets != NULL && ui->sem_dedup_cap > 0u) {
        memset(ui->sem_dedup_buckets, 0, (size_t)ui->sem_dedup_cap * sizeof(uint32_t));
    }
}

static bool lnv_uisem_dedup_ensure_(LnvUi *ui, size_t needed_items)
{
    uint32_t want = ui->sem_dedup_cap;
    uint32_t *nb;
    size_t i;
    if (want == 0u) want = 128u;
    while ((size_t)want < needed_items * 2u && want < 16384u) want *= 2u;
    if (want == ui->sem_dedup_cap && ui->sem_dedup_buckets != NULL) return true;

    nb = (uint32_t *)lnv_alloc(ui->alloc, (size_t)want * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (nb == NULL) return false;
    memset(nb, 0, (size_t)want * sizeof(uint32_t));
    if (ui->sem_dedup_buckets != NULL) {
        lnv_free(ui->alloc, ui->sem_dedup_buckets, (size_t)ui->sem_dedup_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    ui->sem_dedup_buckets = nb;
    ui->sem_dedup_cap = want;

    /* Rehash existing sem_events. */
    for (i = 0u; i < ui->sem_events.count; ++i) {
        const LnvUiSemEv_ *e = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, i);
        uint32_t mask = want - 1u;
        uint32_t slot = (uint32_t)lnv_uisem_ev_hash_(e->kind, e->id) & mask;
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = (uint32_t)(i + 1u);
    }
    return true;
}

static uint32_t lnv_uisem_dedup_find_(const LnvUi *ui, LnvSemanticEventKind kind, LnvSemanticId id)
{
    uint32_t mask, slot;
    if (ui->sem_dedup_buckets == NULL || ui->sem_dedup_cap == 0u) return UINT32_MAX;
    mask = ui->sem_dedup_cap - 1u;
    slot = (uint32_t)lnv_uisem_ev_hash_(kind, id) & mask;
    while (ui->sem_dedup_buckets[slot] != 0u) {
        uint32_t idx = ui->sem_dedup_buckets[slot] - 1u;
        const LnvUiSemEv_ *e = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, idx);
        if (e->kind == kind && lnv_semantic_id_equal(e->id, id)) return idx;
        slot = (slot + 1u) & mask;
    }
    return UINT32_MAX;
}

static void lnv_uisem_dedup_insert_(LnvUi *ui, LnvSemanticEventKind kind, LnvSemanticId id, uint32_t idx)
{
    uint32_t mask, slot;
    if (ui->sem_dedup_buckets == NULL || ui->sem_dedup_cap == 0u) return;
    mask = ui->sem_dedup_cap - 1u;
    slot = (uint32_t)lnv_uisem_ev_hash_(kind, id) & mask;
    while (ui->sem_dedup_buckets[slot] != 0u) slot = (slot + 1u) & mask;
    ui->sem_dedup_buckets[slot] = idx + 1u;
}

static void lnv_uisem_collapse_overflow_(LnvUi *ui)
{
    LnvUiSemEv_ root_struct;
    memset(&root_struct, 0, sizeof(root_struct));
    root_struct.kind = LNV_SEM_EVENT_STRUCTURE_CHANGED;
    root_struct.id = lnv_semantic_id_node(ui->root);
    root_struct.str_offset = UINT32_MAX;

    ui->sem_events.count = 0u;
    ui->sem_str_buf.count = 0u;
    lnv_uisem_dedup_clear_(ui);
    ui->sem_overflowed = true;
    (void)lnv_vec_push(&ui->sem_events, &root_struct);
    lnv_uisem_dedup_insert_(ui, root_struct.kind, root_struct.id, 0u);
}

/* Hard upper bound on sem_str_buf per frame: at most every queued live event at max announce size
   (~4 MiB << UINT32_MAX), preventing unbounded growth and uint32_t offset truncation (10#13). */
#define LNV_UI_MAX_SEM_STR_BYTES ((size_t)LNV_UI_MAX_SEMANTIC_EVENTS * ((size_t)LNV_UI_MAX_ANNOUNCE_BYTES + 1u))

static LnvResult lnv_uisem_compact_str_buf_(LnvUi *ui, uint32_t skip_idx)
{
    size_t i;
    LnvResult r;
    ui->sem_str_drain.count = 0u;
    for (i = 0u; i < ui->sem_events.count; ++i) {
        LnvUiSemEv_ *e = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, i);
        size_t dst_off;
        if ((uint32_t)i == skip_idx || e->str_offset == UINT32_MAX) continue;
        if ((size_t)e->str_offset + (size_t)e->str_len + 1u > ui->sem_str_buf.count) {
            e->str_offset = UINT32_MAX;
            e->str_len = 0u;
            continue;
        }
        dst_off = ui->sem_str_drain.count;
        r = lnv_vec_reserve(&ui->sem_str_drain, dst_off + (size_t)e->str_len + 1u);
        if (r != LNV_OK) {
            ui->sem_str_drain.count = 0u;
            return r;
        }
        memcpy((char *)ui->sem_str_drain.data + dst_off, (const char *)ui->sem_str_buf.data + e->str_offset,
               (size_t)e->str_len + 1u);
        ui->sem_str_drain.count = dst_off + (size_t)e->str_len + 1u;
        e->str_offset = (uint32_t)dst_off;
    }
    {
        LnvVec tmp = ui->sem_str_buf;
        ui->sem_str_buf = ui->sem_str_drain;
        ui->sem_str_drain = tmp;
        ui->sem_str_drain.count = 0u;
    }
    return LNV_OK;
}

static LnvResult lnv_uisem_copy_str_(LnvUi *ui, const char *text, size_t len, uint32_t *out_off, uint32_t *out_len)
{
    size_t old_cnt;
    LnvResult r;
    if (text == NULL) {
        *out_off = UINT32_MAX;
        *out_len = 0u;
        return LNV_OK;
    }
    old_cnt = ui->sem_str_buf.count;
    if (len >= LNV_UI_MAX_SEM_STR_BYTES || old_cnt > LNV_UI_MAX_SEM_STR_BYTES - len - 1u) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    r = lnv_vec_reserve(&ui->sem_str_buf, old_cnt + len + 1u);
    if (r != LNV_OK) return r;
    if (len > 0u) {
        memcpy((char *)ui->sem_str_buf.data + old_cnt, text, len);
    }
    ((char *)ui->sem_str_buf.data)[old_cnt + len] = '\0';
    ui->sem_str_buf.count = old_cnt + len + 1u;
    *out_off = (uint32_t)old_cnt;
    *out_len = (uint32_t)len;
    return LNV_OK;
}

static LnvResult lnv_uisem_push_live_ev_(LnvUi *ui, LnvSemanticId id, LnvLiveRegion politeness, const char *text,
                                         size_t len)
{
    uint32_t existing;
    LnvUiSemEv_ ev;
    LnvResult r;
    if (!lnv_uisem_has_observer_(ui) || politeness == LNV_LIVE_OFF) return LNV_OK;

    if (ui->sem_overflowed) {
        /* Already overflowed this frame: drop without copying text into sem_str_buf (10#13). */
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }
    if (!lnv_uisem_dedup_ensure_(ui, ui->sem_events.count + 1u)) {
        lnv_uisem_collapse_overflow_(ui);
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    existing = lnv_uisem_dedup_find_(ui, LNV_SEM_EVENT_LIVE_REGION, id);
    if (existing != UINT32_MAX) {
        LnvUiSemEv_ *dst = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, existing);
        dst->live_region = politeness;
        if (text != NULL) {
            if (dst->str_offset != UINT32_MAX && len <= (size_t)dst->str_len &&
                (size_t)dst->str_offset + (size_t)dst->str_len + 1u <= ui->sem_str_buf.count) {
                /* Overwrite in place when the new text fits in the previous slot (zero growth). */
                if (len > 0u) memcpy((char *)ui->sem_str_buf.data + dst->str_offset, text, len);
                ((char *)ui->sem_str_buf.data)[dst->str_offset + len] = '\0';
                dst->str_len = (uint32_t)len;
            } else {
                uint32_t off = UINT32_MAX, slen = 0u;
                bool at_tail = (dst->str_offset != UINT32_MAX &&
                                (size_t)dst->str_offset + (size_t)dst->str_len + 1u == ui->sem_str_buf.count);
                uint32_t old_off = dst->str_offset;
                /* Clear previous slot reference before truncating/compacting/copying so OOM never dangles (36#16). */
                dst->str_offset = UINT32_MAX;
                dst->str_len = 0u;
                if (at_tail) {
                    ui->sem_str_buf.count = old_off;
                }
                if (len < LNV_UI_MAX_SEM_STR_BYTES &&
                    ui->sem_str_buf.count > LNV_UI_MAX_SEM_STR_BYTES - len - 1u) {
                    (void)lnv_uisem_compact_str_buf_(ui, existing);
                    dst = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, existing);
                }
                r = lnv_uisem_copy_str_(ui, text, len, &off, &slen);
                if (r == LNV_ERR_LIMIT_EXCEEDED) {
                    lnv_uisem_collapse_overflow_(ui);
                    ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
                    return LNV_OK;
                }
                if (r != LNV_OK) return r;
                dst->str_offset = off;
                dst->str_len = slen;
            }
        }
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    if (ui->sem_events.count >= LNV_UI_MAX_SEMANTIC_EVENTS) {
        lnv_uisem_collapse_overflow_(ui);
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_LIVE_REGION;
    ev.viewport = lnv_ui_node_viewport_(ui, id.node);
    ev.id = id;
    ev.live_region = politeness;
    ev.str_offset = UINT32_MAX;
    ev.str_len = 0u;
    if (text != NULL) {
        if (len < LNV_UI_MAX_SEM_STR_BYTES && ui->sem_str_buf.count > LNV_UI_MAX_SEM_STR_BYTES - len - 1u) {
            (void)lnv_uisem_compact_str_buf_(ui, UINT32_MAX);
        }
        r = lnv_uisem_copy_str_(ui, text, len, &ev.str_offset, &ev.str_len);
        if (r == LNV_ERR_LIMIT_EXCEEDED) {
            lnv_uisem_collapse_overflow_(ui);
            ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
            return LNV_OK;
        }
        if (r != LNV_OK) return r;
    }

    r = lnv_vec_push(&ui->sem_events, &ev);
    if (r != LNV_OK) {
        lnv_uisem_collapse_overflow_(ui);
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }
    lnv_uisem_dedup_insert_(ui, ev.kind, ev.id, (uint32_t)(ui->sem_events.count - 1u));
    ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
    return LNV_OK;
}

/* Is there nothing to tell any more: a state that is as it was, or something of a node that has been destroyed or hidden
 * meanwhile? Where the focus is, what the application announces, and that a node has gone are told in any case. */
static bool lnv_uisem_is_idle_(const LnvUi *ui, const LnvUiSemEv_ *ev)
{
    const LnvUiNode_ *n;
    if (ev->kind == LNV_SEM_EVENT_STATE_CHANGED && ev->old_states == ev->new_states) return true;
    if (ev->kind < LNV_SEM_EVENT_VALUE_CHANGED || ev->kind > LNV_SEM_EVENT_LIVE_REGION) return false;
    n = lnv_ui_get_node_(ui, ev->id.node);
    if (ev->kind == LNV_SEM_EVENT_LIVE_REGION) return n == NULL && lnv_ui_viewport_root_(ui, ev->viewport).id == 0u;
    return n == NULL || !lnv_uisem_is_there_(ui, n);
}

/* Whose event it is. What was announced for a node that has gone meanwhile, such as "Row deleted", is told by its window: nothing
 * may name the node after its NODE_DESTROYED. */
static LnvSemanticId lnv_uisem_told_by_(const LnvUi *ui, const LnvUiSemEv_ *ev)
{
    if (ev->kind != LNV_SEM_EVENT_LIVE_REGION || lnv_ui_get_node_(ui, ev->id.node) != NULL) return ev->id;
    return lnv_semantic_id_node(lnv_ui_viewport_root_(ui, ev->viewport));
}

static LnvResult lnv_uisem_push_ev_(LnvUi *ui, const LnvUiSemEv_ *ev)
{
    uint32_t existing;
    LnvResult r;
    if (!lnv_uisem_has_observer_(ui)) return LNV_OK;

    if (ev->kind == LNV_SEM_EVENT_NODE_DESTROYED) {
        /* Always preserve NODE_DESTROYED so bridges never leak disconnected providers. */
        r = lnv_vec_push(&ui->sem_destroyed, ev);
        if (r == LNV_OK) ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return r;
    }

    if (ev->kind == LNV_SEM_EVENT_FOCUS_CHANGED) {
        ui->sem_focus_pending = true;
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    if (lnv_uisem_is_idle_(ui, ev)) return LNV_OK;

    if (ui->sem_overflowed) {
        /* Tree-wide root STRUCTURE_CHANGED already supersedes non-destroyed/non-focus events. */
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    if (!lnv_uisem_dedup_ensure_(ui, ui->sem_events.count + 1u)) {
        lnv_uisem_collapse_overflow_(ui);
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    existing = lnv_uisem_dedup_find_(ui, ev->kind, ev->id);
    if (existing != UINT32_MAX) {
        LnvUiSemEv_ *dst = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, existing);
        dst->parent_id = ev->parent_id;
        dst->new_states = ev->new_states; /* keep original old_states for net frame diff */
        dst->live_region = ev->live_region;
        if (ev->str_offset != UINT32_MAX) {
            dst->str_offset = ev->str_offset;
            dst->str_len = ev->str_len;
        }
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    if (ui->sem_events.count >= LNV_UI_MAX_SEMANTIC_EVENTS) {
        lnv_uisem_collapse_overflow_(ui);
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }

    r = lnv_vec_push(&ui->sem_events, ev);
    if (r != LNV_OK) {
        lnv_uisem_collapse_overflow_(ui);
        ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
        return LNV_OK;
    }
    lnv_uisem_dedup_insert_(ui, ev->kind, ev->id, (uint32_t)(ui->sem_events.count - 1u));
    ui->tree_dirty |= LNV_UI_DIRTY_SEMANTICS;
    return LNV_OK;
}

LnvResult lnv_uisem_init_(LnvUi *ui)
{
    ui->sem_observer = NULL;
    ui->sem_observer_v2 = NULL;
    ui->sem_observer_user = NULL;
    lnv_vec_init(&ui->sem_events, ui->alloc, sizeof(LnvUiSemEv_), LNV_ALIGNOF(LnvUiSemEv_));
    lnv_vec_init(&ui->sem_destroyed, ui->alloc, sizeof(LnvUiSemEv_), LNV_ALIGNOF(LnvUiSemEv_));
    lnv_vec_init(&ui->sem_drain, ui->alloc, sizeof(LnvSemanticEvent), LNV_ALIGNOF(LnvSemanticEvent));
    lnv_vec_init(&ui->sem_drain_v2, ui->alloc, sizeof(LnvSemanticEventV2), LNV_ALIGNOF(LnvSemanticEventV2));
    lnv_vec_init(&ui->sem_str_buf, ui->alloc, 1u, 1u);
    lnv_vec_init(&ui->sem_str_drain, ui->alloc, 1u, 1u);
    ui->sem_dedup_buckets = NULL;
    ui->sem_dedup_cap = 0u;
    ui->sem_overflowed = false;
    ui->sem_focus_pending = false;
    memset(&ui->sem_last_focus, 0, sizeof(ui->sem_last_focus));
    return LNV_OK;
}

void lnv_uisem_destroy_(LnvUi *ui)
{
    ui->sem_observer = NULL;
    ui->sem_observer_v2 = NULL;
    ui->sem_observer_user = NULL;
    if (ui->sem_dedup_buckets != NULL) {
        lnv_free(ui->alloc, ui->sem_dedup_buckets, (size_t)ui->sem_dedup_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        ui->sem_dedup_buckets = NULL;
        ui->sem_dedup_cap = 0u;
    }
    lnv_vec_destroy(&ui->sem_str_drain);
    lnv_vec_destroy(&ui->sem_str_buf);
    lnv_vec_destroy(&ui->sem_drain_v2);
    lnv_vec_destroy(&ui->sem_drain);
    lnv_vec_destroy(&ui->sem_destroyed);
    lnv_vec_destroy(&ui->sem_events);
}

bool lnv_uisem_needs_frame_(const LnvUi *ui)
{
    if (!lnv_uisem_has_observer_(ui)) return false;
    return ui->sem_events.count > 0u || ui->sem_destroyed.count > 0u || ui->sem_focus_pending;
}

void lnv_uisem_flush_(LnvUi *ui)
{
    LnvSemanticObserverFn fn;
    LnvSemanticObserverV2Fn fn_v2;
    void *user;
    LnvSemanticId cur_focus;
    bool emit_focus;
    size_t total, i;
    const char *str_base;

    if (!lnv_uisem_has_observer_(ui)) {
        if (ui != NULL) {
            ui->sem_events.count = 0u;
            ui->sem_destroyed.count = 0u;
            ui->sem_str_buf.count = 0u;
            ui->sem_overflowed = false;
            ui->sem_focus_pending = false;
            ui->tree_dirty &= ~(uint32_t)LNV_UI_DIRTY_SEMANTICS;
        }
        return;
    }

    cur_focus = lnv_ui_semantic_focused(ui);
    emit_focus = ui->sem_focus_pending || !lnv_semantic_id_equal(cur_focus, ui->sem_last_focus);
    total = ui->sem_destroyed.count + ui->sem_events.count + (emit_focus ? 1u : 0u);
    if (total == 0u) {
        ui->tree_dirty &= ~(uint32_t)LNV_UI_DIRTY_SEMANTICS;
        return;
    }

    /* Copy pending announcement strings to drain buffer so re-entrancy cannot invalidate pointers. */
    ui->sem_str_drain.count = 0u;
    if (ui->sem_str_buf.count > 0u) {
        if (lnv_vec_reserve(&ui->sem_str_drain, ui->sem_str_buf.count) == LNV_OK) {
            memcpy(ui->sem_str_drain.data, ui->sem_str_buf.data, ui->sem_str_buf.count);
            ui->sem_str_drain.count = ui->sem_str_buf.count;
        }
    }
    str_base = (const char *)ui->sem_str_drain.data;

    fn = ui->sem_observer;
    fn_v2 = ui->sem_observer_v2;
    user = ui->sem_observer_user;

    if (fn_v2 != NULL) {
        ui->sem_drain_v2.count = 0u;
        if (lnv_vec_reserve(&ui->sem_drain_v2, total) != LNV_OK) {
            ui->sem_events.count = 0u;
            ui->sem_destroyed.count = 0u;
            ui->sem_str_buf.count = 0u;
            ui->sem_overflowed = false;
            ui->sem_focus_pending = false;
            ui->tree_dirty &= ~(uint32_t)LNV_UI_DIRTY_SEMANTICS;
            lnv_uisem_dedup_clear_(ui);
            return;
        }
        for (i = 0u; i < ui->sem_destroyed.count; ++i) {
            const LnvUiSemEv_ *src = LNV_VEC_AT(&ui->sem_destroyed, LnvUiSemEv_, i);
            LnvSemanticEventV2 pub2;
            memset(&pub2, 0, sizeof(pub2));
            pub2.size = (uint32_t)sizeof(LnvSemanticEventV2);
            pub2.viewport = src->viewport;
            pub2.base.kind = src->kind;
            pub2.base.id = src->id;
            pub2.base.parent_id = src->parent_id;
            (void)lnv_vec_push(&ui->sem_drain_v2, &pub2);
        }
        for (i = 0u; i < ui->sem_events.count; ++i) {
            const LnvUiSemEv_ *src = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, i);
            LnvSemanticEventV2 pub2;
            if (lnv_uisem_is_idle_(ui, src)) continue;
            memset(&pub2, 0, sizeof(pub2));
            pub2.size = (uint32_t)sizeof(LnvSemanticEventV2);
            pub2.viewport = src->viewport;
            pub2.base.kind = src->kind;
            pub2.base.id = lnv_uisem_told_by_(ui, src);
            pub2.base.parent_id = src->parent_id;
            pub2.base.old_states = src->old_states;
            pub2.base.new_states = src->new_states;
            pub2.base.live_region = src->live_region;
            if (src->str_offset != UINT32_MAX && str_base != NULL && (size_t)src->str_offset < ui->sem_str_drain.count) {
                pub2.base.announcement = str_base + src->str_offset;
            }
            (void)lnv_vec_push(&ui->sem_drain_v2, &pub2);
        }
        if (emit_focus) {
            LnvSemanticEventV2 pub2;
            memset(&pub2, 0, sizeof(pub2));
            pub2.size = (uint32_t)sizeof(LnvSemanticEventV2);
            pub2.viewport = cur_focus.node.id != 0u ? lnv_ui_node_viewport_(ui, cur_focus.node) : ui->active_viewport;
            pub2.base.kind = LNV_SEM_EVENT_FOCUS_CHANGED;
            pub2.base.id = cur_focus;
            (void)lnv_vec_push(&ui->sem_drain_v2, &pub2);
            ui->sem_last_focus = cur_focus;
        }
        ui->sem_events.count = 0u;
        ui->sem_destroyed.count = 0u;
        ui->sem_str_buf.count = 0u;
        ui->sem_overflowed = false;
        ui->sem_focus_pending = false;
        ui->tree_dirty &= ~(uint32_t)LNV_UI_DIRTY_SEMANTICS;
        lnv_uisem_dedup_clear_(ui);

        if (ui->sem_drain_v2.count > 0u) {
            /* Move drain buffers out so re-entrant announcements/compactions inside observer cannot move them (finding 3). */
            LnvVec drain_keep = ui->sem_drain_v2;
            LnvVec str_keep = ui->sem_str_drain;
            lnv_vec_init(&ui->sem_drain_v2, ui->alloc, sizeof(LnvSemanticEventV2), LNV_ALIGNOF(LnvSemanticEventV2));
            lnv_vec_init(&ui->sem_str_drain, ui->alloc, sizeof(char), 1u);
            ui->callback_depth++;
            fn_v2(ui, (const LnvSemanticEventV2 *)drain_keep.data, (uint32_t)drain_keep.count, user);
            ui->callback_depth--;
            lnv_vec_destroy(&ui->sem_drain_v2);
            lnv_vec_destroy(&ui->sem_str_drain);
            drain_keep.count = 0u;
            str_keep.count = 0u;
            ui->sem_drain_v2 = drain_keep;
            ui->sem_str_drain = str_keep;
        } else {
            ui->sem_drain_v2.count = 0u;
            ui->sem_str_drain.count = 0u;
        }
        return;
    }

    ui->sem_drain.count = 0u;
    if (lnv_vec_reserve(&ui->sem_drain, total) != LNV_OK) {
        /* Clear queues to avoid stalling forever on OOM. */
        ui->sem_events.count = 0u;
        ui->sem_destroyed.count = 0u;
        ui->sem_str_buf.count = 0u;
        ui->sem_overflowed = false;
        ui->sem_focus_pending = false;
        ui->tree_dirty &= ~(uint32_t)LNV_UI_DIRTY_SEMANTICS;
        lnv_uisem_dedup_clear_(ui);
        return;
    }

    /* Emit NODE_DESTROYED first so bridges disconnect dead providers before processing updates. */
    for (i = 0u; i < ui->sem_destroyed.count; ++i) {
        const LnvUiSemEv_ *src = LNV_VEC_AT(&ui->sem_destroyed, LnvUiSemEv_, i);
        LnvSemanticEvent pub;
        memset(&pub, 0, sizeof(pub));
        pub.kind = src->kind;
        pub.id = src->id;
        pub.parent_id = src->parent_id;
        (void)lnv_vec_push(&ui->sem_drain, &pub);
    }

    for (i = 0u; i < ui->sem_events.count; ++i) {
        const LnvUiSemEv_ *src = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, i);
        LnvSemanticEvent pub;
        if (lnv_uisem_is_idle_(ui, src)) continue;
        memset(&pub, 0, sizeof(pub));
        pub.kind = src->kind;
        pub.id = lnv_uisem_told_by_(ui, src);
        pub.parent_id = src->parent_id;
        pub.old_states = src->old_states;
        pub.new_states = src->new_states;
        pub.live_region = src->live_region;
        if (src->str_offset != UINT32_MAX && str_base != NULL && (size_t)src->str_offset < ui->sem_str_drain.count) {
            pub.announcement = str_base + src->str_offset;
        }
        (void)lnv_vec_push(&ui->sem_drain, &pub);
    }

    if (emit_focus) {
        LnvSemanticEvent pub;
        memset(&pub, 0, sizeof(pub));
        pub.kind = LNV_SEM_EVENT_FOCUS_CHANGED;
        pub.id = cur_focus;
        (void)lnv_vec_push(&ui->sem_drain, &pub);
        ui->sem_last_focus = cur_focus;
    }

    /* Clear pending queues and DIRTY_SEMANTICS BEFORE calling observer so mutations inside the
       observer keep their own dirty bits for the next frame (KI-098) and steady-state reuses buffers. */
    ui->sem_events.count = 0u;
    ui->sem_destroyed.count = 0u;
    ui->sem_str_buf.count = 0u;
    ui->sem_overflowed = false;
    ui->sem_focus_pending = false;
    ui->tree_dirty &= ~(uint32_t)LNV_UI_DIRTY_SEMANTICS;
    lnv_uisem_dedup_clear_(ui);

    if (fn != NULL && ui->sem_drain.count > 0u) {
        /* Move drain buffers out so re-entrant announcements/compactions inside observer cannot move them (finding 3). */
        LnvVec drain_keep = ui->sem_drain;
        LnvVec str_keep = ui->sem_str_drain;
        lnv_vec_init(&ui->sem_drain, ui->alloc, sizeof(LnvSemanticEvent), LNV_ALIGNOF(LnvSemanticEvent));
        lnv_vec_init(&ui->sem_str_drain, ui->alloc, sizeof(char), 1u);
        ui->callback_depth++;
        fn(ui, (const LnvSemanticEvent *)drain_keep.data, (uint32_t)drain_keep.count, user);
        ui->callback_depth--;
        lnv_vec_destroy(&ui->sem_drain);
        lnv_vec_destroy(&ui->sem_str_drain);
        drain_keep.count = 0u;
        str_keep.count = 0u;
        ui->sem_drain = drain_keep;
        ui->sem_str_drain = str_keep;
    } else {
        ui->sem_drain.count = 0u;
        ui->sem_str_drain.count = 0u;
    }
}

LnvResult lnv_ui_set_semantic_observer(LnvUi *ui, LnvSemanticObserverFn fn, void *user)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_set_semantic_observer");
    if (r != LNV_OK) return r;
    ui->sem_observer = fn;
    ui->sem_observer_v2 = NULL;
    ui->sem_observer_user = fn != NULL ? user : NULL;
    if (fn == NULL) {
        ui->sem_events.count = 0u;
        ui->sem_destroyed.count = 0u;
        ui->sem_str_buf.count = 0u;
        ui->sem_overflowed = false;
        ui->sem_focus_pending = false;
        lnv_uisem_dedup_clear_(ui);
    } else {
        ui->sem_last_focus = lnv_ui_semantic_focused(ui);
    }
    return LNV_OK;
}

LnvResult lnv_ui_set_semantic_observer_v2(LnvUi *ui, LnvSemanticObserverV2Fn fn, void *user)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_set_semantic_observer_v2");
    if (r != LNV_OK) return r;
    ui->sem_observer = NULL;
    ui->sem_observer_v2 = fn;
    ui->sem_observer_user = fn != NULL ? user : NULL;
    if (fn == NULL) {
        ui->sem_events.count = 0u;
        ui->sem_destroyed.count = 0u;
        ui->sem_str_buf.count = 0u;
        ui->sem_overflowed = false;
        ui->sem_focus_pending = false;
        lnv_uisem_dedup_clear_(ui);
    } else {
        ui->sem_last_focus = lnv_ui_semantic_focused(ui);
    }
    return LNV_OK;
}

LnvResult lnv_ui_semantic_announce(LnvUi *ui, LnvSemanticId source, LnvLiveRegion politeness, const char *utf8_text)
{
    LnvResult r;
    size_t len;
    LnvSemanticId target;

    LNV_VERIFY_ARG(ui != NULL && utf8_text != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_semantic_announce");
    if (r != LNV_OK) return r;
    if (source.reserved != 0u || politeness > LNV_LIVE_ASSERTIVE) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_semantic_announce: invalid source or politeness");
    }
    len = strlen(utf8_text);
    if (len > LNV_UI_MAX_ANNOUNCE_BYTES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_semantic_announce: text exceeds %u bytes",
                            (unsigned)LNV_UI_MAX_ANNOUNCE_BYTES);
    }
    if (!lnv_uival_utf8_valid_(utf8_text, len)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_semantic_announce: invalid UTF-8");
    }
    if (source.node.id != 0u && lnv_ui_get_node_(ui, source.node) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }
    target = source.node.id != 0u ? source : lnv_semantic_id_node(ui->root);
    return lnv_uisem_push_live_ev_(ui, target, politeness, utf8_text, len);
}

/* ==== Internal Notification Hooks ============================================================ */

bool lnv_uisem_is_state_prop_(LnvPropId prop_id)
{
    return prop_id == LNV_PROP_CHECKED || prop_id == LNV_PROP_INDETERMINATE || prop_id == LNV_PROP_ENABLED ||
           prop_id == LNV_PROP_READ_ONLY || prop_id == LNV_PROP_FOCUSABLE || prop_id == LNV_PROP_VISIBILITY;
}

bool lnv_uisem_capture_states_(LnvUi *ui, LnvNode node, uint32_t *out_states)
{
    LnvSemantics sem;
    LnvResult r;
    if (!lnv_uisem_has_observer_(ui) || node.id == 0u || out_states == NULL) return false;
    /* lnv_ui_semantics invokes widget callbacks: hold callback_depth so destroys defer until callers finish. */
    ui->callback_depth++;
    r = lnv_ui_semantics(ui, node, &sem);
    ui->callback_depth--;
    if (r != LNV_OK) return false;
    *out_states = sem.states;
    return true;
}

void lnv_uisem_notify_state_from_old_(LnvUi *ui, LnvNode node, bool had_old, uint32_t old_states)
{
    LnvSemantics sem;
    LnvResult r;
    if (!had_old || !lnv_uisem_has_observer_(ui) || node.id == 0u) return;
    ui->callback_depth++;
    r = lnv_ui_semantics(ui, node, &sem);
    ui->callback_depth--;
    if (r != LNV_OK) return;
    lnv_uisem_notify_state_(ui, lnv_semantic_id_node(node), old_states, sem.states);
}

void lnv_uisem_notify_focus_(LnvUi *ui)
{
    LnvUiSemEv_ ev;
    if (!lnv_uisem_has_observer_(ui)) return;
    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_FOCUS_CHANGED;
    ev.viewport = ui->active_viewport;
    ev.str_offset = UINT32_MAX;
    (void)lnv_uisem_push_ev_(ui, &ev);
}

void lnv_uisem_notify_value_(LnvUi *ui, LnvSemanticId id)
{
    LnvUiSemEv_ ev;
    if (!lnv_uisem_has_observer_(ui) || id.node.id == 0u) return;
    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_VALUE_CHANGED;
    ev.viewport = lnv_ui_node_viewport_(ui, id.node);
    ev.id = id;
    ev.str_offset = UINT32_MAX;
    (void)lnv_uisem_push_ev_(ui, &ev);
}

void lnv_uisem_notify_state_(LnvUi *ui, LnvSemanticId id, uint32_t old_states, uint32_t new_states)
{
    LnvUiSemEv_ ev;
    if (!lnv_uisem_has_observer_(ui) || id.node.id == 0u || old_states == new_states) return;
    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_STATE_CHANGED;
    ev.viewport = lnv_ui_node_viewport_(ui, id.node);
    ev.id = id;
    ev.old_states = old_states;
    ev.new_states = new_states;
    ev.str_offset = UINT32_MAX;
    (void)lnv_uisem_push_ev_(ui, &ev);
}

void lnv_uisem_notify_name_(LnvUi *ui, LnvSemanticId id)
{
    LnvUiSemEv_ ev;
    if (!lnv_uisem_has_observer_(ui) || id.node.id == 0u) return;
    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_NAME_CHANGED;
    ev.viewport = lnv_ui_node_viewport_(ui, id.node);
    ev.id = id;
    ev.str_offset = UINT32_MAX;
    (void)lnv_uisem_push_ev_(ui, &ev);
}

/* What a screen reader has as `around` has other children. */
static void lnv_uisem_push_structure_(LnvUi *ui, LnvNode around)
{
    LnvUiSemEv_ ev;
    LnvSemanticId resolved = lnv_uisem_nearest_nontransparent_(ui, around);
    if (resolved.node.id == 0u) return;
    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_STRUCTURE_CHANGED;
    ev.viewport = lnv_ui_node_viewport_(ui, resolved.node);
    ev.id = resolved;
    ev.parent_id = resolved;
    ev.str_offset = UINT32_MAX;
    (void)lnv_uisem_push_ev_(ui, &ev);
}

void lnv_uisem_notify_structure_(LnvUi *ui, LnvNode parent)
{
    const LnvUiNode_ *n = lnv_uisem_has_observer_(ui) ? lnv_ui_get_node_(ui, parent) : NULL;
    if (n == NULL) return;
    /* Inside accessibleHidden=subtree even the focused node exposes only itself and no real children, so real-tree
     * child changes under it do not change the semantic tree (KI-1259). Window roots still expose popups. */
    if ((n->flags & LNV_UISEM_WINDOW_ROOT_) == 0u && lnv_uisem_hidden_by_(ui, n, NULL) != NULL) return;
    lnv_uisem_push_structure_(ui, parent);
}

/* True if `child` (or a descendant of it) holds keyboard focus inside an accessibleHidden=subtree ancestor
 * of `parent`, so moving, detaching, or re-rooting `child` changes the semantic children at the outermost
 * hidden ancestor's semantic parent (KI-2175). */
bool lnv_uisem_child_had_hidden_focus_(const LnvUi *ui, LnvNode parent, LnvNode child)
{
    const LnvUiNode_ *pn, *cn;
    if (!lnv_uisem_has_observer_(ui) || !ui->sem_any_hidden || ui->focused_node.id == 0u) return false;
    pn = lnv_ui_get_node_(ui, parent);
    cn = lnv_ui_get_node_(ui, child);
    if (pn == NULL || cn == NULL) return false;
    if ((pn->flags & LNV_UISEM_WINDOW_ROOT_) != 0u || lnv_uisem_hidden_by_(ui, pn, NULL) == NULL) return false;
    return child.id == ui->focused_node.id || lnv_uisem_focus_in_(ui, cn) != NULL;
}

void lnv_uisem_notify_structure_forced_(LnvUi *ui, LnvNode parent)
{
    if (!lnv_uisem_has_observer_(ui) || lnv_ui_get_node_(ui, parent) == NULL) return;
    lnv_uisem_push_structure_(ui, parent);
}

void lnv_uisem_notify_parts_structure_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_uisem_has_observer_(ui) ? lnv_ui_get_node_(ui, node) : NULL;
    if (n == NULL || !lnv_uisem_is_there_(ui, n)) return;
    lnv_uisem_push_structure_(ui, node);
}

/* Whose child `n` is for a screen reader; the content of a popup is that of the window. Id 0: `n` is NULL or has none. */
static LnvNode lnv_uisem_around_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvNode around = {0u};
    if (n != NULL) around = n->parent;
    if (n != NULL && around.id == 0u && (n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        around = lnv_ui_viewport_root_(ui, lnv_ui_node_viewport_(ui, n->self_handle));
    }
    return around;
}

/* Whether it can be used is all that a reader knows of a thing without a role: with that it comes or goes (RFC-0059 §5.2). */
void lnv_uisem_notify_use_(LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_uisem_has_observer_(ui) ? lnv_ui_get_node_(ui, node) : NULL;
    const LnvNode around = lnv_uisem_around_(ui, n);
    if (around.id != 0u && lnv_uisem_role_(ui, n) <= LNV_ROLE_GROUP) lnv_uisem_notify_structure_(ui, around);
}

void lnv_uisem_focus_moved_(LnvUi *ui, LnvNode from, LnvNode to)
{
    int i;
    if (!lnv_uisem_has_observer_(ui)) return;
    for (i = 0; i < 2; ++i) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, i == 0 ? from : to);
        const LnvNode around = lnv_uisem_around_(ui, n);
        if (around.id != 0u && (lnv_uisem_hides_(ui, n) != LNV_PROP_ACCESSIBLE_HIDDEN_NONE ||
                                lnv_uisem_hidden_by_(ui, n, NULL) != NULL)) {
            lnv_uisem_push_structure_(ui, around);
        }
    }
}

/* What a widget says about itself or a part of it: `changed` are the LNV_SEM_STATE_* that were different before. If it says so
 * several times in a frame, all of them count, whatever they have been in between. */
void lnv_uisem_notify_states_(LnvUi *ui, LnvSemanticId id, uint32_t changed)
{
    LnvSemanticInfo info = lnv_semantic_info_init();
    uint32_t at;
    LnvResult r;
    if (!lnv_uisem_has_observer_(ui) || changed == 0u) return;
    ui->callback_depth++;
    r = lnv_ui_semantic_info(ui, id, &info);
    ui->callback_depth--;
    if (r != LNV_OK) return;
    at = lnv_uisem_dedup_find_(ui, LNV_SEM_EVENT_STATE_CHANGED, id);
    if (at != UINT32_MAX) {
        const LnvUiSemEv_ *before = LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, at);
        changed |= before->old_states ^ before->new_states;
        LNV_VEC_AT(&ui->sem_events, LnvUiSemEv_, at)->old_states = info.base.states ^ changed;
    }
    lnv_uisem_notify_state_(ui, id, info.base.states ^ changed, info.base.states);
}

void lnv_uisem_notify_text_sel_(LnvUi *ui, LnvNode node)
{
    LnvUiSemEv_ ev;
    if (!lnv_uisem_has_observer_(ui) || node.id == 0u) return;
    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_TEXT_SEL_CHANGED;
    ev.viewport = lnv_ui_node_viewport_(ui, node);
    ev.id = lnv_semantic_id_node(node);
    ev.str_offset = UINT32_MAX;
    (void)lnv_uisem_push_ev_(ui, &ev);
}

void lnv_uisem_notify_live_(LnvUi *ui, LnvSemanticId id, LnvLiveRegion politeness, const char *text, size_t len)
{
    LnvSemanticId target;
    const LnvUiNode_ *n;
    if (!lnv_uisem_has_observer_(ui) || politeness == LNV_LIVE_OFF) return;
    n = lnv_ui_get_node_(ui, id.node);
    if (n != NULL && !lnv_uisem_is_there_(ui, n)) return;
    if (text != NULL && len > LNV_UI_MAX_ANNOUNCE_BYTES) {
        len = LNV_UI_MAX_ANNOUNCE_BYTES;
        while (len > 0u && (((uint8_t)text[len]) & 0xC0u) == 0x80u) --len;
    }
    target = id.node.id != 0u ? id : lnv_semantic_id_node(ui->root);
    (void)lnv_uisem_push_live_ev_(ui, target, politeness, text, len);
}

void lnv_uisem_notify_node_destroyed_(LnvUi *ui, const LnvUiNode_ *n, LnvNode old_parent)
{
    LnvSemanticId sem_parent = {{0u}, 0u, 0u};
    LnvViewportId vp;
    LnvUiSemEv_ ev;
    if (!lnv_uisem_has_observer_(ui) || n == NULL) return;

    vp = lnv_ui_node_viewport_(ui, n->self_handle);
    if ((n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u && old_parent.id != 0u) {
        vp = lnv_ui_node_viewport_(ui, old_parent);
    }
    if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
        (lnv_uisem_is_there_(ui, n) ||
         (old_parent.id != 0u && lnv_uisem_child_had_hidden_focus_(ui, old_parent, n->self_handle)))) {
        if (old_parent.id != 0u) {
            sem_parent = lnv_uisem_nearest_nontransparent_(ui, old_parent);
        } else if ((n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            LnvNode vp_root = lnv_ui_viewport_root_(ui, vp);
            if (vp_root.id != 0u) sem_parent = lnv_semantic_id_node(vp_root);
        }
    }

    /* Disconnect any widget-owned virtual children before disconnecting owner node (10#13). */
    {
        uint32_t stack_ids[64];
        uint32_t *buf = stack_ids;
        uint32_t cap = 64u;
        bool heap_buf = false;
        uint32_t vcnt, emit_n, got, i;
        ui->callback_depth += LNV_UI_ASKING_;
        vcnt = lnv_uisem_parts_(ui, n, NULL, 0u);
        if (vcnt > 0u) {
            emit_n = vcnt;
            if (vcnt > cap) {
                size_t bytes = 0u;
                if (!lnv_mul_overflow_size((size_t)vcnt, sizeof(uint32_t), &bytes)) {
                    uint32_t *hb = (uint32_t *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(uint32_t));
                    if (hb != NULL) {
                        buf = hb;
                        cap = vcnt;
                        heap_buf = true;
                    }
                }
                if (!heap_buf) emit_n = cap;
            }
            got = lnv_uisem_parts_(ui, n, buf, emit_n);
            if (emit_n > got) emit_n = got; /* it has not written the others */
            for (i = 0u; i < emit_n; ++i) {
                memset(&ev, 0, sizeof(ev));
                ev.kind = LNV_SEM_EVENT_NODE_DESTROYED;
                ev.viewport = vp;
                ev.id = lnv_semantic_id_virtual(n->self_handle, buf[i]);
                ev.parent_id = lnv_semantic_id_node(n->self_handle);
                ev.str_offset = UINT32_MAX;
                (void)lnv_uisem_push_ev_(ui, &ev);
            }
            if (heap_buf) {
                lnv_free(ui->alloc, buf, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
            }
        }
        ui->callback_depth -= LNV_UI_ASKING_;
    }

    memset(&ev, 0, sizeof(ev));
    ev.kind = LNV_SEM_EVENT_NODE_DESTROYED;
    ev.viewport = vp;
    ev.id = lnv_semantic_id_node(n->self_handle);
    ev.parent_id = sem_parent;
    ev.str_offset = UINT32_MAX;
    (void)lnv_uisem_push_ev_(ui, &ev);

    /* `sem_parent` already bypassed any accessibleHidden=subtree ancestor when `n` was exposed or carried
     * focus (KI-2175), so push structure change there directly instead of filtering by `old_parent`. */
    if (sem_parent.node.id != 0u) lnv_uisem_push_structure_(ui, sem_parent.node);
}

void lnv_uisem_on_prop_changed_(LnvUi *ui, LnvNode node, LnvPropId prop_id, bool had_old_states,
                                uint32_t old_states)
{
    const LnvUiNode_ *n;
    LnvSemanticId sid;
    if (!lnv_uisem_has_observer_(ui) || node.id == 0u) return;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return;
    sid = lnv_semantic_id_node(node);

    if (prop_id == LNV_PROP_ACCESSIBLE_NAME || prop_id == LNV_PROP_ACCESSIBLE_DESCRIPTION ||
        prop_id == LNV_PROP_ACCESSIBLE_HEADING || prop_id == LNV_PROP_TITLE) {
        lnv_uisem_notify_name_(ui, sid);
        return;
    }
    if (prop_id == LNV_PROP_TAB_VIEW_TITLE || prop_id == LNV_PROP_TAB_VIEW_PINNED ||
        prop_id == LNV_PROP_TAB_VIEW_DIRTY) {
        const LnvUiNode_ *tv_parent = NULL;
        if (lnv_uisem_parent_is_widget_(ui, n, LNV_WIDGET_TAB_VIEW, &tv_parent)) {
            uint32_t idx = 0u;
            LnvNode ch = tv_parent->first_child;
            if (prop_id == LNV_PROP_TAB_VIEW_PINNED) {
                lnv_uisem_notify_structure_(ui, tv_parent->self_handle);
            }
            while (ch.id != 0u) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                if (cn == NULL) break;
                if (ch.id == n->self_handle.id) {
                    lnv_uisem_notify_name_(ui, lnv_semantic_id_virtual(tv_parent->self_handle, idx + 1u));
                    break;
                }
                idx++;
                ch = cn->next_sibling;
            }
        }
        if (prop_id == LNV_PROP_TAB_VIEW_TITLE) lnv_uisem_notify_name_(ui, sid);
        return;
    }
    if (prop_id == LNV_PROP_TEXT) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        uint32_t role = cls != NULL ? cls->semantic_role : LNV_ROLE_GENERIC;
        uint32_t live = LNV_LIVE_OFF;
        if (role == LNV_ROLE_TEXT_FIELD || role == LNV_ROLE_TEXT_AREA) {
            lnv_uisem_notify_value_(ui, sid);
        } else {
            lnv_uisem_notify_name_(ui, sid);
        }
        if (lnv_uisem_enum_prop_(ui, n, LNV_PROP_ACCESSIBLE_LIVE_REGION, &live) && live != LNV_LIVE_OFF) {
            /* Never announce plaintext from password fields (36#3). */
            bool is_pwd = lnv_uisem_bool_prop_(ui, n, LNV_PROP_PASSWORD, false);
            if (!is_pwd && cls != NULL && cls->resolved_cb.semantic_info != NULL) {
                LnvSemanticInfo info = lnv_semantic_info_init();
                if (lnv_ui_semantic_info(ui, sid, &info) == LNV_OK &&
                    (info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
                    is_pwd = true;
                }
            }
            if (!is_pwd) {
                n = lnv_ui_get_node_(ui, node);
                if (n != NULL) {
                    const char *txt = lnv_uisem_str_prop_(ui, n, LNV_PROP_TEXT);
                    if (txt != NULL) {
                        lnv_uisem_notify_live_(ui, sid, live, txt, strlen(txt));
                    }
                }
            }
        }
        return;
    }
    if (prop_id == LNV_PROP_VALUE || prop_id == LNV_PROP_MIN || prop_id == LNV_PROP_MAX ||
        prop_id == LNV_PROP_SELECTED_INDEX) {
        lnv_uisem_notify_value_(ui, sid);
        return;
    }
    if (lnv_uisem_is_state_prop_(prop_id) || prop_id == LNV_PROP_ACCESSIBLE_HIDDEN) {
        if (had_old_states) {
            lnv_uisem_notify_state_from_old_(ui, node, true, old_states);
            n = lnv_ui_get_node_(ui, node);
            if (n == NULL) return;
        }
        if (prop_id == LNV_PROP_VISIBILITY || prop_id == LNV_PROP_ACCESSIBLE_HIDDEN) {
            const LnvNode owner = lnv_uisem_around_(ui, n);
            if ((n->flags & LNV_UISEM_WINDOW_ROOT_) != 0u) lnv_uisem_push_structure_(ui, node); /* what is in it comes or goes */
            else if (owner.id != 0u) lnv_uisem_notify_structure_(ui, owner);
        } else if (prop_id == LNV_PROP_FOCUSABLE) {
            lnv_uisem_notify_use_(ui, node);
        }
        return;
    }
    if (prop_id == LNV_PROP_SHOW_HEADER) { /* the columns are parts */
        lnv_uisem_notify_parts_structure_(ui, node);
        return;
    }
    if (prop_id >= LNV_UI_CUSTOM_ID_FIRST) { /* of an application: it can only mean what the widget says of itself */
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
        if (pe != NULL && (pe->flags & LNV_PROP_AFFECTS_SEMANTICS) != 0u) lnv_uisem_notify_value_(ui, sid);
    }
}

static bool lnv_uisem_is_cp_boundary_(const char *utf8, uint32_t total_len, uint32_t offset)
{
    uint8_t b;
    if (offset > total_len) return false;
    if (offset == 0u || offset == total_len) return true;
    b = (uint8_t)utf8[offset];
    return (b & 0xC0u) != 0x80u;
}

static const char *lnv_uisem_pick_text_(const LnvSemanticInfo *info, uint32_t *out_len)
{
    const char *txt = "";
    if ((info->flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
        txt = info->base.value_text != NULL ? info->base.value_text : "";
    } else if (info->base.value_text != NULL) {
        txt = info->base.value_text;
    } else if (info->base.role != LNV_ROLE_TEXT_FIELD && info->base.role != LNV_ROLE_TEXT_AREA &&
               info->base.name != NULL) {
        txt = info->base.name;
    }
    *out_len = (uint32_t)strlen(txt);
    return txt;
}

/* The layout of `txt` on the screen and the window position of its origin, if the widget has one to show (LnvUiClassHooks_).
 * Not if `txt` is something else than what is drawn, for example accessibleName. */
static const LnvTextLayout *lnv_uisem_drawn_layout_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassEntry_ *cls,
                                                    const char *txt, uint32_t len, LnvRect *out_rect,
                                                    LnvUiDrawnText_ *out_drawn)
{
    const LnvTextLayout *layout;
    LnvRect b;
    memset(out_drawn, 0, sizeof(*out_drawn));
    if (cls == NULL || cls->hooks == NULL || cls->hooks->text_layout == NULL) return NULL;
    layout = cls->hooks->text_layout(ui, n, out_drawn);
    if (layout == NULL || out_drawn->len != len || memcmp(out_drawn->text, txt, len) != 0) return NULL;
    b = lnv_node_window_bounds(ui, n->self_handle);
    *out_rect = lnv_rect(b.x + n->layout_cache.inset.left, b.y + n->layout_cache.inset.top,
                         fmaxf(0.0f, b.w - (n->layout_cache.inset.left + n->layout_cache.inset.right)),
                         fmaxf(0.0f, b.h - (n->layout_cache.inset.top + n->layout_cache.inset.bottom)));
    return layout;
}

/* The rectangles of a part of the text, as far as they are inside `clip`, whose corner is the origin of the layout. */
static uint32_t lnv_uisem_drawn_rects_(const LnvUi *ui, const LnvTextLayout *layout, const LnvUiDrawnText_ *drawn, LnvRect clip,
                                       uint32_t start, uint32_t end, LnvRect *out_rects, uint32_t max_rects)
{
    LnvRect few[8];
    LnvRect *rects = few;
    uint32_t count = lnv_text_layout_selection_rects(layout, start, end, few, 8u);
    uint32_t cap = 8u, total = 0u, i;
    if (count > cap) {
        LnvRect *more = (LnvRect *)lnv_alloc_array(ui->alloc, count, sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
        if (more != NULL) {
            cap = count;
            rects = more;
            (void)lnv_text_layout_selection_rects(layout, start, end, rects, cap);
        } else {
            count = cap;
        }
    }
    if (drawn->shift_rects != NULL) drawn->shift_rects(drawn->tc, clip.w, rects, count);
    for (i = 0u; i < count; ++i) {
        float x0 = fmaxf(clip.x, clip.x + rects[i].x), x1 = fminf(clip.x + clip.w, clip.x + rects[i].x + rects[i].w);
        float y0 = fmaxf(clip.y, clip.y + rects[i].y), y1 = fminf(clip.y + clip.h, clip.y + rects[i].y + rects[i].h);
        if (!(x1 > x0 && y1 > y0)) continue;
        if (total < max_rects) out_rects[total] = lnv_rect(x0, y0, x1 - x0, y1 - y0);
        total++;
    }
    if (rects != few) lnv_free(ui->alloc, rects, (size_t)cap * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
    return total;
}

LnvResult lnv_ui_semantic_text_unit_range(const LnvUi *ui, LnvSemanticId id,
                                          uint32_t unit, uint32_t byte_offset,
                                          uint32_t *out_start_byte, uint32_t *out_end_byte)
{
    LnvSemanticInfo info;
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    const char *txt;
    uint32_t total_len = 0u;
    LnvResult r;
    if (ui == NULL || out_start_byte == NULL || out_end_byte == NULL || id.reserved != 0u || unit > 1u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;

    info = lnv_semantic_info_init();
    r = lnv_ui_semantic_info(ui, id, &info);
    if (r != LNV_OK) return r;

    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    cls = lnv_uisem_class_(ui, n);

    if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) == 0u &&
        cls != NULL && cls->resolved_cb.semantic_text_unit_range != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_text_unit_range), &self);
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        r = cls->resolved_cb.semantic_text_unit_range(&self, id.sub_id, unit, byte_offset,
                                                     out_start_byte, out_end_byte);
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
        lnv_ui_flush_deferred_destroys_(ui->self_mut);
        return r;
    }

    txt = lnv_uisem_pick_text_(&info, &total_len);
    if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
        /* Password fields must not expose UTF-8 codepoint boundaries via byte_offset probing (36#15). */
        if (byte_offset > total_len) return LNV_ERR_INVALID_ARGUMENT;
        *out_start_byte = 0u;
        *out_end_byte = total_len;
        return LNV_OK;
    }
    if (!lnv_uisem_is_cp_boundary_(txt, total_len, byte_offset)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (total_len == 0u) {
        *out_start_byte = 0u;
        *out_end_byte = 0u;
        return LNV_OK;
    }
    if (unit == 0u) {
        LnvRect at;
        LnvUiDrawnText_ drawn;
        const LnvTextLayout *layout = lnv_uisem_drawn_layout_(ui, n, cls, txt, total_len, &at, &drawn);
        LnvTextLine ln;
        uint32_t i;
        for (i = 0u; lnv_text_layout_line(layout, i, &ln); ++i) {
            LnvTextLine next;
            const bool last = !lnv_text_layout_line(layout, i + 1u, &next);
            if (byte_offset < ln.end || last) {
                *out_start_byte = (uint32_t)ln.start;
                *out_end_byte = last ? total_len : (uint32_t)ln.end; /* with what an ellipsis stands for */
                return LNV_OK;
            }
        }
    }
    {
        uint32_t pos = (byte_offset == total_len && total_len > 0u) ? (total_len - 1u) : byte_offset;
        uint32_t s = pos;
        uint32_t e = pos;
        while (s > 0u && txt[s - 1u] != '\n') --s;
        while (e < total_len && txt[e] != '\n') ++e;
        if (e < total_len && txt[e] == '\n') ++e;
        *out_start_byte = s;
        *out_end_byte = e;
    }
    return LNV_OK;
}

/* Widgets and layouts know where they have been put; with a transform or on a tilted card they are seen somewhere else. */
static void lnv_uisem_as_seen_(const LnvUi *ui, LnvNode node, LnvRect *rects, uint32_t count)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t i;
    for (i = 0u; n != NULL && i < count; ++i) rects[i] = lnv_uiev_seen_box_(ui, n, rects[i]);
}

LnvResult lnv_ui_semantic_text_rects(const LnvUi *ui, LnvSemanticId id,
                                     uint32_t start_byte, uint32_t end_byte,
                                     LnvRect *out_rects, uint32_t max_rects,
                                     uint32_t *out_total)
{
    LnvSemanticInfo info;
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    const char *txt;
    uint32_t total_len = 0u;
    LnvResult r;
    if (ui == NULL || out_total == NULL || id.reserved != 0u || start_byte > end_byte ||
        (max_rects > 0u && out_rects == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_total = 0u;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;

    info = lnv_semantic_info_init();
    r = lnv_ui_semantic_info(ui, id, &info);
    if (r != LNV_OK) return r;

    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    cls = lnv_uisem_class_(ui, n);

    if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) == 0u &&
        cls != NULL && cls->resolved_cb.semantic_text_rects != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_text_rects), &self);
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        r = cls->resolved_cb.semantic_text_rects(&self, id.sub_id, start_byte, end_byte,
                                               out_rects, max_rects, out_total);
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
        if (r == LNV_OK) lnv_uisem_as_seen_(ui, id.node, out_rects, *out_total < max_rects ? *out_total : max_rects);
        lnv_ui_flush_deferred_destroys_(ui->self_mut);
        return r;
    }

    txt = lnv_uisem_pick_text_(&info, &total_len);
    if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
        /* Password fields must not expose UTF-8 codepoint boundaries or rects when hidden (36#15). */
        if (start_byte > total_len || end_byte > total_len) return LNV_ERR_INVALID_ARGUMENT;
        if (start_byte == end_byte || (info.base.states & LNV_SEM_STATE_HIDDEN) != 0u ||
            info.bounds_dip.w <= 0.0f || info.bounds_dip.h <= 0.0f) {
            *out_total = 0u;
            return LNV_OK;
        }
        *out_total = 1u;
        if (max_rects > 0u) out_rects[0] = info.bounds_dip;
        return LNV_OK;
    }
    if (!lnv_uisem_is_cp_boundary_(txt, total_len, start_byte) ||
        !lnv_uisem_is_cp_boundary_(txt, total_len, end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (start_byte == end_byte || (info.base.states & LNV_SEM_STATE_HIDDEN) != 0u ||
        info.bounds_dip.w <= 0.0f || info.bounds_dip.h <= 0.0f) {
        *out_total = 0u;
        return LNV_OK;
    }
    {
        LnvRect at;
        LnvUiDrawnText_ drawn;
        const LnvTextLayout *layout = lnv_uisem_drawn_layout_(ui, n, cls, txt, total_len, &at, &drawn);
        if (layout != NULL) {
            *out_total = lnv_uisem_drawn_rects_(ui, layout, &drawn, at, start_byte, end_byte, out_rects, max_rects);
            lnv_uisem_as_seen_(ui, id.node, out_rects, *out_total < max_rects ? *out_total : max_rects);
            return LNV_OK;
        }
    }
    *out_total = 1u;
    if (max_rects > 0u) {
        out_rects[0] = info.bounds_dip;
    }
    return LNV_OK;
}

LnvResult lnv_ui_semantic_text_hit_test(const LnvUi *ui, LnvSemanticId id,
                                        LnvVec2 point_dip, uint32_t *out_byte_offset)
{
    LnvSemanticInfo info;
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    const char *txt;
    uint32_t total_len = 0u;
    LnvVec2 pt;                  /* where that would be without a transform */
    LnvRect put;
    LnvResult r;
    if (ui == NULL || out_byte_offset == NULL || id.reserved != 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_byte_offset = 0u;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;

    info = lnv_semantic_info_init();
    r = lnv_ui_semantic_info(ui, id, &info);
    if (r != LNV_OK) return r;

    if (!isfinite(point_dip.x) || !isfinite(point_dip.y) ||
        info.bounds_dip.w <= 0.0f || info.bounds_dip.h <= 0.0f ||
        point_dip.x < info.bounds_dip.x || point_dip.x >= info.bounds_dip.x + info.bounds_dip.w ||
        point_dip.y < info.bounds_dip.y || point_dip.y >= info.bounds_dip.y + info.bounds_dip.h) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if ((info.flags & LNV_SEM_FLAG_IS_PASSWORD) != 0u) {
        *out_byte_offset = 0u;
        return LNV_OK;
    }

    n = lnv_ui_get_node_(ui, id.node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    cls = lnv_uisem_class_(ui, n);
    put = lnv_node_window_bounds(ui, id.node);
    pt = lnv_vec2_add(lnv_uiev_window_to_local_(ui, n, point_dip), lnv_vec2(put.x, put.y));

    if (cls != NULL && cls->resolved_cb.semantic_text_hit_test != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(semantic_text_hit_test), &self);
        ui->self_mut->callback_depth += LNV_UI_ASKING_;
        r = cls->resolved_cb.semantic_text_hit_test(&self, id.sub_id, pt, out_byte_offset);
        ui->self_mut->callback_depth -= LNV_UI_ASKING_;
        lnv_ui_flush_deferred_destroys_(ui->self_mut);
        return r;
    }

    txt = lnv_uisem_pick_text_(&info, &total_len);
    if (total_len == 0u) {
        *out_byte_offset = 0u;
        return LNV_OK;
    }
    {
        LnvRect at;
        LnvUiDrawnText_ drawn;
        const LnvTextLayout *layout = lnv_uisem_drawn_layout_(ui, n, cls, txt, total_len, &at, &drawn);
        if (layout != NULL) {
            LnvTextPosition pos;
            LnvRect line = lnv_rect(0.0f, pt.y - at.y, 0.0f, 0.0f); /* x: how far the line there has been moved */
            if (drawn.shift_rects != NULL) drawn.shift_rects(drawn.tc, at.w, &line, 1u);
            memset(&pos, 0, sizeof(pos));
            (void)lnv_text_layout_hit_test(layout, lnv_vec2(pt.x - at.x - line.x, line.y), &pos);
            *out_byte_offset = pos.offset < total_len ? (uint32_t)pos.offset : total_len;
            return LNV_OK;
        }
    }
    {
        float t = (point_dip.x - info.bounds_dip.x) / info.bounds_dip.w;
        uint32_t off;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        off = (uint32_t)(t * (float)total_len + 0.5f);
        if (off > total_len) off = total_len;
        while (off > 0u && off < total_len && ((uint8_t)txt[off] & 0xC0u) == 0x80u) {
            --off;
        }
        *out_byte_offset = off;
    }
    return LNV_OK;
}
