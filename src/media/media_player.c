/*
 * Lunivect Media - Synchronized A/V Media Player Engine (T4-MED-02 PR 3, RFC-0019 §5).
 * SPDX-License-Identifier: MIT
 *
 * Key invariants:
 *   - Owner-thread APIs never perform blocking decoder IO (async seek & worker decode).
 *   - Single [media-worker] thread serializes LnvMediaSource reads across video + audio decoders
 *     and NEVER invokes RHI/GPU commands (RFC-0019 §1.4).
 *   - GPU presentation ring (frames_in_flight + 1 slots) is managed strictly on [owner-thread],
 *     reusing only slots with last_used_frame <= lnv_gpu_completed_frame(gpu) for zero tearing
 *     and steady-state zero heap allocation.
 *   - Supports LNV_ENABLE_AUDIO=OFF and LNV_ENABLE_GPU=OFF cleanly.
 */
#include "media_internal.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) && defined(LNV_HAS_GPU)
#  include "lunivect/gpu_d3d11.h"
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef COBJMACROS
#    define COBJMACROS
#  endif
#  include <d3d11_1.h>
#elif defined(__ANDROID__) && defined(LNV_HAS_GPU)
#  include "lunivect/gpu_vulkan.h"
#endif

#define LNV_MP_MAX_VIDEO_Q        16u
#define LNV_MP_DEFAULT_VIDEO_Q    4u
#define LNV_MP_PRES_RING_MAX      4u
#define LNV_MP_EVENT_CAP          64u
#define LNV_MP_DEFAULT_SCRUB_NS   50000000LL   /* 50 ms */
#define LNV_MP_DEFAULT_PKT_BYTES  (64u * 1024u * 1024u)
#define LNV_MP_DEFAULT_PKT_NS     2000000000LL /* 2 s */
#define LNV_MP_DEFAULT_MEM_BUDGET (128u * 1024u * 1024u)
#define LNV_MP_AUDIO_CHUNK_FRAMES 2048u

typedef struct PresSlot_ {
    bool              allocated;
    bool              is_d3d11_zc;
    uint32_t          width;
    uint32_t          height;
    LnvYuvPixelLayout layout;
    uint64_t          last_used_frame;
    LnvGpuTexture     planes[3];
    uint32_t          plane_count;
#if defined(_WIN32) && defined(LNV_HAS_GPU)
    ID3D11Texture2D  *d3d11_transit;
#elif defined(__APPLE__) && defined(LNV_HAS_GPU)
    void             *cv_tex[2];
#endif
} PresSlot_;

/* How far the sound of the audio track has got. */
typedef enum MpAudioPhase_ {
    MP_AUDIO_DONE = 0, /* nothing more to hear: no audio track, or its last sample has left the speaker */
    MP_AUDIO_FEEDING,  /* the worker decodes the track into the stream */
    MP_AUDIO_DRAINING  /* the decoder is at its end; the stream and the device still hold sound */
} MpAudioPhase_;

struct LnvMediaPlayer {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    uint64_t            owner_tid;

    LnvGpuDevice       *gpu;
    LnvAudioOutput     *audio_output;      /* this, the bus and the stream: written by the owner under mtx, because */
    LnvAudioBus         audio_bus;         /* the worker uses the stream, under mtx too, and never waits there */
    bool                audio_output_bitperfect; /* (owner) */
    LnvMediaPlayerFlags flags;
    uint32_t            video_q_cap;
    int64_t             scrub_throttle_ns;
    uint32_t            packet_queue_max_bytes;
    int64_t             packet_queue_max_ns;
    uint32_t            memory_budget_bytes;

    /* Attached borrowed objects */
    LnvMediaSource              *source;
    const LnvMediaSubtitleTrack *subtitle_track;
    uint32_t                     video_track_index;
    uint32_t                     audio_track_index;
    int64_t                      duration_ns;

    /* Owned decoders & audio pipeline */
    LnvMediaVideoDecoder *video_dec;
    LnvMediaAudioDecoder *audio_dec;
    LnvAudioSpec          audio_spec;
    uint8_t              *audio_pcm_buf;
    size_t                audio_pcm_buf_bytes;
    uint64_t              audio_frame_pos;   /* next frame the decoder delivers (worker) */
    bool                  audio_fed;         /* the stream got sound since its last reset (worker) */
    bool                  audio_flushing;    /* it still holds the sound from before the reset (worker) */
    int64_t               audio_flush_since_ns; /* for lnv_media_wait_for_flush_ (worker) */
    uint32_t              audio_ring_frames; /* room of the empty stream */
#if defined(LNV_HAS_AUDIO)
    LnvAudioStream        audio_stream;
    LnvAudioStreamState   audio_stream_cmd;  /* PLAYING or PAUSED as last sent, STOPPED = neither (owner) */
    LnvAudioDsp           audio_stretch_dsp; /* (owner) */
#endif

    /* Synchronization between [owner-thread] and [media-worker] */
    LnvMutex              mtx;
    LnvCondVar            cv_worker;
    LnvThread            *worker;
    bool                  worker_stop;
    bool                  worker_running;

    /* Transport, clock & rate state (guarded by mtx). The anchor is the last known point of the content
     * clock: where it stands while it does not run, and where it runs on from while no audio drives it. */
    LnvMediaPlayerState   state;
    uint32_t              generation;
    int64_t               anchor_content_ns;
    int64_t               anchor_host_ns;
    float                 playback_rate;
    float                 volume;
    bool                  user_muted;
    bool                  audio_muted_for_rate;
    bool                  first_frame_emitted;
    bool                  needs_reopen;      /* stopped, and the source cannot go back to its start */
    bool                  video_eof;         /* the last frame is decoded, or there is no video */
    int64_t               video_end_ns;      /* end of the last frame decoded */
    MpAudioPhase_         audio_phase;
    int64_t               audio_end_ns;      /* end of the audio track, once the decoder has been there */
    int64_t               audio_tail_ns;     /* host time the device needs to play out a stream that ended */
    int64_t               audio_lap_ns;      /* stream time at which the round being heard began (LOOP) */
    /* Audio stream seek reset requested by the worker: lnv_audio_stream_seek_reset is owner-thread
     * only, so the owner performs it (mp_audio_service_owner_) and the worker writes no audio
     * until then. `audio_reset_seq` changes on every request. */
    bool                  audio_reset_pending;
    int64_t               audio_reset_ns;    /* content time the stream started from */
    uint32_t              audio_reset_seq;
    /* The stream or the decoder is new, so that they do not fit together: the worker takes the decoder to where the
     * clock is and asks for a reset. Until then it writes nothing. Every seek does the same. */
    bool                  audio_restart;
    int64_t               last_av_sync_error_ns;
    bool                  keyframe_fallback;
    uint32_t              late_streak;

    /* Async seek request (coalesced under mtx) */
    bool                  seek_pending;
    bool                  seek_running;      /* the worker is carrying one out */
    bool                  seek_given_up;     /* the one before it was not finished */
    uint32_t              seek_seq;          /* tells the worker that its target is out of date */
    int64_t               seek_target_ns;
    LnvMediaSeekMode      seek_mode;
    bool                  seek_announce;     /* a call of seek() waits for its SEEK_COMPLETED */
    int64_t               scrub_last_exec_ns;

    /* Device lost saved state */
    int64_t               resume_pts_ns;
    LnvMediaPlayerState   resume_state;

    /* Decoded video frame queue (guarded by mtx) */
    LnvMediaVideoFrame   *video_q[LNV_MP_MAX_VIDEO_Q];
    uint32_t              video_q_head;
    uint32_t              video_q_count;
    int64_t               video_dec_ns;    /* time of the newest frame decoded; -1 = none since the last seek */
    int64_t               key_ns;          /* the last key frame before a time, and the next one; see */
    int64_t               next_key_ns;     /* mp_video_next_locked_ */
    int64_t               video_seen_ns;   /* content time at the owner's last look; -1 = none since the last seek */

    /* Fixed event ring (guarded by mtx, zero heap allocation) */
    LnvMediaPlayerEvent   events[LNV_MP_EVENT_CAP];
    uint32_t              ev_head;
    uint32_t              ev_count;

    /* Owner-thread-only GPU presentation ring & current presented frame */
    PresSlot_             pres_ring[LNV_MP_PRES_RING_MAX];
    uint32_t              pres_ring_count;
    uint32_t              pres_cursor;
    int32_t               current_slot;
    LnvMediaVideoFrame   *current_frame;
    LnvMediaPresentedFrame current_presented;
    uint64_t              frame_serial;
#if defined(__APPLE__) && defined(LNV_HAS_GPU)
    void                 *cv_metal_cache;
#endif
};

/* ---- Thread & Event Helpers ----------------------------------------------------------------- */

static bool mp_is_owner_(const LnvMediaPlayer *p)
{
    return p != NULL && lnv_thread_current_id() == p->owner_tid;
}

static void mp_push_event_locked_(LnvMediaPlayer *p, const LnvMediaPlayerEvent *ev)
{
    uint32_t idx;
    if (p->ev_count == LNV_MP_EVENT_CAP) {
        /* Drop oldest non-fatal event; never overwrite ERROR or DEVICE_LOST_PAUSED at head if avoidable. */
        p->ev_head = (p->ev_head + 1u) % LNV_MP_EVENT_CAP;
        p->ev_count--;
    }
    idx = (p->ev_head + p->ev_count) % LNV_MP_EVENT_CAP;
    p->events[idx] = *ev;
    p->ev_count++;
}

static void mp_emit_simple_locked_(LnvMediaPlayer *p, LnvMediaPlayerEventType type,
                                   int64_t pos_ns, LnvResult err, bool active,
                                   LnvMediaHwFallbackReason fb, const char *detail)
{
    LnvMediaPlayerEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.state = p->state;
    ev.error = err;
    ev.position_ns = pos_ns;
    ev.generation = p->generation;
    ev.fallback_reason = fb;
    ev.active = active;
    if (detail != NULL) {
        snprintf(ev.detail, sizeof(ev.detail), "%s", detail);
    }
    mp_push_event_locked_(p, &ev);
}

static void mp_set_state_locked_(LnvMediaPlayer *p, LnvMediaPlayerState next, int64_t pos_ns)
{
    if (p->state == next) return;
    p->state = next;
    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_STATE_CHANGED, pos_ns, LNV_OK, false,
                           LNV_MEDIA_HW_FALLBACK_NONE, NULL);
}

/* Take back events of one type that were not polled yet: they are about something that is over. */
static void mp_drop_events_locked_(LnvMediaPlayer *p, LnvMediaPlayerEventType type)
{
    uint32_t i, kept = 0u;
    for (i = 0u; i < p->ev_count; ++i) {
        LnvMediaPlayerEvent ev = p->events[(p->ev_head + i) % LNV_MP_EVENT_CAP];
        if (ev.type != type) p->events[(p->ev_head + kept++) % LNV_MP_EVENT_CAP] = ev;
    }
    p->ev_count = kept;
}

/* Every error ends here, so that it is reported once and nothing is tried again behind the application's back. */
static void mp_fail_locked_(LnvMediaPlayer *p, LnvResult r, const char *detail)
{
    if (p->state == LNV_MEDIA_PLAYER_ERROR) return;
    p->seek_pending = false;
    p->seek_announce = false;
    mp_set_state_locked_(p, LNV_MEDIA_PLAYER_ERROR, p->anchor_content_ns);
    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_ERROR, p->anchor_content_ns, r, false,
                           LNV_MEDIA_HW_FALLBACK_NONE, detail);
}

/* ---- Content Clock & End of the Media (under mtx) ------------------------------------------- */

typedef struct MpClock_ {
    int64_t             content_ns;
    int64_t             host_ns;    /* the time `content_ns` belongs to */
    LnvMediaClockSource source;
} MpClock_;

/* A chained Ogg file can sit on a seekable reader; its decoder still cannot seek. */
static bool mp_seekable_(const LnvMediaPlayer *p)
{
    return p->source->reader.is_seekable && (p->audio_dec == NULL || p->source->track.is_seekable);
}

/* A looping track without video never ends for the stream: the decoder goes back to 0 and the next round is
 * written right behind the last sample. Anything else starts over with a seek once it is over. */
static bool mp_loops_in_place_(const LnvMediaPlayer *p)
{
    return (p->flags & LNV_MEDIA_PLAYER_LOOP) != 0u && p->audio_dec != NULL && p->video_dec == NULL &&
           mp_seekable_(p);
}

static void mp_set_anchor_locked_(LnvMediaPlayer *p, int64_t content_ns)
{
    p->anchor_content_ns = content_ns;
    p->anchor_host_ns = lnv_time_now_ns();
}

/* No output, or a rate it cannot play: the decoder follows the monotonic clock, and what it delivers is dropped. */
static bool mp_audio_is_silent_locked_(const LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    return p->audio_stream.id == 0u || p->audio_muted_for_rate;
#else
    (void)p;
    return true;
#endif
}

/* The sound is what the listener judges by, so it drives the clock until its last sample is heard. */
static bool mp_audio_is_master_locked_(const LnvMediaPlayer *p)
{
    return !mp_audio_is_silent_locked_(p) && p->audio_phase != MP_AUDIO_DONE;
}

/* From the call of seek() on the position is the target; it runs again when the stream does. */
static bool mp_clock_stands_locked_(const LnvMediaPlayer *p)
{
    return p->state != LNV_MEDIA_PLAYER_PLAYING || p->seek_pending || p->seek_running ||
           ((p->audio_reset_pending || p->audio_restart) && mp_audio_is_master_locked_(p));
}

/* After pause() the device still plays what it already has, up to a few hundred ms over Bluetooth. */
static void mp_follow_paused_audio_locked_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioPosition a;
    int64_t content_ns;
    if (!mp_audio_is_master_locked_(p) || p->seek_pending || p->seek_running || p->audio_reset_pending ||
        p->audio_restart) {
        return;
    }
    memset(&a, 0, sizeof(a));
    if (lnv_audio_stream_position(p->audio_output, p->audio_stream, &a) != LNV_OK) return;
    content_ns = a.content_ns - p->audio_lap_ns;
    if (p->audio_end_ns > 0 && content_ns >= p->audio_end_ns) {
        content_ns = mp_loops_in_place_(p) ? content_ns % p->audio_end_ns : p->audio_end_ns;
    }
    if (content_ns >= 0) p->anchor_content_ns = content_ns;
#else
    (void)p;
#endif
}

/* Content time at host time `at_ns` (0 = now). Owner thread; the worker may call it only while the audio is not
 * the master, because lnv_audio_stream_position belongs to the owner. */
static MpClock_ mp_clock_locked_(LnvMediaPlayer *p, int64_t at_ns)
{
    MpClock_ c;
    double rate = (double)p->playback_rate;
    bool looping;

    c.source = mp_audio_is_master_locked_(p) ? LNV_MEDIA_CLOCK_AUDIO : LNV_MEDIA_CLOCK_MONOTONIC;
    c.host_ns = lnv_time_now_ns();
    if (p->state == LNV_MEDIA_PLAYER_PAUSED) mp_follow_paused_audio_locked_(p);
    if (mp_clock_stands_locked_(p)) {
        if (at_ns > 0) c.host_ns = at_ns;
        c.content_ns = p->anchor_content_ns;
        return c;
    }

#if defined(LNV_HAS_AUDIO)
    if (c.source == LNV_MEDIA_CLOCK_AUDIO) {
        LnvAudioPosition a;
        memset(&a, 0, sizeof(a));
        if (lnv_audio_stream_position(p->audio_output, p->audio_stream, &a) == LNV_OK) {
            bool ended = p->audio_phase == MP_AUDIO_DRAINING && a.state == LNV_AUDIO_STREAM_ENDED;
            c.host_ns = a.host_time_ns;
            p->anchor_content_ns = a.content_ns - p->audio_lap_ns;
            p->anchor_host_ns = a.host_time_ns;
            if (!ended) rate = (double)a.playback_rate;
            /* The stream is empty, the device is not. */
            if (ended && p->audio_tail_ns == 0) p->audio_tail_ns = a.host_time_ns + a.device_latency_ns;
            if (ended && a.host_time_ns >= p->audio_tail_ns) {
                p->audio_phase = MP_AUDIO_DONE;
                mp_set_anchor_locked_(p, p->audio_end_ns);
                c.host_ns = p->anchor_host_ns;
            }
        }
    }
#endif

    c.content_ns = p->anchor_content_ns + (int64_t)((double)(c.host_ns - p->anchor_host_ns) * rate);
    if (p->audio_phase == MP_AUDIO_DRAINING && mp_audio_is_silent_locked_(p) && c.content_ns >= p->audio_end_ns) {
        p->audio_phase = MP_AUDIO_DONE;
    }
    looping = p->audio_phase == MP_AUDIO_FEEDING && p->audio_end_ns > 0 && mp_loops_in_place_(p);
    if (looping && c.content_ns >= p->audio_end_ns) {
        int64_t rounds = c.content_ns / p->audio_end_ns;
        c.content_ns -= rounds * p->audio_end_ns;
        p->anchor_content_ns -= rounds * p->audio_end_ns;
        p->audio_lap_ns += rounds * p->audio_end_ns;
        p->generation += (uint32_t)rounds;
    }
    if (at_ns > 0) {
        /* A question about another moment changes nothing: the end and the next round come when they are heard. */
        c.host_ns = at_ns;
        c.content_ns = p->anchor_content_ns + (int64_t)((double)(at_ns - p->anchor_host_ns) * rate);
        if (looping && c.content_ns >= p->audio_end_ns) c.content_ns %= p->audio_end_ns;
    }
    if (p->audio_phase == MP_AUDIO_DRAINING && p->audio_tail_ns != 0 && c.content_ns > p->audio_end_ns) {
        c.content_ns = p->audio_end_ns;
    }
    if (c.content_ns < 0) c.content_ns = 0;
    return c;
}

/* Another place, or another file. */
static void mp_video_forget_locked_(LnvMediaPlayer *p)
{
    p->video_seen_ns = -1;
    p->video_dec_ns = -1;
    p->key_ns = 0;
    p->next_key_ns = 0;
}

/* Requests merge into the latest one. SEEK_COMPLETED answers seek() only, but every seek(): a request of the
 * player's own that overtakes one keeps its answer due. */
static void mp_post_seek_locked_(LnvMediaPlayer *p, int64_t target_ns, LnvMediaSeekMode mode, bool announce)
{
    p->seek_pending = true;
    p->seek_seq++;
    p->seek_target_ns = target_ns;
    p->seek_mode = mode;
    p->seek_announce = p->seek_announce || announce;
    mp_video_forget_locked_(p);
    mp_set_anchor_locked_(p, target_ns);
    lnv_cond_broadcast(&p->cv_worker);
}

/* The media is over when everything decoded has been heard and its time to be seen has passed. The declared
 * duration does not decide it: it can be missing or wrong. It counts only when no track is decoded at all. */
static void mp_check_end_locked_(LnvMediaPlayer *p, int64_t content_ns)
{
    if (mp_clock_stands_locked_(p) || p->audio_phase != MP_AUDIO_DONE) return;
    if (p->video_dec != NULL &&
        (!p->video_eof || p->video_q_count > 1u || content_ns < p->video_end_ns)) {
        return;
    }
    if (p->video_dec == NULL && p->audio_dec == NULL && (p->duration_ns <= 0 || content_ns < p->duration_ns)) return;

    if ((p->flags & LNV_MEDIA_PLAYER_LOOP) != 0u && content_ns > 0 && mp_seekable_(p)) {
        mp_post_seek_locked_(p, 0, LNV_MEDIA_SEEK_FAST, false);
        return;
    }
    mp_set_anchor_locked_(p, p->duration_ns > 0 ? p->duration_ns : content_ns);
    mp_set_state_locked_(p, LNV_MEDIA_PLAYER_ENDED, p->anchor_content_ns);
    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_ENDED, p->anchor_content_ns, LNV_OK, false,
                           LNV_MEDIA_HW_FALLBACK_NONE, NULL);
}

/* ---- Decoded Video Queue Helpers (under mtx) ------------------------------------------------ */

static void mp_video_q_clear_locked_(LnvMediaPlayer *p)
{
    while (p->video_q_count > 0u) {
        LnvMediaVideoFrame *f = p->video_q[p->video_q_head];
        p->video_q[p->video_q_head] = NULL;
        p->video_q_head = (p->video_q_head + 1u) % p->video_q_cap;
        p->video_q_count--;
        lnv_media_video_frame_release(f);
    }
    p->video_q_head = 0u;
}

static bool mp_video_q_push_locked_(LnvMediaPlayer *p, LnvMediaVideoFrame *f)
{
    uint32_t idx;
    if (p->video_q_count >= p->video_q_cap) return false;
    idx = (p->video_q_head + p->video_q_count) % p->video_q_cap;
    p->video_q[idx] = f;
    p->video_q_count++;
    if (f->info.pts_ns > p->video_dec_ns) p->video_dec_ns = f->info.pts_ns;
    p->video_end_ns = f->info.pts_ns;
    if (f->info.duration_ns > 0) p->video_end_ns += f->info.duration_ns;
    else if (p->video_end_ns < p->duration_ns) p->video_end_ns = p->duration_ns;
    return true;
}

static LnvMediaVideoFrame *mp_video_q_peek_locked_(const LnvMediaPlayer *p)
{
    if (p->video_q_count == 0u) return NULL;
    return p->video_q[p->video_q_head];
}

static LnvMediaVideoFrame *mp_video_q_pop_locked_(LnvMediaPlayer *p)
{
    LnvMediaVideoFrame *f;
    if (p->video_q_count == 0u) return NULL;
    f = p->video_q[p->video_q_head];
    p->video_q[p->video_q_head] = NULL;
    p->video_q_head = (p->video_q_head + 1u) % p->video_q_cap;
    p->video_q_count--;
    return f;
}

/* Owner thread: any call that looks at the player also moves it on, so no particular one is needed. */
static MpClock_ mp_update_locked_(LnvMediaPlayer *p)
{
    MpClock_ c = mp_clock_locked_(p, 0);
    /* Frames nobody fetches must not keep the decoder from getting to the end. Drop what acquire_frame would skip;
     * the worker does the same with what it decodes until the next call. */
    if (!mp_clock_stands_locked_(p)) p->video_seen_ns = c.content_ns;
    while (!mp_clock_stands_locked_(p) && p->video_q_count > 1u &&
           p->video_q[(p->video_q_head + 1u) % p->video_q_cap]->info.pts_ns <= c.content_ns) {
        lnv_media_video_frame_release(mp_video_q_pop_locked_(p));
        lnv_cond_broadcast(&p->cv_worker);
    }
    mp_check_end_locked_(p, c.content_ns);
    if (mp_clock_stands_locked_(p)) c.content_ns = p->anchor_content_ns;
    return c;
}

/* ---- GPU Presentation Ring Helpers (strictly [owner-thread]) -------------------------------- */

static void mp_pres_slot_release_(LnvMediaPlayer *p, PresSlot_ *slot)
{
#if defined(LNV_HAS_GPU)
    uint32_t i;
    if (p->gpu != NULL) {
        for (i = 0u; i < 3u; ++i) {
            if (slot->planes[i].id != 0u) {
                lnv_gpu_texture_destroy(p->gpu, slot->planes[i]);
                slot->planes[i].id = 0u;
            }
        }
    }
#  if defined(_WIN32)
    if (slot->d3d11_transit != NULL) {
        ID3D11Texture2D_Release(slot->d3d11_transit);
        slot->d3d11_transit = NULL;
    }
#  elif defined(__APPLE__)
    for (i = 0u; i < 2u; ++i) {
        if (slot->cv_tex[i] != NULL) {
            lnv_media_apple_cv_texture_release_(slot->cv_tex[i]);
            slot->cv_tex[i] = NULL;
        }
    }
#  endif
#else
    (void)p;
#endif
    slot->allocated = false;
    slot->is_d3d11_zc = false;
    slot->width = 0u;
    slot->height = 0u;
    slot->plane_count = 0u;
    slot->last_used_frame = 0u;
}

static void mp_pres_ring_destroy_all_(LnvMediaPlayer *p)
{
    uint32_t i;
    for (i = 0u; i < LNV_MP_PRES_RING_MAX; ++i) {
        mp_pres_slot_release_(p, &p->pres_ring[i]);
    }
    p->current_slot = -1;
    if (p->current_frame != NULL) {
        lnv_media_video_frame_release(p->current_frame);
        p->current_frame = NULL;
    }
#if defined(__APPLE__) && defined(LNV_HAS_GPU)
    if (p->cv_metal_cache != NULL) {
        lnv_media_apple_metal_cache_destroy_(p->cv_metal_cache);
        p->cv_metal_cache = NULL;
    }
#endif
    memset(&p->current_presented, 0, sizeof(p->current_presented));
}

#if defined(LNV_HAS_GPU)
static LnvResult mp_pres_slot_upload_or_copy_(LnvMediaPlayer *p, PresSlot_ *slot,
                                              const LnvMediaVideoFrame *frame,
                                              const LnvMediaVideoFrameInfo *fi)
{
    if (fi->is_gpu_backed) {
#if defined(_WIN32)
        if (lnv_gpu_device_backend(p->gpu) == LNV_GPU_BACKEND_D3D11) {
            if (!slot->allocated || !slot->is_d3d11_zc ||
                slot->width != fi->width || slot->height != fi->height || slot->layout != fi->layout) {
                D3D11_TEXTURE2D_DESC td;
                LnvGpuD3D11TexturePlaneImport pi;
                DXGI_FORMAT dxgi_fmt = (fi->layout == LNV_YUV_LAYOUT_P010) ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
                LnvGpuFormat y_fmt = (fi->layout == LNV_YUV_LAYOUT_P010) ? LNV_GPU_FORMAT_R16_UNORM : LNV_GPU_FORMAT_R8_UNORM;
                LnvGpuFormat uv_fmt = (fi->layout == LNV_YUV_LAYOUT_P010) ? LNV_GPU_FORMAT_RG16_UNORM : LNV_GPU_FORMAT_RG8_UNORM;
                LnvResult r;

                mp_pres_slot_release_(p, slot);
                memset(&td, 0, sizeof(td));
                td.Width = fi->width;
                td.Height = fi->height;
                td.MipLevels = 1u;
                td.ArraySize = 1u; /* ADR-0008: single-slice transit texture for cross-API / Render2D SRV safety */
                td.Format = dxgi_fmt;
                td.SampleDesc.Count = 1u;
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                if (FAILED(ID3D11Device_CreateTexture2D(lnv_gpu_d3d11_device(p->gpu), &td, NULL, &slot->d3d11_transit))) {
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                memset(&pi, 0, sizeof(pi));
                pi.size = (uint32_t)sizeof(pi);
                pi.texture = slot->d3d11_transit;
                pi.plane_index = 0u;
                pi.view_format = y_fmt;
                r = lnv_gpu_texture_import_d3d11_plane(p->gpu, &pi, &slot->planes[0]);
                if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
                pi.plane_index = 1u;
                pi.view_format = uv_fmt;
                r = lnv_gpu_texture_import_d3d11_plane(p->gpu, &pi, &slot->planes[1]);
                if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }

                slot->allocated = true;
                slot->is_d3d11_zc = true;
                slot->width = fi->width;
                slot->height = fi->height;
                slot->layout = fi->layout;
                slot->plane_count = 2u;
            }
            return lnv_media_mf_frame_copy_d3d11_(frame, p->gpu, slot->d3d11_transit);
        }
#elif defined(__APPLE__)
        if (lnv_gpu_device_backend(p->gpu) == LNV_GPU_BACKEND_METAL) {
            LnvResult r;
            if (p->cv_metal_cache == NULL) {
                p->cv_metal_cache = lnv_media_apple_metal_cache_create_(p->gpu);
                if (p->cv_metal_cache == NULL) return LNV_ERR_UNSUPPORTED;
            }
            mp_pres_slot_release_(p, slot);
            lnv_media_apple_metal_cache_flush_(p->cv_metal_cache);
            r = lnv_media_apple_frame_import_metal_(frame, p->gpu, p->cv_metal_cache,
                                                    slot->planes, slot->cv_tex);
            if (r != LNV_OK) {
                mp_pres_slot_release_(p, slot);
                return r;
            }
            slot->allocated = true;
            slot->is_d3d11_zc = true;
            slot->width = fi->width;
            slot->height = fi->height;
            slot->layout = fi->layout;
            slot->plane_count = 2u;
            return LNV_OK;
        }
#elif defined(__ANDROID__)
        if (lnv_gpu_device_backend(p->gpu) == LNV_GPU_BACKEND_VULKAN) {
            void *ahb = lnv_media_android_frame_ahb_(frame);
            LnvGpuVulkanAhbPlaneImport pi;
            LnvGpuFormat y_fmt = (fi->layout == LNV_YUV_LAYOUT_P010) ? LNV_GPU_FORMAT_R16_UNORM : LNV_GPU_FORMAT_R8_UNORM;
            LnvGpuFormat uv_fmt = (fi->layout == LNV_YUV_LAYOUT_P010) ? LNV_GPU_FORMAT_RG16_UNORM : LNV_GPU_FORMAT_RG8_UNORM;
            LnvResult r;
            if (ahb == NULL) return LNV_ERR_UNSUPPORTED;
            mp_pres_slot_release_(p, slot);
            memset(&pi, 0, sizeof(pi));
            pi.size = (uint32_t)sizeof(pi);
            pi.ahardware_buffer = ahb;
            pi.plane_index = 0u;
            pi.view_format = y_fmt;
            pi.debug_name = "media_ahb_y";
            r = lnv_gpu_texture_import_vulkan_ahb_plane(p->gpu, &pi, &slot->planes[0]);
            if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
            pi.plane_index = 1u;
            pi.view_format = uv_fmt;
            pi.debug_name = "media_ahb_uv";
            r = lnv_gpu_texture_import_vulkan_ahb_plane(p->gpu, &pi, &slot->planes[1]);
            if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
            slot->allocated = true;
            slot->is_d3d11_zc = true;
            slot->width = fi->width;
            slot->height = fi->height;
            slot->layout = fi->layout;
            slot->plane_count = 2u;
            return LNV_OK;
        }
#endif
        return LNV_ERR_UNSUPPORTED;
    }

    /* CPU-backed frame -> planar texture update (reuses slot textures in steady state: 0 allocations). */
    {
        LnvMediaVideoCpuPlanes cp;
        LnvResult r = lnv_media_video_frame_cpu_planes(frame, &cp);
        uint32_t i;
        if (r != LNV_OK) return r;
        if (cp.plane_count < 2u || cp.plane_count > 3u) return LNV_ERR_UNSUPPORTED;

        if (!slot->allocated || slot->is_d3d11_zc ||
            slot->width != fi->width || slot->height != fi->height ||
            slot->layout != fi->layout || slot->plane_count != cp.plane_count) {
            mp_pres_slot_release_(p, slot);
            for (i = 0u; i < cp.plane_count; ++i) {
                LnvGpuTextureDesc td;
                memset(&td, 0, sizeof(td));
                td.size = (uint32_t)sizeof(td);
                if (fi->layout == LNV_YUV_LAYOUT_I420_10LE) {
                    td.format = LNV_GPU_FORMAT_R16_UNORM;
                } else if (fi->layout == LNV_YUV_LAYOUT_P010) {
                    td.format = (i == 0u) ? LNV_GPU_FORMAT_R16_UNORM : LNV_GPU_FORMAT_RG16_UNORM;
                } else if (fi->layout == LNV_YUV_LAYOUT_NV12) {
                    td.format = (i == 0u) ? LNV_GPU_FORMAT_R8_UNORM : LNV_GPU_FORMAT_RG8_UNORM;
                } else {
                    td.format = LNV_GPU_FORMAT_R8_UNORM;
                }
                td.width = cp.width[i];
                td.height = cp.height[i];
                td.mip_levels = 1u;
                td.sample_count = 1u;
                td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
                r = lnv_gpu_texture_create(p->gpu, &td, NULL, &slot->planes[i]);
                if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
            }
            slot->allocated = true;
            slot->is_d3d11_zc = false;
            slot->width = fi->width;
            slot->height = fi->height;
            slot->layout = fi->layout;
            slot->plane_count = cp.plane_count;
        }

        for (i = 0u; i < cp.plane_count; ++i) {
            LnvGpuTextureRegion reg;
            memset(&reg, 0, sizeof(reg));
            reg.width = cp.width[i];
            reg.height = cp.height[i];
            r = lnv_gpu_texture_update(p->gpu, slot->planes[i], &reg, cp.data[i], cp.row_pitch[i]);
            if (r != LNV_OK) return r;
        }
        return LNV_OK;
    }
}
#endif

/* ---- Audio Pipeline Management (strictly [owner-thread]) ------------------------------------ */

/* Whether the output is BITPERFECT, and `{0}` as the handle of its master bus. */
static LnvResult mp_output_check_(LnvAudioOutput *output, LnvAudioBus *io_bus, bool *out_bitperfect)
{
    *out_bitperfect = false;
    if (output == NULL) {
        io_bus->id = 0u;
        return LNV_OK;
    }
#if defined(LNV_HAS_AUDIO)
    {
        LnvAudioChainInfo ci;
        LnvResult r = lnv_audio_output_chain_info(output, &ci);
        if (r != LNV_OK) return r;
        *out_bitperfect = ci.mode == LNV_AUDIO_MODE_BITPERFECT;
        if (io_bus->id == 0u) *io_bus = lnv_audio_output_master_bus(output);
        return LNV_OK;
    }
#else
    return LNV_ERR_UNSUPPORTED;
#endif
}

#if defined(LNV_HAS_AUDIO)
static bool mp_rate_is_1_(const LnvMediaPlayer *p)
{
    return fabsf(p->playback_rate - 1.0f) <= 0.001f;
}

/* The mixer computes with floats. A BITPERFECT output needs the samples as they are in the file. */
static LnvMediaAudioDecoderDesc mp_audio_decoder_desc_(const LnvMediaPlayer *p, bool bitperfect)
{
    LnvMediaAudioDecoderDesc ad = lnv_media_audio_decoder_desc_default();
    ad.track_index = p->audio_track_index;
    ad.output_format = bitperfect ? LNV_AUDIO_FMT_UNKNOWN : LNV_AUDIO_FMT_F32;
    return ad;
}

/* A decoder at the start of the track. Only one of them may read at a time, because they share the position in the file:
 * the one in use goes on only after mp_audio_drop_decoder_. The worker must not run. */
static LnvResult mp_audio_open_decoder_(LnvMediaPlayer *p, bool bitperfect, LnvMediaAudioDecoder **out_dec)
{
    LnvMediaAudioDecoderDesc ad = mp_audio_decoder_desc_(p, bitperfect);
    LnvMediaAudioDecoder *in_use = p->source->active_decoder;
    size_t bytes;
    LnvResult r;

    *out_dec = NULL;
    p->source->active_decoder = NULL;
    r = lnv_media_audio_decoder_create_for_player_(p->source, &ad, out_dec);
    if (r == LNV_OK) {
        /* Its format, not that of the file: HE-AAC with one channel can come out as two. No sample is larger than 4 bytes. */
        bytes = (size_t)LNV_MP_AUDIO_CHUNK_FRAMES * (*out_dec)->output_spec.channels * 4u;
        if (bytes > p->audio_pcm_buf_bytes) {
            uint8_t *buf = (uint8_t *)lnv_alloc(p->alloc, bytes, 16u);
            if (buf != NULL) {
                if (p->audio_pcm_buf != NULL) lnv_free(p->alloc, p->audio_pcm_buf, p->audio_pcm_buf_bytes, 16u);
                p->audio_pcm_buf = buf;
                p->audio_pcm_buf_bytes = bytes;
            } else {
                lnv_media_audio_decoder_destroy(*out_dec);
                *out_dec = NULL;
                r = LNV_ERR_OUT_OF_MEMORY;
            }
        }
    }
    if (r != LNV_OK) p->source->active_decoder = in_use;
    return r;
}

/* The worker does not run, but a thread of the decoder for the pictures may still be reading (Media Foundation). */
static int64_t mp_reader_go_(LnvMediaPlayer *p, int64_t offset, LnvMediaSeekOrigin origin)
{
    int64_t at;
    lnv_mutex_lock(&p->source->reader.at_mutex);
    at = lnv_mr_seek_(&p->source->reader, offset, origin);
    lnv_mutex_unlock(&p->source->reader.at_mutex);
    return at;
}

/* Undo mp_audio_open_decoder_, also if it failed: `in_use` goes on reading at `reader_at`. If the reader does not go
 * back there, `in_use` is put where it was, as soon as that is possible. */
static void mp_audio_drop_decoder_(LnvMediaPlayer *p, LnvMediaAudioDecoder *dec, LnvMediaAudioDecoder *in_use,
                                   int64_t reader_at)
{
    if (dec != NULL) lnv_media_audio_decoder_destroy(dec);
    p->source->active_decoder = in_use;
    if (in_use != NULL && (reader_at < 0 || mp_reader_go_(p, reader_at, LNV_MEDIA_SEEK_SET) < 0)) {
        lnv_mutex_lock(&p->mtx);
        if (p->audio_phase != MP_AUDIO_DONE) {
            mp_set_anchor_locked_(p, mp_clock_locked_(p, 0).content_ns);
            p->audio_restart = true;
        }
        lnv_mutex_unlock(&p->mtx);
    }
}

static bool mp_same_format_(const LnvAudioSpec *a, const LnvAudioSpec *b)
{
    return a->format == b->format && a->channels == b->channels && a->sample_rate == b->sample_rate &&
           a->valid_bits == b->valid_bits;
}

static LnvResult mp_audio_make_stream_(const LnvMediaPlayer *p, LnvAudioOutput *output, LnvAudioBus bus,
                                       bool bitperfect, const LnvAudioSpec *spec, LnvAudioStream *out_stream)
{
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    sd.source_spec = *spec;
    /* The engine knows 16, 24 and 32 bits. The samples begin at the top, so that more of them are just zeros. */
    if (spec->valid_bits > 0u) sd.source_spec.valid_bits = spec->valid_bits <= 16u ? 16u : spec->valid_bits <= 24u ? 24u : 32u;
    sd.bus = bus;
    /* The mixer fades to silence from the gain at the start, which a muted player must not let anybody hear. The
     * volume itself is set with the rest of the settings. */
    sd.initial_gain = bitperfect ? 1.0f : p->user_muted ? 0.0f : p->volume;
    return lnv_audio_stream_create(output, &sd, out_stream);
}

/* `stream` is the one in use from now on; {0} = none. */
static void mp_audio_use_stream_locked_(LnvMediaPlayer *p, LnvAudioStream stream)
{
    p->audio_stream = stream;
    p->audio_stream_cmd = LNV_AUDIO_STREAM_STOPPED;
    p->audio_stretch_dsp.id = 0u;
    p->audio_ring_frames = stream.id != 0u ? lnv_audio_stream_writable_frames(p->audio_output, stream) : 0u;
    p->audio_reset_pending = false; /* that was for the stream before */
    p->audio_restart = false;
    p->audio_tail_ns = 0;
}
#endif

static void mp_audio_destroy_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioStream none = {0u}, stream = p->audio_stream;
    LnvAudioDsp dsp = p->audio_stretch_dsp;
    lnv_mutex_lock(&p->mtx);
    mp_audio_use_stream_locked_(p, none);
    p->audio_phase = MP_AUDIO_DONE;
    lnv_mutex_unlock(&p->mtx);
    lnv_audio_dsp_destroy(p->audio_output, dsp);
    lnv_audio_stream_destroy(p->audio_output, stream);
#endif
    if (p->audio_dec != NULL) {
        lnv_media_audio_decoder_destroy(p->audio_dec);
        p->audio_dec = NULL;
    }
    if (p->audio_pcm_buf != NULL) {
        lnv_free(p->alloc, p->audio_pcm_buf, p->audio_pcm_buf_bytes, 16u);
        p->audio_pcm_buf = NULL;
        p->audio_pcm_buf_bytes = 0u;
    }
}

/* The stream can play rates in [0.5, 2] only, and a BITPERFECT output nothing but the original samples. For
 * anything else the track goes on without sound, on the monotonic clock. Call it with the anchor up to date. */
static void mp_update_rate_mute_locked_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    bool mute = p->audio_output_bitperfect ? !mp_rate_is_1_(p) : p->playback_rate < 0.5f || p->playback_rate > 2.0f;
    if (p->audio_stream.id == 0u || mute == p->audio_muted_for_rate) return;
    p->audio_muted_for_rate = mute;
    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE, p->anchor_content_ns, LNV_OK, mute,
                           LNV_MEDIA_HW_FALLBACK_NONE,
                           !mute ? "audio restored" :
                           p->audio_output_bitperfect ? "bitperfect output" : "rate outside [0.5, 2.0]");
    /* The stream stopped where the sound went off; bring it to where the track is now. */
    if (!mute && p->audio_phase != MP_AUDIO_DONE && !p->audio_restart) {
        mp_post_seek_locked_(p, p->anchor_content_ns, LNV_MEDIA_SEEK_EXACT, false);
    }
#else
    (void)p;
#endif
}

/* Set the stream up for the current rate, volume and mute state. */
static void mp_audio_apply_settings_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioStretchParams sp;
    if (p->audio_stream.id == 0u) return;
    (void)lnv_audio_stream_set_muted(p->audio_output, p->audio_stream, p->user_muted);
    if (p->audio_muted_for_rate || p->audio_output_bitperfect) return;

    /* The stretcher holds about 0.15 s of the sound, which would be lost with it. Back at 1x it stays until the stream
     * is reset: see set_rate. A source that cannot seek keeps it. */
    if (p->audio_stretch_dsp.id == 0u && !mp_rate_is_1_(p)) {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        dd.kind = LNV_AUDIO_DSP_STRETCH;
        dd.stream = p->audio_stream;
        (void)lnv_audio_dsp_create(p->audio_output, &dd, &p->audio_stretch_dsp);
    }
    if (p->audio_stretch_dsp.id != 0u) {
        memset(&sp, 0, sizeof(sp));
        sp.tempo = mp_rate_is_1_(p) ? 1.0f : p->playback_rate;
        (void)lnv_audio_dsp_set_stretch(p->audio_output, p->audio_stretch_dsp, &sp);
    }
    (void)lnv_audio_stream_set_gain(p->audio_output, p->audio_stream, p->volume);
#else
    (void)p;
#endif
}

static LnvResult mp_audio_open_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioStream stream = {0u};
    LnvResult r;

    mp_audio_destroy_owner_(p);
    if (p->source == NULL || p->audio_output == NULL || p->audio_track_index == UINT32_MAX ||
        p->audio_track_index >= p->source->track_count) {
        return LNV_OK;
    }

    r = mp_audio_open_decoder_(p, p->audio_output_bitperfect, &p->audio_dec);
    if (r == LNV_OK) {
        p->audio_spec = p->audio_dec->output_spec;
        r = mp_audio_make_stream_(p, p->audio_output, p->audio_bus, p->audio_output_bitperfect, &p->audio_spec, &stream);
    }
    if (r != LNV_OK) { mp_audio_destroy_owner_(p); return r; }

    p->audio_frame_pos = 0u;
    p->audio_fed = false;
    p->audio_flushing = false;
    p->audio_flush_since_ns = 0;
    lnv_mutex_lock(&p->mtx);
    mp_audio_use_stream_locked_(p, stream); /* it begins at 0, as the decoder does */
    p->audio_phase = MP_AUDIO_FEEDING;
    p->audio_end_ns = 0;
    p->audio_lap_ns = 0;
    p->audio_reset_ns = 0;
    mp_update_rate_mute_locked_(p);
    lnv_mutex_unlock(&p->mtx);
    mp_audio_apply_settings_owner_(p);
    return LNV_OK;
#else
    (void)p;
    return LNV_OK;
#endif
}

/* An output whose device went away pauses its streams by itself; play() has to undo that. So does a seek reset,
 * which starts the stream anew. */
static void mp_audio_forget_pause_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioPosition a;
    memset(&a, 0, sizeof(a));
    if (p->audio_output == NULL || p->audio_stream.id == 0u || p->audio_stream_cmd != LNV_AUDIO_STREAM_PLAYING) return;
    if (lnv_audio_stream_position(p->audio_output, p->audio_stream, &a) == LNV_OK &&
        a.state == LNV_AUDIO_STREAM_PAUSED) {
        p->audio_stream_cmd = LNV_AUDIO_STREAM_PAUSED;
    }
#else
    (void)p;
#endif
}

/* Bring the audio stream in line with the player: carry out a seek reset the worker asked for, then make the
 * stream run exactly while the player plays. This is the only place that starts or pauses the stream. Every
 * owner-thread entry point ends here, so a command the full command ring refused is sent again by the next one. */
static void mp_audio_service_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    bool reset;
    int64_t reset_ns;
    uint32_t seq;
    LnvAudioStreamState want;
    LnvResult r;

    if (p->audio_output == NULL || p->audio_stream.id == 0u) return;
    lnv_mutex_lock(&p->mtx);
    reset = p->audio_reset_pending;
    reset_ns = p->audio_reset_ns;
    seq = p->audio_reset_seq;
    lnv_mutex_unlock(&p->mtx);

    if (reset) {
        r = lnv_audio_stream_seek_reset(p->audio_output, p->audio_stream, reset_ns);
        if (r == LNV_ERR_BUSY) return;
        /* A reset sets a stream that had ended playing again, whatever it was told before. */
        p->audio_stream_cmd = LNV_AUDIO_STREAM_STOPPED;
        if (mp_rate_is_1_(p) && p->audio_stretch_dsp.id != 0u) { /* the sound it held is dropped anyway */
            lnv_audio_dsp_destroy(p->audio_output, p->audio_stretch_dsp);
            p->audio_stretch_dsp.id = 0u;
        }
        lnv_mutex_lock(&p->mtx);
        if (p->audio_reset_seq == seq) {
            p->audio_reset_pending = false; /* a newer request keeps it pending */
        }
        if (r != LNV_OK) mp_fail_locked_(p, r, "audio seek reset failed");
        lnv_cond_broadcast(&p->cv_worker);
        lnv_mutex_unlock(&p->mtx);
    }

    lnv_mutex_lock(&p->mtx);
    want = (p->state == LNV_MEDIA_PLAYER_PLAYING && mp_audio_is_master_locked_(p) && !p->audio_restart)
               ? LNV_AUDIO_STREAM_PLAYING : LNV_AUDIO_STREAM_PAUSED;
    lnv_mutex_unlock(&p->mtx);
    if (want == p->audio_stream_cmd) return;
    r = want == LNV_AUDIO_STREAM_PLAYING ? lnv_audio_stream_play(p->audio_output, p->audio_stream)
                                         : lnv_audio_stream_pause(p->audio_output, p->audio_stream);
    if (r == LNV_OK) p->audio_stream_cmd = want;
#else
    (void)p;
#endif
}

/* ---- Worker Step (runs on [media-worker] OR synchronously inside step_manual) --------------- */

/* Asked by the video decoder while it decodes what will not be shown, on the worker. A newer seek ends the one that is
 * running, but not two of them in a row: while a slider is dragged there has to be a picture now and then. */
static bool mp_video_gives_up_(void *user)
{
    LnvMediaPlayer *p = (LnvMediaPlayer *)user;
    bool stop;
    lnv_mutex_lock(&p->mtx);
    stop = p->worker_stop || (p->seek_pending && !(p->seek_running && p->seek_given_up));
    lnv_mutex_unlock(&p->mtx);
    return stop;
}

#if defined(LNV_HAS_AUDIO)
static uint64_t mp_audio_ns_to_frame_(const LnvMediaPlayer *p, int64_t ns)
{
    if (ns <= 0) return 0u; /* a negative number has no value as an unsigned one */
    return (uint64_t)(((double)ns * (double)p->audio_spec.sample_rate) / 1e9 + 0.5);
}

static int64_t mp_audio_frame_to_ns_(const LnvMediaPlayer *p, uint64_t frame)
{
    uint64_t ns = 0u;
    if (!lnv_media_mul_div_u64_(frame, 1000000000ULL, p->audio_spec.sample_rate, &ns)) return INT64_MAX;
    return ns > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)ns;
}
#endif

#if defined(LNV_HAS_AUDIO)
/* Take the audio decoder to `*io_ns`, or as near as it gets. `*out_sound_left` = there is something to hear from there. */
static LnvResult mp_worker_place_audio_(LnvMediaPlayer *p, int64_t *io_ns, bool *out_sound_left)
{
    const LnvMediaAudioTrackInfo *track = &p->source->track;
    bool seekable = mp_seekable_(p);
    uint64_t frame = mp_audio_ns_to_frame_(p, *io_ns);
    LnvResult r;

    /* At its end the track has nothing to deliver, and not every decoder can be placed there. */
    *out_sound_left = !seekable || track->duration_ns <= 0 ||
                      (*io_ns < track->duration_ns &&
                       (track->total_frames == 0u || frame < lnv_media_out_frames_(p->audio_dec, track->total_frames)));
    if (!seekable) {
        /* Go forward by decoding; what is behind the decoder already is lost. */
        uint32_t got = 1u;
        while (p->audio_frame_pos < frame && got > 0u) {
            uint64_t left = frame - p->audio_frame_pos;
            r = lnv_media_audio_decoder_read_frames(
                p->audio_dec, p->audio_pcm_buf,
                left < LNV_MP_AUDIO_CHUNK_FRAMES ? (uint32_t)left : LNV_MP_AUDIO_CHUNK_FRAMES, &got);
            if (r != LNV_OK) return r;
            p->audio_frame_pos += got;
        }
        *io_ns = mp_audio_frame_to_ns_(p, p->audio_frame_pos);
    } else if (*out_sound_left) {
        r = lnv_media_audio_decoder_seek(p->audio_dec, frame, LNV_MEDIA_SEEK_EXACT, &frame);
        if (r != LNV_OK) return r;
        p->audio_frame_pos = frame;
    }
    p->audio_fed = false;
    p->audio_flush_since_ns = 0;
    return LNV_OK;
}
#endif

/* The decoder is at `at_ns` now: ask the owner to start the stream there, if there is one. */
static void mp_audio_placed_locked_(LnvMediaPlayer *p, int64_t at_ns, bool sound_left)
{
    p->audio_phase = sound_left && !p->needs_reopen ? MP_AUDIO_FEEDING : MP_AUDIO_DONE;
    p->audio_tail_ns = 0;
    p->audio_lap_ns = 0;
    p->audio_restart = false;
#if defined(LNV_HAS_AUDIO)
    p->audio_reset_pending = p->audio_stream.id != 0u;
#endif
    p->audio_reset_ns = at_ns;
    p->audio_reset_seq++;
}

static LnvResult mp_worker_exec_seek_(LnvMediaPlayer *p, int64_t target_ns, LnvMediaSeekMode mode, bool announce,
                                      uint32_t seq)
{
    bool seekable = mp_seekable_(p); /* only the player's own requests get here without it */
    int64_t landed_ns = target_ns;
    LnvMediaSeekMode dec_mode = (mode == LNV_MEDIA_SEEK_SCRUB) ? LNV_MEDIA_SEEK_FAST : mode;
    LnvMediaVideoFrame *first_frame = NULL;
    bool video_timed_out = false;
    bool sound_left = false;
    LnvResult r = LNV_OK;

    if (p->video_dec != NULL && seekable) {
        int64_t frame_ns = target_ns;
        r = lnv_media_video_decoder_seek_worker_(p->video_dec, target_ns, dec_mode, &frame_ns);
        if (r != LNV_OK) return r;
        r = lnv_media_video_decoder_read_frame_worker_(p->video_dec, &first_frame);
        if (r == LNV_ERR_TIMEOUT) {
            video_timed_out = true;
            first_frame = NULL;
            r = LNV_OK;
        }
        if (r != LNV_OK) return r;
        if (first_frame != NULL) frame_ns = first_frame->info.pts_ns;
        /* An exact seek past the last frame gets that frame: it stays on screen, but time and sound are at the
         * target. So they are if the pictures begin later than that. */
        if (dec_mode == LNV_MEDIA_SEEK_FAST || frame_ns > target_ns) landed_ns = frame_ns;
        if (landed_ns > target_ns && frame_ns <= lnv_media_video_first_ns_(p->video_dec)) landed_ns = target_ns;
    }

#if defined(LNV_HAS_AUDIO)
    if (p->audio_dec != NULL) {
        r = mp_worker_place_audio_(p, &landed_ns, &sound_left);
        if (r != LNV_OK) {
            if (first_frame != NULL) lnv_media_video_frame_release(first_frame);
            return r;
        }
    }
#endif

    lnv_mutex_lock(&p->mtx);
    if (p->audio_dec != NULL) mp_audio_placed_locked_(p, landed_ns, sound_left);
    if (seekable) {
        mp_video_q_clear_locked_(p);
        p->video_eof = (p->video_dec == NULL || (!video_timed_out && first_frame == NULL));
        p->video_end_ns = 0;
        mp_video_forget_locked_(p);
        p->late_streak = 0u;
        if (first_frame != NULL) {
            (void)mp_video_q_push_locked_(p, first_frame);
        }
    }
    p->seek_running = false;
    p->seek_given_up = false;
    if (p->seek_seq == seq) mp_set_anchor_locked_(p, landed_ns); /* else a newer call has set its own position */
    p->generation++;
    if (!p->first_frame_emitted && first_frame != NULL) {
        p->first_frame_emitted = true;
        mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_FIRST_FRAME_READY, landed_ns, LNV_OK, false,
                               LNV_MEDIA_HW_FALLBACK_NONE, NULL);
    }
    if (announce) {
        mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_SEEK_COMPLETED, landed_ns, LNV_OK, false,
                               LNV_MEDIA_HW_FALLBACK_NONE, NULL);
    }
    lnv_mutex_unlock(&p->mtx);
    if (mp_is_owner_(p)) mp_audio_service_owner_(p); /* no need to wait for the owner's next call */
    return LNV_OK;
}

#if defined(LNV_HAS_AUDIO)
/* See audio_restart. The pictures go on as they are. */
static LnvResult mp_worker_restart_audio_(LnvMediaPlayer *p)
{
    bool due, moved, sound_left = false;
    int64_t at_ns, anchor_ns;
    LnvResult r;

    lnv_mutex_lock(&p->mtx);
    do {
        due = p->audio_restart && p->audio_phase != MP_AUDIO_DONE && !p->seek_pending;
        anchor_ns = p->anchor_content_ns;
        at_ns = due && mp_audio_is_silent_locked_(p) ? mp_clock_locked_(p, 0).content_ns : anchor_ns;
        lnv_mutex_unlock(&p->mtx);
        if (!due) return LNV_OK;

        r = mp_worker_place_audio_(p, &at_ns, &sound_left);
        if (r != LNV_OK) return r;

        lnv_mutex_lock(&p->mtx);
        /* The sound may have come back meanwhile. Then it begins where the clock was at that moment. */
        moved = !p->seek_pending && !mp_audio_is_silent_locked_(p) && p->anchor_content_ns != anchor_ns;
    } while (moved);
    mp_audio_placed_locked_(p, at_ns, sound_left);
    /* Meanwhile a seek may have set a position of its own. And without sound the clock did not wait. */
    if (!p->seek_pending && !mp_audio_is_silent_locked_(p)) mp_set_anchor_locked_(p, at_ns);
    lnv_mutex_unlock(&p->mtx);
    if (mp_is_owner_(p)) mp_audio_service_owner_(p);
    return LNV_OK;
}

/* Whether the worker may write into the stream: it is in line with the decoder, and no reset will discard it. */
static bool mp_audio_accepts_locked_(const LnvMediaPlayer *p)
{
    return p->audio_stream.id != 0u && !p->audio_restart && !p->audio_reset_pending;
}

static LnvResult mp_worker_pump_audio_(LnvMediaPlayer *p, uint32_t max_audio_frames)
{
    uint32_t remaining = max_audio_frames;
    int64_t clock_ns = 0;
    bool feeding;
    bool silent;
    p->audio_flushing = false;
    if (p->audio_dec == NULL) return LNV_OK;
    lnv_mutex_lock(&p->mtx);
    /* Without sound the decoder keeps up with the clock and its output is dropped. That finds the end of the track,
     * whatever duration was declared, and a stream that cannot seek is in place for later. */
    silent = mp_audio_is_silent_locked_(p);
    feeding = p->audio_phase == MP_AUDIO_FEEDING &&
              (silent ? !p->audio_restart && !p->audio_reset_pending : mp_audio_accepts_locked_(p));
    if (silent) clock_ns = mp_clock_locked_(p, 0).content_ns;
    p->audio_flushing = feeding && !silent && !p->audio_fed && (p->flags & LNV_MEDIA_PLAYER_MANUAL) == 0u &&
                        lnv_media_wait_for_flush_(&p->audio_flush_since_ns,
                                                  lnv_audio_stream_writable_frames(p->audio_output, p->audio_stream),
                                                  p->audio_ring_frames);
    lnv_mutex_unlock(&p->mtx);
    if (p->audio_flushing) return LNV_OK;
    while (feeding && remaining > 0u) {
        uint32_t req = 0u;
        uint32_t got = 0u;
        LnvResult r;
        if (silent) {
            uint64_t due = mp_audio_ns_to_frame_(p, clock_ns);
            if (due <= p->audio_frame_pos) break;
            due -= p->audio_frame_pos;
            req = due < UINT32_MAX ? (uint32_t)due : UINT32_MAX;
        } else {
            lnv_mutex_lock(&p->mtx);
            if (mp_audio_accepts_locked_(p)) req = lnv_audio_stream_writable_frames(p->audio_output, p->audio_stream);
            lnv_mutex_unlock(&p->mtx);
            if (req == 0u) break;
        }
        if (req > remaining) req = remaining;
        if (req > LNV_MP_AUDIO_CHUNK_FRAMES) req = LNV_MP_AUDIO_CHUNK_FRAMES;
        r = lnv_media_audio_decoder_read_frames(p->audio_dec, p->audio_pcm_buf, req, &got);
        if (r != LNV_OK) return r;
        /* The owner may have changed the stream since the last look. Then this piece is dropped: the decoder has to go
         * back anyway, and if it cannot, more is lost than this. */
        if (got == 0u) {
            bool again = mp_loops_in_place_(p) && p->audio_frame_pos > 0u;
            lnv_mutex_lock(&p->mtx);
            if (!again && mp_audio_accepts_locked_(p)) (void)lnv_audio_stream_mark_eos(p->audio_output, p->audio_stream);
            p->audio_end_ns = mp_audio_frame_to_ns_(p, p->audio_frame_pos);
            if (!again && p->audio_phase == MP_AUDIO_FEEDING) { /* a stream that got nothing has nothing to play out */
                p->audio_phase = (p->audio_fed || silent) ? MP_AUDIO_DRAINING : MP_AUDIO_DONE;
            }
            clock_ns -= p->audio_end_ns; /* counts from the next round on */
            lnv_mutex_unlock(&p->mtx);
            if (!again) break;
            r = lnv_media_audio_decoder_seek(p->audio_dec, 0u, LNV_MEDIA_SEEK_EXACT, NULL);
            if (r != LNV_OK) return r;
            p->audio_frame_pos = 0u;
            continue;
        }
        if (!silent) {
            lnv_mutex_lock(&p->mtx);
            if (mp_audio_accepts_locked_(p)) {
                (void)lnv_audio_stream_write_pcm(p->audio_output, p->audio_stream, p->audio_pcm_buf, got, NULL);
                p->audio_fed = true;
            }
            lnv_mutex_unlock(&p->mtx);
        }
        p->audio_frame_pos += got;
        remaining -= got;
    }
    return LNV_OK;
}
#endif

static bool mp_video_wanted_locked_(const LnvMediaPlayer *p)
{
    return p->video_dec != NULL && !p->video_eof && p->video_q_count < p->video_q_cap &&
           p->state != LNV_MEDIA_PLAYER_IDLE && p->state != LNV_MEDIA_PLAYER_DEVICE_LOST &&
           p->state != LNV_MEDIA_PLAYER_ERROR && p->state != LNV_MEDIA_PLAYER_ENDED;
}

/* Whether to decode now, and if `out_key_ns` is not below 0, after a jump to the key frame there. A decoder that is too
 * slow for the rate goes from key frame to key frame, and only forward: it rests until the next one is due. What comes
 * after the last one is decoded, or the clip would never be over. */
static bool mp_video_next_locked_(LnvMediaPlayer *p, int64_t *out_key_ns)
{
    int64_t now_ns;
    *out_key_ns = -1;
    if (p->seek_pending || p->worker_stop || !mp_video_wanted_locked_(p)) return false;
    if (!p->keyframe_fallback || p->state != LNV_MEDIA_PLAYER_PLAYING || !(p->playback_rate > 2.0f)) return true;
    now_ns = mp_clock_locked_(p, 0).content_ns;
    if (now_ns < p->key_ns || now_ns >= p->next_key_ns) {
        p->key_ns = lnv_media_video_key_frame_before_(p->video_dec, now_ns, &p->next_key_ns);
    }
    if (p->key_ns <= p->video_dec_ns) return p->next_key_ns == INT64_MAX;
    *out_key_ns = p->key_ns;
    return true;
}

/* States in which the worker leaves everything alone, a pending seek too. */
static bool mp_worker_idle_locked_(const LnvMediaPlayer *p)
{
    return p->state == LNV_MEDIA_PLAYER_IDLE || p->state == LNV_MEDIA_PLAYER_DEVICE_LOST ||
           p->state == LNV_MEDIA_PLAYER_ERROR;
}

/* Time until the pending seek may run: a drag asks for more of them than a decoder can do. */
static int64_t mp_seek_delay_locked_(const LnvMediaPlayer *p)
{
    int64_t left;
    if (p->seek_mode != LNV_MEDIA_SEEK_SCRUB) return 0;
    left = p->scrub_last_exec_ns + p->scrub_throttle_ns - lnv_time_now_ns();
    return left > 0 ? left : 0;
}

static LnvResult mp_worker_step_once_(LnvMediaPlayer *p, uint32_t max_video_frames,
                                      uint32_t max_audio_frames, bool *out_did_work)
{
    bool do_seek = false;
    bool idle;
    bool announce = false;
    int64_t seek_target = 0;
    uint32_t seek_seq = 0u;
    LnvMediaSeekMode seek_mode = LNV_MEDIA_SEEK_EXACT;
    uint32_t v_decoded = 0u;
    bool did_work = false;
    LnvResult r = LNV_OK;

    if (out_did_work != NULL) *out_did_work = false;

    /* 1. Check pending async seek (with SCRUB throttling). */
    lnv_mutex_lock(&p->mtx);
    idle = mp_worker_idle_locked_(p);
    if (p->seek_pending && !idle && mp_seek_delay_locked_(p) == 0) {
        do_seek = true;
        seek_target = p->seek_target_ns;
        seek_seq = p->seek_seq;
        seek_mode = p->seek_mode;
        announce = p->seek_announce;
        p->seek_pending = false;
        p->seek_announce = false;
        p->seek_running = true;
        if (seek_mode == LNV_MEDIA_SEEK_SCRUB) {
            p->scrub_last_exec_ns = lnv_time_now_ns();
        }
    }
    lnv_mutex_unlock(&p->mtx);
    if (idle) return LNV_OK;

    if (do_seek) {
        did_work = true;
        r = mp_worker_exec_seek_(p, seek_target, seek_mode, announce, seek_seq);
        if (r == LNV_ERR_CANCELLED) { /* the newer one is next, or this one again after a change of tracks */
            lnv_mutex_lock(&p->mtx);
            p->seek_running = false;
            p->seek_given_up = p->seek_pending;
            p->seek_pending = true;
            p->seek_announce = p->seek_announce || announce;
            lnv_mutex_unlock(&p->mtx);
            if (out_did_work != NULL) *out_did_work = true;
            return LNV_OK;
        }
        if (r != LNV_OK) {
            lnv_mutex_lock(&p->mtx);
            p->seek_running = false;
            mp_fail_locked_(p, r, "seek failed");
            lnv_mutex_unlock(&p->mtx);
            return r;
        }
    }

    /* 2. Pump audio frames. */
#if defined(LNV_HAS_AUDIO)
    if (max_audio_frames > 0u) {
        r = mp_worker_restart_audio_(p);
        if (r == LNV_OK) r = mp_worker_pump_audio_(p, max_audio_frames);
        if (r != LNV_OK) {
            lnv_mutex_lock(&p->mtx);
            mp_fail_locked_(p, r, "audio decode failed");
            lnv_mutex_unlock(&p->mtx);
            return r;
        }
    }
#else
    (void)max_audio_frames;
#endif

    /* 3. Decode video frames into bounded video_q. */
    while (v_decoded < max_video_frames && p->video_dec != NULL) {
        bool can_decode;
        int64_t key_ns = -1;

        lnv_mutex_lock(&p->mtx);
        can_decode = mp_video_next_locked_(p, &key_ns);
        lnv_mutex_unlock(&p->mtx);

        if (!can_decode) break;

        if (key_ns >= 0) {
            (void)lnv_media_video_decoder_seek_worker_(p->video_dec, key_ns, LNV_MEDIA_SEEK_FAST, NULL);
        }

        {
            LnvMediaVideoFrame *f = NULL;
            r = lnv_media_video_decoder_read_frame_worker_(p->video_dec, &f);
            if (r == LNV_ERR_TIMEOUT || r == LNV_ERR_CANCELLED) {
                /* No frame produced this iteration (cancelled: there is a seek to do); keep state and go on later. */
                break;
            }
            if (r != LNV_OK) {
                lnv_mutex_lock(&p->mtx);
                if (r != LNV_ERR_DEVICE_LOST) mp_fail_locked_(p, r, "video decode failed");
                lnv_mutex_unlock(&p->mtx);
                return r;
            }
            did_work = true;
            v_decoded++;

            if (f == NULL) {
                /* Frames may still wait in the queue: mp_check_end_locked_ decides when the clip is over. */
                lnv_mutex_lock(&p->mtx);
                p->video_eof = true;
                lnv_mutex_unlock(&p->mtx);
                break;
            }

            lnv_mutex_lock(&p->mtx);
            if (key_ns > p->video_dec_ns) p->video_dec_ns = key_ns;
            /* The frames before one that was due at the owner's last look will never be shown. */
            if (!p->seek_pending && f->info.pts_ns <= p->video_seen_ns) mp_video_q_clear_locked_(p);
            if (p->seek_pending || p->worker_stop || p->video_q_count >= p->video_q_cap) {
                lnv_mutex_unlock(&p->mtx);
                lnv_media_video_frame_release(f);
                break;
            }
            (void)mp_video_q_push_locked_(p, f);
            if (!p->first_frame_emitted) {
                p->first_frame_emitted = true;
                mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_FIRST_FRAME_READY, f->info.pts_ns, LNV_OK, false,
                                       LNV_MEDIA_HW_FALLBACK_NONE, NULL);
            }
            lnv_mutex_unlock(&p->mtx);
        }
    }

    if (out_did_work != NULL) *out_did_work = did_work;
    return LNV_OK;
}

static void mp_worker_thread_fn_(void *user)
{
    LnvMediaPlayer *p = (LnvMediaPlayer *)user;
    for (;;) {
        bool stop = false;
        bool did_work = false;
        int64_t wait_ns = 10000000LL; /* 10 ms */
        int64_t key_ns;
        LnvResult r;

        lnv_mutex_lock(&p->mtx);
        stop = p->worker_stop;
        lnv_mutex_unlock(&p->mtx);
        if (stop) break;

        /* Fill the stream in every turn: a fixed amount per wait falls behind at 192 kHz or at 2x. */
        r = mp_worker_step_once_(p, 1u, UINT32_MAX, &did_work);
        if (!did_work) {
            bool due;
            lnv_mutex_lock(&p->mtx);
            /* Look again under the lock, so that a broadcast in between is not lost. */
            due = r == LNV_OK && mp_video_next_locked_(p, &key_ns);
            if (p->audio_flushing) wait_ns = LNV_MEDIA_FLUSH_POLL_MS * 1000000LL;
            if (p->seek_pending && !mp_worker_idle_locked_(p)) {
                int64_t delay_ns = mp_seek_delay_locked_(p);
                if (delay_ns < wait_ns) wait_ns = delay_ns;
                due = delay_ns == 0;
            }
            if (!p->worker_stop && !due) (void)lnv_cond_wait_timeout(&p->cv_worker, &p->mtx, wait_ns);
            lnv_mutex_unlock(&p->mtx);
        }
    }
}

/* With mtx held the worker does nothing before it is released. */
static LnvResult mp_worker_start_(LnvMediaPlayer *p)
{
    LnvResult r;
    if ((p->flags & LNV_MEDIA_PLAYER_MANUAL) != 0u || p->worker_running) return LNV_OK;
    r = lnv_thread_create(p->alloc, mp_worker_thread_fn_, p, "media-worker", &p->worker);
    if (r == LNV_OK) p->worker_running = true;
    return r;
}

/* `closing`: also get a worker that waits for the network out of its read. A cancelled reader need not work again,
 * so this is not for a pause of the worker after which the source stays in use. */
static void mp_worker_stop_and_join_(LnvMediaPlayer *p, bool closing)
{
    if (!p->worker_running) return;
    lnv_mutex_lock(&p->mtx);
    p->worker_stop = true;
    lnv_cond_broadcast(&p->cv_worker);
    lnv_mutex_unlock(&p->mtx);
    if (closing) lnv_mr_cancel_(&p->source->reader);
    lnv_thread_join(p->worker);
    p->worker = NULL;
    p->worker_running = false;
    lnv_mutex_lock(&p->mtx);
    p->worker_stop = false; /* the owner may decode now, on its own thread */
    lnv_mutex_unlock(&p->mtx);
}

/* ---- Video Decoder Open Helper -------------------------------------------------------------- */

static LnvResult mp_open_video_decoder_owner_(LnvMediaPlayer *p)
{
    LnvMediaVideoDecoderDesc vd;
    LnvMediaVideoDecodeInfo di;
    LnvResult r;

    if (p->video_dec != NULL) {
        lnv_media_video_decoder_destroy(p->video_dec);
        p->video_dec = NULL;
    }
    if (p->source == NULL || p->video_track_index == UINT32_MAX ||
        p->video_track_index >= p->source->video_track_count) {
        return LNV_OK;
    }

    vd = lnv_media_video_decoder_desc_default();
    vd.track_index = p->video_track_index;
    vd.gpu = p->gpu;
    vd.prefer_hardware = ((p->flags & LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO) == 0u) && (p->gpu != NULL);
    vd.allow_software_fallback = true;

    r = lnv_media_video_decoder_create_for_player_(p->source, &vd, &p->video_dec);
    if (r != LNV_OK) return r;
    p->video_dec->give_up = mp_video_gives_up_;
    p->video_dec->give_up_user = p;

    if (lnv_media_video_decoder_info(p->video_dec, &di) == LNV_OK) {
        if (vd.prefer_hardware && !di.hardware_active &&
            di.fallback_reason != LNV_MEDIA_HW_FALLBACK_NONE) {
            lnv_mutex_lock(&p->mtx);
            mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW, p->anchor_content_ns, LNV_OK,
                                   true, di.fallback_reason, di.detail);
            lnv_mutex_unlock(&p->mtx);
        }
    }
    return LNV_OK;
}

/* ==== Public API Implementation (RFC-0019 §5.2) ============================================== */

LnvResult lnv_media_player_create(LnvContext *ctx, const LnvMediaPlayerDesc *desc,
                                  LnvMediaPlayer **out_player)
{
    const LnvAllocator *alloc;
    LnvMediaPlayer *p;
    LnvMediaPlayerDesc d;
    LnvResult r;
    bool bitperfect;

    if (out_player != NULL) *out_player = NULL;
    if (ctx == NULL || out_player == NULL) return LNV_ERR_INVALID_ARGUMENT;

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    if (desc != NULL) {
        size_t copy_sz;
        if (desc->size < offsetof(LnvMediaPlayerDesc, flags) + sizeof(LnvMediaPlayerFlags)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        copy_sz = desc->size < sizeof(d) ? (size_t)desc->size : sizeof(d);
        memcpy(&d, desc, copy_sz);
        d.size = (uint32_t)sizeof(d);
    }

    if (d.gpu != NULL) {
#if defined(LNV_HAS_GPU)
        LnvContext *gctx = lnv_gpu_device_context(d.gpu);
        if (gctx != NULL && lnv_context_owner_thread(gctx) != lnv_thread_current_id()) {
            return LNV_ERR_WRONG_THREAD;
        }
        if (lnv_gpu_device_is_lost(d.gpu)) {
            return LNV_ERR_DEVICE_LOST;
        }
#else
        return LNV_ERR_UNSUPPORTED;
#endif
    }
    r = mp_output_check_(d.audio_output, &d.audio_bus, &bitperfect);
    if (r != LNV_OK) return r;

    alloc = lnv_context_allocator(ctx);
    p = (LnvMediaPlayer *)lnv_alloc(alloc, sizeof(*p), LNV_ALIGNOF(LnvMediaPlayer));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(p, 0, sizeof(*p));

    if (lnv_mutex_init(&p->mtx) != LNV_OK) {
        lnv_free(alloc, p, sizeof(*p), LNV_ALIGNOF(LnvMediaPlayer));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (lnv_cond_init(&p->cv_worker) != LNV_OK) {
        lnv_mutex_destroy(&p->mtx);
        lnv_free(alloc, p, sizeof(*p), LNV_ALIGNOF(LnvMediaPlayer));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    p->ctx = ctx;
    p->alloc = alloc;
    p->owner_tid = lnv_thread_current_id();
    p->gpu = d.gpu;
    p->audio_output = d.audio_output;
    p->audio_bus = d.audio_bus;
    p->audio_output_bitperfect = bitperfect;
    p->flags = d.flags;
    p->packet_queue_max_bytes = d.packet_queue_max_bytes != 0u ? d.packet_queue_max_bytes : LNV_MP_DEFAULT_PKT_BYTES;
    p->packet_queue_max_ns = d.packet_queue_max_ns > 0 ? d.packet_queue_max_ns : LNV_MP_DEFAULT_PKT_NS;
    if (d.video_frame_queue_count == 0u) p->video_q_cap = LNV_MP_DEFAULT_VIDEO_Q;
    else if (d.video_frame_queue_count < 2u) p->video_q_cap = 2u;
    else if (d.video_frame_queue_count > LNV_MP_MAX_VIDEO_Q) p->video_q_cap = LNV_MP_MAX_VIDEO_Q;
    else p->video_q_cap = d.video_frame_queue_count;
    p->scrub_throttle_ns = d.scrub_throttle_ns > 0 ? d.scrub_throttle_ns : LNV_MP_DEFAULT_SCRUB_NS;
    p->memory_budget_bytes = d.memory_budget_bytes != 0u ? d.memory_budget_bytes : LNV_MP_DEFAULT_MEM_BUDGET;

    p->video_track_index = UINT32_MAX;
    p->audio_track_index = UINT32_MAX;
    p->state = LNV_MEDIA_PLAYER_IDLE;
    p->playback_rate = 1.0f;
    p->volume = 1.0f;
    p->current_slot = -1;
    p->pres_ring_count = 3u; /* covers frames_in_flight (2) + 1 without stalling */

    lnv_context_object_created(ctx);
    *out_player = p;
    return LNV_OK;
}

void lnv_media_player_destroy(LnvMediaPlayer *player)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    if (player == NULL) return;
    lnv_media_player_close(player);
    ctx = player->ctx;
    alloc = player->alloc;
    lnv_cond_destroy(&player->cv_worker);
    lnv_mutex_destroy(&player->mtx);
    lnv_free(alloc, player, sizeof(*player), LNV_ALIGNOF(LnvMediaPlayer));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_media_player_open(LnvMediaPlayer *player, LnvMediaSource *source)
{
    LnvResult r;
    if (player == NULL || source == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;

    if (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u ||
        lnv_atomic_load_u32(&source->attached_to_player, LNV_ORDER_ACQUIRE) != 0u ||
        source->active_decoder != NULL || source->active_video_decoder != NULL) {
        return LNV_ERR_BUSY;
    }
    if (source->video_track_count == 0u && source->track_count == 0u) {
        return LNV_ERR_INVALID_DATA;
    }

    lnv_media_player_close(player);

    lnv_atomic_store_u32(&source->attached_to_player, 1u, LNV_ORDER_RELEASE);
    player->source = source;
    player->video_track_index = source->video_track_count > 0u ? 0u : UINT32_MAX;
    player->audio_track_index = source->track_count > 0u ? 0u : UINT32_MAX;

    player->duration_ns = 0;
    if (source->video_track_count > 0u && source->video_tracks != NULL) {
        player->duration_ns = source->video_tracks[0].duration_ns;
    }
    if (source->track_count > 0u && source->track.duration_ns > player->duration_ns) {
        player->duration_ns = source->track.duration_ns;
    }

    player->video_eof = (player->video_track_index == UINT32_MAX);
    player->last_av_sync_error_ns = 0;

    r = mp_open_video_decoder_owner_(player);
    if (r != LNV_OK) {
        lnv_media_player_close(player);
        return r;
    }
    r = mp_audio_open_owner_(player);
    if (r != LNV_OK) {
        lnv_media_player_close(player);
        return r;
    }

    lnv_mutex_lock(&player->mtx);
    player->generation++;
    mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ENDED); /* they were about the source before */
    mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ERROR);
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_READY, 0);
    lnv_mutex_unlock(&player->mtx);

    r = mp_worker_start_(player);
    if (r != LNV_OK) {
        lnv_media_player_close(player);
        return r;
    }
    return LNV_OK;
}

void lnv_media_player_close(LnvMediaPlayer *player)
{
    if (player == NULL) return;
    mp_worker_stop_and_join_(player, true);
    mp_pres_ring_destroy_all_(player);
    mp_audio_destroy_owner_(player);
    if (player->video_dec != NULL) {
        lnv_media_video_decoder_destroy(player->video_dec);
        player->video_dec = NULL;
    }

    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    player->seek_pending = false;
    player->seek_announce = false;
    player->seek_given_up = false;
    player->first_frame_emitted = false;
    player->needs_reopen = false;
    player->video_eof = false;
    player->video_end_ns = 0;
    mp_video_forget_locked_(player);
    player->keyframe_fallback = false;
    player->late_streak = 0u;
    player->anchor_content_ns = 0;
    player->anchor_host_ns = 0;
    player->duration_ns = 0;
    player->video_track_index = UINT32_MAX;
    player->audio_track_index = UINT32_MAX;
    player->audio_muted_for_rate = false;
    if (player->state != LNV_MEDIA_PLAYER_IDLE) {
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_IDLE, 0);
    }
    lnv_mutex_unlock(&player->mtx);

    if (player->source != NULL) {
        lnv_atomic_store_u32(&player->source->attached_to_player, 0u, LNV_ORDER_RELEASE);
        player->source = NULL;
    }
}

LnvResult lnv_media_player_set_audio_output(LnvMediaPlayer *player, LnvAudioOutput *output, LnvAudioBus bus)
{
    LnvMediaPlayer *p = player;
    LnvResult r;
    bool bitperfect;
    if (p == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(p)) return LNV_ERR_WRONG_THREAD;
    r = mp_output_check_(output, &bus, &bitperfect);
    if (r != LNV_OK) return r;
    if (output == p->audio_output && bus.id == p->audio_bus.id) return LNV_OK;
    if (bitperfect && p->volume != 1.0f) return LNV_ERR_PRECONDITION; /* a quiet player must not get loud */
#if defined(LNV_HAS_AUDIO)
    {
        LnvAudioOutput *old_output = p->audio_output;
        LnvAudioStream old_stream = p->audio_stream, stream = {0u};
        LnvAudioDsp old_dsp = p->audio_stretch_dsp;
        LnvMediaAudioDecoder *old_dec = p->audio_dec, *dec = NULL;
        bool was_running = false;

        /* First the new stream: if the output does not take it, nothing has happened. The mixer takes the samples of any
         * decoder, a BITPERFECT output only those of the file. */
        if (output != NULL && p->source != NULL && p->audio_track_index < p->source->track_count) {
            const LnvAudioSpec *native = &p->source->track.native_spec;
            LnvAudioSpec spec = p->audio_spec;
            bool reopen = old_dec == NULL || (bitperfect && spec.format != native->format);
            if (reopen && !p->source->reader.is_seekable) return LNV_ERR_UNSUPPORTED; /* it would begin at the start */
            if (reopen && old_dec != NULL) {
                LnvMediaAudioDecoderDesc ad = mp_audio_decoder_desc_(p, bitperfect);
                r = lnv_media_negotiate_spec_(p->ctx, native, &ad, &spec);
                if (r != LNV_OK) return r;
                spec.channels = p->audio_spec.channels; /* the header need not be right, the decoder is */
                spec.sample_rate = p->audio_spec.sample_rate;
            }
            if (old_dec != NULL) { /* else no sound has to go on after an error, and the new decoder is asked first */
                r = mp_audio_make_stream_(p, output, bus, bitperfect, &spec, &stream);
                if (r != LNV_OK) return r;
            }
            if (reopen) {
                int64_t reader_at;
                was_running = p->worker_running;
                mp_worker_stop_and_join_(p, false);
                reader_at = mp_reader_go_(p, 0, LNV_MEDIA_SEEK_CUR);
                r = mp_audio_open_decoder_(p, bitperfect, &dec);
                if (r == LNV_OK && (stream.id == 0u || !mp_same_format_(&dec->output_spec, &spec))) {
                    lnv_audio_stream_destroy(output, stream);
                    stream.id = 0u;
                    r = mp_audio_make_stream_(p, output, bus, bitperfect, &dec->output_spec, &stream);
                }
                if (r != LNV_OK) {
                    mp_audio_drop_decoder_(p, dec, old_dec, reader_at);
                    dec = NULL;
                }
            }
        }

        /* The worker uses the stream under this lock only. After it nobody but this function knows the old one. */
        lnv_mutex_lock(&p->mtx);
        if (was_running) {
            LnvResult wr = mp_worker_start_(p);
            if (wr != LNV_OK) mp_fail_locked_(p, wr, "media worker start failed");
            if (r == LNV_OK) r = wr;
        }
        if (r == LNV_OK) {
            mp_set_anchor_locked_(p, mp_clock_locked_(p, 0).content_ns); /* what is heard now */
            p->audio_output = output;
            p->audio_bus = bus;
            p->audio_output_bitperfect = bitperfect;
            mp_audio_use_stream_locked_(p, stream);
            if (dec != NULL) {
                p->audio_dec = dec;
                p->audio_spec = dec->output_spec;
                p->audio_frame_pos = 0u;
                if (old_dec == NULL) {
                    p->audio_phase = MP_AUDIO_FEEDING;
                    p->audio_end_ns = 0;
                    p->audio_lap_ns = 0;
                }
            }
            p->audio_restart = stream.id != 0u;
            mp_update_rate_mute_locked_(p);
            lnv_cond_broadcast(&p->cv_worker);
        }
        lnv_mutex_unlock(&p->mtx);

        if (r != LNV_OK) {
            if (dec != NULL) mp_audio_drop_decoder_(p, dec, old_dec, -1); /* no worker: nothing reads any more */
            lnv_audio_stream_destroy(output, stream);
            return r;
        }
        lnv_audio_dsp_destroy(old_output, old_dsp);
        lnv_audio_stream_destroy(old_output, old_stream);
        if (dec != NULL) lnv_media_audio_decoder_destroy(old_dec);
        mp_audio_apply_settings_owner_(p);
        mp_audio_service_owner_(p);
    }
#endif
    return LNV_OK;
}

/* Tracks change while the worker is stopped. The clock is read first, because it may go with the stream. */
static bool mp_begin_track_change_(LnvMediaPlayer *p)
{
    bool was_running = p->worker_running;
    mp_worker_stop_and_join_(p, false);
    lnv_mutex_lock(&p->mtx);
    mp_set_anchor_locked_(p, mp_clock_locked_(p, 0).content_ns);
    lnv_mutex_unlock(&p->mtx);
    return was_running;
}

/* A new decoder starts at the beginning of the file. True: `*out` is the answer. */
static bool mp_track_change_refused_(const LnvMediaPlayer *p, uint32_t track_index, bool same_open, LnvResult *out)
{
    if (track_index == UINT32_MAX || p->source->reader.is_seekable) return false;
    *out = same_open ? LNV_OK : LNV_ERR_UNSUPPORTED;
    return true;
}

/* `opened` = the new track has a decoder, which is still at the start: take it to where the other one is. */
static LnvResult mp_end_track_change_(LnvMediaPlayer *p, bool was_running, LnvResult r, bool opened,
                                      const char *detail)
{
    lnv_mutex_lock(&p->mtx);
    p->generation++;
    if (r != LNV_OK && p->video_dec == NULL && p->audio_dec == NULL) {
        mp_fail_locked_(p, r, detail);
    } else if (opened) {
        mp_post_seek_locked_(p, p->anchor_content_ns, LNV_MEDIA_SEEK_EXACT, false);
    }
    lnv_mutex_unlock(&p->mtx);

    if (was_running) {
        LnvResult wr = mp_worker_start_(p);
        if (wr != LNV_OK) {
            lnv_mutex_lock(&p->mtx);
            mp_fail_locked_(p, wr, "media worker start failed");
            lnv_mutex_unlock(&p->mtx);
            if (r == LNV_OK) r = wr;
        }
    }
    mp_audio_service_owner_(p);
    return r;
}

LnvResult lnv_media_player_select_video_track(LnvMediaPlayer *player, uint32_t track_index)
{
    LnvResult r;
    bool was_running;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;
    if (track_index != UINT32_MAX && track_index >= player->source->video_track_count) {
        return LNV_ERR_NOT_FOUND;
    }

    if (mp_track_change_refused_(player, track_index,
                                 track_index == player->video_track_index && player->video_dec != NULL, &r)) {
        return r;
    }

    was_running = mp_begin_track_change_(player);
    player->video_track_index = track_index;
    r = mp_open_video_decoder_owner_(player);
    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    player->video_eof = (player->video_dec == NULL);
    player->video_end_ns = 0;
    mp_video_forget_locked_(player);
    lnv_mutex_unlock(&player->mtx);
    return mp_end_track_change_(player, was_running, r, player->video_dec != NULL, "video track open failed");
}

LnvResult lnv_media_player_select_audio_track(LnvMediaPlayer *player, uint32_t track_index)
{
    LnvResult r;
    bool was_running;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;
    if (track_index != UINT32_MAX && track_index >= player->source->track_count) {
        return LNV_ERR_NOT_FOUND;
    }

    if (mp_track_change_refused_(player, track_index,
                                 track_index == player->audio_track_index && player->audio_dec != NULL, &r)) {
        return r;
    }

    was_running = mp_begin_track_change_(player);
    player->audio_track_index = track_index;
    r = mp_audio_open_owner_(player);
    return mp_end_track_change_(player, was_running, r, player->audio_dec != NULL, "audio track open failed");
}

LnvResult lnv_media_player_set_subtitle_track(LnvMediaPlayer *player,
                                              const LnvMediaSubtitleTrack *track)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    player->subtitle_track = track;
    return LNV_OK;
}

LnvResult lnv_media_player_play(LnvMediaPlayer *player)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;

    lnv_mutex_lock(&player->mtx);
    if (player->state == LNV_MEDIA_PLAYER_IDLE ||
        player->state == LNV_MEDIA_PLAYER_DEVICE_LOST || player->state == LNV_MEDIA_PLAYER_ERROR) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_ERR_PRECONDITION;
    }
    if (player->needs_reopen || (player->state == LNV_MEDIA_PLAYER_ENDED && !mp_seekable_(player)) ||
        (player->video_dec == NULL && player->audio_dec == NULL &&
         (player->video_track_index != UINT32_MAX ||
          (player->audio_track_index != UINT32_MAX && player->audio_output != NULL)))) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_ERR_UNSUPPORTED;
    }
    if (player->state != LNV_MEDIA_PLAYER_PLAYING) {
        if (player->state == LNV_MEDIA_PLAYER_ENDED) {
            mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ENDED);
            mp_post_seek_locked_(player, 0, LNV_MEDIA_SEEK_FAST, false);
        } else {
            mp_set_anchor_locked_(player, player->anchor_content_ns);
        }
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PLAYING, player->anchor_content_ns);
        lnv_cond_broadcast(&player->cv_worker);
    }
    lnv_mutex_unlock(&player->mtx);
    mp_audio_forget_pause_owner_(player);
    mp_audio_service_owner_(player);
    return LNV_OK;
}

LnvResult lnv_media_player_pause(LnvMediaPlayer *player)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;

    lnv_mutex_lock(&player->mtx);
    if (player->state == LNV_MEDIA_PLAYER_IDLE) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_ERR_PRECONDITION;
    }
    if (player->state == LNV_MEDIA_PLAYER_PLAYING) {
        mp_set_anchor_locked_(player, mp_clock_locked_(player, 0).content_ns);
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PAUSED, player->anchor_content_ns);
    }
    lnv_mutex_unlock(&player->mtx);
    mp_audio_service_owner_(player);
    return LNV_OK;
}

LnvResult lnv_media_player_stop(LnvMediaPlayer *player)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;

    lnv_mutex_lock(&player->mtx);
    if (player->state == LNV_MEDIA_PLAYER_IDLE || player->state == LNV_MEDIA_PLAYER_DEVICE_LOST) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_ERR_PRECONDITION;
    }
    mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ENDED);
    if (mp_seekable_(player)) {
        mp_post_seek_locked_(player, 0, LNV_MEDIA_SEEK_FAST, false);
    } else if (player->state != LNV_MEDIA_PLAYER_READY) { /* READY: nothing has been played yet */
        player->needs_reopen = true;
        player->seek_pending = false;
        player->seek_seq++;
        player->audio_phase = MP_AUDIO_DONE; /* the worker has nothing more to do */
        player->video_eof = true;
        mp_video_q_clear_locked_(player);
        mp_set_anchor_locked_(player, 0);
        player->generation++;
    }
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_READY, 0);
    lnv_mutex_unlock(&player->mtx);
    mp_audio_service_owner_(player);
    return LNV_OK;
}

LnvResult lnv_media_player_seek(LnvMediaPlayer *player, int64_t target_ns, LnvMediaSeekMode mode)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (mode != LNV_MEDIA_SEEK_EXACT && mode != LNV_MEDIA_SEEK_FAST && mode != LNV_MEDIA_SEEK_SCRUB) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (player->source == NULL) return LNV_ERR_PRECONDITION;

    lnv_mutex_lock(&player->mtx);
    if (player->state == LNV_MEDIA_PLAYER_IDLE || player->state == LNV_MEDIA_PLAYER_DEVICE_LOST ||
        player->state == LNV_MEDIA_PLAYER_ERROR) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_ERR_PRECONDITION;
    }
    if (!mp_seekable_(player)) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_ERR_UNSUPPORTED;
    }
    if (target_ns < 0) target_ns = 0;
    if (player->duration_ns > 0 && target_ns > player->duration_ns) target_ns = player->duration_ns;
    mp_post_seek_locked_(player, target_ns, mode, true);
    if (player->state == LNV_MEDIA_PLAYER_ENDED) {
        mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ENDED);
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PAUSED, target_ns);
    }
    lnv_mutex_unlock(&player->mtx);
    return LNV_OK;
}

LnvResult lnv_media_player_set_rate(LnvMediaPlayer *player, float rate)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (!(rate >= 0.25f && rate <= 4.0f)) return LNV_ERR_INVALID_ARGUMENT;

    lnv_mutex_lock(&player->mtx);
    mp_set_anchor_locked_(player, mp_clock_locked_(player, 0).content_ns);
    player->playback_rate = rate;
    if (rate <= 2.0f && player->keyframe_fallback) {
        player->keyframe_fallback = false;
        player->late_streak = 0u;
        mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_KEYFRAME_FALLBACK, player->anchor_content_ns, LNV_OK,
                               false, LNV_MEDIA_HW_FALLBACK_NONE, "rate <= 2.0x");
    }
    mp_update_rate_mute_locked_(player);
#if defined(LNV_HAS_AUDIO)
    if (mp_rate_is_1_(player) && player->audio_stretch_dsp.id != 0u && mp_seekable_(player) && !player->seek_pending &&
        player->audio_phase != MP_AUDIO_DONE) {
        /* What the stretcher holds is decoded again, and the reset takes it off: it would change the sound also at 1x,
         * and it takes a hundred times as long as playing without it. */
        player->audio_restart = true;
        lnv_cond_broadcast(&player->cv_worker);
    }
#endif
    lnv_mutex_unlock(&player->mtx);

    mp_audio_apply_settings_owner_(player);
    mp_audio_service_owner_(player);
    return LNV_OK;
}

LnvResult lnv_media_player_set_volume(LnvMediaPlayer *player, float gain)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (!(gain >= 0.0f) || isinf(gain) || isnan(gain)) return LNV_ERR_INVALID_ARGUMENT;
    if (player->audio_output_bitperfect && gain != 1.0f) return LNV_ERR_PRECONDITION;
    player->volume = gain;
#if defined(LNV_HAS_AUDIO)
    if (player->audio_stream.id != 0u) {
        (void)lnv_audio_stream_set_gain(player->audio_output, player->audio_stream, gain);
    }
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_set_muted(LnvMediaPlayer *player, bool muted)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    player->user_muted = muted;
#if defined(LNV_HAS_AUDIO)
    if (player->audio_stream.id != 0u) {
        (void)lnv_audio_stream_set_muted(player->audio_output, player->audio_stream, muted);
    }
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_position(const LnvMediaPlayer *player, LnvMediaPosition *out_pos)
{
    LnvMediaPlayer *mp = (LnvMediaPlayer *)(uintptr_t)player;
    MpClock_ now;

    if (player == NULL || out_pos == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    mp_audio_service_owner_(mp);

    memset(out_pos, 0, sizeof(*out_pos));
    lnv_mutex_lock(&mp->mtx);
    now = mp_update_locked_(mp);
    out_pos->content_ns = now.content_ns;
    if (player->duration_ns > 0 && out_pos->content_ns > player->duration_ns) {
        out_pos->content_ns = player->duration_ns; /* a progress bar must not run past its end */
    }
    out_pos->host_time_ns = now.host_ns;
    out_pos->duration_ns = player->duration_ns;
    out_pos->generation = player->generation;
    out_pos->playback_rate = mp_clock_stands_locked_(player) ? 0.0f : player->playback_rate;
    out_pos->clock_source = now.source;
    out_pos->av_sync_error_ns = player->last_av_sync_error_ns;
    out_pos->state = player->state;
    lnv_mutex_unlock(&mp->mtx);
    return LNV_OK;
}

LnvMediaVideoDecoder *lnv_media_player_video_decoder_for_test_(LnvMediaPlayer *player)
{
    return (player != NULL) ? player->video_dec : NULL;
}

bool lnv_media_player_poll_event(LnvMediaPlayer *player, LnvMediaPlayerEvent *out_event)
{
    bool has = false;
    if (player == NULL || out_event == NULL) return false;
    if (!mp_is_owner_(player)) return false;
    mp_audio_service_owner_(player);

    lnv_mutex_lock(&player->mtx);
    (void)mp_update_locked_(player);
    if (player->ev_count > 0u) {
        *out_event = player->events[player->ev_head];
        player->ev_head = (player->ev_head + 1u) % LNV_MP_EVENT_CAP;
        player->ev_count--;
        has = true;
    }
    lnv_mutex_unlock(&player->mtx);
    return has;
}

LnvResult lnv_media_player_acquire_frame(LnvMediaPlayer *player, int64_t t_present_ns,
                                         LnvMediaPresentedFrame *out_frame)
{
    int64_t target_content_ns;
    LnvMediaVideoFrame *chosen = NULL;
    uint32_t cur_gen = 0u;

    if (player == NULL || out_frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    memset(out_frame, 0, sizeof(*out_frame));
    mp_audio_service_owner_(player);

#if defined(LNV_HAS_GPU)
    if (player->gpu != NULL && lnv_gpu_device_is_lost(player->gpu)) {
        return LNV_ERR_DEVICE_LOST;
    }
#endif

    /* Select the newest frame in video_q whose pts_ns <= target_content_ns (or first frame if none presented yet). */
    lnv_mutex_lock(&player->mtx);
    if (player->state == LNV_MEDIA_PLAYER_IDLE || player->state == LNV_MEDIA_PLAYER_DEVICE_LOST) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_OK;
    }
    target_content_ns = mp_clock_locked_(player, t_present_ns).content_ns;
    cur_gen = player->generation;

    while (player->video_q_count > 0u) {
        LnvMediaVideoFrame *head = mp_video_q_peek_locked_(player);
        bool take = false;
        if (chosen == NULL &&
            (!player->current_presented.has_frame || player->current_presented.generation != cur_gen)) {
            take = true;
        } else if ((player->state == LNV_MEDIA_PLAYER_PLAYING || player->state == LNV_MEDIA_PLAYER_ENDED) &&
                   head->info.pts_ns <= target_content_ns) {
            take = true;
        }
        if (!take) break;

        if (chosen != NULL) {
            lnv_media_video_frame_release(chosen);
        }
        chosen = mp_video_q_pop_locked_(player);

        /* If not yet presenting, stop after taking the initial/post-seek frame. */
        if (!player->current_presented.has_frame || player->current_presented.generation != cur_gen) {
            if (player->state != LNV_MEDIA_PLAYER_PLAYING) break;
        }
    }

    if (chosen != NULL) {
        int64_t fdur = chosen->info.duration_ns > 0 ? chosen->info.duration_ns : 33333333LL;
        int64_t sync_err = chosen->info.pts_ns - target_content_ns;
        player->last_av_sync_error_ns = sync_err;

        /* Keyframe fallback heuristic when rate > 2.0x and consistently lagging > 2 frame periods (RFC-0019 §5.3.1). */
        if (player->state == LNV_MEDIA_PLAYER_PLAYING && player->playback_rate > 2.0f) {
            if (-sync_err > fdur * 2LL) {
                player->late_streak++;
                if (player->late_streak >= 2u && !player->keyframe_fallback) {
                    player->keyframe_fallback = true;
                    mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_KEYFRAME_FALLBACK, target_content_ns, LNV_OK,
                                           true, LNV_MEDIA_HW_FALLBACK_NONE, "rate > 2x decode lag");
                }
            } else if (player->keyframe_fallback) {
                player->late_streak = 0u;
                player->keyframe_fallback = false;
                mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_KEYFRAME_FALLBACK, target_content_ns, LNV_OK,
                                       false, LNV_MEDIA_HW_FALLBACK_NONE, "caught up");
            } else {
                player->late_streak = 0u;
            }
        }
    }
    mp_check_end_locked_(player, target_content_ns);
    lnv_cond_broadcast(&player->cv_worker);
    lnv_mutex_unlock(&player->mtx);

    if (chosen == NULL) {
        /* Steady-state reuse across high-refresh display vblanks: zero upload/copy, zero allocation. */
        *out_frame = player->current_presented;
        out_frame->changed = false;
        return LNV_OK;
    }

    /* New frame selected: upload/copy to an idle GPU presentation ring slot on [owner-thread]. */
    {
        LnvMediaVideoFrameInfo fi = chosen->info;
        LnvMediaPresentedFrame pf;
        memset(&pf, 0, sizeof(pf));
        pf.has_frame = true;
        pf.changed = true;
        pf.zero_copy = fi.is_gpu_backed;
        pf.pts_ns = fi.pts_ns;
        pf.duration_ns = fi.duration_ns;
        pf.generation = cur_gen;
        pf.display_width = fi.display_width > 0u ? fi.display_width : fi.width;
        pf.display_height = fi.display_height > 0u ? fi.display_height : fi.height;

#if defined(LNV_HAS_GPU)
        if (player->gpu != NULL) {
            uint64_t completed = lnv_gpu_completed_frame(player->gpu);
            uint64_t cur_gpu_frame = lnv_gpu_current_frame(player->gpu);
            uint32_t chosen_slot = 0u;
            bool found = false;
            uint32_t i;
            LnvResult r;

            for (i = 0u; i < player->pres_ring_count; ++i) {
                uint32_t cand = (player->pres_cursor + i) % player->pres_ring_count;
                if (player->pres_ring[cand].last_used_frame <= completed) {
                    chosen_slot = cand;
                    found = true;
                    break;
                }
            }
            /* Grow up to LNV_MP_PRES_RING_MAX rather than clobbering an in-flight GPU slot (KI-140). */
            if (!found && player->pres_ring_count < LNV_MP_PRES_RING_MAX) {
                chosen_slot = player->pres_ring_count++;
                found = true;
            }
            if (!found) {
                /* All ring slots are still referenced by submitted GPU frames: drop this frame
                 * and retain current_presented without touching any in-flight GPU texture. */
                lnv_media_video_frame_release(chosen);
                *out_frame = player->current_presented;
                out_frame->changed = false;
                return LNV_OK;
            }

            r = mp_pres_slot_upload_or_copy_(player, &player->pres_ring[chosen_slot], chosen, &fi);
            if (r != LNV_OK) {
                lnv_media_video_frame_release(chosen);
                return r;
            }
            player->pres_ring[chosen_slot].last_used_frame = cur_gpu_frame;
            player->current_slot = (int32_t)chosen_slot;
            player->pres_cursor = (chosen_slot + 1u) % player->pres_ring_count;

            pf.yuv.size = (uint32_t)sizeof(pf.yuv);
            pf.yuv.planes[0] = player->pres_ring[chosen_slot].planes[0];
            pf.yuv.planes[1] = player->pres_ring[chosen_slot].planes[1];
            pf.yuv.planes[2] = player->pres_ring[chosen_slot].planes[2];
            pf.yuv.plane_count = player->pres_ring[chosen_slot].plane_count;
            pf.yuv.layout = fi.layout;
            pf.yuv.color_space = fi.color_space;
            pf.yuv.width = fi.width;
            pf.yuv.height = fi.height;
        }
#endif

        pf.frame_serial = ++player->frame_serial;
        if (player->current_frame != NULL) {
            lnv_media_video_frame_release(player->current_frame);
        }
        player->current_frame = chosen;
        player->current_presented = pf;
        *out_frame = pf;
        return LNV_OK;
    }
}

LnvResult lnv_media_player_active_subtitles(const LnvMediaPlayer *player, int64_t t_present_ns,
                                            LnvMediaSubtitleCue *out_cues, uint32_t max_cues,
                                            uint32_t *out_count)
{
    LnvMediaPlayer *mp = (LnvMediaPlayer *)(uintptr_t)player;
    int64_t cns;
    const LnvMediaSubtitleTrack *track;

    if (player == NULL || out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (max_cues > 0u && out_cues == NULL) return LNV_ERR_INVALID_ARGUMENT;

    *out_count = 0u;
    track = player->subtitle_track;
    if (track == NULL) return LNV_OK;

    lnv_mutex_lock(&mp->mtx);
    cns = mp_clock_locked_(mp, t_present_ns).content_ns;
    lnv_mutex_unlock(&mp->mtx);
    return lnv_media_subtitle_query(track, cns, out_cues, max_cues, out_count);
}

LnvResult lnv_media_player_on_device_lost(LnvMediaPlayer *player)
{
    int64_t cns;

    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;

    if (player->state == LNV_MEDIA_PLAYER_DEVICE_LOST) return LNV_OK; /* told twice: keep the state to come back to */

    lnv_mutex_lock(&player->mtx);
    cns = mp_clock_locked_(player, 0).content_ns;
    player->resume_pts_ns = cns;
    player->resume_state = player->state;
    if (player->state == LNV_MEDIA_PLAYER_BUFFERING) {
        player->resume_state = LNV_MEDIA_PLAYER_PLAYING;
    } else if (player->state != LNV_MEDIA_PLAYER_PLAYING && player->state != LNV_MEDIA_PLAYER_ENDED) {
        player->resume_state = LNV_MEDIA_PLAYER_PAUSED;
    }
    mp_set_anchor_locked_(player, cns);
    lnv_mutex_unlock(&player->mtx);

    /* Synchronously halt worker thread before touching any GPU / DXVA object (RFC-0019 §5.3.3). */
    mp_worker_stop_and_join_(player, false);

    /* Destroy all GPU presentation textures and GPU-bound video decoder before lnv_gpu_device_recover. */
    mp_pres_ring_destroy_all_(player);
    if (player->video_dec != NULL) {
        lnv_media_video_decoder_destroy(player->video_dec);
        player->video_dec = NULL;
    }

    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    player->seek_pending = false;
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_DEVICE_LOST, cns);
    mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_DEVICE_LOST_PAUSED, cns, LNV_OK, true,
                           LNV_MEDIA_HW_FALLBACK_NONE, "GPU device lost");
    lnv_mutex_unlock(&player->mtx);
    mp_audio_service_owner_(player);
    return LNV_OK;
}

LnvResult lnv_media_player_on_device_restored(LnvMediaPlayer *player)
{
    LnvResult r;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->state != LNV_MEDIA_PLAYER_DEVICE_LOST) return LNV_ERR_PRECONDITION;

#if defined(LNV_HAS_GPU)
    if (player->gpu != NULL && lnv_gpu_device_is_lost(player->gpu)) {
        return LNV_ERR_DEVICE_LOST;
    }
#endif

    if (player->source == NULL) {
        lnv_mutex_lock(&player->mtx);
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_IDLE, 0);
        lnv_mutex_unlock(&player->mtx);
        return LNV_OK;
    }

    r = mp_open_video_decoder_owner_(player);
    if (r != LNV_OK) return r;

    /* Seek exact to resume_pts_ns and restore playback state (RFC-0019 §5.3.3). A change of the track or the rate in the
     * meantime has asked for a jump to the same place. */
    lnv_mutex_lock(&player->mtx);
    player->seek_pending = false;
    lnv_mutex_unlock(&player->mtx);
    r = mp_worker_exec_seek_(player, player->resume_pts_ns, LNV_MEDIA_SEEK_EXACT, player->seek_announce,
                             player->seek_seq);
    if (r != LNV_OK) return r;

    lnv_mutex_lock(&player->mtx);
    player->seek_announce = false;
    mp_set_state_locked_(player, player->resume_state, player->anchor_content_ns);
    mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, player->anchor_content_ns, LNV_OK, false,
                           LNV_MEDIA_HW_FALLBACK_NONE, "GPU device restored");
    lnv_mutex_unlock(&player->mtx);

    mp_audio_service_owner_(player);
    return mp_worker_start_(player);
}

LnvResult lnv_media_player_trim_memory(LnvMediaPlayer *player)
{
    uint32_t i;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;

    /* Keep at most 1 queued frame under memory pressure. */
    lnv_mutex_lock(&player->mtx);
    while (player->video_q_count > 1u) {
        uint32_t tail = (player->video_q_head + player->video_q_count - 1u) % player->video_q_cap;
        LnvMediaVideoFrame *f = player->video_q[tail];
        player->video_q[tail] = NULL;
        player->video_q_count--;
        lnv_media_video_frame_release(f);
    }
    lnv_mutex_unlock(&player->mtx);

    /* Free idle presentation-ring GPU slots (never free the currently presented slot). */
#if defined(LNV_HAS_GPU)
    if (player->gpu != NULL && !lnv_gpu_device_is_lost(player->gpu)) {
        uint64_t completed = lnv_gpu_completed_frame(player->gpu);
        for (i = 0u; i < LNV_MP_PRES_RING_MAX; ++i) {
            if ((int32_t)i == player->current_slot) continue;
            if (player->pres_ring[i].allocated && player->pres_ring[i].last_used_frame <= completed) {
                mp_pres_slot_release_(player, &player->pres_ring[i]);
            }
        }
    }
#else
    (void)i;
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_step_manual(LnvMediaPlayer *player, uint32_t max_video_frames,
                                       uint32_t max_audio_frames)
{
    LnvMediaPlayerState st;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if ((player->flags & LNV_MEDIA_PLAYER_MANUAL) == 0u) return LNV_ERR_PRECONDITION;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;
    lnv_mutex_lock(&player->mtx);
    st = player->state;
    lnv_mutex_unlock(&player->mtx);
    if (st == LNV_MEDIA_PLAYER_IDLE || st == LNV_MEDIA_PLAYER_DEVICE_LOST) {
        return LNV_ERR_PRECONDITION;
    }
    mp_audio_service_owner_(player);
    return mp_worker_step_once_(player, max_video_frames, max_audio_frames, NULL);
}
