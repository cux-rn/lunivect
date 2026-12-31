/*
 * Lunivect Platform - what plays, on the lock screen, in the notifications and on the headphones of Android (RFC-0031 section 3). The
 * MediaSession is in LnvMediaSession.java, on the main thread of Java; here is only the way there and back. Checks, limits and how often the
 * position is sent are in media_controls.c, for all systems.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_HAS_ANDROID)

#include "lunivect/media_controls.h"
#include "platform_internal.h"
#include "android_parts.h"
#include "../core/android_java.h"

#include <string.h>

typedef struct LnvMcd_ {
    LnvPlatform *platform;
    LnvMediaControls *mc;
    jclass session;                    /* LnvMediaSession */
    LnvMcClock_ clock;
    char track[257];                   /* no id is longer: media_controls.c */
} LnvMcd_;

/* A call of LnvMediaSession: false if there is no Java. The frame of local references goes with lnv_android_leave_. */
static JNIEnv *lnv_mcd_enter_(const LnvMcd_ *s, const char *name, const char *signature, jmethodID *out, bool *out_joined)
{
    JNIEnv *env = lnv_android_enter_(out_joined);
    if (env == NULL) return NULL;
    *out = LNV_JNI_(env)->GetStaticMethodID(env, s->session, name, signature);
    if (*out != NULL) return env;
    lnv_android_leave_(env, *out_joined);
    return NULL;
}

/* A press on one of the buttons: what LnvMediaSession.say has said. */
static void lnv_mcd_told_(LnvPlatform *p, int32_t cmd, const void *data, size_t size, int64_t ns)
{
    LnvMediaControls *mc = p->media_controls;
    LnvMediaControlEventData e = lnv_media_control_event_data_default();
    int64_t value = 0;
    LnvEvent ev;
    if (size == sizeof(value)) memcpy(&value, data, sizeof(value));
    if (mc == NULL || cmd <= 0 || !lnv_media_controls_accept_cmd_(mc, (uint32_t)cmd)) return;
    e.cmd = (LnvMediaControlCmd)cmd;
    e.controls = mc;
    if (cmd == (int32_t)LNV_MEDIA_CMD_SEEK_TO) {
        if (value < 0 || value > INT64_MAX / LNV_NS_PER_MS) return;
        e.position_ns = value * LNV_NS_PER_MS;
    }
    if (cmd == (int32_t)LNV_MEDIA_CMD_SET_RATE) {
        if (value <= 0 || value > 16000) return;
        e.playback_rate = (double)value / 1000.0;
    }
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_MEDIA_CONTROL;
    ev.timestamp_ns = ns;
    ev.u.media_control = e;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

LnvResult lnv_android_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, const char *display_name, uint32_t flags, bool enable_bg_audio)
{
    LnvAndJava_ j;
    jmethodID begin;
    LnvMcd_ *s;
    if (!lnv_and_java_(p, &j)) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_media_controls_create: org.lunivect.platform.LnvSystem is not in the program");
    }
    s = (LnvMcd_ *)lnv_alloc(p->allocator, sizeof(*s), LNV_ALIGNOF(LnvMcd_));
    if (s != NULL) {
        memset(s, 0, sizeof(*s));
        s->platform = p;
        s->mc = mc;
        s->clock.rate = 1.0;
        s->session = lnv_android_class_(j.env, "org.lunivect.platform.LnvMediaSession", NULL, 0);
        begin = s->session != NULL ? LNV_JNI_(j.env)->GetStaticMethodID(j.env, s->session, "begin", "(Landroid/app/Activity;Ljava/lang/String;ZZ)V") : NULL;
        if (begin != NULL) {
            LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, s->session, begin, j.activity, lnv_and_java_text_(&j, display_name),
                                                  enable_bg_audio ? JNI_TRUE : JNI_FALSE,
                                                  (flags & LNV_MEDIA_CONTROLS_AUTO_AUDIO_FOCUS) != 0u ? JNI_TRUE : JNI_FALSE);
        }
        if (lnv_android_threw_(j.env) || begin == NULL) {
            if (s->session != NULL) LNV_JNI_(j.env)->DeleteGlobalRef(j.env, s->session);
            lnv_free(p->allocator, s, sizeof(*s), LNV_ALIGNOF(LnvMcd_));
            lnv_and_java_end_(&j);
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_media_controls_create: org.lunivect.platform.LnvMediaSession is not in the program");
        }
        lnv_media_controls_set_backend_(mc, s);
        p->mc_told = lnv_mcd_told_;
    }
    lnv_and_java_end_(&j);
    return s != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
}

/* Nothing of it belongs to the window: the program is one activity. */
void lnv_android_media_controls_window_lost_(LnvMediaControls *mc) { (void)lnv_android_media_controls_set_state_(mc, LNV_MEDIA_PLAYBACK_STOPPED, 0u); }

void lnv_android_media_controls_destroy_(LnvMediaControls *mc)
{
    LnvMcd_ *s = (LnvMcd_ *)lnv_media_controls_get_backend_(mc);
    jmethodID finish;
    bool joined;
    JNIEnv *env;
    if (s == NULL) return;
    env = lnv_mcd_enter_(s, "finish", "()V", &finish, &joined);
    if (env != NULL) {
        LNV_JNI_(env)->CallStaticVoidMethod(env, s->session, finish);
        (void)lnv_android_threw_(env);
        LNV_JNI_(env)->DeleteGlobalRef(env, s->session);
        lnv_android_leave_(env, joined);
    }
    s->platform->mc_told = NULL;
    lnv_media_controls_set_backend_(mc, NULL);
    lnv_free(s->platform->allocator, s, sizeof(*s), LNV_ALIGNOF(LnvMcd_));
}

LnvResult lnv_android_media_controls_set_state_(LnvMediaControls *mc, LnvMediaPlaybackState state, uint32_t caps)
{
    LnvMcd_ *s = (LnvMcd_ *)lnv_media_controls_get_backend_(mc);
    jmethodID fn;
    bool joined;
    JNIEnv *env = s != NULL ? lnv_mcd_enter_(s, "state", "(II)V", &fn, &joined) : NULL;
    if (env == NULL) return LNV_ERR_IO;
    lnv_mc_clock_play_(&s->clock, state == LNV_MEDIA_PLAYBACK_PLAYING, lnv_time_now_ns());
    LNV_JNI_(env)->CallStaticVoidMethod(env, s->session, fn, (jint)state, (jint)caps);
    lnv_android_leave_(env, joined);
    return LNV_OK;
}

LnvResult lnv_android_media_controls_set_shuffle_repeat_(LnvMediaControls *mc, bool shuffle, LnvMediaRepeatMode repeat)
{
    LNV_UNUSED(shuffle);
    LNV_UNUSED(repeat);
    return lnv_media_controls_get_backend_(mc) != NULL ? LNV_OK : LNV_ERR_IO;        /* a MediaSession has nothing for them */
}

/* A copy as a byte[]; NULL for nothing, or if there is no memory. */
static jbyteArray lnv_mcd_bytes_(JNIEnv *env, const uint8_t *data, size_t size)
{
    jbyteArray a = data != NULL && size != 0u && size <= (size_t)INT32_MAX ? LNV_JNI_(env)->NewByteArray(env, (jsize)size) : NULL;
    if (a != NULL) LNV_JNI_(env)->SetByteArrayRegion(env, a, 0, (jsize)size, (const jbyte *)data);
    (void)lnv_android_threw_(env);
    return a;
}

LnvResult lnv_android_media_controls_set_metadata_(LnvMediaControls *mc, const char *title, const char *artist, const char *album,
                                                   const char *track_id, int64_t duration_ns, const LnvMcPicture_ *a)
{
    LnvMcd_ *s = (LnvMcd_ *)lnv_media_controls_get_backend_(mc);
    const size_t len = track_id != NULL ? strlen(track_id) : 0u;
    LnvAndJava_ j;
    jmethodID fn;
    if (s == NULL || len >= sizeof(s->track)) return LNV_ERR_IO;
    if (!lnv_and_java_(s->platform, &j)) return LNV_ERR_IO;
    fn = LNV_JNI_(j.env)->GetStaticMethodID(j.env, s->session, "metadata",
                                            "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;J[B[BII)V");
    if (fn != NULL) {
        LNV_JNI_(j.env)->CallStaticVoidMethod(j.env, s->session, fn, lnv_and_java_text_(&j, title), lnv_and_java_text_(&j, artist),
                                              lnv_and_java_text_(&j, album), lnv_and_java_text_(&j, track_id), (jlong)(duration_ns / LNV_NS_PER_MS),
                                              lnv_mcd_bytes_(j.env, a->encoded, a->encoded_len),
                                              lnv_mcd_bytes_(j.env, a->rgba, (size_t)a->width * a->height * 4u), (jint)a->width, (jint)a->height);
    }
    lnv_and_java_end_(&j);
    if (fn == NULL) return LNV_ERR_IO;
    if (len == 0u || strcmp(track_id, s->track) != 0) lnv_mc_clock_set_(&s->clock, 0, s->clock.rate, lnv_time_now_ns());   /* another */
    memset(s->track, 0, sizeof(s->track));
    if (len != 0u) memcpy(s->track, track_id, len);
    s->clock.dur_ns = duration_ns;
    return LNV_OK;
}

LnvResult lnv_android_media_controls_set_timeline_(LnvMediaControls *mc, int64_t position_ns, int64_t duration_ns, double rate, int64_t sampled_ns)
{
    LnvMcd_ *s = (LnvMcd_ *)lnv_media_controls_get_backend_(mc);
    jmethodID fn;
    bool joined;
    JNIEnv *env = s != NULL ? lnv_mcd_enter_(s, "timeline", "(JJF)V", &fn, &joined) : NULL;
    if (env == NULL) return LNV_ERR_IO;
    s->clock.dur_ns = duration_ns;
    lnv_mc_clock_set_(&s->clock, position_ns, rate, sampled_ns);
    /* Its clock goes on while the device sleeps, and ours does not: where it is now is the same for both. */
    LNV_JNI_(env)->CallStaticVoidMethod(env, s->session, fn, (jlong)(lnv_mc_clock_at_(&s->clock, lnv_time_now_ns()) / LNV_NS_PER_MS),
                                        (jlong)(duration_ns / LNV_NS_PER_MS), (jfloat)rate);
    lnv_android_leave_(env, joined);
    return LNV_OK;
}

#endif /* LNV_PLATFORM_HAS_ANDROID */
