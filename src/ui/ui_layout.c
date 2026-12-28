/*
 * Lunivect UI - two-pass layout engine (measure/arrange, constraint caching, unit conversion,
 * physical-pixel edge snapping, RTL mirroring) and the 7 built-in layout containers
 * (Row, Column, Grid, Stack, Absolute, Dock, ScrollView) (T2-UI-01 PR 3, RFC-0011 §5, §6.2).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "widgets/widget_common.h"

#include <float.h>
#include <math.h>
#include <string.h>

typedef struct LnvUiSharedTrackGroup_ {
    uint32_t group_str_id;
    float max_size;
    uint32_t seen_count;
} LnvUiSharedTrackGroup_;

typedef struct LnvUiScrollViewState_ {
    LnvVec2 viewport_size;
    LnvVec2 content_size;        /* the content and the insets around it */
    LnvThickness insets;         /* contentInsets, and the room of a bar that is inside of one */
    LnvRect inner;               /* node-local: the viewport and the room for the bars; for overlay bars, the box
                                  * inside the border, as they belong into the padding */
    bool bars[2];                /* x, y */
    bool overlay;
} LnvUiScrollViewState_;

#define LNV_UI_LAY_MEASURED_    0x01u
#define LNV_UI_LAY_UNBOUNDED_W_ 0x02u /* inner_c.max_width was infinite during last measure */
#define LNV_UI_LAY_UNBOUNDED_H_ 0x04u /* inner_c.max_height was infinite during last measure */

/* Reserve `n` contiguous slots on a UI-owned monotonic scratch stack (zero per-frame allocs once warmed,
   minimal C stack footprint at max depth 256, OOM propagated via `ui->layout_error`). */
static bool lnv_lay_scratch_push_n_(LnvUi *ui, LnvVec *vec, size_t n, size_t *out_base)
{
    size_t next_count = 0u;
    *out_base = vec->count;
    if (n == 0u) return true;
    if (ui->layout_error != LNV_OK) return false;
    if (lnv_add_overflow_size(vec->count, n, &next_count) || lnv_vec_reserve(vec, next_count) != LNV_OK) {
        ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
        return false;
    }
    vec->count = next_count;
    return true;
}

/* ==== Numeric & Unit Helpers ================================================================= */

static float lnv_lay_clamp_(float v, float lo, float hi)
{
    if (hi < lo) hi = lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static bool lnv_lay_f_eq_(float a, float b)
{
    if (isinf(a) && isinf(b)) return (a > 0.0f) == (b > 0.0f);
    if (isnan(a) && isnan(b)) return true;
    return a == b;
}

static bool lnv_lay_constraints_eq_(LnvConstraints a, LnvConstraints b)
{
    return lnv_lay_f_eq_(a.min_width, b.min_width) && lnv_lay_f_eq_(a.max_width, b.max_width) &&
           lnv_lay_f_eq_(a.min_height, b.min_height) && lnv_lay_f_eq_(a.max_height, b.max_height);
}

/* To the next pixel of the display. An edge often is in the middle of one, and comes out a little above or below it, depending
 * on what it was added up from: a little more than half makes it the same pixel for both nodes that meet there (KI-2096). */
static float lnv_lay_snap_edge_(float dip, float scale)
{
    if (!(scale > 0.0f) || !isfinite(dip)) return dip;
    return floorf(dip * scale + (0.5f + 1.0f / 64.0f)) / scale;
}

/* Resolve a Length to DIP if definite (dp/px/%/em). Percent against INFINITY degrades to auto (RFC §5.2). */
static bool lnv_lay_resolve_len_(LnvLength len, float avail, float font_size, float scale, float *out_dip)
{
    switch (len.unit) {
    case LNV_UNIT_DP:
        *out_dip = len.value;
        return true;
    case LNV_UNIT_PX:
        *out_dip = scale > 0.0f ? (len.value / scale) : len.value;
        return true;
    case LNV_UNIT_PERCENT:
        if (!isfinite(avail)) return false;
        *out_dip = avail * (len.value * 0.01f);
        return true;
    case LNV_UNIT_EM:
        *out_dip = len.value * font_size;
        return true;
    case LNV_UNIT_FILL:
    case LNV_UNIT_AUTO:
    default:
        return false;
    }
}

static LNV_UI_NOINLINE_ float lnv_lay_min_len_(LnvLength len, float avail, float font_size, float scale)
{
    float v = 0.0f;
    if (!lnv_lay_resolve_len_(len, avail, font_size, scale, &v)) return 0.0f;
    return v > 0.0f ? v : 0.0f;
}

static LNV_UI_NOINLINE_ float lnv_lay_max_len_(LnvLength len, float avail, float font_size, float scale)
{
    float v = INFINITY;
    if (!lnv_lay_resolve_len_(len, avail, font_size, scale, &v)) return INFINITY;
    return v >= 0.0f ? v : 0.0f;
}

static bool lnv_lay_has_percent_(const LnvUiNode_ *n, bool horiz)
{
    const LnvUiHotLayout_ *const c = &n->layout_cache;
    return horiz ? c->width.unit == LNV_UNIT_PERCENT || c->min_width.unit == LNV_UNIT_PERCENT || c->max_width.unit == LNV_UNIT_PERCENT
                 : c->height.unit == LNV_UNIT_PERCENT || c->min_height.unit == LNV_UNIT_PERCENT || c->max_height.unit == LNV_UNIT_PERCENT;
}

static float lnv_lay_scale_(const LnvUi *ui)
{
    return ui->layout_active_scale > 0.0f ? ui->layout_active_scale : (ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f);
}

/* How much of `room` a measured child takes on one axis, with its margins. It was measured with nearly the same room, but
 * the edges of the container are on whole pixels now: two children of 50% must not be wider than it. */
static float lnv_lay_taken_(const LnvUi *ui, const LnvUiNode_ *n, bool horiz, float room)
{
    const LnvUiHotLayout_ *const c = &n->layout_cache;
    const float measured = horiz ? n->layout.measured.size.x : n->layout.measured.size.y;
    const float limit = horiz ? n->layout.last_constraints.max_width : n->layout.last_constraints.max_height;
    const float margins = horiz ? c->margin.left + c->margin.right : c->margin.top + c->margin.bottom;
    const float font_size = n->inherit_cache.font_size, scale = lnv_lay_scale_(ui);
    const float base = fmaxf(0.0f, room - margins);
    float size = 0.0f;
    if (!lnv_lay_has_percent_(n, horiz) || !isfinite(limit)) return measured;
    if (!lnv_lay_resolve_len_(horiz ? c->width : c->height, base, font_size, scale, &size)) {
        size = measured - margins;
        /* It was as small as it may be: then it is now, too. But only the edges may have moved: with less room it could be
         * that its content does not get smaller, and there is still the room that it has been measured with. */
        if (fabsf(room - limit) * scale < 2.0f && size <= lnv_lay_min_len_(horiz ? c->min_width : c->min_height, fmaxf(0.0f, limit - margins), font_size, scale)) size = 0.0f;
    }
    size = lnv_lay_clamp_(fmaxf(0.0f, size), lnv_lay_min_len_(horiz ? c->min_width : c->min_height, base, font_size, scale),
                          lnv_lay_max_len_(horiz ? c->max_width : c->max_height, base, font_size, scale));
    return size + margins;
}

static bool lnv_lay_is_rtl_mirror_(const LnvUiNode_ *n)
{
    return n->layout_cache.direction == 2u && (n->layout_cache.flags & LNV_UI_HOT_FLAG_MIRROR) != 0u;
}

/* Whether the start of its slot is on the right for `n`: that is about the container. Its own direction is about what is in it. */
static bool lnv_lay_starts_right_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *pn = n->parent.id != 0u ? lnv_ui_get_node_(ui, n->parent) : NULL;
    if (pn == NULL) return lnv_lay_is_rtl_mirror_(n);
    return lnv_lay_is_rtl_mirror_(pn) && (n->layout_cache.flags & LNV_UI_HOT_FLAG_MIRROR) != 0u;
}

static bool lnv_lay_rect_eq_(LnvRect a, LnvRect b)
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static LnvRect lnv_uilay_compute_window_bounds_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvRect wb = n->layout.bounds;
    LnvNode p = n->parent;
    uint32_t guard = 0u;
    if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) return wb;
    while (p.id != 0u && guard++ <= LNV_UI_MAX_DEPTH) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, p);
        if (pn == NULL) break;
        wb.x += pn->layout.bounds.x;
        wb.y += pn->layout.bounds.y;
        if ((pn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) break;
        p = pn->parent;
    }
    return wb;
}

static void lnv_lay_node_insets_(const LnvUi *ui, const LnvUiNode_ *n, LnvThickness *out_inset)
{
    *out_inset = n->layout_cache.inset;
    /* In AUTO mode, root background stays edge-to-edge while children inset inside safe area (RFC-0025 §4.3). */
    if (ui != NULL && ui->safe_area_mode == LNV_SAFE_AREA_AUTO &&
        ui->layout_active_viewport == LNV_VIEWPORT_MAIN &&
        n->self_handle.id == ui->root.id) {
        out_inset->left += ui->safe_insets.safe.left;
        out_inset->top += ui->safe_insets.safe.top;
        out_inset->right += ui->safe_insets.safe.right;
        out_inset->bottom += ui->safe_insets.safe.bottom;
    }
}

static float lnv_uisticky_clear_shift_(LnvUi *ui, LnvUiNode_ *n);

static float lnv_lay_prop_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float def_val)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL) return def_val;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_FLOAT ? v.u.f : def_val;
}

static uint32_t lnv_lay_prop_enum_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, uint32_t def_val)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL) return def_val;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_ENUM ? v.u.bits : def_val;
}

static bool lnv_lay_prop_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_val)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL) return def_val;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_BOOL ? v.u.b : def_val;
}

static int32_t lnv_lay_prop_int_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, int32_t def_val)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL) return def_val;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_INT32 ? v.u.i : def_val;
}

static LnvLength lnv_lay_prop_length_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL) return lnv_length_auto();
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_LENGTH ? v.u.length : lnv_length_auto();
}

/* ==== Core Measure & Arrange Engine ========================================================== */

static LnvMeasureResult lnv_uilay_measure_node_(LnvUi *ui, LnvUiNode_ *n, LnvConstraints outer_c);
static void lnv_uilay_arrange_node_(LnvUi *ui, LnvUiNode_ *n, LnvRect slot_rect, LnvVec2 parent_win_origin);

static LnvMeasureResult lnv_uilay_default_measure_(LnvUi *ui, LnvUiNode_ *n, LnvConstraints inner_c)
{
    LnvMeasureResult out;
    LnvNode child = n->first_child;
    LnvConstraints cc;
    out.size = lnv_vec2(0.0f, 0.0f);
    out.baseline = NAN;
    cc.min_width = 0.0f;
    cc.max_width = inner_c.max_width;
    cc.min_height = 0.0f;
    cc.max_height = inner_c.max_height;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        LnvMeasureResult cm;
        if (cn == NULL) break;
        cm = lnv_uilay_measure_node_(ui, cn, cc);
        if (cm.size.x > out.size.x) out.size.x = cm.size.x;
        if (cm.size.y > out.size.y) out.size.y = cm.size.y;
        if (isnan(out.baseline) && !isnan(cm.baseline)) out.baseline = cm.baseline;
        child = cn->next_sibling;
    }
    return out;
}

static void lnv_uilay_default_arrange_(LnvUi *ui, LnvUiNode_ *n, LnvRect content_rect, LnvVec2 node_win_origin)
{
    LnvNode child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        if (cn == NULL) break;
        lnv_uilay_arrange_node_(ui, cn, content_rect, node_win_origin);
        child = cn->next_sibling;
    }
}

/* Measure a node (returning outer size INCLUDING margin so parent containers and custom widgets
   always agree cleanly with arrange_child). */
static LnvMeasureResult lnv_uilay_measure_node_(LnvUi *ui, LnvUiNode_ *n, LnvConstraints outer_c)
{
    LnvMeasureResult zero_res;
    float scale = ui->layout_active_scale > 0.0f ? ui->layout_active_scale
                  : (ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f);
    float font_size = n->inherit_cache.font_size;
    LnvThickness m = n->layout_cache.margin;
    float mx = m.left + m.right;
    float my = m.top + m.bottom;
    LnvConstraints bc;
    float min_w, max_w, min_h, max_h, def_w = 0.0f, def_h = 0.0f;
    float inner_min_w, inner_max_w, inner_min_h, inner_max_h;
    bool has_w, has_h;
    LnvThickness inset;
    float ix, iy;
    LnvConstraints inner_c;
    const LnvUiClassEntry_ *cls;
    LnvMeasureResult content_m, border_m, outer_m;

    zero_res.size = lnv_vec2(0.0f, 0.0f);
    zero_res.baseline = NAN;

    /* Secondary viewport roots are excluded from parent/main viewport layout (RFC-0023 §2.7.1). */
    if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u && n->self_handle.id != ui->layout_active_root.id) {
        return zero_res;
    }

    /* Collapsed nodes take zero space and skip subtree measure (RFC-0011 §5.1). */
    if (n->layout_cache.visibility == 2u) {
        n->layout.last_constraints = outer_c;
        n->layout.measured = zero_res;
        n->layout.has_measured = LNV_UI_LAY_MEASURED_;
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_MEASURE);
        return zero_res;
    }

    /* Constraint cache hit when subtree is clean (RFC-0011 §5.2). */
    if (n->layout.has_measured && (n->dirty & LNV_UI_DIRTY_MEASURE) == 0u &&
        lnv_lay_constraints_eq_(n->layout.last_constraints, outer_c)) {
        return n->layout.measured;
    }

    /* Subtract margin to obtain available border-box constraints. */
    bc.min_width = fmaxf(0.0f, outer_c.min_width - mx);
    bc.max_width = isfinite(outer_c.max_width) ? fmaxf(0.0f, outer_c.max_width - mx) : INFINITY;
    bc.min_height = fmaxf(0.0f, outer_c.min_height - my);
    bc.max_height = isfinite(outer_c.max_height) ? fmaxf(0.0f, outer_c.max_height - my) : INFINITY;

    min_w = lnv_lay_min_len_(n->layout_cache.min_width, bc.max_width, font_size, scale);
    max_w = lnv_lay_max_len_(n->layout_cache.max_width, bc.max_width, font_size, scale);
    min_h = lnv_lay_min_len_(n->layout_cache.min_height, bc.max_height, font_size, scale);
    max_h = lnv_lay_max_len_(n->layout_cache.max_height, bc.max_height, font_size, scale);

    has_w = lnv_lay_resolve_len_(n->layout_cache.width, bc.max_width, font_size, scale, &def_w);
    has_h = lnv_lay_resolve_len_(n->layout_cache.height, bc.max_height, font_size, scale, &def_h);

    if (has_w) {
        float w = lnv_lay_clamp_(fmaxf(0.0f, def_w), min_w, max_w);
        /* Measure children with the node's own definite size even if it exceeds the parent (RFC-0011 §5.1, KI-2103). */
        inner_min_w = inner_max_w = w;
        bc.min_width = lnv_lay_clamp_(w, bc.min_width, bc.max_width);
        bc.max_width = bc.min_width;
    } else {
        inner_min_w = fmaxf(bc.min_width, min_w);
        inner_max_w = lnv_lay_clamp_(bc.max_width, inner_min_w, max_w);
        bc.min_width = lnv_lay_clamp_(fmaxf(bc.min_width, min_w), 0.0f, bc.max_width);
        if (max_w < bc.max_width) bc.max_width = fmaxf(bc.min_width, max_w);
    }
    if (has_h) {
        float h = lnv_lay_clamp_(fmaxf(0.0f, def_h), min_h, max_h);
        inner_min_h = inner_max_h = h;
        bc.min_height = lnv_lay_clamp_(h, bc.min_height, bc.max_height);
        bc.max_height = bc.min_height;
    } else {
        inner_min_h = fmaxf(bc.min_height, min_h);
        inner_max_h = lnv_lay_clamp_(bc.max_height, inner_min_h, max_h);
        bc.min_height = lnv_lay_clamp_(fmaxf(bc.min_height, min_h), 0.0f, bc.max_height);
        if (max_h < bc.max_height) bc.max_height = fmaxf(bc.min_height, max_h);
    }

    lnv_lay_node_insets_(ui, n, &inset);
    ix = inset.left + inset.right;
    iy = inset.top + inset.bottom;

    inner_c.min_width = fmaxf(0.0f, inner_min_w - ix);
    inner_c.max_width = isfinite(inner_max_w) ? fmaxf(0.0f, inner_max_w - ix) : INFINITY;
    inner_c.min_height = fmaxf(0.0f, inner_min_h - iy);
    inner_c.max_height = isfinite(inner_max_h) ? fmaxf(0.0f, inner_max_h - iy) : INFINITY;

    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls != NULL && cls->resolved_cb.measure != NULL) {
        LnvWidgetSelf self;
        uint8_t prev_phase = ui->layout_phase;
        LnvNode prev_node = ui->layout_active_node;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(measure), &self);
        ui->layout_phase = 1u;
        ui->layout_active_node = n->self_handle;
        content_m = cls->resolved_cb.measure(&self, inner_c);
        ui->layout_phase = prev_phase;
        ui->layout_active_node = prev_node;
    } else {
        content_m = lnv_uilay_default_measure_(ui, n, inner_c);
    }

    if (isnan(content_m.size.x) || content_m.size.x < 0.0f) content_m.size.x = 0.0f;
    if (isnan(content_m.size.y) || content_m.size.y < 0.0f) content_m.size.y = 0.0f;

    border_m.size.x = has_w ? bc.min_width : lnv_lay_clamp_(content_m.size.x + ix, bc.min_width, bc.max_width);
    border_m.size.y = has_h ? bc.min_height : lnv_lay_clamp_(content_m.size.y + iy, bc.min_height, bc.max_height);
    border_m.baseline = isnan(content_m.baseline) ? NAN : (content_m.baseline + inset.top);

    outer_m.size.x = fmaxf(0.0f, border_m.size.x + mx);
    outer_m.size.y = fmaxf(0.0f, border_m.size.y + my);
    outer_m.baseline = isnan(border_m.baseline) ? NAN : (border_m.baseline + m.top);

    if (ui->layout_error != LNV_OK) {
        return outer_m;
    }

    n->layout.last_constraints = outer_c;
    n->layout.measured = outer_m;
    n->layout.has_measured = (uint8_t)(LNV_UI_LAY_MEASURED_ |
                                       (!isfinite(inner_c.max_width) ? LNV_UI_LAY_UNBOUNDED_W_ : 0u) |
                                       (!isfinite(inner_c.max_height) ? LNV_UI_LAY_UNBOUNDED_H_ : 0u));
    n->dirty = (uint16_t)((n->dirty & (0xFFFFu ^ LNV_UI_DIRTY_MEASURE)) | LNV_UI_DIRTY_ARRANGE);
    return outer_m;
}

/* `percent_of`: the room that percentages in the size of the node are of. The slot can be smaller, because the container has
 * made it as large as the node: then they are not taken of that again.
 * `stretch_is_center`: hAlign and vAlign = stretch, the default, put the node in the middle at its own size (the child of
 * a Button). A node that is `fill`, or that nobody has measured, still takes all the room, and what does not fit still
 * starts at the edge. */
static void lnv_uilay_place_node_(LnvUi *ui, LnvUiNode_ *n, LnvRect slot_rect, LnvVec2 percent_of, LnvVec2 parent_win_origin,
                                  bool stretch_is_center)
{
    float scale = ui->layout_active_scale > 0.0f ? ui->layout_active_scale
                  : (ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f);
    float font_size = n->inherit_cache.font_size;
    LnvThickness m = n->layout_cache.margin;
    float avail_x, avail_y, avail_w, avail_h, base_w, base_h;
    float min_w, max_w, min_h, max_h, def_w = 0.0f, def_h = 0.0f;
    bool has_w, has_h, clean;
    float desired_bw, desired_bh, bw, bh, lx, ly;
    float wx0, wy0, wx1, wy1, sx0, sy0, sx1, sy1;
    LnvThickness inset;
    LnvRect bounds, content_rect;
    LnvVec2 self_win_origin;
    const LnvUiClassEntry_ *cls;
    uint8_t ha = n->layout_cache.h_align;
    uint8_t va = n->layout_cache.v_align;
    const bool can_center = stretch_is_center && n->layout.has_measured != 0u;
    const bool rtl_mirror = lnv_lay_starts_right_(ui, n);
    const uint8_t arranged = rtl_mirror ? 3u : 1u;
    const bool center_w = can_center && ha == 0u && n->layout_cache.width.unit != LNV_UNIT_FILL;
    const bool center_h = can_center && va == 0u && n->layout_cache.height.unit != LNV_UNIT_FILL;

    /* Secondary viewport roots are excluded from parent/main viewport arrange (RFC-0023 §2.7.1). */
    if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u && n->self_handle.id != ui->layout_active_root.id) {
        return;
    }

    if (n->layout_cache.visibility == 2u) {
        if ((n->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u) (void)lnv_uisticky_clear_shift_(ui, n);
        n->layout.bounds = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        n->layout.last_slot = slot_rect;
        n->layout.has_arranged = 1u;
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_ARRANGE);
        return;
    }

    /* Clean-subtree arrange skip (PR #85 review #5): since parent_win_origin is pixel-snapped and
       window_bounds is summed on query, unchanged local slot_rect keeps exact pixel-snapped bounds!
       What a percentage is of can have changed all the same, because of a sibling (KI-2090): then look at the result. */
    clean = n->layout.has_arranged == arranged && (n->dirty & LNV_UI_DIRTY_ARRANGE) == 0u && lnv_lay_rect_eq_(slot_rect, n->layout.last_slot);
    if (clean && !lnv_lay_has_percent_(n, true) && !lnv_lay_has_percent_(n, false)) return;

    if (center_w) ha = 2u;
    if (center_h) va = 2u;

    avail_x = slot_rect.x + m.left;
    avail_y = slot_rect.y + m.top;
    avail_w = fmaxf(0.0f, slot_rect.w - (m.left + m.right));
    avail_h = fmaxf(0.0f, slot_rect.h - (m.top + m.bottom));

    /* Measured without a limit, a percentage was "auto" (RFC-0011 §5.2), and still is. */
    base_w = n->layout.has_measured && !isfinite(n->layout.last_constraints.max_width) ? INFINITY : fmaxf(0.0f, percent_of.x - (m.left + m.right));
    base_h = n->layout.has_measured && !isfinite(n->layout.last_constraints.max_height) ? INFINITY : fmaxf(0.0f, percent_of.y - (m.top + m.bottom));

    min_w = lnv_lay_min_len_(n->layout_cache.min_width, base_w, font_size, scale);
    max_w = lnv_lay_max_len_(n->layout_cache.max_width, base_w, font_size, scale);
    min_h = lnv_lay_min_len_(n->layout_cache.min_height, base_h, font_size, scale);
    max_h = lnv_lay_max_len_(n->layout_cache.max_height, base_h, font_size, scale);

    has_w = lnv_lay_resolve_len_(n->layout_cache.width, base_w, font_size, scale, &def_w);
    has_h = lnv_lay_resolve_len_(n->layout_cache.height, base_h, font_size, scale, &def_h);

    desired_bw = fmaxf(0.0f, n->layout.measured.size.x - (m.left + m.right));
    desired_bh = fmaxf(0.0f, n->layout.measured.size.y - (m.top + m.bottom));

    if (has_w) {
        bw = lnv_lay_clamp_(fmaxf(0.0f, def_w), min_w, max_w);
    } else if (ha == 0u || n->layout_cache.width.unit == LNV_UNIT_FILL) { /* stretch or fill */
        bw = lnv_lay_clamp_(avail_w, min_w, max_w);
    } else {
        bw = lnv_lay_clamp_(desired_bw, min_w, fminf(max_w, avail_w));
    }
    if (has_h) {
        bh = lnv_lay_clamp_(fmaxf(0.0f, def_h), min_h, max_h);
    } else if (va == 0u || n->layout_cache.height.unit == LNV_UNIT_FILL) { /* stretch or fill */
        bh = lnv_lay_clamp_(avail_h, min_h, max_h);
    } else {
        bh = lnv_lay_clamp_(desired_bh, min_h, fminf(max_h, avail_h));
    }

    /* Alignment inside avail rect; under RTL + mirror, start/end (and stretch when not filling) flip horizontally.
     * Use unclamped slot-minus-margins for alignment offsets so right/bottom/center edges stay symmetric even when
     * a cramped slot is narrower than the child's horizontal or vertical margins. */
    {
        float raw_w = slot_rect.w - (m.left + m.right);
        float raw_h = slot_rect.h - (m.top + m.bottom);
        if (rtl_mirror) {
            if (ha == 0u || ha == 1u) ha = 3u;
            else if (ha == 3u) ha = 1u;
        }
        if (ha == 2u) lx = avail_x + (raw_w - bw) * 0.5f;
        else if (ha == 3u) lx = avail_x + (raw_w - bw);
        else lx = avail_x;

        if (va == 2u) ly = avail_y + (raw_h - bh) * 0.5f;
        else if (va == 3u) ly = avail_y + (raw_h - bh);
        else ly = avail_y;
        if (center_w) lx = rtl_mirror ? fminf(lx, avail_x + (raw_w - bw)) : fmaxf(lx, avail_x);
        if (center_h) ly = fmaxf(ly, avail_y);
    }

    /* Physical-pixel edge snapping on both corners (RFC-0011 §5.2). */
    wx0 = parent_win_origin.x + lx;
    wy0 = parent_win_origin.y + ly;
    wx1 = wx0 + bw;
    wy1 = wy0 + bh;
    sx0 = lnv_lay_snap_edge_(wx0, scale);
    sy0 = lnv_lay_snap_edge_(wy0, scale);
    sx1 = lnv_lay_snap_edge_(wx1, scale);
    sy1 = lnv_lay_snap_edge_(wy1, scale);
    if (sx1 < sx0) sx1 = sx0;
    if (sy1 < sy0) sy1 = sy0;

    bounds = lnv_rect(sx0 - parent_win_origin.x, sy0 - parent_win_origin.y, sx1 - sx0, sy1 - sy0);
    if (clean) {
        LnvRect cur_b = lnv_uisticky_base_bounds_(ui, n);
        if (lnv_lay_rect_eq_(bounds, cur_b)) return;
    }
    {
        LnvRect prev_b = n->layout.bounds;
        bool was_arr = n->layout.has_arranged != 0u;
        if ((n->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u) {
            prev_b.y -= lnv_uisticky_clear_shift_(ui, n);
        }
        n->layout.bounds = bounds;
        n->layout.last_slot = slot_rect;
        n->layout.has_arranged = arranged;
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_ARRANGE);
        if (ui->motion != NULL) ui->motion->hooks->on_arrange(ui, n, prev_b, was_arr);
    }

    lnv_lay_node_insets_(ui, n, &inset);
    content_rect = lnv_rect(inset.left, inset.top, fmaxf(0.0f, n->layout.bounds.w - (inset.left + inset.right)),
                            fmaxf(0.0f, n->layout.bounds.h - (inset.top + inset.bottom)));
    self_win_origin = lnv_vec2(sx0, sy0);

    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls != NULL && cls->resolved_cb.arrange != NULL) {
        LnvWidgetSelf self;
        uint8_t prev_phase = ui->layout_phase;
        LnvNode prev_node = ui->layout_active_node;
        LnvVec2 prev_origin = ui->layout_parent_origin;
        const uint32_t prev_arrange = ui->layout_arrange;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(arrange), &self);
        ui->layout_arrange = ++ui->layout_arranges;
        ui->layout_phase = 2u;
        ui->layout_active_node = n->self_handle;
        ui->layout_parent_origin = self_win_origin;
        cls->resolved_cb.arrange(&self, content_rect);
        ui->layout_phase = prev_phase;
        ui->layout_active_node = prev_node;
        ui->layout_parent_origin = prev_origin;
        ui->layout_arrange = prev_arrange;
    } else {
        lnv_uilay_default_arrange_(ui, n, content_rect, self_win_origin);
    }
}

static void lnv_uilay_arrange_node_(LnvUi *ui, LnvUiNode_ *n, LnvRect slot_rect, LnvVec2 parent_win_origin)
{
    lnv_uilay_place_node_(ui, n, slot_rect, lnv_vec2(slot_rect.w, slot_rect.h), parent_win_origin, false);
}

/* ==== 1 & 2. Row / Column Flex-Line Layout (RFC-0011 §5.3) =================================== */

typedef struct LnvUiFlexItem_ {
    LnvNode node;
    float weight;                /* > 0 when main-axis unit is LNV_UNIT_FILL */
    bool percent;                /* a percentage in the size on the main axis, and no weight */
    LnvMeasureResult m;
    float assigned_main;
    float assigned_cross;
    uint32_t line_idx;
} LnvUiFlexItem_;

static uint32_t lnv_lay_collect_flex_(LnvUi *ui, const LnvUiNode_ *parent, bool horiz, size_t base)
{
    uint32_t count = 0u;
    LnvNode ch = parent->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            LnvLength main_len = horiz ? cn->layout_cache.width : cn->layout_cache.height;
            LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + count);
            memset(it, 0, sizeof(LnvUiFlexItem_));
            it->node = ch;
            if (main_len.unit == LNV_UNIT_FILL) {
                it->weight = main_len.value > 0.0f ? main_len.value : 1.0f;
            } else {
                it->percent = lnv_lay_has_percent_(cn, horiz);
            }
            count++;
        }
        ch = cn->next_sibling;
    }
    return count;
}

static LnvMeasureResult lnv_lay_flex_measure_(const LnvWidgetSelf *self, LnvConstraints c, bool horiz)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvMeasureResult out;
    size_t base = ui->layout_flex_scratch.count;
    uint32_t count, i;
    float gap, avail_main, avail_cross;
    bool wrap;
    uint32_t cross_align;

    out.size = lnv_vec2(0.0f, 0.0f);
    out.baseline = NAN;
    if (n == NULL || n->child_count == 0u || ui->layout_error != LNV_OK) return out;
    if (!lnv_lay_scratch_push_n_(ui, &ui->layout_flex_scratch, (size_t)n->child_count, &base)) return out;

    count = lnv_lay_collect_flex_(ui, n, horiz, base);
    if (count == 0u) {
        ui->layout_flex_scratch.count = base;
        return out;
    }

    gap = fmaxf(0.0f, lnv_lay_prop_float_(ui, n, LNV_PROP_GAP, 0.0f));
    wrap = lnv_lay_prop_bool_(ui, n, LNV_PROP_WRAP, false);
    cross_align = lnv_lay_prop_enum_(ui, n, LNV_PROP_CROSS_ALIGN, 0u);
    avail_main = horiz ? c.max_width : c.max_height;
    avail_cross = horiz ? c.max_height : c.max_width;

    if (!wrap || !isfinite(avail_main)) {
        /* Single line: measure fixed/auto first, distribute remaining space to weighted fill items. */
        float fixed_main = 0.0f, total_weight = 0.0f, max_cross = 0.0f;
        float max_ascent = 0.0f, max_descent = 0.0f;
        float gaps = count > 1u ? gap * (float)(count - 1u) : 0.0f;
        LnvConstraints cc;
        cc.min_width = 0.0f;
        cc.min_height = 0.0f;
        cc.max_width = horiz ? INFINITY : avail_cross;
        cc.max_height = horiz ? avail_cross : INFINITY;

        for (i = 0u; i < count; ++i) {
            LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
            if (it->weight > 0.0f && isfinite(avail_main)) {
                total_weight += it->weight;
            } else {
                LnvNode cn_h = it->node;
                LnvConstraints ic = cc;
                LnvMeasureResult cm;
                if (it->percent) { /* of the whole container; without a limit there is nothing to take them of */
                    if (horiz) ic.max_width = avail_main;
                    else ic.max_height = avail_main;
                }
                cm = lnv_widget_measure_child(self, cn_h, ic);
                if (ui->layout_error != LNV_OK) {
                    ui->layout_flex_scratch.count = base;
                    return out;
                }
                it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
                it->m = cm;
                fixed_main += horiz ? cm.size.x : cm.size.y;
                {
                    float cs = horiz ? cm.size.y : cm.size.x;
                    if (cs > max_cross) max_cross = cs;
                }
            }
        }
        if (total_weight > 0.0f) {
            float rem = fmaxf(0.0f, avail_main - fixed_main - gaps);
            for (i = 0u; i < count; ++i) {
                LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
                if (it->weight > 0.0f) {
                    float share = rem * (it->weight / total_weight);
                    LnvNode cn_h = it->node;
                    LnvConstraints fc = cc;
                    LnvMeasureResult cm;
                    if (horiz) {
                        fc.min_width = share;
                        fc.max_width = share;
                    } else {
                        fc.min_height = share;
                        fc.max_height = share;
                    }
                    cm = lnv_widget_measure_child(self, cn_h, fc);
                    if (ui->layout_error != LNV_OK) {
                        ui->layout_flex_scratch.count = base;
                        return out;
                    }
                    it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
                    it->m = cm;
                    fixed_main += horiz ? cm.size.x : cm.size.y;
                    {
                        float cs = horiz ? cm.size.y : cm.size.x;
                        if (cs > max_cross) max_cross = cs;
                    }
                }
            }
        }
        if (horiz && cross_align == 4u) { /* baseline */
            for (i = 0u; i < count; ++i) {
                const LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
                float bl = isnan(it->m.baseline) ? it->m.size.y : it->m.baseline;
                float desc = fmaxf(0.0f, it->m.size.y - bl);
                if (bl > max_ascent) max_ascent = bl;
                if (desc > max_descent) max_descent = desc;
            }
            if (max_ascent + max_descent > max_cross) max_cross = max_ascent + max_descent;
            out.baseline = max_ascent;
        } else if (horiz && count > 0u) {
            const LnvUiFlexItem_ *it0 = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base);
            if (!isnan(it0->m.baseline)) out.baseline = it0->m.baseline;
        }
        if (horiz) {
            out.size.x = fixed_main + gaps;
            out.size.y = max_cross;
        } else {
            out.size.x = max_cross;
            out.size.y = fixed_main + gaps;
        }
    } else {
        /* Wrapping multi-line: measure each child naturally, break lines on avail_main overflow. */
        float total_cross = 0.0f, max_line_main = 0.0f;
        float line_main = 0.0f, line_cross = 0.0f;
        uint32_t line_items = 0u, line_count = 0u;
        LnvConstraints cc;
        cc.min_width = 0.0f;
        cc.min_height = 0.0f;
        cc.max_width = horiz ? avail_main : avail_cross;
        cc.max_height = horiz ? avail_cross : avail_main;

        for (i = 0u; i < count; ++i) {
            LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
            LnvNode cn_h = it->node;
            LnvMeasureResult cm = lnv_widget_measure_child(self, cn_h, cc);
            float im, ic, needed;
            if (ui->layout_error != LNV_OK) {
                ui->layout_flex_scratch.count = base;
                return out;
            }
            it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
            it->m = cm;
            im = horiz ? cm.size.x : cm.size.y;
            ic = horiz ? cm.size.y : cm.size.x;
            needed = line_items > 0u ? (line_main + gap + im) : im;
            if (line_items > 0u && needed > avail_main + 1e-3f) {
                if (line_main > max_line_main) max_line_main = line_main;
                total_cross += (line_count > 0u ? gap : 0.0f) + line_cross;
                line_count++;
                line_main = im;
                line_cross = ic;
                line_items = 1u;
            } else {
                line_main = needed;
                if (ic > line_cross) line_cross = ic;
                line_items++;
            }
        }
        if (line_items > 0u) {
            if (line_main > max_line_main) max_line_main = line_main;
            total_cross += (line_count > 0u ? gap : 0.0f) + line_cross;
        }
        if (horiz) {
            out.size.x = max_line_main;
            out.size.y = total_cross;
        } else {
            out.size.x = total_cross;
            out.size.y = max_line_main;
        }
    }

    ui->layout_flex_scratch.count = base;
    return out;
}

static void lnv_lay_flex_arrange_line_(const LnvWidgetSelf *self, size_t base, uint32_t start, uint32_t end,
                                       LnvRect content_rect, bool horiz, bool rtl_mirror, float gap,
                                       uint32_t main_align, uint32_t cross_align, float line_cross_pos,
                                       float line_cross_size)
{
    LnvUi *ui = self->ui;
    uint32_t n_items = end - start;
    float avail_main = horiz ? content_rect.w : content_rect.h;
    float fixed_main = 0.0f, total_weight = 0.0f, used_main = 0.0f;
    float gaps = n_items > 1u ? gap * (float)(n_items - 1u) : 0.0f;
    float extra, cursor, step_gap;
    float max_ascent = 0.0f;
    uint32_t i;

    for (i = start; i < end; ++i) {
        const LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
        if (it->weight > 0.0f) total_weight += it->weight;
        else fixed_main += horiz ? it->m.size.x : it->m.size.y;
    }
    if (total_weight > 0.0f) {
        float rem = fmaxf(0.0f, avail_main - fixed_main - gaps);
        for (i = start; i < end; ++i) {
            LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
            if (it->weight > 0.0f) {
                it->assigned_main = rem * (it->weight / total_weight);
            } else {
                it->assigned_main = horiz ? it->m.size.x : it->m.size.y;
            }
            used_main += it->assigned_main;
        }
    } else {
        for (i = start; i < end; ++i) {
            LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
            it->assigned_main = horiz ? it->m.size.x : it->m.size.y;
            used_main += it->assigned_main;
        }
    }

    if (horiz && cross_align == 4u) { /* baseline */
        for (i = start; i < end; ++i) {
            const LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
            float bl = isnan(it->m.baseline) ? it->m.size.y : it->m.baseline;
            if (bl > max_ascent) max_ascent = bl;
        }
    }

    extra = fmaxf(0.0f, avail_main - used_main - gaps);
    cursor = 0.0f;
    step_gap = gap;
    switch (main_align) {
    case 1u: /* center */ cursor = extra * 0.5f; break;
    case 2u: /* end */ cursor = extra; break;
    case 3u: /* spaceBetween */
        if (n_items > 1u) step_gap = gap + extra / (float)(n_items - 1u);
        break;
    case 4u: /* spaceAround */
        if (n_items > 0u) {
            float slot_extra = extra / (float)n_items;
            cursor = slot_extra * 0.5f;
            step_gap = gap + slot_extra;
        }
        break;
    case 5u: /* spaceEvenly */
        if (n_items > 0u) {
            float unit = extra / (float)(n_items + 1u);
            cursor = unit;
            step_gap = gap + unit;
        }
        break;
    default: /* start */ break;
    }

    for (i = start; i < end; ++i) {
        const LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
        LnvNode cn_h = it->node;
        float cm = it->assigned_main;
        float cc = horiz ? it->m.size.y : it->m.size.x;
        float cp = line_cross_pos;
        float cs = line_cross_size;
        LnvRect r;
        LnvVec2 percent_of = lnv_vec2(content_rect.w, content_rect.h);
        if (it->weight > 0.0f && horiz) percent_of.x = cm; /* of its share */
        else if (it->weight > 0.0f) percent_of.y = cm;

        if (cross_align == 0u) { /* stretch */
            cs = line_cross_size;
            cp = line_cross_pos;
        } else if (cross_align == 1u) { /* start */
            cs = fminf(cc, line_cross_size);
            cp = line_cross_pos;
        } else if (cross_align == 2u) { /* center */
            cs = fminf(cc, line_cross_size);
            cp = line_cross_pos + (line_cross_size - cs) * 0.5f;
        } else if (cross_align == 3u) { /* end */
            cs = fminf(cc, line_cross_size);
            cp = line_cross_pos + (line_cross_size - cs);
        } else if (cross_align == 4u && horiz) { /* baseline */
            float bl = isnan(it->m.baseline) ? it->m.size.y : it->m.baseline;
            cs = cc;
            cp = line_cross_pos + (max_ascent - bl);
        }

        if (horiz) {
            float mx = rtl_mirror ? (content_rect.x + avail_main - (cursor + cm)) : (content_rect.x + cursor);
            r = lnv_rect(mx, content_rect.y + cp, cm, cs);
        } else {
            float mx = rtl_mirror ? (content_rect.x + content_rect.w - (cp + cs)) : (content_rect.x + cp);
            r = lnv_rect(mx, content_rect.y + cursor, cs, cm);
        }
        lnv_uilay_arrange_child_(self, cn_h, r, percent_of, false);
        if (ui->layout_error != LNV_OK) return;
        cursor += cm + step_gap;
    }
}

static void lnv_lay_flex_arrange_(const LnvWidgetSelf *self, LnvRect content_rect, bool horiz)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    size_t base = ui->layout_flex_scratch.count;
    uint32_t count, i;
    float gap, avail_main, avail_cross;
    bool wrap, rtl_mirror;
    uint32_t main_align, cross_align;

    if (n == NULL || n->child_count == 0u || ui->layout_error != LNV_OK) return;
    if (!lnv_lay_scratch_push_n_(ui, &ui->layout_flex_scratch, (size_t)n->child_count, &base)) return;

    count = lnv_lay_collect_flex_(ui, n, horiz, base);
    if (count == 0u) {
        ui->layout_flex_scratch.count = base;
        return;
    }

    gap = fmaxf(0.0f, lnv_lay_prop_float_(ui, n, LNV_PROP_GAP, 0.0f));
    main_align = lnv_lay_prop_enum_(ui, n, LNV_PROP_MAIN_ALIGN, 0u);
    cross_align = lnv_lay_prop_enum_(ui, n, LNV_PROP_CROSS_ALIGN, 0u);
    wrap = lnv_lay_prop_bool_(ui, n, LNV_PROP_WRAP, false);
    rtl_mirror = lnv_lay_is_rtl_mirror_(n);
    avail_main = horiz ? content_rect.w : content_rect.h;
    avail_cross = horiz ? content_rect.h : content_rect.w;

    for (i = 0u; i < count; ++i) {
        LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, it->node);
        if (cn == NULL) continue;
        it->m = cn->layout.measured;
        if (it->percent && horiz) it->m.size.x = lnv_lay_taken_(ui, cn, true, avail_main);
        else if (it->percent) it->m.size.y = lnv_lay_taken_(ui, cn, false, avail_main);
        /* Across, too: aligned by what it takes now (KI-2090). */
        if (horiz && lnv_lay_has_percent_(cn, false)) it->m.size.y = fminf(lnv_lay_taken_(ui, cn, false, avail_cross), avail_cross);
        if (!horiz && lnv_lay_has_percent_(cn, true)) it->m.size.x = fminf(lnv_lay_taken_(ui, cn, true, avail_cross), avail_cross);
    }

    if (!wrap) {
        lnv_lay_flex_arrange_line_(self, base, 0u, count, content_rect, horiz, rtl_mirror, gap, main_align,
                                   cross_align, 0.0f, avail_cross);
    } else {
        uint32_t ls = 0u;
        float line_main = 0.0f, line_cross = 0.0f, cross_cursor = 0.0f;
        for (i = 0u; i < count; ++i) {
            const LnvUiFlexItem_ *it = LNV_VEC_AT(&ui->layout_flex_scratch, LnvUiFlexItem_, base + i);
            float im = horiz ? it->m.size.x : it->m.size.y;
            float ic = horiz ? it->m.size.y : it->m.size.x;
            float needed = (i > ls) ? (line_main + gap + im) : im;
            if (i > ls && needed > avail_main + 1e-3f) {
                lnv_lay_flex_arrange_line_(self, base, ls, i, content_rect, horiz, rtl_mirror, gap, main_align,
                                           cross_align, cross_cursor, line_cross);
                if (ui->layout_error != LNV_OK) break;
                cross_cursor += line_cross + gap;
                ls = i;
                line_main = im;
                line_cross = ic;
            } else {
                line_main = needed;
                if (ic > line_cross) line_cross = ic;
            }
        }
        if (ui->layout_error == LNV_OK && ls < count) {
            lnv_lay_flex_arrange_line_(self, base, ls, count, content_rect, horiz, rtl_mirror, gap, main_align,
                                       cross_align, cross_cursor, line_cross);
        }
    }

    ui->layout_flex_scratch.count = base;
}

static LnvMeasureResult lnv_row_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    return lnv_lay_flex_measure_(self, c, true);
}
static void lnv_row_arrange_(const LnvWidgetSelf *self, LnvRect r) { lnv_lay_flex_arrange_(self, r, true); }
static LnvMeasureResult lnv_col_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    return lnv_lay_flex_measure_(self, c, false);
}
static void lnv_col_arrange_(const LnvWidgetSelf *self, LnvRect r) { lnv_lay_flex_arrange_(self, r, false); }

/* ==== 3. Grid Track Layout (auto / star / spans / shared_group / RTL, RFC-0011 §5.3) ========= */

typedef struct LnvUiGridTrackCalc_ {
    LnvGridTrack spec;
    float size;
    float pos;
    bool is_star;
    bool is_auto;
    bool open;                   /* as large as what is in it: "auto", and "fill" where there is no limit to share */
    bool held;                   /* a "fill" track that has its least or largest size instead of its share */
    float star_weight;
    uint32_t shared_group_id;
} LnvUiGridTrackCalc_;

typedef struct LnvUiGridCell_ {
    LnvNode node;
    uint32_t row, col, row_span, col_span;
    float width;                 /* in an open column: what it takes of all the width; 0 for a percentage */
    LnvMeasureResult m;
} LnvUiGridCell_;

static float lnv_lay_shared_group_sync_(LnvUi *ui, uint32_t gid, float measured)
{
    size_t i;
    LnvUiSharedTrackGroup_ fresh;
    if (gid == 0u) return measured;
    for (i = 0u; i < ui->layout_shared_groups.count; ++i) {
        LnvUiSharedTrackGroup_ *g = LNV_VEC_AT(&ui->layout_shared_groups, LnvUiSharedTrackGroup_, i);
        if (g->group_str_id == gid) {
            uint32_t prev_seen = g->seen_count++;
            if (measured > g->max_size + 1e-4f) {
                g->max_size = measured;
                if (prev_seen > 0u) ui->layout_shared_grew = true;
            }
            return g->max_size;
        }
    }
    fresh.group_str_id = gid;
    fresh.max_size = measured;
    fresh.seen_count = 1u;
    if (lnv_vec_push(&ui->layout_shared_groups, &fresh) == LNV_OK) {
        lnv_uival_str_retain_(&ui->strings, gid);
    } else {
        ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
    }
    return measured;
}

static void lnv_lay_grid_init_tracks_(LnvUi *ui, const LnvGridTrack *specs, uint32_t count, float avail, float pct_avail,
                                      float font_size, float scale, LnvUiGridTrackCalc_ *out)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        float resolved = 0.0f;
        memset(&out[i], 0, sizeof(out[i]));
        out[i].spec = specs[i];
        if (specs[i].shared_group != NULL && specs[i].shared_group[0] != '\0') {
            uint32_t gid = 0u;
            if (lnv_uival_intern_(&ui->strings, specs[i].shared_group, strlen(specs[i].shared_group), &gid) == LNV_OK) {
                out[i].shared_group_id = gid;
                /* Interned string stays alive in the track definition; release temporary ref. */
                lnv_uival_str_release_(&ui->strings, gid);
            }
        }
        if (specs[i].size.unit == LNV_UNIT_FILL) {
            out[i].is_star = true;
            out[i].star_weight = specs[i].size.value > 0.0f ? specs[i].size.value : 1.0f;
            out[i].size = specs[i].min_size;
            out[i].open = !isfinite(avail);
        } else if (lnv_lay_resolve_len_(specs[i].size, pct_avail, font_size, scale, &resolved)) {
            out[i].size = lnv_lay_clamp_(fmaxf(0.0f, resolved), specs[i].min_size, specs[i].max_size);
        } else {
            out[i].is_auto = true;
            out[i].open = true;
            out[i].size = specs[i].min_size;
        }
    }
}

/* An open track among these, or, with `star`, one that shares what is left. */
static bool lnv_lay_grid_has_(const LnvUiGridTrackCalc_ *tracks, uint32_t start, uint32_t span, bool star)
{
    uint32_t i;
    for (i = start; i < start + span; ++i) {
        if (tracks[i].open || (star && tracks[i].is_star)) return true;
    }
    return false;
}

/* What is in a cell needs `desired`: the open tracks under it grow. Not beside a track that shares what is left, which has
 * the room (as in WPF), up to its largest size. */
static void lnv_lay_grid_distribute_span_(LnvUiGridTrackCalc_ *tracks, uint32_t start, uint32_t span, float gap,
                                          float desired)
{
    float cur = span > 1u ? gap * (float)(span - 1u) : 0.0f;
    uint32_t i;
    int turn;
    for (i = start; i < start + span; ++i) {
        cur += tracks[i].size;
        if (tracks[i].is_star && !tracks[i].open) {
            if (!isfinite(tracks[i].spec.max_size)) return;
            cur += tracks[i].spec.max_size - tracks[i].size;
        }
    }
    /* Without a limit it is the same: first the "fill" tracks under it grow, then the "auto" ones. Else the "auto" ones would be
     * smaller when the grid is arranged, in the room that came out here. */
    for (turn = 0; turn < 2; ++turn) {
        uint32_t open_cnt = 0u;
        for (i = start; i < start + span; ++i) {
            if (tracks[i].open && tracks[i].is_star == (turn == 0) && tracks[i].size < tracks[i].spec.max_size) open_cnt++;
        }
        while (desired > cur && open_cnt > 0u) {
            const float add = (desired - cur) / (float)open_cnt;
            uint32_t full = 0u;
            for (i = start; i < start + span; ++i) {
                LnvUiGridTrackCalc_ *const t = &tracks[i];
                if (t->open && t->is_star == (turn == 0) && t->size < t->spec.max_size) {
                    const float before = t->size;
                    t->size = lnv_lay_clamp_(before + add, t->spec.min_size, t->spec.max_size);
                    cur += t->size - before;
                    if (t->size >= t->spec.max_size) full++;
                }
            }
            if (full == 0u) return; /* all of it has found room; else the others get what did not fit in these */
            open_cnt -= full;
        }
    }
}

/* The sizes of the "fill" tracks, when those of the others are known. */
static void lnv_lay_grid_solve_stars_(LnvUiGridTrackCalc_ *tracks, uint32_t count, float avail, float gap)
{
    float used = count > 1u ? gap * (float)(count - 1u) : 0.0f;
    float weights = 0.0f, unit = 0.0f;
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        if (tracks[i].is_star) {
            weights += tracks[i].star_weight;
            unit = fmaxf(unit, tracks[i].size / tracks[i].star_weight);
        } else {
            used += tracks[i].size;
        }
    }
    if (!isfinite(avail)) { /* as small as the proportions and what is in them allow */
        for (i = 0u; i < count; ++i) {
            if (tracks[i].is_star) tracks[i].size = lnv_lay_clamp_(unit * tracks[i].star_weight, tracks[i].spec.min_size, tracks[i].spec.max_size);
        }
        return;
    }
    /* Each one gets its share. Those that a least or a largest size holds back have that, and the others share the rest, as in CSS
     * and WPF: first the least sizes if all of them together take more than there is, else the largest ones. In a room that came
     * out above, without a limit, that gives the same sizes. */
    while (weights > 0.0f) {
        float over = 0.0f, left = 0.0f;
        bool any = false;
        unit = fmaxf(0.0f, avail - used) / weights;
        for (i = 0u; i < count; ++i) {
            if (!tracks[i].is_star || tracks[i].held) continue;
            tracks[i].size = lnv_lay_clamp_(unit * tracks[i].star_weight, tracks[i].spec.min_size, tracks[i].spec.max_size);
            over += tracks[i].size - unit * tracks[i].star_weight;
        }
        for (i = 0u; i < count; ++i) {
            const float share = unit * tracks[i].star_weight;
            if (!tracks[i].is_star || tracks[i].held) continue;
            if (over >= 0.0f ? tracks[i].size > share : tracks[i].size < share) {
                tracks[i].held = any = true;
                used += tracks[i].size;
            } else {
                left += tracks[i].star_weight;
            }
        }
        if (!any) return;
        weights = left;
    }
}

/* The room that a cell is measured with on one axis. Over an open track that is all of the grid (or the
 * track's own size when its min exceeds the grid, KI-2103), as long as the `need` that comes out fits:
 * so it is not measured again. A percentage always is of the grid (pct = true, need = 0). */
static LNV_UI_NOINLINE_ float lnv_lay_grid_room_(const LnvUiGridTrackCalc_ *tracks, uint32_t start, uint32_t span,
                                                 float gap, float avail, float need, bool pct)
{
    float size = span > 1u ? gap * (float)(span - 1u) : 0.0f;
    uint32_t i;
    for (i = start; i < start + span; ++i) size += tracks[i].size;
    if (lnv_lay_grid_has_(tracks, start, span, false) && need <= size + 1e-3f) {
        return pct ? avail : fmaxf(avail, size);
    }
    return size;
}

/* The open tracks of one axis get as large as what is in them, then all tracks have their size. */
static void lnv_lay_grid_size_tracks_(LnvUi *ui, LnvUiNode_ *n, size_t track_base, uint32_t count, size_t cell_base, uint32_t cell_cnt,
                                      bool horiz, float gap, float avail)
{
    LnvUiGridTrackCalc_ *const tracks = LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, track_base);
    const LnvUiGridCell_ *const cells = cell_cnt > 0u ? LNV_VEC_AT(&ui->layout_grid_cells, LnvUiGridCell_, cell_base) : NULL;
    uint32_t i, many;
    for (many = 0u; many < 2u; ++many) { /* first what is in one track only */
        for (i = 0u; i < cell_cnt; ++i) {
            const uint32_t start = horiz ? cells[i].col : cells[i].row, span = horiz ? cells[i].col_span : cells[i].row_span;
            if ((span > 1u) != (many == 1u)) continue;
            lnv_lay_grid_distribute_span_(tracks, start, span, gap, horiz ? cells[i].m.size.x : cells[i].m.size.y);
        }
    }
    /* Tracks of one shared_group in all Grids of the UI (RFC-0011 §5.3). */
    for (i = 0u; i < count; ++i) {
        if (tracks[i].shared_group_id != 0u) {
            n->flags |= (uint16_t)LNV_UI_NODE_FLAG_SHARED_GRID;
            tracks[i].size = lnv_lay_clamp_(lnv_lay_shared_group_sync_(ui, tracks[i].shared_group_id, tracks[i].size),
                                            tracks[i].spec.min_size, tracks[i].spec.max_size);
            if (ui->layout_error != LNV_OK) return;
        }
    }
    lnv_lay_grid_solve_stars_(tracks, count, avail, gap);
}

static float lnv_lay_grid_positions_(LnvUiGridTrackCalc_ *tracks, uint32_t count, float gap)
{
    float pos = 0.0f;
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        tracks[i].pos = pos;
        pos += tracks[i].size;
        if (i + 1u < count) pos += gap;
    }
    return pos;
}

static void lnv_lay_grid_solve_(const LnvWidgetSelf *self, LnvUiNode_ *n, LnvConstraints c, bool do_arrange,
                                LnvRect content_rect, LnvMeasureResult *out_res)
{
    LnvUi *ui = self->ui;
    float scale = ui->layout_active_scale > 0.0f ? ui->layout_active_scale
                  : (ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f);
    float font_size = n->inherit_cache.font_size;
    const LnvUiPropEntry_ *p_cols = lnv_uireg_prop_by_id_(ui, LNV_PROP_COLUMNS);
    const LnvUiPropEntry_ *p_rows = lnv_uireg_prop_by_id_(ui, LNV_PROP_ROWS);
    LnvValue v_cols, v_rows;
    LnvGridTrack def_col, def_row;
    const LnvGridTrack *col_specs = &def_col, *row_specs = &def_row;
    uint32_t col_cnt = 1u, row_cnt = 1u;
    float col_gap = fmaxf(0.0f, lnv_lay_prop_float_(ui, n, LNV_PROP_COLUMN_GAP, 0.0f));
    float row_gap = fmaxf(0.0f, lnv_lay_prop_float_(ui, n, LNV_PROP_ROW_GAP, 0.0f));
    size_t track_mark = ui->layout_grid_tracks.count;
    size_t cell_mark = ui->layout_grid_cells.count;
    size_t col_base = track_mark, row_base = track_mark, cell_base = cell_mark;
    uint32_t cell_cnt = 0u, i, step;
    float avail_w = do_arrange ? content_rect.w : c.max_width;
    float avail_h = do_arrange ? content_rect.h : c.max_height;
    /* Percent tracks on an axis measured without an upper bound stay auto during arrange (KI-2102). */
    float pct_avail_w = (do_arrange && (n->layout.has_measured & LNV_UI_LAY_UNBOUNDED_W_) != 0u) ? INFINITY : avail_w;
    float pct_avail_h = (do_arrange && (n->layout.has_measured & LNV_UI_LAY_UNBOUNDED_H_) != 0u) ? INFINITY : avail_h;
    float total_w, total_h;
    LnvNode ch;

    if (ui->layout_error != LNV_OK) return;

    memset(&def_col, 0, sizeof(def_col));
    def_col.size = lnv_length(1.0f, LNV_UNIT_FILL);
    def_col.max_size = INFINITY;
    memset(&def_row, 0, sizeof(def_row));
    def_row.size = lnv_length_auto();
    def_row.max_size = INFINITY;

    if (p_cols != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p_cols, &v_cols);
        if (v_cols.type == LNV_VALUE_TRACKS && v_cols.u.tracks.count > 0u && v_cols.u.tracks.items != NULL) {
            col_specs = v_cols.u.tracks.items;
            col_cnt = v_cols.u.tracks.count;
        }
    }
    if (p_rows != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p_rows, &v_rows);
        if (v_rows.type == LNV_VALUE_TRACKS && v_rows.u.tracks.count > 0u && v_rows.u.tracks.items != NULL) {
            row_specs = v_rows.u.tracks.items;
            row_cnt = v_rows.u.tracks.count;
        }
    }

    if (!lnv_lay_scratch_push_n_(ui, &ui->layout_grid_tracks, (size_t)col_cnt, &col_base) ||
        !lnv_lay_scratch_push_n_(ui, &ui->layout_grid_tracks, (size_t)row_cnt, &row_base) ||
        !lnv_lay_scratch_push_n_(ui, &ui->layout_grid_cells, (size_t)n->child_count, &cell_base)) {
        goto cleanup;
    }

    lnv_lay_grid_init_tracks_(ui, col_specs, col_cnt, avail_w, pct_avail_w, font_size, scale,
                              LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, col_base));
    lnv_lay_grid_init_tracks_(ui, row_specs, row_cnt, avail_h, pct_avail_h, font_size, scale,
                              LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, row_base));

    /* Collect non-collapsed cells with attached Grid.row/column/rowSpan/columnSpan. */
    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            int32_t r_idx = lnv_lay_prop_int_(ui, cn, LNV_PROP_GRID_ROW, 0);
            int32_t c_idx = lnv_lay_prop_int_(ui, cn, LNV_PROP_GRID_COLUMN, 0);
            int32_t r_sp = lnv_lay_prop_int_(ui, cn, LNV_PROP_GRID_ROW_SPAN, 1);
            int32_t c_sp = lnv_lay_prop_int_(ui, cn, LNV_PROP_GRID_COLUMN_SPAN, 1);
            uint32_t ri = r_idx < 0 ? 0u : ((uint32_t)r_idx >= row_cnt ? row_cnt - 1u : (uint32_t)r_idx);
            uint32_t ci = c_idx < 0 ? 0u : ((uint32_t)c_idx >= col_cnt ? col_cnt - 1u : (uint32_t)c_idx);
            uint32_t rs = r_sp < 1 ? 1u : (uint32_t)r_sp;
            uint32_t cs = c_sp < 1 ? 1u : (uint32_t)c_sp;
            LnvUiGridCell_ *ce = LNV_VEC_AT(&ui->layout_grid_cells, LnvUiGridCell_, cell_base + cell_cnt);
            if (ri + rs > row_cnt) rs = row_cnt - ri;
            if (ci + cs > col_cnt) cs = col_cnt - ci;
            ce->node = ch;
            ce->row = ri;
            ce->col = ci;
            ce->row_span = rs;
            ce->col_span = cs;
            ce->width = 0.0f;
            ce->m = cn->layout.measured;
            cell_cnt++;
        }
        ch = cn->next_sibling;
    }

    n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_SHARED_GRID);
    /* The columns first: how high text is depends on them. Step 0 measures what is in an open column, step 1 what is in an
     * open row, step 2 the rest; what has the same room as before is not measured again (RFC-0011 §5.3). */
    for (step = 0u; step < 3u; ++step) {
        for (i = 0u; i < cell_cnt && !do_arrange; ++i) {
            const LnvUiGridCell_ ce = *LNV_VEC_AT(&ui->layout_grid_cells, LnvUiGridCell_, cell_base + i);
            const LnvUiGridTrackCalc_ *const cols = LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, col_base);
            const LnvUiGridTrackCalc_ *const rows = LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, row_base);
            const LnvUiNode_ *const cn = lnv_ui_get_node_(ui, ce.node);
            const bool in_col = lnv_lay_grid_has_(cols, ce.col, ce.col_span, false), in_row = lnv_lay_grid_has_(rows, ce.row, ce.row_span, false);
            const bool pct_x = cn != NULL && lnv_lay_has_percent_(cn, true);
            const bool pct_y = cn != NULL && lnv_lay_has_percent_(cn, false);
            LnvConstraints cc = {0.0f, avail_w, 0.0f, avail_h};
            LnvMeasureResult cm;
            if (cn == NULL || (step == 0u && !in_col) || (step == 1u && !in_row)) continue;
            cc.max_width = lnv_lay_grid_room_(cols, ce.col, ce.col_span, col_gap, avail_w, step > 0u ? ce.width : 0.0f, pct_x);
            if (step == 2u) cc.max_height = lnv_lay_grid_room_(rows, ce.row, ce.row_span, row_gap, avail_h, in_row && !pct_y ? ce.m.size.y : 0.0f, pct_y);
            else if (!lnv_lay_grid_has_(rows, ce.row, ce.row_span, true) || in_row) cc.max_height = lnv_lay_grid_room_(rows, ce.row, ce.row_span, row_gap, avail_h, 0.0f, pct_y);
            cm = lnv_widget_measure_child(self, ce.node, cc);
            if (ui->layout_error != LNV_OK) goto cleanup;
            LNV_VEC_AT(&ui->layout_grid_cells, LnvUiGridCell_, cell_base + i)->m = cm;
            if (step == 0u && !lnv_lay_has_percent_(cn, true)) LNV_VEC_AT(&ui->layout_grid_cells, LnvUiGridCell_, cell_base + i)->width = cm.size.x;
        }
        if (step == 0u) lnv_lay_grid_size_tracks_(ui, n, col_base, col_cnt, cell_base, cell_cnt, true, col_gap, avail_w);
        else if (step == 1u) lnv_lay_grid_size_tracks_(ui, n, row_base, row_cnt, cell_base, cell_cnt, false, row_gap, avail_h);
        if (ui->layout_error != LNV_OK) goto cleanup;
    }

    total_w = lnv_lay_grid_positions_(LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, col_base), col_cnt,
                                      col_gap);
    total_h = lnv_lay_grid_positions_(LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, row_base), row_cnt,
                                      row_gap);

    if (do_arrange) {
        bool rtl_mirror = lnv_lay_is_rtl_mirror_(n);
        for (i = 0u; i < cell_cnt; ++i) {
            const LnvUiGridCell_ *ce = LNV_VEC_AT(&ui->layout_grid_cells, LnvUiGridCell_, cell_base + i);
            const LnvUiGridTrackCalc_ *cols = LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, col_base);
            const LnvUiGridTrackCalc_ *rows = LNV_VEC_AT(&ui->layout_grid_tracks, LnvUiGridTrackCalc_, row_base);
            LnvNode cn_h = ce->node;
            float x = cols[ce->col].pos;
            float y = rows[ce->row].pos;
            uint32_t last_c = ce->col + ce->col_span - 1u;
            uint32_t last_r = ce->row + ce->row_span - 1u;
            float w = (cols[last_c].pos + cols[last_c].size) - x;
            float h = (rows[last_r].pos + rows[last_r].size) - y;
            float ax = rtl_mirror ? (content_rect.x + content_rect.w - (x + w)) : (content_rect.x + x);
            LnvVec2 percent_of = lnv_vec2(w, h); /* the cell; an "auto" track is as large as its cells, so there it is the grid */
            uint32_t k;
            for (k = ce->col; k <= last_c; ++k) {
                if (cols[k].is_auto) percent_of.x = avail_w;
            }
            for (k = ce->row; k <= last_r; ++k) {
                if (rows[k].is_auto) percent_of.y = avail_h;
            }
            lnv_uilay_arrange_child_(self, cn_h, lnv_rect(ax, content_rect.y + y, w, h), percent_of, false);
            if (ui->layout_error != LNV_OK) goto cleanup;
        }
    } else if (out_res != NULL) {
        out_res->size = lnv_vec2(total_w, total_h);
        out_res->baseline = NAN;
    }

cleanup:
    ui->layout_grid_cells.count = cell_mark;
    ui->layout_grid_tracks.count = track_mark;
}

static LnvMeasureResult lnv_grid_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult res = {lnv_vec2(0.0f, 0.0f), NAN};
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL) lnv_lay_grid_solve_(self, n, c, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), &res);
    return res;
}

static void lnv_grid_arrange_(const LnvWidgetSelf *self, LnvRect r)
{
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvConstraints dummy = {0.0f, r.w, 0.0f, r.h};
    if (n != NULL) lnv_lay_grid_solve_(self, n, dummy, true, r, NULL);
}

/* ==== 4. Stack Layout (RFC-0011 §5.3) ======================================================== */

LNV_UI_NOINLINE_ float lnv_uilay_child_baseline_(const LnvUi *ui, const LnvUiNode_ *cn, float slot_h,
                                                 float child_measured_h, float child_baseline, bool center_if_smaller)
{
    uint8_t va;
    float my, avail_h, placed_h, spare;
    if (isnan(child_baseline) || cn == NULL) return child_baseline;
    va = cn->layout_cache.v_align;
    my = cn->layout_cache.margin.top + cn->layout_cache.margin.bottom;
    avail_h = fmaxf(0.0f, slot_h - my);
    placed_h = child_measured_h;
    if (cn->layout_cache.height.unit == LNV_UNIT_FILL) {
        float scale = lnv_lay_scale_(ui);
        float fs = cn->inherit_cache.font_size;
        float min_h = lnv_lay_min_len_(cn->layout_cache.min_height, avail_h, fs, scale);
        float max_h = lnv_lay_max_len_(cn->layout_cache.max_height, avail_h, fs, scale);
        placed_h = lnv_lay_clamp_(avail_h, min_h, max_h) + my;
    }
    spare = fmaxf(0.0f, slot_h - placed_h);
    if (va == 3u) return child_baseline + spare;
    if (va == 2u || (va == 0u && center_if_smaller && cn->layout_cache.height.unit != LNV_UNIT_FILL)) {
        return child_baseline + spare * 0.5f;
    }
    return child_baseline;
}

static LnvMeasureResult lnv_stack_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvMeasureResult out = {lnv_vec2(0.0f, 0.0f), NAN};
    LnvNode ch;
    const LnvUiNode_ *bl_node = NULL;
    float bl_h = 0.0f;
    LnvConstraints cc = {0.0f, c.max_width, 0.0f, c.max_height};
    if (n == NULL) return out;
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        LnvMeasureResult cm;
        if (cn == NULL) break;
        cm = lnv_widget_measure_child(self, ch, cc);
        if (cm.size.x > out.size.x) out.size.x = cm.size.x;
        if (cm.size.y > out.size.y) out.size.y = cm.size.y;
        if (isnan(out.baseline) && !isnan(cm.baseline)) {
            out.baseline = cm.baseline;
            bl_node = cn;
            bl_h = cm.size.y;
        }
        ch = cn->next_sibling;
    }
    if (bl_node != NULL) {
        float slot_h = lnv_lay_clamp_(out.size.y, c.min_height, c.max_height);
        out.baseline = lnv_uilay_child_baseline_(ui, bl_node, slot_h, bl_h, out.baseline, false);
    }
    return out;
}

static void lnv_stack_arrange_(const LnvWidgetSelf *self, LnvRect r)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvNode ch;
    if (n == NULL) return;
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        lnv_widget_arrange_child(self, ch, r);
        ch = cn->next_sibling;
    }
}

/* ==== 5. Absolute Coordinate Layout (No RTL Swap, RFC-0011 §5.2–§5.3) ======================== */

typedef struct LnvUiAbsoluteEdges_ {
    float left, top, right, bottom; /* DIP; 0 if not given */
    bool has_l, has_t, has_r, has_b;
} LnvUiAbsoluteEdges_;

static LnvUiAbsoluteEdges_ lnv_absolute_edges_(const LnvUi *ui, const LnvUiNode_ *cn, float w, float h)
{
    const float fs = cn->inherit_cache.font_size, scale = lnv_lay_scale_(ui);
    LnvUiAbsoluteEdges_ e;
    memset(&e, 0, sizeof(e));
    e.has_l = lnv_lay_resolve_len_(lnv_lay_prop_length_(ui, cn, LNV_PROP_ABSOLUTE_LEFT), w, fs, scale, &e.left);
    e.has_t = lnv_lay_resolve_len_(lnv_lay_prop_length_(ui, cn, LNV_PROP_ABSOLUTE_TOP), h, fs, scale, &e.top);
    e.has_r = lnv_lay_resolve_len_(lnv_lay_prop_length_(ui, cn, LNV_PROP_ABSOLUTE_RIGHT), w, fs, scale, &e.right);
    e.has_b = lnv_lay_resolve_len_(lnv_lay_prop_length_(ui, cn, LNV_PROP_ABSOLUTE_BOTTOM), h, fs, scale, &e.bottom);
    return e;
}

static LnvMeasureResult lnv_absolute_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvMeasureResult out = {lnv_vec2(0.0f, 0.0f), NAN};
    LnvNode ch;
    if (n == NULL) return out;
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            const LnvUiAbsoluteEdges_ e = lnv_absolute_edges_(ui, cn, c.max_width, c.max_height);
            LnvConstraints cc = {0.0f, c.max_width, 0.0f, c.max_height};
            LnvMeasureResult cm;
            /* Between two edges it only gets what is there: the lines of a text depend on that. */
            if (e.has_l && e.has_r) cc.max_width = fmaxf(0.0f, c.max_width - e.left - e.right);
            if (e.has_t && e.has_b) cc.max_height = fmaxf(0.0f, c.max_height - e.top - e.bottom);
            cm = lnv_widget_measure_child(self, ch, cc);
            out.size.x = fmaxf(out.size.x, e.left + cm.size.x + e.right);
            out.size.y = fmaxf(out.size.y, e.top + cm.size.y + e.bottom);
        }
        ch = cn->next_sibling;
    }
    return out;
}

static void lnv_absolute_arrange_(const LnvWidgetSelf *self, LnvRect r)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    /* Percent edges on an axis measured without an upper bound stay unset (0) during arrange (KI-2102). */
    float edge_w, edge_h;
    LnvNode ch;
    if (n == NULL) return;
    edge_w = (n->layout.has_measured & LNV_UI_LAY_UNBOUNDED_W_) != 0u ? INFINITY : r.w;
    edge_h = (n->layout.has_measured & LNV_UI_LAY_UNBOUNDED_H_) != 0u ? INFINITY : r.h;
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            const LnvUiAbsoluteEdges_ e = lnv_absolute_edges_(ui, cn, edge_w, edge_h);
            float cx, cy, cw, ch_s;

            if (e.has_l && e.has_r) {
                cx = r.x + e.left;
                cw = fmaxf(0.0f, r.w - e.left - e.right);
            } else if (e.has_l) {
                cx = r.x + e.left;
                cw = lnv_lay_taken_(ui, cn, true, r.w);
            } else if (e.has_r) {
                cw = lnv_lay_taken_(ui, cn, true, r.w);
                cx = r.x + r.w - e.right - cw;
            } else {
                cx = r.x;
                cw = lnv_lay_taken_(ui, cn, true, r.w);
            }

            if (e.has_t && e.has_b) {
                cy = r.y + e.top;
                ch_s = fmaxf(0.0f, r.h - e.top - e.bottom);
            } else if (e.has_t) {
                cy = r.y + e.top;
                ch_s = lnv_lay_taken_(ui, cn, false, r.h);
            } else if (e.has_b) {
                ch_s = lnv_lay_taken_(ui, cn, false, r.h);
                cy = r.y + r.h - e.bottom - ch_s;
            } else {
                cy = r.y;
                ch_s = lnv_lay_taken_(ui, cn, false, r.h);
            }

            /* Between two edges that are given there is that much room; else it is that of the container. */
            lnv_uilay_arrange_child_(self, ch, lnv_rect(cx, cy, cw, ch_s),
                                     lnv_vec2(e.has_l && e.has_r ? cw : r.w, e.has_t && e.has_b ? ch_s : r.h), false);
        }
        ch = cn->next_sibling;
    }
}

/* ==== 6. Dock Layout (Edge Docking + RTL Mirror, RFC-0011 §5.2–§5.3) ========================= */

static LnvMeasureResult lnv_dock_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvMeasureResult out = {lnv_vec2(0.0f, 0.0f), NAN};
    float used_w = 0.0f, used_h = 0.0f, acc_w = 0.0f, acc_h = 0.0f;
    bool last_fill;
    LnvNode ch, last_visible = {0u};
    if (n == NULL) return out;
    last_fill = lnv_lay_prop_bool_(ui, n, LNV_PROP_LAST_CHILD_FILL, true);

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) last_visible = ch;
        ch = cn->next_sibling;
    }

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            uint32_t side = lnv_lay_prop_enum_(ui, cn, LNV_PROP_DOCK_SIDE, 0u);
            LnvConstraints cc;
            LnvMeasureResult cm;
            if (last_fill && ch.id == last_visible.id) side = 4u;
            cc.min_width = 0.0f;
            cc.min_height = 0.0f;
            cc.max_width = isfinite(c.max_width) ? fmaxf(0.0f, c.max_width - used_w) : INFINITY;
            cc.max_height = isfinite(c.max_height) ? fmaxf(0.0f, c.max_height - used_h) : INFINITY;
            cm = lnv_widget_measure_child(self, ch, cc);
            if (side == 0u || side == 2u) { /* left / right */
                if (used_h + cm.size.y > acc_h) acc_h = used_h + cm.size.y;
                used_w += cm.size.x;
            } else if (side == 1u || side == 3u) { /* top / bottom */
                if (used_w + cm.size.x > acc_w) acc_w = used_w + cm.size.x;
                used_h += cm.size.y;
            } else { /* fill */
                if (used_w + cm.size.x > acc_w) acc_w = used_w + cm.size.x;
                if (used_h + cm.size.y > acc_h) acc_h = used_h + cm.size.y;
            }
        }
        ch = cn->next_sibling;
    }
    out.size.x = fmaxf(acc_w, used_w);
    out.size.y = fmaxf(acc_h, used_h);
    return out;
}

static void lnv_dock_arrange_(const LnvWidgetSelf *self, LnvRect r)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    bool last_fill, rtl_mirror;
    float left = r.x, top = r.y, right = r.x + r.w, bottom = r.y + r.h;
    LnvNode ch, last_visible = {0u};
    if (n == NULL) return;
    last_fill = lnv_lay_prop_bool_(ui, n, LNV_PROP_LAST_CHILD_FILL, true);
    rtl_mirror = lnv_lay_is_rtl_mirror_(n);

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) last_visible = ch;
        ch = cn->next_sibling;
    }

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            uint32_t side = lnv_lay_prop_enum_(ui, cn, LNV_PROP_DOCK_SIDE, 0u);
            float rw = fmaxf(0.0f, right - left);
            float rh = fmaxf(0.0f, bottom - top);
            LnvRect slot;
            if (last_fill && ch.id == last_visible.id) side = 4u;
            if (rtl_mirror) {
                if (side == 0u) side = 2u;
                else if (side == 2u) side = 0u;
            }
            if (side == 0u) { /* left */
                float cw = fminf(lnv_lay_taken_(ui, cn, true, rw), rw);
                slot = lnv_rect(left, top, cw, rh);
                left += cw;
            } else if (side == 1u) { /* top */
                float ch_s = fminf(lnv_lay_taken_(ui, cn, false, rh), rh);
                slot = lnv_rect(left, top, rw, ch_s);
                top += ch_s;
            } else if (side == 2u) { /* right */
                float cw = fminf(lnv_lay_taken_(ui, cn, true, rw), rw);
                slot = lnv_rect(right - cw, top, cw, rh);
                right -= cw;
            } else if (side == 3u) { /* bottom */
                float ch_s = fminf(lnv_lay_taken_(ui, cn, false, rh), rh);
                slot = lnv_rect(left, bottom - ch_s, rw, ch_s);
                bottom -= ch_s;
            } else { /* fill */
                slot = lnv_rect(left, top, rw, rh);
            }
            lnv_uilay_arrange_child_(self, ch, slot, lnv_vec2(rw, rh), false); /* of the room that was left */
        }
        ch = cn->next_sibling;
    }
}

/* ==== 7. ScrollView Layout & Scroll APIs (RFC-0011 §5.3) ===================================== */

static LnvVec2 lnv_scroll_get_offset_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SCROLL_OFFSET);
    LnvValue v;
    if (pe == NULL) return lnv_vec2(0.0f, 0.0f);
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_POINT ? v.u.vec2 : lnv_vec2(0.0f, 0.0f);
}

/* NULL: not that of a ScrollView. */
static LnvUiScrollViewState_ *lnv_scroll_state_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return (LnvUiScrollViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_SCROLL_VIEW);
}

static LnvMeasureResult lnv_scroll_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiScrollViewState_ *sv = lnv_scroll_state_(ui, n);
    LnvMeasureResult out = {lnv_vec2(0.0f, 0.0f), NAN};
    uint32_t sx, sy;
    LnvConstraints cc;
    LnvThickness ins;
    if (n == NULL) return out;
    sx = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_X, 0u);
    sy = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_Y, 1u);
    ins = lnv_uiscroll_insets_(ui, n);
    cc.min_width = 0.0f;
    cc.min_height = 0.0f;
    cc.max_width = (sx != 0u) ? INFINITY : fmaxf(0.0f, c.max_width - ins.left - ins.right);
    cc.max_height = (sy != 0u) ? INFINITY : fmaxf(0.0f, c.max_height - ins.top - ins.bottom);

    if (n->first_child.id != 0u) {
        LnvMeasureResult cm = lnv_widget_measure_child(self, n->first_child, cc);
        cm.size.x += ins.left + ins.right;
        cm.size.y += ins.top + ins.bottom;
        if (sv != NULL) sv->content_size = cm.size;
        out.size.x = isfinite(c.max_width) ? fminf(cm.size.x, c.max_width) : cm.size.x;
        out.size.y = isfinite(c.max_height) ? fminf(cm.size.y, c.max_height) : cm.size.y;
    } else if (sv != NULL) {
        sv->content_size = lnv_vec2(0.0f, 0.0f);
    }
    return out;
}

LnvThickness lnv_uilay_border_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_BORDER_THICKNESS);
    LnvThickness out = lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f);
    LnvValue v;
    if (p == NULL) return out;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    if (v.type != LNV_VALUE_THICKNESS) return out;
    out.left = fmaxf(0.0f, v.u.thickness.left);
    out.top = fmaxf(0.0f, v.u.thickness.top);
    out.right = fmaxf(0.0f, v.u.thickness.right);
    out.bottom = fmaxf(0.0f, v.u.thickness.bottom);
    return out;
}

/* ==== Sticky Positioning in ScrollView (T6-FX-10, RFC-0050 §2) =============================== */

static size_t lnv_uisticky_find_(const LnvUi *ui, uint64_t node_id)
{
    const LnvUiStickyEntry_ *ents = (const LnvUiStickyEntry_ *)ui->sticky_nodes.data;
    size_t i;
    for (i = 0u; i < ui->sticky_nodes.count; ++i) {
        if (ents[i].node.id == node_id) return i;
    }
    return SIZE_MAX;
}

static void lnv_uisticky_swap_remove_(LnvUi *ui, size_t idx)
{
    LnvUiStickyEntry_ *ents = (LnvUiStickyEntry_ *)ui->sticky_nodes.data;
    size_t last = ui->sticky_nodes.count - 1u;
    if (idx < last) ents[idx] = ents[last];
    ui->sticky_nodes.count = last;
}

void lnv_uisticky_sync_node_(LnvUi *ui, LnvUiNode_ *n, uint8_t mode)
{
    if (ui == NULL || n == NULL) return;
    mode &= LNV_UI_STICKY_MODE_MASK_;
    if (mode == 0u) {
        lnv_uisticky_remove_(ui, n);
        return;
    }
    n->layout_cache.sticky = (uint8_t)((n->layout_cache.sticky & (uint8_t)(0xFFu ^ LNV_UI_STICKY_MODE_MASK_)) | mode);
    if ((n->layout_cache.sticky & LNV_UI_STICKY_IN_LIST_) == 0u) {
        if (lnv_uisticky_find_(ui, n->self_handle.id) != SIZE_MAX) {
            n->layout_cache.sticky |= (uint8_t)LNV_UI_STICKY_IN_LIST_;
        } else {
            LnvUiStickyEntry_ e;
            memset(&e, 0, sizeof(e));
            e.node = n->self_handle;
            if (lnv_vec_push(&ui->sticky_nodes, &e) == LNV_OK) {
                n->layout_cache.sticky |= (uint8_t)LNV_UI_STICKY_IN_LIST_;
            }
        }
    }
}

void lnv_uisticky_remove_(LnvUi *ui, LnvUiNode_ *n)
{
    size_t idx;
    if (ui == NULL || n == NULL) return;
    idx = lnv_uisticky_find_(ui, n->self_handle.id);
    if (idx != SIZE_MAX) {
        LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, idx);
        if (e->shift_y != 0.0f && n->layout.has_arranged != 0u) {
            n->layout.bounds.y -= e->shift_y;
        }
        lnv_uisticky_swap_remove_(ui, idx);
    }
    n->layout_cache.sticky = 0u;
}

void lnv_uisticky_reset_node_(LnvUi *ui, LnvUiNode_ *n)
{
    size_t idx;
    if (ui == NULL || n == NULL) return;
    idx = lnv_uisticky_find_(ui, n->self_handle.id);
    if (idx != SIZE_MAX) {
        LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, idx);
        if (e->shift_y != 0.0f && n->layout.has_arranged != 0u) {
            n->layout.bounds.y -= e->shift_y;
        }
        e->shift_y = 0.0f;
        e->scroll_view.id = 0u;
    }
    n->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
}

static float lnv_uisticky_clear_shift_(LnvUi *ui, LnvUiNode_ *n)
{
    float old = 0.0f;
    size_t idx = lnv_uisticky_find_(ui, n->self_handle.id);
    if (idx != SIZE_MAX) {
        LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, idx);
        old = e->shift_y;
        e->shift_y = 0.0f;
        e->scroll_view.id = 0u;
    }
    n->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
    return old;
}

float lnv_uisticky_shift_(const LnvUi *ui, const LnvUiNode_ *n)
{
    size_t idx;
    if (ui == NULL || n == NULL || (n->layout_cache.sticky & LNV_UI_STICKY_STUCK_) == 0u) return 0.0f;
    idx = lnv_uisticky_find_(ui, n->self_handle.id);
    if (idx == SIZE_MAX) return 0.0f;
    return LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, idx)->shift_y;
}

/* Nearest scrolling ancestor of `n` (stopping at any scroll widget, popup, or viewport root).
 * Sets `*out_depth` (hops to owner) and `*out_vis` (entire chain below owner is visible & arranged). */
static const LnvUiNode_ *lnv_uisticky_owner_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t *out_depth, bool *out_vis)
{
    const LnvUiNode_ *cur = n;
    uint32_t depth = 0u;
    bool vis;
    *out_depth = 0u;
    *out_vis = false;
    if (n == NULL || (n->flags & (LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) return NULL;
    vis = (n->layout_cache.visibility == 0u && (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u &&
           n->layout.has_arranged != 0u);
    while (cur->parent.id != 0u && depth < LNV_UI_MAX_DEPTH) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, cur->parent);
        const LnvUiClassEntry_ *cls;
        const LnvUiClassHooks_ *hooks;
        if (pn == NULL) return NULL;
        depth++;
        cls = lnv_uireg_class_by_slot_(ui, pn->class_slot);
        hooks = cls != NULL ? cls->hooks : NULL;
        if (hooks != NULL && (hooks->scroll_range != NULL || hooks->area != NULL)) {
            *out_depth = depth;
            *out_vis = vis;
            return pn;
        }
        if (pn->layout_cache.visibility != 0u || (pn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u ||
            pn->layout.has_arranged == 0u) {
            vis = false;
        }
        if ((pn->flags & (LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) return NULL;
        cur = pn;
    }
    return NULL;
}

static LNV_UI_NOINLINE_ void lnv_uisticky_apply_scroll_(LnvUi *ui, LnvUiNode_ *sv_node,
                                                        const LnvUiScrollViewState_ *sv, LnvRect r, bool can_scroll_y)
{
    size_t i = 0u;
    uint32_t min_d = UINT32_MAX, max_d = 0u, d;
    bool any = false;

    /* Pass 1: prune dead entries and undo any previous shift belonging to `sv_node`. */
    while (i < ui->sticky_nodes.count) {
        LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, i);
        LnvUiNode_ *n = lnv_ui_get_node_(ui, e->node);
        const LnvUiNode_ *owner;
        uint32_t depth = 0u;
        bool vis = false;
        if (n == NULL || (n->flags & LNV_UI_NODE_FLAG_DESTROYING) != 0u) {
            lnv_uisticky_swap_remove_(ui, i);
            continue;
        }
        owner = lnv_uisticky_owner_(ui, n, &depth, &vis);
        if (owner != sv_node) {
            if (e->scroll_view.id == sv_node->self_handle.id) {
                if (e->shift_y != 0.0f && n->layout.has_arranged != 0u) n->layout.bounds.y -= e->shift_y;
                e->shift_y = 0.0f;
                e->scroll_view.id = 0u;
                n->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
            }
            i++;
            continue;
        }
        if (e->shift_y != 0.0f && n->layout.has_arranged != 0u) n->layout.bounds.y -= e->shift_y;
        e->shift_y = 0.0f;
        e->scroll_view.id = 0u;
        n->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
        if (can_scroll_y && vis && (n->layout_cache.sticky & LNV_UI_STICKY_MODE_MASK_) != 0u && n->parent.id != 0u) {
            if (depth < min_d) min_d = depth;
            if (depth > max_d) max_d = depth;
            any = true;
        }
        i++;
    }
    if (!any) return;

    /* Pass 2: compute and bake shifts top-down (shallowest depth first) so nested sticky nodes compose cleanly. */
    for (d = min_d; d <= max_d; ++d) {
        for (i = 0u; i < ui->sticky_nodes.count; ++i) {
            LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, i);
            LnvUiNode_ *n = lnv_ui_get_node_(ui, e->node);
            LnvUiNode_ *pn;
            const LnvUiNode_ *cur;
            uint32_t depth = 0u;
            bool vis = false;
            float parent_y = 0.0f, p_top, p_bot, orig_top, orig_bot, sticky_off, shift = 0.0f;
            uint8_t mode;

            if (n == NULL) continue;
            if (lnv_uisticky_owner_(ui, n, &depth, &vis) != sv_node || !vis || depth != d) continue;
            mode = (uint8_t)(n->layout_cache.sticky & LNV_UI_STICKY_MODE_MASK_);
            if (mode == 0u) continue;
            pn = lnv_ui_get_node_(ui, n->parent);
            if (pn == NULL) continue;

            for (cur = pn; cur != NULL && cur != sv_node; cur = lnv_ui_get_node_(ui, cur->parent)) {
                parent_y += cur->layout.bounds.y;
            }
            if (pn == sv_node) {
                p_top = r.y;
                p_bot = r.y + r.h;
            } else {
                LnvThickness pinset;
                lnv_lay_node_insets_(ui, pn, &pinset);
                p_top = parent_y + pinset.top;
                p_bot = parent_y + pn->layout.bounds.h - pinset.bottom;
            }

            orig_top = parent_y + n->layout.bounds.y;
            orig_bot = orig_top + n->layout.bounds.h;
            sticky_off = lnv_lay_clamp_(lnv_lay_prop_float_(ui, n, LNV_PROP_STICKY_OFFSET, 0.0f), 0.0f, 10000.0f);
            if (mode == LNV_PROP_STICKY_TOP) {
                float line = r.y + sv->insets.top + sticky_off;
                float max_s = p_bot - orig_bot;
                if (max_s > 0.0f) shift = lnv_lay_clamp_(line - orig_top, 0.0f, max_s);
            } else if (mode == LNV_PROP_STICKY_BOTTOM) {
                float line = r.y + r.h - sv->insets.bottom - sticky_off;
                float max_up = orig_top - p_top;
                if (max_up > 0.0f) shift = -lnv_lay_clamp_(orig_bot - line, 0.0f, max_up);
            }

            if (shift != 0.0f) {
                n->layout.bounds.y += shift;
                e->shift_y = shift;
                e->scroll_view = sv_node->self_handle;
                n->layout_cache.sticky |= (uint8_t)LNV_UI_STICKY_STUCK_;
                pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
            }
        }
    }
}

void lnv_uisticky_reconcile_(LnvUi *ui)
{
    size_t i = 0u;
    while (i < ui->sticky_nodes.count) {
        LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, i);
        LnvUiNode_ *n = lnv_ui_get_node_(ui, e->node);
        const LnvUiNode_ *owner;
        uint32_t depth = 0u;
        bool vis = false;
        if (n == NULL || (n->flags & LNV_UI_NODE_FLAG_DESTROYING) != 0u) {
            lnv_uisticky_swap_remove_(ui, i);
            continue;
        }
        if (e->shift_y != 0.0f || (n->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u) {
            owner = lnv_uisticky_owner_(ui, n, &depth, &vis);
            if (owner == NULL || owner->self_handle.id != e->scroll_view.id || !vis ||
                lnv_scroll_state_(ui, owner) == NULL || lnv_lay_prop_enum_(ui, owner, LNV_PROP_SCROLL_Y, 1u) == 0u) {
                if (e->shift_y != 0.0f && n->layout.has_arranged != 0u) n->layout.bounds.y -= e->shift_y;
                e->shift_y = 0.0f;
                e->scroll_view.id = 0u;
                n->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
                lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
            }
        }
        i++;
    }
}

static void lnv_scroll_arrange_(const LnvWidgetSelf *self, LnvRect r)
{
    LnvUi *ui = self->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiScrollViewState_ *sv = lnv_scroll_state_(ui, n);
    LnvUiNode_ *cn;
    uint32_t sx, sy;
    LnvVec2 off, size, avail;
    LnvThickness ins;
    float space, pad = 0.0f, max_x, max_y;
    LnvVec2 over;
    if (sv == NULL) return;
    sx = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_X, 0u);
    sy = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_Y, 1u);
    cn = lnv_ui_get_node_(ui, n->first_child);
    size = cn != NULL ? cn->layout.measured.size : lnv_vec2(0.0f, 0.0f);
    if (ui->ime_scroll_node.id == n->self_handle.id && ui->ime_scroll_pad_bottom > 0.0f) pad = ui->ime_scroll_pad_bottom;

    sv->inner = r;
    sv->overlay = lnv_uisb_overlay_(ui, n, true);
    if (sv->overlay) {
        LnvThickness border = lnv_uilay_border_(ui, n);
        sv->inner = lnv_rect(border.left, border.top, fmaxf(0.0f, n->layout.bounds.w - border.left - border.right),
                             fmaxf(0.0f, n->layout.bounds.h - border.top - border.bottom));
    }
    ins = lnv_uiscroll_insets_(ui, n);
    space = sv->overlay ? 0.0f : LNV_W_SCROLLBAR_THICKNESS;
    sv->bars[1] = sy == 2u || (sy == 1u && lnv_uiscroll_max_(size.y + pad, ins.top + ins.bottom, r.h) > 0.5);
    sv->bars[0] = sx == 2u || (sx == 1u && lnv_uiscroll_max_(size.x, ins.left + ins.right,
                                                            r.w - (sv->bars[1] ? space : 0.0f)) > 0.5);
    if (sv->bars[0] && sy == 1u && lnv_uiscroll_max_(size.y + pad, ins.top + ins.bottom, r.h - space) > 0.5) {
        sv->bars[1] = true; /* one bar may need the other */
    }
    /* A bar at the edge of the view takes its room from it. One that is further in has content on both of its sides, and
     * is one more thing that the content has to come out from under. */
    if (sv->bars[1]) {
        if (ins.right > 0.0f) ins.right += space;
        else r.w = fmaxf(0.0f, r.w - space);
    }
    if (sv->bars[0]) {
        if (ins.bottom > 0.0f) ins.bottom += space;
        else r.h = fmaxf(0.0f, r.h - space);
    }
    sv->insets = ins;
    sv->viewport_size = lnv_vec2(r.w, r.h);
    if (cn == NULL) return;
    avail = lnv_vec2(fmaxf(0.0f, r.w - ins.left - ins.right), fmaxf(0.0f, r.h - ins.top - ins.bottom));
    if (space > 0.0f && ((sv->bars[1] && sx == 0u) || (sv->bars[0] && sy == 0u))) {
        LnvConstraints cc; /* what cannot scroll has to fit beside the bar */
        cc.min_width = 0.0f;
        cc.min_height = 0.0f;
        cc.max_width = sx != 0u ? INFINITY : avail.x;
        cc.max_height = sy != 0u ? INFINITY : avail.y;
        size = lnv_uilay_measure_node_(ui, cn, cc).size;
    }
    size.x = (sx != 0u) ? fmaxf(avail.x, size.x) : avail.x;
    size.y = ((sy != 0u) ? fmaxf(avail.y, size.y) : avail.y) + pad;
    sv->content_size.x = size.x > 0.0f ? size.x + ins.left + ins.right : r.w;
    sv->content_size.y = size.y > 0.0f ? size.y + ins.top + ins.bottom : r.h;
    max_x = fmaxf(0.0f, sv->content_size.x - r.w);
    max_y = fmaxf(0.0f, sv->content_size.y - r.h);
    off = lnv_scroll_get_offset_(ui, n);
    off.x = lnv_lay_clamp_(off.x, 0.0f, max_x);
    off.y = lnv_lay_clamp_(off.y, 0.0f, max_y);
    over = lnv_uiscroll_over_(ui, n->self_handle);

    lnv_widget_arrange_child(self, n->first_child, lnv_rect(r.x + ins.left - off.x - over.x, r.y + ins.top - off.y - over.y,
                                                            size.x, size.y));
    if (ui->sticky_nodes.count > 0u) lnv_uisticky_apply_scroll_(ui, n, sv, r, sy != 0u);
}

static void lnv_scroll_bars_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollBars_ *out)
{
    const LnvUiScrollViewState_ *sv = (const LnvUiScrollViewState_ *)n->widget_state;
    LnvRect area;
    int a;
    if (sv == NULL) return;
    area = lnv_uiscroll_inside_(sv->inner, lnv_uiscroll_insets_(ui, n));
    for (a = 0; a < 2; ++a) {
        out->shown[a] = sv->bars[a];
        out->area[a] = area;
    }
    out->view[0] = (double)fmaxf(0.0f, sv->viewport_size.x - sv->insets.left - sv->insets.right);
    out->view[1] = (double)fmaxf(0.0f, sv->viewport_size.y - sv->insets.top - sv->insets.bottom);
    if (!sv->overlay) { /* leave the corner free */
        if (sv->bars[1]) out->area[0].w = fmaxf(0.0f, area.w - LNV_W_SCROLLBAR_THICKNESS);
        if (sv->bars[0]) out->area[1].h = fmaxf(0.0f, area.h - LNV_W_SCROLLBAR_THICKNESS);
    }
    out->overlay = sv->overlay;
    out->always[0] = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_X, 0u) == 2u;
    out->always[1] = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_Y, 1u) == 2u;
}

/* The content does not go under bars that have their own room. */
static bool lnv_scroll_child_area_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out_area)
{
    const LnvUiScrollViewState_ *sv = (const LnvUiScrollViewState_ *)n->widget_state;
    LNV_UNUSED(ui);
    if (sv == NULL || sv->overlay || (!sv->bars[0] && !sv->bars[1])) return false;
    *out_area = lnv_rect(0.0f, 0.0f, sv->bars[1] ? sv->inner.x + sv->viewport_size.x : n->layout.bounds.w,
                         sv->bars[0] ? sv->inner.y + sv->viewport_size.y : n->layout.bounds.h);
    return true;
}

/* The largest offset. Before the first layout nothing is known. */
static LnvVec2 lnv_scroll_max_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiScrollViewState_ *sv = (const LnvUiScrollViewState_ *)n->widget_state;
    LnvVec2 out = lnv_vec2(0.0f, 0.0f);
    if (sv == NULL) return out;
    if (lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_X, 0u) != 0u) {
        out.x = fmaxf(0.0f, sv->content_size.x - sv->viewport_size.x);
    }
    if (lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_Y, 1u) != 0u) {
        out.y = fmaxf(0.0f, sv->content_size.y - sv->viewport_size.y);
    }
    return out;
}

static void lnv_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    LnvVec2 max = lnv_scroll_max_(ui, n);
    LnvVec2 off = lnv_scroll_get_offset_(ui, n);
    off.x = lnv_lay_clamp_(off.x, 0.0f, max.x);
    off.y = lnv_lay_clamp_(off.y, 0.0f, max.y);
    io_range->back[0] = (double)off.x;
    io_range->back[1] = (double)off.y;
    io_range->forward[0] = (double)(max.x - off.x);
    io_range->forward[1] = (double)(max.y - off.y);
}

static LnvResult lnv_scroll_place_(LnvUi *ui, LnvNode scroll_view, LnvVec2 from, LnvVec2 to)
{
    LnvValue v;
    LnvResult r;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = to;
    lnv_uianim_cancel_prop_(ui, scroll_view, LNV_PROP_SCROLL_OFFSET);
    lnv_uiscroll_moved_(ui, scroll_view);
    ui->scroll_write_depth++;
    r = lnv_node_set(ui, scroll_view, LNV_PROP_SCROLL_OFFSET, &v);
    ui->scroll_write_depth--;
    if (r == LNV_OK && (to.x != from.x || to.y != from.y)) {
        LnvScrollEventArgs sa;
        sa.offset = to;
        sa.delta = lnv_vec2(to.x - from.x, to.y - from.y);
        (void)lnv_uiev_dispatch_ext_(ui, scroll_view, LNV_UI_EVENT_SCROLL, LNV_ROUTING_BUBBLE, &sa);
    }
    return r;
}

static void lnv_scroll_by_(LnvUi *ui, LnvNode scroll_view, const double *delta)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, scroll_view);
    LnvVec2 max, from, to;
    if (n == NULL) return;
    max = lnv_scroll_max_(ui, n);
    from = lnv_scroll_get_offset_(ui, n);
    to.x = lnv_lay_clamp_(lnv_lay_clamp_(from.x, 0.0f, max.x) + (float)delta[0], 0.0f, max.x);
    to.y = lnv_lay_clamp_(lnv_lay_clamp_(from.y, 0.0f, max.y) + (float)delta[1], 0.0f, max.y);
    (void)lnv_scroll_place_(ui, scroll_view, from, to);
}

static LnvResult lnv_scroll_semantic_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiScrollViewState_ *sv = lnv_scroll_state_(ui, n);
    uint32_t sx, sy;
    float cw = 0.0f, ch = 0.0f, vw = 0.0f, vh = 0.0f, max_x, max_y;
    LnvVec2 off;

    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    sx = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_X, 0u);
    sy = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_Y, 1u);
    if (sx != 0u) io_info->flags |= LNV_SEM_FLAG_HORIZONTAL;
    if (sy != 0u) io_info->flags |= LNV_SEM_FLAG_VERTICAL;

    if (sv != NULL) {
        cw = sv->content_size.x - sv->insets.left - sv->insets.right;
        ch = sv->content_size.y - sv->insets.top - sv->insets.bottom;
        vw = sv->viewport_size.x - sv->insets.left - sv->insets.right;
        vh = sv->viewport_size.y - sv->insets.top - sv->insets.bottom;
    }
    max_x = fmaxf(0.0f, cw - vw);
    max_y = fmaxf(0.0f, ch - vh);
    off = lnv_scroll_get_offset_(ui, n);

    if (sx != 0u && max_x > 0.0f) {
        io_info->scroll_h_percent = lnv_lay_clamp_(off.x / max_x * 100.0f, 0.0f, 100.0f);
        io_info->scroll_h_view_percent = (cw > 0.0f) ? lnv_lay_clamp_(vw / cw * 100.0f, 0.0f, 100.0f) : 100.0f;
        io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
    } else {
        io_info->scroll_h_percent = -1.0f;
        io_info->scroll_h_view_percent = 100.0f;
    }

    if (sy != 0u && max_y > 0.0f) {
        io_info->scroll_v_percent = lnv_lay_clamp_(off.y / max_y * 100.0f, 0.0f, 100.0f);
        io_info->scroll_v_view_percent = (ch > 0.0f) ? lnv_lay_clamp_(vh / ch * 100.0f, 0.0f, 100.0f) : 100.0f;
        io_info->base.actions |= LNV_SEM_ACTION_SCROLL;
    } else {
        io_info->scroll_v_percent = -1.0f;
        io_info->scroll_v_view_percent = 100.0f;
    }
    return LNV_OK;
}

static LnvResult lnv_scroll_semantic_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action,
                                             const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiScrollViewState_ *sv = lnv_scroll_state_(ui, n);
    uint32_t sx, sy;
    float max_x, max_y;
    LnvVec2 off;
    LnvResult r;

    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (action != LNV_SEM_ACTION_SCROLL) return LNV_ERR_UNSUPPORTED;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (sv == NULL) return LNV_ERR_UNSUPPORTED;
    if (arg == NULL || arg->type != LNV_VALUE_POINT || !isfinite(arg->u.vec2.x) || !isfinite(arg->u.vec2.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "ScrollView semantic SCROLL: expected LNV_VALUE_POINT (h_pct, v_pct)");
    }

    sx = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_X, 0u);
    sy = lnv_lay_prop_enum_(ui, n, LNV_PROP_SCROLL_Y, 1u);
    max_x = fmaxf(0.0f, sv->content_size.x - sv->viewport_size.x);
    max_y = fmaxf(0.0f, sv->content_size.y - sv->viewport_size.y);
    off = lnv_scroll_get_offset_(ui, n);
    {
        LnvVec2 old_off = off;
        if (sx != 0u && max_x > 0.0f && arg->u.vec2.x >= 0.0f) {
            off.x = lnv_lay_clamp_(arg->u.vec2.x, 0.0f, 100.0f) * 0.01f * max_x;
        }
        if (sy != 0u && max_y > 0.0f && arg->u.vec2.y >= 0.0f) {
            off.y = lnv_lay_clamp_(arg->u.vec2.y, 0.0f, 100.0f) * 0.01f * max_y;
        }
        r = lnv_scroll_place_(ui, self->node, old_off, off);
        if (r == LNV_OK) lnv_uisem_notify_value_(ui, lnv_semantic_id_node(self->node));
    }
    return r;
}

/* ==== Built-in Layout Container Registration Tables ========================================== */

static const LnvUiCallbacksShort_ lnv_cb_row_ = {(uint32_t)sizeof(LnvUiCallbacksShort_),
                                                 NULL, NULL, lnv_row_measure_, lnv_row_arrange_,
                                                 NULL, NULL, NULL, NULL, NULL};
static const LnvUiCallbacksShort_ lnv_cb_col_ = {(uint32_t)sizeof(LnvUiCallbacksShort_),
                                                 NULL, NULL, lnv_col_measure_, lnv_col_arrange_,
                                                 NULL, NULL, NULL, NULL, NULL};
static const LnvUiCallbacksShort_ lnv_cb_grid_ = {(uint32_t)sizeof(LnvUiCallbacksShort_),
                                                  NULL, NULL, lnv_grid_measure_, lnv_grid_arrange_,
                                                  NULL, NULL, NULL, NULL, NULL};
static const LnvUiCallbacksShort_ lnv_cb_stack_ = {(uint32_t)sizeof(LnvUiCallbacksShort_),
                                                   NULL, NULL, lnv_stack_measure_, lnv_stack_arrange_,
                                                   NULL, NULL, NULL, NULL, NULL};
static const LnvUiCallbacksShort_ lnv_cb_absolute_ = {(uint32_t)sizeof(LnvUiCallbacksShort_),
                                                      NULL, NULL, lnv_absolute_measure_, lnv_absolute_arrange_,
                                                      NULL, NULL, NULL, NULL, NULL};
static const LnvUiCallbacksShort_ lnv_cb_dock_ = {(uint32_t)sizeof(LnvUiCallbacksShort_),
                                                  NULL, NULL, lnv_dock_measure_, lnv_dock_arrange_,
                                                  NULL, NULL, NULL, NULL, NULL};
static const LnvUiCallbacksSem_ lnv_cb_scroll_ = {(uint32_t)sizeof(LnvUiCallbacksSem_),
                                                    NULL, NULL, lnv_scroll_measure_, lnv_scroll_arrange_,
                                                    NULL, NULL, NULL, NULL, NULL,
                                                    NULL, lnv_scroll_semantic_info_, lnv_scroll_semantic_action_,
                                                    NULL, NULL};

LnvResult lnv_ui_register_widget_row(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_row_, &lnv_cb_row_, 0u, 1u);
}
LnvResult lnv_ui_register_widget_column(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_column_, &lnv_cb_col_, 0u, 1u);
}
LnvResult lnv_ui_register_widget_grid(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_grid_, &lnv_cb_grid_, 0u, 1u);
}
LnvResult lnv_ui_register_widget_stack(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_stack_, &lnv_cb_stack_, 0u, 1u);
}
LnvResult lnv_ui_register_widget_absolute(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_absolute_, &lnv_cb_absolute_, 0u, 1u);
}
LnvResult lnv_ui_register_widget_dock(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_dock_, &lnv_cb_dock_, 0u, 1u);
}
static const LnvUiClassHooks_ lnv_hooks_scroll_view_ = {true, lnv_scroll_child_area_, NULL, NULL,
                                                        lnv_scroll_range_, lnv_scroll_by_, NULL, lnv_scroll_bars_, NULL, NULL, NULL, NULL, NULL, NULL, NULL, lnv_ui_leaves_as_it_is_};

LnvResult lnv_ui_register_widget_scroll_view(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_scroll_view_, &lnv_cb_scroll_,
                                             sizeof(LnvUiScrollViewState_), LNV_ALIGNOF(LnvUiScrollViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_SCROLL_VIEW, &lnv_hooks_scroll_view_);
    if (r == LNV_OK) lnv_uireg_set_touch_part_(ui, LNV_WIDGET_SCROLL_VIEW, lnv_uitouch_no_part_);
    return r;
}

LnvResult lnv_ui_register_builtin_widgets(LnvUi *ui, uint32_t groups)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_builtin_widgets");
    if (r != LNV_OK) return r;
    if ((groups & ~(LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_register_builtin_widgets: unknown group bit");
    }
    if ((groups & LNV_WIDGETS_LAYOUT) != 0u) {
        LnvResult (*const fns[7])(LnvUi *) = {
            lnv_ui_register_widget_row,  lnv_ui_register_widget_column,   lnv_ui_register_widget_grid,
            lnv_ui_register_widget_stack, lnv_ui_register_widget_absolute, lnv_ui_register_widget_dock,
            lnv_ui_register_widget_scroll_view,
        };
        uint32_t i;
        for (i = 0u; i < 7u; ++i) {
            r = fns[i](ui);
            if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
        }
    }
    if ((groups & LNV_WIDGETS_BASIC) != 0u) {
        LnvResult (*const fns[14])(LnvUi *) = {
            lnv_ui_register_widget_panel,       lnv_ui_register_widget_window,
            lnv_ui_register_widget_text,        lnv_ui_register_widget_icon,
            lnv_ui_register_widget_button,      lnv_ui_register_widget_image,
            lnv_ui_register_widget_canvas,      lnv_ui_register_widget_check_box,
            lnv_ui_register_widget_radio_button, lnv_ui_register_widget_switch,
            lnv_ui_register_widget_progress_bar, lnv_ui_register_widget_slider,
            lnv_ui_register_widget_tooltip,     lnv_ui_register_widget_text_field,
        };
        uint32_t i;
        for (i = 0u; i < 14u; ++i) {
            r = fns[i](ui);
            if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
        }
    }
    if ((groups & LNV_WIDGETS_EXTENDED) != 0u) {
        LnvResult (*const fns[8])(LnvUi *) = {
            lnv_ui_register_widget_list_view,      lnv_ui_register_widget_split_view,
            lnv_ui_register_widget_menu,           lnv_ui_register_widget_menu_item,
            lnv_ui_register_widget_menu_separator, lnv_ui_register_widget_dialog,
            lnv_ui_register_widget_tab_view,       lnv_ui_register_widget_video_view,
        };
        uint32_t i;
        for (i = 0u; i < 8u; ++i) {
            r = fns[i](ui);
            if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
        }
    }
    if ((groups & LNV_WIDGETS_PRO) != 0u) {
        static LnvResult (*const fns[13])(LnvUi *) = {
            lnv_ui_register_widget_text_area,
            lnv_ui_register_widget_combo_box,
            lnv_ui_register_widget_toast,
            lnv_ui_register_widget_spin_box,
            lnv_ui_register_widget_rich_text,
            lnv_ui_register_widget_tree_view,
            lnv_ui_register_widget_table_view,
            lnv_ui_register_widget_property_grid,
            lnv_ui_register_widget_dock_space,
            lnv_ui_register_widget_tool_bar,
            lnv_ui_register_widget_status_bar,
            lnv_ui_register_widget_command_palette,
            lnv_ui_register_widget_menu_bar,
        };
        uint32_t i;
        for (i = 0u; i < 13u; ++i) {
            r = fns[i](ui);
            if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
        }
    }
    return LNV_OK;
}

/* ==== Layout Engine Lifecycle & Top-Level Pass =============================================== */

LnvResult lnv_uilay_init_(LnvUi *ui)
{
    lnv_vec_init(&ui->layout_shared_groups, ui->alloc, sizeof(LnvUiSharedTrackGroup_),
                 LNV_ALIGNOF(LnvUiSharedTrackGroup_));
    lnv_vec_init(&ui->layout_flex_scratch, ui->alloc, sizeof(LnvUiFlexItem_), LNV_ALIGNOF(LnvUiFlexItem_));
    lnv_vec_init(&ui->layout_grid_tracks, ui->alloc, sizeof(LnvUiGridTrackCalc_), LNV_ALIGNOF(LnvUiGridTrackCalc_));
    lnv_vec_init(&ui->layout_grid_cells, ui->alloc, sizeof(LnvUiGridCell_), LNV_ALIGNOF(LnvUiGridCell_));
    ui->layout_error = LNV_OK;
    return LNV_OK;
}

void lnv_uilay_destroy_(LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->layout_shared_groups.count; ++i) {
        LnvUiSharedTrackGroup_ *g = LNV_VEC_AT(&ui->layout_shared_groups, LnvUiSharedTrackGroup_, i);
        lnv_uival_str_release_(&ui->strings, g->group_str_id);
    }
    lnv_vec_destroy(&ui->layout_shared_groups);
    lnv_vec_destroy(&ui->layout_flex_scratch);
    lnv_vec_destroy(&ui->layout_grid_tracks);
    lnv_vec_destroy(&ui->layout_grid_cells);
}

static void lnv_uilay_invalidate_all_measure_(LnvUi *ui, LnvNode handle)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, handle);
    LnvNode ch;
    if (n == NULL) return;
    n->layout.has_measured = 0u;
    n->layout.has_arranged = 0u;
    n->dirty |= (uint16_t)(LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE);
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        lnv_uilay_invalidate_all_measure_(ui, ch);
        ch = cn->next_sibling;
    }
}

static void lnv_uilay_invalidate_shared_grids_(LnvUi *ui, LnvNode handle)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, handle);
    LnvNode ch;
    if (n == NULL) return;
    if (n->widget_id == LNV_WIDGET_GRID && (n->flags & LNV_UI_NODE_FLAG_SHARED_GRID) != 0u) {
        n->layout.has_measured = 0u;
        n->dirty |= (uint16_t)LNV_UI_DIRTY_MEASURE;
        /* Mark ancestors dirty so measure reaches this grid cleanly. */
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE);
    }
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        lnv_uilay_invalidate_shared_grids_(ui, ch);
        ch = cn->next_sibling;
    }
}

static void lnv_uilay_invalidate_all_shared_grids_(LnvUi *ui)
{
    size_t k;
    lnv_uilay_invalidate_shared_grids_(ui, ui->root);
    for (k = 0u; k < ui->popups.count; ++k) {
        lnv_uilay_invalidate_shared_grids_(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, k)->content);
    }
    for (k = 0u; k < LNV_UI_MAX_VIEWPORTS; ++k) {
        const LnvUiNode_ *vn = ui->viewports[k].active ? lnv_ui_get_node_(ui, ui->viewports[k].root) : NULL;
        if (vn != NULL && vn->parent.id == 0u) {
            lnv_uilay_invalidate_shared_grids_(ui, ui->viewports[k].root);
        }
    }
}

void lnv_uilay_root_left_(LnvUi *ui)
{
    if (ui->layout_shared_groups.count == 0u) return;
    ui->layout_shared_dirty = true; /* it may have held the widest cell of a shared column */
    ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
}

void lnv_uilay_failed_(LnvUi *ui, LnvNode node, LnvResult r)
{
    if (r != LNV_ERR_OUT_OF_MEMORY) return;
    ui->layout_error = r;
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_ARRANGE);
}

LnvResult lnv_uilay_run_(LnvUi *ui)
{
    LnvUiNode_ *root = lnv_ui_get_node_(ui, ui->root);
    LnvConstraints vp;
    size_t i;
    uint32_t vi;
    if (root == NULL) return LNV_OK;
    memset(&vp, 0, sizeof(vp));

    /* Reset monotonic scratch stacks without freeing capacity; only re-measure shared_group Grids
       when a shared-group Grid was dirtied (PR #85 review #7). */
    ui->layout_error = LNV_OK;
    ui->layout_flex_scratch.count = 0u;
    ui->layout_grid_tracks.count = 0u;
    ui->layout_grid_cells.count = 0u;

    ui->in_layout_depth++;
    ui->callback_depth++; /* what the functions that make rows destroy, maybe the view itself, goes when nobody is in there */

    if (ui->has_frame) {
        ui->layout_active_viewport = LNV_VIEWPORT_MAIN;
        ui->layout_active_root = ui->root;
        ui->layout_active_scale = ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f;

        vp.min_width = ui->frame.width;
        vp.max_width = ui->frame.width;
        vp.min_height = ui->frame.height;
        vp.max_height = ui->frame.height;

        if (ui->layout_last_scale != ui->frame.content_scale) {
            lnv_uilay_invalidate_all_measure_(ui, ui->root);
            ui->layout_last_scale = ui->frame.content_scale;
            if (ui->layout_shared_groups.count > 0u) ui->layout_shared_dirty = true;
        }

        if (ui->layout_shared_dirty && ui->layout_shared_groups.count > 0u) {
            lnv_uilay_invalidate_all_shared_grids_(ui);
            for (i = 0u; i < ui->layout_shared_groups.count; ++i) {
                LnvUiSharedTrackGroup_ *g = LNV_VEC_AT(&ui->layout_shared_groups, LnvUiSharedTrackGroup_, i);
                g->max_size = 0.0f;
                g->seen_count = 0u;
            }
        }
        ui->layout_shared_dirty = false;
        ui->layout_shared_grew = false;

        (void)lnv_uilay_measure_node_(ui, root, vp);
        if (ui->layout_error == LNV_OK) {
            lnv_uilay_arrange_node_(ui, root, lnv_rect(0.0f, 0.0f, ui->frame.width, ui->frame.height),
                                    lnv_vec2(0.0f, 0.0f));
        }
    }

    /* Measure & arrange each active secondary viewport against its own independent metrics & DPI scale
       (RFC-0023 §2.7.1). */
    for (vi = 0u; ui->layout_error == LNV_OK && vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        LnvUiViewport_ *slot = &ui->viewports[vi];
        LnvUiNode_ *vroot;
        LnvConstraints vvp;
        if (!slot->active) continue;
        vroot = lnv_ui_get_node_(ui, slot->root);
        if (vroot == NULL) continue;

        if (slot->last_layout_scale != slot->metrics.content_scale) {
            lnv_uilay_invalidate_all_shared_grids_(ui);
            lnv_uilay_invalidate_all_measure_(ui, slot->root);
            slot->last_layout_scale = slot->metrics.content_scale;
            slot->dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
        }
        if ((slot->dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) == 0u &&
            (vroot->dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) == 0u &&
            vroot->layout.has_arranged) {
            continue;
        }

        ui->layout_active_viewport = slot->id;
        ui->layout_active_root = slot->root;
        ui->layout_active_scale = slot->metrics.content_scale > 0.0f ? slot->metrics.content_scale : 1.0f;

        vvp.min_width = slot->metrics.width;
        vvp.max_width = slot->metrics.width;
        vvp.min_height = slot->metrics.height;
        vvp.max_height = slot->metrics.height;

        (void)lnv_uilay_measure_node_(ui, vroot, vvp);
        if (ui->layout_error == LNV_OK) {
            lnv_uilay_arrange_node_(ui, vroot, lnv_rect(0.0f, 0.0f, slot->metrics.width, slot->metrics.height),
                                    lnv_vec2(0.0f, 0.0f));
        }
        if (ui->layout_error == LNV_OK) {
            slot->dirty &= ~(uint32_t)(LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE);
        }
    }

    /* Popups last: their anchors may live in any viewport laid out above. */
    if (ui->layout_error == LNV_OK && ui->popups.count > 0u) lnv_uipop_layout_all_(ui);

    /* If any Grid (in main tree, detached viewport, or popup) widened a shared_group used earlier,
       converge in one second pass across all roots (finding 13). */
    if (ui->layout_error == LNV_OK && ui->layout_shared_grew && ui->layout_shared_groups.count > 0u) {
        ui->layout_shared_grew = false;
        for (i = 0u; i < ui->layout_shared_groups.count; ++i) {
            LnvUiSharedTrackGroup_ *g = LNV_VEC_AT(&ui->layout_shared_groups, LnvUiSharedTrackGroup_, i);
            g->seen_count = 0u;
        }
        lnv_uilay_invalidate_all_shared_grids_(ui);
        if (ui->has_frame) {
            root = lnv_ui_get_node_(ui, ui->root);
            if (root != NULL) {
                ui->layout_active_viewport = LNV_VIEWPORT_MAIN;
                ui->layout_active_root = ui->root;
                ui->layout_active_scale = ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f;
                (void)lnv_uilay_measure_node_(ui, root, vp);
                if (ui->layout_error == LNV_OK) {
                    lnv_uilay_arrange_node_(ui, root, lnv_rect(0.0f, 0.0f, ui->frame.width, ui->frame.height),
                                            lnv_vec2(0.0f, 0.0f));
                }
            }
        }
        for (vi = 0u; ui->layout_error == LNV_OK && vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
            LnvUiViewport_ *slot = &ui->viewports[vi];
            LnvUiNode_ *vroot;
            LnvConstraints vvp;
            if (!slot->active) continue;
            vroot = lnv_ui_get_node_(ui, slot->root);
            if (vroot == NULL || (vroot->dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) == 0u) continue;
            ui->layout_active_viewport = slot->id;
            ui->layout_active_root = slot->root;
            ui->layout_active_scale = slot->metrics.content_scale > 0.0f ? slot->metrics.content_scale : 1.0f;
            vvp.min_width = slot->metrics.width;
            vvp.max_width = slot->metrics.width;
            vvp.min_height = slot->metrics.height;
            vvp.max_height = slot->metrics.height;
            (void)lnv_uilay_measure_node_(ui, vroot, vvp);
            if (ui->layout_error == LNV_OK) {
                lnv_uilay_arrange_node_(ui, vroot, lnv_rect(0.0f, 0.0f, slot->metrics.width, slot->metrics.height),
                                        lnv_vec2(0.0f, 0.0f));
            }
        }
        if (ui->layout_error == LNV_OK && ui->popups.count > 0u) lnv_uipop_layout_all_(ui);
    }

    ui->layout_active_viewport = LNV_VIEWPORT_MAIN;
    ui->layout_active_root.id = 0u;
    ui->layout_active_scale = (ui->has_frame && ui->frame.content_scale > 0.0f) ? ui->frame.content_scale : 1.0f;
    ui->in_layout_depth--;
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    ui->layout_flex_scratch.count = 0u;
    ui->layout_grid_tracks.count = 0u;
    ui->layout_grid_cells.count = 0u;
    if (ui->in_layout_depth == 0u && ui->focused_node.id != 0u) {
        LnvNode cur_h = ui->focused_node;
        bool hidden_by_parent = false;
        while (cur_h.id != 0u) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
            if (cn == NULL) break;
            if ((cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
                hidden_by_parent = true;
                break;
            }
            cur_h = cn->parent;
        }
        if (hidden_by_parent) {
            LnvNode none = {0u};
            (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
        }
    }
    if (ui->layout_error != LNV_OK) {
        ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE;
    }
    return ui->layout_error;
}

void lnv_uilay_invalidate_subtree_measure_ext_(LnvUi *ui, LnvNode node)
{
    lnv_uilay_invalidate_all_measure_(ui, node);
}

void lnv_uilay_invalidate_all_measure_ext_(LnvUi *ui)
{
    size_t i;
    uint32_t vi;
    if (ui == NULL) return;
    if (ui->root.id != 0u) lnv_uilay_invalidate_all_measure_(ui, ui->root);
    for (i = 0u; i < ui->popups.count; ++i) {
        LnvNode ph = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content;
        if (ph.id != 0u) lnv_uilay_invalidate_all_measure_(ui, ph);
    }
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active && ui->viewports[vi].root.id != 0u) {
            lnv_uilay_invalidate_all_measure_(ui, ui->viewports[vi].root);
            ui->viewports[vi].dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
        }
    }
}

LnvMeasureResult lnv_uilay_measure_node_ext_(LnvUi *ui, LnvUiNode_ *n, LnvConstraints outer_c)
{
    return lnv_uilay_measure_node_(ui, n, outer_c);
}

void lnv_uilay_arrange_node_ext_(LnvUi *ui, LnvUiNode_ *n, LnvRect slot_rect, LnvVec2 percent_of)
{
    lnv_uilay_place_node_(ui, n, slot_rect, percent_of, lnv_vec2(0.0f, 0.0f), false);
}

/* ==== Public Layout Query & Helper APIs (RFC-0011 §5.2, §5.3, §6.2) ========================== */

LnvRect lnv_node_bounds(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    LnvRect zero = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return zero;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || !n->layout.has_arranged) return zero;
    return n->layout.bounds;
}

LnvRect lnv_node_window_bounds(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    LnvRect zero = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return zero;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || !n->layout.has_arranged) return zero;
    return lnv_uilay_compute_window_bounds_(ui, n);
}

LnvMeasureResult lnv_widget_measure_child(const LnvWidgetSelf *self, LnvNode child, LnvConstraints c)
{
    LnvMeasureResult zero = {lnv_vec2(0.0f, 0.0f), NAN};
    LnvUiNode_ *cn;
    if (self == NULL || self->ui == NULL) return zero;
    if (self->ui->layout_phase != 1u || self->ui->layout_active_node.id != self->node.id) {
        (void)lnv_ui_fail_(self->ui, LNV_ERR_PRECONDITION, "lnv_widget_measure_child: called outside measure callback");
        return zero;
    }
    cn = lnv_ui_get_node_(self->ui, child);
    if (cn == NULL || cn->parent.id != self->node.id) return zero;
    return lnv_uilay_measure_node_(self->ui, cn, c);
}

void lnv_uilay_arrange_child_(const LnvWidgetSelf *self, LnvNode child, LnvRect rect, LnvVec2 percent_of, bool stretch_is_center)
{
    LnvUiNode_ *cn;
    if (self == NULL || self->ui == NULL) return;
    if (self->ui->layout_phase != 2u || self->ui->layout_active_node.id != self->node.id) {
        (void)lnv_ui_fail_(self->ui, LNV_ERR_PRECONDITION, "lnv_widget_arrange_child: called outside arrange callback");
        return;
    }
    cn = lnv_ui_get_node_(self->ui, child);
    if (cn == NULL || cn->parent.id != self->node.id) return;
    lnv_uilay_place_node_(self->ui, cn, rect, percent_of, self->ui->layout_parent_origin, stretch_is_center);
}

void lnv_widget_arrange_child(const LnvWidgetSelf *self, LnvNode child, LnvRect rect)
{
    lnv_uilay_arrange_child_(self, child, rect, lnv_vec2(rect.w, rect.h), false);
}

LnvResult lnv_scroll_view_scroll_to(LnvUi *ui, LnvNode scroll_view, LnvVec2 offset, bool animate)
{
    LnvUiNode_ *n;
    const LnvUiScrollViewState_ *sv;
    LnvVec2 clamped, from;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_scroll_view_scroll_to");
    if (r != LNV_OK) return r;
    if (!isfinite(offset.x) || !isfinite(offset.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_view_scroll_to: non-finite offset");
    }
    n = lnv_ui_get_node_(ui, scroll_view);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    sv = lnv_scroll_state_(ui, n);
    if (sv == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_scroll_view_scroll_to: node is not a ScrollView");
    }

    if (sv->viewport_size.x > 0.0f || sv->viewport_size.y > 0.0f) {
        float max_x = fmaxf(0.0f, sv->content_size.x - sv->viewport_size.x);
        float max_y = fmaxf(0.0f, sv->content_size.y - sv->viewport_size.y);
        clamped.x = lnv_lay_clamp_(offset.x, 0.0f, max_x);
        clamped.y = lnv_lay_clamp_(offset.y, 0.0f, max_y);
    } else {
        clamped.x = fmaxf(0.0f, offset.x);
        clamped.y = fmaxf(0.0f, offset.y);
    }

    from = lnv_scroll_get_offset_(ui, n);
    if (animate && lnv_uiscroll_to_(ui, scroll_view, lnv_vec2(clamped.x - from.x, clamped.y - from.y), false)) {
        return LNV_OK;
    }
    return lnv_scroll_place_(ui, scroll_view, from, clamped);
}

static const LnvUiAreaHooks_ *lnv_lay_area_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    return cls != NULL && cls->hooks != NULL ? cls->hooks->area : NULL;
}

static bool lnv_uisticky_is_self_or_anc_(const LnvUi *ui, const LnvUiNode_ *cand,
                                         const LnvUiNode_ *target, const LnvUiNode_ *stop)
{
    const LnvUiNode_ *cur;
    uint32_t guard = 0u;
    for (cur = target; cur != NULL && cur != stop && guard++ <= LNV_UI_MAX_DEPTH;
         cur = lnv_ui_get_node_(ui, cur->parent)) {
        if (cur == cand) return true;
    }
    return false;
}

/* Compute vertical target scroll offset for `lnv_node_scroll_into_view` while avoiding sticky
 * top/bottom widgets of `anc` (RFC-0050 §2.7). Returns false if `target` is inside a stuck
 * widget of `anc` (caller must not scroll `anc`). */
static LNV_UI_NOINLINE_ bool lnv_uisticky_avoid_scroll_y_(const LnvUi *ui, const LnvUiNode_ *anc,
                                                          const LnvUiNode_ *target, LnvRect awb,
                                                          LnvRect vp, LnvRect tb, float cur_y,
                                                          float most_y, float *out_y)
{
    const LnvUiNode_ *cur;
    uint32_t guard = 0u;
    float eff_top = vp.y, eff_bot = vp.y + vp.h;
    float vtop, vbot, cand_y;
    size_t i;

    /* 1. If `target` is inside a currently stuck widget of `anc`, do not scroll `anc`. */
    for (cur = target; cur != NULL && cur != anc && guard++ <= LNV_UI_MAX_DEPTH;
         cur = lnv_ui_get_node_(ui, cur->parent)) {
        if ((cur->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u) {
            size_t idx = lnv_uisticky_find_(ui, cur->self_handle.id);
            if (idx != SIZE_MAX &&
                LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, idx)->scroll_view.id == anc->self_handle.id) {
                return false;
            }
        }
    }

    /* 2. Shrink the visible vertical span by widgets currently stuck to `anc`. */
    for (i = 0u; i < ui->sticky_nodes.count; ++i) {
        const LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, i);
        const LnvUiNode_ *sn;
        LnvRect swb;
        uint8_t mode;
        if (e->scroll_view.id != anc->self_handle.id || e->shift_y == 0.0f) continue;
        sn = lnv_ui_get_node_(ui, e->node);
        if (sn == NULL || lnv_uisticky_is_self_or_anc_(ui, sn, target, anc)) continue;
        swb = lnv_uilay_compute_window_bounds_(ui, sn);
        mode = (uint8_t)(sn->layout_cache.sticky & LNV_UI_STICKY_MODE_MASK_);
        if (mode == LNV_PROP_STICKY_TOP && swb.y + swb.h > eff_top && swb.y < eff_bot) {
            eff_top = swb.y + swb.h;
        } else if (mode == LNV_PROP_STICKY_BOTTOM && swb.y < eff_bot && swb.y + swb.h > eff_top) {
            eff_bot = swb.y;
        }
    }

    vtop = (eff_bot > eff_top) ? eff_top : vp.y;
    vbot = (eff_bot > eff_top) ? eff_bot : (vp.y + vp.h);
    cand_y = lnv_lay_clamp_(cur_y + (float)lnv_uiscroll_nearest_(0.0, tb.y - vtop, tb.y + tb.h - vtop, vbot - vtop),
                            0.0f, most_y);

    /* 3. Cross-section prediction: check whether any sticky widget of `anc` would stick over `target`
     *    at `cand_y` (e.g. scrolling back into a section whose sticky header is taller than the current one). */
    if (lnv_lay_prop_enum_(ui, anc, LNV_PROP_SCROLL_Y, 1u) != 0u) {
        float dy = cand_y - cur_y;
        float nt_top = tb.y - dy;
        float nt_bot = tb.y + tb.h - dy;
        float p_top = vp.y, p_bot = vp.y + vp.h;
        bool tighter = false;

        for (i = 0u; i < ui->sticky_nodes.count; ++i) {
            const LnvUiStickyEntry_ *e = LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, i);
            const LnvUiNode_ *sn = lnv_ui_get_node_(ui, e->node);
            const LnvUiNode_ *pn;
            uint32_t depth = 0u;
            bool vis = false;
            float parent_win_y = awb.y;
            float pc_top, pc_bot, orig_top, orig_bot, sticky_off, pred_shift = 0.0f;
            uint8_t mode;
            LnvRect base_b;

            if (sn == NULL || lnv_uisticky_owner_(ui, sn, &depth, &vis) != anc || !vis) continue;
            if (lnv_uisticky_is_self_or_anc_(ui, sn, target, anc)) continue;
            mode = (uint8_t)(sn->layout_cache.sticky & LNV_UI_STICKY_MODE_MASK_);
            if (mode == 0u) continue;
            pn = lnv_ui_get_node_(ui, sn->parent);
            if (pn == NULL) continue;

            for (cur = pn; cur != NULL && cur != anc; cur = lnv_ui_get_node_(ui, cur->parent)) {
                parent_win_y += lnv_uisticky_base_bounds_(ui, cur).y;
            }
            if (pn == anc) {
                pc_top = vp.y;
                pc_bot = vp.y + vp.h;
            } else {
                LnvThickness pinset;
                lnv_lay_node_insets_(ui, pn, &pinset);
                pc_top = parent_win_y + pinset.top - dy;
                pc_bot = parent_win_y + pn->layout.bounds.h - pinset.bottom - dy;
            }
            base_b = lnv_uisticky_base_bounds_(ui, sn);
            orig_top = parent_win_y + base_b.y - dy;
            orig_bot = orig_top + base_b.h;
            sticky_off = lnv_lay_clamp_(lnv_lay_prop_float_(ui, sn, LNV_PROP_STICKY_OFFSET, 0.0f), 0.0f, 10000.0f);
            if (mode == LNV_PROP_STICKY_TOP) {
                float line = vp.y + sticky_off;
                float max_s = pc_bot - orig_bot;
                if (max_s > 0.0f) pred_shift = lnv_lay_clamp_(line - orig_top, 0.0f, max_s);
            } else if (mode == LNV_PROP_STICKY_BOTTOM) {
                float line = vp.y + vp.h - sticky_off;
                float max_up = orig_top - pc_top;
                if (max_up > 0.0f) pred_shift = -lnv_lay_clamp_(orig_bot - line, 0.0f, max_up);
            }
            if (pred_shift != 0.0f) {
                float sw_top = orig_top + pred_shift;
                float sw_bot = orig_bot + pred_shift;
                if (sw_bot > nt_top + 1e-3f && sw_top < nt_bot - 1e-3f) {
                    if (mode == LNV_PROP_STICKY_TOP && sw_bot > p_top) {
                        p_top = sw_bot;
                        tighter = true;
                    } else if (mode == LNV_PROP_STICKY_BOTTOM && sw_top < p_bot) {
                        p_bot = sw_top;
                        tighter = true;
                    }
                }
            }
        }
        if (tighter && p_bot > p_top) {
            cand_y = lnv_lay_clamp_(cur_y + (float)lnv_uiscroll_nearest_(0.0, tb.y - p_top, tb.y + tb.h - p_top, p_bot - p_top),
                                    0.0f, most_y);
        }
    }

    *out_y = cand_y;
    return true;
}

LnvResult lnv_node_scroll_into_view(LnvUi *ui, LnvNode node, bool animate)
{
    LnvUiNode_ *target;
    LnvRect tb;
    LnvNode anc_h;
    uint32_t guard = 0u;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_scroll_into_view");
    if (r != LNV_OK) return r;
    target = lnv_ui_get_node_(ui, node);
    if (target == NULL) return LNV_ERR_STALE_HANDLE;
    if (!target->layout.has_arranged) return LNV_OK;

    tb = lnv_uilay_compute_window_bounds_(ui, target);
    anc_h = target->parent;
    /* Hold callback_depth so a two-way scrollOffset model destroying a ScrollView defers reclaim until exit (finding 8). */
    ui->callback_depth++;
    while (anc_h.id != 0u && guard++ <= LNV_UI_MAX_DEPTH) {
        LnvUiNode_ *anc = lnv_ui_get_node_(ui, anc_h);
        LnvNode next_h;
        if (anc == NULL) break;
        next_h = anc->parent; /* onScroll handlers may destroy `anc` */
        if (lnv_scroll_state_(ui, anc) != NULL && anc->layout.has_arranged) {
            const LnvUiScrollViewState_ *sv = lnv_scroll_state_(ui, anc);
            LnvThickness inset;
            LnvRect awb, vp;
            LnvVec2 cur_off, next_off, clamped_off, most = {FLT_MAX, FLT_MAX};
            bool do_scroll = true;
            lnv_lay_node_insets_(ui, anc, &inset);
            awb = lnv_uilay_compute_window_bounds_(ui, anc);
            vp = lnv_rect(awb.x + inset.left, awb.y + inset.top,
                          fmaxf(0.0f, awb.w - (inset.left + inset.right)),
                          fmaxf(0.0f, awb.h - (inset.top + inset.bottom)));
            if (sv != NULL) {
                if (!sv->overlay) {
                    if (sv->bars[1] && sv->insets.right <= 0.0f) vp.w = fmaxf(0.0f, vp.w - LNV_W_SCROLLBAR_THICKNESS);
                    if (sv->bars[0] && sv->insets.bottom <= 0.0f) vp.h = fmaxf(0.0f, vp.h - LNV_W_SCROLLBAR_THICKNESS);
                }
                vp = lnv_uiscroll_inside_(vp, sv->insets);
            }
            if (sv != NULL && (sv->viewport_size.x > 0.0f || sv->viewport_size.y > 0.0f)) {
                most.x = fmaxf(0.0f, sv->content_size.x - sv->viewport_size.x);
                most.y = fmaxf(0.0f, sv->content_size.y - sv->viewport_size.y);
            }
            /* Where the content is; the property keeps an offset that was in range once, until someone scrolls. */
            cur_off = lnv_scroll_get_offset_(ui, anc);
            cur_off = lnv_vec2(lnv_lay_clamp_(cur_off.x, 0.0f, most.x), lnv_lay_clamp_(cur_off.y, 0.0f, most.y));
            clamped_off = cur_off;
            next_off.x = cur_off.x + (float)lnv_uiscroll_nearest_(0.0, tb.x - vp.x, tb.x + tb.w - vp.x, vp.w);
            clamped_off.x = lnv_lay_clamp_(next_off.x, 0.0f, most.x);
            if (ui->sticky_nodes.count > 0u) {
                const LnvUiNode_ *tn = lnv_ui_get_node_(ui, node);
                if (tn != NULL) {
                    do_scroll = lnv_uisticky_avoid_scroll_y_(ui, anc, tn, awb, vp, tb, cur_off.y, most.y, &clamped_off.y);
                } else {
                    do_scroll = false;
                }
            } else {
                next_off.y = cur_off.y + (float)lnv_uiscroll_nearest_(0.0, tb.y - vp.y, tb.y + tb.h - vp.y, vp.h);
                clamped_off.y = lnv_lay_clamp_(next_off.y, 0.0f, most.y);
            }

            if (do_scroll && (clamped_off.x != cur_off.x || clamped_off.y != cur_off.y)) {
                r = lnv_scroll_view_scroll_to(ui, anc_h, clamped_off, animate);
                if (r != LNV_OK) {
                    ui->callback_depth--;
                    lnv_ui_flush_deferred_destroys_(ui);
                    return r;
                }
                tb.x -= (clamped_off.x - cur_off.x);
                tb.y -= (clamped_off.y - cur_off.y);
            } else if (do_scroll) {
                lnv_uiscroll_stop_(ui, anc_h); /* it is in view now: do not glide on until it is not */
            }
        } else if (anc->layout.has_arranged) {
            const LnvUiAreaHooks_ *area = lnv_lay_area_(ui, anc);
            if (area != NULL) {
                const LnvRect awb = lnv_uilay_compute_window_bounds_(ui, anc);
                const LnvVec2 by = area->show(ui, anc_h, lnv_rect(tb.x - awb.x, tb.y - awb.y, tb.w, tb.h), animate);
                tb.x -= by.x;
                tb.y -= by.y;
            }
        }
        anc_h = next_h;
    }
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return LNV_OK;
}

void lnv_ui_apply_ime_avoidance_(LnvUi *ui)
{
    LnvNode old_sv = {0u};
    float old_pad = 0.0f;
    float old_pan = 0.0f;
    bool active;
    bool sv_changed = false;
    bool pan_changed = false;
    LnvNode target_sv = {0u};
    float new_pad = 0.0f;
    float new_pan = 0.0f;

    if (ui == NULL || !ui->has_frame || ui->in_layout_depth > 0u || ui->in_draw) return;
    old_sv = ui->ime_scroll_node;
    old_pad = ui->ime_scroll_pad_bottom;
    old_pan = ui->ime_pan_y;

    active = (ui->safe_insets.ime_visible && ui->safe_insets.ime.bottom > 0.0f &&
              ui->main_ime_wanted && ui->main_ime_node.id != 0u &&
              lnv_ui_get_node_(ui, ui->main_ime_node) != NULL &&
              lnv_ui_node_viewport_(ui, ui->main_ime_node) == LNV_VIEWPORT_MAIN);

    if (!active || ui->ime_seen_node.id != ui->main_ime_node.id || ui->ime_seen_bottom != ui->safe_insets.ime.bottom ||
        memcmp(&ui->ime_seen_caret, &ui->main_ime_caret_local, sizeof(ui->ime_seen_caret)) != 0) {
        ui->ime_yield = false; /* there is something new to show */
        ui->ime_seen_node = ui->main_ime_node;
        ui->ime_seen_caret = ui->main_ime_caret_local;
        ui->ime_seen_bottom = ui->safe_insets.ime.bottom;
    }
    if (active) {
        LnvUiNode_ *caret_node = lnv_ui_get_node_(ui, ui->main_ime_node);
        if (caret_node != NULL && caret_node->layout.has_arranged) {
            LnvRect wb = lnv_uilay_compute_window_bounds_(ui, caret_node);
            float target_top = wb.y + ui->main_ime_caret_local.y;
            float target_bottom = target_top + ui->main_ime_caret_local.h;
            float visible_bottom = ui->frame.height - ui->safe_insets.ime.bottom - 12.0f;
            float visible_top = ui->safe_insets.safe.top + 8.0f;

            if (target_bottom > visible_bottom) {
                float delta = target_bottom - visible_bottom;
                if (target_top - delta < visible_top) {
                    delta = fmaxf(0.0f, target_top - visible_top);
                }
                if (delta > 0.0f) {
                    LnvNode anc_h = caret_node->parent;
                    uint32_t guard = 0u;
                    ui->callback_depth++;
                    while (anc_h.id != 0u && guard++ <= LNV_UI_MAX_DEPTH) {
                        LnvUiNode_ *anc = lnv_ui_get_node_(ui, anc_h);
                        if (anc == NULL) break;
                        if (lnv_scroll_state_(ui, anc) != NULL && anc->layout.has_arranged &&
                            lnv_lay_prop_enum_(ui, anc, LNV_PROP_SCROLL_Y, 1u) != 0u) {
                            const LnvUiScrollViewState_ *sv = lnv_scroll_state_(ui, anc);
                            if (sv != NULL) {
                                LnvVec2 cur_off = lnv_scroll_get_offset_(ui, anc);
                                float pad = ui->safe_insets.ime.bottom;
                                float next_y = cur_off.y + delta;
                                float base_content_h = sv->content_size.y -
                                                       (old_sv.id == anc_h.id ? old_pad : 0.0f);
                                float max_y = fmaxf(0.0f, (base_content_h + pad) - sv->viewport_size.y);
                                if (next_y > max_y) next_y = max_y;
                                target_sv = anc_h;
                                new_pad = pad;
                                ui->ime_scroll_node = target_sv;
                                ui->ime_scroll_pad_bottom = new_pad;
                                if (!ui->ime_yield && fabsf(next_y - cur_off.y) > 0.01f) {
                                    (void)lnv_scroll_view_scroll_to(ui, anc_h, lnv_vec2(cur_off.x, next_y), false);
                                    sv_changed = true;
                                }
                                break;
                            }
                        } else if (anc->layout.has_arranged && lnv_lay_area_(ui, anc) != NULL) {
                            const double by[2] = {0.0, (double)delta};
                            target_sv = ui->ime_scroll_node = anc_h;
                            new_pad = ui->ime_scroll_pad_bottom = ui->safe_insets.ime.bottom;
                            if (!ui->ime_yield) {
                                lnv_uireg_class_by_slot_(ui, anc->class_slot)->hooks->scroll_by(ui, anc_h, by);
                                sv_changed = true;
                            }
                            break;
                        }
                        anc_h = anc->parent;
                    }
                    ui->callback_depth--;
                    lnv_ui_flush_deferred_destroys_(ui);
                    if (target_sv.id == 0u) {
                        float max_pan = ui->safe_insets.ime.bottom;
                        new_pan = -(delta < max_pan ? delta : max_pan);
                    }
                }
            } else if (old_sv.id != 0u) {
                /* Keep temporary bottom pad while keyboard stays open so scroll_y stays valid. */
                target_sv = old_sv;
                new_pad = ui->safe_insets.ime.bottom;
            }
        }
    }

    ui->ime_scroll_node = target_sv;
    ui->ime_scroll_pad_bottom = new_pad;
    ui->ime_pan_y = new_pan;

    if (old_sv.id != target_sv.id || fabsf(old_pad - new_pad) > 0.01f) {
        sv_changed = true;
        if (old_sv.id != 0u) {
            LnvUiNode_ *osv = lnv_ui_get_node_(ui, old_sv);
            if (osv != NULL) {
                /* Clamp scroll offset back into non-IME range when releasing temporary padding (RFC-0025 §5.4). */
                const LnvUiScrollViewState_ *sv = lnv_scroll_state_(ui, osv);
                if (old_sv.id != target_sv.id && sv != NULL) {
                    LnvVec2 cur_off = lnv_scroll_get_offset_(ui, osv);
                    float base_max_y = fmaxf(0.0f, (sv->content_size.y - old_pad) - sv->viewport_size.y);
                    if (cur_off.y > base_max_y) {
                        (void)lnv_scroll_view_scroll_to(ui, old_sv, lnv_vec2(cur_off.x, base_max_y), false);
                    }
                }
                lnv_ui_mark_node_dirty_handle_(ui, old_sv, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            }
        }
        if (target_sv.id != 0u) {
            LnvUiNode_ *tsv = lnv_ui_get_node_(ui, target_sv);
            if (tsv != NULL) {
                lnv_ui_mark_node_dirty_(ui, tsv, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            }
        }
    }
    pan_changed = (fabsf(old_pan - new_pan) > 0.01f);
    if (sv_changed) {
        (void)lnv_uilay_run_(ui);
    } else if (pan_changed && ui->popups.count > 0u) {
        ui->in_layout_depth++;
        ui->callback_depth++; /* as in lnv_uilay_run_ */
        lnv_uipop_layout_all_(ui);
        ui->in_layout_depth--;
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
    }
    if (pan_changed) {
        lnv_ui_mark_node_dirty_handle_(ui, ui->root, LNV_UI_DIRTY_RENDER);
    }
}
