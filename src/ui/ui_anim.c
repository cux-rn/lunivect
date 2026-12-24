/*
 * Lunivect UI - property animation layer bridging LnvUi to LnvAnimDriver (T2-UI-01, RFC-0011 §4.4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <limits.h>
#include <string.h>

static bool lnv_uianim_type_matches_(LnvValueType prop_type, LnvAnimValueType anim_type)
{
    switch (prop_type) {
    case LNV_VALUE_FLOAT:
    case LNV_VALUE_LENGTH:
        return anim_type == LNV_ANIM_VALUE_FLOAT;
    case LNV_VALUE_COLOR:
    case LNV_VALUE_BRUSH:
        return anim_type == LNV_ANIM_VALUE_COLOR;
    case LNV_VALUE_THICKNESS:
    case LNV_VALUE_CORNER_RADII:
        return anim_type == LNV_ANIM_VALUE_VEC4;
    case LNV_VALUE_SIZE:
    case LNV_VALUE_POINT:
        return anim_type == LNV_ANIM_VALUE_VEC2;
    case LNV_VALUE_TRANSFORM:
        return anim_type == LNV_ANIM_VALUE_TRANSFORM_2D;
    default:
        return false;
    }
}

static LnvUiAnimSlot_ *lnv_uianim_find_slot_by_anim_(LnvUi *ui, LnvAnim anim)
{
    size_t i;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if (s->active && s->anim.id == anim.id) return s;
    }
    return NULL;
}

static LnvUiAnimSlot_ *lnv_uianim_alloc_slot_(LnvUi *ui, uint32_t *out_idx)
{
    size_t i;
    LnvUiAnimSlot_ blank;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if (!s->active && !s->holding) {
            memset(s, 0, sizeof(*s));
            s->next_node_slot = LNV_UI_ANIM_SLOT_NONE;
            *out_idx = (uint32_t)i;
            return s;
        }
    }
    memset(&blank, 0, sizeof(blank));
    blank.next_node_slot = LNV_UI_ANIM_SLOT_NONE;
    if (lnv_vec_push(&ui->anim_slots, &blank) != LNV_OK) return NULL;
    *out_idx = (uint32_t)(ui->anim_slots.count - 1u);
    return LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, ui->anim_slots.count - 1u);
}

static uint32_t lnv_uianim_slot_index_(const LnvUi *ui, const LnvUiAnimSlot_ *slot)
{
    const LnvUiAnimSlot_ *base = (const LnvUiAnimSlot_ *)ui->anim_slots.data;
    return (uint32_t)(slot - base);
}

static void lnv_uianim_link_slot_(LnvUi *ui, LnvUiNode_ *n, uint32_t slot_idx)
{
    LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, slot_idx);
    s->next_node_slot = n->first_anim_slot;
    n->first_anim_slot = slot_idx;
}

static void lnv_uianim_unlink_slot_(LnvUi *ui, LnvUiNode_ *n, uint32_t slot_idx)
{
    LnvUiAnimSlot_ *target = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, slot_idx);
    if (n != NULL) {
        uint32_t *link = &n->first_anim_slot;
        uint32_t guard = 0u;
        while (*link != LNV_UI_ANIM_SLOT_NONE && guard++ <= (uint32_t)ui->anim_slots.count) {
            if (*link == slot_idx) {
                *link = target->next_node_slot;
                break;
            }
            link = &LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, *link)->next_node_slot;
        }
    }
    target->next_node_slot = LNV_UI_ANIM_SLOT_NONE;
}

static void lnv_uianim_release_slot_val_(LnvUi *ui, LnvUiAnimSlot_ *slot)
{
    if (slot->has_val || slot->lists != NULL) {
        lnv_uival_free_(ui, &slot->current_val);
        slot->has_val = false;
    }
    lnv_uifx_anim_free_(ui, slot->lists);
    slot->lists = NULL;
}

/* What the slot shows at the driver's value `av`: for lists how far they are, else a value of the property. */
static LnvValue lnv_uianim_value_at_(const LnvUiAnimSlot_ *slot, const LnvUiPropEntry_ *pe, const LnvAnimValue *av)
{
    LnvValue val;
    if (slot->lists != NULL) return lnv_value_float(av->v.f32);
    lnv_uival_from_anim_(slot->prop_type, slot->length_unit, av, &val);
    /* Clamp numeric animated values (e.g. overshooting springs/beziers) into [min, max] if bounded. */
    if (val.type == LNV_VALUE_FLOAT) {
        if (val.u.f < pe->min_value) val.u.f = pe->min_value;
        if (val.u.f > pe->max_value) val.u.f = pe->max_value;
    }
    return val;
}

const LnvUiStoredVal_ *lnv_uianim_find_val_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t idx;
    if (n == NULL) return NULL;
    idx = n->first_anim_slot;
    while (idx != LNV_UI_ANIM_SLOT_NONE && idx < ui->anim_slots.count) {
        const LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        if ((s->active || s->holding) && s->has_val && s->prop_id == prop_id) {
            return &s->current_val;
        }
        idx = s->next_node_slot;
    }
    return NULL;
}

/* `val` as lnv_uianim_value_at_ gives it. Returns whether the value was stored. With `notify`, property_changed runs
 * last: `slot` may be invalid after it. */
static bool lnv_uianim_store_val_(LnvUi *ui, LnvUiAnimSlot_ *slot, LnvUiNode_ *n, const LnvUiPropEntry_ *pe,
                                  const LnvValue *val, bool notify)
{
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u) {
        LnvValue old_eff;
        (void)lnv_uiprop_eval_(ui, n, pe, &old_eff);
        lnv_uiev_record_prop_change_(ui, n->self_handle, pe->id, &old_eff);
    }
    if (slot->lists != NULL) {
        lnv_uifx_anim_step_(slot->lists, val->u.f, &slot->current_val);
    } else if (lnv_uival_copy_in_(ui, val, &slot->current_val) != LNV_OK) {
        return false;
    }
    slot->has_val = true;
    lnv_uiprop_refresh_hot_prop_(ui, n, pe);
    if (notify) (void)lnv_uiprop_notify_change_(ui, n, pe);
    return true;
}

static void lnv_uianim_on_update_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_find_slot_by_anim_(ui, info->anim);
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvValue val;
    if (slot == NULL) return;
    n = lnv_ui_get_node_(ui, slot->node);
    if (n == NULL) return;
    pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
    if (pe == NULL) return;
    val = lnv_uianim_value_at_(slot, pe, &info->value);
    (void)lnv_uianim_store_val_(ui, slot, n, pe, &val, true);
}

static void lnv_uianim_on_complete_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_find_slot_by_anim_(ui, info->anim);
    LnvAnimCallbackFn user_cb;
    void *user_data;
    if (slot == NULL) return;
    user_cb = slot->user_on_complete;
    user_data = slot->user_data;

    if ((slot->fill_mode & LNV_ANIM_FILL_FORWARDS) == 0u) {
        LnvNode node_h = slot->node;
        LnvUiNode_ *n = lnv_ui_get_node_(ui, node_h);
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
        uint32_t sidx = lnv_uianim_slot_index_(ui, slot);
        lnv_uianim_unlink_slot_(ui, n, sidx);
        lnv_uianim_release_slot_val_(ui, slot);
        slot->active = false;
        slot->holding = false;
        if (ui->active_anim_count > 0u) ui->active_anim_count--;
        if (n != NULL && pe != NULL) {
            lnv_uiprop_refresh_hot_prop_(ui, n, pe);
            (void)lnv_uiprop_notify_change_(ui, n, pe);
        }
    } else {
        /* FORWARDS / BOTH holds final value in this pool slot until cancelled, replaced, or node destroyed.
           property_changed (via notify) may start animations and grow anim_slots, so the slot is fully updated
           before the notification and not touched after it (ui_internal.h, re-entrancy rules). */
        LnvUiNode_ *n = lnv_ui_get_node_(ui, slot->node);
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
        bool notify = false;
        if (n != NULL && pe != NULL) {
            LnvValue val = lnv_uianim_value_at_(slot, pe, &info->value);
            notify = lnv_uianim_store_val_(ui, slot, n, pe, &val, false);
        }
        slot->holding = true;
        if (slot->auto_destroy) {
            slot->active = false;
            slot->anim.id = 0u;
            if (ui->active_anim_count > 0u) ui->active_anim_count--;
        }
        if (notify) (void)lnv_uiprop_notify_change_(ui, n, pe);
    }

    if (user_cb != NULL) {
        ui->callback_depth++;
        user_cb(info, user_data);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
    }
}

static void lnv_uianim_on_cancel_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_find_slot_by_anim_(ui, info->anim);
    LnvAnimCallbackFn user_cb;
    void *user_data;
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    if (slot == NULL) return;
    user_cb = slot->user_on_cancel;
    user_data = slot->user_data;

    n = lnv_ui_get_node_(ui, slot->node);
    pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
    if (n != NULL && pe != NULL && (n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u) {
        LnvValue old_eff;
        (void)lnv_uiprop_eval_(ui, n, pe, &old_eff);
        lnv_uiev_record_prop_change_(ui, n->self_handle, pe->id, &old_eff);
    }
    lnv_uianim_unlink_slot_(ui, n, lnv_uianim_slot_index_(ui, slot));
    lnv_uianim_release_slot_val_(ui, slot);
    slot->active = false;
    slot->holding = false;
    if (ui->active_anim_count > 0u) ui->active_anim_count--;
    if (n != NULL && pe != NULL) {
        lnv_uiprop_refresh_hot_prop_(ui, n, pe);
        (void)lnv_uiprop_notify_change_(ui, n, pe);
    }

    if (user_cb != NULL) {
        ui->callback_depth++;
        user_cb(info, user_data);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
    }
}

LnvResult lnv_uianim_init_(LnvUi *ui)
{
    LnvAnimDriverDesc dd;
    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.initial_capacity = 64u;
    lnv_vec_init(&ui->anim_slots, ui->alloc, sizeof(LnvUiAnimSlot_), LNV_ALIGNOF(LnvUiAnimSlot_));
    (void)lnv_vec_reserve(&ui->anim_slots, 32u);
    return lnv_anim_driver_create(ui->ctx, &dd, &ui->anim_driver);
}

void lnv_uianim_destroy_(LnvUi *ui)
{
    size_t i;
    if (ui->anim_driver != NULL) {
        lnv_anim_driver_destroy(ui->anim_driver);
        ui->anim_driver = NULL;
    }
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        lnv_uianim_release_slot_val_(ui, s);
    }
    lnv_vec_destroy(&ui->anim_slots);
    ui->active_anim_count = 0u;
}

void lnv_uianim_cancel_for_node_(LnvUi *ui, LnvNode node)
{
    uint64_t raw;
    LnvUiNode_ *n;
    uint32_t idx;
    if (ui->anim_driver == NULL) return;
    /* Note: node may already be marked LNV_UI_NODE_FLAG_DESTROYING during reclamation; read raw handle directly. */
    raw = lnv_ui_decode_handle_(ui, node.id);
    n = raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
    if (n == NULL) return;
    idx = n->first_anim_slot;
    n->first_anim_slot = LNV_UI_ANIM_SLOT_NONE;
    while (idx != LNV_UI_ANIM_SLOT_NONE && idx < ui->anim_slots.count) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        uint32_t next = s->next_node_slot;
        LnvAnim ah = s->anim;
        bool was_active = s->active;
        s->next_node_slot = LNV_UI_ANIM_SLOT_NONE;
        lnv_uianim_release_slot_val_(ui, s);
        s->active = false;
        s->holding = false;
        s->anim.id = 0u;
        if (was_active && ui->active_anim_count > 0u) ui->active_anim_count--;
        if (was_active && ah.id != 0u) lnv_anim_destroy(ui->anim_driver, ah);
        idx = next;
    }
}

LnvResult lnv_uianim_step_(LnvUi *ui)
{
    if (ui->anim_driver == NULL || !ui->has_frame) return LNV_OK;
    return lnv_anim_driver_step_clock(ui->anim_driver, LNV_ANIM_CLOCK_UI, ui->frame.time_ns,
                                      ui->frame.clock_generation);
}

bool lnv_uianim_needs_frame_(const LnvUi *ui, int64_t *out_deadline_ns)
{
    if (out_deadline_ns != NULL) *out_deadline_ns = INT64_MAX;
    if (ui->anim_driver == NULL) return false;
    if (lnv_anim_driver_is_active(ui->anim_driver, LNV_ANIM_CLOCK_UI)) return true;
    if (out_deadline_ns != NULL) {
        *out_deadline_ns = lnv_anim_driver_next_deadline_ns(ui->anim_driver, LNV_ANIM_CLOCK_UI);
    }
    return false;
}

static void lnv_uianim_cancel_matching_skip_(LnvUi *ui, LnvNode node, LnvPropId prop_id,
                                             bool transitions_only, bool refresh, uint32_t skip_slot)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *pe = refresh ? lnv_uireg_prop_by_id_(ui, prop_id) : NULL;
    uint32_t *link;
    if (ui->anim_driver == NULL || n == NULL) return;
    link = &n->first_anim_slot;
    while (*link != LNV_UI_ANIM_SLOT_NONE && *link < ui->anim_slots.count) {
        uint32_t idx = *link;
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        if (idx != skip_slot && (s->active || s->holding) && s->prop_id == prop_id &&
            (!transitions_only || s->is_transition)) {
            LnvAnim ah = s->anim;
            bool was_active = s->active;
            *link = s->next_node_slot;
            s->next_node_slot = LNV_UI_ANIM_SLOT_NONE;
            lnv_uianim_release_slot_val_(ui, s);
            s->active = false;
            s->holding = false;
            s->anim.id = 0u;
            if (was_active && ui->active_anim_count > 0u) ui->active_anim_count--;
            if (was_active && ah.id != 0u) lnv_anim_destroy(ui->anim_driver, ah);
            if (pe != NULL) lnv_uiprop_refresh_hot_prop_(ui, n, pe);
        } else {
            link = &s->next_node_slot;
        }
    }
}

static void lnv_uianim_cancel_matching_(LnvUi *ui, LnvNode node, LnvPropId prop_id, bool transitions_only, bool refresh)
{
    lnv_uianim_cancel_matching_skip_(ui, node, prop_id, transitions_only, refresh, LNV_UI_ANIM_SLOT_NONE);
}

/* Cancel any prior active or holding animation targeting the same (node, prop), skipping `skip_slot`. */
static void lnv_uianim_replace_existing_(LnvUi *ui, LnvNode node, LnvPropId prop_id, uint32_t skip_slot)
{
    lnv_uianim_cancel_matching_skip_(ui, node, prop_id, false, false, skip_slot);
}

void lnv_uianim_cancel_transition_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    lnv_uianim_cancel_matching_(ui, node, prop_id, true, true);
}

void lnv_uianim_cancel_prop_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    lnv_uianim_cancel_matching_(ui, node, prop_id, false, true);
}

static bool lnv_uianim_has_explicit_anim_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t idx;
    if (n == NULL) return false;
    idx = n->first_anim_slot;
    while (idx != LNV_UI_ANIM_SLOT_NONE && idx < ui->anim_slots.count) {
        const LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        if (s->active && !s->is_transition && s->prop_id == prop_id) return true;
        idx = s->next_node_slot;
    }
    return false;
}

/* What the animation begins with is shown at once: the step of this frame may be over, and the frame would have the value
 * without any animation (KI-2010). property_changed is told with the first step. */
static void lnv_uianim_show_first_(LnvUi *ui, LnvUiAnimSlot_ *slot, const LnvUiPropEntry_ *pe)
{
    const LnvAnimState state = lnv_anim_state(ui->anim_driver, slot->anim);
    LnvAnimValue av;
    LnvValue val;
    if (state != LNV_ANIM_STATE_RUNNING &&
        !(state == LNV_ANIM_STATE_DELAYED && (slot->fill_mode & LNV_ANIM_FILL_BACKWARDS) != 0u)) {
        return;
    }
    if (lnv_anim_get_value(ui->anim_driver, slot->anim, &av) != LNV_OK) return;
    val = lnv_uianim_value_at_(slot, pe, &av);
    if (slot->lists != NULL) lnv_uifx_anim_step_(slot->lists, val.u.f, &slot->current_val);
    else if (lnv_uival_copy_in_(ui, &val, &slot->current_val) != LNV_OK) return;
    slot->has_val = true;
}

/* The value that is there goes, for the event about it: before an animation starts, which may free it. */
static void lnv_uianim_record_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *pe, const LnvValue *cur)
{
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u) lnv_uiev_record_prop_change_(ui, n->self_handle, pe->id, cur);
}

/* `lists`, or NULL, belongs to the animation then, with the items of `list_val`; if starting fails, still to the caller. */
static LnvResult lnv_uianim_start_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe, LnvLengthUnit len_unit,
                                   const LnvAnimDesc *desc, LnvUiFxAnim_ *lists, const LnvUiStoredVal_ *list_val,
                                   LnvAnim *out_anim, uint32_t *out_slot_idx)
{
    LnvAnimDesc d = *desc;
    LnvUiAnimSlot_ *slot;
    uint32_t slot_idx = LNV_UI_ANIM_SLOT_NONE;
    LnvAnim handle = {0u};
    LnvResult r;

    /* Validate value type compatibility against the target property. */
    if (lists != NULL) {
        /* The driver moves a plain number. */
    } else if (d.keyframes != NULL && d.keyframe_count >= 2u) {
        if (!lnv_uianim_type_matches_(pe->type, d.keyframes[0].value.type)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_node_animate: keyframe type does not match property '%s'", pe->name);
        }
    } else {
        if (!lnv_uianim_type_matches_(pe->type, d.from.type) || !lnv_uianim_type_matches_(pe->type, d.to.type)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_node_animate: from/to value type does not match property '%s'", pe->name);
        }
    }

    slot = lnv_uianim_alloc_slot_(ui, &slot_idx);
    if (slot == NULL) return LNV_ERR_OUT_OF_MEMORY;

    slot->node = n->self_handle;
    slot->prop_id = pe->id;
    slot->prop_type = pe->type;
    slot->length_unit = len_unit;
    slot->fill_mode = d.fill_mode;
    slot->user_on_complete = d.on_complete;
    slot->user_on_cancel = d.on_cancel;
    slot->user_data = d.user;

    /* UI takes ownership of clock, target/prop tags, and callbacks (RFC-0011 §4.4). */
    d.clock = LNV_ANIM_CLOCK_UI;
    d.target_id = n->self_handle.id;
    d.prop_id = pe->id;
    d.on_update = lnv_uianim_on_update_;
    d.on_complete = lnv_uianim_on_complete_;
    d.on_cancel = lnv_uianim_on_cancel_;
    d.user = ui;
    if (out_anim == NULL) d.flags |= LNV_ANIM_AUTO_DESTROY;
    slot->auto_destroy = (d.flags & LNV_ANIM_AUTO_DESTROY) != 0u;

    /* Create the new animation BEFORE replacing the existing one so invalid descriptors leave it running (finding 20). */
    r = lnv_anim_create(ui->anim_driver, &d, &handle);
    if (r != LNV_OK) {
        memset(slot, 0, sizeof(*slot));
        slot->next_node_slot = LNV_UI_ANIM_SLOT_NONE;
        return r;
    }
    slot->anim = handle;
    slot->active = true;
    if (lists != NULL) {
        slot->lists = lists;
        slot->current_val = *list_val;
    }
    ui->active_anim_count++;
    lnv_uianim_show_first_(ui, slot, pe);
    lnv_uianim_link_slot_(ui, n, slot_idx);
    lnv_uianim_replace_existing_(ui, n->self_handle, pe->id, slot_idx);
    lnv_uiprop_refresh_hot_prop_(ui, n, pe);
    if (out_anim != NULL) *out_anim = handle;
    if (out_slot_idx != NULL) *out_slot_idx = slot_idx;
    return LNV_OK;
}

/* An animation of Shadows or Filters. LNV_ERR_UNSUPPORTED: there is nothing between the two. */
static LnvResult lnv_uianim_start_lists_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe, const LnvValue *from,
                                         const LnvValue *to, LnvAnimDesc *d, LnvAnim *out_anim, uint32_t *out_slot_idx)
{
    LnvUiFxAnim_ *lists;
    LnvUiStoredVal_ val;
    LnvResult r = lnv_uifx_anim_create_(ui, from, to, &lists, &val);
    if (r != LNV_OK) return r;
    d->from = lnv_anim_value_f32(0.0f);
    d->to = lnv_anim_value_f32(1.0f);
    r = lnv_uianim_start_(ui, n, pe, LNV_UNIT_DP, d, lists, &val, out_anim, out_slot_idx);
    if (r != LNV_OK) {
        lnv_uifx_anim_free_(ui, lists);
        lnv_uival_free_(ui, &val);
    }
    return r;
}

void lnv_uianim_start_transition_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe,
                                  const LnvValue *from_val, const LnvValue *to_val,
                                  int64_t duration_ns, LnvEasing easing)
{
    LnvAnimValue av_from, av_to;
    LnvLengthUnit u_from = LNV_UNIT_DP, u_to = LNV_UNIT_DP;
    LnvAnimDesc d;
    LnvResult r;
    bool lists = pe->type == LNV_VALUE_SHADOWS || pe->type == LNV_VALUE_FILTERS;
    uint32_t slot_idx = LNV_UI_ANIM_SLOT_NONE;

    if (ui->anim_driver == NULL || duration_ns <= 0) return;
    /* Never clobber an explicit user animation started via lnv_node_animate. */
    if (lnv_uianim_has_explicit_anim_(ui, n->self_handle, pe->id)) return;
    /* Under reduced motion, style transitions complete immediately (RFC-0011 §8). */
    if (lnv_anim_driver_reduced_motion(ui->anim_driver)) {
        lnv_uianim_cancel_transition_(ui, n->self_handle, pe->id);
        return;
    }
    if (pe->type != LNV_VALUE_BRUSH && (pe->flags & LNV_PROP_ANIMATABLE) == 0u) return;
    memset(&d, 0, sizeof(d));
    if (!lists) {
        if (!lnv_uival_to_anim_(from_val, &av_from, &u_from) || !lnv_uival_to_anim_(to_val, &av_to, &u_to)) return;
        if (pe->type == LNV_VALUE_LENGTH && u_from != u_to) return;
        d.from = av_from;
        d.to = av_to;
    }
    if (lnv_ease_validate(&easing) != LNV_OK) easing = lnv_easing_preset(LNV_EASE_STANDARD);

    d.size = (uint32_t)sizeof(d);
    d.clock = LNV_ANIM_CLOCK_UI;
    d.duration_ns = duration_ns;
    d.easing = easing;
    d.fill_mode = LNV_ANIM_FILL_NONE;
    d.flags = LNV_ANIM_AUTO_DESTROY;

    if (lists) {
        r = lnv_uianim_start_lists_(ui, n, pe, from_val, to_val, &d, NULL, &slot_idx);
        if (r != LNV_OK) lnv_uianim_cancel_transition_(ui, n->self_handle, pe->id);   /* show the end, not the old way */
    } else {
        r = lnv_uianim_start_(ui, n, pe, u_to, &d, NULL, NULL, NULL, &slot_idx);
    }
    if (r == LNV_OK && slot_idx != LNV_UI_ANIM_SLOT_NONE) {
        LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, slot_idx)->is_transition = true;
    }
}

/* ==== Public Animation Layer APIs (RFC-0011 §4.4) ============================================ */

LnvResult lnv_node_animate(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvAnimDesc *desc, LnvAnim *out_anim)
{
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvResult r;
    LnvValue cur;
    LnvLengthUnit len_unit = LNV_UNIT_DP;
    LNV_VERIFY_ARG(ui != NULL && desc != NULL);
    if (out_anim != NULL) out_anim->id = 0u;
    r = lnv_ui_check_mutable_(ui, "lnv_node_animate");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || (pe->flags & LNV_PROP_ANIMATABLE) == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_animate: property %u is not animatable", (unsigned)prop);
    }
    r = lnv_node_get(ui, node, prop, &cur);
    if (r != LNV_OK) return r;
    if (pe->type == LNV_VALUE_LENGTH && cur.type == LNV_VALUE_LENGTH &&
        (cur.u.length.unit == LNV_UNIT_DP || cur.u.length.unit == LNV_UNIT_PX)) {
        len_unit = cur.u.length.unit;
    }
    lnv_uianim_record_(ui, n, pe, &cur);
    r = lnv_uianim_start_(ui, n, pe, len_unit, desc, NULL, NULL, out_anim, NULL);
    if (r == LNV_OK) lnv_uiprop_mark_changed_(ui, n, pe);
    return r;
}

LnvResult lnv_node_animate_to(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *to,
                              int64_t duration_ns, LnvEasing easing, LnvAnim *out_anim)
{
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvValue cur;
    LnvAnimValue from_av, to_av;
    LnvLengthUnit from_unit = LNV_UNIT_DP, to_unit = LNV_UNIT_DP;
    LnvAnimDesc d;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && to != NULL);
    if (out_anim != NULL) out_anim->id = 0u;
    r = lnv_ui_check_mutable_(ui, "lnv_node_animate_to");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || (pe->flags & LNV_PROP_ANIMATABLE) == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_animate_to: property %u is not animatable", (unsigned)prop);
    }
    r = lnv_uival_validate_(ui, pe, to);
    if (r != LNV_OK) return lnv_ui_fail_(ui, r, "lnv_node_animate_to: invalid target value");

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.clock = LNV_ANIM_CLOCK_UI;
    d.duration_ns = duration_ns;
    d.easing = easing;
    d.fill_mode = LNV_ANIM_FILL_NONE;

    r = lnv_node_get(ui, node, prop, &cur);
    if (r != LNV_OK) return r;
    if (pe->type == LNV_VALUE_SHADOWS || pe->type == LNV_VALUE_FILTERS) {
        lnv_uianim_record_(ui, n, pe, &cur);
        r = lnv_uianim_start_lists_(ui, n, pe, &cur, to, &d, out_anim, NULL);
        /* Nothing in between: the end is there from the first step on, for as long as was asked. */
        if (r == LNV_ERR_UNSUPPORTED) r = lnv_uianim_start_lists_(ui, n, pe, to, to, &d, out_anim, NULL);
        if (r == LNV_OK) lnv_uiprop_mark_changed_(ui, n, pe);
        return r;
    }
    if (!lnv_uival_to_anim_(&cur, &from_av, &from_unit) || !lnv_uival_to_anim_(to, &to_av, &to_unit)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_animate_to: unsupported value or length unit for animation");
    }
    if (pe->type == LNV_VALUE_LENGTH && from_unit != to_unit) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_animate_to: length endpoints must have matching units (DP or PX)");
    }

    d.from = from_av;
    d.to = to_av;
    lnv_uianim_record_(ui, n, pe, &cur);
    r = lnv_uianim_start_(ui, n, pe, to_unit, &d, NULL, NULL, out_anim, NULL);
    if (r == LNV_OK) lnv_uiprop_mark_changed_(ui, n, pe);
    return r;
}
