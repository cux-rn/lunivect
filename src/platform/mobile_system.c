/*
 * Lunivect Platform - the system around the one window of a phone or tablet: see mobile_system.h.
 * SPDX-License-Identifier: MIT
 */
#include "mobile_system.h"

#include <math.h>
#include <string.h>

void lnv_mobile_settings_init_(LnvMobileSettings_ *s, const LnvAllocator *allocator)
{
    memset(s, 0, sizeof(*s));
    lnv_strbuf_init(&s->locales, allocator);
}

void lnv_mobile_settings_free_(LnvMobileSettings_ *s)
{
    lnv_strbuf_destroy(&s->locales);
    s->has_locales = s->has_prefs = false;
}

void lnv_mobile_locales_(LnvPlatform *p, LnvMobileSettings_ *s, LnvStrBuf *now, int64_t ns)
{
    const bool other = now->len != s->locales.len || (now->len != 0u && memcmp(now->data, s->locales.data, now->len) != 0);
    if (s->has_locales && other) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_LOCALE_CHANGED;
        ev.timestamp_ns = ns;
        if (lnv_platform_queue_event_(p, &ev, NULL, 0u) != LNV_OK) {           /* it hears of it the next time */
            lnv_strbuf_clear(now);
            return;
        }
    }
    if (other) {
        const LnvStrBuf before = s->locales;
        s->locales = *now;
        *now = before;
    }
    lnv_strbuf_clear(now);
    s->has_locales = true;
}

void lnv_mobile_prefs_(LnvPlatform *p, LnvMobileSettings_ *s, const LnvSystemPrefs *now, int64_t ns)
{
    LNV_UNUSED(ns);
    lnv_system_prefs_emit_if_changed_(p, &s->prefs, &s->has_prefs, now);
}

uint32_t lnv_mobile_turns_(LnvScreenOrientation wanted, uint32_t allowed, uint32_t now)
{
    uint32_t can;
    switch (wanted) {
    case LNV_ORIENTATION_PORTRAIT: return allowed & LNV_MOBILE_UP_;
    case LNV_ORIENTATION_SENSOR_PORTRAIT: return allowed & (LNV_MOBILE_UP_ | LNV_MOBILE_DOWN_);
    case LNV_ORIENTATION_SENSOR_LANDSCAPE: return allowed & (LNV_MOBILE_LEFT_ | LNV_MOBILE_RIGHT_);
    case LNV_ORIENTATION_LANDSCAPE:
        can = allowed & (LNV_MOBILE_LEFT_ | LNV_MOBILE_RIGHT_);
        if ((can & now) != 0u) return can & now;
        return (can & LNV_MOBILE_LEFT_) != 0u ? LNV_MOBILE_LEFT_ : can;
    default: return allowed;
    }
}

bool lnv_mobile_url_(const char *url, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0u;
    if (cap == 0u) return false;
    for (; *url != '\0'; ++url) {
        const unsigned char c = (unsigned char)*url;
        const bool plain = c > 0x20u && c < 0x7Fu && strchr("\"<>\\^`{|}", (int)c) == NULL;
        if (cap - n <= (plain ? 1u : 3u)) return false;
        if (plain) {
            out[n++] = (char)c;
        } else {
            out[n++] = '%';
            out[n++] = hex[c >> 4u];
            out[n++] = hex[c & 15u];
        }
    }
    out[n] = '\0';
    return true;
}

float lnv_mobile_font_scale_(float says)
{
    if (!(says > 0.0f)) return 1.0f;                        /* NAN, too */
    if (says < 0.5f) return 0.5f;
    if (says > 3.0f) return 3.0f;
    return floorf(says * 100.0f + 0.5f) / 100.0f;
}

bool lnv_mobile_ending_(const char **rest, LnvStr *out)
{
    const char *s = *rest;
    while (*s != '\0') {
        const char *end = strchr(s, ';');
        const char *next = end != NULL ? end + 1 : s + strlen(s);
        if (end == NULL) end = next;
        while (s < end && *s == ' ') s += 1;
        while (end > s && end[-1] == ' ') end -= 1;
        if (end - s > 2 && s[0] == '*' && s[1] == '.') s += 2;
        else if (end - s > 1 && s[0] == '.') s += 1;
        if (end > s) {
            out->ptr = s;
            out->len = (size_t)(end - s);
            *rest = next;
            return true;
        }
        s = next;
    }
    *rest = s;
    return false;
}

LnvResult lnv_mobile_save_name_(const char *location, const LnvFileDialogFilter *filters, uint32_t count, LnvStrBuf *out)
{
    LnvStr name = lnv_file_path_name(lnv_str_from_cstr(location != NULL ? location : ""));
    LnvStr ending;
    LnvResult r;
    uint32_t i;
    /* The name in "folder/" is "folder", but that is where to save, not what. */
    if (location != NULL && location[0] != '\0' && (name.len == 0u || name.ptr + name.len != location + strlen(location))) name.len = 0u;
    if (lnv_str_eq(name, lnv_str_from_cstr(".")) || lnv_str_eq(name, lnv_str_from_cstr(".."))) name.len = 0u;
    r = name.len != 0u ? lnv_strbuf_append(out, name) : lnv_strbuf_append_cstr(out, "untitled");
    if (name.len != 0u && lnv_file_path_extension(name).len != 0u) return r;
    for (i = 0; i < count && r == LNV_OK; ++i) {
        const char *rest = filters[i].pattern;
        if (lnv_mobile_ending_(&rest, &ending) && !lnv_str_eq(ending, lnv_str_from_cstr("*"))) {
            r = lnv_strbuf_append_char(out, '.');
            return r == LNV_OK ? lnv_strbuf_append(out, ending) : r;
        }
    }
    return r;
}

LnvResult lnv_mobile_endings_(const LnvFileDialogFilter *filters, uint32_t count, LnvStrBuf *out)
{
    const size_t start = out->len;
    LnvResult r = LNV_OK;
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        const char *rest = filters[i].pattern;
        LnvStr ending;
        while (r == LNV_OK && lnv_mobile_ending_(&rest, &ending)) {
            if (lnv_str_eq(ending, lnv_str_from_cstr("*"))) {
                if (out->len != start) out->data[out->len = start] = '\0';
                return LNV_OK;
            }
            if (out->len != start) r = lnv_strbuf_append_char(out, '\n');
            if (r == LNV_OK) r = lnv_strbuf_append(out, ending);
        }
    }
    return r;
}

bool lnv_mobile_is_uri_(const char *uri)
{
    return strncmp(uri, "content:", 8u) == 0 || strncmp(uri, "file:", 5u) == 0;
}

LnvResult lnv_mobile_clip_types_(LnvClipListBuilder_ *b, LnvStr lines)
{
    bool plain = false, picture = false;
    LnvResult r = LNV_OK;
    size_t at = 0u;
    while (at < lines.len && r == LNV_OK) {
        char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        size_t end = at;
        while (end < lines.len && lines.ptr[end] != '\n') ++end;
        if (end - at <= LNV_CLIPBOARD_MAX_MIME_LEN) {
            memcpy(type, lines.ptr + at, end - at);
            type[end - at] = '\0';
            /* An HTML has its text beside it, and an address is one. */
            if (strncmp(type, "text/", 5u) == 0) plain = true;
            if (strncmp(type, "image/", 6u) == 0) picture = true;
            if (strchr(type, '*') == NULL) r = lnv_platform_clip_list_add_(b, type);
        }
        at = end + 1u;
    }
    if (r == LNV_OK && plain) r = lnv_platform_clip_list_add_(b, "text/plain;charset=utf-8");
    if (r == LNV_OK && plain) r = lnv_platform_clip_list_add_(b, "text/plain");
    if (r == LNV_OK && picture) r = lnv_platform_clip_list_add_(b, "image/bmp");      /* made from the others */
    return r;
}

bool lnv_mobile_dark_(LnvColor8 color)
{
    const uint32_t luma = 2126u * color.r + 7152u * color.g + 722u * color.b;      /* of 10000 * 255 */
    return luma < 10000u * 128u;
}

LnvResult lnv_mobile_android_set_bg_(LnvPlatform *p, const LnvMobileBgJni_ *jni, LnvColor8 color)
{
    static const char fn[] = "lnv_platform_window_set_background";
    const LnvColor8 effective = color.a == 0u ? lnv_color8(0u, 0u, 0u, 255u) : color;
    const uint32_t argb = 0xFF000000u | ((uint32_t)effective.r << 16) | ((uint32_t)effective.g << 8) | effective.b;
    void *mid;
    if (jni == NULL || jni->env == NULL || jni->system_class == NULL || jni->activity == NULL ||
        jni->get_static_method == NULL || jni->call_static_void_i_b == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "%s: org.lunivect.platform.LnvSystem is not in the program", fn);
    }
    mid = jni->get_static_method(jni->env, jni->system_class, "background", "(Landroid/app/Activity;IZ)V");
    if (mid == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "%s: org.lunivect.platform.LnvSystem is not in the program", fn);
    }
    jni->call_static_void_i_b(jni->env, jni->system_class, mid, jni->activity,
                              (int32_t)argb, lnv_mobile_dark_(effective));
    if (jni->threw != NULL && jni->threw(jni->env)) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "%s: Java threw an exception", fn);
    }
    return LNV_OK;
}

bool lnv_mobile_android_first_frame_done_(const LnvMobileFirstFrameJni_ *jni)
{
    void *mid;
    if (jni == NULL || jni->env == NULL || jni->first_frame_class == NULL || jni->activity == NULL ||
        jni->get_static_method == NULL || jni->call_static_void_obj == NULL) {
        return false;
    }
    mid = jni->get_static_method(jni->env, jni->first_frame_class, "done", "(Landroid/app/Activity;)V");
    if (mid == NULL) return false;
    jni->call_static_void_obj(jni->env, jni->first_frame_class, mid, jni->activity);
    if (jni->threw != NULL && jni->threw(jni->env)) return false;
    return true;
}

LnvResult lnv_mobile_save_(const LnvMobileSave_ *steps, void *user)
{
    LnvResult r = steps->replace(user);
    if (r == LNV_OK || r == LNV_ERR_NO_SPACE) return r;       /* without a place for it another way does not help */
    r = steps->keep(user);
    if (r != LNV_OK) return r;
    r = steps->write(user);
    if (r != LNV_OK) (void)steps->restore(user);
    return r;
}

void lnv_mobile_audio_(LnvPlatform *p, LnvMobileAudio_ what, int64_t ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = ns;
    if (what <= LNV_MOBILE_AUDIO_GO_ON_) {
        ev.type = LNV_EVENT_AUDIO_INTERRUPTION;
        ev.u.audio_interruption.phase = what == LNV_MOBILE_AUDIO_TAKEN_ ? LNV_AUDIO_INTERRUPTION_BEGAN : LNV_AUDIO_INTERRUPTION_ENDED;
        ev.u.audio_interruption.should_resume = what == LNV_MOBILE_AUDIO_GO_ON_;
    } else {
        ev.type = LNV_EVENT_AUDIO_ROUTE_CHANGED;
        ev.u.audio_route.reason = what == LNV_MOBILE_AUDIO_UNPLUGGED_ ? LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE
                                : what == LNV_MOBILE_AUDIO_PLUGGED_   ? LNV_AUDIO_ROUTE_NEW_DEVICE_AVAILABLE : LNV_AUDIO_ROUTE_OTHER;
    }
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}
