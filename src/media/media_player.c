/*
 * Lunivect Media - Synchronized A/V Media Player Engine (T4-MED-02 PR 3, RFC-0019 §5).
 * SPDX-License-Identifier: MIT
 *
 * Key invariants:
 *   - Owner-thread APIs never perform blocking decoder IO (async seek & worker decode).
 *   - Single [media-worker] thread serializes LnvMediaSource reads across video + audio decoders
 *     and NEVER invokes RHI/GPU commands (RFC-0019 §1.4).
 *   - The next item (RFC-0036) is opened on a thread of its own that ends when that is done, because a slow server must
 *     not keep the worker from feeding the current one. It touches nothing but that item.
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
#define LNV_MP_LEFT_BEHIND_NS_ 1000000000LL          /* so far the pictures may be late before those in between are left out */
#define LNV_MP_DEFAULT_VIDEO_Q    4u
#define LNV_MP_PRES_RING_MAX      4u
#define LNV_MP_EVENT_CAP          64u
#define LNV_MP_DEFAULT_SCRUB_NS   50000000LL   /* 50 ms */
#define LNV_MP_DEFAULT_PKT_BYTES  (64u * 1024u * 1024u)
#define LNV_MP_DEFAULT_PKT_NS     2000000000LL /* 2 s */
#define LNV_MP_DEFAULT_MEM_BUDGET (128u * 1024u * 1024u)
#define LNV_MP_AUDIO_CHUNK_FRAMES 2048u
#define LNV_MP_RELEASES           4u /* sources given back that the application need not have heard of */
#define LNV_MP_ITEMS              (LNV_MP_RELEASES + 2u) /* and the current item and the next one */
#define LNV_MP_PARTS              8u
#define LNV_MP_MAX_GAIN           16.0f
#define LNV_MP_MAX_OVERLAP_NS     30000000000LL
#define LNV_MP_MIN_LOOP_NS        50000000LL
#define LNV_MP_SEAM_MARGIN_NS     50000000LL  /* so long before it happens a seam can still be placed */
#define LNV_MP_CLEAR_MARGIN_NS    100000000LL /* and so long before, the next item can still be taken back */
#define LNV_MP_AHEAD_NS           100000000LL /* the next item is decoded into its own stream from here on */
#define LNV_MP_LEAVE_NS           50000000LL  /* a stream that was stopped fades out before it is destroyed */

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
#elif defined(__ANDROID__) && defined(LNV_HAS_GPU)
    LnvMediaVideoFrame *frame;  /* the GPU reads its memory, and as long as somebody has it, the system does not write there */
#endif
} PresSlot_;

/* How far the sound of the audio track has got. */
typedef enum MpAudioPhase_ {
    MP_AUDIO_DONE = 0, /* nothing more to hear: no audio track, or its last sample has left the speaker */
    MP_AUDIO_FEEDING,  /* the worker decodes the track into the stream */
    MP_AUDIO_DRAINING  /* the decoder is at its end; the stream and the device still hold sound */
} MpAudioPhase_;

/* An audio decoder and where it is. A source has not more than one, because it has one place to read from. */
typedef struct MpDecoder_ {
    LnvMediaAudioDecoder *dec;
    uint64_t              pos;       /* the frame of the source that it gives next; UINT64_MAX: it has to seek first */
    uint8_t              *buf;       /* room for LNV_MP_AUDIO_CHUNK_FRAMES of its frames, also as floats */
    size_t                buf_bytes;
} MpDecoder_;

typedef enum MpRole_ {
    MP_ITEM_FREE = 0,
    MP_ITEM_CURRENT, /* it is heard */
    MP_ITEM_NEXT,    /* it waits, or is in a stream already behind the current one */
    MP_ITEM_LAST,    /* it fades out while the current one is heard */
    MP_ITEM_GONE     /* nothing more is wanted of it: mp_items_tidy_ gives the source back */
} MpRole_;

/* A source that the player has borrowed, and how much of it has gone into the stream (RFC-0036). Everything is guarded by
 * mtx, except that whoever decodes uses `d` outside it: the worker, or while `preparing` the thread of the item. */
typedef struct MpItem_ {
    LnvMediaPlayer *player;
    MpRole_         role;
    LnvMediaSource *source;
    uint64_t        id;
    int64_t         start_ns;     /* the part of the source; all times that the application sees count from here */
    int64_t         end_ns;       /* 0: the end of the source */
    int64_t         duration_ns;  /* of the part, as the file says; 0: not known */
    float           gain;
    int64_t         overlap_ns;   /* fade over from the item before for so long, in time of the output */
    LnvAudioFadeCurve curve;
    MpDecoder_      d;            /* none if there was no output when the item was opened */
    bool            shared;       /* the next item is of the source of the current one, and uses its decoder */
    uint64_t        start_frame;  /* the part in frames of the source, once there is a decoder */
    uint64_t        end_frame;    /* UINT64_MAX: as far as the decoder goes */
    uint64_t        frame_pos;    /* the next frame for the stream */
    bool            eof;          /* the decoder has nothing behind that */
    LnvResult       error;        /* of the decoder, kept until the item is heard */
    bool            ready;        /* the next item can follow */
    int64_t         ready_ns;     /* since then, on the monotonic clock */
    bool            preparing;
    LnvThread      *thread;       /* it prepares, or has done so and is to be joined */
    bool            want_native;  /* for it: the samples as they are in the file, and */
    LnvAudioSpec    want_spec;    /* the format of the current item */
    uint32_t        pre_frames;   /* at the start of `d.buf`: what it has decoded in advance */
    uint32_t        pre_used;
    bool            pre_raw;      /* still as the decoder gave it */
} MpItem_;

/* The sound in a stream lies on one line, which begins anew with every reset of the stream. A part of it is what comes
 * without a jump from one item, or a loop that repeats after `round_frames`. */
typedef struct MpPart_ {
    int64_t  at_ns;         /* where it begins on the line */
    uint64_t at_frame;      /* the same, in frames since `base_ns` of the line */
    int64_t  from_ns;       /* the time of the item there */
    uint64_t round_frames;  /* 0: it does not repeat */
    uint64_t rounds;        /* that the decoder has begun after the first one */
    bool     item;          /* the next item begins here */
} MpPart_;

/* A stream, and what the worker has decoded for it since its last reset. Without an output there is no stream, but the
 * line is the same: the clock runs along it. Guarded by mtx, as far as nothing else is said. */
typedef struct MpLine_ {
    MpItem_             *feed;           /* what is decoded: the current item, or the next one once it follows in the stream.
                                          * On `other`: the next item before it is heard, the last one while it fades out,
                                          * or NULL. A stream without it is to be destroyed */
    LnvAudioSpec         spec;           /* of the decoder. A mixer gets floats, whatever format this is */
    MpAudioPhase_        phase;
    int64_t              end_ns;         /* end of the item in `feed`, once the decoder has been there */
    int64_t              tail_ns;        /* host time the device needs to play out a stream that ended */
    int64_t              base_ns;
    uint64_t             frames;         /* so far, from there */
    MpPart_              parts[LNV_MP_PARTS]; /* the first one is heard */
    uint32_t             part_count;
    uint64_t             rounds_heard;   /* of the first one */
    int64_t              lap_ns;         /* time on the line minus time of the item, for what is heard */
    bool                 eos;            /* the stream has been told that it ends, and takes no more until a reset */
    bool                 fed;            /* it got sound since its last reset (worker) */
    bool                 flushing;       /* it still holds the sound from before the reset (worker) */
    int64_t              flush_since_ns; /* for lnv_media_wait_for_flush_ (worker) */
    uint32_t             ring_frames;    /* room of the empty stream */
    /* A reset that the worker asks for: lnv_audio_stream_seek_reset is owner-thread only, so the owner performs it
     * (mp_audio_service_owner_) and the worker writes nothing until then. `reset_seq` changes on every request. */
    bool                 reset_pending;
    int64_t              reset_ns;       /* content time the stream starts from */
    uint32_t             reset_seq;
#if defined(LNV_HAS_AUDIO)
    LnvAudioStream       stream;
    LnvAudioStreamState  cmd;            /* PLAYING or PAUSED as last sent, STOPPED = neither (owner) */
    LnvAudioDsp          stretch;        /* (owner) */
    /* The rest is for `other` (owner). */
    bool                 placed;         /* the engine knows where the next item begins: */
    uint64_t             seam;           /* at this frame of `line`; UINT64_MAX: behind its last sound */
    uint64_t             plan_end;       /* that came from here: see mp_place_next_locked_ */
    uint64_t             plan_fade;
    bool                 leaving;        /* the stream was stopped */
    int64_t              leaving_ns;     /* at this time of its output */
#endif
} MpLine_;

struct LnvMediaPlayer {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    uint64_t            owner_tid;

    LnvGpuDevice       *gpu;
    LnvAudioOutput     *audio_output;      /* this, the bus and the stream: written by the owner under mtx, because */
    LnvAudioBus         audio_bus;         /* the worker uses the stream, under mtx too, and never waits there */
    bool                audio_output_bitperfect; /* (owner) */
    bool                audio_output_no_stretch; /* BITPERFECT or LOW_LATENCY: rate != 1 mutes audio (KI-356) */
    LnvMediaPlayerFlags flags;
    uint32_t            video_q_cap;
    int64_t             scrub_throttle_ns;
    uint32_t            packet_queue_max_bytes;
    int64_t             packet_queue_max_ns;
    uint32_t            memory_budget_bytes;

    /* Attached borrowed objects */
    MpItem_                      items[LNV_MP_ITEMS];
    MpItem_                     *cur;      /* NULL: nothing is open. Changed by the owner only */
    MpItem_                     *next;
    MpItem_                     *last;     /* the one before `cur`, while it fades out */
    int64_t              last_end_ns;    /* on `line`: there its fade is over */
    MpItem_                     *busy;     /* the worker reads the source of this one at the moment */
    LnvMediaSource              *source;   /* that of `cur`, for the owner */
    const LnvMediaSubtitleTrack *subtitle_track;
    uint32_t                     video_track_index;
    uint32_t                     audio_track_index;
    bool                         video_off;   /* the application wants no pictures (owner) */
    int64_t                      duration_ns; /* of `cur` */

    /* Owned video decoder & audio pipeline */
    LnvMediaVideoDecoder *video_dec;
    bool                  frames_by_cpu; /* the GPU cannot read what the decoder gives: it is asked for memory of the CPU */
    MpLine_               line_slots[2];
    MpLine_              *line;              /* the one that is heard, of these. Changed by the owner only */
    MpLine_              *other;             /* two items of other formats, or that fade over, need two streams */
    bool                  unstretch;         /* take the stretcher off when the last item has faded out (owner) */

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
    bool                  audio_waits;       /* the item is over and the next one is not ready: without sound the clock */
    int64_t               audio_wait_ns;     /* stands here, on the line */
    int64_t               range_start_ns;    /* A and B (set_loop_range); B = 0: none */
    int64_t               range_end_ns;
    bool                  range_in;          /* the decoder, or else the clock, has been before B and will turn there */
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
    bool                  seek_device_lost;  /* seek hit LNV_ERR_DEVICE_LOST; wait for recovery (KI-2181) */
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
        /* The oldest one goes, but never the word that a source is free. There are not more than LNV_MP_RELEASES of these. */
        uint32_t i = 0u;
        while (p->events[(p->ev_head + i) % LNV_MP_EVENT_CAP].type == LNV_MEDIA_EVENT_ITEM_RELEASED) i++;
        for (; i > 0u; --i) p->events[(p->ev_head + i) % LNV_MP_EVENT_CAP] = p->events[(p->ev_head + i - 1u) % LNV_MP_EVENT_CAP];
        p->ev_head = (p->ev_head + 1u) % LNV_MP_EVENT_CAP;
        p->ev_count--;
    }
    idx = (p->ev_head + p->ev_count) % LNV_MP_EVENT_CAP;
    p->events[idx] = *ev;
    p->ev_count++;
}

static void mp_emit_locked_(LnvMediaPlayer *p, LnvMediaPlayerEventType type, uint64_t item_id,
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
    ev.item_id = item_id;
    if (detail != NULL) {
        snprintf(ev.detail, sizeof(ev.detail), "%s", detail);
    }
    mp_push_event_locked_(p, &ev);
}

static void mp_emit_simple_locked_(LnvMediaPlayer *p, LnvMediaPlayerEventType type,
                                   int64_t pos_ns, LnvResult err, bool active,
                                   LnvMediaHwFallbackReason fb, const char *detail)
{
    mp_emit_locked_(p, type, p->cur != NULL ? p->cur->id : 0u, pos_ns, err, active, fb, detail);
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

/* A chained Ogg file can sit on a seekable reader; its decoder still cannot seek. Not for an item that is `preparing`. */
static bool mp_item_seekable_(const MpItem_ *it)
{
    return it->source->reader.is_seekable && ((it->d.dec == NULL && !it->shared) || it->source->track.is_seekable);
}

static bool mp_seekable_(const LnvMediaPlayer *p)
{
    return mp_item_seekable_(p->cur);
}

#if defined(LNV_HAS_AUDIO)
static uint64_t mp_frames_at_(int64_t ns, uint32_t rate)
{
    if (ns <= 0) return 0u; /* a negative number has no value as an unsigned one */
    return (uint64_t)(((double)ns * (double)rate) / 1e9 + 0.5);
}

static uint64_t mp_audio_ns_to_frame_(const LnvMediaPlayer *p, int64_t ns)
{
    return mp_frames_at_(ns, p->line->spec.sample_rate);
}

/* Frames of the current item that the output plays in `ns`. */
static uint64_t mp_frames_in_(const LnvMediaPlayer *p, int64_t ns)
{
    return (uint64_t)((double)ns * (double)p->playback_rate * (double)p->line->spec.sample_rate / 1e9 + 0.5);
}
#endif

static int64_t mp_frame_to_ns_(uint64_t frame, uint32_t rate)
{
    return lnv_media_frames_to_ns_(frame, rate);
}

static int64_t mp_line_frame_to_ns_(const MpLine_ *l, uint64_t frame)
{
    return mp_frame_to_ns_(frame, l->spec.sample_rate);
}

static int64_t mp_audio_frame_to_ns_(const LnvMediaPlayer *p, uint64_t frame)
{
    return mp_line_frame_to_ns_(p->line, frame);
}

static void mp_set_anchor_locked_(LnvMediaPlayer *p, int64_t content_ns)
{
    p->anchor_content_ns = content_ns;
    p->anchor_host_ns = lnv_time_now_ns();
}

/* ---- The line: which item, and which moment of it, is heard ---- */

/* Up to where the line is decoded. */
static int64_t mp_line_ns_locked_(const MpLine_ *l)
{
    return l->base_ns + mp_line_frame_to_ns_(l, l->frames);
}

/* How often a part has started again by then. */
static uint64_t mp_rounds_at_(const LnvMediaPlayer *p, const MpPart_ *part, int64_t line_ns)
{
    uint64_t frames = 0u, rounds;
    if (part->round_frames == 0u || line_ns < part->at_ns) return 0u;
    (void)lnv_media_mul_div_u64_((uint64_t)(line_ns - part->at_ns) + 1u, p->line->spec.sample_rate, 1000000000ULL, &frames);
    rounds = frames / part->round_frames;
    if (rounds > 0u && mp_audio_frame_to_ns_(p, rounds * part->round_frames) > line_ns - part->at_ns) rounds--;
    return rounds;
}

static int64_t mp_part_lap_(const LnvMediaPlayer *p, const MpPart_ *part, uint64_t rounds)
{
    return part->at_ns - part->from_ns + mp_audio_frame_to_ns_(p, rounds * part->round_frames);
}

/* What is heard now is the last round of the loop, as long as no other one is in the stream. */
static void mp_line_unloop_locked_(LnvMediaPlayer *p)
{
    MpPart_ *part = &p->line->parts[0];
    part->at_ns += mp_audio_frame_to_ns_(p, p->line->rounds_heard * part->round_frames);
    part->at_frame += p->line->rounds_heard * part->round_frames;
    part->round_frames = 0u;
    part->rounds = 0u;
    p->line->rounds_heard = 0u;
}

/* Whether the decoder is in another round of the current item than the listener. */
static bool mp_line_round_ahead_locked_(const LnvMediaPlayer *p)
{
    return p->line->parts[0].rounds != p->line->rounds_heard || (p->line->part_count > 1u && !p->line->parts[1].item);
}

/* The clock without sound need not wait for the next item any more. It goes on from where it has stood. */
static void mp_wait_is_over_locked_(LnvMediaPlayer *p);

static void mp_next_drop_locked_(LnvMediaPlayer *p)
{
    if (p->other->feed == p->next) p->other->feed = NULL;
    p->next->role = MP_ITEM_GONE;
    p->next = NULL;
    mp_wait_is_over_locked_(p);
    lnv_cond_broadcast(&p->cv_worker);
}

/* The next item cannot follow. Nothing of it may be on the line. */
static void mp_next_fail_locked_(LnvMediaPlayer *p, LnvResult r, const char *detail)
{
    mp_emit_locked_(p, LNV_MEDIA_EVENT_ITEM_FAILED, p->next->id, p->anchor_content_ns, r, false,
                    LNV_MEDIA_HW_FALLBACK_NONE, detail);
    mp_next_drop_locked_(p);
}

static bool mp_same_format_(const LnvAudioSpec *a, const LnvAudioSpec *b)
{
    return a->format == b->format && a->channels == b->channels && a->sample_rate == b->sample_rate &&
           a->valid_bits == b->valid_bits;
}

static bool mp_source_goes_back_(const LnvMediaSource *source)
{
    return source->reader.is_seekable && source->track.is_seekable;
}

/* The item before is not heard any more. */
static void mp_last_drop_locked_(LnvMediaPlayer *p)
{
    if (p->last == NULL) return;
    p->last->role = MP_ITEM_GONE;
    p->last = NULL;
    p->other->feed = NULL;
    lnv_cond_broadcast(&p->cv_worker);
}

/* Nothing of the item was heard, and its decoder has given nothing but what is still in `d.buf`. */
static bool mp_item_rewinds_(const LnvMediaPlayer *p, const MpItem_ *it)
{
    return it->d.dec != NULL && !it->preparing && p->busy != it && it->pre_frames > 0u && it->d.pos == it->start_frame + it->pre_frames &&
           (it->pre_raw || !p->audio_output_bitperfect);
}

/* The sound of the next item was thrown away: it has to go back to its start. */
static void mp_next_unfeed_locked_(LnvMediaPlayer *p)
{
    MpItem_ *n = p->next;
    const bool rewinds = mp_item_rewinds_(p, n);
    if (p->other->feed == n) p->other->feed = NULL;
    n->eof = false;
    n->error = LNV_OK;
    n->frame_pos = n->start_frame;
    if (rewinds) {
        n->pre_used = 0u;
    } else if (!mp_source_goes_back_(n->source)) {
        mp_next_fail_locked_(p, LNV_ERR_UNSUPPORTED, "its sound was thrown away, and it cannot seek");
    } else if (n->d.dec != NULL) {
        n->ready = false; /* mp_prepare_ takes it back */
    }
}

/* What the stream holds is not to be heard any more, as far as it is of the next item. The end of the current one is where
 * it was. */
static void mp_line_take_back_locked_(LnvMediaPlayer *p)
{
    uint32_t i;
    if (p->line->feed == p->cur) return; /* also if it has a line of its own */
    for (i = 1u; i < p->line->part_count && !p->line->parts[i].item; ++i) {}
    if (i < p->line->part_count) {
        p->line->frames = p->line->parts[i].at_frame;
        p->line->part_count = i;
    }
    p->line->feed = p->cur;
    p->cur->eof = true;
    p->line->phase = MP_AUDIO_FEEDING;
    p->line->tail_ns = 0;
    p->audio_waits = true; /* without sound the clock must not go on past it */
    p->audio_wait_ns = mp_line_ns_locked_(p->line);
}

/* The line begins anew, at `at_ns` of the current item. If the next one was on it, that starts over, too. */
static void mp_line_reset_locked_(LnvMediaPlayer *p, int64_t at_ns)
{
    const bool was_on_it = p->next != NULL && (p->line->feed == p->next || p->other->feed == p->next);
    mp_wait_is_over_locked_(p);
    mp_last_drop_locked_(p);
    memset(&p->line->parts[0], 0, sizeof(p->line->parts[0]));
    p->line->parts[0].at_ns = at_ns;
    p->line->parts[0].from_ns = at_ns;
    p->line->part_count = 1u;
    p->line->rounds_heard = 0u;
    p->line->lap_ns = 0;
    p->line->base_ns = at_ns;
    p->line->frames = 0u;
    p->line->feed = p->cur;
    p->range_in = p->range_end_ns > 0 && at_ns < p->range_end_ns;
    if (was_on_it) mp_next_unfeed_locked_(p);
}

/* The next item is heard: from now on it is the current one. If it has a line of its own, that is the one to go by. */
static void mp_start_next_locked_(LnvMediaPlayer *p, int64_t content_ns);

/* `line_ns` is heard at `host_ns`: go on to the part that is there. Only the owner goes on to another item, because he uses
 * the current one outside the lock. */
static void mp_hear_locked_(LnvMediaPlayer *p, int64_t line_ns, int64_t host_ns)
{
    bool moved = false;
    uint64_t rounds;
    while (p->line->part_count > 1u && line_ns >= p->line->parts[1].at_ns && (!p->line->parts[1].item || mp_is_owner_(p))) {
        const bool item = p->line->parts[1].item;
        p->generation++; /* a part that is followed by another one has no rounds: see mp_end_rounds_locked_ */
        p->line->part_count--;
        memmove(&p->line->parts[0], &p->line->parts[1], sizeof(p->line->parts[0]) * p->line->part_count);
        p->line->rounds_heard = 0u;
        p->line->lap_ns = mp_part_lap_(p, &p->line->parts[0], 0u);
        moved = true;
        if (item) mp_start_next_locked_(p, line_ns - p->line->lap_ns);
    }
    rounds = mp_rounds_at_(p, &p->line->parts[0], line_ns);
    if (rounds > p->line->parts[0].rounds) rounds = p->line->parts[0].rounds;
    if (rounds > p->line->rounds_heard) {
        p->generation += (uint32_t)(rounds - p->line->rounds_heard);
        p->line->rounds_heard = rounds;
        p->line->lap_ns = mp_part_lap_(p, &p->line->parts[0], rounds);
        moved = true;
    }
    if (!moved) return;
    p->anchor_content_ns = line_ns - p->line->lap_ns;
    p->anchor_host_ns = host_ns;
}

/* What will be heard at `line_ns`, as far as the current item goes. Changes nothing. */
static int64_t mp_content_at_locked_(const LnvMediaPlayer *p, int64_t line_ns)
{
    uint32_t i = 0u;
    uint64_t rounds;
    while (i + 1u < p->line->part_count && line_ns >= p->line->parts[i + 1u].at_ns) {
        if (p->line->parts[i + 1u].item) {
            line_ns = p->line->parts[i + 1u].at_ns;
            break;
        }
        ++i;
    }
    if (i == 0u && p->line->parts[0].round_frames == 0u) return line_ns - p->line->lap_ns;
    rounds = mp_rounds_at_(p, &p->line->parts[i], line_ns);
    if (i + 1u < p->line->part_count && rounds > p->line->parts[i].rounds) rounds = p->line->parts[i].rounds;
    return line_ns - mp_part_lap_(p, &p->line->parts[i], rounds);
}

#if defined(LNV_HAS_AUDIO)
/* The line on which the next item begins is not the one of the current item. Not known while its decoder is being opened:
 * that belongs to the thread which does it. */
static bool mp_next_apart_locked_(const LnvMediaPlayer *p)
{
    const MpItem_ *n = p->next;
    if (n == NULL || n->shared || n->preparing || n->d.dec == NULL || p->cur->d.dec == NULL) return false;
    return n->overlap_ns > 0 || n->d.dec->output_spec.sample_rate != p->line->spec.sample_rate ||
           n->d.dec->output_spec.channels != p->line->spec.channels;
}
#endif

/* No output, or a rate it cannot play: the decoder follows the monotonic clock, and what it delivers is dropped. */
static bool mp_audio_is_silent_locked_(const LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    return p->line->stream.id == 0u || p->audio_muted_for_rate;
#else
    (void)p;
    return true;
#endif
}

/* The sound is what the listener judges by, so it drives the clock until its last sample is heard. */
static bool mp_audio_is_master_locked_(const LnvMediaPlayer *p)
{
    return !mp_audio_is_silent_locked_(p) && p->line->phase != MP_AUDIO_DONE;
}

/* From the call of seek() on the position is the target; it runs again when the stream does. */
static bool mp_clock_stands_locked_(const LnvMediaPlayer *p)
{
    return p->state != LNV_MEDIA_PLAYER_PLAYING || p->seek_pending || p->seek_running ||
           ((p->line->reset_pending || p->audio_restart) && mp_audio_is_master_locked_(p));
}

/* The line is thrown away as soon as the worker gets to it. */
static bool mp_line_is_void_(const LnvMediaPlayer *p)
{
    return p->seek_pending || p->seek_running || p->audio_restart;
}

/* Without sound: how far the monotonic clock has got on the line. */
static int64_t mp_silent_line_locked_(const LnvMediaPlayer *p, int64_t host_ns)
{
    int64_t line_ns = p->anchor_content_ns + p->line->lap_ns;
    if (!mp_clock_stands_locked_(p)) line_ns += (int64_t)((double)(host_ns - p->anchor_host_ns) * (double)p->playback_rate);
    return p->audio_waits && line_ns > p->audio_wait_ns ? p->audio_wait_ns : line_ns;
}

#if defined(LNV_HAS_AUDIO)
/* The frame of the line on which the current item ends. False: only its decoder will tell. */
static bool mp_line_end_locked_(const LnvMediaPlayer *p, uint64_t *out_frame)
{
    const MpItem_ *it = p->cur;
    uint64_t end = it->end_frame;
    if (it->d.dec == NULL || p->range_in || p->line->feed != it) return false;
    if (it->eof) {
        end = it->frame_pos;
    } else {
        const uint64_t total = it->source->track.total_frames, frames = total > 0u ? lnv_media_out_frames_(it->d.dec, total) : 0u;
        if (frames > 0u && frames < end) end = frames;
        if (end == UINT64_MAX || end < it->frame_pos) return false;
    }
    *out_frame = p->line->frames + (end - it->frame_pos);
    return true;
}

/* How many of its frames before that the next item is to begin. */
static uint64_t mp_fade_frames_locked_(const LnvMediaPlayer *p)
{
    const MpItem_ *n = p->next;
    int64_t ns = n->overlap_ns;
    if (n->eof && n->frame_pos == n->start_frame) return 0u; /* there is no sound in it, whatever it says */
    /* Not more than half of the next one: so this fade is over before the one behind it can begin, and there are never more
     * than two streams and two decoders. */
    if (n->duration_ns > 0 && (double)ns * (double)p->playback_rate > (double)n->duration_ns / 2.0) {
        ns = (int64_t)((double)n->duration_ns / 2.0 / (double)p->playback_rate);
    }
    return mp_frames_in_(p, ns);
}

/* Without sound: whether the clock is where the next item begins on a line of its own, and since when. If the clock was
 * further already when the item got ready, or jumped there, it begins at once, and nothing of it is left out. */
static bool mp_next_is_due_locked_(const LnvMediaPlayer *p, int64_t line_ns, int64_t *out_seam_ns)
{
    uint64_t end = 0u, fade;
    int64_t soonest_ns;
    if (!mp_next_apart_locked_(p) || !mp_line_end_locked_(p, &end)) return false;
    fade = mp_fade_frames_locked_(p);
    *out_seam_ns = p->line->base_ns + mp_audio_frame_to_ns_(p, end > fade ? end - fade : 0u);
    soonest_ns = mp_silent_line_locked_(p, p->next->ready_ns > p->anchor_host_ns ? p->next->ready_ns : p->anchor_host_ns);
    if (*out_seam_ns < soonest_ns) *out_seam_ns = soonest_ns;
    return line_ns >= *out_seam_ns;
}

/* The next item begins when its own stream does, for the engine puts that at the right frame. */
static void mp_look_ahead_locked_(LnvMediaPlayer *p)
{
    LnvAudioPosition a;
    if (p->next == NULL || p->other->feed != p->next || p->other->stream.id == 0u || mp_audio_is_silent_locked_(p) ||
        !mp_is_owner_(p)) {
        return;
    }
    memset(&a, 0, sizeof(a));
    if (lnv_audio_stream_position(p->audio_output, p->other->stream, &a) != LNV_OK) return;
    if (a.content_ns > 0 || (a.state == LNV_AUDIO_STREAM_ENDED && p->line->phase == MP_AUDIO_DONE)) {
        p->generation++;
        mp_start_next_locked_(p, a.content_ns);
        p->anchor_host_ns = a.host_time_ns;
    }
}
#endif

/* See above. */
static void mp_wait_is_over_locked_(LnvMediaPlayer *p)
{
    if (!p->audio_waits) return;
    if (mp_audio_is_silent_locked_(p) && !mp_clock_stands_locked_(p) &&
        mp_silent_line_locked_(p, lnv_time_now_ns()) >= p->audio_wait_ns) {
        mp_set_anchor_locked_(p, p->audio_wait_ns - p->line->lap_ns);
    }
    p->audio_waits = false;
}

/* After pause() the device still plays what it already has, up to a few hundred ms over Bluetooth. */
static void mp_follow_paused_audio_locked_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioPosition a;
    int64_t content_ns;
    if (!mp_audio_is_master_locked_(p) || p->seek_pending || p->seek_running || p->line->reset_pending ||
        p->audio_restart) {
        return;
    }
    mp_look_ahead_locked_(p);
    memset(&a, 0, sizeof(a));
    if (lnv_audio_stream_position(p->audio_output, p->line->stream, &a) != LNV_OK) return;
    mp_hear_locked_(p, a.content_ns, p->anchor_host_ns);
    content_ns = a.content_ns - p->line->lap_ns;
    if (p->line->phase == MP_AUDIO_DRAINING && p->line->part_count == 1u && content_ns > p->line->end_ns) {
        content_ns = p->line->end_ns;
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

    c.host_ns = lnv_time_now_ns();
    if (p->state == LNV_MEDIA_PLAYER_PAUSED) mp_follow_paused_audio_locked_(p);
#if defined(LNV_HAS_AUDIO)
    else if (!mp_clock_stands_locked_(p)) mp_look_ahead_locked_(p);
#endif
    c.source = mp_audio_is_master_locked_(p) ? LNV_MEDIA_CLOCK_AUDIO : LNV_MEDIA_CLOCK_MONOTONIC;
    if (mp_clock_stands_locked_(p)) {
        if (at_ns > 0) c.host_ns = at_ns;
        c.content_ns = p->anchor_content_ns;
        return c;
    }

    if (c.source == LNV_MEDIA_CLOCK_AUDIO) {
#if defined(LNV_HAS_AUDIO)
        LnvAudioPosition a;
        memset(&a, 0, sizeof(a));
        if (lnv_audio_stream_position(p->audio_output, p->line->stream, &a) == LNV_OK) {
            bool ended = p->line->phase == MP_AUDIO_DRAINING && a.state == LNV_AUDIO_STREAM_ENDED;
            int64_t line_ns = a.content_ns;
            c.host_ns = a.host_time_ns;
            if (!ended) rate = (double)a.playback_rate;
            /* The stream is empty, the device is not. */
            if (ended && p->line->tail_ns == 0) p->line->tail_ns = a.host_time_ns + a.device_latency_ns;
            ended = ended && a.host_time_ns >= p->line->tail_ns;
            if (ended && line_ns < mp_line_ns_locked_(p->line)) line_ns = mp_line_ns_locked_(p->line); /* an item without a frame, too */
            mp_hear_locked_(p, line_ns, a.host_time_ns);
            p->anchor_content_ns = line_ns - p->line->lap_ns;
            p->anchor_host_ns = a.host_time_ns;
            if (ended) {
                p->line->phase = MP_AUDIO_DONE;
                mp_set_anchor_locked_(p, p->line->end_ns);
                c.host_ns = p->anchor_host_ns;
            }
        }
#endif
        c.content_ns = p->anchor_content_ns + (int64_t)((double)(c.host_ns - p->anchor_host_ns) * rate);
        if (at_ns > 0) {
            /* A question about another moment changes nothing: the end, the next round and the next item come when they
             * are heard. */
            c.content_ns = mp_content_at_locked_(p, p->anchor_content_ns + p->line->lap_ns +
                                                        (int64_t)((double)(at_ns - p->anchor_host_ns) * rate));
        }
    } else {
        int64_t line_ns = mp_silent_line_locked_(p, c.host_ns);
#if defined(LNV_HAS_AUDIO)
        int64_t seam_ns = 0;
        if (mp_audio_is_silent_locked_(p) && mp_next_is_due_locked_(p, line_ns, &seam_ns)) {
            /* The owner goes on to it, as soon as he has set its line up. */
            if (mp_is_owner_(p) && p->other->feed == p->next) {
                line_ns -= seam_ns;
                p->generation++;
                mp_start_next_locked_(p, line_ns);
                p->anchor_host_ns = c.host_ns;
            } else {
                line_ns = seam_ns;
            }
        }
#endif
        mp_hear_locked_(p, line_ns, c.host_ns);
        c.content_ns = line_ns - p->line->lap_ns;
        if (p->line->part_count > 1u && line_ns >= p->line->parts[1].at_ns) { /* the worker looks before the owner */
            c.content_ns = p->line->parts[1].at_ns - p->line->lap_ns;
        }
        if (p->line->phase == MP_AUDIO_DRAINING && p->line->part_count == 1u && c.content_ns >= p->line->end_ns) {
            p->line->phase = MP_AUDIO_DONE;
        }
        if (at_ns > 0) c.content_ns = mp_content_at_locked_(p, mp_silent_line_locked_(p, at_ns));
    }
    if (at_ns > 0) c.host_ns = at_ns;
    if (p->line->phase == MP_AUDIO_DRAINING && p->line->tail_ns != 0 && p->line->part_count == 1u &&
        c.content_ns > p->line->end_ns) {
        c.content_ns = p->line->end_ns;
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

/* See above. */
static void mp_start_next_locked_(LnvMediaPlayer *p, int64_t content_ns)
{
    MpItem_ *old = p->cur, *it = p->next;
    if (it->shared) {
        it->d = old->d;
        memset(&old->d, 0, sizeof(old->d));
        it->shared = false;
    }
    old->role = MP_ITEM_GONE;
#if defined(LNV_HAS_AUDIO)
    if (p->other->feed == it) {
        MpLine_ *l = p->line;
        p->line = p->other;
        p->other = l;
        p->line->placed = false;
        if (p->line->seam != UINT64_MAX && !mp_audio_is_silent_locked_(p)) { /* it fades out; see mp_other_service_owner_ */
            old->role = MP_ITEM_LAST;
            p->last = old;
            p->last_end_ns = p->line->base_ns + mp_line_frame_to_ns_(l, p->line->plan_end - p->line->seam);
        } else {
            l->feed = NULL;
        }
        p->audio_waits = false;
    }
#endif
    it->role = MP_ITEM_CURRENT;
    p->cur = it;
    p->next = NULL;
    p->line->feed = it;
    p->source = it->source;
    p->duration_ns = it->duration_ns;
    p->range_start_ns = 0;
    p->range_end_ns = 0;
    p->range_in = false;
    p->anchor_content_ns = content_ns;
    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_ITEM_STARTED, content_ns, LNV_OK, false, LNV_MEDIA_HW_FALLBACK_NONE, NULL);
    if (it->error != LNV_OK) mp_fail_locked_(p, it->error, "audio decode failed");
    lnv_cond_broadcast(&p->cv_worker); /* it gives the old one back */
}

/* The media is over when everything decoded has been heard and its time to be seen has passed. The declared
 * duration does not decide it: it can be missing or wrong. It counts only when no track is decoded at all. */
static void mp_check_end_locked_(LnvMediaPlayer *p, int64_t content_ns, int64_t host_ns)
{
    int64_t end_ns = p->duration_ns;
    if (mp_clock_stands_locked_(p)) return;
    if (p->range_end_ns > 0 && (p->video_dec != NULL || p->cur->d.dec == NULL)) { /* else the decoder turns at B */
        if (content_ns < p->range_end_ns) {
            p->range_in = true;
        } else if (p->range_in) {
            mp_post_seek_locked_(p, p->range_start_ns, LNV_MEDIA_SEEK_EXACT, false);
            return;
        }
    }
    if (p->line->phase != MP_AUDIO_DONE) return;
    if (p->video_dec != NULL &&
        (!p->video_eof || p->video_q_count > 1u || content_ns < p->video_end_ns)) {
        return;
    }
    if (p->next != NULL && p->duration_ns > 0) {
        int64_t over_ns = (int64_t)((double)p->next->overlap_ns * (double)p->playback_rate);
        if (p->next->duration_ns > 0 && over_ns > p->next->duration_ns / 2) over_ns = p->next->duration_ns / 2;
        end_ns = p->duration_ns > over_ns ? p->duration_ns - over_ns : 0;
        if (p->cur->d.dec == NULL) {
            /* A next item queued after duration - overlap starts from 0, never earlier than now (KI-1251). */
            int64_t ready_at = p->next->ready_ns > p->anchor_host_ns ? p->next->ready_ns : p->anchor_host_ns;
            int64_t soonest_ns = mp_silent_line_locked_(p, ready_at) - p->line->lap_ns;
            if (soonest_ns > content_ns) soonest_ns = content_ns;
            if (end_ns < soonest_ns) end_ns = soonest_ns;
        }
    }
    if (p->video_dec == NULL && p->cur->d.dec == NULL && (p->duration_ns <= 0 || content_ns < end_ns)) return;
    if (p->next != NULL) { /* what is decoded goes on to the next item by itself: this is not */
        if (p->cur->d.dec != NULL) return;
        memset(&p->line->parts[1], 0, sizeof(p->line->parts[1]));
        p->line->parts[1].at_ns = end_ns + p->line->lap_ns;
        p->line->parts[1].item = true;
        p->line->part_count = 2u;
        mp_hear_locked_(p, content_ns + p->line->lap_ns, host_ns);
        return;
    }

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
    const MpItem_ *it = p->cur;
    /* Frames nobody fetches must not keep the decoder from getting to the end. Drop what acquire_frame would skip;
     * the worker does the same with what it decodes until the next call. */
    if (!mp_clock_stands_locked_(p)) p->video_seen_ns = c.content_ns;
    while (!mp_clock_stands_locked_(p) && p->video_q_count > 1u &&
           p->video_q[(p->video_q_head + 1u) % p->video_q_cap]->info.pts_ns <= c.content_ns) {
        lnv_media_video_frame_release(mp_video_q_pop_locked_(p));
        lnv_cond_broadcast(&p->cv_worker);
    }
    mp_check_end_locked_(p, c.content_ns, c.host_ns);
    if (mp_clock_stands_locked_(p) || p->cur != it) c.content_ns = p->anchor_content_ns;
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
#  elif defined(__ANDROID__)
    if (slot->frame != NULL) lnv_media_video_frame_release(slot->frame);
    slot->frame = NULL;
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
                uint32_t tex_w, tex_h;
                HRESULT hr;
                LnvResult r;

                if (fi->width == 0u || fi->height == 0u ||
                    fi->width > UINT32_MAX - 1u || fi->height > UINT32_MAX - 1u) {
                    return LNV_ERR_INVALID_ARGUMENT;
                }
                /* D3D11 requires 4:2:0 NV12/P010 textures to have even dimensions (KI-1247); pf.yuv retains fi->width/height. */
                tex_w = (fi->width + 1u) & ~1u;
                tex_h = (fi->height + 1u) & ~1u;

                mp_pres_slot_release_(p, slot);
                memset(&td, 0, sizeof(td));
                td.Width = tex_w;
                td.Height = tex_h;
                td.MipLevels = 1u;
                td.ArraySize = 1u; /* ADR-0008: single-slice transit texture for cross-API / Render2D SRV safety */
                td.Format = dxgi_fmt;
                td.SampleDesc.Count = 1u;
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                hr = ID3D11Device_CreateTexture2D(lnv_gpu_d3d11_device(p->gpu), &td, NULL, &slot->d3d11_transit);
                if (FAILED(hr)) {
                    if (hr == E_OUTOFMEMORY) return LNV_ERR_OUT_OF_MEMORY;
                    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
                        hr == DXGI_ERROR_DEVICE_HUNG) {
                        return LNV_ERR_DEVICE_LOST;
                    }
                    if (hr == E_INVALIDARG) return LNV_ERR_INVALID_ARGUMENT;
                    if (hr == E_NOTIMPL || hr == DXGI_ERROR_UNSUPPORTED) return LNV_ERR_UNSUPPORTED;
                    return LNV_ERR_IO;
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
            LnvMediaVisible_ visible;
            void *ahb = lnv_media_android_frame_ahb_(frame, &visible);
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
            pi.crop_x = visible.x;
            pi.crop_y = visible.y;
            pi.width = visible.width;
            pi.height = visible.height;
            r = lnv_gpu_texture_import_vulkan_ahb_plane(p->gpu, &pi, &slot->planes[0]);
            if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
            pi.plane_index = 1u;
            pi.view_format = uv_fmt;
            pi.debug_name = "media_ahb_uv";
            r = lnv_gpu_texture_import_vulkan_ahb_plane(p->gpu, &pi, &slot->planes[1]);
            if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
            slot->frame = (LnvMediaVideoFrame *)(uintptr_t)frame;
            lnv_media_video_frame_retain(slot->frame);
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

/* Whether the output is BITPERFECT or refuses STRETCH (BITPERFECT / LOW_LATENCY), and `{0}` as its master bus. */
static LnvResult mp_output_check_(LnvAudioOutput *output, LnvAudioBus *io_bus, bool *out_bitperfect,
                                  bool *out_no_stretch)
{
    *out_bitperfect = false;
    *out_no_stretch = false;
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
        *out_no_stretch = ci.mode == LNV_AUDIO_MODE_BITPERFECT || ci.mode == LNV_AUDIO_MODE_LOW_LATENCY;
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
static LnvMediaAudioDecoderDesc mp_audio_decoder_desc_(bool native)
{
    LnvMediaAudioDecoderDesc ad = lnv_media_audio_decoder_desc_default();
    ad.output_format = native ? LNV_AUDIO_FMT_UNKNOWN : LNV_AUDIO_FMT_F32;
    return ad;
}

static void mp_decoder_close_(LnvMediaPlayer *p, MpDecoder_ *d)
{
    if (d->dec != NULL) lnv_media_audio_decoder_destroy(d->dec);
    if (d->buf != NULL) lnv_free(p->alloc, d->buf, d->buf_bytes, 16u);
    memset(d, 0, sizeof(*d));
}

/* A decoder at the start of the track. Nobody else may read the source. */
static LnvResult mp_decoder_open_(LnvMediaPlayer *p, LnvMediaSource *source, bool native, MpDecoder_ *out)
{
    LnvMediaAudioDecoderDesc ad = mp_audio_decoder_desc_(native);
    LnvResult r;
    memset(out, 0, sizeof(*out));
    r = lnv_media_audio_decoder_create_for_player_(source, &ad, &out->dec);
    if (r != LNV_OK) return r;
    /* Its format, not that of the file: HE-AAC with one channel can come out as two. No sample is larger than 4 bytes. */
    out->buf_bytes = (size_t)LNV_MP_AUDIO_CHUNK_FRAMES * out->dec->output_spec.channels * 4u;
    out->buf = (uint8_t *)lnv_alloc(p->alloc, out->buf_bytes, 16u);
    if (out->buf != NULL) return LNV_OK;
    mp_decoder_close_(p, out);
    return LNV_ERR_OUT_OF_MEMORY;
}

/* The worker does not run, but a thread of the decoder for the pictures may still be reading (Media Foundation). */
static int64_t mp_reader_go_(LnvMediaSource *source, int64_t offset, LnvMediaSeekOrigin origin)
{
    int64_t at;
    lnv_mutex_lock(&source->reader.at_mutex);
    at = lnv_mr_seek_(&source->reader, offset, origin);
    lnv_mutex_unlock(&source->reader.at_mutex);
    return at;
}

/* Another decoder for the source of `it`. Only one of them may read at a time, because they share the position in the file:
 * the one in use goes on only after mp_decoder_replaced_not_. The worker must not run. */
static LnvResult mp_decoder_replace_(LnvMediaPlayer *p, MpItem_ *it, bool native, MpDecoder_ *out)
{
    LnvResult r;
    it->source->active_decoder = NULL;
    r = mp_decoder_open_(p, it->source, native, out);
    if (r != LNV_OK) it->source->active_decoder = it->d.dec;
    return r;
}

/* Undo that, also if it failed: the decoder in use goes on reading at `reader_at`. If the reader does not go back there,
 * the decoder is put where it was, as soon as that is possible. */
static void mp_decoder_replaced_not_(LnvMediaPlayer *p, MpItem_ *it, MpDecoder_ *d, int64_t reader_at)
{
    mp_decoder_close_(p, d);
    it->source->active_decoder = it->d.dec;
    if (it->d.dec != NULL && (reader_at < 0 || mp_reader_go_(it->source, reader_at, LNV_MEDIA_SEEK_SET) < 0)) {
        lnv_mutex_lock(&p->mtx);
        it->d.pos = UINT64_MAX;
        if (p->line->phase != MP_AUDIO_DONE) {
            mp_set_anchor_locked_(p, mp_clock_locked_(p, 0).content_ns);
            p->audio_restart = true;
        }
        lnv_mutex_unlock(&p->mtx);
    }
}

/* The part of an item in frames, once there is a decoder and with it a rate. */
static void mp_item_set_frames_(MpItem_ *it, uint32_t rate)
{
    it->start_frame = mp_frames_at_(it->start_ns, rate);
    it->end_frame = it->end_ns > 0 ? mp_frames_at_(it->end_ns, rate) : UINT64_MAX;
    it->frame_pos = it->start_frame;
    it->eof = false;
    it->pre_frames = 0u;
    it->pre_used = 0u;
}

/* What the stream gets of a decoder: floats on a mixer, whatever that gives, so that items of any sample format can follow
 * each other. See mp_to_floats_. */
static LnvAudioSpec mp_stream_spec_(const LnvAudioSpec *decoded, bool bitperfect)
{
    LnvAudioSpec spec = *decoded;
    if (bitperfect) return spec;
    spec.format = LNV_AUDIO_FMT_F32;
    spec.valid_bits = 32u;
    return spec;
}

static LnvResult mp_audio_make_stream_(const LnvMediaPlayer *p, LnvAudioOutput *output, LnvAudioBus bus,
                                       bool bitperfect, const LnvAudioSpec *decoded, LnvAudioStream *out_stream)
{
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    const LnvAudioSpec spec = mp_stream_spec_(decoded, bitperfect);
    sd.source_spec = spec;
    /* The engine knows 16, 24 and 32 bits. The samples begin at the top, so that more of them are just zeros. */
    if (spec.valid_bits > 0u) sd.source_spec.valid_bits = spec.valid_bits <= 16u ? 16u : spec.valid_bits <= 24u ? 24u : 32u;
    sd.bus = bus;
    /* The mixer fades to silence from the gain at the start, which a muted player must not let anybody hear. The
     * volume itself is set with the rest of the settings. */
    sd.initial_gain = bitperfect ? 1.0f : p->user_muted ? 0.0f : p->volume;
    return lnv_audio_stream_create(output, &sd, out_stream);
}

/* `stream` is the one in use from now on; {0} = none. */
static void mp_audio_use_stream_locked_(LnvMediaPlayer *p, LnvAudioStream stream)
{
    p->line->stream = stream;
    p->line->cmd = LNV_AUDIO_STREAM_STOPPED;
    p->line->stretch.id = 0u;
    p->line->ring_frames = stream.id != 0u ? lnv_audio_stream_writable_frames(p->audio_output, stream) : 0u;
    p->line->reset_pending = false; /* that was for the stream before */
    p->audio_restart = false;
    p->line->tail_ns = 0;
    p->line->eos = false;
}
#endif

#if defined(LNV_HAS_AUDIO)
/* Nothing is to be heard of it any more. */
static void mp_other_destroy_locked_(LnvMediaPlayer *p)
{
    MpLine_ *o = p->other;
    lnv_audio_dsp_destroy(p->audio_output, o->stretch);
    lnv_audio_stream_destroy(p->audio_output, o->stream);
    memset(o, 0, sizeof(*o));
}
#endif

static void mp_audio_destroy_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioStream none = {0u}, stream = p->line->stream;
    LnvAudioDsp dsp = p->line->stretch;
    lnv_mutex_lock(&p->mtx);
    mp_audio_use_stream_locked_(p, none);
    p->line->phase = MP_AUDIO_DONE;
    if (p->cur != NULL) mp_line_reset_locked_(p, p->anchor_content_ns);
    mp_last_drop_locked_(p);
    p->other->feed = NULL;
    mp_other_destroy_locked_(p);
    lnv_mutex_unlock(&p->mtx);
    lnv_audio_dsp_destroy(p->audio_output, dsp);
    lnv_audio_stream_destroy(p->audio_output, stream);
    if (p->cur != NULL) mp_decoder_close_(p, &p->cur->d);
#else
    (void)p;
#endif
}

/* The stream can play rates in [0.5, 2] only, and BITPERFECT / LOW_LATENCY outputs do not support STRETCH. For
 * anything else the track goes on without sound, on the monotonic clock. Call it with the anchor up to date. */
static void mp_update_rate_mute_locked_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    bool mute = p->audio_output_no_stretch ? !mp_rate_is_1_(p) : p->playback_rate < 0.5f || p->playback_rate > 2.0f;
    if (p->line->stream.id == 0u || mute == p->audio_muted_for_rate) return;
    p->audio_muted_for_rate = mute;
    if (mute) mp_last_drop_locked_(p); /* the clock without sound knows of one item only */
    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE, p->anchor_content_ns, LNV_OK, mute,
                           LNV_MEDIA_HW_FALLBACK_NONE,
                           !mute ? "audio restored" :
                           p->audio_output_bitperfect ? "bitperfect output" :
                           p->audio_output_no_stretch ? "low-latency output" : "rate outside [0.5, 2.0]");
    /* The stream stopped where the sound went off; bring it to where the track is now. */
    if (!mute && p->line->phase != MP_AUDIO_DONE && !p->audio_restart) {
        mp_post_seek_locked_(p, p->anchor_content_ns, LNV_MEDIA_SEEK_EXACT, false);
    }
#else
    (void)p;
#endif
}

#if defined(LNV_HAS_AUDIO)
static void mp_line_apply_settings_owner_(LnvMediaPlayer *p, MpLine_ *l)
{
    LnvAudioStretchParams sp;
    if (l->stream.id == 0u) return;
    (void)lnv_audio_stream_set_muted(p->audio_output, l->stream, p->user_muted);
    if (p->audio_muted_for_rate || p->audio_output_bitperfect) return;

    /* The stretcher holds about 0.15 s of the sound, which would be lost with it. Back at 1x it stays until the stream
     * is reset: see set_rate. A source that cannot seek keeps it. */
    if (l->stretch.id == 0u && !mp_rate_is_1_(p)) {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        dd.kind = LNV_AUDIO_DSP_STRETCH;
        dd.stream = l->stream;
        (void)lnv_audio_dsp_create(p->audio_output, &dd, &l->stretch);
    }
    if (l->stretch.id != 0u) {
        memset(&sp, 0, sizeof(sp));
        sp.tempo = mp_rate_is_1_(p) ? 1.0f : p->playback_rate;
        (void)lnv_audio_dsp_set_stretch(p->audio_output, l->stretch, &sp);
    }
    (void)lnv_audio_stream_set_gain(p->audio_output, l->stream, p->volume);
}
#endif

/* Set the streams up for the current rate, volume and mute state. */
static void mp_audio_apply_settings_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    mp_line_apply_settings_owner_(p, p->line);
    mp_line_apply_settings_owner_(p, p->other);
#else
    (void)p;
#endif
}

static LnvResult mp_audio_open_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvAudioStream stream = {0u};
    MpItem_ *it = p->cur;
    MpDecoder_ d;
    LnvResult r;

    mp_audio_destroy_owner_(p);
    if (it == NULL || p->audio_output == NULL || p->audio_track_index == UINT32_MAX ||
        p->audio_track_index >= it->source->track_count) {
        return LNV_OK;
    }

    r = mp_decoder_open_(p, it->source, p->audio_output_bitperfect, &d);
    if (r != LNV_OK) return r;
    r = mp_audio_make_stream_(p, p->audio_output, p->audio_bus, p->audio_output_bitperfect, &d.dec->output_spec, &stream);
    if (r != LNV_OK) {
        mp_decoder_close_(p, &d);
        return r;
    }

    lnv_mutex_lock(&p->mtx);
    mp_audio_use_stream_locked_(p, stream); /* it begins at 0 */
    it->d = d;
    p->line->spec = d.dec->output_spec;
    mp_item_set_frames_(it, p->line->spec.sample_rate);
    mp_line_reset_locked_(p, 0);
    p->line->fed = false;
    p->line->flushing = false;
    p->line->flush_since_ns = 0;
    p->line->phase = MP_AUDIO_FEEDING;
    p->line->end_ns = 0;
    p->line->reset_ns = 0;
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
    uint32_t i;
    for (i = 0u; i < 2u && p->audio_output != NULL; ++i) {
        MpLine_ *l = &p->line_slots[i];
        LnvAudioPosition a;
        memset(&a, 0, sizeof(a));
        if (l->stream.id == 0u || l->cmd != LNV_AUDIO_STREAM_PLAYING) continue;
        if (lnv_audio_stream_position(p->audio_output, l->stream, &a) == LNV_OK && a.state == LNV_AUDIO_STREAM_PAUSED) {
            l->cmd = LNV_AUDIO_STREAM_PAUSED;
        }
    }
#else
    (void)p;
#endif
}

#if defined(LNV_HAS_AUDIO)
static void mp_to_floats_(uint8_t *buf, uint32_t samples, LnvAudioFormat format, float gain);

/* The next item comes on a line of its own: give it one, with the sound that was decoded in advance, so that it can begin
 * whatever the worker does. */
static LnvResult mp_other_open_locked_(LnvMediaPlayer *p)
{
    MpLine_ *o = p->other;
    MpItem_ *n = p->next;
    uint32_t count = n->pre_frames - n->pre_used;
    LnvResult r;
    memset(o, 0, sizeof(*o));
    if (p->line->stream.id != 0u) {
        r = mp_audio_make_stream_(p, p->audio_output, p->audio_bus, false, &n->d.dec->output_spec, &o->stream);
        if (r != LNV_OK) return r;
        o->ring_frames = lnv_audio_stream_writable_frames(p->audio_output, o->stream);
    }
    o->feed = n;
    o->spec = n->d.dec->output_spec;
    o->phase = MP_AUDIO_FEEDING;
    o->part_count = 1u;
    o->fed = true; /* there is nothing to wait for in a new stream */
    o->cmd = LNV_AUDIO_STREAM_STOPPED;
    if (o->stream.id == 0u || mp_audio_is_silent_locked_(p)) return LNV_OK;
    if (count > n->end_frame - n->frame_pos) count = (uint32_t)(n->end_frame - n->frame_pos);
    if (count > o->ring_frames) count = o->ring_frames;
    if (count == 0u) return LNV_OK;
    if (n->pre_raw) {
        mp_to_floats_(n->d.buf, n->pre_frames * o->spec.channels, o->spec.format, n->gain);
        n->pre_raw = false;
    }
    (void)lnv_audio_stream_write_pcm(p->audio_output, o->stream, n->d.buf + (size_t)n->pre_used * o->spec.channels * 4u, count, NULL);
    n->pre_used += count;
    n->frame_pos += count;
    o->frames = count;
    return LNV_OK;
}

/* How many frames of the current item its stream has not taken yet. */
static uint64_t mp_line_unread_(const LnvMediaPlayer *p)
{
    const uint32_t room = lnv_audio_stream_writable_frames(p->audio_output, p->line->stream);
    const uint64_t unread = room < p->line->ring_frames ? p->line->ring_frames - room : 0u;
    return unread < p->line->frames ? unread : p->line->frames;
}

/* The next item has begun, or is so near to it that the engine may be quicker than we are. */
static bool mp_next_is_near_locked_(const LnvMediaPlayer *p)
{
    const MpLine_ *l = p->line, *o = p->other;
    LnvAudioPosition a;
    uint64_t seam;
    if (o->feed != p->next || o->stream.id == 0u || !o->placed) return false;
    memset(&a, 0, sizeof(a));
    if (lnv_audio_stream_position(p->audio_output, o->stream, &a) == LNV_OK &&
        (a.content_ns > 0 || a.state == LNV_AUDIO_STREAM_PLAYING || a.state == LNV_AUDIO_STREAM_DRAINING ||
         a.state == LNV_AUDIO_STREAM_ENDED)) {
        return true;
    }
    seam = o->seam != UINT64_MAX ? o->seam : l->eos ? l->frames : UINT64_MAX;
    return seam != UINT64_MAX && l->frames - mp_line_unread_(p) + mp_frames_in_(p, LNV_MP_CLEAR_MARGIN_NS) >= seam;
}

/* Tell the engine where the next item begins, also when that has changed: another rate, or the file is shorter than it
 * says. What it was told before holds as long as nothing else can be said. */
static LnvResult mp_place_next_locked_(LnvMediaPlayer *p)
{
    MpLine_ *l = p->line, *o = p->other;
    LnvAudioStreamFollowDesc fd = lnv_audio_stream_follow_desc_default();
    uint64_t end = UINT64_MAX, fade = 0u;
    LnvResult r;
    if (p->next->overlap_ns > 0 && mp_line_end_locked_(p, &end)) fade = mp_fade_frames_locked_(p);
    if (o->placed && o->plan_end == end && o->plan_fade == fade) return LNV_OK;
    if (o->placed && mp_next_is_near_locked_(p)) return LNV_OK;
    if (fade > 0u) { /* what is left, if it is too late for all of it */
        const uint64_t soonest = l->frames - mp_line_unread_(p) + mp_frames_in_(p, LNV_MP_SEAM_MARGIN_NS);
        uint64_t seam = end > fade ? end - fade : 0u;
        if (seam < soonest) seam = soonest;
        if (seam < end) {
            fd.prev_frame = seam;
            fd.overlap_ns = (int64_t)((double)(end - seam) * 1e9 / ((double)p->playback_rate * (double)l->spec.sample_rate) + 0.5);
            if (fd.overlap_ns > LNV_MP_MAX_OVERLAP_NS) fd.overlap_ns = LNV_MP_MAX_OVERLAP_NS;
            fd.curve = p->next->curve;
        }
    }
    r = lnv_audio_stream_follow(p->audio_output, o->stream, l->stream, &fd);
    if (r == LNV_ERR_BUSY || r == LNV_ERR_PRECONDITION) return LNV_OK; /* no room, or it was quicker: again the next time */
    if (r != LNV_OK) return r;
    o->placed = true;
    o->seam = fd.prev_frame;
    o->plan_end = end;
    o->plan_fade = fade;
    return LNV_OK;
}

/* The current item can be decoded again from where it is heard, and the next one is not lost for it. */
static bool mp_can_restart_locked_(const LnvMediaPlayer *p)
{
    const MpItem_ *n = p->next;
    return mp_seekable_(p) && !p->seek_pending && p->line->phase != MP_AUDIO_DONE &&
           !(n != NULL && (p->line->feed == n || p->other->feed == n) && !mp_source_goes_back_(n->source) && !mp_item_rewinds_(p, n));
}

/* The other stream: let go of what is over, and set up the next item. */
static void mp_other_service_owner_(LnvMediaPlayer *p)
{
    MpLine_ *o;
    LnvAudioPosition a;
    LnvResult r = LNV_OK;
    lnv_mutex_lock(&p->mtx);
    o = p->other;
    memset(&a, 0, sizeof(a));
    if (o->stream.id != 0u) (void)lnv_audio_stream_position(p->audio_output, o->stream, &a);
    if (p->last != NULL && p->state == LNV_MEDIA_PLAYER_ENDED) { /* the new one was shorter than the fade; nothing runs any more */
        mp_last_drop_locked_(p);
    } else if (p->last != NULL && a.state == LNV_AUDIO_STREAM_ENDED) { /* the end of the fade has been rendered; heard, too? */
        LnvAudioPosition now;
        memset(&now, 0, sizeof(now));
        if (o->tail_ns == 0) o->tail_ns = a.host_time_ns + a.device_latency_ns;
        /* A new item that is shorter than the fade, which only its decoder could tell, never gets there. */
        if (lnv_audio_stream_position(p->audio_output, p->line->stream, &now) != LNV_OK || now.content_ns >= p->last_end_ns ||
            (p->cur->eof && mp_line_ns_locked_(p->line) < p->last_end_ns && a.host_time_ns >= o->tail_ns)) {
            mp_last_drop_locked_(p);
        }
    }
    if (o->feed == NULL && o->stream.id != 0u) {
        o->placed = false; /* abandoned stream must not be re-played by mp_audio_service_owner_ (KI-1250) */
        if (!o->leaving && (a.state == LNV_AUDIO_STREAM_PLAYING || a.state == LNV_AUDIO_STREAM_DRAINING)) {
            if (lnv_audio_stream_stop(p->audio_output, o->stream) == LNV_OK) {
                o->leaving = true;
                o->leaving_ns = a.host_time_ns;
                o->cmd = LNV_AUDIO_STREAM_STOPPED;
            }
        } else if (!o->leaving || a.host_time_ns - o->leaving_ns >= LNV_MP_LEAVE_NS) {
            mp_other_destroy_locked_(p);
        }
    }
    if (p->unstretch && p->last == NULL && !mp_line_is_void_(p)) {
        p->unstretch = false;
        if (mp_rate_is_1_(p) && p->line->stretch.id != 0u && mp_can_restart_locked_(p)) {
            mp_set_anchor_locked_(p, mp_clock_locked_(p, 0).content_ns);
            p->audio_restart = true;
            lnv_cond_broadcast(&p->cv_worker);
            o = p->other;
        }
    }
    if (p->next != NULL && p->next->ready && !p->next->preparing && p->last == NULL && !p->range_in && !p->line->reset_pending &&
        !mp_line_is_void_(p) && mp_next_apart_locked_(p)) {
        if (o->feed == NULL && o->stream.id == 0u) r = mp_other_open_locked_(p);
        if (r == LNV_OK && o->feed == p->next && !mp_audio_is_silent_locked_(p)) {
            if (o->stretch.id == 0u) mp_line_apply_settings_owner_(p, o);
            r = mp_place_next_locked_(p);
        }
        if (r != LNV_OK) mp_next_fail_locked_(p, r, "it cannot follow in a stream of its own");
        lnv_cond_broadcast(&p->cv_worker);
    }
    lnv_mutex_unlock(&p->mtx);
}

/* Make a stream run, or not. */
static void mp_line_run_owner_(LnvMediaPlayer *p, MpLine_ *l, bool run)
{
    const LnvAudioStreamState want = run ? LNV_AUDIO_STREAM_PLAYING : LNV_AUDIO_STREAM_PAUSED;
    LnvResult r;
    if (l->stream.id == 0u || want == l->cmd) return;
    r = run ? lnv_audio_stream_play(p->audio_output, l->stream) : lnv_audio_stream_pause(p->audio_output, l->stream);
    if (r == LNV_OK) l->cmd = want;
}
#else
static bool mp_next_is_near_locked_(const LnvMediaPlayer *p)
{
    (void)p;
    return false;
}
#endif

/* Bring the audio streams in line with the player: carry out a seek reset the worker asked for, then make them
 * run exactly while the player plays. This is the only place that starts or pauses a stream. Every
 * owner-thread entry point ends here, so a command the full command ring refused is sent again by the next one. */
static void mp_audio_service_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    bool reset;
    int64_t reset_ns;
    uint32_t seq;
    bool run, run_other, two;
    LnvResult r;

    mp_other_service_owner_(p);
    if (p->audio_output == NULL || p->line->stream.id == 0u) return;
    lnv_mutex_lock(&p->mtx);
    reset = p->line->reset_pending;
    reset_ns = p->line->reset_ns;
    seq = p->line->reset_seq;
    lnv_mutex_unlock(&p->mtx);

    if (reset) {
        r = lnv_audio_stream_seek_reset(p->audio_output, p->line->stream, reset_ns);
        if (r == LNV_ERR_BUSY) return;
        /* A reset sets a stream that had ended playing again, whatever it was told before. */
        p->line->cmd = LNV_AUDIO_STREAM_STOPPED;
        if (mp_rate_is_1_(p) && p->line->stretch.id != 0u) { /* the sound it held is dropped anyway */
            lnv_audio_dsp_destroy(p->audio_output, p->line->stretch);
            p->line->stretch.id = 0u;
        }
        lnv_mutex_lock(&p->mtx);
        if (p->line->reset_seq == seq) {
            p->line->reset_pending = false; /* a newer request keeps it pending */
        }
        if (r != LNV_OK) mp_fail_locked_(p, r, "audio seek reset failed");
        lnv_cond_broadcast(&p->cv_worker);
        lnv_mutex_unlock(&p->mtx);
    }

    lnv_mutex_lock(&p->mtx);
    run = p->state == LNV_MEDIA_PLAYER_PLAYING && !mp_audio_is_silent_locked_(p);
    run_other = run && (p->last != NULL || (!p->audio_restart && p->other->placed));
    run = run && p->line->phase != MP_AUDIO_DONE && !p->audio_restart;
    two = p->last != NULL || p->other->placed; /* the worker can drop the last item at any time */
    lnv_mutex_unlock(&p->mtx);
    /* First the one that waits: it must know that it is paused when its moment comes. */
    if (two) mp_line_run_owner_(p, p->other, run_other);
    mp_line_run_owner_(p, p->line, run);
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
/* Take a decoder to `frame`. One that cannot seek decodes until it is there; what it has passed already is lost. Afterwards
 * `d->pos` is less than that only if there is no such frame. */
static LnvResult mp_decoder_go_(MpDecoder_ *d, uint64_t frame)
{
    LnvResult r;
    if (d->pos != frame && mp_source_goes_back_(d->dec->source)) {
        uint64_t at = frame;
        d->pos = UINT64_MAX;
        r = lnv_media_audio_decoder_seek(d->dec, frame, LNV_MEDIA_SEEK_EXACT, &at);
        if (r != LNV_OK) return r;
        d->pos = at;
    }
    while (d->pos < frame) {
        const uint64_t left = frame - d->pos;
        uint32_t got = 0u;
        r = lnv_media_audio_decoder_read_frames(
            d->dec, d->buf, left < LNV_MP_AUDIO_CHUNK_FRAMES ? (uint32_t)left : LNV_MP_AUDIO_CHUNK_FRAMES, &got);
        if (r != LNV_OK) return r;
        if (got == 0u) break;
        d->pos += got;
    }
    return LNV_OK;
}

/* At its end a track has nothing to deliver, and not every decoder can be placed there. */
static bool mp_frame_exists_(const LnvMediaAudioDecoder *dec, uint64_t frame)
{
    const uint64_t total = dec->source->track.total_frames;
    return total == 0u || frame < lnv_media_out_frames_(dec, total);
}

/* `d` is a copy with which the caller has worked outside the lock. The owner may have given the decoder to another item
 * meanwhile: see mp_start_next_locked_. */
static void mp_decoder_at_locked_(LnvMediaPlayer *p, const MpDecoder_ *d)
{
    uint32_t i;
    for (i = 0u; i < LNV_MP_ITEMS; ++i) {
        if (p->items[i].role != MP_ITEM_FREE && p->items[i].d.dec == d->dec) p->items[i].d.pos = d->pos;
    }
}

/* Take the decoder of `it` to `*io_ns` of the item, or as near as it gets. `*out_sound_left` = there is something to hear
 * from there. */
static LnvResult mp_worker_place_audio_(LnvMediaPlayer *p, MpItem_ *it, MpDecoder_ *d, int64_t *io_ns, bool *out_sound_left)
{
    const LnvMediaAudioTrackInfo *track = &it->source->track;
    const uint32_t rate = d->dec->output_spec.sample_rate; /* not that of `line`: without sound that can change now */
    uint64_t frame = it->start_frame + mp_frames_at_(*io_ns, rate);
    LnvResult r = LNV_OK;

    if (mp_source_goes_back_(it->source)) {
        it->pre_frames = 0u;
        it->pre_used = 0u;
        *out_sound_left = frame < it->end_frame && (track->duration_ns <= 0 ||
                                                    (it->start_ns + *io_ns < track->duration_ns && mp_frame_exists_(d->dec, frame)));
        return *out_sound_left ? mp_decoder_go_(d, frame) : LNV_OK;
    }
    /* What it has decoded in advance comes first, unless that has been made into floats and the output takes none. */
    lnv_mutex_lock(&p->mtx);
    if (p->audio_output_bitperfect && !it->pre_raw) it->pre_used = it->pre_frames;
    lnv_mutex_unlock(&p->mtx);
    *out_sound_left = true;
    frame = frame < it->end_frame ? frame : it->end_frame;
    if (it->pre_used < it->pre_frames) {
        const uint64_t at = d->pos - (it->pre_frames - it->pre_used);
        if (frame > at) it->pre_used += frame - at < it->pre_frames - it->pre_used ? (uint32_t)(frame - at) : it->pre_frames - it->pre_used;
    }
    if (it->pre_used == it->pre_frames) r = mp_decoder_go_(d, frame);
    frame = d->pos - (it->pre_frames - it->pre_used);
    if (frame > it->end_frame) frame = it->end_frame;
    *io_ns = mp_frame_to_ns_(frame > it->start_frame ? frame - it->start_frame : 0u, rate);
    return r;
}

/* The decoder of the current item is at `at_ns` now: ask the owner to start the stream there, if there is one. */
static void mp_audio_placed_locked_(LnvMediaPlayer *p, const MpDecoder_ *d, int64_t at_ns, bool sound_left)
{
    MpItem_ *it = p->cur;
    mp_decoder_at_locked_(p, d);
    mp_line_reset_locked_(p, at_ns);
    it->eof = !sound_left;
    it->frame_pos = sound_left ? d->pos - (it->pre_frames - it->pre_used) : it->start_frame + mp_audio_ns_to_frame_(p, at_ns);
    if (it->frame_pos > it->end_frame) it->frame_pos = it->end_frame; /* a stream may be further already */
    p->line->fed = false;
    p->line->flush_since_ns = 0;
    p->line->phase = (sound_left || p->next != NULL) && !p->needs_reopen ? MP_AUDIO_FEEDING : MP_AUDIO_DONE;
    p->line->tail_ns = 0;
    p->line->eos = false;
    p->audio_restart = false;
    p->line->reset_pending = p->line->stream.id != 0u;
    p->line->reset_ns = at_ns;
    p->line->reset_seq++;
}
#endif

static LnvResult mp_worker_exec_seek_(LnvMediaPlayer *p, int64_t target_ns, LnvMediaSeekMode mode, bool announce,
                                      uint32_t seq)
{
    bool seekable = mp_seekable_(p); /* only the player's own requests get here without it */
    int64_t landed_ns = target_ns;
    LnvMediaSeekMode dec_mode = (mode == LNV_MEDIA_SEEK_SCRUB) ? LNV_MEDIA_SEEK_FAST : mode;
    LnvMediaVideoFrame *first_frame = NULL;
    bool video_timed_out = false;
    LnvResult r = LNV_OK;
#if defined(LNV_HAS_AUDIO)
    bool sound_left = false;
    MpItem_ *it = p->cur; /* it stays that while the seek is running */
    MpDecoder_ d;
    lnv_mutex_lock(&p->mtx);
    d = it->d;
    lnv_mutex_unlock(&p->mtx);
#endif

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
    if (d.dec != NULL) {
        r = mp_worker_place_audio_(p, it, &d, &landed_ns, &sound_left);
        if (r != LNV_OK) {
            lnv_mutex_lock(&p->mtx);
            mp_decoder_at_locked_(p, &d);
            lnv_mutex_unlock(&p->mtx);
            if (first_frame != NULL) lnv_media_video_frame_release(first_frame);
            return r;
        }
    }
#endif

    lnv_mutex_lock(&p->mtx);
#if defined(LNV_HAS_AUDIO)
    if (d.dec != NULL) mp_audio_placed_locked_(p, &d, landed_ns, sound_left);
    else
#endif
        mp_line_reset_locked_(p, landed_ns);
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
    MpItem_ *it;
    MpDecoder_ d;
    LnvResult r;

    lnv_mutex_lock(&p->mtx);
    do {
        due = p->audio_restart && (p->line->phase != MP_AUDIO_DONE || p->next != NULL) && !p->seek_pending;
        anchor_ns = p->anchor_content_ns;
        at_ns = due && mp_audio_is_silent_locked_(p) ? mp_clock_locked_(p, 0).content_ns : anchor_ns;
        it = p->cur;
        d = it->d;
        if (due) p->busy = it;
        lnv_mutex_unlock(&p->mtx);
        if (!due) return LNV_OK;

        r = mp_worker_place_audio_(p, it, &d, &at_ns, &sound_left);

        lnv_mutex_lock(&p->mtx);
        p->busy = NULL;
        mp_decoder_at_locked_(p, &d);
        /* The sound may have come back meanwhile. Then it begins where the clock was at that moment. And without sound the
         * next item may have begun; then the one before does not matter any more, nor does an error of it. */
        moved = !p->seek_pending &&
                (p->cur != it || (r == LNV_OK && !mp_audio_is_silent_locked_(p) && p->anchor_content_ns != anchor_ns));
    } while (moved);
    if (p->cur != it) { /* the seek will place it */
        lnv_mutex_unlock(&p->mtx);
        return LNV_OK;
    }
    if (r != LNV_OK) {
        lnv_mutex_unlock(&p->mtx);
        return r;
    }
    mp_audio_placed_locked_(p, &d, at_ns, sound_left);
    /* Meanwhile a seek may have set a position of its own. And without sound the clock did not wait. */
    if (!p->seek_pending && !mp_audio_is_silent_locked_(p)) mp_set_anchor_locked_(p, at_ns);
    lnv_mutex_unlock(&p->mtx);
    if (mp_is_owner_(p)) mp_audio_service_owner_(p);
    return LNV_OK;
}

/* In place, from the last one on, because floats need as much room as anything else, or more. */
static void mp_to_floats_(uint8_t *buf, uint32_t samples, LnvAudioFormat format, float gain)
{
    const float scale = gain / 2147483648.0f;
    uint32_t i = samples;
    if (format == LNV_AUDIO_FMT_F32 && gain == 1.0f) return;
    while (i-- > 0u) {
        uint32_t v = 0u;
        int32_t n;
        float f;
        switch (format) {
        case LNV_AUDIO_FMT_S16: v = (uint32_t)buf[i * 2u] << 16 | (uint32_t)buf[i * 2u + 1u] << 24; break;
        case LNV_AUDIO_FMT_S24_PACKED:
            v = (uint32_t)buf[i * 3u] << 8 | (uint32_t)buf[i * 3u + 1u] << 16 | (uint32_t)buf[i * 3u + 2u] << 24;
            break;
        default: memcpy(&v, buf + (size_t)i * 4u, 4u); break;
        }
        if (format == LNV_AUDIO_FMT_F32) {
            memcpy(&f, &v, 4u);
            f *= gain;
        } else {
            memcpy(&n, &v, 4u);
            f = (float)n * scale;
        }
        memcpy(buf + (size_t)i * 4u, &f, 4u);
    }
}

/* Whether the worker decodes for a line. Not while the stream and the decoder do not fit together, or a reset will discard
 * what it writes. Without sound the decoder keeps up with the clock and what it gives is dropped. That finds the end of the
 * track, whatever duration was declared, and a stream that cannot seek is in place for later. */
static bool mp_line_feeds_locked_(const LnvMediaPlayer *p, const MpLine_ *l)
{
    uint64_t end = 0u;
    if (l->phase != MP_AUDIO_FEEDING || l->feed == NULL || p->cur->d.dec == NULL || p->audio_restart || p->line->reset_pending) {
        return false;
    }
    if (l == p->line) return true;
    if (l->stream.id == 0u || mp_audio_is_silent_locked_(p)) return false;
    if (l->feed == p->last) return true;
    /* The next item on a stream of its own. Not before it is time: if it is taken back, one that cannot seek would be lost. */
    if (p->cur->eof || p->line->phase != MP_AUDIO_FEEDING) return true;
    return mp_line_end_locked_(p, &end) &&
           p->line->frames + mp_fade_frames_locked_(p) + mp_frames_in_(p, LNV_MP_AHEAD_NS) >= end;
}

/* The frame at which the decoder has to stop. */
static uint64_t mp_feed_end_locked_(const LnvMediaPlayer *p, const MpLine_ *l)
{
    const MpItem_ *it = l->feed;
    uint64_t end = it->end_frame, b;
    if (it == p->cur && p->range_in && p->video_dec == NULL) {
        b = it->start_frame + mp_audio_ns_to_frame_(p, p->range_end_ns);
        if (b < end) end = b;
    }
    return end;
}

/* A part begins on the line, behind what is there. */
static void mp_line_add_locked_(MpLine_ *l, int64_t from_ns, uint64_t round_frames, bool item)
{
    MpPart_ *part = &l->parts[l->part_count++];
    part->at_ns = mp_line_ns_locked_(l);
    part->at_frame = l->frames;
    part->from_ns = from_ns;
    part->round_frames = round_frames;
    part->rounds = 0u;
    part->item = item;
}

/* What is decoded goes on at `frame`, one round further. */
static void mp_line_round_locked_(MpLine_ *l, uint64_t frame)
{
    MpItem_ *it = l->feed;
    MpPart_ *last = &l->parts[l->part_count - 1u];
    const uint64_t len = it->frame_pos - frame;
    const int64_t from_ns = mp_line_frame_to_ns_(l, frame - it->start_frame);
    if (last->round_frames == len && last->from_ns == from_ns && l->frames - last->at_frame == (last->rounds + 1u) * len) {
        last->rounds++;
    } else {
        mp_line_add_locked_(l, from_ns, len, false);
    }
    it->frame_pos = frame;
    it->eof = false;
}

/* What is decoded is at its end, or at B. What comes behind it on the line? False: nothing, at least not now. */
static bool mp_go_on_locked_(LnvMediaPlayer *p, MpLine_ *l, bool silent)
{
    MpItem_ *it = l->feed, *n = p->next;
    if (it == p->last) { /* shorter than its fade, or not as long as it says: the fade of the other one goes on */
        (void)lnv_audio_stream_mark_eos(p->audio_output, l->stream);
        l->eos = true;
        l->phase = MP_AUDIO_DRAINING;
        return false;
    }
    if (it->error != LNV_OK || l->part_count == LNV_MP_PARTS) return false; /* until that is heard */

    if (it == p->cur && p->range_in && p->video_dec == NULL) {
        const uint64_t a = it->start_frame + mp_audio_ns_to_frame_(p, p->range_start_ns);
        if (it->frame_pos > a) { /* else the file is shorter than it says */
            mp_wait_is_over_locked_(p); /* if the loop was set after the wait began */
            mp_line_round_locked_(l, a);
            return true;
        }
    }
    if (it == p->cur && n != NULL) {
        if (!n->ready) {
            if (!p->audio_waits) p->audio_wait_ns = mp_line_ns_locked_(l);
            p->audio_waits = true;
            return false;
        }
        if (!mp_next_apart_locked_(p)) {
            mp_wait_is_over_locked_(p);
            mp_line_add_locked_(l, 0, 0u, true);
            l->feed = n;
            return true;
        }
        if (!p->audio_waits) p->audio_wait_ns = mp_line_ns_locked_(l); /* until its own stream begins, behind this one */
        p->audio_waits = true;
        if (silent) return false;
    }
    /* A looping track without video never ends for the stream: the next round is written right behind the last sample.
     * Anything else starts over with a seek once it is over. */
    if ((it != p->cur || n == NULL) && (p->flags & LNV_MEDIA_PLAYER_LOOP) != 0u && p->video_dec == NULL &&
        it->frame_pos > it->start_frame && mp_source_goes_back_(it->source)) {
        mp_line_round_locked_(l, it->start_frame);
        if (it == p->cur) p->range_in = p->range_end_ns > 0; /* now B is ahead */
        return true;
    }

    if (p->state != LNV_MEDIA_PLAYER_PLAYING) return false; /* there is still time for a next item */
    if (l->stream.id != 0u) (void)lnv_audio_stream_mark_eos(p->audio_output, l->stream);
    l->eos = true;
    l->end_ns = mp_line_frame_to_ns_(l, it->frame_pos - it->start_frame);
    /* It got nothing: nothing to play out. But the stream of a next item waits until this one has ended, and for that it has
     * to run. */
    l->phase = l->fed || silent || (it == p->cur && n != NULL) ? MP_AUDIO_DRAINING : MP_AUDIO_DONE;
    /* The device may not have played a block yet that the clock could go by. The place stays what it is: a seek may wait. */
    if (l->phase == MP_AUDIO_DONE && l == p->line) mp_set_anchor_locked_(p, p->anchor_content_ns);
    return false;
}

/* The decoder of what is on its way into the stream does not go on. False: that ends the playback now. */
static bool mp_feed_error_locked_(LnvMediaPlayer *p, MpLine_ *l, MpItem_ *it, LnvResult r)
{
    const MpPart_ *part = &l->parts[l->part_count > 0u ? l->part_count - 1u : 0u];
    if (it == p->cur) return false;
    if (it != l->feed) return true; /* nobody wants it any more */
    if (l == p->line ? part->item && part->at_frame == l->frames : l->frames == 0u) {
        /* Nothing of it is in the stream. A loop may be at its start again. */
        mp_line_take_back_locked_(p);
        mp_next_fail_locked_(p, r, "audio decode failed"); /* this also lets the clock go on */
    } else {
        it->error = r; /* when it is heard */
        it->eof = true;
        /* Nothing more will enter this stream; mark EOS now so DSP/resampler tails flush past the seam (KI-1243). */
        if (l->stream.id != 0u && !l->eos && !mp_audio_is_silent_locked_(p)) {
            (void)lnv_audio_stream_mark_eos(p->audio_output, l->stream);
            l->eos = true;
        }
        l->end_ns = mp_line_frame_to_ns_(l, it->frame_pos - it->start_frame);
        l->phase = MP_AUDIO_DRAINING;
    }
    return true;
}

/* Without sound: how far to go on the line. */
static uint64_t mp_silent_due_locked_(const LnvMediaPlayer *p)
{
    return mp_audio_ns_to_frame_(p, mp_silent_line_locked_(p, lnv_time_now_ns()) - p->line->base_ns);
}

/* Decode a piece for `l`, not more than `*io_left` frames. `*out_more` = there may be more to do now. The lock is held, but
 * not while the decoder works. */
static LnvResult mp_worker_pump_line_(LnvMediaPlayer *p, MpLine_ *l, uint64_t due, uint32_t *io_left, bool *out_more)
{
    const bool silent = mp_audio_is_silent_locked_(p), raw = p->audio_output_bitperfect;
    MpItem_ *it = l->feed;
    MpDecoder_ d;
    uint64_t end, frame, room;
    uint32_t pre, n, got = 0u;
    bool there;
    const uint8_t *pcm;
    LnvResult r = LNV_OK;

    *out_more = false;
    if (!mp_line_feeds_locked_(p, l)) return LNV_OK;
    d = it->shared ? p->cur->d : it->d;
    end = mp_feed_end_locked_(p, l);
    frame = it->frame_pos;
    pre = it->pre_frames - it->pre_used;
    there = pre > 0u || d.pos == frame;
    pcm = d.buf;
    *out_more = true;
    /* Without sound there is no room before the clock goes on, which waits for this. */
    if (l == p->line && p->audio_waits && p->next != NULL && p->next->ready && mp_go_on_locked_(p, l, silent)) return LNV_OK;
    if (l->phase != MP_AUDIO_FEEDING) return LNV_OK;
    room = silent ? (due > l->frames ? due - l->frames : 0u) : lnv_audio_stream_writable_frames(p->audio_output, l->stream);
    if (room == 0u) {
        *out_more = false;
        return LNV_OK;
    }
    if (it->eof || frame >= end) {
        *out_more = mp_go_on_locked_(p, l, silent);
        return LNV_OK;
    }
    if (room > end - frame) room = end - frame;
    if (room > *io_left) room = *io_left;
    n = room < LNV_MP_AUDIO_CHUNK_FRAMES ? (uint32_t)room : LNV_MP_AUDIO_CHUNK_FRAMES;

    p->busy = it;
    lnv_mutex_unlock(&p->mtx);
    if (pre > 0u) {
        const uint32_t channels = d.dec->output_spec.channels;
        got = n < pre ? n : pre;
        if (it->pre_raw && !raw) {
            mp_to_floats_(d.buf, it->pre_frames * channels, d.dec->output_spec.format, it->gain);
            it->pre_raw = false;
        }
        pcm += (size_t)it->pre_used * channels * (it->pre_raw ? lnv_media_bytes_per_sample_(d.dec->output_spec.format) : 4u);
    } else if (!there) {
        r = mp_decoder_go_(&d, frame);
    } else {
        /* KI-2282: on the first post-open/post-seek write, accumulate at least one ~40 ms block (up to n)
         * or EOF before publishing to the ring so small-packet decoders do not play a half-block and underrun. */
        const size_t fbytes = (size_t)d.dec->output_spec.channels * lnv_media_bytes_per_sample_(d.dec->output_spec.format);
        uint32_t want_min = 1u;
        if (!l->fed && !silent) {
            want_min = d.dec->output_spec.sample_rate / 25u;
            if (want_min < 1u) want_min = 1u;
            if (want_min > n) want_min = n;
        }
        while (got < want_min) {
            uint32_t step = 0u;
            r = lnv_media_audio_decoder_read_frames(d.dec, d.buf + (size_t)got * fbytes, n - got, &step);
            if (r != LNV_OK || step == 0u) break;
            got += step;
            d.pos += step;
        }
        if (r != LNV_OK && mp_source_goes_back_(it->source)) d.pos = UINT64_MAX;
        if (r == LNV_OK && !raw && got > 0u) {
            mp_to_floats_(d.buf, got * d.dec->output_spec.channels, d.dec->output_spec.format, it->gain);
        }
    }
    lnv_mutex_lock(&p->mtx);
    p->busy = NULL;
    mp_decoder_at_locked_(p, &d);
    /* The owner may have changed something since the last look. Then this piece is dropped: the decoder has to go back
     * anyway, and if it cannot, more is lost than this. The line can be the other one now, but not another one. */
    if (r != LNV_OK) return mp_feed_error_locked_(p, l, it, r) ? LNV_OK : r;
    if (l->feed != it || !mp_line_feeds_locked_(p, l)) return LNV_OK;
    if (!there) {
        it->eof = d.pos < frame; /* there is no such frame */
        if (d.pos > frame) it->frame_pos = d.pos;
        return LNV_OK;
    }
    if (got == 0u) {
        it->eof = true;
        return LNV_OK;
    }
    room = mp_feed_end_locked_(p, l) - frame; /* B may be nearer now */
    n = room < got ? (uint32_t)room : got;
    if (!mp_audio_is_silent_locked_(p)) {
        (void)lnv_audio_stream_write_pcm(p->audio_output, l->stream, pcm, n, NULL);
        l->fed = true;
    }
    if (pre > 0u) it->pre_used += n;
    it->frame_pos += n;
    l->frames += n;
    *io_left -= n;
    return LNV_OK;
}

static LnvResult mp_worker_pump_audio_(LnvMediaPlayer *p, uint32_t max_audio_frames)
{
    uint32_t left = max_audio_frames;
    uint64_t due = 0u;
    const MpLine_ *due_on;
    bool more[2] = { true, true };
    uint32_t turn = 0u;
    LnvResult r = LNV_OK;

    lnv_mutex_lock(&p->mtx);
    p->line->flushing = false;
    due_on = p->line;
    if (mp_line_feeds_locked_(p, p->line)) {
        MpLine_ *l = p->line;
        if (mp_audio_is_silent_locked_(p)) {
            due = mp_silent_due_locked_(p);
        } else if (!l->fed && (p->flags & LNV_MEDIA_PLAYER_MANUAL) == 0u) {
            l->flushing = lnv_media_wait_for_flush_(&l->flush_since_ns, lnv_audio_stream_writable_frames(p->audio_output, l->stream),
                                                    l->ring_frames);
        }
    }
    /* A piece for each of the two in turn, so that the one does not run dry while the other is filled. */
    while (r == LNV_OK && left > 0u && !p->worker_stop && (more[0] || more[1]) && !p->line->flushing) {
        const uint32_t k = more[turn] ? turn : 1u - turn;
        if (p->line != due_on) { /* the next item has begun meanwhile, on a line that starts at 0 */
            due_on = p->line;
            due = mp_audio_is_silent_locked_(p) ? mp_silent_due_locked_(p) : 0u;
        }
        r = mp_worker_pump_line_(p, k == 0u ? p->line : p->other, due, &left, &more[k]);
        turn = 1u - k;
    }
    lnv_mutex_unlock(&p->mtx);
    return r;
}

/* ---- The next item & those that are over ---- */

/* Runs on a thread of its own, or in step_manual. Until it says that it is done, the item has no other user. */
static void mp_prepare_(void *user)
{
    MpItem_ *it = (MpItem_ *)user;
    LnvMediaPlayer *p = it->player;
    const LnvAudioFormat native = it->source->track.native_spec.format;
    const char *detail = "it could not be opened";
    MpDecoder_ d = it->d;
    uint32_t got = 0u;
    LnvResult r = LNV_OK;

    if (d.dec != NULL && it->want_native && d.dec->output_spec.format != native) {
        if (it->source->reader.is_seekable) {
            mp_decoder_close_(p, &d);
        } else {
            r = LNV_ERR_UNSUPPORTED; /* a new one would begin somewhere in the middle */
        }
    }
    if (r == LNV_OK && d.dec == NULL) r = mp_decoder_open_(p, it->source, it->want_native, &d);
    if (r == LNV_OK) mp_item_set_frames_(it, d.dec->output_spec.sample_rate);
    if (r == LNV_OK && it->want_native && !mp_same_format_(&d.dec->output_spec, &it->want_spec)) {
        r = LNV_ERR_UNSUPPORTED;
        detail = "its format is not that of the current item";
    }
    /* The first sound is decoded now, because that may take long, and because this is the time to notice an error. */
    if (r == LNV_OK && mp_frame_exists_(d.dec, it->start_frame)) {
        const uint64_t len = it->end_frame - it->start_frame;
        r = mp_decoder_go_(&d, it->start_frame);
        if (r == LNV_OK && d.pos >= it->start_frame && len > 0u) {
            r = lnv_media_audio_decoder_read_frames(
                d.dec, d.buf, len < LNV_MP_AUDIO_CHUNK_FRAMES ? (uint32_t)len : LNV_MP_AUDIO_CHUNK_FRAMES, &got);
        }
        if (r != LNV_OK && mp_source_goes_back_(it->source)) d.pos = UINT64_MAX;
        else d.pos += got;
    }
    if (r != LNV_OK) mp_decoder_close_(p, &d);

    lnv_mutex_lock(&p->mtx);
    it->d = d;
    it->eof = got == 0u;
    it->pre_frames = got;
    it->pre_used = 0u;
    it->pre_raw = true;
    it->preparing = false;
    if (it->role == MP_ITEM_NEXT) { /* the output may have changed meanwhile; then again */
        if (r == LNV_OK) {
            it->ready = !p->audio_output_bitperfect || d.dec->output_spec.format == native;
            it->ready_ns = lnv_time_now_ns();
        } else if (!it->want_native || p->audio_output_bitperfect || !mp_source_goes_back_(it->source)) {
            mp_next_fail_locked_(p, r, detail);
        }
    }
    lnv_cond_broadcast(&p->cv_worker);
    lnv_mutex_unlock(&p->mtx);
}

/* The next item may have to be opened, or to go back to its start. */
static void mp_next_prepare_(LnvMediaPlayer *p)
{
    MpItem_ *n;
    LnvThread *thread;
    LnvResult r;
    uint32_t i;
    bool wanted;

    lnv_mutex_lock(&p->mtx);
    n = p->next;
    /* Not while the item before the current one fades out: that would be three decoders. */
    wanted = n != NULL && !n->ready && !n->preparing && p->last == NULL && p->cur->d.dec != NULL && !p->worker_stop;
    for (i = 0u; i < LNV_MP_ITEMS && wanted; ++i) { /* one that was taken back, of the same source */
        const MpItem_ *o = &p->items[i];
        if (o != n && o->role != MP_ITEM_FREE && o->source == n->source && (o->d.dec != NULL || o->preparing)) wanted = false;
    }
    if (!wanted) {
        lnv_mutex_unlock(&p->mtx);
        return;
    }
    thread = n->thread;
    n->thread = NULL;
    n->preparing = true;
    n->want_native = p->audio_output_bitperfect;
    n->want_spec = p->cur->d.dec->output_spec;
    lnv_mutex_unlock(&p->mtx);

    if (thread != NULL) lnv_thread_join(thread); /* it is over: see `preparing` */
    if ((p->flags & LNV_MEDIA_PLAYER_MANUAL) != 0u) {
        mp_prepare_(n);
        return;
    }
    thread = NULL;
    r = lnv_thread_create(p->alloc, mp_prepare_, n, "media-next", &thread);
    lnv_mutex_lock(&p->mtx);
    n->thread = thread;
    if (r != LNV_OK) {
        n->preparing = false;
        if (n->role == MP_ITEM_NEXT) mp_next_fail_locked_(p, r, "no thread to open it");
    }
    lnv_mutex_unlock(&p->mtx);
}
#endif

/* Give a source back. No thread uses the item any more. */
static void mp_item_free_(LnvMediaPlayer *p, MpItem_ *it)
{
#if defined(LNV_HAS_AUDIO)
    mp_decoder_close_(p, &it->d);
#else
    (void)p;
#endif
    (void)lnv_atomic_fetch_sub_u32(&it->source->attached_to_player, 1u, LNV_ORDER_ACQ_REL);
}

/* Items that are over. Called by the worker between its steps, so that it reads nothing at the moment; by the owner only if
 * there is no worker. A source that is still being opened stays until that is done. */
static void mp_items_tidy_(LnvMediaPlayer *p)
{
    uint32_t i;
    for (i = 0u; i < LNV_MP_ITEMS; ++i) {
        MpItem_ *it = &p->items[i];
        LnvThread *thread = NULL;
        bool gone;
        lnv_mutex_lock(&p->mtx);
        gone = it->role == MP_ITEM_GONE && !it->preparing;
        if (gone) thread = it->thread;
        lnv_mutex_unlock(&p->mtx);
        if (!gone) continue;
        if (thread != NULL) lnv_thread_join(thread);
        mp_item_free_(p, it);
        lnv_mutex_lock(&p->mtx);
        mp_emit_locked_(p, LNV_MEDIA_EVENT_ITEM_RELEASED, it->id, p->anchor_content_ns, LNV_OK, false,
                        LNV_MEDIA_HW_FALLBACK_NONE, NULL);
        memset(it, 0, sizeof(*it));
        lnv_mutex_unlock(&p->mtx);
    }
}

static bool mp_video_wanted_locked_(const LnvMediaPlayer *p)
{
    return p->video_dec != NULL && !p->video_eof && p->video_q_count < p->video_q_cap &&
           p->state != LNV_MEDIA_PLAYER_IDLE && p->state != LNV_MEDIA_PLAYER_DEVICE_LOST &&
           p->state != LNV_MEDIA_PLAYER_ERROR && p->state != LNV_MEDIA_PLAYER_ENDED;
}

/* Whether to decode now, and if `out_key_ns` is not below 0, after a jump to the key frame there. A decoder that is too
 * slow for the rate goes from key frame to key frame, and only forward: it rests until the next one is due. What comes
 * after the last one is decoded, or the clip would never be over.
 * One that has been left behind, as nobody has looked for a while or the system had taken the decoder away, jumps once: the
 * pictures in between are not shown any more. */
static bool mp_video_next_locked_(LnvMediaPlayer *p, int64_t *out_key_ns)
{
    int64_t now_ns;
    bool slow;
    *out_key_ns = -1;
    if (p->seek_pending || p->worker_stop || !mp_video_wanted_locked_(p)) return false;
    if (p->state != LNV_MEDIA_PLAYER_PLAYING) return true;
    slow = p->keyframe_fallback && p->playback_rate > 2.0f;
    if (!slow && (p->video_q_count != 0u || p->video_dec_ns < 0)) return true;
    now_ns = mp_clock_locked_(p, 0).content_ns;
    if (!slow && now_ns - p->video_dec_ns < LNV_MP_LEFT_BEHIND_NS_) return true;
    if (now_ns < p->key_ns || now_ns >= p->next_key_ns) {
        p->key_ns = lnv_media_video_key_frame_before_(p->video_dec, now_ns, &p->next_key_ns);
    }
    if (p->key_ns <= p->video_dec_ns) return !slow || p->next_key_ns == INT64_MAX;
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
    mp_items_tidy_(p); /* also after an error */
#if defined(_WIN32)
    if (p->video_dec != NULL) lnv_media_mf_video_tidy_(p->video_dec); /* and while there is nothing to decode */
#endif

    /* 1. Check pending async seek (with SCRUB throttling). */
    lnv_mutex_lock(&p->mtx);
    idle = mp_worker_idle_locked_(p);
    if (p->seek_pending && !p->seek_device_lost && !idle && mp_seek_delay_locked_(p) == 0) {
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
        if (r == LNV_ERR_DEVICE_LOST) {
            /* Wait for application GPU recovery just like read_frame does; preserve seek target/announce (KI-2181). */
            lnv_mutex_lock(&p->mtx);
            p->seek_running = false;
            if (!p->seek_pending) {
                p->seek_target_ns = seek_target;
                p->seek_mode = seek_mode;
                p->seek_pending = true;
                mp_set_anchor_locked_(p, seek_target);
            }
            p->seek_announce = p->seek_announce || announce;
            p->seek_device_lost = true;
            lnv_mutex_unlock(&p->mtx);
            if (out_did_work != NULL) *out_did_work = false;
            return r;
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
        mp_next_prepare_(p);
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
            if (p->line->flushing) wait_ns = LNV_MEDIA_FLUSH_POLL_MS * 1000000LL;
            if (p->seek_pending && !p->seek_device_lost && !mp_worker_idle_locked_(p)) {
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
    LnvMediaSource *reads[LNV_MP_ITEMS];
    uint32_t i, count = 0u;
    if (!p->worker_running && !closing) return;
    lnv_mutex_lock(&p->mtx);
    p->worker_stop = true; /* from now on it begins to read nothing but the current source */
    lnv_cond_broadcast(&p->cv_worker);
    for (i = 0u; i < LNV_MP_ITEMS && closing; ++i) {
        MpItem_ *it = &p->items[i];
        if (it->role == MP_ITEM_FREE) continue;
        if (it->preparing || (p->worker_running && (it == p->cur || it == p->busy))) reads[count++] = it->source;
    }
    lnv_mutex_unlock(&p->mtx);
    for (i = 0u; i < count; ++i) lnv_mr_cancel_(&reads[i]->reader);
    if (p->worker_running) lnv_thread_join(p->worker);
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
    vd.prefer_hardware = ((p->flags & LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO) == 0u) && (p->gpu != NULL) && !p->frames_by_cpu;
    vd.allow_software_fallback = true;

    /* In the queue; with the worker: one it has read, or two while it looks for the place of a jump; just taken out; and shown. */
    r = lnv_media_video_decoder_create_for_player_(p->source, &vd, p->video_q_cap + LNV_MP_PRES_RING_MAX + 3u, &p->video_dec);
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
    bool bitperfect, no_stretch;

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
    r = mp_output_check_(d.audio_output, &d.audio_bus, &bitperfect, &no_stretch);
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
    p->audio_output_no_stretch = no_stretch;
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
    p->line = &p->line_slots[0];
    p->other = &p->line_slots[1];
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

/* ---- Items (RFC-0036) ---- */

static bool mp_item_desc_ok_(const LnvMediaPlayerItemDesc *desc, LnvMediaPlayerItemDesc *out)
{
    *out = lnv_media_player_item_desc_default();
    if (desc == NULL) return true;
    if (desc->size < offsetof(LnvMediaPlayerItemDesc, curve) + sizeof(LnvAudioFadeCurve)) return false;
    memcpy(out, desc, desc->size < sizeof(*out) ? (size_t)desc->size : sizeof(*out));
    return out->start_ns >= 0 && out->end_ns >= 0 && (out->end_ns == 0 || out->end_ns > out->start_ns) &&
           out->gain >= 0.0f && out->gain <= LNV_MP_MAX_GAIN;
}

static bool mp_is_part_(const LnvMediaPlayerItemDesc *d)
{
    return d->start_ns > 0 || d->end_ns > 0;
}

/* There is a free place: see LNV_MP_ITEMS. `source_ns` = how long the source is, 0 = not known. */
static MpItem_ *mp_item_add_locked_(LnvMediaPlayer *p, MpRole_ role, LnvMediaSource *source, int64_t source_ns,
                                    const LnvMediaPlayerItemDesc *d)
{
    MpItem_ *it = &p->items[0];
    while (it->role != MP_ITEM_FREE) ++it;
    memset(it, 0, sizeof(*it));
    it->player = p;
    it->role = role;
    it->source = source;
    it->id = d->item_id;
    it->start_ns = d->start_ns;
    it->end_ns = d->end_ns;
    it->gain = d->gain;
    it->overlap_ns = role == MP_ITEM_NEXT ? d->overlap_ns : 0;
    it->curve = d->curve;
    it->duration_ns = d->end_ns > 0 && (source_ns <= 0 || d->end_ns < source_ns) ? d->end_ns : source_ns;
    if (it->duration_ns > 0) it->duration_ns -= d->start_ns;
    (void)lnv_atomic_fetch_add_u32(&source->attached_to_player, 1u, LNV_ORDER_ACQ_REL);
    return it;
}

LnvResult lnv_media_player_open(LnvMediaPlayer *player, LnvMediaSource *source)
{
    return lnv_media_player_open_item(player, source, NULL);
}

LnvResult lnv_media_player_open_item(LnvMediaPlayer *player, LnvMediaSource *source, const LnvMediaPlayerItemDesc *desc)
{
    LnvMediaPlayerItemDesc d;
    int64_t source_ns = 0;
    LnvResult r;
    if (player == NULL || source == NULL || !mp_item_desc_ok_(desc, &d)) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;

    if (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u ||
        lnv_atomic_load_u32(&source->attached_to_player, LNV_ORDER_ACQUIRE) != 0u ||
        source->active_decoder != NULL || source->active_video_decoder != NULL) {
        return LNV_ERR_BUSY;
    }
    if (source->video_track_count == 0u && source->track_count == 0u) {
        return LNV_ERR_INVALID_DATA;
    }
    if (source->video_track_count > 0u && source->video_tracks != NULL) source_ns = source->video_tracks[0].duration_ns;
    if (source->track_count > 0u && source->track.duration_ns > source_ns) source_ns = source->track.duration_ns;
    if (d.start_ns > 0 && source_ns > 0 && d.start_ns >= source_ns) return LNV_ERR_INVALID_ARGUMENT;
    if (mp_is_part_(&d) && (source->video_track_count > 0u || player->subtitle_track != NULL)) return LNV_ERR_UNSUPPORTED;
    if (player->audio_output_bitperfect && d.gain != 1.0f) return LNV_ERR_UNSUPPORTED;

    lnv_media_player_close(player);

    lnv_mutex_lock(&player->mtx);
    player->cur = mp_item_add_locked_(player, MP_ITEM_CURRENT, source, source_ns, &d);
    mp_line_reset_locked_(player, 0);
    lnv_mutex_unlock(&player->mtx);
    player->source = source;
    player->duration_ns = player->cur->duration_ns;
    player->video_track_index = source->video_track_count > 0u ? 0u : UINT32_MAX;
    player->audio_track_index = source->track_count > 0u ? 0u : UINT32_MAX;
    player->video_off = false;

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

/* Something is open, and works. */
static bool mp_is_usable_(const LnvMediaPlayer *p)
{
    return p->state == LNV_MEDIA_PLAYER_READY || p->state == LNV_MEDIA_PLAYER_PLAYING ||
           p->state == LNV_MEDIA_PLAYER_PAUSED || p->state == LNV_MEDIA_PLAYER_BUFFERING;
}

/* No other round after the one that is heard. If there is one in the stream, that has to go. */
static void mp_end_rounds_locked_(LnvMediaPlayer *p, int64_t heard_ns)
{
    if (p->cur->d.dec == NULL || p->video_dec != NULL || mp_line_is_void_(p)) return;
    if (mp_line_round_ahead_locked_(p)) {
        mp_set_anchor_locked_(p, heard_ns);
        p->audio_restart = true;
    } else {
        mp_line_unloop_locked_(p);
    }
}

static LnvResult mp_queue_check_locked_(const LnvMediaPlayer *p, const LnvMediaSource *source, const LnvMediaPlayerItemDesc *d)
{
    const MpItem_ *cur = p->cur;
    const bool bitperfect = p->audio_output_bitperfect;
    bool mine = false;
    uint32_t i, given_back = 0u;

    if (!mp_is_usable_(p)) return LNV_ERR_PRECONDITION;
    if (p->next != NULL) return LNV_ERR_BUSY;
    for (i = 0u; i < LNV_MP_ITEMS; ++i) {
        if (p->items[i].role != MP_ITEM_FREE && p->items[i].source == source) mine = true;
        if (p->items[i].role == MP_ITEM_GONE || p->items[i].role == MP_ITEM_LAST) given_back++;
    }
    for (i = 0u; i < p->ev_count; ++i) {
        if (p->events[(p->ev_head + i) % LNV_MP_EVENT_CAP].type == LNV_MEDIA_EVENT_ITEM_RELEASED) given_back++;
    }
    if (!mine && (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u ||
                  lnv_atomic_load_u32(&source->attached_to_player, LNV_ORDER_ACQUIRE) != 0u ||
                  source->active_decoder != NULL || source->active_video_decoder != NULL)) {
        return LNV_ERR_BUSY;
    }

    if (source->track_count == 0u) return source->video_track_count == 0u ? LNV_ERR_INVALID_DATA : LNV_ERR_UNSUPPORTED;
    if (p->video_dec != NULL || p->video_track_index != UINT32_MAX || (source->video_track_count > 0u && !p->video_off) ||
        p->audio_track_index == UINT32_MAX || (mp_is_part_(d) && p->subtitle_track != NULL)) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (bitperfect && (d->gain != 1.0f || d->overlap_ns != 0)) return LNV_ERR_UNSUPPORTED;
    if (source == cur->source) {
        if (d->overlap_ns != 0) return LNV_ERR_UNSUPPORTED; /* it cannot be read at two places at once */
        /* One place to read from: a source that cannot seek has to come to the part by itself. */
        if (!(cur->d.dec != NULL ? mp_source_goes_back_(source) : source->reader.is_seekable) &&
            (cur->end_ns == 0 || d->start_ns < cur->end_ns)) {
            return LNV_ERR_UNSUPPORTED;
        }
    } else if (mine && !source->reader.is_seekable) {
        return LNV_ERR_UNSUPPORTED; /* it was read before, and is not at its start */
    } else if (bitperfect && cur->d.dec != NULL && source->track.backend_layer != LNV_MEDIA_LAYER_PLATFORM &&
               !mp_same_format_(&source->track.native_spec, &cur->d.dec->output_spec)) {
        /* What the header says is not what a decoder of the platform gives in every case; it is asked when it is open. */
        return LNV_ERR_UNSUPPORTED;
    }
    if (given_back >= LNV_MP_RELEASES) return LNV_ERR_BUSY;
    if (p->line->eos && !mp_audio_is_silent_locked_(p) && !mp_line_is_void_(p)) return LNV_ERR_PRECONDITION;
    return LNV_OK;
}

LnvResult lnv_media_player_queue_next(LnvMediaPlayer *player, LnvMediaSource *source, const LnvMediaPlayerItemDesc *desc)
{
    LnvMediaPlayer *p = player;
    LnvMediaPlayerItemDesc d;
    LnvResult r;
    int64_t heard_ns;
    if (p == NULL || source == NULL || !mp_item_desc_ok_(desc, &d)) return LNV_ERR_INVALID_ARGUMENT;
    if (d.overlap_ns < 0 || d.overlap_ns > LNV_MP_MAX_OVERLAP_NS || d.curve > LNV_AUDIO_FADE_LINEAR) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (d.start_ns > 0 && source->track_count > 0u && source->track.duration_ns > 0 && d.start_ns >= source->track.duration_ns) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!mp_is_owner_(p)) return LNV_ERR_WRONG_THREAD;
    if (p->cur == NULL) return LNV_ERR_PRECONDITION;
    if (!p->worker_running) mp_items_tidy_(p);

    lnv_mutex_lock(&p->mtx);
    heard_ns = mp_update_locked_(p).content_ns; /* the current item may be another one now, or over */
    r = mp_queue_check_locked_(p, source, &d);
    if (r == LNV_OK) {
        MpItem_ *n = mp_item_add_locked_(p, MP_ITEM_NEXT, source, source->track.duration_ns, &d);
        p->next = n;
        n->shared = source == p->cur->source;
#if defined(LNV_HAS_AUDIO)
        if (n->shared && p->cur->d.dec != NULL) mp_item_set_frames_(n, p->line->spec.sample_rate);
#endif
        n->ready = n->shared || p->cur->d.dec == NULL; /* what is not decoded needs no decoder: see mp_check_end_locked_ */
        if (n->ready) n->ready_ns = lnv_time_now_ns();
        if (heard_ns >= p->range_end_ns) { /* else it waits for the end of that loop */
            p->range_in = false;
            mp_end_rounds_locked_(p, heard_ns);
        }
        if (p->cur->d.dec != NULL && p->line->phase != MP_AUDIO_FEEDING && !p->needs_reopen) { /* it had nothing more to do */
            p->line->phase = MP_AUDIO_FEEDING;
            p->line->tail_ns = 0;
        }
        lnv_cond_broadcast(&p->cv_worker);
    }
    lnv_mutex_unlock(&p->mtx);
    mp_audio_service_owner_(p);
    return r;
}

LnvResult lnv_media_player_clear_next(LnvMediaPlayer *player)
{
    LnvMediaPlayer *p = player;
    LnvResult r = LNV_OK;
    if (p == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(p)) return LNV_ERR_WRONG_THREAD;
    lnv_mutex_lock(&p->mtx);
    (void)mp_update_locked_(p);
    if (p->next == NULL || (!mp_line_is_void_(p) && (p->line->feed == p->next || mp_next_is_near_locked_(p)))) {
        r = LNV_ERR_PRECONDITION;
    } else {
        mp_line_take_back_locked_(p);
        mp_next_drop_locked_(p);
    }
    lnv_mutex_unlock(&p->mtx);
    if (!p->worker_running) mp_items_tidy_(p);
    mp_audio_service_owner_(p);
    return r;
}

LnvResult lnv_media_player_set_loop_range(LnvMediaPlayer *player, int64_t start_ns, int64_t end_ns)
{
    LnvMediaPlayer *p = player;
    LnvResult r = LNV_OK;
    const bool lift = start_ns == 0 && end_ns == 0;
    if (p == NULL || start_ns < 0 || (!lift && (end_ns < start_ns || end_ns - start_ns < LNV_MP_MIN_LOOP_NS))) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!mp_is_owner_(p)) return LNV_ERR_WRONG_THREAD;
    if (p->cur == NULL) return LNV_ERR_PRECONDITION;

    lnv_mutex_lock(&p->mtx);
    {
        const int64_t heard_ns = mp_update_locked_(p).content_ns;
        if (!mp_is_usable_(p) && p->state != LNV_MEDIA_PLAYER_ENDED) {
            r = LNV_ERR_PRECONDITION;
        } else if (!lift && !mp_seekable_(p)) {
            r = LNV_ERR_UNSUPPORTED;
        } else if (!lift && p->duration_ns > 0 && end_ns > p->duration_ns) {
            r = LNV_ERR_INVALID_ARGUMENT;
        } else if (!lift || p->range_end_ns > 0) {
            p->range_start_ns = start_ns;
            p->range_end_ns = end_ns;
            p->range_in = !lift && heard_ns < end_ns;
            if (p->range_in && p->next != NULL && p->other->feed == p->next) mp_next_unfeed_locked_(p); /* it follows later */
            mp_end_rounds_locked_(p, heard_ns);
#if defined(LNV_HAS_AUDIO)
            /* The stream may have more than B already. */
            if (p->range_in && p->cur->d.dec != NULL && p->video_dec == NULL && !mp_line_is_void_(p) &&
                p->line->phase != MP_AUDIO_DONE &&
                (p->line->feed != p->cur || p->line->eos ||
                 p->cur->frame_pos > p->cur->start_frame + mp_audio_ns_to_frame_(p, end_ns))) {
                mp_set_anchor_locked_(p, heard_ns);
                p->audio_restart = true;
            }
#endif
            lnv_cond_broadcast(&p->cv_worker);
        }
    }
    lnv_mutex_unlock(&p->mtx);
    mp_audio_service_owner_(p);
    return r;
}

void lnv_media_player_close(LnvMediaPlayer *player)
{
    uint32_t i;
    if (player == NULL) return;
    mp_worker_stop_and_join_(player, true);
    for (i = 0u; i < LNV_MP_ITEMS; ++i) { /* the next items that are being opened */
        if (player->items[i].thread != NULL) lnv_thread_join(player->items[i].thread);
        player->items[i].thread = NULL;
    }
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
    player->seek_device_lost = false;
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
    player->range_start_ns = 0;
    player->range_end_ns = 0;
    if (player->state != LNV_MEDIA_PLAYER_IDLE) {
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_IDLE, 0);
    }
    mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ITEM_STARTED);
    mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ITEM_RELEASED);
    mp_drop_events_locked_(player, LNV_MEDIA_EVENT_ITEM_FAILED);
    player->cur = NULL;
    player->next = NULL;
    player->last = NULL;
    player->unstretch = false;
    player->line->feed = NULL;
    lnv_mutex_unlock(&player->mtx);

    for (i = 0u; i < LNV_MP_ITEMS; ++i) {
        if (player->items[i].role != MP_ITEM_FREE) mp_item_free_(player, &player->items[i]);
    }
    memset(player->items, 0, sizeof(player->items));
    player->source = NULL;
}

#if defined(LNV_HAS_AUDIO)
/* `was_running`: the worker is to run afterwards; it can be stopped already. `*out_again`: the next item has begun
 * meanwhile, and nothing has been changed. */
static LnvResult mp_output_change_(LnvMediaPlayer *p, LnvAudioOutput *output, LnvAudioBus bus, bool bitperfect,
                                   bool no_stretch, bool was_running, bool *out_again)
{
    LnvAudioOutput *old_output = p->audio_output;
    const MpLine_ *line = p->line;
    LnvAudioStream old_stream = p->line->stream, stream = {0u};
    LnvAudioDsp old_dsp = p->line->stretch;
    MpItem_ *it = p->cur;
    MpDecoder_ dec, old;
    LnvResult r = LNV_OK;

    *out_again = false;
    memset(&dec, 0, sizeof(dec));
    memset(&old, 0, sizeof(old));

    /* First the new stream: if the output does not take it, nothing has happened. The mixer takes the samples of any
     * decoder, a BITPERFECT output only those of the file. */
    if (output != NULL && it != NULL && p->audio_track_index < it->source->track_count) {
        const LnvAudioSpec *native = &it->source->track.native_spec;
        LnvAudioSpec spec = p->line->spec;
        const bool reopen = it->d.dec == NULL || (bitperfect && it->d.dec->output_spec.format != native->format);
        if (reopen && !it->source->reader.is_seekable) return LNV_ERR_UNSUPPORTED; /* it would begin at the start */
        if (it->d.dec != NULL) { /* else no sound has to go on after an error, and the new decoder is asked first */
            const LnvAudioSpec has = it->d.dec->output_spec;
            spec = has;
            if (reopen) {
                LnvMediaAudioDecoderDesc ad = mp_audio_decoder_desc_(bitperfect);
                r = lnv_media_negotiate_spec_(p->ctx, native, &ad, &spec);
                if (r != LNV_OK) return r;
                spec.channels = has.channels; /* the header need not be right, the decoder is */
                spec.sample_rate = has.sample_rate;
            }
            r = mp_audio_make_stream_(p, output, bus, bitperfect, &spec, &stream);
            if (r != LNV_OK) return r;
        }
        if (reopen) {
            int64_t reader_at;
            mp_worker_stop_and_join_(p, false);
            reader_at = mp_reader_go_(it->source, 0, LNV_MEDIA_SEEK_CUR);
            r = mp_decoder_replace_(p, it, bitperfect, &dec);
            if (r == LNV_OK && (stream.id == 0u || !mp_same_format_(&dec.dec->output_spec, &spec))) {
                lnv_audio_stream_destroy(output, stream);
                stream.id = 0u;
                r = mp_audio_make_stream_(p, output, bus, bitperfect, &dec.dec->output_spec, &stream);
            }
            if (r != LNV_OK) mp_decoder_replaced_not_(p, it, &dec, reader_at);
        }
    }

    /* The worker uses the stream under this lock only. After it nobody but this function knows the old one. */
    lnv_mutex_lock(&p->mtx);
    if (r == LNV_OK) {
        mp_set_anchor_locked_(p, mp_clock_locked_(p, 0).content_ns); /* what is heard now */
        if (p->cur != it && dec.dec != NULL && p->cur->source == it->source) it = p->cur; /* another part of the file */
        *out_again = (p->cur != it && (dec.dec != NULL || bitperfect)) || p->line != line;
    }
    if (was_running && !*out_again) {
        LnvResult wr = mp_worker_start_(p);
        if (wr != LNV_OK) mp_fail_locked_(p, wr, "media worker start failed");
        if (r == LNV_OK) r = wr;
    }
    if (r == LNV_OK && !*out_again) {
        const bool restart = p->audio_restart;
        /* The clock goes on from the current item, at the full volume. */
        mp_last_drop_locked_(p);
        if (p->next != NULL && p->other->feed == p->next) mp_next_unfeed_locked_(p);
        mp_other_destroy_locked_(p);
        p->audio_output = output;
        p->audio_bus = bus;
        p->audio_output_bitperfect = bitperfect;
        p->audio_output_no_stretch = no_stretch;
        mp_audio_use_stream_locked_(p, stream);
        if (dec.dec != NULL) {
            old = it->d;
            it->d = dec;
            it->pre_frames = 0u;
            it->pre_used = 0u;
            p->line->spec = dec.dec->output_spec;
            if (old.dec == NULL) { /* the items had no decoder up to now */
                mp_item_set_frames_(it, p->line->spec.sample_rate);
                mp_line_reset_locked_(p, p->anchor_content_ns);
                p->line->phase = MP_AUDIO_FEEDING;
                p->line->end_ns = 0;
                if (p->next != NULL && p->next->shared) mp_item_set_frames_(p->next, p->line->spec.sample_rate);
                else if (p->next != NULL) p->next->ready = false;
            }
        }
        p->audio_restart = stream.id != 0u || restart;
        if (p->next != NULL && bitperfect && p->line->feed == p->next) { /* not to begin with floats before the restart */
            mp_line_take_back_locked_(p);
            mp_next_unfeed_locked_(p);
        }
        if (p->next != NULL && p->next->d.dec != NULL && !p->next->preparing) {
            if (bitperfect && p->next->d.dec->output_spec.format != p->next->source->track.native_spec.format) {
                p->next->ready = false; /* mp_prepare_ opens another decoder */
            } else if (!mp_source_goes_back_(p->next->source)) {
                p->next->ready = true; /* mp_prepare_ has not got to that yet; the first sound could not be read again */
            }
        }
        mp_update_rate_mute_locked_(p);
        lnv_cond_broadcast(&p->cv_worker);
    }
    lnv_mutex_unlock(&p->mtx);

    if (r != LNV_OK || *out_again) {
        if (dec.dec != NULL && *out_again) { /* that item is over, and no worker is running */
            mp_decoder_close_(p, &dec);
            it->source->active_decoder = it->d.dec;
        } else if (dec.dec != NULL) { /* no worker: nothing reads any more */
            mp_decoder_replaced_not_(p, it, &dec, -1);
        }
        lnv_audio_stream_destroy(output, stream);
        return r;
    }
    lnv_audio_dsp_destroy(old_output, old_dsp);
    lnv_audio_stream_destroy(old_output, old_stream);
    mp_decoder_close_(p, &old);
    return LNV_OK;
}
#endif

LnvResult lnv_media_player_set_audio_output(LnvMediaPlayer *player, LnvAudioOutput *output, LnvAudioBus bus)
{
    LnvMediaPlayer *p = player;
    LnvResult r;
    bool bitperfect, no_stretch, changed;
    if (p == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(p)) return LNV_ERR_WRONG_THREAD;
    r = mp_output_check_(output, &bus, &bitperfect, &no_stretch);
    if (r != LNV_OK) return r;
    if (output == p->audio_output && bus.id == p->audio_bus.id) return LNV_OK;
    lnv_mutex_lock(&p->mtx); /* the next item can fail at any time */
    changed = p->volume != 1.0f || (p->cur != NULL && p->cur->gain != 1.0f) ||
              (p->next != NULL && (p->next->gain != 1.0f || p->next->overlap_ns != 0));
    lnv_mutex_unlock(&p->mtx);
    if (bitperfect && changed) return LNV_ERR_PRECONDITION; /* a quiet player must not get loud */
#if defined(LNV_HAS_AUDIO)
    {
        const bool was_running = p->worker_running;
        bool again;
        do {
            r = mp_output_change_(p, output, bus, bitperfect, no_stretch, was_running, &again);
        } while (r == LNV_OK && again);
        if (was_running && !p->worker_running) { /* refused in the second turn */
            lnv_mutex_lock(&p->mtx);
            if (p->state != LNV_MEDIA_PLAYER_ERROR && mp_worker_start_(p) != LNV_OK) {
                mp_fail_locked_(p, LNV_ERR_OUT_OF_MEMORY, "media worker start failed");
            }
            lnv_mutex_unlock(&p->mtx);
        }
        if (r != LNV_OK) return r;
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

static bool mp_item_is_part_(const MpItem_ *it)
{
    return it->start_ns > 0 || it->end_ns > 0;
}

/* Whether there is a next item, or one that is a part of a file. It can fail at any time, on another thread. */
static bool mp_has_next_(LnvMediaPlayer *p, bool part)
{
    bool r;
    lnv_mutex_lock(&p->mtx);
    r = p->next != NULL && (!part || mp_item_is_part_(p->next));
    lnv_mutex_unlock(&p->mtx);
    return r;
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
    if (r != LNV_OK && p->video_dec == NULL && p->cur->d.dec == NULL) {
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

/* UINT32_MAX: no pictures. The new decoder goes on where the time is. */
static LnvResult mp_change_video_decoder_(LnvMediaPlayer *player, uint32_t track_index)
{
    LnvResult r;
    const bool was_running = mp_begin_track_change_(player);
    player->video_track_index = track_index;
    player->video_off = track_index == UINT32_MAX;
    r = mp_open_video_decoder_owner_(player);
    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    player->video_eof = (player->video_dec == NULL);
    player->video_end_ns = 0;
    mp_video_forget_locked_(player);
#if defined(LNV_HAS_AUDIO)
    /* From now on the decoder of the sound turns at B itself, and it may have passed that. */
    if (player->video_dec == NULL && player->range_end_ns > 0 && player->cur->d.dec != NULL) player->audio_restart = true;
#endif
    lnv_mutex_unlock(&player->mtx);
    return mp_end_track_change_(player, was_running, r, player->video_dec != NULL, "video track open failed");
}

LnvResult lnv_media_player_select_video_track(LnvMediaPlayer *player, uint32_t track_index)
{
    LnvResult r;
    bool device_lost;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;
    if (track_index != UINT32_MAX && track_index >= player->source->video_track_count) {
        return LNV_ERR_NOT_FOUND;
    }
    /* Pictures of a part, or at the seam of two items, are RFC-0019 §9.4. */
    if (track_index != UINT32_MAX && (mp_has_next_(player, false) || mp_item_is_part_(player->cur))) return LNV_ERR_UNSUPPORTED;

    lnv_mutex_lock(&player->mtx);
    device_lost = (player->state == LNV_MEDIA_PLAYER_DEVICE_LOST);
    lnv_mutex_unlock(&player->mtx);

    if (mp_track_change_refused_(player, track_index,
                                 track_index == player->video_track_index &&
                                     (player->video_dec != NULL || device_lost),
                                 &r)) {
        return r;
    }

    if (device_lost) {
        /* Keep DEVICE_LOST and defer opening the GPU video decoder until on_device_restored (KI-1249). */
        lnv_mutex_lock(&player->mtx);
        player->video_track_index = track_index;
        player->video_off = (track_index == UINT32_MAX);
        player->video_eof = (track_index == UINT32_MAX);
        player->generation++;
#if defined(LNV_HAS_AUDIO)
        if (player->video_off && player->range_end_ns > 0 && player->cur->d.dec != NULL) player->audio_restart = true;
#endif
        lnv_mutex_unlock(&player->mtx);
        return LNV_OK;
    }

    return mp_change_video_decoder_(player, track_index);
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
    if (track_index == UINT32_MAX && mp_has_next_(player, false)) return LNV_ERR_UNSUPPORTED;

    if (mp_track_change_refused_(player, track_index,
                                 track_index == player->audio_track_index && player->cur->d.dec != NULL, &r)) {
        return r;
    }

    if (player->audio_output == NULL && track_index != UINT32_MAX && player->cur->d.dec != NULL) {
        lnv_mutex_lock(&player->mtx);
        player->audio_track_index = track_index; /* the decoder of the last output goes on without sound; none can be opened now */
        player->generation++;
        lnv_mutex_unlock(&player->mtx);
        return LNV_OK;
    }

    was_running = mp_begin_track_change_(player);
    if (mp_track_change_refused_(player, track_index, player->cur->d.dec != NULL, &r)) { /* the next item has begun */
        return mp_end_track_change_(player, was_running, r, false, "audio track open failed");
    }
    player->audio_track_index = track_index;
    r = mp_audio_open_owner_(player);
    return mp_end_track_change_(player, was_running, r, player->cur->d.dec != NULL, "audio track open failed");
}

LnvResult lnv_media_player_set_subtitle_track(LnvMediaPlayer *player,
                                              const LnvMediaSubtitleTrack *track)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (track != NULL && ((player->cur != NULL && mp_item_is_part_(player->cur)) || mp_has_next_(player, true))) {
        return LNV_ERR_UNSUPPORTED;
    }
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
        (player->video_dec == NULL && player->cur->d.dec == NULL &&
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
    (void)mp_clock_locked_(player, 0); /* the next item may have begun */
    if (mp_seekable_(player)) {
        mp_post_seek_locked_(player, 0, LNV_MEDIA_SEEK_FAST, false);
    } else if (player->state != LNV_MEDIA_PLAYER_READY) { /* READY: nothing has been played yet */
        player->needs_reopen = true;
        player->seek_pending = false;
        player->seek_seq++;
        player->line->phase = MP_AUDIO_DONE; /* the worker has nothing more to do */
        player->video_eof = true;
        mp_video_q_clear_locked_(player);
        mp_line_reset_locked_(player, 0);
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
    (void)mp_clock_locked_(player, 0); /* the next item may have begun, and then its times count */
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
    player->unstretch = false;
    if (mp_rate_is_1_(player) && player->line->stretch.id != 0u && player->last != NULL) {
        player->unstretch = true; /* not in the middle of a fade: see mp_other_service_owner_ */
    } else if (mp_rate_is_1_(player) && player->line->stretch.id != 0u && mp_can_restart_locked_(player)) {
        /* What the stretcher holds is decoded again, and the reset takes it off: it would change the sound also at 1x,
         * and it takes a hundred times as long as playing without it. Not if the next item would be lost for it. */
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
    if (player->line->stream.id != 0u) (void)lnv_audio_stream_set_gain(player->audio_output, player->line->stream, gain);
    if (player->other->stream.id != 0u) (void)lnv_audio_stream_set_gain(player->audio_output, player->other->stream, gain);
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_set_muted(LnvMediaPlayer *player, bool muted)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    player->user_muted = muted;
#if defined(LNV_HAS_AUDIO)
    if (player->line->stream.id != 0u) (void)lnv_audio_stream_set_muted(player->audio_output, player->line->stream, muted);
    if (player->other->stream.id != 0u) (void)lnv_audio_stream_set_muted(player->audio_output, player->other->stream, muted);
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
    out_pos->item_id = player->cur != NULL ? player->cur->id : 0u;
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
    lnv_mutex_unlock(&player->mtx);
    if (!player->worker_running) mp_items_tidy_(player);
    lnv_mutex_lock(&player->mtx);
    if (player->ev_count > 0u) {
        *out_event = player->events[player->ev_head];
        player->ev_head = (player->ev_head + 1u) % LNV_MP_EVENT_CAP;
        player->ev_count--;
        has = true;
    }
    lnv_mutex_unlock(&player->mtx);
    return has;
}

#if defined(LNV_HAS_GPU)
static void mp_pres_touch_current_slot_(LnvMediaPlayer *p)
{
    /* Refresh last_used_frame whenever the presented slot is handed out again (KI-1244). */
    if (p->gpu != NULL && p->current_presented.has_frame && p->current_slot >= 0 &&
        (uint32_t)p->current_slot < LNV_MP_PRES_RING_MAX && p->pres_ring[p->current_slot].allocated) {
        p->pres_ring[p->current_slot].last_used_frame = lnv_gpu_current_frame(p->gpu);
    }
}
#endif

LnvResult lnv_media_player_acquire_frame(LnvMediaPlayer *player, int64_t t_present_ns,
                                         LnvMediaPresentedFrame *out_frame)
{
    MpClock_ now;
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
    now = mp_clock_locked_(player, t_present_ns);
    target_content_ns = now.content_ns;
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
    mp_check_end_locked_(player, target_content_ns, now.host_ns);
    lnv_cond_broadcast(&player->cv_worker);
    lnv_mutex_unlock(&player->mtx);

    if (chosen == NULL) {
        /* Steady-state reuse across high-refresh display vblanks: zero upload/copy, zero allocation. */
#if defined(LNV_HAS_GPU)
        mp_pres_touch_current_slot_(player);
#endif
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
                mp_pres_touch_current_slot_(player);
                *out_frame = player->current_presented;
                out_frame->changed = false;
                return LNV_OK;
            }

            r = mp_pres_slot_upload_or_copy_(player, &player->pres_ring[chosen_slot], chosen, &fi);
            if (r != LNV_OK) {
                lnv_media_video_frame_release(chosen);
                if (r == LNV_ERR_UNSUPPORTED && fi.is_gpu_backed && player->source->reader.is_seekable) {
                    /* Only now that there is a picture is it known that the device cannot read what the decoder gives. From here on the
                     * CPU copies them, instead of none being seen (KI-2172). */
                    player->frames_by_cpu = true;
                    lnv_mutex_lock(&player->mtx);
                    mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW, target_content_ns, LNV_OK, true,
                                           LNV_MEDIA_HW_FALLBACK_DRIVER_ERROR, "the device cannot read the pictures of the decoder");
                    lnv_mutex_unlock(&player->mtx);
                    r = mp_change_video_decoder_(player, player->video_track_index);
                    if (r != LNV_OK) return r;
                    mp_pres_touch_current_slot_(player);
                    *out_frame = player->current_presented;
                    out_frame->changed = false;
                    return LNV_OK;
                }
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
            (void)lnv_media_video_frame_hdr(chosen, &pf.yuv.primaries, &pf.yuv.hdr);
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

    lnv_mutex_lock(&player->mtx);
    if (player->state == LNV_MEDIA_PLAYER_DEVICE_LOST) {
        lnv_mutex_unlock(&player->mtx);
        return LNV_OK; /* told twice: keep the state to come back to */
    }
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
    player->seek_device_lost = false;
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_DEVICE_LOST, cns);
    mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_DEVICE_LOST_PAUSED, cns, LNV_OK, true,
                           LNV_MEDIA_HW_FALLBACK_NONE, "GPU device lost");
    lnv_mutex_unlock(&player->mtx);
    mp_audio_service_owner_(player);
    return LNV_OK;
}

static void mp_restore_rollback_owner_(LnvMediaPlayer *player)
{
    mp_pres_ring_destroy_all_(player);
    if (player->video_dec != NULL) {
        lnv_media_video_decoder_destroy(player->video_dec);
        player->video_dec = NULL;
    }
    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    player->seek_pending = false;
    player->video_eof = true;
    player->video_end_ns = 0;
    mp_video_forget_locked_(player);
    mp_set_anchor_locked_(player, player->resume_pts_ns);
    player->state = LNV_MEDIA_PLAYER_DEVICE_LOST;
    lnv_mutex_unlock(&player->mtx);
    mp_audio_service_owner_(player);
}

LnvResult lnv_media_player_on_device_restored(LnvMediaPlayer *player)
{
    LnvResult r;
    LnvMediaPlayerState st;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    lnv_mutex_lock(&player->mtx);
    st = player->state;
    lnv_mutex_unlock(&player->mtx);
    if (st != LNV_MEDIA_PLAYER_DEVICE_LOST) return LNV_ERR_PRECONDITION;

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
    if (r != LNV_OK) {
        mp_restore_rollback_owner_(player);
        return r;
    }

    /* Seek exact to resume_pts_ns and restore playback state (RFC-0019 §5.3.3). A change of the track or the rate in the
     * meantime has asked for a jump to the same place. */
    lnv_mutex_lock(&player->mtx);
    player->seek_pending = false;
    player->seek_device_lost = false;
    lnv_mutex_unlock(&player->mtx);
    r = mp_worker_exec_seek_(player, player->resume_pts_ns, LNV_MEDIA_SEEK_EXACT, player->seek_announce,
                             player->seek_seq);
    if (r != LNV_OK) {
        mp_restore_rollback_owner_(player);
        return r;
    }

    /* Start the worker while holding mtx so a thread-creation failure rolls back cleanly without
     * leaving DEVICE_LOST or emitting DEVICE_RESTORED (KI-1249). */
    lnv_mutex_lock(&player->mtx);
    r = mp_worker_start_(player);
    if (r == LNV_OK) {
        player->seek_announce = false;
        mp_set_state_locked_(player, player->resume_state, player->anchor_content_ns);
        mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, player->anchor_content_ns, LNV_OK, false,
                               LNV_MEDIA_HW_FALLBACK_NONE, "GPU device restored");
    }
    lnv_mutex_unlock(&player->mtx);
    if (r != LNV_OK) {
        mp_restore_rollback_owner_(player);
        return r;
    }

    mp_audio_service_owner_(player);
    return LNV_OK;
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
