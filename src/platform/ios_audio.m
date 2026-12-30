/*
 * The sound of an iPhone or iPad, as far as the application has a say in it (T7-IOS-01, RFC-0025 section 8.5.2): what kind it is, and that
 * the system takes it away. That the sound itself stops and goes on is up to Lunivect::Audio, which does not know of this file.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_HAS_IOS)

#include "ios_parts.h"

#import <AVFoundation/AVFoundation.h>

static id g_iosa_watch_;               /* LnvIosAudioWatch_, while there is a platform */
static bool g_iosa_chosen_;
static LnvAudioSessionCategory g_iosa_kind_;

static bool lnv_iosa_apply_(LnvAudioSessionCategory kind, NSError **err)
{
    AVAudioSession *s = [AVAudioSession sharedInstance];
    if (kind == LNV_AUDIO_SESSION_AMBIENT) return [s setCategory:AVAudioSessionCategoryAmbient error:err] ? true : false;
    if (kind == LNV_AUDIO_SESSION_RECORD) {
        /* By itself it plays from the earpiece, and not over Bluetooth. */
        return [s setCategory:AVAudioSessionCategoryPlayAndRecord
                  withOptions:AVAudioSessionCategoryOptionDefaultToSpeaker | AVAudioSessionCategoryOptionAllowBluetoothA2DP
                        error:err] ? true : false;
    }
    return [s setCategory:AVAudioSessionCategoryPlayback error:err] ? true : false;
}

LnvResult lnv_ios_set_audio_session(LnvPlatform *p, LnvAudioSessionCategory kind)
{
    @autoreleasepool {
        NSError *err = nil;
        if (!lnv_iosa_apply_(kind, &err)) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_set_audio_session: %s (%ld)",
                                      err != nil ? err.localizedDescription.UTF8String : "the system refuses it", err != nil ? (long)err.code : 0L);
        }
        g_iosa_kind_ = kind;
        g_iosa_chosen_ = true;
        return LNV_OK;
    }
}

void lnv_ios_audio_playback_(LnvPlatform *p)
{
    if (!g_iosa_chosen_) (void)lnv_ios_set_audio_session(p, LNV_AUDIO_SESSION_PLAYBACK);       /* refused: it is in the log */
}

/* Some of these come on a thread of the system; the platform may be gone when the main one gets to it. */
static void lnv_iosa_tell_(LnvMobileAudio_ what)
{
    const int64_t ns = lnv_time_now_ns();
    dispatch_async(dispatch_get_main_queue(), ^{
        LnvPlatform *p = NULL;
        (void)lnv_ios_window_(&p);
        if (p == NULL || g_iosa_watch_ == nil) return;
        lnv_mobile_audio_(p, what, ns);
        lnv_ios_kick_();
    });
}

@interface LnvIosAudioWatch_ : NSObject
- (void)interrupted:(NSNotification *)n;
- (void)rerouted:(NSNotification *)n;
- (void)reset:(NSNotification *)n;
@end
@implementation LnvIosAudioWatch_
- (void)interrupted:(NSNotification *)n
{
    NSDictionary *info = n.userInfo;
    if ([[info objectForKey:AVAudioSessionInterruptionTypeKey] unsignedIntegerValue] == AVAudioSessionInterruptionTypeBegan) {
        /* On the way back to the front, about the time before: the program was asleep, that is all. */
        if ([[info objectForKey:AVAudioSessionInterruptionWasSuspendedKey] boolValue]) return;
        if (@available(iOS 14.5, *)) {
            NSNumber *why = [info objectForKey:AVAudioSessionInterruptionReasonKey];
            if (why != nil && why.unsignedIntegerValue == 1u) return;
        }
        lnv_iosa_tell_(LNV_MOBILE_AUDIO_TAKEN_);
    } else {
        const NSUInteger opt = [[info objectForKey:AVAudioSessionInterruptionOptionKey] unsignedIntegerValue];
        lnv_iosa_tell_((opt & AVAudioSessionInterruptionOptionShouldResume) != 0u ? LNV_MOBILE_AUDIO_GO_ON_ : LNV_MOBILE_AUDIO_GIVEN_);
    }
}
- (void)rerouted:(NSNotification *)n
{
    switch ([[n.userInfo objectForKey:AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue]) {
    case AVAudioSessionRouteChangeReasonOldDeviceUnavailable: lnv_iosa_tell_(LNV_MOBILE_AUDIO_UNPLUGGED_); break;
    case AVAudioSessionRouteChangeReasonNewDeviceAvailable: lnv_iosa_tell_(LNV_MOBILE_AUDIO_PLUGGED_); break;
    case AVAudioSessionRouteChangeReasonCategoryChange: break;             /* ourselves, or a sound that begins */
    default: lnv_iosa_tell_(LNV_MOBILE_AUDIO_REROUTED_); break;
    }
}
- (void)reset:(NSNotification *)n              /* the audio service has died, and has forgotten what we are */
{
    LNV_UNUSED(n);
    dispatch_async(dispatch_get_main_queue(), ^{
        if (g_iosa_watch_ != nil && g_iosa_chosen_) (void)lnv_iosa_apply_(g_iosa_kind_, NULL);
    });
}
@end

/* Without the session itself: a program that has no sound does not start it for this. */
void lnv_ios_audio_begin_(void)
{
    NSNotificationCenter *c = [NSNotificationCenter defaultCenter];
    g_iosa_watch_ = [[LnvIosAudioWatch_ alloc] init];
    if (g_iosa_watch_ == nil) return;
    [c addObserver:g_iosa_watch_ selector:@selector(interrupted:) name:AVAudioSessionInterruptionNotification object:nil];
    [c addObserver:g_iosa_watch_ selector:@selector(rerouted:) name:AVAudioSessionRouteChangeNotification object:nil];
    [c addObserver:g_iosa_watch_ selector:@selector(reset:) name:AVAudioSessionMediaServicesWereResetNotification object:nil];
}

void lnv_ios_audio_end_(void)
{
    if (g_iosa_watch_ == nil) return;
    [[NSNotificationCenter defaultCenter] removeObserver:g_iosa_watch_];
    [g_iosa_watch_ release];
    g_iosa_watch_ = nil;
    g_iosa_chosen_ = false;
}

#endif /* LNV_PLATFORM_HAS_IOS */
