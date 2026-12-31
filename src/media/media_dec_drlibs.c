/*
 * Lunivect Media - Layer 1 built-in decoders: dr_wav (PCM/IEEE/RF64), dr_flac, dr_mp3
 * (T3-MED-01, RFC-0013, ADR-0015). Zero exported dr* symbols (DR*_API static).
 * SPDX-License-Identifier: MIT
 */
#include "media_internal.h"

#define DRWAV_API static
#define DRWAV_PRIVATE static
#define DR_WAV_NO_STDIO
#define DR_WAV_IMPLEMENTATION

#define DRFLAC_API static
#define DRFLAC_PRIVATE static
#define DR_FLAC_NO_STDIO
#define DR_FLAC_IMPLEMENTATION

#define DRMP3_API static
#define DRMP3_PRIVATE static
#define DR_MP3_NO_STDIO
#define DR_MP3_IMPLEMENTATION

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wcast-qual"
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wundef"
#  pragma GCC diagnostic ignored "-Wnull-dereference"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <dr_wav.h>
#include <dr_flac.h>
#include <dr_mp3.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

/* ==== LnvAllocator Bridge for dr_libs (16-byte size-prefixed header) ========================= */

typedef struct DrAllocCtx_ {
    const LnvAllocator *al;
} DrAllocCtx_;

typedef struct DrAllocHdr_ {
    size_t sz;
    size_t pad;
} DrAllocHdr_;

static void *dr_on_malloc_(size_t sz, void *pUserData)
{
    const LnvAllocator *al = pUserData != NULL ? ((const DrAllocCtx_ *)pUserData)->al : NULL;
    size_t total;
    DrAllocHdr_ *hdr;
    if (al == NULL) return NULL;
    if (lnv_add_overflow_size(sz, sizeof(DrAllocHdr_), &total)) return NULL;
    hdr = (DrAllocHdr_ *)lnv_alloc(al, total, 16u);
    if (hdr == NULL) return NULL;
    hdr->sz = sz;
    hdr->pad = 0u;
    return (void *)(hdr + 1);
}

static void *dr_on_realloc_(void *p, size_t sz, void *pUserData)
{
    const LnvAllocator *al = pUserData != NULL ? ((const DrAllocCtx_ *)pUserData)->al : NULL;
    DrAllocHdr_ *old_hdr;
    size_t old_total, new_total;
    DrAllocHdr_ *new_hdr;
    if (p == NULL) return dr_on_malloc_(sz, pUserData);
    if (al == NULL) return NULL;
    old_hdr = ((DrAllocHdr_ *)p) - 1;
    if (lnv_add_overflow_size(old_hdr->sz, sizeof(DrAllocHdr_), &old_total)
        || lnv_add_overflow_size(sz, sizeof(DrAllocHdr_), &new_total)) {
        return NULL;
    }
    new_hdr = (DrAllocHdr_ *)lnv_realloc(al, old_hdr, old_total, new_total, 16u);
    if (new_hdr == NULL) return NULL;
    new_hdr->sz = sz;
    new_hdr->pad = 0u;
    return (void *)(new_hdr + 1);
}

static void dr_on_free_(void *p, void *pUserData)
{
    const LnvAllocator *al = pUserData != NULL ? ((const DrAllocCtx_ *)pUserData)->al : NULL;
    DrAllocHdr_ *hdr;
    size_t total;
    if (p == NULL || al == NULL) return;
    hdr = ((DrAllocHdr_ *)p) - 1;
    total = hdr->sz + sizeof(DrAllocHdr_);
    lnv_free(al, hdr, total, 16u);
}

/* ==== Base-Offset Reader Shim (skips leading ID3v2 up to 256 MiB seamlessly) ================= */

typedef struct DrIoShim_ {
    LnvMediaReader_ *reader;
    int64_t          base_offset;
    int64_t          cur_pos; /* relative to base_offset */
    bool             prefix_only; /* stop where the kept start of an unseekable stream ends */
    bool             failed;  /* a read failed since this was last cleared */
} DrIoShim_;

static size_t dr_io_read_(void *pUserData, void *pBufferOut, size_t bytesToRead)
{
    DrIoShim_ *io = (DrIoShim_ *)pUserData;
    int64_t n = 0;
    size_t got = 0u;
    if (io->prefix_only) {
        size_t left = io->reader->prefix_len - io->reader->prefix_pos;
        if (bytesToRead > left) bytesToRead = left;
    }
    /* A reader may return less than asked for, but dr_wav takes that for the end and drops part of a frame. */
    while (got < bytesToRead) {
        n = lnv_mr_read_(io->reader, (uint8_t *)pBufferOut + got, bytesToRead - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    if (n < 0) io->failed = true;
    io->cur_pos += (int64_t)got;
    return got;
}

static int dr_io_seek_common_(DrIoShim_ *io, int64_t offset, LnvMediaSeekOrigin origin)
{
    int64_t abs_target = 0;
    int64_t landed;
    if (!io->reader->is_seekable) {
        /* Forward skip on unseekable stream when seeking forward from current or absolute start (KI-138). */
        int64_t rem = -1;
        if (origin == LNV_MEDIA_SEEK_CUR && offset >= 0) {
            rem = offset;
        } else if (origin == LNV_MEDIA_SEEK_SET && offset >= io->cur_pos) {
            rem = offset - io->cur_pos;
        }
        if (rem >= 0) {
            uint8_t sink[1024];
            while (rem > 0) {
                size_t want = rem > (int64_t)sizeof(sink) ? sizeof(sink) : (size_t)rem;
                int64_t got = lnv_mr_read_(io->reader, sink, want);
                if (got <= 0) return 0;
                io->cur_pos += got;
                rem -= got;
            }
            return 1;
        }
        return 0;
    }
    if (origin == LNV_MEDIA_SEEK_SET) {
        if (offset < 0) return 0;
        abs_target = io->base_offset + offset;
    } else if (origin == LNV_MEDIA_SEEK_CUR) {
        abs_target = io->base_offset + io->cur_pos + offset;
        if (abs_target < io->base_offset) return 0;
    } else {
        int64_t total = lnv_mr_size_(io->reader);
        if (total < 0) return 0;
        abs_target = total + offset;
        if (abs_target < io->base_offset) return 0;
    }
    landed = lnv_mr_seek_(io->reader, abs_target, LNV_MEDIA_SEEK_SET);
    if (landed < io->base_offset) return 0;
    io->cur_pos = landed - io->base_offset;
    return 1;
}

static drwav_bool32 drwav_on_seek_(void *pUserData, int offset, drwav_seek_origin origin)
{
    LnvMediaSeekOrigin o = (origin == DRWAV_SEEK_SET) ? LNV_MEDIA_SEEK_SET
                         : (origin == DRWAV_SEEK_CUR) ? LNV_MEDIA_SEEK_CUR : LNV_MEDIA_SEEK_END;
    return dr_io_seek_common_((DrIoShim_ *)pUserData, (int64_t)offset, o) ? DRWAV_TRUE : DRWAV_FALSE;
}

static drwav_bool32 drwav_on_tell_(void *pUserData, drwav_int64 *pCursor)
{
    DrIoShim_ *io = (DrIoShim_ *)pUserData;
    *pCursor = io->cur_pos;
    return DRWAV_TRUE;
}

static drflac_bool32 drflac_on_seek_(void *pUserData, int offset, drflac_seek_origin origin)
{
    LnvMediaSeekOrigin o = (origin == DRFLAC_SEEK_SET) ? LNV_MEDIA_SEEK_SET
                         : (origin == DRFLAC_SEEK_CUR) ? LNV_MEDIA_SEEK_CUR : LNV_MEDIA_SEEK_END;
    return dr_io_seek_common_((DrIoShim_ *)pUserData, (int64_t)offset, o) ? DRFLAC_TRUE : DRFLAC_FALSE;
}

static drflac_bool32 drflac_on_tell_(void *pUserData, drflac_int64 *pCursor)
{
    DrIoShim_ *io = (DrIoShim_ *)pUserData;
    *pCursor = io->cur_pos;
    return DRFLAC_TRUE;
}

static drmp3_bool32 drmp3_on_seek_(void *pUserData, int offset, drmp3_seek_origin origin)
{
    LnvMediaSeekOrigin o = (origin == DRMP3_SEEK_SET) ? LNV_MEDIA_SEEK_SET
                         : (origin == DRMP3_SEEK_CUR) ? LNV_MEDIA_SEEK_CUR : LNV_MEDIA_SEEK_END;
    return dr_io_seek_common_((DrIoShim_ *)pUserData, (int64_t)offset, o) ? DRMP3_TRUE : DRMP3_FALSE;
}

static drmp3_bool32 drmp3_on_tell_(void *pUserData, drmp3_int64 *pCursor)
{
    DrIoShim_ *io = (DrIoShim_ *)pUserData;
    *pCursor = io->cur_pos;
    return DRMP3_TRUE;
}

/* ==== Format Conversion Helpers ============================================================== */

static void lnv_s32_to_s24_packed_(const int32_t *src, uint8_t *dst, size_t samples)
{
    size_t i;
    for (i = 0u; i < samples; i++) {
        uint32_t u = (uint32_t)src[i];
        dst[i * 3u + 0u] = (uint8_t)((u >> 8) & 0xFFu);
        dst[i * 3u + 1u] = (uint8_t)((u >> 16) & 0xFFu);
        dst[i * 3u + 2u] = (uint8_t)((u >> 24) & 0xFFu);
    }
}

static void lnv_f32_to_s16_(const float *src, int16_t *dst, size_t samples)
{
    size_t i;
    for (i = 0u; i < samples; i++) {
        float x = src[i];
        if (x > 1.0f) x = 1.0f;
        else if (x < -1.0f) x = -1.0f;
        {
            int32_t v = (int32_t)lrintf(x * 32767.0f);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            dst[i] = (int16_t)v;
        }
    }
}

static void lnv_f32_to_s32_(const float *src, int32_t *dst, size_t samples)
{
    size_t i;
    for (i = 0u; i < samples; i++) {
        double x = (double)src[i];
        if (x >= 1.0) dst[i] = INT32_MAX;
        else if (x <= -1.0) dst[i] = INT32_MIN;
        else dst[i] = (int32_t)llrint(x * 2147483647.0);
    }
}

/* dr_mp3 goes back to the start of a stream, unless it knows that it cannot. */
static bool drlibs_init_mp3_(drmp3 *mp3, DrIoShim_ *io, const drmp3_allocation_callbacks *ac)
{
    bool seekable = io->reader->is_seekable;
    return drmp3_init(mp3, dr_io_read_, seekable ? drmp3_on_seek_ : NULL, seekable ? drmp3_on_tell_ : NULL,
                      NULL, io, ac) == DRMP3_TRUE;
}

/* ==== Probe Entry Point ====================================================================== */

LnvResult lnv_media_drlibs_probe_(LnvMediaSource *src, LnvMediaCodec hint)
{
    DrIoShim_ io;
    LnvResult vr;

    memset(&io, 0, sizeof(io));
    io.reader = &src->reader;
    io.base_offset = (int64_t)src->audio_start_offset;
    io.cur_pos = 0;

    if (src->reader.is_seekable) {
        if (lnv_mr_seek_(&src->reader, io.base_offset, LNV_MEDIA_SEEK_SET) < 0) {
            return LNV_ERR_IO;
        }
    } else if (src->reader.use_prefix) {
        src->reader.prefix_pos = (size_t)src->audio_start_offset;
    }

    if (hint == LNV_MEDIA_CODEC_WAV) {
        drwav w;
        DrAllocCtx_ actx = { src->alloc };
        drwav_allocation_callbacks ac;
        ac.pUserData = &actx;
        ac.onMalloc  = dr_on_malloc_;
        ac.onRealloc = dr_on_realloc_;
        ac.onFree    = dr_on_free_;
        if (!drwav_init(&w, dr_io_read_, drwav_on_seek_, drwav_on_tell_, &io, &ac)) {
            /* Distinguish valid-but-unsupported WAV fmt parameters (e.g. >384 kHz or >8 ch, which dr_wav
             * rejects internally) from truly corrupt headers (ADR-0015 §3). */
            if (src->reader.is_seekable && lnv_mr_seek_(&src->reader, io.base_offset + 12, LNV_MEDIA_SEEK_SET) >= 0) {
                uint32_t k;
                for (k = 0u; k < 16u; k++) {
                    uint8_t chdr[8];
                    uint32_t csz;
                    if (!lnv_mr_read_exact_(&src->reader, chdr, 8u)) break;
                    csz = lnv_media_rd_u32le_(chdr + 4);
                    if (memcmp(chdr, "fmt ", 4) == 0 && csz >= 16u) {
                        uint8_t fmtb[16];
                        if (lnv_mr_read_exact_(&src->reader, fmtb, 16u)) {
                            uint32_t fch = lnv_media_rd_u16le_(fmtb + 2);
                            uint32_t fsr = lnv_media_rd_u32le_(fmtb + 4);
                            LnvResult pvr = lnv_media_validate_audio_params_(src->ctx, fch, fsr, 0u);
                            if (pvr != LNV_OK) return pvr;
                        }
                        break;
                    }
                    if (lnv_mr_seek_(&src->reader, (int64_t)csz + (csz & 1u), LNV_MEDIA_SEEK_CUR) < 0) break;
                }
            }
            (void)lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: invalid WAV/RF64 header");
            return LNV_ERR_INVALID_DATA;
        }
        vr = lnv_media_validate_audio_params_(src->ctx, w.channels, w.sampleRate, w.totalPCMFrameCount);
        if (vr != LNV_OK) {
            drwav_uninit(&w);
            return vr;
        }
        memset(&src->track, 0, sizeof(src->track));
        src->track.track_index = 0u;
        src->track.kind = LNV_MEDIA_TRACK_AUDIO;
        src->track.codec = LNV_MEDIA_CODEC_WAV;
        src->track.backend_layer = LNV_MEDIA_LAYER_BUILTIN_DR_LIBS;
        src->track.native_spec.sample_rate = w.sampleRate;
        src->track.native_spec.channels = w.channels;
        if (w.translatedFormatTag == DR_WAVE_FORMAT_IEEE_FLOAT) {
            src->track.native_spec.format = LNV_AUDIO_FMT_F32;
            src->track.native_spec.valid_bits = 32u;
            src->track.is_bitperfect_capable = false;
        } else if (w.bitsPerSample <= 16u) {
            src->track.native_spec.format = LNV_AUDIO_FMT_S16;
            src->track.native_spec.valid_bits = w.bitsPerSample != 0u ? w.bitsPerSample : 16u;
            src->track.is_bitperfect_capable = true;
        } else if (w.bitsPerSample == 24u) {
            src->track.native_spec.format = LNV_AUDIO_FMT_S24_PACKED;
            src->track.native_spec.valid_bits = 24u;
            src->track.is_bitperfect_capable = true;
        } else {
            src->track.native_spec.format = LNV_AUDIO_FMT_S32;
            src->track.native_spec.valid_bits = w.bitsPerSample <= 32u ? w.bitsPerSample : 32u;
            src->track.is_bitperfect_capable = true;
        }
        src->track.total_frames = w.totalPCMFrameCount;
        src->track.duration_ns = lnv_media_frames_to_ns_(w.totalPCMFrameCount, w.sampleRate);
        src->track.bitrate_bps = w.sampleRate * w.channels * w.bitsPerSample;
        src->track.is_seekable = src->reader.is_seekable;
        snprintf(src->track.container_name, sizeof(src->track.container_name), "%s",
                 w.container == drwav_container_rf64 ? "rf64" : "wav");
        src->track_count = 1u;
        drwav_uninit(&w);
        return LNV_OK;
    }

    if (hint == LNV_MEDIA_CODEC_FLAC) {
        drflac *f;
        DrAllocCtx_ actx = { src->alloc };
        drflac_allocation_callbacks ac;
        ac.pUserData = &actx;
        ac.onMalloc  = dr_on_malloc_;
        ac.onRealloc = dr_on_realloc_;
        ac.onFree    = dr_on_free_;
        f = drflac_open(dr_io_read_, drflac_on_seek_, drflac_on_tell_, &io, &ac);
        if (f == NULL) {
            (void)lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: invalid FLAC stream");
            return LNV_ERR_INVALID_DATA;
        }
        vr = lnv_media_validate_audio_params_(src->ctx, f->channels, f->sampleRate, f->totalPCMFrameCount);
        if (vr != LNV_OK) {
            drflac_close(f);
            return vr;
        }
        memset(&src->track, 0, sizeof(src->track));
        src->track.track_index = 0u;
        src->track.kind = LNV_MEDIA_TRACK_AUDIO;
        src->track.codec = LNV_MEDIA_CODEC_FLAC;
        src->track.backend_layer = LNV_MEDIA_LAYER_BUILTIN_DR_LIBS;
        src->track.native_spec.sample_rate = f->sampleRate;
        src->track.native_spec.channels = f->channels;
        if (f->bitsPerSample <= 16u) {
            src->track.native_spec.format = LNV_AUDIO_FMT_S16;
            src->track.native_spec.valid_bits = f->bitsPerSample != 0u ? f->bitsPerSample : 16u;
        } else {
            /* RFC-0013 §3.5: 24-bit FLAC native is S32 (valid_bits=24, MSB-aligned) for BITPERFECT. */
            src->track.native_spec.format = LNV_AUDIO_FMT_S32;
            src->track.native_spec.valid_bits = f->bitsPerSample <= 32u ? f->bitsPerSample : 24u;
        }
        src->track.total_frames = f->totalPCMFrameCount;
        src->track.duration_ns = lnv_media_frames_to_ns_(f->totalPCMFrameCount, f->sampleRate);
        src->track.is_seekable = src->reader.is_seekable;
        src->track.is_bitperfect_capable = true;
        snprintf(src->track.container_name, sizeof(src->track.container_name), "%s", "flac");
        src->track_count = 1u;
        drflac_close(f);
        return LNV_OK;
    }

    if (hint == LNV_MEDIA_CODEC_MP3) {
        drmp3 mp3;
        DrAllocCtx_ actx = { src->alloc };
        drmp3_allocation_callbacks ac;
        uint64_t total_frames = 0u;
        ac.pUserData = &actx;
        ac.onMalloc  = dr_on_malloc_;
        ac.onRealloc = dr_on_realloc_;
        ac.onFree    = dr_on_free_;
        io.prefix_only = !src->reader.is_seekable && src->reader.use_prefix;
        if (!drlibs_init_mp3_(&mp3, &io, &ac)) {
            (void)lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: invalid MP3 stream");
            return LNV_ERR_INVALID_DATA;
        }
        if (src->reader.is_seekable) {
            total_frames = (uint64_t)drmp3_get_pcm_frame_count(&mp3);
        }
        vr = lnv_media_validate_audio_params_(src->ctx, mp3.channels, mp3.sampleRate, total_frames);
        if (vr != LNV_OK) {
            drmp3_uninit(&mp3);
            return vr;
        }
        memset(&src->track, 0, sizeof(src->track));
        src->track.track_index = 0u;
        src->track.kind = LNV_MEDIA_TRACK_AUDIO;
        src->track.codec = LNV_MEDIA_CODEC_MP3;
        src->track.backend_layer = LNV_MEDIA_LAYER_BUILTIN_DR_LIBS;
        src->track.native_spec.format = LNV_AUDIO_FMT_F32;
        src->track.native_spec.sample_rate = mp3.sampleRate;
        src->track.native_spec.channels = mp3.channels;
        src->track.native_spec.valid_bits = 32u;
        src->track.total_frames = total_frames;
        src->track.duration_ns = lnv_media_frames_to_ns_(total_frames, mp3.sampleRate);
        src->track.bitrate_bps = (total_frames > 0u && mp3.streamLength > 0u)
            ? (uint32_t)((mp3.streamLength * 8ULL * (uint64_t)mp3.sampleRate) / total_frames) : 0u;
        src->track.is_seekable = src->reader.is_seekable;
        src->track.is_bitperfect_capable = false;
        snprintf(src->track.container_name, sizeof(src->track.container_name), "%s", "mp3");
        src->track_count = 1u;
        drmp3_uninit(&mp3);
        return LNV_OK;
    }

    return LNV_ERR_UNSUPPORTED;
}

/* ==== Decoder Implementations ================================================================ */

typedef struct DrLibsImpl_ {
    LnvMediaCodec codec;
    DrAllocCtx_   alloc_ctx;
    DrIoShim_     io;
    drwav         wav;
    drflac       *flac;
    drmp3         mp3;
    drmp3_seek_point *mp3_points;    /* seek table, made by the first seek */
    size_t        mp3_points_bytes;
    uint64_t      mp3_decoded_frames;
    bool          has_mp3_decoded_frames;
    uint64_t      cur_frame;
    bool          lost;              /* a read or a jump has failed, and no jump has worked since */
    void         *scratch;
    size_t        scratch_bytes;
} DrLibsImpl_;

static void *drlibs_ensure_scratch_(const LnvAllocator *al, DrLibsImpl_ *imp, size_t need_bytes)
{
    void *nb;
    if (need_bytes <= imp->scratch_bytes) return imp->scratch;
    nb = lnv_realloc(al, imp->scratch, imp->scratch_bytes, need_bytes, 16u);
    if (nb == NULL) return NULL;
    imp->scratch = nb;
    imp->scratch_bytes = need_bytes;
    return nb;
}

static LnvResult drlibs_read_frames_(LnvMediaAudioDecoder *dec, void *out_pcm,
                                     uint32_t max_frames, uint32_t *out_read)
{
    DrLibsImpl_ *imp = (DrLibsImpl_ *)dec->impl;
    uint32_t ch = dec->output_spec.channels;
    LnvAudioFormat ofmt = dec->output_spec.format;
    uint64_t got = 0u;

    *out_read = 0u;
    if (imp->lost) return LNV_ERR_IO;

    if (imp->codec == LNV_MEDIA_CODEC_WAV) {
        if (ofmt == LNV_AUDIO_FMT_S16) {
            got = drwav_read_pcm_frames_s16(&imp->wav, (drwav_uint64)max_frames, (drwav_int16 *)out_pcm);
        } else if (ofmt == LNV_AUDIO_FMT_S32) {
            got = drwav_read_pcm_frames_s32(&imp->wav, (drwav_uint64)max_frames, (drwav_int32 *)out_pcm);
        } else if (ofmt == LNV_AUDIO_FMT_F32) {
            got = drwav_read_pcm_frames_f32(&imp->wav, (drwav_uint64)max_frames, (float *)out_pcm);
        } else if (ofmt == LNV_AUDIO_FMT_S24_PACKED) {
            size_t samples = (size_t)max_frames * (size_t)ch;
            int32_t *tmp = (int32_t *)drlibs_ensure_scratch_(dec->alloc, imp, samples * sizeof(int32_t));
            if (tmp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            got = drwav_read_pcm_frames_s32(&imp->wav, (drwav_uint64)max_frames, tmp);
            lnv_s32_to_s24_packed_(tmp, (uint8_t *)out_pcm, (size_t)got * (size_t)ch);
        }
    } else if (imp->codec == LNV_MEDIA_CODEC_FLAC) {
        if (ofmt == LNV_AUDIO_FMT_S16) {
            got = drflac_read_pcm_frames_s16(imp->flac, (drflac_uint64)max_frames, (drflac_int16 *)out_pcm);
        } else if (ofmt == LNV_AUDIO_FMT_S32) {
            got = drflac_read_pcm_frames_s32(imp->flac, (drflac_uint64)max_frames, (drflac_int32 *)out_pcm);
        } else if (ofmt == LNV_AUDIO_FMT_F32) {
            got = drflac_read_pcm_frames_f32(imp->flac, (drflac_uint64)max_frames, (float *)out_pcm);
        } else if (ofmt == LNV_AUDIO_FMT_S24_PACKED) {
            size_t samples = (size_t)max_frames * (size_t)ch;
            int32_t *tmp = (int32_t *)drlibs_ensure_scratch_(dec->alloc, imp, samples * sizeof(int32_t));
            if (tmp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            got = drflac_read_pcm_frames_s32(imp->flac, (drflac_uint64)max_frames, tmp);
            lnv_s32_to_s24_packed_(tmp, (uint8_t *)out_pcm, (size_t)got * (size_t)ch);
        }
    } else if (imp->codec == LNV_MEDIA_CODEC_MP3) {
        if (ofmt == LNV_AUDIO_FMT_F32) {
            got = drmp3_read_pcm_frames_f32(&imp->mp3, (drmp3_uint64)max_frames, (float *)out_pcm);
        } else if (ofmt == LNV_AUDIO_FMT_S16) {
            got = drmp3_read_pcm_frames_s16(&imp->mp3, (drmp3_uint64)max_frames, (drmp3_int16 *)out_pcm);
        } else {
            size_t samples = (size_t)max_frames * (size_t)ch;
            float *tmp = (float *)drlibs_ensure_scratch_(dec->alloc, imp, samples * sizeof(float));
            if (tmp == NULL) return LNV_ERR_OUT_OF_MEMORY;
            got = drmp3_read_pcm_frames_f32(&imp->mp3, (drmp3_uint64)max_frames, tmp);
            if (ofmt == LNV_AUDIO_FMT_S32) {
                lnv_f32_to_s32_(tmp, (int32_t *)out_pcm, (size_t)got * (size_t)ch);
            } else if (ofmt == LNV_AUDIO_FMT_S24_PACKED) {
                /* Convert in-place via s32 conversion */
                size_t i;
                uint8_t *dst = (uint8_t *)out_pcm;
                for (i = 0u; i < (size_t)got * (size_t)ch; i++) {
                    double x = (double)tmp[i];
                    int32_t s = (x >= 1.0) ? INT32_MAX : (x <= -1.0) ? INT32_MIN : (int32_t)llrint(x * 2147483647.0);
                    uint32_t u = (uint32_t)s;
                    dst[i * 3u + 0u] = (uint8_t)((u >> 8) & 0xFFu);
                    dst[i * 3u + 1u] = (uint8_t)((u >> 16) & 0xFFu);
                    dst[i * 3u + 2u] = (uint8_t)((u >> 24) & 0xFFu);
                }
            } else {
                lnv_f32_to_s16_(tmp, (int16_t *)out_pcm, (size_t)got * (size_t)ch);
            }
        }
    }

    imp->cur_frame += got;
    *out_read = (uint32_t)got;
    if (got < max_frames && imp->io.failed) {
        imp->lost = true;
        return LNV_ERR_IO;
    }
    return LNV_OK;
}

#define DRLIBS_MAX_MP3_POINTS 16384u /* 4.5 hours with a point every second; 384 KiB */

/* Goes over the next frame without decoding it, which is many times faster. With pcm == NULL dr_mp3 leaves the bits that
 * the frame uses in the bit reservoir. Behind the joint of a spliced file it then counts frames that cannot be decoded,
 * and that are left out when the file is played (KI-314). So the used bits are taken out here, as decoding does it. */
static drmp3_uint32 drlibs_skip_mp3_frame_(drmp3 *mp3)
{
    drmp3dec *d = &mp3->decoder;
    const drmp3_uint32 pcm = drmp3_decode_next_frame_ex(mp3, NULL, NULL, NULL);
    if (pcm != 0u && DRMP3_HDR_GET_LAYER(d->header) == 1) {
        const uint32_t parts = (DRMP3_HDR_TEST_MPEG1(d->header) ? 2u : 1u) * (DRMP3_HDR_IS_MONO(d->header) ? 1u : 2u);
        const int bytes = d->scratch.bs.limit / 8;
        int used = 0, kept = d->reserv, left;
        uint32_t i;
        for (i = 0u; i < parts; ++i) used += (int)d->scratch.gr_info[i].part_23_length;
        left = bytes - (used + 7) / 8;
        if (left < 0) left = 0;
        if (left < kept) {
            memmove(d->reserv_buf, d->reserv_buf + (kept - left), (size_t)left);
            d->reserv = left;
        }
    }
    return pcm;
}

/* The points where a jump can begin, and how much there is to play: what is decoded in one go from the start.
 * Returns 1 = table built, 0 = go on without a table, -1 = the reader failed. */
static int drlibs_calculate_mp3_points_(const LnvMediaAudioDecoder *dec, DrLibsImpl_ *imp, drmp3_uint32 *io_count)
{
    DrIoShim_ *io = &imp->io;
    drmp3 *mp3 = &imp->mp3;
    drmp3__seeking_mp3_frame_info window[DRMP3_SEEK_LEADING_MP3_FRAMES + 1u];
    uint32_t win_count = 0u;
    uint32_t cap = *io_count;
    uint32_t out_count = 0u;
    uint64_t est = dec->source->track.total_frames;
    uint64_t step, next_target;
    drmp3_uint64 running_pcm = 0u;           /* dr_mp3 gets its address, and has a type of its own for 64 bits */
    float running_frac = 0.0f;
    uint64_t running_mp3 = 0u;
    uint64_t playable;

    if (cap == 0u) return 0;
    io->failed = false;
    if (!drmp3_seek_to_start_of_stream(mp3)) return -1;

    if (est <= UINT64_MAX - mp3->delayInPCMFrames) est += mp3->delayInPCMFrames;
    else est = UINT64_MAX;
    step = est / ((uint64_t)cap + 1u);
    if (step < 1152u) step = 1152u;
    next_target = step;

    for (;;) {
        uint64_t byte_pos, frame_pcm, frame_mp3;
        drmp3_uint32 pcm_in;
        if (mp3->streamCursor < mp3->dataSize) break;
        byte_pos = mp3->streamCursor - mp3->dataSize;
        frame_pcm = running_pcm;
        frame_mp3 = running_mp3;
        pcm_in = drlibs_skip_mp3_frame_(mp3);
        if (pcm_in == 0u) break;

        if (win_count == (uint32_t)DRMP3_COUNTOF(window)) {
            uint32_t k;
            for (k = 0u; k + 1u < win_count; ++k) window[k] = window[k + 1u];
            win_count--;
        }
        window[win_count].bytePos = byte_pos;
        window[win_count].pcmFrameIndex = frame_pcm;
        window[win_count].mp3FrameIndex = frame_mp3;
        win_count++;

        running_mp3 += 1u + (uint64_t)mp3->mp3FramesSkipped;
        drmp3__accumulate_running_pcm_frame_count(mp3, pcm_in, &running_pcm, &running_frac);

        while (out_count < cap && next_target < running_pcm) {
            const drmp3__seeking_mp3_frame_info *first = &window[0];
            const drmp3__seeking_mp3_frame_info *last = &window[win_count - 1u];
            const uint64_t mp3_disc = last->mp3FrameIndex - first->mp3FrameIndex;
            const uint64_t pcm_disc = next_target >= last->pcmFrameIndex ? next_target - last->pcmFrameIndex : 0u;
            if (mp3_disc <= (uint64_t)UINT16_MAX && pcm_disc <= (uint64_t)UINT16_MAX) {
                imp->mp3_points[out_count].seekPosInBytes = first->bytePos;
                imp->mp3_points[out_count].pcmFrameIndex = next_target;
                imp->mp3_points[out_count].mp3FramesToDiscard = (drmp3_uint16)mp3_disc;
                imp->mp3_points[out_count].pcmFramesToDiscard = (drmp3_uint16)pcm_disc;
                out_count++;
            }
            if (next_target > UINT64_MAX - step) break;
            next_target += step;
        }
    }

    if (io->failed) return -1;
    if (!drmp3_seek_to_start_of_stream(mp3)) return -1;

    playable = running_pcm;
    if (mp3->totalPCMFrameCount != DRMP3_UINT64_MAX && mp3->totalPCMFrameCount > mp3->paddingInPCMFrames) {
        uint64_t lim = mp3->totalPCMFrameCount - mp3->paddingInPCMFrames;
        if (playable > lim) playable = lim;
    }
    playable = playable > mp3->delayInPCMFrames ? playable - mp3->delayInPCMFrames : 0u;
    imp->mp3_decoded_frames = playable;
    imp->has_mp3_decoded_frames = true;

    if (out_count == 0u) {
        imp->mp3_points[0].seekPosInBytes = mp3->streamStartOffset;
        imp->mp3_points[0].pcmFrameIndex = 0u;
        imp->mp3_points[0].mp3FramesToDiscard = 0u;
        imp->mp3_points[0].pcmFramesToDiscard = 0u;
        out_count = 1u;
    }
    *io_count = out_count;
    return 1;
}

/* Without a table dr_mp3 decodes everything before the target. Making the table reads the whole file, so that is
 * left to the first seek: a file that is only played or listed does not pay for it. If there is no memory for a
 * table, seeks are slow but right. False: the reader failed. */
static bool drlibs_make_mp3_table_(LnvMediaAudioDecoder *dec, DrLibsImpl_ *imp)
{
    uint64_t seconds = dec->source->track.total_frames / (uint64_t)imp->mp3.sampleRate;
    drmp3_uint32 count = seconds < DRLIBS_MAX_MP3_POINTS ? (drmp3_uint32)seconds : DRLIBS_MAX_MP3_POINTS;
    size_t bytes;
    int made = 0;

    if (count == 0u || lnv_mul_overflow_size((size_t)count, sizeof(drmp3_seek_point), &bytes)) return true;
    imp->mp3_points = (drmp3_seek_point *)lnv_alloc(dec->alloc, bytes, LNV_ALIGNOF(drmp3_seek_point));
    if (imp->mp3_points != NULL) {
        imp->mp3_points_bytes = bytes;
        made = drlibs_calculate_mp3_points_(dec, imp, &count);
        if (made == 1 && drmp3_bind_seek_table(&imp->mp3, count, imp->mp3_points) != DRMP3_TRUE) made = 0;
        if (made != 1) {
            lnv_free(dec->alloc, imp->mp3_points, bytes, LNV_ALIGNOF(drmp3_seek_point));
            imp->mp3_points = NULL;
            imp->mp3_points_bytes = 0u;
        }
    }
    return made >= 0;
}

static LnvResult drlibs_seek_(LnvMediaAudioDecoder *dec, uint64_t target_frame,
                              LnvMediaSeekMode mode, uint64_t *out_actual)
{
    DrLibsImpl_ *imp = (DrLibsImpl_ *)dec->impl;
    uint64_t total = dec->source->track.total_frames;
    uint64_t clamped = (total > 0u && target_frame > total) ? total : target_frame;
    bool ok = false;
    (void)mode;

    if (imp->codec == LNV_MEDIA_CODEC_WAV) {
        ok = (drwav_seek_to_pcm_frame(&imp->wav, (drwav_uint64)clamped) == DRWAV_TRUE);
    } else if (imp->codec == LNV_MEDIA_CODEC_FLAC) {
        ok = true;
        if (imp->io.failed || imp->lost) {
            /* A block that could not be read is behind it now, though its count of frames stands still: it would not move
             * for a jump to that count, and lose the block. So it begins again at the first one. The 1 is there because
             * it would not move for a jump from 0 to 0 either. */
            imp->flac->currentPCMFrame = 1u;
            ok = drflac_seek_to_pcm_frame(imp->flac, 0u) == DRFLAC_TRUE;
        }
        ok = ok && drflac_seek_to_pcm_frame(imp->flac, (drflac_uint64)clamped) == DRFLAC_TRUE;
    } else if (imp->codec == LNV_MEDIA_CODEC_MP3) {
        if (clamped > 0u && imp->mp3_points == NULL && !drlibs_make_mp3_table_(dec, imp)) {
            ok = false;
        } else {
            if (imp->has_mp3_decoded_frames && clamped > imp->mp3_decoded_frames) {
                clamped = imp->mp3_decoded_frames;
            }
            ok = drmp3_seek_to_pcm_frame(&imp->mp3, (drmp3_uint64)clamped) == DRMP3_TRUE;
        }
    }

    if (!ok) {
        imp->lost = true;
        return LNV_ERR_IO;
    }
    imp->io.failed = false;
    imp->lost = false;
    imp->cur_frame = clamped;
    if (out_actual != NULL) *out_actual = clamped;
    return LNV_OK;
}

static void drlibs_destroy_(LnvMediaAudioDecoder *dec)
{
    DrLibsImpl_ *imp = (DrLibsImpl_ *)dec->impl;
    if (imp == NULL) return;
    if (imp->codec == LNV_MEDIA_CODEC_WAV) {
        drwav_uninit(&imp->wav);
    } else if (imp->codec == LNV_MEDIA_CODEC_FLAC && imp->flac != NULL) {
        drflac_close(imp->flac);
    } else if (imp->codec == LNV_MEDIA_CODEC_MP3) {
        drmp3_uninit(&imp->mp3);
        if (imp->mp3_points != NULL) {
            lnv_free(dec->alloc, imp->mp3_points, imp->mp3_points_bytes, LNV_ALIGNOF(drmp3_seek_point));
        }
    }
    if (imp->scratch != NULL) {
        lnv_free(dec->alloc, imp->scratch, imp->scratch_bytes, 16u);
    }
    lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(DrLibsImpl_));
    dec->impl = NULL;
}

static const LnvMediaAudioDecoderVtbl_ g_drlibs_vtbl_ = {
    drlibs_read_frames_,
    drlibs_seek_,
    drlibs_destroy_
};

LnvResult lnv_media_drlibs_create_(LnvMediaAudioDecoder *dec)
{
    LnvMediaSource *src = dec->source;
    DrLibsImpl_ *imp = (DrLibsImpl_ *)lnv_alloc(dec->alloc, sizeof(*imp), LNV_ALIGNOF(DrLibsImpl_));
    if (imp == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(imp, 0, sizeof(*imp));
    imp->codec = src->track.codec;
    imp->alloc_ctx.al = dec->alloc;
    imp->io.reader = &src->reader;
    imp->io.base_offset = (int64_t)src->audio_start_offset;
    imp->io.cur_pos = 0;

    if (src->reader.is_seekable) {
        if (lnv_mr_seek_(&src->reader, imp->io.base_offset, LNV_MEDIA_SEEK_SET) < 0) {
            lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(DrLibsImpl_));
            return LNV_ERR_IO;
        }
    } else if (src->reader.use_prefix) {
        src->reader.prefix_pos = (size_t)src->audio_start_offset;
    }

    if (imp->codec == LNV_MEDIA_CODEC_WAV) {
        drwav_allocation_callbacks ac = { &imp->alloc_ctx, dr_on_malloc_, dr_on_realloc_, dr_on_free_ };
        if (!drwav_init(&imp->wav, dr_io_read_, drwav_on_seek_, drwav_on_tell_, &imp->io, &ac)) {
            lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(DrLibsImpl_));
            return LNV_ERR_INVALID_DATA;
        }
    } else if (imp->codec == LNV_MEDIA_CODEC_FLAC) {
        drflac_allocation_callbacks ac = { &imp->alloc_ctx, dr_on_malloc_, dr_on_realloc_, dr_on_free_ };
        imp->flac = drflac_open(dr_io_read_, drflac_on_seek_, drflac_on_tell_, &imp->io, &ac);
        if (imp->flac == NULL) {
            lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(DrLibsImpl_));
            return LNV_ERR_INVALID_DATA;
        }
    } else if (imp->codec == LNV_MEDIA_CODEC_MP3) {
        drmp3_allocation_callbacks ac = { &imp->alloc_ctx, dr_on_malloc_, dr_on_realloc_, dr_on_free_ };
        if (!drlibs_init_mp3_(&imp->mp3, &imp->io, &ac)) {
            lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(DrLibsImpl_));
            return LNV_ERR_INVALID_DATA;
        }
    } else {
        lnv_free(dec->alloc, imp, sizeof(*imp), LNV_ALIGNOF(DrLibsImpl_));
        return LNV_ERR_UNSUPPORTED;
    }

    dec->vtbl = &g_drlibs_vtbl_;
    dec->impl = imp;
    return LNV_OK;
}
