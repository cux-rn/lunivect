# Module `platform`

Generated from the headers below; do not edit.

## `lunivect/platform.h`

Lunivect Platform - windows, events, input methods, clipboard, file dialogs, displays (RFC-0002).
SPDX-License-Identifier: MIT

Backends: SDL3 (Windows, macOS, Linux X11/Wayland) and `host` (Embedded mode: the host pushes
events and owns the windows; no operating-system calls). A missing capability returns
LNV_ERR_UNSUPPORTED and is reported by lnv_platform_caps. Sizes and positions are in
device-independent pixels (DIP); content scale = pixels per DIP.

Threading: every function must be called on the thread that created the platform (SDL requires
the main thread for video), except lnv_platform_wake.
Ownership: the caller owns the platform and its windows; destroy windows before the platform,
the platform before its context.

#### `LnvPlatform`

```c
typedef struct LnvPlatform LnvPlatform;
```

#### `LnvPlatformWindow`

```c
typedef struct LnvPlatformWindow LnvPlatformWindow;
```

#### `LnvPlatformBackend`

```c
typedef uint32_t LnvPlatformBackend;
```

```c
#define LNV_PLATFORM_BACKEND_AUTO 0u   /* SDL3 where it is built, otherwise host */
#define LNV_PLATFORM_BACKEND_SDL3 1u
#define LNV_PLATFORM_BACKEND_HOST 2u
```

#### `LnvPlatformHostServices`

```c
typedef struct LnvPlatformHostServices {
    void *user;
    LnvResult (*set_clipboard_text)(void *user, const char *utf8);
    /* Append the clipboard text (UTF-8) to `out`. */
    LnvResult (*get_clipboard_text)(void *user, LnvStrBuf *out);
    LnvResult (*set_cursor)(void *user, uint32_t window_id, LnvSystemCursor cursor);
    /*
     * Text input on/off and caret rectangle (DIP, window coordinates) for the IME candidate window.
     * While enabled, the application draws composition text from LNV_EVENT_TEXT_EDITING and the
     * system does not show a floating composition box; `caret` is at the composition caret with
     * full line height, and is updated by calling this again as the caret moves during composition.
     */
    LnvResult (*set_text_input)(void *user, uint32_t window_id, bool enabled, LnvRect caret);
} LnvPlatformHostServices;
```

Embedded mode: what the host does for Lunivect (host backend). Each callback is optional; a
missing one makes the matching function return LNV_ERR_UNSUPPORTED. Called on the platform's thread.

#### `LnvPlatformDesc`

```c
typedef struct LnvPlatformDesc {
    uint32_t size;                    /* = sizeof(LnvPlatformDesc) */
    LnvPlatformBackend backend;
    const LnvPlatformHostServices *host;   /* host backend: optional, copied */
    const char *app_name;             /* optional: shown by some desktops; copied */
} LnvPlatformDesc;
```

#### `lnv_platform_desc_default`

```c
LNV_INLINE LnvPlatformDesc lnv_platform_desc_default(void)
;
```

#### `LnvEventTimeSource`

```c
typedef uint32_t LnvEventTimeSource;
```

Where event timestamps come from (LnvPlatformCaps::event_time).

```c
#define LNV_EVENT_TIME_RECEIVED 0u    /* when the backend received the event */
#define LNV_EVENT_TIME_OS 1u          /* the operating system's input time */
#define LNV_EVENT_TIME_HOST 2u        /* whatever the host put in timestamp_ns */
```

#### `LnvPlatformCaps`

```c
typedef struct LnvPlatformCaps {
    LnvPlatformBackend backend;
    char backend_name[32];            /* "sdl3", "host" */
    char video_driver[32];            /* SDL3: "windows", "x11", "wayland", "cocoa"; host: "" */
    LnvEventTimeSource event_time;
    bool windows;                     /* lnv_platform_window_create works */
    bool clipboard;
    bool file_dialogs;
    bool cursors;
    bool text_input;
    bool fullscreen;
} LnvPlatformCaps;
```

#### `lnv_platform_create`

```c
LNV_API LnvResult lnv_platform_create(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out_platform);
```

Create the platform layer. One SDL3 platform per process at a time (SDL keeps process state).
@param desc NULL = defaults (AUTO).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD,
        LNV_ERR_UNSUPPORTED (the backend is not built here, or the system has no usable display:
        the message says why), LNV_ERR_BUSY (another SDL3 platform exists).
@ownership Caller owns the platform; destroy it with lnv_platform_destroy.
@thread owner thread of `ctx`; becomes the platform's thread

#### `lnv_platform_destroy`

```c
LNV_API void lnv_platform_destroy(LnvPlatform *platform);
```

Destroys remaining windows (reported as leaks). Accepts NULL. @thread platform thread

#### `lnv_platform_caps`

```c
LNV_API void lnv_platform_caps(const LnvPlatform *platform, LnvPlatformCaps *out_caps);
```

### Events

#### `lnv_platform_poll_event`

```c
LNV_API bool lnv_platform_poll_event(LnvPlatform *platform, LnvEvent *out);
```

Take the next event without blocking.
@return true and fills `out`, or false when there is none. Strings in the previous event
        become invalid. @thread platform thread

#### `lnv_platform_wait_event`

```c
LNV_API bool lnv_platform_wait_event(LnvPlatform *platform, int64_t timeout_ns, LnvEvent *out);
```

Wait up to `timeout_ns` (< 0 = forever, 0 = do not wait) for an event.
@return true with an event; false on timeout or after lnv_platform_wake.
@thread platform thread

#### `lnv_platform_wake`

```c
LNV_API void lnv_platform_wake(LnvPlatform *platform);
```

Make a waiting lnv_platform_wait_event return (or the next one return at once). @thread any-thread

#### `lnv_platform_push_event`

```c
LNV_API LnvResult lnv_platform_push_event(LnvPlatform *platform, const LnvEvent *event);
```

Queue an event, delivered in order after those already queued. The host backend's input path;
also lets applications post LNV_EVENT_USER events. Strings are copied. A WINDOW_RESIZED or
WINDOW_SCALE_CHANGED event for a host window updates that window's size and scale when it is
delivered. A zero timestamp is replaced by the current time.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (type NONE, unknown window), LNV_ERR_OUT_OF_MEMORY.
@thread platform thread

#### `LnvPlatformLiveResizeFn`

```c
typedef void (*LnvPlatformLiveResizeFn)(void *user, LnvPlatform *platform, uint32_t window_id);
```

Live resize (RFC-0003, 09-frame-scheduling §8). While the operating system runs a modal loop for
a window (Windows: the user drags its border or title bar; macOS: live resize),
lnv_platform_poll_event and lnv_platform_wait_event do not return until the user lets go. The
platform then calls `fn` on the platform thread, about every 10 ms, so the window can be redrawn
at its new size. Inside `fn`, lnv_platform_poll_event returns the events received so far (the
new size among them) without asking the system for more, and lnv_platform_wait_event does not
wait. While a callback is set, the expose events of the modal loop are not queued. Backends
without modal loops (X11, Wayland, host) never call it.
@param fn NULL turns it off.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
@thread platform thread

#### `lnv_platform_set_live_resize_callback`

```c
LNV_API LnvResult lnv_platform_set_live_resize_callback(LnvPlatform *platform, LnvPlatformLiveResizeFn fn, void *user);
```

### Windows

#### `LnvPlatformWindowFlags`

```c
typedef uint32_t LnvPlatformWindowFlags;
```

```c
#define LNV_PLATFORM_WINDOW_RESIZABLE 0x1u
#define LNV_PLATFORM_WINDOW_HIDDEN 0x2u       /* create hidden; show with lnv_platform_window_show */
#define LNV_PLATFORM_WINDOW_BORDERLESS 0x4u
#define LNV_PLATFORM_WINDOW_FULLSCREEN 0x8u     /* borderless fullscreen on its display */
```

```c
#define LNV_PLATFORM_WINDOW_CUSTOM_CHROME 0x10u
```

No system title bar; hit test decides caption and buttons (RFC-0011 §15.2). @stability experimental

```c
#define LNV_PLATFORM_WINDOW_NO_A11Y 0x20u
```

Disable automatic OS accessibility bridge attachment for this window (RFC-0017 §4.1). @stability experimental

#### `LnvPlatformWindowDesc`

```c
typedef struct LnvPlatformWindowDesc {
    uint32_t size;                    /* = sizeof(LnvPlatformWindowDesc) */
    const char *title;                /* UTF-8, copied */
    int32_t width, height;            /* DIP, > 0 */
    LnvPlatformWindowFlags flags;
    /* Host backend: the host's window. Required there, ignored by SDL3. */
    LnvNativeSurface host_surface;
    float host_scale;                 /* host backend: pixels per DIP; 0 = 1 */
} LnvPlatformWindowDesc;
```

#### `lnv_platform_window_create`

```c
LNV_API LnvResult lnv_platform_window_create(LnvPlatform *platform, const LnvPlatformWindowDesc *desc,
                                             LnvPlatformWindow **out_window);
```

@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD.
@ownership Destroy with lnv_platform_window_destroy before the platform.

#### `lnv_platform_window_destroy`

```c
LNV_API void lnv_platform_window_destroy(LnvPlatformWindow *window);
```

Accepts NULL. Events already queued for it are dropped.

#### `lnv_platform_window_id`

```c
LNV_API uint32_t lnv_platform_window_id(const LnvPlatformWindow *window);
```

Non-zero, unique among this platform's live windows; LnvEvent::window_id.

#### `lnv_platform_window_from_id`

```c
LNV_API LnvPlatformWindow *lnv_platform_window_from_id(LnvPlatform *platform, uint32_t id);
```

The live window with this id, or NULL.

#### `lnv_platform_window_size`

```c
LNV_API void lnv_platform_window_size(const LnvPlatformWindow *window, int32_t *out_width, int32_t *out_height);
```

Client-area size in DIP.

#### `lnv_platform_window_pixel_size`

```c
LNV_API void lnv_platform_window_pixel_size(const LnvPlatformWindow *window, int32_t *out_width, int32_t *out_height);
```

Client-area size in pixels (what a swapchain needs).

#### `lnv_platform_window_content_scale`

```c
LNV_API float lnv_platform_window_content_scale(const LnvPlatformWindow *window);
```

Pixels per DIP (1.0 at 100 %, 1.5 at 150 %, 2.0 on Retina).

#### `lnv_platform_window_native_surface`

```c
LNV_API LnvResult lnv_platform_window_native_surface(const LnvPlatformWindow *window, LnvNativeSurface *out_surface);
```

For GPU swapchains (lnv_gpu_swapchain_create). @return LNV_OK, LNV_ERR_UNSUPPORTED.

#### `lnv_platform_window_set_title`

```c
LNV_API LnvResult lnv_platform_window_set_title(LnvPlatformWindow *window, const char *title);
```

#### `lnv_platform_window_set_size`

```c
LNV_API LnvResult lnv_platform_window_set_size(LnvPlatformWindow *window, int32_t width, int32_t height);
```

Resize the client area (DIP); the RESIZED event follows.

#### `lnv_platform_window_show`

```c
LNV_API LnvResult lnv_platform_window_show(LnvPlatformWindow *window);
```

#### `lnv_platform_window_hide`

```c
LNV_API LnvResult lnv_platform_window_hide(LnvPlatformWindow *window);
```

#### `lnv_platform_window_minimize`

```c
LNV_API LnvResult lnv_platform_window_minimize(LnvPlatformWindow *window);
```

Minimize `window` (state change arrives as LNV_EVENT_WINDOW_MINIMIZED; RFC-0011 §15.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `window`.
@thread platform thread
@stability experimental

#### `lnv_platform_window_maximize`

```c
LNV_API LnvResult lnv_platform_window_maximize(LnvPlatformWindow *window);
```

Maximize `window` (state change arrives as LNV_EVENT_WINDOW_MAXIMIZED; RFC-0011 §15.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `window`.
@thread platform thread
@stability experimental

#### `lnv_platform_window_restore`

```c
LNV_API LnvResult lnv_platform_window_restore(LnvPlatformWindow *window);
```

Restore `window` from minimized or maximized state (arrives as LNV_EVENT_WINDOW_RESTORED; RFC-0011 §15.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `window`.
@thread platform thread
@stability experimental

#### `lnv_platform_window_is_maximized`

```c
LNV_API bool lnv_platform_window_is_maximized(const LnvPlatformWindow *window);
```

Return whether `window` is currently maximized (false on NULL, wrong thread, or unsupported backends; RFC-0011 §15.2).
@return true if `window` is maximized, false otherwise.
@ownership Borrows `window`.
@thread platform thread
@stability experimental

#### `lnv_platform_window_set_fullscreen`

```c
LNV_API LnvResult lnv_platform_window_set_fullscreen(LnvPlatformWindow *window, bool fullscreen);
```

#### `lnv_platform_window_set_text_input`

```c
LNV_API LnvResult lnv_platform_window_set_text_input(LnvPlatformWindow *window, bool enabled, LnvRect caret);
```

Start or stop text input (LNV_EVENT_TEXT_INPUT / LNV_EVENT_TEXT_EDITING) and report the caret
rectangle (DIP, window coordinates) for positioning the IME candidate window.

While enabled, the application draws the composition string itself from LNV_EVENT_TEXT_EDITING
events and the system does not show a floating composition window. `caret` is the rectangle at
the composition caret with its height set to the full line height so the candidate window opens
below the line without covering the composition text. Call again whenever the caret moves inside
the composition string to update the candidate window position.

#### `lnv_platform_window_set_cursor`

```c
LNV_API LnvResult lnv_platform_window_set_cursor(LnvPlatformWindow *window, LnvSystemCursor cursor);
```

Cursor shown while the pointer is over this window.

#### `LnvPlatformHitTestFn`

```c
typedef LnvWindowHit (*LnvPlatformHitTestFn)(void *user, uint32_t window_id, float x_dip, float y_dip);
```

Custom title-bar hit-test callback for LNV_PLATFORM_WINDOW_CUSTOM_CHROME windows (RFC-0011 §15.2).
Called on the platform thread from inside the OS hit test: must be fast and must not pump events.
Resize borders are handled by Platform without invoking this callback.
@stability experimental

#### `lnv_platform_window_set_hit_test`

```c
LNV_API LnvResult lnv_platform_window_set_hit_test(LnvPlatformWindow *window, LnvPlatformHitTestFn fn, void *user);
```

Install or clear the custom title-bar hit-test callback for `window` (RFC-0011 §15.2).
`window` must have been created with LNV_PLATFORM_WINDOW_CUSTOM_CHROME; otherwise returns LNV_ERR_PRECONDITION.
@param fn NULL clears the callback (all non-border points report LNV_WINDOW_HIT_CLIENT).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED.
@ownership Borrows `window` and `user` until cleared or `window` is destroyed.
@thread platform thread
@stability experimental

#### `LnvPlatformA11yGetObjectFn`

```c
typedef intptr_t (*LnvPlatformA11yGetObjectFn)(void *user, uint32_t window_id,
                                             uintptr_t wparam, intptr_t lparam);
```

Platform-native accessibility object query callback (Windows: invoked on WM_GETOBJECT when
`(LONG)lparam == (LONG)UiaRootObjectId`). Must run fast on the platform thread.
Return the platform LRESULT (e.g. return value of UiaReturnRawElementProvider), or 0 to fall
through to the default window procedure (RFC-0017 §4.1).
@thread platform thread
@stability experimental

#### `lnv_platform_window_set_a11y_get_object`

```c
LNV_API LnvResult lnv_platform_window_set_a11y_get_object(LnvPlatformWindow *window,
                                                          LnvPlatformA11yGetObjectFn fn, void *user);
```

Install or clear the WM_GETOBJECT accessibility provider callback on `window` (RFC-0017 §4.1).
On Windows, installs/reuses the existing HWND subclass used for live-resize and custom chrome.
Returns LNV_ERR_UNSUPPORTED on non-Windows or host backends.
@param fn NULL clears the callback.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED.
@ownership Borrows `window` and `user` until cleared or `lnv_platform_window_destroy`.
@thread platform thread
@stability experimental

### Clipboard

#### `lnv_platform_clipboard_set_text`

```c
LNV_API LnvResult lnv_platform_clipboard_set_text(LnvPlatform *platform, const char *utf8);
```

#### `lnv_platform_clipboard_get_text`

```c
LNV_API LnvResult lnv_platform_clipboard_get_text(LnvPlatform *platform, LnvStrBuf *out);
```

Append the clipboard's text to `out` (empty clipboard: nothing appended, LNV_OK).

### File dialogs

#### `LnvFileDialogKind`

```c
typedef uint32_t LnvFileDialogKind;
```

```c
#define LNV_FILE_DIALOG_OPEN 0u
#define LNV_FILE_DIALOG_SAVE 1u
#define LNV_FILE_DIALOG_FOLDER 2u
```

#### `LnvFileDialogFilter`

```c
typedef struct LnvFileDialogFilter {
    const char *name;                 /* "Images" */
    const char *pattern;              /* "png;jpg" (extensions separated by ';'), or "*" */
} LnvFileDialogFilter;
```

#### `LnvFileDialogDesc`

```c
typedef struct LnvFileDialogDesc {
    uint32_t size;                    /* = sizeof(LnvFileDialogDesc) */
    LnvFileDialogKind kind;
    LnvPlatformWindow *parent;        /* optional */
    const LnvFileDialogFilter *filters;
    uint32_t filter_count;
    const char *default_location;     /* optional path */
    bool allow_many;                  /* OPEN and FOLDER */
    uint64_t request_id;              /* echoed in the LNV_EVENT_FILE_DIALOG event */
} LnvFileDialogDesc;
```

#### `lnv_platform_show_file_dialog`

```c
LNV_API LnvResult lnv_platform_show_file_dialog(LnvPlatform *platform, const LnvFileDialogDesc *desc);
```

Show a system file dialog without blocking. The result arrives as an LNV_EVENT_FILE_DIALOG
event with `request_id`. All strings are copied.
@return LNV_OK (the dialog was requested), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED.

### Displays and theme

#### `LnvDisplayInfo`

```c
typedef struct LnvDisplayInfo {
    uint32_t id;
    char name[64];
    LnvRect bounds;                   /* DIP, in the desktop coordinate space */
    LnvRect usable_bounds;            /* without task bars and docks */
    float content_scale;              /* pixels per DIP */
    float refresh_rate;               /* Hz; 0 = unknown */
} LnvDisplayInfo;
```

#### `lnv_platform_display_count`

```c
LNV_API uint32_t lnv_platform_display_count(LnvPlatform *platform);
```

#### `lnv_platform_display_info`

```c
LNV_API LnvResult lnv_platform_display_info(LnvPlatform *platform, uint32_t index, LnvDisplayInfo *out_info);
```

@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (index out of range), LNV_ERR_UNSUPPORTED.

#### `LnvSystemTheme`

```c
typedef uint32_t LnvSystemTheme;
```

```c
#define LNV_THEME_UNKNOWN 0u
#define LNV_THEME_LIGHT 1u
#define LNV_THEME_DARK 2u
```

#### `lnv_platform_system_theme`

```c
LNV_API LnvSystemTheme lnv_platform_system_theme(LnvPlatform *platform);
```

#### `lnv_platform_open_url`

```c
LNV_API LnvResult lnv_platform_open_url(LnvPlatform *platform, const char *url);
```

Open a URL (`http`, `https`, `mailto`) with the system's default handler (RFC-0011 §15.3).
Must be valid UTF-8, at most 8192 bytes, with no ASCII control characters; other schemes (including `file:`) are rejected.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `platform` and `url`.
@thread platform thread
@stability experimental

### High-Precision Raw Input Channel (T4-PLAT-04, RFC-0018)

#### `LnvRawInputDeviceMask`

```c
typedef uint32_t LnvRawInputDeviceMask;
```

```c
#define LNV_RAW_INPUT_KEYBOARD 0x1u /* Physical keyboard key make/break edges */
```

#### `LnvRawInputFlags`

```c
typedef uint32_t LnvRawInputFlags;
```

```c
#define LNV_RAW_INPUT_BACKGROUND 0x1u /* Opt-in: receive events while unfocused (Win32 RIDEV_INPUTSINK) */
```

#### `LnvRawInputTimestampSource`

```c
typedef uint32_t LnvRawInputTimestampSource;
```

```c
#define LNV_RAW_INPUT_TIME_NONE             0u /* Raw input channel unavailable */
#define LNV_RAW_INPUT_TIME_DEDICATED_THREAD 1u /* Independent high-priority OS input thread (Win32 Raw Input QPC) */
#define LNV_RAW_INPUT_TIME_PLATFORM_EVENT   2u /* Fallback: mirrored from platform backend key events */
#define LNV_RAW_INPUT_TIME_HOST_INJECTED    3u /* Host backend: caller-injected timestamps */
```

```c
#define LNV_RAW_INPUT_DEFAULT_CAPACITY 2048u
#define LNV_RAW_INPUT_MIN_CAPACITY     64u
#define LNV_RAW_INPUT_MAX_CAPACITY     16384u
```

```c
#define LNV_RAW_INPUT_EVENT_PRESSED    0x1u /* 1 = key down (make), 0 = key up (break) */
#define LNV_RAW_INPUT_EVENT_REPEAT     0x2u /* OS key auto-repeat while key already held */
#define LNV_RAW_INPUT_EVENT_BACKGROUND 0x4u /* Delivered while process was not foreground (RIDEV_INPUTSINK) */
```

#### `LnvPlatformRawInputCaps`

```c
typedef struct LnvPlatformRawInputCaps {
    uint32_t size;                           /* = sizeof(LnvPlatformRawInputCaps) */
    LnvRawInputDeviceMask supported_devices; /* Devices supported by this backend */
    LnvRawInputTimestampSource time_source;  /* Precision level when enabled */
    bool supports_background;                /* True if LNV_RAW_INPUT_BACKGROUND is supported */
    uint32_t max_capacity;                   /* Always <= LNV_RAW_INPUT_MAX_CAPACITY */
} LnvPlatformRawInputCaps;
```

#### `LnvRawInputDesc`

```c
typedef struct LnvRawInputDesc {
    uint32_t size;                           /* = sizeof(LnvRawInputDesc) */
    LnvRawInputDeviceMask devices;           /* Required non-zero bitmask (Phase 4: LNV_RAW_INPUT_KEYBOARD) */
    LnvRawInputFlags flags;                  /* 0 = foreground-only (default); or LNV_RAW_INPUT_BACKGROUND */
    uint32_t capacity;                       /* 0 -> LNV_RAW_INPUT_DEFAULT_CAPACITY (2048); rounded up to pow2 in [64, 16384] */
} LnvRawInputDesc;
```

#### `LnvRawInputEvent`

```c
typedef struct LnvRawInputEvent {
    int64_t timestamp_ns;                    /* Monotonic non-decreasing in lnv_time_now_ns() domain */
    uint64_t device_id;                      /* Opaque OS device identifier (Win32 HANDLE cast to u64; 0 if unknown) */
    uint32_t scancode;                       /* USB HID usage / LNV_SCANCODE_* matching LnvKeyEventData::scancode */
    LnvRawInputDeviceMask device_kind;       /* LNV_RAW_INPUT_KEYBOARD */
    uint32_t flags;                          /* LNV_RAW_INPUT_EVENT_* */
    uint32_t sequence;                       /* Monotonic per-channel sequence number (wraps at UINT32_MAX) */
} LnvRawInputEvent;
```

#### `LnvRawInputStats`

```c
typedef struct LnvRawInputStats {
    uint32_t size;                           /* = sizeof(LnvRawInputStats) */
    uint64_t received_count;                 /* Total events captured by producer since enable */
    uint64_t dropped_count;                  /* Total events dropped on ring overflow since enable */
    uint32_t capacity;                       /* Actual ring capacity (0 when disabled) */
    uint32_t pending;                        /* Approximate unread events currently in ring */
    LnvRawInputTimestampSource time_source;  /* Active timestamp source (NONE when disabled) */
    bool active;                             /* True while enabled */
} LnvRawInputStats;
```

#### `lnv_platform_raw_input_caps`

```c
LNV_API LnvResult lnv_platform_raw_input_caps(const LnvPlatform *platform,
                                              LnvPlatformRawInputCaps *out_caps);
```

Query high-precision raw input capabilities of `platform` (RFC-0018).
Caller must set `out_caps->size = sizeof(LnvPlatformRawInputCaps)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@ownership Does not retain `out_caps`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_enable`

```c
LNV_API LnvResult lnv_platform_raw_input_enable(LnvPlatform *platform,
                                                const LnvRawInputDesc *desc);
```

Enable the high-precision raw input channel on `platform` (RFC-0018).
Allocates the fixed SPSC ring buffer once and (on Windows SDL3) spawns the dedicated input thread.
Calling when already enabled returns LNV_ERR_ALREADY_EXISTS (call disable first).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (capacity > 16384),
        LNV_ERR_ALREADY_EXISTS, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO (OS device registration or thread creation failed).
@ownership Does not retain `desc`. Channel is automatically disabled on lnv_platform_destroy.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_disable`

```c
LNV_API void lnv_platform_raw_input_disable(LnvPlatform *platform);
```

Disable the raw input channel, unregister OS raw devices, join the dedicated thread (if any),
and release the SPSC ring buffer (RFC-0018). Idempotent no-op when disabled or `platform == NULL`.
@return None.
@ownership Releases channel resources owned by `platform`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_drain`

```c
LNV_API LnvResult lnv_platform_raw_input_drain(LnvPlatform *platform,
                                               LnvRawInputEvent *out_events,
                                               uint32_t max_events,
                                               uint32_t *out_count,
                                               uint64_t *out_dropped_since_last);
```

Drain up to `max_events` pending raw input events into caller-owned `out_events` (RFC-0018).
Strictly zero heap allocations and wait-free SPSC consumer on the platform thread.
When `out_dropped_since_last != NULL`, atomically reads and resets the overflow drop counter
accumulated since the previous drain call.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not enabled), or LNV_ERR_WRONG_THREAD.
@ownership Writes into caller buffer `out_events`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_stats`

```c
LNV_API LnvResult lnv_platform_raw_input_stats(const LnvPlatform *platform,
                                               LnvRawInputStats *out_stats);
```

Query cumulative statistics of the raw input channel (RFC-0018).
Caller must set `out_stats->size = sizeof(LnvRawInputStats)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@ownership Does not retain `out_stats`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_inject`

```c
LNV_API LnvResult lnv_platform_raw_input_inject(LnvPlatform *platform,
                                                const LnvRawInputEvent *events,
                                                uint32_t count);
```

Inject synthetic raw input events into the host backend's raw input ring (RFC-0018).
On non-host backends, returns LNV_ERR_UNSUPPORTED.
If an injected event has `timestamp_ns == 0`, it is filled with `lnv_time_now_ns()`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not enabled),
        LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@ownership Copies `events` into the ring.
@thread platform thread
@stability experimental
