/*
 * Lunivect Platform - strings in the order of a language on Android, asked through JNI (RFC-0042 section 7.4).
 * SPDX-License-Identifier: MIT
 *
 * The classes of android.icu are there since API 24; the NDK has these functions (ucol_*) only since API 33.
 */
#include "platform_internal.h"
#include "collate_internal.h"

#if defined(__ANDROID__)

#include <jni.h>

#if defined(__cplusplus)
#  define LNV_CJNI_(env, fn, ...) (env)->fn(__VA_ARGS__)
#  define LNV_CJNI0_(env, fn) (env)->fn()
#else
#  define LNV_CJNI_(env, fn, ...) (*(env))->fn((env), __VA_ARGS__)
#  define LNV_CJNI0_(env, fn) (*(env))->fn((env))
#endif

/* True if the last call threw, or `ref` is NULL. An exception ends the call that threw it, nothing more. */
static bool lnv_cjni_failed_(JNIEnv *env, const void *ref)
{
    if (!LNV_CJNI0_(env, ExceptionCheck)) return ref == NULL;
    LNV_CJNI0_(env, ExceptionClear);
    return true;
}

static jclass lnv_cjni_class_(JNIEnv *env, const char *name)
{
    jclass c = LNV_CJNI_(env, FindClass, name);
    return lnv_cjni_failed_(env, c) ? NULL : c;
}

static jmethodID lnv_cjni_method_(JNIEnv *env, jclass c, bool is_static, const char *name, const char *signature)
{
    jmethodID m = NULL;
    if (c == NULL) return NULL;
    m = is_static ? LNV_CJNI_(env, GetStaticMethodID, c, name, signature) : LNV_CJNI_(env, GetMethodID, c, name, signature);
    return lnv_cjni_failed_(env, (const void *)m) ? NULL : m;
}

/* A frozen collator: only such a one may be used by several threads. */
static jobject lnv_cjni_collator_(JNIEnv *env, const LnvCollatorDesc *desc)
{
    jclass collator = lnv_cjni_class_(env, "android/icu/text/Collator"), rules = lnv_cjni_class_(env, "android/icu/text/RuleBasedCollator");
    jmethodID freeze = lnv_cjni_method_(env, collator, false, "freeze", "()Landroid/icu/text/Collator;");
    jmethodID numbers = lnv_cjni_method_(env, rules, false, "setNumericCollation", "(Z)V"), get;
    jobject c;
    if (freeze == NULL || numbers == NULL) return NULL;
    if (desc->language == NULL) {
        get = lnv_cjni_method_(env, collator, true, "getInstance", "()Landroid/icu/text/Collator;");
        if (get == NULL) return NULL;
        c = LNV_CJNI_(env, CallStaticObjectMethod, collator, get);
    } else {
        jclass locale = lnv_cjni_class_(env, "android/icu/util/ULocale");
        jmethodID from_tag = lnv_cjni_method_(env, locale, true, "forLanguageTag", "(Ljava/lang/String;)Landroid/icu/util/ULocale;");
        jstring tag = from_tag != NULL ? LNV_CJNI_(env, NewStringUTF, desc->language) : NULL;   /* checked: ASCII */
        jobject l;
        get = lnv_cjni_method_(env, collator, true, "getInstance", "(Landroid/icu/util/ULocale;)Landroid/icu/text/Collator;");
        if (get == NULL || lnv_cjni_failed_(env, tag)) return NULL;
        l = LNV_CJNI_(env, CallStaticObjectMethod, locale, from_tag, tag);
        if (lnv_cjni_failed_(env, l)) return NULL;
        c = LNV_CJNI_(env, CallStaticObjectMethod, collator, get, l);
    }
    if (lnv_cjni_failed_(env, c)) return NULL;
    if ((desc->flags & LNV_COLLATE_DIGITS_AS_TEXT) == 0u) {
        if (!LNV_CJNI_(env, IsInstanceOf, c, rules)) return NULL;
        LNV_CJNI_(env, CallVoidMethod, c, numbers, (jboolean)JNI_TRUE);
        if (lnv_cjni_failed_(env, c)) return NULL;
    }
    c = LNV_CJNI_(env, CallObjectMethod, c, freeze);
    return lnv_cjni_failed_(env, c) ? NULL : c;
}

LnvResult lnv_collate_android_open_(LnvCollator *c, const LnvCollatorDesc *desc)
{
    void *activity = NULL;
    bool attached = false;
    JNIEnv *env;
    if (desc->platform == NULL) return LNV_ERR_PRECONDITION;
    if (lnv_context_check_thread(desc->platform->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    env = (JNIEnv *)lnv_android_jni_enter_(desc->platform, &activity, &attached);
    if (env == NULL) return LNV_ERR_PRECONDITION;
    if (LNV_CJNI_(env, PushLocalFrame, 16) == 0) {   /* all references that are made here end with it */
        JavaVM *vm = NULL;
        jobject local = lnv_cjni_collator_(env, desc);
        jclass key = lnv_cjni_class_(env, "android/icu/text/CollationKey"), collator = lnv_cjni_class_(env, "android/icu/text/Collator");
        c->get_key = (void *)lnv_cjni_method_(env, collator, false, "getCollationKey", "(Ljava/lang/String;)Landroid/icu/text/CollationKey;");
        c->to_bytes = (void *)lnv_cjni_method_(env, key, false, "toByteArray", "()[B");
        if (local != NULL && c->get_key != NULL && c->to_bytes != NULL && LNV_CJNI_(env, GetJavaVM, &vm) == 0) {
            c->vm = (void *)vm;
            c->locale = (void *)LNV_CJNI_(env, NewGlobalRef, local);
        }
        (void)LNV_CJNI_(env, PopLocalFrame, NULL);
    } else {
        (void)lnv_cjni_failed_(env, NULL);
    }
    lnv_android_jni_leave_(desc->platform, attached);
    c->has_language = true;
    return c->locale != NULL ? LNV_OK : LNV_ERR_IO;
}

void *lnv_collate_android_enter_(const LnvCollator *c, bool *out_attached)
{
    JavaVM *vm = (JavaVM *)c->vm;
    JNIEnv *env = NULL;
    *out_attached = false;
    if (LNV_CJNI_(vm, GetEnv, (void **)&env, JNI_VERSION_1_6) == JNI_OK) return (void *)env;
    env = NULL;
    if (LNV_CJNI_(vm, AttachCurrentThread, &env, NULL) != JNI_OK) return NULL;
    *out_attached = true;
    return (void *)env;
}

void lnv_collate_android_leave_(const LnvCollator *c, bool attached)
{
    JavaVM *vm = (JavaVM *)c->vm;
    if (attached) (void)LNV_CJNI0_(vm, DetachCurrentThread);
}

void lnv_collate_android_close_(LnvCollator *c)
{
    bool attached = false;
    JNIEnv *env = c->locale != NULL ? (JNIEnv *)lnv_collate_android_enter_(c, &attached) : NULL;
    if (env == NULL) return;
    LNV_CJNI_(env, DeleteGlobalRef, (jobject)c->locale);
    lnv_collate_android_leave_(c, attached);
}

LnvResult lnv_collate_android_key_(const LnvCollator *c, void *jni_env, LnvStr s, char *out, size_t cap, size_t *out_len)
{
    JNIEnv *env = (JNIEnv *)jni_env;
    uint16_t text[LNV_COLLATE_MAX_BYTES];
    const uint32_t units = lnv_collate_utf16_(s, text);
    jstring string = LNV_CJNI_(env, NewString, (const jchar *)text, (jsize)units);
    jobject key = NULL, bytes = NULL;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;   /* nothing else can go wrong here */
    *out_len = 0u;
    if (!lnv_cjni_failed_(env, string)) {
        key = LNV_CJNI_(env, CallObjectMethod, (jobject)c->locale, (jmethodID)c->get_key, string);
        if (lnv_cjni_failed_(env, key)) key = NULL;
        LNV_CJNI_(env, DeleteLocalRef, string);
    }
    if (key != NULL) {
        bytes = LNV_CJNI_(env, CallObjectMethod, key, (jmethodID)c->to_bytes);
        if (lnv_cjni_failed_(env, bytes)) bytes = NULL;
        LNV_CJNI_(env, DeleteLocalRef, key);
    }
    if (bytes != NULL) {
        const jsize n = LNV_CJNI_(env, GetArrayLength, (jarray)bytes);
        *out_len = (size_t)n;
        r = (size_t)n > cap ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
        if (r == LNV_OK && n > 0) LNV_CJNI_(env, GetByteArrayRegion, (jbyteArray)bytes, 0, n, (jbyte *)out);
        LNV_CJNI_(env, DeleteLocalRef, bytes);
    }
    return r;
}

#endif /* __ANDROID__ */
