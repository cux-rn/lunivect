/*
 * Lunivect Audio - what iOS says about the sound: calls and alarms, headphones, the background, the audio service itself (RFC-0025 section
 * 8.5.2). It is only passed on here; what is done about it is in audio_session.c, which needs no iOS.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_IOS)

#include "session_phone.h"

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>

@interface LnvAudioIosWatch_ : NSObject {
@public
    LnvAudioPhoneNewsFn_ _fn;            /* NULL from lnv_audio_phone_unwatch_ on */
    void *_user;
}
@end

@implementation LnvAudioIosWatch_

/* Some of it comes on threads of the system. Whoever unwatches waits here until the last of it is through. */
- (void)tell:(LnvAudioPhoneNews_)news
{
    @synchronized(self) {
        if (_fn != NULL) _fn(_user, news);
    }
}

- (void)interrupted:(NSNotification *)n
{
    NSDictionary *info = n.userInfo;
    const NSUInteger type = [[info objectForKey:AVAudioSessionInterruptionTypeKey] unsignedIntegerValue];
    if (type == AVAudioSessionInterruptionTypeBegan) {
        /* Told on the way back to the front, about the time before: the program was asleep, and its sound with it. Nobody has called. */
        NSNumber *why = [info objectForKey:AVAudioSessionInterruptionReasonKey];
        const bool slept = why != nil && why.unsignedIntegerValue == 1u;   /* ...ReasonAppWasSuspended; from iOS 16 on nobody tells it */
        [self tell:slept ? LNV_AUDIO_PHONE_STOPPED_ : LNV_AUDIO_PHONE_TAKEN_];
    } else if (type == AVAudioSessionInterruptionTypeEnded) {
        const NSUInteger opt = [[info objectForKey:AVAudioSessionInterruptionOptionKey] unsignedIntegerValue];
        [self tell:(opt & AVAudioSessionInterruptionOptionShouldResume) != 0u ? LNV_AUDIO_PHONE_GO_ON_ : LNV_AUDIO_PHONE_GIVEN_];
    }
}

- (void)rerouted:(NSNotification *)n
{
    const NSUInteger why = [[n.userInfo objectForKey:AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
    [self tell:why == AVAudioSessionRouteChangeReasonOldDeviceUnavailable ? LNV_AUDIO_PHONE_UNPLUGGED_ : LNV_AUDIO_PHONE_REROUTED_];
}

- (void)reset:(NSNotification *)n { (void)n; [self tell:LNV_AUDIO_PHONE_BROKEN_]; }
- (void)left:(NSNotification *)n { (void)n; [self tell:LNV_AUDIO_PHONE_AWAY_]; }
- (void)came:(NSNotification *)n { (void)n; [self tell:LNV_AUDIO_PHONE_FRONT_]; }

@end

/* The application says in Info.plist whether its sound goes on in the background. */
static bool lnv_audio_ios_background_(void)
{
    id modes = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"UIBackgroundModes"];
    return [modes isKindOfClass:[NSArray class]] && [(NSArray *)modes containsObject:@"audio"];
}

LnvResult lnv_audio_phone_watch_(LnvAudioPhoneNewsFn_ fn, void *user, void **out_watch)
{
    @autoreleasepool {
        NSNotificationCenter *c = [NSNotificationCenter defaultCenter];
        AVAudioSession *session = [AVAudioSession sharedInstance];
        LnvAudioIosWatch_ *w = [[LnvAudioIosWatch_ alloc] init];
        *out_watch = w;
        if (w == nil) return LNV_ERR_OUT_OF_MEMORY;
        w->_fn = fn;
        w->_user = user;
        [c addObserver:w selector:@selector(interrupted:) name:AVAudioSessionInterruptionNotification object:session];
        [c addObserver:w selector:@selector(rerouted:) name:AVAudioSessionRouteChangeNotification object:session];
        [c addObserver:w selector:@selector(reset:) name:AVAudioSessionMediaServicesWereResetNotification object:session];
        if (!lnv_audio_ios_background_()) {
            /* By their names, which are what UIKit's constants hold: sound does not need UIKit otherwise. */
            [c addObserver:w selector:@selector(left:) name:@"UIApplicationDidEnterBackgroundNotification" object:nil];
            [c addObserver:w selector:@selector(came:) name:@"UIApplicationWillEnterForegroundNotification" object:nil];
        }
        return LNV_OK;
    }
}

void lnv_audio_phone_unwatch_(void *watch)
{
    LnvAudioIosWatch_ *w = (LnvAudioIosWatch_ *)watch;
    if (w == nil) return;
    @autoreleasepool {
        [[NSNotificationCenter defaultCenter] removeObserver:w];
        @synchronized(w) {
            w->_fn = NULL;
        }
        [w release];
    }
}

bool lnv_audio_phone_activate_(void *watch, bool on)
{
    (void)watch;                                   /* the session is the program's */
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;
        if (on) return [session setActive:YES error:&err] ? true : false;
        /* The player that was silenced for this may go on. */
        return [session setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&err] ? true : false;
    }
}

int64_t lnv_audio_phone_latency_ns_(void)
{
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        const double s = session.outputLatency + session.IOBufferDuration;
        return s > 0.0 && s < 10.0 ? (int64_t)(s * 1e9) : 0;
    }
}

#endif /* LNV_PLATFORM_IOS */
