/*
 * Lunivect Platform - internal: global hotkeys (RFC-0042 section 5).
 * SPDX-License-Identifier: MIT
 * Not installed. hotkeys.c keeps the list and decides what to register; the systems only do what they are told.
 */
#ifndef LUNIVECT_SRC_PLATFORM_HOTKEYS_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_HOTKEYS_INTERNAL_H

#include "lunivect/hotkeys.h"

LNV_EXTERN_C_BEGIN

/* Numbers of registrations run from 1 to this and then begin again: Windows takes no more (0xC000 and up is for DLLs). */
#define LNV_HOTKEY_SERIAL_MAX_ 0xBFFFu

typedef struct LnvHotkeySystem_ {
    /* The number that the system has for the key with the keyboard layout of now. 0: none. NULL: it takes no key at all. */
    uint32_t (*code)(void *state, LnvKey key, LnvKeyMods mods);
    /* LNV_OK, or what goes into LnvHotkeyState::result. From now on `serial` comes with lnv_hotkeys_pressed_. */
    LnvResult (*add)(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods);
    void (*remove)(void *state, uint32_t serial, uint32_t code, LnvKeyMods mods);
    /* The keyboard has changed. True: the system must be told about every hotkey again, not only those with a new code. May be NULL. */
    bool (*layout_changed)(void *state);
    void (*close)(void *state);         /* after all hotkeys were removed */
} LnvHotkeySystem_;

/* From a system, on the platform thread: the hotkey with this number was pressed. False if there is none (any more). */
bool lnv_hotkeys_pressed_(LnvPlatform *p, uint32_t serial);

/* LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_UNSUPPORTED. They have the error of lnv_context_last_error set. */
#if defined(_WIN32)
typedef struct LnvWin32HotkeyOps_ {
    void *(*active_layout)(void *user);
    int16_t (*vk_scan)(uint16_t ch, void *layout, void *user);
    LnvResult (*reg)(uint32_t serial, uint32_t code, LnvKeyMods mods, void *user);
    void (*unreg)(uint32_t serial, void *user);
} LnvWin32HotkeyOps_;
LnvResult lnv_win32_hotkeys_open_(LnvPlatform *p, const LnvHotkeySystem_ **out_system, void **out_state);
LnvResult lnv_win32_hotkeys_open_for_test_(LnvPlatform *p, const LnvWin32HotkeyOps_ *ops, void *ops_user,
                                           const LnvHotkeySystem_ **out_system, void **out_state);
bool lnv_win32_hotkeys_deliver_for_test_(LnvPlatform *p, uint32_t serial);
uint32_t lnv_win32_hotkey_code_(LnvKey key, LnvKeyMods mods);
void *lnv_win32_hotkeys_window_for_test_(const LnvPlatform *p);
#elif defined(LNV_PLATFORM_MACOS)
#  define LNV_MACOS_HOTKEYS_SIGNATURE_ 0x4C6E766Bu   /* 'Lnvk': tells our hotkeys from those of other libraries in the program */
LnvResult lnv_macos_hotkeys_open_(LnvPlatform *p, const LnvHotkeySystem_ **out_system, void **out_state);
#elif defined(LNV_PLATFORM_LINUX)
LnvResult lnv_x11_hotkeys_open_(LnvPlatform *p, const LnvHotkeySystem_ **out_system, void **out_state);
void lnv_x11_hotkeys_disable_xi2_for_test_(bool disable);
#endif
#if defined(LNV_PLATFORM_HAS_SDL3) && (defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_MACOS))
uint32_t lnv_hotkeys_sdl_scancode_(LnvKey key);
#endif

/* From now on lnv_platform_hotkeys_set opens this one, whatever the backend is; NULL: the real one again. `system` must outlive the platform. */
void lnv_hotkeys_use_for_test_(const LnvHotkeySystem_ *system, void *state);
void *lnv_hotkeys_state_for_test_(const LnvPlatform *p);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_HOTKEYS_INTERNAL_H */
