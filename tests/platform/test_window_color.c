/*
 * Lunivect Platform - tests: what the display of a window can show (RFC-0055 sections 5 and 10.1).
 * SPDX-License-Identifier: MIT
 *
 * Nothing here opens a window, asks the system or changes one of its settings: the backend is the host one with functions of its
 * own in its table, and the calls to Windows go to a made-up desk with up to three screens.
 */
#include "lnv_test.h"

#include "platform_internal.h"
#include "window_color_android.h"
#include "window_color_apple.h"
#include "window_color_wayland.h"
#if defined(_WIN32) && defined(LNV_TEST_PLATFORM_SDL3)
#  include "window_color_win32.h"
#endif

#include <math.h>
#include <string.h>

/* ==== The public functions ==================================================================== */

static struct {
    LnvWindowDisplayColor now;
    uint32_t asked, asked_all;
    uint32_t headroom_calls;
    bool headroom;
    LnvResult headroom_result;
} wc_;

static void wc_ask_(LnvPlatform *p, LnvPlatformWindow *w, bool all, LnvWindowDisplayColor *out)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_CHECK(out->kind == LNV_DISPLAY_COLOR_UNKNOWN);
    wc_.asked++;
    if (all) wc_.asked_all++;
    *out = wc_.now;
}

static LnvResult wc_headroom_(LnvPlatform *p, LnvPlatformWindow *w, bool wanted)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    wc_.headroom_calls++;
    wc_.headroom = wanted;
    return wc_.headroom_result;
}

static LnvWindowDisplayColor wc_make_(LnvDisplayColor kind, float white, float nits, float headroom, float max_headroom)
{
    LnvWindowDisplayColor c = lnv_window_display_color_init();
    c.kind = kind;
    c.white = white;
    c.white_nits = nits;
    c.headroom = headroom;
    c.max_headroom = max_headroom;
    return c;
}

/* Events of the kind in question that are in the queue. */
static uint32_t wc_events_(LnvPlatform *p, uint32_t window_id)
{
    LnvEvent ev;
    uint32_t n = 0u;
    while (lnv_platform_poll_event(p, &ev)) {
        if (ev.type != LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED) continue;
        LNV_CHECK_EQ_U64(ev.window_id, window_id);
        n++;
    }
    return n;
}

static void test_color_window(void)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL, *p2 = NULL;
    LnvPlatformWindow *w = NULL, *w2 = NULL;
    LnvPlatformBackendIface be;
    const LnvPlatformBackendIface *host;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvWindowDisplayColor c = lnv_window_display_color_init();
    uint32_t id;

    LNV_CHECK(c.size == sizeof(c) && c.kind == LNV_DISPLAY_COLOR_SRGB && c.white == 1.0f && c.white_nits == 0.0f && c.headroom == 1.0f &&
              c.max_headroom == 1.0f);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p2) == LNV_OK);
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x5001u;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    wd.host_surface.window = (void *)(uintptr_t)0x5002u;
    LNV_REQUIRE(lnv_platform_window_create(p2, &wd, &w2) == LNV_OK);
    id = lnv_platform_window_id(w);

    /* A system that does not say. */
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.window_display_color);
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    LNV_CHECK(c.kind == LNV_DISPLAY_COLOR_UNKNOWN && c.white == 1.0f && c.headroom == 1.0f && c.size == sizeof(c));
    LNV_CHECK_OK(lnv_platform_window_request_headroom(p, w, true));

    LNV_CHECK_EQ_INT(lnv_platform_window_display_color(NULL, w, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_display_color(p, NULL, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_display_color(p, w, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_display_color(p, w2, &c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_request_headroom(p, w2, true), LNV_ERR_INVALID_ARGUMENT);
    c.size = 2u;
    LNV_CHECK_EQ_INT(lnv_platform_window_display_color(p, w, &c), LNV_ERR_INVALID_ARGUMENT);

    /* One that does. Nobody has asked for this window: it is not watched. */
    host = p2->be;
    be = *host;
    be.window_display_color = wc_ask_;
    be.window_request_headroom = wc_headroom_;
    p2->be = &be;
    memset(&wc_, 0, sizeof(wc_));
    LNV_CHECK(w2->display_color_changed == NULL);
    wc_.now = wc_make_(LNV_DISPLAY_COLOR_WIDE, 1.0f, 0.0f, 3.0f, 4.0f);
    c = lnv_window_display_color_init();
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK(c.kind == LNV_DISPLAY_COLOR_WIDE && c.headroom == 1.0f && c.max_headroom == 1.0f);   /* no headroom but on HDR */
    LNV_CHECK(wc_.asked == 1u && wc_.asked_all == 1u);
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK_EQ_U64(wc_.asked, 1u);                                                               /* remembered */
    w2->display_color_ns -= 5000000000ll;
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK_EQ_U64(wc_.asked, 1u);                                                               /* nothing can change without a message */
    LNV_CHECK_EQ_U64(wc_events_(p2, lnv_platform_window_id(w2)), 0u);

    /* Something happens, but nothing is different; then HDR is switched on. */
    LNV_REQUIRE(w2->display_color_changed != NULL);
    w2->display_color_changed(p2, w2);
    LNV_CHECK_EQ_U64(wc_events_(p2, lnv_platform_window_id(w2)), 0u);
    wc_.now = wc_make_(LNV_DISPLAY_COLOR_HDR, 2.5f, 200.0f, 4.0f, 5.0f);
    w2->display_color_changed(p2, w2);
    LNV_CHECK_EQ_U64(wc_events_(p2, lnv_platform_window_id(w2)), 1u);
    wc_.asked = wc_.asked_all = 0u;
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK(c.kind == LNV_DISPLAY_COLOR_HDR && c.white == 2.5f && c.white_nits == 200.0f && c.headroom == 4.0f && c.max_headroom == 5.0f);
    LNV_CHECK_EQ_U64(wc_.asked, 0u);

    /* The brightness of ordinary windows: seen by asking, once a second, and then there is no event. */
    wc_.now = wc_make_(LNV_DISPLAY_COLOR_HDR, 3.0f, 240.0f, 3.0f, 3.0f);
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK(c.white == 2.5f && wc_.asked == 0u);
    w2->display_color_ns -= 1000000000ll;
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK(c.white == 3.0f && c.headroom == 3.0f);
    LNV_CHECK(wc_.asked == 1u && wc_.asked_all == 0u);
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK_EQ_U64(wc_.asked, 1u);
    LNV_CHECK_EQ_U64(wc_events_(p2, lnv_platform_window_id(w2)), 0u);

    /* Nonsense does not get through. */
    wc_.now = wc_make_(9u, 0.0f, -1.0f, 0.5f, 0.1f);
    w2->display_color_changed(p2, w2);
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK(c.kind == LNV_DISPLAY_COLOR_UNKNOWN && c.white == 1.0f && c.white_nits == 0.0f && c.headroom == 1.0f && c.max_headroom == 1.0f);
    wc_.now = wc_make_(LNV_DISPLAY_COLOR_HDR, NAN, NAN, NAN, INFINITY);
    w2->display_color_changed(p2, w2);
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK(c.kind == LNV_DISPLAY_COLOR_HDR && c.white == 1.0f && c.white_nits == 0.0f && c.headroom == 1.0f && c.max_headroom <= 1.0e4f);

    /* An older caller gets what it knows. */
    memset(&c, 0xAB, sizeof(c));
    c.size = (uint32_t)offsetof(LnvWindowDisplayColor, white_nits);
    LNV_CHECK_OK(lnv_platform_window_display_color(p2, w2, &c));
    LNV_CHECK(c.size == offsetof(LnvWindowDisplayColor, white_nits) && c.white == 1.0f);
    {
        unsigned char tail[sizeof(float)];
        memcpy(tail, &c.white_nits, sizeof(tail));
        LNV_CHECK(tail[0] == 0xABu && tail[3] == 0xABu);
    }

    LNV_CHECK_OK(lnv_platform_window_request_headroom(p2, w2, true));
    LNV_CHECK(wc_.headroom_calls == 1u && wc_.headroom);
    wc_.headroom_result = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_window_request_headroom(p2, w2, false), LNV_ERR_IO);
    LNV_CHECK(!wc_.headroom);

    LNV_CHECK_EQ_U64(wc_events_(p, id), 0u);
    p2->be = host;
    lnv_platform_window_destroy(w2);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p2);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

/* ==== The calls to Windows ==================================================================== */

/* ==== A system that moves the headroom by itself (RFC-0055 section 10.2) ======================= */

static void wc_live_(float headroom) { wc_.now = wc_make_(LNV_DISPLAY_COLOR_HDR, 1.0f, 0.0f, headroom, 16.0f); }

static void test_color_live(void)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvWindowDisplayColor c = lnv_window_display_color_init();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformBackendIface be;
    uint32_t id, i, events;
    int64_t t, next;
    float told;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x5003u;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    id = lnv_platform_window_id(w);
    memset(&wc_, 0, sizeof(wc_));
    be = *p->be;
    be.window_display_color = wc_ask_;
    be.display_color_live = true;
    p->be = &be;

    /* Nobody has asked: nothing is there that could ask the system. */
    LNV_CHECK(w->display_color_changed == NULL && w->display_color_look == NULL);
    LNV_CHECK_OK(lnv_platform_window_request_headroom(p, w, true));
    LNV_CHECK_EQ_U64(wc_.asked, 0u);
    LNV_CHECK_OK(lnv_platform_window_request_headroom(p, w, false));

    /* Every question asks, and has the newest answer, however small the step was. */
    wc_live_(1.0f);
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    LNV_CHECK(c.kind == LNV_DISPLAY_COLOR_HDR && c.headroom == 1.0f && c.max_headroom == 16.0f);
    wc_live_(1.01f);
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    LNV_CHECK(c.headroom == 1.01f && wc_.asked == 2u);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 0u);

    /* A message of the system: only a step that is seen is told. Many small ones are one of those in the end. */
    LNV_REQUIRE(w->display_color_changed != NULL && w->display_color_look != NULL);
    told = 1.01f;
    events = 0u;
    for (i = 0u; i <= 200u; ++i) {
        const float now = 1.01f + 0.01f * (float)i;                              /* up to 3.01 */
        wc_live_(now);
        w->display_color_changed(p, w);
        if (wc_events_(p, id) != 0u) {
            LNV_CHECK(now > told * 1.05f);
            told = now;
            events++;
        } else {
            LNV_CHECK(now <= told * 1.0501f);
        }
    }
    LNV_CHECK(events >= 18u && events <= 23u);                                   /* ln(3.01 / 1.01) / ln(1.05) = 22.4 */
    wc_live_(1.0f);                                                              /* and down */
    w->display_color_changed(p, w);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 1u);
    wc_.now.max_headroom = 15.5f;
    w->display_color_changed(p, w);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 0u);
    wc_.now.max_headroom = 8.0f;
    w->display_color_changed(p, w);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 1u);
    wc_.now.kind = LNV_DISPLAY_COLOR_WIDE;                                       /* every other value is told as it is */
    w->display_color_changed(p, w);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 1u);
    wc_live_(1.0f);
    wc_.now.white = 1.001f;
    w->display_color_changed(p, w);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 1u);

    /* iOS has no message, so the backend looks: not for a window without light, not while the window asks by itself, four times a second
     * after something has moved, and once a second later. */
    wc_live_(1.0f);
    w->display_color_changed(p, w);
    (void)wc_events_(p, id);
    t = lnv_time_now_ns();
    LNV_CHECK(w->display_color_look(p, w, t + 3600000000000ll) == INT64_MAX);
    LNV_CHECK_OK(lnv_platform_window_request_headroom(p, w, true));
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    wc_.asked = 0u;
    next = w->display_color_look(p, w, w->display_color_ns);
    LNV_CHECK(next == w->display_color_ns + 250000000ll && wc_.asked == 0u);
    wc_live_(2.0f);
    LNV_CHECK(w->display_color_look(p, w, next - 1) == next && wc_.asked == 0u);
    next = w->display_color_look(p, w, next);
    LNV_CHECK(wc_.asked == 1u && next == w->display_color_ns + 250000000ll);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 1u);
    w->display_color_moved_ns -= 2000000000ll;                                   /* it has stood still for two seconds */
    next = w->display_color_look(p, w, w->display_color_ns);
    LNV_CHECK(next == w->display_color_ns + 1000000000ll && wc_.asked == 1u);
    next = w->display_color_look(p, w, next);
    LNV_CHECK(wc_.asked == 2u && next == w->display_color_ns + 1000000000ll);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 0u);
    wc_live_(3.0f);                                                              /* somebody has changed the brightness */
    next = w->display_color_look(p, w, next);
    LNV_CHECK(next == w->display_color_ns + 250000000ll);
    LNV_CHECK_EQ_U64(wc_events_(p, id), 1u);
    LNV_CHECK_OK(lnv_platform_window_request_headroom(p, w, false));
    LNV_CHECK(w->display_color_look(p, w, next + 3600000000000ll) == INT64_MAX);

    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

static void test_color_apple(void)
{
    static const struct { LnvAppleScreen_ screen; LnvDisplayColor kind; float headroom, max_headroom; } k[] = {
        {{false, 1.0f, 1.0f}, LNV_DISPLAY_COLOR_SRGB, 1.0f, 1.0f},     /* an ordinary monitor, or a system that does not say */
        {{true, 1.0f, 1.0f}, LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f},
        {{true, 1.0f, 16.0f}, LNV_DISPLAY_COLOR_HDR, 1.0f, 16.0f},     /* nobody has asked for light yet */
        {{true, 3.2f, 16.0f}, LNV_DISPLAY_COLOR_HDR, 3.2f, 16.0f},
        {{false, 1.5f, 2.0f}, LNV_DISPLAY_COLOR_HDR, 1.5f, 2.0f},
        {{true, 2.5f, 2.0f}, LNV_DISPLAY_COLOR_HDR, 2.5f, 2.5f},       /* more than there can be: it is there */
        {{false, 0.0f, 0.0f}, LNV_DISPLAY_COLOR_SRGB, 0.0f, 0.0f},     /* window_color.c makes 1 of these */
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) {
        LnvWindowDisplayColor c;
        memset(&c, 0xAB, sizeof(c));
        lnv_apple_display_color_(&k[i].screen, &c);
        if (c.size != sizeof(c) || c.kind != k[i].kind || c.headroom != k[i].headroom || c.max_headroom != k[i].max_headroom || c.white != 1.0f ||
            c.white_nits != 0.0f) {
            lnv_test_failf(__FILE__, __LINE__, "row %u: kind %u, %f of %f", (unsigned)i, (unsigned)c.kind, (double)c.headroom, (double)c.max_headroom);
        }
    }
}

static void test_color_android(void)
{
    static const struct { LnvAndroidScreen_ screen; LnvDisplayColor kind; float headroom, max_headroom; } k[] = {
        {{false, false, 1.0f, 0.0f}, LNV_DISPLAY_COLOR_SRGB, 1.0f, 1.0f},
        {{true, false, 1.0f, 0.0f}, LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f},     /* Android 8 to 14 */
        {{true, true, 1.0f, 0.0f}, LNV_DISPLAY_COLOR_HDR, 1.0f, 1.0f},       /* 15 does not say how much there can be */
        {{true, true, 2.5f, 0.0f}, LNV_DISPLAY_COLOR_HDR, 2.5f, 2.5f},
        {{true, true, 1.0f, 6.0f}, LNV_DISPLAY_COLOR_HDR, 1.0f, 6.0f},
        {{true, true, 7.0f, 6.0f}, LNV_DISPLAY_COLOR_HDR, 7.0f, 7.0f},
        {{true, true, 1.0f, 1.0f}, LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f},      /* it says, but it has none */
        {{false, true, 1.0f, 1.0f}, LNV_DISPLAY_COLOR_SRGB, 1.0f, 1.0f},
        {{true, false, 3.0f, 6.0f}, LNV_DISPLAY_COLOR_WIDE, 1.0f, 1.0f},     /* no window can ask for it */
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) {
        LnvWindowDisplayColor c;
        memset(&c, 0xAB, sizeof(c));
        lnv_android_display_color_(&k[i].screen, &c);
        if (c.size != sizeof(c) || c.kind != k[i].kind || c.headroom != k[i].headroom || c.max_headroom != k[i].max_headroom || c.white != 1.0f ||
            c.white_nits != 0.0f) {
            lnv_test_failf(__FILE__, __LINE__, "row %u: kind %u, %f of %f", (unsigned)i, (unsigned)c.kind, (double)c.headroom, (double)c.max_headroom);
        }
    }
}

#if defined(_WIN32) && defined(LNV_TEST_PLATFORM_SDL3)

/* A screen: `gdi` is the number in "\\.\DISPLAY1", the same for screens that show the same picture. */
typedef struct WcScreen_ {
    uint32_t gdi;
    uint32_t mode;       /* type 15 */
    uint32_t bits;       /* type 9 */
    uint32_t white;      /* type 11 */
    float nits;
} WcScreen_;

static struct {
    WcScreen_ screens[3];
    uint32_t count;
    uint32_t window_on;     /* the GDI number; 0: on none */
    bool has_mode, has_advanced, has_white;
    uint32_t nits_asked;
} ws_;

static void *const ws_window_ = (void *)(uintptr_t)0x77u;

static void ws_name_(uint16_t name[32], uint32_t gdi, uint16_t rest)
{
    static const char base[] = "\\\\.\\DISPLAY";
    uint32_t i, k = 0u;
    for (i = 0; base[i] != '\0'; ++i) name[k++] = (uint16_t)base[i];
    name[k++] = (uint16_t)('0' + gdi);
    name[k++] = 0u;
    while (k < 32u) name[k++] = rest;   /* the system leaves something behind the end */
}

static bool ws_monitor_(void *hwnd, uint16_t name[32])
{
    LNV_CHECK(hwnd == ws_window_);
    if (ws_.window_on == 0u) return false;
    ws_name_(name, ws_.window_on, 0u);
    return true;
}

static uint32_t ws_paths_(LnvWin32ColorPath_ *out, uint32_t capacity)
{
    uint32_t i;
    LNV_CHECK(capacity >= 3u);
    for (i = 0; i < ws_.count; ++i) {
        out[i].adapter = 0x1234500000001ull;
        out[i].source = ws_.screens[i].gdi - 1u;
        out[i].target = 100u + i;
    }
    return ws_.count;
}

static const WcScreen_ *ws_at_(const LnvWin32ColorPath_ *path)
{
    LNV_CHECK(path->adapter == 0x1234500000001ull && path->target >= 100u && path->target < 100u + ws_.count);
    return &ws_.screens[path->target - 100u];
}

static bool ws_source_name_(const LnvWin32ColorPath_ *path, uint16_t name[32])
{
    ws_name_(name, path->source + 1u, 0x7777u);
    return true;
}

static bool ws_color_mode_(const LnvWin32ColorPath_ *path, uint32_t *out)
{
    *out = ws_at_(path)->mode;
    return ws_.has_mode;
}

static bool ws_advanced_(const LnvWin32ColorPath_ *path, uint32_t *out)
{
    *out = ws_at_(path)->bits;
    return ws_.has_advanced;
}

static bool ws_white_(const LnvWin32ColorPath_ *path, uint32_t *out)
{
    *out = ws_at_(path)->white;
    return ws_.has_white;
}

static float ws_nits_(const uint16_t name[32])
{
    uint32_t i;
    ws_.nits_asked++;
    for (i = 0; i < ws_.count; ++i) {
        if (name[11] == (uint16_t)('0' + ws_.screens[i].gdi)) return ws_.screens[i].nits;
    }
    return 0.0f;
}

static const LnvWin32ColorSystem_ ws_system_ = {ws_monitor_,  ws_paths_, ws_source_name_, ws_color_mode_,
                                                ws_advanced_, ws_white_, ws_nits_};

static void ws_expect_(int line, LnvDisplayColor kind, float white, float nits, float headroom)
{
    LnvWindowDisplayColor c;
    float max_nits = 0.0f;
    memset(&c, 0xAB, sizeof(c));
    lnv_win32_display_color_(ws_window_, &max_nits, &c);
    if (c.kind != kind || fabsf(c.white - white) > 1e-5f || fabsf(c.white_nits - nits) > 1e-3f || fabsf(c.headroom - headroom) > 1e-4f ||
        c.max_headroom != c.headroom || c.size != sizeof(c)) {
        lnv_test_failf(__FILE__, line, "kind %u white %f nits %f headroom %f", (unsigned)c.kind, (double)c.white, (double)c.white_nits,
                       (double)c.headroom);
    }
}

#define WC_EXPECT_(kind, white, nits, headroom) ws_expect_(__LINE__, LNV_DISPLAY_COLOR_##kind, white, nits, headroom)

static void test_color_windows(void)
{
    LnvWindowDisplayColor c;
    float max_nits;
    memset(&ws_, 0, sizeof(ws_));
    lnv_win32_color_use_for_test_(&ws_system_);
    ws_.has_mode = ws_.has_advanced = ws_.has_white = true;

    /* Two screens: HDR with ordinary white at 200 nits, and one with a wide gamut. */
    ws_.count = 2u;
    ws_.screens[0].gdi = 1u;
    ws_.screens[0].mode = 2u;
    ws_.screens[0].bits = 0u;                /* contradicts the mode: the newer question counts */
    ws_.screens[0].white = 2500u;
    ws_.screens[0].nits = 1000.0f;
    ws_.screens[1].gdi = 2u;
    ws_.screens[1].mode = 1u;
    ws_.screens[1].bits = 3u;
    ws_.screens[1].white = 3000u;
    ws_.screens[1].nits = 400.0f;
    ws_.window_on = 1u;
    WC_EXPECT_(HDR, 2.5f, 200.0f, 5.0f);
    LNV_CHECK_EQ_U64(ws_.nits_asked, 1u);
    ws_.window_on = 2u;
    WC_EXPECT_(WIDE, 1.0f, 0.0f, 1.0f);      /* its white is the white of the screen, whatever the slider says */
    LNV_CHECK_EQ_U64(ws_.nits_asked, 1u);    /* slow, and not needed */
    ws_.screens[1].mode = 0u;
    WC_EXPECT_(SRGB, 1.0f, 0.0f, 1.0f);
    ws_.window_on = 3u;                      /* the screen went away in between */
    WC_EXPECT_(UNKNOWN, 1.0f, 0.0f, 1.0f);
    ws_.window_on = 0u;
    WC_EXPECT_(UNKNOWN, 1.0f, 0.0f, 1.0f);

    /* Values that the system does not have. */
    ws_.window_on = 1u;
    ws_.screens[0].white = 0u;
    WC_EXPECT_(HDR, 1.0f, 80.0f, 12.5f);
    ws_.has_white = false;
    ws_.screens[0].white = 5000u;
    WC_EXPECT_(HDR, 1.0f, 80.0f, 12.5f);
    ws_.has_white = true;
    ws_.screens[0].white = 2500u;
    ws_.screens[0].nits = 0.0f;
    WC_EXPECT_(HDR, 2.5f, 200.0f, 1.0f);
    ws_.screens[0].nits = 150.0f;            /* darker than ordinary white */
    WC_EXPECT_(HDR, 2.5f, 200.0f, 1.0f);
    ws_.screens[0].nits = 1000.0f;

    /* How bright the screen gets is asked once; the white every time. */
    max_nits = 0.0f;
    ws_.nits_asked = 0u;
    lnv_win32_display_color_(ws_window_, &max_nits, &c);
    ws_.screens[0].white = 5000u;
    lnv_win32_display_color_(ws_window_, &max_nits, &c);
    LNV_CHECK_EQ_U64(ws_.nits_asked, 1u);
    LNV_CHECK(max_nits == 1000.0f && c.white_nits == 400.0f && c.headroom == 2.5f);
    ws_.screens[0].white = 2500u;

    /* A Windows that knows only the older question. */
    ws_.has_mode = false;
    ws_.screens[0].bits = 1u;                /* could, but it is off */
    WC_EXPECT_(SRGB, 1.0f, 0.0f, 1.0f);
    ws_.screens[0].bits = 3u;
    WC_EXPECT_(HDR, 2.5f, 200.0f, 5.0f);
    ws_.screens[0].bits = 7u;                /* enforced wide colour: not HDR */
    WC_EXPECT_(WIDE, 1.0f, 0.0f, 1.0f);
    ws_.has_advanced = false;                /* ... and one that knows neither */
    WC_EXPECT_(UNKNOWN, 1.0f, 0.0f, 1.0f);

    /* One picture on two screens: what both can show. */
    ws_.has_mode = ws_.has_advanced = true;
    ws_.count = 3u;
    ws_.screens[2] = ws_.screens[0];
    ws_.screens[0].mode = 2u;
    ws_.screens[2].mode = 2u;
    ws_.screens[2].white = 2000u;
    WC_EXPECT_(HDR, 2.0f, 160.0f, 6.25f);
    ws_.screens[2].mode = 1u;
    WC_EXPECT_(WIDE, 1.0f, 0.0f, 1.0f);
    ws_.screens[0].mode = 1u;
    ws_.screens[2].mode = 2u;
    WC_EXPECT_(WIDE, 1.0f, 0.0f, 1.0f);
    ws_.screens[2].mode = 0u;
    WC_EXPECT_(SRGB, 1.0f, 0.0f, 1.0f);

    ws_.count = 0u;                          /* QueryDisplayConfig has failed, for instance in a remote session */
    WC_EXPECT_(UNKNOWN, 1.0f, 0.0f, 1.0f);
    lnv_win32_color_use_for_test_(NULL);

    /* Audit P6: real max_luminance must compare DeviceName up to NUL (not 64-byte memcmp past NUL). */
    {
        const LnvWin32ColorSystem_ *real = lnv_win32_color_real_for_test_();
        uint16_t name[32];
        memset(name, 0, sizeof(name));
        if (real->monitor(NULL, name) && name[0] != 0u) {
            float nits_clean = real->max_luminance(name);
            if (nits_clean > 0.0f) {
                uint32_t i = 0u;
                while (i < 32u && name[i] != 0u) ++i;
                for (i = i + 1u; i < 32u; ++i) name[i] = 0x5A5Au;
                LNV_CHECK(fabsf(real->max_luminance(name) - nits_clean) < 1e-3f);
            }
        }
    }
}

#endif

/* ==== The calls to Wayland (RFC-0055 section 10.2) ============================================ */

static struct {
    bool has_cm;
    bool props_ok;
    float sdr_white;
    float headroom;
    bool hdr_enabled;
    uint32_t props_calls;
} wls_;

static const void *const wls_state_ = (const void *)(uintptr_t)0x88u;
static void *const wls_window_ = (void *)(uintptr_t)0x99u;

static bool wls_has_cm_(const void *wl_state)
{
    LNV_CHECK(wl_state == wls_state_);
    return wls_.has_cm;
}

static bool wls_hdr_props_(void *sdl_window, float *out_sdr_white, float *out_headroom, bool *out_hdr_enabled)
{
    LNV_CHECK(sdl_window == wls_window_);
    wls_.props_calls++;
    if (!wls_.props_ok) return false;
    *out_sdr_white = wls_.sdr_white;
    *out_headroom = wls_.headroom;
    *out_hdr_enabled = wls_.hdr_enabled;
    return true;
}

static const LnvWaylandColorSystem_ wls_system_ = {wls_has_cm_, wls_hdr_props_};

static void wls_expect_(int line, LnvDisplayColor kind, float white, float nits, float headroom)
{
    LnvWindowDisplayColor c;
    memset(&c, 0xAB, sizeof(c));
    lnv_wayland_display_color_(wls_state_, wls_window_, &c);
    if (c.kind != kind || fabsf(c.white - white) > 1e-5f || fabsf(c.white_nits - nits) > 1e-3f ||
        fabsf(c.headroom - headroom) > 1e-4f || c.max_headroom != c.headroom || c.size != sizeof(c)) {
        lnv_test_failf(__FILE__, line, "kind %u white %f nits %f headroom %f",
                       (unsigned)c.kind, (double)c.white, (double)c.white_nits, (double)c.headroom);
    }
}

#define WL_EXPECT_(kind, white, nits, headroom) wls_expect_(__LINE__, LNV_DISPLAY_COLOR_##kind, white, nits, headroom)

static void test_color_wayland(void)
{
    memset(&wls_, 0, sizeof(wls_));
    lnv_wayland_color_use_for_test_(&wls_system_);

    /* Compositor without wp_color_manager_v1 / frog_color_management_factory_v1 -> UNKNOWN without asking props. */
    wls_.has_cm = false;
    wls_.props_ok = true;
    wls_.sdr_white = 2.5f;
    wls_.headroom = 5.0f;
    wls_.hdr_enabled = true;
    WL_EXPECT_(UNKNOWN, 1.0f, 0.0f, 1.0f);
    LNV_CHECK_EQ_U64(wls_.props_calls, 0u);

    /* Compositor with color management, but SDL window props unavailable -> UNKNOWN. */
    wls_.has_cm = true;
    wls_.props_ok = false;
    WL_EXPECT_(UNKNOWN, 1.0f, 0.0f, 1.0f);
    LNV_CHECK_EQ_U64(wls_.props_calls, 1u);

    /* SDR output (headroom 1.0, hdr_enabled false): white=1, white_nits=0, headroom=1. */
    wls_.props_ok = true;
    wls_.sdr_white = 1.0f;
    wls_.headroom = 1.0f;
    wls_.hdr_enabled = false;
    WL_EXPECT_(SRGB, 1.0f, 0.0f, 1.0f);

    /* HDR output: 200 nits reference white (2.5 * 80) and 1000 nits peak (headroom 5.0). */
    wls_.sdr_white = 2.5f;
    wls_.headroom = 5.0f;
    wls_.hdr_enabled = true;
    WL_EXPECT_(HDR, 2.5f, 200.0f, 5.0f);

    /* Headroom > 1.0 triggers HDR even if boolean flag lags or is false. */
    wls_.sdr_white = 2.0f;
    wls_.headroom = 3.5f;
    wls_.hdr_enabled = false;
    WL_EXPECT_(HDR, 2.0f, 160.0f, 3.5f);

    /* Invalid / NaN / out-of-range HDR values are sanitized cleanly. */
    wls_.sdr_white = 0.0f;
    wls_.headroom = 0.5f;
    wls_.hdr_enabled = true;
    WL_EXPECT_(HDR, 1.0f, 80.0f, 1.0f);

    wls_.sdr_white = NAN;
    wls_.headroom = NAN;
    wls_.hdr_enabled = true;
    WL_EXPECT_(HDR, 1.0f, 80.0f, 1.0f);

    wls_.sdr_white = 1.0e9f;
    wls_.headroom = 1.0e9f;
    wls_.hdr_enabled = true;
    WL_EXPECT_(HDR, 1.0f, 80.0f, 1.0e4f);

    lnv_wayland_color_use_for_test_(NULL);
}

LNV_TEST_SUITE(window_color) = {
    {"color.window", test_color_window},
    {"color.live", test_color_live},
    {"color.apple", test_color_apple},
    {"color.android", test_color_android},
    {"color.wayland", test_color_wayland},
#if defined(_WIN32) && defined(LNV_TEST_PLATFORM_SDL3)
    {"color.win32", test_color_windows},
#endif
};
LNV_TEST_SUITE_COUNT(window_color);
