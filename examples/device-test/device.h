/*
 * What only the system knows, and what only the system can do. device_ios.m and device_android.c do it; device_other.c is for every other
 * system, where the program is there to be compiled and to look at.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_DEVICE_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_DEVICE_H

#include "lunivect/core.h"
#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

/* The kind of device, never this one: no name, no number of it, nothing of the network (the report goes to other people). */
typedef struct DtDevice {
    char model[64];              /* "iPhone17,1"; "" where it is not known */
    char system[64];             /* "iOS 26.1" */
    char gamut[32];              /* "P3", "sRGB" */
    char build[48];              /* which build of this program it is: the commit */
    char heat[16];               /* how warm it is: it slows down when it is */
    char bench[128];             /* what is measured instead of the pages, see measure.h (tools/ios/bench_app.py); "": the pages */
    uint32_t pixel_w, pixel_h;   /* of the screen as it is built in */
    float scale;
    uint32_t max_fps;            /* 0: not known */
    float headroom;              /* how many times as bright as white it can be at most; 0: not known */
    bool low_power;              /* the user has turned it on: the display is at 60 then */
    bool hot;                    /* so warm that the system slows it down */
    bool simulated;              /* a simulator is as fast as the Mac has time for */
} DtDevice;

void dt_device_read(DtDevice *out);

/* What the display and the layer have done since dt_device_pace_begin: who waits for whom when there are too few frames. */
typedef struct DtPace {
    uint32_t calls;              /* how often the display has called the program */
    uint32_t pictures;           /* how many the layer has given to draw into */
    uint32_t drawables;          /* how many it has */
    float asked;                 /* the rate that the program asks the display for */
    double interval_ms;          /* that the display gives for one frame: on average */
    double wait_ms, worst_wait_ms;   /* for the layer to give one: on average, at worst */
} DtPace;
/* Begins to count. `drawables`: 2 or 3, and the layer has as many from now on; 0: as many as it has. */
LnvResult dt_device_pace_begin(const LnvPlatformWindow *window, uint32_t drawables);
LnvResult dt_device_pace(const LnvPlatformWindow *window, DtPace *out);
/* The folder that the user sees. */
LnvResult dt_device_documents(LnvStrBuf *out);
/* The system's sheet for sending a file. What the user does with it is not told. */
LnvResult dt_device_share(const LnvPlatformWindow *window, const char *path);
/* From now on a crash writes what is known of it into the file `path`. */
void dt_device_catch_crashes(const char *path);

/* Make a film of 10 seconds with a sound, at `path`: a white square and a beep, both at the beginning of each second. For a thread of its
 * own: it takes a second or two. */
LnvResult dt_device_film(const char *path);
/* The film of color.h in HEVC with 10 bits and HLG, without sound. LNV_ERR_UNSUPPORTED: no encoder here can do that. */
LnvResult dt_device_film_hdr(const char *path);

/* plain_ios.m: a program without anything of Lunivect in it, to compare with. It runs, and this does not return, if it has been asked for. */
bool dt_plain_main(int argc, char **argv);
/* On Android there is no main(): device_android.c calls this. */
int dt_main(int argc, char **argv);
/* `fn` on this thread after `ms`. False: not on this system. */
bool dt_device_after(uint32_t ms, void (*fn)(void *user), void *user);
/* A line of the system's own in the window, above everything that is drawn; NULL: none. */
void dt_device_words(const LnvPlatformWindow *window, const char *text);

/* ==== For --self-test ========================================================================= */

/* Turn the window; it takes a moment. LNV_ERR_UNSUPPORTED: this system cannot. An iPad whose windows are laid out by the user says so
 * only afterwards: then dt_device_turn_refused. */
LnvResult dt_device_turn(const LnvPlatformWindow *window, bool landscape);
bool dt_device_turn_refused(void);
#define DT_TOUCH_DOWN 0u
#define DT_TOUCH_MOVE 1u
#define DT_TOUCH_UP 2u
#define DT_TOUCH_CANCEL 3u
#define DT_TOUCHES 2u
/*
 * Fingers of the system's on the window, as UIKit gives them to its view. Finger i is at at[i], in DIP of the window. A move has four
 * places for each finger, on the way from where it was: a display of 60 with a sensor of 240 does that.
 */
LnvResult dt_device_touch(const LnvPlatformWindow *window, uint32_t what, const LnvVec2 *at, uint32_t count);

/* What the system's keyboard and its input methods do to the text that is being edited. LNV_ERR_PRECONDITION: none is. */
typedef enum DtTypeWhat {
    DT_TYPE_INSERT,
    DT_TYPE_MARK,                /* it is being composed */
    DT_TYPE_UNMARK,
    DT_TYPE_DELETE,              /* what an input method calls */
    DT_TYPE_PRESS_DELETE,        /* the key on the keyboard, which selects what it takes for one character first. LNV_ERR_UNSUPPORTED: it
                                  * cannot be asked for that here */
    DT_TYPE_REPLACE,             /* what is from at.x to at.y, in UTF-16; all there is if that is nothing */
    DT_TYPE_SELECT,              /* the same, a caret if that is nothing */
    DT_TYPE_DRAG_BEGIN,          /* the space bar is held, and the finger is at `at` */
    DT_TYPE_DRAG_TO,
    DT_TYPE_DRAG_END
} DtTypeWhat;
LnvResult dt_device_type(DtTypeWhat what, const char *text, LnvVec2 at);
/* What it reads there. NULL: only whether there is something. */
LnvResult dt_device_typed(LnvStrBuf *out);
/* The keyboard works on a copy of its own, as on Android: what it has typed there it can read until the control changes hands, also a password. */
bool dt_device_keeps_typed(void);
/* Whoever runs the self-test from a computer can give this program a language of its own, as the settings of Android 13 and later can. */
bool dt_device_takes_locale(void);
/* What is selected there, in bytes of that text. */
LnvResult dt_device_typed_selection(uint32_t *from, uint32_t *to);
/* What is being composed there. LNV_ERR_NOT_FOUND: nothing. */
LnvResult dt_device_typed_marked(uint32_t *from, uint32_t *to);

/* A text field of the system's in the window, with the keyboard: what that does is right. The calls above are about it then. The text can be
 * set again, and the caret is behind it. */
LnvResult dt_device_plain_begin(const LnvPlatformWindow *window);
LnvResult dt_device_plain_set(const char *text);
void dt_device_plain_end(void);

/* Calls `fn` on this thread when the system is back in its own loop: from there it types, touches and asks what a screen reader says. False:
 * not on this system, and `fn` is not called. */
bool dt_device_later(void (*fn)(void *user), void *user);

/* Is there somebody with a screen reader: VoiceOver, or TalkBack? */
bool dt_device_listens(void);
/* What VoiceOver would do in the window, to what is called `name`. LNV_ERR_NOT_FOUND: nothing it can come to is; LNV_ERR_PRECONDITION: it
 * is there, but that cannot be done with it; LNV_ERR_UNSUPPORTED: not on this system. */
#define DT_HEAR_ALL 0u           /* only count: the places where it stops, and those without a name */
#define DT_HEAR_PRESS 1u         /* tap twice */
#define DT_HEAR_MORE 2u          /* swipe up: a value */
#define DT_HEAR_PAGE 3u          /* three fingers: a page further, in a list or in what is in one */
#define DT_HEAR_BACK 4u          /* two fingers draw a Z; without a name */
#define DT_HEAR_EDITED 5u        /* nothing: is it where the system edits a text? */
#define DT_HEAR_KIND 6u          /* nothing: does it say that it is what the field of the system's says, see dt_device_plain_begin? As long as one is
                                  * edited and the other is not, there is only a note; the next time, the other way round, they are compared. The
                                  * two counts are then what the system's says and what ours says. */
LnvResult dt_device_hear(const LnvPlatformWindow *window, uint32_t what, const char *name, uint32_t *out_places, uint32_t *out_nameless);

/* The program stands still while that window is there (Android): said before it is opened, what dt_device_pick says later elsewhere. */
void dt_device_pick_next(const char *path);
/* The system's window for choosing a file is there; or it was, see above. */
bool dt_device_picking(const LnvPlatformWindow *window);
/* As if the user had chosen this file in it; NULL: as if they had closed it. */
LnvResult dt_device_pick(const LnvPlatformWindow *window, const char *path);

/* As if another program opened this file with ours. LNV_ERR_UNSUPPORTED: that cannot be done from here. */
LnvResult dt_device_open_with(const char *path);
/* The address of a file that takes seconds to come; NULL: there is none here. */
const char *dt_device_slow_file(uint32_t *out_size);

/* As if the system took the sound for a call, gave it back, and the headphones were pulled out. */
#define DT_CALL_BEGINS 0u
#define DT_CALL_OVER 1u
#define DT_UNPLUGGED 2u
#define DT_OTHER_PLAYER 3u       /* Android: another player begins; it does not give the sound back. DT_CALL_OVER ends this one and the next */
#define DT_OTHER_VOICE 4u        /* Android: somebody says something in between, and the system turns us down */
#define DT_PRESS_PAUSE 5u        /* Android: on the lock screen */
#define DT_PRESS_PLAY 6u
LnvResult dt_device_sound(uint32_t what);
/* What the lock screen says is playing, and whether it moves on. */
LnvResult dt_device_playing(LnvStrBuf *out_title, bool *moves);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_DEVICE_H */
