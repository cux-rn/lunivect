/*
 * Lunivect Audio - what Android says about the sound (RFC-0025 section 8.5.2). It is found out in LnvAudioFocus.java and only passed on
 * here; what is done about it is in audio_session.c, which needs no Android. Java comes from Core: a program with sound and without a
 * window calls lnv_android_set_java itself, or plays without asking anybody.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(__ANDROID__)

#include "session_phone.h"
#include "../core/android_java.h"

#include <stdlib.h>

typedef struct LnvAndroidWatch_ {
    LnvAudioPhoneNewsFn_ fn;
    void *user;
    jclass focus;                      /* LnvAudioFocus */
    jmethodID watch, unwatch, activate;
} LnvAndroidWatch_;

static void JNICALL lnv_asa_heard_(JNIEnv *env, jclass cls, jlong watch, jint what)
{
    const LnvAndroidWatch_ *w = (const LnvAndroidWatch_ *)(intptr_t)watch;
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    w->fn(w->user, (LnvAudioPhoneNews_)what);
}

LnvResult lnv_audio_phone_watch_(LnvAudioPhoneNewsFn_ fn, void *user, void **out_watch)
{
    static const JNINativeMethod heard[1] = {{"nativeHeard", "(JI)V", (void *)(uintptr_t)lnv_asa_heard_}};
    LnvResult r = LNV_ERR_UNSUPPORTED;
    bool joined = false;
    JNIEnv *env = lnv_android_enter_(&joined);
    LnvAndroidWatch_ *w;
    *out_watch = NULL;
    if (env == NULL) return LNV_ERR_UNSUPPORTED;
    w = (LnvAndroidWatch_ *)calloc(1u, sizeof(*w));
    if (w == NULL) {
        lnv_android_leave_(env, joined);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    w->fn = fn;
    w->user = user;
    w->focus = lnv_android_class_(env, "org.lunivect.audio.LnvAudioFocus", heard, 1);
    if (w->focus != NULL) {
        w->watch = LNV_JNI_(env)->GetStaticMethodID(env, w->focus, "watch", "(Landroid/content/Context;J)Z");
        w->unwatch = LNV_JNI_(env)->GetStaticMethodID(env, w->focus, "unwatch", "(J)V");
        w->activate = LNV_JNI_(env)->GetStaticMethodID(env, w->focus, "activate", "(Z)Z");
        if (!lnv_android_threw_(env) && w->watch != NULL && w->unwatch != NULL && w->activate != NULL) {
            const jboolean yes = LNV_JNI_(env)->CallStaticBooleanMethod(env, w->focus, w->watch, lnv_android_context_(), (jlong)(intptr_t)w);
            if (!lnv_android_threw_(env) && yes) r = LNV_OK;
        }
    }
    if (r == LNV_OK) {
        *out_watch = w;
    } else {
        if (w->focus != NULL) LNV_JNI_(env)->DeleteGlobalRef(env, w->focus);
        free(w);
    }
    lnv_android_leave_(env, joined);
    return r;
}

void lnv_audio_phone_unwatch_(void *watch)
{
    LnvAndroidWatch_ *w = (LnvAndroidWatch_ *)watch;
    bool joined = false;
    JNIEnv *env;
    if (w == NULL) return;
    env = lnv_android_enter_(&joined);
    if (env == NULL) return;                       /* it stays where it is: Java may still call it */
    LNV_JNI_(env)->CallStaticVoidMethod(env, w->focus, w->unwatch, (jlong)(intptr_t)w);
    (void)lnv_android_threw_(env);
    LNV_JNI_(env)->DeleteGlobalRef(env, w->focus);
    lnv_android_leave_(env, joined);
    free(w);
}

bool lnv_audio_phone_activate_(void *watch, bool on)
{
    const LnvAndroidWatch_ *w = (const LnvAndroidWatch_ *)watch;
    bool joined = false;
    JNIEnv *env = w != NULL ? lnv_android_enter_(&joined) : NULL;
    jboolean yes;
    if (env == NULL) return true;
    yes = LNV_JNI_(env)->CallStaticBooleanMethod(env, w->focus, w->activate, (jboolean)(on ? JNI_TRUE : JNI_FALSE));
    if (lnv_android_threw_(env)) yes = JNI_FALSE;
    lnv_android_leave_(env, joined);
    return yes != JNI_FALSE;
}

int64_t lnv_audio_phone_latency_ns_(void) { return 0; }

#endif /* __ANDROID__ */
