/*
 * Lunivect Media - macOS and iOS: AVFoundation + VideoToolbox video decoder & Metal CVMetalTextureCache
 * zero-copy backend (T4-MED-04, ADR-0008, RFC-0019 §2.3 & §3.2-3.4). iOS takes the decoder away in the
 * background; then the player gets LNV_ERR_TIMEOUT until it is there again (T7-IOS-01).
 * SPDX-License-Identifier: MIT
 *
 * Manual reference counting (-fno-objc-arc): every Objective-C entry point wraps autoreleased
 * Foundation/AVFoundation temporaries in @autoreleasepool and explicitly balances retain/release.
 */
#include "media_internal.h"

#if defined(__APPLE__) && defined(LNV_MEDIA_HAS_PLATFORM)

#include <TargetConditionals.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#if defined(LNV_HAS_GPU)
#  import <Metal/Metal.h>
#  include "lunivect/gpu_metal.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>

#define LNV_APPLE_MAX_TEMP_BYTES (256ULL * 1024ULL * 1024ULL)
#define LNV_APPLE_RETRY_NS_ (250 * LNV_NS_PER_MS)    /* between two tries to get the decoder back */
#define LNV_APPLE_TRIES_ 20u                         /* and how many, if the system does not say itself that it has taken it */

#if TARGET_OS_OSX
#  define LNV_VT_ "macos-vt"
#else
#  define LNV_VT_ "ios-vt"
#endif

static NSString *mac_cfstr_(CFStringRef s)
{
    return (NSString *)(uintptr_t)s;
}

static CMVideoCodecType mac_codec_to_cm_(LnvMediaCodec codec)
{
    switch (codec) {
        case LNV_MEDIA_CODEC_H264: return kCMVideoCodecType_H264;
        case LNV_MEDIA_CODEC_HEVC: return kCMVideoCodecType_HEVC;
        case LNV_MEDIA_CODEC_VP9:  return (CMVideoCodecType)0x76703039u; /* 'vp09' */
        case LNV_MEDIA_CODEC_AV1:  return (CMVideoCodecType)0x61763031u; /* 'av01' */
        default:                   return 0u;
    }
}

static bool mac_vt_hw_supported_(LnvMediaCodec codec)
{
    CMVideoCodecType cm = mac_codec_to_cm_(codec);
    if (cm == 0u) return false;
    if (@available(macOS 10.13, iOS 11.0, *)) {
        return VTIsHardwareDecodeSupported(cm) ? true : false;
    }
    return false;
}

void lnv_media_apple_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                       const LnvMediaVideoCapsQuery *query,
                                       LnvMediaVideoCaps *out_caps)
{
    bool has_metal = false;
    bool hw = false;
    (void)ctx;

#if defined(LNV_HAS_GPU)
    if (gpu != NULL && lnv_gpu_device_backend(gpu) == LNV_GPU_BACKEND_METAL) {
        has_metal = true;
    }
#else
    (void)gpu;
#endif

    if (query->codec == LNV_MEDIA_CODEC_H264 || query->codec == LNV_MEDIA_CODEC_HEVC) {
        hw = mac_vt_hw_supported_(query->codec);
        out_caps->software_supported = true;
        out_caps->hardware_supported = has_metal && hw;
        /* CVPixelBuffer IOSurface -> CVMetalTextureCache zero-copy works with Metal devices. */
        out_caps->zero_copy_supported = has_metal;
        out_caps->max_width = 8192u;
        out_caps->max_height = 4320u;
        out_caps->max_bit_depth = (query->codec == LNV_MEDIA_CODEC_HEVC) ? 10u : 8u;
        out_caps->preferred_layer = LNV_MEDIA_LAYER_PLATFORM;
        snprintf(out_caps->detail, sizeof(out_caps->detail), "%s",
                 (has_metal && hw) ? LNV_VT_ "-metal-hw"
                 : (has_metal ? LNV_VT_ "-metal-iosurface" : LNV_VT_ "-sw"));
    } else if (query->codec == LNV_MEDIA_CODEC_AV1) {
        hw = mac_vt_hw_supported_(LNV_MEDIA_CODEC_AV1);
        if (has_metal && hw) {
            out_caps->hardware_supported = true;
            out_caps->zero_copy_supported = true;
            out_caps->max_width = 8192u;
            out_caps->max_height = 4320u;
            out_caps->max_bit_depth = 10u;
            out_caps->preferred_layer = LNV_MEDIA_LAYER_PLATFORM;
            snprintf(out_caps->detail, sizeof(out_caps->detail), "%s", LNV_VT_ "-av1-hw+dav1d");
        }
    } else if (query->codec == LNV_MEDIA_CODEC_VP9) {
        hw = mac_vt_hw_supported_(LNV_MEDIA_CODEC_VP9);
        if (hw) {
            out_caps->software_supported = true;
            out_caps->hardware_supported = has_metal;
            out_caps->zero_copy_supported = has_metal;
            out_caps->max_width = 8192u;
            out_caps->max_height = 4320u;
            out_caps->max_bit_depth = 10u;
            out_caps->preferred_layer = LNV_MEDIA_LAYER_PLATFORM;
            snprintf(out_caps->detail, sizeof(out_caps->detail), "%s",
                     has_metal ? LNV_VT_ "-vp9-metal" : LNV_VT_ "-vp9");
        }
    }
}

/* ==== Metal CVMetalTextureCache Zero-Copy Bridge ============================================= */

typedef struct MacVtGpuSurface_ {
    CVPixelBufferRef pixel_buffer;
} MacVtGpuSurface_;

static void mac_vt_gpu_frame_release_(LnvMediaVideoFrame *frame)
{
    MacVtGpuSurface_ *s = (MacVtGpuSurface_ *)frame->gpu_native;
    if (s == NULL) return;
    if (s->pixel_buffer != NULL) {
        CVPixelBufferRelease(s->pixel_buffer);
        s->pixel_buffer = NULL;
    }
    lnv_free(frame->alloc, s, sizeof(*s), LNV_ALIGNOF(MacVtGpuSurface_));
    frame->gpu_native = NULL;
}

#if defined(LNV_HAS_GPU)
void *lnv_media_apple_metal_cache_create_(LnvGpuDevice *gpu)
{
    void *mtl_raw = NULL;
    CVMetalTextureCacheRef cache = NULL;
    CVReturn cvr;
    if (gpu == NULL || lnv_gpu_device_backend(gpu) != LNV_GPU_BACKEND_METAL) return NULL;
    mtl_raw = lnv_gpu_metal_device(gpu);
    if (mtl_raw == NULL) return NULL;
    cvr = CVMetalTextureCacheCreate(kCFAllocatorDefault, NULL, (id<MTLDevice>)mtl_raw, NULL, &cache);
    if (cvr != kCVReturnSuccess || cache == NULL) return NULL;
    return (void *)cache;
}

void lnv_media_apple_metal_cache_flush_(void *cache)
{
    if (cache != NULL) {
        CVMetalTextureCacheFlush((CVMetalTextureCacheRef)cache, 0);
    }
}

void lnv_media_apple_metal_cache_destroy_(void *cache)
{
    if (cache != NULL) {
        CVMetalTextureCacheFlush((CVMetalTextureCacheRef)cache, 0);
        CFRelease((CVMetalTextureCacheRef)cache);
    }
}

void lnv_media_apple_cv_texture_release_(void *cv_tex)
{
    if (cv_tex != NULL) {
        CFRelease((CVMetalTextureRef)cv_tex);
    }
}

LnvResult lnv_media_apple_frame_import_metal_(const LnvMediaVideoFrame *frame, LnvGpuDevice *gpu,
                                              void *cv_metal_cache,
                                              LnvGpuTexture out_planes[2],
                                              void *out_cv_textures[2])
{
    const MacVtGpuSurface_ *s;
    CVMetalTextureCacheRef cache = (CVMetalTextureCacheRef)cv_metal_cache;
    CVPixelBufferRef pb;
    CVMetalTextureRef cv_y = NULL;
    CVMetalTextureRef cv_uv = NULL;
    size_t yw, yh, uvw, uvh;
    MTLPixelFormat y_fmt, uv_fmt;
    CVReturn cvr;
    id<MTLTexture> mtl_y, mtl_uv;
    LnvGpuMetalTextureImport imp;
    LnvResult r;

    out_planes[0].id = 0u;
    out_planes[1].id = 0u;
    out_cv_textures[0] = NULL;
    out_cv_textures[1] = NULL;

    if (frame == NULL || !frame->info.is_gpu_backed || gpu == NULL || cache == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (frame->gpu_native == NULL) return LNV_ERR_UNSUPPORTED;   /* nothing there that Metal could read: the player asks the CPU */

    s = (const MacVtGpuSurface_ *)frame->gpu_native;
    pb = s->pixel_buffer;
    if (pb == NULL || CVPixelBufferGetPlaneCount(pb) < 2u) {
        return LNV_ERR_UNSUPPORTED;
    }

    yw = CVPixelBufferGetWidthOfPlane(pb, 0u);
    yh = CVPixelBufferGetHeightOfPlane(pb, 0u);
    uvw = CVPixelBufferGetWidthOfPlane(pb, 1u);
    uvh = CVPixelBufferGetHeightOfPlane(pb, 1u);
    if (yw == 0u || yh == 0u || uvw == 0u || uvh == 0u) {
        return LNV_ERR_UNSUPPORTED;
    }

    if (frame->info.layout == LNV_YUV_LAYOUT_P010) {
        y_fmt = MTLPixelFormatR16Unorm;
        uv_fmt = MTLPixelFormatRG16Unorm;
    } else {
        y_fmt = MTLPixelFormatR8Unorm;
        uv_fmt = MTLPixelFormatRG8Unorm;
    }

    @autoreleasepool {
        cvr = CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, cache, pb, NULL,
                                                        y_fmt, yw, yh, 0u, &cv_y);
        if (cvr != kCVReturnSuccess || cv_y == NULL) {
            return LNV_ERR_UNSUPPORTED;
        }
        cvr = CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, cache, pb, NULL,
                                                        uv_fmt, uvw, uvh, 1u, &cv_uv);
        if (cvr != kCVReturnSuccess || cv_uv == NULL) {
            CFRelease(cv_y);
            return LNV_ERR_UNSUPPORTED;
        }

        mtl_y = CVMetalTextureGetTexture(cv_y);
        mtl_uv = CVMetalTextureGetTexture(cv_uv);
        if (mtl_y == nil || mtl_uv == nil) {
            CFRelease(cv_uv);
            CFRelease(cv_y);
            return LNV_ERR_UNSUPPORTED;
        }

        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.texture = (void *)mtl_y;
        imp.usage = LNV_GPU_TEXTURE_SAMPLED;
        imp.debug_name = "media_vt_y";
        r = lnv_gpu_texture_import_metal(gpu, &imp, &out_planes[0]);
        if (r != LNV_OK) {
            CFRelease(cv_uv);
            CFRelease(cv_y);
            return r;
        }

        imp.texture = (void *)mtl_uv;
        imp.debug_name = "media_vt_uv";
        r = lnv_gpu_texture_import_metal(gpu, &imp, &out_planes[1]);
        if (r != LNV_OK) {
            lnv_gpu_texture_destroy(gpu, out_planes[0]);
            out_planes[0].id = 0u;
            CFRelease(cv_uv);
            CFRelease(cv_y);
            return r;
        }
    }

    out_cv_textures[0] = (void *)cv_y;
    out_cv_textures[1] = (void *)cv_uv;
    return LNV_OK;
}
#endif /* LNV_HAS_GPU */

/* ==== AVAssetReader + VideoToolbox Decoder Implementation ==================================== */

typedef struct MacVtDecImpl_ {
    AVURLAsset               *asset;
    AVAssetTrack             *track;
    AVAssetReader            *reader;
    AVAssetReaderTrackOutput *output;
    char                      temp_path[PATH_MAX];
    bool                      owns_temp_file;
    bool                      zero_copy;
    bool                      is_10bit;
    LnvYuvColorSpace          fallback_cs;
    LnvMediaVideoFrame       *pending_frame;
    int64_t                   from_ns;         /* where the reader was asked to begin; */
    bool                      exact;           /* with the picture there, not one before it */
    int64_t                   last_ns;         /* the newest picture given out since then; -1: none */
    bool                      cut;             /* the system has taken the decoder away: a new reader is needed */
    bool                      again;           /* that one begins with what has been given out */
    int64_t                   retry_ns;        /* then: not before this time */
    uint32_t                  tries;           /* in a row, without a picture */
    uint32_t                  test_refuses;
} MacVtDecImpl_;

static void mac_vt_extract_colorspace_(CVPixelBufferRef pb, const LnvYuvColorSpace *fallback,
                                       OSType pix_fmt, LnvYuvColorSpace *out)
{
    CFTypeRef mat_ref = NULL;
    CFTypeRef trc_ref = NULL;
    bool own_mat = false;
    bool own_trc = false;
    *out = *fallback;

    if (@available(macOS 12.0, *)) {
        mat_ref = CVBufferCopyAttachment(pb, kCVImageBufferYCbCrMatrixKey, NULL);
        trc_ref = CVBufferCopyAttachment(pb, kCVImageBufferTransferFunctionKey, NULL);
        own_mat = (mat_ref != NULL);
        own_trc = (trc_ref != NULL);
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        mat_ref = CVBufferGetAttachment(pb, kCVImageBufferYCbCrMatrixKey, NULL);
        trc_ref = CVBufferGetAttachment(pb, kCVImageBufferTransferFunctionKey, NULL);
#pragma clang diagnostic pop
    }

    if (mat_ref != NULL && CFGetTypeID(mat_ref) == CFStringGetTypeID()) {
        CFStringRef ms = (CFStringRef)mat_ref;
        if (CFEqual(ms, kCVImageBufferYCbCrMatrix_ITU_R_709_2)) {
            out->matrix = LNV_COLOR_MATRIX_BT709;
            out->matrix_inferred = false;
        } else if (CFEqual(ms, kCVImageBufferYCbCrMatrix_ITU_R_601_4) ||
                   CFEqual(ms, kCVImageBufferYCbCrMatrix_SMPTE_240M_1995)) {
            out->matrix = LNV_COLOR_MATRIX_BT601;
            out->matrix_inferred = false;
        } else if (CFEqual(ms, kCVImageBufferYCbCrMatrix_ITU_R_2020)) {
            out->matrix = LNV_COLOR_MATRIX_BT2020_NCL;
            out->matrix_inferred = false;
        }
    }

    if (trc_ref != NULL && CFGetTypeID(trc_ref) == CFStringGetTypeID()) {
        CFStringRef ts = (CFStringRef)trc_ref;
        if (CFEqual(ts, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ)) {
            out->transfer = LNV_COLOR_TRANSFER_PQ;
        } else if (CFEqual(ts, kCVImageBufferTransferFunction_ITU_R_2100_HLG)) {
            out->transfer = LNV_COLOR_TRANSFER_HLG;
        } else {
            out->transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
        }
    }

    if (pix_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||
        pix_fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) {
        out->range = LNV_COLOR_RANGE_FULL;
        out->range_inferred = false;
    } else if (pix_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
               pix_fmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange) {
        out->range = LNV_COLOR_RANGE_LIMITED;
        out->range_inferred = false;
    }

    if (own_mat) CFRelease(mat_ref);
    if (own_trc) CFRelease(trc_ref);
}

/* Has the system only taken the decoder away for a time? That is so on iOS in the background, and when its media services start anew.
 * `*sure`: it says so itself; the others can also mean that something is broken. */
static bool mac_vt_is_cut_(NSError *e, bool *sure)
{
    uint32_t depth;
    bool cut = false;
    *sure = false;
    for (depth = 0u; e != nil && depth < 4u; ++depth) {
        if ([e.domain isEqualToString:AVFoundationErrorDomain]) {
            /* AVErrorOperationInterrupted, AVErrorMediaServicesWereReset, AVErrorDecoderTemporarilyUnavailable: macOS does not have all the names. */
            if (e.code == -11847 || e.code == -11819) *sure = true;
            if (*sure || e.code == -11839) cut = true;
        } else if ([e.domain isEqualToString:NSOSStatusErrorDomain]) {
            if (e.code == kVTInvalidSessionErr || e.code == kVTVideoDecoderMalfunctionErr || e.code == -12913) cut = true;   /* ...NotAvailableNowErr */
        }
        e = e.userInfo[NSUnderlyingErrorKey];
    }
    return cut;
}

static void mac_vt_drop_reader_(MacVtDecImpl_ *im)
{
    [im->reader cancelReading];
    [im->reader release];
    im->reader = nil;
    [im->output release];
    im->output = nil;
}

/* The reader has ended with `error`: LNV_ERR_TIMEOUT if it is worth to try again later, else `r`. */
static LnvResult mac_vt_failed_(MacVtDecImpl_ *im, NSError *error, LnvResult r)
{
    bool sure;
    if (!mac_vt_is_cut_(error, &sure) || (!sure && im->tries >= LNV_APPLE_TRIES_)) return r;
    im->tries += 1u;
    im->cut = true;
    im->retry_ns = lnv_time_now_ns() + LNV_APPLE_RETRY_NS_;
    return LNV_ERR_TIMEOUT;
}

/* As mac_vt_failed_ says it, too. */
static LnvResult mac_vt_start_reader_(MacVtDecImpl_ *im, int64_t start_ns)
{
    @autoreleasepool {
        NSError *err = nil;
        AVAssetReader *reader;
        AVAssetReaderTrackOutput *output;
        NSMutableDictionary *settings;
        OSType pix_fmt = im->is_10bit
            ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
            : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;

        mac_vt_drop_reader_(im);
        im->cut = false;
        if (im->test_refuses != 0u) {
            im->test_refuses -= 1u;
            return mac_vt_failed_(im, [NSError errorWithDomain:AVFoundationErrorDomain code:-11847 userInfo:nil], LNV_ERR_IO);
        }

        reader = [[AVAssetReader alloc] initWithAsset:im->asset error:&err];
        if (reader == nil) {
            return mac_vt_failed_(im, err, LNV_ERR_INVALID_DATA);
        }
        if (start_ns > 0) {
            reader.timeRange = CMTimeRangeMake(CMTimeMake(start_ns, 1000000000), kCMTimePositiveInfinity);
        }

        settings = [NSMutableDictionary dictionary];
        settings[mac_cfstr_(kCVPixelBufferPixelFormatTypeKey)] = @(pix_fmt);
        if (im->zero_copy) {
            settings[mac_cfstr_(kCVPixelBufferMetalCompatibilityKey)] = @YES;
            settings[mac_cfstr_(kCVPixelBufferIOSurfacePropertiesKey)] = @{};
        }

        output = [[AVAssetReaderTrackOutput alloc] initWithTrack:im->track outputSettings:settings];
        if (output == nil || ![reader canAddOutput:output]) {
            [output release];
            [reader release];
            return LNV_ERR_UNSUPPORTED;
        }
        output.alwaysCopiesSampleData = NO;
        [reader addOutput:output];
        if (![reader startReading]) {
            const LnvResult r = mac_vt_failed_(im, reader.error, LNV_ERR_IO);
            [output release];
            [reader release];
            return r;
        }

        im->reader = reader;
        im->output = output;
        return LNV_OK;
    }
}

static int64_t mac_cmtime_to_ns_(CMTime t)
{
    if (!CMTIME_IS_VALID(t) || CMTIME_IS_INDEFINITE(t) || t.timescale <= 0) return 0;
    {
        double sec = CMTimeGetSeconds(t);
        if (!(sec > 0.0)) return 0;
        if (sec >= (double)LNV_MEDIA_TIME_LIMIT_NS / 1e9) return LNV_MEDIA_TIME_LIMIT_NS;
        return (int64_t)(sec * 1e9 + 0.5);
    }
}

static bool mac_sample_is_keyframe_(CMSampleBufferRef sb)
{
    CFArrayRef arr = CMSampleBufferGetSampleAttachmentsArray(sb, false);
    CFDictionaryRef dict;
    CFBooleanRef not_sync;
    if (arr == NULL || CFArrayGetCount(arr) == 0) return true;
    dict = (CFDictionaryRef)CFArrayGetValueAtIndex(arr, 0);
    if (dict == NULL) return true;
    not_sync = (CFBooleanRef)CFDictionaryGetValue(dict, kCMSampleAttachmentKey_NotSync);
    if (not_sync == NULL) return true;
    return !CFBooleanGetValue(not_sync);
}

/* The next one of the reader. LNV_ERR_TIMEOUT: it is gone, see mac_vt_failed_. */
static LnvResult mac_vt_read_next_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    MacVtDecImpl_ *im = (MacVtDecImpl_ *)dec->impl;
    *out_frame = NULL;
    if (im->reader == nil || im->output == nil) return LNV_OK;

    @autoreleasepool {
        for (;;) {
            CMSampleBufferRef sb = [im->output copyNextSampleBuffer];
            CVPixelBufferRef pb;
            LnvMediaVideoFrameInfo fi;
            OSType pix_fmt;
            uint32_t w, h;
            bool is_p010;

            if (sb == NULL) {
                if (im->reader.status == AVAssetReaderStatusFailed) {
                    return mac_vt_failed_(im, im->reader.error, LNV_ERR_IO);
                }
                return LNV_OK; /* EOF */
            }

            pb = CMSampleBufferGetImageBuffer(sb);
            if (pb == NULL) {
                CFRelease(sb);
                continue;
            }

            w = (uint32_t)CVPixelBufferGetWidth(pb);
            h = (uint32_t)CVPixelBufferGetHeight(pb);
            if (w == 0u || h == 0u || w > LNV_MEDIA_MAX_VIDEO_WIDTH || h > LNV_MEDIA_MAX_VIDEO_HEIGHT ||
                (uint64_t)w * (uint64_t)h > (uint64_t)LNV_MEDIA_MAX_VIDEO_WIDTH * 4320ULL) {
                CFRelease(sb);
                return LNV_ERR_LIMIT_EXCEEDED;
            }

            pix_fmt = CVPixelBufferGetPixelFormatType(pb);
            is_p010 = (pix_fmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||
                       pix_fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange);

            memset(&fi, 0, sizeof(fi));
            fi.pts_ns = mac_cmtime_to_ns_(CMSampleBufferGetPresentationTimeStamp(sb));
            fi.duration_ns = mac_cmtime_to_ns_(CMSampleBufferGetDuration(sb));
            fi.width = w;
            fi.height = h;
            fi.layout = is_p010 ? LNV_YUV_LAYOUT_P010 : LNV_YUV_LAYOUT_NV12;
            fi.is_keyframe = mac_sample_is_keyframe_(sb);
            mac_vt_extract_colorspace_(pb, &im->fallback_cs, pix_fmt, &fi.color_space);

            if (im->zero_copy && CVPixelBufferGetIOSurface(pb) != NULL) {
                LnvMediaVideoFrame *f = (LnvMediaVideoFrame *)lnv_alloc(dec->alloc, sizeof(*f),
                                                                        LNV_ALIGNOF(LnvMediaVideoFrame));
                MacVtGpuSurface_ *surf = (MacVtGpuSurface_ *)lnv_alloc(dec->alloc, sizeof(*surf),
                                                                       LNV_ALIGNOF(MacVtGpuSurface_));
                if (f == NULL || surf == NULL) {
                    if (f != NULL) lnv_free(dec->alloc, f, sizeof(*f), LNV_ALIGNOF(LnvMediaVideoFrame));
                    if (surf != NULL) lnv_free(dec->alloc, surf, sizeof(*surf), LNV_ALIGNOF(MacVtGpuSurface_));
                    CFRelease(sb);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                memset(f, 0, sizeof(*f));
                lnv_atomic_store_u32(&f->refcount, 1u, LNV_ORDER_RELAXED);
                f->alloc = dec->alloc;
                fi.is_gpu_backed = true;
                f->info = fi;
                CVPixelBufferRetain(pb);
                surf->pixel_buffer = pb;
                f->gpu_native = surf;
                f->release_fn = mac_vt_gpu_frame_release_;
                CFRelease(sb);
                *out_frame = f;
                return LNV_OK;
            }

            /* CPU software fallback: lock CVPixelBuffer and copy Y + UV planes. */
            if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
                CFRelease(sb);
                return LNV_ERR_IO;
            }
            if (CVPixelBufferGetPlaneCount(pb) < 2u) {
                CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                CFRelease(sb);
                return LNV_ERR_UNSUPPORTED;
            }
            {
                uint32_t yw = (uint32_t)CVPixelBufferGetWidthOfPlane(pb, 0u);
                uint32_t yh = (uint32_t)CVPixelBufferGetHeightOfPlane(pb, 0u);
                uint32_t uvw = (uint32_t)CVPixelBufferGetWidthOfPlane(pb, 1u);
                uint32_t uvh = (uint32_t)CVPixelBufferGetHeightOfPlane(pb, 1u);
                const uint8_t *src_y = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0u);
                const uint8_t *src_uv = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1u);
                size_t stride_y = CVPixelBufferGetBytesPerRowOfPlane(pb, 0u);
                size_t stride_uv = CVPixelBufferGetBytesPerRowOfPlane(pb, 1u);
                uint32_t pw[3] = { yw, uvw, 0u };
                uint32_t ph[3] = { yh, uvh, 0u };
                uint32_t bpp[3] = { is_p010 ? 2u : 1u, is_p010 ? 4u : 2u, 0u };
                uint8_t *dst_p[3] = { NULL, NULL, NULL };
                uint32_t dst_pitch[3] = { 0u, 0u, 0u };
                LnvMediaVideoFrame *f;

                fi.is_gpu_backed = false;
                f = lnv_media_video_frame_alloc_cpu_(dec->alloc, &fi, pw, ph, bpp, 2u, dst_p, dst_pitch);
                if (f == NULL || src_y == NULL || src_uv == NULL) {
                    if (f != NULL) lnv_media_video_frame_release(f);
                    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                    CFRelease(sb);
                    return (f == NULL) ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_IO;
                }
                {
                    size_t y_row_bytes = (size_t)yw * (size_t)bpp[0];
                    size_t uv_row_bytes = (size_t)uvw * (size_t)bpp[1];
                    uint32_t row;
                    for (row = 0u; row < yh; ++row) {
                        memcpy(dst_p[0] + (size_t)row * (size_t)dst_pitch[0],
                               src_y + (size_t)row * stride_y, y_row_bytes);
                    }
                    for (row = 0u; row < uvh; ++row) {
                        memcpy(dst_p[1] + (size_t)row * (size_t)dst_pitch[1],
                               src_uv + (size_t)row * stride_uv, uv_row_bytes);
                    }
                }
                CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                CFRelease(sb);
                *out_frame = f;
                return LNV_OK;
            }
        }
    }
}

/* A new reader where it is wanted now. The microsecond: our times are rounded, and it leaves out what begins before. */
static LnvResult mac_vt_begin_(MacVtDecImpl_ *im)
{
    const int64_t at = im->last_ns >= 0 ? im->last_ns : im->from_ns;
    im->again = im->last_ns >= 0;
    return mac_vt_start_reader_(im, im->again || im->exact ? at - 1000 : at);
}

/* In order, and each once, also over a new reader. */
static LnvResult mac_vt_read_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    MacVtDecImpl_ *im = (MacVtDecImpl_ *)dec->impl;
    LnvMediaVideoFrame *before = NULL;               /* the last one before the target: the clip can end there */
    LnvResult r;
    *out_frame = im->pending_frame;
    im->pending_frame = NULL;
    if (*out_frame != NULL) return LNV_OK;
    if (im->cut) {
        const int64_t left = im->retry_ns - lnv_time_now_ns();
        if (left > 0) {                              /* the player asks again at once */
            lnv_sleep_ns(left < 10 * LNV_NS_PER_MS ? left : 10 * LNV_NS_PER_MS);
            return LNV_ERR_TIMEOUT;
        }
        r = mac_vt_begin_(im);
        if (r != LNV_OK) return r;
    }
    for (;;) {
        LnvMediaVideoFrame *f;
        r = mac_vt_read_next_(dec, &f);
        if (r != LNV_OK || f == NULL) break;
        if (im->last_ns >= 0 ? !im->again || f->info.pts_ns > im->last_ns : !im->exact || f->info.pts_ns >= im->from_ns - 1000) {
            if (before != NULL) lnv_media_video_frame_release(before);
            before = f;
            break;
        }
        if (im->last_ns >= 0) {                      /* seen already */
            lnv_media_video_frame_release(f);
        } else {
            if (before != NULL) lnv_media_video_frame_release(before);
            before = f;
        }
        if (lnv_vid_gives_up_(dec)) {
            r = LNV_ERR_CANCELLED;
            break;
        }
    }
    if (r != LNV_OK) {
        if (before != NULL) lnv_media_video_frame_release(before);
        return r;
    }
    im->tries = 0u;
    im->again = false;
    if (before != NULL) im->last_ns = before->info.pts_ns;
    *out_frame = before;
    return LNV_OK;
}

static LnvResult mac_vt_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode,
                              int64_t *out_actual_ns)
{
    MacVtDecImpl_ *im = (MacVtDecImpl_ *)dec->impl;
    LnvResult r;
    if (target_ns < 0) target_ns = 0;
    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }

    im->from_ns = target_ns;
    im->last_ns = -1;
    im->exact = mode == LNV_MEDIA_SEEK_EXACT;
    if (out_actual_ns != NULL) *out_actual_ns = target_ns;
    r = mac_vt_begin_(im);
    if (r == LNV_OK && im->exact) {
        LnvMediaVideoFrame *f;
        r = mac_vt_read_frame_(dec, &f);
        im->pending_frame = f;
        if (f != NULL && out_actual_ns != NULL) *out_actual_ns = f->info.pts_ns;
    }
    return r == LNV_ERR_TIMEOUT ? LNV_OK : r;        /* it begins there when it can */
}

static void mac_vt_destroy_(LnvMediaVideoDecoder *dec)
{
    MacVtDecImpl_ *im = (MacVtDecImpl_ *)dec->impl;
    if (im == NULL) return;
    if (im->pending_frame != NULL) {
        lnv_media_video_frame_release(im->pending_frame);
        im->pending_frame = NULL;
    }
    @autoreleasepool {
        mac_vt_drop_reader_(im);
        if (im->track != nil) {
            [im->track release];
            im->track = nil;
        }
        if (im->asset != nil) {
            [im->asset release];
            im->asset = nil;
        }
    }
    if (im->owns_temp_file && im->temp_path[0] != '\0') {
        (void)unlink(im->temp_path);
        im->temp_path[0] = '\0';
        im->owns_temp_file = false;
    }
    lnv_free(dec->alloc, im, sizeof(*im), LNV_ALIGNOF(MacVtDecImpl_));
    dec->impl = NULL;
}

static const LnvMediaVideoDecoderVtbl_ K_LNV_MAC_VT_VTBL_ = {
    mac_vt_read_frame_,
    mac_vt_seek_,
    mac_vt_destroy_
};

static LnvAtomicU32 g_mac_vt_temp_seq_ = {0u};

static bool mac_vt_materialize_url_(LnvMediaSource *src, MacVtDecImpl_ *im, char *out_path, size_t cap)
{
#if defined(F_GETPATH)
    if (src->reader.kind == LNV_MR_NATIVE_FILE && src->reader.posix_fd >= 0) {
        char fpath[PATH_MAX];
        if (fcntl(src->reader.posix_fd, F_GETPATH, fpath) == 0 && fpath[0] != '\0') {
            snprintf(out_path, cap, "%s", fpath);
            return true;
        }
    }
#endif

    /* Non-file source (memory / VFS / custom): materialize bounded temp file for AVURLAsset. */
    {
        int64_t total = lnv_mr_size_(&src->reader);
        int fd = -1;
        uint8_t buf[16384];
        uint64_t copied = 0u;
        uint32_t attempt;
        if (total > (int64_t)LNV_APPLE_MAX_TEMP_BYTES) return false;
        for (attempt = 0u; attempt < 64u; ++attempt) {
            uint32_t seq = lnv_atomic_fetch_add_u32(&g_mac_vt_temp_seq_, 1u, LNV_ORDER_RELAXED) + 1u;
            @autoreleasepool {
                NSString *dir = NSTemporaryDirectory();
                const char *dir_utf8 = (dir != nil) ? [dir UTF8String] : "/tmp/";
                snprintf(im->temp_path, sizeof(im->temp_path), "%slnv_vt_%d_%u.mp4",
                         dir_utf8, (int)getpid(), (unsigned)seq);
            }
            fd = open(im->temp_path, O_CREAT | O_EXCL | O_WRONLY, 0600);
            if (fd >= 0) break;
            if (errno != EEXIST) break;
        }
        if (fd < 0) {
            im->temp_path[0] = '\0';
            return false;
        }
        im->owns_temp_file = true;
        if (!src->reader.is_seekable) {
            close(fd);
            return false;
        }
        for (;;) {
            int64_t got = lnv_mr_read_at_(&src->reader, (int64_t)copied, buf, sizeof(buf));
            if (got < 0) { close(fd); return false; }
            if (got == 0) break;
            if (copied + (uint64_t)got > LNV_APPLE_MAX_TEMP_BYTES) { close(fd); return false; }
            {
                size_t off = 0u;
                while (off < (size_t)got) {
                    ssize_t wr = write(fd, buf + off, (size_t)got - off);
                    if (wr <= 0) { close(fd); return false; }
                    off += (size_t)wr;
                }
            }
            copied += (uint64_t)got;
        }
        close(fd);
        snprintf(out_path, cap, "%s", im->temp_path);
        return true;
    }
}

LnvResult lnv_media_apple_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    MacVtDecImpl_ *im;
    char file_path[PATH_MAX];
    bool want_hw = desc->prefer_hardware;
    bool has_metal = false;
    bool hw_cap = mac_vt_hw_supported_(dec->track.codec);
    LnvMediaHwFallbackReason fb = LNV_MEDIA_HW_FALLBACK_NONE;
    LnvResult r;

#if defined(LNV_HAS_GPU)
    if (desc->gpu != NULL && lnv_gpu_device_backend(desc->gpu) == LNV_GPU_BACKEND_METAL) {
        has_metal = true;
    }
#endif

    if (want_hw) {
        if (desc->gpu == NULL) {
            fb = LNV_MEDIA_HW_FALLBACK_NO_GPU;
        } else if (!has_metal) {
            fb = LNV_MEDIA_HW_FALLBACK_API_MISMATCH;
        }
    }

    if (want_hw && !desc->allow_software_fallback && (!has_metal || !hw_cap)) {
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                                "media/apple: VideoToolbox hardware decode unavailable and software fallback disabled");
    }

    im = (MacVtDecImpl_ *)lnv_alloc(dec->alloc, sizeof(*im), LNV_ALIGNOF(MacVtDecImpl_));
    if (im == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(im, 0, sizeof(*im));
    im->zero_copy = want_hw && has_metal;
    im->is_10bit = (dec->track.bit_depth > 8u);
    im->fallback_cs = dec->track.color_space;
    im->last_ns = -1;

    if (!mac_vt_materialize_url_(dec->source, im, file_path, sizeof(file_path))) {
        dec->impl = im;
        mac_vt_destroy_(dec);
        return lnv_context_fail(dec->ctx, LNV_ERR_IO, "media/apple: unable to resolve source URL for AVAssetReader");
    }

    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:file_path]];
        AVURLAsset *asset = [[AVURLAsset alloc] initWithURL:url options:nil];
        NSArray<AVAssetTrack *> *tracks;
        AVAssetTrack *trk;
        if (asset == nil) {
            dec->impl = im;
            mac_vt_destroy_(dec);
            return LNV_ERR_INVALID_DATA;
        }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        tracks = [asset tracksWithMediaType:AVMediaTypeVideo];
#pragma clang diagnostic pop
        if (tracks == nil || tracks.count == 0u) {
            [asset release];
            dec->impl = im;
            mac_vt_destroy_(dec);
            return LNV_ERR_NOT_FOUND;
        }
        trk = (dec->track_index < tracks.count) ? tracks[dec->track_index] : tracks[0u];
        im->asset = asset;
        im->track = [trk retain];
    }

    r = mac_vt_start_reader_(im, 0);
    if (r != LNV_OK && r != LNV_ERR_TIMEOUT && im->zero_copy && desc->allow_software_fallback) {
        im->zero_copy = false;
        fb = LNV_MEDIA_HW_FALLBACK_DRIVER_ERROR;
        r = mac_vt_start_reader_(im, 0);
    }
    if (r != LNV_OK && r != LNV_ERR_TIMEOUT) {
        dec->impl = im;
        mac_vt_destroy_(dec);
        return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED, "media/apple: AVAssetReader failed to start");
    }

    dec->vtbl = &K_LNV_MAC_VT_VTBL_;
    dec->impl = im;
    dec->decode_info.active_layer = LNV_MEDIA_LAYER_PLATFORM;
    dec->decode_info.hardware_active = im->zero_copy && hw_cap;
    dec->decode_info.zero_copy_active = im->zero_copy;
    dec->decode_info.fallback_reason = im->zero_copy ? LNV_MEDIA_HW_FALLBACK_NONE : fb;
    snprintf(dec->decode_info.detail, sizeof(dec->decode_info.detail), "%s",
             im->zero_copy ? (hw_cap ? LNV_VT_ "-metal-hw" : LNV_VT_ "-metal-iosurface") : LNV_VT_ "-sw");
    return LNV_OK;
}

void lnv_media_apple_test_cut_(LnvMediaVideoDecoder *dec, uint32_t refuses)
{
    MacVtDecImpl_ *im = (MacVtDecImpl_ *)dec->impl;
    @autoreleasepool {
        mac_vt_drop_reader_(im);
    }
    im->test_refuses = refuses;
    im->cut = true;
    im->retry_ns = 0;
}

#elif defined(__APPLE__)

void lnv_media_apple_video_probe_caps_(LnvContext *ctx, const LnvGpuDevice *gpu,
                                       const LnvMediaVideoCapsQuery *query,
                                       LnvMediaVideoCaps *out_caps)
{
    (void)ctx; (void)gpu; (void)query; (void)out_caps;
}

LnvResult lnv_media_apple_video_create_(LnvMediaVideoDecoder *dec, const LnvMediaVideoDecoderDesc *desc)
{
    (void)desc;
    return lnv_context_fail(dec->ctx, LNV_ERR_UNSUPPORTED,
                            "media/apple: platform video decoder disabled (LNV_MEDIA_PLATFORM=OFF)");
}

#if defined(LNV_HAS_GPU)
void *lnv_media_apple_metal_cache_create_(LnvGpuDevice *gpu) { (void)gpu; return NULL; }
void  lnv_media_apple_metal_cache_flush_(void *cache) { (void)cache; }
void  lnv_media_apple_metal_cache_destroy_(void *cache) { (void)cache; }
void  lnv_media_apple_cv_texture_release_(void *cv_tex) { (void)cv_tex; }
LnvResult lnv_media_apple_frame_import_metal_(const LnvMediaVideoFrame *frame, LnvGpuDevice *gpu,
                                              void *cv_metal_cache, LnvGpuTexture out_planes[2],
                                              void *out_cv_textures[2])
{
    (void)frame; (void)gpu; (void)cv_metal_cache;
    out_planes[0].id = 0u; out_planes[1].id = 0u;
    out_cv_textures[0] = NULL; out_cv_textures[1] = NULL;
    return LNV_ERR_UNSUPPORTED;
}
#endif

#endif /* __APPLE__ */
