/*
 * The text that a soft keyboard works on: see mobile_text.h (T7-IOS-01, RFC-0025 §5).
 * SPDX-License-Identifier: MIT
 */
#include "mobile_text.h"

#include <string.h>

/* ==== Positions ============================================================================== */

static bool mt_inside_(char c)
{
    return ((unsigned char)c & 0xC0u) == 0x80u;
}

/* The bytes of the character at `s`; 1 for a byte that begins none. */
static size_t mt_step_(const char *s, size_t len)
{
    const unsigned char b = (unsigned char)s[0];
    const size_t want = b < 0xC0u || b >= 0xF8u ? 1u : b >= 0xF0u ? 4u : b >= 0xE0u ? 3u : 2u;
    size_t i;
    if (want > len) return 1u;
    for (i = 1u; i < want; ++i) {
        if (!mt_inside_(s[i])) return 1u;
    }
    return want;
}

uint32_t lnv_mobile_utf16_to_utf8_(const char *utf8, size_t utf8_len, int32_t utf16_at)
{
    size_t i = 0u;
    int32_t at = 0;
    if (utf8 == NULL) return 0u;
    while (i < utf8_len && at < utf16_at) {
        const size_t n = mt_step_(utf8 + i, utf8_len - i);
        const int32_t units = n == 4u ? 2 : 1;
        if (units > utf16_at - at) break;          /* never half a pair */
        at += units;
        i += n;
    }
    return (uint32_t)i;
}

int32_t lnv_mobile_utf8_to_utf16_(const char *utf8, size_t utf8_len, uint32_t utf8_at)
{
    const size_t end = utf8_at < utf8_len ? (size_t)utf8_at : utf8_len;
    size_t i = 0u;
    int32_t at = 0;
    if (utf8 == NULL) return 0;
    while (i < end) {
        const size_t n = mt_step_(utf8 + i, end - i);
        at += n == 4u ? 2 : 1;
        i += n;
    }
    return at;
}

static uint32_t mt_characters_(const char *utf8, size_t len)
{
    size_t i = 0u;
    uint32_t n = 0u;
    for (; i < len; ++n) i += mt_step_(utf8 + i, len - i);
    return n;
}

void lnv_mobile_text_diff_(const char *old_utf8, size_t old_len, const char *new_utf8, size_t new_len, uint32_t *out_start,
                           uint32_t *out_end, const char **out_text, size_t *out_len)
{
    const char *o = old_utf8 != NULL ? old_utf8 : "";
    const char *n = new_utf8 != NULL ? new_utf8 : "";
    const size_t both = old_len < new_len ? old_len : new_len;
    size_t pre = 0u, suf = 0u;
    while (pre < both && o[pre] == n[pre]) ++pre;
    while (pre > 0u && ((pre < old_len && mt_inside_(o[pre])) || (pre < new_len && mt_inside_(n[pre])))) --pre;
    while (suf < both - pre && o[old_len - 1u - suf] == n[new_len - 1u - suf]) ++suf;
    while (suf > 0u && (mt_inside_(o[old_len - suf]) || mt_inside_(n[new_len - suf]))) --suf;
    *out_start = (uint32_t)pre;
    *out_end = (uint32_t)(old_len - suf);
    *out_text = n + pre;
    *out_len = new_len - pre - suf;
}

/* ==== The session ============================================================================ */

static void mt_order_(uint32_t *a, uint32_t *b)
{
    if (*a > *b) {
        const uint32_t t = *a;
        *a = *b;
        *b = t;
    }
}

bool lnv_mobile_text_only_caret_(LnvMobileText_ *t, const LnvTextInputConfig *cfg)
{
    if (!t->open || cfg->revision != t->revision || (cfg->mirror_utf8 != NULL && !t->mirrored)) return false;
    t->caret = cfg->caret_dip;
    return true;
}

/* The text of the control, and how long it is. */
static const char *mt_mirror_(const LnvTextInputConfig *cfg, uint32_t *out_len)
{
    const uint32_t len = cfg->mirror_utf8 != NULL ? cfg->mirror_len : 0u;
    *out_len = len > LNV_MOBILE_TEXT_MAX_ ? 0u : len;      /* platform.c has refused it */
    return cfg->mirror_utf8 != NULL ? cfg->mirror_utf8 : "";
}

bool lnv_mobile_text_has_(const LnvMobileText_ *t, const LnvTextInputConfig *cfg)
{
    uint32_t len;
    const char *text = mt_mirror_(cfg, &len);
    return t->open && cfg->revision == t->revision && len == t->len && (len == 0u || memcmp(text, t->text, len) == 0);
}

bool lnv_mobile_text_take_(LnvMobileText_ *t, const LnvTextInputConfig *cfg)
{
    uint32_t len;
    const char *text = mt_mirror_(cfg, &len);
    t->caret = cfg->caret_dip;
    t->mirrored = cfg->mirror_utf8 != NULL;
    t->secret = cfg->kind == LNV_TEXT_INPUT_PASSWORD;
    if (lnv_mobile_text_has_(t, cfg)) return false;
    if (len != 0u) memcpy(t->text, text, len);
    t->text[len] = '\0';
    t->len = len;
    t->revision = cfg->revision;
    t->known = true;
    t->sel_start = cfg->selection_start < len ? cfg->selection_start : len;
    t->sel_end = cfg->selection_end < len ? cfg->selection_end : len;
    mt_order_(&t->sel_start, &t->sel_end);
    t->comp_start = t->comp_end = -1;
    if (cfg->composing_start >= 0 && cfg->composing_end >= cfg->composing_start) {
        t->comp_start = cfg->composing_start < (int32_t)len ? cfg->composing_start : (int32_t)len;
        t->comp_end = cfg->composing_end < (int32_t)len ? cfg->composing_end : (int32_t)len;
    }
    return true;
}

LnvMobileNews_ lnv_mobile_text_news_(const LnvMobileText_ *t, const LnvTextInputConfig *cfg)
{
    const char *text = cfg->mirror_utf8 != NULL ? cfg->mirror_utf8 : "";
    const uint32_t len = cfg->mirror_utf8 != NULL ? cfg->mirror_len : 0u;
    if (t->open && cfg->revision == t->revision && cfg->mirror_utf8 == NULL) return LNV_MOBILE_NEWS_NONE_;
    if (len != t->len || (len != 0u && memcmp(text, t->text, len) != 0) || (t->comp_start >= 0 && cfg->composing_start < 0)) {
        return LNV_MOBILE_NEWS_TEXT_;
    }
    return cfg->selection_start != t->sel_start || cfg->selection_end != t->sel_end ? LNV_MOBILE_NEWS_SELECTION_ : LNV_MOBILE_NEWS_NONE_;
}

void lnv_mobile_text_hide_(LnvMobileText_ *t)
{
    if (!t->secret) return;
    t->sel_start = mt_characters_(t->text, t->sel_start);
    t->sel_end = mt_characters_(t->text, t->sel_end);
    if (t->comp_start >= 0) {
        t->comp_start = (int32_t)mt_characters_(t->text, (size_t)t->comp_start);
        t->comp_end = (int32_t)mt_characters_(t->text, (size_t)t->comp_end);
    }
    t->len = mt_characters_(t->text, t->len);
    memset(t->text, '*', t->len);
    memset(t->text + t->len, 0, sizeof(t->text) - t->len);      /* what it was is nowhere any more */
}

void lnv_mobile_text_close_(LnvMobileText_ *t)
{
    memset(t, 0, sizeof(*t));                      /* all of the text: it may have been a password */
    t->comp_start = t->comp_end = -1;
}

/* ==== A keyboard in another thread =========================================================== */

void lnv_mobile_past_forget_(LnvMobilePast_ *past)
{
    memset(past, 0, sizeof(*past));                /* it may have been a password, too */
}

bool lnv_mobile_text_next_(LnvMobileText_ *t, uint64_t seq, bool taken, LnvMobilePast_ *past, const LnvTextInputConfig *cfg)
{
    if (!lnv_mobile_text_has_(t, cfg)) {
        /* Another control closes the keyboard first. A revision that is not the next one is not of this control either. */
        const bool same_control = t->open && t->mirrored && cfg->mirror_utf8 != NULL && cfg->revision == t->revision + 1u;
        if (!same_control) {
            lnv_mobile_past_forget_(past);
        } else if (!taken) {                       /* nobody has ever seen it */
        } else if (past->seq == 0u) {
            past->text = *t;
            past->seq = seq;
        } else {                                   /* it has not written about anything newer than that one, and may still be busy with it */
            past->given = *t;
            past->given_seq = seq;
        }
    }
    return lnv_mobile_text_take_(t, cfg);
}

LnvMobileText_ *lnv_mobile_text_about_(LnvMobileText_ *t, uint64_t seq, LnvMobilePast_ *past, uint64_t about)
{
    if (about == seq) {
        if (past->seq != 0u) lnv_mobile_past_forget_(past);
        return t;
    }
    if (about == 0u) return NULL;
    if (about == past->given_seq) {                /* it has taken that one: nothing comes about the one before any more */
        past->text = past->given;
        past->seq = about;
        memset(&past->given, 0, sizeof(past->given));
        past->given_seq = 0u;
    }
    return about == past->seq ? &past->text : NULL;
}

/* ==== Edits ================================================================================== */

static void mt_queue_(LnvPlatform *p, LnvEvent *ev, uint32_t window_id, int64_t ns, LnvEventType type, char *from, uint32_t len)
{
    const char *str = from;
    const char after = from[len];
    ev->type = type;
    ev->window_id = window_id;
    ev->timestamp_ns = ns;
    from[len] = '\0';                              /* the text of the event ends here; it takes a copy */
    (void)lnv_platform_queue_event_(p, ev, &str, 1u);
    from[len] = after;
}

/* Without a mirror: what is composed is a TEXT_EDITING, which the next one or an empty one replaces; what is final, a TEXT_INPUT.
 * The bytes from `from` to `to` are new to the application, or are what it has seen as composed. A keyboard also composes words again
 * that the application has as final; there is no event that would take them back, so it only hears what is new in them. */
static void mt_tell_plain_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, uint32_t from, uint32_t to)
{
    const bool composing = t->comp_end > t->comp_start && t->comp_start >= (int32_t)from && t->comp_end <= (int32_t)to;
    const uint32_t final_len = (composing ? (uint32_t)t->comp_start : to) - from;
    LnvEvent ev;
    if (t->composed && (final_len != 0u || !composing)) {
        memset(&ev, 0, sizeof(ev));
        mt_queue_(p, &ev, window_id, ns, LNV_EVENT_TEXT_EDITING, t->text + from, 0u);
    }
    if (final_len != 0u) {
        memset(&ev, 0, sizeof(ev));
        mt_queue_(p, &ev, window_id, ns, LNV_EVENT_TEXT_INPUT, t->text + from, final_len);
    }
    if (composing) {
        memset(&ev, 0, sizeof(ev));
        ev.u.editing.cursor = t->comp_end - t->comp_start;
        mt_queue_(p, &ev, window_id, ns, LNV_EVENT_TEXT_EDITING, t->text + t->comp_start, (uint32_t)(t->comp_end - t->comp_start));
    }
    t->composed = composing;
}

/* A position as the application counts it. */
static uint32_t mt_told_(const LnvMobileText_ *t, uint32_t at)
{
    return t->secret ? mt_characters_(t->text, at) : at;
}

/* The bytes from `start` to `end` become `utf8`; then the selection and what is composed are these. */
static bool mt_edit_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, uint32_t start, uint32_t end, const char *utf8,
                     size_t len, uint32_t sel_start, uint32_t sel_end, int32_t comp_start, int32_t comp_end)
{
    const uint32_t old_len = t->len;
    const int32_t old_comp_start = t->comp_start, old_comp_end = t->comp_end;
    const char *added = "";
    size_t added_len = 0u;
    uint32_t same = 0u, gone_end = 0u, gone;
    if (len > LNV_MOBILE_TEXT_MAX_ - (t->len - (end - start))) return false;
    /* Only what is different: a keyboard says all of a word again for one more letter, and the control keeps the edits for its undo. */
    lnv_mobile_text_diff_(t->text + start, end - start, utf8, len, &same, &gone_end, &added, &added_len);
    end = start + gone_end;
    start += same;
    if (comp_start < 0 || comp_end < comp_start) comp_start = comp_end = -1;
    if (t->known && start == end && added_len == 0u && sel_start == t->sel_start && sel_end == t->sel_end && comp_start == old_comp_start &&
        comp_end == old_comp_end) {
        return false;
    }
    gone = t->secret ? mt_characters_(t->text + start, end - start) : end - start;
    memmove(t->text + start + added_len, t->text + end, old_len - end + 1u);
    if (added_len != 0u) memcpy(t->text + start, added, added_len);
    t->len = old_len - (end - start) + (uint32_t)added_len;
    t->sel_start = sel_start;
    t->sel_end = sel_end;
    t->comp_start = comp_start;
    t->comp_end = comp_end;
    t->known = true;
    if (t->mirrored) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.u.text_replace.revision = t->revision;
        ev.u.text_replace.replace_start = mt_told_(t, start);
        ev.u.text_replace.replace_end = ev.u.text_replace.replace_start + gone;
        ev.u.text_replace.selection_start = mt_told_(t, sel_start);
        ev.u.text_replace.selection_end = mt_told_(t, sel_end);
        ev.u.text_replace.composing_start = comp_start < 0 ? -1 : (int32_t)mt_told_(t, (uint32_t)comp_start);
        ev.u.text_replace.composing_end = comp_end < 0 ? -1 : (int32_t)mt_told_(t, (uint32_t)comp_end);
        mt_queue_(p, &ev, window_id, ns, LNV_EVENT_TEXT_REPLACE, t->text + start, (uint32_t)added_len);
    } else {
        uint32_t from = start, to = start + (uint32_t)added_len;
        if (t->composed && old_comp_start >= 0) {
            /* What stands now where it has seen something composed counts as new, too: it may be final without having changed. */
            const uint32_t behind = old_len - (uint32_t)old_comp_end;
            if ((uint32_t)old_comp_start < from) from = (uint32_t)old_comp_start;
            if (t->len > behind && t->len - behind > to) to = t->len - behind;
        }
        mt_tell_plain_(p, window_id, t, ns, from, to);
    }
    return true;
}

bool lnv_mobile_text_becomes_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, const char *utf8, size_t len,
                              uint32_t sel_start, uint32_t sel_end, int32_t comp_start, int32_t comp_end)
{
    mt_order_(&sel_start, &sel_end);
    return mt_edit_(p, window_id, t, ns, 0u, t->len, utf8, len, sel_start, sel_end, comp_start, comp_end);
}

/* Part of the character before it: accents, what chooses its look, the colour of a skin, the letters of a flag's name. */
static bool mt_joins_(uint32_t c)
{
    return (c >= 0x0300u && c <= 0x036Fu) || (c >= 0x1AB0u && c <= 0x1AFFu) || (c >= 0x1DC0u && c <= 0x1DFFu) || c == 0x200Du ||
           (c >= 0x20D0u && c <= 0x20FFu) || (c >= 0xFE00u && c <= 0xFE0Fu) || (c >= 0xFE20u && c <= 0xFE2Fu) ||
           (c >= 0x1F3FBu && c <= 0x1F3FFu) || (c >= 0xE0020u && c <= 0xE007Fu);
}

static uint32_t mt_seen_(const char *utf8, size_t len)
{
    uint32_t n = 0u, before = 0u, letters = 0u;                /* `letters`: of the two that make a flag */
    size_t i = 0u;
    while (i < len) {
        const size_t step = mt_step_(utf8 + i, len - i);
        uint32_t c = (unsigned char)utf8[i];
        size_t k;
        if (step > 1u) c &= 0x7Fu >> step;
        for (k = 1u; k < step; ++k) c = c << 6 | ((unsigned char)utf8[i + k] & 0x3Fu);
        letters = c >= 0x1F1E6u && c <= 0x1F1FFu ? letters + 1u : 0u;
        if (n == 0u || !(mt_joins_(c) || before == 0x200Du || (letters != 0u && letters % 2u == 0u))) n += 1u;
        before = c;
        i += step;
    }
    return n;
}

uint32_t lnv_mobile_text_gone_(const LnvMobileText_ *t, const char *utf8, size_t len)
{
    const char *added = "";
    size_t added_len = 0u;
    uint32_t start = 0u, end = 0u;
    if (t->mirrored || !t->known) return 0u;
    lnv_mobile_text_diff_(t->text, t->len, utf8, len, &start, &end, &added, &added_len);
    if (added_len != 0u) return 0u;
    if (t->composed && t->comp_start >= 0) {                   /* that has never been final */
        const uint32_t from = (uint32_t)t->comp_start, to = (uint32_t)t->comp_end;
        if (start >= from && end <= to) return 0u;
        if (start < from && end > to) return mt_seen_(t->text + start, from - start) + mt_seen_(t->text + to, end - to);
        if (start >= from && start < to) start = to;
        else if (end > from && end <= to) end = from;
    }
    return mt_seen_(t->text + start, end - start);
}

static size_t mt_length_(const char *utf8, size_t len)
{
    const char *nul = utf8 != NULL && len != 0u ? (const char *)memchr(utf8, 0, len) : NULL;
    if (utf8 == NULL) return 0u;
    return nul != NULL ? (size_t)(nul - utf8) : len;
}

/* What a new text goes instead of. */
static void mt_place_(const LnvMobileText_ *t, uint32_t *start, uint32_t *end)
{
    const bool composing = t->comp_start >= 0 && t->comp_end >= t->comp_start;
    *start = composing ? (uint32_t)t->comp_start : t->sel_start;
    *end = composing ? (uint32_t)t->comp_end : t->sel_end;
}

bool lnv_mobile_text_insert_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, const char *utf8, size_t len)
{
    uint32_t start, end, caret;
    len = mt_length_(utf8, len);
    if (len > LNV_MOBILE_TEXT_MAX_) return false;
    mt_place_(t, &start, &end);
    caret = start + (uint32_t)len;
    return mt_edit_(p, window_id, t, ns, start, end, utf8, len, caret, caret, -1, -1);
}

bool lnv_mobile_text_mark_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, const char *utf8, size_t len, int32_t sel_from,
                           int32_t sel_to)
{
    uint32_t start, end, sel_start, sel_end;
    len = mt_length_(utf8, len);
    if (len > LNV_MOBILE_TEXT_MAX_) return false;
    mt_place_(t, &start, &end);
    sel_start = start + lnv_mobile_utf16_to_utf8_(utf8, len, sel_from);
    sel_end = start + lnv_mobile_utf16_to_utf8_(utf8, len, sel_to);
    mt_order_(&sel_start, &sel_end);
    return mt_edit_(p, window_id, t, ns, start, end, utf8, len, sel_start, sel_end, len != 0u ? (int32_t)start : -1,
                    len != 0u ? (int32_t)(start + len) : -1);
}

bool lnv_mobile_text_unmark_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns)
{
    if (t->comp_start < 0) return false;
    return mt_edit_(p, window_id, t, ns, t->sel_start, t->sel_start, "", 0u, t->sel_start, t->sel_end, -1, -1);
}

/* A position when the bytes from `start` to `end` have become `len` others, and it was not among them. */
static uint32_t mt_moved_(uint32_t at, uint32_t start, uint32_t end, uint32_t len)
{
    return at >= end ? at - (end - start) + len : at;
}

bool lnv_mobile_text_replace_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, int32_t from, int32_t to, const char *utf8,
                              size_t len)
{
    uint32_t start = lnv_mobile_utf16_to_utf8_(t->text, t->len, from);
    uint32_t end = lnv_mobile_utf16_to_utf8_(t->text, t->len, to);
    uint32_t sel_start, sel_end;
    int32_t comp_start = -1, comp_end = -1;
    len = mt_length_(utf8, len);
    if (len > LNV_MOBILE_TEXT_MAX_) return false;
    mt_order_(&start, &end);
    if (start == end && len == 0u) return false;
    if (t->sel_start < end && t->sel_end > start) {
        sel_start = sel_end = start + (uint32_t)len;       /* some of it goes */
    } else {
        sel_start = mt_moved_(t->sel_start, start, end, (uint32_t)len);
        sel_end = mt_moved_(t->sel_end, start, end, (uint32_t)len);
    }
    if (t->comp_start >= 0) {
        const uint32_t cs = (uint32_t)t->comp_start, ce = (uint32_t)t->comp_end;
        if (start >= cs && end <= ce) {
            comp_start = (int32_t)cs;
            comp_end = (int32_t)(ce - (end - start) + (uint32_t)len);
        } else if (end <= cs) {
            comp_start = (int32_t)(cs - (end - start) + (uint32_t)len);
            comp_end = comp_start + (int32_t)(ce - cs);
        } else if (start >= ce) {
            comp_start = (int32_t)cs;
            comp_end = (int32_t)ce;
        }
        if (comp_end <= comp_start) comp_start = comp_end = -1;
    }
    return mt_edit_(p, window_id, t, ns, start, end, utf8, len, sel_start, sel_end, comp_start, comp_end);
}

/* The code point at `at`, and in *next where the one after it is. */
static uint32_t mt_code_(const LnvMobileText_ *t, uint32_t at, uint32_t *next)
{
    const unsigned char *s = (const unsigned char *)t->text + at;
    const size_t n = mt_step_(t->text + at, t->len - at);
    *next = at + (uint32_t)n;
    if (n == 4u) return ((uint32_t)(s[0] & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) | ((uint32_t)(s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
    if (n == 3u) return ((uint32_t)(s[0] & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
    if (n == 2u) return ((uint32_t)(s[0] & 0x1Fu) << 6) | (s[1] & 0x3Fu);
    return s[0];
}

/* What goes with the code point at `at`: the character, or the part of it. */
static void mt_piece_(const LnvMobileText_ *t, LnvMobileOneFn_ one, void *user, uint32_t at, uint32_t *start, uint32_t *end)
{
    const int32_t unit = lnv_mobile_utf8_to_utf16_(t->text, t->len, at);
    int32_t from = unit, to = unit;
    uint32_t i, next;
    one(user, unit, &from, &to);
    i = lnv_mobile_utf16_to_utf8_(t->text, t->len, from);
    *end = lnv_mobile_utf16_to_utf8_(t->text, t->len, to);
    *start = at;
    (void)mt_code_(t, at, &next);
    if (*end < next) *end = next;
    if (i > at) i = at;
    for (*start = i; i < *end; i = next) {
        const uint32_t c = mt_code_(t, i, &next);
        if (c < 0x530u || c >= 0x1950u) continue;          /* it belongs to what is before it */
        if (i > at) {
            *end = i;
            return;
        }
        *start = i;
    }
}

bool lnv_mobile_text_back_(const LnvMobileText_ *t, LnvMobileOneFn_ one, void *user, int32_t *out_from, int32_t *out_to)
{
    uint32_t start = t->sel_start, end = t->sel_end, a, b;
    if (start == end && start == 0u) {
        *out_from = *out_to = 0;
        return false;
    }
    if (start == end) {
        for (start -= 1u; start > 0u && mt_inside_(t->text[start]); --start) {}
    }
    mt_piece_(t, one, user, start, &a, &b);
    start = a;
    if (b < end) {
        uint32_t last = end - 1u;
        while (last > b && mt_inside_(t->text[last])) --last;
        mt_piece_(t, one, user, last, &a, &b);
    }
    if (b > end) end = b;
    *out_from = lnv_mobile_utf8_to_utf16_(t->text, t->len, start);
    *out_to = lnv_mobile_utf8_to_utf16_(t->text, t->len, end);
    return true;
}

void lnv_mobile_text_trace_(const LnvPlatform *p, const LnvMobileText_ *t, const char *what, int32_t from, int32_t to, uint32_t units)
{
    if (p == NULL) return;
    if (t->secret || from < 0) lnv_context_log(p->ctx, LNV_LOG_TRACE, "ime", __FILE__, __LINE__, "%s", what);
    else lnv_context_log(p->ctx, LNV_LOG_TRACE, "ime", __FILE__, __LINE__, "%s %d..%d, %u", what, (int)from, (int)to, (unsigned)units);
}

bool lnv_mobile_text_select_(LnvPlatform *p, uint32_t window_id, LnvMobileText_ *t, int64_t ns, int32_t from, int32_t to)
{
    uint32_t sel_start = lnv_mobile_utf16_to_utf8_(t->text, t->len, from);
    uint32_t sel_end = lnv_mobile_utf16_to_utf8_(t->text, t->len, to);
    mt_order_(&sel_start, &sel_end);
    if (!t->mirrored) {
        const bool other = sel_start != t->sel_start || sel_end != t->sel_end;
        t->sel_start = sel_start;
        t->sel_end = sel_end;
        return other;                              /* nobody to tell */
    }
    return mt_edit_(p, window_id, t, ns, sel_start, sel_start, "", 0u, sel_start, sel_end, t->comp_start, t->comp_end);
}
