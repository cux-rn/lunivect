/*
 * Lunivect Core - Java on Android (RFC-0025 §8.5.2).
 * SPDX-License-Identifier: MIT
 */
#include "android_java.h"

#if defined(__ANDROID__)

#include <android/log.h>
#include <pthread.h>

static pthread_mutex_t g_lnv_java_mu_ = PTHREAD_MUTEX_INITIALIZER;
static JavaVM *g_lnv_java_vm_;                   /* both guarded by the mutex, and never changed again */
static jobject g_lnv_java_context_;

static JNIEnv *lnv_android_join_(JavaVM *vm, bool *out_joined)
{
    JNIEnv *env = NULL;
    jint r;
    *out_joined = false;
    if (vm == NULL) return NULL;
    r = LNV_JNI_(vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (r == JNI_OK) return env;
    if (r != JNI_EDETACHED || LNV_JNI_(vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK) return NULL;
    *out_joined = true;
    return env;
}

bool lnv_android_threw_(JNIEnv *env)
{
    if (!LNV_JNI_(env)->ExceptionCheck(env)) return false;
    LNV_JNI_(env)->ExceptionClear(env);
    return true;
}

static JavaVM *lnv_android_vm_(void)
{
    JavaVM *vm;
    pthread_mutex_lock(&g_lnv_java_mu_);
    vm = g_lnv_java_vm_;
    pthread_mutex_unlock(&g_lnv_java_mu_);
    return vm;
}

jobject lnv_android_context_(void)
{
    jobject context;
    pthread_mutex_lock(&g_lnv_java_mu_);
    context = g_lnv_java_context_;
    pthread_mutex_unlock(&g_lnv_java_mu_);
    return context;
}

JNIEnv *lnv_android_enter_(bool *out_joined)
{
    JNIEnv *env = lnv_android_join_(lnv_android_vm_(), out_joined);
    if (env == NULL) return NULL;
    if (LNV_JNI_(env)->PushLocalFrame(env, 32) == 0) return env;
    (void)lnv_android_threw_(env);
    if (*out_joined) (void)LNV_JNI_(lnv_android_vm_())->DetachCurrentThread(lnv_android_vm_());
    *out_joined = false;
    return NULL;
}

void lnv_android_leave_(JNIEnv *env, bool joined)
{
    JavaVM *vm = lnv_android_vm_();
    (void)lnv_android_threw_(env);
    (void)LNV_JNI_(env)->PopLocalFrame(env, NULL);
    if (joined) (void)LNV_JNI_(vm)->DetachCurrentThread(vm);
}

LnvResult lnv_android_set_java(void *java_vm, void *context)
{
    JavaVM *vm = (JavaVM *)java_vm;
    LnvResult r = LNV_ERR_IO;
    bool joined = false;
    JNIEnv *env;
    if (vm == NULL || context == NULL) return LNV_ERR_INVALID_ARGUMENT;
    env = lnv_android_join_(vm, &joined);
    if (env == NULL) return LNV_ERR_IO;
    if (LNV_JNI_(env)->PushLocalFrame(env, 8) == 0) {
        jclass cls = LNV_JNI_(env)->GetObjectClass(env, (jobject)context);
        jmethodID get = LNV_JNI_(env)->GetMethodID(env, cls, "getApplicationContext", "()Landroid/content/Context;");
        jobject app = get != NULL ? LNV_JNI_(env)->CallObjectMethod(env, (jobject)context, get) : NULL;
        /* NULL before the application is there, as in a ContentProvider: then what we were given has to do. */
        jobject keep = lnv_android_threw_(env) ? NULL : LNV_JNI_(env)->NewGlobalRef(env, app != NULL ? app : (jobject)context);
        if (keep != NULL) {
            pthread_mutex_lock(&g_lnv_java_mu_);
            if (g_lnv_java_context_ == NULL) {
                g_lnv_java_vm_ = vm;
                g_lnv_java_context_ = keep;
                keep = NULL;
            }
            pthread_mutex_unlock(&g_lnv_java_mu_);
            if (keep != NULL) LNV_JNI_(env)->DeleteGlobalRef(env, keep);
            r = LNV_OK;
        }
        (void)LNV_JNI_(env)->PopLocalFrame(env, NULL);
    }
    (void)lnv_android_threw_(env);
    if (joined) (void)LNV_JNI_(vm)->DetachCurrentThread(vm);
    return r;
}

jclass lnv_android_class_(JNIEnv *env, const char *dotted_name, const JNINativeMethod *natives, jint count)
{
    jobject context = lnv_android_context_(), loader = NULL;
    jclass cls = NULL, result = NULL;
    jmethodID get, load;
    if (context == NULL || LNV_JNI_(env)->PushLocalFrame(env, 8) != 0) return NULL;
    get = LNV_JNI_(env)->GetMethodID(env, LNV_JNI_(env)->GetObjectClass(env, context), "getClassLoader", "()Ljava/lang/ClassLoader;");
    if (get != NULL) loader = LNV_JNI_(env)->CallObjectMethod(env, context, get);
    if (loader != NULL) {
        jstring name = LNV_JNI_(env)->NewStringUTF(env, dotted_name);
        load = LNV_JNI_(env)->GetMethodID(env, LNV_JNI_(env)->GetObjectClass(env, loader), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (load != NULL && name != NULL) cls = (jclass)LNV_JNI_(env)->CallObjectMethod(env, loader, load, name);
    }
    if (lnv_android_threw_(env)) cls = NULL;
    if (cls != NULL && (count == 0 || LNV_JNI_(env)->RegisterNatives(env, cls, natives, count) == 0)) {
        result = (jclass)LNV_JNI_(env)->NewGlobalRef(env, cls);
    }
    (void)lnv_android_threw_(env);
    (void)LNV_JNI_(env)->PopLocalFrame(env, NULL);
    if (result == NULL) {
        __android_log_print(ANDROID_LOG_WARN, "Lunivect", "the program has no class %s, or not the one of this version (docs/guides: the AAR)",
                            dotted_name);
    }
    return result;
}

#else

LnvResult lnv_android_set_java(void *java_vm, void *context)
{
    return java_vm != NULL && context != NULL ? LNV_ERR_UNSUPPORTED : LNV_ERR_INVALID_ARGUMENT;
}

#endif
