/*
 * Lunivect Media - Synchronized A/V Media Player Engine (T4-MED-02 PR 3, RFC-0019 §5).
 * SPDX-License-Identifier: MIT
 *
 * Key invariants:
 *   - Owner-thread APIs never perform blocking decoder IO (async seek & worker decode).
 *   - Single [media-worker] thread serializes LnvMediaSource reads across video + audio decoders
 *     and NEVER invokes RHI/GPU commands (RFC-0019 §1.4).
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
#define LNV_MP_DEFAULT_VIDEO_Q    4u
#define LNV_MP_PRES_RING_MAX      4u
#define LNV_MP_EVENT_CAP          64u
#define LNV_MP_DEFAULT_SCRUB_NS   50000000LL   /* 50 ms */
#define LNV_MP_DEFAULT_PKT_BYTES  (64u * 1024u * 1024u)
#define LNV_MP_DEFAULT_PKT_NS     2000000000LL /* 2 s */
#define LNV_MP_DEFAULT_MEM_BUDGET (128u * 1024u * 1024u)
#define LNV_MP_AUDIO_CHUNK_FRAMES 2048u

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
#endif
} PresSlot_;

struct LnvMediaPlayer {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    uint64_t            owner_tid;

    LnvGpuDevice       *gpu;
    LnvAudioOutput     *audio_output;
    LnvMediaPlayerFlags flags;
    uint32_t            video_q_cap;
    int64_t             scrub_throttle_ns;
    uint32_t            packet_queue_max_bytes;
    int64_t             packet_queue_max_ns;
    uint32_t            memory_budget_bytes;

    /* Attached borrowed objects */
    LnvMediaSource              *source;
    const LnvMediaSubtitleTrack *subtitle_track;
    uint32_t                     video_track_index;
    uint32_t                     audio_track_index;
    int64_t                      duration_ns;

    /* Owned decoders & audio pipeline */
    LnvMediaVideoDecoder *video_dec;
    LnvMediaAudioDecoder *audio_dec;
    LnvAudioSpec          audio_spec;
    uint8_t              *audio_pcm_buf;
    size_t                audio_pcm_buf_bytes;
    uint32_t              audio_bytes_per_frame;
#if defined(LNV_HAS_AUDIO)
    LnvAudioStream        audio_stream;
    LnvAudioDsp           audio_stretch_dsp;
    bool                  audio_output_bitperfect;
#endif

    /* Synchronization between [owner-thread] and [media-worker] */
    LnvMutex              mtx;
    LnvCondVar            cv_worker;
    LnvThread            *worker;
    bool                  worker_stop;
    bool                  worker_running;

    /* Transport, clock & rate state (guarded by mtx) */
    LnvMediaPlayerState   state;
    uint32_t              generation;
    int64_t               anchor_content_ns;
    int64_t               anchor_host_ns;
    float                 playback_rate;
    float                 volume;
    bool                  user_muted;
    bool                  audio_muted_for_rate;
    bool                  first_frame_emitted;
    bool                  video_eof;
    bool                  audio_eof;
    bool                  audio_eos_marked;
    int64_t               last_av_sync_error_ns;
    bool                  keyframe_fallback;
    uint32_t              late_streak;

    /* Async seek request (coalesced under mtx) */
    bool                  seek_pending;
    int64_t               seek_target_ns;
    LnvMediaSeekMode      seek_mode;
    int64_t               seek_posted_ns;
    int64_t               scrub_last_exec_ns;

    /* Device lost saved state */
    int64_t               resume_pts_ns;
    bool                  resume_was_playing;

    /* Decoded video frame queue (guarded by mtx) */
    LnvMediaVideoFrame   *video_q[LNV_MP_MAX_VIDEO_Q];
    uint32_t              video_q_head;
    uint32_t              video_q_count;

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
        /* Drop oldest non-fatal event; never overwrite ERROR or DEVICE_LOST_PAUSED at head if avoidable. */
        p->ev_head = (p->ev_head + 1u) % LNV_MP_EVENT_CAP;
        p->ev_count--;
    }
    idx = (p->ev_head + p->ev_count) % LNV_MP_EVENT_CAP;
    p->events[idx] = *ev;
    p->ev_count++;
}

static void mp_emit_simple_locked_(LnvMediaPlayer *p, LnvMediaPlayerEventType type,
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
    if (detail != NULL) {
        snprintf(ev.detail, sizeof(ev.detail), "%s", detail);
    }
    mp_push_event_locked_(p, &ev);
}

static void mp_set_state_locked_(LnvMediaPlayer *p, LnvMediaPlayerState next, int64_t pos_ns)
{
    if (p->state == next) return;
    p->state = next;
    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_STATE_CHANGED, pos_ns, LNV_OK, false,
                           LNV_MEDIA_HW_FALLBACK_NONE, NULL);
}

/* ---- Master Clock Evaluation ---------------------------------------------------------------- */

static bool mp_audio_clock_active_locked_(const LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    return p->audio_output != NULL && p->audio_stream.id != 0u &&
           !p->audio_muted_for_rate && !p->audio_output_bitperfect &&
           !p->audio_eof && p->playback_rate >= 0.5f && p->playback_rate <= 2.0f;
#else
    (void)p;
    return false;
#endif
}

static void mp_eval_clock_locked_(const LnvMediaPlayer *p, int64_t eval_h_ns,
                                  int64_t *out_content_ns, LnvMediaClockSource *out_src)
{
    bool audio_master = mp_audio_clock_active_locked_(p);
    *out_src = audio_master ? LNV_MEDIA_CLOCK_AUDIO : LNV_MEDIA_CLOCK_MONOTONIC;

    if (p->state != LNV_MEDIA_PLAYER_PLAYING) {
        *out_content_ns = p->anchor_content_ns;
        return;
    }

#if defined(LNV_HAS_AUDIO)
    if (audio_master) {
        LnvAudioPosition apos;
        memset(&apos, 0, sizeof(apos));
        if (lnv_audio_stream_position(p->audio_output, p->audio_stream, &apos) == LNV_OK) {
            int64_t c = lnv_audio_position_at(&apos, eval_h_ns);
            *out_content_ns = c >= 0 ? c : 0;
            return;
        }
    }
#endif

    {
        int64_t dt = eval_h_ns - p->anchor_host_ns;
        int64_t c = p->anchor_content_ns + (int64_t)((double)dt * (double)p->playback_rate);
        if (c < 0) c = 0;
        if (p->duration_ns > 0 && c > p->duration_ns && (p->flags & LNV_MEDIA_PLAYER_LOOP) == 0u) {
            c = p->duration_ns;
        }
        *out_content_ns = c;
    }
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
                LnvResult r;

                mp_pres_slot_release_(p, slot);
                memset(&td, 0, sizeof(td));
                td.Width = fi->width;
                td.Height = fi->height;
                td.MipLevels = 1u;
                td.ArraySize = 1u; /* ADR-0008: single-slice transit texture for cross-API / Render2D SRV safety */
                td.Format = dxgi_fmt;
                td.SampleDesc.Count = 1u;
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                if (FAILED(ID3D11Device_CreateTexture2D(lnv_gpu_d3d11_device(p->gpu), &td, NULL, &slot->d3d11_transit))) {
                    return LNV_ERR_OUT_OF_MEMORY;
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
            void *ahb = lnv_media_android_frame_ahb_(frame);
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
            r = lnv_gpu_texture_import_vulkan_ahb_plane(p->gpu, &pi, &slot->planes[0]);
            if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
            pi.plane_index = 1u;
            pi.view_format = uv_fmt;
            pi.debug_name = "media_ahb_uv";
            r = lnv_gpu_texture_import_vulkan_ahb_plane(p->gpu, &pi, &slot->planes[1]);
            if (r != LNV_OK) { mp_pres_slot_release_(p, slot); return r; }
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

static void mp_audio_destroy_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    if (p->audio_output != NULL) {
        if (p->audio_stretch_dsp.id != 0u) {
            lnv_audio_dsp_destroy(p->audio_output, p->audio_stretch_dsp);
            p->audio_stretch_dsp.id = 0u;
        }
        if (p->audio_stream.id != 0u) {
            lnv_audio_stream_destroy(p->audio_output, p->audio_stream);
            p->audio_stream.id = 0u;
        }
    }
#endif
    if (p->audio_dec != NULL) {
        lnv_media_audio_decoder_destroy(p->audio_dec);
        p->audio_dec = NULL;
    }
    if (p->audio_pcm_buf != NULL) {
        lnv_free(p->alloc, p->audio_pcm_buf, p->audio_pcm_buf_bytes, 16u);
        p->audio_pcm_buf = NULL;
        p->audio_pcm_buf_bytes = 0u;
    }
    p->audio_bytes_per_frame = 0u;
    p->audio_eos_marked = false;
}

static void mp_audio_apply_rate_and_mute_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    bool rate_out_of_range;
    bool prev_muted_for_rate;
    if (p->audio_output == NULL || p->audio_stream.id == 0u) return;

    rate_out_of_range = (p->playback_rate < 0.5f || p->playback_rate > 2.0f || p->audio_output_bitperfect);
    prev_muted_for_rate = p->audio_muted_for_rate;
    p->audio_muted_for_rate = rate_out_of_range;

    if (rate_out_of_range) {
        if (!p->audio_output_bitperfect) {
            (void)lnv_audio_stream_set_muted(p->audio_output, p->audio_stream, true);
        } else {
            (void)lnv_audio_stream_pause(p->audio_output, p->audio_stream);
        }
        if (!prev_muted_for_rate) {
            int64_t now_ns = lnv_time_now_ns();
            int64_t cns = 0;
            LnvMediaClockSource src;
            lnv_mutex_lock(&p->mtx);
            mp_eval_clock_locked_(p, now_ns, &cns, &src);
            p->anchor_content_ns = cns;
            p->anchor_host_ns = now_ns;
            mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE, cns, LNV_OK, true,
                                   LNV_MEDIA_HW_FALLBACK_NONE,
                                   p->audio_output_bitperfect ? "bitperfect output" : "rate outside [0.5, 2.0]");
            lnv_mutex_unlock(&p->mtx);
        }
        return;
    }

    /* Rate is within [0.5, 2.0] and output is not BITPERFECT. */
    if (fabsf(p->playback_rate - 1.0f) > 0.001f) {
        LnvAudioStretchParams sp;
        memset(&sp, 0, sizeof(sp));
        sp.tempo = p->playback_rate;
        sp.pitch_semitones = 0.0f;
        if (p->audio_stretch_dsp.id == 0u) {
            LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
            dd.kind = LNV_AUDIO_DSP_STRETCH;
            dd.stream = p->audio_stream;
            if (lnv_audio_dsp_create(p->audio_output, &dd, &p->audio_stretch_dsp) == LNV_OK) {
                (void)lnv_audio_dsp_set_stretch(p->audio_output, p->audio_stretch_dsp, &sp);
            }
        } else {
            (void)lnv_audio_dsp_set_bypass(p->audio_output, p->audio_stretch_dsp, false);
            (void)lnv_audio_dsp_set_stretch(p->audio_output, p->audio_stretch_dsp, &sp);
        }
    } else if (p->audio_stretch_dsp.id != 0u) {
        (void)lnv_audio_dsp_set_bypass(p->audio_output, p->audio_stretch_dsp, true);
    }

    (void)lnv_audio_stream_set_gain(p->audio_output, p->audio_stream, p->volume);
    (void)lnv_audio_stream_set_muted(p->audio_output, p->audio_stream, p->user_muted);
    if (prev_muted_for_rate) {
        int64_t now_ns = lnv_time_now_ns();
        int64_t cns = 0;
        LnvMediaClockSource src;
        lnv_mutex_lock(&p->mtx);
        mp_eval_clock_locked_(p, now_ns, &cns, &src);
        p->anchor_content_ns = cns;
        p->anchor_host_ns = now_ns;
        mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE, cns, LNV_OK, false,
                               LNV_MEDIA_HW_FALLBACK_NONE, "audio restored");
        lnv_mutex_unlock(&p->mtx);
    }
#else
    (void)p;
#endif
}

static LnvResult mp_audio_open_owner_(LnvMediaPlayer *p)
{
#if defined(LNV_HAS_AUDIO)
    LnvMediaAudioDecoderDesc ad;
    LnvAudioStreamDesc sd;
    LnvAudioChainInfo ci;
    LnvResult r;
    uint32_t bps;

    mp_audio_destroy_owner_(p);
    if (p->source == NULL || p->audio_output == NULL || p->audio_track_index == UINT32_MAX ||
        p->audio_track_index >= p->source->track_count) {
        return LNV_OK;
    }

    memset(&ci, 0, sizeof(ci));
    p->audio_output_bitperfect = false;
    if (lnv_audio_output_chain_info(p->audio_output, &ci) == LNV_OK) {
        p->audio_output_bitperfect = (ci.mode == LNV_AUDIO_MODE_BITPERFECT || ci.is_bitperfect);
    }

    memset(&ad, 0, sizeof(ad));
    ad.size = (uint32_t)sizeof(ad);
    ad.track_index = p->audio_track_index;
    ad.output_format = p->audio_output_bitperfect ? LNV_AUDIO_FMT_UNKNOWN : LNV_AUDIO_FMT_F32;
    r = lnv_media_audio_decoder_create_for_player_(p->source, &ad, &p->audio_dec);
    if (r != LNV_OK) return r;

    r = lnv_media_audio_decoder_spec(p->audio_dec, &p->audio_spec);
    if (r != LNV_OK) { mp_audio_destroy_owner_(p); return r; }

    bps = (p->audio_spec.format == LNV_AUDIO_FMT_S16) ? 2u : 4u;
    p->audio_bytes_per_frame = bps * p->audio_spec.channels;
    p->audio_pcm_buf_bytes = (size_t)LNV_MP_AUDIO_CHUNK_FRAMES * (size_t)p->audio_bytes_per_frame;
    p->audio_pcm_buf = (uint8_t *)lnv_alloc(p->alloc, p->audio_pcm_buf_bytes, 16u);
    if (p->audio_pcm_buf == NULL) { mp_audio_destroy_owner_(p); return LNV_ERR_OUT_OF_MEMORY; }

    sd = lnv_audio_stream_desc_default();
    sd.source_spec = p->audio_spec;
    sd.initial_gain = p->audio_output_bitperfect ? 1.0f : p->volume;
    r = lnv_audio_stream_create(p->audio_output, &sd, &p->audio_stream);
    if (r != LNV_OK) { mp_audio_destroy_owner_(p); return r; }

    p->audio_eof = false;
    p->audio_eos_marked = false;
    mp_audio_apply_rate_and_mute_owner_(p);
    return LNV_OK;
#else
    (void)p;
    return LNV_OK;
#endif
}

/* ---- Worker Step (runs on [media-worker] OR synchronously inside step_manual) --------------- */

static LnvResult mp_worker_exec_seek_(LnvMediaPlayer *p, int64_t target_ns, LnvMediaSeekMode mode, bool is_loop)
{
    int64_t landed_ns = target_ns < 0 ? 0 : target_ns;
    LnvMediaSeekMode dec_mode = (mode == LNV_MEDIA_SEEK_SCRUB) ? LNV_MEDIA_SEEK_FAST : mode;
    LnvMediaVideoFrame *first_frame = NULL;
    LnvResult r = LNV_OK;

    if (p->video_dec != NULL) {
        r = lnv_media_video_decoder_seek_worker_(p->video_dec, landed_ns, dec_mode, &landed_ns);
        if (r != LNV_OK) return r;
        r = lnv_media_video_decoder_read_frame_worker_(p->video_dec, &first_frame);
        if (r != LNV_OK) return r;
        if (first_frame != NULL) {
            landed_ns = first_frame->info.pts_ns;
        }
    }

#if defined(LNV_HAS_AUDIO)
    if (p->audio_dec != NULL && p->audio_output != NULL && p->audio_stream.id != 0u) {
        uint64_t aframe = (uint64_t)(((double)landed_ns * (double)p->audio_spec.sample_rate) / 1e9 + 0.5);
        (void)lnv_media_audio_decoder_seek(p->audio_dec, aframe, LNV_MEDIA_SEEK_EXACT, NULL);
        (void)lnv_audio_stream_seek_reset(p->audio_output, p->audio_stream, landed_ns);
    }
#endif

    lnv_mutex_lock(&p->mtx);
    mp_video_q_clear_locked_(p);
    p->video_eof = (first_frame == NULL && p->video_dec != NULL);
    p->audio_eof = (p->audio_dec == NULL);
    p->audio_eos_marked = false;
    p->late_streak = 0u;
    if (first_frame != NULL) {
        (void)mp_video_q_push_locked_(p, first_frame);
    }
    p->anchor_content_ns = landed_ns;
    p->anchor_host_ns = lnv_time_now_ns();
    p->generation++;
    if (!p->first_frame_emitted && first_frame != NULL) {
        p->first_frame_emitted = true;
        mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_FIRST_FRAME_READY, landed_ns, LNV_OK, false,
                               LNV_MEDIA_HW_FALLBACK_NONE, NULL);
    }
    if (!is_loop) {
        mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_SEEK_COMPLETED, landed_ns, LNV_OK, false,
                               LNV_MEDIA_HW_FALLBACK_NONE, NULL);
    }
    lnv_mutex_unlock(&p->mtx);
    return LNV_OK;
}

static LnvResult mp_worker_pump_audio_(LnvMediaPlayer *p, uint32_t max_audio_frames)
{
#if defined(LNV_HAS_AUDIO)
    uint32_t remaining = max_audio_frames;
    if (p->audio_dec == NULL || p->audio_output == NULL || p->audio_stream.id == 0u || p->audio_eof) {
        return LNV_OK;
    }
    while (remaining > 0u) {
        uint32_t avail = lnv_audio_stream_writable_frames(p->audio_output, p->audio_stream);
        uint32_t req;
        uint32_t got = 0u;
        LnvResult r;
        if (avail == 0u) break;
        req = avail < remaining ? avail : remaining;
        if (req > LNV_MP_AUDIO_CHUNK_FRAMES) req = LNV_MP_AUDIO_CHUNK_FRAMES;
        r = lnv_media_audio_decoder_read_frames(p->audio_dec, p->audio_pcm_buf, req, &got);
        if (r != LNV_OK) return r;
        if (got == 0u) {
            if (!p->audio_eos_marked) {
                (void)lnv_audio_stream_mark_eos(p->audio_output, p->audio_stream);
                p->audio_eos_marked = true;
            }
            lnv_mutex_lock(&p->mtx);
            p->audio_eof = true;
            lnv_mutex_unlock(&p->mtx);
            break;
        }
        (void)lnv_audio_stream_write_pcm(p->audio_output, p->audio_stream, p->audio_pcm_buf, got, NULL);
        remaining -= got;
    }
    return LNV_OK;
#else
    (void)p; (void)max_audio_frames;
    return LNV_OK;
#endif
}

static LnvResult mp_worker_step_once_(LnvMediaPlayer *p, uint32_t max_video_frames,
                                      uint32_t max_audio_frames, bool *out_did_work)
{
    bool do_seek = false;
    int64_t seek_target = 0;
    LnvMediaSeekMode seek_mode = LNV_MEDIA_SEEK_EXACT;
    uint32_t v_decoded = 0u;
    int64_t now_ns = lnv_time_now_ns();
    bool did_work = false;
    LnvResult r = LNV_OK;

    if (out_did_work != NULL) *out_did_work = false;

    /* 1. Check pending async seek (with SCRUB throttling). */
    lnv_mutex_lock(&p->mtx);
    if (p->seek_pending) {
        if (p->seek_mode != LNV_MEDIA_SEEK_SCRUB ||
            (now_ns - p->scrub_last_exec_ns) >= p->scrub_throttle_ns) {
            do_seek = true;
            seek_target = p->seek_target_ns;
            seek_mode = p->seek_mode;
            p->seek_pending = false;
            if (seek_mode == LNV_MEDIA_SEEK_SCRUB) {
                p->scrub_last_exec_ns = now_ns;
            }
        }
    }
    lnv_mutex_unlock(&p->mtx);

    if (do_seek) {
        did_work = true;
        r = mp_worker_exec_seek_(p, seek_target, seek_mode, false);
        if (r != LNV_OK) {
            lnv_mutex_lock(&p->mtx);
            mp_set_state_locked_(p, LNV_MEDIA_PLAYER_ERROR, p->anchor_content_ns);
            mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_ERROR, p->anchor_content_ns, r, false,
                                   LNV_MEDIA_HW_FALLBACK_NONE, "seek failed");
            lnv_mutex_unlock(&p->mtx);
            return r;
        }
    }

    /* 2. Pump audio frames. */
    if (max_audio_frames > 0u) {
        r = mp_worker_pump_audio_(p, max_audio_frames);
        if (r != LNV_OK) {
            lnv_mutex_lock(&p->mtx);
            mp_set_state_locked_(p, LNV_MEDIA_PLAYER_ERROR, p->anchor_content_ns);
            mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_ERROR, p->anchor_content_ns, r, false,
                                   LNV_MEDIA_HW_FALLBACK_NONE, "audio decode failed");
            lnv_mutex_unlock(&p->mtx);
            return r;
        }
    }

    /* 3. Decode video frames into bounded video_q. */
    while (v_decoded < max_video_frames && p->video_dec != NULL) {
        bool can_decode = false;
        bool want_kf_jump = false;
        int64_t kf_target_ns = 0;

        lnv_mutex_lock(&p->mtx);
        if (p->seek_pending || p->worker_stop ||
            p->state == LNV_MEDIA_PLAYER_IDLE ||
            p->state == LNV_MEDIA_PLAYER_DEVICE_LOST ||
            p->state == LNV_MEDIA_PLAYER_ERROR ||
            p->state == LNV_MEDIA_PLAYER_ENDED) {
            can_decode = false;
        } else if (!p->video_eof && p->video_q_count < p->video_q_cap) {
            can_decode = true;
            if (p->keyframe_fallback && p->state == LNV_MEDIA_PLAYER_PLAYING && p->playback_rate > 2.0f) {
                LnvMediaClockSource csrc;
                mp_eval_clock_locked_(p, lnv_time_now_ns(), &kf_target_ns, &csrc);
                want_kf_jump = true;
            }
        }
        lnv_mutex_unlock(&p->mtx);

        if (!can_decode) break;

        if (want_kf_jump) {
            (void)lnv_media_video_decoder_seek_worker_(p->video_dec, kf_target_ns, LNV_MEDIA_SEEK_FAST, NULL);
        }

        {
            LnvMediaVideoFrame *f = NULL;
            r = lnv_media_video_decoder_read_frame_worker_(p->video_dec, &f);
            if (r != LNV_OK) {
                lnv_mutex_lock(&p->mtx);
                if (r != LNV_ERR_DEVICE_LOST) {
                    mp_set_state_locked_(p, LNV_MEDIA_PLAYER_ERROR, p->anchor_content_ns);
                    mp_emit_simple_locked_(p, LNV_MEDIA_EVENT_ERROR, p->anchor_content_ns, r, false,
                                           LNV_MEDIA_HW_FALLBACK_NONE, "video decode failed");
                }
                lnv_mutex_unlock(&p->mtx);
                return r;
            }
            did_work = true;
            v_decoded++;

            if (f == NULL) {
                bool should_loop = false;
                lnv_mutex_lock(&p->mtx);
                p->video_eof = true;
                if ((p->flags & LNV_MEDIA_PLAYER_LOOP) != 0u && p->state == LNV_MEDIA_PLAYER_PLAYING) {
                    should_loop = true;
                }
                lnv_mutex_unlock(&p->mtx);

                if (should_loop) {
                    r = mp_worker_exec_seek_(p, 0, LNV_MEDIA_SEEK_FAST, true);
                    if (r != LNV_OK) return r;
                }
                break;
            }

            lnv_mutex_lock(&p->mtx);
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

        lnv_mutex_lock(&p->mtx);
        stop = p->worker_stop;
        lnv_mutex_unlock(&p->mtx);
        if (stop) break;

        (void)mp_worker_step_once_(p, 1u, LNV_MP_AUDIO_CHUNK_FRAMES, &did_work);
        if (!did_work) {
            lnv_mutex_lock(&p->mtx);
            /* Re-check queue room under lock so a broadcast from acquire_frame cannot be lost. */
            if (!p->worker_stop && !p->seek_pending &&
                !(p->video_dec != NULL && !p->video_eof && p->video_q_count < p->video_q_cap)) {
                (void)lnv_cond_wait_timeout(&p->cv_worker, &p->mtx, wait_ns);
            }
            lnv_mutex_unlock(&p->mtx);
        }
    }
}

static LnvResult mp_worker_start_(LnvMediaPlayer *p)
{
    if ((p->flags & LNV_MEDIA_PLAYER_MANUAL) != 0u || p->worker_running) return LNV_OK;
    lnv_mutex_lock(&p->mtx);
    p->worker_stop = false;
    lnv_mutex_unlock(&p->mtx);
    {
        LnvResult r = lnv_thread_create(p->alloc, mp_worker_thread_fn_, p, "media-worker", &p->worker);
        if (r != LNV_OK) return r;
        p->worker_running = true;
    }
    return LNV_OK;
}

static void mp_worker_stop_and_join_(LnvMediaPlayer *p)
{
    if (!p->worker_running) return;
    lnv_mutex_lock(&p->mtx);
    p->worker_stop = true;
    lnv_cond_broadcast(&p->cv_worker);
    lnv_mutex_unlock(&p->mtx);
    if (p->source != NULL) {
        lnv_mr_cancel_(&p->source->reader);
    }
    lnv_thread_join(p->worker);
    p->worker = NULL;
    p->worker_running = false;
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
    vd.prefer_hardware = ((p->flags & LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO) == 0u) && (p->gpu != NULL);
    vd.allow_software_fallback = true;

    r = lnv_media_video_decoder_create_for_player_(p->source, &vd, &p->video_dec);
    if (r != LNV_OK) return r;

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

    if (out_player != NULL) *out_player = NULL;
    if (ctx == NULL || out_player == NULL) return LNV_ERR_INVALID_ARGUMENT;

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    if (desc != NULL) {
        if (desc->size < offsetof(LnvMediaPlayerDesc, flags) + sizeof(LnvMediaPlayerFlags)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = *desc;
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
    if (d.audio_output != NULL) {
#if !defined(LNV_HAS_AUDIO)
        return LNV_ERR_UNSUPPORTED;
#endif
    }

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

LnvResult lnv_media_player_open(LnvMediaPlayer *player, LnvMediaSource *source)
{
    LnvResult r;
    if (player == NULL || source == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;

    if (lnv_atomic_load_u32(&source->attached_to_feeder, LNV_ORDER_ACQUIRE) != 0u ||
        lnv_atomic_load_u32(&source->attached_to_player, LNV_ORDER_ACQUIRE) != 0u ||
        source->active_decoder != NULL || source->active_video_decoder != NULL) {
        return LNV_ERR_BUSY;
    }
    if (source->video_track_count == 0u && source->track_count == 0u) {
        return LNV_ERR_INVALID_DATA;
    }

    lnv_media_player_close(player);

    lnv_atomic_store_u32(&source->attached_to_player, 1u, LNV_ORDER_RELEASE);
    player->source = source;
    player->video_track_index = source->video_track_count > 0u ? 0u : UINT32_MAX;
    player->audio_track_index = (source->track_count > 0u && player->audio_output != NULL) ? 0u : UINT32_MAX;

    player->duration_ns = 0;
    if (source->video_track_count > 0u && source->video_tracks != NULL) {
        player->duration_ns = source->video_tracks[0].duration_ns;
    }
    if (source->track_count > 0u && source->track.duration_ns > player->duration_ns) {
        player->duration_ns = source->track.duration_ns;
    }

    player->anchor_content_ns = 0;
    player->anchor_host_ns = lnv_time_now_ns();
    player->first_frame_emitted = false;
    player->video_eof = (player->video_track_index == UINT32_MAX);
    player->audio_eof = (player->audio_track_index == UINT32_MAX);
    player->keyframe_fallback = false;
    player->late_streak = 0u;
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
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_READY, 0);
    lnv_mutex_unlock(&player->mtx);

    r = mp_worker_start_(player);
    if (r != LNV_OK) {
        lnv_media_player_close(player);
        return r;
    }
    return LNV_OK;
}

void lnv_media_player_close(LnvMediaPlayer *player)
{
    if (player == NULL) return;
    mp_worker_stop_and_join_(player);
    mp_pres_ring_destroy_all_(player);
    mp_audio_destroy_owner_(player);
    if (player->video_dec != NULL) {
        lnv_media_video_decoder_destroy(player->video_dec);
        player->video_dec = NULL;
    }

    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    player->seek_pending = false;
    player->first_frame_emitted = false;
    player->video_eof = false;
    player->audio_eof = false;
    player->keyframe_fallback = false;
    player->late_streak = 0u;
    player->anchor_content_ns = 0;
    player->anchor_host_ns = 0;
    player->duration_ns = 0;
    player->video_track_index = UINT32_MAX;
    player->audio_track_index = UINT32_MAX;
    if (player->state != LNV_MEDIA_PLAYER_IDLE) {
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_IDLE, 0);
    }
    lnv_mutex_unlock(&player->mtx);

    if (player->source != NULL) {
        lnv_atomic_store_u32(&player->source->attached_to_player, 0u, LNV_ORDER_RELEASE);
        player->source = NULL;
    }
}

LnvResult lnv_media_player_select_video_track(LnvMediaPlayer *player, uint32_t track_index)
{
    LnvResult r;
    bool was_running;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL) return LNV_ERR_PRECONDITION;
    if (track_index != UINT32_MAX && track_index >= player->source->video_track_count) {
        return LNV_ERR_NOT_FOUND;
    }

    was_running = player->worker_running;
    mp_worker_stop_and_join_(player);
    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    lnv_mutex_unlock(&player->mtx);

    player->video_track_index = track_index;
    r = mp_open_video_decoder_owner_(player);
    if (r != LNV_OK) return r;

    lnv_mutex_lock(&player->mtx);
    player->video_eof = (player->video_dec == NULL);
    player->generation++;
    if (player->video_dec != NULL && player->anchor_content_ns > 0) {
        player->seek_pending = true;
        player->seek_target_ns = player->anchor_content_ns;
        player->seek_mode = LNV_MEDIA_SEEK_EXACT;
    }
    lnv_mutex_unlock(&player->mtx);

    if (was_running) {
        r = mp_worker_start_(player);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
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

    was_running = player->worker_running;
    mp_worker_stop_and_join_(player);
    player->audio_track_index = track_index;
    r = mp_audio_open_owner_(player);
    if (r != LNV_OK) return r;

    lnv_mutex_lock(&player->mtx);
    player->audio_eof = (player->audio_dec == NULL);
    player->generation++;
    lnv_mutex_unlock(&player->mtx);

    if (was_running) {
        r = mp_worker_start_(player);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

LnvResult lnv_media_player_set_subtitle_track(LnvMediaPlayer *player,
                                              const LnvMediaSubtitleTrack *track)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    player->subtitle_track = track;
    return LNV_OK;
}

LnvResult lnv_media_player_play(LnvMediaPlayer *player)
{
    int64_t now_ns;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL || player->state == LNV_MEDIA_PLAYER_IDLE ||
        player->state == LNV_MEDIA_PLAYER_DEVICE_LOST || player->state == LNV_MEDIA_PLAYER_ERROR) {
        return LNV_ERR_PRECONDITION;
    }

    now_ns = lnv_time_now_ns();
    lnv_mutex_lock(&player->mtx);
    if (player->state == LNV_MEDIA_PLAYER_ENDED) {
        player->seek_pending = true;
        player->seek_target_ns = 0;
        player->seek_mode = LNV_MEDIA_SEEK_FAST;
        player->anchor_content_ns = 0;
        player->video_eof = false;
        player->audio_eof = (player->audio_dec == NULL);
    }
    player->anchor_host_ns = now_ns;
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PLAYING, player->anchor_content_ns);
    lnv_cond_broadcast(&player->cv_worker);
    lnv_mutex_unlock(&player->mtx);

#if defined(LNV_HAS_AUDIO)
    if (player->audio_output != NULL && player->audio_stream.id != 0u && !player->audio_muted_for_rate) {
        (void)lnv_audio_stream_play(player->audio_output, player->audio_stream);
    }
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_pause(LnvMediaPlayer *player)
{
    int64_t now_ns;
    int64_t cns = 0;
    LnvMediaClockSource src;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL || player->state == LNV_MEDIA_PLAYER_IDLE) {
        return LNV_ERR_PRECONDITION;
    }

    now_ns = lnv_time_now_ns();
    lnv_mutex_lock(&player->mtx);
    mp_eval_clock_locked_(player, now_ns, &cns, &src);
    player->anchor_content_ns = cns;
    player->anchor_host_ns = now_ns;
    if (player->state == LNV_MEDIA_PLAYER_PLAYING || player->state == LNV_MEDIA_PLAYER_BUFFERING) {
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PAUSED, cns);
    }
    lnv_mutex_unlock(&player->mtx);

#if defined(LNV_HAS_AUDIO)
    if (player->audio_output != NULL && player->audio_stream.id != 0u) {
        (void)lnv_audio_stream_pause(player->audio_output, player->audio_stream);
    }
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_stop(LnvMediaPlayer *player)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->source == NULL || player->state == LNV_MEDIA_PLAYER_IDLE) {
        return LNV_ERR_PRECONDITION;
    }

#if defined(LNV_HAS_AUDIO)
    if (player->audio_output != NULL && player->audio_stream.id != 0u) {
        (void)lnv_audio_stream_stop(player->audio_output, player->audio_stream);
    }
#endif

    lnv_mutex_lock(&player->mtx);
    player->anchor_content_ns = 0;
    player->anchor_host_ns = lnv_time_now_ns();
    player->seek_pending = true;
    player->seek_target_ns = 0;
    player->seek_mode = LNV_MEDIA_SEEK_FAST;
    player->video_eof = false;
    player->audio_eof = (player->audio_dec == NULL);
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_READY, 0);
    lnv_cond_broadcast(&player->cv_worker);
    lnv_mutex_unlock(&player->mtx);
    return LNV_OK;
}

LnvResult lnv_media_player_seek(LnvMediaPlayer *player, int64_t target_ns, LnvMediaSeekMode mode)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (mode != LNV_MEDIA_SEEK_EXACT && mode != LNV_MEDIA_SEEK_FAST && mode != LNV_MEDIA_SEEK_SCRUB) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (player->source == NULL || player->state == LNV_MEDIA_PLAYER_IDLE ||
        player->state == LNV_MEDIA_PLAYER_DEVICE_LOST) {
        return LNV_ERR_PRECONDITION;
    }
    if (!player->source->reader.is_seekable) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (target_ns < 0) target_ns = 0;

    lnv_mutex_lock(&player->mtx);
    /* Coalesce pending seeks: EXACT/FAST always immediately override any pending SCRUB. */
    player->seek_pending = true;
    player->seek_target_ns = target_ns;
    player->seek_mode = mode;
    player->seek_posted_ns = lnv_time_now_ns();
    player->anchor_content_ns = target_ns;
    player->anchor_host_ns = player->seek_posted_ns;
    if (player->state == LNV_MEDIA_PLAYER_ENDED) {
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PAUSED, target_ns);
    }
    lnv_cond_broadcast(&player->cv_worker);
    lnv_mutex_unlock(&player->mtx);
    return LNV_OK;
}

LnvResult lnv_media_player_set_rate(LnvMediaPlayer *player, float rate)
{
    int64_t now_ns;
    int64_t cns = 0;
    LnvMediaClockSource src;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (!(rate >= 0.25f && rate <= 4.0f)) return LNV_ERR_INVALID_ARGUMENT;

    now_ns = lnv_time_now_ns();
    lnv_mutex_lock(&player->mtx);
    mp_eval_clock_locked_(player, now_ns, &cns, &src);
    player->anchor_content_ns = cns;
    player->anchor_host_ns = now_ns;
    player->playback_rate = rate;
    if (rate <= 2.0f && player->keyframe_fallback) {
        player->keyframe_fallback = false;
        player->late_streak = 0u;
        mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_KEYFRAME_FALLBACK, cns, LNV_OK, false,
                               LNV_MEDIA_HW_FALLBACK_NONE, "rate <= 2.0x");
    }
    lnv_mutex_unlock(&player->mtx);

    mp_audio_apply_rate_and_mute_owner_(player);
    return LNV_OK;
}

LnvResult lnv_media_player_set_volume(LnvMediaPlayer *player, float gain)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (!(gain >= 0.0f) || isinf(gain) || isnan(gain)) return LNV_ERR_INVALID_ARGUMENT;
    player->volume = gain;
#if defined(LNV_HAS_AUDIO)
    if (player->audio_output != NULL && player->audio_stream.id != 0u && !player->audio_output_bitperfect) {
        (void)lnv_audio_stream_set_gain(player->audio_output, player->audio_stream, gain);
    }
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_set_muted(LnvMediaPlayer *player, bool muted)
{
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    player->user_muted = muted;
#if defined(LNV_HAS_AUDIO)
    if (player->audio_output != NULL && player->audio_stream.id != 0u && !player->audio_output_bitperfect) {
        (void)lnv_audio_stream_set_muted(player->audio_output, player->audio_stream,
                                         muted || player->audio_muted_for_rate);
    }
#endif
    return LNV_OK;
}

LnvResult lnv_media_player_position(const LnvMediaPlayer *player, LnvMediaPosition *out_pos)
{
    LnvMediaPlayer *mp = (LnvMediaPlayer *)(uintptr_t)player;
    int64_t now_ns;
    int64_t cns = 0;
    LnvMediaClockSource src = LNV_MEDIA_CLOCK_MONOTONIC;

    if (player == NULL || out_pos == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;

    now_ns = lnv_time_now_ns();
    memset(out_pos, 0, sizeof(*out_pos));
    lnv_mutex_lock(&mp->mtx);
    mp_eval_clock_locked_(player, now_ns, &cns, &src);
    out_pos->content_ns = cns;
    out_pos->host_time_ns = now_ns;
    out_pos->duration_ns = player->duration_ns;
    out_pos->generation = player->generation;
    out_pos->playback_rate = (player->state == LNV_MEDIA_PLAYER_PLAYING) ? player->playback_rate : 0.0f;
    out_pos->clock_source = src;
    out_pos->av_sync_error_ns = player->last_av_sync_error_ns;
    out_pos->state = player->state;
    lnv_mutex_unlock(&mp->mtx);
    return LNV_OK;
}

bool lnv_media_player_poll_event(LnvMediaPlayer *player, LnvMediaPlayerEvent *out_event)
{
    bool has = false;
    if (player == NULL || out_event == NULL) return false;
    if (!mp_is_owner_(player)) return false;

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

LnvResult lnv_media_player_acquire_frame(LnvMediaPlayer *player, int64_t t_present_ns,
                                         LnvMediaPresentedFrame *out_frame)
{
    int64_t eval_h_ns;
    int64_t target_content_ns = 0;
    LnvMediaClockSource csrc = LNV_MEDIA_CLOCK_MONOTONIC;
    LnvMediaVideoFrame *chosen = NULL;
    uint32_t cur_gen = 0u;
    bool hit_ended = false;

    if (player == NULL || out_frame == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    memset(out_frame, 0, sizeof(*out_frame));

#if defined(LNV_HAS_GPU)
    if (player->gpu != NULL && lnv_gpu_device_is_lost(player->gpu)) {
        return LNV_ERR_DEVICE_LOST;
    }
#endif
    if (player->state == LNV_MEDIA_PLAYER_IDLE || player->state == LNV_MEDIA_PLAYER_DEVICE_LOST) {
        return LNV_OK;
    }

    eval_h_ns = (t_present_ns > 0) ? t_present_ns : lnv_time_now_ns();

    /* Select the newest frame in video_q whose pts_ns <= target_content_ns (or first frame if none presented yet). */
    lnv_mutex_lock(&player->mtx);
    mp_eval_clock_locked_(player, eval_h_ns, &target_content_ns, &csrc);
    cur_gen = player->generation;

    while (player->video_q_count > 0u) {
        LnvMediaVideoFrame *head = mp_video_q_peek_locked_(player);
        bool take = false;
        if (chosen == NULL &&
            (!player->current_presented.has_frame || player->current_presented.generation != cur_gen)) {
            take = true;
        } else if (player->state == LNV_MEDIA_PLAYER_PLAYING && head->info.pts_ns <= target_content_ns) {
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
    } else if (player->state == LNV_MEDIA_PLAYER_PLAYING && player->video_eof &&
               player->video_q_count == 0u &&
               (player->audio_dec == NULL || player->audio_eof) &&
               (player->flags & LNV_MEDIA_PLAYER_LOOP) == 0u) {
        if (player->duration_ns <= 0 || target_content_ns >= player->duration_ns) {
            hit_ended = true;
            player->anchor_content_ns = player->duration_ns > 0 ? player->duration_ns : target_content_ns;
            player->anchor_host_ns = eval_h_ns;
            mp_set_state_locked_(player, LNV_MEDIA_PLAYER_ENDED, player->anchor_content_ns);
            mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_ENDED, player->anchor_content_ns, LNV_OK, false,
                                   LNV_MEDIA_HW_FALLBACK_NONE, NULL);
        }
    }
    lnv_cond_broadcast(&player->cv_worker);
    lnv_mutex_unlock(&player->mtx);
    (void)hit_ended;

    if (chosen == NULL) {
        /* Steady-state reuse across high-refresh display vblanks: zero upload/copy, zero allocation. */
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
        pf.frame_serial = ++player->frame_serial;
        pf.pts_ns = fi.pts_ns;
        pf.duration_ns = fi.duration_ns;
        pf.generation = cur_gen;
        pf.display_width = fi.display_width > 0u ? fi.display_width : fi.width;
        pf.display_height = fi.display_height > 0u ? fi.display_height : fi.height;

#if defined(LNV_HAS_GPU)
        if (player->gpu != NULL) {
            uint64_t completed = lnv_gpu_completed_frame(player->gpu);
            uint64_t cur_gpu_frame = lnv_gpu_current_frame(player->gpu);
            uint32_t chosen_slot = player->pres_cursor;
            uint32_t i;
            LnvResult r;

            for (i = 0u; i < player->pres_ring_count; ++i) {
                uint32_t cand = (player->pres_cursor + i) % player->pres_ring_count;
                if (player->pres_ring[cand].last_used_frame <= completed) {
                    chosen_slot = cand;
                    break;
                }
            }

            r = mp_pres_slot_upload_or_copy_(player, &player->pres_ring[chosen_slot], chosen, &fi);
            if (r != LNV_OK) {
                lnv_media_video_frame_release(chosen);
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
            pf.yuv.width = fi.width;
            pf.yuv.height = fi.height;
        }
#endif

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
    int64_t cns = 0;
    LnvMediaClockSource src = LNV_MEDIA_CLOCK_MONOTONIC;
    const LnvMediaSubtitleTrack *track;

    if (player == NULL || out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (max_cues > 0u && out_cues == NULL) return LNV_ERR_INVALID_ARGUMENT;

    *out_count = 0u;
    track = player->subtitle_track;
    if (track == NULL) return LNV_OK;

    if (t_present_ns == 0) t_present_ns = lnv_time_now_ns();
    lnv_mutex_lock(&mp->mtx);
    mp_eval_clock_locked_(player, t_present_ns, &cns, &src);
    lnv_mutex_unlock(&mp->mtx);
    return lnv_media_subtitle_query(track, cns, out_cues, max_cues, out_count);
}

LnvResult lnv_media_player_on_device_lost(LnvMediaPlayer *player)
{
    int64_t now_ns;
    int64_t cns = 0;
    LnvMediaClockSource src;

    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;

    now_ns = lnv_time_now_ns();
    lnv_mutex_lock(&player->mtx);
    mp_eval_clock_locked_(player, now_ns, &cns, &src);
    player->resume_pts_ns = cns;
    player->resume_was_playing = (player->state == LNV_MEDIA_PLAYER_PLAYING ||
                                  player->state == LNV_MEDIA_PLAYER_BUFFERING);
    player->anchor_content_ns = cns;
    player->anchor_host_ns = now_ns;
    lnv_mutex_unlock(&player->mtx);

    /* Synchronously halt worker thread before touching any GPU / DXVA object (RFC-0019 §5.3.3). */
    mp_worker_stop_and_join_(player);

#if defined(LNV_HAS_AUDIO)
    if (player->audio_output != NULL && player->audio_stream.id != 0u) {
        (void)lnv_audio_stream_pause(player->audio_output, player->audio_stream);
    }
#endif

    /* Destroy all GPU presentation textures and GPU-bound video decoder before lnv_gpu_device_recover. */
    mp_pres_ring_destroy_all_(player);
    if (player->video_dec != NULL) {
        lnv_media_video_decoder_destroy(player->video_dec);
        player->video_dec = NULL;
    }

    lnv_mutex_lock(&player->mtx);
    mp_video_q_clear_locked_(player);
    player->seek_pending = false;
    mp_set_state_locked_(player, LNV_MEDIA_PLAYER_DEVICE_LOST, cns);
    mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_DEVICE_LOST_PAUSED, cns, LNV_OK, true,
                           LNV_MEDIA_HW_FALLBACK_NONE, "GPU device lost");
    lnv_mutex_unlock(&player->mtx);
    return LNV_OK;
}

LnvResult lnv_media_player_on_device_restored(LnvMediaPlayer *player)
{
    LnvResult r;
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if (player->state != LNV_MEDIA_PLAYER_DEVICE_LOST) return LNV_ERR_PRECONDITION;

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
    if (r != LNV_OK) return r;

    /* Seek exact to resume_pts_ns and restore playback state (RFC-0019 §5.3.3). */
    r = mp_worker_exec_seek_(player, player->resume_pts_ns, LNV_MEDIA_SEEK_EXACT, true);
    if (r != LNV_OK) return r;

    lnv_mutex_lock(&player->mtx);
    if (player->resume_was_playing) {
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PLAYING, player->anchor_content_ns);
    } else {
        mp_set_state_locked_(player, LNV_MEDIA_PLAYER_PAUSED, player->anchor_content_ns);
    }
    mp_emit_simple_locked_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, player->anchor_content_ns, LNV_OK, false,
                           LNV_MEDIA_HW_FALLBACK_NONE, "GPU device restored");
    lnv_mutex_unlock(&player->mtx);

#if defined(LNV_HAS_AUDIO)
    if (player->resume_was_playing && player->audio_output != NULL &&
        player->audio_stream.id != 0u && !player->audio_muted_for_rate) {
        (void)lnv_audio_stream_play(player->audio_output, player->audio_stream);
    }
#endif

    return mp_worker_start_(player);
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
    if (player == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!mp_is_owner_(player)) return LNV_ERR_WRONG_THREAD;
    if ((player->flags & LNV_MEDIA_PLAYER_MANUAL) == 0u) return LNV_ERR_PRECONDITION;
    if (player->source == NULL || player->state == LNV_MEDIA_PLAYER_IDLE ||
        player->state == LNV_MEDIA_PLAYER_DEVICE_LOST) {
        return LNV_ERR_PRECONDITION;
    }
    return mp_worker_step_once_(player, max_video_frames, max_audio_frames, NULL);
}
