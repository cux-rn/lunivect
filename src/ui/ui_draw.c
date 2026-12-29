/*
 * Lunivect UI - Render2D draw recording & custom window-chrome hit-testing
 * (T2-UI-01 PR 5/5, RFC-0011 §2, §15.2).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int lnv_uidraw_zchild_asc_cmp_(const void *a, const void *b)
{
    const LnvUiZChild_ *za = (const LnvUiZChild_ *)a;
    const LnvUiZChild_ *zb = (const LnvUiZChild_ *)b;
    if (za->z_key != zb->z_key) return (za->z_key < zb->z_key) ? -1 : 1;
    if (za->doc_order != zb->doc_order) return (za->doc_order < zb->doc_order) ? -1 : 1;
    return 0;
}

bool lnv_uidraw_value_to_paint_(const LnvValue *v, LnvPaint *out_paint)
{
    LnvValue b = *v;
    lnv_uival_wide_to_brush_(&b);
    if (b.type == LNV_VALUE_COLOR) b = lnv_value_brush(lnv_paint_solid(b.u.color));
    if (b.type != LNV_VALUE_BRUSH) b.u.brush = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u));
    *out_paint = b.u.brush;
    if ((out_paint->kind & ~LNV_PAINT_WIDE) == LNV_PAINT_SOLID) return out_paint->color.a != 0u;
    return out_paint->stop_count >= 2u && out_paint->stops != NULL;
}

static bool lnv_uidraw_radii_nonzero_(LnvCornerRadii r)
{
    return r.top_left > 0.0f || r.top_right > 0.0f || r.bottom_right > 0.0f || r.bottom_left > 0.0f;
}

void lnv_uidraw_push_clip_(LnvUi *ui, LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii)
{
    if (lnv_r2d_canvas_push_clip_or_box_(canvas, rect, radii) || ui->clip_logged) return;
    ui->clip_logged = true;
    lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                  "too many clips with round corners or in rotated nodes inside of each other: some clip to the box around them");
}

void lnv_uidraw_push_clip_rect_(LnvUi *ui, LnvCanvas *canvas, LnvRect rect)
{
    lnv_uidraw_push_clip_(ui, canvas, rect, lnv_corner_radii(0.0f));
}

void lnv_uidraw_bar_part_(LnvUi *ui, LnvCanvas *canvas, LnvRect track, float radius, bool right, float len, const LnvPaint *paint)
{
    const LnvCornerRadii round = lnv_corner_radii(radius);
    const bool begun = len < 2.0f * radius;   /* too short for both ends: it comes out of the end of the track */
    const float w = begun ? 2.0f * radius : len;
    if (begun) lnv_uidraw_push_clip_(ui, canvas, track, round);
    lnv_canvas_fill_rounded_rect(canvas, lnv_rect(right ? track.x + track.w - len : track.x + len - w, track.y, w, track.h), round, paint);
    if (begun) lnv_canvas_pop(canvas);
}

static bool lnv_uidraw_fades_(LnvInsets fade)
{
    return fade.left > 0.0f || fade.top > 0.0f || fade.right > 0.0f || fade.bottom > 0.0f;
}

void lnv_uidraw_push_view_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect rect)
{
    LnvInsets fade = lnv_uiscroll_edge_fade_(ui, n);
    if (lnv_uidraw_fades_(fade)) lnv_canvas_push_edge_fade(canvas, rect, fade);
    else lnv_uidraw_push_clip_rect_(ui, canvas, rect);
}

/* What the children are drawn in. False: the clip of the node will do, and nothing has been pushed. */
static bool lnv_uidraw_push_child_area_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, const LnvUiClassHooks_ *hooks, LnvRect box)
{
    LnvRect area = box;
    LnvInsets fade;
    bool clips;
    if (hooks == NULL) return false;
    clips = hooks->child_area != NULL && hooks->child_area(ui, n, &area);
    fade = lnv_uiscroll_edge_fade_(ui, n);
    if (lnv_uidraw_fades_(fade)) {
        /* From where the content is cut off, the inner side of the border: not from the padding, which it moves through. */
        LnvThickness b = lnv_uilay_border_(ui, n);
        lnv_canvas_push_edge_fade(canvas, lnv_rect_intersect(area, lnv_rect(box.x + b.left, box.y + b.top, fmaxf(0.0f, box.w - b.left - b.right),
                                                                            fmaxf(0.0f, box.h - b.top - b.bottom))), fade);
        return true;
    }
    if (clips) lnv_uidraw_push_clip_rect_(ui, canvas, area);
    return clips;
}

bool lnv_uidraw_node_xform_at_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect box, LnvMat3 *out_xf)
{
    const LnvUiPropEntry_ *pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TRANSFORM);
    LnvValue tv;
    *out_xf = lnv_mat3_translate(box.x, box.y);
    if (pt == NULL || (n->first_anim_slot == LNV_UI_ANIM_SLOT_NONE && n->own_prop_count == 0u && n->style_set == NULL)) {
        return false;
    }
    (void)lnv_uiprop_eval_(ui, n, pt, &tv);
    if (tv.type == LNV_VALUE_TRANSFORM &&
        !(tv.u.transform.m[0] == 1.0f && tv.u.transform.m[1] == 0.0f && tv.u.transform.m[3] == 0.0f &&
          tv.u.transform.m[4] == 1.0f && tv.u.transform.m[6] == 0.0f && tv.u.transform.m[7] == 0.0f)) {
        LnvVec2 orig = lnv_vec2(0.5f, 0.5f);
        const LnvUiPropEntry_ *porg = lnv_uireg_prop_by_id_(ui, LNV_PROP_TRANSFORM_ORIGIN);
        float ox, oy;
        if (porg != NULL) {
            LnvValue ogv;
            (void)lnv_uiprop_eval_(ui, n, porg, &ogv);
            if (ogv.type == LNV_VALUE_POINT) orig = ogv.u.vec2;
        }
        ox = orig.x * box.w;
        oy = orig.y * box.h;
        *out_xf = lnv_mat3_mul(lnv_mat3_translate(box.x + ox, box.y + oy),
                               lnv_mat3_mul(tv.u.transform, lnv_mat3_translate(-ox, -oy)));
        return true;
    }
    return false;
}

bool lnv_uidraw_node_xform_(const LnvUi *ui, const LnvUiNode_ *n, LnvMat3 *out_xf)
{
    return lnv_uidraw_node_xform_at_(ui, n, n->layout.bounds, out_xf);
}

void lnv_uidraw_node_rec_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n)
{
    uint32_t pushes = 0u, pushes_child = 0u;
    bool more, leaving;
    float opacity = 1.0f;
    LnvRect local_r;
    LnvCornerRadii radii = lnv_corner_radii(0.0f);
    bool has_override, is_exit_root, exit_stripped, plain, has_ground = false;
    uint8_t fx;
    const LnvUiClassEntry_ *cls;
    const LnvUiClassHooks_ *hooks;

    if (n == NULL) return;
    plain = ui->draw_plain.id == n->self_handle.id;
    if (plain) ui->draw_plain.id = 0u;      /* what is in it is drawn as always */
    is_exit_root = (ui->motion != NULL && ui->motion->draw_override_node.id == n->self_handle.id);
    if (!is_exit_root) {
        if (!n->layout.has_arranged) return;
        if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u && n->self_handle.id != ui->draw_active_root.id) return;
        if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return;
    }
    exit_stripped = (n->layout.motion_flags & (LNV_UI_MOT_EXITING | LNV_UI_MOT_EXIT_KEEP_STATE)) == LNV_UI_MOT_EXITING;

    has_override = (n->first_anim_slot != LNV_UI_ANIM_SLOT_NONE || n->own_prop_count > 0u || n->style_set != NULL);
    if (has_override && !plain) {
        const LnvUiPropEntry_ *po = lnv_uireg_prop_by_id_(ui, LNV_PROP_OPACITY);
        if (po != NULL) {
            LnvValue ov;
            (void)lnv_uiprop_eval_(ui, n, po, &ov);
            if (ov.type == LNV_VALUE_FLOAT) opacity = ov.u.f;
        }
    }
    if ((n->states & LNV_STATE_DRAGGED) != 0u && ui->drag != NULL && !plain) opacity *= ui->drag->source_opacity;
    {
        LnvRect draw_box = is_exit_root ? ui->motion->draw_override_box : n->layout.bounds;
        if (plain) draw_box = lnv_rect(0.0f, 0.0f, draw_box.w, draw_box.h);
        if (!is_exit_root && !plain && (n->layout.motion_flags & (LNV_UI_MOT_ACTIVE | LNV_UI_MOT_HIDDEN_BY_FLY)) != 0u &&
            ui->motion != NULL) {
            if (!ui->motion->hooks->draw_node(ui, canvas, n, &draw_box, &opacity, &pushes)) {
                while (pushes > 0u) {
                    lnv_canvas_pop(canvas);
                    pushes--;
                }
                return;
            }
        }
        if (opacity <= 0.0f) {
            while (pushes > 0u) {
                lnv_canvas_pop(canvas);
                pushes--;
            }
            return;
        }
        fx = n->layout_cache.flags;

        /* 1. Push position & optional node transform around transformOrigin. */
        if (!plain) {
            LnvMat3 xf;
            if (lnv_uidraw_node_xform_at_(ui, n, draw_box, &xf) || draw_box.x != 0.0f || draw_box.y != 0.0f) {
                lnv_canvas_push_transform(canvas, &xf);
                pushes++;
            }
        }

        /* Everything of the node is one picture then, and the layer has the opacity. */
        if ((fx & LNV_UI_HOT_FLAG_FILTER) != 0u && lnv_uifx_push_filter_(ui, canvas, n, opacity)) {
            pushes++;
        } else if (opacity < 1.0f) {
            lnv_canvas_push_opacity(canvas, opacity);
            pushes++;
        }

        local_r = lnv_rect(0.0f, 0.0f, draw_box.w, draw_box.h);
    }

    if (has_override) {
        const LnvUiPropEntry_ *pr = lnv_uireg_prop_by_id_(ui, LNV_PROP_CORNER_RADIUS);
        if (pr != NULL && lnv_uiprop_is_applicable_(ui, n, pr)) {
            LnvValue rv;
            (void)lnv_uiprop_eval_(ui, n, pr, &rv);
            if (rv.type == LNV_VALUE_CORNER_RADII) radii = rv.u.radii;
        }
    }

    /* Outside of the box, so before the node's own clip. */
    if ((fx & LNV_UI_HOT_FLAG_SHADOW) != 0u) lnv_uifx_draw_shadows_(ui, canvas, n, local_r, radii, false);

    /* 2. Clip to border box when `clip` is enabled or on a container that clips by itself. */
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    hooks = cls != NULL ? cls->hooks : NULL;
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u || (hooks != NULL && hooks->clips_children)) {
        lnv_uidraw_push_clip_(ui, canvas, local_r, radii);
        pushes++;
    }

    /* 3. Paint background & border decoration if present on this node. */
    /* This and `project` do without the state of the widget, so a derived class looks the same while it is leaving. */
    if (cls != NULL && cls->ground != NULL) has_ground = cls->ground(ui, canvas, n, local_r);
    else if ((fx & LNV_UI_HOT_FLAG_BACKDROP) != 0u) lnv_uifx_draw_backdrop_(ui, canvas, n, local_r, radii);
    if (has_override && local_r.w > 0.0f && local_r.h > 0.0f) {
        const LnvUiPropEntry_ *pbg = lnv_uireg_prop_by_id_(ui, LNV_PROP_BACKGROUND);
        if (pbg != NULL && !has_ground && lnv_uiprop_is_applicable_(ui, n, pbg)) {
            LnvValue bv;
            LnvPaint paint;
            if (ui->window_ground && (n->flags & LNV_UI_NODE_FLAG_ROOT) != 0u &&
                lnv_uiprop_eval_base_(ui, n, pbg, &bv) < LNV_SOURCE_LOCAL) {
                bv.type = LNV_VALUE_NONE;   /* only what the theme says; the window shows through */
            } else {
                (void)lnv_uiprop_eval_(ui, n, pbg, &bv);
            }
            if (lnv_uidraw_value_to_paint_(&bv, &paint)) {
                if (lnv_uidraw_radii_nonzero_(radii)) {
                    lnv_canvas_fill_rounded_rect(canvas, local_r, radii, &paint);
                } else {
                    lnv_canvas_fill_rect(canvas, local_r, &paint);
                }
            }
        }
        if ((fx & LNV_UI_HOT_FLAG_SHADOW) != 0u) lnv_uifx_draw_shadows_(ui, canvas, n, local_r, radii, true);
        {
            const LnvUiPropEntry_ *pbt = lnv_uireg_prop_by_id_(ui, LNV_PROP_BORDER_THICKNESS);
            const LnvUiPropEntry_ *pbc = lnv_uireg_prop_by_id_(ui, LNV_PROP_BORDER_BRUSH);
            if (pbt != NULL && pbc != NULL && lnv_uiprop_is_applicable_(ui, n, pbt)) {
                LnvValue btv, bcv;
                (void)lnv_uiprop_eval_(ui, n, pbt, &btv);
                if (btv.type == LNV_VALUE_THICKNESS) {
                    float bw = fmaxf(fmaxf(btv.u.thickness.left, btv.u.thickness.right),
                                     fmaxf(btv.u.thickness.top, btv.u.thickness.bottom));
                    if (bw > 0.0f) {
                        LnvPaint bp;
                        (void)lnv_uiprop_eval_(ui, n, pbc, &bcv);
                        if (lnv_uidraw_value_to_paint_(&bcv, &bp)) {
                            LnvStroke st;
                            memset(&st, 0, sizeof(st));
                            st.width = bw;
                            st.align = LNV_STROKE_INSIDE;
                            if (lnv_uidraw_radii_nonzero_(radii)) {
                                lnv_canvas_stroke_rounded_rect(canvas, local_r, radii, &st, &bp);
                            } else {
                                lnv_canvas_stroke_rect(canvas, local_r, &st, &bp);
                            }
                        }
                    }
                }
            }
        }
    }

    /* 4. Widget class custom draw callback + optional Canvas draw callback (read-only: ui->in_draw == true). */
    if (!exit_stripped && cls != NULL && (cls->resolved_cb.draw != NULL || ui->canvas_draws.count > 0u)) {
        lnv_canvas_push_guard(canvas, cls->name);   /* its mistakes end with it */
        if (cls->resolved_cb.draw != NULL) {
            LnvWidgetSelf self;
            lnv_ui_self_(ui, n, cls, LNV_UI_CB_(draw), &self);
            cls->resolved_cb.draw(&self, canvas, local_r);
        }
        if (ui->canvas_draws.count > 0u) lnv_wm_canvas_invoke_draw_(ui, n, canvas, local_r);
        lnv_canvas_pop_guard(canvas);
    }

    /* 5. Draw children in ascending (z_index, doc_order) with zero steady-state allocations, those that are leaving below them. */
    more = !exit_stripped && hooks != NULL && hooks->draw_more != NULL && lnv_ui_level_(ui, cls, LNV_UI_CB_(draw))->id < LNV_UI_CUSTOM_ID_FIRST;
    leaving = (n->layout.motion_flags & LNV_UI_MOT_HAS_EXITS) != 0u && ui->motion != NULL;
    if (n->child_count > 0u || more || leaving) {
        bool pushed_child_clip = lnv_uidraw_push_child_area_(ui, canvas, n, exit_stripped ? NULL : hooks, local_r);
        if (cls != NULL && cls->project != NULL && cls->project->push(ui, canvas, n)) pushes_child++;
        if (more) hooks->draw_more(ui, n, canvas, local_r, false);
        if (leaving) ui->motion->hooks->draw_exiting_children(ui, canvas, n);
        if ((n->flags & LNV_UI_NODE_FLAG_NONZERO_Z_CHILD) == 0u) {
            LnvNode ch = n->first_child;
            while (ch.id != 0u) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                if (cn == NULL) break;
                lnv_uidraw_node_rec_(ui, canvas, cn);
                ch = cn->next_sibling;
            }
        } else {
            LnvVec *zvec = &ui->ev_zorder_scratch;
            size_t mark = zvec->count;
            size_t next_cnt = 0u;
            if (!lnv_add_overflow_size(mark, (size_t)n->child_count, &next_cnt) &&
                lnv_vec_reserve(zvec, next_cnt) == LNV_OK) {
                uint32_t cnt = 0u, i;
                LnvNode ch = n->first_child;
                zvec->count = next_cnt;
                while (ch.id != 0u && cnt < n->child_count) {
                    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                    LnvUiZChild_ *item;
                    if (cn == NULL) break;
                    item = LNV_VEC_AT(zvec, LnvUiZChild_, mark + cnt);
                    item->node = ch;
                    item->z_key = lnv_ui_child_z_key_(cn);
                    item->doc_order = cnt;
                    cnt++;
                    ch = cn->next_sibling;
                }
                zvec->count = mark + cnt;
                if (cnt > 1u) {
                    qsort(LNV_VEC_AT(zvec, LnvUiZChild_, mark), cnt, sizeof(LnvUiZChild_), lnv_uidraw_zchild_asc_cmp_);
                }
                for (i = 0u; i < cnt; ++i) {
                    LnvNode c_h = LNV_VEC_AT(zvec, LnvUiZChild_, mark + i)->node;
                    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, c_h);
                    lnv_uidraw_node_rec_(ui, canvas, cn);
                }
                zvec->count = mark;
            } else {
                /* OOM fallback: zero-allocation scan in ascending (z_index, doc_order) (finding 19). */
                bool has_prev = false;
                int64_t prev_z = 0, cur_z = 0;
                uint32_t prev_doc = 0u, cur_doc = 0u;
                const LnvUiNode_ *cn;
                while ((cn = lnv_uiev_next_zchild_(ui, n, false, has_prev, prev_z, prev_doc, &cur_z, &cur_doc)) != NULL) {
                    has_prev = true;
                    prev_z = cur_z;
                    prev_doc = cur_doc;
                    lnv_uidraw_node_rec_(ui, canvas, cn);
                }
            }
        }
        if (ui->motion != NULL && ui->motion->has_top_rows) ui->motion->hooks->draw_top_children(ui, canvas, n);
        if (pushes_child != 0u) lnv_canvas_pop(canvas);
        if (pushed_child_clip) {
            lnv_canvas_pop(canvas);
        }
    }

    if (more) hooks->draw_more(ui, n, canvas, local_r, true);
    if (!exit_stripped && hooks != NULL && hooks->post_draw != NULL) hooks->post_draw(ui, n, canvas, local_r);
    if (!exit_stripped && hooks != NULL && hooks->scroll_bars != NULL) lnv_uisb_draw_(ui, n, canvas);

    while (pushes > 0u) {
        lnv_canvas_pop(canvas);
        pushes--;
    }
}

void lnv_ui_out_of_view_(LnvUi *ui, LnvViewportId viewport)
{
    if (ui != NULL && ui->render2d != NULL && !ui->in_draw && ui->prepared.count > 0u) ui->prepare->out_of_view(ui, viewport);
}

LnvResult lnv_ui_draw_viewport(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    const LnvUiNode_ *root;
    LnvNode root_h;
    float vp_w = 0.0f, vp_h = 0.0f, vp_scale = 1.0f;
    LnvUiViewport_ *slot = NULL;
    size_t i;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && canvas != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_draw_viewport");
    if (r != LNV_OK) return r;
    if (ui->render2d == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_draw_viewport: UI was created headless (render2d == NULL)");
    }
    if (ui->in_draw || ui->in_layout_depth > 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_draw_viewport: called re-entrantly or during layout");
    }

    if (viewport == LNV_VIEWPORT_MAIN) {
        root_h = ui->root;
        if (ui->has_frame) {
            vp_w = ui->frame.width;
            vp_h = ui->frame.height;
            vp_scale = ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f;
        }
    } else {
        slot = lnv_ui_viewport_find_(ui, viewport);
        if (slot == NULL) {
            return LNV_ERR_NOT_FOUND;
        }
        root_h = slot->root;
        vp_w = slot->metrics.width;
        vp_h = slot->metrics.height;
        vp_scale = slot->metrics.content_scale > 0.0f ? slot->metrics.content_scale : 1.0f;
    }

    ui->in_draw = true;
    ui->draw_active_viewport = viewport;
    ui->draw_active_root = root_h;
    ui->draw_active_scale = vp_scale;
    if (slot != NULL) slot->dirty &= ~(uint32_t)LNV_UI_DIRTY_RENDER;   /* before: what is asked for in here stays */
    if (ui->prepared.count > 0u) ui->prepare->before_draw(ui, viewport, root_h, vp_w, vp_h, vp_scale);

    root = lnv_ui_get_node_(ui, root_h);
    if (root != NULL) {
        if (viewport == LNV_VIEWPORT_MAIN && ui->ime_pan_y != 0.0f) {
            LnvMat3 xf = lnv_mat3_translate(0.0f, ui->ime_pan_y);
            lnv_canvas_push_transform(canvas, &xf);
            lnv_uidraw_node_rec_(ui, canvas, root);
            lnv_canvas_pop(canvas);
        } else {
            lnv_uidraw_node_rec_(ui, canvas, root);
        }
    }
    /* Draw exiting popups below open popups in this viewport (RFC-0046 §4.2). */
    if (ui->motion != NULL && ui->motion->has_vp_exits) {
        ui->motion->hooks->draw_viewport_exits(ui, viewport, canvas, vp_w, vp_h);
    }
    /* Draw overlay popups belonging to this viewport in open order (RFC-0011 §10, RFC-0023 §2.7.1). */
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, pe->content);
        if (pn == NULL) continue;
        if (pe->viewport != viewport) continue;
        if ((pe->flags & LNV_POPUP_SCRIM) != 0u && vp_w > 0.0f && vp_h > 0.0f) {
            const LnvTheme *th = lnv_uistyle_effective_theme_ext_(ui, pn);
            LnvColor8 scrim = lnv_color8(0u, 0u, 0u, 89u);
            LnvValue tv;
            LnvPaint sp;
            if (th != NULL && lnv_theme_token(th, "color.scrim", &tv) == LNV_OK) scrim = lnv_uival_color8_(&tv, scrim);
            if (scrim.a > 0u) {
                sp = lnv_paint_solid(scrim);
                lnv_canvas_fill_rect(canvas, lnv_rect(0.0f, 0.0f, vp_w, vp_h), &sp);
            }
        }
        lnv_uidraw_node_rec_(ui, canvas, pn);
    }
    if (ui->motion != NULL && ui->motion->has_flies) {
        ui->motion->hooks->draw_viewport_flies(ui, viewport, canvas);
    }
    if (ui->drag != NULL) ui->drag->hooks->draw(ui, viewport, canvas);
    if (ui->tab_switch != NULL) lnv_uitsw_draw_(ui, viewport, canvas);
    if (ui->motion != NULL && ui->motion->has_unanchored) ui->motion->hooks->on_viewport_drawn(ui, viewport);

    ui->in_draw = false;
    ui->draw_active_viewport = LNV_VIEWPORT_MAIN;
    ui->draw_active_root.id = 0u;
    ui->draw_active_scale = (ui->has_frame && ui->frame.content_scale > 0.0f) ? ui->frame.content_scale : 1.0f;
    return lnv_canvas_error(canvas);
}

LnvResult lnv_ui_draw(LnvUi *ui, LnvCanvas *canvas)
{
    return lnv_ui_draw_viewport(ui, LNV_VIEWPORT_MAIN, canvas);
}

/* ==== Custom Window Chrome Hit-Testing (RFC-0011 §15.2) ====================================== */

LnvWindowHit lnv_ui_window_hit_test(const LnvUi *ui, LnvVec2 point)
{
    LnvNode hit;
    LnvNode cur;
    const LnvUiPropEntry_ *pwc;
    const LnvUiPropEntry_ *pf;
    LnvValue v;
    size_t i;
    uint32_t guard = 0u;

    if (ui == NULL || !isfinite(point.x) || !isfinite(point.y)) return LNV_WINDOW_HIT_CLIENT;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return LNV_WINDOW_HIT_CLIENT;

    hit = lnv_ui_hit_test(ui, point);
    if (hit.id == 0u) return LNV_WINDOW_HIT_CLIENT;

    /* Hits inside any open overlay popup are always client hits (RFC-0011 §15.2). */
    for (i = 0u; i < ui->popups.count; ++i) {
        LnvNode ph = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content;
        if (lnv_uiev_is_ancestor_ext_(ui, ph, hit)) return LNV_WINDOW_HIT_CLIENT;
    }

    pwc = lnv_uireg_prop_by_id_(ui, LNV_PROP_WINDOW_CHROME);
    pf = lnv_uireg_prop_by_id_(ui, LNV_PROP_FOCUSABLE);

    /* Walk ancestors from deepest hit up to root (fast, zero-allocation):
     * 1. Non-none windowChrome returns its hit role immediately (even on a focusable Close button).
     * 2. Otherwise, any focusable node stops the walk and returns CLIENT (e.g. titlebar search input).
     * 3. Non-focusable chrome children (e.g. title Text) walk up to the enclosing caption Row. */
    cur = hit;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        if (cn == NULL) break;
        if (pwc != NULL) {
            (void)lnv_uiprop_eval_(ui, cn, pwc, &v);
            if (v.type == LNV_VALUE_ENUM && v.u.bits >= LNV_WINDOW_HIT_CAPTION && v.u.bits <= LNV_WINDOW_HIT_CLOSE) {
                return (LnvWindowHit)v.u.bits;
            }
        }
        if (pf != NULL) {
            (void)lnv_uiprop_eval_(ui, cn, pf, &v);
            if (v.type == LNV_VALUE_BOOL && v.u.b) {
                return LNV_WINDOW_HIT_CLIENT;
            }
        }
        cur = cn->parent;
    }
    return LNV_WINDOW_HIT_CLIENT;
}
