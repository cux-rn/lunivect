/*
 * Lunivect Platform - internal state and the backend interface (RFC-0002: not public in Phase 1).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/platform may include this file.
 */
#ifndef LUNIVECT_SRC_PLATFORM_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_INTERNAL_H

#include "lunivect/platform.h"

#define LNV_PLATFORM_TITLE_MAX 256u

/*
 * Backend function table. The common layer (platform.c) validates arguments, owns the event
 * queue and the window list; backends translate. Optional members may be NULL: the public
 * function then returns LNV_ERR_UNSUPPORTED.
 */
typedef struct LnvPlatformBackendIface {
    const char *name;
    void (*destroy)(LnvPlatform *p);
    void (*caps)(const LnvPlatform *p, LnvPlatformCaps *out);
    /* Move pending system events into the queue (lnv_platform_queue_*). If the queue is still
     * empty, wait up to `timeout_ns` (< 0 = forever, 0 = do not wait) for one, or for a wake. */
    void (*pump)(LnvPlatform *p, int64_t timeout_ns);
    void (*wake)(LnvPlatform *p);   /* any thread */
    LnvResult (*window_create)(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc);
    void (*window_destroy)(LnvPlatform *p, LnvPlatformWindow *w);
    LnvResult (*window_set_title)(LnvPlatform *p, LnvPlatformWindow *w, const char *title);
    LnvResult (*window_set_size)(LnvPlatform *p, LnvPlatformWindow *w, int32_t width, int32_t height);
    LnvResult (*window_show)(LnvPlatform *p, LnvPlatformWindow *w, bool show);
    LnvResult (*window_set_fullscreen)(LnvPlatform *p, LnvPlatformWindow *w, bool fullscreen);
    LnvResult (*window_set_text_input)(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret);
    LnvResult (*window_set_cursor)(LnvPlatform *p, LnvPlatformWindow *w, LnvSystemCursor cursor);
    LnvResult (*clipboard_set_text)(LnvPlatform *p, const char *utf8);
    LnvResult (*clipboard_get_text)(LnvPlatform *p, LnvStrBuf *out);
    LnvResult (*show_file_dialog)(LnvPlatform *p, const LnvFileDialogDesc *desc);
    uint32_t (*display_count)(LnvPlatform *p);
    LnvResult (*display_info)(LnvPlatform *p, uint32_t index, LnvDisplayInfo *out);
    LnvSystemTheme (*system_theme)(LnvPlatform *p);
    /* Optional additions (RFC-0011 §15.2–15.3): NULL returns LNV_ERR_UNSUPPORTED (or false). */
    LnvResult (*window_set_hit_test)(LnvPlatform *p, LnvPlatformWindow *w, LnvPlatformHitTestFn fn, void *user);
    LnvResult (*open_url)(LnvPlatform *p, const char *url);
    LnvResult (*window_minimize)(LnvPlatform *p, LnvPlatformWindow *w);
    LnvResult (*window_maximize)(LnvPlatform *p, LnvPlatformWindow *w);
    LnvResult (*window_restore)(LnvPlatform *p, LnvPlatformWindow *w);
    bool (*window_is_maximized)(const LnvPlatform *p, const LnvPlatformWindow *w);
    /* Optional addition (RFC-0017 §4.1): NULL returns LNV_ERR_UNSUPPORTED. */
    LnvResult (*window_set_a11y_get_object)(LnvPlatform *p, LnvPlatformWindow *w,
                                            LnvPlatformA11yGetObjectFn fn, void *user);
} LnvPlatformBackendIface;

struct LnvPlatformWindow {
    LnvPlatform *platform;
    LnvPlatformWindow *next;
    uint32_t id;
    LnvPlatformWindowFlags flags;
    int32_t width, height;             /* DIP, as of the last delivered RESIZED event */
    int32_t pixel_width, pixel_height;
    float scale;                       /* pixels per DIP */
    LnvNativeSurface surface;
    LnvSystemCursor cursor;
    LnvPlatformHitTestFn hit_test_fn;
    void *hit_test_user;
    LnvPlatformA11yGetObjectFn a11y_get_object_fn;
    void *a11y_get_object_user;
    void *backend;                     /* SDL_Window* for SDL3 */
    char title[LNV_PLATFORM_TITLE_MAX];
};

/* A queued event; its strings live in LnvPlatform::pool from `str_offset` on, NUL-separated. */
typedef struct LnvQueuedEvent_ {
    LnvEvent event;
    size_t str_offset;
    uint32_t str_count;                /* 1 for text/editing/drop with text, path_count for dialogs */
} LnvQueuedEvent_;

typedef struct LnvRawInputState_ {
    /* Platform-thread owned configuration */
    bool active;
    LnvRawInputDeviceMask devices;
    LnvRawInputFlags flags;
    LnvRawInputTimestampSource time_source;
    uint32_t capacity;
    uint32_t mask;
    LnvRawInputEvent *slots;
    void *win32;                       /* LnvRawInputWin32_* when time_source == DEDICATED_THREAD */
    /* Lock-free SPSC shared atomics */
    LnvAtomicU32 write_idx;
    LnvAtomicU32 read_idx;
    LnvAtomicU64 received_count;
    LnvAtomicU64 dropped_total;
    LnvAtomicU64 dropped_since_last;
    LnvAtomicU32 focus_loss_gen;       /* incremented on LNV_EVENT_WINDOW_FOCUS_LOST */
    /* Producer-private state (touched ONLY by the single active producer thread) */
    int64_t last_ts_ns;
    uint32_t next_seq;
    uint32_t seen_focus_loss_gen;
    uint64_t held_bits[8];             /* 512-bit USB HID scancode held bitmap */
} LnvRawInputState_;

struct LnvPlatform {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    const LnvPlatformBackendIface *be;
    void *be_state;
    LnvPlatformBackend kind;
    LnvPlatformHostServices host;
    bool has_host;
    LnvPlatformWindow *windows;
    uint32_t next_window_id;
    /* event queue */
    LnvVec queue;                      /* LnvQueuedEvent_ */
    size_t head;
    LnvVec pool;                       /* char: strings of queued events */
    LnvVec delivered;                  /* char: strings of the event returned last */
    LnvVec delivered_ptrs;             /* const char *: path array of a delivered dialog event */
    /* wake (host backend; SDL uses an SDL event) */
    LnvMutex wake_mutex;
    LnvCondVar wake_cond;
    bool wake_flag;                    /* guarded by wake_mutex */
    bool woken;                        /* platform thread: a wake arrived during the last pump */
    /* live resize (lnv_platform_set_live_resize_callback) */
    LnvPlatformLiveResizeFn live_fn;
    void *live_user;
    bool in_live;                      /* inside live_fn: poll/wait do not pump */
    /* high-precision raw input channel (RFC-0018) */
    LnvRawInputState_ raw;
};

/* ---- Common helpers for backends (platform.c) ------------------------------------------------ */
LnvResult lnv_platform_fail_(const LnvPlatform *p, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
/* Queue an event; `strings` (count of them, may be NULL entries = "") are copied. */
LnvResult lnv_platform_queue_event_(LnvPlatform *p, const LnvEvent *ev, const char *const *strings, uint32_t count);
bool lnv_platform_queue_empty_(const LnvPlatform *p);
LnvPlatformWindow *lnv_platform_find_window_(const LnvPlatform *p, uint32_t id);
/* The wait used by backends without their own: sleeps until lnv_platform_wake or the timeout. */
void lnv_platform_wait_wake_(LnvPlatform *p, int64_t timeout_ns);
void lnv_platform_signal_wake_(LnvPlatform *p);
/* Backends with modal loops: call the live-resize callback for window `w` (no-op without one, or
 * when already inside it). */
void lnv_platform_live_resize_(LnvPlatform *p, LnvPlatformWindow *w);

/* ---- Raw input helpers (raw_input.c / raw_input_win32.c, RFC-0018) --------------------------- */
/* Producer-only SPSC push (drop-newest on full, monotonic timestamp clamp, zero allocation). */
void lnv_platform_raw_input_push_(LnvRawInputState_ *raw, int64_t ts_ns, uint64_t device_id,
                                  uint32_t scancode, LnvRawInputDeviceMask device_kind, uint32_t flags);
/* Called from platform thread when queuing events: updates focus_loss_gen & mirrors keys on non-Win32. */
void lnv_platform_raw_input_on_event_(LnvPlatform *p, const LnvEvent *ev);
#if defined(_WIN32)
LnvResult lnv_platform_raw_input_win32_start_(LnvPlatform *p);
void lnv_platform_raw_input_win32_stop_(LnvPlatform *p);
#endif

/* ---- Backends ---------------------------------------------------------------------------------- */
LnvResult lnv_platform_host_init_(LnvPlatform *p);
#if defined(LNV_PLATFORM_HAS_SDL3)
LnvResult lnv_platform_sdl3_init_(LnvPlatform *p, const LnvPlatformDesc *desc);
#endif

#endif /* LUNIVECT_SRC_PLATFORM_INTERNAL_H */
