/*
 * Lunivect Platform - what plays, in the control centre and on the lock screen of macOS and iOS, and the buttons there, on the keyboard and
 * on headphones (RFC-0031 section 3): MPNowPlayingInfoCenter and MPRemoteCommandCenter. Both belong to the process, and to the main thread.
 * Checks, limits and how often the position is sent are in media_controls.c, for all systems.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(__APPLE__) && (defined(LNV_PLATFORM_HAS_SDL3) || defined(LNV_PLATFORM_HAS_IOS))

#include "lunivect/media_controls.h"
#include "platform_internal.h"

#include <string.h>

#include <TargetConditionals.h>
#import <Foundation/Foundation.h>
#import <MediaPlayer/MediaPlayer.h>
#if TARGET_OS_OSX
#import <AppKit/AppKit.h>
typedef NSImage LnvMcaImage_;
#else
#import <UIKit/UIKit.h>
#include "ios_parts.h"
typedef UIImage LnvMcaImage_;
#endif

/* Asked for by this object file, so that only programs that link it load the framework. */
__asm__(".linker_option \"-framework\", \"MediaPlayer\"");

@class LnvMcaTarget_;

typedef struct LnvMca_ {
    LnvPlatform *platform;
    LnvMediaControls *mc;
    LnvMcaTarget_ *target;
    NSMutableDictionary *info;
    NSString *track;                   /* its id; nil: not known */
    uint32_t caps;                     /* those that have a target */
    LnvMediaPlaybackState state;
    LnvMcClock_ clock;
    bool live;                         /* the application has said that there is no end */
} LnvMca_;

/* There is one centre, and so one of these: a command that is still on its way when it is gone finds nobody. */
static LnvMca_ *g_mca_;

static void lnv_mca_say_(LnvMediaControlEventData *e)
{
    LnvEvent ev;
    if (g_mca_ == NULL || !lnv_media_controls_accept_cmd_(g_mca_->mc, e->cmd)) return;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_MEDIA_CONTROL;
    ev.timestamp_ns = lnv_time_now_ns();
    e->controls = g_mca_->mc;
    ev.u.media_control = *e;
    if (lnv_platform_queue_event_(g_mca_->platform, &ev, NULL, 0u) == LNV_OK) lnv_platform_wake(g_mca_->platform);
}

@interface LnvMcaTarget_ : NSObject
@end
@implementation LnvMcaTarget_

/* They come on the main thread as a rule; nothing says that they always do. */
- (MPRemoteCommandHandlerStatus)say:(LnvMediaControlEventData)e
{
    if ([NSThread isMainThread]) {
        lnv_mca_say_(&e);
    } else {
        dispatch_async(dispatch_get_main_queue(), ^{
            LnvMediaControlEventData copy = e;
            lnv_mca_say_(&copy);
        });
    }
    return MPRemoteCommandHandlerStatusSuccess;
}

- (MPRemoteCommandHandlerStatus)simple:(LnvMediaControlCmd)cmd
{
    LnvMediaControlEventData e = lnv_media_control_event_data_default();
    e.cmd = cmd;
    return [self say:e];
}

- (MPRemoteCommandHandlerStatus)play:(MPRemoteCommandEvent *)ev { (void)ev; return [self simple:LNV_MEDIA_CMD_PLAY]; }
- (MPRemoteCommandHandlerStatus)pause:(MPRemoteCommandEvent *)ev { (void)ev; return [self simple:LNV_MEDIA_CMD_PAUSE]; }
- (MPRemoteCommandHandlerStatus)toggle:(MPRemoteCommandEvent *)ev { (void)ev; return [self simple:LNV_MEDIA_CMD_TOGGLE]; }
- (MPRemoteCommandHandlerStatus)stop:(MPRemoteCommandEvent *)ev { (void)ev; return [self simple:LNV_MEDIA_CMD_STOP]; }
- (MPRemoteCommandHandlerStatus)next:(MPRemoteCommandEvent *)ev { (void)ev; return [self simple:LNV_MEDIA_CMD_NEXT]; }
- (MPRemoteCommandHandlerStatus)previous:(MPRemoteCommandEvent *)ev { (void)ev; return [self simple:LNV_MEDIA_CMD_PREVIOUS]; }

- (MPRemoteCommandHandlerStatus)seek:(MPChangePlaybackPositionCommandEvent *)ev
{
    LnvMediaControlEventData e = lnv_media_control_event_data_default();
    const double s = ev.positionTime;
    if (!(s >= 0.0 && s < 1e9)) return MPRemoteCommandHandlerStatusCommandFailed;
    e.cmd = LNV_MEDIA_CMD_SEEK_TO;
    e.position_ns = (int64_t)(s * 1e9);
    return [self say:e];
}

- (MPRemoteCommandHandlerStatus)rate:(MPChangePlaybackRateCommandEvent *)ev
{
    LnvMediaControlEventData e = lnv_media_control_event_data_default();
    if (!(ev.playbackRate > 0.0f && ev.playbackRate <= 16.0f)) return MPRemoteCommandHandlerStatusCommandFailed;
    e.cmd = LNV_MEDIA_CMD_SET_RATE;
    e.playback_rate = (double)ev.playbackRate;
    return [self say:e];
}

- (MPRemoteCommandHandlerStatus)shuffle:(MPChangeShuffleModeCommandEvent *)ev
{
    LnvMediaControlEventData e = lnv_media_control_event_data_default();
    e.cmd = LNV_MEDIA_CMD_SET_SHUFFLE;
    e.shuffle = ev.shuffleType != MPShuffleTypeOff;
    return [self say:e];
}

- (MPRemoteCommandHandlerStatus)repeat:(MPChangeRepeatModeCommandEvent *)ev
{
    LnvMediaControlEventData e = lnv_media_control_event_data_default();
    e.cmd = LNV_MEDIA_CMD_SET_REPEAT;
    e.repeat = ev.repeatType == MPRepeatTypeOne ? LNV_MEDIA_REPEAT_TRACK : ev.repeatType == MPRepeatTypeAll ? LNV_MEDIA_REPEAT_ALL : LNV_MEDIA_REPEAT_OFF;
    return [self say:e];
}

@end

/* A button is there if somebody listens to it. */
static void lnv_mca_button_(LnvMca_ *s, MPRemoteCommand *cmd, uint32_t caps, uint32_t cap, SEL action)
{
    const bool had = (s->caps & cap) != 0u, wants = (caps & cap) != 0u;
    if (wants && !had) [cmd addTarget:s->target action:action];
    if (!wants && had) [cmd removeTarget:s->target action:action];
    cmd.enabled = wants ? YES : NO;
}

static void lnv_mca_buttons_(LnvMca_ *s, uint32_t caps)
{
    MPRemoteCommandCenter *c = [MPRemoteCommandCenter sharedCommandCenter];
    const uint32_t both = LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE;
    if (caps == s->caps) return;
    if ((caps & LNV_MEDIA_CAP_SET_RATE) != 0u) c.changePlaybackRateCommand.supportedPlaybackRates = @[ @0.5, @0.75, @1.0, @1.25, @1.5, @2.0 ];
    lnv_mca_button_(s, c.playCommand, caps, LNV_MEDIA_CAP_PLAY, @selector(play:));
    lnv_mca_button_(s, c.pauseCommand, caps, LNV_MEDIA_CAP_PAUSE, @selector(pause:));
    lnv_mca_button_(s, c.togglePlayPauseCommand, caps, both, @selector(toggle:));
    lnv_mca_button_(s, c.stopCommand, caps, LNV_MEDIA_CAP_STOP, @selector(stop:));
    lnv_mca_button_(s, c.nextTrackCommand, caps, LNV_MEDIA_CAP_NEXT, @selector(next:));
    lnv_mca_button_(s, c.previousTrackCommand, caps, LNV_MEDIA_CAP_PREVIOUS, @selector(previous:));
    lnv_mca_button_(s, c.changePlaybackPositionCommand, caps, LNV_MEDIA_CAP_SEEK, @selector(seek:));
    lnv_mca_button_(s, c.changePlaybackRateCommand, caps, LNV_MEDIA_CAP_SET_RATE, @selector(rate:));
    lnv_mca_button_(s, c.changeShuffleModeCommand, caps, LNV_MEDIA_CAP_SET_SHUFFLE, @selector(shuffle:));
    lnv_mca_button_(s, c.changeRepeatModeCommand, caps, LNV_MEDIA_CAP_SET_REPEAT, @selector(repeat:));
    s->caps = caps;
}

/* All of it at once: the centre has no other way. While nothing plays, and nothing is paused either, it shows nothing. */
static void lnv_mca_show_(LnvMca_ *s)
{
    MPNowPlayingInfoCenter *center = [MPNowPlayingInfoCenter defaultCenter];
#if TARGET_OS_OSX
    /* iOS sees by itself whether the program is heard. */
    center.playbackState = s->state == LNV_MEDIA_PLAYBACK_PLAYING  ? MPNowPlayingPlaybackStatePlaying
                         : s->state == LNV_MEDIA_PLAYBACK_PAUSED ? MPNowPlayingPlaybackStatePaused : MPNowPlayingPlaybackStateStopped;
#endif
    if (s->state == LNV_MEDIA_PLAYBACK_STOPPED) {
        center.nowPlayingInfo = nil;
        return;
    }
    /* The system goes on from here by itself, at this rate. */
    [s->info setObject:[NSNumber numberWithDouble:(double)lnv_mc_clock_at_(&s->clock, lnv_time_now_ns()) * 1e-9]
                forKey:MPNowPlayingInfoPropertyElapsedPlaybackTime];
    [s->info setObject:[NSNumber numberWithDouble:s->clock.playing ? s->clock.rate : 0.0] forKey:MPNowPlayingInfoPropertyPlaybackRate];
    [s->info setObject:[NSNumber numberWithBool:s->live ? YES : NO] forKey:MPNowPlayingInfoPropertyIsLiveStream];
    if (s->clock.dur_ns > 0) {
        [s->info setObject:[NSNumber numberWithDouble:(double)s->clock.dur_ns * 1e-9] forKey:MPMediaItemPropertyPlaybackDuration];
    } else {
        [s->info removeObjectForKey:MPMediaItemPropertyPlaybackDuration];
    }
    center.nowPlayingInfo = s->info;               /* copied */
}

static void lnv_mca_let_go_(LnvMca_ *s)
{
    lnv_mca_buttons_(s, 0u);
    s->state = LNV_MEDIA_PLAYBACK_STOPPED;
    lnv_mca_show_(s);
}

LnvResult lnv_apple_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, bool enable_bg_audio)
{
    @autoreleasepool {
        LnvMca_ *s;
        if (![NSThread isMainThread]) {
            return lnv_platform_fail_(p, LNV_ERR_WRONG_THREAD, "lnv_media_controls_create: macOS and iOS want the main thread");
        }
        if (g_mca_ != NULL) return lnv_platform_fail_(p, LNV_ERR_BUSY, "lnv_media_controls_create: there is one per process on macOS and iOS");
        s = (LnvMca_ *)lnv_alloc(p->allocator, sizeof(*s), LNV_ALIGNOF(LnvMca_));
        if (s == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memset(s, 0, sizeof(*s));
        s->platform = p;
        s->mc = mc;
        s->clock.rate = 1.0;
        s->target = [[LnvMcaTarget_ alloc] init];
        s->info = [[NSMutableDictionary alloc] init];
        if (s->target == nil || s->info == nil) {
            [s->target release];
            [s->info release];
            lnv_free(p->allocator, s, sizeof(*s), LNV_ALIGNOF(LnvMca_));
            return LNV_ERR_OUT_OF_MEMORY;
        }
#if TARGET_OS_OSX
        LNV_UNUSED(enable_bg_audio);
#else
        if (enable_bg_audio) lnv_ios_audio_playback_(p);       /* the lock screen shows no other kind */
#endif
        g_mca_ = s;
        lnv_media_controls_set_backend_(mc, s);
        return LNV_OK;
    }
}

void lnv_apple_media_controls_window_lost_(LnvMediaControls *mc)
{
    LnvMca_ *s = (LnvMca_ *)lnv_media_controls_get_backend_(mc);
    @autoreleasepool {
        if (s != NULL) lnv_mca_let_go_(s);
    }
}

void lnv_apple_media_controls_destroy_(LnvMediaControls *mc)
{
    LnvMca_ *s = (LnvMca_ *)lnv_media_controls_get_backend_(mc);
    if (s == NULL) return;
    @autoreleasepool {
        lnv_mca_let_go_(s);
        g_mca_ = NULL;
        [s->target release];
        [s->info release];
        [s->track release];
        lnv_media_controls_set_backend_(mc, NULL);
        lnv_free(s->platform->allocator, s, sizeof(*s), LNV_ALIGNOF(LnvMca_));
    }
}

LnvResult lnv_apple_media_controls_set_state_(LnvMediaControls *mc, LnvMediaPlaybackState state, uint32_t caps)
{
    LnvMca_ *s = (LnvMca_ *)lnv_media_controls_get_backend_(mc);
    if (s == NULL) return LNV_ERR_IO;
    @autoreleasepool {
        lnv_mc_clock_play_(&s->clock, state == LNV_MEDIA_PLAYBACK_PLAYING, lnv_time_now_ns());
        s->state = state;
        lnv_mca_buttons_(s, caps);
        lnv_mca_show_(s);
    }
    return LNV_OK;
}

LnvResult lnv_apple_media_controls_set_shuffle_repeat_(LnvMediaControls *mc, bool shuffle, LnvMediaRepeatMode repeat)
{
    if (lnv_media_controls_get_backend_(mc) == NULL) return LNV_ERR_IO;
    @autoreleasepool {
        MPRemoteCommandCenter *c = [MPRemoteCommandCenter sharedCommandCenter];
        c.changeShuffleModeCommand.currentShuffleType = shuffle ? MPShuffleTypeItems : MPShuffleTypeOff;
        c.changeRepeatModeCommand.currentRepeatType = repeat == LNV_MEDIA_REPEAT_TRACK ? MPRepeatTypeOne
                                                    : repeat == LNV_MEDIA_REPEAT_ALL   ? MPRepeatTypeAll : MPRepeatTypeOff;
    }
    return LNV_OK;
}

static void lnv_mca_text_(LnvMca_ *s, NSString *key, const char *utf8)
{
    NSString *text = utf8 != NULL && utf8[0] != '\0' ? [NSString stringWithUTF8String:utf8] : nil;
    if (text != nil) [s->info setObject:text forKey:key];
    else [s->info removeObjectForKey:key];
}

/* Retained; NULL: not a picture, or no memory. */
static LnvMcaImage_ *lnv_mca_image_(const LnvMcPicture_ *a)
{
    CGDataProviderRef from;
    CGColorSpaceRef space;
    CGImageRef image = NULL;
    LnvMcaImage_ *made = nil;
    NSData *bytes;
    if (a->encoded != NULL) {
        bytes = [NSData dataWithBytes:a->encoded length:a->encoded_len];
        return bytes != nil ? [[LnvMcaImage_ alloc] initWithData:bytes] : nil;
    }
    if (a->rgba == NULL) return nil;
    bytes = [NSData dataWithBytes:a->rgba length:(size_t)a->width * a->height * 4u];
    if (bytes == nil) return nil;
    from = CGDataProviderCreateWithCFData((CFDataRef)bytes);
    space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (from != NULL && space != NULL) {
        image = CGImageCreate(a->width, a->height, 8u, 32u, (size_t)a->width * 4u, space,
                              (CGBitmapInfo)kCGImageAlphaLast | (CGBitmapInfo)kCGBitmapByteOrder32Big, from, NULL, false, kCGRenderingIntentDefault);
    }
    if (image != NULL) {
#if TARGET_OS_OSX
        made = [[NSImage alloc] initWithCGImage:image size:NSMakeSize((CGFloat)a->width, (CGFloat)a->height)];
#else
        made = [[UIImage alloc] initWithCGImage:image];
#endif
    }
    CGImageRelease(image);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(from);
    return made;
}

LnvResult lnv_apple_media_controls_set_metadata_(LnvMediaControls *mc, const char *title, const char *artist, const char *album,
                                                 const char *track_id, int64_t duration_ns, const LnvMcPicture_ *picture)
{
    LnvMca_ *s = (LnvMca_ *)lnv_media_controls_get_backend_(mc);
    if (s == NULL) return LNV_ERR_IO;
    @autoreleasepool {
        NSString *track = track_id != NULL ? [NSString stringWithUTF8String:track_id] : nil;
        LnvMcaImage_ *image = [lnv_mca_image_(picture) autorelease];
        lnv_mca_text_(s, MPMediaItemPropertyTitle, title);
        lnv_mca_text_(s, MPMediaItemPropertyArtist, artist);
        lnv_mca_text_(s, MPMediaItemPropertyAlbumTitle, album);
        if (image != nil && image.size.width >= 1.0 && image.size.height >= 1.0) {
            MPMediaItemArtwork *art = [[MPMediaItemArtwork alloc] initWithBoundsSize:image.size
                                                                      requestHandler:^LnvMcaImage_ *(CGSize size) {
                                                                          (void)size;
                                                                          return image;
                                                                      }];
            [s->info setObject:art forKey:MPMediaItemPropertyArtwork];
            [art release];
        } else {
            [s->info removeObjectForKey:MPMediaItemPropertyArtwork];
        }
        if (track == nil || ![track isEqualToString:s->track]) {       /* another: from its beginning */
            lnv_mc_clock_set_(&s->clock, 0, s->clock.rate, lnv_time_now_ns());
            s->live = false;
        }
        s->clock.dur_ns = duration_ns;
        [s->track release];
        s->track = [track copy];
        lnv_mca_show_(s);
    }
    return LNV_OK;
}

LnvResult lnv_apple_media_controls_set_timeline_(LnvMediaControls *mc, int64_t position_ns, int64_t duration_ns, double rate, int64_t sampled_ns)
{
    LnvMca_ *s = (LnvMca_ *)lnv_media_controls_get_backend_(mc);
    if (s == NULL) return LNV_ERR_IO;
    @autoreleasepool {
        s->clock.dur_ns = duration_ns;
        s->live = duration_ns <= 0;
        lnv_mc_clock_set_(&s->clock, position_ns, rate, sampled_ns);
        lnv_mca_show_(s);
    }
    return LNV_OK;
}

#endif /* __APPLE__ */
