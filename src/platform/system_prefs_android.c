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

#if defined(__ANDROID__)

#include <jni.h>
#include <stddef.h>

#if defined(__cplusplus)
#  define LNV_JNI0_(env, fn)      (env)->fn()
#  define LNV_JNI_(env, fn, ...)  (env)->fn(__VA_ARGS__)
#else
#  define LNV_JNI0_(env, fn)      (*(env))->fn((env))
#  define LNV_JNI_(env, fn, ...)  (*(env))->fn((env), __VA_ARGS__)
#endif

static void lnv_sysprefs_clear_exc_(JNIEnv *env)
{
    if (LNV_JNI0_(env, ExceptionCheck)) {
        LNV_JNI0_(env, ExceptionClear);
    }
}

LnvResult lnv_system_prefs_android_jni_(void *jni_env, void *context, LnvSystemPrefs *out_prefs)
{
    JNIEnv *env = (JNIEnv *)jni_env;
    jobject ctx = (jobject)context;
    jclass ctx_cls;

    if (out_prefs == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (env == NULL || ctx == NULL) return LNV_OK;

    ctx_cls = LNV_JNI_(env, GetObjectClass, ctx);
    if (ctx_cls == NULL) {
        lnv_sysprefs_clear_exc_(env);
        return LNV_OK;
    }

    /* 1. Reduced motion via Settings.Global.getFloat(resolver, "animator_duration_scale", 1.0f). */
    {
        jmethodID get_cr = LNV_JNI_(env, GetMethodID, ctx_cls, "getContentResolver",
                                    "()Landroid/content/ContentResolver;");
        if (get_cr != NULL) {
            jobject cr = LNV_JNI_(env, CallObjectMethod, ctx, get_cr);
            if (LNV_JNI0_(env, ExceptionCheck) || cr == NULL) {
                lnv_sysprefs_clear_exc_(env);
            } else {
                jclass sg_cls = LNV_JNI_(env, FindClass, "android/provider/Settings$Global");
                if (sg_cls != NULL) {
                    jmethodID get_float = LNV_JNI_(env, GetStaticMethodID, sg_cls, "getFloat",
                                                   "(Landroid/content/ContentResolver;Ljava/lang/String;F)F");
                    if (get_float != NULL) {
                        jstring key = LNV_JNI_(env, NewStringUTF, "animator_duration_scale");
                        if (key != NULL) {
                            jfloat scale = LNV_JNI_(env, CallStaticFloatMethod, sg_cls, get_float,
                                                    cr, key, (jfloat)1.0f);
                            if (!LNV_JNI0_(env, ExceptionCheck)) {
                                out_prefs->reduced_motion = (scale == 0.0f);
                                out_prefs->known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
                            } else {
                                lnv_sysprefs_clear_exc_(env);
                            }
                            LNV_JNI_(env, DeleteLocalRef, key);
                        }
                    } else {
                        lnv_sysprefs_clear_exc_(env);
                    }
                    LNV_JNI_(env, DeleteLocalRef, sg_cls);
                } else {
                    lnv_sysprefs_clear_exc_(env);
                }
                LNV_JNI_(env, DeleteLocalRef, cr);
            }
        } else {
            lnv_sysprefs_clear_exc_(env);
        }
    }

    /* 2. High-text-contrast (best-effort; method is hidden/varies across Android SDK levels). */
    {
        jmethodID get_svc = LNV_JNI_(env, GetMethodID, ctx_cls, "getSystemService",
                                     "(Ljava/lang/String;)Ljava/lang/Object;");
        if (get_svc != NULL) {
            jstring svc_name = LNV_JNI_(env, NewStringUTF, "accessibility");
            if (svc_name != NULL) {
                jobject am = LNV_JNI_(env, CallObjectMethod, ctx, get_svc, svc_name);
                LNV_JNI_(env, DeleteLocalRef, svc_name);
                if (LNV_JNI0_(env, ExceptionCheck) || am == NULL) {
                    lnv_sysprefs_clear_exc_(env);
                } else {
                    jclass am_cls = LNV_JNI_(env, GetObjectClass, am);
                    if (am_cls != NULL) {
                        jmethodID m = LNV_JNI_(env, GetMethodID, am_cls, "isHighContrastTextEnabled", "()Z");
                        if (m == NULL) {
                            lnv_sysprefs_clear_exc_(env);
                            m = LNV_JNI_(env, GetMethodID, am_cls, "isHighTextContrastEnabled", "()Z");
                        }
                        if (m != NULL) {
                            jboolean hc = LNV_JNI_(env, CallBooleanMethod, am, m);
                            if (!LNV_JNI0_(env, ExceptionCheck)) {
                                out_prefs->high_contrast = (hc == JNI_TRUE);
                                out_prefs->known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
                            } else {
                                lnv_sysprefs_clear_exc_(env);
                            }
                        } else {
                            lnv_sysprefs_clear_exc_(env);
                        }
                        LNV_JNI_(env, DeleteLocalRef, am_cls);
                    }
                    LNV_JNI_(env, DeleteLocalRef, am);
                }
            }
        } else {
            lnv_sysprefs_clear_exc_(env);
        }
    }

    /* 3. Fallback night-mode theme when SDL theme is unknown. */
    if (out_prefs->theme == LNV_THEME_UNKNOWN) {
        jmethodID get_res = LNV_JNI_(env, GetMethodID, ctx_cls, "getResources",
                                     "()Landroid/content/res/Resources;");
        if (get_res != NULL) {
            jobject res = LNV_JNI_(env, CallObjectMethod, ctx, get_res);
            if (LNV_JNI0_(env, ExceptionCheck) || res == NULL) {
                lnv_sysprefs_clear_exc_(env);
            } else {
                jclass res_cls = LNV_JNI_(env, GetObjectClass, res);
                if (res_cls != NULL) {
                    jmethodID get_cfg = LNV_JNI_(env, GetMethodID, res_cls, "getConfiguration",
                                                 "()Landroid/content/res/Configuration;");
                    if (get_cfg != NULL) {
                        jobject cfg = LNV_JNI_(env, CallObjectMethod, res, get_cfg);
                        if (LNV_JNI0_(env, ExceptionCheck) || cfg == NULL) {
                            lnv_sysprefs_clear_exc_(env);
                        } else {
                            jclass cfg_cls = LNV_JNI_(env, GetObjectClass, cfg);
                            if (cfg_cls != NULL) {
                                jfieldID fid = LNV_JNI_(env, GetFieldID, cfg_cls, "uiMode", "I");
                                if (fid != NULL) {
                                    jint night = LNV_JNI_(env, GetIntField, cfg, fid) & 0x30;
                                    if (night == 0x20) out_prefs->theme = LNV_THEME_DARK;
                                    else if (night == 0x10) out_prefs->theme = LNV_THEME_LIGHT;
                                } else {
                                    lnv_sysprefs_clear_exc_(env);
                                }
                                fid = LNV_JNI_(env, GetFieldID, cfg_cls, "fontScale", "F");
                                if (fid != NULL) {
                                    out_prefs->font_scale = lnv_mobile_font_scale_((float)LNV_JNI_(env, GetFloatField, cfg, fid));
                                    out_prefs->known_mask |= LNV_SYS_PREF_FONT_SCALE_KNOWN;
                                } else {
                                    lnv_sysprefs_clear_exc_(env);
                                }
                                LNV_JNI_(env, DeleteLocalRef, cfg_cls);
                            }
                            LNV_JNI_(env, DeleteLocalRef, cfg);
                        }
                    } else {
                        lnv_sysprefs_clear_exc_(env);
                    }
                    LNV_JNI_(env, DeleteLocalRef, res_cls);
                }
                LNV_JNI_(env, DeleteLocalRef, res);
            }
        } else {
            lnv_sysprefs_clear_exc_(env);
        }
    }

    LNV_JNI_(env, DeleteLocalRef, ctx_cls);
    return LNV_OK;
}

#endif /* __ANDROID__ */
