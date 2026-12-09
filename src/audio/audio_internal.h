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
#define LNV_AUDIO_CMD_RING_CAP          512u   /* power of 2 */
#define LNV_AUDIO_RT_EVENT_RING_CAP     256u   /* power of 2 */
#define LNV_AUDIO_CLOCK_HIST_CAP        512u   /* power of 2; >= 2.7 s @ 48 kHz / 256 frames */
#define LNV_AUDIO_CLOCK_HIST_MASK       (LNV_AUDIO_CLOCK_HIST_CAP - 1u)
#define LNV_AUDIO_MAX_RT_BLOCK_FRAMES   4096u  /* chunk size for RT scratch buffers (no heap in callback) */
#define LNV_AUDIO_SNAPSHOT_POOL_SIZE    8u     /* pre-allocated snapshots so destroy paths never allocate */
#define LNV_AUDIO_GAIN_RAMP_MS          5.0f   /* 5 ms linear ramp to prevent zipper noise */
#define LNV_AUDIO_RESAMPLER_QUALITY     8      /* SpeexDSP Q8 default (ADR-0016) */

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

    /* Owner-only pending seek, gain/pan & disconnect state (NEVER touched by RT thread). */
    float               owner_gain_target;
    float               owner_pan;
    uint32_t            owner_seek_gen_counter;
    bool                owner_has_pending_seek;
    uint32_t            owner_pending_seek_gen;
    int64_t             owner_pending_seek_ns;
    bool                owner_disconnected_paused;

    /* RT-owned playback state (mutated ONLY by RT thread via commands). */
    LnvAudioStreamState rt_state;
    float               rt_gain_current;
    float               rt_gain_target;
    float               rt_pan;
    bool                rt_muted;
    bool                rt_ended_notified;
    float               rt_sim_rate;
    uint64_t            rt_frames_played;
    double              rt_content_ns_exact;
    uint64_t            rt_underrun_count;
    uint32_t            rt_generation;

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

typedef struct LnvAudioTapRt_ {
    /* Intrusive epoch-retirement links (owner-thread only; zero heap alloc on destroy). */
    struct LnvAudioTapRt_ *retire_next;
    uint64_t               retire_epoch;

    uint64_t     handle_id;
    uint32_t     slot_index;
    uint32_t     bus_index;
    uint32_t     channels;
    uint32_t     fft_size;
    float        smoothing;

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
} LnvAudioTapRt_;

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
    uint32_t           bus_count;
    uint32_t           bus_order[LNV_AUDIO_MAX_BUSES]; /* topological child -> parent, master last */
    LnvAudioBusRt_    *buses[LNV_AUDIO_MAX_BUSES];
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

typedef struct LnvAudioCmd_ {
    LnvAudioCmdKind_ kind;
    uint64_t         target_id;
    uint64_t         u64_arg; /* flush_to_write_pos */
    int64_t          i64_arg; /* seek content_ns */
    float            f32_arg; /* gain / pan / rate */
    uint32_t         u32_arg; /* bool / new generation */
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

/* ==== Backend SPI ============================================================================ */

typedef struct LnvAudioBackendVtbl_ LnvAudioBackendVtbl_;

struct LnvAudioEngine {
    LnvContext                 *ctx;
    const LnvAllocator         *alloc;
    uint64_t                    owner_thread_id;
    LnvAudioEngineFlags         flags;
    bool                        force_null_backend; /* test hook for TSan real-callback stress */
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
    LnvAtomicU32         backend_disconnect_flag; /* set by backend notification callback */
    LnvAtomicU32         backend_default_changed; /* set when default device switches in STANDARD */

    /* Fixed-address slot tables (base addresses never move during output lifetime). */
    LnvAudioStreamSlot_  streams[LNV_AUDIO_MAX_STREAMS];
    LnvAudioBusSlot_     buses[LNV_AUDIO_MAX_BUSES];
    LnvAudioTapSlot_     taps[LNV_AUDIO_MAX_TAPS];

    /* Pre-allocated snapshot pool + intrusive epoch retirement lists (ZERO alloc on destroy!). */
    LnvAudioGraphSnapshot_ *snapshot_pool; /* [LNV_AUDIO_SNAPSHOT_POOL_SIZE] */
    LnvAtomicPtr            active_graph;
    LnvAtomicU64            completed_epoch;
    uint64_t                next_epoch;
    LnvAudioGraphSnapshot_ *owner_graph;
    bool                    graph_swap_pending;

    /* Intrusive retired lists (epoch assigned; freed once completed_epoch >= retire_epoch). */
    LnvAudioGraphSnapshot_ *retire_snapshots;
    LnvAudioStreamRt_      *retire_streams;
    LnvAudioBusRt_         *retire_buses;
    LnvAudioTapRt_         *retire_taps;

    /* Intrusive pending-retire lists (waiting for next successful graph swap under extreme OOM). */
    LnvAudioStreamRt_      *pending_retire_streams;
    LnvAudioBusRt_         *pending_retire_buses;
    LnvAudioTapRt_         *pending_retire_taps;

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
    uint64_t             offline_rng_state;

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
};

/* Backend vtables. */
const LnvAudioBackendVtbl_ *lnv_audio_backend_offline_(void);
const LnvAudioBackendVtbl_ *lnv_audio_backend_miniaudio_(void);

/* Real-time callback core (implemented in audio_mixer.c; STRICTLY RT-SAFE). */
void lnv_audio_rt_render_(LnvAudioOutput *output,
                          void *out_pcm,
                          uint32_t frame_count,
                          int64_t callback_host_ns,
                          int64_t device_latency_ns);

/* Internal stream/bus/tap destroy helpers (called by epoch reclamation & close). */
void lnv_audio_free_stream_rt_(const LnvAllocator *alloc, LnvAudioStreamRt_ *rt);
void lnv_audio_free_bus_rt_(const LnvAllocator *alloc, LnvAudioBusRt_ *rt);
void lnv_audio_free_tap_rt_(const LnvAllocator *alloc, LnvAudioTapRt_ *rt);
void lnv_audio_rebuild_chain_summary_(LnvAudioOutput *output);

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
