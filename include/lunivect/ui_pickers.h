/*
 * Lunivect UI - choosing dates, times and colors (RFC-0041 §5..§8). FontPicker has only properties, and needs nothing from here.
 * SPDX-License-Identifier: MIT
 *
 * How a language writes dates is not known here: call lnv_app_set_date_language once (or lnv_ui_set_date_style with your own
 * style), otherwise the controls use English names and the order of ISO 8601.
 * @stability experimental
 */
#ifndef LUNIVECT_UI_PICKERS_H
#define LUNIVECT_UI_PICKERS_H

#include "lunivect/core/date.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

/**
 * How the date controls of `ui` write dates; they are laid out again. Without this call they use lnv_date_style_default().
 * The `lang` property does not change it.
 * @param style NULL: back to the default.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a string is NULL, not UTF-8 or longer than 256 bytes; a pattern lacks a part or
 *         has an unknown letter; `date` has names), LNV_ERR_PRECONDITION (the UI can only be read now),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. On error the style that was there stays.
 * @ownership Copies `style` and its strings.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_date_style(LnvUi *ui, const LnvDateStyle *style);

/* ==== Calendar ================================================================================ */

typedef uint32_t LnvCalendarDayFlags;
#define LNV_CALENDAR_DAY_DISABLED    0x01u   /* cannot be chosen; the keyboard can still go there */
#define LNV_CALENDAR_DAY_MARKED      0x02u   /* a dot below the number */
#define LNV_CALENDAR_DAY_IN_RANGE    0x04u   /* a band behind the number */
#define LNV_CALENDAR_DAY_RANGE_START 0x08u   /* filled like the chosen day; the band begins here */
#define LNV_CALENDAR_DAY_RANGE_END   0x10u

/**
 * What is special about `date`. Called for the 42 days that are shown, once when another month appears and once after
 * lnv_calendar_days_changed. It only reads: the UI cannot be changed in here.
 */
typedef LnvCalendarDayFlags (*LnvCalendarDayFlagsFn)(void *user, LnvDate date);

/**
 * Set or remove (`fn` NULL) the function that marks and disables days.
 * @param node A Calendar, or a DateTimePicker, which uses it for the calendar that it opens.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not such a control), LNV_ERR_PRECONDITION (the UI can only be read now),
 *         LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `user`; it must live as long as the function is set.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_set_day_flags(LnvUi *ui, LnvNode node, LnvCalendarDayFlagsFn fn, void *user);

/**
 * Ask for the flags of the days again. May be called in the function itself: the next update asks again, so a program can
 * begin to load a month when it is first asked for it.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_days_changed(LnvUi *ui, LnvNode node);

/**
 * Set the chosen day, as the `date` property does. Raises no event.
 * @param date NULL: none.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a Calendar, not a valid date), LNV_ERR_PRECONDITION, LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. On error the day that was chosen stays.
 * @ownership Borrows `date` for the call.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_set_date(LnvUi *ui, LnvNode node, const LnvDate *date);

/**
 * Read the chosen day.
 * @param out_date All zero if none is chosen.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Writes to caller-provided `out_date`.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_calendar_get_date(const LnvUi *ui, LnvNode node, LnvDate *out_date);

/* ==== DateTimePicker ========================================================================== */

/**
 * Set the value, as the `dateTime` property does. The parts that the control does not show are ignored. Raises no event.
 * @param value NULL: none.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not a DateTimePicker, a part that it shows is not valid),
 *         LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD. On error the value that was there stays.
 * @ownership Borrows `value` for the call.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_picker_set_value(LnvUi *ui, LnvNode node, const LnvDateTime *value);

/**
 * Read the value, without what the user has begun to type.
 * @param out_value The parts that the control does not show are zero.
 * @param out_has_value false: there is none, and `*out_value` is zero. Midnight is a value.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership Writes to the outputs of the caller.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_date_time_picker_get_value(const LnvUi *ui, LnvNode node, LnvDateTime *out_value, bool *out_has_value);

/* ==== ColorPicker and ColorWell =============================================================== */

#define LNV_COLOR_PICKER_MAX_SWATCHES 64u

/**
 * The row of colors to choose from, such as those of the document. None at first.
 * @param node A ColorPicker, or a ColorWell, which uses them for the panel that it opens.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (not such a control, `colors` is NULL with a count), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_STALE_HANDLE, LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD. On error the colors that were there stay.
 * @ownership Copies `colors`.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_color_picker_set_swatches(LnvUi *ui, LnvNode node, const LnvColor8 *colors, uint32_t count);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_PICKERS_H */
