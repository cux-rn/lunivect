/*
 * Lunivect Platform - tests: global hotkeys of the real systems (RFC-0042 section 5), and the X11 event hook that they share.
 * SPDX-License-Identifier: MIT
 *
 * A registered hotkey is taken away from everything else on the computer, so this happens only with LNV_TEST_HOTKEYS=1: CI
 * sets it. On Linux run it under Xvfb; a second connection to the server plays the user (XTest) and the other program.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L   /* setenv */
#endif
#include "lnv_test.h"

#include "hotkeys_internal.h"
#include "platform_internal.h"
#include "x11_internal.h"

#include <SDL3/SDL.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#elif defined(LNV_PLATFORM_MACOS)
#  include <Carbon/Carbon.h>
#elif defined(LNV_PLATFORM_LINUX)
#  include <dlfcn.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define F(n) LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1 + (n) - 1u)
#define CA   (LNV_MOD_CTRL | LNV_MOD_ALT)

typedef struct Hx {
    LnvContext *ctx;
    LnvPlatform *p;
} Hx;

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

static bool hx_open(Hx *f)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvResult r;
    memset(f, 0, sizeof(*f));
    LNV_CHECK_OK(lnv_context_create(NULL, &f->ctx));
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    r = lnv_platform_create(f->ctx, &pd, &f->p);
    if (r == LNV_OK) return true;
    if (r != LNV_ERR_UNSUPPORTED || getenv("LNV_TEST_PLATFORM_OPTIONAL") == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "no SDL3 platform: %s", lnv_context_last_error(f->ctx));
    } else {
        printf("  SKIP: %s\n", lnv_context_last_error(f->ctx));
    }
    lnv_context_destroy(f->ctx);
    return false;
}

static void hx_close(Hx *f)
{
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
}

static LnvResult state_of(const Hx *f, uint32_t id)
{
    LnvHotkeyState s = lnv_hotkey_state_default();
    const LnvResult r = lnv_platform_hotkey_state(f->p, id, &s);
    LNV_CHECK_OK(r);
    return s.result;
}

#if !defined(__ANDROID__) && !(defined(__APPLE__) && !defined(LNV_PLATFORM_MACOS))
static bool allowed(void)
{
    const char *const v = getenv("LNV_TEST_HOTKEYS");
    if (v != NULL && v[0] == '1') return true;
    printf("  SKIP: LNV_TEST_HOTKEYS is not 1, so no real hotkey is registered\n");
    return false;
}

/* The id of the next hotkey event, 1000 for LNV_EVENT_HOTKEYS_CHANGED, 0 if none comes. A window must not see the key as well
 * (but it does see Ctrl and Alt). */
static uint32_t wait_hotkey(Hx *f, int ms)
{
    const int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    LnvEvent ev;
    while (lnv_time_now_ns() < end) {
        if (!lnv_platform_wait_event(f->p, 10 * LNV_NS_PER_MS, &ev)) continue;
        if (ev.type == LNV_EVENT_HOTKEY) {
            LNV_CHECK(ev.window_id == 0u && ev.timestamp_ns != 0 && ev.u.hotkey.activation_token == NULL);
            return ev.u.hotkey.id;
        }
        if (ev.type == LNV_EVENT_HOTKEYS_CHANGED) return 1000u;
        if ((ev.type == LNV_EVENT_KEY_DOWN || ev.type == LNV_EVENT_KEY_UP) && ev.u.key.key == 'k') lnv_test_fail(__FILE__, __LINE__, "the window got the key");
    }
    return 0u;
}
#endif

#if defined(_WIN32) || (defined(LNV_PLATFORM_LINUX) && !defined(__ANDROID__))
/* A program with a window that waits must wake up, although SDL has no event for a hotkey. Call it when one has been pressed. */
static void check_wakes(Hx *f, uint32_t id)
{
    const int64_t begin = lnv_time_now_ns();
    LnvEvent ev;
    LNV_CHECK(lnv_platform_wait_event(f->p, 10000 * LNV_NS_PER_MS, &ev) && ev.type == LNV_EVENT_HOTKEY && ev.u.hotkey.id == id);
    LNV_CHECK(lnv_time_now_ns() - begin < 5000 * LNV_NS_PER_MS);
}
#endif

/* There is no display with this driver, so nothing that could have a hotkey. */
static void test_no_display(void)
{
    /* Scancode 116 has no OS key code, so even a regression cannot grab a real host key. */
    const LnvHotkey h = hk(1u, LNV_KEY_FROM_SCANCODE(116u), CA, "a");
    Hx f;
    (void)SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
    if (hx_open(&f)) {
        LnvHotkeyState s = lnv_hotkey_state_default();
        LNV_CHECK_EQ_INT(lnv_platform_hotkeys_set(f.p, &h, 1u), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(f.p, 1u, &s), LNV_ERR_NOT_FOUND);
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
        hx_close(&f);
    }
#if defined(LNV_PLATFORM_LINUX) && !defined(__ANDROID__)
    {
        /* Wayland session env vars must not turn a headless dummy driver into the Wayland stub. */
        char before_w[256], before_s[256];
        const char *const old_w = getenv("WAYLAND_DISPLAY"), *const old_s = getenv("XDG_SESSION_TYPE");
        const bool had_w = old_w != NULL && strlen(old_w) < sizeof(before_w);
        const bool had_s = old_s != NULL && strlen(old_s) < sizeof(before_s);
        if (had_w) memcpy(before_w, old_w, strlen(old_w) + 1u);
        if (had_s) memcpy(before_s, old_s, strlen(old_s) + 1u);
        (void)setenv("WAYLAND_DISPLAY", "wayland-0", 1);
        (void)setenv("XDG_SESSION_TYPE", "wayland", 1);
        /* SDL_Quit inside the first hx_close clears hints; re-apply dummy before reopening. */
        (void)SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
        if (hx_open(&f)) {
            LnvHotkeyState s = lnv_hotkey_state_default();
            LNV_CHECK_EQ_INT(lnv_platform_hotkeys_set(f.p, &h, 1u), LNV_ERR_UNSUPPORTED);
            LNV_CHECK_EQ_INT(lnv_platform_hotkey_state(f.p, 1u, &s), LNV_ERR_NOT_FOUND);
            LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
            hx_close(&f);
        }
        if (had_w) (void)setenv("WAYLAND_DISPLAY", before_w, 1);
        else (void)unsetenv("WAYLAND_DISPLAY");
        if (had_s) (void)setenv("XDG_SESSION_TYPE", before_s, 1);
        else (void)unsetenv("XDG_SESSION_TYPE");
    }
#endif
    (void)SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
}

/* ==== Windows ================================================================================== */

#if defined(_WIN32)
static void test_win32_codes(void)
{
    static const struct { LnvKey key; uint32_t vk; } same[] = {
        {'a', 'A'}, {'z', 'Z'}, {'0', '0'}, {'9', '9'}, {LNV_KEY_RETURN, VK_RETURN}, {LNV_KEY_ESCAPE, VK_ESCAPE}, {LNV_KEY_BACKSPACE, VK_BACK}, {LNV_KEY_TAB, VK_TAB},
        {LNV_KEY_SPACE, VK_SPACE}, {LNV_KEY_DELETE, VK_DELETE}, {F(1), VK_F1}, {F(12), VK_F12}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_F13), VK_F13},
        {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_F24), VK_F24}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_PRINTSCREEN), VK_SNAPSHOT}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_SCROLLLOCK), VK_SCROLL},
        {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_PAUSE), VK_PAUSE}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_INSERT), VK_INSERT}, {LNV_KEY_HOME, VK_HOME}, {LNV_KEY_END, VK_END},
        {LNV_KEY_PAGEUP, VK_PRIOR}, {LNV_KEY_PAGEDOWN, VK_NEXT}, {LNV_KEY_LEFT, VK_LEFT}, {LNV_KEY_RIGHT, VK_RIGHT}, {LNV_KEY_UP, VK_UP}, {LNV_KEY_DOWN, VK_DOWN},
        {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_NUMLOCKCLEAR), VK_NUMLOCK}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_DIVIDE), VK_DIVIDE},
        {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_MULTIPLY), VK_MULTIPLY}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_MINUS), VK_SUBTRACT}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_PLUS), VK_ADD},
        {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_1), VK_NUMPAD1}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_9), VK_NUMPAD9}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_0), VK_NUMPAD0},
        {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_PERIOD), VK_DECIMAL}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_APPLICATION), VK_APPS},
        /* none */
        {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_KP_ENTER), 0u}, {LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_NONUSBACKSLASH), 0u}, {LNV_KEY_FROM_SCANCODE(102u), 0u}, {LNV_KEY_FROM_SCANCODE(103u), 0u},
        {LNV_KEY_FROM_SCANCODE(116u), 0u}, {LNV_KEY_FROM_SCANCODE(4u), 0u}, {LNV_KEY_FROM_SCANCODE(69u + 512u), 0u}, {0x4E2Du, 0u}, {0x1F600u, 0u}, {0x10041u, 0u},
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(same); ++i) {
        const uint32_t vk = lnv_win32_hotkey_code_(same[i].key, 0u);
        if (vk != same[i].vk) lnv_test_failf(__FILE__, __LINE__, "key 0x%x: %u, not %u", (unsigned)same[i].key, (unsigned)vk, (unsigned)same[i].vk);
    }
    LNV_CHECK_EQ_INT(lnv_win32_hotkey_code_(LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_PAUSE), LNV_MOD_CTRL), VK_CANCEL);
    LNV_CHECK_EQ_INT(lnv_win32_hotkey_code_(LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_PAUSE), LNV_MOD_ALT), VK_PAUSE);
    /* Every layout has a full stop, with or without Shift. The modifiers that VkKeyScanW returns in the high byte are not in the key. */
    LNV_CHECK(lnv_win32_hotkey_code_('.', 0u) != 0u && lnv_win32_hotkey_code_('.', 0u) < 0x100u && lnv_win32_hotkey_code_('?', 0u) < 0x100u);
}

static void test_win32(void)
{
    LnvHotkey list[2];
    HWND window;
    Hx f;
    if (!allowed() || !hx_open(&f)) return;
    list[0] = hk(7u, LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_F23), CA | LNV_MOD_SHIFT, "a");
    list[1] = hk(8u, 'j', CA | LNV_MOD_SHIFT | LNV_MOD_SUPER, "b");
    LNV_REQUIRE(RegisterHotKey(NULL, 1, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN, 'J'));   /* as if another program had it */
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    LNV_CHECK_EQ_INT(state_of(&f, 7u), LNV_OK);
    LNV_CHECK_EQ_INT(state_of(&f, 8u), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(!RegisterHotKey(NULL, 2, MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_F23) && GetLastError() == ERROR_HOTKEY_ALREADY_REGISTERED);
    window = (HWND)lnv_win32_hotkeys_window_for_test_(f.p);
    LNV_REQUIRE(window != NULL);
    LNV_CHECK(PostMessageW(window, WM_HOTKEY, 1, MAKELPARAM(MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_F23)));
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 2000), 7);
    LNV_CHECK(PostMessageW(window, WM_HOTKEY, 1, 0));
    check_wakes(&f, 7u);
    LNV_CHECK(PostMessageW(window, WM_HOTKEY, 77, 0) && PostMessageW(window, WM_HOTKEY, 0, 0));   /* numbers that nobody has */
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 100), 0);
    LNV_CHECK(UnregisterHotKey(NULL, 1));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    LNV_CHECK(state_of(&f, 7u) == LNV_OK && state_of(&f, 8u) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list + 1, 1u));
    LNV_CHECK(RegisterHotKey(NULL, 2, MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_F23) && UnregisterHotKey(NULL, 2));
    hx_close(&f);
    LNV_CHECK(RegisterHotKey(NULL, 1, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN, 'J') && UnregisterHotKey(NULL, 1));
    LNV_CHECK(!IsWindow(window));
}
#endif

/* ==== macOS ==================================================================================== */

#if defined(LNV_PLATFORM_MACOS)
/* What the window server sends when the user presses a hotkey. */
static OSStatus mac_press(UInt32 signature, uint32_t serial)
{
    EventRef event = NULL;
    EventHotKeyID id;
    OSStatus status;
    id.signature = signature;
    id.id = serial;
    LNV_CHECK(CreateEvent(NULL, kEventClassKeyboard, kEventHotKeyPressed, 0, kEventAttributeNone, &event) == noErr);
    LNV_CHECK(SetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, sizeof(id), &id) == noErr);
    status = SendEventToEventTarget(event, GetApplicationEventTarget());
    ReleaseEvent(event);
    return status;
}

static void test_macos(void)
{
    LnvHotkey list[4];
    Hx f;
    int round;
    if (!allowed() || !hx_open(&f)) return;
    list[0] = hk(7u, F(9), CA | LNV_MOD_SHIFT, "a");
    list[1] = hk(8u, 'j', CA | LNV_MOD_SHIFT | LNV_MOD_SUPER, "b");
    list[2] = hk(9u, LNV_KEY_SPACE, CA | LNV_MOD_SHIFT, "c");
    list[3] = hk(10u, 0x4E2Du, CA, "d");                   /* no key has this one */
    for (round = 0; round < 3; ++round) {
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 4u));
        LNV_CHECK_EQ_INT(state_of(&f, 7u), LNV_OK);
        LNV_CHECK_EQ_INT(state_of(&f, 8u), LNV_OK);
        LNV_CHECK_EQ_INT(state_of(&f, 9u), LNV_OK);
        LNV_CHECK_EQ_INT(state_of(&f, 10u), LNV_ERR_UNSUPPORTED);
        if (round == 0) {                                  /* the numbers are 1, 2, 3 */
            LNV_CHECK(mac_press(LNV_MACOS_HOTKEYS_SIGNATURE_, 2u) == noErr && wait_hotkey(&f, 2000) == 8u);
            LNV_CHECK(mac_press(0x4F746872u, 2u) == eventNotHandledErr && mac_press(LNV_MACOS_HOTKEYS_SIGNATURE_, 99u) == noErr && wait_hotkey(&f, 100) == 0u);
        }
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    }
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 4u));
    hx_close(&f);
    LNV_CHECK(mac_press(LNV_MACOS_HOTKEYS_SIGNATURE_, 2u) == eventNotHandledErr);   /* the handler is gone, too */
}

static void mac_type(CGKeyCode key)
{
    int i;
    for (i = 0; i < 2; ++i) {
        CGEventRef e = CGEventCreateKeyboardEvent(NULL, key, i == 0);
        CGEventSetFlags(e, kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
        lnv_sleep_ns(20 * LNV_NS_PER_MS);
    }
}

/* `id` or NULL for what was there before. Nothing of this program gets a key, just as if the user did it in another one. */
static bool mac_layout(Hx *f, CFStringRef id, TISInputSourceRef *was)
{
    const void *key = kTISPropertyInputSourceID, *value = id;
    const CFDictionaryRef filter = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const CFArrayRef list = TISCreateInputSourceList(filter, true);
    TISInputSourceRef source = list != NULL && CFArrayGetCount(list) > 0 ? (TISInputSourceRef)(uintptr_t)CFArrayGetValueAtIndex(list, 0) : NULL;
    OSStatus status = paramErr;
    if (*was == NULL) *was = TISCopyCurrentKeyboardInputSource();
    if (source != NULL) {
        (void)TISEnableInputSource(source);
        status = TISSelectInputSource(source);
    }
    if (list != NULL) CFRelease(list);
    CFRelease(filter);
    while (wait_hotkey(f, 500) != 0u) {}
    if (status != noErr) printf("  the system does not take the layout (%ld)\n", (long)status);
    return status == noErr;
}

/* The layout changes, and no window of ours gets a key (KI-2127): the hotkeys are where the characters are now. */
static void test_macos_layout(void)
{
    LnvHotkey list[4];
    TISInputSourceRef was = NULL;
    Hx f;
    if (!allowed() || !hx_open(&f)) return;
    list[0] = hk(1u, 'q', CA | LNV_MOD_SHIFT, "q");
    list[1] = hk(2u, 'a', CA | LNV_MOD_SHIFT, "a");
    list[2] = hk(3u, '1', CA | LNV_MOD_SHIFT, "1");
    list[3] = hk(4u, 0xF9u, CA | LNV_MOD_SHIFT, "u-grave");            /* on no American key */
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 4u));
    LNV_CHECK_EQ_INT(state_of(&f, 4u), LNV_ERR_UNSUPPORTED);
    mac_type(kVK_ANSI_Q);
    LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 1u);
    mac_type(kVK_ANSI_A);
    LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 2u);
    if (mac_layout(&f, CFSTR("com.apple.keylayout.French"), &was)) {
        mac_type(kVK_ANSI_Q);
        LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 2u);
        mac_type(kVK_ANSI_A);
        LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 1u);
        mac_type(kVK_ANSI_1);                              /* types & without Shift */
        LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 3u);
        LNV_CHECK_EQ_INT(state_of(&f, 4u), LNV_OK);
        mac_type(kVK_ANSI_Quote);
        LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 4u);
    }
    if (mac_layout(&f, CFSTR("com.apple.keylayout.Russian"), &was)) {     /* there are no Latin letters: as on an American keyboard */
        mac_type(kVK_ANSI_Q);
        LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 1u);
        mac_type(kVK_ANSI_1);
        LNV_CHECK_EQ_U64(wait_hotkey(&f, 2000), 3u);
        LNV_CHECK_EQ_INT(state_of(&f, 4u), LNV_ERR_UNSUPPORTED);
    }
    if (was != NULL) {
        (void)TISSelectInputSource(was);
        CFRelease(was);
    }
    hx_close(&f);
}
#endif

/* ==== X11 ====================================================================================== */

#if defined(LNV_PLATFORM_LINUX) && !defined(__ANDROID__)

#define XK_CTRL  0xFFE3ul
#define XK_ALT   0xFFE9ul
#define XK_SUPER 0xFFEBul
#define XK_SHIFT 0xFFE1ul
#define XK_NUM   0xFF7Ful
#define XK_CAPS  0xFFE5ul
#define XK_F9    0xFFC6ul

typedef struct ModifierMap { int per; unsigned char *codes; } ModifierMap;

/* The user, or another program: a connection of its own. */
typedef struct User {
    void *dpy;
    unsigned long root;
    void *(*open)(const char *);
    int (*close)(void *);
    int (*sync)(void *, int);
    unsigned long (*root_of)(void *);
    unsigned char (*keycode)(void *, unsigned long);
    int (*grab)(void *, int, unsigned int, unsigned long, int, int, int);
    int (*ungrab)(void *, int, unsigned int, unsigned long);
    LnvX11ErrorHandlerFn_ (*on_error)(LnvX11ErrorHandlerFn_);
    int (*change)(void *, int, int, unsigned long *, int);
    unsigned long *(*mapping)(void *, unsigned char, int, int *);
    int (*free_)(void *);
    int (*send)(void *, unsigned long, int, long, void *);
    unsigned long (*atom)(void *, const char *, int);
    int (*fake)(void *, unsigned int, int, unsigned long);
    int (*focus)(void *, unsigned long, int, unsigned long);
    unsigned long (*window)(void *, unsigned long, int, int, unsigned int, unsigned int, unsigned int, unsigned long, unsigned long);
    int (*map)(void *, unsigned long);
    int (*lock_group)(void *, unsigned int, unsigned int);
    ModifierMap *(*modifiers)(void *);
    int (*set_modifiers)(void *, ModifierMap *);
    int (*free_modifiers)(ModifierMap *);
    int (*repeat_rate)(void *, unsigned int, unsigned int *, unsigned int *);
} User;

static int g_x_error;
static int on_x_error(void *dpy, LnvX11ErrorEvent_ *ev)
{
    LNV_UNUSED(dpy);
    g_x_error = ev->error_code;
    return 0;
}

static bool sym(void *lib, const char *name, void *out)
{
    void *const found = lib != NULL ? dlsym(lib, name) : NULL;
    memcpy(out, &found, sizeof(found));
    if (found == NULL) lnv_test_failf(__FILE__, __LINE__, "%s is not there (libX11.so.6, libXtst.so.6)", name);
    return found != NULL;
}

static bool user_open(User *u)
{
    void *const x = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL), *const t = dlopen("libXtst.so.6", RTLD_LAZY | RTLD_LOCAL);
    memset(u, 0, sizeof(*u));
    if (!sym(x, "XOpenDisplay", &u->open) || !sym(x, "XCloseDisplay", &u->close) || !sym(x, "XSync", &u->sync) || !sym(x, "XDefaultRootWindow", &u->root_of) ||
        !sym(x, "XKeysymToKeycode", &u->keycode) || !sym(x, "XGrabKey", &u->grab) || !sym(x, "XUngrabKey", &u->ungrab) || !sym(x, "XSetErrorHandler", &u->on_error) ||
        !sym(x, "XChangeKeyboardMapping", &u->change) || !sym(x, "XGetKeyboardMapping", &u->mapping) || !sym(x, "XFree", &u->free_) || !sym(x, "XSendEvent", &u->send) ||
        !sym(x, "XInternAtom", &u->atom) || !sym(x, "XSetInputFocus", &u->focus) || !sym(x, "XCreateSimpleWindow", &u->window) || !sym(x, "XMapWindow", &u->map) || !sym(x, "XkbLockGroup", &u->lock_group) ||
        !sym(x, "XGetModifierMapping", &u->modifiers) || !sym(x, "XSetModifierMapping", &u->set_modifiers) || !sym(x, "XFreeModifiermap", &u->free_modifiers) ||
        !sym(x, "XkbGetAutoRepeatRate", &u->repeat_rate) || !sym(t, "XTestFakeKeyEvent", &u->fake)) {
        return false;
    }
    u->dpy = u->open(NULL);
    LNV_CHECK(u->dpy != NULL);
    if (u->dpy == NULL) return false;
    u->root = u->root_of(u->dpy);
    /* The window of an earlier test had the focus and left it nowhere. The server then drops every key, grabbed or not; a
     * window manager, which Xvfb does not have, would not let that happen. PointerRoot, as after the start. */
    (void)u->focus(u->dpy, 1ul, 1, 0ul);
    (void)u->sync(u->dpy, 0);
    return true;
}

static void user_key(User *u, unsigned long keysym, bool down)
{
    const unsigned char code = u->keycode(u->dpy, keysym);
    LNV_CHECK(code != 0);
    (void)u->fake(u->dpy, code, down ? 1 : 0, 0ul);
    (void)u->sync(u->dpy, 0);
}

static void user_tap(User *u, unsigned long keysym)
{
    user_key(u, keysym, true);
    user_key(u, keysym, false);
}

/* Press and release `keysym` with these held. */
static void user_chord(User *u, unsigned long a, unsigned long b, unsigned long keysym)
{
    if (a != 0ul) user_key(u, a, true);
    if (b != 0ul) user_key(u, b, true);
    user_tap(u, keysym);
    if (b != 0ul) user_key(u, b, false);
    if (a != 0ul) user_key(u, a, false);
}

/* Another program takes a key: false if somebody has it. */
static bool user_grab(User *u, unsigned long keysym, unsigned int mods)
{
    LnvX11ErrorHandlerFn_ before;
    (void)u->sync(u->dpy, 0);
    before = u->on_error(on_x_error);
    g_x_error = 0;
    (void)u->grab(u->dpy, u->keycode(u->dpy, keysym), mods, u->root, 0, 1, 1);
    (void)u->sync(u->dpy, 0);
    (void)u->on_error(before);
    LNV_CHECK(g_x_error == 0 || g_x_error == 10);
    return g_x_error == 0;
}

static void user_ungrab(User *u, unsigned long keysym, unsigned int mods)
{
    (void)u->ungrab(u->dpy, u->keycode(u->dpy, keysym), mods, u->root);
    (void)u->sync(u->dpy, 0);
}

static bool free_for_others(User *u, unsigned long keysym, unsigned int mods)
{
    static const unsigned int locks[] = {0u, 0x02u, 0x10u, 0x12u};   /* Caps Lock, Num Lock */
    size_t i;
    bool all = true;
    for (i = 0u; i < LNV_ARRAY_COUNT(locks); ++i) {
        if (user_grab(u, keysym, mods | locks[i])) user_ungrab(u, keysym, mods | locks[i]);
        else all = false;
    }
    return all;
}

/* False: this is not an X server for the test. */
static bool x11_open(Hx *f, User *u)
{
    const char *const wayland = getenv("WAYLAND_DISPLAY"), *const session = getenv("XDG_SESSION_TYPE");
    const char *driver;
    if (!allowed() || !hx_open(f)) return false;
    driver = SDL_GetCurrentVideoDriver();
    if (driver == NULL || strcmp(driver, "x11") != 0 || (wayland != NULL && wayland[0] != '\0') || (session != NULL && strcmp(session, "wayland") == 0)) {
        printf("  SKIP: not an X11 session\n");
        hx_close(f);
        return false;
    }
    if (user_open(u)) return true;
    hx_close(f);
    return false;
}

static void x11_close(Hx *f, User *u)
{
    hx_close(f);
    (void)u->close(u->dpy);
}

static void test_x11_press(void)
{
    LnvHotkey list[4];
    User u;
    Hx f;
    int count = -1, i;
    if (!x11_open(&f, &u)) return;
    list[0] = hk(1u, F(9), 0u, "a");
    list[1] = hk(2u, 'k', CA, "b");
    list[2] = hk(3u, '1', LNV_MOD_SUPER, "c");
    list[3] = hk(4u, F(9), LNV_MOD_SHIFT, "d");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 4u));
    for (i = 1; i <= 4; ++i) LNV_CHECK_EQ_INT(state_of(&f, (uint32_t)i), LNV_OK);
    SDL_free(SDL_GetWindows(&count));
    LNV_CHECK_EQ_INT(count, 0);                            /* a program without a window can have hotkeys */
    user_tap(&u, XK_F9);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1);
    user_chord(&u, XK_CTRL, XK_ALT, 'k');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 2);
    user_chord(&u, XK_SUPER, 0ul, '1');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 3);
    user_chord(&u, XK_SHIFT, 0ul, XK_F9);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 4);
    user_chord(&u, XK_CTRL, 0ul, 'k');                     /* other modifiers */
    user_chord(&u, XK_CTRL, 0ul, XK_F9);
    user_tap(&u, 'k');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 200), 0);
    for (i = 0; i < 2; ++i) {                              /* Num Lock and Caps Lock do not matter; first one, then both */
        user_tap(&u, i == 0 ? XK_NUM : XK_CAPS);
        user_tap(&u, XK_F9);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1);
        user_chord(&u, XK_CTRL, XK_ALT, 'k');
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 2);
    }
    user_tap(&u, XK_NUM);
    user_chord(&u, XK_CTRL, XK_ALT, 'k');                  /* Caps Lock alone */
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 2);
    user_tap(&u, XK_CAPS);
    x11_close(&f, &u);
}

/* The server repeats a key that is held. It counts once, also if Ctrl and Alt are let go first. */
static void test_x11_hold(void)
{
    LnvHotkey h = hk(5u, 'k', CA, "a");
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    SDL_Window **list;
    int i = 0;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "hotkeys";
    wd.width = wd.height = 100;
    LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    user_key(&u, XK_CTRL, true);
    user_key(&u, XK_ALT, true);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 100), 0);
    user_key(&u, 'k', true);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 5);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 1200), 0);            /* longer than until the first repetition, which is 0.66 s */
    user_key(&u, XK_CTRL, false);
    user_key(&u, XK_ALT, false);
    user_key(&u, 'k', false);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 100), 0);
    user_chord(&u, XK_CTRL, XK_ALT, 'k');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 5);
    LNV_CHECK((SDL_GetModState() & (SDL_KMOD_CTRL | SDL_KMOD_ALT)) == 0);   /* SDL has not lost a release */
    list = SDL_GetWindows(&i);                             /* the window has the keyboard for itself, as that of a remote desktop */
    LNV_REQUIRE(list != NULL && i == 1);
    LNV_CHECK(SDL_SetWindowKeyboardGrab(list[0], true));
    user_chord(&u, XK_CTRL, XK_ALT, 'k');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 5);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 100), 0);
    LNV_CHECK(SDL_SetWindowKeyboardGrab(list[0], false));
    SDL_free(list);
    h = hk(6u, F(9), 0u, "b");                             /* without Ctrl and Alt, which the window sees */
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    while (wait_hotkey(&f, 100) != 0u) {}
    user_tap(&u, XK_F9);
    check_wakes(&f, 6u);
    lnv_platform_window_destroy(window);
    x11_close(&f, &u);
}

static void test_x11_of_others(void)
{
    LnvHotkey list[3];
    LnvX11ErrorHandlerFn_ before;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    list[0] = hk(1u, 'j', CA, "a");
    list[1] = hk(2u, 'l', CA, "b");
    list[2] = hk(3u, 'm', CA, "c");
    LNV_CHECK(user_grab(&u, 'j', 0x0Cu));
    LNV_CHECK(user_grab(&u, 'l', 0x0Cu | 0x10u));          /* only while Num Lock is on */
    before = u.on_error(on_x_error);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK(u.on_error(before) == on_x_error);           /* the program may have its own */
    LNV_CHECK(state_of(&f, 1u) == LNV_ERR_ALREADY_EXISTS && state_of(&f, 2u) == LNV_ERR_ALREADY_EXISTS && state_of(&f, 3u) == LNV_OK);
    LNV_CHECK(!free_for_others(&u, 'm', 0x0Cu));
    user_ungrab(&u, 'j', 0x0Cu);
    user_ungrab(&u, 'l', 0x0Cu | 0x10u);
    LNV_CHECK(free_for_others(&u, 'j', 0x0Cu) && free_for_others(&u, 'l', 0x0Cu));   /* nothing half done is left */
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_OK && state_of(&f, 3u) == LNV_OK);
    user_chord(&u, XK_CTRL, XK_ALT, 'j');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    LNV_CHECK(free_for_others(&u, 'm', 0x0Cu) && !free_for_others(&u, 'j', 0x0Cu));
    user_chord(&u, XK_CTRL, XK_ALT, 'm');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 200), 0);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    LNV_CHECK(free_for_others(&u, 'j', 0x0Cu) && free_for_others(&u, 'l', 0x0Cu));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 1u));
    hx_close(&f);
    LNV_CHECK(free_for_others(&u, 'j', 0x0Cu));
    (void)u.close(u.dpy);
}

/* A character that no key has. XGrabKey would take the 0 that comes for it as "any key". */
static void test_x11_missing(void)
{
    LnvHotkey list[2];
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    list[0] = hk(1u, 0x4E2Du, CA, "a");
    list[1] = hk(2u, LNV_KEY_FROM_SCANCODE(SDL_SCANCODE_NONUSBACKSLASH), CA, "b");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    LNV_CHECK(state_of(&f, 1u) == LNV_ERR_UNSUPPORTED && state_of(&f, 2u) == LNV_ERR_UNSUPPORTED);
    LNV_CHECK(free_for_others(&u, 'k', 0x0Cu));
    user_chord(&u, XK_CTRL, XK_ALT, 'k');
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 200), 0);
    {   /* a keyboard with such a key */
        const unsigned long chinese[8] = {0x01004E2Dul, 0ul, 0ul, 0ul, 0ul, 0ul, 0ul, 0ul};
        const unsigned char code = u.keycode(u.dpy, 'x');
        unsigned long keys[8];
        int per = 0;
        unsigned long *const x = u.mapping(u.dpy, code, 1, &per);
        LNV_REQUIRE(x != NULL && per > 0 && per <= 8);
        memcpy(keys, chinese, sizeof(keys));
        (void)u.change(u.dpy, code, per, keys, 1);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1000);
        LNV_CHECK(state_of(&f, 1u) == LNV_OK && state_of(&f, 2u) == LNV_ERR_UNSUPPORTED);
        user_key(&u, XK_CTRL, true);
        user_key(&u, XK_ALT, true);
        (void)u.fake(u.dpy, code, 1, 0ul);
        (void)u.fake(u.dpy, code, 0, 0ul);
        user_key(&u, XK_ALT, false);
        user_key(&u, XK_CTRL, false);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1);
        (void)u.change(u.dpy, code, per, x, 1);
        (void)u.sync(u.dpy, 0);
        (void)u.free_(x);
    }
    x11_close(&f, &u);
}

/* Every keysym that the table names must be the one of that key: an ordinary PC keyboard has nearly all of them. */
static void test_x11_keys(void)
{
    static const struct { SDL_Scancode scancode; unsigned long keysym; } keys[] = {
        {SDL_SCANCODE_F1, 0xFFBE}, {SDL_SCANCODE_F12, 0xFFC9}, {SDL_SCANCODE_PRINTSCREEN, 0xFF61}, {SDL_SCANCODE_SCROLLLOCK, 0xFF14}, {SDL_SCANCODE_PAUSE, 0xFF13},
        {SDL_SCANCODE_INSERT, 0xFF63}, {SDL_SCANCODE_HOME, 0xFF50}, {SDL_SCANCODE_PAGEUP, 0xFF55}, {SDL_SCANCODE_END, 0xFF57}, {SDL_SCANCODE_PAGEDOWN, 0xFF56},
        {SDL_SCANCODE_RIGHT, 0xFF53}, {SDL_SCANCODE_LEFT, 0xFF51}, {SDL_SCANCODE_DOWN, 0xFF54}, {SDL_SCANCODE_UP, 0xFF52}, {SDL_SCANCODE_KP_DIVIDE, 0xFFAF},
        {SDL_SCANCODE_KP_MULTIPLY, 0xFFAA}, {SDL_SCANCODE_KP_MINUS, 0xFFAD}, {SDL_SCANCODE_KP_PLUS, 0xFFAB}, {SDL_SCANCODE_KP_ENTER, 0xFF8D}, {SDL_SCANCODE_KP_1, 0xFFB1},
        {SDL_SCANCODE_KP_5, 0xFFB5}, {SDL_SCANCODE_KP_9, 0xFFB9}, {SDL_SCANCODE_KP_0, 0xFFB0}, {SDL_SCANCODE_KP_PERIOD, 0xFFAE}, {SDL_SCANCODE_APPLICATION, 0xFF67},
        {SDL_SCANCODE_DELETE, 0xFFFF}, {SDL_SCANCODE_RETURN, 0xFF0D}, {SDL_SCANCODE_ESCAPE, 0xFF1B}, {SDL_SCANCODE_BACKSPACE, 0xFF08}, {SDL_SCANCODE_TAB, 0xFF09}, {SDL_SCANCODE_SPACE, ' '},
    };
    size_t i;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    for (i = 0u; i < LNV_ARRAY_COUNT(keys); ++i) {
        const LnvHotkey h = hk((uint32_t)i + 1u, LNV_KEY_FROM_SCANCODE((uint32_t)keys[i].scancode), LNV_MOD_SUPER, "a");
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
        if (u.keycode(u.dpy, keys[i].keysym) == 0) {
            printf("  this keyboard has no key 0x%lx\n", keys[i].keysym);
            continue;
        }
        user_chord(&u, XK_SUPER, 0ul, keys[i].keysym);
        if (wait_hotkey(&f, 3000) != h.id) lnv_test_failf(__FILE__, __LINE__, "scancode %d: %s", (int)keys[i].scancode, lnv_result_name(state_of(&f, h.id)));
    }
    x11_close(&f, &u);
}

/* The user takes another keyboard layout: Y and Z change places, and later there is no Y at all. */
static void test_x11_layout(void)
{
    LnvHotkey list[2];
    unsigned long none[8] = {0ul, 0ul, 0ul, 0ul, 0ul, 0ul, 0ul, 0ul}, *y, *z;
    int per_y = 0, per_z = 0;
    unsigned char code_y, code_z;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    list[0] = hk(1u, 'y', CA, "a");
    list[1] = hk(2u, 'z', CA, "b");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 2u));
    code_y = u.keycode(u.dpy, 'y');
    code_z = u.keycode(u.dpy, 'z');
    y = u.mapping(u.dpy, code_y, 1, &per_y);
    z = u.mapping(u.dpy, code_z, 1, &per_z);
    LNV_REQUIRE(y != NULL && z != NULL && per_y > 0 && per_y <= 8 && per_y == per_z && code_y != code_z);
#define PRESS(code)                                             \
    do {                                                        \
        user_key(&u, XK_CTRL, true);                            \
        user_key(&u, XK_ALT, true);                             \
        (void)u.fake(u.dpy, (code), 1, 0ul);                    \
        (void)u.fake(u.dpy, (code), 0, 0ul);                    \
        user_key(&u, XK_ALT, false);                            \
        user_key(&u, XK_CTRL, false);                           \
    } while (0)
    PRESS(code_y);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1);
    (void)u.change(u.dpy, code_y, per_y, z, 1);
    (void)u.change(u.dpy, code_z, per_y, y, 1);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 300), 0);             /* both still work, so there is nothing to tell */
    PRESS(code_z);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1);
    PRESS(code_y);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 2);
    (void)u.change(u.dpy, code_z, per_y, none, 1);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1000);
    LNV_CHECK(state_of(&f, 1u) == LNV_ERR_UNSUPPORTED && state_of(&f, 2u) == LNV_OK);
    PRESS(code_z);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 200), 0);
    (void)u.change(u.dpy, code_y, per_y, y, 1);
    (void)u.change(u.dpy, code_z, per_y, z, 1);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1000);
    PRESS(code_y);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 3000), 1);
#undef PRESS
    (void)u.free_(y);
    (void)u.free_(z);
    x11_close(&f, &u);
}

/* What most programs do with a hotkey: it shows and hides the window. SDL ends the grab of the key when the focus goes, so the other
 * program gets the release, and the next press must count all the same. */
static void test_x11_focus(void)
{
    const LnvHotkey h = hk(1u, F(9), 0u, "toggle");
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    unsigned long ours = 0ul, other;
    SDL_Window **list;
    int count = 0, i;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "toggle";
    wd.width = wd.height = 100;
    LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));
    list = SDL_GetWindows(&count);
    LNV_REQUIRE(list != NULL && count == 1);
    ours = (unsigned long)SDL_GetNumberProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    SDL_free(list);
    other = u.window(u.dpy, u.root, 300, 300, 50u, 50u, 0u, 0ul, 0ul);
    (void)u.map(u.dpy, other);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 200), 0);
    for (i = 0; i < 6; ++i) {
        user_key(&u, XK_F9, true);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
        (void)u.focus(u.dpy, i % 2 == 0 ? ours : other, 1, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, i == 5 ? 1200 : 50), 0);   /* the last one is held: it still counts once */
        user_key(&u, XK_F9, false);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 50), 0);
    }
    /* Lost release after focus leaves: a later plain press of the same key in our window must get its release too. */
    {
        const LnvHotkey chord = hk(2u, 'k', CA, "chord");
        bool saw_down = false, saw_up = false;
        int64_t end;
        LnvEvent ev;
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &chord, 1u));
        (void)u.focus(u.dpy, ours, 1, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 100), 0);
        user_key(&u, XK_CTRL, true);
        user_key(&u, XK_ALT, true);
        user_key(&u, 'k', true);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 1000), 2);
        (void)u.focus(u.dpy, other, 1, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 100), 0);
        user_key(&u, 'k', false);
        user_key(&u, XK_ALT, false);
        user_key(&u, XK_CTRL, false);
        (void)u.focus(u.dpy, ours, 1, 0ul);
        (void)u.sync(u.dpy, 0);
        while (lnv_platform_wait_event(f.p, 100 * LNV_NS_PER_MS, &ev)) {}
        user_tap(&u, 'k');
        end = lnv_time_now_ns() + 1000 * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < end && (!saw_down || !saw_up)) {
            if (!lnv_platform_wait_event(f.p, 20 * LNV_NS_PER_MS, &ev)) continue;
            if (ev.type == LNV_EVENT_KEY_DOWN && ev.u.key.key == 'k') saw_down = true;
            if (ev.type == LNV_EVENT_KEY_UP && ev.u.key.key == 'k') saw_up = true;
        }
        LNV_CHECK(saw_down && saw_up);
    }
    lnv_platform_window_destroy(window);
    x11_close(&f, &u);
}

/* KI-2128: after a hotkey moves focus away, a real release and a second press landing squarely inside the server's
 * auto-repeat delay window (~640..720 ms) must still fire via XI2 XI_RawKeyRelease; holding across the focus change
 * still counts once; SDL's own root XI2 mask (XI_RawMotion) stays intact; and fallback works when XI2 is disabled. */
typedef struct TestXIEventMask_ {
    int deviceid;
    int mask_len;
    unsigned char *mask;
} TestXIEventMask_;

static bool test_x11_root_has_xi_bit_(void *dpy, unsigned long root, int bit)
{
    void *const x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    void *const xi = dlopen("libXi.so.6", RTLD_LAZY | RTLD_LOCAL);
    TestXIEventMask_ *(*get_sel)(void *, unsigned long, int *) = NULL;
    int (*xfree_fn)(void *) = NULL;
    TestXIEventMask_ *masks = NULL;
    int nmasks = 0, i;
    bool found = false;
    if (x11 == NULL || xi == NULL) return false;
    if (!sym(x11, "XFree", &xfree_fn) || !sym(xi, "XIGetSelectedEvents", &get_sel)) return false;
    masks = get_sel(dpy, root, &nmasks);
    for (i = 0; masks != NULL && i < nmasks; ++i) {
        if (masks[i].deviceid == 1 && masks[i].mask != NULL && masks[i].mask_len > (bit >> 3) &&
            (masks[i].mask[bit >> 3] & (unsigned char)(1u << (bit & 7))) != 0u) {
            found = true;
            break;
        }
    }
    if (masks != NULL) (void)xfree_fn(masks);
    return found;
}

static void test_x11_focus_repeat_window(void)
{
    const LnvHotkey h = hk(1u, F(9), 0u, "toggle-repeat-win");
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    unsigned long ours = 0ul, other;
    void *sdl_dpy = NULL;
    SDL_Window **list;
    unsigned int delay_ms = 660u, interval_ms = 40u;
    int count = 0, i;
    bool sdl_had_raw_motion = false;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "toggle-repeat";
    wd.width = wd.height = 100;
    LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));
    list = SDL_GetWindows(&count);
    LNV_REQUIRE(list != NULL && count == 1);
    ours = (unsigned long)SDL_GetNumberProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    sdl_dpy = SDL_GetPointerProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    SDL_free(list);
    LNV_REQUIRE(sdl_dpy != NULL);
    sdl_had_raw_motion = test_x11_root_has_xi_bit_(sdl_dpy, u.root, 17); /* XI_RawMotion = 17 */
    (void)u.repeat_rate(u.dpy, 0x100u, &delay_ms, &interval_ms);
    if (delay_ms < 200u || delay_ms > 2000u) delay_ms = 660u;

    other = u.window(u.dpy, u.root, 320, 320, 50u, 50u, 0u, 0ul, 0ul);
    (void)u.map(u.dpy, other);
    (void)u.focus(u.dpy, ours, 1, 0ul);
    (void)u.sync(u.dpy, 0);

    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 150), 0);
    if (sdl_had_raw_motion) {
        LNV_CHECK(test_x11_root_has_xi_bit_(sdl_dpy, u.root, 17));
    }

    /* Press -> move focus -> release -> press again right inside [delay-20, delay+60] ms. */
    for (i = 0; i < 3; ++i) {
        const int64_t t_press = lnv_time_now_ns();
        int64_t target_ns, rem_ns;
        user_key(&u, XK_F9, true);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
        (void)u.focus(u.dpy, i % 2 == 0 ? other : ours, 1, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 60), 0);
        user_key(&u, XK_F9, false);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 60), 0);
        target_ns = t_press + (int64_t)(delay_ms + 10u) * LNV_NS_PER_MS;
        rem_ns = target_ns - lnv_time_now_ns();
        if (rem_ns > 0) lnv_sleep_ns(rem_ns);
    }
    /* One more press at the exact repeat-delay target, then hold across focus change (must fire once). */
    user_key(&u, XK_F9, true);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
    (void)u.focus(u.dpy, other, 1, 0ul);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, (int)delay_ms + 300), 0);
    user_key(&u, XK_F9, false);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 60), 0);

    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    if (sdl_had_raw_motion) {
        LNV_CHECK(test_x11_root_has_xi_bit_(sdl_dpy, u.root, 17));
    }

    /* Fallback path when XI2 is unavailable: normal press, rapid focus toggle, and held repeat still behave. */
    lnv_x11_hotkeys_disable_xi2_for_test_(true);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 100), 0);
    user_key(&u, XK_F9, true);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
    (void)u.focus(u.dpy, ours, 1, 0ul);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 50), 0);
    user_key(&u, XK_F9, false);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 50), 0);
    user_key(&u, XK_F9, true);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, (int)delay_ms + 300), 0);
    user_key(&u, XK_F9, false);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    lnv_x11_hotkeys_disable_xi2_for_test_(false);

    lnv_platform_window_destroy(window);
    x11_close(&f, &u);
}

static bool on_generic_count_(void *user, const void *xevent)
{
    int *const count = (int *)user;
    const int type = *(const int *)xevent;
    if (type == 35) ++(*count); /* GenericEvent */
    return true;
}

typedef struct EarlyReleaseCtx_ {
    User *u;
    void *sdl_dpy;
    int (*ungrab_kbd)(void *, unsigned long);
    int (*sync_sdl)(void *, int);
    unsigned long other;
    bool fired;
} EarlyReleaseCtx_;

static bool SDLCALL on_hotkey_press_release_early_(void *user, SDL_Event *event)
{
    EarlyReleaseCtx_ *const ctx = (EarlyReleaseCtx_ *)user;
    if (!ctx->fired && event->type >= SDL_EVENT_USER) {
        ctx->fired = true;
        /* Drop our passive grab's active keyboard grab and release F9 before XISelectEvents runs
         * so neither core KeyRelease nor XI_RawKeyRelease can reach us. */
        (void)ctx->ungrab_kbd(ctx->sdl_dpy, 0ul);
        (void)ctx->sync_sdl(ctx->sdl_dpy, 0);
        (void)ctx->u->focus(ctx->u->dpy, ctx->other, 1, 0ul);
        (void)ctx->u->sync(ctx->u->dpy, 0);
        user_key(ctx->u, XK_F9, false);
    }
    return true;
}

/* Review-27 #2: XI_RawKeyRelease must only be selected while a registered hotkey is physically held
 * so unrelated typing never wakes an idle app. */
static void test_x11_xi2_on_demand(void)
{
    const LnvHotkey h = hk(1u, F(9), 0u, "xi2-on-demand");
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    unsigned long ours = 0ul, other;
    void *sdl_dpy = NULL;
    SDL_Window **list;
    int count = 0, generic_seen = 0, i;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "xi2-idle";
    wd.width = wd.height = 100;
    LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));
    list = SDL_GetWindows(&count);
    LNV_REQUIRE(list != NULL && count == 1);
    ours = (unsigned long)SDL_GetNumberProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    sdl_dpy = SDL_GetPointerProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    SDL_free(list);
    LNV_REQUIRE(sdl_dpy != NULL);

    other = u.window(u.dpy, u.root, 320, 320, 50u, 50u, 0u, 0ul, 0ul);
    (void)u.map(u.dpy, other);
    (void)u.focus(u.dpy, other, 1, 0ul);
    (void)u.sync(u.dpy, 0);
    /* Warm up XTEST once so Xorg's one-time XI_DeviceChanged (switching master keyboard slave to XTEST)
     * is delivered before we count GenericEvents during idle typing. */
    user_tap(&u, 'a');

    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 120), 0);
    lnv_x11_hook_set_(LNV_X11_HOOK_DRAG_, on_generic_count_, &generic_seen);

    /* 1. Idle (registered, not pressed): 20 unrelated keys in another app -> 0 GenericEvents. */
    LNV_CHECK(!test_x11_root_has_xi_bit_(sdl_dpy, u.root, 14));
    generic_seen = 0;
    for (i = 0; i < 20; ++i) user_tap(&u, (unsigned long)('a' + (i % 20)));
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 150), 0);
    LNV_CHECK_EQ_INT(generic_seen, 0);

    /* 2. Hotkey held while focus shifts (ends active core grab so XI_RawKeyRelease delivers releases):
     *    XI_RawKeyRelease is selected and GenericEvents arrive until the hotkey is released. */
    (void)u.focus(u.dpy, ours, 1, 0ul);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 60), 0);
    user_key(&u, XK_F9, true);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
    LNV_CHECK(test_x11_root_has_xi_bit_(sdl_dpy, u.root, 14));
    (void)u.focus(u.dpy, other, 1, 0ul);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 60), 0);
    generic_seen = 0;
    user_tap(&u, 'a');
    user_key(&u, XK_F9, false);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 150), 0);
    LNV_CHECK(generic_seen > 0);

    /* 3. Released: XI_RawKeyRelease unselected again, 20 more unrelated keys -> 0 GenericEvents. */
    LNV_CHECK(!test_x11_root_has_xi_bit_(sdl_dpy, u.root, 14));
    generic_seen = 0;
    for (i = 0; i < 20; ++i) user_tap(&u, (unsigned long)('a' + (i % 20)));
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 150), 0);
    LNV_CHECK_EQ_INT(generic_seen, 0);

    /* 4. Press & release without focus change (core KeyRelease path) also turns XI_RawKeyRelease back off. */
    user_key(&u, XK_F9, true);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
    LNV_CHECK(test_x11_root_has_xi_bit_(sdl_dpy, u.root, 14));
    user_key(&u, XK_F9, false);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 120), 0);
    LNV_CHECK(!test_x11_root_has_xi_bit_(sdl_dpy, u.root, 14));

    /* 5. Race window: key released + focus lost inside KeyPress handling BEFORE XISelectEvents runs.
     * XQueryKeymap after XISelectEvents + XSync must notice the key is already up, unselect XI2,
     * and allow the next press immediately instead of treating it as auto-repeat. */
    {
        EarlyReleaseCtx_ early;
        void *const x11_lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        memset(&early, 0, sizeof(early));
        early.u = &u;
        early.sdl_dpy = sdl_dpy;
        early.other = other;
        LNV_REQUIRE(x11_lib != NULL &&
                    sym(x11_lib, "XUngrabKeyboard", &early.ungrab_kbd) &&
                    sym(x11_lib, "XSync", &early.sync_sdl));
        (void)u.focus(u.dpy, ours, 1, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 60), 0);
        LNV_CHECK(SDL_AddEventWatch(on_hotkey_press_release_early_, &early));
        user_key(&u, XK_F9, true);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
        SDL_RemoveEventWatch(on_hotkey_press_release_early_, &early);
        LNV_CHECK(early.fired);
        LNV_CHECK(!test_x11_root_has_xi_bit_(sdl_dpy, u.root, 14));
        generic_seen = 0;
        for (i = 0; i < 20; ++i) user_tap(&u, (unsigned long)('a' + (i % 20)));
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 150), 0);
        LNV_CHECK_EQ_INT(generic_seen, 0);
        user_key(&u, XK_F9, true);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 400), 1);
        user_key(&u, XK_F9, false);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 120), 0);
        LNV_CHECK(!test_x11_root_has_xi_bit_(sdl_dpy, u.root, 14));
    }

    lnv_x11_hook_set_(LNV_X11_HOOK_DRAG_, NULL, NULL);
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    lnv_platform_window_destroy(window);
    x11_close(&f, &u);
}

/* Two layouts at once, as with "setxkbmap us,de": Y and Z change places when the user goes to the second. And a letter that the
 * layouts write with a number from before Unicode. */
static void test_x11_second_layout(void)
{
    static const unsigned char codes[4] = {29, 52, 34, 47};
    static const unsigned long two[4][4] = {{'y', 'Y', 'z', 'Z'}, {'z', 'Z', 'y', 'Y'}, {'[', '{', 0x2BBul, 0x2ABul}, {';', ':', 0xF6ul, 0xD6ul}};   /* gbreve, odiaeresis */
    unsigned long *old[4];
    int per[4], i;
    LnvHotkey list[3];
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    user_tap(&u, XK_SHIFT);
    for (i = 0; i < 4; ++i) {
        old[i] = u.mapping(u.dpy, codes[i], 1, &per[i]);
        LNV_REQUIRE(old[i] != NULL && per[i] >= 4);
        (void)u.change(u.dpy, codes[i], 4, (unsigned long *)(uintptr_t)two[i], 1);
    }
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 300), 0);
    list[0] = hk(1u, 'z', CA, "z");
    list[1] = hk(2u, 0x11Fu, CA, "g");
    list[2] = hk(3u, 0xF6u, CA, "oe");
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, list, 3u));
    for (i = 0; i < 2; ++i) {
        (void)u.lock_group(u.dpy, 0x100u, (unsigned int)i);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 300), i == 0 ? 0 : 1000);
        LNV_CHECK_EQ_INT(state_of(&f, 1u), LNV_OK);
        LNV_CHECK_EQ_INT(state_of(&f, 2u), i == 0 ? LNV_ERR_UNSUPPORTED : LNV_OK);
        LNV_CHECK_EQ_INT(state_of(&f, 3u), i == 0 ? LNV_ERR_UNSUPPORTED : LNV_OK);
        user_key(&u, XK_CTRL, true);
        user_key(&u, XK_ALT, true);
        (void)u.fake(u.dpy, codes[i == 0 ? 1 : 0], 1, 0ul);
        (void)u.fake(u.dpy, codes[i == 0 ? 1 : 0], 0, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, 1000), 1);
        (void)u.fake(u.dpy, codes[2], 1, 0ul);
        (void)u.fake(u.dpy, codes[2], 0, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, i == 0 ? 200 : 1000), i == 0 ? 0 : 2);
        (void)u.fake(u.dpy, codes[3], 1, 0ul);
        (void)u.fake(u.dpy, codes[3], 0, 0ul);
        (void)u.sync(u.dpy, 0);
        LNV_CHECK_EQ_INT(wait_hotkey(&f, i == 0 ? 200 : 1000), i == 0 ? 0 : 3);
        user_key(&u, XK_ALT, false);
        user_key(&u, XK_CTRL, false);
    }
    (void)u.lock_group(u.dpy, 0x100u, 0u);
    for (i = 0; i < 4; ++i) {
        (void)u.change(u.dpy, codes[i], per[i], old[i], 1);
        (void)u.free_(old[i]);
    }
    (void)u.sync(u.dpy, 0);
    x11_close(&f, &u);
}

/* Num Lock becomes another modifier while there are hotkeys: nothing may stay behind of what was grabbed for the old one. */
static void test_x11_num_lock_moves(void)
{
    const LnvHotkey h = hk(1u, 'j', CA, "a");
    ModifierMap *map, *old;
    unsigned char num;
    User u;
    Hx f;
    int i;
    if (!x11_open(&f, &u)) return;
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    num = u.keycode(u.dpy, XK_NUM);
    old = u.modifiers(u.dpy);
    map = u.modifiers(u.dpy);
    LNV_REQUIRE(old != NULL && map != NULL && num != 0);
    for (i = 0; i < 8 * map->per; ++i) {
        if (map->codes[i] == num || i / map->per == 5) map->codes[i] = 0;
    }
    map->codes[5 * map->per] = num;                        /* Mod3 instead of Mod2 */
    LNV_CHECK_EQ_INT(u.set_modifiers(u.dpy, map), 0);
    (void)u.sync(u.dpy, 0);
    LNV_CHECK_EQ_INT(wait_hotkey(&f, 300), 0);
    LNV_CHECK(!user_grab(&u, 'j', 0x0Cu | 0x20u));
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
    LNV_CHECK(free_for_others(&u, 'j', 0x0Cu));
    LNV_CHECK_EQ_INT(u.set_modifiers(u.dpy, old), 0);
    (void)u.sync(u.dpy, 0);
    (void)u.free_modifiers(map);
    (void)u.free_modifiers(old);
    x11_close(&f, &u);
}

/* Xlib has one error handler for the whole process. Another library can make an error on its own connection while we register, and it
 * can put its handler there and take it away again. Both happen here after a request of ours, where another thread could do it. */
static User *g_other;
static LnvX11ErrorHandlerFn_ g_other_found;
static bool g_other_error;

static int after_request(void *dpy)
{
    const LnvX11ErrorHandlerFn_ now = g_other->on_error(on_x_error);
    LNV_UNUSED(dpy);
    (void)g_other->on_error(now);
    if (now == on_x_error) return 0;                       /* not while a hotkey is registered */
    g_other_found = now;
    if (g_other_error) {
        g_other_error = false;
        (void)g_other->map(g_other->dpy, 0x1FFFFFFFul);    /* there is no such window */
        (void)g_other->sync(g_other->dpy, 0);
    }
    return 0;
}

static void test_x11_other_library(void)
{
    const LnvHotkey h = hk(1u, 'j', CA, "a");
    int (*(*set_after)(void *, int (*)(void *)))(void *);
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    LnvX11ErrorHandlerFn_ before;
    SDL_Window **list;
    void *dpy;
    int count = 0, i;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    LNV_REQUIRE(sym(dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL), "XSetAfterFunction", &set_after));
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "other";
    wd.width = wd.height = 100;
    LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));
    list = SDL_GetWindows(&count);
    LNV_REQUIRE(list != NULL && count == 1);
    dpy = SDL_GetPointerProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
    SDL_free(list);
    LNV_REQUIRE(dpy != NULL);
    before = u.on_error(on_x_error);
    g_other = &u;
    g_other_found = NULL;
    for (i = 0; i < 2; ++i) {
        g_x_error = 0;
        g_other_error = true;
        (void)set_after(dpy, after_request);
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
        (void)set_after(dpy, NULL);
        LNV_CHECK(!g_other_error && g_x_error == 3);       /* BadWindow, and it came to the handler of the other library */
        LNV_CHECK_EQ_INT(state_of(&f, 1u), LNV_OK);
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
        LNV_REQUIRE(g_other_found != NULL);
        (void)u.on_error(g_other_found);                   /* the other library puts back what it found: ours */
        /* With our trap left chained after hotkeys_set returned, errors on SDL's own display must still forward. */
        g_x_error = 0;
        (void)u.map(dpy, 0x1FFFFFFFul);
        (void)u.sync(dpy, 0);
        LNV_CHECK_EQ_INT(g_x_error, 3);
    }
    (void)u.on_error(before);
    lnv_platform_window_destroy(window);
    x11_close(&f, &u);
}

/* In a Wayland session it says that it cannot, and does not grab keys on XWayland, where they would come only now and then. */
static void test_wayland_session(void)
{
    static const struct { const char *name, *value; } ways[] = {{"WAYLAND_DISPLAY", "wayland-0"}, {"XDG_SESSION_TYPE", "wayland"}};
    const LnvHotkey h = hk(1u, 'k', CA, "a");
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(ways); ++i) {
        char before[256];
        const char *const old = getenv(ways[i].name);
        const bool had = old != NULL && strlen(old) < sizeof(before);
        Hx f;
        if (had) memcpy(before, old, strlen(old) + 1u);
        if (!hx_open(&f)) return;                          /* SDL chooses its driver before the session changes */
        (void)setenv(ways[i].name, ways[i].value, 1);
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
        LNV_CHECK_EQ_INT(state_of(&f, 1u), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, NULL, 0u));
        LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
        f.p->hotkeys_layout_changed(f.p);
        if (SDL_GetCurrentVideoDriver() != NULL && strcmp(SDL_GetCurrentVideoDriver(), "x11") == 0 && allowed()) {
            User u;
            if (user_open(&u)) {
                LNV_CHECK(free_for_others(&u, 'k', 0x0Cu));
                (void)u.close(u.dpy);
            }
        }
        hx_close(&f);
        if (had) (void)setenv(ways[i].name, before, 1);
        else (void)unsetenv(ways[i].name);
    }
}

/* ---- The hook of SDL, for two ---------------------------------------------------------------- */

typedef struct Seen { unsigned long type; int count; bool pass; } Seen;

typedef struct ClientMessage {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long window, message_type;
    int format;
    long data[5];
    long room[16];                                         /* an XEvent is larger */
} ClientMessage;

static bool on_message(void *user, const void *xevent)
{
    Seen *const s = (Seen *)user;
    const ClientMessage *const ev = (const ClientMessage *)xevent;
    if (ev->type != 33 || ev->message_type != s->type) return true;
    ++s->count;
    return s->pass;
}

static int g_sdl_saw;
static bool SDLCALL on_sdl_event(void *user, SDL_Event *event)
{
    LNV_UNUSED(user);
    if (event->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) ++g_sdl_saw;
    return true;
}

static void message(Hx *f, User *u, unsigned long window, unsigned long type, unsigned long what)
{
    ClientMessage ev;
    LnvEvent got;
    memset(&ev, 0, sizeof(ev));
    ev.type = 33;
    ev.window = window;
    ev.message_type = type;
    ev.format = 32;
    ev.data[0] = (long)what;
    (void)u->send(u->dpy, window, 0, 0l, &ev);
    (void)u->sync(u->dpy, 0);
    while (lnv_platform_wait_event(f->p, 100 * LNV_NS_PER_MS, &got)) {}
}

/* A platform that never asked for hotkeys, after one that had some: nothing of the old one may be used any more (ASan). */
static void test_x11_after(void)
{
    const LnvHotkey h = hk(1u, 'j', CA, "a");
    union { LnvX11KeyEvent_ key; long room[24]; } ev;
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    SDL_Window **list;
    unsigned long xid;
    LnvEvent got;
    int count = 0;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    LNV_CHECK_OK(lnv_platform_hotkeys_set(f.p, &h, 1u));
    x11_close(&f, &u);
    if (!x11_open(&f, &u)) return;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "after";
    wd.width = wd.height = 100;
    LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));
    list = SDL_GetWindows(&count);
    LNV_REQUIRE(list != NULL && count == 1);
    xid = (unsigned long)SDL_GetNumberProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    SDL_free(list);
    memset(&ev, 0, sizeof(ev));
    ev.key.type = LNV_X11_KEY_PRESS_;
    ev.key.window = ev.key.root = u.root;
    ev.key.keycode = u.keycode(u.dpy, 'j');
    ev.key.state = 0x0Cu;
    (void)u.send(u.dpy, xid, 0, 0l, &ev);
    (void)u.sync(u.dpy, 0);
    while (lnv_platform_wait_event(f.p, 100 * LNV_NS_PER_MS, &got)) LNV_CHECK(got.type != LNV_EVENT_HOTKEY);
    lnv_platform_window_destroy(window);
    x11_close(&f, &u);
}

static void test_x11_hook(void)
{
    Seen first, second;
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *window = NULL;
    SDL_Window **list;
    unsigned long xid, protocols, delete_window;
    int count = 0;
    User u;
    Hx f;
    if (!x11_open(&f, &u)) return;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "hook";
    wd.width = wd.height = 100;
    LNV_CHECK_OK(lnv_platform_window_create(f.p, &wd, &window));
    list = SDL_GetWindows(&count);
    LNV_REQUIRE(list != NULL && count == 1);
    xid = (unsigned long)SDL_GetNumberProperty(SDL_GetWindowProperties(list[0]), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    SDL_free(list);
    protocols = u.atom(u.dpy, "WM_PROTOCOLS", 0);
    delete_window = u.atom(u.dpy, "WM_DELETE_WINDOW", 0);
    first.type = second.type = protocols;
    first.count = second.count = 0;
    first.pass = second.pass = true;
    g_sdl_saw = 0;
    LNV_CHECK(SDL_AddEventWatch(on_sdl_event, NULL));
    lnv_x11_hook_set_(LNV_X11_HOOK_DRAG_, on_message, &second);
    lnv_x11_hook_set_(LNV_X11_HOOK_HOTKEYS_, on_message, &first);
    message(&f, &u, xid, protocols, delete_window);        /* both see it, and SDL */
    LNV_CHECK(first.count == 1 && second.count == 1 && g_sdl_saw == 1);
    second.pass = false;
    message(&f, &u, xid, protocols, delete_window);        /* the second keeps it from SDL */
    LNV_CHECK(first.count == 2 && second.count == 2 && g_sdl_saw == 1);
    first.pass = false;
    message(&f, &u, xid, protocols, delete_window);        /* the first from both */
    LNV_CHECK(first.count == 3 && second.count == 2 && g_sdl_saw == 1);
    lnv_x11_hook_set_(LNV_X11_HOOK_HOTKEYS_, NULL, NULL);
    message(&f, &u, xid, protocols, delete_window);        /* one has gone, the other goes on */
    LNV_CHECK(first.count == 3 && second.count == 3 && g_sdl_saw == 1);
    second.pass = true;
    lnv_x11_hook_set_(LNV_X11_HOOK_DRAG_, NULL, NULL);
    message(&f, &u, xid, protocols, delete_window);
    LNV_CHECK(first.count == 3 && second.count == 3 && g_sdl_saw == 2);
    lnv_x11_hook_set_(LNV_X11_HOOK_HOTKEYS_, on_message, &first);
    message(&f, &u, xid, protocols, delete_window);        /* the first alone */
    LNV_CHECK(first.count == 4 && second.count == 3 && g_sdl_saw == 2);
    lnv_x11_hook_set_(LNV_X11_HOOK_HOTKEYS_, NULL, NULL);
    SDL_RemoveEventWatch(on_sdl_event, NULL);
    lnv_platform_window_destroy(window);
    x11_close(&f, &u);
}
#endif

LNV_TEST_SUITE(platform_hotkeys_sdl3) = {
    {"conformance.platform.hotkeys_no_display", test_no_display},
#if defined(_WIN32)
    {"platform.hotkeys.win32_codes", test_win32_codes},
    {"conformance.platform.hotkeys_win32", test_win32},
#elif defined(LNV_PLATFORM_MACOS)
    {"conformance.platform.hotkeys_macos", test_macos},
    {"conformance.platform.hotkeys_macos_layout", test_macos_layout},
#elif defined(LNV_PLATFORM_LINUX) && !defined(__ANDROID__)
    {"conformance.platform.x11_hook", test_x11_hook},
    {"conformance.platform.hotkeys_x11_press", test_x11_press},
    {"conformance.platform.hotkeys_x11_hold", test_x11_hold},
    {"conformance.platform.hotkeys_x11_of_others", test_x11_of_others},
    {"conformance.platform.hotkeys_x11_missing", test_x11_missing},
    {"conformance.platform.hotkeys_x11_keys", test_x11_keys},
    {"conformance.platform.hotkeys_x11_layout", test_x11_layout},
    {"conformance.platform.hotkeys_x11_focus", test_x11_focus},
    {"conformance.platform.hotkeys_x11_focus_repeat_window", test_x11_focus_repeat_window},
    {"conformance.platform.hotkeys_x11_xi2_on_demand", test_x11_xi2_on_demand},
    {"conformance.platform.hotkeys_x11_second_layout", test_x11_second_layout},
    {"conformance.platform.hotkeys_x11_num_lock_moves", test_x11_num_lock_moves},
    {"conformance.platform.hotkeys_x11_other_library", test_x11_other_library},
    {"conformance.platform.hotkeys_x11_after", test_x11_after},
    {"conformance.platform.hotkeys_wayland_session", test_wayland_session},
#endif
};
LNV_TEST_SUITE_COUNT(platform_hotkeys_sdl3);
