/*
 * Lunivect Platform - tests: global hotkeys, the part that is the same everywhere (RFC-0042 section 5).
 * SPDX-License-Identifier: MIT
 *
 * A keyboard and a system that exist only here (Fake) stand in for the real ones, so nothing is registered on the computer
 * that runs the tests. The real systems are tested in tests/conformance/platform/test_hotkeys_sdl3.c.
 */
#include "lnv_test.h"

#include "hotkeys_internal.h"
#include "platform_internal.h"

#include "lunivect/core/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- A system that is not there ---------------------------------------------------------------- */

#define FAKE_BAD_USE(f) (++(f)->bad)

typedef struct FakeKey { uint32_t serial, code; LnvKeyMods mods; } FakeKey;

typedef struct Fake {
    FakeKey ours[LNV_HOTKEYS_MAX];          /* what is registered now */
    uint32_t count;
    FakeKey others[4];                      /* keys of other programs */
    uint32_t other_count;
    uint32_t adds, removes, closes, bad;    /* bad: calls that make no sense */
    LnvKey missing;                         /* the keyboard does not have this one */
    LnvKey swap_a, swap_b;                  /* a layout where these two have changed places */
    LnvKey shifted, unshifted;              /* the first is on the key of the second */
    bool forget;                            /* what layout_changed returns */
    LnvResult result;                       /* for the next ones, if not LNV_OK */
} Fake;

static uint32_t fake_code(void *state, LnvKey key, LnvKeyMods mods)
{
    const Fake *f = (const Fake *)state;
    LNV_UNUSED(mods);
    if (key == f->missing) return 0u;
    if (key == f->shifted) key = f->unshifted;
    if (key == f->swap_a) key = f->swap_b;
    else if (key == f->swap_b) key = f->swap_a;
    return key ^ 0x5000u;
}

static bool fake_find(const FakeKey *keys, uint32_t count, uint32_t code, LnvKeyMods mods)
{
    uint32_t i;
    for (i = 0u; i < count && (keys[i].code != code || keys[i].mods != mods); ++i) {}
    return i < count;
}

static LnvResult fake_add(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    Fake *f = (Fake *)state;
    uint32_t i;
    ++f->adds;
    for (i = 0u; i < f->count; ++i) {
        if (f->ours[i].serial == serial) FAKE_BAD_USE(f);
    }
    if (serial == 0u || serial > LNV_HOTKEY_SERIAL_MAX_ || code == 0u || f->count >= LNV_HOTKEYS_MAX) FAKE_BAD_USE(f);
    if (f->result != LNV_OK) return f->result;
    if (fake_find(f->ours, f->count, code, mods)) FAKE_BAD_USE(f);   /* X11 would take it, and then lose both together */
    if (fake_find(f->others, f->other_count, code, mods)) return LNV_ERR_ALREADY_EXISTS;
    f->ours[f->count].serial = serial;
    f->ours[f->count].code = code;
    f->ours[f->count].mods = mods;
    ++f->count;
    return LNV_OK;
}

static void fake_remove(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    Fake *f = (Fake *)state;
    uint32_t i;
    ++f->removes;
    for (i = 0u; i < f->count && f->ours[i].serial != serial; ++i) {}
    if (i == f->count || f->ours[i].code != code || f->ours[i].mods != mods) {
        FAKE_BAD_USE(f);
        return;
    }
    f->ours[i] = f->ours[--f->count];
}

static bool fake_layout_changed(void *state) { return ((const Fake *)state)->forget; }

static void fake_close(void *state)
{
    Fake *f = (Fake *)state;
    if (f->count != 0u || f->closes != 0u) FAKE_BAD_USE(f);
    ++f->closes;
}

static const LnvHotkeySystem_ g_fake = {fake_code, fake_add, fake_remove, fake_layout_changed, fake_close};

typedef struct Fx {
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvPlatform *p;
    Fake fake;
} Fx;

static bool fx_open(Fx *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    memset(f, 0, sizeof(*f));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&f->tr, lnv_default_allocator()));
    cd.allocator = &f->tr.iface;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_platform_create(f->ctx, &pd, &f->p) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no platform");
        return false;
    }
    lnv_hotkeys_use_for_test_(&g_fake, &f->fake);
    return true;
}

static void fx_close(Fx *f)
{
    LnvAllocStats st;
    const bool opened = f->p->hotkeys != NULL;
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
    lnv_hotkeys_use_for_test_(NULL, NULL);
    LNV_CHECK_EQ_INT(f->fake.count, 0);
    LNV_CHECK_EQ_INT(f->fake.bad, 0);
    LNV_CHECK_EQ_INT(f->fake.closes, opened ? 1 : 0);
    lnv_tracking_allocator_stats(&f->tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tr);
}

static LnvHotkey hk(uint32_t id, LnvKey key, LnvKeyMods mods, const char *name)
{
    LnvHotkey h;
    h.id = id;
    h.key = key;
    h.mods = mods;
    h.name = name;
    h.description = "What it does";
    return h;
}

static LnvResult state_of(const Fx *f, uint32_t id)
{
    LnvHotkeyState s = lnv_hotkey_state_default();
    const LnvResult r = lnv_platform_hotkey_state(f->p, id, &s);
    if (r != LNV_OK) return r == LNV_ERR_NOT_FOUND ? LNV_ERR_NOT_FOUND : LNV_ERR_PARSE;
    LNV_CHECK(s.size == sizeof(s) && s.trigger[0] == '\0');
    return s.result;
}

/* The user presses these keys. False: nobody of us wants them. */
static bool press(Fx *f, LnvKey key, LnvKeyMods mods)
{
    const uint32_t code = fake_code(&f->fake, key, mods);
    uint32_t i;
    for (i = 0u; i < f->fake.count; ++i) {
        if (f->fake.ours[i].code == code && f->fake.ours[i].mods == mods) return lnv_hotkeys_pressed_(f->p, f->fake.ours[i].serial);
    }
    return false;
}

/* The id of the next event: 0 if there is none, 1000 for LNV_EVENT_HOTKEYS_CHANGED. */
static uint32_t next_event(Fx *f)
{
    LnvEvent ev;
    if (!lnv_platform_poll_event(f->p, &ev)) return 0u;
    LNV_CHECK(ev.window_id == 0u && ev.timestamp_ns != 0);
    if (ev.type == LNV_EVENT_HOTKEYS_CHANGED) return 1000u;
    LNV_CHECK_EQ_INT(ev.type, LNV_EVENT_HOTKEY);
    LNV_CHECK(ev.u.hotkey.activation_token == NULL);
    return ev.u.hotkey.id;
}

#define F9 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + 8u)
#define CA (LNV_MOD_CTRL | LNV_MOD_ALT)

/* ---- What is refused ------------------------------------------------------------------------- */

static void test_hotkeys_refused(void)
{
    static const struct { LnvKey key; LnvKeyMods mods; } bad[] = {
        {LNV_KEY_UNKNOWN, CA}, {'r', 0u}, {'r', LNV_MOD_SHIFT}, {'R', LNV_MOD_SHIFT}, {'1', 0u}, {'/', 0u}, {0xE9u, 0u}, {LNV_KEY_SPACE, 0u}, {LNV_KEY_RETURN, LNV_MOD_SHIFT},
        {LNV_KEY_TAB, 0u}, {LNV_KEY_ESCAPE, 0u}, {LNV_KEY_BACKSPACE, 0u}, {LNV_KEY_DELETE, 0u}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_DELETE), 0u},
        {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RETURN), 0u}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_SPACE), 0u}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_TAB), LNV_MOD_SHIFT},
        {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_ESCAPE), 0u}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_BACKSPACE), 0u},
        {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LCTRL), LNV_MOD_ALT}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RSUPER), 0u}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT), CA},
        {F9, LNV_MOD_CAPS}, {'r', CA | LNV_MOD_NUM}, {'r', CA | 0x40u}, {0x01u, CA}, {0x1Fu, CA}, {0x85u, CA}, {0xD800u, CA}, {0xDFFFu, CA}, {0x110000u, CA}, {0x20000001u, CA},
        {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_A), 0u}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_A), LNV_MOD_SHIFT}, {LNV_KEY_FROM_SCANCODE(56u), 0u}, {LNV_KEY_FROM_SCANCODE(100u), 0u},
        {LNV_KEY_SCANCODE_MASK, 0u}, {LNV_KEY_FROM_SCANCODE(512u), 0u}, {0xFFFFFFFFu, 0u},
    };
    static const char *const bad_names[] = {NULL, "", "a b", "a.b", "a/b", "\xC3\xA4", "a\n"};
    static const char *const bad_texts[] = {NULL, "", "a\nb", "\x7F", "\xFF", "a\xC3"};
    char longest[LNV_HOTKEY_MAX_DESCRIPTION_BYTES + 2u];
    LnvHotkey list[LNV_HOTKEYS_MAX + 1u];
    char names[LNV_HOTKEYS_MAX + 1u][8];
    Fx f;
    uint32_t adds;
    size_t i;
    if (!fx_open(&f)) return;
    list[0] = hk(7u, 'k', CA, "stays");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 1u));
    adds = f.fake.adds;
    list[0] = hk(1u, 'a', CA, "a");
#define REFUSED(count, want)                                                                          \
    do {                                                                                              \
        LNV_CHECK_EQ_INT(lnv_platform_hotkeys_set(f.p, list, (count)), (want));                       \
        LNV_CHECK(f.fake.adds == adds && f.fake.removes == 0u && state_of(&f, 7u) == LNV_OK && state_of(&f, 1u) == LNV_ERR_NOT_FOUND); \
    } while (0)
    for (i = 0u; i < LNV_ARRAY_COUNT(bad); ++i) {
        list[1] = hk(2u, bad[i].key, bad[i].mods, "b");
        if (lnv_platform_hotkeys_set(f.p, list, 2u) != LNV_ERR_INVALID_ARGUMENT) lnv_test_failf(__FILE__, __LINE__, "key 0x%x with 0x%x is taken", (unsigned)bad[i].key, (unsigned)bad[i].mods);
        REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(bad_names); ++i) {
        list[1] = hk(2u, 'b', CA, bad_names[i]);
        REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(bad_texts); ++i) {
        list[1] = hk(2u, 'b', CA, "b");
        list[1].description = bad_texts[i];
        REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    }
    list[1] = hk(0u, 'b', CA, "b");
    REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    list[1] = hk(1u, 'b', CA, "b");                        /* the id of the first */
    REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    list[1] = hk(2u, 'b', CA, "a");                        /* its name */
    REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    list[1] = hk(2u, 'A', CA, "b");                        /* its key */
    REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    list[0] = hk(1u, LNV_KEY_DELETE, CA, "a");
    list[1] = hk(2u, LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_DELETE), CA, "b");
    REFUSED(2u, LNV_ERR_INVALID_ARGUMENT);
    memset(longest, 'x', sizeof(longest));
    longest[LNV_HOTKEY_MAX_NAME_BYTES + 1u] = '\0';
    list[0] = hk(1u, 'a', CA, longest);
    REFUSED(1u, LNV_ERR_LIMIT_EXCEEDED);
    longest[LNV_HOTKEY_MAX_NAME_BYTES + 1u] = 'x';
    longest[LNV_HOTKEY_MAX_DESCRIPTION_BYTES + 1u] = '\0';
    list[0] = hk(1u, 'a', CA, "a");
    list[0].description = longest;
    REFUSED(1u, LNV_ERR_LIMIT_EXCEEDED);
    for (i = 0u; i <= LNV_HOTKEYS_MAX; ++i) {
        (void)snprintf(names[i], sizeof(names[i]), "n%u", (unsigned)i);
        list[i] = hk((uint32_t)i + 1u, 0x4E00u + (LnvKey)i, CA, names[i]);
    }
    list[6].id = 1000u;
    REFUSED(LNV_HOTKEYS_MAX + 1u, LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_platform_hotkeys_set(NULL, list, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_hotkeys_set(f.p, NULL, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(state_of(&f, 7u) == LNV_OK);
#undef REFUSED

    /* As much as fits. */
    longest[LNV_HOTKEY_MAX_DESCRIPTION_BYTES] = '\0';
    list[0].description = longest;
    longest[0] = 'y';
    list[1].name = longest + (LNV_HOTKEY_MAX_DESCRIPTION_BYTES - LNV_HOTKEY_MAX_NAME_BYTES);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, LNV_HOTKEYS_MAX));
    LNV_CHECK_EQ_INT(f.fake.count, LNV_HOTKEYS_MAX);
    LNV_CHECK(state_of(&f, 7u) == LNV_ERR_NOT_FOUND && state_of(&f, 64u) == LNV_OK && state_of(&f, 1000u) == LNV_OK);
    fx_close(&f);
}

/* Keys that may be alone, and those that need CTRL, ALT or SUPER, with one of these. */
static void test_hotkeys_taken(void)
{
    static const struct { LnvKey key; LnvKeyMods mods; } good[] = {
        {F9, 0u}, {F9, LNV_MOD_SHIFT}, {LNV_KEY_FROM_SCANCODE(70u), 0u} /* Print Screen */, {LNV_KEY_FROM_SCANCODE(89u), 0u} /* keypad 1 */, {LNV_KEY_HOME, LNV_MOD_SUPER},
        {'r', LNV_MOD_CTRL}, {'R', LNV_MOD_ALT}, {'r', LNV_MOD_SUPER}, {'r', LNV_MOD_SHIFT | CA | LNV_MOD_SUPER}, {'1', LNV_MOD_CTRL}, {LNV_KEY_SPACE, LNV_MOD_ALT},
        {LNV_KEY_RETURN, LNV_MOD_CTRL}, {LNV_KEY_TAB, LNV_MOD_CTRL}, {LNV_KEY_ESCAPE, LNV_MOD_CTRL}, {LNV_KEY_BACKSPACE, LNV_MOD_CTRL}, {LNV_KEY_DELETE, LNV_MOD_CTRL},
        {0xE9u, LNV_MOD_CTRL}, {0x1F600u, LNV_MOD_CTRL}, {0x10FFFFu, LNV_MOD_CTRL}, {LNV_KEY_FROM_SCANCODE(511u), 0u}, {LNV_KEY_FROM_SCANCODE(1u), 0u},
    };
    static const struct { LnvKey from, to; } spelling[] = {
        {'R', 'r'}, {'A', 'a'}, {'Z', 'z'}, {'[', '['}, {'@', '@'}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RETURN), LNV_KEY_RETURN}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_ESCAPE), LNV_KEY_ESCAPE},
        {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_BACKSPACE), LNV_KEY_BACKSPACE}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_TAB), LNV_KEY_TAB},
        {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_SPACE), LNV_KEY_SPACE}, {LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_DELETE), LNV_KEY_DELETE},
    };
    Fx f;
    size_t i;
    if (!fx_open(&f)) return;
    for (i = 0u; i < LNV_ARRAY_COUNT(good); ++i) {
        const LnvHotkey h = hk(5u, good[i].key, good[i].mods, "x");
        const LnvResult r = lnv_platform_hotkeys_set(f.p, &h, 1u);
        if (r != LNV_OK || state_of(&f, 5u) != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "key 0x%x with 0x%x: %s", (unsigned)good[i].key, (unsigned)good[i].mods, lnv_result_name(r));
        LNV_CHECK(f.fake.count == 1u && f.fake.ours[0].mods == good[i].mods);
        LNV_CHECK(press(&f, good[i].key == 'R' ? (LnvKey)'r' : good[i].key, good[i].mods) && next_event(&f) == 5u);
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(spelling); ++i) {
        const LnvHotkey h = hk(5u, spelling[i].from, LNV_MOD_CTRL, "x");
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
        LNV_CHECK_EQ_INT(f.fake.ours[0].code, fake_code(&f.fake, spelling[i].to, LNV_MOD_CTRL));
    }
    fx_close(&f);
}

/* ---- Events, and a new list -------------------------------------------------------------------- */

static void test_hotkeys_events(void)
{
    LnvHotkey list[2];
    LnvEvent ev;
    Fx f;
    if (!fx_open(&f)) return;
    list[0] = hk(11u, 'a', CA, "a");
    list[1] = hk(22u, F9, 0u, "b");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    LNV_CHECK(press(&f, F9, 0u) && press(&f, 'a', CA) && press(&f, F9, 0u));
    LNV_CHECK(!press(&f, 'a', LNV_MOD_CTRL));
    LNV_CHECK(next_event(&f) == 22u && next_event(&f) == 11u && next_event(&f) == 22u && next_event(&f) == 0u);
    LNV_CHECK(!lnv_hotkeys_pressed_(f.p, 0u) && !lnv_hotkeys_pressed_(f.p, 3u) && next_event(&f) == 0u);
    LNV_CHECK(press(&f, F9, 0u));                          /* also ends a wait, which on real systems it would not by itself */
    LNV_CHECK(lnv_platform_wait_event(f.p, -1, &ev) && ev.type == LNV_EVENT_HOTKEY);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_HOTKEY), "HOTKEY") == 0 && strcmp(lnv_event_type_name(LNV_EVENT_HOTKEYS_CHANGED), "HOTKEYS_CHANGED") == 0);
    LNV_CHECK_EQ_INT(LNV_EVENT_HOTKEY, 0x608);
    LNV_CHECK_EQ_INT(LNV_EVENT_HOTKEYS_CHANGED, 0x609);
    fx_close(&f);
}

static uint32_t serial_of(Fx *f, LnvKey key, LnvKeyMods mods)
{
    const uint32_t code = fake_code(&f->fake, key, mods);
    uint32_t i;
    for (i = 0u; i < f->fake.count; ++i) {
        if (f->fake.ours[i].code == code && f->fake.ours[i].mods == mods) return f->fake.ours[i].serial;
    }
    return 0u;
}

static void test_hotkeys_replace(void)
{
    LnvHotkey list[3];
    uint32_t serial, serial_a, serial_b, serial_d, adds, removes;
    Fx f;
    if (!fx_open(&f)) return;
    list[0] = hk(1u, 'a', CA, "a");
    list[1] = hk(2u, 'b', CA, "b");
    list[2] = hk(3u, 'c', CA, "c");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK(press(&f, 'a', CA) && press(&f, 'b', CA) && press(&f, 'c', CA));
    adds = f.fake.adds;
    serial = f.fake.ours[0].serial;

    /* a stays, b gets another key, c goes, d is new. */
    list[0] = hk(4u, 'd', CA, "d");
    list[1] = hk(2u, 'b', LNV_MOD_CTRL, "b");
    list[2] = hk(1u, 'A', CA, "another-name");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK_EQ_INT(f.fake.adds, adds + 2u);
    LNV_CHECK_EQ_INT(f.fake.removes, 2);
    LNV_CHECK(f.fake.ours[0].serial == serial && f.fake.count == 3u);
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_OK && state_of(&f, 3u) == LNV_ERR_NOT_FOUND && state_of(&f, 4u) == LNV_OK);
    LNV_CHECK(next_event(&f) == 1u && next_event(&f) == 0u);   /* the presses of b and c meant something that is not there any more */
    LNV_CHECK(press(&f, 'b', LNV_MOD_CTRL) && !press(&f, 'b', CA) && !press(&f, 'c', CA) && next_event(&f) == 2u);

    /* The same keys, other ids: re-registered with fresh serials so late messages with the old serial are ignored; unchanged id stays. */
    LNV_CHECK(press(&f, 'a', CA) && press(&f, 'd', CA) && press(&f, 'b', LNV_MOD_CTRL));
    serial_a = serial_of(&f, 'a', CA);
    serial_b = serial_of(&f, 'b', LNV_MOD_CTRL);
    serial_d = serial_of(&f, 'd', CA);
    LNV_CHECK(serial_a != 0u && serial_b != 0u && serial_d != 0u);
    adds = f.fake.adds;
    removes = f.fake.removes;
    list[0].id = 1u;
    list[2].id = 4u;
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK_EQ_INT(f.fake.adds, adds + 2u);
    LNV_CHECK_EQ_INT(f.fake.removes, removes + 2u);
    LNV_CHECK(serial_of(&f, 'b', LNV_MOD_CTRL) == serial_b);
    LNV_CHECK(serial_of(&f, 'a', CA) != serial_a && serial_of(&f, 'd', CA) != serial_d);
    LNV_CHECK(!lnv_hotkeys_pressed_(f.p, serial_a) && !lnv_hotkeys_pressed_(f.p, serial_d));
    LNV_CHECK(next_event(&f) == 2u && next_event(&f) == 0u);
    LNV_CHECK(press(&f, 'a', CA) && press(&f, 'd', CA) && next_event(&f) == 4u && next_event(&f) == 1u);

    /* Nothing changes: nothing happens, and what was pressed stays. */
    adds = f.fake.adds;
    removes = f.fake.removes;
    LNV_CHECK(press(&f, 'a', CA));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK(f.fake.adds == adds && f.fake.removes == removes && next_event(&f) == 4u);

    LNV_CHECK(press(&f, 'a', CA));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    LNV_CHECK(f.fake.count == 0u && state_of(&f, 1u) == LNV_ERR_NOT_FOUND && next_event(&f) == 0u);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 0u));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK_EQ_INT(f.fake.count, 3);
    fx_close(&f);
}

/* Events of other kinds in the queue are not touched. */
static void test_hotkeys_other_events(void)
{
    const LnvHotkey h = hk(1u, 'a', CA, "a");
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    LnvEvent ev, got;
    Fx f;
    if (!fx_open(&f)) return;
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    wd = lnv_platform_window_desc_default();
    wd.title = "window";
    wd.width = wd.height = 100;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;   /* any one will do, nothing is drawn */
    wd.host_surface.window = &wd;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_USER;
    ev.u.user.code = 1;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));
    LNV_CHECK(press(&f, 'a', CA));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    LNV_CHECK(lnv_platform_poll_event(f.p, &got) && got.type == LNV_EVENT_USER && got.u.user.code == 1);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &got));
    {   /* a host may have its own hotkeys; the token is copied */
        char token[8] = "abc";
        ev.type = LNV_EVENT_HOTKEY;
        memset(&ev.u, 0, sizeof(ev.u));
        ev.u.hotkey.id = 9u;
        ev.u.hotkey.activation_token = token;
        LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));
        ev.u.hotkey.activation_token = NULL;
        LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));
        memset(token, 'x', sizeof(token) - 1u);
        LNV_CHECK(lnv_platform_poll_event(f.p, &got) && got.u.hotkey.id == 9u && got.u.hotkey.activation_token != NULL && strcmp(got.u.hotkey.activation_token, "abc") == 0);
        LNV_CHECK(lnv_platform_poll_event(f.p, &got) && got.u.hotkey.id == 9u && got.u.hotkey.activation_token == NULL);
        LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));   /* they belong to no window, also when it is there */
        ev.window_id = lnv_platform_window_id(window);
        LNV_CHECK_EQ_INT(lnv_platform_push_event(f.p, &ev), LNV_ERR_INVALID_ARGUMENT);
        ev.type = LNV_EVENT_HOTKEYS_CHANGED;
        LNV_CHECK_EQ_INT(lnv_platform_push_event(f.p, &ev), LNV_ERR_INVALID_ARGUMENT);
        lnv_platform_window_destroy(window);
    }
    fx_close(&f);
}

/* ---- Hotkeys that do not work -------------------------------------------------------------------- */

static void test_hotkeys_of_others(void)
{
    LnvHotkey list[3];
    uint32_t adds;
    Fx f;
    if (!fx_open(&f)) return;
    f.fake.others[0].code = fake_code(&f.fake, 'b', CA);
    f.fake.others[0].mods = CA;
    f.fake.other_count = 1u;
    f.fake.missing = 'c';
    list[0] = hk(1u, 'a', CA, "a");
    list[1] = hk(2u, 'b', CA, "b");
    list[2] = hk(3u, 'c', CA, "c");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_ERR_ALREADY_EXISTS && state_of(&f, 3u) == LNV_ERR_UNSUPPORTED);
    LNV_CHECK(!lnv_hotkeys_pressed_(f.p, 0u));             /* 0 is what those have that are not registered */
    LNV_CHECK_EQ_INT(f.fake.adds, 2);                      /* a key that the keyboard does not have never gets there */
    LNV_CHECK_EQ_INT(f.fake.count, 1);
    adds = f.fake.adds;
    f.fake.other_count = 0u;                               /* the other program has ended; the user presses "Apply" once more */
    f.fake.missing = LNV_KEY_UNKNOWN;
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_OK && state_of(&f, 3u) == LNV_OK);
    LNV_CHECK_EQ_INT(f.fake.adds, adds + 2u);
    LNV_CHECK(press(&f, 'b', CA) && next_event(&f) == 2u);
    f.fake.result = LNV_ERR_IO;
    list[0] = hk(1u, 'x', CA, "a");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 1u));
    LNV_CHECK(state_of(&f, 1u) == LNV_ERR_IO && f.fake.count == 0u);
    f.fake.result = LNV_OK;
    f.fake.shifted = '!';                                  /* two characters on one key */
    f.fake.unshifted = '1';
    adds = f.fake.adds;
    list[0] = hk(1u, '1', CA, "a");
    list[1] = hk(2u, '!', CA, "b");
    list[2] = hk(3u, '!', LNV_MOD_CTRL, "c");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_ERR_ALREADY_EXISTS && state_of(&f, 3u) == LNV_OK && f.fake.adds == adds + 2u);
    LNV_CHECK(press(&f, '1', CA) && next_event(&f) == 1u && next_event(&f) == 0u);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list + 1, 2u));   /* the first makes room */
    LNV_CHECK(state_of(&f, 2u) == LNV_OK && state_of(&f, 3u) == LNV_OK && f.fake.count == 2u);
    fx_close(&f);
}

/* ---- Another keyboard layout ---------------------------------------------------------------------- */

static void layout(Fx *f)
{
    LNV_REQUIRE(f->p->hotkeys != NULL);
    f->p->hotkeys_layout_changed(f->p);
}

static void test_hotkeys_layout(void)
{
    LnvHotkey list[3];
    uint32_t adds, removes, i;
    Fx f;
    if (!fx_open(&f)) return;
    list[0] = hk(1u, 'y', CA, "y");
    list[1] = hk(2u, 'z', CA, "z");
    list[2] = hk(3u, F9, 0u, "f");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    memset(list, 0, sizeof(list));                         /* it has its own copy */
    LNV_CHECK(press(&f, 'y', CA));
    adds = f.fake.adds;
    removes = f.fake.removes;

    layout(&f);                                            /* the same keyboard */
    LNV_CHECK(f.fake.adds == adds && f.fake.removes == removes);

    f.fake.swap_a = 'y';                                   /* German: y and z change places. Neither may find its place taken */
    f.fake.swap_b = 'z';
    layout(&f);
    LNV_CHECK(f.fake.adds == adds + 2u && f.fake.removes == removes + 2u && f.fake.count == 3u);
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_OK && state_of(&f, 3u) == LNV_OK);
    LNV_CHECK(next_event(&f) == 1u && next_event(&f) == 0u);   /* pressed before; no hotkey works better or worse now */
    LNV_CHECK(press(&f, 'y', CA) && next_event(&f) == 1u && press(&f, 'z', CA) && next_event(&f) == 2u);

    f.fake.missing = 'y';                                  /* a layout without y */
    layout(&f);
    LNV_CHECK(state_of(&f, 1u) == LNV_ERR_UNSUPPORTED && state_of(&f, 2u) == LNV_OK && f.fake.count == 2u);
    LNV_CHECK(next_event(&f) == 1000u && next_event(&f) == 0u);
    layout(&f);
    LNV_CHECK(next_event(&f) == 0u);
    f.fake.missing = LNV_KEY_UNKNOWN;
    layout(&f);
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && next_event(&f) == 1000u && next_event(&f) == 0u);

    adds = f.fake.adds;                                    /* the system wants all of them again */
    f.fake.forget = true;
    layout(&f);
    LNV_CHECK(f.fake.adds == adds + 3u && f.fake.count == 3u && next_event(&f) == 0u);
    for (i = 1u; i <= 3u; ++i) LNV_CHECK(state_of(&f, i) == LNV_OK);
    fx_close(&f);
}

/* What another program had stays so, also when the layout changes; it is tried again where the key is now. */
static void test_hotkeys_layout_of_others(void)
{
    const LnvHotkey h = hk(1u, 'y', CA, "y");
    Fx f;
    if (!fx_open(&f)) return;
    f.fake.others[0].code = fake_code(&f.fake, 'y', CA);
    f.fake.others[0].mods = CA;
    f.fake.other_count = 1u;
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    LNV_CHECK(state_of(&f, 1u) == LNV_ERR_ALREADY_EXISTS);
    layout(&f);
    LNV_CHECK(f.fake.adds == 1u && next_event(&f) == 0u);
    f.fake.swap_a = 'y';
    f.fake.swap_b = 'z';
    layout(&f);
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && f.fake.adds == 2u && f.fake.removes == 0u && next_event(&f) == 1000u);
    fx_close(&f);
}

/* 1 and ! are on one key, and on two in the next layout, where ! is still in its old place. */
static void test_hotkeys_layout_makes_room(void)
{
    LnvHotkey list[2];
    Fx f;
    if (!fx_open(&f)) return;
    f.fake.shifted = '!';
    f.fake.unshifted = '1';
    list[0] = hk(1u, '1', CA, "a");
    list[1] = hk(2u, '!', CA, "b");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_ERR_ALREADY_EXISTS);
    f.fake.unshifted = '5';
    f.fake.swap_a = '1';
    f.fake.swap_b = '5';
    layout(&f);
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_OK && f.fake.count == 2u && next_event(&f) == 1000u && next_event(&f) == 0u);
    LNV_CHECK(press(&f, '!', CA) && next_event(&f) == 2u && press(&f, '1', CA) && next_event(&f) == 1u);
    fx_close(&f);
}

/* ---- Memory, numbers, threads ----------------------------------------------------------------------- */

static void test_hotkeys_no_memory(void)
{
    const LnvHotkey h = hk(1u, 'a', CA, "a");
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    int fail;
    Fx f;
    if (!fx_open(&f)) return;
    for (fail = 0; fail < 8 && r != LNV_OK; ++fail) {
        lnv_tracking_allocator_fail_after(&f.tr, fail);
        r = lnv_platform_hotkeys_set(f.p, &h, 1u);
        lnv_tracking_allocator_fail_after(&f.tr, -1);
        if (r != LNV_OK) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(f.p->hotkeys == NULL && f.fake.adds == 0u && state_of(&f, 1u) == LNV_ERR_NOT_FOUND);
        }
    }
    LNV_CHECK(fail >= 2 && state_of(&f, 1u) == LNV_OK);
    lnv_tracking_allocator_fail_after(&f.tr, 0);           /* no other list needs memory */
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    lnv_vec_destroy(&f.p->queue);                          /* the queue must grow and cannot: the press is lost, nothing else */
    lnv_vec_init(&f.p->queue, &f.tr.iface, sizeof(LnvQueuedEvent_), LNV_ALIGNOF(LnvQueuedEvent_));
    f.p->head = 0u;
    LNV_CHECK(press(&f, 'a', CA));
    lnv_tracking_allocator_fail_after(&f.tr, -1);
    LNV_CHECK_EQ_INT(next_event(&f), 0);
    LNV_CHECK(press(&f, 'a', CA));
    LNV_CHECK_EQ_INT(next_event(&f), 1);
    fx_close(&f);
}

/* After many changes the numbers begin again. The one hotkey that has been there all the time keeps its own. */
static void test_hotkeys_numbers(void)
{
    LnvHotkey list[2];
    uint32_t i, first, last = 0u, bad = 0u, again = 0u;
    Fx f;
    if (!fx_open(&f)) return;
    list[0] = hk(1u, 'a', CA, "a");
    list[1] = hk(2u, 'b', CA, "b");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    first = f.fake.ours[0].serial;
    for (i = 0u; i < LNV_HOTKEY_SERIAL_MAX_ + 5u; ++i) {
        list[1].key = i % 2u == 0u ? (LnvKey)'c' : (LnvKey)'b';
        if (lnv_platform_hotkeys_set(f.p, list, 2u) != LNV_OK || f.fake.count != 2u || f.fake.ours[0].serial != first || f.fake.ours[1].serial == last) ++bad;
        if (f.fake.ours[1].serial < last) ++again;
        last = f.fake.ours[1].serial;
    }
    LNV_CHECK_EQ_INT(bad, 0);
    LNV_CHECK_EQ_INT(again, 1);
    fx_close(&f);
}

typedef struct OtherThread { LnvPlatform *p; LnvResult set, state; } OtherThread;

static void other_thread(void *user)
{
    OtherThread *t = (OtherThread *)user;
    LnvHotkeyState s = lnv_hotkey_state_default();
    t->set = lnv_platform_hotkeys_set(t->p, NULL, 0u);
    t->state = lnv_platform_hotkey_state(t->p, 1u, &s);
}

static void test_hotkeys_state(void)
{
    const LnvHotkey h = hk(1u, 'a', CA, "a");
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvHotkeyState s = lnv_hotkey_state_default();
    struct { LnvHotkeyState s; char more[16]; } later;
    LnvThread *t = NULL;
    OtherThread other;
    Fake fake;
    LNV_CHECK(s.size == sizeof(s) && s.result == LNV_OK && s.trigger[0] == '\0' && sizeof(s.trigger) == 128u);
    memset(&fake, 0, sizeof(fake));
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK && lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_hotkeys_set(p, &h, 1u), LNV_ERR_UNSUPPORTED);   /* the host backend itself */
    LNV_CHECK_OK(lnv_platform_hotkeys_set(p, NULL, 0u));
    LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(p, 1u, &s), LNV_ERR_NOT_FOUND);
    lnv_hotkeys_use_for_test_(&g_fake, &fake);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(p, &h, 1u));
    LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(NULL, 1u, &s), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(p, 1u, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(p, 0u, &s), LNV_ERR_NOT_FOUND);
    s.size = 4u;
    LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(p, 1u, &s), LNV_ERR_INVALID_ARGUMENT);
    s.size = 12u;                                          /* only that much is written */
    s.result = LNV_ERR_IO;
    memset(s.trigger, 'x', sizeof(s.trigger));
    LNV_CHECK_OK(lnv_platform_hotkey_state(p, 1u, &s));
    LNV_CHECK(s.size == 12u && s.result == LNV_OK && s.trigger[0] == '\0' && s.trigger[4] == 'x');
    memset(&later, 'x', sizeof(later));                    /* a program that was built with a later version: the rest is its own */
    later.s.size = (uint32_t)sizeof(later);
    LNV_CHECK_OK(lnv_platform_hotkey_state(p, 1u, &later.s));
    LNV_CHECK(later.s.size == sizeof(later) && later.s.result == LNV_OK && later.more[0] == 'x' && later.more[15] == 'x');
    s.result = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(p, 2u, &s), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(s.result, LNV_ERR_IO);
    other.p = p;
    other.set = other.state = LNV_OK;
    LNV_CHECK_OK(lnv_thread_create(NULL, other_thread, &other, "hotkeys", &t));
    lnv_thread_join(t);
    LNV_CHECK_EQ_INT(other.set, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(other.state, LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(fake.count, 1);
    lnv_platform_destroy(p);
    lnv_hotkeys_use_for_test_(NULL, NULL);
    lnv_context_destroy(ctx);
    LNV_CHECK(fake.count == 0u && fake.closes == 1u && fake.bad == 0u);
}

#if defined(_WIN32)
static uint32_t fake_win32_code_(void *state, LnvKey key, LnvKeyMods mods)
{
    LNV_UNUSED(state);
    return lnv_win32_hotkey_code_(key, mods);
}
#else
static uint32_t fake_mod_code_(void *state, LnvKey key, LnvKeyMods mods)
{
    LNV_UNUSED(state);
    if (key == LNV_KEY_FROM_SCANCODE(72u) && (mods & LNV_MOD_CTRL) != 0u) return 0x03u;
    if (key == LNV_KEY_FROM_SCANCODE(72u)) return 0x13u;
    return key ^ 0x5000u;
}
#endif

/* KI-2129: Windows reports Ctrl+Pause as VK_CANCEL (0x03), not VK_PAUSE (0x13); verify via fake system without registering OS hotkeys. */
static void test_hotkeys_ctrl_pause(void)
{
    static const LnvHotkeySystem_ sys = {
#if defined(_WIN32)
        fake_win32_code_,
#else
        fake_mod_code_,
#endif
        fake_add, fake_remove, fake_layout_changed, fake_close
    };
    const LnvKey k_pause = LNV_KEY_FROM_SCANCODE(72u); /* USB/SDL scancode 72 = Pause */
    LnvHotkey list[4];
    Fx f;
    uint32_t i;
    if (!fx_open(&f)) return;
    lnv_hotkeys_use_for_test_(&sys, &f.fake);

    list[0] = hk(1u, k_pause, 0u, "pause");
    list[1] = hk(2u, k_pause, LNV_MOD_ALT, "alt_pause");
    list[2] = hk(3u, k_pause, LNV_MOD_CTRL, "ctrl_pause");
    list[3] = hk(4u, k_pause, LNV_MOD_CTRL | LNV_MOD_SHIFT, "ctrl_shift_pause");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 4u));
    LNV_CHECK_EQ_INT(f.fake.count, 4);
    for (i = 0u; i < 4u; ++i) LNV_CHECK_EQ_INT(state_of(&f, i + 1u), LNV_OK);

    /* Without Ctrl -> VK_PAUSE (0x13); with Ctrl -> VK_CANCEL (0x03). */
    LNV_CHECK(fake_find(f.fake.ours, f.fake.count, 0x13u, 0u));
    LNV_CHECK(fake_find(f.fake.ours, f.fake.count, 0x13u, LNV_MOD_ALT));
    LNV_CHECK(fake_find(f.fake.ours, f.fake.count, 0x03u, LNV_MOD_CTRL));
    LNV_CHECK(fake_find(f.fake.ours, f.fake.count, 0x03u, LNV_MOD_CTRL | LNV_MOD_SHIFT));
    LNV_CHECK(!fake_find(f.fake.ours, f.fake.count, 0x13u, LNV_MOD_CTRL));
    fx_close(&f);
}

#if defined(_WIN32)
typedef struct FakeWin32Hk_ {
    uintptr_t hkl;
    FakeKey ours[LNV_HOTKEYS_MAX];
    uint32_t count;
    uint32_t regs, unregs, bad;
} FakeWin32Hk_;

static void *fw32_active_layout_(void *user)
{
    return (void *)((const FakeWin32Hk_ *)user)->hkl;
}

/* Layout 1 (US-like): ';' -> 0xBA, '/' -> 0xBF.
 * Layout 2 (DE-like): ';' -> 0xBC (Shift+,), '/' -> 0x37 (Shift+7).
 * Layout 3 (missing ';'): ';' -> -1, '/' -> 0xBF. */
static int16_t fw32_vk_scan_(uint16_t ch, void *layout, void *user)
{
    const uintptr_t id = (uintptr_t)layout;
    LNV_UNUSED(user);
    if (ch == (uint16_t)';') {
        if (id == 1u) return 0x00BA;
        if (id == 2u) return 0x01BC;
        return -1;
    }
    if (ch == (uint16_t)'/') {
        if (id == 2u) return 0x0137;
        return 0x00BF;
    }
    return -1;
}

static LnvResult fw32_reg_(uint32_t serial, uint32_t code, LnvKeyMods mods, void *user)
{
    FakeWin32Hk_ *fw = (FakeWin32Hk_ *)user;
    ++fw->regs;
    if (serial == 0u || code == 0u || fw->count >= LNV_HOTKEYS_MAX || fake_find(fw->ours, fw->count, code, mods)) {
        ++fw->bad;
        return LNV_ERR_ALREADY_EXISTS;
    }
    fw->ours[fw->count].serial = serial;
    fw->ours[fw->count].code = code;
    fw->ours[fw->count].mods = mods;
    ++fw->count;
    return LNV_OK;
}

static void fw32_unreg_(uint32_t serial, void *user)
{
    FakeWin32Hk_ *fw = (FakeWin32Hk_ *)user;
    uint32_t i;
    ++fw->unregs;
    for (i = 0u; i < fw->count && fw->ours[i].serial != serial; ++i) {}
    if (i == fw->count) {
        ++fw->bad;
        return;
    }
    fw->ours[i] = fw->ours[--fw->count];
}

static uint32_t fw32_serial_for_vk_(const FakeWin32Hk_ *fw, uint32_t code, LnvKeyMods mods)
{
    uint32_t i;
    for (i = 0u; i < fw->count; ++i) {
        if (fw->ours[i].code == code && fw->ours[i].mods == mods) return fw->ours[i].serial;
    }
    return 0u;
}

/* KI-2127: Windows sends no WM_INPUTLANGCHANGE to unfocused apps; check the foreground layout when
 * any hotkey arrives so punctuation hotkeys follow layout switches made in another application. */
static void test_hotkeys_win32_layout_on_press(void)
{
    static const LnvWin32HotkeyOps_ k_ops = {fw32_active_layout_, fw32_vk_scan_, fw32_reg_, fw32_unreg_};
    const LnvHotkeySystem_ *sys = NULL;
    void *st = NULL;
    FakeWin32Hk_ fw;
    LnvHotkey list[2];
    Fx f;
    uint32_t ser_a, ser_semi_old, ser_semi_new;

    if (!fx_open(&f)) return;
    memset(&fw, 0, sizeof(fw));
    fw.hkl = 1u; /* US-like */
    LNV_REQUIRE(lnv_win32_hotkeys_open_for_test_(f.p, &k_ops, &fw, &sys, &st) == LNV_OK);
    lnv_hotkeys_use_for_test_(sys, st);

    list[0] = hk(1u, 'a', CA, "letter_a");
    list[1] = hk(2u, ';', CA, "semi");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    LNV_CHECK_EQ_INT(fw.count, 2);
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_OK);
    ser_a = fw32_serial_for_vk_(&fw, 'A', CA);
    ser_semi_old = fw32_serial_for_vk_(&fw, 0xBAu, CA);
    LNV_CHECK(ser_a != 0u && ser_semi_old != 0u);

    /* User switches layout in another program (no WM_INPUTLANGCHANGE to us). */
    fw.hkl = 2u; /* DE-like: ';' moves from 0xBA to 0xBC */
    /* Pressing unchanged 'a' refreshes layout, dispatches 'a', and moves ';' to 0xBC. */
    LNV_CHECK(lnv_win32_hotkeys_deliver_for_test_(f.p, ser_a));
    LNV_CHECK_EQ_INT(next_event(&f), 1u);
    LNV_CHECK_EQ_INT(next_event(&f), 0u);
    LNV_CHECK(fw32_serial_for_vk_(&fw, 'A', CA) == ser_a);
    LNV_CHECK(fw32_serial_for_vk_(&fw, 0xBAu, CA) == 0u);
    ser_semi_new = fw32_serial_for_vk_(&fw, 0xBCu, CA);
    LNV_CHECK(ser_semi_new != 0u && ser_semi_new != ser_semi_old);
    LNV_CHECK(lnv_win32_hotkeys_deliver_for_test_(f.p, ser_semi_new));
    LNV_CHECK_EQ_INT(next_event(&f), 2u);

    /* Switch back to layout 1 and press the stale 0xBC physical key: must move ';' back to 0xBA
     * WITHOUT falsely firing ';' for the stale key press, then pressing 0xBA fires ';'. */
    fw.hkl = 1u;
    LNV_CHECK(!lnv_win32_hotkeys_deliver_for_test_(f.p, ser_semi_new));
    LNV_CHECK_EQ_INT(next_event(&f), 0u);
    ser_semi_old = fw32_serial_for_vk_(&fw, 0xBAu, CA);
    LNV_CHECK(ser_semi_old != 0u && fw32_serial_for_vk_(&fw, 0xBCu, CA) == 0u);
    LNV_CHECK(lnv_win32_hotkeys_deliver_for_test_(f.p, ser_semi_old));
    LNV_CHECK_EQ_INT(next_event(&f), 2u);

    /* Switch to layout 3 where ';' does not exist: pressing 'a' updates ';' to UNSUPPORTED and queues HOTKEYS_CHANGED. */
    fw.hkl = 3u;
    LNV_CHECK(lnv_win32_hotkeys_deliver_for_test_(f.p, ser_a));
    LNV_CHECK_EQ_INT(state_of(&f, 2u), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(fw.count, 1);
    {
        uint32_t ev1 = next_event(&f), ev2 = next_event(&f);
        LNV_CHECK((ev1 == 1000u && ev2 == 1u) || (ev1 == 1u && ev2 == 1000u));
    }
    LNV_CHECK_EQ_INT(next_event(&f), 0u);

    /* Switch back to layout 1: pressing 'a' restores ';' to LNV_OK and queues HOTKEYS_CHANGED. */
    fw.hkl = 1u;
    LNV_CHECK(lnv_win32_hotkeys_deliver_for_test_(f.p, ser_a));
    LNV_CHECK_EQ_INT(state_of(&f, 2u), LNV_OK);
    LNV_CHECK(fw32_serial_for_vk_(&fw, 0xBAu, CA) != 0u);
    {
        uint32_t ev1 = next_event(&f), ev2 = next_event(&f);
        LNV_CHECK((ev1 == 1000u && ev2 == 1u) || (ev1 == 1u && ev2 == 1000u));
    }

    LNV_CHECK_EQ_INT(fw.bad, 0);
    {
        LnvAllocStats st_mem;
        lnv_platform_destroy(f.p);
        lnv_context_destroy(f.ctx);
        lnv_hotkeys_use_for_test_(NULL, NULL);
        LNV_CHECK_EQ_INT(fw.count, 0);
        LNV_CHECK_EQ_INT(fw.bad, 0);
        lnv_tracking_allocator_stats(&f.tr, &st_mem);
        LNV_CHECK_EQ_U64(st_mem.live_count, 0u);
        lnv_tracking_allocator_destroy(&f.tr);
    }
}
#endif

LNV_TEST_SUITE(platform_hotkeys) = {
    {"platform.hotkeys.refused", test_hotkeys_refused},
    {"platform.hotkeys.taken", test_hotkeys_taken},
    {"platform.hotkeys.events", test_hotkeys_events},
    {"platform.hotkeys.replace", test_hotkeys_replace},
    {"platform.hotkeys.other_events", test_hotkeys_other_events},
    {"platform.hotkeys.of_others", test_hotkeys_of_others},
    {"platform.hotkeys.layout", test_hotkeys_layout},
    {"platform.hotkeys.layout_of_others", test_hotkeys_layout_of_others},
    {"platform.hotkeys.layout_makes_room", test_hotkeys_layout_makes_room},
    {"platform.hotkeys.no_memory", test_hotkeys_no_memory},
    {"platform.hotkeys.numbers", test_hotkeys_numbers},
    {"platform.hotkeys.state", test_hotkeys_state},
    {"platform.hotkeys.ctrl_pause", test_hotkeys_ctrl_pause},
#if defined(_WIN32)
    {"platform.hotkeys.win32_layout_on_press", test_hotkeys_win32_layout_on_press},
#endif
};
LNV_TEST_SUITE_COUNT(platform_hotkeys);
