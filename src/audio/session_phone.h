/*
 * Lunivect Audio - the sound of a phone, as far as an output needs the system for it: to ask for it, and to hear that it is taken away
 * (RFC-0025 section 8.5.2). session_ios.m has it from AVAudioSession, session_android.c from the audio focus. What kind of sound it is the
 * application says: lnv_platform_set_audio_session.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_AUDIO_SESSION_PHONE_H
#define LNV_AUDIO_SESSION_PHONE_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

/* LnvAudioFocus.java has the same numbers. */
typedef enum LnvAudioPhoneNews_ {
    LNV_AUDIO_PHONE_TAKEN_ = 0,
    LNV_AUDIO_PHONE_GIVEN_,            /* given back, and the system does not say to go on */
    LNV_AUDIO_PHONE_GO_ON_,            /* given back, and it does */
    LNV_AUDIO_PHONE_AWAY_,             /* the background, where the program has not said that its sound goes on */
    LNV_AUDIO_PHONE_FRONT_,
    LNV_AUDIO_PHONE_STOPPED_,
    LNV_AUDIO_PHONE_UNPLUGGED_,
    LNV_AUDIO_PHONE_REROUTED_,
    LNV_AUDIO_PHONE_BROKEN_,
    LNV_AUDIO_PHONE_LOST_,             /* taken for good: another player has begun, and it is not given back */
    LNV_AUDIO_PHONE_PLUGGED_           /* something new to hear it with; the system takes it if it likes */
} LnvAudioPhoneNews_;

/* On any thread, never two at a time. Not to call any of the functions below. */
typedef void (*LnvAudioPhoneNewsFn_)(void *user, LnvAudioPhoneNews_ news);

/* LNV_ERR_UNSUPPORTED: nobody here to ask (Android without lnv_android_set_java, or without the class). The sound plays, that is all. */
LnvResult lnv_audio_phone_watch_(LnvAudioPhoneNewsFn_ fn, void *user, void **out_watch);
void      lnv_audio_phone_unwatch_(void *watch);     /* `fn` is not called any more once this returns; NULL: nothing */
bool      lnv_audio_phone_activate_(void *watch, bool on);
int64_t   lnv_audio_phone_latency_ns_(void);   /* from the last render to the ear, 200 ms and more over Bluetooth; 0: not known */

LNV_EXTERN_C_END

#endif /* LNV_AUDIO_SESSION_PHONE_H */
