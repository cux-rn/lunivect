/*
 * Lunivect UI - Shared text selection, copy, highlight drawing, and text-semantics helpers
 * used by RichText and selectable Text (T5-REF-12, RFC-0045 §5).
 * SPDX-License-Identifier: MIT
 */
#include "text_select.h"

#include <string.h>

static bool lnv_ts_is_primary_mod_(LnvKeyMods mods)
{
#if defined(__APPLE__)
    return (mods & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
#else
    return (mods & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u;
#endif
}

bool lnv_text_sel_is_cp_boundary_(const char *buf, size_t len, uint32_t off)
{
    if (off > len) return false;
    if (off == 0u || off == len) return true;
    return (((uint8_t)buf[off]) & 0xC0u) != 0x80u;
}

void lnv_text_sel_sync_focusability_(LnvUi *ui, LnvNode node, LnvUiTextSelQueryFn_ query)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    const LnvUiNode_ *n;
    bool want_focus;
    int32_t cur_tab = 0;
    const LnvUiPropEntry_ *pt;

    if (ui == NULL || query == NULL || !query(ui, node, false, &sel, &v) || sel == NULL) return;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return;
    want_focus = v.has_links || (v.selectable && v.text_len > 0u);

    pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TAB_INDEX);
    if (pt != NULL && lnv_uiprop_is_applicable_(ui, n, pt)) {
        LnvValue tv;
        (void)lnv_uiprop_eval_(ui, n, pt, &tv);
        if (tv.type == LNV_VALUE_INT32) cur_tab = tv.u.i;
    }

    sel->internal_prop_write = true;
    (void)lnv_node_set_bool(ui, node, LNV_PROP_FOCUSABLE, want_focus);
    if (query(ui, node, false, &sel, &v) && sel != NULL) {
        if (v.has_links || !want_focus) {
            if (sel->forced_neg_tab_index) {
                sel->forced_neg_tab_index = false;
                (void)lnv_node_set_int(ui, node, LNV_PROP_TAB_INDEX, 0);
            }
        } else if (cur_tab >= 0) {
            sel->forced_neg_tab_index = true;
            (void)lnv_node_set_int(ui, node, LNV_PROP_TAB_INDEX, -1);
        }
        if (query(ui, node, false, &sel, &v) && sel != NULL) {
            sel->internal_prop_write = false;
        }
    }
}

static void lnv_ts_apply_line_shift_(const LnvTextLayout *layout, const LnvUiTextCache_ *shift_tc, float box_w,
                                     LnvRect *rects, uint32_t count)
{
    uint32_t i, li;
    if (shift_tc == NULL || layout == NULL || rects == NULL || count == 0u) return;
    for (i = 0u; i < count; ++i) {
        float cy = rects[i].y + rects[i].h * 0.5f;
        LnvTextLine ln;
        for (li = 0u; lnv_text_layout_line(layout, li, &ln); ++li) {
            float top = ln.baseline - ln.ascent - ln.gap * 0.5f;
            float bot = ln.baseline + ln.descent + ln.gap * 0.5f;
            if (cy >= top - 0.5f && cy <= bot + 0.5f) {
                rects[i].x += lnv_w_text_line_shift_(shift_tc, li, box_w);
                break;
            }
        }
    }
}

LnvRect *lnv_text_sel_query_rects_(const LnvAllocator *alloc, const LnvTextLayout *layout,
                                   const LnvUiTextCache_ *shift_tc, float box_w, uint32_t s0, uint32_t s1,
                                   LnvRect *stack_buf, uint32_t stack_cap, uint32_t *out_count, bool *out_heap)
{
    uint32_t rc = lnv_text_layout_selection_rects(layout, s0, s1, stack_buf, stack_cap);
    *out_heap = false;
    if (rc > stack_cap) {
        size_t bytes = 0u;
        if (!lnv_mul_overflow_size((size_t)rc, sizeof(LnvRect), &bytes)) {
            LnvRect *hb = (LnvRect *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvRect));
            if (hb != NULL) {
                uint32_t rc2 = lnv_text_layout_selection_rects(layout, s0, s1, hb, rc);
                *out_count = (rc2 <= rc) ? rc2 : rc;
                *out_heap = true;
                lnv_ts_apply_line_shift_(layout, shift_tc, box_w, hb, *out_count);
                return hb;
            }
        }
        *out_count = stack_cap;
        lnv_ts_apply_line_shift_(layout, shift_tc, box_w, stack_buf, *out_count);
        return stack_buf;
    }
    *out_count = rc;
    lnv_ts_apply_line_shift_(layout, shift_tc, box_w, stack_buf, *out_count);
    return stack_buf;
}

uint32_t lnv_text_sel_pos_at_point_(const LnvUiTextSelView_ *v, LnvVec2 pt)
{
    LnvTextPosition pos;
    float rel_x, rel_y;
    if (v == NULL || v->layout == NULL) return 0u;
    rel_x = pt.x - v->content_rect.x;
    rel_y = pt.y - v->content_rect.y;
    if (v->line_shift_cache != NULL) {
        LnvTextLine ln;
        uint32_t li, hit_li = 0u;
        bool have = false;
        for (li = 0u; lnv_text_layout_line(v->layout, li, &ln); ++li) {
            float bot = ln.baseline + ln.descent + ln.gap * 0.5f;
            hit_li = li;
            have = true;
            if (rel_y <= bot) break;
        }
        if (have) rel_x -= lnv_w_text_line_shift_(v->line_shift_cache, hit_li, v->content_rect.w);
    }
    memset(&pos, 0, sizeof(pos));
    if (lnv_text_layout_hit_test(v->layout, lnv_vec2(rel_x, rel_y), &pos)) {
        if (pos.offset <= v->text_len) return (uint32_t)pos.offset;
    }
    return (uint32_t)v->text_len;
}

void lnv_text_sel_set_(LnvUi *ui, LnvNode node, LnvUiTextSel_ *sel, uint32_t anchor, uint32_t caret)
{
    if (sel == NULL || (anchor == sel->anchor && caret == sel->caret)) return;
    sel->anchor = anchor;
    sel->caret = caret;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SELECTION_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    if (lnv_ui_get_node_(ui, node) != NULL) {
        lnv_uisem_notify_text_sel_(ui, node);
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    }
}

void lnv_text_sel_draw_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, const LnvUiTextSel_ *sel,
                        const LnvUiTextSelView_ *v)
{
    uint32_t s0, s1, sc = 0u, i;
    LnvRect sbuf[32];
    LnvRect *srects;
    bool is_heap = false;
    LnvColor8 sel_col;
    LnvPaint sp;

    if (ui == NULL || n == NULL || canvas == NULL || sel == NULL || v == NULL || v->layout == NULL) return;
    if (sel->anchor == sel->caret) return;

    s0 = sel->anchor < sel->caret ? sel->anchor : sel->caret;
    s1 = sel->anchor > sel->caret ? sel->anchor : sel->caret;
    srects = lnv_text_sel_query_rects_(ui->alloc, v->layout, v->line_shift_cache, v->content_rect.w, s0, s1, sbuf, 32u,
                                       &sc, &is_heap);
    sel_col = lnv_w_color_with_alpha_(
        lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu)), 0.25f);
    sp = lnv_paint_solid(sel_col);
    for (i = 0u; i < sc; ++i) {
        LnvRect r = lnv_rect(srects[i].x + v->content_rect.x, srects[i].y + v->content_rect.y, srects[i].w, srects[i].h);
        lnv_canvas_fill_rect(canvas, r, &sp);
    }
    if (is_heap) lnv_free(ui->alloc, srects, (size_t)sc * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
}

LnvResult lnv_text_sel_copy_(const LnvUi *ui, const LnvUiTextSel_ *sel, const char *text, size_t text_len)
{
    uint32_t s0, s1;
    size_t clen;
    char *cbuf;
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (sel == NULL || sel->anchor == sel->caret) return LNV_OK;
    if (!ui->has_host || ui->host.set_clipboard_text == NULL) return LNV_ERR_UNSUPPORTED;
    s0 = sel->anchor < sel->caret ? sel->anchor : sel->caret;
    s1 = sel->anchor > sel->caret ? sel->anchor : sel->caret;
    if (s1 > text_len) s1 = (uint32_t)text_len;
    if (s0 >= s1 || text == NULL) return LNV_OK;
    clen = (size_t)(s1 - s0);
    cbuf = (char *)lnv_alloc(ui->alloc, clen + 1u, 1u);
    if (cbuf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(cbuf, text + s0, clen);
    cbuf[clen] = '\0';
    r = ui->host.set_clipboard_text(ui->host.user, cbuf);
    lnv_free(ui->alloc, cbuf, clen + 1u, 1u);
    return r;
}

bool lnv_text_sel_event_(LnvUi *ui, LnvNode node, LnvUiTextSelQueryFn_ query, const LnvUiEvent *event)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    if (ui == NULL || query == NULL || event == NULL) return false;
    if (!query(ui, node, false, &sel, &v) || sel == NULL) return false;
    if (v.disabled && event->type != LNV_UI_EVENT_POINTER_CANCEL) return false;

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        if (!v.selectable) return false;
        {
            LnvVec2 pos = event->position;
            uint64_t ptr_id = event->input->u.pointer.pointer_id;
            uint32_t off;
            (void)lnv_node_focus(ui, node, LNV_FOCUS_POINTER);
            if (!query(ui, node, false, &sel, &v) || sel == NULL || v.disabled || !v.selectable) {
                return true;
            }
            off = lnv_text_sel_pos_at_point_(&v, pos);
            sel->dragging = true;
            sel->drag_pointer_id = ptr_id;
            (void)lnv_node_capture_pointer(ui, node, sel->drag_pointer_id);
            lnv_text_sel_set_(ui, node, sel, off, off);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_LONG_PRESS && sel->dragging) {
        lnv_uitouch_keep_(ui, sel->drag_pointer_id); /* a finger selects from here on, it does not scroll */
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && sel->dragging && event->input != NULL &&
        event->input->u.pointer.pointer_id == sel->drag_pointer_id) {
        uint32_t off = lnv_text_sel_pos_at_point_(&v, event->position);
        lnv_text_sel_set_(ui, node, sel, sel->anchor, off);
        return true;
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) &&
        sel->dragging && (event->input == NULL || event->input->u.pointer.pointer_id == sel->drag_pointer_id)) {
        sel->dragging = false;
        (void)lnv_ui_release_pointer(ui, sel->drag_pointer_id);
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && v.selectable) {
        LnvKey k = event->input->u.key.key;
        LnvKeyMods mods = event->input->u.key.mods;
        if (lnv_ts_is_primary_mod_(mods)) {
            if (k == (LnvKey)'a' || k == (LnvKey)'A') {
                lnv_text_sel_set_(ui, node, sel, 0u, (uint32_t)v.text_len);
                return true;
            }
            if ((k == (LnvKey)'c' || k == (LnvKey)'C') && sel->anchor != sel->caret) {
                (void)lnv_text_sel_copy_(ui, sel, v.text, v.text_len);
                return true;
            }
        }
        if ((mods & LNV_MOD_SHIFT) != 0u) {
            if (k == LNV_KEY_LEFT) {
                uint32_t nxt = (uint32_t)lnv_text_prev_grapheme(v.text, v.text_len, sel->caret);
                lnv_text_sel_set_(ui, node, sel, sel->anchor, nxt);
                return true;
            }
            if (k == LNV_KEY_RIGHT) {
                uint32_t nxt = (uint32_t)lnv_text_next_grapheme(v.text, v.text_len, sel->caret);
                lnv_text_sel_set_(ui, node, sel, sel->anchor, nxt);
                return true;
            }
        }
    }
    return false;
}

void lnv_text_sel_sem_info_(const LnvUiTextSel_ *sel, const LnvUiTextSelView_ *v, LnvSemanticInfo *io_info)
{
    if (io_info == NULL || v == NULL) return;
    if (v->selectable && sel != NULL) {
        uint32_t s0 = sel->anchor < sel->caret ? sel->anchor : sel->caret;
        uint32_t s1 = sel->anchor > sel->caret ? sel->anchor : sel->caret;
        if (s0 > v->text_len) s0 = (uint32_t)v->text_len;
        if (s1 > v->text_len) s1 = (uint32_t)v->text_len;
        io_info->text_sel_start = s0;
        io_info->text_sel_end = s1;
        io_info->has_text_selection = true;
    } else {
        io_info->text_sel_start = 0u;
        io_info->text_sel_end = 0u;
        io_info->has_text_selection = false;
    }
}

LnvResult lnv_text_sel_sem_unit_range_(const LnvUiTextSelView_ *v, uint32_t unit, uint32_t byte_offset,
                                       uint32_t *out_start_byte, uint32_t *out_end_byte)
{
    uint32_t total_len;
    if (v == NULL || out_start_byte == NULL || out_end_byte == NULL || unit > 1u ||
        !lnv_text_sel_is_cp_boundary_(v->text, v->text_len, byte_offset)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    total_len = (uint32_t)v->text_len;
    if (total_len == 0u) {
        *out_start_byte = 0u;
        *out_end_byte = 0u;
        return LNV_OK;
    }
    if (unit == 0u && v->layout != NULL) {
        LnvTextMetrics tm;
        uint32_t li;
        lnv_text_layout_metrics(v->layout, &tm);
        for (li = 0u; li < tm.line_count; ++li) {
            LnvTextLine tl;
            if (lnv_text_layout_line(v->layout, li, &tl)) {
                if ((size_t)byte_offset >= tl.start &&
                    ((size_t)byte_offset < tl.end || li + 1u == tm.line_count)) {
                    *out_start_byte = (uint32_t)tl.start;
                    *out_end_byte = (uint32_t)tl.end;
                    return LNV_OK;
                }
            }
        }
    }
    {
        uint32_t pos = (byte_offset == total_len) ? (total_len - 1u) : byte_offset;
        uint32_t s = pos;
        uint32_t e = pos;
        while (s > 0u && v->text[s - 1u] != '\n') --s;
        while (e < total_len && v->text[e] != '\n') ++e;
        if (e < total_len && v->text[e] == '\n') ++e;
        *out_start_byte = s;
        *out_end_byte = e;
    }
    return LNV_OK;
}

LnvResult lnv_text_sel_sem_rects_(const LnvUi *ui, const LnvUiTextSelView_ *v, uint32_t start_byte, uint32_t end_byte,
                                  LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total)
{
    uint32_t rc, i;
    LnvRect sbuf[32];
    LnvRect *rects;
    bool is_heap = false;
    if (ui == NULL || v == NULL || out_total == NULL || start_byte > end_byte ||
        !lnv_text_sel_is_cp_boundary_(v->text, v->text_len, start_byte) ||
        !lnv_text_sel_is_cp_boundary_(v->text, v->text_len, end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (start_byte == end_byte || v->content_rect.w <= 0.0f || v->content_rect.h <= 0.0f) {
        *out_total = 0u;
        return LNV_OK;
    }
    if (v->layout == NULL) {
        if (max_rects > 0u && out_rects != NULL) out_rects[0] = v->content_rect;
        *out_total = 1u;
        return LNV_OK;
    }
    rects = lnv_text_sel_query_rects_(ui->alloc, v->layout, v->line_shift_cache, v->content_rect.w, start_byte,
                                      end_byte, sbuf, 32u, &rc, &is_heap);
    for (i = 0u; i < rc && i < max_rects && out_rects != NULL; ++i) {
        out_rects[i] = lnv_rect(rects[i].x + v->content_rect.x, rects[i].y + v->content_rect.y,
                                rects[i].w, rects[i].h);
    }
    if (is_heap) lnv_free(ui->alloc, rects, (size_t)rc * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
    *out_total = rc;
    return LNV_OK;
}

LnvResult lnv_text_sel_sem_hit_test_(const LnvUiTextSelView_ *v, LnvVec2 point_dip, uint32_t *out_byte_offset)
{
    if (v == NULL || out_byte_offset == NULL) return LNV_ERR_STALE_HANDLE;
    if (point_dip.x < v->content_rect.x || point_dip.x > v->content_rect.x + v->content_rect.w ||
        point_dip.y < v->content_rect.y || point_dip.y > v->content_rect.y + v->content_rect.h) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_byte_offset = lnv_text_sel_pos_at_point_(v, point_dip);
    return LNV_OK;
}
