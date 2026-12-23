/*
 * Lunivect Media - Optional runtime-dlopen LGPL FFmpeg video decoder (Layer 4, T4-MED-04, ADR-0008).
 * SPDX-License-Identifier: MIT
 *
 * Strict compliance invariants (ADR-0008 §5):
 *   - Default OFF (LNV_MEDIA_FFMPEG=OFF). NEVER statically links libavcodec/libavformat/libavutil.
 *   - NEVER bundles FFmpeg binaries or headers.
 *   - When LNV_MEDIA_FFMPEG=ON, loads matching libavcodec + libavutil major ABI pairs at runtime
 *     via dlopen / LoadLibraryExW(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32),
 *     verifies exact major versions via avcodec_version()/avutil_version(),
 *     and returns LNV_ERR_UNSUPPORTED cleanly if absent or mismatched.
 */
#include "media_internal.h"
#include "lunivect/core/overflow.h"
#include <errno.h>

#if defined(LNV_MEDIA_HAS_FFMPEG)

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

/*
 * Minimal ABI-frozen prefix of AVPacket (libavcodec 59/60/61) and AVFrame (libavutil 57/58/59).
 *
 * Verified against upstream FFmpeg headers:
 *   - FFmpeg 5.1 (libavcodec 59 / libavutil 57) — libavcodec/packet.h, libavutil/frame.h
 *   - FFmpeg 6.1 (libavcodec 60 / libavutil 58) — verified live on CI ubuntu-24.04
 *   - FFmpeg 7.1 (libavcodec 61 / libavutil 59) — FF_API_FRAME_KEY is (LIBAVUTIL_VERSION_MAJOR < 60),
 *     so `int key_frame` remains present in libavutil 59 and is only removed in libavutil 60.
 *
 * Byte offsets on 64-bit LP64 / LLP64 (AV_NUM_DATA_POINTERS == 8, identical across avutil 57/58/59):
 *   offset   0: uint8_t *data[8]          (64 B)
 *   offset  64: int linesize[8]           (32 B)
 *   offset  96: uint8_t **extended_data   ( 8 B)
 *   offset 104: int width                 ( 4 B)
 *   offset 108: int height                ( 4 B)
 *   offset 112: int nb_samples            ( 4 B)
 *   offset 116: int format                ( 4 B)
 *   offset 120: int key_frame             ( 4 B, FF_API_FRAME_KEY: avutil < 60)
 *   offset 124: int pict_type             ( 4 B, enum AVPictureType)
 *   offset 128: AVRational sample_aspect_ratio ( 8 B)
 *   offset 136: int64_t pts               ( 8 B)
 */
typedef struct FfAvPacket_ {
    void    *buf;
    int64_t  pts;
    int64_t  dts;
    uint8_t *data;
    int      size;
} FfAvPacket_;

typedef struct FfAvRational_ {
    int num;
    int den;
} FfAvRational_;

typedef struct FfAvFrame57_59_ {
    uint8_t      *data[8];
    int           linesize[8];
    uint8_t     **extended_data;
    int           width;
    int           height;
    int           nb_samples;
    int           format;
    int           key_frame;
    int           pict_type;
    FfAvRational_ sample_aspect_ratio;
    int64_t       pts;
} FfAvFrame57_59_;

#if defined(__LP64__) || defined(_WIN64) || defined(__aarch64__) || defined(__x86_64__)
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, linesize) == 64u, "AVFrame.linesize offset");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, extended_data) == 96u, "AVFrame.extended_data offset");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, width) == 104u, "AVFrame.width offset");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, height) == 108u, "AVFrame.height offset");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, format) == 116u, "AVFrame.format offset");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, key_frame) == 120u, "AVFrame.key_frame offset (avutil 57-59)");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, pict_type) == 124u, "AVFrame.pict_type offset");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, sample_aspect_ratio) == 128u, "AVFrame.sar offset");
LNV_STATIC_ASSERT(offsetof(FfAvFrame57_59_, pts) == 136u, "AVFrame.pts offset");
#endif

/* Stable prefix of AVCodecParameters across libavcodec 59 / 60 / 61 (FFmpeg 5.1 / 6.1 / 7.1). */
typedef struct FfAvCodecParameters_ {
    int      codec_type;
    int      codec_id;
    uint32_t codec_tag;
    uint8_t *extradata;
    int      extradata_size;
} FfAvCodecParameters_;

#if defined(__LP64__) || defined(_WIN64) || defined(__aarch64__) || defined(__x86_64__)
LNV_STATIC_ASSERT(offsetof(FfAvCodecParameters_, codec_tag) == 8u, "AVCodecParameters.codec_tag offset");
LNV_STATIC_ASSERT(offsetof(FfAvCodecParameters_, extradata) == 16u, "AVCodecParameters.extradata offset");
LNV_STATIC_ASSERT(offsetof(FfAvCodecParameters_, extradata_size) == 24u, "AVCodecParameters.extradata_size offset");
#endif

/* FFmpeg AVERROR_EOF = -MKTAG('E','O','F',' '). */
#define FF_AVERROR_EOF_ (-((int)((uint32_t)'E' | ((uint32_t)'O' << 8) | ((uint32_t)'F' << 16) | ((uint32_t)' ' << 24))))

typedef unsigned (*PFN_ff_ver_)(void);
typedef const void *(*PFN_avcodec_find_decoder_by_name_)(const char *name);
typedef void *(*PFN_avcodec_alloc_context3_)(const void *codec);
typedef void (*PFN_avcodec_free_context_)(void **avctx);
typedef int (*PFN_avcodec_open2_)(void *avctx, const void *codec, void **options);
typedef int (*PFN_avcodec_send_packet_)(void *avctx, const FfAvPacket_ *pkt);
typedef int (*PFN_avcodec_receive_frame_)(void *avctx, void *frame);
typedef void (*PFN_avcodec_flush_buffers_)(void *avctx);
typedef FfAvCodecParameters_ *(*PFN_avcodec_parameters_alloc_)(void);
typedef void (*PFN_avcodec_parameters_free_)(FfAvCodecParameters_ **par);
typedef int (*PFN_avcodec_parameters_from_context_)(FfAvCodecParameters_ *par, const void *avctx);
typedef int (*PFN_avcodec_parameters_to_context_)(void *avctx, const FfAvCodecParameters_ *par);
typedef FfAvPacket_ *(*PFN_av_packet_alloc_)(void);
typedef void (*PFN_av_packet_free_)(FfAvPacket_ **pkt);
typedef int (*PFN_av_new_packet_)(FfAvPacket_ *pkt, int size);
typedef void (*PFN_av_packet_unref_)(FfAvPacket_ *pkt);
typedef void *(*PFN_av_frame_alloc_)(void);
typedef void (*PFN_av_frame_free_)(void **frame);
typedef void (*PFN_av_frame_unref_)(void *frame);
typedef int (*PFN_av_get_pix_fmt_)(const char *name);

typedef struct FfAbiPair_ {
    const char *avcodec_name;
    const char *avutil_name;
    unsigned    avcodec_major;
    unsigned    avutil_major;
} FfAbiPair_;

static const FfAbiPair_ K_FF_ABI_PAIRS_[] = {
#if defined(_WIN32)
    { "avcodec-61.dll", "avutil-59.dll", 61u, 59u },
    { "avcodec-60.dll", "avutil-58.dll", 60u, 58u },
    { "avcodec-59.dll", "avutil-57.dll", 59u, 57u },
#elif defined(__APPLE__)
    { "libavcodec.61.dylib", "libavutil.59.dylib", 61u, 59u },
    { "libavcodec.60.dylib", "libavutil.58.dylib", 60u, 58u },
    { "libavcodec.59.dylib", "libavutil.57.dylib", 59u, 57u },
#else
    { "libavcodec.so.61", "libavutil.so.59", 61u, 59u },
    { "libavcodec.so.60", "libavutil.so.58", 60u, 58u },
    { "libavcodec.so.59", "libavutil.so.57", 59u, 57u },
#endif
};

typedef struct FfRuntime_ {
    void *h_avcodec;
    void *h_avutil;
    unsigned avcodec_major;
    unsigned avutil_major;

    PFN_ff_ver_                        avcodec_version;
    PFN_ff_ver_                        avutil_version;
    PFN_avcodec_find_decoder_by_name_  find_decoder_by_name;
    PFN_avcodec_alloc_context3_        alloc_context3;
    PFN_avcodec_free_context_          free_context;
    PFN_avcodec_open2_                 open2;
    PFN_avcodec_send_packet_           send_packet;
    PFN_avcodec_receive_frame_         receive_frame;
    PFN_avcodec_flush_buffers_           flush_buffers;
    PFN_avcodec_parameters_alloc_        parameters_alloc;
    PFN_avcodec_parameters_free_         parameters_free;
    PFN_avcodec_parameters_from_context_ parameters_from_context;
    PFN_avcodec_parameters_to_context_   parameters_to_context;
    PFN_av_packet_alloc_                 packet_alloc;
    PFN_av_packet_free_                packet_free;
    PFN_av_new_packet_                 new_packet;
    PFN_av_packet_unref_               packet_unref;
    PFN_av_frame_alloc_                frame_alloc;
    PFN_av_frame_free_                 frame_free;
    PFN_av_frame_unref_                frame_unref;
    PFN_av_get_pix_fmt_                get_pix_fmt;

    int pix_yuv420p;
    int pix_yuv420p10le;
    int pix_nv12;
    int pix_p010le;
} FfRuntime_;

static void *ff_lib_open_(const char *name)
{
#if defined(_WIN32)
    WCHAR wname[64];
    size_t i = 0u;
    if (name == NULL) return NULL;
    while (name[i] != '\0') {
        if (i + 1u >= sizeof(wname) / sizeof(wname[0])) return NULL;
        wname[i] = (WCHAR)(unsigned char)name[i];
        i++;
    }
    wname[i] = L'\0';
    return (void *)LoadLibraryExW(wname, NULL,
                                  LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
    return dlopen(name, RTLD_LAZY | RTLD_LOCAL);
#endif
}

static void ff_lib_close_(void *h)
{
    if (h == NULL) return;
#if defined(_WIN32)
    FreeLibrary((HMODULE)h);
#else
    dlclose(h);
#endif
}

static void ff_lib_sym_(void *h, const char *name, void *dst_fn_ptr)
{
#if defined(_WIN32)
    FARPROC p = GetProcAddress((HMODULE)h, name);
    memcpy(dst_fn_ptr, &p, sizeof(p));
#else
    void *p = dlsym(h, name);
    memcpy(dst_fn_ptr, &p, sizeof(p));
#endif
}

static void ff_rt_close_(FfRuntime_ *rt)
{
    if (rt->h_avcodec != NULL) ff_lib_close_(rt->h_avcodec);
    if (rt->h_avutil != NULL) ff_lib_close_(rt->h_avutil);
    memset(rt, 0, sizeof(*rt));
}

static bool ff_rt_open_(FfRuntime_ *rt)
{
    size_t i;
    memset(rt, 0, sizeof(*rt));
    for (i = 0u; i < sizeof(K_FF_ABI_PAIRS_) / sizeof(K_FF_ABI_PAIRS_[0]); ++i) {
        const FfAbiPair_ *p = &K_FF_ABI_PAIRS_[i];
        void *hu = ff_lib_open_(p->avutil_name);
        void *hc = (hu != NULL) ? ff_lib_open_(p->avcodec_name) : NULL;
        if (hu == NULL || hc == NULL) {
            if (hc != NULL) ff_lib_close_(hc);
            if (hu != NULL) ff_lib_close_(hu);
            continue;
        }
        rt->h_avutil = hu;
        rt->h_avcodec = hc;
        ff_lib_sym_(hc, "avcodec_version", &rt->avcodec_version);
        ff_lib_sym_(hu, "avutil_version", &rt->avutil_version);
        if (rt->avcodec_version == NULL || rt->avutil_version == NULL ||
            (rt->avcodec_version() >> 16) != p->avcodec_major ||
            (rt->avutil_version() >> 16) != p->avutil_major) {
            ff_rt_close_(rt);
            continue;
        }

        ff_lib_sym_(hc, "avcodec_find_decoder_by_name", &rt->find_decoder_by_name);
        ff_lib_sym_(hc, "avcodec_alloc_context3", &rt->alloc_context3);
        ff_lib_sym_(hc, "avcodec_free_context", &rt->free_context);
        ff_lib_sym_(hc, "avcodec_open2", &rt->open2);
        ff_lib_sym_(hc, "avcodec_send_packet", &rt->send_packet);
        ff_lib_sym_(hc, "avcodec_receive_frame", &rt->receive_frame);
        ff_lib_sym_(hc, "avcodec_flush_buffers", &rt->flush_buffers);
        ff_lib_sym_(hc, "avcodec_parameters_alloc", &rt->parameters_alloc);
        ff_lib_sym_(hc, "avcodec_parameters_free", &rt->parameters_free);
        ff_lib_sym_(hc, "avcodec_parameters_from_context", &rt->parameters_from_context);
        ff_lib_sym_(hc, "avcodec_parameters_to_context", &rt->parameters_to_context);
        ff_lib_sym_(hc, "av_packet_alloc", &rt->packet_alloc);
        ff_lib_sym_(hc, "av_packet_free", &rt->packet_free);
        ff_lib_sym_(hc, "av_new_packet", &rt->new_packet);
        ff_lib_sym_(hc, "av_packet_unref", &rt->packet_unref);
        ff_lib_sym_(hu, "av_frame_alloc", &rt->frame_alloc);
        ff_lib_sym_(hu, "av_frame_free", &rt->frame_free);
        ff_lib_sym_(hu, "av_frame_unref", &rt->frame_unref);
        ff_lib_sym_(hu, "av_get_pix_fmt", &rt->get_pix_fmt);

        if (rt->find_decoder_by_name == NULL || rt->alloc_context3 == NULL || rt->free_context == NULL ||
            rt->open2 == NULL || rt->send_packet == NULL || rt->receive_frame == NULL ||
            rt->flush_buffers == NULL || rt->packet_alloc == NULL || rt->packet_free == NULL ||
            rt->new_packet == NULL || rt->packet_unref == NULL || rt->frame_alloc == NULL ||
            rt->frame_free == NULL || rt->frame_unref == NULL || rt->get_pix_fmt == NULL) {
            ff_rt_close_(rt);
            continue;
        }

        rt->avcodec_major = p->avcodec_major;
        rt->avutil_major = p->avutil_major;
        rt->pix_yuv420p = rt->get_pix_fmt("yuv420p");
        rt->pix_yuv420p10le = rt->get_pix_fmt("yuv420p10le");
        rt->pix_nv12 = rt->get_pix_fmt("nv12");
        rt->pix_p010le = rt->get_pix_fmt("p010le");
        return true;
    }
    return false;
}

static const void *ff_find_decoder_(const FfRuntime_ *rt, LnvMediaCodec codec)
{
    const void *c = NULL;
    switch (codec) {
        case LNV_MEDIA_CODEC_H264: return rt->find_decoder_by_name("h264");
        case LNV_MEDIA_CODEC_HEVC: return rt->find_decoder_by_name("hevc");
        case LNV_MEDIA_CODEC_VP9:  return rt->find_decoder_by_name("vp9");
        case LNV_MEDIA_CODEC_VP8:  return rt->find_decoder_by_name("vp8");
        case LNV_MEDIA_CODEC_AV1:
            c = rt->find_decoder_by_name("libdav1d");
            return (c != NULL) ? c : rt->find_decoder_by_name("av1");
        default: return NULL;
    }
}

void lnv_media_ffmpeg_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                        const LnvMediaVideoCapsQuery *query,
                                        LnvMediaVideoCaps *out_caps)
{
    FfRuntime_ rt;
    (void)ctx;
    (void)gpu;

    if (!ff_rt_open_(&rt)) {
        if (out_caps->preferred_layer == LNV_MEDIA_LAYER_NONE) {
            snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", "ffmpeg:libavcodec-not-found");
        }
        return;
    }

    if (ff_find_decoder_(&rt, query->codec) != NULL) {
        out_caps->software_supported = true;
        if (out_caps->max_width == 0u) out_caps->max_width = 8192u;
        if (out_caps->max_height == 0u) out_caps->max_height = 4320u;
        if (out_caps->max_bit_depth < 10u) out_caps->max_bit_depth = 10u;
        if (out_caps->preferred_layer == LNV_MEDIA_LAYER_NONE) {
            out_caps->preferred_layer = LNV_MEDIA_LAYER_EXTERNAL_FFMPEG;
            snprintf(out_caps->detail, sizeof(out_caps->detail),
                     "ffmpeg-dlopen(avcodec.%u/avutil.%u)", rt.avcodec_major, rt.avutil_major);
        }
    } else if (out_caps->preferred_layer == LNV_MEDIA_LAYER_NONE) {
        snprintf(out_caps->detail, sizeof(out_caps->detail),
                 "ffmpeg:codec-unavailable(avcodec.%u)", rt.avcodec_major);
    }
    ff_rt_close_(&rt);
}

typedef struct FfVidImpl_ {
    FfRuntime_           rt;
    void                *avctx;
    FfAvPacket_         *pkt;
    void                *frame;
    uint32_t             next_sample;
    bool                 flushed;
    LnvMediaVideoFrame  *pending_frame;
} FfVidImpl_;

static LnvResult ff_frame_to_lnv_(LnvMediaVideoDecoder *dec, const FfVidImpl_ *im,
                                  LnvMediaVideoFrame **out_frame)
{
    uint8_t *const *data;
    const int *linesize;
    int w_i, h_i, fmt;
    int64_t pts_ns;
    uint32_t w, h, cw, ch;
    LnvMediaVideoFrameInfo fi;
    LnvMediaVideoFrame *f = NULL;

    const FfAvFrame57_59_ *fr = (const FfAvFrame57_59_ *)im->frame;
    *out_frame = NULL;
    data = fr->data;
    linesize = fr->linesize;
    w_i = fr->width;
    h_i = fr->height;
    fmt = fr->format;
    pts_ns = fr->pts;

    if (w_i <= 0 || h_i <= 0) return LNV_ERR_INVALID_DATA;
    w = (uint32_t)w_i;
    h = (uint32_t)h_i;
    if (w > LNV_MEDIA_MAX_VIDEO_WIDTH || h > LNV_MEDIA_MAX_VIDEO_HEIGHT ||
        (uint64_t)w * (uint64_t)h > (uint64_t)LNV_MEDIA_MAX_VIDEO_WIDTH * 4320ULL) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    cw = (w + 1u) / 2u;
    ch = (h + 1u) / 2u;

    memset(&fi, 0, sizeof(fi));
    fi.pts_ns = pts_ns;
    fi.width = w;
    fi.height = h;
    fi.color_space = dec->track.color_space;
    fi.is_gpu_backed = false;

    if (fmt == im->rt.pix_yuv420p || fmt == im->rt.pix_yuv420p10le) {
        uint32_t bpp_v = (fmt == im->rt.pix_yuv420p10le) ? 2u : 1u;
        uint32_t pw[3] = { w, cw, cw };
        uint32_t ph[3] = { h, ch, ch };
        uint32_t bpp[3] = { bpp_v, bpp_v, bpp_v };
        uint8_t *dp[3] = { NULL, NULL, NULL };
        uint32_t dpitch[3] = { 0u, 0u, 0u };
        uint32_t p, r;
        fi.layout = (bpp_v == 2u) ? LNV_YUV_LAYOUT_I420_10LE : LNV_YUV_LAYOUT_I420;
        if (data[0] == NULL || data[1] == NULL || data[2] == NULL ||
            linesize[0] < (int)(w * bpp_v) || linesize[1] < (int)(cw * bpp_v) || linesize[2] < (int)(cw * bpp_v)) {
            return LNV_ERR_INVALID_DATA;
        }
        f = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, bpp, 3u, dp, dpitch);
        if (f == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (p = 0u; p < 3u; ++p) {
            size_t row_b = (size_t)pw[p] * (size_t)bpp[p];
            for (r = 0u; r < ph[p]; ++r) {
                memcpy(dp[p] + (size_t)r * dpitch[p], data[p] + (size_t)r * (size_t)linesize[p], row_b);
            }
        }
        *out_frame = f;
        return LNV_OK;
    }

    if (fmt == im->rt.pix_nv12 || fmt == im->rt.pix_p010le) {
        uint32_t bpp_y = (fmt == im->rt.pix_p010le) ? 2u : 1u;
        uint32_t pw[3] = { w, cw, 0u };
        uint32_t ph[3] = { h, ch, 0u };
        uint32_t bpp[3] = { bpp_y, bpp_y * 2u, 0u };
        uint8_t *dp[3] = { NULL, NULL, NULL };
        uint32_t dpitch[3] = { 0u, 0u, 0u };
        uint32_t r;
        fi.layout = (bpp_y == 2u) ? LNV_YUV_LAYOUT_P010 : LNV_YUV_LAYOUT_NV12;
        if (data[0] == NULL || data[1] == NULL ||
            linesize[0] < (int)(w * bpp_y) || linesize[1] < (int)(cw * bpp_y * 2u)) {
            return LNV_ERR_INVALID_DATA;
        }
        f = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, bpp, 2u, dp, dpitch);
        if (f == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (r = 0u; r < h; ++r) {
            memcpy(dp[0] + (size_t)r * dpitch[0], data[0] + (size_t)r * (size_t)linesize[0], (size_t)w * bpp_y);
        }
        for (r = 0u; r < ch; ++r) {
            memcpy(dp[1] + (size_t)r * dpitch[1], data[1] + (size_t)r * (size_t)linesize[1], (size_t)cw * bpp_y * 2u);
        }
        *out_frame = f;
        return LNV_OK;
    }

    return LNV_ERR_UNSUPPORTED;
}

static LnvResult ff_vid_read_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    FfVidImpl_ *im = (FfVidImpl_ *)dec->impl;
    const LnvMediaVideoSampleTable_ *tbl = &dec->source->video_tables[dec->track_index];
    *out_frame = NULL;

    if (im->pending_frame != NULL) {
        *out_frame = im->pending_frame;
        im->pending_frame = NULL;
        return LNV_OK;
    }

    for (;;) {
        int rc = im->rt.receive_frame(im->avctx, im->frame);
        if (rc == 0) {
            LnvMediaVideoFrame *f = NULL;
            LnvResult fr_res = ff_frame_to_lnv_(dec, im, &f);
            im->rt.frame_unref(im->frame);
            if (fr_res != LNV_OK) return fr_res;
            *out_frame = f;
            return LNV_OK;
        }
        if (rc == FF_AVERROR_EOF_) {
            return LNV_OK; /* EOF */
        }
        if (rc != -EAGAIN) {
            return LNV_ERR_INVALID_DATA;
        }

        if (im->next_sample >= tbl->count) {
            if (!im->flushed) {
                im->flushed = true;
                (void)im->rt.send_packet(im->avctx, NULL);
                continue;
            }
            return LNV_OK; /* EOF */
        }

        {
            const LnvMediaVideoSample_ *s = &tbl->samples[im->next_sample++];
            if (s->size == 0u) continue;
            if (s->size > LNV_MEDIA_MAX_VIDEO_PACKET_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
            if (im->rt.new_packet(im->pkt, (int)s->size) != 0) return LNV_ERR_OUT_OF_MEMORY;
            if (!lnv_mr_read_exact_at_(&dec->source->reader, (int64_t)s->offset, im->pkt->data, s->size)) {
                im->rt.packet_unref(im->pkt);
                return LNV_ERR_IO;
            }
            im->pkt->pts = s->pts_ns;
            im->pkt->dts = s->dts_ns;
            rc = im->rt.send_packet(im->avctx, im->pkt);
            im->rt.packet_unref(im->pkt);
            if (rc < 0) return LNV_ERR_INVALID_DATA;
        }
    }
}

static LnvResult ff_vid_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode,
                              int64_t *out_actual_ns)
{
    FfVidImpl_ *im = (FfVidImpl_ *)dec->impl;
    const LnvMediaVideoSampleTable_ *tbl = &dec->source->video_tables[dec->track_index];
    uint32_t kf_idx = 0u;
    uint32_t i;

    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }

    for (i = 0u; i < tbl->count; ++i) {
        if (tbl->samples[i].is_keyframe && tbl->samples[i].pts_ns <= target_ns) {
            kf_idx = i;
        }
    }

    im->rt.flush_buffers(im->avctx);
    im->next_sample = kf_idx;
    im->flushed = false;

    if (mode == LNV_MEDIA_SEEK_FAST) {
        if (out_actual_ns != NULL) *out_actual_ns = tbl->count > 0u ? tbl->samples[kf_idx].pts_ns : 0;
        return LNV_OK;
    }

    {
        LnvMediaVideoFrame *last = NULL;
        for (;;) {
            LnvMediaVideoFrame *f = NULL;
            LnvResult r = ff_vid_read_frame_(dec, &f);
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

static void ff_vid_destroy_(LnvMediaVideoDecoder *dec)
{
    FfVidImpl_ *im = (FfVidImpl_ *)dec->impl;
    if (im == NULL) return;
    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }
    if (im->frame != NULL && im->rt.frame_free != NULL) im->rt.frame_free(&im->frame);
    if (im->pkt != NULL && im->rt.packet_free != NULL) im->rt.packet_free(&im->pkt);
    if (im->avctx != NULL && im->rt.free_context != NULL) im->rt.free_context(&im->avctx);
    ff_rt_close_(&im->rt);
    lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(FfVidImpl_));
    dec->impl = NULL;
}

static const LnvMediaVideoDecoderVtbl_ K_LNV_FF_VID_VTBL_ = {
    ff_vid_read_frame_,
    ff_vid_seek_,
    ff_vid_destroy_
};

LnvResult lnv_media_ffmpeg_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    FfVidImpl_ *im;
    const void *codec;

    if (desc->prefer_hardware && !desc->allow_software_fallback) {
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/ffmpeg: Layer 4 FFmpeg provides CPU software decode only (ADR-0008)");
    }
    if (dec->source->video_tables == NULL || dec->track_index >= dec->source->video_track_count ||
        dec->source->video_tables[dec->track_index].count == 0u) {
        return LNV_ERR_INVALID_DATA;
    }

    im = (FfVidImpl_ *)lnv_alloc(dec->alloc, sizeof(*im), LNV_ALIGNOF(FfVidImpl_));
    if (im == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(im, 0, sizeof(*im));

    if (!ff_rt_open_(&im->rt)) {
        lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(FfVidImpl_));
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/ffmpeg: compatible libavcodec/libavutil shared libraries not found");
    }

    codec = ff_find_decoder_(&im->rt, dec->track.codec);
    if (codec == NULL) {
        dec->impl = im;
        ff_vid_destroy_(dec);
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/ffmpeg: codec unavailable in loaded libavcodec");
    }

    im->avctx = im->rt.alloc_context3(codec);
    im->pkt = im->rt.packet_alloc();
    im->frame = im->rt.frame_alloc();
    if (im->avctx == NULL || im->pkt == NULL || im->frame == NULL) {
        dec->impl = im;
        ff_vid_destroy_(dec);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    /* Pass MP4 avcC/hvcC decoder config (extradata) into AVCodecContext before avcodec_open2
     * using FFmpeg's own avcodec_parameters_to_context so there is zero cross-heap alloc (KI-139). */
    {
        const LnvMediaVideoSampleTable_ *tbl = &dec->source->video_tables[dec->track_index];
        if (tbl->extradata != NULL && tbl->extradata_size > 0u &&
            im->rt.parameters_alloc != NULL && im->rt.parameters_free != NULL &&
            im->rt.parameters_from_context != NULL && im->rt.parameters_to_context != NULL) {
            FfAvCodecParameters_ *par = im->rt.parameters_alloc();
            if (par == NULL) {
                dec->impl = im;
                ff_vid_destroy_(dec);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (im->rt.parameters_from_context(par, im->avctx) >= 0) {
                int prc;
                par->extradata = tbl->extradata;
                par->extradata_size = (int)tbl->extradata_size;
                prc = im->rt.parameters_to_context(im->avctx, par);
                /* Clear borrowed pointer before avcodec_parameters_free so FFmpeg does not av_free it. */
                par->extradata = NULL;
                par->extradata_size = 0;
                if (prc < 0) {
                    im->rt.parameters_free(&par);
                    dec->impl = im;
                    ff_vid_destroy_(dec);
                    return LNV_ERR_INVALID_DATA;
                }
            }
            im->rt.parameters_free(&par);
        }
    }
    if (im->rt.open2(im->avctx, codec, NULL) < 0) {
        dec->impl = im;
        ff_vid_destroy_(dec);
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/ffmpeg: avcodec_open2 failed");
    }

    dec->vtbl = &K_LNV_FF_VID_VTBL_;
    dec->impl = im;
    dec->uses_table = true;
    dec->decode_info.active_layer = LNV_MEDIA_LAYER_EXTERNAL_FFMPEG;
    dec->decode_info.hardware_active = false;
    dec->decode_info.zero_copy_active = false;
    dec->decode_info.fallback_reason = desc->prefer_hardware
        ? ((desc->gpu == NULL) ? LNV_MEDIA_HW_FALLBACK_NO_GPU : LNV_MEDIA_HW_FALLBACK_UNSUPPORTED_CODEC)
        : LNV_MEDIA_HW_FALLBACK_NONE;
    snprintf(dec->decode_info.detail, sizeof(dec->decode_info.detail),
             "ffmpeg-dlopen(avcodec.%u)", im->rt.avcodec_major);
    return LNV_OK;
}

#else /* !LNV_MEDIA_HAS_FFMPEG */

void lnv_media_ffmpeg_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                        const LnvMediaVideoCapsQuery *query,
                                        LnvMediaVideoCaps *out_caps)
{
    (void)ctx;
    (void)gpu;
    (void)query;
    if (out_caps->preferred_layer == LNV_MEDIA_LAYER_NONE) {
        snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", "disabled (LNV_MEDIA_FFMPEG=OFF)");
    }
}

LnvResult lnv_media_ffmpeg_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    (void)desc;
    return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                            "media/ffmpeg: optional dynamic FFmpeg disabled (LNV_MEDIA_FFMPEG=OFF)");
}

#endif /* LNV_MEDIA_HAS_FFMPEG */
