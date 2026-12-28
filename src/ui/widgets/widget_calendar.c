/*
 * Lunivect UI - Calendar: the days of a month, its year and 12 years, to choose a day (T5-PAR-07, RFC-0041 section 6).
 * SPDX-License-Identifier: MIT
 *
 * The control draws all cells itself. A day is a number here, counted from 0001-01-01; everything that the control shows
 * follows from the current day (`cursor`), which the keyboard moves, and from the view.
 */
#include "widget_calendar.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define LNV_WCAL_CELLS_ 42u
#define LNV_WCAL_DAYS_VIEW_   0u
#define LNV_WCAL_MONTHS_VIEW_ 1u
#define LNV_WCAL_YEARS_VIEW_  2u

/* The parts, numbered as the virtual children of the semantics are. The same day has the same number on every page. */
#define LNV_WCAL_NONE_       0u
#define LNV_WCAL_PREV_       1u
#define LNV_WCAL_TITLE_      2u
#define LNV_WCAL_NEXT_       3u
#define LNV_WCAL_FIRST_CELL_ 4u    /* 12 months or years */
#define LNV_WCAL_FIRST_DAY_  16u   /* 0001-01-01 */

typedef struct LnvUiCalendarState_ {
    LnvWcalDays_ days;       /* first: see widget_calendar.h */
    int32_t date;            /* -1: none */
    int32_t min_day;
    int32_t max_day;
    int32_t today;
    int32_t cursor;
    uint8_t view;
    uint8_t first_day;       /* firstDayOfWeek: 0 as the style, else the day + 1 */
    bool week_numbers;
    bool today_given;
    bool moved;              /* the user has turned the page: it does not follow `today` and the limits any more */
    bool timer_set;
    uint32_t hovered;
    uint32_t pressed;
    float wheel_rest;        /* part of a notch that has not turned a page yet */

    LnvNode host;
    void (*picked)(LnvUi *ui, LnvNode host, LnvDate date);

    /* What the application says about the days on the page. */
    bool flags_known;
    int32_t flags_first;
    uint8_t flags[LNV_WCAL_CELLS_];

    /* For screen readers: the names of the 42 days, made when somebody asks. */
    bool names_known;
    int32_t names_first;
    uint32_t name_at[LNV_WCAL_CELLS_];
    LnvStrBuf names;
    char year_text[12][8];
    char title[2u * LNV_DATE_STR_MAX_BYTES_ + 16u];

    LnvUiTextCache_ title_tc;
    LnvUiTextCache_ number_tc[31];
    LnvUiTextCache_ weekday_tc[7];
    LnvUiTextCache_ week_tc[6];
    LnvUiTextCache_ name_tc[12];
} LnvUiCalendarState_;

/* ==== Days =================================================================================== */

int32_t lnv_wcal_day_(LnvDate date)
{
    LnvDate first;
    first.year = 1;
    first.month = 1u;
    first.day = 1u;
    return lnv_date_days_between(first, date);
}

LnvDate lnv_wcal_date_(int32_t day)
{
    LnvDate d;
    d.year = 1;
    d.month = 1u;
    d.day = 1u;
    (void)lnv_date_add_days(d, day, &d);
    return d;
}

static int32_t lnv_wcal_day_of_(int32_t year, uint32_t month, uint32_t day)
{
    LnvDate d;
    d.year = year;
    d.month = (uint8_t)month;
    d.day = (uint8_t)day;
    return lnv_wcal_day_(d);
}

static int32_t lnv_wcal_clamp_(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

LnvDateTime lnv_ui_date_now_(const LnvUi *ui)
{
    LnvDateTime now;
    if ((ui->date_now_for_test != NULL ? ui->date_now_for_test(&now) : lnv_date_time_now(&now)) != LNV_OK) {
        memset(&now, 0, sizeof(now));   /* no clock: any day will do */
        now.date.year = 2000;
        now.date.month = now.date.day = 1u;
    }
    return now;
}

bool lnv_wcal_read_day_(const char *text, size_t len, int32_t *out_day)
{
    LnvDateTime v;
    LnvDateParts parts = 0u;
    *out_day = -1;
    if (len == 0u) return true;
    if (lnv_date_time_parse(text, len, &v, &parts) != LNV_OK || parts != LNV_DATE_PARTS_DATE) return false;
    *out_day = lnv_wcal_day_(v.date);
    return true;
}

/* ==== The page =============================================================================== */

typedef struct LnvWcalPage_ {
    int32_t year;            /* of the cursor */
    uint32_t month;
    uint32_t day;
    int32_t start, end;      /* the days that belong to the page: the month, the year, the 12 years */
    int32_t first;           /* days: the one in the first cell, which can be before 0001-01-01; years: the first year, or 0 */
} LnvWcalPage_;

static uint32_t lnv_wcal_first_day_(const LnvUi *ui, const LnvUiCalendarState_ *st)
{
    return st->first_day != 0u ? st->first_day - 1u : lnv_ui_date_style_(ui)->first_day_of_week;
}

static LnvWcalPage_ lnv_wcal_page_(const LnvUi *ui, const LnvUiCalendarState_ *st)
{
    const LnvDate c = lnv_wcal_date_(st->cursor);
    LnvWcalPage_ p;
    p.year = c.year;
    p.month = c.month;
    p.day = c.day;
    if (st->view == LNV_WCAL_DAYS_VIEW_) {
        const uint32_t first_day = lnv_wcal_first_day_(ui, st);
        p.start = st->cursor - ((int32_t)c.day - 1);
        p.end = p.start + (int32_t)lnv_date_days_in_month(c.year, c.month) - 1;
        p.first = p.start - (int32_t)((lnv_date_weekday(lnv_wcal_date_(p.start)) + 7u - first_day) % 7u);
    } else {
        const int32_t years = st->view == LNV_WCAL_YEARS_VIEW_ ? 12 : 1;
        p.first = c.year - c.year % years;
        p.start = lnv_wcal_day_of_(lnv_wcal_clamp_(p.first, LNV_DATE_MIN_YEAR, LNV_DATE_MAX_YEAR), 1u, 1u);
        p.end = lnv_wcal_day_of_(lnv_wcal_clamp_(p.first + years - 1, LNV_DATE_MIN_YEAR, LNV_DATE_MAX_YEAR), 12u, 31u);
    }
    return p;
}

/* Where the user can go: all days if the limits exclude each other, but then none can be chosen. */
static int32_t lnv_wcal_lo_(const LnvUiCalendarState_ *st) { return st->min_day <= st->max_day ? st->min_day : 0; }
static int32_t lnv_wcal_hi_(const LnvUiCalendarState_ *st) { return st->min_day <= st->max_day ? st->max_day : LNV_WCAL_LAST_DAY_; }

/* The days of a month or a year in one of the 12 cells. False: there is no such year. */
static bool lnv_wcal_cell_days_(const LnvUiCalendarState_ *st, const LnvWcalPage_ *p, uint32_t cell, int32_t *out_start, int32_t *out_end)
{
    if (st->view == LNV_WCAL_MONTHS_VIEW_) {
        *out_start = lnv_wcal_day_of_(p->year, cell + 1u, 1u);
        *out_end = *out_start + (int32_t)lnv_date_days_in_month(p->year, cell + 1u) - 1;
        return true;
    }
    if (p->first + (int32_t)cell < LNV_DATE_MIN_YEAR || p->first + (int32_t)cell > LNV_DATE_MAX_YEAR) return false;
    *out_start = lnv_wcal_day_of_(p->first + (int32_t)cell, 1u, 1u);
    *out_end = lnv_wcal_day_of_(p->first + (int32_t)cell, 12u, 31u);
    return true;
}

static bool lnv_wcal_can_turn_(const LnvUiCalendarState_ *st, const LnvWcalPage_ *p, uint32_t part)
{
    return part == LNV_WCAL_PREV_ ? p->start > lnv_wcal_lo_(st) : p->end < lnv_wcal_hi_(st);
}

/* Ask the application about the 42 days, once for each page. It can only read the UI meanwhile. */
static const uint8_t *lnv_wcal_flags_(LnvUi *ui, LnvUiCalendarState_ *st, int32_t first)
{
    uint32_t i;
    if (st->flags_known && st->flags_first == first) return st->flags;
    st->flags_known = true;   /* first: lnv_calendar_days_changed can be called in there */
    st->flags_first = first;
    memset(st->flags, 0, sizeof(st->flags));
    if (st->days.fn == NULL) return st->flags;
    lnv_ui_begin_read_only_(ui);
    ui->callback_depth++;
    for (i = 0u; i < LNV_WCAL_CELLS_; ++i) {
        const int32_t day = first + (int32_t)i;
        if (day >= 0 && day <= LNV_WCAL_LAST_DAY_) st->flags[i] = (uint8_t)(st->days.fn(st->days.user, lnv_wcal_date_(day)) & 0x1Fu);
    }
    ui->callback_depth--;
    lnv_ui_end_read_only_(ui);
    return st->flags;
}

static bool lnv_wcal_can_choose_(LnvUi *ui, LnvUiCalendarState_ *st, const LnvWcalPage_ *p, int32_t day)
{
    const uint32_t cell = (uint32_t)(day - p->first);
    return day >= st->min_day && day <= st->max_day && cell < LNV_WCAL_CELLS_ &&
           (lnv_wcal_flags_(ui, st, p->first)[cell] & LNV_CALENDAR_DAY_DISABLED) == 0u;
}

static void lnv_wcal_set_title_(const LnvUi *ui, LnvUiCalendarState_ *st, const LnvWcalPage_ *p)
{
    if (st->view == LNV_WCAL_DAYS_VIEW_) {
        const LnvDateStyle *style = lnv_ui_date_style_(ui);
        LnvDateTime v;
        size_t len = 0u;
        memset(&v, 0, sizeof(v));
        v.date = lnv_wcal_date_(p->start);
        if (lnv_date_time_format(v, style->month_year, style, st->title, sizeof(st->title), &len) != LNV_OK) st->title[0] = '\0';
    } else if (st->view == LNV_WCAL_MONTHS_VIEW_) {
        (void)snprintf(st->title, sizeof(st->title), "%d", (int)p->year);
    } else {
        (void)snprintf(st->title, sizeof(st->title), "%d \xE2\x80\x93 %d", (int)lnv_wcal_date_(p->start).year, (int)lnv_wcal_date_(p->end).year);
    }
}

/* ==== Where the parts are ==================================================================== */

typedef struct LnvWcalGeom_ {
    LnvRect box;
    bool rtl;
    bool days;
    float week_w;
    float row_h;             /* of 8: the head, the days of the week, 6 weeks */
    float col_w;
    float cell_h;
    uint32_t cols;
} LnvWcalGeom_;

static LnvWcalGeom_ lnv_wcal_geom_(const LnvUiNode_ *n, const LnvUiCalendarState_ *st, LnvRect bounds)
{
    LnvWcalGeom_ g;
    g.box = lnv_w_content_rect_(n, bounds);
    g.rtl = n->layout_cache.direction == 2u;
    g.days = st->view == LNV_WCAL_DAYS_VIEW_;
    g.row_h = g.box.h / 8.0f;
    g.week_w = st->week_numbers && g.days ? fminf(g.row_h + 4.0f, g.box.w / 8.0f) : 0.0f;
    g.cols = g.days ? 7u : 3u;
    g.col_w = (g.box.w - g.week_w) / (float)g.cols;
    g.cell_h = g.days ? g.row_h : g.row_h * 7.0f / 4.0f;
    return g;
}

/* `x` counts from the leading edge. */
static LnvRect lnv_wcal_rect_(const LnvWcalGeom_ *g, float x, float y, float w, float h)
{
    return lnv_rect(g->rtl ? g->box.x + g->box.w - x - w : g->box.x + x, g->box.y + y, w, h);
}

static LnvRect lnv_wcal_cell_rect_(const LnvWcalGeom_ *g, uint32_t cell)
{
    return lnv_wcal_rect_(g, g->week_w + (float)(cell % g->cols) * g->col_w,
                          (g->days ? 2.0f : 1.0f) * g->row_h + (float)(cell / g->cols) * g->cell_h, g->col_w, g->cell_h);
}

static LnvRect lnv_wcal_head_rect_(const LnvWcalGeom_ *g, uint32_t part)
{
    const float w = fminf(g->row_h + 8.0f, g->box.w / 4.0f);
    if (part == LNV_WCAL_PREV_) return lnv_wcal_rect_(g, 0.0f, 0.0f, w, g->row_h);
    if (part == LNV_WCAL_NEXT_) return lnv_wcal_rect_(g, g->box.w - w, 0.0f, w, g->row_h);
    return lnv_wcal_rect_(g, w, 0.0f, g->box.w - 2.0f * w, g->row_h);
}

static bool lnv_wcal_in_(LnvRect r, LnvVec2 pt)
{
    return pt.x >= r.x && pt.x < r.x + r.w && pt.y >= r.y && pt.y < r.y + r.h;
}

/* The part of a cell of the page, or NONE if there is no such day or year. */
static uint32_t lnv_wcal_cell_part_(const LnvUiCalendarState_ *st, const LnvWcalPage_ *p, uint32_t cell)
{
    int32_t a, b;
    if (st->view == LNV_WCAL_DAYS_VIEW_) {
        a = p->first + (int32_t)cell;
        return a >= 0 && a <= LNV_WCAL_LAST_DAY_ ? LNV_WCAL_FIRST_DAY_ + (uint32_t)a : LNV_WCAL_NONE_;
    }
    return lnv_wcal_cell_days_(st, p, cell, &a, &b) ? LNV_WCAL_FIRST_CELL_ + cell : LNV_WCAL_NONE_;
}

/* The other way round; UINT32_MAX: not a cell of this page. */
static uint32_t lnv_wcal_part_cell_(const LnvUiCalendarState_ *st, const LnvWcalPage_ *p, uint32_t part)
{
    uint32_t cell = UINT32_MAX, count = 12u;
    if (st->view == LNV_WCAL_DAYS_VIEW_) {
        count = LNV_WCAL_CELLS_;
        if (part >= LNV_WCAL_FIRST_DAY_ && part - LNV_WCAL_FIRST_DAY_ <= (uint32_t)LNV_WCAL_LAST_DAY_) {
            cell = (uint32_t)((int32_t)(part - LNV_WCAL_FIRST_DAY_) - p->first);
        }
    } else if (part >= LNV_WCAL_FIRST_CELL_) {
        cell = part - LNV_WCAL_FIRST_CELL_;
    }
    return cell < count && lnv_wcal_cell_part_(st, p, cell) == part ? cell : UINT32_MAX;
}

static uint32_t lnv_wcal_hit_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiCalendarState_ *st, LnvVec2 pt)
{
    const LnvWcalGeom_ g = lnv_wcal_geom_(n, st, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    const LnvWcalPage_ p = lnv_wcal_page_(ui, st);
    uint32_t i;
    for (i = LNV_WCAL_PREV_; i <= LNV_WCAL_NEXT_; ++i) {
        if (lnv_wcal_in_(lnv_wcal_head_rect_(&g, i), pt)) return i;
    }
    for (i = 0u; i < (g.days ? LNV_WCAL_CELLS_ : 12u); ++i) {
        if (lnv_wcal_in_(lnv_wcal_cell_rect_(&g, i), pt)) return lnv_wcal_cell_part_(st, &p, i);
    }
    return LNV_WCAL_NONE_;
}

/* ==== Changes ================================================================================ */

static LnvUiCalendarState_ *lnv_wcal_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL && n->widget_id == LNV_WIDGET_CALENDAR ? (LnvUiCalendarState_ *)n->widget_state : NULL;
}

static uint32_t lnv_wcal_cursor_part_(const LnvUi *ui, const LnvUiCalendarState_ *st)
{
    const LnvWcalPage_ p = lnv_wcal_page_(ui, st);
    if (st->view == LNV_WCAL_DAYS_VIEW_) return LNV_WCAL_FIRST_DAY_ + (uint32_t)st->cursor;
    return LNV_WCAL_FIRST_CELL_ + (st->view == LNV_WCAL_MONTHS_VIEW_ ? p.month - 1u : (uint32_t)(p.year - p.first));
}

/* Another day, or another view, is the current one. */
static void lnv_wcal_show_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, int32_t day, uint8_t view)
{
    const LnvWcalPage_ was = lnv_wcal_page_(ui, st);
    const uint8_t old_view = st->view;
    LnvWcalPage_ now;
    if (day == st->cursor && view == old_view) return;
    st->cursor = day;
    st->view = view;
    now = lnv_wcal_page_(ui, st);
    if (now.start != was.start || view != old_view) {
        st->hovered = LNV_WCAL_NONE_;   /* until the pointer moves: it is over something else now */
        st->pressed = LNV_WCAL_NONE_;
        lnv_uisem_notify_name_(ui, lnv_semantic_id_node(node));
        lnv_uisem_notify_structure_(ui, node);
    }
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (ui->focused_node.id == node.id) lnv_uisem_notify_focus_(ui);   /* December of another year has the same id */
}

/* The user goes to a day, not beyond the limits. */
static void lnv_wcal_go_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, int32_t day, uint8_t view)
{
    st->moved = true;
    lnv_wcal_show_(ui, node, st, lnv_wcal_clamp_(day, lnv_wcal_lo_(st), lnv_wcal_hi_(st)), view);
}

/* `date`, `today` or a limit has changed. */
static void lnv_wcal_go_home_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st)
{
    int32_t day = st->moved ? st->cursor : st->date >= 0 ? st->date : st->today;
    if (st->moved || st->date < 0) day = lnv_wcal_clamp_(day, lnv_wcal_lo_(st), lnv_wcal_hi_(st));
    lnv_wcal_show_(ui, node, st, day, st->view);
}

static int32_t lnv_wcal_add_months_(int32_t day, int32_t months)
{
    LnvDate d;
    if (lnv_date_add_months(lnv_wcal_date_(day), months, &d) != LNV_OK) return months < 0 ? 0 : LNV_WCAL_LAST_DAY_;
    return lnv_wcal_day_(d);
}

static int32_t lnv_wcal_page_months_(const LnvUiCalendarState_ *st)
{
    return st->view == LNV_WCAL_DAYS_VIEW_ ? 1 : st->view == LNV_WCAL_MONTHS_VIEW_ ? 12 : 144;
}

/* By a click: the current day goes along unseen, so the new title is read out. */
static void lnv_wcal_turn_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, int32_t pages)
{
    const LnvWcalPage_ was = lnv_wcal_page_(ui, st);
    LnvWcalPage_ now;
    lnv_wcal_go_(ui, node, st, lnv_wcal_add_months_(st->cursor, pages * lnv_wcal_page_months_(st)), st->view);
    now = lnv_wcal_page_(ui, st);
    if (now.start == was.start) return;
    lnv_wcal_set_title_(ui, st, &now);
    (void)lnv_ui_semantic_announce(ui, lnv_semantic_id_node(node), LNV_LIVE_POLITE, st->title);
}

static void lnv_wcal_refresh_today_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st)
{
    int32_t today;
    if (st->today_given) return;
    today = lnv_wcal_day_(lnv_ui_date_now_(ui).date);
    if (today == st->today) return;
    st->today = today;
    st->names_known = false;
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    lnv_wcal_go_home_(ui, node, st);
}

static void lnv_wcal_choose_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, int32_t day)
{
    const LnvWcalPage_ p = lnv_wcal_page_(ui, st);
    LnvDate d;
    if (!lnv_wcal_can_choose_(ui, st, &p, day)) return;
    d = lnv_wcal_date_(day);
    if (st->picked != NULL) {
        lnv_wcal_go_(ui, node, st, day, st->view);
        st->picked(ui, st->host, d);
        return;
    }
    if (day == st->date) {
        lnv_wcal_go_(ui, node, st, day, st->view);
        return;
    }
    if (lnv_calendar_set_date(ui, node, &d) != LNV_OK) return;   /* no memory: as if it had not been chosen */
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);   /* nothing if it is gone */
}

/* A click on a part, or the same from the keyboard or a screen reader. */
static bool lnv_wcal_activate_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, uint32_t part)
{
    const LnvWcalPage_ p = lnv_wcal_page_(ui, st);
    int32_t start = 0, end = 0;
    uint32_t cell;
    if (part == LNV_WCAL_PREV_ || part == LNV_WCAL_NEXT_) {
        if (lnv_wcal_can_turn_(st, &p, part)) lnv_wcal_turn_(ui, node, st, part == LNV_WCAL_PREV_ ? -1 : 1);
        return true;
    }
    if (part == LNV_WCAL_TITLE_) {
        if (st->view < LNV_WCAL_YEARS_VIEW_) lnv_wcal_go_(ui, node, st, st->cursor, (uint8_t)(st->view + 1u));
        return true;
    }
    cell = lnv_wcal_part_cell_(st, &p, part);
    if (cell == UINT32_MAX) return false;
    if (st->view == LNV_WCAL_DAYS_VIEW_) {
        lnv_wcal_choose_(ui, node, st, p.first + (int32_t)cell);
        return true;
    }
    if (!lnv_wcal_cell_days_(st, &p, cell, &start, &end) || end < lnv_wcal_lo_(st) || start > lnv_wcal_hi_(st)) return true;
    lnv_wcal_go_(ui, node, st,
                 lnv_wcal_add_months_(st->cursor, st->view == LNV_WCAL_MONTHS_VIEW_ ? (int32_t)cell + 1 - (int32_t)p.month
                                                                                    : (p.first + (int32_t)cell - p.year) * 12),
                 (uint8_t)(st->view - 1u));
    return true;
}

static bool lnv_wcal_key_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, bool rtl, LnvKey key, LnvKeyMods mods)
{
    const LnvWcalPage_ p = lnv_wcal_page_(ui, st);
    const bool days = st->view == LNV_WCAL_DAYS_VIEW_;
    const bool ctrl = (mods & LNV_MOD_CTRL) != 0u, shift = (mods & LNV_MOD_SHIFT) != 0u;
    const int32_t unit = st->view == LNV_WCAL_YEARS_VIEW_ ? 12 : 1;   /* months in a cell */
    int32_t cells = 0, months = 0, day = st->cursor;
    if ((mods & (LNV_MOD_ALT | LNV_MOD_SUPER)) != 0u) return false;
    if (ctrl) {
        if (shift) return false;
        if (key == LNV_KEY_UP) return lnv_wcal_activate_(ui, node, st, LNV_WCAL_TITLE_);
        if (key == LNV_KEY_DOWN) return days || lnv_wcal_activate_(ui, node, st, lnv_wcal_cursor_part_(ui, st));
        if (key != LNV_KEY_HOME || !days) return false;
        lnv_wcal_refresh_today_(ui, node, st);
        lnv_wcal_go_(ui, node, st, st->today, st->view);
        return true;
    }
    switch (key) {
    case LNV_KEY_LEFT: cells = rtl ? 1 : -1; break;
    case LNV_KEY_RIGHT: cells = rtl ? -1 : 1; break;
    case LNV_KEY_UP: cells = days ? -7 : -3; break;
    case LNV_KEY_DOWN: cells = days ? 7 : 3; break;
    case LNV_KEY_HOME: cells = days ? -((day - p.first) % 7) : (int32_t)LNV_WCAL_FIRST_CELL_ - (int32_t)lnv_wcal_cursor_part_(ui, st); break;
    case LNV_KEY_END: cells = days ? 6 - (day - p.first) % 7 : (int32_t)LNV_WCAL_FIRST_CELL_ + 11 - (int32_t)lnv_wcal_cursor_part_(ui, st); break;
    case LNV_KEY_PAGEUP: months = -lnv_wcal_page_months_(st); break;
    case LNV_KEY_PAGEDOWN: months = lnv_wcal_page_months_(st); break;
    case LNV_KEY_RETURN:
    case LNV_KEY_SPACE: return lnv_wcal_activate_(ui, node, st, lnv_wcal_cursor_part_(ui, st));
    default: return false;
    }
    if (shift && (months == 0 || !days)) return false;
    if (shift) months *= 12;
    if (days) day += cells;   /* no overflow: at most 7 beyond the last day */
    else months += cells * unit;
    if (months != 0) day = lnv_wcal_add_months_(day, months);
    lnv_wcal_go_(ui, node, st, day, st->view);
    return true;
}

/* ==== Widget callbacks ======================================================================= */

static void lnv_wcal_ask_again_(LnvUi *ui, LnvUiCalendarState_ *st)
{
    st->flags_known = false;
    lnv_ui_mark_node_dirty_handle_(ui, st->days.calendar, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static LnvResult lnv_wcal_init_(const LnvWidgetSelf *self)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->days.calendar = self->node;
    st->date = -1;
    st->max_day = LNV_WCAL_LAST_DAY_;
    st->today = st->cursor = lnv_wcal_day_(lnv_ui_date_now_(self->ui).date);
    lnv_strbuf_init(&st->names, self->ui->alloc);
    return LNV_OK;
}

static void lnv_wcal_fini_(const LnvWidgetSelf *self)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    uint32_t i;
    if (st == NULL) return;
    lnv_strbuf_destroy(&st->names);
    lnv_w_text_cache_fini_(self->ui, &st->title_tc);
    for (i = 0u; i < 31u; ++i) lnv_w_text_cache_fini_(self->ui, &st->number_tc[i]);
    for (i = 0u; i < 7u; ++i) lnv_w_text_cache_fini_(self->ui, &st->weekday_tc[i]);
    for (i = 0u; i < 6u; ++i) lnv_w_text_cache_fini_(self->ui, &st->week_tc[i]);
    for (i = 0u; i < 12u; ++i) lnv_w_text_cache_fini_(self->ui, &st->name_tc[i]);
}

static LnvMeasureResult lnv_wcal_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const float h = fmaxf(12.0f, lnv_w_theme_float_(self->ui, n, "control.height", 28.0f));
    LnvMeasureResult m;
    lnv_ui_icon_mark_needed_(self->ui, "chevron-left");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-right");
    if (st != NULL) st->names_known = false;   /* the style or the built-in strings may be others */
    m.size.x = fmaxf(c.min_width, fminf(7.0f * (h + 8.0f) + (st != NULL && st->week_numbers ? h + 4.0f : 0.0f), c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(8.0f * h, c.max_height));
    m.baseline = NAN;
    return m;
}

typedef struct LnvWcalInk_ {
    LnvColor8 text, muted, off, accent, on_accent, band, hover, press;
    LnvCornerRadii radii;
    float font_size;
} LnvWcalInk_;

static LnvColor8 lnv_wcal_ink_(const LnvUi *ui, const LnvUiNode_ *n, const char *token, LnvColor8 fallback, bool disabled)
{
    const LnvColor8 c = lnv_w_theme_color_(ui, n, token, fallback);
    return disabled ? lnv_w_color_with_alpha_(c, 0.45f) : c;
}

static void lnv_wcal_text_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvUiTextCache_ *tc, const char *text, float size,
                           LnvRect r, LnvColor8 color)
{
    LnvUiTextParams_ tp;
    memset(&tp, 0, sizeof(tp));
    tp.text = text;
    tp.text_len = strlen(text);
    tp.max_width = r.w;
    tp.max_lines = 1u;
    tp.overflow = 1u;
    tp.align = 3u;   /* left, also from right to left: it is put into the middle here */
    tp.font_size = size;
    (void)lnv_w_text_cache_measure_(ui, n, tc, &tp);
    lnv_w_text_cache_draw_(ui, canvas, tc, lnv_vec2(r.x + fmaxf(0.0f, (r.w - tc->measured_w) * 0.5f), r.y + (r.h - tc->measured_h) * 0.5f),
                           r, true, color);
}

static void lnv_wcal_fill_(LnvCanvas *canvas, LnvRect r, LnvCornerRadii radii, LnvColor8 color)
{
    const LnvPaint paint = lnv_paint_solid(color);
    lnv_canvas_fill_rounded_rect(canvas, r, radii, &paint);
}

static void lnv_wcal_ring_(LnvCanvas *canvas, LnvRect r, LnvCornerRadii radii, LnvColor8 color)
{
    const LnvPaint paint = lnv_paint_solid(color);
    LnvStroke s;
    memset(&s, 0, sizeof(s));
    s.width = 1.0f;
    s.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rounded_rect(canvas, r, radii, &s, &paint);
}

/* The coloured part of a cell. */
static LnvRect lnv_wcal_mark_rect_(const LnvWcalGeom_ *g, LnvRect cell)
{
    const float w = g->days ? fminf(cell.w - 4.0f, cell.h + 4.0f) : cell.w - 8.0f, h = g->days ? cell.h - 4.0f : fminf(cell.h - 8.0f, 36.0f);
    return lnv_rect(cell.x + (cell.w - w) * 0.5f, cell.y + (cell.h - h) * 0.5f, fmaxf(0.0f, w), fmaxf(0.0f, h));
}

typedef struct LnvWcalCellLook_ {
    const char *text;
    LnvUiTextCache_ *tc;
    uint32_t part;
    LnvCalendarDayFlags flags;
    bool chosen;
    bool today;
    bool outside;            /* belongs to the month before or behind */
} LnvWcalCellLook_;

static void lnv_wcal_draw_cell_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiCalendarState_ *st, LnvCanvas *canvas, const LnvWcalGeom_ *g,
                                const LnvWcalInk_ *ink, uint32_t cell, const LnvWcalCellLook_ *look)
{
    const LnvRect r = lnv_wcal_cell_rect_(g, cell);
    LnvRect m = lnv_wcal_mark_rect_(g, r);
    const bool off = (look->flags & LNV_CALENDAR_DAY_DISABLED) != 0u;
    const bool starts = (look->flags & LNV_CALENDAR_DAY_RANGE_START) != 0u, ends = (look->flags & LNV_CALENDAR_DAY_RANGE_END) != 0u;
    const bool filled = look->chosen || starts || ends;
    const LnvColor8 *under = filled || off ? NULL : st->pressed == look->part ? &ink->press : st->hovered == look->part ? &ink->hover : NULL;
    LnvColor8 text = filled ? ink->on_accent : off ? ink->off : look->outside ? ink->muted : ink->text;
    LnvColor8 mark = filled ? ink->on_accent : off ? ink->off : ink->accent, ring = ink->accent;
    if ((look->flags & LNV_CALENDAR_DAY_IN_RANGE) != 0u || starts != ends) {   /* from edge to edge, or from the middle of the first and last day */
        const float a = starts ? r.w * 0.5f : 0.0f, b = ends ? r.w * 0.5f : r.w;
        const LnvPaint band = lnv_paint_solid(ink->band);
        if (b > a) lnv_canvas_fill_rect(canvas, lnv_rect(g->rtl ? r.x + r.w - b : r.x + a, m.y, b - a, m.h), &band);
    }
    if ((n->states & LNV_STATE_FOCUS_VISIBLE) != 0u && lnv_wcal_cursor_part_(ui, st) == look->part) {
        lnv_w_draw_row_focus_ring_(ui, n, canvas, lnv_rect(m.x - 2.0f, m.y - 2.0f, m.w + 4.0f, m.h + 4.0f), ink->radii);
        if (filled) m = lnv_rect(m.x + 1.0f, m.y + 1.0f, fmaxf(0.0f, m.w - 2.0f), fmaxf(0.0f, m.h - 2.0f));   /* the ring has the same color */
    }
    if (filled) lnv_wcal_fill_(canvas, m, ink->radii, ink->accent);
    if (under != NULL) {   /* the pointer */
        lnv_wcal_fill_(canvas, m, ink->radii, *under);
        text = lnv_w_on_fill_(ui, n, text, *under);
        mark = ring = lnv_w_on_fill_(ui, n, ink->accent, *under);
    }
    if (look->today && filled) lnv_wcal_ring_(canvas, lnv_rect(m.x + 2.0f, m.y + 2.0f, m.w - 4.0f, m.h - 4.0f), ink->radii, ink->on_accent);
    else if (look->today) lnv_wcal_ring_(canvas, m, ink->radii, ring);
    lnv_wcal_text_(ui, n, canvas, look->tc, look->text, 0.0f, lnv_rect(r.x + 2.0f, r.y, fmaxf(0.0f, r.w - 4.0f), r.h), text);
    if ((look->flags & LNV_CALENDAR_DAY_MARKED) != 0u) {
        lnv_wcal_fill_(canvas, lnv_rect(m.x + m.w * 0.5f - 1.5f, m.y + m.h - 4.0f, 3.0f, 3.0f), lnv_corner_radii(1.5f), mark);
    }
}

/* The day goes on while the control is seen, and then only: the timer is set when it is drawn.
 * Wake an hour before midnight when more than an hour remains so a 23-hour DST spring-forward day still rolls over on time. */
static void lnv_wcal_watch_midnight_(const LnvWidgetSelf *self, LnvUiCalendarState_ *st)
{
    LnvDateTime now;
    int64_t wait = 0;
    if (st->today_given || st->timer_set) return;
    now = lnv_ui_date_now_(self->ui);
    if (lnv_wcal_day_(now.date) == st->today) {
        const int64_t left = (24 * 3600 - (now.time.hour * 3600 + now.time.minute * 60 + now.time.second)) * LNV_NS_PER_SEC;
        const int64_t hour = 3600 * LNV_NS_PER_SEC;
        wait = left > hour ? left - hour : left;
    }
    st->timer_set = true;
    lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, wait));
}

static void lnv_wcal_draw_days_(LnvUi *ui, const LnvUiNode_ *n, LnvUiCalendarState_ *st, LnvCanvas *canvas, const LnvWcalGeom_ *g,
                                const LnvWcalPage_ *p, const LnvWcalInk_ *ink)
{
    const LnvDateStyle *style = lnv_ui_date_style_(ui);
    const uint8_t *flags = lnv_wcal_flags_(ui, st, p->first);
    const uint32_t first_day = lnv_wcal_first_day_(ui, st);
    char buf[16];
    uint32_t i;
    for (i = 0u; i < 7u; ++i) {
        lnv_wcal_text_(ui, n, canvas, &st->weekday_tc[i], style->weekdays_short[(first_day + i) % 7u], ink->font_size * 0.86f,
                       lnv_wcal_rect_(g, g->week_w + (float)i * g->col_w, g->row_h, g->col_w, g->row_h), ink->muted);
    }
    for (i = 0u; i < 6u && st->week_numbers; ++i) {   /* of the Thursday, wherever the week begins */
        const int32_t thursday = p->first + (int32_t)(i * 7u + (LNV_WEEKDAY_THURSDAY + 7u - first_day) % 7u);
        if (thursday < 0 || thursday > LNV_WCAL_LAST_DAY_) continue;
        (void)snprintf(buf, sizeof(buf), "%u", (unsigned)lnv_date_iso_week(lnv_wcal_date_(thursday), NULL));
        lnv_wcal_text_(ui, n, canvas, &st->week_tc[i], buf, ink->font_size * 0.86f,
                       lnv_wcal_rect_(g, 0.0f, (float)(i + 2u) * g->row_h, g->week_w, g->row_h), ink->muted);
    }
    for (i = 0u; i < LNV_WCAL_CELLS_; ++i) {
        const int32_t day = p->first + (int32_t)i;
        LnvWcalCellLook_ look;
        uint32_t number;
        memset(&look, 0, sizeof(look));
        look.part = lnv_wcal_cell_part_(st, p, i);
        if (look.part == LNV_WCAL_NONE_) continue;
        number = lnv_wcal_date_(day).day;
        (void)snprintf(buf, sizeof(buf), "%u", (unsigned)number);
        look.text = buf;
        look.tc = &st->number_tc[number - 1u];
        look.flags = flags[i];
        if (day < st->min_day || day > st->max_day) look.flags |= LNV_CALENDAR_DAY_DISABLED;
        look.chosen = day == st->date;
        look.today = day == st->today;
        look.outside = day < p->start || day > p->end;
        lnv_wcal_draw_cell_(ui, n, st, canvas, g, ink, i, &look);
    }
}

static void lnv_wcal_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvColor8 blue = lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu), grey = lnv_color8(0x64u, 0x74u, 0x8Bu, 0xFFu);
    LnvWcalInk_ ink;
    LnvWcalGeom_ g;
    LnvWcalPage_ p;
    uint32_t i;
    bool disabled;
    if (st == NULL || n == NULL) return;
    lnv_wcal_watch_midnight_(self, st);
    disabled = (n->states & LNV_STATE_DISABLED) != 0u;
    g = lnv_wcal_geom_(n, st, bounds);
    p = lnv_wcal_page_(ui, st);
    ink.text = lnv_w_effective_fg_(ui, n);
    if (disabled) ink.text = lnv_w_color_with_alpha_(ink.text, 0.45f);
    ink.muted = lnv_wcal_ink_(ui, n, "color.textMuted", grey, disabled);
    ink.off = lnv_wcal_ink_(ui, n, "color.textDisabled", lnv_color8(0x94u, 0xA3u, 0xB8u, 0xFFu), disabled);
    ink.accent = lnv_wcal_ink_(ui, n, "color.accent", blue, disabled);
    ink.on_accent = lnv_w_theme_color_(ui, n, "color.accentText", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
    ink.band = lnv_wcal_ink_(ui, n, "color.list.selected", lnv_color8(0xDBu, 0xEAu, 0xFEu, 0xFFu), disabled);
    ink.hover = lnv_w_theme_color_(ui, n, "color.surfaceHover", lnv_color8(0xE4u, 0xE9u, 0xF2u, 0xFFu));
    ink.press = lnv_w_theme_color_(ui, n, "color.surfacePressed", lnv_color8(0xD5u, 0xDCu, 0xE8u, 0xFFu));
    ink.radii = lnv_w_theme_radii_(ui, n, "radius.sm", 5.0f);
    ink.font_size = n->inherit_cache.font_size > 0.0f ? n->inherit_cache.font_size : 14.0f;

    for (i = LNV_WCAL_PREV_; i <= LNV_WCAL_NEXT_; ++i) {
        const LnvRect r = lnv_wcal_head_rect_(&g, i), m = lnv_rect(r.x + 2.0f, r.y + 2.0f, fmaxf(0.0f, r.w - 4.0f), fmaxf(0.0f, r.h - 4.0f));
        const bool on = !disabled && (i == LNV_WCAL_TITLE_ ? st->view < LNV_WCAL_YEARS_VIEW_ : lnv_wcal_can_turn_(st, &p, i));
        const LnvColor8 *under = !on ? NULL : st->pressed == i ? &ink.press : st->hovered == i ? &ink.hover : NULL;
        LnvColor8 fg = on || i == LNV_WCAL_TITLE_ ? ink.text : ink.off;
        if (under != NULL) {
            lnv_wcal_fill_(canvas, m, ink.radii, *under);
            fg = lnv_w_on_fill_(ui, n, fg, *under);
        }
        if (i == LNV_WCAL_TITLE_) {
            lnv_wcal_set_title_(ui, st, &p);
            lnv_wcal_text_(ui, n, canvas, &st->title_tc, st->title, 0.0f, r, fg);
        } else {
            const float size = fminf(14.0f, fmaxf(0.0f, r.h - 8.0f));
            lnv_ui_icon_draw_(ui, canvas, (i == LNV_WCAL_PREV_) == g.rtl ? "chevron-right" : "chevron-left",
                              lnv_rect(r.x + (r.w - size) * 0.5f, r.y + (r.h - size) * 0.5f, size, size), fg);
        }
    }
    if (g.days) {
        lnv_wcal_draw_days_(ui, n, st, canvas, &g, &p, &ink);
        return;
    }
    for (i = 0u; i < 12u; ++i) {
        const bool months = st->view == LNV_WCAL_MONTHS_VIEW_;
        LnvWcalCellLook_ look;
        int32_t start = 0, end = 0;
        memset(&look, 0, sizeof(look));
        if (!lnv_wcal_cell_days_(st, &p, i, &start, &end)) continue;
        (void)snprintf(st->year_text[i], sizeof(st->year_text[i]), "%d", (int)(p.first + (int32_t)i));
        look.text = months ? lnv_ui_date_style_(ui)->months[i] : st->year_text[i];
        look.tc = &st->name_tc[i];
        look.part = LNV_WCAL_FIRST_CELL_ + i;
        look.flags = end < lnv_wcal_lo_(st) || start > lnv_wcal_hi_(st) ? LNV_CALENDAR_DAY_DISABLED : 0u;
        look.chosen = st->date >= start && st->date <= end;
        look.today = st->today >= start && st->today <= end;
        lnv_wcal_draw_cell_(ui, n, st, canvas, &g, &ink, i, &look);
    }
}

bool lnv_wcal_wheel_(const LnvUiNode_ *n, const LnvUiEvent *event, float *rest, int32_t *out_notches)
{
    const float wy = event->input != NULL ? event->input->u.pointer.wheel_y : 0.0f;
    float notches;
    if ((n->states & LNV_STATE_FOCUSED) == 0u || !isfinite(wy) || wy == 0.0f) return false;
    if ((wy > 0.0f) != (*rest > 0.0f)) *rest = 0.0f;
    *rest = fmaxf(-100.0f, fminf(*rest + wy, 100.0f));
    notches = truncf(*rest * 1.001f);
    *rest -= notches;
    *out_notches = (int32_t)notches;
    return true;
}

static bool lnv_wcal_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvNode node = self->node;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t part;
    if (st == NULL || n == NULL || event == NULL) return false;
    if (event->type == LNV_UI_EVENT_TIMER) {
        st->timer_set = false;
        lnv_wcal_refresh_today_(ui, node, st);
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);   /* drawing sets the next one */
        return true;
    }
    if ((n->states & LNV_STATE_DISABLED) != 0u) return false;
    switch (event->type) {
    case LNV_UI_EVENT_FOCUS_GAINED:
        lnv_wcal_refresh_today_(ui, node, st);
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        return false;
    case LNV_UI_EVENT_FOCUS_LOST:
        st->wheel_rest = 0.0f;
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        return false;
    case LNV_UI_EVENT_POINTER_MOVE:
    case LNV_UI_EVENT_POINTER_LEAVE:
        part = event->type == LNV_UI_EVENT_POINTER_MOVE ? lnv_wcal_hit_(ui, n, st, event->position) : LNV_WCAL_NONE_;
        if (part != st->hovered) {
            st->hovered = part;
            lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    case LNV_UI_EVENT_POINTER_CANCEL:
        st->pressed = LNV_WCAL_NONE_;
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        return false;
    case LNV_UI_EVENT_POINTER_DOWN:
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        part = lnv_wcal_hit_(ui, n, st, event->position);
        (void)lnv_node_focus(ui, node, LNV_FOCUS_POINTER);
        st = lnv_wcal_state_(ui, node);   /* a handler of the focus may have done anything */
        if (st == NULL) return true;
        st->pressed = part;
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        return true;
    case LNV_UI_EVENT_POINTER_UP: {
        const uint32_t was = st->pressed;
        if (event->input == NULL || event->input->u.pointer.button != LNV_BUTTON_LEFT) return false;
        st->pressed = LNV_WCAL_NONE_;
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
        return was != LNV_WCAL_NONE_ && was == lnv_wcal_hit_(ui, n, st, event->position) && lnv_wcal_activate_(ui, node, st, was);
    }
    case LNV_UI_EVENT_KEY_DOWN:
        return event->input != NULL && lnv_wcal_key_(ui, node, st, n->layout_cache.direction == 2u, event->input->u.key.key, event->input->u.key.mods);
    case LNV_UI_EVENT_POINTER_WHEEL: {
        int32_t notches;
        if (!lnv_wcal_wheel_(n, event, &st->wheel_rest, &notches)) return false;
        if (notches != 0) lnv_wcal_go_(ui, node, st, lnv_wcal_add_months_(st->cursor, -notches * lnv_wcal_page_months_(st)), st->view);
        return true;
    }
    default: return false;
    }
}

static bool lnv_wcal_is_day_prop_(LnvPropId prop)
{
    return prop == LNV_PROP_DATE || prop == LNV_PROP_MIN_DATE || prop == LNV_PROP_MAX_DATE || prop == LNV_PROP_TODAY;
}

static bool lnv_wcal_text_ok_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop, const char *text, size_t len)
{
    int32_t day;
    LNV_UNUSED(ui);
    LNV_UNUSED(n);
    return !lnv_wcal_is_day_prop_(prop) || lnv_wcal_read_day_(text, len, &day);
}

static void lnv_wcal_set_chosen_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, int32_t day)
{
    const int32_t old = st->date;
    if (day == old) return;
    st->date = day;
    if (old >= 0) lnv_uisem_notify_state_(ui, lnv_semantic_id_virtual(node, LNV_WCAL_FIRST_DAY_ + (uint32_t)old), LNV_SEM_STATE_SELECTED, 0u);
    if (day >= 0) lnv_uisem_notify_state_(ui, lnv_semantic_id_virtual(node, LNV_WCAL_FIRST_DAY_ + (uint32_t)day), 0u, LNV_SEM_STATE_SELECTED);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
}

static void lnv_wcal_set_today_(LnvUi *ui, LnvNode node, LnvUiCalendarState_ *st, int32_t day)
{
    st->today_given = day >= 0;
    if (day < 0) {
        lnv_wcal_refresh_today_(ui, node, st);
    } else if (day != st->today) {
        st->today = day;
        st->names_known = false;
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
}

static void lnv_wcal_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, prop);
    LnvValue v;
    int32_t day;
    if (st == NULL || n == NULL || pe == NULL) return;
    memset(&v, 0, sizeof(v));
    if (lnv_wcal_is_day_prop_(prop) || prop == LNV_PROP_FIRST_DAY_OF_WEEK || prop == LNV_PROP_SHOW_WEEK_NUMBERS) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
    }
    if (prop == LNV_PROP_FIRST_DAY_OF_WEEK || prop == LNV_PROP_SHOW_WEEK_NUMBERS) {
        if (prop == LNV_PROP_SHOW_WEEK_NUMBERS) {
            st->week_numbers = v.type == LNV_VALUE_BOOL && v.u.b;
        } else {
            st->first_day = v.type == LNV_VALUE_ENUM && v.u.bits <= 7u ? (uint8_t)v.u.bits : 0u;
            lnv_uisem_notify_structure_(ui, self->node);
        }
        return;
    }
    if (!lnv_wcal_is_day_prop_(prop)) return;
    if (!lnv_wcal_read_day_(v.type == LNV_VALUE_STRING ? v.u.str.ptr : NULL, v.type == LNV_VALUE_STRING ? v.u.str.len : 0u, &day)) {
        ui->prop_refused = LNV_ERR_INVALID_ARGUMENT;
        return;
    }
    if (prop == LNV_PROP_DATE) {
        st->moved = false;
        if (day == st->date) return;
        lnv_wcal_set_chosen_(ui, self->node, st, day);
    } else if (prop == LNV_PROP_MIN_DATE) {
        st->min_day = day >= 0 ? day : 0;
    } else if (prop == LNV_PROP_MAX_DATE) {
        st->max_day = day >= 0 ? day : LNV_WCAL_LAST_DAY_;
    } else {
        lnv_wcal_set_today_(ui, self->node, st, day);
    }
    lnv_wcal_go_home_(ui, self->node, st);
}

/* ==== Semantics ============================================================================== */

static void lnv_wcal_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    LnvWcalPage_ p;
    out->role = LNV_ROLE_LIST;
    if (st == NULL) return;
    p = lnv_wcal_page_(self->ui, st);
    lnv_wcal_set_title_(self->ui, st, &p);
    if (out->name == NULL || out->name[0] == '\0') out->name = st->title;
}

static uint32_t lnv_wcal_sem_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    const LnvUiCalendarState_ *st = (const LnvUiCalendarState_ *)self->state;
    LnvWcalPage_ p;
    uint32_t i, count = 0u;
    if (st == NULL) return 0u;
    p = lnv_wcal_page_(self->ui, st);
    for (i = 0u; i < 3u + (st->view == LNV_WCAL_DAYS_VIEW_ ? LNV_WCAL_CELLS_ : 12u); ++i) {
        const uint32_t part = i < 3u ? LNV_WCAL_PREV_ + i : lnv_wcal_cell_part_(st, &p, i - 3u);
        if (part == LNV_WCAL_NONE_) continue;
        if (out_sub_ids != NULL && count < max) out_sub_ids[count] = part;
        ++count;
    }
    return count;
}

/* All 42 at once: the strings that have been handed out stay where they are. */
static LnvResult lnv_wcal_make_names_(LnvUi *ui, LnvUiCalendarState_ *st, int32_t first)
{
    const LnvDateStyle *style = lnv_ui_date_style_(ui);
    char buf[4u * LNV_DATE_STR_MAX_BYTES_];   /* more than any full date can have: two names and the text of the pattern */
    LnvResult r = LNV_OK;
    uint32_t i;
    if (st->names_known && st->names_first == first) return LNV_OK;
    st->names_known = false;
    lnv_strbuf_clear(&st->names);
    for (i = 0u; i < LNV_WCAL_CELLS_ && r == LNV_OK; ++i) {
        const int32_t day = first + (int32_t)i;
        LnvDateTime v;
        size_t len = 0u;
        if (day < 0 || day > LNV_WCAL_LAST_DAY_) continue;
        memset(&v, 0, sizeof(v));
        v.date = lnv_wcal_date_(day);
        st->name_at[i] = (uint32_t)st->names.len;
        r = lnv_date_time_format(v, style->full_date, style, buf, sizeof(buf), &len);
        if (r == LNV_OK) r = lnv_strbuf_append(&st->names, lnv_str_make(buf, len));
        if (r == LNV_OK && day == st->today) {
            r = lnv_strbuf_append(&st->names, lnv_str_from_cstr(", "));
            if (r == LNV_OK) r = lnv_strbuf_append(&st->names, lnv_str_from_cstr(lnv_ui_get_builtin_str_(ui, LNV_UI_STR_TODAY)));
        }
        if (r == LNV_OK) r = lnv_strbuf_append(&st->names, lnv_str_make("", 1u));   /* the NUL */
    }
    if (r != LNV_OK) return r;
    st->names_first = first;
    st->names_known = true;
    return LNV_OK;
}

static LnvResult lnv_wcal_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvWcalPage_ p;
    LnvWcalGeom_ g;
    uint32_t cell;
    bool off = false;
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    p = lnv_wcal_page_(ui, st);
    if (n->layout.has_arranged) g = lnv_wcal_geom_(n, st, lnv_node_window_bounds(ui, self->node));
    else memset(&g, 0, sizeof(g));
    if (sub_id == LNV_WCAL_NONE_) {
        io_info->row_count = st->view == LNV_WCAL_DAYS_VIEW_ ? 6u : 4u;
        io_info->col_count = st->view == LNV_WCAL_DAYS_VIEW_ ? 7u : 3u;
        return LNV_OK;
    }
    io_info->base.actions = LNV_SEM_ACTION_CLICK;
    if (sub_id <= LNV_WCAL_NEXT_) {
        io_info->base.role = LNV_ROLE_BUTTON;
        if (sub_id == LNV_WCAL_TITLE_) {
            lnv_wcal_set_title_(ui, st, &p);
            io_info->base.name = st->title;
            off = st->view == LNV_WCAL_YEARS_VIEW_;
        } else {
            io_info->base.name = lnv_ui_get_builtin_str_(ui, sub_id == LNV_WCAL_PREV_ ? LNV_UI_STR_PREVIOUS : LNV_UI_STR_NEXT);
            off = !lnv_wcal_can_turn_(st, &p, sub_id);
        }
        if (n->layout.has_arranged) io_info->bounds_dip = lnv_wcal_head_rect_(&g, sub_id);
    } else {
        int32_t start = 0, end = 0;
        cell = lnv_wcal_part_cell_(st, &p, sub_id);
        if (cell == UINT32_MAX) return LNV_ERR_NOT_FOUND;
        io_info->base.role = LNV_ROLE_LIST_ITEM;
        io_info->base.actions |= LNV_SEM_ACTION_SELECT;
        if (st->view == LNV_WCAL_DAYS_VIEW_) {
            const int32_t day = p.first + (int32_t)cell;
            const LnvDate d = lnv_wcal_date_(day);
            const LnvResult r = lnv_wcal_make_names_(ui, st, p.first);
            if (r != LNV_OK) return r;
            io_info->base.name = lnv_strbuf_cstr(&st->names) + st->name_at[cell];
            io_info->pos_in_set = d.day;
            io_info->set_size = lnv_date_days_in_month(d.year, d.month);
            io_info->row_index = cell / 7u + 1u;
            io_info->col_index = cell % 7u + 1u;
            start = end = day;
            off = !lnv_wcal_can_choose_(ui, st, &p, day);
        } else {
            (void)lnv_wcal_cell_days_(st, &p, cell, &start, &end);
            if (st->view == LNV_WCAL_YEARS_VIEW_) (void)snprintf(st->year_text[cell], sizeof(st->year_text[cell]), "%d", (int)(p.first + (int32_t)cell));
            io_info->base.name = st->view == LNV_WCAL_YEARS_VIEW_ ? st->year_text[cell] : lnv_ui_date_style_(ui)->months[cell];
            io_info->pos_in_set = cell + 1u;
            io_info->set_size = 12u;
            io_info->row_index = cell / 3u + 1u;
            io_info->col_index = cell % 3u + 1u;
            off = end < lnv_wcal_lo_(st) || start > lnv_wcal_hi_(st);
        }
        if (st->date >= start && st->date <= end) io_info->base.states |= LNV_SEM_STATE_SELECTED;
        if (sub_id == lnv_wcal_cursor_part_(ui, st) && (n->states & LNV_STATE_FOCUSED) != 0u) io_info->base.states |= LNV_SEM_STATE_FOCUSED;
        if (n->layout.has_arranged) io_info->bounds_dip = lnv_wcal_cell_rect_(&g, cell);
    }
    if (off || (n->states & LNV_STATE_DISABLED) != 0u) {
        io_info->base.states |= LNV_SEM_STATE_DISABLED;
        io_info->base.actions = 0u;
    }
    return LNV_OK;
}

static LnvResult lnv_wcal_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvResult r;
    LNV_UNUSED(arg);
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == LNV_WCAL_NONE_) return LNV_ERR_UNSUPPORTED;
    r = lnv_wcal_sem_info_(self, sub_id, &info);
    if (r != LNV_OK) return r;
    if ((info.base.states & LNV_SEM_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;
    if ((info.base.actions & action) == 0u) return LNV_ERR_UNSUPPORTED;
    (void)lnv_wcal_activate_(self->ui, self->node, st, sub_id);
    return LNV_OK;
}

static uint32_t lnv_wcal_sem_focused_(const LnvWidgetSelf *self)
{
    const LnvUiCalendarState_ *st = (const LnvUiCalendarState_ *)self->state;
    return st != NULL ? lnv_wcal_cursor_part_(self->ui, st) : 0u;
}

static uint32_t lnv_wcal_sem_hit_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUiCalendarState_ *st = (const LnvUiCalendarState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    return st != NULL && n != NULL ? lnv_wcal_hit_(self->ui, n, st, local_point) : 0u;
}

/* ==== API ==================================================================================== */

/* The state of a Calendar or a DateTimePicker, which both begin with LnvWcalDays_. */
static LnvResult lnv_wcal_days_of_(LnvUi *ui, LnvNode node, LnvWcalDays_ **out_days)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->widget_id != LNV_WIDGET_CALENDAR && n->widget_id != LNV_WIDGET_DATE_TIME_PICKER) || n->widget_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_days = (LnvWcalDays_ *)n->widget_state;
    return LNV_OK;
}

LnvResult lnv_calendar_set_day_flags(LnvUi *ui, LnvNode node, LnvCalendarDayFlagsFn fn, void *user)
{
    LnvWcalDays_ *days = NULL;
    LnvUiCalendarState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_calendar_set_day_flags");
    if (r == LNV_OK) r = lnv_wcal_days_of_(ui, node, &days);
    if (r != LNV_OK) return r;
    days->fn = fn;
    days->user = user;
    st = lnv_wcal_state_(ui, days->calendar);
    if (st == NULL) return LNV_OK;   /* a DateTimePicker that has not been opened yet */
    st->days.fn = fn;
    st->days.user = user;
    lnv_wcal_ask_again_(ui, st);
    return LNV_OK;
}

LnvResult lnv_calendar_days_changed(LnvUi *ui, LnvNode node)
{
    LnvWcalDays_ *days = NULL;
    LnvUiCalendarState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_calendar_days_changed");
    if (r == LNV_OK) r = lnv_wcal_days_of_(ui, node, &days);
    if (r != LNV_OK) return r;
    st = lnv_wcal_state_(ui, days->calendar);
    if (st != NULL) lnv_wcal_ask_again_(ui, st);
    return LNV_OK;
}

LnvResult lnv_calendar_set_date(LnvUi *ui, LnvNode node, const LnvDate *date)
{
    char buf[16] = "";
    size_t len = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_calendar_set_date");
    if (r != LNV_OK) return r;
    if (lnv_wcal_state_(ui, node) == NULL) return lnv_ui_get_node_(ui, node) == NULL ? LNV_ERR_STALE_HANDLE : LNV_ERR_INVALID_ARGUMENT;
    if (date != NULL) {
        LnvDateTime v;
        memset(&v, 0, sizeof(v));
        v.date = *date;
        r = lnv_date_time_to_iso(v, LNV_DATE_PARTS_DATE, buf, sizeof(buf), &len);
        if (r != LNV_OK) return lnv_ui_fail_(ui, r, "lnv_calendar_set_date: not a valid date");
    }
    return lnv_node_set_string_n(ui, node, LNV_PROP_DATE, buf, len);
}

LnvResult lnv_calendar_get_date(const LnvUi *ui, LnvNode node, LnvDate *out_date)
{
    const LnvUiCalendarState_ *st;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_date != NULL);
    memset(out_date, 0, sizeof(*out_date));
    r = lnv_ui_enter_(ui, "lnv_calendar_get_date");
    if (r != LNV_OK) return r;
    st = lnv_wcal_state_(ui, node);
    if (st == NULL) return lnv_ui_get_node_(ui, node) == NULL ? LNV_ERR_STALE_HANDLE : LNV_ERR_INVALID_ARGUMENT;
    if (st->date >= 0) *out_date = lnv_wcal_date_(st->date);
    return LNV_OK;
}

void lnv_wcal_set_host_(LnvUi *ui, LnvNode calendar, LnvNode host, void (*picked)(LnvUi *ui, LnvNode host, LnvDate date),
                        const LnvWcalDays_ *days)
{
    LnvUiCalendarState_ *st = lnv_wcal_state_(ui, calendar);
    if (st == NULL) return;
    st->host = host;
    st->picked = picked;
    st->days.fn = days->fn;
    st->days.user = days->user;
    lnv_wcal_ask_again_(ui, st);
}

void lnv_wcal_open_hosted_(LnvUi *ui, LnvNode calendar)
{
    LnvUiCalendarState_ *st = lnv_wcal_state_(ui, calendar);
    if (st == NULL) return;
    st->moved = false;
    lnv_wcal_show_(ui, calendar, st, st->cursor, LNV_WCAL_DAYS_VIEW_);
}

void lnv_wcal_show_hosted_(LnvUi *ui, LnvNode calendar, const LnvWcalShown_ *shown)
{
    LnvUiCalendarState_ *st = lnv_wcal_state_(ui, calendar);
    if (st == NULL) return;
    if (shown->first_day != st->first_day || shown->week_numbers != st->week_numbers) {
        if (shown->week_numbers != st->week_numbers) lnv_ui_mark_node_dirty_handle_(ui, calendar, LNV_UI_DIRTY_MEASURE);
        st->first_day = shown->first_day;
        st->week_numbers = shown->week_numbers;
        lnv_uisem_notify_structure_(ui, calendar);
        lnv_ui_mark_node_dirty_handle_(ui, calendar, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
    st->min_day = shown->min_day >= 0 ? shown->min_day : 0;
    st->max_day = shown->max_day >= 0 ? shown->max_day : LNV_WCAL_LAST_DAY_;
    lnv_ui_mark_node_dirty_handle_(ui, calendar, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (shown->date != st->date) st->moved = false;
    lnv_wcal_set_chosen_(ui, calendar, st, shown->date);
    lnv_wcal_set_today_(ui, calendar, st, shown->today);
    lnv_wcal_go_home_(ui, calendar, st);
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_calendar_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wcal_init_, lnv_wcal_fini_, lnv_wcal_measure_, NULL, lnv_wcal_draw_,
    lnv_wcal_event_, lnv_wcal_semantics_, lnv_wcal_prop_changed_, NULL,
    lnv_wcal_sem_children_, lnv_wcal_sem_info_, lnv_wcal_sem_action_,
    lnv_wcal_sem_focused_, lnv_wcal_sem_hit_
};

static bool lnv_wcal_leave_(const LnvWidgetSelf *self)
{
    LnvUiCalendarState_ *st = (LnvUiCalendarState_ *)self->state;
    st->days.fn = NULL; /* the days keep the marks that they have */
    return true;
}

static const LnvUiClassHooks_ lnv_hooks_calendar_ = {false, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, lnv_wcal_text_ok_, NULL, NULL, NULL, NULL, lnv_wcal_leave_};

LnvResult lnv_ui_register_widget_calendar(LnvUi *ui)
{
    const LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_calendar_, &lnv_cb_calendar_,
                                                          sizeof(LnvUiCalendarState_), LNV_ALIGNOF(LnvUiCalendarState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_CALENDAR, &lnv_hooks_calendar_);
    return r;
}
