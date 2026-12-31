/*
 * Lunivect Audio - the sound of a phone belongs to the system: it takes it away for a call, for an alarm and in the background, and gives
 * it back (RFC-0025 section 8.5.2). Only engines that `sleeps` have any of this: iOS, Android, and tests.
 * SPDX-License-Identifier: MIT
 *
 * The system tells it to whatever thread it likes. That one only changes a word (LnvAudioEngine.session); what is to be done about it the
 * owner of the output finds out in lnv_audio_output_poll, also when it all has come and gone in between. Hence the counts in the word.
 */
#include "audio_internal.h"

#include "lunivect/core/time.h"

#include <string.h>

#define AS_ONES_ 31u
#define AS_QUIET_NS_ (3 * LNV_NS_PER_SEC)      /* so long nothing plays: the device stops, and with it what it costs */
#define AS_AGAIN_NS_ LNV_NS_PER_SEC            /* not more often is it started by itself */

static void as_change_(LnvAtomicU32 *word, uint32_t set, uint32_t clear, uint32_t count)
{
    uint32_t was = lnv_atomic_load_u32(word, LNV_ORDER_RELAXED), now;
    do {
        now = (was & ~clear) | set;
        now = (now & ~(AS_ONES_ << count)) | ((((now >> count) + 1u) & AS_ONES_) << count);
    } while (!lnv_atomic_cas_u32(word, &was, now, LNV_ORDER_ACQ_REL));
}

static bool as_differs_(uint32_t a, uint32_t b, uint32_t count) { return (((a ^ b) >> count) & AS_ONES_) != 0u; }

void lnv_audio_session_taken_(LnvAtomicU32 *word, bool for_good)
{
    as_change_(word, LNV_AUDIO_SESSION_TAKEN_ | (for_good ? LNV_AUDIO_SESSION_FOR_GOOD_ : 0u),
               LNV_AUDIO_SESSION_GO_ON_ | LNV_AUDIO_SESSION_FOR_GOOD_, LNV_AUDIO_SESSION_TAKINGS_);
}

void lnv_audio_session_given_(LnvAtomicU32 *word, bool go_on)
{
    as_change_(word, go_on ? LNV_AUDIO_SESSION_GO_ON_ : 0u, LNV_AUDIO_SESSION_TAKEN_ | (go_on ? 0u : LNV_AUDIO_SESSION_GO_ON_), LNV_AUDIO_SESSION_GIVINGS_);
}

void lnv_audio_session_away_(LnvAtomicU32 *word, bool away)
{
    as_change_(word, away ? LNV_AUDIO_SESSION_AWAY_ : 0u, away ? 0u : LNV_AUDIO_SESSION_AWAY_, LNV_AUDIO_SESSION_STOPS_);
}

void lnv_audio_session_stopped_(LnvAtomicU32 *word) { as_change_(word, 0u, 0u, LNV_AUDIO_SESSION_STOPS_); }
void lnv_audio_session_unplugged_(LnvAtomicU32 *word) { as_change_(word, 0u, 0u, LNV_AUDIO_SESSION_UNPLUGS_); }
void lnv_audio_session_broken_(LnvAtomicU32 *word) { as_change_(word, 0u, 0u, LNV_AUDIO_SESSION_BREAKS_); }

/* ==== The owner of the output ================================================================ */

static int64_t as_now_(const LnvAudioOutput *o)
{
    return (o->engine->flags & LNV_AUDIO_ENGINE_OFFLINE) != 0u ? o->offline_host_ns : lnv_time_now_ns();
}

static LnvAudioStreamRt_ *as_stream_(const LnvAudioOutput *o, uint32_t i)
{
    return o->streams[i].occupied ? (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&o->streams[i].rt_ptr, LNV_ORDER_RELAXED) : NULL;
}

static bool as_plays_(const LnvAudioStreamRt_ *rt)
{
    const uint32_t state = lnv_atomic_load_u32(&rt->snap_state, LNV_ORDER_RELAXED);
    return state == LNV_AUDIO_STREAM_PLAYING || state == LNV_AUDIO_STREAM_DRAINING;
}

static bool as_any_plays_(const LnvAudioOutput *o)
{
    uint32_t i;
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; ++i) {
        const LnvAudioStreamRt_ *rt = as_stream_(o, i);
        if (rt != NULL && as_plays_(rt)) return true;
    }
    return false;
}

/* From here on there is no RT thread: the owner knows exactly what plays. */
static void as_sleep_(LnvAudioOutput *o)
{
    int64_t heard;
    if (o->asleep) return;
    o->engine->backend->output_stop(o);
    lnv_audio_sync_clock_map_(o);
    /* The last that was rendered is the last that is heard: the position stands still there. */
    heard = (int64_t)lnv_atomic_load_u64(&o->clock_snap_host_ns, LNV_ORDER_RELAXED) + o->last_device_latency_ns;
    o->asleep_ns = as_now_(o);
    if (o->clock_map_seeded && heard < o->asleep_ns) o->asleep_ns = heard;
    o->asleep = true;
    lnv_audio_do_commands_(o);
}

static bool as_wake_(LnvAudioOutput *o)
{
    LnvResult r;
    if (!o->asleep) return true;
    if ((lnv_atomic_load_u32(&o->engine->session, LNV_ORDER_ACQUIRE) & LNV_AUDIO_SESSION_AWAY_) != 0u) return false;
    r = o->broken ? lnv_audio_open_again_(o) : o->engine->backend->output_start(o);
    o->failed_ns = r == LNV_OK ? 0 : as_now_(o);
    if (r != LNV_OK) return false;
    if (!o->broken) lnv_audio_clock_again_(o);
    /* It is ours, whatever was said before: the system does not always say that somebody else is done. */
    (void)lnv_atomic_fetch_and_u32(&o->engine->session, ~LNV_AUDIO_SESSION_TAKEN_, LNV_ORDER_ACQ_REL);
    o->session_seen &= ~LNV_AUDIO_SESSION_TAKEN_;
    o->asleep = o->broken = false;
    o->quiet_since_ns = 0;
    return true;
}

/* A stream that waits for another is paused already, and begins when that one has played on and ended: it is left alone. */
static void as_pause_all_(LnvAudioOutput *o, bool goes_on)
{
    uint32_t i;
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; ++i) {
        LnvAudioStreamRt_ *rt = as_stream_(o, i);
        LnvAudioStream s;
        if (rt == NULL || !as_plays_(rt)) continue;
        s.id = rt->handle_id;
        (void)lnv_audio_stream_pause(o, s);
        rt->owner_goes_on = goes_on;
    }
}

/* True: something plays again. */
static bool as_go_on_(LnvAudioOutput *o, bool all)
{
    bool some = false;
    uint32_t i;
    for (i = 0u; i < LNV_AUDIO_MAX_STREAMS; ++i) {
        LnvAudioStreamRt_ *rt = as_stream_(o, i);
        LnvAudioStream s;
        if (rt == NULL || !rt->owner_goes_on) continue;
        rt->owner_goes_on = false;
        s.id = rt->handle_id;
        if (all && lnv_audio_stream_play(o, s) == LNV_OK) some = true;
    }
    return some;
}

/* It may fail: a call has the sound, or this is the background. The stream plays all the same, only it does not come forward, and the
 * device starts as soon as it can. */
void lnv_audio_session_play_(LnvAudioOutput *o)
{
    o->quiet_since_ns = 0;
    (void)as_wake_(o);
}

static bool as_tell_(LnvAudioOutput *o, LnvAudioEventKind kind, uint64_t value)
{
    LnvAudioEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = kind;
    ev.value = value;
    return lnv_audio_dispatch_event_(o, &ev);
}

bool lnv_audio_session_follow_(LnvAudioOutput *o)
{
    const uint32_t now = lnv_atomic_load_u32(&o->engine->session, LNV_ORDER_ACQUIRE), was = o->session_seen;
    if (now != was) {
        const bool taken = as_differs_(now, was, LNV_AUDIO_SESSION_TAKINGS_), given = as_differs_(now, was, LNV_AUDIO_SESSION_GIVINGS_);
        const bool unplugged = as_differs_(now, was, LNV_AUDIO_SESSION_UNPLUGS_) && o->desc.disconnect_policy == LNV_AUDIO_ON_DISCONNECT_PAUSE;
        o->session_seen = now;
        if (as_differs_(now, was, LNV_AUDIO_SESSION_BREAKS_)) o->broken = true;
        if (taken || unplugged || o->broken || as_differs_(now, was, LNV_AUDIO_SESSION_STOPS_)) as_sleep_(o);
        if (taken) {
            const bool for_good = (now & LNV_AUDIO_SESSION_FOR_GOOD_) != 0u;
            if (for_good) (void)as_go_on_(o, false);           /* also what was to go on after a call */
            as_pause_all_(o, !for_good);
        }
        if (unplugged) {                           /* out of the loudspeaker, in a train: nobody wants that */
            (void)as_go_on_(o, false);
            as_pause_all_(o, false);
        }
        if ((taken || unplugged) && !as_tell_(o, LNV_AUDIO_EVENT_DEVICE_DISCONNECTED, 0u)) return false;
        if (given && (now & LNV_AUDIO_SESSION_TAKEN_) == 0u) {
            const bool all = (now & LNV_AUDIO_SESSION_GO_ON_) != 0u || o->desc.disconnect_policy == LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT;
            const uint64_t value = as_go_on_(o, all) ? LNV_AUDIO_SWITCHED_GOES_ON : LNV_AUDIO_SWITCHED_ONLY;
            if (!as_tell_(o, LNV_AUDIO_EVENT_DEVICE_SWITCHED, value)) return false;
        }
        o->failed_ns = 0;                          /* something has changed: worth a try */
    }
    if (o->asleep) {
        /* Something plays that is not heard: back in front, say. With nothing to play the sound stays with whoever has it. */
        const bool may = (now & (LNV_AUDIO_SESSION_TAKEN_ | LNV_AUDIO_SESSION_AWAY_)) == 0u;
        if (may && as_any_plays_(o) && (o->failed_ns == 0 || as_now_(o) - o->failed_ns >= AS_AGAIN_NS_)) (void)as_wake_(o);
    } else if (as_any_plays_(o)) {
        o->quiet_since_ns = 0;
    } else if (o->quiet_since_ns == 0) {
        o->quiet_since_ns = as_now_(o);
    } else if (as_now_(o) - o->quiet_since_ns >= AS_QUIET_NS_) {
        as_sleep_(o);
    }
    return true;
}
