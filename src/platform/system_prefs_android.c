/*
 * Lunivect Platform - Android JNI system preferences helper (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 *
 * Queries animator duration scale (reduced motion), AccessibilityManager high-text-contrast
 * (optional/best-effort via GetMethodID + ExceptionClear), and Configuration.uiMode night flag.
 * Compile-checked with Android NDK r30; untested on Android hardware/emulator.
 */
#include "mobile_system.h"
#include "platform_internal.h"
#include "../core/android_java.h"

#if defined(__ANDROID__)

#include <jni.h>
#include <stddef.h>

static void lnv_sysprefs_clear_exc_(JNIEnv *env)
{
    if (LNV_JNI_(env)->ExceptionCheck(env)) {
        LNV_JNI_(env)->ExceptionClear(env);
    }
}

LnvResult lnv_system_prefs_android_jni_(void *jni_env, void *context, LnvSystemPrefs *out_prefs)
{
    JNIEnv *env = (JNIEnv *)jni_env;
    jobject ctx = (jobject)context;
    jclass ctx_cls;

    if (out_prefs == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (env == NULL || ctx == NULL) return LNV_OK;

    ctx_cls = LNV_JNI_(env)->GetObjectClass(env, ctx);
    if (ctx_cls == NULL) {
        lnv_sysprefs_clear_exc_(env);
        return LNV_OK;
    }

    /* 1. Reduced motion via Settings.Global.getFloat(resolver, "animator_duration_scale", 1.0f). */
    {
        jmethodID get_cr = LNV_JNI_(env)->GetMethodID(env, ctx_cls, "getContentResolver",
                                    "()Landroid/content/ContentResolver;");
        if (get_cr != NULL) {
            jobject cr = LNV_JNI_(env)->CallObjectMethod(env, ctx, get_cr);
            if (LNV_JNI_(env)->ExceptionCheck(env) || cr == NULL) {
                lnv_sysprefs_clear_exc_(env);
            } else {
                jclass sg_cls = LNV_JNI_(env)->FindClass(env, "android/provider/Settings$Global");
                if (sg_cls != NULL) {
                    jmethodID get_float = LNV_JNI_(env)->GetStaticMethodID(env, sg_cls, "getFloat",
                                                   "(Landroid/content/ContentResolver;Ljava/lang/String;F)F");
                    if (get_float != NULL) {
                        jstring key = LNV_JNI_(env)->NewStringUTF(env, "animator_duration_scale");
                        if (key != NULL) {
                            jfloat scale = LNV_JNI_(env)->CallStaticFloatMethod(env, sg_cls, get_float,
                                                    cr, key, (jfloat)1.0f);
                            if (!LNV_JNI_(env)->ExceptionCheck(env)) {
                                out_prefs->reduced_motion = (scale == 0.0f);
                                out_prefs->known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
                            } else {
                                lnv_sysprefs_clear_exc_(env);
                            }
                            LNV_JNI_(env)->DeleteLocalRef(env, key);
                        }
                    } else {
                        lnv_sysprefs_clear_exc_(env);
                    }
                    LNV_JNI_(env)->DeleteLocalRef(env, sg_cls);
                } else {
                    lnv_sysprefs_clear_exc_(env);
                }
                LNV_JNI_(env)->DeleteLocalRef(env, cr);
            }
        } else {
            lnv_sysprefs_clear_exc_(env);
        }
    }

    /* 2. High-text-contrast (best-effort; method is hidden/varies across Android SDK levels). */
    {
        jmethodID get_svc = LNV_JNI_(env)->GetMethodID(env, ctx_cls, "getSystemService",
                                     "(Ljava/lang/String;)Ljava/lang/Object;");
        if (get_svc != NULL) {
            jstring svc_name = LNV_JNI_(env)->NewStringUTF(env, "accessibility");
            if (svc_name != NULL) {
                jobject am = LNV_JNI_(env)->CallObjectMethod(env, ctx, get_svc, svc_name);
                LNV_JNI_(env)->DeleteLocalRef(env, svc_name);
                if (LNV_JNI_(env)->ExceptionCheck(env) || am == NULL) {
                    lnv_sysprefs_clear_exc_(env);
                } else {
                    jclass am_cls = LNV_JNI_(env)->GetObjectClass(env, am);
                    if (am_cls != NULL) {
                        jmethodID m = LNV_JNI_(env)->GetMethodID(env, am_cls, "isHighContrastTextEnabled", "()Z");
                        if (m == NULL) {
                            lnv_sysprefs_clear_exc_(env);
                            m = LNV_JNI_(env)->GetMethodID(env, am_cls, "isHighTextContrastEnabled", "()Z");
                        }
                        if (m != NULL) {
                            jboolean hc = LNV_JNI_(env)->CallBooleanMethod(env, am, m);
                            if (!LNV_JNI_(env)->ExceptionCheck(env)) {
                                out_prefs->high_contrast = (hc == JNI_TRUE);
                                out_prefs->known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
                            } else {
                                lnv_sysprefs_clear_exc_(env);
                            }
                        } else {
                            lnv_sysprefs_clear_exc_(env);
                        }
                        LNV_JNI_(env)->DeleteLocalRef(env, am_cls);
                    }
                    LNV_JNI_(env)->DeleteLocalRef(env, am);
                }
            }
        } else {
            lnv_sysprefs_clear_exc_(env);
        }
    }

    /* 3. Fallback night-mode theme when SDL theme is unknown. */
    if (out_prefs->theme == LNV_THEME_UNKNOWN) {
        jmethodID get_res = LNV_JNI_(env)->GetMethodID(env, ctx_cls, "getResources",
                                     "()Landroid/content/res/Resources;");
        if (get_res != NULL) {
            jobject res = LNV_JNI_(env)->CallObjectMethod(env, ctx, get_res);
            if (LNV_JNI_(env)->ExceptionCheck(env) || res == NULL) {
                lnv_sysprefs_clear_exc_(env);
            } else {
                jclass res_cls = LNV_JNI_(env)->GetObjectClass(env, res);
                if (res_cls != NULL) {
                    jmethodID get_cfg = LNV_JNI_(env)->GetMethodID(env, res_cls, "getConfiguration",
                                                 "()Landroid/content/res/Configuration;");
                    if (get_cfg != NULL) {
                        jobject cfg = LNV_JNI_(env)->CallObjectMethod(env, res, get_cfg);
                        if (LNV_JNI_(env)->ExceptionCheck(env) || cfg == NULL) {
                            lnv_sysprefs_clear_exc_(env);
                        } else {
                            jclass cfg_cls = LNV_JNI_(env)->GetObjectClass(env, cfg);
                            if (cfg_cls != NULL) {
                                jfieldID fid = LNV_JNI_(env)->GetFieldID(env, cfg_cls, "uiMode", "I");
                                if (fid != NULL) {
                                    jint night = LNV_JNI_(env)->GetIntField(env, cfg, fid) & 0x30;
                                    if (night == 0x20) out_prefs->theme = LNV_THEME_DARK;
                                    else if (night == 0x10) out_prefs->theme = LNV_THEME_LIGHT;
                                } else {
                                    lnv_sysprefs_clear_exc_(env);
                                }
                                fid = LNV_JNI_(env)->GetFieldID(env, cfg_cls, "fontScale", "F");
                                if (fid != NULL) {
                                    out_prefs->font_scale = lnv_mobile_font_scale_((float)LNV_JNI_(env)->GetFloatField(env, cfg, fid));
                                    out_prefs->known_mask |= LNV_SYS_PREF_FONT_SCALE_KNOWN;
                                } else {
                                    lnv_sysprefs_clear_exc_(env);
                                }
                                LNV_JNI_(env)->DeleteLocalRef(env, cfg_cls);
                            }
                            LNV_JNI_(env)->DeleteLocalRef(env, cfg);
                        }
                    } else {
                        lnv_sysprefs_clear_exc_(env);
                    }
                    LNV_JNI_(env)->DeleteLocalRef(env, res_cls);
                }
                LNV_JNI_(env)->DeleteLocalRef(env, res);
            }
        } else {
            lnv_sysprefs_clear_exc_(env);
        }
    }

    LNV_JNI_(env)->DeleteLocalRef(env, ctx_cls);
    return LNV_OK;
}

#endif /* __ANDROID__ */
