# Module `media`

Generated from the headers below; do not edit.

## `lunivect/media.h`

Lunivect Media - audio decoding (Layer 1 dr_libs, Layer 2 xiph, Layer 3 platform frameworks),
self-written read-only metadata parsing, and LnvAudioStream feeder bridge.

SPDX-License-Identifier: MIT
Spec: docs/rfc/0013-media-audio-api.md (Accepted), docs/adr/0015-media-audio-layers-and-metadata.md (Accepted),
      docs/rfc/0019-media-video-player-and-subtitles.md (Accepted)
@stability experimental

### System Objects & Reserved Handle Tags

#### `LnvMediaSource`

```c
typedef struct LnvMediaSource       LnvMediaSource;
```

Phase 3 Media uses opaque pointers for long-lived system objects.
Handle tag partition 0x68..0x6F (docs/architecture/07-memory-and-lifetime.md §1) is reserved
for Phase 4+ Media entity handles (video frames, subtitles).

#### `LnvMediaMetadata`

```c
typedef struct LnvMediaMetadata     LnvMediaMetadata;
```

#### `LnvMediaAudioDecoder`

```c
typedef struct LnvMediaAudioDecoder LnvMediaAudioDecoder;
```

#### `LnvMediaAudioFeeder`

```c
typedef struct LnvMediaAudioFeeder  LnvMediaAudioFeeder;
```

#### `LnvMediaVideoDecoder`

```c
typedef struct LnvMediaVideoDecoder  LnvMediaVideoDecoder;
```

#### `LnvMediaVideoFrame`

```c
typedef struct LnvMediaVideoFrame    LnvMediaVideoFrame;
```

#### `LnvMediaSubtitleTrack`

```c
typedef struct LnvMediaSubtitleTrack LnvMediaSubtitleTrack;
```

#### `LnvMediaPlayer`

```c
typedef struct LnvMediaPlayer        LnvMediaPlayer;
```

### Untrusted Input Hard Limits (ADR-0015 §3)

```c
#define LNV_MEDIA_MAX_MEMORY_SOURCE_BYTES (1024ULL * 1024ULL * 1024ULL) /* 1 GiB cap on memory reader */
#define LNV_MEDIA_MAX_CHANNELS            8u                            /* up to 7.1 */
#define LNV_MEDIA_MIN_SAMPLE_RATE         8000u
#define LNV_MEDIA_MAX_SAMPLE_RATE         384000u
#define LNV_MEDIA_MAX_TOTAL_FRAMES        33177600000ULL                /* 24 h @ 384 kHz */
#define LNV_MEDIA_MAX_READ_FRAMES         65536u                        /* pull clamp per read_frames */
#define LNV_MEDIA_MAX_TAG_VALUE_BYTES     (64u * 1024u)                 /* 64 KiB per text value */
#define LNV_MEDIA_MAX_TEXT_TOTAL_BYTES    (1024u * 1024u)               /* 1 MiB retained text total */
#define LNV_MEDIA_MAX_TAG_ENTRIES         1024u
#define LNV_MEDIA_MAX_COVER_BYTES         (16u * 1024u * 1024u)         /* 16 MiB raw cover */
#define LNV_MEDIA_MAX_COVER_BASE64_BYTES  (22u * 1024u * 1024u)         /* 22 MiB Base64 input */
#define LNV_MEDIA_MAX_COVERS_TOTAL_BYTES  (32u * 1024u * 1024u)         /* 32 MiB retained covers total */
#define LNV_MEDIA_MAX_COVERS              8u
#define LNV_MEDIA_MAX_NONSEEK_META_BYTES  (16u * 1024u * 1024u)         /* 16 MiB unseekable meta scan */
#define LNV_MEDIA_MAX_ID3V2_SKIP_BYTES    (256u * 1024u * 1024u)        /* 256 MiB spec max ID3v2 skip */
#define LNV_MEDIA_MAX_CONTAINER_DEPTH     16u
#define LNV_MEDIA_MAX_BOX_SCAN            4096u
#define LNV_MEDIA_MAX_OGG_PACKET_BYTES    (1024u * 1024u)               /* 1 MiB Ogg packet */
#define LNV_MEDIA_MAX_OGG_HEADER_PAGES    64u
```

```c
#define LNV_MEDIA_MAX_VIDEO_WIDTH             8192u /* max width; total pixels also capped at 8192 * 4320 (8K UHD) */
#define LNV_MEDIA_MAX_VIDEO_HEIGHT            8192u /* max height; total pixels also capped at 8192 * 4320 (8K UHD) */
#define LNV_MEDIA_MAX_TRACKS                  64u
#define LNV_MEDIA_MAX_VIDEO_PACKET_BYTES      (32u * 1024u * 1024u)  /* 32 MiB single compressed frame */
#define LNV_MEDIA_DEFAULT_PACKET_QUEUE_BYTES  (64u * 1024u * 1024u)  /* 64 MiB default demux buffer */
#define LNV_MEDIA_DEFAULT_PACKET_QUEUE_NS     2000000000LL           /* 2 s default demux buffer */
#define LNV_MEDIA_DEFAULT_VIDEO_FRAME_QUEUE   4u                     /* default decoded video ring */
#define LNV_MEDIA_MAX_VIDEO_FRAME_QUEUE       16u
#define LNV_MEDIA_DEFAULT_SCRUB_THROTTLE_NS   50000000LL             /* 50 ms scrub preview throttle */
#define LNV_MEDIA_DEFAULT_MEMORY_BUDGET_BYTES (128u * 1024u * 1024u) /* 128 MiB player budget */
#define LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES     (4u * 1024u * 1024u)   /* 4 MiB subtitle file */
#define LNV_MEDIA_MAX_SUBTITLE_CUE_BYTES      (4u * 1024u)           /* 4 KiB per cue UTF-8 */
#define LNV_MEDIA_MAX_SUBTITLE_CUES           65536u
#define LNV_MEDIA_MAX_SUBTITLE_SPANS_PER_CUE  64u
#define LNV_MEDIA_MAX_SUBTITLE_TAG_DEPTH      16u
```

Video & subtitle untrusted input hard limits (RFC-0019 §3.1, 03-media.md §10).
Both container demux open and decoders enforce a maximum single-axis dimension of 8192 and a
maximum total pixel budget of 8192 * 4320 = 35,389,440 pixels (8K UHD landscape or portrait;
e.g., 8192x4320 and 4320x8192 are accepted, while 8192x8192 is rejected with LNV_ERR_LIMIT_EXCEEDED).

#### `LnvMediaLimits`

```c
typedef struct LnvMediaLimits {
    uint32_t size;
    uint32_t max_tag_value_bytes;    /* 0 = default (64 KiB) */
    uint32_t max_text_total_bytes;   /* 0 = default (1 MiB) */
    uint32_t max_tag_entries;        /* 0 = default (1024) */
    uint32_t max_cover_bytes;        /* 0 = default (16 MiB) */
    uint32_t max_covers_total_bytes; /* 0 = default (32 MiB) */
    uint32_t max_covers;             /* 0 = default (8) */
    uint32_t max_nonseek_meta_bytes; /* 0 = default (16 MiB) */
} LnvMediaLimits;
```

Configurable safety limits (each field 0 = hard-cap default; values above hard caps are clamped).

#### `lnv_media_limits_default`

```c
LNV_INLINE LnvMediaLimits lnv_media_limits_default(void)
;
```

### Codecs, Backend Layers & Runtime Capability Probing

#### `LnvMediaCodec`

```c
typedef uint32_t LnvMediaCodec;
```

```c
#define LNV_MEDIA_CODEC_UNKNOWN 0u
#define LNV_MEDIA_CODEC_WAV     1u /* PCM S16/S24/S32, IEEE float, RF64 */
#define LNV_MEDIA_CODEC_FLAC    2u
#define LNV_MEDIA_CODEC_MP3     3u
#define LNV_MEDIA_CODEC_OPUS    4u
#define LNV_MEDIA_CODEC_VORBIS  5u
#define LNV_MEDIA_CODEC_AAC     6u
#define LNV_MEDIA_CODEC_ALAC    7u
```

```c
#define LNV_MEDIA_CODEC_AV1     100u
#define LNV_MEDIA_CODEC_H264    101u
#define LNV_MEDIA_CODEC_HEVC    102u
#define LNV_MEDIA_CODEC_VP9     103u
#define LNV_MEDIA_CODEC_VP8     104u
```

Video codecs (100..199; RFC-0019 §3.1)

```c
#define LNV_MEDIA_CODEC_SRT     200u
#define LNV_MEDIA_CODEC_WEBVTT  201u
```

Subtitle codecs (200..299; RFC-0019 §3.1)

#### `LnvMediaBackendLayer`

```c
typedef uint32_t LnvMediaBackendLayer;
```

```c
#define LNV_MEDIA_LAYER_NONE            0u
#define LNV_MEDIA_LAYER_BUILTIN_DR_LIBS 1u /* Layer 1: dr_wav / dr_flac / dr_mp3 */
#define LNV_MEDIA_LAYER_XIPH            2u /* Layer 2: libogg + libopus / libvorbis */
#define LNV_MEDIA_LAYER_PLATFORM        3u /* Layer 3: Win MF / macOS AudioToolbox/VT / Android MediaCodec */
#define LNV_MEDIA_LAYER_EXTERNAL_FFMPEG 4u /* Layer 4: optional dynamic LGPL FFmpeg */
#define LNV_MEDIA_LAYER_BUILTIN_DAV1D   5u /* Layer 5: built-in pure-C dav1d 1.5.5 (AV1, ADR-0008) */
```

#### `LnvMediaCodecCaps`

```c
typedef struct LnvMediaCodecCaps {
    LnvMediaCodec        codec;
    LnvMediaBackendLayer layer;
    bool                 supported;                    /* runtime-probed (never hardcoded for Layer 3) */
    bool                 supports_integer_passthrough; /* native integer PCM output supports BITPERFECT */
    bool                 supports_custom_reader;       /* false on Android API 26-27 Layer 3 (fd-only) */
    bool                 supports_fd_reader;           /* true if fd-backed source is supported */
    char                 detail[64];                   /* human-readable backend/probe diagnostic */
} LnvMediaCodecCaps;
```

Runtime-probed capability record for one audio codec across Layers 1-3.

#### `lnv_media_audio_caps`

```c
LNV_API LnvResult lnv_media_audio_caps(LnvContext *ctx, LnvMediaCodecCaps *out_caps,
                                       uint32_t max, uint32_t *out_count);
```

Probe runtime audio codec capabilities across Layers 1-3.
Pass `out_caps == NULL` or `max == 0` to query total entry count into `*out_count`.

@thread any-thread
@ownership Writes up to `max` entries into caller-owned `out_caps`.
@return LNV_OK on success; LNV_ERR_INVALID_ARGUMENT or LNV_ERR_OUT_OF_MEMORY on error.
@stability experimental

### Runtime Video Capabilities (RFC-0019 §3.2)

#### `LnvMediaVideoCapsQuery`

```c
typedef struct LnvMediaVideoCapsQuery {
    uint32_t      size;      /* = sizeof(LnvMediaVideoCapsQuery) */
    LnvMediaCodec codec;     /* LNV_MEDIA_CODEC_AV1 / H264 / HEVC / VP9 / VP8 */
    uint32_t      width;     /* 0 = probe codec baseline (e.g. 1920) */
    uint32_t      height;    /* 0 = probe codec baseline (e.g. 1080) */
    uint32_t      bit_depth; /* 0 or 8 = 8-bit; 10 = 10-bit */
} LnvMediaVideoCapsQuery;
```

#### `LnvMediaVideoCaps`

```c
typedef struct LnvMediaVideoCaps {
    LnvMediaCodec        codec;
    LnvMediaBackendLayer preferred_layer;     /* NONE if unsupported */
    bool                 hardware_supported;  /* runtime-probed with `gpu` (false if gpu == NULL) */
    bool                 software_supported;  /* runtime-probed (platform SW, dav1d, or dynamic FFmpeg) */
    bool                 zero_copy_supported; /* true iff ADR-0008 same-API zero-copy applies for `gpu` */
    uint32_t             max_width;           /* 0 if unknown/unsupported */
    uint32_t             max_height;
    uint32_t             max_bit_depth;       /* 8 or 10 */
    char                 detail[64];          /* e.g. "mf-d3d11-dxva", "dav1d-1.5.5-c", "unavailable" */
} LnvMediaVideoCaps;
```

#### `lnv_media_video_caps`

```c
LNV_API LnvResult lnv_media_video_caps(LnvContext *ctx, const LnvGpuDevice *gpu,
                                       const LnvMediaVideoCapsQuery *query,
                                       LnvMediaVideoCaps *out_caps);
```

Runtime-probe video decode capability for a specific codec/resolution/bit-depth (RFC-0019 §3.2).
If `gpu` is non-NULL, MUST be called on `gpu`'s owner thread and probes same-API HW + zero-copy.
If `gpu` is NULL, may be called on any thread (`hardware_supported` and `zero_copy_supported` are false).

@thread owner-thread of `gpu` if `gpu != NULL`; otherwise any-thread
@ownership Writes into caller-owned `*out_caps`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_video_caps_list`

```c
LNV_API LnvResult lnv_media_video_caps_list(LnvContext *ctx, const LnvGpuDevice *gpu,
                                            LnvMediaVideoCaps *out_caps, uint32_t max,
                                            uint32_t *out_count);
```

Enumerate runtime-probed baseline capabilities for all known video codecs (RFC-0019 §3.2).
Pass `out_caps == NULL` or `max == 0` to query total entry count into `*out_count`.

@thread owner-thread of `gpu` if `gpu != NULL`; otherwise any-thread
@ownership Writes up to `max` entries into caller-owned `out_caps`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

### Reader Abstraction & Media Source

#### `LnvMediaSeekOrigin`

```c
typedef uint32_t LnvMediaSeekOrigin;
```

```c
#define LNV_MEDIA_SEEK_SET 0u
#define LNV_MEDIA_SEEK_CUR 1u
#define LNV_MEDIA_SEEK_END 2u
```

#### `LnvMediaReaderFd`

```c
typedef struct LnvMediaReaderFd {
    int     fd;     /* borrowed OS file descriptor (dup'd internally if needed), or -1 */
    int64_t offset; /* starting byte offset within fd */
    int64_t length; /* byte length within fd, or -1 until EOF */
} LnvMediaReaderFd;
```

Optional OS file descriptor slice returned by `LnvMediaReader::get_fd`.

#### `LnvMediaReader`

```c
typedef struct LnvMediaReader {
    uint32_t size;
    int64_t (*read)(void *user, void *out_buf, size_t bytes);
    int64_t (*seek)(void *user, int64_t offset, LnvMediaSeekOrigin origin);
    int64_t (*tell)(void *user);
    int64_t (*total_size)(void *user);
    bool    (*get_fd)(void *user, LnvMediaReaderFd *out_fd);
    void    (*cancel)(void *user);
    void    (*close)(void *user);
    void    *user;
} LnvMediaReader;
```

Custom stream reader callbacks. `read`/`seek`/`tell`/`total_size`/`get_fd`/`close` are called
on whichever thread currently uses the LnvMediaSource (the feeder thread once attached; for a file with picture and
sound also threads of the system's decoders), but never by two threads at a time.
`read` returns the number of bytes, which may be less than `bytes` anywhere, 0 at the end, or a negative number after
an error.
`cancel` (optional) must be thread-safe and idempotent; invoked from [owner-thread] to unblock a slow `read`, during
`lnv_media_audio_feeder_destroy` and lnv_media_player_close, _open, _open_item and _destroy. From then on `read` must
not wait any more, so make a new source to play the file again.

#### `LnvMediaSourceDesc`

```c
typedef struct LnvMediaSourceDesc {
    uint32_t       size;
    LnvMediaLimits limits;      /* zero-initialized = hard-cap defaults */
    bool           copy_memory; /* open_memory only: true = copy bytes into source */
} LnvMediaSourceDesc;
```

Options for opening an LnvMediaSource.

#### `lnv_media_source_desc_default`

```c
LNV_INLINE LnvMediaSourceDesc lnv_media_source_desc_default(void)
;
```

#### `lnv_media_source_open_fs`

```c
LNV_API LnvResult lnv_media_source_open_fs(LnvContext *ctx, LnvFileSystem *fs, const char *path,
                                           const LnvMediaSourceDesc *desc, LnvMediaSource **out_source);
```

Open a media source through an LnvFileSystem (NULL uses `lnv_native_file_system()`).
Native filesystem uses 64-bit random OS file I/O (never mmap) supporting RF64 > 4 GiB.
Custom LnvFileSystem implementations without random seek are treated as forward streams.

@thread any-thread
@ownership Caller owns `*out_source`; borrows `ctx` and `fs` (must outlive source).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_IO,
        LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_source_open_memory`

```c
LNV_API LnvResult lnv_media_source_open_memory(LnvContext *ctx, const void *data, size_t size,
                                               const LnvMediaSourceDesc *desc, LnvMediaSource **out_source);
```

Open a media source from a read-only memory buffer (capped at LNV_MEDIA_MAX_MEMORY_SOURCE_BYTES).

@thread any-thread
@ownership Caller owns `*out_source`; if `desc->copy_memory` is false, `data` must stay valid until destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_UNSUPPORTED,
        LNV_ERR_LIMIT_EXCEEDED (> 1 GiB), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_source_open_reader`

```c
LNV_API LnvResult lnv_media_source_open_reader(LnvContext *ctx, const LnvMediaReader *reader,
                                               const LnvMediaSourceDesc *desc, LnvMediaSource **out_source);
```

Open a media source from a custom LnvMediaReader (no 4 GiB cap; supports RF64 > 4 GiB).

@thread any-thread
@ownership Caller owns `*out_source`; `reader->close(user)` is invoked on destroy if non-NULL.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO, LNV_ERR_INVALID_DATA,
        LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_source_destroy`

```c
LNV_API void lnv_media_source_destroy(LnvMediaSource *source);
```

Destroy an LnvMediaSource. Accepts NULL.
Precondition: no active LnvMediaAudioDecoder is attached to this source.

@thread any-thread (not concurrent on same instance)
@ownership Releases `source` and invokes `reader->close` if present.
@return void
@stability experimental

### Audio Track Enumeration

#### `LnvMediaTrackKind`

```c
typedef uint32_t LnvMediaTrackKind;
```

```c
#define LNV_MEDIA_TRACK_UNKNOWN  0u
#define LNV_MEDIA_TRACK_AUDIO    1u
#define LNV_MEDIA_TRACK_VIDEO    2u /* enumerated in containers; decoding deferred to Phase 4 */
#define LNV_MEDIA_TRACK_SUBTITLE 3u /* enumerated in containers; decoding deferred to Phase 4 */
```

#### `LnvMediaAudioTrackInfo`

```c
typedef struct LnvMediaAudioTrackInfo {
    uint32_t             track_index;
    LnvMediaTrackKind    kind;                 /* LNV_MEDIA_TRACK_AUDIO */
    LnvMediaCodec        codec;
    LnvMediaBackendLayer backend_layer;
    LnvAudioSpec         native_spec;          /* format/sample_rate/channels/valid_bits */
    uint64_t             total_frames;         /* 0 if unknown/unseekable/chained Ogg (post-trim) */
    int64_t              duration_ns;          /* 0 if unknown/unseekable/chained Ogg */
    uint32_t             bitrate_bps;          /* 0 if unknown */
    uint32_t             opus_pre_skip;        /* OpusHead.pre_skip samples (0 for non-Opus) */
    int16_t              opus_output_gain_q8;  /* informational ONLY: Q7.8 dB already applied by decoder */
    bool                 is_seekable;
    bool                 is_chained_ogg;       /* chained Ogg detected -> total_frames/duration_ns == 0 */
    bool                 is_bitperfect_capable;/* native integer PCM without lossy float round-trip */
    char                 container_name[16];   /* e.g. "wav", "rf64", "flac", "mp3", "ogg", "mp4" */
} LnvMediaAudioTrackInfo;
```

Metadata and format description for one audio track discovered in an LnvMediaSource.
For Opus, `opus_output_gain_q8` is informational only (the decoder applies it by default).

#### `lnv_media_source_audio_track_count`

```c
LNV_API uint32_t lnv_media_source_audio_track_count(const LnvMediaSource *source);
```

Return the number of audio tracks in `source` (0 if `source == NULL`).

@thread any-thread (not concurrent on same instance)
@ownership Read-only query.
@return Audio track count.
@stability experimental

#### `lnv_media_source_audio_track_info`

```c
LNV_API LnvResult lnv_media_source_audio_track_info(const LnvMediaSource *source, uint32_t track_index,
                                                    LnvMediaAudioTrackInfo *out_info);
```

Query audio track info for `track_index`.

@thread any-thread (not concurrent on same instance)
@ownership Writes track info into caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_NOT_FOUND.
@stability experimental

### Source Summary & Video / Subtitle Track Enumeration (RFC-0019 §3.3)

#### `LnvMediaSourceInfo`

```c
typedef struct LnvMediaSourceInfo {
    uint32_t audio_track_count;
    uint32_t video_track_count;
    uint32_t subtitle_track_count;
    bool     is_seekable;
    bool     tracks_truncated;    /* true when container declared > LNV_MEDIA_MAX_TRACKS (64) */
    char     container_name[16];  /* e.g. "mp4", "ivf", "flac", "wav" */
} LnvMediaSourceInfo;
```

#### `lnv_media_source_info`

```c
LNV_API LnvResult lnv_media_source_info(const LnvMediaSource *source, LnvMediaSourceInfo *out_info);
```

Query summary information for `source`, including track counts and `tracks_truncated`.

@thread any-thread (not concurrent on same instance)
@ownership Writes into caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_BUSY.
@stability experimental

#### `LnvMediaVideoTrackInfo`

```c
typedef struct LnvMediaVideoTrackInfo {
    uint32_t             track_index;
    LnvMediaTrackKind    kind;               /* LNV_MEDIA_TRACK_VIDEO */
    LnvMediaCodec        codec;
    LnvMediaBackendLayer backend_layer;      /* resolved decoder layer; NONE if no decoder available */
    uint32_t             width;              /* coded visible width */
    uint32_t             height;             /* coded visible height */
    uint32_t             display_width;      /* SAR-adjusted display width */
    uint32_t             display_height;     /* SAR-adjusted display height */
    uint32_t             bit_depth;          /* 8 or 10 */
    LnvYuvPixelLayout    native_layout;      /* expected decoded layout (may refine after first frame) */
    LnvYuvColorSpace     color_space;
    uint32_t             fps_num;            /* 0 if variable/unknown */
    uint32_t             fps_den;            /* 1 if fps_num == 0 */
    int64_t              duration_ns;        /* 0 if unknown */
    uint64_t             frame_count;        /* 0 if unknown */
    uint32_t             bitrate_bps;        /* 0 if unknown */
    bool                 is_seekable;
    char                 container_name[16]; /* e.g. "mp4", "ivf" */
    char                 language[16];       /* BCP-47 / ISO-639 if present, else "" */
} LnvMediaVideoTrackInfo;
```

#### `LnvMediaSubtitleTrackRef`

```c
typedef struct LnvMediaSubtitleTrackRef {
    uint32_t          track_index;
    LnvMediaTrackKind kind;         /* LNV_MEDIA_TRACK_SUBTITLE */
    LnvMediaCodec     codec;        /* LNV_MEDIA_CODEC_SRT / WEBVTT / UNKNOWN */
    bool              is_default;
    char              language[16];
    char              title[64];
} LnvMediaSubtitleTrackRef;
```

#### `lnv_media_source_video_track_count`

```c
LNV_API uint32_t lnv_media_source_video_track_count(const LnvMediaSource *source);
```

Return the number of video tracks in `source` (0 if `source == NULL`).
@thread any-thread (not concurrent on same instance)
@ownership Read-only query.
@return Video track count.
@stability experimental

#### `lnv_media_source_video_track_info`

```c
LNV_API LnvResult lnv_media_source_video_track_info(const LnvMediaSource *source, uint32_t track_index,
                                                    LnvMediaVideoTrackInfo *out_info);
```

Query video track info for `track_index`.
@thread any-thread (not concurrent on same instance)
@ownership Writes track info into caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_NOT_FOUND.
@stability experimental

#### `lnv_media_source_subtitle_track_count`

```c
LNV_API uint32_t lnv_media_source_subtitle_track_count(const LnvMediaSource *source);
```

Return the number of container-embedded subtitle tracks in `source` (0 if `source == NULL`).
@thread any-thread (not concurrent on same instance)
@ownership Read-only query.
@return Subtitle track count.
@stability experimental

#### `lnv_media_source_subtitle_track_info`

```c
LNV_API LnvResult lnv_media_source_subtitle_track_info(const LnvMediaSource *source, uint32_t track_index,
                                                       LnvMediaSubtitleTrackRef *out_info);
```

Query embedded subtitle track reference for `track_index`.
@thread any-thread (not concurrent on same instance)
@ownership Writes track reference into caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_NOT_FOUND.
@stability experimental

### Read-Only Metadata

#### `LnvMediaMetaSourceFormat`

```c
typedef uint32_t LnvMediaMetaSourceFormat;
```

```c
#define LNV_MEDIA_META_NONE  0u
#define LNV_MEDIA_META_ID3V2 1u
#define LNV_MEDIA_META_ID3V1 2u
#define LNV_MEDIA_META_FLAC  3u
#define LNV_MEDIA_META_OGG   4u
#define LNV_MEDIA_META_MP4   5u
```

#### `LnvMediaMetaTruncatedFlags`

```c
typedef uint32_t LnvMediaMetaTruncatedFlags;
```

```c
#define LNV_MEDIA_TRUNC_TEXT_VALUE           (1u << 0) /* text tag > max_tag_value_bytes */
#define LNV_MEDIA_TRUNC_TEXT_TOTAL           (1u << 1) /* retained text reached max_text_total_bytes */
#define LNV_MEDIA_TRUNC_ENTRY_COUNT          (1u << 2) /* tag count reached max_tag_entries */
#define LNV_MEDIA_TRUNC_COVER_SIZE           (1u << 3) /* cover > max_cover_bytes or Base64 cap */
#define LNV_MEDIA_TRUNC_COVER_TOTAL          (1u << 4) /* retained covers reached total byte or count cap */
#define LNV_MEDIA_TRUNC_NONSEEK_READ         (1u << 5) /* non-seekable metadata scan reached byte cap */
#define LNV_MEDIA_TRUNC_ID3V2_OVERSIZED_SKIP (1u << 6) /* ID3v2 tag > scan cap; skipped via header size */
#define LNV_MEDIA_TRUNC_CONTAINER_LIMIT      (1u << 7) /* box depth > 16 or box count > 4096 */
#define LNV_MEDIA_TRUNC_OGG_LIMIT            (1u << 8) /* Ogg packet > 1 MiB or header > 64 pages */
```

#### `LnvMediaTextField`

```c
typedef struct LnvMediaTextField {
    const char    *utf8;           /* valid NUL-terminated UTF-8, or NULL if absent */
    uint32_t       utf8_size;      /* byte length excluding NUL */
    const uint8_t *raw_bytes;      /* non-NULL iff is_legacy_8bit == true */
    uint32_t       raw_size;       /* byte length of raw_bytes */
    bool           is_legacy_8bit; /* true for ID3v2 enc=0 or ID3v1 */
} LnvMediaTextField;
```

Text metadata field with guaranteed valid UTF-8 and optional unmodified legacy 8-bit bytes
(for ID3v2 encoding 0 or ID3v1 so applications can re-decode GBK/Shift-JIS/Big5).

#### `LnvMediaTagPair`

```c
typedef struct LnvMediaTagPair {
    LnvMediaTextField key;
    LnvMediaTextField value;
} LnvMediaTagPair;
```

#### `LnvMediaCoverType`

```c
typedef uint32_t LnvMediaCoverType;
```

```c
#define LNV_MEDIA_COVER_OTHER  0u
#define LNV_MEDIA_COVER_FRONT  3u
#define LNV_MEDIA_COVER_BACK   4u
#define LNV_MEDIA_COVER_ARTIST 8u
```

Standard ID3v2 APIC / FLAC PICTURE values 0..20 are passed through verbatim; values > 20 map to 0.

#### `LnvMediaCoverArt`

```c
typedef struct LnvMediaCoverArt {
    LnvMediaCoverType type;     /* 0..20 verbatim (values > 20 -> 0) */
    char              mime[64]; /* e.g. "image/jpeg", "image/png" */
    const uint8_t    *data;     /* verified PNG/JPEG magic bytes; undecoded */
    uint32_t          size;     /* <= LNV_MEDIA_MAX_COVER_BYTES */
} LnvMediaCoverArt;
```

#### `LnvMediaReplayGain`

```c
typedef struct LnvMediaReplayGain {
    bool  has_track_gain;
    float track_gain_db;
    bool  has_track_peak;
    float track_peak;
    bool  has_album_gain;
    float album_gain_db;
    bool  has_album_peak;
    float album_peak;
    bool  has_r128_track_gain;
    float r128_track_gain_db;  /* relative to post-OpusHead.output_gain decoded level */
    bool  has_r128_album_gain;
    float r128_album_gain_db;  /* relative to post-OpusHead.output_gain decoded level */
} LnvMediaReplayGain;
```

#### `LnvMediaMetadataView`

```c
typedef struct LnvMediaMetadataView {
    LnvMediaMetaSourceFormat   source_format;
    LnvMediaTextField          title;
    LnvMediaTextField          artist;
    LnvMediaTextField          album;
    LnvMediaTextField          album_artist;
    LnvMediaTextField          genre;
    LnvMediaTextField          date;
    LnvMediaTextField          comment;
    uint32_t                   track_number;
    uint32_t                   track_total;
    uint32_t                   disc_number;
    uint32_t                   disc_total;
    int64_t                    duration_ns;
    LnvMediaReplayGain         replay_gain;
    const LnvMediaCoverArt    *covers;
    uint32_t                   cover_count;
    const LnvMediaTagPair     *extra_tags;    /* custom tags + 2nd..Nth values of multi-valued fields */
    uint32_t                   extra_tag_count;
    bool                       truncated;
    LnvMediaMetaTruncatedFlags truncated_flags;
} LnvMediaMetadataView;
```

#### `LnvMediaMetaReadDesc`

```c
typedef struct LnvMediaMetaReadDesc {
    uint32_t       size;
    LnvMediaLimits limits;       /* zero = inherit source limits */
    bool           skip_covers;  /* true = fast library scan without retaining cover bytes */
} LnvMediaMetaReadDesc;
```

#### `lnv_media_meta_read_desc_default`

```c
LNV_INLINE LnvMediaMetaReadDesc lnv_media_meta_read_desc_default(void)
;
```

#### `lnv_media_source_read_metadata`

```c
LNV_API LnvResult lnv_media_source_read_metadata(LnvMediaSource *source, const LnvMediaMetaReadDesc *desc,
                                                 LnvMediaMetadata **out_meta);
```

Parse read-only tags and cover art from `source` into an immutable, decoupled LnvMediaMetadata.
Individual oversized items are skipped with `truncated = true` and `LNV_OK` returned.

@thread any-thread (not concurrent on same source; fails with BUSY if attached to feeder or player)
@ownership Caller owns `*out_meta` (valid even after `source` is destroyed).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_BUSY, LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_metadata_view`

```c
LNV_API LnvResult lnv_media_metadata_view(const LnvMediaMetadata *meta, LnvMediaMetadataView *out_view);
```

Obtain a read-only borrowed view into an immutable LnvMediaMetadata snapshot.

@thread any-thread (concurrent read-safe)
@ownership Borrowed pointers inside `*out_view` stay valid until `lnv_media_metadata_destroy(meta)`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_media_metadata_destroy`

```c
LNV_API void lnv_media_metadata_destroy(LnvMediaMetadata *meta);
```

Destroy an LnvMediaMetadata snapshot. Accepts NULL.

@thread any-thread (when no other readers remain)
@ownership Releases `meta` and its internal arena.
@return void
@stability experimental

### Pull-Based Audio Decoder

#### `LnvMediaSeekMode`

```c
typedef uint32_t LnvMediaSeekMode;
```

```c
#define LNV_MEDIA_SEEK_EXACT 0u /* sample-accurate seek (honors Opus pre-roll & encoder delay) */
#define LNV_MEDIA_SEEK_FAST  1u /* nearest packet/frame boundary */
#define LNV_MEDIA_SEEK_SCRUB 2u /* keyframe-only preview, coalesced & throttled to scrub_throttle_ns */
```

#### `LnvMediaAudioDecoderDesc`

```c
typedef struct LnvMediaAudioDecoderDesc {
    uint32_t       size;
    uint32_t       track_index;       /* default 0 */
    LnvAudioFormat output_format;     /* UNKNOWN = track native; F32; or lossless widening integer (narrowing -> INVALID_ARGUMENT) */
    uint32_t       output_valid_bits; /* 0 = container width or track native valid_bits */
} LnvMediaAudioDecoderDesc;
```

#### `lnv_media_audio_decoder_desc_default`

```c
LNV_INLINE LnvMediaAudioDecoderDesc lnv_media_audio_decoder_desc_default(void)
;
```

#### `lnv_media_audio_decoder_create`

```c
LNV_API LnvResult lnv_media_audio_decoder_create(LnvMediaSource *source, const LnvMediaAudioDecoderDesc *desc,
                                                 LnvMediaAudioDecoder **out_decoder);
```

Create a pull-based audio decoder on `source`. At most one active decoder may exist per source.
Lossy integer narrowing (e.g. 24-bit source requested as S16) is rejected with INVALID_ARGUMENT.

@thread any-thread (not concurrent on same source)
@ownership Caller owns `*out_decoder`; borrows `source` (decoder must be destroyed before source).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_BUSY, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA,
        LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.
@stability experimental

#### `lnv_media_audio_decoder_destroy`

```c
LNV_API void lnv_media_audio_decoder_destroy(LnvMediaAudioDecoder *decoder);
```

Destroy an LnvMediaAudioDecoder and detach it from its source. Accepts NULL.
Precondition: decoder is not currently attached to an LnvMediaAudioFeeder.

@thread any-thread (not concurrent on same instance)
@ownership Releases `decoder` (does not destroy `source`).
@return void
@stability experimental

#### `lnv_media_audio_decoder_spec`

```c
LNV_API LnvResult lnv_media_audio_decoder_spec(const LnvMediaAudioDecoder *decoder, LnvAudioSpec *out_spec);
```

Query the decoded PCM output specification (`LnvAudioSpec`).

@thread any-thread (not concurrent on same instance)
@ownership Writes spec into caller-owned `*out_spec`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_BUSY.
@stability experimental

#### `lnv_media_audio_decoder_read_frames`

```c
LNV_API LnvResult lnv_media_audio_decoder_read_frames(LnvMediaAudioDecoder *decoder, void *out_pcm,
                                                      uint32_t max_frames, uint32_t *out_frames_read);
```

Pull up to `max_frames` interleaved PCM frames into `out_pcm`.
Requests > LNV_MEDIA_MAX_READ_FRAMES (65,536) are clamped to 65,536 (short read, LNV_OK).
Writes actual frames decoded to `*out_frames_read`; 0 indicates clean EOF.
After LNV_ERR_IO, which may come with the frames before the failure, and after a seek that has failed, a seek has to
work before there is more to read.

@thread any-thread (not concurrent on same instance)
@ownership Writes decoded PCM into caller-owned `out_pcm`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_BUSY, LNV_ERR_IO, LNV_ERR_INVALID_DATA, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_audio_decoder_seek`

```c
LNV_API LnvResult lnv_media_audio_decoder_seek(LnvMediaAudioDecoder *decoder, uint64_t target_frame,
                                               LnvMediaSeekMode mode, uint64_t *out_actual_frame);
```

Seek to `target_frame` (post-trim of encoder delay / Opus pre_skip).
Writes actual landed frame index to `*out_actual_frame` if non-NULL.

@thread any-thread (not concurrent on same instance)
@ownership Mutates decoder stream position.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, LNV_ERR_INVALID_DATA, or
        LNV_ERR_OUT_OF_MEMORY.
@stability experimental

### Pull-Based Video Decoder & Video Frames (RFC-0019 §3.4)

#### `LnvMediaHwFallbackReason`

```c
typedef uint32_t LnvMediaHwFallbackReason;
```

```c
#define LNV_MEDIA_HW_FALLBACK_NONE                   0u /* hardware decode active (or SW was requested) */
#define LNV_MEDIA_HW_FALLBACK_NO_GPU                 1u /* caller passed gpu == NULL */
#define LNV_MEDIA_HW_FALLBACK_UNSUPPORTED_CODEC      2u /* codec/profile/bit-depth/resolution unsupported in HW */
#define LNV_MEDIA_HW_FALLBACK_API_MISMATCH           3u /* e.g. Windows MF x Vulkan RHI (ADR-0008 OQ-2, TD-022) */
#define LNV_MEDIA_HW_FALLBACK_DRIVER_ERROR           4u /* runtime HW init/decode failed; fell back to SW */
#define LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD 5u /* embedded D3D11 host device lacks ID3D10Multithread (§1.4) */
```

#### `LnvMediaVideoDecoderDesc`

```c
typedef struct LnvMediaVideoDecoderDesc {
    uint32_t      size;                    /* = sizeof(LnvMediaVideoDecoderDesc) */
    uint32_t      track_index;             /* default 0 */
    LnvGpuDevice *gpu;                     /* optional borrowed GPU device for same-API zero-copy; NULL = CPU-only */
    bool          prefer_hardware;         /* default true */
    bool          allow_software_fallback; /* default true; if false and HW unavailable, create returns UNSUPPORTED */
    uint32_t      max_dav1d_threads;       /* 0 = default min(4, cpu_cores); clamped to [1, 4] (ADR-0008 §7) */
} LnvMediaVideoDecoderDesc;
```

#### `lnv_media_video_decoder_desc_default`

```c
LNV_INLINE LnvMediaVideoDecoderDesc lnv_media_video_decoder_desc_default(void)
;
```

#### `LnvMediaVideoDecodeInfo`

```c
typedef struct LnvMediaVideoDecodeInfo {
    LnvMediaBackendLayer     active_layer;
    bool                     hardware_active;
    bool                     zero_copy_active;
    LnvMediaHwFallbackReason fallback_reason;
    char                     detail[64];
} LnvMediaVideoDecodeInfo;
```

#### `LnvMediaVideoFrameInfo`

```c
typedef struct LnvMediaVideoFrameInfo {
    int64_t           pts_ns;          /* presentation timestamp (>= 0) */
    int64_t           duration_ns;     /* frame duration in ns (0 if unknown) */
    uint32_t          width;           /* visible pixels */
    uint32_t          height;
    uint32_t          display_width;
    uint32_t          display_height;
    LnvYuvPixelLayout layout;
    LnvYuvColorSpace  color_space;
    bool              is_keyframe;
    bool              is_gpu_backed;   /* true if frame holds native zero-copy GPU surface */
    uint64_t          gpu_generation;  /* lnv_gpu_device_generation at decode time (0 if CPU-backed) */
} LnvMediaVideoFrameInfo;
```

#### `LnvMediaVideoCpuPlanes`

```c
typedef struct LnvMediaVideoCpuPlanes {
    const uint8_t *data[3];      /* read-only pointers valid while frame is retained */
    uint32_t       row_pitch[3]; /* bytes per row */
    uint32_t       width[3];     /* plane pixel width */
    uint32_t       height[3];    /* plane pixel height */
    uint32_t       plane_count;
} LnvMediaVideoCpuPlanes;
```

#### `lnv_media_video_decoder_create`

```c
LNV_API LnvResult lnv_media_video_decoder_create(LnvMediaSource *source,
                                                 const LnvMediaVideoDecoderDesc *desc,
                                                 LnvMediaVideoDecoder **out_decoder);
```

Create a pull-based video decoder on `source` (RFC-0019 §3.4).
At most one active decoder or player may attach to `source` at a time.
After LNV_ERR_DEVICE_LOST a decoder only gives that: destroy it, and create another one when the device is recovered.
LnvMediaPlayer does so by itself.

@thread owner-thread of `desc->gpu` if non-NULL; otherwise any-thread (not concurrent on `source`)
@ownership Caller owns `*out_decoder`; borrows `source` and optional `desc->gpu` until destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY, LNV_ERR_NOT_FOUND,
        LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_DEVICE_LOST, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_video_decoder_destroy`

```c
LNV_API void lnv_media_video_decoder_destroy(LnvMediaVideoDecoder *decoder);
```

Destroy an LnvMediaVideoDecoder and detach it from its source. Accepts NULL.

With pictures decoded on a D3D11 device this waits for threads of the system that use the device. Whoever calls it, or waits
for the thread that does, must not have the lock of the device (ID3D10Multithread::Enter), or it never returns.

@thread owner-thread of `gpu` if created with `gpu != NULL`; otherwise any-thread
@ownership Releases `decoder` (does not destroy `source` or `gpu`).
@return void
@stability experimental

#### `lnv_media_video_decoder_info`

```c
LNV_API LnvResult lnv_media_video_decoder_info(const LnvMediaVideoDecoder *decoder,
                                               LnvMediaVideoDecodeInfo *out_info);
```

Query active backend layer, hardware/zero-copy state, and fallback reason for `decoder`.

@thread owner-thread of `gpu` if created with `gpu != NULL`; otherwise any-thread (non-concurrent)
@ownership Writes into caller-owned `*out_info`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_video_decoder_read_frame`

```c
LNV_API LnvResult lnv_media_video_decoder_read_frame(LnvMediaVideoDecoder *decoder,
                                                     LnvMediaVideoFrame **out_frame);
```

Decode the next video frame in presentation order.
Returns LNV_OK with `*out_frame == NULL` at clean EOF.
Returns LNV_ERR_TIMEOUT when no decoded frame became available within this call
(call again later; not EOF and not a fatal stream error).

@thread owner-thread of `gpu` if created with `gpu != NULL`; otherwise any-thread (non-concurrent)
@ownership Caller owns returned `*out_frame` (refcount = 1); release with lnv_media_video_frame_release.
@return LNV_OK, LNV_ERR_TIMEOUT, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_IO,
        LNV_ERR_INVALID_DATA, LNV_ERR_DEVICE_LOST, LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_video_decoder_seek`

```c
LNV_API LnvResult lnv_media_video_decoder_seek(LnvMediaVideoDecoder *decoder, int64_t target_ns,
                                               LnvMediaSeekMode mode, int64_t *out_actual_ns);
```

Seek video decoder to `target_ns` (FAST = nearest keyframe; EXACT = decode & discard up to target_ns).
Writes landed PTS to `*out_actual_ns` if non-NULL.

@thread owner-thread of `gpu` if created with `gpu != NULL`; otherwise any-thread (non-concurrent)
@ownership Mutates decoder stream position.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO,
        LNV_ERR_INVALID_DATA, LNV_ERR_DEVICE_LOST, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_video_frame_retain`

```c
LNV_API void lnv_media_video_frame_retain(LnvMediaVideoFrame *frame);
```

Atomically increment the reference count of an immutable LnvMediaVideoFrame. Accepts NULL.

@thread any-thread
@ownership Adds one caller reference; pair with lnv_media_video_frame_release.
@return void
@stability experimental

#### `lnv_media_video_frame_release`

```c
LNV_API void lnv_media_video_frame_release(LnvMediaVideoFrame *frame);
```

Atomically decrement the reference count of `frame` and free resources at zero. Accepts NULL.

@thread any-thread
@ownership Releases one caller reference.
@return void
@stability experimental

#### `lnv_media_video_frame_info`

```c
LNV_API LnvResult lnv_media_video_frame_info(const LnvMediaVideoFrame *frame,
                                             LnvMediaVideoFrameInfo *out_info);
```

Query immutable metadata for `frame`.

@thread any-thread (concurrent read-safe)
@ownership Writes into caller-owned `*out_info`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_media_video_frame_hdr`

```c
LNV_API LnvResult lnv_media_video_frame_hdr(const LnvMediaVideoFrame *frame, LnvColorPrimaries *out_primaries,
                                            LnvHdrMetadata *out_hdr);
```

Which colours `frame` can have, and how bright it is meant to be (RFC-0055 section 9): for LnvGpuYuvFrame::primaries and ::hdr of
applications that make one themselves. LnvMediaPresentedFrame::yuv has it already. LNV_COLOR_PRIMARIES_UNKNOWN and zeros where
the file does not say.

@thread any-thread (concurrent read-safe)
@ownership Writes into caller-owned `*out_primaries` and `*out_hdr`; either may be NULL.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_media_video_frame_cpu_planes`

```c
LNV_API LnvResult lnv_media_video_frame_cpu_planes(const LnvMediaVideoFrame *frame,
                                                   LnvMediaVideoCpuPlanes *out_planes);
```

Map CPU planes of a CPU-backed frame. Returns LNV_ERR_UNSUPPORTED on GPU-only zero-copy frames
(no implicit GPU->CPU readback stall).

@thread any-thread (concurrent read-safe)
@ownership Borrowed plane pointers inside `*out_planes` stay valid while `frame` is retained.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_UNSUPPORTED.
@stability experimental

### Audio Stream Feeder Bridge (Compiled Only When LNV_HAS_AUDIO Is Defined)

#### `LnvMediaFeederFlags`

```c
typedef uint32_t LnvMediaFeederFlags;
```

```c
#define LNV_MEDIA_FEEDER_MANUAL 0x1u /* no background thread; caller pumps via feeder_pump */
```

#### `LnvMediaAudioFeederDesc`

```c
typedef struct LnvMediaAudioFeederDesc {
    uint32_t            size;
    LnvMediaFeederFlags flags;
    uint32_t            decode_chunk_frames; /* 0 = default (2048; clamped <= 65536) */
} LnvMediaAudioFeederDesc;
```

#### `lnv_media_audio_feeder_desc_default`

```c
LNV_INLINE LnvMediaAudioFeederDesc lnv_media_audio_feeder_desc_default(void)
;
```

#### `LnvMediaAudioFeederStats`

```c
typedef struct LnvMediaAudioFeederStats {
    uint64_t  total_frames_pushed; /* cumulative frames pushed across gapless tracks */
    uint64_t  current_track_frame; /* active track decoded frame cursor */
    uint32_t  queued_next_count;   /* 0 or 1 */
    uint32_t  finished_count;      /* handed-off decoders waiting for take_finished */
    bool      seek_pending;        /* true while async seek is pending on feeder thread */
    bool      reached_eof;         /* true once the end of the stream is marked, just before the last frame is heard */
    LnvResult last_decode_error;   /* LNV_OK unless background decode/IO failed */
} LnvMediaAudioFeederStats;
```

#### `lnv_media_audio_feeder_create`

```c
LNV_API LnvResult lnv_media_audio_feeder_create(LnvContext *ctx, LnvAudioOutput *output, LnvAudioStream stream,
                                                LnvMediaAudioDecoder *decoder, const LnvMediaAudioFeederDesc *desc,
                                                LnvMediaAudioFeeder **out_feeder);
```

Create an LnvMediaAudioFeeder bridging `decoder` into `output`/`stream`.
Starts a dedicated lightweight feeder thread unless `LNV_MEDIA_FEEDER_MANUAL` is set.

@thread owner-thread (same owner thread as `output`)
@ownership Caller owns `*out_feeder`; feeder borrows `output`, `stream`, and `decoder`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_STALE_HANDLE,
        LNV_ERR_BUSY, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_audio_feeder_destroy`

```c
LNV_API void lnv_media_audio_feeder_destroy(LnvMediaAudioFeeder *feeder);
```

Stop and destroy `feeder`. Signals stop, invokes optional `reader->cancel` on active/queued
sources, joins the feeder thread, and detaches all borrowed decoders without destroying them.
Accepts NULL.

@thread owner-thread
@ownership Releases `feeder`; caller remains responsible for destroying detached decoders/sources.
@return void
@stability experimental

#### `lnv_media_audio_feeder_seek`

```c
LNV_API LnvResult lnv_media_audio_feeder_seek(LnvMediaAudioFeeder *feeder, uint64_t target_frame,
                                              LnvMediaSeekMode mode, int64_t *out_target_ns);
```

Asynchronous, race-free seek with ZERO decoder IO on the owner thread.
Supports only `LNV_MEDIA_SEEK_EXACT` (`LNV_MEDIA_SEEK_FAST` returns `LNV_ERR_UNSUPPORTED`).
Writes target content timestamp (ns) to `*out_target_ns` if non-NULL.
`target_frame` is in the track that is being heard. Near the end of a track the feeder already reads the
next one; that one is then played again from its start after the first, so it must be seekable too. This
needs the decoder of the track heard: if `take_finished` has returned it before its boundary was heard,
the seek applies to the track after it. After a seek the content time of the stream counts from the start
of the track heard, and the boundary of every track before it is 0.

@thread owner-thread
@ownership Posts async seek request and updates stream seek anchor.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (not
        `LNV_MEDIA_SEEK_EXACT`, or a track is not seekable), LNV_ERR_STALE_HANDLE, or LNV_ERR_BUSY.
@stability experimental

#### `lnv_media_audio_feeder_queue_next`

```c
LNV_API LnvResult lnv_media_audio_feeder_queue_next(LnvMediaAudioFeeder *feeder, LnvMediaAudioDecoder *next_decoder);
```

Queue a same-spec next decoder for sample-accurate gapless handoff without calling `mark_eos`.
Exact handoff boundary is recorded at switch time and returned via `take_finished`.
Works until the last few dozen milliseconds of the current track. Then, or after a decode error, the end
of the stream is marked (`reached_eof`): the call returns LNV_ERR_PRECONDITION and does not take
`next_decoder`. Start it with a new feeder, after lnv_audio_stream_seek_reset or in a new stream.

@thread owner-thread
@ownership Feeder borrows `next_decoder` until `take_finished` or `feeder_destroy`; not at all on error.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY (one is queued already, or 16
        finished tracks wait for `take_finished`), or LNV_ERR_PRECONDITION (too late, see above).
@stability experimental

#### `lnv_media_audio_feeder_take_finished`

```c
LNV_API LnvResult lnv_media_audio_feeder_take_finished(LnvMediaAudioFeeder *feeder,
                                                       LnvMediaAudioDecoder **out_decoder,
                                                       uint64_t *out_boundary_frame,
                                                       int64_t *out_boundary_ns);
```

Retrieve the oldest finished (handed-off) decoder and its exact stream content handoff boundary.
`*out_boundary_ns` is on the clock of lnv_audio_stream_position: the next track is heard from
`content_ns >= *out_boundary_ns` on. `*out_boundary_frame` counts all frames pushed since create,
across seeks (like `total_frames_pushed`).
Detaches the returned decoder so the caller can safely destroy it and its source.

@thread owner-thread
@ownership Returns borrowed decoder back to caller ownership.
@return LNV_OK if a finished decoder was returned, LNV_ERR_NOT_FOUND if none is ready,
        LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_audio_feeder_pump`

```c
LNV_API LnvResult lnv_media_audio_feeder_pump(LnvMediaAudioFeeder *feeder, uint32_t max_frames, uint32_t *out_pushed);
```

Deterministic manual pump (valid only when `LNV_MEDIA_FEEDER_MANUAL` was set at creation).
Keep calling it until `reached_eof`, also when nothing is left to push: the end of the stream is marked by
the first call that finds little left to play, so that a next track can be queued until then.

@thread owner-thread
@ownership Pushes up to `max_frames` decoded frames into the attached LnvAudioStream.
@return LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD,
        LNV_ERR_IO, or LNV_ERR_INVALID_DATA.
@stability experimental

#### `lnv_media_audio_feeder_stats`

```c
LNV_API LnvResult lnv_media_audio_feeder_stats(const LnvMediaAudioFeeder *feeder, LnvMediaAudioFeederStats *out_stats);
```

Read a statistics snapshot of `feeder`. Briefly acquires the feeder thread's mutex to sync heard
progress; do not call from a real-time audio thread.

@thread owner-thread
@ownership Writes stats into caller-owned `*out_stats`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

### SRT / WebVTT Subtitle Parser & Query (RFC-0019 §4, ADR-0017 OQ-2)

#### `LnvMediaSubtitleFormat`

```c
typedef uint32_t LnvMediaSubtitleFormat;
```

```c
#define LNV_MEDIA_SUBTITLE_AUTO   0u /* sniff "WEBVTT" header vs SRT numeric cue */
#define LNV_MEDIA_SUBTITLE_SRT    1u
#define LNV_MEDIA_SUBTITLE_WEBVTT 2u
```

#### `LnvMediaSubtitleStyleFlags`

```c
typedef uint32_t LnvMediaSubtitleStyleFlags;
```

```c
#define LNV_MEDIA_SUB_STYLE_BOLD      (1u << 0) /* <b> */
#define LNV_MEDIA_SUB_STYLE_ITALIC    (1u << 1) /* <i> */
#define LNV_MEDIA_SUB_STYLE_UNDERLINE (1u << 2) /* <u> */
#define LNV_MEDIA_SUB_STYLE_COLOR     (1u << 3) /* <font color="#RRGGBB"> / WebVTT basic color */
```

#### `LnvMediaSubtitleAlign`

```c
typedef uint32_t LnvMediaSubtitleAlign;
```

```c
#define LNV_MEDIA_SUB_ALIGN_CENTER 0u
#define LNV_MEDIA_SUB_ALIGN_START  1u
#define LNV_MEDIA_SUB_ALIGN_END    2u
```

#### `LnvMediaSubtitleTruncFlags`

```c
typedef uint32_t LnvMediaSubtitleTruncFlags;
```

```c
#define LNV_MEDIA_SUB_TRUNC_CUE_BYTES   (1u << 0) /* cue text exceeded 4 KiB */
#define LNV_MEDIA_SUB_TRUNC_CUE_COUNT   (1u << 1) /* total cues exceeded 65,536 */
#define LNV_MEDIA_SUB_TRUNC_SPAN_COUNT  (1u << 2) /* style spans in one cue exceeded 64 */
#define LNV_MEDIA_SUB_TRUNC_TAG_DEPTH   (1u << 3) /* tag nesting exceeded 16 */
```

#### `LnvMediaSubtitleSpan`

```c
typedef struct LnvMediaSubtitleSpan {
    uint32_t                   byte_offset; /* valid UTF-8 byte offset within cue->utf8 */
    uint32_t                   byte_len;
    LnvMediaSubtitleStyleFlags flags;
    LnvColor8                  color;       /* valid when LNV_MEDIA_SUB_STYLE_COLOR is set */
} LnvMediaSubtitleSpan;
```

#### `LnvMediaSubtitleCue`

```c
typedef struct LnvMediaSubtitleCue {
    int64_t                     start_ns;     /* inclusive [start_ns, end_ns) */
    int64_t                     end_ns;       /* strictly > start_ns */
    const char                 *utf8;         /* valid NUL-terminated UTF-8 (normalized \n, U+FFFD on bad bytes) */
    uint32_t                    utf8_size;
    const LnvMediaSubtitleSpan *spans;        /* sorted, non-overlapping flattened byte spans */
    uint32_t                    span_count;
    LnvMediaSubtitleAlign       align;
    float                       line_percent; /* < 0.0f = default bottom placement; [0.0, 100.0] from WebVTT line: */
} LnvMediaSubtitleCue;
```

#### `LnvMediaSubtitleTrackInfo`

```c
typedef struct LnvMediaSubtitleTrackInfo {
    LnvMediaSubtitleFormat     format;
    uint32_t                   cue_count;
    int64_t                    duration_ns;     /* max(end_ns) across cues, or 0 */
    bool                       truncated;
    LnvMediaSubtitleTruncFlags truncated_flags;
} LnvMediaSubtitleTrackInfo;
```

#### `lnv_media_subtitle_open_memory`

```c
LNV_API LnvResult lnv_media_subtitle_open_memory(LnvContext *ctx, const void *data, size_t size,
                                                 LnvMediaSubtitleFormat format,
                                                 LnvMediaSubtitleTrack **out_track);
```

Parse an untrusted SRT or WebVTT subtitle document from memory (RFC-0019 §4).
Strips UTF-8 BOM, normalizes line endings to `\n`, replaces invalid UTF-8 with U+FFFD,
decodes safe HTML entities (`&amp;`, `&lt;`, `&gt;`, `&nbsp;`), extracts allowlisted
inline styles (`<b>`, `<i>`, `<u>`, `<font color="...">`, WebVTT basic color classes),
and builds an immutable start-sorted query index.

@thread any-thread
@ownership Caller owns `*out_track`; destroy with lnv_media_subtitle_destroy.
           Borrows `data` only for the duration of the call; `ctx` allocator must outlive the track.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (> 4 MiB), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_subtitle_open_fs`

```c
LNV_API LnvResult lnv_media_subtitle_open_fs(LnvContext *ctx, const LnvFileSystem *fs, const char *path,
                                             LnvMediaSubtitleFormat format,
                                             LnvMediaSubtitleTrack **out_track);
```

Read and parse an untrusted SRT or WebVTT subtitle file from `fs` (NULL = native filesystem).

@thread any-thread
@ownership Caller owns `*out_track`; destroy with lnv_media_subtitle_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_IO,
        LNV_ERR_LIMIT_EXCEEDED (> 4 MiB), or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_subtitle_destroy`

```c
LNV_API void lnv_media_subtitle_destroy(LnvMediaSubtitleTrack *track);
```

Destroy an immutable subtitle track (NULL-safe).

@thread any-thread (after all concurrent readers finish)
@ownership Releases all memory owned by `track`.
@return void.
@stability experimental

#### `lnv_media_subtitle_info`

```c
LNV_API LnvResult lnv_media_subtitle_info(const LnvMediaSubtitleTrack *track,
                                          LnvMediaSubtitleTrackInfo *out_info);
```

Query summary metadata and truncation flags of `track`.

@thread any-thread (concurrent read-safe)
@ownership Writes value copy into `*out_info`.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

#### `lnv_media_subtitle_cue_at`

```c
LNV_API LnvResult lnv_media_subtitle_cue_at(const LnvMediaSubtitleTrack *track, uint32_t index,
                                            LnvMediaSubtitleCue *out_cue);
```

Retrieve cue at sorted `index` (`0 <= index < info.cue_count`).

@thread any-thread (concurrent read-safe)
@ownership Borrowed pointers inside `*out_cue` stay valid until lnv_media_subtitle_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_NOT_FOUND.
@stability experimental

#### `lnv_media_subtitle_query`

```c
LNV_API LnvResult lnv_media_subtitle_query(const LnvMediaSubtitleTrack *track, int64_t content_ns,
                                           LnvMediaSubtitleCue *out_cues, uint32_t max_cues,
                                           uint32_t *out_count);
```

Query all cues active at `content_ns` (`start_ns <= content_ns < end_ns`).
Zero heap allocation; average-case O(log N + K) via start-sorted index + prefix max_end_ns
(worst case O(N) when an early long-lived cue spans the queried timestamp).
Writes up to `max_cues` into `out_cues` and total active count into `*out_count`.

@thread any-thread (concurrent read-safe)
@ownership Borrowed pointers inside `out_cues[i]` stay valid until lnv_media_subtitle_destroy.
@return LNV_OK or LNV_ERR_INVALID_ARGUMENT.
@stability experimental

### Synchronized Media Player Engine (RFC-0019 §5)

#### `LnvMediaPlayerState`

```c
typedef uint32_t LnvMediaPlayerState;
```

```c
#define LNV_MEDIA_PLAYER_IDLE        0u /* created, no source opened */
#define LNV_MEDIA_PLAYER_READY       1u /* source opened, paused at initial/seeked position */
#define LNV_MEDIA_PLAYER_PLAYING     2u
#define LNV_MEDIA_PLAYER_PAUSED      3u
#define LNV_MEDIA_PLAYER_BUFFERING   4u /* stalled waiting for demux/decode */
#define LNV_MEDIA_PLAYER_ENDED       5u /* everything has been heard and shown; never entered with LOOP on a
```

```c
#define LNV_MEDIA_PLAYER_DEVICE_LOST 6u /* paused awaiting lnv_media_player_on_device_restored */
#define LNV_MEDIA_PLAYER_ERROR       7u /* fatal decode/IO error, reported by one event; stop() starts over */
```

#### `LnvMediaClockSource`

```c
typedef uint32_t LnvMediaClockSource;
```

```c
#define LNV_MEDIA_CLOCK_MONOTONIC 0u /* monotonic H-clock scaled by playback_rate */
#define LNV_MEDIA_CLOCK_AUDIO     1u /* LnvAudioStream content clock (RFC-0012 LnvAudioPosition) */
```

#### `LnvMediaPosition`

```c
typedef struct LnvMediaPosition {
    int64_t             content_ns;       /* audible/visible media position at host_time_ns, at most duration_ns;
                                           * the target already while a seek is under way */
    int64_t             host_time_ns;     /* lnv_time_now_ns() when evaluated */
    int64_t             duration_ns;      /* 0 if unknown */
    uint32_t            generation;       /* increments on every completed Seek / track switch / device restore /
                                           * round of a loop / next item */
    float               playback_rate;    /* effective rate (0.0 when paused/buffering/ended/device_lost, and
                                           * while a seek is under way) */
    LnvMediaClockSource clock_source;
    int64_t             av_sync_error_ns; /* last presented video PTS - master clock */
    LnvMediaPlayerState state;
    uint64_t            item_id;          /* the item being heard; 0 for what lnv_media_player_open opened. All times
                                           * are its own: from its `start_ns` on */
} LnvMediaPosition;
```

#### `lnv_media_position_at`

```c
LNV_INLINE int64_t lnv_media_position_at(const LnvMediaPosition *pos, int64_t target_h_ns)
;
```

Extrapolate content timestamp (ns) at `target_h_ns` from a position snapshot.
Pure calculation; safe on any thread.

@thread any-thread
@ownership Pure read of `*pos`.
@return Clamped content timestamp in nanoseconds (>= 0).
@stability experimental

#### `LnvMediaPlayerEventType`

```c
typedef uint32_t LnvMediaPlayerEventType;
```

```c
#define LNV_MEDIA_EVENT_NONE                 0u
#define LNV_MEDIA_EVENT_STATE_CHANGED        1u
#define LNV_MEDIA_EVENT_FIRST_FRAME_READY    2u
#define LNV_MEDIA_EVENT_BUFFERING_START      3u
#define LNV_MEDIA_EVENT_BUFFERING_END        4u
#define LNV_MEDIA_EVENT_SEEK_COMPLETED       5u  /* answers lnv_media_player_seek only; merged seeks get one */
#define LNV_MEDIA_EVENT_ENDED                6u
#define LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW    7u  /* detail + fallback_reason */
#define LNV_MEDIA_EVENT_KEYFRAME_FALLBACK    8u  /* rate > 2x decode lag -> keyframe-only */
#define LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE 9u  /* rate outside [0.5, 2.0], or not 1 on a BITPERFECT or LOW_LATENCY output */
#define LNV_MEDIA_EVENT_DEVICE_LOST_PAUSED   10u
#define LNV_MEDIA_EVENT_DEVICE_RESTORED      11u
#define LNV_MEDIA_EVENT_ERROR                12u
#define LNV_MEDIA_EVENT_ITEM_STARTED         13u /* item_id is heard from now on; position and duration are its own */
#define LNV_MEDIA_EVENT_ITEM_RELEASED        14u /* item_id does not use its source any more; another item may */
#define LNV_MEDIA_EVENT_ITEM_FAILED          15u /* the queued item will not be heard; error says why */
```

#### `LnvMediaPlayerEvent`

```c
typedef struct LnvMediaPlayerEvent {
    LnvMediaPlayerEventType  type;
    LnvMediaPlayerState      state;
    LnvResult                error;
    int64_t                  position_ns;
    uint32_t                 generation;
    LnvMediaHwFallbackReason fallback_reason;
    bool                     active; /* e.g. KEYFRAME_FALLBACK entered vs exited */
    char                     detail[128];
    uint64_t                 item_id; /* the item it is about; 0 for what lnv_media_player_open opened */
} LnvMediaPlayerEvent;
```

#### `LnvMediaPlayerFlags`

```c
typedef uint32_t LnvMediaPlayerFlags;
```

```c
#define LNV_MEDIA_PLAYER_MANUAL            (1u << 0) /* no background threads; caller pumps via step_manual */
#define LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO (1u << 1) /* force software video decode */
#define LNV_MEDIA_PLAYER_LOOP              (1u << 2) /* start again at the end (increments generation): without a
```

#### `LnvMediaPlayerDesc`

```c
typedef struct LnvMediaPlayerDesc {
    uint32_t            size;                    /* = sizeof(LnvMediaPlayerDesc) */
    LnvGpuDevice       *gpu;                     /* optional borrowed GPU device (NULL = headless/CPU-only) */
    LnvAudioOutput     *audio_output;            /* optional borrowed AudioOutput (NULL = video-only / muted) */
    LnvMediaPlayerFlags flags;
    uint32_t            packet_queue_max_bytes;  /* 0 = 64 MiB */
    int64_t             packet_queue_max_ns;     /* 0 = 2 s */
    uint32_t            video_frame_queue_count; /* 0 = 4; clamped [2, 16] */
    int64_t             scrub_throttle_ns;       /* 0 = 50 ms */
    uint32_t            memory_budget_bytes;     /* 0 = 128 MiB */
    LnvAudioBus         audio_bus;               /* bus of `audio_output` to play on, e.g. one with an equalizer;
                                                  * {0} = master bus */
} LnvMediaPlayerDesc;
```

#### `lnv_media_player_desc_default`

```c
LNV_INLINE LnvMediaPlayerDesc lnv_media_player_desc_default(void)
;
```

#### `LnvMediaPlayerItemDesc`

```c
typedef struct LnvMediaPlayerItemDesc {
    uint32_t          size;       /* = sizeof(LnvMediaPlayerItemDesc) */
    uint64_t          item_id;    /* the app's own number; comes back in events and positions */
    int64_t           start_ns;   /* the part of the source to play, e.g. one track of a CUE sheet */
    int64_t           end_ns;     /* exclusive; 0 = the end of the source */
    float             gain;       /* linear, e.g. ReplayGain; 1.0 = unchanged; [0, 16] */
    int64_t           overlap_ns; /* fade over from the item before for so long; 0 = no gap, no fade; [0, 30 s] */
    LnvAudioFadeCurve curve;
} LnvMediaPlayerItemDesc;
```

What to play of a source, and how (RFC-0036 §3.1). Times are rounded to the nearest frame: 1/75 s of a CUE sheet are 588
frames at 44100 Hz.

#### `lnv_media_player_item_desc_default`

```c
LNV_INLINE LnvMediaPlayerItemDesc lnv_media_player_item_desc_default(void)
;
```

#### `LnvMediaPresentedFrame`

```c
typedef struct LnvMediaPresentedFrame {
    bool           has_frame;      /* false before first frame or after clear/device_lost */
    bool           changed;        /* false when same video PTS is reused across display vblanks */
    bool           zero_copy;      /* true when frame arrived via ADR-0008 same-API zero-copy */
    uint64_t       frame_serial;   /* monotonically increments on each new presented frame */
    int64_t        pts_ns;
    int64_t        duration_ns;
    uint32_t       generation;     /* matches LnvMediaPosition::generation */
    uint32_t       display_width;  /* SAR-adjusted display size */
    uint32_t       display_height;
    LnvGpuYuvFrame yuv;            /* borrowed LnvGpuTexture handles valid until next acquire/lost/destroy */
} LnvMediaPresentedFrame;
```

#### `lnv_media_player_create`

```c
LNV_API LnvResult lnv_media_player_create(LnvContext *ctx, const LnvMediaPlayerDesc *desc,
                                          LnvMediaPlayer **out_player);
```

Create a synchronized A/V media player (RFC-0019 §5.2).

@thread owner-thread (same owner thread as `desc->gpu` and `desc->audio_output` if non-NULL)
@ownership Caller owns `*out_player`; borrows `ctx`, optional `gpu`, and optional `audio_output` and its `audio_bus`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED,
        LNV_ERR_DEVICE_LOST, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_player_destroy`

```c
LNV_API void lnv_media_player_destroy(LnvMediaPlayer *player);
```

Stop playback, join background threads, release GPU presentation textures, and destroy `player`.
Accepts NULL. Does not destroy borrowed `source`, `gpu`, or `audio_output`.

All functions of the player that wait for its thread need that the caller does not have the lock of the D3D11 device
(ID3D10Multithread::Enter): the thread may be waiting for it. These are lnv_media_player_destroy, _close, _open, _open_item,
_select_audio_track, _select_video_track, _set_audio_output, and _on_device_lost. Pictures can be acquired and released with
the lock.

@thread owner-thread
@ownership Releases `player` and detaches any open source.
@return void
@stability experimental

#### `lnv_media_player_open`

```c
LNV_API LnvResult lnv_media_player_open(LnvMediaPlayer *player, LnvMediaSource *source);
```

Attach and open `source` on `player`, initializing default video/audio tracks and pre-rolling
the first frame into `LNV_MEDIA_PLAYER_READY`. Fails with `LNV_ERR_BUSY` if `source` is already attached. The same as
lnv_media_player_open_item with the default description.

@thread owner-thread
@ownership Borrows `source` until `lnv_media_player_close` or `lnv_media_player_destroy`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY,
        LNV_ERR_UNSUPPORTED, LNV_ERR_INVALID_DATA, LNV_ERR_DEVICE_LOST, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_PRECONDITION
        (a `BITPERFECT` output does not take the format of the audio track), or LNV_ERR_STALE_HANDLE (the bus of the
        output is gone).
@stability experimental

#### `lnv_media_player_open_item`

```c
LNV_API LnvResult lnv_media_player_open_item(LnvMediaPlayer *player, LnvMediaSource *source,
                                             const LnvMediaPlayerItemDesc *desc);
```

Open a part of `source`, or all of it with a gain of its own (RFC-0036 §3.1). `overlap_ns` and `curve` are ignored.
All sources the player had before are free when it returns, also after an error of opening, which leaves it in
`LNV_MEDIA_PLAYER_IDLE`; there is no `LNV_MEDIA_EVENT_ITEM_RELEASED` for them. A call that is refused changes nothing,
and the file from before plays on: `LNV_ERR_INVALID_ARGUMENT`, `LNV_ERR_WRONG_THREAD`, `LNV_ERR_BUSY` (also for a source
that this player has open or queued: close or clear it first), a source without tracks, and what is named under
`LNV_ERR_UNSUPPORTED` below.

@thread owner-thread
@ownership Borrows `source` until lnv_media_player_close, lnv_media_player_destroy or the next open, or until its
           `LNV_MEDIA_EVENT_ITEM_RELEASED` has been polled, after an item from lnv_media_player_queue_next has begun.
           `desc` is copied; NULL = the default.
@return What lnv_media_player_open returns; also LNV_ERR_INVALID_ARGUMENT (a part that ends before it begins, or begins
        behind the end of the source; a gain outside [0, 16]) and LNV_ERR_UNSUPPORTED (a part of a source with
        pictures or of a player with subtitles, or a gain other than 1 on a `BITPERFECT` output).
@stability experimental

#### `lnv_media_player_queue_next`

```c
LNV_API LnvResult lnv_media_player_queue_next(LnvMediaPlayer *player, LnvMediaSource *source,
                                              const LnvMediaPlayerItemDesc *desc);
```

Play `source` when the current item is over, without a gap or a frame of silence, or fade over to it (RFC-0036 §3.2). It
is opened in the background; the call returns at once. One item can wait at a time. Sample rate and channels may differ.

- `LNV_MEDIA_EVENT_ITEM_STARTED` comes when the new item is heard, with an overlap at the start of that. If it cannot be
  opened, `LNV_MEDIA_EVENT_ITEM_FAILED` comes instead, and the current item plays on to its end.
- With `overlap_ns` the two are heard together for so long, whatever the rate, and the current one ends with the overlap.
  It is shorter if less than that is left of the current item, because the item was queued late, takes long to open, or
  the listener seeks there, or if the length of the file is not known before it has been decoded; and it is not longer
  than half of the new item. The player does not say how long it will be. `LNV_MEDIA_EVENT_ITEM_RELEASED` of the item
  before comes when it has faded out. A seek, another output, or a rate without sound ends the overlap at once: the new
  item goes on alone. Without sound there is no fade, and the new item begins where that would.
- With `LNV_MEDIA_PLAYER_LOOP` it begins after the round that is being heard. If the round after that is on its way
  already, it is thrown away, which makes a short gap. In a loop set with lnv_media_player_set_loop_range the item does
  not begin before that is lifted.
- If the current item is over before the next one could be opened, the player waits, in the same state, and then
  plays it from its start. lnv_media_player_clear_next ends the wait.
- `source` may be that of the current item: parts that follow each other are played on as one. Parts that do not are
  found only after the current one has been decoded, 0.2 to 0.4 s before its end; a slow source can leave a gap there.
  It has one place to read from and cannot fade over to itself (`LNV_ERR_UNSUPPORTED`): make another source of the file.
- A source that cannot seek cannot go back to its start. If its sound has to be thrown away again, because the listener
  seeks or takes another output in the last moments of the current item, it fails with `LNV_ERR_UNSUPPORTED`. Once it
  has been read, also by an item that was taken back, make a new source to play it again: the player does not notice, and
  only a piece of it would be heard.
- After an item shorter than about 0.4 s there may be no time to queue another one: its sound is on its way as a whole
  when it begins (`LNV_ERR_PRECONDITION`).

@thread owner-thread
@ownership After LNV_OK the player borrows `source` until `LNV_MEDIA_EVENT_ITEM_RELEASED` with its `item_id` has been
           polled, or until lnv_media_player_open, _open_item, _close or _destroy has returned. Each accepted item gets
           exactly one such event, unless one of these four comes first. If several items play the same source, it is
           free only after the event of the last of them. After an error `source` is not borrowed by this call.
           `desc` is copied; NULL = the default.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY (an item waits already, `source` is in use
        elsewhere, or 4 released items have not been polled yet), LNV_ERR_PRECONDITION (nothing is open, or the
        last sound of the current item is on its way already: wait for `LNV_MEDIA_EVENT_ENDED` and open the next one
        then), LNV_ERR_UNSUPPORTED (pictures, no sound track or sound that has been switched off, a part for a player with
        subtitles, a part of a source without seeking that does not follow the item of it that is playing, an overlap
        with the source of the current item, or on a `BITPERFECT` output another format, gain or overlap), or
        LNV_ERR_INVALID_DATA.
@stability experimental

#### `lnv_media_player_clear_next`

```c
LNV_API LnvResult lnv_media_player_clear_next(LnvMediaPlayer *player);
```

Take back the item from lnv_media_player_queue_next. Its source is free after `LNV_MEDIA_EVENT_ITEM_RELEASED`, which
waits for a read in progress. In the last moments of the current item, `LNV_MEDIA_PLAYER_LOOP` may then need a short gap
for its next round.

@thread owner-thread
@ownership Does not free the source at once; see lnv_media_player_queue_next.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION (nothing waits, or its sound is
        on its way already: it will be heard. That is from 0.2 to 0.4 s before the end of the current item on, or with an
        overlap or another format from 0.1 s before the new item begins).
@stability experimental

#### `lnv_media_player_set_loop_range`

```c
LNV_API LnvResult lnv_media_player_set_loop_range(LnvMediaPlayer *player, int64_t start_ns, int64_t end_ns);
```

Repeat a part of the current item (RFC-0036 §3.5): at `end_ns` it goes on at `start_ns`, without a gap when no video
track is selected. Each round increments `generation`. `(0, 0)` lifts the loop. It belongs to the item: another item
begins without one. While it is set, `LNV_MEDIA_PLAYER_LOOP` and a queued item have to wait; they count again when it is
lifted. If the position is at `end_ns` or later, the item plays on to its end and is not taken back. If sound from behind
`end_ns`, or of a round that is not wanted any more, is on its way already, it is thrown away: a short gap.
The decoder goes back 0.2 to 0.4 s before `end_ns` is heard: a source that takes longer for it leaves a gap, too.

@thread owner-thread
@ownership Updates player transport state.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (shorter than 50 ms, or not within the item), LNV_ERR_WRONG_THREAD,
        LNV_ERR_PRECONDITION (nothing is open, device lost or ERROR), or LNV_ERR_UNSUPPORTED (the source cannot seek).
@stability experimental

#### `lnv_media_player_close`

```c
LNV_API void lnv_media_player_close(LnvMediaPlayer *player);
```

Close the currently attached source and a queued one, stop worker threads, and return to `LNV_MEDIA_PLAYER_IDLE`.
Accepts NULL or already-idle player.

@thread owner-thread
@ownership Detaches all borrowed sources without destroying them. What has not been polled about items
           (`LNV_MEDIA_EVENT_ITEM_STARTED`, `_RELEASED`, `_FAILED`) is dropped. With a worker thread the reader of the
           current source has been cancelled (LnvMediaReader), whether it was being read or not, and so has that of a
           queued one that was still being opened: make a new source to play the file again.
@return void
@stability experimental

#### `lnv_media_player_set_audio_output`

```c
LNV_API LnvResult lnv_media_player_set_audio_output(LnvMediaPlayer *player, LnvAudioOutput *output, LnvAudioBus bus);
```

Send the sound to `output` from now on, on its bus `bus` (`{0}` = master bus; RFC-0036 §3.6). Allowed in every state,
also when the device of the old output is gone, and inside `on_event` of the old output. Playback goes on at the
position being heard, and the state stays the same. A source that cannot seek goes on where its decoder is instead,
up to 0.4 s later. `NULL` plays without sound, on the monotonic clock.

A queued item stays queued and still follows without a gap, unless it cannot seek and its sound was on its way already
(see lnv_media_player_queue_next) or it has to be opened again, because `output` is `BITPERFECT` and the old one was not.

After an error the player goes on using the old output. An open file has to fit the new output: on `BITPERFECT` its
sample format, rate and channels, the volume and the gain of the items have to be 1, and a queued item must not have an
overlap; one of another format fails (`LNV_MEDIA_EVENT_ITEM_FAILED`). To go on with a file in
another format, call lnv_media_player_close first: a player without a source accepts any output.

Changing to a `BITPERFECT` output, or to the first output of a file that was opened without one, opens the audio track
anew. That waits for a read in progress, as lnv_media_player_select_audio_track does, and is not possible for a source
that cannot seek (`LNV_ERR_UNSUPPORTED`). If there is not even memory to go on afterwards, the player enters
`LNV_MEDIA_PLAYER_ERROR` as well. All other changes return at once.

@thread owner-thread (the same as that of `output`)
@ownership Borrows `output` and `bus` until the next change or lnv_media_player_destroy. The old output is no longer
           used and may be closed as soon as the call has returned LNV_OK.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION (`BITPERFECT`: another format, a
        volume or gain that is not 1, a queued item with an overlap, or a stream is playing there already),
        LNV_ERR_STALE_HANDLE (`bus`),
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, or, if the audio track could not be
        opened anew, what a decoder returns, as LNV_ERR_IO and LNV_ERR_INVALID_DATA.
@stability experimental

#### `lnv_media_player_select_video_track`

```c
LNV_API LnvResult lnv_media_player_select_video_track(LnvMediaPlayer *player, uint32_t track_index);
```

Select the active video track index (`UINT32_MAX` disables video decoding).
Playback goes on at the current position. If opening the replacement decoder fails, `generation` is still
updated; playback continues if an audio track remains active, otherwise the player transitions to
`LNV_MEDIA_PLAYER_ERROR` and queues `LNV_MEDIA_EVENT_ERROR`.

An application that never calls lnv_media_player_acquire_frame should pass `UINT32_MAX` for files that have a
video track, so that no pictures are decoded for nothing. That also holds for items queued later. For sources that
cannot seek, and for how long the call takes, see lnv_media_player_select_audio_track.

With a queued item, or while a part of a source plays, no video track can be selected (`LNV_ERR_UNSUPPORTED`).

@thread owner-thread
@ownership Updates player track selection and increments `generation`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_NOT_FOUND, LNV_ERR_UNSUPPORTED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_player_select_audio_track`

```c
LNV_API LnvResult lnv_media_player_select_audio_track(LnvMediaPlayer *player, uint32_t track_index);
```

Select the active audio track index (`UINT32_MAX` disables audio playback).
Playback goes on at the current position. If opening the replacement decoder fails, `generation` is still
updated; playback continues if a video track remains active, otherwise the player transitions to
`LNV_MEDIA_PLAYER_ERROR` and queues `LNV_MEDIA_EVENT_ERROR`. A source that cannot seek plays the track it was
opened with: that can be disabled, but nothing else can be selected (`LNV_ERR_UNSUPPORTED`). With a queued item the sound
cannot be disabled either. The call waits for a read in progress, which may take long on a slow network.

@thread owner-thread
@ownership Updates player audio track selection and increments `generation`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_NOT_FOUND, LNV_ERR_UNSUPPORTED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_player_set_subtitle_track`

```c
LNV_API LnvResult lnv_media_player_set_subtitle_track(LnvMediaPlayer *player,
                                                      const LnvMediaSubtitleTrack *track);
```

Bind an immutable external `LnvMediaSubtitleTrack` (`NULL` clears subtitles). Not while a part of a source plays.

@thread owner-thread
@ownership Borrows `track` until cleared or destroyed.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED (a part of a source).
@stability experimental

#### `lnv_media_player_play`

```c
LNV_API LnvResult lnv_media_player_play(LnvMediaPlayer *player);
```

Start or resume playback (non-blocking; zero decoder IO on owner thread). While playing it changes nothing,
except that it brings back sound the output has paused because its device went away
(`LNV_AUDIO_ON_DISCONNECT_PAUSE`). After the end it starts again at 0.

@thread owner-thread
@ownership Mutates player transport state.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION (no source, device lost or
        ERROR), or LNV_ERR_UNSUPPORTED (after the end or after stop() on a source that cannot seek: open it
        again).
@stability experimental

#### `lnv_media_player_pause`

```c
LNV_API LnvResult lnv_media_player_pause(LnvMediaPlayer *player);
```

Pause playback at the current content timestamp (non-blocking).

@thread owner-thread
@ownership Mutates player transport state.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
@stability experimental

#### `lnv_media_player_stop`

```c
LNV_API LnvResult lnv_media_player_stop(LnvMediaPlayer *player);
```

Stop playback and asynchronously reset position to 0 (`LNV_MEDIA_PLAYER_READY`). Also leaves the ERROR state.
A source that cannot seek stops too, but must be opened again before it can play.

@thread owner-thread
@ownership Mutates player transport state.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION.
@stability experimental

#### `lnv_media_player_seek`

```c
LNV_API LnvResult lnv_media_player_seek(LnvMediaPlayer *player, int64_t target_ns, LnvMediaSeekMode mode);
```

Post an asynchronous seek to `target_ns` (`EXACT`, `FAST`, or coalesced/throttled `SCRUB`).
Zero decoder IO on the owner thread. The target is limited to `[0, duration]` of the item being heard; the position
reports it at once. A queued item still follows (see lnv_media_player_queue_next).
A playing player goes on playing, and ends if the target is the end. From `LNV_MEDIA_PLAYER_ENDED` the player
becomes `LNV_MEDIA_PLAYER_PAUSED` at the target.

@thread owner-thread
@ownership Enqueues async seek request; increments `generation` upon completion.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION (no source, device lost or
        ERROR), or LNV_ERR_UNSUPPORTED (the source cannot seek).
@stability experimental

#### `lnv_media_player_set_rate`

```c
LNV_API LnvResult lnv_media_player_set_rate(LnvMediaPlayer *player, float rate);
```

Set playback speed in `[0.25f, 4.0f]`. Rates outside `[0.5f, 2.0f]`, and on a `BITPERFECT` or `LOW_LATENCY` output
every rate but 1, automatically mute audio (`LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE`) and use the monotonic clock. Back
in range the sound returns at the current position.

@thread owner-thread
@ownership Updates playback rate and audio stretch/mute state.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_player_set_volume`

```c
LNV_API LnvResult lnv_media_player_set_volume(LnvMediaPlayer *player, float gain);
```

Set linear audio gain (`>= 0.0f`). A `BITPERFECT` output takes nothing but 1; use the volume of the device there
(lnv_audio_output_set_hardware_volume).

@thread owner-thread
@ownership Updates player audio gain.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_PRECONDITION (`BITPERFECT` output).
@stability experimental

#### `lnv_media_player_set_muted`

```c
LNV_API LnvResult lnv_media_player_set_muted(LnvMediaPlayer *player, bool muted);
```

Set user mute state on the player's audio stream.

@thread owner-thread
@ownership Updates player mute state.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_player_position`

```c
LNV_API LnvResult lnv_media_player_position(const LnvMediaPlayer *player, LnvMediaPosition *out_pos);
```

Snapshot the current master clock position, generation, A/V sync error, and state.
Zero heap allocation; non-blocking. Notices the end of the media, as poll_event and acquire_frame do; one of the
three has to be called regularly.

@thread owner-thread
@ownership Writes into caller-owned `*out_pos`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_player_poll_event`

```c
LNV_API bool lnv_media_player_poll_event(LnvMediaPlayer *player, LnvMediaPlayerEvent *out_event);
```

Pop the oldest pending player event into `*out_event`. Returns `false` if the queue is empty.
Zero heap allocation; non-blocking. `LNV_MEDIA_EVENT_ENDED` comes once per play-through, when the last sample has
left the speaker and the last frame has had its time. If more than 64 events wait, the oldest are dropped, but never
`LNV_MEDIA_EVENT_ITEM_RELEASED`.

@thread owner-thread
@ownership Writes into caller-owned `*out_event`.
@return `true` if an event was popped, `false` otherwise.
@stability experimental

#### `lnv_media_player_acquire_frame`

```c
LNV_API LnvResult lnv_media_player_acquire_frame(LnvMediaPlayer *player, int64_t t_present_ns,
                                                 LnvMediaPresentedFrame *out_frame);
```

Select and prepare the video frame for display presentation time `t_present_ns`
(H-clock ns; `0` = `lnv_time_now_ns()`). Manages the GPU presentation ring (`last_used_frame <=
completed_frame`) strictly on the GPU owner thread. Repeated calls between frame timestamps
return `changed = false` with zero upload/copy and zero heap allocation.
Not while a phone has the program in the background: it can give work to the GPU, and iOS ends programs that do that there. Sound
goes on without it; back in the foreground the picture is there again at once, wherever the sound has got to.

@thread owner-thread
@ownership `out_frame->yuv.planes` are borrowed until next acquire_frame, on_device_lost, close, or destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_DEVICE_LOST, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_player_active_subtitles`

```c
LNV_API LnvResult lnv_media_player_active_subtitles(const LnvMediaPlayer *player, int64_t t_present_ns,
                                                    LnvMediaSubtitleCue *out_cues, uint32_t max_cues,
                                                    uint32_t *out_count);
```

Query active subtitle cues at `t_present_ns` evaluated against the master content clock.
Zero heap allocation.

@thread owner-thread
@ownership Borrowed pointers inside `out_cues[i]` stay valid while the subtitle track is alive.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_player_on_device_lost`

```c
LNV_API LnvResult lnv_media_player_on_device_lost(LnvMediaPlayer *player);
```

Notify `player` of GPU device loss BEFORE calling `lnv_gpu_device_recover`.
Synchronously pauses decoding, saves resume position, destroys all GPU textures/decoder contexts,
and enters `LNV_MEDIA_PLAYER_DEVICE_LOST`.

@thread owner-thread
@ownership Releases all GPU-owned resources held by `player`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_player_on_device_restored`

```c
LNV_API LnvResult lnv_media_player_on_device_restored(LnvMediaPlayer *player);
```

Notify `player` after the GPU device has recovered. Recreates GPU-bound video decoder and
presentation ring, performs an exact seek to the saved resume position, increments `generation`,
and resumes playback if previously playing.

@thread owner-thread
@ownership Rebuilds GPU resources bound to the recovered `gpu`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_DEVICE_LOST, LNV_ERR_UNSUPPORTED, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_media_player_trim_memory`

```c
LNV_API LnvResult lnv_media_player_trim_memory(LnvMediaPlayer *player);
```

Release idle presentation-ring GPU slots and excess queued video frames under memory pressure.

@thread owner-thread
@ownership Frees unused buffers while preserving the currently displayed frame.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_player_step_manual`

```c
LNV_API LnvResult lnv_media_player_step_manual(LnvMediaPlayer *player, uint32_t max_video_frames,
                                               uint32_t max_audio_frames);
```

Deterministically pump up to `max_video_frames` and `max_audio_frames` in `LNV_MEDIA_PLAYER_MANUAL`
mode (returns `LNV_ERR_PRECONDITION` when not created with `LNV_MEDIA_PLAYER_MANUAL`).

@thread owner-thread
@ownership Advances manual decode/seek queues without spawning background threads.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_IO, LNV_ERR_INVALID_DATA, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

## `lunivect/media_ui.h`

Lunivect - Optional header-only inline bridge between Lunivect::Media and Lunivect::UI VideoView
(T4-MED-03, RFC-0019 §6.3 OQ-3).
SPDX-License-Identifier: MIT

Pure LNV_INLINE helper: adds zero library targets and zero module dependency edges in modules.json.
Include only in translation units that link both Lunivect::Media and Lunivect::UI.
@stability experimental

```c
#define LNV_MEDIA_UI_MAX_SUBTITLE_CUES_ 8u
#define LNV_MEDIA_UI_MAX_SUBTITLE_SPANS_ 64u
```

#### `lnv_media_player_sync_video_view`

```c
LNV_INLINE LnvResult lnv_media_player_sync_video_view(LnvMediaPlayer *player, LnvUi *ui, LnvNode video_view,
                                                      int64_t t_present_ns)
;
```

Synchronize the current presented video frame and active subtitles from `player` into `video_view`
at `t_present_ns` (RFC-0019 §6.3).
Zero heap allocations in steady state: stack-allocates up to 8 active cues, only updates the
VideoView frame when `presented.changed` or video became unavailable, and relies on VideoView's
byte-identical subtitle cache short-circuit to avoid re-shaping unchanged cues.

@thread ui-thread (must match both `player` and `ui` owner thread)
@ownership Borrows `player` and `ui`; frame textures remain borrowed from `player` until next sync.
@return LNV_OK or the first error from acquire_frame / active_subtitles / video_view_set_*.
@stability experimental
