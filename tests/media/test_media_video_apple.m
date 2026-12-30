/*
 * Lunivect Media - macOS AVFoundation + VideoToolbox + CVMetalTextureCache zero-copy & software
 * fallback test (T4-MED-04, ADR-0008 §3.1, RFC-0019 §2.3).
 * SPDX-License-Identifier: MIT
 *
 * Synthesizes a 128x64 @ 30 fps 30-frame H.264 MP4 at runtime using Apple AVAssetWriter (zero
 * checked-in patented video files), then verifies:
 *   1. lnv_media_video_caps on Metal (H.264/HEVC)
 *   2. VideoToolbox + CVMetalTextureCache NV12 zero-copy path (is_gpu_backed == true,
 *      cpu_planes -> LNV_ERR_UNSUPPORTED, Render2D YUV->RGB pixel readback)
 *   3. LnvMediaPlayer zero-copy Metal presentation end-to-end
 *   4. Software fallback path (prefer_hardware == false, CPU NV12 planes, exact seek <= 1 frame)
 * and with others: ten bits, and the decoder taken away for a time, as iOS does it in the background (T7-IOS-01).
 */
#include "lnv_test.h"
#include "lunivect/media.h"
#include "media_internal.h"

#if defined(__APPLE__) && defined(LNV_HAS_RENDER2D) && defined(LNV_TEST_MEDIA_PLATFORM)

#include "lunivect/gpu.h"
#include "lunivect/render2d.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static NSString *apple_test_cfstr_(CFStringRef s)
{
    return (NSString *)(uintptr_t)s;
}

/* `ten`: HEVC with ten bits, else H.264. */
static bool apple_synth_mp4_(bool ten, char *out_path, size_t cap)
{
    @autoreleasepool {
        NSString *dir = NSTemporaryDirectory();
        NSString *file = [dir stringByAppendingPathComponent:
            [NSString stringWithFormat:@"lnv_med04_%s_%d.mp4", ten ? "hevc10" : "h264", (int)getpid()]];
        NSURL *url = [NSURL fileURLWithPath:file];
        NSError *err = nil;
        AVAssetWriter *writer;
        NSDictionary *video_settings;
        AVAssetWriterInput *input;
        NSDictionary *buf_attrs;
        AVAssetWriterInputPixelBufferAdaptor *adaptor;
        uint32_t frame_idx;
        dispatch_semaphore_t sem;

        [[NSFileManager defaultManager] removeItemAtURL:url error:nil];

        writer = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:&err];
        if (writer == nil) return false;

        video_settings = ten ? @{
            AVVideoCodecKey : AVVideoCodecTypeHEVC,
            AVVideoWidthKey : @(128),
            AVVideoHeightKey : @(64),
            AVVideoCompressionPropertiesKey : @{
                AVVideoMaxKeyFrameIntervalKey : @(15),
                AVVideoAllowFrameReorderingKey : @NO,
                AVVideoAverageBitRateKey : @(400000),
                AVVideoProfileLevelKey : apple_test_cfstr_(kVTProfileLevel_HEVC_Main10_AutoLevel),
            },
        } : @{
            AVVideoCodecKey : AVVideoCodecTypeH264,
            AVVideoWidthKey : @(128),
            AVVideoHeightKey : @(64),
            AVVideoCompressionPropertiesKey : @{
                AVVideoMaxKeyFrameIntervalKey : @(15),
                AVVideoAllowFrameReorderingKey : @NO,
                AVVideoAverageBitRateKey : @(400000),
            },
        };
        if (![writer canApplyOutputSettings:video_settings forMediaType:AVMediaTypeVideo]) {
            [writer release];
            return false;
        }
        input = [[AVAssetWriterInput alloc] initWithMediaType:AVMediaTypeVideo outputSettings:video_settings];
        if (input == nil || ![writer canAddInput:input]) {
            [input release];
            [writer release];
            return false;
        }
        input.expectsMediaDataInRealTime = NO;

        buf_attrs = @{
            apple_test_cfstr_(kCVPixelBufferPixelFormatTypeKey) : @(kCVPixelFormatType_32BGRA),
            apple_test_cfstr_(kCVPixelBufferWidthKey) : @(128),
            apple_test_cfstr_(kCVPixelBufferHeightKey) : @(64),
        };
        adaptor = [[AVAssetWriterInputPixelBufferAdaptor alloc]
            initWithAssetWriterInput:input sourcePixelBufferAttributes:buf_attrs];
        [writer addInput:input];
        if (![writer startWriting]) {
            [adaptor release];
            [input release];
            [writer release];
            return false;
        }
        [writer startSessionAtSourceTime:kCMTimeZero];

        for (frame_idx = 0u; frame_idx < 30u; ++frame_idx) {
            CVPixelBufferRef pb = NULL;
            CVReturn cvr;
            while (!input.readyForMoreMediaData && writer.status == AVAssetWriterStatusWriting) {
                [NSThread sleepForTimeInterval:0.001];
            }
            cvr = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, adaptor.pixelBufferPool, &pb);
            if (cvr != kCVReturnSuccess || pb == NULL) {
                [writer cancelWriting];
                [adaptor release];
                [input release];
                [writer release];
                return false;
            }
            CVPixelBufferLockBaseAddress(pb, 0);
            {
                uint8_t *base = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
                size_t stride = CVPixelBufferGetBytesPerRow(pb);
                uint32_t y, x;
                for (y = 0u; y < 64u; ++y) {
                    uint8_t *row = base + (size_t)y * stride;
                    for (x = 0u; x < 128u; ++x) {
                        uint8_t r = 0u, g = 0u, b = 0u;
                        if (y < 32u) {
                            /* Top half: Red, Green, Blue, White bars (BGRA layout). */
                            if (x < 32u) { r = 255u; }
                            else if (x < 64u) { g = 255u; }
                            else if (x < 96u) { b = 255u; }
                            else { r = 255u; g = 255u; b = 255u; }
                        } else {
                            uint8_t v = (uint8_t)((frame_idx * 8u) & 0xFFu);
                            r = v; g = v; b = v;
                        }
                        row[x * 4u + 0u] = b;
                        row[x * 4u + 1u] = g;
                        row[x * 4u + 2u] = r;
                        row[x * 4u + 3u] = 255u;
                    }
                }
            }
            CVPixelBufferUnlockBaseAddress(pb, 0);
            {
                CMTime pts = CMTimeMake((int64_t)frame_idx, 30);
                if (![adaptor appendPixelBuffer:pb withPresentationTime:pts]) {
                    CVPixelBufferRelease(pb);
                    [writer cancelWriting];
                    [adaptor release];
                    [input release];
                    [writer release];
                    return false;
                }
            }
            CVPixelBufferRelease(pb);
        }

        [input markAsFinished];
        sem = dispatch_semaphore_create(0);
        [writer finishWritingWithCompletionHandler:^{
            dispatch_semaphore_signal(sem);
        }];
        dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
        dispatch_release(sem);

        {
            BOOL ok = (writer.status == AVAssetWriterStatusCompleted);
            if (ok) {
                snprintf(out_path, cap, "%s", [file UTF8String]);
            }
            [adaptor release];
            [input release];
            [writer release];
            return ok ? true : false;
        }
    }
}

static void apple_verify_yuv_bars_(LnvGpuDevice *gpu, LnvRender2D *r2d,
                                   LnvGpuTexture rt, LnvGpuBuffer rb,
                                   const LnvGpuYuvFrame *yf)
{
    LnvRender2DTarget tgt;
    LnvCanvas *cv = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint8_t px[128u * 64u * 4u];

    memset(&tgt, 0, sizeof(tgt));
    tgt.size = (uint32_t)sizeof(tgt);
    tgt.texture = rt;
    tgt.load = LNV_GPU_LOAD_CLEAR;
    tgt.clear_color = lnv_color8(0, 0, 0, 255);
    tgt.content_scale = 1.0f;

    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
    lnv_canvas_draw_yuv(cv, yf, lnv_rect(0.0f, 0.0f, 128.0f, 64.0f),
                        lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
    LNV_CHECK_EQ_INT(lnv_render2d_end(r2d, cv, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(gpu, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = 128u;
    reg.height = 64u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 512u);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(gpu, cmd), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(gpu, rb, 0u, px, sizeof(px)), LNV_OK);

    {
        const uint8_t *pr = px + (16u * 128u + 16u) * 4u;
        const uint8_t *pg = px + (16u * 128u + 48u) * 4u;
        const uint8_t *pb = px + (16u * 128u + 80u) * 4u;
        const uint8_t *pw = px + (16u * 128u + 112u) * 4u;
        LNV_CHECK(pr[0] >= 200u && pr[1] <= 55u && pr[2] <= 55u);
        LNV_CHECK(pg[0] <= 55u && pg[1] >= 200u && pg[2] <= 55u);
        LNV_CHECK(pb[0] <= 55u && pb[1] <= 55u && pb[2] >= 200u);
        LNV_CHECK(pw[0] >= 200u && pw[1] >= 200u && pw[2] >= 200u);
    }
}

void lnv_test_media_video_apple_vt_(void)
{
    char mp4_path[512];
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTexture rt = {0};
    LnvGpuBuffer rb = {0};

    if (!apple_synth_mp4_(false, mp4_path, sizeof(mp4_path))) {
        printf("  SKIP media.video.apple_vt_metal: AVAssetWriter H.264 synth unavailable\n");
        return;
    }

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    dd.backend = LNV_GPU_BACKEND_METAL;
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &gpu) == LNV_OK);
    {
        LnvGpuCaps gc = lnv_gpu_caps_init();
        LNV_CHECK_OK(lnv_gpu_device_caps(gpu, &gc));
        LNV_CHECK(gc.external_texture_nv12);
    }

    LNV_REQUIRE(lnv_render2d_create(gpu, NULL, &r2d) == LNV_OK);
    {
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 128u;
        td.height = 64u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, NULL, &rt) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 512u * 64u;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(gpu, &bd, NULL, &rb) == LNV_OK);
    }

    /* 1. Capability probe on Metal for H.264 & HEVC. */
    {
        LnvMediaVideoCapsQuery q;
        LnvMediaVideoCaps c;
        memset(&q, 0, sizeof(q));
        q.size = (uint32_t)sizeof(q);
        q.codec = LNV_MEDIA_CODEC_H264;
        q.width = 1920u;
        q.height = 1080u;
        q.bit_depth = 8u;
        LNV_CHECK_EQ_INT(lnv_media_video_caps(ctx, gpu, &q, &c), LNV_OK);
        LNV_CHECK(c.software_supported);
        LNV_CHECK(c.zero_copy_supported);
        LNV_CHECK_EQ_INT(c.preferred_layer, LNV_MEDIA_LAYER_PLATFORM);
        printf("  apple_vt_caps(h264): detail='%s' hw=%d zc=%d\n",
               c.detail, c.hardware_supported ? 1 : 0, c.zero_copy_supported ? 1 : 0);
    }

    /* 2. Zero-copy VideoToolbox + CVMetalTextureCache path (direct decoder + LnvMediaPlayer). */
    {
        LnvMediaSource *src = NULL;
        LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaVideoDecodeInfo di;
        LnvMediaVideoFrame *f = NULL;
        LnvMediaVideoFrameInfo fi;
        LnvMediaVideoCpuPlanes dummy_cp;
        void *cv_cache = NULL;
        LnvGpuTexture planes[2] = { {0}, {0} };
        void *cv_tex[2] = { NULL, NULL };
        LnvGpuYuvFrame yf;

        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, mp4_path, NULL, &src) == LNV_OK);
        vd.gpu = gpu;
        vd.prefer_hardware = true;
        vd.allow_software_fallback = true;
        LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_info(dec, &di), LNV_OK);
        LNV_CHECK_EQ_INT(di.active_layer, LNV_MEDIA_LAYER_PLATFORM);
        LNV_CHECK(di.zero_copy_active);
        printf("  apple_vt_zc: detail='%s' hw=%d zc=%d\n",
               di.detail, di.hardware_active ? 1 : 0, di.zero_copy_active ? 1 : 0);

        LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &f) == LNV_OK && f != NULL);
        LNV_CHECK_EQ_INT(lnv_media_video_frame_info(f, &fi), LNV_OK);
        LNV_CHECK_EQ_INT(fi.width, 128u);
        LNV_CHECK_EQ_INT(fi.height, 64u);
        LNV_CHECK(fi.is_gpu_backed);
        LNV_CHECK_EQ_INT(lnv_media_video_frame_cpu_planes(f, &dummy_cp), LNV_ERR_UNSUPPORTED);

        cv_cache = lnv_media_apple_metal_cache_create_(gpu);
        LNV_REQUIRE(cv_cache != NULL);
        LNV_REQUIRE(lnv_media_apple_frame_import_metal_(f, gpu, cv_cache, planes, cv_tex) == LNV_OK);

        memset(&yf, 0, sizeof(yf));
        yf.size = (uint32_t)sizeof(yf);
        yf.planes[0] = planes[0];
        yf.planes[1] = planes[1];
        yf.plane_count = 2u;
        yf.layout = fi.layout;
        yf.color_space = fi.color_space;
        yf.width = fi.width;
        yf.height = fi.height;
        apple_verify_yuv_bars_(gpu, r2d, rt, rb, &yf);

        lnv_gpu_texture_destroy(gpu, planes[0]);
        lnv_gpu_texture_destroy(gpu, planes[1]);
        lnv_media_apple_cv_texture_release_(cv_tex[0]);
        lnv_media_apple_cv_texture_release_(cv_tex[1]);
        lnv_media_apple_metal_cache_destroy_(cv_cache);
        lnv_media_video_frame_release(f);
        lnv_media_video_decoder_destroy(dec);

        /* Also exercise LnvMediaPlayer end-to-end zero-copy presentation on Metal! */
        {
            LnvMediaPlayerDesc pd;
            LnvMediaPlayer *pl = NULL;
            LnvMediaPresentedFrame pf;
            memset(&pd, 0, sizeof(pd));
            pd.size = (uint32_t)sizeof(pd);
            pd.gpu = gpu;
            pd.flags = LNV_MEDIA_PLAYER_MANUAL;
            LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &pl) == LNV_OK);
            LNV_REQUIRE(lnv_media_player_open(pl, src) == LNV_OK);
            LNV_REQUIRE(lnv_media_player_step_manual(pl, 2u, 0u) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_media_player_acquire_frame(pl, 0, &pf) == LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
            LNV_CHECK(pf.has_frame);
            LNV_CHECK(pf.zero_copy);
            LNV_CHECK_EQ_INT(pf.yuv.plane_count, 2u);
            apple_verify_yuv_bars_(gpu, r2d, rt, rb, &pf.yuv);
            lnv_media_player_destroy(pl);
        }
        lnv_media_source_destroy(src);
    }

    /* 3. Software fallback path (prefer_hardware = false): CPU NV12 planes + exact seeks. */
    {
        LnvMediaSource *src = NULL;
        LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaVideoDecodeInfo di;
        LnvMediaVideoFrame *f = NULL;
        LnvMediaVideoFrameInfo fi;
        LnvMediaVideoCpuPlanes cp;
        LnvGpuTexture ty = {0}, tuv = {0};
        LnvGpuYuvFrame yf;
        uint32_t s;

        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, mp4_path, NULL, &src) == LNV_OK);
        vd.gpu = NULL;
        vd.prefer_hardware = false;
        LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_info(dec, &di), LNV_OK);
        LNV_CHECK_EQ_INT(di.active_layer, LNV_MEDIA_LAYER_PLATFORM);
        LNV_CHECK(!di.zero_copy_active);

        LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &f) == LNV_OK && f != NULL);
        LNV_CHECK_EQ_INT(lnv_media_video_frame_info(f, &fi), LNV_OK);
        LNV_CHECK(!fi.is_gpu_backed);
        LNV_REQUIRE(lnv_media_video_frame_cpu_planes(f, &cp) == LNV_OK);
        LNV_CHECK_EQ_INT(cp.plane_count, 2u);

        {
            LnvGpuTextureDesc td;
            LnvGpuTextureData init;
            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            td.format = LNV_GPU_FORMAT_R8_UNORM;
            td.width = cp.width[0];
            td.height = cp.height[0];
            td.mip_levels = 1u;
            td.sample_count = 1u;
            td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
            init.data = cp.data[0];
            init.row_pitch = cp.row_pitch[0];
            LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, &init, &ty) == LNV_OK);

            td.format = LNV_GPU_FORMAT_RG8_UNORM;
            td.width = cp.width[1];
            td.height = cp.height[1];
            init.data = cp.data[1];
            init.row_pitch = cp.row_pitch[1];
            LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, &init, &tuv) == LNV_OK);
        }
        memset(&yf, 0, sizeof(yf));
        yf.size = (uint32_t)sizeof(yf);
        yf.planes[0] = ty;
        yf.planes[1] = tuv;
        yf.plane_count = 2u;
        yf.layout = LNV_YUV_LAYOUT_NV12;
        yf.color_space = fi.color_space;
        yf.width = fi.width;
        yf.height = fi.height;
        apple_verify_yuv_bars_(gpu, r2d, rt, rb, &yf);
        lnv_gpu_texture_destroy(gpu, ty);
        lnv_gpu_texture_destroy(gpu, tuv);
        lnv_media_video_frame_release(f);

        /* Exact seek accuracy checks (<= 1 frame @ 30 fps = 34 ms). */
        for (s = 0u; s < 10u; ++s) {
            int64_t target_ns = (int64_t)((s * 3u) % 28u) * 33333333LL;
            int64_t landed_ns = -1;
            int64_t err;
            LnvMediaVideoFrame *sf = NULL;
            LnvMediaVideoFrameInfo sfi;
            LNV_REQUIRE(lnv_media_video_decoder_seek(dec, target_ns, LNV_MEDIA_SEEK_EXACT, &landed_ns) == LNV_OK);
            LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &sf) == LNV_OK && sf != NULL);
            LNV_CHECK_EQ_INT(lnv_media_video_frame_info(sf, &sfi), LNV_OK);
            err = sfi.pts_ns >= target_ns ? (sfi.pts_ns - target_ns) : (target_ns - sfi.pts_ns);
            LNV_CHECK(err <= 34000000LL);
            lnv_media_video_frame_release(sf);
        }

        lnv_media_video_decoder_destroy(dec);
        lnv_media_source_destroy(src);
    }

    (void)lnv_gpu_wait_idle(gpu);
    lnv_gpu_buffer_destroy(gpu, rb);
    lnv_gpu_texture_destroy(gpu, rt);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(gpu);
    lnv_context_destroy(ctx);
    (void)unlink(mp4_path);
}

/* Ten bits stay ten bits, and get to Metal without the CPU. */
void lnv_test_media_video_apple_10bit_(void)
{
    char mp4_path[512];
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoFrame *f = NULL;
    LnvMediaVideoFrameInfo fi;
    LnvGpuTexture planes[2] = {{0}, {0}};
    void *cache, *cv_tex[2] = {NULL, NULL};

    if (!apple_synth_mp4_(true, mp4_path, sizeof(mp4_path))) {
        printf("  SKIP media.video.apple_10bit: this machine does not encode HEVC Main10\n");
        return;
    }
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    dd.backend = LNV_GPU_BACKEND_METAL;
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &gpu) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, mp4_path, NULL, &src) == LNV_OK);
    vd.gpu = gpu;
    vd.prefer_hardware = true;
    vd.allow_software_fallback = true;
    LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);
    LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &f) == LNV_OK && f != NULL);
    LNV_CHECK_OK(lnv_media_video_frame_info(f, &fi));
    LNV_CHECK(fi.is_gpu_backed);
    LNV_CHECK_EQ_INT(fi.layout, LNV_YUV_LAYOUT_P010);

    cache = lnv_media_apple_metal_cache_create_(gpu);
    LNV_REQUIRE(cache != NULL);
    LNV_CHECK_OK(lnv_media_apple_frame_import_metal_(f, gpu, cache, planes, cv_tex));
    if (planes[0].id != 0u) {
        LnvRender2D *r2d = NULL;
        LnvGpuTexture rt = {0};
        LnvGpuBuffer rb = {0};
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        LnvGpuYuvFrame yf;
        LNV_REQUIRE(lnv_render2d_create(gpu, NULL, &r2d) == LNV_OK);
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 128u;
        td.height = 64u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, NULL, &rt) == LNV_OK);
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 512u * 64u;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(gpu, &bd, NULL, &rb) == LNV_OK);
        memset(&yf, 0, sizeof(yf));
        yf.size = (uint32_t)sizeof(yf);
        yf.planes[0] = planes[0];
        yf.planes[1] = planes[1];
        yf.plane_count = 2u;
        yf.layout = fi.layout;
        yf.color_space = fi.color_space;
        yf.width = fi.width;
        yf.height = fi.height;
        apple_verify_yuv_bars_(gpu, r2d, rt, rb, &yf);
        lnv_gpu_texture_destroy(gpu, planes[0]);
        lnv_gpu_texture_destroy(gpu, planes[1]);
        lnv_media_apple_cv_texture_release_(cv_tex[0]);
        lnv_media_apple_cv_texture_release_(cv_tex[1]);
        lnv_gpu_buffer_destroy(gpu, rb);
        lnv_gpu_texture_destroy(gpu, rt);
        lnv_render2d_destroy(r2d);
    }
    lnv_media_apple_metal_cache_destroy_(cache);
    lnv_media_video_frame_release(f);
    lnv_media_video_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    lnv_gpu_device_destroy(gpu);
    lnv_context_destroy(ctx);
    (void)unlink(mp4_path);
}

/* The next picture, however often the decoder says that it is not there. */
static LnvMediaVideoFrame *apple_next_(LnvMediaVideoDecoder *dec, uint32_t *waits)
{
    LnvMediaVideoFrame *f = NULL;
    uint32_t n;
    for (n = 0u; n < 1000u; ++n) {
        const LnvResult r = lnv_media_video_decoder_read_frame(dec, &f);
        if (r != LNV_ERR_TIMEOUT) {
            LNV_CHECK_OK(r);
            return f;
        }
        *waits += 1u;
    }
    lnv_test_failf(__FILE__, __LINE__, "the decoder does not come back");
    return NULL;
}

/* iOS takes the decoder away in the background. Nothing is lost and nothing comes twice when it is there again. */
void lnv_test_media_video_apple_cut_(void)
{
    char mp4_path[512];
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoFrame *f;
    int64_t pts[40], landed = -1;
    uint32_t n, count = 0u, waits;

    if (!apple_synth_mp4_(false, mp4_path, sizeof(mp4_path))) {
        printf("  SKIP media.video.apple_cut: AVAssetWriter H.264 synth unavailable\n");
        return;
    }
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, mp4_path, NULL, &src) == LNV_OK);
    vd.prefer_hardware = false;
    LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);
    waits = 0u;
    while (count < 40u && (f = apple_next_(dec, &waits)) != NULL) {
        LnvMediaVideoFrameInfo fi;
        LNV_CHECK_OK(lnv_media_video_frame_info(f, &fi));
        pts[count++] = fi.pts_ns;
        lnv_media_video_frame_release(f);
    }
    LNV_REQUIRE(count == 30u);
    LNV_CHECK_EQ_U64(waits, 0u);

    /* From the beginning again; at the 11th, 12th and last picture the decoder goes. */
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, 0, LNV_MEDIA_SEEK_FAST, NULL));
    for (n = 0u; n <= count; ++n) {
        LnvMediaVideoFrameInfo fi;
        const uint32_t refuses = n == 10u ? 2u : 0u;
        waits = 0u;
        if (n == 10u || n == 11u || n == count) lnv_media_apple_test_cut_(dec, refuses);
        f = apple_next_(dec, &waits);
        if (refuses != 0u) LNV_CHECK(waits >= refuses);
        if (n == count) {
            LNV_CHECK(f == NULL);
            break;
        }
        LNV_REQUIRE(f != NULL);
        LNV_CHECK_OK(lnv_media_video_frame_info(f, &fi));
        if (fi.pts_ns != pts[n]) lnv_test_failf(__FILE__, __LINE__, "picture %u: %lld ns, not %lld", (unsigned)n, (long long)fi.pts_ns, (long long)pts[n]);
        lnv_media_video_frame_release(f);
    }

    /* A jump while it is away gets there. */
    lnv_media_apple_test_cut_(dec, 2u);
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, pts[20], LNV_MEDIA_SEEK_EXACT, &landed));
    waits = 0u;
    f = apple_next_(dec, &waits);
    LNV_CHECK(waits >= 1u);
    if (f != NULL) {
        LnvMediaVideoFrameInfo fi;
        LNV_CHECK_OK(lnv_media_video_frame_info(f, &fi));
        LNV_CHECK_EQ_INT(fi.pts_ns, pts[20]);
        lnv_media_video_frame_release(f);
    }
    lnv_media_video_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
    (void)unlink(mp4_path);
}

#else

void lnv_test_media_video_apple_vt_(void)
{
    printf("  SKIP media.video.apple_vt_metal: Apple VideoToolbox/Render2D not enabled\n");
}

void lnv_test_media_video_apple_10bit_(void)
{
    printf("  SKIP media.video.apple_10bit: Apple VideoToolbox/Render2D not enabled\n");
}

void lnv_test_media_video_apple_cut_(void)
{
    printf("  SKIP media.video.apple_cut: Apple VideoToolbox/Render2D not enabled\n");
}

#endif
