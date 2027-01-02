/*
 * Lunivect Platform - internal state and the backend interface (RFC-0002: not public in Phase 1).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/platform may include this file.
 */
#ifndef LUNIVECT_SRC_PLATFORM_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_INTERNAL_H

#include "lunivect/platform.h"

#define LNV_PLATFORM_TITLE_MAX 256u

/* Forward-declared outgoing drag-and-drop payload (src/platform/drag_out.c; RFC-0026 §4). */
typedef struct LnvDragMimeItem_ {
    char canon_mime[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint8_t *data;
    size_t size;
} LnvDragMimeItem_;

struct LnvClipOffer_;
typedef struct LnvDragPayload_ LnvDragPayload_;

typedef struct LnvDragOfferCacheEntry_ {
    bool tried;
    LnvResult result;
    uint8_t *bytes;                    /* allocator-owned copy (NULL if len == 0) */
    size_t len;
} LnvDragOfferCacheEntry_;

typedef struct LnvDragOfferOps_ {
    bool (*provide_malloc)(LnvPlatform *p, LnvDragPayload_ *pl, const char *mime,
                           bool dropped_external, uint8_t **out_data, size_t *out_size,
                           bool *out_is_files);
    LnvResult (*make_files)(LnvPlatform *p, LnvDragPayload_ *pl);
    LnvResult (*files_result)(const LnvDragPayload_ *pl);
    void (*end)(LnvPlatform *p, struct LnvClipOffer_ *o);
} LnvDragOfferOps_;

struct LnvDragPayload_ {
    LnvDragAction allowed_actions;
    char *text_utf8;
    size_t text_bytes;                 /* allocation size incl. NUL (0 when NULL) */
    char **file_paths;
    size_t *file_path_bytes;           /* allocation size incl. NUL per path */
    uint32_t file_count;
    LnvDragMimeItem_ *mimes;
    uint32_t mime_count;
    uint32_t preview_w, preview_h;
    uint8_t *preview_rgba8;
    size_t preview_bytes;
    int32_t preview_hotspot_x_dip;
    int32_t preview_hotspot_y_dip;
    const struct LnvClipConv_ *conv;   /* Windows: how HTML and files are written (clip_formats.h) */
    struct LnvClipOffer_ *offer;       /* clipboard_offer.h; NULL: everything is in the fields above */
    const LnvDragOfferOps_ *offer_ops; /* so that only programs with offers contain what is behind it */
    LnvDragOfferCacheEntry_ *offer_cache;
    uint32_t offer_cache_count;
    void *session;
    const struct LnvCocoaDragNew_ *cocoa_new;   /* macOS: what only a drag with an offer or a session needs (offer_cocoa.h); else NULL */
};

/* Forward-declared tray mirror types (src/platform/tray.c; RFC-0026 §5). */
typedef struct LnvTrayMirrorNode_ {
    LnvPlatform *platform;
    uint32_t tray_id;
    uint32_t item_id;
    LnvTrayItemKind kind;
    size_t label_offset;
    bool enabled;
    bool checked;
    uint32_t first_child;
    uint32_t child_count;
} LnvTrayMirrorNode_;

typedef struct LnvTrayMenuMirror_ {
    LnvTrayMirrorNode_ *nodes;
    uint32_t node_count;
    uint32_t root_count;
    uint32_t *root_indices;
    char *strings;
    size_t strings_bytes;
} LnvTrayMenuMirror_;

struct LnvPlatformTray {
    LnvPlatform *platform;
    LnvPlatformTray *next;
    uint32_t id;
    uint32_t icon_w, icon_h;
    uint8_t *icon_rgba8;
    size_t icon_bytes;
    char *tooltip;
    size_t tooltip_bytes;              /* allocation size incl. NUL */
    LnvTrayMenuMirror_ *menu;
    void *backend;                     /* SDL_Tray* for SDL3 */
};

/* Forward-declared global application menu mirror types (src/platform/app_menu.c; RFC-0026 §7). */
typedef struct LnvAppMenuMirrorNode_ {
    uint32_t item_id;
    LnvAppMenuItemKind kind;
    LnvAppMenuRole role;
    size_t label_offset;
    LnvKey key;
    LnvKeyMods mods;
    bool enabled;
    bool checked;
    uint32_t first_child;
    uint32_t child_count;
} LnvAppMenuMirrorNode_;

typedef struct LnvAppMenuMirror_ {
    LnvAppMenuMirrorNode_ *nodes;
    uint32_t node_count;
    uint32_t root_count;
    uint32_t *root_indices;
    char *strings;
    size_t strings_bytes;
} LnvAppMenuMirror_;

/*
 * Backend function table. The common layer (platform.c) validates arguments, owns the event
 * queue and the window list; backends translate. Optional members may be NULL: the public
 * function then returns LNV_ERR_UNSUPPORTED.
 */
/* What a backend opens (platform_file.c). `close` (may be NULL) gets `state` when the file is closed, before the descriptor is; `good`:
 * something was written, and all of it. It may not touch the platform, which can be gone. */
typedef struct LnvFilePart_ {
#if defined(_WIN32)
    void *handle;
#else
    int fd;
#endif
    LnvResult (*close)(void *state, bool good);
    void *state;
} LnvFilePart_;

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
    /* Optional additions (RFC-0026 §2.1-2.2): NULL returns LNV_ERR_UNSUPPORTED (or false/0). */
    void (*caps_ex)(const LnvPlatform *p, LnvPlatformCapsEx *out);
    LnvResult (*window_get_position)(const LnvPlatform *p, const LnvPlatformWindow *w, int32_t *out_x, int32_t *out_y);
    LnvResult (*window_set_position)(LnvPlatform *p, LnvPlatformWindow *w, int32_t x, int32_t y);
    LnvResult (*window_set_min_size)(LnvPlatform *p, LnvPlatformWindow *w, int32_t min_w_dip, int32_t min_h_dip);
    LnvResult (*window_set_max_size)(LnvPlatform *p, LnvPlatformWindow *w, int32_t max_w_dip, int32_t max_h_dip);
    LnvResult (*window_set_icon)(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformIcon *icons, uint32_t count);
    LnvResult (*window_set_always_on_top)(LnvPlatform *p, LnvPlatformWindow *w, bool on_top);
    bool (*window_is_always_on_top)(const LnvPlatform *p, const LnvPlatformWindow *w);
    LnvResult (*window_set_parent)(LnvPlatform *p, LnvPlatformWindow *w, LnvPlatformWindow *parent);
    LnvResult (*window_set_modal)(LnvPlatform *p, LnvPlatformWindow *w, bool modal);
    uint32_t (*window_display_id)(const LnvPlatform *p, const LnvPlatformWindow *w);
    LnvResult (*window_coord_frame)(const LnvPlatform *p, const LnvPlatformWindow *w,
                                    int32_t *out_origin_x, int32_t *out_origin_y, float *out_coord_scale);
    LnvResult (*display_info_ex)(LnvPlatform *p, uint32_t index, LnvDisplayInfoEx *out);
    /* Optional additions (RFC-0026 §2.3): cross-window IME area refresh & backend-aligned clock. */
    LnvResult (*window_update_text_input_area)(LnvPlatform *p, LnvPlatformWindow *w, LnvRect caret);
    int64_t (*now_ns)(const LnvPlatform *p);
    /* Optional additions (RFC-0026 §3.3): multi-format MIME clipboard. */
    LnvResult (*clipboard_set_data)(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count);
    LnvResult (*clipboard_get_data)(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size);
    bool (*clipboard_has_format)(LnvPlatform *p, const char *mime_type);
    LnvResult (*clipboard_list_formats)(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
    LnvResult (*clipboard_clear)(LnvPlatform *p);
    /* Internal (not public API): query native outer-frame border insets in DIP (KI-403). */
    bool (*window_get_borders_dip)(const LnvPlatform *p, const LnvPlatformWindow *w,
                                   float *out_top, float *out_left, float *out_bottom, float *out_right);
    /* Optional addition (RFC-0027 erratum): query native display connection (kind + display only).
     * Returns true when supported; false silently when the driver has no standalone display handle. */
    bool (*native_display)(const LnvPlatform *p, LnvNativeSurface *out_surface);
    /* Optional addition (RFC-0026 §6.1): preferred BCP-47 locale list (NUL-separated, <= 64 tags / 4 KiB). */
    LnvResult (*preferred_locales)(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
    /* Optional addition (RFC-0026 §6.1): system accessibility & appearance preferences snapshot. */
    LnvResult (*system_prefs)(LnvPlatform *p, LnvSystemPrefs *out_prefs);
    /* Optional additions (RFC-0026 §5): system tray icon & menu. */
    LnvResult (*tray_create)(LnvPlatform *p, LnvPlatformTray *tray, const LnvPlatformIcon *icon, const char *tooltip);
    void (*tray_destroy)(LnvPlatform *p, LnvPlatformTray *tray);
    LnvResult (*tray_set_icon)(LnvPlatform *p, LnvPlatformTray *tray, const LnvPlatformIcon *icon);
    LnvResult (*tray_set_tooltip)(LnvPlatform *p, LnvPlatformTray *tray, const char *tooltip);
    LnvResult (*tray_set_menu)(LnvPlatform *p, LnvPlatformTray *tray, const LnvTrayMenuMirror_ *new_menu,
                               const LnvTrayMenuMirror_ *old_menu);
    /* Optional additions (RFC-0026 §4.2-4.3): outgoing OS drag-and-drop. */
    LnvResult (*start_drag)(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id,
                            LnvDragPayload_ *payload, bool *out_is_sync);
    LnvResult (*cancel_drag)(LnvPlatform *p, uint64_t drag_id);
    void (*cleanup_drag)(LnvPlatform *p, uint64_t drag_id);
    /* Optional additions (RFC-0025 §4.2, §5.1, §8.5.1): mobile insets, extended IME, orientation, haptics. */
    LnvResult (*window_get_insets)(const LnvPlatform *p, const LnvPlatformWindow *w, LnvWindowInsets *out_insets);
    LnvResult (*window_set_text_input_ex)(LnvPlatform *p, LnvPlatformWindow *w, const LnvTextInputConfig *cfg);
    LnvResult (*window_set_preferred_orientation)(LnvPlatform *p, LnvPlatformWindow *w,
                                                  LnvScreenOrientation orientation);
    LnvResult (*window_trigger_haptic)(LnvPlatform *p, LnvPlatformWindow *w, LnvHapticKind kind);
    /* Optional addition (RFC-0025 §6): system back / predictive-back interception (Android). */
    LnvResult (*window_set_back_intercept)(LnvPlatform *p, LnvPlatformWindow *w, bool intercept);
    /* Optional additions (RFC-0026 §7.2): native global application menu bar. */
    LnvResult (*set_app_menu)(LnvPlatform *p, const LnvAppMenuItem *top_menus, uint32_t count,
                              const LnvAppMenuMirror_ *new_mirror, uint64_t next_epoch);
    LnvResult (*set_app_menu_item_state)(LnvPlatform *p, uint32_t item_id, bool enabled, bool checked);
    void (*app_menu_destroy)(LnvPlatform *p);
    /* Optional additions (RFC-0032 §2.2-2.3): window raise with activation token & keep-awake assertion. */
    LnvResult (*window_raise)(LnvPlatform *p, LnvPlatformWindow *w, const char *activation_token);
    LnvResult (*set_keep_awake)(LnvPlatform *p, LnvKeepAwake kind);
    /* Optional additions (RFC-0030 §3.3): click-through & whole-window opacity. */
    LnvResult (*window_set_click_through)(LnvPlatform *p, LnvPlatformWindow *w, bool enabled);
    LnvResult (*window_set_opacity)(LnvPlatform *p, LnvPlatformWindow *w, float opacity);
    /* Optional addition (RFC-0003 Rev 2): the backend reads w->background when the system erases. */
    LnvResult (*window_set_background)(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color);
    /* Optional addition (RFC-0054 §4): w->material still is the one before. */
    LnvResult (*window_set_material)(LnvPlatform *p, LnvPlatformWindow *w, LnvWindowMaterial material, bool dark);
    /* Optional additions (RFC-0055). `*out` is UNKNOWN before; `all` = false: only the brightness can have changed. Windows has its
     * own way in window_color.c, so that a program that does not ask does not link the code. */
    void (*window_display_color)(LnvPlatform *p, LnvPlatformWindow *w, bool all, LnvWindowDisplayColor *out);
    LnvResult (*window_request_headroom)(LnvPlatform *p, LnvPlatformWindow *w, bool wanted);
    /* Optional additions (RFC-0025 §7), from any thread. NULL: what the user chooses is a path. */
    LnvResult (*file_open)(LnvPlatform *p, const char *uri, uint32_t flags, LnvFilePart_ *out);
    LnvResult (*file_name)(LnvPlatform *p, const char *uri, LnvStrBuf *out);
    LnvResult (*file_token)(LnvPlatform *p, const char *uri, uint32_t flags, LnvStrBuf *out);
    /* Optional addition (RFC-0025 §8.5.2). NULL: the system does not ask, and it is LNV_OK. */
    LnvResult (*set_audio_session)(LnvPlatform *p, LnvAudioSessionCategory category);
    /* RFC-0055 §10.2: the system turns the headroom up and down by itself, in small steps. It is cheap to ask, so every question asks, and
     * only a step that somebody could see is an event. */
    bool display_color_live;
    /* Optional addition (RFC-0025 §8.4). The application has drawn a frame and wants `limit` of them in a second at most, 0: as many as
     * there are. NULL: the display goes as fast as it can by itself, or its speed is not ours to say. */
    void (*frame_drawn)(LnvPlatform *p, float limit);
    /* What the user chooses is an address, and there are paths as well: file_open and the other two only get what lnv_mobile_is_uri_ says. */
    bool file_paths;
} LnvPlatformBackendIface;

struct LnvPlatformWindow {
    LnvPlatform *platform;
    LnvPlatformWindow *next;
    LnvPlatformWindow *parent;         /* non-owning parent window (RFC-0026 §2.1) */
    uint32_t id;
    LnvPlatformWindowFlags flags;
    int32_t width, height;             /* DIP, as of the last delivered RESIZED event */
    int32_t pixel_width, pixel_height;
    int32_t min_width, min_height;     /* DIP, 0 = unlimited */
    int32_t max_width, max_height;     /* DIP, 0 = unlimited */
    float scale;                       /* pixels per DIP */
    bool always_on_top;
    bool modal;
    bool click_through;                /* RFC-0030 §3.3 */
    float opacity;                     /* RFC-0030 §3.3: [0.0f, 1.0f], default 1.0f */
    LnvColor8 background;              /* RFC-0003 Rev 2: a = 0 means none */
    LnvWindowMaterial material;        /* RFC-0054 §4 */
    bool material_dark;                /* only with a material */
    /* RFC-0055. The function is NULL until somebody has asked for the colours of the display; then a backend calls it wherever they
     * may have changed. It puts an event into the queue if they have. */
    void (*display_color_changed)(LnvPlatform *p, LnvPlatformWindow *w);
    /* For a system that has no message: looks if it is time to, and says when it is the next time. NULL as above. */
    int64_t (*display_color_look)(LnvPlatform *p, LnvPlatformWindow *w, int64_t now_ns);
    LnvWindowDisplayColor display_color;
    int64_t display_color_ns;          /* when it was asked */
    int64_t display_color_moved_ns;    /* when it was different, or headroom was asked for */
    bool headroom_wanted;
    float display_max_nits;            /* Windows; 0: not asked yet */
    bool native_lost;                  /* parent destroy could not detach native child; handle is dead */
    bool detach_losing;                /* transient iterative mark during lnv_platform_window_destroy */
    bool deferred_destroy;             /* destroy deferred while inside host IME callback (KI-182) */
    bool deferred_ime_stop;            /* call backend IME stop before final free on deferred destroy (35#4) */
    bool ime_stopping;                 /* currently unwinding inside backend IME stop callback (35#4) */
    /* Cross-window IME session state (RFC-0026 §2.3) */
    bool text_input_active;
    uint64_t text_input_epoch;
    int64_t text_input_started_ns;
    LnvRect last_caret_dip;
    /* Outgoing drag pointer cancel / stale release suppression (RFC-0026 §4.2). */
    uint32_t pointer_buttons_down;
    uint32_t drag_suppressed_buttons;
    uint64_t last_pointer_id;
    LnvPointerType last_pointer_type;
    float last_pointer_x;
    float last_pointer_y;
    LnvWindowInsets insets;            /* cached safe-area/IME/gesture insets in DIP (RFC-0025 §4.2) */
    uint64_t focus_edit_gen;           /* monotonic per-window focus/edit version (RFC-0026 §7.1) */
    LnvNativeSurface surface;
    struct LnvW32DropTarget_ *drop_target; /* Windows */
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
    uint64_t ime_epoch;                /* RFC-0026 §2.3: snapshot of target window's text_input_epoch */
    bool has_ime_epoch;                /* true for TEXT_INPUT / TEXT_EDITING queued events */
    uint64_t app_menu_focus_gen;       /* RFC-0026 §7.1: snapshot of target_window_id's focus_edit_gen */
    bool has_app_menu_focus_gen;       /* true for APP_MENU_ACTIVATED queued events */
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

typedef struct LnvClipAllocRec_ {
    void *ptr;
    size_t size;
    size_t align;
} LnvClipAllocRec_;

typedef struct LnvClipListBuilder_ {
    LnvStrBuf *out;
    size_t orig_len;
    size_t appended_bytes;
    uint32_t count;
} LnvClipListBuilder_;

typedef struct LnvClipOffer_ LnvClipOffer_;   /* clipboard_offer.h */
typedef struct LnvClipReads_ LnvClipReads_;
typedef struct LnvHotkeys_ LnvHotkeys_;    /* hotkeys.c */

#if defined(_WIN32)
/* What a drag asks Windows for. The tests cannot use it: there is one mouse, and one drag at a time in the whole session. */
typedef struct LnvWin32DragForTest_ {
    int32_t (*do_drag)(void *data, void *source, uint32_t allowed, uint32_t *out_effect);   /* DoDragDrop */
    void *(*window_at)(int32_t x, int32_t y);                                               /* WindowFromPoint */
    bool (*cursor)(int32_t *out_x, int32_t *out_y);                                         /* GetCursorPos */
} LnvWin32DragForTest_;
#endif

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
    LnvPlatformTray *trays;
    uint32_t next_tray_id;
    /* Cross-window IME coordinator (RFC-0026 §2.3): single active window & monotonic session epoch */
    uint32_t active_text_input_window_id;
    uint64_t next_text_input_epoch;
    uint32_t host_cb_depth;            /* > 0 while inside ANY host/backend callback (KI-182 / KI-404) */
    /* event queue */
    LnvVec queue;                      /* LnvQueuedEvent_ */
    size_t head;
    LnvVec pool;                       /* char: strings of queued events */
    LnvVec delivered;                  /* char: strings of the event returned last */
    LnvVec delivered_ptrs;             /* const char *: path array of a delivered dialog event */
    /* wake (host backend; SDL uses an SDL event) */
    struct LnvFileCount_ *files;       /* how many are open; guarded by wake_mutex until it is there (platform_file.c) */
    void (*files_end)(LnvPlatform *p);
    LnvMutex wake_mutex;
    LnvCondVar wake_cond;
    bool wake_flag;                    /* guarded by wake_mutex */
    bool woken;                        /* platform thread: a wake arrived during the last pump */
    /* live resize (lnv_platform_set_live_resize_callback) */
    LnvPlatformLiveResizeFn live_fn;
    void *live_user;
    bool resize_ahead;                 /* RFC-0003 Rev 2: call live_fn before the border moves */
    bool in_live;                      /* inside live_fn: poll/wait do not pump */
    /* outgoing OS drag-and-drop state (RFC-0026 §4.2) */
    uint64_t next_drag_id;
    bool in_drag_modal;                /* inside sync DoDragDrop modal loop */
    int64_t drag_frame_ns;             /* not before that lnv_platform_drag_frame_ calls live_fn again */
    uint64_t active_drag_id;
    uint32_t active_drag_source_wid;
    bool active_drag_complete_emitted;
    bool active_drag_cancel_emitted;
    uint64_t last_completed_drag_id;
    LnvDragPayload_ *active_drag_payload;
    bool own_drag_moves;               /* it is over one of our windows, which moves the content, but Windows has been told something else */
    /* global application menu bar state (RFC-0026 §7.1-7.2) */
    uint32_t focused_window_id;        /* last known focused window ID (0 = none) */
    uint64_t app_menu_epoch;
    LnvAppMenuMirror_ *app_menu_mirror;
    uint64_t last_app_menu_focus_gen;
    bool has_last_app_menu_focus_gen;
    /* high-precision raw input channel (RFC-0018) */
    LnvRawInputState_ raw;
    /* tracked clipboard allocations returned by lnv_platform_clipboard_get_data (RFC-0026 §3.3) */
    LnvVec clip_allocs;                /* LnvClipAllocRec_ */
    /* RFC-0040 §7: set by the functions that need them, so that programs without them do not contain what is behind them. */
    LnvClipOffer_ *clip_offer;         /* Windows: on the clipboard, and can still be asked for */
    void (*clip_offer_last)(LnvPlatform *p);  /* makes what has not been made and lets go of it: the platform ends */
    void (*clip_offer_look)(LnvPlatform *p);  /* macOS: whether it still lies there; NULL: nothing does */
    LnvClipReads_ *clip_reads;
    void (*clip_reads_pump)(LnvPlatform *p);
    void (*clip_reads_end)(LnvPlatform *p);
    struct LnvDropIn_ *drop_in;        /* lnv_platform_set_drop_handler: drop_in_win32.c */
    /* Lets a window receive drags, or ends that. Without a window: ends it for all of them. */
    LnvResult (*drop_window)(LnvPlatform *p, LnvPlatformWindow *w, bool on);
    bool in_provide;                   /* LnvDataOffer.provide or .release runs: hands off the clipboard */
    uint32_t in_callback;              /* > 0 while the application runs inside poll or wait: no events, no destroying */
    uint32_t in_system_call;           /* > 0 while the system waits for the application: windows are closed later */
    bool reap_windows;                 /* one was closed then */
    const struct LnvClipConv_ *clip_conv; /* Windows: how HTML and files are read and written; NULL until a type is asked for */
    void (*clip_wait)(uint32_t ms);    /* Windows: how to wait for the clipboard while we have an offer on it; NULL: just sleep */
    uint32_t clip_made;                /* Windows: how often another program has got content that was made for it */
    /* RFC-0032 single-instance attachment (protected by inst->mu on wake) & keep-awake state. */
    LnvSingleInstance *attached_si;
    LnvKeepAwake keep_awake;
    /* RFC-0031 system media controls (lazily attached so unused static binaries drop media_controls*.o). */
    LnvMediaControls *media_controls;
    void (*mc_on_window_destroy)(LnvPlatform *p, const LnvPlatformWindow *window);
    void (*mc_destroy_all)(LnvPlatform *p);
    void (*mc_pump)(LnvPlatform *p);
    void (*mc_told)(LnvPlatform *p, int32_t cmd, const void *data, size_t size, int64_t ns);     /* Android: a button was pressed */
    /* RFC-0042 global hotkeys (hotkeys.c): the functions are there from the first lnv_platform_hotkeys_set on, so that a
     * program that never calls it does not contain them. */
    LnvHotkeys_ *hotkeys;
    void (*hotkeys_close)(LnvPlatform *p);             /* only if `hotkeys` is not NULL, as the next */
    void (*hotkeys_layout_changed)(LnvPlatform *p);
#if defined(_WIN32)
    void *win32_clip_hwnd;             /* lazy HWND_MESSAGE owner for native Win32 clipboard */
    uint32_t win32_clip_fail_at_for_test; /* 1-based SetClipboardData index to inject failure */
    void *win32_drag_shell;            /* active Win32 OLE drag shell during DoDragDrop */
    const LnvWin32DragForTest_ *win32_drag_for_test;   /* NULL: the real ones */
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    void *x11_clip;                    /* lazy native X11 CLIPBOARD state (clipboard_x11.c) */
    void *wl_clip;                     /* lazy native Wayland CLIPBOARD state (clipboard_wayland.c) */
    void (*drop_in_pump)(LnvPlatform *p);
    void (*drop_in_end)(LnvPlatform *p);
    bool (*drop_in_busy)(const LnvPlatform *p);
#endif
};

/* ---- Common helpers for backends (platform.c) ------------------------------------------------ */
LnvResult lnv_platform_fail_(const LnvPlatform *p, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
/* Queue an event; `strings` (count of them, may be NULL entries = "") are copied. */
/* DIP for one unit of wheel_x and wheel_y. */
typedef struct LnvWheelUnits_ {
    float notch_x, notch_y;
    float precise;                     /* of a precise device; 0 = like a notch */
} LnvWheelUnits_;
#define LNV_WHEEL_LINE_DIP 16.0f
/* When an event came, on the clock of lnv_time_now_ns, which says `now`. A backend's events are stamped by another clock, which says
 * `stamped_now` now and said `stamped` then (0: not known, so now). The two need not run at the same speed. Never later than now, and
 * not before the event before it: `last` is the caller's, 0 at first. */
int64_t lnv_platform_event_time_(int64_t now, int64_t stamped_now, int64_t stamped, int64_t *last);
/* Fill in wheel_unit_dip and wheel_flags from wheel_x, wheel_y and the event's time. `last_precise_ns` is the caller's,
 * 0 at first. */
void lnv_platform_measure_wheel_(LnvEvent *ev, const LnvWheelUnits_ *units, int64_t *last_precise_ns);
/* Fill in `scale` of a pinch from what the system says. `since_begin`: that counts from the beginning of the gesture and not
 * from its last event. `total` is the caller's; BEGIN sets it. */
void lnv_platform_measure_pinch_(LnvEvent *ev, float scale, bool since_begin, float *total);
LnvResult lnv_platform_queue_event_(LnvPlatform *p, const LnvEvent *ev, const char *const *strings, uint32_t count);
bool lnv_platform_queue_empty_(const LnvPlatform *p);
LnvPlatformWindow *lnv_platform_find_window_(const LnvPlatform *p, uint32_t id);
void lnv_platform_drop_window_events_(LnvPlatform *p, uint32_t window_id);
void lnv_platform_drop_tray_events_(LnvPlatform *p, uint32_t tray_id);
void lnv_platform_destroy_all_trays_(LnvPlatform *p);
/* Internal RFC-0031 byte/artwork bounds (moved out of public media_controls.h; PR #398 item 9). */
#define LNV_MEDIA_MAX_APP_ID_BYTES          128u
#define LNV_MEDIA_MAX_DISPLAY_NAME_BYTES    128u
#define LNV_MEDIA_MAX_TEXT_BYTES            512u
#define LNV_MEDIA_MAX_TRACK_ID_BYTES        256u
#define LNV_MEDIA_MAX_ARTWORK_ENCODED_BYTES (4u * 1024u * 1024u)
#define LNV_MEDIA_MAX_ARTWORK_DIM           1024u

void lnv_platform_drop_media_controls_events_(LnvPlatform *p, LnvMediaControls *mc);
void lnv_platform_media_controls_on_window_destroy_(LnvPlatform *p, const LnvPlatformWindow *window);
void lnv_platform_destroy_all_media_controls_(LnvPlatform *p);
bool lnv_media_controls_accept_cmd_(const LnvMediaControls *mc, uint32_t cmd);
LnvResult lnv_media_controls_encode_bmp32_(const LnvAllocator *a, const uint8_t *rgba8,
                                           uint32_t width, uint32_t height,
                                           uint8_t **out_buf, size_t *out_size);
void *lnv_media_controls_get_backend_(const LnvMediaControls *mc);
void lnv_media_controls_set_backend_(LnvMediaControls *mc, void *backend);
LnvMediaControls *lnv_media_controls_next_(const LnvMediaControls *mc);
/* Where the playback stands: the application says it now and then, the time does the rest. */
typedef struct LnvMcClock_ {
    int64_t pos_ns, at_ns;             /* it was here at this time (lnv_time_now_ns) */
    int64_t dur_ns;                    /* <= 0: not known */
    double rate;
    bool playing;
} LnvMcClock_;
int64_t lnv_mc_clock_at_(const LnvMcClock_ *c, int64_t now_ns);
void lnv_mc_clock_play_(LnvMcClock_ *c, bool playing, int64_t now_ns);
void lnv_mc_clock_set_(LnvMcClock_ *c, int64_t pos_ns, double rate, int64_t at_ns);
/* A cover, checked already: one of the two or none. */
typedef struct LnvMcPicture_ {
    const uint8_t *encoded;
    size_t encoded_len;
    const uint8_t *rgba;
    uint32_t width, height;
} LnvMcPicture_;
/* Shared test-only fake backend hooks for RFC-0031 common-layer unit tests (not public ABI). */
typedef struct LnvMcFakeOps_ {
    void *user;
    void (*on_destroy)(void *user, LnvMediaControls *mc);
    void (*on_window_lost)(void *user, LnvMediaControls *mc);
    LnvResult (*on_state)(void *user, uint32_t state, uint32_t caps);
    LnvResult (*on_shuffle_repeat)(void *user, bool shuffle, uint32_t repeat);
    LnvResult (*on_metadata)(void *user, const char *title, const char *artist,
                             const char *album, const char *track_id, int64_t duration_ns,
                             size_t enc_len, uint32_t rgba_w, uint32_t rgba_h);
    LnvResult (*on_timeline)(void *user, int64_t position_ns, int64_t duration_ns,
                             double playback_rate, int64_t sampled_mono_ns, uint32_t state);
} LnvMcFakeOps_;
LnvResult lnv_media_controls_create_fake_for_test_(LnvPlatform *p, LnvPlatformWindow *window,
                                                   const char *app_id, const char *display_name,
                                                   const LnvMcFakeOps_ *ops, LnvMediaControls **out);
LnvResult lnv_media_controls_emit_event_for_test_(LnvMediaControls *mc,
                                                  const LnvMediaControlEventData *ev);
void lnv_platform_app_menu_free_(LnvPlatform *p);
bool lnv_platform_app_menu_accept_event_(const LnvPlatform *p, const LnvEvent *ev);
uint32_t lnv_platform_focused_window_id_(const LnvPlatform *p);
void lnv_drag_payload_free_(const LnvAllocator *a, LnvDragPayload_ *pl);   /* without `offer`: lnv_platform_drag_end_ */
void lnv_platform_drag_emit_cancel_(LnvPlatform *p, LnvPlatformWindow *src);
/* The drag `end->drag_id` is over: queues the event and lets go of the content. */
void lnv_platform_drag_end_(LnvPlatform *p, const LnvDragOutEventData *end);
/* macOS: whether the source has to delete the original. `io` has what the system says; `action` becomes one that the source has allowed. */
void lnv_platform_drag_settle_(const LnvDragPayload_ *pl, LnvDragOutEventData *io);
/* The same where "moved" always means that the source deletes the original. */
void lnv_platform_drag_finish_(LnvPlatform *p, uint64_t drag_id, LnvDragAction action,
                               LnvResult result, bool accepted);
/* Linux X11/Wayland finish: checks offer->files_result, runs drag_settle, preserves drop metadata. */
void lnv_platform_drag_finish_ex_(LnvPlatform *p, uint64_t drag_id, LnvDragAction action,
                                  LnvResult result, bool accepted,
                                  bool dropped, bool outside, float x, float y,
                                  bool own_moves);
void lnv_platform_drag_on_window_destroy_(LnvPlatform *p, uint32_t window_id);
void lnv_platform_drag_on_destroy_(LnvPlatform *p);
bool lnv_platform_drag_note_host_complete_(LnvPlatform *p, const LnvEvent *ev);
/* Shared outgoing drag-and-drop helpers (src/platform/drag_out.c; RFC-0026 §4.2). */
LnvDragAction lnv_drag_xdnd_choose_action_(LnvDragAction allowed, LnvDragAction requested);

typedef struct LnvDragShell_ LnvDragShell_;
LnvDragShell_ *lnv_drag_shell_create_(uint64_t drag_id, LnvDragPayload_ *payload,
                                      uint32_t wake_sdl_event_type);
void lnv_drag_shell_retain_(LnvDragShell_ *shell);
void lnv_drag_shell_release_(LnvDragShell_ *shell);
void lnv_drag_shell_unbind_(LnvDragShell_ *shell);
void lnv_drag_shell_unbind_payload_only_(LnvDragShell_ *shell);
void lnv_drag_shell_request_cancel_(LnvDragShell_ *shell);
bool lnv_drag_shell_is_cancel_requested_(LnvDragShell_ *shell);
uint64_t lnv_drag_shell_drag_id_(const LnvDragShell_ *shell);
LnvDragAction lnv_drag_shell_allowed_actions_(LnvDragShell_ *shell);
bool lnv_drag_shell_copy_format_malloc_(LnvDragShell_ *shell, const char *mime,
                                        uint8_t **out_data, size_t *out_size);
bool lnv_drag_shell_copy_text_malloc_(LnvDragShell_ *shell, char **out_utf8, size_t *out_len);
bool lnv_drag_shell_copy_files_malloc_(LnvDragShell_ *shell, char **out_nul_sep, uint32_t *out_count);
bool lnv_drag_shell_copy_preview_malloc_(LnvDragShell_ *shell, uint32_t *out_w, uint32_t *out_h,
                                         int32_t *out_hx, int32_t *out_hy,
                                         uint8_t **out_rgba8, size_t *out_bytes);
bool lnv_drag_shell_copy_mime_list_malloc_(LnvDragShell_ *shell, char **out_nul_sep, uint32_t *out_count);
bool lnv_drag_shell_set_pending_complete_(LnvDragShell_ *shell, LnvDragAction action,
                                          LnvResult result, bool accepted, uint32_t *out_wake_type);
bool lnv_drag_shell_take_pending_complete_(LnvDragShell_ *shell, uint64_t *out_drag_id,
                                           LnvDragAction *out_action, LnvResult *out_result,
                                           bool *out_accepted);
LnvResult lnv_platform_enter_pub_(const LnvPlatform *p, const char *fn);
/* PRECONDITION or IO for a window whose native one is gone. */
LnvResult lnv_platform_check_window_live_(const LnvPlatformWindow *w, const char *fn);
/* The same for the functions of the clipboard, which cannot be used while content for it is being made. */
LnvResult lnv_platform_clip_enter_(const LnvPlatform *p, const char *fn);
/* Around every call into the application from inside poll or wait. `in_system`: the system has called us, and waits. */
void lnv_platform_call_out_(LnvPlatform *p, bool in_system);
void lnv_platform_call_back_(LnvPlatform *p, bool in_system);
/* Cross-window IME helpers (RFC-0026 §2.3). */
bool lnv_platform_ime_accept_backend_event_(LnvPlatform *p, LnvPlatformWindow *w, int64_t event_ts_ns,
                                            bool *out_should_stop_stale);
/* Single-instance IPC codec & inbox pump helpers (src/platform/single_instance.c; RFC-0032). */
typedef struct LnvSiMsg_ {
    uint32_t sender_pid;
    uint32_t argc;
    uint64_t batch_id;
    uint32_t batch_index;
    uint32_t batch_count;
    char *working_dir;
    size_t cwd_alloc;
    char *activation_token;
    size_t token_alloc;
    char **argv;
    size_t *arg_allocs;
    size_t argv_alloc;
} LnvSiMsg_;
void lnv_si_msg_free_(const LnvAllocator *a, LnvSiMsg_ *msg);
LnvResult lnv_si_encode_msg_(const LnvAllocator *a, uint32_t sender_pid,
                             int argc, const char *const *argv,
                             const char *working_dir, const char *activation_token,
                             uint8_t **out_buf, size_t *out_len);
LnvResult lnv_si_encode_msg_v2_(const LnvAllocator *a, uint32_t sender_pid,
                                uint64_t batch_id, uint32_t batch_index, uint32_t batch_count,
                                int argc, const char *const *argv,
                                const char *working_dir, const char *activation_token,
                                uint8_t **out_buf, size_t *out_len);
LnvResult lnv_si_decode_msg_(const LnvAllocator *a, const uint8_t *buf, size_t len, LnvSiMsg_ *out_msg);
void lnv_si_drain_to_platform_(LnvSingleInstance *inst, LnvPlatform *p);
void lnv_si_clear_attached_platform_(LnvSingleInstance *inst, LnvPlatform *p);
LnvResult lnv_si_build_socket_path_for_test_(const char *dir, const char *app_id, uint32_t uid,
                                             size_t sun_path_cap, char *out_path, size_t out_cap);
bool lnv_si_get_endpoint_for_test_(const LnvSingleInstance *inst, char *out_buf, size_t out_cap);
void lnv_si_set_destroy_delay_for_test_(uint32_t delay_ms);
void lnv_si_set_assembly_timeout_for_test_(uint32_t timeout_ms);
void lnv_si_ingest_for_test_(LnvSingleInstance *inst, LnvSiMsg_ *msg);
typedef LnvResult (*LnvSiTestSendFn_)(void *user, const uint8_t *wire, size_t wire_len, int64_t deadline_ns);
LnvResult lnv_si_forward_batched_for_test_(LnvContext *ctx, const LnvAllocator *a, uint32_t sender_pid,
                                           int argc, const char *const *argv,
                                           const char *working_dir, const char *activation_token,
                                           int64_t deadline_ns, LnvSiTestSendFn_ send_fn, void *send_user,
                                           bool *out_sent_any);
/* Multi-format MIME clipboard helpers (RFC-0026 §3.1 / §3.3). */
bool lnv_platform_mime_canonicalize_(const char *mime, char out[LNV_CLIPBOARD_MAX_MIME_LEN + 1u], size_t *out_len);
bool lnv_platform_mime_is_plain_utf8_(const char *canon);
void *lnv_platform_clip_alloc_(LnvPlatform *p, size_t size, size_t align);
LnvResult lnv_platform_clip_track_(LnvPlatform *p, void *ptr, size_t size, size_t align);
/* A BMP with straight alpha: LNV_BMP_HEADER_ bytes and four for each pixel. The size has been checked. */
#define LNV_BMP_HEADER_ 138u
void lnv_bmp_write_(uint8_t *bmp, uint32_t width, uint32_t height, const uint8_t *rgba8);
/* `out->rgba8` is for lnv_platform_clipboard_free. */
LnvResult lnv_bmp_decode_(LnvPlatform *p, const uint8_t *bmp, size_t bmp_size, LnvClipboardImage *out_image, const char *fn);
void lnv_platform_clip_list_init_(LnvClipListBuilder_ *b, LnvStrBuf *out);
LnvResult lnv_platform_clip_list_add_(LnvClipListBuilder_ *b, const char *mime);
/* Host callback re-entrancy guards (covers all LnvPlatformHostServices callbacks; KI-182 / KI-404). */
void lnv_platform_host_cb_enter_(LnvPlatform *p);
void lnv_platform_host_cb_leave_(LnvPlatform *p);
/* The wait used by backends without their own: sleeps until lnv_platform_wake or the timeout. */
void lnv_platform_wait_wake_(LnvPlatform *p, int64_t timeout_ns);
void lnv_platform_signal_wake_(LnvPlatform *p);
/* Backends with modal loops: call the live-resize callback for window `w` (no-op without one, or
 * when already inside it). */
bool lnv_platform_scale_ok_(float scale);
int32_t lnv_platform_scaled_px_(int32_t dip, float scale);

#define LNV_PLATFORM_DRAG_FRAME_NS_ (4 * LNV_NS_PER_MS)

/* The thread belongs to a drag of the system that is new enough to know of LnvDragDesc.offer or .session: the program may draw. Everything
 * that Windows calls while it runs may call this, as often as it likes. */
void lnv_platform_drag_frame_(LnvPlatform *p);
void lnv_platform_live_resize_(LnvPlatform *p, LnvPlatformWindow *w);

/* Pure-C Android GameTextInput codec (backend_android.c; testable on all hosts). What it does with the text: mobile_text.h. */
#define LNV_AND_IME_MAX_MUTF8_BYTES_ 16384u

size_t lnv_and_mutf8_to_utf8_(const char *src, size_t src_len, char *dst, size_t dst_cap);
bool lnv_and_mutf8_to_utf8_checked_(const char *src, size_t src_len, char *dst, size_t dst_cap,
                                    size_t *out_len);
size_t lnv_and_utf8_to_mutf8_(const char *src, size_t src_len, char *dst, size_t dst_cap);
void lnv_and_compute_ime_editor_info_(uint32_t kind, uint32_t action, bool autocorrect,
                                      uint32_t *out_type, uint32_t *out_action_id,
                                      uint32_t *out_ime_options);
bool lnv_and_should_emit_key_back_commit_(bool back_intercept, bool back_cb_registered, bool is_down);

/* ---- Raw input helpers (raw_input.c / raw_input_win32.c, RFC-0018) --------------------------- */
/* Producer-only SPSC push (drop-newest on full, monotonic timestamp clamp, zero allocation). */
void lnv_platform_raw_input_push_(LnvRawInputState_ *raw, int64_t ts_ns, uint64_t device_id,
                                  uint32_t scancode, LnvRawInputDeviceMask device_kind, uint32_t flags);
/* Called from platform thread when queuing events: updates focus_loss_gen & mirrors keys on non-Win32. */
void lnv_platform_raw_input_on_event_(LnvPlatform *p, const LnvEvent *ev);
#if defined(_WIN32)
LnvResult lnv_platform_raw_input_win32_start_(LnvPlatform *p);
void lnv_platform_raw_input_win32_stop_(LnvPlatform *p);
/* Native Win32 clipboard (src/platform/clipboard_win32.c; zero SDL dependency; KI-404). */
LnvResult lnv_win32_clipboard_set_text_(LnvPlatform *p, const char *utf8);
LnvResult lnv_win32_clipboard_get_text_(LnvPlatform *p, LnvStrBuf *out);
LnvResult lnv_win32_clipboard_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count);
LnvResult lnv_win32_clipboard_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size);
bool lnv_win32_clipboard_has_format_(LnvPlatform *p, const char *mime_type);
LnvResult lnv_win32_clipboard_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult lnv_win32_clipboard_clear_(LnvPlatform *p);
void lnv_win32_clipboard_destroy_(LnvPlatform *p);
void lnv_win32_clip_set_fail_at_for_test_(LnvPlatform *p, uint32_t one_based_index);
/* Native Win32 OLE outgoing drag-and-drop (src/platform/drag_out_win32.c; RFC-0026 §4.2). */
LnvResult lnv_win32_start_drag_(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id,
                                LnvDragPayload_ *payload, bool *out_is_sync);
LnvResult lnv_win32_cancel_drag_(LnvPlatform *p, uint64_t drag_id);
LNV_EXTERN_C_BEGIN
/* The user sees another window than `w` at `at` (DIP from the corner of its client area). `*out_ours`: what is there, `w` or another one,
 * belongs to this platform; false as well if nobody knows. For App. */
bool lnv_win32_window_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours);
LNV_EXTERN_C_END
void lnv_win32_cleanup_drag_(LnvPlatform *p, uint64_t drag_id);
/* Internal test hooks for verifying IDataObject extraction, preview helper, button release & post-unbind safety. */
void *lnv_win32_drag_create_shell_for_test_(LnvDragPayload_ *payload);
void lnv_win32_drag_unbind_shell_for_test_(void *shell);
void lnv_win32_drag_release_shell_for_test_(void *shell);
int32_t lnv_win32_drag_attach_preview_for_test_(void *shell, const LnvDragPayload_ *payload,
                                                float scale, uint32_t *out_extra_count);
void lnv_win32_drag_clamp_hotspot_for_test_(int32_t hx_dip, int32_t hy_dip, float scale,
                                            uint32_t w, uint32_t h,
                                            int32_t *out_x, int32_t *out_y);
uint32_t lnv_win32_drag_post_released_buttons_for_test_(void *hwnd, uint32_t init_mask, uint32_t now_mask);
#endif

LNV_EXTERN_C_BEGIN
/* Internal hook for LnvApp (not LNV_API): query native window outer-frame borders in DIP (KI-403). */
bool lnv_platform_window_get_borders_dip_(const LnvPlatformWindow *window,
                                          float *out_top_dip, float *out_left_dip,
                                          float *out_bottom_dip, float *out_right_dip);
/* Internal hooks for LnvApp (not LNV_API): focus/edit target generation for app-menu routing (RFC-0026 §7.1). */
void lnv_platform_window_bump_focus_edit_gen_(LnvPlatformWindow *window);
uint64_t lnv_platform_window_focus_edit_gen_(const LnvPlatformWindow *window);
bool lnv_platform_last_app_menu_focus_gen_(const LnvPlatform *platform, uint64_t *out_gen);
bool lnv_platform_supports_text_input_ex_(const LnvPlatform *platform);
LnvPlatformBackend lnv_platform_kind_(const LnvPlatform *p);   /* never AUTO */
void lnv_platform_frame_drawn_(LnvPlatform *p, float limit);   /* LnvPlatformBackendIface::frame_drawn, where there is one */
bool lnv_platform_in_callback_(const LnvPlatform *p);   /* it cannot be destroyed now */
bool lnv_platform_in_drag_(const LnvPlatform *p);       /* lnv_platform_start_drag waits for the end, and the system for everything that we do in there */
uint64_t lnv_platform_active_drag_id_(const LnvPlatform *p);
bool lnv_platform_window_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours);   /* macOS & Linux: see lnv_win32_window_covered_ */
/* Internal quiet probe for LnvApp startup (not LNV_API): returns true when a window-independent
 * native display handle exists; false silently without setting last_error or logging ERROR. */
bool lnv_platform_try_native_display_(const LnvPlatform *platform, LnvNativeSurface *out_surface);
/* Internal hook for LnvApp (not LNV_API): acknowledge synchronous Android surface/background handshakes. */
void lnv_platform_android_ack_sync_(LnvPlatform *p, uint32_t event_type);
void lnv_platform_android_set_app_owns_acks_(LnvPlatform *p, bool app_owns);
LNV_EXTERN_C_END

/* 1 to 128 characters of [A-Za-z0-9._-]: the rule for every `app_id` (app_id.c). `out_len` can be NULL. */
LNV_EXTERN_C_BEGIN
bool lnv_platform_is_app_id_(const char *app_id, size_t *out_len);
LNV_EXTERN_C_END

/* Internal locale helpers (src/platform/locale.c; not public ABI; unit-tested & fuzzed, KI-297). */
bool lnv_locale_posix_to_bcp47_(const char *posix, char out[LNV_LOCALE_TAG_MAX_LEN], size_t *out_len);
/* True if it is written as BCP 47 says: 1 to 8 letters and digits between each two '-', the first 2 to 8 letters. */
bool lnv_locale_tag_ok_(const char *tag);
/* "de-DE" or "zh" to a name of a glibc locale without its codeset, "de_DE" or "zh_CN". `user` is the locale of the user (may be
 * NULL): a language without a region gets its region if it is the same language. false: no idea. */
bool lnv_locale_posix_base_(const char *language, const char *user, char *out, size_t cap);
/* The same with ".UTF-8", as newlocale wants it. A `language` of NULL is that of `user`; false also if that is C or POSIX. */
bool lnv_locale_posix_name_(const char *language, const char *user, char *out, size_t cap);
LnvResult lnv_locale_append_unique_bcp47_(LnvStrBuf *out_nul_separated, size_t orig_len,
                                          size_t *io_appended, uint32_t *io_count,
                                          const char *raw_tag, bool preserve_case);
LnvResult lnv_locale_from_posix_env_(const char *env_language, const char *env_lc_all,
                                     const char *env_lc_messages, const char *env_lang,
                                     LnvStrBuf *out_nul_separated, uint32_t *out_count,
                                     bool *out_explicit_posix_c);
LnvResult lnv_locale_from_win32_multisz_(const uint16_t *wbuf, size_t wlen,
                                         LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult lnv_locale_from_bcp47_csv_(const char *csv, LnvStrBuf *out_nul_separated,
                                     uint32_t *out_count, bool preserve_case);
#if defined(__ANDROID__)
/* Queries LocaleList.getDefault().toLanguageTags() (API 24+), falling back to Locale.getDefault().toLanguageTag(). */
LnvResult lnv_locale_android_jni_(void *jni_env, LnvStrBuf *out_nul_separated, uint32_t *out_count);
/* The JNIEnv of this thread, for code that only some programs have (date_style_android.c). NULL: there is no activity. */
void *lnv_android_jni_enter_(LnvPlatform *p, void **out_activity, bool *out_attached);
void lnv_android_jni_leave_(LnvPlatform *p, bool attached);
#endif

/* Internal system preferences helpers (src/platform/system_prefs*.c/.m; RFC-0026 §6.1). */
void lnv_system_prefs_color_from_abgr_(uint32_t abgr, LnvColor8 *out_color);
void lnv_system_prefs_color_from_argb_(uint32_t argb, LnvColor8 *out_color);
bool lnv_system_prefs_color_from_srgb_f64_(double r, double g, double b, LnvColor8 *out_color);
bool lnv_system_prefs_equal_(const LnvSystemPrefs *a, const LnvSystemPrefs *b);
void lnv_system_prefs_emit_if_changed_(LnvPlatform *p, LnvSystemPrefs *last_prefs,
                                       bool *has_last, const LnvSystemPrefs *cur);
#if defined(_WIN32)
void *lnv_win32_system_prefs_init_(LnvPlatform *p, bool headless, uint32_t wake_type);
void lnv_win32_system_prefs_destroy_(LnvPlatform *p, void *state);
bool lnv_win32_system_prefs_take_dirty_(void *state);
bool lnv_win32_system_prefs_take_locale_changed_(void *state);   /* WM_SETTINGCHANGE "intl", which SDL does not report */
LnvResult lnv_win32_system_prefs_query_(LnvSystemPrefs *out);
#endif
#if defined(__APPLE__)
void *lnv_cocoa_system_prefs_init_(LnvPlatform *p, uint32_t wake_type);
void lnv_cocoa_system_prefs_destroy_(LnvPlatform *p, void *state);
bool lnv_cocoa_system_prefs_take_dirty_(void *state);
LnvResult lnv_cocoa_system_prefs_query_(LnvSystemPrefs *out);
#endif
#if defined(__APPLE__)
/* media_controls_apple.m: macOS and iOS. */
LnvResult lnv_apple_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, bool enable_bg_audio);
void lnv_apple_media_controls_destroy_(LnvMediaControls *mc);
void lnv_apple_media_controls_window_lost_(LnvMediaControls *mc);
LnvResult lnv_apple_media_controls_set_state_(LnvMediaControls *mc, LnvMediaPlaybackState state, uint32_t caps);
LnvResult lnv_apple_media_controls_set_shuffle_repeat_(LnvMediaControls *mc, bool shuffle, LnvMediaRepeatMode repeat);
LnvResult lnv_apple_media_controls_set_metadata_(LnvMediaControls *mc, const char *title, const char *artist, const char *album,
                                                 const char *track_id, int64_t duration_ns, const LnvMcPicture_ *picture);
LnvResult lnv_apple_media_controls_set_timeline_(LnvMediaControls *mc, int64_t position_ns, int64_t duration_ns, double rate, int64_t sampled_ns);
#endif
#if defined(LNV_PLATFORM_HAS_ANDROID)
/* media_controls_android.c. */
LnvResult lnv_android_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, const char *display_name, uint32_t flags, bool enable_bg_audio);
void lnv_android_media_controls_destroy_(LnvMediaControls *mc);
void lnv_android_media_controls_window_lost_(LnvMediaControls *mc);
LnvResult lnv_android_media_controls_set_state_(LnvMediaControls *mc, LnvMediaPlaybackState state, uint32_t caps);
LnvResult lnv_android_media_controls_set_shuffle_repeat_(LnvMediaControls *mc, bool shuffle, LnvMediaRepeatMode repeat);
LnvResult lnv_android_media_controls_set_metadata_(LnvMediaControls *mc, const char *title, const char *artist, const char *album,
                                                   const char *track_id, int64_t duration_ns, const LnvMcPicture_ *picture);
LnvResult lnv_android_media_controls_set_timeline_(LnvMediaControls *mc, int64_t position_ns, int64_t duration_ns, double rate, int64_t sampled_ns);
#endif
#if defined(_WIN32)
LnvResult lnv_win32_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, LnvPlatformWindow *w,
                                           const char *app_id, const char *display_name,
                                           uint32_t flags, bool enable_bg_audio);
void lnv_win32_media_controls_destroy_(LnvPlatform *p, LnvMediaControls *mc);
void lnv_win32_media_controls_window_lost_(LnvPlatform *p, LnvMediaControls *mc);
LnvResult lnv_win32_media_controls_set_state_(LnvPlatform *p, LnvMediaControls *mc,
                                              LnvMediaPlaybackState state, uint32_t caps);
LnvResult lnv_win32_media_controls_set_shuffle_repeat_(LnvPlatform *p, LnvMediaControls *mc,
                                                       bool shuffle, LnvMediaRepeatMode repeat);
LnvResult lnv_win32_media_controls_set_metadata_(LnvPlatform *p, LnvMediaControls *mc,
                                                 const char *title, const char *artist,
                                                 const char *album, const char *track_id,
                                                 int64_t duration_ns,
                                                 const uint8_t *artwork_encoded, size_t artwork_encoded_len,
                                                 const uint8_t *artwork_rgba, uint32_t artwork_w, uint32_t artwork_h);
LnvResult lnv_win32_media_controls_set_timeline_(LnvPlatform *p, LnvMediaControls *mc,
                                                 int64_t position_ns, int64_t duration_ns,
                                                 double playback_rate, int64_t sampled_mono_ns,
                                                 LnvMediaPlaybackState state, bool jumped);
void lnv_win32_media_controls_pump_(LnvPlatform *p);
void lnv_win32_media_controls_set_wake_hook_for_test_(void (*hook)(void *user), void *user);
void lnv_win32_media_controls_push_for_test_(LnvMediaControls *mc, const LnvMediaControlEventData *ev);
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#if defined(__linux__) && !defined(__ANDROID__)
typedef struct LnvLinuxDBus_ LnvLinuxDBus_;
LnvLinuxDBus_ *lnv_linux_dbus_create_(LnvPlatform *p, uint32_t wake_type);
void lnv_linux_dbus_destroy_(LnvPlatform *p, LnvLinuxDBus_ *bus);
uint64_t lnv_linux_dbus_worker_tid_(const LnvLinuxDBus_ *bus);
LnvResult lnv_linux_media_controls_create_(LnvPlatform *p, LnvMediaControls *mc, LnvPlatformWindow *w,
                                           const char *app_id, const char *display_name,
                                           uint32_t flags, bool enable_bg_audio);
void lnv_linux_media_controls_destroy_(LnvPlatform *p, LnvMediaControls *mc);
void lnv_linux_media_controls_window_lost_(LnvPlatform *p, LnvMediaControls *mc);
LnvResult lnv_linux_media_controls_set_state_(LnvPlatform *p, LnvMediaControls *mc,
                                              LnvMediaPlaybackState state, uint32_t caps);
LnvResult lnv_linux_media_controls_set_shuffle_repeat_(LnvPlatform *p, LnvMediaControls *mc,
                                                       bool shuffle, LnvMediaRepeatMode repeat);
LnvResult lnv_linux_media_controls_set_metadata_(LnvPlatform *p, LnvMediaControls *mc,
                                                 const char *title, const char *artist,
                                                 const char *album, const char *track_id,
                                                 int64_t duration_ns,
                                                 const uint8_t *artwork_encoded, size_t artwork_encoded_len,
                                                 const uint8_t *artwork_rgba, uint32_t artwork_w, uint32_t artwork_h);
LnvResult lnv_linux_media_controls_set_timeline_(LnvPlatform *p, LnvMediaControls *mc,
                                                 int64_t position_ns, int64_t duration_ns,
                                                 double playback_rate, int64_t sampled_mono_ns,
                                                 LnvMediaPlaybackState state, bool jumped);
void lnv_linux_media_controls_pump_(LnvPlatform *p);
bool lnv_linux_media_controls_bus_name_for_test_(const LnvMediaControls *mc, char *out_buf, size_t out_cap);
void lnv_linux_media_controls_build_bus_name_for_test_(const char *app_id, char *out_buf, size_t out_cap);
void lnv_linux_media_controls_emit_props_for_test_(void *bus);
void lnv_linux_media_controls_dispatch_for_test_(void *bus, void *msg, uint32_t caps);
uint64_t lnv_linux_media_controls_dbus_tid_for_test_(LnvPlatform *p);
uint64_t lnv_linux_system_prefs_dbus_tid_for_test_(const void *sys_prefs_state);
void *lnv_linux_sdl_ensure_dbus_(LnvPlatform *p, uint32_t wake_type);
void *lnv_linux_sdl_sys_prefs_state_for_test_(const LnvPlatform *p);
#endif
void *lnv_linux_system_prefs_init_(LnvPlatform *p, uint32_t wake_type);
void *lnv_linux_system_prefs_init_shared_(LnvPlatform *p, void *shared_dbus, uint32_t wake_type);
void lnv_linux_system_prefs_destroy_(LnvPlatform *p, void *state);
bool lnv_linux_system_prefs_take_dirty_(void *state);
LnvResult lnv_linux_system_prefs_query_(void *state, LnvSystemPrefs *out);
/* Test-only fake portal reply specification (exercising the real non-blocking D-Bus read/abort/thread loop). */
typedef enum LnvLinuxPortalFakeKind_ {
    LNV_PORTAL_FAKE_HANG_ = 0,
    LNV_PORTAL_FAKE_ERROR_ = 1,
    LNV_PORTAL_FAKE_UINT32_ = 2,
    LNV_PORTAL_FAKE_BOOL_ = 3,
    LNV_PORTAL_FAKE_RGB_ = 4
} LnvLinuxPortalFakeKind_;
typedef struct LnvLinuxPortalFakeState_ {
    LnvLinuxPortalFakeKind_ (*on_read)(void *user, const char *ns, const char *key,
                                       uint32_t *out_u32, double out_rgb[3], bool *out_emit_change);
    void *user;
    LnvAtomicU32 read_count;
    LnvAtomicU32 saw_setting_changed;
} LnvLinuxPortalFakeState_;
void *lnv_linux_system_prefs_create_fake_for_test_(LnvPlatform *p, LnvLinuxPortalFakeState_ *fake,
                                                   int timeout_ms, bool start_thread);
void *lnv_linux_system_prefs_create_shared_fake_for_test_(LnvPlatform *p, LnvLinuxPortalFakeState_ *fake,
                                                          int timeout_ms, LnvLinuxDBus_ **out_bus,
                                                          void **out_fake_conn);
void lnv_linux_system_prefs_free_fake_conn_for_test_(LnvPlatform *p, void *fake_conn);
void lnv_linux_system_prefs_detach_bus_(void *state);
bool lnv_linux_system_prefs_refresh_for_test_(void *state);
bool lnv_linux_system_prefs_drain_for_test_(void *state);
#endif
#if defined(__ANDROID__)
LnvResult lnv_system_prefs_android_jni_(void *jni_env, void *context, LnvSystemPrefs *out_prefs);
#endif

/* ---- Backends ---------------------------------------------------------------------------------- */
LnvResult lnv_platform_host_init_(LnvPlatform *p);
#if defined(LNV_PLATFORM_HAS_ANDROID)
typedef void (*LnvAndroidMainFn_)(void *game_activity, const void *saved_state, size_t saved_state_size);
LnvResult lnv_platform_android_init_(LnvPlatform *p, const LnvPlatformDesc *desc);
#endif
#if defined(LNV_PLATFORM_HAS_IOS)
LnvResult lnv_platform_ios_init_(LnvPlatform *p);
#endif
#if defined(__APPLE__) && defined(__OBJC__)
/* src/platform/clip_types_apple.m, for macOS and iOS: the name of a type there; nil: there is none. */
#  import <Foundation/Foundation.h>
NSString *lnv_cocoa_clip_uti_for_mime_(const char *canon, bool prefer_plain_text_uti);
/* The other way round, for a list of the types of one item. */
LnvResult lnv_cocoa_clip_list_types_(LnvClipListBuilder_ *b, NSArray<NSString *> *types);
#endif
#if defined(LNV_PLATFORM_HAS_SDL3) || defined(LNV_TEST_PLATFORM_SDL3)
LnvResult lnv_platform_sdl3_init_(LnvPlatform *p, const LnvPlatformDesc *desc);
#  if defined(__APPLE__)
/* Native Cocoa clipboard (src/platform/clipboard_cocoa.m; immediate NSPasteboardItem write & shared UTI read; KI-404). */
LnvResult lnv_cocoa_clipboard_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count);
LnvResult lnv_cocoa_clipboard_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size,
                                        bool *out_found);
bool lnv_cocoa_clipboard_has_format_(LnvPlatform *p, const char *mime_type);
LnvResult lnv_cocoa_clipboard_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult lnv_cocoa_clipboard_clear_(LnvPlatform *p);
/* Native Cocoa outgoing drag-and-drop (src/platform/drag_out_cocoa.m; RFC-0026 §4.2). */
void *lnv_cocoa_drag_init_(LnvPlatform *p, uint32_t wake_type);
void lnv_cocoa_drag_destroy_(LnvPlatform *p, void *state);
void lnv_cocoa_drag_pump_(LnvPlatform *p, void *state);
LnvResult lnv_cocoa_start_drag_(LnvPlatform *p, void *state, LnvPlatformWindow *src, uint64_t drag_id,
                                LnvDragPayload_ *payload, bool *out_is_sync);
/* Not in the table of the backend: only programs that drag something out contain it (backend_sdl3.c). */
LnvResult lnv_sdl_cocoa_start_drag_(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id, LnvDragPayload_ *payload, bool *out_is_sync);
LnvResult lnv_cocoa_cancel_drag_(LnvPlatform *p, void *state, uint64_t drag_id);
void lnv_cocoa_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id);
/* Like lnv_win32_window_covered_ (src/platform/pasteboard_cocoa.m). */
bool lnv_cocoa_window_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours);
/* Native Cocoa global NSMenu bar (src/platform/app_menu_cocoa.m; RFC-0026 §7). */
void *lnv_cocoa_app_menu_init_(LnvPlatform *p);
void lnv_cocoa_app_menu_destroy_(LnvPlatform *p, void *state);
LnvResult lnv_cocoa_app_menu_set_(LnvPlatform *p, void *state, const LnvAppMenuMirror_ *mirror, uint64_t next_epoch);
LnvResult lnv_cocoa_app_menu_set_item_state_(void *state, uint32_t item_id, bool enabled, bool checked);
bool lnv_cocoa_app_menu_filter_sdl_event_(void *state, const void *sdl_event);
void lnv_cocoa_app_menu_end_pump_(void *state);
/* What SDL has queued so far goes into our queue, without asking the system for more (src/platform/backend_sdl3.c). */
void lnv_sdl_catch_up_(LnvPlatform *p);
/* The hand that is open, or the closed one (src/platform/cursor_cocoa.m); NULL: there is none. */
struct SDL_Cursor *lnv_cocoa_hand_cursor_(bool closed);
#  endif
#  if defined(__linux__) && !defined(__ANDROID__)
/* Linux X11 XDND v5 outgoing drag-and-drop (src/platform/drag_out_x11.c; runtime dlopen libX11.so.6). */
void *lnv_x11_drag_init_(LnvPlatform *p, uint32_t wake_type);
void lnv_x11_drag_destroy_(LnvPlatform *p, void *state);
void lnv_x11_drag_pump_(LnvPlatform *p, void *state);
bool lnv_x11_drag_supported_(const void *state);
/* Not in the table of the backend: only programs that drag something out contain it (backend_sdl3.c). */
LnvResult lnv_sdl_linux_start_drag_(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id,
                                    LnvDragPayload_ *payload, bool *out_is_sync);
bool lnv_x11_window_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours);
LnvResult lnv_x11_start_drag_(LnvPlatform *p, void *state, LnvPlatformWindow *src, uint64_t drag_id,
                              LnvDragPayload_ *payload, bool *out_is_sync);
LnvResult lnv_x11_cancel_drag_(LnvPlatform *p, void *state, uint64_t drag_id);
void lnv_x11_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id);
/* Internal test hooks for Xvfb XDND v5 verification. */
void *lnv_sdl_drag_state_for_test_(const LnvPlatform *p);
void lnv_x11_drag_set_no_grab_for_test_(void *state, bool no_grab);
unsigned long lnv_x11_drag_owner_window_(const void *state);
void lnv_x11_drag_dispatch_motion_for_test_(void *state, int root_x, int root_y, unsigned long ev_time);
void lnv_x11_drag_dispatch_release_for_test_(void *state, unsigned long ev_time);
void lnv_x11_drag_dispatch_release_button_for_test_(void *state, unsigned int button, unsigned long ev_time);
/* Linux Wayland wl_data_device.start_drag (src/platform/drag_out_wayland.c; runtime dlopen libwayland-client.so.0). */
void *lnv_wayland_drag_init_(LnvPlatform *p, uint32_t wake_type);
void lnv_wayland_drag_destroy_(LnvPlatform *p, void *state);
void lnv_wayland_drag_pump_(LnvPlatform *p, void *state);
bool lnv_wayland_drag_supported_(const void *state);
bool lnv_wayland_drag_has_pending_work_(const void *state);
bool lnv_wayland_is_hovering_(const void *state);
void lnv_wayland_hover_pump_(LnvPlatform *p, void *state, int32_t wait_ms);
void lnv_wayland_wake_pipe_(void *state);
void lnv_wayland_drain_wake_pipe_(void *state);
LnvResult lnv_wayland_start_drag_(LnvPlatform *p, void *state, LnvPlatformWindow *src, uint64_t drag_id,
                                  LnvDragPayload_ *payload, bool *out_is_sync);
void lnv_wl_set_drop_finish_timeout_ms_for_test_(uint32_t ms);
LnvResult lnv_wayland_cancel_drag_(LnvPlatform *p, void *state, uint64_t drag_id);
void lnv_wayland_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id);
LnvResult lnv_x11_window_raise_(LnvPlatform *p, LnvPlatformWindow *w, const char *activation_token);
#  endif
/* Internal test hooks (not LNV_API; used only by tests/conformance/platform/test_platform_sdl3.c). */
void lnv_sdl_set_scale_override_for_test_(LnvPlatformWindow *w, float coords_per_dip);
/* bit 0 (1u): fail window_set_modal(false); bit 1 (2u): fail window_set_parent(NULL). */
void lnv_sdl_set_detach_fail_for_test_(LnvPlatform *p, uint32_t mask);
void *lnv_sdl_window_handle_(const LnvPlatformWindow *w);
void *lnv_sdl_tray_handle_for_test_(const LnvPlatformTray *t);
void lnv_sdl_get_keep_awake_state_for_test_(const LnvPlatform *p, bool *out_ss_disabled, bool *out_sys_active);
void *lnv_sdl_dialog_make_req_for_test_(LnvPlatform *p, uint64_t request_id);
void lnv_sdl_dialog_fire_cb_for_test_(void *req, const char *const *filelist, int filter);
#endif

#endif /* LUNIVECT_SRC_PLATFORM_INTERNAL_H */
