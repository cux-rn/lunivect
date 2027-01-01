/*
 * Tests: keyboards, trackpads and mice of a phone or tablet (T7-IOS-01, RFC-0025 §5, §8.5), on the host backend, so they run everywhere.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "mobile_input.h"

#include <math.h>
#include <string.h>

typedef struct Mi {
    LnvContext *ctx;
    LnvPlatform *p;
    LnvPlatformWindow *w;
    uint32_t id;
} Mi;

static bool mi_open(Mi *m)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvEvent ev;
    memset(m, 0, sizeof(*m));
    if (lnv_context_create(NULL, &m->ctx) != LNV_OK) return false;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    if (lnv_platform_create(m->ctx, &pd, &m->p) != LNV_OK) return false;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_UIKIT;
    wd.host_surface.window = m;
    if (lnv_platform_window_create(m->p, &wd, &m->w) != LNV_OK) return false;
    m->id = lnv_platform_window_id(m->w);
    while (lnv_platform_poll_event(m->p, &ev)) {}
    return true;
}

static void mi_close(Mi *m)
{
    lnv_platform_window_destroy(m->w);
    lnv_platform_destroy(m->p);
    lnv_context_destroy(m->ctx);
}

/* The next event is a key like this one. */
static bool mi_is(Mi *m, LnvEventType type, LnvKey key, bool repeat)
{
    LnvEvent ev;
    return lnv_platform_poll_event(m->p, &ev) && ev.type == type && ev.window_id == m->id && ev.u.key.key == key && ev.u.key.repeat == repeat;
}

static bool mi_none(Mi *m)
{
    LnvEvent ev;
    return !lnv_platform_poll_event(m->p, &ev);
}

static LnvMobileKey_ mi_key(uint32_t usage, const char *plain, LnvKeyMods mods, bool typing, bool composing, int64_t ns)
{
    LnvMobileKey_ k;
    k.usage = usage;
    k.plain = plain;
    k.mods = mods;
    k.typing = typing;
    k.composing = composing;
    k.ns = ns;
    return k;
}

static void test_key_codes(void)
{
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_A, "a"), 'a');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_A, "A"), 'a');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_A, "q"), 'q');                    /* a French keyboard */
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_A, "\xD1\x84"), 'a');             /* a Russian one: Ctrl+A is to work */
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_A, "\xE3\x85\x81"), 'a');         /* a Korean one */
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_A, NULL), 'a');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_Z, ""), 'z');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(51u, "\xC3\xB6"), 0xF6);                       /* o with dots, where a US keyboard has ; */
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(51u, "\xC3\x96"), 0xF6);
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(51u, NULL), ';');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(30u, NULL), '1');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(38u, NULL), '9');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(39u, NULL), '0');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(45u, NULL), '-');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(49u, NULL), '\\');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(52u, NULL), '\'');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(56u, NULL), '/');
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_RETURN, "\r"), LNV_KEY_RETURN);
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(88u, "\r"), LNV_KEY_RETURN);                   /* of the number pad */
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_BACKSPACE, "\b"), LNV_KEY_BACKSPACE);
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_DELETE, "\x7F"), LNV_KEY_DELETE);
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_LEFT, "UIKeyInputLeftArrow"), LNV_KEY_LEFT);
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_F1 + 4u, "UIKeyInputF5"), LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + 4u));
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_LSHIFT, ""), LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT));
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(LNV_SCANCODE_SPACE, " "), LNV_KEY_SPACE);
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(0u, "x"), LNV_KEY_UNKNOWN);
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(51u, "\xF0\x9F\x98\x80"), ';');                /* no key has one of those */
    LNV_CHECK_EQ_INT(lnv_mobile_key_of_(51u, "\xE3"), ';');                            /* cut short */
}

/* Who gets which key. */
static void test_keys_shared(void)
{
    static const struct {
        uint32_t usage;
        const char *plain;
        LnvKeyMods mods;
        bool typing, composing, app, system;
    } k[] = {
        { LNV_SCANCODE_A, "a", 0u, false, false, true, false },
        { LNV_SCANCODE_A, "a", 0u, true, false, true, true },
        { LNV_SCANCODE_A, "a", LNV_MOD_SHIFT, true, false, true, true },
        { LNV_SCANCODE_A, "a", LNV_MOD_ALT, true, false, true, true },              /* Option makes a character */
        { LNV_SCANCODE_A, "a", LNV_MOD_SUPER, true, false, true, false },
        { LNV_SCANCODE_A, "a", LNV_MOD_CTRL, true, false, true, false },
        { LNV_SCANCODE_A, "a", 0u, true, true, false, true },
        { LNV_SCANCODE_SPACE, " ", 0u, true, false, true, true },
        { LNV_SCANCODE_SPACE, " ", 0u, true, true, false, true },
        { LNV_SCANCODE_RETURN, "\r", 0u, true, false, true, false },
        { LNV_SCANCODE_RETURN, "\r", 0u, true, true, false, true },
        { LNV_SCANCODE_RETURN, "\r", 0u, false, false, true, false },
        { LNV_SCANCODE_BACKSPACE, "\b", 0u, true, false, false, true },
        { LNV_SCANCODE_BACKSPACE, "\b", LNV_MOD_SHIFT, true, false, false, true },
        { LNV_SCANCODE_BACKSPACE, "\b", LNV_MOD_ALT, true, false, true, false },    /* a word */
        { LNV_SCANCODE_BACKSPACE, "\b", LNV_MOD_SUPER, true, false, true, false },  /* a line */
        { LNV_SCANCODE_BACKSPACE, "\b", 0u, false, false, true, false },
        { LNV_SCANCODE_DELETE, "\x7F", 0u, true, false, true, false },
        { LNV_SCANCODE_TAB, "\t", 0u, true, false, true, false },
        { LNV_SCANCODE_ESCAPE, "", 0u, true, false, true, false },
        { LNV_SCANCODE_ESCAPE, "", 0u, true, true, false, true },
        { LNV_SCANCODE_LEFT, "UIKeyInputLeftArrow", 0u, true, false, true, false },
        { LNV_SCANCODE_LEFT, "UIKeyInputLeftArrow", 0u, true, true, false, true },
        { LNV_SCANCODE_LSHIFT, "", 0u, true, false, true, true },
        { LNV_SCANCODE_LSHIFT, "", 0u, true, true, false, true },
        { LNV_SCANCODE_LSUPER, "", LNV_MOD_SUPER, true, false, true, true },
        { 144u, "", 0u, true, false, false, true },                                  /* Hangul / Latin */
        { 100u, "<", 0u, true, false, true, true },                                  /* next to the left Shift, not in America */
        { 98u, "0", 0u, true, false, true, true },                                   /* of the number pad */
        { 88u, "\r", 0u, true, false, true, false },
    };
    Mi m;
    uint32_t i;
    LNV_REQUIRE(mi_open(&m));
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) {
        const LnvKey key = lnv_mobile_key_of_(k[i].usage, k[i].plain);
        const LnvMobileKey_ one = mi_key(k[i].usage, k[i].plain, k[i].mods, k[i].typing, k[i].composing, 1000);
        LnvMobileKeys_ keys;
        memset(&keys, 0, sizeof(keys));
        if (lnv_mobile_key_down_(m.p, m.id, &keys, &one) != k[i].system) lnv_test_failf(__FILE__, __LINE__, "down %u: the wrong one", i);
        if (k[i].app && !mi_is(&m, LNV_EVENT_KEY_DOWN, key, false)) lnv_test_failf(__FILE__, __LINE__, "%u: no KEY_DOWN", i);
        if (!mi_none(&m)) lnv_test_failf(__FILE__, __LINE__, "%u: an event too many", i);
        if (lnv_mobile_key_up_(m.p, m.id, &keys, k[i].usage, 0u, 2000) != k[i].system) lnv_test_failf(__FILE__, __LINE__, "up %u", i);
        if (k[i].app && !mi_is(&m, LNV_EVENT_KEY_UP, key, false)) lnv_test_failf(__FILE__, __LINE__, "%u: no KEY_UP", i);
        if (!mi_none(&m)) lnv_test_failf(__FILE__, __LINE__, "%u: an event too many after it", i);
    }
    mi_close(&m);
}

/* What is composed begins with a key the application has seen, and ends while another is down that it has not. */
static void test_keys_across_a_composition(void)
{
    Mi m;
    LnvMobileKeys_ k;
    LnvMobileKey_ key;
    LNV_REQUIRE(mi_open(&m));
    memset(&k, 0, sizeof(k));
    key = mi_key(LNV_SCANCODE_A + 13u, "n", 0u, true, false, 1000);
    LNV_CHECK(lnv_mobile_key_down_(m.p, m.id, &k, &key));
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_DOWN, 'n', false));
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, true, 1000 + LNV_NS_PER_SEC), INT64_MAX);    /* the input method has it now */
    key = mi_key(LNV_SCANCODE_A + 8u, "i", 0u, true, true, 2000);
    LNV_CHECK(lnv_mobile_key_down_(m.p, m.id, &k, &key));
    LNV_CHECK(mi_none(&m));
    LNV_CHECK(lnv_mobile_key_up_(m.p, m.id, &k, LNV_SCANCODE_A + 13u, 0u, 3000));
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_UP, 'n', false));
    /* The composition is over, and the key that went down in it goes up. */
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, false, 2000 + 2 * LNV_NS_PER_SEC), INT64_MAX);
    LNV_CHECK(lnv_mobile_key_up_(m.p, m.id, &k, LNV_SCANCODE_A + 8u, 0u, 4000));
    LNV_CHECK(mi_none(&m));
    LNV_CHECK_EQ_INT(k.count, 0);
    mi_close(&m);
}

static void test_keys_repeat(void)
{
    const int64_t t = 5 * LNV_NS_PER_SEC, wait = LNV_MOBILE_KEY_WAIT_NS_, every = LNV_MOBILE_KEY_EVERY_NS_;
    Mi m;
    LnvMobileKeys_ k;
    LnvMobileKey_ key;
    LNV_REQUIRE(mi_open(&m));
    memset(&k, 0, sizeof(k));
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, false, t), INT64_MAX);
    key = mi_key(LNV_SCANCODE_LEFT, NULL, 0u, true, false, t);
    (void)lnv_mobile_key_down_(m.p, m.id, &k, &key);
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_DOWN, LNV_KEY_LEFT, false));
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, false, t + wait - 1), t + wait);
    LNV_CHECK(mi_none(&m));
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, false, t + wait + 1), t + wait + every);
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_DOWN, LNV_KEY_LEFT, true));
    LNV_CHECK(mi_none(&m));
    /* A frame took half a second: one more, not twelve. */
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, false, t + wait + 13 * every), t + wait + 14 * every);
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_DOWN, LNV_KEY_LEFT, true));
    LNV_CHECK(mi_none(&m));
    /* Shift goes down: the arrow goes on, and with Shift. */
    key = mi_key(LNV_SCANCODE_LSHIFT, NULL, LNV_MOD_SHIFT, true, false, t + wait + 13 * every);
    (void)lnv_mobile_key_down_(m.p, m.id, &k, &key);
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_DOWN, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT), false));
    (void)lnv_mobile_keys_repeat_(m.p, m.id, &k, false, t + wait + 14 * every);
    {
        LnvEvent ev;
        LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
        LNV_CHECK_EQ_INT(ev.u.key.key, LNV_KEY_LEFT);
        LNV_CHECK_EQ_INT(ev.u.key.mods, LNV_MOD_SHIFT);
        LNV_CHECK(ev.u.key.repeat);
    }
    /* The one that came last repeats; when it goes up, the one before does not begin again. */
    key = mi_key(LNV_SCANCODE_RIGHT, NULL, LNV_MOD_SHIFT, true, false, t + 2 * LNV_NS_PER_SEC);
    (void)lnv_mobile_key_down_(m.p, m.id, &k, &key);
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_DOWN, LNV_KEY_RIGHT, false));
    (void)lnv_mobile_keys_repeat_(m.p, m.id, &k, false, t + 2 * LNV_NS_PER_SEC + wait);
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_DOWN, LNV_KEY_RIGHT, true));
    (void)lnv_mobile_key_up_(m.p, m.id, &k, LNV_SCANCODE_RIGHT, LNV_MOD_SHIFT, t + 3 * LNV_NS_PER_SEC);
    LNV_CHECK(mi_is(&m, LNV_EVENT_KEY_UP, LNV_KEY_RIGHT, false));
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, false, t + 9 * LNV_NS_PER_SEC), INT64_MAX);
    LNV_CHECK(mi_none(&m));
    mi_close(&m);
}

/* The window loses the focus with keys held: each goes up, once, and nothing repeats. */
static void test_keys_released(void)
{
    Mi m;
    LnvMobileKeys_ k;
    LnvMobileKey_ key;
    LnvEvent ev;
    uint32_t i, ups = 0u;
    LNV_REQUIRE(mi_open(&m));
    memset(&k, 0, sizeof(k));
    key = mi_key(LNV_SCANCODE_LSUPER, NULL, LNV_MOD_SUPER, true, false, 1000);
    (void)lnv_mobile_key_down_(m.p, m.id, &k, &key);
    key = mi_key(LNV_SCANCODE_TAB, NULL, LNV_MOD_SUPER, true, false, 1100);
    (void)lnv_mobile_key_down_(m.p, m.id, &k, &key);
    key = mi_key(LNV_SCANCODE_BACKSPACE, NULL, 0u, true, false, 1200);      /* the system's: nobody hears of it */
    (void)lnv_mobile_key_down_(m.p, m.id, &k, &key);
    while (lnv_platform_poll_event(m.p, &ev)) {}
    lnv_mobile_keys_release_(m.p, m.id, &k, 9000);
    while (lnv_platform_poll_event(m.p, &ev)) {
        LNV_CHECK_EQ_INT(ev.type, LNV_EVENT_KEY_UP);
        LNV_CHECK_EQ_INT(ev.u.key.mods, 0);
        LNV_CHECK(ev.u.key.key == LNV_KEY_TAB || ev.u.key.key == LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSUPER));
        ups += 1u;
    }
    LNV_CHECK_EQ_INT(ups, 2);
    LNV_CHECK_EQ_INT(lnv_mobile_keys_repeat_(m.p, m.id, &k, false, 9 * LNV_NS_PER_SEC), INT64_MAX);
    LNV_CHECK(!lnv_mobile_key_up_(m.p, m.id, &k, LNV_SCANCODE_TAB, 0u, 9100));      /* the system says it after all */
    LNV_CHECK(mi_none(&m));
    /* More keys than anybody has fingers: those there is no room for are not half reported. */
    for (i = 0u; i < 40u; ++i) {
        key = mi_key(LNV_SCANCODE_F1 + i, NULL, 0u, false, false, 10000 + (int64_t)i);
        (void)lnv_mobile_key_down_(m.p, m.id, &k, &key);
    }
    for (i = 0u; i < 40u; ++i) (void)lnv_mobile_key_up_(m.p, m.id, &k, LNV_SCANCODE_F1 + i, 0u, 20000 + (int64_t)i);
    ups = 0u;
    while (lnv_platform_poll_event(m.p, &ev)) ups += ev.type == LNV_EVENT_KEY_UP ? 1u : 0u;
    LNV_CHECK_EQ_INT(ups, LNV_MOBILE_KEYS_);
    LNV_CHECK_EQ_INT(k.count, 0);
    mi_close(&m);
}

static void test_action_again(void)
{
    const int64_t t = 7 * LNV_NS_PER_SEC, ms = LNV_NS_PER_MS;
    int64_t last = 0;
    LNV_CHECK(!lnv_mobile_action_again_(&last, t));
    LNV_CHECK(lnv_mobile_action_again_(&last, t + 90 * ms));                /* the key goes up */
    LNV_CHECK(!lnv_mobile_action_again_(&last, t + 700 * ms));
    LNV_CHECK(lnv_mobile_action_again_(&last, t + 1100 * ms));              /* held: over and over */
    LNV_CHECK(lnv_mobile_action_again_(&last, t + 1500 * ms));
    last = 0;                                                               /* something was typed in between */
    LNV_CHECK(!lnv_mobile_action_again_(&last, t + 1600 * ms));
}

static void test_scroll(void)
{
    Mi m;
    LnvMobileScroll_ s;
    LnvEvent ev;
    LNV_REQUIRE(mi_open(&m));
    memset(&s, 0, sizeof(s));
    s.x = 30.0f;
    s.y = 40.0f;
    s.dx = 8.0f;
    s.dy = -24.0f;                     /* the content goes up: on in the text */
    s.mods = LNV_MOD_SUPER;
    s.ns = 77;
    lnv_mobile_scroll_(m.p, m.id, &s);
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
    LNV_CHECK_EQ_INT(ev.type, LNV_EVENT_POINTER_WHEEL);
    LNV_CHECK_EQ_INT(ev.u.pointer.wheel_flags, LNV_WHEEL_PRECISE);
    LNV_CHECK_NEAR(ev.u.pointer.wheel_y * ev.u.pointer.wheel_unit_dip, -24.0, 1e-4);
    LNV_CHECK_NEAR(ev.u.pointer.wheel_x * ev.u.pointer.wheel_unit_dip, -8.0, 1e-4);
    LNV_CHECK_NEAR(ev.u.pointer.x, 30.0, 0.0);
    LNV_CHECK_EQ_INT(ev.u.pointer.mods, LNV_MOD_SUPER);
    LNV_CHECK_EQ_INT(ev.timestamp_ns, 77);
    s.notches = true;
    s.dx = 0.0f;
    s.dy = 48.0f;
    lnv_mobile_scroll_(m.p, m.id, &s);
    LNV_REQUIRE(lnv_platform_poll_event(m.p, &ev));
    LNV_CHECK_EQ_INT(ev.u.pointer.wheel_flags, 0);
    LNV_CHECK_NEAR(ev.u.pointer.wheel_y, 1.0, 1e-6);
    LNV_CHECK_NEAR(ev.u.pointer.wheel_x, 0.0, 0.0);
    s.dy = 0.0f;
    lnv_mobile_scroll_(m.p, m.id, &s);
    s.dy = NAN;
    lnv_mobile_scroll_(m.p, m.id, &s);
    LNV_CHECK(mi_none(&m));
    mi_close(&m);
}

static void test_glide(void)
{
    static const int64_t frame[2] = { LNV_NS_PER_SEC / 120, LNV_NS_PER_SEC / 30 };
    Mi m;
    uint32_t i;
    LNV_REQUIRE(mi_open(&m));
    for (i = 0u; i < 2u; ++i) {
        LnvMobileGlide_ g;
        LnvMobileScroll_ at;
        LnvEvent ev;
        double way = 0.0, before = 1e9;
        int64_t now = 3 * LNV_NS_PER_SEC;
        uint32_t steps = 0u;
        memset(&at, 0, sizeof(at));
        at.ns = now;
        lnv_mobile_glide_begin_(&g, &at, 0.0f, -1000.0f);
        LNV_CHECK(g.on);
        LNV_CHECK(lnv_mobile_glide_step_(m.p, m.id, &g, now));              /* no time has gone by: nothing */
        LNV_CHECK(mi_none(&m));
        do {
            now += frame[i];
            steps += 1u;
        } while (lnv_mobile_glide_step_(m.p, m.id, &g, now) && steps < 2000u);
        while (lnv_platform_poll_event(m.p, &ev)) {
            const double one = (double)ev.u.pointer.wheel_y * (double)ev.u.pointer.wheel_unit_dip;
            LNV_CHECK(one < 0.0 && -one < before);                          /* each a little less */
            before = -one;
            way += one;
        }
        LNV_CHECK_NEAR(way, -1000.0 / 2.002, 8.0);                          /* the same way however many frames there are */
        LNV_CHECK_NEAR((double)(now - 3 * LNV_NS_PER_SEC) * 1e-9, 2.21, 0.05);
        LNV_CHECK(!g.on);
        LNV_CHECK(!lnv_mobile_glide_step_(m.p, m.id, &g, now + frame[i]));
        LNV_CHECK(mi_none(&m));
        lnv_mobile_glide_begin_(&g, &at, 20.0f, -30.0f);
        LNV_CHECK(!g.on);                                                   /* they stood when they left */
        lnv_mobile_glide_begin_(&g, &at, NAN, -3000.0f);
        LNV_CHECK(!g.on);
        at.notches = true;
        lnv_mobile_glide_begin_(&g, &at, 0.0f, -3000.0f);
        LNV_CHECK(!g.on);                                                   /* a wheel does not run on */
    }
    mi_close(&m);
}

static void test_keyboard_cover(void)
{
    const LnvRect phone = { 0.0f, 0.0f, 393.0f, 852.0f }, pad = { 0.0f, 0.0f, 1180.0f, 820.0f };
    LnvRect kb = { 0.0f, 516.0f, 393.0f, 336.0f };
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(phone, phone, kb), 336.0, 1e-3);
    kb.y = 852.0f;
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(phone, phone, kb), 0.0, 0.0);              /* it has gone down */
    /* A hardware keyboard: only the bar on top of it is there, the rest is below the edge. */
    kb = lnv_rect(0.0f, 765.0f, 1180.0f, 400.0f);
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(pad, pad, kb), 55.0, 1e-3);
    /* Floating, as one version says it and as another does; also when it stands at the bottom edge. */
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(pad, pad, lnv_rect(800.0f, 400.0f, 320.0f, 260.0f)), 0.0, 0.0);
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(pad, pad, lnv_rect(800.0f, 560.0f, 320.0f, 260.0f)), 0.0, 0.0);
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(pad, pad, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)), 0.0, 0.0);
    /* Split, or pulled up: as wide as the screen, but not at its bottom. */
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(pad, pad, lnv_rect(0.0f, 350.0f, 1180.0f, 260.0f)), 0.0, 0.0);
    /* The window is the right half; then one that ends above the bottom of the screen; then one that is all above the keyboard. */
    kb = lnv_rect(0.0f, 420.0f, 1180.0f, 400.0f);
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(lnv_rect(590.0f, 0.0f, 590.0f, 820.0f), pad, kb), 400.0, 1e-3);
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(lnv_rect(100.0f, 60.0f, 600.0f, 700.0f), pad, kb), 340.0, 1e-3);
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(lnv_rect(100.0f, 60.0f, 600.0f, 300.0f), pad, kb), 0.0, 0.0);
    /* All of a low window: not more than there is. */
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(lnv_rect(0.0f, 700.0f, 600.0f, 120.0f), pad, kb), 120.0, 1e-3);
    kb.y = NAN;
    LNV_CHECK_NEAR(lnv_mobile_keyboard_cover_(pad, pad, kb), 0.0, 0.0);
}

/* A control with lines of letters that are not equally wide, and as many of its lines seen as `seen`. */
typedef struct Mi_Text {
    const char *line[64];
    uint32_t lines, at_line, at;
    float scroll_y, scroll_x, seen_h, seen_w;
    uint32_t arrows;
    LnvMobileText_ *t;
} Mi_Text;

static float mi_wide(char c)
{
    return c == 'i' || c == '.' ? 4.0f : c == 'W' ? 15.0f : 9.0f;
}

#define MI_LINE 20.0f

static void mi_place(Mi_Text *x, bool moved)
{
    float px = 0.0f, py = (float)x->at_line * MI_LINE;
    uint32_t i;
    for (i = 0u; i < x->at; ++i) px += mi_wide(x->line[x->at_line][i]);
    if (py - x->scroll_y < 0.0f) x->scroll_y = py;
    if (py + MI_LINE - x->scroll_y > x->seen_h) x->scroll_y = py + MI_LINE - x->seen_h;
    if (px - x->scroll_x < 0.0f) x->scroll_x = px;
    if (px - x->scroll_x > x->seen_w) x->scroll_x = px - x->seen_w;
    x->t->caret = lnv_rect(100.0f + px - x->scroll_x, 200.0f + py - x->scroll_y + 2.0f, 1.5f, 16.0f);
    if (x->t->mirrored) {
        uint32_t line, len = 0u;
        for (line = 0u; line < x->lines; ++line) {
            const uint32_t n = (uint32_t)strlen(x->line[line]);
            if (line == x->at_line) x->t->sel_start = x->t->sel_end = len + x->at;
            memcpy(x->t->text + len, x->line[line], n);
            x->t->text[len + n] = '\n';
            len += n + 1u;
        }
        x->t->len = len;
        x->t->text[len] = '\0';
    }
    if (moved) x->t->revision += 1u;
}

/* The nearest place in the line for the column in points `px`. */
static uint32_t mi_nearest(const char *line, float px)
{
    float at = 0.0f;
    uint32_t i = 0u;
    while (line[i] != '\0' && at + mi_wide(line[i]) * 0.5f < px) at += mi_wide(line[i++]);
    return i;
}

static void mi_answer(Mi *m, Mi_Text *x)
{
    LnvEvent ev;
    while (lnv_platform_poll_event(m->p, &ev)) {
        const uint32_t line = x->at_line, at = x->at;
        float px = 0.0f;
        uint32_t i;
        if (ev.type != LNV_EVENT_KEY_DOWN) continue;
        x->arrows += 1u;
        for (i = 0u; i < x->at; ++i) px += mi_wide(x->line[x->at_line][i]);
        if (ev.u.key.key == LNV_KEY_RIGHT) {
            if (x->line[x->at_line][x->at] != '\0') {
                x->at += 1u;
            } else if (x->at_line + 1u < x->lines) {
                x->at_line += 1u;
                x->at = 0u;
            }
        } else if (ev.u.key.key == LNV_KEY_LEFT) {
            if (x->at != 0u) {
                x->at -= 1u;
            } else if (x->at_line != 0u) {
                x->at_line -= 1u;
                x->at = (uint32_t)strlen(x->line[x->at_line]);
            }
        } else if (ev.u.key.key == LNV_KEY_DOWN && x->at_line + 1u < x->lines) {
            x->at_line += 1u;
            x->at = mi_nearest(x->line[x->at_line], px);
        } else if (ev.u.key.key == LNV_KEY_UP && x->at_line != 0u) {
            x->at_line -= 1u;
            x->at = mi_nearest(x->line[x->at_line], px);
        }
        if (x->at_line != line || x->at != at) mi_place(x, true);
    }
}

/* Frames until it wants no more; the number of them. */
static uint32_t mi_settle(Mi *m, Mi_Text *x, LnvMobileDrag_ *d, int64_t *now)
{
    uint32_t n = 0u;
    while (n < 400u) {
        *now += LNV_NS_PER_SEC / 60;
        if (!lnv_mobile_drag_step_(m->p, m->id, d, x->t, *now)) break;
        mi_answer(m, x);
        n += 1u;
    }
    return n;
}

static void mi_text(Mi_Text *x, LnvMobileText_ *t, uint32_t lines)
{
    memset(x, 0, sizeof(*x));
    lnv_mobile_text_close_(t);
    t->open = true;
    t->mirrored = true;
    x->t = t;
    x->line[0] = "iiiiWWWW and some more of it";
    x->line[1] = "short";
    x->line[2] = "WiWiWiWiWiWiWiWiWiWiWiWi";
    x->line[3] = "";
    x->line[4] = "the line after the empty one";
    x->line[5] = "last";
    {
        uint32_t i;
        for (i = 6u; i < LNV_ARRAY_COUNT(x->line); ++i) x->line[i] = "and on";
    }
    x->lines = lines;
    x->seen_h = 400.0f;
    x->seen_w = 1000.0f;
}

static void test_drag_follows(void)
{
    static const float way[][2] = { { 60.0f, 0.0f }, { 61.0f, 3.0f }, { 200.0f, 5.0f }, { 170.0f, 0.0f }, { 171.0f, 1.0f }, { 5.0f, 0.0f } };
    static LnvMobileText_ t;
    Mi m;
    Mi_Text x;
    LnvMobileDrag_ d;
    int64_t now = LNV_NS_PER_SEC;
    uint32_t i;
    LNV_REQUIRE(mi_open(&m));
    mi_text(&x, &t, 6u);
    mi_place(&x, false);
    lnv_mobile_drag_begin_(&d, &t, true, 500.0f, 700.0f);                       /* where the space bar is */
    LNV_CHECK_EQ_INT(mi_settle(&m, &x, &d, &now), 0);
    for (i = 0u; i < LNV_ARRAY_COUNT(way); ++i) {
        const uint32_t before = x.arrows;
        lnv_mobile_drag_move_(&d, 500.0f + way[i][0], 700.0f + way[i][1]);
        LNV_CHECK(mi_settle(&m, &x, &d, &now) < 40u);
        LNV_CHECK_EQ_INT(x.at_line, 0);
        /* Within a character of the finger, and it stands there. */
        LNV_CHECK(fabsf(t.caret.x - (100.0f + way[i][0])) <= 15.0f);
        LNV_CHECK_EQ_INT(mi_settle(&m, &x, &d, &now), 0);
        if (i == 1u || i == 4u) LNV_CHECK(x.arrows - before <= 2u);             /* a finger that trembles moves nothing about */
    }
    /* Down two lines and up one. */
    lnv_mobile_drag_move_(&d, 540.0f, 742.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 40u);
    LNV_CHECK_EQ_INT(x.at_line, 2);
    LNV_CHECK(fabsf(t.caret.x - 140.0f) <= 15.0f);
    lnv_mobile_drag_move_(&d, 520.0f, 722.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 40u);
    LNV_CHECK_EQ_INT(x.at_line, 1);
    lnv_mobile_drag_end_(&d);
    lnv_mobile_drag_move_(&d, 900.0f, 700.0f);
    LNV_CHECK_EQ_INT(mi_settle(&m, &x, &d, &now), 0);
    mi_close(&m);
}

/* Beyond the end of a line, of the text, and where it cannot be. */
static void test_drag_ends(void)
{
    static LnvMobileText_ t;
    Mi m;
    Mi_Text x;
    LnvMobileDrag_ d;
    int64_t now = LNV_NS_PER_SEC;
    uint32_t before;
    LNV_REQUIRE(mi_open(&m));
    mi_text(&x, &t, 6u);
    x.at_line = 1u;                                                             /* "short" */
    mi_place(&x, false);
    lnv_mobile_drag_begin_(&d, &t, true, 0.0f, 0.0f);
    lnv_mobile_drag_move_(&d, 300.0f, 0.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
    LNV_CHECK_EQ_INT(x.at_line, 1);                                             /* not around to the next line */
    LNV_CHECK_EQ_INT(x.at, 5);
    before = x.arrows;
    lnv_mobile_drag_move_(&d, 310.0f, 2.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
    LNV_CHECK_EQ_INT(x.at, 5);
    LNV_CHECK_EQ_INT(x.arrows, before);
    lnv_mobile_drag_move_(&d, 290.0f, 0.0f);                                    /* and back, from where the caret is */
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
    LNV_CHECK_EQ_INT(x.at_line, 1);
    LNV_CHECK(x.at == 2u || x.at == 3u);
    lnv_mobile_drag_move_(&d, 300.0f, 0.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
    LNV_CHECK(x.at == 3u || x.at == 4u);
    lnv_mobile_drag_move_(&d, -200.0f, 0.0f);                                   /* before the first character: not into the line above */
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
    LNV_CHECK_EQ_INT(x.at_line, 1);
    LNV_CHECK_EQ_INT(x.at, 0);
    lnv_mobile_drag_move_(&d, 0.0f, 900.0f);                                    /* below the last line */
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 100u);
    LNV_CHECK_EQ_INT(x.at_line, 5);
    lnv_mobile_drag_move_(&d, 0.0f, -900.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 100u);
    LNV_CHECK_EQ_INT(x.at_line, 0);
    /* The field is closed under it. */
    lnv_mobile_drag_move_(&d, 100.0f, 0.0f);
    t.open = false;
    LNV_CHECK(!lnv_mobile_drag_step_(m.p, m.id, &d, &t, now + LNV_NS_PER_SEC));
    LNV_CHECK(!d.on);
    LNV_CHECK(mi_none(&m));
    lnv_mobile_drag_begin_(&d, &t, true, 0.0f, 0.0f);
    LNV_CHECK(!d.on);
    mi_close(&m);
}

/* The finger goes on where the caret cannot follow, rests there and comes back slowly: the caret comes with it from where it stands, as
 * if the way out had never been. */
static void test_drag_back(void)
{
    static const struct {
        const char *what;
        uint32_t lines, at_line, at;
        float seen_w, out_x, out_y;
        uint32_t frames;               /* 0: out there until it stands */
    } k[] = {
        { "one line, the beginning", 1u, 0u, 14u, 1000.0f, -600.0f, 0.0f, 0u },
        { "one line, the end", 1u, 0u, 14u, 1000.0f, 600.0f, 0.0f, 0u },
        { "one line, two from the beginning", 1u, 0u, 2u, 1000.0f, -600.0f, 0.0f, 0u },
        { "one line, two from the end", 1u, 0u, 26u, 1000.0f, 600.0f, 0.0f, 0u },
        { "the beginning of a line", 6u, 4u, 8u, 1000.0f, -600.0f, 0.0f, 0u },
        { "the end of a line", 6u, 4u, 8u, 1000.0f, 600.0f, 0.0f, 0u },
        { "the beginning of the text", 6u, 0u, 9u, 1000.0f, -600.0f, 0.0f, 0u },
        { "the end of the text", 6u, 5u, 1u, 1000.0f, 600.0f, 0.0f, 0u },
        { "the first line", 6u, 2u, 1u, 1000.0f, 0.0f, -600.0f, 0u },
        { "the last line", 6u, 2u, 1u, 1000.0f, 0.0f, 600.0f, 0u },
        { "a long line, its end", 1u, 0u, 9u, 100.0f, 600.0f, 0.0f, 0u },
        { "a long line, its beginning", 1u, 0u, 27u, 100.0f, -600.0f, 0.0f, 0u },
        { "a long line that goes by", 1u, 0u, 2u, 60.0f, 600.0f, 0.0f, 8u },
        { "a long text that goes by", 64u, 0u, 2u, 1000.0f, 0.0f, 600.0f, 6u },
    };
    static LnvMobileText_ t;
    Mi m;
    uint32_t i;
    LNV_REQUIRE(mi_open(&m));
    for (i = 0u; i < 2u * LNV_ARRAY_COUNT(k); ++i) {
        const uint32_t c = i / 2u;
        const char *how = i % 2u != 0u ? ", without its text" : "";
        const float sign = k[c].out_x + k[c].out_y > 0.0f ? -1.0f : 1.0f;           /* the way back */
        const bool down = k[c].out_y != 0.0f;
        Mi_Text x;
        LnvMobileDrag_ d;
        int64_t now = LNV_NS_PER_SEC;
        uint32_t n, steps, arrows, most = 0u, from_line, from_at, moves = 0u, last;
        float page_x, page_y, worst = 0.0f, back = 0.0f, first = 0.0f, one;
        mi_text(&x, &t, k[c].lines);
        t.mirrored = i % 2u == 0u;
        x.line[0] = "abcdefgh and some more of it";
        x.line[5] = "last one here";
        x.at_line = k[c].at_line;
        x.at = down && !t.mirrored ? 0u : k[c].at;         /* where it is not known, it goes around the end of the empty line and back */
        x.seen_w = k[c].seen_w;
        if (k[c].frames != 0u && down) x.seen_h = 6.0f * MI_LINE;
        mi_place(&x, false);
        lnv_mobile_drag_begin_(&d, &t, k[c].lines > 1u, 0.0f, 0.0f);
        lnv_mobile_drag_move_(&d, k[c].out_x, k[c].out_y);
        if (k[c].frames == 0u) {
            LNV_CHECK(mi_settle(&m, &x, &d, &now) < 200u);
            LNV_CHECK(mi_settle(&m, &x, &d, &now) == 0u);
        } else {
            for (n = 0u; n < k[c].frames; ++n) {
                now += LNV_NS_PER_SEC / 60;
                LNV_CHECK(lnv_mobile_drag_step_(m.p, m.id, &d, &t, now));           /* it has not come to the end */
                mi_answer(&m, &x);
            }
        }
        /* What it has learned on the way is not from the arrows that came to an end. */
        if (d.char_w < 7.0f || d.char_w > 11.0f || d.line_h < 18.0f || d.line_h > 22.0f) {
            lnv_test_failf(__FILE__, __LINE__, "%s%s: a character of %g, a line of %g", k[c].what, how, (double)d.char_w, (double)d.line_h);
        }
        from_line = last = x.at_line;
        from_at = x.at;
        if (!down) last = x.at;
        page_x = x.scroll_x + t.caret.x;
        page_y = x.scroll_y + t.caret.y;
        arrows = x.arrows;
        one = down ? MI_LINE : 9.0f;
        for (n = 0u; n < 20u; ++n) {
            const uint32_t before = x.arrows;
            float gone;
            back += 3.0f;
            lnv_mobile_drag_move_(&d, k[c].out_x + (down ? 0.0f : sign * back), k[c].out_y + (down ? sign * back : 0.0f));
            now += LNV_NS_PER_SEC / 60;
            (void)lnv_mobile_drag_step_(m.p, m.id, &d, &t, now);
            mi_answer(&m, &x);
            if (x.arrows - before > most) most = x.arrows - before;
            gone = sign * (down ? x.scroll_y + t.caret.y - page_y : x.scroll_x + t.caret.x - page_x);
            worst = fmaxf(worst, fabsf(gone - back));
            if ((down ? x.at_line : x.at) != last) {
                last = down ? x.at_line : x.at;
                if (moves++ == 0u) first = back;
            }
        }
        steps = down ? (x.at_line > from_line ? x.at_line - from_line : from_line - x.at_line) : (x.at > from_at ? x.at - from_at : from_at - x.at);
        if (moves == 0u || first > one || worst > one || most > 1u || steps < (down ? 2u : 5u) || x.arrows - arrows > steps + 2u ||
            (!down && x.at_line != from_line)) {
            lnv_test_failf(__FILE__, __LINE__, "%s%s: %u moves, the first after %g, off by %g, %u arrows at a time, %u for %u", k[c].what, how, moves,
                           (double)first, (double)worst, most, x.arrows - arrows, steps);
        }
    }
    mi_close(&m);
}

/* Down over a short line, with a finger that does not go quite straight: it is still over the same column in the line below. A finger
 * that really goes back to the side there takes the caret with it. */
static void test_drag_short_line(void)
{
    static LnvMobileText_ t;
    Mi m;
    Mi_Text x;
    LnvMobileDrag_ d;
    int64_t now = LNV_NS_PER_SEC;
    uint32_t i;
    LNV_REQUIRE(mi_open(&m));
    mi_text(&x, &t, 6u);
    x.at = 20u;
    mi_place(&x, false);
    lnv_mobile_drag_begin_(&d, &t, true, 0.0f, 0.0f);
    {
        const float from = t.caret.x;
        for (i = 1u; i <= 20u; ++i) {                                           /* 40 down, 10 to the left */
            lnv_mobile_drag_move_(&d, -0.5f * (float)i, 2.0f * (float)i);
            LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
        }
        LNV_CHECK_EQ_INT(x.at_line, 2);
        LNV_CHECK(fabsf(t.caret.x - (from - 10.0f)) <= 15.0f);
    }
    lnv_mobile_drag_move_(&d, -10.0f, 20.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
    LNV_CHECK_EQ_INT(x.at_line, 1);
    LNV_CHECK_EQ_INT(x.at, 5);
    lnv_mobile_drag_move_(&d, -28.0f, 21.0f);
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 60u);
    LNV_CHECK_EQ_INT(x.at_line, 1);
    LNV_CHECK_EQ_INT(x.at, 3);
    mi_close(&m);
}

/* A field with one line that is longer than the field: up and down are not sent, and at its edge the text goes under the caret. */
static void test_drag_one_line(void)
{
    static LnvMobileText_ t;
    Mi m;
    Mi_Text x;
    LnvMobileDrag_ d;
    int64_t now = LNV_NS_PER_SEC, began;
    LnvEvent ev;
    LNV_REQUIRE(mi_open(&m));
    mi_text(&x, &t, 1u);
    x.seen_w = 60.0f;
    mi_place(&x, false);
    lnv_mobile_drag_begin_(&d, &t, false, 0.0f, 0.0f);
    lnv_mobile_drag_move_(&d, 0.0f, 80.0f);
    LNV_CHECK(!lnv_mobile_drag_step_(m.p, m.id, &d, &t, now));
    LNV_CHECK(!lnv_platform_poll_event(m.p, &ev));
    lnv_mobile_drag_move_(&d, 90.0f, 80.0f);
    began = now;
    LNV_CHECK(mi_settle(&m, &x, &d, &now) < 200u);
    LNV_CHECK_EQ_INT(x.at, strlen(x.line[0]));
    LNV_CHECK(now - began > 300 * LNV_NS_PER_MS && now - began < 2 * LNV_NS_PER_SEC);      /* one can read what goes by */
    mi_close(&m);
}

static void test_rate(void)
{
    static const struct {
        float limit, screen, least, best;
    } k[] = {
        { 0.0f, 120.0f, 60.0f, 120.0f }, { 0.0f, 60.0f, 60.0f, 60.0f },   { 30.0f, 120.0f, 30.0f, 30.0f },  { 60.0f, 120.0f, 60.0f, 60.0f },
        { 60.0f, 60.0f, 60.0f, 60.0f },  { 45.0f, 120.0f, 60.0f, 60.0f }, { 59.94f, 120.0f, 60.0f, 60.0f }, { 24.0f, 120.0f, 24.0f, 24.0f },
        { 25.0f, 60.0f, 30.0f, 30.0f },  { 120.0f, 120.0f, 60.0f, 120.0f }, { 144.0f, 120.0f, 60.0f, 120.0f }, { 1.0f, 60.0f, 20.0f, 20.0f },
        { 30.0f, 0.0f, 30.0f, 30.0f },   { NAN, 120.0f, 60.0f, 120.0f },
    };
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) {
        const LnvMobileRate_ r = lnv_mobile_rate_(k[i].limit, k[i].screen);
        if (fabsf(r.least - k[i].least) > 0.01f || fabsf(r.best - k[i].best) > 0.01f || r.most != r.best) {
            lnv_test_failf(__FILE__, __LINE__, "%u: %g to %g, best %g", i, (double)r.least, (double)r.most, (double)r.best);
        }
        if (k[i].limit >= 1.0f && k[i].limit < k[i].screen) LNV_CHECK(r.best >= k[i].limit * 0.98f);       /* never less than was allowed */
    }
}

LNV_TEST_SUITE(mobile_input) = {
    { "mobile.key_codes", test_key_codes },
    { "mobile.keys_shared", test_keys_shared },
    { "mobile.keys_across_a_composition", test_keys_across_a_composition },
    { "mobile.keys_repeat", test_keys_repeat },
    { "mobile.keys_released", test_keys_released },
    { "mobile.action_again", test_action_again },
    { "mobile.scroll", test_scroll },
    { "mobile.glide", test_glide },
    { "mobile.keyboard_cover", test_keyboard_cover },
    { "mobile.drag_follows", test_drag_follows },
    { "mobile.drag_ends", test_drag_ends },
    { "mobile.drag_back", test_drag_back },
    { "mobile.drag_short_line", test_drag_short_line },
    { "mobile.drag_one_line", test_drag_one_line },
    { "mobile.rate", test_rate },
};
LNV_TEST_SUITE_COUNT(mobile_input);
