/*
 * Lunivect Media - Untrusted IVF & MP4 video/subtitle demuxer (T4-MED-02, ADR-0008, RFC-0019).
 * SPDX-License-Identifier: MIT
 *
 * Strictly bounded against untrusted/fuzzed containers:
 *   - Width/height 0 -> LNV_ERR_INVALID_DATA; > 8192 -> LNV_ERR_LIMIT_EXCEEDED
 *   - Container box depth <= 16, box scan count <= 4096
 *   - Tracks > LNV_MEDIA_MAX_TRACKS (64) -> keep first 64, set tracks_truncated = true
 *   - Single video packet > 32 MiB -> LNV_ERR_LIMIT_EXCEEDED
 */
#include "media_internal.h"
#include "lunivect/core/overflow.h"

#define LNV_VID_MAX_SAMPLES         524288u
#define LNV_VID_MAX_EXTRADATA_BYTES 65536u
#define LNV_VID_MAX_EDITS           64u

/* ==== Helper utilities ======================================================================= */

static int64_t lnv_add_sat_i64_(int64_t a, int64_t b)
{
    if (b > 0 && a > INT64_MAX - b) return INT64_MAX;
    if (b < 0 && a < INT64_MIN - b) return INT64_MIN;
    return a + b;
}

static int64_t lnv_muldiv_i64_(int64_t val, int64_t num, int64_t den)
{
    double v;
    if (den <= 0 || val == 0 || num == 0) return 0;
    if (val > 0 && num > 0 && (uint64_t)val <= (uint64_t)(INT64_MAX / num)) {
        return (val * num) / den;
    }
    v = ((double)val * (double)num) / (double)den;
    if (!(v < (double)INT64_MAX)) return INT64_MAX;
    if (!(v > (double)INT64_MIN)) return INT64_MIN;
    return (int64_t)v;
}

static int64_t lnv_vid_time_(int64_t t)
{
    const int64_t limit = LNV_MEDIA_TIME_LIMIT_NS;
    return t > limit ? limit : (t < -limit ? -limit : t);
}

static void lnv_vid_table_free_(const LnvAllocator *alloc, LnvMediaVideoSampleTable_ *tbl)
{
    if (tbl->samples != NULL) {
        lnv_free(alloc, tbl->samples, (size_t)tbl->cap * sizeof(LnvMediaVideoSample_), LNV_ALIGNOF(LnvMediaVideoSample_));
    }
    if (tbl->by_time != NULL) {
        lnv_free(alloc, tbl->by_time, (size_t)tbl->count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (tbl->extradata != NULL) lnv_free(alloc, tbl->extradata, (size_t)tbl->extradata_size, 1u);
    memset(tbl, 0, sizeof(*tbl));
}

/* Merge sort: the time it takes does not depend on what a damaged file says. Samples at the same time keep their order. */
static LnvResult lnv_vid_sort_by_time_(const LnvAllocator *alloc, LnvMediaVideoSampleTable_ *tbl)
{
    const LnvMediaVideoSample_ *smp = tbl->samples;
    const size_t bytes = (size_t)tbl->count * sizeof(uint32_t); /* no overflow: up to LNV_VID_MAX_SAMPLES */
    uint32_t *from, *to, *swap, i, run;
    bool sorted = true;
    from = (uint32_t *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(uint32_t));
    if (from == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < tbl->count; ++i) {
        from[i] = i;
        if (i > 0u && smp[i].pts_ns < smp[i - 1u].pts_ns) sorted = false;
    }
    if (!sorted) {
        to = (uint32_t *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(uint32_t));
        if (to == NULL) {
            lnv_free(alloc, from, bytes, LNV_ALIGNOF(uint32_t));
            return LNV_ERR_OUT_OF_MEMORY;
        }
        for (run = 1u; run < tbl->count; run *= 2u) {
            for (i = 0u; i < tbl->count; i += 2u * run) {
                uint32_t mid = i + run < tbl->count ? i + run : tbl->count;
                uint32_t end = mid + run < tbl->count ? mid + run : tbl->count;
                uint32_t a = i, b = mid, k;
                for (k = i; k < end; ++k) {
                    bool take_b = a >= mid || (b < end && smp[from[b]].pts_ns < smp[from[a]].pts_ns);
                    to[k] = take_b ? from[b++] : from[a++];
                }
            }
            swap = from;
            from = to;
            to = swap;
        }
        lnv_free(alloc, to, bytes, LNV_ALIGNOF(uint32_t));
    }
    tbl->by_time = from;
    return LNV_OK;
}

/* What is shown of the pictures if this is added to their times. False: nothing. */
static bool lnv_vid_find_shown_(LnvMediaVideoSampleTable_ *tbl, int64_t shift_ns, int64_t start_ns, int64_t end_ns)
{
    uint32_t i;
    int64_t first = INT64_MAX, last = INT64_MIN, over = INT64_MIN;
    for (i = 0u; i < tbl->count; ++i) {
        const LnvMediaVideoSample_ *smp = &tbl->samples[i];
        const int64_t t = lnv_vid_time_(smp->pts_ns + shift_ns);
        if (lnv_vid_behind_end_(t, end_ns)) continue;
        if (t < start_ns && !lnv_vid_shown_at_start_(t, smp->duration_ns, start_ns)) continue;
        if (t < first) first = t;
        if (t > last) last = t;
        if (t + smp->duration_ns > over) over = t + smp->duration_ns;
    }
    if (last == INT64_MIN) return false;
    tbl->shift_ns = shift_ns;
    tbl->start_ns = start_ns;
    tbl->end_ns = end_ns;
    tbl->first_pts_ns = first;
    tbl->last_pts_ns = last;
    tbl->shown_end_ns = end_ns > 0 && over > end_ns ? end_ns : (over > start_ns ? over : start_ns);
    return true;
}

/* The last step for a table: from the times of the track to those of the file. The edit list adds `shift_ns` to them
 * and shows what is from `start_ns` to `end_ns` (0: no end). An end before all pictures is damaged, and so is an edit
 * that shows none of them: then the whole track is played. */
static LnvResult lnv_vid_finish_table_(const LnvAllocator *alloc, LnvMediaVideoSampleTable_ *tbl, int64_t shift_ns,
                                       int64_t start_ns, int64_t end_ns)
{
    uint32_t i;
    LnvResult r;
    for (i = 0u; i < tbl->count; ++i) {
        LnvMediaVideoSample_ *smp = &tbl->samples[i];
        smp->pts_ns = lnv_vid_time_(smp->pts_ns);
        smp->dts_ns = lnv_vid_time_(smp->dts_ns);
        smp->duration_ns = lnv_vid_time_(smp->duration_ns);
    }
    r = lnv_vid_sort_by_time_(alloc, tbl);
    if (r != LNV_OK) return r;
    shift_ns = lnv_vid_time_(shift_ns);
    start_ns = lnv_vid_time_(start_ns);
    end_ns = lnv_vid_time_(end_ns);
    if (!lnv_vid_find_shown_(tbl, shift_ns, start_ns, end_ns) && !lnv_vid_find_shown_(tbl, shift_ns, start_ns, 0) &&
        !lnv_vid_find_shown_(tbl, 0, 0, 0)) {
        (void)lnv_vid_find_shown_(tbl, -tbl->samples[tbl->by_time[0]].pts_ns, 0, 0); /* now one of them is at 0 */
    }
    tbl->first_key = 0u;
    for (i = 0u; i < tbl->count; ++i) {
        LnvMediaVideoSample_ *smp = &tbl->samples[i];
        smp->pts_ns = lnv_vid_time_(smp->pts_ns + tbl->shift_ns);
        smp->dts_ns = lnv_vid_time_(smp->dts_ns + tbl->shift_ns);
        if (smp->is_keyframe && smp->pts_ns <= tbl->first_pts_ns) tbl->first_key = i;
    }
    return LNV_OK;
}

static LnvResult lnv_vid_validate_dims_(LnvContext *ctx, uint32_t w, uint32_t h)
{
    const uint64_t max_pixels = (uint64_t)LNV_MEDIA_MAX_VIDEO_WIDTH * 4320ull; /* 8K UHD (8192x4320 / 4320x8192) */
    if (w == 0u || h == 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                "media: invalid video dimensions %ux%u", (unsigned)w, (unsigned)h);
    }
    if (w > LNV_MEDIA_MAX_VIDEO_WIDTH || h > LNV_MEDIA_MAX_VIDEO_HEIGHT ||
        (uint64_t)w * (uint64_t)h > max_pixels) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "media: video dimensions %ux%u exceed 8K UHD limit (%ux%u, max %llu pixels)",
                                (unsigned)w, (unsigned)h,
                                (unsigned)LNV_MEDIA_MAX_VIDEO_WIDTH, (unsigned)LNV_MEDIA_MAX_VIDEO_HEIGHT,
                                (unsigned long long)max_pixels);
    }
    return LNV_OK;
}

static void lnv_vid_fill_default_colorspace_(LnvYuvColorSpace *cs, LnvColorPrimaries primaries, uint32_t w, uint32_t h)
{
    if (cs->matrix == LNV_COLOR_MATRIX_UNKNOWN) {
        cs->matrix = lnv_media_guess_matrix_(cs->transfer, primaries, w, h);
        cs->matrix_inferred = true;
    }
    if (cs->range == LNV_COLOR_RANGE_UNKNOWN) {
        cs->range = LNV_COLOR_RANGE_LIMITED;
        cs->range_inferred = true;
    }
    if (cs->transfer == LNV_COLOR_TRANSFER_UNKNOWN) {
        cs->transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
    }
}

static void lnv_vid_cicp_to_colorspace_(uint16_t transfer, uint16_t matrix, bool full_range,
                                        LnvYuvColorSpace *out)
{
    memset(out, 0, sizeof(*out));
    if (matrix == 1u) {
        out->matrix = LNV_COLOR_MATRIX_BT709;
    } else if (matrix == 5u || matrix == 6u) {
        out->matrix = LNV_COLOR_MATRIX_BT601;
    } else if (matrix == 9u) {
        out->matrix = LNV_COLOR_MATRIX_BT2020_NCL;
    } else {
        out->matrix = LNV_COLOR_MATRIX_UNKNOWN;
    }

    if (transfer == 16u) {
        out->transfer = LNV_COLOR_TRANSFER_PQ;
    } else if (transfer == 18u) {
        out->transfer = LNV_COLOR_TRANSFER_HLG;
    } else if (transfer == 1u || transfer == 6u || transfer == 13u || transfer == 14u || transfer == 15u) {
        out->transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
    } else {
        out->transfer = LNV_COLOR_TRANSFER_UNKNOWN;
    }

    out->range = full_range ? LNV_COLOR_RANGE_FULL : LNV_COLOR_RANGE_LIMITED;
}

static LnvMediaBackendLayer lnv_vid_resolve_layer_(LnvMediaCodec codec)
{
    if (codec == LNV_MEDIA_CODEC_AV1) {
#if defined(LNV_MEDIA_HAS_AV1)
        return LNV_MEDIA_LAYER_BUILTIN_DAV1D;
#elif defined(LNV_MEDIA_HAS_PLATFORM) && (defined(_WIN32) || defined(__APPLE__) || defined(__ANDROID__))
        return LNV_MEDIA_LAYER_PLATFORM;
#elif defined(LNV_MEDIA_HAS_FFMPEG)
        return LNV_MEDIA_LAYER_EXTERNAL_FFMPEG;
#else
        return LNV_MEDIA_LAYER_NONE;
#endif
    }
#if defined(LNV_MEDIA_HAS_PLATFORM) && (defined(_WIN32) || defined(__APPLE__) || defined(__ANDROID__))
    if (codec == LNV_MEDIA_CODEC_H264 || codec == LNV_MEDIA_CODEC_HEVC ||
        codec == LNV_MEDIA_CODEC_VP9 || codec == LNV_MEDIA_CODEC_VP8) {
        return LNV_MEDIA_LAYER_PLATFORM;
    }
#endif
#if defined(LNV_MEDIA_HAS_FFMPEG)
    if (codec == LNV_MEDIA_CODEC_H264 || codec == LNV_MEDIA_CODEC_HEVC ||
        codec == LNV_MEDIA_CODEC_VP9 || codec == LNV_MEDIA_CODEC_VP8) {
        return LNV_MEDIA_LAYER_EXTERNAL_FFMPEG;
    }
#endif
    return LNV_MEDIA_LAYER_NONE;
}

void lnv_media_video_demux_free_(LnvMediaSource *src)
{
    uint32_t i;
    if (src == NULL) return;
    if (src->video_tables != NULL) {
        for (i = 0u; i < src->video_track_count; ++i) {
            lnv_vid_table_free_(src->alloc, &src->video_tables[i]);
        }
        lnv_free(src->alloc, src->video_tables,
                 (size_t)src->video_track_count * sizeof(LnvMediaVideoSampleTable_),
                 LNV_ALIGNOF(LnvMediaVideoSampleTable_));
        src->video_tables = NULL;
    }
    if (src->video_tracks != NULL) {
        lnv_free(src->alloc, src->video_tracks,
                 (size_t)src->video_track_count * sizeof(LnvMediaVideoTrackInfo),
                 LNV_ALIGNOF(LnvMediaVideoTrackInfo));
        src->video_tracks = NULL;
    }
    if (src->subtitle_tracks != NULL) {
        lnv_free(src->alloc, src->subtitle_tracks,
                 (size_t)src->subtitle_track_count * sizeof(LnvMediaSubtitleTrackRef),
                 LNV_ALIGNOF(LnvMediaSubtitleTrackRef));
        src->subtitle_tracks = NULL;
    }
    src->video_track_count = 0u;
    src->subtitle_track_count = 0u;
}

static bool lnv_vid_table_push_(const LnvAllocator *alloc, LnvMediaVideoSampleTable_ *tbl,
                                const LnvMediaVideoSample_ *s)
{
    if (tbl->count >= LNV_VID_MAX_SAMPLES) return false;
    if (tbl->count == tbl->cap) {
        uint32_t nc = tbl->cap == 0u ? 64u : tbl->cap * 2u;
        size_t ob = (size_t)tbl->cap * sizeof(LnvMediaVideoSample_);
        size_t nb = 0u;
        LnvMediaVideoSample_ *grown;
        if (nc > LNV_VID_MAX_SAMPLES) nc = LNV_VID_MAX_SAMPLES;
        if (nc <= tbl->cap || lnv_mul_overflow_size((size_t)nc, sizeof(LnvMediaVideoSample_), &nb)) {
            return false;
        }
        grown = (LnvMediaVideoSample_ *)lnv_realloc(alloc, tbl->samples, ob, nb, LNV_ALIGNOF(LnvMediaVideoSample_));
        if (grown == NULL) return false;
        tbl->samples = grown;
        tbl->cap = nc;
    }
    tbl->samples[tbl->count++] = *s;
    return true;
}

/* ==== AV1 OBU keyframe & sequence-header quick inspector ===================================== */

static bool lnv_av1_read_leb128_(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out_val)
{
    uint64_t val = 0u;
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        uint8_t byte;
        if (*pos >= len) return false;
        byte = buf[(*pos)++];
        val |= ((uint64_t)(byte & 0x7Fu)) << (i * 7u);
        if ((byte & 0x80u) == 0u) {
            *out_val = val;
            return true;
        }
    }
    return false;
}

/* Scan the leading bytes of an AV1 temporal unit for OBU_SEQUENCE_HEADER (1) or KEY_FRAME (frame_type == 0). */
static bool lnv_av1_packet_is_keyframe_(const uint8_t *buf, size_t len)
{
    size_t pos = 0u;
    uint32_t obus = 0u;
    while (pos < len && obus < 16u) {
        uint8_t hdr = buf[pos++];
        uint8_t obu_type = (hdr >> 3) & 0x0Fu;
        bool has_ext = ((hdr >> 2) & 1u) != 0u;
        bool has_size = ((hdr >> 1) & 1u) != 0u;
        uint64_t obu_sz = 0u;
        obus++;
        if ((hdr & 0x80u) != 0u) break; /* forbidden bit */
        if (has_ext) {
            if (pos >= len) break;
            pos++;
        }
        if (has_size) {
            if (!lnv_av1_read_leb128_(buf, len, &pos, &obu_sz)) break;
        } else {
            obu_sz = (uint64_t)(len - pos);
        }
        if (obu_type == 1u) {
            /* OBU_SEQUENCE_HEADER present -> random access point / keyframe */
            return true;
        }
        if ((obu_type == 3u || obu_type == 6u) && pos < len) {
            /* OBU_FRAME_HEADER or OBU_FRAME (uncompressed header when reduced_still_picture_header == 0) */
            uint8_t b0 = buf[pos];
            bool show_existing = (b0 & 0x80u) != 0u;
            uint8_t frame_type = (b0 >> 5) & 0x03u;
            if (!show_existing && frame_type == 0u) return true;
        }
        if (obu_sz > (uint64_t)(len - pos)) break;
        pos += (size_t)obu_sz;
    }
    return false;
}

/* ==== IVF Demuxer (DKIF) ===================================================================== */

LnvResult lnv_media_ivf_probe_(LnvMediaSource *src)
{
    uint8_t hdr[32];
    uint16_t version, hdr_size, width, height;
    uint32_t rate, scale;
    LnvMediaCodec codec = LNV_MEDIA_CODEC_UNKNOWN;
    int64_t fsz;
    uint64_t pos;
    LnvMediaVideoTrackInfo *vt = NULL;
    LnvMediaVideoSampleTable_ *tbl = NULL;
    LnvResult r;

    if (!src->reader.is_seekable) {
        return lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED, "media: IVF video requires a seekable source");
    }
    fsz = lnv_mr_size_(&src->reader);
    if (fsz < 32) {
        return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: truncated IVF header");
    }
    if (lnv_mr_seek_(&src->reader, 0, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(&src->reader, hdr, 32u)) {
        return LNV_ERR_IO;
    }
    if (memcmp(hdr, "DKIF", 4) != 0) {
        return LNV_ERR_INVALID_DATA;
    }
    version  = lnv_media_rd_u16le_(hdr + 4);
    hdr_size = lnv_media_rd_u16le_(hdr + 6);
    width    = lnv_media_rd_u16le_(hdr + 12);
    height   = lnv_media_rd_u16le_(hdr + 14);
    rate     = lnv_media_rd_u32le_(hdr + 16);
    scale    = lnv_media_rd_u32le_(hdr + 20);

    if (version != 0u || hdr_size < 32u || hdr_size > 4096u || (int64_t)hdr_size > fsz) {
        return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: invalid IVF header version/size");
    }
    if (memcmp(hdr + 8, "AV01", 4) == 0) codec = LNV_MEDIA_CODEC_AV1;
    else if (memcmp(hdr + 8, "VP90", 4) == 0) codec = LNV_MEDIA_CODEC_VP9;
    else if (memcmp(hdr + 8, "VP80", 4) == 0) codec = LNV_MEDIA_CODEC_VP8;
    else {
        return lnv_context_fail(src->ctx, LNV_ERR_UNSUPPORTED, "media: unsupported IVF codec fourcc");
    }

    r = lnv_vid_validate_dims_(src->ctx, width, height);
    if (r != LNV_OK) return r;
    if (rate == 0u || scale == 0u) {
        return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: invalid IVF timebase %u/%u",
                                (unsigned)rate, (unsigned)scale);
    }

    vt = (LnvMediaVideoTrackInfo *)lnv_alloc(src->alloc, sizeof(*vt), LNV_ALIGNOF(LnvMediaVideoTrackInfo));
    tbl = (LnvMediaVideoSampleTable_ *)lnv_alloc(src->alloc, sizeof(*tbl), LNV_ALIGNOF(LnvMediaVideoSampleTable_));
    if (vt == NULL || tbl == NULL) {
        if (vt != NULL) lnv_free(src->alloc, vt, sizeof(*vt), LNV_ALIGNOF(LnvMediaVideoTrackInfo));
        if (tbl != NULL) lnv_free(src->alloc, tbl, sizeof(*tbl), LNV_ALIGNOF(LnvMediaVideoSampleTable_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(vt, 0, sizeof(*vt));
    memset(tbl, 0, sizeof(*tbl));
    tbl->is_ivf = true;

    src->video_tracks = vt;
    src->video_tables = tbl;
    src->video_track_count = 1u;
    snprintf(src->container_name, sizeof(src->container_name), "%s", "ivf");

    pos = hdr_size;
    while (pos + 12ULL <= (uint64_t)fsz) {
        uint8_t fhdr[12];
        uint32_t pkt_sz;
        uint64_t pts_ticks;
        uint8_t probe_bytes[64];
        size_t probe_n;
        LnvMediaVideoSample_ smp;

        if (lnv_mr_seek_(&src->reader, (int64_t)pos, LNV_MEDIA_SEEK_SET) < 0) {
            return LNV_ERR_IO;
        }
        if (!lnv_mr_read_exact_(&src->reader, fhdr, 12u)) break;
        pkt_sz = lnv_media_rd_u32le_(fhdr);
        pts_ticks = lnv_media_rd_u64le_(fhdr + 4);
        if (pkt_sz > LNV_MEDIA_MAX_VIDEO_PACKET_BYTES) {
            return lnv_context_fail(src->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "media: IVF frame packet %u bytes exceeds 32 MiB limit", (unsigned)pkt_sz);
        }
        if (pkt_sz == 0u || pos + 12ULL + (uint64_t)pkt_sz > (uint64_t)fsz) {
            return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: truncated or empty IVF frame packet");
        }
        probe_n = pkt_sz < sizeof(probe_bytes) ? (size_t)pkt_sz : sizeof(probe_bytes);
        if (!lnv_mr_read_exact_(&src->reader, probe_bytes, probe_n)) {
            return LNV_ERR_IO;
        }

        memset(&smp, 0, sizeof(smp));
        smp.offset = pos + 12ULL;
        smp.size = pkt_sz;
        smp.pts_ns = lnv_muldiv_i64_((int64_t)(pts_ticks & 0x7FFFFFFFFFFFFFFFULL),
                                     (int64_t)scale * 1000000000LL, (int64_t)rate);
        smp.dts_ns = smp.pts_ns;
        smp.duration_ns = lnv_muldiv_i64_(1, (int64_t)scale * 1000000000LL, (int64_t)rate);
        if (codec == LNV_MEDIA_CODEC_AV1) {
            smp.is_keyframe = (tbl->count == 0u) || lnv_av1_packet_is_keyframe_(probe_bytes, probe_n);
        } else {
            smp.is_keyframe = (tbl->count == 0u);
        }
        if (!lnv_vid_table_push_(src->alloc, tbl, &smp)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        pos += 12ULL + (uint64_t)pkt_sz;
    }

    if (tbl->count == 0u) {
        return lnv_context_fail(src->ctx, LNV_ERR_INVALID_DATA, "media: IVF file contains zero frames");
    }

    /* Refine per-sample durations from adjacent PTS deltas when monotonic. */
    {
        uint32_t i;
        for (i = 0u; i + 1u < tbl->count; ++i) {
            if (tbl->samples[i + 1u].pts_ns > tbl->samples[i].pts_ns && tbl->samples[i].pts_ns >= 0) {
                tbl->samples[i].duration_ns = tbl->samples[i + 1u].pts_ns - tbl->samples[i].pts_ns;
            }
        }
    }

    r = lnv_vid_finish_table_(src->alloc, tbl, 0, 0, 0);
    if (r != LNV_OK) return r;

    vt->track_index = 0u;
    vt->kind = LNV_MEDIA_TRACK_VIDEO;
    vt->codec = codec;
    vt->backend_layer = lnv_vid_resolve_layer_(codec);
    vt->width = width;
    vt->height = height;
    vt->display_width = width;
    vt->display_height = height;
    vt->bit_depth = 8u;
    vt->native_layout = LNV_YUV_LAYOUT_I420;
    lnv_vid_fill_default_colorspace_(&vt->color_space, LNV_COLOR_PRIMARIES_UNKNOWN, width, height);
    vt->fps_num = rate;
    vt->fps_den = scale;
    vt->frame_count = tbl->count;
    vt->duration_ns = lnv_add_sat_i64_(tbl->samples[tbl->count - 1u].pts_ns,
                                       tbl->samples[tbl->count - 1u].duration_ns);
    vt->is_seekable = true;
    snprintf(vt->container_name, sizeof(vt->container_name), "%s", "ivf");
    return LNV_OK;
}

/* ==== MP4 Multi-Track Video & Subtitle Demuxer =============================================== */

typedef struct Mp4SttsEntry_ { uint32_t count; uint32_t delta; } Mp4SttsEntry_;
typedef struct Mp4CttsEntry_ { uint32_t count; int32_t  offset; } Mp4CttsEntry_;
typedef struct Mp4StscEntry_ { uint32_t first_chunk; uint32_t samples_per_chunk; } Mp4StscEntry_;

typedef struct Mp4TrackBuild_ {
    uint32_t handler_fourcc;
    uint32_t timescale;
    uint64_t duration_ticks;
    char     language[16];

    LnvMediaMp4Edit_ edit;
    int64_t          edts_at; /* where the type of that box is */

    /* Video stsd fields */
    LnvMediaCodec     video_codec;
    uint32_t          width;
    uint32_t          height;
    uint32_t          pasp_h;
    uint32_t          pasp_v;
    uint32_t          bit_depth;
    LnvYuvPixelLayout native_layout;
    bool              has_colr;
    LnvYuvColorSpace  color_space;
    LnvMediaVideoLight_ light;

    /* Subtitle stsd fields */
    LnvMediaCodec     sub_codec;

    /* Sample table boxes */
    Mp4SttsEntry_ *stts;
    uint32_t       stts_count;
    Mp4CttsEntry_ *ctts;
    uint32_t       ctts_count;
    Mp4StscEntry_ *stsc;
    uint32_t       stsc_count;
    uint32_t       stsz_fixed_size;
    uint32_t       stsz_sample_count;
    uint32_t      *stsz_sizes;
    uint64_t      *chunk_offsets;
    uint32_t       chunk_count;
    uint32_t      *stss;
    uint32_t       stss_count;
    bool           has_stss;
    uint8_t       *extradata;
    uint32_t       extradata_size;
    int64_t        stbl_start;
    int64_t        stbl_end;
} Mp4TrackBuild_;

static void mp4_tb_free_(const LnvAllocator *alloc, Mp4TrackBuild_ *tb)
{
    if (tb->stts != NULL) lnv_free(alloc, tb->stts, (size_t)tb->stts_count * sizeof(Mp4SttsEntry_), LNV_ALIGNOF(Mp4SttsEntry_));
    if (tb->ctts != NULL) lnv_free(alloc, tb->ctts, (size_t)tb->ctts_count * sizeof(Mp4CttsEntry_), LNV_ALIGNOF(Mp4CttsEntry_));
    if (tb->stsc != NULL) lnv_free(alloc, tb->stsc, (size_t)tb->stsc_count * sizeof(Mp4StscEntry_), LNV_ALIGNOF(Mp4StscEntry_));
    if (tb->stsz_sizes != NULL) lnv_free(alloc, tb->stsz_sizes, (size_t)tb->stsz_sample_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (tb->chunk_offsets != NULL) lnv_free(alloc, tb->chunk_offsets, (size_t)tb->chunk_count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (tb->stss != NULL) lnv_free(alloc, tb->stss, (size_t)tb->stss_count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (tb->extradata != NULL) lnv_free(alloc, tb->extradata, (size_t)tb->extradata_size, 1u);
    memset(tb, 0, sizeof(*tb));
}

static bool mp4_read_box_hdr_(LnvMediaReader_ *r, int64_t pos, int64_t end,
                              uint32_t *out_type, int64_t *out_payload, int64_t *out_next)
{
    uint8_t h[16];
    uint32_t sz32;
    uint64_t sz64;
    int64_t hlen = 8;
    if (pos < 0 || pos + 8 > end) return false;
    if (lnv_mr_seek_(r, pos, LNV_MEDIA_SEEK_SET) < 0) return false;
    if (!lnv_mr_read_exact_(r, h, 8u)) return false;
    sz32 = lnv_media_rd_u32be_(h);
    *out_type = lnv_media_rd_u32be_(h + 4);
    if (sz32 == 1u) {
        if (pos + 16 > end || !lnv_mr_read_exact_(r, h + 8, 8u)) return false;
        sz64 = lnv_media_rd_u64be_(h + 8);
        hlen = 16;
        if (sz64 < 16ULL || sz64 > (uint64_t)(end - pos)) return false;
    } else if (sz32 == 0u) {
        sz64 = (uint64_t)(end - pos);
    } else {
        if (sz32 < 8u || (int64_t)sz32 > end - pos) return false;
        sz64 = sz32;
    }
    *out_payload = pos + hlen;
    *out_next = pos + (int64_t)sz64;
    return true;
}

#define MP4_FCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

/* The bits of an H.264 sequence header, without the bytes that keep it from looking like a start code. */
typedef struct H264Bits_ {
    const uint8_t *p;
    size_t         size;
    size_t         at;     /* in bits */
    bool           failed; /* there are no more */
} H264Bits_;

static uint32_t h264_u_(H264Bits_ *b, uint32_t count)
{
    uint32_t v = 0u;
    while (count-- > 0u) {
        size_t i = b->at >> 3;
        if ((b->at & 7u) == 0u && i >= 2u && i < b->size && b->p[i] == 3u && b->p[i - 1u] == 0u && b->p[i - 2u] == 0u) {
            b->at += 8u;
            i++;
        }
        if (i >= b->size) {
            b->failed = true;
            return 0u;
        }
        v = (v << 1) | ((uint32_t)(b->p[i] >> (7u - (b->at & 7u))) & 1u);
        b->at++;
    }
    return v;
}

static uint32_t h264_ue_(H264Bits_ *b)
{
    uint32_t zeros = 0u;
    while (zeros < 32u && !b->failed && h264_u_(b, 1u) == 0u) zeros++;
    if (zeros == 32u || b->failed) {
        b->failed = true;
        return 0u;
    }
    return (1u << zeros) - 1u + h264_u_(b, zeros);
}

static void h264_skip_scaling_(H264Bits_ *b, uint32_t count)
{
    uint32_t last = 8u, i;
    for (i = 0u; i < count && last != 0u && !b->failed; ++i) { /* once it is 0, nothing more is stored */
        const uint32_t k = h264_ue_(b); /* the difference to the last one; k = 2n - 1 is n, and k = 2n is -n */
        const uint32_t d = (k & 1u) != 0u ? (k >> 1) + 1u : 0u - (k >> 1);
        last = (last + d) & 255u;
    }
}

static void h264_skip_hrd_(H264Bits_ *b)
{
    uint32_t n = h264_ue_(b) + 1u;
    (void)h264_u_(b, 8u);
    for (; n > 0u && !b->failed; --n) {
        (void)h264_ue_(b);
        (void)h264_ue_(b);
        (void)h264_u_(b, 1u);
    }
    (void)h264_u_(b, 20u);
}

/* ITU-T H.264, 7.3.2.1.1 and E.1.1: the larger one of max_num_ref_frames and max_dec_frame_buffering. 0: it is broken. */
static uint32_t h264_sps_kept_(const uint8_t *sps, size_t size)
{
    H264Bits_ b;
    uint32_t profile, kind, refs, i;
    bool hrd;
    memset(&b, 0, sizeof(b));
    b.p = sps;
    b.size = size;
    (void)h264_u_(&b, 8u);
    profile = h264_u_(&b, 8u);
    (void)h264_u_(&b, 16u);
    (void)h264_ue_(&b);
    if (profile == 100u || profile == 110u || profile == 122u || profile == 244u || profile == 44u || profile == 83u ||
        profile == 86u || profile == 118u || profile == 128u || profile == 138u || profile == 139u || profile == 134u || profile == 135u) {
        const uint32_t chroma = h264_ue_(&b);
        if (chroma == 3u) (void)h264_u_(&b, 1u);
        (void)h264_ue_(&b);
        (void)h264_ue_(&b);
        (void)h264_u_(&b, 1u);
        if (h264_u_(&b, 1u) != 0u) {
            for (i = 0u; i < (chroma == 3u ? 12u : 8u); ++i) {
                if (h264_u_(&b, 1u) != 0u) h264_skip_scaling_(&b, i < 6u ? 16u : 64u);
            }
        }
    }
    (void)h264_ue_(&b);
    kind = h264_ue_(&b); /* how the order of the pictures is stored */
    if (kind == 0u) (void)h264_ue_(&b);
    if (kind == 1u) {
        (void)h264_u_(&b, 1u);
        (void)h264_ue_(&b);
        (void)h264_ue_(&b);
        for (i = h264_ue_(&b); i > 0u && !b.failed; --i) (void)h264_ue_(&b);
    }
    refs = h264_ue_(&b);
    if (b.failed || refs > 16u) return 0u;
    if (refs == 0u) refs = 1u;

    /* What follows may be missing, or cut off by a careless writer: then that is all. */
    (void)h264_u_(&b, 1u);
    (void)h264_ue_(&b);
    (void)h264_ue_(&b);
    if (h264_u_(&b, 1u) == 0u) (void)h264_u_(&b, 1u);
    (void)h264_u_(&b, 1u);
    if (h264_u_(&b, 1u) != 0u) for (i = 0u; i < 4u; ++i) (void)h264_ue_(&b);
    if (h264_u_(&b, 1u) == 0u) return refs;
    if (h264_u_(&b, 1u) != 0u && h264_u_(&b, 8u) == 255u) (void)h264_u_(&b, 32u);
    if (h264_u_(&b, 1u) != 0u) (void)h264_u_(&b, 1u);
    if (h264_u_(&b, 1u) != 0u) {
        (void)h264_u_(&b, 4u);
        if (h264_u_(&b, 1u) != 0u) (void)h264_u_(&b, 24u);
    }
    if (h264_u_(&b, 1u) != 0u) {
        (void)h264_ue_(&b);
        (void)h264_ue_(&b);
    }
    if (h264_u_(&b, 1u) != 0u) {
        (void)h264_u_(&b, 32u);
        (void)h264_u_(&b, 32u);
        (void)h264_u_(&b, 1u);
    }
    hrd = false;
    for (i = 0u; i < 2u; ++i) {
        if (h264_u_(&b, 1u) == 0u) continue;
        h264_skip_hrd_(&b);
        hrd = true;
    }
    if (hrd) (void)h264_u_(&b, 1u);
    (void)h264_u_(&b, 1u);
    if (h264_u_(&b, 1u) == 0u) return refs;
    (void)h264_u_(&b, 1u);
    for (i = 0u; i < 5u; ++i) (void)h264_ue_(&b);
    i = h264_ue_(&b);
    return !b.failed && i > refs && i <= 16u ? i : refs;
}

uint32_t lnv_media_h264_kept_pictures_(const uint8_t *avcc, size_t size)
{
    uint32_t most = 0u, n, count;
    size_t at = 6u;
    if (avcc == NULL || size < 6u) return 0u;
    count = avcc[5] & 31u;
    for (n = 0u; n < count; ++n) {
        size_t bytes;
        uint32_t kept;
        if (size - at < 2u) return 0u;
        bytes = ((size_t)avcc[at] << 8) | avcc[at + 1u];
        at += 2u;
        if (size - at < bytes) return 0u;
        kept = h264_sps_kept_(avcc + at, bytes);
        if (kept == 0u) return 0u;
        if (kept > most) most = kept;
        at += bytes;
    }
    return most;
}

static LnvResult mp4_parse_stsd_(const LnvAllocator *alloc, LnvMediaReader_ *r,
                                 int64_t start, int64_t end, Mp4TrackBuild_ *tb)
{
    uint8_t hdr[8];
    uint32_t entry_count, e;
    int64_t pos;
    if (end - start < 8) return LNV_OK;
    if (lnv_mr_seek_(r, start, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(r, hdr, 8u)) return LNV_OK;
    entry_count = lnv_media_rd_u32be_(hdr + 4);
    if (entry_count > 16u) entry_count = 16u;
    pos = start + 8;
    for (e = 0u; e < entry_count && pos + 8 <= end; ++e) {
        uint32_t fcc = 0u;
        int64_t payload = 0, next = 0;
        if (!mp4_read_box_hdr_(r, pos, end, &fcc, &payload, &next)) break;

        if (tb->handler_fourcc == MP4_FCC('v','i','d','e') && tb->video_codec == LNV_MEDIA_CODEC_UNKNOWN) {
            LnvMediaCodec vc = LNV_MEDIA_CODEC_UNKNOWN;
            if (fcc == MP4_FCC('a','v','0','1')) vc = LNV_MEDIA_CODEC_AV1;
            else if (fcc == MP4_FCC('a','v','c','1') || fcc == MP4_FCC('a','v','c','3')) vc = LNV_MEDIA_CODEC_H264;
            else if (fcc == MP4_FCC('h','v','c','1') || fcc == MP4_FCC('h','e','v','1')) vc = LNV_MEDIA_CODEC_HEVC;
            else if (fcc == MP4_FCC('v','p','0','9')) vc = LNV_MEDIA_CODEC_VP9;
            else if (fcc == MP4_FCC('v','p','0','8')) vc = LNV_MEDIA_CODEC_VP8;

            if (vc != LNV_MEDIA_CODEC_UNKNOWN && next - payload >= 78) {
                uint8_t vse[78];
                if (lnv_mr_seek_(r, payload, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, vse, 78u)) {
                    int64_t cpos = payload + 78;
                    uint32_t cboxes = 0u;
                    tb->video_codec = vc;
                    tb->width = lnv_media_rd_u16be_(vse + 24);
                    tb->height = lnv_media_rd_u16be_(vse + 26);
                    tb->bit_depth = 8u;
                    tb->native_layout = (vc == LNV_MEDIA_CODEC_AV1) ? LNV_YUV_LAYOUT_I420 : LNV_YUV_LAYOUT_NV12;
                    while (cpos + 8 <= next && cboxes < 64u) {
                        uint32_t cfcc = 0u;
                        int64_t cpay = 0, cnext = 0;
                        cboxes++;
                        if (!mp4_read_box_hdr_(r, cpos, next, &cfcc, &cpay, &cnext)) break;
                        if (cfcc == MP4_FCC('c','o','l','r') && cnext - cpay >= 11) {
                            uint8_t cb[11];
                            if (lnv_mr_seek_(r, cpay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, cb, 11u)) {
                                if (memcmp(cb, "nclx", 4) == 0) {
                                    uint16_t trc = lnv_media_rd_u16be_(cb + 6);
                                    uint16_t mat = lnv_media_rd_u16be_(cb + 8);
                                    bool full = (cb[10] & 0x80u) != 0u;
                                    lnv_vid_cicp_to_colorspace_(trc, mat, full, &tb->color_space);
                                    tb->light.primaries = lnv_media_primaries_from_cicp_(lnv_media_rd_u16be_(cb + 4));
                                    tb->has_colr = true;
                                }
                            }
                        } else if (cfcc == MP4_FCC('m','d','c','v') && cnext - cpay == 24) {
                            /* SMPTE ST 2086: three primaries and the white (x, y), then the light in 0.0001 cd/m2. */
                            uint8_t mb[24];
                            if (lnv_mr_seek_(r, cpay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, mb, 24u)) {
                                tb->light.hdr.mastering_max_nits = (float)lnv_media_rd_u32be_(mb + 16) / 10000.0f;
                            }
                        } else if (cfcc == MP4_FCC('c','l','l','i') && cnext - cpay == 4) {
                            uint8_t lb[4];
                            if (lnv_mr_seek_(r, cpay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, lb, 4u)) {
                                tb->light.hdr.max_content_nits = (float)lnv_media_rd_u16be_(lb);
                            }
                        } else if (cfcc == MP4_FCC('p','a','s','p') && cnext - cpay >= 8) {
                            uint8_t pb[8];
                            if (lnv_mr_seek_(r, cpay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, pb, 8u)) {
                                tb->pasp_h = lnv_media_rd_u32be_(pb);
                                tb->pasp_v = lnv_media_rd_u32be_(pb + 4);
                            }
                        } else if (cfcc == MP4_FCC('a','v','1','C') && cnext - cpay >= 4) {
                            uint8_t ab[4];
                            if (lnv_mr_seek_(r, cpay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, ab, 4u)) {
                                bool high_bd = (ab[2] & 0x40u) != 0u;
                                bool sub_x = (ab[2] & 0x08u) != 0u;
                                bool sub_y = (ab[2] & 0x04u) != 0u;
                                tb->bit_depth = high_bd ? 10u : 8u;
                                if (high_bd) tb->native_layout = LNV_YUV_LAYOUT_I420_10LE;
                                else if (!sub_x && !sub_y) tb->native_layout = LNV_YUV_LAYOUT_I444;
                                else if (sub_x && !sub_y) tb->native_layout = LNV_YUV_LAYOUT_I422;
                                else tb->native_layout = LNV_YUV_LAYOUT_I420;
                            }
                        } else if ((cfcc == MP4_FCC('a','v','c','C') || cfcc == MP4_FCC('h','v','c','C')) &&
                                   tb->extradata == NULL && cnext > cpay &&
                                   (uint64_t)(cnext - cpay) <= LNV_VID_MAX_EXTRADATA_BYTES) {
                            /* Capture H.264/HEVC decoder configuration record (KI-139) so FFmpeg
                             * receives SPS/PPS/VPS extradata via avcodec_parameters_to_context. */
                            uint32_t esz = (uint32_t)(cnext - cpay);
                            uint8_t *ebuf = (uint8_t *)lnv_alloc(alloc, (size_t)esz, 1u);
                            if (ebuf == NULL) return LNV_ERR_OUT_OF_MEMORY;
                            if (lnv_mr_seek_(r, cpay, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(r, ebuf, esz)) {
                                lnv_free(alloc, ebuf, (size_t)esz, 1u);
                                return LNV_ERR_INVALID_DATA;
                            }
                            tb->extradata = ebuf;
                            tb->extradata_size = esz;
                            if (cfcc == MP4_FCC('h','v','c','C') && esz >= 19u && (ebuf[17] & 7u) == 2u) {   /* 2 more than 8 bits */
                                tb->bit_depth = 10u;
                                tb->native_layout = LNV_YUV_LAYOUT_P010;
                            }
                        }
                        cpos = cnext;
                    }
                }
            }
        } else if (tb->handler_fourcc == MP4_FCC('s','b','t','l') ||
                   tb->handler_fourcc == MP4_FCC('t','e','x','t') ||
                   tb->handler_fourcc == MP4_FCC('s','u','b','t')) {
            if (fcc == MP4_FCC('w','v','t','t')) tb->sub_codec = LNV_MEDIA_CODEC_WEBVTT;
            else tb->sub_codec = LNV_MEDIA_CODEC_UNKNOWN;
        }
        pos = next;
    }
    return LNV_OK;
}

static LnvResult mp4_parse_stbl_(const LnvAllocator *alloc, LnvMediaReader_ *r, int64_t start, int64_t end,
                                 Mp4TrackBuild_ *tb, uint32_t *box_count)
{
    const bool is_video = tb->handler_fourcc == MP4_FCC('v','i','d','e');
    const bool is_sub = tb->handler_fourcc == MP4_FCC('s','b','t','l') ||
                        tb->handler_fourcc == MP4_FCC('t','e','x','t') ||
                        tb->handler_fourcc == MP4_FCC('s','u','b','t');
    int64_t pos = start;
    while (pos + 8 <= end && *box_count < LNV_MEDIA_MAX_BOX_SCAN) {
        uint32_t fcc = 0u;
        int64_t pay = 0, next = 0;
        (*box_count)++;
        if (!mp4_read_box_hdr_(r, pos, end, &fcc, &pay, &next)) break;

        if (fcc == MP4_FCC('s','t','s','d')) {
            if (is_video || is_sub) {
                LnvResult sr = mp4_parse_stsd_(alloc, r, pay, next, tb);
                if (sr != LNV_OK) return sr;
            }
        } else if (fcc == MP4_FCC('s','t','t','s') && next - pay >= 8 && tb->stts == NULL) {
            uint8_t h[8];
            uint32_t n, i;
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, h, 8u)) {
                n = lnv_media_rd_u32be_(h + 4);
                if (n > 0u && n <= LNV_VID_MAX_SAMPLES && (int64_t)n * 8 <= next - (pay + 8)) {
                    tb->stts = (Mp4SttsEntry_ *)lnv_alloc(alloc, (size_t)n * sizeof(Mp4SttsEntry_), LNV_ALIGNOF(Mp4SttsEntry_));
                    if (tb->stts == NULL) return LNV_ERR_OUT_OF_MEMORY;
                    tb->stts_count = n;
                    for (i = 0u; i < n; ++i) {
                        uint8_t e[8];
                        if (!lnv_mr_read_exact_(r, e, 8u)) return LNV_ERR_INVALID_DATA;
                        tb->stts[i].count = lnv_media_rd_u32be_(e);
                        tb->stts[i].delta = lnv_media_rd_u32be_(e + 4);
                    }
                }
            }
        } else if (!is_video) {
            /* Non-video tracks only need stts (and stsd for subtitle codecs), not video sample tables. */
        } else if (fcc == MP4_FCC('c','t','t','s') && next - pay >= 8 && tb->ctts == NULL) {
            uint8_t h[8];
            uint32_t n, i;
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, h, 8u)) {
                n = lnv_media_rd_u32be_(h + 4);
                if (n > 0u && n <= LNV_VID_MAX_SAMPLES && (int64_t)n * 8 <= next - (pay + 8)) {
                    tb->ctts = (Mp4CttsEntry_ *)lnv_alloc(alloc, (size_t)n * sizeof(Mp4CttsEntry_), LNV_ALIGNOF(Mp4CttsEntry_));
                    if (tb->ctts == NULL) return LNV_ERR_OUT_OF_MEMORY;
                    tb->ctts_count = n;
                    for (i = 0u; i < n; ++i) {
                        uint8_t e[8];
                        if (!lnv_mr_read_exact_(r, e, 8u)) return LNV_ERR_INVALID_DATA;
                        tb->ctts[i].count = lnv_media_rd_u32be_(e);
                        tb->ctts[i].offset = (int32_t)lnv_media_rd_u32be_(e + 4);
                    }
                }
            }
        } else if (fcc == MP4_FCC('s','t','s','c') && next - pay >= 8 && tb->stsc == NULL) {
            uint8_t h[8];
            uint32_t n, i;
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, h, 8u)) {
                n = lnv_media_rd_u32be_(h + 4);
                if (n > 0u && n <= LNV_VID_MAX_SAMPLES && (int64_t)n * 12 <= next - (pay + 8)) {
                    tb->stsc = (Mp4StscEntry_ *)lnv_alloc(alloc, (size_t)n * sizeof(Mp4StscEntry_), LNV_ALIGNOF(Mp4StscEntry_));
                    if (tb->stsc == NULL) return LNV_ERR_OUT_OF_MEMORY;
                    tb->stsc_count = n;
                    for (i = 0u; i < n; ++i) {
                        uint8_t e[12];
                        if (!lnv_mr_read_exact_(r, e, 12u)) return LNV_ERR_INVALID_DATA;
                        tb->stsc[i].first_chunk = lnv_media_rd_u32be_(e);
                        tb->stsc[i].samples_per_chunk = lnv_media_rd_u32be_(e + 4);
                    }
                }
            }
        } else if (fcc == MP4_FCC('s','t','s','z') && next - pay >= 12 && tb->stsz_sample_count == 0u) {
            uint8_t h[12];
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, h, 12u)) {
                uint32_t fixed = lnv_media_rd_u32be_(h + 4);
                uint32_t n = lnv_media_rd_u32be_(h + 8);
                if (n > LNV_VID_MAX_SAMPLES) return LNV_ERR_LIMIT_EXCEEDED;
                tb->stsz_fixed_size = fixed;
                tb->stsz_sample_count = n;
                if (fixed == 0u && n > 0u) {
                    if ((int64_t)n * 4 > next - (pay + 12)) return LNV_ERR_INVALID_DATA;
                    tb->stsz_sizes = (uint32_t *)lnv_alloc(alloc, (size_t)n * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
                    if (tb->stsz_sizes == NULL) return LNV_ERR_OUT_OF_MEMORY;
                    for (uint32_t i = 0u; i < n; ++i) {
                        uint8_t e[4];
                        if (!lnv_mr_read_exact_(r, e, 4u)) return LNV_ERR_INVALID_DATA;
                        tb->stsz_sizes[i] = lnv_media_rd_u32be_(e);
                    }
                }
            }
        } else if ((fcc == MP4_FCC('s','t','c','o') || fcc == MP4_FCC('c','o','6','4')) &&
                   next - pay >= 8 && tb->chunk_offsets == NULL) {
            uint8_t h[8];
            uint32_t esz = (fcc == MP4_FCC('c','o','6','4')) ? 8u : 4u;
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, h, 8u)) {
                uint32_t n = lnv_media_rd_u32be_(h + 4);
                if (n > 0u && n <= LNV_VID_MAX_SAMPLES && (int64_t)n * (int64_t)esz <= next - (pay + 8)) {
                    tb->chunk_offsets = (uint64_t *)lnv_alloc(alloc, (size_t)n * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
                    if (tb->chunk_offsets == NULL) return LNV_ERR_OUT_OF_MEMORY;
                    tb->chunk_count = n;
                    for (uint32_t i = 0u; i < n; ++i) {
                        uint8_t e[8];
                        if (!lnv_mr_read_exact_(r, e, esz)) return LNV_ERR_INVALID_DATA;
                        tb->chunk_offsets[i] = (esz == 8u) ? lnv_media_rd_u64be_(e) : (uint64_t)lnv_media_rd_u32be_(e);
                    }
                }
            }
        } else if (fcc == MP4_FCC('s','t','s','s') && next - pay >= 8 && tb->stss == NULL) {
            uint8_t h[8];
            tb->has_stss = true;
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, h, 8u)) {
                uint32_t n = lnv_media_rd_u32be_(h + 4);
                if (n > 0u && n <= LNV_VID_MAX_SAMPLES && (int64_t)n * 4 <= next - (pay + 8)) {
                    tb->stss = (uint32_t *)lnv_alloc(alloc, (size_t)n * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
                    if (tb->stss == NULL) return LNV_ERR_OUT_OF_MEMORY;
                    tb->stss_count = n;
                    for (uint32_t i = 0u; i < n; ++i) {
                        uint8_t e[4];
                        if (!lnv_mr_read_exact_(r, e, 4u)) return LNV_ERR_INVALID_DATA;
                        tb->stss[i] = lnv_media_rd_u32be_(e);
                    }
                }
            }
        }
        pos = next;
    }
    return LNV_OK;
}

/* Number of samples the chunk table can actually produce, capped at `declared`. With a fixed sample size
 * stsz can declare up to LNV_VID_MAX_SAMPLES in 20 bytes, so the declared count alone must not size the
 * table (KI-064). O(chunk_count + stsc_count). */
static uint32_t mp4_mappable_samples_(const Mp4TrackBuild_ *tb, uint32_t declared)
{
    uint64_t total = 0u;
    uint32_t c, si = 0u;
    for (c = 0u; c < tb->chunk_count && total < declared; ++c) {
        uint32_t chunk_num_1 = c + 1u;
        while (si + 1u < tb->stsc_count && tb->stsc[si + 1u].first_chunk <= chunk_num_1) si++;
        total += tb->stsc[si].samples_per_chunk;
    }
    return total < (uint64_t)declared ? (uint32_t)total : declared;
}

static int64_t mp4_movie_ns_(uint64_t ticks, uint32_t movie_timescale)
{
    if (ticks > (uint64_t)INT64_MAX) ticks = (uint64_t)INT64_MAX;
    return lnv_vid_time_(lnv_muldiv_i64_((int64_t)ticks, 1000000000LL, (int64_t)movie_timescale));
}

static LnvResult mp4_build_video_samples_(LnvContext *ctx, const LnvAllocator *alloc, int64_t file_size,
                                          const Mp4TrackBuild_ *tb, uint32_t movie_timescale, uint32_t *io_total_samples,
                                          uint64_t *io_total_sample_bytes, LnvMediaVideoSampleTable_ *out_tbl)
{
    uint32_t n = tb->stsz_sample_count;
    uint32_t rem_samples;
    uint64_t rem_bytes;
    uint32_t alloc_count = 0u;
    uint64_t track_bytes = 0u;
    uint32_t s_idx = 0u;
    uint32_t c_idx = 0u;
    uint32_t stsc_i = 0u;
    uint32_t stts_i = 0u, stts_rem = 0u;
    uint32_t ctts_i = 0u, ctts_rem = 0u;
    uint32_t stss_i = 0u;
    int64_t dts_ticks = 0;
    int64_t ts = (int64_t)(tb->timescale != 0u ? tb->timescale : 1000u);
    int64_t shift_ns = 0, start_ns = 0, end_ns = 0;
    LnvResult res;

    if (n == 0u || tb->chunk_count == 0u || tb->stsc_count == 0u || file_size <= 0) return LNV_ERR_INVALID_DATA;
    n = mp4_mappable_samples_(tb, n);
    if (n == 0u) return LNV_ERR_INVALID_DATA;

    rem_samples = (*io_total_samples < LNV_VID_MAX_SAMPLES) ? (LNV_VID_MAX_SAMPLES - *io_total_samples) : 0u;
    rem_bytes = (*io_total_sample_bytes < (uint64_t)file_size)
                    ? ((uint64_t)file_size - *io_total_sample_bytes)
                    : 0u;

    /* Pre-allocation source-wide sample count & cumulative byte-size budget (KI-070):
     * valid MP4 samples occupy non-overlapping byte ranges within the file, so cumulative
     * sample bytes across all video tracks cannot exceed file_size and total kept samples
     * cannot exceed LNV_VID_MAX_SAMPLES. Checking before lnv_alloc prevents memory amplification
     * from fixed-size stsz + overlapping chunk offsets. */
    if (tb->stsz_fixed_size != 0u) {
        if (tb->stsz_fixed_size > LNV_MEDIA_MAX_VIDEO_PACKET_BYTES) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "media: MP4 fixed video sample size %u exceeds 32 MiB limit",
                                    (unsigned)tb->stsz_fixed_size);
        }
        if (n > rem_samples) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "media: MP4 cumulative video samples exceed %u limit",
                                    (unsigned)LNV_VID_MAX_SAMPLES);
        }
        track_bytes = (uint64_t)n * (uint64_t)tb->stsz_fixed_size;
        if (track_bytes > rem_bytes) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                    "media: MP4 cumulative video sample bytes exceed file size");
        }
        alloc_count = n;
    } else {
        uint32_t i;
        if (tb->stsz_sizes == NULL) return LNV_ERR_INVALID_DATA;
        for (i = 0u; i < n; ++i) {
            uint32_t sz = tb->stsz_sizes[i];
            if (sz == 0u) continue;
            if (sz > LNV_MEDIA_MAX_VIDEO_PACKET_BYTES) {
                return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                        "media: MP4 video sample %u size %u exceeds 32 MiB limit",
                                        (unsigned)i, (unsigned)sz);
            }
            alloc_count++;
            if (alloc_count > rem_samples) {
                return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                        "media: MP4 cumulative video samples exceed %u limit",
                                        (unsigned)LNV_VID_MAX_SAMPLES);
            }
            if ((uint64_t)sz > rem_bytes - track_bytes) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                        "media: MP4 cumulative video sample bytes exceed file size");
            }
            track_bytes += (uint64_t)sz;
        }
        if (alloc_count == 0u) return LNV_ERR_INVALID_DATA;
    }

    out_tbl->samples = (LnvMediaVideoSample_ *)lnv_alloc(alloc, (size_t)alloc_count * sizeof(LnvMediaVideoSample_),
                                                         LNV_ALIGNOF(LnvMediaVideoSample_));
    if (out_tbl->samples == NULL) return LNV_ERR_OUT_OF_MEMORY;
    out_tbl->cap = alloc_count;
    out_tbl->count = 0u;

    if (tb->stts_count > 0u) stts_rem = tb->stts[0].count;
    if (tb->ctts_count > 0u) ctts_rem = tb->ctts[0].count;

    while (s_idx < n && c_idx < tb->chunk_count) {
        uint32_t chunk_num_1 = c_idx + 1u;
        uint32_t spc;
        uint64_t cur_off = tb->chunk_offsets[c_idx];
        uint32_t k;

        while (stsc_i + 1u < tb->stsc_count && tb->stsc[stsc_i + 1u].first_chunk <= chunk_num_1) {
            stsc_i++;
        }
        spc = tb->stsc[stsc_i].samples_per_chunk;
        if (spc == 0u) return LNV_ERR_INVALID_DATA;

        for (k = 0u; k < spc && s_idx < n; ++k, ++s_idx) {
            uint32_t sz = (tb->stsz_fixed_size != 0u) ? tb->stsz_fixed_size : tb->stsz_sizes[s_idx];
            uint32_t delta = 1u;
            int32_t cto = 0;
            bool is_kf = false;
            LnvMediaVideoSample_ smp;

            if (sz > LNV_MEDIA_MAX_VIDEO_PACKET_BYTES) {
                return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                        "media: MP4 video sample %u size %u exceeds 32 MiB limit",
                                        (unsigned)s_idx, (unsigned)sz);
            }
            if (cur_off > (uint64_t)file_size || (uint64_t)sz > (uint64_t)file_size - cur_off) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA,
                                        "media: MP4 video sample %u extends past EOF", (unsigned)s_idx);
            }

            while (stts_i < tb->stts_count && stts_rem == 0u) {
                stts_i++;
                if (stts_i < tb->stts_count) stts_rem = tb->stts[stts_i].count;
            }
            if (stts_i < tb->stts_count) {
                delta = tb->stts[stts_i].delta;
                stts_rem--;
            }

            while (ctts_i < tb->ctts_count && ctts_rem == 0u) {
                ctts_i++;
                if (ctts_i < tb->ctts_count) ctts_rem = tb->ctts[ctts_i].count;
            }
            if (ctts_i < tb->ctts_count) {
                cto = tb->ctts[ctts_i].offset;
                ctts_rem--;
            }

            if (!tb->has_stss) {
                is_kf = true; /* ISO 14496-12: absent stss means every sample is a sync sample */
            } else {
                uint32_t s_num_1 = s_idx + 1u;
                while (stss_i < tb->stss_count && tb->stss[stss_i] < s_num_1) stss_i++;
                if (stss_i < tb->stss_count && tb->stss[stss_i] == s_num_1) {
                    is_kf = true;
                }
            }

            /* Strip 0-byte samples at demux time so decoders (notably Debug dav1d) never receive
             * empty packets (KI-069), while preserving timestamp progression across skipped slots. */
            if (sz > 0u) {
                if (out_tbl->count >= out_tbl->cap) return LNV_ERR_LIMIT_EXCEEDED;
                memset(&smp, 0, sizeof(smp));
                smp.offset = cur_off;
                smp.size = sz;
                smp.dts_ns = lnv_muldiv_i64_(dts_ticks, 1000000000LL, ts);
                smp.pts_ns = lnv_muldiv_i64_(lnv_add_sat_i64_(dts_ticks, (int64_t)cto), 1000000000LL, ts);
                smp.duration_ns = lnv_muldiv_i64_((int64_t)delta, 1000000000LL, ts);
                smp.is_keyframe = is_kf;
                out_tbl->samples[out_tbl->count++] = smp;
            }

            cur_off += sz;
            dts_ticks = lnv_add_sat_i64_(dts_ticks, (int64_t)delta);
        }
        c_idx++;
    }
    if (out_tbl->count == 0u) return LNV_ERR_INVALID_DATA;
    if (tb->edit.valid) { /* where the track is on the time line of the file */
        if (movie_timescale > 0u) {
            start_ns = mp4_movie_ns_(tb->edit.empty, movie_timescale);
            if (tb->edit.length > 0u) end_ns = start_ns + mp4_movie_ns_(tb->edit.length, movie_timescale);
        }
        shift_ns = start_ns - lnv_vid_time_(lnv_muldiv_i64_(tb->edit.start, 1000000000LL, ts));
    }
    res = lnv_vid_finish_table_(alloc, out_tbl, shift_ns, start_ns, end_ns);
    if (res != LNV_OK) return res;
    *io_total_samples += out_tbl->count;
    *io_total_sample_bytes += track_bytes;
    return LNV_OK;
}

/* Any number of empty edits, then the first one that shows something. What comes after it is not used. */
LnvMediaMp4Edit_ lnv_media_mp4_read_edit_(LnvMediaReader_ *r, int64_t payload, int64_t box_end)
{
    LnvMediaMp4Edit_ edit;
    uint8_t b[20];
    uint32_t count, i, size;
    memset(&edit, 0, sizeof(edit));
    if (box_end - payload < 8 || lnv_mr_seek_(r, payload, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(r, b, 8u)) return edit;
    size = b[0] == 1u ? 20u : 12u;
    count = lnv_media_rd_u32be_(b + 4);
    if (count > LNV_VID_MAX_EDITS) count = LNV_VID_MAX_EDITS;
    if ((int64_t)count * (int64_t)size > box_end - (payload + 8)) return edit;
    for (i = 0u; i < count; ++i) {
        uint64_t length;
        int64_t start;
        if (!lnv_mr_read_exact_(r, b, size)) return edit;
        length = size == 20u ? lnv_media_rd_u64be_(b) : (uint64_t)lnv_media_rd_u32be_(b);
        start = size == 20u ? (int64_t)lnv_media_rd_u64be_(b + 8) : (int64_t)(int32_t)lnv_media_rd_u32be_(b + 4);
        if (start == -1) {
            edit.empty = length > UINT64_MAX - edit.empty ? UINT64_MAX : edit.empty + length;
        } else {
            edit.valid = start >= 0; /* else damaged */
            edit.length = length;
            edit.start = start;
            return edit;
        }
    }
    return edit;
}

static LnvResult mp4_parse_trak_(LnvContext *ctx, const LnvAllocator *alloc, LnvMediaReader_ *r,
                                 int64_t start, int64_t end, Mp4TrackBuild_ *tb, uint32_t *box_count, uint32_t depth)
{
    int64_t pos = start;
    if (depth >= LNV_MEDIA_MAX_CONTAINER_DEPTH) return LNV_OK;
    while (pos + 8 <= end && *box_count < LNV_MEDIA_MAX_BOX_SCAN) {
        uint32_t fcc = 0u;
        int64_t pay = 0, next = 0;
        (*box_count)++;
        if (!mp4_read_box_hdr_(r, pos, end, &fcc, &pay, &next)) break;

        if (fcc == MP4_FCC('e','d','t','s') && tb->edts_at == 0) tb->edts_at = pos + 4;
        if (fcc == MP4_FCC('m','d','i','a') || fcc == MP4_FCC('m','i','n','f') || fcc == MP4_FCC('e','d','t','s')) {
            LnvResult res = mp4_parse_trak_(ctx, alloc, r, pay, next, tb, box_count, depth + 1u);
            if (res != LNV_OK) return res;
        } else if (fcc == MP4_FCC('s','t','b','l') && tb->stbl_end == 0) {
            /* Defer stbl parsing until hdlr has been read (ISO 14496-12 allows minf before hdlr). */
            tb->stbl_start = pay;
            tb->stbl_end = next;
        } else if (fcc == MP4_FCC('e','l','s','t') && !tb->edit.valid) {
            tb->edit = lnv_media_mp4_read_edit_(r, pay, next);
        } else if (fcc == MP4_FCC('m','d','h','d') && next - pay >= 24) {
            uint8_t b[36];
            size_t want = (size_t)((next - pay) < 36 ? (next - pay) : 36);
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, b, want)) {
                uint16_t lang = 0u;
                if (b[0] == 1u && want >= 34u) {
                    tb->timescale = lnv_media_rd_u32be_(b + 20);
                    tb->duration_ticks = lnv_media_rd_u64be_(b + 24);
                    lang = lnv_media_rd_u16be_(b + 32);
                } else if (b[0] == 0u && want >= 22u) {
                    tb->timescale = lnv_media_rd_u32be_(b + 12);
                    tb->duration_ticks = lnv_media_rd_u32be_(b + 16);
                    lang = lnv_media_rd_u16be_(b + 20);
                }
                if (lang != 0u) {
                    uint8_t c0 = (uint8_t)(((lang >> 10) & 0x1Fu) + 0x60u);
                    uint8_t c1 = (uint8_t)(((lang >> 5) & 0x1Fu) + 0x60u);
                    uint8_t c2 = (uint8_t)((lang & 0x1Fu) + 0x60u);
                    if (c0 >= 'a' && c0 <= 'z' && c1 >= 'a' && c1 <= 'z' && c2 >= 'a' && c2 <= 'z') {
                        tb->language[0] = (char)c0;
                        tb->language[1] = (char)c1;
                        tb->language[2] = (char)c2;
                        tb->language[3] = '\0';
                    }
                }
            }
        } else if (fcc == MP4_FCC('h','d','l','r') && next - pay >= 12) {
            uint8_t b[12];
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) >= 0 && lnv_mr_read_exact_(r, b, 12u)) {
                tb->handler_fourcc = lnv_media_rd_u32be_(b + 8);
            }
        }
        pos = next;
    }
    return LNV_OK;
}

/* The length of the track in ns without its edit list, from its samples. */
static int64_t mp4_track_length_ns_(const Mp4TrackBuild_ *tb, const LnvMediaVideoSampleTable_ *tbl)
{
    uint64_t ticks = 0u;
    int64_t length, i64;
    uint32_t i;
    for (i = 0u; i < tb->stts_count; ++i) {
        uint64_t part = (uint64_t)tb->stts[i].count * (uint64_t)tb->stts[i].delta;
        ticks = part > UINT64_MAX - ticks ? UINT64_MAX : ticks + part;
    }
    i64 = ticks > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)ticks;
    length = lnv_vid_time_(lnv_muldiv_i64_(i64, 1000000000LL, (int64_t)(tb->timescale != 0u ? tb->timescale : 1000u)));
    if (tbl != NULL && tbl->count > 0u) { /* the last picture can be shown later than it is decoded */
        const LnvMediaVideoSample_ *last = &tbl->samples[tbl->by_time[tbl->count - 1u]];
        const int64_t end = last->pts_ns - tbl->shift_ns + last->duration_ns;
        if (end > length) length = end;
    }
    return length;
}

/* `mvhd` is nearly always the first box, but it need not be. Returns the time scale of the movie, or 0. */
static uint32_t mp4_find_movie_header_(LnvMediaReader_ *r, int64_t start, int64_t end)
{
    int64_t pos = start, pay = 0, next = 0;
    uint32_t boxes, fcc = 0u;
    for (boxes = 0u; pos + 8 <= end && boxes < LNV_MEDIA_MAX_BOX_SCAN; ++boxes) {
        uint8_t b[32];
        if (!mp4_read_box_hdr_(r, pos, end, &fcc, &pay, &next)) break;
        if (fcc == MP4_FCC('m','v','h','d') && next - pay >= 24) {
            const size_t want = next - pay < 32 ? 24u : 32u;
            if (lnv_mr_seek_(r, pay, LNV_MEDIA_SEEK_SET) < 0 || !lnv_mr_read_exact_(r, b, want)) return 0u;
            if (b[0] == 1u && want < 32u) return 0u;
            r->mp4_length_at = pay + (b[0] == 1u ? 24 : 16);
            r->mp4_length_bytes = b[0] == 1u ? 8u : 4u;
            r->mp4_length = b[0] == 1u ? lnv_media_rd_u64be_(b + 24) : (uint64_t)lnv_media_rd_u32be_(b + 16);
            return lnv_media_rd_u32be_(b + (b[0] == 1u ? 20 : 12));
        }
        pos = next;
    }
    return 0u;
}

LnvResult lnv_media_mp4_probe_video_and_subs_(LnvMediaSource *src)
{
    int64_t fsz;
    int64_t pos = 0;
    uint32_t box_count = 0u;
    uint32_t total_tracks = 0u;
    uint32_t total_video_samples = 0u;
    uint64_t total_video_sample_bytes = 0u;
    LnvMediaVideoTrackInfo vts[LNV_MEDIA_MAX_TRACKS];
    LnvMediaVideoSampleTable_ tbls[LNV_MEDIA_MAX_TRACKS];
    LnvMediaSubtitleTrackRef subs[LNV_MEDIA_MAX_TRACKS];
    uint32_t vcount = 0u, scount = 0u;
    LnvResult res = LNV_OK;

    if (!src->reader.is_seekable) return LNV_ERR_NOT_FOUND;
    fsz = lnv_mr_size_(&src->reader);
    if (fsz < 16) return LNV_ERR_NOT_FOUND;

    memset(vts, 0, sizeof(vts));
    memset(tbls, 0, sizeof(tbls));
    memset(subs, 0, sizeof(subs));

    while (pos + 8 <= fsz && box_count < LNV_MEDIA_MAX_BOX_SCAN) {
        uint32_t fcc = 0u;
        int64_t pay = 0, next = 0;
        box_count++;
        if (!mp4_read_box_hdr_(&src->reader, pos, fsz, &fcc, &pay, &next)) break;
        if (fcc == MP4_FCC('m','o','o','v')) {
            int64_t mpos = pay;
            int64_t longest_ns = 0;
            const uint32_t movie_timescale = mp4_find_movie_header_(&src->reader, pay, next);
            while (mpos + 8 <= next && box_count < LNV_MEDIA_MAX_BOX_SCAN) {
                uint32_t mfcc = 0u;
                int64_t mpay = 0, mnext = 0;
                box_count++;
                if (!mp4_read_box_hdr_(&src->reader, mpos, next, &mfcc, &mpay, &mnext)) break;
                if (mfcc == MP4_FCC('m','v','e','x')) {
                    src->reader.mp4_fragmented = true;
                } else if (mfcc == MP4_FCC('t','r','a','k')) {
                    if (total_tracks >= LNV_MEDIA_MAX_TRACKS) {
                        /* RFC-0019 §3.1: record first 64 tracks, silently ignore extras, flag tracks_truncated. */
                        src->tracks_truncated = true;
                        mpos = mnext;
                        continue;
                    }
                    total_tracks++;
                    {
                        Mp4TrackBuild_ tb;
                        const LnvMediaVideoSampleTable_ *built = NULL;
                        int64_t length_ns;
                        memset(&tb, 0, sizeof(tb));
                        res = mp4_parse_trak_(src->ctx, src->alloc, &src->reader, mpay, mnext, &tb, &box_count, 1u);
                        if (res == LNV_OK && tb.stbl_end > tb.stbl_start) {
                            res = mp4_parse_stbl_(src->alloc, &src->reader, tb.stbl_start, tb.stbl_end, &tb, &box_count);
                        }
                        if (res == LNV_OK && tb.handler_fourcc == MP4_FCC('v','i','d','e') &&
                            tb.video_codec != LNV_MEDIA_CODEC_UNKNOWN) {
                            res = lnv_vid_validate_dims_(src->ctx, tb.width, tb.height);
                            if (res == LNV_OK) {
                                LnvMediaVideoSampleTable_ stbl;
                                memset(&stbl, 0, sizeof(stbl));
                                res = mp4_build_video_samples_(src->ctx, src->alloc, fsz, &tb, movie_timescale,
                                                               &total_video_samples, &total_video_sample_bytes,
                                                               &stbl);
                                if (res == LNV_OK && vcount < LNV_MEDIA_MAX_TRACKS) {
                                    LnvMediaVideoTrackInfo *vi = &vts[vcount];
                                    vi->track_index = vcount;
                                    vi->kind = LNV_MEDIA_TRACK_VIDEO;
                                    vi->codec = tb.video_codec;
                                    vi->backend_layer = lnv_vid_resolve_layer_(tb.video_codec);
                                    vi->width = tb.width;
                                    vi->height = tb.height;
                                    vi->display_width = tb.width;
                                    vi->display_height = tb.height;
                                    if (tb.pasp_h > 0u && tb.pasp_v > 0u && tb.pasp_h != tb.pasp_v) {
                                        uint64_t dw = ((uint64_t)tb.width * (uint64_t)tb.pasp_h + (tb.pasp_v / 2u)) / (uint64_t)tb.pasp_v;
                                        if (dw > 0u && dw <= LNV_MEDIA_MAX_VIDEO_WIDTH * 2u) {
                                            vi->display_width = (uint32_t)dw;
                                        }
                                    }
                                    vi->bit_depth = tb.bit_depth != 0u ? tb.bit_depth : 8u;
                                    vi->native_layout = tb.native_layout;
                                    if (tb.has_colr) vi->color_space = tb.color_space;
                                    lnv_vid_fill_default_colorspace_(&vi->color_space, tb.light.primaries, vi->width, vi->height);
                                    vi->frame_count = stbl.count;
                                    stbl.has_colors = tb.has_colr;
                                    stbl.light = tb.light;
                                    if (tb.timescale > 0u && tb.duration_ticks > 0u) {
                                        int64_t dur_ticks = (tb.duration_ticks > (uint64_t)INT64_MAX)
                                                                ? INT64_MAX
                                                                : (int64_t)tb.duration_ticks;
                                        vi->duration_ns = lnv_vid_time_(lnv_muldiv_i64_(dur_ticks, 1000000000LL, (int64_t)tb.timescale));
                                    } else if (stbl.count > 0u) {
                                        vi->duration_ns = lnv_vid_time_(stbl.shown_end_ns);
                                    }
                                    if (vi->duration_ns > 0 && stbl.count > 0u) {
                                        double fps_d = ((double)stbl.count * 1e9) / (double)vi->duration_ns + 0.5;
                                        uint32_t approx_fps = (fps_d >= (double)UINT32_MAX)
                                                                  ? UINT32_MAX
                                                                  : (fps_d > 0.0 ? (uint32_t)fps_d : 0u);
                                        if (approx_fps > 0u) {
                                            vi->fps_num = approx_fps;
                                            vi->fps_den = 1u;
                                        } else {
                                            vi->fps_den = 1u;
                                        }
                                    } else {
                                        vi->fps_den = 1u;
                                    }
                                    if (tb.edit.valid) vi->duration_ns = lnv_vid_time_(stbl.shown_end_ns);
                                    if (vi->duration_ns < 0) vi->duration_ns = 0;
                                    vi->is_seekable = true;
                                    snprintf(vi->container_name, sizeof(vi->container_name), "%s", "mp4");
                                    snprintf(vi->language, sizeof(vi->language), "%s", tb.language);
                                    stbl.extradata = tb.extradata;
                                    stbl.extradata_size = tb.extradata_size;
                                    if (tb.video_codec == LNV_MEDIA_CODEC_H264 && stbl.extradata != NULL) {
                                        stbl.kept_pictures = lnv_media_h264_kept_pictures_(stbl.extradata, stbl.extradata_size);
                                    }
                                    tb.extradata = NULL;
                                    tb.extradata_size = 0u;
                                    stbl.trak_at = mpos + 4;
                                    tbls[vcount] = stbl;
                                    built = &tbls[vcount];
                                    vcount++;
                                } else {
                                    lnv_vid_table_free_(src->alloc, &stbl);
                                }
                            }
                        } else if (res == LNV_OK &&
                                   (tb.handler_fourcc == MP4_FCC('s','b','t','l') ||
                                    tb.handler_fourcc == MP4_FCC('t','e','x','t') ||
                                    tb.handler_fourcc == MP4_FCC('s','u','b','t')) &&
                                   scount < LNV_MEDIA_MAX_TRACKS) {
                            LnvMediaSubtitleTrackRef *sr = &subs[scount];
                            sr->track_index = scount;
                            sr->kind = LNV_MEDIA_TRACK_SUBTITLE;
                            sr->codec = tb.sub_codec;
                            sr->is_default = (scount == 0u);
                            snprintf(sr->language, sizeof(sr->language), "%s", tb.language);
                            scount++;
                        }
                        length_ns = mp4_track_length_ns_(&tb, built);
                        if (length_ns > longest_ns) longest_ns = length_ns;
                        src->reader.mp4_trak_at[src->reader.mp4_trak_count] = mpos + 4;
                        src->reader.mp4_edts_at[src->reader.mp4_trak_count++] = tb.edts_at;
                        mp4_tb_free_(src->alloc, &tb);
                        if (res != LNV_OK) goto fail;
                    }
                }
                mpos = mnext;
            }
            {
                /* All ones: the length is unknown. */
                const uint64_t most = src->reader.mp4_length_bytes == 8u ? UINT64_MAX - 1u : (uint64_t)UINT32_MAX - 1u;
                uint64_t ticks = 0u;
                (void)lnv_media_mul_div_u64_((uint64_t)longest_ns, movie_timescale, 1000000000ull, &ticks);
                ticks = ticks < most ? ticks + 1u : most;
                if (movie_timescale > 0u && ticks > src->reader.mp4_length) src->reader.mp4_length = ticks;
                else src->reader.mp4_length_at = 0;
            }
            break;
        }
        pos = next;
    }

    if (vcount > 0u) {
        src->video_tracks = (LnvMediaVideoTrackInfo *)lnv_alloc(src->alloc, (size_t)vcount * sizeof(LnvMediaVideoTrackInfo),
                                                                LNV_ALIGNOF(LnvMediaVideoTrackInfo));
        src->video_tables = (LnvMediaVideoSampleTable_ *)lnv_alloc(src->alloc, (size_t)vcount * sizeof(LnvMediaVideoSampleTable_),
                                                                   LNV_ALIGNOF(LnvMediaVideoSampleTable_));
        if (src->video_tracks == NULL || src->video_tables == NULL) {
            if (src->video_tracks != NULL) {
                lnv_free(src->alloc, src->video_tracks, (size_t)vcount * sizeof(LnvMediaVideoTrackInfo),
                         LNV_ALIGNOF(LnvMediaVideoTrackInfo));
                src->video_tracks = NULL;
            }
            if (src->video_tables != NULL) {
                lnv_free(src->alloc, src->video_tables, (size_t)vcount * sizeof(LnvMediaVideoSampleTable_),
                         LNV_ALIGNOF(LnvMediaVideoSampleTable_));
                src->video_tables = NULL;
            }
            res = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        memcpy(src->video_tracks, vts, (size_t)vcount * sizeof(LnvMediaVideoTrackInfo));
        memcpy(src->video_tables, tbls, (size_t)vcount * sizeof(LnvMediaVideoSampleTable_));
        src->video_track_count = vcount;
    }
    if (scount > 0u) {
        src->subtitle_tracks = (LnvMediaSubtitleTrackRef *)lnv_alloc(src->alloc, (size_t)scount * sizeof(LnvMediaSubtitleTrackRef),
                                                                     LNV_ALIGNOF(LnvMediaSubtitleTrackRef));
        if (src->subtitle_tracks == NULL) {
            res = LNV_ERR_OUT_OF_MEMORY;
            goto fail;
        }
        memcpy(src->subtitle_tracks, subs, (size_t)scount * sizeof(LnvMediaSubtitleTrackRef));
        src->subtitle_track_count = scount;
    }
    return (vcount > 0u || scount > 0u) ? LNV_OK : LNV_ERR_NOT_FOUND;

fail:
    for (uint32_t i = 0u; i < vcount; ++i) {
        if (src->video_tables == NULL) lnv_vid_table_free_(src->alloc, &tbls[i]);
    }
    lnv_media_video_demux_free_(src);
    return res;
}
