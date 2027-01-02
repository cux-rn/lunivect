/*
 * What the backends of Android and iOS have in common about the system around the window (T7-IOS-01, RFC-0025 §8.5, §9): what the user has
 * set, which way up, addresses, and the bar with the clock. Plain C, so the tests run it on a desktop.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_MOBILE_SYSTEM_H
#define LUNIVECT_PLATFORM_MOBILE_SYSTEM_H

#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

/* What the user has set, as the application knows it. Zeroed: nothing yet, so the first time makes no event. */
typedef struct LnvMobileSettings_ {
    LnvStrBuf locales;                 /* NUL-separated */
    LnvSystemPrefs prefs;
    bool has_locales, has_prefs;
} LnvMobileSettings_;

void lnv_mobile_settings_init_(LnvMobileSettings_ *s, const LnvAllocator *allocator);
void lnv_mobile_settings_free_(LnvMobileSettings_ *s);
/* The languages are these now: LNV_EVENT_LOCALE_CHANGED if they were others. Empties `now`, whose text it keeps. */
void lnv_mobile_locales_(LnvPlatform *p, LnvMobileSettings_ *s, LnvStrBuf *now, int64_t ns);
/* LNV_EVENT_SYSTEM_PREFS_CHANGED if one is another. */
void lnv_mobile_prefs_(LnvPlatform *p, LnvMobileSettings_ *s, const LnvSystemPrefs *now, int64_t ns);

/* Ways to hold a device: bits. */
#define LNV_MOBILE_UP_ 1u
#define LNV_MOBILE_DOWN_ 2u            /* upside down */
#define LNV_MOBILE_LEFT_ 4u            /* the top of the device is on the left */
#define LNV_MOBILE_RIGHT_ 8u
/* Those the window may turn to, of those the program allows at all, when it is held like `now` (one bit). 0: none, so it cannot be done.
 * LANDSCAPE is one of the two, and the one it is in if it can stay. */
uint32_t lnv_mobile_turns_(LnvScreenOrientation wanted, uint32_t allowed, uint32_t now);

/* An address with nothing in it but what RFC 3986 allows: letters of other alphabets, spaces and the like as %XX. What is escaped
 * already stays. False: it does not fit. */
bool lnv_mobile_url_(const char *url, char *out, size_t cap);

/* LnvSystemPrefs.font_scale of what the system says. */
float lnv_mobile_font_scale_(float says);

/* The next ending of "png; .jpg;*.gif" without its dot, "*" for any; false: no more. `*rest` begins as the pattern. */
bool lnv_mobile_ending_(const char **rest, LnvStr *out);
/* What a file to save is called at first: the last part of `location` (may be NULL), with the first ending of the filters if it has none. */
LnvResult lnv_mobile_save_name_(const char *location, const LnvFileDialogFilter *filters, uint32_t count, LnvStrBuf *out);

/* The endings of all filters, one in a line; nothing: any file will do. */
LnvResult lnv_mobile_endings_(const LnvFileDialogFilter *filters, uint32_t count, LnvStrBuf *out);
/* An address of the system's, and not a path: "content:", "file:". */
bool lnv_mobile_is_uri_(const char *uri);

/* What Android says there is on the clipboard, one type in a line, as the types that can be read here. */
LnvResult lnv_mobile_clip_types_(LnvClipListBuilder_ *b, LnvStr lines);

/* What the system says about the sound, as an event. */
typedef enum LnvMobileAudio_ {
    LNV_MOBILE_AUDIO_TAKEN_ = 0,
    LNV_MOBILE_AUDIO_GIVEN_,           /* back, and nobody says to go on */
    LNV_MOBILE_AUDIO_GO_ON_,           /* back, and it does say so */
    LNV_MOBILE_AUDIO_UNPLUGGED_,
    LNV_MOBILE_AUDIO_PLUGGED_,
    LNV_MOBILE_AUDIO_REROUTED_
} LnvMobileAudio_;
void lnv_mobile_audio_(LnvPlatform *p, LnvMobileAudio_ what, int64_t ns);

/* A new text for a file of the user's, so that whatever goes wrong the old one is still there (RFC-0025 §7). Each step gets `user`. */
typedef struct LnvMobileSave_ {
    LnvResult (*replace)(void *user);  /* a whole new file takes the place of the old one, which nothing touches before */
    LnvResult (*keep)(void *user);     /* only if that cannot be done here, for whatever reason but a full disk: the old text aside */
    LnvResult (*write)(void *user);    /* the new one over it */
    LnvResult (*restore)(void *user);  /* the old one back, as that has failed */
} LnvMobileSave_;
LnvResult lnv_mobile_save_(const LnvMobileSave_ *steps, void *user);

/* Is white better to read on this than black? */
bool lnv_mobile_dark_(LnvColor8 color);

/* Android JNI bridge for LnvPlatformWindow background (KI-301, RFC-0003 Rev 2).
 * Mirrors GetStaticMethodID + CallStaticVoidMethod on LnvSystem.background(Activity, int, boolean)
 * so desktop tests can exercise it through a fake JNI table without a device. */
typedef struct LnvMobileBgJni_ {
    void *env;
    void *system_class;
    void *activity;
    void *(*get_static_method)(void *env, void *cls, const char *name, const char *sig);
    void (*call_static_void_i_b)(void *env, void *cls, void *mid, void *activity, int32_t argb, bool dark);
    bool (*threw)(void *env);
} LnvMobileBgJni_;
LnvResult lnv_mobile_android_set_bg_(LnvPlatform *p, const LnvMobileBgJni_ *jni, LnvColor8 color);

/* Android JNI bridge for LnvFirstFrame.done(Activity) (KI-2410).
 * Pure-C indirection so desktop unit tests can exercise it through a fake JNI table. */
typedef struct LnvMobileFirstFrameJni_ {
    void *env;
    void *first_frame_class;
    void *activity;
    void *(*get_static_method)(void *env, void *cls, const char *name, const char *sig);
    void (*call_static_void_obj)(void *env, void *cls, void *mid, void *activity);
    bool (*threw)(void *env);
} LnvMobileFirstFrameJni_;
bool lnv_mobile_android_first_frame_done_(const LnvMobileFirstFrameJni_ *jni);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_MOBILE_SYSTEM_H */
