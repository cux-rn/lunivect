/*
 * Lunivect UI - Shared text selection, copy, and highlight helpers used by
 * RichText and selectable Text (T5-REF-12, RFC-0045 §5).
 * SPDX-License-Identifier: MIT
 */
#include "text_select.h"

#include <string.h>

#if defined(_MSC_VER)
#  define LNV_TS_ONCE_ __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#  define LNV_TS_ONCE_ __attribute__((noinline))
#else
#  define LNV_TS_ONCE_
#endif

static bool lnv_ts_is_primary_mod_(LnvKeyMods mods)
{
#if defined(__APPLE__)
    return (mods & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
#else
    return (mods & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u;
#endif
}

static bool lnv_ts_is_word_mod_(LnvKeyMods mods)
{
#if defined(__APPLE__)
    return (mods & LNV_MOD_ALT) != 0u;
#else
    return (mods & LNV_MOD_CTRL) != 0u;
#endif
}

LNV_TS_ONCE_ bool lnv_text_sel_prop_selectable_(const LnvUi *ui, const LnvUiNode_ *n, bool fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SELECTABLE);
    LnvValue v;
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return fallback;
}

static LNV_TS_ONCE_ LnvResult lnv_ts_resolve_(LnvUi *ui_mut, const LnvUi *ui, LnvNode node, bool ensure_sel,
                                              LnvUiTextSel_ **out_sel, LnvUiTextSelView_ *out_view)
{
    const LnvUiNode_ *n;
    uint32_t slot;
    void *sel_ptr = NULL;
    LnvResult err = LNV_OK;

    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TEXT) != NULL) slot = 0u;
    else if (lnv_ui_builtin_state_(ui, n, LNV_WIDGET_RICH_TEXT) != NULL) slot = 1u;
    else return LNV_ERR_INVALID_ARGUMENT;

    if (ui->text_sel_access[slot] == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_view != NULL) {
        memset(out_view, 0, sizeof(*out_view));
        out_view->content_rect = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
        out_view->selectable = lnv_text_sel_prop_selectable_(ui, n, slot == 1u);
        out_view->disabled = (n->states & LNV_STATE_DISABLED) != 0u;
    }
    if (!ui->text_sel_access[slot](ui_mut, ui, node, ensure_sel, &sel_ptr, out_view, &err)) {
        return err != LNV_OK ? err : LNV_ERR_STALE_HANDLE;
    }
    if (out_sel != NULL) *out_sel = (LnvUiTextSel_ *)sel_ptr;
    return LNV_OK;
}

static LNV_TS_ONCE_ bool lnv_ts_is_in_popup_(const LnvUi *ui, LnvNode h)
{
    const LnvUiNode_ *cur = lnv_ui_get_node_(ui, h);
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if ((cur->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) return true;
        if (cur->parent.id == 0u) break;
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return false;
}

static LNV_TS_ONCE_ void lnv_ts_unit_at_(const char *s, size_t len, uint32_t hit_byte, bool para, uint32_t *out_lo,
                                         uint32_t *out_hi)
{
    if (s == NULL || len == 0u) {
        *out_lo = 0u;
        *out_hi = 0u;
        return;
    }
    if (para) {
        uint32_t pos = hit_byte >= len ? (uint32_t)(len - 1u) : hit_byte;
        uint32_t lo = pos, hi = pos;
        while (lo > 0u && s[lo - 1u] != '\n') --lo;
        while (hi < len && s[hi] != '\n') ++hi;
        if (hi < len && s[hi] == '\n') ++hi;
        *out_lo = lo;
        *out_hi = hi;
    } else {
        size_t probe = hit_byte < len ? lnv_text_next_grapheme(s, len, hit_byte) : len;
        size_t lo = probe > 0u ? lnv_text_prev_word(s, len, probe, NULL) : 0u;
        size_t hi = lo < len ? lnv_text_next_word(s, len, lo, NULL) : len;
        *out_lo = (uint32_t)lo;
        *out_hi = (uint32_t)hi;
    }
}

static bool lnv_ts_is_cp_boundary_(const char *buf, size_t len, uint32_t off)
{
    return off <= len && (off == 0u || off == len || (((uint8_t)buf[off]) & 0xC0u) != 0x80u);
}

static LNV_TS_ONCE_ void lnv_ts_bounds_(const LnvUiTextSel_ *sel, size_t text_len, uint32_t *out_lo, uint32_t *out_hi)
{
    uint32_t s0 = 0u, s1 = 0u;
    if (sel != NULL) {
        s0 = sel->anchor < sel->caret ? sel->anchor : sel->caret;
        s1 = sel->anchor > sel->caret ? sel->anchor : sel->caret;
        if (s0 > text_len) s0 = (uint32_t)text_len;
        if (s1 > text_len) s1 = (uint32_t)text_len;
    }
    *out_lo = s0;
    *out_hi = s1;
}

static LNV_TS_ONCE_ float lnv_ts_line_shift_at_y_(const LnvTextLayout *layout, const LnvUiTextCache_ *shift_tc,
                                                  float box_w, float y)
{
    LnvTextLine ln;
    uint32_t li, hit = 0u;
    bool have = false;
    if (shift_tc == NULL || layout == NULL) return 0.0f;
    for (li = 0u; lnv_text_layout_line(layout, li, &ln); ++li) {
        hit = li;
        have = true;
        if (y <= ln.baseline + ln.descent + ln.gap * 0.5f) break;
    }
    return have ? lnv_w_text_line_shift_(shift_tc, hit, box_w) : 0.0f;
}

LNV_TS_ONCE_ void lnv_text_sel_sync_focusability_(LnvUi *ui, LnvNode node)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    LnvUiNode_ *n;
    bool want_focus;

    if (lnv_ts_resolve_(NULL, ui, node, false, &sel, &v) != LNV_OK || sel == NULL) return;
    want_focus = v.has_links || (v.selectable && v.text_len > 0u);
    sel->internal_prop_write = true;
    (void)lnv_node_set_bool(ui, node, LNV_PROP_FOCUSABLE, want_focus);
    n = lnv_ui_get_node_(ui, node);
    if (n != NULL) {
        if (want_focus && !v.has_links) n->flags |= LNV_UI_NODE_FLAG_NO_TAB;
        else n->flags = (uint16_t)(n->flags & ~LNV_UI_NODE_FLAG_NO_TAB);
    }
    if (lnv_ts_resolve_(NULL, ui, node, false, &sel, &v) == LNV_OK && sel != NULL) {
        sel->internal_prop_write = false;
    }
}

LNV_TS_ONCE_ LnvRect *lnv_text_sel_query_rects_(const LnvAllocator *alloc, const LnvTextLayout *layout,
                                                const LnvUiTextCache_ *shift_tc, float box_w, uint32_t s0, uint32_t s1,
                                                LnvRect *stack_buf, uint32_t stack_cap, uint32_t *out_count,
                                                bool *out_heap)
{
    uint32_t rc = lnv_text_layout_selection_rects(layout, s0, s1, stack_buf, stack_cap);
    LnvRect *out = stack_buf;
    *out_heap = false;
    if (rc > stack_cap) {
        size_t bytes = 0u;
        LnvRect *hb = !lnv_mul_overflow_size((size_t)rc, sizeof(LnvRect), &bytes)
                          ? (LnvRect *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(LnvRect))
                          : NULL;
        if (hb != NULL) {
            uint32_t rc2 = lnv_text_layout_selection_rects(layout, s0, s1, hb, rc);
            rc = rc2 <= rc ? rc2 : rc;
            *out_heap = true;
            out = hb;
        } else {
            rc = stack_cap;
        }
    }
    *out_count = rc;
    if (shift_tc != NULL) lnv_w_text_shift_rects_(shift_tc, box_w, out, rc);
    return out;
}

LNV_TS_ONCE_ uint32_t lnv_text_sel_pos_at_point_(const LnvUiTextSelView_ *v, LnvVec2 pt, LnvTextAffinity *out_aff)
{
    LnvTextPosition pos;
    float rx, ry;
    if (out_aff != NULL) *out_aff = LNV_TEXT_AFFINITY_DOWNSTREAM;
    if (v == NULL || v->layout == NULL) return 0u;
    rx = pt.x - v->content_rect.x;
    ry = pt.y - v->content_rect.y;
    rx -= lnv_ts_line_shift_at_y_(v->layout, v->line_shift_cache, v->content_rect.w, ry);
    memset(&pos, 0, sizeof(pos));
    if (lnv_text_layout_hit_test(v->layout, lnv_vec2(rx, ry), &pos)) {
        if (out_aff != NULL) *out_aff = pos.affinity;
        if (pos.offset <= v->text_len) return (uint32_t)pos.offset;
    }
    return (uint32_t)v->text_len;
}

LNV_TS_ONCE_ void lnv_text_sel_set_(LnvUi *ui, LnvNode node, LnvUiTextSel_ *sel, uint32_t anchor, uint32_t caret)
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

LNV_TS_ONCE_ void lnv_text_sel_clear_(LnvUi *ui, LnvNode node, LnvUiTextSel_ *sel)
{
    const bool held = sel->dragging;
    const uint64_t pointer = sel->drag_pointer_id;
    sel->dragging = false;
    sel->has_preferred_x = false;
    lnv_text_sel_set_(ui, node, sel, 0u, 0u);
    if (held) (void)lnv_ui_release_pointer(ui, pointer);
}

LNV_TS_ONCE_ void lnv_text_sel_draw_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, const LnvUiTextSel_ *sel,
                                     const LnvTextLayout *layout, const LnvUiTextCache_ *shift_tc, LnvRect cr)
{
    uint32_t s0, s1, sc = 0u, i;
    LnvRect sbuf[16];
    LnvRect *srects;
    bool is_heap = false;
    LnvPaint sp;

    if (sel == NULL || sel->anchor == sel->caret || layout == NULL) return;
    lnv_ts_bounds_(sel, SIZE_MAX, &s0, &s1);
    srects = lnv_text_sel_query_rects_(ui->alloc, layout, shift_tc, cr.w, s0, s1, sbuf, 16u, &sc, &is_heap);
    sp = lnv_paint_solid(lnv_w_color_with_alpha_(
        lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu)), 0.25f));
    for (i = 0u; i < sc; ++i) {
        lnv_canvas_fill_rect(canvas, lnv_rect(srects[i].x + cr.x, srects[i].y + cr.y, srects[i].w, srects[i].h), &sp);
    }
    if (is_heap) lnv_free(ui->alloc, srects, (size_t)sc * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
}

static LNV_TS_ONCE_ LnvResult lnv_ts_copy_(const LnvUi *ui, const LnvUiTextSel_ *sel, const char *text, size_t text_len)
{
    uint32_t s0, s1;
    size_t clen;
    char *cbuf;
    LnvResult r;
    if (sel == NULL || sel->anchor == sel->caret) return LNV_OK;
    if (!ui->has_host || ui->host.set_clipboard_text == NULL) return LNV_ERR_UNSUPPORTED;
    lnv_ts_bounds_(sel, text_len, &s0, &s1);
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

static LNV_TS_ONCE_ bool lnv_ts_handle_key_(LnvUi *ui, LnvNode node, LnvUiTextSel_ *sel, const LnvUiTextSelView_ *v,
                                            LnvKey k, LnvKeyMods mods)
{
    if (lnv_ts_is_primary_mod_(mods)) {
        if (k == (LnvKey)'a' || k == (LnvKey)'A') {
            sel->has_preferred_x = false;
            lnv_text_sel_set_(ui, node, sel, 0u, (uint32_t)v->text_len);
            return true;
        }
        if ((k == (LnvKey)'c' || k == (LnvKey)'C') && sel->anchor != sel->caret) {
            (void)lnv_ts_copy_(ui, sel, v->text, v->text_len);
            return true;
        }
    }
    if ((mods & LNV_MOD_SHIFT) != 0u) {
        LnvTextPosition cur, nxt;
        bool left = (k == LNV_KEY_LEFT), right = (k == LNV_KEY_RIGHT);
        bool home = (k == LNV_KEY_HOME), end = (k == LNV_KEY_END);
        bool up = (k == LNV_KEY_UP), down = (k == LNV_KEY_DOWN);
        if (!(left || right || home || end || up || down)) return false;

        cur.offset = sel->caret <= v->text_len ? sel->caret : v->text_len;
        cur.affinity = (LnvTextAffinity)sel->caret_affinity;
        nxt = cur;
        if (!up && !down) sel->has_preferred_x = false;

        if (v->layout != NULL && (left || right || ((home || end) && !lnv_ts_is_primary_mod_(mods)))) {
            LnvTextMovement mv = home ? LNV_TEXT_MOVE_LINE_START
                                      : (end ? LNV_TEXT_MOVE_LINE_END
                                             : (lnv_ts_is_word_mod_(mods)
                                                    ? (left ? LNV_TEXT_MOVE_WORD_LEFT : LNV_TEXT_MOVE_WORD_RIGHT)
                                                    : (left ? LNV_TEXT_MOVE_LEFT : LNV_TEXT_MOVE_RIGHT)));
            nxt = lnv_text_layout_move(v->layout, cur, mv);
        } else if (v->layout != NULL && (up || down)) {
            LnvTextCaret c;
            LnvTextLine ln;
            const LnvUiTextCache_ *tc = v->line_shift_cache;
            const float w = v->content_rect.w;
            memset(&c, 0, sizeof(c));
            lnv_text_layout_caret(v->layout, cur, &c);
            if (!sel->has_preferred_x) { /* in the box: each line has its own way to go there */
                sel->preferred_x = c.primary.x + (tc != NULL ? lnv_w_text_line_shift_(tc, c.line, w) : 0.0f);
                sel->has_preferred_x = true;
            }
            if ((up && c.line > 0u && lnv_text_layout_line(v->layout, c.line - 1u, &ln)) ||
                (down && lnv_text_layout_line(v->layout, c.line + 1u, &ln))) {
                const float dx = tc != NULL ? lnv_w_text_line_shift_(tc, up ? c.line - 1u : c.line + 1u, w) : 0.0f;
                (void)lnv_text_layout_hit_test(v->layout, lnv_vec2(sel->preferred_x - dx, ln.baseline), &nxt);
            } else {
                nxt.offset = up ? 0u : v->text_len;
                nxt.affinity = up ? LNV_TEXT_AFFINITY_DOWNSTREAM : LNV_TEXT_AFFINITY_UPSTREAM;
            }
        } else if (left || right) {
            bool w = lnv_ts_is_word_mod_(mods);
            nxt.offset = left ? (w ? lnv_text_prev_word(v->text, v->text_len, cur.offset, NULL)
                                   : lnv_text_prev_grapheme(v->text, v->text_len, cur.offset))
                              : (w ? lnv_text_next_word(v->text, v->text_len, cur.offset, NULL)
                                   : lnv_text_next_grapheme(v->text, v->text_len, cur.offset));
        } else {
            nxt.offset = (home || up) ? 0u : v->text_len;
            nxt.affinity = (home || up) ? LNV_TEXT_AFFINITY_DOWNSTREAM : LNV_TEXT_AFFINITY_UPSTREAM;
        }
        if (nxt.offset > v->text_len) nxt.offset = v->text_len;
        sel->caret_affinity = (uint8_t)nxt.affinity;
        lnv_text_sel_set_(ui, node, sel, sel->anchor, (uint32_t)nxt.offset);
        return true;
    }
    return false;
}

LNV_TS_ONCE_ bool lnv_text_sel_event_(LnvUi *ui, LnvNode node, const LnvUiEvent *event)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    if (ui == NULL || event == NULL) return false;
    if (lnv_ts_resolve_(NULL, ui, node, false, &sel, &v) != LNV_OK) return false;
    if (sel == NULL) {
        if (!v.selectable || event->type != LNV_UI_EVENT_POINTER_DOWN) return false;
        if (lnv_ts_resolve_(ui, ui, node, true, &sel, &v) != LNV_OK || sel == NULL) return false;
    }

    if (event->type == LNV_UI_EVENT_FOCUS_LOST) {
        LnvNode nf = ui->focused_node;
        if (sel->dragging) {
            sel->dragging = false;
            (void)lnv_ui_release_pointer(ui, sel->drag_pointer_id);
        }
        /* RFC-0045 §5 #4: clear only on focus move to another control in the same window. */
        if (nf.id != 0u && nf.id != node.id && !lnv_ts_is_in_popup_(ui, nf) &&
            lnv_ui_node_viewport_(ui, nf) == lnv_ui_node_viewport_(ui, node)) {
            lnv_text_sel_set_(ui, node, sel, 0u, 0u);
        }
        return false;
    }
    if (v.disabled && event->type != LNV_UI_EVENT_POINTER_CANCEL) return false;

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT && v.selectable) {
        LnvVec2 pos = event->position;
        uint64_t ptr_id = event->input->u.pointer.pointer_id;
        uint32_t clicks = event->input->u.pointer.clicks;
        LnvKeyMods pmods = event->input->u.pointer.mods;
        bool is_touch = event->input->u.pointer.pointer_type == LNV_POINTER_TOUCH;
        LnvTextAffinity aff = LNV_TEXT_AFFINITY_DOWNSTREAM;
        uint32_t off, anchor, caret;
        (void)lnv_node_focus(ui, node, LNV_FOCUS_POINTER);
        if (lnv_ts_resolve_(NULL, ui, node, false, &sel, &v) != LNV_OK || sel == NULL || v.disabled || !v.selectable) {
            return true;
        }
        off = lnv_text_sel_pos_at_point_(&v, pos, &aff);
        sel->dragging = true;
        sel->drag_finger = is_touch;
        sel->drag_pointer_id = ptr_id;
        sel->has_preferred_x = false;
        (void)lnv_node_capture_pointer(ui, node, ptr_id);
        if (clicks >= 2u && v.text_len > 0u) {
            bool para = clicks >= 3u;
            lnv_ts_unit_at_(v.text, v.text_len, off, para, &sel->drag_base_lo, &sel->drag_base_hi);
            sel->drag_unit = para ? 2u : 1u;
            anchor = sel->drag_base_lo;
            caret = sel->drag_base_hi;
            aff = LNV_TEXT_AFFINITY_DOWNSTREAM;
        } else {
            sel->drag_unit = 0u;
            anchor = (pmods & LNV_MOD_SHIFT) != 0u ? sel->anchor : off;
            caret = off;
        }
        sel->caret_affinity = (uint8_t)aff;
        lnv_text_sel_set_(ui, node, sel, anchor, caret);
        return true;
    }

    if (event->type == LNV_UI_EVENT_LONG_PRESS && sel->dragging) {
        lnv_uitouch_keep_(ui, sel->drag_pointer_id);
        if (sel->drag_finger && sel->drag_unit == 0u && v.text_len > 0u) {
            uint32_t at = lnv_text_sel_pos_at_point_(&v, event->position, NULL);
            lnv_ts_unit_at_(v.text, v.text_len, at, false, &sel->drag_base_lo, &sel->drag_base_hi);
            sel->drag_unit = 1u;
            sel->caret_affinity = (uint8_t)LNV_TEXT_AFFINITY_DOWNSTREAM;
            lnv_text_sel_set_(ui, node, sel, sel->drag_base_lo, sel->drag_base_hi);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE && sel->dragging && event->input != NULL &&
        event->input->u.pointer.pointer_id == sel->drag_pointer_id) {
        LnvTextAffinity aff = LNV_TEXT_AFFINITY_DOWNSTREAM;
        uint32_t off = lnv_text_sel_pos_at_point_(&v, event->position, &aff);
        uint32_t new_a = sel->anchor, new_c = off;
        if (sel->drag_unit != 0u && v.text_len > 0u) {
            uint32_t hlo = 0u, hhi = 0u;
            lnv_ts_unit_at_(v.text, v.text_len, off, sel->drag_unit >= 2u, &hlo, &hhi);
            if (hlo < sel->drag_base_lo) { new_a = sel->drag_base_hi; new_c = hlo; }
            else if (hhi > sel->drag_base_hi) { new_a = sel->drag_base_lo; new_c = hhi; }
            else { new_a = sel->drag_base_lo; new_c = sel->drag_base_hi; }
        } else {
            sel->caret_affinity = (uint8_t)aff;
        }
        lnv_text_sel_set_(ui, node, sel, new_a, new_c);
        return true;
    }

    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) &&
        sel->dragging && (event->input == NULL || event->input->u.pointer.pointer_id == sel->drag_pointer_id)) {
        sel->dragging = false;
        (void)lnv_ui_release_pointer(ui, sel->drag_pointer_id);
        return true;
    }

    if (v.selectable && (event->type == LNV_UI_EVENT_CLICK || event->type == LNV_UI_EVENT_DOUBLE_CLICK)) return true;
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && v.selectable) {
        return lnv_ts_handle_key_(ui, node, sel, &v, event->input->u.key.key, event->input->u.key.mods);
    }
    return false;
}

bool lnv_text_sel_event_cb_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    return lnv_text_sel_event_(self->ui, self->node, event);
}

void lnv_text_sel_prop_changed_cb_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    if ((prop != LNV_PROP_SELECTABLE && prop != LNV_PROP_TEXT) ||
        lnv_ts_resolve_(NULL, self->ui, self->node, false, &sel, &v) != LNV_OK) {
        return;
    }
    if (sel != NULL && sel->internal_prop_write) return;
    if (prop == LNV_PROP_SELECTABLE && !v.selectable && sel != NULL) {
        lnv_text_sel_clear_(self->ui, self->node, sel);
    } else if (prop == LNV_PROP_TEXT && sel != NULL) {
        uint64_t nh = v.text_len > 0u ? lnv_hash_bytes(v.text, v.text_len, 1u) : 0u;
        if (v.text_len != sel->text_len_snap || nh != sel->text_hash) {
            sel->text_len_snap = v.text_len;
            sel->text_hash = nh;
            lnv_text_sel_clear_(self->ui, self->node, sel);
        }
    }
    if (sel == NULL && v.selectable && (prop == LNV_PROP_SELECTABLE || v.text_len > 0u)) {
        (void)lnv_ts_resolve_(self->ui, self->ui, self->node, true, &sel, &v);
    }
    if (sel != NULL) lnv_text_sel_sync_focusability_(self->ui, self->node);
}

LnvResult lnv_text_sel_sem_info_cb_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    if (sub_id != 0u || io_info == NULL) return LNV_ERR_NOT_FOUND;
    if (lnv_ts_resolve_(NULL, self->ui, self->node, false, &sel, &v) != LNV_OK) return LNV_ERR_STALE_HANDLE;
    io_info->has_text_selection = v.selectable;
    if (v.selectable) lnv_ts_bounds_(sel, v.text_len, &io_info->text_sel_start, &io_info->text_sel_end);
    else io_info->text_sel_start = io_info->text_sel_end = 0u;
    return LNV_OK;
}

LnvSystemCursor lnv_text_sel_cursor_cb_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_text_sel_prop_selectable_(ui, n, false) ? LNV_CURSOR_TEXT : LNV_CURSOR_DEFAULT;
}

/* ==== Public C API (ui.h, RFC-0045 §5) ======================================================= */

LnvResult lnv_ui_text_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    LnvResult r;
    if (ui == NULL || node.id == 0u || out_range == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    r = lnv_ts_resolve_(NULL, ui, node, false, &sel, &v);
    if (r != LNV_OK) return r;
    lnv_ts_bounds_(sel, v.text_len, &out_range->start_byte, &out_range->end_byte);
    return LNV_OK;
}

LnvResult lnv_ui_text_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, "lnv_ui_text_set_selection");
    if (r != LNV_OK) return r;
    r = lnv_ts_resolve_(NULL, ui, node, false, &sel, &v);
    if (r != LNV_OK) return r;
    if (!v.selectable) return LNV_ERR_PRECONDITION;

    if (range.start_byte == UINT32_MAX) range.start_byte = (uint32_t)v.text_len;
    if (range.end_byte == UINT32_MAX) range.end_byte = (uint32_t)v.text_len;
    if (range.start_byte > range.end_byte || !lnv_ts_is_cp_boundary_(v.text, v.text_len, range.start_byte) ||
        !lnv_ts_is_cp_boundary_(v.text, v.text_len, range.end_byte)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (sel == NULL && (range.start_byte != 0u || range.end_byte != 0u)) {
        r = lnv_ts_resolve_(ui, ui, node, true, &sel, &v);
        if (r != LNV_OK) return r;
    }
    if (sel != NULL) {
        sel->has_preferred_x = false;
        sel->caret_affinity = (uint8_t)LNV_TEXT_AFFINITY_DOWNSTREAM;
        lnv_text_sel_set_(ui, node, sel, range.start_byte, range.end_byte);
    }
    return LNV_OK;
}

LnvResult lnv_ui_text_copy_selection(LnvUi *ui, LnvNode node)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    r = lnv_ts_resolve_(NULL, ui, node, false, &sel, &v);
    if (r != LNV_OK) return r;
    return lnv_ts_copy_(ui, sel, v.text, v.text_len);
}
