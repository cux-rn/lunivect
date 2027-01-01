/*
 * Lunivect UI - compact per-node property storage, 8-layer resolution, hot fixed caches,
 * and typed shorthands (T2-UI-01, RFC-0011 §4).
 * SPDX-License-Identifier: MIT
 *
 * Storage model:
 * - Per-node sparse array `own_props` stores ONLY LOCAL and BINDING layers (one slot with
 *   source tag + write sequence; allocated lazily, initial cap 2).
 * - Animation values live in `ui->anim_slots` (nodes only carry `anim_count`).
 * - Style values live in shared immutable `LnvUiStyleSet_` entries referencing compiled themes
 *   (zero copy per node).
 * - Inherited values are NEVER copied into descendant slots; lookups walk the ancestor chain,
 *   while hot inherited typography & hot layout fields are cached directly on `LnvUiNode_`.
 */
#include "ui_internal.h"

#include <string.h>

static uint32_t lnv_uiprop_dirty_from_flags_(LnvPropFlags flags)
{
    uint32_t d = 0u;
    if (flags & LNV_PROP_AFFECTS_MEASURE) d |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE;
    if (flags & LNV_PROP_AFFECTS_ARRANGE) d |= LNV_UI_DIRTY_ARRANGE;
    if (flags & LNV_PROP_AFFECTS_RENDER) d |= LNV_UI_DIRTY_RENDER;
    if (flags & LNV_PROP_AFFECTS_SEMANTICS) d |= LNV_UI_DIRTY_SEMANTICS;
    if (flags & LNV_PROP_INHERITS) d |= LNV_UI_DIRTY_INHERIT;
    return d;
}

/* What has to be done again when this property is another one. */
static LNV_UI_NOINLINE_ uint32_t lnv_uiprop_marks_(LnvUi *ui, const LnvUiPropEntry_ *prop)
{
    const LnvPropId id = prop->id;
    /* These change what is under the pointer, and nothing is laid out for them. */
    if (id == LNV_PROP_TRANSFORM || id == LNV_PROP_TRANSFORM_ORIGIN || id == LNV_PROP_CLIP || id == LNV_PROP_Z_INDEX ||
        id == LNV_PROP_HIT_TEST_VISIBLE || (id >= LNV_PROP_ROTATE_X && id <= LNV_PROP_PERSPECTIVE) ||
        (id >= LNV_PROP_TRANSLATE_X && id <= LNV_PROP_SCALE)) {
        ui->cursor_stale = true;
    }
    return lnv_uiprop_dirty_from_flags_(prop->flags) | (id == LNV_PROP_ENABLED ? LNV_UI_DIRTY_STYLE : 0u);
}

static LnvUiOwnPropSlot_ *lnv_uiprop_find_own_(const LnvUiNode_ *n, LnvPropId prop_id)
{
    uint32_t lo = 0u, hi = (uint32_t)n->own_prop_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        LnvPropId mid_id = n->own_props[mid].prop_id;
        if (mid_id == prop_id) return &n->own_props[mid];
        if (mid_id < prop_id) lo = mid + 1u;
        else hi = mid;
    }
    return NULL;
}

bool lnv_uiprop_has_own_(const LnvUiNode_ *n, LnvPropId prop_id)
{
    return n->own_prop_count > 0u && lnv_uiprop_find_own_(n, prop_id) != NULL;
}

static LnvUiOwnPropSlot_ *lnv_uiprop_get_or_create_own_(LnvUi *ui, LnvUiNode_ *n, LnvPropId prop_id)
{
    uint32_t lo = 0u, hi = (uint32_t)n->own_prop_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        LnvPropId mid_id = n->own_props[mid].prop_id;
        if (mid_id == prop_id) return &n->own_props[mid];
        if (mid_id < prop_id) lo = mid + 1u;
        else hi = mid;
    }
    if (n->own_prop_count >= n->own_prop_cap) {
        uint32_t new_cap = n->own_prop_cap == 0u ? 2u : (uint32_t)n->own_prop_cap * 2u;
        size_t old_bytes = (size_t)n->own_prop_cap * sizeof(LnvUiOwnPropSlot_);
        size_t new_bytes;
        LnvUiOwnPropSlot_ *np;
        if (new_cap > 0xFFFFu || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvUiOwnPropSlot_), &new_bytes)) {
            return NULL;
        }
        np = (LnvUiOwnPropSlot_ *)lnv_realloc(ui->alloc, n->own_props, old_bytes, new_bytes,
                                              LNV_ALIGNOF(LnvUiOwnPropSlot_));
        if (np == NULL) return NULL;
        n->own_props = np;
        n->own_prop_cap = (uint16_t)new_cap;
    }
    if (lo < (uint32_t)n->own_prop_count) {
        memmove(&n->own_props[lo + 1u], &n->own_props[lo],
                (size_t)((uint32_t)n->own_prop_count - lo) * sizeof(LnvUiOwnPropSlot_));
    }
    memset(&n->own_props[lo], 0, sizeof(LnvUiOwnPropSlot_));
    n->own_props[lo].prop_id = prop_id;
    n->own_prop_count++;
    return &n->own_props[lo];
}

const LnvUiStylePropEntry_ *lnv_uistyle_set_find_(const LnvUiStyleSet_ *ss, LnvPropId prop_id)
{
    uint32_t lo, hi;
    if (ss == NULL || ss->entry_count == 0u) return NULL;
    lo = 0u;
    hi = ss->entry_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        LnvPropId mid_id = ss->entries[mid].prop_id;
        if (mid_id == prop_id) return &ss->entries[mid];
        if (mid_id < prop_id) lo = mid + 1u;
        else hi = mid;
    }
    return NULL;
}

bool lnv_uiprop_is_applicable_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop)
{
    if (lnv_uireg_class_has_prop_(ui, n->class_slot, prop->id)) return true;
    /* Inheritable and attached properties may be set on any node (RFC-0011 §4.2, PR #97). */
    if ((prop->flags & (LNV_PROP_INHERITS | LNV_PROP_ATTACHED)) != 0u) return true;
    return false;
}

/* Look up non-inherited layers on a single node: ANIMATION > MACHINE > LOCAL/BINDING > STYLE_SET. */
static const LnvUiStoredVal_ *lnv_uiprop_find_non_inherited_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id,
                                                             bool include_anim, LnvValueSource *out_source)
{
    if (include_anim && n->first_anim_slot != LNV_UI_ANIM_SLOT_NONE) {
        LnvValueSource moved_by;
        const LnvUiStoredVal_ *av = lnv_uianim_find_val_(ui, n, prop_id, &moved_by);
        if (av != NULL) {
            if (out_source != NULL) *out_source = moved_by;
            return av;
        }
    }
    if (n->own_prop_count > 0u) {
        const LnvUiOwnPropSlot_ *os = lnv_uiprop_find_own_(n, prop_id);
        if (os != NULL) {
            if (out_source != NULL) *out_source = (LnvValueSource)os->source;
            return &os->value;
        }
    }
    if (n->style_set != NULL) {
        const LnvUiStylePropEntry_ *se = lnv_uistyle_set_find_(n->style_set, prop_id);
        if (se != NULL && se->val != NULL) {
            if (out_source != NULL) *out_source = se->source;
            return se->val;
        }
    }
    return NULL;
}

static void lnv_uiprop_get_effective_ex_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop,
                                         bool own_anim, bool include_anim, LnvValue *out_value, LnvValueSource *out_source)
{
    LnvValueSource src = LNV_SOURCE_DEFAULT;
    const LnvUiStoredVal_ *sv = lnv_uiprop_find_non_inherited_(ui, n, prop->id, own_anim, &src);
    if (sv != NULL) {
        if (out_source != NULL) *out_source = src;
        lnv_uival_materialize_(ui, sv, out_value);
        return;
    }
    if ((prop->flags & LNV_PROP_INHERITS) != 0u) {
        LnvNode anc_h = n->parent;
        uint32_t guard = 0u;
        if (anc_h.id == 0u && (n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            anc_h = lnv_uipop_inherit_parent_(ui, n->self_handle);
        }
        while (anc_h.id != 0u && guard++ <= LNV_UI_MAX_DEPTH) {
            const LnvUiNode_ *anc = lnv_ui_get_node_(ui, anc_h);
            LnvValueSource asrc = LNV_SOURCE_DEFAULT;
            if (anc == NULL) break;
            sv = lnv_uiprop_find_non_inherited_(ui, anc, prop->id, include_anim, &asrc);
            if (sv != NULL) {
                if (out_source != NULL) *out_source = LNV_SOURCE_INHERITED;
                lnv_uival_materialize_(ui, sv, out_value);
                return;
            }
            anc_h = anc->parent;
            if (anc_h.id == 0u && (anc->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
                anc_h = lnv_uipop_inherit_parent_(ui, anc->self_handle);
            }
        }
    }
    if (out_source != NULL) *out_source = LNV_SOURCE_DEFAULT;
    {
        uint32_t cslot = n->class_slot;
        while (cslot != UINT32_MAX) {
            const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, cslot);
            uint32_t k;
            if (cls == NULL) break;
            for (k = 0u; k < cls->prop_default_count; ++k) {
                if (cls->prop_defaults[k].prop_id == prop->id) {
                    lnv_uival_materialize_(ui, &cls->prop_defaults[k].value, out_value);
                    return;
                }
            }
            cslot = cls->base_slot;
        }
    }
    lnv_uival_materialize_(ui, &prop->default_val, out_value);
    if (prop->id == LNV_PROP_FOCUSABLE && out_value->type == LNV_VALUE_BOOL) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        if (cls != NULL) out_value->u.b = cls->focusable;
    }
}

LnvValueSource lnv_uiprop_eval_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValue *out_value)
{
    LnvValueSource src = LNV_SOURCE_DEFAULT;
    lnv_uiprop_get_effective_ex_(ui, n, prop, true, true, out_value, &src);
    return src;
}

LnvValueSource lnv_uiprop_eval_below_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValue *out_value)
{
    LnvValueSource src = LNV_SOURCE_DEFAULT;
    lnv_uiprop_get_effective_ex_(ui, n, prop, false, true, out_value, &src);
    return src;
}

LnvValueSource lnv_uiprop_eval_base_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop,
                                     LnvValue *out_value)
{
    LnvValueSource src = LNV_SOURCE_DEFAULT;
    lnv_uiprop_get_effective_ex_(ui, n, prop, false, false, out_value, &src);
    return src;
}

/* ==== Hot Fixed Layout & Inherited Caches (RFC-0011 §4.3) ==================================== */

static void lnv_uiprop_set_cached_str_(LnvUi *ui, uint32_t *dst_id, uint32_t new_id)
{
    if (*dst_id == new_id) return;
    lnv_uival_str_retain_(&ui->strings, new_id);
    lnv_uival_str_release_(&ui->strings, *dst_id);
    *dst_id = new_id;
}

static void lnv_uiprop_set_text_ext_(LnvUi *ui, LnvUiNode_ *n, uint16_t new_ext)
{
    if (n->layout_cache.text_ext == new_ext) return;
    lnv_uitext_ext_retain_(ui, new_ext);
    lnv_uitext_ext_release_(ui, n->layout_cache.text_ext);
    n->layout_cache.text_ext = new_ext;
}

void lnv_uiprop_node_init_(LnvUi *ui, LnvUiNode_ *n)
{
    LNV_UNUSED(ui);
    n->first_anim_slot = LNV_UI_ANIM_SLOT_NONE;
    n->layout_cache.width = lnv_length_auto();
    n->layout_cache.height = lnv_length_auto();
    n->layout_cache.min_width = lnv_length_dp(0.0f);
    n->layout_cache.min_height = lnv_length_dp(0.0f);
    n->layout_cache.max_width = lnv_length_auto();
    n->layout_cache.max_height = lnv_length_auto();
    n->layout_cache.margin = lnv_thickness_all(0.0f);
    n->layout_cache.inset = lnv_thickness_all(0.0f);
    n->layout_cache.h_align = 0u;      /* stretch */
    n->layout_cache.v_align = 0u;      /* stretch */
    n->layout_cache.visibility = 0u;   /* visible */
    n->layout_cache.direction = 1u;    /* ltr */
    n->layout_cache.flags = LNV_UI_HOT_FLAG_ENABLED | LNV_UI_HOT_FLAG_HIT_TEST | LNV_UI_HOT_FLAG_MIRROR;
    n->layout_cache.sticky = 0u;
    n->layout_cache.z_index = 0;
    n->layout_cache.text_ext = LNV_UI_TEXT_EXT_NONE;

    n->inherit_cache.foreground = lnv_color8(26u, 29u, 33u, 255u);
    n->inherit_cache.font_size = 14.0f * ui->font_scale;
    n->inherit_cache.font_family_str = 0u;
    n->inherit_cache.lang_str = 0u;
    n->inherit_cache.font_weight = 400;
    n->inherit_cache.font_style = 0u;
    n->inherit_cache.flags_ = 0u;
}

void lnv_uiprop_node_destroy_(LnvUi *ui, LnvUiNode_ *n)
{
    uint32_t i;
    lnv_uival_str_release_(&ui->strings, n->inherit_cache.font_family_str);
    lnv_uival_str_release_(&ui->strings, n->inherit_cache.lang_str);
    n->inherit_cache.font_family_str = 0u;
    n->inherit_cache.lang_str = 0u;
    lnv_uiprop_set_text_ext_(ui, n, LNV_UI_TEXT_EXT_NONE);

    if (n->own_props != NULL) {
        for (i = 0u; i < (uint32_t)n->own_prop_count; ++i) {
            lnv_uival_free_(ui, &n->own_props[i].value);
        }
        lnv_free(ui->alloc, n->own_props, (size_t)n->own_prop_cap * sizeof(LnvUiOwnPropSlot_),
                 LNV_ALIGNOF(LnvUiOwnPropSlot_));
        n->own_props = NULL;
        n->own_prop_count = 0u;
        n->own_prop_cap = 0u;
    }
    n->style_set = NULL;
}

static const LnvUiStoredVal_ *lnv_uiprop_find_class_default_(const LnvUi *ui, const LnvUiNode_ *n,
                                                             LnvPropId prop_id)
{
    uint32_t cslot = n->class_slot;
    uint32_t guard = 0u;
    while (cslot != UINT32_MAX && guard++ < LNV_UI_MAX_CLASS_LEVELS) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, cslot);
        uint32_t k;
        if (cls == NULL) break;
        for (k = 0u; k < cls->prop_default_count; ++k) {
            if (cls->prop_defaults[k].prop_id == prop_id) return &cls->prop_defaults[k].value;
        }
        cslot = cls->base_slot;
    }
    return NULL;
}

static bool lnv_uiprop_class_has_any_default_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t cslot = n->class_slot;
    uint32_t guard = 0u;
    while (cslot != UINT32_MAX && guard++ < LNV_UI_MAX_CLASS_LEVELS) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, cslot);
        if (cls == NULL) break;
        if (cls->prop_default_count > 0u) return true;
        cslot = cls->base_slot;
    }
    return false;
}

static const LnvUiStoredVal_ *lnv_uiprop_find_with_class_default_(const LnvUi *ui, const LnvUiNode_ *n,
                                                                  LnvPropId prop_id, bool has_override,
                                                                  bool has_cls_def)
{
    const LnvUiStoredVal_ *sv = has_override ? lnv_uiprop_find_non_inherited_(ui, n, prop_id, true, NULL) : NULL;
    if (sv != NULL) return sv;
    return has_cls_def ? lnv_uiprop_find_class_default_(ui, n, prop_id) : NULL;
}

/* Compact check for any non-default RFC-0046 motion property (IDs 200..208) without bloating non-motion binaries. */
static LNV_UI_NOINLINE_ bool lnv_uiprop_has_motion_(LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t i;
    for (i = 0u; i < n->own_prop_count; ++i) {
        LnvPropId id = n->own_props[i].prop_id;
        if (id >= LNV_PROP_ENTER_MOTION && id <= LNV_PROP_MOTION_STAGGER) {
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
            if (pe != NULL && !lnv_uival_equals_(&n->own_props[i].value, &pe->default_val)) {
                ui->motion_props_used = true;
                return true;
            }
        }
    }
    if (n->style_set != NULL) {
        for (i = 0u; i < n->style_set->entry_count; ++i) {
            LnvPropId id = n->style_set->entries[i].prop_id;
            if (id >= LNV_PROP_ENTER_MOTION && id <= LNV_PROP_MOTION_STAGGER &&
                n->style_set->entries[i].val != NULL && lnv_uiprop_find_own_(n, id) == NULL) {
                const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
                if (pe != NULL && !lnv_uival_equals_(n->style_set->entries[i].val, &pe->default_val)) {
                    ui->motion_props_used = true;
                    return true;
                }
            }
        }
    }
    return false;
}

/* LNV_UI_INHERIT_FLAG_MOVED_, so that a node without any of the four costs nothing when it is drawn. */
static LNV_UI_NOINLINE_ void lnv_uiprop_refresh_moved_(const LnvUi *ui, LnvUiNode_ *n, bool has_cls_def)
{
    LnvPropId id;
    n->inherit_cache.flags_ &= (uint8_t)(0xFFu ^ LNV_UI_INHERIT_FLAG_MOVED_);
    for (id = LNV_PROP_TRANSLATE_X; id <= LNV_PROP_SCALE; ++id) {
        if (lnv_uiprop_find_with_class_default_(ui, n, id, true, has_cls_def) != NULL) {
            n->inherit_cache.flags_ |= LNV_UI_INHERIT_FLAG_MOVED_;
            return;
        }
    }
}

static LnvValue lnv_uiprop_now_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    LnvValue v;
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, id);
    memset(&v, 0, sizeof(v));
    if (p != NULL) (void)lnv_uiprop_eval_(ui, n, p, &v);
    return v;
}

static bool lnv_uiprop_is_identity_(const LnvMat3 *m)
{
    return m->m[0] == 1.0f && m->m[1] == 0.0f && m->m[3] == 0.0f && m->m[4] == 1.0f && m->m[6] == 0.0f && m->m[7] == 0.0f;
}

bool lnv_uiprop_own_xform_(const LnvUi *ui, const LnvUiNode_ *n, LnvMat3 *out_m, LnvVec2 *out_origin)
{
    const bool moved = (n->inherit_cache.flags_ & LNV_UI_INHERIT_FLAG_MOVED_) != 0u;
    LnvMat3 m = lnv_mat3_identity();
    LnvValue v;
    if (!moved && n->first_anim_slot == LNV_UI_ANIM_SLOT_NONE && n->own_prop_count == 0u && n->style_set == NULL) return false;
    v = lnv_uiprop_now_(ui, n, LNV_PROP_TRANSFORM);
    if (v.type == LNV_VALUE_TRANSFORM) m = v.u.transform;
    if (moved) {
        float f[4];
        uint32_t i;
        for (i = 0u; i < 4u; ++i) f[i] = lnv_uiprop_now_(ui, n, LNV_PROP_TRANSLATE_X + i).u.f;
        if (f[3] != 1.0f) m = lnv_mat3_mul(lnv_mat3_scale(f[3], f[3]), m);
        if (f[2] != 0.0f) m = lnv_mat3_mul(lnv_mat3_rotate(f[2] * (3.14159265358979f / 180.0f)), m);
        m.m[6] += f[0];
        m.m[7] += f[1];
    }
    if (lnv_uiprop_is_identity_(&m)) return false;
    v = lnv_uiprop_now_(ui, n, LNV_PROP_TRANSFORM_ORIGIN);
    *out_m = m;
    *out_origin = v.type == LNV_VALUE_POINT ? v.u.vec2 : lnv_vec2(0.5f, 0.5f);
    return true;
}

void lnv_uiprop_refresh_node_caches_(LnvUi *ui, LnvUiNode_ *n, const LnvUiNode_ *parent)
{
    const LnvUiStoredVal_ *sv;
    uint8_t old_dir = n->layout_cache.direction;
    uint8_t flags = LNV_UI_HOT_FLAG_ENABLED | LNV_UI_HOT_FLAG_HIT_TEST | LNV_UI_HOT_FLAG_MIRROR;
    bool has_any_override = (n->first_anim_slot != LNV_UI_ANIM_SLOT_NONE || n->own_prop_count > 0u || n->style_set != NULL);
    bool has_cls_def = lnv_uiprop_class_has_any_default_(ui, n);

    /* Hot layout fields. */
    if (!has_any_override && !has_cls_def) {
        uint8_t old_vis = n->layout_cache.visibility;
        n->layout_cache.width = lnv_length_auto();
        n->layout_cache.height = lnv_length_auto();
        n->layout_cache.min_width = lnv_length_dp(0.0f);
        n->layout_cache.min_height = lnv_length_dp(0.0f);
        n->layout_cache.max_width = lnv_length_auto();
        n->layout_cache.max_height = lnv_length_auto();
        n->layout_cache.margin = lnv_thickness_all(0.0f);
        n->layout_cache.inset = lnv_thickness_all(0.0f);
        n->inherit_cache.flags_ &= (uint8_t)(0xFFu ^ (LNV_UI_INHERIT_FLAG_BORDER_ | LNV_UI_INHERIT_FLAG_MOVED_));
        n->layout_cache.h_align = 0u;
        n->layout_cache.v_align = 0u;
        n->layout_cache.visibility = 0u;
        n->layout_cache.direction = parent != NULL ? parent->layout_cache.direction : 1u;
        n->layout_cache.flags = flags;
        n->layout_cache.z_index = 0;
        lnv_uisticky_set_mode_(ui, n, 0u);
        if (ui->motion != NULL && old_vis != 0u) ui->motion->hooks->on_visibility(ui, n, old_vis, 0u);
    } else {
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_WIDTH, has_any_override, has_cls_def);
        n->layout_cache.width = (sv != NULL && sv->type == LNV_VALUE_LENGTH) ? sv->u.length : lnv_length_auto();

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_HEIGHT, has_any_override, has_cls_def);
        n->layout_cache.height = (sv != NULL && sv->type == LNV_VALUE_LENGTH) ? sv->u.length : lnv_length_auto();

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_MIN_WIDTH, has_any_override, has_cls_def);
        n->layout_cache.min_width = (sv != NULL && sv->type == LNV_VALUE_LENGTH) ? sv->u.length : lnv_length_dp(0.0f);

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_MIN_HEIGHT, has_any_override, has_cls_def);
        n->layout_cache.min_height = (sv != NULL && sv->type == LNV_VALUE_LENGTH) ? sv->u.length : lnv_length_dp(0.0f);

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_MAX_WIDTH, has_any_override, has_cls_def);
        n->layout_cache.max_width = (sv != NULL && sv->type == LNV_VALUE_LENGTH) ? sv->u.length : lnv_length_auto();

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_MAX_HEIGHT, has_any_override, has_cls_def);
        n->layout_cache.max_height = (sv != NULL && sv->type == LNV_VALUE_LENGTH) ? sv->u.length : lnv_length_auto();

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_MARGIN, has_any_override, has_cls_def);
        n->layout_cache.margin = (sv != NULL && sv->type == LNV_VALUE_THICKNESS) ? sv->u.thickness : lnv_thickness_all(0.0f);

        {
            const LnvUiStoredVal_ *sv_pad = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_PADDING, has_any_override, has_cls_def);
            const LnvUiStoredVal_ *sv_brd = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_BORDER_THICKNESS, has_any_override, has_cls_def);
            LnvThickness pad = (sv_pad != NULL && sv_pad->type == LNV_VALUE_THICKNESS) ? sv_pad->u.thickness : lnv_thickness_all(0.0f);
            LnvThickness brd = (sv_brd != NULL && sv_brd->type == LNV_VALUE_THICKNESS) ? sv_brd->u.thickness : lnv_thickness_all(0.0f);
            const bool has_b = brd.left > 0.0f || brd.top > 0.0f || brd.right > 0.0f || brd.bottom > 0.0f;
            const float scale = has_b ? lnv_ui_effective_content_scale_(ui, n->self_handle) : 1.0f;
            if (has_b) n->inherit_cache.flags_ |= LNV_UI_INHERIT_FLAG_BORDER_;
            else n->inherit_cache.flags_ &= (uint8_t)(0xFFu ^ LNV_UI_INHERIT_FLAG_BORDER_);
            n->layout_cache.inset.left = (pad.left > 0.0f ? pad.left : 0.0f) + lnv_uilay_snap_border_(brd.left, scale);
            n->layout_cache.inset.top = (pad.top > 0.0f ? pad.top : 0.0f) + lnv_uilay_snap_border_(brd.top, scale);
            n->layout_cache.inset.right = (pad.right > 0.0f ? pad.right : 0.0f) + lnv_uilay_snap_border_(brd.right, scale);
            n->layout_cache.inset.bottom = (pad.bottom > 0.0f ? pad.bottom : 0.0f) + lnv_uilay_snap_border_(brd.bottom, scale);
        }

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_H_ALIGN, has_any_override, has_cls_def);
        n->layout_cache.h_align = (sv != NULL && sv->type == LNV_VALUE_ENUM) ? (uint8_t)sv->u.bits : 0u;

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_V_ALIGN, has_any_override, has_cls_def);
        n->layout_cache.v_align = (sv != NULL && sv->type == LNV_VALUE_ENUM) ? (uint8_t)sv->u.bits : 0u;

        {
            uint8_t old_vis = n->layout_cache.visibility;
            sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_VISIBILITY, has_any_override, has_cls_def);
            n->layout_cache.visibility = (sv != NULL && sv->type == LNV_VALUE_ENUM) ? (uint8_t)sv->u.bits : 0u;
            if (ui->motion != NULL && old_vis != n->layout_cache.visibility) {
                ui->motion->hooks->on_visibility(ui, n, old_vis, n->layout_cache.visibility);
            }
        }

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_DIRECTION, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_ENUM && (sv->u.bits == 1u || sv->u.bits == 2u)) {
            n->layout_cache.direction = (uint8_t)sv->u.bits;
        } else {
            n->layout_cache.direction = parent != NULL ? parent->layout_cache.direction : 1u;
        }

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_ENABLED, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_BOOL && !sv->u.b) flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_ENABLED);
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_CLIP, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_BOOL && sv->u.b) flags |= LNV_UI_HOT_FLAG_CLIP;
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_HIT_TEST_VISIBLE, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_BOOL && !sv->u.b) flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_HIT_TEST);
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_MIRROR, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_BOOL && !sv->u.b) flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_MIRROR);
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_FILTER, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_FILTERS && sv->u.filters.count > 0u) flags |= LNV_UI_HOT_FLAG_FILTER;
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_BOX_SHADOW, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_SHADOWS && sv->u.shadows.count > 0u) flags |= LNV_UI_HOT_FLAG_SHADOW;
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_BACKDROP_FILTER, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_FILTERS && sv->u.filters.count > 0u) flags |= LNV_UI_HOT_FLAG_BACKDROP;
        if (has_any_override && lnv_uiprop_has_motion_(ui, n)) flags |= LNV_UI_HOT_FLAG_MOTION;
        n->layout_cache.flags = flags;
        lnv_uiprop_refresh_moved_(ui, n, has_cls_def);

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_Z_INDEX, has_any_override, has_cls_def);
        n->layout_cache.z_index = (sv != NULL && sv->type == LNV_VALUE_INT32) ? sv->u.i : 0;
        if (n->layout_cache.z_index != 0 && n->parent.id != 0u) {
            LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
            if (pn != NULL) pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
        }
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_STICKY, has_any_override, has_cls_def);
        lnv_uisticky_set_mode_(ui, n, sv != NULL && sv->type == LNV_VALUE_ENUM && sv->u.bits <= 2u ? sv->u.bits : 0u);
    }

    if (n->layout_cache.direction != old_dir) {
        /* Inherited direction changed on a descendant whose own slot may not resize: force re-arrange/render. */
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    }

    /* Hot inherited typography & foreground fields (inherited from parent cache in O(1), zero copy!). */
    if (!has_any_override && !has_cls_def && parent != NULL) {
        n->inherit_cache.foreground = parent->inherit_cache.foreground;
        n->inherit_cache.font_size = parent->inherit_cache.font_size;
        n->inherit_cache.font_weight = parent->inherit_cache.font_weight;
        n->inherit_cache.font_style = parent->inherit_cache.font_style;
        lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.font_family_str, parent->inherit_cache.font_family_str);
        lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.lang_str, parent->inherit_cache.lang_str);
        lnv_uiprop_set_text_ext_(ui, n, parent->layout_cache.text_ext);
    } else {
        const LnvUiStoredVal_ *sf;
        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_FOREGROUND, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_COLOR) n->inherit_cache.foreground = sv->u.color;
        else if (sv != NULL && sv->type == LNV_VALUE_COLOR_WIDE) n->inherit_cache.foreground = sv->u.wide.nearest;
        else if (parent != NULL) n->inherit_cache.foreground = parent->inherit_cache.foreground;
        else n->inherit_cache.foreground = lnv_color8(26u, 29u, 33u, 255u);

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_FONT_SIZE, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_FLOAT) n->inherit_cache.font_size = sv->u.f * ui->font_scale;
        else if (parent != NULL) n->inherit_cache.font_size = parent->inherit_cache.font_size;
        else n->inherit_cache.font_size = 14.0f * ui->font_scale;

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_FONT_WEIGHT, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_INT32) n->inherit_cache.font_weight = (int16_t)sv->u.i;
        else if (parent != NULL) n->inherit_cache.font_weight = parent->inherit_cache.font_weight;
        else n->inherit_cache.font_weight = 400;

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_FONT_STYLE, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_ENUM) n->inherit_cache.font_style = (uint8_t)sv->u.bits;
        else if (parent != NULL) n->inherit_cache.font_style = parent->inherit_cache.font_style;
        else n->inherit_cache.font_style = 0u;

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_FONT_FAMILY, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_STRING) {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.font_family_str, sv->u.str_id);
        } else {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.font_family_str,
                                       parent != NULL ? parent->inherit_cache.font_family_str : 0u);
        }

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_LANG, has_any_override, has_cls_def);
        if (sv != NULL && sv->type == LNV_VALUE_STRING) {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.lang_str, sv->u.str_id);
        } else {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.lang_str,
                                       parent != NULL ? parent->inherit_cache.lang_str : 0u);
        }

        sv = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_LETTER_SPACING, has_any_override, has_cls_def);
        sf = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_FONT_FEATURES, has_any_override, has_cls_def);
        if (sv != NULL && sv->type != LNV_VALUE_FLOAT) sv = NULL;
        if (sf != NULL && sf->type != LNV_VALUE_STRING) sf = NULL;
        {
            uint16_t inherited = parent != NULL ? parent->layout_cache.text_ext : LNV_UI_TEXT_EXT_NONE;
            if ((sv == NULL && sf == NULL) || inherited == LNV_UI_TEXT_EXT_LOST) {
                lnv_uiprop_set_text_ext_(ui, n, inherited);
            } else {
                /* Without a value of its own, one of the two still comes from the parent. */
                const LnvUiTextExt_ *pe = inherited != LNV_UI_TEXT_EXT_NONE ? &ui->text_exts.entries[inherited] : NULL;
                float spacing = sv != NULL ? sv->u.f : (pe != NULL ? pe->letter_spacing : 0.0f);
                uint32_t features = sf != NULL ? sf->u.str_id : (pe != NULL ? pe->features_str : 0u);
                uint16_t ext = lnv_uitext_ext_acquire_(ui, spacing, features);
                lnv_uiprop_set_text_ext_(ui, n, ext);
                lnv_uitext_ext_release_(ui, ext);
            }
        }
    }
}

void lnv_uiprop_refresh_hot_prop_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop)
{
    LnvValue v;
    if (prop->id >= LNV_PROP_ENTER_MOTION && prop->id <= LNV_PROP_MOTION_STAGGER) {
        if (lnv_uiprop_has_motion_(ui, n)) n->layout_cache.flags |= LNV_UI_HOT_FLAG_MOTION;
        else n->layout_cache.flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_MOTION);
        return;
    }
    switch (prop->id) {
    case LNV_PROP_TRANSLATE_X:
    case LNV_PROP_TRANSLATE_Y:
    case LNV_PROP_ROTATE:
    case LNV_PROP_SCALE:
        lnv_uiprop_refresh_moved_(ui, n, lnv_uiprop_class_has_any_default_(ui, n));
        break;
    case LNV_PROP_WIDTH:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.width = v.u.length;
        break;
    case LNV_PROP_HEIGHT:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.height = v.u.length;
        break;
    case LNV_PROP_MIN_WIDTH:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.min_width = v.u.length;
        break;
    case LNV_PROP_MIN_HEIGHT:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.min_height = v.u.length;
        break;
    case LNV_PROP_MAX_WIDTH:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.max_width = v.u.length;
        break;
    case LNV_PROP_MAX_HEIGHT:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.max_height = v.u.length;
        break;
    case LNV_PROP_MARGIN:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.margin = v.u.thickness;
        break;
    case LNV_PROP_PADDING:
    case LNV_PROP_BORDER_THICKNESS: {
        bool has_cls_def = lnv_uiprop_class_has_any_default_(ui, n);
        const LnvUiStoredVal_ *sv_pad = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_PADDING, true, has_cls_def);
        const LnvUiStoredVal_ *sv_brd = lnv_uiprop_find_with_class_default_(ui, n, LNV_PROP_BORDER_THICKNESS, true, has_cls_def);
        LnvThickness pad = (sv_pad != NULL && sv_pad->type == LNV_VALUE_THICKNESS) ? sv_pad->u.thickness : lnv_thickness_all(0.0f);
        LnvThickness brd = (sv_brd != NULL && sv_brd->type == LNV_VALUE_THICKNESS) ? sv_brd->u.thickness : lnv_thickness_all(0.0f);
        const bool has_b = brd.left > 0.0f || brd.top > 0.0f || brd.right > 0.0f || brd.bottom > 0.0f;
        const float scale = has_b ? lnv_ui_effective_content_scale_(ui, n->self_handle) : 1.0f;
        if (has_b) n->inherit_cache.flags_ |= LNV_UI_INHERIT_FLAG_BORDER_;
        else n->inherit_cache.flags_ &= (uint8_t)(0xFFu ^ LNV_UI_INHERIT_FLAG_BORDER_);
        n->layout_cache.inset.left = (pad.left > 0.0f ? pad.left : 0.0f) + lnv_uilay_snap_border_(brd.left, scale);
        n->layout_cache.inset.top = (pad.top > 0.0f ? pad.top : 0.0f) + lnv_uilay_snap_border_(brd.top, scale);
        n->layout_cache.inset.right = (pad.right > 0.0f ? pad.right : 0.0f) + lnv_uilay_snap_border_(brd.right, scale);
        n->layout_cache.inset.bottom = (pad.bottom > 0.0f ? pad.bottom : 0.0f) + lnv_uilay_snap_border_(brd.bottom, scale);
        break;
    }
    case LNV_PROP_H_ALIGN:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.h_align = (uint8_t)v.u.bits;
        break;
    case LNV_PROP_V_ALIGN:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.v_align = (uint8_t)v.u.bits;
        break;
    case LNV_PROP_VISIBILITY: {
        uint8_t old_vis = n->layout_cache.visibility;
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.visibility = (uint8_t)v.u.bits;
        if (ui->motion != NULL && old_vis != n->layout_cache.visibility) {
            ui->motion->hooks->on_visibility(ui, n, old_vis, n->layout_cache.visibility);
        }
        break;
    }
    case LNV_PROP_DIRECTION: {
        LnvNode ph = n->parent;
        const LnvUiNode_ *pn;
        if (ph.id == 0u && (n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            ph = lnv_uipop_inherit_parent_(ui, n->self_handle);
        }
        pn = ph.id != 0u ? lnv_ui_get_node_(ui, ph) : NULL;
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.bits == 1u || v.u.bits == 2u) n->layout_cache.direction = (uint8_t)v.u.bits;
        else n->layout_cache.direction = pn != NULL ? pn->layout_cache.direction : 1u;
        break;
    }
    case LNV_PROP_ENABLED:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.b) n->layout_cache.flags |= LNV_UI_HOT_FLAG_ENABLED;
        else n->layout_cache.flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_ENABLED);
        break;
    case LNV_PROP_CLIP:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.b) n->layout_cache.flags |= LNV_UI_HOT_FLAG_CLIP;
        else n->layout_cache.flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_CLIP);
        break;
    case LNV_PROP_HIT_TEST_VISIBLE:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.b) n->layout_cache.flags |= LNV_UI_HOT_FLAG_HIT_TEST;
        else n->layout_cache.flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_HIT_TEST);
        break;
    case LNV_PROP_MIRROR:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.b) n->layout_cache.flags |= LNV_UI_HOT_FLAG_MIRROR;
        else n->layout_cache.flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_MIRROR);
        break;
    case LNV_PROP_FILTER:
    case LNV_PROP_BACKDROP_FILTER: {
        uint8_t bit = prop->id == LNV_PROP_FILTER ? LNV_UI_HOT_FLAG_FILTER : LNV_UI_HOT_FLAG_BACKDROP;
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.filters.count > 0u) n->layout_cache.flags |= bit;
        else n->layout_cache.flags &= (uint8_t)(0xFFu ^ bit);
        break;
    }
    case LNV_PROP_BOX_SHADOW:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.shadows.count > 0u) n->layout_cache.flags |= LNV_UI_HOT_FLAG_SHADOW;
        else n->layout_cache.flags &= (uint8_t)(0xFFu ^ LNV_UI_HOT_FLAG_SHADOW);
        break;
    case LNV_PROP_Z_INDEX:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->layout_cache.z_index = (v.type == LNV_VALUE_INT32) ? v.u.i : 0;
        if (n->layout_cache.z_index != 0 && n->parent.id != 0u) {
            LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
            if (pn != NULL) pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
        }
        break;
    case LNV_PROP_STICKY:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        lnv_uisticky_set_mode_(ui, n, v.type == LNV_VALUE_ENUM && v.u.bits <= 2u ? v.u.bits : 0u);
        break;
    case LNV_PROP_FOREGROUND:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->inherit_cache.foreground = lnv_uival_color8_(&v, n->inherit_cache.foreground);
        break;
    case LNV_PROP_FONT_SIZE:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->inherit_cache.font_size = v.u.f * ui->font_scale;
        break;
    case LNV_PROP_FONT_WEIGHT:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->inherit_cache.font_weight = (int16_t)v.u.i;
        break;
    case LNV_PROP_FONT_STYLE:
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        n->inherit_cache.font_style = (uint8_t)v.u.bits;
        break;
    case LNV_PROP_FONT_FAMILY: {
        uint32_t sid = 0u;
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.str.len > 0u && lnv_uival_intern_(&ui->strings, v.u.str.ptr, v.u.str.len, &sid) == LNV_OK) {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.font_family_str, sid);
            lnv_uival_str_release_(&ui->strings, sid);
        } else {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.font_family_str, 0u);
        }
        break;
    }
    case LNV_PROP_LANG: {
        uint32_t sid = 0u;
        (void)lnv_uiprop_eval_(ui, n, prop, &v);
        if (v.u.str.len > 0u && lnv_uival_intern_(&ui->strings, v.u.str.ptr, v.u.str.len, &sid) == LNV_OK) {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.lang_str, sid);
            lnv_uival_str_release_(&ui->strings, sid);
        } else {
            lnv_uiprop_set_cached_str_(ui, &n->inherit_cache.lang_str, 0u);
        }
        break;
    }
    case LNV_PROP_LETTER_SPACING:
    case LNV_PROP_FONT_FEATURES: {
        const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_LETTER_SPACING);
        const LnvUiPropEntry_ *pf = lnv_uireg_prop_by_id_(ui, LNV_PROP_FONT_FEATURES);
        LnvValue f;
        uint32_t sid = 0u;
        uint16_t ext = LNV_UI_TEXT_EXT_LOST;
        memset(&v, 0, sizeof(v));
        memset(&f, 0, sizeof(f));
        if (ps != NULL) (void)lnv_uiprop_eval_(ui, n, ps, &v);
        if (pf != NULL) (void)lnv_uiprop_eval_(ui, n, pf, &f);
        if (f.type != LNV_VALUE_STRING || f.u.str.len == 0u ||
            lnv_uival_intern_(&ui->strings, f.u.str.ptr, f.u.str.len, &sid) == LNV_OK) {
            ext = lnv_uitext_ext_acquire_(ui, v.type == LNV_VALUE_FLOAT ? v.u.f : 0.0f, sid);
            lnv_uival_str_release_(&ui->strings, sid);
        }
        lnv_uiprop_set_text_ext_(ui, n, ext);
        lnv_uitext_ext_release_(ui, ext);
        break;
    }
    default:
        break;
    }
}

void lnv_uiprop_refresh_borders_for_scale_(LnvUi *ui)
{
    const LnvUiPropEntry_ *p_brd = lnv_uireg_prop_by_id_(ui, LNV_PROP_BORDER_THICKNESS);
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    if (p_brd == NULL) return;
    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        LnvUiNode_ *n = (LnvUiNode_ *)payload;
        if (n != NULL && (n->inherit_cache.flags_ & LNV_UI_INHERIT_FLAG_BORDER_) != 0u) {
            lnv_uiprop_refresh_hot_prop_(ui, n, p_brd);
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        }
    }
}

/* ==== Mutation, Notifications & Inherited Reconciliation ===================================== */

/* First of the class that `cls` extends, then its own. Whoever refuses the value has the last word. `above`: how many classes extend
 * `cls` in this node. */
static void lnv_uiprop_tell_class_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassEntry_ *cls, uint32_t above, LnvPropId prop_id)
{
    if (cls->extends) {
        lnv_uiprop_tell_class_(ui, n, lnv_ui_extended_(ui, cls), above + 1u, prop_id);
        if ((cls->own_cb & LNV_UI_CB_(property_changed)) == 0u || ui->prop_refused != LNV_OK ||
            (n->flags & LNV_UI_NODE_FLAG_DESTROYING) != 0u) {
            return;
        }
    }
    if (above + 1u < n->layout.not_begun) return; /* `init` of a class below sets a property: this one has no state yet */
    if (cls->resolved_cb.property_changed != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(property_changed), &self);
        cls->resolved_cb.property_changed(&self, prop_id);
    }
}

/* Calls the widget's property_changed callback. Returns false if the callback destroyed the node: `n` is then a
   DESTROYING record that the next flush reclaims, and the caller must stop using it. This helper does not flush
   (its callers hold `n` and, in the style pass, the ancestors' records; ui_internal.h, re-entrancy rules). */
static bool lnv_uiprop_notify_widget_(LnvUi *ui, LnvUiNode_ *n, LnvPropId prop_id, LnvResult *out_refused)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (out_refused != NULL) *out_refused = LNV_OK;
    if (cls != NULL && cls->resolved_cb.property_changed != NULL) {
        const LnvResult outer = ui->prop_refused; /* a handler may set or clear properties in here */
        const LnvNode node = n->self_handle;
        ui->prop_refused = LNV_OK;
        ui->callback_depth++;
        lnv_uiprop_tell_class_(ui, n, cls, 0u, prop_id);
        ui->callback_depth--;
        if (out_refused != NULL) *out_refused = ui->prop_refused;
        ui->prop_refused = outer;
        return lnv_ui_get_node_(ui, node) != NULL;
    }
    return true;
}

void lnv_uiprop_mark_changed_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop)
{
    lnv_ui_mark_node_dirty_(ui, n, lnv_uiprop_marks_(ui, prop));
}

static LNV_UI_NOINLINE_ bool lnv_uiprop_notify_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, uint32_t done, LnvResult *out_refused)
{
    LnvNode node_h = n->self_handle;
    LnvPropId prop_id = prop->id;
    lnv_ui_mark_node_dirty_(ui, n, lnv_uiprop_marks_(ui, prop) & ~done);
    if (!lnv_uiprop_notify_widget_(ui, n, prop_id, out_refused)) return false;
    lnv_uisem_on_prop_changed_(ui, node_h, prop_id, false, 0u);
    return lnv_ui_get_node_(ui, node_h) != NULL;
}

bool lnv_uiprop_notify_change_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop)
{
    return lnv_uiprop_notify_(ui, n, prop, 0u, NULL);
}

bool lnv_uiprop_notify_styled_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop)
{
    const LnvNode node = n->self_handle;
    LnvResult refused = LNV_OK;
    const bool lives = lnv_uiprop_notify_(ui, n, prop, LNV_UI_DIRTY_INHERIT, &refused);
    if (lives && refused == LNV_ERR_OUT_OF_MEMORY) {
        n = lnv_ui_get_node_(ui, node);
        n->flags |= (uint16_t)LNV_UI_NODE_FLAG_TELL_STYLE;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_STYLE);
        ui->style_refused = refused;
    }
    return lives;
}

LnvResult lnv_ui_prop_as_set_(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out);

/* The value that has been set, where lnv_node_get tells what the widget has made of it: a TextArea cuts its text at
 * maxLength. After the user has typed it is what is there now, in both. */
LnvResult lnv_ui_prop_as_set_(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (n != NULL && prop == LNV_PROP_TEXT && n->widget_id == LNV_WIDGET_TEXT_AREA &&
        ui->text_area_prop_text_stale != NULL && !ui->text_area_prop_text_stale(ui, n)) {
        const LnvUiOwnPropSlot_ *slot = lnv_uiprop_find_own_(n, prop);
        if (slot != NULL) {
            lnv_uival_materialize_(ui, &slot->value, out);
            return LNV_OK;
        }
    }
    return lnv_node_get(ui, node, prop, out);
}

/* The widget has refused the value with the number `write_seq`: back to `old`, which it takes over; NULL: there was none. */
static void lnv_uiprop_take_back_(LnvUi *ui, LnvNode node, LnvPropId prop_id, uint32_t write_seq, LnvUiOwnPropSlot_ *old)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *prop = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvUiOwnPropSlot_ *slot = n != NULL ? lnv_uiprop_find_own_(n, prop_id) : NULL;
    if (slot == NULL || prop == NULL || slot->write_seq != write_seq) { /* a handler has set or cleared it since */
        if (old != NULL) lnv_uival_free_(ui, &old->value);
        return;
    }
    if (old == NULL) {
        (void)lnv_uiprop_clear_own_(ui, n, prop, false);
        return;
    }
    lnv_uival_free_(ui, &slot->value);
    *slot = *old;
    lnv_uiprop_refresh_hot_prop_(ui, n, prop);
}

LnvResult lnv_uiprop_set_own_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValueSource layer,
                              const LnvValue *val, bool notify_widget)
{
    LnvNode node_h = n->self_handle;
    LnvUiOwnPropSlot_ *slot;
    LnvUiStoredVal_ incoming;
    LnvResult r;
    bool existed;
    uint32_t old_sem_states = 0u;
    bool had_old_sem = false;
    LnvUiOwnPropSlot_ replaced; /* `val` may borrow from the old value: free it last */
    uint32_t write_seq;

    LnvPropId prop_id = prop->id;
    LnvValue brush;
    memset(&replaced, 0, sizeof(replaced));

    if (layer != LNV_SOURCE_LOCAL && layer != LNV_SOURCE_BINDING) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_uival_validate_(ui, prop, val);
    if (r != LNV_OK) return val == NULL ? r : lnv_uival_refuse_(ui, r, "the value", prop, val);
    if (val->type == LNV_VALUE_COLOR_WIDE && prop->type == LNV_VALUE_BRUSH) {
        brush = *val;
        lnv_uival_wide_to_brush_(&brush);
        val = &brush;
    }

    /* Fast-path equality check BEFORE deep copy (avoids temporary stop/track allocs on equal writes).
     * TextArea skips this check whenever the document changed after the last property write (RFC-0023 §11). */
    slot = lnv_uiprop_find_own_(n, prop_id);
    existed = (slot != NULL);
    {
        bool skip_eq = (n->widget_id == LNV_WIDGET_TEXT_AREA && prop_id == LNV_PROP_TEXT &&
                        ui->text_area_prop_text_stale != NULL &&
                        ui->text_area_prop_text_stale(ui, n));
        if (!skip_eq && existed && slot->source == (uint8_t)layer) {
            LnvValue cur_pub;
            lnv_uival_materialize_(ui, &slot->value, &cur_pub);
            if (lnv_uival_pub_equals_(&cur_pub, val)) return LNV_OK;
        }
    }

    if (prop_id == LNV_PROP_SCROLL_OFFSET) lnv_uiscroll_on_set_(ui, n, prop, val);
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u) {
        LnvValue old_eff;
        if (n->widget_id == LNV_WIDGET_TEXT_AREA && prop_id == LNV_PROP_TEXT) {
            /* Use the stored property slot (not the live gap-buffer snapshot) as old_value so
             * TextArea write-back records the actual previous LNV_PROP_TEXT value (RFC-0023 §11). */
            if (existed) {
                lnv_uival_materialize_(ui, &slot->value, &old_eff);
            } else {
                lnv_uival_materialize_(ui, &prop->default_val, &old_eff);
            }
        } else {
            (void)lnv_uiprop_eval_(ui, n, prop, &old_eff);
        }
        lnv_uiev_record_prop_change_(ui, node_h, prop_id, &old_eff);
    }
    if (lnv_uisem_is_state_prop_(prop_id)) {
        had_old_sem = lnv_uisem_capture_states_(ui, node_h, &old_sem_states);
        /* Semantics callback may destroy `n`, reallocate `ui->nodes`/`ui->props`, or mutate `n->own_props`. */
        n = lnv_ui_get_node_(ui, node_h);
        prop = lnv_uireg_prop_by_id_(ui, prop_id);
        if (n == NULL || prop == NULL) return LNV_OK;
        slot = lnv_uiprop_find_own_(n, prop_id);
        existed = (slot != NULL);
    }

    memset(&incoming, 0, sizeof(incoming));
    r = lnv_uival_copy_in_(ui, val, &incoming);
    if (r != LNV_OK) return r;

    if (!existed) {
        slot = lnv_uiprop_get_or_create_own_(ui, n, prop_id);
        if (slot == NULL) {
            lnv_uival_free_(ui, &incoming);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    } else {
        replaced = *slot;
    }

    slot->value = incoming;
    slot->source = (uint8_t)layer;
    slot->write_seq = write_seq = ++ui->write_seq;
    if (prop_id == LNV_PROP_ACCESSIBLE_HIDDEN && incoming.type == LNV_VALUE_ENUM &&
        incoming.u.bits != LNV_PROP_ACCESSIBLE_HIDDEN_NONE) {
        ui->sem_any_hidden = true;
    }
    lnv_uiprop_refresh_hot_prop_(ui, n, prop);

    lnv_ui_mark_node_dirty_(ui, n, lnv_uiprop_marks_(ui, prop));
    /* property_changed and semantics callbacks may destroy the node or grow tables: look `n` up by handle. */
    if (notify_widget) {
        if (!lnv_uiprop_notify_widget_(ui, n, prop_id, &r)) {
            lnv_uival_free_(ui, &replaced.value);
            return LNV_OK;
        }
        if (r != LNV_OK) {
            lnv_uiprop_take_back_(ui, node_h, prop_id, write_seq, existed ? &replaced : NULL);
            return r;
        }
    }
    lnv_uisem_on_prop_changed_(ui, node_h, prop_id, had_old_sem, old_sem_states);
    n = lnv_ui_get_node_(ui, node_h);
    if (n != NULL && !(ui->binding_apply_node.id == node_h.id && ui->binding_apply_prop == prop_id) &&
        layer == LNV_SOURCE_LOCAL &&
        (n->flags & LNV_UI_NODE_FLAG_HAS_BINDING) != 0u) {
        /* RFC-0011 §9 Rule 1 (KI-363): write back the current property value, not the raw incoming
         * argument; if property_changed overwrote this property, that inner write already pushed it.
         * Retain an interned string across model->set so mutating the widget cannot free it early. */
        const LnvUiOwnPropSlot_ *cur_slot = lnv_uiprop_find_own_(n, prop_id);
        if (cur_slot != NULL && cur_slot->write_seq == write_seq) {
            uint32_t hold_str = (cur_slot->value.type == LNV_VALUE_STRING) ? cur_slot->value.u.str_id : 0u;
            LnvValue cur_val;
            const LnvValue *wb_val = val;
            if (hold_str != 0u) {
                lnv_uival_str_retain_(&ui->strings, hold_str);
                lnv_uival_materialize_(ui, &cur_slot->value, &cur_val);
                wb_val = &cur_val;
            }
            lnv_uibind_on_prop_set_(ui, node_h, prop_id, wb_val);
            if (hold_str != 0u) lnv_uival_str_release_(&ui->strings, hold_str);
        }
    }
    lnv_uival_free_(ui, &replaced.value);
    if (prop_id == LNV_PROP_ENABLED && notify_widget && ui->popups.count > 0u) {
        lnv_uipop_close_disabled_anchors_(ui);
    }
    return LNV_OK;
}

/* The widget has refused to be without `removed`. A binding is cancelled by now. */
static void lnv_uiprop_put_back_(LnvUi *ui, LnvNode node, LnvPropId prop_id, LnvUiOwnPropSlot_ *removed)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiPropEntry_ *prop = lnv_uireg_prop_by_id_(ui, prop_id);
    LnvUiOwnPropSlot_ *slot = NULL;
    if (n != NULL && prop != NULL && lnv_uiprop_find_own_(n, prop_id) == NULL) {
        slot = lnv_uiprop_get_or_create_own_(ui, n, prop_id); /* where it has been: nothing to allocate */
    }
    if (slot == NULL) { /* a handler has set it since */
        lnv_uival_free_(ui, &removed->value);
        return;
    }
    *slot = *removed;
    slot->source = (uint8_t)LNV_SOURCE_LOCAL;
    lnv_uiprop_refresh_hot_prop_(ui, n, prop);
}

LnvResult lnv_uiprop_clear_own_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, bool notify_widget)
{
    LnvNode node_h = n->self_handle;
    LnvPropId prop_id = prop->id;
    uint32_t lo = 0u, hi = (uint32_t)n->own_prop_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        LnvPropId mid_id = n->own_props[mid].prop_id;
        if (mid_id == prop_id) {
            uint32_t old_sem_states = 0u;
            bool had_old_sem = false;
            LnvUiOwnPropSlot_ removed;
            LnvResult r = LNV_OK;
            if ((n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u) {
                LnvValue old_eff;
                (void)lnv_uiprop_eval_(ui, n, prop, &old_eff);
                lnv_uiev_record_prop_change_(ui, node_h, prop_id, &old_eff);
            }
            if (lnv_uisem_is_state_prop_(prop_id)) {
                had_old_sem = lnv_uisem_capture_states_(ui, node_h, &old_sem_states);
                /* Semantics callback may destroy `n`, grow tables, or mutate `n->own_props`: re-lookup all. */
                n = lnv_ui_get_node_(ui, node_h);
                prop = lnv_uireg_prop_by_id_(ui, prop_id);
                if (n == NULL || prop == NULL) return LNV_OK;
                lo = 0u;
                hi = (uint32_t)n->own_prop_count;
                mid = UINT32_MAX;
                while (lo < hi) {
                    uint32_t m = lo + (hi - lo) / 2u;
                    LnvPropId id = n->own_props[m].prop_id;
                    if (id == prop_id) {
                        mid = m;
                        break;
                    }
                    if (id < prop_id) lo = m + 1u;
                    else hi = m;
                }
                if (mid == UINT32_MAX) return LNV_OK;
            }
            removed = n->own_props[mid];
            if (mid + 1u < (uint32_t)n->own_prop_count) {
                memmove(&n->own_props[mid], &n->own_props[mid + 1u],
                        (size_t)((uint32_t)n->own_prop_count - mid - 1u) * sizeof(LnvUiOwnPropSlot_));
            }
            n->own_prop_count--;
            lnv_uiprop_refresh_hot_prop_(ui, n, prop);
            lnv_ui_mark_node_dirty_(ui, n, lnv_uiprop_marks_(ui, prop));
            if (notify_widget && lnv_uiprop_notify_widget_(ui, n, prop_id, &r) && r != LNV_OK) {
                lnv_uiprop_put_back_(ui, node_h, prop_id, &removed);
                return r;
            }
            lnv_uival_free_(ui, &removed.value);
            lnv_uisem_on_prop_changed_(ui, node_h, prop_id, had_old_sem, old_sem_states);
            if (prop_id == LNV_PROP_ENABLED && notify_widget && ui->popups.count > 0u) {
                lnv_uipop_close_disabled_anchors_(ui);
            }
            return LNV_OK;
        }
        if (mid_id < prop_id) lo = mid + 1u;
        else hi = mid;
    }
    return LNV_OK;
}

/* Reconcile hot layout & inherited caches top-down without copying any slots into descendants.
   Uses precomputed `ui->inheritable_props` when inspecting inherited changes. */
static void lnv_uiprop_reconcile_rec_(LnvUi *ui, LnvUiNode_ *n, const LnvUiNode_ *parent, bool subtree_dirty)
{
    LnvNode child;
    bool cascade = subtree_dirty || ((n->dirty & (LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT)) != 0u);
    if (cascade) {
        lnv_uiprop_refresh_node_caches_(ui, n, parent);
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_INHERIT);
    }
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        if (cn == NULL) break;
        lnv_uiprop_reconcile_rec_(ui, cn, n, cascade);
        child = cn->next_sibling;
    }
}

LnvResult lnv_uiprop_reconcile_inherited_(LnvUi *ui)
{
    LnvUiNode_ *root = lnv_ui_get_node_(ui, ui->root);
    if (root == NULL) return LNV_OK;
    /* Touch ui->inheritable_props count for clarity; hot inherited fields live directly on nodes. */
    (void)ui->inheritable_props.count;
    lnv_uiprop_reconcile_rec_(ui, root, NULL, false);
    return LNV_OK;
}

/* ==== Public Property APIs (RFC-0011 §4.3) =================================================== */

LnvResult lnv_uiprop_not_here_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop, const char *fn)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop);
    const LnvUiClassEntry_ *owner = pe != NULL ? lnv_uireg_class_by_id_(ui, pe->owner) : NULL;
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (owner == NULL || cls == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: no property %u", fn, (unsigned)prop);
    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: property %u '%s' (of %s) does not apply to %s", fn, (unsigned)prop,
                        pe->name, owner->name, cls->name);
}

LnvResult lnv_node_set(LnvUi *ui, LnvNode node, LnvPropId prop, const LnvValue *value)
{
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && value != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_set");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
        return lnv_uiprop_not_here_(ui, n, prop, "lnv_node_set");
    }
    r = lnv_uiprop_set_own_(ui, n, pe, LNV_SOURCE_LOCAL, value, true);
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

LnvResult lnv_node_clear(LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_clear");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_clear: unknown property %u", (unsigned)prop);
    }
    if (ui->bind_init_node.id == node.id && ui->bind_init_prop == prop) {
        ui->bind_init_cancelled = true;
    }
    if ((n->flags & LNV_UI_NODE_FLAG_HAS_BINDING) != 0u) {
        /* Cancelling the binding calls the model's unsubscribe (user code): look `n` and `pe` up again. */
        lnv_uibind_on_prop_cleared_(ui, node, prop);
        n = lnv_ui_get_node_(ui, node);
        pe = lnv_uireg_prop_by_id_(ui, prop);
    }
    if (n != NULL && pe != NULL) r = lnv_uiprop_clear_own_(ui, n, pe, true);
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

LnvResult lnv_node_get(const LnvUi *ui, LnvNode node, LnvPropId prop, LnvValue *out_value)
{
    const LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_value != NULL);
    memset(out_value, 0, sizeof(*out_value));
    r = lnv_ui_enter_(ui, "lnv_node_get");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) {
        return lnv_uiprop_not_here_(ui, n, prop, "lnv_node_get");
    }
    if (n->widget_id == LNV_WIDGET_TEXT_AREA && prop == LNV_PROP_TEXT &&
        ui->text_area_read_prop_text != NULL) {
        return ui->text_area_read_prop_text(ui, n, out_value);
    }
    (void)lnv_uiprop_eval_(ui, n, pe, out_value);
    return LNV_OK;
}

LnvValueSource lnv_node_value_source(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    const LnvUiNode_ *n;
    const LnvUiPropEntry_ *pe;
    LnvValueSource src = LNV_SOURCE_DEFAULT;
    LnvValue dummy;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return LNV_SOURCE_DEFAULT;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_SOURCE_DEFAULT;
    pe = lnv_uireg_prop_by_id_(ui, prop);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return LNV_SOURCE_DEFAULT;
    lnv_uiprop_get_effective_ex_(ui, n, pe, true, true, &dummy, &src);
    return src;
}

/* ==== Typed Shorthands (RFC-0011 §4.3) ======================================================= */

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
    size_t len = utf8 != NULL ? strlen(utf8) : 0u;
    return lnv_node_set_string_n(ui, node, prop, utf8 != NULL ? utf8 : "", len);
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
    LnvValue val;
    if (lnv_node_get(ui, node, prop, &val) != LNV_OK || val.type != LNV_VALUE_BOOL) return false;
    return val.u.b;
}

int32_t lnv_node_get_int(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue val;
    if (lnv_node_get(ui, node, prop, &val) != LNV_OK || val.type != LNV_VALUE_INT32) return 0;
    return val.u.i;
}

float lnv_node_get_float(const LnvUi *ui, LnvNode node, LnvPropId prop)
{
    LnvValue val;
    if (lnv_node_get(ui, node, prop, &val) != LNV_OK || val.type != LNV_VALUE_FLOAT) return 0.0f;
    return val.u.f;
}

const char *lnv_node_get_string(const LnvUi *ui, LnvNode node, LnvPropId prop, size_t *out_len)
{
    LnvValue val;
    if (out_len != NULL) *out_len = 0u;
    if (lnv_node_get(ui, node, prop, &val) != LNV_OK || val.type != LNV_VALUE_STRING) return NULL;
    if (out_len != NULL) *out_len = val.u.str.len;
    return val.u.str.ptr;
}
