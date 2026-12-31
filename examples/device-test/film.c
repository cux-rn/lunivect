/*
 * How the pictures of a film come to the display (T7-IOS-01).
 * SPDX-License-Identifier: MIT
 */
#include "film.h"

#include <string.h>

void dt_film_begin(DtFilm *f, uint32_t pictures, uint32_t fps)
{
    memset(f, 0, sizeof(*f));
    f->pictures = pictures;
    f->fps = fps;
}

void dt_film_drawn(DtFilm *f, uint64_t frame, int64_t at_ns)
{
    const uint32_t i = (uint32_t)(frame % DT_FILM_FRAMES);
    if (f->fps == 0u || f->pictures == 0u || at_ns < 0) return;
    f->on_way[i].frame = frame;
    f->on_way[i].picture = (uint32_t)((at_ns / 1000 * (int64_t)f->fps + 500000) / 1000000) % f->pictures;      /* times are rounded in the file */
    f->on_way[i].drawn = true;
}

void dt_film_shown(DtFilm *f, uint64_t frame, int64_t shown_ns)
{
    const uint32_t i = (uint32_t)(frame % DT_FILM_FRAMES);
    uint32_t further;
    if (!f->on_way[i].drawn || f->on_way[i].frame != frame) return;
    f->on_way[i].drawn = false;
    further = (f->on_way[i].picture + f->pictures - f->last) % f->pictures;
    if (f->moves && further == 0u) return;                          /* the display is faster than the film */
    if (f->moves && shown_ns > f->last_ns) {
        const int64_t gap = shown_ns - f->last_ns;
        f->steps += 1u;
        f->missed += further - 1u;
        f->all_ns += gap;
        if (gap > f->longest_ns) f->longest_ns = gap;
    }
    f->last = f->on_way[i].picture;
    f->last_ns = shown_ns;
    f->moves = true;
}

void dt_film_rest(DtFilm *f)
{
    memset(f->on_way, 0, sizeof(f->on_way));
    f->moves = false;
}

void dt_film_tell(DtReport *report, const DtFilm *f, const char *name)
{
    if (f->steps == 0u) return;
    dt_report_line(report, "%s：每秒 %.1f 张，最长隔 %.1f 毫秒，漏了 %u 张（看了 %u 张，录的是每秒 %u 张）", name, (double)f->steps * 1e9 / (double)f->all_ns,
                   (double)f->longest_ns / 1e6, f->missed, f->steps + 1u, f->fps);
}

bool dt_film_whole(const DtFilm *f)
{
    /* At least half of what there is to see: one that stands still misses nothing either. */
    return f->missed == 0u && f->steps >= f->fps * DT_FILM_LOOK_MS / 2000u;
}

bool dt_film_again(DtFilm *f, uint32_t look)
{
    if (dt_film_whole(f) || look + 1u >= DT_FILM_LOOKS) return false;
    dt_film_begin(f, f->pictures, f->fps);
    return true;
}
