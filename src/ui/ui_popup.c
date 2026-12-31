/*
 * Lunivect UI - Same-surface overlay popups (placement, viewport flip/clamp, modal & light-dismiss)
 * (T2-UI-01 PR 5/5, RFC-0011 §10).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <math.h>
#include <string.h>

LnvResult lnv_uipop_init_(LnvUi *ui)
{
    lnv_vec_init(&ui->popups, ui->alloc, sizeof(LnvUiPopupEntry_), LNV_ALIGNOF(LnvUiPopupEntry_));
    return LNV_OK;
}

void lnv_uipop_destroy_(LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->popups.count; ++i) {
        LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        LnvUiNode_ *n = lnv_ui_get_node_(ui, pe->content);
        if (n != NULL) n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_POPUP_ROOT);
    }
    lnv_vec_destroy(&ui->popups);
}

static size_t lnv_uipop_find_idx_(const LnvUi *ui, LnvNode content)
{
    size_t i;
    for (i = 0u; i < ui->popups.count; ++i) {
        if (LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content.id == content.id) return i;
    }
    return SIZE_MAX;
}

/* True if following anchor -> enclosing popup root reaches `popup_root` or enters a cycle (KI-2144). */
static bool lnv_uipop_anchor_has_cycle_(const LnvUi *ui, LnvNode popup_root, LnvNode anchor)
{
    size_t hops = 0u;
    LnvNode cur = anchor;
    while (cur.id != 0u && hops <= ui->popups.count) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        uint32_t depth = 0u;
        while (n != NULL && depth++ <= LNV_UI_MAX_DEPTH + 1u) {
            if (n->self_handle.id == popup_root.id) return true;
            if (n->parent.id == 0u) break;
            n = lnv_ui_get_node_(ui, n->parent);
        }
        if (n == NULL || (n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) == 0u) return false;
        {
            size_t pidx = lnv_uipop_find_idx_(ui, n->self_handle);
            if (pidx == SIZE_MAX) return false;
            cur = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, pidx)->anchor;
            hops++;
        }
    }
    return cur.id != 0u;
}

LnvNode lnv_uipop_inherit_parent_(const LnvUi *ui, LnvNode popup_root)
{
    size_t idx = lnv_uipop_find_idx_(ui, popup_root);
    if (idx != SIZE_MAX) {
        LnvNode anchor = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx)->anchor;
        if (anchor.id != 0u && lnv_ui_get_node_(ui, anchor) != NULL &&
            !lnv_uipop_anchor_has_cycle_(ui, popup_root, anchor)) {
            return anchor;
        }
        anchor = lnv_ui_viewport_root_(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx)->viewport);
        if (anchor.id != 0u && lnv_ui_get_node_(ui, anchor) != NULL) return anchor;
    }
    return ui->root;
}

void lnv_uipop_mark_children_dirty_(LnvUi *ui, LnvNode inherit_parent)
{
    size_t i;
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        if (lnv_uipop_inherit_parent_(ui, pe->content).id == inherit_parent.id) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, pe->content);
            if (cn != NULL) {
                lnv_ui_mark_node_dirty_(ui, cn,
                                        LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_SUBTREE_STYLE | LNV_UI_DIRTY_ARRANGE |
                                            LNV_UI_DIRTY_RENDER);
            }
        }
    }
}

static float lnv_uipop_clamp_(float v, float lo, float hi)
{
    if (hi < lo) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* False: it is not placed at an anchor, or that is gone. */
static bool lnv_uipop_anchor_seen_(const LnvUi *ui, const LnvUiPopupEntry_ *pe, LnvRect *out)
{
    const LnvUiNode_ *an = pe->anchor.id != 0u ? lnv_ui_get_node_(ui, pe->anchor) : NULL;
    if (pe->placement == LNV_POPUP_POINTER || pe->center_in_viewport || an == NULL) return false;
    *out = lnv_uiev_seen_box_(ui, an, lnv_node_window_bounds(ui, pe->anchor));
    return true;
}

bool lnv_uipop_anchors_moved_(const LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        LnvRect at;
        if (lnv_uipop_anchor_seen_(ui, pe, &at) && memcmp(&at, &pe->anchor_at, sizeof(at)) != 0) return true;
    }
    return false;
}

void lnv_uipop_layout_all_(LnvUi *ui)
{
    size_t i;
    LnvViewportId saved_vp = ui->layout_active_viewport;
    LnvNode saved_root = ui->layout_active_root;
    float saved_scale = ui->layout_active_scale;

    for (i = 0u; i < ui->popups.count; ++i) {
        LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, pe->content);
        LnvNode ip_h = lnv_uipop_inherit_parent_(ui, pe->content);
        const LnvUiNode_ *ip_n = lnv_ui_get_node_(ui, ip_h);
        bool is_rtl = (ip_n != NULL && ip_n->layout_cache.direction == 2u);
        LnvConstraints c;
        LnvMeasureResult m;
        LnvRect anchor_r;
        float vp_w = ui->frame.width;
        float vp_h = ui->frame.height;
        float min_x = 0.0f;
        float min_y = 0.0f;
        float max_x = vp_w;
        float max_y = vp_h;
        float vp_scale = (ui->has_frame && ui->frame.content_scale > 0.0f) ? ui->frame.content_scale : 1.0f;
        float pw, ph, x, y;
        LnvPopupPlacement pl = pe->placement;

        if (cn == NULL) continue;
        if (pe->viewport == LNV_VIEWPORT_MAIN && !ui->has_frame) continue;
        if (pe->viewport != LNV_VIEWPORT_MAIN) {
            uint32_t vi;
            bool found = false;
            for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
                if (ui->viewports[vi].active && ui->viewports[vi].id == pe->viewport) {
                    vp_w = ui->viewports[vi].metrics.width;
                    vp_h = ui->viewports[vi].metrics.height;
                    max_x = vp_w;
                    max_y = vp_h;
                    vp_scale = ui->viewports[vi].metrics.content_scale > 0.0f ? ui->viewports[vi].metrics.content_scale
                                                                              : 1.0f;
                    ui->layout_active_viewport = pe->viewport;
                    ui->layout_active_root = ui->viewports[vi].root;
                    found = true;
                    break;
                }
            }
            if (!found) continue;
        } else {
            /* Overlays are always clamped inside safe area & above soft keyboard (RFC-0025 §4.3). */
            float bot_inset = ui->safe_insets.safe.bottom;
            if (ui->safe_insets.ime_visible && ui->safe_insets.ime.bottom > bot_inset) {
                bot_inset = ui->safe_insets.ime.bottom;
            }
            min_x = ui->safe_insets.safe.left;
            min_y = ui->safe_insets.safe.top;
            max_x = fmaxf(min_x, vp_w - ui->safe_insets.safe.right);
            max_y = fmaxf(min_y, vp_h - bot_inset);
            ui->layout_active_viewport = LNV_VIEWPORT_MAIN;
            ui->layout_active_root = ui->root;
        }
        ui->layout_active_scale = vp_scale;
        if (pe->last_layout_scale != vp_scale) {
            lnv_uilay_invalidate_subtree_measure_ext_(ui, pe->content);
            pe->last_layout_scale = vp_scale;
        }

        c.min_width = 0.0f;
        c.min_height = 0.0f;
        c.max_width = fmaxf(0.0f, max_x - min_x);
        c.max_height = fmaxf(0.0f, max_y - min_y);
        if (ip_n != NULL && ip_n->widget_id == LNV_WIDGET_MENU_BAR) {
            /* A long dropdown scrolls; it must not cover the bar, whose other menus are one move away. */
            LnvRect bar_r = lnv_node_window_bounds(ui, ip_h);
            float room = fmaxf(max_y - (bar_r.y + bar_r.h + pe->offset.y), bar_r.y - min_y);
            c.max_height = fminf(c.max_height, fmaxf(0.0f, room));
        }
        m = lnv_uilay_measure_node_ext_(ui, cn, c);
        if (ui->layout_error != LNV_OK) break;

        pw = fminf(m.size.x, c.max_width);
        ph = fminf(m.size.y, c.max_height);

        if (pl == LNV_POPUP_POINTER) {
            LnvVec2 pt = pe->has_open_pointer_pos ? pe->open_pointer_pos : lnv_vec2(0.0f, 0.0f);
            anchor_r = lnv_rect(pt.x, pt.y, 0.0f, 0.0f);
        } else if (pe->center_in_viewport) {
            anchor_r = lnv_rect(min_x, min_y, c.max_width, c.max_height);
        } else if (lnv_uipop_anchor_seen_(ui, pe, &anchor_r)) {
            pe->anchor_at = anchor_r;
            if (pe->viewport == LNV_VIEWPORT_MAIN) anchor_r.y += ui->ime_pan_y;
        } else {
            anchor_r = lnv_rect(min_x, min_y, c.max_width, c.max_height);
        }

        /* Mirror START/END in RTL. */
        if (is_rtl) {
            if (pl == LNV_POPUP_START) pl = LNV_POPUP_END;
            else if (pl == LNV_POPUP_END) pl = LNV_POPUP_START;
        }

        switch (pl) {
        case LNV_POPUP_BELOW:
            /* Align to anchor's leading edge (left in LTR, right in RTL; KI-374). */
            x = is_rtl ? anchor_r.x + anchor_r.w - pw - pe->offset.x : anchor_r.x + pe->offset.x;
            y = anchor_r.y + anchor_r.h + pe->offset.y;
            /* Flip to ABOVE if overflowing bottom and ABOVE has more room (RFC-0011 §10). */
            if (y + ph > max_y && (anchor_r.y - min_y) - pe->offset.y >= ph) {
                y = anchor_r.y - ph - pe->offset.y;
            }
            break;
        case LNV_POPUP_ABOVE:
            x = is_rtl ? anchor_r.x + anchor_r.w - pw - pe->offset.x : anchor_r.x + pe->offset.x;
            y = anchor_r.y - ph - pe->offset.y;
            if (y < min_y && anchor_r.y + anchor_r.h + pe->offset.y + ph <= max_y) {
                y = anchor_r.y + anchor_r.h + pe->offset.y;
            }
            break;
        case LNV_POPUP_START:
            x = anchor_r.x - pw - pe->offset.x;
            y = anchor_r.y + pe->offset.y;
            if (x < min_x && anchor_r.x + anchor_r.w + pe->offset.x + pw <= max_x) {
                x = anchor_r.x + anchor_r.w + pe->offset.x;
            }
            break;
        case LNV_POPUP_END:
            x = anchor_r.x + anchor_r.w + pe->offset.x;
            y = anchor_r.y + pe->offset.y;
            if (x + pw > max_x && (anchor_r.x - min_x) - pe->offset.x >= pw) {
                x = anchor_r.x - pw - pe->offset.x;
            }
            break;
        case LNV_POPUP_CENTER:
            x = anchor_r.x + (anchor_r.w - pw) * 0.5f + pe->offset.x;
            if (cn->widget_id == LNV_WIDGET_COMMAND_PALETTE) {
                /* rv430 B4 (RFC-0028 §5.2): fixed top edge at max(24 DIP, 12% of viewport height). */
                y = anchor_r.y + fmaxf(24.0f, floorf(anchor_r.h * 0.12f)) + pe->offset.y;
            } else {
                y = anchor_r.y + (anchor_r.h - ph) * 0.5f + pe->offset.y;
            }
            break;
        case LNV_POPUP_POINTER:
        default:
            x = anchor_r.x + pe->offset.x;
            y = anchor_r.y + pe->offset.y;
            if (x + pw > max_x && (anchor_r.x - min_x) - pe->offset.x >= pw) x = anchor_r.x - pw - pe->offset.x;
            if (y + ph > max_y && (anchor_r.y - min_y) - pe->offset.y >= ph) y = anchor_r.y - ph - pe->offset.y;
            break;
        }

        /* Final safe-area + IME clamp if neither side fits cleanly (RFC-0011 §10, RFC-0025 §4.3). */
        x = lnv_uipop_clamp_(x, min_x, max_x - pw);
        y = lnv_uipop_clamp_(y, min_y, max_y - ph);

        lnv_uilay_arrange_node_ext_(ui, cn, lnv_rect(x, y, pw, ph), lnv_vec2(c.max_width, c.max_height));
    }
    ui->layout_active_viewport = saved_vp;
    ui->layout_active_root = saved_root;
    ui->layout_active_scale = saved_scale;
}

LnvNode lnv_uipop_hit_test_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 pt, bool *out_blocked_below)
{
    LnvNode none;
    size_t i;
    none.id = 0u;
    if (out_blocked_below != NULL) *out_blocked_below = false;

    for (i = ui->popups.count; i > 0u; --i) {
        LnvUiPopupEntry_ pe;
        const LnvUiNode_ *cn;
        LnvNode hit;
        if (i > ui->popups.count) continue; /* the hit_test of a widget has closed some */
        pe = *LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i - 1u);
        if (pe.viewport != viewport) continue;
        cn = lnv_ui_get_node_(ui, pe.content);
        if (cn == NULL) continue;
        hit = lnv_uiev_hit_test_node_(ui, cn, pt);
        if (hit.id != 0u) return hit;
        if ((pe.flags & LNV_POPUP_MODAL) != 0u) {
            if (out_blocked_below != NULL) *out_blocked_below = true;
            return none;
        }
    }
    return none;
}

LnvNode lnv_uipop_top_modal_(const LnvUi *ui, LnvViewportId viewport)
{
    LnvNode none;
    size_t i;
    none.id = 0u;
    for (i = ui->popups.count; i > 0u; --i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i - 1u);
        if (pe->viewport == viewport && (pe->flags & LNV_POPUP_MODAL) != 0u &&
            lnv_ui_get_node_(ui, pe->content) != NULL) {
            return pe->content;
        }
    }
    return none;
}

static void lnv_uipop_close_idx_(LnvUi *ui, size_t idx, LnvPopupCloseReason reason)
{
    LnvUiPopupEntry_ pe;
    LnvUiNode_ *cn;
    LnvPopupClosedEventArgs args;
    bool focus_was_inside = false;
    LnvNode none;
    none.id = 0u;

    if (idx >= ui->popups.count) return;
    pe = *LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx);
    if (idx + 1u < ui->popups.count) {
        memmove(LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx),
                LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx + 1u),
                (ui->popups.count - idx - 1u) * sizeof(LnvUiPopupEntry_));
    }
    ui->popups.count--;
    lnv_uilay_root_left_(ui);

    if (ui->focused_node.id != 0u && lnv_uiev_is_ancestor_ext_(ui, pe.content, ui->focused_node)) {
        focus_was_inside = true;
    }

    cn = lnv_ui_get_node_(ui, pe.content);
    if (cn != NULL) {
        LnvNode vp_root = lnv_ui_viewport_root_(ui, pe.viewport);
        if (ui->motion != NULL && !ui->ui_destroying) ui->motion->hooks->on_popup_close(ui, &pe, cn);
        /* Keep callback_depth held across on_node_detach_ so FOCUS_LOST destroying the popup content defers
           reclaim until after on_node_detach_ finishes reading `cn` (finding 9). */
        ui->callback_depth++;
        lnv_uisem_notify_node_destroyed_(ui, cn, vp_root.id != 0u ? vp_root : ui->root);
        cn = lnv_ui_get_node_(ui, pe.content);
        if (cn != NULL) {
            cn->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_POPUP_ROOT);
            if (!ui->ui_destroying) lnv_uiev_on_node_detach_(ui, cn, none);
        }
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
    }

    if (!ui->ui_destroying && focus_was_inside && (pe.flags & LNV_POPUP_NO_FOCUS) == 0u && pe.prev_focus.id != 0u &&
        lnv_uiev_node_is_interactable_(ui, lnv_ui_get_node_(ui, pe.prev_focus))) {
        (void)lnv_node_focus(ui, pe.prev_focus, LNV_FOCUS_PROGRAM);
    }

    ui->tree_dirty |= LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS;
    ui->cursor_stale = true;
    args.reason = reason;
    if (!ui->ui_destroying && lnv_ui_get_node_(ui, pe.content) != NULL) {
        (void)lnv_uiev_dispatch_ext_(ui, pe.content, LNV_UI_EVENT_POPUP_CLOSED, LNV_ROUTING_DIRECT, &args);
    }
}

void lnv_uipop_close_light_dismiss_for_viewport_(LnvUi *ui, LnvViewportId viewport)
{
    size_t i = ui->popups.count;
    while (i > 0u) {
        const LnvUiPopupEntry_ *pe;
        i--;
        if (i >= ui->popups.count) {
            i = ui->popups.count;
            continue;
        }
        pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        if (pe->viewport == viewport && (pe->flags & LNV_POPUP_MODAL) == 0u &&
            (pe->flags & LNV_POPUP_LIGHT_DISMISS) != 0u) {
            lnv_uipop_close_idx_(ui, i, LNV_POPUP_CLOSE_OUTSIDE);
        }
    }
}

bool lnv_uipop_on_pointer_down_(LnvUi *ui, LnvViewportId viewport, LnvVec2 pt)
{
    bool consumed = false;
    size_t guard = 0u;
    while (ui->popups.count > 0u && guard++ < 64u) {
        size_t i, top = SIZE_MAX;
        for (i = ui->popups.count; i > 0u; --i) {
            if (LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i - 1u)->viewport == viewport) {
                top = i - 1u;
                break;
            }
        }
        if (top == SIZE_MAX) break;
        {
            const LnvUiPopupEntry_ pe = *LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, top);
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, pe.content);
            LnvNode hit = cn != NULL ? lnv_uiev_hit_test_node_(ui, cn, pt) : pe.content;
            bool was_modal = (pe.flags & LNV_POPUP_MODAL) != 0u;
            if (hit.id != 0u) break; /* click landed inside topmost popup of this viewport */
            if (top >= ui->popups.count || LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, top)->content.id != pe.content.id) {
                continue; /* the hit_test of a widget has closed it, or another one */
            }
            if ((pe.flags & LNV_POPUP_LIGHT_DISMISS) != 0u) {
                LnvNode anchor = pe.anchor;
                lnv_uipop_close_idx_(ui, top, LNV_POPUP_CLOSE_OUTSIDE);
                if (!was_modal && anchor.id != 0u) {
                    ui->popup_dismiss_anchor = anchor;
                }
                if (was_modal) {
                    consumed = true;
                    break; /* modal scrim absorbs dismissing click so underlying controls are not triggered */
                }
                continue;
            }
            if (was_modal) {
                consumed = true;
                break; /* modal blocks clicks below */
            }
            break;
        }
    }
    return consumed;
}

static bool lnv_uipop_anchor_disabled_(const LnvUi *ui, LnvNode anchor)
{
    const LnvUiNode_ *cur = lnv_ui_get_node_(ui, anchor);
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if ((cur->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u ||
            (cur->states & LNV_STATE_DISABLED) != 0u) {
            return true;
        }
        if (cur->self_handle.id == ui->root.id ||
            (cur->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) {
            return false;
        }
        if (cur->parent.id != 0u) {
            cur = lnv_ui_get_node_(ui, cur->parent);
        } else if ((cur->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            LnvNode ih = lnv_uipop_inherit_parent_(ui, cur->self_handle);
            if (ih.id == cur->self_handle.id || ih.id == 0u) return false;
            cur = lnv_ui_get_node_(ui, ih);
        } else {
            return false;
        }
    }
    return false;
}

void lnv_uipop_close_disabled_anchors_(LnvUi *ui)
{
    LnvNode to_close[64];
    size_t n_close = 0u, i;
    if (ui == NULL || ui->ui_destroying || ui->popups.count == 0u) return;
    /* Snapshot top-down once so a hostile on_closed handler re-opening a popup cannot loop forever. */
    for (i = ui->popups.count; i > 0u && n_close < 64u; --i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i - 1u);
        if (pe->anchor.id == 0u || (pe->flags & LNV_POPUP_LIGHT_DISMISS) == 0u) continue;
        if (lnv_uipop_anchor_disabled_(ui, pe->anchor)) {
            to_close[n_close++] = pe->content;
        }
    }
    for (i = 0u; i < n_close; ++i) {
        size_t idx = lnv_uipop_find_idx_(ui, to_close[i]);
        if (idx != SIZE_MAX) {
            lnv_uipop_close_idx_(ui, idx, LNV_POPUP_CLOSE_PROGRAM);
        }
    }
}

void lnv_uipop_close_hidden_anchors_(LnvUi *ui)
{
    uint32_t guard = 0u;
    if (ui == NULL || ui->popups.count == 0u) return;
    while (guard++ < 1024u) {
        size_t i, found = SIZE_MAX;
        for (i = ui->popups.count; i > 0u; --i) {
            const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i - 1u);
            const LnvUiNode_ *an;
            const LnvUiNode_ *cur;
            uint32_t dg = 0u;
            bool visible = false;
            if (pe->anchor.id == 0u) continue;
            an = lnv_ui_get_node_(ui, pe->anchor);
            if (an == NULL || (an->widget_id != LNV_WIDGET_TOOL_BAR && an->widget_id != LNV_WIDGET_MENU_BAR)) continue;
            cur = an;
            while (cur != NULL && dg++ <= LNV_UI_MAX_DEPTH + 1u) {
                if (cur->layout_cache.visibility != 0u ||
                    (cur->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
                    visible = false;
                    break;
                }
                if (cur->self_handle.id == ui->root.id ||
                    (cur->flags & (LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) {
                    visible = true;
                    break;
                }
                if (cur->parent.id == 0u) break;
                cur = lnv_ui_get_node_(ui, cur->parent);
            }
            if (!visible) {
                found = i - 1u;
                break;
            }
        }
        if (found == SIZE_MAX) break;
        lnv_uipop_close_idx_(ui, found, LNV_POPUP_CLOSE_PROGRAM);
    }
    lnv_uipop_close_disabled_anchors_(ui);
}

void lnv_uipop_close_for_viewport_(LnvUi *ui, LnvViewportId viewport)
{
    size_t guard = 0u;
    while (ui->popups.count > 0u && guard++ < 64u) {
        size_t i, found = SIZE_MAX;
        for (i = ui->popups.count; i > 0u; --i) {
            if (LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i - 1u)->viewport == viewport) {
                found = i - 1u;
                break;
            }
        }
        if (found == SIZE_MAX) break;
        lnv_uipop_close_idx_(ui, found, LNV_POPUP_CLOSE_PROGRAM);
    }
}

bool lnv_uipop_on_escape_(LnvUi *ui, LnvViewportId viewport)
{
    size_t i;
    for (i = ui->popups.count; i > 0u; --i) {
        size_t top = i - 1u;
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, top);
        if (pe->viewport != viewport) continue;
        if ((pe->flags & LNV_POPUP_LIGHT_DISMISS) != 0u) {
            lnv_uipop_close_idx_(ui, top, LNV_POPUP_CLOSE_ESCAPE);
            return true;
        }
        return false;
    }
    return false;
}

void lnv_uipop_on_node_destroy_(LnvUi *ui, LnvUiNode_ *n)
{
    size_t i;
    size_t idx = lnv_uipop_find_idx_(ui, n->self_handle);
    if (idx != SIZE_MAX) {
        if (idx + 1u < ui->popups.count) {
            memmove(LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx),
                    LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx + 1u),
                    (ui->popups.count - idx - 1u) * sizeof(LnvUiPopupEntry_));
        }
        ui->popups.count--;
        lnv_uilay_root_left_(ui);
        n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_POPUP_ROOT);
    }
    /* If any open popup was anchored to the destroyed node, re-inherit from ui->root on next update. */
    for (i = 0u; i < ui->popups.count; ++i) {
        LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        if (pe->anchor.id == n->self_handle.id) {
            LnvUiNode_ *cn = lnv_ui_get_node_(ui, pe->content);
            pe->anchor.id = 0u;
            if (cn != NULL) {
                lnv_ui_mark_node_dirty_(ui, cn,
                                        LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_SUBTREE_STYLE |
                                            LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            }
        }
    }
}

bool lnv_uipop_is_open_(const LnvUi *ui, LnvNode content)
{
    return lnv_uipop_find_idx_(ui, content) != SIZE_MAX;
}

LnvResult lnv_uipop_open_custom_(LnvUi *ui, const LnvPopupDesc *desc, bool has_point, LnvVec2 point,
                                 bool center_in_viewport)
{
    LnvUiNode_ *cn;
    LnvUiPopupEntry_ pe;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && desc != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_open_popup");
    if (r != LNV_OK) return r;
    if (desc->size < sizeof(LnvPopupDesc) || desc->placement > LNV_POPUP_POINTER ||
        (desc->flags & ~(LNV_POPUP_MODAL | LNV_POPUP_LIGHT_DISMISS | LNV_POPUP_NO_FOCUS | LNV_POPUP_SCRIM)) != 0u ||
        !isfinite(desc->offset.x) || !isfinite(desc->offset.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_open_popup: invalid popup desc");
    }

    cn = lnv_ui_get_node_(ui, desc->content);
    if (cn == NULL) return LNV_ERR_STALE_HANDLE;
    if ((cn->flags & LNV_UI_NODE_FLAG_ROOT) != 0u || cn->parent.id != 0u ||
        (cn->flags & (LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_ui_open_popup: content must be a detached non-root node not already open as a popup");
    }
    if (desc->anchor.id != 0u && lnv_ui_get_node_(ui, desc->anchor) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }

    memset(&pe, 0, sizeof(pe));
    pe.content = desc->content;
    pe.anchor = desc->anchor;
    pe.viewport = desc->anchor.id != 0u ? lnv_ui_node_viewport_(ui, desc->anchor) : LNV_VIEWPORT_MAIN;
    pe.placement = desc->placement;
    pe.offset = desc->offset;
    pe.flags = desc->flags;
    pe.prev_focus = ui->focused_node;
    pe.outer_focus = lnv_uipop_outer_focus_(ui, ui->focused_node);
    pe.open_pointer_pos = has_point ? point : ui->last_pointer_pos;
    pe.has_open_pointer_pos = has_point ? true : ui->has_last_pointer_pos;
    pe.center_in_viewport = center_in_viewport;

    r = lnv_vec_push(&ui->popups, &pe);
    if (r != LNV_OK) return r;

    cn->flags |= (uint16_t)LNV_UI_NODE_FLAG_POPUP_ROOT;
    if (ui->motion != NULL) ui->motion->hooks->on_popup_open(ui, desc->content, pe.viewport);
    lnv_uistyle_mark_subtree_dirty_(ui, desc->content);
    lnv_ui_mark_node_dirty_(ui, cn, LNV_UI_DIRTY_ALL);
    {
        LnvNode vp_root = lnv_ui_viewport_root_(ui, pe.viewport);
        lnv_uisem_notify_structure_(ui, vp_root.id != 0u ? vp_root : ui->root);
    }

    /* Modal popup takes focus into its viewport's modal scope unless NO_FOCUS is set (RFC-0011 §10). */
    if ((desc->flags & LNV_POPUP_MODAL) != 0u && (desc->flags & LNV_POPUP_NO_FOCUS) == 0u) {
        ui->active_viewport = pe.viewport;
        if (!lnv_ui_move_focus(ui, LNV_FOCUS_NEXT)) {
            LnvNode none;
            none.id = 0u;
            (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
        }
    }
    return LNV_OK;
}

void lnv_uipop_close_with_reason_(LnvUi *ui, LnvNode content, LnvPopupCloseReason reason)
{
    size_t idx;
    if (ui == NULL || content.id == 0u) return;
    idx = lnv_uipop_find_idx_(ui, content);
    if (idx != SIZE_MAX) {
        lnv_uipop_close_idx_(ui, idx, reason);
    }
}

void lnv_uipop_layout_alone_(LnvUi *ui)
{
    ui->in_layout_depth++;
    ui->callback_depth++; /* as in lnv_uilay_run_ */
    lnv_uipop_layout_all_(ui);
    ui->in_layout_depth--;
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
}

LnvResult lnv_ui_open_popup(LnvUi *ui, const LnvPopupDesc *desc)
{
    return lnv_uipop_open_custom_(ui, desc, false, lnv_vec2(0.0f, 0.0f), false);
}

void lnv_ui_close_popup(LnvUi *ui, LnvNode content)
{
    size_t idx;
    if (ui == NULL || content.id == 0u) return;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return;
    if (lnv_ui_is_read_only_(ui)) return;
    idx = lnv_uipop_find_idx_(ui, content);
    if (idx != SIZE_MAX) {
        lnv_uipop_close_idx_(ui, idx, LNV_POPUP_CLOSE_PROGRAM);
    }
}

bool lnv_uipop_close_top_for_back_(LnvUi *ui, LnvViewportId viewport)
{
    size_t i;
    if (ui == NULL || ui->popups.count == 0u) return false;
    for (i = ui->popups.count; i > 0u; --i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i - 1u);
        if (pe->viewport == viewport && lnv_ui_get_node_(ui, pe->content) != NULL) {
            lnv_uipop_close_idx_(ui, i - 1u, LNV_POPUP_CLOSE_ESCAPE);
            return true;
        }
    }
    return false;
}

static bool lnv_uipop_node_in_open_popup_(const LnvUi *ui, LnvNode node, size_t *out_idx)
{
    const LnvUiNode_ *cur = lnv_ui_get_node_(ui, node);
    uint32_t depth = 0u;
    if (out_idx != NULL) *out_idx = SIZE_MAX;
    while (cur != NULL && cur->parent.id != 0u && depth++ <= LNV_UI_MAX_DEPTH + 1u) {
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    if (cur == NULL || (cur->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) == 0u) return false;
    {
        size_t idx = lnv_uipop_find_idx_(ui, cur->self_handle);
        if (idx == SIZE_MAX) return false;
        if (out_idx != NULL) *out_idx = idx;
        return true;
    }
}

LnvNode lnv_uipop_outer_focus_(const LnvUi *ui, LnvNode focus)
{
    LnvNode cur = focus;
    LnvNode fallback;
    uint32_t hop = 0u;
    fallback.id = 0u;
    if (ui == NULL || ui->popups.count == 0u) return cur;
    while (cur.id != 0u && hop++ < 64u) {
        size_t idx = SIZE_MAX;
        const LnvUiPopupEntry_ *pe;
        if (lnv_ui_get_node_(ui, cur) == NULL) break;
        if (!lnv_uipop_node_in_open_popup_(ui, cur, &idx)) return cur;
        pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, idx);
        if (fallback.id == 0u && pe->outer_focus.id != 0u) fallback = pe->outer_focus;
        if (pe->prev_focus.id == cur.id) break;
        cur = pe->prev_focus;
    }
    if (fallback.id != 0u && lnv_ui_get_node_(ui, fallback) != NULL &&
        !lnv_uipop_node_in_open_popup_(ui, fallback, NULL)) {
        return fallback;
    }
    {
        LnvNode z;
        z.id = 0u;
        return z;
    }
}
