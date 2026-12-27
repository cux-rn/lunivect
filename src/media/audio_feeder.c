/*
 * Lunivect Media - LnvMediaAudioFeeder bridge (compiled ONLY when LNV_ENABLE_AUDIO=ON, RFC-0013 §3.6 & §4).
 * SPDX-License-Identifier: MIT
 *
 * Key concurrency invariants:
 * - Dedicated lightweight feeder thread (unless LNV_MEDIA_FEEDER_MANUAL);
 * - Timed waits of 2 ms to 20 ms when there is nothing to do — [audio-thread] NEVER signals;
 * - Zero decoder IO on [owner-thread] during feeder_seek (ONLY LNV_MEDIA_SEEK_EXACT);
 * - The mutex covers the track queue AND every call that changes the stream (write_pcm, mark_eos,
 *   seek_reset), so samples or an end mark from before a seek can never follow it. It is never held
 *   while a decoder runs; the longest hold is one non-blocking copy into the ring;
 * - Exact gapless handoff boundary recorded at switch time and returned via `take_finished`.
 */
#include "media_internal.h"

#if defined(LNV_HAS_AUDIO)

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#    define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#  endif
#endif

#define LNV_FEEDER_MAX_FINISHED 16u
/* Behind the finished tracks: the active one and the next one. A seek back into an earlier track adds none. */
#define LNV_FEEDER_MAX_TRACKS   (LNV_FEEDER_MAX_FINISHED + 2u)
#define LNV_FEEDER_MAX_WAIT_MS  20u
#define LNV_FEEDER_NO_SEEK      UINT64_MAX

typedef struct FeederTrack_ {
    LnvMediaAudioDecoder *decoder;
    uint64_t              seek_to;        /* position to go to before decoding on, or LNV_FEEDER_NO_SEEK */
    uint64_t              boundary_frame; /* end of this track in the stream; valid once it is finished */
    int64_t               boundary_ns;
} FeederTrack_;

struct LnvMediaAudioFeeder {
    LnvContext           *ctx;
    const LnvAllocator   *alloc;
    LnvAudioOutput       *output;
    LnvAudioStream        stream;
    LnvAudioSpec          spec;
    uint32_t              bytes_per_frame;
    uint32_t              chunk_frames;
    bool                  manual;
    uint64_t              owner_thread_id;

    /* Synchronization (only [owner-thread] and [feeder-thread]; NEVER [audio-thread]!). */
    LnvMutex              mutex;
    LnvCondVar            cond;
    LnvThread            *thread;
#if defined(_WIN32)
    /* High-res timer avoids SleepConditionVariableSRW ~15.6 ms oversleep without timeBeginPeriod(1) (KI-1112). */
    HANDLE                wait_timer;
    HANDLE                wake_event;
#endif
    LnvAtomicU32          stop_flag;

    /* All tracks in playing order (protected by mutex): [0, active) are finished and wait for take_finished,
     * [active] is being decoded, the rest follows. A finished track may still be audible: what was decoded
     * last sits in the ring. */
    FeederTrack_          tracks[LNV_FEEDER_MAX_TRACKS];
    uint32_t              track_count;
    uint32_t              active;
    uint32_t              heard;          /* the track that was heard at the owner's last call; <= active */
    uint64_t              seek_seq;       /* tells the feeder thread that a seek came while it was decoding */
    uint64_t              content_frame;  /* stream content time, in frames, of the next frame written */

    /* Decoded frames not yet written: the counts are protected by mutex, the buffer belongs to the feeder
     * thread (or the manual pump) while pcm_avail_frames is 0. */
    uint8_t              *pcm_buf;
    size_t                pcm_buf_bytes;
    uint32_t              pcm_head_frames;
    uint32_t              pcm_avail_frames;

    uint32_t              ring_cap_seen;  /* feeder thread */
    bool                  fresh;          /* nothing written since the last seek (protected by mutex) */
    bool                  flushing;       /* waiting for the sound from before it to go (feeder thread) */
    int64_t               flush_since_ns; /* for lnv_media_wait_for_flush_ (protected by mutex) */
    uint32_t              end_margin_frames;

    /* Written under mutex; stats briefly locks mutex to update heard progress before reading these. */
    LnvAtomicU64          total_frames_pushed;
    LnvAtomicU64          current_track_frame;
    LnvAtomicU32          queued_next_count;
    LnvAtomicU32          finished_count;
    LnvAtomicU32          seek_pending;
    LnvAtomicU32          reached_eof;    /* EOS is marked in the stream */
    LnvAtomicU32          last_decode_error;
};

static bool feeder_check_owner_(const LnvMediaAudioFeeder *f)
{
    if (lnv_thread_current_id() != f->owner_thread_id) {
        LNV_ASSERT(false); /* LnvMediaAudioFeeder called from wrong thread */
        return false;
    }
    return true;
}

static void feeder_attach_dec_(LnvMediaAudioDecoder *d)
{
    lnv_atomic_store_u32(&d->attached_to_feeder, 1u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&d->source->attached_to_feeder, 1u, LNV_ORDER_RELEASE);
}

static void feeder_detach_dec_(LnvMediaAudioDecoder *d)
{
    if (d == NULL) return;
    lnv_atomic_store_u32(&d->attached_to_feeder, 0u, LNV_ORDER_RELEASE);
    if (d->source != NULL) {
        lnv_atomic_store_u32(&d->source->attached_to_feeder, 0u, LNV_ORDER_RELEASE);
    }
}

static void feeder_publish_queue_locked_(LnvMediaAudioFeeder *f)
{
    lnv_atomic_store_u32(&f->finished_count, f->active, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&f->queued_next_count, (f->track_count - f->active > 1u) ? 1u : 0u, LNV_ORDER_RELEASE);
}

static uint32_t feeder_buffered_frames_(LnvMediaAudioFeeder *f)
{
    uint32_t writable = lnv_audio_stream_writable_frames(f->output, f->stream);
    if (writable > f->ring_cap_seen) f->ring_cap_seen = writable;
    return f->ring_cap_seen - writable;
}

/* After EOS the stream takes no more frames, so it is marked as late as possible: until then a next track can
 * still be queued. The margin keeps the ring from running dry before the mark. */
static uint32_t feeder_end_margin_(const LnvMediaAudioFeeder *f)
{
    uint32_t half = f->ring_cap_seen / 2u;
    return f->end_margin_frames < half ? f->end_margin_frames : half;
}

static void feeder_mark_eos_locked_(LnvMediaAudioFeeder *f)
{
    (void)lnv_audio_stream_mark_eos(f->output, f->stream);
    lnv_atomic_store_u32(&f->reached_eof, 1u, LNV_ORDER_RELEASE);
}

/* Decode until there are frames to write, going to a requested position and on to the next track as needed.
 * Leaves pcm_avail_frames at 0 if there is nothing to write now. Returns a decode error once. */
static LnvResult feeder_fill_(LnvMediaAudioFeeder *f)
{
    LnvResult result = LNV_OK;

    lnv_mutex_lock(&f->mutex);
    while (f->pcm_avail_frames == 0u
           && lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) == 0u
           && lnv_atomic_load_u32(&f->reached_eof, LNV_ORDER_RELAXED) == 0u) {
        LnvMediaAudioDecoder *dec = f->tracks[f->active].decoder;
        uint64_t seek_to = f->tracks[f->active].seek_to;
        uint64_t seq = f->seek_seq;
        uint64_t actual = 0u;
        uint32_t got = 0u;
        FeederTrack_ *track;
        LnvResult r;

        /* Not the public calls: they refuse while attached_to_feeder == 1, which gives the feeder exclusive access. */
        lnv_mutex_unlock(&f->mutex);
        if (seek_to != LNV_FEEDER_NO_SEEK) {
            r = lnv_media_audio_seek_(dec, seek_to, LNV_MEDIA_SEEK_EXACT, &actual);
        } else {
            r = lnv_media_audio_read_(dec, f->pcm_buf, f->chunk_frames, &got);
        }
        lnv_mutex_lock(&f->mutex);

        if (f->seek_seq != seq || lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) != 0u) {
            continue; /* the owner wants something else by now */
        }
        track = &f->tracks[f->active]; /* take_finished moves the array */

        if (r != LNV_OK) {
            /* RFC-0013 §3.6: record the error, stop pushing (do NOT switch to the next track), end the stream. */
            lnv_atomic_store_u32(&f->last_decode_error, (uint32_t)r, LNV_ORDER_RELEASE);
            lnv_atomic_store_u32(&f->seek_pending, 0u, LNV_ORDER_RELEASE);
            feeder_mark_eos_locked_(f);
            result = r;
        } else if (seek_to != LNV_FEEDER_NO_SEEK) {
            track->seek_to = LNV_FEEDER_NO_SEEK;
            lnv_atomic_store_u64(&f->current_track_frame, actual, LNV_ORDER_RELEASE);
            lnv_atomic_store_u32(&f->seek_pending, 0u, LNV_ORDER_RELEASE);
        } else if (got > 0u) {
            f->pcm_head_frames = 0u;
            f->pcm_avail_frames = got;
        } else if (f->active + 1u < f->track_count && f->active < LNV_FEEDER_MAX_FINISHED) {
            /* Gapless handoff: the next track goes on in the same stream, without EOS in between. */
            track->boundary_frame = lnv_atomic_load_u64(&f->total_frames_pushed, LNV_ORDER_RELAXED);
            track->boundary_ns = lnv_media_frames_to_ns_(f->content_frame, f->spec.sample_rate);
            f->active++;
            lnv_atomic_store_u64(&f->current_track_frame, 0u, LNV_ORDER_RELEASE);
            feeder_publish_queue_locked_(f);
        } else if (feeder_buffered_frames_(f) <= feeder_end_margin_(f)) {
            feeder_mark_eos_locked_(f);
        } else {
            break; /* there is still time to queue a next track */
        }
    }
    lnv_mutex_unlock(&f->mutex);
    return result;
}

/* Push up to `limit_frames` from feeder's decoder into LnvAudioStream.
 * Returns number of frames written in `*out_pushed`; sets `*out_ring_full` if ring had no room. */
static LnvResult feeder_step_once_(LnvMediaAudioFeeder *f, uint32_t limit_frames,
                                   uint32_t *out_pushed, bool *out_ring_full)
{
    uint32_t pushed_total = 0u;
    LnvResult r = LNV_OK;
    *out_ring_full = false;
    f->flushing = false;

    while (pushed_total < limit_frames) {
        uint32_t to_push;
        uint32_t written = 0u;

        r = feeder_fill_(f);
        if (r != LNV_OK) break;

        lnv_mutex_lock(&f->mutex);
        to_push = f->pcm_avail_frames;
        if (to_push > limit_frames - pushed_total) to_push = limit_frames - pushed_total;
        f->flushing = to_push > 0u && f->fresh && !f->manual &&
                      lnv_media_wait_for_flush_(&f->flush_since_ns,
                                                lnv_audio_stream_writable_frames(f->output, f->stream),
                                                f->ring_cap_seen);
        if (to_push > 0u && !f->flushing) {
            f->fresh = false;
            r = lnv_audio_stream_write_pcm(
                f->output, f->stream,
                f->pcm_buf + (size_t)f->pcm_head_frames * (size_t)f->bytes_per_frame,
                to_push, &written);
            f->pcm_head_frames += written;
            f->pcm_avail_frames -= written;
            f->content_frame += written;
            lnv_atomic_fetch_add_u64(&f->total_frames_pushed, (uint64_t)written, LNV_ORDER_RELEASE);
            lnv_atomic_fetch_add_u64(&f->current_track_frame, (uint64_t)written, LNV_ORDER_RELEASE);
        }
        lnv_mutex_unlock(&f->mutex);

        pushed_total += written;
        if (written == 0u) {
            *out_ring_full = (to_push > 0u && r == LNV_OK);
            break;
        }
    }

    *out_pushed = pushed_total;
    return r;
}

static void feeder_wake_locked_(LnvMediaAudioFeeder *f)
{
    lnv_cond_broadcast(&f->cond);
#if defined(_WIN32)
    if (f->wake_event != NULL) (void)SetEvent(f->wake_event);
#endif
}

/* How long the feeder thread may sleep after a step that pushed nothing. */
static uint64_t feeder_wait_ms_(LnvMediaAudioFeeder *f, bool ring_full)
{
    uint64_t rate = f->spec.sample_rate;
    uint64_t ms = LNV_FEEDER_MAX_WAIT_MS; /* idle after EOS */

    if (f->flushing) return LNV_MEDIA_FLUSH_POLL_MS;
    if (ring_full) {
        /* RFC-0013 §3.6: min(ring_ms / 4, chunk_ms / 2). */
        uint64_t quarter_ms = ((uint64_t)f->ring_cap_seen * 1000u) / rate / 4u;
        ms = ((uint64_t)f->chunk_frames * 1000u) / rate / 2u;
        if (f->ring_cap_seen > 0u && quarter_ms < ms) ms = quarter_ms;
    } else if (lnv_atomic_load_u32(&f->reached_eof, LNV_ORDER_ACQUIRE) == 0u) {
        /* End of the last track: come back when it is time to mark EOS. */
        uint32_t buffered = feeder_buffered_frames_(f);
        uint32_t margin = feeder_end_margin_(f);
        ms = buffered > margin ? ((uint64_t)(buffered - margin) * 1000u) / rate : 0u;
    }
    if (ms < 2u) ms = 2u;
    if (ms > LNV_FEEDER_MAX_WAIT_MS) ms = LNV_FEEDER_MAX_WAIT_MS;
    return ms;
}

/* Timed wait that the owner can end early; the audio thread NEVER signals. */
static void feeder_wait_(LnvMediaAudioFeeder *f, uint64_t wait_ms)
{
    int64_t wait_ns = (int64_t)(wait_ms * 1000000u);
    lnv_mutex_lock(&f->mutex);
    if (lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) == 0u
        && lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_RELAXED) == 0u) {
#if defined(_WIN32)
        if (f->wait_timer != NULL && f->wake_event != NULL) {
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)(wait_ns / 100);
            (void)ResetEvent(f->wake_event);
            if (SetWaitableTimer(f->wait_timer, &due, 0, NULL, NULL, FALSE)) {
                HANDLE hs[2] = { f->wait_timer, f->wake_event };
                lnv_mutex_unlock(&f->mutex);
                (void)WaitForMultipleObjects(2u, hs, FALSE, INFINITE);
                return;
            }
        }
#endif
        (void)lnv_cond_wait_timeout(&f->cond, &f->mutex, wait_ns);
    }
    lnv_mutex_unlock(&f->mutex);
}

static void feeder_thread_main_(void *arg)
{
    LnvMediaAudioFeeder *f = (LnvMediaAudioFeeder *)arg;
    /* Best-effort priority boost so oversubscribed CPU load does not starve the feeder thread (TD-030). */
    (void)lnv_thread_set_current_priority(LNV_THREAD_PRIORITY_HIGH);

    while (lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) == 0u) {
        uint32_t pushed = 0u;
        bool ring_full = false;
        (void)feeder_step_once_(f, f->chunk_frames, &pushed, &ring_full);
        if (ring_full || pushed == 0u) feeder_wait_(f, feeder_wait_ms_(f, ring_full));
    }
}

/* ==== Public Feeder API ====================================================================== */

LnvResult lnv_media_audio_feeder_create(LnvContext *ctx, LnvAudioOutput *output, LnvAudioStream stream,
                                        LnvMediaAudioDecoder *decoder, const LnvMediaAudioFeederDesc *desc,
                                        LnvMediaAudioFeeder **out_feeder)
{
    const LnvAllocator *al;
    LnvAudioPosition pos;
    LnvAudioChainInfo chain;
    LnvAudioSpec dec_spec;
    LnvMediaAudioFeeder *f;
    uint32_t chunk = 2048u;
    bool manual = false;
    LnvResult r;

    if (out_feeder != NULL) *out_feeder = NULL;
    if (ctx == NULL || output == NULL || decoder == NULL || out_feeder == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (desc != NULL) {
        if (desc->size != 0u && desc->size < sizeof(uint32_t)) return LNV_ERR_INVALID_ARGUMENT;
        if (desc->size == 0u || desc->size >= offsetof(LnvMediaAudioFeederDesc, flags) + sizeof(LnvMediaFeederFlags)) {
            manual = (desc->flags & LNV_MEDIA_FEEDER_MANUAL) != 0u;
        }
        if (desc->size == 0u || desc->size >= offsetof(LnvMediaAudioFeederDesc, decode_chunk_frames) + sizeof(uint32_t)) {
            if (desc->decode_chunk_frames > 0u) {
                chunk = desc->decode_chunk_frames > LNV_MEDIA_MAX_READ_FRAMES
                      ? LNV_MEDIA_MAX_READ_FRAMES : desc->decode_chunk_frames;
            }
        }
    }

    /* Validate owner thread + stream handle via Audio's public position query (zero private Audio coupling). */
    r = lnv_audio_stream_position(output, stream, &pos);
    if (r != LNV_OK) return r;
    r = lnv_audio_output_chain_info(output, &chain);
    if (r != LNV_OK) return r;

    if (lnv_atomic_load_u32(&decoder->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u) {
        return LNV_ERR_BUSY;
    }
    dec_spec = decoder->output_spec;

    al = lnv_context_allocator(ctx);
    f = (LnvMediaAudioFeeder *)lnv_alloc(al, sizeof(*f), LNV_ALIGNOF(LnvMediaAudioFeeder));
    if (f == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(f, 0, sizeof(*f));

    f->ctx = ctx;
    f->alloc = al;
    f->output = output;
    f->stream = stream;
    f->spec = dec_spec;
    f->bytes_per_frame = lnv_media_bytes_per_sample_(dec_spec.format) * dec_spec.channels;
    f->chunk_frames = chunk;
    f->manual = manual;
    f->owner_thread_id = lnv_thread_current_id();
    f->tracks[0].decoder = decoder;
    f->tracks[0].seek_to = LNV_FEEDER_NO_SEEK;
    f->track_count = 1u;
    {
        uint64_t cf = 0u;
        if (pos.content_ns > 0 && lnv_media_mul_div_u64_((uint64_t)pos.content_ns, dec_spec.sample_rate, 1000000000ULL, &cf)) {
            f->content_frame = cf;
        } else {
            f->content_frame = pos.content_ns > 0 ? UINT64_MAX : 0u;
        }
    }
    f->ring_cap_seen = lnv_audio_stream_writable_frames(output, stream); /* the thread does not run yet */
    /* The longest wait of the feeder thread, and two device periods because at double speed one period takes
     * the frames of two. */
    f->end_margin_frames = dec_spec.sample_rate / 1000u * LNV_FEEDER_MAX_WAIT_MS;
    if (chain.device_spec.sample_rate > 0u) {
        f->end_margin_frames += (uint32_t)((uint64_t)chain.period_frames * 2u * dec_spec.sample_rate
                                           / chain.device_spec.sample_rate);
    }
    lnv_atomic_store_u32(&f->last_decode_error, (uint32_t)LNV_OK, LNV_ORDER_RELEASE);

    f->pcm_buf_bytes = (size_t)chunk * (size_t)f->bytes_per_frame;
    f->pcm_buf = (uint8_t *)lnv_alloc(al, f->pcm_buf_bytes, 16u);
    if (f->pcm_buf == NULL) {
        lnv_free(al, f, sizeof(*f), LNV_ALIGNOF(LnvMediaAudioFeeder));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    if (lnv_mutex_init(&f->mutex) != LNV_OK) {
        lnv_free(al, f->pcm_buf, f->pcm_buf_bytes, 16u);
        lnv_free(al, f, sizeof(*f), LNV_ALIGNOF(LnvMediaAudioFeeder));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (lnv_cond_init(&f->cond) != LNV_OK) {
        lnv_mutex_destroy(&f->mutex);
        lnv_free(al, f->pcm_buf, f->pcm_buf_bytes, 16u);
        lnv_free(al, f, sizeof(*f), LNV_ALIGNOF(LnvMediaAudioFeeder));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    feeder_attach_dec_(decoder);

    if (!manual) {
#if defined(_WIN32)
        f->wait_timer = CreateWaitableTimerExW(
            NULL, NULL,
            CREATE_WAITABLE_TIMER_MANUAL_RESET | CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_MODIFY_STATE | SYNCHRONIZE);
        if (f->wait_timer != NULL) {
            f->wake_event = CreateEventW(NULL, TRUE, FALSE, NULL);
            if (f->wake_event == NULL) {
                (void)CloseHandle(f->wait_timer);
                f->wait_timer = NULL;
            }
        }
#endif
        r = lnv_thread_create(al, feeder_thread_main_, f, "lnv-media-feeder", &f->thread);
        if (r != LNV_OK) {
#if defined(_WIN32)
            if (f->wake_event != NULL) (void)CloseHandle(f->wake_event);
            if (f->wait_timer != NULL) (void)CloseHandle(f->wait_timer);
#endif
            feeder_detach_dec_(decoder);
            lnv_cond_destroy(&f->cond);
            lnv_mutex_destroy(&f->mutex);
            lnv_free(al, f->pcm_buf, f->pcm_buf_bytes, 16u);
            lnv_free(al, f, sizeof(*f), LNV_ALIGNOF(LnvMediaAudioFeeder));
            return r;
        }
    }

    *out_feeder = f;
    return LNV_OK;
}

void lnv_media_audio_feeder_destroy(LnvMediaAudioFeeder *feeder)
{
    const LnvAllocator *al;
    uint32_t i;
    uint32_t active;
    if (feeder == NULL) return;
    LNV_ASSERT(lnv_thread_current_id() == feeder->owner_thread_id);

    /* Signal stop, wake the thread, and cancel() what it may be reading, outside the mutex (46 B5). */
    lnv_atomic_store_u32(&feeder->stop_flag, 1u, LNV_ORDER_RELEASE);
    lnv_mutex_lock(&feeder->mutex);
    feeder_wake_locked_(feeder);
    active = feeder->active;
    lnv_mutex_unlock(&feeder->mutex);
    for (i = active; i < feeder->track_count; i++) {
        lnv_mr_cancel_(&feeder->tracks[i].decoder->source->reader);
    }

    if (feeder->thread != NULL) {
        lnv_thread_join(feeder->thread);
        feeder->thread = NULL;
    }

    /* Detach all borrowed decoders (caller owns destroying them). */
    for (i = 0u; i < feeder->track_count; i++) {
        feeder_detach_dec_(feeder->tracks[i].decoder);
    }

    lnv_cond_destroy(&feeder->cond);
    lnv_mutex_destroy(&feeder->mutex);
#if defined(_WIN32)
    if (feeder->wake_event != NULL) (void)CloseHandle(feeder->wake_event);
    if (feeder->wait_timer != NULL) (void)CloseHandle(feeder->wait_timer);
#endif
    al = feeder->alloc;
    if (feeder->pcm_buf != NULL) lnv_free(al, feeder->pcm_buf, feeder->pcm_buf_bytes, 16u);
    lnv_free(al, feeder, sizeof(*feeder), LNV_ALIGNOF(LnvMediaAudioFeeder));
}

/* Owner thread, with the mutex. A stopped stream reports position 0, so what was heard before is kept here. */
static void feeder_note_heard_locked_(LnvMediaAudioFeeder *f)
{
    LnvAudioPosition pos;
    if (lnv_audio_stream_position(f->output, f->stream, &pos) != LNV_OK || pos.state == LNV_AUDIO_STREAM_STOPPED) return;
    /* Both times are rounded down to whole nanoseconds. */
    while (f->heard < f->active && pos.content_ns + 1 >= f->tracks[f->heard].boundary_ns) f->heard++;
}

LnvResult lnv_media_audio_feeder_seek(LnvMediaAudioFeeder *feeder, uint64_t target_frame,
                                      LnvMediaSeekMode mode, int64_t *out_target_ns)
{
    int64_t target_ns;
    uint32_t heard;
    uint32_t i;
    LnvResult r = LNV_OK;

    if (feeder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;
    if (mode != LNV_MEDIA_SEEK_EXACT) {
        /* RFC-0013 §3.6: feeder supports ONLY LNV_MEDIA_SEEK_EXACT. */
        return LNV_ERR_UNSUPPORTED;
    }
    target_ns = lnv_media_frames_to_ns_(target_frame, feeder->spec.sample_rate);

    /* No decoder IO here: the feeder thread goes to the positions noted below. */
    lnv_mutex_lock(&feeder->mutex);
    /* The listener means the track that is audible, which may be finished already as far as decoding goes. */
    feeder_note_heard_locked_(feeder);
    heard = feeder->heard;
    for (i = heard; i <= feeder->active; i++) {
        if (!feeder->tracks[i].decoder->source->track.is_seekable) r = LNV_ERR_UNSUPPORTED;
    }
    if (r == LNV_OK) r = lnv_audio_stream_seek_reset(feeder->output, feeder->stream, target_ns);
    if (r == LNV_OK) {
        /* From here on the content time counts from the start of the audible track. */
        for (i = 0u; i < heard; i++) feeder->tracks[i].boundary_ns = 0;
        /* Tracks after it that were read ahead are played again, from their start. */
        for (i = heard; i <= feeder->active; i++) feeder->tracks[i].seek_to = 0u;
        feeder->tracks[heard].seek_to = target_frame;
        feeder->active = heard;
        feeder->content_frame = target_frame;
        feeder->pcm_avail_frames = 0u;
        feeder->fresh = true;
        feeder->flush_since_ns = 0;
        feeder->seek_seq++;
        lnv_atomic_store_u32(&feeder->seek_pending, 1u, LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&feeder->reached_eof, 0u, LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&feeder->last_decode_error, (uint32_t)LNV_OK, LNV_ORDER_RELEASE);
        feeder_publish_queue_locked_(feeder);
        feeder_wake_locked_(feeder);
    }
    lnv_mutex_unlock(&feeder->mutex);

    if (r == LNV_OK && out_target_ns != NULL) *out_target_ns = target_ns;
    return r;
}

LnvResult lnv_media_audio_feeder_queue_next(LnvMediaAudioFeeder *feeder, LnvMediaAudioDecoder *next_decoder)
{
    LnvAudioSpec ns;
    LnvResult r = LNV_OK;
    if (feeder == NULL || next_decoder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;

    if (lnv_atomic_load_u32(&next_decoder->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u) {
        return LNV_ERR_BUSY;
    }
    ns = next_decoder->output_spec;
    if (ns.format != feeder->spec.format || ns.sample_rate != feeder->spec.sample_rate
        || ns.channels != feeder->spec.channels || ns.valid_bits != feeder->spec.valid_bits) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    lnv_mutex_lock(&feeder->mutex);
    feeder_note_heard_locked_(feeder);
    if (lnv_atomic_load_u32(&feeder->reached_eof, LNV_ORDER_RELAXED) != 0u) {
        r = LNV_ERR_PRECONDITION; /* the stream takes no more frames */
    } else if (feeder->track_count - feeder->active > 1u || feeder->active >= LNV_FEEDER_MAX_FINISHED) {
        r = LNV_ERR_BUSY;
    } else {
        FeederTrack_ *track = &feeder->tracks[feeder->track_count++];
        memset(track, 0, sizeof(*track));
        track->decoder = next_decoder;
        track->seek_to = LNV_FEEDER_NO_SEEK;
        feeder_attach_dec_(next_decoder);
        feeder_publish_queue_locked_(feeder);
        feeder_wake_locked_(feeder);
    }
    lnv_mutex_unlock(&feeder->mutex);
    return r;
}

LnvResult lnv_media_audio_feeder_take_finished(LnvMediaAudioFeeder *feeder,
                                               LnvMediaAudioDecoder **out_decoder,
                                               uint64_t *out_boundary_frame,
                                               int64_t *out_boundary_ns)
{
    FeederTrack_ track;
    if (out_decoder != NULL) *out_decoder = NULL;
    if (out_boundary_frame != NULL) *out_boundary_frame = 0u;
    if (out_boundary_ns != NULL) *out_boundary_ns = 0;
    if (feeder == NULL || out_decoder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;

    lnv_mutex_lock(&feeder->mutex);
    feeder_note_heard_locked_(feeder);
    if (feeder->active == 0u) {
        lnv_mutex_unlock(&feeder->mutex);
        return LNV_ERR_NOT_FOUND;
    }
    track = feeder->tracks[0];
    feeder->track_count--;
    feeder->active--;
    if (feeder->heard > 0u) feeder->heard--;
    memmove(&feeder->tracks[0], &feeder->tracks[1], feeder->track_count * sizeof(feeder->tracks[0]));
    feeder_publish_queue_locked_(feeder);
    lnv_mutex_unlock(&feeder->mutex);

    feeder_detach_dec_(track.decoder);
    *out_decoder = track.decoder;
    if (out_boundary_frame != NULL) *out_boundary_frame = track.boundary_frame;
    if (out_boundary_ns != NULL) *out_boundary_ns = track.boundary_ns;
    return LNV_OK;
}

LnvResult lnv_media_audio_feeder_pump(LnvMediaAudioFeeder *feeder, uint32_t max_frames, uint32_t *out_pushed)
{
    bool ring_full = false;
    if (out_pushed != NULL) *out_pushed = 0u;
    if (feeder == NULL || out_pushed == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;
    if (!feeder->manual) return LNV_ERR_PRECONDITION;
    if (max_frames == 0u) return LNV_OK;

    lnv_mutex_lock(&feeder->mutex);
    feeder_note_heard_locked_(feeder);
    lnv_mutex_unlock(&feeder->mutex);
    return feeder_step_once_(feeder, max_frames, out_pushed, &ring_full);
}

LnvResult lnv_media_audio_feeder_stats(const LnvMediaAudioFeeder *feeder, LnvMediaAudioFeederStats *out_stats)
{
    if (feeder == NULL || out_stats == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;

    {
        LnvMediaAudioFeeder *f = (LnvMediaAudioFeeder *)(uintptr_t)feeder;
        lnv_mutex_lock(&f->mutex);
        feeder_note_heard_locked_(f);
        lnv_mutex_unlock(&f->mutex);
    }
    memset(out_stats, 0, sizeof(*out_stats));
    out_stats->total_frames_pushed = lnv_atomic_load_u64(&feeder->total_frames_pushed, LNV_ORDER_ACQUIRE);
    out_stats->current_track_frame = lnv_atomic_load_u64(&feeder->current_track_frame, LNV_ORDER_ACQUIRE);
    out_stats->queued_next_count   = lnv_atomic_load_u32(&feeder->queued_next_count, LNV_ORDER_ACQUIRE);
    out_stats->finished_count      = lnv_atomic_load_u32(&feeder->finished_count, LNV_ORDER_ACQUIRE);
    out_stats->seek_pending        = (lnv_atomic_load_u32(&feeder->seek_pending, LNV_ORDER_ACQUIRE) != 0u);
    out_stats->reached_eof         = (lnv_atomic_load_u32(&feeder->reached_eof, LNV_ORDER_ACQUIRE) != 0u);
    out_stats->last_decode_error   = (LnvResult)lnv_atomic_load_u32(&feeder->last_decode_error, LNV_ORDER_ACQUIRE);
    return LNV_OK;
}

#endif /* defined(LNV_HAS_AUDIO) */
