/*
 * Lunivect Platform - how Android writes dates, asked through JNI (RFC-0041 section 4).
 * SPDX-License-Identifier: MIT
 *
 * The classes of android.icu are there since API 24. The NDK has no headers for them, so this goes through Java.
 */
#include "platform_internal.h"
#include "date_style.h"

#if defined(__ANDROID__)

#include <jni.h>
#include <string.h>

#if defined(__cplusplus)
#  define LNV_DJNI_(env, fn, ...) (env)->fn(__VA_ARGS__)
#  define LNV_DJNI0_(env, fn) (env)->fn()
#else
#  define LNV_DJNI_(env, fn, ...) (*(env))->fn((env), __VA_ARGS__)
#  define LNV_DJNI0_(env, fn) (*(env))->fn((env))
#endif

/* An exception ends the call that threw it, nothing more. */
static bool lnv_djni_threw_(JNIEnv *env)
{
    if (!LNV_DJNI0_(env, ExceptionCheck)) return false;
    LNV_DJNI0_(env, ExceptionClear);
    return true;
}

static jclass lnv_djni_class_(JNIEnv *env, const char *name)
{
    jclass c = LNV_DJNI_(env, FindClass, name);
    return lnv_djni_threw_(env) ? NULL : c;
}

static jmethodID lnv_djni_method_(JNIEnv *env, jclass c, bool is_static, const char *name, const char *signature)
{
    jmethodID m = is_static ? LNV_DJNI_(env, GetStaticMethodID, c, name, signature) : LNV_DJNI_(env, GetMethodID, c, name, signature);
    return lnv_djni_threw_(env) ? NULL : m;
}

/* `text` is a String; its letters are UTF-16 in Java, so that nothing is lost. */
static void lnv_djni_set_(JNIEnv *env, LnvDateRaw_ *raw, uint32_t index, jobject text)
{
    char utf8[LNV_DATE_STR_MAX_BYTES_ + 1u];
    size_t n = 0u;
    const jchar *chars;
    if (text == NULL) return;
    chars = LNV_DJNI_(env, GetStringChars, (jstring)text, NULL);
    if (chars == NULL) {
        (void)lnv_djni_threw_(env);
        return;
    }
    if (lnv_utf16_to_utf8((const uint16_t *)chars, (size_t)LNV_DJNI_(env, GetStringLength, (jstring)text), utf8, sizeof(utf8) - 1u, &n) == LNV_OK) {
        utf8[n] = '\0';
        if (index < LNV_DATE_STR_DATE_) lnv_date_raw_set_(raw, index, utf8, n);
        else lnv_date_raw_set_letters_(raw, index, utf8);
    }
    LNV_DJNI_(env, ReleaseStringChars, (jstring)text, chars);
}

/* `list` is a String[]; `first` is where it begins to count: the days of the week have nothing at 0. */
static bool lnv_djni_set_list_(JNIEnv *env, LnvDateRaw_ *raw, uint32_t index, jsize count, jobject list, jsize first, bool distinct)
{
    jsize i, k;
    bool ok = list != NULL && LNV_DJNI_(env, GetArrayLength, (jarray)list) >= first + count;
    jstring s[12];
    jclass string = NULL;
    jmethodID equals = NULL;
    if (!ok || count > 12) return false;
    for (i = 0; i < count; ++i) s[i] = (jstring)LNV_DJNI_(env, GetObjectArrayElement, (jobjectArray)list, first + i);
    ok = !lnv_djni_threw_(env);
    if (ok && distinct) {
        string = lnv_djni_class_(env, "java/lang/String");
        equals = string != NULL ? lnv_djni_method_(env, string, false, "equals", "(Ljava/lang/Object;)Z") : NULL;
        ok = equals != NULL;
        for (i = 0; ok && i < count; ++i) {
            for (k = 0; ok && k < i; ++k) ok = s[i] != NULL && s[k] != NULL && !LNV_DJNI_(env, CallBooleanMethod, s[i], equals, s[k]);
        }
        ok = !lnv_djni_threw_(env) && ok;
    }
    for (i = 0; i < count; ++i) {
        if (ok) lnv_djni_set_(env, raw, index + (uint32_t)i, s[i]);
        if (s[i] != NULL) LNV_DJNI_(env, DeleteLocalRef, s[i]);
    }
    if (string != NULL) LNV_DJNI_(env, DeleteLocalRef, string);
    return ok;
}

/* The locale as an android.icu.util.ULocale with the Gregorian calendar; everything else that the user has set stays in it. */
static jobject lnv_djni_locale_(JNIEnv *env, const char *language)
{
    jclass locale = lnv_djni_class_(env, "java/util/Locale"), icu = lnv_djni_class_(env, "android/icu/util/ULocale");
    jclass builder = lnv_djni_class_(env, "android/icu/util/ULocale$Builder"), category = lnv_djni_class_(env, "java/util/Locale$Category");
    jmethodID to_icu, make, set, keyword, build;
    jobject l = NULL, u, b;
    jstring ca, gregory;
    if (locale == NULL || icu == NULL || builder == NULL || category == NULL) return NULL;
    if (language != NULL) {
        jmethodID from_tag = lnv_djni_method_(env, locale, true, "forLanguageTag", "(Ljava/lang/String;)Ljava/util/Locale;");
        jstring tag = LNV_DJNI_(env, NewStringUTF, language);   /* checked: ASCII */
        if (from_tag != NULL && tag != NULL) l = LNV_DJNI_(env, CallStaticObjectMethod, locale, from_tag, tag);
    } else {
        jmethodID get = lnv_djni_method_(env, locale, true, "getDefault", "(Ljava/util/Locale$Category;)Ljava/util/Locale;");
        jfieldID format = LNV_DJNI_(env, GetStaticFieldID, category, "FORMAT", "Ljava/util/Locale$Category;");
        if (!lnv_djni_threw_(env) && get != NULL && format != NULL) {
            l = LNV_DJNI_(env, CallStaticObjectMethod, locale, get, LNV_DJNI_(env, GetStaticObjectField, category, format));
        }
    }
    if (lnv_djni_threw_(env) || l == NULL) return NULL;
    to_icu = lnv_djni_method_(env, icu, true, "forLocale", "(Ljava/util/Locale;)Landroid/icu/util/ULocale;");
    make = lnv_djni_method_(env, builder, false, "<init>", "()V");
    set = lnv_djni_method_(env, builder, false, "setLocale", "(Landroid/icu/util/ULocale;)Landroid/icu/util/ULocale$Builder;");
    keyword = lnv_djni_method_(env, builder, false, "setUnicodeLocaleKeyword", "(Ljava/lang/String;Ljava/lang/String;)Landroid/icu/util/ULocale$Builder;");
    build = lnv_djni_method_(env, builder, false, "build", "()Landroid/icu/util/ULocale;");
    if (to_icu == NULL || make == NULL || set == NULL || keyword == NULL || build == NULL) return NULL;
    u = LNV_DJNI_(env, CallStaticObjectMethod, icu, to_icu, l);
    if (lnv_djni_threw_(env) || u == NULL) return NULL;
    b = LNV_DJNI_(env, NewObject, builder, make);
    if (lnv_djni_threw_(env) || b == NULL) return NULL;
    (void)LNV_DJNI_(env, CallObjectMethod, b, set, u);
    if (lnv_djni_threw_(env)) return NULL;
    ca = LNV_DJNI_(env, NewStringUTF, "ca");
    gregory = ca != NULL ? LNV_DJNI_(env, NewStringUTF, "gregory") : NULL;
    if (gregory != NULL) (void)LNV_DJNI_(env, CallObjectMethod, b, keyword, ca, gregory);
    if (lnv_djni_threw_(env)) return NULL;
    u = LNV_DJNI_(env, CallObjectMethod, b, build);
    return lnv_djni_threw_(env) ? NULL : u;
}

enum { LNV_DJNI_FORMAT_ = 0, LNV_DJNI_STANDALONE_ = 1, LNV_DJNI_WIDE_ = 1, LNV_DJNI_NARROW_ = 2, LNV_DJNI_SHORT_ = 3 };   /* DateFormatSymbols */

/*
 * ICU answers for a language that it does not have with the one of the device. So a language is unknown if the days have the
 * same names as there and it is neither that language nor in the list. The list comes last: it is long, and it does not have
 * the old codes ("iw" for Hebrew, "tl" for Filipino) that ICU does understand. If something fails the language is taken as known.
 */
static bool lnv_djni_has_(JNIEnv *env, jclass symbols_class, jmethodID get_symbols, jobject symbols, jobject locale)
{
    jclass icu = lnv_djni_class_(env, "android/icu/util/ULocale"), arrays = lnv_djni_class_(env, "java/util/Arrays"), string = lnv_djni_class_(env, "java/lang/String");
    jmethodID get_default = icu != NULL ? lnv_djni_method_(env, icu, true, "getDefault", "()Landroid/icu/util/ULocale;") : NULL;
    jmethodID get_all = icu != NULL ? lnv_djni_method_(env, icu, true, "getAvailableLocales", "()[Landroid/icu/util/ULocale;") : NULL;
    jmethodID get_code = icu != NULL ? lnv_djni_method_(env, icu, false, "getISO3Language", "()Ljava/lang/String;") : NULL;
    jmethodID get_days = lnv_djni_method_(env, symbols_class, false, "getWeekdays", "(II)[Ljava/lang/String;");
    jmethodID same_list = arrays != NULL ? lnv_djni_method_(env, arrays, true, "equals", "([Ljava/lang/Object;[Ljava/lang/Object;)Z") : NULL;
    jmethodID same = string != NULL ? lnv_djni_method_(env, string, false, "equals", "(Ljava/lang/Object;)Z") : NULL;
    jobject device, device_symbols, days, device_days, code, device_code, all;
    jsize i, count;
    bool has;
    if (get_default == NULL || get_all == NULL || get_code == NULL || get_days == NULL || same_list == NULL || same == NULL) return true;
    device = LNV_DJNI_(env, CallStaticObjectMethod, icu, get_default);
    if (lnv_djni_threw_(env) || device == NULL) return true;
    device_symbols = LNV_DJNI_(env, CallStaticObjectMethod, symbols_class, get_symbols, device);
    if (lnv_djni_threw_(env) || device_symbols == NULL) return true;
    days = LNV_DJNI_(env, CallObjectMethod, symbols, get_days, (jint)LNV_DJNI_STANDALONE_, (jint)LNV_DJNI_WIDE_);
    device_days = lnv_djni_threw_(env) ? NULL : LNV_DJNI_(env, CallObjectMethod, device_symbols, get_days, (jint)LNV_DJNI_STANDALONE_, (jint)LNV_DJNI_WIDE_);
    if (lnv_djni_threw_(env) || days == NULL || device_days == NULL) return true;
    if (!LNV_DJNI_(env, CallStaticBooleanMethod, arrays, same_list, days, device_days)) return true;
    code = LNV_DJNI_(env, CallObjectMethod, locale, get_code);
    device_code = lnv_djni_threw_(env) ? NULL : LNV_DJNI_(env, CallObjectMethod, device, get_code);
    if (lnv_djni_threw_(env) || code == NULL || device_code == NULL) return true;
    if (LNV_DJNI_(env, CallBooleanMethod, code, same, device_code)) return true;
    if (LNV_DJNI_(env, GetStringLength, (jstring)code) == 0) return false;   /* no language, like some of the list */
    all = LNV_DJNI_(env, CallStaticObjectMethod, icu, get_all);
    if (lnv_djni_threw_(env) || all == NULL) return true;
    count = LNV_DJNI_(env, GetArrayLength, (jarray)all);
    for (i = 0, has = false; i < count && !has; ++i) {
        jobject one = LNV_DJNI_(env, GetObjectArrayElement, (jobjectArray)all, i);
        jobject its = one != NULL ? LNV_DJNI_(env, CallObjectMethod, one, get_code) : NULL;
        has = lnv_djni_threw_(env) || (its != NULL && LNV_DJNI_(env, CallBooleanMethod, code, same, its));
        if (its != NULL) LNV_DJNI_(env, DeleteLocalRef, its);
        if (one != NULL) LNV_DJNI_(env, DeleteLocalRef, one);
    }
    return has;
}

static LnvResult lnv_djni_ask_(JNIEnv *env, jobject context, const char *language, LnvDateRaw_ *raw)
{
    const char *hours = "j";   /* as the language has it */
    jobject locale = lnv_djni_locale_(env, language), symbols, generator, calendar;
    jclass c;
    jmethodID get, m;
    if (locale == NULL) return LNV_ERR_IO;

    c = lnv_djni_class_(env, "android/icu/text/DateFormatSymbols");
    get = c != NULL ? lnv_djni_method_(env, c, true, "getInstance", "(Landroid/icu/util/ULocale;)Landroid/icu/text/DateFormatSymbols;") : NULL;
    symbols = get != NULL ? LNV_DJNI_(env, CallStaticObjectMethod, c, get, locale) : NULL;
    if (lnv_djni_threw_(env) || symbols == NULL) return LNV_ERR_IO;
    if (language != NULL && !lnv_djni_has_(env, c, get, symbols, locale)) return LNV_ERR_NOT_FOUND;
    m = lnv_djni_method_(env, c, false, "getMonths", "(II)[Ljava/lang/String;");
    if (m != NULL) {
        jobject by_itself = LNV_DJNI_(env, CallObjectMethod, symbols, m, (jint)LNV_DJNI_STANDALONE_, (jint)LNV_DJNI_WIDE_);
        jobject with_day = lnv_djni_threw_(env) ? NULL : LNV_DJNI_(env, CallObjectMethod, symbols, m, (jint)LNV_DJNI_FORMAT_, (jint)LNV_DJNI_WIDE_);
        if (!lnv_djni_threw_(env)) {
            (void)lnv_djni_set_list_(env, raw, LNV_DATE_STR_MONTHS_, 12, by_itself, 0, false);
            (void)lnv_djni_set_list_(env, raw, LNV_DATE_STR_MONTHS_IN_DATE_, 12, with_day, 0, false);
        }
    }
    m = lnv_djni_method_(env, c, false, "getWeekdays", "(II)[Ljava/lang/String;");
    if (m != NULL) {   /* from 1 on, Sunday first */
        jobject wide = LNV_DJNI_(env, CallObjectMethod, symbols, m, (jint)LNV_DJNI_STANDALONE_, (jint)LNV_DJNI_WIDE_);
        jobject narrow = lnv_djni_threw_(env) ? NULL : LNV_DJNI_(env, CallObjectMethod, symbols, m, (jint)LNV_DJNI_STANDALONE_, (jint)LNV_DJNI_NARROW_);
        jobject brief = lnv_djni_threw_(env) ? NULL : LNV_DJNI_(env, CallObjectMethod, symbols, m, (jint)LNV_DJNI_STANDALONE_, (jint)LNV_DJNI_SHORT_);
        if (!lnv_djni_threw_(env)) {
            (void)lnv_djni_set_list_(env, raw, LNV_DATE_STR_WEEKDAYS_, 7, wide, 1, false);
            /* One letter if that says which day it is, as in Chinese; not "T" for two days. */
            if (!lnv_djni_set_list_(env, raw, LNV_DATE_STR_WEEKDAYS_SHORT_, 7, narrow, 1, true)) {
                (void)lnv_djni_set_list_(env, raw, LNV_DATE_STR_WEEKDAYS_SHORT_, 7, brief, 1, false);
            }
        }
    }
    m = lnv_djni_method_(env, c, false, "getAmPmStrings", "()[Ljava/lang/String;");
    if (m != NULL) {
        jobject halves = LNV_DJNI_(env, CallObjectMethod, symbols, m);
        if (!lnv_djni_threw_(env)) (void)lnv_djni_set_list_(env, raw, LNV_DATE_STR_AM_, 2, halves, 0, false);
    }

    c = lnv_djni_class_(env, "android/icu/util/Calendar");
    get = c != NULL ? lnv_djni_method_(env, c, true, "getInstance", "(Landroid/icu/util/ULocale;)Landroid/icu/util/Calendar;") : NULL;
    m = c != NULL ? lnv_djni_method_(env, c, false, "getFirstDayOfWeek", "()I") : NULL;
    calendar = get != NULL && m != NULL ? LNV_DJNI_(env, CallStaticObjectMethod, c, get, locale) : NULL;
    if (!lnv_djni_threw_(env) && calendar != NULL) {
        const jint first = LNV_DJNI_(env, CallIntMethod, calendar, m);
        if (!lnv_djni_threw_(env) && first >= 1 && first <= 7) raw->first_day_of_week = (LnvWeekday)(first - 1);   /* 1 is Sunday */
    }

    if (language == NULL && context != NULL) {   /* the switch in the settings; without it the language says */
        c = lnv_djni_class_(env, "android/text/format/DateFormat");
        m = c != NULL ? lnv_djni_method_(env, c, true, "is24HourFormat", "(Landroid/content/Context;)Z") : NULL;
        if (m != NULL) {
            const jboolean all_day = LNV_DJNI_(env, CallStaticBooleanMethod, c, m, context);
            if (!lnv_djni_threw_(env)) hours = all_day ? "H" : "h";
        }
    }
    c = lnv_djni_class_(env, "android/icu/text/DateTimePatternGenerator");
    get = c != NULL ? lnv_djni_method_(env, c, true, "getInstance", "(Landroid/icu/util/ULocale;)Landroid/icu/text/DateTimePatternGenerator;") : NULL;
    m = c != NULL ? lnv_djni_method_(env, c, false, "getBestPattern", "(Ljava/lang/String;)Ljava/lang/String;") : NULL;
    generator = get != NULL && m != NULL ? LNV_DJNI_(env, CallStaticObjectMethod, c, get, locale) : NULL;
    if (!lnv_djni_threw_(env) && generator != NULL) {
        static const struct { uint32_t index; const char *parts; } patterns[5] = {
            {LNV_DATE_STR_DATE_, "yMd"}, {LNV_DATE_STR_MONTH_YEAR_, "yMMMM"}, {LNV_DATE_STR_FULL_DATE_, "yMMMMEEEEd"},
            {LNV_DATE_STR_TIME_, "mm"}, {LNV_DATE_STR_TIME_SECONDS_, "mmss"},
        };
        uint32_t i;
        for (i = 0u; i < 5u; ++i) {
            char parts[16];
            size_t n = 0u;
            jstring skeleton;
            jobject pattern;
            if (i >= 3u) parts[n++] = hours[0];
            memcpy(parts + n, patterns[i].parts, strlen(patterns[i].parts) + 1u);
            skeleton = LNV_DJNI_(env, NewStringUTF, parts);
            pattern = skeleton != NULL ? LNV_DJNI_(env, CallObjectMethod, generator, m, skeleton) : NULL;
            if (!lnv_djni_threw_(env)) lnv_djni_set_(env, raw, patterns[i].index, pattern);
        }
    }
    return LNV_OK;
}

LnvResult lnv_date_android_jni_(void *jni_env, void *context, const char *language, LnvDateRaw_ *raw)
{
    JNIEnv *env = (JNIEnv *)jni_env;
    LnvResult r;
    if (LNV_DJNI_(env, PushLocalFrame, 112) != 0) {   /* all references that are made here end with it */
        (void)lnv_djni_threw_(env);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    r = lnv_djni_ask_(env, (jobject)context, language, raw);
    (void)LNV_DJNI_(env, PopLocalFrame, NULL);
    return r;
}

LnvResult lnv_android_date_ask_(LnvPlatform *platform, const char *language, LnvDateRaw_ *raw)
{
    void *context = NULL;
    bool attached = false;
    void *env = lnv_android_jni_enter_(platform, &context, &attached);
    LnvResult r;
    if (env == NULL) return LNV_ERR_UNSUPPORTED;
    r = lnv_date_android_jni_(env, context, language, raw);
    lnv_android_jni_leave_(platform, attached);
    return r;
}

#endif /* __ANDROID__ */
