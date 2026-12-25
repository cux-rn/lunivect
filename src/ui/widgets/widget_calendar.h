/*
 * Lunivect UI - internal: what a DateTimePicker needs of the Calendar that it opens (RFC-0041 section 7).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_UI_WIDGET_CALENDAR_H
#define LUNIVECT_SRC_UI_WIDGET_CALENDAR_H

#include "../ui_date_style.h"
#include "widget_common.h"

/* The function that marks days. At the beginning of the state of a Calendar and of a DateTimePicker, so that the functions for
 * it work with both and none of them brings the other into a program. */
typedef struct LnvWcalDays_ {
    LnvCalendarDayFlagsFn fn;
    void *user;
    LnvNode calendar;        /* DateTimePicker: the one in its popup, if there is one; Calendar: itself */
} LnvWcalDays_;

/*
 * A calendar in a popup. It has nothing in its properties: `picked` is told what the user chooses, also if it is the same day,
 * and lnv_wcal_show_hosted_ says what is to be seen, which cannot fail. `days`: of the host.
 */
void lnv_wcal_set_host_(LnvUi *ui, LnvNode calendar, LnvNode host, void (*picked)(LnvUi *ui, LnvNode host, LnvDate date),
                        const LnvWcalDays_ *days);

typedef struct LnvWcalShown_ {
    int32_t date, min_day, max_day, today;   /* as from lnv_wcal_read_day_; -1: none */
    uint8_t first_day;                       /* LNV_PROP_FIRST_DAY_OF_WEEK_* */
    bool week_numbers;
} LnvWcalShown_;
void lnv_wcal_show_hosted_(LnvUi *ui, LnvNode calendar, const LnvWcalShown_ *shown);

/* The popup opens: the next lnv_wcal_show_hosted_ turns to the chosen day, or to today. */
void lnv_wcal_open_hosted_(LnvUi *ui, LnvNode calendar);

/* "2026-12-25", or "" for -1. False: neither. */
bool lnv_wcal_read_day_(const char *text, size_t len, int32_t *out_day);

/* Days since 0001-01-01. */
#define LNV_WCAL_LAST_DAY_ 3652058   /* 9999-12-31 */
int32_t lnv_wcal_day_(LnvDate date);
LnvDate lnv_wcal_date_(int32_t day);

/* The wheel over a control with the focus; false: not for it. A touchpad sends many small parts, which `rest` adds up:
 * `out_notches` gets the whole ones. */
bool lnv_wcal_wheel_(const LnvUiNode_ *n, const LnvUiEvent *event, float *rest, int32_t *out_notches);

/* The date and time of the system, or of a test. */
LnvDateTime lnv_ui_date_now_(const LnvUi *ui);

#endif /* LUNIVECT_SRC_UI_WIDGET_CALENDAR_H */
