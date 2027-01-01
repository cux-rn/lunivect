/*
 * The page for sound and film (T7-IOS-01): music that goes on behind a locked screen, with its buttons there; what a call and headphones
 * do to it; a film that the device has made itself. Music and film are ours: nothing of other people is in here.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_SOUND_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_SOUND_H

#include "system.h"

LNV_EXTERN_C_BEGIN

#define DT_MUSIC_RATE 16000u
#define DT_MUSIC_SECONDS 48u
#define DT_MUSIC_BYTES (44u + DT_MUSIC_RATE * DT_MUSIC_SECONDS * 2u)
/* A WAV file, one channel of 16 bits, whose end fits its beginning. `work`: DT_MUSIC_RATE * DT_MUSIC_SECONDS values. */
void dt_music_make(uint8_t *out, float *work);

void dt_away_begin(DtAway *a, int64_t now_ns, int64_t at_ns);
void dt_away_look(DtAway *a, int64_t at_ns, int64_t length_ns);
void dt_away_jump(DtAway *a, int64_t at_ns);   /* somebody has moved it there: what is between was not heard */
/* True: it was long enough to tell, and *good says whether it was heard all the time. */
bool dt_away_end(DtAway *a, int64_t now_ns, bool *good);

LnvResult dt_sound_register(DtPages *p);       /* before the layout is made */
void dt_sound_begin(DtPages *p);               /* when there is a store */
/* Who plays. Until then the buttons say that there is nobody. `film`: where it may be written, copied; NULL: nowhere; `record` writes it, on
 * a thread of its own. Borrows the others. */
void dt_sound_set(DtPages *p, LnvPlatform *platform, LnvPlatformWindow *window, LnvGpuDevice *gpu, const char *film,
                  LnvResult (*record)(const char *path));
void dt_sound_end(DtPages *p);                 /* before the UI, the platform and the GPU go */
void dt_sound_event(DtPages *p, const LnvEvent *event);
/* Four times in a second, also in the background, from when p->ticks was called. */
void dt_sound_tick(DtPages *p, int64_t now_ns);
/* The film that `record` makes. */
#define DT_FILM_FPS 60u
#define DT_FILM_PICTURES 600u
/* Before frame `frame` of the window, which is seen at `present_ns`; 0: now. True: a film plays, and wants the next one, too. */
bool dt_sound_frame(DtPages *p, uint64_t frame, int64_t present_ns);
void dt_sound_shown(DtPages *p, uint64_t frame, int64_t shown_ns);        /* that one was */
void dt_sound_leave(DtPages *p);               /* another page is opened */

void dt_sound_music(DtPages *p);               /* the buttons */
void dt_sound_film(DtPages *p);
void dt_sound_louder(DtPages *p);
/* Until a button is pressed everything plays as always, only with no volume. */
void dt_sound_hush(DtPages *p);
float dt_sound_volume(const DtPages *p);       /* of the music and the film: 0 to 1 */

/* For --self-test, sound_steps.c: as dt_system_step. */
bool dt_sound_nameless(DtPages *p);            /* controls with an empty name are made, or there are none on this system */
DtSystemStep dt_sound_step(DtPages *p, uint32_t step, uint32_t waited_ms, void (*expect)(bool good, const char *what));

void dt_sound_hush_over(DtPages *p);           /* from now on it can be heard */
void dt_sound_computer(DtPages *p);            /* what there is to do on a computer */

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_SOUND_H */
