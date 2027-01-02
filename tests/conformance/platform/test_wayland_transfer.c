/*
 * Conformance tests: Linux Wayland native CLIPBOARD & incoming DnD (RFC-0040 PR #7),
 * using an in-process libwayland-server.so.0 mini-compositor (real wl_seat, wl_keyboard,
 * wl_pointer, wl_data_device_manager v3, xdg_wm_base, strict protocol-error checker) and
 * a second independent libwayland-client.so.0 connection acting as another program.
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#include "platform_internal.h"
#include "drop_in.h"
#include "window_color_wayland.h"
#if defined(LNV_TEST_PLATFORM_GPU)
#  include "lunivect/gpu.h"
#endif

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_PLATFORM_SDL3)

#include <SDL3/SDL.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* ==== Minimal frozen Wayland server + client ABI (zero Wayland headers required) ============== */

struct wl_display;
struct wl_event_loop;
struct wl_client;
struct wl_global;
struct wl_resource;
struct wl_proxy;
struct wl_event_queue;
struct wl_registry;
struct wl_seat;
struct wl_data_device_manager;
struct wl_data_device;
struct wl_data_source;
struct wl_data_offer;
struct wl_surface;

typedef struct TWlArray {
    size_t size;
    size_t alloc;
    void *data;
} TWlArray;

typedef struct TWlMessage {
    const char *name;
    const char *signature;
    const struct TWlInterface **types;
} TWlMessage;

typedef struct TWlInterface {
    const char *name;
    int version;
    int method_count;
    const TWlMessage *methods;
    int event_count;
    const TWlMessage *events;
} TWlInterface;

typedef int32_t twl_fixed_t;

typedef struct TWlSrvApi {
    struct wl_display *(*display_create)(void);
    void (*display_destroy)(struct wl_display *dpy);
    int (*display_add_socket)(struct wl_display *dpy, const char *name);
    struct wl_event_loop *(*display_get_event_loop)(struct wl_display *dpy);
    void (*display_flush_clients)(struct wl_display *dpy);
    uint32_t (*display_next_serial)(struct wl_display *dpy);
    int (*event_loop_get_fd)(struct wl_event_loop *loop);
    int (*event_loop_dispatch)(struct wl_event_loop *loop, int timeout);
    struct wl_global *(*global_create)(struct wl_display *dpy, const TWlInterface *iface, int version,
                                       void *data, void (*bind)(struct wl_client *, void *, uint32_t, uint32_t));
    void (*global_destroy)(struct wl_global *g);
    struct wl_resource *(*resource_create)(struct wl_client *client, const TWlInterface *iface, int version, uint32_t id);
    void (*resource_set_implementation)(struct wl_resource *res, const void *impl, void *data,
                                        void (*destroy)(struct wl_resource *));
    void (*resource_destroy)(struct wl_resource *res);
    void (*resource_post_event)(struct wl_resource *res, uint32_t opcode, ...);
    void (*resource_post_error)(struct wl_resource *res, uint32_t code, const char *msg, ...);
    struct wl_client *(*resource_get_client)(struct wl_resource *res);
    void *(*resource_get_user_data)(struct wl_resource *res);
    int (*resource_get_version)(struct wl_resource *res);
    uint32_t (*resource_get_id)(struct wl_resource *res);

    const TWlInterface *compositor_iface;
    const TWlInterface *surface_iface;
    const TWlInterface *region_iface;
    const TWlInterface *callback_iface;
    const TWlInterface *shm_iface;
    const TWlInterface *shm_pool_iface;
    const TWlInterface *buffer_iface;
    const TWlInterface *output_iface;
    const TWlInterface *seat_iface;
    const TWlInterface *pointer_iface;
    const TWlInterface *keyboard_iface;
    const TWlInterface *touch_iface;
    const TWlInterface *ddm_iface;
    const TWlInterface *dd_iface;
    const TWlInterface *ds_iface;
    const TWlInterface *do_iface;
} TWlSrvApi;

typedef struct TWlCliApi {
    struct wl_display *(*display_connect)(const char *name);
    void (*display_disconnect)(struct wl_display *dpy);
    int (*display_roundtrip)(struct wl_display *dpy);
    int (*display_dispatch_pending)(struct wl_display *dpy);
    int (*display_flush)(struct wl_display *dpy);
    int (*display_get_fd)(struct wl_display *dpy);
    int (*display_prepare_read)(struct wl_display *dpy);
    int (*display_read_events)(struct wl_display *dpy);
    void (*display_cancel_read)(struct wl_display *dpy);
    int (*proxy_add_listener)(struct wl_proxy *p, void (**impl)(void), void *data);
    void (*proxy_destroy)(struct wl_proxy *p);
    uint32_t (*proxy_get_version)(struct wl_proxy *p);
    void (*proxy_marshal)(struct wl_proxy *p, uint32_t opcode, ...);
    struct wl_proxy *(*proxy_marshal_constructor_versioned)(struct wl_proxy *p, uint32_t opcode,
                                                            const TWlInterface *iface, uint32_t ver, ...);
    const TWlInterface *registry_iface;
    const TWlInterface *seat_iface;
    const TWlInterface *ddm_iface;
    const TWlInterface *dd_iface;
    const TWlInterface *ds_iface;
    const TWlInterface *do_iface;
} TWlCliApi;

/* A full pipe wakes the other side as well: nothing to do about a failed write. */
static void twl_wake_(int fd)
{
    const char b = 1;
    ssize_t n = write(fd, &b, 1u);
    LNV_UNUSED(n);
}

static bool twl_sym_(void *lib, const char *name, void *out)
{
    void *s = dlsym(lib, name);
    if (s == NULL) return false;
    memcpy(out, &s, sizeof(s));
    return true;
}

static bool twl_load_srv_api_(TWlSrvApi *a)
{
    void *lib = dlopen("libwayland-server.so.0", RTLD_LAZY | RTLD_LOCAL);
    memset(a, 0, sizeof(*a));
    if (lib == NULL) return false;
    return twl_sym_(lib, "wl_display_create", &a->display_create) &&
           twl_sym_(lib, "wl_display_destroy", &a->display_destroy) &&
           twl_sym_(lib, "wl_display_add_socket", &a->display_add_socket) &&
           twl_sym_(lib, "wl_display_get_event_loop", &a->display_get_event_loop) &&
           twl_sym_(lib, "wl_display_flush_clients", &a->display_flush_clients) &&
           twl_sym_(lib, "wl_display_next_serial", &a->display_next_serial) &&
           twl_sym_(lib, "wl_event_loop_get_fd", &a->event_loop_get_fd) &&
           twl_sym_(lib, "wl_event_loop_dispatch", &a->event_loop_dispatch) &&
           twl_sym_(lib, "wl_global_create", &a->global_create) &&
           twl_sym_(lib, "wl_global_destroy", &a->global_destroy) &&
           twl_sym_(lib, "wl_resource_create", &a->resource_create) &&
           twl_sym_(lib, "wl_resource_set_implementation", &a->resource_set_implementation) &&
           twl_sym_(lib, "wl_resource_destroy", &a->resource_destroy) &&
           twl_sym_(lib, "wl_resource_post_event", &a->resource_post_event) &&
           twl_sym_(lib, "wl_resource_post_error", &a->resource_post_error) &&
           twl_sym_(lib, "wl_resource_get_client", &a->resource_get_client) &&
           twl_sym_(lib, "wl_resource_get_user_data", &a->resource_get_user_data) &&
           twl_sym_(lib, "wl_resource_get_version", &a->resource_get_version) &&
           twl_sym_(lib, "wl_resource_get_id", &a->resource_get_id) &&
           twl_sym_(lib, "wl_compositor_interface", &a->compositor_iface) &&
           twl_sym_(lib, "wl_surface_interface", &a->surface_iface) &&
           twl_sym_(lib, "wl_region_interface", &a->region_iface) &&
           twl_sym_(lib, "wl_callback_interface", &a->callback_iface) &&
           twl_sym_(lib, "wl_shm_interface", &a->shm_iface) &&
           twl_sym_(lib, "wl_shm_pool_interface", &a->shm_pool_iface) &&
           twl_sym_(lib, "wl_buffer_interface", &a->buffer_iface) &&
           twl_sym_(lib, "wl_output_interface", &a->output_iface) &&
           twl_sym_(lib, "wl_seat_interface", &a->seat_iface) &&
           twl_sym_(lib, "wl_pointer_interface", &a->pointer_iface) &&
           twl_sym_(lib, "wl_keyboard_interface", &a->keyboard_iface) &&
           twl_sym_(lib, "wl_touch_interface", &a->touch_iface) &&
           twl_sym_(lib, "wl_data_device_manager_interface", &a->ddm_iface) &&
           twl_sym_(lib, "wl_data_device_interface", &a->dd_iface) &&
           twl_sym_(lib, "wl_data_source_interface", &a->ds_iface) &&
           twl_sym_(lib, "wl_data_offer_interface", &a->do_iface);
}

static bool twl_load_cli_api_(TWlCliApi *a)
{
    void *lib = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL);
    memset(a, 0, sizeof(*a));
    if (lib == NULL) return false;
    return twl_sym_(lib, "wl_display_connect", &a->display_connect) &&
           twl_sym_(lib, "wl_display_disconnect", &a->display_disconnect) &&
           twl_sym_(lib, "wl_display_roundtrip", &a->display_roundtrip) &&
           twl_sym_(lib, "wl_display_dispatch_pending", &a->display_dispatch_pending) &&
           twl_sym_(lib, "wl_display_flush", &a->display_flush) &&
           twl_sym_(lib, "wl_display_get_fd", &a->display_get_fd) &&
           twl_sym_(lib, "wl_display_prepare_read", &a->display_prepare_read) &&
           twl_sym_(lib, "wl_display_read_events", &a->display_read_events) &&
           twl_sym_(lib, "wl_display_cancel_read", &a->display_cancel_read) &&
           twl_sym_(lib, "wl_proxy_add_listener", &a->proxy_add_listener) &&
           twl_sym_(lib, "wl_proxy_destroy", &a->proxy_destroy) &&
           twl_sym_(lib, "wl_proxy_get_version", &a->proxy_get_version) &&
           twl_sym_(lib, "wl_proxy_marshal", &a->proxy_marshal) &&
           twl_sym_(lib, "wl_proxy_marshal_constructor_versioned", &a->proxy_marshal_constructor_versioned) &&
           twl_sym_(lib, "wl_registry_interface", &a->registry_iface) &&
           twl_sym_(lib, "wl_seat_interface", &a->seat_iface) &&
           twl_sym_(lib, "wl_data_device_manager_interface", &a->ddm_iface) &&
           twl_sym_(lib, "wl_data_device_interface", &a->dd_iface) &&
           twl_sym_(lib, "wl_data_source_interface", &a->ds_iface) &&
           twl_sym_(lib, "wl_data_offer_interface", &a->do_iface);
}

/* ---- Minimal xdg-shell v2 protocol interfaces (enough for SDL3 window creation) --------------- */

static const TWlInterface twl_xdg_positioner_iface_;
static const TWlInterface twl_xdg_surface_iface_;
static const TWlInterface twl_xdg_toplevel_iface_;
static const TWlInterface twl_xdg_popup_iface_;
static const TWlInterface *twl_null_types_[6] = {NULL, NULL, NULL, NULL, NULL, NULL};
static const TWlInterface *twl_xdg_create_pos_types_[1] = {&twl_xdg_positioner_iface_};
static const TWlInterface *twl_xdg_get_surf_types_[2] = {&twl_xdg_surface_iface_, NULL};
static const TWlInterface *twl_xdg_get_top_types_[1] = {&twl_xdg_toplevel_iface_};
static const TWlInterface *twl_xdg_get_pop_types_[3] = {&twl_xdg_popup_iface_, &twl_xdg_surface_iface_, &twl_xdg_positioner_iface_};
static const TWlInterface *twl_xdg_set_parent_types_[1] = {&twl_xdg_toplevel_iface_};

static const TWlMessage twl_xdg_wm_base_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"create_positioner", "n", twl_xdg_create_pos_types_},
    {"get_xdg_surface", "no", twl_xdg_get_surf_types_},
    {"pong", "u", twl_null_types_},
};
static const TWlMessage twl_xdg_wm_base_evs_[] = {
    {"ping", "u", twl_null_types_},
};
static const TWlInterface twl_xdg_wm_base_iface_ = {
    "xdg_wm_base", 2, 4, twl_xdg_wm_base_reqs_, 1, twl_xdg_wm_base_evs_
};

static const TWlMessage twl_xdg_pos_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"set_size", "ii", twl_null_types_},
    {"set_anchor_rect", "iiii", twl_null_types_},
    {"set_anchor", "u", twl_null_types_},
    {"set_gravity", "u", twl_null_types_},
    {"set_constraint_adjustment", "u", twl_null_types_},
    {"set_offset", "ii", twl_null_types_},
};
static const TWlInterface twl_xdg_positioner_iface_ = {
    "xdg_positioner", 2, 7, twl_xdg_pos_reqs_, 0, NULL
};

static const TWlMessage twl_xdg_surf_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"get_toplevel", "n", twl_xdg_get_top_types_},
    {"get_popup", "n?oo", twl_xdg_get_pop_types_},
    {"set_window_geometry", "iiii", twl_null_types_},
    {"ack_configure", "u", twl_null_types_},
};
static const TWlMessage twl_xdg_surf_evs_[] = {
    {"configure", "u", twl_null_types_},
};
static const TWlInterface twl_xdg_surface_iface_ = {
    "xdg_surface", 2, 5, twl_xdg_surf_reqs_, 1, twl_xdg_surf_evs_
};

static const TWlMessage twl_xdg_top_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"set_parent", "?o", twl_xdg_set_parent_types_},
    {"set_title", "s", twl_null_types_},
    {"set_app_id", "s", twl_null_types_},
    {"show_window_menu", "ouii", twl_null_types_},
    {"move", "ou", twl_null_types_},
    {"resize", "ouu", twl_null_types_},
    {"set_max_size", "ii", twl_null_types_},
    {"set_min_size", "ii", twl_null_types_},
    {"set_maximized", "", twl_null_types_},
    {"unset_maximized", "", twl_null_types_},
    {"set_fullscreen", "?o", twl_null_types_},
    {"unset_fullscreen", "", twl_null_types_},
    {"set_minimized", "", twl_null_types_},
};
static const TWlMessage twl_xdg_top_evs_[] = {
    {"configure", "iia", twl_null_types_},
    {"close", "", twl_null_types_},
};
static const TWlInterface twl_xdg_toplevel_iface_ = {
    "xdg_toplevel", 2, 14, twl_xdg_top_reqs_, 2, twl_xdg_top_evs_
};

static const TWlMessage twl_xdg_pop_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"grab", "ou", twl_null_types_},
};
static const TWlMessage twl_xdg_pop_evs_[] = {
    {"configure", "iiii", twl_null_types_},
    {"popup_done", "", twl_null_types_},
};
static const TWlInterface twl_xdg_popup_iface_ = {
    "xdg_popup", 2, 2, twl_xdg_pop_reqs_, 2, twl_xdg_pop_evs_
};

/* ==== In-process Wayland mini-compositor ====================================================== */

#define TWL_MAX_RES_ 64
#define TWL_MAX_MIMES_ 384

typedef struct TWlSrvSource {
    struct wl_resource *res;
    struct wl_client *client;
    uint32_t actions;
    uint32_t mime_count;
    char *mimes[TWL_MAX_MIMES_];
    bool alive;
} TWlSrvSource;

typedef struct TWlSrvOffer {
    struct wl_resource *res;
    struct wl_resource *dd_res;
    TWlSrvSource *source;     /* NULL if source vanished */
    bool is_dnd;
    bool accepted_valid;
    bool finished;
    bool destroyed;
    uint32_t chosen_actions;
    uint32_t pref_action;
    uint32_t negotiated_action;
    char accepted_mime[160];
} TWlSrvOffer;

typedef struct TWlSrvSurf {
    struct wl_resource *surf_res;
    struct wl_resource *xdg_surf_res;
    struct wl_resource *xdg_top_res;
    bool configured;
    /* Overlay state tracked on commit (RFC-0030 §4.2 Linux · Wayland). */
    bool pending_opaque_nonempty;
    bool committed_opaque_nonempty;
    uint32_t opaque_set_calls;
    bool pending_input_empty;
    bool pending_input_is_null;
    bool committed_input_empty;
    bool committed_input_is_null;
    uint32_t input_set_calls;
    struct wl_resource *alpha_mod_res;
    uint32_t pending_alpha_mult;
    uint32_t committed_alpha_mult;
    bool pending_alpha_dirty;
    uint32_t alpha_committed_calls;
    /* wp_viewporter & wp_fractional_scale_v1 (T5-REF-13) */
    struct wl_resource *viewport_res;
    struct wl_resource *frac_scale_res;
    int32_t viewport_dst_w;
    int32_t viewport_dst_h;
    /* wl_shm pixel capture on commit (KI-1106 Wayland transparent swapchain readback) */
    struct wl_resource *pending_buf_res;
    bool committed_has_buf;
    uint32_t committed_buf_fmt;
    int32_t committed_buf_w;
    int32_t committed_buf_h;
    uint32_t committed_px_center;
    uint32_t buf_commit_calls;
} TWlSrvSurf;

typedef struct TWlSrvShmPool {
    struct wl_resource *res;
    int fd;
    int32_t size;
} TWlSrvShmPool;

typedef struct TWlSrvShmBuf {
    struct wl_resource *res;
    struct wl_resource *pool_res;
    int32_t offset;
    int32_t width;
    int32_t height;
    int32_t stride;
    uint32_t format;
} TWlSrvShmBuf;

typedef struct TWlSrvRegion {
    struct wl_resource *res;
    uint32_t nonempty_rects;
} TWlSrvRegion;

typedef enum TWlDndMode {
    TWL_DND_MODE_ALL_OLDEST_FIRST = 0,
    TWL_DND_MODE_LATEST_ONLY = 1,               /* GNOME / Weston */
    TWL_DND_MODE_ALL_NEWEST_FIRST_CANCEL = 2,   /* wlroots / sway */
    TWL_DND_MODE_ALL_OLDEST_FIRST_FINISH_FREE = 3 /* KDE */
} TWlDndMode;

typedef enum TWlSrvCmdKind {
    TWL_CMD_NONE = 0,
    TWL_CMD_FOCUS_SURFACE,
    TWL_CMD_UNFOCUS,
    TWL_CMD_SEND_KEY,
    TWL_CMD_POINTER_PRESS,
    TWL_CMD_DND_ENTER,
    TWL_CMD_DND_MOTION,
    TWL_CMD_DND_SET_ACTION,
    TWL_CMD_DND_MOD_ACTION,
    TWL_CMD_DND_DROP,
    TWL_CMD_DND_DROP_DEAD_SOURCE,
    TWL_CMD_DND_LEAVE,
    TWL_CMD_DND_LATE_AFTER_FINISH,
    TWL_CMD_CLEAR_SELECTION_OFFER,
    TWL_CMD_FINISH_OUTGOING_DRAG,
    TWL_CMD_RESIZE_CONFIGURE,
    TWL_CMD_DRAG_SEND_MIME,
    TWL_CMD_DRAG_ACTION_AND_DROP,
    TWL_CMD_DRAG_OWN_ENTER,
    TWL_CMD_FRACTIONAL_SCALE,
    TWL_CMD_POINTER_MOTION
} TWlSrvCmdKind;

typedef struct TWlSrvCmd {
    TWlSrvCmdKind kind;
    int32_t x, y;
    uint32_t actions;
    uint32_t action;
    uint32_t dnd_source_idx;
    char mime[128];
} TWlSrvCmd;

typedef struct TWlSrv {
    TWlSrvApi api;
    struct wl_display *dpy;
    char sock_name[128];
    char runtime_dir[256];
    bool no_seat;
    pthread_t th;
    LnvAtomicU32 running;
    int wake_pipe[2];
    pthread_mutex_t mu;
    pthread_cond_t cv;

    struct wl_resource *dds[TWL_MAX_RES_];
    uint32_t dd_count;
    struct wl_resource *kbds[TWL_MAX_RES_];
    uint32_t kbd_count;
    struct wl_resource *ptrs[TWL_MAX_RES_];
    uint32_t ptr_count;
    TWlSrvSurf surfs[TWL_MAX_RES_];
    uint32_t surf_count;
    TWlSrvRegion regions[TWL_MAX_RES_ * 2];
    TWlSrvShmPool shm_pools[32];
    TWlSrvShmBuf shm_bufs[64];

    TWlSrvSource *sources[TWL_MAX_RES_];
    uint32_t source_count;
    TWlSrvSource *sel_source;
    TWlSrvSource *active_drag_source;

    TWlSrvOffer *offers[TWL_MAX_RES_ * 4];
    uint32_t offer_count;
    TWlSrvOffer *active_dnd_offers[TWL_MAX_RES_];
    uint32_t active_dnd_count;
    TWlDndMode dnd_mode;
    bool dnd_dropped;

    struct wl_client *focused_client;
    struct wl_resource *focused_surface;
    struct wl_resource *pointer_surface;    /* where the pointer has entered; SDL counts, so no leave without an enter */
    bool pointer_down;
    uint32_t valid_serials[32];
    uint32_t valid_serial_count;
    bool reject_next_selection;
    bool allow_peer_set_selection_any_serial;
    struct wl_client *peer_client;

    /* Regression #5 probe: compositor injects wl_data_source.send during set_selection roundtrip. */
    bool probe_send_on_set_selection;
    char probe_send_mime[128];
    int probe_send_read_fd;

    /* Outgoing drag probe pipe read end (for TSan test). */
    int drag_send_read_fd;

    /* Diagnostics observed by tests */
    uint32_t protocol_errors;
    uint32_t set_selection_calls;
    uint32_t set_selection_rejected;
    uint32_t dnd_accept_count;
    uint32_t dnd_set_actions_count;
    uint32_t dnd_force_action;
    char last_dnd_accept_mime[160];
    uint32_t last_dnd_actions;
    uint32_t last_dnd_pref;
    uint32_t dnd_finish_count;
    uint32_t dnd_drop_sent;
    uint32_t start_drag_calls;
    /* xdg_activation_v1 diagnostics */
    bool advertise_activation;
    uint32_t act_token_requests;
    char last_act_app_id[160];
    uint32_t act_activate_calls;
    char last_act_token[280];
    struct wl_resource *last_act_surface;
    /* wp_alpha_modifier_v1 diagnostics (RFC-0030 §4.2) */
    bool advertise_alpha_modifier;
    uint32_t alpha_get_surface_calls;
    uint32_t alpha_set_mult_calls;
    uint32_t last_alpha_mult;
    /* wp_viewporter + wp_fractional_scale_manager_v1 diagnostics (T5-REF-13) */
    bool advertise_fractional_scale;
    uint32_t frac_get_calls;
    uint32_t viewport_get_calls;

    /* Pending command from test thread */
    TWlSrvCmd cmd;
    bool cmd_pending;
} TWlSrv;

static TWlSrv *g_twl_srv_ = NULL;

static void twl_srv_note_serial_(TWlSrv *s, uint32_t serial)
{
    if (s->valid_serial_count < 32u) {
        s->valid_serials[s->valid_serial_count++] = serial;
    } else {
        memmove(&s->valid_serials[0], &s->valid_serials[1], 31u * sizeof(uint32_t));
        s->valid_serials[31] = serial;
    }
}

static bool twl_srv_is_serial_valid_(const TWlSrv *s, uint32_t serial)
{
    uint32_t i;
    for (i = 0u; i < s->valid_serial_count; ++i) {
        if (s->valid_serials[i] == serial) return true;
    }
    return false;
}

static void twl_srv_post_proto_err_(TWlSrv *s, struct wl_resource *res, uint32_t code, const char *msg)
{
    s->protocol_errors++;
    s->api.resource_post_error(res, code, "%s", msg);
}

/* ---- wl_data_offer server implementation (with strict protocol-error validation) ------------- */

static void twl_srv_do_destroy_cb_(struct wl_resource *res)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvOffer *o = (TWlSrvOffer *)s->api.resource_get_user_data(res);
    if (o != NULL) {
        o->destroyed = true;
        o->res = NULL;
        if (o->is_dnd && !o->finished && o->source != NULL && o->source->alive && o->source->res != NULL) {
            if (s->dnd_mode == TWL_DND_MODE_ALL_NEWEST_FIRST_CANCEL) {
                /* wlroots/sway: destroying a DnD offer without finish cancels the drag source. */
                TWlSrvSource *src = o->source;
                uint32_t i;
                src->alive = false;
                s->api.resource_post_event(src->res, 2u /* cancelled */);
                for (i = 0u; i < s->offer_count; ++i) {
                    if (s->offers[i] != NULL && s->offers[i]->source == src) s->offers[i]->source = NULL;
                }
                for (i = 0u; i < s->active_dnd_count; ++i) {
                    TWlSrvOffer *ao = s->active_dnd_offers[i];
                    if (ao != NULL && ao != o && ao->dd_res != NULL && !ao->destroyed) {
                        s->api.resource_post_event(ao->dd_res, 2u /* leave */);
                    }
                }
                s->api.display_flush_clients(s->dpy);
            } else if (s->dnd_mode == TWL_DND_MODE_ALL_OLDEST_FIRST_FINISH_FREE && s->dnd_dropped) {
                /* KDE: destroying an offer after drop notifies source with dnd_finished -> peer frees source. */
                s->api.resource_post_event(o->source->res, 4u /* dnd_finished */);
                s->api.display_flush_clients(s->dpy);
            }
        }
    }
}

static void twl_srv_do_accept_(struct wl_client *c, struct wl_resource *res, uint32_t serial, const char *mime)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvOffer *o = (TWlSrvOffer *)s->api.resource_get_user_data(res);
    (void)c; (void)serial;
    if (o == NULL) return;
    if (o->finished) {
        twl_srv_post_proto_err_(s, res, 3u, "accept after finish");
        return;
    }
    o->accepted_valid = (mime != NULL);
    o->accepted_mime[0] = '\0';
    if (mime != NULL) {
        size_t l = strlen(mime);
        if (l >= sizeof(o->accepted_mime)) l = sizeof(o->accepted_mime) - 1u;
        memcpy(o->accepted_mime, mime, l);
        o->accepted_mime[l] = '\0';
    }
    if (o->is_dnd) {
        s->dnd_accept_count++;
        memcpy(s->last_dnd_accept_mime, o->accepted_mime, sizeof(s->last_dnd_accept_mime));
    }
    if (o->source != NULL && o->source->alive && o->source->res != NULL) {
        s->api.resource_post_event(o->source->res, 0u /* target */, mime);
    }
}

static void twl_srv_do_receive_(struct wl_client *c, struct wl_resource *res, const char *mime, int32_t fd)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvOffer *o = (TWlSrvOffer *)s->api.resource_get_user_data(res);
    (void)c;
    if (o == NULL) { close(fd); return; }
    if (o->finished) {
        close(fd);
        twl_srv_post_proto_err_(s, res, 3u, "receive after finish");
        return;
    }
    if (o->source != NULL && o->source->alive && o->source->res != NULL && mime != NULL) {
        s->api.resource_post_event(o->source->res, 1u /* send */, mime, fd);
        s->api.display_flush_clients(s->dpy);
    }
    close(fd);
}

static void twl_srv_do_destroy_(struct wl_client *c, struct wl_resource *res)
{
    (void)c;
    g_twl_srv_->api.resource_destroy(res);
}

static void twl_srv_do_finish_(struct wl_client *c, struct wl_resource *res)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvOffer *o = (TWlSrvOffer *)s->api.resource_get_user_data(res);
    (void)c;
    if (o == NULL) return;
    if (o->finished || !o->is_dnd || !o->accepted_valid || o->negotiated_action == 0u) {
        twl_srv_post_proto_err_(s, res, 0u /* INVALID_FINISH */, "invalid wl_data_offer.finish");
        return;
    }
    o->finished = true;
    s->dnd_finish_count++;
    if (o->source != NULL && o->source->alive && o->source->res != NULL) {
        s->api.resource_post_event(o->source->res, 4u /* dnd_finished */);
    }
}

static void twl_srv_do_set_actions_(struct wl_client *c, struct wl_resource *res,
                                    uint32_t dnd_actions, uint32_t preferred_action)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvOffer *o = (TWlSrvOffer *)s->api.resource_get_user_data(res);
    uint32_t src_acts, common, chosen = 0u;
    (void)c;
    if (o == NULL) return;
    if (o->finished) {
        twl_srv_post_proto_err_(s, res, 3u, "set_actions after finish");
        return;
    }
    o->chosen_actions = dnd_actions;
    o->pref_action = preferred_action;
    if (o->is_dnd) {
        s->dnd_set_actions_count++;
        s->last_dnd_actions = dnd_actions;
        s->last_dnd_pref = preferred_action;
    }
    src_acts = (o->source != NULL && o->source->actions != 0u) ? o->source->actions : 1u;
    common = dnd_actions & src_acts;
    if (s->dnd_force_action != 0u && (common & s->dnd_force_action) != 0u) chosen = s->dnd_force_action;
    else if ((common & preferred_action) != 0u) chosen = preferred_action;
    else if ((common & 1u) != 0u) chosen = 1u;
    else if ((common & 2u) != 0u) chosen = 2u;
    o->negotiated_action = chosen;
    if (s->api.resource_get_version(res) >= 3) {
        s->api.resource_post_event(res, 2u /* action */, chosen);
    }
    if (o->source != NULL && o->source->alive && o->source->res != NULL &&
        s->api.resource_get_version(o->source->res) >= 3) {
        s->api.resource_post_event(o->source->res, 5u /* action */, chosen);
    }
}

typedef struct TWlSrvDoImpl {
    void (*accept)(struct wl_client *, struct wl_resource *, uint32_t, const char *);
    void (*receive)(struct wl_client *, struct wl_resource *, const char *, int32_t);
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*finish)(struct wl_client *, struct wl_resource *);
    void (*set_actions)(struct wl_client *, struct wl_resource *, uint32_t, uint32_t);
} TWlSrvDoImpl;

static const TWlSrvDoImpl twl_srv_do_impl_ = {
    twl_srv_do_accept_, twl_srv_do_receive_, twl_srv_do_destroy_, twl_srv_do_finish_, twl_srv_do_set_actions_
};

static TWlSrvOffer *twl_srv_create_offer_for_dd_(TWlSrv *s, struct wl_resource *dd_res,
                                                 TWlSrvSource *src, bool is_dnd)
{
    struct wl_client *client = s->api.resource_get_client(dd_res);
    int ver = s->api.resource_get_version(dd_res);
    struct wl_resource *ores;
    TWlSrvOffer *o;
    uint32_t i;
    if (s->offer_count >= TWL_MAX_RES_ * 4u) return NULL;
    o = (TWlSrvOffer *)calloc(1u, sizeof(TWlSrvOffer));
    if (o == NULL) return NULL;
    ores = s->api.resource_create(client, s->api.do_iface, ver, 0u);
    if (ores == NULL) { free(o); return NULL; }
    o->res = ores;
    o->dd_res = dd_res;
    o->source = src;
    o->is_dnd = is_dnd;
    s->api.resource_set_implementation(ores, &twl_srv_do_impl_, o, twl_srv_do_destroy_cb_);
    s->offers[s->offer_count++] = o;
    s->api.resource_post_event(dd_res, 0u /* data_offer */, ores);
    if (src != NULL) {
        for (i = 0u; i < src->mime_count; ++i) {
            s->api.resource_post_event(ores, 0u /* offer */, src->mimes[i]);
        }
        if (is_dnd && ver >= 3) {
            s->api.resource_post_event(ores, 1u /* source_actions */, src->actions != 0u ? src->actions : 1u);
        }
    }
    return o;
}

static void twl_srv_broadcast_selection_to_client_(TWlSrv *s, struct wl_client *target_client)
{
    uint32_t i;
    for (i = 0u; i < s->dd_count; ++i) {
        struct wl_resource *dd = s->dds[i];
        if (dd == NULL) continue;
        if (target_client != NULL && s->api.resource_get_client(dd) != target_client) continue;
        if (s->sel_source != NULL && s->sel_source->alive) {
            TWlSrvOffer *o = twl_srv_create_offer_for_dd_(s, dd, s->sel_source, false);
            if (o != NULL) s->api.resource_post_event(dd, 5u /* selection */, o->res);
        } else {
            s->api.resource_post_event(dd, 5u /* selection */, NULL);
        }
    }
}

/* ---- wl_data_source / wl_data_device / wl_data_device_manager -------------------------------- */

static void twl_srv_ds_destroy_cb_(struct wl_resource *res)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvSource *src = (TWlSrvSource *)s->api.resource_get_user_data(res);
    uint32_t i;
    if (src == NULL) return;
    src->alive = false;
    src->res = NULL;
    if (s->active_drag_source == src) s->active_drag_source = NULL;
    if (s->sel_source == src) {
        s->sel_source = NULL;
        twl_srv_broadcast_selection_to_client_(s, NULL);
    }
    for (i = 0u; i < s->offer_count; ++i) {
        if (s->offers[i] != NULL && s->offers[i]->source == src) s->offers[i]->source = NULL;
    }
}

static void twl_srv_ds_offer_(struct wl_client *c, struct wl_resource *res, const char *mime)
{
    TWlSrvSource *src = (TWlSrvSource *)g_twl_srv_->api.resource_get_user_data(res);
    (void)c;
    if (src == NULL || mime == NULL || src->mime_count >= TWL_MAX_MIMES_) return;
    src->mimes[src->mime_count] = strdup(mime);
    if (src->mimes[src->mime_count] != NULL) src->mime_count++;
}

static void twl_srv_ds_destroy_(struct wl_client *c, struct wl_resource *res)
{
    (void)c;
    g_twl_srv_->api.resource_destroy(res);
}

static void twl_srv_ds_set_actions_(struct wl_client *c, struct wl_resource *res, uint32_t actions)
{
    TWlSrvSource *src = (TWlSrvSource *)g_twl_srv_->api.resource_get_user_data(res);
    (void)c;
    if (src != NULL) src->actions = actions;
}

typedef struct TWlSrvDsImpl {
    void (*offer)(struct wl_client *, struct wl_resource *, const char *);
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*set_actions)(struct wl_client *, struct wl_resource *, uint32_t);
} TWlSrvDsImpl;

static const TWlSrvDsImpl twl_srv_ds_impl_ = {
    twl_srv_ds_offer_, twl_srv_ds_destroy_, twl_srv_ds_set_actions_
};

static void twl_srv_dd_destroy_cb_(struct wl_resource *res)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    for (i = 0u; i < s->dd_count; ++i) {
        if (s->dds[i] == res) s->dds[i] = NULL;
    }
}

static void twl_srv_dd_start_drag_(struct wl_client *c, struct wl_resource *res,
                                   struct wl_resource *src_res, struct wl_resource *origin,
                                   struct wl_resource *icon, uint32_t serial)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvSource *src = (src_res != NULL) ? (TWlSrvSource *)s->api.resource_get_user_data(src_res) : NULL;
    (void)c; (void)res; (void)origin; (void)icon; (void)serial;
    s->start_drag_calls++;
    s->active_drag_source = src;
    if (src != NULL && src->alive && src->res != NULL) {
        s->api.resource_post_event(src->res, 0u /* target */, "text/plain");
        if (s->api.resource_get_version(src->res) >= 3) {
            s->api.resource_post_event(src->res, 5u /* action */, 1u /* COPY */);
        }
        s->api.display_flush_clients(s->dpy);
    }
}

static void twl_srv_dd_set_selection_(struct wl_client *c, struct wl_resource *res,
                                      struct wl_resource *src_res, uint32_t serial)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvSource *src = (src_res != NULL) ? (TWlSrvSource *)s->api.resource_get_user_data(src_res) : NULL;
    bool is_peer = (s->peer_client != NULL && c == s->peer_client);
    (void)res;
    s->set_selection_calls++;

    if (!is_peer || !s->allow_peer_set_selection_any_serial) {
        bool reject = s->reject_next_selection || s->focused_client != c || !twl_srv_is_serial_valid_(s, serial);
        if (s->reject_next_selection) s->reject_next_selection = false;
        if (reject) {
            s->set_selection_rejected++;
            if (src_res != NULL) s->api.resource_post_event(src_res, 2u /* cancelled */);
            return;
        }
    }

    if (s->sel_source != NULL && s->sel_source != src && s->sel_source->alive && s->sel_source->res != NULL) {
        s->api.resource_post_event(s->sel_source->res, 2u /* cancelled */);
    }
    s->sel_source = src;
    twl_srv_broadcast_selection_to_client_(s, NULL);
    if (!is_peer && src_res != NULL && s->probe_send_on_set_selection) {
        int fds[2];
        s->probe_send_on_set_selection = false;
        if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0) {
            if (s->probe_send_read_fd >= 0) close(s->probe_send_read_fd);
            s->probe_send_read_fd = fds[0];
            s->api.resource_post_event(src_res, 1u /* send */,
                                       s->probe_send_mime[0] != '\0' ? s->probe_send_mime : "text/plain",
                                       fds[1]);
            close(fds[1]);
        }
    }
}

static void twl_srv_dd_release_(struct wl_client *c, struct wl_resource *res)
{
    (void)c;
    g_twl_srv_->api.resource_destroy(res);
}

typedef struct TWlSrvDdImpl {
    void (*start_drag)(struct wl_client *, struct wl_resource *, struct wl_resource *, struct wl_resource *, struct wl_resource *, uint32_t);
    void (*set_selection)(struct wl_client *, struct wl_resource *, struct wl_resource *, uint32_t);
    void (*release)(struct wl_client *, struct wl_resource *);
} TWlSrvDdImpl;

static const TWlSrvDdImpl twl_srv_dd_impl_ = {
    twl_srv_dd_start_drag_, twl_srv_dd_set_selection_, twl_srv_dd_release_
};

static void twl_srv_ddm_create_source_(struct wl_client *c, struct wl_resource *res, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvSource *src;
    struct wl_resource *sr;
    if (s->source_count >= TWL_MAX_RES_) return;
    src = (TWlSrvSource *)calloc(1u, sizeof(TWlSrvSource));
    if (src == NULL) return;
    sr = s->api.resource_create(c, s->api.ds_iface, s->api.resource_get_version(res), id);
    if (sr == NULL) { free(src); return; }
    src->res = sr;
    src->client = c;
    src->alive = true;
    s->api.resource_set_implementation(sr, &twl_srv_ds_impl_, src, twl_srv_ds_destroy_cb_);
    s->sources[s->source_count++] = src;
}

static void twl_srv_ddm_get_dd_(struct wl_client *c, struct wl_resource *res, uint32_t id, struct wl_resource *seat)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *dd;
    (void)seat;
    dd = s->api.resource_create(c, s->api.dd_iface, s->api.resource_get_version(res), id);
    if (dd == NULL) return;
    s->api.resource_set_implementation(dd, &twl_srv_dd_impl_, s, twl_srv_dd_destroy_cb_);
    if (s->dd_count < TWL_MAX_RES_) s->dds[s->dd_count++] = dd;
    if (s->sel_source != NULL && s->sel_source->alive && (s->focused_client == c || s->peer_client == c)) {
        TWlSrvOffer *o = twl_srv_create_offer_for_dd_(s, dd, s->sel_source, false);
        if (o != NULL) s->api.resource_post_event(dd, 5u /* selection */, o->res);
    }
}

typedef struct TWlSrvDdmImpl {
    void (*create_source)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*get_dd)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *);
} TWlSrvDdmImpl;

static const TWlSrvDdmImpl twl_srv_ddm_impl_ = { twl_srv_ddm_create_source_, twl_srv_ddm_get_dd_ };

static void twl_srv_bind_ddm_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, s->api.ddm_iface, (int)(ver < 3u ? ver : 3u), id);
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_ddm_impl_, s, NULL);
}

/* ---- wl_seat / wl_pointer / wl_keyboard / wl_touch ------------------------------------------- */

static void twl_srv_ptr_set_cursor_(struct wl_client *c, struct wl_resource *r, uint32_t ser,
                                    struct wl_resource *s, int32_t hx, int32_t hy)
{ (void)c; (void)r; (void)ser; (void)s; (void)hx; (void)hy; }
static void twl_srv_res_release_(struct wl_client *c, struct wl_resource *r)
{ (void)c; g_twl_srv_->api.resource_destroy(r); }

static void twl_srv_ptr_destroy_cb_(struct wl_resource *res)
{
    uint32_t i;
    for (i = 0u; i < g_twl_srv_->ptr_count; ++i) if (g_twl_srv_->ptrs[i] == res) g_twl_srv_->ptrs[i] = NULL;
}
static void twl_srv_kbd_destroy_cb_(struct wl_resource *res)
{
    uint32_t i;
    for (i = 0u; i < g_twl_srv_->kbd_count; ++i) if (g_twl_srv_->kbds[i] == res) g_twl_srv_->kbds[i] = NULL;
}

typedef struct TWlSrvPtrImpl {
    void (*set_cursor)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *, int32_t, int32_t);
    void (*release)(struct wl_client *, struct wl_resource *);
} TWlSrvPtrImpl;
typedef struct TWlSrvRelImpl { void (*release)(struct wl_client *, struct wl_resource *); } TWlSrvRelImpl;

static const TWlSrvPtrImpl twl_srv_ptr_impl_ = { twl_srv_ptr_set_cursor_, twl_srv_res_release_ };
static const TWlSrvRelImpl twl_srv_rel_impl_ = { twl_srv_res_release_ };

static void twl_srv_seat_get_ptr_(struct wl_client *c, struct wl_resource *res, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *r = s->api.resource_create(c, s->api.pointer_iface, s->api.resource_get_version(res), id);
    if (r == NULL) return;
    s->api.resource_set_implementation(r, &twl_srv_ptr_impl_, s, twl_srv_ptr_destroy_cb_);
    if (s->ptr_count < TWL_MAX_RES_) s->ptrs[s->ptr_count++] = r;
}

static void twl_srv_seat_get_kbd_(struct wl_client *c, struct wl_resource *res, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *r = s->api.resource_create(c, s->api.keyboard_iface, s->api.resource_get_version(res), id);
    int kfd;
    if (r == NULL) return;
    s->api.resource_set_implementation(r, &twl_srv_rel_impl_, s, twl_srv_kbd_destroy_cb_);
    if (s->kbd_count < TWL_MAX_RES_) s->kbds[s->kbd_count++] = r;
    /* Send format=0 (NO_KEYMAP) with a dummy 1-byte pipe fd so both SDL3 and our listener test close(fd). */
    kfd = open("/dev/null", O_RDONLY);
    if (kfd >= 0) {
        s->api.resource_post_event(r, 0u /* keymap */, 0u /* NO_KEYMAP */, kfd, 0u);
        close(kfd);
    }
}

static void twl_srv_seat_get_touch_(struct wl_client *c, struct wl_resource *res, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *r = s->api.resource_create(c, s->api.touch_iface, s->api.resource_get_version(res), id);
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_rel_impl_, s, NULL);
}

typedef struct TWlSrvSeatImpl {
    void (*get_pointer)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*get_keyboard)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*get_touch)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*release)(struct wl_client *, struct wl_resource *);
} TWlSrvSeatImpl;

static const TWlSrvSeatImpl twl_srv_seat_impl_ = {
    twl_srv_seat_get_ptr_, twl_srv_seat_get_kbd_, twl_srv_seat_get_touch_, twl_srv_res_release_
};

static void twl_srv_bind_seat_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    int v = (int)(ver < 5u ? ver : 5u);
    struct wl_resource *r = s->api.resource_create(c, s->api.seat_iface, v, id);
    if (r == NULL) return;
    s->api.resource_set_implementation(r, &twl_srv_seat_impl_, s, NULL);
    s->api.resource_post_event(r, 0u /* capabilities */, 1u | 2u | 4u /* ptr|kbd|touch */);
    if (v >= 2) s->api.resource_post_event(r, 1u /* name */, "seat0");
}

/* ---- wl_compositor / wl_surface / wl_shm / wl_output / xdg_wm_base --------------------------- */

static void twl_srv_noop_destroy_(struct wl_client *c, struct wl_resource *r)
{ (void)c; g_twl_srv_->api.resource_destroy(r); }
static void twl_srv_noop_4i_(struct wl_client *c, struct wl_resource *r, int32_t a, int32_t b, int32_t d, int32_t e)
{ (void)c; (void)r; (void)a; (void)b; (void)d; (void)e; }
static void twl_srv_noop_2i_(struct wl_client *c, struct wl_resource *r, int32_t a, int32_t b)
{ (void)c; (void)r; (void)a; (void)b; }
static void twl_srv_noop_1u_(struct wl_client *c, struct wl_resource *r, uint32_t a)
{ (void)c; (void)r; (void)a; }
static void twl_srv_noop_1i_(struct wl_client *c, struct wl_resource *r, int32_t a)
{ (void)c; (void)r; (void)a; }
static void twl_srv_noop_1s_(struct wl_client *c, struct wl_resource *r, const char *s)
{ (void)c; (void)r; (void)s; }
static void twl_srv_noop_1o_(struct wl_client *c, struct wl_resource *r, struct wl_resource *o)
{ (void)c; (void)r; (void)o; }
static void twl_srv_noop_0_(struct wl_client *c, struct wl_resource *r)
{ (void)c; (void)r; }
static void twl_srv_noop_ou_(struct wl_client *c, struct wl_resource *r, struct wl_resource *o, uint32_t u)
{ (void)c; (void)r; (void)o; (void)u; }
static void twl_srv_noop_ouu_(struct wl_client *c, struct wl_resource *r, struct wl_resource *o, uint32_t u1, uint32_t u2)
{ (void)c; (void)r; (void)o; (void)u1; (void)u2; }
static void twl_srv_noop_ouii_(struct wl_client *c, struct wl_resource *r, struct wl_resource *o, uint32_t u, int32_t x, int32_t y)
{ (void)c; (void)r; (void)o; (void)u; (void)x; (void)y; }

static TWlSrvSurf *twl_srv_find_surf_(TWlSrv *s, struct wl_resource *res);

static void twl_srv_surf_attach_(struct wl_client *c, struct wl_resource *r, struct wl_resource *b, int32_t x, int32_t y)
{
    TWlSrvSurf *sf = twl_srv_find_surf_(g_twl_srv_, r);
    (void)c; (void)x; (void)y;
    if (sf != NULL) sf->pending_buf_res = b;
}
static void twl_srv_surf_frame_(struct wl_client *c, struct wl_resource *r, uint32_t cb_id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *cb = s->api.resource_create(c, s->api.callback_iface, 1, cb_id);
    (void)r;
    if (cb != NULL) {
        s->api.resource_post_event(cb, 0u /* done */, 1u);
        s->api.resource_destroy(cb);
    }
}
static TWlSrvSurf *twl_srv_find_surf_(TWlSrv *s, struct wl_resource *res)
{
    uint32_t i;
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].surf_res == res) return &s->surfs[i];
    }
    return NULL;
}

static bool twl_srv_region_nonempty_(const TWlSrv *s, struct wl_resource *reg)
{
    uint32_t i;
    if (reg == NULL) return false;
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->regions); ++i) {
        if (s->regions[i].res == reg) return s->regions[i].nonempty_rects > 0u;
    }
    return false;
}

static void twl_srv_surf_set_opaque_(struct wl_client *c, struct wl_resource *res, struct wl_resource *reg)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvSurf *sf = twl_srv_find_surf_(s, res);
    (void)c;
    if (sf == NULL) return;
    sf->opaque_set_calls++;
    sf->pending_opaque_nonempty = twl_srv_region_nonempty_(s, reg);
}

static void twl_srv_surf_set_input_(struct wl_client *c, struct wl_resource *res, struct wl_resource *reg)
{
    TWlSrv *s = g_twl_srv_;
    TWlSrvSurf *sf = twl_srv_find_surf_(s, res);
    (void)c;
    if (sf == NULL) return;
    sf->input_set_calls++;
    if (reg == NULL) {
        sf->pending_input_is_null = true;
        sf->pending_input_empty = false;
    } else {
        sf->pending_input_is_null = false;
        sf->pending_input_empty = !twl_srv_region_nonempty_(s, reg);
    }
}

static void twl_srv_surf_commit_(struct wl_client *c, struct wl_resource *res)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    (void)c;
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].surf_res == res) {
            s->surfs[i].committed_opaque_nonempty = s->surfs[i].pending_opaque_nonempty;
            s->surfs[i].committed_input_empty = s->surfs[i].pending_input_empty;
            s->surfs[i].committed_input_is_null = s->surfs[i].pending_input_is_null;
            if (s->surfs[i].pending_alpha_dirty) {
                s->surfs[i].committed_alpha_mult = s->surfs[i].pending_alpha_mult;
                s->surfs[i].pending_alpha_dirty = false;
                s->surfs[i].alpha_committed_calls++;
            }
            if (s->surfs[i].pending_buf_res != NULL) {
                uint32_t bi, pi;
                struct wl_resource *bres = s->surfs[i].pending_buf_res;
                for (bi = 0u; bi < (uint32_t)LNV_ARRAY_COUNT(s->shm_bufs); ++bi) {
                    const TWlSrvShmBuf *buf = &s->shm_bufs[bi];
                    if (buf->res != bres) continue;
                    for (pi = 0u; pi < (uint32_t)LNV_ARRAY_COUNT(s->shm_pools); ++pi) {
                        const TWlSrvShmPool *pool = &s->shm_pools[pi];
                        if (pool->res != buf->pool_res || pool->fd < 0) continue;
                        if (buf->width > 0 && buf->height > 0 && buf->stride >= buf->width * 4 && buf->offset >= 0) {
                            off_t pos = (off_t)buf->offset + (off_t)(buf->height / 2) * (off_t)buf->stride +
                                        (off_t)(buf->width / 2) * 4;
                            uint32_t px = 0u;
                            if (pos + 4 <= (off_t)pool->size && pread(pool->fd, &px, sizeof(px), pos) == (ssize_t)sizeof(px)) {
                                s->surfs[i].committed_has_buf = true;
                                s->surfs[i].committed_buf_fmt = buf->format;
                                s->surfs[i].committed_buf_w = buf->width;
                                s->surfs[i].committed_buf_h = buf->height;
                                s->surfs[i].committed_px_center = px;
                                s->surfs[i].buf_commit_calls++;
                            }
                        }
                        break;
                    }
                    s->api.resource_post_event(bres, 0u /* wl_buffer.release */);
                    break;
                }
                s->surfs[i].pending_buf_res = NULL;
            }
            if (s->surfs[i].xdg_surf_res != NULL && !s->surfs[i].configured) {
                TWlArray states = {0u, 0u, NULL};
                uint32_t ser = s->api.display_next_serial(s->dpy);
                s->surfs[i].configured = true;
                if (s->surfs[i].xdg_top_res != NULL) {
                    s->api.resource_post_event(s->surfs[i].xdg_top_res, 0u /* configure */, 320, 200, &states);
                }
                s->api.resource_post_event(s->surfs[i].xdg_surf_res, 0u /* configure */, ser);
            }
        }
    }
}
static void twl_srv_surf_destroy_cb_(struct wl_resource *res)
{
    uint32_t i;
    for (i = 0u; i < g_twl_srv_->surf_count; ++i) {
        if (g_twl_srv_->surfs[i].surf_res == res) memset(&g_twl_srv_->surfs[i], 0, sizeof(g_twl_srv_->surfs[i]));
    }
    if (g_twl_srv_->pointer_surface == res) {
        g_twl_srv_->pointer_surface = NULL;
        g_twl_srv_->pointer_down = false;
    }
    if (g_twl_srv_->focused_surface == res) {
        g_twl_srv_->focused_surface = NULL;
        g_twl_srv_->focused_client = NULL;
    }
}

typedef struct TWlSrvSurfImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*attach)(struct wl_client *, struct wl_resource *, struct wl_resource *, int32_t, int32_t);
    void (*damage)(struct wl_client *, struct wl_resource *, int32_t, int32_t, int32_t, int32_t);
    void (*frame)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*set_opaque)(struct wl_client *, struct wl_resource *, struct wl_resource *);
    void (*set_input)(struct wl_client *, struct wl_resource *, struct wl_resource *);
    void (*commit)(struct wl_client *, struct wl_resource *);
    void (*set_transform)(struct wl_client *, struct wl_resource *, int32_t);
    void (*set_scale)(struct wl_client *, struct wl_resource *, int32_t);
    void (*damage_buf)(struct wl_client *, struct wl_resource *, int32_t, int32_t, int32_t, int32_t);
} TWlSrvSurfImpl;

static const TWlSrvSurfImpl twl_srv_surf_impl_ = {
    twl_srv_noop_destroy_, twl_srv_surf_attach_, twl_srv_noop_4i_, twl_srv_surf_frame_,
    twl_srv_surf_set_opaque_, twl_srv_surf_set_input_, twl_srv_surf_commit_, twl_srv_noop_1i_,
    twl_srv_noop_1i_, twl_srv_noop_4i_
};

static void twl_srv_reg_destroy_cb_(struct wl_resource *r)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->regions); ++i) {
        if (s->regions[i].res == r) {
            s->regions[i].res = NULL;
            s->regions[i].nonempty_rects = 0u;
        }
    }
}

static void twl_srv_reg_add_(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    (void)c; (void)x; (void)y;
    if (w <= 0 || h <= 0) return;
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->regions); ++i) {
        if (s->regions[i].res == r) {
            s->regions[i].nonempty_rects++;
            break;
        }
    }
}

typedef struct TWlSrvRegImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*add)(struct wl_client *, struct wl_resource *, int32_t, int32_t, int32_t, int32_t);
    void (*sub)(struct wl_client *, struct wl_resource *, int32_t, int32_t, int32_t, int32_t);
} TWlSrvRegImpl;
static const TWlSrvRegImpl twl_srv_reg_impl_ = { twl_srv_noop_destroy_, twl_srv_reg_add_, twl_srv_noop_4i_ };

static void twl_srv_comp_create_surf_(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *sr = s->api.resource_create(c, s->api.surface_iface, s->api.resource_get_version(r), id);
    if (sr == NULL) return;
    s->api.resource_set_implementation(sr, &twl_srv_surf_impl_, s, twl_srv_surf_destroy_cb_);
    if (s->surf_count < TWL_MAX_RES_) {
        memset(&s->surfs[s->surf_count], 0, sizeof(s->surfs[s->surf_count]));
        s->surfs[s->surf_count].surf_res = sr;
        s->surfs[s->surf_count].pending_input_is_null = true;
        s->surfs[s->surf_count].committed_input_is_null = true;
        s->surfs[s->surf_count].pending_alpha_mult = 0xFFFFFFFFu;
        s->surfs[s->surf_count].committed_alpha_mult = 0xFFFFFFFFu;
        s->surf_count++;
    }
}
static void twl_srv_comp_create_reg_(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *rr = s->api.resource_create(c, s->api.region_iface, 1, id);
    uint32_t i;
    (void)r;
    if (rr == NULL) return;
    s->api.resource_set_implementation(rr, &twl_srv_reg_impl_, s, twl_srv_reg_destroy_cb_);
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->regions); ++i) {
        if (s->regions[i].res == NULL) {
            s->regions[i].res = rr;
            s->regions[i].nonempty_rects = 0u;
            break;
        }
    }
}
typedef struct TWlSrvCompImpl {
    void (*create_surface)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*create_region)(struct wl_client *, struct wl_resource *, uint32_t);
} TWlSrvCompImpl;
static const TWlSrvCompImpl twl_srv_comp_impl_ = { twl_srv_comp_create_surf_, twl_srv_comp_create_reg_ };

static void twl_srv_bind_comp_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, s->api.compositor_iface, (int)(ver < 4u ? ver : 4u), id);
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_comp_impl_, s, NULL);
}

static void twl_srv_buf_destroy_cb_(struct wl_resource *r)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    if (s == NULL) return;
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->shm_bufs); ++i) {
        if (s->shm_bufs[i].res == r) memset(&s->shm_bufs[i], 0, sizeof(s->shm_bufs[i]));
    }
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].pending_buf_res == r) s->surfs[i].pending_buf_res = NULL;
    }
}

static void twl_srv_pool_destroy_cb_(struct wl_resource *r)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    if (s == NULL) return;
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->shm_pools); ++i) {
        if (s->shm_pools[i].res == r) {
            if (s->shm_pools[i].fd >= 0) close(s->shm_pools[i].fd);
            s->shm_pools[i].res = NULL;
            s->shm_pools[i].fd = -1;
            s->shm_pools[i].size = 0;
        }
    }
}

static void twl_srv_pool_resize_(struct wl_client *c, struct wl_resource *r, int32_t sz)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    (void)c;
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->shm_pools); ++i) {
        if (s->shm_pools[i].res == r) {
            s->shm_pools[i].size = sz;
            break;
        }
    }
}

static const TWlSrvRelImpl twl_srv_buf_impl_ = { twl_srv_noop_destroy_ };
static void twl_srv_pool_create_buf_(struct wl_client *c, struct wl_resource *r, uint32_t id,
                                     int32_t off, int32_t w, int32_t h, int32_t st, uint32_t fmt)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *br = s->api.resource_create(c, s->api.buffer_iface, 1, id);
    uint32_t i;
    if (br == NULL) return;
    s->api.resource_set_implementation(br, &twl_srv_buf_impl_, s, twl_srv_buf_destroy_cb_);
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->shm_bufs); ++i) {
        if (s->shm_bufs[i].res == NULL) {
            s->shm_bufs[i].res = br;
            s->shm_bufs[i].pool_res = r;
            s->shm_bufs[i].offset = off;
            s->shm_bufs[i].width = w;
            s->shm_bufs[i].height = h;
            s->shm_bufs[i].stride = st;
            s->shm_bufs[i].format = fmt;
            break;
        }
    }
}
typedef struct TWlSrvPoolImpl {
    void (*create_buf)(struct wl_client *, struct wl_resource *, uint32_t, int32_t, int32_t, int32_t, int32_t, uint32_t);
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*resize)(struct wl_client *, struct wl_resource *, int32_t);
} TWlSrvPoolImpl;
static const TWlSrvPoolImpl twl_srv_pool_impl_ = { twl_srv_pool_create_buf_, twl_srv_noop_destroy_, twl_srv_pool_resize_ };

static void twl_srv_shm_create_pool_(struct wl_client *c, struct wl_resource *r, uint32_t id, int32_t fd, int32_t sz)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *pr = s->api.resource_create(c, s->api.shm_pool_iface, 1, id);
    uint32_t i;
    bool stored = false;
    (void)r;
    if (pr != NULL) {
        s->api.resource_set_implementation(pr, &twl_srv_pool_impl_, s, twl_srv_pool_destroy_cb_);
        for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->shm_pools); ++i) {
            if (s->shm_pools[i].res == NULL) {
                s->shm_pools[i].res = pr;
                s->shm_pools[i].fd = fd;
                s->shm_pools[i].size = sz;
                stored = true;
                break;
            }
        }
    }
    if (!stored && fd >= 0) close(fd);
}
typedef struct TWlSrvShmImpl {
    void (*create_pool)(struct wl_client *, struct wl_resource *, uint32_t, int32_t, int32_t);
} TWlSrvShmImpl;
static const TWlSrvShmImpl twl_srv_shm_impl_ = { twl_srv_shm_create_pool_ };

static void twl_srv_bind_shm_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, s->api.shm_iface, 1, id);
    (void)ver;
    if (r == NULL) return;
    s->api.resource_set_implementation(r, &twl_srv_shm_impl_, s, NULL);
    s->api.resource_post_event(r, 0u /* format */, 0u /* ARGB8888 */);
    s->api.resource_post_event(r, 0u /* format */, 1u /* XRGB8888 */);
}

static void twl_srv_bind_output_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    int v = (int)(ver < 2u ? ver : 2u);
    struct wl_resource *r = s->api.resource_create(c, s->api.output_iface, v, id);
    if (r == NULL) return;
    s->api.resource_post_event(r, 0u /* geometry */, 0, 0, 300, 200, 0, "lnv", "test", 0);
    s->api.resource_post_event(r, 1u /* mode */, 3u, 1280, 800, 60000);
    if (v >= 2) {
        s->api.resource_post_event(r, 3u /* scale */, 1);
        s->api.resource_post_event(r, 2u /* done */);
    }
}

typedef struct TWlSrvXdgTopImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*set_parent)(struct wl_client *, struct wl_resource *, struct wl_resource *);
    void (*set_title)(struct wl_client *, struct wl_resource *, const char *);
    void (*set_app_id)(struct wl_client *, struct wl_resource *, const char *);
    void (*show_menu)(struct wl_client *, struct wl_resource *, struct wl_resource *, uint32_t, int32_t, int32_t);
    void (*move)(struct wl_client *, struct wl_resource *, struct wl_resource *, uint32_t);
    void (*resize)(struct wl_client *, struct wl_resource *, struct wl_resource *, uint32_t, uint32_t);
    void (*set_max)(struct wl_client *, struct wl_resource *, int32_t, int32_t);
    void (*set_min)(struct wl_client *, struct wl_resource *, int32_t, int32_t);
    void (*set_maxd)(struct wl_client *, struct wl_resource *);
    void (*unset_maxd)(struct wl_client *, struct wl_resource *);
    void (*set_fs)(struct wl_client *, struct wl_resource *, struct wl_resource *);
    void (*unset_fs)(struct wl_client *, struct wl_resource *);
    void (*set_minzd)(struct wl_client *, struct wl_resource *);
} TWlSrvXdgTopImpl;
static const TWlSrvXdgTopImpl twl_srv_xdg_top_impl_ = {
    twl_srv_noop_destroy_, twl_srv_noop_1o_, twl_srv_noop_1s_, twl_srv_noop_1s_,
    twl_srv_noop_ouii_, twl_srv_noop_ou_, twl_srv_noop_ouu_, twl_srv_noop_2i_, twl_srv_noop_2i_,
    twl_srv_noop_0_, twl_srv_noop_0_, twl_srv_noop_1o_, twl_srv_noop_0_, twl_srv_noop_0_
};

typedef struct TWlSrvXdgPosImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*set_size)(struct wl_client *, struct wl_resource *, int32_t, int32_t);
    void (*set_anchor_rect)(struct wl_client *, struct wl_resource *, int32_t, int32_t, int32_t, int32_t);
    void (*set_anchor)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*set_gravity)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*set_ca)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*set_off)(struct wl_client *, struct wl_resource *, int32_t, int32_t);
} TWlSrvXdgPosImpl;
static const TWlSrvXdgPosImpl twl_srv_xdg_pos_impl_ = {
    twl_srv_noop_destroy_, twl_srv_noop_2i_, twl_srv_noop_4i_,
    twl_srv_noop_1u_, twl_srv_noop_1u_, twl_srv_noop_1u_, twl_srv_noop_2i_
};

typedef struct TWlSrvXdgPopImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*grab)(struct wl_client *, struct wl_resource *, struct wl_resource *, uint32_t);
} TWlSrvXdgPopImpl;
static const TWlSrvXdgPopImpl twl_srv_xdg_pop_impl_ = { twl_srv_noop_destroy_, twl_srv_noop_ou_ };

static void twl_srv_xdg_top_destroy_cb_(struct wl_resource *res)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].xdg_top_res == res) {
            s->surfs[i].xdg_top_res = NULL;
            s->surfs[i].configured = false;
        }
    }
}

static void twl_srv_xdg_surf_destroy_cb_(struct wl_resource *res)
{
    TWlSrv *s = g_twl_srv_;
    uint32_t i;
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].xdg_surf_res == res) {
            s->surfs[i].xdg_surf_res = NULL;
            s->surfs[i].xdg_top_res = NULL;
            s->surfs[i].configured = false;
        }
    }
}

static void twl_srv_xdg_surf_get_top_(struct wl_client *c, struct wl_resource *res, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *tr = s->api.resource_create(c, &twl_xdg_toplevel_iface_, s->api.resource_get_version(res), id);
    uint32_t i;
    if (tr == NULL) return;
    s->api.resource_set_implementation(tr, &twl_srv_xdg_top_impl_, s, twl_srv_xdg_top_destroy_cb_);
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].xdg_surf_res == res) {
            s->surfs[i].xdg_top_res = tr;
            s->surfs[i].configured = false;
        }
    }
}
static void twl_srv_xdg_surf_get_pop_(struct wl_client *c, struct wl_resource *res, uint32_t id,
                                      struct wl_resource *par, struct wl_resource *pos)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *pr = s->api.resource_create(c, &twl_xdg_popup_iface_, s->api.resource_get_version(res), id);
    (void)par; (void)pos;
    if (pr != NULL) s->api.resource_set_implementation(pr, &twl_srv_xdg_pop_impl_, s, NULL);
}
typedef struct TWlSrvXdgSurfImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*get_toplevel)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*get_popup)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *, struct wl_resource *);
    void (*set_geom)(struct wl_client *, struct wl_resource *, int32_t, int32_t, int32_t, int32_t);
    void (*ack)(struct wl_client *, struct wl_resource *, uint32_t);
} TWlSrvXdgSurfImpl;
static const TWlSrvXdgSurfImpl twl_srv_xdg_surf_impl_ = {
    twl_srv_noop_destroy_, twl_srv_xdg_surf_get_top_, twl_srv_xdg_surf_get_pop_,
    twl_srv_noop_4i_, twl_srv_noop_1u_
};

static void twl_srv_xdg_create_pos_(struct wl_client *c, struct wl_resource *res, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *pr = s->api.resource_create(c, &twl_xdg_positioner_iface_, s->api.resource_get_version(res), id);
    if (pr != NULL) s->api.resource_set_implementation(pr, &twl_srv_xdg_pos_impl_, s, NULL);
}
static void twl_srv_xdg_get_surf_(struct wl_client *c, struct wl_resource *res, uint32_t id, struct wl_resource *surf)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *xr = s->api.resource_create(c, &twl_xdg_surface_iface_, s->api.resource_get_version(res), id);
    uint32_t i;
    if (xr == NULL) return;
    s->api.resource_set_implementation(xr, &twl_srv_xdg_surf_impl_, s, twl_srv_xdg_surf_destroy_cb_);
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].surf_res == surf) {
            s->surfs[i].xdg_surf_res = xr;
            s->surfs[i].configured = false;
        }
    }
}
typedef struct TWlSrvXdgBaseImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*create_pos)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*get_surf)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *);
    void (*pong)(struct wl_client *, struct wl_resource *, uint32_t);
} TWlSrvXdgBaseImpl;
static const TWlSrvXdgBaseImpl twl_srv_xdg_base_impl_ = {
    twl_srv_noop_destroy_, twl_srv_xdg_create_pos_, twl_srv_xdg_get_surf_, twl_srv_noop_1u_
};

static void twl_srv_bind_xdg_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, &twl_xdg_wm_base_iface_, (int)(ver < 2u ? ver : 2u), id);
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_xdg_base_impl_, s, NULL);
}

/* ---- xdg_activation_v1 server implementation (KI-1096) --------------------------------------- */

static const TWlInterface twl_xdg_act_tok_iface_;
static const TWlInterface *twl_xdg_act_get_tok_types_[1] = {&twl_xdg_act_tok_iface_};
static const TWlInterface *twl_xdg_act_activate_types_[2] = {NULL, NULL}; /* [1] filled with wl_surface_iface */
static const TWlInterface *twl_xdg_tok_serial_types_[2] = {NULL, NULL};   /* [1] filled with wl_seat_iface */
static const TWlInterface *twl_xdg_tok_surf_types_[1] = {NULL};           /* [0] filled with wl_surface_iface */

static const TWlMessage twl_xdg_act_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"get_activation_token", "n", twl_xdg_act_get_tok_types_},
    {"activate", "so", twl_xdg_act_activate_types_},
};
static const TWlInterface twl_xdg_act_iface_ = {
    "xdg_activation_v1", 1, 3, twl_xdg_act_reqs_, 0, NULL
};

static const TWlMessage twl_xdg_tok_reqs_[] = {
    {"set_serial", "uo", twl_xdg_tok_serial_types_},
    {"set_app_id", "s", twl_null_types_},
    {"set_surface", "o", twl_xdg_tok_surf_types_},
    {"commit", "", twl_null_types_},
    {"destroy", "", twl_null_types_},
};
static const TWlMessage twl_xdg_tok_evs_[] = {
    {"done", "s", twl_null_types_},
};
static const TWlInterface twl_xdg_act_tok_iface_ = {
    "xdg_activation_token_v1", 1, 5, twl_xdg_tok_reqs_, 1, twl_xdg_tok_evs_
};

static void twl_srv_tok_set_serial_(struct wl_client *c, struct wl_resource *r, uint32_t ser, struct wl_resource *seat)
{ (void)c; (void)r; (void)ser; (void)seat; }
static void twl_srv_tok_set_app_id_(struct wl_client *c, struct wl_resource *r, const char *app_id)
{
    TWlSrv *s = g_twl_srv_;
    (void)c; (void)r;
    if (app_id != NULL) snprintf(s->last_act_app_id, sizeof(s->last_act_app_id), "%s", app_id);
}
static void twl_srv_tok_set_surface_(struct wl_client *c, struct wl_resource *r, struct wl_resource *surf)
{ (void)c; (void)r; (void)surf; }
static void twl_srv_tok_commit_(struct wl_client *c, struct wl_resource *r)
{
    TWlSrv *s = g_twl_srv_;
    char minted[64];
    (void)c;
    s->act_token_requests++;
    snprintf(minted, sizeof(minted), "srv-minted-tok-%u", (unsigned)s->act_token_requests);
    s->api.resource_post_event(r, 0u /* done */, minted);
}
typedef struct TWlSrvTokImpl {
    void (*set_serial)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *);
    void (*set_app_id)(struct wl_client *, struct wl_resource *, const char *);
    void (*set_surface)(struct wl_client *, struct wl_resource *, struct wl_resource *);
    void (*commit)(struct wl_client *, struct wl_resource *);
    void (*destroy)(struct wl_client *, struct wl_resource *);
} TWlSrvTokImpl;
static const TWlSrvTokImpl twl_srv_tok_impl_ = {
    twl_srv_tok_set_serial_, twl_srv_tok_set_app_id_, twl_srv_tok_set_surface_,
    twl_srv_tok_commit_, twl_srv_noop_destroy_
};

static void twl_srv_act_get_token_(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *tr = s->api.resource_create(c, &twl_xdg_act_tok_iface_, 1, id);
    (void)r;
    if (tr != NULL) s->api.resource_set_implementation(tr, &twl_srv_tok_impl_, s, NULL);
}
static void twl_srv_act_activate_(struct wl_client *c, struct wl_resource *r,
                                  const char *token, struct wl_resource *surface)
{
    TWlSrv *s = g_twl_srv_;
    (void)c; (void)r;
    s->act_activate_calls++;
    if (token != NULL) snprintf(s->last_act_token, sizeof(s->last_act_token), "%s", token);
    else s->last_act_token[0] = '\0';
    s->last_act_surface = surface;
}
typedef struct TWlSrvActImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*get_token)(struct wl_client *, struct wl_resource *, uint32_t);
    void (*activate)(struct wl_client *, struct wl_resource *, const char *, struct wl_resource *);
} TWlSrvActImpl;
static const TWlSrvActImpl twl_srv_act_impl_ = {
    twl_srv_noop_destroy_, twl_srv_act_get_token_, twl_srv_act_activate_
};

static void twl_srv_bind_act_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, &twl_xdg_act_iface_, 1, id);
    (void)ver;
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_act_impl_, s, NULL);
}

/* ---- wp_alpha_modifier_v1 server implementation (RFC-0030 §4.2 Linux · Wayland) -------------- */

static const TWlInterface twl_alpha_surf_iface_;
static const TWlInterface *twl_alpha_get_surf_types_[2] = {&twl_alpha_surf_iface_, NULL}; /* [1] = wl_surface */

static const TWlMessage twl_alpha_mgr_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"get_surface", "no", twl_alpha_get_surf_types_},
};
static const TWlInterface twl_alpha_mgr_iface_ = {
    "wp_alpha_modifier_v1", 1, 2, twl_alpha_mgr_reqs_, 0, NULL
};

static const TWlMessage twl_alpha_surf_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"set_multiplier", "u", twl_null_types_},
};
static const TWlInterface twl_alpha_surf_iface_ = {
    "wp_alpha_modifier_surface_v1", 1, 2, twl_alpha_surf_reqs_, 0, NULL
};

static void twl_srv_alpha_surf_set_mult_(struct wl_client *c, struct wl_resource *r, uint32_t factor)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *surf_res = (struct wl_resource *)s->api.resource_get_user_data(r);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surf_res);
    (void)c;
    s->alpha_set_mult_calls++;
    s->last_alpha_mult = factor;
    if (sf != NULL) {
        sf->pending_alpha_mult = factor;
        sf->pending_alpha_dirty = true;
    }
}

static void twl_srv_alpha_surf_destroy_cb_(struct wl_resource *r)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *surf_res = (struct wl_resource *)s->api.resource_get_user_data(r);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surf_res);
    if (sf != NULL && sf->alpha_mod_res == r) {
        sf->alpha_mod_res = NULL;
        sf->pending_alpha_mult = 0xFFFFFFFFu;
        sf->pending_alpha_dirty = true;
    }
}

typedef struct TWlSrvAlphaSurfImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*set_multiplier)(struct wl_client *, struct wl_resource *, uint32_t);
} TWlSrvAlphaSurfImpl;
static const TWlSrvAlphaSurfImpl twl_srv_alpha_surf_impl_ = {
    twl_srv_noop_destroy_, twl_srv_alpha_surf_set_mult_
};

static void twl_srv_alpha_get_surf_(struct wl_client *c, struct wl_resource *r,
                                    uint32_t id, struct wl_resource *surface)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *sr = s->api.resource_create(c, &twl_alpha_surf_iface_, 1, id);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surface);
    (void)r;
    s->alpha_get_surface_calls++;
    if (sr != NULL) {
        s->api.resource_set_implementation(sr, &twl_srv_alpha_surf_impl_, surface, twl_srv_alpha_surf_destroy_cb_);
        if (sf != NULL) sf->alpha_mod_res = sr;
    }
}

typedef struct TWlSrvAlphaMgrImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*get_surface)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *);
} TWlSrvAlphaMgrImpl;
static const TWlSrvAlphaMgrImpl twl_srv_alpha_mgr_impl_ = {
    twl_srv_noop_destroy_, twl_srv_alpha_get_surf_
};

static void twl_srv_bind_alpha_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, &twl_alpha_mgr_iface_, 1, id);
    (void)ver;
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_alpha_mgr_impl_, s, NULL);
}

/* ---- wp_viewporter & wp_fractional_scale_manager_v1 server implementation (T5-REF-13) -------- */

static const TWlInterface twl_viewport_iface_;
static const TWlInterface *twl_viewporter_get_types_[2] = {&twl_viewport_iface_, NULL}; /* [1] = wl_surface */

static const TWlMessage twl_viewporter_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"get_viewport", "no", twl_viewporter_get_types_},
};
static const TWlInterface twl_viewporter_iface_ = {
    "wp_viewporter", 1, 2, twl_viewporter_reqs_, 0, NULL
};

static const TWlMessage twl_viewport_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"set_source", "ffff", twl_null_types_},
    {"set_destination", "ii", twl_null_types_},
};
static const TWlInterface twl_viewport_iface_ = {
    "wp_viewport", 1, 3, twl_viewport_reqs_, 0, NULL
};

static void twl_srv_vp_set_source_(struct wl_client *c, struct wl_resource *r,
                                   twl_fixed_t x, twl_fixed_t y, twl_fixed_t w, twl_fixed_t h)
{
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}

static void twl_srv_vp_set_dest_(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *surf_res = (struct wl_resource *)s->api.resource_get_user_data(r);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surf_res);
    (void)c;
    if (sf != NULL) {
        sf->viewport_dst_w = w;
        sf->viewport_dst_h = h;
    }
}

static void twl_srv_vp_destroy_cb_(struct wl_resource *r)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *surf_res = (struct wl_resource *)s->api.resource_get_user_data(r);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surf_res);
    if (sf != NULL && sf->viewport_res == r) sf->viewport_res = NULL;
}

typedef struct TWlSrvVpImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*set_source)(struct wl_client *, struct wl_resource *, twl_fixed_t, twl_fixed_t, twl_fixed_t, twl_fixed_t);
    void (*set_destination)(struct wl_client *, struct wl_resource *, int32_t, int32_t);
} TWlSrvVpImpl;
static const TWlSrvVpImpl twl_srv_vp_impl_ = {
    twl_srv_noop_destroy_, twl_srv_vp_set_source_, twl_srv_vp_set_dest_
};

static void twl_srv_viewporter_get_(struct wl_client *c, struct wl_resource *r,
                                    uint32_t id, struct wl_resource *surface)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *vr = s->api.resource_create(c, &twl_viewport_iface_, 1, id);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surface);
    (void)r;
    s->viewport_get_calls++;
    if (vr != NULL) {
        s->api.resource_set_implementation(vr, &twl_srv_vp_impl_, surface, twl_srv_vp_destroy_cb_);
        if (sf != NULL) sf->viewport_res = vr;
    }
}

typedef struct TWlSrvViewporterImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*get_viewport)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *);
} TWlSrvViewporterImpl;
static const TWlSrvViewporterImpl twl_srv_viewporter_impl_ = {
    twl_srv_noop_destroy_, twl_srv_viewporter_get_
};

static void twl_srv_bind_viewporter_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, &twl_viewporter_iface_, 1, id);
    (void)ver;
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_viewporter_impl_, s, NULL);
}

static const TWlInterface twl_frac_scale_iface_;
static const TWlInterface *twl_frac_mgr_get_types_[2] = {&twl_frac_scale_iface_, NULL}; /* [1] = wl_surface */

static const TWlMessage twl_frac_mgr_reqs_[] = {
    {"destroy", "", twl_null_types_},
    {"get_fractional_scale", "no", twl_frac_mgr_get_types_},
};
static const TWlInterface twl_frac_mgr_iface_ = {
    "wp_fractional_scale_manager_v1", 1, 2, twl_frac_mgr_reqs_, 0, NULL
};

static const TWlMessage twl_frac_scale_reqs_[] = {
    {"destroy", "", twl_null_types_},
};
static const TWlMessage twl_frac_scale_evs_[] = {
    {"preferred_scale", "u", twl_null_types_},
};
static const TWlInterface twl_frac_scale_iface_ = {
    "wp_fractional_scale_v1", 1, 1, twl_frac_scale_reqs_, 1, twl_frac_scale_evs_
};

static void twl_srv_frac_destroy_cb_(struct wl_resource *r)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *surf_res = (struct wl_resource *)s->api.resource_get_user_data(r);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surf_res);
    if (sf != NULL && sf->frac_scale_res == r) sf->frac_scale_res = NULL;
}

typedef struct TWlSrvFracImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
} TWlSrvFracImpl;
static const TWlSrvFracImpl twl_srv_frac_impl_ = {twl_srv_noop_destroy_};

static void twl_srv_frac_mgr_get_(struct wl_client *c, struct wl_resource *r,
                                  uint32_t id, struct wl_resource *surface)
{
    TWlSrv *s = g_twl_srv_;
    struct wl_resource *fr = s->api.resource_create(c, &twl_frac_scale_iface_, 1, id);
    TWlSrvSurf *sf = twl_srv_find_surf_(s, surface);
    (void)r;
    s->frac_get_calls++;
    if (fr != NULL) {
        s->api.resource_set_implementation(fr, &twl_srv_frac_impl_, surface, twl_srv_frac_destroy_cb_);
        if (sf != NULL) sf->frac_scale_res = fr;
    }
}

typedef struct TWlSrvFracMgrImpl {
    void (*destroy)(struct wl_client *, struct wl_resource *);
    void (*get_fractional_scale)(struct wl_client *, struct wl_resource *, uint32_t, struct wl_resource *);
} TWlSrvFracMgrImpl;
static const TWlSrvFracMgrImpl twl_srv_frac_mgr_impl_ = {
    twl_srv_noop_destroy_, twl_srv_frac_mgr_get_
};

static void twl_srv_bind_frac_mgr_(struct wl_client *c, void *data, uint32_t ver, uint32_t id)
{
    TWlSrv *s = (TWlSrv *)data;
    struct wl_resource *r = s->api.resource_create(c, &twl_frac_mgr_iface_, 1, id);
    (void)ver;
    if (r != NULL) s->api.resource_set_implementation(r, &twl_srv_frac_mgr_impl_, s, NULL);
}

/* ---- Server thread & synchronous test-command dispatcher ------------------------------------- */

static struct wl_resource *twl_srv_first_toplevel_surf_(const TWlSrv *s)
{
    uint32_t i;
    for (i = 0u; i < s->surf_count; ++i) {
        if (s->surfs[i].surf_res != NULL && s->surfs[i].xdg_top_res != NULL) return s->surfs[i].surf_res;
    }
    return NULL;
}

static void twl_srv_run_cmd_(TWlSrv *s, const TWlSrvCmd *cmd)
{
    uint32_t i;
    if (cmd->kind == TWL_CMD_FOCUS_SURFACE) {
        struct wl_resource *surf = twl_srv_first_toplevel_surf_(s);
        if (surf != NULL) {
            struct wl_client *cli = s->api.resource_get_client(surf);
            uint32_t ser = s->api.display_next_serial(s->dpy);
            TWlArray empty = {0u, 0u, NULL};
            s->focused_client = cli;
            s->focused_surface = surf;
            twl_srv_note_serial_(s, ser);
            for (i = 0u; i < s->kbd_count; ++i) {
                if (s->kbds[i] != NULL && s->api.resource_get_client(s->kbds[i]) == cli) {
                    s->api.resource_post_event(s->kbds[i], 1u /* enter */, ser, surf, &empty);
                }
            }
            twl_srv_broadcast_selection_to_client_(s, cli);
        }
    } else if (cmd->kind == TWL_CMD_UNFOCUS) {
        if (s->focused_surface != NULL && s->focused_client != NULL) {
            uint32_t ser = s->api.display_next_serial(s->dpy);
            for (i = 0u; i < s->kbd_count; ++i) {
                if (s->kbds[i] != NULL && s->api.resource_get_client(s->kbds[i]) == s->focused_client) {
                    s->api.resource_post_event(s->kbds[i], 2u /* leave */, ser, s->focused_surface);
                }
            }
            for (i = 0u; i < s->ptr_count && s->pointer_surface == s->focused_surface; ++i) {
                if (s->ptrs[i] != NULL && s->api.resource_get_client(s->ptrs[i]) == s->focused_client) {
                    s->api.resource_post_event(s->ptrs[i], 1u /* leave */, ser, s->focused_surface);
                }
            }
            if (s->pointer_surface == s->focused_surface) {
                s->pointer_surface = NULL;
                s->pointer_down = false;
            }
        }
        s->focused_client = NULL;
        s->focused_surface = NULL;
    } else if (cmd->kind == TWL_CMD_SEND_KEY) {
        if (s->focused_client != NULL) {
            uint32_t ser = s->api.display_next_serial(s->dpy);
            twl_srv_note_serial_(s, ser);
            for (i = 0u; i < s->kbd_count; ++i) {
                if (s->kbds[i] != NULL && s->api.resource_get_client(s->kbds[i]) == s->focused_client) {
                    s->api.resource_post_event(s->kbds[i], 3u /* key */, ser, 100u, 30u, 1u);
                }
            }
        }
    } else if (cmd->kind == TWL_CMD_POINTER_PRESS) {
        struct wl_resource *surf = twl_srv_first_toplevel_surf_(s);
        if (surf != NULL) {
            struct wl_client *cli = s->api.resource_get_client(surf);
            uint32_t ser0 = (s->pointer_surface != NULL) ? s->api.display_next_serial(s->dpy) : 0u;
            uint32_t ser1 = s->api.display_next_serial(s->dpy);
            uint32_t ser2 = s->api.display_next_serial(s->dpy);
            twl_srv_note_serial_(s, ser1);
            twl_srv_note_serial_(s, ser2);
            for (i = 0u; i < s->ptr_count; ++i) {
                if (s->ptrs[i] != NULL && s->api.resource_get_client(s->ptrs[i]) == cli) {
                    if (s->pointer_surface != surf) {
                        if (s->pointer_surface != NULL) s->api.resource_post_event(s->ptrs[i], 1u /* leave */, ser0, s->pointer_surface);
                        s->api.resource_post_event(s->ptrs[i], 0u /* enter */, ser1, surf, 20 * 256, 20 * 256);
                    } else if (s->pointer_down) {
                        s->api.resource_post_event(s->ptrs[i], 3u /* button */, ser1, 110u, 272u, 0u /* RELEASED */);
                    }
                    s->api.resource_post_event(s->ptrs[i], 3u /* button */, ser2, 120u, 272u /* BTN_LEFT */, 1u /* PRESSED */);
                }
            }
            s->pointer_surface = surf;
            s->pointer_down = true;
        }
    } else if (cmd->kind == TWL_CMD_DND_ENTER) {
        struct wl_resource *surf = twl_srv_first_toplevel_surf_(s);
        TWlSrvSource *src = (cmd->dnd_source_idx < s->source_count) ? s->sources[cmd->dnd_source_idx] : NULL;
        if (surf != NULL && src != NULL && src->alive) {
            struct wl_client *cli = s->api.resource_get_client(surf);
            uint32_t ser = s->api.display_next_serial(s->dpy);
            struct wl_resource *targets[TWL_MAX_RES_];
            uint32_t tcount = 0u;
            if (cmd->actions != 0u) src->actions = cmd->actions;
            s->active_dnd_count = 0u;
            s->dnd_dropped = false;
            if (s->dnd_mode == TWL_DND_MODE_LATEST_ONLY) {
                struct wl_resource *latest = NULL;
                for (i = 0u; i < s->dd_count; ++i) {
                    if (s->dds[i] != NULL && s->api.resource_get_client(s->dds[i]) == cli) latest = s->dds[i];
                }
                if (latest != NULL) targets[tcount++] = latest;
            } else if (s->dnd_mode == TWL_DND_MODE_ALL_NEWEST_FIRST_CANCEL) {
                for (i = s->dd_count; i > 0u; --i) {
                    if (s->dds[i - 1u] != NULL && s->api.resource_get_client(s->dds[i - 1u]) == cli) {
                        targets[tcount++] = s->dds[i - 1u];
                    }
                }
            } else {
                for (i = 0u; i < s->dd_count; ++i) {
                    if (s->dds[i] != NULL && s->api.resource_get_client(s->dds[i]) == cli) {
                        targets[tcount++] = s->dds[i];
                    }
                }
            }
            for (i = 0u; i < tcount; ++i) {
                TWlSrvOffer *o = twl_srv_create_offer_for_dd_(s, targets[i], src, true);
                if (o != NULL) {
                    s->api.resource_post_event(targets[i], 1u /* enter */, ser, surf,
                                               (twl_fixed_t)(cmd->x * 256), (twl_fixed_t)(cmd->y * 256), o->res);
                    if (s->api.resource_get_version(o->res) >= 3) {
                        s->api.resource_post_event(o->res, 2u /* action */, cmd->action != 0u ? cmd->action : 1u);
                    }
                    if (s->active_dnd_count < TWL_MAX_RES_) s->active_dnd_offers[s->active_dnd_count++] = o;
                }
            }
        }
    } else if (cmd->kind == TWL_CMD_DND_MOTION) {
        for (i = 0u; i < s->active_dnd_count; ++i) {
            TWlSrvOffer *o = s->active_dnd_offers[i];
            if (o != NULL && o->dd_res != NULL) {
                s->api.resource_post_event(o->dd_res, 3u /* motion */, 200u,
                                           (twl_fixed_t)(cmd->x * 256), (twl_fixed_t)(cmd->y * 256));
                if (cmd->action != 0u && o->res != NULL && !o->destroyed && s->api.resource_get_version(o->res) >= 3) {
                    s->api.resource_post_event(o->res, 2u /* action */, cmd->action);
                }
            }
        }
    } else if (cmd->kind == TWL_CMD_DND_SET_ACTION) {
        for (i = 0u; i < s->active_dnd_count; ++i) {
            TWlSrvOffer *o = s->active_dnd_offers[i];
            if (o != NULL && o->res != NULL && !o->destroyed && s->api.resource_get_version(o->res) >= 3) {
                o->negotiated_action = cmd->action;
                s->api.resource_post_event(o->res, 2u /* action */, cmd->action);
            }
        }
    } else if (cmd->kind == TWL_CMD_DND_MOD_ACTION) {
        /* Simulates user pressing/releasing Shift/Ctrl while hovering without moving the pointer:
         * compositor re-negotiates against target's last set_actions() mask and posts wl_data_offer.action. */
        s->dnd_force_action = cmd->action;
        for (i = 0u; i < s->active_dnd_count; ++i) {
            TWlSrvOffer *o = s->active_dnd_offers[i];
            if (o != NULL && o->res != NULL && !o->destroyed && s->api.resource_get_version(o->res) >= 3) {
                uint32_t src_acts = (o->source != NULL && o->source->actions != 0u) ? o->source->actions : 1u;
                uint32_t common = o->chosen_actions & src_acts;
                uint32_t chosen = 0u;
                if (s->dnd_force_action != 0u && (common & s->dnd_force_action) != 0u) chosen = s->dnd_force_action;
                else if ((common & o->pref_action) != 0u) chosen = o->pref_action;
                else if ((common & 1u) != 0u) chosen = 1u;
                else if ((common & 2u) != 0u) chosen = 2u;
                if (chosen != o->negotiated_action) {
                    o->negotiated_action = chosen;
                    s->api.resource_post_event(o->res, 2u /* action */, chosen);
                    if (o->source != NULL && o->source->alive && o->source->res != NULL &&
                        s->api.resource_get_version(o->source->res) >= 3) {
                        s->api.resource_post_event(o->source->res, 5u /* action */, chosen);
                    }
                }
            }
        }
    } else if (cmd->kind == TWL_CMD_DND_DROP) {
        s->dnd_drop_sent++;
        s->dnd_dropped = true;
        for (i = 0u; i < s->active_dnd_count; ++i) {
            TWlSrvOffer *o = s->active_dnd_offers[i];
            if (o != NULL && o->dd_res != NULL) s->api.resource_post_event(o->dd_res, 4u /* drop */);
        }
    } else if (cmd->kind == TWL_CMD_DND_DROP_DEAD_SOURCE) {
        /* Source disappears as drop occurs (0-byte receive + leave -> must yield LNV_ERR_IO). */
        s->dnd_drop_sent++;
        s->dnd_dropped = true;
        for (i = 0u; i < s->active_dnd_count; ++i) {
            TWlSrvOffer *o = s->active_dnd_offers[i];
            if (o != NULL) {
                if (o->source != NULL) o->source->alive = false;
                o->source = NULL;
                if (o->dd_res != NULL) {
                    s->api.resource_post_event(o->dd_res, 4u /* drop */);
                    s->api.resource_post_event(o->dd_res, 2u /* leave */);
                }
            }
        }
    } else if (cmd->kind == TWL_CMD_DND_LEAVE) {
        for (i = 0u; i < s->active_dnd_count; ++i) {
            TWlSrvOffer *o = s->active_dnd_offers[i];
            if (o != NULL && o->dd_res != NULL) s->api.resource_post_event(o->dd_res, 2u /* leave */);
        }
    } else if (cmd->kind == TWL_CMD_DND_LATE_AFTER_FINISH) {
        /* Hostile compositor / buggy peer sends late motion, drop, leave AFTER finish(). */
        for (i = 0u; i < s->active_dnd_count; ++i) {
            TWlSrvOffer *o = s->active_dnd_offers[i];
            if (o != NULL && o->dd_res != NULL) {
                s->api.resource_post_event(o->dd_res, 3u /* motion */, 300u, 20 * 256, 20 * 256);
                s->api.resource_post_event(o->dd_res, 4u /* drop */);
                s->api.resource_post_event(o->dd_res, 2u /* leave */);
            }
        }
    } else if (cmd->kind == TWL_CMD_CLEAR_SELECTION_OFFER) {
        s->sel_source = NULL;
        twl_srv_broadcast_selection_to_client_(s, NULL);
    } else if (cmd->kind == TWL_CMD_FINISH_OUTGOING_DRAG) {
        TWlSrvSource *ds = s->active_drag_source;
        if (ds != NULL && ds->alive && ds->res != NULL) {
            if (cmd->action == 1u) {
                /* Request payload over pipe before finishing (exercises worker drag_send_jobs). */
                int fds[2];
                if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0) {
                    if (s->drag_send_read_fd >= 0) close(s->drag_send_read_fd);
                    s->drag_send_read_fd = fds[0];
                    s->api.resource_post_event(ds->res, 1u /* send */, "application/octet-stream", fds[1]);
                    close(fds[1]);
                }
                s->api.resource_post_event(ds->res, 3u /* dnd_drop_performed */);
            } else if (cmd->action == 2u) {
                s->api.resource_post_event(ds->res, 4u /* dnd_finished */);
                s->active_drag_source = NULL;
            } else {
                s->api.resource_post_event(ds->res, 2u /* cancelled */);
                s->active_drag_source = NULL;
            }
        }
    } else if (cmd->kind == TWL_CMD_RESIZE_CONFIGURE) {
        for (i = 0u; i < s->surf_count; ++i) {
            if (s->surfs[i].xdg_surf_res != NULL && s->surfs[i].xdg_top_res != NULL) {
                TWlArray states = {0u, 0u, NULL};
                uint32_t ser = s->api.display_next_serial(s->dpy);
                s->api.resource_post_event(s->surfs[i].xdg_top_res, 0u /* configure */,
                                           cmd->x > 0 ? cmd->x : 480, cmd->y > 0 ? cmd->y : 300, &states);
                s->api.resource_post_event(s->surfs[i].xdg_surf_res, 0u /* configure */, ser);
            }
        }
    } else if (cmd->kind == TWL_CMD_DRAG_SEND_MIME) {
        TWlSrvSource *ds = s->active_drag_source;
        if (ds != NULL && ds->alive && ds->res != NULL) {
            int fds[2];
            if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0) {
                if (s->drag_send_read_fd >= 0) close(s->drag_send_read_fd);
                s->drag_send_read_fd = fds[0];
                s->api.resource_post_event(ds->res, 1u /* send */, cmd->mime, fds[1]);
                close(fds[1]);
            }
        }
    } else if (cmd->kind == TWL_CMD_DRAG_ACTION_AND_DROP) {
        TWlSrvSource *ds = s->active_drag_source;
        if (ds != NULL && ds->alive && ds->res != NULL) {
            if (cmd->action != 0u && s->api.resource_get_version(ds->res) >= 3) {
                s->api.resource_post_event(ds->res, 5u /* action */, cmd->action);
            }
            if ((cmd->actions & 1u) != 0u) {
                s->api.resource_post_event(ds->res, 3u /* dnd_drop_performed */);
            }
            if ((cmd->actions & 2u) != 0u) {
                s->api.resource_post_event(ds->res, 4u /* dnd_finished */);
                s->active_drag_source = NULL;
            } else if ((cmd->actions & 4u) != 0u) {
                s->api.resource_post_event(ds->res, 2u /* cancelled */);
                s->active_drag_source = NULL;
            }
        }
    } else if (cmd->kind == TWL_CMD_DRAG_OWN_ENTER) {
        struct wl_resource *surf = twl_srv_first_toplevel_surf_(s);
        TWlSrvSource *ds = s->active_drag_source;
        if (surf != NULL && ds != NULL && ds->alive) {
            struct wl_client *cli = s->api.resource_get_client(surf);
            uint32_t ser = s->api.display_next_serial(s->dpy);
            struct wl_resource *latest = NULL;
            s->active_dnd_count = 0u;
            s->dnd_dropped = false;
            for (i = 0u; i < s->dd_count; ++i) {
                if (s->dds[i] != NULL && s->api.resource_get_client(s->dds[i]) == cli) latest = s->dds[i];
            }
            if (latest != NULL) {
                TWlSrvOffer *o = twl_srv_create_offer_for_dd_(s, latest, ds, true);
                if (o != NULL) {
                    s->api.resource_post_event(latest, 1u /* enter */, ser, surf,
                                               (twl_fixed_t)(cmd->x * 256), (twl_fixed_t)(cmd->y * 256), o->res);
                    if (s->api.resource_get_version(o->res) >= 3) {
                        s->api.resource_post_event(o->res, 2u /* action */, cmd->action != 0u ? cmd->action : 1u);
                    }
                    s->active_dnd_offers[s->active_dnd_count++] = o;
                }
            }
        }
    } else if (cmd->kind == TWL_CMD_FRACTIONAL_SCALE) {
        for (i = 0u; i < s->surf_count; ++i) {
            if (s->surfs[i].frac_scale_res != NULL) {
                s->api.resource_post_event(s->surfs[i].frac_scale_res, 0u /* preferred_scale */, cmd->action);
            }
        }
    } else if (cmd->kind == TWL_CMD_POINTER_MOTION) {
        /* x, y passed in 24.8 fixed-point units directly so fractional DIP coordinates can be tested. */
        struct wl_resource *surf = twl_srv_first_toplevel_surf_(s);
        if (surf != NULL) {
            struct wl_client *cli = s->api.resource_get_client(surf);
            uint32_t ser = s->api.display_next_serial(s->dpy);
            for (i = 0u; i < s->ptr_count; ++i) {
                if (s->ptrs[i] != NULL && s->api.resource_get_client(s->ptrs[i]) == cli) {
                    if (s->pointer_surface != surf) {
                        if (s->pointer_surface != NULL) {
                            s->api.resource_post_event(s->ptrs[i], 1u /* leave */, ser, s->pointer_surface);
                        }
                        s->api.resource_post_event(s->ptrs[i], 0u /* enter */, ser, surf,
                                                   (twl_fixed_t)cmd->x, (twl_fixed_t)cmd->y);
                    }
                    s->api.resource_post_event(s->ptrs[i], 2u /* motion */, 200u + cmd->action,
                                               (twl_fixed_t)cmd->x, (twl_fixed_t)cmd->y);
                    s->api.resource_post_event(s->ptrs[i], 5u /* frame */);
                }
            }
            s->pointer_surface = surf;
        }
    }
    s->api.display_flush_clients(s->dpy);
}

static void *twl_srv_thread_(void *arg)
{
    TWlSrv *s = (TWlSrv *)arg;
    struct wl_event_loop *loop = s->api.display_get_event_loop(s->dpy);
    int lfd = s->api.event_loop_get_fd(loop);
    while (lnv_atomic_load_u32(&s->running, LNV_ORDER_ACQUIRE) != 0u) {
        struct pollfd pfds[2];
        pfds[0].fd = lfd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = s->wake_pipe[0];
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        (void)poll(pfds, 2u, 20);
        if ((pfds[1].revents & POLLIN) != 0) {
            char drain[32];
            while (read(s->wake_pipe[0], drain, sizeof(drain)) > 0) {}
        }
        pthread_mutex_lock(&s->mu);
        if (lnv_atomic_load_u32(&s->running, LNV_ORDER_ACQUIRE) == 0u) {
            pthread_mutex_unlock(&s->mu);
            break;
        }
        (void)s->api.event_loop_dispatch(loop, 0);
        if (s->cmd_pending) {
            TWlSrvCmd c = s->cmd;
            s->cmd_pending = false;
            twl_srv_run_cmd_(s, &c);
            pthread_cond_broadcast(&s->cv);
        }
        s->api.display_flush_clients(s->dpy);
        pthread_mutex_unlock(&s->mu);
    }
    return NULL;
}

static void twl_srv_exec_(TWlSrv *s, TWlSrvCmd cmd)
{
    pthread_mutex_lock(&s->mu);
    s->cmd = cmd;
    s->cmd_pending = true;
    twl_wake_(s->wake_pipe[1]);
    while (s->cmd_pending) pthread_cond_wait(&s->cv, &s->mu);
    pthread_mutex_unlock(&s->mu);
}

static bool twl_srv_start_full_(TWlSrv *s, bool no_seat, bool advertise_activation,
                                bool advertise_alpha_modifier, bool advertise_fractional_scale)
{
    static uint32_t seq = 0u;
    memset(s, 0, sizeof(*s));
    s->no_seat = no_seat;
    s->advertise_activation = advertise_activation;
    s->advertise_alpha_modifier = advertise_alpha_modifier;
    s->advertise_fractional_scale = advertise_fractional_scale;
    s->wake_pipe[0] = s->wake_pipe[1] = -1;
    s->probe_send_read_fd = -1;
    s->drag_send_read_fd = -1;
    {
        uint32_t pi;
        for (pi = 0u; pi < (uint32_t)LNV_ARRAY_COUNT(s->shm_pools); ++pi) s->shm_pools[pi].fd = -1;
    }
    if (!twl_load_srv_api_(&s->api)) return false;
    twl_xdg_act_activate_types_[1] = s->api.surface_iface;
    twl_xdg_tok_serial_types_[1] = s->api.seat_iface;
    twl_xdg_tok_surf_types_[0] = s->api.surface_iface;
    twl_alpha_get_surf_types_[1] = s->api.surface_iface;
    twl_viewporter_get_types_[1] = s->api.surface_iface;
    twl_frac_mgr_get_types_[1] = s->api.surface_iface;
    snprintf(s->runtime_dir, sizeof(s->runtime_dir), "/tmp/lnv-wl-test-%d-%u", (int)getpid(), ++seq);
    (void)mkdir(s->runtime_dir, 0700);
    setenv("XDG_RUNTIME_DIR", s->runtime_dir, 1);
    snprintf(s->sock_name, sizeof(s->sock_name), "wayland-lnv-%d-%u", (int)getpid(), seq);
    if (pipe2(s->wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0) return false;
    s->dpy = s->api.display_create();
    if (s->dpy == NULL) return false;
    if (s->api.display_add_socket(s->dpy, s->sock_name) != 0) {
        s->api.display_destroy(s->dpy);
        return false;
    }
    g_twl_srv_ = s;
    (void)s->api.global_create(s->dpy, s->api.compositor_iface, 4, s, twl_srv_bind_comp_);
    (void)s->api.global_create(s->dpy, s->api.shm_iface, 1, s, twl_srv_bind_shm_);
    (void)s->api.global_create(s->dpy, s->api.output_iface, 2, s, twl_srv_bind_output_);
    (void)s->api.global_create(s->dpy, &twl_xdg_wm_base_iface_, 2, s, twl_srv_bind_xdg_);
    (void)s->api.global_create(s->dpy, s->api.ddm_iface, 3, s, twl_srv_bind_ddm_);
    if (!no_seat) (void)s->api.global_create(s->dpy, s->api.seat_iface, 5, s, twl_srv_bind_seat_);
    if (advertise_activation) (void)s->api.global_create(s->dpy, &twl_xdg_act_iface_, 1, s, twl_srv_bind_act_);
    if (advertise_alpha_modifier) (void)s->api.global_create(s->dpy, &twl_alpha_mgr_iface_, 1, s, twl_srv_bind_alpha_);
    if (advertise_fractional_scale) {
        (void)s->api.global_create(s->dpy, &twl_viewporter_iface_, 1, s, twl_srv_bind_viewporter_);
        (void)s->api.global_create(s->dpy, &twl_frac_mgr_iface_, 1, s, twl_srv_bind_frac_mgr_);
    }

    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    lnv_atomic_store_u32(&s->running, 1u, LNV_ORDER_RELEASE);
    if (pthread_create(&s->th, NULL, twl_srv_thread_, s) != 0) {
        lnv_atomic_store_u32(&s->running, 0u, LNV_ORDER_RELEASE);
        s->api.display_destroy(s->dpy);
        return false;
    }
    return true;
}

static bool twl_srv_start_opts_(TWlSrv *s, bool no_seat, bool advertise_activation, bool advertise_alpha_modifier)
{
    return twl_srv_start_full_(s, no_seat, advertise_activation, advertise_alpha_modifier, false);
}

static bool twl_srv_start_ex_(TWlSrv *s, bool no_seat, bool advertise_activation)
{
    return twl_srv_start_opts_(s, no_seat, advertise_activation, false);
}

static bool twl_srv_start_(TWlSrv *s, bool no_seat)
{
    return twl_srv_start_ex_(s, no_seat, false);
}

static void twl_srv_stop_(TWlSrv *s)
{
    uint32_t i, k;
    if (lnv_atomic_load_u32(&s->running, LNV_ORDER_ACQUIRE) != 0u) {
        pthread_mutex_lock(&s->mu);
        lnv_atomic_store_u32(&s->running, 0u, LNV_ORDER_RELEASE);
        twl_wake_(s->wake_pipe[1]);
        pthread_mutex_unlock(&s->mu);
        pthread_join(s->th, NULL);
    }
    if (s->probe_send_read_fd >= 0) { close(s->probe_send_read_fd); s->probe_send_read_fd = -1; }
    if (s->drag_send_read_fd >= 0) { close(s->drag_send_read_fd); s->drag_send_read_fd = -1; }
    if (s->dpy != NULL) {
        s->api.display_destroy(s->dpy);
        s->dpy = NULL;
    }
    for (i = 0u; i < (uint32_t)LNV_ARRAY_COUNT(s->shm_pools); ++i) {
        if (s->shm_pools[i].fd >= 0 && s->shm_pools[i].res != NULL) {
            close(s->shm_pools[i].fd);
            s->shm_pools[i].fd = -1;
            s->shm_pools[i].res = NULL;
        }
    }
    for (i = 0u; i < s->source_count; ++i) {
        if (s->sources[i] != NULL) {
            for (k = 0u; k < s->sources[i]->mime_count; ++k) free(s->sources[i]->mimes[k]);
            free(s->sources[i]);
        }
    }
    for (i = 0u; i < s->offer_count; ++i) free(s->offers[i]);
    if (s->wake_pipe[0] >= 0) close(s->wake_pipe[0]);
    if (s->wake_pipe[1] >= 0) close(s->wake_pipe[1]);
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mu);
    {
        char sp[384], lck[400];
        snprintf(sp, sizeof(sp), "%s/%s", s->runtime_dir, s->sock_name);
        snprintf(lck, sizeof(lck), "%s/%s.lock", s->runtime_dir, s->sock_name);
        (void)unlink(sp);
        (void)unlink(lck);
        (void)rmdir(s->runtime_dir);
    }
    if (g_twl_srv_ == s) g_twl_srv_ = NULL;
}

/* ==== Second independent Wayland client connection (acts as another program) ================== */

typedef enum TWlPeerSendMode {
    TWL_PEER_NORMAL = 0,
    TWL_PEER_HANG_PIPE,
    TWL_PEER_DRIP_1BYTE,
    TWL_PEER_OVER_64MIB
} TWlPeerSendMode;

typedef struct TWlPeer {
    TWlCliApi api;
    struct wl_display *dpy;
    struct wl_registry *reg;
    struct wl_seat *seat;
    struct wl_data_device_manager *ddm;
    struct wl_data_device *dd;
    struct wl_data_source *src;
    struct wl_data_offer *sel_offer;
    struct wl_data_offer *pending_offer;
    char sel_mimes[64][160];
    uint32_t sel_mime_count;

    pthread_t th;
    LnvAtomicU32 running;
    int wake_pipe[2];
    pthread_mutex_t mu;
    pthread_cond_t cv;

    TWlPeerSendMode send_mode;
    const uint8_t *payload;
    size_t payload_len;
    const char *alt_mime;
    const uint8_t *alt_payload;
    size_t alt_payload_len;
    int hang_fds[8];
    uint32_t hang_fd_count;
    LnvAtomicU32 send_calls;
    LnvAtomicU32 cancelled_calls;
    LnvAtomicU32 dnd_finished_calls;
    LnvAtomicU32 destroy_source_on_finished;

    /* On-demand read request executed on peer thread */
    bool read_req;
    char read_mime[128];
    bool read_delay_ms_flag;
    uint32_t read_close_early;
    LnvPlatform *read_wake_platform;
    uint8_t *read_out;
    size_t read_out_len;
} TWlPeer;

static void twl_peer_add_l_(const TWlCliApi *a, struct wl_proxy *p, const void *l, void *d)
{
    void (**impl)(void) = NULL;
    memcpy(&impl, &l, sizeof(impl));
    (void)a->proxy_add_listener(p, impl, d);
}

static void twl_peer_do_offer_(void *d, struct wl_data_offer *o, const char *mime)
{
    TWlPeer *p = (TWlPeer *)d;
    (void)o;
    if (mime != NULL && p->sel_mime_count < 64u) {
        size_t l = strlen(mime);
        if (l >= 159u) l = 159u;
        memcpy(p->sel_mimes[p->sel_mime_count], mime, l);
        p->sel_mimes[p->sel_mime_count][l] = '\0';
        p->sel_mime_count++;
    }
}
static void twl_peer_do_sa_(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static void twl_peer_do_act_(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
typedef struct TWlPeerDoL {
    void (*offer)(void *, struct wl_data_offer *, const char *);
    void (*sa)(void *, struct wl_data_offer *, uint32_t);
    void (*act)(void *, struct wl_data_offer *, uint32_t);
} TWlPeerDoL;
static const TWlPeerDoL twl_peer_do_l_ = { twl_peer_do_offer_, twl_peer_do_sa_, twl_peer_do_act_ };

static void twl_peer_dd_offer_(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
    TWlPeer *p = (TWlPeer *)d;
    (void)dd;
    if (p->pending_offer != NULL) p->api.proxy_destroy((struct wl_proxy *)p->pending_offer);
    p->pending_offer = o;
    p->sel_mime_count = 0u;
    twl_peer_add_l_(&p->api, (struct wl_proxy *)o, &twl_peer_do_l_, p);
}
static void twl_peer_dd_enter_(void *d, struct wl_data_device *dd, uint32_t s, struct wl_surface *sf, twl_fixed_t x, twl_fixed_t y, struct wl_data_offer *o)
{ (void)d; (void)dd; (void)s; (void)sf; (void)x; (void)y; (void)o; }
static void twl_peer_dd_leave_(void *d, struct wl_data_device *dd) { (void)d; (void)dd; }
static void twl_peer_dd_motion_(void *d, struct wl_data_device *dd, uint32_t t, twl_fixed_t x, twl_fixed_t y)
{ (void)d; (void)dd; (void)t; (void)x; (void)y; }
static void twl_peer_dd_drop_(void *d, struct wl_data_device *dd) { (void)d; (void)dd; }
static void twl_peer_dd_sel_(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
    TWlPeer *p = (TWlPeer *)d;
    (void)dd;
    if (p->pending_offer == o) p->pending_offer = NULL;
    if (p->sel_offer != NULL && p->sel_offer != o) p->api.proxy_destroy((struct wl_proxy *)p->sel_offer);
    p->sel_offer = o;
}
typedef struct TWlPeerDdL {
    void (*offer)(void *, struct wl_data_device *, struct wl_data_offer *);
    void (*enter)(void *, struct wl_data_device *, uint32_t, struct wl_surface *, twl_fixed_t, twl_fixed_t, struct wl_data_offer *);
    void (*leave)(void *, struct wl_data_device *);
    void (*motion)(void *, struct wl_data_device *, uint32_t, twl_fixed_t, twl_fixed_t);
    void (*drop)(void *, struct wl_data_device *);
    void (*sel)(void *, struct wl_data_device *, struct wl_data_offer *);
} TWlPeerDdL;
static const TWlPeerDdL twl_peer_dd_l_ = {
    twl_peer_dd_offer_, twl_peer_dd_enter_, twl_peer_dd_leave_, twl_peer_dd_motion_, twl_peer_dd_drop_, twl_peer_dd_sel_
};

static void twl_peer_ds_target_(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }
static void twl_peer_ds_send_(void *d, struct wl_data_source *s, const char *mime, int32_t fd)
{
    TWlPeer *p = (TWlPeer *)d;
    TWlPeerSendMode mode;
    const uint8_t *payload;
    size_t payload_len;
    sigset_t ps, os;
    (void)s; (void)mime;
    (void)lnv_atomic_fetch_add_u32(&p->send_calls, 1u, LNV_ORDER_RELAXED);
    pthread_mutex_lock(&p->mu);
    mode = p->send_mode;
    payload = p->payload;
    payload_len = p->payload_len;
    if (mime != NULL && p->alt_mime != NULL && strcmp(mime, p->alt_mime) == 0) {
        payload = p->alt_payload;
        payload_len = p->alt_payload_len;
    }
    pthread_mutex_unlock(&p->mu);

    sigemptyset(&ps); sigaddset(&ps, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &ps, &os);

    if (mode == TWL_PEER_HANG_PIPE) {
        pthread_mutex_lock(&p->mu);
        if (p->hang_fd_count < 8u) p->hang_fds[p->hang_fd_count++] = fd;
        else close(fd);
        pthread_mutex_unlock(&p->mu);
    } else if (mode == TWL_PEER_DRIP_1BYTE) {
        uint32_t k;
        uint8_t ch = 'A';
        for (k = 0u; k < 2000u; ++k) {
            if (write(fd, &ch, 1u) <= 0) break;
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
        close(fd);
    } else if (mode == TWL_PEER_OVER_64MIB) {
        uint8_t *blk = (uint8_t *)malloc(65536u);
        size_t sent = 0u;
        size_t target = (size_t)LNV_TRANSFER_MAX_BYTES + 131072u;
        if (blk != NULL) {
            memset(blk, 'Z', 65536u);
            while (sent < target) {
                ssize_t w = write(fd, blk, 65536u);
                if (w <= 0) break;
                sent += (size_t)w;
            }
            free(blk);
        }
        close(fd);
    } else {
        size_t off = 0u;
        while (payload != NULL && off < payload_len) {
            ssize_t w = write(fd, payload + off, payload_len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        close(fd);
    }
    {
        struct timespec z = {0, 0};
        (void)sigtimedwait(&ps, NULL, &z);
        pthread_sigmask(SIG_SETMASK, &os, NULL);
    }
}
static void twl_peer_ds_cancelled_(void *d, struct wl_data_source *s)
{ (void)s; (void)lnv_atomic_fetch_add_u32(&((TWlPeer *)d)->cancelled_calls, 1u, LNV_ORDER_RELAXED); }
static void twl_peer_ds_drop_(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void twl_peer_ds_fin_(void *d, struct wl_data_source *s)
{
    TWlPeer *p = (TWlPeer *)d;
    (void)lnv_atomic_fetch_add_u32(&p->dnd_finished_calls, 1u, LNV_ORDER_RELAXED);
    if (lnv_atomic_load_u32(&p->destroy_source_on_finished, LNV_ORDER_ACQUIRE) != 0u) {
        /* KDE mode: peer immediately destroys its wl_data_source when dnd_finished arrives. */
        pthread_mutex_lock(&p->mu);
        if (p->src == s && p->src != NULL) {
            p->api.proxy_marshal((struct wl_proxy *)p->src, 1u /* destroy */);
            p->api.proxy_destroy((struct wl_proxy *)p->src);
            p->src = NULL;
            (void)p->api.display_flush(p->dpy);
        }
        pthread_mutex_unlock(&p->mu);
    }
}
static void twl_peer_ds_act_(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }
typedef struct TWlPeerDsL {
    void (*target)(void *, struct wl_data_source *, const char *);
    void (*send)(void *, struct wl_data_source *, const char *, int32_t);
    void (*cancelled)(void *, struct wl_data_source *);
    void (*drop)(void *, struct wl_data_source *);
    void (*fin)(void *, struct wl_data_source *);
    void (*act)(void *, struct wl_data_source *, uint32_t);
} TWlPeerDsL;
static const TWlPeerDsL twl_peer_ds_l_ = {
    twl_peer_ds_target_, twl_peer_ds_send_, twl_peer_ds_cancelled_,
    twl_peer_ds_drop_, twl_peer_ds_fin_, twl_peer_ds_act_
};

static void twl_peer_reg_global_(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    TWlPeer *p = (TWlPeer *)d;
    if (strcmp(iface, "wl_seat") == 0 && p->seat == NULL) {
        uint32_t bv = ver < 5u ? ver : 5u;
        p->seat = (struct wl_seat *)p->api.proxy_marshal_constructor_versioned(
            (struct wl_proxy *)reg, 0u, p->api.seat_iface, bv, name, "wl_seat", bv, NULL);
    } else if (strcmp(iface, "wl_data_device_manager") == 0 && p->ddm == NULL) {
        uint32_t bv = ver < 3u ? ver : 3u;
        p->ddm = (struct wl_data_device_manager *)p->api.proxy_marshal_constructor_versioned(
            (struct wl_proxy *)reg, 0u, p->api.ddm_iface, bv, name, "wl_data_device_manager", bv, NULL);
    }
}
static void twl_peer_reg_rem_(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
typedef struct TWlPeerRegL {
    void (*global)(void *, struct wl_registry *, uint32_t, const char *, uint32_t);
    void (*rem)(void *, struct wl_registry *, uint32_t);
} TWlPeerRegL;
static const TWlPeerRegL twl_peer_reg_l_ = { twl_peer_reg_global_, twl_peer_reg_rem_ };

static void *twl_peer_thread_(void *arg)
{
    TWlPeer *p = (TWlPeer *)arg;
    int dfd = p->api.display_get_fd(p->dpy);
    while (lnv_atomic_load_u32(&p->running, LNV_ORDER_ACQUIRE) != 0u) {
        struct pollfd pfds[2];
        while (p->api.display_dispatch_pending(p->dpy) > 0) {}
        (void)p->api.display_flush(p->dpy);

        pthread_mutex_lock(&p->mu);
        if (p->read_req) {
            char mime[128];
            bool delay_flag = p->read_delay_ms_flag;
            uint32_t close_early = p->read_close_early;
            LnvPlatform *wake_p = p->read_wake_platform;
            uint8_t *buf = NULL;
            size_t len = 0u;
            memcpy(mime, p->read_mime, sizeof(mime));
            p->read_wake_platform = NULL;
            free(p->read_out);
            p->read_out = NULL;
            p->read_out_len = 0u;
            pthread_mutex_unlock(&p->mu);

            /* Pull the latest wl_data_device.selection event before issuing wl_data_offer.receive. */
            (void)p->api.display_roundtrip(p->dpy);
            if (p->sel_offer != NULL) {
                int fds[2];
                if (pipe2(fds, O_CLOEXEC) == 0) {
                    p->api.proxy_marshal((struct wl_proxy *)p->sel_offer, 1u /* receive */, mime, fds[1]);
                    (void)p->api.display_flush(p->dpy);
                    close(fds[1]);
                    if (close_early) {
                        close(fds[0]);
                    } else {
                        size_t cap = 4096u;
                        buf = (uint8_t *)malloc(cap);
                        if (delay_flag) lnv_sleep_ns(120 * LNV_NS_PER_MS);
                        for (;;) {
                            struct pollfd rp;
                            uint8_t tmp[8192];
                            ssize_t n;
                            rp.fd = fds[0]; rp.events = POLLIN; rp.revents = 0;
                            if (poll(&rp, 1u, 3000) <= 0) break;
                            n = read(fds[0], tmp, sizeof(tmp));
                            if (n <= 0) break;
                            if (buf != NULL) {
                                if (len + (size_t)n > cap) {
                                    while (len + (size_t)n > cap) cap *= 2u;
                                    buf = (uint8_t *)realloc(buf, cap);
                                }
                                if (buf != NULL) {
                                    memcpy(buf + len, tmp, (size_t)n);
                                    len += (size_t)n;
                                }
                            }
                        }
                        close(fds[0]);
                    }
                }
            }
            pthread_mutex_lock(&p->mu);
            p->read_out = buf;
            p->read_out_len = len;
            p->read_req = false;
            pthread_cond_broadcast(&p->cv);
            pthread_mutex_unlock(&p->mu);
            if (wake_p != NULL) lnv_platform_wake(wake_p);
        } else {
            pthread_mutex_unlock(&p->mu);
        }

        if (p->api.display_prepare_read(p->dpy) == 0) {
            pfds[0].fd = dfd; pfds[0].events = POLLIN; pfds[0].revents = 0;
            pfds[1].fd = p->wake_pipe[0]; pfds[1].events = POLLIN; pfds[1].revents = 0;
            if (poll(pfds, 2u, 20) > 0 && (pfds[0].revents & POLLIN) != 0) {
                (void)p->api.display_read_events(p->dpy);
            } else {
                p->api.display_cancel_read(p->dpy);
            }
            if ((pfds[1].revents & POLLIN) != 0) {
                char drain[32];
                while (read(p->wake_pipe[0], drain, sizeof(drain)) > 0) {}
            }
        }
    }
    return NULL;
}

static bool twl_peer_start_(TWlPeer *p, TWlSrv *srv)
{
    memset(p, 0, sizeof(*p));
    p->wake_pipe[0] = p->wake_pipe[1] = -1;
    if (!twl_load_cli_api_(&p->api)) return false;
    if (pipe2(p->wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0) return false;
    p->dpy = p->api.display_connect(srv->sock_name);
    if (p->dpy == NULL) return false;
    p->reg = (struct wl_registry *)p->api.proxy_marshal_constructor_versioned(
        (struct wl_proxy *)p->dpy, 1u, p->api.registry_iface, 1u, NULL);
    twl_peer_add_l_(&p->api, (struct wl_proxy *)p->reg, &twl_peer_reg_l_, p);
    (void)p->api.display_roundtrip(p->dpy);
    if (p->ddm == NULL || p->seat == NULL) return false;
    p->dd = (struct wl_data_device *)p->api.proxy_marshal_constructor_versioned(
        (struct wl_proxy *)p->ddm, 1u, p->api.dd_iface, 3u, NULL, p->seat);
    twl_peer_add_l_(&p->api, (struct wl_proxy *)p->dd, &twl_peer_dd_l_, p);
    (void)p->api.display_roundtrip(p->dpy);
    /* Mark the newest dd's client on the server as peer_client. */
    pthread_mutex_lock(&srv->mu);
    if (srv->dd_count > 0u && srv->dds[srv->dd_count - 1u] != NULL) {
        srv->peer_client = srv->api.resource_get_client(srv->dds[srv->dd_count - 1u]);
    }
    srv->allow_peer_set_selection_any_serial = true;
    pthread_mutex_unlock(&srv->mu);

    pthread_mutex_init(&p->mu, NULL);
    pthread_cond_init(&p->cv, NULL);
    lnv_atomic_store_u32(&p->running, 1u, LNV_ORDER_RELEASE);
    return pthread_create(&p->th, NULL, twl_peer_thread_, p) == 0;
}

static void twl_peer_stop_(TWlPeer *p)
{
    uint32_t i;
    if (lnv_atomic_load_u32(&p->running, LNV_ORDER_ACQUIRE) != 0u) {
        lnv_atomic_store_u32(&p->running, 0u, LNV_ORDER_RELEASE);
        twl_wake_(p->wake_pipe[1]);
        pthread_join(p->th, NULL);
    }
    for (i = 0u; i < p->hang_fd_count; ++i) close(p->hang_fds[i]);
    free(p->read_out);
    if (p->src != NULL) p->api.proxy_destroy((struct wl_proxy *)p->src);
    if (p->sel_offer != NULL) p->api.proxy_destroy((struct wl_proxy *)p->sel_offer);
    if (p->pending_offer != NULL) p->api.proxy_destroy((struct wl_proxy *)p->pending_offer);
    if (p->dd != NULL) p->api.proxy_destroy((struct wl_proxy *)p->dd);
    if (p->ddm != NULL) p->api.proxy_destroy((struct wl_proxy *)p->ddm);
    if (p->seat != NULL) p->api.proxy_destroy((struct wl_proxy *)p->seat);
    if (p->reg != NULL) p->api.proxy_destroy((struct wl_proxy *)p->reg);
    if (p->dpy != NULL) p->api.display_disconnect(p->dpy);
    if (p->wake_pipe[0] >= 0) close(p->wake_pipe[0]);
    if (p->wake_pipe[1] >= 0) close(p->wake_pipe[1]);
    pthread_cond_destroy(&p->cv);
    pthread_mutex_destroy(&p->mu);
}

static uint32_t twl_peer_create_source_(TWlPeer *p, TWlSrv *srv, const char *const *mimes, uint32_t n,
                                        uint32_t actions, bool set_as_selection,
                                        TWlPeerSendMode mode, const uint8_t *payload, size_t payload_len)
{
    uint32_t i, src_idx;
    pthread_mutex_lock(&p->mu);
    p->send_mode = mode;
    p->payload = payload;
    p->payload_len = payload_len;
    p->alt_mime = NULL;
    p->alt_payload = NULL;
    p->alt_payload_len = 0u;
    if (p->src != NULL) {
        p->api.proxy_destroy((struct wl_proxy *)p->src);
        p->src = NULL;
    }
    p->src = (struct wl_data_source *)p->api.proxy_marshal_constructor_versioned(
        (struct wl_proxy *)p->ddm, 0u, p->api.ds_iface, 3u, NULL);
    twl_peer_add_l_(&p->api, (struct wl_proxy *)p->src, &twl_peer_ds_l_, p);
    for (i = 0u; i < n; ++i) {
        p->api.proxy_marshal((struct wl_proxy *)p->src, 0u /* offer */, mimes[i]);
    }
    if (actions != 0u) p->api.proxy_marshal((struct wl_proxy *)p->src, 2u /* set_actions */, actions);
    if (set_as_selection) {
        p->api.proxy_marshal((struct wl_proxy *)p->dd, 1u /* set_selection */, p->src, 1u);
    }
    (void)p->api.display_flush(p->dpy);
    twl_wake_(p->wake_pipe[1]);
    pthread_mutex_unlock(&p->mu);
    lnv_sleep_ns(40 * LNV_NS_PER_MS);
    pthread_mutex_lock(&srv->mu);
    src_idx = srv->source_count > 0u ? srv->source_count - 1u : 0u;
    pthread_mutex_unlock(&srv->mu);
    return src_idx;
}

/* ==== Saved env + LnvPlatform helper ========================================================== */

typedef struct TWlEnvSave {
    char *old_driver;
    char *old_wl;
    char *old_xdg;
    char *old_libdecor;
} TWlEnvSave;

static char *twl_dup_env_(const char *k)
{
    const char *v = getenv(k);
    return v != NULL ? strdup(v) : NULL;
}

static void twl_env_set_(TWlEnvSave *sv, const TWlSrv *srv)
{
    sv->old_driver = twl_dup_env_("SDL_VIDEO_DRIVER");
    sv->old_wl = twl_dup_env_("WAYLAND_DISPLAY");
    sv->old_xdg = twl_dup_env_("XDG_RUNTIME_DIR");
    sv->old_libdecor = twl_dup_env_("SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR");
    setenv("SDL_VIDEO_DRIVER", "wayland", 1);
    setenv("WAYLAND_DISPLAY", srv->sock_name, 1);
    setenv("XDG_RUNTIME_DIR", srv->runtime_dir, 1);
    setenv("SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR", "0", 1);
}

static void twl_env_restore_(TWlEnvSave *sv)
{
    if (sv->old_driver != NULL) { setenv("SDL_VIDEO_DRIVER", sv->old_driver, 1); free(sv->old_driver); }
    else unsetenv("SDL_VIDEO_DRIVER");
    if (sv->old_wl != NULL) { setenv("WAYLAND_DISPLAY", sv->old_wl, 1); free(sv->old_wl); }
    else unsetenv("WAYLAND_DISPLAY");
    if (sv->old_xdg != NULL) { setenv("XDG_RUNTIME_DIR", sv->old_xdg, 1); free(sv->old_xdg); }
    else unsetenv("XDG_RUNTIME_DIR");
    if (sv->old_libdecor != NULL) { setenv("SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR", sv->old_libdecor, 1); free(sv->old_libdecor); }
    else unsetenv("SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR");
}

static void twl_pump_ms_(LnvPlatform *p, uint32_t ms)
{
    int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    LnvEvent ev;
    while (lnv_time_now_ns() < end) {
        while (lnv_platform_poll_event(p, &ev)) {}
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
}

typedef struct TWlReadCap {
    bool called;
    LnvResult result;
    char type[128];
    uint8_t *data;
    size_t size;
} TWlReadCap;

static void twl_read_cb_(void *user, LnvResult res, const char *type, const uint8_t *data, size_t size)
{
    TWlReadCap *c = (TWlReadCap *)user;
    c->called = true;
    c->result = res;
    if (type != NULL) snprintf(c->type, sizeof(c->type), "%s", type);
    free(c->data);
    c->data = NULL;
    c->size = size;
    if (data != NULL && size > 0u) {
        c->data = (uint8_t *)malloc(size);
        if (c->data != NULL) memcpy(c->data, data, size);
    }
}

typedef struct TWlOfferSt {
    uint32_t provide_calls;
    uint32_t make_files_calls;
    uint32_t release_calls;
} TWlOfferSt;

static LnvResult twl_offer_provide_(void *user, const char *type, LnvStrBuf *out)
{
    TWlOfferSt *st = (TWlOfferSt *)user;
    st->provide_calls++;
    if (strcmp(type, "text/uri-list") == 0) {
        return lnv_strbuf_append_cstr(out, "file:///tmp/wl-lazy-a.txt\r\n");
    }
    return lnv_strbuf_append_cstr(out, "lazy-wayland-payload");
}
static LnvResult twl_offer_make_files_(void *user)
{
    ((TWlOfferSt *)user)->make_files_calls++;
    return LNV_OK;
}
static void twl_offer_release_(void *user)
{
    ((TWlOfferSt *)user)->release_calls++;
}

/* ==== Test 1: Serial/focus gating, roundtrip, stale cancelled, non-blocking send, flush ======= */

static void test_wayland_clip_serial_and_roundtrip(void)
{
    /* 1a. No seat -> LNV_ERR_UNSUPPORTED (matches weston headless behavior). */
    {
        TWlSrv srv;
        TWlEnvSave sv;
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        if (!twl_srv_start_(&srv, true)) {
            printf("  [skip] libwayland-server.so.0 unavailable\n");
            return;
        }
        twl_env_set_(&sv, &srv);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_text(p, "no-seat"), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_flush(p), LNV_ERR_UNSUPPORTED);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        twl_env_restore_(&sv);
        twl_srv_stop_(&srv);
    }

    /* 1b. With seat: unfocused/no-serial -> LNV_ERR_PRECONDITION; compositor reject -> LNV_ERR_PRECONDITION;
     *     focused + valid serial -> LNV_OK, 2nd client reads text/binary/512 KiB, stale cancelled ignored,
     *     non-blocking send + early close does not block or SIGPIPE. */
    {
        TWlSrv srv;
        TWlPeer peer;
        TWlEnvSave sv;
        LnvTrackingAllocator tr;
        LnvAllocStats ast;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvPlatformWindow *w = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
        TWlSrvCmd cmd;

        LNV_REQUIRE(twl_srv_start_(&srv, false));
        twl_env_set_(&sv, &srv);
        lnv_tracking_allocator_init(&tr, NULL);
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        wd.width = 320; wd.height = 200; wd.title = "wl-clip";
        LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
        twl_pump_ms_(p, 60u);
        LNV_REQUIRE(twl_peer_start_(&peer, &srv));

        /* Unfocused / no input serial -> must return LNV_ERR_PRECONDITION (NOT pretend LNV_OK). */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_text(p, "unfocused"), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_flush(p), LNV_ERR_UNSUPPORTED);

        /* Focus window -> real wl_keyboard.enter serial arrives. */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_FOCUS_SURFACE;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);

        /* Compositor rejects serial with immediate cancelled -> LNV_ERR_PRECONDITION. */
        pthread_mutex_lock(&srv.mu);
        srv.reject_next_selection = true;
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_text(p, "rejected"), LNV_ERR_PRECONDITION);

        /* Valid serial -> LNV_OK; own read + 2nd client read both match. */
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "hello-wayland"));
        {
            LnvStrBuf sb;
            uint8_t *pdata = NULL;
            size_t plen = 0u;
            lnv_strbuf_init(&sb, &tr.iface);
            LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &sb));
            LNV_CHECK(sb.len == 13u && memcmp(sb.data, "hello-wayland", 13u) == 0);
            lnv_strbuf_destroy(&sb);

            /* 2nd client reads over real SCM_RIGHTS pipe while we pump our main loop. */
            {
                /* Kick peer read asynchronously? Peer blocks in poll up to 3s while our main thread pumps?
                 * Launch a tiny helper? No: twl_peer_read_selection_ runs on peer thread, wait — while it
                 * waits for our send, we need to pump our platform so our send handler responds! */
                int64_t end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
                pthread_mutex_lock(&peer.mu);
                snprintf(peer.read_mime, sizeof(peer.read_mime), "%s", "text/plain;charset=utf-8");
                peer.read_delay_ms_flag = false;
                peer.read_close_early = 0u;
                peer.read_req = true;
                twl_wake_(peer.wake_pipe[1]);
                pthread_mutex_unlock(&peer.mu);
                while (lnv_time_now_ns() < end) {
                    LnvEvent ev;
                    while (lnv_platform_poll_event(p, &ev)) {}
                    pthread_mutex_lock(&peer.mu);
                    if (!peer.read_req) {
                        pdata = peer.read_out; plen = peer.read_out_len;
                        peer.read_out = NULL; peer.read_out_len = 0u;
                        pthread_mutex_unlock(&peer.mu);
                        break;
                    }
                    pthread_mutex_unlock(&peer.mu);
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
            }
            LNV_CHECK(pdata != NULL && plen == 13u && memcmp(pdata, "hello-wayland", 13u) == 0);
            free(pdata);
        }

        /* Stale cancelled guard: clear() then immediately set_text("fresh") must NOT lose "fresh". */
        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        cmd.kind = TWL_CMD_SEND_KEY;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 30u);
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "fresh-after-clear"));
        twl_pump_ms_(p, 50u);
        {
            LnvStrBuf sb;
            lnv_strbuf_init(&sb, &tr.iface);
            LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &sb));
            LNV_CHECK(sb.len == 17u && memcmp(sb.data, "fresh-after-clear", 17u) == 0);
            lnv_strbuf_destroy(&sb);
        }

        /* 512 KiB non-blocking write with slow peer reader + early close (no UI stall, no SIGPIPE). */
        {
            const size_t big_sz = 512u * 1024u;
            uint8_t *big = (uint8_t *)malloc(big_sz);
            LnvClipboardItem it;
            uint32_t k;
            LNV_REQUIRE(big != NULL);
            for (k = 0u; k < big_sz; ++k) big[k] = (uint8_t)(k * 31u + 7u);
            it.mime_type = "application/octet-stream";
            it.data = big;
            it.size = big_sz;
            LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
            twl_pump_ms_(p, 40u);

            /* Slow reader (120ms delay before reading): our poll must stay < 30ms per call! */
            {
                int64_t end = lnv_time_now_ns() + 3000LL * LNV_NS_PER_MS;
                int64_t max_poll = 0;
                uint8_t *got = NULL;
                size_t got_len = 0u;
                pthread_mutex_lock(&peer.mu);
                snprintf(peer.read_mime, sizeof(peer.read_mime), "%s", "application/octet-stream");
                peer.read_delay_ms_flag = true;
                peer.read_close_early = 0u;
                peer.read_req = true;
                twl_wake_(peer.wake_pipe[1]);
                pthread_mutex_unlock(&peer.mu);
                while (lnv_time_now_ns() < end) {
                    LnvEvent ev;
                    int64_t t0 = lnv_time_now_ns();
                    while (lnv_platform_poll_event(p, &ev)) {}
                    int64_t dt = lnv_time_now_ns() - t0;
                    if (dt > max_poll) max_poll = dt;
                    pthread_mutex_lock(&peer.mu);
                    if (!peer.read_req) {
                        got = peer.read_out; got_len = peer.read_out_len;
                        peer.read_out = NULL; peer.read_out_len = 0u;
                        pthread_mutex_unlock(&peer.mu);
                        break;
                    }
                    pthread_mutex_unlock(&peer.mu);
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
                LNV_CHECK(max_poll < 50LL * LNV_NS_PER_MS);
                LNV_CHECK(got != NULL && got_len == big_sz && memcmp(got, big, big_sz) == 0);
                free(got);
            }

            /* Peer closes pipe immediately without reading -> must NOT die from SIGPIPE. */
            {
                int64_t end = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
                pthread_mutex_lock(&peer.mu);
                snprintf(peer.read_mime, sizeof(peer.read_mime), "%s", "application/octet-stream");
                peer.read_delay_ms_flag = false;
                peer.read_close_early = 1u;
                peer.read_req = true;
                twl_wake_(peer.wake_pipe[1]);
                pthread_mutex_unlock(&peer.mu);
                while (lnv_time_now_ns() < end) {
                    LnvEvent ev;
                    while (lnv_platform_poll_event(p, &ev)) {}
                    pthread_mutex_lock(&peer.mu);
                    if (!peer.read_req) { pthread_mutex_unlock(&peer.mu); break; }
                    pthread_mutex_unlock(&peer.mu);
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
                twl_pump_ms_(p, 60u);
            }
            free(big);
        }

        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
        twl_peer_stop_(&peer);
        lnv_platform_window_destroy(w);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &ast);
        LNV_CHECK_EQ_U64(ast.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
        twl_env_restore_(&sv);
        twl_srv_stop_(&srv);
    }
}

/* ==== Test 2: Lazy set_offer & non-blocking read_async + cancel =============================== */

static void test_wayland_clip_lazy_and_async(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlOfferSt ost;
    static const char *const k_types[] = {"text/plain", "text/uri-list"};

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-lazy";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 60u);

    /* 2a. Lazy set_offer: provide NOT called at copy time; called ONLY on paste; make_files on uri-list. */
    memset(&ost, 0, sizeof(ost));
    {
        LnvDataOffer offer = lnv_data_offer_default();
        offer.types = k_types;
        offer.type_count = 2u;
        offer.provide = twl_offer_provide_;
        offer.make_files = twl_offer_make_files_;
        offer.release = twl_offer_release_;
        offer.user = &ost;
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &offer));
        LNV_CHECK_EQ_U64(ost.provide_calls, 0u);
        LNV_CHECK_EQ_U64(ost.make_files_calls, 0u);
        LNV_CHECK_EQ_U64(ost.release_calls, 0u);

        /* Peer asks for text/plain -> provide called once, make_files still 0. */
        {
            int64_t end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
            uint8_t *got = NULL;
            size_t got_len = 0u;
            pthread_mutex_lock(&peer.mu);
            snprintf(peer.read_mime, sizeof(peer.read_mime), "%s", "text/plain");
            peer.read_delay_ms_flag = false; peer.read_close_early = 0u; peer.read_req = true;
            twl_wake_(peer.wake_pipe[1]);
            pthread_mutex_unlock(&peer.mu);
            while (lnv_time_now_ns() < end) {
                LnvEvent ev;
                while (lnv_platform_poll_event(p, &ev)) {}
                pthread_mutex_lock(&peer.mu);
                if (!peer.read_req) {
                    got = peer.read_out; got_len = peer.read_out_len;
                    peer.read_out = NULL; peer.read_out_len = 0u;
                    pthread_mutex_unlock(&peer.mu);
                    break;
                }
                pthread_mutex_unlock(&peer.mu);
                lnv_sleep_ns(5 * LNV_NS_PER_MS);
            }
            LNV_CHECK(got != NULL && got_len == 20u && memcmp(got, "lazy-wayland-payload", 20u) == 0);
            free(got);
            LNV_CHECK_EQ_U64(ost.provide_calls, 1u);
            LNV_CHECK_EQ_U64(ost.make_files_calls, 0u);
        }

        /* Peer asks for text/uri-list -> make_files called once. */
        {
            int64_t end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
            uint8_t *got = NULL;
            size_t got_len = 0u;
            pthread_mutex_lock(&peer.mu);
            snprintf(peer.read_mime, sizeof(peer.read_mime), "%s", "text/uri-list");
            peer.read_delay_ms_flag = false; peer.read_close_early = 0u; peer.read_req = true;
            twl_wake_(peer.wake_pipe[1]);
            pthread_mutex_unlock(&peer.mu);
            while (lnv_time_now_ns() < end) {
                LnvEvent ev;
                while (lnv_platform_poll_event(p, &ev)) {}
                pthread_mutex_lock(&peer.mu);
                if (!peer.read_req) {
                    got = peer.read_out; got_len = peer.read_out_len;
                    peer.read_out = NULL; peer.read_out_len = 0u;
                    pthread_mutex_unlock(&peer.mu);
                    break;
                }
                pthread_mutex_unlock(&peer.mu);
                lnv_sleep_ns(5 * LNV_NS_PER_MS);
            }
            LNV_CHECK(got != NULL && got_len > 10u);
            free(got);
            LNV_CHECK_EQ_U64(ost.make_files_calls, 1u);
        }
    }

    /* 2b. Peer takes over clipboard -> our lazy offer is released; read_async reads peer's wildcard image/png. */
    {
        static const char *const k_pmimes[] = {"image/png", "text/plain"};
        static const uint8_t k_png[] = {0x89, 'P', 'N', 'G', 1, 2, 3, 4};
        TWlReadCap cap;
        uint64_t rid = 0u;
        int64_t end;
        (void)twl_peer_create_source_(&peer, &srv, k_pmimes, 2u, 0u, true, TWL_PEER_NORMAL, k_png, sizeof(k_png));
        twl_pump_ms_(p, 60u);
        LNV_CHECK_EQ_U64(ost.release_calls, 1u);

        memset(&cap, 0, sizeof(cap));
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "image/*", twl_read_cb_, &cap, &rid));
        end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        while (!cap.called && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {}
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(cap.called && cap.result == LNV_OK);
        LNV_CHECK(strcmp(cap.type, "image/png") == 0);
        LNV_CHECK(cap.size == sizeof(k_png) && cap.data != NULL && memcmp(cap.data, k_png, sizeof(k_png)) == 0);
        free(cap.data);
    }

    /* 2c. cancel_read on a hanging peer cancels immediately with LNV_ERR_CANCELLED. */
    {
        static const char *const k_hmimes[] = {"text/plain"};
        TWlReadCap cap;
        uint64_t rid = 0u;
        int64_t end;
        (void)twl_peer_create_source_(&peer, &srv, k_hmimes, 1u, 0u, true, TWL_PEER_HANG_PIPE, NULL, 0u);
        twl_pump_ms_(p, 60u);
        memset(&cap, 0, sizeof(cap));
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/plain", twl_read_cb_, &cap, &rid));
        twl_pump_ms_(p, 30u);
        LNV_CHECK(!cap.called);
        LNV_CHECK_OK(lnv_platform_clipboard_cancel_read(p, rid));
        end = lnv_time_now_ns() + 500LL * LNV_NS_PER_MS;
        while (!cap.called && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {}
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(cap.called && cap.result == LNV_ERR_CANCELLED);
        free(cap.data);
    }

    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 3: Untrusted clipboard peers (hang 5s, 1-byte drip, >64 MiB, 300 MIMEs, bad MIMEs, vanishing offer) == */

static void test_wayland_clip_untrusted_peers(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-untrust-clip";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 60u);

    /* 3a. 300 MIME types -> capped at LNV_TRANSFER_MAX_TYPES (64). */
    {
        char mbufs[300][32];
        const char *mimes[300];
        uint32_t i, cnt = 0u;
        LnvStrBuf list;
        for (i = 0u; i < 300u; ++i) {
            snprintf(mbufs[i], sizeof(mbufs[i]), "application/x-t%03u", (unsigned)i);
            mimes[i] = mbufs[i];
        }
        (void)twl_peer_create_source_(&peer, &srv, mimes, 300u, 0u, true, TWL_PEER_NORMAL, (const uint8_t *)"ok", 2u);
        twl_pump_ms_(p, 60u);
        lnv_strbuf_init(&list, NULL);
        LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &list, &cnt));
        LNV_CHECK_EQ_U64(cnt, LNV_TRANSFER_MAX_TYPES);
        lnv_strbuf_destroy(&list);
    }

    /* 3b. Overlong (>128 B) and control-char MIME names skipped cleanly; valid MIME still works. */
    {
        char long_mime[220];
        const char *bad_mimes[4];
        LnvStrBuf list;
        uint32_t cnt = 0u;
        memcpy(long_mime, "application/", 12u);
        memset(long_mime + 12u, 'a', 200u);
        long_mime[212] = '\0';
        bad_mimes[0] = long_mime;
        bad_mimes[1] = "text/plain\r\ninjected";
        bad_mimes[2] = "bad\x01/type";
        bad_mimes[3] = "text/plain";
        (void)twl_peer_create_source_(&peer, &srv, bad_mimes, 4u, 0u, true, TWL_PEER_NORMAL, (const uint8_t *)"clean", 5u);
        twl_pump_ms_(p, 60u);
        lnv_strbuf_init(&list, NULL);
        LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &list, &cnt));
        LNV_CHECK_EQ_U64(cnt, 1u);
        lnv_strbuf_destroy(&list);
        lnv_strbuf_init(&list, NULL);
        LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &list));
        LNV_CHECK(list.len == 5u && memcmp(list.data, "clean", 5u) == 0);
        lnv_strbuf_destroy(&list);
    }

    /* 3c. 1-byte drip -> aborted cleanly with LNV_ERR_TIMEOUT well under 5s. */
    {
        static const char *const k_m[] = {"application/octet-stream"};
        TWlReadCap cap;
        uint64_t rid = 0u;
        int64_t t0 = lnv_time_now_ns(), end = t0 + 5000LL * LNV_NS_PER_MS;
        (void)twl_peer_create_source_(&peer, &srv, k_m, 1u, 0u, true, TWL_PEER_DRIP_1BYTE, NULL, 0u);
        twl_pump_ms_(p, 60u);
        memset(&cap, 0, sizeof(cap));
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "application/octet-stream", twl_read_cb_, &cap, &rid));
        while (!cap.called && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {}
            lnv_sleep_ns(1 * LNV_NS_PER_MS);
        }
        LNV_CHECK(cap.called && cap.result == LNV_ERR_TIMEOUT);
        free(cap.data);
    }

    /* 3d. >64 MiB payload -> rejected with LNV_ERR_LIMIT_EXCEEDED, no truncation. */
    {
        static const char *const k_m[] = {"application/octet-stream"};
        TWlReadCap cap;
        uint64_t rid = 0u;
        int64_t end = lnv_time_now_ns() + 10000LL * LNV_NS_PER_MS;
        (void)twl_peer_create_source_(&peer, &srv, k_m, 1u, 0u, true, TWL_PEER_OVER_64MIB, NULL, 0u);
        twl_pump_ms_(p, 60u);
        memset(&cap, 0, sizeof(cap));
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "application/octet-stream", twl_read_cb_, &cap, &rid));
        while (!cap.called && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {}
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(cap.called && cap.result == LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(cap.size, 0u);
        free(cap.data);
    }

    /* 3e. Offer vanishes mid-way (selection cleared while hanging read is active) -> clean completion/no UAF. */
    {
        static const char *const k_m[] = {"text/plain"};
        TWlReadCap cap;
        uint64_t rid = 0u;
        int64_t end;
        (void)twl_peer_create_source_(&peer, &srv, k_m, 1u, 0u, true, TWL_PEER_HANG_PIPE, NULL, 0u);
        twl_pump_ms_(p, 60u);
        memset(&cap, 0, sizeof(cap));
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/plain", twl_read_cb_, &cap, &rid));
        twl_pump_ms_(p, 40u);
        /* Selection disappears mid-read; peer closes its hanging fd cleanly. */
        cmd.kind = TWL_CMD_CLEAR_SELECTION_OFFER;
        twl_srv_exec_(&srv, cmd);
        {
            uint32_t k;
            pthread_mutex_lock(&peer.mu);
            for (k = 0u; k < peer.hang_fd_count; ++k) { close(peer.hang_fds[k]); }
            peer.hang_fd_count = 0u;
            pthread_mutex_unlock(&peer.mu);
        }
        end = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
        while (!cap.called && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {}
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(cap.called);
        free(cap.data);
    }

    /* 3f. Never closes pipe -> 5s idle timeout without blocking UI loop, does NOT steal selection (KI-2061). */
    {
        static const char *const k_m[] = {"text/plain"};
        TWlReadCap cap;
        uint64_t rid = 0u;
        int64_t t0 = lnv_time_now_ns(), end = t0 + 7000LL * LNV_NS_PER_MS;
        int64_t max_poll = 0;
        uint32_t prev_set_sel;
        (void)twl_peer_create_source_(&peer, &srv, k_m, 1u, 0u, true, TWL_PEER_HANG_PIPE, NULL, 0u);
        twl_pump_ms_(p, 60u);
        prev_set_sel = srv.set_selection_calls;
        memset(&cap, 0, sizeof(cap));
        LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/plain", twl_read_cb_, &cap, &rid));
        while (!cap.called && lnv_time_now_ns() < end) {
            LnvEvent ev;
            int64_t p0 = lnv_time_now_ns();
            while (lnv_platform_poll_event(p, &ev)) {}
            int64_t dt = lnv_time_now_ns() - p0;
            if (dt > max_poll) max_poll = dt;
            lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        LNV_CHECK(cap.called && cap.result == LNV_ERR_TIMEOUT);
        LNV_CHECK(max_poll < 50LL * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(srv.set_selection_calls, prev_set_sel);
        free(cap.data);
    }

    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 4 & 5: Incoming DnD (OVER/LEAVE/DROP, file COPY-only, legacy untouched, untrusted) = */

typedef struct TWlDropCap {
    uint32_t over_count;
    uint32_t leave_count;
    uint32_t drop_count;
    LnvAtomicU32 over_atomic;
    LnvAtomicU32 drop_atomic;
    LnvDragAction last_allowed;
    LnvDragAction last_proposed;
    LnvDragAction drop_proposed;
    LnvVec2 drop_pos;
    uint32_t last_type_count;
    char last_types[8][64];
    LnvDragAction reply_action;
    bool follow_proposed;
    uint32_t reply_type;
    LnvDragAction drop_reply_action;
    LnvResult drop_result;
    char drop_type[64];
    uint8_t *drop_data;
    size_t drop_len;
    uint32_t file_count;
    uint32_t skipped;
    char first_file[128];
    void *last_session;
} TWlDropCap;

static void twl_drop_fn_(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    TWlDropCap *c = (TWlDropCap *)user;
    uint32_t i;
    if (in->phase == LNV_DROP_PHASE_OVER) {
        c->over_count++;
        (void)lnv_atomic_fetch_add_u32(&c->over_atomic, 1u, LNV_ORDER_RELEASE);
        c->last_allowed = in->allowed;
        c->last_proposed = in->proposed;
        c->last_session = in->session;
        c->last_type_count = in->type_count;
        for (i = 0u; i < in->type_count && i < 8u; ++i) {
            snprintf(c->last_types[i], sizeof(c->last_types[i]), "%s", in->types[i]);
        }
        out->action = c->follow_proposed ? in->proposed : c->reply_action;
        out->type = c->reply_type;
    } else if (in->phase == LNV_DROP_PHASE_LEAVE) {
        c->leave_count++;
    } else if (in->phase == LNV_DROP_PHASE_DROP) {
        c->drop_count++;
        c->drop_proposed = in->proposed;
        c->drop_pos = in->position;
        c->drop_result = in->result;
        c->last_session = in->session;
        if (in->type != NULL) snprintf(c->drop_type, sizeof(c->drop_type), "%s", in->type);
        free(c->drop_data);
        c->drop_data = NULL;
        c->drop_len = in->data_size;
        if (in->data != NULL && in->data_size > 0u) {
            c->drop_data = (uint8_t *)malloc(in->data_size);
            if (c->drop_data != NULL) memcpy(c->drop_data, in->data, in->data_size);
        }
        c->file_count = in->file_count;
        c->skipped = in->skipped;
        if (in->file_count > 0u && in->files != NULL && in->files[0] != NULL) {
            snprintf(c->first_file, sizeof(c->first_file), "%s", in->files[0]);
        }
        out->action = c->drop_reply_action;
        (void)lnv_atomic_fetch_add_u32(&c->drop_atomic, 1u, LNV_ORDER_RELEASE);
    }
}

static void test_wayland_drop_in_and_legacy(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlDropCap cap;

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-drop";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));

    /* 4a. Without set_drop_handler: legacy LNV_EVENT_DROP_* events work unchanged. */
    {
        static const char *const k_m[] = {"text/plain;charset=utf-8"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"legacy-drop", 11u);
        bool saw_pos = false, saw_txt = false, saw_done = false;
        int64_t end;
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 40; cmd.y = 50; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        cmd.kind = TWL_CMD_DND_MOTION; cmd.x = 60;   /* hardly any drag comes without */
        twl_srv_exec_(&srv, cmd);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        end = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
        while (!saw_done && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_DROP_POSITION) saw_pos = true;
                if (ev.type == LNV_EVENT_DROP_TEXT && ev.u.drop.text != NULL &&
                    strcmp(ev.u.drop.text, "legacy-drop") == 0) saw_txt = true;
                if (ev.type == LNV_EVENT_DROP_COMPLETE) saw_done = true;
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(saw_pos && saw_txt && saw_done);
    }

    /* 4b. Install drop handler: OVER -> motion -> accept custom MIME (wins AFTER SDL!) -> DROP -> finish(). */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_MOVE;
    cap.reply_type = 0u;
    cap.drop_reply_action = LNV_DRAG_ACTION_MOVE;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));
    {
        static const char *const k_m[] = {"application/x-custom", "text/plain"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 2u, 3u /* COPY|MOVE */, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"custom-bytes", 12u);
        uint32_t fin_before = srv.dnd_finish_count;
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 60; cmd.y = 70; cmd.actions = 3u; cmd.action = 2u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK(cap.over_count >= 1u);
        LNV_CHECK_EQ_U64(cap.last_allowed, (uint32_t)(LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE));

        cmd.kind = TWL_CMD_DND_MOTION; cmd.x = 80; cmd.y = 90; cmd.action = 2u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        /* Our reply MUST win AFTER SDL's wl_data_device (SDL doesn't accept application/x-custom or MOVE). */
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK(strcmp(srv.last_dnd_accept_mime, "application/x-custom") == 0);
        LNV_CHECK_EQ_U64(srv.last_dnd_pref, 2u /* MOVE */);
        pthread_mutex_unlock(&srv.mu);

        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_len == 12u && cap.drop_data != NULL && memcmp(cap.drop_data, "custom-bytes", 12u) == 0);
        LNV_CHECK_EQ_U64(srv.dnd_finish_count, fin_before + 1u);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    /* 4c. External files: MOVE stripped from allowed (only COPY allowed), URIs decoded cleanly. */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    cap.reply_type = 0u;
    cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
    {
        static const char *const k_m[] = {"text/uri-list"};
        static const char k_uris[] = "file:///tmp/one.txt\r\nhttp://remote.example/skip\r\nfile:///tmp/two.txt\r\n";
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 3u /* COPY|MOVE */, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)k_uris, strlen(k_uris));
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 20; cmd.y = 30; cmd.actions = 3u; cmd.action = 2u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK((cap.last_allowed & LNV_DRAG_ACTION_MOVE) == 0u);
        LNV_CHECK((cap.last_allowed & LNV_DRAG_ACTION_COPY) != 0u);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK_EQ_U64(cap.file_count, 2u);
        LNV_CHECK_EQ_U64(cap.skipped, 1u);
        LNV_CHECK(strcmp(cap.first_file, "/tmp/one.txt") == 0);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    /* 4d. OVER -> LEAVE without DROP. */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    {
        static const char *const k_m[] = {"text/plain"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false, TWL_PEER_NORMAL, (const uint8_t *)"x", 1u);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 10; cmd.y = 10; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        cmd.kind = TWL_CMD_DND_LEAVE;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        LNV_CHECK_EQ_U64(cap.leave_count, 1u);
        LNV_CHECK_EQ_U64(cap.drop_count, 0u);
    }

    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

static void test_wayland_drop_in_untrusted_peers(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlDropCap cap;

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-untrust-drop";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    memset(&cap, 0, sizeof(cap));
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));

    /* 5a. Spurious LEAVE right after DROP + late messages AFTER finish(): zero protocol errors! */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
    {
        static const char *const k_m[] = {"text/plain"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"after-leave", 11u);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 20; cmd.y = 20; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        cmd.kind = TWL_CMD_DND_LEAVE; /* spurious leave after drop */
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_U64(cap.leave_count, 0u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_len == 11u && cap.drop_data != NULL && memcmp(cap.drop_data, "after-leave", 11u) == 0);
        free(cap.drop_data);
        cap.drop_data = NULL;

        /* Late motion/drop/leave AFTER finish() must NOT cause a Wayland protocol error. */
        cmd.kind = TWL_CMD_DND_LATE_AFTER_FINISH;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    }

    /* 5b. Refused drop -> finish() MUST NOT be called (0 protocol errors). */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_NONE;
    {
        static const char *const k_m[] = {"text/plain"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false, TWL_PEER_NORMAL, (const uint8_t *)"no", 2u);
        uint32_t fin_before = srv.dnd_finish_count;
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 20; cmd.y = 20; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK_EQ_U64(cap.drop_count, 0u);
        LNV_CHECK_EQ_U64(srv.dnd_finish_count, fin_before);
        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    }

    /* 5c. 1-byte drip during DROP -> DROP receives LNV_ERR_TIMEOUT, finish() NOT called, 0 protocol errors. */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
    {
        static const char *const k_m[] = {"application/octet-stream"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false, TWL_PEER_DRIP_1BYTE, NULL, 0u);
        int64_t end = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 20; cmd.y = 20; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        while (cap.drop_count == 0u && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {}
            lnv_sleep_ns(1 * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_ERR_TIMEOUT);
        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    /* 5d. >64 MiB during DROP -> DROP receives LNV_ERR_LIMIT_EXCEEDED, 0 protocol errors. */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
    {
        static const char *const k_m[] = {"application/octet-stream"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false, TWL_PEER_OVER_64MIB, NULL, 0u);
        int64_t end = lnv_time_now_ns() + 10000LL * LNV_NS_PER_MS;
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 20; cmd.y = 20; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        while (cap.drop_count == 0u && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {}
            lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(cap.drop_len, 0u);
        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 6: KI-1096 Wayland xdg_activation_v1 (token request, raise, env cleanup, missing protocol) ==== */

static void test_wayland_window_raise_activation(void)
{
    /* 6a. Compositor WITHOUT xdg_activation_v1: non-empty token -> LNV_ERR_UNSUPPORTED, NULL -> LNV_OK. */
    {
        TWlSrv srv;
        TWlEnvSave sv;
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvPlatformWindow *w = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
        if (!twl_srv_start_ex_(&srv, false, false)) {
            printf("  [skip] libwayland-server.so.0 unavailable\n");
            return;
        }
        twl_env_set_(&sv, &srv);
        unsetenv("XDG_ACTIVATION_TOKEN");
        unsetenv("DESKTOP_STARTUP_ID");
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        wd.width = 200; wd.height = 160; wd.title = "WL-NoAct";
        LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
        twl_pump_ms_(p, 40u);

        LNV_CHECK_EQ_INT(lnv_platform_window_raise(p, w, "tok-no-proto"), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_OK(lnv_platform_window_raise(p, w, NULL));

        lnv_platform_window_destroy(w);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        twl_env_restore_(&sv);
        twl_srv_stop_(&srv);
    }

    /* 6b. Compositor WITH xdg_activation_v1: second instance forwards env token OR requests a token,
     * unsets consumed env var, and primary raises its window via xdg_activation_v1.activate. */
    {
        TWlSrv srv;
        TWlEnvSave sv;
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvPlatformWindow *w = NULL;
        LnvSingleInstance *primary = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
        LnvSingleInstanceDesc sid = lnv_single_instance_desc_default();
        bool is_primary = false;
        char app_id[64];
        const char *argv1[] = {"app", "/tmp/doc1.txt"};
        const char *argv2[] = {"app", "/tmp/doc2.txt"};

        if (!twl_srv_start_ex_(&srv, false, true)) return;
        twl_env_set_(&sv, &srv);
        unsetenv("XDG_ACTIVATION_TOKEN");
        unsetenv("DESKTOP_STARTUP_ID");
        snprintf(app_id, sizeof(app_id), "lnv.ki1096.wl.%d", (int)getpid());

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        sid.app_id = app_id;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sid, &primary, &is_primary) == LNV_OK);
        LNV_REQUIRE(is_primary && primary != NULL);

        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        LNV_REQUIRE(lnv_single_instance_attach_platform(primary, p) == LNV_OK);
        wd.width = 240; wd.height = 180; wd.title = "WL-Act";
        LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
        twl_pump_ms_(p, 50u);
        {
            uint32_t act_base = srv.act_activate_calls;
            uint32_t tok_base = srv.act_token_requests;

            /* Case 1: Second instance has XDG_ACTIVATION_TOKEN in env -> forwards it AND unsets env var. */
            {
                LnvSingleInstance *sec = NULL;
                bool sec_primary = true;
                LnvSingleInstanceDesc sd2 = lnv_single_instance_desc_default();
                bool got_open = false;
                char got_tok[280];
                int64_t end;
                got_tok[0] = '\0';
                setenv("XDG_ACTIVATION_TOKEN", "wl-env-tok-42", 1);
                sd2.app_id = app_id;
                sd2.argc = 2;
                sd2.argv = argv1;
                LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd2, &sec, &sec_primary));
                LNV_CHECK(!sec_primary && sec == NULL);
                LNV_CHECK(getenv("XDG_ACTIVATION_TOKEN") == NULL);

                end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
                while (!got_open && lnv_time_now_ns() < end) {
                    LnvEvent ev;
                    while (lnv_platform_poll_event(p, &ev)) {
                        if (ev.type == LNV_EVENT_OPEN_FILES) {
                            got_open = true;
                            if (ev.u.open_files.activation_token != NULL) {
                                snprintf(got_tok, sizeof(got_tok), "%s", ev.u.open_files.activation_token);
                            }
                        }
                    }
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
                LNV_CHECK(got_open);
                LNV_CHECK(strcmp(got_tok, "wl-env-tok-42") == 0);
                LNV_CHECK_OK(lnv_platform_window_raise(p, w, got_tok));
                twl_pump_ms_(p, 40u);
                LNV_CHECK_EQ_U64(srv.act_activate_calls, act_base + 1u);
                LNV_CHECK(strcmp(srv.last_act_token, "wl-env-tok-42") == 0);
                LNV_CHECK(srv.last_act_surface != NULL);
            }

            /* Case 2: Second instance has NO env token -> requests token via xdg_activation_v1, forwards it,
             * and primary activates using that minted token. */
            {
                LnvSingleInstance *sec = NULL;
                bool sec_primary = true;
                LnvSingleInstanceDesc sd2 = lnv_single_instance_desc_default();
                bool got_open = false;
                char got_tok[280];
                char exp_minted[64];
                int64_t end;
                got_tok[0] = '\0';
                snprintf(exp_minted, sizeof(exp_minted), "srv-minted-tok-%u", (unsigned)(tok_base + 1u));
                unsetenv("XDG_ACTIVATION_TOKEN");
                unsetenv("DESKTOP_STARTUP_ID");
                sd2.app_id = app_id;
                sd2.argc = 2;
                sd2.argv = argv2;
                LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd2, &sec, &sec_primary));
                LNV_CHECK(!sec_primary && sec == NULL);
                LNV_CHECK_EQ_U64(srv.act_token_requests, tok_base + 1u);
                LNV_CHECK(strcmp(srv.last_act_app_id, app_id) == 0);

                end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
                while (!got_open && lnv_time_now_ns() < end) {
                    LnvEvent ev;
                    while (lnv_platform_poll_event(p, &ev)) {
                        if (ev.type == LNV_EVENT_OPEN_FILES) {
                            got_open = true;
                            if (ev.u.open_files.activation_token != NULL) {
                                snprintf(got_tok, sizeof(got_tok), "%s", ev.u.open_files.activation_token);
                            }
                        }
                    }
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
                LNV_CHECK(got_open);
                LNV_CHECK(strcmp(got_tok, exp_minted) == 0);
                LNV_CHECK_OK(lnv_platform_window_raise(p, w, got_tok));
                twl_pump_ms_(p, 40u);
                LNV_CHECK_EQ_U64(srv.act_activate_calls, act_base + 2u);
                LNV_CHECK(strcmp(srv.last_act_token, exp_minted) == 0);
            }

            /* Case 3: Direct raise on primary with matching XDG_ACTIVATION_TOKEN in env unsets it. */
            setenv("XDG_ACTIVATION_TOKEN", "wl-direct-tok-99", 1);
            LNV_CHECK_OK(lnv_platform_window_raise(p, w, "wl-direct-tok-99"));
            twl_pump_ms_(p, 40u);
            LNV_CHECK(getenv("XDG_ACTIVATION_TOKEN") == NULL);
            LNV_CHECK_EQ_U64(srv.act_activate_calls, act_base + 3u);
            LNV_CHECK(strcmp(srv.last_act_token, "wl-direct-tok-99") == 0);
            LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
        }

        (void)lnv_single_instance_attach_platform(primary, NULL);
        lnv_platform_window_destroy(w);
        lnv_platform_destroy(p);
        lnv_single_instance_destroy(primary);
        lnv_context_destroy(ctx);
        twl_env_restore_(&sv);
        twl_srv_stop_(&srv);
    }
}

/* ==== Test 7: Idle platform parked in lnv_platform_wait_event(p, -1, &ev) (< 1s, 5s watchdog) = */

typedef struct TWlWatchdog {
    LnvPlatform *p;
    LnvAtomicU32 stop;
    LnvAtomicU32 fired;
    int64_t limit_ms;
} TWlWatchdog;

static void *twl_watchdog_fn_(void *arg)
{
    TWlWatchdog *wd = (TWlWatchdog *)arg;
    int64_t end = lnv_time_now_ns() + wd->limit_ms * LNV_NS_PER_MS;
    while (lnv_atomic_load_u32(&wd->stop, LNV_ORDER_ACQUIRE) == 0u) {
        if (lnv_time_now_ns() >= end) {
            lnv_atomic_store_u32(&wd->fired, 1u, LNV_ORDER_RELEASE);
            lnv_platform_wake(wd->p);
            break;
        }
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
    return NULL;
}

typedef struct TWlIdleDropDriver {
    TWlSrv *srv;
    TWlDropCap *cap;
    uint32_t src_idx;
    bool legacy_mode;
} TWlIdleDropDriver;

static void *twl_idle_drop_driver_fn_(void *arg)
{
    TWlIdleDropDriver *d = (TWlIdleDropDriver *)arg;
    TWlSrvCmd cmd;
    lnv_sleep_ns(30 * LNV_NS_PER_MS);
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = d->src_idx;
    cmd.x = 45; cmd.y = 55; cmd.actions = 1u; cmd.action = 1u;
    twl_srv_exec_(d->srv, cmd);
    if (!d->legacy_mode && d->cap != NULL) {
        int64_t end = lnv_time_now_ns() + 1500LL * LNV_NS_PER_MS;
        while (lnv_atomic_load_u32(&d->cap->over_atomic, LNV_ORDER_ACQUIRE) < 1u &&
               lnv_time_now_ns() < end) {
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
    } else {
        lnv_sleep_ns(30 * LNV_NS_PER_MS);
    }
    cmd.kind = TWL_CMD_DND_MOTION; cmd.x = 65; cmd.y = 75; cmd.action = 1u;
    twl_srv_exec_(d->srv, cmd);
    if (!d->legacy_mode && d->cap != NULL) {
        int64_t end = lnv_time_now_ns() + 1500LL * LNV_NS_PER_MS;
        while (lnv_atomic_load_u32(&d->cap->over_atomic, LNV_ORDER_ACQUIRE) < 2u &&
               lnv_time_now_ns() < end) {
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
    } else {
        lnv_sleep_ns(30 * LNV_NS_PER_MS);
    }
    cmd.kind = TWL_CMD_DND_DROP;
    twl_srv_exec_(d->srv, cmd);
    return NULL;
}

static bool twl_wait_peer_read_idle_(LnvPlatform *p, TWlPeer *peer, const char *mime, bool delay_flag,
                                     uint8_t **out_data, size_t *out_len, int64_t *out_ms)
{
    TWlWatchdog wd;
    pthread_t wth;
    int64_t t0;
    *out_data = NULL;
    *out_len = 0u;
    memset(&wd, 0, sizeof(wd));
    wd.p = p;
    wd.limit_ms = 5000;
    if (pthread_create(&wth, NULL, twl_watchdog_fn_, &wd) != 0) {
        lnv_test_fail(__FILE__, __LINE__, "no watchdog thread");
        return false;
    }
    t0 = lnv_time_now_ns();

    pthread_mutex_lock(&peer->mu);
    snprintf(peer->read_mime, sizeof(peer->read_mime), "%s", mime);
    peer->read_delay_ms_flag = delay_flag;
    peer->read_close_early = 0u;
    peer->read_wake_platform = p;
    peer->read_req = true;
    twl_wake_(peer->wake_pipe[1]);
    pthread_mutex_unlock(&peer->mu);

    while (lnv_atomic_load_u32(&wd.fired, LNV_ORDER_ACQUIRE) == 0u) {
        LnvEvent ev;
        bool done = false;
        (void)lnv_platform_wait_event(p, -1, &ev);
        pthread_mutex_lock(&peer->mu);
        if (!peer->read_req) {
            *out_data = peer->read_out;
            *out_len = peer->read_out_len;
            peer->read_out = NULL;
            peer->read_out_len = 0u;
            done = true;
        }
        pthread_mutex_unlock(&peer->mu);
        if (done) break;
    }
    *out_ms = (lnv_time_now_ns() - t0) / LNV_NS_PER_MS;
    lnv_atomic_store_u32(&wd.stop, 1u, LNV_ORDER_RELEASE);
    pthread_join(wth, NULL);
    return lnv_atomic_load_u32(&wd.fired, LNV_ORDER_ACQUIRE) == 0u;
}

static void test_wayland_idle_wait_event(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd_desc = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlOfferSt ost;   /* released when something else is copied, in the next part */

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd_desc.width = 320; wd_desc.height = 200; wd_desc.title = "wl-idle";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd_desc, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 60u);

    /* 7a. Idle eager clipboard read (< 1 s). */
    {
        uint8_t *got = NULL;
        size_t got_len = 0u;
        int64_t ms = 0;
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "idle-eager-ok"));
        LNV_CHECK(twl_wait_peer_read_idle_(p, &peer, "text/plain;charset=utf-8", false, &got, &got_len, &ms));
        LNV_CHECK(ms < 1000);
        LNV_CHECK(got != NULL && got_len == 13u && memcmp(got, "idle-eager-ok", 13u) == 0);
        free(got);
    }

    /* 7b. Idle lazy clipboard read (< 1 s). */
    {
        static const char *const k_types[] = {"text/plain"};
        LnvDataOffer offer = lnv_data_offer_default();
        uint8_t *got = NULL;
        size_t got_len = 0u;
        int64_t ms = 0;
        memset(&ost, 0, sizeof(ost));
        offer.types = k_types; offer.type_count = 1u;
        offer.provide = twl_offer_provide_; offer.release = twl_offer_release_; offer.user = &ost;
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &offer));
        LNV_CHECK(twl_wait_peer_read_idle_(p, &peer, "text/plain", false, &got, &got_len, &ms));
        LNV_CHECK(ms < 1000);
        LNV_CHECK_EQ_U64(ost.provide_calls, 1u);
        LNV_CHECK(got != NULL && got_len == 20u && memcmp(got, "lazy-wayland-payload", 20u) == 0);
        free(got);
    }

    /* 7c. Idle 512 KiB clipboard read (< 1 s, even with delayed reader). */
    {
        const size_t big_sz = 512u * 1024u;
        uint8_t *big = (uint8_t *)malloc(big_sz);
        LnvClipboardItem it;
        uint8_t *got = NULL;
        size_t got_len = 0u;
        int64_t ms = 0;
        size_t k;
        LNV_REQUIRE(big != NULL);
        for (k = 0u; k < big_sz; ++k) big[k] = (uint8_t)(k * 17u + 3u);
        it.mime_type = "application/octet-stream";
        it.data = big;
        it.size = big_sz;
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
        LNV_CHECK(twl_wait_peer_read_idle_(p, &peer, "application/octet-stream", true, &got, &got_len, &ms));
        LNV_CHECK(ms < 1000);
        LNV_CHECK(got != NULL && got_len == big_sz && memcmp(got, big, big_sz) == 0);
        free(got);
        free(big);
    }

    /* 7d. Idle incoming DnD (enter -> motion -> drop) with drop handler (< 1 s). */
    {
        static const char *const k_m[] = {"application/x-idle"};
        TWlDropCap cap;
        TWlWatchdog wd;
        TWlIdleDropDriver drv;
        pthread_t wth, dth;
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"idle-drop-ok", 12u);
        int64_t t0, ms;
        memset(&cap, 0, sizeof(cap));
        cap.reply_action = LNV_DRAG_ACTION_COPY;
        cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));

        memset(&wd, 0, sizeof(wd));
        wd.p = p; wd.limit_ms = 5000;
        drv.srv = &srv; drv.cap = &cap; drv.src_idx = src_idx; drv.legacy_mode = false;
        LNV_REQUIRE(pthread_create(&wth, NULL, twl_watchdog_fn_, &wd) == 0);
        t0 = lnv_time_now_ns();
        LNV_REQUIRE(pthread_create(&dth, NULL, twl_idle_drop_driver_fn_, &drv) == 0);
        while (cap.drop_count == 0u && lnv_atomic_load_u32(&wd.fired, LNV_ORDER_ACQUIRE) == 0u) {
            LnvEvent ev;
            (void)lnv_platform_wait_event(p, -1, &ev);
        }
        ms = (lnv_time_now_ns() - t0) / LNV_NS_PER_MS;
        lnv_atomic_store_u32(&wd.stop, 1u, LNV_ORDER_RELEASE);
        pthread_join(dth, NULL);
        pthread_join(wth, NULL);

        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&wd.fired, LNV_ORDER_ACQUIRE), 0u);
        LNV_CHECK(ms < 1000);
        LNV_CHECK(cap.over_count >= 2u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_len == 12u && cap.drop_data != NULL && memcmp(cap.drop_data, "idle-drop-ok", 12u) == 0);
        free(cap.drop_data);
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    }

    /* 7e. Idle legacy drop WITHOUT drop handler (after clipboard kept wl_data_device alive) (< 1 s). */
    {
        static const char *const k_m[] = {"text/plain;charset=utf-8"};
        TWlWatchdog wd;
        TWlIdleDropDriver drv;
        pthread_t wth, dth;
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"idle-legacy-ok", 14u);
        uint32_t n_begin = 0u, n_pos = 0u, n_txt = 0u, n_done = 0u;
        int64_t t0, ms;
        memset(&wd, 0, sizeof(wd));
        wd.p = p; wd.limit_ms = 5000;
        drv.srv = &srv; drv.cap = NULL; drv.src_idx = src_idx; drv.legacy_mode = true;
        LNV_REQUIRE(pthread_create(&wth, NULL, twl_watchdog_fn_, &wd) == 0);
        t0 = lnv_time_now_ns();
        LNV_REQUIRE(pthread_create(&dth, NULL, twl_idle_drop_driver_fn_, &drv) == 0);
        while (n_done == 0u && lnv_atomic_load_u32(&wd.fired, LNV_ORDER_ACQUIRE) == 0u) {
            LnvEvent ev;
            if (lnv_platform_wait_event(p, -1, &ev)) {
                if (ev.type == LNV_EVENT_DROP_BEGIN) n_begin++;
                else if (ev.type == LNV_EVENT_DROP_POSITION) n_pos++;
                else if (ev.type == LNV_EVENT_DROP_TEXT && ev.u.drop.text != NULL &&
                         strcmp(ev.u.drop.text, "idle-legacy-ok") == 0) n_txt++;
                else if (ev.type == LNV_EVENT_DROP_COMPLETE) n_done++;
            }
        }
        ms = (lnv_time_now_ns() - t0) / LNV_NS_PER_MS;
        lnv_atomic_store_u32(&wd.stop, 1u, LNV_ORDER_RELEASE);
        pthread_join(dth, NULL);
        pthread_join(wth, NULL);

        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&wd.fired, LNV_ORDER_ACQUIRE), 0u);
        LNV_CHECK(ms < 1000);
        LNV_CHECK_EQ_U64(n_begin, 1u);
        LNV_CHECK(n_pos >= 1u);
        LNV_CHECK_EQ_U64(n_txt, 1u);
        LNV_CHECK_EQ_U64(n_done, 1u);
    }

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 8: Three desktop compositor modes (GNOME/Weston, wlroots/sway, KDE) + post-clip legacy == */

static void twl_run_one_compositor_mode_(TWlDndMode mode)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlDropCap cap;

    if (!twl_srv_start_(&srv, false)) return;
    pthread_mutex_lock(&srv.mu);
    srv.dnd_mode = mode;
    pthread_mutex_unlock(&srv.mu);
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-3modes";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    lnv_atomic_store_u32(&peer.destroy_source_on_finished,
                         (mode == TWL_DND_MODE_ALL_OLDEST_FIRST_FINISH_FREE) ? 1u : 0u,
                         LNV_ORDER_RELEASE);

    /* Focus window and use clipboard FIRST (leaves our wl_data_device alive alongside SDL's!). */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 50u);
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "clip-keeps-dd"));
    twl_pump_ms_(p, 30u);

    /* 8a. Post-clipboard legacy drop (no drop handler): files + text arrive ONCE (never duplicated or lost). */
    {
        static const char *const k_fm[] = {"text/uri-list", "text/plain;charset=utf-8"};
        static const char k_uri[] = "file:///tmp/mode-file%20one.txt\r\n";
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_fm, 2u, 1u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)k_uri, strlen(k_uri));
        uint32_t n_begin = 0u, n_pos = 0u, n_file = 0u, n_done = 0u;
        char got_file[128];
        int64_t end;
        got_file[0] = '\0';
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 30; cmd.y = 40; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        end = lnv_time_now_ns() + 40LL * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_DROP_BEGIN) n_begin++;
                else if (ev.type == LNV_EVENT_DROP_POSITION) n_pos++;
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        end = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_DROP_BEGIN) n_begin++;
                else if (ev.type == LNV_EVENT_DROP_POSITION) n_pos++;
                else if (ev.type == LNV_EVENT_DROP_FILE && ev.u.drop.text != NULL) {
                    n_file++;
                    snprintf(got_file, sizeof(got_file), "%s", ev.u.drop.text);
                } else if (ev.type == LNV_EVENT_DROP_COMPLETE) n_done++;
            }
            if (n_done > 0u) break;
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        /* Pump a bit longer to verify no duplicate events arrive from SDL. */
        {
            int64_t extra = lnv_time_now_ns() + 50LL * LNV_NS_PER_MS;
            while (lnv_time_now_ns() < extra) {
                LnvEvent ev;
                while (lnv_platform_poll_event(p, &ev)) {
                    if (ev.type == LNV_EVENT_DROP_BEGIN) n_begin++;
                    else if (ev.type == LNV_EVENT_DROP_FILE) n_file++;
                    else if (ev.type == LNV_EVENT_DROP_COMPLETE) n_done++;
                }
                lnv_sleep_ns(5 * LNV_NS_PER_MS);
            }
        }
        LNV_CHECK_EQ_U64(n_begin, 1u);
        LNV_CHECK(n_pos >= 1u);
        LNV_CHECK_EQ_U64(n_file, 1u);
        LNV_CHECK(strcmp(got_file, "/tmp/mode-file one.txt") == 0);
        LNV_CHECK_EQ_U64(n_done, 1u);
    }

    /* 8b. Drop handler installed: our hover_queue sends receive BEFORE SDL destroys its offer! */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    cap.reply_type = 0u;
    cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));
    {
        static const char *const k_m[] = {"application/x-mode-data", "text/plain"};
        static const char k_pay[] = "full-payload-survives-sdl-destroy";
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 2u, 3u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)k_pay, strlen(k_pay));
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 50; cmd.y = 60; cmd.actions = 3u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 50u);
        cmd.kind = TWL_CMD_DND_MOTION; cmd.x = 70; cmd.y = 80; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 50u);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_len == strlen(k_pay) && cap.drop_data != NULL &&
                  memcmp(cap.drop_data, k_pay, strlen(k_pay)) == 0);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    /* 8c. Dead/cancelled source yielding 0 bytes -> MUST report LNV_ERR_IO (NOT empty LNV_OK). */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
    {
        static const char *const k_m[] = {"text/plain"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"gone", 4u);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 30; cmd.y = 30; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 50u);
        cmd.kind = TWL_CMD_DND_DROP_DEAD_SOURCE;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_ERR_IO);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

static void test_wayland_drop_in_three_compositor_modes(void)
{
    twl_run_one_compositor_mode_(TWL_DND_MODE_LATEST_ONLY);
    twl_run_one_compositor_mode_(TWL_DND_MODE_ALL_NEWEST_FIRST_CANCEL);
    twl_run_one_compositor_mode_(TWL_DND_MODE_ALL_OLDEST_FIRST_FINISH_FREE);
}

/* ==== Test 9: Outgoing drag (worker thread active) + concurrent clipboard churn (TSan target) == */

static void test_wayland_drag_out_concurrent_clipboard(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    uint64_t drag_id = 0ull;
    uint8_t *drag_blob;
    const size_t drag_blob_sz = 3u * 1024u * 1024u; /* more than a pipe holds: the worker has to come back */
    uint32_t iter;
    bool saw_drag_done = false;

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    lnv_tracking_allocator_init(&tr, NULL);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-tsan-drag";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    cmd.kind = TWL_CMD_POINTER_PRESS;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 60u);

    drag_blob = (uint8_t *)malloc(drag_blob_sz);
    LNV_REQUIRE(drag_blob != NULL);
    memset(drag_blob, 'D', drag_blob_sz);
    {
        LnvDragDesc dd = lnv_drag_desc_default();
        LnvClipboardItem item;
        item.mime_type = "application/octet-stream";
        item.data = drag_blob;
        item.size = drag_blob_sz;
        dd.text_utf8 = "outgoing-drag-text";
        dd.mime_items = &item;
        dd.mime_count = 1u;
        LNV_CHECK_OK(lnv_platform_start_drag(p, w, &dd, &drag_id));
        LNV_CHECK(drag_id != 0ull);
    }
    /* Trigger outgoing drag send on worker thread (keeps drag_send_jobs active in background). */
    cmd.kind = TWL_CMD_FINISH_OUTGOING_DRAG;
    cmd.action = 1u;
    twl_srv_exec_(&srv, cmd);

    /* Concurrently hammer clipboard copy, lazy offer, clear, and read while drag worker runs. */
    for (iter = 0u; iter < 15u; ++iter) {
        static const char *const k_ot[] = {"text/plain"};
        static const char *const k_pm[] = {"text/plain"};
        char msg[48];
        TWlOfferSt ost;
        LnvDataOffer offer = lnv_data_offer_default();
        LnvStrBuf sb;
        LnvEvent ev;

        snprintf(msg, sizeof(msg), "concurrent-copy-%u", (unsigned)iter);
        LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, msg));
        lnv_strbuf_init(&sb, &tr.iface);
        LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &sb));
        LNV_CHECK(sb.len == strlen(msg) && memcmp(sb.data, msg, sb.len) == 0);
        lnv_strbuf_destroy(&sb);

        memset(&ost, 0, sizeof(ost));
        offer.types = k_ot; offer.type_count = 1u;
        offer.provide = twl_offer_provide_; offer.release = twl_offer_release_; offer.user = &ost;
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &offer));

        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        LNV_CHECK_EQ_U64(ost.release_calls, 1u);

        (void)twl_peer_create_source_(&peer, &srv, k_pm, 1u, 0u, true,
                                      TWL_PEER_NORMAL, (const uint8_t *)"from-peer", 9u);
        twl_pump_ms_(p, 15u);
        lnv_strbuf_init(&sb, &tr.iface);
        LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &sb));
        LNV_CHECK(sb.len == 9u && memcmp(sb.data, "from-peer", 9u) == 0);
        lnv_strbuf_destroy(&sb);

        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE) saw_drag_done = true;
        }
    }

    /* Drain drag pipe and complete the outgoing drag cleanly. */
    {
        int rfd = -1;
        size_t total = 0u;
        int64_t end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        pthread_mutex_lock(&srv.mu);
        rfd = srv.drag_send_read_fd;
        srv.drag_send_read_fd = -1;
        pthread_mutex_unlock(&srv.mu);
        if (rfd >= 0) {
            while (lnv_time_now_ns() < end) {
                uint8_t tmp[16384];
                ssize_t n = read(rfd, tmp, sizeof(tmp));
                if (n > 0) total += (size_t)n;
                else if (n == 0) break;
                else lnv_sleep_ns(2 * LNV_NS_PER_MS);
            }
            close(rfd);
        }
        LNV_CHECK_EQ_U64(total, drag_blob_sz);
    }
    cmd.kind = TWL_CMD_FINISH_OUTGOING_DRAG;
    cmd.action = 2u;
    twl_srv_exec_(&srv, cmd);
    {
        int64_t end = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
        while (!saw_drag_done && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE) saw_drag_done = true;
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
    }
    LNV_CHECK(saw_drag_done);
    free(drag_blob);

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 10: Regressions #5, #6, #7 (roundtrip send, cancelled offer release, DROP proposed) = */

static void test_wayland_regressions_5_6_7(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    lnv_tracking_allocator_init(&tr, NULL);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-reg567";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 60u);

    /* Regression #5: wl_data_source.send arrives DURING set_selection's roundtrip for a lazy offer.
     * p->clip_offer MUST be set before lnv_wl_clip_pump_ runs, so provide() supplies the payload. */
    {
        static const char *const k_t[] = {"text/plain"};
        TWlOfferSt ost;
        LnvDataOffer offer = lnv_data_offer_default();
        char got[64];
        size_t got_len = 0u;
        int rfd = -1;
        int64_t end;

        memset(&ost, 0, sizeof(ost));
        offer.types = k_t; offer.type_count = 1u;
        offer.provide = twl_offer_provide_; offer.release = twl_offer_release_; offer.user = &ost;
        pthread_mutex_lock(&srv.mu);
        srv.probe_send_on_set_selection = true;
        snprintf(srv.probe_send_mime, sizeof(srv.probe_send_mime), "%s", "text/plain");
        pthread_mutex_unlock(&srv.mu);

        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &offer));

        pthread_mutex_lock(&srv.mu);
        rfd = srv.probe_send_read_fd;
        srv.probe_send_read_fd = -1;
        pthread_mutex_unlock(&srv.mu);
        LNV_REQUIRE(rfd >= 0);
        end = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
        while (got_len < sizeof(got) - 1u && lnv_time_now_ns() < end) {
            ssize_t n = read(rfd, got + got_len, sizeof(got) - 1u - got_len);
            if (n > 0) got_len += (size_t)n;
            else if (n == 0) break;
            else lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
        close(rfd);
        got[got_len] = '\0';
        LNV_CHECK_EQ_U64(ost.provide_calls, 1u);
        LNV_CHECK(got_len == 20u && memcmp(got, "lazy-wayland-payload", 20u) == 0);
        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        LNV_CHECK_EQ_U64(ost.release_calls, 1u);
    }

    /* Regression #6: offer1 cancelled by peer stealing selection, then offer2 installed BEFORE pump runs.
     * offer1.release() MUST still be called (and offer1 must NOT leak). */
    {
        static const char *const k_t[] = {"text/plain"};
        TWlOfferSt ost1, ost2;
        LnvDataOffer offer1 = lnv_data_offer_default();
        LnvDataOffer offer2 = lnv_data_offer_default();
        memset(&ost1, 0, sizeof(ost1));
        memset(&ost2, 0, sizeof(ost2));
        offer1.types = k_t; offer1.type_count = 1u;
        offer1.provide = twl_offer_provide_; offer1.release = twl_offer_release_; offer1.user = &ost1;
        offer2.types = k_t; offer2.type_count = 1u;
        offer2.provide = twl_offer_provide_; offer2.release = twl_offer_release_; offer2.user = &ost2;

        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &offer1));
        /* Peer steals selection -> compositor sends wl_data_source.cancelled for offer1.
         * Deliberately do NOT pump events before calling set_offer(&offer2)! */
        (void)twl_peer_create_source_(&peer, &srv, k_t, 1u, 0u, true, TWL_PEER_NORMAL, (const uint8_t *)"stolen", 6u);
        lnv_sleep_ns(30 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_U64(ost1.release_calls, 0u);
        LNV_CHECK_OK(lnv_platform_clipboard_set_offer(p, &offer2));
        LNV_CHECK_EQ_U64(ost1.release_calls, 1u);
        LNV_CHECK_EQ_U64(ost2.release_calls, 0u);
        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        LNV_CHECK_EQ_U64(ost2.release_calls, 1u);
    }

    /* Regression #7: DROP phase proposed MUST use compositor's final dnd_action, NOT app's earlier OVER reply. */
    {
        static const char *const k_m[] = {"application/x-act"};
        TWlDropCap cap;
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 3u /* COPY|MOVE */, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"act-ok", 6u);
        memset(&cap, 0, sizeof(cap));
        cap.reply_action = LNV_DRAG_ACTION_MOVE;
        cap.reply_type = 0u;
        cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx;
        cmd.x = 40; cmd.y = 40; cmd.actions = 3u; cmd.action = 2u /* MOVE */;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 50u);
        LNV_CHECK(cap.over_count >= 1u);
        LNV_CHECK_EQ_U64(cap.last_proposed, (uint32_t)LNV_DRAG_ACTION_MOVE);

        /* Compositor overrides negotiated dnd_action to COPY (e.g. user held/released Ctrl) before DROP. */
        cmd.kind = TWL_CMD_DND_SET_ACTION; cmd.action = 1u /* COPY */;
        twl_srv_exec_(&srv, cmd);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);

        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK_EQ_U64(cap.drop_proposed, (uint32_t)LNV_DRAG_ACTION_COPY);
        free(cap.drop_data);
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    }

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 11: place of the drop, clear() told at once, MOVE not confirmed for a copy, sends survive = */

static void test_wayland_place_clear_move_sends(void)
{
    static const char *const k_t[] = {"text/plain"};
    static const char *const k_m[] = {"application/x-act"};
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlDropCap cap;

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-place";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 60u);

    /* a. Right after clear() nothing is on the clipboard, although our own offer was known before. */
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "mine"));
    twl_pump_ms_(p, 30u);
    LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain"));
    LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    LNV_CHECK(!lnv_platform_clipboard_has_format(p, "text/plain"));
    /* ... and the same for what another program has put there. */
    (void)twl_peer_create_source_(&peer, &srv, k_t, 1u, 0u, true, TWL_PEER_NORMAL, (const uint8_t *)"theirs", 6u);
    twl_pump_ms_(p, 30u);
    LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain"));
    LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    LNV_CHECK(!lnv_platform_clipboard_has_format(p, "text/plain"));
    /* Without focus the content of another program cannot be cleared: say so. */
    (void)twl_peer_create_source_(&peer, &srv, k_t, 1u, 0u, true, TWL_PEER_NORMAL, (const uint8_t *)"theirs", 6u);
    twl_pump_ms_(p, 30u);
    cmd.kind = TWL_CMD_UNFOCUS;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 30u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_clear(p), LNV_ERR_PRECONDITION);
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 30u);

    /* b. The pointer moves and lets go before the program looks: the drop is at the last place. */
    memset(&cap, 0, sizeof(cap));
    cap.reply_action = LNV_DRAG_ACTION_COPY;
    cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));
    {
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"place", 5u);
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 10; cmd.y = 20; cmd.actions = 1u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK(cap.over_count >= 1u);
        cmd.kind = TWL_CMD_DND_MOTION; cmd.x = 200; cmd.y = 150;
        twl_srv_exec_(&srv, cmd);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        lnv_sleep_ns(30 * LNV_NS_PER_MS);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK(cap.drop_pos.x == 200.0f && cap.drop_pos.y == 150.0f);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    /* c. The compositor settled on MOVE, the program copied: no finish(), or the source would delete. */
    {
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 3u, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"keep", 4u);
        uint32_t before, after;
        memset(&cap, 0, sizeof(cap));
        cap.reply_action = LNV_DRAG_ACTION_MOVE;
        cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
        pthread_mutex_lock(&srv.mu);
        before = srv.dnd_finish_count;
        pthread_mutex_unlock(&srv.mu);
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx; cmd.x = 10; cmd.y = 20; cmd.actions = 3u; cmd.action = 2u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_U64(cap.drop_proposed, (uint32_t)LNV_DRAG_ACTION_MOVE);
        LNV_CHECK(cap.drop_len == 4u && cap.drop_data != NULL && memcmp(cap.drop_data, "keep", 4u) == 0);
        pthread_mutex_lock(&srv.mu);
        after = srv.dnd_finish_count;
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK_EQ_U64(after, before);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));

    /* d. A drag is over but its target still reads; a second drag that cannot start leaves that alone. */
    {
        const size_t blob_sz = 3u * 1024u * 1024u;
        uint8_t *blob = (uint8_t *)malloc(blob_sz);
        LnvDragDesc dd = lnv_drag_desc_default();
        LnvClipboardItem item;
        uint64_t drag_id = 0ull;
        size_t total = 0u;
        bool done = false;
        int rfd = -1;
        int64_t end;
        LNV_REQUIRE(blob != NULL);
        memset(blob, 'S', blob_sz);
        cmd.kind = TWL_CMD_POINTER_PRESS;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        item.mime_type = "application/octet-stream";
        item.data = blob;
        item.size = blob_sz;
        dd.mime_items = &item;
        dd.mime_count = 1u;
        LNV_CHECK_OK(lnv_platform_start_drag(p, w, &dd, &drag_id));
        cmd.kind = TWL_CMD_FINISH_OUTGOING_DRAG; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 30u);
        cmd.action = 2u;
        twl_srv_exec_(&srv, cmd);
        end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        while (!done && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE) done = true;
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(done);
        LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &drag_id), LNV_ERR_PRECONDITION); /* no press */
        pthread_mutex_lock(&srv.mu);
        rfd = srv.drag_send_read_fd;
        srv.drag_send_read_fd = -1;
        pthread_mutex_unlock(&srv.mu);
        LNV_REQUIRE(rfd >= 0);
        end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < end) {
            uint8_t tmp[16384];
            ssize_t n = read(rfd, tmp, sizeof(tmp));
            if (n > 0) total += (size_t)n;
            else if (n == 0) break;
            else lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }
        close(rfd);
        LNV_CHECK_EQ_U64(total, blob_sz);
        free(blob);
    }

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 12: KI-2405 Shift-drag text becomes MOVE; disagreeing app does not oscillate ======= */

static void test_wayland_shift_move_and_no_oscillation(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlDropCap cap;

    if (!twl_srv_start_(&srv, false)) return;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-ki2405";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));
    memset(&cap, 0, sizeof(cap));
    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));

    /* a. Source offers COPY|MOVE for text, app follows proposed:
     *    initial COPY -> set_actions(COPY|MOVE, COPY); holding Shift (no pointer motion!) switches
     *    action to MOVE and re-asks OVER with proposed == MOVE; drop finishes as MOVE. */
    {
        static const char *const k_m[] = {"text/plain;charset=utf-8"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 3u /* COPY|MOVE */, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"shift-move", 10u);
        uint32_t fin_before, over_before;
        memset(&cap, 0, sizeof(cap));
        cap.follow_proposed = true;
        cap.drop_reply_action = LNV_DRAG_ACTION_MOVE;
        pthread_mutex_lock(&srv.mu);
        srv.dnd_force_action = 0u;
        fin_before = srv.dnd_finish_count;
        pthread_mutex_unlock(&srv.mu);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx;
        cmd.x = 50; cmd.y = 60; cmd.actions = 3u; cmd.action = 1u /* COPY */;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK(cap.over_count >= 1u);
        LNV_CHECK_EQ_U64(cap.last_proposed, (uint32_t)LNV_DRAG_ACTION_COPY);
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.last_dnd_actions, 3u /* COPY|MOVE */);
        LNV_CHECK_EQ_U64(srv.last_dnd_pref, 1u /* COPY */);
        pthread_mutex_unlock(&srv.mu);

        /* Hold Shift without moving the pointer -> compositor switches to MOVE -> re-asks OVER. */
        over_before = cap.over_count;
        cmd.kind = TWL_CMD_DND_MOD_ACTION; cmd.action = 2u /* MOVE */;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK(cap.over_count > over_before);
        LNV_CHECK_EQ_U64(cap.last_proposed, (uint32_t)LNV_DRAG_ACTION_MOVE);
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.last_dnd_actions, 3u /* COPY|MOVE */);
        LNV_CHECK_EQ_U64(srv.last_dnd_pref, 2u /* MOVE */);
        pthread_mutex_unlock(&srv.mu);

        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK_EQ_INT(cap.drop_result, LNV_OK);
        LNV_CHECK_EQ_U64(cap.drop_proposed, (uint32_t)LNV_DRAG_ACTION_MOVE);
        LNV_CHECK(cap.drop_len == 10u && cap.drop_data != NULL && memcmp(cap.drop_data, "shift-move", 10u) == 0);
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.dnd_finish_count, fin_before + 1u);
        pthread_mutex_unlock(&srv.mu);
        free(cap.drop_data);
        cap.drop_data = NULL;
    }

    /* b. Anti-oscillation: app ALWAYS replies COPY while compositor ALWAYS wants MOVE (Shift held).
     *    Must narrow to COPY, remember until leave, and bound set_actions count strictly. */
    {
        static const char *const k_m[] = {"text/plain"};
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 3u /* COPY|MOVE */, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)"copy-only", 9u);
        uint32_t count_base, count_after, count_after_motion;
        memset(&cap, 0, sizeof(cap));
        cap.follow_proposed = false;
        cap.reply_action = LNV_DRAG_ACTION_COPY;
        cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
        pthread_mutex_lock(&srv.mu);
        srv.dnd_force_action = 2u /* MOVE */;
        count_base = srv.dnd_set_actions_count;
        pthread_mutex_unlock(&srv.mu);

        /* Start with initial COPY then Shift kicks in -> widens once, then disagrees -> narrows & stays COPY. */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx;
        cmd.x = 40; cmd.y = 40; cmd.actions = 3u; cmd.action = 1u /* COPY */;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 120u);

        pthread_mutex_lock(&srv.mu);
        count_after = srv.dnd_set_actions_count - count_base;
        LNV_CHECK_EQ_U64(srv.last_dnd_actions, 1u /* COPY only */);
        LNV_CHECK_EQ_U64(srv.last_dnd_pref, 1u /* COPY */);
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK(count_after >= 2u && count_after <= 4u);

        /* Subsequent motion while Shift is still held must stay narrowed to COPY (no widening back). */
        cmd.kind = TWL_CMD_DND_MOTION; cmd.x = 60; cmd.y = 60; cmd.action = 0u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 80u);
        pthread_mutex_lock(&srv.mu);
        count_after_motion = srv.dnd_set_actions_count - count_base;
        LNV_CHECK_EQ_U64(srv.last_dnd_actions, 1u /* still COPY only */);
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK(count_after_motion <= count_after + 2u);

        cmd.kind = TWL_CMD_DND_LEAVE;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        LNV_CHECK_EQ_U64(cap.leave_count, 1u);

        /* After leave, a new enter with a follow-proposed app resets the sticky flag and allows MOVE again. */
        memset(&cap, 0, sizeof(cap));
        cap.follow_proposed = true;
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx;
        cmd.x = 50; cmd.y = 50; cmd.actions = 3u; cmd.action = 2u /* MOVE */;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK_EQ_U64(cap.last_proposed, (uint32_t)LNV_DRAG_ACTION_MOVE);
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.last_dnd_actions, 3u /* COPY|MOVE restored after leave */);
        pthread_mutex_unlock(&srv.mu);
        cmd.kind = TWL_CMD_DND_LEAVE;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
    }

    /* c. External files (text/uri-list) NEVER advertise MOVE even when source offers COPY|MOVE and Shift is held. */
    {
        static const char *const k_f[] = {"text/uri-list"};
        static const char k_u[] = "file:///tmp/ki2405.txt\r\n";
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_f, 1u, 3u /* COPY|MOVE */, false,
                                                   TWL_PEER_NORMAL, (const uint8_t *)k_u, strlen(k_u));
        memset(&cap, 0, sizeof(cap));
        cap.follow_proposed = true;
        pthread_mutex_lock(&srv.mu);
        srv.dnd_force_action = 2u /* MOVE */;
        pthread_mutex_unlock(&srv.mu);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx;
        cmd.x = 30; cmd.y = 30; cmd.actions = 3u; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK_EQ_U64(cap.last_allowed, (uint32_t)LNV_DRAG_ACTION_COPY);
        LNV_CHECK_EQ_U64(cap.last_proposed, (uint32_t)LNV_DRAG_ACTION_COPY);
        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.last_dnd_actions, 1u /* COPY only for files */);
        pthread_mutex_unlock(&srv.mu);
        cmd.kind = TWL_CMD_DND_LEAVE;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
    }

    LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);
    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

static LnvWindowHit twl_ov_hit_test_(void *user, uint32_t window_id, float x_dip, float y_dip)
{
    LNV_UNUSED(user);
    LNV_UNUSED(window_id);
    LNV_UNUSED(x_dip);
    return y_dip < 28.0f ? LNV_WINDOW_HIT_CAPTION : LNV_WINDOW_HIT_CLIENT;
}

static void twl_ov_drop_cb_(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    uint32_t *over_cnt = (uint32_t *)user;
    if (in->phase == LNV_DROP_PHASE_OVER) {
        (*over_cnt)++;
        out->action = LNV_DRAG_ACTION_COPY;
        out->type = 0u;
    }
}

/* ==== Test 13: Wayland overlay windows (RFC-0030 §4.2 Linux · Wayland, RFC-0054 §4) ==== */
static void test_wayland_overlay_windows(void)
{
    /* Phase A: Compositor WITHOUT wp_alpha_modifier_v1. */
    {
        TWlSrv srv;
        TWlEnvSave sv;
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformCapsEx cx;
        LnvPlatformWindowDesc wd;
        LnvPlatformWindow *w = NULL, *w_bad = NULL;
        TWlSrvCmd cmd;
        uint32_t i, over_cnt = 0u;
        bool found_surf = false;

        if (!twl_srv_start_opts_(&srv, false, false, false)) return;
        twl_env_set_(&sv, &srv);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

        cx = lnv_platform_caps_ex_default();
        LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
        LNV_CHECK(cx.window_transparent);
        LNV_CHECK(cx.window_click_through);
        LNV_CHECK(!cx.window_opacity);
        LNV_CHECK(!cx.window_no_activate);
        LNV_CHECK(!cx.window_always_on_top);
        LNV_CHECK(!cx.window_position);
        LNV_CHECK_EQ_U64(cx.window_materials, 0u);

        /* Unsupported 1.0 flags/APIs fail honestly with LNV_ERR_UNSUPPORTED. */
        wd = lnv_platform_window_desc_default();
        wd.width = 240; wd.height = 160; wd.title = "NoAct";
        wd.flags = LNV_PLATFORM_WINDOW_NO_ACTIVATE;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(p, &wd, &w_bad), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(w_bad == NULL);

        wd.flags = LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(p, &wd, &w_bad), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(w_bad == NULL);

        /* Transparent + CUSTOM_CHROME window succeeds, keeps opaque_region NULL across resize. */
        wd.title = "WlOverlay";
        wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_CUSTOM_CHROME | LNV_PLATFORM_WINDOW_RESIZABLE;
        LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
        LNV_CHECK_OK(lnv_platform_window_set_hit_test(w, twl_ov_hit_test_, NULL));
        LNV_CHECK_EQ_INT(lnv_platform_window_set_position(w, 10, 20), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_always_on_top(w, true), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, false), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 0.5f), LNV_ERR_UNSUPPORTED);
        twl_pump_ms_(p, 60u);

        pthread_mutex_lock(&srv.mu);
        for (i = 0u; i < srv.surf_count; ++i) {
            if (srv.surfs[i].xdg_top_res != NULL) {
                found_surf = true;
                LNV_CHECK(!srv.surfs[i].committed_opaque_nonempty);
                LNV_CHECK(srv.surfs[i].committed_input_is_null);
            }
        }
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK(found_surf);

        /* Click-through ON -> empty wl_region committed, survives resize configure and hide/show. */
        LNV_CHECK_OK(lnv_platform_window_set_click_through(p, w, true));
        twl_pump_ms_(p, 60u);
        pthread_mutex_lock(&srv.mu);
        for (i = 0u; i < srv.surf_count; ++i) {
            if (srv.surfs[i].xdg_top_res != NULL) {
                LNV_CHECK(srv.surfs[i].committed_input_empty);
                LNV_CHECK(!srv.surfs[i].committed_input_is_null);
            }
        }
        pthread_mutex_unlock(&srv.mu);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_RESIZE_CONFIGURE;
        cmd.x = 480; cmd.y = 300;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        pthread_mutex_lock(&srv.mu);
        for (i = 0u; i < srv.surf_count; ++i) {
            if (srv.surfs[i].xdg_top_res != NULL) {
                LNV_CHECK(!srv.surfs[i].committed_opaque_nonempty);
                LNV_CHECK(srv.surfs[i].committed_input_empty);
            }
        }
        pthread_mutex_unlock(&srv.mu);

        LNV_CHECK_OK(lnv_platform_window_hide(w));
        twl_pump_ms_(p, 40u);
        LNV_CHECK_OK(lnv_platform_window_show(w));
        twl_pump_ms_(p, 60u);
        pthread_mutex_lock(&srv.mu);
        for (i = 0u; i < srv.surf_count; ++i) {
            if (srv.surfs[i].xdg_top_res != NULL) {
                LNV_CHECK(srv.surfs[i].committed_input_empty);
            }
        }
        pthread_mutex_unlock(&srv.mu);

        /* Click-through OFF -> NULL input region committed; drop handler works without conflict. */
        LNV_CHECK_OK(lnv_platform_window_set_click_through(p, w, false));
        twl_pump_ms_(p, 60u);
        pthread_mutex_lock(&srv.mu);
        for (i = 0u; i < srv.surf_count; ++i) {
            if (srv.surfs[i].xdg_top_res != NULL) {
                LNV_CHECK(!srv.surfs[i].committed_input_empty);
                LNV_CHECK(srv.surfs[i].committed_input_is_null);
            }
        }
        pthread_mutex_unlock(&srv.mu);

        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_ov_drop_cb_, &over_cnt));
        {
            TWlPeer peer;
            static const char *const k_m[] = {"text/plain"};
            uint32_t src_idx;
            LNV_REQUIRE(twl_peer_start_(&peer, &srv));
            src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                              TWL_PEER_NORMAL, (const uint8_t *)"hi", 2u);
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = TWL_CMD_DND_ENTER; cmd.dnd_source_idx = src_idx;
            cmd.x = 40; cmd.y = 40; cmd.actions = 1u; cmd.action = 1u;
            twl_srv_exec_(&srv, cmd);
            twl_pump_ms_(p, 60u);
            LNV_CHECK(over_cnt >= 1u);
            cmd.kind = TWL_CMD_DND_LEAVE;
            twl_srv_exec_(&srv, cmd);
            twl_pump_ms_(p, 40u);
            twl_peer_stop_(&peer);
        }
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));

        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
        pthread_mutex_unlock(&srv.mu);

        lnv_platform_window_destroy(w);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        twl_env_restore_(&sv);
        twl_srv_stop_(&srv);
    }

    /* Phase B: Compositor WITH wp_alpha_modifier_v1 -> opacity cap true & multiplier committed. */
    {
        TWlSrv srv;
        TWlEnvSave sv;
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformCapsEx cx;
        LnvPlatformWindowDesc wd;
        LnvPlatformWindow *w = NULL;
        uint32_t i;
        bool saw_half = false, saw_full = false;
        volatile float z = 0.0f;
        float nan_v = z / z;

        if (!twl_srv_start_opts_(&srv, false, false, true)) return;
        twl_env_set_(&sv, &srv);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

        cx = lnv_platform_caps_ex_default();
        LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
        LNV_CHECK(cx.window_transparent);
        LNV_CHECK(cx.window_click_through);
        LNV_CHECK(cx.window_opacity);
        LNV_CHECK(!cx.window_no_activate);

        wd = lnv_platform_window_desc_default();
        wd.width = 240; wd.height = 160; wd.title = "WlAlpha";
        wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT;
        LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
        twl_pump_ms_(p, 60u);

        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, -0.1f), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 1.5f), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, nan_v), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_OK(lnv_platform_window_set_opacity(p, w, 0.5f));
        twl_pump_ms_(p, 60u);
        pthread_mutex_lock(&srv.mu);
        for (i = 0u; i < srv.surf_count; ++i) {
            if (srv.surfs[i].xdg_top_res != NULL && srv.surfs[i].alpha_committed_calls >= 1u &&
                srv.surfs[i].committed_alpha_mult >= 0x7FFFFF00u &&
                srv.surfs[i].committed_alpha_mult <= 0x80000100u) {
                saw_half = true;
            }
        }
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK(saw_half);

        LNV_CHECK_OK(lnv_platform_window_set_opacity(p, w, 1.0f));
        twl_pump_ms_(p, 60u);
        pthread_mutex_lock(&srv.mu);
        for (i = 0u; i < srv.surf_count; ++i) {
            if (srv.surfs[i].xdg_top_res != NULL && srv.surfs[i].committed_alpha_mult == 0xFFFFFFFFu) {
                saw_full = true;
            }
        }
        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
        pthread_mutex_unlock(&srv.mu);
        LNV_CHECK(saw_full);

        lnv_platform_window_destroy(w);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        twl_env_restore_(&sv);
        twl_srv_stop_(&srv);
    }

#if defined(LNV_TEST_PLATFORM_GPU)
    /* Phase C (KI-1106 / RFC-0030 §5): Vulkan transparent swapchain ARGB8888 pixel readback on Wayland
     * via TWlSrv wl_shm capture (alpha=0 clear and premultiplied alpha=0.5 clear). */
    {
        TWlSrv srv;
        TWlEnvSave sv;
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformWindowDesc wd;
        LnvPlatformWindow *w = NULL;
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LnvGpuDevice *gdev = NULL;
        LnvGpuCaps gcaps = lnv_gpu_caps_init();
        LnvGpuSwapchainDesc scd = lnv_gpu_swapchain_desc_default();
        LnvGpuSwapchain *sc = NULL;

        if (!twl_srv_start_opts_(&srv, false, false, true)) return;
        twl_env_set_(&sv, &srv);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

        wd = lnv_platform_window_desc_default();
        wd.width = 128; wd.height = 64; wd.title = "WlVkAlpha";
        wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT;
        LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
        twl_pump_ms_(p, 60u);

        gdd.backend = LNV_GPU_BACKEND_VULKAN;
        gdd.flags = LNV_GPU_DEVICE_SOFTWARE;
        if (lnv_gpu_device_create(ctx, &gdd, &gdev) != LNV_OK) {
            gdd.flags = 0u;
            (void)lnv_gpu_device_create(ctx, &gdd, &gdev);
        }
        if (gdev != NULL) {
            LNV_CHECK_OK(lnv_gpu_device_caps(gdev, &gcaps));
            LNV_CHECK((gcaps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u);
            LNV_CHECK_OK(lnv_platform_window_native_surface(w, &scd.surface));
            LNV_CHECK_EQ_INT(scd.surface.kind, LNV_NATIVE_SURFACE_WAYLAND);
            scd.width = 128u;
            scd.height = 64u;
            scd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
            scd.present_mode = LNV_GPU_PRESENT_FIFO;
            if (lnv_gpu_swapchain_create(gdev, &scd, &sc) == LNV_OK) {
                static const float k_clears[2][4] = {
                    {0.0f, 0.0f, 0.0f, 0.0f},
                    {0.0f, 0.25f, 0.5f, 0.5f},
                };
                uint32_t pass;
                for (pass = 0u; pass < 2u; ++pass) {
                    LnvGpuTexture back = {0};
                    LnvGpuCommandBuffer *cmd = NULL;
                    LnvGpuColorAttachment att;
                    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
                    uint32_t prev_commits = 0u, got_commits = 0u, got_fmt = 0xFFFFFFFFu, got_px = 0u, i;
                    bool got_buf = false;

                    pthread_mutex_lock(&srv.mu);
                    for (i = 0u; i < srv.surf_count; ++i) {
                        if (srv.surfs[i].xdg_top_res != NULL) prev_commits = srv.surfs[i].buf_commit_calls;
                    }
                    pthread_mutex_unlock(&srv.mu);

                    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
                    LNV_REQUIRE(lnv_gpu_begin_frame(gdev, NULL) == LNV_OK);
                    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
                    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(gdev, &cmd) == LNV_OK);
                    memset(&att, 0, sizeof(att));
                    att.texture = back;
                    att.load = LNV_GPU_LOAD_CLEAR;
                    att.store = LNV_GPU_STORE_STORE;
                    att.clear[0] = k_clears[pass][0];
                    att.clear[1] = k_clears[pass][1];
                    att.clear[2] = k_clears[pass][2];
                    att.clear[3] = k_clears[pass][3];
                    rp.color = &att;
                    rp.color_count = 1u;
                    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
                    lnv_gpu_cmd_end_render_pass(cmd);
                    LNV_CHECK_OK(lnv_gpu_submit(gdev, cmd));
                    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
                    LNV_CHECK_OK(lnv_gpu_end_frame(gdev));
                    LNV_CHECK_OK(lnv_gpu_wait_idle(gdev));
                    twl_pump_ms_(p, 80u);

                    pthread_mutex_lock(&srv.mu);
                    for (i = 0u; i < srv.surf_count; ++i) {
                        if (srv.surfs[i].xdg_top_res != NULL) {
                            got_buf = srv.surfs[i].committed_has_buf;
                            got_commits = srv.surfs[i].buf_commit_calls;
                            got_fmt = srv.surfs[i].committed_buf_fmt;
                            got_px = srv.surfs[i].committed_px_center;
                        }
                    }
                    pthread_mutex_unlock(&srv.mu);

                    if (got_buf && got_commits > prev_commits) {
                        /* WL_SHM_FORMAT_ARGB8888 (0) on little-endian: byte3=A, byte2=R, byte1=G, byte0=B. */
                        const unsigned a = (got_px >> 24) & 0xFFu;
                        const unsigned r = (got_px >> 16) & 0xFFu;
                        const unsigned g = (got_px >> 8) & 0xFFu;
                        const unsigned b = got_px & 0xFFu;
                        LNV_CHECK_EQ_U64(got_fmt, 0u);
                        if (pass == 0u) {
                            LNV_CHECK_EQ_U64(got_px, 0u);
                        } else {
                            LNV_CHECK(r <= 3u);
                            LNV_CHECK(g >= 60u && g <= 68u);
                            LNV_CHECK(b >= 124u && b <= 132u);
                            LNV_CHECK(a >= 124u && a <= 132u);
                        }
                        printf("  executed (KI-1106 Wayland Vulkan pass %u): fmt=%u argb=(%u,%u,%u,%u)\n",
                               pass, got_fmt, a, r, g, b);
                    } else {
                        printf("  note (KI-1106 Wayland Vulkan pass %u): non-wl_shm present path (commits=%u)\n",
                               pass, got_commits);
                    }
                }
                lnv_gpu_swapchain_destroy(sc);
            } else {
                printf("  skip (KI-1106 Wayland Vulkan): swapchain create failed: %s\n", lnv_context_last_error(ctx));
            }
            lnv_gpu_device_destroy(gdev);
        } else {
            printf("  skip (KI-1106 Wayland Vulkan): Vulkan device unavailable\n");
        }

        pthread_mutex_lock(&srv.mu);
        LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
        pthread_mutex_unlock(&srv.mu);

        lnv_platform_window_destroy(w);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        twl_env_restore_(&sv);
        twl_srv_stop_(&srv);
    }
#endif
}

/* ---- Test 14: Outgoing Wayland drag with LnvDragDesc.offer & .session (RFC-0040 §6.2) ------- */
typedef struct TWlDragOfferSt {
    uint64_t expected_tid;
    bool all_on_platform_thread;
    uint32_t provide_count;
    uint32_t make_files_count;
    uint32_t release_count;
    bool oom_once;
    uint32_t slow_html_ms;
    LnvResult make_files_rc;
} TWlDragOfferSt;

static LnvResult twl_drag_offer_provide_(void *user, const char *type, LnvStrBuf *out)
{
    TWlDragOfferSt *st = (TWlDragOfferSt *)user;
    if (lnv_thread_current_id() != st->expected_tid) st->all_on_platform_thread = false;
    st->provide_count++;
    if (strcmp(type, "text/plain") == 0) {
        return lnv_strbuf_append(out, lnv_str_from_cstr("wl-lazy-plain"));
    }
    if (strcmp(type, "text/html") == 0) {
        if (st->slow_html_ms > 0u) {
            lnv_sleep_ns((int64_t)st->slow_html_ms * LNV_NS_PER_MS);
        }
        return lnv_strbuf_append(out, lnv_str_from_cstr("<i>wl</i>"));
    }
    if (strcmp(type, "text/uri-list") == 0) {
        return lnv_strbuf_append(out, lnv_str_from_cstr("file:///tmp/wl-lazy.txt\r\n"));
    }
    if (strcmp(type, "application/x-oom") == 0) {
        if (st->oom_once) {
            st->oom_once = false;
            return LNV_ERR_OUT_OF_MEMORY;
        }
        return lnv_strbuf_append(out, lnv_str_from_cstr("wl-after-oom"));
    }
    if (strcmp(type, "application/octet-stream") == 0) {
        static const size_t k_total = 32u * 1024u * 1024u;
        char chunk[4096];
        size_t i, rem = k_total;
        for (i = 0u; i < sizeof(chunk); ++i) chunk[i] = (char)((i * 37u + 13u) & 0xFFu);
        while (rem > 0u) {
            size_t n = rem < sizeof(chunk) ? rem : sizeof(chunk);
            LnvResult r = lnv_strbuf_append(out, lnv_str_make(chunk, n));
            if (r != LNV_OK) return r;
            rem -= n;
        }
        return LNV_OK;
    }
    return LNV_ERR_IO;
}

static LnvResult twl_drag_offer_make_files_(void *user)
{
    TWlDragOfferSt *st = (TWlDragOfferSt *)user;
    if (lnv_thread_current_id() != st->expected_tid) st->all_on_platform_thread = false;
    st->make_files_count++;
    return st->make_files_rc;
}

static void twl_drag_offer_release_(void *user)
{
    TWlDragOfferSt *st = (TWlDragOfferSt *)user;
    if (lnv_thread_current_id() != st->expected_tid) st->all_on_platform_thread = false;
    st->release_count++;
}

static bool twl_read_drag_pipe_(TWlSrv *srv, LnvPlatform *p, const char *mime, char *out_buf, size_t out_cap, size_t *out_len)
{
    TWlSrvCmd cmd;
    int rfd = -1;
    size_t got = 0u;
    int64_t deadline = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
    *out_len = 0u;
    if (out_cap > 0u) out_buf[0] = '\0';
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_DRAG_SEND_MIME;
    (void)snprintf(cmd.mime, sizeof(cmd.mime), "%s", mime);
    twl_srv_exec_(srv, cmd);
    pthread_mutex_lock(&srv->mu);
    rfd = srv->drag_send_read_fd;
    srv->drag_send_read_fd = -1;
    pthread_mutex_unlock(&srv->mu);
    if (rfd < 0) return false;
    while (lnv_time_now_ns() < deadline) {
        char tmp[256];
        ssize_t n;
        twl_pump_ms_(p, 10u);
        n = read(rfd, tmp, sizeof(tmp));
        if (n > 0) {
            size_t take = (got + (size_t)n < out_cap) ? (size_t)n : (out_cap > got + 1u ? out_cap - 1u - got : 0u);
            if (take > 0u) memcpy(out_buf + got, tmp, take);
            got += (size_t)n;
            continue;
        }
        if (n == 0) {
            close(rfd);
            if (out_cap > 0u) out_buf[got < out_cap ? got : out_cap - 1u] = '\0';
            *out_len = got;
            return true;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
        lnv_sleep_ns(2LL * LNV_NS_PER_MS);
    }
    close(rfd);
    return false;
}

static bool twl_wait_drag_complete_(LnvPlatform *p, uint64_t drag_id, LnvDragOutEventData *out)
{
    int64_t deadline = lnv_time_now_ns() + 2500LL * LNV_NS_PER_MS;
    LnvEvent ev;
    memset(out, 0, sizeof(*out));
    while (lnv_time_now_ns() < deadline) {
        if (lnv_platform_wait_event(p, 20LL * LNV_NS_PER_MS, &ev) &&
            ev.type == LNV_EVENT_DRAG_OUT_COMPLETE && ev.u.drag_out.drag_id == drag_id) {
            *out = ev.u.drag_out;
            return true;
        }
    }
    return false;
}

static void test_wayland_drag_out_offer_and_session(void)
{
    static const char *const k_all_types[5] = {
        "text/plain", "text/html", "text/uri-list", "application/x-oom", "application/x-err"
    };
    static const char *const k_text_types[1] = {"text/plain"};
    static const char *const k_file_types[1] = {"text/uri-list"};
    TWlSrv srv;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    TWlDragOfferSt ost;
    LnvDataOffer off;
    LnvDragDesc dd;
    LnvDragOutEventData end;
    uint64_t did = 0ull;
    char buf[256];
    size_t got_len = 0u;
    uint64_t main_tid = lnv_thread_current_id();

    if (!twl_srv_start_(&srv, false)) return;
    srv.dnd_mode = TWL_DND_MODE_LATEST_ONLY;
    twl_env_set_(&sv, &srv);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 240; wd.height = 160; wd.title = "WlDragOffer";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);

    /* 1. Lazy offer on platform thread + immediate precedence + caching + OOM retry + hover peek + cancel. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_POINTER_PRESS;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 40u);

    memset(&ost, 0, sizeof(ost));
    ost.expected_tid = main_tid;
    ost.all_on_platform_thread = true;
    ost.oom_once = true;
    ost.make_files_rc = LNV_OK;
    off = lnv_data_offer_default();
    off.types = k_all_types;
    off.type_count = 5u;
    off.provide = twl_drag_offer_provide_;
    off.make_files = twl_drag_offer_make_files_;
    off.release = twl_drag_offer_release_;
    off.user = &ost;

    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.text_utf8 = "wl-eager";
    dd.offer = &off;
    LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK && did != 0ull);
    twl_pump_ms_(p, 40u);
    LNV_CHECK_EQ_U64(ost.provide_count, 0u);
    LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
    LNV_CHECK_EQ_U64(ost.release_count, 0u);

    /* Immediate text_utf8 takes precedence. */
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/plain;charset=utf-8", buf, sizeof(buf), &got_len));
    LNV_CHECK(got_len == 8u && strcmp(buf, "wl-eager") == 0);
    LNV_CHECK_EQ_U64(ost.provide_count, 0u);

    /* text/html requested twice -> provide called ONCE (cached) on platform thread. */
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/html", buf, sizeof(buf), &got_len));
    LNV_CHECK(got_len == 9u && strcmp(buf, "<i>wl</i>") == 0);
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/html", buf, sizeof(buf), &got_len));
    LNV_CHECK(got_len == 9u && strcmp(buf, "<i>wl</i>") == 0);
    LNV_CHECK_EQ_U64(ost.provide_count, 1u);

    /* Non-OOM failure sticks; OOM retries. */
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "application/x-err", buf, sizeof(buf), &got_len) && got_len == 0u);
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "application/x-err", buf, sizeof(buf), &got_len) && got_len == 0u);
    LNV_CHECK_EQ_U64(ost.provide_count, 2u);
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "application/x-oom", buf, sizeof(buf), &got_len) && got_len == 0u);
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "application/x-oom", buf, sizeof(buf), &got_len));
    LNV_CHECK(got_len == 12u && strcmp(buf, "wl-after-oom") == 0);
    LNV_CHECK_EQ_U64(ost.provide_count, 4u);

    /* Hover peek of text/uri-list does NOT call make_files; cancelled does NOT call make_files. */
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/uri-list", buf, sizeof(buf), &got_len));
    LNV_CHECK(strstr(buf, "wl-lazy.txt") != NULL);
    LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
    cmd.actions = 4u; /* cancelled */
    twl_srv_exec_(&srv, cmd);
    LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
    LNV_CHECK(!end.accepted && !end.dropped && !end.outside && !end.remove_source && end.result == LNV_OK);
    LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
    LNV_CHECK_EQ_U64(ost.release_count, 1u);
    LNV_CHECK(ost.all_on_platform_thread);

    /* 2. External MOVE on text offer -> remove_source == true, dropped == true, outside == true. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_POINTER_PRESS;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 40u);
    memset(&ost, 0, sizeof(ost));
    ost.expected_tid = main_tid;
    ost.all_on_platform_thread = true;
    off = lnv_data_offer_default();
    off.types = k_text_types;
    off.type_count = 1u;
    off.provide = twl_drag_offer_provide_;
    off.release = twl_drag_offer_release_;
    off.user = &ost;
    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.offer = &off;
    LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
    twl_pump_ms_(p, 30u);
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
    cmd.action = 2u;  /* MOVE */
    cmd.actions = 1u; /* dnd_drop_performed */
    twl_srv_exec_(&srv, cmd);
    LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/plain;charset=utf-8", buf, sizeof(buf), &got_len));
    LNV_CHECK(got_len == 13u && strcmp(buf, "wl-lazy-plain") == 0);
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
    cmd.actions = 2u; /* dnd_finished */
    twl_srv_exec_(&srv, cmd);
    LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
    LNV_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_MOVE && end.remove_source);
    LNV_CHECK(end.dropped && end.outside && end.result == LNV_OK);
    LNV_CHECK_EQ_U64(ost.provide_count, 1u);
    LNV_CHECK_EQ_U64(ost.release_count, 1u);
    LNV_CHECK(ost.all_on_platform_thread);

    /* 3. External MOVE on file offer: make_files runs ONCE on drop, remove_source == false;
     * failure in make_files fails the drag with LNV_ERR_IO. */
    {
        int sub;
        for (sub = 0; sub < 2; ++sub) {
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = TWL_CMD_POINTER_PRESS;
            twl_srv_exec_(&srv, cmd);
            twl_pump_ms_(p, 40u);
            memset(&ost, 0, sizeof(ost));
            ost.expected_tid = main_tid;
            ost.all_on_platform_thread = true;
            ost.make_files_rc = (sub == 0) ? LNV_OK : LNV_ERR_IO;
            off = lnv_data_offer_default();
            off.types = k_file_types;
            off.type_count = 1u;
            off.provide = twl_drag_offer_provide_;
            off.make_files = twl_drag_offer_make_files_;
            off.release = twl_drag_offer_release_;
            off.user = &ost;
            dd = lnv_drag_desc_default();
            dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
            dd.offer = &off;
            LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
            twl_pump_ms_(p, 30u);
            memset(&cmd, 0, sizeof(cmd));
            cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
            cmd.action = 2u;  /* MOVE */
            cmd.actions = 1u; /* dnd_drop_performed */
            twl_srv_exec_(&srv, cmd);
            twl_pump_ms_(p, 20u);
            LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/uri-list", buf, sizeof(buf), &got_len));
            if (sub == 0) {
                LNV_CHECK(strstr(buf, "wl-lazy.txt") != NULL);
                LNV_CHECK_EQ_U64(ost.make_files_count, 1u);
                memset(&cmd, 0, sizeof(cmd));
                cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
                cmd.actions = 2u; /* dnd_finished */
                twl_srv_exec_(&srv, cmd);
                LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
                LNV_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_MOVE && !end.remove_source);
                LNV_CHECK(end.dropped && end.outside && end.result == LNV_OK);
            } else {
                LNV_CHECK_EQ_U64(got_len, 0u);
                LNV_CHECK_EQ_U64(ost.make_files_count, 1u);
                memset(&cmd, 0, sizeof(cmd));
                cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
                cmd.actions = 2u; /* dnd_finished */
                twl_srv_exec_(&srv, cmd);
                LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
                LNV_CHECK(!end.accepted && !end.remove_source && end.result == LNV_ERR_IO);
            }
            LNV_CHECK_EQ_U64(ost.release_count, 1u);
            LNV_CHECK(ost.all_on_platform_thread);
        }
    }

    /* 4. Own-window session via desc.session directly: delivers in.session, skips provide/make_files,
     * outside == false, allows own MOVE when external allowed is COPY only. */
    {
        TWlDropCap cap;
        int session_tok = 77;
        memset(&cap, 0, sizeof(cap));
        cap.reply_action = LNV_DRAG_ACTION_MOVE;
        cap.drop_reply_action = LNV_DRAG_ACTION_MOVE;
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_POINTER_PRESS;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);

        memset(&ost, 0, sizeof(ost));
        ost.expected_tid = main_tid;
        ost.all_on_platform_thread = true;
        ost.make_files_rc = LNV_OK;
        off = lnv_data_offer_default();
        off.types = k_file_types;
        off.type_count = 1u;
        off.provide = twl_drag_offer_provide_;
        off.make_files = twl_drag_offer_make_files_;
        off.release = twl_drag_offer_release_;
        off.user = &ost;
        dd = lnv_drag_desc_default();
        dd.allowed_actions = LNV_DRAG_ACTION_COPY;
        dd.offer = &off;
        dd.session = &session_tok;
        LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
        twl_pump_ms_(p, 30u);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_OWN_ENTER;
        cmd.x = 50; cmd.y = 50; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 60u);
        LNV_CHECK(cap.over_count > 0u && cap.last_session == (void *)&session_tok);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        /* drop_in_wayland handles DROP synchronously and calls wl_data_offer.finish, which causes
         * the compositor to post wl_data_source.dnd_finished directly to our outgoing drag source. */
        LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
        LNV_CHECK_EQ_U64(cap.drop_count, 1u);
        LNV_CHECK(cap.last_session == (void *)&session_tok);
        LNV_CHECK(end.accepted && end.action == LNV_DRAG_ACTION_COPY && !end.remove_source);
        LNV_CHECK(end.dropped && !end.outside && end.result == LNV_OK);
        LNV_CHECK_EQ_U64(ost.provide_count, 0u);
        LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
        LNV_CHECK_EQ_U64(ost.release_count, 1u);
        LNV_CHECK(ost.all_on_platform_thread);
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    }

    /* 4b. Own-window race: worker sees dnd_drop_performed BEFORE platform thread processes
     * wl_data_device.drop while hovering our window -> must NOT spuriously call make_files. */
    {
        TWlDropCap cap;
        int session_tok = 88;
        memset(&cap, 0, sizeof(cap));
        cap.reply_action = LNV_DRAG_ACTION_COPY;
        cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_POINTER_PRESS;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);

        memset(&ost, 0, sizeof(ost));
        ost.expected_tid = main_tid;
        ost.all_on_platform_thread = true;
        ost.make_files_rc = LNV_OK;
        off = lnv_data_offer_default();
        off.types = k_file_types;
        off.type_count = 1u;
        off.provide = twl_drag_offer_provide_;
        off.make_files = twl_drag_offer_make_files_;
        off.release = twl_drag_offer_release_;
        off.user = &ost;
        dd = lnv_drag_desc_default();
        dd.allowed_actions = LNV_DRAG_ACTION_COPY;
        dd.offer = &off;
        dd.session = &session_tok;
        LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
        twl_pump_ms_(p, 30u);

        /* Hover over own window and peek text/uri-list (sets offer_gave_files = true). */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_OWN_ENTER;
        cmd.x = 50; cmd.y = 50; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/uri-list", buf, sizeof(buf), &got_len));
        LNV_CHECK_EQ_U64(ost.make_files_count, 0u);

        /* Deliver dnd_drop_performed to worker BEFORE wl_data_device.drop reaches platform thread. */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
        cmd.action = 1u;
        cmd.actions = 1u; /* dnd_drop_performed only */
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 50u);
        LNV_CHECK_EQ_U64(ost.make_files_count, 0u);

        /* Now deliver wl_data_device.drop on our window; session drop completes cleanly. */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_DROP;
        twl_srv_exec_(&srv, cmd);
        LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
        LNV_CHECK(end.accepted && end.dropped && !end.outside && end.result == LNV_OK);
        LNV_CHECK_EQ_U64(ost.make_files_count, 0u);
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    }

    /* 4c. Reverse race: wl_data_device.leave + wl_data_source.dnd_drop_performed arrive back-to-back
     * while hover_active is still true in the platform thread -> drain_lazy_sends_ must re-dispatch
     * hover_queue before checking own_target so make_files DOES run for an external drop. */
    {
        TWlDropCap cap;
        int session_tok = 89;
        void *wstate = lnv_sdl_drag_state_for_test_(p);
        LNV_REQUIRE(wstate != NULL);
        memset(&cap, 0, sizeof(cap));
        cap.reply_action = LNV_DRAG_ACTION_COPY;
        cap.drop_reply_action = LNV_DRAG_ACTION_COPY;
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, twl_drop_fn_, &cap));

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_POINTER_PRESS;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);

        memset(&ost, 0, sizeof(ost));
        ost.expected_tid = main_tid;
        ost.all_on_platform_thread = true;
        ost.make_files_rc = LNV_OK;
        off = lnv_data_offer_default();
        off.types = k_file_types;
        off.type_count = 1u;
        off.provide = twl_drag_offer_provide_;
        off.make_files = twl_drag_offer_make_files_;
        off.release = twl_drag_offer_release_;
        off.user = &ost;
        dd = lnv_drag_desc_default();
        dd.allowed_actions = LNV_DRAG_ACTION_COPY;
        dd.offer = &off;
        dd.session = &session_tok;
        LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
        twl_pump_ms_(p, 30u);

        /* Hover over own window and peek text/uri-list (sets hover_active=true, offer_gave_files=true). */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_OWN_ENTER;
        cmd.x = 50; cmd.y = 50; cmd.action = 1u;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);
        LNV_CHECK(twl_read_drag_pipe_(&srv, p, "text/uri-list", buf, sizeof(buf), &got_len));
        LNV_CHECK_EQ_U64(ost.make_files_count, 0u);

        /* Send leave + dnd_drop_performed back-to-back without pumping platform in between;
         * worker thread reads the socket so leave sits pending in hover_queue while drop_now is set. */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DND_LEAVE;
        twl_srv_exec_(&srv, cmd);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
        cmd.action = 1u;
        cmd.actions = 1u; /* dnd_drop_performed */
        twl_srv_exec_(&srv, cmd);
        lnv_sleep_ns(40LL * LNV_NS_PER_MS);

        /* Run drag_pump directly (as occurs when the race lands after hover_pump in the same tick). */
        lnv_wayland_drag_pump_(p, wstate);
        LNV_CHECK_EQ_U64(ost.make_files_count, 1u);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
        cmd.actions = 2u; /* dnd_finished */
        twl_srv_exec_(&srv, cmd);
        LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
        LNV_CHECK(end.accepted && end.dropped && end.outside && end.result == LNV_OK);
        LNV_CHECK_EQ_U64(ost.make_files_count, 1u);
        LNV_CHECK_OK(lnv_platform_set_drop_handler(p, NULL, NULL));
    }

    /* 5. Large 32 MiB lazy provide with a slow reader spanning past the drop-finish timeout:
     * worker thread must own the send job and slide the deadline on progress so finish reports accepted. */
    {
        static const char *const k_bin_types[1] = {"application/octet-stream"};
        static const size_t k_expect = 32u * 1024u * 1024u;
        uint8_t *rbuf = (uint8_t *)malloc(256u * 1024u);
        int rfd = -1;
        size_t total = 0u;
        bool bad_byte = false;
        bool early_end = false;
        int64_t t_end;
        LNV_REQUIRE(rbuf != NULL);

        lnv_wl_set_drop_finish_timeout_ms_for_test_(300u);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_POINTER_PRESS;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);

        memset(&ost, 0, sizeof(ost));
        ost.expected_tid = main_tid;
        ost.all_on_platform_thread = true;
        off = lnv_data_offer_default();
        off.types = k_bin_types;
        off.type_count = 1u;
        off.provide = twl_drag_offer_provide_;
        off.release = twl_drag_offer_release_;
        off.user = &ost;
        dd = lnv_drag_desc_default();
        dd.allowed_actions = LNV_DRAG_ACTION_COPY;
        dd.offer = &off;
        LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
        twl_pump_ms_(p, 30u);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
        cmd.action = 1u;  /* COPY */
        cmd.actions = 1u; /* dnd_drop_performed */
        twl_srv_exec_(&srv, cmd);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_SEND_MIME;
        (void)snprintf(cmd.mime, sizeof(cmd.mime), "%s", "application/octet-stream");
        twl_srv_exec_(&srv, cmd);
        pthread_mutex_lock(&srv.mu);
        rfd = srv.drag_send_read_fd;
        srv.drag_send_read_fd = -1;
        pthread_mutex_unlock(&srv.mu);
        LNV_REQUIRE(rfd >= 0);

        /* Pump once so platform thread runs provide() and hands off the 32 MiB send job. */
        twl_pump_ms_(p, 40u);

        /* Read slowly (~64 chunks * 10 ms = ~640 ms > 300 ms timeout) without constantly pumping p. */
        t_end = lnv_time_now_ns() + 10000LL * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < t_end) {
            ssize_t n = read(rfd, rbuf, 256u * 1024u);
            if (n > 0) {
                size_t k;
                for (k = 0u; k < (size_t)n; k += 4096u) {
                    uint8_t want = (uint8_t)((((total + k) & 4095u) * 37u + 13u) & 0xFFu);
                    if (rbuf[k] != want) bad_byte = true;
                }
                total += (size_t)n;
                if ((total % (512u * 1024u)) < (size_t)n) {
                    LnvEvent ev;
                    lnv_sleep_ns(10LL * LNV_NS_PER_MS);
                    while (lnv_platform_poll_event(p, &ev)) {
                        if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE && ev.u.drag_out.drag_id == did) {
                            early_end = true;
                        }
                    }
                }
                continue;
            }
            if (n == 0) break;
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
            lnv_sleep_ns(2LL * LNV_NS_PER_MS);
        }
        (void)close(rfd);
        free(rbuf);

        LNV_CHECK(!early_end);
        LNV_CHECK_EQ_U64(total, k_expect);
        LNV_CHECK(!bad_byte);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
        cmd.actions = 2u; /* dnd_finished */
        twl_srv_exec_(&srv, cmd);
        LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
        LNV_CHECK(end.accepted && end.dropped && end.outside && end.result == LNV_OK);
        LNV_CHECK_EQ_U64(ost.provide_count, 1u);
        LNV_CHECK_EQ_U64(ost.release_count, 1u);
        LNV_CHECK(ost.all_on_platform_thread);
        lnv_wl_set_drop_finish_timeout_ms_for_test_(0u);
    }

    /* 6. Batched lazy provide where a fast first request finishes on the worker while a slow second
     * request spans past the drop-finish timeout: lazy_providing must keep has_lazy_work set so
     * the deadline cannot fire prematurely mid-provide. */
    {
        static const char *const k_two_types[2] = {"text/plain", "text/html"};
        int rfd1 = -1, rfd2 = -1;
        char b1[64], b2[64];
        size_t n1 = 0u, n2 = 0u;
        int64_t t_end;
        bool early_end = false;

        lnv_wl_set_drop_finish_timeout_ms_for_test_(150u);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_POINTER_PRESS;
        twl_srv_exec_(&srv, cmd);
        twl_pump_ms_(p, 40u);

        memset(&ost, 0, sizeof(ost));
        ost.expected_tid = main_tid;
        ost.all_on_platform_thread = true;
        ost.slow_html_ms = 350u;
        off = lnv_data_offer_default();
        off.types = k_two_types;
        off.type_count = 2u;
        off.provide = twl_drag_offer_provide_;
        off.release = twl_drag_offer_release_;
        off.user = &ost;
        dd = lnv_drag_desc_default();
        dd.allowed_actions = LNV_DRAG_ACTION_COPY;
        dd.offer = &off;
        LNV_REQUIRE(lnv_platform_start_drag(p, w, &dd, &did) == LNV_OK);
        twl_pump_ms_(p, 30u);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
        cmd.action = 1u;
        cmd.actions = 1u; /* dnd_drop_performed */
        twl_srv_exec_(&srv, cmd);

        /* Enqueue BOTH send requests before pumping p so drain_lazy_sends_ detaches both at once. */
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_SEND_MIME;
        (void)snprintf(cmd.mime, sizeof(cmd.mime), "%s", "text/plain;charset=utf-8");
        twl_srv_exec_(&srv, cmd);
        pthread_mutex_lock(&srv.mu);
        rfd1 = srv.drag_send_read_fd;
        srv.drag_send_read_fd = -1;
        pthread_mutex_unlock(&srv.mu);

        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_SEND_MIME;
        (void)snprintf(cmd.mime, sizeof(cmd.mime), "%s", "text/html");
        twl_srv_exec_(&srv, cmd);
        pthread_mutex_lock(&srv.mu);
        rfd2 = srv.drag_send_read_fd;
        srv.drag_send_read_fd = -1;
        pthread_mutex_unlock(&srv.mu);
        LNV_REQUIRE(rfd1 >= 0 && rfd2 >= 0);

        lnv_sleep_ns(40LL * LNV_NS_PER_MS);
        {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE && ev.u.drag_out.drag_id == did) {
                    early_end = true;
                }
            }
        }

        memset(b1, 0, sizeof(b1));
        memset(b2, 0, sizeof(b2));
        t_end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < t_end && (rfd1 >= 0 || rfd2 >= 0)) {
            if (rfd1 >= 0) {
                ssize_t r = read(rfd1, b1 + n1, sizeof(b1) - 1u - n1);
                if (r > 0) n1 += (size_t)r;
                else if (r == 0) { (void)close(rfd1); rfd1 = -1; }
            }
            if (rfd2 >= 0) {
                ssize_t r = read(rfd2, b2 + n2, sizeof(b2) - 1u - n2);
                if (r > 0) n2 += (size_t)r;
                else if (r == 0) { (void)close(rfd2); rfd2 = -1; }
            }
            lnv_sleep_ns(2LL * LNV_NS_PER_MS);
        }
        if (rfd1 >= 0) (void)close(rfd1);
        if (rfd2 >= 0) (void)close(rfd2);

        LNV_CHECK(!early_end);
        LNV_CHECK(n1 == 13u && strcmp(b1, "wl-lazy-plain") == 0);
        LNV_CHECK(n2 == 9u && strcmp(b2, "<i>wl</i>") == 0);
        memset(&cmd, 0, sizeof(cmd));
        cmd.kind = TWL_CMD_DRAG_ACTION_AND_DROP;
        cmd.actions = 2u; /* dnd_finished */
        twl_srv_exec_(&srv, cmd);
        LNV_REQUIRE(twl_wait_drag_complete_(p, did, &end));
        LNV_CHECK(end.accepted && end.dropped && end.outside && end.result == LNV_OK);
        LNV_CHECK_EQ_U64(ost.provide_count, 2u);
        LNV_CHECK_EQ_U64(ost.release_count, 1u);
        LNV_CHECK(ost.all_on_platform_thread);
        lnv_wl_set_drop_finish_timeout_ms_for_test_(0u);
    }

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);

    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ---- Wayland display color via SDL3 properties & SDL_EVENT_WINDOW_HDR_STATE_CHANGED (RFC-0055 §10) ---- */
static struct {
    bool has_cm;
    float sdr_white;
    float headroom;
    bool hdr_enabled;
    uint32_t props_calls;
} g_twl_color_;

static bool twl_color_has_cm_(const void *wl_state)
{
    LNV_UNUSED(wl_state);
    return g_twl_color_.has_cm;
}

static bool twl_color_hdr_props_(void *sdl_window, float *out_sdr_white, float *out_headroom, bool *out_hdr_enabled)
{
    if (sdl_window == NULL) return false;
    g_twl_color_.props_calls++;
    *out_sdr_white = g_twl_color_.sdr_white;
    *out_headroom = g_twl_color_.headroom;
    *out_hdr_enabled = g_twl_color_.hdr_enabled;
    return true;
}

static const LnvWaylandColorSystem_ g_twl_color_sys_ = {
    twl_color_has_cm_,
    twl_color_hdr_props_,
};

static void twl_push_hdr_changed_(const LnvPlatformWindow *w)
{
    SDL_Window *win = (SDL_Window *)lnv_sdl_window_handle_(w);
    SDL_Event ev;
    if (win == NULL) return;
    SDL_zero(ev);
    ev.type = SDL_EVENT_WINDOW_HDR_STATE_CHANGED;
    ev.window.windowID = SDL_GetWindowID(win);
    (void)SDL_PushEvent(&ev);
}

static void test_wayland_display_color(void)
{
    TWlSrv srv;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvWindowDisplayColor c = lnv_window_display_color_init();
    LnvEvent ev;
    uint32_t wid;
    uint32_t color_events = 0u;
    int i;

    if (!twl_srv_start_(&srv, false)) {
        printf("  SKIP: libwayland-server.so.0 unavailable\n");
        return;
    }
    twl_env_set_(&sv, &srv);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.title = "wl-color";
    wd.width = 240;
    wd.height = 160;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    wid = lnv_platform_window_id(w);
    twl_pump_ms_(p, 30u);

    /* 1. Without wp_color_manager_v1: caps_ex.window_display_color is false and query returns UNKNOWN. */
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.window_display_color);
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    LNV_CHECK_EQ_INT(c.kind, LNV_DISPLAY_COLOR_UNKNOWN);

    /* 2. Swap in the test system table (simulating a compositor with color-management-v1):
     *    SDL_EVENT_WINDOW_HDR_STATE_CHANGED triggers LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED. */
    memset(&g_twl_color_, 0, sizeof(g_twl_color_));
    g_twl_color_.has_cm = true;
    g_twl_color_.sdr_white = 2.5f;
    g_twl_color_.headroom = 4.0f;
    g_twl_color_.hdr_enabled = true;
    lnv_wayland_color_use_for_test_(&g_twl_color_sys_);

    twl_push_hdr_changed_(w);
    for (i = 0; i < 20 && color_events == 0u; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED && ev.window_id == wid) {
                color_events++;
            }
        }
        if (color_events == 0u) lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(color_events, 1u);
    LNV_CHECK(g_twl_color_.props_calls >= 1u);

    c = lnv_window_display_color_init();
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    LNV_CHECK_EQ_INT(c.kind, LNV_DISPLAY_COLOR_HDR);
    LNV_CHECK(fabsf(c.white - 2.5f) < 1e-4f);
    LNV_CHECK(fabsf(c.white_nits - 200.0f) < 1e-2f);
    LNV_CHECK(fabsf(c.headroom - 4.0f) < 1e-4f);

    /* 3. Update headroom via another HDR_STATE_CHANGED -> second event + updated state. */
    g_twl_color_.sdr_white = 3.0f;
    g_twl_color_.headroom = 6.0f;
    twl_push_hdr_changed_(w);
    for (i = 0; i < 20 && color_events == 1u; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED && ev.window_id == wid) {
                color_events++;
            }
        }
        if (color_events == 1u) lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(color_events, 2u);
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    LNV_CHECK(fabsf(c.white - 3.0f) < 1e-4f);
    LNV_CHECK(fabsf(c.white_nits - 240.0f) < 1e-2f);
    LNV_CHECK(fabsf(c.headroom - 6.0f) < 1e-4f);

    /* 4. Unchanged HDR properties on event -> no duplicate LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED. */
    twl_push_hdr_changed_(w);
    for (i = 0; i < 10; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED && ev.window_id == wid) {
                color_events++;
            }
        }
        lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(color_events, 2u);

    /* 5. Back to SDR -> event emitted and kind becomes SRGB. */
    g_twl_color_.sdr_white = 1.0f;
    g_twl_color_.headroom = 1.0f;
    g_twl_color_.hdr_enabled = false;
    twl_push_hdr_changed_(w);
    for (i = 0; i < 20 && color_events == 2u; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED && ev.window_id == wid) {
                color_events++;
            }
        }
        if (color_events == 2u) lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_U64(color_events, 3u);
    LNV_CHECK_OK(lnv_platform_window_display_color(p, w, &c));
    LNV_CHECK_EQ_INT(c.kind, LNV_DISPLAY_COLOR_SRGB);
    LNV_CHECK(fabsf(c.headroom - 1.0f) < 1e-4f);

    lnv_wayland_color_use_for_test_(NULL);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ---- Wayland wp_fractional_scale_v1 audit (T5-REF-13): 1.25x & 1.5x sizes and pointer coords ---- */
static void test_wayland_fractional_scale(void)
{
    TWlSrv srv;
    TWlEnvSave sv;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    LnvEvent ev;
    int32_t dw = 0, dh = 0, pw = 0, ph = 0;
    float sc;
    bool got_scale, got_motion;
    float ev_scale = 0.0f, mx = -1.0f, my = -1.0f;
    int i;

    if (!twl_srv_start_full_(&srv, false, false, false, true)) {
        printf("  SKIP: libwayland-server.so.0 unavailable\n");
        return;
    }
    twl_env_set_(&sv, &srv);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.title = "wl-frac";
    wd.width = 320;
    wd.height = 200;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 40u);

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK(srv.viewport_get_calls >= 1u);
    LNV_CHECK(srv.frac_get_calls >= 1u);
    pthread_mutex_unlock(&srv.mu);

    /* 1. 1.25x (150/120) on even 320x200 window -> 320x200 DIP, 400x250 px, exact pointer DIP coords. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FRACTIONAL_SCALE;
    cmd.action = 150u;
    twl_srv_exec_(&srv, cmd);

    got_scale = false;
    for (i = 0; i < 30 && !got_scale; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_WINDOW_SCALE_CHANGED) {
                got_scale = true;
                ev_scale = ev.u.window.scale;
            }
        }
        if (!got_scale) lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK(got_scale);
    LNV_CHECK(fabsf(ev_scale - 1.25f) < 0.01f);
    sc = lnv_platform_window_content_scale(w);
    LNV_CHECK(fabsf(sc - 1.25f) < 0.01f);
    lnv_platform_window_size(w, &dw, &dh);
    lnv_platform_window_pixel_size(w, &pw, &ph);
    LNV_CHECK_EQ_INT(dw, 320);
    LNV_CHECK_EQ_INT(dh, 200);
    LNV_CHECK_EQ_INT(pw, 400);
    LNV_CHECK_EQ_INT(ph, 250);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_POINTER_MOTION;
    cmd.x = 120 * 256 + 128; /* 120.5 DIP */
    cmd.y = 80 * 256 + 64;   /* 80.25 DIP */
    cmd.action = 1u;
    twl_srv_exec_(&srv, cmd);

    got_motion = false;
    for (i = 0; i < 30 && !got_motion; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_POINTER_MOVE) {
                got_motion = true;
                mx = ev.u.pointer.x;
                my = ev.u.pointer.y;
            }
        }
        if (!got_motion) lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK(got_motion);
    LNV_CHECK(fabsf(mx - 120.5f) < 0.05f);
    LNV_CHECK(fabsf(my - 80.25f) < 0.05f);

    /* 2. 1.5x (180/120) on even 320x200 window -> 320x200 DIP, 480x300 px, exact pointer DIP coords. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FRACTIONAL_SCALE;
    cmd.action = 180u;
    twl_srv_exec_(&srv, cmd);

    got_scale = false;
    for (i = 0; i < 30 && !got_scale; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_WINDOW_SCALE_CHANGED) {
                got_scale = true;
                ev_scale = ev.u.window.scale;
            }
        }
        if (!got_scale) lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK(got_scale);
    LNV_CHECK(fabsf(ev_scale - 1.5f) < 0.01f);
    sc = lnv_platform_window_content_scale(w);
    LNV_CHECK(fabsf(sc - 1.5f) < 0.01f);
    lnv_platform_window_size(w, &dw, &dh);
    lnv_platform_window_pixel_size(w, &pw, &ph);
    LNV_CHECK_EQ_INT(dw, 320);
    LNV_CHECK_EQ_INT(dh, 200);
    LNV_CHECK_EQ_INT(pw, 480);
    LNV_CHECK_EQ_INT(ph, 300);

    /* 3. Odd logical size (101x99) at 1.5x -> pixel size 152x149; pointer DIP coords must NOT drift
     *    from pixel-rounding error in pixel_w / logical_w (152/101 != 1.5). */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_RESIZE_CONFIGURE;
    cmd.x = 101;
    cmd.y = 99;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 50u);
    lnv_platform_window_size(w, &dw, &dh);
    lnv_platform_window_pixel_size(w, &pw, &ph);
    LNV_CHECK_EQ_INT(dw, 101);
    LNV_CHECK_EQ_INT(dh, 99);
    LNV_CHECK(pw >= 151 && pw <= 152);
    LNV_CHECK(ph >= 148 && ph <= 149);

    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_POINTER_MOTION;
    cmd.x = 90 * 256; /* 90.0 DIP */
    cmd.y = 50 * 256; /* 50.0 DIP */
    cmd.action = 2u;
    twl_srv_exec_(&srv, cmd);

    got_motion = false;
    for (i = 0; i < 30 && !got_motion; ++i) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_POINTER_MOVE) {
                got_motion = true;
                mx = ev.u.pointer.x;
                my = ev.u.pointer.y;
            }
        }
        if (!got_motion) lnv_sleep_ns(5LL * LNV_NS_PER_MS);
    }
    LNV_CHECK(got_motion);
    LNV_CHECK(fabsf(mx - 90.0f) < 0.05f);
    LNV_CHECK(fabsf(my - 50.0f) < 0.05f);

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);

    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

/* ==== Test 17 (KI-2056): Wayland legacy drop portal file transfer (fake D-Bus portal) ========= */

typedef enum TWlPortalMode {
    TWL_PORTAL_OK = 0,
    TWL_PORTAL_EMPTY = 1,
    TWL_PORTAL_ERROR = 2,
    TWL_PORTAL_HANG = 3
} TWlPortalMode;

typedef struct TWlPortalSrv {
    int listen_fd;
    int stop_pipe[2];
    pthread_t th;
    bool started;
    pthread_mutex_t mu;
    TWlPortalMode mode;
    const char *expected_key;
    const char *reply_paths[4];
    uint32_t reply_count;
    uint32_t calls;
    bool saw_method;
    bool saw_expected_key;
} TWlPortalSrv;

static uint32_t twl_u32_le_(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void twl_put_u32_le_(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static bool twl_mem_contains_(const unsigned char *hay, size_t hlen, const char *needle)
{
    size_t nlen = strlen(needle), i;
    if (nlen == 0u || nlen > hlen) return false;
    for (i = 0u; i + nlen <= hlen; ++i) {
        if (memcmp(hay + i, needle, nlen) == 0) return true;
    }
    return false;
}

static void twl_portal_write_all_(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0u;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        off += (size_t)n;
    }
}

static bool twl_portal_read_line_(int fd, int stop_fd, char *out, size_t cap)
{
    size_t len = 0u;
    for (;;) {
        struct pollfd pfds[2];
        unsigned char ch = 0u;
        ssize_t n;
        pfds[0].fd = stop_fd; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = fd;      pfds[1].events = POLLIN; pfds[1].revents = 0;
        if (poll(pfds, 2u, 2000) <= 0) return false;
        if ((pfds[0].revents & POLLIN) != 0) return false;
        n = recv(fd, &ch, 1u, 0);
        if (n <= 0) return false;
        if (len == 0u && ch == 0u) continue;
        if (ch == '\n') {
            if (len > 0u && out[len - 1u] == '\r') len--;
            out[len] = '\0';
            return true;
        }
        if (len + 1u < cap) out[len++] = (char)ch;
    }
}

static bool twl_portal_recv_exact_(int fd, int stop_fd, unsigned char *buf, size_t need)
{
    size_t got = 0u;
    while (got < need) {
        struct pollfd pfds[2];
        ssize_t n;
        pfds[0].fd = stop_fd; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = fd;      pfds[1].events = POLLIN; pfds[1].revents = 0;
        if (poll(pfds, 2u, 2000) <= 0) return false;
        if ((pfds[0].revents & POLLIN) != 0) return false;
        n = recv(fd, buf + got, need - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return true;
}

static bool twl_portal_recv_dbus_(int fd, int stop_fd, unsigned char *buf, size_t cap,
                                  size_t *out_len, uint32_t *out_serial)
{
    uint32_t body_len, hdr_len;
    size_t padded_hdr, total;
    if (!twl_portal_recv_exact_(fd, stop_fd, buf, 16u)) return false;
    body_len = twl_u32_le_(buf + 4u);
    *out_serial = twl_u32_le_(buf + 8u);
    hdr_len = twl_u32_le_(buf + 12u);
    padded_hdr = 16u + (((size_t)hdr_len + 7u) & ~7u);
    total = padded_hdr + (size_t)body_len;
    if (total > cap) return false;
    if (total > 16u && !twl_portal_recv_exact_(fd, stop_fd, buf + 16u, total - 16u)) return false;
    *out_len = total;
    return true;
}

static void twl_portal_send_hello_(int fd, uint32_t reply_serial, uint32_t srv_serial)
{
    unsigned char pkt[41];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (unsigned char)'l';
    pkt[1] = 2u; /* METHOD_RETURN */
    pkt[3] = 1u;
    twl_put_u32_le_(pkt + 4u, 9u);
    twl_put_u32_le_(pkt + 8u, srv_serial);
    twl_put_u32_le_(pkt + 12u, 15u);
    pkt[16] = 5u; pkt[17] = 1u; pkt[18] = (unsigned char)'u'; pkt[19] = 0u;
    twl_put_u32_le_(pkt + 20u, reply_serial);
    pkt[24] = 8u; pkt[25] = 1u; pkt[26] = (unsigned char)'g'; pkt[27] = 0u;
    pkt[28] = 1u; pkt[29] = (unsigned char)'s'; pkt[30] = 0u;
    twl_put_u32_le_(pkt + 32u, 4u);
    memcpy(pkt + 36u, ":1.1", 5u);
    twl_portal_write_all_(fd, pkt, sizeof(pkt));
}

static void twl_portal_send_as_reply_(int fd, uint32_t reply_serial, uint32_t srv_serial,
                                      const char *const *paths, uint32_t count)
{
    unsigned char pkt[1024];
    size_t pos = 36u;
    uint32_t i;
    memset(pkt, 0, sizeof(pkt));
    for (i = 0u; i < count; ++i) {
        size_t slen = strlen(paths[i]);
        if (i > 0u) pos = (pos + 3u) & ~3u;
        if (pos + 4u + slen + 1u > sizeof(pkt)) break;
        twl_put_u32_le_(pkt + pos, (uint32_t)slen);
        memcpy(pkt + pos + 4u, paths[i], slen + 1u);
        pos += 4u + slen + 1u;
    }
    pkt[0] = (unsigned char)'l';
    pkt[1] = 2u; /* METHOD_RETURN */
    pkt[3] = 1u;
    twl_put_u32_le_(pkt + 4u, (uint32_t)(pos - 32u));
    twl_put_u32_le_(pkt + 8u, srv_serial);
    twl_put_u32_le_(pkt + 12u, 16u);
    /* Field 5: REPLY_SERIAL */
    pkt[16] = 5u; pkt[17] = 1u; pkt[18] = (unsigned char)'u'; pkt[19] = 0u;
    twl_put_u32_le_(pkt + 20u, reply_serial);
    /* Field 8: SIGNATURE = "as" */
    pkt[24] = 8u; pkt[25] = 1u; pkt[26] = (unsigned char)'g'; pkt[27] = 0u;
    pkt[28] = 2u; pkt[29] = (unsigned char)'a'; pkt[30] = (unsigned char)'s'; pkt[31] = 0u;
    /* Body: array byte length */
    twl_put_u32_le_(pkt + 32u, (uint32_t)(pos - 36u));
    twl_portal_write_all_(fd, pkt, pos);
}

static void twl_portal_send_error_(int fd, uint32_t reply_serial, uint32_t srv_serial, const char *err_name)
{
    unsigned char pkt[160];
    size_t nlen = strlen(err_name);
    size_t f4_end = 16u + 4u + 4u + nlen + 1u;
    size_t f5_off = (f4_end + 7u) & ~7u;
    size_t hdr_arr_len = (f5_off + 8u) - 16u;
    size_t total = 16u + ((hdr_arr_len + 7u) & ~7u);
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (unsigned char)'l';
    pkt[1] = 3u; /* ERROR */
    pkt[3] = 1u;
    twl_put_u32_le_(pkt + 4u, 0u);
    twl_put_u32_le_(pkt + 8u, srv_serial);
    twl_put_u32_le_(pkt + 12u, (uint32_t)hdr_arr_len);
    pkt[16] = 4u; pkt[17] = 1u; pkt[18] = (unsigned char)'s'; pkt[19] = 0u;
    twl_put_u32_le_(pkt + 20u, (uint32_t)nlen);
    memcpy(pkt + 24u, err_name, nlen + 1u);
    pkt[f5_off] = 5u; pkt[f5_off + 1u] = 1u; pkt[f5_off + 2u] = (unsigned char)'u'; pkt[f5_off + 3u] = 0u;
    twl_put_u32_le_(pkt + f5_off + 4u, reply_serial);
    twl_portal_write_all_(fd, pkt, total);
}

static void twl_portal_handle_client_(TWlPortalSrv *s, int cfd)
{
    char line[256];
    unsigned char msg[4096];
    size_t mlen = 0u;
    uint32_t serial = 0u, srv_serial = 1u;
    TWlPortalMode init_mode;

    pthread_mutex_lock(&s->mu);
    init_mode = s->mode;
    pthread_mutex_unlock(&s->mu);
    if (init_mode == TWL_PORTAL_HANG) {
        struct pollfd pfd;
        pfd.fd = s->stop_pipe[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        (void)poll(&pfd, 1u, 3000);
        return;
    }

    while (twl_portal_read_line_(cfd, s->stop_pipe[0], line, sizeof(line))) {
        if (strncmp(line, "AUTH", 4u) == 0) {
            const char *ok = "OK 0123456789abcdef0123456789abcdef\r\n";
            twl_portal_write_all_(cfd, ok, strlen(ok));
        } else if (strcmp(line, "NEGOTIATE_UNIX_FD") == 0) {
            const char *ans = "AGREE_UNIX_FD\r\n";
            twl_portal_write_all_(cfd, ans, strlen(ans));
        } else if (strcmp(line, "BEGIN") == 0) {
            break;
        } else {
            const char *rej = "REJECTED EXTERNAL\r\n";
            twl_portal_write_all_(cfd, rej, strlen(rej));
        }
    }

    if (!twl_portal_recv_dbus_(cfd, s->stop_pipe[0], msg, sizeof(msg), &mlen, &serial)) return;
    twl_portal_send_hello_(cfd, serial, srv_serial++);

    if (!twl_portal_recv_dbus_(cfd, s->stop_pipe[0], msg, sizeof(msg), &mlen, &serial)) return;
    if (!twl_mem_contains_(msg, mlen, "org.freedesktop.portal.FileTransfer") ||
        !twl_mem_contains_(msg, mlen, "RetrieveFiles")) {
        twl_portal_send_error_(cfd, serial, srv_serial++, "org.freedesktop.DBus.Error.UnknownMethod");
        return;
    }

    {
        TWlPortalMode mode;
        const char *paths[4];
        uint32_t pcount, i;
        bool ok_dest = twl_mem_contains_(msg, mlen, "org.freedesktop.portal.Documents") &&
                       twl_mem_contains_(msg, mlen, "/org/freedesktop/portal/documents");
        bool ok_key = false;
        pthread_mutex_lock(&s->mu);
        mode = s->mode;
        pcount = s->reply_count;
        for (i = 0u; i < pcount && i < 4u; ++i) paths[i] = s->reply_paths[i];
        ok_key = (s->expected_key == NULL) || twl_mem_contains_(msg, mlen, s->expected_key);
        s->calls++;
        s->saw_method = ok_dest;
        s->saw_expected_key = ok_key;
        pthread_mutex_unlock(&s->mu);

        if (mode == TWL_PORTAL_OK) {
            twl_portal_send_as_reply_(cfd, serial, srv_serial++, paths, pcount);
        } else if (mode == TWL_PORTAL_EMPTY) {
            twl_portal_send_as_reply_(cfd, serial, srv_serial++, NULL, 0u);
        } else {
            twl_portal_send_error_(cfd, serial, srv_serial++, "org.freedesktop.DBus.Error.Failed");
        }
    }
}

static void *twl_portal_thread_(void *arg)
{
    TWlPortalSrv *s = (TWlPortalSrv *)arg;
    for (;;) {
        struct pollfd pfds[2];
        int cfd;
        pfds[0].fd = s->stop_pipe[0]; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = s->listen_fd;    pfds[1].events = POLLIN; pfds[1].revents = 0;
        if (poll(pfds, 2u, 2000) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if ((pfds[0].revents & POLLIN) != 0) break;
        if ((pfds[1].revents & POLLIN) == 0) continue;
        cfd = accept4(s->listen_fd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd < 0) continue;
        twl_portal_handle_client_(s, cfd);
        (void)close(cfd);
    }
    return NULL;
}

static bool twl_portal_start_(TWlPortalSrv *s, const char *sock_path)
{
    struct sockaddr_un sa;
    size_t plen = strlen(sock_path);
    memset(s, 0, sizeof(*s));
    s->listen_fd = -1;
    s->stop_pipe[0] = s->stop_pipe[1] = -1;
    if (plen >= sizeof(sa.sun_path)) return false;
    if (pipe2(s->stop_pipe, O_CLOEXEC) != 0) return false;
    s->listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s->listen_fd < 0) return false;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, sock_path, plen + 1u);
    (void)unlink(sock_path);
    if (bind(s->listen_fd, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)) != 0 ||
        listen(s->listen_fd, 4) != 0) {
        return false;
    }
    if (pthread_mutex_init(&s->mu, NULL) != 0) return false;
    if (pthread_create(&s->th, NULL, twl_portal_thread_, s) != 0) {
        pthread_mutex_destroy(&s->mu);
        return false;
    }
    s->started = true;
    return true;
}

static void twl_portal_stop_(TWlPortalSrv *s, const char *sock_path)
{
    if (s->started) {
        char b = 'q';
        if (write(s->stop_pipe[1], &b, 1u) < 0) { /* best-effort wake */ }
        pthread_join(s->th, NULL);
        pthread_mutex_destroy(&s->mu);
        s->started = false;
    }
    if (s->listen_fd >= 0) close(s->listen_fd);
    if (s->stop_pipe[0] >= 0) close(s->stop_pipe[0]);
    if (s->stop_pipe[1] >= 0) close(s->stop_pipe[1]);
    if (sock_path != NULL) (void)unlink(sock_path);
}

static void twl_run_legacy_drop_(LnvPlatform *p, TWlSrv *srv, uint32_t src_idx,
                                 uint32_t *out_begin, uint32_t *out_pos, uint32_t *out_file,
                                 uint32_t *out_done, char out_files[4][160], int64_t *out_drop_ms)
{
    TWlSrvCmd cmd;
    int64_t drop_t0, end;
    *out_begin = *out_pos = *out_file = *out_done = 0u;
    if (out_drop_ms != NULL) *out_drop_ms = 0;
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_DND_ENTER;
    cmd.dnd_source_idx = src_idx;
    cmd.x = 30; cmd.y = 40;
    cmd.actions = 1u; cmd.action = 1u;
    twl_srv_exec_(srv, cmd);
    end = lnv_time_now_ns() + 40LL * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        LnvEvent ev;
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_DROP_BEGIN) (*out_begin)++;
            else if (ev.type == LNV_EVENT_DROP_POSITION) (*out_pos)++;
        }
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    drop_t0 = lnv_time_now_ns();
    cmd.kind = TWL_CMD_DND_DROP;
    twl_srv_exec_(srv, cmd);
    end = drop_t0 + 3000LL * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        LnvEvent ev;
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_DROP_BEGIN) (*out_begin)++;
            else if (ev.type == LNV_EVENT_DROP_POSITION) (*out_pos)++;
            else if (ev.type == LNV_EVENT_DROP_FILE && ev.u.drop.text != NULL) {
                if (*out_file < 4u) {
                    snprintf(out_files[*out_file], 160u, "%s", ev.u.drop.text);
                }
                (*out_file)++;
            } else if (ev.type == LNV_EVENT_DROP_COMPLETE) {
                (*out_done)++;
            }
        }
        if (*out_done > 0u) break;
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    if (out_drop_ms != NULL) *out_drop_ms = (lnv_time_now_ns() - drop_t0) / LNV_NS_PER_MS;
}

static void test_wayland_legacy_portal_files(void)
{
    TWlSrv srv;
    TWlPeer peer;
    TWlEnvSave sv;
    TWlPortalSrv portal;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    TWlSrvCmd cmd;
    char sock_path[384], dbus_addr[416];
    char *old_dbus = NULL;
    const char *env_dbus = getenv("DBUS_SESSION_BUS_ADDRESS");
    uint32_t nb = 0u, np = 0u, nf = 0u, nd = 0u;
    char files[4][160];

    if (!twl_srv_start_(&srv, false)) return;
    if (env_dbus != NULL) old_dbus = strdup(env_dbus);
    /* Point SDL_DBus_Init at a nonexistent Unix path instead of unsetting the variable,
     * so libdbus does not invoke X11 autolaunch (which leaks a read buffer under LSan). */
    snprintf(dbus_addr, sizeof(dbus_addr), "unix:path=%s/no-bus.sock", srv.runtime_dir);
    setenv("DBUS_SESSION_BUS_ADDRESS", dbus_addr, 1);
    twl_env_set_(&sv, &srv);

    snprintf(sock_path, sizeof(sock_path), "%s/dbus-portal.sock", srv.runtime_dir);
    snprintf(dbus_addr, sizeof(dbus_addr), "unix:path=%s", sock_path);
    LNV_REQUIRE(twl_portal_start_(&portal, sock_path));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.width = 320; wd.height = 200; wd.title = "wl-portal-drop";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    twl_pump_ms_(p, 60u);
    LNV_REQUIRE(twl_peer_start_(&peer, &srv));

    /* Use clipboard first so our wl_data_device stays active for legacy LNV_EVENT_DROP_* (KI-2056). */
    memset(&cmd, 0, sizeof(cmd));
    cmd.kind = TWL_CMD_FOCUS_SURFACE;
    twl_srv_exec_(&srv, cmd);
    twl_pump_ms_(p, 50u);
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "keep-wl-dd"));
    twl_pump_ms_(p, 30u);

    setenv("DBUS_SESSION_BUS_ADDRESS", dbus_addr, 1);

    /* 17a. application/vnd.portal.files resolves via FileTransfer.RetrieveFiles over text/uri-list,
     * keeping only absolute paths (ignoring relative paths). */
    {
        static const char *const k_m[] = {"application/vnd.portal.files", "text/uri-list"};
        static const char k_key[] = "portal-key-files-1";
        static const char k_fb[] = "file:///tmp/wrong-fallback.txt\r\n";
        uint32_t src_idx;
        pthread_mutex_lock(&portal.mu);
        portal.mode = TWL_PORTAL_OK;
        portal.expected_key = k_key;
        portal.reply_paths[0] = "/run/user/1000/doc/f1/alpha.txt";
        portal.reply_paths[1] = "relative/ignored.txt";
        portal.reply_paths[2] = "/run/user/1000/doc/f1/beta two.png";
        portal.reply_count = 3u;
        pthread_mutex_unlock(&portal.mu);

        src_idx = twl_peer_create_source_(&peer, &srv, k_m, 2u, 1u, false,
                                          TWL_PEER_NORMAL, (const uint8_t *)k_key, sizeof(k_key));
        pthread_mutex_lock(&peer.mu);
        peer.alt_mime = "text/uri-list";
        peer.alt_payload = (const uint8_t *)k_fb;
        peer.alt_payload_len = strlen(k_fb);
        pthread_mutex_unlock(&peer.mu);

        twl_run_legacy_drop_(p, &srv, src_idx, &nb, &np, &nf, &nd, files, NULL);
        pthread_mutex_lock(&portal.mu);
        LNV_CHECK_EQ_U64(portal.calls, 1u);
        LNV_CHECK(portal.saw_method);
        LNV_CHECK(portal.saw_expected_key);
        pthread_mutex_unlock(&portal.mu);
        LNV_CHECK_EQ_U64(nb, 1u);
        LNV_CHECK(np >= 1u);
        LNV_CHECK_EQ_U64(nf, 2u);
        LNV_CHECK(strcmp(files[0], "/run/user/1000/doc/f1/alpha.txt") == 0);
        LNV_CHECK(strcmp(files[1], "/run/user/1000/doc/f1/beta two.png") == 0);
        LNV_CHECK_EQ_U64(nd, 1u);
    }

    /* 17b. application/vnd.portal.filetransfer (official xdg-desktop-portal / SDL3 wire MIME). */
    {
        static const char *const k_m[] = {"application/vnd.portal.filetransfer", "text/uri-list"};
        static const char k_key[] = "portal-key-ft-2";
        uint32_t src_idx;
        pthread_mutex_lock(&portal.mu);
        portal.mode = TWL_PORTAL_OK;
        portal.expected_key = k_key;
        portal.reply_paths[0] = "/run/user/1000/doc/f2/gamma.pdf";
        portal.reply_count = 1u;
        pthread_mutex_unlock(&portal.mu);

        src_idx = twl_peer_create_source_(&peer, &srv, k_m, 2u, 1u, false,
                                          TWL_PEER_NORMAL, (const uint8_t *)k_key, strlen(k_key));
        twl_run_legacy_drop_(p, &srv, src_idx, &nb, &np, &nf, &nd, files, NULL);
        pthread_mutex_lock(&portal.mu);
        LNV_CHECK_EQ_U64(portal.calls, 2u);
        LNV_CHECK(portal.saw_method);
        LNV_CHECK(portal.saw_expected_key);
        pthread_mutex_unlock(&portal.mu);
        LNV_CHECK_EQ_U64(nb, 1u);
        LNV_CHECK_EQ_U64(nf, 1u);
        LNV_CHECK(strcmp(files[0], "/run/user/1000/doc/f2/gamma.pdf") == 0);
        LNV_CHECK_EQ_U64(nd, 1u);
    }

    /* 17c. Portal returns empty list (e.g. directory drop) -> falls back to text/uri-list. */
    {
        static const char *const k_m[] = {"application/vnd.portal.filetransfer", "text/uri-list"};
        static const char k_key[] = "portal-key-empty-3";
        static const char k_fb[] = "file:///tmp/fallback%20dir\r\n";
        uint32_t src_idx;
        pthread_mutex_lock(&portal.mu);
        portal.mode = TWL_PORTAL_EMPTY;
        portal.expected_key = k_key;
        portal.reply_count = 0u;
        pthread_mutex_unlock(&portal.mu);

        src_idx = twl_peer_create_source_(&peer, &srv, k_m, 2u, 1u, false,
                                          TWL_PEER_NORMAL, (const uint8_t *)k_key, strlen(k_key));
        pthread_mutex_lock(&peer.mu);
        peer.alt_mime = "text/uri-list";
        peer.alt_payload = (const uint8_t *)k_fb;
        peer.alt_payload_len = strlen(k_fb);
        pthread_mutex_unlock(&peer.mu);

        twl_run_legacy_drop_(p, &srv, src_idx, &nb, &np, &nf, &nd, files, NULL);
        pthread_mutex_lock(&portal.mu);
        LNV_CHECK_EQ_U64(portal.calls, 3u);
        pthread_mutex_unlock(&portal.mu);
        LNV_CHECK_EQ_U64(nb, 1u);
        LNV_CHECK_EQ_U64(nf, 1u);
        LNV_CHECK(strcmp(files[0], "/tmp/fallback dir") == 0);
        LNV_CHECK_EQ_U64(nd, 1u);
    }

    /* 17d. Portal D-Bus error without fallback MIME -> clean DROP_COMPLETE with 0 files. */
    {
        static const char *const k_m[] = {"application/vnd.portal.files"};
        static const char k_key[] = "portal-key-err-4";
        uint32_t src_idx;
        pthread_mutex_lock(&portal.mu);
        portal.mode = TWL_PORTAL_ERROR;
        portal.expected_key = k_key;
        pthread_mutex_unlock(&portal.mu);

        src_idx = twl_peer_create_source_(&peer, &srv, k_m, 1u, 1u, false,
                                          TWL_PEER_NORMAL, (const uint8_t *)k_key, strlen(k_key));
        twl_run_legacy_drop_(p, &srv, src_idx, &nb, &np, &nf, &nd, files, NULL);
        pthread_mutex_lock(&portal.mu);
        LNV_CHECK_EQ_U64(portal.calls, 4u);
        pthread_mutex_unlock(&portal.mu);
        LNV_CHECK_EQ_U64(nb, 1u);
        LNV_CHECK_EQ_U64(nf, 0u);
        LNV_CHECK_EQ_U64(nd, 1u);
    }

    /* 17e. Untrusted non-UTF-8 transfer key -> rejected before D-Bus, falls back safely. */
    {
        static const char *const k_m[] = {"application/vnd.portal.files", "text/uri-list"};
        static const uint8_t k_bad[] = {0xFFu, 0xFEu, 0x80u};
        static const char k_fb[] = "file:///tmp/safe-after-bad-key.txt\r\n";
        uint32_t src_idx = twl_peer_create_source_(&peer, &srv, k_m, 2u, 1u, false,
                                                   TWL_PEER_NORMAL, k_bad, sizeof(k_bad));
        pthread_mutex_lock(&peer.mu);
        peer.alt_mime = "text/uri-list";
        peer.alt_payload = (const uint8_t *)k_fb;
        peer.alt_payload_len = strlen(k_fb);
        pthread_mutex_unlock(&peer.mu);

        twl_run_legacy_drop_(p, &srv, src_idx, &nb, &np, &nf, &nd, files, NULL);
        pthread_mutex_lock(&portal.mu);
        LNV_CHECK_EQ_U64(portal.calls, 4u);
        pthread_mutex_unlock(&portal.mu);
        LNV_CHECK_EQ_U64(nb, 1u);
        LNV_CHECK_EQ_U64(nf, 1u);
        LNV_CHECK(strcmp(files[0], "/tmp/safe-after-bad-key.txt") == 0);
        LNV_CHECK_EQ_U64(nd, 1u);
    }

    /* 17f. Unresponsive portal -> 1 s deadline expires and falls back to text/uri-list within 1.5 s. */
    {
        static const char *const k_m[] = {"application/vnd.portal.filetransfer", "text/uri-list"};
        static const char k_key[] = "portal-key-hang-5";
        static const char k_fb[] = "file:///tmp/timeout-fallback.txt\r\n";
        int64_t drop_ms = 0;
        uint32_t src_idx;
        pthread_mutex_lock(&portal.mu);
        portal.mode = TWL_PORTAL_HANG;
        portal.expected_key = k_key;
        pthread_mutex_unlock(&portal.mu);

        src_idx = twl_peer_create_source_(&peer, &srv, k_m, 2u, 1u, false,
                                          TWL_PEER_NORMAL, (const uint8_t *)k_key, strlen(k_key));
        pthread_mutex_lock(&peer.mu);
        peer.alt_mime = "text/uri-list";
        peer.alt_payload = (const uint8_t *)k_fb;
        peer.alt_payload_len = strlen(k_fb);
        pthread_mutex_unlock(&peer.mu);

        twl_run_legacy_drop_(p, &srv, src_idx, &nb, &np, &nf, &nd, files, &drop_ms);
        LNV_CHECK(drop_ms < 1500);
        LNV_CHECK_EQ_U64(nb, 1u);
        LNV_CHECK_EQ_U64(nf, 1u);
        LNV_CHECK(strcmp(files[0], "/tmp/timeout-fallback.txt") == 0);
        LNV_CHECK_EQ_U64(nd, 1u);
    }

    pthread_mutex_lock(&srv.mu);
    LNV_CHECK_EQ_U64(srv.protocol_errors, 0u);
    pthread_mutex_unlock(&srv.mu);

    if (old_dbus != NULL) { setenv("DBUS_SESSION_BUS_ADDRESS", old_dbus, 1); free(old_dbus); }
    else unsetenv("DBUS_SESSION_BUS_ADDRESS");

    twl_peer_stop_(&peer);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    twl_portal_stop_(&portal, sock_path);
    twl_env_restore_(&sv);
    twl_srv_stop_(&srv);
}

LNV_TEST_SUITE(wayland_transfer) = {
    {"conformance.platform.wayland_transfer.clip_serial_and_roundtrip", test_wayland_clip_serial_and_roundtrip},
    {"conformance.platform.wayland_transfer.clip_lazy_and_async", test_wayland_clip_lazy_and_async},
    {"conformance.platform.wayland_transfer.clip_untrusted_peers", test_wayland_clip_untrusted_peers},
    {"conformance.platform.wayland_transfer.drop_in_and_legacy", test_wayland_drop_in_and_legacy},
    {"conformance.platform.wayland_transfer.drop_in_untrusted_peers", test_wayland_drop_in_untrusted_peers},
    {"conformance.platform.wayland_transfer.window_raise_activation", test_wayland_window_raise_activation},
    {"conformance.platform.wayland_transfer.idle_wait_event", test_wayland_idle_wait_event},
    {"conformance.platform.wayland_transfer.drop_in_three_compositor_modes", test_wayland_drop_in_three_compositor_modes},
    {"conformance.platform.wayland_transfer.drag_out_concurrent_clipboard", test_wayland_drag_out_concurrent_clipboard},
    {"conformance.platform.wayland_transfer.regressions_5_6_7", test_wayland_regressions_5_6_7},
    {"conformance.platform.wayland_transfer.place_clear_move_sends", test_wayland_place_clear_move_sends},
    {"conformance.platform.wayland_transfer.shift_move_and_no_oscillation", test_wayland_shift_move_and_no_oscillation},
    {"conformance.platform.wayland_transfer.overlay_windows", test_wayland_overlay_windows},
    {"conformance.platform.wayland_transfer.drag_out_offer_and_session", test_wayland_drag_out_offer_and_session},
    {"conformance.platform.wayland_transfer.display_color", test_wayland_display_color},
    {"conformance.platform.wayland_transfer.fractional_scale", test_wayland_fractional_scale},
    {"conformance.platform.wayland_transfer.legacy_portal_files", test_wayland_legacy_portal_files},
};
LNV_TEST_SUITE_COUNT(wayland_transfer);

#else

LNV_TEST_SUITE(wayland_transfer) = {
    {"conformance.platform.wayland_transfer.not_applicable", NULL},
};
LNV_TEST_SUITE_COUNT(wayland_transfer);

#endif
