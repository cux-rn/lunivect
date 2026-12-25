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

/* Tell `picked` instead of setting `date` and raising events when the user chooses a day, also if it is the same one. */
void lnv_wcal_set_host_(LnvUi *ui, LnvNode calendar, LnvNode host, void (*picked)(LnvUi *ui, LnvNode host, LnvDate date));

/* "2026-12-25", or "" for -1. False: neither. */
bool lnv_wcal_read_day_(const char *text, size_t len, int32_t *out_day);

/* Days since 0001-01-01. */
#define LNV_WCAL_LAST_DAY_ 3652058   /* 9999-12-31 */
int32_t lnv_wcal_day_(LnvDate date);
LnvDate lnv_wcal_date_(int32_t day);

/* The date and time of the system, or of a test. */
LnvDateTime lnv_ui_date_now_(const LnvUi *ui);

#endif /* LUNIVECT_SRC_UI_WIDGET_CALENDAR_H */
