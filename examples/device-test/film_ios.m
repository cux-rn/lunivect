/*
 * The film of the page for sound: the device records it itself, with the encoders that it has. HEVC with 10 bits, as its camera makes, or
 * H.264 where that cannot be. Manual reference counting, as in src/platform/backend_ios.m (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "device.h"

#include "lunivect/core/files.h"

#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <math.h>
#include <string.h>

#define FILM_W 640u
#define FILM_H 360u
#define FILM_FPS 30u
#define FILM_FRAMES 300u
#define FILM_RATE 44100u
#define FILM_STEP (FILM_RATE / FILM_FPS)             /* samples for each picture */
#define FILM_SHOWN 3u                                /* pictures that the white square and the beep last */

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

/* The two go into the file by turns, so neither has to wait for the other for long. */
static bool film_ready(const Film *f, AVAssetWriterInput *input)
{
    uint32_t waited = 0u;
    while (!input.readyForMoreMediaData) {
        if (f->writer.status != AVAssetWriterStatusWriting || ++waited > 10000u) return false;
        [NSThread sleepForTimeInterval:0.001];
    }
    return true;
}

static bool film_picture(const Film *f, uint32_t at)
{
    const uint32_t size = 72u, y0 = (FILM_H - size) / 2u;
    const uint32_t way = FILM_W - size, turn = at * 8u % (2u * way), x0 = turn < way ? turn : 2u * way - turn;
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

static bool film_make(NSURL *url, bool ten)
{
    Film f;
    bool ok;
    uint32_t i;
    memset(&f, 0, sizeof(f));
    ok = film_start(&f, url, ten);
    for (i = 0u; i < FILM_FRAMES && ok; ++i) {
        @autoreleasepool {
            ok = film_ready(&f, f.video) && film_picture(&f, i) && film_ready(&f, f.audio) && film_sound(&f, i);
        }
    }
    if (ok) {
        dispatch_semaphore_t over = dispatch_semaphore_create(0);
        [f.video markAsFinished];
        [f.audio markAsFinished];
        [f.writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(over); }];
        dispatch_semaphore_wait(over, DISPATCH_TIME_FOREVER);
        dispatch_release(over);
        ok = f.writer.status == AVAssetWriterStatusCompleted;
    } else if (f.writer != nil && f.writer.status == AVAssetWriterStatusWriting) {
        [f.writer cancelWriting];
    }
    if (f.format != NULL) CFRelease(f.format);
    [f.pictures release];
    [f.audio release];
    [f.video release];
    [f.writer release];
    return ok;
}

LnvResult dt_device_film(const char *path)
{
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        return film_make(url, true) || film_make(url, false) ? LNV_OK : LNV_ERR_UNSUPPORTED;
    }
}
