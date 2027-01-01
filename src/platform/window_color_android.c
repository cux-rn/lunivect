/*
 * Lunivect Platform - what the display of an Android device can show: asking for it (RFC-0055 section 10.3).
 * SPDX-License-Identifier: MIT
 *
 * A file of its own, as only window_color.c needs it, and that only programs which ask for the colours of their display. What Android says
 * is behind LnvSystem.color; it tells with LNV_AND_TELL_COLOR_ when the light has changed.
 */
#include "window_color_android.h"

#include "android_parts.h"
#include "../core/android_java.h"

#if defined(__ANDROID__)

bool lnv_android_screen_(LnvPlatform *p, LnvAndroidScreen_ *out)
{
    jobject activity = lnv_and_activity_(p, NULL);
    jfloat v[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    LnvAndJava_ j;
    jmethodID m;
    bool ok = false;
    if (activity == NULL || !lnv_and_java_(p, &j)) return false;
    m = lnv_and_java_fn_(&j, "color", "(Landroid/app/Activity;)[F");
    if (m != NULL) {
        jfloatArray a = (jfloatArray)LNV_JNI_(j.env)->CallStaticObjectMethod(j.env, j.system, m, activity);
        ok = !lnv_android_threw_(j.env) && a != NULL && LNV_JNI_(j.env)->GetArrayLength(j.env, a) == 4;
        if (ok) LNV_JNI_(j.env)->GetFloatArrayRegion(j.env, a, 0, 4, v);
        if (a != NULL) LNV_JNI_(j.env)->DeleteLocalRef(j.env, a);
    }
    lnv_and_java_end_(&j);
    out->wide = v[0] != 0.0f;
    out->bright = v[1] != 0.0f;
    out->headroom = v[2];
    out->max_headroom = v[3];
    return ok;
}

#else
typedef int lnv_window_color_android_empty_;   /* a translation unit must not be empty */
#endif
