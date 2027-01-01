/*
 * How the pictures of a film come to the display: seen from outside, a film with 30 pictures a second and one that loses every other one of
 * 60 look the same (T7-IOS-01).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_FILM_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_FILM_H

#include "report.h"

LNV_EXTERN_C_BEGIN

#define DT_FILM_FRAMES 32u           /* on their way to the display at once: far more than there ever are */

typedef struct DtFilm {
    uint32_t pictures, fps;      /* of the film, which begins again after the last one */
    struct {
        uint64_t frame;
        uint32_t picture;
        bool drawn;
    } on_way[DT_FILM_FRAMES];
    bool moves;                  /* `last` was seen, and nothing has stopped the film since */
    uint32_t last;
    int64_t last_ns;
    uint32_t steps, missed;      /* from one picture to another that were seen; pictures between them that nobody saw */
    int64_t all_ns, longest_ns;
} DtFilm;

void dt_film_begin(DtFilm *f, uint32_t pictures, uint32_t fps);
/* Frame `frame` of the window has the picture of the time `at_ns` in it. For each frame, also if the picture is the same. */
void dt_film_drawn(DtFilm *f, uint64_t frame, int64_t at_ns);
/* That frame was on the display. One that never is does not come here. */
void dt_film_shown(DtFilm *f, uint64_t frame, int64_t shown_ns);
/* The film stops, or nobody looks: the next picture is not late. */
void dt_film_rest(DtFilm *f);
/* A line, if there is something to say. */
void dt_film_tell(DtReport *report, const DtFilm *f, const char *name);
/* For --self-test, DT_FILM_LOOK_MS after dt_film_begin. Any of a few looks without a missed picture is good: the machine has other things to
 * do as well. True: it has begun again and wants another look. */
#define DT_FILM_LOOK_MS 2500u
#define DT_FILM_LOOKS 4u
bool dt_film_again(DtFilm *f, uint32_t look);
bool dt_film_whole(const DtFilm *f);          /* it moved all the time, and none was missed */

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_FILM_H */
