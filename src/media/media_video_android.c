/*
 * Lunivect Media - Android NDK AMediaExtractor + AMediaCodec video decoder & API 28+
 * AHardwareBuffer Vulkan zero-copy backend (T4-MED-04, ADR-0008, RFC-0019 §2.4 & §3.2-3.4).
 * SPDX-License-Identifier: MIT
 *
 * Compiles cleanly against ANDROID_PLATFORM=android-26 (NDK r30) by loading API 28+ symbols
 * (AImageReader_newWithUsage / AImage_getHardwareBuffer / AMediaDataSource_*) via dlopen/dlsym.
 */
#include "media_internal.h"

#if defined(__ANDROID__) && defined(LNV_MEDIA_HAS_PLATFORM)

#include <android/api-level.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <unistd.h>

#define LNV_AND_AIMAGE_FMT_YUV_420_888 0x23
#define LNV_AND_COLOR_YUV420_PLANAR    19
#define LNV_AND_COLOR_YUV420_SEMI      21
#define LNV_AND_COLOR_P010             54
#define LNV_AND_IMAGES                 8u  /* so many frames can be kept if nobody says how many it is to be */
#define LNV_AND_IMAGES_MAX             32u
#define LNV_AND_PATIENCE_MS            300u /* a picture has always come within 2 ms of being asked for */

struct LnvAImageReader_;
struct LnvAImage_;
struct LnvAMediaDataSource_;

typedef int32_t (*PFN_AImageReader_newWithUsage_)(int32_t w, int32_t h, int32_t fmt, uint64_t usage,
                                                  int32_t max_images, struct LnvAImageReader_ **out);
typedef int32_t (*PFN_AImageReader_getWindow_)(struct LnvAImageReader_ *r, ANativeWindow **out_win);
typedef int32_t (*PFN_AImageReader_acquireNextImage_)(struct LnvAImageReader_ *r, struct LnvAImage_ **out_img);
typedef void    (*PFN_AImageReader_delete_)(struct LnvAImageReader_ *r);
typedef int32_t (*PFN_AImage_getHardwareBuffer_)(const struct LnvAImage_ *img, AHardwareBuffer **out_ahb);
typedef void    (*PFN_AImage_delete_)(struct LnvAImage_ *img);
typedef int32_t (*PFN_AImage_getTimestamp_)(const struct LnvAImage_ *img, int64_t *out_ns);
typedef int32_t (*PFN_AImage_getCropRect_)(const struct LnvAImage_ *img, int32_t *out_ltrb); /* AImageCropRect: four int32_t */
typedef bool    (*PFN_AMediaFormat_getRect_)(AMediaFormat *f, const char *name, int32_t *l, int32_t *t, int32_t *r, int32_t *b);

typedef ssize_t (*PFN_AndDsReadAt_)(void *userdata, off64_t offset, void *buffer, size_t size);
typedef ssize_t (*PFN_AndDsGetSize_)(void *userdata);
typedef struct LnvAMediaDataSource_ *(*PFN_AMediaDataSource_new_)(void);
typedef void    (*PFN_AMediaDataSource_delete_)(struct LnvAMediaDataSource_ *ds);
typedef void    (*PFN_AMediaDataSource_setUserdata_)(struct LnvAMediaDataSource_ *ds, void *userdata);
typedef void    (*PFN_AMediaDataSource_setReadAt_)(struct LnvAMediaDataSource_ *ds, PFN_AndDsReadAt_ fn);
typedef void    (*PFN_AMediaDataSource_setGetSize_)(struct LnvAMediaDataSource_ *ds, PFN_AndDsGetSize_ fn);
typedef media_status_t (*PFN_AMediaExtractor_setDataSourceCustom_)(AMediaExtractor *ex, struct LnvAMediaDataSource_ *ds);

typedef struct AndDyn28_ {
    void                                     *h_mediandk;
    PFN_AImageReader_newWithUsage_            air_new;
    PFN_AImageReader_getWindow_               air_get_win;
    PFN_AImageReader_acquireNextImage_        air_acquire;
    PFN_AImageReader_delete_                  air_delete;
    PFN_AImage_getHardwareBuffer_             aimg_get_ahb;
    PFN_AImage_delete_                        aimg_delete;
    PFN_AImage_getTimestamp_                  aimg_time;
    PFN_AImage_getCropRect_                   aimg_crop;
    PFN_AMediaFormat_getRect_                 fmt_rect;
    PFN_AMediaDataSource_new_                 ds_new;
    PFN_AMediaDataSource_delete_              ds_delete;
    PFN_AMediaDataSource_setUserdata_         ds_set_user;
    PFN_AMediaDataSource_setReadAt_           ds_set_read;
    PFN_AMediaDataSource_setGetSize_          ds_set_size;
    PFN_AMediaExtractor_setDataSourceCustom_  ex_set_custom;
    bool                                      has_image_reader;
    bool                                      has_custom_ds;
} AndDyn28_;

static void and_load_sym_(void *handle, const char *name, void *dst_fn_ptr)
{
    void *sym = dlsym(handle, name);
    memcpy(dst_fn_ptr, &sym, sizeof(sym));
}

static void and_dyn28_open_(AndDyn28_ *d)
{
    memset(d, 0, sizeof(*d));
    if (android_get_device_api_level() < 28) return;
    d->h_mediandk = dlopen("libmediandk.so", RTLD_LAZY | RTLD_LOCAL);
    if (d->h_mediandk == NULL) return;

    and_load_sym_(d->h_mediandk, "AImageReader_newWithUsage", &d->air_new);
    and_load_sym_(d->h_mediandk, "AImageReader_getWindow", &d->air_get_win);
    and_load_sym_(d->h_mediandk, "AImageReader_acquireNextImage", &d->air_acquire);
    and_load_sym_(d->h_mediandk, "AImageReader_delete", &d->air_delete);
    and_load_sym_(d->h_mediandk, "AImage_getHardwareBuffer", &d->aimg_get_ahb);
    and_load_sym_(d->h_mediandk, "AImage_delete", &d->aimg_delete);
    and_load_sym_(d->h_mediandk, "AImage_getTimestamp", &d->aimg_time);
    and_load_sym_(d->h_mediandk, "AImage_getCropRect", &d->aimg_crop);
    and_load_sym_(d->h_mediandk, "AMediaFormat_getRect", &d->fmt_rect);
    d->has_image_reader = (d->air_new != NULL && d->air_get_win != NULL && d->air_acquire != NULL &&
                           d->air_delete != NULL && d->aimg_get_ahb != NULL && d->aimg_delete != NULL &&
                           d->aimg_time != NULL && d->aimg_crop != NULL);

    and_load_sym_(d->h_mediandk, "AMediaDataSource_new", &d->ds_new);
    and_load_sym_(d->h_mediandk, "AMediaDataSource_delete", &d->ds_delete);
    and_load_sym_(d->h_mediandk, "AMediaDataSource_setUserdata", &d->ds_set_user);
    and_load_sym_(d->h_mediandk, "AMediaDataSource_setReadAt", &d->ds_set_read);
    and_load_sym_(d->h_mediandk, "AMediaDataSource_setGetSize", &d->ds_set_size);
    and_load_sym_(d->h_mediandk, "AMediaExtractor_setDataSourceCustom", &d->ex_set_custom);
    d->has_custom_ds = (d->ds_new != NULL && d->ds_delete != NULL && d->ds_set_user != NULL &&
                        d->ds_set_read != NULL && d->ds_set_size != NULL && d->ex_set_custom != NULL);
}

static void and_dyn28_close_(AndDyn28_ *d)
{
    if (d->h_mediandk != NULL) {
        dlclose(d->h_mediandk);
        d->h_mediandk = NULL;
    }
    memset(d, 0, sizeof(*d));
}

static const char *and_codec_to_mime_(LnvMediaCodec codec)
{
    switch (codec) {
        case LNV_MEDIA_CODEC_H264: return "video/avc";
        case LNV_MEDIA_CODEC_HEVC: return "video/hevc";
        case LNV_MEDIA_CODEC_VP9:  return "video/x-vnd.on2.vp9";
        case LNV_MEDIA_CODEC_VP8:  return "video/x-vnd.on2.vp8";
        case LNV_MEDIA_CODEC_AV1:  return "video/av01";
        default:                   return NULL;
    }
}

void lnv_media_android_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                         const LnvMediaVideoCapsQuery *query,
                                         LnvMediaVideoCaps *out_caps)
{
    const char *mime = and_codec_to_mime_(query->codec);
    AMediaCodec *probe;
    bool has_vk_ahb = false;
    int api = android_get_device_api_level();
    (void)ctx;

    if (mime == NULL) return;
#if defined(LNV_HAS_GPU)
    if (gpu != NULL && lnv_gpu_device_backend(gpu) == LNV_GPU_BACKEND_VULKAN) {
        LnvGpuCaps gc = lnv_gpu_caps_init();
        if (lnv_gpu_device_caps(gpu, &gc) == LNV_OK && gc.external_texture_nv12 && api >= 28) {
            has_vk_ahb = true;
        }
    }
#else
    (void)gpu;
#endif

    probe = AMediaCodec_createDecoderByType(mime);
    if (probe == NULL) return;
    AMediaCodec_delete(probe);

    out_caps->software_supported = true;
    out_caps->hardware_supported = (gpu != NULL);
    out_caps->zero_copy_supported = has_vk_ahb;
    out_caps->max_width = 8192u;
    out_caps->max_height = 4320u;
    out_caps->max_bit_depth = (query->codec == LNV_MEDIA_CODEC_HEVC || query->codec == LNV_MEDIA_CODEC_AV1 ||
                               query->codec == LNV_MEDIA_CODEC_VP9) ? 10u : 8u;
    if (query->codec != LNV_MEDIA_CODEC_AV1 || has_vk_ahb) {
        out_caps->preferred_layer = LNV_MEDIA_LAYER_PLATFORM;
    }
    snprintf(out_caps->detail, sizeof(out_caps->detail),
             has_vk_ahb ? "android-api%d-mediacodec-ahb" : "android-api%d-mediacodec-cpu", api);
}

/* How many pictures of the reader are out. It outlives the decoder if a frame does. */
typedef struct AndHeld_ {
    LnvAtomicU32        refs;      /* the decoder, and each frame */
    const LnvAllocator *alloc;
} AndHeld_;

static void and_held_drop_(AndHeld_ *h)
{
    const LnvAllocator *alloc;
    if (h == NULL || lnv_atomic_fetch_sub_u32(&h->refs, 1u, LNV_ORDER_ACQ_REL) != 1u) return;
    alloc = h->alloc;
    lnv_free(alloc, h, sizeof(*h), LNV_ALIGNOF(AndHeld_));
}

typedef struct AndAhbGpuSurface_ {
    AHardwareBuffer  *ahb;
    struct LnvAImage_ *img;
    PFN_AImage_delete_ aimg_delete;
    AndHeld_         *held;
    LnvMediaVisible_  visible;
} AndAhbGpuSurface_;

static void and_ahb_frame_release_(LnvMediaVideoFrame *frame)
{
    AndAhbGpuSurface_ *s = (AndAhbGpuSurface_ *)frame->gpu_native;
    if (s == NULL) return;
    if (s->ahb != NULL) {
        AHardwareBuffer_release(s->ahb);
        s->ahb = NULL;
    }
    if (s->img != NULL && s->aimg_delete != NULL) {
        s->aimg_delete(s->img);
        s->img = NULL;
    }
    and_held_drop_(s->held);
    lnv_free(frame->alloc, s, sizeof(*s), LNV_ALIGNOF(AndAhbGpuSurface_));
    frame->gpu_native = NULL;
}

void *lnv_media_android_frame_ahb_(const LnvMediaVideoFrame *frame, LnvMediaVisible_ *out_visible)
{
    const AndAhbGpuSurface_ *s;
    if (frame == NULL || !frame->info.is_gpu_backed || frame->gpu_native == NULL) return NULL;
    s = (const AndAhbGpuSurface_ *)frame->gpu_native;
    *out_visible = s->visible;
    return (void *)s->ahb;
}

typedef struct AndVidImpl_ {
    AndDyn28_                    dyn;
    AMediaExtractor             *extractor;
    AMediaCodec                 *codec;
    struct LnvAMediaDataSource_ *custom_ds;
    struct LnvAImageReader_     *img_reader;
    ANativeWindow               *window;
    bool                         zero_copy;
    bool                         input_eos;
    bool                         output_eos;
    uint32_t                     width;
    uint32_t                     height;
    int32_t                      stride;
    int32_t                      slice_height;
    int32_t                      color_fmt;
    int32_t                      crop[4];      /* of the output format; zeros: it does not say */
    AndHeld_                    *held;
    uint32_t                     held_max;
    LnvYuvColorSpace             color_space;
    LnvMediaVideoFrame          *pending_frame;
} AndVidImpl_;

static ssize_t and_ds_read_at_(void *userdata, off64_t offset, void *buffer, size_t size)
{
    LnvMediaReader_ *r = (LnvMediaReader_ *)userdata;
    int64_t got;
    if (r == NULL || offset < 0) return -1;
    got = lnv_mr_read_at_(r, (int64_t)offset, buffer, size);
    return (got < 0) ? -1 : (ssize_t)got;
}

static ssize_t and_ds_get_size_(void *userdata)
{
    LnvMediaReader_ *r = (LnvMediaReader_ *)userdata;
    int64_t sz = (r != NULL) ? lnv_mr_size_(r) : -1;
    return (sz < 0) ? -1 : (ssize_t)sz;
}

static void and_update_output_format_(AndVidImpl_ *im)
{
    AMediaFormat *fmt = AMediaCodec_getOutputFormat(im->codec);
    int32_t v = 0;
    if (fmt == NULL) return;
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &v) && v > 0) im->width = (uint32_t)v;
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &v) && v > 0) im->height = (uint32_t)v;
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_STRIDE, &v) && v > 0) im->stride = v;
    if (AMediaFormat_getInt32(fmt, "slice-height", &v) && v > 0) im->slice_height = v;
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, &v)) im->color_fmt = v;
    memset(im->crop, 0, sizeof(im->crop));
    if (im->dyn.fmt_rect != NULL && im->dyn.fmt_rect(fmt, "crop", &im->crop[0], &im->crop[1], &im->crop[2], &im->crop[3])) {
        im->crop[2] += 1; /* here the last column and the last row are the last ones in it */
        im->crop[3] += 1;
    } else {
        memset(im->crop, 0, sizeof(im->crop));
    }
    AMediaFormat_delete(fmt);
}

/* What is the same for a frame wherever its pixels are. */
static void and_frame_info_(const LnvMediaVideoDecoder *dec, int64_t pts_us, const LnvMediaVisible_ *visible, LnvMediaVideoFrameInfo *out)
{
    const LnvMediaVideoTrackInfo *t = &dec->track;
    memset(out, 0, sizeof(*out));
    out->pts_ns = lnv_media_time_ns_(pts_us, 1000);
    out->width = visible->width;
    out->height = visible->height;
    out->display_width = t->display_width == t->width ? visible->width : t->display_width;
    out->display_height = t->display_height == t->height ? visible->height : t->display_height;
    out->color_space = ((const AndVidImpl_ *)dec->impl)->color_space;
}

/* The picture that was sent to the reader comes some time later, and whatever else is there has been left behind by a jump: only its time
 * tells which it is (KI-2172). NULL: it has not come. */
static struct LnvAImage_ *and_image_at_(const LnvMediaVideoDecoder *dec, const AndVidImpl_ *im, int64_t pts_us)
{
    uint32_t waited;
    for (waited = 0u; waited < LNV_AND_PATIENCE_MS; ++waited) {
        struct LnvAImage_ *img = NULL;
        while (im->dyn.air_acquire(im->img_reader, &img) == 0 && img != NULL) {
            int64_t at_ns = 0;
            if (im->dyn.aimg_time(img, &at_ns) == 0 && at_ns / 1000 == pts_us) return img;
            im->dyn.aimg_delete(img);
            img = NULL;
        }
        if (lnv_vid_gives_up_(dec)) break;
        (void)usleep(1000);
    }
    return NULL;
}

/* `img` is the frame's from here on, and is gone if there is none. */
static LnvResult and_frame_from_image_(LnvMediaVideoDecoder *dec, AndVidImpl_ *im, struct LnvAImage_ *img, int64_t pts_us,
                                       LnvMediaVideoFrame **out_frame)
{
    const LnvAllocator *alloc = dec->alloc;
    AHardwareBuffer *ahb = NULL;
    AHardwareBuffer_Desc desc;
    LnvMediaVideoFrame *f = NULL;
    AndAhbGpuSurface_ *surf = NULL;
    LnvMediaVisible_ visible;
    LnvResult r = LNV_ERR_INVALID_DATA;
    int32_t crop[4] = {0, 0, 0, 0};
    memset(&desc, 0, sizeof(desc));
    if (im->dyn.aimg_get_ahb(img, &ahb) == 0 && ahb != NULL) AHardwareBuffer_describe(ahb, &desc);
    if (im->dyn.aimg_crop(img, crop) != 0) memset(crop, 0, sizeof(crop));
    if (lnv_media_visible_(desc.width, desc.height, crop, dec->track.width, dec->track.height, &visible)) {
        r = LNV_ERR_OUT_OF_MEMORY;
        f = (LnvMediaVideoFrame *)lnv_alloc(alloc, sizeof(*f), LNV_ALIGNOF(LnvMediaVideoFrame));
        surf = (AndAhbGpuSurface_ *)lnv_alloc(alloc, sizeof(*surf), LNV_ALIGNOF(AndAhbGpuSurface_));
    }
    if (f == NULL || surf == NULL) {
        if (f != NULL) lnv_free(alloc, f, sizeof(*f), LNV_ALIGNOF(LnvMediaVideoFrame));
        if (surf != NULL) lnv_free(alloc, surf, sizeof(*surf), LNV_ALIGNOF(AndAhbGpuSurface_));
        im->dyn.aimg_delete(img);
        return r;
    }
    memset(f, 0, sizeof(*f));
    lnv_atomic_store_u32(&f->refcount, 1u, LNV_ORDER_RELAXED);
    f->alloc = alloc;
    and_frame_info_(dec, pts_us, &visible, &f->info);
    f->info.layout = dec->track.bit_depth > 8u ? LNV_YUV_LAYOUT_P010 : LNV_YUV_LAYOUT_NV12;
    f->info.is_gpu_backed = true;
    AHardwareBuffer_acquire(ahb);
    surf->ahb = ahb;
    surf->img = img;
    surf->aimg_delete = im->dyn.aimg_delete;
    surf->visible = visible;
    surf->held = im->held;
    (void)lnv_atomic_fetch_add_u32(&im->held->refs, 1u, LNV_ORDER_RELAXED);
    f->gpu_native = surf;
    f->release_fn = and_ahb_frame_release_;
    *out_frame = f;
    return LNV_OK;
}

static LnvResult and_vid_read_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    AndVidImpl_ *im = (AndVidImpl_ *)dec->impl;
    uint32_t guard;
    *out_frame = NULL;

    if (im->pending_frame != NULL) {
        *out_frame = im->pending_frame;
        im->pending_frame = NULL;
        return LNV_OK;
    }
    if (im->output_eos) return LNV_OK;
    if (im->zero_copy && lnv_atomic_load_u32(&im->held->refs, LNV_ORDER_ACQUIRE) > im->held_max) {
        return lnv_context_fail(dec->ctx, LNV_ERR_BUSY, "media/android: %u frames are kept, and the system has no more: release one",
                                (unsigned)im->held_max);
    }

    for (guard = 0u; guard < 256u; ++guard) {
        if (!im->input_eos) {
            ssize_t in_idx = AMediaCodec_dequeueInputBuffer(im->codec, 5000);
            if (in_idx >= 0) {
                size_t cap = 0u;
                uint8_t *buf = AMediaCodec_getInputBuffer(im->codec, (size_t)in_idx, &cap);
                ssize_t sz = (buf != NULL) ? AMediaExtractor_readSampleData(im->extractor, buf, cap) : -1;
                uint32_t empty_skips = 0u;
                /* Skip 0-byte samples from the platform extractor so hardware codecs never receive
                 * empty non-EOS buffers (KI-069). */
                while (sz == 0 && empty_skips < 1024u) {
                    if (!AMediaExtractor_advance(im->extractor)) {
                        sz = -1;
                        break;
                    }
                    sz = AMediaExtractor_readSampleData(im->extractor, buf, cap);
                    empty_skips++;
                }
                if (sz <= 0) {
                    (void)AMediaCodec_queueInputBuffer(im->codec, (size_t)in_idx, 0u, 0u, 0u,
                                                       AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    im->input_eos = true;
                    if (sz == 0) {
                        return LNV_ERR_INVALID_DATA;
                    }
                } else {
                    int64_t pts_us = AMediaExtractor_getSampleTime(im->extractor);
                    uint32_t flags = AMediaExtractor_getSampleFlags(im->extractor);
                    uint32_t mc_flags = (flags & AMEDIAEXTRACTOR_SAMPLE_FLAG_SYNC) ? 1u : 0u;
                    (void)AMediaCodec_queueInputBuffer(im->codec, (size_t)in_idx, 0u, (size_t)sz,
                                                       pts_us >= 0 ? (uint64_t)pts_us : 0u, mc_flags);
                    (void)AMediaExtractor_advance(im->extractor);
                }
            }
        }

        {
            AMediaCodecBufferInfo bi;
            ssize_t out_idx;
            memset(&bi, 0, sizeof(bi));
            out_idx = AMediaCodec_dequeueOutputBuffer(im->codec, &bi, 10000);
            if (out_idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                and_update_output_format_(im);
                continue;
            }
            if (out_idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER ||
                out_idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                continue;
            }
            if (out_idx < 0) return LNV_ERR_IO;

            if ((bi.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0u && bi.size == 0) {
                (void)AMediaCodec_releaseOutputBuffer(im->codec, (size_t)out_idx, false);
                im->output_eos = true;
                return LNV_OK;
            }

            if (im->zero_copy && im->img_reader != NULL) {
                struct LnvAImage_ *img;
                (void)AMediaCodec_releaseOutputBuffer(im->codec, (size_t)out_idx, true);
                if ((bi.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0u) {
                    im->output_eos = true;
                }
                img = and_image_at_(dec, im, bi.presentationTimeUs);
                if (img != NULL) return and_frame_from_image_(dec, im, img, bi.presentationTimeUs, out_frame);
                if (lnv_vid_gives_up_(dec)) return LNV_ERR_CANCELLED;
                return lnv_context_fail(dec->ctx, LNV_ERR_TIMEOUT, "media/android: the picture at %lld us has not come from the system",
                                        (long long)bi.presentationTimeUs);
            }

            /* CPU buffer output path */
            {
                size_t out_sz = 0u;
                uint8_t *src = AMediaCodec_getOutputBuffer(im->codec, (size_t)out_idx, &out_sz);
                bool is_planar = (im->color_fmt == LNV_AND_COLOR_YUV420_PLANAR);
                const uint32_t bytes = im->color_fmt == LNV_AND_COLOR_P010 ? 2u : 1u;
                uint32_t stride = (im->stride >= (int32_t)(im->width * bytes)) ? (uint32_t)im->stride : im->width * bytes;
                uint32_t slice_h = (im->slice_height >= (int32_t)im->height) ? (uint32_t)im->slice_height : im->height;
                LnvMediaVisible_ see;
                const bool seen = lnv_media_visible_(im->width, im->height, im->crop, dec->track.width, dec->track.height, &see);
                const uint32_t w = see.width, h = see.height;
                const size_t skip = seen ? (size_t)see.y * stride + (size_t)see.x * bytes : 0u;
                LnvMediaVideoFrameInfo fi;
                LnvMediaVideoFrame *f = NULL;
                LnvResult cpu_err = LNV_ERR_INVALID_DATA;

                and_frame_info_(dec, bi.presentationTimeUs, &see, &fi);
                fi.layout = is_planar ? LNV_YUV_LAYOUT_I420 : bytes == 2u ? LNV_YUV_LAYOUT_P010 : LNV_YUV_LAYOUT_NV12;

                if (src != NULL && seen && bi.offset >= 0 && (size_t)bi.offset < out_sz) {
                    const uint8_t *base = src + (size_t)bi.offset;
                    size_t avail = out_sz - (size_t)bi.offset;
                    uint32_t cw = (w + 1u) / 2u;
                    uint32_t ch = (h + 1u) / 2u;
                    if (is_planar) {
                        uint32_t c_stride = (stride + 1u) / 2u;
                        if (stride <= 32768u && slice_h <= 32768u && see.x + w <= stride && see.y + h <= slice_h) {
                            size_t y_plane_sz = (size_t)stride * (size_t)slice_h;
                            size_t u_plane_sz = (size_t)c_stride * ((size_t)(slice_h + 1u) / 2u);
                            if (y_plane_sz <= avail && u_plane_sz <= (avail - y_plane_sz) / 2u) {
                                uint32_t pw[3] = { w, cw, cw };
                                uint32_t ph[3] = { h, ch, ch };
                                uint32_t bpp[3] = { 1u, 1u, 1u };
                                uint8_t *dp[3] = { NULL, NULL, NULL };
                                uint32_t dpitch[3] = { 0u, 0u, 0u };
                                f = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, bpp, 3u, dp, dpitch);
                                if (f == NULL) {
                                    cpu_err = LNV_ERR_OUT_OF_MEMORY;
                                } else {
                                    uint32_t r;
                                    const uint8_t *u_src = base + y_plane_sz + (size_t)(see.y / 2u) * c_stride + see.x / 2u;
                                    const uint8_t *v_src = u_src + u_plane_sz;
                                    for (r = 0u; r < h; ++r) memcpy(dp[0] + (size_t)r * dpitch[0], base + skip + (size_t)r * stride, w);
                                    for (r = 0u; r < ch; ++r) memcpy(dp[1] + (size_t)r * dpitch[1], u_src + (size_t)r * c_stride, cw);
                                    for (r = 0u; r < ch; ++r) memcpy(dp[2] + (size_t)r * dpitch[2], v_src + (size_t)r * c_stride, cw);
                                }
                            }
                        }
                    } else if (stride <= (uint32_t)INT32_MAX && skip < avail && see.y + h <= slice_h &&
                               /* Without its first rows, the chroma is only half as many rows nearer. */
                               lnv_media_nv12_validate_deep_(base + skip, avail - skip, (int32_t)stride, slice_h - see.y / 2u, w, h, bytes, NULL)) {
                        uint32_t pw[3] = { w, cw, 0u };
                        uint32_t ph[3] = { h, ch, 0u };
                        uint32_t bpp[3] = { bytes, 2u * bytes, 0u };
                        uint8_t *dp[3] = { NULL, NULL, NULL };
                        uint32_t dpitch[3] = { 0u, 0u, 0u };
                        f = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, bpp, 2u, dp, dpitch);
                        if (f == NULL) {
                            cpu_err = LNV_ERR_OUT_OF_MEMORY;
                        } else if (!lnv_media_nv12_copy_deep_(base + skip, avail - skip, (int32_t)stride, slice_h - see.y / 2u, w, h, bytes,
                                                              dp[0], dpitch[0], dp[1], dpitch[1])) {
                            lnv_media_video_frame_release(f);
                            f = NULL;
                            cpu_err = LNV_ERR_INVALID_DATA;
                        }
                    }
                }

                (void)AMediaCodec_releaseOutputBuffer(im->codec, (size_t)out_idx, false);
                if ((bi.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0u) {
                    im->output_eos = true;
                }
                if (f != NULL) {
                    *out_frame = f;
                    return LNV_OK;
                }
                return cpu_err;
            }
        }
    }
    return LNV_ERR_TIMEOUT;
}

static LnvResult and_vid_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode,
                               int64_t *out_actual_ns)
{
    AndVidImpl_ *im = (AndVidImpl_ *)dec->impl;
    if (target_ns < 0) target_ns = 0;
    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }

    if (AMediaExtractor_seekTo(im->extractor, target_ns / 1000LL, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) != AMEDIA_OK) {
        return LNV_ERR_IO;
    }
    (void)AMediaCodec_flush(im->codec);
    im->input_eos = false;
    im->output_eos = false;

    if (mode == LNV_MEDIA_SEEK_FAST) {
        if (out_actual_ns != NULL) {
            const int64_t at_us = AMediaExtractor_getSampleTime(im->extractor); /* -1: there is no picture */
            *out_actual_ns = at_us >= 0 ? lnv_media_time_ns_(at_us, 1000) : target_ns;
        }
        return LNV_OK;
    }

    {
        LnvMediaVideoFrame *last = NULL;
        for (;;) {
            LnvMediaVideoFrame *f = NULL;
            LnvResult r = and_vid_read_frame_(dec, &f);
            if (r != LNV_OK) {
                if (last != NULL) lnv_media_video_frame_release(last);
                return r;
            }
            if (f == NULL) {
                im->pending_frame = last;
                if (out_actual_ns != NULL) *out_actual_ns = (last != NULL) ? last->info.pts_ns : target_ns;
                return LNV_OK;
            }
            if (f->info.pts_ns >= target_ns) {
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

static void and_vid_destroy_(LnvMediaVideoDecoder *dec)
{
    AndVidImpl_ *im = (AndVidImpl_ *)dec->impl;
    if (im == NULL) return;
    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }
    if (im->codec != NULL) {
        (void)AMediaCodec_stop(im->codec);
        AMediaCodec_delete(im->codec);
        im->codec = NULL;
    }
    if (im->img_reader != NULL && im->dyn.air_delete != NULL) {
        im->dyn.air_delete(im->img_reader);
        im->img_reader = NULL;
        im->window = NULL;
    }
    if (im->extractor != NULL) {
        AMediaExtractor_delete(im->extractor);
        im->extractor = NULL;
    }
    if (im->custom_ds != NULL && im->dyn.ds_delete != NULL) {
        im->dyn.ds_delete(im->custom_ds);
        im->custom_ds = NULL;
    }
    and_held_drop_(im->held);
    and_dyn28_close_(&im->dyn);
    lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(AndVidImpl_));
    dec->impl = NULL;
}

static const LnvMediaVideoDecoderVtbl_ K_LNV_AND_VID_VTBL_ = {
    and_vid_read_frame_,
    and_vid_seek_,
    and_vid_destroy_
};

LnvResult lnv_media_android_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    AndVidImpl_ *im;
    LnvMediaReaderFd rfd;
    media_status_t ms = AMEDIA_ERROR_UNKNOWN;
    size_t ntracks, i;
    uint32_t seen_video = 0u;
    AMediaFormat *sel_fmt = NULL;
    const char *mime = NULL;
    bool has_vk_ahb = false;
    LnvMediaHwFallbackReason fb = LNV_MEDIA_HW_FALLBACK_NONE;

#if defined(LNV_HAS_GPU)
    if (desc->gpu != NULL && lnv_gpu_device_backend(desc->gpu) == LNV_GPU_BACKEND_VULKAN) {
        LnvGpuCaps gc = lnv_gpu_caps_init();
        if (lnv_gpu_device_caps(desc->gpu, &gc) == LNV_OK && gc.external_texture_nv12) has_vk_ahb = true;
    }
#endif

    im = (AndVidImpl_ *)lnv_alloc(dec->alloc, sizeof(*im), LNV_ALIGNOF(AndVidImpl_));
    if (im == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(im, 0, sizeof(*im));
    im->width = dec->track.width;
    im->height = dec->track.height;
    im->color_space = dec->track.color_space;
    and_dyn28_open_(&im->dyn);

    im->extractor = AMediaExtractor_new();
    if (im->extractor == NULL) {
        dec->impl = im;
        and_vid_destroy_(dec);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    if (lnv_mr_get_fd_(&dec->source->reader, &rfd)) {
        ms = AMediaExtractor_setDataSourceFd(im->extractor, rfd.fd, (off64_t)rfd.offset, (off64_t)rfd.length);
    } else if (im->dyn.has_custom_ds) {
        im->custom_ds = im->dyn.ds_new();
        if (im->custom_ds != NULL) {
            im->dyn.ds_set_user(im->custom_ds, &dec->source->reader);
            im->dyn.ds_set_read(im->custom_ds, and_ds_read_at_);
            im->dyn.ds_set_size(im->custom_ds, and_ds_get_size_);
            ms = im->dyn.ex_set_custom(im->extractor, im->custom_ds);
        }
    } else {
        dec->impl = im;
        and_vid_destroy_(dec);
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/android: custom reader requires Android API 28+ (use native file fd on API 26-27)");
    }

    if (ms != AMEDIA_OK) {
        dec->impl = im;
        and_vid_destroy_(dec);
        return LNV_ERR_INVALID_DATA;
    }

    ntracks = AMediaExtractor_getTrackCount(im->extractor);
    for (i = 0u; i < ntracks; ++i) {
        AMediaFormat *fmt = AMediaExtractor_getTrackFormat(im->extractor, i);
        const char *m = NULL;
        if (fmt != NULL && AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &m) &&
            m != NULL && strncmp(m, "video/", 6) == 0) {
            if (seen_video == dec->track_index) {
                (void)AMediaExtractor_selectTrack(im->extractor, i);
                sel_fmt = fmt;
                mime = m;
                break;
            }
            seen_video++;
        }
        if (fmt != NULL) AMediaFormat_delete(fmt);
    }

    if (sel_fmt == NULL || mime == NULL) {
        dec->impl = im;
        and_vid_destroy_(dec);
        return LNV_ERR_NOT_FOUND;
    }

    im->codec = AMediaCodec_createDecoderByType(mime);
    if (im->codec == NULL) {
        AMediaFormat_delete(sel_fmt);
        dec->impl = im;
        and_vid_destroy_(dec);
        return LNV_ERR_UNSUPPORTED;
    }

    if (desc->prefer_hardware && has_vk_ahb && im->dyn.has_image_reader && im->width > 0u && im->height > 0u) {
        im->held = (AndHeld_ *)lnv_alloc(dec->alloc, sizeof(*im->held), LNV_ALIGNOF(AndHeld_));
        if (im->held == NULL) {
            AMediaFormat_delete(sel_fmt);
            dec->impl = im;
            and_vid_destroy_(dec);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        lnv_atomic_store_u32(&im->held->refs, 1u, LNV_ORDER_RELAXED);
        im->held->alloc = dec->alloc;
        im->held_max = dec->frames_held == 0u ? LNV_AND_IMAGES : dec->frames_held < LNV_AND_IMAGES_MAX ? dec->frames_held : LNV_AND_IMAGES_MAX;
        /* One more than are kept: the one that is looked at to see which it is. */
        if (im->dyn.air_new((int32_t)im->width, (int32_t)im->height, LNV_AND_AIMAGE_FMT_YUV_420_888,
                            AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, (int32_t)im->held_max + 1, &im->img_reader) == 0 &&
            im->img_reader != NULL &&
            im->dyn.air_get_win(im->img_reader, &im->window) == 0 && im->window != NULL) {
            if (AMediaCodec_configure(im->codec, sel_fmt, im->window, NULL, 0u) == AMEDIA_OK &&
                AMediaCodec_start(im->codec) == AMEDIA_OK) {
                im->zero_copy = true;
            } else {
                im->dyn.air_delete(im->img_reader);
                im->img_reader = NULL;
                im->window = NULL;
                /* Recreate AMediaCodec so a failed configure/start does not leave it in Configured/Error state (KI-143). */
                AMediaCodec_delete(im->codec);
                im->codec = AMediaCodec_createDecoderByType(mime);
                fb = LNV_MEDIA_HW_FALLBACK_DRIVER_ERROR;
            }
        }
    } else if (desc->prefer_hardware) {
        fb = (desc->gpu == NULL) ? LNV_MEDIA_HW_FALLBACK_NO_GPU : LNV_MEDIA_HW_FALLBACK_UNSUPPORTED_CODEC;
    }

    if (!im->zero_copy) {
        if (desc->prefer_hardware && !desc->allow_software_fallback) {
            AMediaFormat_delete(sel_fmt);
            dec->impl = im;
            and_vid_destroy_(dec);
            return LNV_ERR_UNSUPPORTED;
        }
        bool started;
        /* Ten bits come as ten bits only if they are asked for. A decoder that has not got that gives eight. */
        if (dec->track.bit_depth > 8u) AMediaFormat_setInt32(sel_fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, LNV_AND_COLOR_P010);
        started = im->codec != NULL && AMediaCodec_configure(im->codec, sel_fmt, NULL, NULL, 0u) == AMEDIA_OK &&
                  AMediaCodec_start(im->codec) == AMEDIA_OK;
        if (!started && im->codec != NULL && dec->track.bit_depth > 8u) {
            AMediaCodec_delete(im->codec);
            im->codec = AMediaCodec_createDecoderByType(mime);
            AMediaFormat_setInt32(sel_fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, LNV_AND_COLOR_YUV420_SEMI);
            started = im->codec != NULL && AMediaCodec_configure(im->codec, sel_fmt, NULL, NULL, 0u) == AMEDIA_OK &&
                      AMediaCodec_start(im->codec) == AMEDIA_OK;
        }
        if (!started) {
            AMediaFormat_delete(sel_fmt);
            dec->impl = im;
            and_vid_destroy_(dec);
            return LNV_ERR_UNSUPPORTED;
        }
    }
    AMediaFormat_delete(sel_fmt);

    dec->vtbl = &K_LNV_AND_VID_VTBL_;
    dec->impl = im;
    dec->decode_info.active_layer = LNV_MEDIA_LAYER_PLATFORM;
    dec->decode_info.hardware_active = im->zero_copy;
    dec->decode_info.zero_copy_active = im->zero_copy;
    dec->decode_info.fallback_reason = im->zero_copy ? LNV_MEDIA_HW_FALLBACK_NONE : fb;
    snprintf(dec->decode_info.detail, sizeof(dec->decode_info.detail), "%s",
             im->zero_copy ? "android-mediacodec-ahb" : "android-mediacodec-cpu");
    return LNV_OK;
}

#else /* !__ANDROID__ || !LNV_MEDIA_HAS_PLATFORM */

void lnv_media_android_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                         const LnvMediaVideoCapsQuery *query,
                                         LnvMediaVideoCaps *out_caps)
{
    (void)ctx; (void)gpu; (void)query; (void)out_caps;
}

LnvResult lnv_media_android_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    (void)desc;
    return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                            "media/android: Android MediaCodec video decoder unavailable on this platform");
}

void *lnv_media_android_frame_ahb_(const LnvMediaVideoFrame *frame, LnvMediaVisible_ *out_visible)
{
    (void)frame; (void)out_visible;
    return NULL;
}

#endif /* __ANDROID__ && LNV_MEDIA_HAS_PLATFORM */
