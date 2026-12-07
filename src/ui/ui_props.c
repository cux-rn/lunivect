/*
 * Lunivect UI - 8-layer typed property system, inheritance, and shorthands (T2-UI-01, RFC-0011 §4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <string.h>

static uint32_t lnv_uiprop_dirty_from_flags_(LnvPropFlags flags)
{
    uint32_t d = 0u;
    if (flags & LNV_PROP_AFFECTS_MEASURE) d |= LNV_UI_DIRTY_MEASURE;
    if (flags & LNV_PROP_AFFECTS_ARRANGE) d |= LNV_UI_DIRTY_ARRANGE;
    if (flags & LNV_PROP_AFFECTS_RENDER) d |= LNV_UI_DIRTY_RENDER;
    if (flags & LNV_PROP_AFFECTS_SEMANTICS) d |= LNV_UI_DIRTY_SEMANTICS;
    if (flags & LNV_PROP_INHERITS) d |= LNV_UI_DIRTY_INHERIT;
    return d;
}

static LnvUiPropSlot_ *lnv_uiprop_find_slot_(const LnvUiNode_ *n, LnvPropId prop_id)
{
    uint32_t lo = 0u, hi = n->prop_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        LnvPropId mid_id = n->props[mid].prop_id;
        if (mid_id == prop_id) return &n->props[mid];
        if (mid_id < prop_id) lo = mid + 1u;
        else hi = mid;
    }
    return NULL;
}

static LnvUiPropSlot_ *lnv_uiprop_get_or_create_slot_(LnvUi *ui, LnvUiNode_ *n, LnvPropId prop_id)
{
    uint32_t lo = 0u, hi = n->prop_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        LnvPropId mid_id = n->props[mid].prop_id;
        if (mid_id == prop_id) return &n->props[mid];
        if (mid_id < prop_id) lo = mid + 1u;
        else hi = mid;
    }
    if (n->prop_count >= n->prop_cap) {
        uint32_t new_cap = n->prop_cap == 0u ? 8u : n->prop_cap * 2u;
        size_t old_bytes = (size_t)n->prop_cap * sizeof(LnvUiPropSlot_);
        size_t new_bytes;
        LnvUiPropSlot_ *np;
        if (lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvUiPropSlot_), &new_bytes)) return NULL;
        np = (LnvUiPropSlot_ *)lnv_realloc(ui->alloc, n->props, old_bytes, new_bytes, LNV_ALIGNOF(LnvUiPropSlot_));
        if (np == NULL) return NULL;
        n->props = np;
        n->prop_cap = new_cap;
    }
    if (lo < n->prop_count) {
        memmove(&n->props[lo + 1u], &n->props[lo], (size_t)(n->prop_count - lo) * sizeof(LnvUiPropSlot_));
    }
    memset(&n->props[lo], 0, sizeof(LnvUiPropSlot_));
    n->props[lo].prop_id = prop_id;
    n->prop_count++;
    return &n->props[lo];
}

static LnvValueSource lnv_uiprop_resolve_source_ex_(const LnvUiPropSlot_ *slot, bool include_anim)
{
    if (slot == NULL || slot->present_mask == 0u) return LNV_SOURCE_DEFAULT;
    if (include_anim && (slot->present_mask & LNV_UI_LAYER_HAS_ANIMATION)) return LNV_SOURCE_ANIMATION;
    if ((slot->present_mask & LNV_UI_LAYER_HAS_LOCAL) && (slot->present_mask & LNV_UI_LAYER_HAS_BINDING)) {
        return slot->binding_seq > slot->local_seq ? LNV_SOURCE_BINDING : LNV_SOURCE_LOCAL;
    }
    if (slot->present_mask & LNV_UI_LAYER_HAS_LOCAL) return LNV_SOURCE_LOCAL;
    if (slot->present_mask & LNV_UI_LAYER_HAS_BINDING) return LNV_SOURCE_BINDING;
    if (slot->present_mask & LNV_UI_LAYER_HAS_STYLE_STATE) return LNV_SOURCE_STYLE_STATE;
    if (slot->present_mask & LNV_UI_LAYER_HAS_STYLE_CLASS) return LNV_SOURCE_STYLE_CLASS;
    if (slot->present_mask & LNV_UI_LAYER_HAS_STYLE_TYPE) return LNV_SOURCE_STYLE_TYPE;
    if (slot->present_mask & LNV_UI_LAYER_HAS_INHERITED) return LNV_SOURCE_INHERITED;
    return LNV_SOURCE_DEFAULT;
}

static LnvValueSource lnv_uiprop_resolve_source_(const LnvUiPropSlot_ *slot)
{
    return lnv_uiprop_resolve_source_ex_(slot, true);
}

static const LnvUiStoredVal_ *lnv_uiprop_slot_val_for_source_(const LnvUiPropSlot_ *slot, LnvValueSource src)
{
    switch (src) {
    case LNV_SOURCE_ANIMATION: return &slot->anim_val;
    case LNV_SOURCE_LOCAL: return &slot->local_val;
    case LNV_SOURCE_BINDING: return &slot->binding_val;
    case LNV_SOURCE_STYLE_STATE: return &slot->style_state_val;
    case LNV_SOURCE_STYLE_CLASS: return &slot->style_class_val;
    case LNV_SOURCE_STYLE_TYPE: return &slot->style_type_val;
    case LNV_SOURCE_INHERITED: return &slot->inherited_val;
    default: return NULL;
    }
}

static LnvUiStoredVal_ *lnv_uiprop_mut_layer_(LnvUiPropSlot_ *slot, LnvValueSource layer, uint32_t *out_bit)
{
    switch (layer) {
    case LNV_SOURCE_INHERITED: *out_bit = LNV_UI_LAYER_HAS_INHERITED; return &slot->inherited_val;
    case LNV_SOURCE_STYLE_TYPE: *out_bit = LNV_UI_LAYER_HAS_STYLE_TYPE; return &slot->style_type_val;
    case LNV_SOURCE_STYLE_CLASS: *out_bit = LNV_UI_LAYER_HAS_STYLE_CLASS; return &slot->style_class_val;
    case LNV_SOURCE_STYLE_STATE: *out_bit = LNV_UI_LAYER_HAS_STYLE_STATE; return &slot->style_state_val;
    case LNV_SOURCE_LOCAL: *out_bit = LNV_UI_LAYER_HAS_LOCAL; return &slot->local_val;
    case LNV_SOURCE_BINDING: *out_bit = LNV_UI_LAYER_HAS_BINDING; return &slot->binding_val;
    case LNV_SOURCE_ANIMATION: *out_bit = LNV_UI_LAYER_HAS_ANIMATION; return &slot->anim_val;
    default: *out_bit = 0u; return NULL;
    }
}

bool lnv_uiprop_is_applicable_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop)
{
    if (lnv_uireg_class_has_prop_(ui, n->class_slot, prop->id)) return true;
    if ((prop->flags & LNV_PROP_INHERITS) != 0u) return true;
    if ((prop->flags & LNV_PROP_ATTACHED) != 0u && n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL && lnv_uireg_class_has_attached_(ui, pn->class_slot, prop->id)) return true;
    }
    return false;
}

static void lnv_uiprop_get_effective_ex_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop,
                                         bool include_anim, LnvValue *out_value, LnvValueSource *out_source)
{
    const LnvUiPropSlot_ *slot = lnv_uiprop_find_slot_(n, prop->id);
    LnvValueSource src = lnv_uiprop_resolve_source_ex_(slot, include_anim);
    if (out_source != NULL) *out_source = src;
    if (src != LNV_SOURCE_DEFAULT) {
        const LnvUiStoredVal_ *sv = lnv_uiprop_slot_val_for_source_(slot, src);
        lnv_uival_materialize_(ui, sv, out_value);
        return;
    }
    lnv_uival_materialize_(ui, &prop->default_val, out_value);
    if (prop->id == LNV_PROP_FOCUSABLE && out_value->type == LNV_VALUE_BOOL) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        if (cls != NULL) out_value->u.b = cls->focusable;
    }
}

static void lnv_uiprop_get_effective_val_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop,
                                          LnvValue *out_value, LnvValueSource *out_source)
{
    lnv_uiprop_get_effective_ex_(ui, n, prop, true, out_value, out_source);
}

LnvValueSource lnv_uiprop_eval_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValue *out_value)
{
    LnvValueSource src = LNV_SOURCE_DEFAULT;
    lnv_uiprop_get_effective_ex_(ui, n, prop, true, out_value, &src);
    return src;
}

LnvValueSource lnv_uiprop_eval_base_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop,
                                     LnvValue *out_value)
{
    LnvValueSource src = LNV_SOURCE_DEFAULT;
    lnv_uiprop_get_effective_ex_(ui, n, prop, false, out_value, &src);
    return src;
}

void lnv_uiprop_node_destroy_(LnvUi *ui, LnvUiNode_ *n)
{
    uint32_t i;
    if (n->props == NULL) return;
    for (i = 0u; i < n->prop_count; ++i) {
        LnvUiPropSlot_ *s = &n->props[i];
        lnv_uival_free_(ui, &s->inherited_val);
        lnv_uival_free_(ui, &s->style_type_val);
        lnv_uival_free_(ui, &s->style_class_val);
        lnv_uival_free_(ui, &s->style_state_val);
        lnv_uival_free_(ui, &s->local_val);
        lnv_uival_free_(ui, &s->binding_val);
        lnv_uival_free_(ui, &s->anim_val);
    }
    lnv_free(ui->alloc, n->props, (size_t)n->prop_cap * sizeof(LnvUiPropSlot_), LNV_ALIGNOF(LnvUiPropSlot_));
    n->props = NULL;
    n->prop_count = 0u;
    n->prop_cap = 0u;
}

static void lnv_uiprop_notify_widget_(LnvUi *ui, LnvUiNode_ *n, LnvPropId prop_id)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls != NULL && cls->resolved_cb.property_changed != NULL) {
        LnvWidgetSelf self;
        self.ui = ui;
        self.node = n->self_handle;
        self.state = n->widget_state;
        ui->callback_depth++;
        cls->resolved_cb.property_changed(&self, prop_id);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
    }
}

void lnv_uiprop_notify_change_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop)
{
    uint32_t d = lnv_uiprop_dirty_from_flags_(prop->flags);
    if (prop->id == LNV_PROP_ENABLED) d |= LNV_UI_DIRTY_STYLE;
    lnv_ui_mark_node_dirty_(ui, n, d);
    lnv_uiprop_notify_widget_(ui, n, prop->id);
}

LnvResult lnv_uiprop_set_layer_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValueSource layer,
                                const LnvValue *val, bool notify_widget)
{
    LnvUiPropSlot_ *slot;
    uint32_t bit = 0u;
    LnvUiStoredVal_ *target;
    LnvUiStoredVal_ incoming;
    LnvResult r;
    bool had_layer, same_layer_val;

    r = lnv_uival_validate_(prop, val);
    if (r != LNV_OK) return r;

    slot = lnv_uiprop_get_or_create_slot_(ui, n, prop->id);
    if (slot == NULL) return LNV_ERR_OUT_OF_MEMORY;

    target = lnv_uiprop_mut_layer_(slot, layer, &bit);
    if (target == NULL || bit == 0u) return LNV_ERR_INVALID_ARGUMENT;

    memset(&incoming, 0, sizeof(incoming));
    r = lnv_uival_copy_in_(ui, val, &incoming);
    if (r != LNV_OK) return r;

    had_layer = (slot->present_mask & bit) != 0u;
    same_layer_val = had_layer && lnv_uival_equals_(target, &incoming);
    if (same_layer_val && !(layer == LNV_SOURCE_LOCAL && slot->effective_source == LNV_SOURCE_BINDING) &&
        !(layer == LNV_SOURCE_BINDING && slot->effective_source == LNV_SOURCE_LOCAL)) {
        lnv_uival_free_(ui, &incoming);
        return LNV_OK;
    }

    lnv_uival_free_(ui, target);
    *target = incoming;
    slot->present_mask |= bit;
    if (layer == LNV_SOURCE_LOCAL) slot->local_seq = ++ui->write_seq;
    else if (layer == LNV_SOURCE_BINDING) slot->binding_seq = ++ui->write_seq;
    slot->effective_source = lnv_uiprop_resolve_source_(slot);

    {
        uint32_t d = lnv_uiprop_dirty_from_flags_(prop->flags);
        if (prop->id == LNV_PROP_ENABLED) d |= LNV_UI_DIRTY_STYLE;
        lnv_ui_mark_node_dirty_(ui, n, d);
    }
    if (notify_widget) lnv_uiprop_notify_widget_(ui, n, prop->id);
    return LNV_OK;
}

void lnv_uiprop_clear_layer_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValueSource layer,
                             bool notify_widget)
{
    LnvUiPropSlot_ *slot = lnv_uiprop_find_slot_(n, prop->id);
    uint32_t bit = 0u;
    LnvUiStoredVal_ *target;
    uint32_t d;
    if (slot == NULL) return;
    target = lnv_uiprop_mut_layer_(slot, layer, &bit);
    if (target == NULL || (slot->present_mask & bit) == 0u) return;
    lnv_uival_free_(ui, target);
    slot->present_mask &= ~bit;
    slot->effective_source = lnv_uiprop_resolve_source_(slot);
    d = lnv_uiprop_dirty_from_flags_(prop->flags);
    if (prop->id == LNV_PROP_ENABLED) d |= LNV_UI_DIRTY_STYLE;
    lnv_ui_mark_node_dirty_(ui, n, d);
    if (notify_widget) lnv_uiprop_notify_widget_(ui, n, prop->id);
}

LnvResult lnv_uiprop_reconcile_node_inherited_(LnvUi *ui, LnvUiNode_ *parent, LnvUiNode_ *child)
{
    size_t i;
    if (parent != NULL) {
        for (i = 0u; i < ui->props.count; ++i) {
            const LnvUiPropEntry_ *p = LNV_VEC_AT(&ui->props, LnvUiPropEntry_, i);
            const LnvUiPropSlot_ *pslot;
            LnvValueSource psrc;
            if ((p->flags & LNV_PROP_INHERITS) == 0u) continue;
            pslot = lnv_uiprop_find_slot_(parent, p->id);
            psrc = lnv_uiprop_resolve_source_(pslot);
            if (psrc != LNV_SOURCE_DEFAULT) {
                LnvValue pv;
                LnvResult r;
                lnv_uival_materialize_(ui, lnv_uiprop_slot_val_for_source_(pslot, psrc), &pv);
                r = lnv_uiprop_set_layer_(ui, child, p, LNV_SOURCE_INHERITED, &pv, false);
                if (r != LNV_OK) return r;
            } else {
                lnv_uiprop_clear_layer_(ui, child, p, LNV_SOURCE_INHERITED, false);
            }
        }
    }
    child->dirty &= ~LNV_UI_DIRTY_INHERIT;
    return LNV_OK;
}

static LnvResult lnv_uiprop_reconcile_rec_(LnvUi *ui, LnvUiNode_ *n, const LnvUiNode_ *parent)
{
    size_t i;
    LnvNode child;
    if (parent != NULL) {
        for (i = 0u; i < ui->props.count; ++i) {
            const LnvUiPropEntry_ *p = LNV_VEC_AT(&ui->props, LnvUiPropEntry_, i);
            const LnvUiPropSlot_ *pslot;
            LnvValueSource psrc;
            if ((p->flags & LNV_PROP_INHERITS) == 0u) continue;
            pslot = lnv_uiprop_find_slot_(parent, p->id);
            psrc = lnv_uiprop_resolve_source_(pslot);
            if (psrc != LNV_SOURCE_DEFAULT) {
                LnvValue pv;
                LnvResult r;
                lnv_uival_materialize_(ui, lnv_uiprop_slot_val_for_source_(pslot, psrc), &pv);
                r = lnv_uiprop_set_layer_(ui, n, p, LNV_SOURCE_INHERITED, &pv, false);
                if (r != LNV_OK) return r;
            } else {
                lnv_uiprop_clear_layer_(ui, n, p, LNV_SOURCE_INHERITED, false);
            }
        }
    }
    n->dirty &= ~LNV_UI_DIRTY_INHERIT;
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        LnvResult r;
        if (cn == NULL) break;
        r = lnv_uiprop_reconcile_rec_(ui, cn, n);
        if (r != LNV_OK) return r;
        child = cn->next_sibling;
    }
    return LNV_OK;
}

LnvResult lnv_uiprop_reconcile_inherited_(LnvUi *ui)
{
    LnvUiNode_ *root = lnv_ui_get_node_(ui, ui->root);
    if (root == NULL) return LNV_OK;
    return lnv_uiprop_reconcile_rec_(ui, root, NULL);
}

/* ==== Public Property APIs (RFC-0011 §4.3) =================================================== */

LnvResult lnv_node_set(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *value)
{
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && value != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_set");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_set: property %u not applicable to node", (unsigned)prop);
    }
    return lnv_uiprop_set_layer_(ui, n, pe, LNV_SOURCE_LOCAL, value, true);
}

LnvResult lnv_node_clear(LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_clear");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_clear: unknown property %u", (unsigned)prop);
    }
    lnv_uiprop_clear_layer_(ui, n, pe, LNV_SOURCE_BINDING, false);
    lnv_uiprop_clear_layer_(ui, n, pe, LNV_SOURCE_LOCAL, true);
    return LNV_OK;
}

LnvResult lnv_node_get(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out_value)
{
    const LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_value != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_get");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_get: property %u not applicable to node", (unsigned)prop);
    }
    lnv_uiprop_get_effective_val_(ui, n, pe, out_value, NULL);
    return LNV_OK;
}

LnvValueSource lnv_node_value_source(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    const LnvUiNode_ *n;
    const LnvUiPropSlot_ *slot;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return LNV_SOURCE_DEFAULT;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_SOURCE_DEFAULT;
    slot = lnv_uiprop_find_slot_(n, prop);
    return lnv_uiprop_resolve_source_(slot);
}

/* ==== Typed Shorthands ======================================================================= */

LnvResult lnv_node_set_bool(LnvUi *ui, LnvNode node, LnvPropId prop, bool v)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_BOOL;
    val.u.b = v;
    return lnv_node_set(ui, node, prop, &val);
}

LnvResult lnv_node_set_int(LnvUi *ui, LnvNode node, LnvPropId prop, int32_t v)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_INT32;
    val.u.i = v;
    return lnv_node_set(ui, node, prop, &val);
}

LnvResult lnv_node_set_float(LnvUi *ui, LnvNode node, LnvPropId prop, float v)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_FLOAT;
    val.u.f = v;
    return lnv_node_set(ui, node, prop, &val);
}

LnvResult lnv_node_set_length(LnvUi *ui, LnvNode node, LnvPropId prop, LnvLength v)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_LENGTH;
    val.u.length = v;
    return lnv_node_set(ui, node, prop, &val);
}

LnvResult lnv_node_set_color(LnvUi *ui, LnvNode node, LnvPropId prop, LnvColor8 v)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_COLOR;
    val.u.color = v;
    return lnv_node_set(ui, node, prop, &val);
}

LnvResult lnv_node_set_string_n(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8, size_t len)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_STRING;
    val.u.str.ptr = utf8;
    val.u.str.len = len;
    return lnv_node_set(ui, node, prop, &val);
}

LnvResult lnv_node_set_string(LnvUi *ui, LnvNode node, LnvPropId prop, const char *utf8)
{
    if (utf8 == NULL) return lnv_node_set_string_n(ui, node, prop, "", 0u);
    return lnv_node_set_string_n(ui, node, prop, utf8, strlen(utf8));
}

LnvResult lnv_node_set_enum(LnvUi *ui, LnvNode node, LnvPropId prop, uint32_t v)
{
    LnvValue val;
    memset(&val, 0, sizeof(val));
    val.type = LNV_VALUE_ENUM;
    val.u.bits = v;
    return lnv_node_set(ui, node, prop, &val);
}

bool lnv_node_get_bool(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue v;
    if (lnv_node_get(ui, node, prop, &v) != LNV_OK || v.type != LNV_VALUE_BOOL) return false;
    return v.u.b;
}

int32_t lnv_node_get_int(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue v;
    if (lnv_node_get(ui, node, prop, &v) != LNV_OK || v.type != LNV_VALUE_INT32) return 0;
    return v.u.i;
}

float lnv_node_get_float(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue v;
    if (lnv_node_get(ui, node, prop, &v) != LNV_OK || v.type != LNV_VALUE_FLOAT) return 0.0f;
    return v.u.f;
}

const char *lnv_node_get_string(const LnvUi *ui, LnvNode node, LnvPropId prop, size_t *out_len)
{
    LnvValue v;
    if (out_len != NULL) *out_len = 0u;
    if (lnv_node_get(ui, node, prop, &v) != LNV_OK || v.type != LNV_VALUE_STRING) return NULL;
    if (out_len != NULL) *out_len = v.u.str.len;
    return v.u.str.ptr;
}
