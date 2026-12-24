# Module `audio`

Generated from the headers below; do not edit.

## `lunivect/audio.h`

Lunivect Audio - device output, four playback modes, content clock, mixing graph, DSP & analysis
(T3-AUD-01 / T3-AUD-02, RFC-0012, ADR-0013, ADR-0014, ADR-0016).
SPDX-License-Identifier: MIT

Depends ONLY on Core (04-modules); does NOT depend on GPU, Platform, UI, or Media.
@stability stable (basic playback, clock, bus, EQ, limiter & FFT tap; lnv_audio_stream_follow and the Stretch,
           Waveform & BPM section below are @stability experimental)

### Limits, Handle Tags & Objects (RFC-0012 §1, §3.1)

```c
#define LNV_AUDIO_MAX_CHANNELS      8u
#define LNV_AUDIO_MIN_SAMPLE_RATE   8000u
#define LNV_AUDIO_MAX_SAMPLE_RATE   384000u
#define LNV_AUDIO_MAX_STREAMS       64u
#define LNV_AUDIO_MAX_BUSES         16u
#define LNV_AUDIO_MAX_DSPS_PER_NODE 8u
#define LNV_AUDIO_MAX_EQ_BANDS      32u
#define LNV_AUDIO_MAX_FFT_SIZE      16384u
```

```c
#define LNV_HANDLE_TAG_AUDIO_STREAM 0x61u
#define LNV_HANDLE_TAG_AUDIO_BUS    0x62u
#define LNV_HANDLE_TAG_AUDIO_DSP    0x63u
#define LNV_HANDLE_TAG_AUDIO_TAP    0x64u
```

Handle tag partition inside 0x60..0x6F (07-memory-and-lifetime.md §1):
  Audio: 0x60..0x67
  Media: 0x68..0x6F (RFC-0013)

#### `LnvAudioEngine`

```c
typedef struct LnvAudioEngine          LnvAudioEngine;          /* system object: Context-bound, device registry */
```

#### `LnvAudioOutput`

```c
typedef struct LnvAudioOutput          LnvAudioOutput;          /* system object: one opened output device or offline sink */
```

#### `LnvAudioStream`

```c
typedef struct LnvAudioStream { uint64_t id; } LnvAudioStream;  /* generational handle; {0} = none */
```

#### `LnvAudioBus`

```c
typedef struct LnvAudioBus    { uint64_t id; } LnvAudioBus;
```

#### `LnvAudioDsp`

```c
typedef struct LnvAudioDsp    { uint64_t id; } LnvAudioDsp;
```

#### `LnvAudioTap`

```c
typedef struct LnvAudioTap    { uint64_t id; } LnvAudioTap;
```

#### `lnv_audio_stream_is_null`

```c
LNV_INLINE bool lnv_audio_stream_is_null(LnvAudioStream h);
```

#### `lnv_audio_bus_is_null`

```c
LNV_INLINE bool lnv_audio_bus_is_null(LnvAudioBus h);
```

#### `lnv_audio_dsp_is_null`

```c
LNV_INLINE bool lnv_audio_dsp_is_null(LnvAudioDsp h);
```

#### `lnv_audio_tap_is_null`

```c
LNV_INLINE bool lnv_audio_tap_is_null(LnvAudioTap h);
```

### Sample Formats, Specs, Playback Modes & Signal Chain Info (RFC-0012 §3)

#### `LnvAudioFormat`

```c
typedef uint32_t LnvAudioFormat;
```

```c
#define LNV_AUDIO_FMT_UNKNOWN    0u
#define LNV_AUDIO_FMT_S16        1u /* signed 16-bit integer PCM, host endian */
#define LNV_AUDIO_FMT_S24_PACKED 2u /* signed 24-bit packed 3-byte integer PCM, little-endian */
#define LNV_AUDIO_FMT_S32        3u /* signed 32-bit integer PCM, host endian (MSB-aligned when valid_bits < 32) */
#define LNV_AUDIO_FMT_F32        4u /* IEEE 754 32-bit float [-1.0, 1.0] */
```

#### `LnvAudioSpec`

```c
typedef struct LnvAudioSpec {
    LnvAudioFormat format;
    uint32_t       sample_rate;
    uint32_t       channels;
    uint32_t       valid_bits; /* 0 = full container width (16/24/32); e.g. S32 + valid_bits=24 = MSB-aligned 24-bit */
} LnvAudioSpec;
```

#### `LnvAudioMode`

```c
typedef uint32_t LnvAudioMode;
```

```c
#define LNV_AUDIO_MODE_BITPERFECT  0u /* exclusive integer pass-through; NO resampling, NO DSP/gain/fade */
#define LNV_AUDIO_MODE_STANDARD    1u /* shared system mixer; resampling, full DSP & Stretch allowed */
#define LNV_AUDIO_MODE_LOW_LATENCY 2u /* IAudioClient3 / exclusive event / AAudio low-latency; RT-safe DSP (no Stretch) */
#define LNV_AUDIO_MODE_CREATIVE    3u /* low-latency device config + full DSP & Signalsmith Stretch + multi-bus */
```

#### `LnvAudioChainInfo`

```c
typedef struct LnvAudioChainInfo {
    LnvAudioMode mode;
    LnvAudioSpec requested_spec;      /* format/rate/channels/valid_bits requested by caller or primary stream */
    LnvAudioSpec device_spec;         /* actual hardware/OS endpoint format/rate/channels/valid_bits */
    uint32_t     period_frames;       /* negotiated device callback period in frames */
    int64_t      device_latency_ns;   /* reported hardware + driver latency */
    int64_t      dsp_latency_ns;      /* sum of active DSP inherent latencies (resampler + limiter + stretch) */
    bool         is_exclusive;        /* true if exclusive/hog mode acquired */
    bool         is_bitperfect;       /* true iff BITPERFECT + integer pass-through + zero DSP/resampling */
    bool         is_resampled;        /* true if any active stream source rate != device rate */
    bool         dsp_active;          /* true if any gain != 1.0, EQ, limiter, or stretch is active */
    bool         has_hardware_volume; /* true if endpoint exposes hardware volume control */
    char         backend_name[32];    /* e.g. "wasapi", "coreaudio", "alsa", "pulseaudio", "aaudio", "offline" */
    char         summary[160];        /* human-readable chain summary for player UI */
} LnvAudioChainInfo;
```

### Content Clock & Stream State (RFC-0012 §4)

#### `LnvAudioStreamState`

```c
typedef uint32_t LnvAudioStreamState;
```

```c
#define LNV_AUDIO_STREAM_STOPPED  0u
#define LNV_AUDIO_STREAM_PLAYING  1u
#define LNV_AUDIO_STREAM_PAUSED   2u
#define LNV_AUDIO_STREAM_DRAINING 3u /* EOS marked; playing remaining buffered frames */
#define LNV_AUDIO_STREAM_ENDED    4u /* all buffered frames played out to DAC */
```

#### `LnvAudioPosition`

```c
typedef struct LnvAudioPosition {
    int64_t             content_ns;        /* audible content position at `host_time_ns`, latency-compensated */
    int64_t             host_time_ns;      /* H-clock timestamp (lnv_time_now_ns) when evaluated */
    uint64_t            frames_played;     /* source frames rendered (excluding underrun silence) */
    uint32_t            generation;        /* increments on Seek, device switch/recreate, or clock discontinuity */
    float               playback_rate;     /* effective audible content-time rate (0.0 when paused/stopped) */
    int64_t             device_latency_ns; /* hardware/driver output latency compensated */
    int64_t             dsp_latency_ns;    /* inherent DSP latency (resampler + limiter lookahead + stretch) */
    double              clock_residual_ns; /* LnvClockMap fit residual (quality metric for diagnostics/benchmarks) */
    uint64_t            underrun_count;    /* cumulative underruns on this stream */
    LnvAudioStreamState state;
} LnvAudioPosition;
```

#### `lnv_audio_position_at`

```c
LNV_INLINE int64_t lnv_audio_position_at(const LnvAudioPosition *pos, int64_t target_h_ns)
;
```

Extrapolate audible content time at `target_h_ns` (e.g., predicted display `t_present`) from a
snapshot returned by `lnv_audio_stream_position`. Pure calculation; safe on any thread.
@return Extrapolated content time in nanoseconds (clamped >= 0).
@ownership Pure value query.
@thread any-thread
@stability stable

### Engine & Device Enumeration (RFC-0012 §5.1)

#### `LnvAudioEngineFlags`

```c
typedef uint32_t LnvAudioEngineFlags;
```

```c
#define LNV_AUDIO_ENGINE_OFFLINE 0x1u /* deterministic software-only engine (no OS audio device; for CI/tests/bench) */
```

#### `LnvAudioEngineDesc`

```c
typedef struct LnvAudioEngineDesc {
    uint32_t            size;
    LnvAudioEngineFlags flags;
} LnvAudioEngineDesc;
```

#### `lnv_audio_engine_desc_default`

```c
LNV_INLINE LnvAudioEngineDesc lnv_audio_engine_desc_default(void)
;
```

#### `LnvAudioDeviceInfo`

```c
typedef struct LnvAudioDeviceInfo {
    char     id[256];            /* opaque stable UTF-8 device ID for LnvAudioOutputDesc::device_id */
    char     name[256];          /* human-readable UTF-8 device name */
    bool     is_default;
    uint32_t native_sample_rate; /* 0 if unknown */
    uint32_t native_channels;    /* 0 if unknown */
} LnvAudioDeviceInfo;
```

#### `lnv_audio_engine_create`

```c
LNV_API LnvResult lnv_audio_engine_create(LnvContext *ctx, const LnvAudioEngineDesc *desc,
                                          LnvAudioEngine **out_engine);
```

Create an audio engine bound to `ctx` (RFC-0012 §5.1).
Pass LNV_AUDIO_ENGINE_OFFLINE for deterministic software-only rendering without an OS audio device.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
@ownership Caller owns `*out_engine` and destroys it with lnv_audio_engine_destroy; borrows `ctx`.
@thread owner-thread
@stability stable

#### `lnv_audio_engine_destroy`

```c
LNV_API void lnv_audio_engine_destroy(LnvAudioEngine *engine);
```

Destroy an audio engine created by lnv_audio_engine_create (accepts NULL; RFC-0012 §5.1).
Precondition: every LnvAudioOutput opened from `engine` must already be closed.
@return None.
@ownership Releases `engine`.
@thread owner-thread
@stability stable

#### `lnv_audio_engine_list_devices`

```c
LNV_API LnvResult lnv_audio_engine_list_devices(LnvAudioEngine *engine, LnvAudioDeviceInfo *out_devices,
                                                uint32_t max, uint32_t *out_count);
```

Enumerate available playback devices (RFC-0012 §5.1).
Passing `out_devices == NULL` or `max == 0` queries the total device count in `*out_count`.
Devices whose OS identifier exceeds 255 UTF-8 bytes are skipped (never truncated) with a warning log.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_IO.
@ownership Writes up to `max` entries into caller-owned `out_devices`.
@thread owner-thread
@stability stable

#### `lnv_audio_engine_probe_format`

```c
LNV_API LnvResult lnv_audio_engine_probe_format(LnvAudioEngine *engine, const char *device_id,
                                                LnvAudioMode mode, LnvAudioSpec spec);
```

Probe whether `device_id` (NULL = system default) supports `mode` and `spec` without keeping it open
(RFC-0012 §5.1).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_NOT_FOUND, LNV_ERR_BUSY,
        LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@ownership Pure query (may cache probe metadata inside `engine`).
@thread owner-thread
@stability stable

### Output Device, Hardware Volume, Polling & Offline Render (RFC-0012 §5.2)

#### `LnvAudioDisconnectPolicy`

```c
typedef uint32_t LnvAudioDisconnectPolicy;
```

```c
#define LNV_AUDIO_ON_DISCONNECT_PAUSE             0u /* music player default: pause streams, keep content clock */
#define LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT 1u /* game default: reopen default device (BITPERFECT falls back to PAUSE) */
```

#### `LnvAudioEventKind`

```c
typedef uint32_t LnvAudioEventKind;
```

```c
#define LNV_AUDIO_EVENT_DEVICE_SWITCHED     1u
#define LNV_AUDIO_EVENT_DEVICE_DISCONNECTED 2u
#define LNV_AUDIO_EVENT_UNDERRUN            3u
#define LNV_AUDIO_EVENT_STREAM_ENDED        4u
```

#### `LnvAudioEvent`

```c
typedef struct LnvAudioEvent {
    LnvAudioEventKind kind;
    LnvAudioStream    stream; /* {0} for output-wide events */
    uint64_t          value;  /* underrun count or reason code */
} LnvAudioEvent;
```

#### `LnvAudioEventFn`

```c
typedef void (*LnvAudioEventFn)(LnvAudioOutput *output, const LnvAudioEvent *event, void *user);
```

#### `LnvAudioOutputDesc`

```c
typedef struct LnvAudioOutputDesc {
    uint32_t                 size;
    LnvAudioMode             mode;
    const char              *device_id;                /* NULL = system default playback device */
    LnvAudioSpec             spec;                     /* required for BITPERFECT; 0 fields = device native for others;
                                                          channels must be <= LNV_AUDIO_MAX_CHANNELS */
    uint32_t                 desired_period_frames;    /* 0 = backend default */
    bool                     follow_default_device;    /* STANDARD only (default true when device_id == NULL) */
    bool                     allow_exclusive_fallback; /* LOW_LATENCY / CREATIVE only */
    LnvAudioDisconnectPolicy disconnect_policy;
    LnvAudioEventFn          on_event;                 /* invoked ONLY inside lnv_audio_output_poll on owner-thread */
    void                    *user;
} LnvAudioOutputDesc;
```

#### `lnv_audio_output_desc_default`

```c
LNV_INLINE LnvAudioOutputDesc lnv_audio_output_desc_default(void)
;
```

#### `lnv_audio_output_open`

```c
LNV_API LnvResult lnv_audio_output_open(LnvAudioEngine *engine, const LnvAudioOutputDesc *desc,
                                        LnvAudioOutput **out_output);
```

Open a playback output device (or deterministic offline sink when created from an offline engine)
(RFC-0012 §5.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_NOT_FOUND, LNV_ERR_BUSY,
        LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
@ownership Caller owns `*out_output` and closes it with lnv_audio_output_close; copies `desc->device_id`.
@thread owner-thread
@stability stable

#### `lnv_audio_output_close`

```c
LNV_API void lnv_audio_output_close(LnvAudioOutput *output);
```

Stop playback and close `output`, releasing all streams, buses, DSPs, and taps owned by it
(accepts NULL; RFC-0012 §5.2).
Precondition: every stream's feeder thread must have stopped calling write_pcm/writable_frames/mark_eos.
May be called from inside `on_event`: no further events are dispatched and `output` is released when
lnv_audio_output_poll returns.
@return None.
@ownership Releases `output`.
@thread owner-thread
@stability stable

#### `lnv_audio_output_poll`

```c
LNV_API LnvResult lnv_audio_output_poll(LnvAudioOutput *output);
```

Drain audio-thread status/clock snapshots, reclaim completed epochs, handle disconnect/device-switch
recovery, and dispatch `on_event` callbacks synchronously on the owner thread (non-blocking; RFC-0012 §5.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
@ownership Borrows `output`.
@thread owner-thread
@stability stable

#### `lnv_audio_output_chain_info`

```c
LNV_API LnvResult lnv_audio_output_chain_info(const LnvAudioOutput *output, LnvAudioChainInfo *out_info);
```

Query the negotiated signal-chain transparency summary of `output` (RFC-0012 §3.3, §5.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@ownership Writes into caller-owned `*out_info`.
@thread owner-thread
@stability stable

#### `lnv_audio_output_master_bus`

```c
LNV_API LnvAudioBus lnv_audio_output_master_bus(const LnvAudioOutput *output);
```

Return the built-in master bus handle of `output` (valid until lnv_audio_output_close; cannot be destroyed).
@return Master LnvAudioBus handle, or `{0}` if `output` is NULL or called off the owner thread.
@ownership Borrowed handle owned by `output`.
@thread owner-thread
@stability stable

#### `lnv_audio_output_set_hardware_volume`

```c
LNV_API LnvResult lnv_audio_output_set_hardware_volume(LnvAudioOutput *output, float volume);
```

Set endpoint hardware volume in `[0.0f, 1.0f]` without touching software PCM samples (RFC-0012 §3.3).
Returns LNV_ERR_UNSUPPORTED if the endpoint has no hardware volume control (or offline backend).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@ownership Pure control call.
@thread owner-thread
@stability stable

#### `lnv_audio_output_render_offline`

```c
LNV_API LnvResult lnv_audio_output_render_offline(LnvAudioOutput *output, void *out_pcm, uint32_t frame_count);
```

Deterministically render `frame_count` interleaved frames into `out_pcm` (format matches `device_spec`)
on an offline output (`LNV_AUDIO_ENGINE_OFFLINE`; RFC-0012 §5.2).
@return LNV_OK, LNV_ERR_PRECONDITION (not an offline output), LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@ownership Writes into caller-owned `out_pcm`.
@thread owner-thread
@stability stable

### Streams (Push SPSC Ring, Race-Free Seek & Gapless; RFC-0012 §5.3)

#### `LnvAudioStreamDesc`

```c
typedef struct LnvAudioStreamDesc {
    uint32_t     size;
    LnvAudioSpec source_spec;          /* PCM format/rate/channels/valid_bits fed via write_pcm */
    LnvAudioBus  bus;                  /* {0} = master bus */
    uint32_t     ring_capacity_frames; /* 0 = mode default (200 ms STANDARD/CREATIVE, 40 ms LOW_LATENCY) */
    float        initial_gain;         /* linear gain; must be 1.0f in BITPERFECT */
    float        initial_pan;          /* [-1.0, 1.0]; must be 0.0f in BITPERFECT */
} LnvAudioStreamDesc;
```

#### `lnv_audio_stream_desc_default`

```c
LNV_INLINE LnvAudioStreamDesc lnv_audio_stream_desc_default(void)
;
```

#### `lnv_audio_stream_create`

```c
LNV_API LnvResult lnv_audio_stream_create(LnvAudioOutput *output, const LnvAudioStreamDesc *desc,
                                          LnvAudioStream *out_stream);
```

Create a playback stream attached to `output` with a pre-allocated lock-free SPSC PCM ring (RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Owned by `output`; caller releases with lnv_audio_stream_destroy.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_destroy`

```c
LNV_API void lnv_audio_stream_destroy(LnvAudioOutput *output, LnvAudioStream stream);
```

Destroy `stream` (invalidates handle immediately and defers state reclamation via epoch; accepts `{0}`).
Precondition: the stream's feeder thread must have stopped calling write_pcm/writable_frames/mark_eos.
@return None.
@ownership Releases the stream owned by `output`.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_play`

```c
LNV_API LnvResult lnv_audio_stream_play(LnvAudioOutput *output, LnvAudioStream stream);
```

Start or resume playback on `stream` (posts non-blocking command to audio thread; RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_pause`

```c
LNV_API LnvResult lnv_audio_stream_pause(LnvAudioOutput *output, LnvAudioStream stream);
```

Pause playback on `stream` preserving content clock position (RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_stop`

```c
LNV_API LnvResult lnv_audio_stream_stop(LnvAudioOutput *output, LnvAudioStream stream);
```

Stop playback on `stream` and reset playback position to 0 (RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_seek_reset`

```c
LNV_API LnvResult lnv_audio_stream_seek_reset(LnvAudioOutput *output, LnvAudioStream stream, int64_t content_ns);
```

Perform a race-free seek reset on `stream` (RFC-0012 §2.2, §5.3).
Latches the current PCM ring write cursor and posts SEEK_FLUSH so frames written after this call
returns are preserved while all pre-seek frames are discarded and `generation` increments.
Precondition: feeder must pause writing old-position frames before calling this function.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_set_gain`

```c
LNV_API LnvResult lnv_audio_stream_set_gain(LnvAudioOutput *output, LnvAudioStream stream, float linear_gain);
```

Set linear gain on `stream` (smoothed over 5 ms; forbidden if != 1.0 in BITPERFECT; RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_set_pan`

```c
LNV_API LnvResult lnv_audio_stream_set_pan(LnvAudioOutput *output, LnvAudioStream stream, float pan);
```

Set stereo pan in `[-1.0f, 1.0f]` on `stream` (forbidden if != 0.0 in BITPERFECT; RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_set_muted`

```c
LNV_API LnvResult lnv_audio_stream_set_muted(LnvAudioOutput *output, LnvAudioStream stream, bool muted);
```

Mute or unmute `stream` (RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_position`

```c
LNV_API LnvResult lnv_audio_stream_position(const LnvAudioOutput *output, LnvAudioStream stream,
                                            LnvAudioPosition *out_pos);
```

Query the latency-compensated content clock snapshot of `stream` (interpolated via history ring; RFC-0012 §4).
Between lnv_audio_stream_seek_reset and the audio thread's next block, a stream that was draining or had ended is
already reported as PLAYING at the target.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_STALE_HANDLE.
@ownership Writes into caller-owned `*out_pos`.
@thread owner-thread
@stability stable

#### `lnv_audio_stream_writable_frames`

```c
LNV_API uint32_t lnv_audio_stream_writable_frames(const LnvAudioOutput *output, LnvAudioStream stream);
```

Query the number of frames currently writable into `stream`'s lock-free SPSC PCM ring (RFC-0012 §5.3).
@return Writable frame count, or 0 on invalid/stale handle.
@ownership Lock-free query.
@thread feeder-thread
@stability stable

#### `lnv_audio_stream_write_pcm`

```c
LNV_API LnvResult lnv_audio_stream_write_pcm(LnvAudioOutput *output, LnvAudioStream stream,
                                             const void *pcm, uint32_t frame_count, uint32_t *out_written);
```

Push up to `frame_count` interleaved PCM frames matching `source_spec` into `stream`'s SPSC ring
without blocking (RFC-0012 §5.3). Single-producer only; Debug detects concurrent writers.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_PRECONDITION (concurrent writer / EOS).
@ownership Borrows `pcm` and copies frames into the pre-allocated ring.
@thread feeder-thread
@stability stable

#### `lnv_audio_stream_mark_eos`

```c
LNV_API LnvResult lnv_audio_stream_mark_eos(LnvAudioOutput *output, LnvAudioStream stream);
```

Mark end-of-stream on `stream` so playback drains remaining buffered frames and enters ENDED (RFC-0012 §5.3).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE, or LNV_ERR_PRECONDITION.
@ownership Atomic state update.
@thread feeder-thread
@stability stable

#### `LnvAudioFadeCurve`

```c
typedef uint32_t LnvAudioFadeCurve;
```

```c
#define LNV_AUDIO_FADE_EQUAL_POWER 0u /* constant loudness for unrelated material */
#define LNV_AUDIO_FADE_LINEAR      1u /* constant level for material that is the same on both sides */
```

#### `LnvAudioStreamFollowDesc`

```c
typedef struct LnvAudioStreamFollowDesc {
    uint32_t          size;
    uint64_t          prev_frame; /* source frame of `prev`, counted since its last seek_reset or stop, at which `next`
                                     begins; UINT64_MAX = after the last sound of `prev` */
    int64_t           overlap_ns; /* on the output clock, [0, 30 s]; 0 with UINT64_MAX */
    LnvAudioFadeCurve curve;
} LnvAudioStreamFollowDesc;
```

#### `lnv_audio_stream_follow_desc_default`

```c
LNV_INLINE LnvAudioStreamFollowDesc lnv_audio_stream_follow_desc_default(void)
;
```

#### `lnv_audio_stream_follow`

```c
LNV_API LnvResult lnv_audio_stream_follow(LnvAudioOutput *output, LnvAudioStream next, LnvAudioStream prev,
                                          const LnvAudioStreamFollowDesc *desc);
```

Let `next` begin exactly where `prev` has come to a given frame, or after its last sound (RFC-0036 §4). The two may
differ in sample rate and channel count, and may overlap: over `overlap_ns` one fades out while the other fades in.

`next` begins on the right output frame, to within one, also in the middle of a callback block. Write to it before: it
is PAUSED until then, and an empty ring at that moment is an underrun. With a limiter or Stretch on it, it is fed
earlier by what they hold back, as far as there is time. UINT64_MAX needs lnv_audio_stream_mark_eos on `prev`; an end
that comes before `prev_frame` counts as `prev_frame`. After the overlap, at once without one, `prev` is ENDED; the
rest of its ring is not heard, and it stays ENDED until its next seek_reset or stop. `next` has begun by then, so
`prev` can be used again: lnv_audio_stream_stop it, write to it, and let it follow. (A seek_reset would make it
PLAYING at once, and what is written then could be heard before its turn.) A `next` that has ENDED, by itself or like
this, and was not reset is refused; one that ends while the call is on its way stays ENDED, and nothing follows.

While `next` waits:
  - seek_reset, stop or destroy of `prev` call it off, as does stop of `next`; `next` stays PAUSED. A seek_reset of
    `next` only changes what it will play.
  - pausing `prev` makes it wait longer. To pause and resume an app may treat both streams alike at any moment: a
    `next` that was paused begins without a sound and is heard from lnv_audio_stream_play on.
  - another call for the same `next` takes the place of the one before.
A seek_reset or stop during the overlap takes that stream out of its fade; the other goes on.
@param next Begins; is paused first if it is playing. Both streams belong to `output`.
@param prev May itself wait for another stream. Only one stream can wait for it.
@param desc NULL = after the last sound of `prev`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE, LNV_ERR_PRECONDITION
        (BITPERFECT; `prev_frame` was already read from the ring of `prev`; `prev` waits for `next`; `next` has ENDED
        since its last seek_reset or stop), or LNV_ERR_BUSY (another stream waits for `prev`, or the command queue is
        full). After an error nothing has changed.
@ownership Non-blocking command post; copies `*desc`.
@thread owner-thread
@stability experimental

### Mixing Buses, DSP Nodes & Read-Only Analysis Taps (RFC-0012 §5.4)

#### `LnvAudioBusDesc`

```c
typedef struct LnvAudioBusDesc {
    uint32_t    size;
    LnvAudioBus parent;       /* {0} = master bus */
    float       initial_gain; /* linear, default 1.0f */
} LnvAudioBusDesc;
```

#### `lnv_audio_bus_desc_default`

```c
LNV_INLINE LnvAudioBusDesc lnv_audio_bus_desc_default(void)
;
```

#### `lnv_audio_bus_create`

```c
LNV_API LnvResult lnv_audio_bus_create(LnvAudioOutput *output, const LnvAudioBusDesc *desc,
                                       LnvAudioBus *out_bus);
```

Create a sub-mixing bus routed to `desc->parent` (forbidden in BITPERFECT; RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Owned by `output`; caller releases with lnv_audio_bus_destroy.
@thread owner-thread
@stability stable

#### `lnv_audio_bus_destroy`

```c
LNV_API void lnv_audio_bus_destroy(LnvAudioOutput *output, LnvAudioBus bus);
```

Destroy a sub-bus (master bus cannot be destroyed; accepts `{0}`; RFC-0012 §5.4). DSP nodes and taps
attached to it are released with it (their handles become stale); its streams and child buses are
re-routed to its parent.
@return None.
@ownership Releases the bus owned by `output`.
@thread owner-thread
@stability stable

#### `lnv_audio_bus_set_gain`

```c
LNV_API LnvResult lnv_audio_bus_set_gain(LnvAudioOutput *output, LnvAudioBus bus, float linear_gain);
```

Set linear gain on `bus` (forbidden if != 1.0 in BITPERFECT; RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_bus_set_muted`

```c
LNV_API LnvResult lnv_audio_bus_set_muted(LnvAudioOutput *output, LnvAudioBus bus, bool muted);
```

Mute or unmute `bus` (forbidden in BITPERFECT; RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `LnvAudioDspKind`

```c
typedef uint32_t LnvAudioDspKind;
```

```c
#define LNV_AUDIO_DSP_EQ      1u /* cascaded biquad parametric / 10-band graphic EQ */
#define LNV_AUDIO_DSP_LIMITER 2u /* lookahead brickwall limiter */
```

#### `LnvAudioEqBandType`

```c
typedef uint32_t LnvAudioEqBandType;
```

```c
#define LNV_AUDIO_EQ_PEAK       0u
#define LNV_AUDIO_EQ_LOW_SHELF  1u
#define LNV_AUDIO_EQ_HIGH_SHELF 2u
#define LNV_AUDIO_EQ_LOW_PASS   3u
#define LNV_AUDIO_EQ_HIGH_PASS  4u
```

#### `LnvAudioEqBand`

```c
typedef struct LnvAudioEqBand {
    LnvAudioEqBandType type;
    float              frequency_hz;
    float              gain_db; /* [-24.0, +24.0] */
    float              q;       /* > 0.0 */
    bool               enabled;
} LnvAudioEqBand;
```

#### `LnvAudioLimiterParams`

```c
typedef struct LnvAudioLimiterParams {
    float ceiling_db;   /* e.g. -0.3 dBFS */
    float lookahead_ms; /* e.g. 5.0 ms */
    float release_ms;   /* e.g. 50.0 ms */
} LnvAudioLimiterParams;
```

#### `LnvAudioDspDesc`

```c
typedef struct LnvAudioDspDesc {
    uint32_t        size;
    LnvAudioDspKind kind;
    LnvAudioStream  stream;        /* attach to stream XOR bus; exactly one must be non-null */
    LnvAudioBus     bus;
    uint32_t        eq_band_count; /* EQ only, 1..LNV_AUDIO_MAX_EQ_BANDS */
    bool            bypass;
} LnvAudioDspDesc;
```

#### `lnv_audio_dsp_desc_default`

```c
LNV_INLINE LnvAudioDspDesc lnv_audio_dsp_desc_default(void)
;
```

#### `lnv_audio_dsp_create`

```c
LNV_API LnvResult lnv_audio_dsp_create(LnvAudioOutput *output, const LnvAudioDspDesc *desc,
                                       LnvAudioDsp *out_dsp);
```

Create a DSP node attached to one stream or bus (forbidden in BITPERFECT; STRETCH only in STANDARD/CREATIVE).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Owned by `output`; caller releases with lnv_audio_dsp_destroy.
@thread owner-thread
@stability stable

#### `lnv_audio_dsp_destroy`

```c
LNV_API void lnv_audio_dsp_destroy(LnvAudioOutput *output, LnvAudioDsp dsp);
```

Destroy a DSP node (deferred reclamation via epoch; accepts `{0}`; RFC-0012 §5.4).
@return None.
@ownership Releases the DSP node owned by `output`.
@thread owner-thread
@stability stable

#### `lnv_audio_dsp_set_bypass`

```c
LNV_API LnvResult lnv_audio_dsp_set_bypass(LnvAudioOutput *output, LnvAudioDsp dsp, bool bypass);
```

Enable or disable bypass on `dsp` (RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        or LNV_ERR_BUSY.
@ownership Non-blocking command post.
@thread owner-thread
@stability stable

#### `lnv_audio_dsp_set_eq_bands`

```c
LNV_API LnvResult lnv_audio_dsp_set_eq_bands(LnvAudioOutput *output, LnvAudioDsp dsp,
                                             const LnvAudioEqBand *bands, uint32_t count);
```

Update EQ band parameters on an LNV_AUDIO_DSP_EQ node (RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, or LNV_ERR_BUSY.
@ownership Copies `bands[0..count)`.
@thread owner-thread
@stability stable

#### `lnv_audio_dsp_set_limiter`

```c
LNV_API LnvResult lnv_audio_dsp_set_limiter(LnvAudioOutput *output, LnvAudioDsp dsp,
                                            const LnvAudioLimiterParams *params);
```

Update limiter parameters on an LNV_AUDIO_DSP_LIMITER node (RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_BUSY.
@ownership Copies `*params`.
@thread owner-thread
@stability stable

#### `LnvAudioFftWindow`

```c
typedef uint32_t LnvAudioFftWindow;
```

```c
#define LNV_AUDIO_WINDOW_HANN            0u
#define LNV_AUDIO_WINDOW_BLACKMAN_HARRIS 1u
```

#### `LnvAudioTapDesc`

```c
typedef struct LnvAudioTapDesc {
    uint32_t          size;
    LnvAudioBus       bus;        /* {0} = master bus (required in BITPERFECT) */
    uint32_t          fft_size;   /* power of 2 in [512, 16384]; 0 = metering only (no FFT) */
    LnvAudioFftWindow window;
    bool              a_weighting;
    float             smoothing;  /* [0.0, 0.99] exponential time smoothing */
} LnvAudioTapDesc;
```

#### `lnv_audio_tap_desc_default`

```c
LNV_INLINE LnvAudioTapDesc lnv_audio_tap_desc_default(void)
;
```

#### `LnvAudioMeter`

```c
typedef struct LnvAudioMeter {
    float    peak_db[LNV_AUDIO_MAX_CHANNELS];
    float    rms_db[LNV_AUDIO_MAX_CHANNELS];
    uint32_t channels;
    uint64_t dropped_frames;
} LnvAudioMeter;
```

#### `lnv_audio_tap_create`

```c
LNV_API LnvResult lnv_audio_tap_create(LnvAudioOutput *output, const LnvAudioTapDesc *desc,
                                       LnvAudioTap *out_tap);
```

Attach a read-only analysis tap to a bus (in BITPERFECT, master bus only; RFC-0012 §3.2, §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_STALE_HANDLE, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@ownership Owned by `output`; caller releases with lnv_audio_tap_destroy.
@thread owner-thread
@stability stable

#### `lnv_audio_tap_destroy`

```c
LNV_API void lnv_audio_tap_destroy(LnvAudioOutput *output, LnvAudioTap tap);
```

Destroy an analysis tap (deferred reclamation via epoch; accepts `{0}`; RFC-0012 §5.4).
@return None.
@ownership Releases the tap owned by `output`.
@thread owner-thread
@stability stable

#### `lnv_audio_tap_read_meter`

```c
LNV_API LnvResult lnv_audio_tap_read_meter(LnvAudioOutput *output, LnvAudioTap tap, LnvAudioMeter *out_meter);
```

Read current peak/RMS meter levels from `tap` (non-blocking; RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_STALE_HANDLE.
@ownership Writes into caller-owned `*out_meter`.
@thread owner-thread
@stability stable

#### `lnv_audio_tap_read_spectrum`

```c
LNV_API LnvResult lnv_audio_tap_read_spectrum(LnvAudioOutput *output, LnvAudioTap tap,
                                              float *out_bins_db, uint32_t bin_count, uint32_t *out_written);
```

Pull recent audio from `tap` and compute FFT magnitude spectrum in dBFS (RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        or LNV_ERR_PRECONDITION (`fft_size == 0`).
@ownership Writes up to `bin_count` bins into caller-owned `out_bins_db`.
@thread owner-thread
@stability stable

### Experimental DSP & Offline Analysis: Stretch, Waveform Pyramid & BPM (@stability experimental)

```c
#define LNV_AUDIO_DSP_STRETCH 3u /* Signalsmith Stretch: tempo 0.5..2.0x, pitch -12..+12 st (@stability experimental) */
```

#### `LnvAudioStretchParams`

```c
typedef struct LnvAudioStretchParams {
    float tempo;           /* [0.5f, 2.0f]; 1.0f = normal speed */
    float pitch_semitones; /* [-12.0f, +12.0f]; 0.0f = normal pitch */
    bool  cheaper_mode;    /* true -> presetCheaper(), false -> presetDefault() */
} LnvAudioStretchParams;
```

#### `lnv_audio_dsp_set_stretch`

```c
LNV_API LnvResult lnv_audio_dsp_set_stretch(LnvAudioOutput *output, LnvAudioDsp dsp,
                                            const LnvAudioStretchParams *params);
```

Update tempo/pitch parameters on an LNV_AUDIO_DSP_STRETCH node (RFC-0012 §5.4).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_PRECONDITION, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_BUSY.
@ownership Copies `*params`.
@thread owner-thread
@stability experimental

#### `LnvAudioWaveform`

```c
typedef struct LnvAudioWaveform        LnvAudioWaveform;        /* immutable peak pyramid; owned by caller */
```

#### `LnvAudioWaveformBuilder`

```c
typedef struct LnvAudioWaveformBuilder LnvAudioWaveformBuilder; /* incremental streaming builder; single-caller */
```

#### `LnvAudioPeak`

```c
typedef struct LnvAudioPeak {
    float min_sample;
    float max_sample;
} LnvAudioPeak;
```

#### `LnvAudioWaveformDesc`

```c
typedef struct LnvAudioWaveformDesc {
    uint32_t size;
    uint32_t base_samples_per_bucket; /* default 256; power of 2 in [64, 4096] */
    uint32_t max_levels;              /* pyramid levels, default 8 */
} LnvAudioWaveformDesc;
```

#### `lnv_audio_waveform_desc_default`

```c
LNV_INLINE LnvAudioWaveformDesc lnv_audio_waveform_desc_default(void)
;
```

#### `LnvAudioBpmResult`

```c
typedef struct LnvAudioBpmResult {
    float bpm;        /* detected tempo (e.g. 60.0..200.0); 0 if undetermined */
    float phase_sec;  /* estimated first beat offset in seconds */
    float confidence; /* [0.0, 1.0] */
} LnvAudioBpmResult;
```

#### `lnv_audio_waveform_builder_create`

```c
LNV_API LnvResult lnv_audio_waveform_builder_create(LnvContext *ctx, const LnvAudioWaveformDesc *desc,
                                                    uint32_t channels, LnvAudioWaveformBuilder **out_builder);
```

Create a streaming peak-pyramid waveform builder (RFC-0012 §5.5).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns `*out_builder` (destroy with lnv_audio_waveform_builder_destroy); `ctx` must outlive it.
@thread any-thread
@stability experimental

#### `lnv_audio_waveform_builder_push_f32`

```c
LNV_API LnvResult lnv_audio_waveform_builder_push_f32(LnvAudioWaveformBuilder *b, const float *interleaved_pcm,
                                                      uint32_t frame_count);
```

Push interleaved F32 frames into a waveform builder (single-caller per instance; RFC-0012 §5.5).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `interleaved_pcm`.
@thread any-thread
@stability experimental

#### `lnv_audio_waveform_builder_finish`

```c
LNV_API LnvResult lnv_audio_waveform_builder_finish(LnvAudioWaveformBuilder *b,
                                                    LnvAudioWaveform **out_waveform);
```

Finalize a waveform builder into an immutable peak pyramid (RFC-0012 §5.5).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@ownership Caller owns `*out_waveform` (destroy with lnv_audio_waveform_destroy); `b` still requires destroy.
@thread any-thread
@stability experimental

#### `lnv_audio_waveform_builder_destroy`

```c
LNV_API void lnv_audio_waveform_builder_destroy(LnvAudioWaveformBuilder *b);
```

Destroy a waveform builder (accepts NULL; RFC-0012 §5.5).
@return None.
@ownership Releases `b`.
@thread any-thread
@stability experimental

#### `lnv_audio_waveform_destroy`

```c
LNV_API void lnv_audio_waveform_destroy(LnvAudioWaveform *wf);
```

Destroy an immutable waveform pyramid (accepts NULL; RFC-0012 §5.5).
@return None.
@ownership Releases `wf`.
@thread any-thread
@stability experimental

#### `lnv_audio_waveform_level_count`

```c
LNV_API uint32_t lnv_audio_waveform_level_count(const LnvAudioWaveform *wf);
```

Query number of mip levels in `wf` (0 if `wf` is NULL; RFC-0012 §5.5).
@return Level count.
@ownership Pure read-only query.
@thread any-thread
@stability experimental

#### `lnv_audio_waveform_level_peaks`

```c
LNV_API uint32_t lnv_audio_waveform_level_peaks(const LnvAudioWaveform *wf, uint32_t level,
                                                const LnvAudioPeak **out_peaks);
```

Query peak buckets for `level` in `wf` (returns 0 and sets `*out_peaks = NULL` if out of range; RFC-0012 §5.5).
@return Bucket count for `level`.
@ownership Borrowed read-only pointer valid until lnv_audio_waveform_destroy(wf).
@thread any-thread
@stability experimental

#### `lnv_audio_bpm_detect`

```c
LNV_API LnvResult lnv_audio_bpm_detect(LnvContext *ctx, const float *interleaved_pcm, uint32_t frame_count,
                                       uint32_t sample_rate, uint32_t channels, LnvAudioBpmResult *out_result);
```

Detect tempo (BPM), phase, and confidence from interleaved F32 PCM (RFC-0012 §5.5).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.
@ownership Borrows `interleaved_pcm`; writes into caller-owned `*out_result`.
@thread any-thread
@stability experimental
