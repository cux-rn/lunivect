/*
 * Tests: the system around the window of a phone or tablet (T7-IOS-01, RFC-0025 §8.5, §9), on the host backend, so they run everywhere.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "mobile_system.h"

#include <math.h>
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

LNV_TEST_SUITE(mobile_system) = {
    {"mobile.settings", test_settings},
    {"mobile.settings_memory", test_settings_memory},
    {"mobile.turns", test_turns},
    {"mobile.url", test_url},
    {"mobile.font_scale", test_font_scale},
    {"mobile.dark", test_dark},
    {"mobile.save_name", test_save_name},
};
LNV_TEST_SUITE_COUNT(mobile_system);
