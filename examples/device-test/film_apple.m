/*
 * The films of the pages for sound and for colours: the device records them itself, with the encoders that it has. HEVC with 10 bits, as its
 * camera makes, or H.264 where that cannot be; the one in HDR has no such way out. Manual reference counting, as in src/platform/backend_ios.m (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "color.h"
#include "device.h"
#include "sound.h"

#include "lunivect/core/files.h"

#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#define FILM_W 640u
#define FILM_H 360u
#define FILM_FPS DT_FILM_FPS
#define FILM_FRAMES DT_FILM_PICTURES
#define FILM_RATE 44100u
#define FILM_STEP (FILM_RATE / FILM_FPS)             /* samples for each picture */
#define FILM_PATIENCE_NS (60000 * LNV_NS_PER_MS)         /* for one picture: the system's recorder in a simulator on a busy machine */
#define FILM_SHOWN 6u                                /* pictures that the white square and the beep last */

typedef struct Film {
    AVAssetWriter *writer;
    AVAssetWriterInput *video, *audio;
    AVAssetWriterInputPixelBufferAdaptor *pictures;
    CMAudioFormatDescriptionRef format;
} Film;

static bool film_start(Film *f, NSURL *url, bool ten)
{
    NSDictionary *how = @{AVVideoAverageBitRateKey : @(600000), AVVideoMaxKeyFrameIntervalKey : @(FILM_FPS)};
    NSDictionary *vs, *as, *px;
    AudioStreamBasicDescription d;
    if (ten) {
        how = @{AVVideoAverageBitRateKey : @(600000), AVVideoMaxKeyFrameIntervalKey : @(FILM_FPS),
                AVVideoProfileLevelKey : (NSString *)kVTProfileLevel_HEVC_Main10_AutoLevel};
    }
    vs = @{AVVideoCodecKey : ten ? AVVideoCodecTypeHEVC : AVVideoCodecTypeH264, AVVideoWidthKey : @(FILM_W), AVVideoHeightKey : @(FILM_H),
           AVVideoCompressionPropertiesKey : how};
    as = @{AVFormatIDKey : @(kAudioFormatMPEG4AAC), AVSampleRateKey : @(FILM_RATE), AVNumberOfChannelsKey : @(1), AVEncoderBitRateKey : @(64000)};
    px = @{(NSString *)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA), (NSString *)kCVPixelBufferWidthKey : @(FILM_W),
           (NSString *)kCVPixelBufferHeightKey : @(FILM_H)};
    memset(&d, 0, sizeof(d));
    d.mSampleRate = (Float64)FILM_RATE;
    d.mFormatID = kAudioFormatLinearPCM;
    d.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    d.mBytesPerPacket = d.mBytesPerFrame = 2u;
    d.mFramesPerPacket = d.mChannelsPerFrame = 1u;
    d.mBitsPerChannel = 16u;
    [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
    f->writer = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:nil];
    if (f->writer == nil || ![f->writer canApplyOutputSettings:vs forMediaType:AVMediaTypeVideo]) return false;
    f->video = [[AVAssetWriterInput alloc] initWithMediaType:AVMediaTypeVideo outputSettings:vs];
    f->audio = [[AVAssetWriterInput alloc] initWithMediaType:AVMediaTypeAudio outputSettings:as];
    f->pictures = [[AVAssetWriterInputPixelBufferAdaptor alloc] initWithAssetWriterInput:f->video sourcePixelBufferAttributes:px];
    if (![f->writer canAddInput:f->video]) return false;
    [f->writer addInput:f->video];
    if (![f->writer canAddInput:f->audio]) return false;
    [f->writer addInput:f->audio];
    if (CMAudioFormatDescriptionCreate(kCFAllocatorDefault, &d, 0, NULL, 0, NULL, NULL, &f->format) != noErr) return false;
    if (![f->writer startWriting]) return false;
    [f->writer startSessionAtSourceTime:kCMTimeZero];
    return true;
}

static bool film_picture(const Film *f, uint32_t at)
{
    const uint32_t size = 72u, y0 = (FILM_H - size) / 2u;
    const uint32_t way = FILM_W - size, turn = at * 4u % (2u * way), x0 = turn < way ? turn : 2u * way - turn;
    const bool white = at % FILM_FPS < FILM_SHOWN;
    CVPixelBufferRef px = NULL;
    uint32_t row[FILM_W], x, y;
    uint8_t *base;
    size_t stride;
    BOOL ok;
    if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, f->pictures.pixelBufferPool, &px) != kCVReturnSuccess || px == NULL) return false;
    CVPixelBufferLockBaseAddress(px, 0);
    base = (uint8_t *)CVPixelBufferGetBaseAddress(px);
    stride = CVPixelBufferGetBytesPerRow(px);
    for (y = 0u; y < FILM_H; ++y) {
        for (x = 0u; x < FILM_W; ++x) row[x] = 0xff000000u | (20u + y / 6u) << 16u | (40u + x / 10u) << 8u | (90u + y / 4u);
        if (y >= y0 && y < y0 + size) {
            for (x = x0; x < x0 + size; ++x) row[x] = white ? 0xffffffffu : 0xffd06020u;
        }
        memcpy(base + (size_t)y * stride, row, sizeof(row));
    }
    CVPixelBufferUnlockBaseAddress(px, 0);
    ok = [f->pictures appendPixelBuffer:px withPresentationTime:CMTimeMake((int64_t)at, (int32_t)FILM_FPS)];
    CVPixelBufferRelease(px);
    return ok ? true : false;
}

static bool film_sound(const Film *f, uint32_t at)
{
    const uint32_t from = at % FILM_FPS * FILM_STEP, lasts = FILM_SHOWN * FILM_STEP;
    int16_t pcm[FILM_STEP];
    CMBlockBufferRef block = NULL;
    CMSampleBufferRef samples = NULL;
    BOOL ok = NO;
    uint32_t i;
    for (i = 0u; i < FILM_STEP; ++i) {
        const uint32_t t = from + i;
        const double edge = t < 200u ? t / 200.0 : t + 200u > lasts ? (double)(lasts - t) / 200.0 : 1.0;          /* no click */
        pcm[i] = t < lasts ? (int16_t)(9000.0 * edge * sin(2.0 * M_PI * 880.0 * t / FILM_RATE)) : (int16_t)0;
    }
    if (CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, sizeof(pcm), kCFAllocatorDefault, NULL, 0, sizeof(pcm),
                                           kCMBlockBufferAssureMemoryNowFlag, &block) == noErr &&
        CMBlockBufferReplaceDataBytes(pcm, block, 0, sizeof(pcm)) == noErr &&
        CMAudioSampleBufferCreateReadyWithPacketDescriptions(kCFAllocatorDefault, block, f->format, (CMItemCount)FILM_STEP,
                                                             CMTimeMake((int64_t)at * FILM_STEP, (int32_t)FILM_RATE), NULL, &samples) == noErr) {
        ok = [f->audio appendSampleBuffer:samples];
    }
    if (samples != NULL) CFRelease(samples);
    if (block != NULL) CFRelease(block);
    return ok ? true : false;
}

/* What was put in becomes a file, or is thrown away. */
static bool film_end(Film *f, bool ok)
{
    if (ok) {
        dispatch_semaphore_t over = dispatch_semaphore_create(0);
        [f->writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(over); }];
        dispatch_semaphore_wait(over, DISPATCH_TIME_FOREVER);
        dispatch_release(over);
        ok = f->writer.status == AVAssetWriterStatusCompleted;
    } else if (f->writer != nil && f->writer.status == AVAssetWriterStatusWriting) {
        [f->writer cancelWriting];
    }
    if (!ok) {
        NSError *e = f->writer.error;
        fprintf(stderr, "[film] not recorded: the writer is in state %ld, %s %ld\n", (long)f->writer.status, e != nil ? e.domain.UTF8String : "no error",
                (long)e.code);
    }
    if (f->format != NULL) CFRelease(f->format);
    [f->pictures release];
    [f->audio release];
    [f->video release];
    [f->writer release];
    return ok;
}

/* Each of the two goes in whenever the writer wants more of it, and says at once when it has no more. In turns, one of them at a time, the
 * writer on a Mac waits for ever: it wants many more pictures before it takes the next sound. */
static bool film_fill(const Film *f, uint32_t *pictures, uint32_t *sounds)
{
    int64_t since = lnv_time_now_ns();
    while (*pictures < FILM_FRAMES || *sounds < FILM_FRAMES) {
        bool some = false;
        if (f->writer.status != AVAssetWriterStatusWriting) return false;
        @autoreleasepool {
            if (*pictures < FILM_FRAMES && f->video.readyForMoreMediaData) {
                if (!film_picture(f, *pictures)) return false;
                if (++*pictures == FILM_FRAMES) [f->video markAsFinished];
                some = true;
            }
            if (*sounds < FILM_FRAMES && f->audio.readyForMoreMediaData) {
                if (!film_sound(f, *sounds)) return false;
                if (++*sounds == FILM_FRAMES) [f->audio markAsFinished];
                some = true;
            }
        }
        if (some) {
            since = lnv_time_now_ns();
        } else {
            if (lnv_time_now_ns() - since > FILM_PATIENCE_NS) return false;
            [NSThread sleepForTimeInterval:0.001];
        }
    }
    return true;
}

static bool film_make(NSURL *url, bool ten)
{
    Film f;
    bool ok;
    uint32_t pictures = 0u, sounds = 0u;
    memset(&f, 0, sizeof(f));
    ok = film_start(&f, url, ten) && film_fill(&f, &pictures, &sounds);
    if (!ok) fprintf(stderr, "[film] %s: %u pictures and %u pieces of sound of %u have gone in\n", ten ? "10 bits" : "8 bits", pictures, sounds, FILM_FRAMES);
    return film_end(&f, ok);
}

LnvResult dt_device_film(const char *path)
{
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        return film_make(url, true) || film_make(url, false) || film_make(url, false) ? LNV_OK : LNV_ERR_UNSUPPORTED;
    }
}

/* ==== In HDR ================================================================================== */

static bool hdr_start(Film *f, NSURL *url)
{
    NSDictionary *how = @{AVVideoAverageBitRateKey : @(4000000), AVVideoMaxKeyFrameIntervalKey : @(DT_HDR_FPS),
                          AVVideoProfileLevelKey : (NSString *)kVTProfileLevel_HEVC_Main10_AutoLevel};
    NSDictionary *color = @{AVVideoColorPrimariesKey : AVVideoColorPrimaries_ITU_R_2020,
                            AVVideoTransferFunctionKey : AVVideoTransferFunction_ITU_R_2100_HLG,
                            AVVideoYCbCrMatrixKey : AVVideoYCbCrMatrix_ITU_R_2020};
    NSDictionary *vs = @{AVVideoCodecKey : AVVideoCodecTypeHEVC, AVVideoWidthKey : @(DT_HDR_W), AVVideoHeightKey : @(DT_HDR_H),
                         AVVideoColorPropertiesKey : color, AVVideoCompressionPropertiesKey : how};
    NSDictionary *px = @{(NSString *)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange),
                         (NSString *)kCVPixelBufferWidthKey : @(DT_HDR_W), (NSString *)kCVPixelBufferHeightKey : @(DT_HDR_H)};
    [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
    f->writer = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:nil];
    if (f->writer == nil || ![f->writer canApplyOutputSettings:vs forMediaType:AVMediaTypeVideo]) return false;
    f->video = [[AVAssetWriterInput alloc] initWithMediaType:AVMediaTypeVideo outputSettings:vs];
    f->pictures = [[AVAssetWriterInputPixelBufferAdaptor alloc] initWithAssetWriterInput:f->video sourcePixelBufferAttributes:px];
    if (![f->writer canAddInput:f->video]) return false;
    [f->writer addInput:f->video];
    if (![f->writer startWriting]) return false;
    [f->writer startSessionAtSourceTime:kCMTimeZero];
    return true;
}

static bool film_ready(const Film *f, AVAssetWriterInput *input)
{
    const int64_t from = lnv_time_now_ns();
    while (!input.readyForMoreMediaData) {
        if (f->writer.status != AVAssetWriterStatusWriting || lnv_time_now_ns() - from > FILM_PATIENCE_NS) return false;
        [NSThread sleepForTimeInterval:0.001];
    }
    return true;
}

static bool hdr_picture(const Film *f, uint32_t at)
{
    CVPixelBufferRef px = NULL;
    BOOL ok;
    if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, f->pictures.pixelBufferPool, &px) != kCVReturnSuccess || px == NULL) return false;
    /* It is what the file says: nothing is to be converted on the way. */
    CVBufferSetAttachment(px, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(px, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_2100_HLG, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(px, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
    CVPixelBufferLockBaseAddress(px, 0);
    dt_hdr_picture(at, DT_HDR_HLG, (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(px, 0), CVPixelBufferGetBytesPerRowOfPlane(px, 0),
                   (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(px, 1), CVPixelBufferGetBytesPerRowOfPlane(px, 1));
    CVPixelBufferUnlockBaseAddress(px, 0);
    ok = [f->pictures appendPixelBuffer:px withPresentationTime:CMTimeMake((int64_t)at, (int32_t)DT_HDR_FPS)];
    CVPixelBufferRelease(px);
    return ok ? true : false;
}

LnvResult dt_device_film_hdr(const char *path)
{
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        Film f;
        bool ok;
        uint32_t i;
        memset(&f, 0, sizeof(f));
        ok = hdr_start(&f, url);
        for (i = 0u; i < DT_HDR_FRAMES && ok; ++i) {
            @autoreleasepool {
                ok = film_ready(&f, f.video) && hdr_picture(&f, i);
            }
        }
        if (ok) [f.video markAsFinished];
        return film_end(&f, ok) ? LNV_OK : LNV_ERR_UNSUPPORTED;
    }
}
