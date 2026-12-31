/*
 * The page where things are typed: see typing.c.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_TYPING_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_TYPING_H

#include "pages.h"

LNV_EXTERN_C_BEGIN

LnvResult dt_typing_register(DtPages *p);      /* before the layout is made */
LnvResult dt_typing_create(DtPages *p);        /* after it */
const char *dt_typing_text(const DtPages *p, uint32_t field, char *buf, size_t cap);
const char *dt_typing_left(uint32_t presses);  /* of the emoji, after 0 to 4 presses of Backspace */

/* For --self-test, typing_steps.c: what an input method does, one step after the other. */
typedef struct DtTypingStep {
    uint32_t wait_ms;            /* until the next one */
    const char *shot;            /* a picture is to be taken first */
    bool until_covered;          /* wait for the keyboard, as long as it is worth it */
    bool until_free;             /* wait until it has gone */
    bool done;
    uint32_t skip;               /* so many steps are not for this system */
} DtTypingStep;
/* `covered`: how much of the window the keyboard covers now. */
DtTypingStep dt_typing_step(DtPages *p, uint32_t step, float covered, void (*expect)(bool good, const char *what));

/* After these, typing_probe.c: the same steps as examples/android-hello has for the keyboards of Android, and after each of them the control
 * and the keyboard have the same text and the same selection. To be called again and again, with frames in between; false: it is through. */
bool dt_probe_frame(DtPages *p, void (*expect)(bool good, const char *what));

/* Before them, typing_delete.c: what a press of the key for deleting leaves, in a field of the system's and in ours. The same way; false:
 * it is through, or there is no field of the system's here. */
bool dt_delete_frame(DtPages *p, const LnvPlatformWindow *window, void (*expect)(bool good, const char *what));
/* The key on the keyboard if it can be pressed, or else what an input method calls. */
void dt_press_delete(DtPages *p);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_TYPING_H */
