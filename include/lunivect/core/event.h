/*
 * Lunivect Core - input and window events (RFC-0002).
 * SPDX-License-Identifier: MIT
 *
 * Events live in Core because the UI module consumes them without depending on Platform
 * (04-modules.md): the platform layer (or an embedding host) produces them, the UI reads them.
 *
 * Strings inside an event (text input, composition, dropped paths, dialog results) are owned by
 * the producer: with Lunivect's platform layer they stay valid until the next
 * lnv_platform_poll_event / lnv_platform_wait_event call on the same platform.
 * Coordinates and sizes are in device-independent pixels (DIP) unless a field says otherwise.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_EVENT_H
#define LUNIVECT_CORE_EVENT_H

#include "lunivect/core/base.h"
#include "lunivect/core/math.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvEventType;
#define LNV_EVENT_NONE 0u
/* application */
#define LNV_EVENT_QUIT_REQUESTED 0x100u      /* the user asked to quit (e.g. last window closed, Cmd+Q) */
#define LNV_EVENT_TERMINATING 0x101u         /* the session ends; not cancellable */
#define LNV_EVENT_THEME_CHANGED 0x102u       /* light/dark preference changed */
#define LNV_EVENT_SYSTEM_PREFS_CHANGED 0x103u /* system appearance/accessibility prefs changed (RFC-0026 §6.1) */
#define LNV_EVENT_LOCALE_CHANGED 0x104u      /* preferred system locales changed (RFC-0026 §6.1) */
#define LNV_EVENT_WILL_ENTER_BACKGROUND 0x105u /* app about to become invisible: drain GPU (RFC-0025 §2.2) */
#define LNV_EVENT_DID_ENTER_BACKGROUND 0x106u  /* app is no longer visible (RFC-0025 §2.2) */
#define LNV_EVENT_WILL_ENTER_FOREGROUND 0x107u /* app about to become visible (RFC-0025 §2.2) */
#define LNV_EVENT_DID_ENTER_FOREGROUND 0x108u  /* app is active in foreground again (RFC-0025 §2.2) */
#define LNV_EVENT_LOW_MEMORY 0x109u            /* OS memory pressure; u.low_memory (RFC-0025 §2.2) */
#define LNV_EVENT_BACK_REQUESTED 0x10Au        /* system back / predictive back; u.back (RFC-0025 §2.2) */
/* windows (window_id set; LnvWindowEventData) */
#define LNV_EVENT_WINDOW_SHOWN 0x200u
#define LNV_EVENT_WINDOW_HIDDEN 0x201u
#define LNV_EVENT_WINDOW_EXPOSED 0x202u      /* contents must be redrawn */
#define LNV_EVENT_WINDOW_MOVED 0x203u        /* x, y: position in DIP */
#define LNV_EVENT_WINDOW_RESIZED 0x204u      /* width, height: new size in DIP; pixel_width/height too */
#define LNV_EVENT_WINDOW_SCALE_CHANGED 0x205u /* scale: new content scale (pixels per DIP) */
#define LNV_EVENT_WINDOW_MINIMIZED 0x206u
#define LNV_EVENT_WINDOW_MAXIMIZED 0x207u
#define LNV_EVENT_WINDOW_RESTORED 0x208u
#define LNV_EVENT_WINDOW_FOCUS_GAINED 0x209u
#define LNV_EVENT_WINDOW_FOCUS_LOST 0x20Au
#define LNV_EVENT_WINDOW_CLOSE_REQUESTED 0x20Bu
#define LNV_EVENT_WINDOW_ENTER_FULLSCREEN 0x20Cu
#define LNV_EVENT_WINDOW_LEAVE_FULLSCREEN 0x20Du
#define LNV_EVENT_WINDOW_POINTER_ENTER 0x20Eu
#define LNV_EVENT_WINDOW_POINTER_LEAVE 0x20Fu
#define LNV_EVENT_SURFACE_CREATED 0x210u       /* native render surface ready/recreated (RFC-0025 §2.2) */
#define LNV_EVENT_SURFACE_DESTROYED 0x211u     /* native render surface detached; device kept (RFC-0025 §2.2) */
#define LNV_EVENT_INSETS_CHANGED 0x212u        /* safe area / cutout / gesture bar / IME insets changed (RFC-0025 §2.2) */
#define LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED 0x213u /* ask lnv_platform_window_display_color, which starts these events; no data
                                                       * (RFC-0055) */
/* keyboard and text (LnvKeyEventData, LnvTextEventData, LnvTextEditingEventData, LnvTextReplaceEventData) */
#define LNV_EVENT_KEY_DOWN 0x300u
#define LNV_EVENT_KEY_UP 0x301u
#define LNV_EVENT_TEXT_INPUT 0x302u          /* committed text (UTF-8) */
#define LNV_EVENT_TEXT_EDITING 0x303u        /* input-method composition in progress */
#define LNV_EVENT_TEXT_REPLACE 0x304u        /* replace mirror range [a, b) with text/sel/comp (RFC-0025 §5.2) */
/* pointers (LnvPointerEventData) */
#define LNV_EVENT_POINTER_DOWN 0x400u
#define LNV_EVENT_POINTER_UP 0x401u
#define LNV_EVENT_POINTER_MOVE 0x402u
#define LNV_EVENT_POINTER_WHEEL 0x403u
#define LNV_EVENT_POINTER_CANCEL 0x404u      /* a touch was taken over by the system */
/* gestures that the system recognizes on a touchpad (LnvGestureEventData, RFC-0025 §8.3); never for a touch screen */
#define LNV_EVENT_GESTURE_PINCH 0x410u
#define LNV_EVENT_GESTURE_ROTATE 0x411u
#define LNV_EVENT_GESTURE_SWIPE 0x412u
/* drag and drop onto a window (LnvDropEventData) */
#define LNV_EVENT_DROP_BEGIN 0x500u
#define LNV_EVENT_DROP_FILE 0x501u           /* text: a file path (UTF-8) */
#define LNV_EVENT_DROP_TEXT 0x502u           /* text: dropped text */
#define LNV_EVENT_DROP_POSITION 0x503u       /* the drag moved over the window */
#define LNV_EVENT_DROP_COMPLETE 0x504u
#define LNV_EVENT_DRAG_OUT_COMPLETE 0x505u   /* outgoing drag ended; window_id is always 0 (RFC-0026 §4.3) */
/* other */
#define LNV_EVENT_CLIPBOARD_CHANGED 0x600u
#define LNV_EVENT_DISPLAYS_CHANGED 0x601u    /* a display was added, removed or changed */
#define LNV_EVENT_FILE_DIALOG 0x602u         /* LnvFileDialogEventData */
#define LNV_EVENT_TRAY_ACTIVATED 0x603u      /* LnvTrayEventData (RFC-0026 §5) */
#define LNV_EVENT_APP_MENU_ACTIVATED 0x604u  /* LnvAppMenuEventData; window_id is always 0 (RFC-0026 §7) */
#define LNV_EVENT_MEDIA_CONTROL 0x605u       /* LnvMediaControlEventData; window_id is always 0 (RFC-0031 §2.1) */
#define LNV_EVENT_OPEN_FILES 0x606u          /* LnvOpenFilesEventData; window_id is always 0 (RFC-0032 §2.1) */
/* 0x607 is reserved for clicks on the tray icon (RFC-0042 §4) */
#define LNV_EVENT_HOTKEY 0x608u              /* LnvHotkeyEventData, see lunivect/hotkeys.h: pressed; not repeated while the keys
                                              * are held; window_id is always 0 (RFC-0042 §5) */
#define LNV_EVENT_HOTKEYS_CHANGED 0x609u     /* the state of some hotkey has changed: ask lnv_platform_hotkey_state; window_id is always 0 */
#define LNV_EVENT_AUDIO_INTERRUPTION 0x60Au  /* the system takes the sound, or gives it back; u.audio_interruption (RFC-0025 §8.5.2) */
#define LNV_EVENT_AUDIO_ROUTE_CHANGED 0x60Bu /* headphones and the like come and go; u.audio_route */
#define LNV_EVENT_GPU_DEVICE_LOST 0x700u     /* posted by App (RFC-0001) */
#define LNV_EVENT_GPU_DEVICE_RESTORED 0x701u
/* LNV_EVENT_USER and above: application-defined (LnvUserEventData) */
#define LNV_EVENT_USER 0x8000u

/* Key modifiers (bit mask) */
typedef uint32_t LnvKeyMods;
#define LNV_MOD_SHIFT 0x01u
#define LNV_MOD_CTRL 0x02u
#define LNV_MOD_ALT 0x04u
#define LNV_MOD_SUPER 0x08u   /* Windows / Command key */
#define LNV_MOD_CAPS 0x10u
#define LNV_MOD_NUM 0x20u

/*
 * Key codes. Character keys are their (lowercase) Unicode code point as laid out by the current
 * keyboard layout; other keys are 0x40000000 | scancode. Scancodes are USB HID keyboard usages
 * (physical key position, layout-independent). The scheme matches USB HID and SDL.
 */
typedef uint32_t LnvKey;
#define LNV_KEY_UNKNOWN 0u
#define LNV_KEY_RETURN 0x0Du
#define LNV_KEY_ESCAPE 0x1Bu
#define LNV_KEY_BACKSPACE 0x08u
#define LNV_KEY_TAB 0x09u
#define LNV_KEY_SPACE 0x20u
#define LNV_KEY_DELETE 0x7Fu
#define LNV_KEY_SCANCODE_MASK 0x40000000u
#define LNV_KEY_FROM_SCANCODE(sc) ((LnvKey)(sc) | LNV_KEY_SCANCODE_MASK)
#define LNV_SCANCODE_A 4u
#define LNV_SCANCODE_Z 29u
#define LNV_SCANCODE_RETURN 40u
#define LNV_SCANCODE_ESCAPE 41u
#define LNV_SCANCODE_BACKSPACE 42u
#define LNV_SCANCODE_TAB 43u
#define LNV_SCANCODE_SPACE 44u
#define LNV_SCANCODE_F1 58u
#define LNV_SCANCODE_F2 59u
#define LNV_SCANCODE_F3 60u
#define LNV_SCANCODE_F4 61u
#define LNV_SCANCODE_F5 62u
#define LNV_SCANCODE_F6 63u
#define LNV_SCANCODE_F7 64u
#define LNV_SCANCODE_F8 65u
#define LNV_SCANCODE_F9 66u
#define LNV_SCANCODE_F10 67u
#define LNV_SCANCODE_F11 68u
#define LNV_SCANCODE_F12 69u
#define LNV_SCANCODE_INSERT 73u
#define LNV_SCANCODE_HOME 74u
#define LNV_SCANCODE_PAGEUP 75u
#define LNV_SCANCODE_DELETE 76u
#define LNV_SCANCODE_END 77u
#define LNV_SCANCODE_PAGEDOWN 78u
#define LNV_SCANCODE_RIGHT 79u
#define LNV_SCANCODE_LEFT 80u
#define LNV_SCANCODE_DOWN 81u
#define LNV_SCANCODE_UP 82u
#define LNV_SCANCODE_LCTRL 224u
#define LNV_SCANCODE_LSHIFT 225u
#define LNV_SCANCODE_LALT 226u
#define LNV_SCANCODE_LSUPER 227u
#define LNV_SCANCODE_RCTRL 228u
#define LNV_SCANCODE_RSHIFT 229u
#define LNV_SCANCODE_RALT 230u
#define LNV_SCANCODE_RSUPER 231u
#define LNV_KEY_F1 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1)
#define LNV_KEY_F2 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F2)
#define LNV_KEY_F3 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F3)
#define LNV_KEY_F4 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F4)
#define LNV_KEY_F5 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F5)
#define LNV_KEY_F6 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F6)
#define LNV_KEY_F7 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F7)
#define LNV_KEY_F8 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F8)
#define LNV_KEY_F9 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F9)
#define LNV_KEY_F10 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F10)
#define LNV_KEY_F11 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F11)
#define LNV_KEY_F12 LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F12)
#define LNV_KEY_INSERT LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_INSERT)
#define LNV_KEY_HOME LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_HOME)
#define LNV_KEY_PAGEUP LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_PAGEUP)
#define LNV_KEY_END LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_END)
#define LNV_KEY_PAGEDOWN LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_PAGEDOWN)
#define LNV_KEY_RIGHT LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RIGHT)
#define LNV_KEY_LEFT LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LEFT)
#define LNV_KEY_DOWN LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_DOWN)
#define LNV_KEY_UP LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_UP)

typedef struct LnvKeyEventData {
    LnvKey key;
    uint32_t scancode;
    LnvKeyMods mods;
    bool repeat;                  /* auto-repeat of a held key */
} LnvKeyEventData;

typedef struct LnvTextEventData {
    const char *text;             /* UTF-8, NUL-terminated; see the lifetime note above */
} LnvTextEventData;

typedef struct LnvTextEditingEventData {
    const char *text;             /* the composition string (UTF-8) */
    int32_t cursor;               /* byte offset of the caret in `text`; -1 = unknown */
    int32_t selection_length;     /* bytes selected after the caret; 0 = none */
} LnvTextEditingEventData;

/**
 * Platform -> UI mirror edit payload (LNV_EVENT_TEXT_REPLACE, RFC-0025 §2.2 / §5.2).
 * All offsets are UTF-8 byte offsets in the active mirror.
 * @stability experimental
 */
typedef struct LnvTextReplaceEventData {
    const char *text;             /* replacement UTF-8, NUL-terminated; valid until next poll/wait */
    uint64_t    revision;         /* echoes LnvTextInputConfig::revision this edit is based on */
    uint32_t    replace_start;    /* mirror UTF-8 byte start [replace_start, replace_end) */
    uint32_t    replace_end;      /* mirror UTF-8 byte end */
    uint32_t    selection_start;  /* new selection start in post-edit mirror (UTF-8 bytes) */
    uint32_t    selection_end;    /* new selection end in post-edit mirror (UTF-8 bytes) */
    int32_t     composing_start;  /* new composition start in post-edit mirror (-1 = none) */
    int32_t     composing_end;    /* new composition end in post-edit mirror (-1 = none) */
} LnvTextReplaceEventData; /* 40 B, align 8 */

/* Soft-keyboard configuration & nearby-cursor text mirror (RFC-0025 §5.1, shared by UI & Platform). */
#define LNV_TEXT_INPUT_MAX_MIRROR_BYTES 4096u

/** Soft-keyboard input kind hint (RFC-0025 §5.1). @stability experimental */
typedef uint32_t LnvTextInputKind;
#define LNV_TEXT_INPUT_DEFAULT   0u
#define LNV_TEXT_INPUT_EMAIL     1u
#define LNV_TEXT_INPUT_URL       2u
#define LNV_TEXT_INPUT_NUMBER    3u /* integer keypad */
#define LNV_TEXT_INPUT_DECIMAL   4u /* signed decimal keypad (SpinBox) */
#define LNV_TEXT_INPUT_PASSWORD  5u /* disables suggestions/autocorrect; placeholder-only mirror */
#define LNV_TEXT_INPUT_SEARCH    6u
#define LNV_TEXT_INPUT_MULTILINE 7u /* TextArea: enter inserts newline */

/** Soft-keyboard IME action button hint (RFC-0025 §5.1). @stability experimental */
typedef uint32_t LnvTextInputAction;
#define LNV_TEXT_ACTION_DEFAULT 0u
#define LNV_TEXT_ACTION_DONE    1u
#define LNV_TEXT_ACTION_NEXT    2u
#define LNV_TEXT_ACTION_SEARCH  3u
#define LNV_TEXT_ACTION_SEND    4u
#define LNV_TEXT_ACTION_GO      5u

/** Soft-keyboard activation config & nearby-cursor UTF-8 mirror (RFC-0025 §5.1). @stability experimental */
typedef struct LnvTextInputConfig {
    uint32_t           size;               /* = sizeof(LnvTextInputConfig) */
    bool               enabled;
    bool               autocorrect;
    uint8_t            _pad[2];
    LnvTextInputKind   kind;
    LnvTextInputAction action;
    LnvRect            caret_dip;          /* active caret/selection anchor in window DIP */
    const char        *mirror_utf8;        /* NULL when disabled or empty; <= 4096 bytes */
    uint32_t           mirror_len;         /* byte length of mirror_utf8 */
    uint32_t           mirror_origin_byte; /* UTF-8 byte offset of mirror_utf8[0] in full doc */
    uint32_t           selection_start;    /* UTF-8 byte offset in mirror_utf8 */
    uint32_t           selection_end;      /* UTF-8 byte offset in mirror_utf8 (>= selection_start) */
    int32_t            composing_start;    /* UTF-8 byte offset in mirror_utf8 (-1 = none) */
    int32_t            composing_end;      /* UTF-8 byte offset in mirror_utf8 (-1 = none) */
    uint64_t           revision;           /* monotonic per-session revision */
} LnvTextInputConfig;

/** Return default-initialized LnvTextInputConfig. @stability experimental */
LNV_INLINE LnvTextInputConfig lnv_text_input_config_default(void)
{
    LnvTextInputConfig c;
    c.size = (uint32_t)sizeof(LnvTextInputConfig);
    c.enabled = false;
    c.autocorrect = true;
    c._pad[0] = 0u;
    c._pad[1] = 0u;
    c.kind = LNV_TEXT_INPUT_DEFAULT;
    c.action = LNV_TEXT_ACTION_DEFAULT;
    c.caret_dip = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    c.mirror_utf8 = NULL;
    c.mirror_len = 0u;
    c.mirror_origin_byte = 0u;
    c.selection_start = 0u;
    c.selection_end = 0u;
    c.composing_start = -1;
    c.composing_end = -1;
    c.revision = 0ull;
    return c;
}

typedef uint32_t LnvPointerType;
#define LNV_POINTER_MOUSE 0u
#define LNV_POINTER_TOUCH 1u
#define LNV_POINTER_PEN 2u

typedef uint32_t LnvPointerButton;
#define LNV_BUTTON_NONE 0u
#define LNV_BUTTON_LEFT 1u
#define LNV_BUTTON_MIDDLE 2u
#define LNV_BUTTON_RIGHT 3u
#define LNV_BUTTON_X1 4u
#define LNV_BUTTON_X2 5u
#define LNV_BUTTON_MASK(b) (1u << ((b) - 1u))

typedef uint32_t LnvWheelFlags;
#define LNV_WHEEL_PRECISE 0x1u    /* a touchpad, or a wheel without notches: follow it directly, do not animate */

typedef struct LnvPointerEventData {
    LnvPointerType pointer_type;
    LnvWheelFlags wheel_flags;    /* WHEEL */
    uint64_t pointer_id;          /* touch finger / pen id; 0 for the mouse */
    float x, y;                   /* position in the window, DIP */
    LnvPointerButton button;      /* DOWN/UP: the button that changed */
    uint32_t buttons;             /* buttons held after the event (LNV_BUTTON_MASK bits) */
    uint32_t clicks;              /* DOWN/UP: 1 single, 2 double, ... */
    float wheel_x, wheel_y;       /* WHEEL: in notches, positive = right / away from the user; as the system sends
                                   * it, so "natural scrolling" is in it already */
    float pressure;               /* 0..1; 1 for buttons without pressure */
    LnvKeyMods mods;
    float wheel_unit_dip;         /* WHEEL: what 1.0 of wheel_x or wheel_y is in DIP, at the speed the user has set in
                                   * the system; 0 = unknown, count 48 */
} LnvPointerEventData;

/** Where a gesture is that takes some time (RFC-0025 §8.3). @stability experimental */
typedef uint32_t LnvGesturePhase;
#define LNV_GESTURE_BEGIN 0u
#define LNV_GESTURE_UPDATE 1u
#define LNV_GESTURE_END 2u
#define LNV_GESTURE_CANCEL 3u     /* taken back: by the system, or because the window has lost the focus */

/** Where the fingers went, on the screen; writing from right to left changes nothing (RFC-0025 §8.3). @stability experimental */
typedef uint32_t LnvSwipeDirection;
#define LNV_SWIPE_NONE 0u
#define LNV_SWIPE_LEFT 1u
#define LNV_SWIPE_RIGHT 2u
#define LNV_SWIPE_UP 3u
#define LNV_SWIPE_DOWN 4u

/** A gesture on a touchpad (RFC-0025 §2.2). @stability experimental */
typedef struct LnvGestureEventData {
    LnvGesturePhase phase;        /* PINCH and ROTATE */
    uint32_t finger_count;
    float center_x, center_y;     /* in the window, DIP: where the pointer is */
    float scale;                  /* PINCH: since the last event of the gesture; larger than 1 = the fingers move apart */
    float rotation_rad;           /* ROTATE: since the last event of the gesture; positive = counter-clockwise */
    float velocity_x, velocity_y; /* SWIPE: DIP per second */
    LnvSwipeDirection direction;  /* SWIPE */
} LnvGestureEventData; /* 36 B, align 4 */

typedef struct LnvWindowEventData {
    int32_t x, y;                 /* MOVED */
    int32_t width, height;        /* RESIZED: DIP */
    int32_t pixel_width, pixel_height;   /* RESIZED: pixels */
    float scale;                  /* SCALE_CHANGED (and RESIZED): pixels per DIP */
} LnvWindowEventData;

typedef struct LnvDropEventData {
    const char *text;             /* DROP_FILE: path; DROP_TEXT: text; else NULL */
    float x, y;                   /* position in the window, DIP */
} LnvDropEventData;

/** Outgoing OS drag-and-drop action mask (RFC-0026 §4.3). @stability experimental */
typedef uint32_t LnvDragAction;
#define LNV_DRAG_ACTION_NONE 0u
#define LNV_DRAG_ACTION_COPY 0x1u
#define LNV_DRAG_ACTION_MOVE 0x2u
#define LNV_DRAG_ACTION_LINK 0x4u

/** Outgoing OS drag-and-drop completion payload (RFC-0026 §4.3). @stability experimental */
typedef struct LnvDragOutEventData {
    uint64_t drag_id;
    LnvDragAction action;         /* accepted action, or LNV_DRAG_ACTION_NONE */
    LnvResult result;             /* LNV_OK (incl. cancel) or platform error */
    bool accepted;
    bool remove_source;           /* the content was moved, and the source has to delete the original (RFC-0040 §3.3) */
    /* Only where the system tells, so far on Windows, and on macOS for a drag with LnvDragDesc.offer or .session: */
    bool dropped;                 /* the button was released; nobody wanted it if `accepted` is false. False: the drag was
                                   * cancelled, or the system does not tell */
    bool outside;                 /* dropped, and not over a window of this platform */
    float x, y;                   /* dropped: where, in the source window, DIP; NAN: unknown */
} LnvDragOutEventData;

/* `paths` are no paths but names that only lnv_platform_file_open_uri and its like can use (iOS, RFC-0025 §7). */
#define LNV_FILE_DIALOG_FLAG_OPAQUE_URI 0x1u

typedef struct LnvFileDialogEventData {
    uint64_t request_id;          /* the id given to lnv_platform_show_file_dialog */
    const char *const *paths;     /* chosen paths (UTF-8); NULL when cancelled */
    uint32_t path_count;
    int32_t filter;               /* index of the filter the user picked; -1 = none/unknown */
    LnvResult result;             /* LNV_OK (also when cancelled), or why the dialog failed */
    uint32_t flags;               /* LNV_FILE_DIALOG_FLAG_* */
} LnvFileDialogEventData;

typedef uint32_t LnvMemoryPressureLevel;
#define LNV_MEM_PRESSURE_MODERATE 0u
#define LNV_MEM_PRESSURE_HIGH     1u
#define LNV_MEM_PRESSURE_CRITICAL 2u

typedef struct LnvLowMemoryEventData {
    LnvMemoryPressureLevel level;
} LnvLowMemoryEventData; /* 4 B, align 4 */

/** Back navigation phase for LNV_EVENT_BACK_REQUESTED (RFC-0025 §2.2). @stability experimental */
typedef uint32_t LnvBackPhase;
#define LNV_BACK_COMMIT 0u              /* final back action */
#define LNV_BACK_PREDICTIVE_START 1u    /* Android 14+ predictive gesture began */
#define LNV_BACK_PREDICTIVE_PROGRESS 2u /* progress in [0, 1] */
#define LNV_BACK_PREDICTIVE_CANCEL 3u   /* user aborted back gesture */

/** Screen edge origin for predictive back gestures (RFC-0025 §2.2). @stability experimental */
typedef uint32_t LnvBackEdge;
#define LNV_BACK_EDGE_NONE 0u
#define LNV_BACK_EDGE_LEFT 1u
#define LNV_BACK_EDGE_RIGHT 2u

typedef struct LnvBackEventData {
    LnvBackPhase phase; /* @stability experimental */
    LnvBackEdge edge;   /* @stability experimental */
    float progress;  /* [0.0, 1.0] for PREDICTIVE_PROGRESS, else 0.0 */
    float touch_x;   /* DIP in window coords, or 0 if hardware key */
    float touch_y;   /* DIP in window coords, or 0 if hardware key */
} LnvBackEventData; /* 20 B, align 4 */

typedef struct LnvTrayEventData {
    uint32_t tray_id;
    uint32_t item_id;
    bool checked;                 /* CHECKBOX state after toggle */
} LnvTrayEventData;

/** Semantic role for native global application menu items (RFC-0026 §7.3). @stability experimental */
typedef uint32_t LnvAppMenuRole;
#define LNV_APP_MENU_ROLE_NONE              0u
#define LNV_APP_MENU_ROLE_ABOUT             1u
#define LNV_APP_MENU_ROLE_SETTINGS          2u  /* macOS Cmd+, */
#define LNV_APP_MENU_ROLE_HIDE              3u  /* macOS Cmd+H (OS handled) */
#define LNV_APP_MENU_ROLE_HIDE_OTHERS       4u  /* macOS Opt+Cmd+H (OS handled) */
#define LNV_APP_MENU_ROLE_SHOW_ALL          5u  /* macOS Show All (OS handled) */
#define LNV_APP_MENU_ROLE_QUIT              6u  /* macOS Cmd+Q (single-dispatch rule §7.1) */
#define LNV_APP_MENU_ROLE_UNDO              7u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_REDO              8u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_CUT               9u  /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_COPY              10u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_PASTE             11u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_SELECT_ALL        12u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_MINIMIZE          13u /* OS handled on macOS: performMiniaturize: */
#define LNV_APP_MENU_ROLE_ZOOM              14u /* OS handled on macOS: performZoom: */
#define LNV_APP_MENU_ROLE_CLOSE_WINDOW      15u /* focus-scoped: bound to target_window_id at trigger time */
#define LNV_APP_MENU_ROLE_SERVICES          16u /* SUBMENU only (<=1): NSApp.servicesMenu */
#define LNV_APP_MENU_ROLE_WINDOW_MENU       17u /* SUBMENU only (<=1): NSApp.windowsMenu */
#define LNV_APP_MENU_ROLE_HELP_MENU         18u /* SUBMENU only (<=1): NSApp.helpMenu */
#define LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN 19u /* ACTION only, OS handled on macOS: toggleFullScreen: */

/** Native global application menu activation payload (RFC-0026 §7.3). @stability experimental */
typedef struct LnvAppMenuEventData {
    uint64_t menu_epoch;          /* epoch bound when the menu item was created */
    uint32_t item_id;             /* unique menu item ID */
    LnvAppMenuRole role;          /* semantic role */
    uint32_t target_window_id;    /* focused window ID at trigger time (0 if none) */
    bool checked;                 /* CHECKBOX state after toggle */
} LnvAppMenuEventData;

typedef struct LnvMediaControls LnvMediaControls;

/** System media playback state (RFC-0031 §2.1). @stability experimental */
typedef uint32_t LnvMediaPlaybackState;
#define LNV_MEDIA_PLAYBACK_STOPPED 0u
#define LNV_MEDIA_PLAYBACK_PAUSED  1u
#define LNV_MEDIA_PLAYBACK_PLAYING 2u

/** System media repeat mode (RFC-0031 §2.1). @stability experimental */
typedef uint32_t LnvMediaRepeatMode;
#define LNV_MEDIA_REPEAT_OFF   0u
#define LNV_MEDIA_REPEAT_TRACK 1u
#define LNV_MEDIA_REPEAT_ALL   2u

/** System media control command kind (RFC-0031 §2.1). @stability experimental */
typedef uint32_t LnvMediaControlCmd;
#define LNV_MEDIA_CMD_PLAY        1u
#define LNV_MEDIA_CMD_PAUSE       2u
#define LNV_MEDIA_CMD_TOGGLE      3u
#define LNV_MEDIA_CMD_STOP        4u
#define LNV_MEDIA_CMD_NEXT        5u
#define LNV_MEDIA_CMD_PREVIOUS    6u
#define LNV_MEDIA_CMD_SEEK_TO     7u  /* position_ns is absolute target */
#define LNV_MEDIA_CMD_SEEK_REL    8u  /* delta_ns is signed offset */
#define LNV_MEDIA_CMD_SET_RATE    9u  /* playback_rate > 0 */
#define LNV_MEDIA_CMD_SET_SHUFFLE 10u /* shuffle boolean */
#define LNV_MEDIA_CMD_SET_REPEAT  11u /* repeat mode (OFF / TRACK / ALL) */

/** Reason for an inbound system media control command (RFC-0031 §2.1). @stability experimental */
typedef uint32_t LnvMediaControlReason;
#define LNV_MEDIA_REASON_USER         0u /* media key, headset button, OS overlay */
#define LNV_MEDIA_REASON_INTERRUPTION 1u /* not used by any system: see LNV_EVENT_AUDIO_INTERRUPTION */
#define LNV_MEDIA_REASON_OUTPUT_LOST  2u /* not used by any system: see LNV_EVENT_AUDIO_ROUTE_CHANGED */

/**
 * Inbound system media control command payload (LNV_EVENT_MEDIA_CONTROL, RFC-0031 §2.1).
 * Fields are packed to 56 bytes (align 8) so sizeof(LnvEvent) remains 72 bytes.
 * @stability experimental
 */
typedef struct LnvMediaControlEventData {
    uint32_t size;                /* = sizeof(LnvMediaControlEventData) */
    LnvMediaControlCmd cmd;
    LnvMediaControls *controls;   /* handle that emitted this event (never dereference if destroyed) */
    LnvMediaControlReason reason;
    bool can_resume;              /* valid when reason == INTERRUPTION */
    bool shuffle;                 /* for SET_SHUFFLE */
    uint8_t _pad[2];
    LnvMediaRepeatMode repeat;    /* for SET_REPEAT */
    uint32_t _pad2;
    int64_t position_ns;          /* for SEEK_TO */
    int64_t delta_ns;             /* for SEEK_REL */
    double  playback_rate;        /* for SET_RATE */
} LnvMediaControlEventData;

/** Return default-initialized LnvMediaControlEventData. @stability experimental */
LNV_INLINE LnvMediaControlEventData lnv_media_control_event_data_default(void)
{
    LnvMediaControlEventData e;
    e.size = (uint32_t)sizeof(e);
    e.cmd = 0u;
    e.controls = NULL;
    e.reason = LNV_MEDIA_REASON_USER;
    e.can_resume = false;
    e.shuffle = false;
    e._pad[0] = 0u;
    e._pad[1] = 0u;
    e.repeat = LNV_MEDIA_REPEAT_OFF;
    e._pad2 = 0u;
    e.position_ns = 0;
    e.delta_ns = 0;
    e.playback_rate = 0.0;
    return e;
}

/**
 * Incoming open-files / URI event (LNV_EVENT_OPEN_FILES, RFC-0032 §2.1).
 * Strings are deep-copied into LnvEvent producer storage and stay valid until the next
 * lnv_platform_poll_event / lnv_platform_wait_event call on the same platform.
 * Entries forwarded from a second instance (`from_second_instance == true`) are raw
 * command-line arguments after `argv[0]` (may include flags/options; the app parses them).
 * Entries from OS open-file events (Finder, Android Intent, iOS URL contexts) contain only
 * file paths or URIs.
 * @stability experimental
 */
typedef struct LnvOpenFilesEventData {
    const char *const *paths;     /* UTF-8 file paths or URIs */
    uint32_t count;               /* number of entries in `paths` */
    bool from_second_instance;    /* true when forwarded by a second instance */
    const char *working_dir;      /* nullable UTF-8 cwd for resolving relative paths */
    const char *activation_token; /* nullable Wayland XDG_ACTIVATION_TOKEN / X11 DESKTOP_STARTUP_ID */
} LnvOpenFilesEventData;

/** A global hotkey was pressed (RFC-0042 §5.2). @stability experimental */
typedef struct LnvHotkeyEventData {
    uint32_t id;                  /* LnvHotkey::id */
    const char *activation_token; /* nullable; for lnv_platform_window_raise. Valid until the next poll or wait */
} LnvHotkeyEventData;             /* 16 B, align 8 */

/** Where an interruption of the sound stands. @stability experimental */
typedef uint32_t LnvAudioInterruptionPhase;
#define LNV_AUDIO_INTERRUPTION_BEGAN 0u  /* a call, an alarm, another player: the sound is off already */
#define LNV_AUDIO_INTERRUPTION_ENDED 1u  /* does not come after every BEGAN: another player may keep the sound for good */

/** The system took the sound of the program, or gives it back: iOS (RFC-0025 §8.5.2). window_id is always 0. @stability experimental */
typedef struct LnvAudioInterruptionEventData {
    LnvAudioInterruptionPhase phase;
    uint32_t reason;              /* 0: not known; 1: for a while; 2: for good. iOS does not say */
    bool should_resume;           /* with ENDED: the system thinks that what was heard before should go on */
} LnvAudioInterruptionEventData;  /* 12 B, align 4 */

/** Why the sound comes out somewhere else. @stability experimental */
typedef uint32_t LnvAudioRouteChangeReason;
#define LNV_AUDIO_ROUTE_OTHER 0u
#define LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE 1u /* headphones unplugged, Bluetooth out of reach: what plays should pause */
#define LNV_AUDIO_ROUTE_NEW_DEVICE_AVAILABLE 2u

/** The sound comes out somewhere else: iOS (RFC-0025 §8.5.2). window_id is always 0. @stability experimental */
typedef struct LnvAudioRouteEventData {
    LnvAudioRouteChangeReason reason;
} LnvAudioRouteEventData;         /* 4 B, align 4 */

typedef struct LnvUserEventData {
    int32_t code;
    void *data1, *data2;
} LnvUserEventData;

typedef struct LnvEvent {
    LnvEventType type;
    uint32_t window_id;           /* 0 = not tied to a window */
    int64_t timestamp_ns;         /* lnv_time_now_ns clock; source declared by the platform backend */
    union {
        LnvKeyEventData key;
        LnvTextEventData text;
        LnvTextEditingEventData editing;
        LnvTextReplaceEventData text_replace; /* @stability experimental */
        LnvPointerEventData pointer;
        LnvGestureEventData gesture;          /* @stability experimental (RFC-0025 §2.2) */
        LnvWindowEventData window;
        LnvDropEventData drop;
        LnvDragOutEventData drag_out;         /* @stability experimental */
        LnvFileDialogEventData dialog;
        LnvLowMemoryEventData low_memory;
        LnvBackEventData back;
        LnvTrayEventData tray;
        LnvAppMenuEventData app_menu;         /* @stability experimental */
        LnvMediaControlEventData media_control; /* @stability experimental (RFC-0031 §2.1) */
        LnvOpenFilesEventData open_files;     /* @stability experimental (RFC-0032 §2.1) */
        LnvHotkeyEventData hotkey;            /* @stability experimental (RFC-0042 §5.2) */
        LnvAudioInterruptionEventData audio_interruption; /* @stability experimental (RFC-0025 §8.5.2) */
        LnvAudioRouteEventData audio_route;   /* @stability experimental (RFC-0025 §8.5.2) */
        LnvUserEventData user;
    } u;
} LnvEvent;

/** Name of an event type for logs ("KEY_DOWN", "USER", ...); "UNKNOWN" otherwise. @thread any-thread @ownership None. @return Static NUL-terminated string. */
LNV_API const char *lnv_event_type_name(LnvEventType type);

/*
 * System cursor shapes (moved from platform.h in RFC-0011, values unchanged; shared by UI and
 * Platform so UI does not depend on Platform).
 */
typedef uint32_t LnvSystemCursor;
#define LNV_CURSOR_DEFAULT 0u
#define LNV_CURSOR_TEXT 1u
#define LNV_CURSOR_WAIT 2u
#define LNV_CURSOR_CROSSHAIR 3u
#define LNV_CURSOR_PROGRESS 4u
#define LNV_CURSOR_RESIZE_NWSE 5u
#define LNV_CURSOR_RESIZE_NESW 6u
#define LNV_CURSOR_RESIZE_EW 7u
#define LNV_CURSOR_RESIZE_NS 8u
#define LNV_CURSOR_MOVE 9u
#define LNV_CURSOR_NOT_ALLOWED 10u
#define LNV_CURSOR_POINTER 11u   /* the hand over links */
#define LNV_CURSOR_HIDDEN 12u
/* The system's own on macOS. Windows has none, and SDL does not have those of Linux: there it is the hand over links, and the
 * arrows of LNV_CURSOR_MOVE. */
#define LNV_CURSOR_GRAB 13u      /* an open hand: this can be moved around */
#define LNV_CURSOR_GRABBING 14u  /* a closed one: it is being moved */
#define LNV_CURSOR_COUNT 15u     /* a host treats what it does not know as LNV_CURSOR_DEFAULT: there may be more one day */

/**
 * Custom title-bar hit-test region (RFC-0011 §15.2, shared by UI and Platform; resize borders are
 * handled by Platform without calling the hit-test callback).
 * @stability stable
 */
typedef uint32_t LnvWindowHit;
#define LNV_WINDOW_HIT_CLIENT 0u
#define LNV_WINDOW_HIT_CAPTION 1u
#define LNV_WINDOW_HIT_MINIMIZE 2u
#define LNV_WINDOW_HIT_MAXIMIZE 3u
#define LNV_WINDOW_HIT_CLOSE 4u

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_EVENT_H */
