/*
 * Lunivect Platform - global hotkeys on Windows: RegisterHotKey (RFC-0042 section 5.4).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"
#include "hotkeys_internal.h"

#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <SDL3/SDL.h>

#include <string.h>

static void *lnv_win32_real_active_layout_(void *user)
{
    HWND fg;
    HKL hkl = NULL;
    LNV_UNUSED(user);
    fg = GetForegroundWindow();
    if (fg != NULL) {
        const DWORD tid = GetWindowThreadProcessId(fg, NULL);
        if (tid != 0u) hkl = GetKeyboardLayout(tid);
    }
    if (hkl == NULL) hkl = GetKeyboardLayout(0u);
    return (void *)hkl;
}

static int16_t lnv_win32_real_vk_scan_(uint16_t ch, void *layout, void *user)
{
    LNV_UNUSED(user);
    return (int16_t)(layout != NULL ? VkKeyScanExW((WCHAR)ch, (HKL)layout) : VkKeyScanW((WCHAR)ch));
}

static uint32_t lnv_win32_hotkey_code_with_(LnvKey key, LnvKeyMods mods, void *layout,
                                            int16_t (*vk_scan)(uint16_t, void *, void *), void *user)
{
    /* From Print Screen (scancode 70) to the menu key (101). VK_RETURN is also the Enter of the main block, so that of the
     * keypad (88) cannot be told apart, and 100 is the key next to the left Shift, whose place no layout says. */
    static const uint8_t others[32] = {
        VK_SNAPSHOT, VK_SCROLL, VK_PAUSE, VK_INSERT, VK_HOME, VK_PRIOR, VK_DELETE, VK_END, VK_NEXT, VK_RIGHT, VK_LEFT, VK_DOWN, VK_UP, VK_NUMLOCK, VK_DIVIDE, VK_MULTIPLY,
        VK_SUBTRACT, VK_ADD, 0, VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, VK_NUMPAD0, VK_DECIMAL, 0, VK_APPS,
    };
    if ((key & LNV_KEY_SCANCODE_MASK) != 0u) {
        const uint32_t scancode = key & ~LNV_KEY_SCANCODE_MASK;
        if (scancode >= LNV_SCANCODE_F1 && scancode <= LNV_SCANCODE_F12) return VK_F1 + (scancode - LNV_SCANCODE_F1);
        if (scancode >= 104u && scancode <= 115u) return VK_F13 + (scancode - 104u);
        if (scancode >= 70u && scancode < 70u + LNV_ARRAY_COUNT(others)) {
            const uint32_t vk = others[scancode - 70u];
            /* Windows reports Ctrl+Pause as VK_CANCEL rather than VK_PAUSE (KI-2129). */
            return vk == VK_PAUSE && (mods & LNV_MOD_CTRL) != 0u ? VK_CANCEL : vk;
        }
        return 0u;
    }
    switch (key) {
    case LNV_KEY_RETURN: return VK_RETURN;
    case LNV_KEY_ESCAPE: return VK_ESCAPE;
    case LNV_KEY_BACKSPACE: return VK_BACK;
    case LNV_KEY_TAB: return VK_TAB;
    case LNV_KEY_SPACE: return VK_SPACE;
    case LNV_KEY_DELETE: return VK_DELETE;
    default: break;
    }
    /* These keys have the same number in every layout, also in a Cyrillic one that cannot type "a". */
    if (key >= (LnvKey)'a' && key <= (LnvKey)'z') return key - (LnvKey)'a' + 'A';
    if (key >= (LnvKey)'0' && key <= (LnvKey)'9') return key;
    if (key <= 0xFFFFu) {
        const int16_t found = vk_scan((uint16_t)key, layout, user);
        if (found != -1) return (uint32_t)found & 0xFFu;
    }
    return 0u;
}

/* The virtual key: for a character the one that types it with the layout of now, with Shift or not. */
uint32_t lnv_win32_hotkey_code_(LnvKey key, LnvKeyMods mods)
{
    return lnv_win32_hotkey_code_with_(key, mods, lnv_win32_real_active_layout_(NULL), lnv_win32_real_vk_scan_, NULL);
}

typedef struct LnvWin32Hotkeys_ {
    LnvPlatform *p;
    HWND window;                     /* gets WM_HOTKEY; it is only there for messages (NULL under fake test ops) */
    const LnvWin32HotkeyOps_ *ops;   /* NULL: real Win32 calls */
    void *ops_user;
    void *layout;                    /* last observed foreground HKL */
} LnvWin32Hotkeys_;

static void *lnv_win32_hotkeys_active_layout_(const LnvWin32Hotkeys_ *h)
{
    return h->ops != NULL ? h->ops->active_layout(h->ops_user) : lnv_win32_real_active_layout_(NULL);
}

static bool lnv_win32_hotkeys_on_hotkey_(LnvWin32Hotkeys_ *h, uint32_t serial)
{
    void *const now = lnv_win32_hotkeys_active_layout_(h);
    /* Windows sends WM_INPUTLANGCHANGE only to the focused window; check the foreground thread's
     * layout on each hotkey press so punctuation hotkeys follow switches made in another program
     * (KI-2127). If this hotkey moved, its serial changes and the stale press is not dispatched. */
    if (now != NULL && now != h->layout && h->p->hotkeys != NULL && h->p->hotkeys_layout_changed != NULL) {
        h->p->hotkeys_layout_changed(h->p);
        lnv_platform_wake(h->p);
    }
    return lnv_hotkeys_pressed_(h->p, serial);
}

static LRESULT CALLBACK lnv_win32_hotkeys_proc_(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_HOTKEY) {
        LnvWin32Hotkeys_ *const h = (LnvWin32Hotkeys_ *)(uintptr_t)GetWindowLongPtrW(window, GWLP_USERDATA);
        if (h != NULL && wp > 0u && wp <= LNV_HOTKEY_SERIAL_MAX_) (void)lnv_win32_hotkeys_on_hotkey_(h, (uint32_t)wp);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

static uint32_t lnv_win32_hotkeys_code_(void *state, LnvKey key, LnvKeyMods mods)
{
    const LnvWin32Hotkeys_ *const h = (const LnvWin32Hotkeys_ *)state;
    return lnv_win32_hotkey_code_with_(key, mods, h->layout,
                                       h->ops != NULL ? h->ops->vk_scan : lnv_win32_real_vk_scan_, h->ops_user);
}

static LnvResult lnv_win32_hotkeys_add_(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    const LnvWin32Hotkeys_ *const h = (const LnvWin32Hotkeys_ *)state;
    const UINT m = ((mods & LNV_MOD_SHIFT) != 0u ? MOD_SHIFT : 0u) | ((mods & LNV_MOD_CTRL) != 0u ? MOD_CONTROL : 0u) | ((mods & LNV_MOD_ALT) != 0u ? MOD_ALT : 0u) |
                   ((mods & LNV_MOD_SUPER) != 0u ? MOD_WIN : 0u);
    DWORD error;
    if (h->ops != NULL) return h->ops->reg(serial, code, mods, h->ops_user);
    if (RegisterHotKey(h->window, (int)serial, m | MOD_NOREPEAT, code)) return LNV_OK;
    error = GetLastError();
    if (error == ERROR_HOTKEY_ALREADY_REGISTERED) return LNV_ERR_ALREADY_EXISTS;
    LNV_LOG_WARNF(h->p->ctx, "platform", "RegisterHotKey failed with error %lu", (unsigned long)error);
    return LNV_ERR_IO;
}

static void lnv_win32_hotkeys_remove_(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    const LnvWin32Hotkeys_ *const h = (const LnvWin32Hotkeys_ *)state;
    LNV_UNUSED(code);
    LNV_UNUSED(mods);
    if (h->ops != NULL) {
        h->ops->unreg(serial, h->ops_user);
        return;
    }
    (void)UnregisterHotKey(h->window, (int)serial);
}

static bool lnv_win32_hotkeys_layout_changed_(void *state)
{
    LnvWin32Hotkeys_ *const h = (LnvWin32Hotkeys_ *)state;
    h->layout = lnv_win32_hotkeys_active_layout_(h);
    return false;
}

static void lnv_win32_hotkeys_close_(void *state)
{
    LnvWin32Hotkeys_ *const h = (LnvWin32Hotkeys_ *)state;
    LnvPlatform *const p = h->p;
    if (h->window != NULL) (void)DestroyWindow(h->window);
    lnv_free(p->allocator, h, sizeof(*h), sizeof(void *));
}

static const LnvHotkeySystem_ g_lnv_win32_hotkeys_sys_ = {
    lnv_win32_hotkeys_code_,
    lnv_win32_hotkeys_add_,
    lnv_win32_hotkeys_remove_,
    lnv_win32_hotkeys_layout_changed_,
    lnv_win32_hotkeys_close_,
};

LnvResult lnv_win32_hotkeys_open_(LnvPlatform *p, const LnvHotkeySystem_ **out_system, void **out_state)
{
    const char *const driver = SDL_GetCurrentVideoDriver();
    LnvWin32Hotkeys_ *h;
    if (driver == NULL || strcmp(driver, "windows") != 0) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_hotkeys_set: SDL has no Windows display (driver \"%s\")", driver != NULL ? driver : "");
    }
    h = (LnvWin32Hotkeys_ *)lnv_alloc(p->allocator, sizeof(*h), sizeof(void *));
    if (h == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_hotkeys_set: out of memory");
    memset(h, 0, sizeof(*h));
    h->p = p;
    /* A class that Windows has already; SDL takes the messages of every window of this thread. */
    h->window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    if (h->window == NULL) {
        const DWORD error = GetLastError();
        lnv_free(p->allocator, h, sizeof(*h), sizeof(void *));
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_hotkeys_set: no window for messages, error %lu", (unsigned long)error);
    }
    h->layout = lnv_win32_hotkeys_active_layout_(h);
    (void)SetWindowLongPtrW(h->window, GWLP_USERDATA, (LONG_PTR)h);
    (void)SetWindowLongPtrW(h->window, GWLP_WNDPROC, (LONG_PTR)lnv_win32_hotkeys_proc_);
    *out_system = &g_lnv_win32_hotkeys_sys_;
    *out_state = h;
    return LNV_OK;
}

LnvResult lnv_win32_hotkeys_open_for_test_(LnvPlatform *p, const LnvWin32HotkeyOps_ *ops, void *ops_user,
                                           const LnvHotkeySystem_ **out_system, void **out_state)
{
    LnvWin32Hotkeys_ *h;
    if (p == NULL || ops == NULL || out_system == NULL || out_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    h = (LnvWin32Hotkeys_ *)lnv_alloc(p->allocator, sizeof(*h), sizeof(void *));
    if (h == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(h, 0, sizeof(*h));
    h->p = p;
    h->ops = ops;
    h->ops_user = ops_user;
    h->layout = lnv_win32_hotkeys_active_layout_(h);
    *out_system = &g_lnv_win32_hotkeys_sys_;
    *out_state = h;
    return LNV_OK;
}

bool lnv_win32_hotkeys_deliver_for_test_(LnvPlatform *p, uint32_t serial)
{
    LnvWin32Hotkeys_ *const h = (LnvWin32Hotkeys_ *)lnv_hotkeys_state_for_test_(p);
    if (h == NULL || serial == 0u || serial > LNV_HOTKEY_SERIAL_MAX_) return false;
    return lnv_win32_hotkeys_on_hotkey_(h, serial);
}

void *lnv_win32_hotkeys_window_for_test_(const LnvPlatform *p)
{
    const LnvWin32Hotkeys_ *const h = (const LnvWin32Hotkeys_ *)lnv_hotkeys_state_for_test_(p);
    return h != NULL ? (void *)h->window : NULL;
}

#endif
