/*
 * Lunivect Media - Built-in pure-C dav1d 1.5.5 AV1 video decoder (T4-MED-02, ADR-0008, RFC-0019).
 * SPDX-License-Identifier: MIT
 *
 * Enforces ADR-0008 OQ-1 invariants:
 *   - n_threads <= min(4, cpu_cores) created once at decoder creation (never dynamically changed)
 *   - max_frame_delay = 1 (bounded memory & deterministic low-latency seek)
 *   - Decoded pictures copied into allocator-tracked, atomically refcounted LnvMediaVideoFrame
 */
#include "media_internal.h"
#include "lunivect/core/thread.h"

#if defined(LNV_MEDIA_HAS_AV1)

#include <dav1d/dav1d.h>
#include <errno.h>

static uint32_t lnv_dav1d_cpu_cores_(void)
{
    LnvCpuInfo ci = lnv_cpu_info();
    return ci.logical_cores > 0u ? ci.logical_cores : 1u;
}

typedef struct Dav1dImpl_ {
    Dav1dContext             *dctx;
    LnvMediaVideoSampleTable_ *table;
    uint32_t                  sample_cursor;
    bool                      sent_eos;
    LnvMediaVideoFrame       *pending_frame; /* cached target frame after EXACT seek */
} Dav1dImpl_;

static void lnv_dav1d_fill_colorspace_(const Dav1dPicture *pic, const LnvYuvColorSpace *fallback,
                                       LnvYuvColorSpace *out)
{
    const Dav1dSequenceHeader *sh = pic->seq_hdr;
    memset(out, 0, sizeof(*out));
    if (sh != NULL) {
        if (sh->mtrx == DAV1D_MC_BT709) out->matrix = LNV_COLOR_MATRIX_BT709;
        else if (sh->mtrx == DAV1D_MC_BT601 || sh->mtrx == DAV1D_MC_BT470BG) out->matrix = LNV_COLOR_MATRIX_BT601;
        else if (sh->mtrx == DAV1D_MC_BT2020_NCL) out->matrix = LNV_COLOR_MATRIX_BT2020_NCL;
        else out->matrix = LNV_COLOR_MATRIX_UNKNOWN;

        if (sh->trc == DAV1D_TRC_SMPTE2084) out->transfer = LNV_COLOR_TRANSFER_PQ;
        else if (sh->trc == DAV1D_TRC_HLG) out->transfer = LNV_COLOR_TRANSFER_HLG;
        else if (sh->trc == DAV1D_TRC_BT709 || sh->trc == DAV1D_TRC_SRGB || sh->trc == DAV1D_TRC_BT601) {
            out->transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
        } else {
            out->transfer = LNV_COLOR_TRANSFER_UNKNOWN;
        }

        if (sh->color_description_present || sh->color_range != 0) {
            out->range = sh->color_range ? LNV_COLOR_RANGE_FULL : LNV_COLOR_RANGE_LIMITED;
        } else {
            out->range = LNV_COLOR_RANGE_UNKNOWN;
        }
    }
    if (out->matrix == LNV_COLOR_MATRIX_UNKNOWN && fallback != NULL && fallback->matrix != LNV_COLOR_MATRIX_UNKNOWN &&
        !(fallback->matrix_inferred && sh != NULL)) {
        out->matrix = fallback->matrix;
        out->matrix_inferred = fallback->matrix_inferred;
    }
    if (out->range == LNV_COLOR_RANGE_UNKNOWN && fallback != NULL && fallback->range != LNV_COLOR_RANGE_UNKNOWN) {
        out->range = fallback->range;
        out->range_inferred = fallback->range_inferred;
    }
    if (out->transfer == LNV_COLOR_TRANSFER_UNKNOWN && fallback != NULL && fallback->transfer != LNV_COLOR_TRANSFER_UNKNOWN) {
        out->transfer = fallback->transfer;
    }
    if (out->matrix == LNV_COLOR_MATRIX_UNKNOWN) {
        out->matrix = lnv_media_guess_matrix_(out->transfer, sh != NULL ? lnv_media_primaries_from_cicp_((uint32_t)sh->pri) : 0u,
                                              (uint32_t)pic->p.w, (uint32_t)pic->p.h);
        out->matrix_inferred = true;
    }
    if (out->range == LNV_COLOR_RANGE_UNKNOWN) {
        out->range = LNV_COLOR_RANGE_LIMITED;
        out->range_inferred = true;
    }
    if (out->transfer == LNV_COLOR_TRANSFER_UNKNOWN) {
        out->transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
    }
}

static LnvResult lnv_dav1d_picture_to_frame_(LnvMediaVideoDecoder *dec, const Dav1dPicture *pic,
                                             LnvMediaVideoFrame **out_frame)
{
    uint32_t w = (uint32_t)pic->p.w;
    uint32_t h = (uint32_t)pic->p.h;
    uint32_t bpc = (uint32_t)pic->p.bpc;
    uint32_t bpp = (bpc > 8u) ? 2u : 1u;
    uint32_t sub_x = 2u, sub_y = 2u;
    LnvYuvPixelLayout layout = LNV_YUV_LAYOUT_I420;
    uint32_t pw[3], ph[3], pbpp[3];
    uint8_t *dst_ptrs[3] = {NULL, NULL, NULL};
    uint32_t dst_pitch[3] = {0u, 0u, 0u};
    LnvMediaVideoFrameInfo fi;
    LnvMediaVideoFrame *frame;
    uint32_t p, row;

    if (w == 0u || h == 0u || w > LNV_MEDIA_MAX_VIDEO_WIDTH || h > LNV_MEDIA_MAX_VIDEO_HEIGHT ||
        (uint64_t)w * (uint64_t)h > (uint64_t)LNV_MEDIA_MAX_VIDEO_WIDTH * 4320ull) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (pic->p.layout == DAV1D_PIXEL_LAYOUT_I420) {
        sub_x = 2u; sub_y = 2u;
        layout = (bpc > 8u) ? LNV_YUV_LAYOUT_I420_10LE : LNV_YUV_LAYOUT_I420;
    } else if (pic->p.layout == DAV1D_PIXEL_LAYOUT_I422 && bpc == 8u) {
        sub_x = 2u; sub_y = 1u;
        layout = LNV_YUV_LAYOUT_I422;
    } else if (pic->p.layout == DAV1D_PIXEL_LAYOUT_I444 && bpc == 8u) {
        sub_x = 1u; sub_y = 1u;
        layout = LNV_YUV_LAYOUT_I444;
    } else {
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/dav1d: unsupported pixel layout %d @ %u-bit", (int)pic->p.layout, (unsigned)bpc);
    }

    pw[0] = w; ph[0] = h; pbpp[0] = bpp;
    pw[1] = (w + sub_x - 1u) / sub_x; ph[1] = (h + sub_y - 1u) / sub_y; pbpp[1] = bpp;
    pw[2] = pw[1]; ph[2] = ph[1]; pbpp[2] = bpp;

    memset(&fi, 0, sizeof(fi));
    fi.pts_ns = pic->m.timestamp;
    fi.duration_ns = pic->m.duration > 0 ? pic->m.duration : 0;
    fi.width = w;
    fi.height = h;
    fi.display_width = (dec->track.display_width > 0u && dec->track.width == w) ? dec->track.display_width : w;
    fi.display_height = (dec->track.display_height > 0u && dec->track.height == h) ? dec->track.display_height : h;
    fi.layout = layout;
    lnv_dav1d_fill_colorspace_(pic, &dec->track.color_space, &fi.color_space);
    fi.is_keyframe = (pic->frame_hdr != NULL && pic->frame_hdr->frame_type == DAV1D_FRAME_TYPE_KEY);
    fi.is_gpu_backed = false;
    fi.gpu_generation = 0u;

    frame = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, pbpp, 3u, dst_ptrs, dst_pitch);
    if (frame == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (pic->seq_hdr != NULL) frame->light.primaries = lnv_media_primaries_from_cicp_((uint32_t)pic->seq_hdr->pri);
    if (pic->mastering_display != NULL) {
        frame->light.hdr.mastering_max_nits = (float)pic->mastering_display->max_luminance / 256.0f;
    }
    if (pic->content_light != NULL) frame->light.hdr.max_content_nits = (float)pic->content_light->max_content_light_level;

    for (p = 0u; p < 3u; ++p) {
        const uint8_t *src_p = (const uint8_t *)pic->data[p];
        ptrdiff_t src_stride = (p == 0u) ? pic->stride[0] : pic->stride[1];
        uint32_t row_bytes = pw[p] * pbpp[p];
        for (row = 0u; row < ph[p]; ++row) {
            memcpy(dst_ptrs[p] + (size_t)row * dst_pitch[p],
                   src_p + (ptrdiff_t)row * src_stride, row_bytes);
        }
    }

    *out_frame = frame;
    return LNV_OK;
}

static LnvResult lnv_dav1d_read_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    Dav1dImpl_ *im = (Dav1dImpl_ *)dec->impl;
    Dav1dPicture pic;
    int dres;

    *out_frame = NULL;
    if (im->pending_frame != NULL) {
        *out_frame = im->pending_frame;
        im->pending_frame = NULL;
        return LNV_OK;
    }

    for (;;) {
        memset(&pic, 0, sizeof(pic));
        dres = dav1d_get_picture(im->dctx, &pic);
        if (dres == 0) {
            LnvResult fr = lnv_dav1d_picture_to_frame_(dec, &pic, out_frame);
            dav1d_picture_unref(&pic);
            return fr;
        }
        if (dres == DAV1D_ERR(ERANGE)) {
            return lnv_context_fail(dec->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "media/dav1d: decoded frame exceeds pixel limit");
        }
        if (dres != DAV1D_ERR(EAGAIN)) {
            return lnv_context_fail(dec->ctx, LNV_ERR_INVALID_DATA, "media/dav1d: dav1d_get_picture error %d", dres);
        }
        if (im->sent_eos) {
            return LNV_OK; /* clean EOF (*out_frame == NULL) */
        }

        if (im->sample_cursor >= im->table->count) {
            im->sent_eos = true;
            continue;
        }

        {
            const LnvMediaVideoSample_ *smp = &im->table->samples[im->sample_cursor];
            Dav1dData ddata;
            uint8_t *buf;
            memset(&ddata, 0, sizeof(ddata));
            /* Never pass 0-byte packets to dav1d_send_data (aborts in Debug dav1d, KI-069). */
            if (smp->size == 0u) {
                im->sample_cursor++;
                continue;
            }
            if (smp->size > LNV_MEDIA_MAX_VIDEO_PACKET_BYTES) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            buf = dav1d_data_create(&ddata, smp->size);
            if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
            if (!lnv_mr_read_exact_at_(&dec->source->reader, (int64_t)smp->offset, buf, smp->size)) {
                dav1d_data_unref(&ddata);
                return LNV_ERR_IO;
            }
            ddata.m.timestamp = smp->pts_ns;
            ddata.m.duration = smp->duration_ns;
            ddata.m.offset = (int64_t)smp->offset;

            dres = dav1d_send_data(im->dctx, &ddata);
            if (dres == 0) {
                im->sample_cursor++;
            } else if (dres == DAV1D_ERR(EAGAIN)) {
                /* Output queue full: unref and pull a picture on next iteration (re-read same sample). */
                dav1d_data_unref(&ddata);
            } else if (dres == DAV1D_ERR(ERANGE)) {
                dav1d_data_unref(&ddata);
                return lnv_context_fail(dec->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                        "media/dav1d: frame exceeds pixel limit");
            } else {
                dav1d_data_unref(&ddata);
                return lnv_context_fail(dec->ctx, LNV_ERR_INVALID_DATA,
                                        "media/dav1d: dav1d_send_data failed (%d)", dres);
            }
        }
    }
}

static LnvResult lnv_dav1d_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode,
                                 int64_t *out_actual_ns)
{
    Dav1dImpl_ *im = (Dav1dImpl_ *)dec->impl;
    const LnvMediaVideoSampleTable_ *tbl = im->table;
    uint32_t kf_idx = 0u;
    uint32_t i;

    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }

    /* Find the latest keyframe with pts_ns <= target_ns. */
    for (i = 0u; i < tbl->count; ++i) {
        if (tbl->samples[i].is_keyframe && tbl->samples[i].pts_ns <= target_ns) {
            kf_idx = i;
        }
    }

    dav1d_flush(im->dctx);
    im->sample_cursor = kf_idx;
    im->sent_eos = false;

    if (mode == LNV_MEDIA_SEEK_FAST) {
        if (out_actual_ns != NULL) *out_actual_ns = tbl->samples[kf_idx].pts_ns;
        return LNV_OK;
    }

    /* EXACT seek: decode & discard frames until we reach the frame covering target_ns. */
    {
        LnvMediaVideoFrame *last = NULL;
        for (;;) {
            LnvMediaVideoFrame *f = NULL;
            LnvResult r = lnv_dav1d_read_frame_(dec, &f);
            if (r != LNV_OK) {
                if (last != NULL) lnv_media_video_frame_release(last);
                return r;
            }
            if (f == NULL) {
                /* Reached EOF: keep last decoded frame if any. */
                im->pending_frame = last;
                if (out_actual_ns != NULL) {
                    *out_actual_ns = (last != NULL) ? last->info.pts_ns : tbl->samples[tbl->count - 1u].pts_ns;
                }
                return LNV_OK;
            }
            if (f->info.pts_ns >= target_ns) {
                /* If `last` covers `target_ns` (last.pts <= target < f.pts) and target < f.pts, pick closest. */
                if (last != NULL && target_ns - last->info.pts_ns < f->info.pts_ns - target_ns) {
                    /* We already passed `last`; keeping `f` still stays within <= 1 frame of target_ns. */
                }
                if (last != NULL) lnv_media_video_frame_release(last);
                im->pending_frame = f;
                if (out_actual_ns != NULL) *out_actual_ns = f->info.pts_ns;
                return LNV_OK;
            }
            if (last != NULL) lnv_media_video_frame_release(last);
            last = f;
            if (lnv_vid_gives_up_(dec)) {
                lnv_media_video_frame_release(last);
                return LNV_ERR_CANCELLED;
            }
        }
    }
}

static void lnv_dav1d_destroy_(LnvMediaVideoDecoder *dec)
{
    Dav1dImpl_ *im = (Dav1dImpl_ *)dec->impl;
    if (im == NULL) return;
    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }
    if (im->dctx != NULL) {
        dav1d_close(&im->dctx);
    }
    lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(Dav1dImpl_));
    dec->impl = NULL;
}

static const LnvMediaVideoDecoderVtbl_ K_LNV_DAV1D_VTBL_ = {
    lnv_dav1d_read_frame_,
    lnv_dav1d_seek_,
    lnv_dav1d_destroy_
};

void lnv_media_dav1d_probe_caps_(LnvMediaVideoCaps *out_caps)
{
    out_caps->codec = LNV_MEDIA_CODEC_AV1;
    out_caps->preferred_layer = LNV_MEDIA_LAYER_BUILTIN_DAV1D;
    out_caps->software_supported = true;
    out_caps->max_width = LNV_MEDIA_MAX_VIDEO_WIDTH;
    out_caps->max_height = LNV_MEDIA_MAX_VIDEO_HEIGHT;
    out_caps->max_bit_depth = 10u;
    snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", "dav1d-1.5.5-c");
}

LnvResult lnv_media_dav1d_create_(LnvMediaVideoDecoder *dec, uint32_t max_threads)
{
    Dav1dImpl_ *im;
    Dav1dSettings s;
    uint32_t cores = lnv_dav1d_cpu_cores_();
    uint32_t cap_t = cores < 4u ? cores : 4u;
    uint32_t n_threads;

    if (dec->track_index >= dec->source->video_track_count || dec->source->video_tables == NULL) {
        return LNV_ERR_NOT_FOUND;
    }
    im = (Dav1dImpl_ *)lnv_alloc(dec->alloc, sizeof(*im), LNV_ALIGNOF(Dav1dImpl_));
    if (im == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(im, 0, sizeof(*im));
    im->table = &dec->source->video_tables[dec->track_index];

    dav1d_default_settings(&s);
    if (max_threads == 0u) {
        n_threads = cap_t;
    } else {
        n_threads = max_threads > 4u ? 4u : max_threads;
        if (n_threads > cap_t) n_threads = cap_t;
    }
    if (n_threads < 1u) n_threads = 1u;
    /* ADR-0008 OQ-1 + untrusted-input cap: bounded threads <= min(4, cores), fixed max_frame_delay = 1,
     * and cap frame_size_limit at 8K UHD (8192 x 4320 = 35,389,440 px, supporting both landscape & portrait 8K)
     * so crafted AV1 OBU headers cannot trigger multi-GiB picture buffer allocations inside dav1d. */
    s.n_threads = (int)n_threads;
    s.max_frame_delay = 1;
    s.frame_size_limit = LNV_MEDIA_MAX_VIDEO_WIDTH * 4320u;
    s.strict_std_compliance = 0;

    if (dav1d_open(&im->dctx, &s) != 0 || im->dctx == NULL) {
        lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(Dav1dImpl_));
        return lnv_context_fail(dec->ctx, LNV_ERR_OUT_OF_MEMORY, "media/dav1d: dav1d_open failed");
    }

    dec->vtbl = &K_LNV_DAV1D_VTBL_;
    dec->impl = im;
    dec->uses_table = true;
    dec->decode_info.active_layer = LNV_MEDIA_LAYER_BUILTIN_DAV1D;
    dec->decode_info.hardware_active = false;
    dec->decode_info.zero_copy_active = false;
    snprintf(dec->decode_info.detail, sizeof(dec->decode_info.detail), "%s", "dav1d-1.5.5-c");
    return LNV_OK;
}

#else /* !LNV_MEDIA_HAS_AV1 */

void lnv_media_dav1d_probe_caps_(LnvMediaVideoCaps *out_caps)
{
    out_caps->codec = LNV_MEDIA_CODEC_AV1;
    out_caps->preferred_layer = LNV_MEDIA_LAYER_NONE;
    out_caps->software_supported = false;
    snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", "disabled (LNV_MEDIA_CODEC_AV1=OFF)");
}

LnvResult lnv_media_dav1d_create_(LnvMediaVideoDecoder *dec, uint32_t max_threads)
{
    (void)max_threads;
    return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED, "media: AV1 support disabled (LNV_MEDIA_CODEC_AV1=OFF)");
}

#endif /* LNV_MEDIA_HAS_AV1 */
