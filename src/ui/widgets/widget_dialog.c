/*
 * Lunivect UI - Phase 3 Dialog widget (T3-UI-04, RFC-0014 §6).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <string.h>

#define LNV_WDLG_HEADER_H     36.0f
#define LNV_WDLG_HEADER_GAP   10.0f
#define LNV_WDLG_CLOSE_BTN_SZ 24.0f
#define LNV_WDLG_MIN_WIDTH    240.0f

typedef struct LnvUiDialogState_ {
    LnvUiTextCache_ title_tc;
    LnvRect close_btn_rect; /* local coords inside Dialog bounds; w==0 if hidden */
    bool close_hovered;
    bool close_pressed;
    bool has_pending_result;
    int32_t pending_result;
} LnvUiDialogState_;

/* ==== Helpers ================================================================================ */

static bool lnv_wdlg_is_dialog_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls;
    if (n == NULL) return false;
    cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_DIALOG);
    return cls != NULL && lnv_uireg_class_is_a_(ui, n->class_slot, cls->slot);
}

static bool lnv_wdlg_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    LnvValue v;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return def_v;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_BOOL ? v.u.b : def_v;
}

static const char *lnv_wdlg_title_(const LnvUi *ui, const LnvUiNode_ *n, size_t *out_len)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_TITLE);
    LnvValue v;
    if (out_len != NULL) *out_len = 0u;
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return "";
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
        if (out_len != NULL) *out_len = v.u.str.len;
        return v.u.str.ptr;
    }
    return "";
}

static bool lnv_wdlg_has_header_(const LnvUi *ui, const LnvUiNode_ *n)
{
    size_t tlen = 0u;
    (void)lnv_wdlg_title_(ui, n, &tlen);
    return tlen > 0u || lnv_wdlg_bool_prop_(ui, n, LNV_PROP_SHOW_CLOSE_BUTTON, true);
}

static bool lnv_wdlg_pt_in_rect_(LnvVec2 pt, LnvRect r)
{
    return r.w > 0.0f && r.h > 0.0f && pt.x >= r.x && pt.y >= r.y && pt.x < r.x + r.w && pt.y < r.y + r.h;
}

static LnvNode lnv_wdlg_find_first_focusable_desc_(const LnvUi *ui, LnvNode cur)
{
    LnvNode none;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
    LnvNode ch;
    none.id = 0u;
    if (n == NULL) return none;
    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        const LnvUiPropEntry_ *pf;
        LnvValue v;
        if (cn == NULL) break;
        if (cn->layout_cache.visibility == 0u && (cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u &&
            lnv_wdlg_bool_prop_(ui, cn, LNV_PROP_ENABLED, true) && (cn->states & LNV_STATE_DISABLED) == 0u) {
            pf = lnv_uireg_prop_by_id_(ui, LNV_PROP_FOCUSABLE);
            if (pf != NULL) {
                (void)lnv_uiprop_eval_(ui, cn, pf, &v);
                if (v.type == LNV_VALUE_BOOL && v.u.b) return ch;
            }
            {
                LnvNode sub = lnv_wdlg_find_first_focusable_desc_(ui, ch);
                if (sub.id != 0u) return sub;
            }
        }
        ch = cn->next_sibling;
    }
    return none;
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wdlg_init_(const LnvWidgetSelf *self)
{
    LnvUiDialogState_ *st = (LnvUiDialogState_ *)self->state;
    memset(st, 0, sizeof(*st));
    return LNV_OK;
}

static void lnv_wdlg_fini_(const LnvWidgetSelf *self)
{
    LnvUiDialogState_ *st = (LnvUiDialogState_ *)self->state;
    lnv_w_text_cache_fini_(self->ui, &st->title_tc);
}

static LnvMeasureResult lnv_wdlg_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiDialogState_ *st = (LnvUiDialogState_ *)self->state;
    LnvMeasureResult res;
    bool has_hdr, show_close;
    size_t tlen = 0u;
    const char *title;
    float hdr_w = 0.0f, hdr_h = 0.0f;
    float body_w = 0.0f, body_h = 0.0f;
    float avail_w, avail_h;

    res.size = lnv_vec2(0.0f, 0.0f);
    res.baseline = 0.0f;
    if (n == NULL) return res;

    title = lnv_wdlg_title_(ui, n, &tlen);
    show_close = lnv_wdlg_bool_prop_(ui, n, LNV_PROP_SHOW_CLOSE_BUTTON, true);
    has_hdr = (tlen > 0u || show_close);

    avail_w = isfinite(constraints.max_width) ? fmaxf(0.0f, constraints.max_width) : INFINITY;
    avail_h = isfinite(constraints.max_height) ? fmaxf(0.0f, constraints.max_height) : INFINITY;

    if (has_hdr) {
        if (tlen > 0u) {
            LnvUiTextParams_ tp;
            LnvMeasureResult tm;
            memset(&tp, 0, sizeof(tp));
            tp.text = title;
            tp.text_len = tlen;
            tp.max_width = isfinite(avail_w) ? fmaxf(0.0f, avail_w - (show_close ? LNV_WDLG_CLOSE_BTN_SZ + 12.0f : 0.0f)) : INFINITY;
            tp.max_lines = 1u;
            tp.overflow = 1u;
            tm = lnv_w_text_cache_measure_(ui, n, &st->title_tc, &tp);
            hdr_w = tm.size.x;
        }
        if (show_close) hdr_w += LNV_WDLG_CLOSE_BTN_SZ + 12.0f;
        hdr_h = LNV_WDLG_HEADER_H;
    }

    if (n->first_child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, n->first_child);
        if (cn != NULL && cn->layout_cache.visibility == 0u) {
            LnvConstraints cc;
            LnvMeasureResult cm;
            float top_used = has_hdr ? (hdr_h + LNV_WDLG_HEADER_GAP) : 0.0f;
            cc.min_width = 0.0f;
            cc.min_height = 0.0f;
            cc.max_width = avail_w;
            cc.max_height = isfinite(avail_h) ? fmaxf(0.0f, avail_h - top_used) : INFINITY;
            cm = lnv_widget_measure_child(self, n->first_child, cc);
            body_w = cm.size.x;
            body_h = cm.size.y;
        }
    }

    {
        float cw = fmaxf(fmaxf(hdr_w, body_w), LNV_WDLG_MIN_WIDTH);
        float ch = (has_hdr ? hdr_h : 0.0f) + ((has_hdr && body_h > 0.0f) ? LNV_WDLG_HEADER_GAP : 0.0f) + body_h;
        res.size.x = fminf(fmaxf(cw, constraints.min_width), constraints.max_width);
        res.size.y = fminf(fmaxf(ch, constraints.min_height), constraints.max_height);
    }
    return res;
}

static void lnv_wdlg_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiDialogState_ *st = (LnvUiDialogState_ *)self->state;
    LnvRect cr = content_rect;
    bool has_hdr, show_close, is_rtl;
    float body_y;

    if (n == NULL) return;
    has_hdr = lnv_wdlg_has_header_(ui, n);
    show_close = lnv_wdlg_bool_prop_(ui, n, LNV_PROP_SHOW_CLOSE_BUTTON, true);
    is_rtl = (n->layout_cache.direction == 2u);

    if (has_hdr && show_close) {
        float bx = is_rtl ? cr.x : (cr.x + cr.w - LNV_WDLG_CLOSE_BTN_SZ);
        float by = cr.y + (LNV_WDLG_HEADER_H - LNV_WDLG_CLOSE_BTN_SZ) * 0.5f;
        st->close_btn_rect = lnv_rect(bx, by, LNV_WDLG_CLOSE_BTN_SZ, LNV_WDLG_CLOSE_BTN_SZ);
    } else {
        st->close_btn_rect = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    }

    body_y = has_hdr ? (cr.y + LNV_WDLG_HEADER_H + LNV_WDLG_HEADER_GAP) : cr.y;
    if (n->first_child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, n->first_child);
        if (cn != NULL && cn->layout_cache.visibility == 0u) {
            float bh = fmaxf(0.0f, (cr.y + cr.h) - body_y);
            lnv_widget_arrange_child(self, n->first_child, lnv_rect(cr.x, body_y, cr.w, bh));
        }
    }
}

static void lnv_wdlg_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiDialogState_ *st = (LnvUiDialogState_ *)self->state;
    LnvRect cr;
    bool has_hdr, show_close, is_rtl;
    size_t tlen = 0u;
    const char *title;

    if (n == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    title = lnv_wdlg_title_(ui, n, &tlen);
    show_close = lnv_wdlg_bool_prop_(ui, n, LNV_PROP_SHOW_CLOSE_BUTTON, true);
    has_hdr = (tlen > 0u || show_close);
    is_rtl = (n->layout_cache.direction == 2u);

    if (has_hdr) {
        LnvColor8 fg = lnv_w_effective_fg_(ui, n);
        LnvColor8 sep = lnv_w_theme_color_(ui, n, "color.border", lnv_color8(203u, 210u, 220u, 255u));
        float sep_y = floorf(cr.y + LNV_WDLG_HEADER_H - 1.0f);

        if (tlen > 0u) {
            LnvUiTextParams_ tp;
            memset(&tp, 0, sizeof(tp));
            tp.text = title;
            tp.text_len = tlen;
            tp.max_width = fmaxf(0.0f, cr.w - (show_close ? LNV_WDLG_CLOSE_BTN_SZ + 12.0f : 0.0f));
            tp.max_lines = 1u;
            tp.overflow = 1u;
            tp.align = 3u; /* left: `tx` puts it at the right */
            (void)lnv_w_text_cache_measure_(ui, n, &st->title_tc, &tp);
            if (st->title_tc.valid) {
                float tx = is_rtl ? (cr.x + cr.w - st->title_tc.measured_w) : cr.x;
                float ty = cr.y + (LNV_WDLG_HEADER_H - st->title_tc.measured_h) * 0.5f;
                lnv_w_text_cache_draw_(ui, canvas, &st->title_tc, lnv_vec2(tx, ty), cr, true, fg);
            }
        }

        if (show_close && st->close_btn_rect.w > 0.0f) {
            LnvRect br = lnv_rect(bounds.x + st->close_btn_rect.x, bounds.y + st->close_btn_rect.y,
                                  st->close_btn_rect.w, st->close_btn_rect.h);
            LnvRect icon_r = lnv_rect(br.x + 5.0f, br.y + 5.0f, br.w - 10.0f, br.h - 10.0f);
            LnvColor8 icon_fg = fg;
            if (st->close_pressed) {
                LnvColor8 bg = lnv_w_theme_color_(ui, n, "color.surfacePressed", lnv_color8(216u, 222u, 232u, 255u));
                LnvPaint bp = lnv_paint_solid(bg);
                lnv_canvas_fill_rounded_rect(canvas, br, lnv_corner_radii(4.0f), &bp);
                icon_fg = lnv_w_on_fill_(ui, n, fg, bg);
            } else if (st->close_hovered) {
                LnvColor8 bg = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(230u, 234u, 240u, 255u));
                LnvPaint bp = lnv_paint_solid(bg);
                lnv_canvas_fill_rounded_rect(canvas, br, lnv_corner_radii(4.0f), &bp);
                icon_fg = lnv_w_on_fill_(ui, n, fg, bg);
            }
            lnv_ui_icon_draw_(ui, canvas, "close", icon_r, icon_fg);
        }

        {
            LnvPaint sp = lnv_paint_solid(sep);
            lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(cr.x, sep_y, cr.w, 1.0f,
                                                           lnv_ui_effective_content_scale_(ui, n->self_handle)), &sp);
        }
    }

    if ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u) {
        lnv_w_draw_focus_ring_(ui, n, canvas, bounds, lnv_w_node_radii_(ui, n));
    }
}

static bool lnv_wdlg_on_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUi *ui = self->ui;
    LnvUiDialogState_ *st = (LnvUiDialogState_ *)self->state;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);

    if (event->type == LNV_UI_EVENT_POPUP_CLOSED && event->args != NULL) {
        const LnvPopupClosedEventArgs *pa = (const LnvPopupClosedEventArgs *)event->args;
        LnvDialogCloseEventArgs ca;
        ca.result = st->has_pending_result ? st->pending_result : LNV_DIALOG_RESULT_CANCEL;
        ca.reason = pa->reason;
        st->has_pending_result = false;
        st->pending_result = LNV_DIALOG_RESULT_NONE;
        st->close_hovered = false;
        st->close_pressed = false;
        (void)lnv_uiev_dispatch_ext_(ui, self->node, LNV_UI_EVENT_CLOSE, LNV_ROUTING_DIRECT, &ca);
        return true;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && n != NULL) {
        bool hov = lnv_wdlg_pt_in_rect_(event->position, st->close_btn_rect);
        if (hov != st->close_hovered) {
            st->close_hovered = hov;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE && n != NULL) {
        if (st->close_hovered || st->close_pressed) {
            st->close_hovered = false;
            st->close_pressed = false;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL && n != NULL) {
        if (event->input->u.pointer.button == LNV_BUTTON_LEFT &&
            lnv_wdlg_pt_in_rect_(event->position, st->close_btn_rect)) {
            st->close_pressed = true;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_UP && event->input != NULL && n != NULL) {
        if (event->input->u.pointer.button == LNV_BUTTON_LEFT && st->close_pressed) {
            bool hit = lnv_wdlg_pt_in_rect_(event->position, st->close_btn_rect);
            st->close_pressed = false;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
            if (hit) {
                lnv_dialog_close(ui, self->node, LNV_DIALOG_RESULT_CANCEL);
            }
            return true;
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && n != NULL) {
        if (event->input->u.key.key == LNV_KEY_ESCAPE && !lnv_wdlg_bool_prop_(ui, n, LNV_PROP_MODAL, true) &&
            lnv_wdlg_bool_prop_(ui, n, LNV_PROP_DISMISSIBLE, true) && lnv_uipop_is_open_(ui, self->node)) {
            st->has_pending_result = true;
            st->pending_result = LNV_DIALOG_RESULT_CANCEL;
            lnv_uipop_close_with_reason_(ui, self->node, LNV_POPUP_CLOSE_ESCAPE);
            return true;
        }
        return false;
    }

    return false;
}

static LnvResult lnv_wdlg_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (lnv_wdlg_bool_prop_(self->ui, n, LNV_PROP_MODAL, true)) {
        io_info->flags |= LNV_SEM_FLAG_IS_MODAL;
    }
    return LNV_OK;
}

static const LnvUiCallbacksSem_ lnv_cb_dialog_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wdlg_init_,
    lnv_wdlg_fini_,
    lnv_wdlg_measure_,
    lnv_wdlg_arrange_,
    lnv_wdlg_draw_,
    lnv_wdlg_on_event_,
    NULL,
    NULL,
    NULL,
    NULL,
    lnv_wdlg_sem_info_,
    NULL,
    NULL,
    NULL
};

LnvResult lnv_ui_register_widget_dialog(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_dialog_, &lnv_cb_dialog_, sizeof(LnvUiDialogState_),
                                                    LNV_ALIGNOF(LnvUiDialogState_));
    if (r == LNV_OK) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_DIALOG, &lnv_hooks_leave_);
        lnv_uireg_set_touch_part_(ui, LNV_WIDGET_DIALOG, lnv_uitouch_no_part_);
    }
    return r;
}

/* ==== Public Dialog C API (RFC-0014 §6.2) ==================================================== */

LnvResult lnv_dialog_open(LnvUi *ui, LnvNode dialog, LnvNode anchor)
{
    LnvUiNode_ *dn;
    LnvUiDialogState_ *st;
    LnvPopupDesc pd;
    LnvResult r;
    bool is_modal, is_dismissible;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_dialog_open");
    if (r != LNV_OK) return r;
    dn = lnv_ui_get_node_(ui, dialog);
    if (dn == NULL) return LNV_ERR_STALE_HANDLE;
    if (!lnv_wdlg_is_dialog_(ui, dn)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_dialog_open: node is not a Dialog");
    }
    if (dn->parent.id != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_dialog_open: Dialog must be detached");
    }
    if (lnv_uipop_is_open_(ui, dialog)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_dialog_open: Dialog is already open");
    }

    is_modal = lnv_wdlg_bool_prop_(ui, dn, LNV_PROP_MODAL, true);
    is_dismissible = lnv_wdlg_bool_prop_(ui, dn, LNV_PROP_DISMISSIBLE, true);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.content = dialog;
    pd.anchor = anchor;
    pd.placement = LNV_POPUP_CENTER;
    pd.offset = lnv_vec2(0.0f, 0.0f);
    /* RFC-0014 §6.3: LIGHT_DISMISS only applies to modal dialogs; non-modal dialogs keep main-window
     * clicks alive and close on Escape only while focus is inside the dialog (handled in lnv_wdlg_on_event_). */
    pd.flags = is_modal ? (LNV_POPUP_MODAL | LNV_POPUP_SCRIM | (is_dismissible ? LNV_POPUP_LIGHT_DISMISS : 0u)) : 0u;

    st = (LnvUiDialogState_ *)lnv_ui_builtin_state_(ui, dn, LNV_WIDGET_DIALOG);
    if (st != NULL) {
        st->has_pending_result = false;
        st->pending_result = LNV_DIALOG_RESULT_NONE;
        st->close_hovered = false;
        st->close_pressed = false;
    }

    /* Center strictly in viewport while inheriting theme/font/RTL from `anchor` (RFC-0014 §6.2). */
    r = lnv_uipop_open_custom_(ui, &pd, false, lnv_vec2(0.0f, 0.0f), true);
    if (r != LNV_OK) return r;

    /* Move focus to the first focusable descendant, or the dialog itself if none (RFC-0014 §6.2).
     * Note: modal popups already moved focus to the first focusable descendant in lnv_uipop_open_custom_. */
    if (!lnv_uiev_is_ancestor_ext_(ui, dialog, ui->focused_node)) {
        LnvNode first_f = lnv_wdlg_find_first_focusable_desc_(ui, dialog);
        if (first_f.id != 0u) {
            (void)lnv_node_focus(ui, first_f, LNV_FOCUS_PROGRAM);
        } else {
            (void)lnv_node_focus(ui, dialog, LNV_FOCUS_PROGRAM);
        }
    }
    return LNV_OK;
}

void lnv_dialog_close(LnvUi *ui, LnvNode dialog, int32_t result)
{
    LnvUiNode_ *dn;
    LnvUiDialogState_ *st;
    if (ui == NULL || dialog.id == 0u) return;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return;
    if (lnv_ui_is_read_only_(ui)) return;
    if (!lnv_uipop_is_open_(ui, dialog)) return;
    dn = lnv_ui_get_node_(ui, dialog);
    if (dn == NULL || !lnv_wdlg_is_dialog_(ui, dn)) return;
    st = (LnvUiDialogState_ *)lnv_ui_builtin_state_(ui, dn, LNV_WIDGET_DIALOG);
    if (st != NULL) {
        st->has_pending_result = true;
        st->pending_result = result;
    }
    lnv_ui_close_popup(ui, dialog);
}

bool lnv_dialog_is_open(const LnvUi *ui, LnvNode dialog)
{
    const LnvUiNode_ *dn;
    if (ui == NULL || dialog.id == 0u || lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    dn = lnv_ui_get_node_(ui, dialog);
    if (dn == NULL || !lnv_wdlg_is_dialog_(ui, dn)) return false;
    return lnv_uipop_is_open_(ui, dialog);
}
