/*
 * Lunivect UI - Phase 2 TextField widget (single-line Unicode grapheme editing, selection,
 * clipboard, undo/redo, password masking, inline IME composition, right-click context menu;
 * T2-UI-02 PR 3, RFC-0011; T5-UI-05 shared edit module, RFC-0023 §2.1).
 * SPDX-License-Identifier: MIT
 */
#include "widget_text_edit_common.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <string.h>

#define LNV_WTF_UNDO_MAX 64u

typedef struct LnvWtfUndoEntry_ {
    size_t pos;
    char *old_text;
    size_t old_len;
    size_t old_cap;
    char *new_text;
    size_t new_len;
    size_t new_cap;
    size_t before_caret;
    size_t before_anchor;
    size_t after_caret;
    size_t after_anchor;
    int64_t time_ns;
    LnvTeEditKind_ kind;
} LnvWtfUndoEntry_;

typedef struct LnvUiTextFieldState_ {
    LnvUiTextCache_ text_cache;
    LnvUiTextCache_ placeholder_cache;
    size_t caret;
    size_t anchor;
    LnvTextAffinity affinity;
    float scroll_x;

    /* Active IME composition preedit (shared helper). */
    LnvTePreedit_ preedit;

    /* Reusable scratch buffer for masked password or committed+preedit display text. */
    char *display_buf;
    size_t display_cap;

    /* Bounded undo/redo stack (freed on fini). */
    LnvWtfUndoEntry_ undo[LNV_WTF_UNDO_MAX];
    uint32_t undo_count;
    uint32_t undo_pos; /* next slot to write; redo entries live in [undo_pos, undo_count) */
    uint32_t undo_gen; /* bumped on clear/prop override so callbacks cannot wrap undo_pos (43#1) */

    /* Shared right-click Cut/Copy/Paste/Select All context menu. */
    LnvTeContextMenu_ ctx_menu;

    bool dragging;
    uint64_t drag_pointer_id;
    bool drag_finger;            /* dragging: it is one, not the mouse or a pen */
    LnvVec2 drag_last_pt;
    bool drag_scroll_armed;
    LnvTeDragUnit_ drag_unit;
    size_t drag_base_lo;
    size_t drag_base_hi;
    bool caret_visible;
    bool internal_text_write;
    bool undo_break;
    uint64_t ime_revision;
    uint32_t ime_mirror_origin;
    uint32_t ime_mirror_len;
    LnvTeImePart_ ime_part;
    LnvTeLate_ ime_late;
    bool in_ime_replace;
} LnvUiTextFieldState_;

/* ==== Password Offset Mapping & Display Text Helpers ========================================= */

static size_t lnv_wtf_raw_to_masked_byte_(const char *s, size_t len, size_t raw_off)
{
    if (raw_off > len) raw_off = len;
    return (size_t)lnv_te_count_cps_(s, raw_off) * 3u;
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

static const char *lnv_wtf_build_display_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextFieldState_ *st,
                                          size_t *out_len)
{
    size_t tlen = 0u;
    const char *txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
    bool pwd = lnv_te_prop_bool_(ui, n, LNV_PROP_PASSWORD);

    if (st->preedit.len == 0u && !pwd) {
        *out_len = tlen;
        return txt;
    }

    if (pwd) {
        uint32_t cps = lnv_te_count_cps_(txt, tlen) +
                       lnv_te_count_cps_(st->preedit.text != NULL ? st->preedit.text : "", st->preedit.len);
        size_t bytes = (size_t)cps * 3u;
        uint32_t i;
        if (!lnv_te_reserve_buf_(ui->alloc, &st->display_buf, &st->display_cap, bytes + 1u)) {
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

    {
        size_t sel_lo, sel_hi, tail_len, total;
        lnv_te_selection_bounds_(st->caret, st->anchor, &sel_lo, &sel_hi);
        if (sel_lo > tlen) sel_lo = tlen;
        if (sel_hi > tlen) sel_hi = tlen;
        tail_len = tlen - sel_hi;
        total = sel_lo + st->preedit.len + tail_len;
        if (!lnv_te_reserve_buf_(ui->alloc, &st->display_buf, &st->display_cap, total + 1u)) {
            *out_len = tlen;
            return txt;
        }
        if (sel_lo > 0u) memcpy(st->display_buf, txt, sel_lo);
        if (st->preedit.len > 0u && st->preedit.text != NULL) {
            memcpy(st->display_buf + sel_lo, st->preedit.text, st->preedit.len);
        }
        if (tail_len > 0u) memcpy(st->display_buf + sel_lo + st->preedit.len, txt + sel_hi, tail_len);
        st->display_buf[total] = '\0';
        *out_len = total;
        return st->display_buf;
    }
}

static size_t lnv_wtf_visual_caret_byte_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextFieldState_ *st)
{
    size_t tlen = 0u;
    const char *txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
    bool pwd = lnv_te_prop_bool_(ui, n, LNV_PROP_PASSWORD);
    size_t base = st->caret <= tlen ? st->caret : tlen;
    if (st->preedit.len > 0u) {
        size_t sel_lo, sel_hi, p_off;
        lnv_te_selection_bounds_(st->caret, st->anchor, &sel_lo, &sel_hi);
        (void)sel_hi;
        p_off = (st->preedit.cursor >= 0 && (size_t)st->preedit.cursor <= st->preedit.len)
                    ? (size_t)st->preedit.cursor
                    : st->preedit.len;
        if (sel_lo > tlen) sel_lo = tlen;
        if (pwd) {
            return lnv_wtf_raw_to_masked_byte_(txt, tlen, sel_lo) +
                   lnv_wtf_raw_to_masked_byte_(st->preedit.text != NULL ? st->preedit.text : "",
                                               st->preedit.len, p_off);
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
    {
        float fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
        size_t tlen = 0u;
        const char *txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
        size_t clamped = vis_byte <= tlen ? vis_byte : tlen;
        return (float)lnv_te_count_cps_(txt, clamped) * lnv_w_headless_advance_(ui, n, fs);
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

static LnvMeasureResult lnv_wtf_sync_text_cache_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextFieldState_ *st)
{
    size_t dlen = 0u;
    const char *disp = lnv_wtf_build_display_(ui, n, st, &dlen);
    LnvMeasureResult tm;
    tm.size = lnv_vec2(0.0f, 0.0f);
    tm.baseline = NAN;
    if (dlen > 0u) {
        LnvUiTextParams_ tp;
        memset(&tp, 0, sizeof(tp));
        tp.text = disp;
        tp.text_len = dlen;
        tp.max_width = INFINITY;
        tp.max_lines = 1u;
        tp.wrap = 0u;
        tm = lnv_w_text_cache_measure_(ui, n, &st->text_cache, &tp);
    } else if (st->text_cache.layout != NULL) {
        lnv_w_text_cache_fini_(ui, &st->text_cache);
    }
    return tm;
}

static LnvRect lnv_wtf_compute_caret_rect_(const LnvWidgetSelf *self, const LnvUiNode_ *n,
                                           LnvUiTextFieldState_ *st)
{
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    size_t vb;
    float cx;
    /* Refresh text_cache before measuring caret_x so edits/preedit changes never query a stale layout (KI-2163). */
    (void)lnv_wtf_sync_text_cache_(self->ui, n, st);
    lnv_wtf_ensure_caret_visible_(self->ui, n, st);
    vb = lnv_wtf_visual_caret_byte_(self->ui, n, st);
    cx = lnv_wtf_caret_x_(self->ui, n, st, vb) - st->scroll_x;
    return lnv_rect(cr.x + cx, cr.y, 1.5f, fmaxf(cr.h, 16.0f));
}

static uint32_t lnv_wtf_enum_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop, uint32_t most)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop);
    LnvValue v;
    if (pe == NULL) return 0u;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_ENUM && v.u.bits <= most ? (uint32_t)v.u.bits : 0u;
}

/* What kind of keyboard the field wants. */
static LnvTextInputConfig lnv_wtf_ime_config_(const LnvUi *ui, const LnvUiNode_ *n)
{
    static const uint8_t kind[] = { LNV_TEXT_INPUT_DEFAULT, LNV_TEXT_INPUT_EMAIL, LNV_TEXT_INPUT_URL,
                                    LNV_TEXT_INPUT_NUMBER, LNV_TEXT_INPUT_DECIMAL, LNV_TEXT_INPUT_SEARCH };
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    cfg.enabled = true;
    cfg.kind = lnv_te_prop_bool_(ui, n, LNV_PROP_PASSWORD) ? LNV_TEXT_INPUT_PASSWORD
                                                           : kind[lnv_wtf_enum_(ui, n, LNV_PROP_KEYBOARD, LNV_PROP_KEYBOARD_SEARCH)];
    cfg.action = lnv_wtf_enum_(ui, n, LNV_PROP_ENTER_KEY, LNV_TEXT_ACTION_GO);      /* the same words in the same order */
    cfg.autocorrect = cfg.kind != LNV_TEXT_INPUT_PASSWORD && lnv_te_prop_bool_(ui, n, LNV_PROP_AUTOCORRECT);
    return cfg;
}

/* Caret-only update: keeps current revision and sends no mirror payload (RFC-0025 §5.2). */
static void lnv_wtf_update_ime_caret_only_(const LnvWidgetSelf *self)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect caret_r;
    if (st == NULL || n == NULL) return;
    if ((n->states & LNV_STATE_FOCUSED) == 0u || lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY)) return;
    caret_r = lnv_wtf_compute_caret_rect_(self, n, st);
    if (self->ui->host.set_text_input_ex != NULL) {
        LnvTextInputConfig cfg = lnv_wtf_ime_config_(self->ui, n);
        cfg.caret_dip = caret_r;
        cfg.mirror_utf8 = NULL;
        cfg.mirror_len = 0u;
        cfg.mirror_origin_byte = st->ime_mirror_origin;
        cfg.selection_start = 0u;
        cfg.selection_end = 0u;
        cfg.composing_start = -1;
        cfg.composing_end = -1;
        cfg.revision = st->ime_revision;
        lnv_widget_set_text_input_ex(self, &cfg);
    } else {
        lnv_widget_set_text_input(self, true, caret_r);
    }
}

static void lnv_wtf_update_ime_rect_(const LnvWidgetSelf *self)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect caret_r;
    if (st == NULL || n == NULL) return;
    if ((n->states & LNV_STATE_FOCUSED) == 0u || lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY)) return;
    caret_r = lnv_wtf_compute_caret_rect_(self, n, st);
    if (self->ui->host.set_text_input_ex != NULL) {
        char mirror_buf[(LNV_TEXT_INPUT_MAX_MIRROR_BYTES * 3u) / 4u + 1u];      /* the rest is room for what is typed */
        size_t tlen = 0u, lo, hi;
        const char *txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
        bool pwd = lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD);
        uint32_t origin = 0u, ms = 0u, me = 0u, mlen;
        LnvTextInputConfig cfg = lnv_wtf_ime_config_(self->ui, n);
        lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
        mlen = lnv_te_build_mirror_utf8_(txt, tlen, lo, hi, pwd,
                                         mirror_buf, sizeof(mirror_buf),
                                         &origin, &ms, &me);
        st->ime_revision++;
        st->ime_part.due = false;
        st->ime_part.was_revision = 0u;
        st->ime_mirror_origin = origin;
        st->ime_mirror_len = mlen;
        cfg.caret_dip = caret_r;
        cfg.mirror_utf8 = mirror_buf;
        cfg.mirror_len = mlen;
        cfg.mirror_origin_byte = origin;
        cfg.selection_start = ms;
        cfg.selection_end = me;
        cfg.revision = st->ime_revision;
        lnv_te_late_told_(&st->ime_late, pwd ? txt : NULL, &cfg);
        lnv_widget_set_text_input_ex(self, &cfg);
    } else {
        lnv_widget_set_text_input(self, true, caret_r);
    }
}

/* The keyboard gets another part of the text, or this one again. What it still writes about the part of that revision is good. */
static void lnv_wtf_move_ime_part_(const LnvWidgetSelf *self, uint64_t revision, uint32_t origin, uint32_t len)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    lnv_wtf_update_ime_rect_(self);
    st->ime_part.was_revision = revision;
    st->ime_part.was_origin = origin;
    st->ime_part.was_len = len;
}

/* ==== Undo / Redo Range-Delta Stack ========================================================== */

static void lnv_wtf_undo_free_entry_(const LnvAllocator *alloc, LnvWtfUndoEntry_ *e)
{
    if (e->old_text != NULL) {
        lnv_free(alloc, e->old_text, e->old_cap, 1u);
        e->old_text = NULL;
    }
    if (e->new_text != NULL) {
        lnv_free(alloc, e->new_text, e->new_cap, 1u);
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
    st->undo_gen++;
}

static void lnv_wtf_undo_commit_owned_(LnvUi *ui, LnvUiTextFieldState_ *st, size_t pos, char *old_owned, size_t old_len,
                                       char *new_owned, size_t new_len, size_t before_caret, size_t before_anchor,
                                       size_t after_caret, size_t after_anchor, LnvTeEditKind_ kind)
{
    uint32_t i;
    int64_t now_ns = ui->has_frame ? ui->frame.time_ns : 0;

    for (i = st->undo_pos; i < st->undo_count; ++i) {
        lnv_wtf_undo_free_entry_(ui->alloc, &st->undo[i]);
    }
    st->undo_count = st->undo_pos;

    if (st->undo_pos > 0u) {
        LnvWtfUndoEntry_ *prev = &st->undo[st->undo_pos - 1u];
        if (lnv_te_can_coalesce_(st->undo_break, prev->kind, prev->time_ns,
                                 prev->pos, prev->old_len, prev->new_len,
                                 kind, now_ns, pos, old_len, new_len)) {
            if (kind == LNV_TE_EDIT_INSERT) {
                size_t tot = 0u;
                if (!lnv_add_overflow_size(prev->new_len, new_len, &tot) && tot < SIZE_MAX) {
                    char *nb = (char *)lnv_realloc(ui->alloc, prev->new_text,
                                                   prev->new_cap, tot + 1u, 1u);
                    if (nb != NULL) {
                        if (new_len > 0u) memcpy(nb + prev->new_len, new_owned, new_len);
                        nb[tot] = '\0';
                        prev->new_text = nb;
                        prev->new_len = tot;
                        prev->new_cap = tot + 1u;
                        prev->after_caret = after_caret;
                        prev->after_anchor = after_anchor;
                        prev->time_ns = now_ns;
                        if (old_owned != NULL) lnv_free(ui->alloc, old_owned, old_len + 1u, 1u);
                        if (new_owned != NULL) lnv_free(ui->alloc, new_owned, new_len + 1u, 1u);
                        st->undo_gen++;
                        return;
                    }
                }
            } else if (kind == LNV_TE_EDIT_DELETE_BACK) {
                size_t tot = 0u;
                if (!lnv_add_overflow_size(prev->old_len, old_len, &tot) && tot < SIZE_MAX) {
                    char *nb = (char *)lnv_alloc(ui->alloc, tot + 1u, 1u);
                    if (nb != NULL) {
                        if (old_len > 0u) memcpy(nb, old_owned, old_len);
                        if (prev->old_len > 0u && prev->old_text != NULL) {
                            memcpy(nb + old_len, prev->old_text, prev->old_len);
                        }
                        nb[tot] = '\0';
                        if (prev->old_text != NULL) lnv_free(ui->alloc, prev->old_text, prev->old_cap, 1u);
                        prev->pos = pos;
                        prev->old_text = nb;
                        prev->old_len = tot;
                        prev->old_cap = tot + 1u;
                        prev->after_caret = after_caret;
                        prev->after_anchor = after_anchor;
                        prev->time_ns = now_ns;
                        if (old_owned != NULL) lnv_free(ui->alloc, old_owned, old_len + 1u, 1u);
                        if (new_owned != NULL) lnv_free(ui->alloc, new_owned, new_len + 1u, 1u);
                        st->undo_gen++;
                        return;
                    }
                }
            } else if (kind == LNV_TE_EDIT_DELETE_FWD) {
                size_t tot = 0u;
                if (!lnv_add_overflow_size(prev->old_len, old_len, &tot) && tot < SIZE_MAX) {
                    char *nb = (char *)lnv_realloc(ui->alloc, prev->old_text,
                                                   prev->old_cap, tot + 1u, 1u);
                    if (nb != NULL) {
                        if (old_len > 0u) memcpy(nb + prev->old_len, old_owned, old_len);
                        nb[tot] = '\0';
                        prev->old_text = nb;
                        prev->old_len = tot;
                        prev->old_cap = tot + 1u;
                        prev->after_caret = after_caret;
                        prev->after_anchor = after_anchor;
                        prev->time_ns = now_ns;
                        if (old_owned != NULL) lnv_free(ui->alloc, old_owned, old_len + 1u, 1u);
                        if (new_owned != NULL) lnv_free(ui->alloc, new_owned, new_len + 1u, 1u);
                        st->undo_gen++;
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
    st->undo[st->undo_pos].old_cap = old_owned != NULL ? old_len + 1u : 0u;
    st->undo[st->undo_pos].new_text = new_owned;
    st->undo[st->undo_pos].new_len = new_len;
    st->undo[st->undo_pos].new_cap = new_owned != NULL ? new_len + 1u : 0u;
    st->undo[st->undo_pos].before_caret = before_caret;
    st->undo[st->undo_pos].before_anchor = before_anchor;
    st->undo[st->undo_pos].after_caret = after_caret;
    st->undo[st->undo_pos].after_anchor = after_anchor;
    st->undo[st->undo_pos].time_ns = now_ns;
    st->undo[st->undo_pos].kind = kind;
    st->undo_pos++;
    st->undo_count = st->undo_pos;
    st->undo_break = false;
    st->undo_gen++;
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
    if (lnv_ui_get_node_(ui, node) == NULL) return;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
}

/* Not LNV_OK: nothing has changed. */
static LnvResult lnv_wtf_replace_range_ex_(const LnvWidgetSelf *self, size_t start, size_t end, const char *ins,
                                           size_t ins_len, bool record_undo, LnvTeEditKind_ edit_kind,
                                           size_t *out_clean_len, bool *out_noop_clamped)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    size_t cur_len = 0u;
    const char *cur;
    int32_t max_len;
    char *clean = NULL;
    size_t clean_len = 0u;
    char *next_buf = NULL;
    char *old_copy = NULL;
    char *undo_old = NULL;
    char *undo_new = NULL;
    size_t del_len, next_len;
    size_t old_caret, old_anchor;
    bool read_only;
    LnvResult sr;

    if (out_noop_clamped != NULL) *out_noop_clamped = false;
    if (st == NULL || n == NULL || (edit_kind != LNV_TE_EDIT_BACK && lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY))) return LNV_ERR_PRECONDITION;
    cur = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &cur_len);
    /* Code points, no more: undo and input methods take a mark away from the letter that it was typed after. */
    start = lnv_te_clamp_utf8_boundary_(cur, cur_len, start);
    end = lnv_te_clamp_utf8_boundary_(cur, cur_len, end);
    if (start > end) {
        size_t sw = start;
        start = end;
        end = sw;
    }
    del_len = end - start;

    /* What only changes places does not make the text longer, also when that is undone: a maxLength that is smaller by now takes
     * nothing away from it. */
    max_len = edit_kind >= LNV_TE_EDIT_MOVE ? 0 : lnv_te_prop_int_(self->ui, n, LNV_PROP_MAX_LENGTH, 0);
    if (ins != NULL && ins_len > 0u) {
        uint32_t kept_cps = lnv_te_count_cps_(cur, start) + lnv_te_count_cps_(cur + end, cur_len - end);
        uint32_t allowed_cps = (max_len > 0) ? ((kept_cps < (uint32_t)max_len) ? ((uint32_t)max_len - kept_cps) : 0u)
                                             : 0u;
        if (max_len > 0 && kept_cps >= (uint32_t)max_len) {
            clean_len = 0u;
        } else {
            sr = lnv_te_sanitize_utf8_alloc_(self->ui->alloc, ins, ins_len, allowed_cps, LNV_UI_MAX_STRING_BYTES,
                                             edit_kind < LNV_TE_EDIT_MOVE, &clean, &clean_len);
            if (sr != LNV_OK) return sr;
        }
    }

    if (start == end && clean_len == 0u) {
        if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
        if (out_noop_clamped != NULL) *out_noop_clamped = true;
        if (out_clean_len != NULL) *out_clean_len = 0u;
        return LNV_ERR_PRECONDITION;
    }

    if (lnv_add_overflow_size(start, clean_len, &next_len) ||
        lnv_add_overflow_size(next_len, cur_len - end, &next_len) || next_len == SIZE_MAX) {
        if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    next_buf = (char *)lnv_alloc(self->ui->alloc, next_len + 1u, 1u);
    if (next_buf == NULL) {
        if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (start > 0u) memcpy(next_buf, cur, start);
    if (clean_len > 0u) memcpy(next_buf + start, clean, clean_len);
    if (cur_len > end) memcpy(next_buf + start + clean_len, cur + end, cur_len - end);
    next_buf[next_len] = '\0';

    old_copy = (char *)lnv_alloc(self->ui->alloc, cur_len + 1u, 1u);
    if (old_copy == NULL) {
        lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
        if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (cur_len > 0u) memcpy(old_copy, cur, cur_len);
    old_copy[cur_len] = '\0';

    if (record_undo) {
        if (del_len > 0u) {
            undo_old = (char *)lnv_alloc(self->ui->alloc, del_len + 1u, 1u);
            if (undo_old == NULL) {
                lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
                lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
                if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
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
                if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(undo_new, clean, clean_len);
            undo_new[clean_len] = '\0';
        }
    }

    old_caret = st->caret;
    old_anchor = st->anchor;
    read_only = lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY);
    {
        const uint32_t gen_before = st->undo_gen;
        st->internal_text_write = true;
        sr = lnv_node_set_string_n(self->ui, self->node, LNV_PROP_TEXT, next_buf, next_len);
        {
            LnvUiNode_ *n2 = lnv_ui_get_node_(self->ui, self->node);
            if (n2 == NULL || n2->widget_state == NULL) {
                if (undo_old != NULL) lnv_free(self->ui->alloc, undo_old, del_len + 1u, 1u);
                if (undo_new != NULL) lnv_free(self->ui->alloc, undo_new, clean_len + 1u, 1u);
                lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
                lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
                if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
                return sr;
            }
            st = (LnvUiTextFieldState_ *)n2->widget_state;
            st->internal_text_write = false;
        }
        if (sr != LNV_OK) {
            if (undo_old != NULL) lnv_free(self->ui->alloc, undo_old, del_len + 1u, 1u);
            if (undo_new != NULL) lnv_free(self->ui->alloc, undo_new, clean_len + 1u, 1u);
            lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
            lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
            if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
            return sr;
        }
        /* Two-way model->set synchronously overwrote LNV_PROP_TEXT: keep its text, clamped caret, and cleared undo (KI-2108). */
        if (st->undo_gen != gen_before) {
            const LnvUiNode_ *n2 = lnv_ui_get_node_(self->ui, self->node);
            size_t cur_nlen = 0u;
            const char *cur_ntxt = n2 != NULL ? lnv_te_prop_str_(self->ui, n2, LNV_PROP_TEXT, &cur_nlen) : "";
            char stack_copy[128];
            char *heap_copy = NULL;
            const char *emit_ntxt = "";
            if (cur_nlen > 0u) {
                if (cur_nlen < sizeof(stack_copy)) {
                    memcpy(stack_copy, cur_ntxt, cur_nlen);
                    stack_copy[cur_nlen] = '\0';
                    emit_ntxt = stack_copy;
                } else {
                    heap_copy = (char *)lnv_alloc(self->ui->alloc, cur_nlen + 1u, 1u);
                    if (heap_copy != NULL) {
                        memcpy(heap_copy, cur_ntxt, cur_nlen);
                        heap_copy[cur_nlen] = '\0';
                        emit_ntxt = heap_copy;
                    }
                }
            }
            if (undo_old != NULL) lnv_free(self->ui->alloc, undo_old, del_len + 1u, 1u);
            if (undo_new != NULL) lnv_free(self->ui->alloc, undo_new, clean_len + 1u, 1u);
            /* Copy out of the string pool so a listener rewriting LNV_PROP_TEXT cannot free new_value mid-dispatch. */
            if (cur_nlen == 0u || cur_nlen < sizeof(stack_copy) || heap_copy != NULL) {
                lnv_wtf_emit_text_change_(self->ui, self->node, old_copy, cur_len, emit_ntxt, cur_nlen);
            }
            if (heap_copy != NULL) lnv_free(self->ui->alloc, heap_copy, cur_nlen + 1u, 1u);
            lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
            lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
            if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
            if (out_clean_len != NULL) *out_clean_len = clean_len;
            return (cur_nlen >= sizeof(stack_copy) && heap_copy == NULL) ? LNV_ERR_OUT_OF_MEMORY : LNV_OK;
        }
    }

    st->caret = start + clean_len;
    st->anchor = st->caret;
    st->drag_base_lo = st->caret;
    st->drag_base_hi = st->caret;
    st->dragging = false;
    st->drag_scroll_armed = false;
    lnv_uisem_notify_text_sel_(self->ui, self->node);
    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    st->caret_visible = true;
    if (record_undo) {
        lnv_wtf_undo_commit_owned_(self->ui, st, start, undo_old, del_len, undo_new, clean_len, old_caret, old_anchor,
                                   st->caret, st->anchor, edit_kind);
    }
    lnv_te_arm_blink_(self, read_only);
    if (!st->in_ime_replace) {
        lnv_te_late_other_(&st->ime_late);
        lnv_wtf_update_ime_rect_(self);
    }
    lnv_wtf_emit_text_change_(self->ui, self->node, old_copy, cur_len, next_buf, next_len);

    lnv_free(self->ui->alloc, old_copy, cur_len + 1u, 1u);
    lnv_free(self->ui->alloc, next_buf, next_len + 1u, 1u);
    if (clean != NULL) lnv_free(self->ui->alloc, clean, clean_len + 1u, 1u);
    if (out_clean_len != NULL) *out_clean_len = clean_len;
    return LNV_OK;
}

static bool lnv_wtf_replace_range_(const LnvWidgetSelf *self, size_t start, size_t end, const char *ins, size_t ins_len,
                                   bool record_undo, LnvTeEditKind_ edit_kind)
{
    return lnv_wtf_replace_range_ex_(self, start, end, ins, ins_len, record_undo, edit_kind, NULL, NULL) == LNV_OK;
}

static void lnv_wtf_menu_action_(LnvUi *ui, LnvNode owner, LnvTeMenuAction_ action)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, owner);
    LnvUiTextFieldState_ *st;
    LnvWidgetSelf self;
    size_t tlen = 0u, lo, hi;
    const char *txt;
    bool pwd, read_only;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_FIELD || n->widget_state == NULL) return;
    st = (LnvUiTextFieldState_ *)n->widget_state;
    if (lnv_te_is_disabled_(n)) return;
    self.ui = ui;
    self.node = owner;
    self.state = st;
    txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
    pwd = lnv_te_prop_bool_(ui, n, LNV_PROP_PASSWORD);
    read_only = lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY);
    lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
    if (lo > tlen) lo = tlen;
    if (hi > tlen) hi = tlen;

    if (action == LNV_TE_MENU_SELECT_ALL) {
        st->anchor = 0u;
        st->caret = tlen;
        lnv_uisem_notify_text_sel_(ui, owner);
        lnv_wtf_update_ime_rect_(&self);
        lnv_ui_mark_node_dirty_handle_(ui, owner, LNV_UI_DIRTY_RENDER);
    } else if (action == LNV_TE_MENU_COPY && hi > lo && !pwd) {
        lnv_te_clipboard_copy_(ui, txt + lo, hi - lo);
    } else if (action == LNV_TE_MENU_CUT && hi > lo && !pwd && !read_only) {
        lnv_te_clipboard_copy_(ui, txt + lo, hi - lo);
        (void)lnv_wtf_replace_range_(&self, lo, hi, NULL, 0u, true, LNV_TE_EDIT_OTHER);
    } else if (action == LNV_TE_MENU_PASTE && !read_only) {
        LnvStrBuf sb;
        lnv_strbuf_init(&sb, ui->alloc);
        if (lnv_te_clipboard_paste_(ui, &sb)) {
            (void)lnv_wtf_replace_range_(&self, lo, hi, sb.data, sb.len, true, LNV_TE_EDIT_OTHER);
        }
        lnv_strbuf_destroy(&sb);
    }
}

static size_t lnv_wtf_hit_test_byte_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiTextFieldState_ *st,
                                     LnvVec2 local_pt)
{
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    size_t tlen = 0u;
    const char *txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
    bool pwd = lnv_te_prop_bool_(ui, n, LNV_PROP_PASSWORD);
    float lx = local_pt.x - cr.x + st->scroll_x;
    float ly = fmaxf(0.0f, local_pt.y - cr.y);

    if (st->text_cache.layout != NULL) {
        LnvTextPosition pos;
        (void)lnv_text_layout_hit_test(st->text_cache.layout, lnv_vec2(lx, ly), &pos);
        if (pwd) return lnv_te_clamp_grapheme_boundary_(txt, tlen, lnv_wtf_masked_to_raw_byte_(txt, tlen, pos.offset));
        return lnv_te_clamp_grapheme_boundary_(txt, tlen, pos.offset);
    }
    {
        float fs = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;
        double cw = (double)lnv_w_headless_advance_(ui, n, fs);
        uint32_t idx = (lx <= 0.0f || !(cw > 0.0) || !isfinite(cw))
                           ? 0u
                           : lnv_w_clamp_u32_d_(floor((double)lx / cw + 0.5), UINT32_MAX);
        size_t off = 0u;
        uint32_t i = 0u;
        while (off < tlen && i < idx) {
            off = lnv_te_next_grapheme_crlf_(txt, tlen, off);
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
    lnv_te_ctx_menu_fini_(self->ui, &st->ctx_menu);
    lnv_w_text_cache_fini_(self->ui, &st->text_cache);
    lnv_w_text_cache_fini_(self->ui, &st->placeholder_cache);
    lnv_te_preedit_fini_(self->ui->alloc, &st->preedit);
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
    if (prop == LNV_PROP_TEXT) {
        size_t tlen = 0u;
        const char *txt;
        if (st->internal_text_write) {
            st->internal_text_write = false;
            return;
        }
        txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
        lnv_te_preedit_clear_(&st->preedit);
        st->caret = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->caret);
        st->anchor = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->anchor);
        st->drag_base_lo = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->drag_base_lo);
        st->drag_base_hi = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->drag_base_hi);
        st->dragging = false;
        st->drag_scroll_armed = false;
        lnv_wtf_undo_clear_(self->ui->alloc, st);
        st->undo_gen++;
        lnv_te_late_other_(&st->ime_late);
        if (self->ui->focused_node.id == self->node.id) {
            self->ui->focus_edit_version++;
            lnv_wtf_update_ime_rect_(self);
        }
    } else if ((prop == LNV_PROP_KEYBOARD || prop == LNV_PROP_ENTER_KEY || prop == LNV_PROP_AUTOCORRECT || prop == LNV_PROP_PASSWORD) &&
               self->ui->focused_node.id == self->node.id) {
        if (prop == LNV_PROP_PASSWORD) memset(&st->ime_late, 0, sizeof(st->ime_late));      /* it counts in another way */
        lnv_wtf_update_ime_rect_(self);            /* another keyboard, and a password is not to be in the hands of this one */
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

    {
        LnvMeasureResult tm = lnv_wtf_sync_text_cache_(self->ui, n, st);
        if (tm.size.y > line_h) line_h = tm.size.y;
        m.baseline = tm.baseline;
    }

    {
        size_t plen = 0u;
        const char *ph = lnv_te_prop_str_(self->ui, n, LNV_PROP_PLACEHOLDER, &plen);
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
    bool focused, disabled, pwd, read_only;

    if (st == NULL || n == NULL || bounds.w <= 0.0f || bounds.h <= 0.0f) return;
    cr = lnv_w_content_rect_(n, bounds);
    radii = lnv_w_node_radii_(self->ui, n);
    txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
    focused = (n->states & LNV_STATE_FOCUSED) != 0u;
    disabled = lnv_te_is_disabled_(n);
    pwd = lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD);
    read_only = lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY);

    if (read_only && !disabled && !lnv_w_has_local_or_binding_(n, LNV_PROP_BACKGROUND) &&
        bounds.w > 2.0f && bounds.h > 2.0f) {
        LnvColor8 ro_bg = lnv_w_theme_color_(self->ui, n, "color.surfaceSubtle", lnv_color8(238u, 241u, 246u, 255u));
        LnvPaint ro_p = lnv_paint_solid(lnv_w_color_with_alpha_(ro_bg, 0.72f));
        LnvRect ir = lnv_rect(bounds.x + 1.0f, bounds.y + 1.0f, bounds.w - 2.0f, bounds.h - 2.0f);
        LnvCornerRadii irad;
        irad.top_left = fmaxf(0.0f, radii.top_left - 1.0f);
        irad.top_right = fmaxf(0.0f, radii.top_right - 1.0f);
        irad.bottom_right = fmaxf(0.0f, radii.bottom_right - 1.0f);
        irad.bottom_left = fmaxf(0.0f, radii.bottom_left - 1.0f);
        lnv_canvas_fill_rounded_rect(canvas, ir, irad, &ro_p);
    }

    if (cr.w > 0.0f && cr.h > 0.0f) {
        if ((n->states & LNV_STATE_DROP_TARGET) == 0u) lnv_wtf_ensure_caret_visible_(self->ui, n, st);
        lnv_uidraw_push_clip_rect_(self->ui, canvas, cr);

        if (tlen == 0u && st->preedit.len == 0u) {
            if (st->placeholder_cache.layout != NULL) {
                float py = cr.y + (cr.h - st->placeholder_cache.measured_h) * 0.5f;
                LnvColor8 pc = lnv_w_theme_color_(self->ui, n, "color.textMuted",
                                                  lnv_color8(89u, 99u, 112u, 255u));
                lnv_w_text_cache_draw_in_(self->ui, canvas, &st->placeholder_cache, lnv_rect(cr.x, py, cr.w, st->placeholder_cache.measured_h), pc);
            }
        } else {
            float ty = cr.y + (cr.h - st->text_cache.measured_h) * 0.5f;
            LnvVec2 origin = lnv_vec2(cr.x - st->scroll_x, ty);

            if (st->preedit.len == 0u && st->caret != st->anchor && st->text_cache.layout != NULL) {
                size_t lo, hi, vlo, vhi;
                LnvRect srects[8];
                uint32_t sc, i;
                LnvColor8 ac;
                LnvPaint sp;
                lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
                vlo = pwd ? lnv_wtf_raw_to_masked_byte_(txt, tlen, lo) : lo;
                vhi = pwd ? lnv_wtf_raw_to_masked_byte_(txt, tlen, hi) : hi;
                sc = lnv_text_layout_selection_rects(st->text_cache.layout, vlo, vhi, srects, 8u);
                ac = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(37u, 99u, 235u, 255u));
                sp = lnv_paint_solid(lnv_w_color_with_alpha_(ac, focused ? 0.28f : 0.14f));
                if (sc > 8u) sc = 8u;
                for (i = 0u; i < sc; ++i) {
                    LnvRect sr = srects[i];
                    sr.x += origin.x;
                    sr.y += origin.y;
                    lnv_canvas_fill_rect(canvas, sr, &sp);
                }
            }

            if (st->text_cache.layout != NULL) {
                LnvColor8 fg = disabled
                                   ? lnv_w_theme_color_(self->ui, n, "color.textDisabled",
                                                        lnv_color8(154u, 164u, 178u, 255u))
                                   : lnv_w_effective_fg_(self->ui, n);
                lnv_w_text_cache_draw_(self->ui, canvas, &st->text_cache, origin, cr, false, fg);
            }

            if (st->preedit.len > 0u && st->text_cache.layout != NULL && !pwd) {
                size_t sel_lo, sel_hi;
                lnv_te_selection_bounds_(st->caret, st->anchor, &sel_lo, &sel_hi);
                (void)sel_hi;
                lnv_te_draw_preedit_underline_(canvas, st->text_cache.layout, origin, sel_lo, &st->preedit,
                                               lnv_w_effective_fg_(self->ui, n));
            }
        }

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

    {
        const LnvUiNode_ *pn = n->parent.id != 0u ? lnv_ui_get_node_(self->ui, n->parent) : NULL;
        if (pn == NULL || pn->widget_id != LNV_WIDGET_COMBO_BOX) {
            lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, radii);
        }
    }
}

/* Return. What the key says it does it does, unless the application has done something else. */
static void lnv_wtf_submit_(const LnvWidgetSelf *self)
{
    LnvUi *ui = self->ui;
    const LnvNode node = self->node;
    const uint32_t key = lnv_wtf_enum_(ui, lnv_ui_get_node_(ui, node), LNV_PROP_ENTER_KEY, LNV_TEXT_ACTION_GO);
    if (lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_SUBMIT, LNV_ROUTING_BUBBLE, NULL)) return;
    if (ui->focused_node.id != node.id) return;
    if (key == LNV_TEXT_ACTION_NEXT) {
        (void)lnv_ui_move_focus(ui, LNV_FOCUS_NEXT);
    } else if (key == LNV_TEXT_ACTION_DONE && ui->safe_insets.ime_visible) {
        LnvNode none;
        none.id = 0u;
        (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
    }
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
        read_only = lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY);
        if (lnv_te_ime_part_idle_(self, &st->ime_part)) lnv_wtf_move_ime_part_(self, st->ime_revision, st->ime_mirror_origin, st->ime_mirror_len);
        if (st->dragging && st->drag_scroll_armed && !lnv_te_is_disabled_(n)) {
            LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            bool out_l = st->drag_last_pt.x < cr.x;
            bool out_r = st->drag_last_pt.x > cr.x + cr.w;
            if (out_l || out_r) {
                float max_sx = 0.0f;
                size_t prev_c = st->caret, prev_a = st->anchor, hit_b, vlen;
                txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
                pwd = lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD);
                vlen = pwd ? lnv_wtf_raw_to_masked_byte_(txt, tlen, tlen) : tlen;
                if (vlen > 0u) {
                    float end_x = lnv_wtf_caret_x_(self->ui, n, st, vlen);
                    max_sx = fmaxf(0.0f, end_x - fmaxf(0.0f, cr.w - 2.0f));
                }
                if (out_l) st->scroll_x -= LNV_TE_DRAG_SCROLL_STEP_X;
                else st->scroll_x += LNV_TE_DRAG_SCROLL_STEP_X;
                if (st->scroll_x < 0.0f) st->scroll_x = 0.0f;
                if (st->scroll_x > max_sx) st->scroll_x = max_sx;
                hit_b = lnv_wtf_hit_test_byte_(self->ui, n, st, st->drag_last_pt);
                size_t blo = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->drag_base_lo);
                size_t bhi = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->drag_base_hi);
                if (blo > bhi) { size_t sw = blo; blo = bhi; bhi = sw; }
                st->drag_base_lo = blo;
                st->drag_base_hi = bhi;
                if (st->drag_unit == LNV_TE_DRAG_WORD && !pwd && tlen > 0u) {
                    size_t wlo = 0u, whi = 0u;
                    lnv_te_word_at_(txt, tlen, hit_b, &wlo, &whi);
                    lnv_te_drag_extend_(LNV_TE_DRAG_WORD, blo, bhi,
                                        wlo, whi, &st->anchor, &st->caret);
                } else if (st->drag_unit == LNV_TE_DRAG_LINE) {
                    lnv_te_drag_extend_(LNV_TE_DRAG_LINE, blo, bhi,
                                        0u, tlen, &st->anchor, &st->caret);
                } else {
                    st->caret = hit_b;
                }
                if (st->caret != prev_c || st->anchor != prev_a) lnv_uisem_notify_text_sel_(self->ui, self->node);
                lnv_wtf_update_ime_rect_(self);
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                if (self->ui->has_frame) {
                    lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, LNV_TE_DRAG_SCROLL_NS));
                }
                return true;
            }
            st->drag_scroll_armed = false;
        }
        if ((n->states & LNV_STATE_FOCUSED) != 0u && !read_only &&
            !lnv_te_is_disabled_(n) && !lnv_te_reduced_motion_(self->ui)) {
            st->caret_visible = !st->caret_visible;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            lnv_te_arm_blink_(self, read_only);
        }
        return true;
    }

    if (n == NULL || (lnv_te_is_disabled_(n) && ev->type != LNV_UI_EVENT_POINTER_CANCEL)) return false;
    txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
    read_only = lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY);
    pwd = lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD);

    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        st->caret_visible = true;
        lnv_te_arm_blink_(self, read_only);
        memset(&st->ime_late, 0, sizeof(st->ime_late));
        lnv_wtf_update_ime_rect_(self);
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return false;
    }
    if (ev->type == LNV_UI_EVENT_FOCUS_LOST) {
        st->caret_visible = false;
        st->dragging = false;
        st->drag_scroll_armed = false;
        if (st->preedit.len > 0u) {
            lnv_te_preedit_clear_(&st->preedit);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        }
        st->ime_revision++;
        lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return false;
    }

    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && ev->input != NULL &&
        ev->input->u.pointer.button == LNV_BUTTON_RIGHT) {
        LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
        LnvVec2 vp_pt = lnv_vec2(wb.x + ev->position.x, wb.y + ev->position.y);
        size_t lo, hi;
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return true;
        st = (LnvUiTextFieldState_ *)n->widget_state;
        txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
        st->caret = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->caret);
        st->anchor = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->anchor);
        lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
        (void)lnv_te_ctx_menu_open_(self->ui, self->node, &st->ctx_menu, vp_pt,
                                    hi > lo, !pwd, read_only, tlen > 0u, lnv_wtf_menu_action_);
        return true;
    }

    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && ev->input != NULL &&
        ev->input->u.pointer.button == LNV_BUTTON_LEFT) {
        size_t hit_b;
        uint32_t clicks = ev->input->u.pointer.clicks;
        LnvKeyMods pmods = ev->input->u.pointer.mods;
        uint64_t pid = ev->input->u.pointer.pointer_id;
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        n = lnv_ui_get_node_(self->ui, self->node);
        if (n == NULL || n->widget_state == NULL) return true;
        st = (LnvUiTextFieldState_ *)n->widget_state;
        txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
        hit_b = lnv_wtf_hit_test_byte_(self->ui, n, st, ev->position);
        hit_b = lnv_te_clamp_grapheme_boundary_(txt, tlen, hit_b);
        (void)lnv_node_capture_pointer(self->ui, self->node, pid);
        lnv_te_preedit_clear_(&st->preedit);
        st->dragging = true;
        st->drag_finger = ev->input->u.pointer.pointer_type == LNV_POINTER_TOUCH;
        st->drag_pointer_id = pid;
        st->drag_last_pt = ev->position;
        st->drag_scroll_armed = false;
        st->caret_visible = true;
        if (clicks >= 3u) {
            st->drag_unit = LNV_TE_DRAG_LINE;
            st->drag_base_lo = 0u;
            st->drag_base_hi = tlen;
            st->anchor = 0u;
            st->caret = tlen;
        } else if (clicks == 2u && !pwd && tlen > 0u) {
            lnv_te_word_at_(txt, tlen, hit_b, &st->drag_base_lo, &st->drag_base_hi);
            st->drag_unit = LNV_TE_DRAG_WORD;
            st->anchor = st->drag_base_lo;
            st->caret = st->drag_base_hi;
        } else {
            st->drag_unit = LNV_TE_DRAG_CHAR;
            st->caret = hit_b;
            if ((pmods & LNV_MOD_SHIFT) == 0u) st->anchor = hit_b;
        }
        st->undo_break = true;
        lnv_te_arm_blink_(self, lnv_te_prop_bool_(self->ui, n, LNV_PROP_READ_ONLY));
        lnv_wtf_update_ime_rect_(self);
        lnv_uisem_notify_text_sel_(self->ui, self->node);
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        return true;
    }
    if (ev->type == LNV_UI_EVENT_LONG_PRESS && st->dragging && st->drag_finger) { /* as in a TextArea */
        lnv_uitouch_keep_(self->ui, st->drag_pointer_id);
        if (st->drag_unit == LNV_TE_DRAG_CHAR && !pwd && tlen > 0u) {
            size_t at = lnv_te_clamp_grapheme_boundary_(txt, tlen, lnv_wtf_hit_test_byte_(self->ui, n, st, ev->position));
            lnv_te_word_at_(txt, tlen, at, &st->drag_base_lo, &st->drag_base_hi);
            st->drag_unit = LNV_TE_DRAG_WORD;
            st->anchor = st->drag_base_lo;
            st->caret = st->drag_base_hi;
            lnv_wtf_update_ime_rect_(self);
            lnv_uisem_notify_text_sel_(self->ui, self->node);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }
    if (ev->type == LNV_UI_EVENT_POINTER_MOVE && st->dragging) {
        if (ev->input == NULL || ev->input->u.pointer.pointer_id == st->drag_pointer_id) {
            LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            size_t prev_c = st->caret, prev_a = st->anchor;
            size_t hit_b = lnv_wtf_hit_test_byte_(self->ui, n, st, ev->position);
            st->drag_last_pt = ev->position;
            size_t blo = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->drag_base_lo);
            size_t bhi = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->drag_base_hi);
            if (blo > bhi) { size_t sw = blo; blo = bhi; bhi = sw; }
            st->drag_base_lo = blo;
            st->drag_base_hi = bhi;
            if (st->drag_unit == LNV_TE_DRAG_WORD && !pwd && tlen > 0u) {
                size_t wlo = 0u, whi = 0u;
                lnv_te_word_at_(txt, tlen, hit_b, &wlo, &whi);
                lnv_te_drag_extend_(LNV_TE_DRAG_WORD, blo, bhi,
                                    wlo, whi, &st->anchor, &st->caret);
            } else if (st->drag_unit == LNV_TE_DRAG_LINE) {
                lnv_te_drag_extend_(LNV_TE_DRAG_LINE, blo, bhi,
                                    0u, tlen, &st->anchor, &st->caret);
            } else {
                st->caret = hit_b;
            }
            if (st->caret != prev_c || st->anchor != prev_a) lnv_uisem_notify_text_sel_(self->ui, self->node);
            lnv_wtf_update_ime_rect_(self);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            if (ev->position.x < cr.x || ev->position.x > cr.x + cr.w) {
                st->drag_scroll_armed = true;
                if (self->ui->has_frame) {
                    lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, LNV_TE_DRAG_SCROLL_NS));
                }
            } else {
                st->drag_scroll_armed = false;
            }
            return true;
        }
    }
    if ((ev->type == LNV_UI_EVENT_POINTER_UP || ev->type == LNV_UI_EVENT_POINTER_CANCEL) && st->dragging) {
        if (ev->input == NULL || ev->input->u.pointer.pointer_id == st->drag_pointer_id) {
            st->dragging = false;
            st->drag_scroll_armed = false;
            (void)lnv_ui_release_pointer(self->ui, st->drag_pointer_id);
            return true;
        }
    }

    if (ev->type == LNV_UI_EVENT_TEXT_EDITING && ev->input != NULL) {
        if (read_only) return true;
        (void)lnv_te_preedit_set_(self->ui->alloc, &st->preedit,
                                  ev->input->u.editing.text,
                                  ev->input->u.editing.cursor,
                                  ev->input->u.editing.selection_length, true);
        st->caret_visible = true;
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        lnv_wtf_update_ime_rect_(self);
        return true;
    }

    if (ev->type == LNV_UI_EVENT_TEXT_INPUT && ev->input != NULL) {
        const char *ins = ev->input->u.text.text;
        size_t ilen = ins != NULL ? strlen(ins) : 0u;
        if (read_only) return true;
        lnv_te_preedit_clear_(&st->preedit);
        if (ilen > 0u) {
            size_t lo, hi;
            LnvTeEditKind_ kind;
            st->caret = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->caret);
            st->anchor = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->anchor);
            lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
            kind = (lo == hi) ? LNV_TE_EDIT_INSERT : LNV_TE_EDIT_OTHER;
            (void)lnv_wtf_replace_range_(self, lo, hi, ins, ilen, true, kind);
        }
        return true;
    }

    if (ev->type == LNV_UI_EVENT_KEY_DOWN && ev->input != NULL) {
        LnvKey k = ev->input->u.key.key;
        LnvKeyMods mods = ev->input->u.key.mods;
        bool shift = (mods & LNV_MOD_SHIFT) != 0u;
        bool primary = lnv_te_is_primary_mod_(mods);
        bool word_mod = lnv_te_is_word_mod_(mods);
        bool line_mod = lnv_te_is_line_mod_(mods);
        size_t lo, hi;
        st->caret = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->caret);
        st->anchor = lnv_te_clamp_grapheme_boundary_(txt, tlen, st->anchor);
        lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);

        if (lnv_te_is_context_menu_key_(k, mods)) {
            LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
            size_t vb = lnv_wtf_visual_caret_byte_(self->ui, n, st);
            float cx = lnv_wtf_caret_x_(self->ui, n, st, vb) - st->scroll_x;
            LnvVec2 vp_pt;
            if (cx < 0.0f) cx = 0.0f;
            if (cx > cr.w) cx = cr.w;
            LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
            vp_pt = lnv_vec2(wb.x + cr.x + cx,
                             wb.y + cr.y + fmaxf(cr.h, 16.0f));
            (void)lnv_te_ctx_menu_open_(self->ui, self->node, &st->ctx_menu, vp_pt,
                                        hi > lo, !pwd, read_only, tlen > 0u, lnv_wtf_menu_action_);
            return true;
        }

        if (primary) {
            if (k == (LnvKey)'a' || k == (LnvKey)'A') {
                st->anchor = 0u;
                st->caret = tlen;
                lnv_uisem_notify_text_sel_(self->ui, self->node);
                lnv_wtf_update_ime_rect_(self);
                lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
                return true;
            }
            if ((k == (LnvKey)'c' || k == (LnvKey)'C') && hi > lo && !pwd) {
                lnv_te_clipboard_copy_(self->ui, txt + lo, hi - lo);
                return true;
            }
            if ((k == (LnvKey)'x' || k == (LnvKey)'X') && hi > lo && !pwd && !read_only) {
                lnv_te_clipboard_copy_(self->ui, txt + lo, hi - lo);
                (void)lnv_wtf_replace_range_(self, lo, hi, NULL, 0u, true, LNV_TE_EDIT_OTHER);
                return true;
            }
            if ((k == (LnvKey)'v' || k == (LnvKey)'V') && !read_only) {
                LnvStrBuf sb;
                lnv_strbuf_init(&sb, self->ui->alloc);
                if (lnv_te_clipboard_paste_(self->ui, &sb)) {
                    (void)lnv_wtf_replace_range_(self, lo, hi, sb.data, sb.len, true, LNV_TE_EDIT_OTHER);
                }
                lnv_strbuf_destroy(&sb);
                return true;
            }
            if ((k == (LnvKey)'z' || k == (LnvKey)'Z') && !shift && !read_only) {
                if (st->undo_pos > 0u) {
                    uint32_t saved_pos = st->undo_pos;
                    uint32_t gen_before = st->undo_gen;
                    const LnvWtfUndoEntry_ *e = &st->undo[saved_pos - 1u];
                    size_t pos = e->pos;
                    size_t new_len = e->new_len;
                    size_t saved_c = e->before_caret;
                    size_t saved_a = e->before_anchor;
                    size_t actual_ins = 0u;
                    bool noop_clamped = false;
                    if (pos <= tlen && new_len <= tlen - pos) {
                        if (lnv_wtf_replace_range_ex_(self, pos, pos + new_len, e->old_text, e->old_len, false,
                                                      e->kind, &actual_ins, &noop_clamped) == LNV_OK ||
                            noop_clamped) {
                            const LnvUiNode_ *n2 = lnv_ui_get_node_(self->ui, self->node);
                            if (n2 != NULL && n2->widget_state != NULL) {
                                LnvUiTextFieldState_ *st2 = (LnvUiTextFieldState_ *)n2->widget_state;
                                if (st2->undo_gen == gen_before && st2->undo_pos == saved_pos && saved_pos > 0u) {
                                    /* Track clamped length if maxLength truncated or suppressed the undone text (43#16, KI-1102). */
                                    st2->undo[saved_pos - 1u].old_len = actual_ins;
                                    st2->undo_pos = saved_pos - 1u;
                                }
                                st2->undo_break = true;
                                {
                                    size_t alen = 0u;
                                    const char *atxt = lnv_te_prop_str_(self->ui, n2, LNV_PROP_TEXT, &alen);
                                    st2->caret = lnv_te_clamp_grapheme_boundary_(atxt, alen, saved_c);
                                    st2->anchor = lnv_te_clamp_grapheme_boundary_(atxt, alen, saved_a);
                                    lnv_wtf_update_ime_rect_(self);
                                }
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
                    uint32_t saved_pos = st->undo_pos;
                    uint32_t gen_before = st->undo_gen;
                    const LnvWtfUndoEntry_ *e = &st->undo[saved_pos];
                    size_t pos = e->pos;
                    size_t old_len = e->old_len;
                    size_t saved_c = e->after_caret;
                    size_t saved_a = e->after_anchor;
                    size_t actual_ins = 0u;
                    bool noop_clamped = false;
                    if (pos <= tlen && old_len <= tlen - pos) {
                        if (lnv_wtf_replace_range_ex_(self, pos, pos + old_len, e->new_text, e->new_len, false,
                                                      e->kind, &actual_ins, &noop_clamped) == LNV_OK ||
                            noop_clamped) {
                            const LnvUiNode_ *n2 = lnv_ui_get_node_(self->ui, self->node);
                            if (n2 != NULL && n2->widget_state != NULL) {
                                LnvUiTextFieldState_ *st2 = (LnvUiTextFieldState_ *)n2->widget_state;
                                if (st2->undo_gen == gen_before && st2->undo_pos == saved_pos &&
                                    saved_pos < st2->undo_count) {
                                    st2->undo[saved_pos].new_len = actual_ins;
                                    st2->undo_pos = saved_pos + 1u;
                                }
                                st2->undo_break = true;
                                {
                                    size_t alen = 0u;
                                    const char *atxt = lnv_te_prop_str_(self->ui, n2, LNV_PROP_TEXT, &alen);
                                    st2->caret = lnv_te_clamp_grapheme_boundary_(atxt, alen, saved_c);
                                    st2->anchor = lnv_te_clamp_grapheme_boundary_(atxt, alen, saved_a);
                                    lnv_wtf_update_ime_rect_(self);
                                }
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
                next_c = line_mod ? 0u
                         : (word_mod && !pwd) ? lnv_te_prev_word_(txt, tlen, st->caret)
                                              : lnv_te_prev_grapheme_crlf_(txt, tlen, st->caret);
            } else if (k == LNV_KEY_RIGHT) {
                next_c = line_mod ? tlen
                         : (word_mod && !pwd) ? lnv_te_next_word_(txt, tlen, st->caret)
                                              : lnv_te_next_grapheme_crlf_(txt, tlen, st->caret);
            }
            st->caret = next_c;
            if (!shift) st->anchor = next_c;
            st->caret_visible = true;
            lnv_te_arm_blink_(self, read_only);
            lnv_wtf_update_ime_rect_(self);
            lnv_uisem_notify_text_sel_(self->ui, self->node);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }

        if (k == LNV_KEY_BACKSPACE && !read_only) {
            if (hi > lo) {
                (void)lnv_wtf_replace_range_(self, lo, hi, NULL, 0u, true, LNV_TE_EDIT_OTHER);
            } else if (st->caret > 0u) {
                size_t prev = (word_mod && !pwd) ? lnv_te_prev_word_(txt, tlen, st->caret)
                                                 : lnv_te_prev_grapheme_crlf_(txt, tlen, st->caret);
                (void)lnv_wtf_replace_range_(self, prev, st->caret, NULL, 0u, true,
                                             word_mod ? LNV_TE_EDIT_OTHER : LNV_TE_EDIT_DELETE_BACK);
            }
            return true;
        }
        if (k == LNV_KEY_DELETE && !read_only) {
            if (hi > lo) {
                (void)lnv_wtf_replace_range_(self, lo, hi, NULL, 0u, true, LNV_TE_EDIT_OTHER);
            } else if (st->caret < tlen) {
                size_t next = (word_mod && !pwd) ? lnv_te_next_word_(txt, tlen, st->caret)
                                                 : lnv_te_next_grapheme_crlf_(txt, tlen, st->caret);
                (void)lnv_wtf_replace_range_(self, st->caret, next, NULL, 0u, true,
                                             word_mod ? LNV_TE_EDIT_OTHER : LNV_TE_EDIT_DELETE_FWD);
            }
            return true;
        }
        if (k == LNV_KEY_RETURN) {
            lnv_wtf_submit_(self);
            return true;
        }
        if (k == LNV_KEY_ESCAPE && st->preedit.len > 0u) {
            lnv_te_preedit_clear_(&st->preedit);
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
            return true;
        }
    }
    return false;
}

static void lnv_wtf_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiNode_ *parent = n != NULL ? lnv_ui_get_node_(self->ui, n->parent) : NULL;
    if (n != NULL && lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD)) {
        out->value_text = NULL;
    }
    /* Not in its property: the application can put another language in place of the built-in strings at any time. */
    if (parent != NULL && parent->widget_id == LNV_WIDGET_COLOR_PICKER) out->name = lnv_ui_get_builtin_str_(self->ui, LNV_UI_STR_HEX_COLOR);
}

static LnvResult lnv_wtf_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextFieldState_ *st = (const LnvUiTextFieldState_ *)self->state;
    bool pwd;
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    pwd = lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD);
    if (pwd) {
        io_info->flags |= LNV_SEM_FLAG_IS_PASSWORD;
        io_info->base.value_text = NULL;
        io_info->text_sel_start = 0u;
        io_info->text_sel_end = 0u;
        io_info->has_text_selection = false;
    } else {
        size_t tlen = 0u, lo, hi;
        lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
        (void)lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
        if (lo > tlen) lo = tlen;
        if (hi > tlen) hi = tlen;
        io_info->text_sel_start = (uint32_t)lo;
        io_info->text_sel_end = (uint32_t)hi;
        io_info->has_text_selection = true;
    }
    return LNV_OK;
}

static LnvResult lnv_wtf_sem_unit_range_(const LnvWidgetSelf *self, uint32_t sub_id,
                                         uint32_t unit, uint32_t byte_offset,
                                         uint32_t *out_start_byte, uint32_t *out_end_byte)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    size_t tlen = 0u;
    const char *txt;
    if (sub_id != 0u || out_start_byte == NULL || out_end_byte == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
    if (byte_offset > tlen) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD)) {
        *out_start_byte = 0u;
        *out_end_byte = (uint32_t)tlen;
        return LNV_OK;
    }
    if (lnv_te_clamp_utf8_boundary_(txt, tlen, byte_offset) != byte_offset) return LNV_ERR_INVALID_ARGUMENT;
    LNV_UNUSED(unit);
    *out_start_byte = 0u;
    *out_end_byte = (uint32_t)tlen;
    return LNV_OK;
}

static LnvResult lnv_wtf_sem_rects_(const LnvWidgetSelf *self, uint32_t sub_id,
                                    uint32_t start_byte, uint32_t end_byte,
                                    LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    size_t tlen = 0u;
    const char *txt;
    LnvRect wb, cr;
    if (sub_id != 0u || out_total == NULL || start_byte > end_byte) return LNV_ERR_INVALID_ARGUMENT;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
    if (end_byte > tlen) return LNV_ERR_INVALID_ARGUMENT;
    wb = lnv_node_window_bounds(self->ui, self->node);
    cr = lnv_w_content_rect_(n, wb);
    if (start_byte == end_byte || cr.w <= 0.0f || cr.h <= 0.0f) {
        *out_total = 0u;
        return LNV_OK;
    }
    if (lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD)) {
        *out_total = 1u;
        if (max_rects > 0u && out_rects != NULL) out_rects[0] = wb;
        return LNV_OK;
    }
    if (lnv_te_clamp_utf8_boundary_(txt, tlen, start_byte) != start_byte ||
        lnv_te_clamp_utf8_boundary_(txt, tlen, end_byte) != end_byte) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (st->text_cache.layout != NULL && st->preedit.len == 0u) {
        LnvRect srects[8];
        LnvRect *rptr = srects;
        LnvRect *heap_r = NULL;
        uint32_t alloc_cap = 0u;
        uint32_t cnt = lnv_text_layout_selection_rects(st->text_cache.layout, start_byte, end_byte, srects, 8u);
        uint32_t out_n = 0u, i;
        float ty = cr.y + (cr.h - st->text_cache.measured_h) * 0.5f;
        float ox = cr.x - st->scroll_x;
        if (cnt > 8u) {
            size_t bytes = 0u;
            if (!lnv_mul_overflow_size((size_t)cnt, sizeof(LnvRect), &bytes)) {
                heap_r = (LnvRect *)lnv_alloc(self->ui->alloc, bytes, LNV_ALIGNOF(LnvRect));
            }
            if (heap_r != NULL) {
                alloc_cap = cnt;
                cnt = lnv_text_layout_selection_rects(st->text_cache.layout, start_byte, end_byte, heap_r, alloc_cap);
                if (cnt > alloc_cap) cnt = alloc_cap;
                rptr = heap_r;
            } else {
                cnt = 8u;
            }
        }
        for (i = 0u; i < cnt; ++i) {
            LnvRect rr = lnv_rect(rptr[i].x + ox, rptr[i].y + ty, rptr[i].w, rptr[i].h);
            float x0 = fmaxf(rr.x, cr.x);
            float x1 = fminf(rr.x + rr.w, cr.x + cr.w);
            if (x1 <= x0) continue;
            if (out_n < max_rects && out_rects != NULL) {
                out_rects[out_n] = lnv_rect(x0, rr.y, x1 - x0, rr.h);
            }
            out_n++;
        }
        if (heap_r != NULL) {
            lnv_free(self->ui->alloc, heap_r, (size_t)alloc_cap * sizeof(LnvRect), LNV_ALIGNOF(LnvRect));
        }
        *out_total = out_n;
        return LNV_OK;
    }
    *out_total = 1u;
    if (max_rects > 0u && out_rects != NULL) out_rects[0] = cr;
    return LNV_OK;
}

static LnvResult lnv_wtf_sem_hit_test_(const LnvWidgetSelf *self, uint32_t sub_id,
                                       LnvVec2 point_dip, uint32_t *out_byte_offset)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    const char *txt;
    size_t tlen = 0u;
    if (sub_id != 0u || out_byte_offset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (n == NULL || st == NULL) return LNV_ERR_STALE_HANDLE;
    txt = lnv_te_prop_str_(self->ui, n, LNV_PROP_TEXT, &tlen);
    if (lnv_te_prop_bool_(self->ui, n, LNV_PROP_PASSWORD)) {
        *out_byte_offset = 0u;
        return LNV_OK;
    }
    {
        LnvRect wb = lnv_node_window_bounds(self->ui, self->node);
        LnvRect cr = lnv_w_content_rect_(n, wb);
        if (st->text_cache.layout == NULL) {
            size_t off = lnv_wtf_hit_test_byte_(self->ui, n, st, lnv_vec2(point_dip.x - wb.x, point_dip.y - wb.y));
            off = lnv_te_clamp_grapheme_boundary_(txt, tlen, off);
            *out_byte_offset = (uint32_t)off;
            return LNV_OK;
        }
        {
            float ty = cr.y + (cr.h - st->text_cache.measured_h) * 0.5f;
            LnvVec2 lp = lnv_vec2(point_dip.x - (cr.x - st->scroll_x), point_dip.y - ty);
            LnvTextPosition pos;
            size_t off;
            memset(&pos, 0, sizeof(pos));
            /* Per ui.h / RFC-0023 §4.2, return the nearest grapheme/code-point boundary even outside the line box. */
            (void)lnv_text_layout_hit_test(st->text_cache.layout, lp, &pos);
            if (st->preedit.len > 0u && (n->dirty & LNV_UI_DIRTY_MEASURE) == 0u) {
                size_t sel_lo = 0u, sel_hi = 0u;
                lnv_te_selection_bounds_(st->caret, st->anchor, &sel_lo, &sel_hi);
                if (sel_lo > tlen) sel_lo = tlen;
                if (sel_hi > tlen) sel_hi = tlen;
                if (pos.offset <= sel_lo) {
                    off = pos.offset;
                } else if (pos.offset < sel_lo + st->preedit.len) {
                    off = (pos.offset - sel_lo <= st->preedit.len / 2u) ? sel_lo : sel_hi;
                } else {
                    off = sel_hi + (pos.offset - (sel_lo + st->preedit.len));
                }
            } else {
                off = pos.offset;
            }
            if (off > tlen) off = tlen;
            off = lnv_te_clamp_grapheme_boundary_(txt, tlen, off);
            *out_byte_offset = (uint32_t)off;
        }
    }
    return LNV_OK;
}

static const LnvWidgetCallbacks lnv_cb_text_field_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), NULL, lnv_wtf_fini_, lnv_wtf_measure_, NULL,
    lnv_wtf_draw_, lnv_wtf_event_, lnv_wtf_semantics_, lnv_wtf_prop_changed_, NULL,
    NULL, lnv_wtf_sem_info_, NULL, NULL, NULL,
    lnv_wtf_sem_unit_range_, lnv_wtf_sem_rects_, lnv_wtf_sem_hit_test_, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL,
};

/* ==== Dragging text (RFC-0040 §8.4) ========================================================== */

static size_t lnv_wtf_drag_selected_(const LnvUi *ui, const LnvUiNode_ *n, size_t *out_lo)
{
    const LnvUiTextFieldState_ *st = (const LnvUiTextFieldState_ *)n->widget_state;
    size_t tlen = 0u, lo, hi;
    const char *txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
    lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
    lo = lnv_te_clamp_grapheme_boundary_(txt, tlen, lo);
    hi = lnv_te_clamp_grapheme_boundary_(txt, tlen, hi);
    *out_lo = lo;
    return st->preedit.len > 0u ? 0u : hi - lo;
}

static size_t lnv_wtf_drag_place_(LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvRect *out_caret)
{
    const LnvUiTextFieldState_ *st = (const LnvUiTextFieldState_ *)n->widget_state;
    const LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    const LnvRect box = lnv_node_window_bounds(ui, n->self_handle);
    const float h = st->text_cache.layout != NULL && st->text_cache.measured_h > 0.0f ? st->text_cache.measured_h : fminf(cr.h, 16.0f);
    LnvWidgetSelf self;
    uint32_t off = 0u;
    self.ui = ui;
    self.node = n->self_handle;
    self.state = n->widget_state;
    (void)lnv_wtf_sem_hit_test_(&self, 0u, lnv_vec2(box.x + at.x, box.y + at.y), &off);
    /* What an input method composes is drawn between, and `off` does not count it: no line then, as in a TextArea. */
    *out_caret = st->preedit.len > 0u ? lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)
                                      : lnv_rect(cr.x + lnv_wtf_caret_x_(ui, n, st, off) - st->scroll_x, cr.y + (cr.h - h) * 0.5f, 0.0f, h);
    return off;
}

static size_t lnv_wtf_drag_read_(const LnvUi *ui, const LnvUiNode_ *n, size_t lo, char *out, size_t len)
{
    size_t tlen = 0u;
    const char *txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
    if (lo > tlen) return 0u;
    if (len > tlen - lo) len = tlen - lo;
    if (out != NULL && len > 0u) memcpy(out, txt + lo, len);
    return len;
}

static LnvResult lnv_wtf_drag_put_(LnvUi *ui, LnvNode node, const LnvUiEditPut_ *in)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextFieldState_ *st = n != NULL ? (LnvUiTextFieldState_ *)n->widget_state : NULL;
    LnvWtfUndoEntry_ *e;
    LnvWidgetSelf self;
    size_t len = 0u;
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    self.ui = ui;
    self.node = node;
    self.state = st;
    lnv_te_preedit_clear_(&st->preedit);
    if (in->moves) {
        size_t tlen = 0u;
        const char *txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
        const size_t dst = in->sel;
        const size_t min_p = dst < in->lo ? dst : in->lo;
        const size_t max_p = dst < in->lo ? in->hi : dst + in->len;
        const size_t span = max_p - min_p;
        const size_t between = span - in->len;
        char *buf;
        if (max_p > tlen) return LNV_ERR_INVALID_ARGUMENT;
        buf = (char *)lnv_alloc(ui->alloc, span, 1u);
        if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (dst < in->lo) {
            memcpy(buf, in->text, in->len);
            memcpy(buf + in->len, txt + dst, between);
        } else {
            memcpy(buf, txt + in->hi, between);
            memcpy(buf + between, in->text, in->len);
        }
        r = lnv_wtf_replace_range_ex_(&self, min_p, max_p, buf, span, true, LNV_TE_EDIT_MOVE, &len, NULL);
        lnv_free(ui->alloc, buf, span, 1u);
    } else {
        r = lnv_wtf_replace_range_ex_(&self, in->lo, in->hi, in->text, in->len, !in->back,
                                      in->back ? LNV_TE_EDIT_BACK : LNV_TE_EDIT_OTHER, &len, NULL);
    }
    n = lnv_ui_get_node_(ui, node);
    if (r != LNV_OK || n == NULL || n->widget_state == NULL) return r;
    st = (LnvUiTextFieldState_ *)n->widget_state;
    e = st->undo_pos > 0u ? &st->undo[st->undo_pos - 1u] : NULL;
    if (in->back) { /* the step that has taken it out goes; if something else has come since, the older ones do not fit any more */
        const bool last = e != NULL && e->pos == in->lo && e->old_len == in->len && e->new_len == 0u && st->undo_pos == st->undo_count;
        st->undo_pos = last ? st->undo_pos - 1u : 0u;
        while (st->undo_count > st->undo_pos) lnv_wtf_undo_free_entry_(ui->alloc, &st->undo[--st->undo_count]);
        st->undo_break = true;
        st->undo_gen++;
        if (last) st->anchor = in->lo;
        lnv_uisem_notify_text_sel_(ui, node);
    } else if (e != NULL) { /* else a handler has set another text */
        e->after_anchor = st->anchor = in->moves ? in->sel : (in->lo + in->sel);
        e->after_caret = st->caret = in->moves ? (in->sel + in->sel_len) : (in->lo + len);
        lnv_uisem_notify_text_sel_(ui, node);
        lnv_wtf_update_ime_rect_(&self);
    }
    return LNV_OK;
}

static void lnv_wtf_drag_scroll_range_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiScrollRange_ *io_range)
{
    const LnvUiTextFieldState_ *st = (const LnvUiTextFieldState_ *)n->widget_state;
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    float w = st->text_cache.layout != NULL ? st->text_cache.measured_w : lnv_wtf_caret_x_(ui, n, st, SIZE_MAX);
    io_range->back[0] = (double)st->scroll_x;
    io_range->forward[0] = (double)fmaxf(0.0f, w - fmaxf(0.0f, cr.w - 2.0f) - st->scroll_x);
}

static void lnv_wtf_drag_scroll_by_(LnvUi *ui, LnvNode node, const double *delta)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextFieldState_ *st = n != NULL ? (LnvUiTextFieldState_ *)n->widget_state : NULL;
    if (st == NULL) return;
    st->scroll_x = fmaxf(0.0f, st->scroll_x + (float)delta[0]);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
}

static const LnvUiClassHooks_ lnv_wtf_drag_scroll_ = {false, NULL, NULL, NULL, lnv_wtf_drag_scroll_range_, lnv_wtf_drag_scroll_by_,
                                                       NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL};

const LnvUiEditHooks_ lnv_uidrag_edit_field_ = {
    lnv_wtf_drag_selected_, lnv_wtf_sem_rects_, lnv_wtf_drag_place_, lnv_wtf_drag_read_, lnv_wtf_drag_put_, &lnv_wtf_drag_scroll_, true
};

static bool lnv_wtf_leave_(const LnvWidgetSelf *self)
{
    LnvUiTextFieldState_ *st = (LnvUiTextFieldState_ *)self->state;
    lnv_te_ctx_menu_fini_(self->ui, &st->ctx_menu);
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_text_field_ = LNV_UI_LEAVE_HOOKS_(lnv_wtf_leave_);

static void lnv_wtf_handle_text_replace_(LnvUi *ui, LnvNode node, const LnvEvent *ev);
static void lnv_wtf_resync_ime_(LnvUi *ui, LnvNode node);
static const LnvUiTextEditHooks_ lnv_kind_text_field_ = {lnv_wtf_handle_text_replace_, lnv_wtf_resync_ime_};

LnvResult lnv_ui_register_widget_text_field(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_text_field_, &lnv_cb_text_field_,
                                                    sizeof(LnvUiTextFieldState_), LNV_ALIGNOF(LnvUiTextFieldState_));
    if (r == LNV_OK) lnv_uireg_set_touch_part_(ui, LNV_WIDGET_TEXT_FIELD, lnv_uitouch_part_x_); /* it selects */
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_TEXT_FIELD, &lnv_hooks_text_field_);
    if (r == LNV_OK) ui->kind.text_field = &lnv_kind_text_field_;
    return r;
}

static LnvResult lnv_wtf_of_(const LnvUi *ui, LnvNode node, LnvUiNode_ **out)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    *out = lnv_ui_get_node_(ui, node);
    if (*out == NULL) return LNV_ERR_STALE_HANDLE;
    return (*out)->widget_id == LNV_WIDGET_TEXT_FIELD && (*out)->widget_state != NULL ? LNV_OK : LNV_ERR_INVALID_ARGUMENT;
}

LnvResult lnv_text_field_get_selection(const LnvUi *ui, LnvNode node, LnvTextRange *out_range)
{
    LnvUiNode_ *n;
    const LnvUiTextFieldState_ *st;
    size_t lo, hi;
    const LnvResult r = lnv_wtf_of_(ui, node, &n);
    if (r != LNV_OK) return r;
    if (out_range == NULL) return LNV_ERR_INVALID_ARGUMENT;
    st = (const LnvUiTextFieldState_ *)n->widget_state;
    lnv_te_selection_bounds_(st->caret, st->anchor, &lo, &hi);
    out_range->start_byte = (uint32_t)lo;
    out_range->end_byte = (uint32_t)hi;
    return LNV_OK;
}

LnvResult lnv_text_field_set_selection(LnvUi *ui, LnvNode node, LnvTextRange range)
{
    LnvUiNode_ *n;
    LnvUiTextFieldState_ *st;
    LnvWidgetSelf self;
    const char *txt;
    size_t tlen = 0u, start, end;
    LnvResult r = lnv_wtf_of_(ui, node, &n);
    if (r == LNV_OK) r = lnv_ui_check_mutable_(ui, "lnv_text_field_set_selection");
    if (r != LNV_OK) return r;
    txt = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &tlen);
    start = range.start_byte == UINT32_MAX ? tlen : range.start_byte;
    end = range.end_byte == UINT32_MAX ? tlen : range.end_byte;
    if (start > end || lnv_te_clamp_utf8_boundary_(txt, tlen, start) != start || lnv_te_clamp_utf8_boundary_(txt, tlen, end) != end) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    st = (LnvUiTextFieldState_ *)n->widget_state;
    self.ui = ui;
    self.node = node;
    self.state = st;
    if (st->preedit.len > 0u) lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE);
    lnv_te_preedit_clear_(&st->preedit);
    st->anchor = start;
    st->caret = end;
    st->affinity = LNV_TEXT_AFFINITY_DOWNSTREAM;
    st->undo_break = true;
    st->caret_visible = (n->states & LNV_STATE_FOCUSED) != 0u;
    lnv_te_arm_blink_(&self, lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY));
    lnv_wtf_update_ime_rect_(&self);
    lnv_uisem_notify_text_sel_(ui, node);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}

static void lnv_wtf_handle_text_replace_(LnvUi *ui, LnvNode node, const LnvEvent *ev)
{
    const LnvTextReplaceEventData *tr;
    LnvUiNode_ *n;
    LnvUiTextFieldState_ *st;
    LnvWidgetSelf self;
    const char *cur;
    size_t cur_len = 0u, doc_s, doc_e, ins_len;
    const char *ins;
    bool pwd, read_only, late, gone = false, diverged = false;
    uint32_t rep_s, rep_e, ins_units, origin, mirror_len;

    if (ui == NULL || ev == NULL || ev->type != LNV_EVENT_TEXT_REPLACE) return;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_FIELD || n->widget_state == NULL) return;
    st = (LnvUiTextFieldState_ *)n->widget_state;
    read_only = lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY);
    if (read_only) return;
    tr = &ev->u.text_replace;
    late = tr->revision != st->ime_revision;
    pwd = lnv_te_prop_bool_(ui, n, LNV_PROP_PASSWORD);
    cur = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &cur_len);
    lnv_te_selection_bounds_(st->caret, st->anchor, &doc_s, &doc_e);
    if (late && (tr->revision == 0u || tr->revision != st->ime_part.was_revision)) {
        if (!lnv_te_late_place_(&st->ime_late, tr, pwd ? cur : NULL, cur_len, doc_s, doc_e, &doc_s, &doc_e)) return;
        gone = true;
    }
    if (!late) st->ime_part.was_revision = 0u;
    origin = late ? st->ime_part.was_origin : st->ime_mirror_origin;
    mirror_len = late ? st->ime_part.was_len : st->ime_mirror_len;

    rep_s = tr->replace_start;
    rep_e = tr->replace_end;
    if (gone) mirror_len = rep_e;
    if (rep_s > rep_e) {
        uint32_t tmp = rep_s;
        rep_s = rep_e;
        rep_e = tmp;
        diverged = true;
    }
    if (rep_e > mirror_len) {
        rep_e = mirror_len;
        if (rep_s > rep_e) rep_s = rep_e;
        diverged = true;
    }
    ins = tr->text != NULL ? tr->text : "";
    ins_len = strlen(ins);
    ins_units = pwd ? lnv_te_count_cps_(ins, ins_len) : (uint32_t)ins_len;

    if (!gone) {
        doc_s = lnv_te_mirror_to_doc_offset_(cur, cur_len, origin, rep_s, pwd);
        doc_e = lnv_te_mirror_to_doc_offset_(cur, cur_len, origin, rep_e, pwd);
    }

    self.ui = ui;
    self.node = node;
    self.state = st;

    if (doc_s != doc_e || ins_len > 0u) {
        size_t expected_len = cur_len - (doc_e - doc_s) + ins_len;
        lnv_te_preedit_clear_(&st->preedit);
        st->in_ime_replace = true;
        (void)lnv_wtf_replace_range_(&self, doc_s, doc_e, ins, ins_len, true,
                                     (doc_s == doc_e) ? LNV_TE_EDIT_INSERT : LNV_TE_EDIT_OTHER);
        n = lnv_ui_get_node_(ui, node);
        if (n == NULL || n->widget_state == NULL) return;
        st = (LnvUiTextFieldState_ *)n->widget_state;
        st->in_ime_replace = false;
        self.state = st;
        cur = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &cur_len);
        if (cur_len != expected_len) {
            diverged = true;
        } else if (ins_len > 0u && doc_s + ins_len <= cur_len &&
                   memcmp(cur + doc_s, ins, ins_len) != 0) {
            diverged = true;
        }
    }

    if (gone) {
        if (lnv_te_late_placed_(&st->ime_late, tr, !diverged, pwd ? cur : NULL, cur_len, &st->anchor, &st->caret)) {
            lnv_uisem_notify_text_sel_(ui, node);
            st->caret_visible = true;
        }
        lnv_wtf_update_ime_rect_(&self);
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    } else if (!diverged) {
        uint32_t next_mlen = mirror_len - (rep_e - rep_s) + ins_units;
        const uint32_t next_caret = tr->selection_end <= next_mlen ? tr->selection_end : next_mlen;
        if (!late) st->ime_mirror_len = next_mlen;
        st->anchor = lnv_te_mirror_to_doc_offset_(cur, cur_len, origin,
                                                  tr->selection_start <= next_mlen ? tr->selection_start : next_mlen,
                                                  pwd);
        st->caret = lnv_te_mirror_to_doc_offset_(cur, cur_len, origin, next_caret, pwd);
        lnv_uisem_notify_text_sel_(ui, node);
        st->caret_visible = true;
        if (late || lnv_te_ime_part_edited_(&self, &st->ime_part, tr->composing_start >= 0, next_mlen, next_caret, origin > 0u,
                                            lnv_te_mirror_to_doc_offset_(cur, cur_len, origin, next_mlen, pwd) < cur_len)) {
            lnv_wtf_move_ime_part_(&self, tr->revision, origin, next_mlen);
        } else {
            lnv_wtf_update_ime_caret_only_(&self);
        }
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    } else {
        /* Divergence (e.g., maxLength or newline stripping): bump revision and re-sync mirror. */
        lnv_wtf_update_ime_rect_(&self);
    }
}

bool lnv_wtf_select_(LnvUi *ui, LnvNode node, size_t from, size_t to)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextFieldState_ *st;
    LnvWidgetSelf self;
    const char *text;
    size_t len = 0u;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_FIELD || n->widget_state == NULL || lnv_te_is_disabled_(n)) return false;
    st = (LnvUiTextFieldState_ *)n->widget_state;
    text = lnv_te_prop_str_(ui, n, LNV_PROP_TEXT, &len);
    if (from > len) from = len;
    if (to > len) to = len;
    while (from != 0u && from < len && ((uint8_t)text[from] & 0xC0u) == 0x80u) --from;
    while (to != 0u && to < len && ((uint8_t)text[to] & 0xC0u) == 0x80u) --to;
    st->anchor = from;
    st->caret = to;
    st->caret_visible = true;
    self.ui = ui;
    self.node = node;
    self.state = st;
    lnv_uisem_notify_text_sel_(ui, node);
    if (ui->focused_node.id == node.id) lnv_wtf_update_ime_rect_(&self);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    return true;
}

bool lnv_ui_text_select_for_app_(LnvUi *ui, LnvNode node, size_t from, size_t to)
{
    LnvTextRange range;
    if (lnv_wtf_select_(ui, node, from, to) || lnv_wta_select_(ui, node, from, to)) return true;
    range.start_byte = from < UINT32_MAX ? (uint32_t)from : UINT32_MAX;
    range.end_byte = to < UINT32_MAX ? (uint32_t)to : UINT32_MAX;
    return lnv_ui_text_set_selection(ui, node, range) == LNV_OK;
}

static void lnv_wtf_resync_ime_(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvWidgetSelf self;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_FIELD || n->widget_state == NULL) return;
    self.ui = ui;
    self.node = node;
    self.state = n->widget_state;
    memset(&((LnvUiTextFieldState_ *)self.state)->ime_late, 0, sizeof(LnvTeLate_));      /* the keyboard has been away */
    lnv_wtf_update_ime_rect_(&self);
}

void lnv_wtf_move_caret_to_end_(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextFieldState_ *st;
    LnvValue v;
    size_t tlen = 0u;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_FIELD || n->widget_state == NULL) return;
    st = (LnvUiTextFieldState_ *)n->widget_state;
    memset(&v, 0, sizeof(v));
    if (lnv_node_get(ui, node, LNV_PROP_TEXT, &v) == LNV_OK && v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
        tlen = strlen(v.u.str.ptr);
    }
    st->caret = tlen;
    st->anchor = tlen;
    st->scroll_x = 0.0f;
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

bool lnv_uitf_is_composing_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_FIELD || n->widget_state == NULL) return false;
    return ((const LnvUiTextFieldState_ *)n->widget_state)->preedit.len > 0u;
}

size_t lnv_text_field_preedit_for_test_(const LnvUi *ui, LnvNode node, char *buf, size_t cap, int32_t *out_cursor)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiTextFieldState_ *st;
    if (n == NULL || n->widget_id != LNV_WIDGET_TEXT_FIELD || n->widget_state == NULL) return 0u;
    st = (const LnvUiTextFieldState_ *)n->widget_state;
    if (out_cursor != NULL) *out_cursor = st->preedit.cursor;
    if (buf != NULL && cap > 0u) {
        size_t ncopy = st->preedit.len < (cap - 1u) ? st->preedit.len : (cap - 1u);
        if (ncopy > 0u && st->preedit.text != NULL) memcpy(buf, st->preedit.text, ncopy);
        buf[ncopy] = '\0';
    }
    return st->preedit.len;
}
