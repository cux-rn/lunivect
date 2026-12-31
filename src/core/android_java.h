/*
 * Lunivect Core - Java, for the modules that need it on Android (RFC-0025 §8.5.2). Platform and Audio both do, and neither knows the other.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_CORE_ANDROID_JAVA_H
#define LUNIVECT_CORE_ANDROID_JAVA_H

#include "lunivect/core/android.h"

#if defined(__ANDROID__)

#include <jni.h>

/* LNV_JNI_(env)->FindClass(env, name): the table of an environment or of the VM. The header of the NDK has another type for C++, which the
 * single file has to compile as too. */
#if defined(__cplusplus)
#  define LNV_JNI_(env) ((env)->functions)
#else
#  define LNV_JNI_(env) (*(env))
#endif

LNV_EXTERN_C_BEGIN

/* The environment of this thread, which joins Java if it has not: `*out_joined` is for lnv_android_leave_. NULL: nobody has called
 * lnv_android_set_java, or Java does not take the thread. Local references go with leaving. */
JNIEnv *lnv_android_enter_(bool *out_joined);
void lnv_android_leave_(JNIEnv *env, bool joined);
/* The Context of the application, as long as the process lives; NULL as above. */
jobject lnv_android_context_(void);

/* True if something was thrown, which is gone then. */
bool lnv_android_threw_(JNIEnv *env);

/* A class of the program: FindClass only knows those of the system on a thread that did not come from Java. A global reference that the caller
 * has. NULL: the program does not contain it, which is in the log. */
jclass lnv_android_class_(JNIEnv *env, const char *dotted_name, const JNINativeMethod *natives, jint count);

LNV_EXTERN_C_END

#endif
#endif /* LUNIVECT_CORE_ANDROID_JAVA_H */
