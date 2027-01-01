/*
 * The windows, the menus and the clipboard behind the page for a computer (desk.h, T7-MAC-01). Only in the program: it needs App.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_DESK_PROGRAM_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_DESK_PROGRAM_H

#include "lunivect/app.h"

#include "desk.h"
#include "system.h"

LNV_EXTERN_C_BEGIN

/* `folder`: where the file to drag out can be made. Borrows all but that. */
LnvResult dt_desk_program_begin(LnvApp *app, LnvWindow *window, DtPages *pages, const char *folder);
void dt_desk_program_end(void);                /* before the windows go; puts the clipboard back */
void dt_desk_program_event(const LnvEvent *event);
/* A frame of the window was seen, and when what it shows was asked for; 0: not known. */
void dt_desk_program_shown(int64_t shown_ns, int64_t taken_ns);

/* For --self-test, one step after the other: the menu, full screen with and without the layer for drags, and the short waits. */
DtSystemStep dt_desk_program_step(uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what));

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_DESK_PROGRAM_H */
