/*
 * Lunivect UI - Shared internal text-editing helpers for TextField and TextArea.
 * SPDX-License-Identifier: MIT
 */
#include "widget_text_edit_common.h"

#include <string.h>

/* ==== Property & Modifier Helpers ============================================================ */

bool lnv_te_prop_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return false;
}

int32_t lnv_te_prop_int_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, int32_t fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_INT32) return v.u.i;
    }
    return fallback;
}

float lnv_te_prop_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT) return v.u.f;
    }
    return fallback;
}

const char *lnv_te_prop_str_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, size_t *out_len)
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

bool lnv_te_is_disabled_(const LnvUiNode_ *n)
{
    return n == NULL || (n->states & LNV_STATE_DISABLED) != 0u ||
           (n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u;
}

bool lnv_te_reduced_motion_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

bool lnv_te_is_primary_mod_(LnvKeyMods mods)
{
#if defined(__APPLE__)
    return (mods & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
#else
    return (mods & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u;
#endif
}

bool lnv_te_is_mac_platform_(void)
{
#if defined(__APPLE__)
    return true;
#else
    return false;
#endif
}

bool lnv_te_is_word_mod_for_(LnvKeyMods mods, bool is_mac)
{
    if (is_mac) return (mods & LNV_MOD_ALT) != 0u;
    return (mods & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u;
}

bool lnv_te_is_line_mod_for_(LnvKeyMods mods, bool is_mac)
{
    if (is_mac) return (mods & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
    return false;
}

bool lnv_te_is_doc_mod_for_(LnvKeyMods mods, bool is_mac)
{
    if (is_mac) return (mods & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u;
    return (mods & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u;
}

bool lnv_te_is_word_mod_(LnvKeyMods mods)
{
    return lnv_te_is_word_mod_for_(mods, lnv_te_is_mac_platform_());
}

bool lnv_te_is_line_mod_(LnvKeyMods mods)
{
    return lnv_te_is_line_mod_for_(mods, lnv_te_is_mac_platform_());
}

bool lnv_te_is_doc_mod_(LnvKeyMods mods)
{
    return lnv_te_is_doc_mod_for_(mods, lnv_te_is_mac_platform_());
}

bool lnv_te_is_context_menu_key_(LnvKey key, LnvKeyMods mods)
{
    return key == LNV_TE_KEY_MENU || (key == LNV_TE_KEY_F10 && (mods & LNV_MOD_SHIFT) != 0u);
}

/* ==== Buffer & UTF-8 Helpers ================================================================= */

bool lnv_te_reserve_buf_(const LnvAllocator *alloc, char **buf, size_t *cap, size_t need)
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

size_t lnv_te_clamp_utf8_boundary_(const char *s, size_t len, size_t off)
{
    if (off >= len) return len;
    while (off > 0u && (((uint8_t)s[off] & 0xC0u) == 0x80u)) {
        off--;
    }
    return off;
}

size_t lnv_te_clamp_grapheme_boundary_(const char *s, size_t len, size_t off)
{
    size_t pos, prev;
    if (s == NULL || len == 0u || off == 0u) return 0u;
    if (off >= len) return len;
    pos = lnv_te_clamp_utf8_boundary_(s, len, off);
    if (pos == 0u || pos >= len) return pos;
    /* Adjacent ASCII bytes always have a grapheme break except CRLF. */
    if ((uint8_t)s[pos - 1u] < 0x80u && (uint8_t)s[pos] < 0x80u &&
        !(s[pos - 1u] == '\r' && s[pos] == '\n')) {
        return pos;
    }
    prev = lnv_te_prev_grapheme_crlf_(s, len, pos);
    return lnv_te_next_grapheme_crlf_(s, len, prev) > pos ? prev : pos;
}

uint32_t lnv_te_count_cps_(const char *s, size_t len)
{
    size_t i;
    uint32_t n = 0u;
    for (i = 0u; i < len; ++i) {
        if (((uint8_t)s[i] & 0xC0u) != 0x80u) n++;
    }
    return n;
}

LnvResult lnv_te_sanitize_utf8_alloc_(const LnvAllocator *alloc, const char *src, size_t src_len,
                                      uint32_t max_cps, size_t max_bytes, bool single_line,
                                      char **out_buf, size_t *out_len)
{
    size_t cap;
    char *dst;
    size_t off = 0u, o = 0u;
    uint32_t cps = 0u;
    size_t max_alloc;

    if (out_buf == NULL || out_len == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_buf = NULL;
    *out_len = 0u;
    if (max_bytes == SIZE_MAX) return LNV_ERR_LIMIT_EXCEEDED;
    max_alloc = max_bytes + 1u;

    /* Initial allocation matches input size (+1 for NUL) instead of 3x worst case (33#29). */
    cap = (src_len < max_bytes) ? (src_len + 1u) : max_alloc;
    if (cap == 0u) cap = 1u;
    dst = (char *)lnv_alloc(alloc, cap, 1u);
    if (dst == NULL) return LNV_ERR_OUT_OF_MEMORY;

    while (off < src_len) {
        uint32_t cp = lnv_utf8_decode(src, src_len, &off);
        char enc[4];
        size_t elen;
        if (single_line && (cp == 0u || cp == (uint32_t)'\r' || cp == (uint32_t)'\n')) {
            continue;
        }
        if (cp == 0u) continue;
        elen = lnv_utf8_encode(cp, enc);
        if ((max_cps > 0u && cps >= max_cps) || elen > max_bytes - o) break;
        if (o + elen + 1u > cap) {
            size_t new_cap = cap;
            char *nb;
            if (new_cap < 64u) new_cap = 64u;
            while (new_cap < o + elen + 1u) {
                if (new_cap > max_alloc / 2u) {
                    new_cap = max_alloc;
                    break;
                }
                new_cap *= 2u;
            }
            if (new_cap > max_alloc) new_cap = max_alloc;
            nb = (char *)lnv_alloc(alloc, new_cap, 1u);
            if (nb == NULL) {
                lnv_free(alloc, dst, cap, 1u);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (o > 0u) memcpy(nb, dst, o);
            lnv_free(alloc, dst, cap, 1u);
            dst = nb;
            cap = new_cap;
        }
        memcpy(dst + o, enc, elen);
        o += elen;
        cps++;
    }
    dst[o] = '\0';

    if (o + 1u != cap) {
        char *exact = (char *)lnv_alloc(alloc, o + 1u, 1u);
        if (exact == NULL) {
            lnv_free(alloc, dst, cap, 1u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(exact, dst, o + 1u);
        lnv_free(alloc, dst, cap, 1u);
        dst = exact;
    }
    *out_buf = dst;
    *out_len = o;
    return LNV_OK;
}

/* ==== Grapheme / CRLF / Word / Selection Helpers ============================================= */

size_t lnv_te_prev_grapheme_crlf_(const char *s, size_t len, size_t off)
{
    size_t prev;
    if (off == 0u || len == 0u) return 0u;
    if (off > len) off = len;
    if (off >= 2u && s[off - 1u] == '\n' && s[off - 2u] == '\r') {
        return off - 2u;
    }
    prev = lnv_text_prev_grapheme(s, len, off);
    if (prev == off - 1u && prev >= 1u && s[prev] == '\n' && s[prev - 1u] == '\r') {
        return prev - 1u;
    }
    return prev;
}

size_t lnv_te_next_grapheme_crlf_(const char *s, size_t len, size_t off)
{
    if (off >= len) return len;
    if (off + 1u < len && s[off] == '\r' && s[off + 1u] == '\n') {
        return off + 2u;
    }
    return lnv_text_next_grapheme(s, len, off);
}

size_t lnv_te_prev_word_(const char *s, size_t len, size_t off)
{
    if (off == 0u || len == 0u) return 0u;
    if (off > len) off = len;
    return lnv_text_prev_word(s, len, off, NULL);
}

size_t lnv_te_next_word_(const char *s, size_t len, size_t off)
{
    if (off >= len) return len;
    return lnv_text_next_word(s, len, off, NULL);
}

void lnv_te_selection_bounds_(size_t caret, size_t anchor, size_t *out_lo, size_t *out_hi)
{
    if (caret < anchor) {
        *out_lo = caret;
        *out_hi = anchor;
    } else {
        *out_lo = anchor;
        *out_hi = caret;
    }
}

void lnv_te_word_at_(const char *s, size_t len, size_t hit_byte, size_t *out_anchor, size_t *out_caret)
{
    size_t probe;
    if (len == 0u) {
        *out_anchor = 0u;
        *out_caret = 0u;
        return;
    }
    if (hit_byte > len) hit_byte = len;
    probe = hit_byte < len ? lnv_te_next_grapheme_crlf_(s, len, hit_byte) : len;
    *out_anchor = lnv_te_prev_word_(s, len, probe);
    *out_caret = lnv_te_next_word_(s, len, *out_anchor);
}

void lnv_te_drag_extend_(LnvTeDragUnit_ unit, size_t base_lo, size_t base_hi,
                         size_t hit_lo, size_t hit_hi, size_t *out_anchor, size_t *out_caret)
{
    if (unit == LNV_TE_DRAG_CHAR) {
        *out_caret = hit_hi;
        return;
    }
    if (hit_lo < base_lo) {
        *out_anchor = base_hi;
        *out_caret = hit_lo;
    } else if (hit_hi > base_hi) {
        *out_anchor = base_lo;
        *out_caret = hit_hi;
    } else {
        *out_anchor = base_lo;
        *out_caret = base_hi;
    }
}

bool lnv_te_can_coalesce_(bool undo_break, LnvTeEditKind_ prev_kind, int64_t prev_time_ns,
                          size_t prev_pos, size_t prev_old_len, size_t prev_new_len,
                          LnvTeEditKind_ kind, int64_t now_ns,
                          size_t pos, size_t old_len, size_t new_len)
{
    if (undo_break || kind == LNV_TE_EDIT_OTHER || prev_kind != kind) return false;
    if (now_ns < prev_time_ns || (now_ns - prev_time_ns) >= LNV_TE_COALESCE_NS) return false;
    if (kind == LNV_TE_EDIT_INSERT) {
        return prev_old_len == 0u && old_len == 0u && pos == prev_pos + prev_new_len;
    }
    if (kind == LNV_TE_EDIT_DELETE_BACK) {
        return prev_new_len == 0u && new_len == 0u && pos + old_len == prev_pos;
    }
    if (kind == LNV_TE_EDIT_DELETE_FWD) {
        return prev_new_len == 0u && new_len == 0u && pos == prev_pos;
    }
    return false;
}

/* ==== Clipboard & IME Preedit Helpers ======================================================== */

void lnv_te_clipboard_copy_(LnvUi *ui, const char *utf8, size_t len)
{
    char *buf;
    if (ui == NULL || !ui->has_host || ui->host.set_clipboard_text == NULL || len == 0u) return;
    if (len == SIZE_MAX) return;
    buf = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
    if (buf == NULL) return;
    memcpy(buf, utf8, len);
    buf[len] = '\0';
    (void)ui->host.set_clipboard_text(ui->host.user, buf);
    lnv_free(ui->alloc, buf, len + 1u, 1u);
}

bool lnv_te_clipboard_paste_(LnvUi *ui, LnvStrBuf *out_sb)
{
    LnvResult r;
    if (ui == NULL || out_sb == NULL || !ui->has_host || ui->host.get_clipboard_text == NULL) {
        return false;
    }
    /* This program can have offered the text itself, and makes it now: LnvDataOffer.provide (RFC-0040 §7.4). */
    lnv_ui_begin_read_only_(ui);
    r = ui->host.get_clipboard_text(ui->host.user, out_sb);
    lnv_ui_end_read_only_(ui);
    return r == LNV_OK && out_sb->len > 0u;
}

void lnv_te_preedit_fini_(const LnvAllocator *alloc, LnvTePreedit_ *pre)
{
    if (pre->text != NULL) {
        lnv_free(alloc, pre->text, pre->cap, 1u);
        pre->text = NULL;
    }
    pre->len = 0u;
    pre->cap = 0u;
    pre->cursor = 0;
    pre->sel_len = 0;
}

void lnv_te_preedit_clear_(LnvTePreedit_ *pre)
{
    pre->len = 0u;
    pre->cursor = 0;
    pre->sel_len = 0;
}

bool lnv_te_preedit_set_(const LnvAllocator *alloc, LnvTePreedit_ *pre,
                         const char *comp, int32_t cursor, int32_t sel_len, bool single_line)
{
    size_t clen = comp != NULL ? strlen(comp) : 0u;
    LnvStrBuf clean_pre;
    size_t off = 0u;

    if (clen == 0u) {
        lnv_te_preedit_clear_(pre);
        return true;
    }
    if (clen > LNV_TE_MAX_PREEDIT_BYTES) {
        return false;
    }
    lnv_strbuf_init(&clean_pre, alloc);
    while (off < clen) {
        uint32_t cp = lnv_utf8_decode(comp, clen, &off);
        char enc[4];
        size_t elen;
        if (cp == 0u || (single_line && (cp == (uint32_t)'\r' || cp == (uint32_t)'\n'))) continue;
        elen = lnv_utf8_encode(cp, enc);
        if (lnv_strbuf_append(&clean_pre, lnv_str_make(enc, elen)) != LNV_OK) {
            lnv_strbuf_destroy(&clean_pre);
            return false;
        }
    }
    if (clean_pre.len == 0u) {
        lnv_te_preedit_clear_(pre);
    } else if (lnv_te_reserve_buf_(alloc, &pre->text, &pre->cap, clean_pre.len + 1u)) {
        size_t pc, ps;
        memcpy(pre->text, lnv_strbuf_cstr(&clean_pre), clean_pre.len + 1u);
        pre->len = clean_pre.len;
        pc = cursor > 0 ? (size_t)cursor : 0u;
        pc = lnv_te_clamp_utf8_boundary_(pre->text, pre->len, pc);
        ps = sel_len > 0 ? (size_t)sel_len : 0u;
        if (ps > pre->len - pc) ps = pre->len - pc;
        ps = lnv_te_clamp_utf8_boundary_(pre->text, pre->len, pc + ps) - pc;
        pre->cursor = (int32_t)(pc <= (size_t)INT32_MAX ? pc : (size_t)INT32_MAX);
        pre->sel_len = (int32_t)(ps <= (size_t)INT32_MAX ? ps : (size_t)INT32_MAX);
    } else {
        lnv_strbuf_destroy(&clean_pre);
        return false;
    }
    lnv_strbuf_destroy(&clean_pre);
    return true;
}

void lnv_te_draw_preedit_underline_(LnvCanvas *canvas, const LnvTextLayout *layout,
                                    LnvVec2 origin, size_t pre_start, const LnvTePreedit_ *pre,
                                    LnvColor8 color)
{
    LnvRect prects[4];
    uint32_t pc, i;
    LnvPaint up;
    if (canvas == NULL || layout == NULL || pre == NULL || pre->len == 0u) return;
    up = lnv_paint_solid(color);
    pc = lnv_text_layout_selection_rects(layout, pre_start, pre_start + pre->len, prects, 4u);
    if (pc > 4u) pc = 4u;
    for (i = 0u; i < pc; ++i) {
        LnvRect u = lnv_rect(origin.x + prects[i].x, origin.y + prects[i].y + prects[i].h - 1.5f,
                             prects[i].w, 1.0f);
        lnv_canvas_fill_rect(canvas, u, &up);
    }
    if (pre->sel_len > 0 && pre->cursor >= 0 &&
        (size_t)pre->cursor <= pre->len &&
        (size_t)pre->sel_len <= pre->len - (size_t)pre->cursor) {
        size_t clo = pre_start + (size_t)pre->cursor;
        size_t chi = clo + (size_t)pre->sel_len;
        uint32_t cc = lnv_text_layout_selection_rects(layout, clo, chi, prects, 4u);
        if (cc > 4u) cc = 4u;
        for (i = 0u; i < cc; ++i) {
            LnvRect u = lnv_rect(origin.x + prects[i].x, origin.y + prects[i].y + prects[i].h - 2.0f,
                                 prects[i].w, 2.0f);
            lnv_canvas_fill_rect(canvas, u, &up);
        }
    }
}

/* ==== Caret Blink Timer Helper =============================================================== */

void lnv_te_arm_blink_(const LnvWidgetSelf *self, bool read_only)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n == NULL) return;
    if ((n->states & LNV_STATE_FOCUSED) != 0u && !read_only &&
        !lnv_te_is_disabled_(n) && !lnv_te_reduced_motion_(self->ui) && self->ui->has_frame) {
        lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, LNV_TE_BLINK_NS));
    }
}

/* ==== The part of a long text that the soft keyboard has ====================================== */

#define LNV_TE_IME_IDLE_NS (500LL * LNV_NS_PER_MS)
#define LNV_TE_IME_NEAR_END 256u
/* The platform keeps 2 * LNV_TEXT_INPUT_MAX_MIRROR_BYTES (src/platform/mobile_text.h) and takes nothing more from the keyboard then. */
#define LNV_TE_IME_FULL (2u * LNV_TEXT_INPUT_MAX_MIRROR_BYTES - 1024u)

bool lnv_te_ime_part_edited_(const LnvWidgetSelf *self, LnvTeImePart_ *part, bool composing, uint32_t len, uint32_t caret,
                             bool more_before, bool more_behind)
{
    part->edited = true;
    part->composing = composing;
    part->due = len >= LNV_TEXT_INPUT_MAX_MIRROR_BYTES || (more_before && caret < LNV_TE_IME_NEAR_END) ||
                (more_behind && len - caret < LNV_TE_IME_NEAR_END);
    if (part->due && self->ui->has_frame) {
        lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, LNV_TE_IME_IDLE_NS));
    }
    return len >= LNV_TE_IME_FULL && !composing;
}

bool lnv_te_ime_part_idle_(const LnvWidgetSelf *self, LnvTeImePart_ *part)
{
    int64_t at;
    if (!part->due || part->composing || !self->ui->has_frame) return false;
    /* Counted from a frame that found nothing new, not from the time of the last edit: after a long frame more of them may be on their way.
     * Timers come before the events of an update, so there may be one right here. */
    if (part->edited || lnv_uiev_keyboard_waits_(self->ui)) part->calm_ns = self->ui->frame.time_ns;
    part->edited = false;
    at = lnv_ui_deadline_add_(part->calm_ns, LNV_TE_IME_IDLE_NS);
    if (self->ui->frame.time_ns >= at) return true;
    lnv_widget_request_timer(self, at);
    return false;
}

/* ==== What the keyboard writes about a text that is gone ====================================== */

void lnv_te_late_other_(LnvTeLate_ *late)
{
    late->other = true;
    late->placing = false;
    late->len = 0u;
    late->comp_from = late->comp_to = 0u;
}

void lnv_te_late_told_(LnvTeLate_ *late, const char *secret, LnvTextInputConfig *cfg)
{
    const size_t origin = cfg->mirror_origin_byte;
    if (late->other) late->changed = cfg->revision;
    late->other = false;
    if (late->comp_from < late->comp_to && late->comp_from >= origin) {
        const size_t from = late->comp_from - origin, to = late->comp_to - origin;
        const uint32_t s = secret != NULL ? lnv_te_count_cps_(secret + origin, from) : (uint32_t)from;
        const uint32_t e = secret != NULL ? lnv_te_count_cps_(secret + origin, to) : (uint32_t)to;
        if (e <= cfg->mirror_len) {
            cfg->composing_start = (int32_t)s;
            cfg->composing_end = (int32_t)e;
        }
    }
    late->comp_from = late->comp_to = 0u;
}

/* The place in the text of the unit `unit` of what the keyboard has added. */
static size_t late_at_(const LnvTeLate_ *late, const char *secret, size_t len, uint32_t unit)
{
    if (secret != NULL) return lnv_te_mirror_to_doc_offset_(secret, len, (uint32_t)late->at, unit, true);
    return late->at <= len && unit <= len - late->at ? late->at + unit : len;
}

/* A place in the text of the keyboard: which unit of what it has added that is, or the end of that that is nearer. */
static uint32_t late_unit_(const LnvTeLate_ *late, int64_t place)
{
    const int64_t unit = place - (int64_t)late->from;
    return unit <= 0 ? 0u : unit < (int64_t)late->len ? (uint32_t)unit : late->len;
}

bool lnv_te_late_place_(LnvTeLate_ *late, const LnvTextReplaceEventData *tr, const char *secret, size_t len, size_t lo, size_t hi,
                        size_t *out_from, size_t *out_to)
{
    const uint32_t from = tr->replace_start, to = tr->replace_end;
    if (tr->revision == 0u || tr->revision >= late->changed || tr->revision < late->revision || from > to) return false;
    if (tr->revision != late->revision) {
        late->revision = tr->revision;
        late->len = 0u;
        late->cut = false;
    }
    if (late->cut) return false;
    if (late->len != 0u && from >= late->from && to - late->from <= late->len) {      /* in what it has added: that is its own */
        *out_from = late_at_(late, secret, len, from - late->from);
        *out_to = late_at_(late, secret, len, to - late->from);
    } else if (from != to) {
        late->cut = true;
        return false;
    } else {
        if (tr->text == NULL || tr->text[0] == '\0') return false;                    /* only the caret has moved, there */
        late->from = from;
        late->len = 0u;
        late->at = lo;
        *out_from = lo;
        *out_to = hi;
    }
    late->placing = true;
    return true;
}

bool lnv_te_late_placed_(LnvTeLate_ *late, const LnvTextReplaceEventData *tr, bool whole, const char *secret, size_t len, size_t *out_anchor,
                         size_t *out_caret)
{
    const char *text = tr->text != NULL ? tr->text : "";
    const uint32_t units = secret != NULL ? lnv_te_count_cps_(text, strlen(text)) : (uint32_t)strlen(text);
    if (!late->placing) return false;                                                 /* the application has set yet another text */
    late->placing = false;
    late->other = true;                                                               /* a newer revision does not know this either */
    if (!whole) {
        late->cut = true;
        late->len = 0u;
        return false;
    }
    late->len = late->len - (tr->replace_end - tr->replace_start) + units;
    *out_anchor = late_at_(late, secret, len, late_unit_(late, tr->selection_start));
    *out_caret = late_at_(late, secret, len, late_unit_(late, tr->selection_end));
    if (tr->composing_start >= 0 && tr->composing_end > tr->composing_start) {
        late->comp_from = late_at_(late, secret, len, late_unit_(late, tr->composing_start));
        late->comp_to = late_at_(late, secret, len, late_unit_(late, tr->composing_end));
    }
    return true;
}

/* ==== Shared Right-Click Context Menu (Cut / Copy / Paste / Select All) ====================== */

static void lnv_te_menu_item_cb_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LnvTeMenuItemCtx_ *ctx = (LnvTeMenuItemCtx_ *)user;
    LnvNode owner, popup;
    LnvTeMenuAction_ action;
    LnvTeMenuActionFn_ fn;
    (void)event;
    if (ctx == NULL || ui == NULL || ctx->fn == NULL) return;
    owner = ctx->owner;
    popup = ctx->popup;
    action = ctx->action;
    fn = ctx->fn;
    lnv_ui_close_popup(ui, popup);
    if (lnv_ui_get_node_(ui, owner) != NULL) {
        (void)lnv_node_focus(ui, owner, LNV_FOCUS_PROGRAM);
        fn(ui, owner, action);
    }
}

void lnv_te_ctx_menu_close_(LnvUi *ui, LnvTeContextMenu_ *menu)
{
    if (ui == NULL || menu == NULL) return;
    if (menu->popup.id != 0u && lnv_ui_get_node_(ui, menu->popup) != NULL) {
        lnv_ui_close_popup(ui, menu->popup);
    }
    menu->open = false;
}

void lnv_te_ctx_menu_fini_(LnvUi *ui, LnvTeContextMenu_ *menu)
{
    if (ui == NULL || menu == NULL) return;
    if (menu->popup.id != 0u) {
        if (lnv_ui_get_node_(ui, menu->popup) != NULL) {
            lnv_ui_close_popup(ui, menu->popup);
            lnv_node_destroy(ui, menu->popup);
        }
        menu->popup.id = 0u;
    }
    menu->open = false;
}

LnvResult lnv_te_ctx_menu_open_(LnvUi *ui, LnvNode owner, LnvTeContextMenu_ *menu,
                                LnvVec2 pointer_pos, bool has_sel, bool can_copy,
                                bool read_only, bool has_text, LnvTeMenuActionFn_ fn)
{
    static const LnvUiStringId k_ids[LNV_TE_MENU_ACTION_COUNT] = {
        LNV_UI_STR_CUT, LNV_UI_STR_COPY, LNV_UI_STR_PASTE, LNV_UI_STR_SELECT_ALL
    };
    bool enabled[LNV_TE_MENU_ACTION_COUNT];
    bool use_menu;
    LnvNode root = {0u};
    LnvNode list_host = {0u};
    LnvPopupDesc pd;
    LnvResult r;
    uint32_t i;
    bool has_clip = ui->has_host && ui->host.get_clipboard_text != NULL &&
                    (read_only || ui->host.has_clipboard_text == NULL || ui->host.has_clipboard_text(ui->host.user));
    const LnvUiNode_ *on = lnv_ui_get_node_(ui, owner);

    if (ui == NULL || menu == NULL || fn == NULL) return LNV_ERR_INVALID_ARGUMENT;
    lnv_te_ctx_menu_fini_(ui, menu);
    if (on != NULL) {   /* where that is seen */
        const LnvRect at = lnv_uiev_seen_box_(ui, on, lnv_rect(pointer_pos.x, pointer_pos.y, 0.0f, 0.0f));
        pointer_pos = lnv_vec2(at.x, at.y + (lnv_ui_node_viewport_(ui, owner) == LNV_VIEWPORT_MAIN ? ui->ime_pan_y : 0.0f));
    }

    enabled[LNV_TE_MENU_CUT] = has_sel && can_copy && !read_only;
    enabled[LNV_TE_MENU_COPY] = has_sel && can_copy;
    enabled[LNV_TE_MENU_PASTE] = !read_only && has_clip;
    enabled[LNV_TE_MENU_SELECT_ALL] = has_text;

    use_menu = lnv_uireg_class_by_id_(ui, LNV_WIDGET_MENU) != NULL &&
               lnv_uireg_class_by_id_(ui, LNV_WIDGET_MENU_ITEM) != NULL;
    if (use_menu) {
        r = lnv_node_create(ui, LNV_WIDGET_MENU, &root);
        if (r != LNV_OK) return r;
        list_host = root;
    } else {
        if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_PANEL) == NULL ||
            lnv_uireg_class_by_id_(ui, LNV_WIDGET_COLUMN) == NULL ||
            lnv_uireg_class_by_id_(ui, LNV_WIDGET_BUTTON) == NULL) {
            return LNV_ERR_UNSUPPORTED;
        }
        r = lnv_node_create(ui, LNV_WIDGET_PANEL, &root);
        if (r != LNV_OK) return r;
        r = lnv_node_create(ui, LNV_WIDGET_COLUMN, &list_host);
        if (r != LNV_OK || lnv_node_append(ui, root, list_host) != LNV_OK) {
            lnv_node_destroy(ui, root);
            return r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT;
        }
    }

    for (i = 0u; i < LNV_TE_MENU_ACTION_COUNT; ++i) {
        LnvNode item = {0u};
        LnvSubscription sub;
        LnvWidgetClassId wid = use_menu ? LNV_WIDGET_MENU_ITEM : LNV_WIDGET_BUTTON;
        r = lnv_node_create(ui, wid, &item);
        if (r != LNV_OK) {
            lnv_node_destroy(ui, root);
            return r;
        }
        (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, lnv_ui_get_builtin_str_(ui, k_ids[i]));
        (void)lnv_node_set_bool(ui, item, LNV_PROP_ENABLED, enabled[i]);
        menu->item_ctx[i].ui = ui;
        menu->item_ctx[i].owner = owner;
        menu->item_ctx[i].popup = root;
        menu->item_ctx[i].action = (LnvTeMenuAction_)i;
        menu->item_ctx[i].fn = fn;
        r = lnv_node_on(ui, item, LNV_UI_EVENT_CLICK, 0u, lnv_te_menu_item_cb_, &menu->item_ctx[i], &sub);
        if (r != LNV_OK || lnv_node_append(ui, list_host, item) != LNV_OK) {
            lnv_node_destroy(ui, item);
            lnv_node_destroy(ui, root);
            return r != LNV_OK ? r : LNV_ERR_INVALID_ARGUMENT;
        }
    }

    pd = lnv_popup_desc_default();
    pd.content = root;
    pd.anchor = owner;
    pd.placement = LNV_POPUP_POINTER;
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    r = lnv_uipop_open_custom_(ui, &pd, true, pointer_pos, false);
    if (r != LNV_OK) {
        lnv_node_destroy(ui, root);
        return r;
    }
    menu->popup = root;
    menu->open = true;
    return LNV_OK;
}

/* ==== Soft-Keyboard Nearby-Cursor Mirror Helpers (RFC-0025 §5.1–§5.2) ======================== */

static size_t lnv_te_doc_to_mirror_off_(const char *doc_utf8, size_t doc_len,
                                        size_t origin_byte, size_t doc_off, bool is_password)
{
    if (doc_off <= origin_byte) return 0u;
    if (doc_off > doc_len) doc_off = doc_len;
    if (!is_password) return doc_off - origin_byte;
    return (size_t)lnv_te_count_cps_(doc_utf8 + origin_byte, doc_off - origin_byte);
}

uint32_t lnv_te_build_mirror_utf8_(const char *doc_utf8, size_t doc_len,
                                   size_t sel_lo, size_t sel_hi, bool is_password,
                                   char *out_buf, size_t out_cap,
                                   uint32_t *out_origin_byte,
                                   uint32_t *out_sel_start, uint32_t *out_sel_end)
{
    size_t max_bytes = LNV_TEXT_INPUT_MAX_MIRROR_BYTES;
    size_t origin = 0u;
    size_t end = doc_len;
    size_t mirror_len = 0u;

    if (out_buf != NULL && out_cap > 0u) out_buf[0] = '\0';
    if (out_origin_byte != NULL) *out_origin_byte = 0u;
    if (out_sel_start != NULL) *out_sel_start = 0u;
    if (out_sel_end != NULL) *out_sel_end = 0u;
    if (out_buf == NULL || out_cap == 0u || doc_utf8 == NULL || doc_len == 0u) return 0u;
    if (out_cap - 1u < max_bytes) max_bytes = out_cap - 1u;

    if (sel_lo > doc_len) sel_lo = doc_len;
    if (sel_hi > doc_len) sel_hi = doc_len;
    if (sel_lo > sel_hi) {
        size_t t = sel_lo;
        sel_lo = sel_hi;
        sel_hi = t;
    }
    sel_lo = lnv_te_clamp_utf8_boundary_(doc_utf8, doc_len, sel_lo);
    sel_hi = lnv_te_clamp_utf8_boundary_(doc_utf8, doc_len, sel_hi);

    if (!is_password) {
        if (doc_len > max_bytes) {
            size_t half = max_bytes / 2u;
            size_t center = sel_lo + (sel_hi - sel_lo) / 2u;
            size_t target_s = center > half ? center - half : 0u;
            size_t target_e = target_s + max_bytes;
            if (target_e > doc_len) {
                target_e = doc_len;
                target_s = doc_len > max_bytes ? doc_len - max_bytes : 0u;
            }
            /* Snap window bounds inward to Extended Grapheme Cluster boundaries (UAX #29). */
            origin = lnv_te_clamp_utf8_boundary_(doc_utf8, doc_len, target_s);
            if (origin > 0u && origin < target_e) {
                size_t next_g = lnv_te_next_grapheme_crlf_(doc_utf8, doc_len, origin);
                size_t prev_g = lnv_te_prev_grapheme_crlf_(doc_utf8, doc_len, origin);
                if (prev_g != origin && lnv_te_next_grapheme_crlf_(doc_utf8, doc_len, prev_g) > origin &&
                    next_g <= target_e) {
                    origin = next_g;
                }
            }
            end = origin + max_bytes;
            if (end > doc_len) end = doc_len;
            end = lnv_te_clamp_utf8_boundary_(doc_utf8, doc_len, end);
            if (end < doc_len) {
                size_t prev_g = lnv_te_prev_grapheme_crlf_(doc_utf8, doc_len, end);
                if (prev_g >= origin && lnv_te_next_grapheme_crlf_(doc_utf8, doc_len, prev_g) > end) {
                    end = prev_g;
                }
            }
            if (end < origin) end = origin;
        }
        mirror_len = end - origin;
        if (mirror_len > max_bytes) mirror_len = max_bytes;
        if (mirror_len > 0u) memcpy(out_buf, doc_utf8 + origin, mirror_len);
        out_buf[mirror_len] = '\0';
    } else {
        /* Password mode: strictly 1 Unicode codepoint -> 1 '*' byte, <= max_bytes (RFC-0025 §5.2). */
        uint32_t total_cps = lnv_te_count_cps_(doc_utf8, doc_len);
        size_t pos;
        if ((size_t)total_cps > max_bytes) {
            uint32_t sel_cp = lnv_te_count_cps_(doc_utf8, sel_lo);
            uint32_t start_cp = sel_cp > (uint32_t)(max_bytes / 2u) ? sel_cp - (uint32_t)(max_bytes / 2u) : 0u;
            uint32_t seen = 0u;
            if ((size_t)start_cp + max_bytes > (size_t)total_cps) {
                start_cp = (uint32_t)((size_t)total_cps - max_bytes);
            }
            pos = 0u;
            while (pos < doc_len && seen < start_cp) {
                pos++;
                while (pos < doc_len && (((uint8_t)doc_utf8[pos] & 0xC0u) == 0x80u)) pos++;
                seen++;
            }
            origin = pos;
        }
        pos = origin;
        while (pos < doc_len && mirror_len < max_bytes) {
            out_buf[mirror_len++] = '*';
            pos++;
            while (pos < doc_len && (((uint8_t)doc_utf8[pos] & 0xC0u) == 0x80u)) pos++;
        }
        out_buf[mirror_len] = '\0';
        end = pos;
    }

    if (out_origin_byte != NULL) *out_origin_byte = (uint32_t)origin;
    if (out_sel_start != NULL) {
        size_t clamped = sel_lo < origin ? origin : (sel_lo > end ? end : sel_lo);
        *out_sel_start = (uint32_t)lnv_te_doc_to_mirror_off_(doc_utf8, doc_len, origin, clamped, is_password);
    }
    if (out_sel_end != NULL) {
        size_t clamped = sel_hi < origin ? origin : (sel_hi > end ? end : sel_hi);
        *out_sel_end = (uint32_t)lnv_te_doc_to_mirror_off_(doc_utf8, doc_len, origin, clamped, is_password);
    }
    return (uint32_t)mirror_len;
}

size_t lnv_te_mirror_to_doc_offset_(const char *doc_utf8, size_t doc_len,
                                    uint32_t origin_byte, uint32_t mirror_off, bool is_password)
{
    size_t orig = (size_t)origin_byte < doc_len ? (size_t)origin_byte : doc_len;
    if (doc_utf8 == NULL || doc_len == 0u) return 0u;
    if (!is_password) {
        size_t off = orig + (size_t)mirror_off;
        if (off > doc_len) off = doc_len;
        return lnv_te_clamp_utf8_boundary_(doc_utf8, doc_len, off);
    }
    {
        size_t pos = lnv_te_clamp_utf8_boundary_(doc_utf8, doc_len, orig);
        uint32_t cp = 0u;
        while (pos < doc_len && cp < mirror_off) {
            pos++;
            while (pos < doc_len && (((uint8_t)doc_utf8[pos] & 0xC0u) == 0x80u)) pos++;
            cp++;
        }
        return pos;
    }
}
