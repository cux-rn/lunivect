/*
 * Lunivect Audio - internal data structures, lock-free rings, graph snapshot, and backend SPI.
 * SPDX-License-Identifier: MIT
 *
 * Depends ONLY on Core (tools/checks/modules.json).
 */
#ifndef LUNIVECT_AUDIO_INTERNAL_H
#define LUNIVECT_AUDIO_INTERNAL_H

#include "lunivect/audio.h"

#include <math.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== Internal Constants ===================================================================== */

#define LNV_AUDIO_MAX_TAPS              16u
#define LNV_AUDIO_MAX_DSPS              128u
#define LNV_AUDIO_CMD_RING_CAP          512u   /* power of 2 */
#define LNV_AUDIO_RT_EVENT_RING_CAP     256u   /* power of 2 */
#define LNV_AUDIO_CLOCK_HIST_CAP        512u   /* power of 2; >= 2.7 s @ 48 kHz / 256 frames */
#define LNV_AUDIO_CLOCK_HIST_MASK       (LNV_AUDIO_CLOCK_HIST_CAP - 1u)
#define LNV_AUDIO_MAX_RT_BLOCK_FRAMES   4096u  /* chunk size for RT scratch buffers (no heap in callback) */
#define LNV_AUDIO_SNAPSHOT_POOL_SIZE    8u     /* pre-allocated snapshots so destroy paths never allocate */
#define LNV_AUDIO_GAIN_RAMP_MS          5.0f   /* 5 ms linear ramp to prevent zipper noise */
#define LNV_AUDIO_RESAMPLER_QUALITY     8      /* SpeexDSP Q8 default (ADR-0016) */
#define LNV_AUDIO_MAX_OVERLAP_NS        30000000000LL /* lnv_audio_stream_follow (RFC-0036 §3.1, §4) */

#define LNV_AUDIO_PLATFORM_WIN32   0u
#define LNV_AUDIO_PLATFORM_MACOS   1u
#define LNV_AUDIO_PLATFORM_LINUX   2u
#define LNV_AUDIO_PLATFORM_ANDROID 3u
#define LNV_AUDIO_PLATFORM_OFFLINE 4u

/* ==== Bit-Cast Helpers for Relaxed-Atomic Seqlock Payloads (C11/TSan UB-free) ================ */

LNV_INLINE uint32_t lnv_audio_f32_to_u32_(float f)
{
    uint32_t u = 0u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

LNV_INLINE float lnv_audio_u32_to_f32_(uint32_t u)
{
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

/* ==== Generational Handle Helpers (matches Core LnvHandleTable layout) ======================= */

LNV_INLINE uint64_t lnv_audio_handle_make_(uint32_t slot, uint32_t gen, uint32_t tag)
{
    return (((uint64_t)(slot + 1u)) << 32)
         | (((uint64_t)(gen & 0xFFFFFFu)) << 8)
         | ((uint64_t)(tag & 0xFFu));
}

LNV_INLINE uint32_t lnv_audio_handle_slot_(uint64_t id)
{
    uint32_t s = (uint32_t)(id >> 32);
    return s > 0u ? (s - 1u) : UINT32_MAX;
}

LNV_INLINE uint32_t lnv_audio_handle_gen_(uint64_t id)
{
    return (uint32_t)((id >> 8) & 0xFFFFFFu);
}

LNV_INLINE uint32_t lnv_audio_handle_tag_(uint64_t id)
{
    return (uint32_t)(id & 0xFFu);
}

/* ==== Format & Spec Helpers ================================================================== */

LNV_INLINE uint32_t lnv_audio_format_bytes_(LnvAudioFormat fmt)
{
    switch (fmt) {
    case LNV_AUDIO_FMT_S16:        return 2u;
    case LNV_AUDIO_FMT_S24_PACKED: return 3u;
    case LNV_AUDIO_FMT_S32:        return 4u;
    case LNV_AUDIO_FMT_F32:        return 4u;
    default:                       return 0u;
    }
}

LNV_INLINE uint32_t lnv_audio_format_bits_(LnvAudioFormat fmt)
{
    return lnv_audio_format_bytes_(fmt) * 8u;
}

LNV_INLINE bool lnv_audio_format_is_integer_(LnvAudioFormat fmt)
{
    return fmt == LNV_AUDIO_FMT_S16
        || fmt == LNV_AUDIO_FMT_S24_PACKED
        || fmt == LNV_AUDIO_FMT_S32;
}

LNV_INLINE uint32_t lnv_audio_effective_valid_bits_(LnvAudioSpec spec)
{
    uint32_t cbits = lnv_audio_format_bits_(spec.format);
    if (cbits == 0u) return 0u;
    if (spec.valid_bits == 0u) return cbits;
    return spec.valid_bits;
}

LNV_INLINE bool lnv_audio_spec_valid_(LnvAudioSpec spec)
{
    uint32_t cbits = lnv_audio_format_bits_(spec.format);
    if (cbits == 0u) return false;
    if (spec.sample_rate < LNV_AUDIO_MIN_SAMPLE_RATE || spec.sample_rate > LNV_AUDIO_MAX_SAMPLE_RATE) {
        return false;
    }
    if (spec.channels == 0u || spec.channels > LNV_AUDIO_MAX_CHANNELS) {
        return false;
    }
    if (spec.valid_bits != 0u) {
        if (spec.format == LNV_AUDIO_FMT_F32 && spec.valid_bits != 32u) return false;
        if (spec.valid_bits > cbits) return false;
        if (spec.valid_bits != 16u && spec.valid_bits != 24u && spec.valid_bits != 32u) return false;
    }
    return true;
}

/* True iff `src` can pass bit-exactly into `dev` (exact match or lossless zero-pad widening). */
LNV_INLINE bool lnv_audio_bitperfect_specs_compatible_(LnvAudioSpec src, LnvAudioSpec dev)
{
    uint32_t src_bits;
    uint32_t dev_bits;
    if (!lnv_audio_format_is_integer_(src.format) || !lnv_audio_format_is_integer_(dev.format)) {
        return false;
    }
    if (src.sample_rate != dev.sample_rate || src.channels != dev.channels) {
        return false;
    }
    src_bits = lnv_audio_effective_valid_bits_(src);
    dev_bits = lnv_audio_effective_valid_bits_(dev);
    if (src.format == dev.format) {
        return dev_bits >= src_bits;
    }
    /* Lossless zero-padded widening only: S16 -> S32, S24_PACKED -> S32 (valid_bits >= 24). */
    if (src.format == LNV_AUDIO_FMT_S16 && dev.format == LNV_AUDIO_FMT_S32 && dev_bits >= 16u) {
        return true;
    }
    if (src.format == LNV_AUDIO_FMT_S24_PACKED && dev.format == LNV_AUDIO_FMT_S32 && dev_bits >= 24u) {
        return true;
    }
    return false;
}

/* ==== BITPERFECT Negotiation Verifier (ADR-0013 condition 2, unit-testable) ================== */

typedef struct LnvAudioBitperfectProbe_ {
    LnvAudioFormat internal_format;
    uint32_t       internal_channels;
    uint32_t       internal_sample_rate;
    uint32_t       internal_valid_bits;
    bool           is_exclusive;
    bool           converter_is_passthrough;
    bool           is_alsa_hw_device; /* Linux only: must be direct hw: device */
    uint32_t       platform_kind;     /* LNV_AUDIO_PLATFORM_* */
} LnvAudioBitperfectProbe_;

LnvResult lnv_audio_verify_bitperfect_negotiation_(LnvAudioSpec requested,
                                                   const LnvAudioBitperfectProbe_ *probe);

/* ==== RT Thread Debug Guard (used by SpeexDSP hooks and assertions) ========================== */

void lnv_audio_rt_thread_enter_(void);
void lnv_audio_rt_thread_leave_(void);
bool lnv_audio_in_rt_thread_(void);

/* ==== SpeexDSP 1.2.1 Resampler Wrapper (ADR-0016) ============================================ */

typedef struct LnvAudioResampler_ LnvAudioResampler_;

LnvResult lnv_audio_resampler_create_(const LnvAllocator *alloc,
                                      uint32_t channels,
                                      uint32_t in_rate,
                                      uint32_t out_rate,
                                      int quality,
                                      LnvAudioResampler_ **out_resampler);
void      lnv_audio_resampler_destroy_(LnvAudioResampler_ *r);
void      lnv_audio_resampler_reset_(LnvAudioResampler_ *r);
void      lnv_audio_resampler_process_(LnvAudioResampler_ *r,
                                       const float *in_interleaved, uint32_t *io_in_frames,
                                       float *out_interleaved, uint32_t *io_out_frames);
uint32_t  lnv_audio_resampler_input_latency_(const LnvAudioResampler_ *r);
uint32_t  lnv_audio_resampler_output_latency_(const LnvAudioResampler_ *r);

/* ==== Lock-Free Clock History, Commands, Events & RT State =================================== */

/* Relaxed-atomic fields so concurrent RT writes and owner reads are free of C11/TSan data-race UB. */
typedef struct LnvAudioClockEntry_ {
    LnvAtomicU64 device_frame_start;
    LnvAtomicU64 source_content_ns;
    LnvAtomicU32 playback_rate_bits;
    LnvAtomicU32 generation;
} LnvAudioClockEntry_;

/* One entry, as it is written and read. */
typedef struct LnvAudioClockAt_ {
    uint64_t device_frame_start;
    int64_t  source_content_ns;
    float    playback_rate;
    uint32_t generation;
} LnvAudioClockAt_;

/* `write_seq`: how many were ever written; `hist`: LNV_AUDIO_CLOCK_HIST_CAP entries. One thread writes. */
void lnv_audio_hist_write_(LnvAudioClockEntry_ *hist, LnvAtomicU64 *write_seq, const LnvAudioClockAt_ *at);
/* false: entry `seq` is being written over, or has been. */
bool lnv_audio_hist_read_(const LnvAudioClockEntry_ *hist, const LnvAtomicU64 *write_seq, uint64_t seq, LnvAudioClockAt_ *out);

/* One side of an overlap (RFC-0036 §4). In time rather than in frames, so that it stays as long on another device. */
typedef struct LnvAudioFollowFade_ {
    double            pos_ns;
    double            len_ns; /* 0 = there is none */
    LnvAudioFadeCurve curve;
} LnvAudioFollowFade_;

typedef struct LnvAudioStreamRt_ {
    /* Intrusive epoch-retirement links (owner-thread only; zero heap alloc on destroy). */
    struct LnvAudioStreamRt_ *retire_next;
    uint64_t                  retire_epoch;

    uint64_t       handle_id;
    uint32_t       slot_index;
    LnvAtomicU32   bus_index;       /* relaxed atomic: may be reparented if sub-bus is destroyed */
    LnvAudioSpec   source_spec;
    uint32_t       frame_bytes;

    /* Pre-allocated SPSC PCM ring (single feeder writes, single RT thread reads). */
    unsigned char *pcm_ring;
    uint32_t       ring_cap_frames; /* power of 2 */
    uint32_t       ring_mask;
    LnvAtomicU64   write_pos;       /* monotonic frames pushed by feeder */
    unsigned char  pad0_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    LnvAtomicU64   read_pos;        /* monotonic frames consumed by RT */
    unsigned char  pad1_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    LnvAtomicU64   eos_write_pos;   /* UINT64_MAX = not EOS; else monotonic write_pos where EOS starts */

    /* Debug concurrency detection on feeder methods. */
    LnvAtomicU32   feeder_in_flight;
    LnvAtomicU32   feeder_writing;

    /* Optional SpeexDSP resampler (NULL if source_rate == device_rate or BITPERFECT). */
    LnvAudioResampler_ *resampler;
    float              *resample_in_buf;
    uint32_t            resample_in_cap;
    float              *resample_out_buf;
    uint32_t            resample_out_cap;
    uint32_t            resampler_latency_frames;

    /* Pre-allocated scratch for stream-attached Stretch DSP (up to 2x tempo input; zero RT alloc). */
    float              *stretch_in_buf;
    uint32_t            stretch_in_cap;
    double              stretch_in_accum;

    /* Owner-only pending seek, gain/pan & disconnect state (NEVER touched by RT thread). */
    float               owner_gain_target;
    float               owner_pan;
    uint32_t            owner_seek_gen_counter;
    bool                owner_has_pending_seek;
    uint32_t            owner_pending_seek_gen;
    int64_t             owner_pending_seek_ns;
    bool                owner_disconnected_paused;
    bool                owner_goes_on;     /* paused because the system took the sound: it plays again if the system says so */
    uint64_t            owner_count_base;  /* ring position of the last seek_reset or stop: frame 0 of the count */
    uint64_t            owner_follow_prev; /* the stream this one was told to wait for; 0 = none */
    uint32_t            owner_follow_seq;  /* how often it was told; it still waits while follow_done is less */
    uint32_t            owner_resets;      /* how many seek_resets and stops were posted */

    /* Owner-only copy of the last consistent RT summary snapshot (used when the seqlock read gives up). */
    LnvAudioStreamState owner_last_state;
    uint64_t            owner_last_frames_played;
    int64_t             owner_last_content_ns;
    uint64_t            owner_last_underrun_count;
    uint32_t            owner_last_generation;
    float               owner_last_rate;

    /* RT-owned playback state (mutated ONLY by RT thread via commands). */
    LnvAudioStreamState rt_state;
    float               rt_gain_current;
    float               rt_gain_target;
    float               rt_pan;
    bool                rt_muted;
    bool                rt_ended_notified;
    /* Click suppression (not in BITPERFECT mode): where the sound stops, its last value fades out; where it
     * starts in the middle, it fades in. */
    float               rt_fade_in;                          /* 0..1 factor on the stream; < 0: still waiting */
    bool                rt_dsps_empty;                       /* they give out silence before the new sound */
    float               rt_cut_fade;                         /* 1..0 factor on rt_cut_out */
    float               rt_cut_out[LNV_AUDIO_MAX_CHANNELS];  /* rt_last_out at the moment of the cut */
    float               rt_last_out[LNV_AUDIO_MAX_CHANNELS]; /* what the stream added to its bus in the last frame */
    float               rt_sim_rate;
    uint64_t            rt_frames_played;
    double              rt_content_ns_exact; /* content taken from the ring */
    double              rt_audible_ns;       /* content that has left the DSPs: behind the above by their latency */
    uint32_t            rt_resampler_flushed; /* source frames of silence fed to the resampler after EOS */
    double              rt_tail_frames;      /* device frames of silence fed to the stream DSPs after EOS */
    uint64_t            rt_underrun_count;
    uint32_t            rt_generation;
    uint64_t            rt_eos_pos; /* per-block RT snapshot of eos_write_pos (KI-1246) */

    /* Where the content is: `rt_dev_frames` frames at the device rate came out since the resampler was last empty,
     * at ring position `rt_dev_base`. Also written by the owner while a device change keeps the RT thread out. */
    uint64_t            rt_dev_base;
    uint64_t            rt_dev_frames;

    /* lnv_audio_stream_follow: this stream waits for `rt_follow_prev`, and `rt_follow_next` waits for this one. The
     * other side is looked up by its handle in every block, so it may be gone. */
    uint64_t            rt_follow_prev;    /* 0 = does not wait */
    uint64_t            rt_follow_next;    /* a hint: that stream says itself whether it still waits */
    uint64_t            rt_follow_frame;   /* ring position in `prev`; UINT64_MAX = its end */
    int64_t             rt_follow_overlap_ns;
    LnvAudioFadeCurve   rt_follow_curve;
    uint32_t            rt_follow_at;      /* frame from the start of this block at which it begins, from `prev` */
    uint32_t            rt_follow_seq;
    bool                rt_follow_hold;    /* was paused while it waits */
    bool                rt_follow_over;    /* its follower has taken its place: ENDED until a reset */
    LnvAudioFollowFade_ rt_follow_in;
    LnvAudioFollowFade_ rt_follow_out;
    LnvAtomicU32        follow_done;       /* the last rt_follow_seq that has begun or was called off (RT -> owner) */
    uint32_t            rt_resets;         /* how many of owner_resets have arrived */
    bool                rt_seek_wait;      /* KI-2282: RT-only; after SEEK_FLUSH wait until post-seek data or EOS arrives */
    LnvAtomicU32        ended_in;          /* rt_resets + 1 when it last came to ENDED; 0 = never (RT -> owner) */

    /* Single-writer (RT ONLY!) seqlock summary snapshot with relaxed-atomic payload fields. */
    LnvAtomicU64        snap_seq;
    LnvAtomicU32        snap_state;
    LnvAtomicU64        snap_frames_played;
    LnvAtomicU64        snap_content_ns;
    LnvAtomicU64        snap_underrun_count;
    LnvAtomicU32        snap_generation;
    LnvAtomicU32        snap_playback_rate_bits;

    /* 512-entry lock-free clock history ring (RT single-writer, owner reader). */
    LnvAtomicU64        hist_write_seq;
    LnvAudioClockEntry_ hist[LNV_AUDIO_CLOCK_HIST_CAP];

    /* KI-2005: follow seam tracking across post-seam underruns and mismatched bus DSP latencies. */
    double              rt_follow_dry_frames;      /* underrun silence fed to stream DSPs after seam frame */
    uint64_t            rt_follow_seam_dev;        /* device frame when seam exited stream DSPs */
    bool                rt_follow_seam_set;        /* true once rt_follow_seam_dev is recorded */
    bool                rt_follow_stopping;        /* prev still stops/fades after follower started early on a slower bus */
    uint64_t            rt_follow_stop_frame;
    int64_t             rt_follow_stop_overlap_ns;
    LnvAudioFadeCurve   rt_follow_stop_curve;
} LnvAudioStreamRt_;

typedef struct LnvAudioBusRt_ {
    /* Intrusive epoch-retirement links (owner-thread only; zero heap alloc on destroy). */
    struct LnvAudioBusRt_ *retire_next;
    uint64_t               retire_epoch;

    uint64_t     handle_id;
    uint32_t     slot_index;
    LnvAtomicU32 parent_index; /* UINT32_MAX for master (slot 0) */
    float        owner_gain_target; /* owner-only */
    float        gain_current;
    float        gain_target;
    bool         muted;
    bool         active;
} LnvAudioBusRt_;

typedef struct LnvAudioFftState_ LnvAudioFftState_;

typedef struct LnvAudioTapRt_ {
    /* Intrusive epoch-retirement links (owner-thread only; zero heap alloc on destroy). */
    struct LnvAudioTapRt_ *retire_next;
    uint64_t               retire_epoch;

    uint64_t          handle_id;
    uint32_t          slot_index;
    uint32_t          bus_index;
    uint32_t          channels;
    uint32_t          fft_size;
    LnvAudioFftWindow window;
    bool              a_weighting;
    float             smoothing;

    /* RT-owned smoothing accumulator (not shared). */
    float        rt_peak_lin[LNV_AUDIO_MAX_CHANNELS];
    float        rt_rms_lin[LNV_AUDIO_MAX_CHANNELS];

    /* Single-writer (RT ONLY!) seqlock meter snapshot with relaxed-atomic payload fields. */
    LnvAtomicU64 meter_seq;
    LnvAtomicU32 peak_lin_bits[LNV_AUDIO_MAX_CHANNELS];
    LnvAtomicU32 rms_lin_bits[LNV_AUDIO_MAX_CHANNELS];
    LnvAtomicU64 dropped_frames; /* atomic counter (single RT writer, owner reader) */

    /* Optional SPSC float sample ring (for FFT tap in T3-AUD-02; pre-allocated when fft_size > 0). */
    float       *sample_ring;
    uint32_t     ring_cap_frames;
    uint32_t     ring_mask;
    LnvAtomicU64 ring_write_pos;
    LnvAtomicU64 ring_read_pos;

    /* Owner-only FFT engine state (NEVER touched by RT thread). */
    LnvAudioFftState_ *fft_state;

    /* Owner-only copy of the last consistent meter snapshot (used when the seqlock read gives up). */
    float        owner_last_peak_lin[LNV_AUDIO_MAX_CHANNELS];
    float        owner_last_rms_lin[LNV_AUDIO_MAX_CHANNELS];
} LnvAudioTapRt_;

/* ==== DSP Node Runtime Structures (T3-AUD-02, RFC-0012 §5.4, ADR-0014) ======================= */

typedef struct LnvAudioDspRetireBlob_ {
    struct LnvAudioDspRetireBlob_ *next;
    uint64_t                       retire_cb_seq;
    void                         (*free_fn)(const LnvAllocator *alloc, void *ptr);
    void                          *ptr;
} LnvAudioDspRetireBlob_;

typedef struct LnvAudioEqBandCoeff_ {
    float b0;
    float b1;
    float b2;
    float a1;
    float a2;
    bool  active;
} LnvAudioEqBandCoeff_;

typedef struct LnvAudioEqConfig_ {
    LnvAudioDspRetireBlob_ retire_node; /* intrusive node so retiring never allocates */
    uint32_t               band_count;
    LnvAudioEqBandCoeff_   bands[LNV_AUDIO_MAX_EQ_BANDS];
} LnvAudioEqConfig_;

typedef struct LnvAudioEqState_ {
    uint32_t     max_bands;
    uint32_t     channels;
    uint32_t     sample_rate;
    LnvAtomicPtr active_cfg;    /* const LnvAudioEqConfig_ * */
    LnvAudioEqConfig_ *owner_cfg;
    float        z1[LNV_AUDIO_MAX_EQ_BANDS][LNV_AUDIO_MAX_CHANNELS];
    float        z2[LNV_AUDIO_MAX_EQ_BANDS][LNV_AUDIO_MAX_CHANNELS];
} LnvAudioEqState_;

typedef struct LnvAudioLimiterState_ {
    uint32_t     channels;
    uint32_t     sample_rate;
    uint32_t     max_lookahead_frames;
    uint32_t     delay_cap; /* power of 2 > max_lookahead_frames */
    uint32_t     delay_mask;

    /* Atomic scalar config (owner writes via seqlock, RT reads lock-free). */
    LnvAtomicU64 cfg_seq;
    LnvAtomicU32 ceiling_lin_bits;
    LnvAtomicU32 lookahead_frames;
    LnvAtomicU32 release_coeff_bits;

    /* Owner-side shadow copy for chain latency computation. */
    uint32_t     owner_lookahead_frames;

    /* Pre-allocated RT buffers (NEVER allocated on RT thread). */
    float       *delay_buf;   /* [delay_cap * channels] */
    uint64_t    *deque_idx;   /* [delay_cap] monotonic max-peak deque frame indices */
    float       *deque_val;   /* [delay_cap] monotonic max-peak deque peak amplitudes */
    uint32_t     deque_head;
    uint32_t     deque_tail;
    uint64_t     frame_cursor;
    float        rt_env_gain;
    uint32_t     rt_applied_lookahead;
    float        rt_ceiling_lin;      /* last consistent config seen by the RT thread */
    float        rt_release_coeff;
} LnvAudioLimiterState_;

typedef struct LnvAudioStretchInst_ LnvAudioStretchInst_;

typedef struct LnvAudioStretchState_ {
    uint32_t               channels;
    uint32_t               sample_rate;
    LnvAtomicPtr           active_inst; /* LnvAudioStretchInst_ * */
    LnvAudioStretchInst_  *owner_inst;
    bool                   owner_cheaper_mode;
    float                  owner_tempo;
    float                  owner_pitch_semitones;
    uint32_t               owner_input_latency;
    uint32_t               owner_output_latency;

    /* Atomic RT parameters (owner writes, RT reads). */
    LnvAtomicU32           tempo_bits;
    LnvAtomicU32           pitch_bits;
    LnvAtomicU32           reset_req_gen;

    /* RT-owned shadow to detect pitch changes & reset requests. */
    float                  rt_last_pitch;
    uint32_t               rt_seen_reset_gen;
    LnvAudioStretchInst_  *rt_last_inst;
} LnvAudioStretchState_;

typedef struct LnvAudioDspRt_ {
    /* Intrusive epoch-retirement links (owner-thread only; zero heap alloc on destroy). */
    struct LnvAudioDspRt_ *retire_next;
    uint64_t               retire_epoch;

    uint64_t        handle_id;
    uint32_t        slot_index;
    LnvAudioDspKind kind;
    bool            attached_to_stream;
    uint64_t        target_handle_id; /* stream or bus handle id */
    uint32_t        target_slot;      /* stream slot or bus slot */
    uint64_t        creation_order;   /* preserves chain execution order */

    bool            owner_bypass;
    LnvAtomicU32    bypass;           /* 0 = active, 1 = bypassed */

    LnvAudioEqState_      *eq;
    LnvAudioLimiterState_ *limiter;
    LnvAudioStretchState_ *stretch;
} LnvAudioDspRt_;

/* Immutable mixing graph snapshot swapped atomically by owner, reclaimed via epoch. */
typedef struct LnvAudioGraphSnapshot_ {
    /* Intrusive retirement links / pool metadata (owner-thread only). */
    struct LnvAudioGraphSnapshot_ *retire_next;
    uint64_t                       retire_epoch;
    bool                           is_pooled;
    bool                           pool_in_use;

    uint64_t           epoch;
    uint32_t           stream_count;
    LnvAudioStreamRt_ *streams[LNV_AUDIO_MAX_STREAMS];
    uint32_t           stream_dsp_counts[LNV_AUDIO_MAX_STREAMS];
    LnvAudioDspRt_    *stream_dsps[LNV_AUDIO_MAX_STREAMS][LNV_AUDIO_MAX_DSPS_PER_NODE];
    uint32_t           bus_count;
    uint32_t           bus_order[LNV_AUDIO_MAX_BUSES]; /* topological child -> parent, master last */
    LnvAudioBusRt_    *buses[LNV_AUDIO_MAX_BUSES];
    uint32_t           bus_dsp_counts[LNV_AUDIO_MAX_BUSES];
    LnvAudioDspRt_    *bus_dsps[LNV_AUDIO_MAX_BUSES][LNV_AUDIO_MAX_DSPS_PER_NODE];
    uint32_t           tap_count;
    LnvAudioTapRt_    *taps[LNV_AUDIO_MAX_TAPS];
    int64_t            dsp_latency_ns;
    bool               dsp_active;
    bool               is_resampled;
} LnvAudioGraphSnapshot_;

/* Lock-free command sent owner -> RT. */
typedef uint32_t LnvAudioCmdKind_;
#define LNV_AUDIO_CMD_PLAY          1u
#define LNV_AUDIO_CMD_PAUSE         2u
#define LNV_AUDIO_CMD_STOP          3u
#define LNV_AUDIO_CMD_SEEK_FLUSH    4u
#define LNV_AUDIO_CMD_STREAM_GAIN   5u
#define LNV_AUDIO_CMD_STREAM_PAN    6u
#define LNV_AUDIO_CMD_STREAM_MUTED  7u
#define LNV_AUDIO_CMD_BUS_GAIN      8u
#define LNV_AUDIO_CMD_BUS_MUTED     9u
#define LNV_AUDIO_CMD_STREAM_RATE   10u /* offline variable-rate clock test hook */
#define LNV_AUDIO_CMD_FOLLOW        11u

typedef struct LnvAudioCmd_ {
    LnvAudioCmdKind_ kind;
    uint64_t         target_id;
    uint64_t         other_id; /* FOLLOW: the stream before */
    uint64_t         u64_arg;  /* STOP, SEEK_FLUSH: drop the ring up to this write position; FOLLOW: ring position */
    int64_t          i64_arg;  /* seek content_ns / overlap_ns */
    float            f32_arg;  /* gain / pan / rate */
    uint32_t         u32_arg;  /* bool / new generation / curve; PLAY: it still waits for another stream */
} LnvAudioCmd_;

/* Lock-free event sent RT -> owner (drained only in lnv_audio_output_poll). */
typedef struct LnvAudioRtEvent_ {
    LnvAudioEventKind kind;
    uint64_t          stream_id;
    uint64_t          value;
} LnvAudioRtEvent_;

/* Fixed-address slot entries on LnvAudioOutput (RFC-0012 §2.2). */
typedef struct LnvAudioStreamSlot_ {
    LnvAtomicU32 generation; /* 0 = free; 1..0xFFFFFF = active */
    LnvAtomicPtr rt_ptr;     /* LnvAudioStreamRt_ * */
    bool         occupied;   /* owner-only */
    uint32_t     last_gen;   /* owner-only monotonic gen */
} LnvAudioStreamSlot_;

typedef struct LnvAudioBusSlot_ {
    bool            occupied;
    uint32_t        generation;
    LnvAudioBusRt_ *rt;
} LnvAudioBusSlot_;

typedef struct LnvAudioTapSlot_ {
    bool            occupied;
    uint32_t        generation;
    LnvAudioTapRt_ *rt;
} LnvAudioTapSlot_;

typedef struct LnvAudioDspSlot_ {
    bool            occupied;
    uint32_t        generation;
    LnvAudioDspRt_ *rt;
} LnvAudioDspSlot_;

/* ==== Backend SPI ============================================================================ */

typedef struct LnvAudioBackendVtbl_ LnvAudioBackendVtbl_;

struct LnvAudioEngine {
    LnvContext                 *ctx;
    const LnvAllocator         *alloc;
    uint64_t                    owner_thread_id;
    LnvAudioEngineFlags         flags;
    bool                        force_null_backend; /* test hook for TSan real-callback stress */
    bool                        sleeps;  /* the device runs only while something plays, and the system can take it: audio_session.c */
    LnvAtomicU32                session; /* LNV_AUDIO_SESSION_*, written by the threads of the system */
    uint32_t                    open_outputs;
    const LnvAudioBackendVtbl_ *backend;
    void                       *backend_data;
};

struct LnvAudioOutput {
    LnvAudioEngine      *engine;
    const LnvAllocator  *alloc;
    uint64_t             owner_thread_id;
    LnvAudioOutputDesc   desc;
    char                 device_id_copy[256];
    bool                 has_device_id;

    LnvAudioChainInfo    chain_info;
    bool                 disconnected;

    /* audio_session.c; all of it stays 0 unless the engine `sleeps`. */
    bool                 asleep;         /* the device stands still, and no RT thread runs */
    bool                 broken;         /* it has to be opened again */
    uint32_t             session_seen;
    int64_t              asleep_ns, failed_ns, quiet_since_ns;

    uint32_t             poll_depth;     /* > 0 while lnv_audio_output_poll dispatches on_event */
    bool                 close_deferred; /* lnv_audio_output_close called from inside on_event */
    bool                 resampler_reconfig_pending; /* stream resampler rebuild failed; retried by poll */
    LnvAtomicU32         backend_disconnect_flag; /* set by backend notification callback */
    LnvAtomicU32         backend_default_changed; /* set when default device switches in STANDARD */

    /* Fixed-address slot tables (base addresses never move during output lifetime). */
    LnvAudioStreamSlot_  streams[LNV_AUDIO_MAX_STREAMS];
    LnvAudioBusSlot_     buses[LNV_AUDIO_MAX_BUSES];
    LnvAudioTapSlot_     taps[LNV_AUDIO_MAX_TAPS];
    LnvAudioDspSlot_     dsps[LNV_AUDIO_MAX_DSPS];
    uint64_t             next_dsp_order;

    /* Pre-allocated snapshot pool + intrusive epoch retirement lists (ZERO alloc on destroy!). */
    LnvAudioGraphSnapshot_ *snapshot_pool; /* [LNV_AUDIO_SNAPSHOT_POOL_SIZE] */
    LnvAtomicPtr            active_graph;
    LnvAtomicU64            completed_epoch;
    LnvAtomicU64            rt_callback_seq; /* incremented SEQ_CST at end of every RT render */
    uint64_t                next_epoch;
    LnvAudioGraphSnapshot_ *owner_graph;
    bool                    graph_swap_pending;

    /* Intrusive retired lists (epoch assigned; freed once completed_epoch >= retire_epoch). */
    LnvAudioGraphSnapshot_ *retire_snapshots;
    LnvAudioStreamRt_      *retire_streams;
    LnvAudioBusRt_         *retire_buses;
    LnvAudioTapRt_         *retire_taps;
    LnvAudioDspRt_         *retire_dsps;
    LnvAudioDspRetireBlob_ *retire_dsp_blobs;

    /* Intrusive pending-retire lists (waiting for next successful graph swap under extreme OOM). */
    LnvAudioStreamRt_      *pending_retire_streams;
    LnvAudioBusRt_         *pending_retire_buses;
    LnvAudioTapRt_         *pending_retire_taps;
    LnvAudioDspRt_         *pending_retire_dsps;

    /* Lock-free command & RT event rings. */
    LnvSpscRing          cmd_ring;
    LnvSpscRing          rt_event_ring;

    /* Pre-allocated RT scratch buffers (ZERO heap alloc in callback). */
    float               *bus_scratch[LNV_AUDIO_MAX_BUSES];
    float               *stream_scratch;
    uint32_t             scratch_frames;

    /* Single-writer (RT ONLY!) seqlock clock publication -> owner LnvClockMap. */
    uint64_t             rt_total_device_frames;
    LnvAtomicU64         clock_snap_seq;
    LnvAtomicU64         clock_snap_host_ns;
    LnvAtomicU64         clock_snap_device_frames;
    LnvAtomicU64         clock_snap_device_latency_ns;
    LnvAtomicU64         clock_snap_dsp_latency_ns;
    uint64_t             clock_snap_seen_seq;
    LnvClockMap          clock_map;
    bool                 clock_map_seeded;
    uint32_t             clock_generation_offset;
    int64_t              last_device_latency_ns;
    int64_t              last_dsp_latency_ns;

    /* Offline simulation state (used only when LNV_AUDIO_ENGINE_OFFLINE). */
    int64_t              offline_host_ns;
    int64_t              offline_sim_latency_ns;
    double               offline_sim_clock_drift_ppm;
    int64_t              offline_sim_jitter_ns;
    LnvResult            offline_sim_start;      /* what output_start says */
    uint32_t             offline_starts, offline_stops;
    uint64_t             offline_rng_state;
    void               (*offline_after_follow_at_hook)(LnvAudioOutput *output, uint64_t stream_id, void *user);
    void                *offline_hook_user;

    void                *backend_output;
};

struct LnvAudioBackendVtbl_ {
    const char *name;
    LnvResult (*engine_init)(LnvAudioEngine *engine);
    void      (*engine_shutdown)(LnvAudioEngine *engine);
    LnvResult (*list_devices)(LnvAudioEngine *engine, LnvAudioDeviceInfo *out_devices,
                              uint32_t max, uint32_t *out_count);
    LnvResult (*probe_format)(LnvAudioEngine *engine, const char *device_id,
                              LnvAudioMode mode, LnvAudioSpec spec);
    LnvResult (*output_open)(LnvAudioOutput *output, const char *device_id, LnvAudioSpec req_spec);
    void      (*output_stop)(LnvAudioOutput *output);
    void      (*output_close)(LnvAudioOutput *output);
    LnvResult (*output_reopen)(LnvAudioOutput *output, const char *new_device_id, LnvAudioSpec req_spec);
    LnvResult (*set_hardware_volume)(LnvAudioOutput *output, float volume);
    int64_t   (*query_device_latency_ns)(LnvAudioOutput *output);
    LnvResult (*output_start)(LnvAudioOutput *output);       /* after output_stop, and the first time if the engine `sleeps` */
};

/* ==== The sound of a phone (audio_session.c) ================================================= */

#define LNV_AUDIO_SESSION_TAKEN_ 0x1u     /* somebody else has the sound: a call, an alarm, another player */
#define LNV_AUDIO_SESSION_GO_ON_ 0x2u     /* when it was given back: the system says to go on */
#define LNV_AUDIO_SESSION_AWAY_  0x4u     /* in the background, where this program may not play */
/* Where the counts begin. They say what has happened since the last look, also if it is over. */
#define LNV_AUDIO_SESSION_TAKINGS_ 3u
#define LNV_AUDIO_SESSION_GIVINGS_ 8u
#define LNV_AUDIO_SESSION_STOPS_   13u    /* the device has stopped by itself, or for the background */
#define LNV_AUDIO_SESSION_UNPLUGS_ 18u    /* headphones are gone */
#define LNV_AUDIO_SESSION_BREAKS_  23u    /* the audio service of the system has died, and all devices with it */
#define LNV_AUDIO_SESSION_FOR_GOOD_ 0x10000000u    /* with TAKEN_: it is not given back */

/* Any thread. */
void lnv_audio_session_taken_(LnvAtomicU32 *word, bool for_good);
void lnv_audio_session_given_(LnvAtomicU32 *word, bool go_on);
void lnv_audio_session_away_(LnvAtomicU32 *word, bool away);
void lnv_audio_session_stopped_(LnvAtomicU32 *word);
void lnv_audio_session_unplugged_(LnvAtomicU32 *word);
void lnv_audio_session_broken_(LnvAtomicU32 *word);

/* The owner, and only if the engine `sleeps`. */
bool lnv_audio_session_follow_(LnvAudioOutput *output);     /* in each poll; false: on_event has closed the output */
void lnv_audio_session_play_(LnvAudioOutput *output);       /* something is to be heard */

/* For the RT thread. While the output is asleep there is none: then the owner does what waits, and says what has become of it. */
bool lnv_audio_command_(LnvAudioOutput *output, const LnvAudioCmd_ *cmd);
void lnv_audio_do_commands_(LnvAudioOutput *output);

/* Of the engine, for audio_session.c. */
bool      lnv_audio_dispatch_event_(LnvAudioOutput *output, const LnvAudioEvent *ev);
void      lnv_audio_sync_clock_map_(LnvAudioOutput *output);
void      lnv_audio_clock_again_(LnvAudioOutput *output);
LnvResult lnv_audio_open_again_(LnvAudioOutput *output);

/* Backend vtables. */
const LnvAudioBackendVtbl_ *lnv_audio_backend_offline_(void);
const LnvAudioBackendVtbl_ *lnv_audio_backend_miniaudio_(void);

/* Real-time callback core (implemented in audio_mixer.c; STRICTLY RT-SAFE). */
void lnv_audio_rt_render_(LnvAudioOutput *output,
                          void *out_pcm,
                          uint32_t frame_count,
                          int64_t callback_host_ns,
                          int64_t device_latency_ns);

/* Internal stream/bus/tap/dsp destroy helpers (called by epoch reclamation & close). */
void lnv_audio_free_stream_rt_(const LnvAllocator *alloc, LnvAudioStreamRt_ *rt);
void lnv_audio_free_bus_rt_(const LnvAllocator *alloc, LnvAudioBusRt_ *rt);
void lnv_audio_free_tap_rt_(const LnvAllocator *alloc, LnvAudioTapRt_ *rt);
void lnv_audio_free_dsp_rt_(const LnvAllocator *alloc, LnvAudioDspRt_ *rt);
void lnv_audio_rebuild_chain_summary_(LnvAudioOutput *output);

/* ==== DSP Submodules (src/audio/dsp/) ======================================================== */

/* EQ (dsp_eq.c) */
LnvResult lnv_audio_eq_create_(const LnvAllocator *alloc, uint32_t max_bands,
                               uint32_t channels, uint32_t sample_rate,
                               LnvAudioEqState_ **out_eq);
void      lnv_audio_eq_destroy_(const LnvAllocator *alloc, LnvAudioEqState_ *eq);
LnvResult lnv_audio_eq_build_config_(const LnvAllocator *alloc, const LnvAudioEqState_ *eq,
                                     const LnvAudioEqBand *bands, uint32_t count,
                                     LnvAudioEqConfig_ **out_cfg);
void      lnv_audio_eq_free_config_(const LnvAllocator *alloc, void *ptr);
void      lnv_audio_eq_reset_rt_(LnvAudioEqState_ *eq);
void      lnv_audio_eq_process_rt_(LnvAudioEqState_ *eq, float *interleaved_f32, uint32_t frames);

/* Lookahead brickwall limiter (dsp_limiter.c) */
LnvResult lnv_audio_limiter_create_(const LnvAllocator *alloc, uint32_t channels, uint32_t sample_rate,
                                    LnvAudioLimiterState_ **out_lim);
void      lnv_audio_limiter_destroy_(const LnvAllocator *alloc, LnvAudioLimiterState_ *lim);
LnvResult lnv_audio_limiter_set_params_(LnvAudioLimiterState_ *lim, const LnvAudioLimiterParams *params);
void      lnv_audio_limiter_reset_rt_(LnvAudioLimiterState_ *lim);
void      lnv_audio_limiter_process_rt_(LnvAudioLimiterState_ *lim, float *interleaved_f32, uint32_t frames);
uint32_t  lnv_audio_limiter_latency_frames_(const LnvAudioLimiterState_ *lim);

/* Signalsmith Stretch wrapper (dsp_stretch.cpp; compiled when LNV_AUDIO_HAS_STRETCH=1) */
LnvResult lnv_audio_stretch_inst_create_(const LnvAllocator *alloc, uint32_t channels,
                                         uint32_t sample_rate, bool cheaper_mode,
                                         LnvAudioStretchInst_ **out_inst);
void      lnv_audio_stretch_inst_free_(const LnvAllocator *alloc, void *ptr);
LnvAudioDspRetireBlob_ *lnv_audio_stretch_inst_retire_node_(LnvAudioStretchInst_ *inst);
uint32_t  lnv_audio_stretch_inst_input_latency_(const LnvAudioStretchInst_ *inst);
uint32_t  lnv_audio_stretch_inst_output_latency_(const LnvAudioStretchInst_ *inst);
void      lnv_audio_stretch_inst_reset_rt_(LnvAudioStretchInst_ *inst);
void      lnv_audio_stretch_inst_set_pitch_rt_(LnvAudioStretchInst_ *inst, float semitones);
void      lnv_audio_stretch_inst_process_rt_(LnvAudioStretchInst_ *inst,
                                             const float *in_interleaved, uint32_t in_frames,
                                             float *out_interleaved, uint32_t out_frames);

/* ==== Analysis Submodules (src/audio/analysis/) ============================================== */

LnvResult lnv_audio_fft_create_(const LnvAllocator *alloc, uint32_t fft_size, uint32_t sample_rate,
                                LnvAudioFftWindow window, bool a_weighting, float smoothing,
                                LnvAudioFftState_ **out_fft);
void      lnv_audio_fft_destroy_(const LnvAllocator *alloc, LnvAudioFftState_ *fft);
LnvResult lnv_audio_fft_compute_tap_(LnvAudioTapRt_ *tap, float *out_bins_db,
                                     uint32_t bin_count, uint32_t *out_written);

/* Internal test hooks (non-LNV_API; used by tests/audio/). */
void      lnv_audio_offline_set_sim_latency_ns_(LnvAudioOutput *output, int64_t latency_ns);
void      lnv_audio_offline_set_sim_clock_drift_(LnvAudioOutput *output, double drift_ppm, int64_t jitter_ns);
void      lnv_audio_offline_trigger_disconnect_(LnvAudioOutput *output);
void      lnv_audio_offline_trigger_default_switch_(LnvAudioOutput *output, const char *new_device_id);
LnvResult lnv_audio_offline_set_stream_rate_(LnvAudioOutput *output, LnvAudioStream stream, float rate);
void      lnv_audio_offline_set_bitperfect_mismatch_on_default_(LnvAudioEngine *engine, bool mismatch);
LnvResult lnv_audio_engine_create_null_for_test_(LnvContext *ctx, LnvAudioEngine **out_engine);

LNV_EXTERN_C_END

#endif /* LUNIVECT_AUDIO_INTERNAL_H */
