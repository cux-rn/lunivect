/*
 * Lunivect Media - LnvMediaAudioFeeder bridge (compiled ONLY when LNV_ENABLE_AUDIO=ON, RFC-0013 §3.6 & §4).
 * SPDX-License-Identifier: MIT
 *
 * Key concurrency invariants:
 * - Dedicated lightweight feeder thread (unless LNV_MEDIA_FEEDER_MANUAL);
 * - Timed wait clamp(buffered_ms / 2, 2 ms, 20 ms) when ring is full — [audio-thread] NEVER signals;
 * - Zero decoder IO on [owner-thread] during feeder_seek (ONLY LNV_MEDIA_SEEK_EXACT);
 * - PR #109 follow-up #1: feeder checks `seek_pending` with LNV_ORDER_ACQUIRE BEFORE EVERY
 *   `lnv_audio_stream_write_pcm`, immediately discarding any pre-seek buffered PCM;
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
#elif defined(__APPLE__)
#  include <pthread.h>
#  include <pthread/qos.h>
#elif defined(__linux__) || defined(__ANDROID__)
#  include <sys/resource.h>
#endif

#define LNV_FEEDER_MAX_FINISHED 16u

typedef struct FinishedEntry_ {
    LnvMediaAudioDecoder *decoder;
    uint64_t              boundary_frame;
    int64_t               boundary_ns;
} FinishedEntry_;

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
    uint32_t              ring_cap_seen;

    /* Lock-free fast-path atomics for async seek & pause handshake. */
    LnvAtomicU32          stop_flag;
    LnvAtomicU32          pause_push;
    LnvAtomicU32          in_write_pcm;
    LnvAtomicU32          seek_pending;
    uint64_t              pending_seek_frame; /* protected by mutex + release/acquire on seek_pending */

    /* Active, queued, and finished decoders (protected by mutex). */
    LnvMediaAudioDecoder *active;
    LnvMediaAudioDecoder *queued_next;
    FinishedEntry_        finished[LNV_FEEDER_MAX_FINISHED];
    uint32_t              finished_head;
    uint32_t              finished_count;

    /* Unwritten decoded PCM buffer (owned exclusively by feeder thread / manual pump). */
    uint8_t              *pcm_buf;
    size_t                pcm_buf_bytes;
    uint32_t              pcm_head_frames;
    uint32_t              pcm_avail_frames;

    /* Lock-free atomic stats for non-blocking lnv_media_audio_feeder_stats (RFC-0013 §3.7). */
    LnvAtomicU64          total_frames_pushed;
    LnvAtomicU64          current_track_frame;
    LnvAtomicU32          queued_next_count;
    LnvAtomicU32          finished_count_atomic;
    LnvAtomicU32          reached_eof;
    bool                  eos_marked;
    uint64_t              seek_seq;
    LnvAtomicU32          last_decode_error;
};

/* Guard lnv_audio_stream_mark_eos with the same in_write_pcm / pause_push / seek_pending handshake
 * as write_pcm so a stale EOF cannot kill a newly posted seek_reset (KI-132 / 12#7). */
static bool feeder_mark_eos_safe_(LnvMediaAudioFeeder *f)
{
    bool marked = false;
    lnv_atomic_store_u32(&f->in_write_pcm, 1u, LNV_ORDER_SEQ_CST);
    if (lnv_atomic_load_u32(&f->pause_push, LNV_ORDER_SEQ_CST) == 0u &&
        lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) == 0u) {
        (void)lnv_audio_stream_mark_eos(f->output, f->stream);
        marked = true;
    }
    lnv_atomic_store_u32(&f->in_write_pcm, 0u, LNV_ORDER_RELEASE);
    return marked;
}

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

/* Execute a pending async seek on the feeder thread (or manual pump). */
static void feeder_handle_pending_seek_(LnvMediaAudioFeeder *f)
{
    uint64_t target;
    uint64_t seq;
    LnvMediaAudioDecoder *dec;
    uint64_t actual = 0u;
    LnvResult sr;

    lnv_mutex_lock(&f->mutex);
    if (lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_mutex_unlock(&f->mutex);
        return;
    }
    target = f->pending_seek_frame;
    seq = f->seek_seq;
    dec = f->active;
    /* Discard ALL buffered unwritten pre-seek PCM immediately! */
    f->pcm_head_frames = 0u;
    f->pcm_avail_frames = 0u;
    lnv_atomic_store_u32(&f->reached_eof, 0u, LNV_ORDER_RELEASE);
    f->eos_marked = false;
    lnv_atomic_store_u32(&f->last_decode_error, (uint32_t)LNV_OK, LNV_ORDER_RELEASE);
    lnv_mutex_unlock(&f->mutex);

    if (dec != NULL && dec->vtbl != NULL && dec->vtbl->seek != NULL) {
        sr = dec->vtbl->seek(dec, target, LNV_MEDIA_SEEK_EXACT, &actual);
    } else {
        sr = LNV_ERR_UNSUPPORTED;
    }

    lnv_mutex_lock(&f->mutex);
    if (sr == LNV_OK) {
        lnv_atomic_store_u64(&f->current_track_frame, actual, LNV_ORDER_RELEASE);
    } else if (lnv_atomic_load_u32(&f->last_decode_error, LNV_ORDER_ACQUIRE) == (uint32_t)LNV_OK) {
        lnv_atomic_store_u32(&f->last_decode_error, (uint32_t)sr, LNV_ORDER_RELEASE);
        if (!f->eos_marked) {
            lnv_mutex_unlock(&f->mutex);
            if (feeder_mark_eos_safe_(f)) {
                lnv_mutex_lock(&f->mutex);
                f->eos_marked = true;
                lnv_atomic_store_u32(&f->reached_eof, 1u, LNV_ORDER_RELEASE);
            } else {
                lnv_mutex_lock(&f->mutex);
            }
        }
    }
    /* Clear seek_pending ONLY if owner didn't post a newer seek (monotonic seq defeats ABA, 12#20). */
    if (f->seek_seq == seq) {
        lnv_atomic_store_u32(&f->seek_pending, 0u, LNV_ORDER_RELEASE);
    }
    lnv_mutex_unlock(&f->mutex);
}

/* Push up to `limit_frames` from feeder's decoder into LnvAudioStream.
 * Returns number of frames written in `*out_pushed`; sets `*out_ring_full` if ring had no room. */
static LnvResult feeder_step_once_(LnvMediaAudioFeeder *f, uint32_t limit_frames,
                                   uint32_t *out_pushed, bool *out_ring_full)
{
    uint32_t pushed_total = 0u;
    *out_pushed = 0u;
    *out_ring_full = false;

    while (pushed_total < limit_frames) {
        if (!f->manual && lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) != 0u) {
            break;
        }
        /* Always check pause_push & seek_pending before decoding or writing! */
        if (lnv_atomic_load_u32(&f->pause_push, LNV_ORDER_ACQUIRE) != 0u) {
            break;
        }
        if (lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) != 0u) {
            feeder_handle_pending_seek_(f);
            continue;
        }

        /* 1. Refill local decode buffer if empty. */
        if (f->pcm_avail_frames == 0u) {
            LnvMediaAudioDecoder *dec;
            uint32_t got = 0u;
            LnvResult dr;

            lnv_mutex_lock(&f->mutex);
            if (lnv_atomic_load_u32(&f->reached_eof, LNV_ORDER_ACQUIRE) != 0u
                || lnv_atomic_load_u32(&f->last_decode_error, LNV_ORDER_ACQUIRE) != (uint32_t)LNV_OK) {
                lnv_mutex_unlock(&f->mutex);
                break;
            }
            dec = f->active;
            lnv_mutex_unlock(&f->mutex);

            if (dec == NULL) break;

            /* Call internal vtbl directly (feeder owns exclusive access while attached_to_feeder == 1). */
            dr = dec->vtbl->read_frames(dec, f->pcm_buf, f->chunk_frames, &got);

            /* Re-check seek_pending immediately after decode before touching buffered PCM! */
            if (lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) != 0u) {
                feeder_handle_pending_seek_(f);
                continue;
            }

            if (dr != LNV_OK) {
                /* RFC-0013 §3.6: record first error, stop pushing (do NOT switch to queued_next), mark_eos. */
                lnv_mutex_lock(&f->mutex);
                if (lnv_atomic_load_u32(&f->last_decode_error, LNV_ORDER_ACQUIRE) == (uint32_t)LNV_OK) {
                    lnv_atomic_store_u32(&f->last_decode_error, (uint32_t)dr, LNV_ORDER_RELEASE);
                }
                lnv_atomic_store_u32(&f->reached_eof, 1u, LNV_ORDER_RELEASE);
                if (!f->eos_marked) {
                    lnv_mutex_unlock(&f->mutex);
                    if (feeder_mark_eos_safe_(f)) {
                        lnv_mutex_lock(&f->mutex);
                        f->eos_marked = true;
                        lnv_mutex_unlock(&f->mutex);
                    }
                } else {
                    lnv_mutex_unlock(&f->mutex);
                }
                return dr;
            }

            if (got == 0u) {
                /* Clean EOF on active decoder: check gapless handoff to queued_next! */
                bool switched = false;
                lnv_mutex_lock(&f->mutex);
                if (f->queued_next != NULL && f->finished_count < LNV_FEEDER_MAX_FINISHED) {
                    uint32_t slot = (f->finished_head + f->finished_count) % LNV_FEEDER_MAX_FINISHED;
                    uint64_t bframe = lnv_atomic_load_u64(&f->total_frames_pushed, LNV_ORDER_ACQUIRE);
                    f->finished[slot].decoder = f->active;
                    f->finished[slot].boundary_frame = bframe;
                    f->finished[slot].boundary_ns = lnv_media_frames_to_ns_(bframe, f->spec.sample_rate);
                    f->finished_count++;
                    lnv_atomic_store_u32(&f->finished_count_atomic, f->finished_count, LNV_ORDER_RELEASE);
                    f->active = f->queued_next;
                    f->queued_next = NULL;
                    lnv_atomic_store_u32(&f->queued_next_count, 0u, LNV_ORDER_RELEASE);
                    lnv_atomic_store_u64(&f->current_track_frame, 0u, LNV_ORDER_RELEASE);
                    switched = true;
                } else {
                    if (!f->eos_marked) {
                        lnv_mutex_unlock(&f->mutex);
                        if (feeder_mark_eos_safe_(f)) {
                            lnv_mutex_lock(&f->mutex);
                            f->eos_marked = true;
                            lnv_atomic_store_u32(&f->reached_eof, 1u, LNV_ORDER_RELEASE);
                            lnv_mutex_unlock(&f->mutex);
                        }
                        break;
                    }
                    lnv_atomic_store_u32(&f->reached_eof, 1u, LNV_ORDER_RELEASE);
                }
                lnv_mutex_unlock(&f->mutex);
                if (switched) continue;
                break;
            }

            f->pcm_head_frames = 0u;
            f->pcm_avail_frames = got;
        }

        /* 2. Push buffered PCM into LnvAudioStream.
         * PR #109 follow-up #1: MUST check seek_pending with ACQUIRE (and pause_push) right before
         * EVERY lnv_audio_stream_write_pcm so pre-seek decoded samples can NEVER slip into the ring! */
        lnv_atomic_store_u32(&f->in_write_pcm, 1u, LNV_ORDER_SEQ_CST);
        if (lnv_atomic_load_u32(&f->pause_push, LNV_ORDER_SEQ_CST) != 0u
            || lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) != 0u) {
            lnv_atomic_store_u32(&f->in_write_pcm, 0u, LNV_ORDER_RELEASE);
            if (lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) != 0u) {
                feeder_handle_pending_seek_(f);
            }
            continue;
        }

        {
            uint32_t to_push = f->pcm_avail_frames;
            uint32_t rem_limit = limit_frames - pushed_total;
            uint32_t written = 0u;
            LnvResult wr;
            if (to_push > rem_limit) to_push = rem_limit;
            wr = lnv_audio_stream_write_pcm(
                f->output, f->stream,
                f->pcm_buf + (size_t)f->pcm_head_frames * (size_t)f->bytes_per_frame,
                to_push, &written);
            lnv_atomic_store_u32(&f->in_write_pcm, 0u, LNV_ORDER_RELEASE);

            if (wr != LNV_OK) {
                return wr;
            }
            if (written == 0u) {
                *out_ring_full = true;
                break;
            }
            {
                uint32_t rem_w = lnv_audio_stream_writable_frames(f->output, f->stream);
                if (rem_w > f->ring_cap_seen) f->ring_cap_seen = rem_w;
            }
            f->pcm_head_frames += written;
            f->pcm_avail_frames -= written;
            pushed_total += written;

            lnv_atomic_fetch_add_u64(&f->total_frames_pushed, (uint64_t)written, LNV_ORDER_RELEASE);
            lnv_atomic_fetch_add_u64(&f->current_track_frame, (uint64_t)written, LNV_ORDER_RELEASE);
        }
    }

    *out_pushed = pushed_total;
    return LNV_OK;
}

static void feeder_wake_locked_(LnvMediaAudioFeeder *f)
{
    lnv_cond_broadcast(&f->cond);
#if defined(_WIN32)
    if (f->wake_event != NULL) (void)SetEvent(f->wake_event);
#endif
}

static void feeder_raise_thread_priority_(void)
{
#if defined(_WIN32)
    /* Best-effort +2 priority above normal so oversubscribed CPU load does not starve the feeder
     * thread; never THREAD_PRIORITY_TIME_CRITICAL so OS / RT audio threads keep priority (TD-030). */
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#elif defined(__APPLE__)
    (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#elif defined(__linux__) || defined(__ANDROID__)
    (void)setpriority(PRIO_PROCESS, 0, -5);
#endif
}

static void feeder_thread_main_(void *arg)
{
    LnvMediaAudioFeeder *f = (LnvMediaAudioFeeder *)arg;
    feeder_raise_thread_priority_();
    {
        uint32_t initial_w = lnv_audio_stream_writable_frames(f->output, f->stream);
        if (initial_w > f->ring_cap_seen) f->ring_cap_seen = initial_w;
    }

    while (lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) == 0u) {
        uint32_t pushed = 0u;
        bool ring_full = false;
        (void)feeder_step_once_(f, f->chunk_frames, &pushed, &ring_full);

        if (lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) != 0u) {
            break;
        }

        /* If paused, ring full, or idle at EOF, perform timed wait
         * (RFC-0013 §3.6: bounded by min(ring_ms / 4, chunk_ms / 2), clamped [2 ms, 20 ms];
         * audio thread NEVER signals!). */
        if (ring_full || pushed == 0u || lnv_atomic_load_u32(&f->pause_push, LNV_ORDER_ACQUIRE) != 0u) {
            uint64_t wait_ns = 10000000ULL; /* default 10 ms */
            if (ring_full) {
                uint64_t chunk_ms = (f->spec.sample_rate > 0u)
                    ? ((uint64_t)f->chunk_frames * 1000ULL) / (uint64_t)f->spec.sample_rate : 10ULL;
                uint64_t target_ms = chunk_ms / 2ULL;
                if (f->spec.sample_rate > 0u && f->ring_cap_seen > 0u) {
                    uint64_t ring_ms = ((uint64_t)f->ring_cap_seen * 1000ULL) / (uint64_t)f->spec.sample_rate;
                    uint64_t quarter_ms = ring_ms / 4ULL;
                    if (quarter_ms < target_ms) target_ms = quarter_ms;
                }
                if (target_ms < 2ULL) target_ms = 2ULL;
                if (target_ms > 20ULL) target_ms = 20ULL;
                wait_ns = target_ms * 1000000ULL;
            } else if (lnv_atomic_load_u32(&f->pause_push, LNV_ORDER_ACQUIRE) != 0u) {
                wait_ns = 2000000ULL; /* 2 ms */
            } else {
                wait_ns = 20000000ULL; /* 20 ms at EOF / idle */
            }
#if defined(_WIN32)
            if (f->wait_timer != NULL && f->wake_event != NULL) {
                bool should_wait = false;
                lnv_mutex_lock(&f->mutex);
                if (lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) == 0u
                    && lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) == 0u) {
                    (void)ResetEvent(f->wake_event);
                    should_wait = true;
                }
                lnv_mutex_unlock(&f->mutex);
                if (should_wait) {
                    LARGE_INTEGER due;
                    int64_t ticks_100ns = (wait_ns > (uint64_t)(INT64_MAX - 99))
                        ? (INT64_MAX / 100) : (int64_t)((wait_ns + 99ULL) / 100ULL);
                    if (ticks_100ns < 1) ticks_100ns = 1;
                    due.QuadPart = -(LONGLONG)ticks_100ns;
                    if (SetWaitableTimer(f->wait_timer, &due, 0, NULL, NULL, FALSE)) {
                        HANDLE hs[2] = { f->wait_timer, f->wake_event };
                        (void)WaitForMultipleObjects(2u, hs, FALSE, INFINITE);
                        continue;
                    }
                    lnv_mutex_lock(&f->mutex);
                    if (lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) == 0u
                        && lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) == 0u) {
                        (void)lnv_cond_wait_timeout(&f->cond, &f->mutex, (int64_t)wait_ns);
                    }
                    lnv_mutex_unlock(&f->mutex);
                }
                continue;
            }
#endif
            lnv_mutex_lock(&f->mutex);
            if (lnv_atomic_load_u32(&f->stop_flag, LNV_ORDER_ACQUIRE) == 0u
                && lnv_atomic_load_u32(&f->seek_pending, LNV_ORDER_ACQUIRE) == 0u) {
                (void)lnv_cond_wait_timeout(&f->cond, &f->mutex, (int64_t)wait_ns);
            }
            lnv_mutex_unlock(&f->mutex);
        }
    }
}

/* ==== Public Feeder API ====================================================================== */

LnvResult lnv_media_audio_feeder_create(LnvContext *ctx, LnvAudioOutput *output, LnvAudioStream stream,
                                        LnvMediaAudioDecoder *decoder, const LnvMediaAudioFeederDesc *desc,
                                        LnvMediaAudioFeeder **out_feeder)
{
    const LnvAllocator *al;
    LnvAudioPosition pos;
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
    f->active = decoder;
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
    if (feeder == NULL) return;
    LNV_ASSERT(lnv_thread_current_id() == feeder->owner_thread_id);

    /* Signal stop, wake condvar, snapshot readers, and invoke cancel() outside the mutex (46 B5). */
    {
        LnvMediaAudioDecoder *dec_active;
        LnvMediaAudioDecoder *dec_queued;
        lnv_atomic_store_u32(&feeder->stop_flag, 1u, LNV_ORDER_RELEASE);
        lnv_mutex_lock(&feeder->mutex);
        feeder_wake_locked_(feeder);
        dec_active = feeder->active;
        dec_queued = feeder->queued_next;
        lnv_mutex_unlock(&feeder->mutex);
        if (dec_active != NULL && dec_active->source != NULL) {
            lnv_mr_cancel_(&dec_active->source->reader);
        }
        if (dec_queued != NULL && dec_queued->source != NULL) {
            lnv_mr_cancel_(&dec_queued->source->reader);
        }
    }

    if (feeder->thread != NULL) {
        lnv_thread_join(feeder->thread);
        feeder->thread = NULL;
    }

    /* Detach all borrowed decoders (caller owns destroying them). */
    feeder_detach_dec_(feeder->active);
    feeder_detach_dec_(feeder->queued_next);
    for (i = 0u; i < feeder->finished_count; i++) {
        uint32_t slot = (feeder->finished_head + i) % LNV_FEEDER_MAX_FINISHED;
        feeder_detach_dec_(feeder->finished[slot].decoder);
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

LnvResult lnv_media_audio_feeder_seek(LnvMediaAudioFeeder *feeder, uint64_t target_frame,
                                      LnvMediaSeekMode mode, int64_t *out_target_ns)
{
    int64_t target_ns;
    LnvResult sr;
    bool seekable;

    if (feeder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;
    if (mode != LNV_MEDIA_SEEK_EXACT) {
        /* RFC-0013 §3.6: feeder supports ONLY LNV_MEDIA_SEEK_EXACT. */
        return LNV_ERR_UNSUPPORTED;
    }

    lnv_mutex_lock(&feeder->mutex);
    seekable = (feeder->active != NULL && feeder->active->source != NULL && feeder->active->source->reader.is_seekable);
    lnv_mutex_unlock(&feeder->mutex);
    if (!seekable) return LNV_ERR_UNSUPPORTED;

    /* 1. Pause feeder pushing and wait for any in-flight non-blocking write_pcm (microseconds). */
    lnv_atomic_store_u32(&feeder->pause_push, 1u, LNV_ORDER_SEQ_CST);
    if (!feeder->manual) {
        while (lnv_atomic_load_u32(&feeder->in_write_pcm, LNV_ORDER_SEQ_CST) != 0u) {
            lnv_thread_yield();
        }
    }

    /* 2. Reset audio stream anchor with exact target content timestamp (ZERO decoder IO on owner thread!). */
    target_ns = lnv_media_frames_to_ns_(target_frame, feeder->spec.sample_rate);
    sr = lnv_audio_stream_seek_reset(feeder->output, feeder->stream, target_ns);
    if (sr != LNV_OK) {
        lnv_atomic_store_u32(&feeder->pause_push, 0u, LNV_ORDER_RELEASE);
        return sr;
    }

    /* 3. Post pending seek request BEFORE clearing pause_push (PR #109 #1). */
    lnv_mutex_lock(&feeder->mutex);
    feeder->pending_seek_frame = target_frame;
    feeder->seek_seq++;
    lnv_atomic_store_u32(&feeder->seek_pending, 1u, LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&feeder->pause_push, 0u, LNV_ORDER_RELEASE);
    feeder_wake_locked_(feeder);
    lnv_mutex_unlock(&feeder->mutex);

    if (out_target_ns != NULL) *out_target_ns = target_ns;
    return LNV_OK;
}

LnvResult lnv_media_audio_feeder_queue_next(LnvMediaAudioFeeder *feeder, LnvMediaAudioDecoder *next_decoder)
{
    LnvAudioSpec ns;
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
    if (feeder->queued_next != NULL) {
        lnv_mutex_unlock(&feeder->mutex);
        return LNV_ERR_BUSY;
    }
    feeder_attach_dec_(next_decoder);
    feeder->queued_next = next_decoder;
    lnv_atomic_store_u32(&feeder->queued_next_count, 1u, LNV_ORDER_RELEASE);
    feeder_wake_locked_(feeder);
    lnv_mutex_unlock(&feeder->mutex);
    return LNV_OK;
}

LnvResult lnv_media_audio_feeder_take_finished(LnvMediaAudioFeeder *feeder,
                                               LnvMediaAudioDecoder **out_decoder,
                                               uint64_t *out_boundary_frame,
                                               int64_t *out_boundary_ns)
{
    FinishedEntry_ ent;
    if (out_decoder != NULL) *out_decoder = NULL;
    if (out_boundary_frame != NULL) *out_boundary_frame = 0u;
    if (out_boundary_ns != NULL) *out_boundary_ns = 0;
    if (feeder == NULL || out_decoder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;

    lnv_mutex_lock(&feeder->mutex);
    if (feeder->finished_count == 0u) {
        lnv_mutex_unlock(&feeder->mutex);
        return LNV_ERR_NOT_FOUND;
    }
    ent = feeder->finished[feeder->finished_head];
    feeder->finished_head = (feeder->finished_head + 1u) % LNV_FEEDER_MAX_FINISHED;
    feeder->finished_count--;
    lnv_atomic_store_u32(&feeder->finished_count_atomic, feeder->finished_count, LNV_ORDER_RELEASE);
    lnv_mutex_unlock(&feeder->mutex);

    feeder_detach_dec_(ent.decoder);
    *out_decoder = ent.decoder;
    if (out_boundary_frame != NULL) *out_boundary_frame = ent.boundary_frame;
    if (out_boundary_ns != NULL) *out_boundary_ns = ent.boundary_ns;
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

    return feeder_step_once_(feeder, max_frames, out_pushed, &ring_full);
}

LnvResult lnv_media_audio_feeder_stats(const LnvMediaAudioFeeder *feeder, LnvMediaAudioFeederStats *out_stats)
{
    if (feeder == NULL || out_stats == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!feeder_check_owner_(feeder)) return LNV_ERR_WRONG_THREAD;

    memset(out_stats, 0, sizeof(*out_stats));
    out_stats->total_frames_pushed = lnv_atomic_load_u64(&feeder->total_frames_pushed, LNV_ORDER_ACQUIRE);
    out_stats->current_track_frame = lnv_atomic_load_u64(&feeder->current_track_frame, LNV_ORDER_ACQUIRE);
    out_stats->queued_next_count   = lnv_atomic_load_u32(&feeder->queued_next_count, LNV_ORDER_ACQUIRE);
    out_stats->finished_count      = lnv_atomic_load_u32(&feeder->finished_count_atomic, LNV_ORDER_ACQUIRE);
    out_stats->seek_pending        = (lnv_atomic_load_u32(&feeder->seek_pending, LNV_ORDER_ACQUIRE) != 0u);
    out_stats->reached_eof         = (lnv_atomic_load_u32(&feeder->reached_eof, LNV_ORDER_ACQUIRE) != 0u);
    out_stats->last_decode_error   = (LnvResult)lnv_atomic_load_u32(&feeder->last_decode_error, LNV_ORDER_ACQUIRE);
    return LNV_OK;
}

#endif /* defined(LNV_HAS_AUDIO) */
