/*
 * Lunivect Platform - internal Wayland core, native CLIPBOARD, lazy offer, and incoming DnD
 * declarations (RFC-0040 PR #7).
 * SPDX-License-Identifier: MIT
 *
 * Single-inclusion header with zero Wayland/SDL header dependencies (safe in C17, C++17 unity,
 * and single-file amalgamated builds).
 *
 * Threading & queue ownership:
 *   - Platform thread ONLY (default queue NULL, plus sel_queue for set_selection roundtrips and
 *     hover_queue while a drag is hovering): registry, seat, pointer, keyboard, touch,
 *     wl_data_device, wl_data_offer, clipboard wl_data_source, clipboard send jobs, incoming DnD.
 *   - Background drag worker thread ONLY (private drag_queue): outgoing drag wl_data_source and
 *     its outgoing drag send jobs. Nothing else lives on the worker thread.
 */
#ifndef LUNIVECT_PLATFORM_WAYLAND_INTERNAL_H
#define LUNIVECT_PLATFORM_WAYLAND_INTERNAL_H

#include "platform_internal.h"
#include "transfer_unix.h"

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)

LNV_EXTERN_C_BEGIN

struct wl_proxy;
struct wl_display;
struct wl_event_queue;
struct wl_interface;
struct wl_registry;
struct wl_seat;
struct wl_pointer;
struct wl_keyboard;
struct wl_touch;
struct wl_surface;
struct wl_compositor;
struct wl_shm;
struct wl_shm_pool;
struct wl_buffer;
struct wl_data_device_manager;
struct wl_data_device;
struct wl_data_source;
struct wl_data_offer;
struct LnvClipOffer_;
struct LnvClipReads_;
struct LnvClipRead_;

typedef int32_t lnv_wl_fixed_t_;

/* Minimal stable Wayland core protocol ABI constants (frozen in libwayland-client). */
#define LNV_WL_MARSHAL_FLAG_DESTROY_            1u

#define LNV_WL_DISPLAY_SYNC_                    0u
#define LNV_WL_DISPLAY_GET_REGISTRY_            1u
#define LNV_WL_REGISTRY_BIND_                   0u
#define LNV_WL_COMPOSITOR_CREATE_SURFACE_       0u
#define LNV_WL_COMPOSITOR_CREATE_REGION_        1u
#define LNV_WL_SHM_CREATE_POOL_                 0u
#define LNV_WL_SHM_POOL_CREATE_BUFFER_          0u
#define LNV_WL_SHM_POOL_DESTROY_                1u
#define LNV_WL_BUFFER_DESTROY_                  0u
#define LNV_WL_REGION_DESTROY_                  0u
#define LNV_WL_SURFACE_DESTROY_                 0u
#define LNV_WL_SURFACE_ATTACH_                  1u
#define LNV_WL_SURFACE_DAMAGE_                  2u
#define LNV_WL_SURFACE_SET_INPUT_REGION_        5u
#define LNV_WL_SURFACE_COMMIT_                  6u
#define LNV_WL_SURFACE_SET_BUFFER_SCALE_        8u
#define LNV_WL_DATA_OFFER_ACCEPT_               0u
#define LNV_WL_DATA_OFFER_RECEIVE_              1u
#define LNV_WL_DATA_OFFER_DESTROY_              2u
#define LNV_WL_DATA_OFFER_FINISH_               3u
#define LNV_WL_DATA_OFFER_SET_ACTIONS_          4u
#define LNV_WL_DATA_SOURCE_OFFER_               0u
#define LNV_WL_DATA_SOURCE_DESTROY_             1u
#define LNV_WL_DATA_SOURCE_SET_ACTIONS_         2u
#define LNV_WL_DATA_DEVICE_START_DRAG_          0u
#define LNV_WL_DATA_DEVICE_SET_SELECTION_       1u
#define LNV_WL_DATA_DEVICE_RELEASE_             2u
#define LNV_WL_DATA_DEVICE_MGR_CREATE_SOURCE_   0u
#define LNV_WL_DATA_DEVICE_MGR_GET_DEVICE_      1u
#define LNV_WL_SEAT_GET_POINTER_                0u
#define LNV_WL_SEAT_GET_KEYBOARD_               1u
#define LNV_WL_SEAT_GET_TOUCH_                  2u
#define LNV_WL_SEAT_RELEASE_                    3u
#define LNV_WL_POINTER_RELEASE_                 1u
#define LNV_WL_KEYBOARD_RELEASE_                0u
#define LNV_WL_TOUCH_RELEASE_                   0u

#define LNV_WL_SEAT_CAP_POINTER_                1u
#define LNV_WL_SEAT_CAP_KEYBOARD_               2u
#define LNV_WL_SEAT_CAP_TOUCH_                  4u
#define LNV_WL_POINTER_BTN_PRESSED_             1u
#define LNV_WL_SHM_FORMAT_ARGB8888_             0u

#define LNV_WL_DND_ACTION_NONE_                 0u
#define LNV_WL_DND_ACTION_COPY_                 1u
#define LNV_WL_DND_ACTION_MOVE_                 2u
#define LNV_WL_DND_ACTION_ASK_                  4u

typedef struct LnvWlApi_ {
    struct wl_event_queue *(*display_create_queue)(struct wl_display *dpy);
    void (*event_queue_destroy)(struct wl_event_queue *q);
    int (*display_roundtrip_queue)(struct wl_display *dpy, struct wl_event_queue *q);
    int (*display_dispatch_pending)(struct wl_display *dpy);
    int (*display_dispatch_queue_pending)(struct wl_display *dpy, struct wl_event_queue *q);
    int (*display_flush)(struct wl_display *dpy);
    int (*display_get_fd)(struct wl_display *dpy);
    int (*display_get_error)(struct wl_display *dpy);
    int (*display_prepare_read)(struct wl_display *dpy);
    int (*display_prepare_read_queue)(struct wl_display *dpy, struct wl_event_queue *q);
    int (*display_read_events)(struct wl_display *dpy);
    void (*display_cancel_read)(struct wl_display *dpy);
    void *(*proxy_create_wrapper)(void *proxy);
    void (*proxy_wrapper_destroy)(void *proxy_wrapper);
    void (*proxy_set_queue)(struct wl_proxy *proxy, struct wl_event_queue *q);
    int (*proxy_add_listener)(struct wl_proxy *proxy, void (**impl)(void), void *data);
    uint32_t (*proxy_get_version)(struct wl_proxy *proxy);
    void (*proxy_destroy)(struct wl_proxy *proxy);
    void (*proxy_marshal)(struct wl_proxy *p, uint32_t opcode, ...);
    struct wl_proxy *(*proxy_marshal_constructor_versioned)(struct wl_proxy *proxy, uint32_t opcode,
                                                            const struct wl_interface *iface,
                                                            uint32_t version, ...);
    struct wl_proxy *(*proxy_marshal_flags)(struct wl_proxy *proxy, uint32_t opcode,
                                            const struct wl_interface *iface, uint32_t version,
                                            uint32_t flags, ...);
    const struct wl_interface *registry_iface;
    const struct wl_interface *seat_iface;
    const struct wl_interface *pointer_iface;
    const struct wl_interface *keyboard_iface;
    const struct wl_interface *touch_iface;
    const struct wl_interface *ddm_iface;
    const struct wl_interface *dd_iface;
    const struct wl_interface *ds_iface;
    const struct wl_interface *do_iface;
    const struct wl_interface *compositor_iface;
    const struct wl_interface *surface_iface;
    const struct wl_interface *region_iface;
    const struct wl_interface *shm_iface;
    const struct wl_interface *shm_pool_iface;
    const struct wl_interface *buffer_iface;
} LnvWlApi_;

typedef struct LnvWlDragState_ LnvWlDragState_;

/* Platform-thread-only ref-counted wl_data_offer wrapper shared by clipboard and incoming DnD. */
typedef struct LnvWlOffer_ {
    struct wl_data_offer *proxy;
    LnvWlDragState_ *st;
    LnvUnixTypeList_ types;
    uint32_t raw_mime_count;
    uint32_t source_actions;
    uint32_t dnd_action;
    bool has_source_actions;
    bool accepted_valid;
    bool finished;
    uint32_t ref_count;
    struct LnvWlOffer_ *next;
} LnvWlOffer_;

/* Optional drop-in listener hooks registered only when lnv_platform_set_drop_handler is active.
 * Always invoked on the platform thread from lnv_wayland_drag_pump_ (never inside Wayland listeners). */
typedef struct LnvWlDropHooks_ {
    void *user;
    void (*on_enter)(void *user, uint32_t serial, struct wl_surface *surface,
                     lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y, LnvWlOffer_ *offer, uint32_t session_gen);
    void (*on_motion)(void *user, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y);
    void (*on_leave)(void *user, bool during_drop);
    void (*on_drop)(void *user, lnv_wl_fixed_t_ x, lnv_wl_fixed_t_ y, int early_fd,
                    const char *early_wire_mime, bool saw_leave_after_drop);
} LnvWlDropHooks_;

/* Optional lazy-offer hooks registered only when clipboard_offer_wayland.c is linked/used. */
typedef struct LnvWlClipOfferHooks_ {
    bool (*has_offer)(const LnvPlatform *p);
    void (*on_clear)(LnvPlatform *p);
    uint32_t (*list_types)(const LnvPlatform *p, const char **out_names, uint32_t cap);
    bool (*provide_mime)(LnvPlatform *p, const char *mime, uint8_t **out_bytes, size_t *out_len);
} LnvWlClipOfferHooks_;

/* ---- Core helpers exported by drag_out_wayland.c -------------------------------------------- */
bool lnv_wl_is_wayland_driver_(void);
void *lnv_sdl_wayland_drag_state_(const LnvPlatform *p);
bool lnv_sdl_window_hdr_props_(void *sdl_window, float *out_sdr_white_level, float *out_hdr_headroom,
                               bool *out_hdr_enabled);

const LnvWlApi_ *lnv_wl_core_api_(const LnvWlDragState_ *st);
struct wl_display *lnv_wl_core_display_(const LnvWlDragState_ *st);
struct wl_event_queue *lnv_wl_core_sel_queue_(const LnvWlDragState_ *st);
struct wl_data_device_manager *lnv_wl_core_ddm_(const LnvWlDragState_ *st, uint32_t *out_ver);
struct wl_data_device *lnv_wl_core_ensure_dd_(LnvWlDragState_ *st);
bool lnv_wl_core_has_seat_and_ddm_(const LnvWlDragState_ *st);
bool lnv_wl_core_has_focus_serial_(const LnvWlDragState_ *st, uint32_t *out_serial);
bool lnv_wl_core_is_own_drag_active_(const LnvWlDragState_ *st);
LnvKeyMods lnv_wl_core_mods_(const LnvWlDragState_ *st);
LnvWlOffer_ *lnv_wl_core_sel_offer_(const LnvWlDragState_ *st);
void lnv_wl_core_forget_sel_offer_(LnvWlDragState_ *st);
void lnv_wl_core_set_drop_hooks_(LnvWlDragState_ *st, const LnvWlDropHooks_ *hooks);
void lnv_wl_core_set_keep_dd_(LnvWlDragState_ *st, uint32_t bit, bool on);
void lnv_wl_core_dispatch_default_nb_(LnvWlDragState_ *st);
bool lnv_wl_core_roundtrip_sel_(LnvWlDragState_ *st, struct wl_proxy *move_to_default);
int lnv_wl_core_add_listener_(const LnvWlApi_ *api, struct wl_proxy *proxy, const void *listener, void *data);
void lnv_wl_core_destroy_proxy_(const LnvWlApi_ *api, void *proxy, uint32_t destroy_opcode, uint32_t min_ver);
void lnv_wl_core_push_wake_(const LnvWlDragState_ *st);
void lnv_wl_core_enqueue_clip_send_(LnvWlDragState_ *st, int fd, uint8_t *malloc_bytes, size_t len);
bool lnv_wl_core_has_clip_sends_(const LnvWlDragState_ *st);
void lnv_wl_core_offer_ref_(LnvWlOffer_ *o);
void lnv_wl_core_offer_unref_(LnvWlOffer_ *o);
void lnv_wl_core_offer_destroy_proxy_(LnvWlOffer_ *o);
struct wl_data_source *lnv_wl_core_create_source_(LnvWlDragState_ *st);
void lnv_wl_core_adjust_pending_(LnvWlDragState_ *st, int32_t delta);
bool lnv_wl_core_make_recv_pipe_(int fds[2]);
void lnv_wl_core_dnd_set_accept_(LnvWlDragState_ *st, LnvWlOffer_ *offer, uint32_t serial,
                                 const char *wire_mime, uint32_t wl_acts, uint32_t wl_pref,
                                 bool own_session);
void lnv_wl_core_dnd_leave_hover_(LnvWlDragState_ *st, uint32_t session_gen);
void lnv_wl_core_dnd_finish_offer_(LnvWlDragState_ *st, LnvWlOffer_ *offer, bool accepted);
void lnv_wl_core_note_own_drop_(LnvWlDragState_ *st);
LnvResult lnv_wl_window_raise_(LnvPlatform *p, void *state, LnvPlatformWindow *w, const char *activation_token);
bool lnv_wl_has_compositor_(const void *state);
bool lnv_wl_has_alpha_modifier_(const void *state);
bool lnv_wl_has_color_manager_(const void *state);
LnvResult lnv_wl_window_set_click_through_(LnvPlatform *p, void *state, LnvPlatformWindow *w, bool enabled);
void lnv_wl_window_commit_(void *state, LnvPlatformWindow *w);

#define LNV_WL_KEEP_DD_CLIP_ (1u << 0)
#define LNV_WL_KEEP_DD_DROP_ (1u << 1)

/* ---- Native Wayland CLIPBOARD (clipboard_wayland.c) ----------------------------------------- */
LnvResult lnv_wl_clip_set_text_(LnvPlatform *p, const char *utf8);
LnvResult lnv_wl_clip_get_text_(LnvPlatform *p, LnvStrBuf *out);
LnvResult lnv_wl_clip_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count);
LnvResult lnv_wl_clip_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size);
bool lnv_wl_clip_has_format_(LnvPlatform *p, const char *mime_type);
LnvResult lnv_wl_clip_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count);
LnvResult lnv_wl_clip_clear_(LnvPlatform *p);
void lnv_wl_clip_pump_(LnvPlatform *p);
bool lnv_wl_clip_has_pending_(const LnvPlatform *p);
void lnv_wl_clip_destroy_(LnvPlatform *p);

/* Bridge used ONLY by clipboard_offer_wayland.c (never referenced by hello-ui). */
LnvResult lnv_wl_clip_install_offer_(LnvPlatform *p, const LnvWlClipOfferHooks_ *hooks,
                                     const char *const *mimes, uint32_t mime_count, const char *fn);
bool lnv_wl_clip_we_own_(const LnvPlatform *p);
LnvResult lnv_wl_clip_read_own_(LnvPlatform *p, const char *canon,
                                uint8_t **out_data, size_t *out_size, size_t *out_cap);
LnvResult lnv_wl_clip_list_own_(LnvPlatform *p, LnvUnixTypeList_ *out_list);

/* ---- Lazy Wayland clipboard & async read (clipboard_offer_wayland.c; zero-linked) ----------- */
LnvResult lnv_wl_clip_offer_put_(LnvPlatform *p, struct LnvClipOffer_ *o, const char *fn);
LnvResult lnv_wl_clip_aside_start_(LnvPlatform *p, struct LnvClipReads_ *reads, const struct LnvClipRead_ *read);
void lnv_wl_clip_aside_forget_(struct LnvClipReads_ *reads, uint64_t id);
void lnv_wl_clip_aside_take_(LnvPlatform *p, struct LnvClipReads_ *reads);
void lnv_wl_clip_aside_end_(struct LnvClipReads_ *reads);

/* ---- Wayland incoming DnD (drop_in_wayland.c; zero-linked) ---------------------------------- */
LnvResult lnv_wl_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name);

LNV_EXTERN_C_END

#endif /* __linux__ && !__ANDROID__ && LNV_PLATFORM_HAS_SDL3 */

#endif /* LUNIVECT_PLATFORM_WAYLAND_INTERNAL_H */
