/*
 * Lunivect Audio - what iOS says about the sound: calls and alarms, headphones, the background, the audio service itself (RFC-0025 section
 * 8.5.2). It is only passed on here; what is done about it is in audio_session.c, which needs no iOS.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_IOS)

#include "session_ios.h"

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>

@interface LnvAudioIosWatch_ : NSObject {
@public
    LnvAudioIosNewsFn_ _fn;            /* NULL from lnv_audio_ios_unwatch_ on */
    void *_user;
}
@end

@implementation LnvAudioIosWatch_

/* Some of it comes on threads of the system. Whoever unwatches waits here until the last of it is through. */
- (void)tell:(LnvAudioIosNews_)news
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
        bool slept = [[info objectForKey:AVAudioSessionInterruptionWasSuspendedKey] boolValue];
        if (@available(iOS 14.5, *)) {
            NSNumber *why = [info objectForKey:AVAudioSessionInterruptionReasonKey];
            if (why != nil && why.unsignedIntegerValue == 1u) slept = true;    /* ...ReasonAppWasSuspended, deprecated since */
        }
        [self tell:slept ? LNV_AUDIO_IOS_STOPPED_ : LNV_AUDIO_IOS_TAKEN_];
    } else if (type == AVAudioSessionInterruptionTypeEnded) {
        const NSUInteger opt = [[info objectForKey:AVAudioSessionInterruptionOptionKey] unsignedIntegerValue];
        [self tell:(opt & AVAudioSessionInterruptionOptionShouldResume) != 0u ? LNV_AUDIO_IOS_GO_ON_ : LNV_AUDIO_IOS_GIVEN_];
    }
}

- (void)rerouted:(NSNotification *)n
{
    const NSUInteger why = [[n.userInfo objectForKey:AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
    [self tell:why == AVAudioSessionRouteChangeReasonOldDeviceUnavailable ? LNV_AUDIO_IOS_UNPLUGGED_ : LNV_AUDIO_IOS_REROUTED_];
}

- (void)reset:(NSNotification *)n { (void)n; [self tell:LNV_AUDIO_IOS_BROKEN_]; }
- (void)left:(NSNotification *)n { (void)n; [self tell:LNV_AUDIO_IOS_AWAY_]; }
- (void)came:(NSNotification *)n { (void)n; [self tell:LNV_AUDIO_IOS_FRONT_]; }

@end

/* The application says in Info.plist whether its sound goes on in the background. */
static bool lnv_audio_ios_background_(void)
{
    id modes = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"UIBackgroundModes"];
    return [modes isKindOfClass:[NSArray class]] && [(NSArray *)modes containsObject:@"audio"];
}

void *lnv_audio_ios_watch_(LnvAudioIosNewsFn_ fn, void *user)
{
    @autoreleasepool {
        NSNotificationCenter *c = [NSNotificationCenter defaultCenter];
        AVAudioSession *session = [AVAudioSession sharedInstance];
        LnvAudioIosWatch_ *w = [[LnvAudioIosWatch_ alloc] init];
        if (w == nil) return NULL;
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
        return w;
    }
}

void lnv_audio_ios_unwatch_(void *watch)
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

bool lnv_audio_ios_activate_(bool on)
{
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        NSError *err = nil;
        if (on) return [session setActive:YES error:&err] ? true : false;
        /* The player that was silenced for this may go on. */
        return [session setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&err] ? true : false;
    }
}

int64_t lnv_audio_ios_latency_ns_(void)
{
    @autoreleasepool {
        AVAudioSession *session = [AVAudioSession sharedInstance];
        const double s = session.outputLatency + session.IOBufferDuration;
        return s > 0.0 && s < 10.0 ? (int64_t)(s * 1e9) : 0;
    }
}

#endif /* LNV_PLATFORM_IOS */
