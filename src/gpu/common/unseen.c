/*
 * See unseen.h.
 * SPDX-License-Identifier: MIT
 */
#include "unseen.h"

#include "lunivect/core/time.h"

#include <string.h>

enum { LNV_GPU_UNSEEN_LEVEL_FIRST = 2, LNV_GPU_UNSEEN_LEVEL_MOST = 3, LNV_GPU_UNSEEN_WINDOW = 60, LNV_GPU_UNSEEN_LOOK = 32 };
#define LNV_GPU_UNSEEN_PAUSE_FIRST (2 * LNV_NS_PER_SEC)
#define LNV_GPU_UNSEEN_PAUSE_MOST (256 * LNV_NS_PER_SEC)   /* each trial is a jerk in what moves: hardly ever, where it does not help */

static void lnv_gpu_unseen_level_(LnvGpuUnseen_ *u, uint32_t level)
{
    u->level = level;
    u->round++;                 /* those that have begun before say nothing about it */
    if (u->round == 0u) u->round = 1u;
    u->frames = u->missed = u->bad = 0u;
}

static void lnv_gpu_unseen_start_over_(LnvGpuUnseen_ *u)
{
    u->base = LNV_GPU_UNSEEN_LEVEL_FIRST;
    u->base_missed = 0u;
    u->lower_ns = u->raise_ns = 0;
    u->lower_pause_ns = u->raise_pause_ns = LNV_GPU_UNSEEN_PAUSE_FIRST;
    lnv_gpu_unseen_level_(u, u->base);
}

void lnv_gpu_unseen_reset_(LnvGpuUnseen_ *u, uint64_t presents)
{
    memset(u, 0, sizeof(*u));
    u->presents = u->seen = presents;
    lnv_gpu_unseen_start_over_(u);
}

void lnv_gpu_unseen_report_(LnvGpuUnseen_ *u, bool on)
{
    u->report = on;
    u->told_count = 0u;
}

bool lnv_gpu_unseen_wants_refresh_(LnvGpuUnseen_ *u)
{
    if (u->presents < u->refresh_at) return false;
    u->refresh_at = u->presents + (u->refresh_ns == 0 ? 1u : (uint32_t)LNV_GPU_UNSEEN_LOOK);
    return true;
}

void lnv_gpu_unseen_refresh_(LnvGpuUnseen_ *u, int64_t refresh_ns)
{
    const int64_t change = refresh_ns > u->refresh_ns ? refresh_ns - u->refresh_ns : u->refresh_ns - refresh_ns;
    if (refresh_ns <= 0 || refresh_ns > LNV_NS_PER_SEC) refresh_ns = 0;
    if (u->refresh_ns != 0 && refresh_ns != 0 && change > u->refresh_ns / 10) lnv_gpu_unseen_start_over_(u);   /* another display, as far as that goes */
    u->refresh_ns = refresh_ns;
}

int64_t lnv_gpu_unseen_wait_(LnvGpuUnseen_ *u, int64_t now_ns)
{
    uint64_t last;
    int64_t at_ns = u->seen_ns;
    uint32_t i;
    if (u->asked_ns == 0) u->asked_ns = now_ns;
    if (u->room) return 0;
    u->room = true;
    u->begun_ns = now_ns;
    if (u->refresh_ns == 0 || u->presents - u->seen <= u->level || u->presents - u->seen > LNV_GPU_UNSEEN_SILENT_) return 0;
    /* `last` has to be seen first. When will that be? Each comes a refresh after the one before it. After a rest there is none before it; but
     * if `level` of them are enough, one takes longer than so many refreshes. */
    last = u->presents - u->level;
    for (i = 0u; i < u->count && u->at[i].present <= last; ++i) {
        const int64_t soonest = u->at[i].begun_ns + (int64_t)u->level * u->refresh_ns;
        at_ns = at_ns + u->refresh_ns > soonest ? at_ns + u->refresh_ns : soonest;
    }
    if (i == 0u || at_ns <= now_ns || at_ns - now_ns > (int64_t)LNV_GPU_UNSEEN_SILENT_ * u->refresh_ns) return 0;
    u->room = false;
    return at_ns - now_ns;
}

LnvResult lnv_gpu_unseen_sleep_(LnvGpuUnseen_ *u, int64_t timeout_ns)
{
    int64_t left;
    while ((left = lnv_gpu_unseen_wait_(u, lnv_time_now_ns())) > 0) {
        if (timeout_ns >= 0 && left > timeout_ns) {
            if (timeout_ns > 0) lnv_sleep_ns(timeout_ns);
            return LNV_ERR_TIMEOUT;
        }
        lnv_sleep_ns(left);
        if (timeout_ns >= 0) timeout_ns -= left;
    }
    return LNV_OK;
}

void lnv_gpu_unseen_given_(LnvGpuUnseen_ *u, bool named, uint64_t id, int64_t now_ns)
{
    LnvGpuUnseenFrame_ *f;
    const int64_t asked_ns = u->asked_ns != 0 ? u->asked_ns : now_ns, begun_ns = u->room ? u->begun_ns : now_ns, before_ns = u->given_ns;
    u->presents++;
    u->asked_ns = 0;
    u->given_ns = now_ns;
    u->room = false;
    if (!named) return;
    if (u->count == LNV_GPU_UNSEEN_MAX_) memmove(u->at, u->at + 1, --u->count * sizeof(u->at[0]));
    f = &u->at[u->count++];
    f->id = id;
    f->present = u->presents;
    f->begun_ns = begun_ns;
    /* A program that draws one now and then is not told by the display how fast to be: only one that wants the next at once is. */
    f->round = before_ns != 0 && asked_ns - before_ns <= u->refresh_ns / 2 ? u->round : 0u;
}

/* That was no good: again after a pause, and after a longer one the next time. */
static void lnv_gpu_unseen_later_(int64_t *when_ns, int64_t *pause_ns, int64_t now_ns)
{
    *when_ns = now_ns + *pause_ns;
    if (*pause_ns < LNV_GPU_UNSEEN_PAUSE_MOST) *pause_ns *= 2;
}

/* A frame was seen `gap_ns` after the one before it. */
static void lnv_gpu_unseen_judge_(LnvGpuUnseen_ *u, int64_t gap_ns, int64_t at_ns)
{
    const int64_t refreshes = (gap_ns + u->refresh_ns / 2) / u->refresh_ns;
    const uint32_t alike = 1u + u->base_missed / 4u;            /* so much more or less says nothing: they do not come evenly */
    if (refreshes > 1) u->missed++;                             /* once, however long: the program may just have had something else to do */
    u->frames++;
    if (u->level < u->base) {                                   /* one fewer is tried */
        if (u->missed > u->base_missed + 1u + alike) {
            lnv_gpu_unseen_later_(&u->lower_ns, &u->lower_pause_ns, at_ns);
            lnv_gpu_unseen_level_(u, u->base);
        } else if (u->frames >= LNV_GPU_UNSEEN_WINDOW) {
            u->base = u->level;
            u->base_missed = u->missed;
            u->frames = u->missed = 0u;
        }
        return;
    }
    if (u->frames < LNV_GPU_UNSEEN_WINDOW) return;
    if (u->level > u->base) {                                   /* one more was */
        if (u->missed + alike < u->base_missed) {
            u->base = u->level;
            u->base_missed = u->missed;
            u->frames = u->missed = 0u;
            lnv_gpu_unseen_later_(&u->lower_ns, &u->lower_pause_ns, at_ns);
        } else {
            lnv_gpu_unseen_later_(&u->raise_ns, &u->raise_pause_ns, at_ns);
            lnv_gpu_unseen_level_(u, u->base);
        }
        return;
    }
    u->base_missed = u->missed;
    u->bad = u->missed >= 2u ? u->bad + 1u : 0u;                /* one picture that takes long, or a new page, is no reason yet */
    if (u->level > 1u && at_ns >= u->lower_ns) {
        lnv_gpu_unseen_level_(u, u->level - 1u);
    } else if (u->bad >= 2u && u->level < LNV_GPU_UNSEEN_LEVEL_MOST && at_ns >= u->raise_ns) {
        lnv_gpu_unseen_level_(u, u->level + 1u);
    } else {
        u->frames = u->missed = 0u;
    }
}

void lnv_gpu_unseen_told_(LnvGpuUnseen_ *u, uint64_t id, int64_t at_ns, uint32_t flags)
{
    LnvGpuUnseenFrame_ f;
    uint32_t i;
    for (i = 0u; i < u->count && u->at[i].id != id; ++i) {}
    if (i == u->count) return;
    f = u->at[i];
    u->count -= i + 1u;
    memmove(u->at, u->at + i + 1u, u->count * sizeof(u->at[0]));
    if (at_ns < 0) at_ns = -1;
    if (at_ns > 0 && u->seen_ns > 0 && at_ns > u->seen_ns && f.present == u->seen + 1u && u->refresh_ns != 0 && f.round == u->round) {
        lnv_gpu_unseen_judge_(u, at_ns - u->seen_ns, at_ns);
    }
    u->seen = f.present;
    u->seen_ns = at_ns > 0 ? at_ns : 0;
    if (u->report) {
        LnvGpuPresentFeedback *fb;
        if (u->told_count == LNV_GPU_UNSEEN_MAX_) memmove(u->told, u->told + 1, --u->told_count * sizeof(u->told[0]));
        fb = &u->told[u->told_count++];
        memset(fb, 0, sizeof(*fb));
        fb->present = f.present;
        fb->display_ns = at_ns;
        fb->flags = flags;
    }
}

uint32_t lnv_gpu_unseen_take_(LnvGpuUnseen_ *u, LnvGpuPresentFeedback *out, uint32_t capacity)
{
    const uint32_t n = u->told_count < capacity ? u->told_count : capacity;
    memcpy(out, u->told, n * sizeof(out[0]));
    u->told_count -= n;
    memmove(u->told, u->told + n, u->told_count * sizeof(u->told[0]));
    return n;
}
