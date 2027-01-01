/*
 * The page for what the system does for a program (T7-IOS-01): the clipboard, files, vibration, turning, the bars, the user's settings.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_SYSTEM_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_SYSTEM_H

#include "pages.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t DtAction;
#define DT_ACTION_COPY 0u
#define DT_ACTION_PASTE 1u
#define DT_ACTION_IMAGE 2u
#define DT_ACTION_FORMATS 3u
#define DT_ACTION_SAVE 4u
#define DT_ACTION_OPEN 5u
#define DT_ACTION_AGAIN 6u
#define DT_ACTION_HAPTIC 7u
#define DT_ACTION_TURN 8u
#define DT_ACTION_FULL 9u
#define DT_ACTION_AWAKE 10u
#define DT_ACTION_WEB 11u
#define DT_ACTION_COUNT 12u

LnvResult dt_system_register(DtPages *p);      /* before the layout is made */
void dt_system_begin(DtPages *p);              /* when there is a store */
/* Who does it; until then every button says that there is nobody. `keep`: a file that the user does not see. Borrows all of them. */
void dt_system_set(DtPages *p, LnvPlatform *platform, LnvPlatformWindow *window, const char *keep);
void dt_system_do(DtPages *p, DtAction action);
/* A dialog has ended. */
void dt_system_event(DtPages *p, const LnvEvent *event);
/* What it takes on this thread to open a file and read all of it: how long at most, and what came of it. LNV_ERR_IO: another size. */
LnvResult dt_system_read(DtPages *p, const char *uri, uint64_t size, uint32_t *out_ms);
/* The user's settings, as they are now. */
void dt_system_tell(DtPages *p);
/* Is this in the line below the button? */
bool dt_system_said(const DtPages *p, DtAction action, const char *what);

/* For --self-test, system_steps.c: one step after the other. `file`: one of ours, where the user could have it. */
typedef struct DtSystemStep {
    uint32_t wait_ms;            /* until the next one */
    const char *shot;            /* a picture is to be taken first */
    bool stay;                   /* the same step again */
    bool done;
} DtSystemStep;
/* True: go on, it is so, or `waited_ms` was as much as it is worth. Else the step comes again soon. For what the system does in its own time, which
 * on a busy machine is not the time it takes otherwise. */
#define DT_STEP_PATIENCE_MS 15000u
bool dt_step_wait(DtSystemStep *s, bool so, uint32_t waited_ms, uint32_t most_ms);
bool dt_system_too_much(DtPages *p);           /* a clip that is too large leaves the one before as it was */
DtSystemStep dt_system_step(DtPages *p, uint32_t step, uint32_t waited_ms, const char *file, void (*expect)(bool good, const char *what));

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_SYSTEM_H */
