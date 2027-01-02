/*
 * Tests: the system around the window of a phone or tablet (T7-IOS-01, RFC-0025 §8.5, §9), on the host backend, so they run everywhere.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "mobile_system.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static uint32_t events_of(LnvPlatform *p, LnvEventType type)
{
    LnvEvent ev;
    uint32_t n = 0u;
    while (lnv_platform_poll_event(p, &ev)) n += ev.type == type ? 1u : 0u;
    return n;
}

static void languages(LnvPlatform *p, LnvMobileSettings_ *s, LnvStrBuf *b, const char *one, const char *two)
{
    lnv_strbuf_clear(b);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(b, one));
    LNV_CHECK_OK(lnv_strbuf_append_char(b, '\0'));
    LNV_CHECK_OK(lnv_strbuf_append_cstr(b, two));
    LNV_CHECK_OK(lnv_strbuf_append_char(b, '\0'));
    lnv_mobile_locales_(p, s, b, 1);
    LNV_CHECK_EQ_U64(b->len, 0u);
}

static void test_settings(void)
{
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvMobileSettings_ s;
    LnvSystemPrefs prefs = lnv_system_prefs_default();
    LnvStrBuf b;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    lnv_mobile_settings_init_(&s, lnv_context_allocator(ctx));
    lnv_strbuf_init(&b, lnv_context_allocator(ctx));

    /* The first time is no change; the same again is none, and the second language counts, too. */
    languages(p, &s, &b, "zh-CN", "en");
    languages(p, &s, &b, "zh-CN", "en");
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_LOCALE_CHANGED), 0u);
    languages(p, &s, &b, "zh-CN", "de");
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_LOCALE_CHANGED), 1u);
    languages(p, &s, &b, "zh-CN", "de");
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_LOCALE_CHANGED), 0u);
    LNV_CHECK_EQ_U64(s.locales.len, 9u);

    prefs.known_mask = LNV_SYS_PREF_REDUCED_MOTION_KNOWN | LNV_SYS_PREF_FONT_SCALE_KNOWN;
    lnv_mobile_prefs_(p, &s, &prefs, 2);
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_SYSTEM_PREFS_CHANGED), 0u);
    prefs.reduced_motion = true;
    lnv_mobile_prefs_(p, &s, &prefs, 3);
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_SYSTEM_PREFS_CHANGED), 1u);
    prefs.font_scale = 1.25f;
    lnv_mobile_prefs_(p, &s, &prefs, 4);
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_SYSTEM_PREFS_CHANGED), 1u);
    lnv_mobile_prefs_(p, &s, &prefs, 5);
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_SYSTEM_PREFS_CHANGED), 0u);

    lnv_strbuf_destroy(&b);
    lnv_mobile_settings_free_(&s);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

/* A change that there was no memory to tell of is told of the next time that the system is asked. */
static void test_settings_memory(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvMobileSettings_ s;
    LnvStrBuf b;
    const char *now = "zh";
    uint32_t i, told = 0u;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    lnv_mobile_settings_init_(&s, lnv_context_allocator(ctx));
    lnv_strbuf_init(&b, lnv_context_allocator(ctx));
    languages(p, &s, &b, "zh", "en");
    languages(p, &s, &b, "de", "en");       /* both buffers have their memory now */
    languages(p, &s, &b, "zh", "en");
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_LOCALE_CHANGED), 2u);

    lnv_tracking_allocator_fail_after(&tr, 0);
    for (i = 0u; i < 100000u; ++i) {        /* until the queue is full */
        now = strcmp(now, "zh") == 0 ? "de" : "zh";
        languages(p, &s, &b, now, "en");
        if (strcmp(s.locales.data, now) != 0) break;
        told += 1u;
    }
    lnv_tracking_allocator_fail_after(&tr, -1);
    LNV_CHECK(i < 100000u);
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_LOCALE_CHANGED), told);
    languages(p, &s, &b, now, "en");
    LNV_CHECK_EQ_U64(events_of(p, LNV_EVENT_LOCALE_CHANGED), 1u);
    LNV_CHECK(strcmp(s.locales.data, now) == 0);

    lnv_strbuf_destroy(&b);
    lnv_mobile_settings_free_(&s);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_turns(void)
{
    const uint32_t up = LNV_MOBILE_UP_, down = LNV_MOBILE_DOWN_, left = LNV_MOBILE_LEFT_, right = LNV_MOBILE_RIGHT_, all = 15u;
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_UNSPECIFIED, up | left, up), up | left);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_PORTRAIT, all, left), up);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_SENSOR_PORTRAIT, all, left), up | down);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_SENSOR_PORTRAIT, up | left | right, left), up);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_SENSOR_LANDSCAPE, all, up), left | right);
    /* One of the two: that it is in, or always the same. */
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_LANDSCAPE, all, right), right);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_LANDSCAPE, all, left), left);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_LANDSCAPE, all, up), left);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_LANDSCAPE, up | right, up), right);
    /* UIKit ends a program that asks for a way it has not listed. */
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_LANDSCAPE, up | down, up), 0u);
    LNV_CHECK_EQ_U64(lnv_mobile_turns_(LNV_ORIENTATION_PORTRAIT, left | right, left), 0u);
}

static void test_url(void)
{
    char out[64];
    LNV_CHECK(lnv_mobile_url_("https://a.b/c?d=e&f=%20#g", out, sizeof(out)) && strcmp(out, "https://a.b/c?d=e&f=%20#g") == 0);
    LNV_CHECK(lnv_mobile_url_("https://a.b/\xE4\xBD\xA0 {x}", out, sizeof(out)) && strcmp(out, "https://a.b/%E4%BD%A0%20%7Bx%7D") == 0);
    LNV_CHECK(lnv_mobile_url_("mailto:a@b.c?subject=\"x\"", out, sizeof(out)) && strcmp(out, "mailto:a@b.c?subject=%22x%22") == 0);
    LNV_CHECK(lnv_mobile_url_("abc", out, 4u) && strcmp(out, "abc") == 0);
    LNV_CHECK(!lnv_mobile_url_("abcd", out, 4u));
    LNV_CHECK(lnv_mobile_url_(" ", out, 4u) && strcmp(out, "%20") == 0);
    LNV_CHECK(!lnv_mobile_url_(" ", out, 3u));
    LNV_CHECK(!lnv_mobile_url_("", out, 0u));
}

static void test_font_scale(void)
{
    LNV_CHECK_NEAR(lnv_mobile_font_scale_(1.0f), 1.0, 0.0);
    LNV_CHECK_NEAR(lnv_mobile_font_scale_(1.2345f), 1.23, 1e-6);
    LNV_CHECK_NEAR(lnv_mobile_font_scale_(5.0f), 3.0, 0.0);
    LNV_CHECK_NEAR(lnv_mobile_font_scale_(0.1f), 0.5, 0.0);
    LNV_CHECK_NEAR(lnv_mobile_font_scale_(0.0f), 1.0, 0.0);
    LNV_CHECK_NEAR(lnv_mobile_font_scale_(NAN), 1.0, 0.0);
    LNV_CHECK_NEAR(lnv_mobile_font_scale_(INFINITY), 3.0, 0.0);
}

static void test_dark(void)
{
    LNV_CHECK(lnv_mobile_dark_(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK(lnv_mobile_dark_(lnv_color8(37u, 99u, 235u, 255u)));
    LNV_CHECK(!lnv_mobile_dark_(lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK(!lnv_mobile_dark_(lnv_color8(250u, 204u, 21u, 255u)));
}

static void test_save_name(void)
{
    static const LnvFileDialogFilter pictures[2] = {{"All", "*"}, {"Pictures", " .png;jpg"}};
    static const LnvFileDialogFilter starred = {"Text", ";; *.txt ;md"};
    static const struct {
        const char *location;
        const LnvFileDialogFilter *filters;
        uint32_t count;
        const char *name;
    } k[] = {
        {"holiday", pictures, 2u, "holiday.png"}, {"C:/x/holiday.jpeg", pictures, 2u, "holiday.jpeg"}, {"/x/y/", pictures, 2u, "untitled.png"},
        {NULL, &starred, 1u, "untitled.txt"},     {"", pictures, 1u, "untitled"},                      {"/x/..", pictures, 1u, "untitled"},
        {"\xe5\x81\x87\xe6\x9c\x9f", &starred, 1u, "\xe5\x81\x87\xe6\x9c\x9f.txt"},
    };
    LnvStrBuf b;
    LnvStr e;
    const char *rest = "png; .jpg ;; *.tar.gz;*;";
    uint32_t i;
    lnv_strbuf_init(&b, lnv_default_allocator());
    for (i = 0; i < LNV_ARRAY_COUNT(k); ++i) {
        lnv_strbuf_clear(&b);
        LNV_CHECK_OK(lnv_mobile_save_name_(k[i].location, k[i].filters, k[i].count, &b));
        if (strcmp(lnv_strbuf_cstr(&b), k[i].name) != 0) lnv_test_failf(__FILE__, __LINE__, "%u: %s, not %s", (unsigned)i, lnv_strbuf_cstr(&b), k[i].name);
    }
    LNV_CHECK(lnv_mobile_ending_(&rest, &e) && lnv_str_eq(e, lnv_str_from_cstr("png")));
    LNV_CHECK(lnv_mobile_ending_(&rest, &e) && lnv_str_eq(e, lnv_str_from_cstr("jpg")));
    LNV_CHECK(lnv_mobile_ending_(&rest, &e) && lnv_str_eq(e, lnv_str_from_cstr("tar.gz")));
    LNV_CHECK(lnv_mobile_ending_(&rest, &e) && lnv_str_eq(e, lnv_str_from_cstr("*")));
    LNV_CHECK(!lnv_mobile_ending_(&rest, &e) && !lnv_mobile_ending_(&rest, &e));
    lnv_strbuf_destroy(&b);
}

static void test_endings(void)
{
    static const LnvFileDialogFilter pictures = {"p", "*.png;*.jpg"}, texts = {"t", "txt; .md"}, any = {"a", "*"}, none = {"n", " ;"};
    const LnvFileDialogFilter k_two[] = {pictures, texts}, k_all[] = {pictures, any, texts};
    LnvStrBuf b;
    lnv_strbuf_init(&b, lnv_default_allocator());
    LNV_CHECK_OK(lnv_mobile_endings_(NULL, 0u, &b));
    LNV_CHECK_OK(lnv_mobile_endings_(&none, 1u, &b));
    LNV_CHECK_EQ_U64(b.len, 0u);
    LNV_CHECK_OK(lnv_mobile_endings_(k_two, 2u, &b));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "png\njpg\ntxt\nmd") == 0);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&b, "|"));     /* what was there stays */
    LNV_CHECK_OK(lnv_mobile_endings_(k_all, 3u, &b));  /* one of them takes any file, so there is nothing to leave out */
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "png\njpg\ntxt\nmd|") == 0);
    lnv_strbuf_destroy(&b);
}

/* What Android says there is on the clipboard, and what of it can be had here. */
static void test_clip_types(void)
{
    static const struct { const char *says, *list; } K[] = {
        {"", ""},
        {"text/plain\n", "text/plain;text/plain;charset=utf-8;"},
        {"text/html\n", "text/html;text/plain;charset=utf-8;text/plain;"},          /* its text is beside it */
        {"text/uri-list\n", "text/uri-list;text/plain;charset=utf-8;text/plain;"},
        {"image/png\napplication/x-own", "image/png;application/x-own;image/bmp;"},
        {"image/*\n*/*\n\nno type\n", "image/bmp;"},
        {"image/bmp\n", "image/bmp;"},
    };
    LnvStrBuf out;
    uint32_t i;
    lnv_strbuf_init(&out, lnv_default_allocator());
    for (i = 0u; i < LNV_ARRAY_COUNT(K); ++i) {
        LnvClipListBuilder_ b;
        size_t at;
        lnv_strbuf_clear(&out);
        lnv_platform_clip_list_init_(&b, &out);
        LNV_CHECK_OK(lnv_mobile_clip_types_(&b, lnv_str_from_cstr(K[i].says)));
        for (at = 0u; at < out.len; ++at) if (out.data[at] == '\0') out.data[at] = ';';
        if (strcmp(lnv_strbuf_cstr(&out), K[i].list) != 0) lnv_test_failf(__FILE__, __LINE__, "%u: %s, not %s", (unsigned)i, lnv_strbuf_cstr(&out), K[i].list);
    }
    {
        char line[600];                                /* longer than any type can be: not a reason to stop */
        LnvClipListBuilder_ b;
        memset(line, 'x', sizeof(line));
        memcpy(line + 588, "\ntext/plain", 12u);
        lnv_strbuf_clear(&out);
        lnv_platform_clip_list_init_(&b, &out);
        LNV_CHECK_OK(lnv_mobile_clip_types_(&b, lnv_str_make(line, sizeof(line) - 1u)));
        LNV_CHECK_EQ_U64(b.count, 2u);
    }
    lnv_strbuf_destroy(&out);
}

/* Where there are paths and addresses, only the addresses are the backend's. */
static uint32_t g_address_asked;
static LnvResult address_open(LnvPlatform *p, const char *uri, uint32_t flags, LnvFilePart_ *out)
{
    LNV_UNUSED(p);
    LNV_UNUSED(flags);
    LNV_UNUSED(uri);
    LNV_UNUSED(out);
    g_address_asked += 1u;
    return LNV_ERR_BUSY;
}
static LnvResult address_name(LnvPlatform *p, const char *uri, LnvStrBuf *out)
{
    LNV_UNUSED(p);
    LNV_UNUSED(uri);
    return lnv_strbuf_append_cstr(out, "holiday.jpg");
}
static LnvResult address_token(LnvPlatform *p, const char *uri, uint32_t flags, LnvStrBuf *out)
{
    LNV_UNUSED(p);
    LNV_UNUSED(flags);
    return lnv_strbuf_append_cstr(out, uri);
}

static void test_addresses(void)
{
    static const char content[] = "content://com.example/7", missing[] = "no-such-folder-here/a.txt";
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformFile *f = NULL;
    const LnvPlatformBackendIface *plain;
    LnvPlatformBackendIface be;
    LnvStrBuf b;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK(lnv_mobile_is_uri_(content) && lnv_mobile_is_uri_("file:///a") && !lnv_mobile_is_uri_("/content:/a") && !lnv_mobile_is_uri_(""));
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(p, content, LNV_PLATFORM_FILE_READ, &f), LNV_ERR_UNSUPPORTED);     /* this one has none */
    plain = p->be;
    be = *plain;
    be.file_open = address_open;
    be.file_name = address_name;
    be.file_token = address_token;
    be.file_paths = true;
    p->be = &be;
    lnv_strbuf_init(&b, lnv_default_allocator());
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(p, content, LNV_PLATFORM_FILE_READ, &f), LNV_ERR_BUSY);
    LNV_CHECK(g_address_asked == 1u && f == NULL);
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(p, missing, LNV_PLATFORM_FILE_READ, &f), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_U64(g_address_asked, 1u);
    LNV_CHECK_OK(lnv_platform_file_display_name(p, missing, &b));
    LNV_CHECK_OK(lnv_strbuf_append_char(&b, '|'));
    LNV_CHECK_OK(lnv_platform_file_display_name(p, content, &b));
    LNV_CHECK_OK(lnv_strbuf_append_char(&b, '|'));
    LNV_CHECK_OK(lnv_platform_file_persist_uri(p, content, LNV_PLATFORM_FILE_READ, &b));
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&b), "a.txt|holiday.jpg|content://com.example/7") == 0);
    be.file_paths = false;                             /* iOS: there is nothing but addresses */
    LNV_CHECK_EQ_INT(lnv_platform_file_open_uri(p, missing, LNV_PLATFORM_FILE_READ, &f), LNV_ERR_BUSY);
    p->be = plain;
    lnv_strbuf_destroy(&b);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

/* What the system says of the sound, as the application hears it; and that everybody else may ask for a kind of sound. */
static void test_audio(void)
{
    static const struct {
        LnvMobileAudio_ says;
        LnvEventType type;
        uint32_t what;                 /* the phase, or the reason */
        bool resume;
    } k[] = {
        {LNV_MOBILE_AUDIO_TAKEN_, LNV_EVENT_AUDIO_INTERRUPTION, LNV_AUDIO_INTERRUPTION_BEGAN, false},
        {LNV_MOBILE_AUDIO_GIVEN_, LNV_EVENT_AUDIO_INTERRUPTION, LNV_AUDIO_INTERRUPTION_ENDED, false},
        {LNV_MOBILE_AUDIO_GO_ON_, LNV_EVENT_AUDIO_INTERRUPTION, LNV_AUDIO_INTERRUPTION_ENDED, true},
        {LNV_MOBILE_AUDIO_UNPLUGGED_, LNV_EVENT_AUDIO_ROUTE_CHANGED, LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE, false},
        {LNV_MOBILE_AUDIO_PLUGGED_, LNV_EVENT_AUDIO_ROUTE_CHANGED, LNV_AUDIO_ROUTE_NEW_DEVICE_AVAILABLE, false},
        {LNV_MOBILE_AUDIO_REROUTED_, LNV_EVENT_AUDIO_ROUTE_CHANGED, LNV_AUDIO_ROUTE_OTHER, false},
    };
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvEvent ev;
    uint32_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    while (lnv_platform_poll_event(p, &ev)) { }
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) {
        lnv_mobile_audio_(p, k[i].says, 5);
        LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
        LNV_CHECK_EQ_U64(ev.type, k[i].type);
        LNV_CHECK_EQ_U64(ev.window_id, 0u);
        LNV_CHECK_EQ_INT(ev.timestamp_ns, 5);
        if (ev.type == LNV_EVENT_AUDIO_INTERRUPTION) {
            LNV_CHECK_EQ_U64(ev.u.audio_interruption.phase, k[i].what);
            LNV_CHECK(ev.u.audio_interruption.should_resume == k[i].resume);
        } else {
            LNV_CHECK_EQ_U64(ev.u.audio_route.reason, k[i].what);
        }
    }
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_AUDIO_INTERRUPTION), "AUDIO_INTERRUPTION") == 0);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_AUDIO_ROUTE_CHANGED), "AUDIO_ROUTE_CHANGED") == 0);
    ev.window_id = 1u;                             /* such an event has no window */
    LNV_CHECK_EQ_INT(lnv_platform_push_event(p, &ev), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_platform_set_audio_session(p, LNV_AUDIO_SESSION_PLAYBACK));
    LNV_CHECK_OK(lnv_platform_set_audio_session(p, LNV_AUDIO_SESSION_RECORD));
    LNV_CHECK_EQ_INT(lnv_platform_set_audio_session(p, LNV_AUDIO_SESSION_RECORD + 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_set_audio_session(NULL, LNV_AUDIO_SESSION_AMBIENT), LNV_ERR_INVALID_ARGUMENT);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

/* A disk with one file on it, and one aside. */
typedef struct Disk_ {
    char file[32], aside[32], did[8];
    LnvResult replace, keep;
    size_t room;                       /* write stops after so many bytes */
} Disk_;

static LnvResult disk_replace(void *user)
{
    Disk_ *d = (Disk_ *)user;
    strcat(d->did, "r");
    if (d->replace == LNV_OK) memcpy(d->file, "new text", 9u);
    return d->replace;
}
static LnvResult disk_keep(void *user)
{
    Disk_ *d = (Disk_ *)user;
    strcat(d->did, "k");
    if (d->keep == LNV_OK) memcpy(d->aside, d->file, sizeof(d->file));
    return d->keep;
}
static LnvResult disk_write(void *user)
{
    Disk_ *d = (Disk_ *)user;
    const size_t n = d->room < 9u ? d->room : 9u;
    strcat(d->did, "w");
    memcpy(d->file, "new text", n);
    return n == 9u ? LNV_OK : LNV_ERR_NO_SPACE;
}
static LnvResult disk_restore(void *user)
{
    Disk_ *d = (Disk_ *)user;
    strcat(d->did, "b");
    memcpy(d->file, d->aside, sizeof(d->file));
    return LNV_OK;
}

static void test_save(void)
{
    static const LnvMobileSave_ steps = {disk_replace, disk_keep, disk_write, disk_restore};
    static const struct { LnvResult replace, keep; size_t room; LnvResult result; const char *did, *file; } K[] = {
        {LNV_OK, LNV_OK, 99u, LNV_OK, "r", "new text"},
        {LNV_ERR_ACCESS_DENIED, LNV_OK, 99u, LNV_OK, "rkw", "new text"},               /* not in this place: over the old one */
        {LNV_ERR_UNSUPPORTED, LNV_OK, 99u, LNV_OK, "rkw", "new text"},
        {LNV_ERR_ACCESS_DENIED, LNV_OK, 4u, LNV_ERR_NO_SPACE, "rkwb", "the old one"},  /* half way */
        {LNV_ERR_ACCESS_DENIED, LNV_ERR_NO_SPACE, 99u, LNV_ERR_NO_SPACE, "rk", "the old one"},     /* never without a copy */
        {LNV_ERR_NO_SPACE, LNV_OK, 99u, LNV_ERR_NO_SPACE, "r", "the old one"},
        {LNV_ERR_IO, LNV_OK, 99u, LNV_OK, "rkw", "new text"},                          /* what folders of other programs and of the net say */
        {LNV_ERR_IO, LNV_ERR_ACCESS_DENIED, 99u, LNV_ERR_ACCESS_DENIED, "rk", "the old one"},      /* the later of the two reasons */
        {LNV_ERR_NOT_FOUND, LNV_OK, 4u, LNV_ERR_NO_SPACE, "rkwb", "the old one"},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(K); ++i) {
        Disk_ d;
        LnvResult r;
        memset(&d, 0, sizeof(d));
        memcpy(d.file, "the old one", 12u);
        d.replace = K[i].replace;
        d.keep = K[i].keep;
        d.room = K[i].room;
        r = lnv_mobile_save_(&steps, &d);
        if (r != K[i].result || strcmp(d.did, K[i].did) != 0 || strcmp(d.file, K[i].file) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "case %u: %s, did \"%s\", the file is \"%s\"", (unsigned)i, lnv_result_name(r), d.did, d.file);
        }
    }
}

/* Fake JNI harness for Android LnvSystem.background(Activity, int, boolean) (KI-301). */
typedef struct FakeAndroidBgJni_ {
    int dummy_cls;
    int dummy_act;
    int dummy_mid;
    bool has_system;
    bool has_method;
    bool throw_exc;
    uint32_t calls;
    void *last_act;
    int32_t last_argb;
    bool last_dark;
    char last_name[32];
    char last_sig[64];
} FakeAndroidBgJni_;

static void *fake_and_get_mid_(void *env, void *cls, const char *name, const char *sig)
{
    FakeAndroidBgJni_ *f = (FakeAndroidBgJni_ *)env;
    if (cls != &f->dummy_cls) return NULL;
    (void)snprintf(f->last_name, sizeof(f->last_name), "%s", name);
    (void)snprintf(f->last_sig, sizeof(f->last_sig), "%s", sig);
    return f->has_method ? &f->dummy_mid : NULL;
}

static void fake_and_call_bg_(void *env, void *cls, void *mid, void *activity, int32_t argb, bool dark)
{
    FakeAndroidBgJni_ *f = (FakeAndroidBgJni_ *)env;
    if (cls != &f->dummy_cls || mid != &f->dummy_mid) return;
    f->calls++;
    f->last_act = activity;
    f->last_argb = argb;
    f->last_dark = dark;
}

static bool fake_and_threw_(void *env)
{
    FakeAndroidBgJni_ *f = (FakeAndroidBgJni_ *)env;
    bool t = f->throw_exc;
    f->throw_exc = false;
    return t;
}

static FakeAndroidBgJni_ *g_fake_and_bg_;

static void fake_and_caps_ex_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    LNV_UNUSED(p);
    out->window_background = g_fake_and_bg_ != NULL && g_fake_and_bg_->has_system;
}

static LnvResult fake_and_set_bg_(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color)
{
    LnvMobileBgJni_ jni;
    LNV_UNUSED(w);
    memset(&jni, 0, sizeof(jni));
    if (g_fake_and_bg_ != NULL && g_fake_and_bg_->has_system) {
        jni.env = g_fake_and_bg_;
        jni.system_class = &g_fake_and_bg_->dummy_cls;
        jni.activity = &g_fake_and_bg_->dummy_act;
        jni.get_static_method = fake_and_get_mid_;
        jni.call_static_void_i_b = fake_and_call_bg_;
        jni.threw = fake_and_threw_;
    }
    return lnv_mobile_android_set_bg_(p, &jni, color);
}

static LnvResult fake_and_win_create_(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    if (desc->background.a != 0u && g_fake_and_bg_ != NULL && g_fake_and_bg_->has_system) {
        (void)fake_and_set_bg_(p, w, desc->background);
    }
    return LNV_OK;
}

static void fake_and_win_destroy_(LnvPlatform *p, LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
}

static void test_android_window_background(void)
{
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *w = NULL;
    LnvPlatformCapsEx cx;
    const LnvPlatformBackendIface *plain;
    LnvPlatformBackendIface be;
    FakeAndroidBgJni_ jni;

    memset(&jni, 0, sizeof(jni));
    jni.has_system = true;
    jni.has_method = true;
    g_fake_and_bg_ = &jni;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    plain = p->be;
    be = *plain;
    be.caps_ex = fake_and_caps_ex_;
    be.window_create = fake_and_win_create_;
    be.window_destroy = fake_and_win_destroy_;
    be.window_set_background = fake_and_set_bg_;
    p->be = &be;

    /* 1. Capability reflects LnvSystem presence. */
    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(cx.window_background);

    /* 2. Descriptor background applies on create (dark red -> opaque ARGB + dark=true). */
    wd = lnv_platform_window_desc_default();
    wd.background = lnv_color8(200u, 30u, 40u, 255u);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_CHECK_EQ_U64(jni.calls, 1u);
    LNV_CHECK(jni.last_act == &jni.dummy_act);
    LNV_CHECK_EQ_U64((uint32_t)jni.last_argb, 0xFFC81E28u);
    LNV_CHECK(jni.last_dark);
    LNV_CHECK(strcmp(jni.last_name, "background") == 0);
    LNV_CHECK(strcmp(jni.last_sig, "(Landroid/app/Activity;IZ)V") == 0);

    /* 3. Non-zero alpha is treated as opaque; light background sets dark=false. */
    LNV_CHECK_OK(lnv_platform_window_set_background(w, lnv_color8(246u, 247u, 249u, 128u)));
    LNV_CHECK_EQ_U64(jni.calls, 2u);
    LNV_CHECK_EQ_U64((uint32_t)jni.last_argb, 0xFFF6F7F9u);
    LNV_CHECK(!jni.last_dark);

    /* 4. a == 0 removes colour -> resets to opaque black (0xFF000000, dark=true), ignoring RGB. */
    LNV_CHECK_OK(lnv_platform_window_set_background(w, lnv_color8(200u, 200u, 200u, 0u)));
    LNV_CHECK_EQ_U64(jni.calls, 3u);
    LNV_CHECK_EQ_U64((uint32_t)jni.last_argb, 0xFF000000u);
    LNV_CHECK(jni.last_dark);

    /* 5. Java exception maps to LNV_ERR_IO. */
    jni.throw_exc = true;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(w, lnv_color8(10u, 20u, 30u, 255u)), LNV_ERR_IO);

    /* 6. Missing method or missing LnvSystem class maps to LNV_ERR_UNSUPPORTED. */
    jni.has_method = false;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(w, lnv_color8(10u, 20u, 30u, 255u)), LNV_ERR_UNSUPPORTED);
    jni.has_method = true;
    jni.has_system = false;
    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.window_background);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(w, lnv_color8(10u, 20u, 30u, 255u)), LNV_ERR_UNSUPPORTED);
    lnv_platform_window_destroy(w);

    /* 7. Default (a == 0) and legacy short descriptors do not invoke LnvSystem.background on create. */
    jni.has_system = true;
    jni.calls = 0u;
    wd = lnv_platform_window_desc_default();
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_CHECK_EQ_U64(jni.calls, 0u);
    lnv_platform_window_destroy(w);

    wd.background = lnv_color8(200u, 30u, 40u, 255u);
    wd.size = (uint32_t)offsetof(LnvPlatformWindowDesc, background);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_CHECK_EQ_U64(jni.calls, 0u);
    lnv_platform_window_destroy(w);

    p->be = plain;
    g_fake_and_bg_ = NULL;
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

typedef struct FakeFirstFrameJni_ {
    int dummy_cls;
    int dummy_mid;
    int dummy_act;
    bool has_method;
    bool throw_exc;
    uint32_t calls;
    void *last_act;
    char last_name[32];
    char last_sig[64];
} FakeFirstFrameJni_;

static void *fake_ff_get_mid_(void *env, void *cls, const char *name, const char *sig)
{
    FakeFirstFrameJni_ *f = (FakeFirstFrameJni_ *)env;
    if (cls != &f->dummy_cls) return NULL;
    (void)snprintf(f->last_name, sizeof(f->last_name), "%s", name);
    (void)snprintf(f->last_sig, sizeof(f->last_sig), "%s", sig);
    return f->has_method ? &f->dummy_mid : NULL;
}

static void fake_ff_call_(void *env, void *cls, void *mid, void *activity)
{
    FakeFirstFrameJni_ *f = (FakeFirstFrameJni_ *)env;
    if (cls != &f->dummy_cls || mid != &f->dummy_mid) return;
    f->calls++;
    f->last_act = activity;
}

static bool fake_ff_threw_(void *env)
{
    FakeFirstFrameJni_ *f = (FakeFirstFrameJni_ *)env;
    bool t = f->throw_exc;
    f->throw_exc = false;
    return t;
}

static void test_android_first_frame(void)
{
    FakeFirstFrameJni_ f;
    LnvMobileFirstFrameJni_ jni;

    memset(&f, 0, sizeof(f));
    f.has_method = true;
    memset(&jni, 0, sizeof(jni));
    jni.env = &f;
    jni.first_frame_class = &f.dummy_cls;
    jni.activity = &f.dummy_act;
    jni.get_static_method = fake_ff_get_mid_;
    jni.call_static_void_obj = fake_ff_call_;
    jni.threw = fake_ff_threw_;

    /* 1. Invokes LnvFirstFrame.done(Activity) with exact JNI signature. */
    LNV_CHECK(lnv_mobile_android_first_frame_done_(&jni));
    LNV_CHECK_EQ_U64(f.calls, 1u);
    LNV_CHECK(f.last_act == &f.dummy_act);
    LNV_CHECK(strcmp(f.last_name, "done") == 0);
    LNV_CHECK(strcmp(f.last_sig, "(Landroid/app/Activity;)V") == 0);

    /* 2. Java exception returns false without crashing. */
    f.throw_exc = true;
    LNV_CHECK(!lnv_mobile_android_first_frame_done_(&jni));
    LNV_CHECK_EQ_U64(f.calls, 2u);

    /* 3. Missing method, missing class, missing activity, or NULL jni returns false. */
    f.has_method = false;
    LNV_CHECK(!lnv_mobile_android_first_frame_done_(&jni));
    LNV_CHECK_EQ_U64(f.calls, 2u);
    f.has_method = true;

    jni.first_frame_class = NULL;
    LNV_CHECK(!lnv_mobile_android_first_frame_done_(&jni));
    jni.first_frame_class = &f.dummy_cls;
    jni.activity = NULL;
    LNV_CHECK(!lnv_mobile_android_first_frame_done_(&jni));
    LNV_CHECK(!lnv_mobile_android_first_frame_done_(NULL));
}

LNV_TEST_SUITE(mobile_system) = {
    {"mobile.settings", test_settings},
    {"mobile.settings_memory", test_settings_memory},
    {"mobile.turns", test_turns},
    {"mobile.url", test_url},
    {"mobile.font_scale", test_font_scale},
    {"mobile.dark", test_dark},
    {"mobile.save_name", test_save_name},
    {"mobile.endings", test_endings},
    {"mobile.clip_types", test_clip_types},
    {"mobile.addresses", test_addresses},
    {"mobile.audio", test_audio},
    {"mobile.save", test_save},
    {"mobile.android_window_background", test_android_window_background},
    {"mobile.android_first_frame", test_android_first_frame},
};
LNV_TEST_SUITE_COUNT(mobile_system);
