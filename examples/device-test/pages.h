/*
 * The pages of the device-test: the layout, what is drawn by hand, and the values. No window and no system: main.c gives it what happens,
 * and tests/apps/test_device_test.c draws it without a device.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_PAGES_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_PAGES_H

#include "lunivect/layout.h"
#include "lunivect/ui.h"

#include "device.h"
#include "report.h"

LNV_EXTERN_C_BEGIN

#define DT_PAGE_DEVICE 0u
#define DT_PAGE_DRAW 1u
#define DT_PAGE_TOUCH 2u
#define DT_PAGE_TYPE 3u
#define DT_PAGE_SYSTEM 4u
#define DT_PAGE_LIFE 5u
#define DT_PAGE_RESULT 6u
#define DT_PAGE_COUNT 7u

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
} DtSystem;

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
    void *user;

    DtFrames frames;
    uint32_t max_fps;
    int64_t frames_told_ns;      /* the text is not new with every frame */
    bool frames_real;            /* the times are those of the display, not of the program */
    bool frames_done;            /* written down: once for each time the page is opened */
    uint32_t frames_runs;

    DtFingers fingers;
    LnvTextLayout *number[DT_FINGERS];
    float zoom_scale, zoom_turn; /* radians, clockwise */
    uint32_t pinches;

    LnvNode field[DT_FIELD_COUNT];
    bool typed[DT_FIELD_COUNT];  /* it was right once */
    bool broken_emoji;
    uint32_t cover_steps;        /* how many heights the keyboard has had on its way: main.c */

    DtSystem sys;

    bool step[DT_STEP_COUNT];
    char log[DT_LOG_LINES][160];
    uint32_t log_count, log_next;
} DtPages;

LnvResult dt_pages_create(LnvContext *ctx, LnvUi *ui, DtReport *report, DtPages *out);
void dt_pages_destroy(DtPages *p);     /* before the UI */

void dt_pages_open(DtPages *p, uint32_t page);
void dt_pages_set_device(DtPages *p, const DtDevice *device, const char *gpu, bool broke_off);
/* DIP and pixels of the window, and its safe area: when they have changed. */
void dt_pages_set_window(DtPages *p, float width, float height, uint32_t pixel_w, uint32_t pixel_h, float scale, LnvThickness safe);
void dt_pages_set_start(DtPages *p, int64_t took_ns);
/* A frame was shown. `real`: when the display says. It counts on the page that measures. */
void dt_pages_frame(DtPages *p, int64_t shown_ns, bool real);
/* On that page the picture moves: main.c draws all the time. */
bool dt_pages_moves(const DtPages *p);
/* A text that the layout shows. */
void dt_pages_say(DtPages *p, const char *path, const char *text);
/* A line on the page for the background, and in the report. */
void dt_pages_log(DtPages *p, const char *format, ...) LNV_PRINTF_FORMAT(2, 3);
void dt_pages_done(DtPages *p, DtStep step);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_PAGES_H */
