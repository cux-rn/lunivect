/*
 * Lunivect UI - SplitView multi-pane draggable container (T3-UI-03, RFC-0014 §4).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <float.h>
#include <math.h>
#include <string.h>

typedef struct LnvUiSplitPaneCalc_ {
    LnvNode node;
    LnvLength size_len;
    float min_px;
    float max_px;
    float desired;
    float final_size;
    float fill_weight;
    bool collapsed;
    bool collapsible;
    bool is_fill;
    bool locked;
} LnvUiSplitPaneCalc_;

typedef struct LnvUiSplitViewState_ {
    int32_t hover_splitter;
    int32_t drag_splitter;
    int32_t active_splitter;
    bool drag_vertical;
    bool drag_mirror;
    bool drag_live;
    uint64_t drag_pointer_id;
    float drag_start_coord;
    float drag_before_start;
    float drag_after_start;
    float drag_before_min;
    float drag_before_max;
    float drag_after_min;
    float drag_after_max;
    bool drag_before_collapsible;
    bool drag_after_collapsible;
    LnvNode drag_before_node;
    LnvNode drag_after_node;
    float drag_preview_pos;
    float drag_pending_before;
    float drag_pending_after;
    bool drag_pending_collapse_before;
    bool drag_pending_collapse_after;
    LnvRect last_content;
    float last_avail_main;
    float last_px_per_fill;
    float drag_px_per_fill;
    bool pending_dblclick_resize;
    uint32_t pending_dblclick_splitter;
    float pending_dblclick_size;    /* of the pane before, at the time of the click */
    LnvNode pending_dblclick_before;
    LnvNode pending_dblclick_after;
} LnvUiSplitViewState_;

static bool lnv_wsv_is_vertical_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_ORIENTATION);
    LnvValue v;
    if (p == NULL) return false;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    return (v.type == LNV_VALUE_ENUM && v.u.bits == 1u);
}

static bool lnv_wsv_is_mirrored_(const LnvUiNode_ *n, bool vertical)
{
    return !vertical && n->layout_cache.direction == 2u && (n->layout_cache.flags & LNV_UI_HOT_FLAG_MIRROR) != 0u;
}

static float lnv_wsv_splitter_thickness_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLITTER_THICKNESS);
    LnvValue v;
    if (p != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f >= 1.0f) return v.u.f;
    }
    return 4.0f;
}

static float lnv_wsv_hit_thickness_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLITTER_HIT_THICKNESS);
    LnvValue v;
    float vis = lnv_wsv_splitter_thickness_(ui, n);
    float hit = 8.0f;
    if (p != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f >= 1.0f) hit = v.u.f;
    }
    return hit > vis ? hit : vis;
}

static bool lnv_wsv_live_resize_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_LIVE_RESIZE);
    LnvValue v;
    if (p != NULL) {
        (void)lnv_uiprop_eval_(ui, n, p, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return true;
}

static float lnv_wsv_resolve_len_(LnvLength len, float avail, float scale, float font_size, float auto_fallback)
{
    switch (len.unit) {
    case LNV_UNIT_DP:
        return len.value >= 0.0f ? len.value : 0.0f;
    case LNV_UNIT_PX:
        return (scale > 0.0f && len.value >= 0.0f) ? (len.value / scale) : 0.0f;
    case LNV_UNIT_PERCENT:
        return (isfinite(avail) && avail > 0.0f && len.value >= 0.0f) ? (avail * len.value * 0.01f) : 0.0f;
    case LNV_UNIT_EM:
        return (font_size > 0.0f && len.value >= 0.0f) ? (len.value * font_size) : 0.0f;
    case LNV_UNIT_AUTO:
    default:
        return auto_fallback;
    }
}

static void lnv_wsv_read_pane_props_(const LnvUi *ui, const LnvUiNode_ *cn, float avail_main, float scale,
                                     LnvUiSplitPaneCalc_ *out)
{
    const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_SIZE);
    const LnvUiPropEntry_ *pmin = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_MIN_SIZE);
    const LnvUiPropEntry_ *pmax = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_MAX_SIZE);
    const LnvUiPropEntry_ *pcble = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_COLLAPSIBLE);
    const LnvUiPropEntry_ *pced = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_COLLAPSED);
    float font_sz = cn->inherit_cache.font_size > 0.0f ? cn->inherit_cache.font_size : 14.0f;
    LnvValue v;

    memset(out, 0, sizeof(*out));
    out->node = cn->self_handle;
    out->size_len = lnv_length_fill(1.0f);
    out->min_px = 48.0f;
    out->max_px = INFINITY;

    if (ps != NULL) {
        (void)lnv_uiprop_eval_(ui, cn, ps, &v);
        if (v.type == LNV_VALUE_LENGTH) out->size_len = v.u.length;
    }
    if (pmin != NULL) {
        (void)lnv_uiprop_eval_(ui, cn, pmin, &v);
        if (v.type == LNV_VALUE_LENGTH) {
            out->min_px = lnv_wsv_resolve_len_(v.u.length, avail_main, scale, font_sz, 0.0f);
        }
    }
    if (pmax != NULL) {
        (void)lnv_uiprop_eval_(ui, cn, pmax, &v);
        if (v.type == LNV_VALUE_LENGTH) {
            out->max_px = lnv_wsv_resolve_len_(v.u.length, avail_main, scale, font_sz, INFINITY);
        }
    }
    if (out->max_px < out->min_px) out->max_px = out->min_px;
    if (pcble != NULL) {
        (void)lnv_uiprop_eval_(ui, cn, pcble, &v);
        if (v.type == LNV_VALUE_BOOL) out->collapsible = v.u.b;
    }
    if (pced != NULL) {
        (void)lnv_uiprop_eval_(ui, cn, pced, &v);
        if (v.type == LNV_VALUE_BOOL) out->collapsed = v.u.b;
    }
    if (out->size_len.unit == LNV_UNIT_FILL) {
        out->is_fill = true;
        out->fill_weight = (out->size_len.value > 0.0f) ? out->size_len.value : 1.0f;
    }
}

/* Allocate `count` LnvUiSplitPaneCalc_ items from monotonic ui->split_scratch (zero steady-state allocs). */
static LnvUiSplitPaneCalc_ *lnv_wsv_scratch_at_(LnvUi *ui, size_t byte_off)
{
    return (LnvUiSplitPaneCalc_ *)((uint8_t *)ui->split_scratch.data + byte_off);
}

static LnvUiSplitPaneCalc_ *lnv_wsv_scratch_push_(LnvUi *ui, uint32_t count, size_t *out_mark, size_t *out_off)
{
    size_t align = LNV_ALIGNOF(LnvUiSplitPaneCalc_);
    size_t mark = ui->split_scratch.count;
    size_t aligned = (mark + align - 1u) & ~(align - 1u);
    size_t bytes = 0u, end = 0u;
    *out_mark = mark;
    *out_off = aligned;
    if (count == 0u) return NULL;
    if (lnv_mul_overflow_size((size_t)count, sizeof(LnvUiSplitPaneCalc_), &bytes) ||
        lnv_add_overflow_size(aligned, bytes, &end)) {
        ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    if (lnv_vec_reserve(&ui->split_scratch, end) != LNV_OK) {
        ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
        return NULL;
    }
    ui->split_scratch.count = end;
    return lnv_wsv_scratch_at_(ui, aligned);
}

static void lnv_wsv_solve_sizes_(LnvUiSplitPaneCalc_ *panes, uint32_t count, float avail_main, float scale,
                                 const LnvUi *ui)
{
    uint32_t i, iter;
    float fixed_sum = 0.0f;
    uint32_t fill_count = 0u;

    for (i = 0u; i < count; ++i) {
        if (panes[i].collapsed) {
            panes[i].final_size = 0.0f;
            panes[i].locked = true;
            continue;
        }
        if (!panes[i].is_fill) {
            float sz;
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, panes[i].node);
            float fsz = (cn != NULL && cn->inherit_cache.font_size > 0.0f) ? cn->inherit_cache.font_size : 14.0f;
            if (panes[i].size_len.unit == LNV_UNIT_AUTO) {
                sz = panes[i].desired;
            } else {
                sz = lnv_wsv_resolve_len_(panes[i].size_len, avail_main, scale, fsz, panes[i].desired);
            }
            if (sz < panes[i].min_px) sz = panes[i].min_px;
            if (sz > panes[i].max_px) sz = panes[i].max_px;
            panes[i].final_size = sz;
            panes[i].locked = true;
            fixed_sum += sz;
        } else {
            panes[i].final_size = panes[i].min_px;
            panes[i].locked = false;
            fill_count++;
        }
    }

    if (fill_count > 0u && isfinite(avail_main)) {
        float remaining = avail_main - fixed_sum;
        if (remaining < 0.0f) remaining = 0.0f;
        for (iter = 0u; iter < 8u; ++iter) {
            float wsum = 0.0f;
            bool clamped_any = false;
            for (i = 0u; i < count; ++i) {
                if (!panes[i].locked) wsum += panes[i].fill_weight;
            }
            if (!(wsum > 0.0f)) break;
            for (i = 0u; i < count; ++i) {
                float share;
                if (panes[i].locked) continue;
                share = remaining * (panes[i].fill_weight / wsum);
                if (share < panes[i].min_px) {
                    panes[i].final_size = panes[i].min_px;
                    panes[i].locked = true;
                    remaining -= panes[i].min_px;
                    if (remaining < 0.0f) remaining = 0.0f;
                    clamped_any = true;
                } else if (share > panes[i].max_px) {
                    panes[i].final_size = panes[i].max_px;
                    panes[i].locked = true;
                    remaining -= panes[i].max_px;
                    if (remaining < 0.0f) remaining = 0.0f;
                    clamped_any = true;
                } else {
                    panes[i].final_size = share;
                }
            }
            if (!clamped_any) break;
        }
    } else if (fill_count > 0u) {
        for (i = 0u; i < count; ++i) {
            if (!panes[i].locked) {
                float sz = panes[i].desired;
                if (sz < panes[i].min_px) sz = panes[i].min_px;
                if (sz > panes[i].max_px) sz = panes[i].max_px;
                panes[i].final_size = sz;
            }
        }
    }
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wsv_init_(const LnvWidgetSelf *self)
{
    LnvUiSplitViewState_ *st = (LnvUiSplitViewState_ *)self->state;
    st->hover_splitter = -1;
    st->drag_splitter = -1;
    st->active_splitter = 0;
    return LNV_OK;
}

static LnvMeasureResult lnv_wsv_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvMeasureResult res;
    bool vertical;
    float thick, scale;
    uint32_t count = 0u, active_panes = 0u, i;
    LnvNode ch;
    size_t mark = 0u, off = 0u;
    LnvUiSplitPaneCalc_ *panes;
    float avail_main, avail_cross, total_main = 0.0f, max_cross = 0.0f;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = NAN;
    if (n == NULL) return res;

    vertical = lnv_wsv_is_vertical_(ui, n);
    thick = lnv_wsv_splitter_thickness_(ui, n);
    scale = lnv_ui_effective_content_scale_(ui, self->node);

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) count++;
        ch = cn->next_sibling;
    }
    if (count == 0u) {
        res.size = lnv_vec2(isfinite(c.min_width) ? c.min_width : 0.0f, isfinite(c.min_height) ? c.min_height : 0.0f);
        return res;
    }

    panes = lnv_wsv_scratch_push_(ui, count, &mark, &off);
    if (panes == NULL) return res;

    avail_main = vertical ? c.max_height : c.max_width;
    avail_cross = vertical ? c.max_width : c.max_height;

    i = 0u;
    ch = n->first_child;
    while (ch.id != 0u && i < count) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            lnv_wsv_read_pane_props_(ui, cn, avail_main, scale, &panes[i]);
            if (!panes[i].collapsed || panes[i].collapsible) active_panes++;
            i++;
        }
        ch = cn->next_sibling;
    }
    count = i;

    {
        float splitter_total = (active_panes > 1u) ? (float)(active_panes - 1u) * thick : 0.0f;
        float pane_avail = isfinite(avail_main) ? fmaxf(0.0f, avail_main - splitter_total) : INFINITY;

        /* Pre-measure auto panes or unconstrained fill panes.
         * Note: nested SplitView children may reallocate ui->split_scratch during measure, so
         * always re-derive `panes` from `lnv_wsv_scratch_at_(ui, off)` after child calls. */
        for (i = 0u; i < count; ++i) {
            LnvUiSplitPaneCalc_ cur = lnv_wsv_scratch_at_(ui, off)[i];
            if (cur.collapsed) continue;
            if (cur.size_len.unit == LNV_UNIT_AUTO || !isfinite(pane_avail)) {
                LnvConstraints cc;
                LnvMeasureResult cm;
                if (vertical) {
                    cc.min_width = 0.0f;
                    cc.max_width = avail_cross;
                    cc.min_height = cur.min_px;
                    cc.max_height = cur.max_px;
                } else {
                    cc.min_width = cur.min_px;
                    cc.max_width = cur.max_px;
                    cc.min_height = 0.0f;
                    cc.max_height = avail_cross;
                }
                cm = lnv_widget_measure_child(self, cur.node, cc);
                lnv_wsv_scratch_at_(ui, off)[i].desired = vertical ? cm.size.y : cm.size.x;
            }
        }

        panes = lnv_wsv_scratch_at_(ui, off);
        lnv_wsv_solve_sizes_(panes, count, pane_avail, scale, ui);

        for (i = 0u; i < count; ++i) {
            LnvUiSplitPaneCalc_ cur = lnv_wsv_scratch_at_(ui, off)[i];
            LnvConstraints cc;
            LnvMeasureResult cm;
            float cross;
            if (cur.collapsed) continue;
            if (vertical) {
                cc.min_width = 0.0f;
                cc.max_width = avail_cross;
                cc.min_height = cur.final_size;
                cc.max_height = cur.final_size;
            } else {
                cc.min_width = cur.final_size;
                cc.max_width = cur.final_size;
                cc.min_height = 0.0f;
                cc.max_height = avail_cross;
            }
            cm = lnv_widget_measure_child(self, cur.node, cc);
            cross = vertical ? cm.size.x : cm.size.y;
            if (cross > max_cross) max_cross = cross;
            total_main += cur.final_size;
        }
        total_main += splitter_total;
    }

    ui->split_scratch.count = mark;

    if (vertical) {
        res.size = lnv_vec2(isfinite(c.max_width) ? fmaxf(max_cross, c.min_width) : max_cross,
                            isfinite(c.max_height) ? fminf(c.max_height, fmaxf(total_main, c.min_height)) : total_main);
    } else {
        res.size = lnv_vec2(isfinite(c.max_width) ? fminf(c.max_width, fmaxf(total_main, c.min_width)) : total_main,
                            isfinite(c.max_height) ? fmaxf(max_cross, c.min_height) : max_cross);
    }
    return res;
}

static void lnv_wsv_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiSplitViewState_ *st = (LnvUiSplitViewState_ *)self->state;
    bool vertical, mirror;
    float thick, scale, avail_main, splitter_total, pane_avail, cursor;
    uint32_t count = 0u, active_panes = 0u, i;
    LnvNode ch;
    size_t mark = 0u, off = 0u;
    LnvUiSplitPaneCalc_ *panes;

    if (n == NULL) return;
    st->last_content = content_rect;
    vertical = lnv_wsv_is_vertical_(ui, n);
    mirror = lnv_wsv_is_mirrored_(n, vertical);
    thick = lnv_wsv_splitter_thickness_(ui, n);
    scale = lnv_ui_effective_content_scale_(ui, self->node);

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) count++;
        ch = cn->next_sibling;
    }
    if (count == 0u) return;

    panes = lnv_wsv_scratch_push_(ui, count, &mark, &off);
    if (panes == NULL) return;

    avail_main = vertical ? content_rect.h : content_rect.w;
    i = 0u;
    ch = n->first_child;
    while (ch.id != 0u && i < count) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            lnv_wsv_read_pane_props_(ui, cn, avail_main, scale, &panes[i]);
            panes[i].desired = vertical ? cn->layout.measured.size.y : cn->layout.measured.size.x;
            if (!panes[i].collapsed || panes[i].collapsible) active_panes++;
            i++;
        }
        ch = cn->next_sibling;
    }
    count = i;

    splitter_total = (active_panes > 1u) ? (float)(active_panes - 1u) * thick : 0.0f;
    pane_avail = fmaxf(0.0f, avail_main - splitter_total);
    st->last_avail_main = pane_avail;

    lnv_wsv_solve_sizes_(panes, count, pane_avail, scale, ui);

    /* Record px-per-fill-weight ratio from unlocked fill panes (fallback: all fill panes -> avail_main)
     * so dragging a splitter next to a fill pane preserves the pixel sizes of other fill panes (RFC-0014 §4). */
    {
        float sum_px = 0.0f, sum_w = 0.0f;
        float all_px = 0.0f, all_w = 0.0f;
        for (i = 0u; i < count; ++i) {
            if (!panes[i].collapsed && panes[i].is_fill && panes[i].fill_weight > 0.0f) {
                all_px += panes[i].final_size;
                all_w += panes[i].fill_weight;
                if (!panes[i].locked) {
                    sum_px += panes[i].final_size;
                    sum_w += panes[i].fill_weight;
                }
            }
        }
        if (sum_w > 0.0f && sum_px > 0.0f) st->last_px_per_fill = sum_px / sum_w;
        else if (all_w > 0.0f && all_px > 0.0f) st->last_px_per_fill = all_px / all_w;
        else st->last_px_per_fill = pane_avail > 0.0f ? pane_avail : 1.0f;
    }

    cursor = 0.0f;
    for (i = 0u; i < count; ++i) {
        LnvUiSplitPaneCalc_ cur = lnv_wsv_scratch_at_(ui, off)[i];
        LnvRect r;
        if (cur.collapsed) {
            if (vertical) {
                r = lnv_rect(content_rect.x, content_rect.y + cursor, content_rect.w, 0.0f);
            } else if (mirror) {
                r = lnv_rect(content_rect.x + content_rect.w - cursor, content_rect.y, 0.0f, content_rect.h);
            } else {
                r = lnv_rect(content_rect.x + cursor, content_rect.y, 0.0f, content_rect.h);
            }
            lnv_widget_arrange_child(self, cur.node, r);
            if (cur.collapsible) cursor += thick;
            continue;
        }
        if (vertical) {
            r = lnv_rect(content_rect.x, content_rect.y + cursor, content_rect.w, cur.final_size);
        } else if (mirror) {
            r = lnv_rect(content_rect.x + content_rect.w - cursor - cur.final_size, content_rect.y,
                         cur.final_size, content_rect.h);
        } else {
            r = lnv_rect(content_rect.x + cursor, content_rect.y, cur.final_size, content_rect.h);
        }
        lnv_widget_arrange_child(self, cur.node, r);
        cursor += cur.final_size + thick;
    }

    ui->split_scratch.count = mark;
}

/* A double click changes the panes by properties, so their sizes are known only after the layout. The event must not
 * be sent from within it: handlers may change or destroy nodes. */
static void lnv_wsv_flush_resize_(LnvUi *ui)
{
    const size_t mark = ui->widget_node_scratch.count;
    size_t end, i;
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    ui->has_split_resized = false;
    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        const LnvUiNode_ *n = (const LnvUiNode_ *)payload;
        const LnvUiSplitViewState_ *st;
        if ((n->flags & (LNV_UI_NODE_FLAG_DESTROYING | LNV_UI_NODE_FLAG_INIT_FAILED)) != 0u) continue;
        st = (const LnvUiSplitViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_SPLIT_VIEW);
        if (st != NULL && st->pending_dblclick_resize) {
            (void)lnv_vec_push(&ui->widget_node_scratch, &n->self_handle);
        }
    }
    end = ui->widget_node_scratch.count;
    for (i = mark; i < end; ++i) {
        LnvNode split_node = *LNV_VEC_AT(&ui->widget_node_scratch, LnvNode, i);
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, split_node);
        LnvUiSplitViewState_ *st = n != NULL ? (LnvUiSplitViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_SPLIT_VIEW) : NULL;
        const LnvUiNode_ *bn;
        const LnvUiNode_ *an;
        LnvSplitResizeEventArgs args;
        bool vertical;
        if (st == NULL || !st->pending_dblclick_resize) continue;
        st->pending_dblclick_resize = false;
        vertical = lnv_wsv_is_vertical_(ui, n);
        bn = lnv_ui_get_node_(ui, st->pending_dblclick_before);
        an = lnv_ui_get_node_(ui, st->pending_dblclick_after);
        if (bn == NULL || an == NULL) continue;
        args.splitter_index = st->pending_dblclick_splitter;
        args.before_size = vertical ? bn->layout.bounds.h : bn->layout.bounds.w;
        args.after_size = vertical ? an->layout.bounds.h : an->layout.bounds.w;
        if (args.before_size == st->pending_dblclick_size) continue; /* the panes were like this already */
        (void)lnv_uiev_dispatch_ext_(ui, split_node, LNV_UI_EVENT_RESIZE, LNV_ROUTING_BUBBLE, &args);
        lnv_uisem_notify_value_(ui, lnv_semantic_id_virtual(split_node, args.splitter_index + 1u));
    }
    ui->widget_node_scratch.count = mark;
}

/* Locate splitter index between visible non-collapsed (or collapsed-collapsible) panes at local point `pt`. */
typedef struct LnvWsvSplitterGeom_ {
    int32_t index;
    LnvNode before;
    LnvNode after;
    LnvRect vis_rect;
    LnvRect hit_rect;
} LnvWsvSplitterGeom_;

static uint32_t lnv_wsv_enumerate_splitters_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect content,
                                             LnvWsvSplitterGeom_ *out, uint32_t max_out)
{
    bool vertical = lnv_wsv_is_vertical_(ui, n);
    bool mirror = lnv_wsv_is_mirrored_(n, vertical);
    float thick = lnv_wsv_splitter_thickness_(ui, n);
    float hit_thick = lnv_wsv_hit_thickness_(ui, n);
    float hit_pad = 0.5f * (hit_thick - thick);
    LnvNode prev_active;
    LnvNode ch = n->first_child;
    uint32_t out_cnt = 0u;
    prev_active.id = 0u;

    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        const LnvUiPropEntry_ *pced = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_COLLAPSED);
        const LnvUiPropEntry_ *pcol = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_COLLAPSIBLE);
        bool collapsed = false;
        bool collapsible = false;
        if (cn == NULL) break;
        if (cn->layout_cache.visibility != 2u) {
            if (pced != NULL) {
                LnvValue cv;
                (void)lnv_uiprop_eval_(ui, cn, pced, &cv);
                if (cv.type == LNV_VALUE_BOOL) collapsed = cv.u.b;
            }
            if (pcol != NULL) {
                LnvValue cv;
                (void)lnv_uiprop_eval_(ui, cn, pcol, &cv);
                if (cv.type == LNV_VALUE_BOOL) collapsible = cv.u.b;
            }
            /* Include collapsed panes that are collapsible so their edge splitter remains draggable to expand. */
            if (!collapsed || collapsible) {
                if (prev_active.id != 0u && out_cnt < max_out) {
                    const LnvUiNode_ *pn = lnv_ui_get_node_(ui, prev_active);
                    LnvWsvSplitterGeom_ *g = &out[out_cnt];
                    g->index = (int32_t)out_cnt;
                    g->before = prev_active;
                    g->after = ch;
                    if (vertical) {
                        float y = pn != NULL ? (pn->layout.bounds.y + pn->layout.bounds.h) : content.y;
                        g->vis_rect = lnv_rect(content.x, y, content.w, thick);
                        g->hit_rect = lnv_rect(content.x, y - hit_pad, content.w, hit_thick);
                    } else if (mirror) {
                        float x = pn != NULL ? (pn->layout.bounds.x - thick) : content.x;
                        g->vis_rect = lnv_rect(x, content.y, thick, content.h);
                        g->hit_rect = lnv_rect(x - hit_pad, content.y, hit_thick, content.h);
                    } else {
                        float x = pn != NULL ? (pn->layout.bounds.x + pn->layout.bounds.w) : content.x;
                        g->vis_rect = lnv_rect(x, content.y, thick, content.h);
                        g->hit_rect = lnv_rect(x - hit_pad, content.y, hit_thick, content.h);
                    }
                    out_cnt++;
                }
                prev_active = ch;
            }
        }
        ch = cn->next_sibling;
    }
    return out_cnt;
}

static bool lnv_wsv_pt_in_rect_(LnvVec2 pt, LnvRect r)
{
    return pt.x >= r.x && pt.x <= r.x + r.w && pt.y >= r.y && pt.y <= r.y + r.h;
}

static int32_t lnv_wsv_hit_splitter_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 local_pt,
                                     LnvWsvSplitterGeom_ *out_geom)
{
    LnvWsvSplitterGeom_ stack_geoms[16];
    LnvRect content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    uint32_t cnt = lnv_wsv_enumerate_splitters_(ui, n, content, stack_geoms, 16u);
    uint32_t i;
    for (i = 0u; i < cnt; ++i) {
        if (lnv_wsv_pt_in_rect_(local_pt, stack_geoms[i].hit_rect)) {
            if (out_geom != NULL) *out_geom = stack_geoms[i];
            return stack_geoms[i].index;
        }
    }
    return -1;
}

static void lnv_wsv_write_pane_size_(LnvUi *ui, LnvNode pane, float new_px, float avail_main, float px_per_fill)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, pane);
    const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_SPLIT_VIEW_SIZE);
    LnvLength cur = lnv_length_fill(1.0f);
    LnvLength next;
    float scale = lnv_ui_effective_content_scale_(ui, pane);
    if (cn == NULL) return;
    if (ps != NULL) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, cn, ps, &v);
        if (v.type == LNV_VALUE_LENGTH) cur = v.u.length;
    }
    if (new_px < 0.0f) new_px = 0.0f;
    if (cur.unit == LNV_UNIT_PERCENT && avail_main > 0.0f) {
        next = lnv_length((new_px / avail_main) * 100.0f, LNV_UNIT_PERCENT);
    } else if (cur.unit == LNV_UNIT_PX) {
        next = lnv_length(new_px * scale, LNV_UNIT_PX);
    } else if (cur.unit == LNV_UNIT_FILL && px_per_fill > 0.0f) {
        next = lnv_length_fill(fmaxf(0.01f, new_px / px_per_fill));
    } else {
        next = lnv_length_dp(new_px);
    }
    (void)lnv_node_set_length(ui, pane, LNV_PROP_SPLIT_VIEW_SIZE, next);
}

static void lnv_wsv_apply_resize_(LnvUi *ui, LnvNode split_node, LnvUiSplitViewState_ *st, float new_before,
                                  float new_after, bool collapse_before, bool collapse_after, float px_per_fill)
{
    LnvSplitResizeEventArgs args;
    if (collapse_before) {
        (void)lnv_node_set_bool(ui, st->drag_before_node, LNV_PROP_SPLIT_VIEW_COLLAPSED, true);
        (void)lnv_node_set_bool(ui, st->drag_after_node, LNV_PROP_SPLIT_VIEW_COLLAPSED, false);
        new_before = 0.0f;
    } else if (collapse_after) {
        (void)lnv_node_set_bool(ui, st->drag_before_node, LNV_PROP_SPLIT_VIEW_COLLAPSED, false);
        (void)lnv_node_set_bool(ui, st->drag_after_node, LNV_PROP_SPLIT_VIEW_COLLAPSED, true);
        new_after = 0.0f;
    } else {
        (void)lnv_node_set_bool(ui, st->drag_before_node, LNV_PROP_SPLIT_VIEW_COLLAPSED, false);
        (void)lnv_node_set_bool(ui, st->drag_after_node, LNV_PROP_SPLIT_VIEW_COLLAPSED, false);
        lnv_wsv_write_pane_size_(ui, st->drag_before_node, new_before, st->last_avail_main, px_per_fill);
        lnv_wsv_write_pane_size_(ui, st->drag_after_node, new_after, st->last_avail_main, px_per_fill);
    }
    args.splitter_index = (uint32_t)(st->drag_splitter >= 0 ? st->drag_splitter : 0);
    args.before_size = new_before;
    args.after_size = new_after;
    (void)lnv_uiev_dispatch_ext_(ui, split_node, LNV_UI_EVENT_RESIZE, LNV_ROUTING_BUBBLE, &args);
    lnv_uisem_notify_value_(ui, lnv_semantic_id_virtual(split_node, args.splitter_index + 1u));
}

static bool lnv_wsv_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiSplitViewState_ *st = (LnvUiSplitViewState_ *)self->state;
    float scale;
    if (n == NULL) return false;
    scale = lnv_ui_effective_content_scale_(ui, self->node);

    if (event->type == LNV_UI_EVENT_POINTER_MOVE) {
        if (st->drag_splitter >= 0 && event->input != NULL && event->input->u.pointer.pointer_id == st->drag_pointer_id) {
            float coord = st->drag_vertical ? event->position.y : event->position.x;
            float delta = coord - st->drag_start_coord;
            float total = st->drag_before_start + st->drag_after_start;
            float nb, na;
            bool cb = false, ca = false;
            if (st->drag_mirror) delta = -delta;
            nb = st->drag_before_start + delta;
            na = total - nb;
            if (st->drag_before_collapsible && nb < st->drag_before_min * 0.5f) {
                cb = true;
                nb = 0.0f;
                na = total;
            } else if (st->drag_after_collapsible && na < st->drag_after_min * 0.5f) {
                ca = true;
                na = 0.0f;
                nb = total;
            } else {
                if (nb < st->drag_before_min) nb = st->drag_before_min;
                if (nb > st->drag_before_max) nb = st->drag_before_max;
                na = total - nb;
                if (na < st->drag_after_min) {
                    na = st->drag_after_min;
                    nb = total - na;
                }
                if (na > st->drag_after_max) {
                    na = st->drag_after_max;
                    nb = total - na;
                }
                if (nb < st->drag_before_min) nb = st->drag_before_min;
            }
            st->drag_pending_before = nb;
            st->drag_pending_after = na;
            st->drag_pending_collapse_before = cb;
            st->drag_pending_collapse_after = ca;
            if (st->drag_live) {
                lnv_wsv_apply_resize_(ui, self->node, st, nb, na, cb, ca, st->drag_px_per_fill);
            } else {
                st->drag_preview_pos = coord;
                lnv_node_invalidate_render(ui, self->node);
            }
            event->handled = true;
            return true;
        }
        {
            int32_t hit = lnv_wsv_hit_splitter_(ui, n, event->position, NULL);
            if (hit != st->hover_splitter) {
                st->hover_splitter = hit;
                lnv_node_invalidate_render(ui, self->node);
            }
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hover_splitter >= 0 && st->drag_splitter < 0) {
            st->hover_splitter = -1;
            lnv_node_invalidate_render(ui, self->node);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        LnvWsvSplitterGeom_ geom;
        int32_t hit = lnv_wsv_hit_splitter_(ui, n, event->position, &geom);
        if (hit >= 0) {
            const LnvUiNode_ *bn = lnv_ui_get_node_(ui, geom.before);
            const LnvUiNode_ *an = lnv_ui_get_node_(ui, geom.after);
            LnvUiSplitPaneCalc_ bc, ac;
            if (bn == NULL || an == NULL) return false;
            lnv_wsv_read_pane_props_(ui, bn, st->last_avail_main, scale, &bc);
            lnv_wsv_read_pane_props_(ui, an, st->last_avail_main, scale, &ac);
            st->drag_splitter = hit;
            st->active_splitter = hit;
            st->hover_splitter = hit;
            st->drag_vertical = lnv_wsv_is_vertical_(ui, n);
            st->drag_mirror = lnv_wsv_is_mirrored_(n, st->drag_vertical);
            st->drag_live = lnv_wsv_live_resize_(ui, n);
            st->drag_pointer_id = event->input->u.pointer.pointer_id;
            st->drag_start_coord = st->drag_vertical ? event->position.y : event->position.x;
            st->drag_preview_pos = st->drag_start_coord;
            st->drag_px_per_fill = st->last_px_per_fill > 0.0f ? st->last_px_per_fill : st->last_avail_main;
            st->drag_before_start = bc.collapsed ? 0.0f : (st->drag_vertical ? bn->layout.bounds.h : bn->layout.bounds.w);
            st->drag_after_start = ac.collapsed ? 0.0f : (st->drag_vertical ? an->layout.bounds.h : an->layout.bounds.w);
            st->drag_before_min = bc.min_px;
            st->drag_before_max = bc.max_px;
            st->drag_after_min = ac.min_px;
            st->drag_after_max = ac.max_px;
            st->drag_before_collapsible = bc.collapsible;
            st->drag_after_collapsible = ac.collapsible;
            st->drag_before_node = geom.before;
            st->drag_after_node = geom.after;
            st->drag_pending_before = st->drag_before_start;
            st->drag_pending_after = st->drag_after_start;
            st->drag_pending_collapse_before = false;
            st->drag_pending_collapse_after = false;
            (void)lnv_node_capture_pointer(ui, self->node, st->drag_pointer_id);
            (void)lnv_node_focus(ui, self->node, LNV_FOCUS_POINTER);
            lnv_node_invalidate_render(ui, self->node);
            event->handled = true;
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_DOUBLE_CLICK) {
        LnvWsvSplitterGeom_ geom;
        int32_t hit = lnv_wsv_hit_splitter_(ui, n, event->position, &geom);
        if (hit >= 0) {
            const LnvUiNode_ *bn = lnv_ui_get_node_(ui, geom.before);
            const LnvUiNode_ *an = lnv_ui_get_node_(ui, geom.after);
            LnvUiSplitPaneCalc_ bc, ac;
            if (bn != NULL && an != NULL) {
                lnv_wsv_read_pane_props_(ui, bn, st->last_avail_main, scale, &bc);
                lnv_wsv_read_pane_props_(ui, an, st->last_avail_main, scale, &ac);
                if (bc.collapsible) {
                    (void)lnv_node_set_bool(ui, geom.before, LNV_PROP_SPLIT_VIEW_COLLAPSED, !bc.collapsed);
                } else if (ac.collapsible) {
                    (void)lnv_node_set_bool(ui, geom.after, LNV_PROP_SPLIT_VIEW_COLLAPSED, !ac.collapsed);
                } else {
                    (void)lnv_node_set_length(ui, geom.before, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_fill(1.0f));
                    (void)lnv_node_set_length(ui, geom.after, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_fill(1.0f));
                }
                st->pending_dblclick_resize = true;
                st->pending_dblclick_splitter = (uint32_t)hit;
                st->pending_dblclick_size = lnv_wsv_is_vertical_(ui, n) ? bn->layout.bounds.h : bn->layout.bounds.w;
                st->pending_dblclick_before = geom.before;
                st->pending_dblclick_after = geom.after;
                ui->has_split_resized = true;
                event->handled = true;
                return true;
            }
        }
        return false;
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) &&
        st->drag_splitter >= 0) {
        bool commit = (event->type == LNV_UI_EVENT_POINTER_UP && !st->drag_live);
        if (commit) {
            lnv_wsv_apply_resize_(ui, self->node, st, st->drag_pending_before, st->drag_pending_after,
                                  st->drag_pending_collapse_before, st->drag_pending_collapse_after,
                                  st->drag_px_per_fill);
        }
        lnv_ui_release_pointer(ui, st->drag_pointer_id);
        st->drag_splitter = -1;
        lnv_node_invalidate_render(ui, self->node);
        event->handled = true;
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->target.id == self->node.id && event->input != NULL) {
        LnvKey key = event->input->u.key.key;
        bool shift = (event->input->u.key.mods & LNV_MOD_SHIFT) != 0u;
        bool ctrl_or_alt = (event->input->u.key.mods & (LNV_MOD_CTRL | LNV_MOD_ALT)) != 0u;
        bool vertical = lnv_wsv_is_vertical_(ui, n);
        bool mirror = lnv_wsv_is_mirrored_(n, vertical);
        float step = shift ? 40.0f : 10.0f;
        float delta = 0.0f;
        bool to_min = false, to_max = false;

        /* Tab / Shift+Tab traverses internal splitters before leaving SplitView (RFC-0014 §4.2). */
        if (key == LNV_KEY_TAB && !ctrl_or_alt) {
            LnvWsvSplitterGeom_ stack_geoms[16];
            LnvRect content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            uint32_t cnt = lnv_wsv_enumerate_splitters_(ui, n, content, stack_geoms, 16u);
            if (cnt > 1u) {
                int32_t cur = (st->active_splitter >= 0 && (uint32_t)st->active_splitter < cnt) ? st->active_splitter : 0;
                if (!shift && (uint32_t)(cur + 1) < cnt) {
                    st->active_splitter = cur + 1;
                    lnv_node_invalidate_render(ui, self->node);
                    lnv_uisem_notify_focus_(ui);
                    event->handled = true;
                    return true;
                }
                if (shift && cur > 0) {
                    st->active_splitter = cur - 1;
                    lnv_node_invalidate_render(ui, self->node);
                    lnv_uisem_notify_focus_(ui);
                    event->handled = true;
                    return true;
                }
            }
            return false;
        }

        if ((!vertical && key == LNV_KEY_LEFT) || (vertical && key == LNV_KEY_UP)) {
            delta = mirror ? step : -step;
        } else if ((!vertical && key == LNV_KEY_RIGHT) || (vertical && key == LNV_KEY_DOWN)) {
            delta = mirror ? -step : step;
        } else if (key == LNV_KEY_HOME) {
            to_min = true;
        } else if (key == LNV_KEY_END) {
            to_max = true;
        } else {
            return false;
        }

        {
            LnvWsvSplitterGeom_ stack_geoms[16];
            LnvRect content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            uint32_t cnt = lnv_wsv_enumerate_splitters_(ui, n, content, stack_geoms, 16u);
            if (cnt > 0u) {
                uint32_t idx = (st->active_splitter >= 0 && (uint32_t)st->active_splitter < cnt)
                                   ? (uint32_t)st->active_splitter
                                   : 0u;
                LnvWsvSplitterGeom_ *g = &stack_geoms[idx];
                const LnvUiNode_ *bn = lnv_ui_get_node_(ui, g->before);
                const LnvUiNode_ *an = lnv_ui_get_node_(ui, g->after);
                LnvUiSplitPaneCalc_ bc, ac;
                float bs, as, total, nb, na;
                bool cb = false, ca = false;
                if (bn == NULL || an == NULL) return false;
                lnv_wsv_read_pane_props_(ui, bn, st->last_avail_main, scale, &bc);
                lnv_wsv_read_pane_props_(ui, an, st->last_avail_main, scale, &ac);
                bs = bc.collapsed ? 0.0f : (vertical ? bn->layout.bounds.h : bn->layout.bounds.w);
                as = ac.collapsed ? 0.0f : (vertical ? an->layout.bounds.h : an->layout.bounds.w);
                total = bs + as;
                if (to_min) {
                    if (bc.collapsible) {
                        cb = true;
                        nb = 0.0f;
                        na = total;
                    } else {
                        nb = bc.min_px;
                        na = total - nb;
                        if (na > ac.max_px) {
                            na = ac.max_px;
                            nb = total - na;
                        }
                        if (na < ac.min_px) {
                            na = ac.min_px;
                            nb = total - na;
                        }
                        if (nb > bc.max_px) {
                            nb = bc.max_px;
                            na = total - nb;
                        }
                    }
                } else if (to_max) {
                    if (ac.collapsible) {
                        ca = true;
                        na = 0.0f;
                        nb = total;
                    } else {
                        na = ac.min_px;
                        nb = total - na;
                        if (nb > bc.max_px) {
                            nb = bc.max_px;
                            na = total - nb;
                        }
                        if (nb < bc.min_px) {
                            nb = bc.min_px;
                            na = total - nb;
                        }
                        if (na > ac.max_px) {
                            na = ac.max_px;
                            nb = total - na;
                        }
                    }
                } else {
                    nb = bs + delta;
                    if (nb < bc.min_px) nb = bc.min_px;
                    if (nb > bc.max_px) nb = bc.max_px;
                    na = total - nb;
                    if (na < ac.min_px) {
                        na = ac.min_px;
                        nb = total - na;
                    }
                    if (na > ac.max_px) {
                        na = ac.max_px;
                        nb = total - na;
                    }
                }
                st->drag_splitter = (int32_t)idx;
                st->drag_before_node = g->before;
                st->drag_after_node = g->after;
                lnv_wsv_apply_resize_(ui, self->node, st, nb, na, cb, ca,
                                      st->last_px_per_fill > 0.0f ? st->last_px_per_fill : st->last_avail_main);
                st->drag_splitter = -1;
                event->handled = true;
                return true;
            }
        }
    }

    return false;
}

static void lnv_wsv_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiSplitViewState_ *st = (const LnvUiSplitViewState_ *)self->state;
    LnvRect content;
    LnvWsvSplitterGeom_ stack_geoms[16];
    uint32_t cnt, i;
    LnvColor8 c_norm, c_hover;
    bool vertical;

    if (n == NULL) return;
    content = lnv_w_content_rect_(n, bounds);
    cnt = lnv_wsv_enumerate_splitters_(ui, n, content, stack_geoms, 16u);
    if (cnt == 0u) return;

    vertical = lnv_wsv_is_vertical_(ui, n);
    c_norm = lnv_w_theme_color_(ui, n, "color.splitter", lnv_color8(203u, 210u, 220u, 255u));
    c_hover = lnv_w_theme_color_(ui, n, "color.splitter.hover", lnv_color8(37u, 99u, 235u, 255u));

    for (i = 0u; i < cnt; ++i) {
        bool focused_sp = ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u) &&
                          (st->active_splitter >= 0 ? (uint32_t)st->active_splitter == i : i == 0u);
        bool hot = (st->hover_splitter == (int32_t)i || st->drag_splitter == (int32_t)i || focused_sp);
        LnvPaint p = lnv_paint_solid(hot ? c_hover : c_norm);
        LnvRect vr = stack_geoms[i].vis_rect;
        lnv_canvas_fill_rect(canvas, vr, &p);
        /* Subtle centered grip pill for desktop affordance. */
        if (vr.w >= 2.0f && vr.h >= 2.0f) {
            LnvColor8 grip = hot ? lnv_color8(255u, 255u, 255u, 220u) : lnv_w_color_darken_(c_norm, 0.82f);
            LnvPaint gp = lnv_paint_solid(grip);
            LnvRect gr;
            if (vertical) {
                float gw = fminf(32.0f, vr.w * 0.25f);
                float gh = fminf(2.0f, vr.h);
                gr = lnv_rect(vr.x + 0.5f * (vr.w - gw), vr.y + 0.5f * (vr.h - gh), gw, gh);
            } else {
                float gw = fminf(2.0f, vr.w);
                float gh = fminf(32.0f, vr.h * 0.25f);
                gr = lnv_rect(vr.x + 0.5f * (vr.w - gw), vr.y + 0.5f * (vr.h - gh), gw, gh);
            }
            lnv_canvas_fill_rounded_rect(canvas, gr, lnv_corner_radii(1.0f), &gp);
        }
    }
}

static void lnv_wsv_post_draw_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiSplitViewState_ *st;
    LnvRect content, pr;
    LnvColor8 c_hover;
    LnvPaint p;
    float thick;
    if (n == NULL || n->widget_state == NULL) return;
    st = (const LnvUiSplitViewState_ *)n->widget_state;
    if (st->drag_splitter < 0 || st->drag_live) return;

    content = lnv_w_content_rect_(n, bounds);
    thick = lnv_wsv_splitter_thickness_(ui, n);
    c_hover = lnv_w_theme_color_(ui, n, "color.splitter.hover", lnv_color8(37u, 99u, 235u, 255u));
    c_hover.a = 180u;
    p = lnv_paint_solid(c_hover);
    if (st->drag_vertical) {
        pr = lnv_rect(content.x, st->drag_preview_pos - 0.5f * thick, content.w, thick);
    } else {
        pr = lnv_rect(st->drag_preview_pos - 0.5f * thick, content.y, thick, content.h);
    }
    lnv_canvas_fill_rect(canvas, pr, &p);
}

static LnvSystemCursor lnv_wsv_cursor_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiSplitViewState_ *st;
    if (n == NULL || n->widget_state == NULL) return LNV_CURSOR_DEFAULT;
    st = (const LnvUiSplitViewState_ *)n->widget_state;
    /* Asked where the pointer is now: the divider may have come to it. */
    if (st->drag_splitter >= 0 ||
        lnv_wsv_hit_splitter_(ui, n, lnv_uiev_vp_to_local_(ui, n, ui->last_pointer_pos), NULL) >= 0) {
        return lnv_wsv_is_vertical_(ui, n) ? LNV_CURSOR_RESIZE_NS : LNV_CURSOR_RESIZE_EW;
    }
    return LNV_CURSOR_DEFAULT;
}

static const char *lnv_wsv_splitter_name_(uint32_t idx, uint32_t total)
{
    static const char *const k_names[16] = {
        "Splitter 1",  "Splitter 2",  "Splitter 3",  "Splitter 4",  "Splitter 5",  "Splitter 6",
        "Splitter 7",  "Splitter 8",  "Splitter 9",  "Splitter 10", "Splitter 11", "Splitter 12",
        "Splitter 13", "Splitter 14", "Splitter 15", "Splitter 16",
    };
    if (total <= 1u) return "Splitter";
    return (idx < 16u) ? k_names[idx] : "Splitter";
}

static uint32_t lnv_wsv_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvWsvSplitterGeom_ geoms[64];
    LnvRect content;
    uint32_t cnt, i;
    if (n == NULL) return 0u;
    content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    cnt = lnv_wsv_enumerate_splitters_(ui, n, content, geoms, 64u);
    if (out_sub_ids != NULL && max > 0u) {
        uint32_t wn = cnt < max ? cnt : max;
        for (i = 0u; i < wn; ++i) out_sub_ids[i] = i + 1u;
    }
    return cnt;
}

static LnvResult lnv_wsv_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiSplitViewState_ *st = (const LnvUiSplitViewState_ *)self->state;
    bool vertical;
    LnvWsvSplitterGeom_ geoms[64];
    LnvRect content, wb;
    uint32_t cnt, idx;
    const LnvUiNode_ *bn, *an;
    LnvUiSplitPaneCalc_ bc, ac;
    float scale, bs, as, total, min_v, max_v;

    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    vertical = lnv_wsv_is_vertical_(ui, n);
    if (sub_id == 0u) {
        io_info->flags |= vertical ? LNV_SEM_FLAG_VERTICAL : LNV_SEM_FLAG_HORIZONTAL;
        return LNV_OK;
    }

    content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    cnt = lnv_wsv_enumerate_splitters_(ui, n, content, geoms, 64u);
    idx = sub_id - 1u;
    if (idx >= cnt) return LNV_ERR_NOT_FOUND;

    bn = lnv_ui_get_node_(ui, geoms[idx].before);
    an = lnv_ui_get_node_(ui, geoms[idx].after);
    if (bn == NULL || an == NULL) return LNV_ERR_NOT_FOUND;

    scale = lnv_ui_effective_content_scale_(ui, self->node);
    lnv_wsv_read_pane_props_(ui, bn, st->last_avail_main, scale, &bc);
    lnv_wsv_read_pane_props_(ui, an, st->last_avail_main, scale, &ac);
    bs = bc.collapsed ? 0.0f : (vertical ? bn->layout.bounds.h : bn->layout.bounds.w);
    as = ac.collapsed ? 0.0f : (vertical ? an->layout.bounds.h : an->layout.bounds.w);
    total = bs + as;

    min_v = bc.collapsible ? 0.0f : bc.min_px;
    if (isfinite(ac.max_px) && total - ac.max_px > min_v) min_v = total - ac.max_px;
    max_v = isfinite(bc.max_px) ? bc.max_px : total;
    if (!ac.collapsible && total - ac.min_px < max_v) max_v = total - ac.min_px;
    if (max_v < min_v) max_v = min_v;

    io_info->base.role = LNV_ROLE_SPLITTER;
    io_info->base.name = lnv_wsv_splitter_name_(idx, cnt);
    io_info->base.value = bs;
    io_info->base.min_value = min_v;
    io_info->base.max_value = max_v;
    io_info->step = 10.0f;
    io_info->flags |= vertical ? LNV_SEM_FLAG_VERTICAL : LNV_SEM_FLAG_HORIZONTAL;
    io_info->base.states |= LNV_SEM_STATE_FOCUSABLE;
    if ((n->states & LNV_STATE_FOCUSED) != 0u) {
        uint32_t act = (st->active_splitter >= 0 && (uint32_t)st->active_splitter < cnt)
                           ? (uint32_t)st->active_splitter
                           : 0u;
        if (act == idx) io_info->base.states |= LNV_SEM_STATE_FOCUSED;
    }
    io_info->base.actions = LNV_SEM_ACTION_FOCUS;
    if (!(bc.locked && ac.locked)) {
        io_info->base.actions |= LNV_SEM_ACTION_INCREMENT | LNV_SEM_ACTION_DECREMENT | LNV_SEM_ACTION_SET_VALUE;
    }
    if (n->layout.has_arranged) {
        wb = lnv_node_window_bounds(ui, self->node);
        io_info->bounds_dip = lnv_rect(wb.x + geoms[idx].hit_rect.x, wb.y + geoms[idx].hit_rect.y,
                                       geoms[idx].hit_rect.w, geoms[idx].hit_rect.h);
    }
    return LNV_OK;
}

static LnvResult lnv_wsv_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiSplitViewState_ *st = (LnvUiSplitViewState_ *)self->state;
    LnvWsvSplitterGeom_ geoms[64];
    LnvRect content;
    uint32_t cnt, idx;
    const LnvUiNode_ *bn, *an;
    LnvUiSplitPaneCalc_ bc, ac;
    bool vertical;
    float scale, bs, as, total, target, nb, na;
    bool cb = false, ca = false;

    if (sub_id == 0u) return LNV_ERR_UNSUPPORTED;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;

    content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    cnt = lnv_wsv_enumerate_splitters_(ui, n, content, geoms, 64u);
    idx = sub_id - 1u;
    if (idx >= cnt) return LNV_ERR_NOT_FOUND;

    if (action == LNV_SEM_ACTION_FOCUS) {
        st->active_splitter = (int32_t)idx;
        lnv_node_invalidate_render(ui, self->node);
        {
            LnvResult fr = lnv_node_focus(ui, self->node, LNV_FOCUS_PROGRAM);
            if (fr == LNV_OK) lnv_uisem_notify_focus_(ui);
            return fr;
        }
    }

    if (action != LNV_SEM_ACTION_INCREMENT && action != LNV_SEM_ACTION_DECREMENT && action != LNV_SEM_ACTION_SET_VALUE) {
        return LNV_ERR_UNSUPPORTED;
    }

    bn = lnv_ui_get_node_(ui, geoms[idx].before);
    an = lnv_ui_get_node_(ui, geoms[idx].after);
    if (bn == NULL || an == NULL) return LNV_ERR_NOT_FOUND;

    vertical = lnv_wsv_is_vertical_(ui, n);
    scale = lnv_ui_effective_content_scale_(ui, self->node);
    lnv_wsv_read_pane_props_(ui, bn, st->last_avail_main, scale, &bc);
    lnv_wsv_read_pane_props_(ui, an, st->last_avail_main, scale, &ac);
    bs = bc.collapsed ? 0.0f : (vertical ? bn->layout.bounds.h : bn->layout.bounds.w);
    as = ac.collapsed ? 0.0f : (vertical ? an->layout.bounds.h : an->layout.bounds.w);
    total = bs + as;

    if (action == LNV_SEM_ACTION_INCREMENT) {
        target = bs + 10.0f;
    } else if (action == LNV_SEM_ACTION_DECREMENT) {
        target = bs - 10.0f;
    } else {
        if (arg == NULL) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "SplitView splitter SET_VALUE: arg is NULL");
        }
        if (arg->type == LNV_VALUE_FLOAT && isfinite(arg->u.f)) {
            target = arg->u.f;
        } else if (arg->type == LNV_VALUE_INT32) {
            target = (float)arg->u.i;
        } else {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "SplitView splitter SET_VALUE: expected FLOAT or INT32");
        }
    }

    if (bc.collapsible && target <= 0.0f) {
        cb = true;
        nb = 0.0f;
        na = total;
    } else if (ac.collapsible && target >= total) {
        ca = true;
        na = 0.0f;
        nb = total;
    } else {
        nb = target;
        if (nb < bc.min_px) nb = bc.min_px;
        if (nb > bc.max_px) nb = bc.max_px;
        na = total - nb;
        if (na < ac.min_px) {
            na = ac.min_px;
            nb = total - na;
        }
        if (na > ac.max_px) {
            na = ac.max_px;
            nb = total - na;
        }
    }
    st->active_splitter = (int32_t)idx;
    st->drag_splitter = (int32_t)idx;
    st->drag_before_node = geoms[idx].before;
    st->drag_after_node = geoms[idx].after;
    lnv_wsv_apply_resize_(ui, self->node, st, nb, na, cb, ca,
                          st->last_px_per_fill > 0.0f ? st->last_px_per_fill : st->last_avail_main);
    st->drag_splitter = -1;
    return LNV_OK;
}

static uint32_t lnv_wsv_sem_focused_sub_id_(const LnvWidgetSelf *self)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiSplitViewState_ *st = (const LnvUiSplitViewState_ *)self->state;
    LnvWsvSplitterGeom_ geoms[64];
    LnvRect content;
    uint32_t cnt;
    if (n == NULL || st == NULL) return 0u;
    content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    cnt = lnv_wsv_enumerate_splitters_(ui, n, content, geoms, 64u);
    if (cnt == 0u) return 0u;
    if (st->active_splitter >= 0 && (uint32_t)st->active_splitter < cnt) {
        return (uint32_t)st->active_splitter + 1u;
    }
    return 1u;
}

static uint32_t lnv_wsv_sem_hit_test_sub_id_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    int32_t hit;
    if (n == NULL) return 0u;
    hit = lnv_wsv_hit_splitter_(ui, n, local_point, NULL);
    return hit >= 0 ? (uint32_t)hit + 1u : 0u;
}

static const LnvUiCallbacksSem_ lnv_cb_split_view_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wsv_init_,
    NULL,
    lnv_wsv_measure_,
    lnv_wsv_arrange_,
    lnv_wsv_draw_,
    lnv_wsv_event_,
    NULL,
    NULL,
    NULL,
    lnv_wsv_sem_virtual_children_,
    lnv_wsv_sem_info_,
    lnv_wsv_sem_action_,
    lnv_wsv_sem_focused_sub_id_,
    lnv_wsv_sem_hit_test_sub_id_
};

static const LnvUiClassHooks_ lnv_hooks_split_view_ = {false, NULL, lnv_wsv_post_draw_, lnv_wsv_cursor_, NULL, NULL, NULL,
                                                       NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, lnv_ui_leaves_as_it_is_};

/* The splitters; the panes are not controls. */
static bool lnv_wsv_touch_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    LnvWsvSplitterGeom_ geoms[16];
    LnvRect content = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    uint32_t cnt = lnv_wsv_enumerate_splitters_(ui, n, content, geoms, 16u), i;
    bool found = false;
    for (i = 0u; i < cnt; ++i) {
        lnv_uitouch_nearer_(geoms[i].vis_rect, lnv_wsv_is_vertical_(ui, n) ? LNV_UITOUCH_Y_ : LNV_UITOUCH_X_, at, &found, out);
    }
    return found;
}

LnvResult lnv_ui_register_widget_split_view(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_split_view_, &lnv_cb_split_view_,
                                             sizeof(LnvUiSplitViewState_), LNV_ALIGNOF(LnvUiSplitViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_SPLIT_VIEW, &lnv_hooks_split_view_);
    if (r == LNV_OK) ui->kind.split_flush_resize = lnv_wsv_flush_resize_;
    if (r == LNV_OK) lnv_uireg_set_touch_part_(ui, LNV_WIDGET_SPLIT_VIEW, lnv_wsv_touch_part_);
    return r;
}
