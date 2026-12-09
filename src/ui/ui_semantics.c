/*
 * Lunivect UI - Derived semantics tree & semantic actions (T2-UI-01 PR 5/5, RFC-0011 §11).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <math.h>
#include <string.h>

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

LnvResult lnv_ui_semantics(const LnvUi *ui, LnvNode node, LnvSemantics *out)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    const char *explicit_name;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && out != NULL);
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    memset(out, 0, sizeof(*out));
    out->role = cls != NULL ? cls->semantic_role : LNV_ROLE_GENERIC;
    /* Direct realized children of a ListView expose LNV_ROLE_LIST_ITEM (RFC-0014 §3.3). */
    if (n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        const LnvUiClassEntry_ *lv_cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_LIST_VIEW);
        if (pn != NULL && lv_cls != NULL && lnv_uireg_class_is_a_(ui, pn->class_slot, lv_cls->slot)) {
            out->role = LNV_ROLE_LIST_ITEM;
        }
    }
    out->value = NAN;
    out->min_value = NAN;
    out->max_value = NAN;

    /* Default accessible name / description derivation (RFC-0011 §11). */
    explicit_name = lnv_uisem_str_prop_(ui, n, LNV_PROP_ACCESSIBLE_NAME);
    if (explicit_name != NULL) {
        out->name = explicit_name;
    } else if (out->role == LNV_ROLE_WINDOW || out->role == LNV_ROLE_DIALOG) {
        out->name = lnv_uisem_str_prop_(ui, n, LNV_PROP_TITLE);
    } else if (out->role != LNV_ROLE_TEXT_FIELD) {
        out->name = lnv_uisem_str_prop_(ui, n, LNV_PROP_TEXT);
    }
    out->description = lnv_uisem_str_prop_(ui, n, LNV_PROP_ACCESSIBLE_DESCRIPTION);

    /* Default value derivation. */
    if (out->role == LNV_ROLE_TEXT_FIELD) {
        out->value_text = lnv_uisem_str_prop_(ui, n, LNV_PROP_TEXT);
    } else {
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
    if (out->role == LNV_ROLE_BUTTON || out->role == LNV_ROLE_CHECKBOX || out->role == LNV_ROLE_RADIO ||
        out->role == LNV_ROLE_SWITCH || out->role == LNV_ROLE_LINK || out->role == LNV_ROLE_MENU_ITEM) {
        out->actions |= LNV_SEM_ACTION_CLICK;
    } else if (out->role == LNV_ROLE_SLIDER) {
        out->actions |= LNV_SEM_ACTION_SET_VALUE | LNV_SEM_ACTION_INCREMENT | LNV_SEM_ACTION_DECREMENT;
    } else if (out->role == LNV_ROLE_TEXT_FIELD) {
        out->actions |= LNV_SEM_ACTION_SET_VALUE;
    } else if (out->role == LNV_ROLE_TAB_LIST && n->child_count > 0u) {
        out->actions |= LNV_SEM_ACTION_SET_VALUE;
    }
    if ((out->states & LNV_SEM_STATE_FOCUSABLE) != 0u) out->actions |= LNV_SEM_ACTION_FOCUS;
    if (n->layout.has_arranged) out->actions |= LNV_SEM_ACTION_SCROLL_INTO_VIEW;

    /* Widget class callback may override or augment any semantic field. */
    if (cls != NULL && cls->resolved_cb.semantics != NULL) {
        LnvWidgetSelf self;
        self.ui = ui->self_mut;
        self.node = node;
        self.state = n->widget_state;
        cls->resolved_cb.semantics(&self, out);
        /* Explicit `accessibleName` always overrides widget-derived name (RFC-0011 §11). */
        if (explicit_name != NULL) out->name = explicit_name;
    }
    return LNV_OK;
}

static bool lnv_uisem_is_transparent_(const LnvUi *ui, LnvNode h)
{
    LnvSemantics sem;
    if (lnv_ui_semantics(ui, h, &sem) != LNV_OK) return true;
    return sem.role == LNV_ROLE_GENERIC && (sem.name == NULL || sem.name[0] == '\0') &&
           (sem.description == NULL || sem.description[0] == '\0');
}

static void lnv_uisem_collect_children_rec_(const LnvUi *ui, const LnvUiNode_ *parent, LnvNode *out, uint32_t max,
                                            uint32_t *total)
{
    LnvNode ch = parent->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility == 0u && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
            if (lnv_uisem_is_transparent_(ui, ch)) {
                lnv_uisem_collect_children_rec_(ui, cn, out, max, total);
            } else {
                if (out != NULL && *total < max) out[*total] = ch;
                (*total)++;
            }
        }
        ch = cn->next_sibling;
    }
}

uint32_t lnv_ui_semantic_children(const LnvUi *ui, LnvNode node, LnvNode *out, uint32_t max)
{
    const LnvUiNode_ *n;
    uint32_t total = 0u;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return 0u;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return 0u;

    lnv_uisem_collect_children_rec_(ui, n, out, max, &total);

    /* Include open popups under Root in the semantic tree. */
    if ((n->flags & LNV_UI_NODE_FLAG_ROOT) != 0u) {
        size_t i;
        for (i = 0u; i < ui->popups.count; ++i) {
            LnvNode ph = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content;
            const LnvUiNode_ *pn = lnv_ui_get_node_(ui, ph);
            if (pn == NULL || pn->layout_cache.visibility != 0u ||
                (pn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
                continue;
            }
            if (lnv_uisem_is_transparent_(ui, ph)) {
                lnv_uisem_collect_children_rec_(ui, pn, out, max, &total);
            } else {
                if (out != NULL && total < max) out[total] = ph;
                total++;
            }
        }
    }
    return total;
}

LnvResult lnv_ui_semantic_action(LnvUi *ui, LnvNode node, uint32_t action, const LnvValue *arg)
{
    LnvUiNode_ *n;
    LnvSemantics sem;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_semantic_action");
    if (r != LNV_OK) return r;
    if (action == 0u || (action & (action - 1u)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_semantic_action: expected a single action bit");
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    r = lnv_ui_semantics(ui, node, &sem);
    if (r != LNV_OK) return r;
    if ((sem.states & (LNV_SEM_STATE_DISABLED | LNV_SEM_STATE_HIDDEN)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_semantic_action: node is disabled or hidden");
    }
    if ((sem.actions & action) == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_UNSUPPORTED, "lnv_ui_semantic_action: action 0x%x is not supported on node",
                            (unsigned)action);
    }

    if (action == LNV_SEM_ACTION_FOCUS) {
        return lnv_node_focus(ui, node, LNV_FOCUS_PROGRAM);
    }
    if (action == LNV_SEM_ACTION_SCROLL_INTO_VIEW) {
        return lnv_node_scroll_into_view(ui, node, false);
    }
    if (action == LNV_SEM_ACTION_CLICK) {
        LnvClickEventArgs ca;
        ca.button = LNV_BUTTON_LEFT;
        ca.clicks = 1u;
        ca.mods = 0u;
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE, &ca);
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_SET_VALUE) {
        const LnvUiPropEntry_ *pe;
        LnvValue old_v, new_v;
        LnvValueChangedEventArgs va;
        if (arg == NULL) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_semantic_action(SET_VALUE): arg is NULL");
        }
        if (sem.role == LNV_ROLE_TAB_LIST) {
            return lnv_w_tab_view_set_semantic_value_(ui, node, arg);
        }
        pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_VALUE);
        if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
            pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_TEXT);
        }
        if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
            return LNV_ERR_UNSUPPORTED;
        }
        (void)lnv_uiprop_eval_(ui, n, pe, &old_v);
        r = lnv_node_set(ui, node, pe->id, arg);
        if (r != LNV_OK) return r;
        n = lnv_ui_get_node_(ui, node);
        if (n != NULL) {
            (void)lnv_uiprop_eval_(ui, n, pe, &new_v);
            va.property = pe->id;
            va.old_value = old_v;
            va.new_value = new_v;
            (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE, &va);
        }
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_INCREMENT || action == LNV_SEM_ACTION_DECREMENT) {
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_VALUE);
        float cur = 0.0f, step = 1.0f, lo = -INFINITY, hi = INFINITY, next;
        LnvValue old_v, nv;
        LnvValueChangedEventArgs va;
        if (pe == NULL || pe->type != LNV_VALUE_FLOAT || !lnv_uiprop_is_applicable_(ui, n, pe)) {
            return LNV_ERR_UNSUPPORTED;
        }
        (void)lnv_uiprop_eval_(ui, n, pe, &old_v);
        cur = old_v.u.f;
        (void)lnv_uisem_float_prop_(ui, n, LNV_PROP_STEP, &step);
        if (!(step > 0.0f)) step = 1.0f;
        (void)lnv_uisem_float_prop_(ui, n, LNV_PROP_MIN, &lo);
        (void)lnv_uisem_float_prop_(ui, n, LNV_PROP_MAX, &hi);
        next = (action == LNV_SEM_ACTION_INCREMENT) ? (cur + step) : (cur - step);
        if (isfinite(lo) && next < lo) next = lo;
        if (isfinite(hi) && next > hi) next = hi;
        memset(&nv, 0, sizeof(nv));
        nv.type = LNV_VALUE_FLOAT;
        nv.u.f = next;
        r = lnv_node_set(ui, node, LNV_PROP_VALUE, &nv);
        if (r != LNV_OK) return r;
        va.property = LNV_PROP_VALUE;
        va.old_value = old_v;
        va.new_value = nv;
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE, &va);
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}
