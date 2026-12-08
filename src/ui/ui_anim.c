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

static LnvUiAnimSlot_ *lnv_uianim_alloc_slot_(LnvUi *ui)
{
    size_t i;
    LnvUiAnimSlot_ blank;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if (!s->active && !s->holding) {
            memset(s, 0, sizeof(*s));
            return s;
        }
    }
    memset(&blank, 0, sizeof(blank));
    if (lnv_vec_push(&ui->anim_slots, &blank) != LNV_OK) return NULL;
    return LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, ui->anim_slots.count - 1u);
}

static void lnv_uianim_release_slot_val_(LnvUi *ui, LnvUiAnimSlot_ *slot)
{
    if (slot->has_val) {
        lnv_uival_free_(ui, &slot->current_val);
        slot->has_val = false;
    }
}

static void lnv_uianim_dec_node_count_(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (n != NULL && n->anim_count > 0u) n->anim_count--;
}

const LnvUiStoredVal_ *lnv_uianim_find_val_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    size_t i;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        const LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if ((s->active || s->holding) && s->has_val && s->node.id == node.id && s->prop_id == prop_id) {
            return &s->current_val;
        }
    }
    return NULL;
}

static void lnv_uianim_store_val_(LnvUi *ui, LnvUiAnimSlot_ *slot, LnvUiNode_ *n, const LnvUiPropEntry_ *pe,
                                  const LnvValue *val, bool notify)
{
    if (lnv_uival_copy_in_(ui, val, &slot->current_val) == LNV_OK) {
        slot->has_val = true;
        lnv_uiprop_refresh_hot_prop_(ui, n, pe);
        if (notify) lnv_uiprop_notify_change_(ui, n, pe);
    }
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
    lnv_uival_from_anim_(slot->prop_type, slot->length_unit, &info->value, &val);
    /* Clamp numeric animated values (e.g. overshooting springs/beziers) into [min, max] if bounded. */
    if (val.type == LNV_VALUE_FLOAT) {
        if (val.u.f < pe->min_value) val.u.f = pe->min_value;
        if (val.u.f > pe->max_value) val.u.f = pe->max_value;
    }
    lnv_uianim_store_val_(ui, slot, n, pe, &val, true);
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

    if (slot->fill_mode == LNV_ANIM_FILL_NONE) {
        LnvNode node_h = slot->node;
        LnvUiNode_ *n = lnv_ui_get_node_(ui, node_h);
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
        lnv_uianim_release_slot_val_(ui, slot);
        slot->active = false;
        slot->holding = false;
        if (ui->active_anim_count > 0u) ui->active_anim_count--;
        if (n != NULL) {
            if (n->anim_count > 0u) n->anim_count--;
            if (pe != NULL) {
                lnv_uiprop_refresh_hot_prop_(ui, n, pe);
                lnv_uiprop_notify_change_(ui, n, pe);
            }
        }
    } else {
        /* FORWARDS / BOTH holds final value in this pool slot until cancelled, replaced, or node destroyed. */
        LnvUiNode_ *n = lnv_ui_get_node_(ui, slot->node);
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
        if (n != NULL && pe != NULL) {
            LnvValue val;
            lnv_uival_from_anim_(slot->prop_type, slot->length_unit, &info->value, &val);
            if (val.type == LNV_VALUE_FLOAT) {
                if (val.u.f < pe->min_value) val.u.f = pe->min_value;
                if (val.u.f > pe->max_value) val.u.f = pe->max_value;
            }
            lnv_uianim_store_val_(ui, slot, n, pe, &val, true);
        }
        slot->holding = true;
        if (slot->auto_destroy) {
            slot->active = false;
            slot->anim.id = 0u;
            if (ui->active_anim_count > 0u) ui->active_anim_count--;
        }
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
    lnv_uianim_release_slot_val_(ui, slot);
    slot->active = false;
    slot->holding = false;
    if (ui->active_anim_count > 0u) ui->active_anim_count--;
    if (n != NULL) {
        if (n->anim_count > 0u) n->anim_count--;
        if (pe != NULL) {
            lnv_uiprop_refresh_hot_prop_(ui, n, pe);
            lnv_uiprop_notify_change_(ui, n, pe);
        }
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
    size_t i;
    if (ui->anim_driver == NULL) return;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if ((s->active || s->holding) && s->node.id == node.id) {
            LnvAnim ah = s->anim;
            bool was_active = s->active;
            lnv_uianim_release_slot_val_(ui, s);
            s->active = false;
            s->holding = false;
            s->anim.id = 0u;
            if (was_active && ui->active_anim_count > 0u) ui->active_anim_count--;
            lnv_uianim_dec_node_count_(ui, node);
            if (was_active && ah.id != 0u) lnv_anim_destroy(ui->anim_driver, ah);
        }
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

/* Cancel any prior active or holding animation targeting the same (node, prop). */
static void lnv_uianim_replace_existing_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    size_t i;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if ((s->active || s->holding) && s->node.id == node.id && s->prop_id == prop_id) {
            LnvAnim ah = s->anim;
            bool was_active = s->active;
            lnv_uianim_release_slot_val_(ui, s);
            s->active = false;
            s->holding = false;
            s->anim.id = 0u;
            if (was_active && ui->active_anim_count > 0u) ui->active_anim_count--;
            lnv_uianim_dec_node_count_(ui, node);
            if (was_active && ah.id != 0u) lnv_anim_destroy(ui->anim_driver, ah);
        }
    }
}

void lnv_uianim_cancel_transition_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    size_t i;
    if (ui->anim_driver == NULL) return;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if ((s->active || s->holding) && s->is_transition && s->node.id == node.id && s->prop_id == prop_id) {
            LnvAnim ah = s->anim;
            bool was_active = s->active;
            LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
            lnv_uianim_release_slot_val_(ui, s);
            s->active = false;
            s->holding = false;
            s->anim.id = 0u;
            if (was_active && ui->active_anim_count > 0u) ui->active_anim_count--;
            if (n != NULL && n->anim_count > 0u) n->anim_count--;
            if (was_active && ah.id != 0u) lnv_anim_destroy(ui->anim_driver, ah);
            if (n != NULL && pe != NULL) {
                lnv_uiprop_refresh_hot_prop_(ui, n, pe);
            }
        }
    }
}

void lnv_uianim_cancel_prop_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    size_t i;
    if (ui->anim_driver == NULL) return;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if ((s->active || s->holding) && s->node.id == node.id && s->prop_id == prop_id) {
            LnvAnim ah = s->anim;
            bool was_active = s->active;
            LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop_id);
            lnv_uianim_release_slot_val_(ui, s);
            s->active = false;
            s->holding = false;
            s->anim.id = 0u;
            if (was_active && ui->active_anim_count > 0u) ui->active_anim_count--;
            if (n != NULL && n->anim_count > 0u) n->anim_count--;
            if (was_active && ah.id != 0u) lnv_anim_destroy(ui->anim_driver, ah);
            if (n != NULL && pe != NULL) {
                lnv_uiprop_refresh_hot_prop_(ui, n, pe);
            }
        }
    }
}

static bool lnv_uianim_has_explicit_anim_(const LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    size_t i;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        const LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if (s->active && !s->is_transition && s->node.id == node.id && s->prop_id == prop_id) {
            return true;
        }
    }
    return false;
}

static LnvResult lnv_uianim_start_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe, LnvLengthUnit len_unit,
                                   const LnvAnimDesc *desc, LnvAnim *out_anim)
{
    LnvAnimDesc d = *desc;
    LnvUiAnimSlot_ *slot;
    LnvAnim handle = {0u};
    LnvResult r;

    /* Validate value type compatibility against the target property. */
    if (d.keyframes != NULL && d.keyframe_count >= 2u) {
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

    lnv_uianim_replace_existing_(ui, n->self_handle, pe->id);
    slot = lnv_uianim_alloc_slot_(ui);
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

    r = lnv_anim_create(ui->anim_driver, &d, &handle);
    if (r != LNV_OK) {
        memset(slot, 0, sizeof(*slot));
        return r;
    }
    slot->anim = handle;
    slot->active = true;
    ui->active_anim_count++;
    n->anim_count++;
    if (out_anim != NULL) *out_anim = handle;
    return LNV_OK;
}

void lnv_uianim_start_transition_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe,
                                  const LnvValue *from_val, const LnvValue *to_val,
                                  int64_t duration_ns, LnvEasing easing)
{
    LnvAnimValue av_from, av_to;
    LnvLengthUnit u_from = LNV_UNIT_DP, u_to = LNV_UNIT_DP;
    LnvAnimDesc d;
    size_t i;

    if (ui->anim_driver == NULL || duration_ns <= 0) return;
    /* Never clobber an explicit user animation started via lnv_node_animate. */
    if (lnv_uianim_has_explicit_anim_(ui, n->self_handle, pe->id)) return;
    /* Under reduced motion, style transitions complete immediately (RFC-0011 §8). */
    if (lnv_anim_driver_reduced_motion(ui->anim_driver)) {
        lnv_uianim_cancel_transition_(ui, n->self_handle, pe->id);
        return;
    }
    if (pe->type != LNV_VALUE_BRUSH && (pe->flags & LNV_PROP_ANIMATABLE) == 0u) return;
    if (!lnv_uival_to_anim_(from_val, &av_from, &u_from) || !lnv_uival_to_anim_(to_val, &av_to, &u_to)) return;
    if (pe->type == LNV_VALUE_LENGTH && u_from != u_to) return;
    if (lnv_ease_validate(&easing) != LNV_OK) easing = lnv_easing_preset(LNV_EASE_STANDARD);

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.clock = LNV_ANIM_CLOCK_UI;
    d.duration_ns = duration_ns;
    d.easing = easing;
    d.from = av_from;
    d.to = av_to;
    d.fill_mode = LNV_ANIM_FILL_NONE;
    d.flags = LNV_ANIM_AUTO_DESTROY;

    if (lnv_uianim_start_(ui, n, pe, u_to, &d, NULL) == LNV_OK) {
        /* Tag the slot as a style transition and seed its pool value with `from_val` so the
           current frame begins smoothly without a one-frame jump to `to_val`. */
        for (i = 0u; i < ui->anim_slots.count; ++i) {
            LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
            if (s->active && s->node.id == n->self_handle.id && s->prop_id == pe->id) {
                s->is_transition = true;
                lnv_uianim_store_val_(ui, s, n, pe, from_val, false);
                break;
            }
        }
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
    r = lnv_ui_enter_(ui, "lnv_node_animate");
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
    return lnv_uianim_start_(ui, n, pe, len_unit, desc, out_anim);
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
    r = lnv_ui_enter_(ui, "lnv_node_animate_to");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || (pe->flags & LNV_PROP_ANIMATABLE) == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_animate_to: property %u is not animatable", (unsigned)prop);
    }
    r = lnv_uival_validate_(pe, to);
    if (r != LNV_OK) return lnv_ui_fail_(ui, r, "lnv_node_animate_to: invalid target value");

    r = lnv_node_get(ui, node, prop, &cur);
    if (r != LNV_OK) return r;
    if (!lnv_uival_to_anim_(&cur, &from_av, &from_unit) || !lnv_uival_to_anim_(to, &to_av, &to_unit)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_animate_to: unsupported value or length unit for animation");
    }
    if (pe->type == LNV_VALUE_LENGTH && from_unit != to_unit) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_animate_to: length endpoints must have matching units (DP or PX)");
    }

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.clock = LNV_ANIM_CLOCK_UI;
    d.from = from_av;
    d.to = to_av;
    d.duration_ns = duration_ns;
    d.easing = easing;
    d.fill_mode = LNV_ANIM_FILL_NONE;
    return lnv_uianim_start_(ui, n, pe, to_unit, &d, out_anim);
}
