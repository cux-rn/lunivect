/*
 * Lunivect Audio - the shared audio session of iOS, as far as an output needs it: to switch it on, and to hear that the system takes the
 * sound away (RFC-0025 section 8.5.2). The category is the application's: lnv_platform_set_audio_session.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_AUDIO_SESSION_IOS_H
#define LNV_AUDIO_SESSION_IOS_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

typedef enum LnvAudioIosNews_ {
    LNV_AUDIO_IOS_TAKEN_ = 0,
    LNV_AUDIO_IOS_GIVEN_,              /* given back, and the system does not say to go on */
    LNV_AUDIO_IOS_GO_ON_,              /* given back, and it does */
    LNV_AUDIO_IOS_AWAY_,               /* the background, and Info.plist does not allow sound there */
    LNV_AUDIO_IOS_FRONT_,
    LNV_AUDIO_IOS_STOPPED_,
    LNV_AUDIO_IOS_UNPLUGGED_,
    LNV_AUDIO_IOS_REROUTED_,
    LNV_AUDIO_IOS_BROKEN_
} LnvAudioIosNews_;

/* On any thread, never two at a time. */
typedef void (*LnvAudioIosNewsFn_)(void *user, LnvAudioIosNews_ news);

void   *lnv_audio_ios_watch_(LnvAudioIosNewsFn_ fn, void *user);     /* NULL: no memory */
void    lnv_audio_ios_unwatch_(void *watch);                         /* `fn` is not called any more once this returns */
bool    lnv_audio_ios_activate_(bool on);
int64_t lnv_audio_ios_latency_ns_(void);       /* from the last render to the ear, 200 ms and more over Bluetooth; 0: not known */

LNV_EXTERN_C_END

#endif /* LNV_AUDIO_SESSION_IOS_H */
