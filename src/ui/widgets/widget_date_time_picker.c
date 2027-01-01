/*
 * Lunivect UI - DateTimePicker: a date, a time or both, edited part by part, and a calendar to open (T5-PAR-07, RFC-0041 section 7).
 * SPDX-License-Identifier: MIT
 *
 * Three stages, from the outside in: `value` is what the property has; `draft` is what the box shows, in which parts can be
 * missing or make no date yet; `typed` are the digits of the current part. The properties are the only source of `value` and
 * of everything that they set: lnv_wdtp_reload_ reads them all.
 *
 * The time below the calendar is another DateTimePicker. Neither it nor the calendar has a value of its own: they tell this
 * control what the user does, and it tells them what to show. That needs no memory, so nothing can fail half-way.
 */
#include "widget_calendar.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_WDTP_HEIGHT_       34.0f
#define LNV_WDTP_PAD_          8.0f
#define LNV_WDTP_OPENER_W_     28.0f
#define LNV_WDTP_STEPPER_W_    22.0f
#define LNV_WDTP_MAX_PIECES_   18u    /* day, month, year; hour, minute, second, am; the texts around them, and the gap */
#define LNV_WDTP_REPEAT_FIRST_ (400 * LNV_NS_PER_MS)
#define LNV_WDTP_REPEAT_NEXT_  (60 * LNV_NS_PER_MS)
#define LNV_WDTP_EN_DASH_      "\xE2\x80\x93"

/* Parts of the box, for the pointer and as virtual children. */
#define LNV_WDTP_IN_TEXT_ 0u
#define LNV_WDTP_UP_      1u
#define LNV_WDTP_DOWN_    2u
#define LNV_WDTP_OPENER_  3u

/* A set of parts of the draft; the hour of either clock has the bit of HOUR. */
#define LNV_WDTP_BIT_(token) (1u << ((token) == LNV_DATE_TOKEN_HOUR12_ ? LNV_DATE_TOKEN_HOUR_ : (token)))
#define LNV_WDTP_DATE_BITS_ (LNV_DATE_HAS_(YEAR) | LNV_DATE_HAS_(MONTH) | LNV_DATE_HAS_(DAY))

/* From right to left these change places, and each of them stays as it is. */
#define LNV_WDTP_DATE_BLOCK_ 0u
#define LNV_WDTP_GAP_BLOCK_  1u
#define LNV_WDTP_TIME_BLOCK_ 2u

typedef struct LnvWdtpPiece_ {
    uint8_t token;           /* LNV_DATE_TOKEN_*_; TEXT: not edited */
    uint8_t block;           /* LNV_WDTP_*_BLOCK_ */
    uint16_t at, len;        /* in `text` */
    float x, w;              /* from lnv_wdtp_place_ */
} LnvWdtpPiece_;

typedef struct LnvUiDateTimePickerState_ {
    LnvWcalDays_ days;       /* first: see widget_calendar.h */
    LnvNode self;            /* for the handlers of the popup */

    /* From the properties. */
    uint8_t parts;           /* LNV_PROP_PARTS_* */
    uint8_t first_day;
    bool seconds, allow_empty, week_numbers, wants_open;
    bool has, has_min, has_max;
    LnvDateTime value, min, max;
    int32_t today;           /* -1: ask the clock */

    /* What onValueCommitted has reported last, or the program has set. Escape in the popup goes back to it. */
    bool base_has;
    LnvDateTime base;
    bool user_changed;       /* since then, by the user */
    bool replaced;           /* ... and the program has put something else in its place, such as a rounded time */

    LnvDateTime draft;
    uint32_t filled;         /* LNV_WDTP_BIT_ of the parts of the draft that are there */
    uint32_t shown;          /* ... of those that the box has */
    uint8_t part;            /* token of the current one */
    uint8_t typed_len;
    char typed[5];
    bool moved_on;           /* by itself, because the part was full: a separator typed now does not go on again */

    bool own_write;
    bool writing;            /* onChange for it is still to come ... */
    bool commit_waits;       /* ... and onValueCommitted, which something in between has asked for, after it */
    bool is_open;
    bool closing_open;       /* writing LNV_PROP_OPEN=false in on_closed_: re-opening keeps the editing session */
    bool finger_on_button;   /* the last press: the on-screen keyboard need not come for it, nor when the popup closes */
    bool focused_by_press;   /* it has just come for the focus, before the press itself */
    uint8_t hovered;
    uint8_t repeating;       /* LNV_WDTP_UP_ or DOWN_ while it is held */
    int64_t repeat_at;
    float wheel_rest;

    /* As the time in the popup of another one. */
    LnvNode host;
    void (*told)(LnvUi *ui, LnvNode host, LnvTime time);

    LnvNode popup, calendar, time;

    uint32_t piece_count;
    LnvWdtpPiece_ pieces[LNV_WDTP_MAX_PIECES_];
    LnvUiTextCache_ tc[LNV_WDTP_MAX_PIECES_];
    LnvUiTextCache_ sample_tc[2];
    char text[4u * LNV_DATE_STR_MAX_BYTES_];   /* two patterns and "am" have at most 256 bytes each */
} LnvUiDateTimePickerState_;

static LnvUiDateTimePickerState_ *lnv_wdtp_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL && n->widget_id == LNV_WIDGET_DATE_TIME_PICKER ? (LnvUiDateTimePickerState_ *)n->widget_state : NULL;
}

/* ==== Values ================================================================================= */

/* Without the parts that the box does not have. */
static LnvDateTime lnv_wdtp_only_shown_(const LnvUiDateTimePickerState_ *st, LnvDateTime v)
{
    if (st->parts == LNV_PROP_PARTS_TIME) memset(&v.date, 0, sizeof(v.date));
    if (st->parts == LNV_PROP_PARTS_DATE) memset(&v.time, 0, sizeof(v.time));
    if (!st->seconds) v.time.second = 0u;
    return v;
}

static LnvDateTime lnv_wdtp_now_(const LnvUi *ui, const LnvUiDateTimePickerState_ *st)
{
    LnvDateTime now = lnv_ui_date_now_(ui);
    if (st->today >= 0) now.date = lnv_wcal_date_(st->today);
    return lnv_wdtp_only_shown_(st, now);
}

static bool lnv_wdtp_is_(bool has_a, LnvDateTime a, bool has_b, LnvDateTime b)
{
    return has_a == has_b && (!has_a || lnv_date_time_compare(a, b) == 0);
}

/* Read a value, or a limit, in which a day can stand for its beginning or its end. False: no date and no time. A text that
 * lacks what the box shows has no value. */
static bool lnv_wdtp_read_(const LnvUiDateTimePickerState_ *st, LnvPropId prop, const char *text, size_t len, bool *out_has, LnvDateTime *out)
{
    LnvDateParts parts = 0u;
    LnvDateTime v;
    memset(out, 0, sizeof(*out));
    *out_has = false;
    if (len == 0u) return true;
    if (lnv_date_time_parse(text, len, &v, &parts) != LNV_OK) return false;
    if (st->parts != LNV_PROP_PARTS_TIME && (parts & LNV_DATE_PARTS_DATE) == 0u) return true;
    if (st->parts != LNV_PROP_PARTS_DATE && (parts & LNV_DATE_PARTS_TIME) == 0u) {
        if (st->parts == LNV_PROP_PARTS_TIME || prop == LNV_PROP_DATE_TIME) return true;
        if (prop == LNV_PROP_MAX_DATE_TIME) {
            v.time.hour = 23u;
            v.time.minute = v.time.second = 59u;
        }
    }
    *out = lnv_wdtp_only_shown_(st, v);
    *out_has = true;
    return true;
}

static bool lnv_wdtp_in_limits_(const LnvUiDateTimePickerState_ *st, LnvDateTime v)
{
    return (!st->has_min || lnv_date_time_compare(v, st->min) >= 0) && (!st->has_max || lnv_date_time_compare(v, st->max) <= 0);
}

/* The draft is the value again. */
static void lnv_wdtp_drop_draft_(LnvUiDateTimePickerState_ *st)
{
    st->draft = st->value;
    st->filled = st->has ? UINT32_MAX : 0u;
    st->typed_len = 0u;
}

/* Something that Escape can take back. */
static bool lnv_wdtp_is_pending_(const LnvUiDateTimePickerState_ *st)
{
    return st->typed_len > 0u || (st->filled & st->shown) != (st->has ? st->shown : 0u) ||
           (st->has && lnv_date_time_compare(st->draft, st->value) != 0);
}

/* The program has not been told yet that the user has finished with the value. */
static bool lnv_wdtp_owes_commit_(const LnvUiDateTimePickerState_ *st)
{
    return st->user_changed && (st->replaced || !lnv_wdtp_is_(st->has, st->value, st->base_has, st->base));
}

static void lnv_wdtp_settle_(LnvUiDateTimePickerState_ *st)
{
    st->base_has = st->has;
    st->base = st->value;
    st->user_changed = st->replaced = false;
}

static void lnv_wdtp_copy_parts_(LnvDateTime *to, const LnvDateTime *from, uint32_t bits)
{
    if ((bits & LNV_DATE_HAS_(YEAR)) != 0u) to->date.year = from->date.year;
    if ((bits & LNV_DATE_HAS_(MONTH)) != 0u) to->date.month = from->date.month;
    if ((bits & LNV_DATE_HAS_(DAY)) != 0u) to->date.day = from->date.day;
    if ((bits & LNV_DATE_HAS_(HOUR)) != 0u) to->time.hour = (uint8_t)(to->time.hour / 12u * 12u + from->time.hour % 12u);
    if ((bits & LNV_DATE_HAS_(AM_PM)) != 0u) to->time.hour = (uint8_t)(from->time.hour / 12u * 12u + to->time.hour % 12u);
    if ((bits & LNV_DATE_HAS_(MINUTE)) != 0u) to->time.minute = from->time.minute;
    if ((bits & LNV_DATE_HAS_(SECOND)) != 0u) to->time.second = from->time.second;
}

/* ==== What the box shows ===================================================================== */

static void lnv_wdtp_add_(LnvUiDateTimePickerState_ *st, size_t *len, uint32_t token, uint32_t block, const char *text, size_t text_len)
{
    LnvWdtpPiece_ *p = st->piece_count > 0u ? &st->pieces[st->piece_count - 1u] : NULL;
    if (*len + text_len >= sizeof(st->text)) return;   /* cannot be: see `text` */
    if (token != LNV_DATE_TOKEN_TEXT_ || p == NULL || p->token != LNV_DATE_TOKEN_TEXT_ || p->block != block) {
        if (st->piece_count >= LNV_WDTP_MAX_PIECES_) return;
        p = &st->pieces[st->piece_count++];
        memset(p, 0, sizeof(*p));
        p->token = (uint8_t)token;
        p->block = (uint8_t)block;
        p->at = (uint16_t)*len;
    }
    memcpy(st->text + *len, text, text_len);
    *len += text_len;
    p->len = (uint16_t)(*len - p->at);
}

static void lnv_wdtp_add_pattern_(LnvUiDateTimePickerState_ *st, const LnvDateStyle *style, const char *pattern, uint32_t block, size_t *len)
{
    LnvDatePattern_ p;
    LnvStr text;
    LnvDateToken_ token;
    const uint32_t hour12 = st->draft.time.hour % 12u == 0u ? 12u : st->draft.time.hour % 12u;
    p.at = pattern;
    p.quoted = false;
    while ((token = lnv_date_pattern_next_(&p, &text)) > LNV_DATE_TOKEN_BAD_) {
        char number[16];
        const char *s = number;
        uint32_t v = 0u;
        if (token == LNV_DATE_TOKEN_TEXT_) {
            lnv_wdtp_add_(st, len, token, block, text.ptr, text.len);
            continue;
        }
        st->shown |= LNV_WDTP_BIT_(token);
        switch (token) {
        case LNV_DATE_TOKEN_YEAR_: v = (uint32_t)st->draft.date.year; break;
        case LNV_DATE_TOKEN_MONTH_: v = st->draft.date.month; break;
        case LNV_DATE_TOKEN_DAY_: v = st->draft.date.day; break;
        case LNV_DATE_TOKEN_HOUR_: v = st->draft.time.hour; break;
        case LNV_DATE_TOKEN_HOUR12_: v = hour12; break;
        case LNV_DATE_TOKEN_MINUTE_: v = st->draft.time.minute; break;
        case LNV_DATE_TOKEN_SECOND_: v = st->draft.time.second; break;
        default: break;
        }
        if (token == st->part && st->typed_len > 0u) s = st->typed;
        else if ((st->filled & LNV_WDTP_BIT_(token)) == 0u) s = LNV_WDTP_EN_DASH_;
        else if (token == LNV_DATE_TOKEN_AM_PM_) s = st->draft.time.hour < 12u ? style->am : style->pm;
        else (void)snprintf(number, sizeof(number), "%0*u", (int)text.len, (unsigned)v);
        lnv_wdtp_add_(st, len, token, block, s, strlen(s));
    }
}

/* Take the text apart anew; the same draft and style give the same text in the same place. */
static void lnv_wdtp_build_(const LnvUi *ui, LnvUiDateTimePickerState_ *st)
{
    const LnvDateStyle *style = lnv_ui_date_style_(ui);
    size_t len = 0u;
    uint32_t i, first = 0u;
    st->piece_count = 0u;
    st->shown = 0u;
    if (st->parts != LNV_PROP_PARTS_TIME) lnv_wdtp_add_pattern_(st, style, style->date, LNV_WDTP_DATE_BLOCK_, &len);
    if (st->parts == LNV_PROP_PARTS_DATE_TIME) lnv_wdtp_add_(st, &len, LNV_DATE_TOKEN_TEXT_, LNV_WDTP_GAP_BLOCK_, "  ", 2u);
    if (st->parts != LNV_PROP_PARTS_DATE) lnv_wdtp_add_pattern_(st, style, st->seconds ? style->time_seconds : style->time, LNV_WDTP_TIME_BLOCK_, &len);
    st->text[len] = '\0';
    for (i = st->piece_count; i > 0u; --i) {
        if (st->pieces[i - 1u].token == st->part) return;
        if (st->pieces[i - 1u].token != LNV_DATE_TOKEN_TEXT_) first = st->pieces[i - 1u].token;
    }
    st->part = (uint8_t)first;   /* another style, or other `parts` */
}

static const LnvWdtpPiece_ *lnv_wdtp_current_(const LnvUiDateTimePickerState_ *st)
{
    uint32_t i;
    for (i = 0u; i < st->piece_count; ++i) {
        if (st->pieces[i].token == st->part) return &st->pieces[i];
    }
    return NULL;
}

typedef struct LnvWdtpGeom_ {
    bool rtl;
    LnvRect up, down, opener;   /* those that the box does not have are empty */
    LnvRect text;
} LnvWdtpGeom_;

static LnvWdtpGeom_ lnv_wdtp_geom_(const LnvUiNode_ *n, const LnvUiDateTimePickerState_ *st, LnvRect box)
{
    LnvWdtpGeom_ g;
    LnvRect r = lnv_w_content_rect_(n, box);
    const bool stepper = st->parts == LNV_PROP_PARTS_TIME;
    const float w = fminf(stepper ? LNV_WDTP_STEPPER_W_ : LNV_WDTP_OPENER_W_, box.w * 0.5f), pad = fminf(LNV_WDTP_PAD_, box.w * 0.1f);
    LnvRect b;
    memset(&g, 0, sizeof(g));
    g.rtl = n->layout_cache.direction == 2u;
    b = lnv_rect(g.rtl ? box.x : box.x + box.w - w, box.y, w, box.h);
    if (stepper) {
        g.up = lnv_rect(b.x, b.y, b.w, b.h * 0.5f);
        g.down = lnv_rect(b.x, b.y + b.h * 0.5f, b.w, b.h * 0.5f);
    } else {
        g.opener = b;
    }
    if (g.rtl) {
        const float left = fmaxf(r.x, b.x + b.w) + 4.0f;
        g.text = lnv_rect(left, r.y, fmaxf(0.0f, r.x + r.w - pad - left), r.h);
    } else {
        g.text = lnv_rect(r.x + pad, r.y, fmaxf(0.0f, fminf(r.x + r.w, b.x) - 4.0f - r.x - pad), r.h);
    }
    return g;
}

static LnvUiTextParams_ lnv_wdtp_text_params_(const char *text, size_t len)
{
    LnvUiTextParams_ tp;
    memset(&tp, 0, sizeof(tp));
    tp.text = text;
    tp.text_len = len;
    tp.max_lines = 1u;
    tp.align = 3u;       /* left */
    tp.direction = 1u;   /* "MM. dd." is that way round in every language; the date and the time change places below */
    return tp;
}

static bool lnv_wdtp_is_at_(const LnvWdtpPiece_ *p, uint32_t place, bool rtl)
{
    return p->block == (rtl ? LNV_WDTP_TIME_BLOCK_ - place : place);
}

/* Where the pieces are. */
static void lnv_wdtp_place_(LnvUi *ui, const LnvUiNode_ *n, LnvUiDateTimePickerState_ *st, const LnvWdtpGeom_ *g)
{
    const LnvWdtpPiece_ *cur;
    float x = 0.0f, shift;
    uint32_t i, place;
    for (place = 0u; place < 3u; ++place) {
        for (i = 0u; i < st->piece_count; ++i) {
            LnvWdtpPiece_ *p = &st->pieces[i];
            LnvUiTextParams_ tp;
            if (!lnv_wdtp_is_at_(p, place, g->rtl)) continue;
            tp = lnv_wdtp_text_params_(st->text + p->at, p->len);
            p->w = lnv_w_text_cache_measure_(ui, n, &st->tc[i], &tp).size.x;
            p->x = x;
            x += p->w;
        }
    }
    shift = g->rtl ? g->text.x + g->text.w - x : g->text.x;
    cur = lnv_wdtp_current_(st);
    if (x > g->text.w && cur != NULL && (n->states & LNV_STATE_FOCUSED) != 0u) {   /* not enough room: the current part is in it */
        shift = fminf(shift, g->text.x + g->text.w - cur->x - cur->w);
        shift = fmaxf(shift, g->text.x - cur->x);
    }
    for (i = 0u; i < st->piece_count; ++i) st->pieces[i].x += shift;
}

/* The next part in the given direction on the screen, or the one that there is. */
static uint32_t lnv_wdtp_neighbour_(const LnvUiDateTimePickerState_ *st, bool rtl, int dir)
{
    uint32_t order[LNV_WDTP_MAX_PIECES_], count = 0u, i, place, at = 0u;
    for (place = 0u; place < 3u; ++place) {
        for (i = 0u; i < st->piece_count; ++i) {
            const LnvWdtpPiece_ *p = &st->pieces[i];
            if (p->token == LNV_DATE_TOKEN_TEXT_ || !lnv_wdtp_is_at_(p, place, rtl)) continue;
            if (p->token == st->part) at = count;
            order[count++] = p->token;
        }
    }
    if (count == 0u) return 0u;
    if (dir < 0) return order[at > 0u ? at - 1u : 0u];
    return order[at + 1u < count ? at + 1u : at];
}

static uint8_t lnv_wdtp_hit_(const LnvWdtpGeom_ *g, LnvVec2 pt)
{
    const LnvRect *r[3];
    uint32_t i;
    r[0] = &g->up;
    r[1] = &g->down;
    r[2] = &g->opener;
    for (i = 0u; i < 3u; ++i) {
        if (r[i]->w > 0.0f && pt.x >= r[i]->x && pt.x < r[i]->x + r[i]->w && pt.y >= r[i]->y && pt.y < r[i]->y + r[i]->h) return (uint8_t)(i + 1u);
    }
    return LNV_WDTP_IN_TEXT_;
}

static LnvWdtpGeom_ lnv_wdtp_local_geom_(const LnvUiNode_ *n, const LnvUiDateTimePickerState_ *st)
{
    return lnv_wdtp_geom_(n, st, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
}

/* The on-screen keyboard and the input method, at the current part. */
static void lnv_wdtp_text_input_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvWdtpPiece_ *cur;
    LnvWdtpGeom_ g;
    LnvWidgetSelf self;
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    if (n == NULL || (n->states & LNV_STATE_FOCUSED) == 0u) return;
    g = lnv_wdtp_local_geom_(n, st);
    lnv_wdtp_place_(ui, n, st, &g);
    cur = lnv_wdtp_current_(st);
    self.ui = ui;
    self.node = node;
    self.state = st;
    cfg.enabled = true;
    cfg.autocorrect = false;
    cfg.kind = LNV_TEXT_INPUT_NUMBER;
    cfg.caret_dip = lnv_rect(cur != NULL ? cur->x : g.text.x, g.text.y, cur != NULL ? cur->w : 1.0f, g.text.h);
    lnv_widget_set_text_input_ex(&self, &cfg);
}

/* After every change of the draft or of the current part. */
static void lnv_wdtp_redraw_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st)
{
    char was[sizeof(st->text)];
    memcpy(was, st->text, sizeof(was));
    lnv_wdtp_build_(ui, st);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (strcmp(was, st->text) != 0) lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
    if (ui->focused_node.id == node.id) lnv_uisem_notify_text_sel_(ui, node);
}

static void lnv_wdtp_go_to_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, uint32_t part)
{
    if (part == st->part) return;
    st->part = (uint8_t)part;
    lnv_wdtp_redraw_(ui, node, st);
    lnv_wdtp_text_input_(ui, node, st);
}

/* ==== The popup, 1: what it shows ============================================================ */

static void lnv_wdtp_sync_popup_(LnvUi *ui, LnvUiDateTimePickerState_ *st)
{
    LnvUiDateTimePickerState_ *time;
    if (!st->is_open) return;
    {
        LnvWcalShown_ s;
        s.date = st->has ? lnv_wcal_day_(st->value.date) : -1;
        s.min_day = st->has_min ? lnv_wcal_day_(st->min.date) : -1;
        s.max_day = st->has_max ? lnv_wcal_day_(st->max.date) : -1;
        s.today = st->today;
        s.first_day = st->first_day;
        s.week_numbers = st->week_numbers;
        lnv_wcal_show_hosted_(ui, st->calendar, &s);
    }
    time = lnv_wdtp_state_(ui, st->time);
    if (time == NULL) return;
    if (time->seconds != st->seconds) lnv_ui_mark_node_dirty_handle_(ui, st->time, LNV_UI_DIRTY_MEASURE);
    time->seconds = st->seconds;
    time->has = st->has;
    time->value = lnv_wdtp_only_shown_(time, st->value);
    lnv_wdtp_drop_draft_(time);
    lnv_wdtp_redraw_(ui, st->time, time);
}

/* ==== Changes ================================================================================ */

/* Write the property. lnv_wdtp_reload_ then takes the value over. */
static LnvResult lnv_wdtp_write_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, bool has, LnvDateTime v)
{
    const LnvDateParts time = LNV_DATE_PARTS_TIME | (st->seconds ? LNV_DATE_PARTS_SECONDS : 0u);
    char buf[24] = "";
    size_t len = 0u;
    LnvResult r = LNV_OK;
    if (has) {
        r = lnv_date_time_to_iso(v, st->parts == LNV_PROP_PARTS_DATE ? LNV_DATE_PARTS_DATE
                                    : st->parts == LNV_PROP_PARTS_TIME ? time : LNV_DATE_PARTS_DATE | time, buf, sizeof(buf), &len);
    }
    if (r != LNV_OK) return r;
    st->own_write = true;
    r = lnv_node_set_string_n(ui, node, LNV_PROP_DATE_TIME, buf, len);
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    st->own_write = false;
    return r;
}

/* Report that the user has finished, unless nothing has come of it. */
static void lnv_wdtp_commit_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st)
{
    const bool owed = lnv_wdtp_owes_commit_(st);
    if (st->is_open) return;
    lnv_wdtp_settle_(st);
    if (owed && st->writing) st->commit_waits = true;
    else if (owed) (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
}

/* Write a value and tell the program. While the popup is open the user has not finished. Get the state again after this. */
static void lnv_wdtp_put_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, bool has, LnvDateTime v, bool commit)
{
    const bool had_changed = st->user_changed;
    bool changed = !lnv_wdtp_is_(has, v, st->has, st->value);
    if (changed && st->told != NULL) {
        st->told(ui, st->host, v.time);   /* this control then gets what it has to show */
        st = lnv_wdtp_state_(ui, node);
        if (st == NULL) return;
        changed = false;
    }
    if (changed) {
        const bool outer = st->writing;
        LnvResult r;
        st->user_changed = true;   /* before a model that is bound can put something else in its place */
        st->writing = true;
        r = lnv_wdtp_write_(ui, node, st, has, v);
        st = lnv_wdtp_state_(ui, node);
        if (st == NULL) return;
        st->writing = outer;
        if (r != LNV_OK) {   /* no memory: as if nothing had been done */
            st->user_changed = had_changed;
            changed = false;
        }
    }
    lnv_wdtp_drop_draft_(st);
    lnv_wdtp_redraw_(ui, node, st);
    if (changed) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        st = lnv_wdtp_state_(ui, node);
        if (st == NULL) return;
        if (st->commit_waits && !st->writing) {
            st->commit_waits = false;
            (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
            st = lnv_wdtp_state_(ui, node);
            if (st == NULL) return;
        }
    }
    if (commit) lnv_wdtp_commit_(ui, node, st);
}

/* The user has made a value: put it between the limits first. */
static void lnv_wdtp_apply_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, bool has, LnvDateTime v, bool commit)
{
    if (has && st->has_min && lnv_date_time_compare(v, st->min) < 0) v = st->min;
    if (has && st->has_max && lnv_date_time_compare(v, st->max) > 0) v = st->max;
    if (st->has_min && st->has_max && lnv_date_time_compare(st->min, st->max) > 0) {   /* nothing is allowed */
        has = st->has;
        v = st->value;
    }
    lnv_wdtp_put_(ui, node, st, has, v, commit);
}

/* Put the typed digits into the draft. False: there are none, or only zeros where that is nothing. */
static bool lnv_wdtp_take_typed_(LnvUi *ui, LnvUiDateTimePickerState_ *st)
{
    const uint32_t bit = LNV_WDTP_BIT_(st->part);
    const size_t len = st->typed_len;
    uint32_t v = 0u, i;
    for (i = 0u; i < len; ++i) v = v * 10u + (uint32_t)(st->typed[i] - '0');
    st->typed_len = 0u;
    if (len == 0u || (v == 0u && st->part != LNV_DATE_TOKEN_YEAR_ && (bit & LNV_WDTP_DATE_BITS_) != 0u)) return false;
    switch (st->part) {
    case LNV_DATE_TOKEN_YEAR_: {
        int32_t y = (int32_t)v;
        if (len <= 2u) {   /* "26": the nearest year that is at most 20 years ahead */
            const int32_t now = lnv_wdtp_now_(ui, st).date.year;
            y += now - now % 100;
            if (y > now + 20 && y - 100 >= LNV_DATE_MIN_YEAR) y -= 100;
            else if (y + 100 <= now + 20 && y + 100 <= LNV_DATE_MAX_YEAR) y += 100;
        }
        if (y < LNV_DATE_MIN_YEAR || y > LNV_DATE_MAX_YEAR) return false;
        st->draft.date.year = y;
        break;
    }
    case LNV_DATE_TOKEN_MONTH_: st->draft.date.month = (uint8_t)v; break;
    case LNV_DATE_TOKEN_DAY_: st->draft.date.day = (uint8_t)v; break;
    case LNV_DATE_TOKEN_HOUR_:
        st->draft.time.hour = (uint8_t)v;
        st->filled |= LNV_DATE_HAS_(AM_PM);
        break;
    case LNV_DATE_TOKEN_HOUR12_: st->draft.time.hour = (uint8_t)(st->draft.time.hour / 12u * 12u + v % 12u); break;
    case LNV_DATE_TOKEN_MINUTE_: st->draft.time.minute = (uint8_t)v; break;
    case LNV_DATE_TOKEN_SECOND_: st->draft.time.second = (uint8_t)v; break;
    default: return false;
    }
    st->filled |= bit;
    return true;
}

static void lnv_wdtp_fit_day_(LnvDateTime *v)
{
    const uint32_t most = lnv_date_days_in_month(v->date.year, v->date.month);
    if (v->date.day > most) v->date.day = (uint8_t)most;
}

/*
 * A part has been typed, and the user goes on. The draft becomes the value as soon as it is one: "31" typed over a day in
 * February waits for the month, and a day before minDateTime for the year.
 */
static void lnv_wdtp_typed_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st)
{
    (void)lnv_wdtp_take_typed_(ui, st);
    if ((st->filled & st->shown) == st->shown && (st->parts == LNV_PROP_PARTS_TIME || lnv_date_is_valid(st->draft.date)) &&
        lnv_wdtp_in_limits_(st, st->draft)) {
        lnv_wdtp_apply_(ui, node, st, true, st->draft, false);
    } else {
        lnv_wdtp_redraw_(ui, node, st);
    }
}

/* The user has finished: the draft becomes the nearest value. `leaves`: with parts missing it is given up. */
static void lnv_wdtp_finish_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, bool leaves)
{
    const LnvDateTime none = {{0, 0u, 0u}, {0u, 0u, 0u}};
    uint32_t filled;
    if (!lnv_wdtp_is_pending_(st)) {   /* a value of the program stays as it is, also beyond the limits */
        lnv_wdtp_commit_(ui, node, st);
        return;
    }
    (void)lnv_wdtp_take_typed_(ui, st);
    filled = st->filled & st->shown;
    if (filled == st->shown) {
        LnvDateTime v = st->draft;
        if (st->parts != LNV_PROP_PARTS_TIME) lnv_wdtp_fit_day_(&v);
        lnv_wdtp_apply_(ui, node, st, true, v, true);
    } else if (filled == 0u && (st->allow_empty || !st->has)) {
        lnv_wdtp_apply_(ui, node, st, false, none, true);
    } else if (leaves) {
        lnv_wdtp_put_(ui, node, st, st->has, st->value, true);
    } else {
        lnv_wdtp_redraw_(ui, node, st);
    }
}

typedef enum LnvWdtpStep_ { LNV_WDTP_STEP_BY_, LNV_WDTP_STEP_FIRST_, LNV_WDTP_STEP_LAST_ } LnvWdtpStep_;

static int32_t lnv_wdtp_stepped_(LnvWdtpStep_ how, int32_t v, int32_t delta, int32_t first, int32_t count)
{
    if (how == LNV_WDTP_STEP_FIRST_) return first;
    if (how == LNV_WDTP_STEP_LAST_) return first + count - 1;
    v = (v - first + delta) % count;
    return first + (v < 0 ? v + count : v);
}

/* Change the current part only: it goes round, and nothing is carried over. */
static void lnv_wdtp_step_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, LnvWdtpStep_ how, int32_t delta)
{
    LnvDateTime *d = &st->draft;
    const uint32_t bit = LNV_WDTP_BIT_(st->part);
    uint32_t missing;
    (void)lnv_wdtp_take_typed_(ui, st);
    st->moved_on = false;
    missing = st->shown & ~st->filled;
    if (missing != 0u) {
        const LnvDateTime from = st->has ? st->value : lnv_wdtp_now_(ui, st);
        const uint32_t half = (missing & LNV_DATE_HAS_(HOUR)) != 0u ? ~st->shown & LNV_DATE_HAS_(AM_PM) : 0u;   /* the clock of 24 hours */
        lnv_wdtp_copy_parts_(d, &from, missing | half);
        st->filled |= missing;
        if ((missing & bit) != 0u && how == LNV_WDTP_STEP_BY_) delta = 0;   /* first to today */
    }
    switch (st->part) {
    case LNV_DATE_TOKEN_YEAR_: d->date.year = lnv_wdtp_stepped_(how, d->date.year, delta, LNV_DATE_MIN_YEAR, LNV_DATE_MAX_YEAR); break;
    case LNV_DATE_TOKEN_MONTH_: d->date.month = (uint8_t)lnv_wdtp_stepped_(how, d->date.month, delta, 1, 12); break;
    case LNV_DATE_TOKEN_DAY_:
        lnv_wdtp_fit_day_(d);
        d->date.day = (uint8_t)lnv_wdtp_stepped_(how, d->date.day, delta, 1, (int32_t)lnv_date_days_in_month(d->date.year, d->date.month));
        break;
    case LNV_DATE_TOKEN_HOUR_: d->time.hour = (uint8_t)lnv_wdtp_stepped_(how, d->time.hour, delta, 0, 24); break;
    case LNV_DATE_TOKEN_HOUR12_: d->time.hour = (uint8_t)(d->time.hour / 12u * 12u + (uint32_t)lnv_wdtp_stepped_(how, d->time.hour % 12u, delta, 0, 12)); break;
    case LNV_DATE_TOKEN_MINUTE_: d->time.minute = (uint8_t)lnv_wdtp_stepped_(how, d->time.minute, delta, 0, 60); break;
    case LNV_DATE_TOKEN_SECOND_: d->time.second = (uint8_t)lnv_wdtp_stepped_(how, d->time.second, delta, 0, 60); break;
    case LNV_DATE_TOKEN_AM_PM_: d->time.hour = (uint8_t)(d->time.hour % 12u + 12u * (uint32_t)lnv_wdtp_stepped_(how, d->time.hour / 12u, delta, 0, 2)); break;
    default: return;
    }
    if (st->parts != LNV_PROP_PARTS_TIME) lnv_wdtp_fit_day_(d);
    lnv_wdtp_apply_(ui, node, st, true, *d, true);
}

/* ==== Typing ================================================================================= */

/* The greatest number that a part can have; 0: none. */
static uint32_t lnv_wdtp_most_(uint32_t part)
{
    switch (part) {
    case LNV_DATE_TOKEN_YEAR_: return LNV_DATE_MAX_YEAR;
    case LNV_DATE_TOKEN_MONTH_:
    case LNV_DATE_TOKEN_HOUR12_: return 12u;
    case LNV_DATE_TOKEN_DAY_: return 31u;
    case LNV_DATE_TOKEN_HOUR_: return 23u;
    case LNV_DATE_TOKEN_MINUTE_:
    case LNV_DATE_TOKEN_SECOND_: return 59u;
    default: return 0u;
    }
}

static void lnv_wdtp_type_digit_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, char c)
{
    const uint32_t most = lnv_wdtp_most_(st->part), digits = most > 99u ? 4u : 2u, part = st->part;
    uint32_t v = 0u, i;
    if (most == 0u) return;
    for (i = 0u; i < st->typed_len; ++i) v = v * 10u + (uint32_t)(st->typed[i] - '0');
    if (v * 10u + (uint32_t)(c - '0') > most) {   /* "1" and then "5" as a month: the 5 */
        st->typed_len = 0u;
        v = 0u;
    }
    st->typed[st->typed_len++] = c;
    st->typed[st->typed_len] = '\0';
    v = v * 10u + (uint32_t)(c - '0');
    if (st->typed_len < digits && (v == 0u || v * 10u <= most)) {
        lnv_wdtp_redraw_(ui, node, st);
        return;
    }
    if (v == 0u && (LNV_WDTP_BIT_(part) & LNV_WDTP_DATE_BITS_) != 0u) {   /* "00" is no day */
        st->typed_len = 0u;
        lnv_wdtp_redraw_(ui, node, st);
        return;
    }
    lnv_wdtp_typed_(ui, node, st);
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL || st->part != part) return;
    lnv_wdtp_go_to_(ui, node, st, lnv_wdtp_neighbour_(st, false, 1));   /* in the order of reading */
    st->moved_on = st->part != part;
}

/* ASCII '0'..'9' for any Unicode decimal digit (General_Category=Nd, Unicode 17.0), or '\0'. */
static char lnv_wdtp_digit_(uint32_t cp)
{
    static const uint32_t k_zero[] = {
        0x0660u, 0x06F0u, 0x07C0u, 0x0966u, 0x09E6u, 0x0A66u, 0x0AE6u, 0x0B66u,
        0x0BE6u, 0x0C66u, 0x0CE6u, 0x0D66u, 0x0DE6u, 0x0E50u, 0x0ED0u, 0x0F20u,
        0x1040u, 0x1090u, 0x17E0u, 0x1810u, 0x1946u, 0x19D0u, 0x1A80u, 0x1A90u,
        0x1B50u, 0x1BB0u, 0x1C40u, 0x1C50u, 0xA620u, 0xA8D0u, 0xA900u, 0xA9D0u,
        0xA9F0u, 0xAA50u, 0xABF0u, 0xFF10u, 0x104A0u, 0x10D30u, 0x10D40u, 0x11066u,
        0x110F0u, 0x11136u, 0x111D0u, 0x112F0u, 0x11450u, 0x114D0u, 0x11650u, 0x116C0u,
        0x116D0u, 0x116DAu, 0x11730u, 0x118E0u, 0x11950u, 0x11BF0u, 0x11C50u, 0x11D50u,
        0x11DA0u, 0x11DE0u, 0x11F50u, 0x16130u, 0x16A60u, 0x16AC0u, 0x16B50u, 0x16D70u,
        0x1CCF0u, 0x1D7CEu, 0x1D7D8u, 0x1D7E2u, 0x1D7ECu, 0x1D7F6u, 0x1E140u, 0x1E2F0u,
        0x1E4F0u, 0x1E5F1u, 0x1E950u, 0x1FBF0u,
    };
    size_t lo = 0u, hi = sizeof(k_zero) / sizeof(k_zero[0]);
    if (cp >= '0' && cp <= '9') return (char)cp;
    if (cp < k_zero[0]) return '\0';
    while (lo + 1u < hi) {
        const size_t mid = lo + (hi - lo) / 2u;
        if (k_zero[mid] <= cp) lo = mid;
        else hi = mid;
    }
    return cp - k_zero[lo] < 10u ? (char)('0' + (cp - k_zero[lo])) : '\0';
}

static uint32_t lnv_wdtp_first_cp_(const char *s)
{
    size_t off = 0u;
    if (s == NULL || *s == '\0') return 0u;
    return lnv_utf8_decode(s, strlen(s), &off);
}

/* "a" or "p", or how the word in the style begins if that says which one it is. -1: neither. */
static int lnv_wdtp_am_pm_(const LnvUi *ui, uint32_t cp)
{
    const LnvDateStyle *style = lnv_ui_date_style_(ui);
    const uint32_t f = lnv_w_fold_cp_(cp);
    const uint32_t am0 = lnv_wdtp_first_cp_(style->am), pm0 = lnv_wdtp_first_cp_(style->pm);
    const bool am = am0 != 0u && lnv_w_fold_cp_(am0) == f;
    const bool pm = pm0 != 0u && lnv_w_fold_cp_(pm0) == f;
    if (am != pm) return pm ? 1 : 0;
    if (f == 'a' || f == 'p') return f == 'p' ? 1 : 0;
    return -1;
}

static void lnv_wdtp_type_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, const char *text)
{
    const size_t total = strlen(text);
    size_t off = 0u;
    while (st != NULL && off < total) {
        const uint32_t cp = lnv_utf8_decode(text, total, &off);
        const char digit = lnv_wdtp_digit_(cp);
        if (digit != '\0') {
            st->moved_on = false;
            lnv_wdtp_type_digit_(ui, node, st, digit);
        } else if (cp == '/' || cp == '.' || cp == ':' || cp == '-' || cp == ' ') {
            if (!st->moved_on) {
                lnv_wdtp_typed_(ui, node, st);
                st = lnv_wdtp_state_(ui, node);
                if (st == NULL) return;
                lnv_wdtp_go_to_(ui, node, st, lnv_wdtp_neighbour_(st, false, 1));
            }
            st->moved_on = false;
        } else if ((st->shown & LNV_DATE_HAS_(AM_PM)) != 0u) {
            const int pm = lnv_wdtp_am_pm_(ui, cp);
            if (pm >= 0) {
                (void)lnv_wdtp_take_typed_(ui, st);
                st->draft.time.hour = (uint8_t)(st->draft.time.hour % 12u + (pm != 0 ? 12u : 0u));
                st->filled |= LNV_DATE_HAS_(AM_PM);
                lnv_wdtp_typed_(ui, node, st);
            }
        }
        st = lnv_wdtp_state_(ui, node);
    }
}

/* ==== Pasting (KI-2119) ====================================================================== */

static bool lnv_wdtp_is_space_(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool lnv_wdtp_read_digits_(const char *s, size_t len, size_t *io_at, uint32_t min_d, uint32_t max_d, uint32_t *out)
{
    size_t at = *io_at;
    uint32_t count = 0u, v = 0u;
    while (count < max_d && at < len) {
        size_t next = at;
        const uint32_t cp = lnv_utf8_decode(s, len, &next);
        const char d = lnv_wdtp_digit_(cp);
        if (d == '\0') break;
        v = v * 10u + (uint32_t)(d - '0');
        at = next;
        ++count;
    }
    if (count < min_d) return false;
    *io_at = at;
    *out = v;
    return true;
}

static bool lnv_wdtp_match_folded_(const char *s, size_t len, size_t *io_at, const char *word)
{
    const size_t wlen = word != NULL ? strlen(word) : 0u;
    size_t at = *io_at, wat = 0u;
    if (wlen == 0u) return false;
    while (wat < wlen) {
        uint32_t wcp, scp;
        if (at >= len) return false;
        wcp = lnv_utf8_decode(word, wlen, &wat);
        scp = lnv_utf8_decode(s, len, &at);
        if (lnv_w_fold_cp_(wcp) != lnv_w_fold_cp_(scp)) return false;
    }
    *io_at = at;
    return true;
}

static bool lnv_wdtp_match_lit_(const char *s, size_t len, size_t *io_at, const char *lit, size_t lit_len)
{
    size_t at = *io_at, i = 0u;
    while (i < lit_len) {
        if (lnv_wdtp_is_space_(lit[i])) {
            while (i < lit_len && lnv_wdtp_is_space_(lit[i])) ++i;
            if (at >= len || !lnv_wdtp_is_space_(s[at])) return false;
            while (at < len && lnv_wdtp_is_space_(s[at])) ++at;
        } else {
            if (at >= len || s[at] != lit[i]) return false;
            ++at;
            ++i;
        }
    }
    *io_at = at;
    return true;
}

static bool lnv_wdtp_parse_pattern_(const LnvDateStyle *style, const char *pattern, const char *s, size_t len,
                                    size_t *io_at, LnvDateTime *io_v)
{
    LnvDatePattern_ p;
    LnvStr text;
    LnvDateToken_ token;
    size_t at = *io_at;
    LnvDateTime v = *io_v;
    bool has_date = false, has_h12 = false, has_h24 = false;
    uint32_t h12 = 0u, h24 = 0u;
    int ampm = -1;

    p.at = pattern;
    p.quoted = false;
    while ((token = lnv_date_pattern_next_(&p, &text)) != LNV_DATE_TOKEN_END_) {
        uint32_t num = 0u;
        if (token == LNV_DATE_TOKEN_BAD_) return false;
        if (token == LNV_DATE_TOKEN_TEXT_) {
            if (!lnv_wdtp_match_lit_(s, len, &at, text.ptr, text.len)) return false;
            continue;
        }
        switch (token) {
        case LNV_DATE_TOKEN_YEAR_:
            if (!lnv_wdtp_read_digits_(s, len, &at, 4u, 4u, &num) ||
                num < (uint32_t)LNV_DATE_MIN_YEAR || num > (uint32_t)LNV_DATE_MAX_YEAR) {
                return false;
            }
            v.date.year = (int32_t)num;
            has_date = true;
            break;
        case LNV_DATE_TOKEN_MONTH_:
            if (!lnv_wdtp_read_digits_(s, len, &at, 1u, 2u, &num) || num < 1u || num > 12u) return false;
            v.date.month = (uint8_t)num;
            has_date = true;
            break;
        case LNV_DATE_TOKEN_DAY_:
            if (!lnv_wdtp_read_digits_(s, len, &at, 1u, 2u, &num) || num < 1u || num > 31u) return false;
            v.date.day = (uint8_t)num;
            has_date = true;
            break;
        case LNV_DATE_TOKEN_HOUR_:
            if (!lnv_wdtp_read_digits_(s, len, &at, 1u, 2u, &num) || num > 23u) return false;
            h24 = num;
            has_h24 = true;
            break;
        case LNV_DATE_TOKEN_HOUR12_:
            if (!lnv_wdtp_read_digits_(s, len, &at, 1u, 2u, &num) || num < 1u || num > 12u) return false;
            h12 = num;
            has_h12 = true;
            break;
        case LNV_DATE_TOKEN_MINUTE_:
            if (!lnv_wdtp_read_digits_(s, len, &at, 1u, 2u, &num) || num > 59u) return false;
            v.time.minute = (uint8_t)num;
            break;
        case LNV_DATE_TOKEN_SECOND_:
            if (!lnv_wdtp_read_digits_(s, len, &at, 1u, 2u, &num) || num > 59u) return false;
            v.time.second = (uint8_t)num;
            break;
        case LNV_DATE_TOKEN_AM_PM_: {
            const size_t am_len = strlen(style->am), pm_len = strlen(style->pm);
            if (am_len == 0u && pm_len == 0u) {
                ampm = 0;
            } else if (pm_len > am_len) {
                if (lnv_wdtp_match_folded_(s, len, &at, style->pm)) ampm = 1;
                else if (lnv_wdtp_match_folded_(s, len, &at, style->am)) ampm = 0;
                else return false;
            } else {
                if (lnv_wdtp_match_folded_(s, len, &at, style->am)) ampm = 0;
                else if (lnv_wdtp_match_folded_(s, len, &at, style->pm)) ampm = 1;
                else return false;
            }
            break;
        }
        default: return false;
        }
    }
    if (has_h12) {
        if (ampm < 0) return false;
        v.time.hour = (uint8_t)((h12 % 12u) + (ampm == 1 ? 12u : 0u));
    } else if (has_h24) {
        if (ampm >= 0 && (h24 >= 12u) != (ampm == 1)) return false;
        v.time.hour = (uint8_t)h24;
    }
    if (has_date && !lnv_date_is_valid(v.date)) return false;
    *io_at = at;
    *io_v = v;
    return true;
}

static bool lnv_wdtp_parse_time_style_(const LnvDateStyle *style, bool seconds, const char *s, size_t len,
                                       size_t at, LnvDateTime *io_v)
{
    const char *p0 = seconds ? style->time_seconds : style->time;
    const char *p1 = seconds ? style->time : style->time_seconds;
    LnvDateTime v = *io_v;
    size_t pos = at;
    if (lnv_wdtp_parse_pattern_(style, p0, s, len, &pos, &v) && pos == len) {
        *io_v = v;
        return true;
    }
    v = *io_v;
    pos = at;
    if (lnv_wdtp_parse_pattern_(style, p1, s, len, &pos, &v) && pos == len) {
        *io_v = v;
        return true;
    }
    return false;
}

static bool lnv_wdtp_parse_paste_(const LnvUi *ui, const LnvUiDateTimePickerState_ *st, const char *text, size_t len,
                                  LnvDateTime *out)
{
    const LnvDateStyle *style = lnv_ui_date_style_(ui);
    LnvDateTime v;
    bool has = false;
    size_t at = 0u;

    while (len > 0u && lnv_wdtp_is_space_(text[0])) { ++text; --len; }
    while (len > 0u && lnv_wdtp_is_space_(text[len - 1u])) --len;
    if (len == 0u) return false;

    /* 1. ISO 8601 (with 'T' or space between date and time). */
    if (lnv_wdtp_read_(st, LNV_PROP_DATE_TIME, text, len, &has, &v) && has) {
        *out = v;
        return true;
    }
    if (len >= 16u && len <= 19u && text[10] == ' ') {
        char iso[24];
        memcpy(iso, text, len);
        iso[10] = 'T';
        if (lnv_wdtp_read_(st, LNV_PROP_DATE_TIME, iso, len, &has, &v) && has) {
            *out = v;
            return true;
        }
    }

    /* 2. Current LnvDateStyle format. */
    memset(&v, 0, sizeof(v));
    if (st->parts == LNV_PROP_PARTS_TIME) {
        if (lnv_wdtp_parse_time_style_(style, st->seconds, text, len, 0u, &v)) {
            *out = lnv_wdtp_only_shown_(st, v);
            return true;
        }
        /* Also accept full date+time in the current style and take its time part, matching ISO behavior. */
        if (lnv_wdtp_parse_pattern_(style, style->date, text, len, &at, &v) && at < len &&
            (lnv_wdtp_is_space_(text[at]) || text[at] == 'T')) {
            if (text[at] == 'T') ++at;
            else while (at < len && lnv_wdtp_is_space_(text[at])) ++at;
            if (lnv_wdtp_parse_time_style_(style, st->seconds, text, len, at, &v)) {
                *out = lnv_wdtp_only_shown_(st, v);
                return true;
            }
        }
        return false;
    }
    if (!lnv_wdtp_parse_pattern_(style, style->date, text, len, &at, &v)) return false;
    if (st->parts == LNV_PROP_PARTS_DATE) {
        if (at == len) {
            *out = lnv_wdtp_only_shown_(st, v);
            return true;
        }
        if (lnv_wdtp_is_space_(text[at]) || text[at] == 'T') {
            if (text[at] == 'T') ++at;
            else while (at < len && lnv_wdtp_is_space_(text[at])) ++at;
            if (lnv_wdtp_parse_time_style_(style, st->seconds, text, len, at, &v)) {
                *out = lnv_wdtp_only_shown_(st, v);
                return true;
            }
        }
        return false;
    }
    if (at >= len || (!lnv_wdtp_is_space_(text[at]) && text[at] != 'T')) return false;
    if (text[at] == 'T') ++at;
    else while (at < len && lnv_wdtp_is_space_(text[at])) ++at;
    if (!lnv_wdtp_parse_time_style_(style, st->seconds, text, len, at, &v)) return false;
    *out = lnv_wdtp_only_shown_(st, v);
    return true;
}

static bool lnv_wdtp_is_paste_key_(LnvKey key, LnvKeyMods mods)
{
    const LnvKeyMods m = mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT | LNV_MOD_PRIMARY);
#if defined(__APPLE__)
    const bool primary = (m & (LNV_MOD_SUPER | LNV_MOD_PRIMARY)) != 0u &&
                         (m & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SHIFT)) == 0u;
#else
    const bool primary = (m & (LNV_MOD_CTRL | LNV_MOD_PRIMARY)) != 0u &&
                         (m & (LNV_MOD_SUPER | LNV_MOD_ALT | LNV_MOD_SHIFT)) == 0u;
#endif
    return primary && (key == (LnvKey)'v' || key == (LnvKey)'V');
}

static void lnv_wdtp_paste_(LnvUi *ui, LnvNode node)
{
    LnvStrBuf sb;
    LnvUiDateTimePickerState_ *st;
    LnvDateTime v;
    if (!ui->has_host || ui->host.get_clipboard_text == NULL) return;
    lnv_strbuf_init(&sb, ui->alloc);
    if (ui->host.get_clipboard_text(ui->host.user, &sb) == LNV_OK && sb.len > 0u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
        st = lnv_wdtp_state_(ui, node);
        if (st != NULL && n != NULL && (n->states & LNV_STATE_DISABLED) == 0u &&
            lnv_wdtp_parse_paste_(ui, st, sb.data, sb.len, &v)) {
            lnv_wdtp_apply_(ui, node, st, true, v, true);
        }
    }
    lnv_strbuf_destroy(&sb);
}

/* ==== The popup, 2: opening and closing ====================================================== */

/* The property follows; the program may have bound it. */
static LnvResult lnv_wdtp_write_open_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, bool open)
{
    LnvResult r;
    if (st->wants_open == open) return LNV_OK;
    st->own_write = true;
    r = lnv_node_set_bool(ui, node, LNV_PROP_OPEN, open);
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    st->own_write = false;
    return r;
}

static void lnv_wdtp_on_closed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvNode node = *(const LnvNode *)user;
    const LnvPopupClosedEventArgs *args = (const LnvPopupClosedEventArgs *)ev->args;
    LnvUiDateTimePickerState_ *st = lnv_wdtp_state_(ui, node);
    bool base_has, had, changed, replaced;
    LnvDateTime base, value;
    if (st == NULL || !st->is_open) return;
    base_has = st->base_has;
    base = st->base;
    had = st->has;
    value = st->value;
    changed = st->user_changed;
    replaced = st->replaced;
    st->is_open = false;
    st->closing_open = true;
    lnv_uisem_notify_state_(ui, lnv_semantic_id_node(node), LNV_SEM_STATE_EXPANDED, 0u);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    (void)lnv_wdtp_write_open_(ui, node, st, false);
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL) return;
    st->closing_open = false;
    if (st->is_open) {   /* the program has opened it again at once: the choosing goes on, and is not committed yet */
        const bool same = lnv_wdtp_is_(st->has, st->value, had, value);
        if (same) {
            st->base_has = base_has;
            st->base = base;
        }
        st->replaced = replaced || (changed && !same);
        st->user_changed = changed;
        return;
    }
    if (args != NULL && args->reason == LNV_POPUP_CLOSE_ESCAPE) {
        lnv_wdtp_put_(ui, node, st, st->base_has, st->base, false);   /* as it was, also beyond the limits */
        st = lnv_wdtp_state_(ui, node);
        if (st != NULL) lnv_wdtp_settle_(st);
    } else {
        lnv_wdtp_commit_(ui, node, st);
    }
}

static void lnv_wdtp_close_(LnvUi *ui, LnvNode node)
{
    const LnvUiDateTimePickerState_ *st = lnv_wdtp_state_(ui, node);
    if (st != NULL && st->is_open) lnv_ui_close_popup(ui, st->popup);
}

/* A day in the calendar. */
static void lnv_wdtp_on_day_(LnvUi *ui, LnvNode host, LnvDate date)
{
    LnvUiDateTimePickerState_ *st = lnv_wdtp_state_(ui, host);
    LnvDateTime v;
    if (st == NULL) return;
    v = st->has ? st->value : lnv_wdtp_now_(ui, st);
    v.date = date;
    lnv_wdtp_apply_(ui, host, st, true, v, false);
    st = lnv_wdtp_state_(ui, host);
    if (st != NULL && st->parts == LNV_PROP_PARTS_DATE) lnv_wdtp_close_(ui, host);
}

/* The time below the calendar. */
static void lnv_wdtp_on_time_(LnvUi *ui, LnvNode host, LnvTime time)
{
    LnvUiDateTimePickerState_ *st = lnv_wdtp_state_(ui, host);
    LnvDateTime v;
    if (st == NULL) return;
    v = st->has ? st->value : lnv_wdtp_now_(ui, st);
    v.time = time;
    lnv_wdtp_apply_(ui, host, st, true, v, false);
}

static bool lnv_wdtp_is_open_key_(LnvKey key, LnvKeyMods mods)
{
    mods &= LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT;
    return (key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + 3u) && mods == 0u) || ((key == LNV_KEY_DOWN || key == LNV_KEY_UP) && mods == LNV_MOD_ALT);
}

/* Keys that neither the calendar nor the time has used. */
static void lnv_wdtp_on_popup_key_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvNode node = *(const LnvNode *)user;
    const LnvUiDateTimePickerState_ *st = lnv_wdtp_state_(ui, node);
    LnvKey key;
    LnvKeyMods mods;
    if (st == NULL || ev->input == NULL) return;
    key = ev->input->u.key.key;
    mods = ev->input->u.key.mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT);
    if (lnv_wdtp_is_open_key_(key, mods) || (key == LNV_KEY_RETURN && mods == 0u)) {
        ev->handled = true;
        lnv_wdtp_close_(ui, node);
    } else if (key == LNV_KEY_TAB && (mods & ~(LnvKeyMods)LNV_MOD_SHIFT) == 0u) {
        const bool back = mods != 0u, in_time = st->time.id != 0u && ui->focused_node.id == st->time.id;
        if (st->time.id != 0u && back == in_time) {
            ev->handled = true;
            (void)lnv_node_focus(ui, back ? st->calendar : st->time, LNV_FOCUS_TAB);
        } else {   /* out of the popup: back to the box, and forward to what is behind it */
            ev->handled = back;
            lnv_wdtp_close_(ui, node);
        }
    }
}

static void lnv_wdtp_destroy_popup_(LnvUi *ui, LnvUiDateTimePickerState_ *st)
{
    LnvUiDateTimePickerState_ *time = lnv_wdtp_state_(ui, st->time);
    const LnvNode popup = st->popup;
    const LnvNode none = {0u};
    st->is_open = false;   /* nobody is told */
    st->popup = st->calendar = st->time = none;
    st->days.calendar = none;
    if (time != NULL) {
        time->told = NULL;
        lnv_wdtp_drop_draft_(time);
    }
    if (popup.id == 0u) return;
    lnv_ui_close_popup(ui, popup);
    if (lnv_ui_get_node_(ui, popup) != NULL) lnv_node_destroy(ui, popup);
}

static LnvResult lnv_wdtp_add_child_(LnvUi *ui, LnvNode parent, LnvWidgetClassId widget, LnvNode *out)
{
    LnvResult r = lnv_node_create(ui, widget, out);
    if (r != LNV_OK) return r;
    r = lnv_node_append(ui, parent, *out);
    if (r == LNV_OK) return LNV_OK;
    lnv_node_destroy(ui, *out);
    out->id = 0u;
    return r;
}

static LnvResult lnv_wdtp_make_popup_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st)
{
    const bool with_time = st->parts == LNV_PROP_PARTS_DATE_TIME;
    LnvUiDateTimePickerState_ *time;
    LnvNode column = {0u};
    LnvValue v;
    LnvResult r;
    if (lnv_ui_get_node_(ui, st->calendar) != NULL && lnv_ui_get_node_(ui, st->popup) != NULL &&
        with_time == (lnv_wdtp_state_(ui, st->time) != NULL)) {
        return LNV_OK;
    }
    lnv_wdtp_destroy_popup_(ui, st);
    st->self = node;
    r = lnv_node_create(ui, LNV_WIDGET_PANEL, &st->popup);
    if (r != LNV_OK) return r;
    r = lnv_wdtp_add_child_(ui, st->popup, LNV_WIDGET_COLUMN, &column);
    if (r == LNV_OK) r = lnv_wdtp_add_child_(ui, column, LNV_WIDGET_CALENDAR, &st->calendar);
    if (r == LNV_OK && with_time) r = lnv_wdtp_add_child_(ui, column, LNV_WIDGET_DATE_TIME_PICKER, &st->time);
    if (r == LNV_OK && with_time) r = lnv_node_set_enum(ui, st->time, LNV_PROP_PARTS, LNV_PROP_PARTS_TIME);
    if (r == LNV_OK) r = lnv_node_set_float(ui, column, LNV_PROP_GAP, LNV_WDTP_PAD_);
    if (r == LNV_OK) r = lnv_node_set_enum(ui, column, LNV_PROP_CROSS_ALIGN, LNV_PROP_CROSS_ALIGN_START);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness_all(LNV_WDTP_PAD_);
    if (r == LNV_OK) r = lnv_node_set(ui, st->popup, LNV_PROP_PADDING, &v);
    if (r == LNV_OK) r = lnv_node_on(ui, st->popup, LNV_UI_EVENT_POPUP_CLOSED, 0u, lnv_wdtp_on_closed_, &st->self, NULL);
    if (r == LNV_OK) r = lnv_node_on(ui, st->popup, LNV_UI_EVENT_KEY_DOWN, 0u, lnv_wdtp_on_popup_key_, &st->self, NULL);
    if (r != LNV_OK) {
        lnv_wdtp_destroy_popup_(ui, st);
        return r;
    }
    st->days.calendar = st->calendar;
    lnv_wcal_set_host_(ui, st->calendar, node, lnv_wdtp_on_day_, &st->days);
    time = lnv_wdtp_state_(ui, st->time);
    if (time != NULL) {
        time->host = node;
        time->told = lnv_wdtp_on_time_;
    }
    return LNV_OK;
}

static LnvResult lnv_wdtp_open_(LnvUi *ui, LnvNode node, LnvFocusReason reason)
{
    LnvUiDateTimePickerState_ *st = lnv_wdtp_state_(ui, node);
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvResult r;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (st->is_open || st->parts == LNV_PROP_PARTS_TIME) return LNV_OK;
    if (!st->closing_open && (lnv_wdtp_is_pending_(st) || lnv_wdtp_owes_commit_(st))) {   /* Escape in the popup does not take back what came before it */
        lnv_wdtp_finish_(ui, node, st, true);
        st = lnv_wdtp_state_(ui, node);
        if (st == NULL) return LNV_ERR_STALE_HANDLE;
        if (st->is_open || st->parts == LNV_PROP_PARTS_TIME) return LNV_OK;
    }
    r = lnv_wdtp_make_popup_(ui, node, st);
    if (r != LNV_OK) return r;
    lnv_w_style_popup_(ui, lnv_ui_get_node_(ui, node), st->popup);
    pd.content = st->popup;
    pd.anchor = node;
    pd.offset = lnv_vec2(0.0f, 2.0f);
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    r = lnv_ui_open_popup(ui, &pd);
    if (r != LNV_OK) return r;
    st->is_open = true;
    lnv_wcal_open_hosted_(ui, st->calendar);
    lnv_wdtp_sync_popup_(ui, st);
    r = lnv_wdtp_write_open_(ui, node, st, true);
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (r != LNV_OK) {
        st->is_open = false;
        lnv_ui_close_popup(ui, st->popup);
        return r;
    }
    if (!st->is_open) return LNV_OK; /* a bound model closed the popup immediately */
    lnv_uisem_notify_state_(ui, lnv_semantic_id_node(node), 0u, LNV_SEM_STATE_EXPANDED);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    (void)lnv_node_focus(ui, st->calendar, reason);
    return LNV_OK;
}

static void lnv_wdtp_open_by_user_(LnvUi *ui, LnvNode node, LnvFocusReason reason)
{
    const LnvResult r = lnv_wdtp_open_(ui, node, reason);
    if (r != LNV_OK && r != LNV_ERR_STALE_HANDLE) (void)lnv_ui_fail_(ui, r, "DateTimePicker: the calendar could not be opened");
}

/* ==== Widget callbacks ======================================================================= */

static LnvResult lnv_wdtp_init_(const LnvWidgetSelf *self)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->today = -1;
    lnv_wdtp_build_(self->ui, st);
    return LNV_OK;
}

static void lnv_wdtp_fini_(const LnvWidgetSelf *self)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    uint32_t i;
    if (st == NULL) return;
    lnv_wdtp_destroy_popup_(self->ui, st);
    for (i = 0u; i < LNV_WDTP_MAX_PIECES_; ++i) lnv_w_text_cache_fini_(self->ui, &st->tc[i]);
    for (i = 0u; i < 2u; ++i) lnv_w_text_cache_fini_(self->ui, &st->sample_tc[i]);
}

/* The text of a value with two digits everywhere. */
static float lnv_wdtp_sample_w_(LnvUi *ui, const LnvUiNode_ *n, LnvUiDateTimePickerState_ *st, uint32_t i)
{
    static const LnvDateTime samples[2] = {{{2000, 12u, 28u}, {22u, 58u, 58u}}, {{2000, 12u, 28u}, {10u, 58u, 58u}}};   /* PM, AM */
    const LnvDateStyle *style = lnv_ui_date_style_(ui);
    char buf[4u * LNV_DATE_STR_MAX_BYTES_];
    size_t len = 0u, more = 0u;
    LnvUiTextParams_ tp;
    if (st->parts != LNV_PROP_PARTS_TIME) (void)lnv_date_time_format(samples[i], style->date, style, buf, sizeof(buf), &len);
    if (st->parts == LNV_PROP_PARTS_DATE_TIME) {
        buf[len++] = ' ';   /* a date has at most 270 bytes, a time 520 */
        buf[len++] = ' ';
    }
    if (st->parts != LNV_PROP_PARTS_DATE &&
        lnv_date_time_format(samples[i], st->seconds ? style->time_seconds : style->time, style, buf + len, sizeof(buf) - len, &more) == LNV_OK) {
        len += more;
    }
    tp = lnv_wdtp_text_params_(buf, len);
    return lnv_w_text_cache_measure_(ui, n, &st->sample_tc[i], &tp).size.x;
}

/* As wide as the widest value, so that the box does not change its size with the value. */
static LnvMeasureResult lnv_wdtp_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvMeasureResult m;
    float w = 120.0f;
    lnv_ui_icon_mark_needed_(ui, "chevron-up");
    lnv_ui_icon_mark_needed_(ui, "chevron-down");
    if (st != NULL && n != NULL) {
        const bool time = st->parts == LNV_PROP_PARTS_TIME;
        w = lnv_wdtp_sample_w_(ui, n, st, 0u);
        if (st->parts != LNV_PROP_PARTS_DATE) w = fmaxf(w, lnv_wdtp_sample_w_(ui, n, st, 1u));
        w = fmaxf(ceilf(w + 2.0f * LNV_WDTP_PAD_ + (time ? LNV_WDTP_STEPPER_W_ : LNV_WDTP_OPENER_W_)), time ? 90.0f : 120.0f);
    }
    m.size.x = fmaxf(c.min_width, fminf(w, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(LNV_WDTP_HEIGHT_, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wdtp_draw_button_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect r, LnvRect fill, const char *icon, bool hovered, LnvColor8 fg)
{
    const float size = fminf(12.0f, fmaxf(6.0f, fminf(r.w - 2.0f, r.h * 0.6f)));
    if (hovered) {
        const LnvColor8 color = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(0xE4u, 0xE9u, 0xF2u, 0xFFu));
        const LnvPaint p = lnv_paint_solid(color);
        lnv_canvas_fill_rect(canvas, fill, &p);
        fg = lnv_w_on_fill_(ui, n, fg, color);
    }
    lnv_ui_icon_draw_(ui, canvas, icon, lnv_rect(r.x + (r.w - size) * 0.5f, r.y + (r.h - size) * 0.5f, size, size), fg);
}

static void lnv_wdtp_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvWdtpPiece_ *cur;
    LnvColor8 fg, accent, on_accent, muted, border;
    LnvCornerRadii radii;
    LnvPaint paint;
    LnvStroke stroke;
    LnvWdtpGeom_ g;
    bool focused, disabled;
    uint32_t i;
    if (st == NULL || n == NULL) return;
    lnv_wdtp_build_(ui, st);
    g = lnv_wdtp_geom_(n, st, bounds);
    lnv_wdtp_place_(ui, n, st, &g);
    cur = lnv_wdtp_current_(st);
    focused = (n->states & LNV_STATE_FOCUSED) != 0u;
    disabled = (n->states & LNV_STATE_DISABLED) != 0u;
    fg = lnv_w_effective_fg_(ui, n);
    if (disabled) fg = lnv_w_color_with_alpha_(fg, 0.45f);
    muted = lnv_w_color_with_alpha_(fg, 0.55f);
    accent = lnv_w_theme_color_(ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    on_accent = lnv_w_theme_color_(ui, n, "color.accentText", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
    border = focused || st->is_open ? accent : lnv_w_theme_color_(ui, n, "color.borderStrong", lnv_color8(0xB4u, 0xBFu, 0xCEu, 0xFFu));
    radii = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);

    paint = lnv_paint_solid(lnv_w_theme_color_(ui, n, "color.surface", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu)));
    lnv_canvas_fill_rounded_rect(canvas, bounds, radii, &paint);
    lnv_canvas_push_clip_rounded_rect(canvas, bounds, radii);
    if (g.opener.w > 0.0f) {
        lnv_wdtp_draw_button_(ui, n, canvas, g.opener, g.opener, st->is_open ? "chevron-up" : "chevron-down", st->hovered == LNV_WDTP_OPENER_ && !disabled, fg);
    } else {
        lnv_wdtp_draw_button_(ui, n, canvas, g.up, g.up, "chevron-up", st->hovered == LNV_WDTP_UP_ && !disabled, fg);
        lnv_wdtp_draw_button_(ui, n, canvas, g.down, g.down, "chevron-down", st->hovered == LNV_WDTP_DOWN_ && !disabled, fg);
    }
    lnv_canvas_pop(canvas);

    lnv_uidraw_push_clip_rect_(ui, canvas, lnv_rect(g.text.x - 2.0f, g.text.y, g.text.w + 4.0f, g.text.h));
    if (focused && cur != NULL) {
        const float h = fminf(g.text.h - 4.0f, st->tc[cur - st->pieces].measured_h + 4.0f);
        paint = lnv_paint_solid(accent);
        lnv_canvas_fill_rounded_rect(canvas, lnv_rect(cur->x - 1.0f, g.text.y + (g.text.h - h) * 0.5f, cur->w + 2.0f, h), lnv_corner_radii(3.0f), &paint);
    }
    for (i = 0u; i < st->piece_count; ++i) {
        const LnvWdtpPiece_ *p = &st->pieces[i];
        const bool blank = p->token != LNV_DATE_TOKEN_TEXT_ && (st->filled & LNV_WDTP_BIT_(p->token)) == 0u;
        lnv_w_text_cache_draw_(ui, canvas, &st->tc[i], lnv_vec2(p->x, g.text.y + (g.text.h - st->tc[i].measured_h) * 0.5f), g.text, false,
                               focused && p == cur ? on_accent : blank || !st->has ? muted : fg);
    }
    lnv_canvas_pop(canvas);

    memset(&stroke, 0, sizeof(stroke));
    stroke.width = focused || st->is_open ? 1.5f : 1.0f;
    stroke.align = LNV_STROKE_INSIDE;
    paint = lnv_paint_solid(border);
    lnv_canvas_stroke_rounded_rect(canvas, bounds, radii, &stroke, &paint);
    lnv_w_draw_focus_ring_(ui, n, canvas, bounds, radii);
}

static bool lnv_wdtp_key_(LnvUi *ui, LnvNode node, LnvUiDateTimePickerState_ *st, bool rtl, LnvKey key, LnvKeyMods mods)
{
    static const uint8_t page[] = {   /* by token */
        0u, 0u, 0u, 10u, 3u, 0u, 7u, 0u, 6u, 6u, 10u, 10u, 1u,
    };
    int32_t dir;
    if (lnv_wdtp_is_open_key_(key, mods)) {
        if (st->parts == LNV_PROP_PARTS_TIME) return false;
        lnv_wdtp_open_by_user_(ui, node, LNV_FOCUS_TAB);
        return true;
    }
    if (lnv_wdtp_is_paste_key_(key, mods)) {
        lnv_wdtp_paste_(ui, node);
        return true;
    }
    if ((mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER | LNV_MOD_SHIFT)) != 0u) return false;
    switch (key) {
    case LNV_KEY_UP:
    case LNV_KEY_DOWN: lnv_wdtp_step_(ui, node, st, LNV_WDTP_STEP_BY_, key == LNV_KEY_UP ? 1 : -1); return true;
    case LNV_KEY_PAGEUP:
    case LNV_KEY_PAGEDOWN:
        dir = st->part < sizeof(page) ? page[st->part] : 0;
        lnv_wdtp_step_(ui, node, st, LNV_WDTP_STEP_BY_, key == LNV_KEY_PAGEUP ? dir : -dir);
        return true;
    case LNV_KEY_HOME: lnv_wdtp_step_(ui, node, st, LNV_WDTP_STEP_FIRST_, 0); return true;
    case LNV_KEY_END: lnv_wdtp_step_(ui, node, st, LNV_WDTP_STEP_LAST_, 0); return true;
    case LNV_KEY_LEFT:
    case LNV_KEY_RIGHT:
        if (st->typed_len > 0u) {
            lnv_wdtp_typed_(ui, node, st);
            st = lnv_wdtp_state_(ui, node);
            if (st == NULL) return true;
        }
        st->moved_on = false;
        lnv_wdtp_go_to_(ui, node, st, lnv_wdtp_neighbour_(st, rtl, key == LNV_KEY_LEFT ? -1 : 1));
        return true;
    case LNV_KEY_BACKSPACE:
    case LNV_KEY_DELETE:
        st->typed_len = 0u;
        st->moved_on = false;
        st->filled &= ~LNV_WDTP_BIT_(st->part);
        lnv_wdtp_redraw_(ui, node, st);
        return true;
    case LNV_KEY_RETURN: {
        const bool pending = lnv_wdtp_is_pending_(st) || lnv_wdtp_owes_commit_(st);
        if (pending) lnv_wdtp_finish_(ui, node, st, false);
        return pending && lnv_wdtp_state_(ui, node) != NULL && st->told == NULL;   /* otherwise it is for the dialog around it */
    }
    case LNV_KEY_ESCAPE:
        if (!lnv_wdtp_is_pending_(st)) return false;
        lnv_wdtp_drop_draft_(st);
        lnv_wdtp_redraw_(ui, node, st);
        return true;
    default: return false;
    }
}

static bool lnv_wdtp_pointer_down_(const LnvWidgetSelf *self, LnvVec2 at, bool finger)
{
    LnvUi *ui = self->ui;
    const LnvNode node = self->node;
    const bool dismissed = ui->popup_dismiss_anchor.id == node.id;   /* this press has just closed the popup */
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvWdtpGeom_ g = lnv_wdtp_local_geom_(n, st);
    uint32_t i, part, nearest;
    float best = INFINITY;
    uint8_t hit;
    st->finger_on_button = finger && lnv_wdtp_hit_(&g, at) != LNV_WDTP_IN_TEXT_;
    (void)lnv_node_focus(ui, node, LNV_FOCUS_POINTER);
    n = lnv_ui_get_node_(ui, node);
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL || (n->states & LNV_STATE_DISABLED) != 0u) return true;
    if (st->finger_on_button && st->focused_by_press) lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    st->focused_by_press = false;
    g = lnv_wdtp_local_geom_(n, st);
    hit = lnv_wdtp_hit_(&g, at);
    if (hit == LNV_WDTP_OPENER_) {
        if (st->is_open) lnv_wdtp_close_(ui, node);
        else if (!dismissed) lnv_wdtp_open_by_user_(ui, node, LNV_FOCUS_POINTER);
        return true;
    }
    if (hit != LNV_WDTP_IN_TEXT_) {
        st->repeating = hit;
        st->hovered = hit;
        st->repeat_at = lnv_ui_deadline_add_(ui->frame.time_ns, LNV_WDTP_REPEAT_FIRST_);
        lnv_widget_request_timer(self, st->repeat_at);
        lnv_wdtp_step_(ui, node, st, LNV_WDTP_STEP_BY_, hit == LNV_WDTP_UP_ ? 1 : -1);
        return true;
    }
    lnv_wdtp_place_(ui, n, st, &g);
    nearest = st->part;
    for (i = 0u; i < st->piece_count; ++i) {
        const LnvWdtpPiece_ *p = &st->pieces[i];
        const float away = at.x < p->x ? p->x - at.x : at.x > p->x + p->w ? at.x - p->x - p->w : 0.0f;
        if (p->token == LNV_DATE_TOKEN_TEXT_ || away >= best) continue;
        best = away;
        nearest = p->token;
    }
    part = st->part;
    if (nearest != part && st->typed_len > 0u) {
        lnv_wdtp_typed_(ui, node, st);
        st = lnv_wdtp_state_(ui, node);
        if (st == NULL) return true;
    }
    st->moved_on = false;
    if (nearest == st->part) lnv_wdtp_text_input_(ui, node, st);   /* the on-screen keyboard may be away */
    lnv_wdtp_go_to_(ui, node, st, nearest);
    return true;
}

static bool lnv_wdtp_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvNode node = self->node;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (st == NULL || n == NULL || event == NULL) return false;
    lnv_wdtp_build_(ui, st);   /* the style may be another one */
    if (event->type == LNV_UI_EVENT_FOCUS_LOST) {   /* also of a control that has just been disabled */
        lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        st->wheel_rest = 0.0f;
        st->repeating = 0u;
        if ((n->flags & LNV_UI_NODE_FLAG_TEARDOWN) == 0u) lnv_wdtp_finish_(ui, node, st, true);
        return false;
    }
    if ((n->states & LNV_STATE_DISABLED) != 0u) {
        st->repeating = 0u;
        return false;
    }
    switch (event->type) {
    case LNV_UI_EVENT_FOCUS_GAINED: {
        const LnvFocusEventArgs *args = (const LnvFocusEventArgs *)event->args;
        st->moved_on = false;
        if (args != NULL && args->reason == LNV_FOCUS_TAB) {
            st->part = 0u;   /* none: the first one */
            st->finger_on_button = false;
        }
        lnv_wdtp_redraw_(ui, node, st);
        st->focused_by_press = args != NULL && args->reason == LNV_FOCUS_POINTER;
        if (st->focused_by_press || !st->finger_on_button) lnv_wdtp_text_input_(ui, node, st);
        return false;
    }
    case LNV_UI_EVENT_POINTER_MOVE:
    case LNV_UI_EVENT_POINTER_LEAVE: {
        const LnvWdtpGeom_ g = lnv_wdtp_local_geom_(n, st);
        const uint8_t hit = event->type == LNV_UI_EVENT_POINTER_MOVE ? lnv_wdtp_hit_(&g, event->position) : LNV_WDTP_IN_TEXT_;
        if (hit != st->hovered) {
            st->hovered = hit;
            lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }
    case LNV_UI_EVENT_POINTER_UP:
    case LNV_UI_EVENT_POINTER_CANCEL: st->repeating = 0u; return false;
    case LNV_UI_EVENT_POINTER_DOWN:
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        return lnv_wdtp_pointer_down_(self, event->position, event->input->u.pointer.pointer_type == LNV_POINTER_TOUCH);
    case LNV_UI_EVENT_TIMER:
        if (st->repeating == 0u || ui->frame.time_ns < st->repeat_at) return true;   /* of an earlier press */
        st->repeat_at = lnv_ui_deadline_add_(ui->frame.time_ns, LNV_WDTP_REPEAT_NEXT_);
        lnv_widget_request_timer(self, st->repeat_at);
        if (st->hovered == st->repeating) lnv_wdtp_step_(ui, node, st, LNV_WDTP_STEP_BY_, st->repeating == LNV_WDTP_UP_ ? 1 : -1);
        return true;
    case LNV_UI_EVENT_TEXT_INPUT:
        if (event->input == NULL || event->input->u.text.text == NULL) return false;
        lnv_wdtp_type_(ui, node, st, event->input->u.text.text);
        return true;
    case LNV_UI_EVENT_KEY_DOWN:
        if (st->finger_on_button) {   /* there is a real keyboard, whose digits come as text */
            st->finger_on_button = false;
            lnv_wdtp_text_input_(ui, node, st);
        }
        return event->input != NULL && lnv_wdtp_key_(ui, node, st, n->layout_cache.direction == 2u, event->input->u.key.key, event->input->u.key.mods);
    case LNV_UI_EVENT_POINTER_WHEEL: {
        int32_t notches;
        if (!lnv_wcal_wheel_(n, event, &st->wheel_rest, &notches)) return false;
        if (notches != 0) lnv_wdtp_step_(ui, node, st, LNV_WDTP_STEP_BY_, notches);
        return true;
    }
    default: return false;
    }
}

/* ==== Properties ============================================================================= */

static bool lnv_wdtp_is_value_prop_(LnvPropId prop)
{
    return prop == LNV_PROP_DATE_TIME || prop == LNV_PROP_MIN_DATE_TIME || prop == LNV_PROP_MAX_DATE_TIME;
}

/* A text that lacks what the box shows is refused, but only if `parts` has been set: it may still be about to be, in the next
 * line of a layout. The value is there then. */
static bool lnv_wdtp_text_ok_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop, const char *text, size_t len)
{
    const LnvUiDateTimePickerState_ *st = (const LnvUiDateTimePickerState_ *)n->widget_state;
    LnvDateTime v;
    int32_t day;
    bool has;
    if (prop == LNV_PROP_TODAY) return lnv_wcal_read_day_(text, len, &day);
    if (st == NULL || !lnv_wdtp_is_value_prop_(prop)) return true;
    if (!lnv_wdtp_read_(st, prop, text, len, &has, &v)) return false;
    return has || len == 0u || lnv_node_value_source(ui, n->self_handle, LNV_PROP_PARTS) != LNV_SOURCE_LOCAL;
}

static LnvValue lnv_wdtp_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop, LnvValueType type)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (pe != NULL) (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type != type) memset(&v, 0, sizeof(v));
    if (type == LNV_VALUE_STRING && v.u.str.ptr == NULL) v.u.str.ptr = "";
    return v;
}

/* Take everything from the properties. */
static void lnv_wdtp_reload_(LnvUi *ui, LnvNode node, const LnvUiNode_ *n, LnvUiDateTimePickerState_ *st, bool own)
{
    const bool had = st->has;
    const LnvDateTime was = st->value;
    const uint8_t old_parts = st->parts;
    const bool old_seconds = st->seconds;
    LnvValue v = lnv_wdtp_prop_(ui, n, LNV_PROP_PARTS, LNV_VALUE_ENUM);
    st->parts = v.u.bits <= LNV_PROP_PARTS_DATE_TIME ? (uint8_t)v.u.bits : LNV_PROP_PARTS_DATE;
    v = lnv_wdtp_prop_(ui, n, LNV_PROP_FIRST_DAY_OF_WEEK, LNV_VALUE_ENUM);
    st->first_day = v.u.bits <= 7u ? (uint8_t)v.u.bits : 0u;
    st->seconds = lnv_wdtp_prop_(ui, n, LNV_PROP_SHOW_SECONDS, LNV_VALUE_BOOL).u.b;
    st->allow_empty = lnv_wdtp_prop_(ui, n, LNV_PROP_ALLOW_EMPTY, LNV_VALUE_BOOL).u.b;
    st->week_numbers = lnv_wdtp_prop_(ui, n, LNV_PROP_SHOW_WEEK_NUMBERS, LNV_VALUE_BOOL).u.b;
    v = lnv_wdtp_prop_(ui, n, LNV_PROP_TODAY, LNV_VALUE_STRING);
    (void)lnv_wcal_read_day_(v.u.str.ptr, v.u.str.len, &st->today);
    v = lnv_wdtp_prop_(ui, n, LNV_PROP_MIN_DATE_TIME, LNV_VALUE_STRING);
    (void)lnv_wdtp_read_(st, LNV_PROP_MIN_DATE_TIME, v.u.str.ptr, v.u.str.len, &st->has_min, &st->min);
    v = lnv_wdtp_prop_(ui, n, LNV_PROP_MAX_DATE_TIME, LNV_VALUE_STRING);
    (void)lnv_wdtp_read_(st, LNV_PROP_MAX_DATE_TIME, v.u.str.ptr, v.u.str.len, &st->has_max, &st->max);
    v = lnv_wdtp_prop_(ui, n, LNV_PROP_DATE_TIME, LNV_VALUE_STRING);
    (void)lnv_wdtp_read_(st, LNV_PROP_DATE_TIME, v.u.str.ptr, v.u.str.len, &st->has, &st->value);   /* lacks a part: no value */
    if (!lnv_wdtp_is_(had, was, st->has, st->value) || old_parts != st->parts || old_seconds != st->seconds) {
        if (!own) {   /* the program's: what the user has begun to type is gone, and Escape goes back to this */
            st->replaced = st->user_changed;
            st->base_has = st->has;
            st->base = st->value;
        }
        lnv_wdtp_drop_draft_(st);
        lnv_wdtp_redraw_(ui, node, st);
    }
    if (st->parts != LNV_PROP_PARTS_TIME) lnv_wdtp_sync_popup_(ui, st);
}

static void lnv_wdtp_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    bool own;
    if (st == NULL || n == NULL || st->told != NULL) return;   /* the time in a popup gets everything from its host */
    own = st->own_write;
    st->own_write = false;   /* a model that hears of it can write again at once: that is the program's */
    if (prop == LNV_PROP_OPEN) {
        st->wants_open = lnv_wdtp_prop_(ui, n, prop, LNV_VALUE_BOOL).u.b;
        if (own) return;
        if (st->wants_open) {
            const LnvResult r = lnv_wdtp_open_(ui, self->node, LNV_FOCUS_PROGRAM);
            st = lnv_wdtp_state_(ui, self->node);
            if (r != LNV_OK && st != NULL) {   /* the property goes back, and this is not called for that */
                st->wants_open = false;
                ui->prop_refused = r;
            }
        } else {
            lnv_wdtp_close_(ui, self->node);
        }
        return;
    }
    if (lnv_wdtp_is_value_prop_(prop) || prop == LNV_PROP_TODAY) {
        const LnvValue v = lnv_wdtp_prop_(ui, n, prop, LNV_VALUE_STRING);
        if (!lnv_wdtp_text_ok_(ui, n, prop, v.u.str.ptr, v.u.str.len)) {
            ui->prop_refused = LNV_ERR_INVALID_ARGUMENT;
            return;
        }
    } else if (prop != LNV_PROP_PARTS && prop != LNV_PROP_SHOW_SECONDS && prop != LNV_PROP_ALLOW_EMPTY &&
               prop != LNV_PROP_FIRST_DAY_OF_WEEK && prop != LNV_PROP_SHOW_WEEK_NUMBERS) {
        return;
    }
    if (prop == LNV_PROP_PARTS) lnv_wdtp_close_(ui, self->node);
    st = lnv_wdtp_state_(ui, self->node);
    if (st != NULL) lnv_wdtp_reload_(ui, self->node, lnv_ui_get_node_(ui, self->node), st, own);
}

/* ==== Semantics ============================================================================== */

static void lnv_wdtp_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    out->role = LNV_ROLE_TEXT_FIELD;
    if (st == NULL) return;
    if (st->told != NULL) out->name = lnv_ui_get_builtin_str_(self->ui, LNV_UI_STR_TIME);
    lnv_wdtp_build_(self->ui, st);
    out->value_text = st->text;
    if (st->parts == LNV_PROP_PARTS_TIME) return;
    out->actions |= LNV_SEM_ACTION_EXPAND | LNV_SEM_ACTION_COLLAPSE;
    if (st->is_open) out->states |= LNV_SEM_STATE_EXPANDED;
}

static uint32_t lnv_wdtp_sem_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiDateTimePickerState_ *st = (const LnvUiDateTimePickerState_ *)self->state;
    if (st == NULL || st->parts != LNV_PROP_PARTS_TIME) return 0u;
    if (out_sub_ids != NULL && max >= 1u) out_sub_ids[0] = LNV_WDTP_UP_;
    if (out_sub_ids != NULL && max >= 2u) out_sub_ids[1] = LNV_WDTP_DOWN_;
    return 2u;
}

static LnvResult lnv_wdtp_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == 0u) {   /* a screen reader reads the selection when it changes: the current part */
        const LnvWdtpPiece_ *cur;
        lnv_wdtp_build_(self->ui, st);
        cur = lnv_wdtp_current_(st);
        io_info->has_text_selection = true;
        io_info->text_sel_start = cur != NULL ? cur->at : 0u;
        io_info->text_sel_end = cur != NULL ? (uint32_t)cur->at + cur->len : 0u;
        return LNV_OK;
    }
    if (st->parts != LNV_PROP_PARTS_TIME || sub_id > LNV_WDTP_DOWN_) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_BUTTON;
    io_info->base.name = lnv_ui_get_builtin_str_(self->ui, sub_id == LNV_WDTP_UP_ ? LNV_UI_STR_SPIN_INCREMENT : LNV_UI_STR_SPIN_DECREMENT);
    io_info->base.actions = LNV_SEM_ACTION_CLICK;
    if ((n->states & LNV_STATE_DISABLED) != 0u) {
        io_info->base.states |= LNV_SEM_STATE_DISABLED;
        io_info->base.actions = 0u;
    }
    if (n->layout.has_arranged) {
        const LnvWdtpGeom_ g = lnv_wdtp_geom_(n, st, lnv_node_window_bounds(self->ui, self->node));
        io_info->bounds_dip = sub_id == LNV_WDTP_UP_ ? g.up : g.down;
    }
    return LNV_OK;
}

static LnvResult lnv_wdtp_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;
    lnv_wdtp_build_(ui, st);
    if (sub_id != 0u) {
        if (st->parts != LNV_PROP_PARTS_TIME || sub_id > LNV_WDTP_DOWN_) return LNV_ERR_NOT_FOUND;
        if (action != LNV_SEM_ACTION_CLICK) return LNV_ERR_UNSUPPORTED;
        lnv_wdtp_step_(ui, self->node, st, LNV_WDTP_STEP_BY_, sub_id == LNV_WDTP_UP_ ? 1 : -1);
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_SET_VALUE) {
        LnvDateTime v;
        bool has = false;
        if (arg == NULL || arg->type != LNV_VALUE_STRING || (arg->u.str.ptr == NULL && arg->u.str.len > 0u)) return LNV_ERR_INVALID_ARGUMENT;
        if (!lnv_wdtp_read_(st, LNV_PROP_DATE_TIME, arg->u.str.ptr, arg->u.str.len, &has, &v) ||
            (!has && (arg->u.str.len > 0u || !st->allow_empty))) {
            return LNV_ERR_INVALID_DATA;
        }
        lnv_wdtp_apply_(ui, self->node, st, has, v, true);
        return LNV_OK;
    }
    if (st->parts == LNV_PROP_PARTS_TIME) return LNV_ERR_UNSUPPORTED;
    if (action == LNV_SEM_ACTION_EXPAND) return lnv_wdtp_open_(ui, self->node, LNV_FOCUS_TAB);
    if (action != LNV_SEM_ACTION_COLLAPSE) return LNV_ERR_UNSUPPORTED;
    lnv_wdtp_close_(ui, self->node);
    return LNV_OK;
}

static uint32_t lnv_wdtp_sem_hit_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUiDateTimePickerState_ *st = (const LnvUiDateTimePickerState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvWdtpGeom_ g;
    uint8_t hit;
    if (st == NULL || n == NULL) return 0u;
    g = lnv_wdtp_local_geom_(n, st);
    hit = lnv_wdtp_hit_(&g, local_point);
    return hit == LNV_WDTP_OPENER_ ? 0u : hit;
}

/* ==== API ==================================================================================== */

LnvResult lnv_date_time_picker_set_value(LnvUi *ui, LnvNode node, const LnvDateTime *value)
{
    LnvUiDateTimePickerState_ *st;
    LnvDateTime v;
    LnvDateParts parts;
    char buf[24] = "";
    size_t len = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_date_time_picker_set_value");
    if (r != LNV_OK) return r;
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL) return lnv_ui_get_node_(ui, node) == NULL ? LNV_ERR_STALE_HANDLE : LNV_ERR_INVALID_ARGUMENT;
    if (value != NULL) {
        parts = (st->parts != LNV_PROP_PARTS_TIME ? LNV_DATE_PARTS_DATE : 0u) | (st->parts != LNV_PROP_PARTS_DATE ? LNV_DATE_PARTS_TIME : 0u);
        if (st->seconds && (parts & LNV_DATE_PARTS_TIME) != 0u) parts |= LNV_DATE_PARTS_SECONDS;
        v = lnv_wdtp_only_shown_(st, *value);
        r = lnv_date_time_to_iso(v, parts, buf, sizeof(buf), &len);
        if (r != LNV_OK) return lnv_ui_fail_(ui, r, "lnv_date_time_picker_set_value: not a valid date or time");
    }
    return lnv_node_set_string_n(ui, node, LNV_PROP_DATE_TIME, buf, len);
}

LnvResult lnv_date_time_picker_get_value(const LnvUi *ui, LnvNode node, LnvDateTime *out_value, bool *out_has_value)
{
    const LnvUiDateTimePickerState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_value != NULL && out_has_value != NULL);
    memset(out_value, 0, sizeof(*out_value));
    *out_has_value = false;
    r = lnv_ui_enter_(ui, "lnv_date_time_picker_get_value");
    if (r != LNV_OK) return r;
    st = lnv_wdtp_state_(ui, node);
    if (st == NULL) return lnv_ui_get_node_(ui, node) == NULL ? LNV_ERR_STALE_HANDLE : LNV_ERR_INVALID_ARGUMENT;
    *out_value = st->value;
    *out_has_value = st->has;
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static bool lnv_wdtp_wants_escape_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LNV_UNUSED(ui);
    return n->widget_state != NULL && lnv_wdtp_is_pending_((const LnvUiDateTimePickerState_ *)n->widget_state);
}

static const LnvUiCallbacksSem_ lnv_cb_date_time_picker_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wdtp_init_, lnv_wdtp_fini_, lnv_wdtp_measure_, NULL, lnv_wdtp_draw_,
    lnv_wdtp_event_, lnv_wdtp_semantics_, lnv_wdtp_prop_changed_, NULL,
    lnv_wdtp_sem_children_, lnv_wdtp_sem_info_, lnv_wdtp_sem_action_,
    NULL, lnv_wdtp_sem_hit_
};

static bool lnv_wdtp_leave_(const LnvWidgetSelf *self)
{
    LnvUiDateTimePickerState_ *st = (LnvUiDateTimePickerState_ *)self->state;
    lnv_wdtp_destroy_popup_(self->ui, st);
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_date_time_picker_ = {false, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                                              lnv_wdtp_text_ok_, lnv_wdtp_wants_escape_, NULL, NULL, NULL, lnv_wdtp_leave_};

LnvResult lnv_ui_register_widget_date_time_picker(LnvUi *ui)
{
    LnvResult r = LNV_OK;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_widget_date_time_picker");
    if (r != LNV_OK) return r;
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_DATE_TIME_PICKER) != NULL) return LNV_ERR_ALREADY_EXISTS;
    /* What the popup consists of. */
    if (lnv_uireg_class_by_id_(ui, LNV_WIDGET_PANEL) == NULL) r = lnv_ui_register_widget_panel(ui);
    if (r == LNV_OK && lnv_uireg_class_by_id_(ui, LNV_WIDGET_COLUMN) == NULL) r = lnv_ui_register_widget_column(ui);
    if (r == LNV_OK && lnv_uireg_class_by_id_(ui, LNV_WIDGET_CALENDAR) == NULL) r = lnv_ui_register_widget_calendar(ui);
    if (r == LNV_OK) {
        r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_date_time_picker_, &lnv_cb_date_time_picker_,
                                              sizeof(LnvUiDateTimePickerState_), LNV_ALIGNOF(LnvUiDateTimePickerState_));
    }
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_DATE_TIME_PICKER, &lnv_hooks_date_time_picker_);
    return r;
}
