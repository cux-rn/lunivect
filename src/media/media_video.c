/*
 * Lunivect Media - Video capability probing, source track queries, video frame refcounting &
 * LnvMediaVideoDecoder dispatcher (T4-MED-02, RFC-0019 §3.2-3.4).
 * SPDX-License-Identifier: MIT
 */
#include "media_internal.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/thread.h"

static LnvResult lnv_vid_check_gpu_thread_(const LnvGpuDevice *gpu)
{
#if defined(LNV_HAS_GPU)
    if (gpu != NULL) {
        LnvContext *gctx = lnv_gpu_device_context(gpu);
        if (gctx != NULL && lnv_context_owner_thread(gctx) != lnv_thread_current_id()) {
            return LNV_ERR_WRONG_THREAD;
        }
    }
#else
    if (gpu != NULL) return LNV_ERR_UNSUPPORTED;
#endif
    return LNV_OK;
}

static bool lnv_vid_gpu_is_lost_(const LnvGpuDevice *gpu)
{
#if defined(LNV_HAS_GPU)
    return gpu != NULL && lnv_gpu_device_is_lost(gpu);
#else
    (void)gpu;
    return false;
#endif
}

/* ==== Video Capability Queries (RFC-0019 §3.2) =============================================== */

static bool lnv_media_is_video_codec_(LnvMediaCodec c)
{
    return c == LNV_MEDIA_CODEC_AV1 || c == LNV_MEDIA_CODEC_H264 ||
           c == LNV_MEDIA_CODEC_HEVC || c == LNV_MEDIA_CODEC_VP9 ||
           c == LNV_MEDIA_CODEC_VP8;
}

LnvResult lnv_media_video_caps(LnvContext *ctx, const LnvGpuDevice *gpu,
                               const LnvMediaVideoCapsQuery *query,
                               LnvMediaVideoCaps *out_caps)
{
    if (ctx == NULL || query == NULL || out_caps == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!LNV_DESC_HAS(query, LnvMediaVideoCapsQuery, bit_depth)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!lnv_media_is_video_codec_(query->codec)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (query->bit_depth != 0u && query->bit_depth != 8u && query->bit_depth != 10u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_vid_check_gpu_thread_(gpu) != LNV_OK) {
        return LNV_ERR_WRONG_THREAD;
    }

    memset(out_caps, 0, sizeof(*out_caps));
    out_caps->codec = query->codec;
    out_caps->preferred_layer = LNV_MEDIA_LAYER_NONE;
    snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", "unavailable");

    if (query->codec == LNV_MEDIA_CODEC_AV1) {
        lnv_media_dav1d_probe_caps_(out_caps);
    }
#if defined(_WIN32)
    lnv_media_mf_video_probe_caps_(ctx, gpu, query, out_caps);
#elif defined(__APPLE__)
    lnv_media_apple_video_probe_caps_(ctx, gpu, query, out_caps);
#elif defined(__ANDROID__)
    lnv_media_android_video_probe_caps_(ctx, gpu, query, out_caps);
#endif
    lnv_media_ffmpeg_video_probe_caps_(ctx, gpu, query, out_caps);

    if (query->width > 0u && out_caps->max_width > 0u && query->width > out_caps->max_width) {
        out_caps->hardware_supported = false;
        out_caps->zero_copy_supported = false;
    }
    if (query->height > 0u && out_caps->max_height > 0u && query->height > out_caps->max_height) {
        out_caps->hardware_supported = false;
        out_caps->zero_copy_supported = false;
    }
    return LNV_OK;
}

LnvResult lnv_media_video_caps_list(LnvContext *ctx, const LnvGpuDevice *gpu,
                                    LnvMediaVideoCaps *out_caps, uint32_t max,
                                    uint32_t *out_count)
{
    static const LnvMediaCodec k_codecs[5] = {
        LNV_MEDIA_CODEC_AV1,
        LNV_MEDIA_CODEC_H264,
        LNV_MEDIA_CODEC_HEVC,
        LNV_MEDIA_CODEC_VP9,
        LNV_MEDIA_CODEC_VP8
    };
    uint32_t i, copy_n;

    if (ctx == NULL || out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (max > 0u && out_caps == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_vid_check_gpu_thread_(gpu) != LNV_OK) {
        return LNV_ERR_WRONG_THREAD;
    }

    *out_count = 5u;
    if (out_caps == NULL || max == 0u) return LNV_OK;
    copy_n = max < 5u ? max : 5u;
    for (i = 0u; i < copy_n; ++i) {
        LnvMediaVideoCapsQuery q;
        LnvResult r;
        memset(&q, 0, sizeof(q));
        q.size = (uint32_t)sizeof(q);
        q.codec = k_codecs[i];
        q.width = 1920u;
        q.height = 1080u;
        q.bit_depth = 8u;
        r = lnv_media_video_caps(ctx, gpu, &q, &out_caps[i]);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

/* ==== Source Summary & Video / Subtitle Track Enumeration (RFC-0019 §3.3) ==================== */

LnvResult lnv_media_source_info(const LnvMediaSource *source, LnvMediaSourceInfo *out_info)
{
    if (source == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u) {
        return LNV_ERR_BUSY;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->audio_track_count = source->track_count;
    out_info->video_track_count = source->video_track_count;
    out_info->subtitle_track_count = source->subtitle_track_count;
    out_info->is_seekable = source->reader.is_seekable;
    out_info->tracks_truncated = source->tracks_truncated;
    snprintf(out_info->container_name, sizeof(out_info->container_name), "%s", source->container_name);
    return LNV_OK;
}

uint32_t lnv_media_source_video_track_count(const LnvMediaSource *source)
{
    if (source == NULL) return 0u;
    return source->video_track_count;
}

LnvResult lnv_media_source_video_track_info(const LnvMediaSource *source, uint32_t track_index,
                                            LnvMediaVideoTrackInfo *out_info)
{
    if (source == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (track_index >= source->video_track_count || source->video_tracks == NULL) {
        return LNV_ERR_NOT_FOUND;
    }
    *out_info = source->video_tracks[track_index];
    return LNV_OK;
}

uint32_t lnv_media_source_subtitle_track_count(const LnvMediaSource *source)
{
    if (source == NULL) return 0u;
    return source->subtitle_track_count;
}

LnvResult lnv_media_source_subtitle_track_info(const LnvMediaSource *source, uint32_t track_index,
                                               LnvMediaSubtitleTrackRef *out_info)
{
    if (source == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (track_index >= source->subtitle_track_count || source->subtitle_tracks == NULL) {
        return LNV_ERR_NOT_FOUND;
    }
    *out_info = source->subtitle_tracks[track_index];
    return LNV_OK;
}

/* ==== Video Frame Atomic Refcounting & CPU Storage (RFC-0019 §3.4) =========================== */

LnvMediaVideoFrame *lnv_media_video_frame_alloc_cpu_(const LnvAllocator *alloc,
                                                     const LnvMediaVideoFrameInfo *info,
                                                     const uint32_t plane_w[3],
                                                     const uint32_t plane_h[3],
                                                     const uint32_t plane_bpp[3],
                                                     uint32_t plane_count,
                                                     uint8_t *out_ptrs[3],
                                                     uint32_t out_pitch[3])
{
    LnvMediaVideoFrame *frame;
    size_t total_bytes = 0u;
    size_t plane_off[3] = { 0u, 0u, 0u };
    uint32_t p;

    if (alloc == NULL || info == NULL || plane_count == 0u || plane_count > 3u) return NULL;
    for (p = 0u; p < plane_count; ++p) {
        size_t raw_pitch = 0u;
        size_t aligned_pitch = 0u;
        size_t plane_bytes = 0u;
        if (lnv_mul_overflow_size((size_t)plane_w[p], (size_t)plane_bpp[p], &raw_pitch)) return NULL;
        if (raw_pitch > SIZE_MAX - 63u) return NULL;
        aligned_pitch = (raw_pitch + 63u) & ~(size_t)63u;
        if (aligned_pitch > UINT32_MAX) return NULL;
        if (lnv_mul_overflow_size(aligned_pitch, (size_t)plane_h[p], &plane_bytes)) return NULL;
        plane_off[p] = total_bytes;
        if (lnv_add_overflow_size(total_bytes, plane_bytes, &total_bytes)) return NULL;
        out_pitch[p] = (uint32_t)aligned_pitch;
    }

    frame = (LnvMediaVideoFrame *)lnv_alloc(alloc, sizeof(*frame), LNV_ALIGNOF(LnvMediaVideoFrame));
    if (frame == NULL) return NULL;
    memset(frame, 0, sizeof(*frame));
    frame->cpu_storage = (uint8_t *)lnv_alloc(alloc, total_bytes > 0u ? total_bytes : 1u, 64u);
    if (frame->cpu_storage == NULL) {
        lnv_free(alloc, frame, sizeof(*frame), LNV_ALIGNOF(LnvMediaVideoFrame));
        return NULL;
    }

    lnv_atomic_store_u32(&frame->refcount, 1u, LNV_ORDER_RELAXED);
    frame->alloc = alloc;
    frame->info = *info;
    frame->cpu_storage_bytes = total_bytes > 0u ? total_bytes : 1u;
    frame->cpu.plane_count = plane_count;
    for (p = 0u; p < plane_count; ++p) {
        uint8_t *ptr = frame->cpu_storage + plane_off[p];
        out_ptrs[p] = ptr;
        frame->cpu.data[p] = ptr;
        frame->cpu.row_pitch[p] = out_pitch[p];
        frame->cpu.width[p] = plane_w[p];
        frame->cpu.height[p] = plane_h[p];
    }
    return frame;
}

bool lnv_media_nv12_clamp_dims_(uint32_t track_w, uint32_t track_h,
                                uint32_t coded_w, uint32_t coded_h,
                                uint32_t *out_w, uint32_t *out_h)
{
    uint32_t w, h;
    if (out_w == NULL || out_h == NULL) return false;
    *out_w = 0u;
    *out_h = 0u;
    if (coded_w == 0u || coded_h == 0u) return false;
    w = (track_w > 0u && track_w < coded_w) ? track_w : coded_w;
    h = (track_h > 0u && track_h < coded_h) ? track_h : coded_h;
    if (w == 0u || h == 0u ||
        w > LNV_MEDIA_MAX_VIDEO_WIDTH || h > LNV_MEDIA_MAX_VIDEO_HEIGHT ||
        (uint64_t)w * (uint64_t)h > (uint64_t)LNV_MEDIA_MAX_VIDEO_WIDTH * 4320ULL) {
        return false;
    }
    *out_w = w;
    *out_h = h;
    return true;
}

bool lnv_media_visible_(uint32_t coded_w, uint32_t coded_h, const int32_t crop[4], uint32_t track_w, uint32_t track_h, LnvMediaVisible_ *out)
{
    memset(out, 0, sizeof(*out));
    if (coded_w == 0u || coded_h == 0u || coded_w > (uint32_t)INT32_MAX || coded_h > (uint32_t)INT32_MAX) return false;
    if (crop != NULL && crop[0] >= 0 && crop[1] >= 0 && crop[2] > crop[0] && crop[3] > crop[1] && (uint32_t)crop[2] <= coded_w &&
        (uint32_t)crop[3] <= coded_h) {
        out->x = (uint32_t)crop[0] & ~1u;
        out->y = (uint32_t)crop[1] & ~1u;
        track_w = (uint32_t)crop[2] - out->x;
        track_h = (uint32_t)crop[3] - out->y;
    }
    return lnv_media_nv12_clamp_dims_(track_w, track_h, coded_w, coded_h, &out->width, &out->height);
}

bool lnv_media_nv12_subspan_(const uint8_t *buf_start, size_t buf_len,
                             const uint8_t *scan0, size_t *out_usable_len)
{
    uintptr_t start_u;
    uintptr_t scan_u;
    size_t offset;
    if (buf_start == NULL || scan0 == NULL || out_usable_len == NULL) return false;
    *out_usable_len = 0u;
    start_u = (uintptr_t)buf_start;
    scan_u = (uintptr_t)scan0;
    if (scan_u < start_u) return false;
    offset = (size_t)(scan_u - start_u);
    if (offset > buf_len) return false;
    *out_usable_len = buf_len - offset;
    return true;
}

bool lnv_media_nv12_validate_deep_(const uint8_t *src, size_t src_len, int32_t src_pitch, uint32_t src_plane_h,
                                   uint32_t copy_w, uint32_t copy_h, uint32_t bytes, size_t *out_uv_offset)
{
    uint32_t cw, ch;
    size_t pitch, uv_row_bytes, uv_off, uv_stride_rows, uv_last_row_end, total_req;

    if (out_uv_offset != NULL) *out_uv_offset = 0u;
    if (src == NULL || copy_w == 0u || copy_h == 0u || bytes == 0u || bytes > 2u) return false;
    if (copy_w > LNV_MEDIA_MAX_VIDEO_WIDTH || copy_h > LNV_MEDIA_MAX_VIDEO_HEIGHT ||
        (uint64_t)copy_w * (uint64_t)copy_h > (uint64_t)LNV_MEDIA_MAX_VIDEO_WIDTH * 4320ULL) {
        return false;
    }
    if (src_plane_h < copy_h || src_pitch <= 0) return false;

    cw = (copy_w + 1u) / 2u;
    ch = (copy_h + 1u) / 2u;
    uv_row_bytes = (size_t)cw * 2u * bytes;
    pitch = (size_t)(uint32_t)src_pitch;
    if (pitch < (size_t)copy_w * bytes || pitch < uv_row_bytes) return false;

    if (lnv_mul_overflow_size((size_t)src_plane_h, pitch, &uv_off)) return false;
    if (lnv_mul_overflow_size((size_t)(ch - 1u), pitch, &uv_stride_rows)) return false;
    if (lnv_add_overflow_size(uv_stride_rows, uv_row_bytes, &uv_last_row_end)) return false;
    if (lnv_add_overflow_size(uv_off, uv_last_row_end, &total_req)) return false;
    if (total_req > src_len) return false;

    if (out_uv_offset != NULL) *out_uv_offset = uv_off;
    return true;
}

bool lnv_media_nv12_copy_deep_(const uint8_t *src, size_t src_len, int32_t src_pitch, uint32_t src_plane_h,
                               uint32_t copy_w, uint32_t copy_h, uint32_t bytes,
                               uint8_t *dst_y, uint32_t dst_y_pitch, uint8_t *dst_uv, uint32_t dst_uv_pitch)
{
    size_t uv_off = 0u;
    size_t pitch, uv_row_bytes;
    uint32_t cw, ch, row;
    const uint8_t *uv_src;

    if (dst_y == NULL || dst_uv == NULL) return false;
    if (!lnv_media_nv12_validate_deep_(src, src_len, src_pitch, src_plane_h, copy_w, copy_h, bytes, &uv_off)) {
        return false;
    }
    cw = (copy_w + 1u) / 2u;
    ch = (copy_h + 1u) / 2u;
    uv_row_bytes = (size_t)cw * 2u * bytes;
    if ((size_t)dst_y_pitch < (size_t)copy_w * bytes || (size_t)dst_uv_pitch < uv_row_bytes) {
        return false;
    }

    pitch = (size_t)(uint32_t)src_pitch;
    uv_src = src + uv_off;
    for (row = 0u; row < copy_h; ++row) {
        memcpy(dst_y + (size_t)row * (size_t)dst_y_pitch, src + (size_t)row * pitch, (size_t)copy_w * bytes);
    }
    for (row = 0u; row < ch; ++row) {
        memcpy(dst_uv + (size_t)row * (size_t)dst_uv_pitch, uv_src + (size_t)row * pitch, uv_row_bytes);
    }
    return true;
}

bool lnv_media_nv12_validate_src_(const uint8_t *src, size_t src_len,
                                  int32_t src_pitch, uint32_t src_plane_h,
                                  uint32_t copy_w, uint32_t copy_h,
                                  size_t *out_uv_offset)
{
    return lnv_media_nv12_validate_deep_(src, src_len, src_pitch, src_plane_h, copy_w, copy_h, 1u, out_uv_offset);
}

bool lnv_media_nv12_copy_checked_(const uint8_t *src, size_t src_len,
                                  int32_t src_pitch, uint32_t src_plane_h,
                                  uint32_t copy_w, uint32_t copy_h,
                                  uint8_t *dst_y, uint32_t dst_y_pitch,
                                  uint8_t *dst_uv, uint32_t dst_uv_pitch)
{
    return lnv_media_nv12_copy_deep_(src, src_len, src_pitch, src_plane_h, copy_w, copy_h, 1u, dst_y, dst_y_pitch, dst_uv, dst_uv_pitch);
}

void lnv_media_video_frame_retain(LnvMediaVideoFrame *frame)
{
    if (frame == NULL) return;
    (void)lnv_atomic_fetch_add_u32(&frame->refcount, 1u, LNV_ORDER_RELAXED);
}

void lnv_media_video_frame_release(LnvMediaVideoFrame *frame)
{
    uint32_t prev;
    const LnvAllocator *alloc;
    if (frame == NULL) return;
    prev = lnv_atomic_fetch_sub_u32(&frame->refcount, 1u, LNV_ORDER_ACQ_REL);
    if (prev > 1u) return;

    alloc = frame->alloc;
    if (frame->release_fn != NULL) {
        frame->release_fn(frame);
    }
    if (frame->cpu_storage != NULL) {
        lnv_free(alloc, frame->cpu_storage, frame->cpu_storage_bytes, 64u);
        frame->cpu_storage = NULL;
    }
    lnv_free(alloc, frame, sizeof(*frame), LNV_ALIGNOF(LnvMediaVideoFrame));
}

LnvResult lnv_media_video_frame_info(const LnvMediaVideoFrame *frame, LnvMediaVideoFrameInfo *out_info)
{
    if (frame == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_info = frame->info;
    return LNV_OK;
}

LnvColorPrimaries lnv_media_primaries_from_cicp_(uint32_t cicp)
{
    switch (cicp) {
    case 1u: return LNV_COLOR_PRIMARIES_BT709;
    case 9u: return LNV_COLOR_PRIMARIES_BT2020;
    case 11u:                              /* the P3 of cinemas: another white, and that is shown as the white of the screen */
    case 12u: return LNV_COLOR_PRIMARIES_P3_D65;
    default: return LNV_COLOR_PRIMARIES_UNKNOWN;
    }
}

LnvColorMatrix lnv_media_guess_matrix_(LnvColorTransfer transfer, LnvColorPrimaries primaries, uint32_t width, uint32_t height)
{
    if (transfer >= LNV_COLOR_TRANSFER_PQ || primaries == LNV_COLOR_PRIMARIES_BT2020) return LNV_COLOR_MATRIX_BT2020_NCL;
    return width >= 1280u || height >= 720u ? LNV_COLOR_MATRIX_BT709 : LNV_COLOR_MATRIX_BT601;
}

LnvResult lnv_media_video_frame_hdr(const LnvMediaVideoFrame *frame, LnvColorPrimaries *out_primaries, LnvHdrMetadata *out_hdr)
{
    if (out_primaries != NULL) *out_primaries = LNV_COLOR_PRIMARIES_UNKNOWN;
    if (out_hdr != NULL) memset(out_hdr, 0, sizeof(*out_hdr));
    if (frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_primaries != NULL) *out_primaries = frame->light.primaries;
    if (out_hdr != NULL) *out_hdr = frame->light.hdr;
    return LNV_OK;
}

LnvResult lnv_media_video_frame_cpu_planes(const LnvMediaVideoFrame *frame, LnvMediaVideoCpuPlanes *out_planes)
{
    if (frame == NULL || out_planes == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (frame->info.is_gpu_backed || frame->cpu.plane_count == 0u) {
        /* RFC-0019 §3.4: never trigger implicit GPU->CPU readback stall. */
        return LNV_ERR_UNSUPPORTED;
    }
    *out_planes = frame->cpu;
    return LNV_OK;
}

/* ==== Pull-Based Video Decoder Public API (RFC-0019 §3.4) ==================================== */

static LnvResult lnv_vid_check_thread_(const LnvMediaVideoDecoder *dec)
{
    return lnv_vid_check_gpu_thread_(dec->gpu);
}

static LnvResult lnv_media_video_decoder_create_impl_(LnvMediaSource *source,
                                                      const LnvMediaVideoDecoderDesc *desc,
                                                      bool for_player, uint32_t frames_held,
                                                      LnvMediaVideoDecoder **out_decoder)
{
    LnvMediaVideoDecoderDesc d;
    LnvMediaVideoDecoder *dec;
    LnvMediaVideoTrackInfo track;
    LnvResult r;

    if (out_decoder != NULL) *out_decoder = NULL;
    if (source == NULL || out_decoder == NULL) return LNV_ERR_INVALID_ARGUMENT;

    d = lnv_media_video_decoder_desc_default();
    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvMediaVideoDecoderDesc, max_dav1d_threads)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = *desc;
    }
    if (d.gpu != NULL) {
        r = lnv_vid_check_gpu_thread_(d.gpu);
        if (r != LNV_OK) {
            return r;
        }
        if (lnv_vid_gpu_is_lost_(d.gpu)) {
            return LNV_ERR_DEVICE_LOST;
        }
    }
    if (!for_player) {
        if (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u ||
            lnv_atomic_load_u32(&source->attached_to_player, LNV_ORDER_ACQUIRE) != 0u ||
            source->active_decoder != NULL || source->active_video_decoder != NULL) {
            return LNV_ERR_BUSY;
        }
    } else if (source->active_video_decoder != NULL) {
        return LNV_ERR_BUSY;
    }
    if (d.track_index >= source->video_track_count || source->video_tracks == NULL) {
        return LNV_ERR_NOT_FOUND;
    }
    track = source->video_tracks[d.track_index];

    dec = (LnvMediaVideoDecoder *)lnv_alloc(source->alloc, sizeof(*dec), LNV_ALIGNOF(LnvMediaVideoDecoder));
    if (dec == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(dec, 0, sizeof(*dec));
    dec->ctx = source->ctx;
    dec->alloc = source->alloc;
    dec->source = source;
    dec->gpu = d.gpu;
    dec->track_index = d.track_index;
    dec->track = track;
    dec->frames_held = frames_held;

    if (track.codec == LNV_MEDIA_CODEC_AV1) {
        /* AV1: built-in pure-C dav1d 1.5.5 (ADR-0008 OQ-1), with optional platform HW / FFmpeg fallback. */
        if (d.prefer_hardware && !d.allow_software_fallback) {
            /* Try platform hardware AV1 first when software fallback is forbidden. */
#if defined(_WIN32)
            r = lnv_media_mf_video_create_(dec, &d);
#elif defined(__APPLE__)
            r = lnv_media_apple_video_create_(dec, &d);
#elif defined(__ANDROID__)
            r = lnv_media_android_video_create_(dec, &d);
#else
            r = LNV_ERR_UNSUPPORTED;
#endif
        } else {
            r = lnv_media_dav1d_create_(dec, d.max_dav1d_threads);
            if (r == LNV_OK && d.prefer_hardware) {
                dec->decode_info.fallback_reason = (d.gpu == NULL)
                    ? LNV_MEDIA_HW_FALLBACK_NO_GPU
                    : LNV_MEDIA_HW_FALLBACK_UNSUPPORTED_CODEC;
            } else if (r != LNV_OK) {
                /* dav1d disabled (LNV_MEDIA_CODEC_AV1=OFF): try platform or Layer 4 FFmpeg. */
#if defined(_WIN32)
                r = lnv_media_mf_video_create_(dec, &d);
#elif defined(__APPLE__)
                r = lnv_media_apple_video_create_(dec, &d);
#elif defined(__ANDROID__)
                r = lnv_media_android_video_create_(dec, &d);
#endif
                if (r != LNV_OK) {
                    r = lnv_media_ffmpeg_video_create_(dec, &d);
                }
            }
        }
    } else {
#if defined(_WIN32)
        r = lnv_media_mf_video_create_(dec, &d);
#elif defined(__APPLE__)
        r = lnv_media_apple_video_create_(dec, &d);
#elif defined(__ANDROID__)
        r = lnv_media_android_video_create_(dec, &d);
#else
        r = LNV_ERR_UNSUPPORTED;
#endif
        if (r != LNV_OK) {
            r = lnv_media_ffmpeg_video_create_(dec, &d);
        }
    }

    if (r != LNV_OK) {
        lnv_free(source->alloc, dec, sizeof(*dec), LNV_ALIGNOF(LnvMediaVideoDecoder));
        return r;
    }

    source->active_video_decoder = dec;
    *out_decoder = dec;
    return LNV_OK;
}

LnvResult lnv_media_video_decoder_create(LnvMediaSource *source,
                                         const LnvMediaVideoDecoderDesc *desc,
                                         LnvMediaVideoDecoder **out_decoder)
{
    return lnv_media_video_decoder_create_impl_(source, desc, false, 0u, out_decoder);
}

LnvResult lnv_media_video_decoder_create_for_player_(LnvMediaSource *source,
                                                     const LnvMediaVideoDecoderDesc *desc, uint32_t frames_held,
                                                     LnvMediaVideoDecoder **out_decoder)
{
    return lnv_media_video_decoder_create_impl_(source, desc, true, frames_held, out_decoder);
}

void lnv_media_video_decoder_destroy(LnvMediaVideoDecoder *decoder)
{
    const LnvAllocator *alloc;
    if (decoder == NULL) return;
    if (decoder->vtbl != NULL && decoder->vtbl->destroy != NULL) {
        decoder->vtbl->destroy(decoder);
    }
    if (decoder->source != NULL && decoder->source->active_video_decoder == decoder) {
        decoder->source->active_video_decoder = NULL;
    }
    alloc = decoder->alloc;
    lnv_free(alloc, decoder, sizeof(*decoder), LNV_ALIGNOF(LnvMediaVideoDecoder));
}

LnvResult lnv_media_video_decoder_info(const LnvMediaVideoDecoder *decoder,
                                       LnvMediaVideoDecodeInfo *out_info)
{
    LnvResult r;
    if (decoder == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_vid_check_thread_(decoder);
    if (r != LNV_OK) return r;
    *out_info = decoder->decode_info;
    return LNV_OK;
}

const LnvMediaVideoSample_ *lnv_media_video_sample_at_(const LnvMediaVideoSampleTable_ *tbl, int64_t pts_ns)
{
    uint32_t lo = 0u, hi = tbl->by_time != NULL ? tbl->count : 0u;
    while (lo < hi) { /* the first one that is not before that */
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (tbl->samples[tbl->by_time[mid]].pts_ns < pts_ns - 1000) lo = mid + 1u;
        else hi = mid;
    }
    if (tbl->by_time == NULL || lo == tbl->count || tbl->samples[tbl->by_time[lo]].pts_ns > pts_ns + 1000) return NULL;
    return &tbl->samples[tbl->by_time[lo]];
}

/* Only one of them is the time of a picture, or else that of a key frame. The picture need not be the first one of the
 * track, which may be damaged. */
int64_t lnv_media_video_shift_from_(const LnvMediaVideoSampleTable_ *tbl, int64_t first_ns)
{
    const int64_t earliest_ns = tbl->samples[tbl->by_time[0]].pts_ns;
    const LnvMediaVideoSample_ *in_track = lnv_media_video_sample_at_(tbl, first_ns + tbl->shift_ns);
    const LnvMediaVideoSample_ *since_first = lnv_media_video_sample_at_(tbl, first_ns + earliest_ns);
    if (in_track != NULL && (since_first == NULL || in_track->is_keyframe || !since_first->is_keyframe)) return tbl->shift_ns;
    return since_first != NULL ? earliest_ns : earliest_ns - first_ns;
}

/* Each part that the decoder does not know, from the file. */
static void lnv_vid_complete_light_(LnvMediaVideoLight_ *light, const LnvMediaVideoLight_ *file)
{
    if (light->primaries == LNV_COLOR_PRIMARIES_UNKNOWN) light->primaries = file->primaries;
    if (light->hdr.mastering_max_nits <= 0.0f) light->hdr.mastering_max_nits = file->hdr.mastering_max_nits;
    if (light->hdr.max_content_nits <= 0.0f) light->hdr.max_content_nits = file->hdr.max_content_nits;
}

/* The next picture that is shown: those before and behind the edit of an MP4 track are decoded, but left out. */
static LnvResult lnv_vid_read_shown_(LnvMediaVideoDecoder *decoder, LnvMediaVideoFrame **out_frame)
{
    const LnvMediaVideoSampleTable_ *tbl = &decoder->source->video_tables[decoder->track_index];
    if (!decoder->started) {
        decoder->started = true;
        if (decoder->uses_table && tbl->first_key > 0u) { /* what is before it is not needed */
            LnvResult r = decoder->vtbl->seek(decoder, tbl->first_pts_ns, LNV_MEDIA_SEEK_FAST, NULL);
            if (r != LNV_OK) return r;
        }
    }
    for (;;) {
        const LnvMediaVideoSample_ *smp;
        LnvMediaVideoFrameInfo *fi;
        LnvResult r = decoder->vtbl->read_frame(decoder, out_frame);
        if (r != LNV_OK || *out_frame == NULL) return r;
        fi = &(*out_frame)->info;
        smp = lnv_media_video_sample_at_(tbl, fi->pts_ns);
        if (smp != NULL) { /* the times of some decoders are rounded, and not all of them say how long a picture is shown */
            fi->pts_ns = smp->pts_ns;
            if (smp->duration_ns > 0) fi->duration_ns = smp->duration_ns;
        }
        if (lnv_vid_behind_end_(fi->pts_ns, tbl->end_ns)) {
            lnv_media_video_frame_release(*out_frame);
            *out_frame = NULL;
            return LNV_OK;
        }
        if (fi->pts_ns >= tbl->start_ns || lnv_vid_shown_at_start_(fi->pts_ns, fi->duration_ns, tbl->start_ns)) {
            int64_t over = fi->pts_ns + fi->duration_ns;
            if (tbl->end_ns > 0 && over > tbl->end_ns) over = tbl->end_ns;
            if (fi->pts_ns < tbl->start_ns) fi->pts_ns = tbl->start_ns;
            if (fi->duration_ns > 0) fi->duration_ns = over > fi->pts_ns ? over - fi->pts_ns : 0;
            lnv_vid_complete_light_(&(*out_frame)->light, &tbl->light);
            return LNV_OK;
        }
        lnv_media_video_frame_release(*out_frame);
        *out_frame = NULL;
        if (lnv_vid_gives_up_(decoder)) return LNV_ERR_CANCELLED;
    }
}

static LnvResult lnv_vid_seek_shown_(LnvMediaVideoDecoder *decoder, int64_t target_ns, LnvMediaSeekMode mode,
                                     int64_t *out_actual_ns)
{
    const LnvMediaVideoSampleTable_ *tbl = &decoder->source->video_tables[decoder->track_index];
    LnvResult r;
    /* Behind the end: the last picture that is shown. The 1 us is for decoders whose times are less exact. */
    if (tbl->count > 0u && target_ns > tbl->last_pts_ns - 1000) target_ns = tbl->last_pts_ns - 1000;
    if (target_ns <= tbl->start_ns) target_ns = tbl->first_pts_ns < tbl->start_ns ? tbl->first_pts_ns : tbl->start_ns;
    decoder->started = true;
    r = decoder->vtbl->seek(decoder, target_ns, mode, out_actual_ns);
    if (r == LNV_OK && out_actual_ns != NULL) {
        const LnvMediaVideoSample_ *smp = lnv_media_video_sample_at_(tbl, *out_actual_ns);
        if (smp != NULL) *out_actual_ns = smp->pts_ns;
        if (*out_actual_ns < lnv_media_video_first_ns_(decoder)) *out_actual_ns = lnv_media_video_first_ns_(decoder);
    }
    return r;
}

LnvResult lnv_media_video_decoder_read_frame(LnvMediaVideoDecoder *decoder,
                                             LnvMediaVideoFrame **out_frame)
{
    LnvResult r;
    if (out_frame != NULL) *out_frame = NULL;
    if (decoder == NULL || out_frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_vid_check_thread_(decoder);
    if (r != LNV_OK) return r;
    if (lnv_vid_gpu_is_lost_(decoder->gpu)) {
        return LNV_ERR_DEVICE_LOST;
    }
    return lnv_vid_read_shown_(decoder, out_frame);
}

LnvResult lnv_media_video_decoder_seek(LnvMediaVideoDecoder *decoder, int64_t target_ns,
                                       LnvMediaSeekMode mode, int64_t *out_actual_ns)
{
    LnvResult r;
    if (decoder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (mode != LNV_MEDIA_SEEK_EXACT && mode != LNV_MEDIA_SEEK_FAST) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_vid_check_thread_(decoder);
    if (r != LNV_OK) return r;
    if (lnv_vid_gpu_is_lost_(decoder->gpu)) {
        return LNV_ERR_DEVICE_LOST;
    }
    return lnv_vid_seek_shown_(decoder, target_ns, mode, out_actual_ns);
}

LnvResult lnv_media_video_decoder_read_frame_worker_(LnvMediaVideoDecoder *decoder,
                                                     LnvMediaVideoFrame **out_frame)
{
    if (out_frame != NULL) *out_frame = NULL;
    if (decoder == NULL || out_frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_vid_gpu_is_lost_(decoder->gpu)) return LNV_ERR_DEVICE_LOST;
    return lnv_vid_read_shown_(decoder, out_frame);
}

int64_t lnv_media_video_first_ns_(const LnvMediaVideoDecoder *decoder)
{
    const LnvMediaVideoSampleTable_ *tbl = &decoder->source->video_tables[decoder->track_index];
    return tbl->first_pts_ns > tbl->start_ns ? tbl->first_pts_ns : tbl->start_ns;
}

int64_t lnv_media_video_key_frame_before_(const LnvMediaVideoDecoder *decoder, int64_t at_ns, int64_t *out_next_ns)
{
    const LnvMediaVideoSampleTable_ *tbl = &decoder->source->video_tables[decoder->track_index];
    const int64_t from_ns = at_ns > tbl->start_ns ? at_ns : tbl->start_ns;
    uint32_t lo = 0u, hi = tbl->count, i;
    while (lo < hi) { /* the first picture that begins later */
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (tbl->samples[tbl->by_time[mid]].pts_ns <= from_ns) lo = mid + 1u;
        else hi = mid;
    }
    *out_next_ns = INT64_MAX;
    for (i = lo; i < tbl->count; ++i) {
        const LnvMediaVideoSample_ *s = &tbl->samples[tbl->by_time[i]];
        if (lnv_vid_behind_end_(s->pts_ns, tbl->end_ns)) break;
        if (!s->is_keyframe) continue;
        *out_next_ns = s->pts_ns;
        break;
    }
    for (i = lo; i-- > 0u;) {
        const LnvMediaVideoSample_ *s = &tbl->samples[tbl->by_time[i]];
        int64_t t = s->pts_ns;
        if (!s->is_keyframe || lnv_vid_behind_end_(t, tbl->end_ns)) continue;
        if (t < tbl->start_ns) t = tbl->start_ns; /* what is shown first after a jump there */
        if (t <= at_ns) return t;
        *out_next_ns = t; /* the start is still to come */
        break;
    }
    return -1;
}

LnvResult lnv_media_video_decoder_seek_worker_(LnvMediaVideoDecoder *decoder, int64_t target_ns,
                                               LnvMediaSeekMode mode, int64_t *out_actual_ns)
{
    if (decoder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (mode != LNV_MEDIA_SEEK_EXACT && mode != LNV_MEDIA_SEEK_FAST) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_vid_gpu_is_lost_(decoder->gpu)) return LNV_ERR_DEVICE_LOST;
    return lnv_vid_seek_shown_(decoder, target_ns, mode, out_actual_ns);
}
