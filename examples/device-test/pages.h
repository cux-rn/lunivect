/*
 * The pages of the device-test: the layout, what is drawn by hand, and the values. No window and no system: main.c gives it what happens,
 * and tests/apps/test_device_test.c draws it without a device.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_PAGES_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_PAGES_H

#include "lunivect/audio.h"
#include "lunivect/layout.h"
#include "lunivect/media.h"
#include "lunivect/media_controls.h"
#include "lunivect/ui.h"

#include "device.h"
#include "film.h"
#include "report.h"

LNV_EXTERN_C_BEGIN

#define DT_PAGE_DEVICE 0u
#define DT_PAGE_DRAW 1u
#define DT_PAGE_TOUCH 2u
#define DT_PAGE_TYPE 3u
#define DT_PAGE_SYSTEM 4u
#define DT_PAGE_SOUND 5u
#define DT_PAGE_COLOR 6u
#define DT_PAGE_VOICE 7u
#define DT_PAGE_LIFE 8u
#define DT_PAGE_RESULT 9u
#define DT_PAGE_COUNT 10u          /* of a phone */
#define DT_PAGE_DESK 10u           /* only on a computer, which has not all of the others */
#define DT_PAGE_FULL 11u           /* the question in full screen; no tab leads there */
#define DT_PAGE_ALL 12u

/* The fields on the page where things are typed. */
#define DT_FIELD_CHINESE 0u
#define DT_FIELD_ENGLISH 1u
#define DT_FIELD_EMOJI 2u
#define DT_FIELD_MAIL 3u
#define DT_FIELD_NUMBER 4u
#define DT_FIELD_PASSWORD 5u
#define DT_FIELD_LINES 6u
#define DT_FIELD_COUNT 7u

/* What the user has done on the page for the background. */
typedef uint32_t DtStep;
#define DT_STEP_LEFT 0u      /* went to another program and came back */
#define DT_STEP_LOCKED 1u
#define DT_STEP_TURNED 2u
#define DT_STEP_SPLIT 3u     /* another width at the same orientation: only an iPad does that */
#define DT_STEP_COUNT 4u

#define DT_LOG_LINES 14u

/* What the page for the system remembers (system.c). */
typedef struct DtSystem {
    LnvPlatform *platform;       /* borrowed; NULL: there is none to ask */
    LnvPlatformWindow *window;   /* borrowed, may be NULL */
    const char *keep;            /* borrowed: the file with the token of the last file, may be NULL */
    uint32_t haptic, turn;       /* how often it was pressed */
    bool full, awake;
    uint64_t asked;              /* the file dialog that is open: 1 + the action, 0 none */
    uint32_t opened_with;        /* how often another program has opened something with this one */
} DtSystem;

/* What the user has done on the page for sound. */
#define DT_SOUND_LOCKED 0u
#define DT_SOUND_BUTTONS 1u
#define DT_SOUND_UNPLUGGED 2u
#define DT_SOUND_CALLED 3u
#define DT_SOUND_DONE_COUNT 4u

/* Is the program elsewhere for a while, and does the music go on meanwhile? */
typedef struct DtAway {
    bool on;
    int64_t from_ns, heard_ns, last_ns;   /* since when; how much has been heard; where it was at the last look, -1: did not play */
} DtAway;

/* What the page for sound remembers (sound.c). */
typedef struct DtSound {
    LnvPlatform *platform;       /* borrowed, all three; NULL: there is none */
    LnvPlatformWindow *window;
    LnvGpuDevice *gpu;
    LnvNode view;                /* shows the film */
    LnvAudioEngine *engine;
    LnvAudioOutput *output;
    LnvMediaControls *controls;
    LnvMediaSource *music_source, *film_source;
    LnvMediaPlayer *music, *film;
    uint8_t *wav;                /* DT_MUSIC_BYTES: the source reads it where it is */
    float loud;
    bool hushed;                 /* nobody has pressed a button: --self-test runs at night, too */
    bool music_on, film_on;      /* what the user wants */
    bool stopped;                /* the system has the sound: see on_audio */
    bool taken;                  /* by a call, while something played */
    bool paused_outside;         /* with the button on the lock screen */
    bool done[DT_SOUND_DONE_COUNT];
    DtAway away;
    int64_t told_ns;             /* the system knows where the music is since */
    bool making;                 /* the film is being recorded, by film_thread */
    int64_t making_ns;
    LnvThread *film_thread;
    LnvResult film_result;
    LnvResult (*record)(const char *path);
    char film_path[1024];
    uint32_t pictures;           /* of the film, shown */
    bool film_direct;            /* the first of them did not go through the CPU */
    int64_t film_at_ns;          /* the time of the one that is shown */
    DtFilm seen;
} DtSound;

/* One picture of the film in HDR, made without a decoder. */
typedef struct DtStill {
    LnvGpuTexture planes[2];
} DtStill;

/* What the page for colours remembers (color.c). */
typedef struct DtColor {
    LnvGpuDevice *gpu;           /* borrowed; NULL: there is none */
    LnvNode view;                /* shows the film */
    bool open;                   /* the page is */
    bool narrow;                 /* the user has turned the colours off */
    bool told;                   /* the display has said something: */
    LnvDisplayColor kind;
    LnvGpuColorSpace space;      /* of the window */
    float headroom, most, written;
    bool making;                 /* the film is being recorded, by film_thread */
    bool plays, is_hdr;
    bool again;                  /* the GPU device was lost, and with it the picture */
    int64_t making_ns;
    LnvThread *film_thread;
    LnvResult film_result;
    LnvResult (*record)(const char *path);
    char film_path[1024];
    LnvMediaSource *source;
    LnvMediaPlayer *player;
    LnvGpuYuvFrame shown;        /* the last picture; the player's */
    int64_t shown_at_ns;         /* its time in the film */
    DtFilm seen;
    uint32_t pictures;
    DtStill still;
    /* From one frame on the display to the next, while the film plays: does it stop when the window gets another kind of surface? */
    int64_t last_shown_ns, worst_gap_ns, gaps_ns;
    uint32_t gaps;
    /* The frames that came late in the first seconds of the page, when everything is new: whose fault was it? */
    struct {
        int64_t at_ns, gap_ns;   /* since the page was opened; since the frame before */
        int64_t given_gap_ns;    /* and from handing over that one to handing over this one: as long, and it was us */
        uint32_t unseen;         /* frames in between that were drawn and never shown */
        float headroom;
        double built_ms;         /* spent on pipelines since the frame before */
        LnvGpuColorSpace space;
    } late[8];
    uint32_t late_count;
    int64_t opened_ns;
    uint64_t last_frame;
    int64_t last_given_ns;
    double built_before_ms;
} DtColor;

/* What the user has done on the page for those who listen. */
#define DT_VOICE_LAMP 0u
#define DT_VOICE_BRIGHT 1u
#define DT_VOICE_SONG 2u
#define DT_VOICE_NAME 3u
#define DT_VOICE_DIALOG 4u
#define DT_VOICE_COUNT 5u

/* What that page remembers (voice.c). */
typedef struct DtVoice {
    bool (*listens)(void);       /* is there a screen reader now? NULL: there is nobody to ask */
    LnvListModel model;          /* the songs */
    LnvNode songs, name, dialog;
    bool told_on;                /* what the page says of it */
    bool tried[DT_VOICE_COUNT];  /* done, listening or not */
    bool done[DT_VOICE_COUNT];
} DtVoice;

#define DT_DESK_COUNT 12u
struct DtDeskHost;

/* What the page for a computer remembers (desk.c). */
typedef struct DtDesk {
    const struct DtDeskHost *host;   /* borrowed; NULL: there is nobody who does it */
    LnvNode dock;
    uint32_t got[DT_DESK_COUNT]; /* DT_DESK_FIRST and so on */
    bool bad[DT_DESK_COUNT];     /* somebody says that it is wrong */
    uint32_t out;                /* so many tabs are windows */
    uint32_t made;               /* the file, since it was lifted */
    uint32_t answers, answer[2];
} DtDesk;

typedef struct DtPages {
    LnvContext *ctx;
    LnvUi *ui;
    DtReport *report;            /* borrowed */
    LnvStore *store;
    LnvLayoutDoc *doc;
    LnvLayoutInstance *inst;
    LnvNode strip, pad, zoom;
    uint32_t page;
    /* Set by main.c, may be NULL. share is the button on the last page and returns what is shown under it. */
    void (*opened)(void *user, uint32_t page);
    const char *(*share)(void *user);
    void (*ticks)(void *user);   /* from now on dt_sound_tick is to be called */
    const double *built_ms;      /* how long the GPU backend has made shaders and pipelines; NULL: it does not say */
    void (*colors)(void *user, bool wide);   /* the window shall have wide colours, or not */
    void *user;

    DtFrames frames;
    uint32_t max_fps;
    int64_t frames_told_ns;      /* the text is not new with every frame */
    bool frames_real;            /* the times are those of the display, not of the program */
    bool frames_done;            /* written down: once for each time the page is opened */
    bool frames_full;            /* as fast as the display can, when it was written down */
    uint32_t frames_runs;
    uint32_t frames_left_out;    /* since the page was opened: not shown, as the display says */

    DtFingers fingers;
    LnvTextLayout *number[DT_FINGERS];
    float zoom_scale, zoom_turn; /* radians, clockwise */
    uint32_t pinches;

    LnvNode field[DT_FIELD_COUNT];
    bool typed[DT_FIELD_COUNT];  /* it was right once */
    bool broken_emoji;
    bool simulated;              /* nothing is said about how fast it is */
    bool probed;                 /* the self-test types anything into any of them: that is not what the page asks for */
    uint32_t cover_steps;        /* how many heights the keyboard has had on its way: main.c */

    DtSystem sys;
    DtSound sound;
    DtColor color;
    DtVoice voice;
    DtDesk desk;
    bool computer;               /* a mouse, a keyboard, windows: dt_desk_set */

    bool step[DT_STEP_COUNT];
    char log[DT_LOG_LINES][160];
    uint32_t log_count, log_next;
} DtPages;

LnvResult dt_pages_create(LnvContext *ctx, LnvUi *ui, DtReport *report, DtPages *out);
void dt_pages_destroy(DtPages *p);     /* before the UI */

void dt_pages_open(DtPages *p, uint32_t page);
/* Other pages, and the words for a computer: dt_desk_set calls it. */
void dt_pages_computer(DtPages *p);
void dt_pages_set_device(DtPages *p, const DtDevice *device, const char *gpu, bool broke_off);
/* DIP and pixels of the window, and its safe area: when they have changed. */
void dt_pages_set_window(DtPages *p, float width, float height, uint32_t pixel_w, uint32_t pixel_h, float scale, LnvThickness safe);
void dt_pages_set_start(DtPages *p, int64_t given_ns, int64_t seen_ns, uint32_t frame);
/* A frame was shown. `real`: when the display says. It counts on the page that measures. `taken_ns`: when what the fingers do was asked for it,
 * 0: not known. */
void dt_pages_frame(DtPages *p, int64_t shown_ns, bool real, int64_t taken_ns);
/* The display says of a frame, given to it at `given_ns`, that it has not shown it. */
void dt_pages_frame_left_out(DtPages *p, int64_t given_ns);
/* Why this device need not be as fast as its display can; NULL: it has to be. */
const char *dt_pages_excuse(const DtDevice *device);
/* On that page the picture moves: main.c draws all the time. */
bool dt_pages_moves(const DtPages *p);
/* A text that the layout shows. */
void dt_pages_say(DtPages *p, const char *path, const char *text);
/* A line on the page for the background, and in the report. */
void dt_pages_log(DtPages *p, const char *format, ...) LNV_PRINTF_FORMAT(2, 3);
void dt_pages_done(DtPages *p, DtStep step);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_PAGES_H */
