/*
 * Lunivect UI - Phase 2 TextField widget (single-line Unicode grapheme editing, selection,
 * clipboard, undo/redo, password masking, inline IME composition; T2-UI-02 PR 3, RFC-0011).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <string.h>

#define LNV_WTF_BLINK_NS (530LL * LNV_NS_PER_MS)
#define LNV_WTF_UNDO_MAX 64u
#define LNV_WTF_COALESCE_NS (1000LL * LNV_NS_PER_MS)

typedef enum LnvWtfEditKind_ {
    LNV_WTF_EDIT_OTHER = 0,
    LNV_WTF_EDIT_INSERT = 1,
    LNV_WTF_EDIT_DELETE_BACK = 2,
    LNV_WTF_EDIT_DELETE_FWD = 3
} LnvWtfEditKind_;

typedef struct LnvWtfUndoEntry_ {
    size_t pos;
    char *old_text;
    size_t old_len;
    char *new_text;
    size_t new_len;
    size_t before_caret;
    size_t before_anchor;
    size_t after_caret;
    size_t after_anchor;
    int64_t time_ns;
    LnvWtfEditKind_ kind;
} LnvWtfUndoEntry_;

typedef struct LnvUiTextFieldState_ {
    LnvUiTextCache_ text_cache;
    LnvUiTextCache_ placeholder_cache;
    size_t caret;
    size_t anchor;
    LnvTextAffinity affinity;
    float scroll_x;

    /* Active IME composition preedit (inserted visually at caret while composing). */
    char *preedit;
    size_t preedit_len;
    size_t preedit_cap;
    int32_t preedit_cursor;
    int32_t preedit_sel_len;

    /* Reusable scratch buffer for masked password or committed+preedit display text. */
    char *display_buf;
    size_t display_cap;

    /* Bounded undo/redo stack (freed on fini). */
    LnvWtfUndoEntry_ undo[LNV_WTF_UNDO_MAX];
    uint32_t undo_count;
    uint32_t undo_pos; /* next slot to write; redo entries live in [undo_pos, undo_count) */

    bool dragging;
    uint64_t drag_pointer_id;
    bool caret_visible;
    bool internal_text_write;
    bool undo_break;
} LnvUiTextFieldState_;

/* ==== Property & UTF-8 Helpers =============================================================== */

static bool lnv_wtf_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return false;
}

static int32_t lnv_wtf_int_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_INT32) return v.u.i;
    }
    return 0;
}

static const char *lnv_wtf_str_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, size_t *out_len)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (out_len != NULL) *out_len = 0u;
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
            if (out_len != NULL) *out_len = v.u.str.len;
            return v.u.str.ptr;
        }
    }
    return "";
}

static bool lnv_wtf_is_disabled_(const LnvUiNode_ *n)
{
    return n == NULL || (n->states & LNV_STATE_DISABLED) != 0u ||
           (n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u;
}

static bool lnv_wtf_reduced_motion_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

static bool lnv_wtf_is_primary_mod_(LnvKeyMods mods)
{
#if defined(__APPLE__)
    return (mods & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
#else
    return (mods & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u;
#endif
}

static size_t lnv_wtf_clamp_utf8_boundary_(const char *s, size_t len, size_t off)
{
    if (off >= len) return len;
    while (off > 0u && (((uint8_t)s[off] & 0xC0u) == 0x80u)) {
        off--;
    }
    return off;
}

static uint32_t lnv_wtf_count_cps_(const char *s, size_t len)
{
    size_t i;
    uint32_t n = 0u;
    for (i = 0u; i < len; ++i) {
        if (((uint8_t)s[i] & 0xC0u) != 0x80u) n++;
    }
    return n;
}

/* Map a byte offset in raw text to its byte offset in masked password string (3 bytes "•" per CP). */
static size_t lnv_wtf_raw_to_masked_byte_(const char *s, size_t len, size_t raw_off)
{
    if (raw_off > len) raw_off = len;
    return (size_t)lnv_wtf_count_cps_(s, raw_off) * 3u;
}

static size_t lnv_wtf_masked_to_raw_byte_(const char *s, size_t len, size_t masked_off)
{
    uint32_t target_cp = (uint32_t)(masked_off / 3u);
    uint32_t seen = 0u;
    size_t i = 0u;
    while (i < len && seen < target_cp) {
        i++;
        while (i < len && (((uint8_t)s[i] & 0xC0u) == 0x80u)) i++;
        seen++;
    }
    return i;
}

static bool lnv_wtf_reserve_buf_(const LnvAllocator *alloc, char **buf, size_t *cap, size_t need)
{
    size_t ncap;
    char *nb;
    if (need <= *cap) return true;
    ncap = (*cap > 0u) ? *cap : 64u;
    while (ncap < need) {
        if (ncap > (SIZE_MAX >> 1)) {
            ncap = need;
            break;
        }
        ncap <<= 1;
    }
    nb = (char *)lnv_realloc(alloc, *buf, *cap, ncap, 1u);
    if (nb == NULL) return false;
    *buf = nb;
    *cap = ncap;
    return true;
}

/* Build the visual display string (committed text with password masking OR active inline IME preedit). */
static const char *lnv_wtf_build_display_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextFieldState_ *st,
                                          size_t *out_len)
{
    size_t tlen = 0u;
    const char *txt = lnv_wtf_str_(ui, n, LNV_PROP_TEXT, &tlen);
    bool pwd = lnv_wtf_bool_(ui, n, LNV_PROP_PASSWORD);

    if (st->preedit_len == 0u && !pwd) {
        *out_len = tlen;
        return txt;
    }

    if (pwd) {
        uint32_t cps = lnv_wtf_count_cps_(txt, tlen) + lnv_wtf_count_cps_(st->preedit != NULL ? st->preedit : "", st->preedit_len);
        size_t bytes = (size_t)cps * 3u;
        uint32_t i;
        if (!lnv_wtf_reserve_buf_(ui->alloc, &st->display_buf, &st->display_cap, bytes + 1u)) {
            *out_len = 0u;
            return "";
        }
        for (i = 0u; i < cps; ++i) {
            st->display_buf[i * 3u + 0u] = (char)0xE2u;
            st->display_buf[i * 3u + 1u] = (char)0x80u;
            st->display_buf[i * 3u + 2u] = (char)0xA2u;
        }
        st->display_buf[bytes] = '\0';
        *out_len = bytes;
        return st->display_buf;
    }

    /* Non-password with active IME preedit inserted at caret (replacing any active selection visually). */
    {
        size_t sel_lo = st->caret < st->anchor ? st->caret : st->anchor;
        size_t sel_hi = st->caret > st->anchor ? st->caret : st->anchor;
        size_t tail_len;
        size_t total;
        if (sel_lo > tlen) sel_lo = tlen;
        if (sel_hi > tlen) sel_hi = tlen;
        tail_len = tlen - sel_hi;
        total = sel_lo + st->preedit_len + tail_len;
        if (!lnv_wtf_reserve_buf_(ui->alloc, &st->display_buf, &st->display_cap, total + 1u)) {
            *out_len = tlen;
            return txt;
        }
        if (sel_lo > 0u) memcpy(st->display_buf, txt, sel_lo);
        if (st->preedit_len > 0u && st->preedit != NULL) {
            memcpy(st->display_buf + sel_lo, st->preedit, st->preedit_len);
        }
        if (tail_len > 0u) memcpy(st->display_buf + sel_lo + st->preedit_len, txt + sel_hi, tail_len);
        st->display_buf[total] = '\0';
        *out_len = total;
        return st->display_buf;
    }
}

static size_t lnv_wtf_visual_caret_byte_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextFieldState_ *st)
{
    size_t tlen = 0u;
    const char *txt = lnv_wtf_str_(ui, n, LNV_PROP_TEXT, &tlen);
    bool pwd = lnv_wtf_bool_(ui, n, LNV_PROP_PASSWORD);
    size_t base = st->caret <= tlen ? st->caret : tlen;
    if (st->preedit_len > 0u) {
        size_t sel_lo = st->caret < st->anchor ? st->caret : st->anchor;
        size_t p_off = (st->preedit_cursor >= 0 && (size_t)st->preedit_cursor <= st->preedit_len)
                           ? (size_t)st->preedit_cursor
                           : st->preedit_len;
        if (sel_lo > tlen) sel_lo = tlen;
        if (pwd) {
            return lnv_wtf_raw_to_masked_byte_(txt, tlen, sel_lo) +
                   lnv_wtf_raw_to_masked_byte_(st->preedit != NULL ? st->preedit : "", st->preedit_len, p_off);
        }
        return sel_lo + p_off;
    }
    if (pwd) return lnv_wtf_raw_to_masked_byte_(txt, tlen, base);
    return base;
}

static float lnv_wtf_caret_x_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextFieldState_ *st, size_t vis_byte)
{
    if (st->text_cache.layout != NULL) {
        LnvTextPosition pos;
        LnvTextCaret tc;
        pos.offset = vis_byte;
        pos.affinity = st->affinity;
        lnv_text_layout_caret(st->text_cache.layout, pos, &tc);
        return tc.primary.x;
    }
    /* Deterministic headless fallback when ui->text == NULL. */
    {
        float fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
        size_t tlen = 0u;
        const char *txt = lnv_wtf_str_(ui, n, LNV_PROP_TEXT, &tlen);
        size_t clamped = vis_byte <= tlen ? vis_byte : tlen;
        return (float)lnv_wtf_count_cps_(txt, clamped) * fs * 0.55f;
    }
}

static void lnv_wtf_ensure_caret_visible_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextFieldState_ *st)
{
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    size_t vb = lnv_wtf_visual_caret_byte_(ui, n, st);
    float cx = lnv_wtf_caret_x_(ui, n, st, vb);
    if (cr.w <= 2.0f) {
        st->scroll_x = 0.0f;
        return;
    }
    if (cx - st->scroll_x < 0.0f) {
        st->scroll_x = cx;
    } else if (cx - st->scroll_x > cr.w - 2.0f) {
        st->scroll_x = cx - (cr.w - 2.0f);
    }
    if (st->scroll_x < 0.0f) st->scroll_x = 0.0f;
}

static void lnv_wtf_update_ime_rect_(const LnvWidgetSelf *self)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr, caret_r;
    size_t vb;
    float cx;
    if (st == NULL || n == NULL) return;
    if ((n->states & LNV_STATE_FOCUSED) == 0u || lnv_wtf_bool_(self->ui, n, LNV_PROP_READ_ONLY)) return;
    cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    lnv_wtf_ensure_caret_visible_(self->ui, n, st);
    vb = lnv_wtf_visual_caret_byte_(self->ui, n, st);
    cx = lnv_wtf_caret_x_(self->ui, n, st, vb) - st->scroll_x;
    caret_r = lnv_rect(cr.x + cx, cr.y, 1.5f, fmaxf(cr.h, 16.0f));
    lnv_widget_set_text_input(self, true, caret_r);
}

static void lnv_wtf_arm_blink_(const LnvWidgetSelf *self)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return;
    if ((n->states & LNV_STATE_FOCUSED) != 0u && !lnv_wtf_bool_(self->ui, n, LNV_PROP_READ_ONLY) &&
        !lnv_wtf_is_disabled_(n) && !lnv_wtf_reduced_motion_(self->ui) && self->ui->has_frame) {
        lnv_widget_request_timer(self, self->ui->frame.time_ns + LNV_WTF_BLINK_NS);
    }
}

/* ==== Undo / Redo Range-Delta Stack ========================================================== */

static void lnv_wtf_undo_free_entry_(const LnvAllocator *alloc, LnvWtfUndoEntry_ *e)
{
    if (e->old_text != NULL) {
        lnv_free(alloc, e->old_text, e->old_len + 1u, 1u);
        e->old_text = NULL;
    }
    if (e->new_text != NULL) {
        lnv_free(alloc, e->new_text, e->new_len + 1u, 1u);
        e->new_text = NULL;
    }
    memset(e, 0, sizeof(*e));
}

static void lnv_wtf_undo_clear_(const LnvAllocator *alloc, LnvUiTextFieldState_ *st)
{
    uint32_t i;
    for (i = 0u; i < LNV_WTF_UNDO_MAX; ++i) {
        lnv_wtf_undo_free_entry_(alloc, &st->undo[i]);
    }
    st->undo_count = 0u;
    st->undo_pos = 0u;
}

static void lnv_wtf_undo_commit_owned_(LnvUi *ui, LnvUiTextFieldState_ *st, size_t pos, char *old_owned, size_t old_len,
                                       char *new_owned, size_t new_len, size_t before_caret, size_t before_anchor,
                                       size_t after_caret, size_t after_anchor, LnvWtfEditKind_ kind)
{
    uint32_t i;
    int64_t now_ns = ui->has_frame ? ui->frame.time_ns : 0;

    /* Discard any redo entries beyond undo_pos. */
    for (i = st->undo_pos; i < st->undo_count; ++i) {
        lnv_wtf_undo_free_entry_(ui->alloc, &st->undo[i]);
    }
    st->undo_count = st->undo_pos;

    /* Coalesce contiguous same-kind typing/backspace/delete edits within 1 second. */
    if (!st->undo_break && st->undo_pos > 0u && kind != LNV_WTF_EDIT_OTHER) {
        LnvWtfUndoEntry_ *prev = &st->undo[st->undo_pos - 1u];
        bool within = (now_ns >= prev->time_ns) && ((now_ns - prev->time_ns) < LNV_WTF_COALESCE_NS);
        if (within && prev->kind == kind) {
            if (kind == LNV_WTF_EDIT_INSERT && prev->old_len == 0u && old_len == 0u &&
                pos == prev->pos + prev->new_len) {
                size_t tot = 0u;
                if (!lnv_add_overflow_size(prev->new_len, new_len, &tot) && tot < SIZE_MAX) {
                    char *nb = (char *)lnv_realloc(ui->alloc, prev->new_text,
                                                   prev->new_text != NULL ? prev->new_len + 1u : 0u, tot + 1u, 1u);
                    if (nb != NULL) {
                        if (new_len > 0u) memcpy(nb + prev->new_len, new_owned, new_len);
                        nb[tot] = '\0';
                        prev->new_text = nb;
                        prev->new_len = tot;
                        prev->after_caret = after_caret;
                        prev->after_anchor = after_anchor;
                        prev->time_ns = now_ns;
                        if (old_owned != NULL) lnv_free(ui->alloc, old_owned, old_len + 1u, 1u);
                        if (new_owned != NULL) lnv_free(ui->alloc, new_owned, new_len + 1u, 1u);
                        return;
                    }
                }
            } else if (kind == LNV_WTF_EDIT_DELETE_BACK && prev->new_len == 0u && new_len == 0u &&
                       pos + old_len == prev->pos) {
                size_t tot = 0u;
                if (!lnv_add_overflow_size(prev->old_len, old_len, &tot) && tot < SIZE_MAX) {
                    char *nb = (char *)lnv_alloc(ui->alloc, tot + 1u, 1u);
                    if (nb != NULL) {
                        if (old_len > 0u) memcpy(nb, old_owned, old_len);
                        if (prev->old_len > 0u && prev->old_text != NULL) {
                            memcpy(nb + old_len, prev->old_text, prev->old_len);
                        }
                        nb[tot] = '\0';
                        if (prev->old_text != NULL) lnv_free(ui->alloc, prev->old_text, prev->old_len + 1u, 1u);
                        prev->pos = pos;
                        prev->old_text = nb;
                        prev->old_len = tot;
                        prev->after_caret = after_caret;
                        prev->after_anchor = after_anchor;
                        prev->time_ns = now_ns;
                        if (old_owned != NULL) lnv_free(ui->alloc, old_owned, old_len + 1u, 1u);
                        if (new_owned != NULL) lnv_free(ui->alloc, new_owned, new_len + 1u, 1u);
                        return;
                    }
                }
            } else if (kind == LNV_WTF_EDIT_DELETE_FWD && prev->new_len == 0u && new_len == 0u && pos == prev->pos) {
                size_t tot = 0u;
                if (!lnv_add_overflow_size(prev->old_len, old_len, &tot) && tot < SIZE_MAX) {
                    char *nb = (char *)lnv_realloc(ui->alloc, prev->old_text,
                                                   prev->old_text != NULL ? prev->old_len + 1u : 0u, tot + 1u, 1u);
                    if (nb != NULL) {
                        if (old_len > 0u) memcpy(nb + prev->old_len, old_owned, old_len);
                        nb[tot] = '\0';
                        prev->old_text = nb;
                        prev->old_len = tot;
                        prev->after_caret = after_caret;
                        prev->after_anchor = after_anchor;
                        prev->time_ns = now_ns;
                        if (old_owned != NULL) lnv_free(ui->alloc, old_owned, old_len + 1u, 1u);
                        if (new_owned != NULL) lnv_free(ui->alloc, new_owned, new_len + 1u, 1u);
                        return;
                    }
                }
            }
        }
    }

    if (st->undo_count >= LNV_WTF_UNDO_MAX) {
        lnv_wtf_undo_free_entry_(ui->alloc, &st->undo[0]);
        memmove(&st->undo[0], &st->undo[1], (LNV_WTF_UNDO_MAX - 1u) * sizeof(LnvWtfUndoEntry_));
        memset(&st->undo[LNV_WTF_UNDO_MAX - 1u], 0, sizeof(LnvWtfUndoEntry_));
        st->undo_count = LNV_WTF_UNDO_MAX - 1u;
        st->undo_pos = st->undo_count;
    }

    st->undo[st->undo_pos].pos = pos;
    st->undo[st->undo_pos].old_text = old_owned;
    st->undo[st->undo_pos].old_len = old_len;
    st->undo[st->undo_pos].new_text = new_owned;
    st->undo[st->undo_pos].new_len = new_len;
    st->undo[st->undo_pos].before_caret = before_caret;
    st->undo[st->undo_pos].before_anchor = before_anchor;
    st->undo[st->undo_pos].after_caret = after_caret;
    st->undo[st->undo_pos].after_anchor = after_anchor;
    st->undo[st->undo_pos].time_ns = now_ns;
    st->undo[st->undo_pos].kind = kind;
    st->undo_pos++;
    st->undo_count = st->undo_pos;
    st->undo_break = false;
}

/* ==== Text Mutation ========================================================================== */

static void lnv_wtf_emit_text_change_(LnvUi *ui, LnvNode node, const char *old_s, size_t old_l, const char *new_s,
                                      size_t new_l)
{
    LnvValueChangedEventArgs va;
    memset(&va, 0, sizeof(va));
    va.property = LNV_PROP_TEXT;
    va.old_value.type = LNV_VALUE_STRING;
    va.old_value.u.str.ptr = old_s;
    va.old_value.u.str.len = old_l;
    va.new_value.type = LNV_VALUE_STRING;
    va.new_value.u.str.ptr = new_s;
    va.new_value.u.str.len = new_l;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE, &va);
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
}

static bool lnv_wtf_replace_range_(const LnvWidgetSelf *self, size_t start, size_t end, const char *ins, size_t ins_len,
                                   bool record_undo, LnvWtfEditKind_ edit_kind)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    size_t cur_len = 0u;
    const char *cur;
    int32_t max_len;
    LnvStrBuf clean_sb;
    char *next_buf = NULL;
    char *old_copy = NULL;
    char *undo_old = NULL;
    char *undo_new = NULL;
    size_t del_len;
    size_t next_len;
    size_t clean_len;
    size_t old_caret, old_anchor;
    LnvResult sr;

    if (st == NULL || n == NULL || lnv_wtf_bool_(self->ui, n, LNV_PROP_READ_ONLY)) return false;
    cur = lnv_wtf_str_(self->ui, n, LNV_PROP_TEXT, &cur_len);
    start = lnv_wtf_clamp_utf8_boundary_(cur, cur_len, start);
    end = lnv_wtf_clamp_utf8_boundary_(cur, cur_len, end);
    if (start > end) {
        size_t sw = start;
        start = end;
        end = sw;
    }
    del_len = end - start;

    /*
     * Sanitize untrusted input before mutating state: invalid UTF-8 sequences are replaced with
     * U+FFFD (WHATWG maximal subpart semantics via lnv_utf8_decode), NUL/CR/LF are stripped for
     * single-line input, and maxLength truncation occurs strictly on code point boundaries.
     */
    lnv_strbuf_init(&clean_sb, self->ui->alloc);
    max_len = lnv_wtf_int_(self->ui, n, LNV_PROP_MAX_LENGTH);
    if (ins != NULL && ins_len > 0u) {
        uint32_t kept_cps = lnv_wtf_count_cps_(cur, start) + lnv_wtf_count_cps_(cur + end, cur_len - end);
        uint32_t allowed_cps = (max_len > 0) ? ((kept_cps < (uint32_t)max_len) ? ((uint32_t)max_len - kept_cps) : 0u)
                                             : UINT32_MAX;
        uint32_t added_cps = 0u;
        size_t off = 0u;
        while (off < ins_len && added_cps < allowed_cps) {
            uint32_t cp = lnv_utf8_decode(ins, ins_len, &off);
            char enc[4];
            size_t elen;
            if (cp == 0u || cp == (uint32_t)'\r' || cp == (uint32_t)'\n') continue;
            elen = lnv_utf8_encode(cp, enc);
            if (lnv_strbuf_append(&clean_sb, lnv_str_make(enc, elen)) != LNV_OK) {
                lnv_strbuf_destroy(&clean_sb);
                return false;
            }
            added_cps++;
        }
    }
    clean_len = clean_sb.len;

    if (start == end && clean_len == 0u) {
        lnv_strbuf_destroy(&clean_sb);
        return false;
    }

    if (lnv_add_overflow_size(start, clean_len, &next_len) ||
        lnv_add_overflow_size(next_len, cur_len - end, &next_len) || next_len == SIZE_MAX) {
        lnv_strbuf_destroy(&clean_sb);
        return false;
    }
    next_buf = (char *)lnv_alloc(self->ui->alloc, next_len + 1u, 1u);
    if (next_buf == NULL) {
        lnv_strbuf_destroy(&clean_sb);
        return false;
    }
    if (start > 0u) memcpy(next_buf, cur, start);
    if (clean_len > 0u) memcpy(next_buf + start, lnv_strbuf_cstr(&clean_sb), clean_len);
    if (cur_len > end) memcpy(next_buf + start + clean_len, cur + end, cur_len - end);
    next_buf[next_len] = '\0';

    /* Pre-allocate event & range-delta undo buffers before mutating so failure is atomic. */
    old_copy = (char *)lnv_alloc(self->ui->alloc, cur_len + 1u, 1u);
    if (old_copy == NULL) {
        lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
        lnv_strbuf_destroy(&clean_sb);
        return false;
    }
    if (cur_len > 0u) memcpy(old_copy, cur, cur_len);
    old_copy[cur_len] = '\0';

    if (record_undo) {
        if (del_len > 0u) {
            undo_old = (char *)lnv_alloc(self->ui->alloc, del_len + 1u, 1u);
            if (undo_old == NULL) {
                lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
                lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
                lnv_strbuf_destroy(&clean_sb);
                return false;
            }
            memcpy(undo_old, cur + start, del_len);
            undo_old[del_len] = '\0';
        }
        if (clean_len > 0u) {
            undo_new = (char *)lnv_alloc(self->ui->alloc, clean_len + 1u, 1u);
            if (undo_new == NULL) {
                if (undo_old != NULL) lnv_free(self->ui->alloc, undo_old, del_len + 1u, 1u);
                lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
                lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
                lnv_strbuf_destroy(&clean_sb);
                return false;
            }
            memcpy(undo_new, lnv_strbuf_cstr(&clean_sb), clean_len);
            undo_new[clean_len] = '\0';
        }
    }

    old_caret = st->caret;
    old_anchor = st->anchor;
    st->internal_text_write = true;
    sr = lnv_node_set_string_n(self->ui, self->node, LNV_PROP_TEXT, next_buf, next_len);
    st->internal_text_write = false;
    if (sr != LNV_OK) {
        /* Roll back cleanly: undo stack, caret, anchor, and CHANGE listeners remain untouched. */
        if (undo_old != NULL) lnv_free(self->ui->alloc, undo_old, del_len + 1u, 1u);
        if (undo_new != NULL) lnv_free(self->ui->alloc, undo_new, clean_len + 1u, 1u);
        lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
        lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
        lnv_strbuf_destroy(&clean_sb);
        return false;
    }

    st->caret = start + clean_len;
    st->anchor = st->caret;
    lnv_uisem_notify_text_sel_(self->ui, self->node);
    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    st->caret_visible = true;
    if (record_undo) {
        lnv_wtf_undo_commit_owned_(self->ui, st, start, undo_old, del_len, undo_new, clean_len, old_caret, old_anchor,
                                   st->caret, st->anchor, edit_kind);
    }
    lnv_wtf_arm_blink_(self);
    lnv_wtf_update_ime_rect_(self);
    lnv_wtf_emit_text_change_(self->ui, self->node, old_copy, cur_len, next_buf, next_len);

    lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
    lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
    lnv_strbuf_destroy(&clean_sb);
    return true;
}

static size_t lnv_wtf_hit_test_byte_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextFieldState_ *st,
                                     LnvVec2 local_pt)
{
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    size_t tlen = 0u;
    const char *txt = lnv_wtf_str_(ui, n, LNV_PROP_TEXT, &tlen);
    bool pwd = lnv_wtf_bool_(ui, n, LNV_PROP_PASSWORD);
    float lx = local_pt.x - cr.x + st->scroll_x;
    float ly = fmaxf(0.0f, local_pt.y - cr.y);

    if (st->text_cache.layout != NULL) {
        LnvTextPosition pos;
        (void)lnv_text_layout_hit_test(st->text_cache.layout, lnv_vec2(lx, ly), &pos);
        if (pwd) return lnv_wtf_masked_to_raw_byte_(txt, tlen, pos.offset);
        return pos.offset <= tlen ? pos.offset : tlen;
    }
    /* Headless estimate. */
    {
        float fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
        float cw = fs * 0.55f;
        uint32_t idx = (lx <= 0.0f) ? 0u : (uint32_t)floorf(lx / cw + 0.5f);
        size_t off = 0u;
        uint32_t i = 0u;
        while (off < tlen && i < idx) {
            off = lnv_text_next_grapheme(txt, tlen, off);
            i++;
        }
        return off;
    }
}

/* ==== Widget Callbacks ======================================================================= */

static void lnv_wtf_fini_(const LnvWidgetSelf *self)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    if (st == NULL) return;
    lnv_w_text_cache_fini_(self->ui, &st->text_cache);
    lnv_w_text_cache_fini_(self->ui, &st->placeholder_cache);
    if (st->preedit != NULL) {
        lnv_free(self->ui->alloc, st->preedit, st->preedit_cap, 1u);
        st->preedit = NULL;
    }
    if (st->display_buf != NULL) {
        lnv_free(self->ui->alloc, st->display_buf, st->display_cap, 1u);
        st->display_buf = NULL;
    }
    lnv_wtf_undo_clear_(self->ui->alloc, st);
}

static void lnv_wtf_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return;
    if (prop == LNV_PROP_TEXT && !st->internal_text_write) {
        size_t tlen = 0u;
        const char *txt = lnv_wtf_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
        st->caret = lnv_wtf_clamp_utf8_boundary_(txt, tlen, st->caret);
        st->anchor = lnv_wtf_clamp_utf8_boundary_(txt, tlen, st->anchor);
        st->preedit_len = 0u;
        lnv_wtf_undo_clear_(self->ui->alloc, st);
    }
}

static LnvMeasureResult lnv_wtf_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult m;
    float fs = (n != NULL && n->inherit_cache.font_size > 0.0f) ? n->inherit_cache.font_size : 14.0f;
    float line_h = fs * 1.35f;

    m.size = lnv_vec2(0.0f, 0.0f);
    m.baseline = NAN;
    if (st == NULL || n == NULL) return m;

    /* Measure active display text (unlimited max_width: single-line horizontal scroll). */
    {
        size_t dlen = 0u;
        const char *disp = lnv_wtf_build_display_(self->ui, n, st, &dlen);
        if (dlen > 0u) {
            LnvUiTextParams_ tp;
            LnvMeasureResult tm;
            memset(&tp, 0, sizeof(tp));
            tp.text = disp;
            tp.text_len = dlen;
            tp.max_width = INFINITY;
            tp.max_lines = 1u;
            tp.wrap = 0u;
            tm = lnv_w_text_cache_measure_(self->ui, n, &st->text_cache, &tp);
            if (tm.size.y > line_h) line_h = tm.size.y;
            m.baseline = tm.baseline;
        } else if (st->text_cache.layout != NULL) {
            lnv_w_text_cache_fini_(self->ui, &st->text_cache);
        }
    }

    /* Measure placeholder when empty. */
    {
        size_t plen = 0u;
        const char *ph = lnv_wtf_str_(self->ui, n, LNV_PROP_PLACEHOLDER, &plen);
        if (plen > 0u) {
            LnvUiTextParams_ tp;
            memset(&tp, 0, sizeof(tp));
            tp.text = ph;
            tp.text_len = plen;
            tp.max_width = c.max_width;
            tp.max_lines = 1u;
            tp.wrap = 0u;
            tp.overflow = 1u;
            (void)lnv_w_text_cache_measure_(self->ui, n, &st->placeholder_cache, &tp);
        } else if (st->placeholder_cache.layout != NULL) {
            lnv_w_text_cache_fini_(self->ui, &st->placeholder_cache);
        }
    }

    m.size.x = fmaxf(c.min_width, fminf(180.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(line_h, c.max_height));
    return m;
}

static void lnv_wtf_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    LnvCornerRadii radii;
    size_t tlen = 0u;
    const char *txt;
    bool focused, disabled, pwd;

    if (st == NULL || n == NULL || bounds.w <= 0.0f || bounds.h <= 0.0f) return;
    cr = lnv_w_content_rect_(n, bounds);
    radii = lnv_w_node_radii_(self->ui, n);
    txt = lnv_wtf_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
    focused = (n->states & LNV_STATE_FOCUSED) != 0u;
    disabled = lnv_wtf_is_disabled_(n);
    pwd = lnv_wtf_bool_(self->ui, n, LNV_PROP_PASSWORD);

    if (cr.w > 0.0f && cr.h > 0.0f) {
        lnv_wtf_ensure_caret_visible_(self->ui, n, st);
        lnv_canvas_push_clip_rect(canvas, cr);

        if (tlen == 0u && st->preedit_len == 0u) {
            if (st->placeholder_cache.layout != NULL) {
                float py = cr.y + (cr.h - st->placeholder_cache.measured_h) * 0.5f;
                LnvColor8 pc = lnv_w_theme_color_(self->ui, n, "color.textMuted",
                                                  lnv_color8(89u, 99u, 112u, 255u));
                lnv_w_text_cache_draw_(self->ui, canvas, &st->placeholder_cache, lnv_vec2(cr.x, py), cr, false, pc);
            }
        } else {
            float ty = cr.y + (cr.h - st->text_cache.measured_h) * 0.5f;
            LnvVec2 origin = lnv_vec2(cr.x - st->scroll_x, ty);

            /* 1. Selection highlight rectangles (when not composing). */
            if (st->preedit_len == 0u && st->caret != st->anchor && st->text_cache.layout != NULL) {
                size_t lo = st->caret < st->anchor ? st->caret : st->anchor;
                size_t hi = st->caret > st->anchor ? st->caret : st->anchor;
                size_t vlo = pwd ? lnv_wtf_raw_to_masked_byte_(txt, tlen, lo) : lo;
                size_t vhi = pwd ? lnv_wtf_raw_to_masked_byte_(txt, tlen, hi) : hi;
                LnvRect srects[8];
                uint32_t sc = lnv_text_layout_selection_rects(st->text_cache.layout, vlo, vhi, srects, 8u);
                uint32_t i;
                LnvColor8 ac = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u));
                LnvPaint sp = lnv_paint_solid(lnv_w_color_with_alpha_(ac, focused ? 0.28f : 0.14f));
                if (sc > 8u) sc = 8u;
                for (i = 0u; i < sc; ++i) {
                    LnvRect sr = srects[i];
                    sr.x += origin.x;
                    sr.y += origin.y;
                    lnv_canvas_fill_rect(canvas, sr, &sp);
                }
            }

            /* 2. Text runs (color-free cached layout + current foreground color). */
            if (st->text_cache.layout != NULL) {
                LnvColor8 fg = disabled
                                   ? lnv_w_theme_color_(self->ui, n, "color.textDisabled",
                                                        lnv_color8(154u, 164u, 178u, 255u))
                                   : lnv_w_effective_fg_(self->ui, n);
                lnv_w_text_cache_draw_(self->ui, canvas, &st->text_cache, origin, cr, false, fg);
            }

            /* 3. IME composition underline (thin for whole preedit, thick for target clause). */
            if (st->preedit_len > 0u && st->text_cache.layout != NULL && !pwd) {
                size_t sel_lo = st->caret < st->anchor ? st->caret : st->anchor;
                LnvRect prects[4];
                uint32_t pc = lnv_text_layout_selection_rects(st->text_cache.layout, sel_lo,
                                                              sel_lo + st->preedit_len, prects, 4u);
                uint32_t i;
                LnvColor8 fg = lnv_w_effective_fg_(self->ui, n);
                LnvPaint up = lnv_paint_solid(fg);
                if (pc > 4u) pc = 4u;
                for (i = 0u; i < pc; ++i) {
                    LnvRect u = lnv_rect(origin.x + prects[i].x, origin.y + prects[i].y + prects[i].h - 1.5f,
                                         prects[i].w, 1.0f);
                    lnv_canvas_fill_rect(canvas, u, &up);
                }
                if (st->preedit_sel_len > 0 && st->preedit_cursor >= 0 &&
                    (size_t)st->preedit_cursor <= st->preedit_len &&
                    (size_t)st->preedit_sel_len <= st->preedit_len - (size_t)st->preedit_cursor) {
                    size_t clo = sel_lo + (size_t)st->preedit_cursor;
                    size_t chi = clo + (size_t)st->preedit_sel_len;
                    uint32_t cc = lnv_text_layout_selection_rects(st->text_cache.layout, clo, chi, prects, 4u);
                    if (cc > 4u) cc = 4u;
                    for (i = 0u; i < cc; ++i) {
                        LnvRect u = lnv_rect(origin.x + prects[i].x, origin.y + prects[i].y + prects[i].h - 2.0f,
                                             prects[i].w, 2.0f);
                        lnv_canvas_fill_rect(canvas, u, &up);
                    }
                }
            }
        }

        /* 4. Blinking caret bar when focused and enabled. */
        if (focused && !disabled && st->caret_visible) {
            size_t vb = lnv_wtf_visual_caret_byte_(self->ui, n, st);
            float cx = cr.x + lnv_wtf_caret_x_(self->ui, n, st, vb) - st->scroll_x;
            float ch = st->text_cache.layout != NULL && st->text_cache.measured_h > 0.0f ? st->text_cache.measured_h
                                                                                         : fminf(cr.h, 16.0f);
            float cy = cr.y + (cr.h - ch) * 0.5f;
            LnvPaint cp = lnv_paint_solid(lnv_w_effective_fg_(self->ui, n));
            lnv_canvas_fill_rect(canvas, lnv_rect(cx, cy, 1.5f, ch), &cp);
        }

        lnv_canvas_pop(canvas);
    }

    lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, radii);
}

static bool lnv_wtf_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    size_t tlen = 0u;
    const char *txt;
    bool read_only, pwd;

    if (st == NULL || n == NULL) return false;
    if (ev->type == LNV_UI_EVENT_TIMER) {
        if ((n->states & LNV_STATE_FOCUSED) != 0u && !lnv_wtf_bool_(self->ui, n, LNV_PROP_READ_ONLY) &&
            !lnv_wtf_is_disabled_(n) && !lnv_wtf_reduced_motion_(self->ui)) {
            st->caret_visible = !st->caret_visible;
            lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
            lnv_wtf_arm_blink_(self);
        }
        return true;
    }

    if (lnv_wtf_is_disabled_(n)) return false;
    txt = lnv_wtf_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
    read_only = lnv_wtf_bool_(self->ui, n, LNV_PROP_READ_ONLY);
    pwd = lnv_wtf_bool_(self->ui, n, LNV_PROP_PASSWORD);

    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        st->caret_visible = true;
        lnv_wtf_arm_blink_(self);
        lnv_wtf_update_ime_rect_(self);
        lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
        return false;
    }
    if (ev->type == LNV_UI_EVENT_FOCUS_LOST) {
        st->caret_visible = false;
        if (st->preedit_len > 0u) {
            st->preedit_len = 0u;
            lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        }
        lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
        return false;
    }

    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && ev->input != NULL &&
        ev->input->u.pointer.button == LNV_BUTTON_LEFT) {
        size_t hit_b = lnv_wtf_hit_test_byte_(self->ui, n, st, ev->position);
        uint32_t clicks = ev->input->u.pointer.clicks;
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        (void)lnv_node_capture_pointer(self->ui, self->node, ev->input->u.pointer.pointer_id);
        st->preedit_len = 0u;
        st->dragging = true;
        st->drag_pointer_id = ev->input->u.pointer.pointer_id;
        st->caret_visible = true;
        if (clicks >= 3u) {
            st->anchor = 0u;
            st->caret = tlen;
        } else if (clicks == 2u && !pwd && tlen > 0u) {
            size_t probe = hit_b < tlen ? lnv_text_next_grapheme(txt, tlen, hit_b) : tlen;
            st->anchor = lnv_text_prev_word(txt, tlen, probe, NULL);
            st->caret = lnv_text_next_word(txt, tlen, st->anchor, NULL);
        } else {
            st->caret = hit_b;
            if ((ev->input->u.pointer.mods & LNV_MOD_SHIFT) == 0u) st->anchor = hit_b;
        }
        lnv_wtf_arm_blink_(self);
        lnv_wtf_update_ime_rect_(self);
        lnv_uisem_notify_text_sel_(self->ui, self->node);
        lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
        return true;
    }
    if (ev->type == LNV_UI_EVENT_POINTER_MOVE && st->dragging) {
        if (ev->input == NULL || ev->input->u.pointer.pointer_id == st->drag_pointer_id) {
            size_t prev_c = st->caret;
            st->caret = lnv_wtf_hit_test_byte_(self->ui, n, st, ev->position);
            if (st->caret != prev_c) lnv_uisem_notify_text_sel_(self->ui, self->node);
            lnv_wtf_update_ime_rect_(self);
            lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
            return true;
        }
    }
    if ((ev->type == LNV_UI_EVENT_POINTER_UP || ev->type == LNV_UI_EVENT_POINTER_CANCEL) && st->dragging) {
        if (ev->input == NULL || ev->input->u.pointer.pointer_id == st->drag_pointer_id) {
            st->dragging = false;
            (void)lnv_ui_release_pointer(self->ui, st->drag_pointer_id);
            return true;
        }
    }

    if (ev->type == LNV_UI_EVENT_TEXT_EDITING && ev->input != NULL) {
        const char *comp = ev->input->u.editing.text;
        size_t clen = comp != NULL ? strlen(comp) : 0u;
        if (read_only) return true;
        if (clen == 0u) {
            st->preedit_len = 0u;
            st->preedit_cursor = 0;
            st->preedit_sel_len = 0;
        } else {
            LnvStrBuf clean_pre;
            size_t off = 0u;
            lnv_strbuf_init(&clean_pre, self->ui->alloc);
            while (off < clen) {
                uint32_t cp = lnv_utf8_decode(comp, clen, &off);
                char enc[4];
                size_t elen;
                if (cp == 0u || cp == (uint32_t)'\r' || cp == (uint32_t)'\n') continue;
                elen = lnv_utf8_encode(cp, enc);
                if (lnv_strbuf_append(&clean_pre, lnv_str_make(enc, elen)) != LNV_OK) {
                    lnv_strbuf_destroy(&clean_pre);
                    return true;
                }
            }
            if (clean_pre.len == 0u) {
                st->preedit_len = 0u;
                st->preedit_cursor = 0;
                st->preedit_sel_len = 0;
            } else if (lnv_wtf_reserve_buf_(self->ui->alloc, &st->preedit, &st->preedit_cap, clean_pre.len + 1u)) {
                size_t pc, ps;
                memcpy(st->preedit, lnv_strbuf_cstr(&clean_pre), clean_pre.len + 1u);
                st->preedit_len = clean_pre.len;
                pc = ev->input->u.editing.cursor > 0 ? (size_t)ev->input->u.editing.cursor : 0u;
                pc = lnv_wtf_clamp_utf8_boundary_(st->preedit, st->preedit_len, pc);
                ps = ev->input->u.editing.selection_length > 0 ? (size_t)ev->input->u.editing.selection_length : 0u;
                if (ps > st->preedit_len - pc) ps = st->preedit_len - pc;
                ps = lnv_wtf_clamp_utf8_boundary_(st->preedit, st->preedit_len, pc + ps) - pc;
                st->preedit_cursor = (int32_t)(pc <= (size_t)INT32_MAX ? pc : (size_t)INT32_MAX);
                st->preedit_sel_len = (int32_t)(ps <= (size_t)INT32_MAX ? ps : (size_t)INT32_MAX);
            }
            lnv_strbuf_destroy(&clean_pre);
        }
        st->caret_visible = true;
        lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        lnv_wtf_update_ime_rect_(self);
        return true;
    }

    if (ev->type == LNV_UI_EVENT_TEXT_INPUT && ev->input != NULL) {
        const char *ins = ev->input->u.text.text;
        size_t ilen = ins != NULL ? strlen(ins) : 0u;
        if (read_only) return true;
        st->preedit_len = 0u;
        if (ilen > 0u) {
            size_t lo = st->caret < st->anchor ? st->caret : st->anchor;
            size_t hi = st->caret > st->anchor ? st->caret : st->anchor;
            LnvWtfEditKind_ kind = (lo == hi) ? LNV_WTF_EDIT_INSERT : LNV_WTF_EDIT_OTHER;
            (void)lnv_wtf_replace_range_(self, lo, hi, ins, ilen, true, kind);
        }
        return true;
    }

    if (ev->type == LNV_UI_EVENT_KEY_DOWN && ev->input != NULL) {
        LnvKey k = ev->input->u.key.key;
        LnvKeyMods mods = ev->input->u.key.mods;
        bool shift = (mods & LNV_MOD_SHIFT) != 0u;
        bool primary = lnv_wtf_is_primary_mod_(mods);
        size_t lo = st->caret < st->anchor ? st->caret : st->anchor;
        size_t hi = st->caret > st->anchor ? st->caret : st->anchor;

        if (primary) {
            if (k == (LnvKey)'a' || k == (LnvKey)'A') {
                st->anchor = 0u;
                st->caret = tlen;
                lnv_uisem_notify_text_sel_(self->ui, self->node);
                lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
                return true;
            }
            if ((k == (LnvKey)'c' || k == (LnvKey)'C') && hi > lo && !pwd) {
                if (self->ui->has_host && self->ui->host.set_clipboard_text != NULL) {
                    size_t slen = hi - lo;
                    char *buf = (char *)lnv_alloc(self->ui->alloc, slen + 1u, 1u);
                    if (buf != NULL) {
                        memcpy(buf, txt + lo, slen);
                        buf[slen] = '\0';
                        (void)self->ui->host.set_clipboard_text(self->ui->host.user, buf);
                        lnv_free(self->ui->alloc, buf, slen + 1u, 1u);
                    }
                }
                return true;
            }
            if ((k == (LnvKey)'x' || k == (LnvKey)'X') && hi > lo && !pwd && !read_only) {
                if (self->ui->has_host && self->ui->host.set_clipboard_text != NULL) {
                    size_t slen = hi - lo;
                    char *buf = (char *)lnv_alloc(self->ui->alloc, slen + 1u, 1u);
                    if (buf != NULL) {
                        memcpy(buf, txt + lo, slen);
                        buf[slen] = '\0';
                        (void)self->ui->host.set_clipboard_text(self->ui->host.user, buf);
                        lnv_free(self->ui->alloc, buf, slen + 1u, 1u);
                    }
                }
                (void)lnv_wtf_replace_range_(self, lo, hi, NULL, 0u, true, LNV_WTF_EDIT_OTHER);
                return true;
            }
            if ((k == (LnvKey)'v' || k == (LnvKey)'V') && !read_only) {
                if (self->ui->has_host && self->ui->host.get_clipboard_text != NULL) {
                    LnvStrBuf sb;
                    lnv_strbuf_init(&sb, self->ui->alloc);
                    if (self->ui->host.get_clipboard_text(self->ui->host.user, &sb) == LNV_OK && sb.len > 0u) {
                        (void)lnv_wtf_replace_range_(self, lo, hi, sb.data, sb.len, true, LNV_WTF_EDIT_OTHER);
                    }
                    lnv_strbuf_destroy(&sb);
                }
                return true;
            }
            if ((k == (LnvKey)'z' || k == (LnvKey)'Z') && !shift && !read_only) {
                if (st->undo_pos > 0u) {
                    const LnvWtfUndoEntry_ *e = &st->undo[st->undo_pos - 1u];
                    size_t pos = e->pos;
                    size_t new_len = e->new_len;
                    size_t saved_c = e->before_caret;
                    size_t saved_a = e->before_anchor;
                    if (pos <= tlen && new_len <= tlen - pos) {
                        if (lnv_wtf_replace_range_(self, pos, pos + new_len, e->old_text, e->old_len, false,
                                                   LNV_WTF_EDIT_OTHER)) {
                            const LnvUiNode_ *n2 = lnv_ui_get_node_(self->ui, self->node);
                            st->undo_pos--;
                            st->undo_break = true;
                            if (n2 != NULL) {
                                size_t alen = 0u;
                                const char *atxt = lnv_wtf_str_(self->ui, n2, LNV_PROP_TEXT, &alen);
                                st->caret = lnv_wtf_clamp_utf8_boundary_(atxt, alen, saved_c);
                                st->anchor = lnv_wtf_clamp_utf8_boundary_(atxt, alen, saved_a);
                                lnv_wtf_update_ime_rect_(self);
                            }
                        }
                    } else {
                        lnv_wtf_undo_clear_(self->ui->alloc, st);
                    }
                }
                return true;
            }
            if (((k == (LnvKey)'z' || k == (LnvKey)'Z') && shift) || k == (LnvKey)'y' || k == (LnvKey)'Y') {
                if (!read_only && st->undo_pos < st->undo_count) {
                    const LnvWtfUndoEntry_ *e = &st->undo[st->undo_pos];
                    size_t pos = e->pos;
                    size_t old_len = e->old_len;
                    size_t saved_c = e->after_caret;
                    size_t saved_a = e->after_anchor;
                    if (pos <= tlen && old_len <= tlen - pos) {
                        if (lnv_wtf_replace_range_(self, pos, pos + old_len, e->new_text, e->new_len, false,
                                                   LNV_WTF_EDIT_OTHER)) {
                            const LnvUiNode_ *n2 = lnv_ui_get_node_(self->ui, self->node);
                            st->undo_pos++;
                            st->undo_break = true;
                            if (n2 != NULL) {
                                size_t alen = 0u;
                                const char *atxt = lnv_wtf_str_(self->ui, n2, LNV_PROP_TEXT, &alen);
                                st->caret = lnv_wtf_clamp_utf8_boundary_(atxt, alen, saved_c);
                                st->anchor = lnv_wtf_clamp_utf8_boundary_(atxt, alen, saved_a);
                                lnv_wtf_update_ime_rect_(self);
                            }
                        }
                    } else {
                        lnv_wtf_undo_clear_(self->ui->alloc, st);
                    }
                }
                return true;
            }
        }

        if (k == LNV_KEY_LEFT || k == LNV_KEY_RIGHT || k == LNV_KEY_HOME || k == LNV_KEY_END) {
            size_t next_c = st->caret;
            if (!shift && hi > lo && (k == LNV_KEY_LEFT || k == LNV_KEY_RIGHT)) {
                next_c = (k == LNV_KEY_LEFT) ? lo : hi;
            } else if (k == LNV_KEY_HOME) {
                next_c = 0u;
            } else if (k == LNV_KEY_END) {
                next_c = tlen;
            } else if (k == LNV_KEY_LEFT) {
                if (primary && !pwd) next_c = lnv_text_prev_word(txt, tlen, st->caret, NULL);
                else next_c = lnv_text_prev_grapheme(txt, tlen, st->caret);
            } else if (k == LNV_KEY_RIGHT) {
                if (primary && !pwd) next_c = lnv_text_next_word(txt, tlen, st->caret, NULL);
                else next_c = lnv_text_next_grapheme(txt, tlen, st->caret);
            }
            st->caret = next_c;
            if (!shift) st->anchor = next_c;
            st->caret_visible = true;
            lnv_wtf_arm_blink_(self);
            lnv_wtf_update_ime_rect_(self);
            lnv_uisem_notify_text_sel_(self->ui, self->node);
            lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
            return true;
        }

        if (k == LNV_KEY_BACKSPACE && !read_only) {
            if (hi > lo) {
                (void)lnv_wtf_replace_range_(self, lo, hi, NULL, 0u, true, LNV_WTF_EDIT_OTHER);
            } else if (st->caret > 0u) {
                size_t prev = (primary && !pwd) ? lnv_text_prev_word(txt, tlen, st->caret, NULL)
                                                : lnv_text_prev_grapheme(txt, tlen, st->caret);
                (void)lnv_wtf_replace_range_(self, prev, st->caret, NULL, 0u, true, LNV_WTF_EDIT_DELETE_BACK);
            }
            return true;
        }
        if (k == LNV_KEY_DELETE && !read_only) {
            if (hi > lo) {
                (void)lnv_wtf_replace_range_(self, lo, hi, NULL, 0u, true, LNV_WTF_EDIT_OTHER);
            } else if (st->caret < tlen) {
                size_t next = (primary && !pwd) ? lnv_text_next_word(txt, tlen, st->caret, NULL)
                                                : lnv_text_next_grapheme(txt, tlen, st->caret);
                (void)lnv_wtf_replace_range_(self, st->caret, next, NULL, 0u, true, LNV_WTF_EDIT_DELETE_FWD);
            }
            return true;
        }
        if (k == LNV_KEY_RETURN) {
            (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_SUBMIT, LNV_ROUTING_BUBBLE, NULL);
            return true;
        }
        if (k == LNV_KEY_ESCAPE && st->preedit_len > 0u) {
            st->preedit_len = 0u;
            lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
            return true;
        }
    }
    return false;
}

static void lnv_wtf_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL && lnv_wtf_bool_(self->ui, n, LNV_PROP_PASSWORD)) {
        /* Do not expose raw password plaintext through the semantic tree. */
        out->value_text = NULL;
    }
}

static LnvResult lnv_wtf_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextFieldState_ *st = (const LnvUiTextFieldState_ *)self->state;
    bool pwd;
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    pwd = lnv_wtf_bool_(self->ui, n, LNV_PROP_PASSWORD);
    if (pwd) {
        io_info->flags |= LNV_SEM_FLAG_IS_PASSWORD;
        io_info->base.value_text = NULL;
        io_info->text_sel_start = 0u;
        io_info->text_sel_end = 0u;
        io_info->has_text_selection = false;
    } else {
        size_t tlen = 0u;
        size_t lo = st->caret < st->anchor ? st->caret : st->anchor;
        size_t hi = st->caret > st->anchor ? st->caret : st->anchor;
        (void)lnv_wtf_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
        if (lo > tlen) lo = tlen;
        if (hi > tlen) hi = tlen;
        io_info->text_sel_start = (uint32_t)lo;
        io_info->text_sel_end = (uint32_t)hi;
        io_info->has_text_selection = true;
    }
    return LNV_OK;
}

static const LnvWidgetCallbacks lnv_cb_text_field_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), NULL, lnv_wtf_fini_, lnv_wtf_measure_, NULL,
    lnv_wtf_draw_, lnv_wtf_event_, lnv_wtf_semantics_, lnv_wtf_prop_changed_, NULL,
    NULL, lnv_wtf_sem_info_, NULL, NULL, NULL
};

LnvResult lnv_ui_register_widget_text_field(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_text_field_, &lnv_cb_text_field_,
                                             sizeof(LnvUiTextFieldState_), LNV_ALIGNOF(LnvUiTextFieldState_));
}
