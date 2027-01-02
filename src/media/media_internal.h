/*
 * Lunivect Media - internal structures, reader abstraction & Layer 1-3 SPI (T3-MED-01, RFC-0013).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_MEDIA_INTERNAL_H
#define LUNIVECT_MEDIA_INTERNAL_H

#include "lunivect/media.h"
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== Limits & Integer Helpers =============================================================== */

LNV_INLINE uint32_t lnv_media_clamp_limit_(uint32_t requested, uint32_t hard_cap)
{
    if (requested == 0u || requested > hard_cap) return hard_cap;
    return requested;
}

LNV_INLINE LnvMediaLimits lnv_media_resolve_limits_(const LnvMediaLimits *in)
{
    LnvMediaLimits out;
    LnvMediaLimits src_copy;
    memset(&out, 0, sizeof(out));
    out.size = (uint32_t)sizeof(out);
    if (in == NULL || in->size < (uint32_t)sizeof(uint32_t)) {
        out.max_tag_value_bytes    = LNV_MEDIA_MAX_TAG_VALUE_BYTES;
        out.max_text_total_bytes   = LNV_MEDIA_MAX_TEXT_TOTAL_BYTES;
        out.max_tag_entries        = LNV_MEDIA_MAX_TAG_ENTRIES;
        out.max_cover_bytes        = LNV_MEDIA_MAX_COVER_BYTES;
        out.max_covers_total_bytes = LNV_MEDIA_MAX_COVERS_TOTAL_BYTES;
        out.max_covers             = LNV_MEDIA_MAX_COVERS;
        out.max_nonseek_meta_bytes = LNV_MEDIA_MAX_NONSEEK_META_BYTES;
        return out;
    }
    memset(&src_copy, 0, sizeof(src_copy));
    memcpy(&src_copy, in, in->size < sizeof(src_copy) ? in->size : sizeof(src_copy));
    out.max_tag_value_bytes    = lnv_media_clamp_limit_(src_copy.max_tag_value_bytes,    LNV_MEDIA_MAX_TAG_VALUE_BYTES);
    out.max_text_total_bytes   = lnv_media_clamp_limit_(src_copy.max_text_total_bytes,   LNV_MEDIA_MAX_TEXT_TOTAL_BYTES);
    out.max_tag_entries        = lnv_media_clamp_limit_(src_copy.max_tag_entries,        LNV_MEDIA_MAX_TAG_ENTRIES);
    out.max_cover_bytes        = lnv_media_clamp_limit_(src_copy.max_cover_bytes,        LNV_MEDIA_MAX_COVER_BYTES);
    out.max_covers_total_bytes = lnv_media_clamp_limit_(src_copy.max_covers_total_bytes, LNV_MEDIA_MAX_COVERS_TOTAL_BYTES);
    out.max_covers             = lnv_media_clamp_limit_(src_copy.max_covers,             LNV_MEDIA_MAX_COVERS);
    out.max_nonseek_meta_bytes = lnv_media_clamp_limit_(src_copy.max_nonseek_meta_bytes, LNV_MEDIA_MAX_NONSEEK_META_BYTES);
    return out;
}

/* The times in a damaged file go no further than this (73 years), so that they can be added and subtracted. */
#define LNV_MEDIA_TIME_LIMIT_NS (INT64_MAX / 4)

/* A time that the system gives in units of `unit` ns. Below 0 there is none (often: not known), which gives 0. */
LNV_INLINE int64_t lnv_media_time_ns_(int64_t t, int64_t unit)
{
    if (t <= 0) return 0;
    return t < LNV_MEDIA_TIME_LIMIT_NS / unit ? t * unit : LNV_MEDIA_TIME_LIMIT_NS;
}

/* Exact floor(a * b / d) without 64-bit overflow; returns false if d == 0 or quotient > UINT64_MAX (KI-136). */
LNV_INLINE bool lnv_media_mul_div_u64_(uint64_t a, uint64_t b, uint64_t d, uint64_t *out)
{
    uint64_t q, r, hi, rem_q;
    if (d == 0u || out == NULL) return false;
    q = a / d;
    r = a % d;
    if (b > 0u && q > UINT64_MAX / b) return false;
    hi = q * b;
    if (b == 0u || r == 0u) {
        *out = hi;
        return true;
    }
    if (r <= UINT64_MAX / b) {
        rem_q = (r * b) / d;
    } else {
        uint64_t cur_q = 0u, cur_rem = 0u;
        int bit;
        for (bit = 63; bit >= 0; --bit) {
            cur_q <<= 1;
            if (cur_rem >= d - cur_rem) {
                cur_rem -= (d - cur_rem);
                cur_q += 1u;
            } else {
                cur_rem <<= 1;
            }
            if (((b >> bit) & 1u) != 0u) {
                if (cur_rem >= d - r) {
                    cur_rem -= (d - r);
                    cur_q += 1u;
                } else {
                    cur_rem += r;
                }
            }
        }
        rem_q = cur_q;
    }
    if (hi > UINT64_MAX - rem_q) return false;
    *out = hi + rem_q;
    return true;
}

LNV_INLINE uint16_t lnv_media_rd_u16be_(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

LNV_INLINE uint32_t lnv_media_rd_u32be_(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

LNV_INLINE uint64_t lnv_media_rd_u64be_(const uint8_t *p)
{
    return ((uint64_t)lnv_media_rd_u32be_(p) << 32) | (uint64_t)lnv_media_rd_u32be_(p + 4);
}

LNV_INLINE uint16_t lnv_media_rd_u16le_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

LNV_INLINE uint32_t lnv_media_rd_u32le_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

LNV_INLINE uint64_t lnv_media_rd_u64le_(const uint8_t *p)
{
    return (uint64_t)lnv_media_rd_u32le_(p) | ((uint64_t)lnv_media_rd_u32le_(p + 4) << 32);
}

#define LNV_MEDIA_FLUSH_POLL_MS 2u
#define LNV_MEDIA_FLUSH_MAX_NS  100000000LL /* an output that does not run never discards anything */

/* After a seek the ring stays full of old sound until the audio thread discards it, a device period later. What fits
 * in before that is a few ms: heard alone, with a gap behind it. True: look again in LNV_MEDIA_FLUSH_POLL_MS.
 * `since_ns` is 0 at the seek. */
LNV_INLINE bool lnv_media_wait_for_flush_(int64_t *since_ns, uint32_t writable, uint32_t capacity)
{
    int64_t now_ns;
    if (writable >= capacity / 2u) return false;
    now_ns = lnv_time_now_ns();
    if (*since_ns == 0) *since_ns = now_ns;
    return now_ns - *since_ns < LNV_MEDIA_FLUSH_MAX_NS;
}

LNV_INLINE int64_t lnv_media_frames_to_ns_(uint64_t frames, uint32_t sample_rate)
{
    uint64_t ns = 0u;
    if (frames == 0u || sample_rate == 0u) return 0;
    if (!lnv_media_mul_div_u64_(frames, 1000000000ULL, (uint64_t)sample_rate, &ns) || ns > (uint64_t)INT64_MAX) {
        return INT64_MAX;
    }
    return (int64_t)ns;
}

LNV_INLINE uint32_t lnv_media_bytes_per_sample_(LnvAudioFormat fmt)
{
    switch (fmt) {
        case LNV_AUDIO_FMT_S16:        return 2u;
        case LNV_AUDIO_FMT_S24_PACKED: return 3u;
        case LNV_AUDIO_FMT_S32:        return 4u;
        case LNV_AUDIO_FMT_F32:        return 4u;
        default:                       return 0u;
    }
}

LNV_INLINE uint32_t lnv_media_bits_per_sample_(LnvAudioFormat fmt)
{
    return lnv_media_bytes_per_sample_(fmt) * 8u;
}

/* ==== Internal Reader Wrapper ================================================================ */

typedef enum LnvMediaReaderKind_ {
    LNV_MR_NONE = 0,
    LNV_MR_NATIVE_FILE,
    LNV_MR_VFS,
    LNV_MR_MEMORY,
    LNV_MR_CUSTOM
} LnvMediaReaderKind_;

typedef struct LnvMediaReader_ {
    const LnvAllocator *alloc;
    LnvMediaReaderKind_ kind;
    bool                is_seekable;
    int64_t             total_size; /* >= 0 if known, -1 if unknown */

    /* Native file handle (Windows HANDLE cast to void *, POSIX fd). */
    void               *win_handle;
    int                 posix_fd;

    /* Non-native LnvFileSystem stream. */
    LnvFileSystem      *vfs;
    LnvFile            *vfs_file;
    int64_t             vfs_pos;

    /* Memory view (optionally owned copy). */
    const uint8_t      *mem_data;
    uint8_t            *mem_owned;
    size_t              mem_size;
    size_t              mem_pos;

    /* Custom reader. */
    LnvMediaReader      custom;

    /* Buffered initial peek window for unseekable streams so sniffing + metadata + decode share byte 0. */
    uint8_t            *prefix_buf;
    size_t              prefix_cap; /* allocated bytes of prefix_buf (free with this size) */
    size_t              prefix_len;
    size_t              prefix_pos;
    bool                use_prefix;

    /* Picture and sound of one file are read by different threads, also by some that belong to the system's decoders. */
    LnvMutex            at_mutex;
    bool                has_at_mutex;

    /* For lnv_mp4_stream_read_: where the types of the `trak` boxes of an MP4 file are, and those of the `edts` boxes in
     * them (0: none), and the length in `mvhd`. */
    uint32_t            mp4_trak_count;
    int64_t             mp4_trak_at[LNV_MEDIA_MAX_TRACKS];
    int64_t             mp4_edts_at[LNV_MEDIA_MAX_TRACKS];
    int64_t             mp4_length_at;    /* 0: leave it as it is */
    uint32_t            mp4_length_bytes; /* 4 or 8 */
    uint64_t            mp4_length;       /* what it should be: that of the longest track without its edit list */
} LnvMediaReader_;

int64_t lnv_mr_read_(LnvMediaReader_ *r, void *out_buf, size_t bytes);
bool    lnv_mr_read_exact_(LnvMediaReader_ *r, void *out_buf, size_t bytes);
/* Read from a position, for decoders: any number of threads may do so at a time. The two above share one position and
 * are for one thread, when a source is opened. A stream that cannot seek ignores `offset` and goes on where it is.
 * Less than `bytes` only at the end, because the decoders of the systems take it for that. An error gives -1, also after
 * a part of the bytes; only a stream that cannot seek returns that part first. */
int64_t lnv_mr_read_at_(LnvMediaReader_ *r, int64_t offset, void *out_buf, size_t bytes);
bool    lnv_mr_read_exact_at_(LnvMediaReader_ *r, int64_t offset, void *out_buf, size_t bytes);
#if defined(_WIN32)
/* The position of a Media Foundation byte stream after a seek, or -1. */
int64_t lnv_mf_stream_seek_(LnvMediaReader_ *r, uint64_t pos, int64_t offset, bool relative);
#endif
#if defined(_WIN32) || defined(__APPLE__)
/* What the decoders of the system read. Of an MP4 file they get to see only the track whose `trak` is at `trak_at`,
 * without its edit list, and the length of the file without edits. The versions of Windows disagree about edit lists and
 * about the order of the tracks, and none of them jumps behind the length; AudioToolbox has rules of its own (KI-372). */
int64_t lnv_mp4_stream_read_(LnvMediaReader_ *r, uint64_t pos, void *out_buf, size_t bytes, int64_t trak_at);
#endif
int64_t lnv_mr_seek_(LnvMediaReader_ *r, int64_t offset, LnvMediaSeekOrigin origin);
int64_t lnv_mr_tell_(LnvMediaReader_ *r);
int64_t lnv_mr_size_(LnvMediaReader_ *r);
bool    lnv_mr_get_fd_(LnvMediaReader_ *r, LnvMediaReaderFd *out_fd);
void    lnv_mr_cancel_(LnvMediaReader_ *r);
void    lnv_mr_close_(LnvMediaReader_ *r);

/* ==== Internal Source & Decoder Structs ====================================================== */

/* What an MP4 edit list says: nothing for `empty`, then the track from `start` on, for `length`. */
typedef struct LnvMediaMp4Edit_ {
    bool     valid;
    uint64_t empty;  /* in units of the movie */
    uint64_t length; /* the same; 0: to the end */
    int64_t  start;  /* in units of the track */
} LnvMediaMp4Edit_;

typedef struct LnvMediaMp4Info_ {
    bool     valid;
    uint32_t audio_codec;       /* LNV_MEDIA_CODEC_AAC or LNV_MEDIA_CODEC_ALAC */
    uint32_t sample_rate;       /* what is heard, as far as the file says: HE-AAC need not */
    uint32_t channels;
    uint32_t bits_per_sample;
    uint32_t sbr_core_rate;     /* HE-AAC, and the file says so: the rate of the part without SBR; else 0 */
    uint32_t timescale;
    uint64_t duration_ticks;
    uint32_t bitrate_bps;
    bool     has_gapless;
    uint32_t encoder_delay;
    uint32_t encoder_padding;
    uint64_t original_samples;  /* what is played of the track; 0: to the end */
    LnvMediaMp4Edit_ edit;
    uint64_t lead_frames;       /* silence before it */
    uint64_t total_frames;      /* both together; 0: unknown */
    int64_t  trak_at;           /* where the type of its box is */
} LnvMediaMp4Info_;

typedef struct LnvMediaOpusHead_ {
    bool     valid;
    uint8_t  channels;
    uint16_t pre_skip;
    uint32_t input_sample_rate;
    int16_t  output_gain_q8;
    uint8_t  mapping_family;
    uint8_t  stream_count;
    uint8_t  coupled_count;
    uint8_t  channel_mapping[8];
    uint32_t serial;
} LnvMediaOpusHead_;

struct LnvMediaSource {
    LnvContext             *ctx;
    const LnvAllocator     *alloc;
    LnvMediaLimits          limits;
    LnvMediaReader_         reader;

    uint32_t                track_count;
    LnvMediaAudioTrackInfo  track;

    /* Byte offset of the actual audio stream (after any leading ID3v2 tag). */
    uint64_t                audio_start_offset;
    bool                    id3v2_oversized_skipped;
    bool                    has_leading_id3v2;
    uint64_t                id3v2_total_bytes; /* > 0 without has_leading_id3v2: dropped, see lnv_media_fill_prefix_ */

    /* Container-specific cached probe data. */
    LnvMediaOpusHead_       opus_head;
    LnvMediaMp4Info_        mp4_info;
    bool                    is_adts_aac;

    /* Video & subtitle track enumeration (RFC-0019 §3.3, capped at LNV_MEDIA_MAX_TRACKS = 64). */
    char                    container_name[16];
    bool                    tracks_truncated;
    uint32_t                video_track_count;
    LnvMediaVideoTrackInfo *video_tracks;
    uint32_t                subtitle_track_count;
    LnvMediaSubtitleTrackRef *subtitle_tracks;
    struct LnvMediaVideoSampleTable_ *video_tables; /* parallel array [video_track_count] */

    /* Exclusive attachment state. */
    LnvAtomicU32            attached_to_feeder;
    LnvAtomicU32            attached_to_player;
    LnvMediaAudioDecoder   *active_decoder;
    LnvMediaVideoDecoder   *active_video_decoder;
};

/* The length of the track without the silence before it, in frames at the rate in the file; 0: unknown. */
LNV_INLINE uint64_t lnv_media_sound_frames_(const LnvMediaSource *src)
{
    const uint64_t total = src->track.total_frames, lead = src->mp4_info.lead_frames;
    return total > lead ? total - lead : 0u;
}

/* ==== Video Demux Sample Table, Frame & Decoder Internal Types (RFC-0019) ==================== */

typedef struct LnvMediaVideoSample_ {
    uint64_t offset;
    uint32_t size;
    int64_t  pts_ns;
    int64_t  dts_ns;
    int64_t  duration_ns;
    bool     is_keyframe;
} LnvMediaVideoSample_;

/* What goes beyond LnvYuvColorSpace; 0 where nothing is known. */
typedef struct LnvMediaVideoLight_ {
    LnvColorPrimaries primaries;
    LnvHdrMetadata    hdr;
} LnvMediaVideoLight_;

LnvColorPrimaries lnv_media_primaries_from_cicp_(uint32_t cicp);   /* ITU-T H.273, table 2 */
/* That of a film which does not say. */
LnvColorMatrix lnv_media_guess_matrix_(LnvColorTransfer transfer, LnvColorPrimaries primaries, uint32_t width, uint32_t height);

typedef struct LnvMediaVideoSampleTable_ {
    LnvMediaVideoSample_ *samples;        /* in the order of decoding */
    uint32_t             *by_time;        /* their numbers in the order of time */
    uint32_t              count;
    uint32_t              cap;            /* of `samples` */
    bool                  is_ivf;
    uint8_t              *extradata;      /* MP4 avcC/hvcC codec config bytes (owned by source->alloc) */
    uint32_t              extradata_size;
    uint32_t              kept_pictures;  /* H.264: so many are kept to decode others and to put them in order. 0: not known */
    /* The times of the samples are those of the file: an MP4 edit list has been applied. Pictures before `start_ns`
     * and from `end_ns` on may be needed to decode others; the common part of the decoder leaves them out. All times
     * are far enough from the limits of the type to be added and subtracted. */
    int64_t               shift_ns;       /* what the edit list has added to them */
    int64_t               start_ns;       /* never below 0; the end of the empty edit */
    int64_t               end_ns;         /* 0: no such limit */
    int64_t               first_pts_ns;   /* of the first picture that is shown; below `start_ns` if it has begun by then */
    int64_t               last_pts_ns;    /* of the last one */
    int64_t               shown_end_ns;   /* when the last one is over */
    uint32_t              first_key;      /* the sample at which to begin decoding for the first picture */
    bool                  has_colors;     /* the file says how the colours are to be understood (colr) */
    LnvMediaVideoLight_   light;          /* what the file says about them (colr, mdcv, clli) */
    int64_t               trak_at;        /* where the type of the track's box is in the file */
} LnvMediaVideoSampleTable_;

/* How many pictures a decoder keeps for a film, as its H.264 configuration (avcC) says: at least 1. 0: that is broken. */
uint32_t lnv_media_h264_kept_pictures_(const uint8_t *avcc, size_t size);

#define LNV_VID_EDIT_ROUNDING_NS 1000000LL /* edits are often in ms, pictures are not */

/* A picture that begins before the start and is on show then. */
LNV_INLINE bool lnv_vid_shown_at_start_(int64_t pts_ns, int64_t duration_ns, int64_t start_ns)
{
    return pts_ns < start_ns && (duration_ns > start_ns - pts_ns || start_ns - pts_ns < LNV_VID_EDIT_ROUNDING_NS);
}

/* The first picture that has been cut off at the end can seem to begin just before it. */
LNV_INLINE bool lnv_vid_behind_end_(int64_t pts_ns, int64_t end_ns)
{
    return end_ns > 0 && pts_ns > end_ns - LNV_VID_EDIT_ROUNDING_NS;
}

typedef void (*LnvMediaVideoFrameReleaseFn_)(LnvMediaVideoFrame *frame);

struct LnvMediaVideoFrame {
    LnvAtomicU32                 refcount;
    const LnvAllocator          *alloc;
    LnvMediaVideoFrameInfo       info;
    LnvMediaVideoLight_          light;           /* what the decoder says; the rest is filled in from the sample table */
    LnvMediaVideoCpuPlanes       cpu;
    uint8_t                     *cpu_storage;
    size_t                       cpu_storage_bytes;
    void                        *gpu_native;      /* e.g. WinMfGpuSurface_* for D3D11 zero-copy */
    LnvMediaVideoFrameReleaseFn_ release_fn;      /* optional custom cleanup for gpu_native */
};

typedef struct LnvMediaVideoDecoderVtbl_ {
    LnvResult (*read_frame)(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame);
    LnvResult (*seek)(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode, int64_t *out_actual_ns);
    void      (*destroy)(LnvMediaVideoDecoder *dec);
} LnvMediaVideoDecoderVtbl_;

struct LnvMediaVideoDecoder {
    LnvContext                       *ctx;
    const LnvAllocator               *alloc;
    LnvMediaSource                   *source;
    LnvGpuDevice                     *gpu;
    uint32_t                          track_index;
    LnvMediaVideoTrackInfo            track;
    LnvMediaVideoDecodeInfo           decode_info;
    const LnvMediaVideoDecoderVtbl_  *vtbl;
    void                             *impl;
    bool                              uses_table;  /* times and places come from the sample table, not from the system */
    bool                              started;
    uint32_t                          frames_held; /* so many frames the one who reads may keep at the same time; 0: not known */
    /* Asked between pictures that are decoded only for the sake of others, and while a decoder waits for the system. True:
     * give up, with LNV_ERR_CANCELLED; the decoder can go on reading or jump. NULL: never. */
    bool                            (*give_up)(void *user);
    void                             *give_up_user;
};

LNV_INLINE bool lnv_vid_gives_up_(const LnvMediaVideoDecoder *dec)
{
    return dec->give_up != NULL && dec->give_up(dec->give_up_user);
}

typedef struct LnvMediaAudioDecoderVtbl_ {
    LnvResult (*read_frames)(LnvMediaAudioDecoder *dec, void *out_pcm, uint32_t max_frames, uint32_t *out_read);
    LnvResult (*seek)(LnvMediaAudioDecoder *dec, uint64_t target_frame, LnvMediaSeekMode mode, uint64_t *out_actual);
    void      (*destroy)(LnvMediaAudioDecoder *dec);
} LnvMediaAudioDecoderVtbl_;

struct LnvMediaAudioDecoder {
    LnvContext                       *ctx;
    const LnvAllocator               *alloc;
    LnvMediaSource                   *source;
    LnvAudioSpec                      native_spec;
    LnvAudioSpec                      output_spec;
    LnvAtomicU32                      attached_to_feeder;
    const LnvMediaAudioDecoderVtbl_  *vtbl; /* of the sound without the silence before it: see lnv_media_audio_read_ */
    void                             *impl;
    uint64_t                          lead_frames; /* silence before the sound, at the rate of the output */
    uint64_t                          lead_left;   /* of it, from where the decoder is */
};

/* A number of frames of the track in frames that the decoder gives. It gives twice as many if HE-AAC does not say in the
 * header of the track what it is (KI-365). */
LNV_INLINE uint64_t lnv_media_out_frames_(const LnvMediaAudioDecoder *dec, uint64_t frames)
{
    uint64_t out = frames;
    if (dec->output_spec.sample_rate == dec->native_spec.sample_rate) return frames;
    if (!lnv_media_mul_div_u64_(frames, dec->output_spec.sample_rate, dec->native_spec.sample_rate, &out)) return UINT64_MAX;
    return out == 0u && frames > 0u ? 1u : out; /* 0 frames can mean that the number is not known */
}

/* ==== Validation & Layer Internal Entry Points =============================================== */

LnvResult lnv_media_validate_audio_params_(LnvContext *ctx, uint32_t channels, uint32_t sample_rate,
                                           uint64_t total_frames);

LnvResult lnv_media_negotiate_spec_(LnvContext *ctx, const LnvAudioSpec *native_spec,
                                    const LnvMediaAudioDecoderDesc *desc, LnvAudioSpec *out_spec);

/* What the public functions do after their checks, for the feeder. The sound of an MP4 track may begin later than the
 * file: until then these deliver silence. */
LnvResult lnv_media_audio_read_(LnvMediaAudioDecoder *dec, void *out_pcm, uint32_t max_frames, uint32_t *out_read);
LnvResult lnv_media_audio_seek_(LnvMediaAudioDecoder *dec, uint64_t target_frame, LnvMediaSeekMode mode,
                                uint64_t *out_actual);

/* Layer 1: dr_libs (WAV / RF64 / FLAC / MP3) */
LnvResult lnv_media_drlibs_probe_(LnvMediaSource *src, LnvMediaCodec hint);
LnvResult lnv_media_drlibs_create_(LnvMediaAudioDecoder *dec);

/* Layer 2: xiph (Ogg Opus / Ogg Vorbis) */
LnvResult lnv_media_xiph_probe_(LnvMediaSource *src);
LnvResult lnv_media_xiph_create_(LnvMediaAudioDecoder *dec);

/* Layer 3: Platform frameworks (Win MF / macOS AudioToolbox / Android MediaCodec) */
void      lnv_media_platform_probe_caps_(LnvContext *ctx, LnvMediaCodecCaps *out_aac, LnvMediaCodecCaps *out_alac);
LnvResult lnv_media_platform_probe_(LnvMediaSource *src);
LnvResult lnv_media_platform_create_(LnvMediaAudioDecoder *dec);

/* Container MP4 quick probe (shared by source sniffing & metadata parser) */
LnvResult lnv_media_mp4_probe_tracks_(LnvMediaSource *src);
/* The payload of an `elst` box. An edit list without a part that shows something counts as none. */
LnvMediaMp4Edit_ lnv_media_mp4_read_edit_(LnvMediaReader_ *r, int64_t payload, int64_t box_end);

/* Read-only metadata parser internal entry */
LnvResult lnv_media_parse_metadata_internal_(LnvMediaSource *src, const LnvMediaLimits *limits,
                                             bool skip_covers, LnvMediaMetadata **out_meta);

/* Leading ID3v2 header size inspector (returns total tag size incl. 10-byte header + optional footer, 0 if none) */
bool lnv_media_peek_id3v2_size_(const uint8_t *hdr10, uint64_t *out_total_size, uint8_t *out_ver_major);

/* Video demuxing (IVF + MP4 multi-track), frame allocation & decoder backends (T4-MED-02) */
LnvResult lnv_media_ivf_probe_(LnvMediaSource *src);
LnvResult lnv_media_mp4_probe_video_and_subs_(LnvMediaSource *src);
void      lnv_media_video_demux_free_(LnvMediaSource *src);

LnvMediaVideoFrame *lnv_media_video_frame_alloc_cpu_(const LnvAllocator *alloc,
                                                     const LnvMediaVideoFrameInfo *info,
                                                     const uint32_t plane_w[3],
                                                     const uint32_t plane_h[3],
                                                     const uint32_t plane_bpp[3],
                                                     uint32_t plane_count,
                                                     uint8_t *out_ptrs[3],
                                                     uint32_t out_pitch[3]);

/* Cross-platform NV12 CPU buffer bounds validation & checked copy helpers (KI-109). */
bool lnv_media_nv12_clamp_dims_(uint32_t track_w, uint32_t track_h,
                                uint32_t coded_w, uint32_t coded_h,
                                uint32_t *out_w, uint32_t *out_h);
/* The part of a decoded picture that is to be seen: decoders round the size up. `crop`: left, top, right, bottom, as the decoder says it, the
 * last two not in it; nothing of sense there: the size of the track, from the upper left. The place is made even, because chroma is stored
 * for two pixels. False: no picture. */
typedef struct LnvMediaVisible_ {
    uint32_t x, y, width, height;
} LnvMediaVisible_;
bool lnv_media_visible_(uint32_t coded_w, uint32_t coded_h, const int32_t crop[4], uint32_t track_w, uint32_t track_h, LnvMediaVisible_ *out);
bool lnv_media_nv12_subspan_(const uint8_t *buf_start, size_t buf_len,
                             const uint8_t *scan0, size_t *out_usable_len);
bool lnv_media_nv12_validate_src_(const uint8_t *src, size_t src_len,
                                  int32_t src_pitch, uint32_t src_plane_h,
                                  uint32_t copy_w, uint32_t copy_h,
                                  size_t *out_uv_offset);
/* The same for `bytes` in a component: 1 = NV12, 2 = P010. */
bool lnv_media_nv12_validate_deep_(const uint8_t *src, size_t src_len, int32_t src_pitch, uint32_t src_plane_h,
                                   uint32_t copy_w, uint32_t copy_h, uint32_t bytes, size_t *out_uv_offset);
bool lnv_media_nv12_copy_deep_(const uint8_t *src, size_t src_len, int32_t src_pitch, uint32_t src_plane_h,
                               uint32_t copy_w, uint32_t copy_h, uint32_t bytes,
                               uint8_t *dst_y, uint32_t dst_y_pitch, uint8_t *dst_uv, uint32_t dst_uv_pitch);
bool lnv_media_nv12_copy_checked_(const uint8_t *src, size_t src_len,
                                  int32_t src_pitch, uint32_t src_plane_h,
                                  uint32_t copy_w, uint32_t copy_h,
                                  uint8_t *dst_y, uint32_t dst_y_pitch,
                                  uint8_t *dst_uv, uint32_t dst_uv_pitch);

/* Built-in dav1d 1.5.5 AV1 decoder */
void      lnv_media_dav1d_probe_caps_(LnvMediaVideoCaps *out_caps);
LnvResult lnv_media_dav1d_create_(LnvMediaVideoDecoder *dec, uint32_t max_threads);

/* Windows Media Foundation video decoder & runtime probe */
void      lnv_media_mf_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                         const LnvMediaVideoCapsQuery *query,
                                         LnvMediaVideoCaps *out_caps);
LnvResult lnv_media_mf_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc);

/* macOS AVFoundation + VideoToolbox video decoder & Metal CVMetalTextureCache zero-copy (T4-MED-04) */
void      lnv_media_apple_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                            const LnvMediaVideoCapsQuery *query,
                                            LnvMediaVideoCaps *out_caps);
LnvResult lnv_media_apple_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc);
/* For tests: iOS has taken the decoder away, and does not give it back at the next `refuses` tries. */
void      lnv_media_apple_test_cut_(LnvMediaVideoDecoder *dec, uint32_t refuses);

#if defined(__APPLE__) && defined(LNV_HAS_GPU)
void     *lnv_media_apple_metal_cache_create_(LnvGpuDevice *gpu);
void      lnv_media_apple_metal_cache_flush_(void *cache);
void      lnv_media_apple_metal_cache_destroy_(void *cache);
void      lnv_media_apple_cv_texture_release_(void *cv_tex);
LnvResult lnv_media_apple_frame_import_metal_(const LnvMediaVideoFrame *frame, LnvGpuDevice *gpu,
                                              void *cv_metal_cache,
                                              LnvGpuTexture out_planes[2],
                                              void *out_cv_textures[2]);
#endif

/* Android NDK AMediaExtractor + AMediaCodec video decoder & AHardwareBuffer zero-copy (T4-MED-04) */
void      lnv_media_android_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                              const LnvMediaVideoCapsQuery *query,
                                              LnvMediaVideoCaps *out_caps);
LnvResult lnv_media_android_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc);
void     *lnv_media_android_frame_ahb_(const LnvMediaVideoFrame *frame, LnvMediaVisible_ *out_visible);

/* Optional runtime-dlopen LGPL FFmpeg video decoder (Layer 4, LNV_MEDIA_FFMPEG, ADR-0008) */
void      lnv_media_ffmpeg_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                             const LnvMediaVideoCapsQuery *query,
                                             LnvMediaVideoCaps *out_caps);
LnvResult lnv_media_ffmpeg_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc);

#if defined(_WIN32) && defined(LNV_HAS_GPU)
struct ID3D11Texture2D;
/* Internal GPU-only CopySubresourceRegion helper for zero-copy D3D11 NV12 presentation (RFC-0019 §1.4/§2.2). */
LnvResult lnv_media_mf_frame_copy_d3d11_(const LnvMediaVideoFrame *frame, LnvGpuDevice *gpu,
                                         struct ID3D11Texture2D *dst_nv12);
#endif

/* On the thread that decodes, now and then, also when there is nothing to decode: gives back the memory of pictures that were
 * copied and are gone. To release such a picture cannot do that, because it would have to wait for the device. */
void lnv_media_mf_video_tidy_(LnvMediaVideoDecoder *dec);

#if defined(_WIN32)
/* For the objects that Media Foundation has a reference to: the file, a piece of it that was read, and what the answers come
 * to. A thread of the system may let go of them some ms after the reader is released, when the decoder and the context with
 * its allocator are gone, too. So they are on the heap of the process. All zero. */
void    *lnv_media_mf_shared_alloc_(size_t size);
void     lnv_media_mf_shared_free_(void *p);
/* LoadLibrary for a module of Media Foundation, which then stays until the program ends: a thread of the system may be in it, or about to call
 * it for a file that it still has, when the last decoder gives back its reference (KI-1256). An HMODULE; NULL: there is none. */
void    *lnv_media_mf_module_(const wchar_t *name);
/* How many of them there are, of all decoders, also of those that are gone. */
uint32_t lnv_media_mf_shared_for_test_(void);
/* `seen` is called with each file that a decoder for sound gives to the system from now on. NULL: with none. Not while a
 * decoder is created or jumps. */
struct IMFByteStream;
void     lnv_media_mf_sound_file_for_test_(void (*seen)(struct IMFByteStream *file, void *user), void *user);
#endif

/* Internal helpers for LnvMediaPlayer (player owns exclusive source attachment & worker serialization).
 * frames_held: so many frames it keeps at most. Pictures that stay with the system are few, and it has to be told how many. */
LnvResult lnv_media_video_decoder_create_for_player_(LnvMediaSource *source,
                                                     const LnvMediaVideoDecoderDesc *desc, uint32_t frames_held,
                                                     LnvMediaVideoDecoder **out_decoder);
LnvResult lnv_media_audio_decoder_create_for_player_(LnvMediaSource *source,
                                                     const LnvMediaAudioDecoderDesc *desc,
                                                     LnvMediaAudioDecoder **out_decoder);
LnvResult lnv_media_video_decoder_read_frame_worker_(LnvMediaVideoDecoder *decoder,
                                                     LnvMediaVideoFrame **out_frame);
/* The time of the last key frame up to `at_ns`; -1: the file does not tell. And of the next one, or INT64_MAX. */
int64_t lnv_media_video_key_frame_before_(const LnvMediaVideoDecoder *decoder, int64_t at_ns, int64_t *out_next_ns);
/* When the first picture is shown. */
int64_t lnv_media_video_first_ns_(const LnvMediaVideoDecoder *decoder);
/* The sample whose picture is at `pts_ns`, give or take 1 us, or NULL. */
const LnvMediaVideoSample_ *lnv_media_video_sample_at_(const LnvMediaVideoSampleTable_ *tbl, int64_t pts_ns);
/* What to add to the times of a decoder that does not know the edit list, from that of the first picture it gives:
 * they are those in the track, or count from its first picture. */
int64_t lnv_media_video_shift_from_(const LnvMediaVideoSampleTable_ *tbl, int64_t first_ns);
LnvResult lnv_media_video_decoder_seek_worker_(LnvMediaVideoDecoder *decoder, int64_t target_ns,
                                               LnvMediaSeekMode mode, int64_t *out_actual_ns);
LnvMediaVideoDecoder *lnv_media_player_video_decoder_for_test_(LnvMediaPlayer *player);

LNV_EXTERN_C_END

#endif /* LUNIVECT_MEDIA_INTERNAL_H */
