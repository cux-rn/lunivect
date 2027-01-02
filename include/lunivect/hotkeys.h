/*
 * Lunivect Platform - global hotkeys: keys that reach the application also while another program has the focus (RFC-0042 section 5).
 * SPDX-License-Identifier: MIT
 *
 * Windows, macOS and X11. In a Wayland session this is not done yet: every hotkey has the state LNV_ERR_UNSUPPORTED there.
 *
 * @stability experimental
 */
#ifndef LUNIVECT_HOTKEYS_H
#define LUNIVECT_HOTKEYS_H

#include "lunivect/core/event.h"
#include "lunivect/platform.h"

#include <string.h>

LNV_EXTERN_C_BEGIN

#define LNV_HOTKEYS_MAX                  64u
#define LNV_HOTKEY_MAX_NAME_BYTES        64u
#define LNV_HOTKEY_MAX_DESCRIPTION_BYTES 256u
#define LNV_HOTKEY_MAX_TRIGGER_BYTES     128u   /* with the NUL */

/** One hotkey of the list (array element, no `size`). @stability experimental */
typedef struct LnvHotkey {
    uint32_t id;                 /* not 0, once in the list; comes back in LNV_EVENT_HOTKEY */
    LnvKey key;                  /* as in LnvKeyEventData. Letters, digits, punctuation, Space, Enter, Tab, Escape, Backspace
                                  * and Delete need CTRL, ALT or SUPER; others (F9, Print Screen) may be alone. Not a modifier key */
    LnvKeyMods mods;             /* LNV_MOD_SHIFT, _CTRL, _ALT, _SUPER; others are refused */
    const char *name;            /* "toggle-recording": A-Z a-z 0-9 - _, once in the list. Keep it the same in later versions:
                                  * a Wayland desktop remembers by it what the user has chosen */
    const char *description;     /* what it does, in the language of the user, UTF-8, not empty; a Wayland desktop shows it */
} LnvHotkey;

/** Whether one hotkey works. @stability experimental */
typedef struct LnvHotkeyState {
    uint32_t size;               /* = sizeof(LnvHotkeyState) */
    LnvResult result;            /* LNV_OK: it works.
                                  * LNV_ERR_ALREADY_EXISTS: another program has it (Windows, X11), or this keyboard has the
                                  * character on the same key as that of another hotkey, as 1 and !.
                                  * LNV_ERR_ACCESS_DENIED: the user or the desktop refused it (Wayland).
                                  * LNV_ERR_BUSY: the desktop has not answered yet (Wayland).
                                  * LNV_ERR_UNSUPPORTED: the system does not take this key, the keyboard layout does not have it,
                                  * or the desktop has no hotkeys.
                                  * LNV_ERR_IO: any other failure; the log says which. */
    char trigger[LNV_HOTKEY_MAX_TRIGGER_BYTES];
                                 /* Wayland: the keys as the desktop names them, which may be others than asked for. "" there:
                                  * the desktop does not say, or the user has given it no keys; point to the settings of the
                                  * desktop. Always "" elsewhere */
} LnvHotkeyState;

/** Return a state with `size` set and the rest 0. @stability experimental */
LNV_INLINE LnvHotkeyState lnv_hotkey_state_default(void)
{
    LnvHotkeyState s;
    memset(&s, 0, sizeof(s));
    s.size = (uint32_t)sizeof(s);
    return s;
}

/**
 * Replace all global hotkeys of the application: they arrive as LNV_EVENT_HOTKEY also while another program has the focus.
 * Hotkeys that are in the old list too, with the same key, keep working without a gap. NULL and 0 remove all, which works
 * everywhere; lnv_platform_destroy does it as well. LNV_OK means that the list was taken: one hotkey can still fail alone,
 * see lnv_platform_hotkey_state. Set the same list again to try those once more that another program had.
 * A key is a character, wherever the keyboard layout has it; when the user changes the layout, the hotkeys move with it, and
 * LNV_EVENT_HOTKEYS_CHANGED comes if one of them works no more, or works now. If the user does that in another program, Windows
 * sends no background notification, so punctuation hotkeys refresh on the next hotkey press or when a window of this program gets
 * focus/input again.
 * Wayland (see above; when it is done): the desktop may show a dialog. Call it once after the start and when the user has
 * changed something, not more often; LNV_EVENT_HOTKEYS_CHANGED follows when the answer is there. LnvPlatformDesc::app_id
 * should be set.
 * Windows: Ctrl+Alt is AltGr on many keyboards and types letters there; F12 belongs to the debugger.
 * macOS: other programs can have the same hotkey, and all of them get it.
 * @thread platform-thread
 * @ownership Borrows `platform`; copies `hotkeys` and its strings before it returns.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (too many, or a string is too long),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO (the connection to the system failed), LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_UNSUPPORTED (Android, iOS, the host backend, no display). After an error the old hotkeys stay.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_hotkeys_set(LnvPlatform *platform, const LnvHotkey *hotkeys, uint32_t count);

/**
 * Ask whether the hotkey with this id works, and with which keys.
 * @thread platform-thread
 * @ownership Borrows `platform`; writes `*out_state` within `out_state->size`. After an error it is untouched.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no such id in the list), LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_platform_hotkey_state(const LnvPlatform *platform, uint32_t id, LnvHotkeyState *out_state);

LNV_EXTERN_C_END

#endif /* LUNIVECT_HOTKEYS_H */
