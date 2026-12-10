# Module `media`

Generated from the headers below; do not edit.

## `lunivect/media.h`

Lunivect Media - audio decoding (Layer 1 dr_libs, Layer 2 xiph, Layer 3 platform frameworks),
self-written read-only metadata parsing, and LnvAudioStream feeder bridge.

SPDX-License-Identifier: MIT
Spec: docs/rfc/0013-media-audio-api.md (Accepted), docs/adr/0015-media-audio-layers-and-metadata.md (Accepted)
Stability: experimental (Phase 3 audio-only subset; forward-compatible with Phase 4-5 video/subtitles)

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

#### `LnvMediaBackendLayer`

```c
typedef uint32_t LnvMediaBackendLayer;
```

```c
#define LNV_MEDIA_LAYER_NONE            0u
#define LNV_MEDIA_LAYER_BUILTIN_DR_LIBS 1u /* Layer 1: dr_wav / dr_flac / dr_mp3 */
#define LNV_MEDIA_LAYER_XIPH            2u /* Layer 2: libogg + libopus / libvorbis */
#define LNV_MEDIA_LAYER_PLATFORM        3u /* Layer 3: Win MF / macOS AudioToolbox / Android MediaCodec */
#define LNV_MEDIA_LAYER_EXTERNAL_FFMPEG 4u /* Layer 4: reserved for Phase 4-5 dynamic FFmpeg */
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
on whichever thread currently uses the LnvMediaSource (the feeder thread once attached).
`cancel` (optional) must be thread-safe and idempotent; invoked from [owner-thread] during
`lnv_media_audio_feeder_destroy` to unblock a slow `read`.

#### `LnvMediaSourceDesc`

```c
typedef struct LnvMediaSourceDesc {
    uint32_t       size;
    LnvMediaLimits limits;      /* zero-initialized = hard-cap defaults */
    bool           copy_memory; /* open_memory only: true = copy bytes into source */
} LnvMediaSourceDesc;
```

Options for opening an LnvMediaSource.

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

#### `lnv_media_source_read_metadata`

```c
LNV_API LnvResult lnv_media_source_read_metadata(LnvMediaSource *source, const LnvMediaMetaReadDesc *desc,
                                                 LnvMediaMetadata **out_meta);
```

Parse read-only tags and cover art from `source` into an immutable, decoupled LnvMediaMetadata.
Individual oversized items are skipped with `truncated = true` and `LNV_OK` returned.

@thread any-thread (not concurrent on same source; fails with BUSY if attached to feeder)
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
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, or LNV_ERR_INVALID_DATA.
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

#### `LnvMediaAudioFeederStats`

```c
typedef struct LnvMediaAudioFeederStats {
    uint64_t  total_frames_pushed; /* cumulative frames pushed across gapless tracks */
    uint64_t  current_track_frame; /* active track decoded frame cursor */
    uint32_t  queued_next_count;   /* 0 or 1 */
    uint32_t  finished_count;      /* handed-off decoders waiting for take_finished */
    bool      seek_pending;        /* true while async seek is pending on feeder thread */
    bool      reached_eof;         /* true after active (and queued next) drained and mark_eos sent */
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

@thread owner-thread
@ownership Posts async seek request and updates stream seek anchor.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED.
@stability experimental

#### `lnv_media_audio_feeder_queue_next`

```c
LNV_API LnvResult lnv_media_audio_feeder_queue_next(LnvMediaAudioFeeder *feeder, LnvMediaAudioDecoder *next_decoder);
```

Queue a same-spec next decoder for sample-accurate gapless handoff without calling `mark_eos`.
Exact handoff boundary is recorded at switch time and returned via `take_finished`.

@thread owner-thread
@ownership Feeder borrows `next_decoder` until `take_finished` or `feeder_destroy`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_BUSY.
@stability experimental

#### `lnv_media_audio_feeder_take_finished`

```c
LNV_API LnvResult lnv_media_audio_feeder_take_finished(LnvMediaAudioFeeder *feeder,
                                                       LnvMediaAudioDecoder **out_decoder,
                                                       uint64_t *out_boundary_frame,
                                                       int64_t *out_boundary_ns);
```

Retrieve the oldest finished (handed-off) decoder and its exact stream content handoff boundary.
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

@thread owner-thread
@ownership Pushes up to `max_frames` decoded frames into the attached LnvAudioStream.
@return LNV_OK, LNV_ERR_PRECONDITION, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD,
        LNV_ERR_IO, or LNV_ERR_INVALID_DATA.
@stability experimental

#### `lnv_media_audio_feeder_stats`

```c
LNV_API LnvResult lnv_media_audio_feeder_stats(const LnvMediaAudioFeeder *feeder, LnvMediaAudioFeederStats *out_stats);
```

Read a non-blocking atomic statistics snapshot of `feeder`.

@thread owner-thread
@ownership Writes stats into caller-owned `*out_stats`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@stability experimental
