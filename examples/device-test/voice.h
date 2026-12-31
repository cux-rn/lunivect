/*
 * The page for those who listen (T7-A11Y-01, RFC-0059): five things to do with the eyes closed. The program sees when each is done.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_VOICE_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_VOICE_H

#include "system.h"

LNV_EXTERN_C_BEGIN

#define DT_VOICE_SONG_WANTED 30u

LnvResult dt_voice_register(DtPages *p);       /* before the layout is made */
void dt_voice_begin(DtPages *p);               /* when there is a store */
LnvResult dt_voice_create(DtPages *p);         /* when there are the nodes */
void dt_voice_end(DtPages *p);                 /* before the UI is destroyed */
/* Whether somebody listens now; until this is set the page says that it does not know. */
void dt_voice_set(DtPages *p, bool (*listens)(void));
void dt_voice_tell(DtPages *p);
void dt_voice_look(DtPages *p);                /* now and then: it may have been turned on */

/* Who reads and who types: dt_device_hear and dt_device_type, or a test. */
typedef struct DtReader {
    LnvResult (*hear)(const LnvPlatformWindow *window, uint32_t what, const char *name, uint32_t *out_places, uint32_t *out_nameless);
    LnvResult (*type)(DtTypeWhat what, const char *text, LnvVec2 at);
    LnvResult (*plain)(const LnvPlatformWindow *window);       /* a field of the system's comes, and is typed in */
    void (*plain_end)(void);
} DtReader;
/* For --self-test, voice_steps.c: one step after the other, as VoiceOver would do them. Not within an update of the UI: VoiceOver never asks
 * there, and gets no answer. */
DtSystemStep dt_voice_step(DtPages *p, const DtReader *r, uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what));

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_VOICE_H */
