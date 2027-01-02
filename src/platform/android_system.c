/*
 * Lunivect Platform - what the window and the system do for a program on Android: the screen stays on, the whole screen, addresses, the
 * clipboard (T7-AND-01, RFC-0025 §9). The other half is org.lunivect.platform.LnvSystem.
 * SPDX-License-Identifier: MIT
 */
#include "android_parts.h"

#if defined(__ANDROID__)

#include "../core/android_java.h"

#include <pthread.h>
#include <stdarg.h>
#include <string.h>

/* ---- Java --------------------------------------------------------------------------------------- */

static pthread_mutex_t g_lnv_ands_mu_ = PTHREAD_MUTEX_INITIALIZER;
static jclass g_lnv_ands_class_;                 /* as long as the process lives */
static bool g_lnv_ands_absent_;                  /* it is not in the program: nobody looks again */
static jclass g_lnv_andff_class_;                /* org.lunivect.app.LnvFirstFrame */
static bool g_lnv_andff_absent_;

static void JNICALL lnv_ands_tell_(JNIEnv *env, jclass cls, jlong bridge, jint what, jint value, jbyteArray text)
{
    const jsize size = text != NULL ? LNV_JNI_(env)->GetArrayLength(env, text) : 0;
    jbyte *bytes = size > 0 ? LNV_JNI_(env)->GetByteArrayElements(env, text, NULL) : NULL;
    LNV_UNUSED(cls);
    if (size > 0 && bytes == NULL) {
        (void)lnv_android_threw_(env);
        return;
    }
    lnv_and_post_((uint64_t)bridge, (int32_t)what, (int32_t)value, bytes, (size_t)size);
    if (bytes != NULL) LNV_JNI_(env)->ReleaseByteArrayElements(env, text, bytes, JNI_ABORT);
}

bool lnv_and_java_(LnvPlatform *p, LnvAndJava_ *j)
{
    static const JNINativeMethod tell[1] = {{"nativeTell", "(JII[B)V", (void *)(uintptr_t)lnv_ands_tell_}};
    memset(j, 0, sizeof(*j));
    j->activity = lnv_and_activity_(p, NULL);
    if (j->activity == NULL) return false;
    j->env = lnv_android_enter_(&j->joined);
    if (j->env == NULL) return false;
    pthread_mutex_lock(&g_lnv_ands_mu_);
    if (g_lnv_ands_class_ == NULL && !g_lnv_ands_absent_) {
        g_lnv_ands_class_ = lnv_android_class_(j->env, "org.lunivect.platform.LnvSystem", tell, 1);
        g_lnv_ands_absent_ = g_lnv_ands_class_ == NULL;
    }
    j->system = g_lnv_ands_class_;
    pthread_mutex_unlock(&g_lnv_ands_mu_);
    if (j->system != NULL) return true;
    lnv_and_java_end_(j);
    return false;
}

void lnv_and_java_end_(LnvAndJava_ *j)
{
    lnv_android_leave_(j->env, j->joined);
}

jmethodID lnv_and_java_fn_(const LnvAndJava_ *j, const char *name, const char *signature)
{
    jmethodID fn = LNV_JNI_(j->env)->GetStaticMethodID(j->env, j->system, name, signature);
    return lnv_android_threw_(j->env) ? NULL : fn;
}

jstring lnv_and_java_text_(const LnvAndJava_ *j, const char *utf8)
{
    const LnvAllocator *a = lnv_default_allocator();
    const size_t len = utf8 != NULL ? strlen(utf8) : 0u, cap = len * 2u + 1u;      /* four bytes become six, a zero two */
    char *plain;
    jstring s;
    if (utf8 == NULL || len > LNV_CLIPBOARD_MAX_BYTES) return NULL;
    plain = (char *)lnv_alloc(a, cap, 1u);
    if (plain == NULL) return NULL;
    (void)lnv_and_utf8_to_mutf8_(utf8, len, plain, cap);
    s = LNV_JNI_(j->env)->NewStringUTF(j->env, plain);
    lnv_free(a, plain, cap, 1u);
    return lnv_android_threw_(j->env) ? NULL : s;
}

LnvResult lnv_and_java_take_(const LnvAndJava_ *j, jstring s, LnvStrBuf *out)
{
    const char *from = s != NULL ? LNV_JNI_(j->env)->GetStringUTFChars(j->env, s, NULL) : NULL;
    const size_t len = from != NULL ? strlen(from) : 0u;
    LnvResult r = LNV_OK;
    if (from == NULL) {
        (void)lnv_android_threw_(j->env);
        return s != NULL ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_NOT_FOUND;
    }
    if (len != 0u) {
        const LnvAllocator *a = lnv_default_allocator();
        char *plain = (char *)lnv_alloc(a, len + 1u, 1u);                        /* never longer than it was */
        if (plain == NULL) r = LNV_ERR_OUT_OF_MEMORY;
        else r = lnv_strbuf_append(out, lnv_str_make(plain, lnv_and_mutf8_to_utf8_(from, len, plain, len + 1u)));
        lnv_free(a, plain, len + 1u, 1u);
    }
    LNV_JNI_(j->env)->ReleaseStringUTFChars(j->env, s, from);
    return r;
}

LnvResult lnv_and_java_result_(jint code)
{
    static const LnvResult r[8] = {LNV_OK,       LNV_ERR_NOT_FOUND,   LNV_ERR_ACCESS_DENIED,  LNV_ERR_IO,
                                   LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY};
    return code >= 0 ? LNV_OK : code > -8 ? r[-code] : LNV_ERR_IO;
}

static LnvResult lnv_ands_no_java_(LnvPlatform *p, const char *fn)
{
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: org.lunivect.platform.LnvSystem is not in the program", fn);
}

/* What it throws does not concern anybody but the log of the system. */
static LnvResult lnv_ands_do_(LnvPlatform *p, const char *fn, const char *name, const char *signature, ...)
{
    LnvAndJava_ j;
    jmethodID m;
    va_list args;
    if (!lnv_and_java_(p, &j)) return lnv_ands_no_java_(p, fn);
    m = lnv_and_java_fn_(&j, name, signature);
    if (m != NULL) {
        va_start(args, signature);
        LNV_JNI_(j.env)->CallStaticVoidMethodV(j.env, j.system, m, args);
        va_end(args);
    }
    lnv_and_java_end_(&j);
    return m != NULL ? LNV_OK : lnv_ands_no_java_(p, fn);
}

bool lnv_and_system_begin_(LnvPlatform *p)
{
    uint64_t bridge = 0u;
    jobject activity = lnv_and_activity_(p, &bridge);
    return LNV_OK == lnv_ands_do_(p, "lnv_platform_create", "begin", "(Landroid/app/Activity;J)V", activity, (jlong)bridge);
}

void lnv_and_system_end_(LnvPlatform *p, uint64_t bridge)
{
    (void)lnv_ands_do_(p, "lnv_platform_destroy", "end", "(J)V", (jlong)bridge);
    lnv_and_files_end_();
}

void lnv_and_typing_(JNIEnv *env)
{
    jclass system;
    jmethodID m;
    pthread_mutex_lock(&g_lnv_ands_mu_);
    system = g_lnv_ands_class_;
    pthread_mutex_unlock(&g_lnv_ands_mu_);
    if (system == NULL) return;
    m = LNV_JNI_(env)->GetStaticMethodID(env, system, "typing", "()V");
    if (!lnv_android_threw_(env) && m != NULL) LNV_JNI_(env)->CallStaticVoidMethod(env, system, m);
    (void)lnv_android_threw_(env);
}

LnvResult lnv_and_set_audio_session(LnvPlatform *p, LnvAudioSessionCategory category)
{
    return lnv_ands_do_(p, "lnv_platform_set_audio_session", "ambient", "(Z)V", category == LNV_AUDIO_SESSION_AMBIENT ? JNI_TRUE : JNI_FALSE);
}

void lnv_and_told_(LnvPlatform *p, int32_t what, int32_t value, const char *text, size_t size, int64_t ns)
{
    switch (what) {
    case LNV_AND_TELL_CLIPBOARD_: {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_CLIPBOARD_CHANGED;
        ev.timestamp_ns = ns;
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
        break;
    }
    case LNV_AND_TELL_CHOSEN_: lnv_and_chosen_(p, value, text, size, ns); break;
    case LNV_AND_TELL_OPEN_: lnv_and_opened_(p, text, size, ns); break;
    case LNV_AND_TELL_SOUND_: lnv_mobile_audio_(p, (LnvMobileAudio_)value, ns); break;
    case LNV_AND_TELL_MEDIA_:
        if (p->mc_told != NULL) p->mc_told(p, value, text, size, ns);
        break;
    case LNV_AND_TELL_NOT_OPENED_: LNV_LOG_WARNF(p->ctx, "platform", "lnv_platform_open_url: %s", "no program on this device opens it"); break;
    default: break;
    }
}

/* ---- The window --------------------------------------------------------------------------------- */

LnvResult lnv_and_set_keep_awake(LnvPlatform *p, LnvKeepAwake kind)
{
    static const char fn[] = "lnv_platform_set_keep_awake";
    if (kind == LNV_KEEP_AWAKE_SYSTEM) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: Android keeps a program awake only while the screen is on, or while it plays with "
                                                         "LnvMediaControlsDesc.enable_bg_audio", fn);
    }
    return lnv_ands_do_(p, fn, "keepAwake", "(Landroid/app/Activity;Z)V", lnv_and_activity_(p, NULL), kind == LNV_KEEP_AWAKE_DISPLAY ? JNI_TRUE : JNI_FALSE);
}

LnvResult lnv_and_window_set_fullscreen(LnvPlatform *p, LnvPlatformWindow *w, bool fullscreen)
{
    LNV_UNUSED(w);                               /* the insets follow by themselves */
    return lnv_ands_do_(p, "lnv_platform_window_set_fullscreen", "fullscreen", "(Landroid/app/Activity;Z)V", lnv_and_activity_(p, NULL),
                        fullscreen ? JNI_TRUE : JNI_FALSE);
}

LnvResult lnv_and_window_request_headroom(LnvPlatform *p, LnvPlatformWindow *w, bool wanted)
{
    LNV_UNUSED(w);
    return lnv_ands_do_(p, "lnv_platform_window_request_headroom", "headroom", "(Landroid/app/Activity;Z)V", lnv_and_activity_(p, NULL),
                        wanted ? JNI_TRUE : JNI_FALSE);
}

static void *lnv_ands_jni_get_static_(void *env, void *cls, const char *name, const char *sig)
{
    JNIEnv *e = (JNIEnv *)env;
    jmethodID m = LNV_JNI_(e)->GetStaticMethodID(e, (jclass)cls, name, sig);
    return lnv_android_threw_(e) ? NULL : (void *)m;
}

static void lnv_ands_jni_call_bg_(void *env, void *cls, void *mid, void *activity, int32_t argb, bool dark)
{
    JNIEnv *e = (JNIEnv *)env;
    LNV_JNI_(e)->CallStaticVoidMethod(e, (jclass)cls, (jmethodID)mid, (jobject)activity,
                                      (jint)argb, dark ? JNI_TRUE : JNI_FALSE);
}

static bool lnv_ands_jni_threw_(void *env)
{
    return lnv_android_threw_((JNIEnv *)env);
}

static void lnv_ands_jni_call_obj_(void *env, void *cls, void *mid, void *activity)
{
    JNIEnv *e = (JNIEnv *)env;
    LNV_JNI_(e)->CallStaticVoidMethod(e, (jclass)cls, (jmethodID)mid, (jobject)activity);
}

LnvResult lnv_and_window_set_background(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color)
{
    LnvAndJava_ j;
    LnvMobileBgJni_ jni;
    LnvResult r;
    LNV_UNUSED(w);
    if (!lnv_and_java_(p, &j)) return lnv_ands_no_java_(p, "lnv_platform_window_set_background");
    jni.env = j.env;
    jni.system_class = j.system;
    jni.activity = j.activity;
    jni.get_static_method = lnv_ands_jni_get_static_;
    jni.call_static_void_i_b = lnv_ands_jni_call_bg_;
    jni.threw = lnv_ands_jni_threw_;
    r = lnv_mobile_android_set_bg_(p, &jni, color);
    lnv_and_java_end_(&j);
    return r;
}

void lnv_and_first_frame_done_(LnvPlatform *p)
{
    jobject activity = lnv_and_activity_(p, NULL);
    bool joined = false;
    JNIEnv *env;
    jclass cls;
    LnvMobileFirstFrameJni_ jni;
    if (activity == NULL) return;
    env = lnv_android_enter_(&joined);
    if (env == NULL) return;
    pthread_mutex_lock(&g_lnv_ands_mu_);
    if (g_lnv_andff_class_ == NULL && !g_lnv_andff_absent_) {
        g_lnv_andff_class_ = lnv_android_class_(env, "org.lunivect.app.LnvFirstFrame", NULL, 0);
        g_lnv_andff_absent_ = g_lnv_andff_class_ == NULL;
    }
    cls = g_lnv_andff_class_;
    pthread_mutex_unlock(&g_lnv_ands_mu_);
    if (cls != NULL) {
        jni.env = env;
        jni.first_frame_class = cls;
        jni.activity = activity;
        jni.get_static_method = lnv_ands_jni_get_static_;
        jni.call_static_void_obj = lnv_ands_jni_call_obj_;
        jni.threw = lnv_ands_jni_threw_;
        (void)lnv_mobile_android_first_frame_done_(&jni);
    }
    lnv_android_leave_(env, joined);
}

LnvResult lnv_and_open_url(LnvPlatform *p, const char *url)
{
    static const char fn[] = "lnv_platform_open_url";
    const size_t cap = strlen(url) * 3u + 1u;    /* at most 8 KiB came in */
    char *plain = (char *)lnv_alloc(p->allocator, cap, 1u);
    LnvResult r = LNV_ERR_INVALID_ARGUMENT;
    if (plain == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    if (!lnv_mobile_url_(url, plain, cap)) {
        (void)lnv_platform_fail_(p, r, "%s: not an address", fn);
    } else {
        LnvAndJava_ j;
        if (lnv_and_java_(p, &j)) {
            jstring to = LNV_JNI_(j.env)->NewStringUTF(j.env, plain);      /* only what RFC 3986 allows */
            r = to != NULL ? lnv_ands_do_(p, fn, "openUrl", "(Landroid/app/Activity;Ljava/lang/String;)V", j.activity, to) : LNV_ERR_OUT_OF_MEMORY;
            lnv_and_java_end_(&j);
        } else {
            r = lnv_ands_no_java_(p, fn);
        }
    }
    lnv_free(p->allocator, plain, cap, 1u);
    return r;
}

/* ---- The clipboard ------------------------------------------------------------------------------- */

/* A picture is a BMP everywhere here, and what others copy is a PNG or a JPEG. */
#define LNV_ANDS_BMP_ "image/bmp"
#define LNV_ANDS_SIDE_ 16384

static LnvResult lnv_ands_failed_(LnvPlatform *p, const char *fn, LnvResult r)
{
    if (r == LNV_OK || r == LNV_ERR_NOT_FOUND) return r;
    return lnv_platform_fail_(p, r, "%s: %s", fn, lnv_result_name(r));
}

static jbyteArray lnv_ands_bytes_(const LnvAndJava_ *j, const void *data, size_t size)
{
    jbyteArray a = LNV_JNI_(j->env)->NewByteArray(j->env, (jsize)size);
    if (a != NULL && size != 0u) LNV_JNI_(j->env)->SetByteArrayRegion(j->env, a, 0, (jsize)size, (const jbyte *)data);
    return lnv_android_threw_(j->env) ? NULL : a;
}

/* NULL: `*r` says why. */
static jbyteArray lnv_ands_get_(LnvPlatform *p, LnvAndJava_ *j, const char *type, LnvResult *r)
{
    jmethodID get = lnv_and_java_fn_(j, "clipGet", "(Landroid/content/Context;Ljava/lang/String;I[I)[B");
    jintArray why = LNV_JNI_(j->env)->NewIntArray(j->env, 1);
    jstring name = lnv_and_java_text_(j, type);
    jbyteArray got = NULL;
    jint code = -3;
    LNV_UNUSED(p);
    if (get != NULL && why != NULL && name != NULL) {
        got = (jbyteArray)LNV_JNI_(j->env)->CallStaticObjectMethod(j->env, j->system, get, j->activity, name, (jint)LNV_CLIPBOARD_MAX_BYTES, why);
        if (lnv_android_threw_(j->env)) got = NULL;
        else LNV_JNI_(j->env)->GetIntArrayRegion(j->env, why, 0, 1, &code);
    }
    (void)lnv_android_threw_(j->env);
    *r = got != NULL ? LNV_OK : lnv_and_java_result_(code);
    return got;
}

LnvResult lnv_and_clipboard_get_text(LnvPlatform *p, LnvStrBuf *out)
{
    static const char fn[] = "lnv_platform_clipboard_get_text";
    LnvAndJava_ j;
    LnvResult r;
    jbyteArray got;
    if (!lnv_and_java_(p, &j)) return lnv_ands_no_java_(p, fn);
    got = lnv_ands_get_(p, &j, "text/plain", &r);
    if (got != NULL) {
        const jsize n = LNV_JNI_(j.env)->GetArrayLength(j.env, got);
        jbyte *bytes = n > 0 ? LNV_JNI_(j.env)->GetByteArrayElements(j.env, got, NULL) : NULL;
        if (n > 0) r = bytes != NULL ? lnv_strbuf_append(out, lnv_str_make((const char *)bytes, (size_t)n)) : LNV_ERR_OUT_OF_MEMORY;
        if (bytes != NULL) LNV_JNI_(j.env)->ReleaseByteArrayElements(j.env, got, bytes, JNI_ABORT);
    }
    lnv_and_java_end_(&j);
    return r == LNV_ERR_NOT_FOUND ? LNV_OK : lnv_ands_failed_(p, fn, r);
}

/* The rows of a picture to or from Java's ints, 0xAARRGGBB with straight alpha. */
static bool lnv_ands_rows_(const LnvAndJava_ *j, jobject bitmap, int32_t w, int32_t h, uint8_t *rgba8, bool to_java)
{
    jclass cls = LNV_JNI_(j->env)->GetObjectClass(j->env, bitmap);
    jmethodID move = LNV_JNI_(j->env)->GetMethodID(j->env, cls, to_java ? "setPixels" : "getPixels", "([IIIIIII)V");
    jintArray row = LNV_JNI_(j->env)->NewIntArray(j->env, w);
    jint *px = (jint *)lnv_alloc(lnv_default_allocator(), (size_t)w * sizeof(jint), LNV_ALIGNOF(jint));
    bool good = move != NULL && row != NULL && px != NULL;
    int32_t x, y;
    for (y = 0; good && y < h; ++y) {
        uint8_t *at = rgba8 + (size_t)y * (size_t)w * 4u;
        if (to_java) {
            for (x = 0; x < w; ++x, at += 4) px[x] = (jint)((uint32_t)at[3] << 24 | (uint32_t)at[0] << 16 | (uint32_t)at[1] << 8 | at[2]);
            LNV_JNI_(j->env)->SetIntArrayRegion(j->env, row, 0, w, px);
        }
        LNV_JNI_(j->env)->CallVoidMethod(j->env, bitmap, move, row, 0, w, 0, y, w, 1);
        good = !lnv_android_threw_(j->env);
        if (good && !to_java) {
            LNV_JNI_(j->env)->GetIntArrayRegion(j->env, row, 0, w, px);
            for (x = 0; x < w; ++x, at += 4) {
                const uint32_t c = (uint32_t)px[x];
                at[0] = (uint8_t)(c >> 16);
                at[1] = (uint8_t)(c >> 8);
                at[2] = (uint8_t)c;
                at[3] = (uint8_t)(c >> 24);
            }
        }
    }
    (void)lnv_android_threw_(j->env);
    lnv_free(lnv_default_allocator(), px, (size_t)w * sizeof(jint), LNV_ALIGNOF(jint));
    return good;
}

/* Whatever picture there is, as a BMP. */
static LnvResult lnv_ands_get_bmp_(LnvPlatform *p, LnvAndJava_ *j, uint8_t **out_data, size_t *out_size)
{
    const size_t most = ((size_t)LNV_CLIPBOARD_MAX_BYTES - LNV_BMP_HEADER_) / 4u;
    jmethodID get = lnv_and_java_fn_(j, "clipPicture", "(Landroid/content/Context;IJ[I)Landroid/graphics/Bitmap;");
    jintArray why = LNV_JNI_(j->env)->NewIntArray(j->env, 1);
    jobject bitmap = NULL;
    jint code = -3;
    LnvResult r;
    if (get != NULL && why != NULL) {
        bitmap = LNV_JNI_(j->env)->CallStaticObjectMethod(j->env, j->system, get, j->activity, (jint)LNV_ANDS_SIDE_, (jlong)most, why);
        if (lnv_android_threw_(j->env)) bitmap = NULL;
        else LNV_JNI_(j->env)->GetIntArrayRegion(j->env, why, 0, 1, &code);
    }
    (void)lnv_android_threw_(j->env);
    r = bitmap != NULL ? LNV_OK : lnv_and_java_result_(code);
    if (r == LNV_OK) {
        jclass cls = LNV_JNI_(j->env)->GetObjectClass(j->env, bitmap);
        const jint w = LNV_JNI_(j->env)->CallIntMethod(j->env, bitmap, LNV_JNI_(j->env)->GetMethodID(j->env, cls, "getWidth", "()I"));
        const jint h = LNV_JNI_(j->env)->CallIntMethod(j->env, bitmap, LNV_JNI_(j->env)->GetMethodID(j->env, cls, "getHeight", "()I"));
        size_t bytes;
        uint8_t *rgba8, *bmp;
        if (w <= 0 || h <= 0 || w > LNV_ANDS_SIDE_ || h > LNV_ANDS_SIDE_ || (size_t)w * (size_t)h > most) return LNV_ERR_LIMIT_EXCEEDED;
        bytes = (size_t)w * (size_t)h * 4u;
        rgba8 = (uint8_t *)lnv_alloc(p->allocator, bytes, 4u);
        bmp = rgba8 != NULL ? (uint8_t *)lnv_platform_clip_alloc_(p, LNV_BMP_HEADER_ + bytes, 1u) : NULL;
        r = bmp == NULL ? LNV_ERR_OUT_OF_MEMORY : lnv_ands_rows_(j, bitmap, w, h, rgba8, false) ? LNV_OK : LNV_ERR_IO;
        if (r == LNV_OK) {
            lnv_bmp_write_(bmp, (uint32_t)w, (uint32_t)h, rgba8);
            *out_data = bmp;
            *out_size = LNV_BMP_HEADER_ + bytes;
        } else if (bmp != NULL) {
            lnv_platform_clipboard_free(p, bmp);
        }
        if (rgba8 != NULL) lnv_free(p->allocator, rgba8, bytes, 4u);
    }
    return r;
}

LnvResult lnv_and_clipboard_get_data(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    static const char fn[] = "lnv_platform_clipboard_get_data";
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvAndJava_ j;
    LnvResult r;
    jbyteArray got;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return LNV_ERR_NOT_FOUND;
    if (!lnv_and_java_(p, &j)) return lnv_ands_no_java_(p, fn);
    got = lnv_ands_get_(p, &j, lnv_platform_mime_is_plain_utf8_(canon) ? "text/plain" : canon, &r);
    if (got != NULL) {
        const jsize n = LNV_JNI_(j.env)->GetArrayLength(j.env, got);
        uint8_t *to = n > 0 ? (uint8_t *)lnv_platform_clip_alloc_(p, (size_t)n, 1u) : NULL;
        if (to != NULL) {
            LNV_JNI_(j.env)->GetByteArrayRegion(j.env, got, 0, n, (jbyte *)to);
            *out_data = to;
            *out_size = (size_t)n;
        } else if (n > 0) {
            r = LNV_ERR_OUT_OF_MEMORY;
        }
    } else if (r == LNV_ERR_NOT_FOUND && strcmp(canon, LNV_ANDS_BMP_) == 0) {
        r = lnv_ands_get_bmp_(p, &j, out_data, out_size);
    }
    lnv_and_java_end_(&j);
    return lnv_ands_failed_(p, fn, r);
}

/* One in a line; an empty text: nothing. Asks nobody and shows nothing. */
static LnvResult lnv_ands_types_(LnvPlatform *p, LnvStrBuf *out)
{
    LnvAndJava_ j;
    jmethodID get;
    LnvResult r = LNV_ERR_UNSUPPORTED;
    if (!lnv_and_java_(p, &j)) return r;
    get = lnv_and_java_fn_(&j, "clipTypes", "(Landroid/content/Context;)Ljava/lang/String;");
    if (get != NULL) {
        jstring all = (jstring)LNV_JNI_(j.env)->CallStaticObjectMethod(j.env, j.system, get, j.activity);
        if (lnv_android_threw_(j.env)) all = NULL;
        r = lnv_and_java_take_(&j, all, out);
        if (r == LNV_ERR_NOT_FOUND) r = LNV_OK;
    }
    lnv_and_java_end_(&j);
    return r;
}

LnvResult lnv_and_clipboard_list_formats(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvClipListBuilder_ b;
    LnvStrBuf types;
    LnvResult r;
    lnv_platform_clip_list_init_(&b, out_nul_separated);
    lnv_strbuf_init(&types, p->allocator);
    r = lnv_ands_types_(p, &types);
    if (r == LNV_OK) r = lnv_mobile_clip_types_(&b, lnv_strbuf_view(&types));
    lnv_strbuf_destroy(&types);
    *out_count = b.count;
    return lnv_ands_failed_(p, "lnv_platform_clipboard_list_formats", r);
}

bool lnv_and_clipboard_has_format(LnvPlatform *p, const char *mime_type)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvStrBuf list;
    uint32_t count = 0u, i;
    const char *at;
    bool has = false;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return false;
    lnv_strbuf_init(&list, p->allocator);
    if (lnv_and_clipboard_list_formats(p, &list, &count) == LNV_OK) {
        at = lnv_strbuf_cstr(&list);
        for (i = 0u; i < count && !has; ++i, at += strlen(at) + 1u) {
            has = strcmp(at, canon) == 0 || (lnv_platform_mime_is_plain_utf8_(at) && lnv_platform_mime_is_plain_utf8_(canon));
        }
    }
    lnv_strbuf_destroy(&list);
    return has;
}

LnvResult lnv_and_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    static const char fn[] = "lnv_platform_clipboard_set_data";
    const LnvClipboardItem *bmp = NULL;
    LnvAndJava_ j;
    jmethodID put;
    jbyteArray text = NULL, html = NULL;
    jobjectArray types, data;
    jobject picture = NULL;
    jclass string_class, bytes_class;
    uint32_t i, others = 0u, at = 0u;
    LnvResult r = LNV_OK;
    if (!lnv_and_java_(p, &j)) return lnv_ands_no_java_(p, fn);
    for (i = 0u; i < count; ++i) {
        char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        (void)lnv_platform_mime_canonicalize_(items[i].mime_type, canon, NULL);
        if (strcmp(canon, LNV_ANDS_BMP_) == 0) bmp = &items[i];
        else if (!lnv_platform_mime_is_plain_utf8_(canon) && strcmp(canon, "text/html") != 0) others += 1u;
    }
    if (bmp != NULL) others += 1u;
    string_class = LNV_JNI_(j.env)->FindClass(j.env, "java/lang/String");
    bytes_class = LNV_JNI_(j.env)->FindClass(j.env, "[B");
    types = LNV_JNI_(j.env)->NewObjectArray(j.env, (jsize)others, string_class, NULL);
    data = LNV_JNI_(j.env)->NewObjectArray(j.env, (jsize)others, bytes_class, NULL);
    if (types == NULL || data == NULL) r = LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < count && r == LNV_OK; ++i) {
        char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        jbyteArray bytes = lnv_ands_bytes_(&j, items[i].data, items[i].size);
        (void)lnv_platform_mime_canonicalize_(items[i].mime_type, canon, NULL);
        if (bytes == NULL) {
            r = LNV_ERR_OUT_OF_MEMORY;
        } else if (lnv_platform_mime_is_plain_utf8_(canon)) {
            text = bytes;
        } else if (strcmp(canon, "text/html") == 0) {
            html = bytes;
        } else {
            jstring type = LNV_JNI_(j.env)->NewStringUTF(j.env, canon);
            LNV_JNI_(j.env)->SetObjectArrayElement(j.env, types, (jsize)at, type);
            LNV_JNI_(j.env)->SetObjectArrayElement(j.env, data, (jsize)at, bytes);
            LNV_JNI_(j.env)->DeleteLocalRef(j.env, type);
            LNV_JNI_(j.env)->DeleteLocalRef(j.env, bytes);
            at += 1u;
        }
    }
    if (r == LNV_OK && bmp != NULL) {
        LnvClipboardImage image;
        memset(&image, 0, sizeof(image));
        if (lnv_bmp_decode_(p, (const uint8_t *)bmp->data, bmp->size, &image, fn) == LNV_OK) {
            jclass bitmaps = LNV_JNI_(j.env)->FindClass(j.env, "android/graphics/Bitmap");
            jclass configs = LNV_JNI_(j.env)->FindClass(j.env, "android/graphics/Bitmap$Config");
            jfieldID full = LNV_JNI_(j.env)->GetStaticFieldID(j.env, configs, "ARGB_8888", "Landroid/graphics/Bitmap$Config;");
            jmethodID make = LNV_JNI_(j.env)->GetStaticMethodID(j.env, bitmaps, "createBitmap",
                                                                  "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
            if (full != NULL && make != NULL) {
                picture = LNV_JNI_(j.env)->CallStaticObjectMethod(j.env, bitmaps, make, (jint)image.width, (jint)image.height,
                                                                  LNV_JNI_(j.env)->GetStaticObjectField(j.env, configs, full));
            }
            if (lnv_android_threw_(j.env)) picture = NULL;
            if (picture == NULL || !lnv_ands_rows_(&j, picture, (int32_t)image.width, (int32_t)image.height, image.rgba8, true)) r = LNV_ERR_OUT_OF_MEMORY;
            lnv_platform_clipboard_free(p, image.rgba8);
        }
    }
    if (r == LNV_OK) {
        put = lnv_and_java_fn_(&j, "clipPut", "(Landroid/content/Context;[B[B[Ljava/lang/String;[[BLandroid/graphics/Bitmap;)I");
        r = LNV_ERR_UNSUPPORTED;
        if (put != NULL) {
            const jint code = LNV_JNI_(j.env)->CallStaticIntMethod(j.env, j.system, put, j.activity, text, html, types, data, picture);
            r = lnv_android_threw_(j.env) ? LNV_ERR_IO : lnv_and_java_result_(code);
        }
    }
    lnv_and_java_end_(&j);
    if (r == LNV_ERR_UNSUPPORTED) {
        return lnv_platform_fail_(p, r, "%s: only texts, as the manifest has no org.lunivect.platform.LnvClipProvider (the AAR brings it along)", fn);
    }
    return lnv_ands_failed_(p, fn, r);
}

LnvResult lnv_and_clipboard_set_text(LnvPlatform *p, const char *utf8)
{
    LnvClipboardItem item;
    item.mime_type = "text/plain";
    item.data = (const uint8_t *)utf8;
    item.size = strlen(utf8);
    return lnv_and_clipboard_set_data(p, &item, 1u);
}

LnvResult lnv_and_clipboard_clear(LnvPlatform *p)
{
    return lnv_ands_do_(p, "lnv_platform_clipboard_clear", "clipClear", "(Landroid/content/Context;)V", lnv_and_activity_(p, NULL));
}

#endif /* __ANDROID__ */
