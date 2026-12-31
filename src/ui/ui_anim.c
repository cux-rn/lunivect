/*
 * Lunivect UI - property animation layer bridging LnvUi to LnvAnimDriver (T2-UI-01, RFC-0011 §4.4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "../animation/anim_peek.h"

#include <limits.h>
#include <string.h>

bool lnv_uianim_type_matches_(LnvValueType prop_type, LnvAnimValueType anim_type)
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

enum {
    LNV_UIANIM_PEND_NONE_      = 0u,
    LNV_UIANIM_PEND_VALUE_     = 1u,
    LNV_UIANIM_PEND_DROP_      = 2u,
    LNV_UIANIM_PEND_HOLD_      = 3u,
    LNV_UIANIM_PEND_FREE_      = 4u,
    LNV_UIANIM_PEND_HOLD_FREE_ = 5u
};

static LnvUiAnimSlot_ *lnv_uianim_alloc_slot_(LnvUi *ui, uint32_t *out_idx)
{
    size_t i;
    LnvUiAnimSlot_ blank;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        if (!s->active && !s->holding && s->pending_op == LNV_UIANIM_PEND_NONE_) {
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

static void lnv_uianim_unlink_slot_(LnvUi *ui, uint32_t slot_idx)
{
    LnvUiAnimSlot_ *target = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, slot_idx);
    LnvUiNode_ *n = lnv_ui_get_node_(ui, target->node); /* a node that goes away has no slots left */
    if (n != NULL) {
        uint32_t *link = &n->first_anim_slot;
        uint32_t guard = 0u;
        while (*link < ui->anim_slots.count && guard++ <= (uint32_t)ui->anim_slots.count) {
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

static bool lnv_uianim_is_wide_(const LnvValue *v)
{
    return v->type == LNV_VALUE_COLOR_WIDE || (v->type == LNV_VALUE_BRUSH && (v->u.brush.kind & LNV_PAINT_WIDE) != 0u);
}

/* False: neither end is outside of sRGB. `av` is what lnv_uival_to_anim_ made of the two. */
bool lnv_uianim_wide_ends_(const LnvValue *from, const LnvValue *to, const LnvAnimValue *av_from, const LnvAnimValue *av_to,
                           LnvUiWideEnds_ *out)
{
    const LnvColor8 none = lnv_color8(0u, 0u, 0u, 0u);
    if (!lnv_uianim_is_wide_(from) && !lnv_uianim_is_wide_(to)) return false;
    out->at[0] = av_from->v.color;
    out->at[1] = av_to->v.color;
    out->near8[0] = lnv_uival_color8_(from, none);
    out->near8[1] = lnv_uival_color8_(to, none);
    return true;
}

/* The color `c` of an animation that is not to be cut off to sRGB: in `val`, which has it cut off. The nearest color goes along between
 * those of the ends, so that nothing jumps when the animation is over; to search for it would be too much for every frame. `wide`: NULL
 * if both ends are within sRGB. */
void lnv_uianim_widen_(const LnvUiWideEnds_ *wide, LnvColor c, LnvValue *val)
{
    LnvValue out;
    const LnvColor8 cut = lnv_uival_color8_(val, lnv_color8(0u, 0u, 0u, 0u));
    out.type = LNV_VALUE_COLOR_WIDE;
    out.u.wide.color = c;
    out.u.wide.nearest = cut;
    if (wide != NULL) {
        const LnvColor *a = &wide->at[0], *b = &wide->at[1];
        const float r = b->r - a->r, g = b->g - a->g, bl = b->b - a->b, all = r * r + g * g + bl * bl;
        float t = all > 0.0f ? ((c.r - a->r) * r + (c.g - a->g) * g + (c.b - a->b) * bl) / all : 1.0f;
        const LnvColor8 x = wide->near8[0], y = wide->near8[1];
        t = lnv_clampf(t, 0.0f, 1.0f);
        out.u.wide.nearest.r = (uint8_t)((float)x.r + ((float)y.r - (float)x.r) * t + 0.5f);
        out.u.wide.nearest.g = (uint8_t)((float)x.g + ((float)y.g - (float)x.g) * t + 0.5f);
        out.u.wide.nearest.b = (uint8_t)((float)x.b + ((float)y.b - (float)x.b) * t + 0.5f);
    } else if (c.r >= 0.0f && c.g >= 0.0f && c.b >= 0.0f && c.r <= 1.0f && c.g <= 1.0f && c.b <= 1.0f) {
        return;
    }
    if (val->type == LNV_VALUE_BRUSH) lnv_uival_wide_to_brush_(&out);
    *val = out;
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
    if (av->type == LNV_ANIM_VALUE_COLOR) lnv_uianim_widen_(slot->has_wide ? &slot->wide : NULL, av->v.color, &val);
    return val;
}

const LnvUiStoredVal_ *lnv_uianim_find_val_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id, LnvValueSource *out_source)
{
    uint32_t idx = n->first_anim_slot;
    *out_source = LNV_SOURCE_ANIMATION;
    while (idx != LNV_UI_ANIM_SLOT_NONE && idx < ui->anim_slots.count) {
        const LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        if ((s->active || s->holding) && s->has_val && s->prop_id == prop_id) {
            return &s->current_val;
        }
        idx = s->next_node_slot;
    }
    if (idx == LNV_UI_ANIM_SLOT_NONE || ui->machines == NULL) return NULL;
    *out_source = LNV_SOURCE_MACHINE;
    return ui->machines->hooks->value(ui, idx, prop_id);
}

void lnv_uianim_record_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *pe)
{
    LnvValue cur;
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) == 0u) return;
    (void)lnv_uiprop_eval_(ui, n, pe, &cur);
    lnv_uiev_record_prop_change_(ui, n->self_handle, pe->id, &cur);
}

void lnv_uianim_cancel_transition_(LnvUi *ui, LnvNode node, LnvPropId prop_id);

/* `val` as lnv_uianim_value_at_ gives it. Returns whether the value was stored. With `notify`, property_changed runs
 * last: `slot` may be invalid after it. */
static bool lnv_uianim_store_val_(LnvUi *ui, LnvUiAnimSlot_ *slot, LnvUiNode_ *n, const LnvUiPropEntry_ *pe,
                                  const LnvValue *val, bool notify)
{
    lnv_uianim_record_(ui, n, pe);
    if (!slot->has_val && !slot->is_transition) { /* one can have started while this one was over */
        lnv_uianim_cancel_transition_(ui, slot->node, slot->prop_id);
    }
    if (slot->lists != NULL) {
        lnv_uifx_anim_step_(slot->lists, val->u.f, &slot->current_val);
    } else if (lnv_uival_copy_in_(ui, val, &slot->current_val) != LNV_OK) {
        return false;
    }
    slot->has_val = true;
    slot->pending_op = LNV_UIANIM_PEND_NONE_;
    lnv_uiprop_refresh_hot_prop_(ui, n, pe);
    if (notify) (void)lnv_uiprop_notify_change_(ui, n, pe);
    return true;
}

static void lnv_uianim_set_over_(LnvUi *ui, LnvUiAnimSlot_ *slot, bool over)
{
    slot->holding = false;
    if (slot->over == over) return;
    slot->over = over;
    if (!over) ui->active_anim_count++;
    else if (ui->active_anim_count > 0u) ui->active_anim_count--;
}

/* The property has the value of the next layer again; with `for_good`, the slot is free as well. property_changed runs
 * last: `slot` may be invalid after it. */
static void lnv_uianim_drop_val_(LnvUi *ui, LnvUiAnimSlot_ *slot, bool for_good)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, slot->node);
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
    const bool shown = slot->has_val && n != NULL && pe != NULL;
    if (shown) lnv_uianim_record_(ui, n, pe);
    if (for_good) {
        lnv_uianim_set_over_(ui, slot, true);
        lnv_uianim_unlink_slot_(ui, lnv_uianim_slot_index_(ui, slot));
        lnv_uianim_release_slot_val_(ui, slot);
        slot->active = false;
        slot->anim.id = 0u;
    }
    slot->pending_op = LNV_UIANIM_PEND_NONE_;
    slot->has_val = false;
    if (shown) {
        lnv_uiprop_refresh_hot_prop_(ui, n, pe);
        (void)lnv_uiprop_notify_change_(ui, n, pe);
    }
}

static void lnv_uianim_on_update_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_find_slot_by_anim_(ui, info->anim);
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvAnimValue now = info->value;
    LnvValue val;
    bool shows;
    if (slot == NULL) return;
    n = lnv_ui_get_node_(ui, slot->node);
    if (n == NULL) return;
    pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
    if (pe == NULL) return;
    if (slot->over && lnv_anim_is_finishing_(ui->anim_driver, info->anim)) return; /* there is nothing left to end */
    shows = info->state == LNV_ANIM_STATE_RUNNING || lnv_anim_peek_(ui->anim_driver, info->anim, &now);
    if (shows || info->state == LNV_ANIM_STATE_DELAYED) lnv_uianim_set_over_(ui, slot, false);
    if (lnv_ui_late_if_read_only_(ui, &ui->anim_late)) {
        slot->pending_op = (uint8_t)(shows ? LNV_UIANIM_PEND_VALUE_ : LNV_UIANIM_PEND_DROP_);
        if (shows) slot->pending_av = now;
        return;
    }
    if (!shows) { /* lnv_anim_play and lnv_anim_seek go there, too, and the animation can come back: the slot stays */
        lnv_uianim_drop_val_(ui, slot, false);
        return;
    }
    val = lnv_uianim_value_at_(slot, pe, &now);
    (void)lnv_uianim_store_val_(ui, slot, n, pe, &val, true);
}

/* A callback of the application, unless property_changed has destroyed the handle meanwhile: `user` may be gone too. */
static void lnv_uianim_call_user_(LnvUi *ui, const LnvAnimCallbackInfo *info, LnvAnimCallbackFn fn, void *user)
{
    if (fn == NULL || lnv_anim_state(ui->anim_driver, info->anim) == LNV_ANIM_STATE_INVALID) return;
    ui->callback_depth++;
    fn(info, user);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
}

/* Reclaim the UI slot (and any unowned driver record when seek/finish skipped AUTO_DESTROY) after an
 * AUTO_DESTROY callback returns without restarting the animation (KI-1260). */
static void lnv_uianim_finish_recycled_(LnvUi *ui, LnvAnim anim, bool allow_hold)
{
    LnvUiAnimSlot_ *slot = lnv_uianim_find_slot_by_anim_(ui, anim);
    LnvAnimState st;
    bool hold;
    if (slot == NULL) return;
    st = lnv_anim_state(ui->anim_driver, anim);
    if (st == LNV_ANIM_STATE_RUNNING || st == LNV_ANIM_STATE_DELAYED ||
        st == LNV_ANIM_STATE_PAUSED || st == LNV_ANIM_STATE_IDLE) {
        return;
    }
    hold = allow_hold &&
           (slot->holding || (st == LNV_ANIM_STATE_FINISHED && !slot->over &&
                              (slot->fill_mode & LNV_ANIM_FILL_FORWARDS) != 0u));
    if (!hold) {
        lnv_uianim_drop_val_(ui, slot, true);
    } else {
        /* What the slot still holds stays without the handle, until another animation takes its place. */
        lnv_uianim_set_over_(ui, slot, true);
        slot->holding = true;
        lnv_uifx_anim_free_(ui, slot->lists);
        slot->lists = NULL;
        slot->active = false;
        slot->anim.id = 0u;
    }
    if (st != LNV_ANIM_STATE_INVALID) lnv_anim_destroy(ui->anim_driver, anim);
}

static void lnv_uianim_on_complete_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_find_slot_by_anim_(ui, info->anim);
    LnvAnimCallbackFn user_cb;
    void *user_data;
    bool recycled;
    if (slot == NULL || slot->over) return;
    user_cb = slot->user_on_complete;
    user_data = slot->user_data;
    recycled = slot->auto_destroy;

    if (lnv_ui_late_if_read_only_(ui, &ui->anim_late)) {
        if ((slot->fill_mode & LNV_ANIM_FILL_FORWARDS) == 0u) {
            slot->pending_op = LNV_UIANIM_PEND_DROP_;
        } else {
            slot->pending_op = LNV_UIANIM_PEND_HOLD_;
            slot->pending_av = info->value;
        }
        lnv_uianim_set_over_(ui, slot, true);
        lnv_uianim_call_user_(ui, info, user_cb, user_data);
        if (recycled) {
            LnvUiAnimSlot_ *s2 = lnv_uianim_find_slot_by_anim_(ui, info->anim);
            LnvAnimState st = lnv_anim_state(ui->anim_driver, info->anim);
            if (s2 != NULL && st != LNV_ANIM_STATE_RUNNING && st != LNV_ANIM_STATE_DELAYED &&
                st != LNV_ANIM_STATE_PAUSED && st != LNV_ANIM_STATE_IDLE) {
                s2->pending_op = (uint8_t)(s2->pending_op == LNV_UIANIM_PEND_HOLD_ ? LNV_UIANIM_PEND_HOLD_FREE_
                                                                                   : LNV_UIANIM_PEND_FREE_);
            }
        }
        return;
    }

    if ((slot->fill_mode & LNV_ANIM_FILL_FORWARDS) == 0u) {
        lnv_uianim_set_over_(ui, slot, true);
        lnv_uianim_drop_val_(ui, slot, false);
    } else {
        /* FORWARDS / BOTH holds final value in this pool slot until cancelled, replaced, or node destroyed.
           Mark the animation over so active_anim_count decrements and replacing it preserves the caller's
           handle in LNV_ANIM_STATE_FINISHED (KI-1261). Update the slot fully before property_changed. */
        LnvUiNode_ *n = lnv_ui_get_node_(ui, slot->node);
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, slot->prop_id);
        bool notify = false;
        if (n != NULL && pe != NULL) {
            LnvValue val = lnv_uianim_value_at_(slot, pe, &info->value);
            notify = lnv_uianim_store_val_(ui, slot, n, pe, &val, false);
        }
        lnv_uianim_set_over_(ui, slot, true);
        slot->holding = true;
        if (notify) (void)lnv_uiprop_notify_change_(ui, n, pe);
    }
    lnv_uianim_call_user_(ui, info, user_cb, user_data);
    if (recycled) lnv_uianim_finish_recycled_(ui, info->anim, true);
}

static void lnv_uianim_on_cancel_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_find_slot_by_anim_(ui, info->anim);
    LnvAnimCallbackFn user_cb;
    void *user_data;
    bool recycled;
    if (slot == NULL || (slot->over && !slot->holding && slot->pending_op != LNV_UIANIM_PEND_HOLD_)) return;
    user_cb = slot->user_on_cancel;
    user_data = slot->user_data;
    recycled = slot->auto_destroy;
    if (lnv_ui_late_if_read_only_(ui, &ui->anim_late)) {
        lnv_uianim_set_over_(ui, slot, true);
        slot->pending_op = LNV_UIANIM_PEND_DROP_;
        lnv_uianim_call_user_(ui, info, user_cb, user_data);
        if (recycled) {
            LnvUiAnimSlot_ *s2 = lnv_uianim_find_slot_by_anim_(ui, info->anim);
            LnvAnimState st = lnv_anim_state(ui->anim_driver, info->anim);
            if (s2 != NULL && st != LNV_ANIM_STATE_RUNNING && st != LNV_ANIM_STATE_DELAYED &&
                st != LNV_ANIM_STATE_PAUSED && st != LNV_ANIM_STATE_IDLE) {
                s2->pending_op = LNV_UIANIM_PEND_FREE_;
            }
        }
        return;
    }
    lnv_uianim_set_over_(ui, slot, true);
    lnv_uianim_drop_val_(ui, slot, false);
    lnv_uianim_call_user_(ui, info, user_cb, user_data);
    if (recycled) lnv_uianim_finish_recycled_(ui, info->anim, false);
}

/* NULL: the application's own, which moves no property. */
static LnvUiAnimSlot_ *lnv_uianim_slot_of_(LnvUi *ui, const LnvAnimCallbackInfo *info)
{
    LnvNode node;
    const LnvUiNode_ *n;
    uint32_t idx;
    node.id = info->target_id;
    n = lnv_ui_get_node_(ui, node);
    idx = n != NULL ? n->first_anim_slot : LNV_UI_ANIM_SLOT_NONE;
    while (idx != LNV_UI_ANIM_SLOT_NONE && idx < ui->anim_slots.count) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        if (s->active && s->anim.id == info->anim.id) return s;
        idx = s->next_node_slot;
    }
    return NULL;
}

/* lnv_anim_destroy, by the application: as if there had never been an animation, and none of its callbacks is called. */
static void lnv_uianim_on_destroy_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_slot_of_(ui, info);
    if (slot == NULL) return;
    if (lnv_ui_late_if_read_only_(ui, &ui->anim_late)) {
        if (slot->pending_op != LNV_UIANIM_PEND_HOLD_FREE_) slot->pending_op = LNV_UIANIM_PEND_FREE_;
        return;
    }
    lnv_uianim_drop_val_(ui, slot, true);
    lnv_ui_flush_deferred_destroys_(ui);
}

/* lnv_anim_play: as if it were sought to its beginning. */
static void lnv_uianim_on_play_(const LnvAnimCallbackInfo *info, void *user)
{
    LnvAnimCallbackInfo now = *info;
    LnvUi *ui = (LnvUi *)user;
    LnvUiAnimSlot_ *slot = lnv_uianim_slot_of_(ui, info);
    if (slot == NULL) return;
    lnv_uianim_set_over_(ui, slot, false);
    slot->pending_op = LNV_UIANIM_PEND_NONE_;
    if (lnv_ui_late_if_read_only_(ui, &ui->anim_late)) return;
    /* Not the beginning in every case: without motion, or without a duration, it is at its end already. */
    if (lnv_anim_peek_(ui->anim_driver, info->anim, &now.value)) lnv_uianim_on_update_(&now, user);
    else lnv_uianim_drop_val_(ui, slot, false);
    lnv_ui_flush_deferred_destroys_(ui);
}

static void lnv_uianim_run_late_(void *user)
{
    LnvUi *ui = (LnvUi *)user;
    size_t i;
    for (i = 0u; i < ui->anim_slots.count; ++i) {
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, i);
        uint8_t op = s->pending_op;
        LnvAnimValue av = s->pending_av;
        s->pending_op = LNV_UIANIM_PEND_NONE_;
        if (op == LNV_UIANIM_PEND_VALUE_) {
            LnvUiNode_ *n = lnv_ui_get_node_(ui, s->node);
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, s->prop_id);
            if (n != NULL && pe != NULL) {
                LnvValue val = lnv_uianim_value_at_(s, pe, &av);
                (void)lnv_uianim_store_val_(ui, s, n, pe, &val, true);
            }
        } else if (op == LNV_UIANIM_PEND_DROP_) {
            lnv_uianim_drop_val_(ui, s, false);
        } else if (op == LNV_UIANIM_PEND_HOLD_ || op == LNV_UIANIM_PEND_HOLD_FREE_) {
            LnvUiNode_ *n = lnv_ui_get_node_(ui, s->node);
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, s->prop_id);
            bool notify = false;
            if (n != NULL && pe != NULL) {
                LnvValue val = lnv_uianim_value_at_(s, pe, &av);
                notify = lnv_uianim_store_val_(ui, s, n, pe, &val, false);
            }
            lnv_uianim_set_over_(ui, s, true);
            s->holding = true;
            if (op == LNV_UIANIM_PEND_HOLD_FREE_) {
                LnvAnim ah = s->anim;
                bool auto_destroy = s->auto_destroy;
                lnv_uifx_anim_free_(ui, s->lists);
                s->lists = NULL;
                s->active = false;
                s->anim.id = 0u;
                if (auto_destroy && ah.id != 0u && lnv_anim_state(ui->anim_driver, ah) != LNV_ANIM_STATE_INVALID) {
                    lnv_anim_destroy(ui->anim_driver, ah);
                }
            }
            if (notify) (void)lnv_uiprop_notify_change_(ui, n, pe);
        } else if (op == LNV_UIANIM_PEND_FREE_) {
            LnvAnim ah = s->anim;
            bool auto_destroy = s->auto_destroy;
            lnv_uianim_drop_val_(ui, s, true);
            if (auto_destroy && ah.id != 0u && lnv_anim_state(ui->anim_driver, ah) != LNV_ANIM_STATE_INVALID) {
                lnv_anim_destroy(ui->anim_driver, ah);
            }
        } else {
            const LnvAnimState state = s->active ? lnv_anim_state(ui->anim_driver, s->anim) : LNV_ANIM_STATE_IDLE;
            LnvAnimValue now;
            if (state == LNV_ANIM_STATE_INVALID) {
                lnv_uianim_drop_val_(ui, s, true);
            } else if (state == LNV_ANIM_STATE_DELAYED && s->has_val && !lnv_anim_peek_(ui->anim_driver, s->anim, &now)) {
                lnv_uianim_drop_val_(ui, s, false); /* it has been played again; what shows a value has it from its next step */
            }
        }
    }
    lnv_ui_flush_deferred_destroys_(ui);
}

LnvResult lnv_uianim_init_(LnvUi *ui)
{
    LnvAnimDriverDesc dd;
    LnvResult r;
    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.initial_capacity = 64u;
    lnv_vec_init(&ui->anim_slots, ui->alloc, sizeof(LnvUiAnimSlot_), LNV_ALIGNOF(LnvUiAnimSlot_));
    (void)lnv_vec_reserve(&ui->anim_slots, 32u);
    r = lnv_anim_driver_create(ui->ctx, &dd, &ui->anim_driver);
    if (r != LNV_OK) return r;
    ui->anim_late.run = lnv_uianim_run_late_;
    ui->anim_late.user = ui;
    lnv_anim_driver_on_destroy_(ui->anim_driver, lnv_uianim_on_destroy_, ui);
    lnv_anim_driver_on_play_(ui->anim_driver, lnv_uianim_on_play_);
    return LNV_OK;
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
        bool was_active = s->active && !s->over; /* the handle of what is over stays the application's */
        s->next_node_slot = LNV_UI_ANIM_SLOT_NONE;
        lnv_uianim_release_slot_val_(ui, s);
        s->active = false;
        s->holding = false;
        s->pending_op = LNV_UIANIM_PEND_NONE_;
        s->anim.id = 0u;
        if (was_active && ui->active_anim_count > 0u) ui->active_anim_count--;
        if (was_active && ah.id != 0u) lnv_anim_destroy(ui->anim_driver, ah);
        idx = next;
    }
    if (ui->machines != NULL && (n->inherit_cache.flags_ & LNV_UI_INHERIT_FLAG_TARGET_) != 0u) ui->machines->gone = true;
    if (idx != LNV_UI_ANIM_SLOT_NONE && ui->machines != NULL) {
        n->first_anim_slot = idx;
        ui->machines->hooks->node_gone(ui, n);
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

/* With `over`, those that are over lose their places as well; their handles stay valid. */
static void lnv_uianim_cancel_matching_skip_(LnvUi *ui, LnvNode node, LnvPropId prop_id,
                                             bool transitions_only, bool refresh, bool over, uint32_t skip_slot)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *pe = refresh ? lnv_uireg_prop_by_id_(ui, prop_id) : NULL;
    uint32_t *link;
    if (ui->anim_driver == NULL || n == NULL) return;
    link = &n->first_anim_slot;
    while (*link != LNV_UI_ANIM_SLOT_NONE && *link < ui->anim_slots.count) {
        uint32_t idx = *link;
        LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        const bool pend_hold =
            s->pending_op == LNV_UIANIM_PEND_HOLD_ || s->pending_op == LNV_UIANIM_PEND_HOLD_FREE_;
        if (idx != skip_slot && (s->active || s->holding || pend_hold) && s->prop_id == prop_id &&
            (!transitions_only || s->is_transition) && (over || !s->over || s->holding || pend_hold)) {
            LnvAnim ah = s->anim;
            bool was_active = s->active && !s->over;
            *link = s->next_node_slot;
            s->next_node_slot = LNV_UI_ANIM_SLOT_NONE;
            lnv_uianim_release_slot_val_(ui, s);
            s->active = false;
            s->holding = false;
            s->pending_op = LNV_UIANIM_PEND_NONE_;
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
    lnv_uianim_cancel_matching_skip_(ui, node, prop_id, transitions_only, refresh, false, LNV_UI_ANIM_SLOT_NONE);
}

/* Cancel any prior active or holding animation targeting the same (node, prop), skipping `skip_slot`. */
static void lnv_uianim_replace_existing_(LnvUi *ui, LnvNode node, LnvPropId prop_id, bool over, uint32_t skip_slot)
{
    lnv_uianim_cancel_matching_skip_(ui, node, prop_id, false, false, over, skip_slot);
}

void lnv_uianim_cancel_transition_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    lnv_uianim_cancel_matching_(ui, node, prop_id, true, true);
}

void lnv_uianim_cancel_prop_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    lnv_uianim_cancel_matching_(ui, node, prop_id, false, true);
}

bool lnv_uianim_has_explicit_anim_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id)
{
    uint32_t idx = n->first_anim_slot;
    while (idx != LNV_UI_ANIM_SLOT_NONE && idx < ui->anim_slots.count) {
        const LnvUiAnimSlot_ *s = LNV_VEC_AT(&ui->anim_slots, LnvUiAnimSlot_, idx);
        if (!s->is_transition && s->prop_id == prop_id) {
            /* A completed FILL_FORWARDS animation (with or without a handle) still owns the property until
             * another explicit animation replaces it, so style transitions must not overwrite it (KI-1261). */
            if (s->holding || s->pending_op == LNV_UIANIM_PEND_HOLD_ ||
                s->pending_op == LNV_UIANIM_PEND_HOLD_FREE_) {
                return true;
            }
            if (s->active && !s->over &&
                (s->has_val || lnv_anim_state(ui->anim_driver, s->anim) != LNV_ANIM_STATE_FINISHED)) {
                return true;
            }
        }
        idx = s->next_node_slot;
    }
    return false;
}

/* What the animation begins with is shown at once: the step of this frame may be over, and the frame would have the value
 * without any animation (KI-2010). */
static void lnv_uianim_show_first_(LnvUi *ui, LnvUiAnimSlot_ *slot, const LnvUiPropEntry_ *pe)
{
    LnvAnimValue av;
    LnvValue val;
    if (!lnv_anim_peek_(ui->anim_driver, slot->anim, &av)) return;
    val = lnv_uianim_value_at_(slot, pe, &av);
    if (slot->lists != NULL) lnv_uifx_anim_step_(slot->lists, val.u.f, &slot->current_val);
    else if (lnv_uival_copy_in_(ui, &val, &slot->current_val) != LNV_OK) return;
    slot->has_val = true;
}

/* `lists`, or NULL, belongs to the animation then, with the items of `list_val`; if starting fails, still to the caller.
 * `wide`: from lnv_uianim_wide_ends_, or NULL. */
static LnvResult lnv_uianim_start_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe, LnvLengthUnit len_unit,
                                   const LnvAnimDesc *desc, bool transition, LnvUiFxAnim_ *lists,
                                   const LnvUiStoredVal_ *list_val, const LnvUiWideEnds_ *wide, LnvAnim *out_anim)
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
    slot->is_transition = transition;
    if (wide != NULL) {
        slot->has_wide = true;
        slot->wide = *wide;
    }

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
    lnv_uianim_replace_existing_(ui, n->self_handle, pe->id, !transition, slot_idx);
    lnv_uiprop_refresh_hot_prop_(ui, n, pe);
    if (out_anim != NULL) *out_anim = handle;
    return LNV_OK;
}

/* An animation of Shadows or Filters. LNV_ERR_UNSUPPORTED: there is nothing between the two. */
static LnvResult lnv_uianim_start_lists_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe, const LnvValue *from,
                                         const LnvValue *to, LnvAnimDesc *d, bool transition, LnvAnim *out_anim)
{
    LnvUiFxAnim_ *lists;
    LnvUiStoredVal_ val;
    LnvResult r = lnv_uifx_anim_create_(ui, from, to, &lists, &val);
    if (r != LNV_OK) return r;
    d->from = lnv_anim_value_f32(0.0f);
    d->to = lnv_anim_value_f32(1.0f);
    r = lnv_uianim_start_(ui, n, pe, LNV_UNIT_DP, d, transition, lists, &val, NULL, out_anim);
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
    LnvUiWideEnds_ wide;
    bool has_wide = false;
    bool lists = pe->type == LNV_VALUE_SHADOWS || pe->type == LNV_VALUE_FILTERS;
    bool keep_reduced = (pe->type == LNV_VALUE_COLOR || pe->type == LNV_VALUE_BRUSH || pe->id == LNV_PROP_OPACITY);

    if (ui->anim_driver == NULL || duration_ns <= 0) return;
    /* Never clobber an explicit user animation started via lnv_node_animate. */
    if (lnv_uianim_has_explicit_anim_(ui, n, pe->id)) return;
    if (ui->machines != NULL && ui->machines->hooks->restyle(ui, n, pe, duration_ns, &easing)) return;
    /* Under reduced motion, color, brush, and opacity transitions keep running; all others snap (RFC-0046 §7). */
    if (!keep_reduced && lnv_anim_driver_reduced_motion(ui->anim_driver)) {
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
        has_wide = lnv_uianim_wide_ends_(from_val, to_val, &av_from, &av_to, &wide);
    }
    if (lnv_ease_validate(&easing) != LNV_OK) easing = lnv_easing_preset(LNV_EASE_STANDARD);

    d.size = (uint32_t)sizeof(d);
    d.clock = LNV_ANIM_CLOCK_UI;
    d.duration_ns = duration_ns;
    d.easing = easing;
    d.fill_mode = LNV_ANIM_FILL_NONE;
    d.flags = LNV_ANIM_AUTO_DESTROY | (keep_reduced ? LNV_ANIM_ESSENTIAL : 0u);

    if (!lists) {
        (void)lnv_uianim_start_(ui, n, pe, u_to, &d, true, NULL, NULL, has_wide ? &wide : NULL, NULL);
    } else if (lnv_uianim_start_lists_(ui, n, pe, from_val, to_val, &d, true, NULL) != LNV_OK) {
        lnv_uianim_cancel_transition_(ui, n->self_handle, pe->id);   /* show the end, not the old way */
    }
}

/* An animation has begun: `changed` tells whether the property has another value by that. */
static void lnv_uianim_started_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe, bool changed)
{
    if (!changed) {
        lnv_uiprop_mark_changed_(ui, n, pe);
        return;
    }
    (void)lnv_uiprop_notify_change_(ui, n, pe);
    lnv_ui_flush_deferred_destroys_(ui);
}

static bool lnv_uianim_is_now_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *pe, const LnvValue *was)
{
    LnvValue now;
    (void)lnv_uiprop_eval_(ui, n, pe, &now);
    return lnv_uival_pub_equals_(was, &now);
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
    lnv_uianim_record_(ui, n, pe);
    r = lnv_uianim_start_(ui, n, pe, len_unit, desc, false, NULL, NULL, NULL, out_anim);
    if (r == LNV_OK) lnv_uianim_started_(ui, n, pe, !lnv_uianim_is_now_(ui, n, pe, &cur));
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
    LnvUiWideEnds_ wide;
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
    if (r != LNV_OK) return lnv_uival_refuse_(ui, r, "lnv_node_animate_to: the target", pe, to);

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.clock = LNV_ANIM_CLOCK_UI;
    d.duration_ns = duration_ns;
    d.easing = easing;
    d.fill_mode = LNV_ANIM_FILL_NONE;

    r = lnv_node_get(ui, node, prop, &cur);
    if (r != LNV_OK) return r;
    if (pe->type == LNV_VALUE_SHADOWS || pe->type == LNV_VALUE_FILTERS) {
        LnvUiStoredVal_ was; /* `cur` may be the list of the animation whose place this one takes */
        bool changed;
        memset(&was, 0, sizeof(was));
        r = lnv_uival_copy_in_(ui, &cur, &was);
        if (r != LNV_OK) return r;
        lnv_uianim_record_(ui, n, pe);
        r = lnv_uianim_start_lists_(ui, n, pe, &cur, to, &d, false, out_anim);
        if (r == LNV_ERR_UNSUPPORTED) { /* nothing in between: the end is there at once, for as long as was asked */
            r = lnv_uianim_start_lists_(ui, n, pe, to, to, &d, false, out_anim);
        }
        lnv_uival_materialize_(ui, &was, &cur);
        changed = r == LNV_OK && !lnv_uianim_is_now_(ui, n, pe, &cur);
        lnv_uival_free_(ui, &was);
        if (r == LNV_OK) lnv_uianim_started_(ui, n, pe, changed);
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
    lnv_uianim_record_(ui, n, pe);
    r = lnv_uianim_start_(ui, n, pe, to_unit, &d, false, NULL, NULL, lnv_uianim_wide_ends_(&cur, to, &from_av, &to_av, &wide) ? &wide : NULL, out_anim);
    if (r == LNV_OK) lnv_uianim_started_(ui, n, pe, !lnv_uianim_is_now_(ui, n, pe, &cur));
    return r;
}
