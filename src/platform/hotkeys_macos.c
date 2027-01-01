/*
 * Lunivect Platform - global hotkeys on macOS: RegisterEventHotKey (RFC-0042 section 5.4).
 * SPDX-License-Identifier: MIT
 *
 * Part of Carbon, but not deprecated, and there is nothing newer that works without the permission to read all keys. Main
 * thread only. The system does not say that another program has the same hotkey: both get it.
 */
#include "platform_internal.h"
#include "hotkeys_internal.h"

#if defined(LNV_PLATFORM_MACOS) && defined(LNV_PLATFORM_HAS_SDL3)

#include <Carbon/Carbon.h>
#include <SDL3/SDL.h>

#include <string.h>

typedef struct LnvMacosHotkeys_ {
    LnvPlatform *p;
    EventHandlerRef handler;
    uint32_t count;
    struct { uint32_t serial; EventHotKeyRef ref; } keys[LNV_HOTKEYS_MAX];
} LnvMacosHotkeys_;

/* Virtual keys (kVK_*) plus 1, by USB scancode from A (4) to F20 (111); 0: there is none. */
static const uint8_t lnv_macos_hotkeys_codes_[108] = {
    /* A to Z */ 0x01, 0x0C, 0x09, 0x03, 0x0F, 0x04, 0x06, 0x05, 0x23, 0x27, 0x29, 0x26, 0x2F, 0x2E, 0x20, 0x24, 0x0D, 0x10, 0x02, 0x12, 0x21, 0x0A, 0x0E, 0x08, 0x11, 0x07,
    /* 1 to 0 */ 0x13, 0x14, 0x15, 0x16, 0x18, 0x17, 0x1B, 0x1D, 0x1A, 0x1E,
    /* Return, Escape, Backspace, Tab, Space */ 0x25, 0x36, 0x34, 0x31, 0x32,
    /* - = [ ] \ non-US # ; ' ` , . / */ 0x1C, 0x19, 0x22, 0x1F, 0x2B, 0x2B, 0x2A, 0x28, 0x33, 0x2C, 0x30, 0x2D,
    /* Caps Lock */ 0,
    /* F1 to F12 */ 0x7B, 0x79, 0x64, 0x77, 0x61, 0x62, 0x63, 0x65, 0x66, 0x6E, 0x68, 0x70,
    /* Print Screen, Scroll Lock, Pause: F13 to F15, which SDL reports as these */ 0x6A, 0x6C, 0x72,
    /* Insert (Help), Home, Page Up, Delete, End, Page Down */ 0x73, 0x74, 0x75, 0x76, 0x78, 0x7A,
    /* Right, Left, Down, Up */ 0x7D, 0x7C, 0x7E, 0x7F,
    /* keypad: Clear / * - + Enter 1 to 9 0 . */ 0x48, 0x4C, 0x44, 0x4F, 0x46, 0x4D, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x5C, 0x5D, 0x53, 0x42,
    /* next to the left Shift, menu, power, keypad = */ 0x0B, 0x6F, 0, 0x52,
    /* F13 to F20 */ 0x6A, 0x6C, 0x72, 0x6B, 0x41, 0x50, 0x51, 0x5B,
};

/* What a virtual key types. 0: nothing, or something that is no one character. */
static uint32_t lnv_macos_hotkeys_types_(const UCKeyboardLayout *layout, uint32_t virtual_key, bool shift)
{
    UInt32 dead = 0;
    UniChar s[8];
    UniCharCount n = 0;
    if (UCKeyTranslate(layout, (UInt16)virtual_key, kUCKeyActionDown, shift ? shiftKey >> 8 : 0, LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead,
                       LNV_ARRAY_COUNT(s), &n, s) != noErr) {
        return 0u;
    }
    return n == 1 ? s[0] : 0u;
}

/* The key that LnvKeyEventData calls `key` with the layout of now, else one that types it with Shift: its virtual key plus 1. 0: none.
 * SDL has such a list as well, but makes it anew only when a window of ours gets a key. The two exceptions are SDL's:
 * SDL_HINT_KEYCODE_OPTIONS. */
static uint32_t lnv_macos_hotkeys_find_(const UCKeyboardLayout *layout, LnvKey key)
{
    /* From A (4) to / (56) on an American keyboard; 100, next to the left Shift, is not there. */
    static const char *const american[2] = {"abcdefghijklmnopqrstuvwxyz1234567890\r\033\b\t -=[]\\#;'`,./",
                                            "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\r\033\b\t _+{}|~:\"~<>?"};
    const uint32_t digits = LNV_SCANCODE_A + 26u;
    bool latin = false, numbers = true;
    uint32_t sc, turn;
    for (sc = LNV_SCANCODE_A; sc < LNV_SCANCODE_A + 4u; ++sc) {
        const uint32_t c = lnv_macos_hotkeys_types_(layout, lnv_macos_hotkeys_codes_[sc - LNV_SCANCODE_A] - 1u, false);
        latin = latin || (c != 0u && c <= 0xFFu);          /* Russian, Greek, Thai: the keys go by their American names */
    }
    for (sc = digits; sc < digits + 10u; ++sc) {            /* French: the digits need Shift, and the keys are called by them */
        const uint32_t vk = lnv_macos_hotkeys_codes_[sc - LNV_SCANCODE_A] - 1u;
        const uint32_t c = lnv_macos_hotkeys_types_(layout, vk, false), d = lnv_macos_hotkeys_types_(layout, vk, true);
        numbers = numbers && !(c >= '0' && c <= '9') && d >= '0' && d <= '9';
    }
    for (turn = 0u; turn < 2u; ++turn) {
        for (sc = LNV_SCANCODE_A; sc <= 100u; sc = sc == 56u ? 100u : sc + 1u) {
            const uint32_t vk = lnv_macos_hotkeys_codes_[sc - LNV_SCANCODE_A] - 1u;
            const bool digit = numbers && sc >= digits && sc < digits + 10u;
            const uint32_t c = latin        ? lnv_macos_hotkeys_types_(layout, vk, digit || turn == 1u)
                               : sc <= 56u ? (uint32_t)(unsigned char)american[turn][sc - LNV_SCANCODE_A]
                                            : 0u;
            if (c == key) return vk + 1u;
        }
    }
    return 0u;
}

static uint32_t lnv_macos_hotkeys_code_(void *state, LnvKey key, LnvKeyMods mods)
{
    uint32_t scancode = key & ~LNV_KEY_SCANCODE_MASK, code;
    if ((key & LNV_KEY_SCANCODE_MASK) == 0u) {
        const TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
        const CFDataRef data = source != NULL ? (CFDataRef)TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData) : NULL;
        if (data != NULL) {
            code = lnv_macos_hotkeys_find_((const UCKeyboardLayout *)(const void *)CFDataGetBytePtr(data), key);
            CFRelease(source);
            return code;
        }
        if (source != NULL) CFRelease(source);
        scancode = lnv_hotkeys_sdl_scancode_(key);
    }
    code = scancode >= 4u && scancode < 4u + LNV_ARRAY_COUNT(lnv_macos_hotkeys_codes_) ? lnv_macos_hotkeys_codes_[scancode - 4u] : 0u;
    LNV_UNUSED(state);
    LNV_UNUSED(mods);
    /* Keyboards with the ISO layout report these two the other way round (as SDL_cocoakeyboard.m has it). */
    if ((code == 0x0Bu || code == 0x33u) && KBGetLayoutType(LMGetKbdType()) == kKeyboardISO) code = code == 0x0Bu ? 0x33u : 0x0Bu;
    return code;
}

static OSStatus lnv_macos_hotkeys_event_(EventHandlerCallRef next, EventRef event, void *user)
{
    const LnvMacosHotkeys_ *const h = (const LnvMacosHotkeys_ *)user;
    EventHotKeyID id;
    LNV_UNUSED(next);
    memset(&id, 0, sizeof(id));
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, NULL, sizeof(id), NULL, &id) != noErr || id.signature != LNV_MACOS_HOTKEYS_SIGNATURE_) {
        return eventNotHandledErr;                         /* that of another library in this program */
    }
    (void)lnv_hotkeys_pressed_(h->p, id.id);
    return noErr;
}

static LnvResult lnv_macos_hotkeys_add_(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    LnvMacosHotkeys_ *const h = (LnvMacosHotkeys_ *)state;
    const UInt32 m = ((mods & LNV_MOD_SHIFT) != 0u ? (UInt32)shiftKey : 0u) | ((mods & LNV_MOD_CTRL) != 0u ? (UInt32)controlKey : 0u) |
                     ((mods & LNV_MOD_ALT) != 0u ? (UInt32)optionKey : 0u) | ((mods & LNV_MOD_SUPER) != 0u ? (UInt32)cmdKey : 0u);
    EventHotKeyID id;
    EventHotKeyRef ref = NULL;
    OSStatus status;
    id.signature = LNV_MACOS_HOTKEYS_SIGNATURE_;
    id.id = serial;
    status = RegisterEventHotKey((UInt32)(code - 1u), m, id, GetApplicationEventTarget(), kEventHotKeyNoOptions, &ref);
    if (status == eventHotKeyExistsErr) return LNV_ERR_ALREADY_EXISTS;
    if (status != noErr || ref == NULL) {
        LNV_LOG_WARNF(h->p->ctx, "platform", "RegisterEventHotKey failed with status %ld", (long)status);
        return LNV_ERR_IO;
    }
    h->keys[h->count].serial = serial;
    h->keys[h->count].ref = ref;
    ++h->count;
    return LNV_OK;
}

static void lnv_macos_hotkeys_remove_(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods)
{
    LnvMacosHotkeys_ *const h = (LnvMacosHotkeys_ *)state;
    uint32_t i;
    LNV_UNUSED(code);
    LNV_UNUSED(mods);
    for (i = 0u; i < h->count && h->keys[i].serial != serial; ++i) {}
    if (i == h->count) return;
    (void)UnregisterEventHotKey(h->keys[i].ref);
    h->keys[i] = h->keys[--h->count];
}

/* Also when the user does it in another program. It comes from the run loop, on the main thread. */
static void lnv_macos_hotkeys_layout_(CFNotificationCenterRef center, void *observer, CFNotificationName name, const void *object, CFDictionaryRef info)
{
    LnvPlatform *const p = ((LnvMacosHotkeys_ *)observer)->p;
    LNV_UNUSED(center);
    LNV_UNUSED(name);
    LNV_UNUSED(object);
    LNV_UNUSED(info);
    if (p->hotkeys == NULL) return;
    p->hotkeys_layout_changed(p);
    lnv_platform_wake(p);                                   /* there can be an event, and SDL does not know of it */
}

static void lnv_macos_hotkeys_close_(void *state)
{
    LnvMacosHotkeys_ *const h = (LnvMacosHotkeys_ *)state;
    CFNotificationCenterRemoveObserver(CFNotificationCenterGetDistributedCenter(), h, kTISNotifySelectedKeyboardInputSourceChanged, NULL);
    (void)RemoveEventHandler(h->handler);
    lnv_free(h->p->allocator, h, sizeof(*h), sizeof(void *));
}

LnvResult lnv_macos_hotkeys_open_(LnvPlatform *p, const LnvHotkeySystem_ **out_system, void **out_state)
{
    static const LnvHotkeySystem_ system = {lnv_macos_hotkeys_code_, lnv_macos_hotkeys_add_, lnv_macos_hotkeys_remove_, NULL, lnv_macos_hotkeys_close_};
    static const EventTypeSpec pressed = {kEventClassKeyboard, kEventHotKeyPressed};
    const char *const driver = SDL_GetCurrentVideoDriver();
    LnvMacosHotkeys_ *h;
    OSStatus status;
    if (driver == NULL || strcmp(driver, "cocoa") != 0) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_hotkeys_set: SDL has no Cocoa display (driver \"%s\")", driver != NULL ? driver : "");
    }
    h = (LnvMacosHotkeys_ *)lnv_alloc(p->allocator, sizeof(*h), sizeof(void *));
    if (h == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_hotkeys_set: out of memory");
    memset(h, 0, sizeof(*h));
    h->p = p;
    status = InstallEventHandler(GetApplicationEventTarget(), lnv_macos_hotkeys_event_, 1, &pressed, h, &h->handler);
    if (status != noErr) {
        lnv_free(p->allocator, h, sizeof(*h), sizeof(void *));
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_hotkeys_set: InstallEventHandler failed with status %ld", (long)status);
    }
    CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), h, lnv_macos_hotkeys_layout_, kTISNotifySelectedKeyboardInputSourceChanged, NULL,
                                    CFNotificationSuspensionBehaviorDeliverImmediately);
    *out_system = &system;
    *out_state = h;
    return LNV_OK;
}

#endif
